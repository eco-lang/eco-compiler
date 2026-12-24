//===- EcoLoadLatch.h - A load on its own thread, behind a latch ----------===//
//
// A program can start sooner if something slow to load is loaded beside it, but then two things need
// rules: how the code that needs the result waits for it, and what happens when the process exits, or
// the loading thread fails, before the load is done. This component is those rules.
//
// A `LoadLatch` runs one piece of work, the load, at most once on a thread of its own. It is a latch
// because it opens once and stays open: the load ends, and from then on no wait blocks. A load can end
// in three ways. It succeeds, it fails with a message, or its thread is parked, which means that the
// thread hit an error it can neither return from nor unwind, and sleeps for ever.
//
// Exit should not wait for work that need not finish, or that cannot. When `LoadLatch::stopForExit` is
// called or the latch is destroyed, a load that has not begun is kept from beginning, and a parked thread
// is not waited for. A load in progress is waited for.
//
// The latch knows nothing of what is loaded. It must not use LLVM: the ThreadSanitizer test in
// `test/jit-scheduler-tsan` compiles it without.
//
//===----------------------------------------------------------------------===//

#ifndef ECO_LOAD_LATCH_H
#define ECO_LOAD_LATCH_H

#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <thread>

namespace eco::jit {

/// What a load waits for before it begins. Values other than `None` are meant for test hosts, which use
/// them to fix the order of the load and the program.
///
/// `UntilMain` holds the load until `LoadLatch::mainStarted` is called. `UntilExit` holds it until
/// `LoadLatch::stopForExit`, so it never runs. `stopForExit` ends an `UntilMain` hold in the same way.
enum class ModuleLoadHold { None, UntilMain, UntilExit };

/// One load on a thread of its own, and the means to wait for it.
///
/// `start` begins the load. Once the load has ended, its outcome is fixed and no wait blocks. A caller
/// that learns from `wait`, `ready` or `state` that the load has succeeded also sees everything the load
/// wrote before it returned.
///
/// Except for `start` and `park`, the member functions may be called from several threads at once. The
/// load itself must not call `wait` or `stopForExit`, and nor must `Work::threadBegins`: the call would
/// wait for its own thread, for ever.
///
/// The destructor does what `stopForExit` does and then joins the thread, so it can block until
/// `Work::threadBegins`, the load and `Work::threadEnds` have returned. It detaches a parked thread
/// instead. No thread but the latch's own may still be inside a member function when the latch is
/// destroyed, and the latch must not be destroyed on its own thread.
class LoadLatch {
public:
    /// What the latch's thread does.
    ///
    /// The latch keeps the callables until it is destroyed, and whatever they refer to must last until
    /// then. None of them may throw: an exception that escapes one ends the process.
    struct Work {
        /// Called on the latch's thread before anything else and after everything else. Either may be
        /// empty. `threadBegins` is called even if the load then never runs. `threadEnds` is called
        /// after the waits were released, and not at all on a parked thread.
        std::function<void()> threadBegins, threadEnds;
        /// The load. Called at most once, on the latch's thread. Returns an empty string on success,
        /// else why it failed. Must not be empty, unless `hold` is `UntilExit`.
        std::function<std::string()> run;
        ModuleLoadHold hold = ModuleLoadHold::None;
    };
    /// How far the load has come. `Ready`, `Failed` and `Parked` are final.
    ///
    /// `Held` means that the load has not begun, whether or not it has a hold: it is also the state
    /// before `start` and while `threadBegins` runs. `Ready` is success. `Failed` means that the load
    /// reported a failure, or that `stopForExit` came before it began. `Parked` means that the thread
    /// called `park`.
    enum class State { Held, Running, Ready, Failed, Parked };

    /// Creates a latch with no thread and no load.
    LoadLatch() = default;
    ~LoadLatch();
    /// Starts the thread that runs `work`. Must be called at most once, and not at the same time as
    /// `stopForExit`. After `stopForExit`, the thread still starts but the load does not run.
    ///
    /// Throws `std::system_error` if the thread cannot be created. The load then never ends.
    void start(Work work);

    /// Blocks until the load has ended, and returns whether it succeeded. Before `start` it blocks too,
    /// for ever if `start` is never called.
    ///
    /// On failure `why` receives the reason; on success it is left as it was. `waited` may be null.
    /// Otherwise it receives the time this call was blocked, zero if the load had already ended.
    bool wait(std::string &why, std::chrono::steady_clock::duration *waited = nullptr);
    /// Returns whether the load has succeeded, without waiting for it.
    bool ready() const;
    /// Returns whether the load has ended, in success, failure or a parked thread, without waiting for
    /// it. If so, `wait` does not block.
    bool done() const;
    /// Lets a load held by `ModuleLoadHold::UntilMain` begin. Has no effect on any other load.
    void mainStarted();
    /// Keeps the load from running if it has not begun, and blocks until it has ended. A load kept from
    /// running ends as failed, once `Work::threadBegins` has returned. A parked thread counts as ended.
    ///
    /// `Work::threadEnds` may still be running on return. If `start` has not been called, returns at
    /// once. May be called more than once.
    void stopForExit();
    /// Ends the load as `Parked`, with `why` as the reason that waits report, and puts the calling
    /// thread to sleep for ever. It is for an error after which the thread can neither return nor unwind.
    ///
    /// Must be called on the latch's thread, from `Work::threadBegins` or `Work::run`.
    [[noreturn]] void park(const std::string &why);

    /// Returns how far the load has come. Unless the state is final, it may have changed by the time the
    /// caller looks at it.
    State state() const;
    /// Returns whether the load failed because `stopForExit` came before it began.
    bool stoppedBeforeRun() const;
    /// Returns how long `Work::run` took, or zero if it has not returned.
    std::chrono::steady_clock::duration runTime() const;
    /// Returns the sum of the times that finished calls of `wait` were blocked. Calls that were blocked
    /// at the same time each count in full.
    std::chrono::steady_clock::duration waitTime() const;
    /// Returns how many finished calls of `wait` had to block.
    uint64_t waits() const;

    LoadLatch(const LoadLatch &) = delete;
    LoadLatch &operator=(const LoadLatch &) = delete;

private:
    /// Runs the whole life of the latch's thread: `threadBegins`, the hold, the load and `threadEnds`.
    void body();
    /// Returns whether the state is final. The caller must hold `mu_`.
    bool ended() const { return state_ == State::Ready || state_ == State::Failed || state_ == State::Parked; }

    Work work_; ///< Written by `start` before the thread exists, and not changed afterwards.
    /// Guards every member below except `cv_` and `thread_`. Mutable so that the `const` queries can
    /// lock it.
    mutable std::mutex mu_;
    /// Notified when a hold may have ended and when the load has ended.
    std::condition_variable cv_;
    State state_ = State::Held;
    bool mainStarted_ = false, exiting_ = false, stoppedBeforeRun_ = false;
    std::string error_; ///< Why the load failed or was parked. Empty in the other states.
    std::chrono::steady_clock::duration runTime_{}, waitTime_{};
    uint64_t waits_ = 0;
    std::thread thread_; ///< Set by `start` without a lock.
};

} // namespace eco::jit

#endif // ECO_LOAD_LATCH_H
