//===- WsTables.hpp - Eco-thread WebSocket tables -------------------------===//
//
// The WebSocket kernels give Elm plain integer ids, and something has to map each id back to the C++ objects behind it.
// These tables are that map. They are also where the news that arrives from the reactor thread, as `WsEvent`s, is
// turned into the resumption of the Elm tasks that wait for it.
//
// A connection passes through up to three tables:
//
//   * Pending dials. A dial is a client's attempt to connect and make the opening HTTP exchange. It is kept under the
//     resume token of the task that waits for it, so that killing the task can cancel it.
//   * Handshakes, by handshake id. A handshake is a connection, or an HTTP/2 stream, whose opening exchange has been
//     read and on which Elm has still to decide. `dial` and `readUpgrade` make them, and Http.Server registers its own
//     with `wsTablesAddServerHandshake` and `wsTablesAddServerH2Handshake`. An entry stays until a kernel answers or
//     drops the handshake, even if the connection goes first.
//   * WebSockets, by WebSocket id, a separate series of numbers. A WebSocket's *faces* are its readable and its
//     writable stream.
//
// A WebSocket's entry outlives the WebSocket, because Elm may still ask how it ended. It is *retired*, that is, erased,
// once the WebSocket has ended, both faces have been destroyed, no `closed` task waits on it and no subscription names
// it. How it ended is then kept in a list of the 4096 WebSockets retired most recently, from which `closed` can still
// answer, and a close that no `OnClose` subscription has received can still be delivered (`WsManager.hpp`).
//
// The program keeps running while a hold is taken (`Liveness.hpp`). Besides the holds of waiting tasks, two kinds
// belong to entries. A *peer hold* belongs to a handshake from Http.Server, and lasts until the handshake is answered
// or dropped, or a `HandshakeGone` event names it. That event is not posted for an HTTP/2 handshake. A *close hold*
// lasts from the start of a local close until the WebSocket ends, so that the closing handshake can finish though no
// task waits for it.
//
// `ensureWsTables` registers a dispatch function for each kind of event:
//
//   * `Dialed`, `UpgradeRead`, `Opened`, `OpDone` and `PingDone` each answer one task. The task is resumed with the
//     result, and then its hold is released. The first two also register the handshake if they succeeded. If the task's
//     resume is no longer parked, only the hold is released, and what nobody will receive is aborted: the connection,
//     or the WebSocket. A kill handle made by `makeKillHandle` removes the resume, and among these tasks only `dial`
//     has one. Any other task that is killed while it waits is treated as if it were still waiting. An open that
//     failed, or whose resume is gone, also has its two streams discarded, so that they and the entry can be erased.
//   * `Closed` records how the WebSocket ended, resumes every waiting `closed` task, tells the effect manager
//     (`wsManagerOnClosed`), and retires the entry if it can.
//   * `BodyNeeded` makes the stream for the body of a received message, and `BodyDispose` discards one.
//   * `HandshakeGone` releases the peer hold of a handshake whose connection has gone.
//
// The tables are used on the eco thread only (the thread that runs Elm code), so they are not locked. They hold no
// references to the Elm heap, so the collector need not know of them. They belong to one heap generation
// (`currentHeapGeneration`). The first access after a heap reset empties them, aborting the connections of handshakes
// and the WebSockets that have not ended, abandoning HTTP/2 handshakes and cancelling dials. The holds need no release
// then, because the Scheduler voids every hold of the old heap.
//
//===----------------------------------------------------------------------===//

#ifndef ECO_SYSTEM_WEBSOCKET_WS_TABLES_HPP
#define ECO_SYSTEM_WEBSOCKET_WS_TABLES_HPP

#include "eco-system/Core/Core.hpp"
#include "eco-system/Socket/Conn.hpp"
#include "eco-system/WebSocket/H2StreamPort.hpp"
#include "eco-system/WebSocket/WsEvents.hpp"
#include "eco-system/WebSocket/WsHandshake.hpp"
#include "eco-system/WebSocket/WsProtocol.hpp"

#include <cstdint>
#include <deque>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace Eco::System {

/// A handshake that Elm has still to answer or drop. `conn` or `h2` is set, according to what it runs on.
struct WsHandshakeEntry {
    std::shared_ptr<Conn> conn;   ///< Null for a server handshake on an HTTP/2 stream.
    bool server = false;          ///< False for a handshake made by `dial`.
    /// The extended CONNECT stream of a server handshake on HTTP/2; null otherwise. A `dial` over HTTP/2 has `conn`.
    std::shared_ptr<H2PendingUpgrade> h2;
    /// The peer hold that the file comment describes. `kNoHold` for a handshake made by `dial` or `readUpgrade`, and
    /// once the hold has been released.
    HoldToken peerHold = kNoHold;
};

/// How a WebSocket ended. The default value is an abnormal end: code 1006, no reason, not clean.
struct WsCloseInfo {
    int code = 1006;
    std::string reason;
    bool clean = false;   ///< True if `code` and `reason` report the Close frame received from the peer.
};

/// One WebSocket, from the moment `open` creates it, before the open has succeeded, until it is retired as the file
/// comment describes.
struct WsEntry {
    /// The state machine that runs the WebSocket. It is shared with commands on the reactor thread, where its functions
    /// must be called.
    std::shared_ptr<WsCore> core;
    /// The stream pairs of the two faces; 0 before they exist, and once an `Opened` event has discarded them.
    int64_t readableId = 0, writableId = 0;
    bool closed = false;                  ///< True once the WebSocket has ended.
    WsCloseInfo info;                     ///< Meaningful only once `closed` is true.
    bool closeDelivered = false;          ///< True once delivery of the end to the `OnClose` subscriptions has begun.
    /// The resume tokens of the waiting `closed` tasks. Each also names the hold of its task.
    std::vector<uint64_t> closedWaiters;
    /// The hold that lasts from the start of a local close until the WebSocket ends; `kNoHold` when there is none.
    HoldToken closeHold = kNoHold;
    int facesAlive = 2;                   ///< The faces not yet destroyed; 2 before they exist.
    uint64_t outSeq = 0;                  ///< The last outgoing message stream's number; 0 before the first.
};

