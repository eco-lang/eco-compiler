//===- TlsContext.cpp - OpenSSL contexts for Socket.Tls -------------------===//
//
// The two shared client contexts (system and no-verification) are guarded by one mutex, which stays held while a
// missing one is built, including the certificate file reads of the system context.
//
// OpenSSL reports errors in a queue that belongs to the calling thread. Functions here whose failures are expected
// clear it, so that a later error on the same thread is not mistaken for theirs.
//
//===----------------------------------------------------------------------===//

#include "eco-system/Tls/TlsContext.hpp"

#ifndef _WIN32

#include "eco-system/Core/IoReactor.hpp"

#include <openssl/err.h>
#include <openssl/pem.h>
#include <openssl/ssl.h>
#include <openssl/x509.h>
#include <openssl/x509_vfy.h>
#include <openssl/x509v3.h>

#include <cctype>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <sys/stat.h>

namespace Eco::System {

namespace {

// --- Init and exit -------------------------------------------------------------

/// Asks the IoReactor to quiesce and waits at most 100 ms. `ensureTlsInit` registers it to run at exit. Whether the
/// reactor stopped in time is ignored, so a handler call that runs for longer can still be using OpenSSL afterwards.
void tlsQuiesce() {
    (void)IoReactor::instance().quiesce(100);
}

// --- Contexts -------------------------------------------------------------------

/// Returns a `std::shared_ptr` that owns `ctx` and frees it with `SSL_CTX_free`.
std::shared_ptr<ssl_ctx_st> own(SSL_CTX* ctx) {
    return std::shared_ptr<ssl_ctx_st>(ctx, [](ssl_ctx_st* c) { SSL_CTX_free(c); });
}

/// Sets the protocol floor, options and modes every context shares, as the header's file comment lists them.
void commonOptions(SSL_CTX* ctx) {
    (void)SSL_CTX_set_min_proto_version(ctx, TLS1_2_VERSION);
    uint64_t opts = SSL_OP_NO_RENEGOTIATION | SSL_OP_NO_COMPRESSION;
#ifdef SSL_OP_IGNORE_UNEXPECTED_EOF
    opts |= SSL_OP_IGNORE_UNEXPECTED_EOF;   // a cut connection looks like a clean end
#endif
    (void)SSL_CTX_set_options(ctx, opts);
    (void)SSL_CTX_set_mode(ctx, SSL_MODE_ENABLE_PARTIAL_WRITE | SSL_MODE_ACCEPT_MOVING_WRITE_BUFFER);
}

/// Returns whether `path` names an existing regular file.
bool fileExists(const char* path) {
    struct stat st;
    return ::stat(path, &st) == 0 && S_ISREG(st.st_mode);
}

/// Returns whether `ctx` has no certificate store or a store holding no loaded objects.
bool storeEmpty(SSL_CTX* ctx) {
    X509_STORE* store = SSL_CTX_get_cert_store(ctx);
    if (!store) return true;
    STACK_OF(X509_OBJECT)* objs = X509_STORE_get0_objects(store);
    return !objs || sk_X509_OBJECT_num(objs) == 0;
}

/// Builds a context for mode 0, SystemCertificates, or returns null and sets `err` if OpenSSL cannot create one.
/// Failing to load certificates is not a failure here. If none are found, no certificate passes the context's
/// verification.
std::shared_ptr<ssl_ctx_st> makeSystemContext(TlsError& err) {
    SSL_CTX* ctx = SSL_CTX_new(TLS_client_method());
    if (!ctx) {
        err = tlsTakeError("SSL_CTX_new");
        return nullptr;
    }
    auto owned = own(ctx);
    commonOptions(ctx);
    SSL_CTX_set_verify(ctx, SSL_VERIFY_PEER, nullptr);
    const char* file = std::getenv("SSL_CERT_FILE");
    const char* dir = std::getenv("SSL_CERT_DIR");
    if (file && !*file) file = nullptr;
    if (dir && !*dir) dir = nullptr;
    if (file || dir) {
        // The unset one keeps OpenSSL's default, so setting only `SSL_CERT_FILE` leaves the default directory's
        // authorities trusted. The file and the directory are given in separate calls, so a file that fails to load
        // does not stop the directory being added.
        if (!file) file = X509_get_default_cert_file();
        if (!dir) dir = X509_get_default_cert_dir();
        if (file && *file) (void)SSL_CTX_load_verify_locations(ctx, file, nullptr);
        ERR_clear_error();
        if (dir && *dir) (void)SSL_CTX_load_verify_locations(ctx, nullptr, dir);
        ERR_clear_error();
        return owned;
    }
    // OpenSSL reads the two variables itself here. One that is set but empty makes it skip that default.
    (void)SSL_CTX_set_default_verify_paths(ctx);
    ERR_clear_error();
    if (storeEmpty(ctx)) {
        // OpenSSL's built-in default paths may hold no bundle, as with a statically linked or Homebrew OpenSSL. A
        // hashed default directory is read lazily and counts as empty here, so the probe adds a file beside it. Only
        // the first file that exists is tried, even if it does not load.
        static const char* const kProbe[] = {
            "/etc/ssl/certs/ca-certificates.crt",
            "/etc/pki/tls/certs/ca-bundle.crt",
            "/etc/ssl/ca-bundle.pem",
            "/etc/ssl/cert.pem",
            "/usr/local/etc/openssl@3/cert.pem",
            "/opt/homebrew/etc/openssl@3/cert.pem",
        };
        for (const char* p : kProbe) {
            if (!fileExists(p)) continue;
            (void)SSL_CTX_load_verify_locations(ctx, p, nullptr);
            ERR_clear_error();
            break;
        }
    }
    return owned;
}

/// Builds a context for mode 1, TrustedCertificates, whose store holds only certificates from `pem`, or returns null
/// and sets `err`. A block that is not a certificate is skipped if OpenSSL can decode its PEM encoding. A damaged block
/// can end the reading, and that is an error only if no certificate came before it.
std::shared_ptr<ssl_ctx_st> makeTrustedContext(const std::string& pem, TlsError& err) {
    SSL_CTX* ctx = SSL_CTX_new(TLS_client_method());
    if (!ctx) {
        err = tlsTakeError("SSL_CTX_new");
        return nullptr;
    }
    auto owned = own(ctx);
    commonOptions(ctx);
    SSL_CTX_set_verify(ctx, SSL_VERIFY_PEER, nullptr);
    X509_STORE* store = X509_STORE_new();
    if (!store) {
        err = tlsTakeError("X509_STORE_new");
        return nullptr;
    }
    SSL_CTX_set_cert_store(ctx, store);   // the context owns it now
    BIO* bio = BIO_new_mem_buf(pem.data(), static_cast<int>(pem.size()));
    if (!bio) {
        err = tlsTakeError("BIO_new_mem_buf");
        return nullptr;
    }
    int added = 0;
    for (;;) {
        X509* cert = PEM_read_bio_X509(bio, nullptr, nullptr, nullptr);
        if (!cert) break;
        if (X509_STORE_add_cert(store, cert) == 1) ++added;
        X509_free(cert);
    }
    BIO_free(bio);
    if (added == 0) {
        // Whatever the PEM parser reported (no start line, a corrupt block), the caller's error is that the text holds
        // no usable certificate, as on the JS backend; OpenSSL's own text is kept in the message.
        unsigned long e = ERR_peek_error();
        err.code = "ERR_SSL_NO_CERTIFICATES";
        err.message = "trusted certificates: no certificate found";
        if (e != 0) err.message += " (" + tlsErrorMessage(e) + ")";
        ERR_clear_error();
        return nullptr;
    }
    ERR_clear_error();   // "no start line" at the end of the text, or the error of a block that cannot be read
    return owned;
}

/// Builds a context for mode 2, NoVerification, or returns null and sets `err`. With `SSL_VERIFY_NONE` a client's
/// handshake goes on when the server's certificate fails verification.
std::shared_ptr<ssl_ctx_st> makeNoVerifyContext(TlsError& err) {
    SSL_CTX* ctx = SSL_CTX_new(TLS_client_method());
    if (!ctx) {
        err = tlsTakeError("SSL_CTX_new");
        return nullptr;
    }
    auto owned = own(ctx);
    commonOptions(ctx);
    SSL_CTX_set_verify(ctx, SSL_VERIFY_NONE, nullptr);
    return owned;
}

/// Returns the mutex that guards `cachedSystem` and `cachedNoVerify`. It is never destroyed, so it stays usable
/// during exit.
std::mutex& cacheMutex() {
    static auto* m = new std::mutex();
    return *m;
}
/// Returns the shared mode 0 context, null until one is built; guarded by `cacheMutex`, never destroyed.
std::shared_ptr<ssl_ctx_st>& cachedSystem() {
    static auto* p = new std::shared_ptr<ssl_ctx_st>();
    return *p;
}
/// Returns the shared mode 2 context, null until one is built; guarded by `cacheMutex`, never destroyed.
std::shared_ptr<ssl_ctx_st>& cachedNoVerify() {
    static auto* p = new std::shared_ptr<ssl_ctx_st>();
    return *p;
}

/// Writes `alpn` to `out` in ALPN wire format and returns true, or returns false with `err` set to `EINVAL` if a
/// name is empty or longer than 255 bytes; `out` then holds the names before it.
bool alpnWire(const std::vector<std::string>& alpn, std::string& out, TlsError& err) {
    out.clear();
    for (const auto& p : alpn) {
        if (p.empty() || p.size() > 255) {
            err.code = "EINVAL";
            err.message = "alpn EINVAL: a protocol name must be 1 to 255 bytes";
            return false;
        }
        out.push_back(static_cast<char>(p.size()));
        out += p;
    }
    return true;
}

/// Returns whether OpenSSL parses `name` as an IPv4 or IPv6 address. An IPv6 address in brackets or with a zone, such
/// as `fe80::1%eth0`, does not count. `name` must not contain a NUL character.
bool isIpLiteral(const std::string& name) {
    if (name.empty()) return false;
    ASN1_OCTET_STRING* ip = a2i_IPADDRESS(name.c_str());
    if (!ip) {
        ERR_clear_error();
        return false;
    }
    ASN1_OCTET_STRING_free(ip);
    return true;
}

/// Selects, as OpenSSL's ALPN select callback, the first protocol of the server's list that the client's offer `in`
/// contains, pointing `out` into `in`. With no match it returns `SSL_TLSEXT_ERR_NOACK` if the `TlsServerConfig`
/// that `arg` points to has `alpnNoAck`, else `SSL_TLSEXT_ERR_ALERT_FATAL`. An entry that runs past the end of the
/// offer is not matched. OpenSSL does not call this for a client that offers nothing.
int alpnSelect(SSL* /*ssl*/, const unsigned char** out, unsigned char* outlen,
               const unsigned char* in, unsigned int inlen, void* arg) {
    auto* cfg = static_cast<TlsServerConfig*>(arg);
    const std::string& srv = cfg->alpnWire;
    for (size_t i = 0; i < srv.size();) {
        size_t sl = static_cast<unsigned char>(srv[i]);
        const char* sp = srv.data() + i + 1;
        for (unsigned int j = 0; j < inlen;) {
            unsigned int cl = in[j];
            if (j + 1 + cl > inlen) break;   // malformed offer
            if (cl == sl && std::memcmp(in + j + 1, sp, sl) == 0) {
                *out = in + j + 1;
                *outlen = static_cast<unsigned char>(cl);
                return SSL_TLSEXT_ERR_OK;
            }
            j += 1 + cl;
        }
        i += 1 + sl;
    }
    if (cfg->alpnNoAck) return SSL_TLSEXT_ERR_NOACK;
    return SSL_TLSEXT_ERR_ALERT_FATAL;   // no_application_protocol (as Node)
}

/// The TLS 1.2 cipher suites a server accepts with `TlsServerMode::h2Ciphers`: ECDHE key exchange with AEAD ciphers.
/// `SSL_CTX_set_cipher_list` does not affect TLS 1.3 suites.
const char* const kH2Tls12Ciphers =
    "ECDHE-ECDSA-AES128-GCM-SHA256:ECDHE-RSA-AES128-GCM-SHA256:"
    "ECDHE-ECDSA-AES256-GCM-SHA384:ECDHE-RSA-AES256-GCM-SHA384:"
    "ECDHE-ECDSA-CHACHA20-POLY1305:ECDHE-RSA-CHACHA20-POLY1305";

} // namespace

// ---------------------------------------------------------------------------

void ensureTlsInit() {
    static bool done = false;   // eco thread only, unsynchronised
    if (done) return;
    done = true;
    (void)OPENSSL_init_ssl(OPENSSL_INIT_NO_ATEXIT | OPENSSL_INIT_LOAD_SSL_STRINGS |
                               OPENSSL_INIT_LOAD_CRYPTO_STRINGS,
                           nullptr);
    (void)IoReactor::instance();   // exists before the quiesce can be asked for
    std::atexit(&tlsQuiesce);
}

std::string tlsErrorCode(unsigned long e) {
    const char* reason = e != 0 ? ERR_reason_error_string(e) : nullptr;
    if (!reason || !*reason) return "ERR_SSL_UNKNOWN";
    std::string code = "ERR_SSL_";
    for (const char* p = reason; *p; ++p) {
        unsigned char ch = static_cast<unsigned char>(*p);
        code.push_back(ch == ' ' ? '_' : static_cast<char>(std::toupper(ch)));
    }
    return code;
}

std::string tlsErrorMessage(unsigned long e) {
    if (e == 0) return "unknown TLS error";
    char buf[256];
    ERR_error_string_n(e, buf, sizeof(buf));
    return std::string(buf);
}

std::string tlsVerifyCode(long v) {
    switch (v) {
    case X509_V_ERR_CERT_HAS_EXPIRED: return "CERT_HAS_EXPIRED";
    case X509_V_ERR_CERT_NOT_YET_VALID: return "CERT_NOT_YET_VALID";
    case X509_V_ERR_DEPTH_ZERO_SELF_SIGNED_CERT: return "DEPTH_ZERO_SELF_SIGNED_CERT";
    case X509_V_ERR_SELF_SIGNED_CERT_IN_CHAIN: return "SELF_SIGNED_CERT_IN_CHAIN";
    case X509_V_ERR_UNABLE_TO_GET_ISSUER_CERT_LOCALLY: return "UNABLE_TO_GET_ISSUER_CERT_LOCALLY";
    case X509_V_ERR_UNABLE_TO_VERIFY_LEAF_SIGNATURE: return "UNABLE_TO_VERIFY_LEAF_SIGNATURE";
    case X509_V_ERR_CERT_REVOKED: return "CERT_REVOKED";
    case X509_V_ERR_HOSTNAME_MISMATCH:
    case X509_V_ERR_IP_ADDRESS_MISMATCH: return "ERR_TLS_CERT_ALTNAME_INVALID";
    default: return "CERT_VERIFY_FAILED";
    }
}

TlsError tlsTakeError(const char* what) {
    unsigned long e = ERR_get_error();
    TlsError err;
    err.code = tlsErrorCode(e);
    err.message = std::string(what) + ": " + tlsErrorMessage(e);
    ERR_clear_error();
    return err;
}

std::shared_ptr<TlsClientConfig> buildTlsClientConfig(int64_t mode, const std::string& pem,
                                                      const std::string& serverName,
                                                      const std::vector<std::string>& alpn,
                                                      TlsError& err) {
    ERR_clear_error();
    auto cfg = std::make_shared<TlsClientConfig>();
    if (!alpnWire(alpn, cfg->alpnWire, err)) return nullptr;
    cfg->serverName = serverName;
    cfg->ipLiteral = isIpLiteral(serverName);
    cfg->verify = mode != 2;
    switch (mode) {
    case 1:
        cfg->ctx = makeTrustedContext(pem, err);
        break;
    case 2: {
        std::lock_guard<std::mutex> lk(cacheMutex());
        if (!cachedNoVerify()) cachedNoVerify() = makeNoVerifyContext(err);
        cfg->ctx = cachedNoVerify();
        break;
    }
    default: {
        // A failed build leaves the cache empty, so the next call tries again.
        std::lock_guard<std::mutex> lk(cacheMutex());
        if (!cachedSystem()) cachedSystem() = makeSystemContext(err);
        cfg->ctx = cachedSystem();
        break;
    }
    }
    if (!cfg->ctx) return nullptr;
    return cfg;
}

std::shared_ptr<TlsServerConfig> buildTlsServerConfig(const std::string& certificateChain,
                                                      const std::string& privateKey,
                                                      const std::vector<std::string>& alpn,
                                                      TlsError& err, TlsServerMode mode) {
    ERR_clear_error();
    auto cfg = std::make_shared<TlsServerConfig>();
    if (!alpnWire(alpn, cfg->alpnWire, err)) return nullptr;
    cfg->alpnNoAck = mode.alpnNoAck;
    SSL_CTX* ctx = SSL_CTX_new(TLS_server_method());
    if (!ctx) {
        err = tlsTakeError("SSL_CTX_new");
        return nullptr;
    }
    cfg->ctx = own(ctx);
    commonOptions(ctx);
    if (mode.h2Ciphers && SSL_CTX_set_cipher_list(ctx, kH2Tls12Ciphers) != 1) {
        err = tlsTakeError("ciphers");
        return nullptr;
    }
    (void)SSL_CTX_set_num_tickets(ctx, 0);   // TLS 1.3 only: TLS 1.2 tickets are still sent

    BIO* bio = BIO_new_mem_buf(certificateChain.data(), static_cast<int>(certificateChain.size()));
    if (!bio) {
        err = tlsTakeError("certificateChain");
        return nullptr;
    }
    // The null callbacks below select OpenSSL's own, which asks for a pass phrase if a PEM block is encrypted. It uses
    // the terminal, or standard input if there is none.
    X509* leaf = PEM_read_bio_X509_AUX(bio, nullptr, nullptr, nullptr);
    if (!leaf) {
        BIO_free(bio);
        err = tlsTakeError("certificateChain");
        return nullptr;
    }
    int ok = SSL_CTX_use_certificate(ctx, leaf);
    X509_free(leaf);
    if (ok != 1) {
        BIO_free(bio);
        err = tlsTakeError("certificateChain");
        return nullptr;
    }
    for (;;) {
        X509* ca = PEM_read_bio_X509(bio, nullptr, nullptr, nullptr);
        if (!ca) break;
        if (SSL_CTX_add0_chain_cert(ctx, ca) != 1) {   // takes ownership on success
            X509_free(ca);
            BIO_free(bio);
            err = tlsTakeError("certificateChain");
            return nullptr;
        }
    }
    BIO_free(bio);
    ERR_clear_error();   // "no start line" at the end of the text, or the error of a block that cannot be read

    BIO* kbio = BIO_new_mem_buf(privateKey.data(), static_cast<int>(privateKey.size()));
    if (!kbio) {
        err = tlsTakeError("privateKey");
        return nullptr;
    }
    EVP_PKEY* key = PEM_read_bio_PrivateKey(kbio, nullptr, nullptr, nullptr);
    BIO_free(kbio);
    if (!key) {
        err = tlsTakeError("privateKey");
        return nullptr;
    }
    ok = SSL_CTX_use_PrivateKey(ctx, key);
    EVP_PKEY_free(key);
    if (ok != 1 || SSL_CTX_check_private_key(ctx) != 1) {
        err = tlsTakeError("privateKey");
        return nullptr;
    }
    if (!cfg->alpnWire.empty()) SSL_CTX_set_alpn_select_cb(ctx, &alpnSelect, cfg.get());
    return cfg;
}

} // namespace Eco::System

#else // _WIN32: no OpenSSL, so only ensureTlsInit exists, as a no-op

namespace Eco::System {

void ensureTlsInit() {}

} // namespace Eco::System

#endif
