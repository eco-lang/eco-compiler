// The test hosts' tiering switches (runtime/src/jit/EcoTierTesting.h,
// plans/eco-run-tiering-06-tier-scheduler.md, 06.5): the ECO_RUN_TIER_TEST_* variables as
// applyTierTestEnvironment reads them, and the per-program check over the engine's process-wide
// record. This is the one `test` source compiled with ECO_RUN_TIER_TESTING (test/CMakeLists.txt).
// Every case runs in a forked child: the variables and the record are process-wide.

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

// Fails the child's scenario (which returns its exit status) with the condition's text.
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

void inChild(const std::function<int()> &scenario) {
    ForkedChild::ChildResult r = ForkedChild::runInChild(scenario);
    if (!WIFEXITED(r.status) || WEXITSTATUS(r.status) != 0)
        TEST_FAIL("child failed (status " + std::to_string(r.status) + "): " + r.stderrText);
}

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

// TestEnvSelect: half, list:<file>, SYNC, DRAIN and HOLD; a selection and sync need forced mode;
// the swap, loop-countdown and profile variables.
void testEnvSelect() {
    inChild([] {
        clearEnvironment();
        std::string error;
        TierTestEnvironment env;
        {   // nothing set: nothing changes
            LoadOptions o;
            CHILD_CHECK(eco::jit::applyTierTestEnvironment(o, error, &env) && error.empty());
            CHILD_CHECK(!env.any && !o.tierSync && !o.tierHoldLower && o.tierDrainLimit.count() == 0);
            CHILD_CHECK(o.tierSelect.kind == TierSelection::Kind::All);
        }
        setenv("ECO_RUN_TIER_TEST_SELECT", "half", 1);
        {   // without forced mode: an error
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
        setenv("ECO_RUN_TIER_HOT_MS", "0", 1);   // forced by the environment from here on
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
        // The detector switch (CGEN_108): three names, a threshold and a scan period; none
        // needs forced mode.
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
        // The loop-swap switch (CGEN_109): four names; `only` needs sync mode.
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
        // The lazy modes (CGEN_110): `lazy-only` needs sync mode and a counting detector; the
        // countdown is 1 to kTierLoopRequestAfterMax.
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
        // The tier-0 profile (CGEN_112, CGEN_113): off or targets, each overriding what the
        // product switch set; anything else is refused, the branch forms of P3 included (removed
        // by U20); the sample minimum 0 to 2^32.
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
        // U21: the feedback fallback's switch, on by default.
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

// TestCheckFails: the per-program check fails a forced run whose tier-1 code did not run, and
// passes or exempts the others.
// ProductProfileSwitch (user ruling U20, CGEN_112, CGEN_113): the product switch
// ECO_RUN_TIER_PROFILE is on when unset (kDefaultTierProfileOn), off and on as given, and any
// other value is refused with the message eco-run prints before any work. The default of every
// LoadOptions stays None: only eco-run's driver turns the switch into `Targets`.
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
        // A test host's variable overrides what the driver set from the product switch.
        o.tierProfile = eco::UnitProfiling::Targets;
        setenv("ECO_RUN_TIER_TEST_PROFILE", "off", 1);
        CHILD_CHECK(eco::jit::applyTierTestEnvironment(o, error) && o.tierProfile == eco::UnitProfiling::None);
        clearEnvironment();
        return 0;
    });
}

void testCheckFails() {
    inChild([] {
        bool exempt = true;
        CHILD_CHECK(eco::jit::tierTestCheck(&exempt).empty() && !exempt);   // no run yet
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
        // the drain leg: some unit must have tiered
        s.sync = false;
        s.drained = true;
        s.entries = 0;
        s.published = 0;
        eco::jit::setTierTestSnapshot(s);
        CHILD_CHECK(eco::jit::tierTestCheck() == "tier test: no unit tiered up");
        s.published = 1;
        eco::jit::setTierTestSnapshot(s);
        CHILD_CHECK(eco::jit::tierTestCheck().empty());
        // exempt: no eligible unit; not checked: main never entered, tiering off, no test mode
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
#if !defined(_WIN32)
    suite.add(Testing::TestCase("JitTier/TestEnvSelect", testEnvSelect));
    suite.add(Testing::TestCase("JitTier/TestCheckFails", testCheckFails));
    suite.add(Testing::TestCase("JitTier/ProductProfileSwitch", testProductProfileSwitch));
#else
    (void)suite;
#endif
}
