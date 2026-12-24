//===- ByteChannel.hpp - Abstract byte channel + the channel-results queue ===//
//
// A stream in eco/system may have a file descriptor, a socket or an HTTP transfer behind it. Their IO is done mostly on
// threads other than the eco thread (the thread that runs the Elm scheduler). Those threads must not create or read Elm
// values, so the outcome has to come back to the eco thread as plain data. This component is the interface through
// which streams use any such transport alike, and the queue on which the outcomes come back.
//
// A *channel* (`ByteChannel`) is one byte transport, or one direction of one. The eco thread makes *requests* of it:
// to read, to write, to close. Each request carries a *token*, a number chosen by the requester, which the answer
// repeats. It is usually the scheduler's token for an Elm task that waits for the answer. An implementation must answer
// every request, except a close with token 0, with one *channel result* (`ChannelResult`) quoting the token, and may do
// so before the request call returns. Results hold no Elm heap values, so any thread can build and post one.
//
// All results go into one process-wide queue. `channelDrain`, which the scheduler's event loop calls on the eco thread,
// takes them out and hands each to the *dispatch*, the one function registered with `setChannelDispatch`. If it
// handed over any, it then runs the scheduler once, so a dispatch that completes tasks need not do so itself. The
// dispatch is registered rather than called by name so that this component does not depend on the code that turns
// results into stream state.
//
// A channel takes and releases no scheduler hold (a hold is what keeps the program running while something is
// outstanding). If a request needs one, taking and releasing it is the requester's business.
//
//===----------------------------------------------------------------------===//

#ifndef ECO_SYSTEM_CORE_BYTE_CHANNEL_HPP
#define ECO_SYSTEM_CORE_BYTE_CHANNEL_HPP

#include <cstddef>
#include <cstdint>
#include <string>

namespace Eco::System {

/// A message to the dispatch, normally the answer to one channel request, addressed by the channel's id and the
/// request's token.
///
/// It is plain data with no Elm heap values, so it can be built and posted on any thread. A member marked Read or Write
/// means something only in a result of that kind, and is otherwise left at its default. Nothing enforces this.
struct ChannelResult {
    /// The kind of a result, named after the kind of request that such a result normally answers.
    enum class Op : uint8_t { Read, Write, Close };
    uint64_t channelId = 0;
    uint64_t token = 0;
    Op op = Op::Read;
    int err = 0;            ///< 0 on success, otherwise an errno value.
    /// Read: whether the input has ended, in which case `bytes` is empty. Empty `bytes` alone do not mean the end: a
    /// channel that delivers whole messages can deliver an empty one.
    bool eof = false;
    std::string bytes;      ///< Read: the data read.
    /// Write: how many bytes the channel accepted, which it may not have sent on yet. When `err` is nonzero it may be
    /// 0 although some bytes went out.
    size_t written = 0;
    /// When `err` is nonzero, the channel's own description of the failure, or empty when it has none beyond `err`.
    /// `ByteChannel::encodeFailure` turns the two into the reason reported to Elm.
    std::string reason;
    /// Read: a label for the chunk, whose meaning the channel chooses. 0 from a channel that does not label its chunks.
    int64_t tag = 0;
    /// Read: whether the channel reports `bytes` as UTF-8 text rather than binary data. False when it does not say.
    bool text = false;
};

/// A byte transport, or one direction of one, that takes requests on the eco thread and answers them through the
/// channel-results queue.
///
/// A channel has identity: it cannot be copied, and its id is quoted in its results.
///
/// Callers must construct, use and destroy a channel on the eco thread. They may destroy it while requests are
/// unanswered. The answers must still come, so whatever produces them must not refer to the channel object.
///
/// An implementation must answer each `requestRead`, `requestWrite`, `requestWriteTagged` and `close` with exactly one
/// `ChannelResult`, posted with `postChannelResult` from any thread. The one exception is a `close` with token 0, which
/// may go unanswered. This holds in every state of the channel:
/// - A request for a direction the channel does not serve must be answered with an error.
/// - A request made after `close` or `shutdown` must be answered too. The implementation chooses the answer, which
///   need not be an error: a late read may report the end of the input, for example.
///
/// Reads must be answered in the order they were requested, and so must writes. A request that fails, or a write of no
/// bytes, may be answered ahead of earlier ones.
class ByteChannel {
public:
    virtual ~ByteChannel() = default;

    ByteChannel(const ByteChannel&) = delete;
    ByteChannel& operator=(const ByteChannel&) = delete;

    /// Returns the id this channel was given at construction. It is never 0, and no other channel in the process
    /// gets the same one.
    uint64_t id() const { return id_; }

