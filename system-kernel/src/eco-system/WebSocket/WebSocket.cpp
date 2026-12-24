//===- WebSocket.cpp - eco/system kernel module WebSocket -----------------===//
//
// Two rules about the Elm heap shape the bodies. An allocation there may move objects, so a body copies what it needs
// out of its payload before it first allocates; the braced scopes that read a payload do not allocate on the Elm heap.
// And the reactor and pool threads may not touch the heap, so reactor commands and pool jobs capture only shared
// pointers and copied values.
//
// Reactor commands run in the order they were submitted. A body that creates streams submits the command that makes the
// WebSocket or message ready for them first, so that it runs before any request the streams make.
//
// A TLS dial takes two Tasks. The first builds the TLS settings on the worker pool, because that can block. Its result
// is the second Task, which starts the dial. The dial's inputs wait between the two in `PendingTable`.
//
//===----------------------------------------------------------------------===//

#include "eco-system/WebSocket/WebSocket.hpp"

#include "eco-system/Core/IoReactor.hpp"
#include "eco-system/Core/SysWorkPool.hpp"
#include "eco-system/Socket/FaceProtocol.hpp"
#include "eco-system/Socket/SocketTables.hpp"
#include "eco-system/Stream/Stream.hpp"
#include "eco-system/Tls/TlsContext.hpp"
#include "eco-system/Tls/TlsTransport.hpp"
#include "eco-system/WebSocket/H2StreamPort.hpp"
#include "eco-system/WebSocket/Http2Client.hpp"
#include "eco-system/WebSocket/WsChannel.hpp"
#include "eco-system/WebSocket/WsHandshake.hpp"
#include "eco-system/WebSocket/WsProtocol.hpp"
#include "eco-system/WebSocket/WsTables.hpp"
#include "platform/TestHooks.hpp"

#include <cstdlib>
#include <cstring>
#include <stdexcept>
#include <unordered_map>
#include <utility>
#include <vector>

