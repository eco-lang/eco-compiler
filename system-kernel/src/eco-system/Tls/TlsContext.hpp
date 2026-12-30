//===- TlsContext.hpp - OpenSSL contexts for Socket.Tls -------------------===//
//
// A TLS connection needs an OpenSSL `SSL_CTX`: the configuration that many connections share, such as the trusted
// certificates or the server's certificate and key. Building one can read certificate files from disk, which blocks.
// This component builds contexts in functions that do not touch the Elm heap, so that a worker thread can run them,
// and puts each in a config record with the settings that go with it. It also turns OpenSSL's errors into codes in
// Node's form.
//
// What a client verifies depends on its verification *mode*, an integer:
//   * 0, SystemCertificates: the server's certificate chain must lead to one of the system's certificate authorities.
//     The context is built once and shared by the process's mode 0 configs, so later changes to the environment
//     variables below are not seen. A build that fails is not kept, and the next call tries again. Any mode other than
//     1 or 2 is treated as 0.
//   * 1, TrustedCertificates: the chain must lead to a self-signed certificate among the PEM certificates the caller
//     gives. An intermediate certificate alone is not enough, and the system's authorities are not used. A damaged PEM
//     block, even one that is not a certificate, can end the reading, and what follows it is then ignored without an
//     error. If no certificate was read, building fails with `ERR_SSL_NO_CERTIFICATES`. A new context is built each
//     time.
//   * 2, NoVerification: the certificate is not verified, so the server is not authenticated. The context is built once
//     and shared, as for mode 0.
//
// In modes 0 and 1 OpenSSL checks the chain's signatures and validity dates, and that the certificate may be used for a
// server. The context does not say which server that must be: the name is a setting of each connection, kept in
// `TlsClientConfig` and applied by `makeTlsClientFactory`. With an empty name, a certificate that a trusted
// authority issued for any server is accepted. Revocation is not checked in any mode: neither CRLs nor OCSP are used.
//
// All of this is verified only if the server sends a certificate. With OpenSSL's default cipher suites it must, but
// this component does not set a client's cipher suites, so OpenSSL's configuration file can enable anonymous TLS 1.2
// ones. A server that uses one of those sends no certificate, and modes 0 and 1 then accept it without any check.
//
// Mode 0 finds the authorities as follows. If `SSL_CERT_FILE` or `SSL_CERT_DIR` is set and not empty, the file and the
// directory they name are used, with OpenSSL's default for the one that is unset or empty. Setting only one therefore
// adds to the other's default authorities instead of replacing them. If neither is, OpenSSL loads its default paths,
// except one whose variable is set but empty, and if the store is still empty, the first existing file of
// a fixed list of common bundle paths is loaded too. A file that cannot be loaded is not reported and does not make
// the build fail. With no authorities, no certificate passes verification.
//
// A certificate file is read when the context is built. A certificate directory is searched during handshakes, for
// files named by OpenSSL's hash of the certificate's subject. A handshake can therefore read files, and can find
// certificates added to the directory after the context was built.
//
// A server context holds the certificate chain (leaf first) and private key, read from PEM text. The key must match the
// leaf. The dates, names and issuers of the chain are not checked. This component does not make a server ask clients
// for a certificate, but OpenSSL's configuration file can.
//
// ALPN, application-layer protocol negotiation, lets the client offer protocol names (such as `h2`) in the handshake
// and the server pick one. In the *ALPN wire format* a list is a sequence of protocol names, each preceded by one byte
// holding its length, so each name is 1 to 255 bytes. The server picks the first protocol of its own list that the
// client offers. If the client offers only others, the handshake fails with a fatal no_application_protocol alert,
// unless the *NoAck* fallback is set, in which case it completes without ALPN. If the client offers nothing, or the
// server's list is empty, the handshake completes without ALPN either way.
//
// Servers send no TLS 1.3 session tickets, because unread tickets left in the client's receive buffer can make its
// close send a TCP reset. TLS 1.2 is not affected by that setting: a client may still get a ticket and resume its
// session.
//
// Every context requires TLS 1.2 or later, whatever minimum OpenSSL's configuration file sets, refuses renegotiation
// and compression, and allows partial writes and a write buffer that moves between retries. Where OpenSSL has the
// option, a TCP FIN without a TLS close_notify is treated as the end of input. Input that was cut off then looks the
// same as input that ended, so a protocol that must tell them apart needs its own marker of the end.
//
// OpenSSL normally frees its global state in an exit handler, while the reactor thread or a worker may still be using
// it. `ensureTlsInit` asks OpenSSL not to register that handler, which has no effect if something in the process has
// already initialised OpenSSL. It also registers a handler of its own, which stops the IoReactor (see
// `IoReactor::quiesce`), waiting at most 100 ms. A reactor handler still running after that time is not stopped, nor
// is a worker. Exit handlers run in reverse order of registration, so this one runs before any registered earlier.
//
// On Windows there is no OpenSSL: only `ensureTlsInit` is defined, and it does nothing. The other functions are
// declared but not defined there.
//
//===----------------------------------------------------------------------===//

