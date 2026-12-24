//===- Conn.hpp - One stream connection on the IoReactor ------------------===//
//
// A stream socket served by an event loop needs more than readiness events: it has to be connected, perhaps secured,
// read only when someone wants data, written in order, and closed without losing what is in flight. This component
// does that for one TCP or Unix stream socket. It is the `Conn`, an `IoHandler` of the `IoReactor`.
//
// A connection has three layers, so that how bytes travel is kept apart from what they mean:
//
//   * The transport, a `Transport`, moves bytes between the `Conn` and the fd. The plain transport is `recv` and
//     `send`. A TLS transport encrypts and decrypts, and may need to write in order to read, and the reverse. A
//     transport call that cannot complete therefore says which readiness it needs, and the `Conn` waits for that,
//     whichever direction the call was for.
//   * The connection, the `Conn`, owns the fd, drives the transport from readiness events, keeps the queue of outgoing
//     writes, and does the connect, the close and the timers.
//   * The protocol, a `ConnProtocol`, decides what the bytes of an open connection mean. A `Conn` has one current
//     protocol at a time. The first is a `FaceProtocol`, which serves the two byte channels (the faces) of a
//     `Socket.Connection`. `Conn::setProtocol` hands the connection to another one, together with the leftover: bytes
//     that the old protocol had read but not used.
//
// Reading is demand-driven. An open connection reads only while the protocol's `wantsRead` returns true, so input that
// nobody has asked for stays in the kernel's buffer, or in the transport. Reads and writes that are asked for are
// attempted at once, and wait for readiness only if they cannot complete.
//
// The life of a connection, in the phases of `Conn::Phase`:
//
//   * A client is made by `makeClient`, with no fd. `startConnect` creates a non-blocking socket, registers it with the
//     reactor and connects. The transport's handshake follows, under the same deadline. The result goes to a
//     `Conn::ConnectCallback` if one is set, and otherwise into a `SocketEvent` of kind `Connected`. A failed connect
//     has closed its fd before it is reported. The result and a cancel can race. Whichever of the reactor and
//     `cancelConnect` changes `resolved` first decides, so there is one report, or none after a cancel.
//   * A server connection is made by `makeAccepted` over an accepted fd. Once its owner has registered it with the
//     reactor, `beginServer` runs the transport's handshake and reports the outcome to a callback.
//   * While it is open, the connection delivers input to the protocol, sends the queued writes and keeps the deadlines
//     set on it.
//   * `closeGraceful` sends the queued writes and then ends the write direction: a FIN, and for TLS a close_notify
//     before it. The connection then drains: it reads input and throws it away until the peer's end of input, and
//     flushes what the transport still holds, until a deadline. Input is discarded rather than left unread because
//     closing a TCP socket that has unread input makes the system reset the connection instead of ending it with the
//     FIN.
//   * `abort` closes at once. Queued writes fail, and no close_notify is sent.
//
// Threads: a `Conn` belongs to the reactor thread, and nothing in it is locked. The exceptions are `makeClient`,
// `cancelConnect`, and the destructor, which runs on whichever thread drops the last `shared_ptr`. No Elm heap value is
// held here. What is reported to the eco thread, as a `ChannelResult` or a `SocketEvent`, is plain data.
//
//===----------------------------------------------------------------------===//

#ifndef ECO_SYSTEM_SOCKET_CONN_HPP
#define ECO_SYSTEM_SOCKET_CONN_HPP

#include "eco-system/Core/ByteChannel.hpp"
#include "eco-system/Core/IoReactor.hpp"
#include "eco-system/Socket/SocketEvents.hpp"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

// `ssize_t`, which the transport's signatures use, comes from sys/types.h, which the Windows branch does not include.
#ifndef _WIN32
#include <sys/types.h>
#else
#include <cstddef>
typedef std::ptrdiff_t ssize_t;
#endif

