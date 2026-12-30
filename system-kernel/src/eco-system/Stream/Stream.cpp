//===- Stream.cpp - eco/system stream table, pump and kernel bodies -------===//
//
// How the stream table works. StreamTable.hpp describes pairs and pumping; this file rests on four further rules.
//
// Heap values and pair pointers. Calling Elm or allocating may run the collector, which moves values, and calling
// Elm may re-enter a kernel that pumps and erases pairs. So a kernel body reads its inputs out of the heap before it
// allocates anything. A value taken out of a queue is rooted, copied off the heap or put in another queue before the
// next allocation, or handed to a call that roots it. A fresh value meant for a queue is stored there before the next
// allocation. A `StreamPair*` is looked up again by id after any pump or Elm call that could have erased the pair.
// Int, Float and Char values pass through the queues raw, each with its kind, and need no rooting.
//
// Parking. A read, write, enqueue or close that is not answered at once parks the task's resume closure under a token
// kept on the pair. A park on an in-memory pair holds nothing, since it asks for no outside work; a pipe that feeds
// the pair from a channel takes holds of its own. A channel request is outside work, so it normally carries a liveness
// hold, named by its token, which `channelDispatch` releases with the result. The exceptions are:
//   * a withdrawn read, whose hold the kill handle has already released;
//   * a mapped source's read-ahead, requested under an uncounted token (`streamUncountedToken`). It has no hold of
//     its own. A read parked on the mapped source holds the program itself, and a read-ahead that a pipe waits for is
//     given a separate hold, kept on the pair until the result arrives;
//   * the close of a source's channel, sent with token 0, whose result is ignored.
//
// Completion. Completing a token calls the parked resume closure, which only queues the resumed process. The channel
// drain that calls `channelDispatch` runs the scheduler once afterwards.
//
// Elm calls in mid-operation. A Custom pair's action and a mapped source's closure run in the middle of a pump or a
// read, and a mapped sink's closure in the middle of a write or a pipe step. The value being converted is in no
// queue during the call, so the pair is consistent if the call re-enters the table. The closure, its boxed arguments
// and its result are rooted as long as they are needed, and the result is decoded without allocating. A Codec pair
// calls no Elm: it copies its input off the heap, runs the C++ engine, and allocates its outputs one by one, storing
// each into `readQ` at once.
//
//===----------------------------------------------------------------------===//

#include "eco-system/Stream/Stream.hpp"
#include "eco-system/Stream/StreamTable.hpp"
#include "platform/ClosureCall.hpp"

#include "eco-system/Core/FdChannel.hpp"

#include "allocator/StringOps.hpp"

#include <cerrno>
#include <algorithm>
#include <cstring>
#include <deque>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#ifndef _WIN32
#include <fcntl.h>
#include <unistd.h>
#endif

