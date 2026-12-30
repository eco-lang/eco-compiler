//===- SocketEvents.cpp - Socket results to the eco thread ----------------===//
//
// The event queue is shared by all threads and guarded by a mutex. Beside it are two atomics, the number of events and
// a flag for requested work, from which the ready predicate answers without a lock: the Scheduler calls it with its own
// lock held. The dispatch table and the list of requested work have no lock, because only the eco thread uses them.
//
// All of this is one object that is never destroyed, so the reactor thread may still post while the process exits.
//
//===----------------------------------------------------------------------===//

#include "eco-system/Socket/SocketEvents.hpp"

#include "eco-system/Core/AsyncSources.hpp"
#include "eco-system/Core/Core.hpp"
#include "eco-system/Core/IoReactor.hpp"
#include "eco-system/Socket/Conn.hpp"

#include <atomic>
#include <cassert>
#include <deque>
#include <exception>
#include <mutex>
#include <vector>

namespace Eco::System {

namespace {

/// The event queue, with the dispatch table and the requested work.
struct EventQueue {
    std::mutex m;
    std::deque<SocketEvent> q;             ///< Guarded by `m`.
    std::atomic<size_t> count{0};          ///< The size of `q`, changed under `m` and read without it.
    std::atomic<bool> workPending{false};  ///< Whether `work` holds a function the drain has yet to call.
    Scheduler* sched;                      ///< The process's Scheduler, which is never destroyed. Not null.

    // Used on the eco thread only.
    SocketEventDispatchFn dispatch[SocketEvent::kKinds] = {};
    std::vector<SocketWorkFn> work;

    /// Creates an empty queue, and the Scheduler if there is none yet, so it must run on the eco thread.
    EventQueue() : sched(&Scheduler::instance()) {}
};

/// Returns the queue, creating it on the first call, which must be made on the eco thread. The reference is valid for
/// the rest of the process's life.
EventQueue& queue() {
    static auto* q = new EventQueue();   // never deleted
    return *q;
}

/// Returns whether the drain has an event to take or work to call. This is the drain's ready predicate.
bool socketEventsReady() {
    auto& q = queue();
    return q.count.load(std::memory_order_acquire) > 0 ||
           q.workPending.load(std::memory_order_acquire);
}

/// Moves the oldest queued event into `out` and returns true, or returns false, leaving `out` alone, if the
/// queue is empty.
bool tryPop(SocketEvent& out) {
    auto& q = queue();
    std::lock_guard<std::mutex> lk(q.m);
    if (q.q.empty()) return false;
    out = std::move(q.q.front());
    q.q.pop_front();
    q.count.fetch_sub(1, std::memory_order_acq_rel);
    return true;
}

/// Closes the handlers registered with the reactor, and waits for that, as `IoReactor::closeAll` describes. It is the
/// Scheduler stop hook that `ensureSocketEvents` registers.
void socketStopHook() { IoReactor::instance().closeAll(); }

/// Has the reactor thread abort the connection that the orphan `ev` carries, if any, and leaves `ev` without it.
void releaseOrphan(SocketEvent& ev) {
    if (ev.conn) {
        std::shared_ptr<Conn> c = std::move(ev.conn);
        IoReactor::instance().submit([c] { c->abort(false); });
    }
}

} // namespace

uint64_t currentHeapGeneration() { return Allocator::instance().heapGeneration(); }

void ensureSocketEvents() {
    (void)queue();
    static bool done = false;
    if (done) return;
    done = true;
    addDrainSource(&socketEventsDrain, &socketEventsReady);
    Scheduler::instance().addStopHook(&socketStopHook);
    (void)IoReactor::instance();   // creates the reactor if there is none yet
}

void postSocketEvent(SocketEvent ev) {
    auto& q = queue();
    {
        std::lock_guard<std::mutex> lk(q.m);
        q.q.push_back(std::move(ev));
        q.count.fetch_add(1, std::memory_order_acq_rel);
    }
    // This takes the Scheduler's lock, so `q.m` has been released first and the two are never held together.
    q.sched->notifyWorkAvailableFromAsync();
}

void setSocketEventDispatch(SocketEvent::Kind kind, SocketEventDispatchFn fn) {
    assert(static_cast<int>(kind) < SocketEvent::kKinds && "not a dispatchable kind");
    queue().dispatch[static_cast<int>(kind)] = fn;
}

void requestSocketWork(SocketWorkFn fn) {
    auto& q = queue();
    for (SocketWorkFn f : q.work) {
        if (f == fn) {
            q.workPending.store(true, std::memory_order_release);
            return;
        }
    }
    q.work.push_back(fn);
    q.workPending.store(true, std::memory_order_release);
}

void socketEventsDrain() {
    auto& q = queue();
    try {
        if (q.workPending.exchange(false, std::memory_order_acq_rel)) {
            std::vector<SocketWorkFn> todo;
            todo.swap(q.work);
            for (SocketWorkFn fn : todo) fn();
        }
        SocketEvent ev;
        while (tryPop(ev)) {
            if (ev.gen != currentHeapGeneration()) {
                releaseOrphan(ev);
                continue;
            }
            SocketEventDispatchFn fn = q.dispatch[static_cast<int>(ev.kind)];
            if (!fn) {
                releaseOrphan(ev);
                continue;
            }
            if (fn(ev)) Scheduler::instance().drain();
        }
    } catch (const std::exception& e) {
        ::Eco::Kernel::reportFatal(e.what());
    } catch (...) {
        ::Eco::Kernel::reportFatal("unknown native exception in the socket event drain");
    }
}

} // namespace Eco::System
