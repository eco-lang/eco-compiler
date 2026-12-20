/**
 * The level and tier policy of an eco-run invocation (suite JitRunLevel).
 *
 * An eco-run with no `-O<n>` is in one of eco's two modes, dev mode or (with
 * `--optimize`) optimized mode, and both start every unit at -O0 and tier hot
 * units to -O2 (user ruling U8). When tiering is off for any reason known
 * before the load, dev mode lowers every unit at -O0 and `--optimize` every
 * unit at -O2. Without these tests `--optimize` could silently become
 * untiered -O0 (a 2x slower program for a user who asked for optimized
 * code), dev mode could stop tiering or run at -O2 when it cannot tier, an
 * explicit `-O<n>` could start tiering, or a test host could tier without
 * being asked.
 *
 * No program is loaded: `parseCommandLine` and `chooseRunLevel` are pure, and
 * every fact about the process (environment, platform, tracer, membarrier) is
 * scripted through `TierInputs`. Environment variables are not set; the
 * `ECO_RUN_TIER` rows pass the value through `TierProbes::environment`.
 *
 * What the tests establish:
 *  - the table of plans/eco-run-tiering-10-switch-on.md, Design 2, as amended
 *    by U8: no level and --optimize give -O0 tiered; -O0 gives -O0 untiered
 *    with reason `default`; with --tier=off, ECO_RUN_TIER=off, --eager, one
 *    compile thread, the wrong platform, the call census, a refused
 *    membarrier, and (under a sampling detector) no timer or a tracer, no
 *    level gives -O0 and --optimize -O2, untiered with that reason; -O2 and
 *    -O2 --tier=on stay plain -O2; -O0 --tier=on tiers; the later of
 *    --optimize and -O<n> wins.
 *  - an --optimize run is never left at untiered -O0, and a run with no level
 *    is at -O0 whether it tiers or not, over every combination of the
 *    scripted answers.
 *  - under the default detector a tracer does not turn tiering off (the
 *    counting detector sends no signal).
 *  - the loader alone leaves an undecided policy off (test hosts never tier
 *    by default), whatever the modes mean in the driver.
 *  - `tierPreflight` gives the same answer when asked twice.
 */

#include "JitTests.hpp"

#include "../ForkedChild.hpp"
#include "../allocator/TestHelpers.hpp"

#include "../../runtime/src/jit/EcoRunDriver.h"
#include "../../runtime/src/jit/EcoTiering.h"

#include <string>
#include <vector>

