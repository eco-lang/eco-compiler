//===- ChannelDrain.cpp - Channel-results queue and its eco-thread drain --===//
//
// The queue is a deque guarded by a mutex, with an atomic copy of its length beside it. The two change together
// while the mutex is held, so they agree whenever it is free, and the ready predicate can read the count without
// taking the mutex. Waking the scheduler takes the scheduler's own mutex, so a post does it only after releasing
// the queue mutex and never holds both.
//
// The queue is created on first use and never destroyed, so a thread that posts while the process exits still
// finds it.
//
//===----------------------------------------------------------------------===//

#include "eco-system/Core/ByteChannel.hpp"
#include "eco-system/Core/AsyncSources.hpp"
#include "eco-system/Core/Core.hpp"

#include <atomic>
#include <cerrno>
#include <deque>
#include <mutex>

namespace Eco::System {

namespace {

/// The channel-results queue, with the scheduler a post wakes and the callback the drain calls. The process has
/// one, which `results` returns.
struct ChannelResults {
    std::mutex m;                  ///< Guards `q`. Also held whenever `count` changes.
    std::deque<ChannelResult> q;
    std::atomic<size_t> count{0};  ///< The length of `q`, readable without `m`.
    /// The scheduler a post wakes. Not null, and not changed after construction, so any thread may read it. The
    /// scheduler is never destroyed.
    Scheduler* sched;
    ChannelDispatchFn dispatch = nullptr;   ///< Null until set. No lock: read and written on the eco thread only.

    /// Creates an empty queue with no callback, bound to `Scheduler::instance()`.
    ChannelResults() : sched(&Scheduler::instance()) {}
};

/// Returns the queue, creating it on the first call. The reference stays valid until the process ends.
///
/// The first call must be on the eco thread, because it asks for `Scheduler::instance()`, and creating the
/// scheduler registers its roots with the calling thread's heap. The `ByteChannel` constructor calls this, so the
/// queue exists before any channel can have a result to post.
ChannelResults& results() {
    static auto* r = new ChannelResults();
    return *r;
}

/// Returns `channelResultsReady()`. It is the ready predicate added with `channelDrain`, so the scheduler calls it
/// with the scheduler's mutex held.
bool channelReady() { return channelResultsReady(); }

/// The id the next `ByteChannel` constructed is given. Ids count up from 1, and the id of a destroyed channel is
/// not given out again.
std::atomic<uint64_t> g_nextChannelId{1};

} // namespace

ByteChannel::ByteChannel() : id_(g_nextChannelId.fetch_add(1)) {
    (void)results();
    static std::once_flag once;
    std::call_once(once, [] { addDrainSource(&channelDrain, &channelReady); });
}

void ByteChannel::requestWriteTagged(uint64_t token, int64_t tag, bool, std::string bytes) {
    if (tag == 0) {
        requestWrite(token, std::move(bytes));
        return;
    }
    ChannelResult r;
    r.channelId = id();
    r.token = token;
    r.op = ChannelResult::Op::Write;
    r.err = ENOTSUP;
    postChannelResult(std::move(r));
}

std::string ByteChannel::encodeFailure(int err, const std::string& reason) const {
    if (isMarkedReason(reason)) return reason;
    if (reason.empty()) return errnoFailureReason(failureOrigin(), err != 0 ? err : EIO);
    return failureReason(failureOrigin(), err != 0 ? errnoName(err) : "", reason);
}

void postChannelResult(ChannelResult r) {
    auto& cr = results();
    {
        std::lock_guard<std::mutex> lk(cr.m);
        cr.q.push_back(std::move(r));
        cr.count.fetch_add(1, std::memory_order_acq_rel);
    }
    // Outside cr.m: this takes the scheduler's mutex, and a post holds only one of the two at a time.
    cr.sched->notifyWorkAvailableFromAsync();
}

bool tryPopChannelResult(ChannelResult& out) {
    auto& cr = results();
    std::lock_guard<std::mutex> lk(cr.m);
    if (cr.q.empty()) return false;
    out = std::move(cr.q.front());
    cr.q.pop_front();
    cr.count.fetch_sub(1, std::memory_order_acq_rel);
    return true;
}

bool channelResultsReady() {
    return results().count.load(std::memory_order_acquire) > 0;
}

void setChannelDispatch(ChannelDispatchFn fn) {
    results().dispatch = fn;
}

void channelDrain() {
    auto& cr = results();
    bool dispatched = false;
    ChannelResult r;
    while (tryPopChannelResult(r)) {
        ChannelDispatchFn fn = cr.dispatch;   // read again each time: a callback may change it
        if (!fn) continue;                    // no callback: the result is dropped and its token never completed
        try {
            fn(r);
        } catch (const std::exception& e) {
            ::Eco::Kernel::reportFatal(e.what());   // never unwind into the scheduler loop
        } catch (...) {
            ::Eco::Kernel::reportFatal("unknown native exception in channel dispatch");
        }
        dispatched = true;
    }
    if (dispatched) Scheduler::instance().drain();
}

} // namespace Eco::System
