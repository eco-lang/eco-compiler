//===- StreamTable.hpp - The eco/system stream table ----------------------===//
//
// An Elm `Stream` value is only a handle, an integer id. What the id stands for, with everything a stream has queued
// or is waiting for, lives in one C++ table. This header is that table's data model, and the internal functions
// through which the stream implementation, and the few modules that inspect streams, work on it. `Stream.hpp` is the
// narrower interface for a module that only wants to hand a transport to Elm as a stream.
//
// A *pair* is one table entry: a writable side, a readable side and whatever moves values from one to the other. A
// `Readable`, `Writable` or `Transformation` handle is the pair's id; which side is meant follows from the Elm type
// and the kernel function called. The table is a `Registry`, which keeps the heap values a pair holds alive and up to
// date, never reuses an id, and empties itself after a heap reset. A task waiting on a pair is not kept here: its
// resume closure stays with the scheduler, and the pair keeps the token that names it. The table, its pairs and the
// functions here, except `isValidUtf8` and `streamIsUncountedToken`, must be used only on the eco thread, the thread
// that runs the Elm scheduler, for reading as well as writing.
//
// The kind of a pair (`StreamKind`) says how values get through it:
//   * Identity, Custom and Codec pairs are in memory. A value written is queued in `writeQ`, and the *pump*
//     (`pumpStream`) moves it into `readQ`: unchanged, through an Elm action closure (Custom), or through a C++ codec
//     engine such as zlib or UTF-8 (Codec).
//   * A ChannelSource is a readable over a `ByteChannel`. It does not read ahead: a read of the channel is requested
//     only for a parked read or a pipe. Its `readQ` holds only chunks read for a pipe, or delivered by a withdrawn
//     read (below) with no read parked behind it.
//   * A ChannelSink is a writable over a `ByteChannel`. Each accepted value is one channel write. Its `writeQ` lists
//     the writes in flight, in channel order, with no heap value, since the bytes have been copied off the heap. With
//     a mapping closure (`mapFnEnc`) it is a *mapped sink*: the closure turns each accepted value into a
//     `( Int, String, Bytes )`, which is written as one tagged chunk.
//   * A MappedSource is a readable over a `ByteChannel` of tagged chunks. It reads ahead by one chunk, which waits in
//     `rawQ` off the heap. When a consumer (a read or a pipe) takes the chunk, the closure `mapFnEnc` is applied to
//     `( tag, String, Bytes )`, and its result is the value read. While a *subscription reader*, a C++ callback, is
//     attached (`attachReader`), it gets the raw chunks instead, and reads fail Locked.
//
// A *withdrawn read* is a ChannelSource read whose parked task was killed while its channel read was in flight. The
// request cannot be recalled, so it stays in flight (`chanReadTok`). Its result goes to the read parked by then, or to
// `readQ` if none is and the readable side is still Open, so killing a read does not lose input.
//
// A *pipe* has the readable side of its source (`pipedOut`) and the writable side of its destination (`pipedIn`) to
// itself until it finishes, and keeps both pairs from being erased meanwhile (`pipeRefs`). Pumping a pair schedules the
// pipes at either end of it.
//
// A pair can be erased once all of these hold: it is not pinned and no pipe names it; each side is Closed or Errored;
// its queues and its `Stream.readLine` carry are empty; nothing is parked or in flight; and an attached subscription
// reader has been told of the end. The rule is applied when the pair is pumped and when `Stream.readLine` empties the
// carry. Erasing a pair destroys its channel and lets go of its heap values.
//
// Operations on a missing id answer much as the erased pair would have. A read fails Closed, and a write or a close
// fails Cancelled with `kWritableClosed`. The exception is a side that was Errored: its reason is kept, off the heap,
// for the 4096 most recently erased pairs with such a side, and operations on it go on failing with that reason. A
// cancel of a missing id succeeds.
//
//===----------------------------------------------------------------------===//

#ifndef ECO_SYSTEM_STREAM_STREAM_TABLE_HPP
#define ECO_SYSTEM_STREAM_STREAM_TABLE_HPP

