// A server that cannot look up its host name may have been given a name that does not exist, or may have met a resolver
// that is failing for the moment, a lack of memory or some other system error. A program needs the error code to tell
// these apart. If `HttpSrv::listenOn` reported every failed lookup as "ENOTFOUND", each of them would look like a wrong
// host name. The test here guards against that.
//
// This is the `http-server` area of `eco-system-core-test`. The test makes `listenOn` call stubs instead of
// `getaddrinfo`. Each stub fails at once with one fixed `EAI_` code, so no name is really looked up. The replacement is
// a test hook. Where `ECO_TEST_HOOKS` is 0, the test prints that it is skipped and checks nothing. The binary is not
// built on Windows.
//
// What the test establishes, for the host "some.host":
//
//   * `EAI_NONAME` gives the code "ENOTFOUND", `EAI_AGAIN` gives "EAI_AGAIN" and `EAI_MEMORY` gives "ENOMEM". The
//     message of each is "getaddrinfo CODE some.host".
//   * `EAI_SYSTEM` with errno set to `ECONNREFUSED` gives the code "ECONNREFUSED".
//   * Each stub was called exactly once.
//
// Among what is not tested in this file: the message for `EAI_SYSTEM`, the other `EAI_` codes, the remaining fields of
// the `ListenResult`, and a lookup that succeeds. EcoSystemCoreTest.cpp tests `gaiCode`, which `listenOn` uses to
// choose the code of a failed lookup, with more `EAI_` codes, and a `listenOn` that succeeds for 127.0.0.1. It also
// tests the bytes of a response and the HTTP/1.1 protocol.

#include "EcoSystemCoreTest.hpp"

#include "eco-system/HttpServer/HttpServerService.hpp"

#include <cerrno>
#include <cstdio>
#include <string>

#if !defined(_WIN32)
#include <netdb.h>
#endif

namespace {

#if ECO_TEST_HOOKS && !defined(_WIN32)

namespace HS = Eco::System::HttpSrv;

/// The number of stub resolver calls since `listenWith` last reset it. It needs no lock, because `listenOn` calls the
/// resolver on the thread that called `listenOn`.
int gStubCalls = 0;

/// Fails as a resolver that is unavailable for the moment.
int stubAgain(const char*, const char*, const addrinfo*, addrinfo**) { ++gStubCalls; return EAI_AGAIN; }
/// Fails as a resolver that ran out of memory.
int stubMemory(const char*, const char*, const addrinfo*, addrinfo**) { ++gStubCalls; return EAI_MEMORY; }
/// Fails with a system error, leaving `ECONNREFUSED` in errno as the reason.
int stubSystem(const char*, const char*, const addrinfo*, addrinfo**) {
    ++gStubCalls;
    errno = ECONNREFUSED;
    return EAI_SYSTEM;
}
/// Fails as a resolver that was asked for a name that does not exist.
int stubNoName(const char*, const char*, const addrinfo*, addrinfo**) { ++gStubCalls; return EAI_NONAME; }

/// What one call of `listenOn` with a stub resolver did.
struct Seen {
    bool called;  ///< Whether the stub was called exactly once.
    std::string code;
    std::string message;
};

/// Calls `listenOn` for "some.host" with `fn` as the resolver, then puts the previous resolver back. `fn` must be
/// one of the stubs that fail: a socket that `listenOn` opened would not be closed.
Seen listenWith(HS::GetaddrinfoFn fn) {
    gStubCalls = 0;
    HS::GetaddrinfoFn prev = HS::setListenResolverForTest(fn);
    HS::ListenResult r = HS::listenOn("some.host", 0);
    HS::setListenResolverForTest(prev);
    return Seen{gStubCalls == 1, r.code, r.message};
}

/// Checks that `listenOn` gives each of four lookup failures its own error code, and three of them their full message.
void testListenGaiCodes() {
    std::printf("http-server/listen-on-getaddrinfo-error-codes\n");
    Seen again = listenWith(stubAgain);
    Seen memory = listenWith(stubMemory);
    Seen system = listenWith(stubSystem);
    Seen noName = listenWith(stubNoName);
    // Without this, a result could come from the real resolver.
    CHECK_MSG(again.called && memory.called && system.called && noName.called, "a stub resolver was not called");
    CHECK_MSG(noName.code == "ENOTFOUND", "EAI_NONAME gave " + noName.code);
    CHECK_MSG(noName.message == "getaddrinfo ENOTFOUND some.host", "EAI_NONAME message: " + noName.message);

    CHECK_MSG(again.code == "EAI_AGAIN" && again.message == "getaddrinfo EAI_AGAIN some.host",
              "EAI_AGAIN -> " + again.code + " (" + again.message + ")");
    CHECK_MSG(memory.code == "ENOMEM" && memory.message == "getaddrinfo ENOMEM some.host",
              "EAI_MEMORY -> " + memory.code + " (" + memory.message + ")");
    CHECK_MSG(system.code == "ECONNREFUSED", "EAI_SYSTEM/ECONNREFUSED -> " + system.code);
}

#else

/// Prints that the test is skipped, and checks nothing.
void testListenGaiCodes() {
    std::printf("http-server/listen-on-getaddrinfo-error-codes skipped: no test hooks in this build\n");
}

#endif

}  // namespace

void runHttpServerTests() {
    testListenGaiCodes();
}

// This area has no child scenarios.
void registerHttpServerScenarios() {}
