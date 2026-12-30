// Regression tests of the stream-socket code of eco/system: `FaceProtocol`, `Conn` and `socketUnixConnectBody`. They
// cover a request that could be answered twice or not at all, an error that could be reported twice, and a hold that
// could be released twice.
//
// The first two tests drive a `Conn` over one end of a Unix socket pair. The `Conn` runs on the reactor thread, so they
// call it through `onReactor`, and read what it answers from the channel-results queue or from a log. The third runs in
// a child process of its own, because the fault it guards against aborts the process in builds that keep the hold
// census. The census is the scheduler's record of the live holds, the tokens that keep the event loop running.
//
// What the tests check:
//
//   * `testFaceCloseWriteThenShutdown`: a close of the write face followed by `Conn::writeFaceShutdown` gets one
//     result. It is ECANCELED if the close was still waiting for a queued write. It is 0 if nothing was queued, and
//     then the peer sees the end of input.
//   * `testConnSetInterestFailureAfterWriteError`: after a failed write, a reactor that refuses the fd causes a read
//     error but no second write error, and the connection closes.
//   * `testConnectKillHandleThrow`: when the kill handle of a Unix connect cannot be made, the Task fails, once, no
//     connect is left pending, and the numbers of live holds are what they were before.
//
// The tests are compiled only on Linux; elsewhere `runSocketTests` and `registerSocketScenarios` do nothing. Without
// `ECO_TEST_HOOKS` the third test prints that it is skipped.
//
// Among what is not tested: TCP and TLS connections, listeners, a connect that starts, the reasons given with the
// results, the results of the cancelled write, and a refused fd on a connection with no earlier write error.

#include "EcoSystemCoreTest.hpp"

#include "eco-system/Core/ByteChannel.hpp"
#include "eco-system/Core/Core.hpp"
#include "eco-system/Core/IoReactor.hpp"
#include "eco-system/Core/SocketUtil.hpp"
#include "eco-system/Socket/Conn.hpp"
#include "eco-system/Socket/FaceProtocol.hpp"
#include "eco-system/Socket/Socket.hpp"
#include "eco-system/Socket/SocketEvents.hpp"
#include "eco-system/Socket/SocketTables.hpp"

#include <atomic>
#include <cerrno>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#ifndef _WIN32
#include <fcntl.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>
#endif

using namespace Eco::System;

