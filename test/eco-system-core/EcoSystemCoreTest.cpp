// The services under eco/system (threads, event loop, streams, HTTP and WebSocket codecs) are C++ that an Elm program
// reaches only through several layers. An end-to-end test that fails says little about which layer is at fault, and
// many of the faults that matter, such as an event delivered for a closed descriptor, are hard to provoke from Elm at
// all. These tests drive the services directly, without an Elm program. The file also holds `main` for the whole
// `eco-system-core-test` binary, whose other sources are described in EcoSystemCoreTest.hpp.
//
// The main thread plays the eco thread, the one that owns the Elm heap and runs the Scheduler: `initCoreRuntime`
// gives it both. The Scheduler's event loop never runs. A test instead takes results out of a service's queue itself,
// or calls the drain that the event loop would have called. Where a service expects an Elm function, it gets a
// closure over a C++ function. The stream tests allocate Elm values, and two of them run a minor collection. The
// event loop for sockets, the `IoReactor`, does run, on its own thread, and `onReactor` is how a test runs code
// there. HTTP servers listen on real loopback sockets.
//
// The services are singletons whose queues outlive a test, so the tests run in the fixed order that `main` gives, and
// a result one of them leaves behind may be seen by a later one. A failed check is counted and printed, and the test
// goes on (CoreCheck.hpp).
//
// What the tests establish:
//
//   * `testErrnoNames`: the names of six errno values, and "UNKNOWN" for two numbers that are none.
//   * `testPoolResult`, `testPool1000`, `testPoolExceptionAndCancel`: a job result moves its value and is empty
//     afterwards; 1000 jobs each give one correct result; an exception becomes a `PoolException`; a queued job can be
//     cancelled and a running one cannot.
//   * `testFdChannel...`, `testChannelDrainDispatch`: reads, writes, end of input and close over a pipe; `shutdown`
//     ends a blocked read; stderr is not closed; the drain hands a result to the registered dispatch.
//   * `testSignalService...`: subscription counts, listeners and their order, chaining to the previous disposition
//     and restoring it, and refusal in embed mode.
//   * `testGuardsAndHelpers`, `testRegistry`: the failure Tasks that kernels build, the kill handle, and the ids of a
//     `Registry`.
//   * `testHttpServerWireFormat`: which headers and body `serializeH1` writes, and what `headersAskClose` accepts.
//   * `testSocketUtil`: descriptor flags, address conversions and resolver error codes.
//   * `testReactor...`: IO, idleness, many handlers, commands submitted by racing threads, keys that are out of date,
//     timers, `closeAll` and `quiesce`.
//   * `testMappedSource`, `testMappedReaderAttach`, `testMappedSink`: streams whose chunks a closure converts.
//   * `testConnProtocolHandoff`, `testConnMultiTimer`, `testListenerCallbackMode`: changing the protocol of a
//     connection without losing bytes, several deadlines on one connection, and the limit on open connections.
//   * `testHttp1...`: pipelining, limits, malformed requests, upgrades, timeouts and server close over HTTP/1.x.
//   * `testHttp2Protocol`: settings, request mapping, the server's own answers, resets, the stream limit and GOAWAY.
//   * `testWsFrameCodec`, `testWsDeflate`, `testWsHttpHeads`: WebSocket frames, compression and HTTP heads.
//   * `testChildScenarioHarness`: that a child scenario's exit status, output and crash are reported.
//
// Among what is not tested in this file: TLS and ALPN (HTTP/2 is served here over plain TCP); that an HTTP/1.x
// connection sends no body after the answer to a HEAD request, which is checked only for `serializeH1`; the response
// headers that reach an HTTP/2 client, other than `:status`; the end of a Task or of the program, since the event
// loop does not run; a `Registry` after a heap reset; and, except after a 408 answer, that an HTTP/1.x connection
// whose answer announces a close does close, since `readToEof` gives up after 5 seconds without saying so.
//
// The file needs POSIX, and in places Linux: it uses `SOCK_CLOEXEC`, `SOCK_NONBLOCK` and `MSG_NOSIGNAL` as they are,
// and expects a 108-byte Unix path field and a network interface named "lo". Several tests wait for a fixed time to
// see that nothing happens, and some bound how long a step takes, so a heavily loaded machine can make them fail, or
// make a wait too short to notice a fault.

#include "eco-system/Core/Core.hpp"
#include "eco-system/Core/AsyncSources.hpp"
#include "eco-system/Core/ByteChannel.hpp"
#include "eco-system/Core/FdChannel.hpp"
#include "eco-system/Core/IoReactor.hpp"
#include "eco-system/Core/Registry.hpp"
#include "eco-system/Core/SignalService.hpp"
#include "eco-system/Core/SocketUtil.hpp"
#include "eco-system/Core/SysWorkPool.hpp"
#include "eco-system/HttpServer/Http1.hpp"
#include "eco-system/HttpServer/Http2.hpp"
#include "eco-system/HttpServer/HttpServerService.hpp"
#include "eco-system/HttpServer/HttpTables.hpp"
#include "eco-system/Socket/Conn.hpp"
#include "eco-system/Socket/FaceProtocol.hpp"
#include "eco-system/Socket/Listener.hpp"
#include "eco-system/Stream/Stream.hpp"
#include "eco-system/Stream/StreamTable.hpp"
#include "eco-system/WebSocket/WsDeflate.hpp"
#include "eco-system/WebSocket/WsFrame.hpp"
#include "eco-system/WebSocket/WsHandshake.hpp"

#include "EcoSystemCoreTest.hpp"

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <condition_variable>
#include <csignal>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <random>
#include <set>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

#include <nghttp2/nghttp2.h>

#include <arpa/inet.h>
#include <fcntl.h>
#include <net/if.h>
#include <netdb.h>
#include <netinet/in.h>
#include <poll.h>
#include <signal.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>
#include "allocator/BoxPolicy.hpp"

#if ECO_FORBID_PRIMITIVE_BOXES
/// A variable whose initialization lets this process make heap boxes for Int, Float and Char, which `BoxPolicy.hpp`
/// makes a fatal error by default. An area file boxes an Int on purpose. The value itself is not used.
static const bool g_unitTestPermitsBoxes = (eco_primitive_boxes_permitted = true);
#endif

using namespace Eco::System;

namespace {

using CoreTest::g_checks;
using CoreTest::g_failures;

/// The clock for every wait and measured time in this file. It does not jump when the system time is changed.
using Clock = std::chrono::steady_clock;

/// Collects items from `pop` until there are `n` of them or `timeoutMs` has passed, and returns those it got, which
/// may be fewer. `pop(T&)` must fill in its argument and return true, or return false when it has nothing. It is
/// called about once a millisecond while it has nothing, and not at all if `n` is 0.
template <typename T, typename Pop>
std::vector<T> popN(size_t n, int timeoutMs, Pop pop) {
    std::vector<T> out;
    auto deadline = Clock::now() + std::chrono::milliseconds(timeoutMs);
    while (out.size() < n && Clock::now() < deadline) {
        T item;
        if (pop(item)) {
            out.push_back(std::move(item));
        } else {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
    }
    return out;
}

/// Returns up to `n` results from the channel-results queue, waiting at most `timeoutMs` for them, as `popN` does.
std::vector<ChannelResult> popChannel(size_t n, int timeoutMs = 5000) {
    return popN<ChannelResult>(n, timeoutMs,
                               [](ChannelResult& r) { return tryPopChannelResult(r); });
}

// ---------------------------------------------------------------------------

/// Checks `errnoName` for six errno values, and that two numbers that are not errno values give "UNKNOWN".
void testErrnoNames() {
    std::printf("errno names\n");
    CHECK(std::string(errnoName(ENOENT)) == "ENOENT");
    CHECK(std::string(errnoName(EACCES)) == "EACCES");
    CHECK(std::string(errnoName(EEXIST)) == "EEXIST");
    CHECK(std::string(errnoName(EAGAIN)) == "EAGAIN");
    CHECK(std::string(errnoName(ENOTSUP)) == "ENOTSUP");
    CHECK(std::string(errnoName(EPIPE)) == "EPIPE");
    CHECK(std::string(errnoName(123456)) == "UNKNOWN");
    CHECK(std::string(errnoName(-1)) == "UNKNOWN");
}

// ---------------------------------------------------------------------------

/// A job result small enough for a `PoolResult` to hold without a separate allocation.
struct SquareRes {
    uint64_t token;
    uint64_t square;
};

/// A job result too big for the buffer inside a `PoolResult`, which must then allocate it separately.
struct BigRes {
    std::string text;
    char pad[200];
};

/// Stands in for a job's completion. These tests take results from the pool themselves, so nothing calls it. Its
/// address is compared, to see that the pool passes it on.
HPointer unusedComplete(PoolResult&) { return alloc::unit(); }

/// Checks that a `PoolResult` knows the type it holds, that moving it hands over the value and leaves the source
/// empty, for a value held inline and for one held separately, and that `reset` empties it.
void testPoolResult() {
    std::printf("PoolResult\n");
    PoolResult a = PoolResult::of(SquareRes{3, 9});
    CHECK(!a.empty());
    CHECK(a.holds<SquareRes>());
    CHECK(!a.holds<BigRes>());
    PoolResult b = std::move(a);
    CHECK(a.empty());
    CHECK(b.as<SquareRes>().square == 9);

    BigRes big;
    big.text = std::string(1000, 'x');
    PoolResult c = PoolResult::of(std::move(big));    // held in a separate allocation
    PoolResult d;
    d = std::move(c);
    CHECK(c.empty());
    CHECK(d.as<BigRes>().text.size() == 1000);

    PoolResult e = PoolResult::of(std::string("inline string"));   // held inline
    PoolResult f = std::move(e);
    CHECK(f.as<std::string>() == "inline string");
    f.reset();
    CHECK(f.empty());
}

/// Checks that 1000 jobs give 1000 results, one for each token, each with the value its own job computed and the
/// completion it was submitted with, and that the pool has between one and four threads. The order of the results is
/// not checked.
void testPool1000() {
    std::printf("SysWorkPool: 1000 jobs\n");
    auto& pool = SysWorkPool::instance();
    CHECK(pool.threadCount() >= 1 && pool.threadCount() <= 4);
    const uint64_t base = 1'000'000;
    for (uint64_t i = 0; i < 1000; ++i) {
        uint64_t token = base + i;
        pool.submit(token,
                    [token]() -> PoolResult {
                        return PoolResult::of(SquareRes{token, token * token});
                    },
                    &unusedComplete);
    }
    auto items = popN<SysWorkPool::Item>(1000, 10000, [&](SysWorkPool::Item& it) {
        return pool.tryPop(it);
    });
    CHECK(items.size() == 1000);
    std::set<uint64_t> seen;
    bool allOk = true;
    for (auto& it : items) {
        auto& r = it.result.as<SquareRes>();
        if (r.token != it.token || r.square != it.token * it.token) allOk = false;
        if (it.complete != &unusedComplete) allOk = false;
        seen.insert(it.token);
    }
    CHECK(allOk);
    CHECK(seen.size() == 1000);
    CHECK(!pool.hasReady());
}

/// Checks that a job that throws gives a `PoolException` with the exception's message, under the job's token and error
/// shape, and that `cancel` removes a job that is still queued, once, but not one that is running.
///
/// To keep a job queued, the test first blocks every worker with a job of its own.
void testPoolExceptionAndCancel() {
    std::printf("SysWorkPool: exceptions and cancel\n");
    auto& pool = SysWorkPool::instance();

    pool.submit(7, []() -> PoolResult { throw std::runtime_error("boom"); },
                &unusedComplete, ErrShape::SErr);
    auto items = popN<SysWorkPool::Item>(1, 5000, [&](SysWorkPool::Item& it) {
        return pool.tryPop(it);
    });
    CHECK(items.size() == 1);
    if (items.size() == 1) {
        CHECK(items[0].token == 7);
        CHECK(items[0].shape == ErrShape::SErr);
        CHECK(items[0].result.holds<PoolException>());
        CHECK(items[0].result.as<PoolException>().what == "boom");
    }

    // Occupy every worker, then queue one more job and cancel it.
    std::mutex m;
    std::condition_variable cv;
    bool release = false;
    std::atomic<size_t> started{0};
    size_t n = pool.threadCount();
    for (size_t i = 0; i < n; ++i) {
        pool.submit(100 + i, [&]() -> PoolResult {
            started.fetch_add(1);
            std::unique_lock<std::mutex> lk(m);
            cv.wait(lk, [&] { return release; });
            return PoolResult::of(SquareRes{0, 0});
        }, &unusedComplete);
    }
    auto deadline = Clock::now() + std::chrono::seconds(5);
    while (started.load() < n && Clock::now() < deadline)
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    CHECK(started.load() == n);

    pool.submit(999, []() -> PoolResult { return PoolResult::of(SquareRes{999, 1}); },
                &unusedComplete);
    CHECK(SysWorkPool::cancel(999) == true);    // queued: removed, never produces a result
    CHECK(SysWorkPool::cancel(999) == false);   // already gone
    CHECK(SysWorkPool::cancel(100) == false);   // running: not cancellable
    {
        std::lock_guard<std::mutex> lk(m);
        release = true;
    }
    cv.notify_all();
    auto blocked = popN<SysWorkPool::Item>(n, 5000, [&](SysWorkPool::Item& it) {
        return pool.tryPop(it);
    });
    CHECK(blocked.size() == n);
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    SysWorkPool::Item extra;
    CHECK(!pool.tryPop(extra));   // the cancelled job produced nothing
}

// ---------------------------------------------------------------------------

/// Checks two `FdChannel`s at the ends of one pipe: a short write and read, 1 MiB in pieces, the end of input after the
/// writer closes, ECANCELED for a write requested after the close, and the answer to closing the reader.
///
/// It also checks that both ends of the pipe are close-on-exec, and that the descriptor of the read end is closed 20 ms
/// after its channel has gone. The write end is not checked for that.
void testFdChannelPipe() {
    std::printf("FdChannel: pipe read/write/close\n");
    int p[2];
    CHECK(makeCloexecPipe(p, false) == 0);
    CHECK((::fcntl(p[0], F_GETFD) & FD_CLOEXEC) != 0);
    CHECK((::fcntl(p[1], F_GETFD) & FD_CLOEXEC) != 0);

    auto* r = new FdChannel(p[0]);
    auto* w = new FdChannel(p[1]);
    CHECK(r->id() != w->id());

    w->requestWrite(11, "hello");
    r->requestRead(12, 100);
    auto res = popChannel(2);
    CHECK(res.size() == 2);
    std::map<uint64_t, ChannelResult> byToken;
    for (auto& x : res) byToken[x.token] = x;
    CHECK(byToken[11].op == ChannelResult::Op::Write);
    CHECK(byToken[11].err == 0 && byToken[11].written == 5);
    CHECK(byToken[11].channelId == w->id());
    CHECK(byToken[12].op == ChannelResult::Op::Read);
    CHECK(byToken[12].err == 0 && byToken[12].bytes == "hello" && !byToken[12].eof);
    CHECK(byToken[12].channelId == r->id());

    // More than a pipe holds by default, so the one write can finish only while reads make room for it.
    std::string big(1 << 20, '\0');
    for (size_t i = 0; i < big.size(); ++i) big[i] = static_cast<char>('a' + i % 26);
    w->requestWrite(20, big);
    std::string got;
    bool writeDone = false;
    uint64_t readTok = 1000;
    r->requestRead(readTok++, 65536);
    auto deadline = Clock::now() + std::chrono::seconds(10);
    while ((got.size() < big.size() || !writeDone) && Clock::now() < deadline) {
        ChannelResult x;
        if (!tryPopChannelResult(x)) {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
            continue;
        }
        if (x.op == ChannelResult::Op::Write) {
            CHECK(x.token == 20 && x.err == 0 && x.written == big.size());
            writeDone = true;
        } else if (x.op == ChannelResult::Op::Read) {
            CHECK(x.err == 0 && !x.eof);
            got += x.bytes;
            if (got.size() < big.size()) r->requestRead(readTok++, 65536);
        }
    }
    CHECK(writeDone);
    CHECK(got == big);

    w->close(30);
    auto closed = popChannel(1);
    CHECK(closed.size() == 1 && closed[0].op == ChannelResult::Op::Close &&
          closed[0].token == 30 && closed[0].err == 0);
    r->requestRead(31, 10);
    auto eof = popChannel(1);
    CHECK(eof.size() == 1 && eof[0].token == 31 && eof[0].eof && eof[0].err == 0);

    w->requestWrite(32, "late");
    auto late = popChannel(1);
    CHECK(late.size() == 1 && late[0].token == 32 && late[0].err == ECANCELED);

    delete w;
    r->close(33);
    auto rc = popChannel(1);
    CHECK(rc.size() == 1 && rc[0].token == 33 && rc[0].op == ChannelResult::Op::Close);
    delete r;
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    CHECK(::fcntl(p[0], F_GETFD) == -1 && errno == EBADF);
}

/// Checks that `shutdown` answers two reads that wait on an empty pipe with ECANCELED, in under a second, and that no
/// result came before it. A second `shutdown` is made, but nothing after it is checked.
void testFdChannelShutdownWakes() {
    std::printf("FdChannel: shutdown wakes a blocked read\n");
    int p[2];
    CHECK(makeCloexecPipe(p, false) == 0);
    auto* r = new FdChannel(p[0]);
    r->requestRead(40, 10);   // nothing is ever written, so the channel thread waits
    r->requestRead(41, 10);
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    ChannelResult none;
    CHECK(!tryPopChannelResult(none));
    auto t0 = Clock::now();
    r->shutdown();
    auto res = popChannel(2, 2000);
    auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - t0).count();
    CHECK(res.size() == 2);
    for (auto& x : res) CHECK(x.err == ECANCELED && (x.token == 40 || x.token == 41));
    CHECK(ms < 1000);
    r->shutdown();   // a second call must be harmless
    delete r;
    ::close(p[1]);
}

/// Checks that closing a channel over descriptor 2 succeeds and leaves the descriptor open with the same flags.
/// Descriptors 0 and 1 are not tried, despite the name.
void testFdChannelStdioNeverClosed() {
    std::printf("FdChannel: fds 0-2 are never closed\n");
    int before = ::fcntl(2, F_GETFD);
    auto* ch = new FdChannel(2);
    ch->close(50);
    auto res = popChannel(1);
    CHECK(res.size() == 1 && res[0].token == 50 && res[0].err == 0);
    delete ch;
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    CHECK(::fcntl(2, F_GETFD) == before);
    CHECK(before != -1);
}

/// The results that `recordDispatch` has been given, in order. Main thread only.
std::vector<ChannelResult> g_dispatched;
/// A channel dispatch that keeps a copy of each result in `g_dispatched`.
void recordDispatch(ChannelResult& r) { g_dispatched.push_back(r); }

/// Checks that running the drain sources hands the result of a write to the function set with `setChannelDispatch`.
///
/// It leaves no dispatch set and empties the results queue, so that the tests that pop results by hand find none of
/// its.
void testChannelDrainDispatch() {
    std::printf("ChannelDrain: dispatch callback\n");
    int p[2];
    CHECK(makeCloexecPipe(p, false) == 0);
    auto* w = new FdChannel(p[1]);
    setChannelDispatch(&recordDispatch);
    w->requestWrite(60, "abc");
    auto deadline = Clock::now() + std::chrono::seconds(5);
    while (!channelResultsReady() && Clock::now() < deadline)
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    runDrainSources();   // what the event loop would call
    CHECK(g_dispatched.size() == 1 && g_dispatched[0].token == 60 &&
          g_dispatched[0].written == 3);
    setChannelDispatch(nullptr);
    w->shutdown();
    delete w;
    ::close(p[0]);
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    ChannelResult stray;
    while (tryPopChannelResult(stray)) {}
}

// ---------------------------------------------------------------------------

/// Returns the handler now installed for `signo`, which may be `SIG_DFL` or `SIG_IGN`.
void (*currentHandler(int signo))(int) {
    struct sigaction sa {};
    ::sigaction(signo, nullptr, &sa);
    return sa.sa_handler;
}

/// The signals that `recordSignal` has been called with, in order. Main thread only.
std::vector<int> g_signals;
/// A signal listener that adds the signal to `g_signals`.
void recordSignal(int signo, void*) { g_signals.push_back(signo); }

/// Waits until the signal queue is not empty, for at most 5 seconds. Reports nothing if the time runs out.
void waitSignalReady() {
    auto& svc = SignalService::instance();
    auto deadline = Clock::now() + std::chrono::seconds(5);
    while (!svc.hasReady() && Clock::now() < deadline)
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
}

/// Raises `signo` on this thread, waits until a signal has been queued, and runs the signal drain once, which calls the
/// listeners. If no signal arrives in time the drain still runs, and it is left to the caller's checks to notice.
void raiseAndDrain(int signo) {
    CHECK(::raise(signo) == 0);
    waitSignalReady();
    signalDrain();
}

/// Checks subscriptions to SIGUSR1: the count, the installed handler and its `SA_RESTART` flag, a raised signal
/// arriving in the queue, one listener called by the drain, and the default disposition back after the last
/// `unsubscribe`.
///
/// It also checks that giving back too much, or removing a listener twice, changes no count, that a signal without a
/// listener is dropped, and that SIGKILL and signal 0 are refused.
void testSignalService() {
    std::printf("SignalService: SIGUSR1\n");
    auto& svc = SignalService::instance();
    CHECK(currentHandler(SIGUSR1) == SIG_DFL);
    CHECK(svc.subscribe(SIGUSR1));
    CHECK(svc.subscribers(SIGUSR1) == 1);
    CHECK(currentHandler(SIGUSR1) != SIG_DFL);
    {
        struct sigaction sa {};
        ::sigaction(SIGUSR1, nullptr, &sa);
        CHECK((sa.sa_flags & SA_RESTART) != 0);
    }
    CHECK(svc.subscribe(SIGUSR1));   // second subscription: same handler
    CHECK(svc.subscribers(SIGUSR1) == 2);

    CHECK(::raise(SIGUSR1) == 0);
    auto got = popN<int>(1, 5000, [&](int& s) { return svc.tryPop(s); });
    CHECK(got.size() == 1 && got[0] == SIGUSR1);

    // The listener takes a third subscription.
    auto lid = svc.addListener(SIGUSR1, &recordSignal, nullptr);
    CHECK(lid != 0);
    CHECK(svc.subscribers(SIGUSR1) == 3);
    CHECK(svc.listenerCount(SIGUSR1) == 1);
    raiseAndDrain(SIGUSR1);
    CHECK(g_signals.size() == 1 && g_signals[0] == SIGUSR1);
    svc.removeListener(lid);
    CHECK(svc.subscribers(SIGUSR1) == 2);
    CHECK(svc.listenerCount(SIGUSR1) == 0);
    svc.removeListener(lid);   // unknown id: ignored
    CHECK(svc.subscribers(SIGUSR1) == 2);
    raiseAndDrain(SIGUSR1);    // no listener is left to call
    CHECK(g_signals.size() == 1);

    svc.unsubscribe(SIGUSR1);
    CHECK(svc.subscribers(SIGUSR1) == 1);
    CHECK(currentHandler(SIGUSR1) != SIG_DFL);   // still subscribed once
    svc.unsubscribe(SIGUSR1);
    CHECK(svc.subscribers(SIGUSR1) == 0);
    CHECK(currentHandler(SIGUSR1) == SIG_DFL);   // previous disposition restored
    svc.unsubscribe(SIGUSR1);                    // unmatched: ignored
    CHECK(svc.subscribers(SIGUSR1) == 0);

    CHECK(!svc.subscribe(SIGKILL));
    CHECK(!svc.subscribe(0));
}

/// What the listeners below were called with, in order: a letter for the listener, the text at its `ctx` if it has
/// one, and the signal number.
struct ListenerLog {
    std::vector<std::string> events;
};
/// The log that the listeners below write to. Main thread only.
ListenerLog g_llog;
/// The id of `listenerRemover`, which it removes. 0 until it is added.
SignalService::ListenerId g_selfRemoving = 0;
/// The id of the listener added after `listenerRemover`, which it removes too. 0 until it is added.
SignalService::ListenerId g_victim = 0;

/// Logs a call as "A". `ctx` is null or a C string, which is logged as well.
void listenerA(int signo, void* ctx) {
    g_llog.events.push_back(std::string("A") + (ctx ? static_cast<const char*>(ctx) : "") +
                            std::to_string(signo));
}
/// Logs a call as "B".
void listenerB(int signo, void*) { g_llog.events.push_back("B" + std::to_string(signo)); }
/// Logs a call as "R", then removes itself and the listener `g_victim`.
void listenerRemover(int signo, void*) {
    g_llog.events.push_back("R" + std::to_string(signo));
    SignalService::instance().removeListener(g_selfRemoving);
    SignalService::instance().removeListener(g_victim);
}

/// Checks which listeners are called, and in what order: those of the signal raised, in the order they were added,
/// and none of another signal's.
///
/// It also checks that a null function and SIGKILL are refused, that a listener may remove itself and a later one
/// while it runs, in which case the later one is not called, and that both signals are at their default disposition
/// once every listener is removed.
void testSignalServiceListeners() {
    std::printf("SignalService: per-signal, multi-listener dispatch\n");
    auto& svc = SignalService::instance();
    static const char tag[] = "x";
    auto a1 = svc.addListener(SIGUSR1, &listenerA, const_cast<char*>(tag));
    auto b1 = svc.addListener(SIGUSR1, &listenerB, nullptr);
    auto a2 = svc.addListener(SIGUSR2, &listenerA, nullptr);
    CHECK(a1 != 0 && b1 != 0 && a2 != 0 && a1 != b1 && b1 != a2);
    CHECK(svc.listenerCount(SIGUSR1) == 2 && svc.listenerCount(SIGUSR2) == 1);
    CHECK(svc.subscribers(SIGUSR1) == 2 && svc.subscribers(SIGUSR2) == 1);
    CHECK(!svc.addListener(SIGUSR1, nullptr, nullptr));   // no function: rejected
    CHECK(!svc.addListener(SIGKILL, &listenerB, nullptr));

    g_llog.events.clear();
    raiseAndDrain(SIGUSR1);
    CHECK(g_llog.events.size() == 2);
    if (g_llog.events.size() == 2) {
        CHECK(g_llog.events[0] == "Ax" + std::to_string(SIGUSR1));
        CHECK(g_llog.events[1] == "B" + std::to_string(SIGUSR1));
    }
    g_llog.events.clear();
    raiseAndDrain(SIGUSR2);
    CHECK(g_llog.events.size() == 1 && g_llog.events[0] == "A" + std::to_string(SIGUSR2));

    // `dispatch` is what the drain calls for each queued signal. It needs no signal to be raised.
    g_llog.events.clear();
    svc.dispatch(SIGUSR2);
    CHECK(g_llog.events.size() == 1);

    g_selfRemoving = svc.addListener(SIGUSR1, &listenerRemover, nullptr);
    g_victim = svc.addListener(SIGUSR1, &listenerB, nullptr);
    CHECK(svc.listenerCount(SIGUSR1) == 4);
    g_llog.events.clear();
    svc.dispatch(SIGUSR1);
    CHECK(g_llog.events.size() == 3);   // A, B, R: the victim, also a B, is not called
    if (g_llog.events.size() == 3) CHECK(g_llog.events[2] == "R" + std::to_string(SIGUSR1));
    CHECK(svc.listenerCount(SIGUSR1) == 2);
    CHECK(svc.subscribers(SIGUSR1) == 2);

    svc.removeListener(a1);
    svc.removeListener(b1);
    svc.removeListener(a2);
    CHECK(svc.listenerCount(SIGUSR1) == 0 && svc.listenerCount(SIGUSR2) == 0);
    CHECK(svc.subscribers(SIGUSR1) == 0 && svc.subscribers(SIGUSR2) == 0);
    CHECK(currentHandler(SIGUSR1) == SIG_DFL);
    CHECK(currentHandler(SIGUSR2) == SIG_DFL);
}

/// How often `prevHandler` has run.
std::atomic<int> g_prevHandlerHits{0};
/// A signal handler that stands for one installed before the service took the signal over.
extern "C" void prevHandler(int) { g_prevHandlerHits.fetch_add(1); }

/// Checks `chainToPrevious` for a SIGUSR2 whose previous disposition was a handler, which runs once without the
/// signal being queued, and for one that was ignored. In both cases the service's handler is installed afterwards,
/// and removing the listener brings the previous disposition back.
///
/// A call without a subscription leaves the disposition alone. Chaining to the default action is not tried here,
/// because for SIGUSR2 it would end the process.
void testSignalServiceChainToPrevious() {
    std::printf("SignalService: chainToPrevious\n");
    auto& svc = SignalService::instance();

    struct sigaction mine {};
    mine.sa_handler = &prevHandler;
    sigemptyset(&mine.sa_mask);
    ::sigaction(SIGUSR2, &mine, nullptr);
    auto lid = svc.addListener(SIGUSR2, &listenerB, nullptr);
    CHECK(lid != 0);
    svc.chainToPrevious(SIGUSR2);
    CHECK(g_prevHandlerHits.load() == 1);
    CHECK(currentHandler(SIGUSR2) != &prevHandler);   // the service's handler
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    CHECK(!svc.hasReady());
    svc.removeListener(lid);
    CHECK(currentHandler(SIGUSR2) == &prevHandler);   // the previous one is back

    mine.sa_handler = SIG_IGN;
    ::sigaction(SIGUSR2, &mine, nullptr);
    lid = svc.addListener(SIGUSR2, &listenerB, nullptr);
    svc.chainToPrevious(SIGUSR2);
    CHECK(currentHandler(SIGUSR2) != SIG_IGN);
    svc.removeListener(lid);
    CHECK(currentHandler(SIGUSR2) == SIG_IGN);

    // Nobody is subscribed now.
    svc.chainToPrevious(SIGUSR2);
    CHECK(currentHandler(SIGUSR2) == SIG_IGN);

    mine.sa_handler = SIG_DFL;
    ::sigaction(SIGUSR2, &mine, nullptr);
}

/// Checks that `unsubscribe` brings back SIG_IGN when that was the disposition before `subscribe`. A handler function
/// is not used here, despite the name; `testSignalServiceChainToPrevious` covers one.
void testSignalServiceRestoresCustomHandler() {
    std::printf("SignalService: restores a previous custom handler\n");
    auto& svc = SignalService::instance();
    struct sigaction mine {};
    mine.sa_handler = SIG_IGN;
    sigemptyset(&mine.sa_mask);
    ::sigaction(SIGUSR2, &mine, nullptr);
    CHECK(svc.subscribe(SIGUSR2));
    CHECK(currentHandler(SIGUSR2) != SIG_IGN);
    svc.unsubscribe(SIGUSR2);
    CHECK(currentHandler(SIGUSR2) == SIG_IGN);
    mine.sa_handler = SIG_DFL;
    ::sigaction(SIGUSR2, &mine, nullptr);
}

/// Checks that in embed mode, where signals belong to the host program, `subscribe` and `addListener` are refused and
/// SIGUSR1 keeps its default disposition. It turns embed mode off again.
void testSignalServiceEmbedMode() {
    std::printf("SignalService: no-op in embed mode\n");
    auto& sched = Scheduler::instance();
    auto& svc = SignalService::instance();
    sched.setEmbedMode(true);
    CHECK(!svc.subscribe(SIGUSR1));
    CHECK(svc.subscribers(SIGUSR1) == 0);
    CHECK(currentHandler(SIGUSR1) == SIG_DFL);
    svc.unsubscribe(SIGUSR1);   // matches the refused `subscribe`
    CHECK(currentHandler(SIGUSR1) == SIG_DFL);
    CHECK(svc.addListener(SIGUSR1, &listenerB, nullptr) == 0);   // refused
    CHECK(svc.listenerCount(SIGUSR1) == 0);
    CHECK(currentHandler(SIGUSR1) == SIG_DFL);
    sched.setEmbedMode(false);
}

// ---------------------------------------------------------------------------
// Kernel body helpers, which allocate Elm values

/// The tokens `cancelYes` has been called with, in order. Main thread only.
std::vector<uint64_t> g_cancelled;
/// A `CancelFn` that records `token` and reports the work as cancelled, so that the kill handle releases the hold.
bool cancelYes(uint64_t token) { g_cancelled.push_back(token); return true; }

/// A kernel body that throws "disk on fire" inside a guard of shape `FErr`.
HPointer throwingBody(HPointer) {
    ECO_SYSTEM_BODY_GUARD(FErr,
        throw std::runtime_error("disk on fire");
    )
}

/// A kernel body that throws "bad stream" inside a guard of shape `SErr`.
HPointer throwingSErrBody(HPointer) {
    ECO_SYSTEM_BODY_GUARD(SErr,
        std::vector<int> v{1, 2, 3};   // a comma splits a macro's arguments, and must do no harm
        (void)v;
        throw std::runtime_error("bad stream");
    )
}

/// Returns the constructor of the Task `task`, such as `Task_Fail`.
uint16_t taskCtor(HPointer task) {
    auto* t = static_cast<Elm::Task*>(Allocator::instance().resolve(task));
    return static_cast<uint16_t>(t->ctor);
}

/// Checks the Tasks that the helpers of `Core.hpp` build: the failures of the `FErr` and `SErr` guards, `failErrno`,
/// `failRun` and `succeedBytes`. Then checks that calling a kill handle discards the parked resume closure, calls the
/// cancel function with the token, and releases the hold.
///
/// The `RunErr` and `Never` guards are not covered here.
void testGuardsAndHelpers() {
    std::printf("Core helpers: guards, failures, kill handle\n");

    HPointer t = throwingBody(alloc::unit());
    Elm::StackRootGuard g(&t);
    CHECK(taskCtor(t) == Elm::alloc::Task_Fail);
    {
        auto* task = static_cast<Elm::Task*>(Allocator::instance().resolve(t));
        Tuple2* tup = asTuple2(task->value.p);
        std::string code = toStdString(tup->a.p);
        std::string msg = toStdString(tup->b.p);
        CHECK(code == "EIO");
        CHECK(msg == "disk on fire");
    }

    HPointer s = throwingSErrBody(alloc::unit());
    Elm::StackRootGuard gs(&s);
    {
        auto* task = static_cast<Elm::Task*>(Allocator::instance().resolve(s));
        Tuple2* tup = asTuple2(task->value.p);
        CHECK(tup->a.i == 1);
        CHECK(toStdString(tup->b.p) == "bad stream");
    }

    HPointer fe = failErrno(ENOENT);
    Elm::StackRootGuard gf(&fe);
    {
        auto* task = static_cast<Elm::Task*>(Allocator::instance().resolve(fe));
        Tuple2* tup = asTuple2(task->value.p);
        CHECK(toStdString(tup->a.p) == "ENOENT");
        CHECK(!toStdString(tup->b.p).empty());
    }

    HPointer fr = failRun(2, "ENOENT", 3, "out", "");
    Elm::StackRootGuard gr(&fr);
    {
        auto* task = static_cast<Elm::Task*>(Allocator::instance().resolve(fr));
        Tuple3* outer = asTuple3(task->value.p);
        CHECK(outer->a.i == 2);
        CHECK(toStdString(outer->b.p) == "ENOENT");
        Tuple3* inner = asTuple3(outer->c.p);
        CHECK(inner->a.i == 3);
        CHECK(toStdBytes(inner->b.p) == "out");
        CHECK(alloc::isNil(inner->c.p));   // empty Bytes is the constant Nil
        CHECK(toStdBytes(inner->c.p).empty());
    }

    HPointer sb = succeedBytes(std::string("\x00\x01\x02", 3));
    Elm::StackRootGuard gb(&sb);
    {
        auto* task = static_cast<Elm::Task*>(Allocator::instance().resolve(sb));
        CHECK(taskCtor(sb) == Elm::alloc::Task_Succeed);
        CHECK(toStdBytes(task->value.p) == std::string("\x00\x01\x02", 3));
    }

    auto& sched = Scheduler::instance();
    // `parkResume` takes the hold, a token that keeps the program running, as an async kernel body would.
    int before = sched.pendingAsync();
    uint64_t token = sched.parkResume(alloc::unit(), HoldKind::Task, "test.killHandle");
    HPointer kh = makeKillHandle(token, &cancelYes);
    Elm::StackRootGuard gk(&kh);
    Scheduler::callClosure1(kh, alloc::unit());
    CHECK(g_cancelled.size() == 1 && g_cancelled[0] == token);
    CHECK(alloc::isNil(sched.takePendingResume(token)));
    CHECK(sched.pendingAsync() == before);   // `cancelYes` returned true, so the kill handle released it
}

/// A `Registry` entry with one heap word, `a`, which is 0 for none.
struct TestEntry {
    uint64_t a = 0;
    /// Gives `f` the entry's word.
    template <typename F> void forEachWord(F&& f) { f(a); }
};

/// Checks that a `Registry` gives two entries different ids, finds an entry by its id, and erases one without the
/// other. It tests neither a collection nor a heap reset, although the text it prints speaks of generations.
void testRegistry() {
    std::printf("Registry: ids and generation keying\n");
    static auto* reg = new Registry<TestEntry>("eco-system-core-test");
    int64_t id1 = reg->insert(TestEntry{enc(alloc::unit())});
    int64_t id2 = reg->insert(TestEntry{0});
    CHECK(id1 != id2);
    CHECK(reg->find(id1) != nullptr);
    CHECK(reg->size() == 2);
    CHECK(reg->erase(id2));
    CHECK(reg->find(id2) == nullptr);
    CHECK(reg->size() == 1);
}

} // namespace

