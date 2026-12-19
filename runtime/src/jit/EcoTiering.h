//===- EcoTiering.h - eco-run's tiering constants and policy --------------===//
//
// The constants of eco-run's tiering (plans/eco-run-tiering.md, Part 3.1): a
// unit starts at the run's base level (tier 0) and a unit found hot is lowered
// again at `kTierUpLevel` (tier 1, CGEN_107).
//
// The header stays free of LLVM and MLIR includes: codegen includes it as
// `../jit/EcoTiering.h`, and the scheduler and its standalone TSan project
// include it too. Functions that need more live in a source file.
//
//===----------------------------------------------------------------------===//

#ifndef ECO_TIERING_H
#define ECO_TIERING_H

#include <chrono>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace eco::jit {

// The optimisation level of every tier-1 lowering, and the level whose split
// facts (`splitFactsParamsForLevel`) a tier-1 unit module is extracted with
// (CGEN_107; plans/eco-run-tiering.md D5, D13).
inline constexpr unsigned kTierUpLevel = 2;

// The free bytes of the code slab a tier-1 link must leave (HEAP_105):
// `LazyEngine::publishHot` refuses an object whose link would leave less, so
// tier-1 code never takes the room first calls need. Provisional: step 09
// freezes it with step 00's slab table.
inline constexpr uint64_t kTierSlabReserve = 64ull << 20;

// The sampler's real-time signal (SYS_013, SYS_014): `eco::platform::kSampleSignal`
// (runtime/src/platform/SignalReserve.hpp), repeated here so this header needs
// no platform include; EcoTiering.cpp checks that the two agree.
inline constexpr int kTierSampleSignal = 61;

// The interval of the sample timer, in CPU time of the mutator, and so the
// unit a sample is weighed in: one signal stands for `1 + overrun` periods
// (SYS_014). It is not the time between two signals. Linux expires a
// per-thread CPU-time timer only at the scheduler tick, so signals come at
// most once per tick (4 ms with CONFIG_HZ=250) and, while the period is below
// the tick, each carries the periods that passed as its overrun count. A
// period below the tick therefore costs no extra signal and buys no finer
// resolution; a period above it lowers the signal rate. Provisional: step 09
// tunes it.
inline constexpr std::chrono::nanoseconds kTierSamplePeriod = std::chrono::milliseconds(1);

// Theta: the sampled CPU time of the mutator inside one unit (the sum of its
// samples' weights) at which the unit counts as hot. Provisional (step 09
// freezes it); ECO_RUN_TIER_HOT_MS overrides it for a run.
inline constexpr std::chrono::nanoseconds kTierHotCpu = std::chrono::milliseconds(10);

// The entries of the sample ring between the signal handler and the monitor.
// A full ring drops samples and counts them. A power of two.
inline constexpr uint32_t kTierSampleRing = 4096;

// How often the monitor thread asks the hot source which units crossed its
// threshold.
inline constexpr std::chrono::nanoseconds kTierMonitorPeriod = std::chrono::milliseconds(10);

// The largest ECO_RUN_TIER_HOT_MS value (one hour).
inline constexpr uint64_t kTierHotMsMax = 3'600'000;

/**
 * How a run finds its hot units. `Sample` is the detector of every shipped
 * host (SYS_014). `Count` and `CountLoops` are an experiment beside it
 * (CGEN_108, plans/eco-run-tiering-06x5-counting-detector.md): tier-0 code of
 * the units that may tier counts its entries (and, under `CountLoops`, its
 * loop iterations) in a counter page, and the monitor reads the counts. Only
 * the test hosts select them, through `LazyEngineOptions::tierDetect`
 * (EcoTierTesting.h reads ECO_RUN_TIER_TEST_DETECT). `Both` and `BothLoops`
 * run the sampler and a counting detector together (`Count`'s and
 * `CountLoops`'s counted tier-0 code): a unit is found hot when either gives
 * it a verdict (`EitherSource`, EcoUnitCounters.h).
 */
enum class TierDetect : uint8_t { Sample, Count, CountLoops, Both, BothLoops };

// Returns "sample", "count", "count-loops", "both" or "both-loops".
const char *tierDetectName(TierDetect d);

// Parses one of the five names into `out`; returns false for anything else.
bool parseTierDetect(const std::string &text, TierDetect &out);

// Whether detector `d` reads unit counters (every one but `Sample`), whether
// its counted code also counts loop iterations, and whether it samples.
constexpr bool tierDetectCounts(TierDetect d) { return d != TierDetect::Sample; }
constexpr bool tierDetectCountsLoops(TierDetect d) {
    return d == TierDetect::CountLoops || d == TierDetect::BothLoops;
}
constexpr bool tierDetectSamples(TierDetect d) {
    return d == TierDetect::Sample || d == TierDetect::Both || d == TierDetect::BothLoops;
}

