//===- SignalService.hpp - Process signals as POD events ------------------===//
//
// A process signal can arrive at any moment, on any thread, while the code that wants to react to it runs only on
// the eco thread (the one thread that runs the Elm scheduler). This component carries each signal from the one to
// the other: SIGINT, SIGTERM, SIGWINCH, or any other signal that `subscribe` accepts.
//
// Two terms are kept apart. A *subscription* to a signal means this component's handler is installed for it.
// Subscriptions are counted per signal: taking the first one installs the handler and saves the disposition it
// replaces (the signal's previous handler, or its default action, or being ignored), and giving back the last one
// restores the saved disposition (see `unsubscribe`). A *listener* is a callback for one signal; `addListener` takes
// one subscription for it and `removeListener` gives it back. While a signal is subscribed its saved disposition
// does not apply, so a subscribed SIGINT does not end the process. A listener that wants the previous effect asks for
// it with `chainToPrevious`.
//
// The signal travels through a self-pipe, a pipe the process writes to itself:
//   * the handler, installed with `SA_RESTART`, writes the signal number as one byte to the non-blocking write end
//     of a close-on-exec pipe, and does nothing else. A byte that finds the pipe full is dropped;
//   * a detached reader thread waits for the pipe to become readable, moves its bytes into a queue of signal
//     numbers, and wakes the scheduler loop;
//   * the scheduler's readiness check, `pollReady`, also empties the pipe into the queue itself, and on Linux also
//     takes subscribed signals that are pending but whose handler has not run yet. The loop makes this check before
//     it goes quiescent, the point at which a program can end, so a signal in the pipe when the check is made is
//     found even if the reader thread has not yet been scheduled;
//   * the signal drain, `signalDrain`, pops each queued signal on the eco thread and calls every listener of it.
//
// Nothing here takes a scheduler hold, so a subscription does not keep the program running.
//
// In embed mode (`Scheduler::embedMode()`), where signals belong to the host, and on Windows, `subscribe` does
// nothing and returns false.
//
//===----------------------------------------------------------------------===//

#ifndef ECO_SYSTEM_CORE_SIGNAL_SERVICE_HPP
#define ECO_SYSTEM_CORE_SIGNAL_SERVICE_HPP

#include "eco-system/Core/Core.hpp"

#include <atomic>
#include <cstdint>
#include <deque>
#include <mutex>
#include <vector>

namespace Eco::System {

/// The process's signal subscriptions, the queue of signals received, and the listeners they are delivered to.
///
/// There is one, obtained with `instance`, created on first use and never destroyed. It can be neither copied nor
/// constructed elsewhere. Subscriptions, listeners and dispatch must be used on the eco thread only, reads
/// included: nothing guards that state. `hasReady` and `tryPop` may be called from any thread, and so may
/// `takeFromPipe` once a `subscribe` that returned true has happened before the call.
class SignalService {
public:
    /// Returns the single service, creating it on the first call. The reference stays valid for the rest of the
    /// process. The first call must be made on the eco thread, because the service binds `Scheduler::instance()`
    /// there.
    static SignalService& instance();

    /// Takes one subscription to `signo` and returns whether it was taken. The first subscription to a signal
    /// installs the handler. Returns false, changing nothing, in embed mode, on Windows, for SIGKILL, SIGSTOP, a
    /// number outside 1..127 or not below `NSIG`, for a signal the runtime keeps for itself (see
    /// `eco_signal_reserve`), or when the pipe or reader thread cannot be set up. Also returns false when
    /// `sigaction` fails; a pipe and reader thread that were set up then stay set up. May throw `std::bad_alloc`,
    /// without having taken the subscription.
    bool subscribe(int signo);
    /// Gives back one subscription to `signo`, and when none are left restores the saved disposition, which is the
    /// one the handler replaced unless `chainToPrevious` has since made it the default. Does nothing for a signal
    /// with no subscriptions. Instances already queued stay queued.
    void unsubscribe(int signo);
    /// Returns how many subscriptions `signo` has, or 0 for a number outside 1..127.
    int subscribers(int signo) const;

    /// Removes the oldest queued signal into `signo` and returns true, or returns false, leaving `signo` alone,
    /// when the queue is empty. Does not wait for a signal.
    bool tryPop(int& signo);
    /// Returns whether any signal is queued.
    bool hasReady() const { return readyCount_.load(std::memory_order_acquire) > 0; }
    /// Returns whether any signal is queued. This is the ready predicate of the signal drain source.
    ///
    /// When the queue is empty and the service has started, it first queues the signals already received: those the
    /// handler has written to the pipe and the reader thread has not taken and, on Linux, subscribed signals pending
    /// for the process or for this thread. A signal whose handler is running on another thread and has not yet
    /// written to the pipe is not seen. That step takes this service's two locks, which the reader thread
    /// also takes. It does not wait for a signal, and it never notifies the scheduler, because the scheduler calls
    /// it with its own lock held. Must be called on the eco thread.
    bool pollReady();

    // Listeners

    /// A callback for one signal, called on the eco thread by the signal drain with the signal number and the
    /// `ctx` it was added with. A *delivery* is one call of `dispatch` for the signal, which the drain makes once
    /// per queued signal number; signals that arrive together may be queued once, and a byte dropped on a full
    /// pipe is never queued.
    ///
    /// Listeners of one signal are called in the order they were added. A listener may add or remove listeners,
    /// itself included. One removed before its turn in a delivery is not called, and one added during a delivery
    /// is first called at the next one. What an exception that escapes a listener does is stated at `dispatch`
    /// and `signalDrain`.
    using Listener = void (*)(int signo, void* ctx);
    /// The identifier `addListener` gives a listener: an alias of `uint64_t`, not a distinct type. Identifiers
    /// count up from 1, and 0 means none.
    using ListenerId = uint64_t;

