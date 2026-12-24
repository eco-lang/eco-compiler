//===- WsHandshake.hpp - The kernel side of the opening handshake ---------===//
//
// A WebSocket connection starts as an HTTP exchange, the opening handshake, and this component does the parts of it
// that need bytes and sockets, so that the rules of the handshake can stay in Elm.
//
// The Elm side decides what a handshake means: which headers a request carries, whether a response or a request is
// acceptable, and what is negotiated. Of a head that it reads, this component checks only the form and the length, not
// what the status or the headers mean. It provides three things.
//
//   * The key and the accept value. A client sends a random `Sec-WebSocket-Key`, and a server proves that it understood
//     the request by answering with `Sec-WebSocket-Accept`: the SHA-1 hash, in base64, of the key followed by a GUID
//     that the WebSocket protocol fixes.
//   * HTTP heads. A *head* is the request line or status line and the header fields, up to and including the blank
//     line that ends them. Functions here find where a head ends, parse one into an `HttpHead`, and write a request
//     or a response head. The protocols below accept a head of at most `kMaxHead` bytes.
//   * Connection protocols, the `ConnProtocol`s that drive a `Conn` on the reactor thread during the handshake. A
//     *dial* is a client's handshake: `DialJob` connects to a server, sends the request and reads the response head.
//     `UpgradeReadProtocol` reads a request head from a server-side connection. Each reports its result as one
//     `WsEvent`. Once an HTTP/1.1 dial or an `UpgradeReadProtocol` has read a head, the connection is *parked* in a
//     `HoldProtocol`: it stays open and is not read, until the Elm side has decided what to do with it. The bytes read
//     past the head, such as a frame sent right behind it, are kept for whoever takes the connection next. After a
//     dial over HTTP/2 the connection keeps the protocol that made the exchange.
//
// A dial can end on the reactor thread at the moment that the eco thread cancels it. `DialJob::resolved` decides which
// one wins: only the first of them moves it away from 0.
//
//===----------------------------------------------------------------------===//

#ifndef ECO_SYSTEM_WEBSOCKET_WS_HANDSHAKE_HPP
#define ECO_SYSTEM_WEBSOCKET_WS_HANDSHAKE_HPP

#include "eco-system/Socket/Conn.hpp"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace Eco::System {

/// The header fields of an HTTP head as name and value pairs, in the order they appear. Parsing keeps the case of
/// names, and a name may appear more than once.
using HeaderList = std::vector<std::pair<std::string, std::string>>;

// --- Key / accept -----------------------------------------------------------------

/// Returns the `Sec-WebSocket-Accept` value that answers `key`: the SHA-1 hash, in base64, of `key` followed by the
/// protocol's fixed GUID. `key` is used as given, whether or not it is a valid key. On Windows, returns an empty
/// string.
std::string wsAcceptFor(const std::string& key);
/// Returns a fresh `Sec-WebSocket-Key`: 16 bytes from `wsRandomBytes`, in base64. On Windows, returns an empty string.
std::string wsNewKey();
/// Fills the `n` bytes at `out` with random bytes from a cryptographic generator: OpenSSL's `RAND_bytes`, or
/// `BCryptGenRandom` on Windows. `n` must fit an `int`.
///
/// If the generator fails, prints a message to stderr and aborts the process. There is no weaker fallback.
void wsRandomBytes(unsigned char* out, size_t n);

// --- HTTP heads ---------------------------------------------------------------------

/// The largest HTTP/1.1 head, in bytes, that `DialJob` and `UpgradeReadProtocol` accept, blank line included. The parse
/// functions do not check it.
constexpr size_t kMaxHead = 64 * 1024;

/// One parsed HTTP head, of a request or of a response.
///
/// A request fills `method`, `target`, `version` and `headers`; a response fills `version`, `status`, `reasonPhrase`
/// and `headers`. The members of the other kind are left alone.
struct HttpHead {
    // `version` is the digits only, such as "1.1", without "HTTP/".
    std::string method, target, version;
    int status = 0;
    std::string reasonPhrase;
    HeaderList headers;   ///< Values have the spaces and tabs around them removed.
};

