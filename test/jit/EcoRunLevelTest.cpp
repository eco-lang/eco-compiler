// Tests for how `eco-run` turns its command line into an optimisation level and a decision to tier (suite
// JitRunLevel).
//
// Tiering means that every unit, a piece of the program that the JIT compiles as one, starts at a low base level, and
// that units found to be busy can be compiled again at -O2 while the program runs. What finds the busy units is called
// the detector. The default one counts, and a sampling one interrupts the program with a signal.
//
// An `eco-run` without `-O<n>` is in one of two modes: dev mode, or optimized mode if `--optimize` is given. Both
// ask for tiering from -O0, unless `--tier=off` is given, or `ECO_RUN_TIER` is `off` and there is no `--tier`. They
// differ in what happens if the run is known before the load not to tier: dev mode stays at -O0, and optimized mode
// takes -O2 for the whole program. Of several level options, `-O<n>` or `--optimize`, the last one wins. If that is
// an `-O<n>`, it is the base level, and the run tiers only if asked to.
//
// A mistake in this decision need not change what a program prints, only how fast it starts or runs. Without
// these tests `--optimize` could come to mean -O0 without tiering, or an explicit level could start to tier, unnoticed.
//
// The fixture. No program is loaded. Each command line is read by the real `parseCommandLine`, and `chooseRunLevel`
// decides from the result and a `TierInputs`, in which a test scripts what the decision needs to know about the
// process: whether the run is lazy, which means that a unit is normally compiled when one of its functions is first
// called and not before the program starts, the number of compile threads, the value of `ECO_RUN_TIER`, the
// platform, the call census (a diagnostic mode of the lowering), the sample signal and timer, a tracer such as a
// debugger, and the pre-flight, which asks whether the kernel lets the process use `membarrier`. The tests set no
// environment variable, but `parseCommandLine` does read the real environment. A value it does not allow, in
// `ECO_RUN_TIER` or `ECO_RUN_SPECULATE` for example, makes the tests that parse a command line fail.
//
// What the tests establish:
// - table: the level, policy and reason for 19 command lines, in a process where nothing else prevents tiering. No
//   level option and `--optimize` tier from -O0, unless `--tier=off`, an eager run or one compile thread prevents it;
//   then the level is 0 without a level option and 2 with `--optimize`. `-O0` and `-O2` alone do not tier. `--tier=on`
//   makes `-O0` and `-O1` tier, but not `-O2` and `-O3`. Of `--optimize` and `-O1`, the later one wins.
// - environment: `ECO_RUN_TIER` decides for both modes and for `-O0` when there is no `--tier`, `--tier` overrides it,
//   and `on` does not make `-O2` tier.
// - processReasons: the wrong platform, the call census and a refused pre-flight each turn tiering off, with that
//   reason, in both modes. So does a missing timer for a sampling detector. A missing signal, which gives the timer's
//   reason, and a tracer are tried with `--optimize` only. The pre-flight is not asked in three runs that do not ask
//   for tiering.
// - tracerUnderCounting: under the default detector, a tracer and the lack of a signal and a timer do not prevent
//   tiering. The same process under the sampling detector does not tier.
// - optimizeNeverUntieredO0: over the combinations it tries, a run tiers only if all the scripted answers are good, and
//   an untiered run is at -O2 with `--optimize` and at -O0 without.
// - loaderDefaultStaysOff: `resolveTierPolicyWith`, which the program loader uses too, does not tier when neither its
//   caller nor `ECO_RUN_TIER` decides.
// - preflightTwice: two calls of the real `tierPreflight` in one process agree, and on Linux x86-64 they do not refuse
//   tiering.
//
// Among what is not tested: how a real run fills in `TierInputs`, so nothing here checks that `--eager` makes a run
// eager or that `--jit-threads=1` gives one thread; `RunLevel::loaderTier` for a run with an explicit level; and the
// error for a bad `ECO_RUN_TIER`.
//
// `test/main.cpp` leaves this suite out on macOS. On Windows preflightTwice checks nothing.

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

/// Returns true. It scripts a signal or timer that the process can have.
bool yes() { return true; }
/// Returns false. It scripts a signal or timer that the process cannot have.
bool no() { return false; }
/// Returns 0, which as an answer to `TierProbes::tracerPid` means that no process traces this one.
long noTracer() { return 0; }
/// Returns 1, a process id, which as an answer to `TierProbes::tracerPid` means that this process is traced.
long tracer() { return 1; }

/// Returns the inputs of a lazy run with four compile threads in a process where nothing prevents tiering and
/// `ECO_RUN_TIER` is not set.
///
/// The questions about the signal, the timer and the tracer are null, so they are not asked, as under a detector that
/// only counts.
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

