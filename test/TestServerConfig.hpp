#pragma once
//===- TestServerConfig.hpp - tells test programs where the HTTP server is --===//
//
// `TestHttpServer` is an HTTP server for test programs to make requests to. It runs in the test runner, on ports that
// the operating system chooses, and the programs run in processes of their own. This header tells the programs where it
// is.
//
// `prepare` starts the server and sets three variables in the runner's own environment, which processes started
// afterwards inherit:
//   ECO_TEST_HTTP_URL   http://127.0.0.1:<port>
//   ECO_TEST_HTTPS_URL  https://127.0.0.1:<port>
//   CURL_CA_BUNDLE      a PEM file of the certificates to trust, so that a client can verify the HTTPS server
// An Elm test program that needs the URLs reads them when it runs, through the `TestServerConfig` module beside it. So
// the ports appear in no source file, a new port makes no compiled program out of date, and test runners that run at
// the same time each have a server of their own.
//
// The server signs its own certificate, so a client must be told to trust it. eco's JavaScript HTTP client trusts
// only the certificates in the file that `CURL_CA_BUNDLE` names, if it can read that file. The variable also reaches
// the compiler that the runner starts, which may run on that client and have to download packages from a public HTTPS
// server. The file is therefore meant to hold the system's roots as well as the server's certificate. Most of this
// header is about making that file.
//
// On Windows, where `TestHttpServer` is not available, this header declares nothing.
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

/// Returns the contents of the first file of trusted root certificates it finds, or an empty string if it finds none.
///
/// It looks at the file `CURL_CA_BUNDLE` names, the file named by the variable OpenSSL reads for the same purpose
/// (`SSL_CERT_FILE`), OpenSSL's built-in default file, and then a list of places where Linux distributions and Homebrew
/// keep one. A file counts if it can be read and contains the first line of a PEM certificate. Directories of
/// certificates are not searched.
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

/// Writes the roots from `systemCaRoots`, followed by the certificate in the file `certPath`, to a new file under /tmp,
/// and returns the new file's path.
///
/// Returns `certPath` itself if there are no roots or the new file cannot be written. The system's roots are then not
/// added. A `certPath` that cannot be read is not reported: the new file then holds only the roots. Nothing deletes the
/// new file.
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

/// Starts this process's `TestHttpServer`, if it is not running yet, and sets the three variables that the file comment
/// lists, replacing any values they had. Starting the server also sets `ECO_TEST_PROXY_URL`.
///
/// It must be called before the processes that need the variables are started, and no other thread may be using the
/// environment during the call. Calling it again sets the same values. The variables stay set afterwards.
///
/// If the server could not set up TLS, `CURL_CA_BUNDLE` is left as it was and `ECO_TEST_HTTPS_URL` has port 0.
inline void prepare() {
    auto& server = ElmHttpTestServer::TestHttpServer::instance();
    if (!server.certPath().empty()) {
        // Built once, because `systemCaRoots` reads `CURL_CA_BUNDLE`: a second build would take the first bundle as the
        // system's roots.
        static const std::string bundle = makeCaBundle(server.certPath());
        setenv("CURL_CA_BUNDLE", bundle.c_str(), 1);
    }
    setenv("ECO_TEST_HTTP_URL", ("http://127.0.0.1:" + std::to_string(server.port())).c_str(), 1);
    setenv("ECO_TEST_HTTPS_URL", ("https://127.0.0.1:" + std::to_string(server.httpsPort())).c_str(), 1);
}

}  // namespace TestServerConfig

#endif  // !_WIN32