/// Returns the length of the head at the start of `buf`, through the blank line that ends it, or 0 if `buf` does not
/// yet hold a whole head.
///
/// The end is the first CR LF CR LF or LF LF, whichever ends first. A line that ends in LF alone, followed by a blank
/// line of CR LF, is not recognised as the end, although the parse functions stop there.
size_t httpHeadLength(std::string_view buf);

/// Parses `head` as a request head into `out`, and returns whether it is one.
///
/// The request line must be a token method, a target with no spaces or ASCII control characters, and `HTTP/d.d`,
/// separated by single spaces. A token is a non-empty run of ASCII letters, digits and ``!#$%&'*+-.^_`|~``. Lines may
/// end in CR LF or LF. Parsing stops at the first blank line, or at the end of `head` if there is none.
///
/// A header line is rejected if it is folded (starts with a space or tab), has no colon, has a name that is not a token
/// (so also if a space precedes the colon), or has an ASCII control character other than a tab inside its value.
///
/// The fields are appended to `out.headers`, which should be empty. On failure `err` says why, and `out` may have been
/// partly filled. On success `err` is left alone.
bool parseRequestHead(std::string_view head, HttpHead& out, std::string& err);
/// Parses `head` as a response head into `out`, and returns whether it is one.
///
/// The status line must be `HTTP/d.d`, a space and three digits, then either nothing or a space and the reason
/// phrase, which may be empty and is not checked. Any three digits are accepted as the status. The header lines, `out`
/// and `err` are treated as `parseRequestHead` does.
bool parseResponseHead(std::string_view head, HttpHead& out, std::string& err);

/// Returns whether a header may be written into a head: `name` is a token, as `parseRequestHead` defines one, and
/// `value` contains no CR, LF or NUL.
bool httpHeaderValid(const std::string& name, const std::string& value);

/// Returns an HTTP/1.1 `GET` request head for `target` with `headers` in order, ending in its blank line. Headers that
/// fail `httpHeaderValid` are left out without notice.
///
/// `target` is written as given. The caller must ensure that it holds no space or line break, which would change what
/// the head says.
std::string serializeRequest(const std::string& target, const HeaderList& headers);
/// Returns an HTTP/1.1 response head with `status`, the reason that `httpStatusReason` gives for it, and `headers` in
/// order. `status` is not checked. Headers that fail `httpHeaderValid` are left out without notice.
///
/// With `withBody`, the result is a whole response that announces the close of the connection: any `Content-Length`,
/// `Transfer-Encoding` or `Connection` header in `headers` is dropped, whatever its case, and `Content-Length` for
/// `body`, `Connection: close`, the blank line and `body` follow. Without it, the result ends at the blank line and
/// `body` is ignored.
std::string serializeResponse(int status, const HeaderList& headers, bool withBody,
                              const std::string& body);
/// Returns the reason phrase for `status`: its own for a set of common statuses, and otherwise a phrase for its class
/// ("Informational", "Success", "Redirection" or "Client Error"), or "Server Error" for a status below 100 or from 500
/// up. The string is a literal, valid for the life of the program.
const char* httpStatusReason(int status);

// --- Connection protocols (reactor thread) ------------------------------------------