// ---------------------------------------------------------------------------
// HTTP/1.1 responses as bytes. The `testHttp1...` tests further down cover the connections.
// ---------------------------------------------------------------------------

/// A short name for the HTTP server's namespace.
namespace HttpSrvT = Eco::System::HttpSrv;

/// Returns whether `sub` occurs in `s`.
bool contains(const std::string& s, const std::string& sub) {
    return s.find(sub) != std::string::npos;
}

/// Checks the bytes `serializeH1` writes for a response: the status line, the user's headers in order, and its own
/// Content-Length and Connection headers in place of the user's.
///
/// - A Transfer-Encoding, a header with a line break in its value and one with an empty name are left out. A Date
///   given by the user is kept, and one is added where there is none.
/// - A HEAD response has the length without the body. A 204 has neither, and a 304 has no length.
/// - Status 42 and four 1xx statuses become 500, and 299 is sent with the reason "unknown".
///
/// It also checks two reason phrases from `statusReason`, and that `headersAskClose` finds "close" as an item of a
/// Connection header in any case, and does not take "closed", or another header, for it.
void testHttpServerWireFormat() {
    std::printf("HttpServer: serializeH1 wire format\n");
    HttpSrvT::ResponseData r;
    r.status = 201;
    r.headers = {{"X-Multi", "a"}, {"X-Multi", "b"}, {"Content-Length", "999"},
                 {"connection", "keep-alive"}, {"Bad", "x\r\nInjected: 1"}, {"Date", "today"},
                 {"Transfer-Encoding", "chunked"}, {"", "empty name"}};
    r.body = "pong";
    HttpSrvT::H1Options close;
    std::string out = HttpSrvT::serializeH1(r, close);
    CHECK(out.rfind("HTTP/1.1 201 Created\r\n", 0) == 0);
    CHECK(contains(out, "\r\nX-Multi: a\r\nX-Multi: b\r\n"));
    CHECK(contains(out, "\r\nContent-Length: 4\r\n"));
    CHECK(!contains(out, "999"));
    CHECK(!contains(out, "keep-alive"));
    CHECK(!contains(out, "Injected"));
    CHECK(!contains(out, "chunked"));
    CHECK(!contains(out, "empty name"));
    CHECK(contains(out, "\r\nDate: today\r\n"));
    CHECK(contains(out, "\r\nConnection: close\r\n\r\npong"));
    CHECK(out.size() >= 4 && out.compare(out.size() - 4, 4, "pong") == 0);

    HttpSrvT::H1Options ka;
    ka.keepAlive = true;
    std::string kept = HttpSrvT::serializeH1(r, ka);
    CHECK(contains(kept, "\r\nConnection: keep-alive\r\n\r\npong"));
    CHECK(!contains(kept, "Connection: close"));

    HttpSrvT::H1Options head;
    head.isHead = true;
    std::string h = HttpSrvT::serializeH1(r, head);
    CHECK(contains(h, "\r\nContent-Length: 4\r\n"));
    CHECK(h.size() >= 4 && h.compare(h.size() - 4, 4, "\r\n\r\n") == 0);

    HttpSrvT::ResponseData nc;
    nc.status = 204;
    nc.body = "ignored";
    std::string noContent = HttpSrvT::serializeH1(nc, ka);
    CHECK(noContent.rfind("HTTP/1.1 204 No Content\r\n", 0) == 0);
    CHECK(!contains(noContent, "Content-Length"));
    CHECK(!contains(noContent, "ignored"));
    CHECK(contains(noContent, "\r\nDate: "));
    nc.status = 304;
    CHECK(!contains(HttpSrvT::serializeH1(nc, ka), "Content-Length"));

    HttpSrvT::ResponseData odd;
    odd.status = 42;   // below 200
    CHECK(HttpSrvT::serializeH1(odd, close).rfind("HTTP/1.1 500 Internal Server Error\r\n", 0) == 0);
    odd.status = 299;
    CHECK(HttpSrvT::serializeH1(odd, close).rfind("HTTP/1.1 299 unknown\r\n", 0) == 0);
    for (int64_t st : {100, 101, 103, 199}) {
        odd.status = st;
        std::string o = HttpSrvT::serializeH1(odd, close);
        CHECK(o.rfind("HTTP/1.1 500 Internal Server Error\r\n", 0) == 0);
        CHECK(contains(o, "\r\nContent-Length: 0\r\n"));
    }
    CHECK(std::string(HttpSrvT::statusReason(404)) == "Not Found");
    CHECK(std::string(HttpSrvT::statusReason(431)) == "Request Header Fields Too Large");

    CHECK(HttpSrvT::headersAskClose({{"Connection", "close"}}));
    CHECK(HttpSrvT::headersAskClose({{"x", "y"}, {"CONNECTION", " Keep-Alive ,  Close "}}));
    CHECK(!HttpSrvT::headersAskClose({{"Connection", "keep-alive"}, {"X-Close", "close"}}));
    CHECK(!HttpSrvT::headersAskClose({{"Connection", "closed"}}));
}

/// Connects a blocking TCP socket to `port` on 127.0.0.1 and returns it, or -1 on failure. The caller must close it.
int connectTo(int port) {
    int fd = ::socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return -1;
    struct sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    a.sin_port = htons(static_cast<uint16_t>(port));
    if (::connect(fd, reinterpret_cast<struct sockaddr*>(&a), sizeof(a)) < 0) {
        ::close(fd);
        return -1;
    }
    return fd;
}

/// Sends all of `s` on `fd`, blocking until the socket has taken it. On an error it returns with the rest unsent and
/// says nothing, so a test notices only by what the other side does.
void sendAll(int fd, const std::string& s) {
    size_t off = 0;
    while (off < s.size()) {
#if defined(MSG_NOSIGNAL)
        ssize_t n = ::send(fd, s.data() + off, s.size() - off, MSG_NOSIGNAL);
#else
        ssize_t n = ::send(fd, s.data() + off, s.size() - off, 0);
#endif
        if (n <= 0) return;
        off += static_cast<size_t>(n);
    }
}

/// Returns what arrives on `fd` until the end of input, an error, or 5 seconds have passed. The result does not say
/// which it was, so a check of the bytes alone passes also when the other side never ends the connection.
std::string readToEof(int fd) {
    std::string out;
    char buf[4096];
    auto deadline = Clock::now() + std::chrono::seconds(5);
    while (Clock::now() < deadline) {
        struct pollfd p{fd, POLLIN, 0};
        if (::poll(&p, 1, 100) <= 0) continue;
        ssize_t n = ::recv(fd, buf, sizeof(buf), 0);
        if (n <= 0) break;
        out.append(buf, static_cast<size_t>(n));
    }
    return out;
}

/// Returns what arrives on `fd` until it contains `needle`, the input ends or fails, or 5 seconds have passed. Bytes
/// that come with `needle` are included.
std::string readUntil(int fd, const std::string& needle) {
    std::string out;
    char buf[4096];
    auto deadline = Clock::now() + std::chrono::seconds(5);
    while (!contains(out, needle) && Clock::now() < deadline) {
        struct pollfd p{fd, POLLIN, 0};
        if (::poll(&p, 1, 100) <= 0) continue;
        ssize_t n = ::recv(fd, buf, sizeof(buf), 0);
        if (n <= 0) break;
        out.append(buf, static_cast<size_t>(n));
    }
    return out;
}


// ===========================================================================
// SocketUtil and IoReactor
// ===========================================================================

