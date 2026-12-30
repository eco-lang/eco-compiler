// Unit tests of the native WebSocket kernels of eco/system: the check that `open` and `reject` make of a handshake's
// role, the end of a WebSocket in the state machine `WsCore`, and opens that fail.
//
// They exist because an Elm program cannot reach these cases, or cannot reach them reliably. The Elm module always
// passes the right role. Which write fails, and what arrives before a write has completed, are otherwise a matter of
// timing. A fault here could, for example, leave a task waiting for ever, report a broken connection as closed in good
// order, or leak a table entry.
//
// The tests run in two child processes, because they leave state that would affect the other tests of this binary. An
// open that is wrongly accepted leaves a parked task, a table entry and two stream pairs, and the second scenario
// replaces the process-wide functions that receive `WsEvent`s.
//
// "websocket/role-mismatch" calls the kernel bodies with payloads built in C++, on handshakes that have no connection.
// It prints how each call ended, and the parent process checks the printed lines.
//
// "websocket/core-and-open-path" makes its own checks, and the parent requires that it exits with status 0 and prints
// eight results. Most of its tests drive a `WsCore` directly from the main thread over `FakeWsPort`, a port that
// records what the core asks of it and completes a write only when the test says so. Of the reactor these use only the
// clock. The two tests of the open path use a real `Conn` on a socket pair, and the reactor thread. Results are taken
// from the queue of `ChannelResult`s with `tryPopChannelResult`, and from the queue of `WsEvent`s by functions that
// record them. The last test uses instead the functions that `ensureWsTables` installs.
//
// What the tests establish:
//
//   * Role: opening a client handshake as a server, or a server handshake as a client, fails at once with EINVAL. A
//     `reject` of a client handshake completes at once. In all three cases no WebSocket entry is made, and the
//     handshake stays in its table.
//   * Heartbeat: when reading resumes after a pause, a heartbeat ping that is still unanswered gets a new deadline at
//     least 29 seconds away, although `WsConfig::heartbeatTimeout` is 0.
//   * Failed Close write: `writeClose` fails, a close that had received the peer's Close is reported as not clean, and
//     `startClose` still completes with success, once.
//   * Close after an abnormal end: `writeClose` fails with the same errno whether or not a Close was queued before the
//     connection ended.
//   * One Close: a protocol error or a heartbeat timeout after our Close was given to the port writes no second one.
//   * Failed response write: when the 101 response of an `open` cannot be written, either the open fails or a later
//     read is answered.
//   * Failed open: an `open` on a connection that has gone fails, and leaves no more WebSocket entries and stream
//     pairs than there were.
//
// Among what is not tested here: a `reject` of a server handshake, an open that succeeds and carries data, compression,
// streamed messages, and opens over HTTP/2. Frame parsing, handshake heads and compression have tests in
// EcoSystemCoreTest.cpp. Nothing here is built on Windows.

#include "EcoSystemCoreTest.hpp"

#include "eco-system/Core/Core.hpp"
#include "eco-system/WebSocket/WebSocket.hpp"
#include "eco-system/WebSocket/WsTables.hpp"

#include <cstdio>
#include <string>
#include <vector>

#include "eco-system/Core/ByteChannel.hpp"
#include "eco-system/Core/IoReactor.hpp"
#include "eco-system/Core/SocketUtil.hpp"
#include "eco-system/Socket/Conn.hpp"
#include "eco-system/Socket/SocketEvents.hpp"
#include "eco-system/Stream/StreamTable.hpp"
#include "eco-system/WebSocket/WsEvents.hpp"
#include "eco-system/WebSocket/WsFrame.hpp"
#include "eco-system/WebSocket/WsHandshake.hpp"
#include "eco-system/WebSocket/WsProtocol.hpp"

#include <cerrno>
#include <chrono>
#include <condition_variable>
#include <functional>
#include <memory>
#include <mutex>
#include <thread>
#include <utility>

#include <sys/socket.h>
#include <unistd.h>

using namespace Eco::System;

