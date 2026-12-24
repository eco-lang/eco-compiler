//===- Http2.hpp - HTTP/2 server connections on the IoReactor -------------===//
//
// An https connection whose TLS handshake chose the ALPN protocol "h2" speaks HTTP/2, which carries many requests at
// once over one connection. This component is the server side of such a connection.
//
// `Http2Protocol` is the `ConnProtocol` that `makeHttp2Protocol` creates for a `Conn`. It drives one nghttp2 server
// session, the library's state for one connection, without giving it the socket: bytes the `Conn` reads are fed to the
// session from memory, and the frames it produces are taken from memory and handed to `Conn::write`. A *stream* is one
// request and its response, named by an HTTP/2 stream id; it is unrelated to the `Stream` of an Elm program. A complete
// request is posted to the eco thread as a `HttpEvent` with a fresh key from `nextResponseKey`, as for HTTP/1.1, and
// the answer comes back in a reactor command that calls `respond`. Everything in this component runs on the reactor
// thread, except destruction, which happens where the `Conn` is destroyed, and none of it touches the Elm heap.
//
// Two ideas shape the rest: what a request costs the server, and what may run while nghttp2 is running.
//
// An *outstanding key* is one that was delivered and not yet answered. A stream the client resets keeps its key
// outstanding until the program answers it (the answer is then refused) or cancels it with `tunnelCancel`, or the
// connection closes. The limit on outstanding keys below therefore holds back a client that opens streams and resets
// them at once, which would otherwise make work for the program without limit. `H2Shared` keeps the outstanding keys,
// and the `Conn`'s close hook posts a `ConnGone` event for each of them.
//
// While `process` or `flush` runs nghttp2, it is not asked to receive or send from inside one of its own callbacks. A
// callback often leads to a call that wants to send, such as a tunnel answering a message, so a call made then only
// queues its work, and leaves the sending to the step already running.
//
// A *tunnel* is a WebSocket over HTTP/2. The client opens one with an *extended CONNECT*, a CONNECT request with a
// `:protocol` field; `bindTunnel` answers it and binds its stream to an `H2StreamHandler`, which then exchanges the
// stream's DATA as a stream of bytes. A tunnel counts as an open stream: it keeps the connection of a closing server
// until it ends or the server's deadline passes, and a connection the peer has half-closed until it ends.
//
// How the connection behaves:
//
//   * Session options: no automatic WINDOW_UPDATE (flow control is manual, below), at most 8 CONTINUATION frames after
//     a HEADERS frame, a limit on the streams the client resets (a burst of 1000, refilled at 33 a second), at most
//     1000 queued SETTINGS and PING acknowledgements, and at most 32 entries per SETTINGS frame. A client that passes
//     the limit on resets is sent a GOAWAY and can open no more streams, and the connection closes once the open ones
//     have ended. One that passes another of these limits has the connection closed, whatever is open. nghttp2's own
//     checks of HTTP messages stay on, and nghttp2 itself resets the stream of a request it finds malformed.
//   * The server's SETTINGS: MAX_CONCURRENT_STREAMS when `ServerConfig::maxConcurrentStreams` is 0 or more,
//     MAX_HEADER_LIST_SIZE `maxHeaderSize`, ENABLE_PUSH 0, ENABLE_CONNECT_PROTOCOL 1, INITIAL_WINDOW_SIZE
//     `kInitialWindow`, NO_RFC7540_PRIORITIES 1. The first is at most 2^31 - 1, and the second is clamped to what
//     fits in 32 unsigned bits.
//   * A request's header list is counted as name + value + 32 bytes per field, pseudo fields included, against
//     `maxHeaderSize`. Past it nothing more is stored and the end of the block is answered 431. Trailers are ignored.
//   * A request is delivered when its END_STREAM arrives. A CONNECT, with or without `:protocol`, is delivered as soon
//     as its headers end, because it need not end its side of the stream before it is answered.
//   * The request's URL is built from `:scheme` (`https` or `http` by `ServerConfig::tls` when it is neither),
//     `:authority` and `:path`, with `/` for a path that is empty or `*`. A Host header that differs from
//     `:authority`, ignoring case, is answered 400; a Host header alone supplies the authority, and with neither
//     `ServerConfig::fallbackAuthority` is used. An authority from the request that `validHostValue` rejects is
//     answered 400. The delivered target is `:path`, or the authority when there is no path.
//   * Pseudo fields are not among the delivered headers. Header names are delivered in lower case, as HTTP/2 requires.
//     Cookie fields are joined with "; " into one field, at the place of the first. `RequestData::flags` is 2 (HTTP/2),
//     plus 4 under TLS.
//   * A CONNECT whose `:protocol` is `websocket`, ignoring case, is delivered with the upgrade token "websocket"; any
//     other `:protocol` is answered 501. A CONNECT without `:protocol` is delivered without a token.
//   * The server's own answers (400, 408, 413, 431, 501), and the answer to a CONNECT the program did not turn into a
//     tunnel, are followed by RST_STREAM(NO_ERROR) once their END_STREAM is sent, if the client's side of the stream
//     is still open.
//   * Body size: a body that would pass `maxBodySize` is answered 413. A Content-Length above it is answered 413 before
//     any body arrives, except one of more than 18 digits, which is not looked at.
//   * Flow control of a stream: its window is given back as its body arrives. The bytes a CONNECT receives before it
//     becomes a tunnel are kept without giving its window back, so at most `kInitialWindow` of them wait. A tunnel's
//     window is given back as its handler takes the bytes.
//   * Flow control of the connection: the bytes *buffered* on it are the bodies not yet delivered and the bytes kept
//     for tunnels. While they are within `max(maxBodySize * 2, kInitialWindow)`, the window is given back on receipt;
//     otherwise it is held until a body is delivered or dropped, a stream closes, or more DATA is buffered, with the
//     total within it. Bytes that are discarded as they arrive, or passed to a tunnel's handler, are given back at
//     once.
//   * Input is fed to nghttp2 one frame at a time. With `maxConcurrentStreams` above 0, feeding stops at a frame
//     boundary while that many keys are outstanding, whatever the next frame is. Reading goes on until `kInBuffer`
//     bytes wait, so that a FIN or a reset from the peer is still noticed. Reading also pauses while the `Conn`'s
//     outbound queue is high, from `Conn::kLowWatermark` until `onWritable`.
//   * Responses: a status below 200 or above 999 is sent as 500. Header names are lower-cased. Pseudo fields, empty or
//     invalid names, invalid values, `connection`, `keep-alive`, `proxy-connection`, `transfer-encoding`, `upgrade`,
//     `content-length`, and `te` other than "trailers" are dropped. A `date` is added unless one is kept.
//     `content-length` is the size of the response's body, and is left out for 204, 304 and a tunnel's head. Except
//     for a tunnel's head, the answer to a HEAD request, a 204, a 304 and an empty body get HEADERS with END_STREAM and
//     no DATA.
//   * Timers: `Conn::kTimerIdle` gives a fresh connection `headersMs` for its first bytes. After those it runs while
//     there is no stream and no outstanding key, for `keepAliveMs` from the connection's last activity. When either
//     expires a GOAWAY(NO_ERROR) is queued, and the connection closes once that has been handed to the `Conn`. After
//     `serverClosing` the same timer holds the server's `closeDeadline`, at which the connection is aborted.
//     `Conn::kTimerRequest` runs to the earliest `requestMs` deadline of a stream still receiving its request, which is
//     then answered 408. A timeout of 0 or less sets no deadline.
//   * The connection closes gracefully when nghttp2 wants neither to read nor to write (the session was ended by a
//     GOAWAY or an error). It also does so when the peer has half-closed or the server is closing, provided that no
//     stream still owes an answer, is being answered or is a tunnel, and that nghttp2 has nothing to write. A request
//     still arriving keeps a closing server's connection, but not one the peer has half-closed, since the rest of it
//     cannot come. A socket error aborts the connection.
//
// Not built on Windows, where nothing defines `makeHttp2Protocol`.
//
//===----------------------------------------------------------------------===//

