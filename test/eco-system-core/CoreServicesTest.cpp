// The core services of eco/system can fail in ways that an ordinary run seldom shows: a thread or a descriptor that
// cannot be created, memory that runs out inside a `catch`, a kernel body that throws after it has done its work. These
// tests force such failures. A regression in how they are handled could lose an error message, resume a Task twice,
// leak a descriptor or end the process, and could otherwise go unnoticed.
//
// The file is one area, "core-services", of the `eco-system-core-test` binary. A check that fails is counted and
// printed, and does not itself end the test (`CoreCheck.hpp`). Two tests run in the binary's own process, on the heap
// and Scheduler that `initCoreRuntime` sets up. Each of the others runs a child scenario, a function in a fresh process
// (`ChildScenario.hpp`), because it needs a service that has not been created yet, or because the fault could end
// the process. A scenario reports by its exit status, 0 being the good one. For the pool's out-of-memory scenario
// this file also replaces the global `operator new` of the whole binary, with one that behaves ordinarily until a
// thread arms it.
//
// What the tests establish:
//
// - `testRunErrKeepsMessage`: a `std::runtime_error` thrown in a body guarded with the `RunErr` shape gives a failed
//   Task with kind 0, code "EIO", exit code -1, and the exception's message as its stderr.
// - `testAsyncFailureUncounted`: when an async body completes its Task and then throws, the Task is resumed once,
//   with the body's own success.
// - `testAsyncFailureCounted`: the same for a body whose parked resume has a hold, a token that keeps the event loop
//   running. The number of live holds also ends where it started.
// - `testPoolPartialStart`: when its second worker thread cannot be started, `SysWorkPool` is still created, once,
//   with one worker, and that worker finishes a job.
// - `testReactorInitFdLeak`: when the process can open only one more descriptor, `IoReactor` reports on stderr that it
//   cannot create its event loop, and that descriptor number is closed afterwards. The limit is meant to make `eventfd`
//   fail once the epoll descriptor is open, but the test does not confirm that the start got that far.
// - `testPoolOomInHandler`: when memory runs out while a pool worker records a job's exception, the job still gets a
//   `PoolException` result and the process goes on.
//
// `testPoolPartialStart` checks nothing in a build without `ECO_TEST_HOOKS`, or where `hardware_concurrency()` is
// below 2. `testReactorInitFdLeak` checks nothing except on Linux. Each prints "skipped" then.
//
// Among what is not tested here: a pool whose first worker cannot be started, or whose later one fails with anything
// but `std::system_error`; the delivery of a pool result to its Task, since the scenarios take results from the pool
// themselves; the message of the `PoolException` made when memory ran out; the other steps of the reactor's start;
// and an async body that throws before it has completed its Task.

#include "EcoSystemCoreTest.hpp"

#include "eco-system/Core/Core.hpp"
#include "eco-system/Core/IoReactor.hpp"
#include "eco-system/Core/SysWorkPool.hpp"
#include "eco-system/Stream/StreamTable.hpp"

#include <atomic>
#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <new>
#include <stdexcept>
#include <string>
#include <system_error>
#include <thread>

#if !defined(_WIN32)
#include <fcntl.h>
#include <sys/resource.h>
#include <unistd.h>
#endif

using namespace Eco::System;

// ---------------------------------------------------------------------------
// A global `operator new` that can be made to fail
// ---------------------------------------------------------------------------

namespace {
/// How many of the calling thread's next calls of the `operator new` below are to fail. Only the job of
/// `scenarioCore18PoolOomInHandler` sets it.
thread_local int g_core18FailNews = 0;
/// The number of calls that the `operator new` below has made fail, on all threads. It stays 0 if
/// the binary uses some other definition of the operator.
std::atomic<int> g_core18HookFired{0};
}  // namespace

/// Allocates `n` bytes with `malloc`, or throws `std::bad_alloc` if there is no memory or the calling thread has
/// armed a failure in `g_core18FailNews`, which it then counts down.
///
/// It replaces the library's operator for the whole binary. The library's own array and nothrow forms call it too,
/// except those that take an alignment, and the library's `operator delete` is assumed to release memory with `free`.
/// It is weak so that another replacement in the binary does not clash with it when linking; that one would then be
/// used instead.
__attribute__((weak)) void* operator new(std::size_t n) {
    if (g_core18FailNews > 0) {
        --g_core18FailNews;
        g_core18HookFired.fetch_add(1, std::memory_order_relaxed);
        throw std::bad_alloc();
    }
    void* p = std::malloc(n ? n : 1);
    if (!p) throw std::bad_alloc();
    return p;
}

