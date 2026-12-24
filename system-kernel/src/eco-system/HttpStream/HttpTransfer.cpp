//===- HttpTransfer.cpp - Streaming HTTP transfers over libcurl -----------===//
//
// A transfer's changing state is guarded by its mutex `m`. The transfer thread runs curl, and curl calls back into
// `headerCb`, `writeCb` and `readCb` on that thread. The last two block on the transfer's `cv` when they have to wait,
// and curl does nothing else for the transfer meanwhile.
//
// One function, `serviceLocked`, looks at the state and answers whatever channel requests it allows. Code whose change
// may settle a request calls it before releasing `m`, so the results of each side go out in the order the requests were
// made. Some requests are answered at once instead, even ahead of earlier ones: an empty upload write, an upload write
// after `close`, a second upload `close`, and a read or write on a channel of the other direction.
//
// Recognising the final response is the delicate part. Curl passes on the header lines of every response in a chain:
// interim (1xx) ones, redirects it follows, and the final one. The header callback starts its list again at each status
// line, and at the end of a block decides by `isFollowedRedirect` whether curl will go on to another response. That
// rule is an approximation of curl's own, and the two can differ, for example over a Location value of other whitespace
// or a space before the colon. Two fallbacks cover a final response taken for a redirect. They rest on curl passing no
// body to the write callback for a response it does not stop at:
//   * If body bytes arrive before the event was posted, `writeCb` posts it from the last header block parsed.
//   * If the transfer ends without an event, `finishTransfer` posts one from that block.
// Nothing covers the opposite mistake, a response taken as final that curl goes on from. Once the event is posted,
// later header lines are ignored, and a later response's body is queued as if it belonged to the first.
//
// How curl is set up:
//   * Only http and https are allowed, for the request and for redirects.
//   * The header deadline is not a curl option. The multi loop checks it, polling for at most a second at a time and no
//     longer than just past the deadline, and so does an upload read that is waiting for data.
//   * For a stream body the header list asks for chunked transfer encoding, which curl does not use over HTTP/2, and
//     has an empty `Expect:` so that curl does not wait for a 100 response before sending the body. These two headers
//     are set on the handle, so they are not tied to the first request of a redirect chain. A HEAD request has neither.
//   * The headers of a proxy's answer to CONNECT are kept from the header callback, given a libcurl that has the
//     option, so they are not taken for the response.
//   * `CURLOPT_ACCEPT_ENCODING` is not set, so a compressed response body is delivered still compressed.
//   * The peer's certificate and host name are verified. A non-empty `CURL_CA_BUNDLE` in the environment names the CA
//     file.
//
//===----------------------------------------------------------------------===//

#include "eco-system/HttpStream/HttpTransfer.hpp"
#include "eco-system/Core/Core.hpp"

#include <curl/curl.h>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cerrno>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <mutex>
#include <system_error>
#include <thread>
#include <unordered_map>

namespace Eco::System {

namespace {

/// The receive buffer size, in bytes, that curl is asked to use, and the unit `kCap` is counted in.
constexpr size_t kChunk = 64 * 1024;
/// The queue size, in bytes, that the back-pressure of each side is based on. The write callback waits rather than let
/// a download queue that holds anything pass it. An upload write is acknowledged only while fewer bytes than this are
/// queued ahead of it.
constexpr size_t kCap = 4 * kChunk;
/// The most redirects curl follows for one request. One more fails the transfer.
constexpr long kMaxRedirs = 20;

/// The clock the header deadline is measured on.
using Clock = std::chrono::steady_clock;

} // namespace

// ---------------------------------------------------------------------------
// Shared transfer state
// ---------------------------------------------------------------------------

// `token`, `spec`, `upDiscard`, `hasDeadline` and `deadline` do not change after construction and are read without a
// lock. Everything else is guarded by `m`. The service's map of running transfers refers to them only weakly.
struct HttpTransfer : std::enable_shared_from_this<HttpTransfer> {
    /// Makes a transfer for request `s` whose event will carry `tok`. If `s` has a timeout, the header deadline starts
    /// counting now.
    HttpTransfer(uint64_t tok, HttpRequestSpec s)
        : token(tok), spec(std::move(s)), upDiscard(spec.bodyKind == 2 && spec.method == "HEAD") {
        if (spec.timeoutMs > 0) {
            hasDeadline = true;
            deadline = Clock::now() + std::chrono::milliseconds(spec.timeoutMs);
        }
    }

    const uint64_t token;
    const HttpRequestSpec spec;
    /// Whether this is a HEAD request with a stream body. Curl sends no body for it, so the upload side drops what is
    /// written.
    const bool upDiscard;
    bool hasDeadline = false;
    Clock::time_point deadline;   ///< The header deadline. Meaningful only if `hasDeadline`.

    std::mutex m;
    /// What the write and read callbacks wait on. Notified when upload data or its end arrives, when a read may have
    /// made room, when the download side is closed, on an abort, and when the transfer finishes.
    std::condition_variable cv;