#ifndef ECO_SYSTEM_HTTP_SERVER_HTTP2_HPP
#define ECO_SYSTEM_HTTP_SERVER_HTTP2_HPP

#include "eco-system/HttpServer/Http1.hpp"
#include "eco-system/HttpServer/HttpServerService.hpp"
#include "eco-system/Socket/Conn.hpp"

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

struct nghttp2_session;   // nghttp2.h (only Http2.cpp includes it)

namespace Eco::System::HttpSrv {

/// What one HTTP/2 connection's protocol and its close hook both need, shared between them so that the hook can still
/// read it after the protocol is gone. Used on the reactor thread only.
struct H2Shared {
    std::unordered_set<int64_t> keys;   ///< The outstanding keys, including those of streams the client reset.
    SockEndpoint remote;                ///< The peer's address, copied into every request.
};

/// Creates the protocol that serves `c` over HTTP/2 as a connection of the server `srv`. The caller installs it with
/// `Conn::setProtocol`.
///
/// It also turns off Nagle's algorithm on `c`, adds `c` to `srv->conns`, and installs a close hook on `c` that removes
/// it from `srv->conns` again (if `srv` still exists) and posts a `ConnGone` event, in key order, for every key still
/// outstanding when the connection closes. The protocol keeps `srv`; the hook does not. Must be called on the reactor
/// thread, and `srv->cfg` must not be null.
std::unique_ptr<ConnProtocol> makeHttp2Protocol(Conn& c,
                                                const std::shared_ptr<ServerReactorState>& srv);

#ifndef _WIN32

/// The receiving end of a tunnel: what a stream bound by `Http2Protocol::bindTunnel` reports to.
///
/// The `Http2Protocol` that owns the stream owns the handler and calls it on the reactor thread, often from inside an
/// nghttp2 callback. An implementation may call the protocol's `tunnel...` functions from `onData`, `onEnd` and
/// `onWritable`. Made inside nghttp2, such calls only queue their work, which is sent after nghttp2 returns.
///
/// When the stream closes, or the connection is aborted, the handler is destroyed by a command submitted to the reactor
/// rather than at once, so a stream that ends inside one of the handler's own calls does not destroy it while that call
/// runs. A handler still bound when the `Http2Protocol` is destroyed is destroyed with it, without a further call, and
/// possibly on another thread.
class H2StreamHandler {
public:
    virtual ~H2StreamHandler() = default;
    /// Receives the next bytes of the stream's DATA, not necessarily a whole frame's. The stream's flow-control window
    /// is given back only as the handler reports bytes taken with `Http2Protocol::tunnelConsume`, so a handler that
    /// stops consuming stops the client from sending. `bytes` is valid only during the call.
    virtual void onData(std::string_view bytes) = 0;
    /// Reports the client's END_STREAM: no more data will arrive. An END_STREAM that arrived before the stream was
    /// bound is not reported.
    virtual void onEnd() = 0;
    /// Reports that the stream is over: closed with HTTP/2 error code `code` (NO_ERROR for an orderly close), or the
    /// connection is ending, with CANCEL. A connection that ends in two steps, a graceful close and then an abort,
    /// reports it twice, so an implementation must tolerate a repeat.
    virtual void onReset(uint32_t code) = 0;
    /// Reports that the bytes queued with `Http2Protocol::tunnelWrite` have fallen below `Conn::kLowWatermark` after
    /// having reached it, so more may be written. The default does nothing.
    virtual void onWritable() {}
};

/// The HTTP/2 server side of one connection, as the file comment describes.
///
/// nghttp2 holds a pointer to it, so it can be neither copied nor moved. Every member function except the destructor
/// must be called on the reactor thread, and a `Conn` parameter must be the connection the protocol is installed on.
/// The connection *has ended*, in the comments below, once it has begun its final close: gracefully, after an error, or
/// by an abort.
class Http2Protocol final : public ConnProtocol {
public:
    /// The number of received bytes, not yet given to nghttp2, at which reading pauses.
    static constexpr size_t kInBuffer = 64 * 1024;
    /// The drain time in milliseconds passed to `Conn::closeGraceful` when the connection closes.
    static constexpr int64_t kCloseDrainMs = 10000;
    /// The initial flow-control window, in bytes, that this server gives each stream. It is also the least value of the
    /// limit on buffered bytes past which the connection's own window is held back, however small `maxBodySize` is.
    static constexpr int32_t kInitialWindow = 64 * 1024;

