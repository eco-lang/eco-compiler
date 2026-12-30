//===- HttpServerServiceWin32.cpp - Windows stub of the HTTP server -------===//
//
// The HTTP server does not run on Windows, but the files that connect it to Elm are built there too, and they call
// functions of HttpServerService.hpp and Http1.hpp. This file gives them something to link against. It takes the place
// of HttpServerService.cpp, Http1.cpp and Http2.cpp, none of which is built on Windows.
//
// HttpServerService.hpp says what its functions do on Windows. Of the functions of Http1.hpp that are defined here,
// `nextResponseKey` does its full job, and these do less than the header promises:
//
//   * `makeHttp1Protocol` and `makeServerProtocol` return a null pointer. They register no connection.
//   * `http1ServerClosing` sets the closing flag and the deadline, and tells no connection.
//   * `http1Respond` drops the response and returns false, leaving `done` as it was.
//
// `validHostValue`, which Http1.hpp also declares, has no definition here, so a call to it does not link on Windows.
//
//===----------------------------------------------------------------------===//

#include "eco-system/HttpServer/Http1.hpp"
#include "eco-system/HttpServer/HttpServerService.hpp"

#include <atomic>

namespace Eco::System::HttpSrv {

ListenResult listenOn(const std::string& host, int64_t port) {
    ListenResult r;
    r.code = "ENOTSUP";
    r.message = "eco/system: Http.Server.listenOnHost is not supported on Windows yet (" + host +
                ":" + std::to_string(port) + ")";
    return r;
}

const char* statusReason(int64_t) { return "unknown"; }

std::string serializeH1(const ResponseData&, const H1Options&) { return std::string(); }

bool headersAskClose(const std::vector<std::pair<std::string, std::string>>&) { return false; }

std::unique_ptr<ConnProtocol> makeHttp1Protocol(Conn&, const std::shared_ptr<ServerReactorState>&) {
    return nullptr;
}

std::unique_ptr<ConnProtocol> makeServerProtocol(Conn&, const std::shared_ptr<ServerReactorState>&) {
    return nullptr;
}

void http1ServerClosing(const std::shared_ptr<ServerReactorState>& srv, int64_t deadline) {
    srv->closing = true;
    srv->closeDeadline = deadline;
}

bool http1Respond(const std::shared_ptr<Conn>&, int64_t, ResponseData, bool,
                  std::function<void(int)>&) {
    return false;
}

int64_t nextResponseKey() {
    static std::atomic<int64_t> next{1};
    return next.fetch_add(1);
}

} // namespace Eco::System::HttpSrv