namespace Eco::System {

// --- Transport (reactor thread) ----------------------------------------------

/// The byte layer between a connection's fd and the `Conn`: the bare socket, or TLS over it.
///
/// The `Conn` owns its transport and calls it on the reactor thread. An implementation must not block, and does not own
/// the fd, which the `Conn` closes.
///
/// A call that cannot complete returns its "call again" value, and must then have set both `wantRead` and
/// `wantWrite`: the readiness it waits for to true, and the other to false. The exception is `flush`, for which the
/// `Conn` always waits until the socket is writable. A call that fails must set `errNo`, `errCode` and `errMessage`.
/// For a failed read, write or shutdown the `Conn` reports `errNo`, or EIO if that is 0, and `errCode` in the reason,
/// or the errno's name if that is empty. For a failed handshake of a client it reports `errCode` and `errMessage`.
class Transport {
public:
    Transport() = default;
    /// A transport can be neither copied nor moved, because an implementation may own state, such as a TLS session,
    /// that a copy would free twice.
    Transport(const Transport&) = delete;
    Transport& operator=(const Transport&) = delete;
    virtual ~Transport() = default;
    /// Advances the handshake as far as it can go now. Returns 0 when it is done, 1 when it must be called again once
    /// the socket is ready, or a negative value when it failed. The default is for a transport without a handshake:
    /// it returns 0.
    virtual int handshake() { return 0; }
    /// Reads up to `n` bytes of application data into `buf`. Returns the number of bytes read (> 0), 0 at the peer's
    /// end of input, -1 when it must be called again, or -2 on failure. The `Conn` does not call it again after 0 or
    /// -2.
    virtual ssize_t read(char* buf, size_t n) = 0;
    /// Offers the `n` bytes at `buf` for sending; `n` is not 0. Returns how many were accepted, which may be fewer
    /// than `n`, -1 when it must be called again, or -2 on failure. After 0 the `Conn` offers the bytes again when
    /// the socket is writable. Accepted bytes may still be waiting in the transport: see `hasPendingWrite`.
    virtual ssize_t write(const char* buf, size_t n) = 0;
    /// Ends the write direction with a TCP FIN, or its Unix equivalent; for TLS a close_notify goes before it.
    /// Returns 0 when done, 1 when it must be called again, or a negative value on failure.
    virtual int shutdownWrite() = 0;
    /// Returns whether the transport holds output that the socket has not yet taken, such as encrypted records or a
    /// close_notify. While it does, an open or draining `Conn` waits for the socket to be writable and then calls
    /// `flush`. The default returns false.
    virtual bool hasPendingWrite() const { return false; }
    /// Sends what is pending. Returns 0 when nothing is left, 1 when it must be called again, or a negative value on
    /// failure, after which `hasPendingWrite` must return false, because the `Conn` would otherwise go on calling this.
    /// The default returns 0.
    virtual int flush() { return 0; }
    /// Writes to `out` what the handshake negotiated and returns true. Returns false, leaving `out` alone, when there
    /// is nothing to report, which is what the default does.
    virtual bool info(TlsInfo& out) const { (void)out; return false; }

