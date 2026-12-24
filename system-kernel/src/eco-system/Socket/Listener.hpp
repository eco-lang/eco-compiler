//===- Listener.hpp - A listening stream socket on the IoReactor ----------===//
//
// A program that accepts connections faster than it takes them has to store the surplus. This component avoids that: it
// is a listening stream socket, TCP or Unix, that accepts a connection only while there is demand for one. The others
// wait in the kernel's queue, as far as it has room.
//
// A `ListenerHandler` is the `IoHandler` of one listening fd. It accepts connections, wraps each one in a `Conn`, runs
// the connection's transport handshake, and hands on the connections whose handshake succeeds. It knows nothing of TLS:
// a `TransportFactory` given at construction builds the transport of each accepted connection, and without one the
// transport is plain.
//
// A connection is handed on in one of two ways, and the way also decides what counts as demand:
//
//   * In *event mode*, the default, it is posted to the eco thread as a `SocketEvent` of kind `Accepted`, which carries
//     the `Conn`. Demand is *credit*, the number of connections still wanted, which `addCredit` raises or lowers, or
//     else *unlimited*, set by `setUnlimited`, which wants every connection whatever the credit. If there is credit
//     when a connection is accepted, one is reserved for it, and is given back if the handshake fails.
//   * In *callback mode*, set by `setCallbackMode`, a `ProtocolFactory` called on the reactor thread gives it a
//     protocol, or returns null, which aborts the connection. No event is posted. Credit and unlimited have no effect.
//     There is demand while the number of open connections is below a maximum, or always if no maximum is given. A
//     connection counts as open from when it is accepted, its handshake included, until its fd is closed.
//
// In both modes at most `kMaxHandshakes` connections are in their handshake at once, and nothing is accepted while that
// many are. The listener has the reactor watch its fd only while it may accept. A plain handshake completes at once.
// With a transport factory a handshake has `kHandshakeTimeoutMs` to complete. A connection whose handshake fails or
// runs out of time is aborted, and nothing is reported.
//
// Some failures to accept leave the fd readable, such as having no file descriptors left. Trying again at once would
// spin, so the listener makes a *backoff pause*: it accepts nothing for `kBackoffMs`. Every accept failure does this
// except EAGAIN and EWOULDBLOCK, which mean that no connection is waiting, and ECONNABORTED, EPROTO and EINTR, after
// which it tries again at once. A failure to change the fd's interest does it too.
//
// Closing aborts the connections still in their handshake, unregisters the listener, closes the fd and unlinks the Unix
// path if the listener owns it. Connections already handed on are not affected. In event mode a `SocketEvent` of kind
// `ListenerClosed` is posted after all that, so that whoever receives it can listen on the same address again.
//
//===----------------------------------------------------------------------===//

#ifndef ECO_SYSTEM_SOCKET_LISTENER_HPP
#define ECO_SYSTEM_SOCKET_LISTENER_HPP

