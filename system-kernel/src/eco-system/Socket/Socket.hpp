//===- Socket.hpp - eco/system kernel module Socket (internal) ------------===//
//
// Elm code opens stream sockets and resolves host names through the kernels of `Eco.Kernel.Socket`, and this
// component is what those kernels do when their Tasks run. The steps of connecting and listening are functions of
// their own, which take a `TransportFactory`, so that another kernel can use them over a transport such as TLS.
//
// Three kinds of thread take part. The eco thread runs all Elm code and is the only one that may touch Elm values.
// The reactor thread (`IoReactor`) reads, writes and accepts on the sockets opened here. The worker threads of
// `SysWorkPool` make the system calls that may block: resolving a name, and opening a listening socket.
//
// Each kernel export (SocketExports.cpp) makes a Task with a *body*, a function declared here that is called on the eco
// thread each time the Task runs, and one captured value, the *payload*. A body whose Task cannot finish at once
// *parks* it: it gives the Task's resume closure to the Scheduler in exchange for a token, and takes a hold, which
// keeps the program running, under the same token. The comments below name four ways in which a body completes its
// Task, each by a letter:
//
//   * S (sync): the body returns the finished Task.
//   * P (pool): the body parks the Task and submits a job to `SysWorkPool`. The job's result is turned into the Task's
//     outcome on the eco thread.
//   * R (reactor): the body parks the Task to wait for work that was submitted to the reactor. The Task is completed
//     when the `SocketEvent` that reports the outcome is dispatched by `SocketTables`.
//   * A (accept): the body parks the Task in a listener's table entry until a connection is delivered to it.
//
// An R or A body that finds nothing to wait for completes the Task before it returns, without parking it.
//
// The connections and listeners themselves are `Conn` and `ListenerHandler` objects on the reactor thread. Elm code
// names them by integer ids, which the tables of `SocketTables` map to their entries on the eco thread.
//
// A listen has two halves. `tcpListenOn` or `unixListenOn` runs on a worker and produces a `ListenResult`, which owns
// the new socket. `completeListen` then runs on the eco thread and hands the socket to a new `ListenerHandler`. A
// result that is destroyed before that closes its socket, and tries to remove the Unix socket file it created.
//
// On Windows nothing here opens a socket. The connect and listen kernels fail with ENOTSUP, as does the lookup of a
// name that is not empty. The kernels that take an id find no entry and behave as they do for an unknown id.
//
//===----------------------------------------------------------------------===//

#ifndef ECO_SYSTEM_SOCKET_SOCKET_HPP
#define ECO_SYSTEM_SOCKET_SOCKET_HPP

#include "eco-system/Core/Core.hpp"
#include "eco-system/Socket/Conn.hpp"
#include "eco-system/Socket/SocketEvents.hpp"

#include <cstdint>
#include <string>

namespace Eco::System {

// --- Building blocks (eco thread unless noted) ---------------------------------

/// Returns whether socket IO is available, that is, whether the IO reactor started (`IoReactor::ok`). If it did not,
/// nothing submitted to it ever runs, so a kernel that would wait for the reactor must check this first, and fail with
/// `socketIoUnavailable`. Creates the reactor on the first call. May be called from any thread.
bool socketIoAvailable();

/// Returns a Task that fails with the FErr for socket IO that is not available: the code `kReactorUnavailableCode`, and
/// a message made of `op`, that code and `kReactorUnavailableMessage`. `op` names the operation and must not be null.
/// A GC point.
HPointer socketIoUnavailable(const char* op);

/// Starts a client connect to `spec` over a transport built by `factory` (null for the plain transport), and returns
/// the Task's kill handle. R mode.
///
/// It must be called from a `makeAsyncBinding` body inside `ECO_SYSTEM_ASYNC_GUARD`, with that guard's `resume`,
/// `token` and `counted`, before `resume` has been parked or called. Without socket IO (`socketIoAvailable`) it
/// completes the Task at once with `socketIoUnavailable` and returns `()`.
///
/// Otherwise it parks `resume`, which takes a hold, and sets `token` to the resume token and `counted` to true. If a
/// later step throws, no connect has been left registered or submitted, so the guard can fail the Task and release the
/// hold. The Task is completed when `SocketTables` dispatches the connect's `Connected` event, with the new connection
/// or with the connect's FErr. Killing the Task runs `cancelPendingConnect`.
HPointer socketStartConnect(ConnectSpec spec, TransportFactory factory, HPointer& resume,
                            uint64_t& token, bool& counted);

/// Starts a client connect to `spec` over a transport built by `factory` (null for the plain transport), for a Task
/// whose resume is already parked under `token`, with its hold. Must be called on the eco thread.
///
/// Once it has returned, the dispatch of the connect's `Connected` event completes the Task and releases the hold.
/// `cancelPendingConnect(token)` cancels the connect, so from then on the Task's kill handle must call that.
///
/// It throws if the connect cannot be started, as when socket IO is not available. Nothing is then left registered or
/// submitted, and the resume and the hold are still the caller's.
void socketContinueConnect(ConnectSpec spec, TransportFactory factory, uint64_t token);

/// The sole owner of a listening socket and of the Unix socket file it created.
///
/// When a `ListenFd` is reset or destroyed, it closes `fd` if that is not negative and removes the file at
/// `createdPath` if that is not empty, whatever file is there by then. Failures are ignored, and on Windows neither is
/// done. To hand the socket on without closing it, set `fd` to -1 and clear `createdPath`, as `completeListen` does.
///
/// A `ListenFd` can be moved but not copied. Moving hands both over, and the moved-from object owns nothing. Nothing
/// ties it to a thread.
struct ListenFd {
    int fd = -1;               ///< The owned descriptor, or -1 for none.
    std::string createdPath;   ///< The file to remove on reset, or empty for none.