namespace Eco::System {

namespace {

/// The reason given to writes and closes refused because a Custom action closed the stream. It carries the marker of an
/// ended stream, so that Elm sees the stream as ended rather than failed.
constexpr char kTerminated[] = ECO_SYSTEM_ENDED_MARKER "TransformStream has been terminated";
static_assert(kTerminated[0] == kEndedMarker[0] && kTerminated[1] == 'T',
              "kTerminated starts with the ended marker, then its text");
/// The most bytes one channel read issued by this file asks for.
constexpr size_t kChannelReadChunk = 64 * 1024;

/// The next uncounted request id. Eco thread only.
///
/// The ids start at 2^61, which resume tokens, counting up from 1, are assumed never to reach.
/// `streamIsUncountedToken` accepts ids below 2^62, so they stay apart from the tokens of free-standing holds, which
/// have bit 63 set. Nothing checks that the counter stays below 2^62.
uint64_t g_nextUncountedToken = uint64_t{1} << 61;

/// Returns the map from channel id to the id of the pair that owns the channel, created on first use and never
/// destroyed. Eco thread only.
///
/// A heap reset empties the stream table and not this map, so an entry may name a pair that is gone. Whoever looks one
/// up must check that the pair exists and owns that channel.
std::unordered_map<uint64_t, int64_t>& channelPairs() {
    static auto* m = new std::unordered_map<uint64_t, int64_t>();
    return *m;
}

/// Returns the marked failure reason for the failed channel result `r`: the channel's own `encodeFailure`
/// when `p` has a channel, otherwise `r.reason` if it is already marked, else a "stream" reason built from
/// `r.err` (`EIO` when 0) or, if it is not empty, from `r.reason`. `p` may be null.
std::string channelFailure(const StreamPair* p, const ChannelResult& r) {
    if (p && p->channel) return p->channel->encodeFailure(r.err, r.reason);
    if (isMarkedReason(r.reason)) return r.reason;
    return r.reason.empty() ? errnoFailureReason("stream", r.err != 0 ? r.err : EIO)
                            : failureReason("stream", "", r.reason);
}

/// Returns a new Bytes value holding a copy of `b`, or the empty-Bytes constant when `b` is empty.
/// Allocates.
HPointer makeBytes(const std::string& b) {
    if (b.empty()) return alloc::emptyBytes();
    alloc::BlankByteBuffer bb = alloc::allocByteBufferBlank(b.size());
    std::memcpy(bb.bytes, b.data(), b.size());   // no allocation in between
    return bb.hp;
}

// --- Payload decoding (no allocation) --------------------------------------

/// Returns the value of the boxed Int `captured`, which must not be a raw one.
int64_t payloadInt(HPointer captured) {
    return static_cast<ElmInt*>(Allocator::resolveFast(captured))->value;
}

/// Reads the payload `tuple2( x, Int id )` (kind mask 0x4: slot 0 boxed, slot 1 a raw Int) into `x` and `id`.
/// `x` is unrooted and stale after the next allocation.
void payloadBoxedAndId(HPointer captured, HPointer& x, int64_t& id) {
    Tuple2* t = asTuple2(captured);
    x = t->a.p;
    id = t->b.i;
}

/// Reads the payload `tuple2( x, Int id )` of a write or an enqueue into `x`, in its own kind, and `id`. An `x` of
/// kind 0 is unrooted and stale after the next allocation.
void payloadAndId(HPointer captured, QVal& x, int64_t& id) {
    Tuple2* t = asTuple2(captured);
    x.kind = static_cast<uint8_t>(Elm::tupleFieldKind(t->header.unboxed, 0));
    std::memcpy(&x.bits, &t->a, sizeof x.bits);
    id = t->b.i;
}

/// Returns `Task.succeed v`, with a raw Int, Float or Char stored raw in the Task. Allocates; a `v` of kind 0 must be
/// current.
HPointer succeedSlot(QVal v) {
    if (v.kind == 0) return succeed(dec(v.bits));
    Unboxable u;
    std::memcpy(&u, &v.bits, sizeof u);
    return Scheduler::instance().taskSucceedKind(u, v.kind);
}

/// Returns `v` as an argument for a closure call, in the same kind.
Elm::Platform::KSlot argOf(QVal v) { return Elm::Platform::KSlot{v.bits, v.kind}; }

// --- Completion --------------------------------------------------------------

} // namespace

// In the three completions below, the hold is released only after the resumed process is queued, so the program cannot
// be seen as idle in between.
void streamCompleteOk(uint64_t token, bool counted, HPointer value) {
    auto& s = Scheduler::instance();
    HPointer resume = s.takePendingResume(token);   // no allocation
    if (!alloc::isNil(resume)) {
        HPointer task = alloc::listNil();
        Elm::StackRootGuard g(&resume, &value, &task);
        task = succeed(value);
        Scheduler::callClosure1(resume, task);
    }
    if (counted) s.releaseHold(token);
}

void streamCompleteOkSlot(uint64_t token, bool counted, QVal value) {
    if (value.kind == 0) {
        streamCompleteOk(token, counted, dec(value.bits));
        return;
    }
    auto& s = Scheduler::instance();
    HPointer resume = s.takePendingResume(token);   // no allocation
    if (!alloc::isNil(resume)) {
        HPointer task = alloc::listNil();
        Elm::StackRootGuard g(&resume, &task);
        task = succeedSlot(value);
        Scheduler::callClosure1(resume, task);
    }
    if (counted) s.releaseHold(token);
}

void streamCompleteErr(uint64_t token, bool counted, int kind, const std::string& reason) {
    auto& s = Scheduler::instance();
    HPointer resume = s.takePendingResume(token);
    if (!alloc::isNil(resume)) {
        HPointer task = alloc::listNil();
        Elm::StackRootGuard g(&resume, &task);
        task = failSErr(kind, reason);
        Scheduler::callClosure1(resume, task);
    }
    if (counted) s.releaseHold(token);
}

uint64_t streamHeldToken(const char* site) {
    return Scheduler::instance().acquireHold(HoldKind::Task, site);
}

uint64_t streamUncountedToken() { return g_nextUncountedToken++; }

bool streamIsUncountedToken(uint64_t token) {
    return token >= (uint64_t{1} << 61) && token < (uint64_t{1} << 62);
}

namespace {

/// Completes `token` as `streamCompleteOk` does.
void completeOk(uint64_t token, bool counted, HPointer value) {
    streamCompleteOk(token, counted, value);
}

/// Fails `token` as `streamCompleteErr` does.
void completeErr(uint64_t token, bool counted, int kind, const std::string& reason) {
    streamCompleteErr(token, counted, kind, reason);
}

/// Resumes the running task with `task`, for a body that can answer without parking, and returns Unit for the body to
/// return. `task` must be current, and `resume` must be rooted by the caller; it is the body's parameter, which
/// `ECO_SYSTEM_ASYNC_GUARD` roots.
HPointer resumeNow(HPointer& resume, HPointer task) {
    Elm::StackRootGuard g(&task);
    Scheduler::callClosure1(resume, task);
    return alloc::unit();
}

/// A parked token to complete later, and whether it is also a liveness hold.
struct TokenRef {
    uint64_t token;
    bool counted;
};

/// Fails every token in `toks` with a Cancelled SErr carrying `reason`. Allocates, but runs no Elm code: the tasks are
/// only queued.
void failAll(const std::vector<TokenRef>& toks, const std::string& reason) {
    for (const auto& t : toks) completeErr(t.token, t.counted, kSErrCancelled, reason);
}

/// Empties the write side of `p` and releases the write lock, appending to `out` the tokens that must now be completed:
/// those of the writes waiting for room, of the writes queued in memory, and of a parked close.
///
/// A ChannelSink's queued writes and close are requests in flight, so they stay, and complete when the channel answers.
void drainWriteSide(StreamPair* p, std::vector<TokenRef>& out) {
    if (p->kind != StreamKind::ChannelSink) {
        for (auto& pw : p->writeQ)
            if (pw.token) out.push_back({pw.token, pw.counted});
        p->writeQ.clear();
    }
    for (auto& pw : p->waitingForRoom)
        if (pw.token) out.push_back({pw.token, pw.counted});
    p->waitingForRoom.clear();
    p->writeLock = false;
    if (p->closeToken && p->kind != StreamKind::ChannelSink) {
        out.push_back({p->closeToken, p->closeCounted});
        p->closeToken = 0;
        p->closeCounted = false;
    }
}

/// Makes both sides of `p` Errored with `reason`, drops the values in `readQ`, empties the write side as
/// `drainWriteSide` does, and appends to `out` every token that must now fail. Those are the ones `drainWriteSide`
/// collects and that of a parked read, except on a ChannelSource, whose parked read completes when its channel answers.
void errorPair(StreamPair* p, const std::string& reason, std::vector<TokenRef>& out) {
    p->w = WState::Errored;
    p->wReason = reason;
    p->r = RState::Errored;
    p->rReason = reason;
    p->readQ.clear();
    drainWriteSide(p, out);
    if (p->parkedReadToken && p->kind != StreamKind::ChannelSource) {
        out.push_back({p->parkedReadToken, p->parkedReadCounted});
        p->parkedReadToken = 0;
        p->parkedReadCounted = false;
        p->readLock = false;
    }
}

/// Ends `p` for a Custom action that closed it. An Open readable side becomes Closed, so it ends once `readQ` has
/// drained. An Open or Closing writable side becomes Errored with `kTerminated`, and the tokens of its queued writes
/// and parked close are appended to `out`.
void terminatePair(StreamPair* p, std::vector<TokenRef>& out) {
    if (p->w == WState::Open || p->w == WState::Closing) {
        p->w = WState::Errored;
        p->wReason = kTerminated;
        drainWriteSide(p, out);
    }
    if (p->r == RState::Open) p->r = RState::Closed;
}

/// What is kept of an erased pair with an Errored side, so that reads, writes and closes of an Errored side still
/// fail with its reason. The reason of a side that was not Errored is empty.
struct ErasedReasons {
    bool wErrored = false;
    bool rErrored = false;
    std::string wReason, rReason;
};

/// The most erased pairs whose reasons are kept; the oldest is forgotten first.
constexpr size_t kErasedReasonsCap = 4096;

/// The reasons of the pairs with an Errored side that were erased most recently, by pair id, and those ids in the order
/// the pairs were erased. Every id in `order` has its entry in `byId`.
///
/// Pair ids are never reused, not even after a heap reset, so an entry cannot answer for a newer pair.
struct ErasedStore {
    std::unordered_map<int64_t, ErasedReasons> byId;
    std::deque<int64_t> order;
};

/// Returns the one store of erased pairs' reasons, created on first use and never destroyed. Eco thread only.
ErasedStore& erasedStore() {
    static auto* s = new ErasedStore();
    return *s;
}

/// Keeps the reasons of `p`, about to be erased as pair `id`, if one of its sides is Errored, forgetting the oldest
/// entry when the store is full.
void rememberErased(int64_t id, const StreamPair& p) {
    const bool wErr = p.w == WState::Errored;
    const bool rErr = p.r == RState::Errored;
    if (!wErr && !rErr) return;
    auto& st = erasedStore();
    while (st.order.size() >= kErasedReasonsCap) {
        st.byId.erase(st.order.front());
        st.order.pop_front();
    }
    ErasedReasons e;
    e.wErrored = wErr;
    e.rErrored = rErr;
    if (wErr) e.wReason = p.wReason;
    if (rErr) e.rReason = p.rReason;
    st.byId[id] = std::move(e);
    st.order.push_back(id);
}

/// Returns the Task a read of the missing pair `id` answers with: a Cancelled SErr with the stored reason if
/// the pair was erased with its readable side Errored, otherwise Closed.
HPointer missingReadFailure(int64_t id) {
    std::string reason;
    if (streamErasedReadReason(id, reason)) return failSErr(kSErrCancelled, reason);
    return failSErr(kSErrClosed, "");
}

/// Returns the reason a write or close of the missing pair `id` fails Cancelled with: the stored reason if the
/// pair was erased with its writable side Errored, otherwise `kWritableClosed`.
std::string missingWriteReason(int64_t id) {
    std::string reason;
    if (streamErasedWriteReason(id, reason)) return reason;
    return kWritableClosed;
}

/// Erases pair `id`, and its channel with it, if the erasure rule in StreamTable.hpp allows it, keeping the reasons of
/// an Errored side. Does nothing for a missing id. Any pointer to the pair may be stale afterwards.
void maybeErase(int64_t id) {
    auto& t = streamTable();
    StreamPair* p = t.find(id);
    if (!p || p->pinned || p->pipeRefs > 0) return;
    if (p->w != WState::Closed && p->w != WState::Errored) return;
    if (p->r != RState::Closed && p->r != RState::Errored) return;
    if (!p->readQ.empty() || !p->writeQ.empty() || !p->waitingForRoom.empty()) return;
    if (p->parkedReadToken || p->closeToken || p->chanReadTok) return;
    if (!p->rawQ.empty() || p->readInFlight || p->readerKick) return;   // MappedSource
    if (p->reader && !p->readerEndSent) return;   // the subscription reader is still owed the end
    if (p->carryPos < p->carry.size()) return;    // `Stream.readLine` bytes not handed out yet
    rememberErased(id, *p);
    if (p->channel) channelPairs().erase(p->channel->id());
    t.erase(id);
}

void channelDispatch(ChannelResult& r);
void mapHead(int64_t id);
void mappedReadResult(int64_t id, ChannelResult& r);

/// Adds a pair of kind ChannelSource or ChannelSink that owns `channel`, with the side it lacks Closed, and returns its
/// id. `channel` must not be null.
int64_t insertChannelPair(StreamKind kind, ByteChannel* channel) {
    auto& t = streamTable();
    StreamPair p;
    p.kind = kind;
    p.channel.reset(channel);
    if (kind == StreamKind::ChannelSource) {
        p.w = WState::Closed;   // no writable side
    } else {
        p.r = RState::Closed;   // no readable side
    }
    uint64_t chan = channel->id();
    int64_t id = t.insert(std::move(p));
    channelPairs()[chan] = id;
    return id;
}

} // namespace

// ---------------------------------------------------------------------------
// The table
// ---------------------------------------------------------------------------

Registry<StreamPair>& streamTable() {
    static auto* t = new Registry<StreamPair>("eco-system-streams");
    static bool dispatchSet = false;
    if (!dispatchSet) {
        dispatchSet = true;
        setChannelDispatch(&channelDispatch);
    }
    return *t;
}

void pinStream(int64_t id) {
    if (StreamPair* p = streamTable().find(id)) p->pinned = true;
}

bool streamErasedReadReason(int64_t id, std::string& reason) {
    auto& st = erasedStore();
    auto it = st.byId.find(id);
    if (it == st.byId.end() || !it->second.rErrored) return false;
    reason = it->second.rReason;
    return true;
}

bool streamErasedWriteReason(int64_t id, std::string& reason) {
    auto& st = erasedStore();
    auto it = st.byId.find(id);
    if (it == st.byId.end() || !it->second.wErrored) return false;
    reason = it->second.wReason;
    return true;
}

// ---------------------------------------------------------------------------
// The pump
// ---------------------------------------------------------------------------

namespace {

/// Completes the write `pw` once its value has been transformed: with success if `ok`, otherwise with a Cancelled SErr
/// carrying `reason`. Does nothing if no task waits for it: an enqueue was completed on acceptance, and a value moved
/// by a pipe has no task.
void finishWrite(const PendingWrite& pw, bool ok, const std::string& reason) {
    if (!pw.token || !pw.completeOnTransform) return;
    if (ok) completeOk(pw.token, pw.counted, alloc::unit());
    else completeErr(pw.token, pw.counted, kSErrCancelled, reason);
}

/// Appends the codec outputs `outs` to the `readQ` of pair `id`, as Strings if `asString`, otherwise as Bytes.
/// Each is stored as soon as it is allocated, so no fresh value is held across the next allocation. Stops if
/// the pair is gone.
void pushCodecOutputs(int64_t id, const std::vector<std::string>& outs, bool asString) {
    for (const auto& s : outs) {
        HPointer v = asString ? alloc::allocStringFromUTF8(s) : makeBytes(s);
        StreamPair* p = streamTable().find(id);
        if (!p) return;
        p->readQ.push_back(QVal{enc(v), 0});
    }
}

/// Returns a copy of the UTF-16 code units of the String `s`. Does not allocate on the Elm heap.
std::u16string stringUnits(HPointer s) {
    if (alloc::isEmptyString(s)) return {};
    return StringOps::toStdU16String(Allocator::resolveFast(s));
}

/// Appends the elements of the Elm list `outs` to the `readQ` of pair `id`, each in its own kind, so an Int, Float or
/// Char stays raw. Stops if the pair is gone. `outs` must be current.
void pushListOutputs(int64_t id, HPointer outs) {
    alloc::RootedListCursor c(outs);
    Unboxable head;
    u8 kind = 0;
    while (c.read(head, kind)) {
        StreamPair* p = streamTable().find(id);
        if (!p) return;
        QVal v;
        std::memcpy(&v.bits, &head, sizeof v.bits);
        v.kind = kind;
        p->readQ.push_back(v);   // no allocation since `head` was read
        c.advance();
    }
}

/// Runs one Custom step on pair `id`, which must exist, for the write `pw`, which has already left `writeQ`: calls the
/// Elm action with the state and the value, stores the new state, and does what the result's constructor says.
///
/// UpdateState only updates the state. Send appends the outputs to an Open readable side, even past its capacity.
/// Close appends them and then ends the pair (`terminatePair`). Cancel makes both sides Errored with the result's
/// reason. After Close or Cancel, the writes queued behind `pw` and a parked close fail, but `pw` itself succeeds, as
/// the WHATWG Streams standard has it. `pw` fails only if the pair was erased during the call.
void transformCustom(int64_t id, const PendingWrite& pw) {
    // The state and the value go in their own kinds. `callClosureBoxed` roots those of kind 0 for the call, and
    // neither is used after it.
    HPointer fn = alloc::listNil(), res = alloc::listNil();
    QVal st;
    {
        StreamPair* p = streamTable().find(id);
        fn = dec(p->customFnEnc);
        st = QVal{p->customStateEnc, p->customStateKind};
    }
    Elm::StackRootGuard g(&fn, &res);
    const Elm::Platform::KSlot args[2] = {argOf(st), argOf(QVal{pw.valueEnc, pw.valueKind})};
    res = Elm::Platform::callClosureBoxed(fn, args, 2);   // may collect and re-enter the table

    // Decode ( Int ctor, state, ( List out, String reason ) ) without allocating, so that the words read stay
    // current.
    int64_t ctor = 0;
    Unboxable stSlot;
    u32 stKind = 0;
    HPointer outs = alloc::listNil();
    std::string reason;
    {
        Tuple3* t3 = asTuple3(res);
        u32 ub = t3->header.unboxed;
        if (Elm::tupleFieldKind(ub, 0) == 1) {
            ctor = t3->a.i;
        } else {
            ctor = static_cast<ElmInt*>(Allocator::resolveFast(t3->a.p))->value;
        }
        stSlot = t3->b;
        stKind = Elm::tupleFieldKind(ub, 1);
        Tuple2* inner = asTuple2(t3->c.p);
        outs = inner->a.p;
        if (ctor == 3) reason = toStdString(inner->b.p);
    }
    Elm::StackRootGuard g2(&outs);

    // `stSlot` is still current: nothing has allocated since it was read.
    StreamPair* p = streamTable().find(id);
    if (!p) {
        finishWrite(pw, false, missingWriteReason(id));
        return;
    }
    std::memcpy(&p->customStateEnc, &stSlot, sizeof p->customStateEnc);
    p->customStateKind = static_cast<uint8_t>(stKind);

    std::vector<TokenRef> toFail;
    std::string failReason;
    switch (ctor) {
    case 0:   // UpdateState
        break;
    case 1:   // Send (may overfill readQ)
        if (p->r == RState::Open) pushListOutputs(id, outs);
        break;
    case 2:   // Close
        if (p->r == RState::Open) pushListOutputs(id, outs);
        p = streamTable().find(id);
        if (p) terminatePair(p, toFail);
        failReason = kTerminated;
        break;
    default:  // 3 Cancel
        errorPair(p, reason, toFail);
        failReason = reason;
        break;
    }
    finishWrite(pw, true, "");
    failAll(toFail, failReason);
}

/// Runs one Codec step on pair `id`, which must exist, for the write `pw`, which has already left `writeQ`: feeds its
/// value to the codec, appends the outputs to an Open readable side, even past its capacity, and completes `pw`.
///
/// A codec error makes both sides Errored with a failure reason of origin "codec", and fails `pw` and every other task
/// parked on the pair. The outputs of the failing step are dropped.
void transformCodec(int64_t id, const PendingWrite& pw) {
    StreamPair* p = streamTable().find(id);
    CodecState& codec = *p->codec;
    std::string bytes;
    std::u16string units;
    if (codecTakesString(codec)) units = stringUnits(dec(pw.valueEnc));
    else bytes = toStdBytes(dec(pw.valueEnc));
    std::vector<std::string> outs;
    std::string err = codecTransform(codec, bytes, units, outs);
    bool asString = codecMakesString(codec);
    if (!err.empty()) {
        err = failureReason("codec", "", err);
        std::vector<TokenRef> toFail;
        errorPair(p, err, toFail);
        finishWrite(pw, false, err);
        failAll(toFail, err);
        return;
    }
    if (p->r == RState::Open) pushCodecOutputs(id, outs, asString);
    finishWrite(pw, true, "");
}

/// Moves pair `id` forward until no step applies. This serves an in-memory pair (Identity, Custom, Codec) and the
/// readable side of a MappedSource. A ChannelSource or ChannelSink is left alone, since its channel's results move it.
///
/// Each turn of the loop takes the first step that applies and then looks the pair up again, because a step may call
/// Elm. Pipes and erasure are left to `drive`.
void pumpCore(int64_t id) {
    auto& t = streamTable();
    for (;;) {
        StreamPair* p = t.find(id);
        if (!p) return;
        if (p->kind == StreamKind::ChannelSource || p->kind == StreamKind::ChannelSink) return;

        // 0. MappedSource: a waiting consumer (a parked read, or a pipe whose destination has room) takes the next
        //    raw chunk, so map it.
        if (p->kind == StreamKind::MappedSource && p->readQ.empty() && !p->rawQ.empty() &&
            (p->parkedReadToken || streamPipeDemand(p))) {
            mapHead(id);
            continue;
        }

        // 1. A parked reader takes the head of readQ directly.
        if (p->parkedReadToken && !p->readQ.empty()) {
            uint64_t tok = p->parkedReadToken;
            bool counted = p->parkedReadCounted;
            p->parkedReadToken = 0;
            p->parkedReadCounted = false;
            p->readLock = false;
            QVal v = p->readQ.front();
            p->readQ.pop_front();
            HPointer vh = v.kind == 0 ? dec(v.bits) : alloc::listNil();
            Elm::StackRootGuard g(&vh);
            if (v.kind == 0) v.bits = enc(vh);
            streamCompleteOkSlot(tok, counted, v);
            continue;
        }

        // 2. Transform one value. A waiting consumer lets one through even when `readCap` is 0, which makes the pair a
        //    rendezvous: a value passes only when a consumer is there to take it.
        bool demand = p->readQ.empty() && (p->parkedReadToken || streamPipeDemand(p));
        if (!p->writeQ.empty() && p->r == RState::Open &&
            (p->readQ.size() < p->readCap || demand)) {
            PendingWrite pw = p->writeQ.front();
            p->writeQ.pop_front();
            switch (p->kind) {
            case StreamKind::Custom:
                transformCustom(id, pw);
                break;
            case StreamKind::Codec:
                transformCodec(id, pw);
                break;
            default:   // Identity
                p->readQ.push_back(QVal{pw.valueEnc, pw.valueKind});   // scanned again before any allocation
                finishWrite(pw, true, "");
                break;
            }
            continue;
        }

        // 3. Room in writeQ: admit a write that was waiting, releasing the lock once nothing waits. An enqueue
        //    completes on admission.
        if (!p->waitingForRoom.empty() && p->writeQ.size() < p->writeCap) {
            PendingWrite pw = p->waitingForRoom.front();
            p->waitingForRoom.pop_front();
            if (p->waitingForRoom.empty()) p->writeLock = false;
            uint64_t completeNow = 0;
            bool counted = false;
            if (!pw.completeOnTransform) {
                completeNow = pw.token;
                counted = pw.counted;
                pw.token = 0;
                pw.counted = false;
            }
            p->writeQ.push_back(pw);
            if (completeNow) completeOk(completeNow, counted, alloc::unit());
            continue;
        }

        // 4. A pending close finishes once every accepted write is through. A codec is flushed first, which may
        //    produce last outputs or fail.
        if (p->w == WState::Closing && p->writeQ.empty() && p->waitingForRoom.empty()) {
            if (p->kind == StreamKind::Codec && p->codec) {
                std::vector<std::string> outs;
                std::string err = codecFlush(*p->codec, outs);
                bool asString = codecMakesString(*p->codec);
                if (!err.empty()) {
                    err = failureReason("codec", "", err);
                    std::vector<TokenRef> toFail;
                    errorPair(p, err, toFail);   // fails the close too
                    failAll(toFail, err);
                    continue;
                }
                if (p->r == RState::Open) pushCodecOutputs(id, outs, asString);
                p = t.find(id);
                if (!p) return;
            }
            p->w = WState::Closed;
            if (p->r == RState::Open) p->r = RState::Closed;
            uint64_t tok = p->closeToken;
            bool counted = p->closeCounted;
            p->closeToken = 0;
            p->closeCounted = false;
            if (tok) completeOk(tok, counted, alloc::unit());
            continue;
        }

        // 5. A parked read on a readable side that has ended or failed and is drained.
        if (p->parkedReadToken && p->readQ.empty() && p->rawQ.empty() && p->r != RState::Open) {
            uint64_t tok = p->parkedReadToken;
            bool counted = p->parkedReadCounted;
            p->parkedReadToken = 0;
            p->parkedReadCounted = false;
            p->readLock = false;
            if (p->r == RState::Closed) {
                completeErr(tok, counted, kSErrClosed, "");
            } else {
                std::string reason = p->rReason;
                completeErr(tok, counted, kSErrCancelled, reason);
            }
            continue;
        }
        break;
    }
}

/// The work list of `drive`: the ids of pairs to pump, and the ids of pipes to run, stored negated. Both kinds of id
/// are positive. Eco thread only.
std::deque<int64_t> g_work;
/// Whether `drive` is running, in which case a further call returns at once and leaves its items to the running one.
/// Eco thread only.
bool g_driving = false;

/// Adds `item`, a pair id or a negated pipe id, to the work list unless it is already there.
void schedule(int64_t item) {
    if (std::find(g_work.begin(), g_work.end(), item) == g_work.end()) g_work.push_back(item);
}

/// Runs the work list until it is empty, or does nothing if a run is already in progress.
///
/// A pipe item is run. A pair item is pumped, has its read-ahead issued if it is a MappedSource and one is due, has the
/// pipes at either end scheduled, and is erased if it may be. If an item throws, the rest of the list is dropped and
/// the exception propagates.
void drive() {
    if (g_driving) return;
    g_driving = true;
    try {
        while (!g_work.empty()) {
            int64_t item = g_work.front();
            g_work.pop_front();
            if (item < 0) {
                streamRunPipe(-item);
                continue;
            }
            pumpCore(item);
            if (StreamPair* p = streamTable().find(item)) {
                if (p->kind == StreamKind::MappedSource) streamMappedMaybeRead(item);
                if (p->pipeOutId) schedule(-p->pipeOutId);
                if (p->pipeInId) schedule(-p->pipeInId);
            }
            maybeErase(item);
        }
    } catch (...) {
        g_work.clear();
        g_driving = false;
        throw;
    }
    g_driving = false;
}

} // namespace

void pumpStream(int64_t id) {
    schedule(id);
    drive();
}

void streamSchedulePipe(int64_t pipeId) {
    schedule(-pipeId);
    drive();
}

// ---------------------------------------------------------------------------
// Channel results
// ---------------------------------------------------------------------------

namespace {

/// Returns the request ids of the withdrawn reads: ChannelSource reads still in flight whose parked task was killed.
/// The kill released their holds, so a result must not release its own token's hold again. Eco thread only.
///
/// The set is created on first use and never destroyed. An id leaves it when the read's result arrives, and not on a
/// heap reset, so that a result arriving after one is still recognised.
std::unordered_set<uint64_t>& withdrawnReads() {
    static auto* s = new std::unordered_set<uint64_t>();
    return *s;
}

/// Withdraws the read parked under `token`, as the cancel function of a read's kill handle, and returns whether the
/// read held a liveness hold, which the kill handle must then release.
///
/// The readable side is unlocked. On a ChannelSource, a channel request the read had made stays in flight as a
/// withdrawn read. On a MappedSource the read-ahead goes on. Returns false, doing nothing, if no read is parked under
/// `token`, because it has completed already; a pipe's read is never withdrawn. Searches every pair in the table.
bool cancelParkedRead(uint64_t token) {
    for (auto& kv : streamTable().map()) {
        StreamPair& p = kv.second;
        if (p.parkedReadToken != token || p.pipeOutId) continue;
        bool counted = p.parkedReadCounted;
        p.parkedReadToken = 0;
        p.parkedReadCounted = false;
        p.readLock = false;
        if (p.kind == StreamKind::ChannelSource && p.chanReadTok == token)
            withdrawnReads().insert(token);
        return counted;
    }
    return false;   // completed already, and its completion releases the hold
}

/// Applies the channel result `r` to the pair that owns its channel: completes the read, write or close it answers,
/// updates the pair's state, releases the request's hold, and pumps the pair. Called on the eco thread, from the
/// channel drain.
///
/// The result of a withdrawn read answers the read now parked on the pair, if any; otherwise its data is kept in
/// `readQ` if the readable side is still Open. If the pair is gone, or the token is no longer parked on it, the
/// token's resume closure is dropped and its hold, if it has one, is released. A Close result with token 0 is ignored.
void channelDispatch(ChannelResult& r) {
    auto& t = streamTable();
    int64_t id = 0;
    StreamPair* p = nullptr;
    {
        auto it = channelPairs().find(r.channelId);
        if (it != channelPairs().end()) {
            id = it->second;
            p = t.find(id);
            if (p && (!p->channel || p->channel->id() != r.channelId)) p = nullptr;
        }
    }
    auto& s = Scheduler::instance();

    if (r.op == ChannelResult::Op::Read && p && p->kind == StreamKind::MappedSource) {
        mappedReadResult(id, r);
        return;
    }

    switch (r.op) {
    case ChannelResult::Op::Read: {
        bool withdrawn = r.token != 0 && withdrawnReads().erase(r.token) > 0;
        if (p && p->chanReadTok == r.token) p->chanReadTok = 0;
        if (withdrawn) {
            if (!p) return;
            if (!p->parkedReadToken) {
                if (r.err) {
                    if (p->r == RState::Open) {
                        p->r = RState::Errored;
                        p->rReason = channelFailure(p, r);
                    }
                    p->channel->shutdown();
                } else if (r.eof) {
                    if (p->r == RState::Open) p->r = RState::Closed;
                    p->channel->close(0);
                } else if (!r.bytes.empty() && p->r == RState::Open) {
                    HPointer v = r.text ? alloc::allocStringFromUTF8(r.bytes) : makeBytes(r.bytes);
                    if (StreamPair* q = t.find(id)) q->readQ.push_back(QVal{enc(v), 0});   // no allocation in between
                }
                pumpStream(id);
                return;
            }
            r.token = p->parkedReadToken;   // completed, and its hold released, below
        }
        // An uncounted token gets here only when its MappedSource is gone.
        HoldRelease release(streamIsUncountedToken(r.token) ? kNoHold : r.token);
        if (!p || r.token == 0 || p->parkedReadToken != r.token) {
            (void)s.takePendingResume(r.token);   // orphaned: drop it
            return;
        }
        p->parkedReadToken = 0;
        p->parkedReadCounted = false;
        p->readLock = false;
        if (p->pipeOutId) {
            // A pipe's read has no resume closure to complete. Its chunk goes to `readQ`, where the pipe takes it.
            if (r.err) {
                if (p->r == RState::Open) {
                    p->r = RState::Errored;
                    p->rReason = channelFailure(p, r);
                }
                p->channel->shutdown();
            } else if (r.eof) {
                if (p->r == RState::Open) p->r = RState::Closed;
                p->channel->close(0);
            } else if (!r.bytes.empty()) {
                HPointer v = r.text ? alloc::allocStringFromUTF8(r.bytes) : makeBytes(r.bytes);
                if (StreamPair* q = t.find(id)) q->readQ.push_back(QVal{enc(v), 0});   // no allocation in between
            }
            pumpStream(id);
            return;
        }
        if (r.err) {
            if (p->r == RState::Open) {
                p->r = RState::Errored;
                p->rReason = channelFailure(p, r);
            }
            int kind = p->r == RState::Closed ? kSErrClosed : kSErrCancelled;
            std::string reason = p->r == RState::Errored ? p->rReason : std::string();
            p->channel->shutdown();
            completeErr(r.token, false, kind, reason);
        } else if (r.eof) {
            p->r = RState::Closed;
            p->channel->close(0);   // token 0: nobody waits for the result
            completeErr(r.token, false, kSErrClosed, "");
        } else {
            HPointer v = r.text ? alloc::allocStringFromUTF8(r.bytes) : makeBytes(r.bytes);
            Elm::StackRootGuard g(&v);
            completeOk(r.token, false, v);
        }
        pumpStream(id);
        return;
    }

    case ChannelResult::Op::Write: {
        HoldRelease release(r.token);
        bool found = false;
        if (p) {
            for (auto it = p->writeQ.begin(); it != p->writeQ.end(); ++it) {
                if (it->token == r.token) {
                    p->writeQ.erase(it);
                    found = true;
                    break;
                }
            }
        }
        if (!found) {
            (void)s.takePendingResume(r.token);
            return;
        }
        if (r.err) {
            if (p->w != WState::Errored) {
                p->w = WState::Errored;
                p->wReason = channelFailure(p, r);
                p->r = RState::Errored;
                p->rReason = p->wReason;
                p->channel->shutdown();
            }
            std::string reason = p->wReason;
            completeErr(r.token, false, kSErrCancelled, reason);
        } else {
            completeOk(r.token, false, alloc::unit());
        }
        pumpStream(id);
        return;
    }

    case ChannelResult::Op::Close: {
        if (r.token == 0) return;   // the close of a source's channel, which nobody waits for
        HoldRelease release(r.token);
        if (!p || p->closeToken != r.token) {
            (void)s.takePendingResume(r.token);
            return;
        }
        p->closeToken = 0;
        p->closeCounted = false;
        if (p->w == WState::Errored) {
            std::string reason = p->wReason;
            completeErr(r.token, false, kSErrCancelled, reason);
        } else if (r.err) {
            p->w = WState::Errored;
            p->wReason = channelFailure(p, r);
            std::string reason = p->wReason;
            completeErr(r.token, false, kSErrCancelled, reason);
        } else {
            p->w = WState::Closed;
            if (p->r == RState::Open) p->r = RState::Closed;
            completeOk(r.token, false, alloc::unit());
        }
        pumpStream(id);
        return;
    }
    }
}

} // namespace

// ---------------------------------------------------------------------------
// Value-mapped pairs
// ---------------------------------------------------------------------------

namespace {

/// Returns a new `( Int tag, String, Bytes )` for the chunk `c`, with the Int raw. A text chunk gives its String and
/// empty Bytes, any other chunk "" and its Bytes. Allocates; the result is unrooted.
HPointer wireTuple(const ChannelResult& c) {
    HPointer str = alloc::listNil(), bytes = alloc::listNil();
    Elm::StackRootGuard g(&str, &bytes);
    str = c.text ? alloc::allocStringFromUTF8(c.bytes) : alloc::emptyString();
    bytes = c.text ? alloc::emptyBytes() : makeBytes(c.bytes);
    return alloc::tuple3(alloc::unboxedInt(c.tag), alloc::boxed(str), alloc::boxed(bytes), 0x1);
}

/// Maps the oldest raw chunk of MappedSource `id` through its `fromWire` closure and appends the result to
/// `readQ`. Does nothing if the pair is missing or has no raw chunk, and drops the result if the pair is erased during
/// the call. Calls Elm.
void mapHead(int64_t id) {
    ChannelResult c;
    HPointer fn = alloc::listNil();
    {
        StreamPair* p = streamTable().find(id);
        if (!p || p->rawQ.empty()) return;
        c = std::move(p->rawQ.front());
        p->rawQ.pop_front();
        fn = dec(p->mapFnEnc);
    }
    HPointer arg = alloc::listNil(), res = alloc::listNil();
    Elm::StackRootGuard g(&fn, &arg, &res);
    arg = wireTuple(c);
    res = Scheduler::callClosure1(fn, arg);   // may collect and re-enter the table
    StreamPair* p = streamTable().find(id);
    if (!p) return;
    p->readQ.push_back(QVal{enc(res), 0});   // no allocation since the call
}

/// Hands the subscription reader of pair `id` every raw chunk waiting for it. Then, if the readable side has ended,
/// tells the reader so, once, and pumps the pair so that it can be erased; otherwise requests the next read-ahead. If
/// the reader has been detached, by itself for example, pumps the pair for its ordinary consumers instead. Runs from
/// the channel drain.
void feedReader(int64_t id) {
    for (;;) {
        StreamPair* p = streamTable().find(id);
        if (!p) return;
        if (!p->reader) {
            pumpStream(id);
            return;
        }
        ReaderFn fn = p->reader;
        void* ctx = p->readerCtx;
        if (!p->rawQ.empty()) {
            ChannelResult c = std::move(p->rawQ.front());
            p->rawQ.pop_front();
            fn(id, c, ctx);   // may call Elm: `p` is dead from here
            continue;
        }
        if (p->r != RState::Open) {
            if (!p->readerEndSent) {
                p->readerEndSent = true;
                ChannelResult c;
                c.channelId = p->channel ? p->channel->id() : 0;
                c.op = ChannelResult::Op::Read;
                if (p->r == RState::Closed) {
                    c.eof = true;
                } else {
                    c.err = p->rErrno != 0 ? p->rErrno : EIO;
                    c.reason = p->rReason;
                }
                fn(id, c, ctx);
                continue;
            }
            pumpStream(id);
            return;
        }
        streamMappedMaybeRead(id);
        return;
    }
}

/// Applies the read result `r` to MappedSource `id`, which must exist.
///
/// The kick `attachReader` posted feeds the reader. The read-ahead's result releases the hold a pipe gave it and, if
/// the readable side is still Open, records an end or a failure or keeps the chunk in `rawQ`. It then feeds an attached
/// reader, unless a kick is on its way to do so, or else pumps the pair. Any other result is stale and is dropped.
void mappedReadResult(int64_t id, ChannelResult& r) {
    auto& s = Scheduler::instance();
    StreamPair* p = streamTable().find(id);
    if (r.token != 0 && r.token == p->readerKick) {
        p->readerKick = 0;
        feedReader(id);
        return;
    }
    if (r.token == 0 || r.token != p->readInFlight) {
        (void)s.takePendingResume(r.token);
        return;
    }
    HoldRelease release(p->readInFlightHold);
    p->readInFlight = 0;
    p->readInFlightHold = kNoHold;
    if (r.err) {
        if (p->r == RState::Open) {
            p->r = RState::Errored;
            p->rReason = channelFailure(p, r);
            p->rErrno = r.err;
        }
        if (p->channel) p->channel->shutdown();
    } else if (r.eof) {
        if (p->r == RState::Open) p->r = RState::Closed;
        if (p->channel) p->channel->close(0);   // token 0: nobody waits for the result
    } else if (p->r == RState::Open) {
        p->rawQ.push_back(std::move(r));
    }
    if (p->reader && !p->readerKick) {
        feedReader(id);
    } else {
        pumpStream(id);
    }
}

} // namespace

void streamMappedMaybeRead(int64_t id) {
    StreamPair* p = streamTable().find(id);
    if (!p || p->kind != StreamKind::MappedSource || !p->channel) return;
    if (p->r != RState::Open || p->readInFlight || p->readerKick) return;
    if (!p->rawQ.empty() || !p->readQ.empty()) return;   // one chunk is already ahead
    uint64_t tok = streamUncountedToken();
    p->readInFlight = tok;
    if (p->pipeOutId != 0)   // no parked read holds the program for a pipe
        p->readInFlightHold = Scheduler::instance().acquireHold(HoldKind::Task, "Stream.mappedReadAhead");
    p->channel->requestRead(tok, kChannelReadChunk);
}

void streamMapForSink(uint64_t toWireEnc, QVal value, int64_t& tag, bool& text,
                      std::string& bytes) {
    HPointer fn = dec(toWireEnc), res = alloc::listNil();
    Elm::StackRootGuard g(&fn, &res);
    // `callClosureBoxed` roots a `value` of kind 0 for the call, and it is not used afterwards.
    const Elm::Platform::KSlot arg[1] = {argOf(value)};
    res = Elm::Platform::callClosureBoxed(fn, arg, 1);   // may collect and re-enter the table
    // Decode ( Int, String, Bytes ) without allocating.
    Tuple3* t3 = asTuple3(res);
    u32 ub = t3->header.unboxed;
    if (Elm::tupleFieldKind(ub, 0) == 1) {
        tag = t3->a.i;
    } else {
        tag = static_cast<ElmInt*>(Allocator::resolveFast(t3->a.p))->value;
    }
    std::string str = toStdString(t3->b.p);
    if (!str.empty()) {
        text = true;
        bytes = std::move(str);
    } else {
        text = false;
        bytes = toStdBytes(asTuple3(res)->c.p);
    }
}

int64_t createMappedSource(ByteChannel* channel, uint64_t fromWireEnc) {
    auto& t = streamTable();
    StreamPair p;
    p.kind = StreamKind::MappedSource;
    p.channel.reset(channel);
    p.w = WState::Closed;   // no writable side
    p.readCap = 1;
    p.mapFnEnc = fromWireEnc;
    uint64_t chan = channel->id();
    int64_t id = t.insert(std::move(p));
    channelPairs()[chan] = id;
    streamMappedMaybeRead(id);
    return id;
}

int64_t createMappedSink(ByteChannel* channel, uint64_t toWireEnc) {
    int64_t id = insertChannelPair(StreamKind::ChannelSink, channel);
    if (StreamPair* p = streamTable().find(id)) p->mapFnEnc = toWireEnc;
    return id;
}

bool attachReader(int64_t pairId, ReaderFn fn, void* ctx) {
    StreamPair* p = streamTable().find(pairId);
    if (!p || p->kind != StreamKind::MappedSource || !fn) return false;
    if (p->reader || p->readLock || p->pipedOut) return false;
    if (!p->readQ.empty()) return false;   // already mapped, so `fn` could not take them
    p->reader = fn;
    p->readerCtx = ctx;
    if (!p->rawQ.empty() || p->r != RState::Open) {
        // Chunks already read, or the end, are handed over later, by the channel drain: a *kick*, a result posted
        // here with an uncounted token, makes it call `feedReader`.
        if (!p->readerKick && p->channel) {
            p->readerKick = streamUncountedToken();
            ChannelResult kick;
            kick.channelId = p->channel->id();
            kick.token = p->readerKick;
            kick.op = ChannelResult::Op::Read;
            postChannelResult(std::move(kick));
        }
    } else {
        streamMappedMaybeRead(pairId);
    }
    return true;
}

void detachReader(int64_t pairId) {
    StreamPair* p = streamTable().find(pairId);
    if (!p || !p->reader) return;
    p->reader = nullptr;
    p->readerCtx = nullptr;
    streamMappedMaybeRead(pairId);
}

// ---------------------------------------------------------------------------
// C++ API
// ---------------------------------------------------------------------------

int64_t createChannelSource(ByteChannel* channel) {
    return insertChannelPair(StreamKind::ChannelSource, channel);
}

int64_t createTextChannelSink(ByteChannel* channel) {
    int64_t id = insertChannelPair(StreamKind::ChannelSink, channel);
    if (StreamPair* p = streamTable().find(id)) p->textSink = true;
    return id;
}

void discardReadable(int64_t id) { streamCancelReadableNow(id, std::string()); }

void discardWritable(int64_t id) {
    StreamPair* p = streamTable().find(id);
    if (!p || p->w == WState::Closed || p->w == WState::Errored) return;
    std::vector<TokenRef> toFail;
    p->w = WState::Closed;   // there is no reason to record, so not Errored
    drainWriteSide(p, toFail);
    if (p->kind == StreamKind::ChannelSink && p->channel) p->channel->shutdown();
    failAll(toFail, std::string());
    pumpStream(id);
}

int64_t createChannelSink(ByteChannel* channel) {
    return insertChannelPair(StreamKind::ChannelSink, channel);
}

namespace {

/// Returns the fd to build the channel on: `fd` itself when the stream owns it, for fds 0 to 2 (which `FdChannel` never
/// closes), and always on Windows; otherwise a new close-on-exec duplicate numbered 3 or above, or -1 if duplicating
/// fails. A negative `fd` gives a negative result.
int channelFd(int fd, bool owns) {
#ifdef _WIN32
    (void)owns;
    return fd;
#else
    if (owns || fd <= 2) return fd;
    int d = ::fcntl(fd, F_DUPFD_CLOEXEC, 3);
    return d;
#endif
}

} // namespace

int64_t createFdSource(int fd, bool owns, const char* origin) {
    (void)streamTable();   // installs the dispatch, without which results are discarded
    int cfd = channelFd(fd, owns);
    if (cfd < 0) return 0;
    FdChannelOptions o;
    o.origin = origin;
    o.nonBlocking = owns && cfd > 2;   // a shared description must keep its blocking mode
    return createChannelSource(new FdChannel(cfd, o));
}

int64_t createFdSink(int fd, bool owns, const char* origin) {
    (void)streamTable();
    int cfd = channelFd(fd, owns);
    if (cfd < 0) return 0;
    FdChannelOptions o;
    o.origin = origin;
    o.nonBlocking = owns && cfd > 2;
    return createChannelSink(new FdChannel(cfd, o));
}

// ---------------------------------------------------------------------------
// Kernel bodies
// ---------------------------------------------------------------------------

// Payload tuple2( Int readCap, Int writeCap ), kind mask 0x5 (2 bits per slot: 0 boxed, 1 Int, 2 Float, 3 Char).
// Capacities below 1 are raised to 1.
HPointer streamIdentityBody(HPointer captured) {
    ECO_SYSTEM_BODY_GUARD(Never,
        int64_t readCap, writeCap;
        {
            Tuple2* tp = asTuple2(captured);
            readCap = tp->a.i;
            writeCap = tp->b.i;
        }
        StreamPair p;
        p.kind = StreamKind::Identity;
        p.readCap = static_cast<size_t>(readCap < 1 ? 1 : readCap);
        p.writeCap = static_cast<size_t>(writeCap < 1 ? 1 : writeCap);
        int64_t id = streamTable().insert(std::move(p));
        return succeedInt(id);
    )
}

// Payload tuple2( tuple2( fn, state ), tuple2( Int readCap, Int writeCap ) ), kind masks 0 outside and 0x5 for the
// capacities. The state may be boxed or a raw Int, Float or Char, and is kept in its own kind. A negative read capacity
// becomes 0, which makes the pair a rendezvous; a write capacity below 1 becomes 1. The fn and state words go into the
// table, where the collector finds them, before the result allocates.
HPointer streamCustomBody(HPointer captured) {
    ECO_SYSTEM_BODY_GUARD(Never,
        StreamPair p;
        p.kind = StreamKind::Custom;
        {
            Tuple2* outer = asTuple2(captured);
            HPointer fnState = outer->a.p;
            HPointer caps = outer->b.p;
            Tuple2* fs = asTuple2(fnState);
            p.customFnEnc = enc(fs->a.p);
            std::memcpy(&p.customStateEnc, &fs->b, sizeof p.customStateEnc);
            p.customStateKind = static_cast<uint8_t>(Elm::tupleFieldKind(fs->header.unboxed, 1));
            Tuple2* c = asTuple2(caps);
            p.readCap = static_cast<size_t>(c->a.i < 0 ? 0 : c->a.i);
            p.writeCap = static_cast<size_t>(c->b.i < 1 ? 1 : c->b.i);
        }
        int64_t id = streamTable().insert(std::move(p));
        return succeedInt(id);
    )
}

namespace {

/// Adds a Codec pair running `codec`, with read and write capacities of 1, and returns a Task that succeeds with its
/// id. Allocates.
HPointer insertCodecPair(CodecPtr codec) {
    StreamPair p;
    p.kind = StreamKind::Codec;
    p.readCap = 1;
    p.writeCap = 1;
    p.codec = std::move(codec);
    int64_t id = streamTable().insert(std::move(p));
    return succeedInt(id);
}

} // namespace

HPointer streamTextEncoderBody(HPointer) {
    ECO_SYSTEM_BODY_GUARD(Never,
        return insertCodecPair(newTextEncoder());
    )
}

HPointer streamTextDecoderBody(HPointer) {
    ECO_SYSTEM_BODY_GUARD(Never,
        return insertCodecPair(newTextDecoder());
    )
}

// Payload: a raw Int, the `algorithm` of `newZlibCodec`.
HPointer streamCompressorBody(uint64_t captured) {
    ECO_SYSTEM_BODY_GUARD(Never,
        int algorithm = static_cast<int>(static_cast<int64_t>(captured));
        return insertCodecPair(newZlibCodec(/*compress=*/true, algorithm));
    )
}

// Payload: a raw Int, the `algorithm` of `newZlibCodec`.
HPointer streamDecompressorBody(uint64_t captured) {
    ECO_SYSTEM_BODY_GUARD(Never,
        int algorithm = static_cast<int>(static_cast<int64_t>(captured));
        return insertCodecPair(newZlibCodec(/*compress=*/false, algorithm));
    )
}

namespace {

/// Reads the next value of the pair whose id is the raw Int `captured`, for `read` and `readChunk`. With `carryFirst`,
/// the bytes `Stream.readLine` has left in the carry come first, all of them as one Bytes value.
///
/// Answers at once, and returns Unit, when it can: with Locked if the side is in use, with the carry or the next
/// buffered value, with Closed for a missing pair or a side that has ended, or with the reason of an Errored side,
/// also for a pair erased since if its reason is still kept. A MappedSource's chunk read ahead is mapped first, which
/// calls Elm.
///
/// Otherwise parks the task and returns its kill handle. A park on a channel or mapped source holds the program alive;
/// one on an in-memory pair does not. On a ChannelSource the park issues a channel read, unless a withdrawn read is
/// still in flight, whose result then answers this one.
HPointer readImpl(uint64_t captured, HPointer resume, bool carryFirst) {
    uint64_t token = 0;
    bool counted = false;
    ECO_SYSTEM_ASYNC_GUARD(SErr, resume, token, counted,
        int64_t id = static_cast<int64_t>(captured);
        auto& sched = Scheduler::instance();
        StreamPair* p = streamTable().find(id);
        if (!p) return resumeNow(resume, missingReadFailure(id));
        if (streamReadLocked(p)) return resumeNow(resume, failSErr(kSErrLocked, ""));
        if (carryFirst && p->carryPos < p->carry.size()) {
            std::string rest = p->carry.substr(p->carryPos);
            p->carry.clear();
            p->carryPos = 0;
            return resumeNow(resume, succeed(makeBytes(rest)));
        }
        if (p->kind == StreamKind::MappedSource && p->readQ.empty() && !p->rawQ.empty()) {
            mapHead(id);
            p = streamTable().find(id);
            if (!p) return resumeNow(resume, missingReadFailure(id));
        }
        if (!p->readQ.empty()) {
            QVal v = p->readQ.front();
            p->readQ.pop_front();
            HPointer vh = v.kind == 0 ? dec(v.bits) : alloc::listNil();
            Elm::StackRootGuard g(&vh);
            pumpStream(id);   // the room may let a write through; allocates
            if (v.kind == 0) v.bits = enc(vh);
            return resumeNow(resume, succeedSlot(v));
        }
        if (p->r == RState::Closed) return resumeNow(resume, failSErr(kSErrClosed, ""));
        if (p->r == RState::Errored) {
            std::string reason = p->rReason;
            return resumeNow(resume, failSErr(kSErrCancelled, reason));
        }
        if (p->kind == StreamKind::ChannelSource) {
            token = sched.parkResume(resume, HoldKind::Task, "Stream.read");
            counted = true;
            p->parkedReadCounted = true;
        } else if (p->kind == StreamKind::MappedSource) {
            // The read-ahead has no hold of its own, so the parked read takes one.
            token = sched.parkResume(resume, HoldKind::Task, "Stream.readMapped");
            counted = true;
            p->parkedReadCounted = true;
        } else {
            token = sched.registerPendingResume(resume);   // in memory: no outside work to hold for
        }
        // The kill handle is made before the pair names the token: making it allocates, and if that throws, the guard
        // completes the task with a failure and releases the hold, so the token must not still be parked on the pair.
        HPointer kill = makeKillHandle(token, &cancelParkedRead);
        Elm::StackRootGuard kg(&kill);
        p = streamTable().find(id);
        p->readLock = true;
        p->parkedReadToken = token;
        if (p->kind == StreamKind::ChannelSource && p->chanReadTok == 0) {
            p->chanReadTok = token;
            p->channel->requestRead(token, kChannelReadChunk);
        }
        pumpStream(id);   // for a MappedSource, issues the read-ahead if one is due
        return kill;
    )
}

} // namespace

HPointer streamReadBody(uint64_t captured, HPointer resume) {
    return readImpl(captured, resume, /*carryFirst=*/true);
}

HPointer streamReadChunkBody(uint64_t captured, HPointer resume) {
    return readImpl(captured, resume, /*carryFirst=*/false);
}

// Payload tuple2( Int atEnd, Int id ), kind mask 0x5, with `atEnd` 0 or 1. Succeeds with Just the Bytes of the next
// line of the carry, without its "\n" and without a "\r" just before it. When no newline is left, succeeds with Just
// the rest of the carry, unaltered, if `atEnd` is set, and with Nothing otherwise. A missing pair or an empty carry
// gives Nothing.
HPointer streamCarryLineBody(HPointer captured) {
    ECO_SYSTEM_BODY_GUARD(Never,
        int64_t atEnd = 0, id = 0;
        {
            Tuple2* t = asTuple2(captured);
            atEnd = t->a.i;
            id = t->b.i;
        }
        StreamPair* p = streamTable().find(id);
        if (!p || p->carryPos >= p->carry.size()) return succeed(alloc::nothing());  // ordinary Maybe: Maybe Bytes, a kernel-owned payload
        std::string line;
        const char* base = p->carry.data() + p->carryPos;
        size_t avail = p->carry.size() - p->carryPos;
        const void* nl = std::memchr(base, '\n', avail);
        if (nl) {
            size_t len = static_cast<const char*>(nl) - base;
            line.assign(base, len);
            p->carryPos += len + 1;
            if (!line.empty() && line.back() == '\r') line.pop_back();
        } else if (atEnd != 0) {
            line.assign(base, avail);
            p->carryPos = p->carry.size();
        } else {
            return succeed(alloc::nothing());  // ordinary Maybe: Maybe Bytes, a kernel-owned payload
        }
        bool drained = false;
        if (p->carryPos >= p->carry.size()) {
            p->carry.clear();
            p->carryPos = 0;
            drained = true;
        } else if (p->carryPos > p->carry.size() / 2) {
            p->carry.erase(0, p->carryPos);
            p->carryPos = 0;
        }
        if (drained) maybeErase(id);   // an ended pair may have been waiting for this
        HPointer bytes = makeBytes(line);
        // ordinary Maybe: Maybe Bytes, a kernel-owned payload
        return succeed(alloc::just(alloc::boxed(bytes), true));   // `just` roots `bytes`
    )
}

// Payload tuple2( Bytes, Int id ), kind mask 0x4. Succeeds with Unit.
HPointer streamCarryAppendBody(HPointer captured) {
    ECO_SYSTEM_BODY_GUARD(Never,
        HPointer b = alloc::listNil();
        int64_t id = 0;
        payloadBoxedAndId(captured, b, id);
        std::string data = toStdBytes(b);
        if (StreamPair* p = streamTable().find(id)) p->carry.append(data);
        return succeedUnit();
    )
}

namespace {

/// Writes a value to a pair, for `write` and, with `isEnqueue`, for `enqueue`, and returns Unit. The payload `captured`
/// is tuple2( value, Int id ), with the value in its own kind. If it parks the task, it sets `token`, and also
/// `counted` if the park holds the program alive, for the caller's `ECO_SYSTEM_ASYNC_GUARD`.
///
/// Fails at once, with Locked if the writable side is in use; with the closed reason for a missing pair, a source, or a
/// side that is Closing or Closed; and with its reason for an Errored side, also for a pair erased since if its reason
/// is still kept.
///
/// On a channel sink the value becomes one channel write, through the Elm closure first on a mapped sink, and the
/// request holds the program alive until the channel answers it. A write parks until then, and an enqueue succeeds at
/// once.
///
/// On an in-memory pair nothing is held. A write parks until its value is transformed, and an enqueue succeeds once its
/// value is accepted. When `writeQ` is full, either one parks to wait for room, and holds the write lock meanwhile.
HPointer writeOrEnqueue(HPointer captured, HPointer& resume, uint64_t& token,
                        bool& counted, bool isEnqueue) {
    QVal v;
    int64_t id = 0;
    payloadAndId(captured, v, id);
    auto& sched = Scheduler::instance();
    StreamPair* p = streamTable().find(id);
    if (!p) return resumeNow(resume, failSErr(kSErrCancelled, missingWriteReason(id)));
    if (streamWriteLocked(p)) return resumeNow(resume, failSErr(kSErrLocked, ""));
    if (p->w == WState::Closing || p->w == WState::Closed) {
        return resumeNow(resume, failSErr(kSErrCancelled, kWritableClosed));
    }
    if (p->w == WState::Errored) {
        std::string reason = p->wReason;
        return resumeNow(resume, failSErr(kSErrCancelled, reason));
    }

    if (p->kind == StreamKind::ChannelSink && p->mapFnEnc) {
        int64_t tag = 0;
        bool text = false;
        std::string bytes;
        streamMapForSink(p->mapFnEnc, v, tag, text, bytes);
        p = streamTable().find(id);
        if (!p) return resumeNow(resume, failSErr(kSErrCancelled, missingWriteReason(id)));
        if (p->w != WState::Open) {
            std::string reason = p->w == WState::Errored ? p->wReason : std::string(kWritableClosed);
            return resumeNow(resume, failSErr(kSErrCancelled, reason));
        }
        uint64_t req;   // `channelDispatch` releases its hold
        if (isEnqueue) {
            req = streamHeldToken("Stream.enqueue");
        } else {
            token = sched.parkResume(resume, HoldKind::Task, "Stream.write");
            req = token;
            counted = true;
        }
        p->writeQ.push_back(PendingWrite{req, 0, true, true});
        p->channel->requestWriteTagged(req, tag, text, std::move(bytes));
        if (isEnqueue) return resumeNow(resume, succeedUnit());
        return alloc::unit();
    }

    if (p->kind == StreamKind::ChannelSink) {
        // A plain channel sink's values are Strings or Bytes, so `v` is of kind 0.
        std::string bytes = p->textSink ? toStdString(dec(v.bits)) : toStdBytes(dec(v.bits));
        uint64_t req;   // `channelDispatch` releases its hold
        if (isEnqueue) {
            req = streamHeldToken("Stream.enqueue");
        } else {
            token = sched.parkResume(resume, HoldKind::Task, "Stream.write");
            req = token;
            counted = true;
        }
        p->writeQ.push_back(PendingWrite{req, 0, true, true});
        p->channel->requestWrite(req, std::move(bytes));
        if (isEnqueue) return resumeNow(resume, succeedUnit());
        return alloc::unit();
    }

    if (p->kind == StreamKind::ChannelSource || p->kind == StreamKind::MappedSource) {
        return resumeNow(resume, failSErr(kSErrCancelled, kWritableClosed));
    }

    // An in-memory pair. Nothing allocates between reading `v` and storing it, so `v` needs no root.
    if (p->writeQ.size() < p->writeCap) {
        if (isEnqueue) {
            p->writeQ.push_back(PendingWrite{0, v.bits, false, false, v.kind});
            pumpStream(id);
            return resumeNow(resume, succeedUnit());
        }
        token = sched.registerPendingResume(resume);
        p->writeQ.push_back(PendingWrite{token, v.bits, true, false, v.kind});
        pumpStream(id);
        return alloc::unit();
    }
    token = sched.registerPendingResume(resume);
    p->writeLock = true;
    p->waitingForRoom.push_back(PendingWrite{token, v.bits, !isEnqueue, false, v.kind});
    pumpStream(id);
    return alloc::unit();
}

} // namespace

HPointer streamWriteBody(HPointer captured, HPointer resume) {
    uint64_t token = 0;
    bool counted = false;
    ECO_SYSTEM_ASYNC_GUARD(SErr, resume, token, counted,
        return writeOrEnqueue(captured, resume, token, counted, /*isEnqueue=*/false);
    )
}

HPointer streamEnqueueBody(HPointer captured, HPointer resume) {
    uint64_t token = 0;
    bool counted = false;
    ECO_SYSTEM_ASYNC_GUARD(SErr, resume, token, counted,
        return writeOrEnqueue(captured, resume, token, counted, /*isEnqueue=*/true);
    )
}

// Payload: a raw Int, the pair's id. A ChannelSink's close parks, holding the program alive, until the channel answers
// it. An in-memory pair closes at once when nothing is queued, unless it is a codec, which must be flushed; otherwise
// the close parks, holding nothing, until the queued writes are through.
HPointer streamCloseWritableBody(uint64_t captured, HPointer resume) {
    uint64_t token = 0;
    bool counted = false;
    ECO_SYSTEM_ASYNC_GUARD(SErr, resume, token, counted,
        int64_t id = static_cast<int64_t>(captured);
        auto& sched = Scheduler::instance();
        StreamPair* p = streamTable().find(id);
        if (!p) return resumeNow(resume, failSErr(kSErrCancelled, missingWriteReason(id)));
        if (streamWriteLocked(p)) return resumeNow(resume, failSErr(kSErrLocked, ""));
        if (p->w == WState::Closing || p->w == WState::Closed ||
            p->kind == StreamKind::ChannelSource || p->kind == StreamKind::MappedSource) {
            return resumeNow(resume, failSErr(kSErrCancelled, kWritableClosed));
        }
        if (p->w == WState::Errored) {
            std::string reason = p->wReason;
            return resumeNow(resume, failSErr(kSErrCancelled, reason));
        }
        p->w = WState::Closing;
        if (p->kind == StreamKind::ChannelSink) {
            token = sched.parkResume(resume, HoldKind::Task, "Stream.closeWritable");
            counted = true;
            p->closeToken = token;
            p->closeCounted = true;
            p->channel->close(token);
            return alloc::unit();
        }
        if (p->writeQ.empty() && p->waitingForRoom.empty() && p->kind != StreamKind::Codec) {
            p->w = WState::Closed;
            if (p->r == RState::Open) p->r = RState::Closed;
            pumpStream(id);   // completes a parked read with Closed
            return resumeNow(resume, succeedUnit());
        }
        token = sched.registerPendingResume(resume);
        p->closeToken = token;
        pumpStream(id);
        return alloc::unit();
    )
}

void streamCancelReadableNow(int64_t id, const std::string& reason) {
    StreamPair* p = streamTable().find(id);
    if (!p) return;
    std::vector<TokenRef> toFail;
    if (p->r == RState::Open) p->r = RState::Closed;
    p->readQ.clear();
    p->rawQ.clear();
    if (p->w == WState::Open || p->w == WState::Closing) {
        p->w = WState::Errored;
        p->wReason = reason;
        drainWriteSide(p, toFail);
    }
    if ((p->kind == StreamKind::ChannelSource || p->kind == StreamKind::MappedSource) && p->channel) {
        p->channel->shutdown();
    }
    failAll(toFail, reason);
    pumpStream(id);
}

void streamCancelWritableNow(int64_t id, const std::string& reason) {
    StreamPair* p = streamTable().find(id);
    if (!p) return;
    if (p->w == WState::Closed || p->w == WState::Errored) return;
    std::vector<TokenRef> toFail;
    errorPair(p, reason, toFail);
    if (p->kind == StreamKind::ChannelSink && p->channel) p->channel->shutdown();
    failAll(toFail, reason);
    pumpStream(id);
}

// Payload tuple2( String reason, Int id ), kind mask 0x4. Succeeds for a missing pair.
HPointer streamCancelReadableBody(HPointer captured) {
    ECO_SYSTEM_BODY_GUARD(SErr,
        HPointer reasonHP = alloc::listNil();
        int64_t id = 0;
        payloadBoxedAndId(captured, reasonHP, id);
        std::string reason = toStdString(reasonHP);
        StreamPair* p = streamTable().find(id);
        if (!p) return succeedUnit();
        if (streamReadLocked(p)) return failSErr(kSErrLocked, "");
        streamCancelReadableNow(id, reason);
        return succeedUnit();
    )
}

// Payload tuple2( String reason, Int id ), kind mask 0x4. Succeeds for a missing pair.
HPointer streamCancelWritableBody(HPointer captured) {
    ECO_SYSTEM_BODY_GUARD(SErr,
        HPointer reasonHP = alloc::listNil();
        int64_t id = 0;
        payloadBoxedAndId(captured, reasonHP, id);
        std::string reason = toStdString(reasonHP);
        StreamPair* p = streamTable().find(id);
        if (!p) return succeedUnit();
        if (streamWriteLocked(p)) return failSErr(kSErrLocked, "");
        streamCancelWritableNow(id, reason);
        return succeedUnit();
    )
}

// ---------------------------------------------------------------------------
// UTF-8 validation
// ---------------------------------------------------------------------------

bool isValidUtf8(const std::string& s) {
    const auto* b = reinterpret_cast<const unsigned char*>(s.data());
    size_t n = s.size(), i = 0;
    while (i < n) {
        unsigned char c = b[i];
        if (c < 0x80) { ++i; continue; }
        size_t len;
        uint32_t cp;
        if (c >= 0xC2 && c <= 0xDF) { len = 2; cp = c & 0x1F; }
        else if (c >= 0xE0 && c <= 0xEF) { len = 3; cp = c & 0x0F; }
        else if (c >= 0xF0 && c <= 0xF4) { len = 4; cp = c & 0x07; }
        else return false;   // continuation byte, C0/C1, F5..FF
        if (i + len > n) return false;   // truncated
        for (size_t k = 1; k < len; ++k) {
            unsigned char cc = b[i + k];
            if ((cc & 0xC0) != 0x80) return false;
            cp = (cp << 6) | (cc & 0x3F);
        }
        if (len == 3 && (cp < 0x800 || (cp >= 0xD800 && cp <= 0xDFFF))) return false;
        if (len == 4 && (cp < 0x10000 || cp > 0x10FFFF)) return false;
        i += len;
    }
    return true;
}

} // namespace Eco::System