namespace {

// --- A role that does not match the handshake -----------------------------------------------------------------------

/// How each task resumed through `recordResume03` ended, in order: "ok", or "err:<code>:<message>".
/// `callNow` clears the list.
std::vector<std::string> g_resumed03;

/// Records in `g_resumed03` how the Task in `args[0]` ended, and returns unit. It is the code of a resume closure. A
/// Task that failed must carry an FErr, the pair `( code, message )`.
void* recordResume03(void* args[]) {
    HPointer task = dec(args[0]);
    auto* t = static_cast<Elm::Task*>(Allocator::instance().resolve(task));
    if (t->ctor == Elm::alloc::Task_Succeed) {
        g_resumed03.push_back("ok");
    } else {
        Tuple2* tup = asTuple2(t->value.p);
        g_resumed03.push_back("err:" + toStdString(tup->a.p) + ":" + toStdString(tup->b.p));
    }
    return reinterpret_cast<void*>(enc(alloc::unit()));
}

/// Returns its argument. It stands in for the `fromWire` and `toWire` closures, which these checks should never call,
/// because every open is refused.
void* identity03(void* args[]) { return args[0]; }

/// Builds a payload for `wsOpenBody`, which describes its shape: handshake `hsId`, status 101 with no headers, and
/// `role`, 0 for a client or 1 for a server. The other parameters are whole messages, 0 for the limit and the
/// durations, and no compression. A GC point; the result is not rooted.
HPointer openPayload(int64_t hsId, int64_t role) {
    HPointer rt = alloc::listNil(), first = alloc::listNil(), t1 = alloc::listNil(), t2 = alloc::listNil();
    HPointer ours = alloc::listNil(), peers = alloc::listNil(), t3 = alloc::listNil(), params = alloc::listNil();
    HPointer fw = alloc::listNil(), tw = alloc::listNil(), fns = alloc::listNil();
    Elm::StackRootGuard g({&rt, &first, &t1, &t2, &ours, &peers, &t3, &params, &fw, &tw, &fns});
    rt = alloc::tuple2(alloc::unboxedInt(101), alloc::boxed(alloc::listNil()), 0x1);
    first = alloc::tuple2(alloc::unboxedInt(hsId), alloc::boxed(rt), 0x1);
    t1 = alloc::tuple3(alloc::unboxedInt(role), alloc::unboxedInt(1), alloc::unboxedInt(0), 0x15);
    t2 = alloc::tuple3(alloc::unboxedInt(0), alloc::unboxedInt(0), alloc::unboxedInt(0), 0x15);
    ours = alloc::tuple2(alloc::boxed(alloc::elmFalse()), alloc::unboxedInt(15), 0x4);
    peers = alloc::tuple2(alloc::boxed(alloc::elmFalse()), alloc::unboxedInt(15), 0x4);
    t3 = alloc::tuple3(alloc::unboxedInt(-1), alloc::boxed(ours), alloc::boxed(peers), 0x1);
    params = alloc::tuple3(alloc::boxed(t1), alloc::boxed(t2), alloc::boxed(t3), 0);
    fw = alloc::allocClosureK(&identity03, 1, PK_Boxed);
    tw = alloc::allocClosureK(&identity03, 1, PK_Boxed);
    fns = alloc::tuple2(alloc::boxed(fw), alloc::boxed(tw), 0);
    return alloc::tuple3(alloc::boxed(first), alloc::boxed(params), alloc::boxed(fns), 0);
}

/// Builds a payload for `wsRejectBody`: handshake `hsId`, answered with status 403, no headers and the body "no". A GC
/// point; the result is not rooted.
HPointer rejectPayload(int64_t hsId) {
    HPointer body = alloc::listNil(), r = alloc::listNil();
    Elm::StackRootGuard g({&body, &r});
    body = alloc::allocStringFromUTF8("no");
    r = alloc::tuple3(alloc::unboxedInt(403), alloc::boxed(alloc::listNil()), alloc::boxed(body), 0x1);
    return alloc::tuple2(alloc::unboxedInt(hsId), alloc::boxed(r), 0x1);
}

/// Adds a client handshake with no connection to the table, as a finished `dial` adds one with a connection, and
/// returns its id.
int64_t addClientHandshake() {
    ensureWsTables();
    auto& t = wsTables();
    int64_t id = t.nextHsId++;
    t.handshakes.emplace(id, WsHandshakeEntry{nullptr, false});
    return id;
}

/// Calls the kernel body `body` with `captured` and a resume closure that records, and returns how the Task had ended
/// when `body` returned: "ok" or "err:<code>:<message>", or "parked" if it had not been resumed. A GC point.
template <typename Body>
std::string callNow(Body body, HPointer captured) {
    HPointer resume = alloc::listNil();
    Elm::StackRootGuard g({&captured, &resume});
    resume = alloc::allocClosureK(&recordResume03, 1, PK_Boxed);
    g_resumed03.clear();
    body(captured, resume);
    return g_resumed03.empty() ? std::string("parked") : g_resumed03.back();
}

/// Runs the child scenario "websocket/role-mismatch", and returns 0. It checks nothing itself. For each case it prints
/// a line "DEAD-35 <case>: <result of callNow> sockets+<n> hsLeft=<0|1>", which `testWsRoleMismatch` checks: `n` is the
/// number of WebSocket entries added, and `hsLeft` is 1 if the handshake is still in the table.
int scenarioRoleMismatch() {
    initCoreRuntime();
    ensureWsTables();
    auto report = [](const char* name, const std::string& got, size_t sockets0, int64_t hsId) {
        auto& t = wsTables();
        std::printf("DEAD-35 %s: %s sockets+%zu hsLeft=%d\n", name, got.c_str(), t.sockets.size() - sockets0,
                    t.handshakes.count(hsId) ? 1 : 0);
    };
    {   // A client handshake opened as a server (role 1).
        int64_t id = addClientHandshake();
        size_t s0 = wsTables().sockets.size();
        report("client-open-as-server", callNow(&wsOpenBody, openPayload(id, 1)), s0, id);
    }
    {   // A server handshake opened as a client (role 0).
        ensureWsTables();
        int64_t id = wsTablesAddServerHandshake(nullptr, kNoHold);
        size_t s0 = wsTables().sockets.size();
        report("server-open-as-client", callNow(&wsOpenBody, openPayload(id, 0)), s0, id);
    }
    {   // A client handshake rejected (only a server handshake can be answered with a rejection).
        int64_t id = addClientHandshake();
        size_t s0 = wsTables().sockets.size();
        report("client-reject", callNow(&wsRejectBody, rejectPayload(id)), s0, id);
    }
    std::fflush(stdout);
    return 0;
}

/// Returns what follows the label of case `name` on its line in `out`, the output of the child scenario, or "" if there
/// is no such line.
std::string caseLine(const std::string& out, const std::string& name) {
    std::string key = "DEAD-35 " + name + ": ";
    size_t p = out.find(key);
    if (p == std::string::npos) return std::string();
    size_t e = out.find('\n', p);
    return out.substr(p + key.size(), e == std::string::npos ? std::string::npos : e - p - key.size());
}

/// Runs "websocket/role-mismatch" and checks its three lines. Both opens must have failed at once with EINVAL. The
/// `reject`, whose Task cannot fail, must have been resumed at once, and how it ended is not checked. No case may have
/// added a WebSocket entry or removed the handshake. Without the check of the role, such a call would be accepted and
/// the handshake consumed.
void testWsRoleMismatch() {
    std::printf("websocket/open-or-reject-with-a-role-that-does-not-match-the-handshake\n");
    auto r = ChildScenario::runChildScenario("websocket/role-mismatch", {}, 20000);
    CHECK_MSG(r.ok(), r.describe() + "; stderr: " + r.err);
    const char* cases[] = {"client-open-as-server", "server-open-as-client", "client-reject"};
    for (const char* name : cases) {
        std::string line = caseLine(r.out, name);
        CHECK_MSG(!line.empty(), std::string("no result for ") + name + "; stdout: " + r.out);
        if (line.empty()) continue;
        bool rejectedNow = line.rfind("err:EINVAL", 0) == 0 && line.find("sockets+0") != std::string::npos;
        if (std::string(name) == "client-reject") {
            rejectedNow = line.rfind("parked", 0) != 0 && line.find("sockets+0") != std::string::npos;
        }
        rejectedNow = rejectedNow && line.find("hsLeft=1") != std::string::npos;
        CHECK_MSG(rejectedNow, std::string("DEAD-35 ") + name + ": " + line);
    }
}

}  // namespace

