//===- WsDeflate.hpp - permessage-deflate compression of messages ---------===//
//
// The two ends of a WebSocket connection can agree to compress the messages they exchange, through an extension of
// the protocol called permessage-deflate. This component compresses and decompresses the payloads of those messages,
// using zlib.
//
// The payload of a compressed message is raw DEFLATE data, with no zlib or gzip wrapper. The sender compresses the
// message and ends it with a sync flush, which completes the output on a byte boundary with an empty stored block,
// whose last four bytes are 00 00 ff ff. Those four bytes, the *tail*, are the same every time, so the sender leaves
// them out and the receiver puts them back before inflating.
//
// DEFLATE saves space by referring back to bytes that came earlier, as far back as its *window* reaches. A window of
// n bits is 2^n bytes. With *context takeover*, a message may refer back into earlier messages, so one stream carries
// on from message to message, and the receiver must inflate every compressed message, in the order in which they were
// compressed. Without it, each message starts on a fresh stream. The two directions of a connection settle this
// separately.
//
// `Deflater` is the sending half and `Inflater` the receiving half. They do no IO and do not touch the Elm heap. They
// have no locks, so calls on one object must not overlap.
//
// Two facts about windows shape the details. zlib does not accept a window of 8 bits for raw deflate, so 9 bits are
// used in its place. A peer with an 8-bit window can read the result as long as zlib's deflate refers back no further
// than its window size less 262 bytes, which is 250 bytes for 9 bits. This component relies on that. The inflater
// always uses 15 bits, the largest window, because it can read what was compressed with any smaller one.
//
//===----------------------------------------------------------------------===//

#ifndef ECO_SYSTEM_WEBSOCKET_WS_DEFLATE_HPP
#define ECO_SYSTEM_WEBSOCKET_WS_DEFLATE_HPP

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>

namespace Eco::System {

namespace ws {

/// The most bytes of output that one `Inflater::step` produces. A small compressed input can inflate to a huge
/// output. Bounded steps let the caller stop between them, to apply a size limit or to wait until there is room.
constexpr size_t kInflateStep = 64 * 1024;

/// The compressing half of permessage-deflate, for one direction of one connection.
///
/// A message is compressed whole by `message`, or in parts by calls to `chunk` followed by `endMessage`. The two ways
/// may be mixed from one message to the next, as they share one stream.
///
/// A `Deflater` owns a zlib deflate stream, created by the first `chunk` or `message` and freed when the `Deflater`
/// is destroyed. It can be neither copied nor moved.
class Deflater {
public:
    /// Creates a deflater with a window of `windowBits` bits, clamped to 9..15. With `noContextTakeover`, the
    /// stream is reset at the end of every message, so no message refers back to an earlier one.
    Deflater(int windowBits, bool noContextTakeover);
    ~Deflater();
    Deflater(const Deflater&) = delete;
    Deflater& operator=(const Deflater&) = delete;