namespace {

using eco::jit::TierOff;
using eco::jit::TierPolicy;
using eco::jit::TierProbes;
using eco::run::chooseRunLevel;
using eco::run::RunLevel;
using eco::run::TierInputs;

bool yes() { return true; }
bool no() { return false; }
long noTracer() { return 0; }
long tracer() { return 1; }

// A process in which tiering can run, under the default (counting) detector:
// no signal, timer or tracer question is asked.
TierInputs goodInputs() {
    TierInputs in;
    in.lazy = true;
    in.threads = 4;
    in.probes.environment = nullptr;
    in.probes.platform = true;
    in.probes.census = false;
    in.preflight = [] { return TierOff::None; };
    return in;
}

// The same under a sampling detector, whose three probes are asked.
TierInputs samplingInputs() {
    TierInputs in = goodInputs();
    in.probes.reserveSignal = &yes;
    in.probes.timer = &yes;
    in.probes.tracerPid = &noTracer;
    return in;
}

eco::run::Options parse(const std::vector<const char *> &args) {
    std::vector<const char *> argv{"eco-run"};
    argv.insert(argv.end(), args.begin(), args.end());
    argv.push_back("p.mlir");
    eco::run::Options o;
    eco::run::Command command;
    std::string error;
    if (!eco::run::parseCommandLine(static_cast<int>(argv.size()), argv.data(), o, command, error))
        TEST_FAIL("eco-run does not parse: " + error);
    return o;
}

std::string show(const std::vector<const char *> &args) {
    std::string s = "eco-run";
    for (const char *a : args)
        s += std::string(" ") + a;
    return s;
}

void expect(const std::string &what, const std::vector<const char *> &args, const TierInputs &in,
            unsigned level, TierPolicy tier, TierOff why) {
    const RunLevel r = chooseRunLevel(parse(args), in);
    const std::string got = "-O" + std::to_string(r.baseLevel) + ", tier " +
                            eco::jit::tierPolicyName(r.tier) + " (" + eco::jit::tierOffName(r.why) + ")";
    const std::string want = "-O" + std::to_string(level) + ", tier " +
                             eco::jit::tierPolicyName(tier) + " (" + eco::jit::tierOffName(why) + ")";
    if (!r.error.empty())
        TEST_FAIL(what + ": " + show(args) + ": error " + r.error);
    if (got != want)
        TEST_FAIL(what + ": " + show(args) + ": got " + got + ", want " + want);
}

void testTable() {
    const TierInputs good = goodInputs();
    expect("no level", {}, good, 0, TierPolicy::On, TierOff::None);
    expect("no level off", {"--tier=off"}, good, 0, TierPolicy::Off, TierOff::Flag);
    expect("no level on", {"--tier=on"}, good, 0, TierPolicy::On, TierOff::None);
    expect("-O0", {"-O0"}, good, 0, TierPolicy::Off, TierOff::Default);
    expect("optimize", {"--optimize"}, good, 0, TierPolicy::On, TierOff::None);
    expect("optimize off", {"--optimize", "--tier=off"}, good, 2, TierPolicy::Off, TierOff::Flag);
    expect("off then optimize", {"--tier=off", "--optimize"}, good, 2, TierPolicy::Off, TierOff::Flag);
    expect("optimize on", {"--optimize", "--tier=on"}, good, 0, TierPolicy::On, TierOff::None);
    expect("optimize then -O1", {"--optimize", "-O1"}, good, 1, TierPolicy::Off, TierOff::Default);
    expect("-O1 then optimize", {"-O1", "--optimize"}, good, 0, TierPolicy::On, TierOff::None);
    expect("optimize eager", {"--optimize", "--eager"}, [&] {
        TierInputs in = good;
        in.lazy = false;
        return in;
    }(), 2, TierPolicy::Off, TierOff::Eager);
    expect("optimize, one thread", {"--optimize", "--jit-threads=1"}, [&] {
        TierInputs in = good;
        in.threads = 1;
        return in;
    }(), 2, TierPolicy::Off, TierOff::OneThread);
    expect("no level eager", {"--eager"}, [&] {
        TierInputs in = good;
        in.lazy = false;
        return in;
    }(), 0, TierPolicy::Off, TierOff::Eager);
    expect("no level, one thread", {"--jit-threads=1"}, [&] {
        TierInputs in = good;
        in.threads = 1;
        return in;
    }(), 0, TierPolicy::Off, TierOff::OneThread);
    expect("-O2", {"-O2"}, good, 2, TierPolicy::Off, TierOff::Default);
    expect("-O2 on", {"-O2", "--tier=on"}, good, 2, TierPolicy::Off, TierOff::Level);
    expect("-O3 on", {"-O3", "--tier=on"}, good, 3, TierPolicy::Off, TierOff::Level);
    expect("-O0 on", {"-O0", "--tier=on"}, good, 0, TierPolicy::On, TierOff::None);
    expect("-O1 on", {"-O1", "--tier=on"}, good, 1, TierPolicy::On, TierOff::None);
}

void testEnvironment() {
    TierInputs off = goodInputs();
    off.probes.environment = "off";
    expect("env off", {"--optimize"}, off, 2, TierPolicy::Off, TierOff::Environment);
    expect("env off, flag on", {"--optimize", "--tier=on"}, off, 0, TierPolicy::On, TierOff::None);
    expect("env off, dev", {}, off, 0, TierPolicy::Off, TierOff::Environment);
    TierInputs on = goodInputs();
    on.probes.environment = "on";
    expect("env on", {"--optimize"}, on, 0, TierPolicy::On, TierOff::None);
    expect("env on, dev", {}, on, 0, TierPolicy::On, TierOff::None);
    expect("env on, flag off", {"--optimize", "--tier=off"}, on, 2, TierPolicy::Off, TierOff::Flag);
    expect("env on, -O2", {"-O2"}, on, 2, TierPolicy::Off, TierOff::Level);
    expect("env on, -O0", {"-O0"}, on, 0, TierPolicy::On, TierOff::None);
    expect("env off, -O0", {"-O0"}, off, 0, TierPolicy::Off, TierOff::Environment);
    expect("env off, dev, flag on", {"--tier=on"}, off, 0, TierPolicy::On, TierOff::None);
}

void testProcessReasons() {
    TierInputs in = goodInputs();
    in.probes.platform = false;
    expect("platform", {"--optimize"}, in, 2, TierPolicy::Off, TierOff::Platform);
    expect("platform, dev", {}, in, 0, TierPolicy::Off, TierOff::Platform);
    in = goodInputs();
    in.probes.census = true;
    expect("census", {"--optimize"}, in, 2, TierPolicy::Off, TierOff::Census);
    expect("census, dev", {}, in, 0, TierPolicy::Off, TierOff::Census);
    in = goodInputs();
    in.preflight = [] { return TierOff::CoreSync; };
    expect("membarrier", {"--optimize"}, in, 2, TierPolicy::Off, TierOff::CoreSync);
    expect("membarrier, dev", {}, in, 0, TierPolicy::Off, TierOff::CoreSync);
    expect("membarrier, dev opt-in", {"--tier=on"}, in, 0, TierPolicy::Off, TierOff::CoreSync);
    expect("membarrier, -O0 opt-in", {"-O0", "--tier=on"}, in, 0, TierPolicy::Off, TierOff::CoreSync);
    // The pre-flight is not asked when tiering is off anyway.
    in.preflight = []() -> TierOff {
        TEST_FAIL("the pre-flight was asked for an untiered run");
        return TierOff::None;
    };
    expect("no pre-flight, -O0", {"-O0"}, in, 0, TierPolicy::Off, TierOff::Default);
    expect("no pre-flight, dev off", {"--tier=off"}, in, 0, TierPolicy::Off, TierOff::Flag);
    expect("no pre-flight, flag", {"--optimize", "--tier=off"}, in, 2, TierPolicy::Off, TierOff::Flag);
    // A sampling detector (test hosts) also needs the timer and no tracer.
    in = samplingInputs();
    expect("sampling", {"--optimize"}, in, 0, TierPolicy::On, TierOff::None);
    in.probes.timer = &no;
    expect("timer", {"--optimize"}, in, 2, TierPolicy::Off, TierOff::Timer);
    expect("timer, dev", {}, in, 0, TierPolicy::Off, TierOff::Timer);
    in = samplingInputs();
    in.probes.reserveSignal = &no;
    expect("signal", {"--optimize"}, in, 2, TierPolicy::Off, TierOff::Timer);
    in = samplingInputs();
    in.probes.tracerPid = &tracer;
    expect("tracer, sampling", {"--optimize"}, in, 2, TierPolicy::Off, TierOff::Debugger);
}

// The default detector counts and sends no signal: a run under a debugger
// tiers (the probes `tierProbesFor` gives it ask nothing about a tracer).
void testTracerUnderCounting() {
    TierProbes process;
    process.platform = true;
    process.reserveSignal = &no;
    process.timer = &no;
    process.tracerPid = &tracer;
    TierInputs in = goodInputs();
    in.probes = eco::jit::tierProbesFor(eco::jit::kDefaultTierDetect, process);
    expect("tracer, counting", {"--optimize"}, in, 0, TierPolicy::On, TierOff::None);
    expect("tracer, counting, dev", {}, in, 0, TierPolicy::On, TierOff::None);
    in.probes = eco::jit::tierProbesFor(eco::jit::TierDetect::Sample, process);
    expect("tracer, sample", {"--optimize"}, in, 2, TierPolicy::Off, TierOff::Timer);
}

// Over every combination of the scripted answers and flags: --optimize is at
// -O0 exactly when it tiers, and at -O2 otherwise; a run with no level (dev
// mode) is at -O0 either way.
void testOptimizeNeverUntieredO0() {
    const std::vector<std::vector<const char *>> flagSets = {
        {"--optimize"}, {"--optimize", "--tier=off"}, {"--optimize", "--tier=on"}, {"-O0", "--optimize"},
        {}, {"--tier=off"}, {"--tier=on"}};
    const char *const environments[] = {nullptr, "off", "on"};
    unsigned rows = 0, tiered = 0;
    for (const auto &flags : flagSets)
        for (const char *environment : environments)
            for (unsigned bits = 0; bits < 128; ++bits) {
                TierInputs in = samplingInputs();
                in.probes.environment = environment;
                in.lazy = !(bits & 1);
                in.threads = (bits & 2) ? 1 : 4;
                in.probes.platform = !(bits & 4);
                in.probes.census = (bits & 8) != 0;
                in.probes.timer = (bits & 16) ? &no : &yes;
                in.probes.tracerPid = (bits & 32) ? &tracer : &noTracer;
                const bool refuse = (bits & 64) != 0;
                in.preflight = [refuse] { return refuse ? TierOff::CoreSync : TierOff::None; };
                const eco::run::Options o = parse(flags);
                const unsigned untieredLevel = o.optimize ? 2 : 0;
                const RunLevel r = chooseRunLevel(o, in);
                ++rows;
                if (r.tier == TierPolicy::On) {
                    ++tiered;
                    if (r.baseLevel != 0 || r.why != TierOff::None || bits != 0)
                        TEST_FAIL(show(flags) + ": tiered at -O" + std::to_string(r.baseLevel) +
                                  " with answers " + std::to_string(bits));
                } else if (r.baseLevel != untieredLevel || r.why == TierOff::None) {
                    TEST_FAIL(show(flags) + ": untiered at -O" + std::to_string(r.baseLevel) +
                              " with answers " + std::to_string(bits));
                }
                if (r.loaderTier != r.tier)
                    TEST_FAIL(show(flags) + ": the loader is not told what was chosen");
            }
    TEST_ASSERT(rows == 7 * 3 * 128);
    // Tiered only with every answer good: --optimize, -O0 --optimize and no flag unless
    // ECO_RUN_TIER=off (2 each), --tier=on with and without --optimize in all three environments
    // (3 each), --tier=off never.
    TEST_ASSERT(tiered == 12);
}

// A test host hands the loader an undecided policy: it stays off, whatever
// the modes mean in the eco-run driver.
void testLoaderDefaultStaysOff() {
    TierProbes probes;
    probes.platform = true;
    std::string error;
    TierOff why = TierOff::None;
    const TierPolicy p =
        eco::jit::resolveTierPolicyWith(TierPolicy::Default, true, 0, 4, probes, error, why);
    TEST_ASSERT(error.empty());
    TEST_ASSERT(p == TierPolicy::Off);
    TEST_ASSERT(why == TierOff::Default);
    TEST_ASSERT(eco::jit::kDefaultTierPolicy == TierPolicy::Off);
}

// In a forked child: the pre-flight registers the process with the kernel for good, and other
// suites of this binary check a process that has not registered.
void testPreflightTwice() {
#if !defined(_WIN32)
    const ForkedChild::ChildResult r = ForkedChild::runInChild([] {
        const TierOff first = eco::jit::tierPreflight();
        const TierOff second = eco::jit::tierPreflight();
        if (first != second)
            return 1;
        if (first != TierOff::None && first != TierOff::CoreSync)
            return 2;
#if defined(__linux__) && defined(__x86_64__)
        // This host tiers (every tier leg of the gates relies on it).
        if (first != TierOff::None)
            return 3;
#endif
        return 0;
    });
    if (r.status != 0)
        TEST_FAIL("tierPreflight in a child: wait status " + std::to_string(r.status) + " " + r.stderrText);
#endif
}

} // namespace

void registerJitRunLevelTests(Testing::TestSuite &suite) {
    suite.add(Testing::TestCase("JitRunLevel/table", testTable));
    suite.add(Testing::TestCase("JitRunLevel/environment", testEnvironment));
    suite.add(Testing::TestCase("JitRunLevel/processReasons", testProcessReasons));
    suite.add(Testing::TestCase("JitRunLevel/tracerUnderCounting", testTracerUnderCounting));
    suite.add(Testing::TestCase("JitRunLevel/optimizeNeverUntieredO0", testOptimizeNeverUntieredO0));
    suite.add(Testing::TestCase("JitRunLevel/loaderDefaultStaysOff", testLoaderDefaultStaysOff));
    suite.add(Testing::TestCase("JitRunLevel/preflightTwice", testPreflightTwice));
}