#include "eco-system/Core/ByteChannel.hpp"
#include "eco-system/Core/Core.hpp"
#include "eco-system/Core/Registry.hpp"
#include "eco-system/Stream/Stream.hpp"
#include "eco-system/Stream/StreamCodec.hpp"

#include <cstdint>
#include <deque>
#include <memory>
#include <string>

namespace Eco::System {

/// How values get from a pair's writable side to its readable side. The file comment describes each kind.
enum class StreamKind : uint8_t { Identity, Custom, Codec, ChannelSource, ChannelSink, MappedSource };
/// Where a pair's writable side is. A side that is not Open accepts no more values.
///
/// `Closing` means a close was requested and waits for the accepted writes, and for the channel's answer on a
/// ChannelSink. `Closed` is also the state, from the start, of a pair that has no writable side. `Errored` keeps the
/// reason in `StreamPair::wReason`, and later writes and closes fail with it.
enum class WState : uint8_t { Open, Closing, Closed, Errored };
/// Where a pair's readable side is. Values still in `readQ` are handed out before a read answers with the state.
///
/// `Closed` means that the end was reached or the side was cancelled, or that the pair has no readable side. `Errored`
/// keeps the reason in `StreamPair::rReason`, and later reads fail with it.
enum class RState : uint8_t { Open, Closed, Errored };

// The kinds of an SErr, the `( Int kind, String reason )` a stream task fails with (`failSErr`). `Stream.elm` decodes
// them by number.
/// The kind of an SErr for reading a side that has ended.
constexpr int kSErrClosed = 0;
/// The kind of an SErr for any other failure, with its reason, which may be empty. A reason that starts with
/// `kEndedMarker` still means that the stream had ended, as for a write to a closed side.
constexpr int kSErrCancelled = 1;
/// The kind of an SErr for a side that is already in use, as `streamReadLocked` and `streamWriteLocked` define it.
constexpr int kSErrLocked = 2;

/// A value in a stream queue, held as it was written: an Int, Float or Char stays raw and is never boxed.
///
/// `kind` says how to read `bits`. Kind 0 is an encoded heap word, which goes stale at the next allocation unless it is
/// stored where the collector updates it, as a queue of a pair in the table is. Kinds 1, 2 and 3 are the bits of a raw
/// Int, Float and Char, which the collector must not be shown.
struct QVal {
    uint64_t bits = 0;
    uint8_t kind = 0;
};

/// One write a pair has accepted, or is holding until there is room, and how to complete it.
struct PendingWrite {
    /// The parked task's token or, on a ChannelSink, the id of the channel request, which for an enqueue or a pipe has
    /// no task. 0 when there is nothing to complete.
    uint64_t token = 0;
    uint64_t valueEnc = 0;           ///< The value; 0 for a channel write, whose bytes are off the heap.
    /// In memory, true for a write, whose task completes once the value has been transformed, and false for an enqueue,
    /// whose task completes once the value is accepted. Not read for a channel write.
    bool completeOnTransform = true;
    /// `token` is also a liveness hold, which keeps the program alive until the write completes.
    bool counted = false;
    uint8_t valueKind = 0;           ///< The kind of `valueEnc`, as `QVal::kind`.
};

/// One stream: a writable side, a readable side, and the state of whatever moves values between them.
///
/// The members are plain data shared by the stream implementation files. The rules between them are kept by that code,
/// and nothing here enforces them.
///
/// A pointer to a pair in the table is valid until the pair is erased. Any call that pumps may erase it, and so may any
/// call into Elm, which can re-enter a kernel that pumps, so look the pair up again by id after either.
struct StreamPair {
    StreamKind kind = StreamKind::Identity;

