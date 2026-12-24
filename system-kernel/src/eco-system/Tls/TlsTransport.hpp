//===- TlsTransport.hpp - The TLS Transport of a connection ---------------===//
//
// A connection that speaks TLS needs something between its socket and its protocol that encrypts what is written and
// decrypts what is read. This component is that layer: the `Transport` (see `Conn.hpp`) a `Conn` uses for TLS.
//
// One OpenSSL `SSL` object holds the session. It is given two memory BIOs, OpenSSL's in-memory byte queues, instead
// of the socket: ciphertext received from the peer is written into the *read BIO*, and ciphertext OpenSSL produces is
// taken from the *write BIO*. The transport moves the bytes between the BIOs and the socket itself, with `recv`, and
// with `send` passing `kSendFlags`, so OpenSSL never touches the fd. The transport does not own the fd.
//
// Most of the transport follows from that arrangement. Any call into OpenSSL may produce output (handshake messages,
// alerts, a close_notify, an answer to a key update). The transport usually tries to send it at once, but a read or
// write that fails in OpenSSL, for example, leaves its alert for a later call. Output not yet sent is *pending output*.
// Unless a `send` has failed (see below), `hasPendingWrite` reports it and `flush` sends it. When OpenSSL needs input,
// the transport reads one chunk from the socket into the read BIO and retries, until OpenSSL has what it needs, the
// socket would block, or the socket fails or ends.
//
//   * The handshake sends each *flight* (the messages one handshake step produces) before waiting for the peer, and
//     reports completion only once the final flight has been handed to the socket.
//   * A write takes at most 64 KiB of plaintext per call, and only once earlier output has been sent, so writes cannot
//     pile up pending output.
//   * Ending the write direction queues a close_notify, but only if the handshake has completed and no OpenSSL call has
//     failed. It then shuts down the socket's write side once the pending output has been sent.
//   * A failed `send` makes the transport *broken*: what was queued is dropped, nothing more is sent, and the socket's
//     write side is not shut down. Reading can go on.
//
// Failures are reported through `Transport::errCode` and `errMessage`. A failed handshake of a verifying client whose
// certificate verification failed gives the code `tlsVerifyCode` returns, with a message naming the host or IP address
// for a name mismatch. Otherwise an OpenSSL protocol error (`SSL_ERROR_SSL` with a queued error) gives the code
// `tlsErrorCode` returns. `errNo` is 0 for both. A handshake, read or write that OpenSSL fails with neither gives
// ECONNRESET; in the handshake that is so only if no error was recorded before, and the message is "Client network
// socket disconnected before secure TLS connection was established", on a server too. A failed `recv`, `send` or
// `shutdown` gives the errno's name. After OpenSSL fails the handshake, the transport tries to send what OpenSSL
// queued, such as an alert; if that `send` fails, its error replaces the handshake's.
//
// A transport must be called on the reactor thread, as `Transport` says. Its destructor, which frees the `SSL` object,
// runs wherever its `Conn` is destroyed or drops it. OpenSSL's error queue is per thread and may hold errors of other
// sessions, so it is cleared before the calls whose errors are examined. A working transport keeps the TLS
// configuration it was made from alive, which a server's ALPN select callback needs (see `TlsServerConfig`).
//
//===----------------------------------------------------------------------===//

#ifndef ECO_SYSTEM_TLS_TLS_TRANSPORT_HPP
#define ECO_SYSTEM_TLS_TLS_TRANSPORT_HPP

#include "eco-system/Socket/Conn.hpp"
#include "eco-system/Tls/TlsContext.hpp"

#include <memory>

namespace Eco::System {

/// Returns a factory that makes a client-side TLS transport over the connected fd it is given, using `cfg`, which must
/// not be null. The fd must be non-blocking, because the transport's calls would otherwise block.
///
/// When `cfg->serverName` is not empty and `cfg->ipLiteral` is false, the transport sends it as SNI (the server name
/// indication), and, when `cfg->verify` is set, the peer's certificate must match it; a wildcard in the certificate
/// counts only as a whole label. What `buildTlsClientConfig` says about names with a NUL character or a leading dot
/// applies here. When `cfg->ipLiteral` is true the transport sends no SNI, and, when verifying, the certificate must
/// list that address. An empty `cfg->serverName` sends no SNI and sets no name check. The client offers `cfg->alpnWire`
/// when it is not empty.
///
/// The factory ignores its `isServer` argument. When the `SSL` object cannot be set up, the factory returns a
/// transport whose handshake fails at once with the first queued OpenSSL error, or `ERR_SSL_UNKNOWN` when none was
/// queued. It does not return null, which would stand for the plain transport. On Windows this function itself returns
/// a null factory, which does stand for the plain transport.
TransportFactory makeTlsClientFactory(std::shared_ptr<TlsClientConfig> cfg);
/// Returns a factory that makes a server-side TLS transport over the accepted fd it is given, using `cfg`, which must
/// not be null. The fd must be non-blocking. The factory ignores its `isServer` argument, and when the `SSL` object
/// cannot be set up it returns a failing transport as `makeTlsClientFactory` describes. On Windows this function itself
/// returns a null factory, as `makeTlsClientFactory` does.
TransportFactory makeTlsServerFactory(std::shared_ptr<TlsServerConfig> cfg);

} // namespace Eco::System

#endif // ECO_SYSTEM_TLS_TLS_TRANSPORT_HPP
