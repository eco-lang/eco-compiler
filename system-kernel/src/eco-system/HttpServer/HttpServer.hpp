//===- HttpServer.hpp - eco/system kernel module HttpServer (internal) ----===//
//
// An Elm program runs an HTTP server through Tasks: one starts the server, one answers a request, one closes the
// server. This component is what those Tasks do when they run. It declares the binding bodies of the kernel module
// `Eco.Kernel.HttpServer`, a *body* being the C++ function that a Task calls on each run.
//
// A body stands between Elm values and code that must not see them. Its arguments arrive as one heap value, the
// *payload* `captured`, except where the payload is a single Int, which arrives as its bits. The body copies what it
// needs out of the payload into C++ values, and hands those to code that works without the Elm heap: a job on a
// `SysWorkPool` worker for the steps that block, or the server and request tables of `HttpTables.hpp`, which pass the
// work on to the reactor thread that runs the connections.
//
// The bodies run on the eco thread, the one that runs Elm code, and come in two shapes, which `TaskBinding.hpp`
// defines. An asynchronous body is given the Task's closure `resume` and returns at once; the Task completes when
// `resume` is called, which may be before the body returns. A synchronous body returns the Task to continue with.
//
// The asynchronous bodies return `()` as the kill handle, which means that killing the Task cancels nothing. The work
// goes on and takes effect, and only its result is lost. A server whose starting Task was killed is therefore started
// all the same, and no Elm code learns its id.
//
// A failure is an FErr, the tuple `( code, message )` of Strings. A C++ exception in a body that can fail becomes an
// FErr with the code EIO. In the bodies that answer a request or close a server, whose Tasks cannot fail, it normally
// ends the process.
//
//===----------------------------------------------------------------------===//

#ifndef ECO_SYSTEM_HTTP_SERVER_HTTP_SERVER_HPP
#define ECO_SYSTEM_HTTP_SERVER_HTTP_SERVER_HPP

#include "eco-system/Core/Core.hpp"

namespace Eco::System {

/// Starts an HTTP/1.x server without TLS on a host name and port, and completes with
/// `( serverId, boundAddress, boundPort )`.
///
/// `captured` is the tuple `( host, port )`, with `port` a raw Int. A worker looks the host up and opens the socket
/// with `HttpSrv::listenOn`, which says how an empty host, a port of 0 and a host with several addresses are treated,
/// and which failures there are. The server has the default limits of `ServerConfig` and no limit on connections. On
/// Windows the Task fails with ENOTSUP.
HPointer httpServerCreateServerBody(HPointer captured, HPointer resume);

/// Starts a server with the given protocols and limits and, optionally, TLS, and completes with
/// `( serverId, boundAddress, boundPort )`.
///
/// `captured` is the tuple `( target, tls, limits )`, in which every Int is raw:
///
/// - `target` is `( ( address, port ), ( protocols, maxConnections ) )`. `address` is a numeric IPv4 or IPv6 address,
///   not a host name. In `protocols`, bit 0 asks for HTTP/1.x and bit 1 for HTTP/2. A negative `maxConnections` means
///   no limit.
/// - `tls` is `Nothing`, or `Just ( certificateChain, privateKey )` in PEM text.
/// - `limits` is `( ( keepAliveMs, headersMs, requestMs ), ( maxBodySize, maxHeaderSize, maxConcurrentStreams ) )`,
///   which are the members of `ServerConfig` with those names.
///
/// It fails with EINVAL, before any socket is opened, when neither protocol is asked for, or when HTTP/2 is asked for
/// without TLS. On Windows a request for TLS fails with ENOTSUP before either check, and any other request that passes
/// them fails with ENOTSUP too.
///
/// With TLS, the certificate and key are checked before the socket is opened, and a failure there has the code that
/// `buildTlsServerConfig` gives. In the handshake the server prefers `h2` to `http/1.1`, of those it was asked to
/// serve. If it serves HTTP/1.x, a client that offers neither is served HTTP/1.x. If it serves HTTP/2, the TLS 1.2
/// ciphers are restricted as `TlsServerMode::h2Ciphers` describes.
///
/// The socket is opened with `tcpListenOn`, which describes its failures. One on an IPv6 address asks to take IPv4
/// connections as well, where the address allows it.
HPointer httpServerCreateServerWithBody(HPointer captured, HPointer resume);

/// Answers the request with response key `key`, and completes with `()` once the connection's transport has taken the
/// response, or once the response can no longer be sent. The Task does not say which.
///
/// It completes at once, sending nothing, when no request is waiting under `key`: it was answered already or taken over
/// as an upgrade, its connection is known to have closed, or it belongs to an earlier heap.
///
/// `captured` is `( ( key, status ), ( headers, body ) )`, with `key` and `status` raw Ints, `headers` a
/// `List ( String, List String )` and `body` a `Bytes`. Each value of a header makes a header line of its own, so a
/// header with no values makes none. The protocol of the connection decides which lines are sent; for HTTP/1.x,
/// `HttpSrv::serializeH1` says which it drops and which it adds.
HPointer httpServerRespondBody(HPointer captured, HPointer resume);

/// Answers a request as `httpServerRespondBody` does, with the HTML text of an `Html.Dom` node as the body.
///
/// `captured` is `( ( key, status ), ( headers, doctype, node ) )`. If the Bool `doctype` is `True`, the text starts
/// with `<!DOCTYPE html>`. `Elm::Kernel::VirtualDom::writeHtml` writes the node. No Content-Type header is added.
HPointer httpServerRespondHtmlBody(HPointer captured, HPointer resume);

/// Closes the server `serverId`, and completes with `()` once its listening socket is closed and the connections that
/// still speak HTTP have been told to finish.
///
/// Connections may still be open then. One that still speaks HTTP and has not started to close `deadlineMs`
/// milliseconds after the server's close is aborted. One that has started to close may stay open past that moment, to
/// send what is queued. An HTTP/1.x connection taken over for a WebSocket is left open.
///
/// Closing a server that is already closing waits for the same event, and its `deadlineMs` is ignored. The Task
/// completes at once when there is no such server: it never existed, has finished closing, or belongs to an earlier
/// heap.
///
/// `captured` is `( serverId, deadlineMs )`, both raw Ints.
HPointer httpServerCloseServerBody(HPointer captured, HPointer resume);

/// Takes over the upgrade request whose response key is `captured`, a raw Int, for a WebSocket handshake, and returns a
/// Task that succeeds with `( handshakeId, ( method, target, version ), ( headers, isH2, remote ) )`.
///
/// `version` is "1.0", "1.1" or "2", and `remote` is the peer's address as the triple of a `SockEndpoint`'s members.
/// Once taken, the request can no longer be answered under its key. The Task fails with EINVAL when the key is not, or
/// is no longer, that of a delivered upgrade request waiting for an answer. If that is because the connection closed,
/// the code is ECANCELED instead, but it can be EINVAL if the take is repeated, a response was tried first, or the
/// server has finished closing. On Windows the Task always fails with ENOTSUP.
HPointer httpServerTakeUpgradeBody(uint64_t captured);

} // namespace Eco::System

#endif // ECO_SYSTEM_HTTP_SERVER_HTTP_SERVER_HPP