namespace {

/// Checks the helpers of `SocketUtil.hpp`, each group under its own heading below: the flags of created and accepted
/// sockets, IP addresses to and from text, IPv4 addresses mapped into IPv6, Unix paths, and the codes for resolver
/// errors.
///
/// The IPv6 socket is skipped if it cannot be created. A failed `inetToSockaddr` or `unixSockaddr` is also checked to
/// leave its output empty. The test creates and removes a socket file under /tmp.
void testSocketUtil() {
    std::printf("SocketUtil: fd flags, sockaddr conversion, sun_path, gai codes\n");

    // --- fd flags, socketCloexec, acceptCloexec over loopback TCP ----------
    int e = 0;
    int lfd = socketCloexec(AF_INET, SOCK_STREAM, 0, /*nonBlocking=*/false, &e);
    CHECK(lfd >= 0);
    CHECK((::fcntl(lfd, F_GETFD) & FD_CLOEXEC) != 0);
    CHECK((::fcntl(lfd, F_GETFL) & O_NONBLOCK) == 0);
    SockAddr la;
    CHECK(inetToSockaddr("127.0.0.1", 0, la) == 0);
    CHECK(la.family() == AF_INET && la.len == sizeof(struct sockaddr_in));
    CHECK(::bind(lfd, la.get(), la.len) == 0);
    CHECK(::listen(lfd, 4) == 0);
    SockAddr bound;
    bound.len = sizeof(bound.ss);
    CHECK(::getsockname(lfd, bound.get(), &bound.len) == 0);
    std::string text;
    int64_t port = -1;
    CHECK(sockaddrToInet(bound, text, port));
    CHECK(text == "127.0.0.1" && port > 0);
    int c = connectTo(static_cast<int>(port));
    CHECK(c >= 0);
    SockAddr peer;
    peer.len = sizeof(peer.ss);
    int afd = acceptCloexec(lfd, /*nonBlocking=*/true, peer.get(), &peer.len, &e);
    CHECK(afd >= 0);
    CHECK((::fcntl(afd, F_GETFD) & FD_CLOEXEC) != 0);
    CHECK((::fcntl(afd, F_GETFL) & O_NONBLOCK) != 0);
    std::string ptext;
    int64_t pport = 0;
    CHECK(sockaddrToInet(peer, ptext, pport) && ptext == "127.0.0.1" && pport > 0);
    CHECK(setNoSigPipe(afd) == 0);
    int nb = socketCloexec(AF_INET6, SOCK_DGRAM, 0, /*nonBlocking=*/true, &e);
    if (nb >= 0) {
        CHECK((::fcntl(nb, F_GETFL) & O_NONBLOCK) != 0);
        ::close(nb);
    }
    int plain = ::socket(AF_INET, SOCK_STREAM, 0);
    CHECK(setNonBlocking(plain) == 0 && (::fcntl(plain, F_GETFL) & O_NONBLOCK) != 0);
    CHECK(setCloexec(plain) == 0 && (::fcntl(plain, F_GETFD) & FD_CLOEXEC) != 0);
    ::close(plain);
    CHECK(setCloexec(-1) == EBADF);
    for (int fd : {c, afd, lfd}) if (fd >= 0) ::close(fd);
    CHECK(kSendFlags == MSG_NOSIGNAL);

    // --- inet text <-> sockaddr ---------------------------------------------
    auto roundTrip = [](const std::string& in, int64_t p, std::string& out) {
        SockAddr sa;
        if (inetToSockaddr(in, p, sa) != 0) return false;
        int64_t q = -1;
        if (!sockaddrToInet(sa, out, q)) return false;
        return q == p;
    };
    std::string out;
    CHECK(roundTrip("127.0.0.1", 8080, out) && out == "127.0.0.1");
    CHECK(roundTrip("0.0.0.0", 0, out) && out == "0.0.0.0");
    CHECK(roundTrip("255.255.255.255", 65535, out) && out == "255.255.255.255");
    CHECK(roundTrip("::1", 443, out) && out == "::1");
    CHECK(roundTrip("::", 1, out) && out == "::");
    CHECK(roundTrip("2001:DB8:0:0:0:0:1:2", 9, out) && out == "2001:db8::1:2");
    CHECK(roundTrip("::ffff:127.0.0.1", 7, out) && out == "::ffff:127.0.0.1");
    {
        SockAddr v6;
        CHECK(inetToSockaddr("::1", 1, v6) == 0 && v6.family() == AF_INET6 &&
              v6.len == sizeof(struct sockaddr_in6));
    }
    unsigned lo = ::if_nametoindex("lo");
    CHECK(lo != 0);
    if (lo != 0) {
        CHECK(roundTrip("fe80::1%lo", 80, out) && out == "fe80::1%lo");
        CHECK(roundTrip("fe80::1%" + std::to_string(lo), 80, out) && out == "fe80::1%lo");
        SockAddr sa;
        CHECK(inetToSockaddr("fe80::1%lo", 80, sa) == 0);
        CHECK(reinterpret_cast<struct sockaddr_in6*>(&sa.ss)->sin6_scope_id == lo);
        CHECK(scopeName(lo) == "lo");
        uint32_t id = 0;
        CHECK(parseScope("lo", id) && id == lo);
    }
    CHECK(roundTrip("fe80::1%4000000", 1, out) && out == "fe80::1%4000000");   // no such interface, so the number stays
    CHECK(scopeName(0).empty());
    uint32_t sid = 0;
    CHECK(parseScope("0", sid) && sid == 0);
    CHECK(!parseScope("", sid));
    CHECK(!parseScope("99999999999", sid));
    CHECK(!parseScope("nosuchif9", sid));
    SockAddr bad;
    CHECK(inetToSockaddr("fe80::1%nosuchif9", 1, bad) == EINVAL);
    CHECK(inetToSockaddr("fe80::1%", 1, bad) == EINVAL);
    CHECK(inetToSockaddr("127.0.0.1%lo", 1, bad) == EINVAL);
    CHECK(inetToSockaddr("1.2.3", 1, bad) == EINVAL);
    CHECK(inetToSockaddr("01.2.3.4", 1, bad) == EINVAL);
    CHECK(inetToSockaddr("", 1, bad) == EINVAL);
    CHECK(inetToSockaddr("::1::2", 1, bad) == EINVAL);
    CHECK(inetToSockaddr("127.0.0.1", 65536, bad) == EINVAL);
    CHECK(inetToSockaddr("127.0.0.1", -1, bad) == EINVAL);
    CHECK(bad.len == 0 && bad.family() == AF_UNSPEC);   // no failure wrote to it

    // --- IPv4 -> IPv4-mapped IPv6 ---------------------------------------------
    SockAddr m;
    CHECK(inetToSockaddr("127.0.0.1", 5, m) == 0);
    CHECK(mapIPv4ToIPv6(m));
    CHECK(m.family() == AF_INET6 && m.len == sizeof(struct sockaddr_in6));
    CHECK(sockaddrToInet(m, out, port) && out == "::ffff:127.0.0.1" && port == 5);
    CHECK(!mapIPv4ToIPv6(m));   // already IPv6
    CHECK(sockaddrToInet(m, out, port) && out == "::ffff:127.0.0.1");

    // --- Unix paths -----------------------------------------------------------
    CHECK(unixPathMax() == sizeof(sockaddr_un::sun_path));
    CHECK(unixPathMax() == 108);   // the size on Linux
    SockAddr u;
    std::string p107(107, 'a');
    CHECK(unixSockaddr(p107, u) == 0);
    CHECK(u.family() == AF_UNIX && u.len == offsetof(struct sockaddr_un, sun_path) + 108);
    std::string back;
    CHECK(sockaddrToUnixPath(u.get(), u.len, back) && back == p107);
    SockAddr u2;
    CHECK(unixSockaddr(std::string(108, 'a'), u2) == ENAMETOOLONG);
    std::string utf8;
    for (int i = 0; i < 54; ++i) utf8 += "\xc3\xa9";   // 54 characters, 108 bytes
    CHECK(unixSockaddr(utf8, u2) == ENAMETOOLONG);
    CHECK(unixSockaddr(std::string("a\0b", 3), u2) == EINVAL);
    CHECK(unixSockaddr("", u2) == ENOENT);
    CHECK(unixSockaddr(std::string(300, '\0'), u2) == ENAMETOOLONG);   // the length is checked before the NULs
    CHECK(u2.len == 0);
    {
        struct sockaddr_un unnamed{};
        unnamed.sun_family = AF_UNIX;
        std::string p = "x";
        CHECK(sockaddrToUnixPath(reinterpret_cast<struct sockaddr*>(&unnamed), sizeof(sa_family_t), p) &&
              p.empty());
        CHECK(!sockaddrToUnixPath(la.get(), la.len, p));
    }
    std::string sockPath = "/tmp/eco-p11b-sockutil-" + std::to_string(::getpid()) + ".sock";
    ::unlink(sockPath.c_str());
    int us = socketCloexec(AF_UNIX, SOCK_STREAM, 0, false, &e);
    SockAddr ua;
    CHECK(us >= 0 && unixSockaddr(sockPath, ua) == 0);
    CHECK(::bind(us, ua.get(), ua.len) == 0);
    SockAddr ub;
    ub.len = sizeof(ub.ss);
    CHECK(::getsockname(us, ub.get(), &ub.len) == 0);
    CHECK(sockaddrToUnixPath(ub.get(), ub.len, back) && back == sockPath);
    ::close(us);
    ::unlink(sockPath.c_str());

    // --- getaddrinfo codes -----------------------------------------------------
    CHECK(std::string(gaiCode(EAI_NONAME, 0)) == "ENOTFOUND");
#ifdef EAI_NODATA
    CHECK(std::string(gaiCode(EAI_NODATA, 0)) == "ENOTFOUND");
#endif
    CHECK(std::string(gaiCode(EAI_AGAIN, 0)) == "EAI_AGAIN");
    CHECK(std::string(gaiCode(EAI_MEMORY, 0)) == "ENOMEM");
    CHECK(std::string(gaiCode(EAI_SYSTEM, ECONNREFUSED)) == "ECONNREFUSED");
    CHECK(std::string(gaiCode(EAI_FAIL, 0)) == "EAI_FAIL");
    CHECK(std::string(gaiCode(EAI_FAMILY, 0)) == "EAI_FAIL");
    CHECK(std::string(gaiCode(EAI_SERVICE, 0)) == "EAI_FAIL");
}

// --- reactor helpers ---------------------------------------------------------

/// Returns the reactor, the event loop that serves every socket from its own thread. The reference stays valid for
/// the rest of the process.
IoReactor& R() { return IoReactor::instance(); }

/// Runs `fn` on the reactor thread and returns when it has finished. `fn` may refer to the caller's locals. It must not
/// throw, and this must not be called on the reactor thread itself.
///
/// If `fn` has not finished within 10 seconds the process is aborted. Returning instead would leave the reactor with a
/// command that refers to a stack frame that is gone.
void onReactor(const std::function<void()>& fn) {
    std::mutex mu;
    std::condition_variable cv;
    bool done = false;
    R().submit([&] {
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

/// Waits until `pred()` returns true, calling it about once a millisecond, and returns true. Returns false if that
/// has not happened within `timeoutMs`. `pred` is called at least once, on the calling thread.
template <typename P>
bool waitUntil(P pred, int timeoutMs = 5000) {
    auto deadline = Clock::now() + std::chrono::milliseconds(timeoutMs);
    while (!pred()) {
        if (Clock::now() >= deadline) return false;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return true;
}

/// Creates a connected pair of blocking Unix stream sockets in `sv`, which the caller must close, and returns whether
/// that worked.
bool makePair(int sv[2]) { return ::socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, sv) == 0; }

/// Returns the next `n` bytes that arrive on `fd`, and leaves later ones unread. Returns fewer if the input ends or
/// fails, or `timeoutMs` passes first.
std::string recvExactly(int fd, size_t n, int timeoutMs = 10000) {
    std::string out;
    char buf[65536];
    auto deadline = Clock::now() + std::chrono::milliseconds(timeoutMs);
    while (out.size() < n && Clock::now() < deadline) {
        struct pollfd p{fd, POLLIN, 0};
        if (::poll(&p, 1, 50) <= 0) continue;
        size_t want = std::min(sizeof(buf), n - out.size());
        ssize_t r = ::recv(fd, buf, want, 0);
        if (r < 0 && errno == EINTR) continue;
        if (r <= 0) break;
        out.append(buf, static_cast<size_t>(r));
    }
    return out;
}

/// Returns whether the input of `fd` ends within `timeoutMs`. Data that comes before the end is read and dropped. An
/// error, such as a reset, gives false.
bool peerSeesEof(int fd, int timeoutMs = 5000) {
    char buf[256];
    auto deadline = Clock::now() + std::chrono::milliseconds(timeoutMs);
    while (Clock::now() < deadline) {
        struct pollfd p{fd, POLLIN, 0};
        if (::poll(&p, 1, 50) <= 0) continue;
        ssize_t r = ::recv(fd, buf, sizeof(buf), 0);
        if (r == 0) return true;
        if (r < 0 && errno != EINTR && errno != EAGAIN) return false;
    }
    return false;
}

/// A reactor handler that sends back what it reads on its fd, which it owns. It removes itself and closes the fd at
/// the end of input, on an error, and on `closeAll`. Output not yet sent is then dropped.
///
/// The atomic members are for the test to read from its own thread.
struct EchoHandler : IoHandler {
    int fd;
    std::string out;   ///< Read and not yet sent back. Reactor thread only.
    std::atomic<int> readyCalls{0};
    std::atomic<int> closeAllCalls{0};
    std::atomic<bool> closed{false};
    std::atomic<uint64_t> keySeen{0};   ///< The key that `startEcho` registered it under. 0 otherwise.
    /// Creates a handler that owns `f`, which must be non-blocking. The caller must register it.
    explicit EchoHandler(int f) : fd(f) {}

    void onReady(bool r, bool, bool e) override {
        ++readyCalls;
        if (r || e) {
            char buf[16384];
            for (;;) {
                ssize_t n = ::recv(fd, buf, sizeof(buf), 0);
                if (n > 0) {
                    out.append(buf, static_cast<size_t>(n));
                    continue;
                }
                if (n == 0) { finish(); return; }
                if (errno == EINTR) continue;
                if (errno == EAGAIN || errno == EWOULDBLOCK) break;
                finish();
                return;
            }
        }
        flush();
    }
    /// Sends as much of `out` as the socket takes, and asks to be told when it takes more if some is left.
    /// Finishes on an error.
    void flush() {
        while (!out.empty()) {
            ssize_t n = ::send(fd, out.data(), out.size(), kSendFlags);
            if (n > 0) {
                out.erase(0, static_cast<size_t>(n));
                continue;
            }
            if (n < 0 && errno == EINTR) continue;
            if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) break;
            finish();
            return;
        }
        R().setInterest(key(), true, !out.empty());
    }
    /// Removes the handler from the reactor and closes its fd. Does nothing if it is not registered.
    void finish() {
        if (key() == 0) return;
        R().remove(key());   // before the close, as `IoHandler` requires
        ::close(fd);
        fd = -1;
        closed = true;
    }
    void onCloseAll() override {
        ++closeAllCalls;
        finish();
    }
};

/// Makes `fd` non-blocking, registers a new `EchoHandler` that owns it, with interest in reading, and returns the
/// handler. Also checks that `IoReactor::add` returned a key and that the handler reports the same one.
std::shared_ptr<EchoHandler> startEcho(int fd) {
    CHECK(setNonBlocking(fd) == 0);
    auto h = std::make_shared<EchoHandler>(fd);
    onReactor([&] {
        uint64_t k = R().add(h, fd);
        h->keySeen = k;
        CHECK(k != 0 && h->key() == k);
        CHECK(R().setInterest(k, true, false) == 0);
    });
    return h;
}

/// A reactor handler that counts its calls and answers each by giving up all interest without reading, so whatever
/// made the fd ready is still there. It owns its fd, which only `onCloseAll` closes.
struct DropHandler : IoHandler {
    int fd;
    std::atomic<int> calls{0};
    std::atomic<bool> sawHangup{false};
    /// Creates a handler that owns `f`. The caller must register it.
    explicit DropHandler(int f) : fd(f) {}
    void onReady(bool, bool, bool e) override {
        ++calls;
        if (e) sawHangup = true;
        R().setInterest(key(), false, false);
    }
    void onCloseAll() override {
        if (key() == 0) return;
        R().remove(key());
        ::close(fd);
    }
};

/// A reactor handler that counts its calls. With `readAndDrop` it also reads all there is, counting the bytes, and
/// then gives up all interest. Without it, it leaves the data and its interest alone, and would be called over and
/// over for a ready fd.
///
/// It owns its fd, which only `onCloseAll` closes. A test may close the fd itself and set the member to -1.
struct CountHandler : IoHandler {
    int fd;
    std::atomic<int> calls{0};
    std::atomic<int64_t> bytes{0};
    bool readAndDrop = false;   ///< Chosen at construction.
    /// Creates a handler that owns `f`, or none if it is -1, with `rd` as `readAndDrop`. The caller must register it.
    explicit CountHandler(int f, bool rd = false) : fd(f), readAndDrop(rd) {}
    void onReady(bool, bool, bool) override {
        ++calls;
        if (!readAndDrop) return;
        char buf[4096];
        for (;;) {
            ssize_t n = ::recv(fd, buf, sizeof(buf), 0);
            if (n > 0) { bytes += n; continue; }
            if (n < 0 && errno == EINTR) continue;
            break;
        }
        R().setInterest(key(), false, false);
    }
    void onCloseAll() override {
        if (key() == 0) return;
        R().remove(key());
        if (fd >= 0) ::close(fd);
    }
};

// --- tests -------------------------------------------------------------------

/// Checks an echo over a socket pair: 13 bytes, then 4 MiB, which is more than the socket buffers normally hold, so
/// the handler must wait to write. When the peer ends its output, the handler closes its side without `onCloseAll`
/// being called.
void testReactorEcho() {
    std::printf("IoReactor: echo over a socketpair\n");
    int sv[2];
    CHECK(makePair(sv));
    auto h = startEcho(sv[0]);
    sendAll(sv[1], "hello reactor");
    CHECK(recvExactly(sv[1], 13) == "hello reactor");

    // Written from a second thread, because the echo stalls unless this side reads meanwhile.
    std::string big(4u << 20, '\0');
    for (size_t i = 0; i < big.size(); ++i) big[i] = static_cast<char>((i * 131) ^ (i >> 9));
    std::thread writer([&] { sendAll(sv[1], big); });
    std::string got = recvExactly(sv[1], big.size(), 20000);
    writer.join();
    CHECK(got.size() == big.size());
    CHECK(got == big);

    CHECK(::shutdown(sv[1], SHUT_WR) == 0);
    CHECK(waitUntil([&] { return h->closed.load(); }));
    CHECK(peerSeesEof(sv[1]));
    CHECK(h->closeAllCalls == 0);
    ::close(sv[1]);
}

/// Checks that the reactor sleeps while a handler without interest has an fd whose peer has gone. The kernel can
/// report such an fd as ready at every wait, which would make the loop spin.
///
/// The peer of the first handler closes while the handler has interest. The peer of the second, a TCP connection,
/// resets it while the handler has none. In each case the loop may run at most 5 times in 200 ms, and the handler is
/// called once or not at all. When the second handler takes an interest again, the error is reported to it.
void testReactorIdleNoBusyLoop() {
    std::printf("IoReactor: idle fd with a closed / reset peer does not spin\n");
    auto& r = R();

    // The end of input stays unread, so the fd stays readable after the handler has dropped its interest.
    int sv[2];
    CHECK(makePair(sv));
    CHECK(setNonBlocking(sv[0]) == 0);
    auto a = std::make_shared<DropHandler>(sv[0]);
    onReactor([&] { CHECK(r.setInterest(r.add(a, sv[0]), true, false) == 0); });
    ::close(sv[1]);
    CHECK(waitUntil([&] { return a->calls.load() >= 1; }));
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    uint64_t it0 = r.loopIterations();
    std::this_thread::sleep_for(std::chrono::milliseconds(200));
    uint64_t it1 = r.loopIterations();
    std::printf("  close: %llu iterations in 200 ms, %d calls\n",
                static_cast<unsigned long long>(it1 - it0), a->calls.load());
    CHECK(it1 - it0 <= 5);
    CHECK(a->calls == 1);

    // epoll reports an error or a hang-up even for an fd registered with no events, so this fd must be out of its set.
    int lfd = ::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
    SockAddr la;
    CHECK(inetToSockaddr("127.0.0.1", 0, la) == 0);
    CHECK(::bind(lfd, la.get(), la.len) == 0 && ::listen(lfd, 4) == 0);
    la.len = sizeof(la.ss);
    CHECK(::getsockname(lfd, la.get(), &la.len) == 0);
    std::string t;
    int64_t port = 0;
    CHECK(sockaddrToInet(la, t, port));
    int client = connectTo(static_cast<int>(port));
    int server = acceptCloexec(lfd, true, nullptr, nullptr, nullptr);
    CHECK(client >= 0 && server >= 0);
    auto b = std::make_shared<DropHandler>(server);
    onReactor([&] {
        uint64_t k = r.add(b, server);
        CHECK(r.setInterest(k, true, false) == 0);
        CHECK(r.setInterest(k, false, false) == 0);   // takes the fd out of the kernel's set
    });
    struct linger lg{1, 0};
    CHECK(::setsockopt(client, SOL_SOCKET, SO_LINGER, &lg, sizeof(lg)) == 0);
    ::close(client);   // with the zero linger time, a reset
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    it0 = r.loopIterations();
    std::this_thread::sleep_for(std::chrono::milliseconds(200));
    it1 = r.loopIterations();
    std::printf("  reset: %llu iterations in 200 ms\n", static_cast<unsigned long long>(it1 - it0));
    CHECK(it1 - it0 <= 5);
    CHECK(b->calls == 0);
    onReactor([&] { CHECK(r.setInterest(b->key(), true, false) == 0); });
    CHECK(waitUntil([&] { return b->calls.load() == 1; }));
    CHECK(b->sawHangup.load());
    onReactor([&] { a->onCloseAll(); b->onCloseAll(); });
    ::close(lfd);
}

/// Checks that 1000 echo handlers at once each send back their own four messages, written in a shuffled order and
/// read in another, and that all of them close when their peers do.
///
/// It raises the process's limit on open files if it must, and leaves it raised. If the hard limit does not allow
/// 1000 pairs, it runs with fewer and records a failed check.
void testReactorManyPairs() {
    constexpr int kWant = 1000;
    struct rlimit rl{};
    ::getrlimit(RLIMIT_NOFILE, &rl);
    rlim_t need = 2 * kWant + 256;
    if (rl.rlim_cur < need && rl.rlim_max >= need) {
        rl.rlim_cur = need;
        ::setrlimit(RLIMIT_NOFILE, &rl);
        ::getrlimit(RLIMIT_NOFILE, &rl);
    }
    int n = kWant;
    if (rl.rlim_cur < need) n = static_cast<int>((rl.rlim_cur - 256) / 2);
    std::printf("IoReactor: %d socketpairs with interleaved traffic\n", n);
    CHECK(n == kWant);

    std::vector<int> peers(static_cast<size_t>(n), -1);
    std::vector<std::shared_ptr<EchoHandler>> hs;
    hs.reserve(static_cast<size_t>(n));
    for (int i = 0; i < n; ++i) {
        int sv[2];
        if (!makePair(sv)) {
            CHECK(false);
            return;
        }
        CHECK(setNonBlocking(sv[0]) == 0);
        peers[static_cast<size_t>(i)] = sv[1];
        hs.push_back(std::make_shared<EchoHandler>(sv[0]));
    }
    onReactor([&] {
        for (auto& h : hs) {
            uint64_t k = R().add(h, h->fd);
            if (k == 0 || R().setInterest(k, true, false) != 0) CHECK(false);
        }
    });

    constexpr int kRounds = 4;
    auto msg = [](int i, int round) {
        return "pair " + std::to_string(i) + " round " + std::to_string(round) + std::string(i % 37, '.') + ";";
    };
    std::thread writer([&] {
        std::mt19937 rng(12345);
        std::vector<int> order(static_cast<size_t>(n));
        for (int i = 0; i < n; ++i) order[static_cast<size_t>(i)] = i;
        for (int round = 0; round < kRounds; ++round) {
            std::shuffle(order.begin(), order.end(), rng);
            for (int i : order) sendAll(peers[static_cast<size_t>(i)], msg(i, round));
        }
    });
    int ok = 0;
    for (int round = 0; round < kRounds; ++round) {
        for (int j = 0; j < n; ++j) {
            int i = (j * 7 + round * 13) % n;   // another order than the writer's
            std::string m = msg(i, round);
            if (recvExactly(peers[static_cast<size_t>(i)], m.size()) == m) ++ok;
        }
    }
    writer.join();
    CHECK(ok == n * kRounds);

    for (int fd : peers) ::close(fd);   // ends the input of every handler
    CHECK(waitUntil([&] {
        for (auto& h : hs) if (!h->closed.load()) return false;
        return true;
    }, 10000));
}

/// Checks that commands submitted by four threads, 20,000 from each, while an echo runs, are all run once, in the
/// order each thread submitted them.
///
/// Then sends one byte and submits a request for read interest at the same time, 300 times. The byte must be reported
/// every time, also when it arrived before the interest was set.
void testReactorSubmitRacing() {
    std::printf("IoReactor: submit racing readiness\n");
    constexpr int kThreads = 4, kPer = 20000;
    std::vector<int> last(kThreads, -1);   // this, `count` and `bad` are used on the reactor thread only
    std::vector<int> count(kThreads, 0);
    int bad = 0;
    int sv[2];
    CHECK(makePair(sv));
    auto echo = startEcho(sv[0]);
    std::vector<std::thread> ts;
    for (int t = 0; t < kThreads; ++t) {
        ts.emplace_back([&, t] {
            for (int i = 0; i < kPer; ++i) {
                R().submit([&, t, i] {
                    if (i != last[static_cast<size_t>(t)] + 1) ++bad;
                    last[static_cast<size_t>(t)] = i;
                    ++count[static_cast<size_t>(t)];
                });
            }
        });
    }
    int echoed = 0;
    for (int i = 0; i < 200; ++i) {
        std::string m = "ping " + std::to_string(i);
        sendAll(sv[1], m);
        if (recvExactly(sv[1], m.size()) == m) ++echoed;
    }
    for (auto& t : ts) t.join();
    CHECK(echoed == 200);
    int total = 0, badSeen = -1;
    onReactor([&] {
        for (int c : count) total += c;
        badSeen = bad;
    });
    CHECK(total == kThreads * kPer);
    CHECK(badSeen == 0);
    ::close(sv[1]);
    CHECK(waitUntil([&] { return echo->closed.load(); }));

    int pv[2];
    CHECK(makePair(pv));
    CHECK(setNonBlocking(pv[0]) == 0);
    auto h = std::make_shared<CountHandler>(pv[0], /*readAndDrop=*/true);
    uint64_t key = 0;
    onReactor([&] { key = R().add(h, pv[0]); });
    int delivered = 0;
    for (int i = 0; i < 300; ++i) {
        std::thread w([&] { sendAll(pv[1], "x"); });
        if (i % 2 == 0) std::this_thread::yield();
        R().submit([key] { R().setInterest(key, true, false); });
        w.join();
        if (waitUntil([&] { return h->bytes.load() == i + 1; }, 2000)) ++delivered;
    }
    CHECK(delivered == 300);
    onReactor([&] { h->onCloseAll(); });
    ::close(pv[1]);
}

/// Checks that an event for a handler that has been removed reaches nobody, even when its slot in the reactor and its
/// fd number are in use again. Three cases:
///
/// - Made-up events for an old key are dropped, and so are events for a direction the new handler has no interest in.
///   `remove`, `setTimer` and `setInterest` accept an old key without harm, and `remove` accepts 0.
/// - Of two handlers that are both ready, the first one called removes both, and the second is not called.
/// - A handler is removed and its fd closed while data waits on it. A new handler with the same fd number gets only
///   its own data.
///
/// The test requires the slot and the fd number to be reused, and records a failed check if they are not.
void testReactorStaleGeneration() {
    std::printf("IoReactor: removed keys and stale generations are dropped\n");
    auto& r = R();

    int sv[2], sw[2];
    CHECK(makePair(sv));
    CHECK(setNonBlocking(sv[0]) == 0);
    auto a = std::make_shared<CountHandler>(sv[0]);
    auto b = std::make_shared<CountHandler>(-1);
    uint64_t ka = 0, kb = 0;
    int oldFd = sv[0], newFd = -1;
    onReactor([&] {
        ka = r.add(a, sv[0]);
        CHECK(r.setInterest(ka, true, false) == 0);
        r.remove(ka);
        CHECK(a->key() == 0);
        ::close(sv[0]);
        a->fd = -1;
        CHECK(makePair(sw));
        newFd = sw[0];
        CHECK(setNonBlocking(sw[0]) == 0);
        b->fd = sw[0];
        kb = r.add(b, sw[0]);
        r.injectEventForTest(ka, true, true, true);   // old key: dropped
        r.injectEventForTest(kb, true, false, false);  // no interest yet: dropped
        CHECK(r.setInterest(kb, true, false) == 0);
        r.injectEventForTest(kb, false, true, false);  // a direction it does not want: dropped
        r.injectEventForTest(kb, true, false, false);  // delivered
        r.injectEventForTest(ka, true, false, false);  // still dropped
    });
    CHECK((ka & 0xFFFFFFFFu) == (kb & 0xFFFFFFFFu));   // the slot was reused...
    CHECK(ka != kb);                                    // ...with a new generation
    CHECK(newFd == oldFd);                              // and the fd number too
    CHECK(a->calls == 0);
    CHECK(b->calls == 1);
    onReactor([&] { r.remove(ka); r.remove(kb); r.remove(0); r.setTimer(ka, r.nowMs()); CHECK(r.setInterest(ka, true, true) == 0); });
    CHECK(b->key() == 0);
    ::close(sw[0]);
    ::close(sw[1]);
    ::close(sv[1]);

    // Both fds are readable before they are registered, so one wait probably collects both events. Nothing forces
    // that. If they come in separate waits, the second handler is gone before its event is collected, and the check
    // still passes.
    /// A handler that, when called, removes `other` and itself and closes both fds. `calls` is a counter the test
    /// owns.
    struct KillOther : IoHandler {
        int fd = -1;
        std::shared_ptr<KillOther> other;
        std::atomic<int>* calls = nullptr;
        void onReady(bool, bool, bool) override {
            ++*calls;
            if (other && other->key() != 0) {
                R().remove(other->key());
                ::close(other->fd);
            }
            other.reset();
            if (key() != 0) {
                R().remove(key());
                ::close(fd);
            }
        }
        void onCloseAll() override {}
    };
    std::atomic<int> calls{0};
    int p1[2], p2[2];
    CHECK(makePair(p1) && makePair(p2));
    auto x = std::make_shared<KillOther>();
    auto y = std::make_shared<KillOther>();
    x->fd = p1[0];
    y->fd = p2[0];
    x->other = y;
    y->other = x;
    x->calls = y->calls = &calls;
    sendAll(p1[1], "a");
    sendAll(p2[1], "b");
    onReactor([&] {
        CHECK(r.setInterest(r.add(x, x->fd), true, false) == 0);
        CHECK(r.setInterest(r.add(y, y->fd), true, false) == 0);
    });
    CHECK(waitUntil([&] { return calls.load() >= 1; }));
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    CHECK(calls == 1);
    ::close(p1[1]);
    ::close(p2[1]);

    // All within one command, so the reactor makes no wait between adding the first handler and adding the second.
    int q[2], q2[2];
    CHECK(makePair(q));
    CHECK(setNonBlocking(q[0]) == 0);
    sendAll(q[1], "pending for A");
    auto a2 = std::make_shared<CountHandler>(q[0]);
    auto b2 = std::make_shared<CountHandler>(-1, /*readAndDrop=*/true);
    int reusedFd = -1;
    onReactor([&] {
        uint64_t k = r.add(a2, q[0]);
        CHECK(r.setInterest(k, true, false) == 0);
        r.remove(k);
        ::close(q[0]);
        a2->fd = -1;
        CHECK(makePair(q2));
        reusedFd = q2[0];
        CHECK(setNonBlocking(q2[0]) == 0);
        b2->fd = q2[0];
        CHECK(r.setInterest(r.add(b2, q2[0]), true, false) == 0);
        sendAll(q2[1], "for B");
    });
    CHECK(reusedFd == q[0]);
    CHECK(waitUntil([&] { return b2->bytes.load() == 5; }));
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    CHECK(a2->calls == 0);
    CHECK(b2->calls == 1);
    onReactor([&] { b2->onCloseAll(); });
    ::close(q[1]);
    ::close(q2[1]);
}

/// Checks that timers fire in the order of their deadlines and never early, and that one set again fires again.
///
/// Among nine handlers without an fd, one timer is cancelled, one is replaced by a later one, one is removed with its
/// handler, one is set in the past, and one is set again twice from inside `onTimer`. The last is left out of the
/// order that is checked, because its later deadlines depend on when it was called.
void testReactorTimers() {
    std::printf("IoReactor: timers (ordering, replace, cancel, remove, re-arm)\n");
    auto& r = R();
    /// One call of `onTimer`: the handler, the time of the call, and the deadline that was set. Times are
    /// `IoReactor::nowMs`.
    struct Fired {
        int id;
        int64_t at;
        int64_t deadline;
    };
    std::mutex mu;
    std::vector<Fired> fired;
    /// A handler with only a timer, which adds a `Fired` to the list at `fired` under `mu`, both owned by the test.
    struct TimerHandler : IoHandler {
        int id = 0;
        int64_t deadline = 0;
        int rearm = 0;      ///< How many more times to set the timer again, 15 ms after a call.
        std::mutex* mu = nullptr;
        std::vector<Fired>* fired = nullptr;
        void onReady(bool, bool, bool) override {}
        void onTimer() override {
            int64_t now = R().nowMs();
            {
                std::lock_guard<std::mutex> lk(*mu);
                fired->push_back(Fired{id, now, deadline});
            }
            if (rearm > 0) {
                --rearm;
                deadline = now + 15;
                R().setTimer(key(), deadline);
            }
        }
        void onCloseAll() override { R().remove(key()); }
    };
    std::vector<std::shared_ptr<TimerHandler>> hs;
    for (int i = 0; i <= 8; ++i) {
        auto h = std::make_shared<TimerHandler>();
        h->id = i;
        h->mu = &mu;
        h->fired = &fired;
        hs.push_back(h);
    }
    hs[7]->rearm = 2;   // fires 3 times
    onReactor([&] {
        for (auto& h : hs) CHECK(r.add(h, -1) != 0);
        int64_t base = r.nowMs();
        auto set = [&](int i, int64_t d) {
            hs[static_cast<size_t>(i)]->deadline = d;
            r.setTimer(hs[static_cast<size_t>(i)]->key(), d);
        };
        set(1, base + 80);
        set(2, base + 20);
        set(3, base + 50);
        set(4, base + 30);
        r.setTimer(hs[4]->key(), 0);   // cancelled
        set(5, base + 10);
        set(5, base + 65);             // replaces the earlier deadline
        set(6, base + 25);
        r.remove(hs[6]->key());        // must not fire
        set(7, base + 5);
        set(8, base - 5);              // already passed
        CHECK(r.setInterest(hs[1]->key(), true, false) == 0);   // has no fd, so this does nothing
    });
    CHECK(waitUntil([&] {
        std::lock_guard<std::mutex> lk(mu);
        return fired.size() >= 8;
    }, 3000));
    std::this_thread::sleep_for(std::chrono::milliseconds(150));   // nothing else may fire
    std::vector<int> order;
    int sevens = 0;
    bool early = false;
    {
        std::lock_guard<std::mutex> lk(mu);
        for (const auto& f : fired) {
            if (f.at < f.deadline) early = true;
            if (f.id == 7) ++sevens;
            else order.push_back(f.id);
        }
    }
    CHECK(!early);
    CHECK(sevens == 3);
    CHECK((order == std::vector<int>{8, 2, 3, 5, 1}));
    onReactor([&] { for (auto& h : hs) r.remove(h->key()); });
}

/// Checks that `closeAll`, called from the main thread, has every handler closed by the time it returns, each told
/// once, and that a timer pending on one of them does not fire. Then checks that it works from the reactor thread,
/// and with no handler left.
void testReactorCloseAll() {
    std::printf("IoReactor: closeAll\n");
    auto& r = R();
    std::vector<int> peers;
    std::vector<std::shared_ptr<EchoHandler>> hs;
    for (int i = 0; i < 5; ++i) {
        int sv[2];
        CHECK(makePair(sv));
        peers.push_back(sv[1]);
        hs.push_back(startEcho(sv[0]));
    }
    /// A handler with only a timer, which counts its timer calls and its `onCloseAll` calls.
    struct TimerOnly : IoHandler {
        std::atomic<int> closes{0};
        std::atomic<int> timers{0};
        void onReady(bool, bool, bool) override {}
        void onTimer() override { ++timers; }
        void onCloseAll() override {
            ++closes;
            R().remove(key());
        }
    };
    auto t = std::make_shared<TimerOnly>();
    onReactor([&] { r.setTimer(r.add(t, -1), r.nowMs() + 300); });

    r.closeAll();   // waits for the reactor thread
    for (auto& h : hs) {
        CHECK(h->closeAllCalls == 1);
        CHECK(h->closed.load());
    }
    CHECK(t->closes == 1);
    for (int fd : peers) {
        CHECK(peerSeesEof(fd));
        ::close(fd);
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(400));
    CHECK(t->timers == 0);

    // On the reactor thread `closeAll` must do the work itself, since waiting for that thread would never end.
    int sv[2];
    CHECK(makePair(sv));
    auto h = startEcho(sv[0]);
    onReactor([&] { R().closeAll(); });
    CHECK(h->closeAllCalls == 1 && h->closed.load());
    CHECK(peerSeesEof(sv[1]));
    ::close(sv[1]);
    r.closeAll();   // no handler is left
}

// --- Streams over a channel whose chunks a closure converts ---------------------
//
// The kernel bodies of the stream functions are called directly, each with a resume closure that records the Task it is
// given. The closures are made from C++ functions, and the stream code applies them as it would an Elm function.

/// The outcome of each stream call that has completed, oldest first: "ok:" and the String it succeeded with, or
/// "err:", the error's kind, ":" and its reason. Kind 0 is Closed, 1 a failure or cancellation, and 2 Locked.
std::vector<std::string> g_resumed;
/// How often `fromWireEval` has run.
int g_fromWireCalls = 0;
/// How often `toWireEval` has run.
int g_toWireCalls = 0;

/// Discards everything in the channel-results queue, so that a test starts without results of an earlier one.
void drainResults() {
    ChannelResult tmp;
    while (tryPopChannelResult(tmp)) {}
}

/// The code of the recording resume closure: adds the outcome of the Task in `args[0]` to `g_resumed` and returns
/// `()`. A Task that succeeded must hold a String, or `()`, which reads as "", and one that failed an error of a
/// stream.
void* recordResumeEval(void* args[]) {
    HPointer task = dec(args[0]);
    auto* t = static_cast<Elm::Task*>(Allocator::instance().resolve(task));
    if (t->ctor == Elm::alloc::Task_Succeed) {
        g_resumed.push_back("ok:" + toStdString(t->value.p));
    } else {
        Tuple2* tup = asTuple2(t->value.p);
        g_resumed.push_back("err:" + std::to_string(tup->a.i) + ":" + toStdString(tup->b.p));
    }
    return reinterpret_cast<void*>(enc(alloc::unit()));
}

/// The code of a closure that turns a chunk `( tag, text, bytes )` into the String "tag|text|bytes".
void* fromWireEval(void* args[]) {
    std::string out;
    {
        Tuple3* t3 = asTuple3(dec(args[0]));
        out = std::to_string(t3->a.i) + "|" + toStdString(t3->b.p) + "|" + toStdBytes(t3->c.p);
    }
    ++g_fromWireCalls;
    return reinterpret_cast<void*>(enc(alloc::allocStringFromUTF8(out)));
}

/// The code of a closure that turns a String into a chunk: text with tag 1 if it starts with 'T', and otherwise its
/// bytes with tag 2.
void* toWireEval(void* args[]) {
    std::string s = toStdString(dec(args[0]));
    ++g_toWireCalls;
    bool text = !s.empty() && s[0] == 'T';
    HPointer str = alloc::listNil(), bytes = alloc::listNil();
    Elm::StackRootGuard g(&str, &bytes);
    str = text ? alloc::allocStringFromUTF8(s) : alloc::emptyString();
    if (text || s.empty()) {
        bytes = alloc::emptyBytes();
    } else {
        alloc::BlankByteBuffer bb = alloc::allocByteBufferBlank(s.size());
        std::memcpy(bb.bytes, s.data(), s.size());
        bytes = bb.hp;
    }
    HPointer t = alloc::tuple3(alloc::unboxedInt(text ? 1 : 2), alloc::boxed(str), alloc::boxed(bytes), 0x1);
    return reinterpret_cast<void*>(enc(t));
}

/// Returns a new closure of one argument, a heap word, that runs `fn`. The caller must root it across an allocation.
HPointer nativeClosure1(EvalFunction fn) { return alloc::allocClosureK(fn, 1, PK_Boxed); }

/// The requests made of a `TestChannel`, which the test answers by hand. The test shares it with the channel, so it
/// can be read after the channel is destroyed.
struct ChanLog {
    std::deque<uint64_t> reads;   ///< The tokens of the reads not yet answered, oldest first.
    /// Every write requested: token, tag, whether it is text, and the bytes.
    std::vector<std::tuple<uint64_t, int64_t, bool, std::string>> writes;
    std::vector<uint64_t> closes;   ///< The token of each `close`.
    int shutdowns = 0;
    bool destroyed = false;
};

/// A `ByteChannel` that records its requests in a `ChanLog` and answers none of them, except that `shutdown` answers
/// the pending reads with ECANCELED. Its destruction is recorded too.
class TestChannel final : public ByteChannel {
public:
    /// Creates a channel that records in `log`, which must not be null.
    explicit TestChannel(std::shared_ptr<ChanLog> log) : log_(std::move(log)) {}
    ~TestChannel() override { log_->destroyed = true; }
    void requestRead(uint64_t token, size_t) override { log_->reads.push_back(token); }
    void requestWrite(uint64_t token, std::string bytes) override {
        log_->writes.emplace_back(token, 0, false, std::move(bytes));
    }
    void requestWriteTagged(uint64_t token, int64_t tag, bool text, std::string bytes) override {
        log_->writes.emplace_back(token, tag, text, std::move(bytes));
    }
    void close(uint64_t token) override { log_->closes.push_back(token); }
    void shutdown() override {
        ++log_->shutdowns;
        while (!log_->reads.empty()) {
            ChannelResult r;
            r.channelId = id();
            r.token = log_->reads.front();
            r.op = ChannelResult::Op::Read;
            r.err = ECANCELED;
            log_->reads.pop_front();
            postChannelResult(std::move(r));
        }
    }

private:
    std::shared_ptr<ChanLog> log_;
};

/// A `ByteChannel` that keeps the bytes of each write and answers nothing. It does not override `requestWriteTagged`,
/// so it shows what the default does.
class PlainTestChannel final : public ByteChannel {
public:
    std::vector<std::string> writes;
    void requestRead(uint64_t, size_t) override {}
    void requestWrite(uint64_t, std::string bytes) override { writes.push_back(std::move(bytes)); }
    void close(uint64_t) override {}
    void shutdown() override {}
};

/// Answers the oldest pending read recorded in `log`, for the channel with id `chanId`, and runs the channel drain,
/// which delivers the answer to the stream. The other arguments are the members of the `ChannelResult`. With no read
/// pending it records a failed check and does nothing.
void answerRead(const std::shared_ptr<ChanLog>& log, uint64_t chanId, int64_t tag, bool text,
                const std::string& bytes, int err = 0, bool eof = false,
                const std::string& reason = std::string()) {
    CHECK(!log->reads.empty());
    if (log->reads.empty()) return;
    ChannelResult r;
    r.channelId = chanId;
    r.token = log->reads.front();
    log->reads.pop_front();
    r.op = ChannelResult::Op::Read;
    r.tag = tag;
    r.text = text;
    r.bytes = bytes;
    r.err = err;
    r.eof = eof;
    r.reason = reason;
    postChannelResult(std::move(r));
    channelDrain();
}

/// Calls the kernel body `body` with `captured`, the value holding its arguments, and a resume closure that records
/// the outcome in `g_resumed`. The outcome may come before this returns or later. The kill handle that `body` returns
/// is dropped.
template <typename Body>
void callBody(Body body, HPointer captured) {
    HPointer resume = alloc::listNil();
    Elm::StackRootGuard g(&captured, &resume);
    resume = nativeClosure1(&recordResumeEval);
    body(captured, resume);
}

/// Asks for the next value of stream `id`, with the outcome recorded in `g_resumed`. It does not use `callBody`,
/// because `streamReadBody` takes the id as a raw integer instead of a heap value.
void streamRead(int64_t id) {
    HPointer resume = alloc::listNil();
    Elm::StackRootGuard g(&resume);
    resume = nativeClosure1(&recordResumeEval);
    streamReadBody(static_cast<uint64_t>(id), resume);
}

/// Writes the String `s` to stream `id`, or enqueues it if `enqueue` is set, with the outcome recorded in `g_resumed`.
void streamWrite(int64_t id, const std::string& s, bool enqueue = false) {
    HPointer v = alloc::allocStringFromUTF8(s);
    Elm::StackRootGuard g(&v);
    HPointer cap = alloc::tuple2(alloc::boxed(v), alloc::unboxedInt(id), 0x4);
    callBody(enqueue ? &streamEnqueueBody : &streamWriteBody, cap);
}

/// Returns the latest entry of `g_resumed`, or "<none>" if it is empty.
std::string lastResumed() { return g_resumed.empty() ? std::string("<none>") : g_resumed.back(); }

/// What `testReader` has been given, oldest first. A chunk is its tag with "T:" or "B:", for text or bytes, and the
/// data. The end of the source is -1 with "EOF", and a failure -2 with "ERR:" and the reason.
std::vector<std::pair<int64_t, std::string>> g_readerGot;

/// A subscription reader that records what it gets in `g_readerGot` and adds one to the `int` at `ctx`, which must
/// not be null.
void testReader(int64_t, ChannelResult& r, void* ctx) {
    ++*static_cast<int*>(ctx);
    if (r.eof) g_readerGot.emplace_back(-1, "EOF");
    else if (r.err) g_readerGot.emplace_back(-2, "ERR:" + r.reason);
    else g_readerGot.emplace_back(r.tag, std::string(r.text ? "T:" : "B:") + r.bytes);
}

/// Checks a mapped source, a stream whose chunks a closure turns into values when they are read.
///
/// - The source asks its channel for one chunk ahead, and for no more while that one waits. A waiting chunk is not
///   converted until it is read.
/// - A read that has to wait gets the next chunk, also when a minor collection comes in between.
/// - A failed channel read fails the waiting read with its reason, and shuts the channel down once. The check of the
///   next read passes also if that read records no outcome.
/// - The end of input gives a waiting read Closed. The source is then erased from the table and its channel
///   destroyed.
/// - Cancelling the source shuts the channel down, and the source is erased once the read ahead has been answered.
/// - Piped into an in-memory stream, chunks arrive there converted, and the end of the source closes that stream. No
///   reader can be attached meanwhile.
void testMappedSource() {
    std::printf("Stream: mapped source (fromWire, read-ahead, parked, errors, erase)\n");
    drainResults();
    g_resumed.clear();
    g_fromWireCalls = 0;
    auto log = std::make_shared<ChanLog>();
    auto* ch = new TestChannel(log);
    uint64_t chan = ch->id();
    HPointer fn = nativeClosure1(&fromWireEval);
    int64_t id = createMappedSource(ch, enc(fn));   // the stream roots the closure from here on
    CHECK(log->reads.size() == 1);
    CHECK(streamIsUncountedToken(log->reads.front()));

    // Nobody has read yet.
    answerRead(log, chan, 1, true, "hi");
    CHECK(g_fromWireCalls == 0 && log->reads.empty());

    // The chunk is there, so this read completes at once.
    streamRead(id);
    CHECK(lastResumed() == "ok:1|hi|");
    CHECK(g_fromWireCalls == 1);
    CHECK(log->reads.size() == 1);

    // Nothing is there, so this read is parked: it waits for the next chunk.
    size_t n0 = g_resumed.size();
    streamRead(id);
    CHECK(g_resumed.size() == n0);
    Allocator::instance().minorGC();  // may move the resume closure and the stream's closure
    answerRead(log, chan, 2, false, std::string("\x01\x02", 2));
    CHECK(lastResumed() == std::string("ok:2||\x01\x02", 8));
    CHECK(g_fromWireCalls == 2);

    answerRead(log, chan, 1, true, "a");
    CHECK(log->reads.empty());
    streamRead(id);
    CHECK(lastResumed() == "ok:1|a|");

    // The reason is in the encoded form that carries an origin, a code and a message.
    streamRead(id);
    answerRead(log, chan, 0, false, "", ECONNRESET, false, "read ECONNRESET");
    CHECK(lastResumed() == std::string("err:1:\x01stream\x1f" "ECONNRESET\x1f" "read ECONNRESET"));
    CHECK(log->shutdowns == 1);
    streamRead(id);
    CHECK(lastResumed() == std::string("err:1:\x01stream\x1f" "ECONNRESET\x1f" "read ECONNRESET"));

    // A second source, whose input ends.
    auto log2 = std::make_shared<ChanLog>();
    auto* ch2 = new TestChannel(log2);
    int64_t id2 = createMappedSource(ch2, enc(nativeClosure1(&fromWireEval)));
    streamRead(id2);
    answerRead(log2, ch2->id(), 0, false, "", 0, true);
    CHECK(lastResumed() == "err:0:");
    CHECK(log2->closes.size() == 1 && log2->closes[0] == 0);   // token 0: nobody waits for the answer
    CHECK(streamTable().find(id2) == nullptr);
    CHECK(log2->destroyed);
    streamRead(id2);
    CHECK(lastResumed() == "err:0:");

    // A third source, cancelled while its read ahead is unanswered.
    auto log3 = std::make_shared<ChanLog>();
    auto* ch3 = new TestChannel(log3);
    int64_t id3 = createMappedSource(ch3, enc(nativeClosure1(&fromWireEval)));
    {
        HPointer reason = alloc::allocStringFromUTF8("bye");
        Elm::StackRootGuard g(&reason);
        HPointer cap = alloc::tuple2(alloc::boxed(reason), alloc::unboxedInt(id3), 0x4);
        Elm::StackRootGuard g2(&cap);
        (void)streamCancelReadableBody(cap);
    }
    CHECK(log3->shutdowns == 1);
    channelDrain();   // delivers ECANCELED for the read ahead
    CHECK(streamTable().find(id3) == nullptr);
    streamRead(id3);
    CHECK(lastResumed() == "err:0:");

    // A fourth source, piped into an identity pair: a stream in memory that passes values on unchanged.
    auto log4 = std::make_shared<ChanLog>();
    auto* ch4 = new TestChannel(log4);
    int64_t src = createMappedSource(ch4, enc(nativeClosure1(&fromWireEval)));
    int64_t dst = 0;
    {
        HPointer cap = alloc::tuple2(alloc::unboxedInt(4), alloc::unboxedInt(4), 0x5);
        Elm::StackRootGuard g(&cap);
        HPointer task = streamIdentityBody(cap);
        auto* t = static_cast<Elm::Task*>(Allocator::instance().resolve(task));
        dst = t->value.i;   // the Int is stored raw
    }
    CHECK(pipeStreams(src, dst));
    CHECK(!attachReader(src, &testReader, nullptr));   // refused while the pipe reads
    answerRead(log4, ch4->id(), 1, true, "p1");
    answerRead(log4, ch4->id(), 2, false, "p2");
    streamRead(dst);
    CHECK(lastResumed() == "ok:1|p1|");
    streamRead(dst);
    CHECK(lastResumed() == "ok:2||p2");
    answerRead(log4, ch4->id(), 0, false, "", 0, true);   // the pipe then closes `dst`
    streamRead(dst);
    CHECK(lastResumed() == "err:0:");
}

/// Checks the rules for a subscription reader, a C++ callback that takes a mapped source's chunks in place of Elm
/// reads.
///
/// - It cannot be attached while a read waits, or a second time while it is attached. While it is attached, a read
///   fails as Locked, and a cancel fails.
/// - A chunk that came before it was attached reaches it first, from the channel drain and not from inside
///   `attachReader`. Chunks reach it unconverted.
/// - Once it is detached, chunks wait for reads again. Detaching twice, or from a source that is gone, does no harm.
/// - Attached again, it is told once of the end of input, and the source is then erased.
void testMappedReaderAttach() {
    std::printf("Stream: subscription reader (attach/detach rules)\n");
    drainResults();
    g_resumed.clear();
    g_readerGot.clear();
    g_fromWireCalls = 0;
    int calls = 0;
    auto log = std::make_shared<ChanLog>();
    auto* ch = new TestChannel(log);
    uint64_t chan = ch->id();
    int64_t id = createMappedSource(ch, enc(nativeClosure1(&fromWireEval)));

    // This read waits.
    streamRead(id);
    CHECK(!attachReader(id, &testReader, &calls));
    answerRead(log, chan, 1, true, "m1");
    CHECK(lastResumed() == "ok:1|m1|");

    answerRead(log, chan, 1, true, "m2");
    CHECK(log->reads.empty());
    CHECK(attachReader(id, &testReader, &calls));
    CHECK(calls == 0);
    CHECK(!attachReader(id, &testReader, &calls));   // already attached
    streamRead(id);
    CHECK(lastResumed() == "err:2:");                // Locked
    channelDrain();                                  // delivers the chunk that was waiting
    CHECK(calls == 1 && g_readerGot.back() == std::make_pair(int64_t{1}, std::string("T:m2")));
    CHECK(log->reads.size() == 1);
    answerRead(log, chan, 2, false, "m3");           // goes to the reader at once
    CHECK(calls == 2 && g_readerGot.back() == std::make_pair(int64_t{2}, std::string("B:m3")));
    CHECK(log->reads.size() == 1);                   // the next chunk is asked for
    CHECK(g_fromWireCalls == 1);                     // only the read of "m1" converted a chunk
    {
        HPointer reason = alloc::allocStringFromUTF8("x");
        Elm::StackRootGuard g(&reason);
        HPointer cap = alloc::tuple2(alloc::boxed(reason), alloc::unboxedInt(id), 0x4);
        Elm::StackRootGuard g2(&cap);
        HPointer task = streamCancelReadableBody(cap);
        auto* t = static_cast<Elm::Task*>(Allocator::instance().resolve(task));
        CHECK(t->ctor == Elm::alloc::Task_Fail);
    }

    detachReader(id);
    detachReader(id);   // already detached
    answerRead(log, chan, 1, true, "m4");
    CHECK(calls == 2);
    streamRead(id);
    CHECK(lastResumed() == "ok:1|m4|");

    CHECK(attachReader(id, &testReader, &calls));
    answerRead(log, chan, 0, false, "", 0, true);
    CHECK(calls == 3 && g_readerGot.back().second == "EOF");
    CHECK(log->closes.size() == 1 && log->closes[0] == 0);
    CHECK(streamTable().find(id) == nullptr);   // erased, now that the reader has seen the end
    detachReader(id);                           // the source no longer exists
    CHECK(log->destroyed);
}

/// Checks a mapped sink, a stream that converts each value written to it into a tagged chunk for its channel.
///
/// - A write completes only when the channel answers it, also when a minor collection comes in between. An enqueued
///   value is converted and written to the channel. The check of its outcome passes also if the enqueue records none.
/// - A write that the channel fails has its reason, and shuts the channel down. A later write is not converted. The
///   check of its outcome passes also if it records none.
///
/// It also checks the default `ByteChannel::requestWriteTagged`: a write with tag 0 is an ordinary write, and one with
/// tag 1 is answered with ENOTSUP.
void testMappedSink() {
    std::printf("Stream: mapped sink (toWire, tagged writes, completion, errors)\n");
    drainResults();
    g_resumed.clear();
    g_toWireCalls = 0;
    auto log = std::make_shared<ChanLog>();
    auto* ch = new TestChannel(log);
    uint64_t chan = ch->id();
    int64_t id = createMappedSink(ch, enc(nativeClosure1(&toWireEval)));

    streamWrite(id, "Thello");
    CHECK(g_toWireCalls == 1);
    CHECK(log->writes.size() == 1);
    CHECK(std::get<1>(log->writes[0]) == 1 && std::get<2>(log->writes[0]) &&
          std::get<3>(log->writes[0]) == "Thello");
    size_t n0 = g_resumed.size();
    CHECK(n0 == 0);
    Allocator::instance().minorGC();
    {
        ChannelResult r;
        r.channelId = chan;
        r.token = std::get<0>(log->writes[0]);
        r.op = ChannelResult::Op::Write;
        r.written = 6;
        postChannelResult(std::move(r));
        channelDrain();
    }
    CHECK(lastResumed() == "ok:");

    streamWrite(id, "bin", /*enqueue=*/true);
    CHECK(lastResumed() == "ok:");
    CHECK(log->writes.size() == 2 && std::get<1>(log->writes[1]) == 2 &&
          !std::get<2>(log->writes[1]) && std::get<3>(log->writes[1]) == "bin");

    streamWrite(id, "Tz");
    {
        ChannelResult r;
        r.channelId = chan;
        r.token = std::get<0>(log->writes[2]);
        r.op = ChannelResult::Op::Write;
        r.err = EPIPE;
        r.reason = "write EPIPE";
        postChannelResult(std::move(r));
        channelDrain();
    }
    CHECK(lastResumed() == std::string("err:1:\x01stream\x1f" "EPIPE\x1f" "write EPIPE"));
    CHECK(log->shutdowns == 1);
    streamWrite(id, "Tq");
    CHECK(lastResumed() == std::string("err:1:\x01stream\x1f" "EPIPE\x1f" "write EPIPE"));
    CHECK(g_toWireCalls == 3);   // the last write was not converted

    drainResults();
    PlainTestChannel plain;
    plain.requestWriteTagged(1, 0, false, "raw");
    CHECK(plain.writes.size() == 1 && plain.writes[0] == "raw");
    plain.requestWriteTagged(2, 1, true, "txt");
    auto res = popChannel(1, 100);
    CHECK(res.size() == 1 && res[0].err == ENOTSUP && res[0].token == 2 &&
          res[0].op == ChannelResult::Op::Write && res[0].channelId == plain.id());
}

// --- Conn protocols -------------------------------------------------------------

/// What the protocols `ProtoLine` and `ProtoEcho` have been told, for the test to read. The entries of the first
/// start with "A:" and those of the second with "B:".
struct ProtoLog {
    std::mutex mu;
    std::vector<std::string> events;   ///< Oldest first. Guarded by `mu`.
    /// The bytes `ProtoLine` read past its line. Written before `lineDone` is set, and may be read once that is true.
    std::string leftover;
    std::atomic<bool> lineDone{false};
    std::atomic<bool> closed{false};
    /// Adds `e` to the events. May be called from any thread.
    void add(std::string e) {
        std::lock_guard<std::mutex> lk(mu);
        events.push_back(std::move(e));
    }
    /// Returns a copy of the events so far. May be called from any thread.
    std::vector<std::string> snapshot() {
        std::lock_guard<std::mutex> lk(mu);
        return events;
    }
    /// Returns whether `e` is among the events so far. May be called from any thread.
    bool has(const std::string& e) {
        std::lock_guard<std::mutex> lk(mu);
        return std::find(events.begin(), events.end(), e) != events.end();
    }
};

/// A transport that empties the socket at the first read, and hands out at most `chunk` bytes per call. The rest
/// waits in the transport, where no readiness of the fd announces it, as decrypted bytes can wait in a TLS transport.
///
/// The connection owns the fd, which must outlive the transport.
class ChunkTransport final : public Transport {
public:
    /// Creates a transport over the non-blocking socket `fd`. `chunk` must be greater than 0.
    ChunkTransport(int fd, size_t chunk) : fd_(fd), chunk_(chunk) {}
    ssize_t read(char* buf, size_t n) override {
        wantRead = wantWrite = false;
        for (;;) {
            char tmp[4096];
            ssize_t g = ::recv(fd_, tmp, sizeof(tmp), 0);
            if (g > 0) {
                buf_.append(tmp, static_cast<size_t>(g));
                continue;
            }
            if (g == 0) {
                eof_ = true;
                break;
            }
            if (errno == EINTR) continue;
            if (errno == EAGAIN || errno == EWOULDBLOCK) break;
            errNo = errno;
            errCode = errnoName(errno);
            return -2;
        }
        if (buf_.empty()) {
            if (eof_) return 0;
            wantRead = true;
            return -1;
        }
        size_t k = std::min({n, chunk_, buf_.size()});
        std::memcpy(buf, buf_.data(), k);
        buf_.erase(0, k);
        return static_cast<ssize_t>(k);
    }
    ssize_t write(const char* b, size_t n) override {
        wantRead = wantWrite = false;
        ssize_t put = ::send(fd_, b, n, MSG_NOSIGNAL);
        if (put >= 0) return put;
        if (errno == EAGAIN || errno == EWOULDBLOCK) {
            wantWrite = true;
            return -1;
        }
        errNo = errno;
        errCode = errnoName(errno);
        return -2;
    }
    int shutdownWrite() override { return ::shutdown(fd_, SHUT_WR) == 0 ? 0 : -1; }

private:
    int fd_;
    size_t chunk_;
    std::string buf_;   ///< Read from the socket and not yet handed out.
    bool eof_ = false;
};

/// A protocol that reads one line, then wants no more input. It logs the line, puts what came after it in the same
/// delivery in `ProtoLog::leftover`, and sets `lineDone`.
class ProtoLine final : public ConnProtocol {
public:
    /// Creates a protocol that reports to `log`, which must not be null.
    explicit ProtoLine(std::shared_ptr<ProtoLog> log) : log_(std::move(log)) {}
    void onOpen(Conn&) override { log_->add("A:open"); }
    void onData(Conn&, std::string_view bytes) override {
        line_.append(bytes.data(), bytes.size());
        size_t nl = line_.find('\n');
        if (nl == std::string::npos) return;
        log_->add("A:line:" + line_.substr(0, nl));
        log_->leftover = line_.substr(nl + 1);
        done_ = true;
        log_->lineDone = true;
    }
    void onEof(Conn&) override { log_->add("A:eof"); }
    void onError(Conn&, int, const std::string& code) override { log_->add("A:error:" + code); }
    void onCloseAll(Conn&) override { log_->add("A:closeAll"); }
    bool wantsRead() const override { return !done_; }

private:
    std::shared_ptr<ProtoLog> log_;
    std::string line_;
    bool done_ = false;
};

/// A protocol that logs what it is told and sends back what it receives. It closes the connection gracefully at the
/// end of input, or once it has received `expect` bytes, and aborts it on an error.
class ProtoEcho final : public ConnProtocol {
public:
    /// Creates a protocol that reports to `log`, which must not be null. An `expect` of 0 means that no number of
    /// bytes ends it.
    ProtoEcho(std::shared_ptr<ProtoLog> log, size_t expect) : log_(std::move(log)), expect_(expect) {}
    void onOpen(Conn&) override { log_->add("B:open"); }
    void onData(Conn& c, std::string_view bytes) override {
        log_->add("B:data:" + std::string(bytes));
        got_ += bytes.size();
        auto log = log_;
        c.write(std::string(bytes), [log](int err) { log->add("B:written:" + std::to_string(err)); });
        if (expect_ != 0 && got_ >= expect_) c.closeGraceful(2000);
    }
    void onEof(Conn& c) override {
        log_->add("B:eof");
        c.closeGraceful(2000);
    }
    void onError(Conn& c, int, const std::string& code) override {
        log_->add("B:error:" + code);
        c.abort(false);
    }
    void onCloseAll(Conn&) override { log_->add("B:closeAll"); }
    bool wantsRead() const override { return true; }

private:
    std::shared_ptr<ProtoLog> log_;
    size_t expect_;
    size_t got_ = 0;
};

/// Returns an open server connection over `fd`, which it owns and which is made non-blocking. `t` is its transport
/// over `fd`, or null for the plain one. Also checks that the connection is open.
std::shared_ptr<Conn> openConn(int fd, std::unique_ptr<Transport> t) {
    CHECK(setNonBlocking(fd) == 0);
    std::shared_ptr<Conn> c;
    onReactor([&] {
        c = Conn::makeAccepted(fd, true, std::move(t));
        CHECK(R().add(c, fd) != 0);
        c->beginServer(0, [](Conn&, bool ok) { CHECK(ok); });
        CHECK(c->phase() == Conn::Phase::Open);
    });
    return c;
}

/// Checks that a connection passes from one protocol to the next without losing input.
///
/// The peer sends a line and ten more bytes at once. The transport takes them all, so nothing more will be announced
/// for the socket. The first protocol reads the line and two bytes past it. The second must get those two bytes, and
/// then the rest that is still in the transport, in order, and send all ten back. The connection then closes, and the
/// close hook runs.
///
/// A second connection is taken from the `FaceProtocol`, which serves the two streams of an Elm socket. The new
/// protocol gets the leftover given to it, and a stream read requested afterwards fails with ECANCELED and the reason
/// set for that.
void testConnProtocolHandoff() {
    std::printf("Conn: protocol hand-off with leftover and transport-buffered bytes\n");
    int sv[2];
    CHECK(makePair(sv));
    // Sent before the connection exists, so that the first read takes it all.
    sendAll(sv[1], "UPGRADE\nhelloworld");
    auto log = std::make_shared<ProtoLog>();
    auto c = openConn(sv[0], std::make_unique<ChunkTransport>(sv[0], 5));
    onReactor([&] {
        CHECK(c->face() != nullptr);   // a new `Conn` has a `FaceProtocol`
        c->addCloseHook([log](Conn&) { log->closed = true; });
        c->setProtocol(std::make_unique<ProtoLine>(log), std::string());
    });
    CHECK(waitUntil([&] { return log->lineDone.load(); }));
    // The deliveries were "UPGRA" and "DE\nhe". "lloworld" is still in the transport.
    CHECK(log->leftover == "he");
    std::this_thread::sleep_for(std::chrono::milliseconds(30));
    onReactor([&] {
        CHECK(c->face() == nullptr);   // the current protocol is `ProtoLine`
        c->setProtocol(std::make_unique<ProtoEcho>(log, 10), log->leftover);
    });
    CHECK(recvExactly(sv[1], 10) == "helloworld");
    CHECK(peerSeesEof(sv[1]));   // after the echo, the connection ends its output
    ::close(sv[1]);              // lets the connection finish its close
    CHECK(waitUntil([&] { return log->closed.load(); }));
    auto ev = log->snapshot();
    std::vector<std::string> expectPrefix{"A:open", "A:line:UPGRADE", "B:open", "B:data:he",
                                          "B:data:llowo", "B:data:rld"};
    std::vector<std::string> data;
    for (const auto& e : ev) {
        if (e.rfind("A:", 0) == 0 || e.rfind("B:open", 0) == 0 || e.rfind("B:data:", 0) == 0) {
            data.push_back(e);
        }
    }
    CHECK(data == expectPrefix);
    CHECK(std::count(ev.begin(), ev.end(), std::string("B:written:0")) == 3);
    CHECK(c->phase() == Conn::Phase::Closed);

    int sp[2];
    CHECK(makePair(sp));
    auto c2 = openConn(sp[0], nullptr);
    auto log2 = std::make_shared<ProtoLog>();
    onReactor([&] {
        CHECK(c2->face() && c2->face()->idle());
        c2->setFaceDetachedReason("upgraded");
        c2->setProtocol(std::make_unique<ProtoEcho>(log2, 0), "x");   // "x" is the leftover
    });
    CHECK(recvExactly(sp[1], 1) == "x");
    drainResults();
    onReactor([&] { c2->reqRead(77, 5, 1024); });
    auto res = popChannel(1);
    CHECK(res.size() == 1 && res[0].channelId == 77 && res[0].err == ECANCELED &&
          res[0].reason == "upgraded");
    sendAll(sp[1], "abc");
    CHECK(recvExactly(sp[1], 3) == "abc");
    ::close(sp[1]);   // the end of input makes `ProtoEcho` close
    CHECK(waitUntil([&] { return c2->phase() == Conn::Phase::Closed; }));
    CHECK(log2->has("B:eof"));
}

/// A protocol that sets several deadlines when it opens and records each one that fires. It wants no input.
///
/// The heartbeat deadline is set again, once, when it first fires.
class ProtoTimers final : public ConnProtocol {
public:
    /// One call of `onTimer`: the timer id, the time of the call, and the deadline that was set. Times are
    /// `IoReactor::nowMs`.
    struct Fired {
        int id;
        int64_t at;
        int64_t deadline;
    };
    std::mutex mu;
    std::vector<Fired> fired;   ///< Guarded by `mu`.
    int64_t base = 0;   ///< The time at which the protocol opened.
    int64_t want[Conn::kMaxTimers] = {};   ///< The deadline last set for each timer id, or 0 for none.
    bool rearmed = false;

    void onOpen(Conn& c) override {
        base = R().nowMs();
        auto set = [&](int id, int64_t off) {
            want[id] = off ? base + off : 0;
            c.setDeadline(id, want[id]);
        };
        set(Conn::kTimerIdle, 60);
        set(Conn::kTimerHeartbeat, 20);
        set(Conn::kTimerHeaders, 40);
        set(Conn::kTimerPong, 40);             // the same time as the headers deadline
        set(Conn::kTimerCloseHandshake, 30);
        set(Conn::kTimerCloseHandshake, 0);    // cancelled
        set(Conn::kTimerRequest, 10);
        set(Conn::kTimerRequest, 50);          // replaced
        CHECK(c.deadline(Conn::kTimerRequest) == base + 50);
        CHECK(c.deadline(Conn::kTimerCloseHandshake) == 0);
    }
    void onTimer(Conn& c, int id) override {
        int64_t now = R().nowMs();
        {
            std::lock_guard<std::mutex> lk(mu);
            fired.push_back(Fired{id, now, want[id]});
        }
        CHECK(c.deadline(id) == 0);   // cleared before the call
        if (id == Conn::kTimerHeartbeat && !rearmed) {
            rearmed = true;
            want[id] = now + 15;
            c.setDeadline(id, want[id]);
        }
    }
    void onData(Conn&, std::string_view) override {}
    void onEof(Conn&) override {}
    void onError(Conn&, int, const std::string&) override {}
    void onCloseAll(Conn&) override {}
    bool wantsRead() const override { return false; }
};

/// Checks that the deadlines of one connection fire once each, never early, in order of time and, for two at the same
/// time, of timer id.
///
/// One deadline that was cancelled does not fire, one that was replaced fires at its later time, and one set again
/// from `onTimer` fires again. A deadline reads as 0 while its callback runs. After `abort`, none fires.
void testConnMultiTimer() {
    std::printf("Conn: several deadlines on one reactor timer (order, tie, replace, cancel, re-arm)\n");
    int sv[2];
    CHECK(makePair(sv));
    auto c = openConn(sv[0], nullptr);
    auto* pt = new ProtoTimers();
    onReactor([&] { c->setProtocol(std::unique_ptr<ConnProtocol>(pt), std::string()); });
    CHECK(waitUntil([&] {
        std::lock_guard<std::mutex> lk(pt->mu);
        return pt->fired.size() >= 6;
    }, 3000));
    std::this_thread::sleep_for(std::chrono::milliseconds(120));   // nothing else fires
    std::vector<int> order;
    bool early = false;
    {
        std::lock_guard<std::mutex> lk(pt->mu);
        for (const auto& f : pt->fired) {
            order.push_back(f.id);
            if (f.at < f.deadline) early = true;
        }
    }
    CHECK(!early);
    // The second heartbeat is left out of the order. Its deadline is 15 ms after the first one fired, so its place
    // among the others depends on how late the reactor woke.
    std::vector<int> fixedOrder;
    int heartbeats = 0;
    for (int id : order) {
        if (id == Conn::kTimerHeartbeat && ++heartbeats > 1) continue;
        fixedOrder.push_back(id);
    }
    CHECK(heartbeats == 2);
    CHECK((fixedOrder == std::vector<int>{Conn::kTimerHeartbeat, Conn::kTimerHeaders, Conn::kTimerPong,
                                          Conn::kTimerRequest, Conn::kTimerIdle}));
    onReactor([&] {
        c->setDeadline(Conn::kTimerIdle, R().nowMs() + 30);
        c->setDeadline(Conn::kTimerIdle, 0);
        c->setDeadline(Conn::kTimerPong, R().nowMs() + 40);
        c->abort(false);
        CHECK(c->deadline(Conn::kTimerPong) == 0);
    });
    std::this_thread::sleep_for(std::chrono::milliseconds(80));
    {
        std::lock_guard<std::mutex> lk(pt->mu);
        CHECK(pt->fired.size() == 6);
    }
    CHECK(peerSeesEof(sv[1]));
    ::close(sv[1]);
}

/// Checks a listener in callback mode, where a function gives each accepted connection its protocol, with a limit of
/// one open connection.
///
/// A second client can connect and send, but gets no answer for 300 ms and no protocol is made for it. Once the first
/// connection has closed, the second is accepted and answered. The count of open connections is 1 in between and 0 at
/// the end.
void testListenerCallbackMode() {
    std::printf("Listener: callback mode (protocol factory, maxConnections credit)\n");
    int lfd = ::socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    CHECK(lfd >= 0);
    struct sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    a.sin_port = 0;
    CHECK(::bind(lfd, reinterpret_cast<sockaddr*>(&a), sizeof(a)) == 0);
    CHECK(::listen(lfd, 16) == 0);
    socklen_t al = sizeof(a);
    CHECK(::getsockname(lfd, reinterpret_cast<sockaddr*>(&a), &al) == 0);
    auto log = std::make_shared<ProtoLog>();
    std::atomic<int> made{0};
    auto l = std::make_shared<ListenerHandler>(lfd, 1, 0, false, std::string(), false, nullptr);
    l->setCallbackMode([log, &made](Conn& c) -> std::unique_ptr<ConnProtocol> {
        ++made;
        CHECK(c.phase() == Conn::Phase::Open && c.tlsInfo() == nullptr);
        return std::make_unique<ProtoEcho>(log, 0);
    }, 1);
    onReactor([&] { l->start(); });
    auto dial = [&]() {
        int fd = ::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
        CHECK(::connect(fd, reinterpret_cast<sockaddr*>(&a), sizeof(a)) == 0);
        return fd;
    };
    int c1 = dial();
    sendAll(c1, "one");
    CHECK(recvExactly(c1, 3) == "one");
    int c2 = dial();   // the kernel completes the connect; the listener does not accept it yet
    sendAll(c2, "two");
    CHECK(recvExactly(c2, 3, 300).empty());
    int64_t open = -1;
    onReactor([&] { open = l->openConnections(); });
    CHECK(open == 1);
    CHECK(made == 1);
    ::shutdown(c1, SHUT_WR);   // makes `ProtoEcho` close the connection
    CHECK(peerSeesEof(c1));
    ::close(c1);
    CHECK(recvExactly(c2, 3) == "two");
    CHECK(made == 2);
    ::close(c2);
    CHECK(waitUntil([&] {
        int64_t n = -1;
        onReactor([&] { n = l->openConnections(); });
        return n == 0;
    }));
    onReactor([&] { l->close(); });
}

// ---------------------------------------------------------------------------
// HTTP/1.x connections of an Http.Server: `Http1Protocol` behind a listener in callback mode, driven over real sockets.
//
// The eco thread's tables of servers and requests are not used. The tests take the events from the queue in front of
// them, and answer a request with `http1Respond` on the reactor thread. A `Request` event is one request that waits
// for an answer. A `ConnGone` event says that a connection has ended while a request on it was unanswered.
// ---------------------------------------------------------------------------

/// A listening server under test, made by `startH1` or `startH2`. Nothing closes it when this is destroyed: a test
/// closes `l` on the reactor thread. `rs` and `l` are null and `port` is 0 if it could not listen.
struct H1Server {
    int port = 0;
    std::shared_ptr<HttpSrvT::ServerReactorState> rs;
    std::shared_ptr<ListenerHandler> l;
};

/// Starts an HTTP/1.x server on a free port of 127.0.0.1, with server id 99 and generation 7, and returns it. `tweak`
/// is called once to change the default settings first.
///
/// Also checks that the listening socket is non-blocking and close-on-exec.
H1Server startH1(const std::function<void(HttpSrvT::ServerConfig&)>& tweak) {
    H1Server s;
    HttpSrvT::ListenResult lr = HttpSrvT::listenOn("127.0.0.1", 0);
    CHECK(lr.fd >= 0 && lr.boundPort > 0);
    if (lr.fd < 0) return s;
    CHECK((::fcntl(lr.fd, F_GETFL) & O_NONBLOCK) != 0);
    CHECK((::fcntl(lr.fd, F_GETFD) & FD_CLOEXEC) != 0);
    auto cfg = std::make_shared<HttpSrvT::ServerConfig>();
    cfg->serverId = 99;
    cfg->gen = 7;
    cfg->fallbackAuthority = "127.0.0.1:" + std::to_string(lr.boundPort);
    tweak(*cfg);
    s.rs = std::make_shared<HttpSrvT::ServerReactorState>();
    s.rs->cfg = cfg;
    s.l = std::make_shared<ListenerHandler>(lr.fd, 99, 7, false, std::string(), false, nullptr);
    auto rs = s.rs;
    s.l->setCallbackMode([rs](Conn& c) { return HttpSrvT::makeHttp1Protocol(c, rs); }, -1);
    auto l = s.l;
    onReactor([l] { l->start(); });
    s.port = static_cast<int>(lr.boundPort);
    return s;
}

/// Returns up to `n` events of the HTTP servers, waiting at most `timeoutMs` for them, as `popN` does.
std::vector<HttpSrvT::HttpEvent> popHttp(size_t n, int timeoutMs = 5000) {
    return popN<HttpSrvT::HttpEvent>(n, timeoutMs, [](HttpSrvT::HttpEvent& e) {
        return HttpSrvT::httpTablesPopEventForTest(e);
    });
}

/// Returns the next event, which is checked to be a `Request`. If none comes within 5 seconds, records a failed check
/// and returns an empty event.
HttpSrvT::HttpEvent popRequest() {
    auto evs = popHttp(1);
    CHECK(evs.size() == 1 && evs[0].kind == HttpSrvT::HttpEvent::Kind::Request);
    return evs.empty() ? HttpSrvT::HttpEvent{} : std::move(evs[0]);
}

/// Answers the request of `ev` with `status`, `headers` and `body`, on the reactor thread, and returns whether the
/// connection accepted the answer. It serves both `Http1Protocol` and `Http2Protocol`.
///
/// If `doneErr` is not null, it receives the result of the write, 0 or an errno, once that is known, which may be
/// after this returns. It stays as it was if the answer is not accepted.
bool h1Respond(const HttpSrvT::HttpEvent& ev, int64_t status, const std::string& body,
               std::vector<std::pair<std::string, std::string>> headers = {},
               std::shared_ptr<std::atomic<int>> doneErr = nullptr) {
    bool ok = false;
    onReactor([&] {
        HttpSrvT::ResponseData r;
        r.status = status;
        r.body = body;
        r.headers = std::move(headers);
        std::function<void(int)> done = [doneErr](int e) {
            if (doneErr) doneErr->store(e);
        };
        ok = HttpSrvT::http1Respond(ev.conn.lock(), ev.key, std::move(r), false, done);
    });
    return ok;
}

/// Returns how often `sub`, which must not be empty, occurs in `s`, overlapping occurrences included.
size_t countOf(const std::string& s, const std::string& sub) {
    size_t n = 0;
    for (size_t i = s.find(sub); i != std::string::npos; i = s.find(sub, i + 1)) ++n;
    return n;
}

/// Sends `req` on a new connection to `port` and returns all that comes back until the connection ends, or for at
/// most 5 seconds. It is for requests that the server answers itself and then closes. It does not check that no
/// `Request` event is posted.
std::string rejected(int port, const std::string& req) {
    int c = connectTo(port);
    sendAll(c, req);
    std::string out = readToEof(c);
    ::close(c);
    return out;
}

/// Checks how HTTP/1.x connections stay open and end, and how requests are read from them.
///
/// - Of three requests sent at once, the second is delivered only when the first is answered. The answers come in
///   order, and the last, whose own headers ask for a close, announces one. A second answer to one request is
///   refused.
/// - An HTTP/1.0 request without a Host gets the server's address in its URL. Its answer announces a close, unless
///   the request asks for keep-alive.
/// - A chunked body that follows a header split over two writes is put together, and a repeated header is kept twice,
///   in order.
/// - A 204 answer has no Content-Length. A client that ends its output after a request still gets the answer.
///
/// A HEAD request is checked to get the length of the body. The test does not look for a body after it.
void testHttp1KeepAlivePipeline() {
    std::printf("Http1: keep-alive, pipelining (one in flight, in order), HTTP/1.0, chunked, HEAD\n");
    H1Server a = startH1([](HttpSrvT::ServerConfig&) {});
    {
        HttpSrvT::HttpEvent stale;
        while (HttpSrvT::httpTablesPopEventForTest(stale)) {
        }
    }
    int c = connectTo(a.port);
    sendAll(c, "GET /one HTTP/1.1\r\nHost: h\r\n\r\n"
               "GET /two HTTP/1.1\r\nHost: h\r\n\r\n"
               "POST /three?x=1 HTTP/1.1\r\nHost: h:81\r\nContent-Length: 3\r\n\r\nabc");
    HttpSrvT::HttpEvent e1 = popRequest();
    CHECK(e1.req.method == "GET" && e1.req.url == "http://h/one" && e1.req.flags == 1);
    CHECK(e1.req.upgrade.empty() && e1.serverId == 99 && e1.gen == 7 && e1.key > 0);
    CHECK(popHttp(1, 150).empty());   // "/two" waits until "/one" is answered
    auto done1 = std::make_shared<std::atomic<int>>(-1);
    CHECK(h1Respond(e1, 200, "r1", {{"Content-Type", "text/plain"}}, done1));
    CHECK(!h1Respond(e1, 200, "again"));   // a request is answered once
    HttpSrvT::HttpEvent e2 = popRequest();
    CHECK(e2.req.url == "http://h/two" && e2.key != e1.key);
    CHECK(h1Respond(e2, 404, "r2"));
    HttpSrvT::HttpEvent e3 = popRequest();
    CHECK(e3.req.method == "POST" && e3.req.url == "http://h:81/three?x=1" && e3.req.body == "abc");
    CHECK(h1Respond(e3, 200, "r3", {{"Connection", "close"}}));   // the answer asks to close
    std::string all = readToEof(c);
    ::close(c);
    CHECK(waitUntil([&] { return done1->load() == 0; }));
    size_t p1 = all.find("\r\n\r\nr1"), p2 = all.find("\r\n\r\nr2"), p3 = all.find("\r\n\r\nr3");
    CHECK(p1 != std::string::npos && p2 != std::string::npos && p3 != std::string::npos);
    CHECK(p1 < p2 && p2 < p3);
    CHECK(countOf(all, "Connection: keep-alive\r\n") == 2);
    CHECK(countOf(all, "Connection: close\r\n") == 1);
    CHECK(contains(all, "HTTP/1.1 404 Not Found\r\n"));

    // HTTP/1.0
    c = connectTo(a.port);
    sendAll(c, "GET /old HTTP/1.0\r\n\r\n");
    HttpSrvT::HttpEvent e4 = popRequest();
    CHECK(e4.req.url == "http://127.0.0.1:" + std::to_string(a.port) + "/old");
    CHECK(e4.req.flags == 0);
    CHECK(h1Respond(e4, 200, "old"));
    std::string r4 = readToEof(c);
    ::close(c);
    CHECK(contains(r4, "Connection: close\r\n\r\nold"));
    c = connectTo(a.port);
    sendAll(c, "GET /ka HTTP/1.0\r\nConnection: keep-alive\r\n\r\n");
    HttpSrvT::HttpEvent e5 = popRequest();
    CHECK(h1Respond(e5, 200, "ka"));
    CHECK(contains(readUntil(c, "\r\n\r\nka"), "Connection: keep-alive\r\n"));
    // A second request on the same connection.
    sendAll(c, "HEAD /h HTTP/1.0\r\nConnection: keep-alive\r\n\r\n");
    HttpSrvT::HttpEvent e6 = popRequest();
    CHECK(e6.req.method == "HEAD" && e6.req.isHead);
    CHECK(h1Respond(e6, 200, "body"));
    std::string r6 = readUntil(c, "\r\n\r\n");
    CHECK(contains(r6, "Content-Length: 4\r\n"));
    ::close(c);

    // The pause makes it likely that the server reads the two parts separately.
    c = connectTo(a.port);
    sendAll(c, "POST /c HTTP/1.1\r\nHost: h\r\nX-Dup: 1\r\nX-D");
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    sendAll(c, "up: 2\r\nTransfer-Encoding: chunked\r\n\r\n5\r\nhello\r\n6\r\n world\r\n0\r\n\r\n");
    HttpSrvT::HttpEvent e7 = popRequest();
    CHECK(e7.req.body == "hello world");
    CHECK(e7.req.headers.size() == 4);
    if (e7.req.headers.size() == 4) {
        CHECK(e7.req.headers[1].first == "X-Dup" && e7.req.headers[1].second == "1");
        CHECK(e7.req.headers[2].first == "X-Dup" && e7.req.headers[2].second == "2");
    }
    CHECK(h1Respond(e7, 204, "ignored"));
    std::string r7 = readUntil(c, "\r\n\r\n");
    CHECK(r7.rfind("HTTP/1.1 204 No Content\r\n", 0) == 0 && !contains(r7, "Content-Length"));
    // The client ends its output while it waits for the answer.
    sendAll(c, "GET /last HTTP/1.1\r\nHost: h\r\n\r\n");
    ::shutdown(c, SHUT_WR);
    HttpSrvT::HttpEvent e8 = popRequest();
    std::this_thread::sleep_for(std::chrono::milliseconds(50));   // time for the server to notice the end of input
    CHECK(h1Respond(e8, 200, "last"));
    std::string r8 = readToEof(c);
    CHECK(contains(r8, "Connection: close\r\n\r\nlast"));
    ::close(c);
    onReactor([&] { a.l->close(); });
}

/// Checks the requests that a server with small limits refuses by itself, and the status it gives.
///
/// - 413 for a body over the limit, by its Content-Length or by the chunks received, without a 100 Continue in the
///   case that asked for one. 417 for an unknown expectation. 431 for a long header and for a long URL.
/// - 400 for eight requests with a missing, repeated or invalid Host, and for eight that are malformed or whose
///   length can be read in two ways, which a proxy in front might read differently.
/// - Some answer for a version of 2.0. Its status is not checked.
///
/// An accepted expectation gets 100 Continue before the body is sent, and four valid Host values are delivered. After
/// all this, no `Request` event is left over from the refused ones.
void testHttp1Limits() {
    std::printf("Http1: limits, 100-continue, Host rules, strict parsing\n");
    H1Server a = startH1([](HttpSrvT::ServerConfig& c) {
        c.maxHeaderSize = 2048;
        c.maxBodySize = 1000;
    });
    int c = connectTo(a.port);
    sendAll(c, "PUT /up HTTP/1.1\r\nHost: h\r\nContent-Length: 3\r\nExpect: 100-Continue\r\n\r\n");
    CHECK(readUntil(c, "\r\n\r\n") == "HTTP/1.1 100 Continue\r\n\r\n");
    sendAll(c, "abc");
    HttpSrvT::HttpEvent e1 = popRequest();
    CHECK(e1.req.body == "abc");
    CHECK(h1Respond(e1, 200, "ok"));
    CHECK(contains(readUntil(c, "\r\n\r\nok"), "Connection: keep-alive"));
    ::close(c);

    std::string big = rejected(a.port, "PUT /up HTTP/1.1\r\nHost: h\r\nContent-Length: 5000\r\n"
                                       "Expect: 100-continue\r\n\r\n");
    CHECK(big.rfind("HTTP/1.1 413 Payload Too Large\r\n", 0) == 0);
    CHECK(!contains(big, "100 Continue") && contains(big, "Connection: close\r\n"));
    CHECK(rejected(a.port, "PUT /up HTTP/1.1\r\nHost: h\r\nContent-Length: 1001\r\n\r\n")
              .rfind("HTTP/1.1 413 ", 0) == 0);
    std::string chunks = "POST /c HTTP/1.1\r\nHost: h\r\nTransfer-Encoding: chunked\r\n\r\n";
    for (int i = 0; i < 3; ++i) chunks += "190\r\n" + std::string(400, 'x') + "\r\n";
    chunks += "0\r\n\r\n";
    CHECK(rejected(a.port, chunks).rfind("HTTP/1.1 413 ", 0) == 0);
    CHECK(rejected(a.port, "GET / HTTP/1.1\r\nHost: h\r\nExpect: later\r\n\r\n")
              .rfind("HTTP/1.1 417 Expectation Failed\r\n", 0) == 0);
    CHECK(rejected(a.port, "GET / HTTP/1.1\r\nHost: h\r\nX-Big: " + std::string(3000, 'y') + "\r\n\r\n")
              .rfind("HTTP/1.1 431 Request Header Fields Too Large\r\n", 0) == 0);
    CHECK(rejected(a.port, "GET /" + std::string(3000, 'u') + " HTTP/1.1\r\nHost: h\r\n\r\n")
              .rfind("HTTP/1.1 431 ", 0) == 0);

    const char* badHosts[] = {
        "GET / HTTP/1.1\r\n\r\n",
        "GET / HTTP/1.1\r\nHost: a\r\nHost: a\r\n\r\n",
        "GET / HTTP/1.1\r\nHost: a b\r\n\r\n",
        "GET / HTTP/1.1\r\nHost: \r\n\r\n",
        "GET / HTTP/1.1\r\nHost: a:80x\r\n\r\n",
        "GET / HTTP/1.1\r\nHost: [::1\r\n\r\n",
        "GET / HTTP/1.1\r\nHost: a/b\r\n\r\n",
        "GET / HTTP/1.0\r\nHost: a\r\nHost: b\r\n\r\n",
    };
    for (const char* req : badHosts) {
        std::string out = rejected(a.port, req);
        CHECK(out.rfind("HTTP/1.1 400 Bad Request\r\n", 0) == 0);
        if (out.rfind("HTTP/1.1 400 ", 0) != 0) std::fprintf(stderr, "    (host case: %s)\n", req);
    }
    for (const char* host : {"[::1]:8080", "127.0.0.1", "xn--bcher-kva.example:1", "a%41b"}) {
        c = connectTo(a.port);
        sendAll(c, std::string("GET /h HTTP/1.1\r\nHost: ") + host + "\r\n\r\n");
        HttpSrvT::HttpEvent e = popRequest();
        CHECK(e.req.url == std::string("http://") + host + "/h");
        CHECK(h1Respond(e, 200, "", {{"Connection", "close"}}));
        (void)readToEof(c);
        ::close(c);
    }

    // Malformed requests, and requests whose end is ambiguous.
    const char* smuggles[] = {
        "NOT AN HTTP REQUEST\r\n\r\n",
        "POST / HTTP/1.1\r\nHost: h\r\nContent-Length: 3\r\nTransfer-Encoding: chunked\r\n\r\n0\r\n\r\n",
        "POST / HTTP/1.1\r\nHost: h\r\nContent-Length: 3\r\nContent-Length: 4\r\n\r\nabcd",
        "POST / HTTP/1.1\r\nHost: h\r\nTransfer-Encoding: chunked, identity\r\n\r\n0\r\n\r\n",
        "GET / HTTP/1.1\r\nHost: h\r\nX-Fold: a\r\n b\r\n\r\n",
        "GET / HTTP/1.1\nHost: h\n\n",
        "GET / HTTP/1.1\r\nHost : h\r\n\r\n",
        "GET / HTTP/1.1\r\nHost: h\r\nX\x01Y: 1\r\n\r\n",
    };
    for (const char* req : smuggles) {
        std::string out = rejected(a.port, req);
        CHECK(out.rfind("HTTP/1.1 400 Bad Request\r\n", 0) == 0 && contains(out, "Connection: close"));
        if (out.rfind("HTTP/1.1 400 ", 0) != 0) std::fprintf(stderr, "    (smuggle case %zu: %s)\n", std::strlen(req), out.substr(0, 40).c_str());
    }
    CHECK(rejected(a.port, "GET / HTTP/2.0\r\nHost: h\r\n\r\n").rfind("HTTP/1.1 ", 0) == 0);
    CHECK(popHttp(1, 100).empty());   // no refused request was delivered
    onReactor([&] { a.l->close(); });
}

/// Checks requests that ask to leave HTTP, and clients that vanish.
///
/// - An upgrade request is delivered with the first protocol it names, in lower case, and waits as pending. An
///   ordinary answer declines it and announces a close.
/// - Taking a pending upgrade over gives the bytes that followed the request. The request is then no longer pending,
///   and ending the connection posts no `ConnGone`.
/// - An upgrade request with a body, and a CONNECT, are delivered as ordinary requests, and their answers announce a
///   close.
/// - A reset while a request waits posts `ConnGone` with the request's key, and an answer is then refused.
void testHttp1UpgradeConnectGone() {
    std::printf("Http1: upgrade pending / declined / hand-off head, CONNECT, ConnGone\n");
    H1Server a = startH1([](HttpSrvT::ServerConfig&) {});
    // Declined.
    int c = connectTo(a.port);
    sendAll(c, "GET /ws HTTP/1.1\r\nHost: h\r\nUpgrade: WebSocket, foo\r\n"
               "Connection: keep-alive, Upgrade\r\n\r\nEXTRA");
    HttpSrvT::HttpEvent e1 = popRequest();
    CHECK(e1.req.upgrade == "websocket" && e1.req.method == "GET");
    bool pending = false;
    onReactor([&] {
        auto conn = e1.conn.lock();
        auto* p = conn ? dynamic_cast<HttpSrvT::Http1Protocol*>(conn->protocol()) : nullptr;
        pending = p && p->upgradePending(e1.key) && !p->upgradePending(e1.key + 1000);
    });
    CHECK(pending);
    CHECK(h1Respond(e1, 426, "no", {{"Upgrade", "websocket"}}));
    std::string r1 = readToEof(c);
    ::close(c);
    CHECK(r1.rfind("HTTP/1.1 426 Upgrade Required\r\n", 0) == 0);
    CHECK(contains(r1, "Connection: close\r\n\r\nno"));

    // Taken over.
    c = connectTo(a.port);
    sendAll(c, "GET /ws HTTP/1.1\r\nHost: h\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n\r\nFRAME1");
    HttpSrvT::HttpEvent e2 = popRequest();
    std::this_thread::sleep_for(std::chrono::milliseconds(30));
    std::string head;
    bool after = true;
    onReactor([&] {
        auto conn = e2.conn.lock();
        auto* p = conn ? dynamic_cast<HttpSrvT::Http1Protocol*>(conn->protocol()) : nullptr;
        if (p) {
            head = p->takeUpgradeHead(*conn, e2.key);
            after = p->upgradePending(e2.key);
            conn->abort(false);
        }
    });
    CHECK(head == "FRAME1" && !after);
    CHECK(popHttp(1, 100).empty());   // no `ConnGone`
    ::close(c);

    // With a body.
    c = connectTo(a.port);
    sendAll(c, "POST /ws HTTP/1.1\r\nHost: h\r\nUpgrade: websocket\r\nConnection: upgrade\r\n"
               "Content-Length: 2\r\n\r\nhi");
    HttpSrvT::HttpEvent e3 = popRequest();
    CHECK(e3.req.upgrade.empty() && e3.req.body == "hi");
    CHECK(h1Respond(e3, 200, "x"));
    CHECK(contains(readToEof(c), "Connection: close"));
    ::close(c);

    c = connectTo(a.port);
    sendAll(c, "CONNECT example.com:443 HTTP/1.1\r\nHost: example.com:443\r\n\r\n");
    HttpSrvT::HttpEvent e4 = popRequest();
    CHECK(e4.req.method == "CONNECT" && e4.req.upgrade.empty());
    CHECK(e4.req.target == "example.com:443");
    CHECK(h1Respond(e4, 200, "tunnel?"));
    std::string r4 = readToEof(c);
    CHECK(r4.rfind("HTTP/1.1 200 OK\r\n", 0) == 0 && contains(r4, "Connection: close"));
    ::close(c);

    // With a zero linger time, closing resets the connection.
    c = connectTo(a.port);
    sendAll(c, "GET /gone HTTP/1.1\r\nHost: h\r\n\r\n");
    HttpSrvT::HttpEvent e5 = popRequest();
    struct linger lg{1, 0};
    ::setsockopt(c, SOL_SOCKET, SO_LINGER, &lg, sizeof(lg));
    ::close(c);
    auto gone = popHttp(1);
    CHECK(gone.size() == 1 && gone[0].kind == HttpSrvT::HttpEvent::Kind::ConnGone &&
          gone[0].key == e5.key && gone[0].serverId == 99);
    CHECK(!h1Respond(e5, 200, "late"));
    onReactor([&] { a.l->close(); });
}

/// Checks the timeouts of an HTTP/1.x connection and what closing the server does to its connections.
///
/// - A request whose headers, or whose body, does not end in time gets 408, and a kept connection closes without a
///   further answer when nothing follows. Each takes no less than its timeout, give or take 50 ms, and under 3
///   seconds. Neither the headers timeout nor the keep-alive timeout ends a connection whose request waits for its
///   answer. The wait is too short to show the same of the request timeout.
/// - A new connection that sends nothing gets no answer. The check would also pass if the server never closed it.
/// - Closing the server sends nothing more to an idle connection, refuses new ones, and lets a waiting request be
///   answered with `Connection: close`. When the deadline given for that passes, `ConnGone` is posted and the client
///   gets no answer.
void testHttp1TimeoutsAndClose() {
    std::printf("Http1: headers / request / keep-alive timeouts, server close\n");
    H1Server b = startH1([](HttpSrvT::ServerConfig& c) {
        c.headersMs = 200;
        c.requestMs = 400;
        c.keepAliveMs = 200;
    });
    auto t0 = Clock::now();
    std::string r = rejected(b.port, "GET / HTTP/1.1\r\nHost: h\r\n");   // the headers never end
    auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - t0).count();
    CHECK(r.rfind("HTTP/1.1 408 Request Timeout\r\n", 0) == 0 && contains(r, "Connection: close"));
    CHECK(ms >= 150 && ms < 3000);
    t0 = Clock::now();
    r = rejected(b.port, "POST / HTTP/1.1\r\nHost: h\r\nContent-Length: 10\r\n\r\nabc");
    ms = std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - t0).count();
    CHECK(r.rfind("HTTP/1.1 408 ", 0) == 0);
    CHECK(ms >= 350 && ms < 3000);
    int c = connectTo(b.port);
    sendAll(c, "GET / HTTP/1.1\r\nHost: h\r\n\r\n");
    HttpSrvT::HttpEvent e = popRequest();
    std::this_thread::sleep_for(std::chrono::milliseconds(300));   // longer than the header and keep-alive timeouts
    CHECK(h1Respond(e, 200, "one"));
    t0 = Clock::now();
    std::string all = readToEof(c);
    ms = std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - t0).count();
    CHECK(countOf(all, "HTTP/1.1 ") == 1 && contains(all, "Connection: keep-alive\r\n\r\none"));
    CHECK(ms >= 150 && ms < 3000);
    ::close(c);
    c = connectTo(b.port);
    CHECK(readToEof(c).empty());
    ::close(c);

