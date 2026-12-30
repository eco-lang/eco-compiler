// A program ends when its event loop finds nothing left to wait for, so an error in the runtime's accounting makes it
// end too early or never. These tests check that accounting and the services it depends on: the Scheduler's event
// loop, timers, waits for child processes and HTTP requests. They call these from C++, without any compiled Elm code.
//
// The accounting is in *holds*. A hold is a counted token that keeps the event loop running, and must be released
// exactly once. One from `Scheduler::parkResume` is keyed by the token of the resume parked with it; one from
// `Scheduler::acquireHold` is free-standing. Some builds also keep a *census*, a record of each live hold, and abort on
// a wrong release. `Scheduler::holdCensusEnabled` says whether this build does. When the event loop has nothing to run,
// no result ready to deliver and no live hold, it is at a *quiescent point* and, unless it is in embed mode, asks its
// quiescence listeners before it returns.
//
// Each case runs in a process of its own, because the services are process-wide objects that are never destroyed.
// Most cases start with `initRuntime`, which makes a heap and the Scheduler. Children to wait for are `/bin/sh`
// processes, or, on Windows, one process of the default command shell. Where a test parks a resume, a boxed Float
// stands in for the closure. It is taken back or withdrawn before the event loop could call it.
//
// What the tests establish:
//
// - Quiescence (not on Windows): the loop runs on after a listener that returns true, returns after one that returns
//   false, asks again on each later run, and asks no listener in embed mode or after its removal.
// - Timers: `TimerService::cancel` returns true for a waiting timer, and false for one that was cancelled, never
//   scheduled or has fired. A cancelled timer's token does not come out.
// - Child waits (not on Windows): each result comes out on the lane it was submitted for, with the exit code, or 128
//   plus the signal number. A child that exited before the submit is still reported, a child that was not submitted
//   keeps its status for its own waiter, and a process that is not a child gives an error. On Windows, one case checks
//   that a crash code is reported as a non-negative number.
// - The recorded exit code is read back, and, except on Windows, the calling thread is returned as the main thread.
// - Holds: the count of live holds follows acquire, move, adopt and release on one thread, and is 0 after four threads
//   have each acquired and released many. In a census build a wrong release aborts, and the report names a live hold
//   (neither on Windows).
// - Withdrawal: withdrawing a parked timer leaves no hold behind, tried with 120 s still to go and, 1,000 times, with
//   no delay, where the timer may fire first. Aborting a queued HTTP request suppresses its result, and aborting a
//   running one ends it with an error (HTTP not on Windows).
// - Effects: when no other effects are being dispatched, a manager's `onEffects` runs before the drain that produced
//   the effects returns. Where `ECO_TEST_HOOKS` is on, the Tasks from `Platform.sendToApp` and `Platform.sendToSelf`
//   send when run and not when built.
//
// Among what is not tested: the effect manager behind `Time.every` and the kernel behind `Process.sleep`, for which
// `withdrawParkedTimer` stands in here; HTTP requests that get a response; a stop request; and several listeners at
// once.

#include "PlatformServicesTest.hpp"
#include "../../runtime/src/allocator/RuntimeExports.h"
#include "../../runtime/src/platform/PlatformRuntime.hpp"
#include "../../runtime/src/platform/Scheduler.hpp"
#include "../../runtime/src/platform/TaskBinding.hpp"
#include "../../runtime/src/platform/HttpService.hpp"
#include "../../runtime/src/platform/Spawn.hpp"
#include "../../runtime/src/platform/TimerService.hpp"
#include "../../runtime/src/platform/WaitService.hpp"
#include "../../elm-kernel/src/KernelExports.h"
#include "../allocator/TestHelpers.hpp"
#include "../TestSuite.hpp"

#include <cerrno>
#include <chrono>
#include <cstdint>
#include <functional>
#include <string>
#include <thread>
#include <vector>

#if !defined(_WIN32)
#include <arpa/inet.h>
#include <csignal>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/resource.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

using Elm::HPointer;
using Elm::u64;
using Elm::Platform::HoldKind;
using Elm::Platform::HoldRelease;
using Elm::Platform::HoldToken;
using Elm::Platform::HttpService;
using Elm::Platform::kNoHold;
using Elm::Platform::LivenessHold;
using Elm::Platform::Scheduler;
using Elm::Platform::TimerService;
using Elm::Platform::WaitLane;
using Elm::Platform::WaitService;

