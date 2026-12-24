//===- HttpTables.hpp - Eco-thread tables and events of Http.Server -------===//
//
// An HTTP server's sockets live on the reactor thread, while its requests are answered by Elm code on the eco thread
// (the thread that runs the Elm scheduler). This component is the eco-thread side of that split: it receives what the
// reactor reports, keeps track of every server and every request that is still owed an answer, and decides from that
// what keeps the program running.
//
// Everything rests on three facts.
//
// First, the reactor and the eco thread share no tables. The reactor reports through one queue of `HttpEvent`s,
// which `postHttpEvent` fills from any thread and a drain on the eco thread empties. The eco thread reaches the
// reactor only by submitting closures to it. An event is one of:
//   * Request: a complete request arrived on a connection, under a new *key*, the number that names that request
//     until it is answered.
//   * RespondDone: the reactor has finished with the response of a respond task, sent or not.
//   * ConnGone: a connection closed while the request `key` on it was unanswered. An HTTP/2 connection can have
//     several such requests, and there is one event for each.
//   * ServerClosed: the reactor part of closing a server ran, so its listener is closed and the port is free.
//     Connections of the server may still be open.
//
// Second, a request can arrive while nothing in the program is subscribed to its server. Such a request is
// *parked*: kept, in arrival order, until a subscriber appears or the server closes, or dropped when its ConnGone is
// drained. One that arrives behind parked requests is parked too, even if there is a subscriber by then, so that the
// order is kept. A server's parked requests are bounded at four times its `maxBodySize` in bytes, counting each one's
// method, URL, headers and body and a small allowance per header and per request. A request that would go over the
// bound is answered 503, except that a server with nothing parked always accepts one. Closing a server answers its
// parked requests 503. A request that arrives after that is answered 503 if the server has no subscriber, and is
// otherwise handed over as usual. A request that is handed to the subscribers is *delivered*.
//
// Third, the program must not stop while a delivered request is owed an answer, and must not be kept alive by a
// server nobody asks for. Holds, the liveness counts `Liveness.hpp` defines, follow from that:
//   * A server that is not closed has a *subscription hold* while an onRequest subscription names it, as of the last
//     `httpTablesSubscriptionsChanged`. Otherwise it has none.
//   * A delivered request has a *delivery hold* from delivery until it is answered or its ConnGone is drained, or
//     until `httpTablesTakeUpgrade` hands the hold to its caller. A parked request has none.
//   * A respond task or closeServer task whose call here returned true has one, under the resume token the caller
//     passes, until its RespondDone or ServerClosed is drained.
//   * An idle connection has none.
//
// A delivered upgrade request whose ConnGone is drained before the program takes it over or answers it is not
// forgotten: its key becomes a *tombstone*, which has no hold, request or connection and only remembers that the
// connection is gone, so that `httpTablesTakeUpgrade` can tell that from a key answered already. A tombstone is erased
// by that take, by a respond on its key, by a heap reset, or when its server's ServerClosed is drained. Connections can
// outlive that ServerClosed, and a tombstone made after it stays until one of the other three.
//
// The tables are eco-thread only and hold no heap values: tokens are Scheduler resume tokens, and the taggers that
// turn a request into a message live in the manager, which the tables reach through `HttpManagerHooks`. The tables
// belong to one heap generation. When the heap is reset, the next use of the tables has the reactor close the listeners
// and abort the connections of the servers still in them, and empties the tables. The old holds, including those of
// waiting respond and closeServer tasks, need no release, because a reset voids them (`Liveness.hpp`). Every event
// carries a heap generation, and the drain drops an event of another generation without handling it.
//
//===----------------------------------------------------------------------===//

#ifndef ECO_SYSTEM_HTTP_SERVER_HTTP_TABLES_HPP
#define ECO_SYSTEM_HTTP_SERVER_HTTP_TABLES_HPP

#include "eco-system/HttpServer/HttpServerService.hpp"
#include "eco-system/Socket/Conn.hpp"           // TransportFactory
#include "eco-system/Socket/SocketEvents.hpp"   // SockEndpoint
#include "platform/Liveness.hpp"                // HoldToken

