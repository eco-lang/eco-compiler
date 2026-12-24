//===- Http2Client.hpp - The WebSocket client over HTTP/2 ----------------===//
//
// A WebSocket dial can offer HTTP/2 as well as HTTP/1.1. When the server chooses HTTP/2 during the TLS handshake (by
// the ALPN name "h2"), the WebSocket has to be opened and carried in a different way, and this component does that. It
// is the connection's protocol from then on.
//
// HTTP/2 divides a connection into *streams*, and a WebSocket occupies one of them. It is opened with an *extended
// CONNECT*: a CONNECT request with a `:protocol` field, which a client may send only after the server's SETTINGS frame
// has set ENABLE_CONNECT_PROTOCOL to 1. After a 2xx answer the stream is a pipe for the same bytes that a WebSocket
// over HTTP/1.1 sends on its socket, carried in DATA frames. `H2StreamPort` connects that pipe to the WebSocket codec.
// `Http2ClientProtocol` supplies the pipe: it runs an nghttp2 client session, which has no socket of its own, over the
// bytes of a `Conn`. It opens at most one stream, and when that closes the connection is closed too.
//
// HTTP/2 has flow control: a receiver grants a *window*, a number of DATA bytes the sender may still send, for each
// stream and for the whole connection, and *credits* bytes back as it deals with them. Here the connection's window is
// credited as soon as DATA arrives, and the stream's only when the codec has taken the bytes. So the stream's window
// is what holds back a server that sends faster than the codec reads.
//
// The protocol goes through these steps.
//
//   1. It sends its SETTINGS (no server push; an initial stream window of `kInitialWindow`) and waits for the
//      server's.
//   2. If the server's first SETTINGS allow it, it sends the extended CONNECT: `:method` CONNECT, `:protocol`
//      websocket, `:scheme` https, `:path` from `DialSpec::target` ("/" if that is empty), `:authority` from
//      `DialSpec::authority`, then `DialSpec::h2Headers`. If they do not, it ends the session with GOAWAY(NO_ERROR),
//      closes the connection gracefully and calls `DialJob::redialHttp1`.
//   3. It reports the final response HEADERS with `DialJob::h2HeadDone`, whether or not the status is a success, and
//      skips informational (1xx) responses before it. A response that nghttp2 refuses is not reported, and the dial
//      fails; status 101 and an informational response with END_STREAM are refused. The answered stream is then
//      *held*: until `bindPort`, its DATA is kept here without being credited, so no more than the stream's window can
//      arrive.
//   4. `bindPort` binds the held stream to an `H2StreamPort`, and this protocol is then the port's `H2Tunnel`.
//   5. When the stream closes, a bound port is told with `H2StreamPort::streamReset`, the session ends with
//      GOAWAY(NO_ERROR), and the connection is closed gracefully once that is written.
//
// Until the answer has been reported, the dial can fail. Each failure is reported with `DialJob::failed`, and the
// connection is aborted:
//
//   * ETIMEDOUT, "WebSocket handshake ETIMEDOUT <address>:<port>", when `DialJob::deadline` passes;
//   * ERR_WS_HANDSHAKE when the server breaks the rules of HTTP/2, answers without a valid `:status`, resets the
//     stream, or ends the session or the connection, and when nghttp2 refuses the request or its session fails;
//   * ENOMEM when no session can be made;
//   * the transport's error code for a read or write error, or the errno's name if it gave none;
//   * ECANCELED when the connection is aborted from elsewhere.
//
// After that, if the session or the connection ends while the stream is open, a bound port is told of a reset with
// CANCEL. A read or write error then aborts the connection, and the server's end of input closes it gracefully, with
// no GOAWAY.
//
// Everything here is used on the reactor thread only, except that `~Http2ClientProtocol` runs wherever the `Conn` that
// owns the protocol is destroyed. The class is not built on Windows, where `makeHttp2ClientProtocol` returns null.
//
//===----------------------------------------------------------------------===//

#ifndef ECO_SYSTEM_WEBSOCKET_HTTP2_CLIENT_HPP
#define ECO_SYSTEM_WEBSOCKET_HTTP2_CLIENT_HPP

#include "eco-system/Socket/Conn.hpp"
#include "eco-system/WebSocket/H2StreamPort.hpp"
#include "eco-system/WebSocket/WsHandshake.hpp"

