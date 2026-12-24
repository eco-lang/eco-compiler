//===- WsProtocol.hpp - The WebSocket codec as a connection protocol ------===//
//
// Once the opening handshake of a WebSocket is over, the two ends exchange frames until one of them closes, and
// somebody has to conduct that conversation. This component is our end of it. It turns the bytes that arrive into
// messages and the messages written into frames, answers pings, watches whether the peer is still there, and runs the
// closing handshake.
//
// What a WebSocket means does not depend on what carries its bytes, so the component is in two parts. The *core*,
// `WsCore`, is the state machine. It reaches its transport only through a *port*, an implementation of `WsPort`.
// `WsProtocol` is the port for a socket connection: it is the `ConnProtocol` installed on a `Conn`, and passes the
// `Conn`'s callbacks to the core and the core's writes, deadlines and closes to the `Conn`. Another port can carry the
// same core over something else. Frames themselves are built and parsed by `WsFrame.hpp`, which defines the frame
// terms used here (FIN, RSV1, opcode, masking, close code).
//
// Threads. The core has no locks. It is constructed before it is shared, and from then on is used only on the reactor
// thread, the IO thread of `IoReactor`; another thread reaches it by submitting a command that holds a `shared_ptr` to
// it. Results leave as plain data with no Elm heap values. A channel request is answered by one `ChannelResult`,
// posted with `postChannelResult`; `WsCore::bodyReqRead` and `WsCore::bodyClose` give the exceptions. Everything else
// is a `WsEvent`, posted with `postWsEvent`: a completed close or ping, a streamed body to be given a stream or
// discarded, and the end of the WebSocket. Every event carries the `wsId` and `gen` of the core's `WsConfig`.
//
// Terms used throughout:
//
//   * The *readable* is the channel source of incoming messages. One read request receives one message, with tag 1 for
//     text or 2 for binary, or the end of the messages. With `WsConfig::streamed` it receives not the message but an
//     announcement of its *body*: tag 3 (text) or 4 (binary) and a decimal id. The body is a separate channel source,
//     whose reads give the message's payload as it arrives.
//   * *Whole mode* is the other setting, in which a message is delivered in one piece.
//   * The *writable* is the channel sink of outgoing messages. Each write to it is one message. An *outgoing stream* is
//     a message written in pieces, through a channel of its own.
//   * *Failing the connection* is the response to a protocol error, invalid data, an oversized message, an internal
//     failure or a dead peer. It is described under "Failing".
//   * The *close information* is what the `Closed` event reports: a code, a reason, and whether the end was clean.
//     The first value set is kept, with one exception, given under "Closing".
//
// Input. A message is queued for the readable until a read request takes it. Reading from the transport is *paused*
// while the queued messages hold `WsCore::kReadHighBytes` bytes or number `WsCore::kReadHighCount`, while a body has
// `WsCore::kReadHighBytes` unread bytes, while compressed input waits for room in a body, and while input is held (see
// "Streamed receive"). While reading is paused the heartbeat and ping deadlines do not run, because a pong could not be
// seen. A ping is answered with a pong as soon as it is decoded, unless our Close is already queued or the peer's has
// been received.
//
// Output. Pings, pongs, the answer to the peer's Close, and the Close of a failure go straight to the port. Everything
// else waits in one queue, in order: messages, outgoing streams, and a Close of our own. The queue is written while the
// port holds fewer than `WsCore::kWriteHighBytes` unsent bytes, with messages cut into frames of at most
// `WsCore::kFragment` payload bytes. A client masks each frame it sends with fresh random bytes.
//
// Closing. The closing handshake is a Close frame in each direction.
//
//   * When we close, our Close is queued behind the data. From then on new messages cannot be written (they fail with
//     ECANCELED and "socket closed"), and incoming messages are discarded. An outgoing stream that is already open can
//     still be written, and holds our Close back until it ends. Our Close does not end a pause caused by unread
//     messages or an unread body, and the port is not to read the peer's Close until reading resumes.
//   * When the peer's Close arrives, its code, or 1005 if it has none, and its reason become the close information,
//     marked clean, and the readable ends after the messages already queued. If our Close is not queued yet, the data
//     still in the queue fails, and the Close is answered with the same code and no reason, or with an empty payload
//     if it had no code. A Close whose payload is malformed fails the connection instead.
//   * When our Close has been written and the peer's received, `Closed` is posted. A server then closes the transport,
//     and a client waits for the server to do so.
//
// `WsConfig::closeTimeout`, counted from when the first Close was queued or received, bounds all of this, provided a
// port was attached at that moment; when it passes, the WebSocket ends and the transport is aborted. If the write of
// our own Close fails before `Closed` has been posted, the close information is replaced by code 1006 with an empty
// reason, not clean. A transport that ends when no close information has been set gives the same.
//
// Failing. A Close frame is sent with a code that names the cause: 1002 for a protocol error, 1007 for invalid data,
// 1009 for a message that is too big, 1011 for an internal failure, 1001 for a dead peer. It is not sent if a Close of
// ours has already gone to the port. Input is ignored from then on, queued writes fail, `Closed` is posted at once, and
// the transport is closed. The close information, if none was set, is that code and its text, not clean. The readable,
// unless it has ended, fails after the messages already queued, with these errors:
//
//   * 1002: EPROTO, "ERR_WS_PROTOCOL: <text>"
//   * 1007: EPROTO, "ERR_WS_INVALID_DATA: <text>"
//   * 1009: EMSGSIZE, "ERR_WS_MESSAGE_TOO_BIG"
//   * 1011: EPROTO, "ERR_WS_INTERNAL_ERROR: <text>"
//   * a dead peer: ETIMEDOUT, "heartbeat ETIMEDOUT". Here the close information is 1006 with an empty reason, although
//     the peer is sent 1001.
//
// Liveness. The payload of a ping is an 8-byte counter. An explicit ping (`WsCore::startPing`) has the top bit clear,
// and the pong that echoes it completes it and every explicit ping sent before it. The heartbeat, when
// `WsConfig::heartbeatInterval` is set, sends a ping with the top bit set once nothing has been received for that
// interval, unless the WebSocket is closing. The peer counts as dead if no byte at all has arrived between that ping
// and its deadline.
//
// Streamed receive. A body's channel can only be made on the eco thread. When a message starts, the core posts a
// `BodyNeeded` event and queues the announcement, which waits until `WsCore::bodyReady` supplies the id. Text is
// checked as UTF-8 and is only cut between characters. When the last frame of a message has arrived the input is
// *held*: nothing more is decoded until the body has been read to its end or cancelled, so that two bodies never
// overlap. Closing the WebSocket ourselves, or cancelling the readable, also releases the held input, since later
// messages are then discarded. The rest of a cancelled body is still inflated and checked, then dropped. A body whose
// message is cut off, by a Close in either direction, a failure or the end of the transport, fails after the pieces it
// already has. (A message that has arrived in full but is still being inflated is not cut off by a Close.) The limit
// `WsConfig::maxMessage` does not apply to bodies.
//
// Streamed send. An outgoing stream takes its place in the queue when it is opened, and everything behind it waits
// until it ends. Its pieces go out as frames without FIN, and closing it sends a last frame with FIN. That frame is
// empty, except after compressed pieces, when it is the one byte 0x00: the header of an empty block, which the bytes
// 00 00 ff ff that the receiver appends to a compressed message complete. Without it those bytes would open a block
// that never ends, and with a compression state shared between messages the next one would be read wrongly. A message
// cannot be completed once it is cut off after its first frame, so aborting a stream then fails the connection with
// 1011.
//
// Compression (`WsConfig::deflate`) is the permessage-deflate extension, implemented by `WsDeflate.hpp`. A message is
// inflated in steps of at most `ws::kInflateStep` bytes, so that the size limit and a full body can stop it. Data that
// the inflater rejects fails the connection with 1007. The inflater does not reliably detect a payload that is empty or
// cut short, and such a message can be delivered with the wrong content. Messages of at least `WsConfig::threshold`
// bytes are compressed when sent, and the pieces of outgoing streams always are.
//
//===----------------------------------------------------------------------===//

