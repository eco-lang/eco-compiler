//===- StreamPipe.cpp - pipeThrough / pipeTo for the eco/system streams ---===//
//
// A program often wants everything that comes out of one stream to go into another. A *pipe* does that without Elm
// reading and writing each value: it moves values from the readable side of one pair, `src`, into the writable side of
// another, `dst`, until one of the two ends. This file implements the pipes behind `Stream.pipeThrough`,
// `Stream.pipeTo` and the C++ `pipeStreams`.
//
// While a pipe runs, both sides are its own. It sets `StreamPair::pipedOut` on `src` and `pipedIn` on `dst`, so a read,
// write, close, cancel or second pipe that Elm asks for on them fails with Locked, and it counts in both pairs'
// `pipeRefs`, so that neither is erased. Bytes that `Stream.readLine` has kept in `src`'s carry are outside this: the
// pipe does not move them, and taking a line from them does not check the lock.
//
// A pipe has no thread or callback of its own. It is an item on the pump's work list (`streamSchedulePipe`), and
// pumping either pair puts it back there, so a chain of pipes is driven by one loop instead of by recursion.
// `streamRunPipe` runs a pipe. It takes the first of these steps that applies, and starts again after a step that
// moved a value or began to close `dst`:
//   1. The pipe has begun to close `dst`: it succeeds once `dst` is Closed, fails with `dst`'s reason if `dst` is
//      Errored, and otherwise goes on waiting.
//   2. `dst` is missing or not Open: the pipe fails, and `src` is cancelled. The reason is `dst`'s own if it is
//      Errored, or was when it was erased and the reason is still kept, and `kWritableClosed` otherwise.
//   3. `src` is Errored, or was when it was erased and the reason is still kept: the pipe fails with that reason, and
//      `dst` is cancelled with it. Values an in-memory `src` had queued were dropped when it became Errored.
//   4. `src` has a value in `readQ` and `dst` has room: the value is moved. For a channel sink it becomes a channel
//      write, and for a mapped sink the Elm closure is applied to it first. If `dst` ends during that call, the value
//      is lost.
//   5. `src` is missing, or Closed and drained: the pipe begins to close `dst`.
//   6. `dst` has room: `src` is made to produce a value. An in-memory source with a value in `writeQ` is pumped. A
//      MappedSource has its waiting chunk mapped or its read-ahead issued. A ChannelSource gets a channel read, unless
//      one is in flight already. `Stream.cpp` puts a non-empty chunk that the read brings into `readQ`.
// When a pipe ends in step 2 or 3, it is removed and its `pipeTo` task completed before the other side is cancelled.
// Only a `pipeTo` task is told how a pipe ended; `pipeThrough` and `pipeStreams` report no more than that it started.
//
// Step 6 relies on a pipe whose `dst` has room counting as a waiting reader of `src` (`streamPipeDemand`). Without a
// waiting reader, a pump neither lets a value through to a `readQ` of capacity 0 nor maps a MappedSource's waiting
// chunk.
//
// The pipe table holds ids, a resume token and a flag, and no heap words, so the collector need not scan it. The resume
// closure of a `pipeTo` task is kept by the Scheduler under the token.
//
// Liveness. A channel read, write or close that a pipe asks for carries a hold (`streamHeldToken`), which the dispatch
// of the channel's result releases. A MappedSource's read-ahead has no hold in its token. It gets a separate one if it
// is issued while a pipe reads from the source, even when `dst` is full, or if a pipe whose `dst` has room finds it in
// flight without one. A pipe takes no other hold: none for moving values between in-memory pairs, and none for a parked
// `pipeTo` task.
//
// Everything here runs on the eco thread.
//
//===----------------------------------------------------------------------===//

#include "eco-system/Stream/Stream.hpp"
#include "eco-system/Stream/StreamTable.hpp"

#include <string>
#include <unordered_map>
#include <utility>

