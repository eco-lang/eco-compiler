// The TLS code has to cope with situations that a test of an ordinary successful connection may not reach: a
// certificate file that does not load beside a directory that does, a trust list with no certificate in it, a send that
// fails just before a receive does, and a connect whose Task is killed halfway. A mistake in one of them would show up
// as a rejected server, a misleading error code or a program that never ends. These tests cover those four cases, in
// the TLS area of eco-system-core-test.
//
// Two certificates in PEM text are the fixture: a test certificate authority (CA), and a leaf for `localhost` that it
// signed. Two of the tests run a *child scenario*, a function run in a fresh process of this binary (see
// `ChildScenario.hpp`). The certificate lookup needs one because the system-certificates context is built once per
// process, from the environment. The connect test runs in one too, which is killed if it has not ended after 60 s.
//
// What the tests establish:
//
//   * With `SSL_CERT_FILE` naming a missing file, and again with it naming a file that is not PEM, the
//     system-certificates context still finds the CA in the hashed directory that `SSL_CERT_DIR` names. A control run
//     with an empty `SSL_CERT_FILE` comes first, to show that the fixture and the lookup work.
//   * Building a trusted-certificates configuration fails with `ERR_SSL_NO_CERTIFICATES`, and a message that begins
//     "trusted certificates", for three texts: an empty one, one that is not PEM, and a certificate block whose
//     contents are not a certificate.
//   * After a send has failed with EPIPE inside a transport's `read`, and that `read` has failed too, the next `write`
//     reports EPIPE, not the error of the receive.
//   * A connect to a refused port fails its Task once. A connect killed just after its configuration job hands off to
//     the socket connect, and one killed before the finished job is drained, never resume their Task while the test
//     runs. After each connect, no configuration job, pending connect or hold (a claim that keeps the event loop from
//     ending for lack of work) is left.
//
// Nothing here runs on Windows. The send test runs only on Linux, because it depends on which errors an AF_UNIX socket
// gives there. The connect test needs a build with `ECO_TEST_HOOKS`.
//
// Among what is not tested: a completed handshake, so the lookup test shows that the CA is found, not that a server is
// accepted; server configurations; the error code of the refused connect; that a kill cancels the connect, rather than
// leaving it to be refused; and killing a connect that would succeed.

#include "EcoSystemCoreTest.hpp"

#include "platform/TestHooks.hpp"

#ifndef _WIN32
#include "eco-system/Core/SysWorkPool.hpp"
#include "eco-system/Socket/SocketEvents.hpp"
#include "eco-system/Socket/SocketTables.hpp"
#include "eco-system/Tls/Tls.hpp"
#include "eco-system/Tls/TlsContext.hpp"
#include "eco-system/Tls/TlsTransport.hpp"

#include <openssl/bio.h>
#include <openssl/pem.h>
#include <openssl/ssl.h>
#include <openssl/x509.h>
#include <openssl/x509_vfy.h>

#include <arpa/inet.h>
#include <cerrno>
#include <chrono>
#include <fcntl.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <thread>
#include <vector>
#include <sys/stat.h>
#include <unistd.h>
#endif

#include <cstdio>
#include <cstdlib>
#include <string>

namespace {

#ifndef _WIN32

using namespace Eco::System;

/// The self-signed certificate of the test CA, in PEM. It is a copy of `caPem` in
/// test/eco-system/src/TlsFixtures.elm.
const char* const kCaPem = R"(-----BEGIN CERTIFICATE-----
MIIBoTCCAUegAwIBAgIUTfp76fEYVXUrhc588JfbF+nX9wgwCgYIKoZIzj0EAwIw
HTEbMBkGA1UEAwwSZWNvLXN5c3RlbSB0ZXN0IENBMCAXDTI2MTAwNzIzNTU1N1oY
DzIxMjYwOTEzMjM1NTU3WjAdMRswGQYDVQQDDBJlY28tc3lzdGVtIHRlc3QgQ0Ew
WTATBgcqhkjOPQIBBggqhkjOPQMBBwNCAARwSJ3pjU/irAQ6NPeC+LYB0QMec7RJ
oCRLFAJQ07vNkg7cQW8Pm3SAdMfv1Va9NVjLLXV7NnA348wHXYeE2XB8o2MwYTAd
BgNVHQ4EFgQUOyZvUfYM0oX1urRNYnr4wQy8Lb4wHwYDVR0jBBgwFoAUOyZvUfYM
0oX1urRNYnr4wQy8Lb4wDwYDVR0TAQH/BAUwAwEB/zAOBgNVHQ8BAf8EBAMCAQYw
CgYIKoZIzj0EAwIDSAAwRQIhAM+vEoS9d/nwa7XauPgy8maHFmdjyTNxukhtMRNt
8uCRAiBcr2CnwsvIBIydLLCVXLyIbeFyxBfpnnEz0G/mswSneQ==
-----END CERTIFICATE-----
)";

