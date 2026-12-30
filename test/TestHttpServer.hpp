#pragma once
//===- TestHttpServer.hpp - in-process HTTP server for network tests -------===//
//
// Tests of HTTP clients need a server whose answers are known, and they should not depend on the internet. This header
// is that server: a small HTTP/1.1 server that listens on loopback ports inside the process that includes it.
//
// It has three ports, each chosen by the operating system:
//   - `port()` serves the routes below over plain HTTP;
//   - `httpsPort()` serves the same routes over TLS, with a self-signed certificate made at start-up;
//   - `proxyPort()` is an HTTP proxy that supports only CONNECT, the method that asks a proxy for a tunnel, which is a
//     connection it relays without looking inside. `handleProxyConnection` gives its rules.
//
// The clients are normally other processes, so they have to be told the ports. The server itself puts the proxy's URL
// in this process's environment, as `ECO_TEST_PROXY_URL`, for processes started afterwards to inherit. It leaves the
// other two ports, and the certificate a client must trust, to its accessors.
//
// Each connection has a detached thread of its own, so a slow answer does not delay other connections, and carries one
// request. The threads do not touch the Elm heap.
//
// The routes. The request method is not looked at, and an unlisted path gets a 404. `{code}` and `{n}` are decimal
// numbers in the path, and a `{code}` of 0 or less, or that is not a number, counts as 200.
//   /anything        -> 200, JSON object with the request's `method`, `contentType`, `body` and `headers`
//   /status/{code}   -> status {code}, with the text "status {code}"
//   /echo-headers    -> 200, JSON object of the request's headers, with the response header `X-Test-Server: eco`;
//                       ?dup=1 adds the two headers `X-Dup: one` and `X-Dup: two`
//   /bytes/{n}       -> 200, {n} bytes, where byte i is the low 8 bits of i
//   /slow            -> 200, the text "slow", after a wait of ?ms= milliseconds (3000 by default)
//   /drip            -> 200, ?bytes= bytes (1024 by default) sent in up to 8 pieces, with a wait of an eighth of ?ms=
//                       milliseconds (500 by default) between pieces; `Content-Length` gives the size in advance
//   /drip-chunked    -> the same as /drip, but with `Transfer-Encoding: chunked`, so the size is not given in advance
//   /truncate        -> 200 with `Content-Length: 1000`, but only 10 bytes before the connection closes
//   /redirect        -> 302 to /anything
//   /redirect-empty-location  -> 302 whose `Location` header is empty
//   /redirect-vt-location     -> 302 with the body "moved" and `X-Test: kept`, whose `Location` value is one vertical
//                       tab: blank to a client that trims all C white space, as the tests assume of curl, but not to
//                       one that trims only spaces and tabs
//   /redirect-spaced-location -> 302 with the body "moved" and `X-Test: kept`, and a line `Location : /`. The space
//                       before the colon decides whether a client takes the line as a `Location` header; the tests
//                       assume that curl does not
//   /package.zip     -> 200, the archive `kDummyPackageZip`
//   /package-short.zip -> 200, the damaged archive that `shortPackageZip` makes
//   /status-zip/{code} -> status {code}, with the same body as /package.zip
//   /proxy-connects  -> 200, the number of tunnels the proxy port has opened, as text, so that a test can check that
//                       its request went through the proxy
//
// The header needs POSIX sockets and OpenSSL, so it cannot be included on Windows.
//===----------------------------------------------------------------------===//

#include <arpa/inet.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include <openssl/err.h>
#include <openssl/pem.h>
#include <openssl/ssl.h>
#include <openssl/x509v3.h>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

