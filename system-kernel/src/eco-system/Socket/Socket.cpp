//===- Socket.cpp - eco/system kernel module Socket: binding bodies -------===//
//
// A body reads a tuple payload through raw pointers, and a GC point may move the tuple. Such a body therefore first
// copies what it needs into C++ variables, in a scope that has no GC point.
//
//===----------------------------------------------------------------------===//

#include "eco-system/Socket/Socket.hpp"

#include "eco-system/Core/IoReactor.hpp"
#include "eco-system/Core/SocketUtil.hpp"
#include "eco-system/Core/SysWorkPool.hpp"
#include "eco-system/Socket/SocketTables.hpp"

#include "allocator/RootedSlots.hpp"

#include <cerrno>
#include <cstring>
#include <stdexcept>
#include <utility>
#include <vector>

#ifndef _WIN32
#include <netdb.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace Eco::System {

namespace {

// --- Helpers ----------------------------------------------------------------------

/// Returns whether the Bool `b` is True. Not a GC point.
bool isElmTrue(HPointer b) { return ::Elm::hpBits(b) == ::Elm::hpBits(alloc::elmTrue()); }

/// Returns the Int that `u` holds, raw or boxed, where `u` is slot `slot` of a tuple whose kind mask is `mask`. Not a
/// GC point.
int64_t slotInt(const Unboxable& u, u32 mask, int slot) {
    if (Elm::tupleFieldKind(mask, slot) == 1) return u.i;
    return static_cast<ElmInt*>(Allocator::resolveFast(u.p))->value;
}

/// Returns the value of `captured`, which must be a boxed Int. Not a GC point.
int64_t payloadInt(HPointer captured) {
    return static_cast<ElmInt*>(Allocator::resolveFast(captured))->value;
}

/// Completes an async body's Task at once by passing the finished Task `task` to `resume`, and returns `()` as the kill
/// handle. The caller must have rooted `resume` and must not have parked it. A GC point.
HPointer resumeNow(HPointer& resume, HPointer task) {
    Elm::StackRootGuard g(&task);
    Scheduler::callClosure1(resume, task);
    return alloc::unit();
}

#ifdef _WIN32
/// Completes an async body's Task at once, as `resumeNow` does, with an FErr whose code is ENOTSUP.
HPointer unsupported(HPointer& resume) {
    return resumeNow(resume, failFErr("ENOTSUP", "eco/system: sockets are not supported on Windows yet"));
}
#endif

/// Returns the message `"<syscall> <code>"`, followed by a space and `what` when `what` is not empty.
std::string codeMessage(const char* syscall, const std::string& code, const std::string& what) {
    std::string m = std::string(syscall) + " " + code;
    if (!what.empty()) m += " " + what;
    return m;
}

/// Returns the process's reactor, which is never destroyed.
IoReactor& reactor() { return IoReactor::instance(); }

// --- lookup -----------------------------------------------------------------------

/// The outcome of a lookup: the addresses, or, when `code` is not empty, the FErr it failed with.
struct LookupRes {
    std::vector<std::string> addresses;
    std::string code, message;
};

/// Resolves `name` and returns the outcome, as `socketLookupBody` describes. It may block, and touches no Elm value, so
/// it runs on a worker thread.
LookupRes lookupWork(const std::string& name) {
    LookupRes r;
    if (name.empty()) {
        r.code = "ENOTFOUND";
        r.message = "getaddrinfo ENOTFOUND " + name;
        return r;
    }
#ifndef _WIN32
    struct addrinfo hints;
    std::memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_flags = 0;
    struct addrinfo* res = nullptr;
    int rc = ::getaddrinfo(name.c_str(), nullptr, &hints, &res);
    int sysErr = errno;   // read before another call can change it, as `gaiCode` needs
    if (rc != 0) {
        r.code = gaiCode(rc, sysErr);
        r.message = "getaddrinfo " + r.code + " " + name;
        return r;
    }
    for (struct addrinfo* p = res; p != nullptr; p = p->ai_next) {
        std::string text;
        int64_t port = 0;
        if (!sockaddrToInet(p->ai_addr, p->ai_addrlen, text, port)) continue;
        bool dup = false;
        for (const auto& a : r.addresses) {
            if (a == text) { dup = true; break; }
        }
        if (!dup) r.addresses.push_back(std::move(text));
    }
    ::freeaddrinfo(res);
    if (r.addresses.empty()) {
        r.code = "ENOTFOUND";
        r.message = "getaddrinfo ENOTFOUND " + name;
    }
#else
    r.code = "ENOTSUP";
    r.message = "eco/system: sockets are not supported on Windows yet";
#endif
    return r;
}

/// Returns the Task for the lookup outcome in `pr`: a failure, or a success with the addresses as a `List String`. It
/// is the `CompleteFn` of a lookup.
HPointer lookupComplete(PoolResult& pr) {
    auto& r = pr.as<LookupRes>();
    if (!r.code.empty()) return failFErr(r.code, r.message);
    alloc::RootedSlots slots(r.addresses.size());
    for (const auto& a : r.addresses) slots.push(alloc::allocStringFromUTF8(a));
    HPointer list = alloc::listFromPointers(slots);
    return succeed(list);
}

// --- listen -----------------------------------------------------------------------

/// Closes `fd` if it is not negative, ignoring failure. Does nothing on Windows.
void closeQuietly(int fd) {
#ifndef _WIN32
    if (fd >= 0) (void)::close(fd);
#else
    (void)fd;
#endif
}

/// Returns a failed `ListenResult` with code `code` and the message `codeMessage("listen", code, what)`.
ListenResult listenFailure(const std::string& code, const std::string& what) {
    ListenResult r;
    r.code = code;
    r.message = codeMessage("listen", code, what);
    return r;
}

/// Finishes the listen whose `ListenResult` is in `pr`, over the plain transport, as `completeListen` does. It is the
/// `CompleteFn` of both listens.
HPointer listenComplete(PoolResult& pr) { return completeListen(pr.as<ListenResult>(), nullptr); }

} // namespace

