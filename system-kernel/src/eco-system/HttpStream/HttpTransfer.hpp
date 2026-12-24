//===- HttpTransfer.hpp - HttpStreamService and HttpTransferChannel -------===//
//
// A streaming HTTP request sends its body while the body is still being produced, and hands over the response body as
// it arrives. It therefore cannot be one blocking call that takes and returns whole bodies. This component runs such
// requests on libcurl, away from the eco thread (the thread that runs Elm code). It reads and writes no Elm heap
// values: every type here is plain C++ data. It does not use the runtime's `HttpService`.
//
// A *transfer* is one request and its response, redirects included. Each started transfer has a detached thread of its
// own that drives curl. A transfer has two sides, each used through a `ByteChannel`:
//
//   * The *upload side* carries a request body that is a stream (`bodyKind` 2). Writes on an `Upload` channel queue
//     bytes, and the transfer thread takes them off the queue and sends them.
//   * The *download side* carries the response body. The transfer thread queues the bytes it receives, and reads on a
//     `Download` channel take them off.
//
// Back-pressure works differently on the two sides. The download queue is bounded: the transfer thread waits rather
// than let it pass 256 KiB. The upload queue takes every write whole, whatever its size, and what waits is the
// acknowledgement of a write that has 256 KiB or more queued ahead of it.
//
// The transfer thread does one thing at a time. While it waits for upload bytes it receives nothing, so a response that
// begins before the request body has ended may not be seen until more is written or the upload side is closed. While it
// waits for room on the download side it sends nothing. An abort ends either wait, and the header
// deadline (below) ends the first.
//
// A request is answered by one `HttpEvent`, which carries the outcome and is taken with `HttpStreamService::tryPop`. It
// is normally posted when the headers of the final response have arrived, before the body. A transfer that ends without
// having posted it posts it then: a status event, whose body has already ended, if curl finished without an error and
// with a status, and otherwise a BadUrl, Timeout or NetworkError event. A transfer is *resolved* once its event is
// posted or `HttpStreamService::cancel` has claimed it, and a resolved transfer posts no further event.
//
// The timeout of a request covers the time until the headers of the final response arrive (the *header deadline*).
// After that the body may take any length of time.
//
// Each transfer has a mutex, and the service has one for its event queue and its map of running transfers. The
// service's may be taken while a transfer's is held, and never the other way round. Channel results are posted, and the
// scheduler is woken, with the transfer's mutex held.
//
//===----------------------------------------------------------------------===//

#ifndef ECO_SYSTEM_HTTP_STREAM_HTTP_TRANSFER_HPP
#define ECO_SYSTEM_HTTP_STREAM_HTTP_TRANSFER_HPP

#include "eco-system/Core/ByteChannel.hpp"
#include "eco-system/Core/Core.hpp"

#include <cerrno>
#include <cstdint>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace Eco::System {

/// A list of HTTP header fields as (name, value) pairs, in order.
///
/// This is another name for a vector of string pairs, not a new type: nothing checks the names or values. A name may
/// occur more than once.
using HttpHeaderList = std::vector<std::pair<std::string, std::string>>;

/// One HTTP request, as plain C++ data. No member is checked when a transfer is created.
struct HttpRequestSpec {
    /// The method. It must be a valid HTTP token: it is handed to curl unchecked, and a space or line break in it could
    /// change the request that is sent.
    ///
    /// "HEAD" sends no body, whatever `bodyKind` is. "POST", and "GET" without a body, are made as curl's own requests
    /// of those kinds. Any other method is a custom method name on curl's GET, or on curl's POST when there is a body;
    /// "GET" with a body is one of these.
    std::string method;
    std::string url;
    /// The timeout in milliseconds. It limits each connection attempt, and also sets the header deadline, which is
    /// counted from when the transfer is created. It does not limit the body. With 0 or less none is set here, but
    /// curl's own limit on connecting still applies, and is reported as Timeout.
    int64_t timeoutMs = 0;
    /// Header fields to send, in order. A field is left out, with no error, if its name is empty or contains CR, LF or
    /// ':', or if its value contains CR or LF, or is not empty but holds only spaces and tabs.
    HttpHeaderList headers;
    int bodyKind = 0;            ///< 0: no body. 1: `bytes`. 2: a stream, written to the upload side.
    /// Sent as a Content-Type header, ahead of `headers`, when `bodyKind` is not 0. Empty means that none is added
    /// here, though curl may then send a default one. The rules for a value in `headers` apply to it too.
    std::string contentType;
    std::string bytes;           ///< The body when `bodyKind` is 1; ignored otherwise.
    /// Whether to drop the response body when the status is outside 200-299. The transfer is then aborted as soon as
    /// the headers have been posted, which also ends an unfinished upload, and reads of the download side see the end
    /// of the input.
    bool discardNon2xx = false;
};

