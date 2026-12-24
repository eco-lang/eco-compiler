//===- IoReactor.hpp - The shared non-blocking IO event loop --------------===//
//
// A program may have many sockets open at once, and a thread for each would be wasteful. This component lets one
// thread serve them all: it waits until some socket is ready, and then calls the code that reads or writes it.
//
// The reactor is one object, `IoReactor::instance()`, created on first use and never destroyed. Its thread, the reactor
// thread, runs the event loop. Work reaches that thread in two ways:
//
//   * A handler, an `IoHandler`, owns one file descriptor, or none if it uses only a timer. `add` registers it and
//     returns its key, and the reactor calls it when its fd is ready or its timer is due.
//   * A command is a function passed to `submit`, from any thread. It runs on the reactor thread, and is how
//     another thread asks for something to be done to a handler.
//
// `add`, and the functions that take a key, may be called only on the reactor thread, that is from inside a handler
// call or a command. The reactor does not touch the Elm heap, and handlers and commands must not either, because they
// do not run on the thread that owns it.
//
// A key is a 64-bit number: the index of the handler's slot in the low 32 bits, and the slot's generation in the high
// 32. `remove` moves the slot to its next generation, so an event or a call that carries an old key is ignored, even if
// the slot, or the fd number, is in use again by then. Only after a slot has gone through all its generations can a key
// repeat. Key 0 is never a handler's key.
//
// Interest is the set of directions, read and write, that a handler wants to hear about. It starts empty. It is
// level-triggered: a direction goes on being reported while it stays ready, not only when it becomes ready. An fd
// without interest is kept out of the kernel's event set, because epoll reports errors and hang-ups for every fd in its
// set, and an idle fd whose peer had reset the connection would wake the loop again and again. The cost is that nothing
// is noticed on an idle fd, a hang-up included, until the handler takes an interest again. Each event is masked by the
// interest that the handler holds when the event is dispatched, so readiness in a direction it has dropped is not
// reported.
//
// One iteration of the loop checks for a quiesce, waits for the earliest timer, an event or a wake, calls the handlers
// whose timers are due in deadline order, dispatches the events, and runs the queued commands in the order they were
// queued. Timers therefore come before input that arrived at the same moment. The reactor holds no lock while a handler
// or a command runs, so either may submit commands.
//
// An exception that escapes a handler call or a command is printed to stderr and dropped, and the loop carries on.
//
// To quiesce is to stop the reactor for good. Process exit can destroy global state while the reactor thread is still
// running handlers that use it, and quiescing first guards against that: the reactor thread checks for the request
// before each handler call and each command, and once it finds one it blocks for ever. A handler call or command that
// is already running is not interrupted, so `quiesce` can wait for it, up to a time limit.
//
// The loop uses epoll on Linux, with an eventfd for the wake, and kqueue on macOS and the BSDs, with an `EVFILT_USER`
// event. On Windows the reactor is a stub that never starts.
//
//===----------------------------------------------------------------------===//

#ifndef ECO_SYSTEM_CORE_IO_REACTOR_HPP
#define ECO_SYSTEM_CORE_IO_REACTOR_HPP

#include <cstdint>
#include <functional>
#include <memory>