/// The protocol of a parked connection: one whose handshake head has been read and which waits for a decision.
///
/// It keeps the bytes delivered to it, the leftover handed over by `Conn::setProtocol` included, until `takeLeftover`
/// collects them. Bytes not collected are lost when the protocol is destroyed.
///
/// Made with no argument, it never asks to read, so a later end of the peer's input stays unread, for the protocol that
/// takes the connection next. An error that is reported to it all the same is ignored, and `Conn::setProtocol` does not
/// report it again to the next protocol.
///
/// Made with a `gone` callback, it is in *watch mode*: it reads, keeping what arrives, so that the peer's end is
/// noticed while the connection waits. It stops asking to read, and so stops noticing, once `kWatchCap` bytes are kept.
/// One delivery may take it past that. On the end of input or a read or write error it runs `gone` and aborts the
/// connection. It also runs `gone` when something else aborts the connection.
///
/// `gone` runs at most once, on the reactor thread. It does not run if another protocol takes the connection first, if
/// a graceful close ends the connection, or for an end of input that was seen before this protocol was installed.
class HoldProtocol final : public ConnProtocol {
public:
    /// The number of kept bytes at which watch mode stops reading.
    static constexpr size_t kWatchCap = 1 << 20;

    /// Creates a protocol that does not watch the connection.
    HoldProtocol() = default;
    /// Creates a protocol in watch mode, which runs `gone` as the class comment describes. If `gone` is empty, the
    /// protocol does not watch.
    explicit HoldProtocol(std::function<void()> gone) : gone_(std::move(gone)) {}

    /// Returns the bytes kept so far, and empties the store.
    std::string takeLeftover() { return std::exchange(leftover_, std::string()); }
    void onData(Conn&, std::string_view bytes) override { leftover_.append(bytes.data(), bytes.size()); }
    void onEof(Conn& c) override { goneNow(c); }
    void onError(Conn& c, int, const std::string&) override { goneNow(c); }
    void onCloseAll(Conn&) override { fireGone(); }
    bool wantsRead() const override { return gone_ != nullptr && leftover_.size() < kWatchCap; }

private:
    /// Leaves watch mode and runs `gone`, if in watch mode.
    void fireGone() {
        if (!gone_) return;
        std::function<void()> g = std::move(gone_);
        gone_ = nullptr;
        g();
    }
    /// In watch mode, runs `gone` and then aborts `c` unless it is already aborted. Out of watch mode, does nothing.
    void goneNow(Conn& c) {
        if (!gone_) return;   // not watching, or `gone` has run
        fireGone();
        if (!c.aborted()) c.abort(false);
    }

    std::string leftover_;
    std::function<void()> gone_;   ///< Null when not watching, and once it has run.
};

/// Everything a `DialJob` needs to make one client handshake.
///
/// `token`, `gen` and `isTls` only describe the dial: `token` and `gen` are copied into the `WsEvent` that reports it,
/// and `isTls` too if the dial succeeds. `gen` is also given to each `Conn`. Whether TLS is used is decided by the
/// factories.
struct DialSpec {
    std::vector<std::string> addresses;   ///< IP addresses, tried in order.
    int64_t port = 0;
    /// The time on the `IoReactor::nowMs` clock by which the whole dial must end; 0 or less for no limit.
    int64_t deadlineMs = 0;
    TransportFactory factory;             ///< Null for plain TCP.
    bool isTls = false;
    std::string request;                  ///< The serialized HTTP/1.1 request head.
    uint64_t token = 0;                   ///< The dialling task's resume token.
    uint64_t gen = 0;                     ///< The heap generation that `token` belongs to.
    // HTTP/2. With `http2`, a connection whose TLS handshake chose ALPN "h2" carries the handshake as an extended
    // CONNECT, a CONNECT request that names a protocol, built from `target`, `authority` and `h2Headers`. Any other
    // connection still sends `request`. If the server chose h2 but does not allow extended CONNECT, the same address is
    // dialled again with `h1Factory`, which must therefore be set, to a factory that does not offer h2.
    bool http2 = false;
    TransportFactory h1Factory;
    std::string target, authority;        // Sent as `:path` (`/` if empty) and `:authority`.
    HeaderList h2Headers;
};

