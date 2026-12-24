//===- H2StreamPort.hpp - A WebSocket over an HTTP/2 stream ---------------===//
//
// A WebSocket can run over one stream of an HTTP/2 connection instead of over a connection of its own, and this
// component lets the transport-independent state machine of a WebSocket, `WsCore`, do so unchanged.
//
// Such a WebSocket is opened with an *extended CONNECT*, a CONNECT request with a `:protocol` field. Once that is
// answered with a 2xx status, the DATA of the stream, in each direction, is used as the bytes of a TCP connection
// would be. The frames, the masking and the closing handshake are therefore the usual ones, and `WsCore` needs only a
// `WsPort` that writes to and reads from the stream. `H2StreamPort` is that port. One HTTP/2 connection can
// carry many streams, so what a `Conn` would keep for a WebSocket on a socket (input not yet read, deadlines) is kept
// here for each stream.
//
// A port sits between its core and the code that runs the HTTP/2 session, and deals with the latter in two directions:
//
//   * The *tunnel*, an `H2Tunnel`, is what the port calls: it queues outgoing DATA, ends or resets the stream, and
//     returns flow-control credit for received bytes. Credit is returned only for bytes the core has taken, so a core
//     that has stopped reading holds the peer back through the flow control of its own stream.
//   * The stream's *owner* is what calls the port, to report what happens on the stream: `streamData`, `streamEnd`,
//     `streamReset` and `streamWritable`. The owner and the tunnel may be one object.
//
// Terms used below. *Our side* of the stream is the sending direction, which we end with END_STREAM; the peer's
// END_STREAM ends the other. A port is *bound* once `bind` has attached its core. The stream is *gone*, for the port,
// once `streamReset` has reported its close, `portAbort` has reset it, or `bind` was given no tunnel; from then on the
// port makes no call on a tunnel.
//
// `H2PendingUpgrade` belongs to the server side only. It is the interface through which an extended CONNECT that has
// been received but not yet answered is accepted, which binds a port to its stream, or refused.
//
// Every function here must be called on the reactor thread, the thread of `IoReactor`, and a port must be destroyed
// there. An `H2PendingUpgrade` may be created and destroyed on another thread.
//
//===----------------------------------------------------------------------===//

#ifndef ECO_SYSTEM_WEBSOCKET_H2_STREAM_PORT_HPP
#define ECO_SYSTEM_WEBSOCKET_H2_STREAM_PORT_HPP

#include "eco-system/Socket/Conn.hpp"
#include "eco-system/Socket/SocketEvents.hpp"
#include "eco-system/WebSocket/WsHandshake.hpp"
#include "eco-system/WebSocket/WsProtocol.hpp"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace Eco::System {

/// The HTTP/2 stream an `H2StreamPort` runs on, as seen by the port.
///
/// The port calls these functions on the reactor thread. An implementation may report back into the port
/// (`streamData`, `streamEnd`, `streamReset`, `streamWritable`) before any of them but `tunnelQueued` returns.
///
/// The port does not own its tunnel. An implementation must call `H2StreamPort::streamReset` on the port bound to it
/// before it is destroyed. The port may still call the tunnel from inside that `streamReset`, but not after it.
class H2Tunnel {
public:
    virtual ~H2Tunnel() = default;
    /// Queues `bytes` to be sent as DATA after the bytes of earlier calls, and returns whether it did. An
    /// implementation must return false, queueing nothing, when the stream is closed or our side of it has ended.
    virtual bool tunnelWrite(std::string bytes) = 0;
    /// Returns the number of bytes queued by `tunnelWrite` and not yet put into a DATA frame. When it falls below
    /// `WsCore::kWriteHighBytes` after having reached it, the stream's owner must call `H2StreamPort::streamWritable`,
    /// because the core stops writing data at that level.
    virtual size_t tunnelQueued() const = 0;
    /// Returns `n` bytes of credit to the stream's flow-control window, because the core has taken that many more
    /// received bytes. Bytes the port drops because the stream is gone are not reported.
    virtual void tunnelConsume(size_t n) = 0;
    /// Ends our side of the stream, with END_STREAM after the queued bytes.
    virtual void tunnelEnd() = 0;
    /// Resets the stream with RST_STREAM and the HTTP/2 error code `code`.
    virtual void tunnelReset(uint32_t code) = 0;
};