namespace Eco::System {

class IoReactor;

/// The code that does the IO of one file descriptor, or that uses only a timer, and is called by the reactor.
///
/// A handler is held by `std::shared_ptr`. The reactor keeps a reference from `IoReactor::add` until
/// `IoReactor::remove`, and another during each call it makes, so a handler may remove itself or another handler from
/// inside a callback. The reactor makes its calls on the reactor thread, never two at once, except that a callback
/// which calls `IoReactor::closeAll` has the `onCloseAll` calls, its own handler's included, made inside it. An
/// implementation should not block, because every other handler waits meanwhile, and must not touch the Elm heap. An
/// exception that a callback throws is printed to stderr and dropped.
///
/// The handler owns its fd. It must call `IoReactor::remove` before it closes the fd, and the reactor never closes
/// it.
class IoHandler : public std::enable_shared_from_this<IoHandler> {
public:
    virtual ~IoHandler() = default;
    /// Reports that the fd is ready.
    ///
    /// `readable` and `writable` are set only for directions the handler has interest in when the call is made, and no
    /// call is made while it has none. An override must either use up the readiness or drop its interest in that
    /// direction, because otherwise the reactor goes on calling it. Reading does not use up end of file or a hang-up.
    /// To stop the calls for those, the handler must drop its interest, in reading at end of file and in both
    /// directions after a hang-up, or remove itself.
    ///
    /// `errorOrHangup` reports an error or a hang-up, possibly with neither direction set, and the handler learns which
    /// from its own system calls. Unread data may remain when it is set. With kqueue it also reports end of file. With
    /// epoll, end of file may be reported only as readiness to read. With kqueue, read and write readiness are separate
    /// events, so one iteration may call this twice.
    virtual void onReady(bool readable, bool writable, bool errorOrHangup) = 0;
    /// Reports that the deadline set with `IoReactor::setTimer` has passed. The timer is cleared before the call, so an
    /// override may set a new one. The default does nothing.
    virtual void onTimer() {}
    /// Asks the handler to shut down now, on behalf of `IoReactor::closeAll`. An override must remove itself and close
    /// its fd. The reactor does not check that it does.
    virtual void onCloseAll() = 0;
    /// Returns the handler's key, or 0 when it is not registered: before `IoReactor::add` and after
    /// `IoReactor::remove`. Those write it on the reactor thread without a lock, so it must be read on that thread.
    uint64_t key() const { return key_; }

private:
    friend class IoReactor;
    uint64_t key_ = 0;
};

/// The error code, in the form of an errno's name, for an operation that cannot be done because the reactor did not
/// start (`IoReactor::ok` is false).
inline constexpr const char* kReactorUnavailableCode = "ENOSYS";
/// The message that goes with `kReactorUnavailableCode`. It does not name the operation.
inline constexpr const char* kReactorUnavailableMessage = "socket IO unavailable: the event loop could not be created";

/// The process's one event loop for `IoHandler`s, and the thread that runs it.
///
/// The first call to `instance` creates the reactor, which is never destroyed, so process exit does not free its state
/// while its thread still runs. If the event loop or the thread cannot be created, a message is printed to stderr and
/// the reactor stays unstarted for the life of the process: `ok` returns false, `submit` drops every command, and
/// `closeAll` and `quiesce` return at once. On Windows it is always unstarted, and no message is printed.
///
/// Nothing completes on an unstarted reactor. Code that would wait for a result must therefore check `ok`, or what
/// `submit` returns, and fail instead of waiting. `kReactorUnavailableCode` and `kReactorUnavailableMessage` are the
/// error to report.
class IoReactor {
public:
    /// Returns the reactor, creating it and starting its thread on the first call. The reference is valid for the rest
    /// of the process's life. May be called from any thread.
    static IoReactor& instance();

    /// Queues `fn` to run on the reactor thread, after the commands queued before it, and returns whether it was
    /// queued. May be called from any thread.
    ///
    /// It returns false, and drops `fn` without running it, when the reactor is unstarted or `fn` is empty. Whatever
    /// `fn` was to complete, such as a parked Task and its hold, is then left to the caller. True is not a promise that
    /// `fn` runs: once the reactor has quiesced, a queued command never does.
    ///
    /// `fn` runs with no reactor lock held. It must not touch the Elm heap, and anything it refers to without owning
    /// must last until it has run.
    bool submit(std::function<void()> fn);

    /// Returns whether the reactor started, that is, whether its event loop was created and its thread was started. The
    /// answer does not change once `instance` has returned, not even when the reactor quiesces. May be called from any
    /// thread.
    bool ok() const;

    // --- Reactor thread only ------------------------------------------------