#ifndef ECO_SYSTEM_WEBSOCKET_WS_PROTOCOL_HPP
#define ECO_SYSTEM_WEBSOCKET_WS_PROTOCOL_HPP

#include "eco-system/Core/ByteChannel.hpp"
#include "eco-system/Socket/Conn.hpp"
#include "eco-system/WebSocket/WsDeflate.hpp"
#include "eco-system/WebSocket/WsFrame.hpp"

#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace Eco::System {

/// The settings of one open WebSocket, fixed when its `WsCore` is made.
///
/// Durations are in milliseconds. Nothing checks the values here; the comments say what each value does.
struct WsConfig {
    bool server = false;                     ///< True on the server side: incoming frames must be masked, ours are not.
    /// The largest payload of a message in Whole mode, in bytes after inflating. A larger one fails the connection with
    /// 1009, unless incoming messages are being discarded. A value of 0 is not "no limit": it allows only empty
    /// messages. Streamed mode ignores it.
    uint64_t maxMessage = 16 * 1024 * 1024;
    int64_t heartbeatInterval = 0;           ///< Silence before a heartbeat ping is sent; 0 or less: no heartbeat.
    int64_t heartbeatTimeout = 0;            ///< How long any ping waits for its pong; 0 or less: 30 seconds.
    int64_t closeTimeout = 30000;            ///< How long the closing handshake may take before we abort.
    int64_t wsId = 0;                        ///< The id copied into every `WsEvent` this core posts.
    uint64_t gen = 0;                        ///< The heap generation copied into every `WsEvent` this core posts.
    bool streamed = false;                   ///< Messages arrive as bodies, not whole; see the file comment.
    // permessage-deflate: the `our*` settings are how we compress, the `peer*` settings how the peer does. A
    // `NoContext` setting says that each message is compressed without reference to earlier ones.
    bool deflate = false;
    int64_t threshold = 0;                   ///< In bytes: shorter messages go uncompressed. Not for outgoing streams.
    bool ourNoContext = false;
    int ourBits = 15;                        ///< Our window bits, given to `ws::Deflater`, which clamps them to 9..15.
    bool peerNoContext = false;
    int peerBits = 15;                       ///< Not read by `WsCore`; its inflater always uses a 15-bit window.
};