namespace ElmHttpTestServer {

/// A ZIP archive with two entries, stored without compression:
///   pkg-1.0.0/elm.json     -> {"name":"dummy","version":"1.0.0"}
///   pkg-1.0.0/src/Main.elm -> module Main exposing (..), and a newline
/// Both are in one top-level directory, as in an archive of a package's source.
static const unsigned char kDummyPackageZip[] = {
    0x50,0x4b,0x03,0x04,0x14,0x00,0x00,0x00,0x00,0x00,0x4e,0x73,0xbc,0x5c,0xe1,0x9f,
    0x7c,0x15,0x22,0x00,0x00,0x00,0x22,0x00,0x00,0x00,0x12,0x00,0x00,0x00,0x70,0x6b,
    0x67,0x2d,0x31,0x2e,0x30,0x2e,0x30,0x2f,0x65,0x6c,0x6d,0x2e,0x6a,0x73,0x6f,0x6e,
    0x7b,0x22,0x6e,0x61,0x6d,0x65,0x22,0x3a,0x22,0x64,0x75,0x6d,0x6d,0x79,0x22,0x2c,
    0x22,0x76,0x65,0x72,0x73,0x69,0x6f,0x6e,0x22,0x3a,0x22,0x31,0x2e,0x30,0x2e,0x30,
    0x22,0x7d,0x50,0x4b,0x03,0x04,0x14,0x00,0x00,0x00,0x00,0x00,0x4e,0x73,0xbc,0x5c,
    0x58,0x63,0xde,0x52,0x1a,0x00,0x00,0x00,0x1a,0x00,0x00,0x00,0x16,0x00,0x00,0x00,
    0x70,0x6b,0x67,0x2d,0x31,0x2e,0x30,0x2e,0x30,0x2f,0x73,0x72,0x63,0x2f,0x4d,0x61,
    0x69,0x6e,0x2e,0x65,0x6c,0x6d,0x6d,0x6f,0x64,0x75,0x6c,0x65,0x20,0x4d,0x61,0x69,
    0x6e,0x20,0x65,0x78,0x70,0x6f,0x73,0x69,0x6e,0x67,0x20,0x28,0x2e,0x2e,0x29,0x0a,
    0x50,0x4b,0x01,0x02,0x14,0x03,0x14,0x00,0x00,0x00,0x00,0x00,0x4e,0x73,0xbc,0x5c,
    0xe1,0x9f,0x7c,0x15,0x22,0x00,0x00,0x00,0x22,0x00,0x00,0x00,0x12,0x00,0x00,0x00,
    0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x80,0x01,0x00,0x00,0x00,0x00,0x70,0x6b,
    0x67,0x2d,0x31,0x2e,0x30,0x2e,0x30,0x2f,0x65,0x6c,0x6d,0x2e,0x6a,0x73,0x6f,0x6e,
    0x50,0x4b,0x01,0x02,0x14,0x03,0x14,0x00,0x00,0x00,0x00,0x00,0x4e,0x73,0xbc,0x5c,
    0x58,0x63,0xde,0x52,0x1a,0x00,0x00,0x00,0x1a,0x00,0x00,0x00,0x16,0x00,0x00,0x00,
    0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x80,0x01,0x52,0x00,0x00,0x00,0x70,0x6b,
    0x67,0x2d,0x31,0x2e,0x30,0x2e,0x30,0x2f,0x73,0x72,0x63,0x2f,0x4d,0x61,0x69,0x6e,
    0x2e,0x65,0x6c,0x6d,0x50,0x4b,0x05,0x06,0x00,0x00,0x00,0x00,0x02,0x00,0x02,0x00,
    0x84,0x00,0x00,0x00,0xa0,0x00,0x00,0x00,0x00,0x00,
};

/// Returns a copy of `kDummyPackageZip` whose directory gives a wrong size for the first entry.
///
/// A ZIP archive records an entry's size twice: in the header before its data, and in the central directory at the end.
/// Here the uncompressed size in the central directory is 64, while the entry's own header still says 34, which is what
/// the archive stores. A reader that trusts the directory must notice that the data is shorter.
inline std::string shortPackageZip() {
    std::string zip(reinterpret_cast<const char*>(kDummyPackageZip), sizeof(kDummyPackageZip));
    const size_t cd = zip.find(std::string("PK\x01\x02", 4));
    // The four bytes from offset 24 of a central directory header are the uncompressed size, little-endian.
    if (cd != std::string::npos && cd + 28 <= zip.size()) {
        zip[cd + 24] = 0x40;
        zip[cd + 25] = zip[cd + 26] = zip[cd + 27] = 0;
    }
    return zip;
}

/// The number of tunnels the proxy port has opened since the process started.
inline std::atomic<long> g_proxyConnects{0};

/// Returns the number after the first `key=` in the query string `query`, or `def` if there is none.
///
/// The search is for text, not for a whole parameter name, so `ms` is also found in `items=5`. A value that is not a
/// number gives 0.
inline long queryLong(const std::string& query, const std::string& key, long def) {
    std::string pat = key + "=";
    size_t pos = query.find(pat);
    if (pos == std::string::npos) return def;
    return std::atol(query.c_str() + pos + pat.size());
}

/// Returns `s` with quotes, backslashes, newlines and carriage returns escaped for use inside a JSON string.
///
/// Other control characters, such as a tab, are copied unchanged, so text that contains one does not give valid JSON.
inline std::string jsonEscape(const std::string& s) {
    std::string out;
    for (char c : s) {
        if (c == '"' || c == '\\') { out.push_back('\\'); out.push_back(c); }
        else if (c == '\n') { out += "\\n"; }
        else if (c == '\r') { out += "\\r"; }
        else { out.push_back(c); }
    }
    return out;
}

/// One HTTP request, as `readRequest` parsed it.
struct ParsedRequest {
    std::string method;
    std::string path;  ///< The request target as sent, with any query string.
    std::map<std::string, std::string> headers;  ///< Names are in lower case. A repeated header keeps its last value.
    std::string body;  ///< Without the chunk framing, if the request was sent in chunks.
};

/// A handle on an accepted connection, which is either plain TCP or TLS.
///
/// Copies refer to the same connection, and destroying one does not close it. Someone must call `close` once, on one
/// copy, and after that no copy may be used.
struct Conn {
    int fd = -1;
    SSL* ssl = nullptr;  ///< Null for plain TCP. Otherwise a session on `fd`, past its handshake, that `close` frees.