    // One idle connection and one with a request waiting, when the server closes.
    H1Server a = startH1([](HttpSrvT::ServerConfig&) {});
    int idle = connectTo(a.port);
    sendAll(idle, "GET /i HTTP/1.1\r\nHost: h\r\n\r\n");
    HttpSrvT::HttpEvent ei = popRequest();
    CHECK(h1Respond(ei, 200, "i"));
    (void)readUntil(idle, "\r\n\r\ni");
    int busy = connectTo(a.port);
    sendAll(busy, "GET /b HTTP/1.1\r\nHost: h\r\n\r\n");
    HttpSrvT::HttpEvent eb = popRequest();
    int64_t open = -1;
    onReactor([&] {
        a.l->close();
        HttpSrvT::http1ServerClosing(a.rs, R().nowMs() + 2000);
        open = static_cast<int64_t>(a.rs->conns.size());
    });
    CHECK(open == 2);   // the idle one has ended its output, and waits for the client to end its own
    CHECK(readToEof(idle).empty());
    ::close(idle);
    CHECK(connectTo(a.port) < 0);   // nothing listens there any more
    CHECK(h1Respond(eb, 200, "b"));
    std::string rb = readToEof(busy);
    CHECK(contains(rb, "Connection: close\r\n\r\nb"));
    ::close(busy);
    // A request that is not answered before the deadline.
    H1Server d = startH1([](HttpSrvT::ServerConfig&) {});
    c = connectTo(d.port);
    sendAll(c, "GET /slow HTTP/1.1\r\nHost: h\r\n\r\n");
    HttpSrvT::HttpEvent es = popRequest();
    onReactor([&] {
        d.l->close();
        HttpSrvT::http1ServerClosing(d.rs, R().nowMs() + 100);
    });
    auto gone = popHttp(1);
    CHECK(gone.size() == 1 && gone[0].kind == HttpSrvT::HttpEvent::Kind::ConnGone &&
          gone[0].key == es.key);
    CHECK(readToEof(c).empty());
    ::close(c);
    onReactor([&] { b.l->close(); });
}