/// A transport a `WsCore` runs over.
///
/// The core calls its port on the reactor thread, from inside its own functions and from inside the `done` callbacks it
/// gives to `portWrite`. An implementation may call back into the core before any of these functions returns.
///
/// An implementation must pass received bytes to `WsCore::portData`, and report the end of input with
/// `WsCore::portEof`, a failure with `WsCore::portError`, and room for more output with `WsCore::portWritable`. It
/// should read more only while `WsCore::wantsRead` returns true; `WsCore::portData` may still be given bytes that were
/// read already. It must call `WsCore::portClosed` once the transport has ended, for whatever reason, because requests
/// may still be waiting for that. The core keeps a raw pointer to its port from `WsCore::attach` on, so an
/// implementation must also call `WsCore::detachPort` before it is destroyed.
class WsPort {
public:
    virtual ~WsPort() = default;
    /// Sends `bytes` after the bytes of earlier calls. An implementation must call `done`, which may be null, exactly
    /// once: with 0 when the bytes have been taken, or with an errno when they cannot be sent. It may do so before this
    /// returns. What counts as taken is for the implementation to say, and need not mean that the bytes have left the
    /// process.
    virtual void portWrite(std::string bytes, std::function<void(int err)> done) = 0;
    /// Returns the number of bytes given to `portWrite` and not yet taken. The core stops writing data while this is
    /// `WsCore::kWriteHighBytes` or more, and goes on when `WsCore::portWritable` is called.
    virtual size_t portOutbound() const = 0;
    /// Arranges for `WsCore::portTimer(timerId)` to be called at monotonic time `monoMs`, on the clock of
    /// `IoReactor::nowMs`, replacing any earlier deadline for that id, or cancels the deadline when `monoMs` is 0. The
    /// core uses the ids `Conn::kTimerHeartbeat`, `Conn::kTimerPong` and `Conn::kTimerCloseHandshake`.
    virtual void portSetDeadline(int timerId, int64_t monoMs) = 0;
    /// Tells the port that `WsCore::wantsRead` may have become true. The core does not report that it has become false,
    /// so an implementation should check it before each read.
    virtual void portUpdateInterest() = 0;
    /// Ends the transport in an orderly way after the bytes already written, waiting at most `drainMs` milliseconds for
    /// it to finish.
    virtual void portCloseGraceful(int64_t drainMs) = 0;
    /// Ends the transport at once.
    virtual void portAbort() = 0;
};

/// The state machine of one open WebSocket, as the file comment describes, independent of its transport.
///
/// A core has identity: it cannot be copied or moved, and must be owned by a `std::shared_ptr`, because the write
/// completions it gives its port share ownership of it. It does no IO until `attach`; data written before that is
/// queued. It runs over one port in its life: once its transport is gone it cannot be given another. Every function
/// must be called on the reactor thread. The constructor and the destructor may run on any thread.
///
/// The WebSocket has *ended* once its `Closed` event is posted, which happens once. Requests made after that are still
/// answered, most of them with an error.
class WsCore : public ws::WsDecoder::Sink, public std::enable_shared_from_this<WsCore> {
public:
    /// The number of bytes, in queued whole messages or in a body's queued pieces, at which reading pauses until some
    /// are taken.
    static constexpr size_t kReadHighBytes = 1024 * 1024;
    /// The number of queued messages and announcements at which reading pauses until some are taken. It bounds a queue
    /// of small messages, which `kReadHighBytes` would let grow long.
    static constexpr size_t kReadHighCount = 1024;
    /// The number of bytes unsent by the port at which the core stops writing from its data queue.
    static constexpr size_t kWriteHighBytes = 64 * 1024;
    /// The largest payload, in bytes, of one outgoing data frame.
    static constexpr size_t kFragment = 256 * 1024;
    /// The size, in bytes, up to which queued pieces of a body are joined into one read.
    static constexpr size_t kBodyChunk = 256 * 1024;
    /// How long, in milliseconds, the port may take over a graceful end of the transport.
    static constexpr int64_t kDrainMs = 2000;

    /// Creates a core with the settings `cfg`, not yet attached to a port.
    explicit WsCore(WsConfig cfg);
    ~WsCore() override;

