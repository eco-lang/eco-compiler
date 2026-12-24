//===- Tls.cpp - eco/system kernel module Tls: binding bodies -------------===//
//
// A kill handle knows only the token of its connect, and must find out which step the connect is in. The table of
// in-flight jobs answers that: a token is in it from just before its configuration job is submitted until the hand-off
// runs, the job is cancelled or submitting it fails. The entry also tells the hand-off whether the Task was killed.
//
// The table holds no `HPointer`, so it needs no rooting. It belongs to one heap generation, and is emptied at its first
// use after the generation has changed.
//
//===----------------------------------------------------------------------===//

#include "eco-system/Tls/Tls.hpp"

#include "eco-system/Core/SysWorkPool.hpp"
#include "eco-system/Socket/Socket.hpp"
#include "eco-system/Socket/SocketTables.hpp"
#include "eco-system/Tls/TlsContext.hpp"
#include "eco-system/Tls/TlsTransport.hpp"

#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace Eco::System {

namespace {

#ifdef _WIN32
// The message of the ENOTSUP failure of every function here on Windows.
constexpr const char* kWindows = "eco/system: TLS is not supported on Windows yet";
#endif

// --- Payload decoding (none of these is a GC point) --------------------------------

// Returns whether `b` is the Elm `True` constant.
bool isElmTrue(HPointer b) { return ::Elm::hpBits(b) == ::Elm::hpBits(alloc::elmTrue()); }

// Returns the Int in `u`, which must be slot `slot` of a tuple whose `header.unboxed` is `mask`. The slot may hold the
// Int itself or a heap word for a boxed Int.
int64_t slotInt(const Unboxable& u, u32 mask, int slot) {
    if (Elm::tupleFieldKind(mask, slot) == 1) return u.i;
    return static_cast<ElmInt*>(Allocator::resolveFast(u.p))->value;
}

// Returns the value of `captured`, which must be a boxed Elm Int.
int64_t payloadInt(HPointer captured) {
    return static_cast<ElmInt*>(Allocator::resolveFast(captured))->value;
}

// --- Resuming at once -------------------------------------------------------------

// Completes an async body's Task at once by calling `resume` with `task`, and returns `()` for the body to return as
// its kill handle. The caller must have rooted `resume`.
HPointer resumeNow(HPointer& resume, HPointer task) {
    Elm::StackRootGuard g(&task);
    Scheduler::callClosure1(resume, task);
    return alloc::unit();
}

#ifndef _WIN32

// --- connect (pool, then the socket connect) ----------------------------------------

// The result of a connect's configuration job: what to connect to and the configuration to use, or a failure.
struct ConnectPrep {
    ConnectSpec spec;
    std::shared_ptr<TlsClientConfig> cfg;
    std::string code, message;   // The FErr of a failed build; `code` is empty if it succeeded.
};

// The connects whose configuration job is in flight. `killed` maps the token of each to whether its Task has been
// killed since a worker started the job. The entries belong to heap generation `gen`, which means nothing until `init`
// is set.
struct InflightTable {
    std::unordered_map<uint64_t, bool> killed;
    uint64_t gen = 0;
    bool init = false;
};

// Returns the table of in-flight configuration jobs, first emptying it if the heap generation has changed since the
// last call. The table is never destroyed, but its entries last only until such a change. Eco thread only.
InflightTable& inflightConnects() {
    static auto* t = new InflightTable();
    uint64_t g = currentHeapGeneration();
    if (!t->init || t->gen != g) {   // the tokens of a dead heap name no Task
        t->init = true;
        t->gen = g;
        t->killed.clear();
    }
    return *t;
}

// Cancels the TLS connect under `token`, whichever step it is in. It is the `CancelFn` of the connect's kill handle,
// and its result says whether that must release the hold.
//
// If no worker has started the configuration job, removes the job and returns true. If the job is running or its result
// waits for the hand-off, records the kill and returns false, because `poolDrain` releases the hold. Otherwise returns
// what `cancelPendingConnect` does.
bool cancelTlsConnect(uint64_t token) {
    auto& t = inflightConnects();
    auto it = t.killed.find(token);
    if (it != t.killed.end()) {
        if (SysWorkPool::cancel(token)) {
            t.killed.erase(it);
            return true;
        }
        it->second = true;
        return false;
    }
    return cancelPendingConnect(token);
}

// Starts the socket connect under `token` with the configuration in `pr`, and returns true. It is the `HandoffFn` of
// the configuration job.
//
// If the Task was killed or the job failed, starts nothing and returns false, so that `poolDrain` finishes the job: it
// only releases the hold of a killed Task, and fails any other. Throws what `socketContinueConnect` throws, and the
// drain then fails the Task. The table entry is erased in every case.
bool connectHandoff(uint64_t token, PoolResult& pr) {
    auto& t = inflightConnects();
    auto it = t.killed.find(token);
    bool killed = it == t.killed.end() || it->second;   // absent: the job is from a dead heap
    if (it != t.killed.end()) t.killed.erase(it);
    if (killed || !pr.holds<ConnectPrep>()) return false;
    auto& r = pr.as<ConnectPrep>();
    if (!r.code.empty()) return false;
    socketContinueConnect(std::move(r.spec), makeTlsClientFactory(std::move(r.cfg)), token);
    return true;
}

// Returns the Task that fails with the FErr of the failed build in `pr`. It is the `CompleteFn` of the configuration
// job, called only when the hand-off returned false.
HPointer connectPrepared(PoolResult& pr) {
    auto& r = pr.as<ConnectPrep>();
    if (!r.code.empty()) return failFErr(r.code, r.message);
    // Not reached: the hand-off refuses a successful build only if the Task was killed, and a killed Task's job is not
    // completed.
    return failFErr("ECANCELED", "connect ECANCELED");
}

// --- listen (pool) -------------------------------------------------------------------

// The result of a listen's job: the configuration and the outcome of `tcpListenOn`, or the failure to build the
// configuration, in which case `cfg` is null and `listen` holds nothing. Destroying it closes a socket that was not
// taken.
struct ListenPrep {
    std::shared_ptr<TlsServerConfig> cfg;
    ListenResult listen;           // Owns the socket until `completeListen` takes it.
    std::string code, message;     // The FErr of a failed build; `code` is empty if it succeeded.
};

// Returns the Task that finishes the listen whose result is `pr`: a failure with the FErr of a failed build, or else
// what `completeListen` returns, given a factory for the TLS server transport if a socket was opened. It is the
// `CompleteFn` of the listen's job.
HPointer listenPrepared(PoolResult& pr) {
    auto& r = pr.as<ListenPrep>();
    if (!r.code.empty()) return failFErr(r.code, r.message);
    TransportFactory factory = r.listen.code.empty() ? makeTlsServerFactory(r.cfg) : nullptr;
    return completeListen(r.listen, std::move(factory));
}

#endif // !_WIN32

} // namespace