    /// Asks for at most `maxBytes` bytes, answered by one Read result, which may carry fewer. `maxBytes` must be
    /// greater than 0. An implementation that delivers messages, or pieces of them, may ignore it and deliver more.
    virtual void requestRead(uint64_t token, size_t maxBytes) = 0;
    /// Asks for all of `bytes` to be written, answered by one Write result. Success means that the channel has
    /// accepted them all, not that they have reached their destination.
    virtual void requestWrite(uint64_t token, std::string bytes) = 0;
    /// Asks for `bytes` to be written as a chunk labelled `tag`, with `text` saying whether `bytes` is UTF-8 text.
    /// Answered like `requestWrite`. What a `tag` means is up to the channel.
    ///
    /// The default treats a `tag` of 0 as an ordinary `requestWrite`, ignoring `text`, and answers any other `tag` with
    /// a Write result whose `err` is `ENOTSUP`.
    virtual void requestWriteTagged(uint64_t token, int64_t tag, bool text, std::string bytes);
    /// Asks for the channel to be closed once the writes already requested have been dealt with, answered by one Close
    /// result. A `token` of 0 says that nobody waits for that result, which then need not come.
    ///
    /// An implementation must then give up its use of the underlying resource, and must answer the reads still
    /// pending with an error, since whoever waits for one would otherwise wait for ever.
    virtual void close(uint64_t token) = 0;
    /// Abandons the channel without waiting for the requests still pending. It is not itself a request, and has no
    /// result.
    ///
    /// An implementation must give up its use of the underlying resource and see that every pending request is
    /// answered, with an error for each read or write it has not carried out. It may do this after the call returns.
    /// Another call must have no further effect. After `close`, an implementation may ignore `shutdown` and let the
    /// close run its course.
    virtual void shutdown() = 0;

    /// Returns the reason reported to Elm for a failed result with this `err` and `reason`. An override must return a
    /// marked reason, one that `isMarkedReason` accepts. Must be called on the eco thread.
    ///
    /// The default returns `reason` unchanged if it is already marked. An empty `reason` gives `errnoFailureReason` for
    /// `err`, or for `EIO` when `err` is 0. Any other `reason` becomes the message of a `failureReason` whose code is
    /// the errno name of `err`, or empty when `err` is 0. The origin is `failureOrigin()` in the last two cases.
    virtual std::string encodeFailure(int err, const std::string& reason) const;
    /// Returns the origin, in the sense of `failureReason`, under which the default `encodeFailure` reports this
    /// channel's failures: a word for the kind of resource, `"stream"` by default.
    ///
    /// An override must not return null, and the string must stay valid for as long as the channel exists.
    virtual const char* failureOrigin() const { return "stream"; }

protected:
    /// Gives the channel its id. The first channel constructed also registers `channelDrain` with the scheduler, by
    /// `addDrainSource`, which is why construction must be on the eco thread.
    ByteChannel();

private:
    uint64_t id_;
};

// --- The channel-results queue ----------------------------------------------
//
// The queue is created, and tied to `Scheduler::instance()`, by the first channel constructed or the first call to one
// of the functions below, whichever comes first. That first use must be on the eco thread. The queue is never
// destroyed.

/// Appends `r` to the channel-results queue and wakes the scheduler's event loop. May be called from any thread, but
/// not with the scheduler's lock held.
void postChannelResult(ChannelResult r);

/// Moves the oldest queued result into `out` and returns true, or returns false and leaves `out` alone when the queue
/// is empty. It does not wait for a result to arrive. May be called from any thread.
bool tryPopChannelResult(ChannelResult& out);
/// Returns whether the channel-results queue holds any result. May be called from any thread; it takes no lock, so
/// the scheduler can call it while holding its own.
bool channelResultsReady();

/// A dispatch: the function `channelDrain` calls, on the eco thread, once with each result it takes from the queue.
///
/// `r` is valid only during the call, and the dispatch may move from it. It may call `setChannelDispatch`, which takes
/// effect from the next result. An exception that leaves it ends the process, through `Eco::Kernel::reportFatal`.
using ChannelDispatchFn = void (*)(ChannelResult& r);
/// Makes `fn` the dispatch, in place of any earlier one. Must be called on the eco thread.
///
/// While there is none, which is so at first and after passing null, `channelDrain` discards the results it takes, and
/// whoever waits for them is never told.
void setChannelDispatch(ChannelDispatchFn fn);

/// Hands the queued results to the dispatch, oldest first, until the queue is empty, including any posted meanwhile.
/// Then calls `Scheduler::drain()` once if it handed over any. Must be called on the eco thread.
void channelDrain();

} // namespace Eco::System

#endif // ECO_SYSTEM_CORE_BYTE_CHANNEL_HPP
