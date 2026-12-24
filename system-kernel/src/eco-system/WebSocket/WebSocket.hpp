//===- WebSocket.hpp - eco/system kernel module WebSocket (internal) ------===//
//
// In a program that runs as native code, Elm's WebSocket module reaches the network through the kernel functions of
// `Eco.Kernel.WebSocket`. This component is what the Tasks they return do when they run. (The JavaScript and JVM
// outputs have implementations of their own.)
//
// Each function here whose name ends in `Body` is the body of one kernel's Task, as TaskBinding.hpp defines a body. It
// reads the kernel's arguments from the payload `captured`, acts on the objects of the other WebSocket components, and
// completes the Task. WebSocketExports.cpp holds the exported C functions, which build the payloads and bind the
// bodies. The kernel `acceptFor` returns a value and not a Task, so it has no body here.
//
// Every body runs on the eco thread, the thread that runs Elm code. There are two kinds:
//
//   * A synchronous body has the one parameter `captured`, and returns the Task to continue with.
//   * An asynchronous body is also given `resume`, the closure that continues the waiting Task. If the answer is known
//     at once, as for an unknown id, it calls `resume` before it returns. Otherwise it parks `resume` with the
//     Scheduler under a resume token, together with a hold, which keeps the program running until it is released. It
//     then gives work to the reactor thread (`IoReactor`), or to the worker pool (`SysWorkPool`), or, for `closed`,
//     only records that it waits. Work on the reactor ends in a `WsEvent` that carries the token. The dispatch
//     functions that `ensureWsTables` registers resume the Task and release the hold.
//
// Two kinds of id follow a WebSocket through its life. Both are keys of `WsTables`, in separate number series:
//
//   * A handshake id names an opening HTTP exchange that has been read but not yet opened, refused or dropped. `dial`
//     makes one on the client side, and `readUpgrade` makes one on the server side from a `Socket.Connection`. Others
//     are registered with `wsTablesAddServerHandshake` and `wsTablesAddServerH2Handshake`. `open`, `reject` and
//     `abandon` consume one.
//   * A WebSocket id names a WebSocket made by `open`. Its state machine is a `WsCore`, and Elm reads and writes it
//     through a readable and a writable stream pair. `close`, `closed`, `ping` and `openOutgoing` act on it.
//
// The Elm side decides what a handshake means: which headers to send, and whether an answer is acceptable. The bodies
// do not judge that, but not every header they are given is sent: for example, one that fails `httpHeaderValid` is left
// out of an HTTP/1.1 request or response. The bodies do check the role: `open` refuses a role that is not the
// handshake's own, and `reject` does nothing for a handshake made by `dial`.
//
// A Task that can fail fails with an FErr, the pair `( code, message )`. A C++ exception in a body becomes a failure
// with code EIO, or ends the process if the Task cannot fail, as `ECO_SYSTEM_ASYNC_GUARD` and `ECO_SYSTEM_BODY_GUARD`
// describe.
//
// Killing the process that waits for `dial` withdraws the dial, and killing one that waits for `closed` withdraws the
// wait. The other asynchronous bodies return `()` as their kill handle, so killing their process cancels nothing. The
// result of a killed `readUpgrade` or `open` is handled as if the process still waited, so a handshake or WebSocket
// that was made stays in the tables with nothing in Elm to use it.
//
// On Windows the reactor never starts. `dial`, `readUpgrade` and `open` fail with ENOTSUP and `reject` completes at
// once. No handshake or WebSocket is ever made, so `abandon` and the kernels that take a WebSocket id behave as for an
// unknown id. `handshakeKey` gives two empty strings.
//
//===----------------------------------------------------------------------===//

#ifndef ECO_SYSTEM_WEBSOCKET_WEBSOCKET_HPP
#define ECO_SYSTEM_WEBSOCKET_WEBSOCKET_HPP

#include "eco-system/Core/Core.hpp"

#include <cstdint>
#include <memory>
#include <string>