    // --- Guarded by m ---
    /// The multi handle, there so that an abort can wake the transfer thread with `curl_multi_wakeup`. It belongs to
    /// `runTransfer`, which sets it once curl is ready and clears it before freeing the handle. Null otherwise.
    CURLM* multi = nullptr;
    bool resolved = false;       ///< The event was posted, or `cancel` claimed the transfer.
    bool abort = false;
    bool timedOut = false;       ///< The header deadline passed.
    /// The final response's headers have been dealt with: posted, or withheld because `cancel` came first.
    bool headersPosted = false;
    bool discardBody = false;    ///< The body is to be dropped: `discardNon2xx` is set and the status was not 2xx.
    bool finished = false;       ///< The transfer is over: no more bytes will be sent or received.
    int curlCode = 0;            ///< The `CURLcode` the transfer finished with. Meaningful once `finished`.
    /// "network error: " and a description, once the transfer has finished with an error. Empty otherwise.
    std::string errReason;

    // Upload side.
    /// One write on the upload side.
    struct UpChunk {
        std::string bytes;
        size_t off = 0;          ///< How many of `bytes` curl has taken.
        uint64_t token = 0;
        bool acked = false;      ///< Whether its result has been posted.
    };
    std::deque<UpChunk> up;
    size_t upBytes = 0;          ///< Bytes in `up` that curl has not taken.
    uint64_t upChannel = 0;      ///< The upload channel's id, or 0 before one is made.
    bool upCloseRequested = false;
    uint64_t upCloseToken = 0;
    bool upClosePosted = false;  ///< The result of the close has been posted.
    bool upEofSent = false;      ///< Curl has been told that the body has ended, or `upDiscard` leaves nothing to end.
    bool upShut = false;         ///< The upload channel was shut down.