    /// Reads up to `n` bytes into `buf`, waiting until some arrive, and returns how many it read. A result of 0 or less
    /// means that the connection has ended or failed.
    ssize_t read(void* buf, size_t n) {
        return ssl ? SSL_read(ssl, buf, static_cast<int>(n)) : ::read(fd, buf, n);
    }

    /// Sends up to `n` bytes from `buf` and returns how many were accepted. A result of 0 or less means failure.
    ///
    /// On plain TCP, writing to a client that has gone away is such a failure and does not raise SIGPIPE. Nothing here
    /// prevents the signal on a TLS connection.
    ssize_t write(const void* buf, size_t n) {
        // Clients may hang up in the middle of a body, for example when a test cancels a transfer, and SIGPIPE by
        // default ends the whole process.
        return ssl ? SSL_write(ssl, buf, static_cast<int>(n))
                   : ::send(fd, buf, n, MSG_NOSIGNAL);
    }

    /// Closes the connection and frees the TLS session, if there is one.
    void close() {
        if (ssl) { SSL_shutdown(ssl); SSL_free(ssl); }
        ::close(fd);
    }
};

/// Reads one request from `conn` into `req`, which must be empty, and returns whether there is one to answer.
///
/// The result is false if the connection ends before the blank line that ends the headers, if more than 1 MiB has
/// arrived by the time that line is found, or if the request line is blank. A body sent with
/// `Transfer-Encoding: chunked` is joined into one piece. If the connection ends inside the body, `req.body` holds what
/// arrived, less any incomplete chunk, and the result is still true. The function waits for the client without a time
/// limit.
inline bool readRequest(Conn& conn, ParsedRequest& req) {
    std::string buf;
    char tmp[4096];
    size_t headerEnd = std::string::npos;
    while (headerEnd == std::string::npos) {
        ssize_t n = conn.read(tmp, sizeof(tmp));
        if (n <= 0) return false;
        buf.append(tmp, static_cast<size_t>(n));
        headerEnd = buf.find("\r\n\r\n");
        if (buf.size() > (1u << 20)) return false;
    }
    std::string head = buf.substr(0, headerEnd);
    std::string rest = buf.substr(headerEnd + 4);

    std::istringstream hs(head);
    std::string line;
    std::getline(hs, line);
    if (!line.empty() && line.back() == '\r') line.pop_back();
    {
        std::istringstream ls(line);
        std::string version;
        ls >> req.method >> req.path >> version;
    }
    while (std::getline(hs, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.empty()) continue;
        size_t colon = line.find(':');
        if (colon == std::string::npos) continue;
        std::string key = line.substr(0, colon);
        std::string val = line.substr(colon + 1);
        while (!val.empty() && (val.front() == ' ' || val.front() == '\t')) val.erase(0, 1);
        for (auto& c : key) c = static_cast<char>(std::tolower(c));
        req.headers[key] = val;
    }

    auto te = req.headers.find("transfer-encoding");
    if (te != req.headers.end() && te->second.find("chunked") != std::string::npos) {
        // The body's form: "<hex size>[;ext]\r\n<data>\r\n" ... "0\r\n<trailers>\r\n".
        std::string in = rest;
        size_t pos = 0;
        auto fill = [&](size_t need) {
            while (in.size() < need) {
                ssize_t n = conn.read(tmp, sizeof(tmp));
                if (n <= 0) return false;
                in.append(tmp, static_cast<size_t>(n));
            }
            return true;
        };
        for (;;) {
            size_t eol;
            while ((eol = in.find("\r\n", pos)) == std::string::npos) {
                if (!fill(in.size() + 1)) return !req.method.empty();
            }
            size_t size = std::strtoul(in.c_str() + pos, nullptr, 16);
            pos = eol + 2;
            if (size == 0) {
                // Waits for one more line end, which is the blank line when there are no trailers. Trailers are neither
                // read to their end nor kept.
                while (in.find("\r\n", pos) == std::string::npos) {
                    if (!fill(in.size() + 1)) break;
                }
                break;
            }
            if (!fill(pos + size + 2)) return !req.method.empty();
            req.body.append(in, pos, size);
            pos += size + 2;
        }
        return !req.method.empty();
    }

    size_t contentLength = 0;
    auto it = req.headers.find("content-length");
    if (it != req.headers.end()) contentLength = std::strtoul(it->second.c_str(), nullptr, 10);

    req.body = rest;
    while (req.body.size() < contentLength) {
        ssize_t n = conn.read(tmp, sizeof(tmp));
        if (n <= 0) break;
        req.body.append(tmp, static_cast<size_t>(n));
    }
    return !req.method.empty();
}

/// Sends the whole of `s` on `conn`, or as much as it can before a write fails. A failure is not reported.
inline void writeAll(Conn& conn, const std::string& s) {
    size_t off = 0;
    while (off < s.size()) {
        ssize_t n = conn.write(s.data() + off, s.size() - off);
        if (n <= 0) break;
        off += static_cast<size_t>(n);
    }
}

/// Sends a complete response with the given status, reason phrase, content type and body.
///
/// `extraHeaders` is inserted as it is, so each header in it must end with CRLF. The body is sent whatever the request
/// method or the status, including those for which HTTP allows none. A failure to send is not reported.
inline void sendResponse(Conn& conn, int status, const std::string& reason,
                         const std::string& contentType, const std::string& body,
                         const std::string& extraHeaders = "") {
    std::ostringstream os;
    os << "HTTP/1.1 " << status << " " << reason << "\r\n"
       << "Content-Type: " << contentType << "\r\n"
       << "Content-Length: " << body.size() << "\r\n"
       << "Connection: close\r\n"
       << extraHeaders
       << "\r\n"
       << body;
    writeAll(conn, os.str());
}

/// Reads one request from `conn`, answers it by the route table in the file comment, and closes `conn`.
///
/// If `readRequest` finds no request to answer, the connection is closed without a response. The function returns when
/// the answer has been sent, so it blocks for as long as a slow route takes.
inline void handleConnection(Conn conn) {
    ParsedRequest req;
    if (readRequest(conn, req)) {
        std::string route = req.path;
        size_t q = route.find('?');
        std::string query = (q == std::string::npos) ? "" : route.substr(q + 1);
        if (q != std::string::npos) route = route.substr(0, q);

        if (route == "/anything") {
            std::string ct;
            auto it = req.headers.find("content-type");
            if (it != req.headers.end()) ct = it->second;
            std::ostringstream hs;
            hs << "{";
            bool first = true;
            for (auto& kv : req.headers) {
                if (!first) hs << ",";
                hs << "\"" << jsonEscape(kv.first) << "\":\"" << jsonEscape(kv.second) << "\"";
                first = false;
            }
            hs << "}";
            std::ostringstream os;
            os << "{\"method\":\"" << jsonEscape(req.method) << "\","
               << "\"contentType\":\"" << jsonEscape(ct) << "\","
               << "\"body\":\"" << jsonEscape(req.body) << "\","
               << "\"headers\":" << hs.str() << "}";
            sendResponse(conn, 200, "OK", "application/json", os.str());
        } else if (route.rfind("/status/", 0) == 0) {
            int code = std::atoi(route.substr(8).c_str());
            if (code <= 0) code = 200;
            sendResponse(conn, code, "Status", "text/plain",
                         "status " + std::to_string(code));
        } else if (route == "/echo-headers") {
            std::ostringstream os;
            os << "{";
            bool first = true;
            for (auto& kv : req.headers) {
                if (!first) os << ",";
                os << "\"" << jsonEscape(kv.first) << "\":\"" << jsonEscape(kv.second) << "\"";
                first = false;
            }
            os << "}";
            std::string extra = "X-Test-Server: eco\r\n";
            if (queryLong(query, "dup", 0) == 1) extra += "X-Dup: one\r\nX-Dup: two\r\n";
            sendResponse(conn, 200, "OK", "application/json", os.str(), extra);
        } else if (route.rfind("/bytes/", 0) == 0) {
            int n = std::atoi(route.substr(7).c_str());
            if (n < 0) n = 0;
            std::string body;
            body.reserve(static_cast<size_t>(n));
            for (int i = 0; i < n; ++i) body.push_back(static_cast<char>(i & 0xff));
            sendResponse(conn, 200, "OK", "application/octet-stream", body);
        } else if (route == "/slow") {
            long ms = 3000;
            size_t pos = query.find("ms=");
            if (pos != std::string::npos) ms = std::atol(query.c_str() + pos + 3);
            std::this_thread::sleep_for(std::chrono::milliseconds(ms));
            sendResponse(conn, 200, "OK", "text/plain", "slow");
        } else if (route == "/drip") {
            // The pauses let a client report progress several times, against a total it knows from the start.
            long bytes = queryLong(query, "bytes", 1024);
            long ms = queryLong(query, "ms", 500);
            if (bytes < 0) bytes = 0;
            const long kChunks = 8;
            std::ostringstream hdr;
            hdr << "HTTP/1.1 200 OK\r\n"
                << "Content-Type: application/octet-stream\r\n"
                << "Content-Length: " << bytes << "\r\n"
                << "Connection: close\r\n\r\n";
            writeAll(conn, hdr.str());
            long written = 0;
            long perChunk = (bytes + kChunks - 1) / kChunks;
            if (perChunk < 1) perChunk = 1;
            while (written < bytes) {
                long n = bytes - written;
                if (n > perChunk) n = perChunk;
                writeAll(conn, std::string(static_cast<size_t>(n), 'x'));
                written += n;
                if (written < bytes) {
                    std::this_thread::sleep_for(
                        std::chrono::milliseconds(ms / kChunks));
                }
            }
        } else if (route == "/drip-chunked") {
            // As for /drip, but a client that reports progress has no total to report it against.
            long bytes = queryLong(query, "bytes", 1024);
            long ms = queryLong(query, "ms", 500);
            if (bytes < 0) bytes = 0;
            const long kChunks = 8;
            std::ostringstream hdr;
            hdr << "HTTP/1.1 200 OK\r\n"
                << "Content-Type: application/octet-stream\r\n"
                << "Transfer-Encoding: chunked\r\n"
                << "Connection: close\r\n\r\n";
            writeAll(conn, hdr.str());
            long written = 0;
            long perChunk = (bytes + kChunks - 1) / kChunks;
            if (perChunk < 1) perChunk = 1;
            while (written < bytes) {
                long n = bytes - written;
                if (n > perChunk) n = perChunk;
                std::ostringstream c;
                c << std::hex << n << std::dec << "\r\n"
                  << std::string(static_cast<size_t>(n), 'x') << "\r\n";
                writeAll(conn, c.str());
                written += n;
                if (written < bytes) {
                    std::this_thread::sleep_for(
                        std::chrono::milliseconds(ms / kChunks));
                }
            }
            writeAll(conn, "0\r\n\r\n");  // The empty chunk that ends the body.
        } else if (route == "/truncate") {
            // The missing 990 bytes are deliberate: a client should report the body as cut short.
            writeAll(conn, "HTTP/1.1 200 OK\r\n"
                           "Content-Type: application/octet-stream\r\n"
                           "Content-Length: 1000\r\n"
                           "Connection: close\r\n\r\n"
                           "0123456789");
        } else if (route == "/redirect") {
            sendResponse(conn, 302, "Found", "text/plain", "", "Location: /anything\r\n");
        } else if (route == "/redirect-empty-location") {
            sendResponse(conn, 302, "Found", "text/plain", "", "Location:\r\n");
        } else if (route == "/redirect-vt-location") {
            sendResponse(conn, 302, "Found", "text/plain", "moved",
                         "Location: \x0b\r\nX-Test: kept\r\n");
        } else if (route == "/redirect-spaced-location") {
            sendResponse(conn, 302, "Found", "text/plain", "moved",
                         "Location : /\r\nX-Test: kept\r\n");
        } else if (route == "/package-short.zip") {
            sendResponse(conn, 200, "OK", "application/zip", shortPackageZip());
        } else if (route.rfind("/status-zip/", 0) == 0) {
            int code = std::atoi(route.substr(12).c_str());
            if (code <= 0) code = 200;
            std::string zip(reinterpret_cast<const char*>(kDummyPackageZip),
                            sizeof(kDummyPackageZip));
            sendResponse(conn, code, "Status", "application/zip", zip);
        } else if (route == "/proxy-connects") {
            sendResponse(conn, 200, "OK", "text/plain", std::to_string(g_proxyConnects.load()));
        } else if (route == "/package.zip") {
            std::string zip(reinterpret_cast<const char*>(kDummyPackageZip),
                            sizeof(kDummyPackageZip));
            sendResponse(conn, 200, "OK", "application/zip", zip);
        } else {
            sendResponse(conn, 404, "Not Found", "text/plain", "not found");
        }
    }
    conn.close();
}

/// Serves one connection to the proxy port, whose socket is `fd`, and closes it.
///
/// The request must be `CONNECT 127.0.0.1:<port>` or `CONNECT localhost:<port>`. The function then connects to that
/// port on the loopback address, counts the tunnel in `g_proxyConnects`, answers 200, and copies bytes both ways. When
/// one side stops sending, or cannot be written to, only the direction concerned ends. The tunnel closes when both
/// directions have ended, or when `poll` fails or reports nothing on either socket for 30 seconds. A socket that its
/// peer has reset is reported each time, so the limit does not apply after a reset.
///
/// Any other method is answered 405, any other host, or a port that is missing or that `atoi` does not read as 1 to
/// 65535, 403, and a port that cannot be connected to 502. If the connection ends before the headers do, or they grow
/// past about 64 KiB, it is closed without an answer.
inline void handleProxyConnection(int fd) {
    auto reply = [&](const std::string& status) {
        std::string r = "HTTP/1.1 " + status + "\r\nContent-Length: 0\r\nConnection: close\r\n\r\n";
        (void)::send(fd, r.data(), r.size(), MSG_NOSIGNAL);
        ::close(fd);
    };
    std::string buf;
    char tmp[16384];
    size_t headerEnd;
    while ((headerEnd = buf.find("\r\n\r\n")) == std::string::npos) {
        ssize_t n = ::read(fd, tmp, sizeof(tmp));
        if (n <= 0 || buf.size() > 65536) { ::close(fd); return; }
        buf.append(tmp, static_cast<size_t>(n));
    }
    std::istringstream ls(buf.substr(0, buf.find("\r\n")));
    std::string method, target;
    ls >> method >> target;
    if (method != "CONNECT") return reply("405 Method Not Allowed");
    const size_t colon = target.rfind(':');
    const std::string host = colon == std::string::npos ? target : target.substr(0, colon);
    const int port = colon == std::string::npos ? 0 : std::atoi(target.c_str() + colon + 1);
    if ((host != "127.0.0.1" && host != "localhost") || port <= 0 || port > 65535)
        return reply("403 Forbidden");
    int up = ::socket(AF_INET, SOCK_STREAM, 0);
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = htons(static_cast<uint16_t>(port));
    if (up < 0 || ::connect(up, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0) {
        if (up >= 0) ::close(up);
        return reply("502 Bad Gateway");
    }
    g_proxyConnects.fetch_add(1);
    const std::string ok = "HTTP/1.1 200 Connection established\r\n\r\n";
    (void)::send(fd, ok.data(), ok.size(), MSG_NOSIGNAL);
    auto sendAll = [](int to, const char* p, size_t n) {
        while (n > 0) {
            ssize_t w = ::send(to, p, n, MSG_NOSIGNAL);
            if (w <= 0) return false;
            p += w;
            n -= static_cast<size_t>(w);
        }
        return true;
    };
    const std::string early = buf.substr(headerEnd + 4);   // What the client sent after its headers, already read.
    bool clientOpen = sendAll(up, early.data(), early.size());
    bool upOpen = true;
    while (clientOpen || upOpen) {
        pollfd pf[2] = {{fd, static_cast<short>(clientOpen ? POLLIN : 0), 0},
                        {up, static_cast<short>(upOpen ? POLLIN : 0), 0}};
        if (::poll(pf, 2, 30000) <= 0) break;   // Nothing was reported in time, or `poll` failed.
        if (clientOpen && (pf[0].revents & (POLLIN | POLLHUP | POLLERR))) {
            ssize_t n = ::read(fd, tmp, sizeof(tmp));
            if (n <= 0 || !sendAll(up, tmp, static_cast<size_t>(n))) {
                clientOpen = false;
                ::shutdown(up, SHUT_WR);
            }
        }
        if (upOpen && (pf[1].revents & (POLLIN | POLLHUP | POLLERR))) {
            ssize_t n = ::read(up, tmp, sizeof(tmp));
            if (n <= 0 || !sendAll(fd, tmp, static_cast<size_t>(n))) {
                upOpen = false;
                ::shutdown(fd, SHUT_WR);
            }
        }
    }
    ::close(up);
    ::close(fd);
}

/// Opens a TCP socket that listens on 127.0.0.1, on a port the operating system chooses, and returns its descriptor and
/// the port. The caller owns the descriptor.
///
/// Errors are not checked. If no socket can be made, the result is -1 and port 0.
inline std::pair<int, int> openLoopbackListener() {
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    int one = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = 0;
    bind(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr));
    listen(fd, 64);
    socklen_t len = sizeof(addr);
    getsockname(fd, reinterpret_cast<sockaddr*>(&addr), &len);
    return {fd, ntohs(addr.sin_port)};
}

/// The process's one test server: its listening ports and the certificate for the TLS one.
///
/// `instance` starts it, and it runs until the process ends, because it is never destroyed. The file comment says what
/// each port serves.
class TestHttpServer {
public:
    /// Returns the server, starting it on the first call. The reference is valid until the process ends.
    ///
    /// The first call also sets `ECO_TEST_PROXY_URL` in this process's environment, so it must come before the start of
    /// any child process that needs the URL, and no other thread may be using the environment during it.
    static TestHttpServer& instance() {
        static TestHttpServer* inst = new TestHttpServer();
        return *inst;
    }

