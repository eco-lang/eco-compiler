//===- SocketEvents.hpp - Socket results to the eco thread ----------------===//
//
// Sockets are served on the reactor thread (`IoReactor`), but the tasks and subscriptions waiting for their results
// belong to the eco thread, which alone may touch the Elm heap. This component carries results from one to the other.
//
// A result is a `SocketEvent`, a plain record with no Elm heap pointer in it. Any thread may post one. All events go
// through one queue, which a drain on the eco thread empties in the order they were posted, handing each event to the
// dispatch function registered for its kind. The queue serves TCP, Unix domain and UDP sockets. It does not carry
// stream data, which travels as `ChannelResult`s (`ByteChannel.hpp`), nor the events of the HTTP server and of
// WebSockets, which have queues of their own.
//
// Heap generation: an event names what it is for by number, a resume token or the id of a listener or UDP socket, and
// those numbers mean nothing once the Elm heap has been reset. Every event therefore carries `gen`, the heap generation
// that was current when the operation, or the socket that reports it, was created. An event of another generation than
// the current one is an orphan. The drain does not dispatch it, and only aborts the connection it carries, if any. It
// resumes no task and releases no hold, because the Scheduler voided those at the reset.
//
// Socket work: `requestSocketWork` asks the drain to call a function on its next pass. It is for code on the eco thread
// that has found something to deliver at a point where it must not run Elm code itself, such as an effect manager in
// the middle of handling its subscriptions.
//
//===----------------------------------------------------------------------===//

#ifndef ECO_SYSTEM_SOCKET_SOCKET_EVENTS_HPP
#define ECO_SYSTEM_SOCKET_SOCKET_EVENTS_HPP

#include <cstdint>
#include <memory>
#include <string>

namespace Eco::System {

class Conn;

/// A socket's local or remote address, as the Elm side receives it.
///
/// `kind` 0 is an Internet address: `text` is the numeric address and `port` the port. `text` may be empty if
/// the address could not be read. `kind` 1 is a Unix domain address: `text` is the path, or empty if none was
/// recorded, and `port` is 0. Nothing enforces this pairing.
struct SockEndpoint {
    int kind = 0;
    std::string text;
    int64_t port = 0;
};

/// The process id, user id and group id of the peer of a Unix domain connection, as the system reports them. On macOS
/// `pid` is 0 if only the process id could not be read.
struct Cred {
    int64_t pid = 0, uid = 0, gid = 0;
};

/// What a completed TLS handshake negotiated: the protocol version, the ALPN protocol and the cipher, as text. `alpn`
/// is empty if no ALPN protocol was agreed.
struct TlsInfo {
    std::string protocol, alpn, cipher;
};

/// One socket result on its way to the eco thread.
///
/// Which members mean something depends on `kind`. The record holds no Elm heap pointer, so it may be built on any
/// thread and may outlive a heap reset.
struct SocketEvent {
    /// The kind of result, which selects the dispatch function. `Connected` reports the end of a connect, failed or
    /// not, and `OpDone` the end of some other operation that a task waits for and that yields no value, such as
    /// setting an option. `Count_` is not a kind and must not be posted: it stays last, so that its value is the
    /// number of kinds.
    enum class Kind : uint8_t { Connected, Accepted, Datagram, OpDone, ListenerClosed, UdpClosed, Count_ };
    /// The number of kinds, `Count_` excluded.
    static constexpr int kKinds = static_cast<int>(Kind::Count_);

    Kind kind = Kind::OpDone;
    uint64_t gen = 0;                ///< The heap generation the result belongs to.
    uint64_t token = 0;              ///< Connected, OpDone: the waiting task's resume token, which is also its hold.
    int64_t ownerId = 0;             ///< Listener id (Accepted, ListenerClosed) or UDP socket id (Datagram, UdpClosed).
    /// Connected, OpDone: whether the operation failed. `code`, the name of the error, and `message` then describe it.
    bool failed = false;
    std::string code, message;
    /// Accepted, and a Connected that succeeded: the connection. Null otherwise.
    std::shared_ptr<Conn> conn;
    /// The two ends of `conn`. For a Datagram, `remote` is the sender and `local` is not set.
    SockEndpoint local, remote;
    Cred cred;
    bool hasCred = false;            ///< Whether `cred` is set. It can be false for a Unix domain connection too.
    TlsInfo tls;
    bool hasTls = false;             ///< Whether `tls` is set, which it is for a connection that uses TLS.
    bool isUnix = false;             ///< Connected, Accepted: whether `conn` is a Unix domain connection.
    std::string data;                ///< Datagram: the payload.
};

/// Makes the drain part of the Scheduler's event loop, and creates the reactor if there is none yet
/// (`IoReactor::instance`), the first time it is called; later calls do nothing. It also registers a stop hook, so that
/// when the event loop returns after a requested stop, the handlers still registered with the reactor are closed
/// (`IoReactor::closeAll`), those of other services included.
///
/// Must be called on the eco thread, and before any other thread posts an event: the first use of the queue may create
/// the Scheduler, which must happen on the eco thread.
void ensureSocketEvents();

/// Queues `ev` for the drain and wakes the event loop. May be called on any thread once `ensureSocketEvents` has
/// returned, but not while holding the Scheduler's lock, which waking the loop takes.
void postSocketEvent(SocketEvent ev);

/// A function that handles the events of one kind. The drain calls it on the eco thread, once for each event of that
/// kind that is not an orphan. It may run Elm code and may move from the event, which belongs to the drain and must not
/// be referred to after the call. It is responsible for everything the event stands for: the task and the hold behind
/// `token`, and `conn`.
///
/// It returns whether the drain must call `Scheduler::drain` before it takes the next event, which is so when it has
/// resumed a task or delivered a message and has not called `Scheduler::drain` since. An exception that escapes it ends
/// the process (`reportFatal`).
using SocketEventDispatchFn = bool (*)(SocketEvent& ev);

/// Makes `fn` the dispatch function for events of `kind`, which must not be `Count_`, in place of any earlier one. With
/// none set, or a null `fn`, the drain treats events of that kind as orphans, so a task waiting for one is not resumed
/// and its hold is not released. Must be called on the eco thread.
void setSocketEventDispatch(SocketEvent::Kind kind, SocketEventDispatchFn fn);

/// A function the drain calls once, on the eco thread, for `requestSocketWork`. It may run Elm code. The drain does not
/// call `Scheduler::drain` after it, so it must do so itself if it resumes a task or delivers a message. An exception
/// that escapes it ends the process (`reportFatal`).
using SocketWorkFn = void (*)();

/// Asks the drain to call `fn`, which must not be null, on its next pass, before that pass takes any event. However
/// often it is requested before then, it is called once. A request made during a pass is served by a later one, and a
/// heap reset does not cancel a request. Must be called on the eco thread. It does not wake the event loop, which looks
/// for requested work before it sleeps.
void requestSocketWork(SocketWorkFn fn);

/// Returns the current heap generation (`Allocator::heapGeneration`), for the `gen` of an event. It must not be called
/// while another thread resets the heap, so code on other threads uses a value read earlier on the eco thread.
uint64_t currentHeapGeneration();

/// Runs one pass of the drain: calls the requested socket work, then takes events until the queue is empty, those
/// posted meanwhile included. This is the drain that `ensureSocketEvents` adds to the event loop, and it may also be
/// called directly. It may run Elm code. Must be called on the eco thread.
void socketEventsDrain();

} // namespace Eco::System

#endif // ECO_SYSTEM_SOCKET_SOCKET_EVENTS_HPP
