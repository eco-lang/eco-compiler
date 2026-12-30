// Many tests of tiering rely on switches that only test hosts read, and on a check that tier-1 code was really used. If
// a switch were ignored, or the check always passed, some of those tests could go on passing without testing what they
// are meant to. This file tests the switches and the check themselves.
//
// Tiering means that the JIT compiles the busy units of a running program again at a higher level, tier 1. A test host
// is a program that runs Elm code through the JIT and is compiled with `ECO_RUN_TIER_TESTING`, as this file is. Two
// functions of `EcoTierTesting.h` are tested here: `applyTierTestEnvironment` turns the `ECO_RUN_TIER_TEST_*` variables
// into fields of `LoadOptions`, and `tierTestCheck` judges the process's `TierTestSnapshot`, the record of what tiering
// came to in a run. That header defines forced mode, sync mode and the drain, and lists the values of each variable.
//
// The tests load no program. They set variables, or fill in a snapshot by hand, and look at what the functions return.
// The environment and the snapshot belong to the whole process, so each test runs in a forked child.
//
// What the tests establish:
// - `JitTier/TestEnvSelect`: some values of `SELECT`, `SYNC`, `DRAIN`, `HOLD`, `DETECT`, `HOT_CALLS`, `COUNT_SCAN_MS`,
//   `SWAP`, `LOOP_AFTER`, `PROFILE`, `PROFILE_MIN` and `FALLBACK` that are accepted, with fields that they set, some
//   that are refused, with all or the start of the message, and which settings need forced mode, sync mode or a
//   counting detector.
// - `JitTier/TestCheckFails`: which hand-made snapshots `tierTestCheck` fails, and with what message, which it passes,
//   and when it reports a run as exempt.
// - `JitTier/ProductProfileSwitch`: how `resolveProductTierProfile` reads `ECO_RUN_TIER_PROFILE`, a switch that is not
//   only for test hosts, and that `ECO_RUN_TIER_TEST_PROFILE=off` replaces a profile that was already set.
//
// Among what is not tested:
// - whether the engine obeys the options that are set;
// - the values of `HOLD` other than `lower` and `lower-no-finish`;
// - the variables `CACHE_SETTLE`, `MANIFEST_VERIFY`, `MODULE_LOAD`, `RUNPROF`, `RUNPROF_FLUSH`, `RUNPROF_TRUST`,
//   `STARTUP` and `SWAP_LOG`;
// - what `tierTestCheck` asks of a run in the swap modes `only` and `lazy-only`, or under a selection of units;
// - `installTierExitChecker`.
//
// On Windows no test is registered.

#include "JitTests.hpp"

#include "../ForkedChild.hpp"
#include "../allocator/TestHelpers.hpp"
#include "../../runtime/src/jit/EcoTierTesting.h"

#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <string>

#if !defined(_WIN32)
#include <sys/wait.h>
#include <unistd.h>
#endif