    /// Returns the port that serves plain HTTP on 127.0.0.1.
    int port() const { return port_; }

    /// Returns the port that serves HTTPS on 127.0.0.1, or 0 if TLS could not be set up or no socket could be made for
    /// the port.
    int httpsPort() const { return httpsPort_; }

    /// Returns the port of the CONNECT proxy on 127.0.0.1.
    int proxyPort() const { return proxyPort_; }

    /// Returns the path of a PEM file holding the HTTPS port's certificate, or an empty string if TLS could not be set
    /// up. A client that verifies the server must be given this file as a trusted root. The file is not deleted when
    /// the process ends. The reference is valid until the process ends.
    const std::string& certPath() const { return certPath_; }

private:
    /// Opens the listening ports, starts one accepting thread for each, and publishes the proxy's URL.
    ///
    /// If the TLS set-up fails, the server runs without an HTTPS port.
    TestHttpServer() {
        auto [pfd, pport] = openLoopbackListener();
        listenFd_ = pfd;
        port_ = pport;
        std::thread([this] { acceptLoop(); }).detach();

        if (setupTls()) {
            auto [sfd, sport] = openLoopbackListener();
            tlsFd_ = sfd;
            httpsPort_ = sport;
            std::thread([this] { tlsAcceptLoop(); }).detach();
        }

        auto [xfd, xport] = openLoopbackListener();
        proxyFd_ = xfd;
        proxyPort_ = xport;
        std::thread([this] {
            while (true) {
                int fd = accept(proxyFd_, nullptr, nullptr);
                if (fd < 0) continue;
                std::thread(handleProxyConnection, fd).detach();
            }
        }).detach();
        setenv("ECO_TEST_PROXY_URL", ("http://127.0.0.1:" + std::to_string(proxyPort_)).c_str(), 1);
    }