/// How a request was answered.
///
/// The values are passed on to Elm code as integers and must not be renumbered. A transfer's outcome is BadUrl when
/// curl ends it, before its event is posted, with curl's malformed-URL or unsupported-protocol error. The cause can be
/// the request's URL, or one that a redirect led to, but curl can also report the second error for a reply that is not
/// HTTP. Only http and https URLs are allowed. NetworkError stands for every failure that is neither BadUrl nor
/// Timeout, such as too many redirects or a transfer thread that could not be started. BadStatus and GoodStatus mean
/// that a response arrived, with a status outside or inside 200-299.
enum class HttpOutcome : uint8_t { BadUrl = 0, Timeout = 1, NetworkError = 2, BadStatus = 3, GoodStatus = 4 };

/// One transfer: a request, its response, and the state its thread and channels share.
///
/// The type is opaque outside this component. A transfer is obtained from `HttpStreamService::create`, and lives until
/// the last `std::shared_ptr` to it goes. Its running thread, its channels and a status event each hold one.
struct HttpTransfer;

/// The answer to one request: its outcome and, when a response arrived, the response's head and the transfer that
/// carries its body.
///
/// For BadUrl, Timeout and NetworkError only `token`, `kind` and, for BadUrl, `badUrl` are set.
struct HttpEvent {
    uint64_t token = 0;                      ///< The token the transfer was created with.
    HttpOutcome kind = HttpOutcome::NetworkError;
    std::string badUrl;                      ///< BadUrl: the request's own URL, even if a redirect led to the bad one.
    long status = 0;
    /// The reason phrase of the status line. Empty when the line has none, and when the transfer ended with a status
    /// that matches no parsed header block.
    std::string statusText;
    std::string url;                         ///< The URL of the final response, after redirects.
    /// The final response's header fields in arrival order, names lower-cased. Empty also when the transfer ended with
    /// a status that matches no parsed header block. Trailers that arrive after the event is posted are not included.
    HttpHeaderList headers;
    /// BadStatus and GoodStatus: the transfer, to make the `Download` channel over. Null for the other outcomes.
    std::shared_ptr<HttpTransfer> transfer;
};

/// The one runner of streaming HTTP transfers in the process, and the queue of the events that answer them.
///
/// It is obtained from `instance` and never destroyed. The state it keeps owns a transfer only through a queued event
/// that carries it.
class HttpStreamService {
public:
    /// Returns the service, making it on the first call. The reference stays valid for the life of the process.
    ///
    /// The first call must be on the eco thread, because it calls `Scheduler::instance()`. It also calls
    /// `curl_global_init`. Later calls may be on any thread.
    static HttpStreamService& instance();

    /// Creates a transfer for `spec`, not yet started, whose event will carry `token`. The header deadline starts
    /// counting now.
    ///
    /// `token` also names the transfer to `cancel`, so no two running transfers may share one.
    std::shared_ptr<HttpTransfer> create(uint64_t token, HttpRequestSpec spec);
    /// Starts `t` on a new detached thread, which keeps `t` alive until the transfer ends. Must be called at most once
    /// for a transfer.
    ///
    /// Returns false if the thread could not be started. `t` has then finished with an error, and its NetworkError
    /// event has been posted unless it was already resolved.
    bool start(const std::shared_ptr<HttpTransfer>& t);

    /// Aborts the running transfer created with `token`, and returns whether this call resolved it, in which case no
    /// event is posted for it. May be called from any thread once the service exists.
    ///
    /// Returns false for a running transfer that was already resolved, though it is still aborted. Returns
    /// false and does nothing if no transfer with that token is running, which includes one that was never started.
    static bool cancel(uint64_t token);
    /// Aborts `t` unless it has finished. It does not resolve `t`: if `t` is running and not yet resolved, its event is
    /// still posted. May be called from any thread.
    static void abort(HttpTransfer& t);

