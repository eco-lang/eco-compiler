#pragma once
//===- TestServerConfig.hpp - the HTTP test server's URLs, for E2E tests --===//
//
// The E2E suites that talk to the in-process TestHttpServer (elm-http,
// eco-kernel, eco-system; JIT runner and AOT runner) learn its ephemeral URLs
// from the ENVIRONMENT: prepare() publishes them in this process's
// environment, which every spawned test child inherits (SpawnedChildren.hpp,
// SYS_008), and each package's checked-in `TestServerConfig` module reads them
// at run time (System.environmentVariables).
//
// Nothing is written into the source tree and no source is touched, so a run
// recompiles nothing because of the server, and the test binaries of
// different build trees (build/, build-validate/) can run at the same time,
// each with its own server. (It replaces a generated TestServerConfig.elm with
// the ports baked in, written into the shared test/<pkg>/src/ and followed by
// bumping every source's mtime so the harness recompiled against it.)
//
//   ECO_TEST_HTTP_URL   http://127.0.0.1:<port>
//   ECO_TEST_HTTPS_URL  https://127.0.0.1:<httpsPort>
//   CURL_CA_BUNDLE      the system's CA roots plus the server's throwaway CA,
//                       so HTTPS verifies the peer
//
// CURL_CA_BUNDLE replaces the trusted roots, natively (curl) and in the JS
// Http.Stream kernel alike, and the compiles the harness spawns inherit it:
// Stage 1 downloads packages from package.elm-lang.org through that kernel.
// With the throwaway CA alone every package download failed ("0 network
// error"), so the bundle starts with the roots HTTPS would otherwise use.
//
// POSIX only: TestHttpServer.hpp is BSD-sockets + OpenSSL (the Windows
// runners skip the E2E suites).
//===----------------------------------------------------------------------===//

#if !defined(_WIN32)

#include "TestHttpServer.hpp"

#include <openssl/x509.h>

#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <string>
#include <unistd.h>
#include <vector>

namespace TestServerConfig {

// The PEM roots HTTPS uses when CURL_CA_BUNDLE is unset: a CURL_CA_BUNDLE or
// SSL_CERT_FILE already in the environment, OpenSSL's default file, else the
// usual distribution and Homebrew locations. "" if none is readable.
inline std::string systemCaRoots() {
    std::vector<std::string> candidates;
    if (const char* e = std::getenv("CURL_CA_BUNDLE")) candidates.push_back(e);
    if (const char* e = std::getenv(X509_get_default_cert_file_env())) candidates.push_back(e);
    candidates.push_back(X509_get_default_cert_file());
    for (const char* p : {"/etc/ssl/certs/ca-certificates.crt", "/etc/pki/tls/certs/ca-bundle.crt",
                          "/etc/ssl/cert.pem", "/opt/homebrew/etc/ca-certificates/cert.pem",
                          "/usr/local/etc/ca-certificates/cert.pem"}) {
        candidates.push_back(p);
    }
    for (const auto& path : candidates) {
        if (path.empty()) continue;
        std::ifstream in(path, std::ios::binary);
        std::string pem((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        if (pem.find("-----BEGIN CERTIFICATE-----") != std::string::npos) return pem;
    }
    return "";
}

// Writes the system roots followed by the server's CA at `certPath` to a new
// temp file and returns its path; `certPath` itself if there are no system
// roots or the file cannot be written.
inline std::string makeCaBundle(const std::string& certPath) {
    std::string roots = systemCaRoots();
    if (roots.empty()) return certPath;
    std::ifstream certIn(certPath, std::ios::binary);
    std::string cert((std::istreambuf_iterator<char>(certIn)), std::istreambuf_iterator<char>());
    char tmpl[] = "/tmp/eco-test-ca-bundle-XXXXXX";
    int fd = mkstemp(tmpl);
    if (fd < 0) return certPath;
    FILE* f = fdopen(fd, "wb");
    if (!f) {
        ::close(fd);
        return certPath;
    }
    std::string pem = roots + (roots.back() == '\n' ? "" : "\n") + cert;
    bool ok = std::fwrite(pem.data(), 1, pem.size(), f) == pem.size();
    ok = (std::fclose(f) == 0) && ok;
    return ok ? std::string(tmpl) : certPath;
}

// Starts the shared server singleton (once per process) and publishes its
// URLs in the environment the test children inherit.
inline void prepare() {
    auto& server = ElmHttpTestServer::TestHttpServer::instance();
    if (!server.certPath().empty()) {
        // Built once: a second call must not take the first bundle as the system roots.
        static const std::string bundle = makeCaBundle(server.certPath());
        setenv("CURL_CA_BUNDLE", bundle.c_str(), 1);
    }
    setenv("ECO_TEST_HTTP_URL", ("http://127.0.0.1:" + std::to_string(server.port())).c_str(), 1);
    setenv("ECO_TEST_HTTPS_URL", ("https://127.0.0.1:" + std::to_string(server.httpsPort())).c_str(), 1);
}

}  // namespace TestServerConfig

#endif  // !_WIN32