// ---------------------------------------------------------------------------
// Kernel bodies
// ---------------------------------------------------------------------------

#if ECO_TEST_HOOKS && !defined(_WIN32)
namespace TlsTesting {

size_t inflightConnectCount() { return inflightConnects().killed.size(); }

} // namespace TlsTesting
#endif

HPointer tlsConnectBody(HPointer captured, HPointer resume) {
    uint64_t token = 0;
    bool counted = false;
    ECO_SYSTEM_ASYNC_GUARD(FErr, resume, token, counted,
#ifdef _WIN32
        (void)captured;
        return resumeNow(resume, failFErr("ENOTSUP", kWindows));
#else
        ConnectSpec spec;
        std::string serverName, pem;
        int64_t mode = 0;
        std::vector<std::string> alpn;
        {   // no GC point in this scope, so the raw pointers stay valid
            Tuple3* p = asTuple3(captured);
            HPointer target = p->a.p;
            HPointer settings = p->b.p;
            HPointer tls = p->c.p;
            Tuple3* t = asTuple3(target);
            u32 tm = t->header.unboxed;
            HPointer addr = t->a.p;
            spec.port = slotInt(t->b, tm, 1);
            spec.timeoutMs = slotInt(t->c, tm, 2);
            spec.address = toStdString(addr);
            Tuple2* st = asTuple2(settings);
            spec.noDelay = isElmTrue(st->a.p);
            spec.keepAliveSec = slotInt(st->b, st->header.unboxed, 1);
            Tuple3* tt = asTuple3(tls);
            HPointer name = tt->a.p;
            HPointer verification = tt->b.p;
            HPointer alpnList = tt->c.p;
            serverName = toStdString(name);
            Tuple2* vt = asTuple2(verification);
            mode = slotInt(vt->a, vt->header.unboxed, 0);
            pem = toStdString(vt->b.p);
            alpn = ::Eco::Kernel::listToStringVector(enc(alpnList));
        }
        if (spec.timeoutMs < 0) spec.timeoutMs = 0;
        spec.isUnix = false;
        ensureSocketTables();
        if (!socketIoAvailable()) return resumeNow(resume, socketIoUnavailable("connect"));
        ensureTlsInit();
        auto& s = Scheduler::instance();
        token = s.parkResume(resume, HoldKind::Task, "Tls.connect");
        counted = true;
        // The kill handle first: making it may throw, and that must leave neither a queued job nor a table entry.
        HPointer kill = makeKillHandle(token, &cancelTlsConnect);
        Elm::StackRootGuard g(&kill);
        auto& inflight = inflightConnects().killed;
        inflight.emplace(token, false);
        try {
            SysWorkPool::instance().submit(
                token,
                [spec = std::move(spec), mode, pem = std::move(pem), serverName = std::move(serverName),
                 alpn = std::move(alpn)]() -> PoolResult {
                    ConnectPrep r;
                    TlsError err;
                    r.cfg = buildTlsClientConfig(mode, pem, serverName, alpn, err);
                    if (!r.cfg) {
                        r.code = err.code.empty() ? "ERR_SSL_UNKNOWN" : err.code;
                        r.message = err.message;
                    }
                    r.spec = spec;
                    return PoolResult::of(std::move(r));
                },
                &connectPrepared, ErrShape::FErr, &connectHandoff);
        } catch (...) {
            inflight.erase(token);
            throw;
        }
        return kill;
#endif
    )
}