/// What is kept of a WebSocket whose entry has been retired.
struct WsRecentClose {
    int64_t wsId = 0;
    WsCloseInfo info;
    bool delivered = false;   ///< As `WsEntry::closeDelivered`.
};

/// The tables the file comment describes, and the next ids to hand out. The ids are not reset with the tables, so an id
/// from before a heap reset is never given to anything else.
struct WsTables {
    std::unordered_map<int64_t, WsHandshakeEntry> handshakes;
    std::unordered_map<int64_t, WsEntry> sockets;
    std::unordered_map<uint64_t, std::shared_ptr<DialJob>> pendingDials;   ///< By the dialling task's resume token.
    /// The WebSockets retired most recently, oldest first, at most 4096.
    std::deque<WsRecentClose> recentlyClosed;
    int64_t nextHsId = 1;   ///< Used for every handshake, whichever side it is on.
    int64_t nextWsId = 1;
    uint64_t gen = 0;       ///< The heap generation the tables belong to; meaningful once `init` is true.
    bool init = false;      ///< True once `wsTables` has been called.
};

/// Returns the tables, first emptying them as the file comment describes if the heap has been reset since the last
/// call. Must be called on the eco thread.
///
/// The tables are created on the first call and never destroyed, so the reference stays valid. A reference to an entry
/// is valid until that entry is erased.
WsTables& wsTables();
/// Returns the entry of WebSocket `wsId`, or null if there is none. Must be called on the eco thread.
///
/// The pointer is valid until the entry is retired or the tables are emptied after a heap reset. Destroying a face,
/// dispatching an event and running Elm code can each retire it, so look the entry up again after any of them.
WsEntry* findWs(int64_t wsId);

/// Sets up what the tables work with: the WebSocket event queue, the socket tables and, on the first call, the dispatch
/// function of every `WsEvent::Kind`.
///
/// Must be called on the eco thread, before any `WsEvent` is posted.
void ensureWsTables();

/// Registers `conn`, a server connection on which an HTTP/1 upgrade request has been read, as a server handshake, and
/// returns its handshake id. Must be called on the eco thread.
///
/// The entry takes over `peerHold`, which may be `kNoHold`, and the caller must not release it. It is released when the
/// handshake is answered or dropped, or when a `HandshakeGone` event names the handshake, whichever comes first.
int64_t wsTablesAddServerHandshake(std::shared_ptr<Conn> conn, HoldToken peerHold);
/// Registers `h2`, an HTTP/2 extended CONNECT stream that awaits its answer, as a server handshake with no connection
/// of its own, and returns its handshake id. `peerHold` is taken over as by `wsTablesAddServerHandshake`. Must be
/// called on the eco thread.
int64_t wsTablesAddServerH2Handshake(std::shared_ptr<H2PendingUpgrade> h2, HoldToken peerHold);

/// Returns how WebSocket `wsId` ended, if it is among those retired most recently, and a default `WsCloseInfo`, an
/// abnormal end, if it is not. Searches their list linearly. Must be called on the eco thread.
WsCloseInfo wsRecentCloseInfo(int64_t wsId);
/// Returns the record of WebSocket `wsId`, if it is among those retired most recently, or null if it is not. Searches
/// their list linearly. Must be called on the eco thread.
///
/// The pointer is valid until the record is dropped, which retiring another WebSocket can do, or the tables are emptied
/// after a heap reset. Running Elm code can retire a WebSocket.
WsRecentClose* wsRecentClose(int64_t wsId);

/// Takes the close hold of WebSocket `wsId`, whose close has been started from this side. The hold is released once the
/// WebSocket has ended. Does nothing if there is no such entry, its `closed` is set, or it has the hold already. Must
/// be called on the eco thread.
void wsTablesCloseStarted(int64_t wsId);
/// Records that one face of WebSocket `wsId` has been destroyed, and retires the entry if nothing else needs it, as the
/// file comment describes. Does nothing if there is no such entry. Must be called once for each face, on the eco
/// thread.
void wsTablesFaceGone(int64_t wsId);
/// Retires the entry of WebSocket `wsId`, if there is one and nothing needs it, as the file comment describes. Must be
/// called on the eco thread.
void wsTablesRetire(int64_t wsId);

/// Cancels the dial that the task with resume token `token` waits for. This is a `CancelFn`, for `makeKillHandle`. Must
/// be called on the eco thread.
///
/// It returns true if the dial was cancelled before it had a result. It returns false if there is no such dial, or if
/// the dial already has its result, in which case the `Dialed` event releases the task's hold.
bool cancelPendingDial(uint64_t token);
/// Withdraws the wait of the `closed` task with resume token `token`. This is a `CancelFn`, for `makeKillHandle`. It
/// searches the entries of all WebSockets. Must be called on the eco thread.
///
/// It returns true if the task was waiting. It returns false if it was not, as when its WebSocket has just ended, and
/// the `Closed` event then releases the task's hold.
bool cancelClosedWaiter(uint64_t token);

/// Builds the Elm `List ( String, List String )` of `headers`: one element for each header, in order, that pairs its
/// name with a list of its one value. A name that is repeated has an element for each time. A GC point, for the eco
/// thread only; the result is not rooted.
HPointer buildHeaderList(const HeaderList& headers);

} // namespace Eco::System

#endif // ECO_SYSTEM_WEBSOCKET_WS_TABLES_HPP