    // --- Port side ------------------------------------------------------------
    /// Starts using `port`, which must not be null and must stay valid until it calls `detachPort`. Starts the
    /// heartbeat, if there is one, and writes what was queued before.
    void attach(WsPort* port);
    /// Treats the transport as gone, and forgets `port` if it is the attached port. The transport counts as gone even
    /// if `port` was never attached. This does not end the WebSocket; `portClosed` does that.
    void detachPort(WsPort* port);
    /// Takes `n` received bytes at `data`, which need be valid only during the call. They are decoded at once, unless
    /// input is held or this is called from inside decoding; then a copy waits. Bytes received after the peer's Close
    /// or a failure are ignored.
    void portData(const char* data, size_t n);
    /// Handles the end of the incoming byte stream by closing the transport. Unless the peer's Close was received or
    /// the connection failed before, this also ends the WebSocket: the close information becomes 1006, not clean, if
    /// none was set, and the readable fails with ECONNRESET and "socket closed".
    void portEof();
    /// Ends the WebSocket after a transport error, and aborts the transport. The readable, unless it has ended, fails
    /// with `err` (EIO if 0) and `reason`.
    void portError(int err, const std::string& reason);
    /// Writes queued data, now that the port has room.
    void portWritable();
    /// Handles the passing of the deadline `timerId` set through `WsPort::portSetDeadline`; other ids are ignored. When
    /// the closing handshake has taken too long, this ends the WebSocket, with ETIMEDOUT for a readable that has not
    /// ended, and aborts the transport.
    void portTimer(int timerId);
    /// Ends the WebSocket because the transport is gone. Requests that still wait complete: writes fail with ECANCELED
    /// and "socket closed", and so do reads once the messages already queued have been taken, unless the readable had
    /// ended before. The close information becomes 1006, not clean, if none was set. Calling it again has no further
    /// effect.
    void portClosed();
    /// Returns whether the port should read: `attach` has been called, the transport is not gone, and reading is not
    /// paused. Once the peer's Close was received or the connection failed, a pause no longer counts, because input is
    /// then ignored and only its end matters.
    bool wantsRead() const;
    /// Returns whether `attach` has been called, whatever has happened to the transport since.
    bool isAttached() const { return attached_; }

    // --- Channel requests (from the faces' submits) ----------------------------
    /// Asks for the next message, or in streamed mode the next announcement, on the readable channel `chan`. The answer
    /// is a Read result carrying `token`. After `readShutdown` it is ECANCELED, at once.
    void reqRead(uint64_t chan, uint64_t token);
    /// Answers a close of the readable channel `chan` with success, at once. It does not affect the WebSocket.
    void readClose(uint64_t chan, uint64_t token);
    /// Cancels the readable. Pending and later reads fail with ECANCELED, queued messages are dropped, and later
    /// messages are discarded. In streamed mode a body still being received continues to its end. The channel pair of
    /// each body whose announcement is dropped is handed back with a `BodyDispose` event, at once or, if it is not made
    /// yet, from `bodyReady`.
    void readShutdown();
    /// Queues `bytes` from the writable channel `chan` as one message, text when `tag` is 1 and binary otherwise. The
    /// boolean is not used, and text is not checked to be UTF-8.
    ///
    /// The answer is a Write result carrying `token`, posted when the port has taken the last frame. A success reports
    /// the size of `bytes`, whether or not they were compressed. The write fails with ECANCELED and "socket closed", at
    /// once if our Close is queued, the WebSocket has ended or the transport is gone. It fails in the same way later if
    /// the message is still queued when the connection fails, the WebSocket ends or, unless our Close is queued by
    /// then, the peer's Close arrives. It fails with "write <ERRNO>" when the port reports another error.
    void reqWrite(uint64_t chan, uint64_t token, int64_t tag, bool text, std::string bytes);
    /// Closes the writable channel `chan`: sends a Close with code 1000 behind the queued data, unless a Close of ours
    /// is queued already.
    ///
    /// The answer is a Close result carrying `token`, a success once the port has taken our Close frame. If the
    /// transport ends or the closing handshake times out before that, it is ECANCELED with "socket closed". If our
    /// Close has been written before, the WebSocket has ended or the transport is gone, the answer comes at once, and
    /// is a success if our Close was written or the close information is clean.
    void writeClose(uint64_t chan, uint64_t token);
    /// Cancels the writable by failing the connection with 1011. Does nothing if our Close is queued, the connection
    /// has failed, the WebSocket has ended or the transport is gone.
    void writeShutdown();

    // --- Streamed receive: a body's channel (WsBodyChannel) -------------------
    /// Records that body `seq` has the channel pair `pairId`, which lets its announcement reach the readable. If the
    /// announcement is no longer queued, because the readable was cancelled, a `BodyDispose` event hands the pair back.
    void bodyReady(uint64_t seq, int64_t pairId);
    /// Asks for the next piece of body `seq` on its channel `chan`, answered by a Read result carrying `token`. The
    /// answer is ECANCELED, at once, if the body was cancelled or is not the current one, as when its end has been
    /// read. At most one read of a body may be waiting at a time: a read still waiting when another has received the
    /// body's end or error is never answered.
    void bodyReqRead(uint64_t seq, uint64_t chan, uint64_t token);
    /// Answers a close of a body's channel `chan` with success, at once; a `token` of 0 posts nothing. It neither
    /// finishes nor cancels the body.
    void bodyClose(uint64_t chan, uint64_t token);
    /// Cancels body `seq`: its pending reads fail with ECANCELED and the rest of its message is dropped as it arrives.
    /// Does nothing if `seq` is not the current body or was cancelled before.
    void bodyCancel(uint64_t seq);