// The count (entries of a unit's bodies, plus loop iterations under
// `CountLoops`) at which a counting detector finds a unit hot. Calibrated on
// the development set against theta (`kTierHotCpu`) by the rule of
// plans/eco-run-tiering-06x5-counting-detector.md, Design 5, and frozen
// before any compiler row ran under `count`; the plan's decision record has
// the runs. ECO_RUN_TIER_TEST_HOT_CALLS overrides it in a test host.
inline constexpr uint64_t kTierHotCalls = 102400;

// The largest threshold a test host may ask for: nothing reaches it, so
// counted tier-0 code runs and nothing tiers (the detector-only rows).
inline constexpr uint64_t kTierHotCallsMax = 1ull << 62;

// The most tier jobs lowered at once (HEAP_106): the effective number is
// `tierThreadCount`. Provisional: step 09 freezes it.
inline constexpr unsigned kTierThreadsMax = 2;

// A unit with more ops than this is never lowered again: its tier-1 emission
// would be the longest thing an exit may wait for (HEAP_106). Step 00's
// value; provisional until step 09.
inline constexpr uint64_t kTierMaxUnitOps = 2048;

// Memory admission of one tier job, beside `kSpeculationMemoryFloor`: the
// value of `kSpeculativeJobBytes` (EcoSpeculation.h, measured at -O2), which
// EcoTiering.cpp checks.
inline constexpr uint64_t kTierJobBytes = 32ull << 20;

// Memory admission of the build of the tier-up level's split facts: step 00
// measured at most 158 MiB of resident growth on the compiler. Provisional.
inline constexpr uint64_t kTierFactsBytes = 160ull << 20;

// The effective number k of compile threads that lower tier jobs in a run
// with `threads` compile threads of which `speculative` speculate after main,
// on `cpus` CPUs: min(kTierThreadsMax, threads - 1 - speculative,
// max(1, cpus - 2 - speculative)), never below 0. They are the threads
// speculative+1 .. speculative+k. 0 with at least one speculative thread
// means the fallback: a speculative thread lowers tier jobs, one at a time,
// when speculation has no job for it.
constexpr unsigned tierThreadCount(unsigned threads, unsigned speculative, unsigned cpus) {
    const long idle = (long)threads - 1 - (long)speculative;
    const long byCpus = (long)cpus - 2 - (long)speculative;
    long k = (long)kTierThreadsMax;
    if (idle < k)
        k = idle;
    if ((byCpus < 1 ? 1 : byCpus) < k)
        k = byCpus < 1 ? 1 : byCpus;
    return k < 0 ? 0u : (unsigned)k;
}

// Whether a unit of `ops` ops may ever be lowered again (the plan-time rule
// of HEAP_106): not the data unit, not a pinned unit, and at most
// `kTierMaxUnitOps` ops. The init unit and `eco_main`'s unit are eligible.
constexpr bool tierEligible(uint64_t ops, bool pinned, bool isData) {
    return !isData && !pinned && ops <= kTierMaxUnitOps;
}

/**
 * Whether a run tiers. `Default` is "not given": `resolveTierPolicy` turns it
 * into the environment's, else `Off`.
 */
enum class TierPolicy : uint8_t { Default, Off, On };

// The policy of an eco-run whose command line and environment give none. Test
// hosts never read it: for them an undecided policy is `Off`.
inline constexpr TierPolicy kDefaultTierPolicy = TierPolicy::Off;

// Returns "default", "off" or "on".
const char *tierPolicyName(TierPolicy p);

// Parses "off" or "on" into `out`; returns false for anything else.
bool parseTierPolicy(const std::string &text, TierPolicy &out);

/**
 * Why tiering is off in a run. `None` means it is on.
 */
enum class TierOff : uint8_t {
    None,
    Default,       // neither --tier nor ECO_RUN_TIER decided
    Flag,          // --tier=off (or ECO_RUNNER_FLAGS)
    Environment,   // ECO_RUN_TIER=off
    Level,         // the base level is already the tier-up level (step 06)
    Eager,         // every unit is lowered before main
    Platform,      // not Linux x86-64, or no locked public unwinder (step 06)
    OneThread,     // one compile thread (step 06)
    CoreSync,      // no membarrier (step 06)
    Timer,         // the sample signal or the sample timer cannot be had
    Census,        // ECO_CALL_CENSUS (step 06)
    Debugger,      // a tracer is attached: it would stop at every sample
};