HPointer tlsListenBody(HPointer captured, HPointer resume) {
    uint64_t token = 0;
    bool counted = false;
    ECO_SYSTEM_ASYNC_GUARD(FErr, resume, token, counted,
#ifdef _WIN32
        (void)captured;
        return resumeNow(resume, failFErr("ENOTSUP", kWindows));
#else
        std::string address, chain, key;
        int64_t port = 0, backlog = 511;
        bool ipv6Only = false;
        std::vector<std::string> alpn;
        {   // no GC point in this scope, so the raw pointers stay valid
            Tuple3* p = asTuple3(captured);
            HPointer target = p->a.p;
            HPointer settings = p->b.p;
            HPointer tls = p->c.p;
            Tuple2* t = asTuple2(target);
            HPointer addr = t->a.p;
            port = slotInt(t->b, t->header.unboxed, 1);
            address = toStdString(addr);
            Tuple2* st = asTuple2(settings);
            backlog = slotInt(st->a, st->header.unboxed, 0);
            ipv6Only = isElmTrue(st->b.p);
            Tuple3* tt = asTuple3(tls);
            HPointer chainHP = tt->a.p;
            HPointer keyHP = tt->b.p;
            HPointer alpnList = tt->c.p;
            chain = toStdString(chainHP);
            key = toStdString(keyHP);
            alpn = ::Eco::Kernel::listToStringVector(enc(alpnList));
        }
        ensureTlsInit();
        ensureSocketTables();
        auto& s = Scheduler::instance();
        token = s.parkResume(resume, HoldKind::Task, "Tls.listen");
        counted = true;
        SysWorkPool::instance().submit(
            token,
            [address = std::move(address), port, backlog, ipv6Only, chain = std::move(chain),
             key = std::move(key), alpn = std::move(alpn)]() -> PoolResult {
                ListenPrep r;
                TlsError err;
                r.cfg = buildTlsServerConfig(chain, key, alpn, err);
                if (!r.cfg) {
                    r.code = err.code.empty() ? "ERR_SSL_UNKNOWN" : err.code;
                    r.message = err.message;
                    return PoolResult::of(std::move(r));
                }
                r.listen = tcpListenOn(address, port, backlog, ipv6Only);
                return PoolResult::of(std::move(r));
            },
            &listenPrepared, ErrShape::FErr);
        return alloc::unit();
#endif
    )
}

HPointer tlsInfoBody(uint64_t captured) {
    ECO_SYSTEM_BODY_GUARD(FErr,
#ifdef _WIN32
        (void)captured;
        return failFErr("ENOTSUP", kWindows);
#else
        int64_t id = static_cast<int64_t>(captured);
        ensureSocketTables();
        ConnEntry* e = findConn(id);
        if (!e || !e->isTls) return failFErr("EINVAL", "info EINVAL: not a TLS connection");
        TlsInfo info = e->tls;   // copied, so `e` need not stay valid
        HPointer protocol = alloc::listNil();
        HPointer alpn = alloc::listNil();
        HPointer cipher = alloc::listNil();
        Elm::StackRootGuard g({&protocol, &alpn, &cipher});
        protocol = alloc::allocStringFromUTF8(info.protocol);
        if (info.alpn.empty()) {
            alpn = alloc::nothing();
        } else {
            HPointer s = alloc::allocStringFromUTF8(info.alpn);
            alpn = alloc::just(alloc::boxed(s), true);
        }
        cipher = alloc::allocStringFromUTF8(info.cipher);
        return succeed(alloc::tuple3(alloc::boxed(protocol), alloc::boxed(alpn), alloc::boxed(cipher), 0));
#endif
    )
}

} // namespace Eco::System