    bool wantRead = false, wantWrite = false;   ///< The readiness that the last "call again" result waits for.
    std::string errCode, errMessage;            ///< An errno name or a TLS error code, and a description.
    int errNo = 0;                              ///< The errno of the last failure, or 0 for an error that has none.
};

/// Returns a transport that is the bare socket `fd`. It does not own `fd`, which must stay open while it is in use and
/// should be non-blocking. Writes are sent with `kSendFlags`. On Windows its reads, writes and shutdowns fail with
/// ENOTSUP.
std::unique_ptr<Transport> makePlainTransport(int fd);

/// A function that builds the transport of a new connection over the connected socket `fd`, which the transport does
/// not own. `isServer` is true for an accepted connection.
///
/// It is called on the reactor thread: by a client `Conn` once its connect has succeeded, and for an accepted
/// connection by the code that makes the `Conn`. A null factory, or a null result, stands for the plain transport.
using TransportFactory = std::function<std::unique_ptr<Transport>(int fd, bool isServer)>;

// --- Client connect parameters ------------------------------------------------

/// What a client connection is to connect to, and the options to set on its socket. It holds no Elm values. A Unix
/// connection ignores `port`, `noDelay` and `keepAliveSec`.
struct ConnectSpec {
    bool isUnix = false;
    std::string address;        ///< For TCP, an IP address that `inetToSockaddr` accepts; for Unix, the path.
    int64_t port = 0;
    int64_t timeoutMs = 0;      ///< Milliseconds for the connect and the handshake together; 0 or less for no limit.
    bool noDelay = false;       ///< Whether to set TCP_NODELAY.
    int64_t keepAliveSec = 0;   ///< TCP keep-alive idle time in seconds; 0 or less leaves keep-alive off.
};

// --- Protocols ------------------------------------------------------------------

class Conn;

/// What runs over an open connection and decides what its bytes mean.
///
/// A `Conn` owns its current protocol and calls it on the reactor thread. An implementation must not block and must not
/// touch the Elm heap.
///
/// A callback may call the `Conn` it is given. IO that it asks for (`write`, `shutdownWrite`, `updateInterest`,
/// `closeGraceful`) starts only after it returns, if at all, so one read of a connection never runs inside another.
/// `abort`, `cancelWrites` and `setProtocol` take effect at once, which means that they can call this protocol or the
/// next one before they return.
///
/// A protocol that `setProtocol` replaces is destroyed later, once the `Conn` has no queued write and no `done`
/// function waiting for a `shutdownWrite`. The `done` functions it passed to them may therefore refer to it.
class ConnProtocol {
public:
    virtual ~ConnProtocol() = default;
    /// Reports that the connection is open and that this is its protocol. `Conn::setProtocol` calls it, before it
    /// delivers any leftover, unless the connection is not open or is closing gracefully. The first protocol of a
    /// client gets it when the connect succeeds, but only if the result went into a `SocketEvent`: the first protocol
    /// of an accepted connection, or of a client with a `Conn::ConnectCallback`, does not get it. The default does
    /// nothing.
    virtual void onOpen(Conn& /*c*/) {}
    /// Delivers input: bytes just read, only while `wantsRead` returns true, or the leftover of a hand-off, whatever
    /// `wantsRead` returns. `bytes` is not empty, and is valid only until the call returns.
    virtual void onData(Conn& c, std::string_view bytes) = 0;
    /// Reports the peer's end of input. Nothing more is read after it. A connection reports it at most once, to the
    /// protocol current at the time. A protocol installed later is not told, and must ask `Conn::eofSeen`.
    virtual void onEof(Conn& c) = 0;
    /// Reports that a direction of the connection has failed. `code` says which: "read <CODE>" for reading or
    /// "write <CODE>" for writing, where `<CODE>` is the transport's error code, or the errno's name if it gave none.
    /// `err` is the errno, or EIO if the transport gave none.
    ///
    /// The failed direction is over. A write failure is reported after the queued writes have been failed through their
    /// `done`. A `Transport::shutdownWrite` that fails is not reported here, but only to the `done` functions that wait
    /// for it.
    ///
    /// If the reactor cannot watch the fd of an open connection, both directions fail: each one that had not already
    /// ended is reported, reading first, and then the connection closes. The report for writing is left out if the
    /// connection has been closed meanwhile.
    virtual void onError(Conn& c, int err, const std::string& code) = 0;
    /// Reports that `Conn::outbound` is below `Conn::kLowWatermark` again after having reached it. The `Conn` checks
    /// this each time a queued write completes. Writes that fail or are cancelled cause no report. The default does
    /// nothing.
    virtual void onWritable(Conn& /*c*/) {}
    /// Reports that the deadline set with `Conn::setDeadline` for `timerId` has passed; it is cleared before the call.
    ///
    /// Deadlines that are due together are reported in deadline order, ties by id. If one of these callbacks sets a
    /// deadline that is still to be reported, the report waits for the new time. Cancelling it has no effect: it is
    /// reported all the same. Only an open connection reports deadlines, and `Conn::kTimerDrain` is not reported once
    /// `Conn::closeGraceful` has taken it. The default does nothing.
    virtual void onTimer(Conn& /*c*/, int /*timerId*/) {}
    /// Tells the protocol that `Conn::abort` is ending the connection. The protocol must fail everything it has
    /// pending, and can start no more IO. The `Conn` fails the queued writes and closes the fd after this returns. It
    /// is called at most once for a connection, and not when the connection closes in another way, such as at the end
    /// of `Conn::closeGraceful`; `Conn::addCloseHook` covers those too.
    virtual void onCloseAll(Conn& c) = 0;
    /// Returns whether the protocol wants data now. An open connection asks before each read, and does not read while
    /// the answer is false. When the answer becomes true, `Conn::updateInterest` must be called.
    virtual bool wantsRead() const = 0;
};

class FaceProtocol;

// --- The connection ----------------------------------------------------------

/// One stream connection, from the connect or accept until it is closed, as the file comment describes.
///
/// A `Conn` has identity and cannot be copied. It is made by `makeClient` or `makeAccepted` and is held by
/// `std::shared_ptr`; the reactor holds a reference while it is registered. It owns its fd and closes it when the
/// connection closes, except where `abort` says otherwise. The destructor closes the fd only if the `Conn` is not
/// registered, as when registering it failed.
///
/// Every member must be called on the reactor thread, except `makeClient`, `cancelConnect` and the destructor. What
/// an accessor returns by reference or pointer is valid only as long as the `Conn`, or for a shorter time where it
/// says so.
class Conn : public IoHandler {
public:
    /// Where a connection is in its life. Idle: not started, that is, before `startConnect` or `beginServer`.
    /// Connecting: a client waits for its connect to complete. Handshaking: the transport's handshake is running.
    /// Open: input and output go through the protocol. Draining: the last part of a graceful close, when the write
    /// direction has ended and input is being discarded, or transport output flushed, or both. Closed: final; there
    /// is no fd any more, although `abort` can leave an accepted connection that was Idle with one.
    enum class Phase : uint8_t { Idle, Connecting, Handshaking, Open, Draining, Closed };

