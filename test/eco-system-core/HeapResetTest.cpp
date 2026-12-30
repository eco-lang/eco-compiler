// Tests that several eco/system tables which live outside the Elm heap start afresh after a heap reset.
//
// A heap reset (`Allocator::reset`) destroys the heap and raises the heap generation. The eco/system tables survive it,
// and what they hold then belongs to a program that is gone: open files, watches, sockets, signal listeners, and the
// tokens of parked tasks. Each table tested here compares generations when it is next used, and empties itself if they
// differ. If one did not, it would leak what its entries own, or let the new program reach the old one's entries. The
// socket, HTTP and WebSocket event queues drop events of an old generation.
//
// A *hold* is a token that keeps the Scheduler's event loop running, and `pendingAsync` is the number of live holds.
// The Scheduler starts afresh too: at its first use after a reset it voids every old hold and sets that number to zero,
// whatever the tables do. No scenario here has a hold before it takes its first reading, so a scenario that only
// compares `pendingAsync` with that reading shows that the reset path ran without crashing and that no new hold was
// left behind. It does not show that a table released anything.
//
// Each scenario resets the heap, so each runs in a child process of its own (`ChildScenario`), limited to 30 s. The
// child prints what it saw, which the parent puts in its failure message, and exits with one of the `k...` codes below.
// The signal scenario differs: its child is expected to die of SIGINT. The labels `RESET-04` to `RESET-11` only name
// the scenarios in failure messages.
//
// What each scenario checks after the reset:
//
//   filesystem-handles  The fd of a file opened before the reset is closed; closing its old handle fails with EBADF.
//   watch               `pendingAsync` is back at its first reading. If an inotify watch was seen before the reset,
//                       fewer are left afterwards; otherwise, as on a system without /proc, that is not checked.
//   socket-tables       `pendingAsync` only, with a closing listener's close token and a pending connect in the tables.
//   http-tables         `pendingAsync` only, with a closing server and a respond task whose RespondDone is queued.
//   socket-orphans      `pendingAsync` only, with an OpDone and a failed Connected of the old generation in the queue.
//   websocket-tables    `pendingAsync` only, with a close hold, a `closed` waiter, a pending dial and a queued OpDone.
//   websocket-manager   `pendingAsync` only, with an `OnClose` subscription.
//   sigint-listener     With an `OnSignalInterrupt` subscription from before the reset, two SIGINTs end the process.
//                       The first may still be swallowed: the listener is removed when the manager is next used.
//
// Among what is not tested: that listening sockets are closed, that a connect or dial which had really started is
// cancelled, that a file, watch, socket, server or subscription newly made after the reset works, SIGTERM, and resuming
// a closure parked before the reset. Whether the tokens are still live is printed, not checked. The file handle, watch,
// WebSocket manager and signal scenarios need the hooks of `ECO_TEST_HOOKS`, and fail in a build without them. The
// kernels tested for the same fault in the `test` binary are in test/platform/HeapResetKernelStateTest.cpp.

#include "EcoSystemCoreTest.hpp"

#include "eco-system/Core/AsyncSources.hpp"
#include "eco-system/Core/Core.hpp"
#include "eco-system/Core/SignalService.hpp"
#include "eco-system/FileSystem/FileSystem.hpp"
#include "eco-system/FileSystem/FileSystemManager.hpp"
#include "eco-system/HttpServer/Http1.hpp"
#include "eco-system/HttpServer/HttpTables.hpp"
#include "eco-system/Socket/Conn.hpp"
#include "eco-system/Socket/SocketEvents.hpp"
#include "eco-system/Socket/SocketTables.hpp"
#include "eco-system/System/SystemManager.hpp"
#include "eco-system/WebSocket/WsEvents.hpp"
#include "eco-system/WebSocket/WsHandshake.hpp"
#include "eco-system/WebSocket/WsManager.hpp"
#include "eco-system/WebSocket/WsTables.hpp"

#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include <arpa/inet.h>
#include <dirent.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