    // --- Streamed send: an outgoing stream (openOutgoing, WsOutChannel) --------
    /// Opens outgoing stream `seq`, a message with `opcode` sent in pieces, behind the data already queued. `seq` must
    /// not be 0 or the number of a stream still open. If our Close is queued, the WebSocket has ended or the transport
    /// is gone, the stream is opened *dead*: its writes and its close fail.
    void openOutgoing(uint64_t seq, uint8_t opcode);
    /// Queues `bytes` as the next piece of stream `seq`, answered by a Write result carrying `token` on channel `chan`
    /// when the port has taken its last frame. An empty piece sends nothing and succeeds at once.
    ///
    /// Fails with ECANCELED and "socket closed" if the stream is unknown, dead or being closed, or the transport is
    /// gone, and with "write <ERRNO>" when the port reports another error. A piece still queued fails with ECANCELED
    /// and "socket closed" too when the connection fails, the WebSocket ends or, unless our Close is queued by then,
    /// the peer's Close arrives. A stream opened before our Close was queued can still be written after it.
    void outWrite(uint64_t seq, uint64_t chan, uint64_t token, std::string bytes);
    /// Ends stream `seq` with its last frame, answered by a Close result carrying `token` on `chan` when the port has
    /// taken that frame. Fails with ECANCELED and "socket closed" in the cases in which `outWrite` does; a dead stream
    /// is then forgotten. If the port reports an error, the result carries that error, with "socket closed".
    void outClose(uint64_t seq, uint64_t chan, uint64_t token);
    /// Abandons stream `seq`; an unknown one is ignored. If its first frame has been written, the connection fails with
    /// 1011, unless it has failed already, the WebSocket has ended or the transport is gone. Otherwise the stream is
    /// forgotten, and its pending writes and close fail with ECANCELED.
    void outAbort(uint64_t seq);

    // --- Kernels -------------------------------------------------------------------
    /// Sends a Close with `code` and `reason` behind the queued data, unless a Close of ours is queued already, in
    /// which case `code` and `reason` are not used. `code` is not checked; 0 sends an empty payload. `reason` must be
    /// valid UTF-8, and is cut to 123 bytes.
    ///
    /// `OpDone(token)` is posted once the port has taken our Close frame or, without that, when the transport ends or
    /// the closing handshake times out. It is posted at once if our Close has been written before, the WebSocket has
    /// ended or the transport is gone. It never reports a failure.
    void startClose(int code, const std::string& reason, uint64_t token);
    /// Sends a ping, and posts `PingDone(token)`: with the round-trip time in milliseconds when its pong arrives, or
    /// failed with ETIMEDOUT when that takes too long, or with ECANCELED when the WebSocket ends first. Fails with
    /// ECANCELED at once if our Close is queued, the WebSocket has ended, or the transport is gone. Call it after
    /// `attach`: a ping started earlier is never sent.
    void startPing(uint64_t token);
    /// Abandons the WebSocket at once. It aborts the transport, whose end then ends the WebSocket through `portClosed`,
    /// or calls `portClosed` itself when there is no transport.
    void abortNow();

private:
    /// One entry of the data queue: a message, a graceful Close frame, or the place of an outgoing stream. The pieces
    /// of an outgoing stream are entries of the same kind, held in its `OutStream`.
    struct OutItem {
        std::string frame;         ///< The payload of a message or piece, or a whole encoded Close frame.
        size_t offset = 0;         ///< How much of `frame` earlier frames have sent.
        uint8_t opcode = 0;        ///< A message's `ws::kOpText` or `ws::kOpBinary`; not set for a piece.
        // The write to answer after the last frame.
        uint64_t chan = 0, token = 0;
        bool isClose = false;
        uint64_t streamSeq = 0;    ///< Nonzero for the place of outgoing stream `streamSeq`.
        bool prepared = false;     ///< The payload has been compressed, or chosen to go uncompressed.
        bool compressed = false;   ///< RSV1 goes on the first frame. Not set for a piece.
        size_t size = 0;           ///< The size reported to the write: the payload's size before compression.
    };
    /// The state of one outgoing stream.
    struct OutStream {
        uint8_t opcode = 0;
        bool started = false;      ///< A frame has gone out, so later frames are continuations.
        bool compress = false;
        bool closing = false;      ///< `outClose` was called: end the message after `chunks`.
        bool dead = false;         ///< Writes and the close fail: it was opened too late, or has failed.
        // The close request to answer when the last frame has been written.
        uint64_t closeChan = 0, closeToken = 0;
        std::deque<OutItem> chunks;   ///< Pieces not yet sent in full.
    };
    /// One entry for the readable: a whole message, or the announcement of a body.
    struct InMsg {
        int64_t tag = 0;           ///< 1 text, 2 binary, 3 a text body, 4 a binary body.
        std::string data;          ///< The message, or the body's pair id in decimal once `ready`.
        bool ready = true;         ///< False for a body whose pair has not been made yet.
        uint64_t bodySeq = 0;      ///< The announced body; 0 for a whole message.
    };
    /// An explicit ping waiting for its pong.
    struct Ping {
        std::string payload;
        uint64_t token;
        int64_t sentMs;
        int64_t deadline;   ///< 0 when it was sent while reading was paused; set when reading resumes.
    };
    /// How the readable or a body ended: not yet, at its end, or with an error.
    enum class ReadEnd : uint8_t { None, Eof, Error };

