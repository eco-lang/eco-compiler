// The runtime lets a host set one function to run before the process exits, the before-exit hook. If it ran twice, or
// if a second thread's exit went on while it was still running, work that must finish before the exit could be repeated
// or cut short. These tests check `eco_set_before_exit_hook` and `eco_run_before_exit_hook` for that.
//
// A process has one run of the hook, and the first call of `eco_run_before_exit_hook` uses it up. So each case runs in
// a forked child, which starts with the run unused as long as nothing in the test process has called that function. The
// hooks record what happened in global counters and flags, and the child's exit status reports the result.
//
// - `testNoHook`: a call of `eco_run_before_exit_hook` with no hook set uses up the one run, so a hook set afterwards
//   is not called.
// - `testRunsOnce`: setting a hook does not call it, the first call of `eco_run_before_exit_hook` does, and two more
//   calls do not.
// - `testCleared`: a hook that was set and then cleared is not called.
// - `testConcurrentCallerWaits`: a call from a second thread returns only after the hook has finished, a call from
//   inside the hook returns, and the hook runs once.
//
// Among what is not tested: the hook's place in a real exit, before the flushes and `atexit` handlers, because no case
// calls an exit function; and replacing one hook with another. `test/codegen/jit_spec_system_exit.mlir` does end a
// program through `eco_terminate_process`, but checks only its exit status and output.
//
// On Windows there is no `fork`, and no case is registered.

#include "JitTests.hpp"

#include "../ForkedChild.hpp"
#include "../allocator/TestHelpers.hpp"
#include "../../runtime/src/allocator/RuntimeExports.h"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <string>
#include <thread>

namespace {

/// How many times `countingHook` has run in this process.
std::atomic<int> gHookCalls{0};
/// A hook that only counts its calls.
void countingHook() { ++gHookCalls; }

#if !defined(_WIN32)   // forks a child (ForkedChild.hpp): POSIX only
/// Runs `scenario` in a forked child, and fails the test with the child's wait status and stderr if the child ends in
/// any way other than by exiting with 0. There is no time limit: a child that hangs hangs the test.
void inChild(const std::function<int()> &scenario) {
    ForkedChild::ChildResult r = ForkedChild::runInChild(scenario);
    if (!WIFEXITED(r.status) || WEXITSTATUS(r.status) != 0)
        TEST_FAIL("child failed (status " + std::to_string(r.status) + "): " + r.stderrText);
}
#endif

/// Makes the enclosing function return 1, after printing the condition and line to stderr, if `cond` is false. It is a
/// macro so that it can return from the scenario and print the condition's text.
#define HOOK_CHECK(cond)                                                                       \
    do {                                                                                       \
        if (!(cond)) {                                                                         \
            std::fprintf(stderr, "check failed: %s (line %d)\n", #cond, __LINE__);            \
            return 1;                                                                          \
        }                                                                                      \
    } while (0)

#if !defined(_WIN32)   // forks a child (ForkedChild.hpp): POSIX only
/// Checks that `eco_run_before_exit_hook` uses up the one run even with no hook set: the next call does not call a hook
/// set in between.
void testNoHook() {
    inChild([] {
        eco_run_before_exit_hook();
        eco_set_before_exit_hook(&countingHook);
        eco_run_before_exit_hook();
        HOOK_CHECK(gHookCalls == 0);
        return 0;
    });
}
#endif

#if !defined(_WIN32)   // forks a child (ForkedChild.hpp): POSIX only
/// Checks that setting a hook does not call it, that the first `eco_run_before_exit_hook` calls it once, and that two
/// more do not call it.
void testRunsOnce() {
    inChild([] {
        eco_set_before_exit_hook(&countingHook);
        HOOK_CHECK(gHookCalls == 0);
        eco_run_before_exit_hook();
        HOOK_CHECK(gHookCalls == 1);
        eco_run_before_exit_hook();
        eco_run_before_exit_hook();
        HOOK_CHECK(gHookCalls == 1);
        return 0;
    });
}
#endif

#if !defined(_WIN32)   // forks a child (ForkedChild.hpp): POSIX only
/// Checks that a hook cleared before `eco_run_before_exit_hook` is first called is not called.
void testCleared() {
    inChild([] {
        eco_set_before_exit_hook(&countingHook);
        eco_set_before_exit_hook(nullptr);
        eco_run_before_exit_hook();
        HOOK_CHECK(gHookCalls == 0);
        return 0;
    });
}
#endif

/// Whether `slowHook` has started, and whether it has got to its end.
std::atomic<bool> gSlowBegun{false}, gSlowDone{false};
/// How many times the nested call in `slowHook` has returned.
std::atomic<int> gNestedReturned{0};
/// A hook that calls `eco_run_before_exit_hook` from inside itself, then sleeps so that another thread has time to call
/// it while the hook still runs.
void slowHook() {
    gSlowBegun = true;
    eco_run_before_exit_hook();
    ++gNestedReturned;
    std::this_thread::sleep_for(std::chrono::milliseconds(200));
    gSlowDone = true;
}

#if !defined(_WIN32)   // forks a child (ForkedChild.hpp): POSIX only
/// Checks that a call made while another thread runs the hook returns only after the hook has finished, that the call
/// from inside the hook returns, and that the hook runs once.
///
/// The second call is made once the hook has begun, and the hook's sleep gives this thread time to make it while the
/// hook runs. If this thread is delayed for longer than the sleep, the case still passes, but has not tested the wait.
/// If the nested call waited for the hook instead of returning, the child would hang.
void testConcurrentCallerWaits() {
    inChild([] {
        eco_set_before_exit_hook(&slowHook);
        std::thread first([] { eco_run_before_exit_hook(); });
        while (!gSlowBegun) std::this_thread::yield();
        eco_run_before_exit_hook();
        HOOK_CHECK(gSlowDone.load());
        first.join();
        HOOK_CHECK(gNestedReturned == 1);
        return 0;
    });
}
#endif

}  // namespace

void registerBeforeExitHookTests(Testing::TestSuite& suite) {
#if !defined(_WIN32)   // forks a child (ForkedChild.hpp): POSIX only
    suite.add(Testing::TestCase("BeforeExitHook: no hook, nothing runs", testNoHook));
    suite.add(Testing::TestCase("BeforeExitHook: the hook runs once", testRunsOnce));
    suite.add(Testing::TestCase("BeforeExitHook: a cleared hook does not run", testCleared));
    suite.add(Testing::TestCase("BeforeExitHook: a concurrent caller waits for the hook",
                                testConcurrentCallerWaits));
#endif
}