/// The `WsPort` of one HTTP/2 stream that carries a WebSocket.
///
/// A port is made with its core, and `bind` then joins the two to the stream. It must be owned by a `std::shared_ptr`
/// before any function is called on it. While one of its functions calls the tunnel to change the stream, or calls
/// the core, the port holds a reference to itself, so such a call may drop the last other one. It cannot be copied.
///
/// Received bytes are kept until the core wants to read, and the tunnel is given credit only for the bytes the core has
/// taken. The peer's END_STREAM reaches the core, as `WsCore::portEof`, only after every byte received before it has
/// been taken.
///
/// The owner must report the close of the stream with `streamReset`, an orderly close included. When the stream is
/// gone, for that or another reason, a bound port reports `WsCore::portClosed`.
///
/// Destroying a port cancels its deadlines and detaches it from its core, which then treats its transport as gone. If
/// the port is bound and its stream is not gone, that also reports `WsCore::portClosed`, but it makes no call on the
/// tunnel, so the stream itself is not reset.
class H2StreamPort final : public WsPort, public std::enable_shared_from_this<H2StreamPort> {
public:
    /// The HTTP/2 error code CANCEL, with which the port resets its stream.
    static constexpr uint32_t kCancel = 0x8;   // NGHTTP2_CANCEL

    /// Creates an unbound port for `core`, which must not be null.
    explicit H2StreamPort(std::shared_ptr<WsCore> core) : core_(std::move(core)) {}
    ~H2StreamPort() override;

    /// Attaches the core to the port, and starts giving it what is received. Must be called at most once.
    ///
    /// `buffered` holds the bytes received on the stream before any that `streamData` was given. They must not have
    /// been credited to the stream's window yet: the port reports them to `tunnel` as the core takes them.
    ///
    /// The port keeps `tunnel`, which must stay valid until `streamReset` returns or the port is destroyed. If `tunnel`
    /// is null, or `streamReset` has been called already, the stream is gone: `buffered` is dropped, and the core is
    /// told with `WsCore::portClosed` before this returns.
    void bind(H2Tunnel* tunnel, std::string buffered);

    /// Takes `bytes`, received on the stream, for the core. Those it does not want yet, or that arrive before `bind`,
    /// are copied and kept. Ignored once the stream is gone.
    void streamData(std::string_view bytes);
    /// Reports the peer's END_STREAM, which the core learns of as the class comment describes. Ignored once the stream
    /// is gone.
    void streamEnd();
    /// Reports that the stream has closed, with HTTP/2 error code `code`, which is 0 for an orderly close, or that its
    /// connection has ended. The stream is then gone, and a second call does nothing.
    ///
    /// When `code` is 0, a bound port first gives the core what it will take of the bytes still held, and then, if none
    /// are left, the peer's END_STREAM if one was received and not yet passed on. It skips this when called from inside
    /// such a delivery. Whatever is still held is then dropped, the deadlines are cancelled, and a bound port reports
    /// `WsCore::portClosed`.
    void streamReset(uint32_t code);
    /// Reports that the tunnel has room for more output, which lets the core write again. Ignored while the port is
    /// unbound and once the stream is gone.
    void streamWritable();

    /// Calls `done` before returning: with 0 when the tunnel has queued `bytes`, which does not mean that they have
    /// been framed or sent, and with ECANCELED when it has not, or when the port is unbound, the stream is gone or
    /// `portCloseGraceful` has ended our side.
    void portWrite(std::string bytes, std::function<void(int err)> done) override;
    /// Returns `H2Tunnel::tunnelQueued`, or 0 while the port is unbound and once the stream is gone.
    size_t portOutbound() const override;
    /// Ignores ids outside 0 to `Conn::kMaxTimers - 1`, and `Conn::kTimerDrain`, which the port uses itself. A negative
    /// `monoMs` cancels like 0. Once the stream is gone no deadline can be set.
    void portSetDeadline(int timerId, int64_t monoMs) override;
    /// Gives the core the held input it now wants before returning, unless this is called from inside such a delivery,
    /// which then goes on with it.
    void portUpdateInterest() override;
    /// Ends our side of the stream after the queued bytes, and later `portWrite` calls fail. If the stream is not gone
    /// when `drainMs` has passed, it is reset as by `portAbort`. Received bytes still reach the core meanwhile.
    ///
    /// `drainMs` must be greater than 0, which an assertion checks; without assertions, 0 or less means
    /// `WsCore::kDrainMs`. Does nothing once the stream is gone or after an earlier call.
    void portCloseGraceful(int64_t drainMs) override;
    /// Resets the stream with `kCancel` and drops the input still held. The stream is gone, and a bound port has
    /// reported `WsCore::portClosed`, when this returns. Does nothing once the stream is gone.
    void portAbort() override;