    // Timer ids for `setDeadline`. The `Conn` itself uses the first two. The others are for protocols, to use as they
    // choose: the names say what they are meant for, and the `Conn` gives them no meaning.

    /// The id of the deadline for the connect and the transport handshake, used by the `Conn`.
    static constexpr int kTimerConnect = 0;
    /// The id of the deadline for a graceful close, used by the `Conn`.
    static constexpr int kTimerDrain = 1;
    /// A protocol timer id, named for an idle or keep-alive deadline.
    static constexpr int kTimerIdle = 2;
    /// A protocol timer id, named for a deadline on receiving headers.
    static constexpr int kTimerHeaders = 3;
    /// A protocol timer id, named for a deadline on a whole request.
    static constexpr int kTimerRequest = 4;
    /// A protocol timer id, named for a heartbeat deadline.
    static constexpr int kTimerHeartbeat = 5;
    /// A protocol timer id, named for a deadline on the answer to a heartbeat.
    static constexpr int kTimerPong = 6;
    /// A protocol timer id, named for a closing-handshake deadline.
    static constexpr int kTimerCloseHandshake = 7;
    /// The number of timer ids; valid ids are 0 to `kMaxTimers - 1`.
    static constexpr int kMaxTimers = 8;

    /// The number of queued outbound bytes that arms `ConnProtocol::onWritable` when reached, and below which the queue
    /// must then fall for it to be reported.
    static constexpr size_t kLowWatermark = 64 * 1024;
    /// The time in milliseconds that a graceful close may take when a `FaceProtocol` starts it, or when `closeGraceful`
    /// is given no time.
    static constexpr int64_t kFaceDrainMs = 2000;

    /// Returns a new client connection to `spec`, not yet started, whose protocol is a `FaceProtocol`. `factory`, which
    /// may be null, builds its transport. `token` and `gen` are the resume token and the heap generation that its
    /// `Connected` event will carry. May be called on any thread.
    static std::shared_ptr<Conn> makeClient(ConnectSpec spec, TransportFactory factory,
                                            uint64_t token, uint64_t gen);
    /// Returns a server connection over the accepted, non-blocking `fd`, which it owns from now on. `t` is its
    /// transport over `fd`; null stands for the plain one. Its protocol is a `FaceProtocol`. The caller must register
    /// it with `IoReactor::add` and then call `beginServer`.
    static std::shared_ptr<Conn> makeAccepted(int fd, bool isUnix, std::unique_ptr<Transport> t);

    ~Conn() override;

    // --- Reactor thread -------------------------------------------------------

    /// Starts a client connection: creates the socket, sets the options of the spec, registers with the reactor and
    /// connects. Must be called once. The result is reported as the file comment describes, possibly before this
    /// returns. A failure to set an option is ignored. If `cancelConnect` has already won, this only marks the
    /// connection Closed.
    void startConnect();
    /// A function that receives a client's connect result in place of a `Connected` event: whether it succeeded, and
    /// if not, the error code and message. It is called on the reactor thread, at most once. After a success the
    /// connection is Open and still has its first `FaceProtocol`, whose `ConnProtocol::onOpen` has not been called.
    /// After a failure the connection is already closed.
    using ConnectCallback =
        std::function<void(Conn&, bool ok, const std::string& code, const std::string& message)>;
    /// Makes `cb` receive the connect result. Must be called before `startConnect`.
    void setConnectCallback(ConnectCallback cb) { connectCb_ = std::move(cb); }
    /// Runs the transport handshake of an accepted connection, which must already be registered, and calls `done`
    /// with whether it succeeded. It counts as failed when `deadlineMs` passes, a time on the `IoReactor::nowMs`
    /// clock, or 0 for no limit. `done` is called before this returns if the handshake ends at once, as it does with
    /// the plain transport, and is not called if the connection is aborted first. After a failure the `Conn` does not
    /// close itself, so `done` must see to that.
    void beginServer(int64_t deadlineMs, std::function<void(Conn&, bool ok)> done);

