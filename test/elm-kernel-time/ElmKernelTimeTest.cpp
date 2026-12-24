// If elm-kernel's time effect manager uses the address an Elm value had before a garbage collection moved it, the fault
// can go unnoticed in an Elm program, because a collection need not fall at an allocation that exposes it. Two tests in
// this binary, `elm-kernel-time-test`, each force a collection at one such allocation, from C++. This file holds the
// binary's `main`, the default runtime set-up, and a test of the harness.
//
// The tests of the time effect manager itself are in TimeKernelTest.cpp. They run as child scenarios: named functions
// that this same executable, started again as `--child <scenario>`, runs in a process of their own (ChildScenario.hpp).
// A failed check is counted and printed, and the run goes on (CoreCheck.hpp).
//
// What the test in this file establishes:
//
//   * `testHarness`: a scenario started in a child process receives an environment variable set for it, its standard
//     output is captured, and it exits with status 0.
//
// Among what is not tested here: how a child that crashes, times out or exits with another status is reported.
//
// Build: cmake --build <dir> --target elm-kernel-time-test
// Run:   <dir>/elm-kernel/elm-kernel-time-test                      all tests; exits 1 if a check failed, else 0
//        <dir>/elm-kernel/elm-kernel-time-test --child <scenario>   one scenario, with its result as the exit status
//        <dir>/elm-kernel/elm-kernel-time-test --list-scenarios     the names of the scenarios
//
// The target does not exist on Windows, or in a build without the native backend.

#include "TimeKernelTest.hpp"

#include "allocator/Allocator.hpp"
#include "KernelExports.h"
#include "platform/Scheduler.hpp"

#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <string>
#include "allocator/BoxPolicy.hpp"

#if ECO_FORBID_PRIMITIVE_BOXES
/// The value `true`, there only so that its initializer runs before `main` and lets this process make primitive boxes,
/// heap objects that hold one Int, Float or Char. Otherwise the runtime functions that box a raw value of these types
/// abort, as BoxPolicy.hpp describes.
static const bool g_unitTestPermitsBoxes = (eco_primitive_boxes_permitted = true);
#endif

using namespace Elm;
using Elm::Platform::Scheduler;

void initTimeRuntime() {
    auto& a = Allocator::instance();
    a.initialize();
    a.initThread();
    (void)Scheduler::instance();
}

namespace {

/// Sets up the runtime, prints the value of the environment variable `ECO_TIME_SELFTEST_VALUE`, or "(unset)", and
/// returns 0. `testHarness` runs it as the scenario "selftest/time".
int scenarioSelfTest() {
    initTimeRuntime();
    const char* v = std::getenv("ECO_TIME_SELFTEST_VALUE");
    std::printf("time selftest %s\n", v ? v : "(unset)");
    return 0;
}

/// Checks that the scenario "selftest/time", run in a child process, exits with status 0 and prints the value of the
/// environment variable set for it.
void testHarness() {
    std::printf("testHarness\n");
    // Taking the two addresses makes the build fail if either function is not linked. The check on them cannot fail.
    void (*volatile reg)() = &eco_register_time_effect_manager;
    HPtr (*volatile leaf)(HPtr, HPtr) = &Elm_Kernel_Platform_leaf;
    CHECK(reg != nullptr && leaf != nullptr);
    auto r = ChildScenario::runChildScenario("selftest/time", {{"ECO_TIME_SELFTEST_VALUE", "7"}});
    CHECK(r.ok());
    CHECK(r.out.find("time selftest 7") != std::string::npos);
}

}  // namespace

/// Runs every test and returns 0 if all checks passed, or 1 if one failed. With `--child <scenario>` or
/// `--list-scenarios` it does what `ChildScenario::dispatch` describes and does not return. Any other argument prints
/// the usage and returns 2.
int main(int argc, char** argv) {
    ChildScenario::add("selftest/time", scenarioSelfTest);
    registerTimeKernelScenarios();
    ChildScenario::dispatch(argc, argv);
    if (argc > 1) {
        std::printf("usage: %s | %s --child <scenario> | %s --list-scenarios\n", argv[0], argv[0], argv[0]);
        return 2;
    }

    initTimeRuntime();
    testHarness();
    std::printf("== time\n");
    runTimeKernelTests();

    std::printf("\n%d checks, %d failures\n", CoreTest::g_checks.load(), CoreTest::g_failures.load());
    std::printf(CoreTest::g_failures == 0 ? "ALL PASSED\n" : "FAILED\n");
    return CoreTest::g_failures == 0 ? 0 : 1;
}