using namespace Eco::System;

namespace {

/// Returns the time on the reactor's clock, in milliseconds. `WsCore` sets its deadlines on the same clock.
int64_t nowMs() { return IoReactor::instance().nowMs(); }

/// Blocks the calling thread for at least `ms` milliseconds.
void sleepMs(int ms) { std::this_thread::sleep_for(std::chrono::milliseconds(ms)); }

/// Checks that a fault is absent: records a failed CHECK if `defect` is true. `id` is a label for the fault, and `how`
/// says what was seen.
///
/// Also prints a line with " ok: " or " FAILED: ". `runWebSocketTests` counts these lines in the child's output, so
/// each call adds one to the number it expects.
void expectFixed(const char* id, bool defect, const std::string& how) {
    std::printf("  %s %s: %s\n", id, defect ? "FAILED" : "ok", how.c_str());
    std::fflush(stdout);
    CHECK_MSG(!defect, std::string(id) + " reproduces: " + how);
}

/// Runs `fn` on the reactor thread and returns when it has finished, or aborts the process if that takes more than 10
/// seconds. It must not be called on the reactor thread, which would then wait for itself.
void onReactor(const std::function<void()>& fn) {
    std::mutex mu;
    std::condition_variable cv;
    bool done = false;
    IoReactor::instance().submit([&] {
        fn();
        {
            std::lock_guard<std::mutex> lk(mu);
            done = true;
        }
        cv.notify_all();
    });
    std::unique_lock<std::mutex> lk(mu);
    if (!cv.wait_for(lk, std::chrono::seconds(10), [&] { return done; })) {
        std::fprintf(stderr, "  FATAL: reactor command did not run within 10 s\n");
        std::abort();
    }
}

// --- Recording results ---------------------------------------------------------------------

/// The events that `recordWsEvent` has recorded, oldest first.
std::vector<WsEvent> g_events;

/// Moves `ev` to the end of `g_events`. It is a `WsEventDispatchFn`, and returns false because it resumes no task.
bool recordWsEvent(WsEvent& ev) {
    g_events.push_back(std::move(ev));
    return false;
}

/// The kinds of event that the tests record: those that `wsOpenOnConn` and a core that receives whole messages post.
constexpr WsEvent::Kind kRecordedKinds[] = {WsEvent::Kind::Opened, WsEvent::Kind::OpDone,
                                            WsEvent::Kind::PingDone, WsEvent::Kind::Closed};

/// Makes `recordWsEvent` the dispatch function of each kind in `kRecordedKinds`, for the whole process, and clears
/// `g_events`.
void installRecorders() {
    for (WsEvent::Kind k : kRecordedKinds) setWsEventDispatch(k, &recordWsEvent);
    g_events.clear();
}

/// Leaves each kind in `kRecordedKinds` without a dispatch function, so that its events are dropped, and clears
/// `g_events`. It does not put back functions that were installed before the recorders.
void removeRecorders() {
    for (WsEvent::Kind k : kRecordedKinds) setWsEventDispatch(k, nullptr);
    g_events.clear();
}

/// Empties the queue of `WsEvent`s. With the recorders installed, events of the recorded kinds and the current heap
/// generation go to `g_events`.
void drainWsEvents() { wsEventsDrain(); }

/// The channel results taken from the queue by `drainChannel`, oldest first.
std::vector<ChannelResult> g_results;

/// Moves every queued `ChannelResult` into `g_results`. The function that handles them in a program is not called.
void drainChannel() {
    ChannelResult r;
    while (tryPopChannelResult(r)) g_results.push_back(std::move(r));
}

/// Empties both queues, and forgets the results and events recorded so far.
void resetQueues() {
    drainChannel();
    g_results.clear();
    drainWsEvents();
    g_events.clear();
}

/// Takes in the queued channel results and returns the first recorded one that carries `token`, or null if there is
/// none. The pointer is valid until results are next taken in or cleared.
const ChannelResult* resultFor(uint64_t token) {
    drainChannel();
    for (const ChannelResult& r : g_results) {
        if (r.token == token) return &r;
    }
    return nullptr;
}

/// Takes in the queued events and returns the first recorded one of `kind` that carries `token`, or null if there is
/// none. A `token` of 0 matches any event of the kind. The pointer is valid until events are next taken in or cleared.
const WsEvent* eventOf(WsEvent::Kind kind, uint64_t token = 0) {
    drainWsEvents();
    for (const WsEvent& e : g_events) {
        if (e.kind == kind && (token == 0 || e.token == token)) return &e;
    }
    return nullptr;
}

/// Takes in the queued events and returns how many of `kind` are recorded.
int countEvents(WsEvent::Kind kind) {
    drainWsEvents();
    int n = 0;
    for (const WsEvent& e : g_events) n += e.kind == kind;
    return n;
}

/// Returns the errno and reason of `r` as text for a message, or "no result" if `r` is null.
std::string describeResult(const ChannelResult* r) {
    if (!r) return "no result";
    return "err " + std::to_string(r->err) + " (" + (r->err ? errnoName(r->err) : "0") + ") reason \"" +
           r->reason + "\"";
}

// --- The fake port -------------------------------------------------------------------------

/// A `WsPort` with no transport behind it, which records what the core asks for.
///
/// It is not a complete port. A write stays pending until the test calls `complete`, and one that is never completed
/// never has its `done` called. Deadlines never pass by themselves, and closing or aborting is only counted, so a test
/// calls the core's `portTimer`, `portData`, `portError` and `portClosed` itself.
struct FakeWsPort final : WsPort {
    /// One call of `portWrite`.
    struct Write {
        std::string bytes;
        std::function<void(int)> done;   ///< Null if the core gave none, and once `complete` has taken it.
    };
    std::vector<Write> writes;
    std::vector<std::pair<int, int64_t>> deadlines;   ///< Each `(timerId, monoMs)`, in call order.
    int graceful = 0;      ///< The number of calls of `portCloseGraceful`.
    int aborts = 0;        ///< The number of calls of `portAbort`.
    size_t outbound = 0;   ///< What `portOutbound` returns. The recorded writes do not change it.