    /// A pending read request on a channel.
    struct ReadReq { uint64_t chan, token; };
    /// The body of the streamed message being received, or of one received whose end has not been read.
    struct Body {
        uint64_t seq = 0;
        bool text = false;
        int64_t pairId = 0;                  ///< 0 until `bodyReady`.
        std::deque<std::string> q;           ///< Pieces not yet read.
        size_t qBytes = 0;
        std::string partial;                 ///< The start of a text character whose other bytes have not arrived.
        std::deque<ReadReq> reads;
        ReadEnd end = ReadEnd::None;
        int err = 0;
        std::string reason;
        bool cancelled = false;
        bool endDelivered = false;           ///< A read has received the end or the error.
        bool messageDone = false;            ///< No more payload will arrive for it.
    };

    // The decoder's sink.
    /// Queues a whole message for the readable, unless input is ignored or the readable was cancelled.
    void onMessage(uint8_t opcode, std::string&& payload) override;
    /// Handles a control frame as the file comment describes: answers a ping, completes the pings a pong answers, and
    /// acts on the peer's Close.
    void onControl(uint8_t opcode, std::string&& payload) override;
    /// Starts receiving a message in raw data mode, and in streamed mode makes and announces its body.
    void onDataStart(uint8_t opcode, bool compressed) override;
    /// Passes payload bytes of the current message on, through the inflater if it is compressed.
    void onDataChunk(const char* data, size_t n) override;
    /// Handles the arrival of the current message's last frame: finishes the message, or has the rest of it inflated.
    /// In streamed mode it first holds the input or, if the readable was cancelled during the message, starts
    /// discarding.
    void onDataEnd() override;

    /// Decodes the waiting input until it is used up, held or ignored, and fails the connection if the decoder failed.
    /// Does nothing when called from inside decoding.
    void processInput();
    /// Takes the next `n` payload bytes of the current message, already inflated, and appends them to the message or
    /// its body, unless the readable (in Whole mode) or the body was cancelled or the body has ended. Fails the
    /// connection with 1007 if text is not UTF-8, and in Whole mode with 1009 if the message is over `maxMessage`.
    void deliverData(const char* p, size_t n);
    /// Inflates the current compressed message a step at a time, passing on the output, until it needs input, is done,
    /// or, in streamed mode, its body holds `kReadHighBytes`. Fails the connection with 1007 if the inflater reports an
    /// error. Does nothing when called from inside itself.
    void pumpInflate();
    /// Finishes the current message by queueing it for the readable or ending its body, or fails the connection with
    /// 1007 if its text ends inside a character.
    void messageComplete();
    /// Forgets the message being received, which will not complete, together with the inflater's window. Later
    /// compressed messages may then be unreadable, so incoming messages must be ignored or discarded from here on.
    void abandonRx();
    /// Makes the body of a message starting with `opcode`, queues its announcement, and posts `BodyNeeded`.
    void startBody(uint8_t opcode);
    /// Answers the body's pending reads from what it holds, and then one read from its end. Afterwards it resumes
    /// inflating, which may have stopped for lack of room, and drops the body if it is finished.
    void deliverBody();
    /// Ends the body with the error `err` and `reason`, after the pieces it already holds, unless it has ended. No more
    /// payload is expected for it either way.
    void bodyFail(int err, const std::string& reason);
    /// Drops the body, and releases the held input, once its end has been read, or once it was cancelled and nothing
    /// more will arrive for it.
    void maybeFinishBody();
    /// Releases the input, if it is held, and decodes what was waiting.
    void releaseHold();
    /// Fails the pending writes and close of `s` with ECANCELED and `reason`, and makes it dead.
    void failStream(OutStream& s, const std::string& reason);
    /// Answers the readable's pending reads from the queued messages, and then from its end. It stops at an
    /// announcement whose channel pair has not been made.
    void deliverReads();
    /// Ends the readable after the queued messages, with `how` and, for an error, `err` and `reason`. Only the first
    /// call has an effect.
    void endReadable(ReadEnd how, int err, const std::string& reason);
    /// Writes a control frame with `payload` straight to the port, ahead of the data queue. `done`, which may be null,
    /// is given to `WsPort::portWrite`. If there is no port or the transport is gone, the frame is dropped and `done`
    /// receives ECANCELED at once.
    void writeControl(uint8_t opcode, const std::string& payload, std::function<void(int)> done);
    /// Returns a frame with the given FIN, opcode and RSV1 and the `n` payload bytes at `p`, masked if we are the
    /// client.
    std::string buildFrame(bool fin, uint8_t opcode, const char* p, size_t n, bool rsv1 = false);
    /// Appends message `bytes` with `opcode` to the data queue, to answer `token` on `chan` when it is written.
    void queueMessage(uint8_t opcode, std::string bytes, uint64_t chan, uint64_t token);
    /// Writes frames from the head of the data queue while the port has room. A message or piece that is to be
    /// compressed is compressed when it first reaches the head. An outgoing stream at the head with nothing to send
    /// stops it. Fails the connection with 1011 if compressing fails. Does nothing when called from inside itself.
    void pumpWrites();
    /// Queues our Close with `code` and `reason` behind the data, unless one is queued already. From then on the
    /// writable is closed and incoming messages are discarded, a body still receiving frames fails, held input is
    /// released, and, if a port is attached, the closing-handshake deadline runs.
    void queueGracefulClose(int code, const std::string& reason);
    /// Handles the end of the write of our Close frame. On success (`err` 0) it answers the waiting `startClose` and
    /// `writeClose` requests, and finishes the closing handshake if the peer's Close is in too. On failure the
    /// handshake cannot complete: the close information becomes 1006, not clean, unless `Closed` has been posted, and
    /// the requests go on waiting for `ended`. That relies on the port reporting the end of its transport after a
    /// failed write.
    void closeFrameWritten(int err);
    /// Fails every queued message, and every outgoing stream's pending requests, with ECANCELED and `reason`. A queued
    /// Close is dropped, and its requests go on waiting.
    void failQueued(const std::string& reason);
    /// Fails the connection with `code`, as the file comment describes, with `text` as the reason in the Close frame,
    /// the close information and the readable's error.
    void failConnection(int code, const std::string& text);
    /// Fails the connection with separate values for each place they go: `frameCode` and `frameText` in the Close
    /// frame, `infoCode` and `infoReason` (cut to 123 bytes) in the close information, and `readErr` and `readReason`
    /// for the readable and an unfinished body. Does nothing once the connection has failed or `Closed` has been
    /// posted.
    void failWith(int frameCode, const std::string& frameText, int infoCode,
                  const std::string& infoReason, int readErr, const std::string& readReason);
    /// Posts `Closed` once our Close has been written and the peer's received, unless the connection failed, and then
    /// closes the transport on the server side.
    void finishIfDone();
    /// Sets the close information, unless it has been set already.
    void setCloseInfo(int code, const std::string& reason, bool clean);
    /// Posts `Closed` with the close information (1006, not clean, if none was set) and fails the pending pings with
    /// ECANCELED. Only the first call has an effect.
    void postClosed();
    /// Ends the WebSocket because its transport has ended or is about to be ended. The readable and an unfinished body
    /// fail with `err` and `reason`, queued data fails, the requests waiting for our Close are answered (those of
    /// `writeClose` with ECANCELED), and `Closed` is posted, with 1006, not clean, if no close information was set. The
    /// boolean is not used. What has already ended or been posted stays as it was.
    void ended(int err, const std::string& reason, bool abort);
    /// Posts the Write result `token` on `chan`: `n` bytes written, or the error `err` with `reason`.
    void postWriteResult(uint64_t chan, uint64_t token, int err, const std::string& reason, size_t n);
    /// Posts `OpDone(token)`, unless `token` is 0.
    void postOpDone(uint64_t token);
    /// Posts `PingDone(token)`: a success with `rtt` milliseconds, or a failure with the errno name `code` and `msg`.
    void postPing(uint64_t token, bool ok, int64_t rtt, const std::string& code, const std::string& msg);
    /// Pauses or resumes reading, by the rule in the file comment. Pausing cancels the heartbeat and ping deadlines.
    /// Resuming starts them afresh from now and tells the port.
    void checkPause();
    /// Sets the heartbeat deadline to monotonic time `at`, if there is a heartbeat and a live port.
    void armHeartbeat(int64_t at);
    /// Sets the ping deadline to the earliest one among the heartbeat ping and the pending explicit pings, or cancels
    /// it when there is none.
    void armPongTimer();
    /// Fails the connection because the peer is dead, as the file comment describes.
    void heartbeatTimeout();
    /// Returns how long a ping, explicit or the heartbeat's, waits for its pong: `WsConfig::heartbeatTimeout`, or a
    /// default when that is 0 or less.
    int64_t pingTimeoutMs() const;
    /// Tells a live port that `wantsRead` may have become true.
    void updateInterest();