namespace {

#ifdef __linux__

using Clock = std::chrono::steady_clock;

// --- Helpers. All but `collectResults` are copies of helpers that are local to EcoSystemCoreTest.cpp. ----------

/// Returns the process-wide reactor.
IoReactor& R() { return IoReactor::instance(); }

/// Runs `fn` on the reactor thread and returns when it has finished, so `fn` may refer to the caller's locals. Must not
/// be called on the reactor thread.
///
/// Aborts the process if `fn` has not finished within 10 s, because returning would leave the reactor a command that
/// refers to a frame that is gone.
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

/// Calls `pred` on this thread about every millisecond until it returns true or `timeoutMs` milliseconds have passed.
/// Returns whether it returned true.
template <typename P>
bool waitUntil(P pred, int timeoutMs = 5000) {
    auto deadline = Clock::now() + std::chrono::milliseconds(timeoutMs);
    while (!pred()) {
        if (Clock::now() >= deadline) return false;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return true;
}

/// Writes the two ends of a new, connected Unix stream socket pair to `sv`, both blocking and close-on-exec. Returns
/// whether that succeeded. The caller owns both.
bool makePair(int sv[2]) { return ::socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, sv) == 0; }

/// Discards the channel results that are queued now, so that a test does not see those of an earlier one.
void drainResults() {
    ChannelResult tmp;
    while (tryPopChannelResult(tmp)) {}
}

/// Spends about `ms` milliseconds taking channel results off the queue as it finds them, and returns them in order. It
/// does not stop early, so that a result that should not come has time to show up.
std::vector<ChannelResult> collectResults(int ms) {
    std::vector<ChannelResult> out;
    auto deadline = Clock::now() + std::chrono::milliseconds(ms);
    while (Clock::now() < deadline) {
        ChannelResult r;
        if (tryPopChannelResult(r)) out.push_back(std::move(r));
        else std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return out;
}

/// Returns an open server connection over the Unix socket `fd`, registered with the reactor and served by a
/// `FaceProtocol`. It makes `fd` non-blocking, and the connection owns it from then on. `t` is the transport, whose
/// handshake must complete at once; null stands for the plain one.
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

// --- Closing the write face, then shutting it down -------------------------------------------------------------

/// Returns the results in `res` that answer a close request of channel `channelId`, in the same order.
std::vector<ChannelResult> closesOf(const std::vector<ChannelResult>& res, uint64_t channelId) {
    std::vector<ChannelResult> out;
    for (const auto& r : res) {
        if (r.channelId == channelId && r.op == ChannelResult::Op::Close) out.push_back(r);
    }
    return out;
}

/// Checks that a close of the write face gets exactly one result, with the right token, when the face is then shut
/// down. The two blocks cover a close that is still pending at the shutdown and one already answered.
///
/// `FaceProtocol::writeFaceShutdown` asserts, once it has called `Conn::cancelWrites`, that no close is pending.
void testFaceCloseWriteThenShutdown() {
    std::printf("socket/face-close-write-then-shutdown-completes-the-close-once\n");
    // Made-up channel ids: the requests go to the `Conn` directly, without a `ByteChannel`. A `ConnWriteFace` would not
    // send this sequence: its `shutdown` does nothing after its `close`.
    constexpr uint64_t kChanA = 0x1743a, kChanB = 0x1743b;

    // (a) The peer does not read, so a write stays queued and the close waits behind it. The shutdown cancels both.
    {
        int sv[2];
        CHECK(makePair(sv));
        auto c = openConn(sv[0], nullptr);
        drainResults();
        bool parked = false;
        onReactor([&] {
            CHECK(c->face() != nullptr);
            c->reqWrite(kChanA, 1, std::string(8u << 20, 'x'));   // far more than the socket buffer holds
            parked = c->outbound() > 0;
            c->reqCloseWrite(kChanA, 2);
        });
        CHECK_MSG(parked, "DEAD-43 (a): the write was not left queued; the close would not be parked");
        auto before = collectResults(50);
        CHECK_MSG(closesOf(before, kChanA).empty(), "DEAD-43 (a): the close completed before the shutdown");
        onReactor([&] { c->writeFaceShutdown(); });
        auto res = collectResults(200);
        res.insert(res.begin(), before.begin(), before.end());
        auto closes = closesOf(res, kChanA);
        CHECK_MSG(closes.size() == 1, "DEAD-43 (a): " + std::to_string(closes.size()) + " close results, want 1");
        if (closes.size() == 1) {
            CHECK_MSG(closes[0].err == ECANCELED && closes[0].token == 2,
                      "DEAD-43 (a): close err " + std::to_string(closes[0].err) + ", want ECANCELED");
        }
        onReactor([&] { c->abort(false); });
        ::close(sv[1]);
        CHECK(waitUntil([&] { return c->phase() == Conn::Phase::Closed; }));
        drainResults();
    }

    // (b) Nothing is queued, so the close is answered before `reqCloseWrite` returns, and the shutdown finds none
    // pending.
    {
        int sv[2];
        CHECK(makePair(sv));
        auto c = openConn(sv[0], nullptr);
        drainResults();
        onReactor([&] {
            c->reqCloseWrite(kChanB, 3);
            c->writeFaceShutdown();
        });
        auto res = collectResults(200);
        auto closes = closesOf(res, kChanB);
        CHECK_MSG(closes.size() == 1, "DEAD-43 (b): " + std::to_string(closes.size()) + " close results, want 1");
        if (closes.size() == 1) {
            CHECK_MSG(closes[0].err == 0 && closes[0].token == 3,
                      "DEAD-43 (b): close err " + std::to_string(closes[0].err) + ", want 0");
        }
        char b;
        CHECK_MSG(::recv(sv[1], &b, 1, 0) == 0, "DEAD-43 (b): the peer did not see the FIN");
        onReactor([&] { c->abort(false); });
        ::close(sv[1]);
        CHECK(waitUntil([&] { return c->phase() == Conn::Phase::Closed; }));
        drainResults();
    }
}

// --- A refused fd after a write error ---------------------------------------------------------------------------

/// A transport that is the bare socket, except that it claims to hold unsent output while `pending` is set.
///
/// The claim makes an open `Conn` ask the reactor to watch the fd for writing although no read is wanted and no write
/// is queued, so a test can provoke that request without any socket IO. The transport does not own its fd, which must
/// stay open while it is in use.
class PendingFlagTransport final : public Transport {
public:
    /// Creates a transport over the socket `fd`, which should be non-blocking, with `pending` clear.
    explicit PendingFlagTransport(int fd) : fd_(fd) {}
    ssize_t read(char* buf, size_t n) override {
        wantRead = wantWrite = false;
        ssize_t g = ::recv(fd_, buf, n, 0);
        if (g >= 0) return g;
        if (errno == EAGAIN || errno == EWOULDBLOCK) {
            wantRead = true;
            return -1;
        }
        errNo = errno;
        errCode = errnoName(errno);
        return -2;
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
    bool hasPendingWrite() const override { return pending.load(); }
    int flush() override { return 1; }   // the claimed output is never sent

    std::atomic<bool> pending{false};   ///< Whether to claim unsent output.

private:
    int fd_;
};

/// A protocol that never wants input, and logs three kinds of report from the `Conn`: "eof" for the end of input,
/// "closeAll" for an abort, and "error:" with the direction and code of an error, as in "error:write EPIPE".
///
/// It adds to the log on the reactor thread, without a lock, so a test must read the log there too.
class ErrorLogProtocol final : public ConnProtocol {
public:
    /// Creates a protocol that appends to `log`, which must not be null.
    explicit ErrorLogProtocol(std::shared_ptr<std::vector<std::string>> log) : log_(std::move(log)) {}
    void onData(Conn&, std::string_view) override {}
    void onEof(Conn&) override { log_->push_back("eof"); }
    void onError(Conn&, int, const std::string& code) override { log_->push_back("error:" + code); }
    void onCloseAll(Conn&) override { log_->push_back("closeAll"); }
    bool wantsRead() const override { return false; }

private:
    std::shared_ptr<std::vector<std::string>> log_;
};

/// Checks that a connection whose write direction has already failed reports no second write error when the reactor
/// then refuses to watch its fd. A protocol would otherwise be told twice that the same direction had failed.
///
/// The write fails with EPIPE, and is reported once. The refusal must then report a read error, which shows that it
/// happened, and close the connection, with the number of write errors still 1.
void testConnSetInterestFailureAfterWriteError() {
    std::printf("socket/refused-set-interest-after-a-write-error-reports-no-second-error\n");
    int sv[2];
    CHECK(makePair(sv));
    // The `Conn` owns it, and destroys it when the connection closes.
    auto* tp = new PendingFlagTransport(sv[0]);
    auto c = openConn(sv[0], std::unique_ptr<Transport>(tp));
    auto log = std::make_shared<std::vector<std::string>>();   // touched on the reactor thread only
    std::atomic<bool> closed{false};
    onReactor([&] {
        c->addCloseHook([&closed](Conn&) { closed = true; });
        c->setProtocol(std::make_unique<ErrorLogProtocol>(log), std::string());
    });
    ::close(sv[1]);   // the peer is gone: the next send fails with EPIPE
    int writeErr = -1;
    onReactor([&] { c->write("x", [&writeErr](int e) { writeErr = e; }); });
    std::vector<std::string> afterWrite;
    onReactor([&] { afterWrite = *log; });
    CHECK_MSG(writeErr == EPIPE, "SOCK-03: the queued write got " + std::to_string(writeErr) + ", want EPIPE");
    CHECK_MSG(afterWrite.size() == 1 && afterWrite[0] == "error:write EPIPE",
              "SOCK-03 precondition: want exactly one 'write EPIPE' before the interest failure");

    // epoll refuses a regular file with EPERM. So far the `Conn` has had no interest, so its fd is not in the epoll
    // set, and the update below tries to add it.
    char tmpl[] = "/tmp/eco-sock03-XXXXXX";
    int reg = ::mkstemp(tmpl);
    CHECK(reg >= 0);
    ::unlink(tmpl);
    onReactor([&] {
        CHECK(::dup2(reg, sv[0]) == sv[0]);
        tp->pending = true;
        c->updateInterest();
    });
    ::close(reg);
    CHECK_MSG(waitUntil([&] { return closed.load(); }), "SOCK-03 precondition: the Conn did not close");
    std::vector<std::string> ev;
    onReactor([&] { ev = *log; });
    int writeErrors = 0;
    bool sawCtlError = false;
    std::string all;
    for (const auto& e : ev) {
        all += e + "; ";
        if (e.rfind("error:write", 0) == 0) ++writeErrors;
        if (e.rfind("error:read", 0) == 0) sawCtlError = true;
    }
    CHECK_MSG(sawCtlError, "SOCK-03 precondition: setInterest did not fail (no read error): " + all);
    CHECK_MSG(writeErrors == 1, "SOCK-03: " + std::to_string(writeErrors) + " write errors reported, want 1: " + all);
}

// --- A connect whose kill handle cannot be made -----------------------------------------------------------------

/// What each call of the connect Task's resume closure was given, in order: "ok" or "fail". Used only in the child, on
/// its eco thread.
std::vector<std::string> g_sock12Resumed;

/// Stands in for the resume closure of the connect Task: records in `g_sock12Resumed` whether the finished Task,
/// `args[0]`, succeeded, and returns the word for `()`.
void* sock12ResumeEval(void* args[]) {
    HPointer task = dec(args[0]);
    auto* t = static_cast<Elm::Task*>(Allocator::instance().resolve(task));
    g_sock12Resumed.push_back(t->ctor == Elm::alloc::Task_Succeed ? "ok" : "fail");
    return reinterpret_cast<void*>(enc(alloc::unit()));
}

/// Runs in a child process: calls `socketUnixConnectBody` for a listening socket while the next `makeKillHandle` is set
/// to throw. It checks that the Task fails before the body returns, and only once, that no connect is left pending, and
/// that `liveHoldCount` and `pendingAsync` are back at their earlier values. Returns 0 if all checks pass, 1 if not,
/// and 77 in a build without `ECO_TEST_HOOKS`.
///
/// It guards against starting the connect before the kill handle is made. The failure would then release the connect's
/// hold, and the completion of the connect would release it again, which aborts the process in builds with a census.
int scenarioConnectKillHandleThrow() {
#if ECO_TEST_HOOKS
    initCoreRuntime();
    std::string path = "/tmp/eco-sock12-" + std::to_string(::getpid()) + ".sock";
    ::unlink(path.c_str());
    int lfd = ::socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    struct sockaddr_un sa;
    std::memset(&sa, 0, sizeof(sa));
    sa.sun_family = AF_UNIX;
    std::strncpy(sa.sun_path, path.c_str(), sizeof(sa.sun_path) - 1);
    CHECK(lfd >= 0 && ::bind(lfd, reinterpret_cast<sockaddr*>(&sa), sizeof(sa)) == 0 && ::listen(lfd, 4) == 0);

    auto& sched = Scheduler::instance();
    size_t holdsBefore = sched.liveHoldCount();
    int asyncBefore = sched.pendingAsync();
    std::printf("SOCK-12 census=%d holds=%zu pendingAsync=%d\n", sched.holdCensusEnabled() ? 1 : 0, holdsBefore,
                asyncBefore);

    HPointer resume = alloc::allocClosureK(&sock12ResumeEval, 1, PK_Boxed);
    HPointer pathStr = alloc::allocStringFromUTF8(path);
    Elm::StackRootGuard g(&resume, &pathStr);
    killHandleFailNextForTest();
    (void)socketUnixConnectBody(pathStr, resume);
    std::printf("SOCK-12 after body: resumed=%zu (%s) pendingConnects=%zu holds=%zu pendingAsync=%d\n",
                g_sock12Resumed.size(), g_sock12Resumed.empty() ? "-" : g_sock12Resumed[0].c_str(),
                socketTables().pendingConnects.size(), sched.liveHoldCount(), sched.pendingAsync());
    std::fflush(stdout);
    CHECK_MSG(g_sock12Resumed.size() == 1 && g_sock12Resumed[0] == "fail",
              "SOCK-12 precondition: the hook did not make the connect Task fail at once");

    // No connect should have started. Had one, it would succeed, as the socket is listening, so this gives its
    // `Connected` event time to arrive and be dispatched here, on the eco thread.
    int conns = -1;
    auto deadline = Clock::now() + std::chrono::milliseconds(3000);
    while (Clock::now() < deadline) {
        socketEventsDrain();
        if (socketTables().pendingConnects.empty()) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    for (int i = 0; i < 50; ++i) {   // about 100 ms more, for an event that comes late
        socketEventsDrain();
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    conns = static_cast<int>(socketTables().pendingConnects.size());
    size_t holdsAfter = sched.liveHoldCount();
    int asyncAfter = sched.pendingAsync();
    std::printf("SOCK-12 end: resumed=%zu pendingConnects=%d holds=%zu pendingAsync=%d\n", g_sock12Resumed.size(),
                conns, holdsAfter, asyncAfter);
    std::fflush(stdout);
    CHECK_MSG(g_sock12Resumed.size() == 1, "SOCK-12: the task was resumed more than once");
    CHECK_MSG(conns == 0, "SOCK-12: a connect is still pending");
    CHECK_MSG(holdsAfter == holdsBefore, "SOCK-12: live holds " + std::to_string(holdsAfter) + ", want " +
                                             std::to_string(holdsBefore));
    CHECK_MSG(asyncAfter == asyncBefore, "SOCK-12: pendingAsync " + std::to_string(asyncAfter) + ", want " +
                                             std::to_string(asyncBefore));
    ::close(lfd);
    ::unlink(path.c_str());
    return CoreTest::g_failures == 0 ? 0 : 1;
#else
    std::printf("SOCK-12: no test hooks in this build\n");
    return 77;
#endif
}

/// Runs `scenarioConnectKillHandleThrow` in a child process and checks that it exits with 0, and that its output shows
/// one failed resume. Without `ECO_TEST_HOOKS` it only prints that it is skipped.
void testConnectKillHandleThrow() {
    std::printf("socket/connect-kill-handle-throw-leaves-no-pending-connect-or-double-release\n");
#if ECO_TEST_HOOKS
    auto r = ChildScenario::runChildScenario("socket/connect-kill-handle-throw", {}, 30000);
    CHECK_MSG(r.started, "SOCK-12: the child did not start");
    CHECK_MSG(r.out.find("after body: resumed=1 (fail)") != std::string::npos,
              "SOCK-12 precondition: the hook did not fire in the child: " + r.out);
    CHECK_MSG(r.ok(), "SOCK-12: " + r.describe() + "; stdout: " + r.out + "; stderr: " + r.err);
#else
    std::printf("  skipped: no test hooks in this build\n");
#endif
}

#endif  // __linux__

}  // namespace

void runSocketTests() {
#ifdef __linux__
    testFaceCloseWriteThenShutdown();
    testConnSetInterestFailureAfterWriteError();
    testConnectKillHandleThrow();
#endif
}

void registerSocketScenarios() {
#ifdef __linux__
    ChildScenario::add("socket/connect-kill-handle-throw", scenarioConnectKillHandleThrow);
#endif
}