namespace {

/// Polls `cond` about every millisecond until it returns true or `ms` milliseconds have passed, and returns its last
/// answer. It is called at least once.
bool waitFor(const std::function<bool()>& cond, int ms = 5000) {
    auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(ms);
    while (std::chrono::steady_clock::now() < deadline) {
        if (cond()) return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return cond();
}

/// Makes a new heap for this thread, which becomes the eco thread, and constructs the Scheduler if it does not exist.
///
/// The Scheduler's constructor registers a root scanner with the calling thread's heap, making that heap if there is
/// none. It must therefore run here: otherwise the first service worker to wake the event loop would construct it, and
/// so start a second heap thread, at which the allocator aborts.
void initRuntime() {
    initAllocator();
    (void)Scheduler::instance();
}

/// The first of a range of tokens that the Scheduler has not issued. No resume is parked under them and they name no
/// hold. The tests use them as timer tokens, as HTTP request tokens and as an unknown hold.
constexpr std::uint64_t kBogusTokenBase = 0xEC05'0000'0000'0000ull;

// ---- Quiescence listeners ---------------------------------------------------
//
// The Scheduler does not record whether a listener is due: it asks each one at every quiescent point outside embed
// mode, and runs on if any returns true. A listener that always returned true would keep the loop going until a stop
// was requested, so the ones here return false once they have nothing to deliver.
#if !defined(_WIN32)

/// The number of calls of `listenerStartsAsyncOnce` so far.
int g_quiescenceCalls = 0;

/// Starts a 5 ms timer and returns true on the first call, and does nothing and returns false on later ones. A
/// quiescence listener.
///
/// The timer's token is that of a free-standing hold acquired here, so the loop waits for the timer. No resume is
/// parked under the token, so `Scheduler::processReadyAsync` only releases the hold when the timer has fired.
bool listenerStartsAsyncOnce(void* /*ctx*/) {
    g_quiescenceCalls++;
    if (g_quiescenceCalls == 1) {
        HoldToken t = Scheduler::instance().acquireHold(HoldKind::Task, "PS1.timer");
        TimerService::instance().schedule(5.0, t);
        return true;
    }
    return false;
}

/// Adds one to the `int` that `ctx` points to, and returns false. A quiescence listener; `ctx` must not be null.
bool listenerCountsOnly(void* ctx) {
    (*static_cast<int*>(ctx))++;
    return false;
}

/// Checks that one run of the event loop asks a listener twice when it returns true the first time, having started a
/// timer, and false the second time.
void test_quiescence_fires_once_per_arming() {
    initRuntime();
    g_quiescenceCalls = 0;
    auto& sched = Scheduler::instance();
    sched.addQuiescenceListener(listenerStartsAsyncOnce, nullptr);
    sched.runEventLoop();
    TEST_ASSERT(g_quiescenceCalls == 2);
    sched.removeQuiescenceListener(listenerStartsAsyncOnce, nullptr);
}

/// Checks that a listener that returns false is asked once in each run of the event loop, a run after a hold was
/// acquired and released included, and is not asked once it is removed.
void test_quiescence_listener_without_async_exits() {
    initRuntime();
    int calls = 0;
    auto& sched = Scheduler::instance();
    sched.addQuiescenceListener(listenerCountsOnly, &calls);
    sched.runEventLoop();
    TEST_ASSERT(calls == 1);
    sched.runEventLoop();
    TEST_ASSERT(calls == 2);
    sched.releaseHold(sched.acquireHold(HoldKind::Task, "PS2"));
    sched.runEventLoop();
    TEST_ASSERT(calls == 3);
    sched.removeQuiescenceListener(listenerCountsOnly, &calls);
    sched.runEventLoop();
    TEST_ASSERT(calls == 3);
}

/// Checks that the event loop returns in embed mode without asking the listener.
void test_quiescence_never_in_embed_mode() {
    initRuntime();
    int calls = 0;
    auto& sched = Scheduler::instance();
    sched.setEmbedMode(true);
    sched.addQuiescenceListener(listenerCountsOnly, &calls);
    sched.runEventLoop();
    TEST_ASSERT(calls == 0);
    sched.removeQuiescenceListener(listenerCountsOnly, &calls);
}

#endif  // !_WIN32

// ---- TimerService::cancel ---------------------------------------------------
//
// These two tests take fired tokens from the ready queue themselves and never run the event loop.

/// Checks that `cancel` returns true for a waiting timer, and false for the same timer again and for a token never
/// scheduled. Then checks that of two short timers only the one that was not cancelled comes out, with nothing more in
/// the 50 ms after it.
void test_timer_cancel_pending() {
    initRuntime();
    auto& timers = TimerService::instance();
    const std::uint64_t later = kBogusTokenBase + 10;
    timers.schedule(60000.0, later);
    TEST_ASSERT(timers.cancel(later));
    TEST_ASSERT(!timers.cancel(later));                   // already removed
    TEST_ASSERT(!timers.cancel(kBogusTokenBase + 11));    // never scheduled

    const std::uint64_t dropped = kBogusTokenBase + 12;
    const std::uint64_t kept = kBogusTokenBase + 13;
    timers.schedule(20.0, dropped);
    timers.schedule(40.0, kept);
    TEST_ASSERT(timers.cancel(dropped));
    TEST_ASSERT(waitFor([&] { return timers.hasReadyTokens(); }));
    std::uint64_t tok = 0;
    TEST_ASSERT(timers.tryPopReadyToken(tok));
    TEST_ASSERT(tok == kept);
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    TEST_ASSERT(!timers.hasReadyTokens());
}

/// Checks that `cancel` returns false for a timer whose token is already in the ready queue, and leaves the token
/// there.
void test_timer_cancel_after_fire_returns_false() {
    initRuntime();
    auto& timers = TimerService::instance();
    const std::uint64_t t = kBogusTokenBase + 20;
    timers.schedule(1.0, t);
    TEST_ASSERT(waitFor([&] { return timers.hasReadyTokens(); }));
    // A true result would tell the caller to release the hold, which whoever pops the token releases too.
    TEST_ASSERT(!timers.cancel(t));
    std::uint64_t tok = 0;
    TEST_ASSERT(timers.tryPopReadyToken(tok));
    TEST_ASSERT(tok == t);
}

// ---- WaitService ------------------------------------------------------------

#if !defined(_WIN32)
/// Starts `/bin/sh` with `script` as its command, and all three standard streams on the null device. Returns the
/// child's pid, or -1 if it could not be started. The caller must have the child reaped.
pid_t spawnShell(const std::string& script) {
    Elm::platform::SpawnSpec spec;
    spec.program = "/bin/sh";
    spec.args = {"-c", script};
    spec.shellKind = Elm::platform::kShellNone;
    auto c = Elm::platform::spawnChild(spec, Elm::platform::StdioMode::Null, /*newSession=*/false);
    return c.err == 0 ? static_cast<pid_t>(c.pid) : -1;
}

/// Starts a child that exits with status `code` after sleeping `delayMs` milliseconds, and returns its pid, or -1 if it
/// could not be started. The caller must have the child reaped.
pid_t spawnExit(int code, int delayMs = 0) {
    std::string script;
    if (delayMs > 0) script = "sleep " + std::to_string(delayMs / 1000.0) + "; ";
    return spawnShell(script + "exit " + std::to_string(code));
}

/// Checks that the results of two children, submitted on different lanes, each come out on their own lane with their
/// own token and exit code, and that each lane is then empty.
void test_wait_lanes_route_results() {
    initRuntime();
    auto& ws = WaitService::instance();
    pid_t a = spawnExit(3);
    pid_t b = spawnExit(4);
    TEST_ASSERT(a > 0 && b > 0);
    ws.submit(a, 101, WaitLane::EcoSystem);
    ws.submit(b, 102, WaitLane::EcoKernel);
    TEST_ASSERT(waitFor([&] {
        return ws.hasReady(WaitLane::EcoSystem) && ws.hasReady(WaitLane::EcoKernel);
    }));
    WaitService::Ready r{};
    TEST_ASSERT(ws.tryPopReady(WaitLane::EcoSystem, r));
    TEST_ASSERT(r.token == 101);
    TEST_ASSERT(r.exitCode == 3);
    TEST_ASSERT(WIFEXITED(r.rawStatus) && WEXITSTATUS(r.rawStatus) == 3);
    TEST_ASSERT(!ws.tryPopReady(WaitLane::EcoSystem, r));
    TEST_ASSERT(ws.tryPopReady(WaitLane::EcoKernel, r));
    TEST_ASSERT(r.token == 102);
    TEST_ASSERT(r.exitCode == 4);
    TEST_ASSERT(!ws.hasReady(WaitLane::EcoKernel));
}

/// Checks that a child that kills itself with `SIGKILL` is reported with exit code 128 plus the signal number, and a
/// raw status that still shows the signal.
void test_wait_signal_death_is_128_plus_sig() {
    initRuntime();
    auto& ws = WaitService::instance();
    pid_t pid = spawnShell("kill -9 $$");
    TEST_ASSERT(pid > 0);
    ws.submit(pid, 201, WaitLane::EcoSystem);
    TEST_ASSERT(waitFor([&] { return ws.hasReady(WaitLane::EcoSystem); }));
    WaitService::Ready r{};
    TEST_ASSERT(ws.tryPopReady(WaitLane::EcoSystem, r));
    TEST_ASSERT(r.token == 201);
    TEST_ASSERT(r.exitCode == 128 + SIGKILL);
    TEST_ASSERT(WIFSIGNALED(r.rawStatus) && WTERMSIG(r.rawStatus) == SIGKILL);
    TEST_ASSERT(WaitService::exitCodeFromStatus(r.rawStatus) == 137);
}

/// Checks that a child that has exited, but has not been reaped, before it is submitted is reported with its exit code.
void test_wait_exited_before_submit_is_delivered() {
    initRuntime();
    auto& ws = WaitService::instance();
    pid_t fast = spawnExit(7);
    TEST_ASSERT(fast > 0);
    // WNOWAIT: waits for the exit but leaves the child unreaped.
    siginfo_t info{};
    TEST_ASSERT(::waitid(P_PID, static_cast<id_t>(fast), &info, WEXITED | WNOWAIT) == 0);
    ws.submit(fast, 302, WaitLane::EcoSystem);
    TEST_ASSERT(waitFor([&] { return ws.hasReady(WaitLane::EcoSystem); }));
    WaitService::Ready r{};
    TEST_ASSERT(ws.tryPopReady(WaitLane::EcoSystem, r));
    TEST_ASSERT(r.token == 302);
    TEST_ASSERT(r.exitCode == 7);
    TEST_ASSERT(r.error == 0);
}

/// Checks that a wait in progress does not reap another child. A second child, which was not submitted and should exit
/// first, still gives its exit code to `Elm::platform::waitChild`, and the submitted child is then reported with its
/// own.
///
/// This guards against a service that waits for any child of the process. It would take the status of children that
/// other code, such as a host that embeds eco, started and waits for itself.
void test_wait_leaves_other_children_alone() {
    initRuntime();
    auto& ws = WaitService::instance();
    pid_t slow = spawnExit(5, /*delayMs=*/600);
    TEST_ASSERT(slow > 0);
    ws.submit(slow, 401, WaitLane::EcoKernel);

    Elm::platform::SpawnSpec spec;
    spec.program = "/bin/sh";
    spec.args = {"-c", "exit 9"};
    spec.shellKind = Elm::platform::kShellNone;
    auto other = Elm::platform::spawnChild(spec, Elm::platform::StdioMode::Null, /*newSession=*/false);
    TEST_ASSERT(other.err == 0);
    // `slow` should still be asleep when `other` exits. The pause below gives a service that reaps any child time to
    // take `other`.
    siginfo_t info{};
    TEST_ASSERT(::waitid(P_PID, static_cast<id_t>(other.pid), &info, WEXITED | WNOWAIT) == 0);
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    Elm::platform::ChildExit ex = Elm::platform::waitChild(other);
    TEST_ASSERT(ex.exited);
    TEST_ASSERT(ex.code == 9);

    TEST_ASSERT(waitFor([&] { return ws.hasReady(WaitLane::EcoKernel); }));
    WaitService::Ready r{};
    TEST_ASSERT(ws.tryPopReady(WaitLane::EcoKernel, r));
    TEST_ASSERT(r.token == 401);
    TEST_ASSERT(r.exitCode == 5);
}

/// Checks that a wait for a process that is not a child of this one, here its parent, is answered within 2 s as a
/// failed wait, with error `ECHILD` and exit code `kWaitFailedExitCode`, and is not left pending.
void test_wait_for_non_child_fails_promptly() {
    initRuntime();
    auto& ws = WaitService::instance();
    pid_t notOurs = ::getppid();
    ws.submit(notOurs, 501, WaitLane::EcoSystem);
    TEST_ASSERT(waitFor([&] { return ws.hasReady(WaitLane::EcoSystem); }, 2000));
    WaitService::Ready r{};
    TEST_ASSERT(ws.tryPopReady(WaitLane::EcoSystem, r));
    TEST_ASSERT(r.token == 501);
    TEST_ASSERT(r.error == ECHILD);
    TEST_ASSERT(r.exitCode == WaitService::kWaitFailedExitCode);
}
#endif  // !_WIN32

#if defined(_WIN32)
/// Checks that a child that exits with the crash code 0xC0000005 (an access violation) is reported with the exit code
/// 3221225477 and no error. Read as a signed 32-bit number the code would be negative. Compiled only on Windows.
void test_wait_ntstatus_exit_code_non_negative() {
    initRuntime();
    auto& ws = WaitService::instance();
    Elm::platform::SpawnSpec spec;
    spec.program = "exit /b -1073741819";
    spec.shellKind = Elm::platform::kShellDefault;
    auto c = Elm::platform::spawnChild(spec, Elm::platform::StdioMode::Null, /*newSession=*/false);
    TEST_ASSERT(c.err == 0);
    Elm::platform::registerProcessHandle(c.pid, c.process);
    c.process = nullptr;  // the registry owns the handle now
    ws.submit(c.pid, 601, WaitLane::EcoSystem);
    TEST_ASSERT(waitFor([&] { return ws.hasReady(WaitLane::EcoSystem); }));
    WaitService::Ready r{};
    TEST_ASSERT(ws.tryPopReady(WaitLane::EcoSystem, r));
    TEST_ASSERT(r.token == 601);
    TEST_ASSERT(r.error == 0);
    TEST_ASSERT(r.exitCode == 3221225477LL);
}
#endif  // _WIN32

// ---- Exit code and main thread ----------------------------------------------

/// Checks that the exit code is 0 at first and then the code last recorded.
///
/// Except on Windows it also checks that `eco_process_main_thread` returns the calling thread, before and after that
/// thread is recorded as the main one. With nothing recorded the function returns the calling thread anyway, so this
/// does not show that recording has an effect.
void test_exit_code_roundtrip() {
    TEST_ASSERT(eco_get_exit_code() == 0);
    eco_set_exit_code(42);
    TEST_ASSERT(eco_get_exit_code() == 42);
    eco_set_exit_code(0);
    TEST_ASSERT(eco_get_exit_code() == 0);
#if !defined(_WIN32)
    TEST_ASSERT(pthread_equal(eco_process_main_thread(), pthread_self()));
    eco_set_process_main_thread(pthread_self());
    TEST_ASSERT(pthread_equal(eco_process_main_thread(), pthread_self()));
#endif
}

// ---- Liveness holds ---------------------------------------------------------

/// Checks the count of live holds through the life of several `LivenessHold`s: acquiring adds one, moving and adopting
/// change nothing, move assignment releases the hold the target owned, a second `release` does nothing, `detach` gives
/// up the hold without releasing it, and destruction releases. A `HoldRelease` releases its hold at the end of its
/// scope. In a census build the census is then empty.
void test_liveness_hold_raii() {
    initRuntime();
    auto& s = Scheduler::instance();
    TEST_ASSERT(s.pendingAsync() == 0);
    {
        LivenessHold a = LivenessHold::acquire(HoldKind::Task, "ps4.a");
        TEST_ASSERT(a);
        TEST_ASSERT((a.token() & Elm::Platform::kFreeHoldBit) != 0);
        TEST_ASSERT(s.pendingAsync() == 1);
        LivenessHold b(std::move(a));
        TEST_ASSERT(!a && b);
        TEST_ASSERT(s.pendingAsync() == 1);
        LivenessHold c = LivenessHold::acquire(HoldKind::Item, "ps4.c");
        TEST_ASSERT(s.pendingAsync() == 2);
        HoldToken bt = b.token();
        c = std::move(b);  // releases c's own hold
        TEST_ASSERT(s.pendingAsync() == 1);
        TEST_ASSERT(c.token() == bt);
        c.release();
        c.release();
        TEST_ASSERT(s.pendingAsync() == 0);
        LivenessHold d = LivenessHold::acquire(HoldKind::Subscription, "ps4.d");
        HoldToken dt = d.detach();
        TEST_ASSERT(!d && s.pendingAsync() == 1);
        LivenessHold e = LivenessHold::adopt(dt);
        TEST_ASSERT(s.pendingAsync() == 1);
        // The end of this scope destroys `e`, which releases the last hold.
    }
    TEST_ASSERT(s.pendingAsync() == 0);
    {
        HoldToken t = s.acquireHold(HoldKind::Item, "ps4.hr");
        HoldRelease r(t);
        TEST_ASSERT(s.pendingAsync() == 1);
    }
    TEST_ASSERT(s.pendingAsync() == 0);
    if (s.holdCensusEnabled()) TEST_ASSERT(s.liveHoldCount() == 0);
}

#if !defined(_WIN32)
/// Runs `f` in a forked child, appends what the child writes to stderr to `err`, and returns the child's raw wait
/// status, as `waitpid` gives it. Returns -1 if no pipe could be made.
///
/// `f` is for code that is expected to abort. If it returns, the child exits with status 0. It must not throw, or the
/// child would carry on into the caller's code. Core dumps are off in the child. Of the parent's threads only the
/// calling one exists there, and the services keep the state they had in the parent, so `f` should call `initRuntime`
/// first. A failed `fork` is not detected.
template <class F> int runDeathChild(F f, std::string& err) {
    int fds[2];
    if (pipe(fds) != 0) return -1;
    pid_t pid = fork();
    if (pid == 0) {
        struct rlimit rl{0, 0};
        setrlimit(RLIMIT_CORE, &rl);
        close(fds[0]);
        dup2(fds[1], 2);
        close(fds[1]);
        f();
        _exit(0);
    }
    close(fds[1]);
    char buf[4096];
    ssize_t r;
    while ((r = read(fds[0], buf, sizeof buf)) > 0) err.append(buf, static_cast<size_t>(r));
    close(fds[0]);
    int st = 0;
    waitpid(pid, &st, 0);
    return st;
}

/// Checks that three wrong releases each end the process with `SIGABRT`: a second release, whose message names the site
/// that acquired the hold; the release of a token never issued, which is reported as unknown; and the release of
/// `kNoHold`, whose message is not checked. Checks nothing in a build without the census.
void test_liveness_double_release_aborts() {
    if (!Scheduler::instance().holdCensusEnabled()) return;
    std::string err;
    int st = runDeathChild([] {
        initRuntime();
        auto& s = Scheduler::instance();
        HoldToken t = s.acquireHold(HoldKind::Task, "ps5.site");
        s.releaseHold(t);
        s.releaseHold(t);
    }, err);
    TEST_ASSERT(WIFSIGNALED(st) && WTERMSIG(st) == SIGABRT);
    TEST_ASSERT(err.find("second release") != std::string::npos);
    TEST_ASSERT(err.find("ps5.site") != std::string::npos);

    std::string err2;
    st = runDeathChild([] {
        initRuntime();
        Scheduler::instance().releaseHold(kBogusTokenBase + 99);
    }, err2);
    TEST_ASSERT(WIFSIGNALED(st) && WTERMSIG(st) == SIGABRT);
    TEST_ASSERT(err2.find("unknown hold") != std::string::npos);

    std::string err3;
    st = runDeathChild([] {
        initRuntime();
        Scheduler::instance().releaseHold(kNoHold);
    }, err3);
    TEST_ASSERT(WIFSIGNALED(st) && WTERMSIG(st) == SIGABRT);
}
#endif

/// Checks that `Scheduler::parkResume` returns one token that names both the parked resume and its hold: something is
/// parked under it, and releasing it brings the count of live holds back to 0. Then checks that the event loop releases
/// the hold of a fired timer whose resume has already been taken.
void test_liveness_park_resume_token() {
    initRuntime();
    auto& s = Scheduler::instance();
    HPointer resume = Elm::alloc::allocFloat(1.5);
    Elm::StackRootGuard rg(&resume);
    u64 t = s.parkResume(resume, HoldKind::Task, "ps6.park");
    TEST_ASSERT(t != 0);
    TEST_ASSERT((t & Elm::Platform::kFreeHoldBit) == 0);
    TEST_ASSERT(s.pendingAsync() == 1);
    if (s.holdCensusEnabled()) TEST_ASSERT(s.holdIsLive(t));
    HPointer back = s.takePendingResume(t);
    TEST_ASSERT(!Elm::alloc::isNil(back));
    s.releaseHold(t);
    TEST_ASSERT(s.pendingAsync() == 0);
    if (s.holdCensusEnabled()) TEST_ASSERT(!s.holdIsLive(t));

    // With the resume gone, `processReadyAsync` calls nothing and only releases the hold.
    u64 t2 = s.parkResume(resume, HoldKind::Task, "ps6.timer");
    (void)s.takePendingResume(t2);
    TimerService::instance().schedule(1.0, t2);
    s.runEventLoop();
    TEST_ASSERT(s.pendingAsync() == 0);
}

/// Checks that the event loop returns with no hold left when four threads each acquire and release 10,000 holds, which
/// may overlap the loop running on this thread.
///
/// A further hold is released by another thread when the four are done. If the loop is asleep then and that wake-up is
/// lost, the case hangs until the test runner's time limit for it is reached, unless `ECO_LIVENESS_REPORT` is on, which
/// makes a sleeping loop look again every 10 s.
void test_liveness_concurrent_host_threads() {
    initRuntime();
    auto& s = Scheduler::instance();
    HoldToken gate = s.acquireHold(HoldKind::Task, "ps7.gate");
    std::vector<std::thread> threads;
    for (int k = 0; k < 4; ++k) {
        threads.emplace_back([&s] {
            for (int i = 0; i < 10000; ++i) {
                HoldToken t = s.acquireHold(HoldKind::Port, "ps7.thread");
                s.releaseHold(t);
            }
        });
    }
    std::thread closer([&] {
        for (auto& th : threads) th.join();
        s.releaseHold(gate);
    });
    s.runEventLoop();
    closer.join();
    TEST_ASSERT(s.pendingAsync() == 0);
    if (s.holdCensusEnabled()) TEST_ASSERT(s.liveHoldCount() == 0);
}

#if !defined(_WIN32)
/// Checks that `Scheduler::reportHolds` writes the kind and site of a live hold to stderr, and no longer writes the
/// site once the hold is released. Checks nothing in a build without the census.
void test_liveness_census_report() {
    initRuntime();
    auto& s = Scheduler::instance();
    if (!s.holdCensusEnabled()) return;
    std::string err;
    int st = runDeathChild([] {
        initRuntime();
        auto& s2 = Scheduler::instance();
        HoldToken t = s2.acquireHold(HoldKind::Subscription, "ps8.census.site");
        s2.reportHolds("ps8");
        s2.releaseHold(t);
        s2.reportHolds("ps8-after");
    }, err);
    TEST_ASSERT(WIFEXITED(st) && WEXITSTATUS(st) == 0);
    auto first = err.find("liveness report (ps8)");
    auto after = err.find("liveness report (ps8-after)");
    TEST_ASSERT(first != std::string::npos && after != std::string::npos);
    std::string live = err.substr(first, after - first);
    TEST_ASSERT(live.find("Subscription") != std::string::npos);
    TEST_ASSERT(live.find("ps8.census.site") != std::string::npos);
    TEST_ASSERT(err.substr(after).find("ps8.census.site") == std::string::npos);
}
#endif

// The effects an update produces are handed to the effect managers before control returns to the event loop, which can
// therefore not find the program idle between the update and the holds its effects acquire. The globals below record
// what the functions here see, for `test_liveness_effects_inside_update_drain`.

/// `Scheduler::drainDepth` at the last call of `ps9OnEffects`, or -1 before the first.
int g_ps9EffectsDepth = -1;
/// `Scheduler::drainDepth` when `ps9UpdateBody` ran, or -1 if it has not.
int g_ps9BodyDepth = -1;
/// Whether the drain that runs `ps9UpdateBody` has returned. The test sets it.
bool g_ps9OuterDrainReturned = false;
/// Whether the last call of `ps9OnEffects` came before `g_ps9OuterDrainReturned` was set.
bool g_ps9EffectsBeforeReturn = false;

/// Records when it was called, and returns a Task that succeeds with the manager's state unchanged. The evaluator of an
/// `onEffects` closure: `args` holds the encoded router, commands, subscriptions and state.
void* ps9OnEffects(void* args[]) {
    g_ps9EffectsDepth = Scheduler::instance().drainDepth();
    g_ps9EffectsBeforeReturn = !g_ps9OuterDrainReturned;
    HPointer state = Elm::Platform::detail::decodeBits(reinterpret_cast<uint64_t>(args[3]));
    return reinterpret_cast<void*>(Elm::Platform::detail::encodeBits(
        Scheduler::instance().taskSucceed(state)));
}

/// Returns a Task that succeeds with the manager's state unchanged. The evaluator of an `onSelfMsg` closure: `args`
/// holds the encoded router, message and state.
void* ps9OnSelfMsg(void* args[]) {
    HPointer state = Elm::Platform::detail::decodeBits(reinterpret_cast<uint64_t>(args[2]));
    return reinterpret_cast<void*>(Elm::Platform::detail::encodeBits(
        Scheduler::instance().taskSucceed(state)));
}

/// Returns unit. It stands in for the evaluator of the program's `sendToApp` closure; no effect here sends a message.
void* ps9SendToApp(void* /*args*/[]) {
    return reinterpret_cast<void*>(Elm::Platform::detail::encodeBits(Elm::alloc::unit()));
}

/// Records the drain depth, hands an empty command and an empty subscription to the effect managers, and returns a Task
/// that succeeds with unit. As the body of a binding, it stands in for a program's update.
HPointer ps9UpdateBody(HPointer /*captured*/) {
    g_ps9BodyDepth = Scheduler::instance().drainDepth();
    Elm::Platform::PlatformRuntime::instance().enqueueEffects(Elm::alloc::listNil(),
                                                              Elm::alloc::listNil());
    return Scheduler::instance().taskSucceed(Elm::alloc::unit());
}

/// Checks that a manager's `onEffects` runs while the drain that ran the stand-in for an update is still in progress.
/// The outermost drain runs that stand-in, `onEffects` is called at depth 1 or more, before that drain returns, and the
/// depth is 0 afterwards.
void test_liveness_effects_inside_update_drain() {
    initRuntime();
    auto& s = Scheduler::instance();
    auto& pr = Elm::Platform::PlatformRuntime::instance();
    using Elm::Platform::detail::encodeBits;
    HPointer init = s.taskSucceed(Elm::alloc::unit());
    Elm::StackRootGuard g1(&init);
    HPointer onEffects = Elm::alloc::allocClosure(ps9OnEffects, 4);
    Elm::StackRootGuard g2(&onEffects);
    HPointer onSelf = Elm::alloc::allocClosure(ps9OnSelfMsg, 3);
    Elm::StackRootGuard g3(&onSelf);
    Elm::Platform::PlatformRuntime::ManagerInfo info{
        encodeBits(init), encodeBits(onEffects), encodeBits(onSelf),
        encodeBits(Elm::alloc::listNil()), encodeBits(Elm::alloc::listNil())};
    pr.registerManager("PS9", info);
    HPointer sendToApp = Elm::alloc::allocClosure(ps9SendToApp, 2);
    (void)pr.setupEffects(sendToApp);
    s.drain();

    HPointer task = Elm::Platform::makeBinding<ps9UpdateBody>(Elm::alloc::unit());
    (void)s.rawSpawn(task);
    s.drain();  // the drain that runs the stand-in for an update
    g_ps9OuterDrainReturned = true;
    TEST_ASSERT(g_ps9BodyDepth == 1);
    TEST_ASSERT(g_ps9EffectsDepth >= 1);
    TEST_ASSERT(g_ps9EffectsBeforeReturn);
    TEST_ASSERT(s.drainDepth() == 0);
}

// `Platform.sendToApp` and `Platform.sendToSelf` return Tasks: building one must send nothing, and the message goes out
// when the Task runs. If the kernel sent when called, an effect manager that runs
// `List.map (sendToApp router) msgs |> Task.sequence` would send its messages in the order in which `List.map` happens
// to evaluate them, which can be last first, and not in the order of the list.
//
// These cases need `PlatformRuntime::routerForTest`, which exists only where `ECO_TEST_HOOKS` is on.
#if ECO_TEST_HOOKS
/// The number of calls of `ps13SendToApp` so far.
int g_ps13AppCalls = 0;
/// The number of calls of `ps13OnSelfMsg` so far.
int g_ps13SelfCalls = 0;

/// Counts a message sent to the program, and returns unit. It stands in for the evaluator of the program's `sendToApp`
/// closure, and ignores the message.
void* ps13SendToApp(void* /*args*/[]) {
    g_ps13AppCalls++;
    return reinterpret_cast<void*>(Elm::Platform::detail::encodeBits(Elm::alloc::unit()));
}

/// Counts a message sent to the manager itself, and returns a Task that succeeds with the manager's state unchanged.
/// The evaluator of an `onSelfMsg` closure, with `args` as in `ps9OnSelfMsg`.
void* ps13OnSelfMsg(void* args[]) {
    g_ps13SelfCalls++;
    HPointer state = Elm::Platform::detail::decodeBits(reinterpret_cast<uint64_t>(args[2]));
    return reinterpret_cast<void*>(Elm::Platform::detail::encodeBits(
        Scheduler::instance().taskSucceed(state)));
}

/// Makes the runtime, starts an effect manager named "PS13" whose self-messages and messages to the program are counted
/// by the two functions above, and returns its router. The caller must root the result before anything that may
/// collect.
HPointer ps13Setup() {
    initRuntime();
    auto& s = Scheduler::instance();
    auto& pr = Elm::Platform::PlatformRuntime::instance();
    using Elm::Platform::detail::encodeBits;
    HPointer init = s.taskSucceed(Elm::alloc::unit());
    Elm::StackRootGuard g1(&init);
    HPointer onEffects = Elm::alloc::allocClosure(ps9OnEffects, 4);
    Elm::StackRootGuard g2(&onEffects);
    HPointer onSelf = Elm::alloc::allocClosure(ps13OnSelfMsg, 3);
    Elm::StackRootGuard g3(&onSelf);
    Elm::Platform::PlatformRuntime::ManagerInfo info{
        encodeBits(init), encodeBits(onEffects), encodeBits(onSelf),
        encodeBits(Elm::alloc::listNil()), encodeBits(Elm::alloc::listNil())};
    pr.registerManager("PS13", info);
    HPointer sendToApp = Elm::alloc::allocClosure(ps13SendToApp, 1);  // its one argument is the message
    (void)pr.setupEffects(sendToApp);
    s.drain();
    const uint64_t router = pr.routerForTest("PS13");
    TEST_ASSERT(router != 0);
    return Elm::Platform::detail::decodeBits(router);
}

/// Checks that building the Task of `Platform.sendToApp` sends nothing, even once the scheduler is drained, and that
/// each of two runs of the same Task sends one message.
void test_send_to_app_is_a_task() {
    HPointer router = ps13Setup();
    Elm::StackRootGuard g(&router);
    auto& s = Scheduler::instance();
    HPtr task = Elm_Kernel_Platform_sendToApp(HPtr::fromBits(Elm::Platform::detail::encodeBits(router)),
                                              HPtr::fromBits(Elm::Platform::detail::encodeBits(Elm::alloc::unit())));
    HPointer taskHP = Elm::Platform::detail::decodeBits(task.toBits());
    Elm::StackRootGuard gt(&taskHP);
    s.drain();
    TEST_ASSERT(g_ps13AppCalls == 0);
    (void)s.rawSpawn(taskHP);
    s.drain();
    TEST_ASSERT(g_ps13AppCalls == 1);
    (void)s.rawSpawn(taskHP);
    s.drain();
    TEST_ASSERT(g_ps13AppCalls == 2);
}

/// Checks that building the Task of `Platform.sendToSelf` sends nothing, even once the scheduler is drained, and that
/// one run of it sends one message.
void test_send_to_self_is_a_task() {
    HPointer router = ps13Setup();
    Elm::StackRootGuard g(&router);
    auto& s = Scheduler::instance();
    const int before = g_ps13SelfCalls;
    HPtr task = Elm_Kernel_Platform_sendToSelf(HPtr::fromBits(Elm::Platform::detail::encodeBits(router)),
                                               HPtr::fromBits(Elm::Platform::detail::encodeBits(Elm::alloc::unit())));
    HPointer taskHP = Elm::Platform::detail::decodeBits(task.toBits());
    Elm::StackRootGuard gt(&taskHP);
    s.drain();
    TEST_ASSERT(g_ps13SelfCalls - before == 0);
    (void)s.rawSpawn(taskHP);
    s.drain();
    TEST_ASSERT(g_ps13SelfCalls - before == 1);
}
#endif

// ---- Withdrawal -------------------------------------------------------------
//
// Work that is no longer wanted, such as a killed process's sleep, is withdrawn, and its hold must still be released
// exactly once, even when the work finishes at the same moment.

/// Withdraws a timer with no delay as soon as it is scheduled, 1,000 times, and checks after each that no hold is left,
/// no resume is parked under the token, and, in a census build, the token's hold is not live. No fired token is left at
/// the end.
///
/// `withdrawParkedTimer` is what the kill handle of a `Process.sleep` calls. If the timer has fired by the time the
/// withdrawal tries to cancel it, the event loop releases the hold; otherwise it is cancelled and the withdrawal
/// releases the hold. The test does not check that both orders occurred.
void test_liveness_sleep_kill_races_fire() {
    initRuntime();
    auto& s = Scheduler::instance();
    HPointer resume = Elm::alloc::allocFloat(2.5);
    Elm::StackRootGuard rg(&resume);
    for (int i = 0; i < 1000; ++i) {
        u64 t = s.parkResume(resume, HoldKind::Task, "ps10.sleep");
        TimerService::instance().schedule(0.0, t);
        if (i % 2 == 1) std::this_thread::yield();  // varies the interleaving
        Elm::Platform::withdrawParkedTimer(t);
        s.runEventLoop();  // releases the hold here if the timer fired first
        TEST_ASSERT(s.pendingAsync() == 0);
        TEST_ASSERT(Elm::alloc::isNil(s.takePendingResume(t)));
        if (s.holdCensusEnabled()) TEST_ASSERT(!s.holdIsLive(t));
    }
    TEST_ASSERT(!TimerService::instance().hasReadyTokens());
}

#if !defined(_WIN32)
/// A TCP listener on the loopback address that never accepts a connection or answers, open from construction to
/// destruction.
///
/// It relies on the operating system completing connections from the listen backlog, so that a client connects and then
/// waits for a response that does not come. It must not be copied, although the compiler allows it: both copies would
/// close the same descriptor.
struct SilentListener {
    int fd = -1;   ///< -1 if no socket could be made.
    int port = 0;  ///< The port the system chose, or 0 if the listener could not be set up.
    /// Opens the listener on a port the system chooses. If that fails, `port` stays 0.
    SilentListener() {
        fd = ::socket(AF_INET, SOCK_STREAM, 0);
        sockaddr_in a{};
        a.sin_family = AF_INET;
        a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        a.sin_port = 0;
        if (fd < 0 || ::bind(fd, reinterpret_cast<sockaddr*>(&a), sizeof a) != 0 ||
            ::listen(fd, 8) != 0) {
            return;
        }
        socklen_t len = sizeof a;
        ::getsockname(fd, reinterpret_cast<sockaddr*>(&a), &len);
        port = ntohs(a.sin_port);
    }
    ~SilentListener() { if (fd >= 0) ::close(fd); }
};

/// Checks `HttpService::RequestControl::abort` on a running request and on a queued one.
///
/// Request A gets no response and so occupies the service's one worker, which leaves B in the queue. Aborting B returns
/// true, and aborting it again returns false. Aborting A returns false, and A's result then arrives as a
/// `NetworkError`. No result for B appears in the 300 ms after that.
void test_liveness_http_abort_queued_and_running() {
    initRuntime();
    SilentListener srv;
    TEST_ASSERT(srv.port != 0);
    std::string url = "http://127.0.0.1:" + std::to_string(srv.port) + "/";
    auto& http = HttpService::instance();
    using RC = HttpService::RequestControl;

    auto ca = std::make_shared<RC>();
    auto cb = std::make_shared<RC>();
    HttpService::Request a;
    a.token = kBogusTokenBase + 1101;
    a.method = "GET";
    a.url = url;
    a.control = ca;
    HttpService::Request b = a;
    b.token = kBogusTokenBase + 1102;
    b.control = cb;
    http.submit(std::move(a));
    http.submit(std::move(b));

    TEST_ASSERT(waitFor([&] { return ca->state.load() == RC::Running; }));
    TEST_ASSERT(cb->state.load() == RC::Queued);
    TEST_ASSERT(cb->abort());
    TEST_ASSERT(cb->state.load() == RC::Aborted);
    TEST_ASSERT(!cb->abort());

    TEST_ASSERT(!ca->abort());
    TEST_ASSERT(ca->state.load() == RC::AbortRequested);
    HttpService::Result r;
    TEST_ASSERT(waitFor([&] { return http.tryPopResult(r); }, 10000));
    TEST_ASSERT(r.token == kBogusTokenBase + 1101);
    TEST_ASSERT(r.error == HttpService::ErrorKind::NetworkError);

    // Time for the worker to take B from the queue and skip it.
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    TEST_ASSERT(!http.hasReadyResults());
    TEST_ASSERT(cb->state.load() == RC::Aborted);
}
#endif

/// Checks that withdrawing a timer with 120 s to go releases its hold at once and removes the timer, and that the event
/// loop then returns within 5 s.
///
/// This is how the effect manager behind `Time.every` drops the next tick when the program unsubscribes. The manager
/// itself is not used here; the Elm program `LiveTimeEveryDropTest` in the end-to-end tests unsubscribes through it.
void test_liveness_time_every_drop_cancels_tick() {
    initRuntime();
    auto& s = Scheduler::instance();
    HPointer tick = Elm::alloc::allocFloat(3.5);  // stands in for the tick closure
    Elm::StackRootGuard rg(&tick);
    u64 t = s.parkResume(tick, HoldKind::Task, "ps12.every");
    TimerService::instance().schedule(120000.0, t);
    TEST_ASSERT(s.pendingAsync() == 1);
    Elm::Platform::withdrawParkedTimer(t);
    TEST_ASSERT(s.pendingAsync() == 0);
    auto t0 = std::chrono::steady_clock::now();
    s.runEventLoop();
    auto took = std::chrono::steady_clock::now() - t0;
    TEST_ASSERT(took < std::chrono::seconds(5));
    TEST_ASSERT(!TimerService::instance().cancel(t));
}

}  // namespace

void registerPlatformServicesTests(IsolatedTestRunner::IsolatedTestCaseSuite& suite) {
#if !defined(_WIN32)
    suite.add(Testing::TestCase("platform-services/PS1 quiescence continues only while a listener delivers", test_quiescence_fires_once_per_arming));
    suite.add(Testing::TestCase("platform-services/PS2 quiescence listener returning false exits", test_quiescence_listener_without_async_exits));
    suite.add(Testing::TestCase("platform-services/PS3 quiescence never in embed mode", test_quiescence_never_in_embed_mode));
#endif
    suite.add(Testing::TestCase("platform-services/PS4 timer cancel pending", test_timer_cancel_pending));
    suite.add(Testing::TestCase("platform-services/PS5 timer cancel after fire", test_timer_cancel_after_fire_returns_false));
#if !defined(_WIN32)
    suite.add(Testing::TestCase("platform-services/PS6 wait lanes route results", test_wait_lanes_route_results));
    suite.add(Testing::TestCase("platform-services/PS7 wait signal death 128+sig", test_wait_signal_death_is_128_plus_sig));
    suite.add(Testing::TestCase("platform-services/PS8 wait exited before submit", test_wait_exited_before_submit_is_delivered));
    suite.add(Testing::TestCase("platform-services/PS8b wait leaves other children alone", test_wait_leaves_other_children_alone));
    suite.add(Testing::TestCase("platform-services/PS8c wait for a non-child fails promptly", test_wait_for_non_child_fails_promptly));
#else
    suite.add(Testing::TestCase("platform-services/PS8d wait: an NTSTATUS exit code is non-negative", test_wait_ntstatus_exit_code_non_negative));
#endif
    suite.add(Testing::TestCase("platform-services/PS9 exit code roundtrip", test_exit_code_roundtrip));
    // Two series of numbers overlap from PS4 to PS9. In the second series, PS4 to PS12 have the
    // prefix "liveness" in their names.
    suite.add(Testing::TestCase("platform-services/liveness PS4 LivenessHold acquire move release", test_liveness_hold_raii));
#if !defined(_WIN32)
    suite.add(Testing::TestCase("platform-services/liveness PS5 double release aborts", test_liveness_double_release_aborts));
#endif
    suite.add(Testing::TestCase("platform-services/liveness PS6 parkResume token", test_liveness_park_resume_token));
    suite.add(Testing::TestCase("platform-services/liveness PS7 concurrent host threads", test_liveness_concurrent_host_threads));
#if !defined(_WIN32)
    suite.add(Testing::TestCase("platform-services/liveness PS8 census report", test_liveness_census_report));
#endif
    suite.add(Testing::TestCase("platform-services/liveness PS9 onEffects inside update drain", test_liveness_effects_inside_update_drain));
    suite.add(Testing::TestCase("platform-services/liveness PS10 sleep kill races fire", test_liveness_sleep_kill_races_fire));
#if !defined(_WIN32)
    suite.add(Testing::TestCase("platform-services/liveness PS11 http abort queued and running", test_liveness_http_abort_queued_and_running));
#endif
    suite.add(Testing::TestCase("platform-services/liveness PS12 Time.every drop cancels tick", test_liveness_time_every_drop_cancels_tick));
#if ECO_TEST_HOOKS
    suite.add(Testing::TestCase("platform-services/PS13 sendToApp is a Task: sends when run, not when built", test_send_to_app_is_a_task));
    suite.add(Testing::TestCase("platform-services/PS14 sendToSelf is a Task: sends when run, not when built", test_send_to_self_is_a_task));
#endif
}
