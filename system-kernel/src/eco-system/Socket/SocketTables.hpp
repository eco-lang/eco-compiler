//===- SocketTables.hpp - Eco-thread socket tables and delivery -----------===//
//
// Elm code opens stream sockets and waits for things to happen on them, while the sockets themselves are driven by
// `IoReactor` on another thread. This component is the record that joins the two: the stream listeners and connections
// opened for Elm code, and the tasks waiting on them. UDP sockets, HTTP servers and WebSockets have tables of their
// own. The record is used on the eco thread only, the thread that runs Elm code, and so nothing here takes a lock. What
// happens on the reactor arrives as `SocketEvent`s, and this component supplies the functions that handle the stream
// socket events among them. What is asked of the reactor is submitted to it as a command.
//
// A waiting task is known by its resume token, the number under which the Scheduler keeps the closure that resumes it.
// The tables hold tokens, ids and C++ objects, and no Elm heap values. There are three tables, in `SocketTables`:
//   * Listeners, by listener id. A `ListenerEntry` keeps the reactor's `ListenerHandler`, the endpoint it is bound to
//     and what is waiting on it. A *parked accept* is an `accept` task waiting for a connection. The *held FIFO* is
//     the accepted connections that nobody has taken yet. A listener is *closing* once a `closeListener` task has
//     started on it; the resume tokens of those tasks are its *close tokens*, and they are completed when the reactor
//     reports the listener closed.
//   * Connections, by connection id. To *materialize* a connection is to give an accepted or connected `Conn` an id,
//     a `ConnEntry` and two streams, one to read it and one to write it. Each stream owns a *face*, a channel over
//     one direction of the `Conn`, and the entry is erased when the second face is destroyed.
//   * *Pending connects*, by the resume token of the connecting task, so that killing the task can find the `Conn`.
//
// Delivery. An accepted connection joins the end of its listener's held FIFO, and the FIFO is then served from the
// front. Each connection goes to the oldest parked accept, or, when none is parked, to every `onConnection`
// subscription to the listener; with neither, it stays held. An `accept` that starts while connections are held takes
// the oldest at once. The FIFO has no limit of its own: what keeps it short is that a `ListenerHandler` accepts only
// as many connections as it has been asked for. A closing listener delivers nothing: its parked accepts fail, and the
// connections it still held are aborted.
//
// Holds. A hold keeps the program running while something can still happen; `Liveness.hpp` has the rules. Each task
// waiting in the tables holds by its resume token. An open listener takes one hold more, its *subscription hold*, while
// an `onConnection` subscription names it. An open listener with no task or subscription, a held connection and a
// materialized connection hold nothing, so none of them keeps the program running.
//
// Heap generations. The tables belong to one heap generation, the number `currentHeapGeneration` returns. The first use
// after a heap reset closes every listener of the old heap, aborts the connections in the tables, cancels the pending
// connects that have no result yet, and empties the tables. The old holds are void by then, so there is nothing to
// release. Ids are not reused after a reset.
//
//===----------------------------------------------------------------------===//

#ifndef ECO_SYSTEM_SOCKET_SOCKET_TABLES_HPP
#define ECO_SYSTEM_SOCKET_SOCKET_TABLES_HPP

#include "eco-system/Core/Core.hpp"
#include "eco-system/Socket/Conn.hpp"
#include "eco-system/Socket/Listener.hpp"
#include "eco-system/Socket/SocketEvents.hpp"

#include <cstdint>
#include <deque>
#include <memory>
#include <unordered_map>
#include <vector>

