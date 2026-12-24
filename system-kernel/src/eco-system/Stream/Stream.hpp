//===- Stream.hpp - C++ API of the eco/system stream table ----------------===//
//
// Other eco/system modules produce and consume data through transports of their own (files, child processes,
// sockets, HTTP transfers, WebSockets), and Elm reads and writes it as `Stream` values. This header is how such a
// module hands a transport to Elm as a stream.
//
// A transport is a `ByteChannel`. Each `create` function here makes a *pair*, an entry in the stream table
// (`streamTable`), and returns its id, which is what Elm wraps as a `Readable` or `Writable` handle. A pair has a
// readable side and a writable side. One made here from a channel has only one of them in use, and the other is
// closed from the start. The pair owns its channel, which is destroyed with it. A pair that is not pinned can
// be erased once both its sides have ended and nothing in it is still waiting, unread or in flight; `StreamPair`'s
// header gives the full rule.
//
// Pairs over a channel come in two families:
//   * A *channel source* or *channel sink* carries the channel's bytes as Bytes values, or as Strings where the
//     data is text.
//   * A *mapped source* or *mapped sink* carries values the kernel cannot build itself, such as a WebSocket
//     message. Its channel deals in chunks labelled with an integer tag, and an Elm closure turns each chunk into
//     a value, or each value into a chunk.
// A mapped source can also be read without Elm: a *subscription reader*, a C++ callback, takes its chunks directly
// for as long as it is attached.
//
// Every function must be called on the eco thread, the thread that runs the Elm scheduler. `discardReadable`,
// `discardWritable` and `pipeStreams` run the pump (`pumpStream`), which may allocate on the Elm heap, call Elm and
// erase pairs: heap words and pair pointers the caller holds may be stale afterwards. The others do none of these, so
// a kernel body may call them while it holds unrooted heap words.
//
//===----------------------------------------------------------------------===//

#ifndef ECO_SYSTEM_STREAM_STREAM_HPP
#define ECO_SYSTEM_STREAM_STREAM_HPP

#include "eco-system/Core/ByteChannel.hpp"

#include <cstdint>