    // Download side.
    std::deque<std::string> down;   ///< Body bytes received and not yet read, oldest first.
    size_t downBytes = 0;        ///< Bytes in `down`.
    /// A read request not yet answered.
    struct PendingRead {
        uint64_t token;
        size_t max;              ///< The most bytes it asked for. 0 is treated as 1.
    };
    std::deque<PendingRead> reads;
    uint64_t downChannel = 0;    ///< The download channel's id, or 0 before one is made.
    bool downShut = false;       ///< The download channel was closed or shut down.
};

namespace {

/// Returns an empty, successful result of kind `op` for request `token` on channel `channel`.
ChannelResult makeResult(uint64_t channel, uint64_t token, ChannelResult::Op op) {
    ChannelResult r;
    r.channelId = channel;
    r.token = token;
    r.op = op;
    return r;
}

/// Returns the text that describes why an upload write or close failed: an abort, the transfer's error, or the response
/// having ended before the body was sent. The caller must hold `t.m`.
std::string uploadFailure(const HttpTransfer& t) {
    if (t.abort || t.upShut) return "the HTTP request was aborted";
    if (!t.errReason.empty()) return t.errReason;
    return "the HTTP response ended before the request body was sent";
}

/// Posts a result for every pending channel request that the state of `t` now allows. The caller must hold `t.m`.
///
/// Reads are answered in order, until one has to wait for data. If the download side is shut, they fail, even with
/// bytes still queued. Otherwise bytes already received are handed out before the end of the input or an error is
/// reported.
///
/// An upload write is acknowledged while fewer than `kCap` bytes are queued ahead of it. An upload close is answered
/// once curl has been told that the body has ended. If the transfer has finished or been aborted, or the upload side is
/// shut, whatever is unanswered on the upload side fails and the upload queue is emptied. Under `upDiscard`, writes are
/// acknowledged and dropped, and a close succeeds.
///
/// Results are posted with the lock held, so that no other thread can post the result of a later request first.
void serviceLocked(HttpTransfer& t) {
    while (!t.reads.empty()) {
        HttpTransfer::PendingRead rd = t.reads.front();
        ChannelResult r = makeResult(t.downChannel, rd.token, ChannelResult::Op::Read);
        if (t.downShut) {
            r.err = ECANCELED;
        } else if (t.downBytes > 0) {
            size_t want = std::max<size_t>(1, rd.max);
            while (!t.down.empty() && r.bytes.size() < want) {
                std::string& c = t.down.front();
                size_t take = std::min(c.size(), want - r.bytes.size());
                r.bytes.append(c, 0, take);
                if (take == c.size()) {
                    t.down.pop_front();
                } else {
                    c.erase(0, take);
                }
                t.downBytes -= take;
            }
        } else if (t.discardBody && t.headersPosted) {
            r.eof = true;
        } else if (t.finished) {
            if (t.curlCode == CURLE_OK) {
                r.eof = true;
            } else {
                r.err = EIO;
                r.reason = t.errReason;
            }
        } else {
            break;   // wait for data
        }
        t.reads.pop_front();
        postChannelResult(std::move(r));
    }

    bool upDead = t.finished || t.abort || t.upShut;
    size_t ahead = 0;
    for (auto it = t.up.begin(); it != t.up.end();) {
        size_t left = it->bytes.size() - it->off;
        if (!it->acked && upDead) {
            ChannelResult r = makeResult(t.upChannel, it->token, ChannelResult::Op::Write);
            r.err = ECANCELED;
            r.reason = uploadFailure(t);
            postChannelResult(std::move(r));
            t.upBytes -= left;
            it = t.up.erase(it);
            continue;
        }
        if (t.upDiscard) {
            if (!it->acked) {
                ChannelResult r = makeResult(t.upChannel, it->token, ChannelResult::Op::Write);
                r.written = it->bytes.size();
                postChannelResult(std::move(r));
            }
            t.upBytes -= left;
            it = t.up.erase(it);
            continue;
        }
        if (!it->acked && ahead < kCap) {
            ChannelResult r = makeResult(t.upChannel, it->token, ChannelResult::Op::Write);
            r.written = it->bytes.size();
            postChannelResult(std::move(r));
            it->acked = true;
        }
        ahead += left;
        ++it;
    }
    if (upDead) {
        t.up.clear();
        t.upBytes = 0;
    }
    if (t.upDiscard && t.upCloseRequested && !upDead) t.upEofSent = true;   // nothing to send
    if (t.upCloseRequested && !t.upClosePosted && (t.upEofSent || upDead)) {
        ChannelResult r = makeResult(t.upChannel, t.upCloseToken, ChannelResult::Op::Close);
        if (!t.upEofSent) {
            r.err = ECANCELED;
            r.reason = uploadFailure(t);
        }
        t.upClosePosted = true;
        postChannelResult(std::move(r));
    }
}

/// Aborts `t`: wakes a waiting callback and the transfer thread's poll, which then end the transfer, and answers the
/// requests the abort settles. The caller must hold `t.m`.
void abortLocked(HttpTransfer& t) {
    t.abort = true;
    t.cv.notify_all();
    if (t.multi) curl_multi_wakeup(t.multi);
    serviceLocked(t);
}

// ---------------------------------------------------------------------------
// Curl callbacks (transfer thread)
// ---------------------------------------------------------------------------

/// The header block curl is delivering, or the last one it delivered, as parsed so far.
///
/// It is local to `runTransfer` and used only on the transfer thread, so it needs no lock. `t` and `easy` point to that
/// call's transfer and curl handle, which outlive curl's use of the callbacks.
struct HeaderState {
    HttpTransfer* t = nullptr;
    CURL* easy = nullptr;
    long status = 0;            ///< 0 until a status line with a code has been parsed.
    std::string statusText;
    bool sawLocation = false;   ///< The block has a Location field with a non-empty value.
    HttpHeaderList headers;
};

/// Returns `s` with each byte lower-cased by `std::tolower`.
std::string lowerAscii(std::string s) {
    for (auto& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

/// Returns `s` without leading and trailing spaces, tabs, CRs and LFs.
std::string trimHttp(const std::string& s) {
    size_t b = 0, e = s.size();
    while (b < e && (s[b] == ' ' || s[b] == '\t' || s[b] == '\r' || s[b] == '\n')) ++b;
    while (e > b && (s[e - 1] == ' ' || s[e - 1] == '\t' || s[e - 1] == '\r' || s[e - 1] == '\n')) --e;
    return s.substr(b, e - b);
}

/// Returns whether a response is treated as a redirect that curl follows, and so not as the final one: a 3xx `status`
/// other than 304, with a non-empty Location field (`sawLocation`).
///
/// An empty Location does not count, on the assumption that curl ignores one.
bool isFollowedRedirect(long status, bool sawLocation) {
    return sawLocation && status >= 300 && status < 400 && status != 304;
}

/// Takes the header block in `hs` as the final response's: posts its status event, unless the transfer is already
/// resolved. If the body is to be dropped, also aborts the transfer. Does nothing if the headers were already dealt
/// with.
///
/// Moves the header fields out of `hs`. Takes `t.m`, so the caller must not hold it.
void postHeaders(HeaderState& hs) {
    HttpTransfer& t = *hs.t;
    const char* eff = nullptr;
    curl_easy_getinfo(hs.easy, CURLINFO_EFFECTIVE_URL, &eff);
    std::lock_guard<std::mutex> lk(t.m);
    if (t.headersPosted) return;
    t.headersPosted = true;
    bool ok2xx = hs.status >= 200 && hs.status < 300;
    t.discardBody = t.spec.discardNon2xx && !ok2xx;
    if (t.resolved) return;   // cancelled, and `cancel` has aborted the transfer
    t.resolved = true;
    HttpEvent ev;
    ev.token = t.token;
    ev.kind = ok2xx ? HttpOutcome::GoodStatus : HttpOutcome::BadStatus;
    ev.status = hs.status;
    ev.statusText = hs.statusText;
    ev.url = eff ? eff : t.spec.url;
    ev.headers = std::move(hs.headers);
    ev.transfer = t.shared_from_this();
    hs.headers.clear();
    HttpStreamService::instance().post(std::move(ev));
    if (t.discardBody) {
        abortLocked(t);
    } else {
        serviceLocked(t);
    }
}

/// Handles one header line for curl. `userdata` is the transfer's `HeaderState`, and must not be null.
///
/// Adds the line to the block being parsed, and at the end of the final response's block posts the event. Later lines,
/// such as trailers, are ignored. Returns the size of the line, or 0 to make curl fail the transfer if it has been
/// aborted.
size_t headerCb(char* buffer, size_t size, size_t nitems, void* userdata) {
    size_t n = size * nitems;
    auto* hs = static_cast<HeaderState*>(userdata);
    {
        std::lock_guard<std::mutex> lk(hs->t->m);
        if (hs->t->abort) return 0;
        if (hs->t->headersPosted) return n;
    }
    std::string line(buffer, n);
    while (!line.empty() && (line.back() == '\r' || line.back() == '\n')) line.pop_back();

    if (line.rfind("HTTP/", 0) == 0) {
        // Every response in the chain has a status line. Only the last one's fields are wanted.
        hs->headers.clear();
        hs->sawLocation = false;
        hs->status = 0;
        hs->statusText.clear();
        size_t sp = line.find(' ');
        if (sp != std::string::npos) {
            size_t codeStart = sp + 1;
            size_t codeEnd = line.find(' ', codeStart);
            std::string code = line.substr(codeStart, codeEnd == std::string::npos
                                                          ? std::string::npos
                                                          : codeEnd - codeStart);
            hs->status = std::strtol(code.c_str(), nullptr, 10);
            if (codeEnd != std::string::npos) hs->statusText = trimHttp(line.substr(codeEnd + 1));
        }
        return n;
    }
    if (line.empty()) {
        bool interim = hs->status >= 100 && hs->status < 200;
        if (!interim && !isFollowedRedirect(hs->status, hs->sawLocation) && hs->status != 0) {
            postHeaders(*hs);
        }
        return n;
    }
    if ((line[0] == ' ' || line[0] == '\t') && !hs->headers.empty()) {
        // A line that starts with whitespace continues the field before it.
        std::string more = trimHttp(line);
        if (!more.empty()) hs->headers.back().second += " " + more;
        return n;
    }
    size_t colon = line.find(':');
    if (colon == std::string::npos) return n;
    std::string name = lowerAscii(trimHttp(line.substr(0, colon)));
    std::string value = trimHttp(line.substr(colon + 1));
    if (name.empty()) return n;
    if (name == "location" && !value.empty()) hs->sawLocation = true;
    hs->headers.emplace_back(std::move(name), std::move(value));
    return n;
}

/// Queues response body bytes from curl on the download side. `userdata` is the transfer's `HeaderState`, and must not
/// be null.
///
/// Blocks while the bytes would take a non-empty queue past `kCap`. An empty queue accepts any amount. If the event has
/// not been posted yet, posts it first from the last header block parsed, because curl is taken to deliver only the
/// final response's body. Bytes that arrive when that block has no status of 200 or more are dropped.
///
/// Returns the number of bytes, or 0 to make curl fail the transfer if it has been aborted or the download side is
/// shut.
size_t writeCb(char* ptr, size_t size, size_t nmemb, void* userdata) {
    size_t n = size * nmemb;
    auto* hs = static_cast<HeaderState*>(userdata);
    HttpTransfer* t = hs->t;
    std::unique_lock<std::mutex> lk(t->m);
    if (t->abort || t->downShut) return 0;
    if (!t->headersPosted) {
        if (hs->status < 200) return n;       // not a final response, so there is no head to post
        lk.unlock();
        postHeaders(*hs);
        lk.lock();
        if (t->abort || t->downShut) return 0;
    }
    if (t->discardBody) return n;
    t->cv.wait(lk, [t, n] {
        return t->abort || t->downShut || t->downBytes == 0 || t->downBytes + n <= kCap;
    });
    if (t->abort || t->downShut) return 0;
    if (n == 0) return 0;
    t->down.emplace_back(ptr, n);
    t->downBytes += n;
    serviceLocked(*t);
    return n;
}

/// Gives curl the next bytes of the request body: up to `size * nitems` of them, copied into `buffer`. `userdata` is
/// the `HttpTransfer`, and must not be null.
///
/// Blocks while nothing is queued. Returns the number of bytes copied, or 0 to end the body once the upload side has
/// been closed and everything queued has been taken. Returns `CURL_READFUNC_ABORT` if the transfer is aborted, the
/// upload side is shut, or the header deadline passes during the wait.
size_t readCb(char* buffer, size_t size, size_t nitems, void* userdata) {
    size_t max = size * nitems;
    auto* t = static_cast<HttpTransfer*>(userdata);
    std::unique_lock<std::mutex> lk(t->m);
    for (;;) {
        if (t->abort || t->upShut) return CURL_READFUNC_ABORT;
        if (t->upBytes > 0) break;
        if (t->upCloseRequested) {
            t->upEofSent = true;
            serviceLocked(*t);
            return 0;
        }
        if (t->hasDeadline && !t->headersPosted) {
            if (Clock::now() >= t->deadline) {
                t->timedOut = true;
                return CURL_READFUNC_ABORT;
            }
            t->cv.wait_until(lk, t->deadline);
        } else {
            t->cv.wait(lk);
        }
    }
    size_t copied = 0;
    while (copied < max && !t->up.empty()) {
        auto& c = t->up.front();
        size_t take = std::min(max - copied, c.bytes.size() - c.off);
        std::memcpy(buffer + copied, c.bytes.data() + c.off, take);
        c.off += take;
        copied += take;
        t->upBytes -= take;
        if (c.off == c.bytes.size()) {
            if (!c.acked) {
                ChannelResult r = makeResult(t->upChannel, c.token, ChannelResult::Op::Write);
                r.written = c.bytes.size();
                postChannelResult(std::move(r));
            }
            t->up.pop_front();
        }
    }
    serviceLocked(*t);
    return copied;
}

/// Returns whether curl's result `c` is reported as BadUrl: its malformed-URL or unsupported-protocol error. Either may
/// concern a URL that a redirect led to, and curl can also report the second for a reply that is not HTTP.
bool isBadUrlCode(CURLcode c) {
    return c == CURLE_URL_MALFORMAT || c == CURLE_UNSUPPORTED_PROTOCOL;
}

// ---------------------------------------------------------------------------
// The transfer thread
// ---------------------------------------------------------------------------

/// Builds curl's list of the header fields to send: Content-Type if there is a body with a type, then `spec.headers`,
/// then the two fields a stream body needs, unless the method is HEAD.
///
/// A field from `spec` whose name is empty or contains CR, LF or ':', or whose value contains CR or LF, is left out, so
/// that it cannot add header lines of its own. Returns null if there is nothing to send. Otherwise the caller must free
/// the list with `curl_slist_free_all`, after curl has finished with it.
curl_slist* buildHeaderList(const HttpRequestSpec& spec) {
    curl_slist* list = nullptr;
    auto add = [&list](const std::string& name, const std::string& value) {
        if (name.find_first_of("\r\n:") != std::string::npos || name.empty()) return;
        if (value.find_first_of("\r\n") != std::string::npos) return;
        // To curl, "Name;" is a field with an empty value, and "Name:" is a request to leave the field out.
        std::string line = value.empty() ? name + ";" : name + ": " + value;
        list = curl_slist_append(list, line.c_str());
    };
    if (spec.bodyKind != 0 && !spec.contentType.empty()) add("Content-Type", spec.contentType);
    for (const auto& h : spec.headers) add(h.first, h.second);
    if (spec.bodyKind == 2 && spec.method != "HEAD") {
        list = curl_slist_append(list, "Transfer-Encoding: chunked");
        list = curl_slist_append(list, "Expect:");   // left out, so curl does not wait for a 100 response
    }
    return list;
}

/// Sets the options of `easy` for `t`'s request, except for the header list.
///
/// Curl keeps pointers to `t`, `hs` and `errbuf`, which must outlive `easy`. `errbuf` must hold `CURL_ERROR_SIZE`
/// bytes, and receives curl's description of an error.
void configure(CURL* easy, HttpTransfer& t, HeaderState& hs, char* errbuf) {
    const HttpRequestSpec& spec = t.spec;
    curl_easy_setopt(easy, CURLOPT_URL, spec.url.c_str());
    curl_easy_setopt(easy, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(easy, CURLOPT_ERRORBUFFER, errbuf);
#if LIBCURL_VERSION_NUM >= 0x075500
    curl_easy_setopt(easy, CURLOPT_PROTOCOLS_STR, "http,https");
    curl_easy_setopt(easy, CURLOPT_REDIR_PROTOCOLS_STR, "http,https");
#else
    curl_easy_setopt(easy, CURLOPT_PROTOCOLS, long(CURLPROTO_HTTP | CURLPROTO_HTTPS));
    curl_easy_setopt(easy, CURLOPT_REDIR_PROTOCOLS, long(CURLPROTO_HTTP | CURLPROTO_HTTPS));
#endif
    curl_easy_setopt(easy, CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(easy, CURLOPT_MAXREDIRS, kMaxRedirs);
    curl_easy_setopt(easy, CURLOPT_BUFFERSIZE, static_cast<long>(kChunk));
    curl_easy_setopt(easy, CURLOPT_HEADERFUNCTION, headerCb);
    curl_easy_setopt(easy, CURLOPT_HEADERDATA, &hs);
    curl_easy_setopt(easy, CURLOPT_WRITEFUNCTION, writeCb);
    curl_easy_setopt(easy, CURLOPT_WRITEDATA, &hs);
    if (spec.timeoutMs > 0) curl_easy_setopt(easy, CURLOPT_CONNECTTIMEOUT_MS, static_cast<long>(spec.timeoutMs));
#if LIBCURL_VERSION_NUM >= 0x073600
    // A proxy's answer to CONNECT is not the response.
    curl_easy_setopt(easy, CURLOPT_SUPPRESS_CONNECT_HEADERS, 1L);
#endif

    // libcurl itself is not expected to read CURL_CA_BUNDLE.
    curl_easy_setopt(easy, CURLOPT_SSL_VERIFYPEER, 1L);
    curl_easy_setopt(easy, CURLOPT_SSL_VERIFYHOST, 2L);
    if (const char* ca = std::getenv("CURL_CA_BUNDLE")) {
        if (*ca) curl_easy_setopt(easy, CURLOPT_CAINFO, ca);
    }

    // POST and HEAD are made with curl's own options rather than as custom names, so that curl's redirect rules for
    // those methods apply.
    const std::string& m = spec.method;
    bool hasBody = spec.bodyKind != 0;
    if (m == "HEAD") {
        curl_easy_setopt(easy, CURLOPT_NOBODY, 1L);
    } else if (hasBody || m == "POST") {
        if (spec.bodyKind == 2) {
            curl_easy_setopt(easy, CURLOPT_POST, 1L);
            curl_easy_setopt(easy, CURLOPT_READFUNCTION, readCb);
            curl_easy_setopt(easy, CURLOPT_READDATA, &t);
        } else {
            curl_easy_setopt(easy, CURLOPT_POSTFIELDSIZE_LARGE,
                             static_cast<curl_off_t>(spec.bytes.size()));
            curl_easy_setopt(easy, CURLOPT_COPYPOSTFIELDS, spec.bytes.data());
        }
        if (m != "POST") curl_easy_setopt(easy, CURLOPT_CUSTOMREQUEST, m.c_str());
    } else if (m != "GET" && !m.empty()) {
        curl_easy_setopt(easy, CURLOPT_CUSTOMREQUEST, m.c_str());
    }
}

/// Ends `t` with curl's result `code`: posts its event if it is not yet resolved, and answers every request the
/// channels are still waiting on.
///
/// `errbuf` describes the error. If it is null or empty, curl's text for `code` is used. `status` is the response code,
/// or 0 for none, and `effUrl` the final URL, or null to use the request's.
///
/// The event is a status event if `code` is `CURLE_OK` and there is a `status`. Its head is then taken from `hs`, the
/// last header block parsed, if that has the same status, and moved out of it. With another status, or a null `hs`, the
/// status text and header fields are empty. In every other case the event is Timeout if the header deadline passed or
/// curl reports a timeout, BadUrl if `isBadUrlCode` accepts `code`, and NetworkError if not.
///
/// Takes `t.m`, so the caller must not hold it.
void finishTransfer(HttpTransfer& t, CURLcode code, const char* errbuf, long status,
                    const char* effUrl, HeaderState* hs = nullptr) {
    std::lock_guard<std::mutex> lk(t.m);
    t.finished = true;
    t.multi = nullptr;
    t.curlCode = static_cast<int>(code);
    if (code != CURLE_OK) {
        std::string msg = (errbuf && *errbuf) ? std::string(errbuf) : curl_easy_strerror(code);
        t.errReason = "network error: " + msg;
    }
    if (!t.resolved) {
        t.resolved = true;
        HttpEvent ev;
        ev.token = t.token;
        if (code == CURLE_OK && status > 0) {
            t.headersPosted = true;
            bool ok2xx = status >= 200 && status < 300;
            t.discardBody = t.spec.discardNon2xx && !ok2xx;
            ev.kind = ok2xx ? HttpOutcome::GoodStatus : HttpOutcome::BadStatus;
            ev.status = status;
            if (hs && hs->status == status) {
                // The header callback took this block for a redirect, but curl stopped at it.
                ev.statusText = hs->statusText;
                ev.headers = std::move(hs->headers);
                hs->headers.clear();
            }
            ev.url = effUrl ? effUrl : t.spec.url;
            ev.transfer = t.shared_from_this();
        } else if (t.timedOut || code == CURLE_OPERATION_TIMEDOUT) {
            ev.kind = HttpOutcome::Timeout;
        } else if (isBadUrlCode(code)) {
            ev.kind = HttpOutcome::BadUrl;
            ev.badUrl = t.spec.url;
        } else {
            ev.kind = HttpOutcome::NetworkError;
        }
        HttpStreamService::instance().post(std::move(ev));
    }
    t.cv.notify_all();
    serviceLocked(t);
}

/// Runs `tp`'s transfer to its end on the calling thread, and finishes it. `tp` must not be null.
///
/// Drives curl until it reports a result. Also stops, without one, on finding that the transfer has been aborted or the
/// header deadline has passed, when `curl_multi_perform` fails, or when curl has nothing left to do. If curl cannot be
/// initialised, it is not driven at all and the transfer finishes with an error.
void runTransfer(std::shared_ptr<HttpTransfer> tp) {
    HttpTransfer& t = *tp;
    char errbuf[CURL_ERROR_SIZE];
    errbuf[0] = '\0';
    HeaderState hs;
    hs.t = &t;

    CURL* easy = curl_easy_init();
    CURLM* multi = easy ? curl_multi_init() : nullptr;
    if (!easy || !multi) {
        if (easy) curl_easy_cleanup(easy);
        finishTransfer(t, CURLE_FAILED_INIT, "curl initialisation failed", 0, nullptr);
        return;
    }
    hs.easy = easy;
    configure(easy, t, hs, errbuf);
    curl_slist* headers = buildHeaderList(t.spec);
    if (headers) curl_easy_setopt(easy, CURLOPT_HTTPHEADER, headers);
    curl_multi_add_handle(multi, easy);
    {
        std::lock_guard<std::mutex> lk(t.m);
        t.multi = multi;
    }

    CURLcode result = CURLE_OK;
    bool done = false;
    while (!done) {
        int running = 0;
        CURLMcode mc = curl_multi_perform(multi, &running);
        int queued = 0;
        while (CURLMsg* msg = curl_multi_info_read(multi, &queued)) {
            if (msg->msg == CURLMSG_DONE) {
                result = msg->data.result;
                done = true;
            }
        }
        if (done) break;
        if (mc != CURLM_OK) {
            result = CURLE_FAILED_INIT;
            std::snprintf(errbuf, sizeof errbuf, "%s", curl_multi_strerror(mc));
            break;
        }
        if (running == 0) break;   // curl has nothing left to do but reported no result: `result` stays CURLE_OK
        int waitMs = 1000;
        {
            std::lock_guard<std::mutex> lk(t.m);
            if (t.abort) {
                result = CURLE_ABORTED_BY_CALLBACK;
                break;
            }
            if (t.hasDeadline && !t.headersPosted) {
                auto now = Clock::now();
                if (now >= t.deadline) {
                    t.timedOut = true;
                    result = CURLE_OPERATION_TIMEDOUT;
                    break;
                }
                auto left = std::chrono::duration_cast<std::chrono::milliseconds>(t.deadline - now).count() + 1;
                if (left < waitMs) waitMs = static_cast<int>(left);
            }
        }
        curl_multi_poll(multi, nullptr, 0, waitMs, nullptr);
    }
    {
        std::lock_guard<std::mutex> lk(t.m);
        t.multi = nullptr;   // under the lock, so that no abort can wake a freed handle
        if (t.timedOut && result != CURLE_OK) result = CURLE_OPERATION_TIMEDOUT;
    }

    long status = 0;
    curl_easy_getinfo(easy, CURLINFO_RESPONSE_CODE, &status);
    const char* eff = nullptr;
    curl_easy_getinfo(easy, CURLINFO_EFFECTIVE_URL, &eff);
    std::string effUrl = eff ? eff : "";
    curl_multi_remove_handle(multi, easy);
    curl_easy_cleanup(easy);
    curl_multi_cleanup(multi);
    if (headers) curl_slist_free_all(headers);

    finishTransfer(t, result, errbuf, status, effUrl.empty() ? nullptr : effUrl.c_str(), &hs);
}

} // namespace

// ---------------------------------------------------------------------------
// HttpStreamService
// ---------------------------------------------------------------------------

struct HttpStreamService::Impl {
    std::mutex m;   ///< Guards `live` and `events`.
    /// The running transfers, by token: each is added by `start` and removed when its thread ends.
    std::unordered_map<uint64_t, std::weak_ptr<HttpTransfer>> live;
    std::deque<HttpEvent> events;
    std::atomic<size_t> count{0};   ///< The size of `events`, readable without `m`.
    /// The scheduler that `post` wakes. Set by the constructor and never null after it. It is never destroyed.
    Scheduler* sched = nullptr;
};

HttpStreamService::HttpStreamService() : impl_(new Impl()) {
    impl_->sched = &Scheduler::instance();
    curl_global_init(CURL_GLOBAL_DEFAULT);
}

HttpStreamService& HttpStreamService::instance() {
    static auto* s = new HttpStreamService();   // never destroyed: detached threads may still use it at exit
    return *s;
}

std::shared_ptr<HttpTransfer> HttpStreamService::create(uint64_t token, HttpRequestSpec spec) {
    return std::make_shared<HttpTransfer>(token, std::move(spec));
}

bool HttpStreamService::start(const std::shared_ptr<HttpTransfer>& t) {
    {
        std::lock_guard<std::mutex> lk(impl_->m);
        impl_->live[t->token] = t;
    }
    try {
        std::thread([t, this] {
            runTransfer(t);
            std::lock_guard<std::mutex> lk(impl_->m);
            impl_->live.erase(t->token);
        }).detach();
        return true;
    } catch (const std::system_error&) {
        {
            std::lock_guard<std::mutex> lk(impl_->m);
            impl_->live.erase(t->token);
        }
        finishTransfer(*t, CURLE_FAILED_INIT, "could not start the transfer thread", 0, nullptr);
        return false;
    }
}

bool HttpStreamService::cancel(uint64_t token) {
    auto& self = instance();
    std::shared_ptr<HttpTransfer> t;
    {
        std::lock_guard<std::mutex> lk(self.impl_->m);
        auto it = self.impl_->live.find(token);
        if (it != self.impl_->live.end()) t = it->second.lock();
    }
    if (!t) return false;
    std::lock_guard<std::mutex> lk(t->m);
    bool removed = !t->resolved;
    t->resolved = true;
    abortLocked(*t);
    return removed;
}

void HttpStreamService::abort(HttpTransfer& t) {
    std::lock_guard<std::mutex> lk(t.m);
    if (!t.finished) abortLocked(t);
}

void HttpStreamService::post(HttpEvent ev) {
    {
        std::lock_guard<std::mutex> lk(impl_->m);
        impl_->events.push_back(std::move(ev));
        impl_->count.fetch_add(1, std::memory_order_acq_rel);
    }
    impl_->sched->notifyWorkAvailableFromAsync();
}

bool HttpStreamService::tryPop(HttpEvent& out) {
    std::lock_guard<std::mutex> lk(impl_->m);
    if (impl_->events.empty()) return false;
    out = std::move(impl_->events.front());
    impl_->events.pop_front();
    impl_->count.fetch_sub(1, std::memory_order_acq_rel);
    return true;
}

bool HttpStreamService::ready() const {
    return impl_->count.load(std::memory_order_acquire) > 0;
}

size_t HttpStreamService::liveTransfers() {
    std::lock_guard<std::mutex> lk(impl_->m);
    return impl_->live.size();
}

// ---------------------------------------------------------------------------
// HttpTransferChannel
// ---------------------------------------------------------------------------

HttpTransferChannel::HttpTransferChannel(std::shared_ptr<HttpTransfer> t, Dir dir)
    : t_(std::move(t)), dir_(dir) {
    std::lock_guard<std::mutex> lk(t_->m);
    if (dir_ == Dir::Upload) {
        t_->upChannel = id();
    } else {
        t_->downChannel = id();
    }
}

HttpTransferChannel::~HttpTransferChannel() {
    if (!closeRequested_) shutdown();
}

void HttpTransferChannel::requestRead(uint64_t token, size_t maxBytes) {
    std::lock_guard<std::mutex> lk(t_->m);
    if (dir_ != Dir::Download) {
        ChannelResult r = makeResult(id(), token, ChannelResult::Op::Read);
        r.err = ENOTSUP;
        postChannelResult(std::move(r));
        return;
    }
    t_->reads.push_back({token, maxBytes});
    serviceLocked(*t_);
    t_->cv.notify_all();   // the write callback may be waiting for room
}

void HttpTransferChannel::requestWrite(uint64_t token, std::string bytes) {
    std::lock_guard<std::mutex> lk(t_->m);
    if (dir_ != Dir::Upload || t_->upCloseRequested) {
        ChannelResult r = makeResult(id(), token, ChannelResult::Op::Write);
        r.err = dir_ != Dir::Upload ? ENOTSUP : ECANCELED;
        postChannelResult(std::move(r));
        return;
    }
    if (bytes.empty()) {
        ChannelResult r = makeResult(id(), token, ChannelResult::Op::Write);
        bool dead = t_->finished || t_->abort || t_->upShut;
        if (dead) {
            r.err = ECANCELED;
            r.reason = uploadFailure(*t_);
        }
        postChannelResult(std::move(r));
        return;
    }
    size_t n = bytes.size();
    t_->up.push_back(HttpTransfer::UpChunk{std::move(bytes), 0, token, false});
    t_->upBytes += n;
    serviceLocked(*t_);
    t_->cv.notify_all();
}

void HttpTransferChannel::close(uint64_t token) {
    closeRequested_ = true;
    std::lock_guard<std::mutex> lk(t_->m);
    if (dir_ == Dir::Upload) {
        if (!t_->upCloseRequested) {
            t_->upCloseRequested = true;
            t_->upCloseToken = token;
            serviceLocked(*t_);
            t_->cv.notify_all();
            return;
        }
        ChannelResult r = makeResult(id(), token, ChannelResult::Op::Close);
        r.err = ECANCELED;
        postChannelResult(std::move(r));
        return;
    }
    t_->downShut = true;
    serviceLocked(*t_);
    t_->cv.notify_all();
    ChannelResult r = makeResult(id(), token, ChannelResult::Op::Close);
    postChannelResult(std::move(r));
}

void HttpTransferChannel::shutdown() {
    closeRequested_ = true;
    std::lock_guard<std::mutex> lk(t_->m);
    if (dir_ == Dir::Upload) {
        t_->upShut = true;
    } else {
        t_->downShut = true;
    }
    if (!t_->finished) {
        abortLocked(*t_);
    } else {
        serviceLocked(*t_);
    }
}

} // namespace Eco::System