namespace Eco::System {

/// One open or closing listener, with the tasks and connections waiting on it.
///
/// Plain data. Every token in `parkedAccepts` and `closeTokens` names a hold, and whoever takes one out must see that
/// the hold is released. Once `closing` is set, `parkedAccepts` and `held` are to stay empty.
struct ListenerEntry {
    std::shared_ptr<ListenerHandler> handler;
    SockEndpoint bound;
    std::deque<uint64_t> parkedAccepts;   ///< Resume tokens of parked accepts, oldest first.
    std::deque<SocketEvent> held;         ///< The held FIFO: `Accepted` events not yet delivered, oldest first.
    HoldToken subHold = kNoHold;          ///< The subscription hold, or `kNoHold` when none is taken.
    bool subscribed = false;              ///< The value last sent to the handler's `setUnlimited`; false before any.
    bool closing = false;                 ///< Set once a `closeListener` task has started; never cleared.
    std::vector<uint64_t> closeTokens;    ///< Tokens of the `closeListener` tasks to complete when it has closed.
};

/// One materialized connection: the `Conn`, the streams over it, and what was learnt when it was made.
///
/// Plain data. An entry does not show that the connection is still open: it lasts until both faces are destroyed or the
/// tables are reset.
struct ConnEntry {
    std::shared_ptr<Conn> conn;
    int64_t readableId = 0, writableId = 0;   ///< Stream ids of the readable and the writable stream.
    Cred cred;                                ///< The peer's credentials; meaningful only if `hasCred` is set.
    bool hasCred = false;
    TlsInfo tls;                              ///< What the handshake negotiated; meaningful only if `isTls` is set.
    bool isTls = false;
    bool isUnix = false;
    int facesAlive = 2;                       ///< How many of the two faces have not yet been destroyed.
};

/// The eco thread's socket tables for one heap generation, as the file comment describes.
///
/// Plain data, reached through `socketTables`. The two counters give the next id to use. They are not reset with the
/// tables, so an id is not reused within the process.
struct SocketTables {
    std::unordered_map<int64_t, ListenerEntry> listeners;
    std::unordered_map<int64_t, ConnEntry> conns;
    std::unordered_map<uint64_t, std::shared_ptr<Conn>> pendingConnects;   ///< By the connecting task's resume token.
    int64_t nextListenerId = 1;
    int64_t nextConnId = 1;
    uint64_t gen = 0;    ///< The heap generation the tables belong to; meaningful only once `init` is set.
    bool init = false;   ///< Set by the first call of `socketTables`.
};

/// Returns the tables of the current heap generation, first closing and emptying those of an earlier one, as the file
/// comment describes. The reference is valid for the rest of the process's life. Eco thread only.
SocketTables& socketTables();

/// Returns the entry of listener `id`, or null if there is none. Eco thread only.
///
/// The pointer is valid until the listener's `ListenerClosed` event is dispatched or the tables are reset. Look the
/// entry up again after running Elm code, rather than rely on neither having happened.
ListenerEntry* findListener(int64_t id);

/// Returns the entry of connection `id`, or null if there is none. Eco thread only.
///
/// The pointer is valid until the connection's second face is destroyed or the tables are reset. Elm code can end the
/// streams and so destroy the faces, so look the entry up again after running any.
ConnEntry* findConn(int64_t id);

/// Sets up the socket event queue (`ensureSocketEvents`) and, on the first call, installs the dispatch functions for
/// `Connected`, `Accepted`, `OpDone` and `ListenerClosed` events. Must be called before anything that can post such an
/// event is started, because an event without a dispatch function is discarded. Eco thread only.
void ensureSocketTables();

/// Materializes the connection carried by `ev`, an `Accepted` or a successful `Connected` event, and returns its new
/// connection id.
///
/// The `ConnEntry` takes the event's credentials, TLS information and Unix flag. `ev` is not changed. Allocates
/// nothing on the Elm heap. Eco thread only.
int64_t materializeConnection(SocketEvent& ev);

/// Builds the Elm value of endpoint `ep`, the tuple `( kind, text, port )`. The result is not rooted, so it is good
/// only until the next allocation on the Elm heap. Eco thread only.
HPointer buildEndpoint(const SockEndpoint& ep);

/// Builds the Elm value of connection `connId`, the tuple `( connId, ( readableId, writableId ), ( local, remote ) )`.
///
/// The stream ids come from the connection's entry, and are both 0 if there is none. The endpoints come from `ev`. The
/// result is not rooted, so it is good only until the next allocation on the Elm heap. Eco thread only.
HPointer buildConnT(int64_t connId, const SocketEvent& ev);

/// Builds the Elm value of listener `listenerId`, the tuple `( listenerId, endpoint )` with the endpoint `bound`. The
/// result is not rooted, so it is good only until the next allocation on the Elm heap. Eco thread only.
HPointer buildListenT(int64_t listenerId, const SockEndpoint& bound);

/// Records that one face of connection `connId` was destroyed, and erases the connection's entry when it was the
/// second. Does nothing for an unknown id. Must be called once for each face. Eco thread only.
void socketTablesFaceGone(int64_t connId);

/// Brings every listener in line with the current `onConnection` subscriptions. To be called whenever they change.
///
/// A listener that a subscription names takes its subscription hold and is told to accept every connection
/// (`ListenerHandler::setUnlimited`). One that none names gives up the hold and goes back to accepting only as many
/// connections as it has been asked for. A closing listener only gives up the hold. Connections already held for a
/// named listener are delivered soon after, by the socket event drain, and not in this call, which runs no Elm code.
/// Eco thread only.
void socketTablesSyncSubscriptions();

/// Cancels the pending connect whose task has resume token `token`. It is a `CancelFn` for `makeKillHandle`.
///
/// Returns true if the connect will now report nothing, so that the caller must release the hold. Returns false if
/// there is no such pending connect, or if its result is already on its way as a `Connected` event, whose dispatch
/// releases the hold. The pending connect is removed in either case. Eco thread only.
bool cancelPendingConnect(uint64_t token);

/// Cancels the parked accept with resume token `token`. It is a `CancelFn` for `makeKillHandle`.
///
/// Returns true if it was still parked, so that the caller must release the hold; the listener is then asked to accept
/// one connection fewer. Returns false if it was not. Eco thread only.
bool cancelParkedAccept(uint64_t token);

// Defined by the Socket effect manager, in SocketManager.cpp.

/// Returns whether any current `onConnection` subscription names listener `listenerId`. Eco thread only.
bool socketManagerHasSubscribers(int64_t listenerId);

/// Sends the connection value `connT` to the application once for each `onConnection` subscription to listener
/// `listenerId`, and drains the Scheduler after each message. Does nothing if there is no subscription.
///
/// The subscriptions served are those that exist when the call starts. This runs Elm code. The caller must have rooted
/// `connT`, which a collection may update. Eco thread only.
void socketManagerDeliver(int64_t listenerId, HPointer& connT);

} // namespace Eco::System

#endif // ECO_SYSTEM_SOCKET_SOCKET_TABLES_HPP