namespace Eco::System {

/// Creates a channel source over `channel` and returns its id. The pair takes ownership of `channel`, which must not
/// be null.
///
/// A chunk the channel reads becomes one value: a String decoded from its bytes when the result has
/// `ChannelResult::text` set, otherwise Bytes. An empty chunk may be dropped. Each text chunk is decoded on its own, so
/// a channel that sets `text` should deliver whole UTF-8 characters in each chunk. Nothing is read until a reader or a
/// pipe asks.
int64_t createChannelSource(ByteChannel* channel);

/// Creates a channel sink of Bytes over `channel` and returns its id. The pair takes ownership of `channel`, which
/// must not be null.
///
/// Each accepted value is one channel write. An Elm `write` completes when the channel answers it, and an `enqueue`
/// as soon as the channel write has been requested.
int64_t createChannelSink(ByteChannel* channel);

/// Creates a channel sink of Strings over `channel` and returns its id. It does as `createChannelSink`, except that
/// each value is written as the UTF-8 of the String.
int64_t createTextChannelSink(ByteChannel* channel);

/// Cancels the readable side of pair `id` with an empty reason, for a source that never reached Elm code able to read
/// it. A missing id does nothing.
///
/// Buffered values are dropped, and later reads answer that the stream has ended, or give the reason if it had already
/// failed. Bytes kept by `Stream.readLine` are not dropped: they can still be read, and the pair is not erased until
/// they have been. The channel of a channel or mapped source is shut down, and a read parked on a channel source
/// completes when the channel answers. On an in-memory pair, a writable side that is open or still closing fails with
/// the empty reason, and so do the writes and close parked on it. May allocate and call Elm.
void discardReadable(int64_t id);

/// Closes the writable side of pair `id`, for a sink that never reached Elm code able to write to it, so that the pair
/// can be erased. A missing id, or a writable side already closed or failed, does nothing.
///
/// The channel of a channel or mapped sink is shut down. Its writes and close still in flight complete with whatever
/// the channel answers, and the pair, unless it is pinned, is erased after the last of them. The queued writes and
/// close of an in-memory pair are dropped and fail with an empty reason; its readable side is not ended, so a read
/// waiting there goes on waiting. May allocate and call Elm.
void discardWritable(int64_t id);

/// Creates a channel source over the file descriptor `fd` and returns its id, or 0 if `fd` is negative or cannot be
/// duplicated.
///
/// With `owns`, the stream takes `fd` and closes it when its channel finishes. The fd's open file description must
/// then belong to the stream alone, since a pipe or terminal is made non-blocking, as
/// `FdChannelOptions::nonBlocking` says. Without `owns`, the caller keeps `fd`, and the stream works on a
/// close-on-exec duplicate numbered 3 or above, whose blocking mode it does not change.
///
/// There are two exceptions. fds 0 to 2 are used directly, never duplicated, and never closed. On Windows no
/// duplicate is made, so an `fd` above 2 is closed when the channel finishes even without `owns`.
///
/// `origin` names the kind of resource in failure reasons, such as "pipe". It must not be null, and the pointer is
/// kept, so the string must outlive the stream, as a string literal does.
int64_t createFdSource(int fd, bool owns, const char* origin);
/// Creates a channel sink of Bytes over the file descriptor `fd` and returns its id, or 0 in the cases where
/// `createFdSource` does. `fd`, `owns` and `origin` mean what they do there.
int64_t createFdSink(int fd, bool owns, const char* origin);

// --- Value-mapped pairs ----------------------------------------------------

/// Creates a mapped source over `channel` and returns its id. The pair takes ownership of `channel`, which must not be
/// null.
///
/// `fromWireEnc` is the encoded Elm closure that turns a chunk into a value. The word must be current when this is
/// called, with no allocation since it was encoded; the pair keeps it where the collector updates it. Each chunk the
/// channel reads waits off the heap until a consumer (a read or a pipe) takes it, and then the closure is applied on
/// the eco thread to `( tag, text, bytes )`. For a chunk with `ChannelResult::text` set, `text` is its UTF-8 decoded
/// as a String and `bytes` is empty; otherwise `text` is "" and `bytes` holds the data.
///
/// The pair reads ahead by one chunk, and the first read is requested here. A read-ahead does not by itself keep the
/// program running. It does while a pipe waits for it, and a read waiting on the pair keeps the program running
/// itself.
int64_t createMappedSource(ByteChannel* channel, uint64_t fromWireEnc);

/// Creates a mapped sink over `channel` and returns its id. The pair takes ownership of `channel`, which must not be
/// null.
///
/// `toWireEnc` is the encoded Elm closure, of type `a -> ( Int, String, Bytes )`, that turns a value into a chunk. The
/// word must be current when this is called, as for `createMappedSource`. The closure is applied to each accepted
/// value, and its result is written with `ByteChannel::requestWriteTagged`: the Int is the tag, and the String is
/// written as text unless it is empty, in which case the Bytes are written. Writes complete as for
/// `createChannelSink`.
int64_t createMappedSink(ByteChannel* channel, uint64_t toWireEnc);

/// A subscription reader: a callback that takes a mapped source's chunks in C++ while it is attached.
///
/// It is called with the pair's id, a chunk, and the `ctx` given to `attachReader`. A chunk with data comes as a Read
/// result. If the reader is still attached when the source ends, it is told so once, by a result with either `eof`
/// set, or `err` nonzero (`EIO` when no errno is known) and `reason` set to the pair's failure reason.
///
/// It is called on the eco thread while channel results are being delivered, never from inside `attachReader`. It may
/// call Elm, and it may detach itself. `r` is valid only during the call, and the reader may move from it.
using ReaderFn = void (*)(int64_t pairId, ChannelResult& r, void* ctx);

/// Attaches `fn` as the subscription reader of mapped source `pairId`, and returns whether it did.
///
/// While it is attached, chunks go to `fn` instead of waiting to be mapped, the next one being asked for each time `fn`
/// returns. Chunks read before this call go to `fn` first, in order. Elm reads and cancels of the pair, and new pipes
/// from it, are refused because the side is locked. An attached reader does not keep the program running.
///
/// The pair keeps `ctx` without owning it and without looking at it. `ctx` may be null, and what it points to must
/// stay valid until `detachReader` or until the pair is erased.
///
/// Returns false, doing nothing, if `fn` is null, the id is not that of a mapped source, a reader is already attached,
/// a read is parked, a pipe reads from the pair, or mapped values are waiting to be read.
bool attachReader(int64_t pairId, ReaderFn fn, void* ctx);
/// Detaches the subscription reader of pair `pairId`, which is not called again. Chunks it was not given, and later
/// ones, wait for a read or a pipe as usual. Does nothing if the id is missing or no reader is attached.
void detachReader(int64_t pairId);

/// Pins pair `id`, so that it stays in the table after both its sides have ended. Nothing unpins a pair; only a heap
/// reset, which empties the table, removes it. A missing id does nothing.
void pinStream(int64_t id);

/// Pipes the readable side of pair `src` into the writable side of pair `dst`, with no Elm task to report the outcome
/// to, and returns whether the pipe was started.
///
/// The pipe has both sides to itself until it finishes. When `src` has ended and been drained, `dst` is closed. When
/// `src` has failed, `dst` is cancelled with its reason. When `dst` is closed or has failed, `src` is cancelled.
///
/// An unknown id does not stop the pipe from starting. A missing `src` counts as ended and a missing `dst` as closed,
/// except that a pair erased after that side failed still counts as failed while the table keeps its reason, which it
/// does for a limited number of pairs.
///
/// Returns false, doing nothing, if `src`'s readable side is in use (by a parked read, a pipe or a subscription
/// reader) or `dst`'s writable side is (by a write waiting for room or a pipe). May allocate and call Elm.
bool pipeStreams(int64_t src, int64_t dst);

} // namespace Eco::System

#endif // ECO_SYSTEM_STREAM_STREAM_HPP