    WsConfig cfg_;
    /// The attached port, or null before `attach` and after `detachPort`. Not owned; it detaches itself before it is
    /// destroyed.
    WsPort* port_ = nullptr;
    bool attached_ = false;
    bool transportGone_ = false;   ///< Final: `detachPort` or `portClosed` was called. `port_` may still be set.
    ws::WsDecoder decoder_;

    // Input.
    bool processing_ = false;      ///< The decoder is running.
    std::string pendingIn_;        ///< Received bytes not yet decoded: they arrived while decoding, or are held.
    bool inputDone_ = false;       ///< The peer's Close was received or the connection failed: input is ignored.
    uint64_t rxBytes_ = 0;         ///< Bytes received so far, decoded or not.
    int64_t lastRxMs_ = 0;         ///< When bytes last arrived, or `attach` was called or reading resumed.

    // Raw data mode (streamed, or deflate): the message being received.
    bool rxActive_ = false;
    bool rxCompressed_ = false;
    bool rxEndPending_ = false;    ///< Its last frame has arrived and it is still being inflated.
    uint8_t rxOpcode_ = 0;
    uint64_t rxSize_ = 0;          ///< Whole mode: the inflated bytes so far.
    std::string rxBuf_;            ///< Whole mode: the message so far.
    ws::Utf8Validator rxUtf8_;
    bool pumpingInflate_ = false;
    std::string inflateOut_;       ///< The output of one inflate step, kept to reuse its memory.
    std::unique_ptr<ws::Inflater> inflater_;   ///< Null until the first compressed message arrives.
    std::unique_ptr<ws::Deflater> deflater_;   ///< Null until something is first compressed.

