//===- WsTables.cpp - Eco-thread WebSocket tables -------------------------===//
//
// A dispatch function that answers a task first makes a `HoldRelease` for the task's hold, and then resumes the task.
// The hold is therefore released at the end of the scope, after the resume, and the program is never left with nothing
// to keep it running while the task has still to go on.
//
// Resuming a task only queues its process. The event drain runs the Scheduler afterwards, when the dispatch function
// returns true (`WsEventDispatchFn`).
//
//===----------------------------------------------------------------------===//

#include "eco-system/WebSocket/WsTables.hpp"

#include "eco-system/Core/IoReactor.hpp"
#include "eco-system/Socket/SocketTables.hpp"
#include "eco-system/Stream/Stream.hpp"
#include "eco-system/WebSocket/WsChannel.hpp"
#include "eco-system/WebSocket/WsManager.hpp"

#include "allocator/RootedSlots.hpp"

#include <algorithm>
#include <utility>

namespace Eco::System {

namespace {

/// The largest number of retired WebSockets whose end is remembered.
constexpr size_t kRecentlyClosed = 4096;

/// Returns the process's reactor.
IoReactor& reactor() { return IoReactor::instance(); }

/// Asks the reactor to abort `c`. Does nothing if `c` is null.
void abortConn(const std::shared_ptr<Conn>& c) {
    if (!c) return;
    std::shared_ptr<Conn> cc = c;
    reactor().submit([cc] { cc->abort(false); });
}

/// Asks the reactor to abandon the WebSocket of `k`, without a closing handshake. Does nothing if `k` is null.
void abortCore(const std::shared_ptr<WsCore>& k) {
    if (!k) return;
    std::shared_ptr<WsCore> kk = k;
    reactor().submit([kk] { kk->abortNow(); });
}

/// Empties `t` after a heap reset, as the header's file comment describes. Leaves the next ids as they are.
void resetTables(WsTables& t) {
    for (auto& kv : t.handshakes) {
        HoldRelease peerHold(kv.second.peerHold);
        abortConn(kv.second.conn);
        if (std::shared_ptr<H2PendingUpgrade> h2 = kv.second.h2) reactor().submit([h2] { h2->abandon(); });
    }
    for (auto& kv : t.sockets) {
        if (!kv.second.closed) abortCore(kv.second.core);
    }
    for (auto& kv : t.pendingDials) (void)kv.second->cancel();
    t.handshakes.clear();
    t.sockets.clear();
    t.pendingDials.clear();
    t.recentlyClosed.clear();
}

/// Removes the resume parked under `token` and returns it, or returns nil if it is no longer there, as when a kill
/// handle has taken it. The result is not rooted.
HPointer takeResume(uint64_t token) { return Scheduler::instance().takePendingResume(token); }

/// Builds the Elm value of `ep` with `buildEndpoint`. A GC point; the result is not rooted.
HPointer endpointOf(const SockEndpoint& ep) { return buildEndpoint(ep); }

/// Retires the entry of WebSocket `wsId`, if there is one and nothing needs it: erases it and records its end in
/// `recentlyClosed`, dropping the oldest records beyond `kRecentlyClosed`.
void maybeRetire(int64_t wsId) {
    auto& t = wsTables();
    auto it = t.sockets.find(wsId);
    if (it == t.sockets.end()) return;
    WsEntry& e = it->second;
    if (!e.closed || e.facesAlive > 0 || !e.closedWaiters.empty()) return;
    if (wsManagerHasSubscribers(wsId)) return;   // a subscription may still be owed the close
    t.recentlyClosed.push_back(WsRecentClose{wsId, e.info, e.closeDelivered});
    while (t.recentlyClosed.size() > kRecentlyClosed) t.recentlyClosed.pop_front();
    t.sockets.erase(it);
}

// --- Event dispatchers --------------------------------------------------------------

/// Resumes a `dial` task with `( hsId, ( status, isH2 ), headers )`, having registered the connection as a client
/// handshake, or with the failure. `hsId` and `status` are raw Ints, and the other fields are boxed. If the resume is
/// gone, aborts the connection instead. Returns whether a task was resumed.
bool onDialed(WsEvent& ev) {
    HoldRelease release(ev.token);
    wsTables().pendingDials.erase(ev.token);
    HPointer resume = takeResume(ev.token);
    if (alloc::isNil(resume)) {
        abortConn(ev.conn);
        return false;
    }
    HPointer task = alloc::listNil(), headers = alloc::listNil(), status = alloc::listNil();
    Elm::StackRootGuard g({&resume, &task, &headers, &status});
    if (ev.failed) {
        task = failFErr(ev.code, ev.message);
    } else {
        auto& t = wsTables();
        int64_t hsId = t.nextHsId++;
        t.handshakes.emplace(hsId, WsHandshakeEntry{ev.conn, false});
        headers = buildHeaderList(ev.headers);
        status = alloc::tuple2(alloc::unboxedInt(ev.status),
                               alloc::boxed(ev.isH2 ? alloc::elmTrue() : alloc::elmFalse()), 0x1);
        task = alloc::tuple3(alloc::unboxedInt(hsId), alloc::boxed(status), alloc::boxed(headers), 0x1);
        task = succeed(task);
    }
    Scheduler::callClosure1(resume, task);
    return true;
}

/// Resumes a `readUpgrade` task with `( upId, ( method, target, version ), ( headers, isH2, remote ) )`, having
/// registered the connection as a server handshake, or with the failure. `isH2` is always False, whatever `version`
/// says. `upId` is a raw Int, and the other fields are boxed. If the resume is gone, aborts the connection instead.
/// Returns whether a task was resumed.
bool onUpgradeRead(WsEvent& ev) {
    HoldRelease release(ev.token);
    HPointer resume = takeResume(ev.token);
    if (alloc::isNil(resume)) {
        abortConn(ev.conn);
        return false;
    }
    HPointer task = alloc::listNil(), line = alloc::listNil(), rest = alloc::listNil();
    HPointer a = alloc::listNil(), b = alloc::listNil(), c = alloc::listNil();
    Elm::StackRootGuard g({&resume, &task, &line, &rest, &a, &b, &c});
    if (ev.failed) {
        task = failFErr(ev.code, ev.message);
    } else {
        auto& t = wsTables();
        int64_t upId = t.nextHsId++;
        t.handshakes.emplace(upId, WsHandshakeEntry{ev.conn, true});
        a = alloc::allocStringFromUTF8(ev.method);
        b = alloc::allocStringFromUTF8(ev.target);
        c = alloc::allocStringFromUTF8(ev.version);
        line = alloc::tuple3(alloc::boxed(a), alloc::boxed(b), alloc::boxed(c), 0);
        a = buildHeaderList(ev.headers);
        b = endpointOf(ev.remote);
        rest = alloc::tuple3(alloc::boxed(a), alloc::boxed(alloc::elmFalse()), alloc::boxed(b), 0);
        task = alloc::tuple3(alloc::unboxedInt(upId), alloc::boxed(line), alloc::boxed(rest), 0x1);
        task = succeed(task);
    }
    Scheduler::callClosure1(resume, task);
    return true;
}

/// Discards the two stream pairs of WebSocket `wsId`, which Elm never received, so that they can be erased. Does
/// nothing if there is no entry.
///
/// The erasure of the pairs may come later, when their requests in flight have been answered. It destroys the faces,
/// which lets the entry be retired once the WebSocket has ended. A GC point that may call Elm.
void discardFaces(int64_t wsId) {
    WsEntry* e = findWs(wsId);
    if (!e) return;
    int64_t rid = e->readableId, wid = e->writableId;
    e->readableId = 0;
    e->writableId = 0;
    if (rid != 0) discardReadable(rid);   // `e` may be dangling from here
    if (wid != 0) discardWritable(wid);
}

/// Resumes an `open` task with `( wsId, ( readableId, writableId ), ( local, remote ) )`, or, once the stream pairs
/// have been discarded, with the failure. The three ids are raw Ints, and the other fields are boxed. The stream ids
/// are 0 if the WebSocket has no entry.
///
/// If the resume is gone, aborts the WebSocket, unless the open failed, and discards its stream pairs instead. Returns
/// whether a task was resumed.
bool onOpened(WsEvent& ev) {
    HoldRelease release(ev.token);
    HPointer resume = takeResume(ev.token);
    WsEntry* e = findWs(ev.wsId);
    if (alloc::isNil(resume)) {
        if (e && !ev.failed) abortCore(e->core);   // submitted first, so it runs before the faces' shutdowns
        discardFaces(ev.wsId);
        return false;
    }
    int64_t rid = e ? e->readableId : 0, wid = e ? e->writableId : 0;
    HPointer task = alloc::listNil(), ids = alloc::listNil(), local = alloc::listNil();
    HPointer remote = alloc::listNil(), eps = alloc::listNil();
    Elm::StackRootGuard g({&resume, &task, &ids, &local, &remote, &eps});
    if (ev.failed) {
        discardFaces(ev.wsId);   // `resume` is rooted; `e` is not used again
        task = failFErr(ev.code, ev.message);
    } else {
        ids = alloc::tuple2(alloc::unboxedInt(rid), alloc::unboxedInt(wid), 0x5);
        local = endpointOf(ev.local);
        remote = endpointOf(ev.remote);
        eps = alloc::tuple2(alloc::boxed(local), alloc::boxed(remote), 0);
        task = alloc::tuple3(alloc::unboxedInt(ev.wsId), alloc::boxed(ids), alloc::boxed(eps), 0x1);
        task = succeed(task);
    }
    Scheduler::callClosure1(resume, task);
    return true;
}

/// Resumes a `close` or `reject` task with unit, or with the failure if the event carries one. Returns whether a task
/// was resumed.
bool onOpDone(WsEvent& ev) {
    HoldRelease release(ev.token);
    HPointer resume = takeResume(ev.token);
    if (alloc::isNil(resume)) return false;
    HPointer task = alloc::listNil();
    Elm::StackRootGuard g(&resume, &task);
    task = ev.failed ? failFErr(ev.code, ev.message) : succeedUnit();
    Scheduler::callClosure1(resume, task);
    return true;
}

/// Resumes a `ping` task with the round-trip time in milliseconds, or with the failure. Returns whether a task was
/// resumed.
bool onPingDone(WsEvent& ev) {
    HoldRelease release(ev.token);
    HPointer resume = takeResume(ev.token);
    if (alloc::isNil(resume)) return false;
    HPointer task = alloc::listNil();
    Elm::StackRootGuard g(&resume, &task);
    task = ev.failed ? failFErr(ev.code, ev.message) : succeedInt(ev.rtt);
    Scheduler::callClosure1(resume, task);
    return true;
}

/// Records the end of a WebSocket, resumes each waiting `closed` task with `( code, reason, clean )`, tells the effect
/// manager, and retires the entry if nothing needs it. Does nothing if there is no entry or its end was recorded
/// before.
///
/// The close hold is released last. Returns false, because it runs the Scheduler itself after each task, as
/// `wsManagerOnClosed` does after each message. That runs Elm code, which can retire the entry, so the entry is not
/// used once the first task has been resumed.
bool onClosed(WsEvent& ev) {
    WsEntry* e = findWs(ev.wsId);
    if (!e || e->closed) return false;
    e->closed = true;
    e->info = WsCloseInfo{ev.closeCode, ev.reason, ev.clean};
    HoldRelease handshakeHold(e->closeHold);
    e->closeHold = kNoHold;
    std::vector<uint64_t> waiters;
    waiters.swap(e->closedWaiters);
    WsCloseInfo info = e->info;
    for (uint64_t token : waiters) {
        HoldRelease waiterHold(token);
        HPointer resume = takeResume(token);
        if (alloc::isNil(resume)) continue;
        HPointer reason = alloc::listNil(), task = alloc::listNil();
        Elm::StackRootGuard g(&resume, &reason, &task);
        reason = alloc::allocStringFromUTF8(info.reason);
        task = alloc::tuple3(alloc::unboxedInt(info.code), alloc::boxed(reason),
                             alloc::boxed(info.clean ? alloc::elmTrue() : alloc::elmFalse()), 0x1);
        task = succeed(task);
        Scheduler::callClosure1(resume, task);
        Scheduler::instance().drain();
    }
    wsManagerOnClosed(ev.wsId);
    maybeRetire(ev.wsId);
    return false;
}

/// Makes the stream pair for the body of a received message, a channel source over a `WsBodyChannel`, and has the
/// reactor give its id to the WebSocket's core. Does nothing if there is no entry or it has no core. Returns false,
/// since no task is resumed.
bool onBodyNeeded(WsEvent& ev) {
    WsEntry* e = findWs(ev.wsId);
    if (!e || !e->core) return false;
    std::shared_ptr<WsCore> core = e->core;
    uint64_t seq = ev.bodySeq;
    int64_t pid = createChannelSource(new WsBodyChannel(core, seq));
    reactor().submit([core, seq, pid] { core->bodyReady(seq, pid); });
    return false;
}

/// Discards the stream pair `ev.pairId`, the body of a message that will not be delivered. Returns true.
bool onBodyDispose(WsEvent& ev) {
    discardReadable(ev.pairId);
    return true;   // the discard may have resumed tasks
}

/// Releases the peer hold of handshake `ev.wsId`, whose connection has gone. Returns false, since no task is resumed.
///
/// The entry stays, so that a later `open` finds the handshake and fails because its connection has gone. There may be
/// no entry, because the event can also arrive after the handshake was answered.
bool onHandshakeGone(WsEvent& ev) {
    auto& t = wsTables();
    auto it = t.handshakes.find(ev.wsId);
    if (it == t.handshakes.end() || !it->second.peerHold) return false;
    HoldRelease release(it->second.peerHold);
    it->second.peerHold = kNoHold;
    return false;
}

} // namespace

// ---------------------------------------------------------------------------
// Tables
// ---------------------------------------------------------------------------

WsTables& wsTables() {
    static auto* t = new WsTables();
    uint64_t g = currentHeapGeneration();
    if (!t->init || t->gen != g) {
        if (t->init) resetTables(*t);
        t->init = true;
        t->gen = g;
    }
    return *t;
}

WsEntry* findWs(int64_t wsId) {
    auto& m = wsTables().sockets;
    auto it = m.find(wsId);
    return it == m.end() ? nullptr : &it->second;
}

void ensureWsTables() {
    ensureWsEvents();
    ensureSocketTables();
    static bool done = false;   // eco thread only
    if (done) return;
    done = true;
    setWsEventDispatch(WsEvent::Kind::Dialed, &onDialed);
    setWsEventDispatch(WsEvent::Kind::UpgradeRead, &onUpgradeRead);
    setWsEventDispatch(WsEvent::Kind::Opened, &onOpened);
    setWsEventDispatch(WsEvent::Kind::OpDone, &onOpDone);
    setWsEventDispatch(WsEvent::Kind::PingDone, &onPingDone);
    setWsEventDispatch(WsEvent::Kind::Closed, &onClosed);
    setWsEventDispatch(WsEvent::Kind::BodyNeeded, &onBodyNeeded);
    setWsEventDispatch(WsEvent::Kind::BodyDispose, &onBodyDispose);
    setWsEventDispatch(WsEvent::Kind::HandshakeGone, &onHandshakeGone);
}

int64_t wsTablesAddServerHandshake(std::shared_ptr<Conn> conn, HoldToken peerHold) {
    auto& t = wsTables();
    int64_t id = t.nextHsId++;
    WsHandshakeEntry e;
    e.conn = std::move(conn);
    e.server = true;
    e.peerHold = peerHold;
    t.handshakes.emplace(id, std::move(e));
    return id;
}

int64_t wsTablesAddServerH2Handshake(std::shared_ptr<H2PendingUpgrade> h2, HoldToken peerHold) {
    auto& t = wsTables();
    int64_t id = t.nextHsId++;
    WsHandshakeEntry e;
    e.server = true;
    e.h2 = std::move(h2);
    e.peerHold = peerHold;
    t.handshakes.emplace(id, std::move(e));
    return id;
}

WsCloseInfo wsRecentCloseInfo(int64_t wsId) {
    WsRecentClose* r = wsRecentClose(wsId);
    return r ? r->info : WsCloseInfo{};
}

WsRecentClose* wsRecentClose(int64_t wsId) {
    for (WsRecentClose& r : wsTables().recentlyClosed) {
        if (r.wsId == wsId) return &r;
    }
    return nullptr;
}

void wsTablesCloseStarted(int64_t wsId) {
    WsEntry* e = findWs(wsId);
    if (!e || e->closed || e->closeHold != kNoHold) return;
    e->closeHold = Scheduler::instance().acquireHold(HoldKind::Task, "WebSocket.closeHandshake");
}

void wsTablesFaceGone(int64_t wsId) {
    WsEntry* e = findWs(wsId);
    if (!e) return;
    --e->facesAlive;
    maybeRetire(wsId);
}

void wsTablesRetire(int64_t wsId) { maybeRetire(wsId); }

bool cancelPendingDial(uint64_t token) {
    auto& m = wsTables().pendingDials;
    auto it = m.find(token);
    if (it == m.end()) return false;   // already dispatched, or the tables were reset
    std::shared_ptr<DialJob> job = it->second;
    m.erase(it);
    return job->cancel();
}

bool cancelClosedWaiter(uint64_t token) {
    for (auto& kv : wsTables().sockets) {
        auto& w = kv.second.closedWaiters;
        auto it = std::find(w.begin(), w.end(), token);
        if (it == w.end()) continue;
        w.erase(it);
        return true;
    }
    return false;
}

HPointer buildHeaderList(const HeaderList& headers) {
    alloc::RootedSlots slots(headers.size());
    for (const auto& [name, value] : headers) {
        HPointer n = alloc::listNil(), v = alloc::listNil(), vs = alloc::listNil();
        Elm::StackRootGuard g({&n, &v, &vs});
        n = alloc::allocStringFromUTF8(name);
        v = alloc::allocStringFromUTF8(value);
        vs = alloc::cons(alloc::boxed(v), alloc::listNil(), static_cast<u8>(0));
        slots.push(alloc::tuple2(alloc::boxed(n), alloc::boxed(vs), 0));
    }
    return alloc::listFromPointers(slots);
}

} // namespace Eco::System