/// Checks that `quiesce` is acknowledged, that afterwards a submitted command does not run within 100 ms and the loop
/// makes no further iteration, and that `closeAll` and a second `quiesce` return.
///
/// Nothing can use the reactor after this, so it must be the last test that `main` runs.
void testReactorQuiesce() {
    std::printf("IoReactor: quiesce\n");
    auto& r = R();
    std::atomic<bool> ran{false};
    onReactor([] {});
    // The time is generous, and how long it takes is not checked, since that would depend on the machine's load.
    CHECK(r.quiesce(5000));
    r.submit([&ran] { ran = true; });
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    CHECK(!ran.load());
    uint64_t it = r.loopIterations();
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    CHECK(r.loopIterations() == it);
    r.closeAll();   // must return, although no command runs any more
    CHECK(r.quiesce(10));   // still acknowledged
}


// ---------------------------------------------------------------------------
// HTTP/2: `Http2Protocol` behind a listener in callback mode, driven by a client session of the nghttp2 library over a
// blocking socket. There is no TLS, so the choice of HTTP/2 by ALPN is not exercised. Events are taken and answered as
// for HTTP/1.x above. A stream here is one request and its response, named by an id.
// ---------------------------------------------------------------------------

/// What an `H2Client` has received on one stream. `code` is the HTTP/2 error code the stream closed with, and means
/// something only once `closed` is set. Response headers other than `:status` are not kept.
struct H2Resp {
    std::string status, body;
    bool closed = false;
    uint32_t code = 0;
};