    /// Registers `h` as the handler for `fd`, with no interest and no timer, and returns its key, which `h->key()` also
    /// returns until `remove`. `fd` is -1 for a handler that uses only a timer. Returns 0, and registers nothing, when
    /// `h` is null or already registered.
    uint64_t add(std::shared_ptr<IoHandler> h, int fd);
    /// Sets the handler's interest to `read` and `write`, and returns 0, or an errno if the change failed.
    ///
    /// Clearing both takes the fd out of the kernel's event set. With epoll a failure to do that is not reported, and
    /// the interest counts as cleared. The call does nothing and returns 0 if `key` is not registered, the handler has
    /// no fd, or the interest is already the one asked for. When an errno is returned with epoll, the handler still
    /// counts as having its earlier interest. With kqueue each direction is changed by its own system call, read first,
    /// so when the write change fails the read change has already been made.
    int setInterest(uint64_t key, bool read, bool write);
    /// Sets the handler's one timer to `deadlineMonoMs`, a time on the `nowMs` clock, replacing any earlier deadline. 0
    /// cancels the timer. A deadline that has already passed fires at the next iteration of the loop. A key that is not
    /// registered is ignored.
    void setTimer(uint64_t key, int64_t deadlineMonoMs);
    /// Unregisters the handler with key `key`. Its fd is taken out of the kernel's event set, its timer is cancelled,
    /// events already collected for it are dropped, and its `key()` returns 0. A failure to take the fd out is ignored.
    ///
    /// The fd is not closed, and the handler must close it only after this call. The reactor drops its reference to the
    /// handler, which may destroy the handler. A key that is not registered is ignored.
    void remove(uint64_t key);
    /// Returns the time on a steady clock, in milliseconds. Only the difference between two results has a meaning. May
    /// be called from any thread.
    int64_t nowMs() const;

    // --- Any thread -------------------------------------------------------

    /// Calls `onCloseAll` on every handler that is registered when the calls begin, except one that is removed before
    /// its turn, and returns when that is done. A handler registered meanwhile is not called. May be called from any
    /// thread.
    ///
    /// On the reactor thread it makes the calls itself, and does not return if it finds a quiesce requested before one
    /// of them. On another thread it submits them as a command, so handlers that commands queued earlier register are
    /// included, and blocks until the calls are done. If a quiesce is requested meanwhile, it stops waiting and
    /// returns, whether or not they are. It returns at once if the reactor is unstarted or a quiesce has already been
    /// requested.
    void closeAll();

    /// Stops the reactor for good, and returns whether it is known that no further handler call or command will start.
    /// May be called from any thread.
    ///
    /// On another thread than the reactor's, this wakes the reactor and waits for it to acknowledge the request, for at
    /// most `timeoutMs`; a negative value counts as 0. It returns false if no acknowledgement came in time, as when a
    /// handler call runs for longer than that. The request still stands, and the reactor stops when that call returns.
    ///
    /// On the reactor thread it returns true at once, and nothing further starts once the current call returns. It also
    /// returns true at once if the reactor is unstarted.
    ///
    /// Commands still queued are never run, and registered handlers are neither called nor removed.
    bool quiesce(int64_t timeoutMs);

    // --- For the loop itself and for tests ---------------------------------------------------

    /// Runs one iteration of the loop. The reactor thread calls this for its whole life, and it may be called only
    /// there.
    ///
    /// It waits for an event, a wake or the earliest timer, but no longer than `timeoutMs` unless that is negative. The
    /// wait may also end early, with nothing to do. It does not return if it finds a quiesce requested, which it checks
    /// for at the start and before each handler call and each command.
    void runOnce(int64_t timeoutMs);
    /// Returns how many times `runOnce` has been entered. May be called from any thread.
    uint64_t loopIterations() const;
    /// Returns whether the calling thread is the reactor thread.
    static bool onReactorThread();
    /// Dispatches a made-up event for `key` as though the kernel had reported it, with the same check for an old key
    /// and the same masking by interest. Reactor thread only.
    void injectEventForTest(uint64_t key, bool readable, bool writable, bool errorOrHangup);

    IoReactor(const IoReactor&) = delete;
    IoReactor& operator=(const IoReactor&) = delete;

    /// The reactor's state, defined in the source file.
    struct Impl;

private:
    /// Creates the event loop and starts the reactor thread, or leaves the reactor unstarted as the class comment
    /// describes. In builds with `ECO_TEST_HOOKS`, the environment variable `ECO_IOR_FAIL_INIT_FOR_TEST` can make it
    /// fail on purpose.
    IoReactor();
    ~IoReactor() = default;   // never runs, because `instance` never deletes the reactor

    Impl* impl_;   ///< Never null. Allocated by the constructor and never freed.
};

} // namespace Eco::System

#endif // ECO_SYSTEM_CORE_IO_REACTOR_HPP