    void portWrite(std::string bytes, std::function<void(int)> done) override {
        writes.push_back(Write{std::move(bytes), std::move(done)});
    }
    size_t portOutbound() const override { return outbound; }
    void portSetDeadline(int timerId, int64_t monoMs) override { deadlines.emplace_back(timerId, monoMs); }
    void portUpdateInterest() override {}
    void portCloseGraceful(int64_t) override { ++graceful; }
    void portAbort() override { ++aborts; }

    /// Returns the last deadline recorded for `timerId`, where 0 means that it was cancelled, or -1 if there is none.
    int64_t lastDeadline(int timerId) const {
        for (auto it = deadlines.rbegin(); it != deadlines.rend(); ++it) {
            if (it->first == timerId) return it->second;
        }
        return -1;
    }
    /// Returns the number of recorded writes that are Close frames. The core writes one frame with each `portWrite`,
    /// and the opcode is in the low four bits of a frame's first byte.
    int closeFrames() const {
        int n = 0;
        for (const Write& w : writes) {
            if (!w.bytes.empty() && (static_cast<unsigned char>(w.bytes[0]) & 0x0F) == ws::kOpClose) ++n;
        }
        return n;
    }
    /// Returns the index in `writes` of the first Close frame, or -1 if there is none.
    int firstCloseWrite() const {
        for (size_t i = 0; i < writes.size(); ++i) {
            if (!writes[i].bytes.empty() && (static_cast<unsigned char>(writes[i].bytes[0]) & 0x0F) == ws::kOpClose) {
                return static_cast<int>(i);
            }
        }
        return -1;
    }
    /// Completes write `i` with `err`, 0 for success, by calling its `done` if it has one. `i` must be an index in
    /// `writes`. A second call for the same write does nothing.
    void complete(size_t i, int err) {
        auto done = std::move(writes[i].done);
        writes[i].done = nullptr;
        if (done) done(err);
    }
};

/// A `WsCore` attached to a `FakeWsPort` of its own.
///
/// The destructor detaches the port and drops the recorded writes, without calling their `done` functions, which share
/// ownership of the core. A rig must not be copied, although the compiler allows it, because the core keeps a pointer
/// to the port of the original.
struct CoreRig {
    FakeWsPort port;
    std::shared_ptr<WsCore> core;
    /// Makes the core from `cfg`, with the current heap generation and a fixed `wsId` put in, and attaches it.
    /// `outbound` is the number of unsent bytes the port reports; from `WsCore::kWriteHighBytes` up, the core keeps
    /// data, and a Close that `writeClose` or `startClose` asked for, in its own queue.
    explicit CoreRig(WsConfig cfg, size_t outbound = 0) {
        cfg.gen = currentHeapGeneration();
        cfg.wsId = 5000;
        port.outbound = outbound;
        core = std::make_shared<WsCore>(cfg);
        core->attach(&port);
    }
    ~CoreRig() {
        core->detachPort(&port);
        port.writes.clear();
        core.reset();
    }
};

/// Returns one frame with FIN set, `opcode` and `payload`, not masked, as a client receives it from a server. `opcode`
/// may be one that the protocol reserves.
std::string serverFrame(uint8_t opcode, const std::string& payload) {
    return ws::encodeFrame(true, opcode, payload.data(), payload.size(), nullptr);
}

/// Gives `bytes` to `core` as received data.
void feed(WsCore& core, const std::string& bytes) { core.portData(bytes.data(), bytes.size()); }

/// The channel id put in the requests to a core. The value is arbitrary: the tests find a result by its token.
constexpr uint64_t kChan = 7;

// --- Heartbeat -----------------------------------------------------------------------------

/// Checks the deadline for the answer to a heartbeat ping when `heartbeatTimeout` is 0, which stands for 30 seconds.
///
/// After the ping is sent the deadline must be at least 29 seconds away. The pause in reading must cancel it, and when
/// reads end the pause it must again be at least 29 seconds away. If the 0 were taken literally there, the deadline
/// would have passed already, and the peer would have no time to answer.
void testWsCoreHeartbeatResume() {
    std::printf("websocket/heartbeat-ping-deadline-after-a-read-pause\n");
    resetQueues();
    WsConfig cfg;
    cfg.heartbeatInterval = 50;
    cfg.heartbeatTimeout = 0;
    CoreRig rig(cfg);
    sleepMs(60);
    rig.core->portTimer(Conn::kTimerHeartbeat);
    const int64_t afterPing = nowMs();
    const int64_t pingDeadline = rig.port.lastDeadline(Conn::kTimerPong);
    CHECK_MSG(rig.port.writes.size() == 1, "heartbeat ping not written: " + std::to_string(rig.port.writes.size()));
    CHECK_MSG(pingDeadline >= afterPing + 29000, "first ping deadline " + std::to_string(pingDeadline - afterPing));

    // The messages number more than `WsCore::kReadHighCount`, which pauses reading. The 200 reads below bring the queue
    // under it again.
    std::string many;
    for (int i = 0; i < 1100; ++i) many += serverFrame(ws::kOpText, "x");
    rig.port.deadlines.clear();
    feed(*rig.core, many);
    const bool paused = rig.port.lastDeadline(Conn::kTimerPong) == 0;
    CHECK_MSG(paused, "reading did not pause (no kTimerPong <- 0)");
    rig.port.deadlines.clear();
    for (uint64_t t = 1; t <= 200; ++t) rig.core->reqRead(kChan, 11000 + t);
    drainChannel();
    const int64_t resumed = nowMs();
    const int64_t after = rig.port.lastDeadline(Conn::kTimerPong);
    CHECK_MSG(after > 0, "no pong deadline re-armed after the reads (" + std::to_string(after) + ")");
    if (!paused || after <= 0) return;
    const bool defect = after < resumed + 29000;
    expectFixed("WS-11", defect,
                      "pong deadline after resume = now + " + std::to_string(after - resumed) + " ms");
}

// --- Closing -------------------------------------------------------------------------------

/// Checks what a failed write of our Close frame does, in three cases:
///
///   * (a) `writeClose` is still waiting while the write is pending. After the write and then the transport fail with
///     EPIPE, it must have failed; the errno is not checked.
///   * (b) The peer's Close arrives while ours is pending, and must not be answered with another. After our write fails
///     and the transport goes, the `Closed` event must say that the end was not clean.
///   * (c) `startClose` must post one `OpDone`, a success, although the write failed, because the Task of
///     `wsCloseBody` cannot fail.
void testWsCoreCloseWriteFails() {
    std::printf("websocket/failed-close-write-fails-write-close-and-handshake\n");
    resetQueues();
    installRecorders();
    bool defectA = false, defectB = false;
    std::string howA, howB;
    {
        CoreRig rig(WsConfig{});
        rig.core->writeClose(kChan, 1);
        const int ci = rig.port.firstCloseWrite();
        CHECK_MSG(ci >= 0, "(a) Close frame not handed to the port");
        CHECK_MSG(resultFor(1) == nullptr, "(a) writeClose completed before its write");
        if (ci >= 0) {
            rig.port.complete(static_cast<size_t>(ci), EPIPE);
            rig.core->portError(EPIPE, "write EPIPE");
            const ChannelResult* r = resultFor(1);
            CHECK_MSG(r != nullptr, "(a) writeClose never completed");
            if (r) {
                defectA = r->err == 0;
                howA = "(a) writeClose after a failed Close write: " + describeResult(r);
            }
        }
    }
    resetQueues();
    {
        CoreRig rig(WsConfig{});
        rig.core->writeClose(kChan, 2);
        const int ci = rig.port.firstCloseWrite();
        CHECK_MSG(ci >= 0, "(b) Close frame not handed to the port");
        feed(*rig.core, serverFrame(ws::kOpClose, ws::closePayload(ws::kCloseNormal, "")));
        CHECK_MSG(rig.port.closeFrames() == 1, "(b) an echo was written although our Close was queued");
        if (ci >= 0) {
            rig.port.complete(static_cast<size_t>(ci), ECANCELED);
            rig.core->portClosed();
            const WsEvent* ev = eventOf(WsEvent::Kind::Closed);
            CHECK_MSG(ev != nullptr, "(b) no Closed event");
            if (ev) {
                defectB = ev->clean;
                howB = "(b) Closed after a failed Close write: code " + std::to_string(ev->closeCode) +
                       " clean " + (ev->clean ? "true" : "false");
            }
        }
    }
    expectFixed("WS-12", defectA, howA);
    expectFixed("WS-12", defectB, howB);

    resetQueues();
    {
        CoreRig rig(WsConfig{});
        rig.core->startClose(ws::kCloseNormal, "", 3);
        const int ci = rig.port.firstCloseWrite();
        CHECK_MSG(ci >= 0, "(c) Close frame not handed to the port");
        if (ci >= 0) {
            rig.port.complete(static_cast<size_t>(ci), EPIPE);
            rig.core->portError(EPIPE, "write EPIPE");
            const WsEvent* ev = eventOf(WsEvent::Kind::OpDone, 3);
            CHECK_MSG(ev != nullptr && !ev->failed, "(c) startClose did not post OpDone success");
            CHECK_MSG(countEvents(WsEvent::Kind::OpDone) == 1, "(c) OpDone posted more than once");
        }
    }
    removeRecorders();
}

/// Checks that `writeClose` after an abnormal end does not succeed merely because a Close had been queued before it.
///
/// In (a) the Close is still in the core's queue when the connection is reset. The `writeClose` that queued it must
/// fail with ECANCELED, and a second one is made after the end. In (b) the connection is reset with no Close before it,
/// and `writeClose` must fail with ECANCELED. The second `writeClose` of (a) must give the same errno as (b); the
/// reasons are not compared.
void testWsCoreLateCloseAfterAbnormalEnd() {
    std::printf("websocket/write-close-after-an-abnormal-end\n");
    resetQueues();
    installRecorders();
    const ChannelResult* first = nullptr;
    ChannelResult late, control;
    bool haveLate = false, haveControl = false;
    {
        // (a) With 1 MiB reported as unsent, the core does not give its Close to the port.
        CoreRig rig(WsConfig{}, 1024 * 1024);
        rig.core->writeClose(kChan, 1);
        CHECK_MSG(rig.port.closeFrames() == 0, "(a) Close frame handed to a full port");
        rig.core->portError(ECONNRESET, "read ECONNRESET");
        first = resultFor(1);
        CHECK_MSG(first != nullptr && first->err == ECANCELED,
                  "(a) the dropped Close's writeClose: " + describeResult(first));
        rig.core->writeClose(kChan, 2);
        if (const ChannelResult* r = resultFor(2)) {
            late = *r;
            haveLate = true;
        }
    }
    {
        CoreRig rig(WsConfig{}, 1024 * 1024);
        rig.core->portError(ECONNRESET, "read ECONNRESET");
        rig.core->writeClose(kChan, 3);
        if (const ChannelResult* r = resultFor(3)) {
            control = *r;
            haveControl = true;
        }
    }
    CHECK_MSG(haveLate, "(a) the late writeClose never completed");
    CHECK_MSG(haveControl && control.err == ECANCELED,
              "(b) control writeClose after the end: " + describeResult(haveControl ? &control : nullptr));
    removeRecorders();
    if (!haveLate || !haveControl) return;
    const bool defect = late.err != control.err;
    expectFixed("WS-13", defect,
                      "late writeClose: " + describeResult(&late) + "; control: " + describeResult(&control));
}

/// Checks that a connection that fails while our Close is with the port, its write not yet completed, writes no second
/// Close frame.
///
/// In (a) a frame with a reserved opcode arrives, which must fail the connection with code 1002. In (b) the deadline of
/// a heartbeat ping passes, which must end the WebSocket with code 1006.
void testWsCoreSingleCloseFrame() {
    std::printf("websocket/fail-with-writes-no-second-close\n");
    resetQueues();
    installRecorders();
    int closesA = -1, closesB = -1;
    {
        CoreRig rig(WsConfig{});
        rig.core->startClose(ws::kCloseNormal, "bye", 1);
        CHECK_MSG(rig.port.closeFrames() == 1, "(a) our Close frame not handed to the port");
        feed(*rig.core, serverFrame(0x3, "zz"));
        const WsEvent* ev = eventOf(WsEvent::Kind::Closed);
        CHECK_MSG(ev != nullptr && ev->closeCode == ws::kCloseProtocolError,
                  "(a) the reserved opcode did not fail the connection with 1002");
        closesA = rig.port.closeFrames();
    }
    resetQueues();
    {
        WsConfig cfg;
        cfg.heartbeatInterval = 30;
        cfg.heartbeatTimeout = 30;
        CoreRig rig(cfg);
        sleepMs(40);
        rig.core->portTimer(Conn::kTimerHeartbeat);
        CHECK_MSG(rig.port.writes.size() == 1, "(b) heartbeat ping not written");
        rig.core->startClose(ws::kCloseNormal, "", 2);
        CHECK_MSG(rig.port.closeFrames() == 1, "(b) our Close frame not handed to the port");
        sleepMs(40);
        rig.core->portTimer(Conn::kTimerPong);
        const WsEvent* ev = eventOf(WsEvent::Kind::Closed);
        CHECK_MSG(ev != nullptr && ev->closeCode == ws::kCloseAbnormal,
                  "(b) the heartbeat timeout did not fail the connection");
        closesB = rig.port.closeFrames();
    }
    removeRecorders();
    expectFixed("WS-16", closesA > 1, "(a) protocol error after our Close: " + std::to_string(closesA) +
                                                " Close frames written");
    expectFixed("WS-16", closesB > 1, "(b) heartbeat timeout after our Close: " + std::to_string(closesB) +
                                                " Close frames written");
}

// --- An open whose response cannot be written ----------------------------------------------

/// A transport whose reads always ask to be called again, and whose writes and shutdowns always fail, the writes with
/// EPIPE. It does not use the socket.
class FailingWriteTransport final : public Transport {
public:
    ssize_t read(char*, size_t) override {
        wantRead = true;
        wantWrite = false;
        return -1;
    }
    ssize_t write(const char*, size_t) override {
        wantRead = wantWrite = false;
        errNo = EPIPE;
        errCode = "EPIPE";
        return -2;
    }
    int shutdownWrite() override { return -1; }
};

/// Checks that an open whose 101 response cannot be written does not leave the WebSocket's reader waiting for ever.
///
/// `wsOpenOnConn` must post an `Opened` event. If that reports success, a read made afterwards must be answered within
/// about half a second; the answer itself is not checked. If it reports failure, nothing more is required.
void testWsOpenWriteFails() {
    std::printf("websocket/h1-open-whose-101-response-write-fails\n");
    resetQueues();
    installRecorders();
    int sv[2];
    CHECK(::socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, sv) == 0);
    CHECK(setNonBlocking(sv[0]) == 0);
    std::shared_ptr<Conn> c;
    bool open = false;
    onReactor([&] {
        c = Conn::makeAccepted(sv[0], true, std::make_unique<FailingWriteTransport>());
        CHECK(IoReactor::instance().add(c, sv[0]) != 0);
        c->beginServer(0, [](Conn&, bool ok) { CHECK(ok); });
        open = c->phase() == Conn::Phase::Open;
        // With a `gone` callback the protocol is in watch mode, as for an HTTP/1.1 upgrade of `Http.Server`.
        c->setProtocol(std::make_unique<HoldProtocol>([] {}), std::string());
    });
    CHECK_MSG(open, "the test Conn did not open");
    WsConfig cfg;
    cfg.server = true;
    cfg.gen = currentHeapGeneration();
    cfg.wsId = 5100;
    auto core = std::make_shared<WsCore>(cfg);
    const uint64_t tok = 5101;
    onReactor([&] {
        wsOpenOnConn(c, core, "HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\n\r\n", tok, cfg.gen,
                     cfg.wsId);
    });
    const WsEvent* opened = nullptr;
    for (int i = 0; i < 100 && !opened; ++i) {
        opened = eventOf(WsEvent::Kind::Opened, tok);
        if (!opened) sleepMs(5);
    }
    CHECK_MSG(opened != nullptr, "no Opened event posted");
    bool openedOk = opened && !opened->failed;
    onReactor([&] { core->reqRead(kChan, 5102); });
    for (int i = 0; i < 100; ++i) {
        drainChannel();
        if (resultFor(5102)) break;
        sleepMs(5);
    }
    const ChannelResult* rr = resultFor(5102);
    std::string connState;
    onReactor([&] {
        connState = std::string("conn phase ") + (c->phase() == Conn::Phase::Open ? "Open" : "not Open") +
                    (c->aborted() ? ", aborted" : "");
        c->abort(false);
        c.reset();
    });
    ::close(sv[1]);
    removeRecorders();
    if (!opened) return;
    const bool defect = openedOk && rr == nullptr;
    expectFixed("WS-NEW-1", defect,
                      std::string("Opened ") + (openedOk ? "succeeded" : "failed") + ", reqRead: " +
                          (rr ? describeResult(rr) : "no answer within 500 ms") + ", " + connState);
}