/// An HTTP/2 client with one connection. It sends and receives only inside `request`, `pump` and `pumpUntil`.
///
/// It owns its socket and its nghttp2 session, and frees both when destroyed. nghttp2 keeps a pointer to it, so it
/// must not be copied or moved, which nothing prevents.
struct H2Client {
    int fd = -1;   ///< A test that closes it early must set it to -1.
    nghttp2_session* s = nullptr;
    std::map<int32_t, H2Resp> resp;   ///< By stream id.
    int64_t goaway = -1;   ///< The error code of the last GOAWAY received, or -1 for none.
    bool eof = false;      ///< Whether the connection has ended, orderly or by an error.

    /// Returns the client that nghttp2 passes to the callbacks as `ud`.
    static H2Client* self(void* ud) { return static_cast<H2Client*>(ud); }
    /// Keeps the value of a `:status` field.
    static int onHeader(nghttp2_session*, const nghttp2_frame* f, const uint8_t* n, size_t nl,
                        const uint8_t* v, size_t vl, uint8_t, void* ud) {
        if (std::string(reinterpret_cast<const char*>(n), nl) == ":status")
            self(ud)->resp[f->hd.stream_id].status.assign(reinterpret_cast<const char*>(v), vl);
        return 0;
    }
    /// Appends received DATA to the stream's body.
    static int onData(nghttp2_session*, uint8_t, int32_t sid, const uint8_t* d, size_t l, void* ud) {
        self(ud)->resp[sid].body.append(reinterpret_cast<const char*>(d), l);
        return 0;
    }
    /// Records that a stream has closed, and its error code.
    static int onClose(nghttp2_session*, int32_t sid, uint32_t code, void* ud) {
        auto& r = self(ud)->resp[sid];
        r.closed = true;
        r.code = code;
        return 0;
    }
    /// Records the error code of a GOAWAY.
    static int onFrame(nghttp2_session*, const nghttp2_frame* f, void* ud) {
        if (f->hd.type == NGHTTP2_GOAWAY) self(ud)->goaway = f->goaway.error_code;
        return 0;
    }