/// The certificate for `localhost` and 127.0.0.1 that the test CA signed, in PEM. It is a copy of `serverCertPem` in
/// the same Elm module.
const char* const kLeafPem = R"(-----BEGIN CERTIFICATE-----
MIIByDCCAW6gAwIBAgIUBzpMJoPw+wvGAu8RiGTHuVT3pSYwCgYIKoZIzj0EAwIw
HTEbMBkGA1UEAwwSZWNvLXN5c3RlbSB0ZXN0IENBMCAXDTI2MTAwNzIzNTU1N1oY
DzIxMjYwOTEzMjM1NTU3WjAUMRIwEAYDVQQDDAlsb2NhbGhvc3QwWTATBgcqhkjO
PQIBBggqhkjOPQMBBwNCAAQIcLyEBdP+p630VfQnX95ZHcUrVR7QtoaSgZ4st8v9
EDZE1bEudPBndJbNqH+TwYd0BVCExvyDFTuGah3DKKlro4GSMIGPMAwGA1UdEwEB
/wQCMAAwDgYDVR0PAQH/BAQDAgWgMBMGA1UdJQQMMAoGCCsGAQUFBwMBMBoGA1Ud
EQQTMBGCCWxvY2FsaG9zdIcEfwAAATAdBgNVHQ4EFgQU8kQpATHt3N+DzbByEGmG
7Nl2Y2IwHwYDVR0jBBgwFoAUOyZvUfYM0oX1urRNYnr4wQy8Lb4wCgYIKoZIzj0E
AwIDSAAwRQIhANpsib3PIteKYCG79bbnxNom3MJMIMcTlOQsATYhqvBPAiBa+Wfu
eGp1s+BJr+jAywDQE+iiry+8B3RN41W82gY1xQ==
-----END CERTIFICATE-----
)";

/// Returns the first certificate in the PEM text `pem`, or null if there is none or the reading fails. The caller must
/// free it with `X509_free`. `pem` must not be null.
X509* parsePem(const char* pem) {
    BIO* bio = BIO_new_mem_buf(pem, -1);
    X509* x = bio ? PEM_read_bio_X509(bio, nullptr, nullptr, nullptr) : nullptr;
    if (bio) BIO_free(bio);
    return x;
}

/// Replaces the contents of the file `path` with `text`, creating it if needed, and returns whether that succeeded.
bool writeFile(const std::string& path, const std::string& text) {
    FILE* f = std::fopen(path.c_str(), "w");
    if (!f) return false;
    bool ok = std::fwrite(text.data(), 1, text.size(), f) == text.size();
    return std::fclose(f) == 0 && ok;
}

// ---- A certificate file that does not load, beside a directory that does ---------------------

/// Returns the scratch directory of the certificate lookup test: the value of `ECO_TLS04_ROOT` if that is set,
/// otherwise a name under /tmp made from this process's id. It does not create the directory.
std::string tls04Root() {
    const char* r = std::getenv("ECO_TLS04_ROOT");
    return r ? r : "/tmp/eco-tls04-" + std::to_string(::getpid());
}