    /// Creates a protocol for a connection of the server `srv`, sharing `sh` with the connection's close hook. The
    /// session is created by `onOpen`. `srv->cfg` must not be null.
    Http2Protocol(std::shared_ptr<ServerReactorState> srv, std::shared_ptr<H2Shared> sh);
    ~Http2Protocol() override;

    /// Creates the nghttp2 session, queues the server's SETTINGS and starts the timer for the first bytes, or ends the
    /// session at once if the server is closing. Aborts the connection if the session cannot be created.
    void onOpen(Conn& c) override;
    void onData(Conn& c, std::string_view bytes) override;
    void onEof(Conn& c) override;
    /// Aborts the connection, whatever the error.
    void onError(Conn& c, int err, const std::string& code) override;
    void onWritable(Conn& c) override;
    /// Acts on `Conn::kTimerIdle` and `Conn::kTimerRequest` as the file comment describes, and ignores other timers.
    void onTimer(Conn& c, int timerId) override;
    /// Fails every pending `done` with ECANCELED and reports CANCEL to every tunnel. The outstanding keys are left to
    /// the close hook.
    void onCloseAll(Conn& c) override;
    bool wantsRead() const override;

    /// Answers the request delivered under `key` with `r`, and returns whether the answer was accepted.
    ///
    /// It returns false, leaving `done` untouched, when `key` is not outstanding on this connection, when the
    /// connection has ended (closing for `serverClosing` does not count), when the stream has closed, as after a reset
    /// by the client, and when nghttp2 refuses the response as it is submitted (the stream is then reset with
    /// INTERNAL_ERROR). In every case but the first two, `key` stops being outstanding.
    ///
    /// On success `done`, which may be null, is taken. It is called, possibly before this returns, with the result of
    /// the `Conn::write` that carries the end of the response, or with ECANCELED if the stream or the connection ends
    /// first or nghttp2 finds that it cannot send the headers. Headers larger than about 64 KiB are refused in that
    /// way: the client gets no answer, and the stream stays open. `forceClose` is ignored. Answering a CONNECT here,
    /// rather than with `bindTunnel`, resets its stream with NO_ERROR once the answer is sent, if the client's side of
    /// it is still open.
    bool respond(Conn& c, int64_t key, ResponseData r, bool forceClose,
                 std::function<void(int)>& done);
    /// Starts closing the connection because its server is closing: sends GOAWAY(NO_ERROR) naming the last stream
    /// processed, lets the open streams finish, and arms the server's close deadline, at which the connection is
    /// aborted. Does nothing if this was done already, if the connection has ended, or before `onOpen`, which checks
    /// for a closing server itself.
    void serverClosing(Conn& c);