namespace Eco::System {

namespace {

/// The message of the ENOTSUP failures on Windows. Unused in other builds.
[[maybe_unused]] constexpr const char* kWindows = "eco/system: WebSockets are not supported on Windows yet";

/// Returns the process's reactor.
IoReactor& reactor() { return IoReactor::instance(); }

// --- Payload decoding (no allocation) ---------------------------------------------

/// Returns whether `b`, an Elm Bool, is True. Does not allocate.
bool isElmTrue(HPointer b) { return ::Elm::hpBits(b) == ::Elm::hpBits(alloc::elmTrue()); }

/// Returns the Int in `u`, which is field `slot` of a tuple whose `header.unboxed` is `mask`. The field may hold the
/// Int raw or refer to a boxed one. Does not allocate.
int64_t slotInt(const Unboxable& u, u32 mask, int slot) {
    if (Elm::tupleFieldKind(mask, slot) == 1) return u.i;
    return static_cast<ElmInt*>(Allocator::resolveFast(u.p))->value;
}

/// Returns the value of the boxed Int `captured`, which must not be a raw one. Does not allocate. Nothing calls it.
int64_t payloadInt(HPointer captured) {
    return static_cast<ElmInt*>(Allocator::resolveFast(captured))->value;
}

/// Copies the Elm `List ( String, String )` `list` into a `HeaderList`, in order. Does not allocate on the Elm heap.
HeaderList headerPairs(HPointer list) {
    HeaderList out;
    for (alloc::ListCursor c(list); !c.done(); c.next()) {
        Tuple2* t = asTuple2(c.current().p);
        HPointer n = t->a.p;
        HPointer v = t->b.p;
        out.emplace_back(toStdString(n), toStdString(v));
    }
    return out;
}

/// Completes the waiting Task of a body that has not parked `resume`, by calling `resume` with `task`, and returns
/// `()`, the kill handle that cancels nothing. The caller must have rooted `resume`, but not `task`.
HPointer resumeNow(HPointer& resume, HPointer task) {
    Elm::StackRootGuard g(&task);
    Scheduler::callClosure1(resume, task);
    return alloc::unit();
}

// --- dial ---------------------------------------------------------------------------

/// The inputs of a dial, copied out of the payload that `wsDialBody` describes.
struct DialArgs {
    std::vector<std::string> addresses;
    int64_t port = 0;
    int64_t timeoutMs = 0;
    bool tls = false;
    std::string serverName;
    int64_t verification = 0;  ///< The verification mode that `buildTlsClientConfig` takes.
    std::string pem;
    std::string request;   ///< The serialized HTTP/1.1 request head.
    // For HTTP/2. `target` is always the request target; `authority` and `h2Headers` are filled only if `http2` was
    // asked for.
    bool http2 = false;
    std::string target, authority;
    HeaderList h2Headers;
};

/// Derives the fields of an HTTP/2 extended CONNECT from the HTTP/1.1 request `headers`.
///
/// The value of Host is written to `authority`, unchecked; the last one counts, and without one `authority` is left as
/// it was. The other headers are appended to `out` in order with their names in lower case, except these: Upgrade,
/// Connection, Keep-Alive, Proxy-Connection, Transfer-Encoding and TE, which describe an HTTP/1.1 connection;
/// Sec-WebSocket-Key, which the CONNECT does without; names that are empty or start with a colon, the mark of HTTP/2's
/// own fields; and any header that fails `httpHeaderValid`.
void h2RequestFields(const HeaderList& headers, std::string& authority, HeaderList& out) {
    for (const auto& [name, value] : headers) {
        std::string n = name;
        for (char& ch : n) {
            if (ch >= 'A' && ch <= 'Z') ch = static_cast<char>(ch + 32);
        }
        if (n == "host") {
            authority = value;
            continue;
        }
        if (n == "upgrade" || n == "connection" || n == "sec-websocket-key" || n == "keep-alive" ||
            n == "proxy-connection" || n == "transfer-encoding" || n == "te" || n.empty() || n[0] == ':')
            continue;
        if (!httpHeaderValid(name, value)) continue;
        out.emplace_back(std::move(n), value);
    }
}

#ifndef _WIN32

/// A TLS dial whose TLS settings have been built and which has not started: its inputs and the settings.
struct PendingDial {
    DialArgs args;
    std::shared_ptr<TlsClientConfig> cfg;
    std::shared_ptr<TlsClientConfig> cfgH1;   ///< Offers only http/1.1, for a redial; null unless `cfg` offers h2.
};

/// The TLS dials of one heap generation that are between their two Tasks, keyed by an id that the second Task carries.
///
/// An entry stays until the second Task runs. If the process is killed before that, it stays until the generation
/// changes.
struct PendingTable {
    std::unordered_map<int64_t, PendingDial> m;
    int64_t next = 1;    ///< The next id. It is not reset with the entries.
    uint64_t gen = 0;    ///< The heap generation of the entries; meaningful once `init` is true.
    bool init = false;
};

/// Returns the table of pending dials, which is never destroyed, emptying it first if the heap generation has changed
/// since the last call. Eco thread only.
PendingTable& pendingTable() {
    static auto* t = new PendingTable();
    uint64_t g = currentHeapGeneration();
    if (!t->init || t->gen != g) {
        t->init = true;
        t->gen = g;
        t->m.clear();
    }
    return *t;
}

/// Starts the dial that `a` describes, parks `resume` to wait for its result, and returns the kill handle that cancels
/// it.
///
/// `factory` makes the transport, or is null for plain TCP. `h1Factory` makes the TLS transport that offers only
/// HTTP/1.1, for a redial; if it is null, HTTP/2 is not used. The time limit of `a` starts here.
///
/// The caller must have rooted `resume`. `token` and `counted` are the variables of its `ECO_SYSTEM_ASYNC_GUARD`, which
/// this sets to the resume token and true when it parks.
HPointer startDial(DialArgs a, TransportFactory factory, TransportFactory h1Factory, HPointer& resume,
                   uint64_t& token, bool& counted) {
    ensureWsTables();
    auto& s = Scheduler::instance();
    token = s.parkResume(resume, HoldKind::Task, "WebSocket.dial");
    counted = true;
    DialSpec spec;
    spec.addresses = std::move(a.addresses);
    spec.port = a.port;
    spec.deadlineMs = a.timeoutMs > 0 ? reactor().nowMs() + a.timeoutMs : 0;
    spec.factory = std::move(factory);
    spec.isTls = a.tls;
    spec.request = std::move(a.request);
    spec.http2 = a.http2 && a.tls && h1Factory != nullptr;
    spec.h1Factory = std::move(h1Factory);
    spec.target = std::move(a.target);
    spec.authority = std::move(a.authority);
    spec.h2Headers = std::move(a.h2Headers);
    spec.token = token;
    spec.gen = currentHeapGeneration();
    auto job = std::make_shared<DialJob>(std::move(spec));
    wsTables().pendingDials[token] = job;
    reactor().submit([job] { job->start(); });
    return makeKillHandle(token, &cancelPendingDial);
}

/// Starts a TLS dial whose settings are built; the body of the dial's second Task.
///
/// `captured` is the id of its `PendingTable` entry, a raw Int, and the entry is removed. The Task gives the result of
/// the dial, or fails with ECANCELED "connect ECANCELED" if there is no such entry, as after a heap reset.
HPointer dialStage2Body(uint64_t captured, HPointer resume) {
    uint64_t token = 0;
    bool counted = false;
    ECO_SYSTEM_ASYNC_GUARD(FErr, resume, token, counted,
        int64_t id = static_cast<int64_t>(captured);
        auto& t = pendingTable();
        auto it = t.m.find(id);
        if (it == t.m.end()) return resumeNow(resume, failFErr("ECANCELED", "connect ECANCELED"));
        PendingDial p = std::move(it->second);
        t.m.erase(it);
        TransportFactory factory = makeTlsClientFactory(std::move(p.cfg));
        TransportFactory h1 = p.cfgH1 ? makeTlsClientFactory(std::move(p.cfgH1)) : TransportFactory();
        return startDial(std::move(p.args), std::move(factory), std::move(h1), resume, token, counted);
    )
}

/// What the pool job of a TLS dial's first Task produces: the TLS settings with the dial's inputs, or, when `code` is
/// not empty, a failure.
struct DialPrep {
    DialArgs args;
    std::shared_ptr<TlsClientConfig> cfg, cfgH1;   ///< As in `PendingDial`.
    std::string code, message;
};

/// Returns the Task that a TLS dial continues with once its pool job has finished: a failure if the job failed,
/// otherwise the dial's second Task, whose inputs it moves from `pr` to the `PendingTable`. A `CompleteFn`; `pr` must
/// hold a `DialPrep`.
HPointer dialPrepared(PoolResult& pr) {
    auto& r = pr.as<DialPrep>();
    if (!r.code.empty()) return failFErr(r.code, r.message);
    auto& t = pendingTable();
    int64_t id = t.next++;
    t.m.emplace(id, PendingDial{std::move(r.args), std::move(r.cfg), std::move(r.cfgH1)});
    return makeAsyncBindingRaw<dialStage2Body>(static_cast<uint64_t>(id), Elm::PK_Int);
}

#endif // !_WIN32

/// Builds the Elm tuple `( code, reason, clean )` of `info`. Allocates on the Elm heap; the result is not rooted.
HPointer closeInfoTuple(const WsCloseInfo& info) {
    HPointer reason = alloc::allocStringFromUTF8(info.reason);
    return alloc::tuple3(alloc::unboxedInt(info.code), alloc::boxed(reason),
                         alloc::boxed(info.clean ? alloc::elmTrue() : alloc::elmFalse()), 0x1);
}

} // namespace

// ---------------------------------------------------------------------------
// Kernel bodies
// ---------------------------------------------------------------------------

HPointer wsHandshakeKeyBody(HPointer /*captured*/) {
    ECO_SYSTEM_BODY_GUARD(Never,
        std::string key = wsNewKey();
        std::string accept = wsAcceptFor(key);
        HPointer k = alloc::allocStringFromUTF8(key);
        HPointer a = alloc::listNil();
        HPointer pair = alloc::listNil();
        Elm::StackRootGuard g({&k, &a, &pair});
        a = alloc::allocStringFromUTF8(accept);
        pair = alloc::tuple2(alloc::boxed(k), alloc::boxed(a), 0);
        return succeed(pair);
    )
}

HPointer wsDialBody(HPointer captured, HPointer resume) {
    uint64_t token = 0;
    bool counted = false;
    ECO_SYSTEM_ASYNC_GUARD(FErr, resume, token, counted,
#ifdef _WIN32
        (void)captured;
        return resumeNow(resume, failFErr("ENOTSUP", kWindows));
#else
        DialArgs a;
        {
            Tuple3* p = asTuple3(captured);
            HPointer target = p->a.p;
            HPointer tls = p->b.p;
            HPointer request = p->c.p;
            Tuple3* t = asTuple3(target);
            u32 tm = t->header.unboxed;
            HPointer addrs = t->a.p;
            a.port = slotInt(t->b, tm, 1);
            a.timeoutMs = slotInt(t->c, tm, 2);
            a.addresses = ::Eco::Kernel::listToStringVector(enc(addrs));
            Tuple3* tt = asTuple3(tls);
            HPointer first = tt->a.p;
            HPointer verif = tt->b.p;
            Tuple2* ft = asTuple2(first);
            a.tls = isElmTrue(ft->a.p);
            a.serverName = toStdString(ft->b.p);
            Tuple2* vt = asTuple2(verif);
            a.verification = slotInt(vt->a, vt->header.unboxed, 0);
            a.pem = toStdString(vt->b.p);
            Tuple2* ht = asTuple2(tt->c.p);
            a.http2 = isElmTrue(ht->a.p);
            Tuple2* rt = asTuple2(request);
            HPointer path = rt->a.p;
            HPointer headers = rt->b.p;
            a.target = toStdString(path);
            HeaderList pairs = headerPairs(headers);
            a.request = serializeRequest(a.target, pairs);
            if (a.http2) h2RequestFields(pairs, a.authority, a.h2Headers);
        }
        if (a.timeoutMs < 0) a.timeoutMs = 0;
        ensureWsTables();
        if (a.addresses.empty()) return resumeNow(resume, failFErr("ENOTFOUND", "connect ENOTFOUND"));
        if (!a.tls) {
            a.http2 = false;
            return startDial(std::move(a), nullptr, nullptr, resume, token, counted);
        }
        ensureTlsInit();
        auto& s = Scheduler::instance();
        token = s.parkResume(resume, HoldKind::Task, "WebSocket.dialPrepare");
        counted = true;
        SysWorkPool::instance().submit(
            token,
            [a = std::move(a)]() mutable -> PoolResult {
                DialPrep r;
                TlsError err;
                std::vector<std::string> h1{"http/1.1"};
                r.cfg = buildTlsClientConfig(a.verification, a.pem, a.serverName,
                                             a.http2 ? std::vector<std::string>{"h2", "http/1.1"} : h1, err);
                if (r.cfg && a.http2) r.cfgH1 = buildTlsClientConfig(a.verification, a.pem, a.serverName, h1, err);
                if (!r.cfg || (a.http2 && !r.cfgH1)) {
                    r.cfg.reset();
                    r.code = err.code.empty() ? "ERR_SSL_UNKNOWN" : err.code;
                    r.message = err.message;
                }
                r.args = std::move(a);
                return PoolResult::of(std::move(r));
            },
            &dialPrepared, ErrShape::FErr);
        return makeKillHandle(token, &SysWorkPool::cancel);
#endif
    )
}

HPointer wsReadUpgradeBody(HPointer captured, HPointer resume) {
    uint64_t token = 0;
    bool counted = false;
    ECO_SYSTEM_ASYNC_GUARD(FErr, resume, token, counted,
#ifdef _WIN32
        (void)captured;
        return resumeNow(resume, failFErr("ENOTSUP", kWindows));
#else
        int64_t connId = 0, timeoutMs = 0;
        {
            Tuple2* t = asTuple2(captured);
            connId = slotInt(t->a, t->header.unboxed, 0);
            timeoutMs = slotInt(t->b, t->header.unboxed, 1);
        }
        ensureWsTables();
        ConnEntry* ce = findConn(connId);
        if (!ce || !ce->conn) return resumeNow(resume, failFErr("ECANCELED", "socket closed"));
        std::shared_ptr<Conn> c = ce->conn;
        auto& s = Scheduler::instance();
        token = s.parkResume(resume, HoldKind::Task, "WebSocket.readUpgrade");
        counted = true;
        uint64_t tok = token, gen = currentHeapGeneration();
        reactor().submit([c, tok, gen, timeoutMs] {
            auto failNow = [&](const char* code, const char* message) {
                WsEvent ev;
                ev.kind = WsEvent::Kind::UpgradeRead;
                ev.gen = gen;
                ev.token = tok;
                ev.failed = true;
                ev.code = code;
                ev.message = message;
                postWsEvent(std::move(ev));
            };
            if (c->phase() != Conn::Phase::Open || c->closing() || c->aborted() || c->writeEnded()) {
                failNow("ECANCELED", "socket closed");
                return;
            }
            FaceProtocol* f = c->face();
            if (!f) {
                failNow("EBUSY", "upgradeRequest EBUSY: the connection was taken over already");
                return;
            }
            if (!f->idle()) {
                failNow("EBUSY", "upgradeRequest EBUSY: the connection has a read, write or close in progress");
                return;
            }
            c->setFaceDetachedReason("upgraded to WebSocket");
            std::string left = f->takeBuffered();
            c->setProtocol(std::make_unique<UpgradeReadProtocol>(tok, gen, timeoutMs), std::move(left));
        });
        return alloc::unit();
#endif
    )
}

#ifndef _WIN32
void wsOpenOnConn(const std::shared_ptr<Conn>& c, const std::shared_ptr<WsCore>& core, std::string response,
                  uint64_t tok, uint64_t gen, int64_t wsId) {
    HoldProtocol* hold = c ? dynamic_cast<HoldProtocol*>(c->protocol()) : nullptr;
    Http2ClientProtocol* h2c = c && !hold ? dynamic_cast<Http2ClientProtocol*>(c->protocol()) : nullptr;
    WsEvent ev;
    ev.kind = WsEvent::Kind::Opened;
    ev.gen = gen;
    ev.token = tok;
    ev.wsId = wsId;
    if ((!hold && !h2c) || c->phase() != Conn::Phase::Open || c->closing() || c->aborted()) {
        core->portClosed();
        ev.failed = true;
        ev.code = "ECONNRESET";
        ev.message = "socket closed";
        postWsEvent(std::move(ev));
        return;
    }
    SocketEvent se;
    c->describe(se, std::string());
    ev.local = se.local;
    ev.remote = se.remote;
    if (h2c) {
        auto port = std::make_shared<H2StreamPort>(core);
        if (!h2c->bindPort(port)) {
            port->bind(nullptr, std::string());   // ends the core
            ev.failed = true;
            ev.code = "ECONNRESET";
            ev.message = "socket closed";
        }
        postWsEvent(std::move(ev));
        return;
    }
    std::string left = hold->takeLeftover();
    (void)c->setNoDelay(true);   // so that small frames, such as pongs, go out at once
    // The protocol writes the response, not this function, so that a failed write reaches the core as an error. Once
    // the core is attached it ends whenever the connection does. The open has then succeeded, even if the connection
    // ended at once, through a failed write or a Close among the leftover bytes.
    c->setProtocol(std::make_unique<WsProtocol>(core, std::move(response)), std::move(left));
    if (!core->isAttached()) {
        core->portClosed();   // posts `Closed`
        ev.failed = true;
        ev.code = "ECONNRESET";
        ev.message = "socket closed";
    }
    postWsEvent(std::move(ev));
}
#endif // !_WIN32

#if ECO_TEST_HOOKS && !defined(_WIN32)
/// Returns the close timeout, in milliseconds, that the environment variable `ECO_WS_CLOSE_TIMEOUT_MS_FOR_TEST` asks
/// for, or 0 if it is unset or not a number. The variable is read once, at the first call.
///
/// Test-only: a positive value replaces the close timeout of every WebSocket opened. The Elm module always asks for 30
/// seconds, which is long for a test to wait.
static int64_t closeTimeoutOverrideForTest() {
    static const int64_t ms = [] {
        const char* v = std::getenv("ECO_WS_CLOSE_TIMEOUT_MS_FOR_TEST");
        return v && *v ? static_cast<int64_t>(std::atoll(v)) : int64_t{0};
    }();
    return ms;
}
#endif

HPointer wsOpenBody(HPointer captured, HPointer resume) {
    uint64_t token = 0;
    bool counted = false;
    ECO_SYSTEM_ASYNC_GUARD(FErr, resume, token, counted,
#ifdef _WIN32
        (void)captured;
        return resumeNow(resume, failFErr("ENOTSUP", kWindows));
#else
        int64_t id = 0, status = 0, role = 0, mode = 0, maxMsg = 0;
        int64_t hbInterval = 0, hbTimeout = 0, closeTimeout = 0;
        int64_t threshold = -1, ourBits = 15, peerBits = 15;
        bool ourNoCtx = false, peerNoCtx = false;
        HeaderList headers;
        HPointer fromWire = alloc::listNil(), toWire = alloc::listNil();
        Elm::StackRootGuard closures(&fromWire, &toWire);
        {
            Tuple3* p = asTuple3(captured);
            HPointer first = p->a.p;
            HPointer params = p->b.p;
            HPointer fns = p->c.p;
            Tuple2* ft = asTuple2(first);
            id = slotInt(ft->a, ft->header.unboxed, 0);
            Tuple2* rt = asTuple2(ft->b.p);
            status = slotInt(rt->a, rt->header.unboxed, 0);
            headers = headerPairs(rt->b.p);
            Tuple3* pt = asTuple3(params);
            HPointer p1 = pt->a.p;
            HPointer p2 = pt->b.p;
            HPointer p3 = pt->c.p;
            Tuple3* t1 = asTuple3(p1);
            role = slotInt(t1->a, t1->header.unboxed, 0);
            mode = slotInt(t1->b, t1->header.unboxed, 1);
            maxMsg = slotInt(t1->c, t1->header.unboxed, 2);
            Tuple3* t2 = asTuple3(p2);
            hbInterval = slotInt(t2->a, t2->header.unboxed, 0);
            hbTimeout = slotInt(t2->b, t2->header.unboxed, 1);
            closeTimeout = slotInt(t2->c, t2->header.unboxed, 2);
            Tuple3* t3 = asTuple3(p3);
            threshold = slotInt(t3->a, t3->header.unboxed, 0);
            Tuple2* ours = asTuple2(t3->b.p);
            ourNoCtx = isElmTrue(ours->a.p);
            ourBits = slotInt(ours->b, ours->header.unboxed, 1);
            Tuple2* peers = asTuple2(t3->c.p);
            peerNoCtx = isElmTrue(peers->a.p);
            peerBits = slotInt(peers->b, peers->header.unboxed, 1);
            Tuple2* fw = asTuple2(fns);
            fromWire = fw->a.p;
            toWire = fw->b.p;
        }
        ensureWsTables();
        auto& t = wsTables();
        auto it = t.handshakes.find(id);
        if (it == t.handshakes.end()) {
            return resumeNow(resume, failFErr("EINVAL", "open EINVAL: the handshake was answered already"));
        }
        if (mode != 1 && mode != 2) return resumeNow(resume, failFErr("EINVAL", "open EINVAL: unknown mode"));
        if (role != (it->second.server ? 1 : 0)) {
            return resumeNow(resume, failFErr("EINVAL", "open EINVAL: the role does not match the handshake"));
        }
        std::shared_ptr<Conn> c = std::move(it->second.conn);
        std::shared_ptr<H2PendingUpgrade> h2 = std::move(it->second.h2);
        // Released at the end of the scope, after the parkResume below, so that the program is not left without a hold
        // in between.
        HoldRelease peerHold(it->second.peerHold);
        t.handshakes.erase(it);
        std::string response = role == 1 && !h2 ? serializeResponse(static_cast<int>(status), headers, false,
                                                                    std::string())
                                                : std::string();
        WsConfig cfg;
        cfg.server = role == 1;
        cfg.maxMessage = maxMsg > 0 ? static_cast<uint64_t>(maxMsg) : 0;
        cfg.heartbeatInterval = hbInterval > 0 ? hbInterval : 0;
        cfg.heartbeatTimeout = hbTimeout > 0 ? hbTimeout : 0;
        cfg.closeTimeout = closeTimeout > 0 ? closeTimeout : 30000;
#if ECO_TEST_HOOKS
        if (closeTimeoutOverrideForTest() > 0) cfg.closeTimeout = closeTimeoutOverrideForTest();
#endif
        cfg.streamed = mode == 2;
        cfg.deflate = threshold >= 0;
        cfg.threshold = threshold >= 0 ? threshold : 0;
        cfg.ourNoContext = ourNoCtx;
        cfg.ourBits = static_cast<int>(ourBits >= 8 && ourBits <= 15 ? ourBits : 15);
        cfg.peerNoContext = peerNoCtx;
        cfg.peerBits = static_cast<int>(peerBits >= 8 && peerBits <= 15 ? peerBits : 15);
        cfg.wsId = t.nextWsId++;
        cfg.gen = currentHeapGeneration();
        int64_t wsId = cfg.wsId;
        auto core = std::make_shared<WsCore>(cfg);
        auto& s = Scheduler::instance();
        token = s.parkResume(resume, HoldKind::Task, "WebSocket.open");
        counted = true;
        WsEntry entry;
        entry.core = core;
        t.sockets.emplace(wsId, std::move(entry));
        uint64_t tok = token, gen = cfg.gen;
        if (h2) {
            int st = static_cast<int>(status);
            reactor().submit([h2, core, st, headers = std::move(headers), tok, gen, wsId] {
                WsEvent ev;
                ev.kind = WsEvent::Kind::Opened;
                ev.gen = gen;
                ev.token = tok;
                ev.wsId = wsId;
                bool ok = h2->describe(ev.local, ev.remote);
                if (ok) {
                    auto port = std::make_shared<H2StreamPort>(core);
                    ok = h2->accept(st, headers, port);
                    if (!ok) port->bind(nullptr, std::string());   // ends the core
                } else {
                    core->portClosed();
                }
                if (!ok) {
                    ev.failed = true;
                    ev.code = "ECONNRESET";
                    ev.message = "socket closed";
                }
                // Posted last, so that the core has been bound or has ended, as in `wsOpenOnConn`.
                postWsEvent(std::move(ev));
            });
        }
        // Either command is submitted before the stream pairs are created below, whose first requests then find the
        // core attached or ended.
        if (!h2) reactor().submit([c, core, response = std::move(response), tok, gen, wsId]() mutable {
            wsOpenOnConn(c, core, std::move(response), tok, gen, wsId);
        });
        // Rooted since they were read, both words are current here; the pairs keep them where the collector updates
        // them.
        int64_t rid = createMappedSource(new WsReadChannel(core, wsId), enc(fromWire));
        int64_t wid = createMappedSink(new WsWriteChannel(core, wsId), enc(toWire));
        if (WsEntry* e = findWs(wsId)) {
            e->readableId = rid;
            e->writableId = wid;
        }
        return alloc::unit();
#endif
    )
}

HPointer wsRejectBody(HPointer captured, HPointer resume) {
    uint64_t token = 0;
    bool counted = false;
    ECO_SYSTEM_ASYNC_GUARD(Never, resume, token, counted,
#ifdef _WIN32
        (void)captured;
        return resumeNow(resume, succeedUnit());
#else
        int64_t id = 0, status = 0;
        HeaderList headers;
        std::string body;
        {
            Tuple2* p = asTuple2(captured);
            id = slotInt(p->a, p->header.unboxed, 0);
            Tuple3* r = asTuple3(p->b.p);
            status = slotInt(r->a, r->header.unboxed, 0);
            headers = headerPairs(r->b.p);
            body = toStdString(r->c.p);
        }
        ensureWsTables();
        auto& t = wsTables();
        auto it = t.handshakes.find(id);
        if (it == t.handshakes.end()) return resumeNow(resume, succeedUnit());
        if (!it->second.server) return resumeNow(resume, succeedUnit());
        std::shared_ptr<Conn> c = std::move(it->second.conn);
        std::shared_ptr<H2PendingUpgrade> h2 = std::move(it->second.h2);
        // Released at the end of the scope, after the parkResume below, as in `wsOpenBody`.
        HoldRelease peerHold(it->second.peerHold);
        t.handshakes.erase(it);
        if (status < 100 || status > 999) status = 400;
        auto& s = Scheduler::instance();
        token = s.parkResume(resume, HoldKind::Task, "WebSocket.reject");
        counted = true;
        uint64_t tok = token, gen = currentHeapGeneration();
        if (h2) {
            int st = static_cast<int>(status);
            reactor().submit([h2, st, headers = std::move(headers), body = std::move(body), tok, gen]() mutable {
                h2->reject(st, headers, std::move(body), [tok, gen](int) {
                    WsEvent ev;
                    ev.kind = WsEvent::Kind::OpDone;
                    ev.gen = gen;
                    ev.token = tok;
                    postWsEvent(std::move(ev));
                });
            });
            return alloc::unit();
        }
        std::string bytes = serializeResponse(static_cast<int>(status), headers, true, body);
        reactor().submit([c, bytes = std::move(bytes), tok, gen]() mutable {
            auto done = [tok, gen](int) {
                WsEvent ev;
                ev.kind = WsEvent::Kind::OpDone;
                ev.gen = gen;
                ev.token = tok;
                postWsEvent(std::move(ev));
            };
            if (!c || c->phase() != Conn::Phase::Open || c->closing() || c->aborted()) {
                done(0);
                return;
            }
            c->write(std::move(bytes), done);
            c->closeGraceful(Conn::kFaceDrainMs);
        });
        return alloc::unit();
#endif
    )
}

HPointer wsAbandonBody(uint64_t captured) {
    ECO_SYSTEM_BODY_GUARD(Never,
        int64_t id = static_cast<int64_t>(captured);
        ensureWsTables();
        auto& t = wsTables();
        auto it = t.handshakes.find(id);
        if (it != t.handshakes.end()) {
            std::shared_ptr<Conn> c = std::move(it->second.conn);
            std::shared_ptr<H2PendingUpgrade> h2 = std::move(it->second.h2);
            HoldRelease peerHold(it->second.peerHold);
            t.handshakes.erase(it);
            if (c) reactor().submit([c] { c->abort(false); });
            if (h2) reactor().submit([h2] { h2->abandon(); });
        }
        return succeedUnit();
    )
}

HPointer wsCloseBody(HPointer captured, HPointer resume) {
    uint64_t token = 0;
    bool counted = false;
    ECO_SYSTEM_ASYNC_GUARD(Never, resume, token, counted,
        int64_t wsId = 0, code = 0;
        std::string reason;
        {
            Tuple3* p = asTuple3(captured);
            wsId = slotInt(p->a, p->header.unboxed, 0);
            code = slotInt(p->b, p->header.unboxed, 1);
            reason = toStdString(p->c.p);
        }
        ensureWsTables();
        WsEntry* e = findWs(wsId);
        if (!e || e->closed || !e->core) return resumeNow(resume, succeedUnit());
        std::shared_ptr<WsCore> core = e->core;
        wsTablesCloseStarted(wsId);
        auto& s = Scheduler::instance();
        token = s.parkResume(resume, HoldKind::Task, "WebSocket.close");
        counted = true;
        uint64_t tok = token;
        int c = static_cast<int>(code);
        reactor().submit([core, c, reason = std::move(reason), tok] { core->startClose(c, reason, tok); });
        return alloc::unit();
    )
}

HPointer wsClosedBody(uint64_t captured, HPointer resume) {
    uint64_t token = 0;
    bool counted = false;
    ECO_SYSTEM_ASYNC_GUARD(Never, resume, token, counted,
        int64_t wsId = static_cast<int64_t>(captured);
        ensureWsTables();
        WsEntry* e = findWs(wsId);
        if (!e || e->closed) {
            WsCloseInfo info = e ? e->info : wsRecentCloseInfo(wsId);
            HPointer task = alloc::listNil();
            Elm::StackRootGuard g(&task);
            task = closeInfoTuple(info);
            task = succeed(task);
            return resumeNow(resume, task);
        }
        auto& s = Scheduler::instance();
        token = s.parkResume(resume, HoldKind::Task, "WebSocket.closed");
        counted = true;
        e->closedWaiters.push_back(token);
        return makeKillHandle(token, &cancelClosedWaiter);
    )
}

HPointer wsOpenOutgoingBody(HPointer captured) {
    ECO_SYSTEM_BODY_GUARD(FErr,
        int64_t wsId = 0, kind = 0;
        {
            Tuple2* t = asTuple2(captured);
            wsId = slotInt(t->a, t->header.unboxed, 0);
            kind = slotInt(t->b, t->header.unboxed, 1);
        }
        ensureWsTables();
        WsEntry* e = findWs(wsId);
        if (!e || e->closed || !e->core) return failFErr("ECANCELED", "socket closed");
        std::shared_ptr<WsCore> core = e->core;
        uint64_t seq = ++e->outSeq;
        uint8_t opcode = kind == 1 ? ws::kOpText : ws::kOpBinary;
        // Submitted before the pair is created below, so that its writes find the message open.
        reactor().submit([core, seq, opcode] { core->openOutgoing(seq, opcode); });
        auto* ch = new WsOutChannel(core, seq);
        int64_t pid = kind == 1 ? createTextChannelSink(ch) : createChannelSink(ch);
        return succeedInt(pid);
    )
}

HPointer wsPingBody(uint64_t captured, HPointer resume) {
    uint64_t token = 0;
    bool counted = false;
    ECO_SYSTEM_ASYNC_GUARD(FErr, resume, token, counted,
        int64_t wsId = static_cast<int64_t>(captured);
        ensureWsTables();
        WsEntry* e = findWs(wsId);
        if (!e || e->closed || !e->core) {
            return resumeNow(resume, failFErr("ECANCELED", "ping ECANCELED: the WebSocket is closed"));
        }
        std::shared_ptr<WsCore> core = e->core;
        auto& s = Scheduler::instance();
        token = s.parkResume(resume, HoldKind::Task, "WebSocket.ping");
        counted = true;
        uint64_t tok = token;
        reactor().submit([core, tok] { core->startPing(tok); });
        return alloc::unit();
    )
}

} // namespace Eco::System