// --- An open that fails --------------------------------------------------------------------

/// How each task resumed through `recordResumeEval` ended, in order: "ok" or "err".
std::vector<std::string> g_resumed;

/// Records in `g_resumed` whether the Task in `args[0]` succeeded, and returns unit. It is the code of a resume
/// closure.
void* recordResumeEval(void* args[]) {
    HPointer task = dec(args[0]);
    auto* t = static_cast<Elm::Task*>(Allocator::instance().resolve(task));
    g_resumed.push_back(t->ctor == alloc::Task_Succeed ? "ok" : "err");
    return reinterpret_cast<void*>(enc(alloc::unit()));
}

/// Returns its argument. It stands in for the `fromWire` and `toWire` closures, which the stream pairs keep but should
/// never call here, because no message is read or written.
void* identityEval(void* args[]) { return args[0]; }

/// Allocates a closure over `fn` that takes one boxed argument. A GC point; the result is not rooted.
HPointer nativeClosure1(EvalFunction fn) { return alloc::allocClosureK(fn, 1, PK_Boxed); }

/// Builds a payload for `wsOpenBody`, which describes its shape, that opens server handshake `hsId`: status 101 with no
/// headers, the server role, whole messages of up to 1 MiB, no heartbeat, a close timeout of 30 seconds and no
/// compression.
///
/// A GC point; the result is not rooted. `fromWire` and `toWire` are rooted during the call, and updated if a
/// collection moves the closures.
HPointer openCaptured(int64_t hsId, HPointer& fromWire, HPointer& toWire) {
    HPointer resp = alloc::listNil(), first = alloc::listNil(), p1 = alloc::listNil(), p2 = alloc::listNil();
    HPointer ours = alloc::listNil(), peers = alloc::listNil(), p3 = alloc::listNil(), params = alloc::listNil();
    HPointer fns = alloc::listNil();
    Elm::StackRootGuard g({&resp, &first, &p1, &p2, &ours, &peers, &p3, &params, &fns, &fromWire, &toWire});
    resp = alloc::tuple2(alloc::unboxedInt(101), alloc::boxed(alloc::listNil()), 0x1);
    first = alloc::tuple2(alloc::unboxedInt(hsId), alloc::boxed(resp), 0x1);
    p1 = alloc::tuple3(alloc::unboxedInt(1), alloc::unboxedInt(1), alloc::unboxedInt(1 << 20), 0x15);
    p2 = alloc::tuple3(alloc::unboxedInt(0), alloc::unboxedInt(0), alloc::unboxedInt(30000), 0x15);
    ours = alloc::tuple2(alloc::boxed(alloc::elmFalse()), alloc::unboxedInt(15), 0x4);
    peers = alloc::tuple2(alloc::boxed(alloc::elmFalse()), alloc::unboxedInt(15), 0x4);
    p3 = alloc::tuple3(alloc::unboxedInt(-1), alloc::boxed(ours), alloc::boxed(peers), 0x1);
    params = alloc::tuple3(alloc::boxed(p1), alloc::boxed(p2), alloc::boxed(p3), 0);
    fns = alloc::tuple2(alloc::boxed(fromWire), alloc::boxed(toWire), 0);
    return alloc::tuple3(alloc::boxed(first), alloc::boxed(params), alloc::boxed(fns), 0);
}

