//===- Tls.hpp - eco/system kernel module Tls (internal) ------------------===//
//
// `Socket.Tls` opens TLS client connections and TLS listeners, and reports what a TLS handshake negotiated. This
// component holds the C++ functions that do so when the Task runs, one for each of the three kernel functions that
// `TlsExports.cpp` exports. JavaScript output does not use them: it has a kernel of its own.
//
// A TLS connection is a TCP connection whose bytes pass through a TLS transport. The functions therefore reuse the
// plain socket code (`socketContinueConnect`, `tcpListenOn`, `completeListen`) and add two things: a TLS configuration,
// built by `TlsContext`, and a transport factory over it, made by `TlsTransport`. Building a configuration can block,
// for example on reading certificate files, and the eco thread (the thread that runs the Elm scheduler) must not. It is
// therefore built by a `SysWorkPool` job on a worker thread, and the socket work starts only if that succeeds.
//
// A connect has two steps, the job and then the socket connect, but one resume token, the key under which the Task
// waits. When the job has finished, its *hand-off* (`HandoffFn`), on the eco thread, starts the connect under the same
// token, so no Elm code of this Task runs between the steps. What killing the Task does depends on how far it has got:
//
//   * Before a worker has started the job, the job is removed.
//   * From then until the hand-off, the kill is recorded, and the hand-off starts no connect.
//   * After the hand-off, `cancelPendingConnect` cancels the connect.
//
// A listen is one job, which builds the configuration and then opens the listening socket. A listener that its
// completion opens is recorded in the table that plain listeners use, with a factory that gives each accepted
// connection a TLS transport. A listen cannot be cancelled: if the Task is killed, the job still runs, and a listener
// it opens stays open.
//
// On Windows there is no OpenSSL, and all three functions fail their Task with the FErr code `ENOTSUP`.
//
//===----------------------------------------------------------------------===//

#ifndef ECO_SYSTEM_TLS_TLS_HPP
#define ECO_SYSTEM_TLS_TLS_HPP

#include "eco-system/Core/Core.hpp"

namespace Eco::System {

/// Connects over TLS to the address in `captured` and completes the Task with the connection once the handshake has
/// succeeded, or with an FErr. It is a `makeAsyncBinding` body: `resume` is the Task's resume closure, and it returns
/// the kill handle, which does what the file comment describes. When it completes the Task at once, as it does on
/// Windows and when socket IO is unavailable (`socketIoAvailable`), it returns `()` instead.
///
/// `captured` is the 3-tuple `( target, settings, tls )`, where:
///
/// - `target` is `( String address, Int port, Int timeoutMs )`. `address` is an IP address, not a host name.
///   The timeout covers the TCP connect and the handshake together, but not building the configuration. Zero or less
///   means no limit.
/// - `settings` is `( Bool noDelay, Int keepAliveSec )`, as in `ConnectSpec`.
/// - `tls` is `( String serverName, ( Int mode, String pem ), List String alpn )`, the arguments of
///   `buildTlsClientConfig`, which says what they mean and what a `serverName` must not contain. Nothing here
///   checks that.
///
/// If the configuration cannot be built, the Task fails with the code and message of the `TlsError`, with
/// `ERR_SSL_UNKNOWN` for an empty code, and nothing is connected.
HPointer tlsConnectBody(HPointer captured, HPointer resume);
/// Opens a TLS listener on the address in `captured` and completes the Task with it as `completeListen` describes, or
/// with an FErr. It is a `makeAsyncBinding` body: `resume` is the Task's resume closure. It returns `()`, because there
/// is no kill handle.
///
/// `captured` is the 3-tuple `( target, settings, tls )`, where:
///
/// - `target` is `( String address, Int port )` and `settings` is `( Int backlog, Bool ipv6Only )`, the arguments of
///   `tcpListenOn`.
/// - `tls` is `( String certificateChain, String privateKey, List String alpn )`, the arguments of
///   `buildTlsServerConfig`.
///
/// If the configuration cannot be built, the Task fails with the code and message of the `TlsError`, with
/// `ERR_SSL_UNKNOWN` for an empty code, and no socket is opened.
HPointer tlsListenBody(HPointer captured, HPointer resume);
/// Returns a Task that succeeds with `( protocol, alpn, cipher )`, what the handshake of the TLS connection with id
/// `captured` negotiated. `protocol` and `cipher` are Strings, and `alpn` is a `Maybe String`, `Nothing` if no ALPN
/// protocol was agreed. `captured` is the Int itself, not a heap word.
///
/// The Task fails with `EINVAL` if the connection is not TLS or `findConn` does not know the id.
HPointer tlsInfoBody(uint64_t captured);

#if ECO_TEST_HOOKS && !defined(_WIN32)
/// Test-only access to the record of connects whose configuration job is in flight. Eco thread only.
namespace TlsTesting {
/// Returns the number of connects of the current heap generation whose configuration job has been submitted and has
/// neither reached its hand-off nor been cancelled before it started.
size_t inflightConnectCount();
} // namespace TlsTesting
#endif

} // namespace Eco::System

#endif // ECO_SYSTEM_TLS_TLS_HPP
