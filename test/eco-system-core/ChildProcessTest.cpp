// Tests of what `ChildProcess` leaves behind when an exception interrupts the start of a child process.
//
// Starting a child adds a *job* to the table `childJobs()` and, unless the child is Detached, takes a *hold*, a token
// that keeps the program running until the job completes. A job completes only once its child's exit, or a failure to
// wait for it, is reported, so nothing completes a job if an exception, such as running out of memory, comes before the
// exit is being watched. The start must then undo the job. Otherwise the job stays in the table, its hold, if it has
// one, keeps the program running for good, and the child is never reaped.
//
// Each test runs a child scenario, a function that `ChildScenario` runs in a fresh process of this binary. The
// scenario installs the run fault hook, which throws `std::bad_alloc` at a chosen `RunFaultSite`, starts
// `sh -c "sleep 1"` with a runDuration of 500 ms, and prints one line of counts for each start. The test checks those
// lines. The timer is armed by the time `BeforeWaitSubmit` is reached, and not yet at `BeforeJobWatch`.
//
// What the tests check:
//   - `testRunFaultAfterPark`: a `ChildProcess.run` interrupted at `BeforeJobWatch`, and another at
//     `BeforeWaitSubmit`, each fails its Task once and leaves the number of jobs and of live holds as it was.
//   - `testSpawnFault`: a `Spawn` command interrupted at `BeforeWaitSubmit`, with an Integrated and with an External
//     connection, lets the exception out of the manager's `onEffects`, leaves no child running or unreaped, and leaves
//     the numbers of jobs, live holds and open fds as they were.
//
// Among what is not tested: whether an interrupted run kills and reaps its child or closes its pipes, an exception
// before a run's resume is parked, a spawn interrupted anywhere else, and the Ignored and Detached connections. The fd
// check needs `/proc/self/fd`; without it, both counts are -1 and the check passes.
//
// The hook exists only where `ECO_TEST_HOOKS` is 1. Elsewhere both tests fail rather than being skipped. This binary
// is not built on Windows.

#include "EcoSystemCoreTest.hpp"

#include "eco-system/ChildProcess/ChildProcess.hpp"
#include "eco-system/ChildProcess/ChildProcessManager.hpp"
#include "eco-system/Core/Core.hpp"
#include "eco-system/Core/SignalService.hpp"

#include <atomic>
#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstring>
#include <new>
#include <string>
#include <thread>
#include <vector>

#include <dirent.h>
#include <signal.h>
#include <sys/resource.h>
#include <sys/wait.h>
#include <unistd.h>

using namespace Eco::System;