    /// Makes `p` the current protocol and retires the old one, which is kept as `ConnProtocol` describes. If `p` is a
    /// `FaceProtocol` it becomes `face()`.
    ///
    /// On an open connection that is not closing gracefully, this then calls `p->onOpen`, delivers `leftover` with
    /// `p->onData` if it is not empty and `onOpen` has not replaced `p`, closed the connection or started a graceful
    /// close, and asks for a read, which is made only if the protocol then wants data, and which also finds input that
    /// a TLS transport already holds. Otherwise, or if `p` is null, nothing is called and `leftover` is discarded.
    /// Deadlines, queued writes, and an end of input already seen belong to the connection and carry over.
    void setProtocol(std::unique_ptr<ConnProtocol> p, std::string leftover);
    /// Returns the current protocol, or null if there is none. It is valid until the next `setProtocol`.
    ConnProtocol* protocol() const { return protocol_.get(); }

    /// Queues `bytes` behind the earlier writes and tries to send them. `done`, which may be null, is called with 0
    /// once the transport has accepted all of them, or with an errno if the write fails or is cancelled. Either may
    /// happen before this returns. Success does not mean that the peer has received anything.
    ///
    /// No write is accepted when the connection is not open, its write direction has ended, or a `shutdownWrite`, a
    /// graceful close or an abort is under way. `done` is then called before this returns, with the recorded write
    /// error, or with ECANCELED if there is none or the connection was aborted.
    void write(std::string bytes, std::function<void(int err)> done);
    /// Returns the number of queued bytes that the transport has not yet accepted. Bytes that the transport has
    /// accepted and still holds are not counted.
    size_t outbound() const { return outBytes_; }
    /// Tries to read and write at once, as far as the protocol and the queue want it, and then waits for what is
    /// still wanted. To be called when the protocol's `wantsRead` has changed. The attempt to read matters: a TLS
    /// transport may already hold input that no readiness event would announce. Does nothing if the connection is not
    /// open.
    void updateInterest();
    /// Sets the deadline for `timerId` to `monoMs`, a time on the `IoReactor::nowMs` clock, replacing any earlier
    /// one, or cancels it when `monoMs` is 0 or less. An id outside 0 to `kMaxTimers - 1` is ignored. Closing the
    /// connection cancels every deadline.
    void setDeadline(int timerId, int64_t monoMs);
    /// Returns the deadline set for `timerId`, or 0 when none is set or the id is out of range.
    int64_t deadline(int timerId) const;
    /// Asks for the write direction to end after the queued writes: with a FIN, and for TLS a close_notify before it.
    /// `done`, which may be null, is called with 0 once that is done, or with an errno if it fails or is cancelled.
    ///
    /// `done` is called before this returns if the connection is not open or is being aborted, with ECANCELED, and if
    /// the write direction has already ended, with the recorded write error or 0. The 0 can also follow a
    /// `Transport::shutdownWrite` that failed, because that error is recorded only if a `done` was waiting for it.
    void shutdownWrite(std::function<void(int err)> done = nullptr);
    /// Fails every queued write and every pending `shutdownWrite` with `err`. The first of those writes may have been
    /// sent in part. A shutdown that was requested is not withdrawn by this, and no longer has queued writes to wait
    /// for.
    void cancelWrites(int err);
    /// Starts an orderly close: the queued writes, then the end of the write direction, then the draining that the file
    /// comment describes. The connection closes when that is done, or at the latest `drainMs` milliseconds from now, or
    /// `kFaceDrainMs` if `drainMs` is 0 or less. Writes still queued then fail with ECANCELED.
    ///
    /// The protocol receives no more input, but is still told of a failed write and of deadlines while the connection
    /// is open. It is not told when the graceful close completes; `addCloseHook` is for that. Does nothing if the
    /// connection is not open, is already closing, or is being aborted.
    void closeGraceful(int64_t drainMs);
    /// Ends the connection now. What that does depends on the phase:
    ///
    ///   * Open or Draining: calls `ConnProtocol::onCloseAll`, fails the queued writes with ECANCELED and closes the
    ///     fd, without a close_notify. If `reset` is set, a TCP connection is closed with a reset (SO_LINGER with a
    ///     zero timeout). `reset` has no effect on a Unix socket, on Windows, or in the other phases.
    ///   * Connecting, or a client in Handshaking: closes the fd and fails the connect with ECANCELED, which is
    ///     reported unless `cancelConnect` has won.
    ///   * An accepted connection in Handshaking: closes the fd without calling the `beginServer` callback.
    ///   * Idle: marks the connection Closed. Nothing is reported, no close hook runs, and the fd of an accepted
    ///     connection is not closed here.
    ///   * Closed: only makes `aborted` return true.
    void abort(bool reset);
    /// Returns what the TLS handshake negotiated, or null if it has not succeeded or the transport has nothing to
    /// report. The pointer stays valid when the connection closes.
    const TlsInfo* tlsInfo() const { return hasTls_ ? &tls_ : nullptr; }
    /// Makes `hook` run once, on the reactor thread, when the connection closes, or before this returns if it is
    /// already Closed. Hooks that wait for the close run in the order they were added, after the queued writes have
    /// been failed. When `abort` or `startConnect` only marks an Idle connection Closed, the hooks added before do not
    /// run then.
    void addCloseHook(std::function<void(Conn&)> hook);