/// Checks that an `open` on a server handshake whose connection was aborted fails, and leaves no WebSocket entry or
/// stream pair behind.
///
/// The Task must be resumed once, with a failure whose code is not checked. Within about two seconds more, the tables
/// must hold no more WebSocket entries and stream pairs than before the call. Elm never receives the ids of what a
/// failed open made, so the program could not release it itself.
///
/// The recorders must not be installed. `ensureWsTables` installs the real dispatch functions only on its first call in
/// a process, so if that call comes before a test that uses the recorders, they are lost for the kinds in
/// `kRecordedKinds`.
void testWsFailedOpenLeavesEntry() {
    std::printf("websocket/failed-open-leaves-no-entry-or-stream-pairs\n");
    resetQueues();
    ensureWsTables();
    int sv[2];
    CHECK(::socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, sv) == 0);
    CHECK(setNonBlocking(sv[0]) == 0);
    std::shared_ptr<Conn> c;
    onReactor([&] {
        c = Conn::makeAccepted(sv[0], true, makePlainTransport(sv[0]));
        CHECK(IoReactor::instance().add(c, sv[0]) != 0);
        c->beginServer(0, [](Conn&, bool ok) { CHECK(ok); });
        c->setProtocol(std::make_unique<HoldProtocol>([] {}), std::string());
    });
    const int64_t hsId = wsTablesAddServerHandshake(c, kNoHold);
    onReactor([&] { c->abort(false); });
    const size_t socketsBefore = wsTables().sockets.size();
    const size_t streamsBefore = streamTable().size();
    g_resumed.clear();
    {
        HPointer fromWire = alloc::listNil(), toWire = alloc::listNil(), cap = alloc::listNil(),
                 resume = alloc::listNil();
        Elm::StackRootGuard g({&fromWire, &toWire, &cap, &resume});
        fromWire = nativeClosure1(&identityEval);
        toWire = nativeClosure1(&identityEval);
        cap = openCaptured(hsId, fromWire, toWire);
        resume = nativeClosure1(&recordResumeEval);
        wsOpenBody(cap, resume);
    }
    for (int i = 0; i < 400 && g_resumed.empty(); ++i) {
        wsEventsDrain();
        if (g_resumed.empty()) sleepMs(5);
    }
    CHECK_MSG(g_resumed.size() == 1 && g_resumed[0] == "err",
              "open on a gone connection did not fail: " + (g_resumed.empty() ? std::string("not resumed") : g_resumed[0]));
    // The readable's pair is erased only when its first read, which was requested when the pair was made, has been
    // answered and `channelDrain` has handled the answer.
    size_t socketsAfter = 0, streamsAfter = 0;
    for (int i = 0; i < 400; ++i) {
        channelDrain();
        wsEventsDrain();
        socketsAfter = wsTables().sockets.size();
        streamsAfter = streamTable().size();
        if (socketsAfter <= socketsBefore && streamsAfter <= streamsBefore) break;
        sleepMs(5);
    }
    onReactor([&] { c.reset(); });
    ::close(sv[1]);
    if (g_resumed.size() != 1 || g_resumed[0] != "err") return;
    const bool defect = socketsAfter > socketsBefore || streamsAfter > streamsBefore;
    expectFixed("WS-21", defect,
           "after the failed open: " + std::to_string(socketsAfter - socketsBefore) + " WsEntry and " +
               std::to_string(streamsAfter - streamsBefore) + " stream pairs left");
}