#ifndef ECO_SYSTEM_TLS_TLS_CONTEXT_HPP
#define ECO_SYSTEM_TLS_TLS_CONTEXT_HPP

#include <memory>
#include <string>
#include <vector>

struct ssl_ctx_st;   // OpenSSL's SSL_CTX, declared here so the header builds without OpenSSL (Windows)

namespace Eco::System {

/// Initialises OpenSSL, asking it to register no exit cleanup of its own, creates the IoReactor if there is none yet,
/// and registers a handler that stops the IoReactor at exit, waiting at most 100 ms. Only the first call does anything.
///
/// It must be called on the eco thread, because the flag that makes later calls return at once is not synchronised. If
/// something else in the process has initialised OpenSSL first, the request about its exit cleanup has no effect.
void ensureTlsInit();

/// A TLS failure: a `code` such as `ERR_SSL_...` or `EINVAL`, and a readable message.
struct TlsError {
    std::string code, message;
};

/// The TLS settings of a client connection: a context, and the server name and ALPN offer to use with it.
///
/// In modes 0 and 2 the context is shared with other configs, so it must not be changed. This component does not change
/// a config after `buildTlsClientConfig` returns it.
struct TlsClientConfig {
    std::shared_ptr<ssl_ctx_st> ctx;   ///< In modes 0 and 2 the process keeps an owner too, so it is never freed.
    std::string serverName;            ///< As given to `buildTlsClientConfig`; empty means that no name is checked.
    bool verify = true;                ///< False for mode 2, which checks neither the chain nor the name.
    bool ipLiteral = false;            ///< Whether OpenSSL parses `serverName` as an IPv4 or IPv6 address.
    std::string alpnWire;              ///< The ALPN offer in wire format; empty means no offer.
};

/// The TLS settings of a listener: the server context and its ALPN protocols.
///
/// When `alpnWire` is not empty, the context's ALPN select callback keeps a raw pointer to this object and reads it
/// during handshakes. The object must then outlive every connection made from `ctx`, and must not change while one may
/// be in a handshake. A copy does not take over the callback. Holding the `std::shared_ptr` that `buildTlsServerConfig`
/// returns for as long as such a connection exists keeps the object alive.
struct TlsServerConfig {
    std::shared_ptr<ssl_ctx_st> ctx;
    std::string alpnWire;              ///< The server's protocols in wire format; empty means ALPN offers are ignored.
    bool alpnNoAck = false;            ///< See `TlsServerMode::alpnNoAck`.
};

/// The options a server context may add to the default behaviour; a default-constructed value adds none.
struct TlsServerMode {
    /// Whether a handshake in which the client offers only protocols the server does not have completes without ALPN,
    /// instead of failing with a fatal no_application_protocol alert.
    bool alpnNoAck = false;
    /// Whether TLS 1.2 cipher suites are restricted to ECDHE key exchange with AEAD ciphers, which satisfies HTTP/2's
    /// rule for TLS 1.2. TLS 1.3 suites are unaffected.
    bool h2Ciphers = false;
};

/// Builds the TLS settings for a client connection to `serverName` that offers the protocols `alpn`, verified as the
/// verification mode `mode` says (see the file comment). `pem` is read only for mode 1.
///
/// `serverName` must be a DNS name, an IP address with no other text around it, or empty, and must not contain a NUL
/// character. The caller must ensure this, as it is not checked here: a name with a NUL is cut at it, and the
/// certificate is checked against the shorter name. With an empty `serverName`, modes 0 and 1 check the certificate
/// chain but not whose certificate it is. A DNS name that starts with a dot accepts a certificate for any name below
/// it, so a caller that means one server must not pass one.
///
/// On failure it returns null and sets `err`: `EINVAL` for an ALPN name that is empty or longer than 255 bytes, and
/// an `ERR_SSL_...` code for a context that cannot be built, including mode 1 with no usable certificate. In mode 0,
/// failing to load the system's authorities is not a failure here.
///
/// It may block reading certificate files. In mode 1 it may also block asking for a pass phrase, as
/// `buildTlsServerConfig` does, if a certificate block in `pem` is encrypted.
///
/// It may be called from several threads at once: in modes 0 and 2 a mutex is held while the shared context is looked
/// up or built, so a call can wait for another's file reads. It clears the calling thread's OpenSSL error queue.
std::shared_ptr<TlsClientConfig> buildTlsClientConfig(int64_t mode, const std::string& pem,
                                                      const std::string& serverName,
                                                      const std::vector<std::string>& alpn,
                                                      TlsError& err);

/// Builds the TLS settings for a listener from the PEM text `certificateChain` (leaf certificate first, then any
/// intermediates) and `privateKey`, answering ALPN with the protocols `alpn`, with the options `mode` adds.
///
/// On failure it returns null and sets `err`: `EINVAL` for an ALPN name that is empty or longer than 255 bytes, or an
/// `ERR_SSL_...` code. For a bad input the message begins with its name, `certificateChain` or `privateKey`. A key that
/// does not match the leaf is a failure of `privateKey`.
///
/// Success does not mean that clients will accept the certificate. An expired leaf is not refused, and a damaged PEM
/// block after the leaf can end the chain without an error, so intermediates can be missing.
///
/// If the private key or a certificate block is encrypted, OpenSSL asks for the pass phrase on the terminal, or reads
/// it from standard input if the process has no terminal, and the call can block until it is given. The call reads no
/// certificate files, and clears the calling thread's OpenSSL error queue.
std::shared_ptr<TlsServerConfig> buildTlsServerConfig(const std::string& certificateChain,
                                                      const std::string& privateKey,
                                                      const std::vector<std::string>& alpn,
                                                      TlsError& err,
                                                      TlsServerMode mode = TlsServerMode());

/// Returns the code for the packed OpenSSL error `e`: "ERR_SSL_" followed by its reason string, upper-cased with
/// spaces as '_', such as `ERR_SSL_TLSV1_ALERT_NO_APPLICATION_PROTOCOL`. The prefix is the same whichever part of
/// OpenSSL reported the error. The code is "ERR_SSL_UNKNOWN" for 0 and for an error with no reason string, such as a
/// system error.
std::string tlsErrorCode(unsigned long e);
/// Returns OpenSSL's one-line description of the packed error `e`, or "unknown TLS error" for 0.
std::string tlsErrorMessage(unsigned long e);

/// Returns the code for the `X509_V_ERR_*` verification result `verifyResult`, such as `CERT_HAS_EXPIRED`.
///
/// A host name or IP address mismatch gives Node's code for it, `ERR_TLS_CERT_ALTNAME_INVALID`. A few common results
/// have their own names, and all others give `CERT_VERIFY_FAILED`, `X509_V_OK` included, so the caller must test for
/// success first.
std::string tlsVerifyCode(long verifyResult);

/// Returns the oldest error in this thread's OpenSSL error queue as a `TlsError` whose message begins with `what`,
/// and empties the queue. An empty queue gives `ERR_SSL_UNKNOWN`. `what` must not be null.
TlsError tlsTakeError(const char* what);

} // namespace Eco::System

#endif // ECO_SYSTEM_TLS_TLS_CONTEXT_HPP