#include <cstdint>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace Eco::System {

class Conn;

namespace HttpSrv {

struct ServerConfig;
struct ServerReactorState;

/// One complete request as it is handed to Elm, together with what taking it over as an upgrade needs: the raw
/// target, the version flags and the peer.
struct RequestData {
    std::string method;   ///< As received, such as `GET` or `OPTIONS`.
    /// The request target as received. For HTTP/2 it is the path, or the authority when the request has no path.
    std::string target;
    std::string url;      ///< The absolute URL the protocol made from the target and the host.
    /// In arrival order, names in their received case, except that the `cookie` fields of an HTTP/2 request are joined
    /// into the entry of the first.
    std::vector<std::pair<std::string, std::string>> headers;
    std::string body;
    int64_t flags = 1;    ///< Bits 0-1 the version (0 HTTP/1.0, 1 HTTP/1.1, 2 HTTP/2), bit 2 set for TLS.
    std::string upgrade;  ///< The lower-cased token of an upgrade that can be taken over, or empty for none.
    bool isHead = false;
    SockEndpoint remote;
};

/// One report from the reactor thread to the eco thread, of a kind the file comment lists.
///
/// Each member's comment names the kinds that set it. For the others it keeps its default and means nothing.
struct HttpEvent {
    enum class Kind : uint8_t { Request, RespondDone, ConnGone, ServerClosed };
    Kind kind = Kind::RespondDone;
    uint64_t gen = 0;               ///< Every kind: the heap generation the event belongs to.
    int64_t serverId = 0;           ///< Request, ConnGone, ServerClosed.
    int64_t key = 0;                ///< Request, ConnGone.
    uint64_t token = 0;             ///< RespondDone: the resume token of the respond task.
    std::weak_ptr<Conn> conn;       ///< Request.
    RequestData req;                ///< Request.
};

/// Queues `ev` for the drain and wakes the scheduler loop. May be called from any thread, but not while holding the
/// scheduler's lock.
///
/// `ensureHttpTables` must have been called on the eco thread first. Until it has, no drain receives `ev`, and the
/// first use of the queue may create the Scheduler, which belongs on the eco thread.
void postHttpEvent(HttpEvent ev);

/// Makes the tables ready to receive events, on the first call: creates the event queue, sets up the socket events and
/// the reactor with `ensureSocketEvents`, and adds the drain. Later calls do nothing. Eco thread only.
void ensureHttpTables();

/// Makes the listening socket `fd` into a server and returns the server's id, which is never reused. Eco thread only.
///
/// `fd` must be listening and non-blocking, and is owned by the server from now on. `cfg` must not be null. It is
/// shared with the reactor, so the caller must not change it afterwards; its `serverId` and `gen` are overwritten here
/// with the new id and the current heap generation. The server accepts while fewer than `maxConnections` of its
/// connections are open, or without that limit when it is negative, and gives each connection the protocol
/// `makeServerProtocol` chooses. `transport` builds each connection's transport, such as TLS; when it is null the
/// transport is plain TCP. The server takes no hold.
///
/// Whether the reactor is running is not checked. If it never started (`IoReactor::ok`), the server accepts nothing,
/// and a closeServer task for it never completes.
int64_t httpTablesStartServer(int fd, std::shared_ptr<ServerConfig> cfg, int64_t maxConnections,
                              TransportFactory transport = nullptr);

/// Answers the request `key` with `resp` and returns true, or returns false when there is nobody to answer. Eco thread
/// only.
///
/// It returns false, ignoring `token`, when `key` is not in the table (already answered, taken as an upgrade, its
/// connection gone, or of an earlier heap) or is a tombstone, which it erases.
///
/// Otherwise it erases the key, releasing its delivery hold, and hands the response to the reactor. `token` must be
/// the resume token, with its hold, under which the caller parked the task that waits for the response. When the
/// RespondDone is drained, whether or not the response could be sent, that task is resumed with Unit and the hold
/// is then released. Killing the task does not cancel any of this, so its hold lasts until then all the same.
bool httpTablesRespond(int64_t key, uint64_t token, ResponseData resp);

/// Closes the server `serverId` and returns true, or returns false, doing nothing, when there is no such server (never
/// started, already closed with its ServerClosed drained, or of an earlier heap). Eco thread only.
///
/// `token` must be the resume token, with its hold, under which the caller parked the task that waits for the close.
/// When the ServerClosed is drained, that task is resumed with Unit and the hold is then released. Killing the task
/// does not cancel any of this, so its hold lasts until then all the same. Connections may still be open at that point.
///
/// The first call for a server releases its subscription hold, answers every parked request 503, and asks the reactor
/// to close the listener and then those of the server's connections that still speak HTTP, as `http1ServerClosing`
/// describes, with a deadline `deadlineMs` milliseconds after the reactor gets to it (a negative value counts as 0). A
/// call for a server already closing only adds `token` to those waiting, and its `deadlineMs` is ignored.
bool httpTablesCloseServer(int64_t serverId, int64_t deadlineMs, uint64_t token);

/// What `httpTablesTakeUpgrade` found under a key.
enum class TakeUpgrade : uint8_t {
    Taken,
    Gone,      ///< The request's connection closed before the take: the key was a tombstone.
    Refused,   ///< The key is not in the table, is parked, or is not an upgrade request.
};

/// Takes the upgrade request `key` out of the tables for the caller to answer. Eco thread only.
///
/// For a delivered upgrade request it moves the request into `out`, copies its connection, which may have closed by
/// now, into `conn`, moves its delivery hold into `hold`, which the caller must release from then on, erases the key,
/// so that a later respond on it does nothing, and returns `Taken`. It does nothing on the reactor: taking over the
/// connection or stream there is left to the caller.
///
/// Otherwise it leaves `out`, `conn` and `hold` alone. For a tombstone (see the file comment) it erases the key and
/// returns `Gone`. For any other key it changes nothing and returns `Refused`.
TakeUpgrade httpTablesTakeUpgrade(int64_t key, RequestData& out, std::weak_ptr<Conn>& conn,
                           ::Elm::Platform::HoldToken& hold);

/// Tells the tables that the set of onRequest subscriptions has changed. Eco thread only.
///
/// It acquires or releases each server's subscription hold to match what `HttpManagerHooks::hasSubscriber` now says,
/// and, if some server with a subscriber has parked requests, asks the drain to deliver them; they are never delivered
/// from inside this call. It calls `ensureHttpTables` itself.
void httpTablesSubscriptionsChanged();

/// Moves the oldest queued event, of whatever heap generation, into `out` without handling it, and returns true, or
/// returns false, leaving `out` alone, when the queue is empty. For tests that run without a scheduler loop.
bool httpTablesPopEventForTest(HttpEvent& out);

/// The two calls the tables make into the onRequest subscriptions, as plain function pointers so that the tables do
/// not depend on the effect manager that owns the subscriptions. Both are called on the eco thread.
struct HttpManagerHooks {
    /// Returns whether any onRequest subscription names `serverId`. It must neither run Elm code nor call back into
    /// the tables, which are being read when it is called. Null means that no server has a subscriber.
    bool (*hasSubscriber)(int64_t serverId) = nullptr;
    /// Must hand the request `key` of `serverId` to the subscriptions that name the server. It may run Elm code and
    /// call back into the tables. `req` is valid only during the call. It must not be null if `hasSubscriber` can
    /// return true: the request would get its delivery hold and reach nobody.
    void (*deliver)(int64_t serverId, int64_t key, const RequestData& req) = nullptr;
};

/// Installs `hooks` in place of any installed before. Eco thread only. Until it is called no server has a
/// subscriber.
void setHttpManagerHooks(HttpManagerHooks hooks);

} // namespace HttpSrv
} // namespace Eco::System

#endif // ECO_SYSTEM_HTTP_SERVER_HTTP_TABLES_HPP
