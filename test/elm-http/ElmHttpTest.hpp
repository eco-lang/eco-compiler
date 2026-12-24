#pragma once
// The end-to-end suite for `elm/http`. A request made by an Elm program passes through the Elm package, the C++ kernel
// behind it and the HTTP client of the runtime, and its outcome comes back as a message. A fault at any of these steps
// can lose a request, or misreport its result, in a program that still compiles and runs. Running whole programs
// against a server whose answers are known covers the steps together.
//
// The tests are the Elm programs in `src` beside this file. `ElmE2ETestBase.hpp` finds them, compiles them to MLIR,
// runs each in a child process through the JIT, and checks it against the `-- CHECK:` lines in its source. Most
// programs talk to the server of `TestHttpServer.hpp`, which runs in the parent process, on loopback ports that the
// operating system chooses. They learn its URLs from environment variables, through the Elm module `TestServerConfig`
// in `src`.
//
// What the programs check:
// - GET, POST, PUT and DELETE requests arrive with the right method. A `Bytes` body that contains a NUL arrives
//   unchanged, with its content type. Of a JSON body, the content type and the text of its one value are checked. All
//   the part names of two multipart bodies arrive, and the contents of all but one part.
// - A request header reaches the server. A response header can be read from the response's metadata. For one response
//   with four headers, the `Dict` of the headers has the same entries after a few sequences of `Dict.insert` and
//   `Dict.remove` as one built by Elm code.
// - `expectString`, `expectJson`, `expectBytes` and `expectWhatever` each deliver a successful response, and so does
//   `Http.task` with a string resolver. A redirect is followed.
// - An HTTPS request succeeds when the server's certificate is among the trusted ones.
// - A 404, a refused connection and a timeout give `BadStatus 404`, `NetworkError` and `Timeout`. A malformed URL, a
//   URL with an unknown scheme, and three methods that are not HTTP tokens give `BadUrl` with the request's URL.
// - When the server states the size of a response, the last report of `Http.track` gives that size as both the bytes
//   received and the total. For a chunked response, at least one report gives the total as `Nothing`. No response is
//   delivered within 2.5 seconds of an `Http.cancel`.
// - Messages come back through `Cmd.map` and `Sub.map`.
//
// `HttpHeaderTest` and `HttpJsonBodyTest` make a header and a body but send nothing, and log a fixed `True`. They show
// only that such a program compiles and runs.
//
// Among what is not tested: that a certificate which is not trusted is refused; a response body that cannot be decoded;
// removals from the `Dict` of a response with more headers; progress while sending; file bodies; and `riskyRequest`.
// The cancellation test does not check that the request reached the server.
//
// On Windows the suite is empty, and on macOS `test/main.cpp` leaves it out, so it checks nothing on either.

#include "../ElmE2ETestBase.hpp"
#if !defined(_WIN32)
#include "../TestServerConfig.hpp"
#endif

#include <string>

namespace ElmHttpTest {

#if defined(_WIN32)
// The HTTP server that the other branch starts needs POSIX sockets and OpenSSL, so its header is not included here.

/// Does nothing. There is no HTTP server on Windows.
inline void prepareServer() {}

/// Creates a suite with no tests, of the same type as on other platforms, so that a caller needs no Windows case.
inline std::unique_ptr<ElmE2EBase::ElmE2EParallelTestSuite> buildElmHttpTestSuite() {
    // `buildTestSuite` is what leaves the suite empty: on Windows it looks in a directory that does not exist. The last
    // argument is only a prefix for test names.
    return ElmE2EBase::buildTestSuite("elm-http", "Elm Http E2E (skipped on Windows)",
                                       "win-skipped-elm-http/");
}
}  // namespace ElmHttpTest
#else

/// Starts the HTTP server that this process's end-to-end suites share, if it is not running yet, and sets environment
/// variables as `TestServerConfig::prepare` describes. Test children inherit them.
///
/// It sets environment variables, so no other thread may be using the environment during the call.
inline void prepareServer() {
    TestServerConfig::prepare();
}

/// Creates the suite, with one test for each program in `src`, named `elm-http/<file>.elm`. Nothing is compiled or run
/// until the suite is.
///
/// Calls `prepareServer` first, whichever tests are later selected.
inline std::unique_ptr<ElmE2EBase::ElmE2EParallelTestSuite> buildElmHttpTestSuite() {
    prepareServer();
    // The Elm module `TestServerConfig` reads the server's URLs with `System.environmentVariables`, which is in
    // `eco/system`. The compiler is given that package from the source tree.
    std::string extraFlags =
        std::string(" --local-package eco/system=") + REPO_ROOT + "/system-kernel";
    return ElmE2EBase::buildTestSuite("elm-http", "Elm Http E2E", "elm-http/", extraFlags);
}

}  // namespace ElmHttpTest
#endif  // !_WIN32