namespace {

/// Ends the enclosing function with the result 1 if `cond` is false, after writing the condition's text and line to
/// stderr.
///
/// It is a macro because it returns from the function that uses it, which must return an `int`. In a scenario given to
/// `inChild`, that result is the child's exit status, so the test fails.
#define CHILD_CHECK(cond)                                                                      \
    do {                                                                                       \
        if (!(cond)) {                                                                         \
            std::fprintf(stderr, "check failed: %s (line %d)\n", #cond, __LINE__);            \
            return 1;                                                                          \
        }                                                                                      \
    } while (0)

#if !defined(_WIN32)

using eco::jit::LoadOptions;
using eco::jit::TierSelection;
using eco::jit::TierTestEnvironment;
using eco::jit::TierTestSnapshot;

/// Runs `scenario` in a forked child, and fails the test unless the child exits normally with status 0. The message
/// holds the child's wait status and what it wrote to stderr.
void inChild(const std::function<int()> &scenario) {
    ForkedChild::ChildResult r = ForkedChild::runInChild(scenario);
    if (!WIFEXITED(r.status) || WEXITSTATUS(r.status) != 0)
        TEST_FAIL("child failed (status " + std::to_string(r.status) + "): " + r.stderrText);
}

/// Unsets `ECO_RUN_TIER`, `ECO_RUN_TIER_HOT_MS`, `ECO_RUN_TIER_TEST_SWAP_LOG` and the twelve test variables that
/// `testEnvSelect` sets.
///
/// `ECO_RUN_TIER_PROFILE` is not among them. Nor are the other test variables that `applyTierTestEnvironment` reads,
/// such as `ECO_RUN_TIER_TEST_CACHE_SETTLE` and `ECO_RUN_TIER_TEST_RUNPROF`, so the tests see those as they were
/// inherited.
void clearEnvironment() {
    for (const char *v : {"ECO_RUN_TIER", "ECO_RUN_TIER_HOT_MS", "ECO_RUN_TIER_TEST_SELECT",
                          "ECO_RUN_TIER_TEST_SYNC", "ECO_RUN_TIER_TEST_DRAIN", "ECO_RUN_TIER_TEST_HOLD",
                          "ECO_RUN_TIER_TEST_DETECT", "ECO_RUN_TIER_TEST_HOT_CALLS",
                          "ECO_RUN_TIER_TEST_COUNT_SCAN_MS", "ECO_RUN_TIER_TEST_SWAP",
                          "ECO_RUN_TIER_TEST_SWAP_LOG", "ECO_RUN_TIER_TEST_LOOP_AFTER",
                          "ECO_RUN_TIER_TEST_PROFILE", "ECO_RUN_TIER_TEST_PROFILE_MIN",
                          "ECO_RUN_TIER_TEST_FALLBACK"})
        unsetenv(v);
}

/// Checks what `applyTierTestEnvironment` makes of twelve of the test variables, not only of `SELECT`.
///
/// For each it checks some accepted values by fields they set, and some refused values by the message. Some messages
/// are compared whole and others only up to the word "expected". It also checks that a selection and sync mode are
/// refused without forced mode, that the swap modes `only` and `lazy-only` are refused without sync mode, and that
/// `lazy-only` is refused with the sampling detector.
void testEnvSelect() {
    inChild([] {
        clearEnvironment();
        std::string error;
        TierTestEnvironment env;
        {   // no variable set
            LoadOptions o;
            CHILD_CHECK(eco::jit::applyTierTestEnvironment(o, error, &env) && error.empty());
            CHILD_CHECK(!env.any && !o.tierSync && !o.tierHoldLower && o.tierDrainLimit.count() == 0);
            CHILD_CHECK(o.tierSelect.kind == TierSelection::Kind::All);
        }
        setenv("ECO_RUN_TIER_TEST_SELECT", "half", 1);
        {   // without forced mode
            LoadOptions o;
            CHILD_CHECK(!eco::jit::applyTierTestEnvironment(o, error));
            CHILD_CHECK(error == "ECO_RUN_TIER_TEST_SELECT needs forced mode (ECO_RUN_TIER_HOT_MS=0)");
        }
        {   // forced by the option
            LoadOptions o;
            o.tierHotNs = 0;
            CHILD_CHECK(eco::jit::applyTierTestEnvironment(o, error, &env));
            CHILD_CHECK(env.any && o.tierSelect.kind == TierSelection::Kind::Half);
        }
        setenv("ECO_RUN_TIER_HOT_MS", "0", 1);   // forced by the environment until `clearEnvironment` is called
        {
            char path[] = "/tmp/eco-tier-select-XXXXXX";
            const int fd = mkstemp(path);
            CHILD_CHECK(fd >= 0);
            close(fd);
            { std::ofstream(path) << "eco_main\n\nElm_List_map \r\nlast"; }
            setenv("ECO_RUN_TIER_TEST_SELECT", (std::string("list:") + path).c_str(), 1);
            LoadOptions o;
            CHILD_CHECK(eco::jit::applyTierTestEnvironment(o, error));
            CHILD_CHECK(o.tierSelect.kind == TierSelection::Kind::Heads);
            CHILD_CHECK(o.tierSelect.heads == (std::vector<std::string>{"eco_main", "Elm_List_map", "last"}));
            std::remove(path);
            CHILD_CHECK(!eco::jit::applyTierTestEnvironment(o, error));
            CHILD_CHECK(error == std::string("ECO_RUN_TIER_TEST_SELECT: cannot read ") + path);
        }
        setenv("ECO_RUN_TIER_TEST_SELECT", "third", 1);
        {
            LoadOptions o;
            CHILD_CHECK(!eco::jit::applyTierTestEnvironment(o, error));
            CHILD_CHECK(error == "ECO_RUN_TIER_TEST_SELECT: expected half or list:<file>, got 'third'");
        }
        unsetenv("ECO_RUN_TIER_TEST_SELECT");
        setenv("ECO_RUN_TIER_TEST_SYNC", "1", 1);
        setenv("ECO_RUN_TIER_TEST_DRAIN", "1", 1);
        setenv("ECO_RUN_TIER_TEST_HOLD", "lower", 1);
        {
            LoadOptions o;
            CHILD_CHECK(eco::jit::applyTierTestEnvironment(o, error, &env));
            CHILD_CHECK(o.tierSync && env.sync && env.drain && env.hold && !env.skipFinish);
            CHILD_CHECK(o.tierHoldLower && o.tierDrainLimit == eco::jit::kTierTestDrainLimit);
        }
        setenv("ECO_RUN_TIER_TEST_HOLD", "lower-no-finish", 1);
        {
            LoadOptions o;
            CHILD_CHECK(eco::jit::applyTierTestEnvironment(o, error, &env) && env.skipFinish);
        }
        for (const char *v : {"ECO_RUN_TIER_TEST_SYNC", "ECO_RUN_TIER_TEST_DRAIN", "ECO_RUN_TIER_TEST_HOLD"}) {
            clearEnvironment();
            setenv("ECO_RUN_TIER_HOT_MS", "0", 1);
            setenv(v, "yes", 1);
            LoadOptions o;
            CHILD_CHECK(!eco::jit::applyTierTestEnvironment(o, error));
            CHILD_CHECK(error.rfind(std::string(v) + ": expected ", 0) == 0);
        }
        // How hot units are found. Neither forced nor sync mode is on here, and none of these variables needs it.
        clearEnvironment();
        {
            LoadOptions o;
            CHILD_CHECK(eco::jit::applyTierTestEnvironment(o, error, &env) && !env.any);
            CHILD_CHECK(o.tierDetect == eco::jit::kDefaultTierDetect && o.tierHotCalls == 0 &&
                        o.tierCountScanNs == 0);
        }
        for (const auto &[text, want] :
             {std::pair<const char *, eco::jit::TierDetect>{"sample", eco::jit::TierDetect::Sample},
              {"count", eco::jit::TierDetect::Count},
              {"count-loops", eco::jit::TierDetect::CountLoops},
              {"both", eco::jit::TierDetect::Both},
              {"both-loops", eco::jit::TierDetect::BothLoops}}) {
            setenv("ECO_RUN_TIER_TEST_DETECT", text, 1);
            LoadOptions o;
            CHILD_CHECK(eco::jit::applyTierTestEnvironment(o, error, &env) && env.any);
            CHILD_CHECK(o.tierDetect == want);
        }
        setenv("ECO_RUN_TIER_TEST_HOT_CALLS", "4611686018427387904", 1);
        setenv("ECO_RUN_TIER_TEST_COUNT_SCAN_MS", "7", 1);
        {
            LoadOptions o;
            CHILD_CHECK(eco::jit::applyTierTestEnvironment(o, error));
            CHILD_CHECK(o.tierHotCalls == eco::jit::kTierHotCallsMax && o.tierCountScanNs == 7'000'000);
        }
        for (const auto &[name, bad] :
             {std::pair<const char *, const char *>{"ECO_RUN_TIER_TEST_DETECT", "calls"},
              {"ECO_RUN_TIER_TEST_HOT_CALLS", "0"},
              {"ECO_RUN_TIER_TEST_HOT_CALLS", "4611686018427387905"},
              {"ECO_RUN_TIER_TEST_HOT_CALLS", "12x"},
              {"ECO_RUN_TIER_TEST_HOT_CALLS", "-1"},
              {"ECO_RUN_TIER_TEST_COUNT_SCAN_MS", "0"},
              {"ECO_RUN_TIER_TEST_COUNT_SCAN_MS", "60001"}}) {
            clearEnvironment();
            setenv(name, bad, 1);
            LoadOptions o;
            CHILD_CHECK(!eco::jit::applyTierTestEnvironment(o, error));
            CHILD_CHECK(error.rfind(std::string(name) + ": expected ", 0) == 0);
        }
        // How running loops move to tier-1 code. The five modes in the table are accepted without sync mode.
        clearEnvironment();
        {
            LoadOptions o;
            CHILD_CHECK(eco::jit::applyTierTestEnvironment(o, error, &env) && o.tierSwap == eco::jit::TierSwap::Off);
        }
        for (const auto &[text, want] :
             {std::pair<const char *, eco::jit::TierSwap>{"off", eco::jit::TierSwap::Off},
              {"check", eco::jit::TierSwap::Check},
              {"on", eco::jit::TierSwap::On},
              {"lazy", eco::jit::TierSwap::Lazy},
              {"lazy-check", eco::jit::TierSwap::LazyCheck}}) {
            setenv("ECO_RUN_TIER_TEST_SWAP", text, 1);
            LoadOptions o;
            CHILD_CHECK(eco::jit::applyTierTestEnvironment(o, error, &env) && env.any && o.tierSwap == want);
        }
        setenv("ECO_RUN_TIER_TEST_SWAP", "only", 1);
        {
            LoadOptions o;
            CHILD_CHECK(!eco::jit::applyTierTestEnvironment(o, error));
            CHILD_CHECK(error == "ECO_RUN_TIER_TEST_SWAP=only needs sync mode (ECO_RUN_TIER_TEST_SYNC=1)");
        }
        setenv("ECO_RUN_TIER_HOT_MS", "0", 1);
        setenv("ECO_RUN_TIER_TEST_SYNC", "1", 1);
        {
            LoadOptions o;
            CHILD_CHECK(eco::jit::applyTierTestEnvironment(o, error) && o.tierSwap == eco::jit::TierSwap::Only);
        }
        // Sync mode is still on, and the detector is the default one, which counts.
        setenv("ECO_RUN_TIER_TEST_SWAP", "lazy-only", 1);
        {
            LoadOptions o;
            CHILD_CHECK(eco::jit::applyTierTestEnvironment(o, error) && o.tierSwap == eco::jit::TierSwap::LazyOnly);
        }
        setenv("ECO_RUN_TIER_TEST_DETECT", "sample", 1);
        {
            LoadOptions o;
            CHILD_CHECK(!eco::jit::applyTierTestEnvironment(o, error));
            CHILD_CHECK(error == "ECO_RUN_TIER_TEST_SWAP=lazy-only needs a counting detector, not "
                                 "ECO_RUN_TIER_TEST_DETECT=sample");
        }
        unsetenv("ECO_RUN_TIER_TEST_DETECT");
        unsetenv("ECO_RUN_TIER_TEST_SYNC");
        {
            LoadOptions o;
            CHILD_CHECK(!eco::jit::applyTierTestEnvironment(o, error));
            CHILD_CHECK(error == "ECO_RUN_TIER_TEST_SWAP=lazy-only needs sync mode (ECO_RUN_TIER_TEST_SYNC=1)");
        }
        setenv("ECO_RUN_TIER_TEST_SYNC", "1", 1);
        setenv("ECO_RUN_TIER_TEST_LOOP_AFTER", "65534", 1);
        {
            LoadOptions o;
            CHILD_CHECK(eco::jit::applyTierTestEnvironment(o, error) && o.tierLoopRequestAfter == 65534);
        }
        for (const char *bad : {"0", "65535", "1x"}) {
            setenv("ECO_RUN_TIER_TEST_LOOP_AFTER", bad, 1);
            LoadOptions o;
            CHILD_CHECK(!eco::jit::applyTierTestEnvironment(o, error));
            CHILD_CHECK(error.rfind("ECO_RUN_TIER_TEST_LOOP_AFTER: expected ", 0) == 0);
        }
        unsetenv("ECO_RUN_TIER_TEST_LOOP_AFTER");
        setenv("ECO_RUN_TIER_TEST_SWAP", "always", 1);
        {
            LoadOptions o;
            CHILD_CHECK(!eco::jit::applyTierTestEnvironment(o, error));
            CHILD_CHECK(error.rfind("ECO_RUN_TIER_TEST_SWAP: expected ", 0) == 0);
        }
        // The profile that tier-0 code records. Each option starts at the other value, so that a variable that is
        // ignored is noticed.
        clearEnvironment();
        for (const auto &[text, want] :
             {std::pair<const char *, eco::UnitProfiling>{"off", eco::UnitProfiling::None},
              {"targets", eco::UnitProfiling::Targets}}) {
            setenv("ECO_RUN_TIER_TEST_PROFILE", text, 1);
            LoadOptions o;
            o.tierProfile = want == eco::UnitProfiling::None ? eco::UnitProfiling::Targets
                                                             : eco::UnitProfiling::None;   // overwritten
            CHILD_CHECK(eco::jit::applyTierTestEnvironment(o, error, &env) && env.any && o.tierProfile == want);
        }
        for (const char *bad : {"on", "branches", "all"}) {
            setenv("ECO_RUN_TIER_TEST_PROFILE", bad, 1);
            LoadOptions o;
            CHILD_CHECK(!eco::jit::applyTierTestEnvironment(o, error));
            CHILD_CHECK(error == std::string("ECO_RUN_TIER_TEST_PROFILE: expected off or targets, got '") + bad + "'");
        }
        unsetenv("ECO_RUN_TIER_TEST_PROFILE");
        setenv("ECO_RUN_TIER_TEST_PROFILE_MIN", "0", 1);
        {
            LoadOptions o;
            CHILD_CHECK(o.tierProfileMin == -1);
            CHILD_CHECK(eco::jit::applyTierTestEnvironment(o, error) && o.tierProfileMin == 0);
        }
        for (const char *bad : {"-1", "4294967297", "x"}) {
            setenv("ECO_RUN_TIER_TEST_PROFILE_MIN", bad, 1);
            LoadOptions o;
            CHILD_CHECK(!eco::jit::applyTierTestEnvironment(o, error));
            CHILD_CHECK(error.rfind("ECO_RUN_TIER_TEST_PROFILE_MIN: expected ", 0) == 0);
        }
        clearEnvironment();
        CHILD_CHECK(LoadOptions().tierFeedbackFallback);
        for (const auto &[text, want] : {std::pair<const char *, bool>{"off", false}, {"on", true}}) {
            setenv("ECO_RUN_TIER_TEST_FALLBACK", text, 1);
            LoadOptions o;
            o.tierFeedbackFallback = !want;
            CHILD_CHECK(eco::jit::applyTierTestEnvironment(o, error) && o.tierFeedbackFallback == want);
        }
        setenv("ECO_RUN_TIER_TEST_FALLBACK", "0", 1);
        {
            LoadOptions o;
            CHILD_CHECK(!eco::jit::applyTierTestEnvironment(o, error));
            CHILD_CHECK(error == "ECO_RUN_TIER_TEST_FALLBACK: expected off or on, got '0'");
        }
        clearEnvironment();
        setenv("ECO_RUN_TIER_TEST_SYNC", "1", 1);   // sync without forced mode
        {
            LoadOptions o;
            CHILD_CHECK(!eco::jit::applyTierTestEnvironment(o, error));
            CHILD_CHECK(error == "ECO_RUN_TIER_TEST_SYNC needs forced mode (ECO_RUN_TIER_HOT_MS=0)");
        }
        return 0;
    });
}

/// Checks that `resolveProductTierProfile` gives true for `ECO_RUN_TIER_PROFILE` when it is unset or `on` and false
/// when it is `off`, and that it refuses four other values, the empty one among them, with the whole message.
///
/// It also checks that `LoadOptions` starts with no profile, so a host has to ask for one, and that
/// `ECO_RUN_TIER_TEST_PROFILE=off` replaces a profile that the options already hold.
void testProductProfileSwitch() {
    inChild([] {
        clearEnvironment();
        unsetenv("ECO_RUN_TIER_PROFILE");
        std::string error;
        bool on = false;
        CHILD_CHECK(eco::jit::kDefaultTierProfileOn);
        CHILD_CHECK(eco::jit::resolveProductTierProfile(on, error) && on && error.empty());
        setenv("ECO_RUN_TIER_PROFILE", "off", 1);
        CHILD_CHECK(eco::jit::resolveProductTierProfile(on, error) && !on);
        setenv("ECO_RUN_TIER_PROFILE", "on", 1);
        CHILD_CHECK(eco::jit::resolveProductTierProfile(on, error) && on);
        for (const char *bad : {"", "targets", "1", "branches"}) {
            setenv("ECO_RUN_TIER_PROFILE", bad, 1);
            error.clear();
            CHILD_CHECK(!eco::jit::resolveProductTierProfile(on, error));
            CHILD_CHECK(error == std::string("ECO_RUN_TIER_PROFILE: expected off or on, got '") + bad + "'");
        }
        unsetenv("ECO_RUN_TIER_PROFILE");
        LoadOptions o;
        CHILD_CHECK(o.tierProfile == eco::UnitProfiling::None);
        // As a host leaves the options when the product switch is on.
        o.tierProfile = eco::UnitProfiling::Targets;
        setenv("ECO_RUN_TIER_TEST_PROFILE", "off", 1);
        CHILD_CHECK(eco::jit::applyTierTestEnvironment(o, error) && o.tierProfile == eco::UnitProfiling::None);
        clearEnvironment();
        return 0;
    });
}

/// Checks the result of `tierTestCheck` for snapshots filled in by hand.
///
/// No snapshot here has a swap mode or a selection of units. Of these snapshots, a sync run fails if tier-1 code was
/// never entered or if first calls ran at tier 0, and one with neither fault passes. A run with only a drain fails if
/// no unit was published at tier 1, passes with one, and passes as exempt if it has no unit that may tier. The result
/// is also empty, though the counts would fail a checked run, if `main` had not started, if tiering was off, or if the
/// run had neither sync mode nor a drain. That the run is then not exempt is checked only for the first of these.
void testCheckFails() {
    inChild([] {
        bool exempt = true;
        CHILD_CHECK(eco::jit::tierTestCheck(&exempt).empty() && !exempt);   // no snapshot stored yet
        TierTestSnapshot s;
        s.filled = s.ran = s.mainStarted = s.sync = true;
        s.eligible = 10;
        s.published = 5;
        s.entries = 0;
        eco::jit::setTierTestSnapshot(s);
        CHILD_CHECK(eco::jit::tierTestCheck() == "tier test: tier-1 code did not run");
        s.entries = 4;
        s.firstCallsTier0 = 3;
        eco::jit::setTierTestSnapshot(s);
        CHILD_CHECK(eco::jit::tierTestCheck() == "tier test: 3 first calls ran tier 0");
        s.firstCallsTier0 = 0;
        eco::jit::setTierTestSnapshot(s);
        CHILD_CHECK(eco::jit::tierTestCheck(&exempt).empty() && !exempt);
        // a drain without sync mode
        s.sync = false;
        s.drained = true;
        s.entries = 0;
        s.published = 0;
        eco::jit::setTierTestSnapshot(s);
        CHILD_CHECK(eco::jit::tierTestCheck() == "tier test: no unit tiered up");
        s.published = 1;
        eco::jit::setTierTestSnapshot(s);
        CHILD_CHECK(eco::jit::tierTestCheck().empty());
        // From here `published` stays 0, so a run that is checked and has an eligible unit would fail.
        s.published = 0;
        s.eligible = 0;
        eco::jit::setTierTestSnapshot(s);
        CHILD_CHECK(eco::jit::tierTestCheck(&exempt).empty() && exempt);
        s.eligible = 10;
        s.mainStarted = false;
        eco::jit::setTierTestSnapshot(s);
        CHILD_CHECK(eco::jit::tierTestCheck(&exempt).empty() && !exempt);
        s.mainStarted = true;
        s.ran = false;
        eco::jit::setTierTestSnapshot(s);
        CHILD_CHECK(eco::jit::tierTestCheck().empty());
        s.ran = true;
        s.drained = false;
        eco::jit::setTierTestSnapshot(s);
        CHILD_CHECK(eco::jit::tierTestCheck().empty());
        return 0;
    });
}

#endif   // !_WIN32

}  // namespace

void registerJitTierTestEnvTests(Testing::TestSuite &suite) {
    // The tests fork, so there are none on Windows.
#if !defined(_WIN32)
    suite.add(Testing::TestCase("JitTier/TestEnvSelect", testEnvSelect));
    suite.add(Testing::TestCase("JitTier/TestCheckFails", testCheckFails));
    suite.add(Testing::TestCase("JitTier/ProductProfileSwitch", testProductProfileSwitch));
#else
    (void)suite;
#endif
}