    H2StreamPort(const H2StreamPort&) = delete;
    H2StreamPort& operator=(const H2StreamPort&) = delete;

    /// The reactor handler, with no fd, that runs the port's deadlines. Defined in the source file.
    struct Timer;

private:
    /// Gives the core held input while it wants to read, crediting the tunnel with what it took. Then, if
    /// nothing is held and the stream is not gone, gives it the peer's END_STREAM if one was received, once. Does
    /// nothing while unbound, once the stream is gone, or when called from inside itself; the running call then
    /// delivers what was added.
    void deliver();
    /// Sets the timer to the earliest deadline, or cancels it when there is none. The first deadline registers the
    /// timer with the reactor.
    void armTimer();
    /// Handles the deadlines that have passed, then sets the timer for the next. The drain deadline aborts the stream,
    /// and any other is passed to `WsCore::portTimer`.
    void fire();

    std::shared_ptr<WsCore> core_;
    /// Not owned. Null before `bind`, and once the stream is gone. `bind` states how long it must stay valid.
    H2Tunnel* tunnel_ = nullptr;
    bool bound_ = false;
    bool gone_ = false;
    bool ending_ = false;      ///< `portCloseGraceful` has ended our side.
    bool endPending_ = false;  ///< The peer's END_STREAM has been received; it stays set once the core is told.
    bool eofGiven_ = false;    ///< The core has been told of the peer's END_STREAM.
    bool delivering_ = false;  ///< `deliver` is running.
    std::string in_;           ///< Received, not yet given to the core, and not credited to the tunnel.
    int64_t deadlines_[Conn::kMaxTimers] = {};   ///< By `Conn` timer id, on the `IoReactor::nowMs` clock; 0: none.
    std::shared_ptr<Timer> timer_;   ///< Null until a deadline is first set.
};

/// An extended CONNECT that a server has received and not yet answered.
///
/// It is answered at most once, by `accept`, `reject` or `abandon`. The stream belongs to its HTTP/2 connection
/// throughout and may close before then, so an implementation must check on each call whether it still waits for its
/// answer.
///
/// The functions must be called on the reactor thread, but an object may be created and destroyed on another, so an
/// implementation's destructor must not touch the stream. Destroying the object does not answer the stream.
class H2PendingUpgrade {
public:
    virtual ~H2PendingUpgrade() = default;
    /// Writes the endpoints of the stream's connection to `local` and `remote`, and returns true. Returns false when
    /// the stream no longer waits for its answer; `local` and `remote` then hold nothing meaningful.
    virtual bool describe(SockEndpoint& local, SockEndpoint& remote) = 0;
    /// Answers with `status` and `headers`, leaving our side of the stream open, binds `port` to the stream with
    /// `H2StreamPort::bind`, and returns true. The stream may already be gone again by then. `port` must not be null or
    /// bound.
    ///
    /// Returns false when the stream no longer waits for its answer. An implementation must then leave `port` unbound,
    /// so the caller still has to end the core.
    virtual bool accept(int status, const HeaderList& headers, const std::shared_ptr<H2StreamPort>& port) = 0;
    /// Answers with a complete response of `status`, `headers` and `body`. `done`, which may be null, must be called
    /// once, possibly before this returns: with 0 once the response has been written, or if the stream could not be
    /// answered, and with an errno if the write failed or was cancelled.
    virtual void reject(int status, const HeaderList& headers, std::string body,
                        std::function<void(int)> done) = 0;
    /// Refuses the request without a response, by resetting the stream with CANCEL. Sends nothing if the stream no
    /// longer waits for its answer.
    virtual void abandon() = 0;
};

} // namespace Eco::System

#endif // ECO_SYSTEM_WEBSOCKET_H2_STREAM_PORT_HPP