#include <cstdint>
#include <memory>
#include <string>
#include <string_view>

struct nghttp2_session;   // nghttp2.h (only Http2Client.cpp includes it)

namespace Eco::System {

/// Creates the protocol for a connection of `job` whose TLS handshake chose ALPN "h2". Returns null on Windows, where
/// there is no HTTP/2 client.
std::unique_ptr<ConnProtocol> makeHttp2ClientProtocol(std::shared_ptr<DialJob> job);

#ifndef _WIN32

/// The protocol of one client connection that carries a WebSocket over HTTP/2, from the first SETTINGS until the
/// session ends, as the file comment describes.
///
/// It is installed on an open connection with `Conn::setProtocol`, whose `onOpen` call starts the session. It cannot
/// be copied. Destroying it frees the session, and first reports a reset with CANCEL to a bound port whose stream has
/// not closed, because the port would otherwise be left with a dangling tunnel. Nothing is sent to the server then.
class Http2ClientProtocol final : public ConnProtocol, public H2Tunnel {
public:
    /// The initial flow-control window of a stream, in bytes, that our SETTINGS give the server. It bounds how much
    /// received DATA waits here or in the port for the codec to take it.
    static constexpr int32_t kInitialWindow = 64 * 1024;
    /// The time, in milliseconds, that `Conn::closeGraceful` is given when this protocol closes the connection.
    static constexpr int64_t kCloseDrainMs = 2000;

    /// Creates a protocol that takes the request from `job` and reports the outcome of the handshake to it.
    explicit Http2ClientProtocol(std::shared_ptr<DialJob> job) : job_(std::move(job)) {}
    ~Http2ClientProtocol() override;

    void onOpen(Conn& c) override;
    void onData(Conn& c, std::string_view bytes) override;
    void onEof(Conn& c) override;
    void onError(Conn& c, int err, const std::string& code) override;
    void onWritable(Conn& c) override;
    void onTimer(Conn& c, int timerId) override;
    void onCloseAll(Conn& c) override;
    /// Returns whether the session wants input. Returns false when there is no session, once the protocol is closing,
    /// and while output is backed up: from when the connection's queue is found at `Conn::kLowWatermark` or more until
    /// `onWritable`. A server that does not read is therefore not read from either.
    bool wantsRead() const override;

    /// Binds the held stream to `port`, which must not be null, with `H2StreamPort::bind`, and returns true.
    ///
    /// The port is given the DATA kept so far, and this protocol as its tunnel. An END_STREAM that came with the answer
    /// or while held is then passed on with `H2StreamPort::streamEnd`, unless the stream has closed. If the stream has
    /// closed or the protocol is closing, the port is given no tunnel, which ends its WebSocket at once.
    ///
    /// Returns false, and does nothing, when no response has been reported or a port is bound already.
    bool bindPort(std::shared_ptr<H2StreamPort> port);

    // The `H2Tunnel` of the bound stream. Once the stream has closed or the protocol is closing, every call but
    // `tunnelQueued` does nothing, and `tunnelWrite` returns false.

    /// Also returns false before the extended CONNECT has been submitted and after `tunnelEnd`.
    bool tunnelWrite(std::string bytes) override;
    size_t tunnelQueued() const override;
    void tunnelConsume(size_t n) override;
    void tunnelEnd() override;
    void tunnelReset(uint32_t code) override;

    Http2ClientProtocol(const Http2ClientProtocol&) = delete;
    Http2ClientProtocol& operator=(const Http2ClientProtocol&) = delete;

    /// The nghttp2 session callbacks. The user data of each is the `Http2ClientProtocol` it acts on.
    struct Cb;

private:
    /// How far the opening handshake has gone. The dial can fail only in `Settings` and `Requested`. The end of the
    /// stream or the connection does not change the phase; `streamClosed_` and `done_` record that.
    ///
    /// `Settings` waits for the server's SETTINGS, and `Requested` for the answer to the extended CONNECT. `Held` is
    /// an answered stream waiting for `bindPort`, and `Bound` one bound to a port. `Done` does not mean success: it is
    /// set only when the server does not allow extended CONNECT, so that the dial is made again over HTTP/1.1.
    enum class Phase : uint8_t { Settings, Requested, Held, Bound, Done };
    friend struct Cb;