/// One client opening handshake, from the first connect to the response head, or its failure.
///
/// A `DialJob` must be owned by a `std::shared_ptr`, because it hands shared references to itself to the connection's
/// callback and protocol.
///
/// It tries `DialSpec::addresses` in order until a connection opens, moving on when a connect or its TLS handshake
/// fails. On the open connection it writes the request and reads the response head, and a failure from then on ends the
/// dial. With `DialSpec::http2`, a connection that chose h2 goes instead to the protocol that `makeHttp2ClientProtocol`
/// makes, if it makes one, and that protocol may have the address dialled again with `redialHttp1`.
/// `DialSpec::deadlineMs` covers all of this: each connect is given what remains of it.
///
/// The outcome is one `WsEvent` of kind `Dialed`, or none if `cancel` wins. A success carries the status, the headers
/// and the connection. Over HTTP/1.1 it is the first response head that arrives, even an interim one (status 1xx). A
/// failure carries a code and a message:
///
///   * When no address is left, those of the last connect to fail, or ENOTFOUND if there were no addresses.
///   * ETIMEDOUT when the deadline has passed: `connect ETIMEDOUT <address>:<port>` before a connect starts, and
///     `WebSocket handshake ETIMEDOUT <address>:<port>` while the response head is awaited.
///   * ERR_WS_HANDSHAKE when the response head does not parse or is over `kMaxHead`, or the server ends its output
///     before a whole head.
///   * For a read or write error, the transport's error code, or the errno's name if it gave none.
///   * ECANCELED when something else aborts the connection during the HTTP/1.1 exchange.
///
/// The failures of an exchange over HTTP/2 are described in `Http2Client.hpp`.
///
/// The members use the state of the attempt in progress with no lock, so they must be called on the reactor thread. The
/// exceptions are the constructor, `cancel`, `deadline` and `request`, which use nothing that changes, or only
/// `resolved`.
class DialJob : public std::enable_shared_from_this<DialJob> {
public:
    /// Creates a dial for `spec`. Nothing happens until `start`.
    explicit DialJob(DialSpec spec) : spec_(std::move(spec)) {}

    /// Starts connecting to the first address. Must be called once. The dial may fail, and be reported, before this
    /// returns. Does nothing if the dial has been cancelled.
    void start();
    /// Cancels the dial if it has not resolved yet, and returns whether it did. When it returns true no event will be
    /// posted, and the connection in progress, if any, is aborted soon after, by a command submitted to the reactor.
    /// May be called from any thread.
    bool cancel();

    /// Reports that the HTTP/1.1 response head `head` was read on `c`, and posts it as a `Dialed` event, unless the
    /// dial has resolved already, as by a cancel, in which case `c` is aborted. The caller must park `c` if it is still
    /// open.
    void headDone(Conn& c, HttpHead head);
    /// Posts a failed `Dialed` event with `code` and `message`, unless the dial has resolved. The connection, if any,
    /// is left for the caller to abort.
    void failed(const std::string& code, const std::string& message);
    /// Returns `DialSpec::deadlineMs`.
    int64_t deadline() const { return spec_.deadlineMs; }
    /// Returns the request head to write over HTTP/1.1. The reference is valid as long as the job.
    const std::string& request() const { return spec_.request; }
    /// Returns `<address>:<port>` for the address the dial has reached: the one tried last, or the one that the passing
    /// of the deadline kept it from trying. Before `start` it is the first address. An address containing a colon is
    /// put in brackets.
    std::string target() const;

    /// Returns the dial's spec. The reference is valid as long as the job. `redialHttp1` changes `http2` and `factory`
    /// in it.
    const DialSpec& spec() const { return spec_; }
    /// Reports that the extended CONNECT on `c` was answered with `status` and `headers`, and posts them as a
    /// `Dialed` event over HTTP/2, unless the dial has resolved already, as by a cancel, in which case `c` is aborted.
    /// Otherwise `c` keeps its current protocol.
    void h2HeadDone(Conn& c, int status, HeaderList headers);
    /// Dials the address tried last again, over HTTP/1.1 with `DialSpec::h1Factory`, within the same deadline. If its
    /// connect fails, the addresses after it are tried, also over HTTP/1.1. The caller must close the old connection.
    void redialHttp1();

