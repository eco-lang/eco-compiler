//===- HttpServer.cpp - eco/system kernel module HttpServer ---------------===//
//
// A body reads its payload in a block of its own, through raw pointers into the Elm heap. Nothing in that block may
// allocate on the heap, since an allocation can move the payload. The body allocates on the heap and parks its closure
// only after the block. A function called inside it, such as `writeHtml`, must be one that does not allocate there.
//
// Unless it refuses its options at once, an asynchronous body parks `resume` with `Scheduler::parkResume`, which also
// takes the hold that keeps the program running until the Task completes. It records both in `token` and `counted`,
// from which `ECO_SYSTEM_ASYNC_GUARD` knows what to undo if an exception follows. From then on the token stands for the
// Task: whoever is given it, a pool job or the HTTP tables, resumes the Task and releases the hold. If the tables do
// not take it, because there is nothing to wait for, `completeNow` does both. A refusal calls `resume` directly, with
// neither a parked closure nor a hold.
//
// A kill handle of `()` takes no parked closure away, so the completion of a pool job runs even when its Task was
// killed.
//
// Two types named `ListenResult` are used. `HttpSrv::ListenResult`, which `createServer` gets from `listenOn`, does not
// own its socket, so `CreateRes` does. The one of `Socket.hpp`, which `createServerWith` gets from `tcpListenOn`, does.
//
//===----------------------------------------------------------------------===//

#include "eco-system/HttpServer/HttpServer.hpp"

#include "eco-system/Core/SysWorkPool.hpp"
#include "eco-system/HttpServer/Http1.hpp"
#include "eco-system/HttpServer/HttpServerService.hpp"
#include "eco-system/HttpServer/HttpTables.hpp"
#include "eco-system/Socket/Socket.hpp"
#include "eco-system/Tls/TlsContext.hpp"
#include "eco-system/Tls/TlsTransport.hpp"
#include "virtual-dom/HtmlWriter.hpp"

#include <cstring>
#include <string>
#include <utility>
#include <vector>

#ifndef _WIN32
#include <unistd.h>
#endif

namespace Eco::System {

namespace {

using HttpSrv::ResponseData;
using HttpSrv::ServerConfig;

/// The result of the pool job of `httpServerCreateServerBody`: the listening socket or the reason there is none, and
/// the host name asked for.
///
/// It owns the socket in `listen.fd`. Moving hands the socket over and leaves the moved-from object owning none.
/// Destroying a result that still owns a socket closes it, except on Windows, where no socket is opened. To keep the
/// socket, set `listen.fd` to -1.
struct CreateRes {
    HttpSrv::ListenResult listen;
    std::string host;