/// Returns `goodInputs()` with the questions of a sampling detector added: the signal and the timer can be had, and
/// there is no tracer.
TierInputs samplingInputs() {
    TierInputs in = goodInputs();
    in.probes.reserveSignal = &yes;
    in.probes.timer = &yes;
    in.probes.tracerPid = &noTracer;
    return in;
}

/// Returns the options that `eco-run` reads from `args` followed by the program path `p.mlir`. The file is not opened.
///
/// Fails the test if the command line is refused, which a bad value in one of the environment variables that
/// `parseCommandLine` checks also causes.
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

/// Returns `args` as a command line for a failure message, without the program path.
std::string show(const std::vector<const char *> &args) {
    std::string s = "eco-run";
    for (const char *a : args)
        s += std::string(" ") + a;
    return s;
}

/// Fails the test unless `chooseRunLevel`, given the options in `args` and the inputs `in`, reports no error and gives
/// the base level `level`, the policy `tier` and the reason `why`.
///
/// `what` names the case in the failure message. `RunLevel::loaderTier` is not checked.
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

/// Checks the decision for each command line below. Apart from laziness and the number of threads, every answer about
/// the process is good.
///
/// `chooseRunLevel` takes laziness and the number of threads from the inputs, not from the options. The rows with
/// `--eager` and `--jit-threads=1` therefore script the matching input as well, and it is the input that they test.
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

/// Checks how a scripted `ECO_RUN_TIER` of `off` or `on` combines with the modes, `-O0`, `-O2` and `--tier`.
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

/// Checks that a fact about the process that rules tiering out is given as the reason, and that the base level is then
/// 2 with `--optimize` and 0 in the runs without it.
///
/// Also checks that the pre-flight is not asked in three runs in which tiering is off already, and that a run under a
/// sampling detector tiers if the signal and the timer can be had and there is no tracer.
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
    in.preflight = []() -> TierOff {
        TEST_FAIL("the pre-flight was asked for an untiered run");
        return TierOff::None;
    };
    expect("no pre-flight, -O0", {"-O0"}, in, 0, TierPolicy::Off, TierOff::Default);
    expect("no pre-flight, dev off", {"--tier=off"}, in, 0, TierPolicy::Off, TierOff::Flag);
    expect("no pre-flight, flag", {"--optimize", "--tier=off"}, in, 2, TierPolicy::Off, TierOff::Flag);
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

/// Checks that both modes tier under the default detector in a process that is traced and can have neither the sample
/// signal nor the timer. That detector counts and does not sample, so `tierProbesFor` drops the three questions.
///
/// The same process under `TierDetect::Sample` does not tier. The reason checked there is `Timer`, not `Debugger`,
/// because the signal is asked about before the tracer.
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

/// Checks that a run in one of the two modes is at -O0 if it tiers, and otherwise at -O2 with `--optimize` and at -O0
/// without, for every combination of 7 sets of options, 3 states of `ECO_RUN_TIER` and 128 sets of answers.
///
/// Each bit of `bits` makes one answer bad: laziness, threads, platform, census, timer, tracer or pre-flight. The
/// sample signal can always be had here, and no run is at an explicit level, because the `-O0` in one set is overridden
/// by `--optimize`.
///
/// Also checks that a run tiers only if every answer is good, that an untiered run has some reason, though not which,
/// and that the loader is given the policy that was chosen.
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
    // With good answers, `--optimize`, `-O0 --optimize` and no option tier unless ECO_RUN_TIER is `off` (2 each), the
    // two sets with `--tier=on` tier whatever it is (3 each), and those with `--tier=off` never do.
    TEST_ASSERT(tiered == 12);
}

/// Checks that `resolveTierPolicyWith` answers `Off`, for the reason `Default`, if neither the requested policy nor
/// `ECO_RUN_TIER` decides, in a lazy run from -O0 with four threads on a platform that can tier.
///
/// The loader decides with the same function, so a host that leaves the policy undecided does not tier by default,
/// although `chooseRunLevel` takes an undecided run in a mode as asking for tiering. The loader itself is not called
/// here. Also checks that `kDefaultTierPolicy`, the policy for an explicit level when neither `--tier` nor
/// `ECO_RUN_TIER` decides, is `Off`.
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

/// Checks that two calls of the real `tierPreflight` in one process give the same answer, and that on Linux x86-64 the
/// answer is `None`, no objection to tiering. A kernel or sandbox there that refuses `membarrier` therefore fails this
/// test.
///
/// The calls are made in a forked child, because the pre-flight registers the process with the kernel for good, and
/// another suite of this binary checks a process that has not registered. On Windows the test checks nothing.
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