    /// Takes one subscription to `signo` and adds `fn` as a listener of it, returning the new identifier. Returns
    /// 0, adding nothing, when `fn` is null or `subscribe` returns false. If it throws
    /// `std::bad_alloc`, neither the listener nor its subscription has been added.
    ///
    /// `ctx` is kept and passed to `fn`, and may be null; whatever it points to must outlive the listener.
    ListenerId addListener(int signo, Listener fn, void* ctx);
    /// Removes listener `id` and gives back its subscription. Does nothing for an unknown id, 0 included.
    void removeListener(ListenerId id);
    /// Returns how many listeners `signo` has.
    int listenerCount(int signo) const;

    /// Calls every listener of `signo`, as one delivery, in the order and with the add/remove rules `Listener`
    /// states. An exception thrown by a listener propagates from here, and the listeners after it are not called;
    /// `signalDrain` turns it into a fatal error.
    void dispatch(int signo);

    /// Gives `signo` the effect it would have had without this service's handler.
    ///
    /// What it does depends on the saved disposition. A previous handler is called directly on the calling thread,
    /// with `signo` (unless `SA_NODEFER`) and the handler's own `sa_mask` blocked around the call, while this
    /// service's handler stays installed, so an instance of the signal that arrives meanwhile is still queued for
    /// the listeners. A `SA_SIGINFO` handler gets a `siginfo_t` made up for a
    /// signal the process sent itself (`SI_USER`, this pid and uid) and a null context, so a handler that reads
    /// the context must not be chained. A saved `SA_RESETHAND` makes the saved disposition the default one
    /// afterwards. An ignoring disposition does nothing, and so does the default one of a signal ignored by
    /// default (SIGCHLD, SIGCONT, SIGURG, SIGWINCH). For any other signal with the default disposition, that is
    /// reinstated, the signal is raised on the calling thread, and this service's handler is put back if the
    /// process survives; an instance arriving in that window gets the default action too. The default action of
    /// SIGINT and SIGTERM normally ends the process. Does nothing for a signal with no subscriptions, when the
    /// saved disposition cannot be reinstated or the signal mask cannot be set, or on Windows. Must be called on
    /// the eco thread, outside a signal handler.
    void chainToPrevious(int signo);

    /// Moves everything now in the pipe into the queue, and returns whether anything was moved. Never notifies the
    /// scheduler, and returns false on Windows or before the pipe exists.
    ///
    /// The reader thread and `pollReady` both call it. It holds a lock from each read until the bytes read are
    /// queued, so the other caller never sees an empty pipe while a byte read from it is not yet in the queue.
    bool takeFromPipe();

private:
    /// Creates the service and binds `Scheduler::instance()`, the one process-wide scheduler. Creating the scheduler
    /// registers its root scanner with the calling thread's heap, which is why `instance` must first be called on
    /// the eco thread.
    SignalService();
    ~SignalService() = default;

    /// Creates the pipe, starts the reader thread and adds the signal drain source, the first time it succeeds,
    /// and returns whether all of that is in place. When it returns false nothing is left behind. If adding the
    /// drain source throws, the pipe and the reader thread remain, and the next call makes new ones. Eco thread only.
    bool ensureStarted();
    /// Appends `signo` to the queue. Takes `readyMutex_`; never notifies.
    void queue(int signo);
    /// Queues every subscribed signal that is pending for the process or the calling thread, taking it from the
    /// kernel so that the handler does not also run for it. Linux only; does nothing elsewhere. Eco thread only.
    void takePending();

    /// The size of the per-signal tables. No signal number from this up is accepted; `NSIG` can set a lower limit.
    static constexpr int kMaxSig = 128;

    /// The process-wide scheduler, never null once constructed; the reader thread wakes it.
    Scheduler* sched_ = nullptr;
    bool started_ = false;         ///< Whether `ensureStarted` has succeeded.
    int counts_[kMaxSig] = {};     ///< Subscriptions held, indexed by signal number.
    /// For each signal, a `struct sigaction` owned by this service that holds the disposition the last
    /// `unsubscribe` restores, or null if installing the handler was never tried. Meaningful only while the
    /// signal's count is above 0. Allocated once per signal and never freed.
    void* saved_[kMaxSig] = {};

    int readFd_ = -1;            ///< Non-blocking read end of the pipe; set before the reader thread starts.
    std::mutex pipeMutex_;       ///< Held by `takeFromPipe` from its first read until its bytes are queued.
    std::mutex readyMutex_;      ///< Guards `ready_`. Lock order: `pipeMutex_`, then `readyMutex_`.
    std::deque<int> ready_;      ///< Queued signal numbers, oldest first. Guarded by `readyMutex_`.
    std::atomic<size_t> readyCount_{0};   ///< The length of `ready_`, readable without the lock.

    /// One listener as `addListener` recorded it.
    struct ListenerRec {
        ListenerId id;
        int signo;
        Listener fn;
        void* ctx;   ///< Passed to `fn`; not owned.
    };
    std::vector<ListenerRec> listeners_;   ///< Every listener added and not yet removed. Eco thread only.
    ListenerId nextListenerId_ = 1;
};

/// Pops every queued signal and calls its listeners, as `SignalService::dispatch` does. This is the drain of the
/// signal drain source, and must be called on the eco thread.
///
/// An exception escaping a listener ends the process through `Eco::Kernel::reportFatal`. It does not call
/// `Scheduler::drain()` itself, so a process that a listener makes runnable may still be waiting when it returns.
void signalDrain();

} // namespace Eco::System

#endif // ECO_SYSTEM_CORE_SIGNAL_SERVICE_HPP