    // What has happened to each direction.

    /// Returns whether the peer's end of input has been read. It is not noticed once a graceful close has started.
    bool eofSeen() const { return eofSeen_; }
    /// Returns the errno recorded when a read of the open connection failed, or when the reactor could not watch the fd
    /// of the open connection, or 0 if none was recorded.
    int readError() const { return readErr_; }
    /// Returns the reason recorded with `readError` ("read <CODE>"), or an empty string if there is none. A later
    /// failure may change the string referred to.
    const std::string& readErrorReason() const { return readErrReason_; }
    /// Returns the errno recorded when the write direction of the open connection failed, or when the reactor could not
    /// watch the fd of the open connection, or 0 if none was recorded. A `Transport::shutdownWrite` that fails is
    /// recorded only if a `shutdownWrite` callback was waiting for it.
    int writeError() const { return writeErr_; }
    /// Returns the reason of the recorded write error ("write <CODE>"), or an empty string if there is none. A later
    /// failure may change the string referred to.
    const std::string& writeErrorReason() const { return writeErrReason_; }
    /// Returns whether the write direction has ended: the FIN was sent or failed, a write failed, or the connection
    /// failed or was ended by `abort`. It can be false on a Closed connection whose graceful close ran out of time, or
    /// whose connect was cancelled before it started.
    bool writeEnded() const { return writeDone_; }
    /// Returns whether `abort` has been called. When `abort` ends a connection that is connecting or handshaking, it
    /// runs the connect callback and the close hooks before it makes this true.
    bool aborted() const { return aborted_; }
    /// Returns whether a graceful close has been started with `closeGraceful`. It stays true once the connection is
    /// Closed.
    bool closing() const { return closing_; }

    // Face requests. Each is forwarded to the function of the same name of the `FaceProtocol`, whose comment gives the
    // details, while that is the current protocol. Each `req` function is answered with one `ChannelResult` for
    // `channelId` and `token`. Once another protocol has taken over, the answer is ECANCELED with the face-detached
    // reason, which is "socket closed" unless `setFaceDetachedReason` has changed it.

    /// Asks for up to `maxBytes` bytes from the read face.
    void reqRead(uint64_t channelId, uint64_t token, size_t maxBytes);
    /// Asks for `bytes` to be written through the write face.
    void reqWrite(uint64_t channelId, uint64_t token, std::string bytes);
    /// Asks for the write face to be closed: the write direction ends after the queued writes, and reading goes on.
    void reqCloseWrite(uint64_t channelId, uint64_t token);
    /// Asks for the read face to be closed, whether or not the end of input has been reached.
    void reqCloseRead(uint64_t channelId, uint64_t token);
    /// Abandons reading, for a read face that is cancelled or dropped. No SHUT_RD is sent, and no answer is made to
    /// this call itself. Does nothing once another protocol has taken over.
    void readFaceShutdown();
    /// Fails the queued writes and ends the write direction, for a write face that is cancelled or dropped. No answer
    /// is made to this call itself. Does nothing once another protocol has taken over.
    void writeFaceShutdown();
    /// Returns the current protocol if it is a `FaceProtocol`, else null. It is valid until the next `setProtocol`.
    FaceProtocol* face() const { return face_; }
    /// Sets the reason face requests fail with once another protocol has taken over.
    void setFaceDetachedReason(std::string reason) { faceDetachedReason_ = std::move(reason); }

    /// Sets or clears TCP_NODELAY. Returns 0, or the errno of the failure. For a Unix socket, or a connection with no
    /// fd, it does nothing and returns 0. For TCP on Windows it returns ENOTSUP.
    int setNoDelay(bool on);
    /// Turns TCP keep-alive on with an idle time of `seconds`, clamped to the range of `int`, or off when `seconds`
    /// is 0 or less. The idle time is set only where the platform has an option for it. Returns 0, or the errno of
    /// the first option that fails; if that is the idle time, keep-alive stays on. For a Unix socket, or a connection
    /// with no fd, it does nothing and returns 0. For TCP on Windows it returns ENOTSUP.
    int setKeepAlive(int64_t seconds);