namespace {

/// Returns whether `needle` occurs in `hay`.
bool contains(const std::string& hay, const std::string& needle) {
    return hay.find(needle) != std::string::npos;
}

// ---------------------------------------------------------------------------
// Scenarios, run in a child process
// ---------------------------------------------------------------------------

#if ECO_TEST_HOOKS
// The state of the fault hook and of the resume closure. Eco thread only, which is the scenario's main thread.

/// The site at which `throwAtSite` throws.
RunFaultSite g_faultSite = RunFaultSite::BeforeJobWatch;
/// How many times `throwAtSite` has thrown since the current start began.
int g_faultHits = 0;
/// The run fault hook: counts a hit and throws `std::bad_alloc` if `site` is `g_faultSite`, and otherwise does nothing.
void throwAtSite(RunFaultSite site) {
    if (site != g_faultSite) return;
    ++g_faultHits;
    throw std::bad_alloc();
}

/// How many times `recordRunResume` has been called since the current run began.
int g_resumeCalls = 0;
/// Whether the Task last given to `recordRunResume` in the current run was a failed one; false before the first call.
bool g_resumeFailed = false;
/// The code of the resume closure given to a run: records the call and whether the Task `args[0]` is a failed one, and
/// returns `()`.
void* recordRunResume(void* args[]) {
    HPointer task = dec(args[0]);
    auto* t = static_cast<Elm::Task*>(Allocator::instance().resolve(task));
    ++g_resumeCalls;
    g_resumeFailed = t->ctor == Elm::alloc::Task_Fail;
    return reinterpret_cast<void*>(enc(alloc::unit()));
}

/// Builds the `captured` argument of `childProcessRunBody` for `sh -c "sleep 1"` with a runDuration of `runMs`
/// milliseconds:
/// `( ( "sh", [ "-c", "sleep 1" ] ), ( ( NoShell, "" ), ( True, "" ) ), ( ( Inherit, [] ), ( 0, runMs ) ) )`.
///
/// It runs `sh` directly, in this process's working directory and with its environment, and sets no output limit. The
/// result is not rooted.
HPointer runCaptured(int64_t runMs) {
    HPointer a = alloc::listNil(), b = alloc::listNil(), c = alloc::listNil(), d = alloc::listNil();
    Elm::StackRootGuard g(&a, &b, &c, &d);
    // prog = ( "sh", [ "-c", "sleep 1" ] )
    a = alloc::allocStringFromUTF8("sleep 1");
    a = alloc::cons(alloc::boxed(a), alloc::listNil(), true);
    b = alloc::allocStringFromUTF8("-c");
    a = alloc::cons(alloc::boxed(b), a, true);
    b = alloc::allocStringFromUTF8("sh");
    a = alloc::tuple2(alloc::boxed(b), alloc::boxed(a), 0);              // a = prog
    // opts = ( ( NoShell, "" ), ( True, "" ) )
    b = alloc::tuple2(alloc::unboxedInt(kShellNone), alloc::boxed(alloc::emptyString()), 0x1);
    c = alloc::tuple2(alloc::boxed(alloc::elmTrue()), alloc::boxed(alloc::emptyString()), 0);
    b = alloc::tuple2(alloc::boxed(b), alloc::boxed(c), 0);              // b = opts
    // envLim = ( ( Inherit, [] ), ( maxBytes 0, runMs ) )
    c = alloc::tuple2(alloc::unboxedInt(kEnvInherit), alloc::boxed(alloc::listNil()), 0x1);
    d = alloc::tuple2(alloc::unboxedInt(0), alloc::unboxedInt(runMs), 0x5);
    c = alloc::tuple2(alloc::boxed(c), alloc::boxed(d), 0);              // c = envLim
    return alloc::tuple3(alloc::boxed(a), alloc::boxed(b), alloc::boxed(c), 0);
}

/// Starts one run that the hook interrupts at `site`, and prints the line
/// "PROC-06 <name> fired=.. resumeFailed=.. jobs=a->b holds=a->b".
///
/// `fired` is how many times the hook threw. `resumeFailed` is 1 if the resume closure was called exactly once, with a
/// failed Task, and otherwise 0. `jobs` and `holds` are the numbers of jobs and of live holds before and after.
void faultOneRun(RunFaultSite site, const char* name) {
    auto& s = Scheduler::instance();
    g_faultSite = site;
    g_faultHits = 0;
    g_resumeCalls = 0;
    g_resumeFailed = false;
    const size_t jobsBefore = childJobs().size();
    const int holdsBefore = s.pendingAsync();
    {
        HPointer captured = alloc::listNil(), resume = alloc::listNil();
        Elm::StackRootGuard g(&captured, &resume);
        captured = runCaptured(/*runMs=*/500);   // Positive, so that a timer is armed before BeforeWaitSubmit.
        resume = alloc::allocClosureK(&recordRunResume, 1, PK_Boxed);
        RunFaultHook prev = setRunFaultHookForTest(&throwAtSite);
        (void)childProcessRunBody(captured, resume);
        setRunFaultHookForTest(prev);
    }
    const size_t jobsAfter = childJobs().size();
    const int holdsAfter = s.pendingAsync();
    std::printf("PROC-06 %s fired=%d resumeFailed=%d jobs=%zu->%zu holds=%d->%d\n", name, g_faultHits,
                (g_resumeCalls == 1 && g_resumeFailed) ? 1 : 0, jobsBefore, jobsAfter, holdsBefore, holdsAfter);
}

/// Returns `()`. It stands in for the onInit and onExit functions of a `Spawn` command, which are not called when the
/// hook interrupts the spawn.
void* unitTagger(void*[]) { return reinterpret_cast<void*>(enc(alloc::unit())); }

/// Builds a `Spawn` command, in the shape ChildProcessManager.hpp gives, for `sh -c "sleep 1"` with the connection kind
/// `conn` (a `CONN_*` value) and a runDuration of `runMs` milliseconds. The result is not rooted.
HPointer spawnCommand(int64_t conn, int64_t runMs) {
    HPointer a = alloc::listNil(), b = alloc::listNil(), c = alloc::listNil(), d = alloc::listNil();
    Elm::StackRootGuard g(&a, &b, &c, &d);
    a = alloc::allocStringFromUTF8("sleep 1");
    a = alloc::cons(alloc::boxed(a), alloc::listNil(), true);
    b = alloc::allocStringFromUTF8("-c");
    a = alloc::cons(alloc::boxed(b), a, true);
    b = alloc::allocStringFromUTF8("sh");
    a = alloc::tuple2(alloc::boxed(b), alloc::boxed(a), 0);              // a = prog
    b = alloc::tuple2(alloc::unboxedInt(kShellNone), alloc::boxed(alloc::emptyString()), 0x1);
    c = alloc::tuple2(alloc::boxed(alloc::elmTrue()), alloc::boxed(alloc::emptyString()), 0);
    b = alloc::tuple2(alloc::boxed(b), alloc::boxed(c), 0);              // b = opts
    c = alloc::tuple2(alloc::unboxedInt(kEnvInherit), alloc::boxed(alloc::listNil()), 0x1);
    c = alloc::tuple3(alloc::boxed(c), alloc::unboxedInt(runMs), alloc::unboxedInt(conn),
                      ChildProcessManager::SPEC_TRIPLE_MASK);           // c = ( env, runMs, conn )
    a = alloc::tuple3(alloc::boxed(a), alloc::boxed(b), alloc::boxed(c), 0);   // a = spec
    b = alloc::allocClosure(&unitTagger, 1);
    c = alloc::allocClosure(&unitTagger, 1);
    std::vector<Unboxable> fields{alloc::boxed(a), alloc::boxed(b), alloc::boxed(c)};
    return alloc::custom(ChildProcessManager::CTOR_SPAWN, fields, 0);
}

/// Returns the number of open fds of this process, or -1 if `/proc/self/fd` cannot be opened.
int openFdCount() {
    DIR* d = ::opendir("/proc/self/fd");
    if (!d) return -1;
    int n = 0;
    while (::readdir(d)) ++n;
    ::closedir(d);
    return n - 3;   // ".", ".." and the directory's own fd
}

/// Gives the `ChildProcess` manager one `Spawn` command with connection kind `conn`, which the hook interrupts at
/// `BeforeWaitSubmit`, and prints the line
/// "PROC-06 spawn-<name> fired=.. threw=.. unreaped=.. jobs=a->b holds=a->b fds=a->b".
///
/// `fired` is how many times the hook threw. `threw` is 1 if `std::bad_alloc` came out of `onEffects`. `unreaped` is 1
/// if this process still had a child afterwards, running or ended. The last three are the numbers of jobs, live holds
/// and open fds before and after; the fds get about 2 s to return to their first number. Any child left is waited for
/// before returning. Prints no line if the manager is not registered.
void faultOneSpawn(int64_t conn, const char* name) {
    auto& s = Scheduler::instance();
    const auto* info = PlatformRuntime::instance().findManagerForTest("ChildProcess");
    CHECK_MSG(info != nullptr, "no ChildProcess manager");
    if (!info) return;
    g_faultSite = RunFaultSite::BeforeWaitSubmit;
    g_faultHits = 0;
    const size_t jobsBefore = childJobs().size();
    const int holdsBefore = s.pendingAsync();
    const int fdsBefore = openFdCount();
    bool threw = false;
    {
        HPointer cmds = alloc::listNil();
        Elm::StackRootGuard g(&cmds);
        cmds = spawnCommand(conn, /*runMs=*/500);   // Positive, so that a timer is armed before the fault.
        cmds = alloc::cons(alloc::boxed(cmds), alloc::listNil(), true);
        RunFaultHook prev = setRunFaultHookForTest(&throwAtSite);
        try {
            (void)Scheduler::callClosure4(dec(info->onEffects), alloc::unit(), cmds, alloc::listNil(),
                                          alloc::unit());
        } catch (const std::bad_alloc&) {
            threw = true;
        }
        setRunFaultHookForTest(prev);
    }
    int st = 0;
    const bool unreaped = ::waitpid(-1, &st, WNOHANG) >= 0;   // 0: one is running. Its pid: it had ended.
    // A discarded stream's channel closes its fd on its own thread, so the count may take a moment to settle.
    for (int i = 0; i < 200 && openFdCount() != fdsBefore; i++) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    std::printf("PROC-06 spawn-%s fired=%d threw=%d unreaped=%d jobs=%zu->%zu holds=%d->%d fds=%d->%d\n", name,
                g_faultHits, threw ? 1 : 0, unreaped ? 1 : 0, jobsBefore, childJobs().size(), holdsBefore,
                s.pendingAsync(), fdsBefore, openFdCount());
    if (unreaped) {   // Leave no child for the next spawn to count. `sleep 1` ends by itself.
        while (::waitpid(-1, &st, 0) > 0) {}
    }
}

/// The scenario "child-process/spawn-fault": registers the `ChildProcess` manager and interrupts an Integrated and then
/// an External spawn. Returns 0; the printed lines carry the result.
int scenarioSpawnFault() {
    initCoreRuntime();
    (void)Eco_System_registerManager_ChildProcess();
    faultOneSpawn(ChildProcessManager::CONN_INTEGRATED, "integrated");
    faultOneSpawn(ChildProcessManager::CONN_EXTERNAL, "external");
    std::fflush(stdout);
    return 0;
}

/// The scenario "child-process/run-fault-after-park": interrupts one run at each `RunFaultSite`. Returns 0; the printed
/// lines carry the result.
int scenarioRunFaultAfterPark() {
    initCoreRuntime();
    faultOneRun(RunFaultSite::BeforeJobWatch, "BeforeJobWatch");
    faultOneRun(RunFaultSite::BeforeWaitSubmit, "BeforeWaitSubmit");
    std::fflush(stdout);
    return 0;
}
#endif

// ---------------------------------------------------------------------------
// Tests, run in the parent process
// ---------------------------------------------------------------------------

/// Checks, for a run interrupted at each `RunFaultSite`, that the hook threw once, that the run's Task failed once, and
/// that the numbers of jobs and live holds did not change. Fails if the test hooks are not compiled in.
void testRunFaultAfterPark() {
    std::printf("child-process/run-exception-after-park-leaks-no-job-or-hold\n");
#if !ECO_TEST_HOOKS
    CHECK_MSG(false, "PROC-06 needs ECO_TEST_HOOKS (the run fault hook)");
#else
    auto r = ChildScenario::runChildScenario("child-process/run-fault-after-park", {}, 30000);
    CHECK_MSG(r.ok(), r.describe() + "; stderr: " + r.err);
    if (!r.ok()) return;
    bool defect = false;
    for (const char* site : {"BeforeJobWatch", "BeforeWaitSubmit"}) {
        const std::string tag = std::string("PROC-06 ") + site + " ";
        const size_t at = r.out.find(tag);
        CHECK_MSG(at != std::string::npos, std::string("no line for ") + site + "; stdout: " + r.out);
        if (at == std::string::npos) return;
        const std::string line = r.out.substr(at, r.out.find('\n', at) - at);
        CHECK_MSG(contains(line, "fired=1 ") && contains(line, "resumeFailed=1 "), line);
        int j0 = 0, j1 = 0, h0 = 0, h1 = 0;
        const char* p = std::strstr(line.c_str(), "jobs=");
        CHECK_MSG(p && std::sscanf(p, "jobs=%d->%d holds=%d->%d", &j0, &j1, &h0, &h1) == 4, line);
        if (j1 != j0 || h1 != h0) defect = true;
    }
    std::string how = r.out;
    while (!how.empty() && how.back() == '\n') how.pop_back();
    for (auto& ch : how) if (ch == '\n') ch = ';';
    CHECK_MSG(!defect, "PROC-06 " + how + " (a job / hold left behind = leaked)");
#endif
}

/// Checks, for an Integrated and an External spawn interrupted at `BeforeWaitSubmit`, that the hook threw once, that
/// the exception came out of `onEffects`, that no child was left running or unreaped, and that the numbers of jobs,
/// live holds and open fds did not change. Fails if the test hooks are not compiled in.
void testSpawnFault() {
    std::printf("child-process/spawn-exception-after-the-hold-leaks-nothing\n");
#if !ECO_TEST_HOOKS
    CHECK_MSG(false, "PROC-06 needs ECO_TEST_HOOKS (the run fault hook)");
#else
    auto r = ChildScenario::runChildScenario("child-process/spawn-fault", {}, 30000);
    CHECK_MSG(r.ok(), r.describe() + "; stderr: " + r.err);
    if (!r.ok()) return;
    for (const char* name : {"integrated", "external"}) {
        const std::string tag = std::string("PROC-06 spawn-") + name + " ";
        const size_t at = r.out.find(tag);
        CHECK_MSG(at != std::string::npos, std::string("no line for ") + name + "; stdout: " + r.out);
        if (at == std::string::npos) return;
        const std::string line = r.out.substr(at, r.out.find('\n', at) - at);
        CHECK_MSG(contains(line, "fired=1 ") && contains(line, "threw=1 "), line);
        int j0 = 0, j1 = 0, h0 = 0, h1 = 0, f0 = 0, f1 = 0;
        const char* p = std::strstr(line.c_str(), "jobs=");
        CHECK_MSG(p && std::sscanf(p, "jobs=%d->%d holds=%d->%d fds=%d->%d", &j0, &j1, &h0, &h1, &f0, &f1) == 6,
                  line);
        CHECK_MSG(contains(line, "unreaped=0 ") && j1 == j0 && h1 == h0 && f1 == f0,
                  line + " (a child, job, hold or fd left behind = leaked)");
    }
#endif
}

}  // namespace

void runChildProcessTests() {
    testRunFaultAfterPark();
    testSpawnFault();
}

void registerChildProcessScenarios() {
#if ECO_TEST_HOOKS
    ChildScenario::add("child-process/run-fault-after-park", scenarioRunFaultAfterPark);
    ChildScenario::add("child-process/spawn-fault", scenarioSpawnFault);
#endif
}