    /// Appends `ev` to the event queue and wakes the scheduler. May be called from any thread.
    void post(HttpEvent ev);
    /// Moves the oldest queued event into `out` and returns true, or returns false and leaves `out` alone when the
    /// queue is empty. Does not wait for an event.
    bool tryPop(HttpEvent& out);
    /// Returns whether the event queue holds any event. It reads an atomic count and takes no lock.
    bool ready() const;

    /// Returns how many transfers are running: started, with a thread that has not yet ended.
    size_t liveTransfers();

    /// The service's state, defined in `HttpTransfer.cpp`.
    struct Impl;

private:
    /// Initialises curl and binds the service to the scheduler. Called once, by `instance`.
    HttpStreamService();
    Impl* impl_;   ///< Never null. Owned, and never freed, like the service itself.
};

/// A `ByteChannel` over one side of a transfer, chosen by `Dir`.
///
/// An `Upload` channel accepts writes, and answers a read with `ENOTSUP`. It is of use for a transfer whose `bodyKind`
/// is 2.
///   * A write is acknowledged once fewer than 256 KiB of earlier writes are still waiting to be sent. An acknowledged
///     write may therefore not have been sent yet, and is lost if the transfer ends first. An empty write is answered
///     at once, even ahead of earlier writes.
///   * `close` ends the request body, and is answered once curl has been told of the end.
///   * If the transfer ends or is aborted first, a write or close still waiting fails with `ECANCELED`. So does a write
///     or another `close` made after a `close`.
///   * For a HEAD request, which sends no body, a write is acknowledged and dropped at once, and a `close` succeeds at
///     once, unless the transfer has ended or been aborted.
///
/// A `Download` channel answers reads from the response body, and answers a write with `ENOTSUP`.
///   * A read gives what has arrived, up to the size asked for, and waits only when nothing has. A size of 0 counts
///     as 1.
///   * Once the transfer has ended and the bytes received have been read, a read sees the end of the input, or fails
///     with `EIO` and a description if the transfer failed. If the body was dropped under `discardNon2xx`, a read sees
///     the end instead.
///   * `close` succeeds at once and answers waiting and later reads with `ECANCELED`. It does not abort the transfer:
///     the transfer fails when curl next delivers body data, or at once if the transfer thread is waiting for room on
///     the download side.
///
/// `shutdown` on either channel aborts the whole transfer, both sides, if it has not finished. Destroying a channel on
/// which neither `close` nor `shutdown` was called calls `shutdown`.
///
/// A channel shares ownership of its transfer. Requests must be made on the eco thread. Results may be posted from any
/// thread.
class HttpTransferChannel final : public ByteChannel {
public:
    /// Which side of the transfer a channel is over.
    enum class Dir : uint8_t { Upload, Download };

    /// Makes the channel over side `dir` of `t`, which must not be null. Must be called on the eco thread, as the
    /// `ByteChannel` constructor requires.
    ///
    /// A side must have only one channel: with two, a result for one can carry the other's id.
    HttpTransferChannel(std::shared_ptr<HttpTransfer> t, Dir dir);
    ~HttpTransferChannel() override;

    void requestRead(uint64_t token, size_t maxBytes) override;
    void requestWrite(uint64_t token, std::string bytes) override;
    void close(uint64_t token) override;
    void shutdown() override;
    /// Returns `reason` unchanged if it is already marked, and otherwise a reason with origin "http" and code
    /// "NETWORK". Its message is `reason` or, when that is empty, "network error: " and the errno name of `err`, or of
    /// `EIO` when `err` is 0.
    std::string encodeFailure(int err, const std::string& reason) const override {
        if (isMarkedReason(reason)) return reason;
        return failureReason("http", "NETWORK",
                             reason.empty() ? std::string("network error: ") + errnoName(err != 0 ? err : EIO)
                                            : reason);
    }
    /// Returns "http".
    const char* failureOrigin() const override { return "http"; }

private:
    std::shared_ptr<HttpTransfer> t_;
    Dir dir_;
    /// Whether `close` or `shutdown` has been called. Eco thread only.
    bool closeRequested_ = false;
};

} // namespace Eco::System

#endif // ECO_SYSTEM_HTTP_STREAM_HTTP_TRANSFER_HPP