    /// Writes the endpoints, peer credentials and TLS details of an established connection into `ev`, with the
    /// `isUnix`, `hasCred` and `hasTls` flags that go with them, and leaves its other members alone.
    ///
    /// For TCP the endpoints come from the socket, and one whose system call fails is left as it was. For Unix they do
    /// not: a client's remote endpoint is the path it connected to and its local one is unnamed, and an accepted
    /// connection's local endpoint is `listenPath`, the listener's path, and its remote one is unnamed. Credentials are
    /// given for Unix sockets on Linux and macOS, when the system provides them. On macOS the process id may be 0.
    void describe(SocketEvent& ev, const std::string& listenPath) const;

    /// Returns whether this is a Unix socket.
    bool isUnix() const { return isUnix_; }
    /// Returns the current phase.
    Phase phase() const { return phase_; }

    void onReady(bool readable, bool writable, bool errorOrHangup) override;
    void onTimer() override;
    /// Aborts the connection. Unlike `abort`, this also closes the fd of an accepted connection that is still Idle.
    void onCloseAll() override;

    // --- Off the reactor thread -------------------------------------------------

    /// Tries to cancel a client's connect. May be called from any thread.
    ///
    /// Returns true if it won: the result will not be reported, neither in a `Connected` event nor to the
    /// `ConnectCallback`, and a command that aborts the `Conn` is given to `IoReactor::submit`. Returns false if the
    /// result had already been claimed, by the reactor, which then reports it, or by an earlier cancel.
    bool cancelConnect();

    Conn(const Conn&) = delete;
    Conn& operator=(const Conn&) = delete;

protected:
    /// Creates an Idle connection with no fd and no transport, whose protocol is a new `FaceProtocol`.
    Conn();

private:
    /// One queued write: the bytes, how many of them the transport has accepted, and whom to tell, which may be null.
    struct OutReq {
        std::string bytes;
        size_t offset = 0;
        std::function<void(int)> done;
    };

    // Client connect.

    /// Fails the connect with errno `err`: the code is its name, and the message "connect <CODE> <target>".
    void connectFailed(int err);
    /// Closes the connection, and then reports a failed connect with `code` and `message`, unless this is not a
    /// client or `cancelConnect` has won.
    void connectFailed(const std::string& code, const std::string& message);
    /// Installs the transport, now that the socket is connected, and starts the handshake.
    void connected();
    /// Advances the handshake, waiting for the readiness it asks for, and finishes or fails it.
    void runHandshake();
    /// Opens the connection after the handshake and reports success: to the `beginServer` callback, the connect
    /// callback, or in a `Connected` event, after which the protocol gets `onOpen`. A client that has been cancelled
    /// is aborted instead.
    void handshakeDone();
    /// Returns the connect target for messages: the path, or "address:port".
    std::string target() const;

    // Open-phase IO.

    /// Does the IO of an open connection: flushes the transport, reads while the protocol wants data, writes the
    /// queue and then ends the write direction if asked, and repeats that while callbacks have asked for more.
    /// `tryRead` and `tryWrite` say which directions are ready, or are worth an attempt. A read that waits for
    /// writability, or a write that waits for readability, follows the other flag. Called while busy, it only records
    /// the request.
    void runIo(bool tryRead, bool tryWrite);
    /// Reads and delivers to the protocol until it stops wanting data, the transport must wait, or input ends or fails.
    void serviceReads();
    /// Sends the queued writes in order, calling the `done` of each one that completes, and then ends the write
    /// direction if that was requested. Stops when the transport must wait or fails.
    void serviceWrites();
    /// Ends an IO step: starts draining if a graceful close has nothing left to send, and otherwise applies the
    /// interest.
    void afterIo();
    /// Asks the reactor for the interest that the current state needs. If the reactor cannot give it, fails both
    /// directions and closes the connection.
    void applyInterest();
    /// Flushes what the transport holds, if anything. A failure ends the write direction like a failed write, unless it
    /// had already ended.
    void flushPending();
    /// Ends the write direction after a failed write: records the error, fails the queue and reports it.
    void writeFailed();
    /// Fails every queued write, then every pending shutdown callback, with `err`.
    void failOutbound(int err);
    /// Calls every pending shutdown callback with `err`.
    void finishShutdown(int err);
    /// Enters the Draining phase, or closes the connection if there is neither input to discard nor output to flush.
    void enterDraining();
    /// Flushes and discards some of what is left, without blocking, and closes the connection when neither is left to
    /// do or the fd cannot be watched.
    void drainStep();
    /// Closes the connection: unregisters it, closes the fd, destroys the transport, cancels the deadlines, fails
    /// what is still queued with ECANCELED and runs the close hooks. The protocol is not told.
    void closeNow();
    /// Destroys the retired protocols if nothing is queued that could call them. Must not be called while a protocol
    /// method is running.
    void reapRetired();
    /// Sets the reactor's timer, of which a handler has only one, to the earliest deadline, or cancels it if there is
    /// none. Does nothing if the `Conn` is not registered.
    void armTimer();
    /// Acts on the passing of the deadline `id`: fails a connect or handshake, ends a graceful close, or tells the
    /// protocol.
    void fireTimer(int id);
    /// Fails the connect of a client with ETIMEDOUT, or reports a failed handshake to the `beginServer` callback.
    void timedOut();
    struct BusyScope;
    /// Calls `f`, which takes no arguments and calls the protocol, and then does the IO that was asked for meanwhile,
    /// if the connection is still open. Called while already busy, it just calls `f`, and the IO is left to the outer
    /// step.
    template <typename F>
    void guarded(F&& f);