    /// Returns whether `key` is an outstanding extended CONNECT, with `:protocol` "websocket", whose stream has not
    /// closed. `bindTunnel` accepts only such a key, and none once the connection has ended.
    bool tunnelPending(int64_t key) const;
    /// Answers the pending extended CONNECT `key` with `head`, binds its stream to `h`, and returns the stream id, or 0
    /// when `key` is not pending (see `tunnelPending`) or the connection has ended. On 0, `h` is destroyed and
    /// `buffered` is left as it was.
    ///
    /// `head` is sent as the response headers without END_STREAM or `content-length`, and its body is ignored; a status
    /// below 200 or above 999 is sent as 500, as for any response. The bytes the stream received before this call are
    /// moved into `buffered`, and are not yet given back to the stream's window: the caller reports them with
    /// `tunnelConsume` as they are taken. `h` may be called before this returns, with data that follows `buffered` or
    /// with the end of the stream. If nghttp2 refuses the headers as they are submitted, the stream is reset with
    /// INTERNAL_ERROR and its id is still returned. Headers it refuses only when it frames them, as when they are
    /// larger than about 64 KiB, are dropped, and `h` is not told.
    int32_t bindTunnel(Conn& c, int64_t key, ResponseData head, std::unique_ptr<H2StreamHandler> h,
                       std::string& buffered);
    /// Gives `n` bytes back to the flow-control window of the tunnel stream `streamId`, letting the client send more.
    /// Does nothing once the connection has ended.
    void tunnelConsume(Conn& c, int32_t streamId, size_t n);
    /// Queues `bytes` to be sent as DATA on the tunnel stream `streamId`, and returns whether it did: false when the
    /// connection has ended, the stream is not an open tunnel, or `tunnelEnd` has ended it. The queue has no limit;
    /// once it reaches `Conn::kLowWatermark` the handler's `onWritable` reports when it falls below it again.
    bool tunnelWrite(Conn& c, int32_t streamId, std::string bytes);
    /// Ends the server's side of the tunnel stream `streamId`: END_STREAM is sent after the bytes already queued. Does
    /// nothing for a stream that is not an open tunnel or is already ended, or once the connection has ended.
    void tunnelEnd(Conn& c, int32_t streamId);
    /// Resets the stream `streamId` with HTTP/2 error code `code`. Does nothing for a stream that is not open, or once
    /// the connection has ended.
    void tunnelReset(Conn& c, int32_t streamId, uint32_t code);
    /// Returns how many bytes queued with `tunnelWrite` on the tunnel stream `streamId` have not yet been put into a
    /// DATA frame, or 0 for a stream that is not open. Framed bytes may still wait in the `Conn`.
    size_t tunnelQueued(int32_t streamId) const;
    /// Stops `key` being outstanding without answering it, and resets its stream with CANCEL if it is still open. Does
    /// nothing if `key` is not outstanding, or once the connection has ended, when the key stays outstanding for the
    /// close hook to report.
    void tunnelCancel(Conn& c, int64_t key);