/// Builds the system-certificates context (mode 0) from this process's `SSL_CERT_FILE` and `SSL_CERT_DIR`, and looks up
/// the issuer of the fixture leaf in its store. It is a child scenario.
///
/// Returns 0 if the issuer is found and 3 if the lookup finds none or fails. It returns 4 if the context cannot be
/// built, 5 if the leaf cannot be parsed and 6 if the lookup cannot be set up.
int scenarioTls04IssuerFound() {
    initCoreRuntime();
    ensureTlsInit();
    TlsError err;
    auto cfg = buildTlsClientConfig(0, "", "localhost", {}, err);
    if (!cfg) {
        std::fprintf(stderr, "TLS-04 child: buildTlsClientConfig failed: %s %s\n", err.code.c_str(),
                     err.message.c_str());
        return 4;
    }
    X509* leaf = parsePem(kLeafPem);
    if (!leaf) return 5;
    X509_STORE* store = SSL_CTX_get_cert_store(cfg->ctx.get());
    X509_STORE_CTX* sctx = X509_STORE_CTX_new();
    if (!store || !sctx || X509_STORE_CTX_init(sctx, store, leaf, nullptr) != 1) return 6;
    X509* issuer = nullptr;
    int rc = X509_STORE_CTX_get1_issuer(&issuer, sctx, leaf);
    std::printf("TLS-04 child: get1_issuer = %d\n", rc);
    if (issuer) X509_free(issuer);
    X509_STORE_CTX_free(sctx);
    X509_free(leaf);
    return rc == 1 ? 0 : 3;
}

/// Creates the files of the certificate lookup test in the scratch directory, and returns whether they were written.
///
/// It sets `dir` to a directory holding the CA under the name OpenSSL looks for, the hash of its subject followed by
/// `.0`, and `garbage` to a file that is not PEM. Both are set even on failure. Nothing removes the files afterwards.
bool tls04Fixture(std::string& dir, std::string& garbage) {
    const std::string root = tls04Root();
    dir = root + "/dir";
    garbage = root + "/garbage.pem";
    ::mkdir(root.c_str(), 0700);
    ::mkdir(dir.c_str(), 0700);
    X509* ca = parsePem(kCaPem);
    if (!ca) return false;
    char name[32];
    std::snprintf(name, sizeof name, "%08lx.0", X509_subject_name_hash(ca));
    X509_free(ca);
    return writeFile(dir + "/" + name, kCaPem) && writeFile(garbage, "not a certificate\n");
}

/// Checks that the test CA in `SSL_CERT_DIR` is found when `SSL_CERT_FILE` names a missing file, and when it names one
/// that is not PEM. If the control run, with an empty `SSL_CERT_FILE`, fails, the other two are not run.
void testTls04BadFileDisablesDir() {
    std::printf("tls/bad-ssl-cert-file-does-not-stop-a-good-ssl-cert-dir\n");
    std::string dir, garbage;
    CHECK(tls04Fixture(dir, garbage));
    const std::string root = tls04Root();

    // An empty `SSL_CERT_FILE` counts as unset.
    auto control = ChildScenario::runChildScenario(
        "tls/issuer-found", {{"ECO_TLS04_ROOT", root}, {"SSL_CERT_FILE", ""}, {"SSL_CERT_DIR", dir}}, 30000);
    CHECK_MSG(control.ok(), "control (SSL_CERT_DIR only): " + control.describe() + "; stderr: " + control.err);
    if (!control.ok()) return;

    auto missing = ChildScenario::runChildScenario(
        "tls/issuer-found",
        {{"ECO_TLS04_ROOT", root}, {"SSL_CERT_FILE", root + "/missing.pem"}, {"SSL_CERT_DIR", dir}}, 30000);
    auto bad = ChildScenario::runChildScenario(
        "tls/issuer-found", {{"ECO_TLS04_ROOT", root}, {"SSL_CERT_FILE", garbage}, {"SSL_CERT_DIR", dir}},
        30000);
    // The first two checks fail only for a run that ended with neither 0 nor 3, such as one whose setup failed. The
    // third is the one that requires the CA to be found.
    CHECK_MSG(missing.ok() || (missing.exited && missing.exitCode == 3), "missing file: " + missing.describe());
    CHECK_MSG(bad.ok() || (bad.exited && bad.exitCode == 3), "garbage file: " + bad.describe());
    CHECK_MSG(missing.ok() && bad.ok(), "TLS-04: missing SSL_CERT_FILE: " + missing.describe() +
                                            "; garbage SSL_CERT_FILE: " + bad.describe() +
                                            " (exit 3 = CA in SSL_CERT_DIR not found)");
}

// ---- Trusted certificates with no certificate -------------------------------------------------