    // Set by `makeClient` or `makeAccepted`, and not changed after.
    bool isUnix_ = false;
    bool isClient_ = false;
    ConnectSpec spec_;
    TransportFactory factory_;
    uint64_t token_ = 0;     ///< Client: the resume token for the `Connected` event.
    uint64_t gen_ = 0;       ///< Client: the heap generation for the `Connected` event.

    /// Client: receives the result in place of a `Connected` event, or null. Cleared when the result is reported.
    ConnectCallback connectCb_;

public:
    /// Who has claimed a client's connect result: 0 nobody yet, 1 the reactor, which reports it, 2 `cancelConnect`. It
    /// must be changed only from 0, by compare-and-exchange, so that one side wins. It may be used on any thread.
    std::atomic<int> resolved{0};

private:
    // Reactor thread only.
    int fd_ = -1;
    Phase phase_ = Phase::Idle;
    std::unique_ptr<Transport> transport_;   ///< Null for a client before it has connected, and after `closeNow`.
    std::function<void(Conn&, bool)> serverDone_;   ///< The `beginServer` callback, or null once it is called.
    TlsInfo tls_;
    bool hasTls_ = false;

    std::unique_ptr<ConnProtocol> protocol_;
    FaceProtocol* face_ = nullptr;   ///< `protocol_` if that is a `FaceProtocol`, else null; not an owner.
    std::vector<std::unique_ptr<ConnProtocol>> retired_;   ///< Replaced protocols, kept for their `done` functions.
    std::string faceDetachedReason_;

    std::deque<OutReq> outQ_;
    size_t outBytes_ = 0;                ///< The bytes in `outQ_` that the transport has not accepted.
    bool aboveLow_ = false;              ///< `outBytes_` reached `kLowWatermark`; `onWritable` is due.
    bool shutRequested_ = false;         ///< The write direction is to end, after `outQ_` and when the transport can.
    std::vector<std::function<void(int)>> shutDone_;   ///< Who waits for the requested shutdown.

    bool readOnWrite_ = false;           ///< The last read that had to wait needs the socket writable (TLS).
    bool writeOnRead_ = false;           ///< The last write or shutdown that had to wait needs it readable (TLS).
    bool readDone_ = false;              ///< Nothing more is to be read: end of input, a failure, or given up.
    bool writeDone_ = false;             ///< Nothing more is to be written: see `writeEnded`.
    bool eofSeen_ = false;
    bool closing_ = false;               ///< `closeGraceful` has started a close.
    bool discarding_ = false;            ///< Draining: input is still being discarded.
    bool aborted_ = false;               ///< `abort` was called: see `aborted`.
    bool aborting_ = false;              ///< `abort` is ending an open or draining connection.
    int readErr_ = 0;                    ///< 0: no failure recorded.
    std::string readErrReason_;
    int writeErr_ = 0;                   ///< 0: no failure recorded.
    std::string writeErrReason_;

    bool busy_ = false;                  ///< A `BusyScope` is active: requests for IO are recorded or dropped.
    bool again_ = false;                 ///< IO was asked for while busy.
    bool againRead_ = false, againWrite_ = false;   ///< The directions it was asked for.

    int64_t deadlines_[kMaxTimers] = {};   ///< By timer id, on the `IoReactor::nowMs` clock; 0: none.
    std::vector<std::function<void(Conn&)>> closeHooks_;
};

} // namespace Eco::System

#endif // ECO_SYSTEM_SOCKET_CONN_HPP