    Http2Protocol(const Http2Protocol&) = delete;
    Http2Protocol& operator=(const Http2Protocol&) = delete;

    /// The state of one stream, defined in the source file.
    struct Stream;
    /// The nghttp2 callbacks, defined in the source file.
    struct Cb;

private:
    friend struct Cb;

    /// Returns the stream with id `id`, or null if it is not open. The pointer is valid until the stream closes.
    Stream* find(int32_t id);
    /// Feeds the received input to nghttp2, one frame at a time, until it runs out, only part of a frame header is
    /// left, `capped` is true at a frame boundary, or the connection ends. A session error ends the connection through
    /// `fatal`. Does nothing when called while it is running.
    void process(Conn& c);
    /// Hands the frames nghttp2 has ready to the `Conn`, while its outbound queue is below `Conn::kLowWatermark`. When
    /// called while it is running, it asks the running call for another pass. A session error ends the connection
    /// through `fatal`.
    void flush(Conn& c);
    /// Runs one IO step after any event: sends what is queued, feeds the input, sends again, then reports drained
    /// tunnels, rearms the timers, closes the connection if it is finished, and updates read interest. When called
    /// while `process` or `flush` is running, it leaves the work to that step.
    void afterIo(Conn& c);
    /// Closes the connection gracefully when nothing is left for it to do, as the file comment describes, failing any
    /// pending `done` with ECANCELED and reporting CANCEL to any tunnel.
    void maybeClose(Conn& c);
    /// Sets the idle and request deadlines from the connection's current state, counting `keepAliveMs` from now.
    void updateTimers(Conn& c);
    /// Ends the connection after a session error: writes a little of what nghttp2 still has to send, in case it is a
    /// GOAWAY, fails every pending `done` with ECANCELED, reports CANCEL to every tunnel, and closes gracefully.
    void fatal(Conn& c);
    /// Returns whether `maxConcurrentStreams` is positive and the outstanding keys have reached it.
    bool capped() const;