    /// Compresses the `n` bytes at `p` as the next part of the current message and appends the result to `out`. `p`
    /// may be null if `n` is 0.
    ///
    /// The output is flushed, so the receiver can inflate this part without waiting for more. Whatever a successful
    /// call appends ends with the tail, 00 00 ff ff, which `chunk` leaves in place. The payload of a message sent in
    /// parts can therefore be the output of its `chunk` calls followed by a single 00 byte, which the caller adds: it
    /// opens an empty stored block that the receiver's tail completes. A call with `n` 0 appends nothing if the
    /// stream has been flushed by an earlier call and not reset since.
    ///
    /// Returns false if zlib fails to create the stream or to compress. A failure to create the stream leaves `out`
    /// unchanged; a failure while compressing leaves whatever was already appended.
    bool chunk(const char* p, size_t n, std::string& out);
    /// Compresses the `n` bytes at `p` as one whole message, appends the payload to send to `out`, and ends the
    /// message as `endMessage` does. `p` may be null if `n` is 0.
    ///
    /// The payload has its tail removed and is never empty: if nothing else is left it is a single 00 byte, which
    /// opens an empty stored block that the receiver's tail completes.
    ///
    /// Returns false, without ending the message, in the cases in which `chunk` does, and leaves `out` as `chunk`
    /// does.
    bool message(const char* p, size_t n, std::string& out);
    /// Ends the current message, so that without context takeover the next one refers to nothing before it. With
    /// context takeover it does nothing. It produces no output.
    void endMessage();

private:
    /// The zlib stream and whether it has been created.
    struct Z;
    std::unique_ptr<Z> z_;
    int bits_; ///< The window bits used, already clamped to 9..15.
    bool noContext_;
};

/// The decompressing half of permessage-deflate, for one direction of one connection.
///
/// A message's compressed payload is given to `push` as it arrives, `finish` marks its end, and `step` inflates it a
/// bounded amount at a time. After `finish`, `push` must not be called until `step` has returned `Done` or the
/// message has been abandoned, because the new bytes would be taken as part of the same message.
///
/// A payload that is empty or cut short is not reliably detected. It can end in `Done`, with output that is not what
/// was sent, and with context takeover the next message can then fail or give wrong output too.
///
/// The sender may mark a block inside a message as the last of its DEFLATE stream (BFINAL), which makes it a *final
/// block*. The bytes after a final block are inflated as a new stream, which may still refer back to the output before
/// it.
///
/// An `Inflater` owns a zlib inflate stream, created by the first `step` and freed when the `Inflater` is destroyed.
/// It can be neither copied nor moved.
class Inflater {
public:
    /// What one call to `step` achieved.
    ///
    /// `Output`: some bytes were appended, and `step` should be called again. `NeedInput`: all pushed input is used
    /// and the message is not finished. Some output of that input may be held back until more is pushed or `finish`
    /// is called. `Done`: the message is finished and all its input is used. `Error`: inflating failed, and `error()`
    /// gives the reason.
    enum class Step : uint8_t { Output, NeedInput, Done, Error };

    /// Creates an inflater. With `noContextTakeover`, the window is dropped after every message, so a message that
    /// refers back to an earlier one fails.
    explicit Inflater(bool noContextTakeover);
    ~Inflater();
    Inflater(const Inflater&) = delete;
    Inflater& operator=(const Inflater&) = delete;

    /// Adds a copy of the `n` bytes at `p` to the compressed payload of the current message. `p` may be null if `n`
    /// is 0.
    void push(const char* p, size_t n);
    /// Marks the current message's payload as complete, and adds the tail, 00 00 ff ff, that the sender left out.
    /// Must be called once for each message that is not abandoned.
    void finish();
    /// Inflates pushed input, appending at most `maxOut` bytes to `out`. A `maxOut` of 0 or above `kInflateStep` is
    /// treated as `kInflateStep`.
    ///
    /// After `Done`, the next message may be pushed. `Error` is returned when the zlib stream cannot be created and
    /// when zlib cannot go on, because it finds the data invalid or has no memory. Bytes inflated before that may
    /// have been appended. Unless the stream could not be created, the message cannot be continued after an `Error`,
    /// and `abandonMessage` must be called before another is pushed.
    Step step(std::string& out, size_t maxOut);
    /// Returns whether pushed input, including the tail added by `finish`, is still waiting to be inflated.
    bool hasInput() const { return inOff_ < in_.size(); }
    /// Drops the current message, with its pushed input, and the window, even with context takeover. A later message
    /// that refers back to anything before this call fails. `error()` keeps its text.
    void abandonMessage();
    /// Returns the reason for the most recent `Error` from `step`, or an empty string if there has been none. The
    /// reference is valid while the `Inflater` lives, and its text changes at the next `Error`.
    const std::string& error() const { return err_; }

private:
    /// The zlib stream and whether it has been created.
    struct Z;
    /// Creates the zlib stream if it does not exist yet, and returns whether it exists.
    bool ensure();
    /// Starts a new raw stream, or does nothing if no stream has been created. With `keepWindow`, the new stream can
    /// refer back to the last 32 KiB of output, unless zlib fails to read the window out.
    void resetStream(bool keepWindow);
    std::unique_ptr<Z> z_;
    bool noContext_;
    std::string in_;         ///< Pushed input; the bytes before `inOff_` are already used.
    size_t inOff_ = 0;
    bool finished_ = false;  ///< `finish` was called for the current message.
    bool sawFinal_ = false;  ///< The current message contained a final block.
    std::string err_;
};

} // namespace ws

} // namespace Eco::System

#endif // ECO_SYSTEM_WEBSOCKET_WS_DEFLATE_HPP