/// Checks that a trusted-certificates configuration (mode 1) is refused with `ERR_SSL_NO_CERTIFICATES`, and not with
/// the PEM parser's own error, for each of three texts without a usable certificate.
void testTls05NoCertificatesCode() {
    std::printf("tls/trusted-certificates-with-no-certificate-gives-err-ssl-no-certificates\n");
    ensureTlsInit();
    for (const char* pem : {"", "not a certificate", "-----BEGIN CERTIFICATE-----\nAAAA\n-----END CERTIFICATE-----\n"}) {
        TlsError err;
        auto cfg = buildTlsClientConfig(1, pem, "localhost", {}, err);
        CHECK(!cfg);
        CHECK_MSG(err.code == "ERR_SSL_NO_CERTIFICATES" && err.message.rfind("trusted certificates", 0) == 0,
                  std::string("TLS-05: \"") + pem + "\" -> " + err.code + " (" + err.message + ")");
    }
}

// ---- A failed send followed by a failed receive ------------------------------------------------

#ifdef __linux__
/// Checks that a transport's `write` reports the EPIPE of an earlier failed send, although a `read` has failed since.
///
/// The transport runs over one end of an AF_UNIX socket pair whose send queue has been filled, so that its ClientHello
/// stays pending. That end is then shut down for writing, which makes the send at the start of `read` fail with EPIPE.
/// The other end is closed with the filler unread, which makes the receive that follows fail with ECONNRESET. The test
/// checks that `read` fails, but not with which error, which it only prints if the last check fails.
void testTls08SendErrorOverwritten() {
    std::printf("tls/failed-send-errno-is-what-the-next-write-reports\n");
    ensureTlsInit();
    int sv[2];
    CHECK(::socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, sv) == 0);
    for (int fd : sv) ::fcntl(fd, F_SETFL, ::fcntl(fd, F_GETFL) | O_NONBLOCK);
    char junk[4096] = {};
    size_t queued = 0;
    for (;;) {
        ssize_t n = ::send(sv[0], junk, sizeof junk, MSG_NOSIGNAL);
        if (n <= 0) break;
        queued += static_cast<size_t>(n);
    }
    CHECK(queued > 0);

    TlsError err;
    auto cfg = buildTlsClientConfig(2, "", "localhost", {}, err);
    CHECK(cfg != nullptr);
    if (!cfg) return;
    auto t = makeTlsClientFactory(cfg)(sv[0], false);
    CHECK(t != nullptr);
    if (!t) return;
    int hs = t->handshake();
    const bool pendingBefore = hs == 1 && t->wantWrite && t->hasPendingWrite();
    CHECK_MSG(pendingBefore, "handshake rc " + std::to_string(hs) + ", the ClientHello did not stay pending");

    ::shutdown(sv[0], SHUT_WR);   // makes the next send fail with EPIPE
    ::close(sv[1]);               // makes the next recv fail with ECONNRESET, as the filler is unread

    char buf[256];
    ssize_t r = t->read(buf, sizeof buf);
    const std::string afterRead = t->errCode;
    // A transport reports nothing pending once a send has failed. The ClientHello was pending before, and with the
    // write side shut down it cannot have been sent.
    const bool sendFailed = !t->hasPendingWrite();
    CHECK_MSG(sendFailed, "the send at the start of read did not fail");
    CHECK_MSG(r == -2, "read returned " + std::to_string(r));
    ssize_t w = t->write("x", 1);
    CHECK_MSG(w == -2, "write returned " + std::to_string(w));
    const std::string code = t->errCode;
    t.reset();
    ::close(sv[0]);

    if (!pendingBefore || !sendFailed || r != -2 || w != -2) return;   // already reported above
    CHECK_MSG(code == "EPIPE",
              "TLS-08: write after a failed send reports " + code + " (read left " + afterRead + "); expected EPIPE");
}
#endif

// ---- Connects that fail or are killed ---------------------------------------------------------

#if ECO_TEST_HOOKS
/// How each resumed connect Task ended, "ok" or "fail", in order. The connect scenario clears it
/// before part (a) and before part (b).
std::vector<std::string> g_tls10Resumed;