    /// Checks a request whose header block has ended, answering it with 431, 413, 400 or 501 when it fails, and
    /// delivers a CONNECT at once. Does nothing for a request already answered, such as one that timed out.
    void endHeaders(Stream& s);
    /// Delivers a request whose END_STREAM has arrived, unless it was already delivered or answered.
    void requestComplete(Stream& s);
    /// Posts the request on `s` to the eco thread under a new key, which becomes outstanding.
    void deliver(Stream& s);
    /// Answers `s` with an empty response of `status` from the server itself, discarding its body. Once the answer
    /// is sent, the stream is reset with NO_ERROR if the client's side of it is still open. If nghttp2 refuses the
    /// response, the stream is reset with INTERNAL_ERROR.
    void ownResponse(Stream& s, int64_t status);
    /// Submits `r` as the response on `s` and returns whether nghttp2 accepted it; it can still refuse the headers
    /// later, when it frames them. `endAfterHeaders` true, despite the name, means a tunnel's head: no END_STREAM and
    /// no `content-length`, the body of `r` is ignored, and DATA follows from `tunnelWrite`.
    bool submitResponse(Stream& s, const ResponseData& r, bool endAfterHeaders);
    /// Drops the body, and any bytes kept for a tunnel, buffered on `s`, and calls `consumeConnection`.
    void releaseBody(Stream& s);
    /// Gives the bytes still owed to the connection window back to it, unless the buffered bytes exceed the budget the
    /// file comment gives.
    void consumeConnection();
    /// Stops `key` being outstanding.
    void retireKey(int64_t key);
    /// Forgets the stream `id`, closed with error code `code`, cancelling its `done` and retiring its tunnel handler.
    /// Its key, if outstanding, stays outstanding.
    void closeStream(int32_t id, uint32_t code);
    /// Calls `onWritable` on every tunnel whose queue has fallen below `Conn::kLowWatermark` after reaching it.
    void notifyWritable();
    /// Reports `code` to `t` with `onReset`, and destroys it in a command submitted to the reactor. Does nothing for a
    /// null `t`.
    static void retireTunnel(std::unique_ptr<H2StreamHandler> t, uint32_t code);

    std::shared_ptr<ServerReactorState> srv_;
    std::shared_ptr<H2Shared> sh_;
    const ServerConfig& cfg_;          ///< `*srv_->cfg`, which `srv_` keeps alive.
    /// Owned, and freed by the destructor; null before `onOpen` or when the session could not be made.
    nghttp2_session* session_ = nullptr;
    Conn* conn_ = nullptr;             ///< The connection, which owns this protocol; null before `onOpen`.

    std::unordered_map<int32_t, std::unique_ptr<Stream>> streams_;
    /// The stream id of each outstanding key. The stream itself may be gone. Holds the same keys as `sh_->keys`, until
    /// the close hook empties that.
    std::unordered_map<int64_t, int32_t> keyStream_;

    std::string in_;           ///< Received bytes; those from `inOff_` have not been given to nghttp2.
    size_t inOff_ = 0;
    size_t prefaceLeft_ = 24;  ///< The bytes of the client connection preface still to feed.
    size_t frameLeft_ = 0;     ///< The bytes of the frame being fed still to feed.

    size_t buffered_ = 0;      ///< The total size of every stream's `body` and `tunnelIn`.
    size_t connPending_ = 0;   ///< Bytes received and not yet given back to the connection window.

    /// The `done` callbacks of responses whose END_STREAM nghttp2 has handed out, for the `Conn::write` that carries
    /// it.
    std::vector<std::function<void(int)>> sentDones_;
    bool flushing_ = false;    ///< `flush` is running.
    bool flushAgain_ = false;  ///< Something asked for a flush while one was running.
    bool processing_ = false;  ///< `process` is running.
    bool sawData_ = false;     ///< Some byte has been received, so the first-bytes timeout is over.
    bool outHigh_ = false;     ///< The `Conn`'s outbound queue reached `Conn::kLowWatermark`; reading pauses.
    bool writableWaiters_ = false;   ///< Some tunnel waits for its queue to drain.
    bool peerEof_ = false;
    bool closing_ = false;     ///< The server is closing and GOAWAY has been submitted.
    bool done_ = false;        ///< The connection is closing or closed; nothing more is fed or sent.
};

#endif // !_WIN32

} // namespace Eco::System::HttpSrv

#endif // ECO_SYSTEM_HTTP_SERVER_HTTP2_HPP