    /// Who has settled the dial: 0 while nobody has, 1 once a result, good or bad, has been claimed for posting, 2 once
    /// the dial was cancelled. It must be changed only from 0, by compare-and-exchange, so that one side wins. It may
    /// be used on any thread.
    std::atomic<int> resolved{0};

private:
    /// Connects to the next address, or posts the failure when no address or no time is left. Does nothing more once
    /// the dial has resolved.
    void tryNext();
    /// Acts on the result of the connect on `c`: tries the next address after a failure, or installs the handshake
    /// protocol on an open connection. If the dial was cancelled meanwhile, aborts an open `c` instead.
    void onConnect(Conn& c, bool ok, const std::string& code, const std::string& message);

    DialSpec spec_;
    size_t next_ = 0;                  ///< Index of the next address to try.
    /// The connection of the attempt in progress, or null. It and the job own each other, so it must be cleared when
    /// the attempt ends.
    std::shared_ptr<Conn> current_;
    std::string lastCode_, lastMessage_;   ///< The last connect failure, or empty.
};

/// The protocol that reads an opening request head from a server-side connection.
///
/// It reads until a whole head has arrived, then posts one `WsEvent` of kind `UpgradeRead` carrying the method,
/// target, version, headers, the connection, its endpoints and whether it is TLS, and parks the connection in a
/// `HoldProtocol` (not in watch mode) with the bytes read past the head.
///
/// A failure is posted as a failed `UpgradeRead` instead. A head that is over `kMaxHead` or does not parse fails with
/// ERR_WS_HANDSHAKE, and is answered with 400 Bad Request before the connection is closed gracefully. The other
/// failures abort the connection, if it is not being aborted already:
///
///   * ERR_WS_HANDSHAKE when the client ends its input before a whole head. If the input had ended before this protocol
///     was installed, it fails so whatever the leftover holds.
///   * ETIMEDOUT `upgradeRequest ETIMEDOUT` when the timeout passes.
///   * For a read or write error, the transport's error code, or the errno's name if it gave none.
///   * ECANCELED `socket closed` when something else aborts the connection.
///
/// It must be installed on an open connection that is not closing. On any other, `Conn::setProtocol` does not start it,
/// and its event may never be posted.
class UpgradeReadProtocol final : public ConnProtocol {
public:
    /// Creates a protocol that puts the resume token `token` and the heap generation `gen` in its event, and fails if
    /// no head has arrived `timeoutMs` milliseconds after it is installed. A `timeoutMs` of 0 or less sets no limit.
    UpgradeReadProtocol(uint64_t token, uint64_t gen, int64_t timeoutMs)
        : token_(token), gen_(gen), timeoutMs_(timeoutMs) {}

    void onOpen(Conn& c) override;
    void onData(Conn& c, std::string_view bytes) override;
    void onEof(Conn& c) override;
    void onError(Conn& c, int err, const std::string& code) override;
    void onTimer(Conn& c, int timerId) override;
    void onCloseAll(Conn& c) override;
    bool wantsRead() const override { return !done_; }

private:
    /// Posts the failure with `code` and `message`, and then answers 400 and closes `c` gracefully if `answer400`, or
    /// aborts it otherwise. Does nothing if a result was posted already.
    void fail(Conn& c, const std::string& code, const std::string& message, bool answer400);

    uint64_t token_, gen_;
    int64_t timeoutMs_;
    std::string buf_;     ///< The input so far, until a whole head is in it.
    bool done_ = false;   ///< A result has been claimed; nothing is read or reported after it.
};

} // namespace Eco::System

#endif // ECO_SYSTEM_WEBSOCKET_WS_HANDSHAKE_HPP