    /// Connects to `port` on 127.0.0.1 and queues an empty SETTINGS frame, which the first request or pump sends.
    explicit H2Client(int port) {
        fd = connectTo(port);
        nghttp2_session_callbacks* cbs = nullptr;
        nghttp2_session_callbacks_new(&cbs);
        nghttp2_session_callbacks_set_on_header_callback(cbs, &onHeader);
        nghttp2_session_callbacks_set_on_data_chunk_recv_callback(cbs, &onData);
        nghttp2_session_callbacks_set_on_stream_close_callback(cbs, &onClose);
        nghttp2_session_callbacks_set_on_frame_recv_callback(cbs, &onFrame);
        nghttp2_session_client_new(&s, cbs, this);
        nghttp2_session_callbacks_del(cbs);
        nghttp2_submit_settings(s, NGHTTP2_FLAG_NONE, nullptr, 0);
    }
    ~H2Client() {
        if (s) nghttp2_session_del(s);
        if (fd >= 0) ::close(fd);
    }
    /// Sends a request with the header fields `h`, pseudo fields first, and returns its stream id, or a negative
    /// nghttp2 error. With `end` the request is complete. Without it, the client's side of the stream stays open. It
    /// does not wait for an answer.
    int32_t request(const std::vector<std::pair<std::string, std::string>>& h, bool end = true) {
        std::vector<nghttp2_nv> nva;
        for (const auto& kv : h) {
            nva.push_back({reinterpret_cast<uint8_t*>(const_cast<char*>(kv.first.data())),
                           reinterpret_cast<uint8_t*>(const_cast<char*>(kv.second.data())),
                           kv.first.size(), kv.second.size(), NGHTTP2_NV_FLAG_NONE});
        }
        int32_t id = nghttp2_submit_headers(s, end ? NGHTTP2_FLAG_END_STREAM : NGHTTP2_FLAG_NONE, -1,
                                            nullptr, nva.data(), nva.size(), nullptr);
        pump(0);
        return id;
    }
    /// Sends what is queued and handles what arrives until `pred()` returns true, and returns true. Returns false if
    /// that has not happened when `ms` milliseconds have passed or the connection has ended.
    template <typename P>
    bool pumpUntil(int ms, P pred) {
        auto deadline = Clock::now() + std::chrono::milliseconds(ms);
        for (;;) {
            const uint8_t* d = nullptr;
            nghttp2_ssize n;
            while ((n = nghttp2_session_mem_send2(s, &d)) > 0)
                sendAll(fd, std::string(reinterpret_cast<const char*>(d), static_cast<size_t>(n)));
            if (pred()) return true;
            if (eof || Clock::now() >= deadline) return pred();
            struct pollfd p{fd, POLLIN, 0};
            if (::poll(&p, 1, 10) <= 0) continue;
            char buf[16384];
            ssize_t r = ::recv(fd, buf, sizeof(buf), 0);
            if (r <= 0) {
                eof = true;
                continue;
            }
            nghttp2_session_mem_recv2(s, reinterpret_cast<const uint8_t*>(buf), static_cast<size_t>(r));
        }
    }
    /// Sends what is queued and handles what arrives for `ms` milliseconds. With 0 it only sends.
    void pump(int ms) {
        pumpUntil(ms, [] { return false; });
    }
};

/// Returns the four pseudo fields of a GET for `path` at https://h.test.
std::vector<std::pair<std::string, std::string>> h2Get(const std::string& path) {
    return {{":method", "GET"}, {":scheme", "https"}, {":authority", "h.test"}, {":path", path}};
}

/// Starts a server that speaks only HTTP/2 on a free port of 127.0.0.1, with server id 98 and generation 7, and
/// returns it. `tweak` is called once to change the default settings first.
H1Server startH2(const std::function<void(HttpSrvT::ServerConfig&)>& tweak) {
    H1Server s;
    HttpSrvT::ListenResult lr = HttpSrvT::listenOn("127.0.0.1", 0);
    CHECK(lr.fd >= 0);
    if (lr.fd < 0) return s;
    auto cfg = std::make_shared<HttpSrvT::ServerConfig>();
    cfg->serverId = 98;
    cfg->gen = 7;
    cfg->http2 = true;
    cfg->fallbackAuthority = "127.0.0.1:" + std::to_string(lr.boundPort);
    tweak(*cfg);
    s.rs = std::make_shared<HttpSrvT::ServerReactorState>();
    s.rs->cfg = cfg;
    s.l = std::make_shared<ListenerHandler>(lr.fd, 98, 7, false, std::string(), false, nullptr);
    auto rs = s.rs;
    s.l->setCallbackMode([rs](Conn& c) { return HttpSrvT::makeHttp2Protocol(c, rs); }, -1);
    auto l = s.l;
    onReactor([l] { l->start(); });
    s.port = static_cast<int>(lr.boundPort);
    return s;
}

/// Checks one HTTP/2 connection that carries many requests, and a second whose client may have only two open at a
/// time.
///
/// On the first connection:
///
/// - The settings that the server sends, among them no limit on streams.
/// - How a request is delivered: its URL, target and version, the two cookie fields joined, and no pseudo fields. The
///   answer arrives, and a second answer is refused.
/// - Status 103 is sent as 500, and a HEAD answer has no body. The server itself answers 400 to a Host that differs
///   from the authority, 501 to a CONNECT for an unknown protocol, and 413 to a Content-Length over the limit, and
///   delivers none of them.
/// - A CONNECT for a websocket is delivered before its stream ends, and an ordinary answer to it closes the stream.
///   The error code of that close is not checked.
/// - An answer to a request that the client has reset is refused.
/// - When the server closes, the client gets a GOAWAY without an error, the waiting request is still answered, and
///   the connection ends.
///
/// On the second, the third request is delivered only after one of the first two is answered, and a reset of the
/// connection posts `ConnGone` for both requests still waiting.
///
/// The answer to the first request has headers of its own, two of which HTTP/2 does not allow. That they are dropped,
/// and the other one sent, is not checked.
void testHttp2Protocol() {
    std::printf("Http2: settings, mapping, toH2Nv, own answers, reset keys, cap, GOAWAY, ConnGone\n");
    H1Server a = startH2([](HttpSrvT::ServerConfig& c) {
        c.maxHeaderSize = 4096;
        c.maxBodySize = 100;
    });
    {
        H2Client cl(a.port);
        auto h = h2Get("/a?q=1");
        h.push_back({"cookie", "a=1"});
        h.push_back({"x-test", "yes"});
        h.push_back({"cookie", "b=2"});
        h.push_back({"host", "H.test"});
        int32_t id = cl.request(h);
        cl.pump(100);
        CHECK(nghttp2_session_get_remote_settings(cl.s, NGHTTP2_SETTINGS_ENABLE_CONNECT_PROTOCOL) == 1);
        CHECK(nghttp2_session_get_remote_settings(cl.s, NGHTTP2_SETTINGS_MAX_HEADER_LIST_SIZE) == 4096);
        CHECK(nghttp2_session_get_remote_settings(cl.s, NGHTTP2_SETTINGS_MAX_CONCURRENT_STREAMS) ==
              0xffffffffu);   // not sent, so it reads as the default
        HttpSrvT::HttpEvent ev = popRequest();
        CHECK(ev.req.method == "GET");
        CHECK(ev.req.url == "https://h.test/a?q=1");
        CHECK(ev.req.target == "/a?q=1");
        CHECK(ev.req.flags == 2);
        CHECK(ev.req.upgrade.empty());
        CHECK(ev.req.headers.size() == 3);
        if (ev.req.headers.size() == 3) {
            CHECK(ev.req.headers[0].first == "cookie" && ev.req.headers[0].second == "a=1; b=2");
            CHECK(ev.req.headers[1].first == "x-test");
            CHECK(ev.req.headers[2].first == "host");
        }
        auto doneErr = std::make_shared<std::atomic<int>>(-1);
        CHECK(h1Respond(ev, 200, "hi", {{"X-Reply", "1"}, {"Connection", "close"}, {"TE", "gzip"}},
                        doneErr));
        CHECK(cl.pumpUntil(2000, [&] { return cl.resp[id].closed; }));
        CHECK(cl.resp[id].status == "200" && cl.resp[id].body == "hi" && cl.resp[id].code == 0);
        CHECK(waitUntil([&] { return doneErr->load() == 0; }));
        CHECK(!h1Respond(ev, 200, "again"));   // a request is answered once

        int32_t one = cl.request(h2Get("/one"));
        HttpSrvT::HttpEvent e1 = popRequest();
        CHECK(h1Respond(e1, 103, ""));
        auto head = h2Get("/head");
        head[0].second = "HEAD";
        int32_t hid = cl.request(head);
        HttpSrvT::HttpEvent eh = popRequest();
        CHECK(eh.req.isHead);
        CHECK(h1Respond(eh, 200, "abc"));
        auto bad = h2Get("/bad");
        bad.push_back({"host", "other.test"});
        int32_t bid = cl.request(bad);
        int32_t pid = cl.request({{":method", "CONNECT"}, {":protocol", "chat"}, {":scheme", "https"},
                                  {":authority", "h.test"}, {":path", "/chat"}}, false);
        auto big = h2Get("/big");
        big.push_back({"content-length", "1000"});
        int32_t gid = cl.request(big, false);
        CHECK(cl.pumpUntil(2000, [&] {
            return cl.resp[one].closed && cl.resp[hid].closed && cl.resp[bid].closed &&
                   cl.resp[pid].closed && cl.resp[gid].closed;
        }));
        CHECK(cl.resp[one].status == "500");
        CHECK(cl.resp[hid].status == "200" && cl.resp[hid].body.empty());
        CHECK(cl.resp[bid].status == "400");
        CHECK(cl.resp[pid].status == "501" && cl.resp[pid].code == NGHTTP2_NO_ERROR);
        CHECK(cl.resp[gid].status == "413");
        CHECK(popHttp(1, 100).empty());

        // The client never ends its side of this stream, so only a reset by the server can close it.
        int32_t wid = cl.request({{":method", "CONNECT"}, {":protocol", "websocket"}, {":scheme", "https"},
                                  {":authority", "h.test"}, {":path", "/ws"},
                                  {"sec-websocket-version", "13"}}, false);
        HttpSrvT::HttpEvent ew = popRequest();
        CHECK(ew.req.method == "CONNECT" && ew.req.upgrade == "websocket" && ew.req.url == "https://h.test/ws");
        CHECK(h1Respond(ew, 404, "no"));
        CHECK(cl.pumpUntil(2000, [&] { return cl.resp[wid].closed; }));
        CHECK(cl.resp[wid].status == "404" && cl.resp[wid].body == "no");

        int32_t rid = cl.request(h2Get("/r"));
        HttpSrvT::HttpEvent er = popRequest();
        nghttp2_submit_rst_stream(cl.s, NGHTTP2_FLAG_NONE, rid, NGHTTP2_CANCEL);
        cl.pump(100);
        CHECK(!h1Respond(er, 200, "late"));

        int32_t fid = cl.request(h2Get("/f"));
        HttpSrvT::HttpEvent ef = popRequest();
        onReactor([&] { HttpSrvT::http1ServerClosing(a.rs, R().nowMs() + 2000); });
        CHECK(cl.pumpUntil(2000, [&] { return cl.goaway >= 0; }));
        CHECK(cl.goaway == NGHTTP2_NO_ERROR);
        CHECK(h1Respond(ef, 200, "fin"));
        CHECK(cl.pumpUntil(2000, [&] { return cl.resp[fid].closed && cl.eof; }));
        CHECK(cl.resp[fid].body == "fin");
    }
    onReactor([&] { a.l->close(); });

    H1Server b = startH2([](HttpSrvT::ServerConfig& c) { c.maxConcurrentStreams = 2; });
    {
        H2Client cl(b.port);
        cl.pump(100);
        CHECK(nghttp2_session_get_remote_settings(cl.s, NGHTTP2_SETTINGS_MAX_CONCURRENT_STREAMS) == 2);
        cl.request(h2Get("/1"));
        cl.request(h2Get("/2"));
        int32_t third = cl.request(h2Get("/3"));
        cl.pump(100);
        auto evs = popHttp(2);
        CHECK(evs.size() == 2);
        CHECK(popHttp(1, 200).empty());   // the third request waits
        if (evs.size() == 2) CHECK(h1Respond(evs[0], 200, "1"));
        cl.pump(100);
        HttpSrvT::HttpEvent e3 = popRequest();
        CHECK(e3.req.url == "https://h.test/3");
        CHECK(!cl.resp[third].closed);
        struct linger lg{1, 0};   // a reset, since an orderly close would only end the client's side
        ::setsockopt(cl.fd, SOL_SOCKET, SO_LINGER, &lg, sizeof(lg));
        ::close(cl.fd);
        cl.fd = -1;
        auto gone = popHttp(2);
        CHECK(gone.size() == 2);
        std::set<int64_t> keys;
        for (auto& g : gone) {
            CHECK(g.kind == HttpSrvT::HttpEvent::Kind::ConnGone);
            keys.insert(g.key);
        }
        CHECK(evs.size() == 2 && keys.count(evs[1].key) == 1 && keys.count(e3.key) == 1);
    }
    onReactor([&] { b.l->close(); });
}

} // namespace



// ---------------------------------------------------------------------------
// WebSocket frames, message compression and HTTP heads, all on strings, with no socket
//
// A decoder that fails gives a close code that says why: 1002 for a protocol error, 1007 for invalid data and 1009
// for a message that is too big. RSV1 is the header bit that marks a compressed message.
// ---------------------------------------------------------------------------

/// A decoder sink that records each whole message and each control frame, in the order they arrive.
struct WsSinkLog : ws::WsDecoder::Sink {
    std::vector<std::pair<int, std::string>> events;   ///< Opcode and payload.
    void onMessage(uint8_t op, std::string&& p) override { events.emplace_back(op, std::move(p)); }
    void onControl(uint8_t op, std::string&& p) override { events.emplace_back(op, std::move(p)); }
};

/// Returns the string whose bytes are the low eight bits of the numbers in `xs`.
std::string bytesOf(std::initializer_list<int> xs) {
    std::string s;
    for (int x : xs) s.push_back(static_cast<char>(x));
    return s;
}

/// The mask key for every masked frame that these tests encode. The known bytes in `testWsFrameCodec` were masked
/// with it.
const unsigned char kMask[4] = {0x37, 0xfa, 0x21, 0x3d};

/// Feeds `in` to `d` one byte at a time, until it fails, with `log` as the sink. Returns the fail code, or 0.
int feedBytewise(ws::WsDecoder& d, const std::string& in, WsSinkLog& log) {
    for (char c : in) {
        if (d.failed()) break;
        d.feed(&c, 1, log);
    }
    return d.failCode();
}

/// Decodes `in`, given all at once, with a new decoder and returns its fail code, or 0 if it does not fail. `server`
/// says whether frames must be masked, as a server requires, and `max` is the largest message in bytes.
int decodeFails(bool server, uint64_t max, const std::string& in) {
    ws::WsDecoder d(server, max);
    WsSinkLog log;
    d.feed(in.data(), in.size(), log);
    return d.failCode();
}

/// Checks the WebSocket frame codec: encoded frames against known bytes, and the decoder on valid and invalid input.
///
/// - Headers for payloads of 256 and 65,536 bytes, and the size of the header for 125 and 65,535. Masked and unmasked
///   frames, fragments with a ping between them, and a message of 70,000 bytes are decoded.
/// - The fail codes for headers that break the protocol, for messages over the limit, alone or summed over fragments,
///   and for invalid UTF-8: a bad byte in a frame that has not fully arrived, and a message that ends inside a
///   character.
/// - A character split between fragments is accepted. While data is discarded, control frames still arrive.
///
/// Then the strict UTF-8 check and its truncation, the parsing of a Close frame's payload, and the size of one built
/// with a reason that is too long.
void testWsFrameCodec() {
    std::printf("testWsFrameCodec\n");
    std::string hello = "Hello";
    CHECK(ws::encodeFrame(true, ws::kOpText, hello.data(), hello.size(), nullptr) ==
          bytesOf({0x81, 0x05, 0x48, 0x65, 0x6c, 0x6c, 0x6f}));
    std::string masked = ws::encodeFrame(true, ws::kOpText, hello.data(), hello.size(), kMask);
    CHECK(masked == bytesOf({0x81, 0x85, 0x37, 0xfa, 0x21, 0x3d, 0x7f, 0x9f, 0x4d, 0x51, 0x58}));
    CHECK(ws::frameHeader(true, ws::kOpBinary, false, 256, nullptr) == bytesOf({0x82, 0x7E, 0x01, 0x00}));
    CHECK(ws::frameHeader(true, ws::kOpBinary, false, 65536, nullptr) ==
          bytesOf({0x82, 0x7F, 0, 0, 0, 0, 0, 1, 0, 0}));
    CHECK(ws::frameHeader(true, ws::kOpBinary, false, 125, nullptr).size() == 2);
    CHECK(ws::frameHeader(true, ws::kOpBinary, false, 65535, nullptr).size() == 4);

    {   // A masked frame byte by byte (server side), and an unmasked one (client side).
        ws::WsDecoder d(true, 1 << 20);
        WsSinkLog log;
        CHECK(feedBytewise(d, masked, log) == 0);
        CHECK(log.events.size() == 1 && log.events[0].first == ws::kOpText && log.events[0].second == "Hello");
        ws::WsDecoder c(false, 1 << 20);
        WsSinkLog log2;
        std::string plain = bytesOf({0x81, 0x05, 0x48, 0x65, 0x6c, 0x6c, 0x6f});
        c.feed(plain.data(), plain.size(), log2);
        CHECK(log2.events.size() == 1 && log2.events[0].second == "Hello");
    }
    {   // Fragments with a ping between them: the ping first, then one message.
        std::string in = ws::encodeFrame(false, ws::kOpText, "Hel", 3, kMask) +
                         ws::encodeFrame(true, ws::kOpPing, "pp", 2, kMask) +
                         ws::encodeFrame(true, ws::kOpContinuation, "lo", 2, kMask);
        ws::WsDecoder d(true, 1 << 20);
        WsSinkLog log;
        CHECK(feedBytewise(d, in, log) == 0);
        CHECK(log.events.size() == 2);
        if (log.events.size() == 2) {
            CHECK(log.events[0].first == ws::kOpPing && log.events[0].second == "pp");
            CHECK(log.events[1].first == ws::kOpText && log.events[1].second == "Hello");
        }
    }
    {   // A binary message long enough to need the 64-bit length.
        std::string big(70000, '\x07');
        std::string in = ws::encodeFrame(true, ws::kOpBinary, big.data(), big.size(), kMask);
        ws::WsDecoder d(true, 1 << 20);
        WsSinkLog log;
        d.feed(in.data(), in.size(), log);
        CHECK(log.events.size() == 1 && log.events[0].second == big);
    }
    // Protocol errors, then size, then UTF-8.
    CHECK(decodeFails(true, 100, ws::encodeFrame(true, ws::kOpText, "x", 1, nullptr)) == 1002);   // unmasked
    CHECK(decodeFails(false, 100, ws::encodeFrame(true, ws::kOpText, "x", 1, kMask)) == 1002);    // masked to a client
    CHECK(decodeFails(true, 100, bytesOf({0xC1, 0x80, 1, 2, 3, 4})) == 1002);                     // RSV1
    CHECK(decodeFails(true, 100, bytesOf({0xA1, 0x80, 1, 2, 3, 4})) == 1002);                     // RSV2
    CHECK(decodeFails(true, 100, bytesOf({0x83, 0x80, 1, 2, 3, 4})) == 1002);                     // opcode 3
    CHECK(decodeFails(true, 100, bytesOf({0x8B, 0x80, 1, 2, 3, 4})) == 1002);                     // opcode 11
    CHECK(decodeFails(true, 1000, bytesOf({0x89, 0xFE, 0, 126, 1, 2, 3, 4})) == 1002);            // long ping
    CHECK(decodeFails(true, 100, bytesOf({0x09, 0x80, 1, 2, 3, 4})) == 1002);                     // fragmented ping
    CHECK(decodeFails(true, 100, bytesOf({0x82, 0xFF, 0x80, 0, 0, 0, 0, 0, 0, 1, 1, 2, 3, 4})) == 1002);   // top bit
    CHECK(decodeFails(true, 100, bytesOf({0x80, 0x80, 1, 2, 3, 4})) == 1002);                     // nothing to continue
    CHECK(decodeFails(true, 100, ws::encodeFrame(false, ws::kOpText, "a", 1, kMask) +
                                     ws::encodeFrame(true, ws::kOpText, "b", 1, kMask)) == 1002);
    CHECK(decodeFails(true, 10, ws::encodeFrame(true, ws::kOpBinary, "0123456789x", 11, kMask)) == 1009);
    CHECK(decodeFails(true, 10, ws::encodeFrame(false, ws::kOpBinary, "012345", 6, kMask) +
                                    ws::encodeFrame(true, ws::kOpContinuation, "6789x", 5, kMask)) == 1009);
    CHECK(decodeFails(true, 10, ws::encodeFrame(true, ws::kOpBinary, "0123456789", 10, kMask)) == 0);
    {   // An invalid byte in a frame that has not fully arrived.
        std::string frame = ws::encodeFrame(false, ws::kOpText, "a\xff" "bcdef", 7, kMask);
        frame.resize(frame.size() - 3);
        CHECK(decodeFails(true, 100, frame) == 1007);
    }
    CHECK(decodeFails(true, 100, ws::encodeFrame(true, ws::kOpText, "a\xe2\x82", 3, kMask)) == 1007);   // cut short
    {   // A character split across fragments.
        std::string in = ws::encodeFrame(false, ws::kOpText, "\xf0\x9d", 2, kMask) +
                         ws::encodeFrame(true, ws::kOpContinuation, "\x84\x9e", 2, kMask);
        ws::WsDecoder d(true, 100);
        WsSinkLog log;
        d.feed(in.data(), in.size(), log);
        CHECK(!d.failed() && log.events.size() == 1 && log.events[0].second == "\xf0\x9d\x84\x9e");
    }
    {   // Discarding: the text is over the limit and not UTF-8, and is skipped all the same.
        ws::WsDecoder d(true, 4);
        d.setDiscardData(true);
        WsSinkLog log;
        std::string in = ws::encodeFrame(true, ws::kOpText, "\xff\xff\xff\xff\xff\xff", 6, kMask) +
                         ws::encodeFrame(true, ws::kOpPong, "z", 1, kMask);
        d.feed(in.data(), in.size(), log);
        CHECK(!d.failed() && log.events.size() == 1 && log.events[0].first == ws::kOpPong);
    }

    // The UTF-8 check.
    CHECK(ws::validUtf8("plain ascii"));
    CHECK(ws::validUtf8("\xc3\xa9\xe2\x9c\x93\xf0\x9d\x84\x9e"));
    CHECK(!ws::validUtf8("\xc0\x80"));           // overlong
    CHECK(!ws::validUtf8("\xe0\x80\x80"));       // overlong
    CHECK(!ws::validUtf8("\xed\xa0\x80"));       // surrogate
    CHECK(!ws::validUtf8("\xf4\x90\x80\x80"));   // above U+10FFFF
    CHECK(!ws::validUtf8("\xf5\x80\x80\x80"));
    CHECK(!ws::validUtf8("\xe2\x82"));           // truncated
    CHECK(ws::truncateUtf8("ab\xc3\xa9", 3) == "ab");
    CHECK(ws::truncateUtf8("ab\xc3\xa9", 4) == "ab\xc3\xa9");

    // Close payloads.
    int code = 0, failCode = 0;
    std::string reason, failText;
    CHECK(ws::parseClose("", code, reason, failCode, failText) && code == 1005);
    CHECK(!ws::parseClose(bytesOf({3}), code, reason, failCode, failText) && failCode == 1002);
    CHECK(!ws::parseClose(bytesOf({0x03, 0xEC}), code, reason, failCode, failText) && failCode == 1002);   // 1004
    CHECK(!ws::parseClose(bytesOf({0x03, 0xED}), code, reason, failCode, failText));                         // 1005
    CHECK(!ws::parseClose(bytesOf({0x03, 0xEE}), code, reason, failCode, failText));                         // 1006
    CHECK(!ws::parseClose(bytesOf({0x03, 0xF7}), code, reason, failCode, failText));                         // 1015
    CHECK(ws::parseClose(bytesOf({0x0B, 0xB8}), code, reason, failCode, failText) && code == 3000);
    CHECK(!ws::parseClose(bytesOf({0x03, 0xE8, 0xff}), code, reason, failCode, failText) && failCode == 1007);
    CHECK(ws::parseClose(bytesOf({0x03, 0xE8, 'o', 'k'}), code, reason, failCode, failText) && reason == "ok");
    CHECK(ws::closePayload(1000, std::string(200, 'x')).size() == 125);
    CHECK(ws::closeCodeSendable(4999) && !ws::closeCodeSendable(5000) && !ws::closeCodeSendable(999));
}