namespace Eco::System {

namespace {

/// The most bytes a pipe asks for in one channel read of a ChannelSource.
constexpr size_t kPipeReadChunk = 64 * 1024;

/// One running pipe: the ids of the pairs it connects, either of which may be missing from the stream table, and how
/// far it has got.
struct Pipe {
    int64_t src = 0;
    int64_t dst = 0;
    uint64_t token = 0;        ///< The resume token of the waiting `pipeTo` task; 0 when no task waits.
    bool closingDst = false;   ///< The pipe has begun to close `dst` and waits for the close to finish.
};

/// The running pipes by pipe id, all of them started in heap generation `gen`. `gen` means nothing until `init` is set.
///
/// Ids count up from 1 and are not reused. They must be positive, because 0 stands for no pipe in a `StreamPair` and
/// the pump's work list stores a pipe id negated.
struct PipeTable {
    std::unordered_map<int64_t, Pipe> m;
    int64_t nextId = 1;
    uint64_t gen = 0;
    bool init = false;
};

/// Returns the pipe table, first emptying it if the heap has been reset since the last call. Eco thread only.
///
/// The table is never destroyed, so the reference stays valid, but the next call after a heap reset empties it.
PipeTable& pipes() {
    static auto* t = new PipeTable();
    uint64_t g = Allocator::instance().heapGeneration();
    if (!t->init || t->gen != g) {
        t->init = true;
        t->gen = g;
        t->m.clear();   // their pairs and resume tokens went with the old heap
    }
    return *t;
}

/// Returns whether `d` is Open for writing and has room in `writeQ` with no write waiting for it. Returns false for a
/// null `d`.
bool dstCanAccept(const StreamPair* d) {
    return d && d->w == WState::Open && d->waitingForRoom.empty() &&
           d->writeQ.size() < d->writeCap;
}

/// Queues `v` on `d`'s writable side as an accepted write that no task waits for. On a ChannelSink, the bytes of the
/// String or Bytes `v` are sent as a held channel write instead.
///
/// `d` must have room and must not be a mapped sink. `v` must be current. It needs no root, since nothing here
/// allocates on the Elm heap.
void pushIntoDst(StreamPair* d, QVal v) {
    if (d->kind == StreamKind::ChannelSink) {
        // A plain channel sink's values are Strings or Bytes, so `v` is of kind 0.
        std::string bytes = d->textSink ? toStdString(dec(v.bits)) : toStdBytes(dec(v.bits));
        uint64_t req = streamHeldToken("StreamPipe.write");   // `channelDispatch` releases its hold
        d->writeQ.push_back(PendingWrite{req, 0, true, true});
        d->channel->requestWrite(req, std::move(bytes));
        return;
    }
    d->writeQ.push_back(PendingWrite{0, v.bits, true, false, v.kind});
}

/// Begins to close `d`'s writable side, which must be Open: it becomes Closing, and a ChannelSink's channel is asked to
/// close, under a hold. The close of an in-memory pair is finished by its next pump that finds every write through, so
/// the caller must pump it.
void closeDst(StreamPair* d) {
    d->w = WState::Closing;
    if (d->kind == StreamKind::ChannelSink) {
        uint64_t req = streamHeldToken("StreamPipe.close");   // `channelDispatch` releases its hold
        d->closeToken = req;
        d->closeCounted = true;
        d->channel->close(req);
    }
}

/// Ends pipe `pid`: removes it, gives up both sides, and completes its `pipeTo` task, if any, with Unit if `ok` and
/// otherwise with a Cancelled SErr carrying `reason`. Then adds both pairs to the pump's work list, which is being run,
/// so they are pumped after this returns. Does nothing for an unknown `pid`.
///
/// May allocate, but runs no Elm code: the task is only queued.
void finishPipe(int64_t pid, bool ok, const std::string& reason) {
    auto& pt = pipes();
    auto it = pt.m.find(pid);
    if (it == pt.m.end()) return;
    Pipe pp = it->second;
    pt.m.erase(it);
    auto& t = streamTable();
    if (StreamPair* s = t.find(pp.src); s && s->pipeOutId == pid) {
        s->pipeOutId = 0;
        s->pipedOut = false;
        --s->pipeRefs;
    }
    if (StreamPair* d = t.find(pp.dst); d && d->pipeInId == pid) {
        d->pipeInId = 0;
        d->pipedIn = false;
        --d->pipeRefs;
    }
    if (pp.token) {
        if (ok) streamCompleteOk(pp.token, false, alloc::unit());
        else streamCompleteErr(pp.token, false, kSErrCancelled, reason);
    }
    pumpStream(pp.src);   // with this pipe gone, a pair that has ended may be ready to erase
    pumpStream(pp.dst);
}

/// Adds a pipe from `src` to `dst` that completes the task parked under `token` (0 for none) when it ends, and returns
/// its id. It takes the readable side of `src` and the writable side of `dst`, where those pairs exist; the caller must
/// have checked that neither is locked. The pipe does not run until it is scheduled.
int64_t createPipe(int64_t src, int64_t dst, uint64_t token) {
    auto& pt = pipes();
    int64_t pid = pt.nextId++;
    pt.m.emplace(pid, Pipe{src, dst, token, false});
    auto& t = streamTable();
    if (StreamPair* s = t.find(src)) {
        s->pipedOut = true;
        s->pipeOutId = pid;
        ++s->pipeRefs;
    }
    if (StreamPair* d = t.find(dst)) {
        d->pipedIn = true;
        d->pipeInId = pid;
        ++d->pipeRefs;
    }
    return pid;
}

/// Resumes the running task with `task`, for a body that can answer without parking, and returns Unit for the body to
/// return. `task` must be current, and `resume` must be rooted by the caller.
HPointer resumeNow(HPointer& resume, HPointer task) {
    Elm::StackRootGuard g(&task);
    Scheduler::callClosure1(resume, task);
    return alloc::unit();
}

} // namespace

bool streamPipeDemand(const StreamPair* src) {
    if (!src->pipeOutId) return false;
    auto& pt = pipes();
    auto it = pt.m.find(src->pipeOutId);
    if (it == pt.m.end() || it->second.closingDst) return false;
    return dstCanAccept(streamTable().find(it->second.dst));
}

void streamRunPipe(int64_t pid) {
    auto& t = streamTable();
    for (;;) {
        auto& pt = pipes();
        auto it = pt.m.find(pid);
        if (it == pt.m.end()) return;
        Pipe pp = it->second;   // a copy, since `finishPipe` erases the entry
        StreamPair* s = t.find(pp.src);
        StreamPair* d = t.find(pp.dst);

        // Step 1 of the file comment; the rest follow in order.
        if (pp.closingDst) {
            std::string erasedReason;
            if (!d && streamErasedWriteReason(pp.dst, erasedReason)) {
                finishPipe(pid, false, erasedReason);
            } else if (!d || d->w == WState::Closed) {
                finishPipe(pid, true, "");
            } else if (d->w == WState::Errored) {
                std::string reason = d->wReason;
                finishPipe(pid, false, reason);
            }
            return;
        }

        if (!d || d->w != WState::Open) {
            std::string reason = kWritableClosed;
            if (d && d->w == WState::Errored) reason = d->wReason;
            else if (!d) (void)streamErasedWriteReason(pp.dst, reason);   // leaves `reason` alone if none is kept
            finishPipe(pid, false, reason);
            streamCancelReadableNow(pp.src, reason);
            return;
        }

        std::string srcReason;
        if (s ? s->r == RState::Errored : streamErasedReadReason(pp.src, srcReason)) {
            std::string reason = s ? s->rReason : srcReason;
            finishPipe(pid, false, reason);
            streamCancelWritableNow(pp.dst, reason);
            return;
        }

        if (s && !s->readQ.empty() && dstCanAccept(d) && d->kind == StreamKind::ChannelSink &&
            d->mapFnEnc) {
            // Out of `readQ` the collector no longer finds `v`, but nothing allocates before `streamMapForSink` roots
            // it.
            QVal v = s->readQ.front();
            s->readQ.pop_front();
            int64_t tag = 0;
            bool text = false;
            std::string bytes;
            streamMapForSink(d->mapFnEnc, v, tag, text, bytes);   // calls Elm: `s` and `d` are dead from here
            if (StreamPair* dd = t.find(pp.dst); dd && dd->w == WState::Open && dd->channel) {
                uint64_t req = streamHeldToken("StreamPipe.write");   // `channelDispatch` releases its hold
                dd->writeQ.push_back(PendingWrite{req, 0, true, true});
                dd->channel->requestWriteTagged(req, tag, text, std::move(bytes));
            }
            pumpStream(pp.src);
            pumpStream(pp.dst);
            continue;
        }
        if (s && !s->readQ.empty() && dstCanAccept(d)) {
            QVal v = s->readQ.front();
            s->readQ.pop_front();
            pushIntoDst(d, v);
            pumpStream(pp.src);     // the room in `readQ` may let another value through
            pumpStream(pp.dst);
            continue;
        }

        // `s` is not null after this step.
        bool srcDone = !s || (s->r == RState::Closed && s->readQ.empty() && s->rawQ.empty() &&
                              s->parkedReadToken == 0);
        if (srcDone) {
            it->second.closingDst = true;
            closeDst(d);
            pumpStream(pp.dst);
            continue;
        }

        // An in-memory source. Returns instead of looping, because the pump runs only after this function returns, and
        // then schedules this pipe again.
        if (s->kind != StreamKind::ChannelSource && s->kind != StreamKind::ChannelSink &&
            s->r == RState::Open && s->readQ.empty() && !s->writeQ.empty() && dstCanAccept(d)) {
            pumpStream(pp.src);
            return;
        }

        if (s->kind == StreamKind::MappedSource && s->r == RState::Open && s->readQ.empty() &&
            dstCanAccept(d)) {
            if (!s->rawQ.empty()) {
                pumpStream(pp.src);
            } else if (s->readInFlight && s->readInFlightHold == kNoHold) {
                // Issued before the pipe started, so without a hold. The read's result releases this one.
                s->readInFlightHold = Scheduler::instance().acquireHold(
                    HoldKind::Task, "StreamPipe.mappedReadAhead");
            } else if (!s->readInFlight) {
                streamMappedMaybeRead(pp.src);
            }
            return;
        }

        if (s->kind == StreamKind::ChannelSource && s->r == RState::Open &&
            s->parkedReadToken == 0 && s->readQ.empty() && dstCanAccept(d) && s->channel) {
            uint64_t req = streamHeldToken("StreamPipe.read");   // `channelDispatch` releases its hold
            s->parkedReadToken = req;
            s->parkedReadCounted = true;
            if (s->chanReadTok == 0) {
                s->chanReadTok = req;
                s->channel->requestRead(req, kPipeReadChunk);
            }   // else a withdrawn read is in flight, and its result answers this one
        }
        return;
    }
}

bool pipeStreams(int64_t src, int64_t dst) {
    auto& t = streamTable();
    StreamPair* s = t.find(src);
    StreamPair* d = t.find(dst);
    if ((s && streamReadLocked(s)) || (d && streamWriteLocked(d))) return false;
    int64_t pid = createPipe(src, dst, 0);
    streamSchedulePipe(pid);
    return true;
}

// ---------------------------------------------------------------------------
// Kernel bodies
// ---------------------------------------------------------------------------

// Payload tuple2( Int transformation, Int readable ), kind mask 0x5 (2 bits per slot, 1 for a raw Int).
HPointer streamPipeThroughBody(HPointer captured) {
    ECO_SYSTEM_BODY_GUARD(SErr,
        int64_t dst, src;
        {
            Tuple2* tp = asTuple2(captured);
            dst = tp->a.i;
            src = tp->b.i;
        }
        auto& t = streamTable();
        StreamPair* s = t.find(src);
        StreamPair* d = t.find(dst);
        if ((s && streamReadLocked(s)) || (d && streamWriteLocked(d))) {
            return failSErr(kSErrLocked, "");
        }
        int64_t pid = createPipe(src, dst, 0);
        streamSchedulePipe(pid);
        return succeedUnit();
    )
}

// Payload tuple2( Int writable, Int readable ), kind mask 0x5. The parked task holds nothing, and the pipe may end
// before this returns. There is no kill handle, so killing the task does not stop the pipe.
HPointer streamPipeToBody(HPointer captured, HPointer resume) {
    uint64_t token = 0;
    bool counted = false;
    ECO_SYSTEM_ASYNC_GUARD(SErr, resume, token, counted,
        int64_t dst, src;
        {
            Tuple2* tp = asTuple2(captured);
            dst = tp->a.i;
            src = tp->b.i;
        }
        auto& t = streamTable();
        StreamPair* s = t.find(src);
        StreamPair* d = t.find(dst);
        if ((s && streamReadLocked(s)) || (d && streamWriteLocked(d))) {
            return resumeNow(resume, failSErr(kSErrLocked, ""));
        }
        token = Scheduler::instance().registerPendingResume(resume);
        int64_t pid = createPipe(src, dst, token);
        streamSchedulePipe(pid);
        return alloc::unit();
    )
}

} // namespace Eco::System