    // Streamed receive.
    std::unique_ptr<Body> body_;   ///< The current body, or null between bodies.
    uint64_t bodySeq_ = 0;         ///< The number of the latest body; the first is 1.
    bool held_ = false;            ///< The input is held; see "Streamed receive" in the file comment.
    bool discardAfterMessage_ = false;   ///< Start discarding when the message in progress ends.

    // The readable.
    std::deque<InMsg> msgQ_;
    size_t msgQBytes_ = 0;         ///< The bytes of the whole messages in `msgQ_`; announcements count 0.
    std::deque<ReadReq> readReqs_;
    ReadEnd readEnd_ = ReadEnd::None;
    int readErr_ = 0;
    std::string readReason_;
    bool readShut_ = false;        ///< `readShutdown` was called.
    bool paused_ = false;

    // The writable.
    std::deque<OutItem> outQ_;
    bool pumping_ = false;         ///< `pumpWrites` is running.
    bool writeClosed_ = false;     ///< No new message or stream is accepted.
    std::vector<std::pair<uint64_t, uint64_t>> closeWaiters_;   ///< `writeClose` requests, as (chan, token).
    std::vector<uint64_t> closeOps_;                            ///< `startClose` tokens.
    std::map<uint64_t, OutStream> outStreams_;                  ///< Outgoing streams by sequence number.

    // Close state. Our Close takes up to three steps, each with its flag: queued (`closeQueued_`, set when it enters
    // `outQ_`, or when it is about to be written directly, as the answer to the peer's Close and the Close of a failure
    // are), handed to the port (`closeSent_`), and written (`closeWritten_`, set only when the port reports success).
    // `failQueued` can drop a queued Close, which is why `failWith` tests `closeSent_`: it sends a Close of its own
    // unless one has been handed over. The waiting requests (`closeOps_`, `closeWaiters_`) are answered by a successful
    // write or, failing that, by `ended`. `ended` leaves `closeWritten_` false, so that a `writeClose` made after an
    // end that was not clean fails.
    bool closeQueued_ = false;
    bool closeSent_ = false;
    bool closeWritten_ = false;
    bool closeReceived_ = false;
    bool failed_ = false;
    bool infoSet_ = false;         ///< `closeCode_`, `closeReason_` and `clean_` have been set.
    int closeCode_ = ws::kCloseAbnormal;
    std::string closeReason_;
    bool clean_ = false;
    bool closedPosted_ = false;
    bool tcpClosing_ = false;      ///< The port has been asked to close gracefully.

    // Ping / heartbeat.
    uint64_t pingCounter_ = 0;     ///< The number of pings sent, both kinds.
    std::vector<Ping> pings_;
    bool hbPingSent_ = false;      ///< A heartbeat ping is waiting for its pong.
    uint64_t rxAtPing_ = 0;        ///< `rxBytes_` when the heartbeat ping was sent.
    int64_t hbDeadline_ = 0;       ///< The heartbeat ping's deadline; 0: none.
};

/// The `WsPort` of a WebSocket over a `Conn`, installed on it as its `ConnProtocol`.
///
/// It passes the `Conn`'s callbacks to its core and the core's calls to the `Conn`. It uses the `Conn` from `onOpen`
/// on; before that its port calls do nothing, except that a write fails with ECANCELED. When the `Conn` closes, a close
/// hook tells the core that the transport is gone, if the core still exists. Destroying a `WsProtocol` detaches it from
/// its core.
class WsProtocol final : public ConnProtocol, public WsPort {
public:
    /// Creates the port of `core`, which must not be null. `preamble`, if not empty, is written to the `Conn` when the
    /// protocol is installed, ahead of every frame; it is meant for the HTTP response that accepts a server's
    /// handshake. If writing it fails, the core is told as for any failed write, through `onError`.
    explicit WsProtocol(std::shared_ptr<WsCore> core, std::string preamble = std::string())
        : core_(std::move(core)), preamble_(std::move(preamble)) {}
    ~WsProtocol() override;

    /// Starts using `c`: installs the close hook, writes the preamble, and attaches the port to the core.
    void onOpen(Conn& c) override;
    void onData(Conn& c, std::string_view bytes) override;
    void onEof(Conn& c) override;
    void onError(Conn& c, int err, const std::string& code) override;
    void onWritable(Conn& c) override;
    void onTimer(Conn& c, int timerId) override;
    void onCloseAll(Conn& c) override;
    bool wantsRead() const override;

    /// Bytes count as taken when the transport of the `Conn` has accepted them.
    void portWrite(std::string bytes, std::function<void(int err)> done) override;
    size_t portOutbound() const override;
    void portSetDeadline(int timerId, int64_t monoMs) override;
    void portUpdateInterest() override;
    void portCloseGraceful(int64_t drainMs) override;
    /// Closes the `Conn` without asking for a TCP reset.
    void portAbort() override;

private:
    std::shared_ptr<WsCore> core_;
    std::string preamble_;   ///< Written in `onOpen`, then emptied.
    /// The `Conn`, or null before `onOpen`. Not owned: the `Conn` owns this protocol, and so outlives it.
    Conn* conn_ = nullptr;
};

} // namespace Eco::System

#endif // ECO_SYSTEM_WEBSOCKET_WS_PROTOCOL_HPP