    /// Creates a `ListenFd` that owns nothing.
    ListenFd() = default;
    /// Takes over what `o` owns, leaving `o` owning nothing.
    ListenFd(ListenFd&& o) noexcept;
    /// Releases what this object owns, as `reset` does, then takes over what `o` owns, leaving `o` owning nothing.
    /// Does nothing when `o` is this object.
    ListenFd& operator=(ListenFd&& o) noexcept;
    ListenFd(const ListenFd&) = delete;
    ListenFd& operator=(const ListenFd&) = delete;
    ~ListenFd();
    /// Closes the socket and removes the file as the type comment describes, and leaves the object owning nothing.
    void reset();
};

/// The outcome of the blocking half of a listen: the listening socket, or why there is none.
///
/// A `code` that is not empty means that the listen failed. `owned` then holds nothing, and `isUnix` and `bound` mean
/// nothing. These are conventions that `tcpListenOn` and `unixListenOn` keep; nothing enforces them.
struct ListenResult {
    ListenFd owned;
    bool isUnix = false;
    SockEndpoint bound;   ///< The address the socket is bound to.
    /// The FErr of a failed listen. `code` is an errno name, and `message` is "listen", the code and what was to be
    /// listened on, with spaces between them.
    std::string code, message;
};

/// Opens a non-blocking TCP socket listening on `address` and `port`, and returns it in a `ListenResult`.
///
/// `address` must be an IP address that `inetToSockaddr` accepts; a host name fails with EINVAL. A `port` of 0 has the
/// system choose one. `backlog` is clamped to 1..65535. SO_REUSEADDR is set, and for an IPv6 address IPV6_V6ONLY is set
/// to `ipv6Only`; a failure to set either is ignored. The socket is close-on-exec, as `socketCloexec` makes it.
///
/// `bound` holds the address and port that getsockname reports, so it gives the port that was chosen. If they cannot
/// be read, it holds `address` and `port`. A failure is reported in the result, whose message ends in `address:port`
/// whichever step failed. On Windows it always fails, with ENOTSUP.
///
/// It touches no Elm value, so it may run on any thread.
ListenResult tcpListenOn(const std::string& address, int64_t port, int64_t backlog, bool ipv6Only);

/// Opens a non-blocking Unix domain socket listening at `path`, with a backlog of 511, and returns it in a
/// `ListenResult`.
///
/// A path that `unixSockaddr` rejects fails with the errno it returns. If `lstat` finds something at `path`, a symbolic
/// link included, the listen fails with EADDRINUSE, unless `removeExisting` is set and it is a socket. The listen then
/// tries to remove that socket, even if a program still listens on it. When `mode` is not negative, the new file's
/// permissions are set to `mode & 07777` before the socket listens, so no client can connect before they apply. The
/// socket is close-on-exec, as `socketCloexec` makes it.
///
/// Once the socket is bound, the result owns the file, so a failure after that also tries to remove it. A failure is
/// reported in the result, whose message ends in `path` whichever step failed. On Windows it always fails, with
/// ENOTSUP.
///
/// It may block on the file system. It touches no Elm value, so it may run on any thread.
ListenResult unixListenOn(const std::string& path, bool removeExisting, int64_t mode);

/// Finishes a listen: opens a listener over the socket in `r`, and returns a Task that succeeds with it as
/// `( id, bound )`. A GC point, for the eco thread only.
///
/// If `r` holds a failure, the Task fails with its FErr instead, and without socket IO (`socketIoAvailable`) it fails
/// with `socketIoUnavailable`. `r` is not changed in either case, so it still owns its socket, if it has one.
///
/// On success a new `ListenerHandler`, built with `factory` (null for the plain transport), owns the socket and the
/// file, and `r` owns nothing. The listener has a new id and a `ListenerEntry`, and is started on the reactor. An open
/// listener takes no hold of its own. It accepts no connection until an accept or a subscription asks for one.
HPointer completeListen(ListenResult& r, TransportFactory factory);

// --- Kernel bodies ---------------------------------------------------------------
//
// The bodies of the Tasks that the exports in SocketExports.cpp make. That file gives the layout of each payload,
// which is `captured`: a heap word where it is an `HPointer`, and a raw Int, the id, where it is a `uint64_t`.
// `resume` is the Task's resume closure. A body that takes one returns the Task's kill handle, or `()` if it has none.
// Killing a Task that has none stops nothing: the operation goes on, and only its result is lost.
//
// All of them must be called on the eco thread and are GC points. An exception inside one fails the Task with an FErr
// whose code is EIO, except in `socketCloseBody` and `socketResetBody`. Their Tasks cannot fail, so there it ends the
// process.

/// Resolves the host name `captured` and completes the Task with its addresses as text, in the order the resolver gave
/// them, without duplicates. P mode. Killing the Task runs `SysWorkPool::cancel`, which drops a lookup that has not
/// started.
///
/// Only IPv4 and IPv6 addresses are kept, and the scope of an IPv6 address follows a '%'. A name that contains a NUL is
/// looked up only as far as that. An empty name fails with ENOTFOUND without a lookup. If the resolver succeeds but
/// gives no such address, the lookup also fails with ENOTFOUND. A resolver failure has the code that `gaiCode` gives
/// it. The message is "getaddrinfo", the code and the whole name, with spaces between them, except for ENOTSUP on
/// Windows.
HPointer socketLookupBody(HPointer captured, HPointer resume);
/// Connects to a TCP address over the plain transport and completes the Task with the connection, as
/// `socketStartConnect` describes. A negative timeout counts as 0, which is no limit. R mode.
HPointer socketTcpConnectBody(HPointer captured, HPointer resume);
/// Connects to the Unix socket at the path `captured` over the plain transport and completes the Task with the
/// connection, as `socketStartConnect` describes. There is no time limit. R mode.
HPointer socketUnixConnectBody(HPointer captured, HPointer resume);
/// Listens on a TCP address with `tcpListenOn` and completes the Task through `completeListen`, over the plain
/// transport. P mode. There is no kill handle, so if the Task is killed while it waits the listener is still opened,
/// and no Elm code has its id.
HPointer socketTcpListenBody(HPointer captured, HPointer resume);
/// Listens at a Unix socket path with `unixListenOn` and completes the Task through `completeListen`, over the plain
/// transport. P mode. There is no kill handle, with the same consequence as for `socketTcpListenBody`.
HPointer socketUnixListenBody(HPointer captured, HPointer resume);
/// Accepts one connection on the listener whose id is `captured`, and completes the Task with it. A mode.
///
/// An unknown or closing listener fails the Task at once with ECANCELED. If the listener holds connections that have
/// not been delivered, the oldest completes the Task at once. Otherwise the Task is parked on the listener, taking a
/// hold, and the listener is given credit to accept one more connection. `SocketTables` completes it when it delivers
/// a connection to it, and it fails with ECANCELED if the listener closes first. Killing the parked Task runs
/// `cancelParkedAccept`.
HPointer socketAcceptBody(uint64_t captured, HPointer resume);
/// Closes the listener whose id is `captured`, and completes the Task when it has closed. R mode.
///
/// An unknown id succeeds at once, so closing a listener again is harmless. Otherwise the Task is parked, taking a
/// hold, until the listener's `ListenerClosed` event is dispatched. By then its socket is closed, and the file at the
/// Unix socket path it owned is removed unless the removal failed.
///
/// The first call for a listener marks it closing, has the connections it holds undelivered aborted, asks it to close,
/// and fails its parked accepts with ECANCELED. A later call only waits. There is no kill handle.
HPointer socketCloseListenerBody(uint64_t captured, HPointer resume);
/// Asks the reactor to abort the connection whose id is `captured`, as `Conn::abort` describes, and returns a Task that
/// has succeeded with `()`. The Task does not wait for the abort, which happens later, on the reactor thread. Output
/// still queued is not sent. An unknown id is ignored. S mode.
HPointer socketCloseBody(uint64_t captured);
/// Does what `socketCloseBody` does, but with the `reset` of `Conn::abort` set, which closes a TCP connection with a
/// reset. S mode.
HPointer socketResetBody(uint64_t captured);
/// Sets or clears TCP_NODELAY on a connection as `Conn::setNoDelay` does, and completes the Task when that is done. R
/// mode.
///
/// An unknown id or a Unix connection succeeds at once, and nothing is set. A failure has the errno's name as its code
/// and "setsockopt" and that name as its message. There is no kill handle.
HPointer socketSetNoDelayBody(HPointer captured, HPointer resume);
/// Sets TCP keep-alive on a connection as `Conn::setKeepAlive` does, and completes the Task when that is done. R mode.
///
/// It treats ids and failures as `socketSetNoDelayBody` does, and has no kill handle either.
HPointer socketSetKeepAliveBody(HPointer captured, HPointer resume);
/// Returns a Task that succeeds with the `( pid, uid, gid )` of the peer of the Unix connection whose id is `captured`,
/// as they were read when the connection was made. S mode.
///
/// The Task fails with EINVAL for an unknown id or a connection that is not Unix, and with ENOTSUP for a Unix
/// connection whose credentials the system did not provide.
HPointer socketPeerCredentialsBody(uint64_t captured);

} // namespace Eco::System

#endif // ECO_SYSTEM_SOCKET_SOCKET_HPP
