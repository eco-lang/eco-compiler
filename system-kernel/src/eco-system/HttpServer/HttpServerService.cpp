//===- HttpServerService.cpp - Listening and wire format of Http.Server ---===//
//
// The POSIX implementation of HttpServerService.hpp. Windows builds use HttpServerServiceWin32.cpp instead.
//
//===----------------------------------------------------------------------===//

#include "eco-system/HttpServer/HttpServerService.hpp"

#include "eco-system/Core/Core.hpp"        // errnoName
#include "eco-system/Core/SocketUtil.hpp"  // socketCloexec, SockAddr, sockaddrToInet

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cerrno>
#include <cstring>
#include <ctime>

#include <netdb.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <unistd.h>

namespace Eco::System::HttpSrv {

namespace {

/// Closes `fd`, calling close again for as long as it fails with EINTR. Does nothing if `fd` is negative. Other
/// errors are ignored.
void closeFd(int fd) {
    if (fd >= 0) {
        while (::close(fd) < 0 && errno == EINTR) {
        }
    }
}

/// Returns `host:port` as it appears in a listen error message. An empty `host` becomes "localhost", and one that
/// contains a ':' is put in brackets, as an IPv6 address, unless it already starts with one.
std::string authorityOf(const std::string& host, int64_t port) {
    std::string h = host.empty() ? std::string("localhost") : host;
    if (h.find(':') != std::string::npos && h.front() != '[') h = "[" + h + "]";
    return h + ":" + std::to_string(port);
}

/// Returns whether `a` equals `b` when the case of letters is ignored. `b` must not be null.
bool iequals(const std::string& a, const char* b) {
    size_t n = std::strlen(b);
    if (a.size() != n) return false;
    for (size_t i = 0; i < n; ++i) {
        if (std::tolower(static_cast<unsigned char>(a[i])) !=
            std::tolower(static_cast<unsigned char>(b[i])))
            return false;
    }
    return true;
}

/// Returns whether `s` contains a CR, LF or NUL, none of which may appear in a header line.
bool hasBadChar(const std::string& s) {
    for (char c : s) {
        if (c == '\r' || c == '\n' || c == '\0') return true;
    }
    return false;
}

/// Returns the current time in the form a Date header takes, such as "Wed, 07 Oct 2026 18:50:00 GMT".
std::string httpDate() {
    std::time_t t = std::time(nullptr);
    struct tm g;
    ::gmtime_r(&t, &g);
    char buf[64];
    std::strftime(buf, sizeof(buf), "%a, %d %b %Y %H:%M:%S GMT", &g);
    return buf;
}

} // namespace

// ---------------------------------------------------------------------------
// Responses
// ---------------------------------------------------------------------------

const char* statusReason(int64_t status) {
    switch (status) {
        case 100: return "Continue";
        case 101: return "Switching Protocols";
        case 102: return "Processing";
        case 103: return "Early Hints";
        case 200: return "OK";
        case 201: return "Created";
        case 202: return "Accepted";
        case 203: return "Non-Authoritative Information";
        case 204: return "No Content";
        case 205: return "Reset Content";
        case 206: return "Partial Content";
        case 207: return "Multi-Status";
        case 208: return "Already Reported";
        case 226: return "IM Used";
        case 300: return "Multiple Choices";
        case 301: return "Moved Permanently";
        case 302: return "Found";
        case 303: return "See Other";
        case 304: return "Not Modified";
        case 305: return "Use Proxy";
        case 307: return "Temporary Redirect";
        case 308: return "Permanent Redirect";
        case 400: return "Bad Request";
        case 401: return "Unauthorized";
        case 402: return "Payment Required";
        case 403: return "Forbidden";
        case 404: return "Not Found";
        case 405: return "Method Not Allowed";
        case 406: return "Not Acceptable";
        case 407: return "Proxy Authentication Required";
        case 408: return "Request Timeout";
        case 409: return "Conflict";
        case 410: return "Gone";
        case 411: return "Length Required";
        case 412: return "Precondition Failed";
        case 413: return "Payload Too Large";
        case 414: return "URI Too Long";
        case 415: return "Unsupported Media Type";
        case 416: return "Range Not Satisfiable";
        case 417: return "Expectation Failed";
        case 418: return "I'm a Teapot";
        case 421: return "Misdirected Request";
        case 422: return "Unprocessable Entity";
        case 423: return "Locked";
        case 424: return "Failed Dependency";
        case 425: return "Too Early";
        case 426: return "Upgrade Required";
        case 428: return "Precondition Required";
        case 429: return "Too Many Requests";
        case 431: return "Request Header Fields Too Large";
        case 451: return "Unavailable For Legal Reasons";
        case 500: return "Internal Server Error";
        case 501: return "Not Implemented";
        case 502: return "Bad Gateway";
        case 503: return "Service Unavailable";
        case 504: return "Gateway Timeout";
        case 505: return "HTTP Version Not Supported";
        case 506: return "Variant Also Negotiates";
        case 507: return "Insufficient Storage";
        case 508: return "Loop Detected";
        case 509: return "Bandwidth Limit Exceeded";
        case 510: return "Not Extended";
        case 511: return "Network Authentication Required";
        default: return "unknown";
    }
}

std::string serializeH1(const ResponseData& r, const H1Options& o) {
    int64_t status = (r.status < 200 || r.status > 999) ? 500 : r.status;
    bool noBody = status == 204 || status == 304;
    std::string out;
    out.reserve(256 + r.body.size());
    out += "HTTP/1.1 ";
    out += std::to_string(status);
    out += ' ';
    out += statusReason(status);
    out += "\r\n";
    bool hasDate = false;
    for (const auto& h : r.headers) {
        if (h.first.empty() || hasBadChar(h.first) || hasBadChar(h.second)) continue;
        if (iequals(h.first, "content-length") || iequals(h.first, "connection") ||
            iequals(h.first, "transfer-encoding"))
            continue;
        if (iequals(h.first, "date")) hasDate = true;
        out += h.first;
        out += ": ";
        out += h.second;
        out += "\r\n";
    }
    if (!hasDate) {
        out += "Date: ";
        out += httpDate();
        out += "\r\n";
    }
    if (!noBody) {
        out += "Content-Length: ";
        out += std::to_string(r.body.size());
        out += "\r\n";
    }
    out += o.keepAlive ? "Connection: keep-alive\r\n\r\n" : "Connection: close\r\n\r\n";
    if (!noBody && !o.isHead) out += r.body;
    return out;
}

bool headersAskClose(const std::vector<std::pair<std::string, std::string>>& headers) {
    for (const auto& h : headers) {
        if (!iequals(h.first, "connection")) continue;
        size_t i = 0;
        const std::string& v = h.second;
        while (i <= v.size()) {
            size_t j = v.find(',', i);
            if (j == std::string::npos) j = v.size();
            size_t a = i, b = j;
            while (a < b && (v[a] == ' ' || v[a] == '\t')) ++a;
            while (b > a && (v[b - 1] == ' ' || v[b - 1] == '\t')) --b;
            if (iequals(v.substr(a, b - a), "close")) return true;
            i = j + 1;
        }
    }
    return false;
}

// ---------------------------------------------------------------------------
// listenOn
// ---------------------------------------------------------------------------

#if ECO_TEST_HOOKS
namespace {
/// The resolver that `listenOn` calls, never null. It is atomic because `listenOn` may run on a worker thread while a
/// test replaces it.
std::atomic<GetaddrinfoFn> gListenResolver{&::getaddrinfo};
} // namespace

GetaddrinfoFn setListenResolverForTest(GetaddrinfoFn fn) {
    return gListenResolver.exchange(fn ? fn : &::getaddrinfo);
}
#endif

ListenResult listenOn(const std::string& host, int64_t port) {
    ListenResult res;
    std::string where = authorityOf(host, port);
    if (port < 0 || port > 65535) {
        res.code = "ERR_SOCKET_BAD_PORT";
        res.message = "Port should be >= 0 and < 65536. Received " + std::to_string(port) + ".";
        return res;
    }
    struct addrinfo hints;
    std::memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_flags = AI_PASSIVE;
    std::string service = std::to_string(port);
    struct addrinfo* list = nullptr;
#if ECO_TEST_HOOKS
    int gai = gListenResolver.load()(host.empty() ? nullptr : host.c_str(), service.c_str(), &hints, &list);
#else
    int gai = ::getaddrinfo(host.empty() ? nullptr : host.c_str(), service.c_str(), &hints, &list);
#endif
    int gaiErrno = errno;   // saved before another call can change it; gaiCode reads it for EAI_SYSTEM
    if (gai != 0) {
        res.code = ::Eco::System::gaiCode(gai, gaiErrno);
        res.message = "getaddrinfo " + res.code + " " + host;
        return res;
    }
    // Only one address is bound, and the resolver may list IPv6 first. IPv4 goes first so that "localhost" serves
    // clients that try 127.0.0.1, and an empty host serves IPv4 clients whatever the system's dual-stack setting.
    std::vector<struct addrinfo*> addrs;
    for (struct addrinfo* a = list; a; a = a->ai_next) addrs.push_back(a);
    std::stable_sort(addrs.begin(), addrs.end(), [](struct addrinfo* a, struct addrinfo* b) {
        return a->ai_family == AF_INET && b->ai_family != AF_INET;
    });

    int lastErr = 0;
    const char* lastSyscall = "listen";
    for (struct addrinfo* a : addrs) {
        int sockErr = 0;
        int fd = ::Eco::System::socketCloexec(a->ai_family, a->ai_socktype, a->ai_protocol,
                                              /*nonBlocking=*/true, &sockErr);
        if (fd < 0) {
            lastErr = sockErr;
            lastSyscall = "socket";
            continue;
        }
        int one = 1;
        (void)::setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
        if (::bind(fd, a->ai_addr, a->ai_addrlen) < 0) {
            lastErr = errno;
            lastSyscall = "listen";   // not "bind": the message follows Node's
            closeFd(fd);
            continue;
        }
        if (::listen(fd, 511) < 0) {
            lastErr = errno;
            lastSyscall = "listen";
            closeFd(fd);
            continue;
        }
        ::freeaddrinfo(list);
        res.fd = fd;
        res.boundPort = port;
        ::Eco::System::SockAddr bound;
        bound.len = sizeof(bound.ss);
        std::string text;
        int64_t p = 0;
        if (::getsockname(fd, bound.get(), &bound.len) == 0 &&
            ::Eco::System::sockaddrToInet(bound, text, p)) {
            res.boundPort = p;
            res.boundAddress = text;
        }
        return res;
    }
    ::freeaddrinfo(list);
    if (lastErr == 0) lastErr = EADDRNOTAVAIL;
    res.code = ::Eco::System::errnoName(lastErr);
    res.sysErr = lastErr;   // no strerror text here: this may be a worker thread
    res.syscall = lastSyscall;
    res.where = where;
    return res;
}

} // namespace Eco::System::HttpSrv
