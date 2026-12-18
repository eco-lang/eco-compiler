// The runtime's before-exit hook (plans/eco-run-jit-06-speculative-lowering.md, step 1):
// `eco_set_before_exit_hook` and `eco_run_before_exit_hook`. The hook runs at most once per
// process (a concurrent caller waits for it), so each case runs in a forked child
// (ForkedChild.hpp); no case calls an exit function (the exit order is covered by
// test/codegen/jit_spec_system_exit.mlir). See JitTests.hpp.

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

std::atomic<int> gHookCalls{0};
void countingHook() { ++gHookCalls; }

// Runs `scenario` in a forked child and fails with its stderr when it does not exit 0.
#if !defined(_WIN32)   // forks a child (ForkedChild.hpp): POSIX only
void inChild(const std::function<int()> &scenario) {
    ForkedChild::ChildResult r = ForkedChild::runInChild(scenario);
    if (!WIFEXITED(r.status) || WEXITSTATUS(r.status) != 0)
        TEST_FAIL("child failed (status " + std::to_string(r.status) + "): " + r.stderrText);
}
#endif

#define HOOK_CHECK(cond)                                                                       \
    do {                                                                                       \
        if (!(cond)) {                                                                         \
            std::fprintf(stderr, "check failed: %s (line %d)\n", #cond, __LINE__);            \
            return 1;                                                                          \
        }                                                                                      \
    } while (0)

// With no hook set, running the hook does nothing (and a hook set afterwards never runs: the one
// run is spent).
#if !defined(_WIN32)   // forks a child (ForkedChild.hpp): POSIX only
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

// A counting hook runs once on the first call; later calls do nothing.
#if !defined(_WIN32)   // forks a child (ForkedChild.hpp): POSIX only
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

// A cleared hook is not called.
#if !defined(_WIN32)   // forks a child (ForkedChild.hpp): POSIX only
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

std::atomic<bool> gSlowBegun{false}, gSlowDone{false};
std::atomic<int> gNestedReturned{0};
void slowHook() {
    gSlowBegun = true;
    eco_run_before_exit_hook();   // a nested call on the hook's own thread returns at once
    ++gNestedReturned;
    std::this_thread::sleep_for(std::chrono::milliseconds(200));
    gSlowDone = true;
}

// A second thread that exits while the hook runs on the first waits for it to finish before it
// goes on (06 review S9); the hook still runs once, and a nested call from the hook returns.
#if !defined(_WIN32)   // forks a child (ForkedChild.hpp): POSIX only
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