    CreateRes() = default;
    /// Takes over the socket and the texts of `o`.
    CreateRes(CreateRes&& o) noexcept : listen(std::move(o.listen)), host(std::move(o.host)) {
        o.listen.fd = -1;
    }
    CreateRes& operator=(CreateRes&&) = delete;
    CreateRes(const CreateRes&) = delete;
    ~CreateRes() {
#ifndef _WIN32
        if (listen.fd >= 0) (void)::close(listen.fd);
#endif
    }
};

/// Returns `host:port`, used in the URL of a request that names no host. A `host` that contains a ':' is put in
/// brackets, as an IPv6 address, unless it already starts with one. An empty `host` becomes "localhost".
std::string authorityOf(const std::string& host, int64_t port) {
    std::string h = host.empty() ? std::string("localhost") : host;
    if (h.find(':') != std::string::npos && h.front() != '[') h = "[" + h + "]";
    return h + ":" + std::to_string(port);
}

/// Returns a Task that succeeds with `( id, address, port )`, the result of both ways to start a server.
HPointer serverResult(int64_t id, const std::string& address, int64_t port) {
    HPointer text = alloc::allocStringFromUTF8(address);
    // `text` needs no root: `tuple3` roots it. The mask 0x11 marks the first and third slots as raw Ints.
    return succeed(alloc::tuple3(alloc::unboxedInt(id), alloc::boxed(text), alloc::unboxedInt(port), 0x11));
}

/// Returns the message of the failed listen `r`: its own `message` or, for a system error,
/// "syscall CODE: text where", with the C library's text for the errno. Must be called on the eco thread, since
/// `strerror` is not safe to call on a worker.
std::string listenFailureMessage(const HttpSrv::ListenResult& r) {
    if (r.sysErr == 0) return r.message;
    const char* m = std::strerror(r.sysErr);
    return r.syscall + " " + r.code + ": " + (m ? m : "") + " " + r.where;
}

/// Completes `httpServerCreateServerBody` on the eco thread from its job's `CreateRes`: starts the server on the
/// socket, taking it out of the result, and returns the Task with the server's id and address. If the listen failed, it
/// returns a failed Task instead.
HPointer createComplete(PoolResult& pr) {
    auto& r = pr.as<CreateRes>();
    if (r.listen.fd < 0) return failFErr(r.listen.code, listenFailureMessage(r.listen));
    auto cfg = std::make_shared<ServerConfig>();
    cfg->fallbackAuthority = authorityOf(r.host, r.listen.boundPort);
    int fd = r.listen.fd;
    r.listen.fd = -1;   // owned by the listener from here on
    int64_t id = HttpSrv::httpTablesStartServer(fd, cfg, -1);
    std::string address = r.listen.boundAddress;
    return serverResult(id, address, r.listen.boundPort);
}

/// Returns the ALPN names of the protocols a TLS server serves, the preferred one first. Not used on Windows, where no
/// TLS server is made.
[[maybe_unused]] std::vector<std::string> httpServerAlpn(bool http1, bool http2) {
    std::vector<std::string> alpn;
    if (http2) alpn.push_back("h2");
    if (http1) alpn.push_back("http/1.1");
    return alpn;
}

/// The options of `httpServerCreateServerWithBody`, copied out of the heap.
struct WithSpec {
    std::string address;
    int64_t port = 0;
    int64_t maxConnections = -1;                ///< Negative means no limit.
    std::string certificateChain, privateKey;   ///< PEM text, used only when `cfg.tls` is set.
    ServerConfig cfg;
};

/// The result of the pool job of `httpServerCreateServerWithBody`: a listening socket and what the server needs, or the
/// reason there is none.
///
/// `listen` owns the socket and closes it when destroyed, unless `listen.owned.fd` has been set to -1. If the TLS
/// settings could not be built, `code` is not empty, and `listen` and `spec` keep their defaults.
struct WithRes {
    ListenResult listen;
    WithSpec spec;                          ///< The options, without the certificate chain and private key.
    std::shared_ptr<TlsServerConfig> tls;   ///< Null without TLS, or when the settings could not be built.
    std::string code, message;              ///< The failure to build the TLS settings; a failed listen is in `listen`.
};

/// Completes `httpServerCreateServerWithBody` on the eco thread from its job's `WithRes`: starts the server on the
/// socket, taking it out of the result, and returns the Task with the server's id and address. If the TLS settings or
/// the listen failed, it returns a failed Task instead.
HPointer createWithComplete(PoolResult& pr) {
    auto& r = pr.as<WithRes>();
    if (!r.code.empty()) return failFErr(r.code, r.message);
    if (!r.listen.code.empty()) return failFErr(r.listen.code, r.listen.message);
    auto cfg = std::make_shared<ServerConfig>(r.spec.cfg);
    cfg->fallbackAuthority = authorityOf(r.listen.bound.text, r.listen.bound.port);
    TransportFactory transport = r.tls ? makeTlsServerFactory(r.tls) : nullptr;
    int fd = r.listen.owned.fd;
    r.listen.owned.fd = -1;   // owned by the listener from here on
    int64_t id = HttpSrv::httpTablesStartServer(fd, cfg, r.spec.maxConnections, std::move(transport));
    std::string address = r.listen.bound.text;
    return serverResult(id, address, r.listen.bound.port);
}

/// Completes with `()` the Task whose closure `resume` is parked under `token`, releases its hold, and clears `token`
/// and `counted`. No exception may follow in the caller, since its guard would take the cleared `token` to mean that
/// `resume` has not been called.
///
/// `resume` must be rooted by the caller. The hold is released only after the resume has queued the process, so at no
/// moment is there neither a hold nor a queued process to keep the program running.
void completeNow(HPointer& resume, uint64_t& token, bool& counted) {
    auto& s = Scheduler::instance();
    (void)s.takePendingResume(token);
    HPointer task = succeedUnit();
    Elm::StackRootGuard g(&task);
    Scheduler::callClosure1(resume, task);
    s.releaseHold(token);
    token = 0;
    counted = false;
}

/// Appends to `data.headers` one line for each value of each `( name, values )` pair in the Elm list `headers`, in
/// order. Does not allocate on the Elm heap, so the caller's raw heap pointers stay good.
void copyHeaders(HPointer headers, ResponseData& data) {
    for (alloc::ListCursor c(headers); !c.done(); c.next()) {
        Tuple2* h = asTuple2(c.current().p);
        std::string name = toStdString(h->a.p);
        for (alloc::ListCursor v(h->b.p); !v.done(); v.next())
            data.headers.emplace_back(name, toStdString(v.current().p));
    }
}

/// Answers request `key` with `data`, and completes the Task of `resume` once the transport has taken the response or
/// it can no longer be sent, or at once when no request is waiting under `key`. Returns `()`, the kill handle.
///
/// `resume` is parked here, and `token` and `counted`, the caller's guard variables, are set to match. This function's
/// own copy of `resume` is not rooted.
HPointer submitResponse(int64_t key, ResponseData data, HPointer resume, uint64_t& token,
                        bool& counted);

} // namespace

HPointer httpServerCreateServerBody(HPointer captured, HPointer resume) {
    uint64_t token = 0;
    bool counted = false;
    ECO_SYSTEM_ASYNC_GUARD(FErr, resume, token, counted,
        std::string host;
        int64_t port = 0;
        {   // no heap allocation in this scope
            Tuple2* t = asTuple2(captured);
            host = toStdString(t->a.p);
            port = t->b.i;
        }
        HttpSrv::ensureHttpTables();
        auto& s = Scheduler::instance();
        token = s.parkResume(resume, HoldKind::Task, "Http.Server.createServer");
        counted = true;
        SysWorkPool::instance().submit(
            token,
            [host = std::move(host), port]() -> PoolResult {   // runs on a worker: no heap access
                CreateRes r;
                r.listen = HttpSrv::listenOn(host, port);
                r.host = host;
                return PoolResult::of(std::move(r));
            },
            &createComplete, ErrShape::FErr);
        return alloc::unit();
    )
}

HPointer httpServerCreateServerWithBody(HPointer captured, HPointer resume) {
    uint64_t token = 0;
    bool counted = false;
    ECO_SYSTEM_ASYNC_GUARD(FErr, resume, token, counted,
        WithSpec spec;
        int64_t protocols = 0;
        bool hasTls = false;
        {   // no heap allocation in this scope
            Tuple3* t = asTuple3(captured);
            HPointer targetHP = t->a.p;
            HPointer tlsHP = t->b.p;
            HPointer limitsHP = t->c.p;
            Tuple2* target = asTuple2(targetHP);
            Tuple2* ap = asTuple2(target->a.p);
            Tuple2* hm = asTuple2(target->b.p);
            spec.address = toStdString(ap->a.p);
            spec.port = ap->b.i;
            protocols = hm->a.i;
            spec.maxConnections = hm->b.i;
            hasTls = !alloc::isConstant(tlsHP);   // Nothing is an embedded constant
            if (hasTls) {
                // Just, whose one value is the pair.
                auto* just = static_cast<Custom*>(Allocator::resolveFast(tlsHP));
                Tuple2* pair = asTuple2(just->values[0].p);
                spec.certificateChain = toStdString(pair->a.p);
                spec.privateKey = toStdString(pair->b.p);
            }
            Tuple2* limits = asTuple2(limitsHP);
            Tuple3* times = asTuple3(limits->a.p);
            Tuple3* sizes = asTuple3(limits->b.p);
            spec.cfg.keepAliveMs = times->a.i;
            spec.cfg.headersMs = times->b.i;
            spec.cfg.requestMs = times->c.i;
            spec.cfg.maxBodySize = sizes->a.i;
            spec.cfg.maxHeaderSize = sizes->b.i;
            spec.cfg.maxConcurrentStreams = sizes->c.i;
        }
        spec.cfg.tls = hasTls;
        spec.cfg.http1 = (protocols & 1) != 0;
        spec.cfg.http2 = (protocols & 2) != 0;
        HttpSrv::ensureHttpTables();
#ifdef _WIN32
        if (hasTls) {   // no OpenSSL on Windows
            HPointer task = failFErr("ENOTSUP", "createServerWith: tls is not supported on Windows yet");
            Elm::StackRootGuard g(&task);
            Scheduler::callClosure1(resume, task);
            return alloc::unit();
        }
#endif
        if (!spec.cfg.http1 && !spec.cfg.http2) {
            HPointer task = failFErr("EINVAL", "listen: no protocols");
            Elm::StackRootGuard g(&task);
            Scheduler::callClosure1(resume, task);
            return alloc::unit();
        }
        if (spec.cfg.http2 && !hasTls) {
            HPointer task = failFErr("EINVAL", "listen: http2 requires tls");
            Elm::StackRootGuard g(&task);
            Scheduler::callClosure1(resume, task);
            return alloc::unit();
        }
        if (hasTls) ensureTlsInit();   // on the eco thread, before the worker uses OpenSSL
        auto& s = Scheduler::instance();
        token = s.parkResume(resume, HoldKind::Task, "Http.Server.createServerWith");
        counted = true;
        SysWorkPool::instance().submit(
            token,
            [spec = std::move(spec)]() -> PoolResult {   // runs on a worker: no heap access
                WithRes r;
#ifndef _WIN32
                if (spec.cfg.tls) {   // before the listen, so that a bad certificate opens no socket
                    TlsError err;
                    TlsServerMode mode;
                    mode.alpnNoAck = spec.cfg.http1;  // a client that offers neither protocol gets HTTP/1.x
                    mode.h2Ciphers = spec.cfg.http2;  // HTTP/2 forbids many TLS 1.2 ciphers
                    r.tls = buildTlsServerConfig(spec.certificateChain, spec.privateKey,
                                                 httpServerAlpn(spec.cfg.http1, spec.cfg.http2),
                                                 err, mode);
                    if (!r.tls) {
                        r.code = err.code.empty() ? "ERR_SSL_UNKNOWN" : err.code;
                        r.message = err.message;
                        return PoolResult::of(std::move(r));
                    }
                }
#endif
                r.listen = tcpListenOn(spec.address, spec.port, 511, /*ipv6Only=*/false);
                r.spec = spec;
                r.spec.certificateChain.clear();   // the result does not carry the key material
                r.spec.privateKey.clear();
                return PoolResult::of(std::move(r));
            },
            &createWithComplete, ErrShape::FErr);
        return alloc::unit();
    )
}

HPointer httpServerRespondBody(HPointer captured, HPointer resume) {
    uint64_t token = 0;
    bool counted = false;
    ECO_SYSTEM_ASYNC_GUARD(Never, resume, token, counted,
        int64_t key = 0;
        ResponseData data;
        {   // no heap allocation in this scope
            Tuple2* outer = asTuple2(captured);
            HPointer ksHP = outer->a.p;
            HPointer hbHP = outer->b.p;
            Tuple2* ks = asTuple2(ksHP);
            key = ks->a.i;
            data.status = ks->b.i;
            Tuple2* hb = asTuple2(hbHP);
            copyHeaders(hb->a.p, data);
            data.body = toStdBytes(hb->b.p);
        }
        return submitResponse(key, std::move(data), resume, token, counted);
    )
}

HPointer httpServerRespondHtmlBody(HPointer captured, HPointer resume) {
    uint64_t token = 0;
    bool counted = false;
    ECO_SYSTEM_ASYNC_GUARD(Never, resume, token, counted,
        int64_t key = 0;
        ResponseData data;
        {   // no heap allocation in this scope
            Tuple2* outer = asTuple2(captured);
            Tuple2* ks = asTuple2(outer->a.p);
            key = ks->a.i;
            data.status = ks->b.i;
            Tuple3* hdn = asTuple3(outer->b.p);
            copyHeaders(hdn->a.p, data);
            if (::Elm::hpBits(hdn->b.p) == ::Elm::hpBits(alloc::elmTrue()))   // a Bool is an embedded constant
                data.body = "<!DOCTYPE html>";
            // writeHtml neither allocates on the heap nor calls Elm, so `hdn` stays valid across the walk.
            ::Elm::Kernel::VirtualDom::writeHtml(enc(hdn->c.p), data.body);
        }
        return submitResponse(key, std::move(data), resume, token, counted);
    )
}

namespace {

HPointer submitResponse(int64_t key, ResponseData data, HPointer resume, uint64_t& token,
                        bool& counted) {
    HttpSrv::ensureHttpTables();
    auto& s = Scheduler::instance();
    token = s.parkResume(resume, HoldKind::Task, "Http.Server.respond");
    counted = true;
    if (!HttpSrv::httpTablesRespond(key, token, std::move(data))) {
        completeNow(resume, token, counted);
    }
    return alloc::unit();
}

} // namespace

HPointer httpServerCloseServerBody(HPointer captured, HPointer resume) {
    uint64_t token = 0;
    bool counted = false;
    ECO_SYSTEM_ASYNC_GUARD(Never, resume, token, counted,
        int64_t id = 0, deadlineMs = 0;
        {   // no heap allocation in this scope
            Tuple2* t = asTuple2(captured);
            id = t->a.i;
            deadlineMs = t->b.i;
        }
        HttpSrv::ensureHttpTables();
        auto& s = Scheduler::instance();
        token = s.parkResume(resume, HoldKind::Task, "Http.Server.closeServer");
        counted = true;
        if (!HttpSrv::httpTablesCloseServer(id, deadlineMs, token)) {
            completeNow(resume, token, counted);
        }
        return alloc::unit();
    )
}

} // namespace Eco::System