// The reason as `eco-run --verbose` prints it between the brackets of
// "tier: off (<reason>)": default, --tier=off, ECO_RUN_TIER=off, level, eager,
// platform, one compile thread, membarrier, timer, census, debugger. Empty
// for `None`.
const char *tierOffName(TierOff why);

/**
 * What `resolveTierPolicy` asks the process, so a test can answer instead.
 */
struct TierProbes {
    const char *environment = nullptr;   // the value of ECO_RUN_TIER, or null when unset
    bool platform = false;               // Linux x86-64 with a locked public unwinder
    bool census = false;                 // ECO_CALL_CENSUS is on
    bool (*reserveSignal)() = nullptr;   // reserves kTierSampleSignal; false when it cannot
    bool (*timer)() = nullptr;           // a sample timer can be created on this thread
    long (*tracerPid)() = nullptr;       // the pid of the process tracing this one, or 0
};

// The probes of this process: the environment, the platform this file was
// built for and `CoreSync::publicUnwinderLocked`, `eco::callCensusEnabled`,
// `eco_signal_reserve`, `probeSampleTimer` and TracerPid of
// /proc/self/status.
TierProbes processTierProbes();

// Resolves the policy of a run and, when it is `Off`, the reason in `why`
// (`None` when it is `On`). `requested` decides unless it is `Default`; then
// ECO_RUN_TIER (`off` or `on`; anything else returns `Off` with `error` set to
// "ECO_RUN_TIER: expected off or on, got '<v>'"); then `Off` with reason
// `Default`. A policy that would be on is turned off, in this order, when the
// platform is not Linux x86-64 or its public libunwind takes no FDE-cache
// lock (`Platform`), the run is not lazy (`Eager`), `baseLevel` is already
// `kTierUpLevel` or above (`Level`), `threads` is below 2 (`OneThread`), the
// call census is on (`Census`), the sample signal cannot be reserved or a
// sample timer cannot be created (`Timer`), or a tracer is attached
// (`Debugger`). The signal, timer and tracer probes run only when the policy
// would otherwise be on.
TierPolicy resolveTierPolicy(TierPolicy requested, bool lazy, unsigned baseLevel, unsigned threads,
                             std::string &error, TierOff &why);

// `resolveTierPolicy` with the answers in `probes`.
TierPolicy resolveTierPolicyWith(TierPolicy requested, bool lazy, unsigned baseLevel,
                                 unsigned threads, const TierProbes &probes, std::string &error,
                                 TierOff &why);

// Returns theta in nanoseconds: `requested` when set, else ECO_RUN_TIER_HOT_MS
// (a whole number of milliseconds from 0 to kTierHotMsMax; anything else
// returns `kTierHotCpu` with `error` set to "ECO_RUN_TIER_HOT_MS: expected a
// whole number of milliseconds, got '<v>'"), else
// `kTierHotCpu`. The one reader of the variable.
uint64_t resolveTierHotNs(std::optional<uint64_t> requested, std::string &error);

// Parses the value of ECO_RUN_TIER_HOT_MS into `ms`; false when it is not a
// whole number from 0 to kTierHotMsMax.
bool parseTierHotMs(const std::string &text, uint64_t &ms);

/**
 * Which eligible units a forced run tiers (`LazyEngineOptions::tierSelect`).
 * Anything but `All` fixes the set for the run: hot detection queues nothing.
 * No shipped host sets it; the test hosts do (EcoTierTesting.h).
 */
struct TierSelection {
    enum class Kind : uint8_t {
        All,     // every eligible unit
        Half,    // every second eligible unit in id order, starting with the first
        Heads,   // the units whose head's public name is in `heads`
    };
    Kind kind = Kind::All;
    std::vector<std::string> heads;
};

/**
 * What a run's tiering came to, copied by `LazyEngine::finishForExit` on its
 * first call into one process-wide record. A host's check at exit reads it
 * here because the engine may already be destroyed then (the test hosts'
 * `tierTestCheck`, EcoTierTesting.h). `filled` is false until an engine
 * finished.
 */
struct TierTestSnapshot {
    bool filled = false;
    bool ran = false;            // tiering was on when main started
    bool mainStarted = false;
    bool sync = false;           // `LazyEngineOptions::tierSync`
    bool drained = false;        // a drain was asked for
    bool drainTimedOut = false;
    uint64_t eligible = 0;       // units that may tier (`tier_eligible`)
    uint64_t queued = 0, published = 0, abandoned = 0, cancelled = 0;
    uint64_t entries = 0, firstCallsTier0 = 0;
};

// The record (a copy), and the engine's store.
TierTestSnapshot tierTestSnapshot();
void setTierTestSnapshot(const TierTestSnapshot &snapshot);

} // namespace eco::jit

#endif // ECO_TIERING_H