// ---------------------------------------------------------------------------
// Socket.hpp helpers
// ---------------------------------------------------------------------------

ListenFd::ListenFd(ListenFd&& o) noexcept : fd(o.fd), createdPath(std::move(o.createdPath)) {
    o.fd = -1;
    o.createdPath.clear();
}

ListenFd& ListenFd::operator=(ListenFd&& o) noexcept {
    if (this != &o) {
        reset();
        fd = o.fd;
        createdPath = std::move(o.createdPath);
        o.fd = -1;
        o.createdPath.clear();
    }
    return *this;
}

ListenFd::~ListenFd() { reset(); }

void ListenFd::reset() {
    closeQuietly(fd);
    fd = -1;
#ifndef _WIN32
    if (!createdPath.empty()) (void)::unlink(createdPath.c_str());
#endif
    createdPath.clear();
}

ListenResult tcpListenOn(const std::string& address, int64_t port, int64_t backlog, bool ipv6Only) {
    std::string what = address + ":" + std::to_string(port);
#ifndef _WIN32
    SockAddr sa;
    int e = inetToSockaddr(address, port, sa);
    if (e != 0) return listenFailure(errnoName(e), what);
    ListenResult r;
    r.owned.fd = socketCloexec(sa.family(), SOCK_STREAM, 0, /*nonBlocking=*/true, &e);
    if (r.owned.fd < 0) return listenFailure(errnoName(e), what);
    int one = 1;
    (void)::setsockopt(r.owned.fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    if (sa.family() == AF_INET6) {
        // Set in both cases, so that the system default does not decide.
        int v6 = ipv6Only ? 1 : 0;
        (void)::setsockopt(r.owned.fd, IPPROTO_IPV6, IPV6_V6ONLY, &v6, sizeof(v6));
    }
    if (::bind(r.owned.fd, sa.get(), sa.len) < 0) {
        e = errno;
        return listenFailure(errnoName(e), what);   // `r.owned` closes the fd
    }
    int bl = backlog < 1 ? 1 : (backlog > 65535 ? 65535 : static_cast<int>(backlog));
    if (::listen(r.owned.fd, bl) < 0) {
        e = errno;
        return listenFailure(errnoName(e), what);
    }
    SockAddr bound;
    bound.len = sizeof(bound.ss);
    r.bound.kind = 0;
    if (::getsockname(r.owned.fd, bound.get(), &bound.len) < 0 ||
        !sockaddrToInet(bound, r.bound.text, r.bound.port)) {
        r.bound.text = address;
        r.bound.port = port;
    }
    return r;
#else
    (void)backlog; (void)ipv6Only;
    return listenFailure("ENOTSUP", what);
#endif
}

ListenResult unixListenOn(const std::string& path, bool removeExisting, int64_t mode) {
#ifndef _WIN32
    SockAddr sa;
    int e = unixSockaddr(path, sa);   // also rejects a path that is empty, too long or has a NUL
    if (e != 0) return listenFailure(errnoName(e), path);
    struct stat st;
    if (::lstat(path.c_str(), &st) == 0) {
        if (!removeExisting || !S_ISSOCK(st.st_mode)) return listenFailure("EADDRINUSE", path);
        if (::unlink(path.c_str()) < 0 && errno != ENOENT) {
            e = errno;
            return listenFailure(errnoName(e), path);
        }
    }
    ListenResult r;
    r.isUnix = true;
    r.owned.fd = socketCloexec(AF_UNIX, SOCK_STREAM, 0, /*nonBlocking=*/true, &e);
    if (r.owned.fd < 0) return listenFailure(errnoName(e), path);
    if (::bind(r.owned.fd, sa.get(), sa.len) < 0) {
        e = errno;
        return listenFailure(errnoName(e), path);
    }
    r.owned.createdPath = path;   // from here on, destroying `r` tries to remove the file
    // Before `listen`, because until then no client can connect.
    if (mode >= 0 && ::chmod(path.c_str(), static_cast<mode_t>(mode & 07777)) < 0) {
        e = errno;
        return listenFailure(errnoName(e), path);
    }
    if (::listen(r.owned.fd, 511) < 0) {
        e = errno;
        return listenFailure(errnoName(e), path);
    }
    r.bound = SockEndpoint{1, path, 0};
    return r;
#else
    (void)removeExisting; (void)mode;
    return listenFailure("ENOTSUP", path);
#endif
}

HPointer completeListen(ListenResult& r, TransportFactory factory) {
    if (!r.code.empty()) return failFErr(r.code, r.message);
    if (!socketIoAvailable()) return socketIoUnavailable("listen");   // `r` keeps the socket, and closes it
    ensureSocketTables();
    auto& t = socketTables();
    int64_t id = t.nextListenerId++;
    bool ownsPath = !r.owned.createdPath.empty();
    std::string listenPath = r.isUnix ? r.bound.text : std::string();
    int fd = r.owned.fd;
    r.owned.fd = -1;                 // the handler owns the socket and the file from here on
    r.owned.createdPath.clear();
    auto h = std::make_shared<ListenerHandler>(fd, id, currentHeapGeneration(), r.isUnix,
                                               listenPath, ownsPath, std::move(factory));
    ListenerEntry e;
    e.handler = h;
    e.bound = r.bound;
    t.listeners.emplace(id, std::move(e));
    reactor().submit([h] { h->start(); });
    HPointer lt = buildListenT(id, r.bound);
    return succeed(lt);
}

bool socketIoAvailable() { return reactor().ok(); }

HPointer socketIoUnavailable(const char* op) {
    return failFErr(kReactorUnavailableCode, codeMessage(op, kReactorUnavailableCode, kReactorUnavailableMessage));
}

HPointer socketStartConnect(ConnectSpec spec, TransportFactory factory, HPointer& resume,
                            uint64_t& token, bool& counted) {
    ensureSocketTables();
    if (!socketIoAvailable()) return resumeNow(resume, socketIoUnavailable("connect"));
    auto& sched = Scheduler::instance();
    token = sched.parkResume(resume, HoldKind::Task, "Socket.connect");
    counted = true;
    // The kill handle is made before the connect is started. If making it throws, the guard fails the Task and releases
    // the hold, and a connect that had been submitted would release the hold a second time when it completed.
    HPointer kill = makeKillHandle(token, &cancelPendingConnect);
    Elm::StackRootGuard g(&kill);
    socketContinueConnect(std::move(spec), std::move(factory), token);
    return kill;
}

void socketContinueConnect(ConnectSpec spec, TransportFactory factory, uint64_t token) {
    ensureSocketTables();
    if (!socketIoAvailable()) throw std::runtime_error(codeMessage("connect", kReactorUnavailableCode,
                                                                   kReactorUnavailableMessage));
    auto c = Conn::makeClient(std::move(spec), std::move(factory), token, currentHeapGeneration());
    auto& pending = socketTables().pendingConnects;
    pending[token] = c;
    bool submitted = false;
    try {
        submitted = reactor().submit([c] { c->startConnect(); });
    } catch (...) {
        pending.erase(token);
        throw;
    }
    if (!submitted) {   // not expected after the check above; nothing would complete the connect
        pending.erase(token);
        throw std::runtime_error(codeMessage("connect", kReactorUnavailableCode, kReactorUnavailableMessage));
    }
}

// ---------------------------------------------------------------------------
// Kernel bodies
// ---------------------------------------------------------------------------

HPointer socketLookupBody(HPointer captured, HPointer resume) {
    uint64_t token = 0;
    bool counted = false;
    ECO_SYSTEM_ASYNC_GUARD(FErr, resume, token, counted,
        std::string name = toStdString(captured);
        auto& s = Scheduler::instance();
        token = s.parkResume(resume, HoldKind::Task, "Socket.lookup");
        counted = true;
        SysWorkPool::instance().submit(
            token,
            [name = std::move(name)]() -> PoolResult { return PoolResult::of(lookupWork(name)); },
            &lookupComplete, ErrShape::FErr);
        return makeKillHandle(token, &SysWorkPool::cancel);
    )
}

#ifdef _WIN32

// These two fail before they reach `socketStartConnect`, which would report the missing reactor as ENOSYS instead.
HPointer socketTcpConnectBody(HPointer /*captured*/, HPointer resume) {
    uint64_t token = 0;
    bool counted = false;
    ECO_SYSTEM_ASYNC_GUARD(FErr, resume, token, counted,
        return unsupported(resume);
    )
}

HPointer socketUnixConnectBody(HPointer /*captured*/, HPointer resume) {
    uint64_t token = 0;
    bool counted = false;
    ECO_SYSTEM_ASYNC_GUARD(FErr, resume, token, counted,
        return unsupported(resume);
    )
}

#else

// The payload is ( ( address, port, timeoutMs ), ( noDelay, keepAliveSec ) ), all three tuples being heap objects.
HPointer socketTcpConnectBody(HPointer captured, HPointer resume) {
    uint64_t token = 0;
    bool counted = false;
    ECO_SYSTEM_ASYNC_GUARD(FErr, resume, token, counted,
        ConnectSpec spec;
        {   // no GC point in this scope
            Tuple2* p = asTuple2(captured);
            HPointer target = p->a.p;
            HPointer settings = p->b.p;
            Tuple3* t = asTuple3(target);
            u32 tm = t->header.unboxed;
            HPointer addr = t->a.p;
            spec.port = slotInt(t->b, tm, 1);
            spec.timeoutMs = slotInt(t->c, tm, 2);
            spec.address = toStdString(addr);
            Tuple2* st = asTuple2(settings);
            spec.noDelay = isElmTrue(st->a.p);
            spec.keepAliveSec = slotInt(st->b, st->header.unboxed, 1);
        }
        if (spec.timeoutMs < 0) spec.timeoutMs = 0;
        spec.isUnix = false;
        return socketStartConnect(std::move(spec), nullptr, resume, token, counted);
    )
}

HPointer socketUnixConnectBody(HPointer captured, HPointer resume) {
    uint64_t token = 0;
    bool counted = false;
    ECO_SYSTEM_ASYNC_GUARD(FErr, resume, token, counted,
        ConnectSpec spec;
        spec.isUnix = true;
        spec.address = toStdString(captured);
        return socketStartConnect(std::move(spec), nullptr, resume, token, counted);
    )
}

#endif

// The payload is ( ( address, port ), ( backlog, ipv6Only ) ), all three tuples being heap objects.
HPointer socketTcpListenBody(HPointer captured, HPointer resume) {
    uint64_t token = 0;
    bool counted = false;
    ECO_SYSTEM_ASYNC_GUARD(FErr, resume, token, counted,
        std::string address;
        int64_t port = 0, backlog = 511;
        bool ipv6Only = false;
        {   // no GC point in this scope
            Tuple2* p = asTuple2(captured);
            HPointer target = p->a.p;
            HPointer settings = p->b.p;
            Tuple2* t = asTuple2(target);
            HPointer addr = t->a.p;
            port = slotInt(t->b, t->header.unboxed, 1);
            address = toStdString(addr);
            Tuple2* st = asTuple2(settings);
            backlog = slotInt(st->a, st->header.unboxed, 0);
            ipv6Only = isElmTrue(st->b.p);
        }
        ensureSocketTables();
        auto& s = Scheduler::instance();
        token = s.parkResume(resume, HoldKind::Task, "Socket.tcpListen");
        counted = true;
        SysWorkPool::instance().submit(
            token,
            [address = std::move(address), port, backlog, ipv6Only]() -> PoolResult {
                return PoolResult::of(tcpListenOn(address, port, backlog, ipv6Only));
            },
            &listenComplete, ErrShape::FErr);
        return alloc::unit();
    )
}

// The payload is ( path, ( removeExisting, mode ) ), both tuples being heap objects.
HPointer socketUnixListenBody(HPointer captured, HPointer resume) {
    uint64_t token = 0;
    bool counted = false;
    ECO_SYSTEM_ASYNC_GUARD(FErr, resume, token, counted,
        std::string path;
        bool removeExisting = false;
        int64_t mode = -1;
        {   // no GC point in this scope
            Tuple2* p = asTuple2(captured);
            HPointer pathHP = p->a.p;
            HPointer settings = p->b.p;
            path = toStdString(pathHP);
            Tuple2* st = asTuple2(settings);
            removeExisting = isElmTrue(st->a.p);
            mode = slotInt(st->b, st->header.unboxed, 1);
        }
        ensureSocketTables();
        auto& s = Scheduler::instance();
        token = s.parkResume(resume, HoldKind::Task, "Socket.unixListen");
        counted = true;
        SysWorkPool::instance().submit(
            token,
            [path = std::move(path), removeExisting, mode]() -> PoolResult {
                return PoolResult::of(unixListenOn(path, removeExisting, mode));
            },
            &listenComplete, ErrShape::FErr);
        return alloc::unit();
    )
}

HPointer socketAcceptBody(uint64_t captured, HPointer resume) {
    uint64_t token = 0;
    bool counted = false;
    ECO_SYSTEM_ASYNC_GUARD(FErr, resume, token, counted,
        int64_t id = static_cast<int64_t>(captured);
        ensureSocketTables();
        ListenerEntry* e = findListener(id);
        if (!e || e->closing) return resumeNow(resume, failFErr("ECANCELED", "accept ECANCELED"));
        if (!e->held.empty()) {
            SocketEvent ev = std::move(e->held.front());
            e->held.pop_front();
            int64_t connId = materializeConnection(ev);
            HPointer task = alloc::listNil();
            Elm::StackRootGuard g(&task);
            task = buildConnT(connId, ev);
            task = succeed(task);
            return resumeNow(resume, task);
        }
        token = Scheduler::instance().parkResume(resume, HoldKind::Task, "Socket.accept");
        counted = true;
        // The kill handle is made before the token is queued on the listener. If making it throws, the guard releases
        // the hold, and a token that had been queued would have it released again when the listener closed.
        HPointer kill = makeKillHandle(token, &cancelParkedAccept);
        e = findListener(id);   // still there, since no Elm code has run since the first lookup
        e->parkedAccepts.push_back(token);
        auto h = e->handler;
        if (h) reactor().submit([h] { h->addCredit(1); });
        return kill;
    )
}

HPointer socketCloseListenerBody(uint64_t captured, HPointer resume) {
    uint64_t token = 0;
    bool counted = false;
    ECO_SYSTEM_ASYNC_GUARD(FErr, resume, token, counted,
        int64_t id = static_cast<int64_t>(captured);
        ensureSocketTables();
        ListenerEntry* e = findListener(id);
        if (!e) return resumeNow(resume, succeedUnit());
        auto& s = Scheduler::instance();
        token = s.parkResume(resume, HoldKind::Task, "Socket.closeListener");
        counted = true;
        e->closeTokens.push_back(token);   // completed when `ListenerClosed` is dispatched
        if (e->closing) return alloc::unit();
        e->closing = true;
        std::deque<uint64_t> parked;
        parked.swap(e->parkedAccepts);
        std::deque<SocketEvent> held;
        held.swap(e->held);
        auto h = e->handler;
        for (auto& ev : held) {
            if (ev.conn) {
                auto c = ev.conn;
                reactor().submit([c] { c->abort(false); });
            }
        }
        if (h) reactor().submit([h] { h->close(); });
        for (uint64_t t : parked) {
            HoldRelease acceptHold(t);   // released at the end of the iteration, after the accept is resumed
            HPointer r = s.takePendingResume(t);
            if (alloc::isNil(r)) continue;
            HPointer task = alloc::listNil();
            Elm::StackRootGuard g(&r, &task);
            task = failFErr("ECANCELED", "accept ECANCELED");
            Scheduler::callClosure1(r, task);
        }
        return alloc::unit();
    )
}

namespace {

/// Asks the reactor to abort connection `connId`, with `reset` passed to `Conn::abort`. Ignores an unknown id.
void abortConnection(int64_t connId, bool reset) {
    ensureSocketTables();
    ConnEntry* e = findConn(connId);
    if (!e || !e->conn) return;
    auto c = e->conn;
    reactor().submit([c, reset] { c->abort(reset); });
}

/// Does the work of a socket-option body for connection `connId`, as `socketSetNoDelayBody` describes, and returns the
/// body's result, `()`. The other arguments but `fn` are the variables the body gives to `ECO_SYSTEM_ASYNC_GUARD`.
///
/// `fn` sets the option. It is called at most once, on the reactor thread, and must return 0 or an errno. It must own
/// what it uses, because it is called after this has returned.
HPointer optionBody(int64_t connId, HPointer& resume, uint64_t& token, bool& counted,
                    std::function<int(Conn&)> fn) {
    ensureSocketTables();
    ConnEntry* e = findConn(connId);
    if (!e || !e->conn || e->isUnix) return resumeNow(resume, succeedUnit());
    auto c = e->conn;
    auto& s = Scheduler::instance();
    token = s.parkResume(resume, HoldKind::Task, "Socket.setOption");
    counted = true;
    uint64_t tok = token;
    uint64_t gen = currentHeapGeneration();
    reactor().submit([c, tok, gen, fn = std::move(fn)] {
        int err = fn(*c);
        SocketEvent ev;
        ev.kind = SocketEvent::Kind::OpDone;
        ev.gen = gen;
        ev.token = tok;
        if (err != 0) {
            ev.failed = true;
            ev.code = errnoName(err);
            ev.message = codeMessage("setsockopt", ev.code, std::string());
        }
        postSocketEvent(std::move(ev));
    });
    return alloc::unit();
}

} // namespace

HPointer socketCloseBody(uint64_t captured) {
    ECO_SYSTEM_BODY_GUARD(Never,
        abortConnection(static_cast<int64_t>(captured), /*reset=*/false);
        return succeedUnit();
    )
}

HPointer socketResetBody(uint64_t captured) {
    ECO_SYSTEM_BODY_GUARD(Never,
        abortConnection(static_cast<int64_t>(captured), /*reset=*/true);
        return succeedUnit();
    )
}

// The payload is ( noDelay, id ).
HPointer socketSetNoDelayBody(HPointer captured, HPointer resume) {
    uint64_t token = 0;
    bool counted = false;
    ECO_SYSTEM_ASYNC_GUARD(FErr, resume, token, counted,
        bool on = false;
        int64_t id = 0;
        {
            Tuple2* t = asTuple2(captured);
            on = isElmTrue(t->a.p);
            id = slotInt(t->b, t->header.unboxed, 1);
        }
        return optionBody(id, resume, token, counted, [on](Conn& c) { return c.setNoDelay(on); });
    )
}

// The payload is ( seconds, id ).
HPointer socketSetKeepAliveBody(HPointer captured, HPointer resume) {
    uint64_t token = 0;
    bool counted = false;
    ECO_SYSTEM_ASYNC_GUARD(FErr, resume, token, counted,
        int64_t seconds = 0, id = 0;
        {
            Tuple2* t = asTuple2(captured);
            seconds = slotInt(t->a, t->header.unboxed, 0);
            id = slotInt(t->b, t->header.unboxed, 1);
        }
        return optionBody(id, resume, token, counted,
                          [seconds](Conn& c) { return c.setKeepAlive(seconds); });
    )
}

HPointer socketPeerCredentialsBody(uint64_t captured) {
    ECO_SYSTEM_BODY_GUARD(FErr,
        int64_t id = static_cast<int64_t>(captured);
        ensureSocketTables();
        ConnEntry* e = findConn(id);
        if (!e || !e->isUnix) return failFErr("EINVAL", "peerCredentials EINVAL");
        if (!e->hasCred) return failFErr("ENOTSUP", "peerCredentials ENOTSUP");
        Cred c = e->cred;
        HPointer t = alloc::tuple3(alloc::unboxedInt(c.pid), alloc::unboxedInt(c.uid),
                                   alloc::unboxedInt(c.gid), 0x15);
        return succeed(t);
    )
}

} // namespace Eco::System
