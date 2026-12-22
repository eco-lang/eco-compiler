//===- EcoLoadLatch.h - A load on its own thread, behind a latch ----------===//
//
// Tiering 12, A5: the state machine of the background module load (EcoProgramModuleLoad.h),
// free of LLVM so that the scheduler's ThreadSanitizer driver (test/jit-scheduler-tsan) builds
// it. One thread runs `work` once; `wait` blocks until it ended; `stopForExit` keeps work that
// has not started from starting and waits for work in progress; work that parks (a fatal error
// on its thread) ends every wait with an error and is never waited for.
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

// Test hosts only: the work waits before it runs until `mainStarted`, or until the exit (it then
// never runs).
enum class ModuleLoadHold { None, UntilMain, UntilExit };

class LoadLatch {
public:
    struct Work {
        // On the latch's thread, first and last.
        std::function<void()> threadBegins, threadEnds;
        // The load: an empty string on success, else why it failed.
        std::function<std::string()> run;
        ModuleLoadHold hold = ModuleLoadHold::None;
    };
    enum class State { Held, Running, Ready, Failed, Parked };

    LoadLatch() = default;
    // Joins the thread (detaches it when parked), after `stopForExit`.
    ~LoadLatch();
    // Starts the thread (once).
    void start(Work work);

    // Blocks until the work ended; true when it succeeded, else false with `why`. Each wait that
    // blocked is counted and timed; `waited` gets its time (zero when it did not block).
    bool wait(std::string &why, std::chrono::steady_clock::duration *waited = nullptr);
    bool ready() const;
    // Whether the work ended (ready, failed or parked): a wait would not block. Never waits.
    bool done() const;
    void mainStarted();
    // See the file comment. Idempotent.
    void stopForExit();
    // On the latch's thread only, from a fatal error: marks the latch parked, wakes every wait,
    // then sleeps for ever.
    [[noreturn]] void park(const std::string &why);

    State state() const;
    bool stoppedBeforeRun() const;   // Failed because the exit came first
    std::chrono::steady_clock::duration runTime() const;
    std::chrono::steady_clock::duration waitTime() const;
    uint64_t waits() const;

    LoadLatch(const LoadLatch &) = delete;
    LoadLatch &operator=(const LoadLatch &) = delete;

private:
    void body();
    bool ended() const { return state_ == State::Ready || state_ == State::Failed || state_ == State::Parked; }

    Work work_;
    mutable std::mutex mu_;
    std::condition_variable cv_;
    State state_ = State::Held;
    bool mainStarted_ = false, exiting_ = false, stoppedBeforeRun_ = false;
    std::string error_;
    std::chrono::steady_clock::duration runTime_{}, waitTime_{};
    uint64_t waits_ = 0;
    std::thread thread_;
};

} // namespace eco::jit

#endif // ECO_LOAD_LATCH_H