#include "eco-system/Core/IoReactor.hpp"
#include "eco-system/Socket/Conn.hpp"

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace Eco::System {

/// A listening stream socket that accepts connections on demand, as the file comment describes.
///
/// A `ListenerHandler` must be held by `std::shared_ptr`, and cannot be copied. It owns its listening fd, and the file
/// at its Unix path if the constructor is told so. `close` and `onCloseAll` release both, and so does the destructor if
/// the listener was never registered with the reactor. Once `start` has registered it, the reactor keeps it alive until
/// it is closed. It keeps each connection alive until the connection's handshake ends or the listener closes.
///
/// Nothing here takes a lock. Every member function must be called on the reactor thread, `openConnections` included,
/// with these exceptions: the constructor and the destructor may run on any thread, and another thread may call
/// `setCallbackMode` before it submits `start`.
class ListenerHandler final : public IoHandler {
public:
    /// The largest number of connections of one listener that may be in their transport handshake at once.
    static constexpr int kMaxHandshakes = 64;
    /// The time in milliseconds that a handshake may take when the listener has a transport factory.
    static constexpr int64_t kHandshakeTimeoutMs = 120000;
    /// The length in milliseconds of a backoff pause.
    static constexpr int64_t kBackoffMs = 100;

    /// Creates a listener, in event mode, over `fd`, which it owns from now on. `fd` must be listening and should be
    /// non-blocking, because the listener accepts until nothing is waiting. Nothing is accepted until `start`.
    ///
    /// `listenerId` and `gen` are the owner id and the heap generation that the listener's events carry. `isUnix` says
    /// whether `fd` is a Unix socket. `unixPath` is then the path it listens on, which `Accepted` events give as the
    /// local endpoint, and `ownsPath` makes the listener unlink that path when it closes. `factory` is called on the
    /// reactor thread to build the transport of each accepted connection. If it is null, or returns null, the transport
    /// is plain. The listener keeps `factory` for the rest of its own life, so whatever `factory` refers to must last
    /// as long.
    ListenerHandler(int fd, int64_t listenerId, uint64_t gen, bool isUnix, std::string unixPath,
                    bool ownsPath, TransportFactory factory);
    ~ListenerHandler() override;

    /// A function that builds the protocol of an accepted connection in callback mode.
    ///
    /// It is called on the reactor thread, once for each connection whose handshake succeeds, and must not touch the
    /// Elm heap. The connection is open, and owns the protocol that the function returns. A null result aborts the
    /// connection.
    using ProtocolFactory = std::function<std::unique_ptr<ConnProtocol>(Conn&)>;
    /// Puts the listener in callback mode, where `factory`, which must not be empty, builds the protocol of each
    /// connection. The listener accepts only while fewer than `maxConnections` of its connections are open, or without
    /// that limit if `maxConnections` is negative. Must be called before `start`.
    ///
    /// The listener keeps `factory` for the rest of its own life, so whatever `factory` refers to must last as long.
    void setCallbackMode(ProtocolFactory factory, int64_t maxConnections);

    // --- Reactor thread ------------------------------------------------------

    /// Returns how many connections that this listener accepted in callback mode are open, those in their handshake
    /// included. In event mode it returns 0. It is meant for tests and diagnostics.
    int64_t openConnections() const { return open_; }
    /// Registers the listener with the reactor, and begins to accept if there is demand. Does nothing if the listener
    /// is closed or already registered.
    void start();
    /// Adds `n`, which may be negative, to the credit. A result below 0 becomes 0, as can happen when the credit being
    /// taken back is already reserved for a connection. Does nothing once the listener is closed.
    void addCredit(int64_t n);
    /// Sets whether the listener wants every connection, whatever its credit. Does nothing once the listener is closed.
    void setUnlimited(bool on);
    /// Closes the listener as the file comment describes. In event mode every call posts a `ListenerClosed`, even if
    /// the listener is closed already or was never started.
    void close();

    /// Accepts waiting connections, as the file comment describes. The arguments are not used.
    void onReady(bool readable, bool writable, bool errorOrHangup) override;
    /// Ends the backoff pause.
    void onTimer() override;
    /// Does the same as `close`.
    void onCloseAll() override;

    ListenerHandler(const ListenerHandler&) = delete;
    ListenerHandler& operator=(const ListenerHandler&) = delete;

private:
    /// Returns whether a connection may be accepted now: the listener is not closed or in a backoff pause, fewer than
    /// `kMaxHandshakes` handshakes are running, and there is demand.
    bool canAccept() const;
    /// Makes the reactor watch the fd for readability if `canAccept` returns true, and stop watching it if not. If that
    /// fails, starts a backoff pause unless one is running. Does nothing if the listener is not registered.
    void updateInterest();
    /// Accepts connections and begins their handshakes, until `canAccept` returns false, none is waiting, or a failure
    /// starts a backoff pause. Does nothing on Windows.
    void acceptLoop();
    /// Deals with connection `c` when its handshake has ended: hands it on if `ok` is set, and otherwise aborts it and
    /// gives back its credit. Also aborts it if the listener has closed or the `ProtocolFactory` returns null.
    void established(Conn& c, bool ok);
    /// Closes the listener if it is open. Then, open or not before, posts `ListenerClosed` if `post` is set and the
    /// listener is in event mode.
    void closeNow(bool post);
    /// Counts one open connection fewer, and calls `updateInterest`, because that may make room for another. Called in
    /// callback mode when an accepted connection closes its fd.
    void connClosed();

    int fd_;   ///< -1 once closed.
    const int64_t listenerId_;
    const uint64_t gen_;
    const bool isUnix_;
    const std::string unixPath_;
    bool ownsPath_;   ///< Cleared on closing, when the path has been unlinked.
    TransportFactory factory_;   ///< Null for the plain transport.

    // Callback mode, set before `start`
    ProtocolFactory protocolFactory_;   ///< Empty in event mode.
    int64_t maxConnections_ = -1;       ///< Negative for no limit.

    // Changed on the reactor thread only
    int64_t open_ = 0;                ///< The open connections, counted in callback mode only.
    int64_t credit_ = 0;              ///< Never negative. Does not include reserved credit.
    bool unlimited_ = false;
    bool backoff_ = false;            ///< Whether a backoff pause is running; `onTimer` ends it.
    bool closed_ = false;
    /// An accepted connection whose handshake has not ended.
    struct Handshake {
        std::shared_ptr<Conn> conn;
        bool reserved;   ///< Whether a credit is reserved for it.
    };
    std::vector<Handshake> handshaking_;
};

} // namespace Eco::System

#endif // ECO_SYSTEM_SOCKET_LISTENER_HPP