    /// Runs one IO step: frames pending output, feeds the received input to the session, frames again, then acts on the
    /// outcome. That is to redial over HTTP/1.1, to tell the port that it can write once its queue has fallen below
    /// `Conn::kLowWatermark`, or to close the connection once the session is over.
    ///
    /// It may be called at any time, also from inside a session callback. While the session is reading input it does
    /// nothing, because the step that is running frames the output afterwards. During `flush` it makes the flush loop
    /// once more.
    void afterIo();
    /// Feeds the input received so far to the session. Does nothing while already doing so. If the session fails, fails
    /// the dial during the handshake, and otherwise treats the stream as closed with CANCEL and ends the session.
    void process();
    /// Writes the session's output to the connection until there is none or the connection's queue reaches
    /// `Conn::kLowWatermark`, which also pauses reading. What is left stays in the session until `onWritable`. If the
    /// session fails, calls `streamGone` with CANCEL.
    void flush();
    /// Reports to the job that the dial failed with `code` and `message`, and aborts the connection. Does nothing if
    /// the protocol is closing already.
    void failDial(const std::string& code, const std::string& message);
    /// Handles the end of the stream, for HTTP/2 error code `code`: fails the dial with ERR_WS_HANDSHAKE during the
    /// handshake, and otherwise tells the bound port, if there is one, and ends the session. Also used when the session
    /// or the connection fails with the stream still open. Only the first call does anything.
    void streamGone(uint32_t code);
    /// Handles the server's END_STREAM after the answer: passes it to the bound port, or records it while the stream is
    /// held.
    void endOfStream();
    /// Queues the GOAWAY(NO_ERROR) that ends the session, unless the session is ending already. `afterIo` closes the
    /// connection once nothing is left to frame.
    void endSession();
    /// Queues the extended CONNECT for the job's `DialSpec`, or fails the dial with ERR_WS_HANDSHAKE if nghttp2 refuses
    /// it.
    void submitRequest();

    std::shared_ptr<DialJob> job_;
    /// The connection this protocol is installed on, which owns it. Null until `onOpen`.
    Conn* conn_ = nullptr;
    /// The session, owned and freed by the destructor. Null until `onOpen` makes it, or if it could not.
    nghttp2_session* session_ = nullptr;
    Phase phase_ = Phase::Settings;
    int32_t sid_ = -1;   ///< The extended CONNECT's stream id; -1 until it is submitted.

    // The response.
    int status_ = 0;             ///< The `:status`; 0 while no valid one has been read.
    HeaderList headers_;         ///< The regular fields, without pseudo-headers; moved out when reported.
    std::string held_;           ///< DATA received while held, not credited to the stream's window.
    bool heldEnd_ = false;       ///< The server's END_STREAM arrived with the answer or while held.
    bool streamClosed_ = false;
    std::shared_ptr<H2StreamPort> port_;   ///< Null until `bindPort`; kept after the stream has closed.

    // The request body, which is what the port writes.
    std::string out_;            ///< Tunnel bytes not yet framed, after the first `outOff_`.
    size_t outOff_ = 0;          ///< How much of `out_` has been framed.
    bool outEnd_ = false;        ///< `tunnelEnd` was called: END_STREAM follows `out_`.
    bool deferred_ = false;      ///< The session was told there is no DATA; the next write or end must resume it.
    bool notifyWritable_ = false;   ///< `out_` reached `Conn::kLowWatermark`; the port is owed `streamWritable`.

    // The IO step.
    std::string in_;             ///< Received bytes not yet given to the session.
    bool processing_ = false;    ///< Inside `nghttp2_session_mem_recv2`.
    bool flushing_ = false;      ///< Inside `flush`.
    bool flushAgain_ = false;    ///< `afterIo` was called during `flush`.
    bool outHigh_ = false;       ///< The connection's queue was at `Conn::kLowWatermark` or more; reading is paused.
    bool fallback_ = false;      ///< Redial over HTTP/1.1 at the end of this IO step.
    bool ending_ = false;        ///< The session is ending: close the connection once nothing is left to frame.
    bool done_ = false;          ///< Closing or closed: the session is not run any more.
};

#endif // !_WIN32

} // namespace Eco::System

#endif // ECO_SYSTEM_WEBSOCKET_HTTP2_CLIENT_HPP
