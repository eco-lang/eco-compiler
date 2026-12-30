//===- AsyncSources.hpp - The single eco/system scheduler async source ----===//
//
// eco/system has many services, such as the work pool, channels, signals and sockets, that finish work outside the
// eco thread, which is the thread that runs the Scheduler and Elm code. Each needs its results delivered on the eco
// thread. This component lets them share one registration with the Scheduler's event loop instead of making one
// each.
//
// A service adds a drain source, which is a pair of functions: a drain, which delivers finished work, and a ready
// predicate, which says whether there is any. To the Scheduler, all the drain sources together are one async
// source (`Scheduler::registerAsyncSource`): its drain runs every drain, and it is ready when any predicate is
// true. A drain source cannot be removed.
//
// Nothing here wakes a sleeping event loop when work arrives. The service must do that itself, with
// `Scheduler::notifyWorkAvailableFromAsync`, after queueing the work. It must not hold, while it does so, a lock
// that its predicate takes: waking takes the Scheduler's lock, and predicates run with that lock held, so the
// waking thread and the eco thread could deadlock.
//
// Neither the drain sources nor the Scheduler's list of async sources is guarded against use from two threads, so
// every function here must be called on the eco thread. That is not checked.
//
//===----------------------------------------------------------------------===//

#ifndef ECO_SYSTEM_CORE_ASYNC_SOURCES_HPP
#define ECO_SYSTEM_CORE_ASYNC_SOURCES_HPP

namespace Eco::System {

/// A function that delivers the work its service has finished.
///
/// The event loop calls it on the eco thread, on each pass that a call of `Scheduler::requestStop` does not end,
/// whether or not its ready predicate is true. It must therefore accept finding no work, and should be cheap then. It
/// must release the holds of the work it finishes, as `Scheduler::registerAsyncSource` requires; a hold is one reason
/// for the program to keep running, as `Liveness.hpp` describes. It may add drain sources.
using DrainFn = void (*)();
/// A function that returns whether its drain has work to deliver.
///
/// The event loop calls it on the eco thread with the Scheduler's lock held, while deciding whether to sleep or
/// return, so it must not block or call the Scheduler. It may briefly take a lock of its own service. While it
/// returns true the loop does not sleep, so it must become false once the drain has delivered everything.
using ReadyFn = bool (*)();

/// Registers the async source that stands for all drain sources with the Scheduler, on the first call. Later calls
/// do nothing. `addDrainSource` calls this itself.
void ensureAsyncSource();

/// Adds the drain source made of `drain` and `ready`, for the rest of the run. Neither may be null.
///
/// If `drain` was already added, does nothing, even if `ready` differs: the earlier predicate stays in use.
void addDrainSource(DrainFn drain, ReadyFn ready);

/// Calls every added drain once, in the order added, whatever the ready predicates say. A drain added by another
/// drain during the call is called too. If a drain throws, the exception reaches the caller and the drains after it
/// are not called.
void runDrainSources();

} // namespace Eco::System

#endif // ECO_SYSTEM_CORE_ASYNC_SOURCES_HPP