    /// Accepts plain HTTP connections, each served on a detached thread. Never returns: a failed `accept` is retried at
    /// once.
    void acceptLoop() {
        while (true) {
            int fd = accept(listenFd_, nullptr, nullptr);
            if (fd < 0) continue;
            std::thread(handleConnection, Conn{fd, nullptr}).detach();
        }
    }

    /// Accepts HTTPS connections, each served on a detached thread. Never returns: a failed `accept` is retried at
    /// once.
    ///
    /// The TLS handshake runs on the connection's own thread, so a client that stalls in it does not hold up others. A
    /// connection whose handshake fails is closed.
    void tlsAcceptLoop() {
        while (true) {
            int fd = accept(tlsFd_, nullptr, nullptr);
            if (fd < 0) continue;
            std::thread([this, fd] {
                SSL* ssl = SSL_new(sslCtx_);
                SSL_set_fd(ssl, fd);
                if (SSL_accept(ssl) <= 0) {
                    SSL_free(ssl);
                    ::close(fd);
                    return;
                }
                handleConnection(Conn{fd, ssl});
            }).detach();
        }
    }

    /// Makes a new RSA key and a self-signed certificate for 127.0.0.1, valid for 365 days, sets `sslCtx_` up to use
    /// them, and writes the certificate to a new file under /tmp whose path goes to `certPath_`.
    ///
    /// Returns false if the key or the file cannot be made, or the TLS context cannot be made or refuses the key or the
    /// certificate. `certPath_` is then still empty. Other OpenSSL and file errors are not checked.
    bool setupTls() {
        SSL_library_init();
        SSL_load_error_strings();
        OpenSSL_add_all_algorithms();

        EVP_PKEY* pkey = EVP_RSA_gen(2048);
        if (!pkey) return false;
        X509* x509 = X509_new();
        ASN1_INTEGER_set(X509_get_serialNumber(x509), 1);
        X509_gmtime_adj(X509_getm_notBefore(x509), 0);
        X509_gmtime_adj(X509_getm_notAfter(x509), 60L * 60L * 24L * 365L);
        X509_set_pubkey(x509, pkey);
        // Both calls below copy the name. It is built separately, not by editing the certificate's own subject name, so
        // that the code compiles whether or not OpenSSL returns that name as const.
        X509_NAME* name = X509_NAME_new();
        X509_NAME_add_entry_by_txt(name, "CN", MBSTRING_ASC,
            reinterpret_cast<const unsigned char*>("127.0.0.1"), -1, -1, 0);
        X509_set_subject_name(x509, name);
        X509_set_issuer_name(x509, name);
        X509_NAME_free(name);
        // The address is also given as a subject alternative name, because clients are assumed not to match an IP
        // address against the common name. CA:TRUE lets a client use the certificate as its own trusted root.
        {
            X509V3_CTX ctx;
            X509V3_set_ctx_nodb(&ctx);
            X509V3_set_ctx(&ctx, x509, x509, nullptr, nullptr, 0);
            if (X509_EXTENSION* san = X509V3_EXT_conf_nid(
                    nullptr, &ctx, NID_subject_alt_name,
                    const_cast<char*>("IP:127.0.0.1"))) {
                X509_add_ext(x509, san, -1);
                X509_EXTENSION_free(san);
            }
            if (X509_EXTENSION* bc = X509V3_EXT_conf_nid(
                    nullptr, &ctx, NID_basic_constraints,
                    const_cast<char*>("critical,CA:TRUE"))) {
                X509_add_ext(x509, bc, -1);
                X509_EXTENSION_free(bc);
            }
        }
        X509_sign(x509, pkey, EVP_sha256());

        sslCtx_ = SSL_CTX_new(TLS_server_method());
        if (!sslCtx_ || SSL_CTX_use_certificate(sslCtx_, x509) <= 0 ||
            SSL_CTX_use_PrivateKey(sslCtx_, pkey) <= 0) {
            return false;
        }

        char tmpl[] = "/tmp/eco-test-ca-XXXXXX";
        int tfd = mkstemp(tmpl);
        if (tfd < 0) return false;
        certPath_ = tmpl;
        FILE* f = fdopen(tfd, "wb");
        PEM_write_X509(f, x509);
        fclose(f);

        X509_free(x509);
        EVP_PKEY_free(pkey);
        return true;
    }

    int listenFd_ = -1;
    int port_ = 0;
    int tlsFd_ = -1;
    int httpsPort_ = 0;
    int proxyFd_ = -1;
    int proxyPort_ = 0;
    SSL_CTX* sslCtx_ = nullptr;  ///< Owned and never freed. Null until `setupTls` makes it.
    std::string certPath_;
};

} // namespace ElmHttpTestServer