// --- Raw data mode and message compression ------------------------------------------

/// A decoder sink for raw data mode, in which the decoder passes on the payload in pieces without assembling
/// messages.
///
/// The entries are "start <opcode>", with " z" added for a compressed message; "end " and all the payload bytes since
/// the last end; "ctl <opcode>" for a control frame; and "whole <opcode>" for a whole message, which raw mode should
/// not produce.
struct WsRawLog : ws::WsDecoder::Sink {
    std::vector<std::string> events;
    std::string data;   ///< The payload of the message in progress.
    void onMessage(uint8_t op, std::string&&) override { events.push_back("whole " + std::to_string(op)); }
    void onControl(uint8_t op, std::string&&) override { events.push_back("ctl " + std::to_string(op)); }
    void onDataStart(uint8_t op, bool c) override {
        events.push_back("start " + std::to_string(op) + (c ? " z" : ""));
    }
    void onDataChunk(const char* p, size_t n) override { data.append(p, n); }
    void onDataEnd() override { events.push_back("end " + data); data.clear(); }
};

/// Does the same as `decodeFails` for a server's decoder in raw data mode, with `allowRsv1` saying whether messages
/// may be compressed.
int rawDecodeFails(bool allowRsv1, uint64_t max, const std::string& in) {
    ws::WsDecoder d(true, max);
    d.setRawData(true);
    d.setAllowRsv1(allowRsv1);
    WsRawLog log;
    d.feed(in.data(), in.size(), log);
    return d.failCode();
}

/// Inflates `payload` as one whole message with `inf`, and returns the output. `ok` is set to whether it succeeded;
/// if not, the output up to the error is returned. `step` bounds the bytes made at a time, which is then checked, and
/// 0 stands for `ws::kInflateStep`, which is not checked.
std::string inflateAll(ws::Inflater& inf, const std::string& payload, bool& ok, size_t step = 0) {
    std::string out;
    ok = true;
    inf.push(payload.data(), payload.size());
    inf.finish();
    for (;;) {
        size_t before = out.size();
        ws::Inflater::Step st = inf.step(out, step);
        if (step > 0) CHECK(out.size() - before <= step);
        if (st == ws::Inflater::Step::Output) continue;
        if (st == ws::Inflater::Step::Done) return out;
        ok = false;
        return out;
    }
}

/// Checks the compression of messages, the decompression, and the decoder's rules for compressed frames.
///
/// Compression, with *context takeover* meaning that a message may refer back to earlier ones:
///
/// - "Hello" twice, compressed with and without context takeover, against known bytes, and inflated again. An empty
///   message is one zero byte.
/// - Payloads made in other ways: a stored block, a final block, after which the window is still usable, and two
///   blocks.
/// - A round trip with the smallest window, and for messages compressed in pieces, with and without context takeover.
/// - 64 MiB of zeros, inflated in bounded steps and abandoned after 16 MiB, after which the inflater still works.
/// - Invalid data gives an error with a text.
///
/// The decoder in raw data mode:
///
/// - It accepts RSV1 only on the first frame of a message, and only if compression was agreed.
/// - It limits the size of an uncompressed message and not of a compressed one.
/// - It delivers fragments unmasked and in order around a ping.
///
/// Last, `utf8CompletePrefix` finds where a text can be cut without splitting a character.
void testWsDeflate() {
    std::printf("testWsDeflate\n");
    const std::string hello = "Hello";
    const std::string helloZ = bytesOf({0xf2, 0x48, 0xcd, 0xc9, 0xc9, 0x07, 0x00});
    {   // Without context takeover both messages are the same bytes. With it, the second refers back to the first.
        ws::Deflater noCtx(15, true);
        std::string a, b;
        CHECK(noCtx.message(hello.data(), hello.size(), a) && a == helloZ);
        CHECK(noCtx.message(hello.data(), hello.size(), b) && b == helloZ);
        ws::Deflater ctx(15, false);
        std::string c, d;
        CHECK(ctx.message(hello.data(), hello.size(), c) && c == helloZ);
        CHECK(ctx.message(hello.data(), hello.size(), d) && d == bytesOf({0xf2, 0x00, 0x11, 0x00, 0x00}));
        ws::Inflater inf(false);
        bool ok = false;
        CHECK(inflateAll(inf, c, ok) == hello && ok);
        CHECK(inflateAll(inf, d, ok) == hello && ok);
        ws::Inflater fresh(true);
        CHECK(inflateAll(fresh, a, ok) == hello && ok);
        CHECK(inflateAll(fresh, b, ok) == hello && ok);
    }
    {   // An empty message, both ways.
        ws::Deflater dz(15, true);
        std::string e;
        CHECK(dz.message("", 0, e) && e == bytesOf({0x00}));
        ws::Inflater inf(true);
        bool ok = false;
        CHECK(inflateAll(inf, e, ok).empty() && ok);
    }
    {   // A stored block, then a block marked as final.
        ws::Inflater inf(false);
        bool ok = false;
        CHECK(inflateAll(inf, bytesOf({0x00, 0x05, 0x00, 0xfa, 0xff, 0x48, 0x65, 0x6c, 0x6c, 0x6f, 0x00}), ok) ==
                  hello && ok);
        CHECK(inflateAll(inf, bytesOf({0xf3, 0x48, 0xcd, 0xc9, 0xc9, 0x07, 0x00, 0x00}), ok) == hello && ok);
        // This payload refers back to the output of the final block.
        CHECK(inflateAll(inf, bytesOf({0xf2, 0x00, 0x11, 0x00, 0x00}), ok) == hello && ok);
        CHECK(inflateAll(inf, bytesOf({0xf2, 0x48, 0x05, 0x00, 0x00, 0x00, 0xff, 0xff, 0xca, 0xc9, 0xc9, 0x07,
                                       0x00}),
                         ok) == hello &&
              ok);
    }
    {   // "Hello" compressed, in two frames, with RSV1 on the first only. The sink joins them. Nothing is inflated.
        std::string in = bytesOf({0x41, 0x03, 0xf2, 0x48, 0xcd}) + bytesOf({0x80, 0x04, 0xc9, 0xc9, 0x07, 0x00});
        ws::WsDecoder d(false, 1 << 20);
        d.setRawData(true);
        d.setAllowRsv1(true);
        WsRawLog log;
        d.feed(in.data(), in.size(), log);
        CHECK(!d.failed() && log.events.size() == 2);
        if (log.events.size() == 2) {
            CHECK(log.events[0] == "start 1 z");
            CHECK(log.events[1] == "end " + helloZ);
        }
    }
    {   // A window of 8 bits is asked for, and `Deflater` uses 9. The second message can refer back to the first.
        std::string text;
        for (int i = 0; i < 2000; ++i) text += "message " + std::to_string(i % 37) + " ";
        ws::Deflater d8(8, false);
        std::string z1, z2;
        CHECK(d8.message(text.data(), text.size(), z1) && z1.size() < text.size() / 3);
        CHECK(d8.message(text.data(), text.size(), z2) && z2.size() < z1.size());
        ws::Inflater inf(false);
        bool ok = false;
        CHECK(inflateAll(inf, z1, ok) == text && ok);
        CHECK(inflateAll(inf, z2, ok) == text && ok);
    }
    {   // Twenty chunks of 1000 to 5999 random letters, inflated without the zero byte that should end them.
        std::mt19937 rng(7);
        std::string all;
        ws::Deflater dz(15, true);
        std::string wire;
        for (int i = 0; i < 20; ++i) {
            std::string chunk(1000 + (rng() % 5000), '\0');
            for (char& c : chunk) c = static_cast<char>('a' + rng() % 6);
            all += chunk;
            CHECK(dz.chunk(chunk.data(), chunk.size(), wire));
        }
        dz.endMessage();
        ws::Inflater inf(true);
        bool ok = false;
        CHECK(inflateAll(inf, wire, ok, 4096) == all && ok);
    }
    {   // Two chunks and the zero byte that ends the payload, then a whole message that refers back to them.
        ws::Deflater dz(15, false);
        std::string wire;
        std::string a = "streamed chunk one, ", b = "streamed chunk two";
        CHECK(dz.chunk(a.data(), a.size(), wire) && dz.chunk(b.data(), b.size(), wire));
        wire.push_back('\0');
        dz.endMessage();
        std::string next;
        std::string again = "streamed chunk one, streamed chunk two";
        CHECK(dz.message(again.data(), again.size(), next) && next.size() < again.size() / 2);
        ws::Inflater inf(false);
        bool ok = false;
        CHECK(inflateAll(inf, wire, ok) == a + b && ok);
        CHECK(inflateAll(inf, next, ok) == again && ok);
    }
    {   // A small payload that inflates to 64 MiB.
        std::string zeros(64 * 1024 * 1024, '\0');
        ws::Deflater dz(15, true);
        std::string bomb;
        CHECK(dz.message(zeros.data(), zeros.size(), bomb) && bomb.size() < 128 * 1024);
        std::string().swap(zeros);
        ws::Inflater inf(true);
        inf.push(bomb.data(), bomb.size());
        inf.finish();
        std::string out;
        size_t total = 0;
        int steps = 0;
        while (total < 16 * 1024 * 1024) {
            out.clear();
            ws::Inflater::Step st = inf.step(out, ws::kInflateStep);
            CHECK(st == ws::Inflater::Step::Output && out.size() <= ws::kInflateStep);
            if (st != ws::Inflater::Step::Output) break;
            total += out.size();
            ++steps;
        }
        CHECK(steps >= 256);
        inf.abandonMessage();
        bool ok = false;
        CHECK(inflateAll(inf, helloZ, ok) == hello && ok);   // the inflater can be used again
    }
    {   // Invalid compressed data.
        ws::Inflater inf(true);
        bool ok = true;
        inflateAll(inf, bytesOf({0xff, 0xff, 0xff, 0xff}), ok);
        CHECK(!ok && !inf.error().empty());
    }
    // RSV1 in the decoder.
    CHECK(rawDecodeFails(true, 100, bytesOf({0xC1, 0x80, 1, 2, 3, 4})) == 0);       // first frame
    CHECK(rawDecodeFails(false, 100, bytesOf({0xC1, 0x80, 1, 2, 3, 4})) == 1002);   // compression not agreed
    CHECK(rawDecodeFails(true, 100, bytesOf({0xC9, 0x80, 1, 2, 3, 4})) == 1002);    // on a ping
    // On a continuation frame.
    CHECK(rawDecodeFails(true, 100, bytesOf({0x41, 0x80, 1, 2, 3, 4, 0xC0, 0x80, 1, 2, 3, 4})) == 1002);
    // The size limit, for an uncompressed message and a compressed one.
    CHECK(rawDecodeFails(true, 4, ws::encodeFrame(true, ws::kOpBinary, "12345", 5, kMask)) == 1009);
    CHECK(rawDecodeFails(true, 4, ws::encodeFrame(true, ws::kOpBinary, true, "12345", 5, kMask)) == 0);
    {   // Raw mode: fragments with a ping between them, delivered unmasked.
        std::string in = ws::encodeFrame(false, ws::kOpText, "Hel", 3, kMask) +
                         ws::encodeFrame(true, ws::kOpPing, "pp", 2, kMask) +
                         ws::encodeFrame(true, ws::kOpContinuation, "lo", 2, kMask) +
                         ws::encodeFrame(true, ws::kOpBinary, "", 0, kMask);
        ws::WsDecoder d(true, 100);
        d.setRawData(true);
        WsRawLog log;
        for (char c : in) d.feed(&c, 1, log);
        CHECK(!d.failed());
        CHECK(log.events.size() == 5);
        if (log.events.size() == 5) {
            CHECK(log.events[0] == "start 1");
            CHECK(log.events[1] == "ctl 9");
            CHECK(log.events[2] == "end Hello");
            CHECK(log.events[3] == "start 2");
            CHECK(log.events[4] == "end ");
        }
    }
    // Where a text can be cut between characters.
    CHECK(ws::utf8CompletePrefix("abc", 3) == 3);
    CHECK(ws::utf8CompletePrefix("ab\xc3", 3) == 2);
    CHECK(ws::utf8CompletePrefix("ab\xc3\xa9", 4) == 4);
    CHECK(ws::utf8CompletePrefix("\xf0\x9d\x84", 3) == 0);
    CHECK(ws::utf8CompletePrefix("x\xf0\x9d\x84\x9e", 5) == 5);
    CHECK(ws::utf8CompletePrefix("x\xe2\x9c", 3) == 1);
    CHECK(ws::utf8CompletePrefix("", 0) == 0);
}

/// Checks the HTTP parts of a WebSocket's opening handshake.
///
/// - The accept value for one known key, and the length of a new key, whose randomness is not checked.
/// - Where a head ends, with CR LF and with LF line ends.
/// - Request heads are parsed, with blanks trimmed from values and repeated names kept. A folded header, a space
///   before the colon, a double space, a bad version and a line that is no request are refused.
/// - A response head is parsed, also without a reason, and one with a bad status is refused.
/// - A written response drops headers with line breaks in them and has its own Content-Length and Connection. One
///   request head is compared as a whole.
void testWsHttpHeads() {
    std::printf("testWsHttpHeads\n");
    CHECK(wsAcceptFor("dGhlIHNhbXBsZSBub25jZQ==") == "s3pPLMBiTxaQ9kYGzzhZRbK+xOo=");
    CHECK(wsNewKey().size() == 24);
    CHECK(httpHeadLength("GET / HTTP/1.1\r\nHost: x\r\n") == 0);
    CHECK(httpHeadLength("GET / HTTP/1.1\r\nHost: x\r\n\r\nrest") == 27);
    CHECK(httpHeadLength("GET / HTTP/1.1\nHost: x\n\nrest") == 24);

    HttpHead h;
    std::string err;
    CHECK(parseRequestHead("GET /chat?x=1 HTTP/1.1\r\nHost: a\r\nX-A:  1 \r\nx-a: 2\r\n\r\n", h, err));
    CHECK(h.method == "GET" && h.target == "/chat?x=1" && h.version == "1.1");
    CHECK(h.headers.size() == 3 && h.headers[1].first == "X-A" && h.headers[1].second == "1" &&
          h.headers[2].second == "2");
    HttpHead bad;
    CHECK(!parseRequestHead("GET / HTTP/1.1\r\nHost: a\r\n folded\r\n\r\n", bad, err));
    CHECK(!parseRequestHead("GET / HTTP/1.1\r\nHost : a\r\n\r\n", bad, err));
    CHECK(!parseRequestHead("GET  / HTTP/1.1\r\n\r\n", bad, err));
    CHECK(!parseRequestHead("GET / HTTP/x\r\n\r\n", bad, err));
    CHECK(!parseRequestHead("hello\r\n\r\n", bad, err));
    HttpHead r;
    CHECK(parseResponseHead("HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\n\r\n", r, err));
    CHECK(r.status == 101 && r.headers.size() == 1);
    HttpHead r2;
    CHECK(parseResponseHead("HTTP/1.1 302\r\n\r\n", r2, err) && r2.status == 302);
    CHECK(!parseResponseHead("HTTP/1.1 3x2 Found\r\n\r\n", r2, err));

    std::string resp = serializeResponse(403, HeaderList{{"X-Why", "no"}, {"Bad\r\nName", "x"},
                                                         {"X-Inj", "a\r\nb"}, {"Content-Length", "9"}},
                                         true, "body");
    CHECK(resp == "HTTP/1.1 403 Forbidden\r\nX-Why: no\r\nContent-Length: 4\r\nConnection: close\r\n\r\nbody");
    CHECK(serializeRequest("/x", HeaderList{{"Host", "h"}}) == "GET /x HTTP/1.1\r\nHost: h\r\n\r\n");
}

// ===========================================================================
// Shared setup and the area runner (EcoSystemCoreTest.hpp)
// ===========================================================================

std::vector<std::string> g_coreMainArgv;

void initCoreRuntime() {
    // The Scheduler needs a heap on the thread that creates it. It is created here so that no service thread is the
    // first to ask for it.
    auto& a = Allocator::instance();
    a.initialize();
    a.initThread();
    (void)Scheduler::instance();
}

namespace {

/// The scenario "selftest/exit-3": prints a line to stdout, with the value of `ECO_CORE_SELFTEST_VALUE`, and one to
/// stderr, sets up the runtime, and returns 3.
int scenarioSelfTestExit() {
    const char* v = std::getenv("ECO_CORE_SELFTEST_VALUE");
    std::printf("selftest stdout %s\n", v ? v : "(unset)");
    std::fprintf(stderr, "selftest stderr\n");
    initCoreRuntime();
    return 3;
}

/// The scenario "selftest/abort": aborts.
int scenarioSelfTestAbort() {
    std::abort();
}

/// Adds the two scenarios that `testChildScenarioHarness` runs.
void registerHarnessSelfTestScenarios() {
    ChildScenario::add("selftest/exit-3", scenarioSelfTestExit);
    ChildScenario::add("selftest/abort", scenarioSelfTestAbort);
}

/// Checks the harness that the areas run their child scenarios with (ChildScenario.hpp): it reports a child's exit
/// status, its output on stdout and stderr, and its end by a signal, and passes it an environment variable. A
/// scenario that does not exist gives exit status 2.
void testChildScenarioHarness() {
    std::printf("testChildScenarioHarness\n");
    auto r = ChildScenario::runChildScenario("selftest/exit-3", {{"ECO_CORE_SELFTEST_VALUE", "42"}});
    CHECK(r.started && r.exited && r.exitCode == 3);
    CHECK(r.out.find("selftest stdout 42") != std::string::npos);
    CHECK(r.err.find("selftest stderr") != std::string::npos);
    auto a = ChildScenario::runChildScenario("selftest/abort");
    CHECK(a.started && a.signaled && a.signal == SIGABRT && a.crashed());
    auto m = ChildScenario::runChildScenario("selftest/no-such-scenario");
    CHECK(m.exited && m.exitCode == 2);
}

/// Prints the command line options and the names of the areas to stdout. `self` is the name of the program.
void usage(const char* self) {
    std::printf("usage: %s [--only <area>]   (an area: run only its checks, not the tests of this file)\n"
                "       %s --child <scenario>   (run one child scenario, exit with its status)\n"
                "       %s --list-scenarios\n"
                "areas:",
                self, self, self);
    for (const auto& a : kCoreAreas) std::printf(" %s", a.name);
    std::printf("\n");
}

}  // namespace

/// Runs the tests and returns 0 if no check failed and 1 if one did, or 2 for a bad command line.
///
/// With no argument it runs the tests of this file, then every area, then `testReactorQuiesce`. With `--only <area>`
/// it runs that area alone. The self-test of the child-scenario harness runs in both cases. For `--child <name>` and
/// `--list-scenarios`, `ChildScenario::dispatch` does the work and ends the process.
int main(int argc, char** argv) {
    g_coreMainArgv.assign(argv, argv + argc);
    // Before anything is set up, because a child scenario must start without a runtime.
    registerHarnessSelfTestScenarios();
    for (const auto& a : kCoreAreas) a.registerScenarios();
    ChildScenario::dispatch(argc, argv);

    std::string onlyArea;
    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        if (arg == "--only" && i + 1 < argc) {
            onlyArea = argv[++i];
        } else {
            usage(argv[0]);
            return 2;
        }
    }
    if (!onlyArea.empty() &&
        std::none_of(std::begin(kCoreAreas), std::end(kCoreAreas),
                     [&](const CoreArea& a) { return onlyArea == a.name; })) {
        std::fprintf(stderr, "no area '%s'\n", onlyArea.c_str());
        usage(argv[0]);
        return 2;
    }
    const bool runExisting = onlyArea.empty();

    initCoreRuntime();

    if (runExisting) {
        testErrnoNames();
        testPoolResult();
        testPool1000();
        testPoolExceptionAndCancel();
        testFdChannelPipe();
        testFdChannelShutdownWakes();
        testFdChannelStdioNeverClosed();
        testChannelDrainDispatch();
        testSignalService();
        testSignalServiceListeners();
        testSignalServiceChainToPrevious();
        testSignalServiceRestoresCustomHandler();
        testSignalServiceEmbedMode();
        testGuardsAndHelpers();
        testRegistry();
        testHttpServerWireFormat();
        testSocketUtil();
        testReactorEcho();
        testReactorIdleNoBusyLoop();
        testReactorManyPairs();
        testReactorSubmitRacing();
        testReactorStaleGeneration();
        testReactorTimers();
        testReactorCloseAll();
        testMappedSource();
        testMappedReaderAttach();
        testMappedSink();
        testConnProtocolHandoff();
        testConnMultiTimer();
        testListenerCallbackMode();
        testHttp1KeepAlivePipeline();
        testHttp1Limits();
        testHttp1UpgradeConnectGone();
        testHttp1TimeoutsAndClose();
        testWsFrameCodec();
        testWsHttpHeads();
        testHttp2Protocol();
        testWsDeflate();
    }

    testChildScenarioHarness();
    for (const auto& a : kCoreAreas) {
        if (!onlyArea.empty() && onlyArea != a.name) continue;
        std::printf("== %s\n", a.name);
        a.run();
    }

    if (runExisting) {
        testReactorQuiesce();   // last, since nothing can use the reactor after it
    }

    std::printf("\n%d checks, %d failures\n", g_checks.load(), g_failures.load());
    std::printf(g_failures == 0 ? "ALL PASSED\n" : "FAILED\n");
    return g_failures == 0 ? 0 : 1;
}
