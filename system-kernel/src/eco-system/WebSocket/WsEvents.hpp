//===- WsEvents.hpp - WebSocket results to the eco thread -----------------===//
//
// WebSocket I/O runs on the reactor thread (`IoReactor`), but the tasks waiting for its results live on the eco thread,
// which alone may touch the Elm heap. This component carries news from the one to the other.
//
// Each piece of news is a `WsEvent`, a plain record that holds no reference to the Elm heap. Any thread may post one.
// Events wait in a single queue until the drain, a function the event loop calls on the eco thread, takes them in the
// order posted and hands each to the dispatch function registered for its kind. The answers to stream reads, writes
// and closes, and so the contents of messages, do not come this way: they are `ChannelResult`s (`ByteChannel.hpp`).
// Plain sockets have a queue of their own, which works the same way (`SocketEvents.hpp`).
//
// An event can outlive the heap it was meant for, because the heap can be reset while work is in progress. Every event
// therefore carries `gen`, the heap generation (`currentHeapGeneration`) in which the work behind it began. An event of
// another generation is an *orphan*, and so is one whose kind has no dispatch function. The drain does not dispatch an
// orphan. It only asks the reactor to abort the connection the orphan carries, if any. It does not resume the task that
// the orphan's token names, or release that task's hold. A heap reset voids both in any case, but if the event is an
// orphan only for want of a dispatch function, its task stays parked and keeps its hold.
//
// The drain also runs *work*: functions that eco-thread code has asked it, with `requestWsWork`, to call on its next
// pass. This serves code that has something to deliver but must not do so where it stands, such as an effect manager
// inside its `onEffects`.
//
// An exception that escapes a dispatch function or a work function ends the process, through `reportFatal`.
//
//===----------------------------------------------------------------------===//

#ifndef ECO_SYSTEM_WEBSOCKET_WS_EVENTS_HPP
#define ECO_SYSTEM_WEBSOCKET_WS_EVENTS_HPP

#include "eco-system/Socket/SocketEvents.hpp"

#include <cstdint>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace Eco::System {

class Conn;

/// One piece of news about a WebSocket, or about the handshake before it, on its way to the eco thread.
///
/// Which members are meaningful depends on `kind`; the rest keep their defaults. The record holds no reference to the
/// Elm heap, so it may be built on any thread and may outlive a heap reset.
struct WsEvent {
    /// What the event reports, which selects the dispatch function.
    ///
    /// - `Dialed`: a client's opening handshake was answered, whatever the status, or failed.
    /// - `UpgradeRead`: an opening request was read from a server-side connection, or could not be.
    /// - `Opened`: a WebSocket was opened on its connection or HTTP/2 stream, or could not be.
    /// - `OpDone`: a close or reject operation ended.
    /// - `PingDone`: a ping was answered, or failed.
    /// - `Closed`: a WebSocket ended.
    /// - `BodyNeeded`: a message to be delivered as a stream has started, and needs a stream pair, which only the eco
    ///   thread can create.
    /// - `BodyDispose`: the stream pair made for such a message will not be delivered, and is to be discarded.
    /// - `HandshakeGone`: the connection of a server handshake taken from `Http.Server` over HTTP/1 was found to have
    ///   ended. It can also arrive after the handshake was answered or abandoned. It is not posted for an HTTP/2
    ///   handshake.
    ///
    /// `Count_` is not a kind: it stays last, and its value is the number of kinds.
    enum class Kind : uint8_t { Dialed, UpgradeRead, Opened, OpDone, PingDone, Closed, BodyNeeded, BodyDispose,
                                HandshakeGone, Count_ };
    /// The number of kinds, `Count_` excluded.
    static constexpr int kKinds = static_cast<int>(Kind::Count_);

    Kind kind = Kind::OpDone;
    uint64_t gen = 0;                 ///< The heap generation in which the work behind the event began.
    uint64_t token = 0;               ///< The waiting task's resume token; 0 if no task waits.
    int64_t wsId = 0;                 ///< The WebSocket's id; for HandshakeGone, a handshake id, numbered separately.
    bool failed = false;              ///< True if the operation failed; `code` and `message` then describe it.
    std::string code, message;
    /// Dialed, UpgradeRead: the connection, which the event keeps alive, or null if the operation failed.
    std::shared_ptr<Conn> conn;
    // Dialed: the response's status and headers. UpgradeRead: the request's method, target, version and headers.
    int64_t status = 0;
    bool isH2 = false;                ///< Dialed: true if the handshake ran over HTTP/2.
    std::string method, target, version;
    std::vector<std::pair<std::string, std::string>> headers;
    SockEndpoint local, remote;       // UpgradeRead, Opened
    bool isTls = false;               ///< Dialed, UpgradeRead: true if the connection uses TLS.
    int64_t rtt = 0;                  ///< PingDone: the round-trip time in milliseconds, 0 if the ping failed.
    // Closed: the close code and reason, and whether the closing handshake completed.
    int closeCode = 0;
    std::string reason;
    bool clean = false;
    uint64_t bodySeq = 0;             ///< BodyNeeded: the body's number within its WebSocket, from 1.
    bool bodyText = false;            ///< BodyNeeded: true for a text body.
    int64_t pairId = 0;               ///< BodyDispose: the stream pair to discard.
};

/// Prepares the queue and adds its drain to the event loop, on the first call. Later calls do nothing.
///
/// It must be called on the eco thread, before any event is posted. It also calls `ensureSocketEvents`, which starts
/// the reactor.
void ensureWsEvents();

/// Queues `ev` for the drain and wakes the event loop. May be called from any thread.
///
/// It takes the Scheduler's lock, so the caller must not hold that lock, or one that a drain source's ready predicate
/// takes (`AsyncSources.hpp`).
void postWsEvent(WsEvent ev);

/// A function that handles the events of one kind.
///
/// The drain calls it on the eco thread, once for each event of that kind that is not an orphan. It may move from `ev`,
/// which must not be used after it returns. It returns true to have the drain call `Scheduler::drain` before taking the
/// next event, so that processes it made ready run first. If it returns false, they wait for the next
/// `Scheduler::drain`, unless it called that itself.
using WsEventDispatchFn = bool (*)(WsEvent& ev);

/// Makes `fn` the dispatch function for events of `kind`, replacing any earlier one. A null `fn` leaves the kind
/// without one, so that its events become orphans. `kind` must not be `Count_`. Must be called on the eco thread.
void setWsEventDispatch(WsEvent::Kind kind, WsEventDispatchFn fn);

/// A function that `requestWsWork` asks the drain to call, on the eco thread.
///
/// The drain does not call `Scheduler::drain` after it. Processes it made ready wait for the next `Scheduler::drain`,
/// unless it called that itself.
using WsWorkFn = void (*)();

/// Asks the drain to call `fn` on its next pass, and wakes the event loop. `fn` must not be null.
///
/// However often `fn` is requested before that pass, it is called once. A request made by a work function while the
/// drain is running the work is served on a later pass. Must be called on the eco thread, because the list of work is
/// not locked.
void requestWsWork(WsWorkFn fn);

/// Runs one pass of the drain: calls the requested work, then takes events until the queue is empty, those posted
/// meanwhile included. Must be called on the eco thread. The event loop calls it once `ensureWsEvents` has run, and it
/// may also be called directly.
void wsEventsDrain();

} // namespace Eco::System

#endif // ECO_SYSTEM_WEBSOCKET_WS_EVENTS_HPP