/// Records in `g_tls10Resumed` whether the Task in `args[0]` is a success or a failure, and returns `()`. It is the
/// function of the resume closure that the connect scenario passes to `tlsConnectBody`.
void* tls10ResumeEval(void* args[]) {
    HPointer task = dec(args[0]);
    auto* t = static_cast<Elm::Task*>(Allocator::instance().resolve(task));
    g_tls10Resumed.push_back(t->ctor == Elm::alloc::Task_Succeed ? "ok" : "fail");
    return reinterpret_cast<void*>(enc(alloc::unit()));
}

/// Returns a loopback TCP port that was free a moment ago, or 0 if one could not be obtained. The port was bound and
/// then released without listening, so a connect to it should be refused, but nothing reserves it.
int64_t tls10RefusedPort() {
    int fd = ::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0) return 0;
    sockaddr_in sa{};
    sa.sin_family = AF_INET;
    sa.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    socklen_t len = sizeof sa;
    int64_t port = 0;
    if (::bind(fd, reinterpret_cast<sockaddr*>(&sa), sizeof sa) == 0 &&
        ::getsockname(fd, reinterpret_cast<sockaddr*>(&sa), &len) == 0) {
        port = ntohs(sa.sin_port);
    }
    ::close(fd);
    return port;
}

/// Builds the argument of `tlsConnectBody` for a connect to 127.0.0.1 on `port` with server name `localhost`, no
/// certificate verification (mode 2), no timeout and no ALPN offer.
///
/// It allocates, so it may collect, and the caller must root the result before the next GC point.
HPointer tls10Payload(int64_t port) {
    HPointer addr = alloc::listNil(), name = alloc::listNil(), pem = alloc::listNil();
    HPointer target = alloc::listNil(), settings = alloc::listNil(), verification = alloc::listNil();
    HPointer tls = alloc::listNil();
    Elm::StackRootGuard g({&addr, &name, &pem, &target, &settings, &verification, &tls});
    addr = alloc::allocStringFromUTF8("127.0.0.1");
    name = alloc::allocStringFromUTF8("localhost");
    pem = alloc::allocStringFromUTF8("");
    target = alloc::tuple3(alloc::boxed(addr), alloc::unboxedInt(port), alloc::unboxedInt(0), 0x14);
    settings = alloc::tuple2(alloc::boxed(alloc::elmFalse()), alloc::unboxedInt(0), 0x4);
    verification = alloc::tuple2(alloc::unboxedInt(2), alloc::boxed(pem), 0x1);
    tls = alloc::tuple3(alloc::boxed(name), alloc::boxed(verification), alloc::boxed(alloc::listNil()), 0);
    return alloc::tuple3(alloc::boxed(target), alloc::boxed(settings), alloc::boxed(tls), 0);
}