    // The queues and their capacities.
    std::deque<PendingWrite> writeQ;   ///< Accepted writes not yet transformed; on a ChannelSink, those in flight.
    std::deque<QVal> readQ;            ///< Values ready to read, each in its own kind.
    size_t writeCap = 1;               ///< The most `writeQ` accepts; on a ChannelSink it limits only a pipe's writes.
    /// The length `readQ` is filled to. The outputs of one step, or of a codec's flush when the writable side closes,
    /// may exceed it, and a waiting consumer lets one value through even at 0.
    size_t readCap = 1;

    WState w = WState::Open;
    RState r = RState::Open;
    // The reasons of an Errored writable and readable side; meaningless in any other state.
    std::string wReason, rReason;

    // Locks and pipes. A read, write, close, cancel or pipe that Elm asks for on a side in use fails with
    // `kSErrLocked`. Taking a line from the `Stream.readLine` carry, or adding to it, checks no lock.
    bool readLock = false;             ///< A task's read is parked. A pipe's read does not set it.
    bool writeLock = false;            ///< A write or an enqueue waits for room.
    bool pipedOut = false;             ///< The readable side belongs to a pipe.
    bool pipedIn = false;              ///< The writable side belongs to a pipe.
    int64_t pipeOutId = 0;             ///< The pipe reading from this pair; 0 for none.
    int64_t pipeInId = 0;              ///< The pipe writing into this pair; 0 for none.
    int pipeRefs = 0;                  ///< Running pipes naming this pair; the pair is not erased while positive.
    uint64_t parkedReadToken = 0;      ///< The parked read's token, or a pipe's read request; 0 for none.
    bool parkedReadCounted = false;    ///< `parkedReadToken` is also a liveness hold.
    /// ChannelSource: the request id of the channel read in flight; 0 for none. Usually it is `parkedReadToken`. For a
    /// withdrawn read it is the killed read's token, whose hold the kill handle has released; a read parked meanwhile
    /// issues no request of its own and takes this one's result.
    uint64_t chanReadTok = 0;
    /// The write or enqueue that found `writeQ` full. `writeLock` refuses others meanwhile, so there is at most one.
    std::deque<PendingWrite> waitingForRoom;

    uint64_t closeToken = 0;           ///< The parked close's token, or a pipe's close request; 0 for none.
    bool closeCounted = false;         ///< `closeToken` is also a liveness hold.

    // Custom: the encoded action closure and its current state. `customStateKind` is the state's kind, as `QVal::kind`.
    uint64_t customFnEnc = 0;
    uint64_t customStateEnc = 0;
    uint8_t customStateKind = 0;

    // Codec: the engine, off the heap; null on any other kind of pair.
    CodecPtr codec;

    // ChannelSource, ChannelSink and MappedSource: the channel; null on an in-memory pair.
    std::unique_ptr<ByteChannel> channel;

    /// The encoded mapping closure: a MappedSource's `fromWire`, a mapped sink's `toWire`; 0 for none.
    uint64_t mapFnEnc = 0;
    // MappedSource: chunks read but not mapped yet, off the heap and never scanned.
    std::deque<ChannelResult> rawQ;
    uint64_t readInFlight = 0;         ///< The read-ahead request in flight, an uncounted token; 0 for none.
    /// The hold that keeps the program alive while a pipe waits for `readInFlight`; `kNoHold` when none was taken. The
    /// request's result releases it.
    HoldToken readInFlightHold = kNoHold;
    int rErrno = 0;                    ///< The errno of a MappedSource's failed read, for a reader; 0 for none.
    // MappedSource: the subscription reader, null when none is attached. `readerCtx` is what `attachReader` was given,
    // passed back to `reader`. The pair does not own it, and it may be null; `attachReader` says how long it must last.
    ReaderFn reader = nullptr;
    void* readerCtx = nullptr;
    /// The uncounted token of a result posted to the channel queue so that chunks read before the reader was
    /// attached, or the end, reach it from there; 0 for none.
    uint64_t readerKick = 0;
    bool readerEndSent = false;        ///< The reader has been told that the source ended or failed.

    // The bytes `Stream.readLine` has read past the last line it handed out, off the heap. The unread part starts at
    // `carryPos`. `Stream.read` hands it out before anything else; `streamReadChunkBody` and pipes leave it alone.
    std::string carry;
    size_t carryPos = 0;