namespace Eco::System {

// --- Kernel bodies -----------------------------------------------------------------

/// Returns a Task that succeeds with `( key, accept )`: a fresh `Sec-WebSocket-Key` from `wsNewKey`, and the
/// `Sec-WebSocket-Accept` value that answers it, from `wsAcceptFor`. `captured` is not read. The Task cannot fail; if
/// the system's random number generator fails, the process is aborted, as `wsRandomBytes` describes.
HPointer wsHandshakeKeyBody(HPointer captured);
/// Connects to a WebSocket server, sends the opening request and reads the answer.
///
/// `captured` is the 3-tuple of
///
///   * the target, `( List String addresses, Int port, Int timeoutMs )`;
///   * the TLS settings, `( ( Bool tls, String serverName ), ( Int verification, String pem ), ( Bool http2, Bool ) )`,
///     whose last `Bool` is not read;
///   * the request, `( String path, List ( String, String ) headers )`. A header that fails `httpHeaderValid` is
///     left out, except that the value of Host is not checked when it is sent as `:authority`.
///
/// The Task succeeds with `( handshakeId, ( status, isH2 ), headers )`, whatever the status is. It fails as `DialJob`
/// describes, or with ENOTFOUND at once if there are no addresses.
///
/// The addresses are tried in order, all within `timeoutMs`; a value of 0 or less sets no limit. With `tls`, the TLS
/// client settings are built first, on the worker pool, by `buildTlsClientConfig`, which defines `verification` and
/// says when `pem` is read. The time limit starts only after that. If they cannot be built, the Task fails with the
/// code of the `TlsError`, or ERR_SSL_UNKNOWN if it has none.
///
/// `http2` counts only with `tls`. ALPN then offers "h2" before "http/1.1", and a server that chooses "h2" is sent the
/// request as an HTTP/2 extended CONNECT, or is dialled again over HTTP/1.1 if it does not allow that. The fields of
/// the CONNECT come from `headers`: Host becomes `:authority`, and the others keep their value under a lower-case name.
/// Upgrade, Connection, `Sec-WebSocket-Key`, Keep-Alive, Proxy-Connection, Transfer-Encoding, TE and any name that
/// starts with a colon are left out.
HPointer wsDialBody(HPointer captured, HPointer resume);
/// Takes over a `Socket.Connection` and reads an opening request from it.
///
/// `captured` is `( Int connId, Int timeoutMs )`. The Task succeeds with
/// `( handshakeId, ( method, target, version ), ( headers, False, remote ) )`. `UpgradeReadProtocol` defines how the
/// request is read, what `timeoutMs` limits, and the failures of reading.
///
/// Before that, the Task fails with ECANCELED "socket closed" if the connection is unknown or not open, is closing, or
/// has ended its write direction. It fails with EBUSY if another protocol has taken the connection over already, or if
/// one of its two streams has a read, write or close in progress. In these cases the connection is left as it was.
///
/// Once the connection is taken, later operations on its streams fail with ECANCELED and the reason "upgraded to
/// WebSocket". Bytes that had been received but not yet given to a read become the start of the request.
HPointer wsReadUpgradeBody(HPointer captured, HPointer resume);
/// Opens a WebSocket on a handshake, and consumes the handshake.
///
/// `captured` is the 3-tuple of
///
///   * `( Int id, ( Int status, List ( String, String ) headers ) )`, the handshake id and the answer to send;
///   * `( ( role, mode, maxMessage ), ( heartbeatInterval, heartbeatTimeout, closeTimeout ),
///     ( threshold, ( ourNoContext, ourBits ), ( peerNoContext, peerBits ) ) )`, the parameters: `Bool`s for the two
///     `NoContext` fields and `Int`s for the rest;
///   * `( fromWire, toWire )`, the closures that `createMappedSource` and `createMappedSink` apply to the messages read
///     and written.
///
/// `role` is 1 for a server and 0 for a client. A server answers the handshake with `status` and `headers`; a client
/// sends nothing, and the two are not used. Over HTTP/2 not every header is sent, and a status from 0 to 199, such as
/// 101, is sent as 500, which does not fail the Task. `mode` is 1 to receive whole messages and 2 to receive each as a
/// stream (`WsConfig::streamed`).
///
/// The other parameters become the `WsConfig` fields of the same names, with these exceptions. A `maxMessage` below 0
/// becomes 0, which lets only empty messages through in mode 1. A heartbeat interval or timeout below 0 becomes 0. A
/// `closeTimeout` of 0 or less becomes 30 seconds. A `threshold` of 0 or more turns permessage-deflate on, and a
/// negative one leaves it off. Window bits outside 8 to 15 become 15.
///
/// The Task succeeds with `( wsId, ( readableId, writableId ), ( local, remote ) )`. It fails with EINVAL if the
/// handshake id is unknown, which includes one already consumed, if `mode` is neither 1 nor 2, or if `role` does not
/// match the handshake: 0 for one made by `dial`, 1 for any other. In the last two cases the handshake stays in place.
/// It fails with ECONNRESET "socket closed" if the connection has closed or is closing, or if the HTTP/2 stream of a
/// server handshake no longer waits for its answer; the handshake is consumed all the same, and the new WebSocket's
/// streams are discarded.
///
/// When this Task parks, a peer hold that the handshake still has is released after the Task has its own hold.
HPointer wsOpenBody(HPointer captured, HPointer resume);

#ifndef _WIN32
class Conn;
class WsCore;
/// Opens the WebSocket `wsId` on connection `c`, for any handshake that is not an HTTP/2 stream of a server, and posts
/// the `Opened` event that completes the Task of `wsOpenBody`. Reactor thread only.
///
/// `c` may be null, which counts as a connection that has gone. `core` must not be null and must not have been
/// attached. `response` is the HTTP/1.1 response to write before anything else, or empty for none. `tok` is the Task's
/// resume token and `gen` its heap generation; both are copied into the event.
///
///   * If `c` is open, is not closing, and is parked in a `HoldProtocol`, a `WsProtocol` over `core` takes it over,
///     writes `response`, and is given the bytes received after the handshake. A failed write of `response` does not
///     fail the open: it ends the WebSocket afterwards, as any transport error does.
///   * If `c` is open, is not closing, and holds an answered HTTP/2 client handshake (`Http2ClientProtocol`), `core` is
///     bound to its stream. The open succeeds even if the server has already ended its side of the stream; `core` is
///     told of that once it has taken the bytes received before it. If the stream has closed, `c` is usually closing
///     too, which is the last case.
///   * Otherwise, or if `core` could not be attached, `core` is ended, which posts its `Closed` event, and the `Opened`
///     event after it is a failure with ECONNRESET "socket closed".
///
/// `Opened` is posted only once `core` has been attached or has ended, so that no request made on the WebSocket stays
/// unanswered.
void wsOpenOnConn(const std::shared_ptr<Conn>& c, const std::shared_ptr<WsCore>& core, std::string response,
                  uint64_t tok, uint64_t gen, int64_t wsId);
#endif
/// Refuses a server handshake with an HTTP response, and consumes the handshake.
///
/// `captured` is `( Int id, ( Int status, List ( String, String ) headers, String body ) )`. A status below 100 or
/// above 999 becomes 400. Over HTTP/1.1 the response is written as `serializeResponse` builds it with a body, and the
/// connection is then closed gracefully. Over HTTP/2 the response is sent on the handshake's stream, and a status from
/// 100 to 199 is sent as 500.
///
/// The Task cannot fail. It completes when the response has been written or its write has failed. For an unknown id, a
/// connection that has closed or is closing, or a stream that is no longer open, it completes without writing anything.
/// A handshake made by `dial` cannot be refused: the Task completes at once and the handshake stays in place.
///
/// When this Task parks, a peer hold that the handshake still has is released after the Task has its own hold.
HPointer wsRejectBody(HPointer captured, HPointer resume);
/// Drops a handshake without answering it: aborts its connection, or abandons its HTTP/2 stream, and releases its
/// peer hold if it still has one.
///
/// `captured` is the handshake id, a raw Int. Nothing is done for an unknown id. The Task cannot fail, and it does not
/// wait for the connection to end.
HPointer wsAbandonBody(uint64_t captured);
/// Starts the closing handshake of a WebSocket, as `WsCore::startClose` describes.
///
/// `captured` is `( Int wsId, Int code, String reason )`. The Task cannot fail. It completes when `WsCore::startClose`
/// reports, or at once if the WebSocket is unknown or has ended. The program is kept running until the WebSocket has
/// ended, which can be after the Task completes (`wsTablesCloseStarted`).
HPointer wsCloseBody(HPointer captured, HPointer resume);
/// Waits for a WebSocket to end, and succeeds with its `( code, reason, clean )`.
///
/// `captured` is the WebSocket id, a raw Int. If the WebSocket has already ended, the Task completes at once. Once the
/// tables have forgotten it, which `WsTables` does after enough others have ended, or if the id is unknown, the result
/// is `( 1006, "", False )`. The Task cannot fail. The program is kept running while it waits.
HPointer wsClosedBody(uint64_t captured, HPointer resume);
/// Pings the peer of a WebSocket, and succeeds with the round-trip time in milliseconds.
///
/// `captured` is the WebSocket id, a raw Int. The Task fails as `WsCore::startPing` describes, or with ECANCELED at
/// once if the WebSocket is unknown or has ended.
HPointer wsPingBody(uint64_t captured, HPointer resume);
/// Opens one outgoing message of a WebSocket, to be sent in pieces, and succeeds with the id of the writable stream
/// pair that takes them.
///
/// `captured` is `( Int wsId, Int kind )`. Kind 1 is a text message, written as Strings; any other kind is a binary
/// message, written as Bytes. The message takes its place among the outgoing messages as `WsCore::openOutgoing`
/// describes. The Task fails with ECANCELED if the WebSocket is unknown or has ended. If it is only closing, the Task
/// succeeds and the writes fail.
HPointer wsOpenOutgoingBody(HPointer captured);

} // namespace Eco::System

#endif // ECO_SYSTEM_WEBSOCKET_WEBSOCKET_HPP