/// Drains the worker pool and the socket events, about once a millisecond, until `done` returns true, and returns true.
/// Returns false if `ms` milliseconds have passed first. Draining runs Elm closures, so it is a GC point.
template <typename P>
bool tls10DrainUntil(P done, int ms) {
    auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(ms);
    for (;;) {
        poolDrain();
        socketEventsDrain();
        if (done()) return true;
        if (std::chrono::steady_clock::now() >= deadline) return false;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
}

/// Does what `tls10DrainUntil` does but drains only the worker pool. A connect that the reactor finishes meanwhile
/// keeps its entry in `pendingConnects`, because its event stays queued.
template <typename P>
bool tls10DrainOnlyPool(P done, int ms) {
    auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(ms);
    for (;;) {
        poolDrain();
        if (done()) return true;
        if (std::chrono::steady_clock::now() >= deadline) return false;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
}

/// Connects to a refused port in three ways, and returns 0 if every check passed, otherwise 1. It is a child scenario.
///
/// A connect has two steps under one resume token: a pool job that builds the TLS configuration, and the socket connect
/// that the job's hand-off starts. The scenario lets one connect run to its end, kills 20 just after the hand-off, and
/// kills 20 more before the job is drained. After each it waits until no configuration job and no pending connect is
/// left and the hold counts are back at their starting values.
int scenarioTls10NoStage2() {
    initCoreRuntime();
    ensureTlsInit();
    auto& sched = Scheduler::instance();
    const int64_t port = tls10RefusedPort();
    CHECK_MSG(port != 0, "TLS-10: no free loopback port");
    const size_t holds0 = sched.liveHoldCount();
    const int async0 = sched.pendingAsync();
    auto settled = [&] {
        return TlsTesting::inflightConnectCount() == 0 && socketTables().pendingConnects.empty() &&
               sched.liveHoldCount() == holds0 && sched.pendingAsync() == async0;
    };
    auto state = [&] {
        return "inflight=" + std::to_string(TlsTesting::inflightConnectCount()) +
               " pendingConnects=" + std::to_string(socketTables().pendingConnects.size()) +
               " holds=" + std::to_string(sched.liveHoldCount()) + "/" + std::to_string(holds0) +
               " pendingAsync=" + std::to_string(sched.pendingAsync()) + "/" + std::to_string(async0);
    };

    HPointer resume = alloc::allocClosureK(&tls10ResumeEval, 1, PK_Boxed);
    HPointer payload = tls10Payload(port);
    HPointer kill = alloc::listNil();
    Elm::StackRootGuard g({&resume, &payload, &kill});

    // (a) Not killed: the Task must fail, once.
    g_tls10Resumed.clear();
    kill = tlsConnectBody(payload, resume);
    CHECK_MSG(tls10DrainUntil([&] { return !g_tls10Resumed.empty() && settled(); }, 10000),
              "TLS-10 (a): the connect did not complete cleanly: " + state());
    CHECK_MSG(g_tls10Resumed.size() == 1 && g_tls10Resumed[0] == "fail",
              "TLS-10 (a): resumed " + std::to_string(g_tls10Resumed.size()) + " times, want one failure");

    // (b) Killed between the hand-off and the socket connect's result. Only the pool is drained first, so the result
    // cannot reach the Task before the kill.
    const int n = 20;
    g_tls10Resumed.clear();
    for (int i = 0; i < n; ++i) {
        kill = tlsConnectBody(payload, resume);
        bool handedOff = tls10DrainOnlyPool([&] { return TlsTesting::inflightConnectCount() == 0; }, 10000);
        CHECK_MSG(handedOff, "TLS-10 (b): the configuration job was not drained: " + state());
        CHECK_MSG(socketTables().pendingConnects.size() == 1,
                  "TLS-10 (b): the hand-off did not start the connect at once: " + state());
        (void)Scheduler::callClosure1(kill, alloc::unit());
        CHECK_MSG(tls10DrainUntil(settled, 5000), "TLS-10 (b): a kill after the hand-off left " + state());
    }
    CHECK_MSG(g_tls10Resumed.empty(), "TLS-10 (b): a killed connect Task was resumed");

    // (c) Killed at once. The job may be queued, running or finished, but its result has not been drained.
    for (int i = 0; i < n; ++i) {
        kill = tlsConnectBody(payload, resume);
        (void)Scheduler::callClosure1(kill, alloc::unit());
        CHECK_MSG(tls10DrainUntil(settled, 5000), "TLS-10 (c): a kill during the configuration job left " + state());
    }
    CHECK_MSG(g_tls10Resumed.empty(), "TLS-10 (c): a killed connect Task was resumed");
    std::printf("TLS-10 child: %s\n", state().c_str());
    return CoreTest::g_failures == 0 ? 0 : 1;
}

/// Checks that the connect scenario passes in a child process.
void testTls10NoStage2Entries() {
    std::printf("tls/killed-connect-leaves-no-pending-entry-connect-or-hold\n");
    auto r = ChildScenario::runChildScenario("tls/connect-no-stage-2", {}, 60000);
    CHECK_MSG(r.ok(), "TLS-10: " + r.describe() + "; stdout: " + r.out + "; stderr: " + r.err);
}
#endif

#endif  // !_WIN32

}  // namespace

void runTlsTests() {
#ifndef _WIN32
    testTls04BadFileDisablesDir();
    testTls05NoCertificatesCode();
#ifdef __linux__
    testTls08SendErrorOverwritten();
#endif
#if ECO_TEST_HOOKS
    testTls10NoStage2Entries();
#endif
#endif
}

void registerTlsScenarios() {
#ifndef _WIN32
    ChildScenario::add("tls/issuer-found", scenarioTls04IssuerFound);
#if ECO_TEST_HOOKS
    ChildScenario::add("tls/connect-no-stage-2", scenarioTls10NoStage2);
#endif
#endif
}
