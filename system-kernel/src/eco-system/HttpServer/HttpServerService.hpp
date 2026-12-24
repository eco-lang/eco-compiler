//===- HttpServerService.hpp - Listening and wire format of Http.Server ---===//
//
// Most of the HTTP server works on Elm values or runs inside the event loop. This component holds two parts that need
// neither: opening the listening socket, and writing a response as the bytes of an HTTP/1.1 message.
//
// Opening a socket involves a host name lookup, which can block, so `listenOn` is meant for a worker thread. That
// decides how it reports failure. The usual message for a system error contains the C library's text for the errno,
// and `strerror`, which supplies that text, is not safe to call on a worker. `listenOn` therefore returns the errno
// and the other parts of the message, and whoever receives the `ListenResult` puts the message together on the eco
// thread, the one that runs Elm code. Other failures come with their message complete. Error codes and messages
// follow the style of Node's `http` module.
//
// A `ResponseData` supplies the status, the headers and the body of a response, but not the framing, which is how the
// client finds where the response ends and whether to expect the connection to stay open. `serializeH1` writes the
// framing headers itself and drops any found in the response. `headersAskClose` tells whether a response's headers ask
// for the connection to be closed, so that the caller can take the request into account. A `ResponseData` is not tied
// to HTTP/1.1, but the functions here write no other version.
//
// On Windows the implementation is a stub. `listenOn` always fails with the code "ENOTSUP", `statusReason` returns
// "unknown", `serializeH1` returns an empty string, and `headersAskClose` returns false.
//
//===----------------------------------------------------------------------===//

#ifndef ECO_SYSTEM_HTTP_SERVER_HTTP_SERVER_SERVICE_HPP
#define ECO_SYSTEM_HTTP_SERVER_HTTP_SERVER_SERVICE_HPP

#include "platform/TestHooks.hpp"

#include <cstdint>
#include <string>
#include <utility>
#include <vector>

struct addrinfo;

namespace Eco::System::HttpSrv {

/// The outcome of `listenOn`: a listening socket, or the reason there is none.
///
/// On success `fd` is the socket and `code` is empty. On failure `fd` is -1 and `code` is the error's name, such as
/// "EADDRINUSE", "ENOTFOUND" or "ERR_SOCKET_BAD_PORT". The message then takes one of two forms. If `sysErr` is 0 it is
/// `message`. Otherwise `message` is empty, and the receiver builds the text "syscall CODE: strerror where", for
/// example "listen EADDRINUSE: Address already in use 127.0.0.1:8080", on the eco thread.
///
/// `fd` is a plain descriptor that nothing here closes. The receiver must close it or hand it on, and a copy of the
/// record refers to the same socket.
struct ListenResult {
    int fd = -1;
    /// The port bound, or the one asked for if the bound address cannot be read. 0 on failure.
    int64_t boundPort = 0;
    std::string boundAddress;   ///< The bound address as text. Empty on failure, or if it cannot be read.
    std::string code;
    std::string message;     ///< The whole message of a failure whose `sysErr` is 0. Empty otherwise.
    int sysErr = 0;          ///< The errno when no address could be listened on. 0 for success and any other failure.
    std::string syscall;     ///< With `sysErr`: "socket", or "listen", which also stands for a failed bind.
    std::string where;       ///< With `sysErr`: the `host:port` asked for, with "localhost" for an empty host.
};


/// An HTTP response before any version of the protocol frames it. Nothing in it need be valid: the status may be out of
/// range, and a header may be one that `serializeH1` does not send.
struct ResponseData {
    int64_t status = 200;
    /// The name and value of each header line, in order. A name may repeat.
    std::vector<std::pair<std::string, std::string>> headers;
    std::string body;
};

/// What `serializeH1` must know about the request and the connection, besides the response itself.
struct H1Options {
    bool isHead = false;      ///< The request was HEAD, so the body is left out.
    /// Whether the response announces that the connection stays open, rather than that it closes.
    bool keepAlive = false;
};

/// Opens a TCP socket listening on `host` and `port`, and returns it non-blocking and close-on-exec. `host` is a name
/// or an address, and an empty `host` means a wildcard address. Port 0 lets the system pick a free port.
///
/// `host` may resolve to several addresses. They are tried one at a time, IPv4 before the rest, and the socket listens
/// on the first that works, and on no other. So an address that is in use is passed over if a later one is free.
/// With an empty `host`, 0.0.0.0 is tried first, and a socket on it takes IPv4 connections only.
///
/// The failures are:
///
/// - A port outside 0 to 65535 gives "ERR_SOCKET_BAD_PORT".
/// - A failed lookup gives the code that `gaiCode` returns for it, such as "ENOTFOUND" for a name that does not exist,
///   and the message "getaddrinfo CODE host".
/// - If no address works, the code is the name of the errno from the last one tried, and `sysErr` is set. The errors of
///   the others are lost. If the lookup gave no address at all, the errno is EADDRNOTAVAIL.
///
/// It blocks while the name is looked up. It touches no Elm heap and does not call `strerror`, so it may run on a
/// worker thread.
ListenResult listenOn(const std::string& host, int64_t port);

#if ECO_TEST_HOOKS && !defined(_WIN32)
/// A function that stands in for `::getaddrinfo` in a test, with the same signature.
///
/// `listenOn` calls it directly, on the thread that called `listenOn`, once for each call whose port is in range.
/// `node` is null for an empty host. On success it must return 0 and set `*res` to a list that `::freeaddrinfo` can
/// free. On failure it returns an `EAI_` code, need not set `*res`, and for `EAI_SYSTEM` must leave the reason in
/// errno.
using GetaddrinfoFn = int (*)(const char* node, const char* service, const struct addrinfo* hints,
                              struct addrinfo** res);
/// Makes later calls of `listenOn`, on any thread, resolve names with `fn`, and returns the resolver it replaces. A
/// null `fn` restores `::getaddrinfo`. A test uses it to produce lookup failures and check the error code of each.
/// It may be called from any thread, but a `listenOn` running at the same time may use either resolver.
GetaddrinfoFn setListenResolverForTest(GetaddrinfoFn fn);
#endif

/// Returns the reason phrase for `status`, such as "Not Found" for 404, or "unknown" for a status that has none here.
/// The string is static and must not be freed.
const char* statusReason(int64_t status);

/// Returns the bytes of the complete HTTP/1.1 response that answers a request with `r`, framed as `o` says.
///
/// - A status below 200 or above 999 is sent as 500. The 1xx statuses are among these because none of them can be a
///   final response.
/// - The headers of `r` are written in order, without any whose name is empty, or whose name or value contains a CR, LF
///   or NUL, which could break the header block. They are dropped silently. Names are not checked further.
/// - Headers named Content-Length, Connection or Transfer-Encoding, in any case, are dropped too. The function writes a
///   Content-Length for the body, unless the status is 204 or 304, and as the last header a Connection of "keep-alive"
///   or "close", as `o.keepAlive` says.
/// - A Date header with the current time is added unless one of the headers written is a Date.
/// - The body is left out for status 204 or 304, and when `o.isHead` is set. A Content-Length written for a HEAD
///   request still gives the size of the body in `r`.
std::string serializeH1(const ResponseData& r, const H1Options& o);

/// Returns whether any header in `headers` named Connection has "close" among the comma-separated items of its value.
/// Case is ignored in both, and so are spaces and tabs around an item.
bool headersAskClose(const std::vector<std::pair<std::string, std::string>>& headers);

} // namespace Eco::System::HttpSrv

#endif // ECO_SYSTEM_HTTP_SERVER_HTTP_SERVER_SERVICE_HPP