    bool pinned = false;               ///< Not erased when it ends; set by `pinStream`.
    bool textSink = false;             ///< A plain ChannelSink whose values are Strings, not Bytes.

    /// Calls `f(uint64_t&)` on every encoded heap word the pair holds, for the registry to report to the collector.
    /// Some of the words may be 0, meaning none, which `f` must skip. Raw Int, Float and Char values are left out,
    /// and so is what the pair keeps off the heap.
    template <typename F>
    void forEachWord(F&& f) {
        for (auto& v : readQ)
            if (v.kind == 0) f(v.bits);
        for (auto& pw : writeQ)
            if (pw.valueKind == 0) f(pw.valueEnc);
        for (auto& pw : waitingForRoom)
            if (pw.valueKind == 0) f(pw.valueEnc);
        f(customFnEnc);
        if (customStateKind == 0) f(customStateEnc);
        f(mapFnEnc);
    }
};

/// Returns the stream table, created on the first call and never destroyed.
///
/// The first call also installs the callback that routes channel results to their pairs (`setChannelDispatch`). A
/// result that arrives before then is discarded.
Registry<StreamPair>& streamTable();

/// Returns whether pair `id` was erased with its readable side Errored and its reason is still kept. If so, sets
/// `reason` to it, and otherwise leaves `reason` alone.
bool streamErasedReadReason(int64_t id, std::string& reason);
/// Returns whether pair `id` was erased with its writable side Errored and its reason is still kept. If so, sets
/// `reason` to it, and otherwise leaves `reason` alone.
bool streamErasedWriteReason(int64_t id, std::string& reason);

/// Brings pair `id` up to date. It moves values from the writable side to the readable side, completes the parked
/// reads, writes and closes that can now complete, issues a MappedSource's read-ahead if one is due, schedules the
/// pipes at either end, and erases the pair if the file comment's rule allows. A missing id does nothing.
///
/// A ChannelSource or ChannelSink is moved by its channel's results instead, so for one of those only the pipes and the
/// erasure apply.
///
/// Pumps and pipes run from one work list. A call made while the list is being run, from a pipe or from Elm code
/// re-entering a kernel, only adds the pair to it, so the pair may not be up to date when that call returns. If a step
/// throws, the rest of the list is dropped and the exception propagates.
///
/// May allocate, and calls Elm for a Custom step or a mapping. Any `StreamPair*` held across the call must be looked up
/// again.
void pumpStream(int64_t id);

// --- Internal helpers shared by Stream.cpp and StreamPipe.cpp --------------

/// Returns whether the readable side of `p` is in use: a task's read is parked, a pipe owns it, or a subscription
/// reader is attached. `p` must not be null.
inline bool streamReadLocked(const StreamPair* p) {
    return p->readLock || p->pipedOut || p->reader != nullptr;
}
/// Returns whether the writable side of `p` is in use: a write or an enqueue waits for room, or a pipe owns it. `p`
/// must not be null.
inline bool streamWriteLocked(const StreamPair* p) { return p->writeLock || p->pipedIn; }

/// Completes the task parked under `token` with `Task.succeed value`, then releases the hold `token` names if
/// `counted`.
///
/// `counted` must be true only for a token that is itself a hold, as one from `Scheduler::parkResume` or
/// `streamHeldToken` is. If no task is parked under `token`, only the hold is released. The task is queued to go on,
/// not run. Allocates; `value` must be current, and is rooted here.
void streamCompleteOk(uint64_t token, bool counted, HPointer value);
/// Completes a task as `streamCompleteOk` does, with a value that may be a raw Int, Float or Char, which the task gets
/// raw. A `value` of kind 0 must be current.
void streamCompleteOkSlot(uint64_t token, bool counted, QVal value);
/// Completes the task parked under `token` with `Task.fail ( kind, reason )`, otherwise as `streamCompleteOk`.
void streamCompleteErr(uint64_t token, bool counted, int kind, const std::string& reason);

/// Cancels the readable side of pair `id` without checking whether it is in use, which is for the caller to do. A
/// missing id does nothing.
///
/// The readable side becomes Closed, unless it is Errored already, and its buffered values are dropped, but not the
/// `Stream.readLine` carry. The channel of a ChannelSource or MappedSource is shut down. A writable side that is Open
/// or Closing becomes Errored with `reason`. On an in-memory pair, the writes and close parked on it fail with
/// `reason`. The pair is then pumped, with what `pumpStream` says of that.
void streamCancelReadableNow(int64_t id, const std::string& reason);
/// Cancels the writable side of pair `id` without checking whether it is in use, which is for the caller to do. A
/// missing id, or a writable side already Closed or Errored, does nothing.
///
/// Both sides become Errored with `reason`, and the values queued on either are dropped. On an in-memory pair, the
/// parked reads, writes and close fail with `reason`. A ChannelSink's channel is shut down, and its writes and close in
/// flight complete when the channel answers them. The pair is then pumped, with what `pumpStream` says of that.
void streamCancelWritableNow(int64_t id, const std::string& reason);

/// Returns a new id for a channel request that has no parked task of its own, such as an enqueue on a sink or a pipe's
/// read, write or close.
///
/// The id is itself a liveness hold of kind Task (`Scheduler::acquireHold`), which keeps the program alive until it is
/// released; whoever handles the request's result must release it. It is never a resume token, so no task is found
/// under it. `site` labels the hold. It may be null; otherwise the string must stay valid for the rest of the run, as a
/// literal does.
uint64_t streamHeldToken(const char* site);
/// Returns a new request id that is not a hold, for a request that must not by itself keep the program alive: a
/// MappedSource's read-ahead, or the result posted to start a subscription reader. The ids lie in a range of their own,
/// apart from resume tokens and held tokens.
uint64_t streamUncountedToken();
/// Returns whether `token` is in the range `streamUncountedToken` draws from.
bool streamIsUncountedToken(uint64_t token);

/// Requests the next chunk for MappedSource `id` if a read-ahead is due: the readable side is Open, no chunk or value
/// is buffered, no read is in flight, and no posted result is on its way to a subscription reader. The request holds
/// the program alive only if a pipe reads from the pair. Does nothing for a missing id or another kind of pair. Does
/// not allocate on the Elm heap.
void streamMappedMaybeRead(int64_t id);
/// Applies `toWireEnc`, a mapped sink's encoded closure, to `value`, and copies the resulting `( Int, String, Bytes )`
/// off the heap.
///
/// `tag` is set to the Int. If the String is not empty, `text` is set to true and `bytes` to its UTF-8; otherwise
/// `text` is set to false and `bytes` to the contents of the Bytes. `toWireEnc`, and a `value` of kind 0, must be
/// current, and are rooted for the call. Calls Elm, so any `StreamPair*` held across the call must be looked up
/// again.
void streamMapForSink(uint64_t toWireEnc, QVal value, int64_t& tag, bool& text,
                      std::string& bytes);

// Pipes.
/// Returns whether a pipe reads from `src` and could move a value to its destination now. Such a pipe counts as a
/// waiting consumer: while `readQ` is empty, a pump lets a value through for it even if `readCap` is 0. `src` must not
/// be null.
bool streamPipeDemand(const StreamPair* src);
/// Moves values through pipe `pipeId` as far as its two ends allow, and asks its source for more. It finishes the pipe
/// when the source has failed, when the destination is no longer Open although the pipe has not begun to close it, and
/// when the close that follows the source's end is done or has failed. An unknown id does nothing. Only the pump's work
/// list should call this; use `streamSchedulePipe` instead. May allocate and call Elm.
void streamRunPipe(int64_t pipeId);
/// Adds pipe `pipeId` to the work list and runs the list, under the same terms as `pumpStream`.
void streamSchedulePipe(int64_t pipeId);

// The bodies of the `Stream` kernel functions, which `makeBinding` and its relatives turn into Tasks. A `uint64_t`
// payload is a raw Int, and an `HPointer` payload is the heap value, a tuple or Unit, that the matching
// `Eco_Kernel_Stream_` function passes; a body reads it before allocating, so it need not be rooted. "Fails" means that
// the Elm task fails, with an SErr.
//
// A body without a `resume` returns the Task to continue with. One with a `resume` passes that Task to it, either
// before returning or later, when the stream can answer. It returns the task's kill handle, or Unit if there is none.

/// Creates an Identity pair and succeeds with its id.
HPointer streamIdentityBody(HPointer captured);
/// Reads the next value of a pair, or waits for one. The bytes in the `Stream.readLine` carry come first, as one value.
HPointer streamReadBody(uint64_t captured, HPointer resume);
/// Reads the next value of a pair, or waits for one, leaving the `Stream.readLine` carry alone.
HPointer streamReadChunkBody(uint64_t captured, HPointer resume);
/// Takes the next line out of a pair's carry, and succeeds with Just its Bytes, or with Nothing if there is no whole
/// line. At the end of the stream, which the payload says, an unfinished last line counts too.
HPointer streamCarryLineBody(HPointer captured);
/// Appends Bytes to a pair's carry. They are dropped if the pair is gone.
HPointer streamCarryAppendBody(HPointer captured);
/// Writes a value to a pair, and succeeds once the value has been transformed or, on a ChannelSink, once the channel
/// has accepted all the bytes written for it. On an in-memory pair, that does not mean that anyone has read it.
HPointer streamWriteBody(HPointer captured, HPointer resume);
/// Writes a value to a pair, and succeeds once it is accepted. A failure to process it afterwards is not reported to
/// this task.
HPointer streamEnqueueBody(HPointer captured, HPointer resume);
/// Closes the writable side of a pair, and succeeds once the values accepted before it are through.
HPointer streamCloseWritableBody(uint64_t captured, HPointer resume);
/// Cancels the readable side of a pair as `streamCancelReadableNow` does, or fails Locked if the side is in use.
HPointer streamCancelReadableBody(HPointer captured);
/// Cancels the writable side of a pair as `streamCancelWritableNow` does, or fails Locked if the side is in use.
HPointer streamCancelWritableBody(HPointer captured);
/// Creates a Custom pair from an Elm action and its first state, and succeeds with its id.
HPointer streamCustomBody(HPointer captured);
/// Creates a Codec pair that encodes Strings as UTF-8 Bytes, and succeeds with its id. The payload is ignored.
HPointer streamTextEncoderBody(HPointer captured);
/// Creates a Codec pair that decodes UTF-8 Bytes into Strings, and succeeds with its id. The payload is ignored.
HPointer streamTextDecoderBody(HPointer captured);
/// Creates a Codec pair that compresses Bytes with the algorithm `captured`, one of the `kCodec` constants of
/// `StreamCodec.hpp`, and succeeds with its id.
HPointer streamCompressorBody(uint64_t captured);
/// Creates a Codec pair that decompresses Bytes with the algorithm `captured`, as for `streamCompressorBody`, and
/// succeeds with its id.
HPointer streamDecompressorBody(uint64_t captured);
/// Starts a pipe from a readable side into a transformation's writable side, and succeeds at once: how the pipe ends is
/// not reported. Fails Locked if either side is in use.
HPointer streamPipeThroughBody(HPointer captured);
/// Pipes a readable side into a writable side, and succeeds once the source has ended and the destination has been
/// closed, or fails with the reason the pipe stopped. Fails Locked if either side is in use.
HPointer streamPipeToBody(HPointer captured, HPointer resume);

/// Returns whether `s` is well-formed UTF-8: no overlong forms, no surrogates, nothing above U+10FFFF and no
/// truncated sequence.
bool isValidUtf8(const std::string& s);

} // namespace Eco::System

#endif // ECO_SYSTEM_STREAM_STREAM_TABLE_HPP