namespace {

/// The clock of the scenarios' deadlines. It is not affected by changes to the system time.
using Clock = std::chrono::steady_clock;

/// Returns whether `needle`, which must not be null, occurs in `s`.
bool contains(const std::string& s, const char* needle) { return s.find(needle) != std::string::npos; }

// ---------------------------------------------------------------------------
// The message of a RunErr failure
// ---------------------------------------------------------------------------

/// Returns the failure Task that the `RunErr` guard makes of a `std::runtime_error` with the message "spawn table
/// full".
HPointer throwingRunErrBody(HPointer) {
    ECO_SYSTEM_BODY_GUARD(RunErr,
        throw std::runtime_error("spawn table full");
    )
}

/// Checks the kind, code, exit code and stderr of the failure from `throwingRunErrBody`. Its stdout is not checked.
void testRunErrKeepsMessage() {
    std::printf("core/failure-for-run-err-keeps-the-exception-message\n");
    HPointer t = throwingRunErrBody(alloc::unit());
    Elm::StackRootGuard g(&t);
    auto* task = static_cast<Elm::Task*>(Allocator::instance().resolve(t));
    CHECK(task->ctor == Elm::alloc::Task_Fail);
    if (task->ctor != Elm::alloc::Task_Fail) return;
    Tuple3* outer = asTuple3(task->value.p);
    CHECK(outer->a.i == 0);
    CHECK(toStdString(outer->b.p) == "EIO");
    Tuple3* inner = asTuple3(outer->c.p);
    CHECK(inner->a.i == -1);
    const std::string err = toStdBytes(inner->c.p);
    CHECK_MSG(err == "spawn table full",
              "CORE-07: RunErr stderr field is \"" + err + "\", expected \"spawn table full\"");
}

// ---------------------------------------------------------------------------
// An async body that throws after it has completed its Task
// ---------------------------------------------------------------------------

// What `core08RecordResumeEval` has seen since `runCompletesThenThrows` last reset it. A constructor of `0xFFFF`
// means that there was no call.

/// The number of times the resume closure was called.
int g_core08Calls = 0;
/// The constructor of the Task in the last call.
uint16_t g_core08LastCtor = 0xFFFF;
/// The constructor of the Task in the first call.
uint16_t g_core08FirstCtor = 0xFFFF;

/// Records a call of the resume closure: counts it and notes the constructor of the Task in `args[0]`. Returns `()`.
/// This is the evaluator of the closure that `runCompletesThenThrows` makes.
void* core08RecordResumeEval(void* args[]) {
    HPointer task = dec(args[0]);
    auto* t = static_cast<Elm::Task*>(Allocator::instance().resolve(task));
    if (g_core08Calls == 0) g_core08FirstCtor = static_cast<uint16_t>(t->ctor);
    g_core08LastCtor = static_cast<uint16_t>(t->ctor);
    ++g_core08Calls;
    return reinterpret_cast<void*>(enc(alloc::unit()));
}

/// Runs an async body that parks `resume`, completes its Task with `()` through `streamCompleteOk`, and then throws.
/// Returns the `()` that the `FErr` guard gives as the kill handle.
///
/// With `countedPark`, parking also acquires a hold, which `streamCompleteOk` releases. `counted` stays true after
/// that, so the guard is told of a hold that is already gone.
HPointer completesThenThrowsBody(HPointer resume, bool countedPark) {
    uint64_t token = 0;
    bool counted = false;
    ECO_SYSTEM_ASYNC_GUARD(FErr, resume, token, counted,
        auto& sched = Scheduler::instance();
        if (countedPark) {
            token = sched.parkResume(resume, HoldKind::Task, "test.core08");
            counted = true;
        } else {
            token = sched.registerPendingResume(resume);
        }
        streamCompleteOk(token, counted, alloc::unit());
        throw std::runtime_error("late");
    )
}

/// Resets the record of resume calls and runs `completesThenThrowsBody` with a new recording closure. The calls are
/// made before this returns.
void runCompletesThenThrows(bool countedPark) {
    g_core08Calls = 0;
    g_core08FirstCtor = g_core08LastCtor = 0xFFFF;
    HPointer resume = alloc::allocClosureK(&core08RecordResumeEval, 1, PK_Boxed);
    Elm::StackRootGuard g(&resume);
    (void)completesThenThrowsBody(resume, countedPark);
}

/// Checks, for a resume parked without a hold, that it is called once, with `Task_Succeed`.
void testAsyncFailureUncounted() {
    std::printf("core/async-failure-after-a-synchronous-completion (uncounted park)\n");
    runCompletesThenThrows(false);
    CHECK_MSG(g_core08Calls >= 1 && g_core08FirstCtor == Elm::alloc::Task_Succeed,
              "precondition: the body's own completion resumed with Task_Succeed (calls " +
                  std::to_string(g_core08Calls) + ")");
    CHECK_MSG(g_core08Calls == 1, "CORE-08: resume called " + std::to_string(g_core08Calls) +
                                      " times, last ctor " + std::to_string(g_core08LastCtor) +
                                      " (1 = Task_Fail \"late\")");
}

/// Child scenario: runs the body whose resume is parked with a hold, and returns the exit status.
///
/// - 0: the resume was called once, and as many holds are live as before.
/// - 1: the resume was called again, or the number of live holds changed.
/// - 3: the precondition failed: the first call was not the body's own success, or there was none.
///
/// If the hold is released twice, a build that keeps the hold census (`Scheduler::holdCensusEnabled`) aborts instead
/// of returning.
int scenarioCore08Counted() {
    initCoreRuntime();
    auto& sched = Scheduler::instance();
    const int before = sched.pendingAsync();
    runCompletesThenThrows(true);
    const int after = sched.pendingAsync();
    std::printf("core08-counted: calls %d first %u last %u pendingAsync %d -> %d census %d\n", g_core08Calls,
                g_core08FirstCtor, g_core08LastCtor, before, after, sched.holdCensusEnabled() ? 1 : 0);
    std::fflush(stdout);
    if (g_core08Calls < 1 || g_core08FirstCtor != Elm::alloc::Task_Succeed) return 3;
    return (g_core08Calls == 1 && after == before) ? 0 : 1;
}

/// Runs `scenarioCore08Counted` in a child process and checks that it exits with 0.
void testAsyncFailureCounted() {
    std::printf("core/async-failure-after-a-synchronous-completion (counted park, child)\n");
    auto r = ChildScenario::runChildScenario("core/async-failure-counted-park", {}, 30000);
    CHECK_MSG(r.started && r.ok(), "core/async-failure-counted-park: " + r.describe() + "; stdout: " + r.out +
                                       "; stderr: " + r.err);
}

#if !defined(_WIN32)

// ---------------------------------------------------------------------------
// A work pool that cannot start all its workers
// ---------------------------------------------------------------------------

#if ECO_TEST_HOOKS
/// The number of worker starts that `core01Starter` has been asked for, the failed one included.
std::atomic<int> g_core01Starts{0};

/// Starts a detached thread running `body`, except on the second call, which throws `std::system_error` as
/// `std::thread` does when no thread can be created. Later calls succeed, so a pool that is constructed again shows
/// in the count.
void core01Starter(std::function<void()> body) {
    const int n = g_core01Starts.fetch_add(1) + 1;
    if (n == 2) throw std::system_error(EAGAIN, std::generic_category(), "test: cannot start thread");
    std::thread(std::move(body)).detach();
}

/// Returns the result of the scenario's job, an `int64_t`. Runs on the pool's worker.
PoolResult core01Work() { return PoolResult::of(int64_t{42}); }
/// Returns a Task that succeeds with `()`. `submit` requires a completion, but the scenario pops the result itself,
/// so this is not called.
HPointer core01Complete(PoolResult&) { return succeedUnit(); }

/// Child scenario: creates the work pool with `core01Starter`, gives it a job, and returns the exit status.
///
/// - 0: neither call of `instance` threw, the second started no more workers, the pool counts one worker, and the job
///   gave its `int64_t` within 10 seconds.
/// - 1: one of those did not hold.
/// - 3: the precondition failed: creating the pool did not try to start a second worker.
///
/// A constructor that threw after the first worker had started would leave that worker using a destroyed pool, and
/// the next call of `instance` would construct another.
int scenarioCore01PartialStart() {
    initCoreRuntime();
    SysWorkPool::setWorkerStarterForTest(&core01Starter);
    bool firstThrew = false;
    bool secondThrew = false;
    SysWorkPool* p = nullptr;
    try {
        p = &SysWorkPool::instance();
    } catch (const std::system_error& e) {
        firstThrew = true;
        std::printf("core01: first instance() threw: %s\n", e.what());
        std::fflush(stdout);
    }
    const int startsAfterFirst = g_core01Starts.load();
    if (startsAfterFirst < 2) {
        std::printf("core01: precondition: starter called %d times (hardware_concurrency %u)\n",
                    startsAfterFirst, std::thread::hardware_concurrency());
        return 3;
    }
    try {
        p = &SysWorkPool::instance();
    } catch (const std::system_error& e) {
        secondThrew = true;
        std::printf("core01: second instance() threw: %s\n", e.what());
    }
    const int startsAfterSecond = g_core01Starts.load();
    std::printf("core01: starter calls %d after first, %d after second; threadCount %zu\n", startsAfterFirst,
                startsAfterSecond, p ? p->threadCount() : size_t(0));
    std::fflush(stdout);
    if (firstThrew || secondThrew || startsAfterSecond != startsAfterFirst) return 1;
    if (p->threadCount() != 1) {
        std::printf("core01: threadCount %zu, expected 1\n", p->threadCount());
        return 1;
    }
    auto& sched = Scheduler::instance();
    const uint64_t token = sched.parkResume(alloc::unit(), HoldKind::Task, "test.core01");
    p->submit(token, &core01Work, &core01Complete);
    SysWorkPool::Item item;
    bool popped = false;
    const auto deadline = Clock::now() + std::chrono::seconds(10);
    while (!(popped = p->tryPop(item)) && Clock::now() < deadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    (void)sched.takePendingResume(token);
    sched.releaseHold(token);
    std::printf("core01: job %s\n", popped ? "completed" : "did not complete");
    return popped && item.result.holds<int64_t>() ? 0 : 1;
}
#endif

/// Runs `scenarioCore01PartialStart` in a child process and checks that it exits with 0. Prints "skipped" and checks
/// nothing without test hooks, or with fewer than two hardware threads, where the pool wants only one worker.
void testPoolPartialStart() {
    std::printf("work-pool/survives-a-worker-that-cannot-be-started (child)\n");
#if ECO_TEST_HOOKS
    if (std::thread::hardware_concurrency() < 2) {
        std::printf("  skipped: hardware_concurrency < 2, the pool starts one worker only\n");
        return;
    }
    auto r = ChildScenario::runChildScenario("work-pool/partial-start", {}, 30000);
    CHECK_MSG(r.started && r.ok(), "work-pool/partial-start: " + r.describe() + "; stdout: " + r.out +
                                       "; stderr: " + r.err);
#else
    std::printf("  skipped: no test hooks in this build\n");
#endif
}

// ---------------------------------------------------------------------------
// A reactor that cannot create its event loop
// ---------------------------------------------------------------------------

#if defined(__linux__)
/// Returns whether descriptor `fd` is open: whether asking for its flags gives anything but `EBADF`.
bool fdOpen(int fd) { return ::fcntl(fd, F_GETFD) != -1 || errno != EBADF; }

/// Returns what descriptor `fd` refers to, as its link in `/proc/self/fd` names it, cut off at 255 bytes. Returns
/// "(closed)" if the link cannot be read.
std::string fdTarget(int fd) {
    char path[64], buf[256];
    std::snprintf(path, sizeof path, "/proc/self/fd/%d", fd);
    ssize_t n = ::readlink(path, buf, sizeof buf - 1);
    if (n < 0) return "(closed)";
    buf[n] = '\0';
    return buf;
}

/// Child scenario: creates the reactor while the process can open only one more descriptor, and returns the exit
/// status.
///
/// - 0: the one free descriptor number, `f0`, is closed again afterwards.
/// - 1: it is open, and is an epoll descriptor.
/// - 3: the precondition failed: the descriptor limit could not be read or set, or `f0` is open as something else.
///
/// It cannot tell an epoll descriptor that was closed from one that was never opened, so 0 alone does not show that
/// the start got as far as the `eventfd`.
int scenarioCore14ReactorInitFdLeak() {
    int f0 = 0;
    while (fdOpen(f0)) ++f0;
    int f1 = f0 + 1;
    while (fdOpen(f1)) ++f1;
    struct rlimit old {};
    if (::getrlimit(RLIMIT_NOFILE, &old) != 0) return 3;
    struct rlimit lim = old;
    lim.rlim_cur = static_cast<rlim_t>(f1);   // `f1` is the next free number, so only `f0` can be opened
    if (::setrlimit(RLIMIT_NOFILE, &lim) != 0) return 3;
    (void)IoReactor::instance();   // meant: `epoll_create1` takes `f0`, then `eventfd` fails with EMFILE
    ::setrlimit(RLIMIT_NOFILE, &old);
    const std::string target = fdTarget(f0);
    const bool open = fdOpen(f0);
    std::printf("core14: f0 %d f1 %d; after IoReactor::instance() f0 is %s (%s)\n", f0, f1,
                open ? "open" : "closed", target.c_str());
    std::fflush(stdout);
    if (open && target.find("eventpoll") == std::string::npos) return 3;
    return open ? 1 : 0;
}
#endif

/// Runs `scenarioCore14ReactorInitFdLeak` in a child process, and checks that the reactor reported on stderr that it
/// could not create its event loop, and that the child exits with 0. Prints "skipped" and checks nothing except on
/// Linux.
void testReactorInitFdLeak() {
    std::printf("io-reactor/backend-init-failure-closes-what-it-opened (child)\n");
#if defined(__linux__)
    auto r = ChildScenario::runChildScenario("io-reactor/init-failure-fd-leak", {}, 30000);
    CHECK_MSG(contains(r.err, "cannot create the event loop"),
              "precondition: the reactor reported the init failure; stderr: " + r.err);
    CHECK_MSG(r.started && r.ok(),
              "CORE-14 child: " + r.describe() + "; stdout: " + r.out + "; stderr: " + r.err);
#else
    std::printf("  skipped: epoll only\n");
#endif
}

// ---------------------------------------------------------------------------
// A pool worker that runs out of memory while it records an exception
// ---------------------------------------------------------------------------

/// Returns a Task that succeeds with `()`. `submit` requires a completion, but the scenario pops the result itself,
/// so this is not called.
HPointer core18Complete(PoolResult&) { return succeedUnit(); }

/// Child scenario: runs a pool job that throws, with the worker's next call of `operator new` made to fail, and
/// returns the exit status.
///
/// - 0: the job's result is a `PoolException`. What message it carries is not checked.
/// - 1: the result is something else.
/// - 3: no result arrived within 10 seconds.
/// - 4: no call was made to fail, for example because the binary uses another `operator new`.
///
/// If the `std::bad_alloc` left the worker's thread function, `std::terminate` would end the child, normally with
/// SIGABRT, and there would be no exit status.
int scenarioCore18PoolOomInHandler() {
    initCoreRuntime();
    auto& pool = SysWorkPool::instance();
    auto& sched = Scheduler::instance();
    const uint64_t token = sched.parkResume(alloc::unit(), HoldKind::Task, "test.core18");
    pool.submit(token,
                []() -> PoolResult {
                    std::runtime_error e(std::string(100, 'x'));   // too long to be held inside a `std::string`
                    g_core18FailNews = 1;                           // the worker's copy of the message fails
                    throw e;
                },
                &core18Complete);
    SysWorkPool::Item item;
    bool popped = false;
    const auto deadline = Clock::now() + std::chrono::seconds(10);
    while (!(popped = pool.tryPop(item)) && Clock::now() < deadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    (void)sched.takePendingResume(token);
    sched.releaseHold(token);
    const int fired = g_core18HookFired.load();
    std::printf("core18: popped %d, hook fired %d, PoolException %d\n", popped ? 1 : 0, fired,
                popped && item.result.holds<PoolException>() ? 1 : 0);
    std::fflush(stdout);
    if (fired == 0) return 4;
    if (!popped) return 3;
    return item.result.holds<PoolException>() ? 0 : 1;
}

/// Runs `scenarioCore18PoolOomInHandler` in a child process and checks that it exits with 0.
void testPoolOomInHandler() {
    std::printf("work-pool/worker-survives-bad-alloc-while-recording-an-exception (child)\n");
    auto r = ChildScenario::runChildScenario("work-pool/oom-in-exception-handler", {}, 30000);
    CHECK_MSG(r.started && r.ok(),
              "CORE-18 child: " + r.describe() + "; stdout: " + r.out + "; stderr: " + r.err);
}

#endif  // !_WIN32

}  // namespace

// The first two tests run in this process and use the heap and Scheduler that `main` has set up with
// `initCoreRuntime`.
void runCoreServicesTests() {
    testRunErrKeepsMessage();
    testAsyncFailureUncounted();
    testAsyncFailureCounted();
#if !defined(_WIN32)
    testPoolPartialStart();
    testReactorInitFdLeak();
    testPoolOomInHandler();
#endif
}

// The conditions match those of the tests, so a scenario is registered in every build whose test runs it.
void registerCoreServicesScenarios() {
    ChildScenario::add("core/async-failure-counted-park", scenarioCore08Counted);
#if !defined(_WIN32)
#if ECO_TEST_HOOKS
    ChildScenario::add("work-pool/partial-start", scenarioCore01PartialStart);
#endif
#if defined(__linux__)
    ChildScenario::add("io-reactor/init-failure-fd-leak", scenarioCore14ReactorInitFdLeak);
#endif
    ChildScenario::add("work-pool/oom-in-exception-handler", scenarioCore18PoolOomInHandler);
#endif
}