/// Runs the child scenario "websocket/core-and-open-path", and returns 0 if no check has failed in this process, and 1
/// otherwise.
int scenarioWsCoreAndOpenPath() {
    initCoreRuntime();
    testWsCoreHeartbeatResume();
    testWsCoreCloseWriteFails();
    testWsCoreLateCloseAfterAbnormalEnd();
    testWsCoreSingleCloseFrame();
    testWsOpenWriteFails();
    testWsFailedOpenLeavesEntry();   // last, once the recorders are no longer needed
    return CoreTest::g_failures == 0 ? 0 : 1;
}

}  // namespace

/// Runs both child scenarios and checks how they ended. The output of the second is copied to stdout, and must hold
/// eight lines printed by `expectFixed`, so that a test that returns early is noticed.
void runWebSocketTests() {
    testWsRoleMismatch();
    std::printf("websocket/core-and-open-path checks (child)\n");
    auto r = ChildScenario::runChildScenario("websocket/core-and-open-path", {}, 60000);
    std::fputs(r.out.c_str(), stdout);
    int checks = 0;
    for (const char* tag : {" ok: ", " FAILED: "}) {
        for (size_t p = r.out.find(tag); p != std::string::npos; p = r.out.find(tag, p + 1)) ++checks;
    }
    CHECK_MSG(r.ok(), r.describe() + "; stderr: " + r.err);
    CHECK_MSG(checks == 8, "expected 8 checks of fixed bugs in the child, got " + std::to_string(checks));
}

/// Registers the two child scenarios of this file.
void registerWebSocketScenarios() {
    ChildScenario::add("websocket/role-mismatch", scenarioRoleMismatch);
    ChildScenario::add("websocket/core-and-open-path", scenarioWsCoreAndOpenPath);
}