namespace {

using namespace Eco::System;
using Elm::Allocator;
using Elm::AllocatorTestAccess;

/// The exit status of a scenario whose checks after the reset all held.
constexpr int kCorrect = 0;
/// The exit status of a scenario in which a check after the reset did not hold.
constexpr int kDefect = 1;
/// The exit status of a scenario that could not set up what it tests, or, in the filesystem-handles scenario, whose use
/// of an unknown handle after the reset did not fail with EBADF. The parent reports it as a failure.
constexpr int kPrecondition = 3;

// ---- Shared helpers ---------------------------------------------------------------------------------------

/// Resets the allocator and gives this thread, the eco thread, a new heap and root set in a new heap generation. Every
/// reference to a heap object from before is then invalid.
void resetHeap() {
    auto& a = Allocator::instance();
    AllocatorTestAccess::reset(a);
    a.initThread();
}

/// Evaluates a closure that ignores its argument and returns `()`.
void* ignoreEval(void*[]) { return reinterpret_cast<void*>(enc(alloc::unit())); }
/// Allocates a closure of one argument that does nothing, for use as a resume or a tagger. The result is not rooted.
HPointer anyClosure() { return alloc::allocClosure(&ignoreEval, 1); }

/// Parks a new do-nothing closure with a Task hold, as a waiting task would be, and returns its token. `site` names the
/// hold in the Scheduler's reports; the pointer is kept, so it must be a string literal or live as long.
uint64_t parkTask(const char* site) {
    HPointer r = anyClosure();
    return Scheduler::instance().parkResume(r, HoldKind::Task, site);
}

/// Describes hold `t` for a scenario's output: "live", "released", or "(no census)" in a build that keeps no record of
/// single holds. A hold voided by a heap reset reads as "released".
std::string liveness(HoldToken t) {
    auto& s = Scheduler::instance();
    if (!s.holdCensusEnabled()) return "(no census)";
    return s.holdIsLive(t) ? "live" : "released";
}

/// Calls the `onEffects` closure of the effect manager registered as `home` with the subscriptions `subs`, no commands,
/// and `()` as router and state. The Task it returns is not run. Returns false, calling nothing, if there is no such
/// manager or the build has no test hooks.
bool callOnEffects(const char* home, HPointer subs) {
#if ECO_TEST_HOOKS
    const auto* info = PlatformRuntime::instance().findManagerForTest(home);
    if (!info) return false;
    Elm::StackRootGuard g(&subs);
    (void)Scheduler::callClosure4(dec(info->onEffects), alloc::unit(), alloc::listNil(), subs, alloc::unit());
    return true;
#else
    (void)home;
    (void)subs;
    return false;
#endif
}

/// Runs scenario `name` in a child process and records one check, which passes only if the child exits with `kCorrect`.
/// `id` labels a `kDefect` failure. `ECO_SYSTEM_WATCH_POLL` is set to 0 so that, on Linux, the watch service uses
/// inotify whatever the parent's environment says.
void reportScenario(const char* id, const char* name) {
    std::printf("%s\n", name);
    auto r = ChildScenario::runChildScenario(name, {{"ECO_SYSTEM_WATCH_POLL", "0"}}, 30000);
    std::string out = r.out;
    while (!out.empty() && (out.back() == '\n' || out.back() == ' ')) out.pop_back();
    for (auto& c : out) {
        if (c == '\n') c = ';';
    }
    if (r.exited && (r.exitCode == kCorrect || r.exitCode == kDefect)) {
        CHECK_MSG(r.exitCode == kCorrect, std::string(id) + ": " + out);
    } else {
        CHECK_MSG(false, std::string(name) + ": " + r.describe() + "; out: " + out + "; err: " + r.err);
    }
}

// ---- FileSystem handle table -------------------------------------------------------------------------------

/// The Task the resume closure of `runFs` was last called with, as an encoded word, or 0 if it has not been called. It
/// is not a root, so a collection may leave it stale.
uint64_t g_fsTask = 0;
/// Evaluates the resume closure of `runFs`: records its argument in `g_fsTask` and returns `()`.
void* recordFsEval(void* args[]) {
    g_fsTask = reinterpret_cast<uint64_t>(args[0]);
    return reinterpret_cast<void*>(enc(alloc::unit()));
}

/// Submits `op` with `payload`, runs the event loop until it returns, and returns whether the operation succeeded.
///
/// On success `n` is set to the result read as a raw Int, which means something only for an operation that succeeds
/// with one, and `code` is left alone. On failure `code` is set to the error's code, or to "(no result)" if the resume
/// was never called, and `n` is left alone.
bool runFs(Fs::FsOp op, Fs::FsKind kind, HPointer payload, int64_t& n, std::string& code) {
    g_fsTask = 0;
    HPointer resume = alloc::listNil();
    Elm::StackRootGuard g(&payload, &resume);
    resume = alloc::allocClosure(&recordFsEval, 1);
    (void)Fs::fsPoolSubmit(op, kind, payload, resume);
    Scheduler::instance().runEventLoop();
    if (g_fsTask == 0) {
        code = "(no result)";
        return false;
    }
    auto* t = static_cast<Elm::Task*>(Allocator::instance().resolve(dec(g_fsTask)));
    if (t->ctor == alloc::Task_Succeed) {
        n = t->value.i;
        return true;
    }
    Tuple2* err = asTuple2(t->value.p);
    code = toStdString(err->a.p);
    return false;
}

/// Runs the filesystem-handles scenario. Opens a temporary file, resets the heap, and checks that the first use of the
/// handle table closes the file's fd and that closing the old handle then fails with EBADF.
int scenarioReset04() {
    initCoreRuntime();
    char path[] = "/tmp/eco-reset04-XXXXXX";
    int tmp = ::mkstemp(path);
    if (tmp < 0) {
        std::printf("mkstemp failed\n");
        return kPrecondition;
    }
    ::close(tmp);
    // `open` succeeds with a handle id, not an fd; the test hook gives the fd behind it.
    int64_t handle = -1;
    std::string code;
    bool opened = runFs(&Fs::opOpen, Fs::FsKind::Open,
                        Fs::packFsArgs(enc(alloc::allocStringFromUTF8(path)), enc(alloc::allocStringFromUTF8("r"))),
                        handle, code);
#if ECO_TEST_HOOKS
    const int64_t fd = opened ? Fs::fdOfHandleForTest(handle) : -1;
#else
    const int64_t fd = -1;   // no way to see the fd: a precondition failure
#endif
    if (!opened || fd < 0 || ::fcntl(static_cast<int>(fd), F_GETFD) == -1) {
        std::printf("open failed: %s\n", code.c_str());
        ::unlink(path);
        return kPrecondition;
    }

    resetHeap();

    // The first use of the handle table in the new generation, which makes it drop the old handles. The handle id was
    // never given out, so the call itself fails with EBADF.
    int64_t ignored = 0;
    std::string fstatCode;
    (void)runFs(&Fs::opFstat, Fs::FsKind::Handle, Fs::packFsArgs(0, 0, 1 << 20), ignored, fstatCode);
    const bool stillOpen = ::fcntl(static_cast<int>(fd), F_GETFD) != -1;
    std::string closeCode;
    int64_t unused = 0;
    const bool closeAccepted = runFs(&Fs::opClose, Fs::FsKind::Close, Fs::packFsArgs(0, 0, handle), unused, closeCode);
    ::unlink(path);
    std::printf("fd %lld opened before the reset is %s after it; close of it in the new heap %s\n",
                static_cast<long long>(fd), stillOpen ? "still open (leaked)" : "closed",
                closeAccepted ? "succeeded (stale table entry)" : ("failed with " + closeCode).c_str());
    if (fstatCode != "EBADF") {
        std::printf("precondition: fstat of an unknown fd gave '%s', not EBADF\n", fstatCode.c_str());
        return kPrecondition;
    }
    const bool correct = !stillOpen && !closeAccepted && closeCode == "EBADF";
    return correct ? kCorrect : kDefect;
}

// ---- FileSystemManager watches -----------------------------------------------------------------------------

/// Returns the number of inotify watches this process has, counted as the "inotify wd:" lines that /proc/self/fdinfo
/// shows for its inotify fds. Returns -1 if it has no inotify fd or /proc/self/fd cannot be read.
int inotifyWatchCount() {
    DIR* d = ::opendir("/proc/self/fd");
    if (!d) return -1;
    int total = -1;
    while (dirent* e = ::readdir(d)) {
        if (e->d_name[0] == '.') continue;
        std::string link = std::string("/proc/self/fd/") + e->d_name;
        char buf[256];
        ssize_t n = ::readlink(link.c_str(), buf, sizeof buf - 1);
        if (n <= 0) continue;
        buf[n] = '\0';
        if (std::strstr(buf, "inotify") == nullptr) continue;
        if (total < 0) total = 0;
        std::ifstream info(std::string("/proc/self/fdinfo/") + e->d_name);
        std::string line;
        while (std::getline(info, line)) {
            if (line.rfind("inotify wd:", 0) == 0) ++total;
        }
    }
    ::closedir(d);
    return total;
}

/// Builds a list of one `FileSystem` subscription: a non-recursive watch of `dir` with a do-nothing tagger. The result
/// is not rooted.
HPointer watchSubs(const std::string& dir) {
    HPointer path = alloc::listNil(), tagger = alloc::listNil(), sub = alloc::listNil();
    Elm::StackRootGuard g({&path, &tagger, &sub});
    path = alloc::allocStringFromUTF8(dir);
    tagger = anyClosure();
    std::vector<Unboxable> fields{alloc::boxed(path), alloc::boxed(alloc::elmFalse()), alloc::boxed(tagger)};
    sub = alloc::custom(FileSystemManager::CTOR_WATCH, fields, 0);
    return alloc::cons(alloc::boxed(sub), alloc::listNil(), true);
}

/// Runs the watch scenario. Subscribes to a watch of a temporary directory, resets the heap, calls `onEffects` with no
/// subscriptions, and checks the `pendingAsync` count and, if an inotify watch was seen, that fewer are left. The
/// inotify check is the one that shows the manager stopped the watch.
int scenarioReset05() {
    initCoreRuntime();
    auto& s = Scheduler::instance();
    char dir[] = "/tmp/eco-reset05-XXXXXX";
    if (!::mkdtemp(dir)) {
        std::printf("mkdtemp failed\n");
        return kPrecondition;
    }
    (void)Eco_System_registerManager_FileSystem();
    const int base = s.pendingAsync();
    if (!callOnEffects("FileSystem", watchSubs(dir))) {
        std::printf("no FileSystem manager (ECO_TEST_HOOKS?)\n");
        return kPrecondition;
    }
    const int withWatch = s.pendingAsync();
    const int wdBefore = inotifyWatchCount();
    if (withWatch != base + 1) {
        std::printf("precondition: the watch took %d holds, not 1\n", withWatch - base);
        ::rmdir(dir);
        return kPrecondition;
    }

    resetHeap();
    (void)Eco_System_registerManager_FileSystem();   // the manager closures of the new heap
    (void)callOnEffects("FileSystem", alloc::listNil());   // first use of the registry: discards the old watch

    const int after = s.pendingAsync();
    const int wdAfter = inotifyWatchCount();
    ::rmdir(dir);
    std::printf("pendingAsync %d before the watch, %d with it, %d after the reset and an empty onEffects; "
                "inotify watches %d with the watch, %d after\n",
                base, withWatch, after, wdBefore, wdAfter);
    bool correct = after == base;
    if (wdBefore > 0) correct = correct && wdAfter < wdBefore;
    return correct ? kCorrect : kDefect;
}

// ---- SocketTables close tokens and pending connects --------------------------------------------------------

/// Runs the socket-tables scenario. Puts a closing listener with one close token and a connect that was never started
/// into the tables by hand, resets the heap, empties the tables by using them, and checks only that `pendingAsync` is
/// back at its first reading.
int scenarioReset06() {
    initCoreRuntime();
    auto& s = Scheduler::instance();
    ensureSocketTables();
    const int base = s.pendingAsync();
    const uint64_t t1 = parkTask("reset06.close");
    socketTables().listeners[1].closeTokens.push_back(t1);
    socketTables().listeners[1].closing = true;
    const uint64_t t2 = parkTask("reset06.connect");
    socketTables().pendingConnects[t2] = Conn::makeClient(ConnectSpec{}, nullptr, t2, currentHeapGeneration());
    const int injected = s.pendingAsync();

    resetHeap();
    (void)socketTables();   // the first use in the new generation, which empties the tables
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    socketEventsDrain();    // would drop a Connected for `t2`, but the connect was never started, so none is expected

    const int after = s.pendingAsync();
    std::printf("pendingAsync %d before injection, %d with a close token and a pending connect, %d after the "
                "reset; close token %s, pending connect %s\n",
                base, injected, after, liveness(t1).c_str(), liveness(t2).c_str());
    return after == base ? kCorrect : kDefect;
}

// ---- HttpTables respond and close tokens -------------------------------------------------------------------

/// Opens a non-blocking TCP listening socket on a free port of 127.0.0.1 and returns its fd, which the caller must
/// close or hand over, or returns -1.
int loopbackListener() {
    int fd = ::socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    if (fd < 0) return -1;
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    a.sin_port = 0;
    if (::bind(fd, reinterpret_cast<sockaddr*>(&a), sizeof a) != 0 || ::listen(fd, 8) != 0) {
        ::close(fd);
        return -1;
    }
    return fd;
}

/// Runs the http-tables scenario. Starts a server and closes it, queues a RespondDone for a parked token, resets the
/// heap, empties the tables by using them, drains, and checks only that `pendingAsync` is back at its first reading.
int scenarioReset07() {
    initCoreRuntime();
    auto& s = Scheduler::instance();
    HttpSrv::ensureHttpTables();
    const int base = s.pendingAsync();

    // A closing server. The reactor thread posts its ServerClosed in its own time.
    int lfd = loopbackListener();
    if (lfd < 0) {
        std::printf("no loopback listener\n");
        return kPrecondition;
    }
    auto cfg = std::make_shared<HttpSrv::ServerConfig>();
    const int64_t serverId = HttpSrv::httpTablesStartServer(lfd, cfg, -1);
    const uint64_t tClose = parkTask("reset07.close");
    if (!HttpSrv::httpTablesCloseServer(serverId, 0, tClose)) {
        std::printf("httpTablesCloseServer refused\n");
        return kPrecondition;
    }
    // A respond task whose RespondDone is queued.
    const uint64_t tRespond = parkTask("reset07.respond");
    HttpSrv::HttpEvent ev;
    ev.kind = HttpSrv::HttpEvent::Kind::RespondDone;
    ev.gen = currentHeapGeneration();
    ev.token = tRespond;
    HttpSrv::postHttpEvent(std::move(ev));
    const int injected = s.pendingAsync();

    resetHeap();
    HttpSrv::httpTablesSubscriptionsChanged();   // uses the tables, which empties them
    // Drains until the count is back at `base`, for at most 5 s, rather than once after a fixed sleep, because the
    // reactor thread may be slow. The Scheduler voids the old holds whatever the tables do, so the loop normally ends
    // without waiting, and the old ServerClosed may arrive after the check.
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    runDrainSources();
    while (s.pendingAsync() != base && std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
        runDrainSources();
    }

    const int after = s.pendingAsync();
    std::printf("pendingAsync %d before, %d with a closing server and an in-flight respond, %d after the reset "
                "and a drain; respond token %s, close token %s\n",
                base, injected, after, liveness(tRespond).c_str(), liveness(tClose).c_str());
    return after == base ? kCorrect : kDefect;
}

// ---- SocketEvents of an old generation ---------------------------------------------------------------------

/// Runs the socket-orphans scenario. Queues an OpDone and a failed Connected for two parked tokens, resets the heap,
/// drains the queue, which drops events of an old generation, and checks only that `pendingAsync` is back at its first
/// reading.
int scenarioReset08() {
    initCoreRuntime();
    auto& s = Scheduler::instance();
    ensureSocketTables();   // makes the event queue and sets its dispatchers
    const int base = s.pendingAsync();
    const uint64_t tOp = parkTask("reset08.opdone");
    {
        SocketEvent ev;   // as `UdpHandler` posts for a send that worked
        ev.kind = SocketEvent::Kind::OpDone;
        ev.gen = currentHeapGeneration();
        ev.token = tOp;
        postSocketEvent(std::move(ev));
    }
    const uint64_t tConn = parkTask("reset08.connected");
    {
        SocketEvent ev;   // a connect that failed before a cancel could win
        ev.kind = SocketEvent::Kind::Connected;
        ev.gen = currentHeapGeneration();
        ev.token = tConn;
        ev.failed = true;
        ev.code = "ECONNREFUSED";
        ev.message = "connect ECONNREFUSED";
        postSocketEvent(std::move(ev));
    }
    const int injected = s.pendingAsync();

    resetHeap();
    socketEventsDrain();

    const int after = s.pendingAsync();
    std::printf("pendingAsync %d before, %d with an OpDone and a Connected in flight, %d after the reset and a "
                "drain; OpDone token %s, Connected token %s\n",
                base, injected, after, liveness(tOp).c_str(), liveness(tConn).c_str());
    return after == base ? kCorrect : kDefect;
}

// ---- WsTables holds ---------------------------------------------------------------------------------------

/// Runs the websocket-tables scenario. Puts an open WebSocket with a close hold and a `closed` waiter, and a dial that
/// was never started, into the tables by hand, and queues an OpDone. Then resets the heap, empties the tables by using
/// them, drains the queue, and checks only that `pendingAsync` is back at its first reading.
int scenarioReset09() {
    initCoreRuntime();
    auto& s = Scheduler::instance();
    ensureWsTables();
    const int base = s.pendingAsync();
    const HoldToken closeHold = s.acquireHold(HoldKind::Item, "reset09.close");
    const uint64_t waiter = parkTask("reset09.waiter");
    {
        WsEntry& e = wsTables().sockets[1];
        e.closed = false;
        e.core = nullptr;   // so there is nothing for the reset to abort
        e.closeHold = closeHold;
        e.closedWaiters.push_back(waiter);
    }
    const uint64_t dialToken = parkTask("reset09.dial");
    wsTables().pendingDials[dialToken] = std::make_shared<DialJob>(DialSpec{});   // never started, so the cancel wins
    const uint64_t opToken = parkTask("reset09.opdone");
    {
        WsEvent ev;   // the OpDone of a finished close or reject
        ev.kind = WsEvent::Kind::OpDone;
        ev.gen = currentHeapGeneration();
        ev.token = opToken;
        ev.wsId = 1;
        postWsEvent(std::move(ev));
    }
    const int injected = s.pendingAsync();

    resetHeap();
    (void)wsTables();   // the first use in the new generation, which empties the tables
    wsEventsDrain();    // drops the OpDone, which is of the old generation

    const int after = s.pendingAsync();
    std::printf("pendingAsync %d before, %d with a close hold, a closed waiter, a pending dial and an in-flight "
                "OpDone, %d after the reset; close hold %s, waiter %s, dial %s, OpDone %s\n",
                base, injected, after, liveness(closeHold).c_str(), liveness(waiter).c_str(),
                liveness(dialToken).c_str(), liveness(opToken).c_str());
    return after == base ? kCorrect : kDefect;
}

// ---- WsManager subscription holds -------------------------------------------------------------------------

/// Builds a list of one `WebSocket` subscription: `OnClose` of WebSocket `wsId` with a do-nothing tagger. The result is
/// not rooted.
HPointer onCloseSubs(int64_t wsId) {
    HPointer tagger = alloc::listNil(), sub = alloc::listNil();
    Elm::StackRootGuard g(&tagger, &sub);
    tagger = anyClosure();
    std::vector<Unboxable> fields{alloc::unboxedInt(wsId), alloc::boxed(tagger)};
    sub = alloc::custom(WsManager::CTOR_ON_CLOSE, fields, WsManager::SUB_MASK);
    return alloc::cons(alloc::boxed(sub), alloc::listNil(), true);
}

/// Runs the websocket-manager scenario. Subscribes to the close of an open WebSocket put into the tables by hand,
/// resets the heap, calls `onEffects` with no subscriptions, and checks only that `pendingAsync` is back at its first
/// reading.
int scenarioReset10() {
    initCoreRuntime();
    auto& s = Scheduler::instance();
    ensureWsTables();
    (void)Eco_System_registerManager_WebSocket();
    {
        WsEntry& e = wsTables().sockets[1];   // an open WebSocket with no readable, so no reader is attached
        e.closed = false;
        e.readableId = 0;
    }
    const int base = s.pendingAsync();
    if (!callOnEffects("WebSocket", onCloseSubs(1))) {
        std::printf("no WebSocket manager (ECO_TEST_HOOKS?)\n");
        return kPrecondition;
    }
    const int subscribed = s.pendingAsync();
    if (subscribed != base + 1) {
        std::printf("precondition: the OnClose subscription took %d holds, not 1\n", subscribed - base);
        return kPrecondition;
    }

    resetHeap();
    (void)Eco_System_registerManager_WebSocket();         // the manager closures of the new heap
    (void)callOnEffects("WebSocket", alloc::listNil());   // no subscriptions in the new heap

    const int after = s.pendingAsync();
    std::printf("pendingAsync %d before, %d with an OnClose subscription, %d after the reset and an empty "
                "onEffects\n",
                base, subscribed, after);
    return after == base ? kCorrect : kDefect;
}

// ---- The System manager's SIGINT listener ------------------------------------------------------------------

/// Raises `signo` on this thread, waits up to 5 s for the signal service to queue it, and then runs the signal drain
/// either way. Does not return if the signal has its default action and that ends the process.
void raiseAndDrainSignal(int signo) {
    (void)::raise(signo);
    auto& svc = SignalService::instance();
    auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (!svc.hasReady() && std::chrono::steady_clock::now() < deadline)
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    signalDrain();
}

/// Runs the sigint-listener scenario. Subscribes to SIGINT, resets the heap, and raises SIGINT twice.
///
/// The correct outcome is that the process dies of the signal. The first SIGINT may only reach the old listener, whose
/// delivery uses the manager and so makes it remove the listener; the second then has its default action. Returning
/// `kDefect` means that the process survived both.
int scenarioReset11() {
    initCoreRuntime();
    ::signal(SIGINT, SIG_DFL);   // whatever this process inherited
    (void)Eco_System_registerManager_System();
    HPointer subs = alloc::listNil(), msg = alloc::listNil(), sub = alloc::listNil();
    {
        Elm::StackRootGuard g({&subs, &msg, &sub});
        msg = alloc::allocInt(7);
        std::vector<Unboxable> fields{alloc::boxed(msg)};
        sub = alloc::custom(SystemManager::CTOR_ON_SIGNAL_INTERRUPT, fields, 0);
        subs = alloc::cons(alloc::boxed(sub), alloc::listNil(), true);
        if (!callOnEffects("System", subs)) {
            std::printf("no System manager (ECO_TEST_HOOKS?)\n");
            return kPrecondition;
        }
    }
    if (SignalService::instance().listenerCount(SIGINT) != 1) {
        std::printf("precondition: onSignalInterrupt added %d SIGINT listeners, not 1\n",
                    static_cast<int>(SignalService::instance().listenerCount(SIGINT)));
        return kPrecondition;
    }
    std::fflush(stdout);

    resetHeap();   // ends the subscription without telling the signal service
    raiseAndDrainSignal(SIGINT);
    raiseAndDrainSignal(SIGINT);

    std::printf("survived two SIGINTs after the reset (SIGINT listeners: %d): the default action was not "
                "restored\n",
                static_cast<int>(SignalService::instance().listenerCount(SIGINT)));
    return kDefect;
}

/// Runs the sigint-listener scenario in a child process and records a failure unless the child died of SIGINT. A pass
/// adds nothing to the count of checks.
void testReset11() {
    const char* name = "heap-reset/sigint-listener";
    std::printf("%s\n", name);
    auto r = ChildScenario::runChildScenario(name, {}, 30000);
    std::string out = r.out;
    while (!out.empty() && out.back() == '\n') out.pop_back();
    if (r.signaled && r.signal == SIGINT) {
        // The correct outcome, for which there is nothing to report.
    } else if (r.exited && r.exitCode == kDefect) {
        CHECK_MSG(false, "RESET-11: " + out);
    } else {
        CHECK_MSG(false, std::string(name) + ": " + r.describe() + "; out: " + out + "; err: " + r.err);
    }
}

}  // namespace

void runHeapResetTests() {
    reportScenario("RESET-04", "heap-reset/filesystem-handles");
    reportScenario("RESET-05", "heap-reset/watch");
    reportScenario("RESET-06", "heap-reset/socket-tables");
    reportScenario("RESET-07", "heap-reset/http-tables");
    reportScenario("RESET-08", "heap-reset/socket-orphans");
    reportScenario("RESET-09", "heap-reset/websocket-tables");
    reportScenario("RESET-10", "heap-reset/websocket-manager");
    testReset11();
}

void registerHeapResetScenarios() {
    ChildScenario::add("heap-reset/filesystem-handles", scenarioReset04);
    ChildScenario::add("heap-reset/watch", scenarioReset05);
    ChildScenario::add("heap-reset/socket-tables", scenarioReset06);
    ChildScenario::add("heap-reset/http-tables", scenarioReset07);
    ChildScenario::add("heap-reset/socket-orphans", scenarioReset08);
    ChildScenario::add("heap-reset/websocket-tables", scenarioReset09);
    ChildScenario::add("heap-reset/websocket-manager", scenarioReset10);
    ChildScenario::add("heap-reset/sigint-listener", scenarioReset11);
}
