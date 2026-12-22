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

// The name the host's `unitBegins` hook gets for the build of the tier-up
// level's split facts (`LazyEngine::prepareTier`), which is no unit's work:
// a crash in it reads "while lowering <tier split facts> (tier-up)" (SYS_011).
inline constexpr const char kTierSplitFactsName[] = "<tier split facts>";

// The free bytes of the code slab a tier-1 link must leave (HEAP_105):
// `LazyEngine::publishHot` refuses an object whose link would leave less, so
// tier-1 code never takes the room first calls need. Frozen by step 09 at
// step 03's value, not tuned: the compiler's self-compile links about 47 MiB
// of code in a 1536 MiB slab (its 2,409 tier-1 objects hold 3.5 MiB of code
// and 3.9 MiB of data before page rounding).
inline constexpr uint64_t kTierSlabReserve = 64ull << 20;

// How `LazyEngine::publishHot`'s refusal for the slab's tier reserve begins
// (after the "tier-1 object of unit <u> refused: " prefix). A cached tier-1
// object refused for it, or for a full slab, is not at fault and keeps its
// entry (JITC_001).
inline constexpr const char *kTierSlabReserveRefusal = "the code slab's tier reserve: ";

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
// resolution; a period above it lowers the signal rate. Step 05's value. The
// sampler is a test-host detector since user ruling U6 and step 09 did not
// tune it; step 10's decision round revisits sampling.
inline constexpr std::chrono::nanoseconds kTierSamplePeriod = std::chrono::milliseconds(1);

// Theta: the sampled CPU time of the mutator inside one unit (the sum of its
// samples' weights) at which the unit counts as hot, under a sampling
// detector (a test-host choice since user ruling U6). The value of ruling
// R-B1, not tuned by step 09: step 10's decision round revisits sampling
// (phase 6.5 found 4 ms or less the fair setting against counting).
// ECO_RUN_TIER_HOT_MS overrides it for a run.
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
 * How a run finds its hot units. `CountLoops` is the detector of every host
 * (`kDefaultTierDetect`, user ruling U6 of plans/eco-run-tiering.md; CGEN_108):
 * tier-0 code of the units that may tier counts its entries and its loop
 * iterations in a counter page, and the monitor reads the counts. No signal
 * and no timer is used. `Count` counts entries only. `Sample` is the sampler
 * of SYS_014 (a CPU-time timer on the mutator and signal 61). `Both` and
 * `BothLoops` run the sampler and a counting detector together (`Count`'s and
 * `CountLoops`'s counted tier-0 code): a unit is found hot when either gives
 * it a verdict (`EitherSource`, EcoUnitCounters.h). Anything but the default
 * is selected only by the test hosts, through `LazyEngineOptions::tierDetect`
 * (EcoTierTesting.h reads ECO_RUN_TIER_TEST_DETECT).
 */
enum class TierDetect : uint8_t { Sample, Count, CountLoops, Both, BothLoops };

// The detector of a run whose host names none: every shipped host.
inline constexpr TierDetect kDefaultTierDetect = TierDetect::CountLoops;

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

/**
 * Hot loop swapping (CGEN_109, HEAP_107; an experiment,
 * plans/eco-run-tiering-08x5-loop-swapping.md). `Off` in every shipped host;
 * a test host selects another through `LazyEngineOptions::tierSwap`
 * (EcoTierTesting.h reads ECO_RUN_TIER_TEST_SWAP). With tiering on at base
 * level 0:
 * - `Check`: tier-0 objects of units that may tier carry swap sites; tier-1
 *   objects carry no loop entries, so no unit is ever armed (the cost of the
 *   check alone);
 * - `On`: tier-1 objects carry loop entries too, and a published unit whose
 *   two lowerings agree is armed: a call running one of its admitted loops in
 *   tier-0 code moves into tier-1 code at the next back edge;
 * - `Only`: as `On`, but a tier-1 publication does not redirect the unit's
 *   slots, so tier-1 code is reached through transfers and through nothing
 *   else (the deterministic test leg; with sync mode every admitted loop
 *   transfers at its first back edge).
 *
 * The lazy modes (CGEN_110, HEAP_108,
 * plans/eco-run-tiering-11-lazy-loop-entries.md): tier-0 objects carry lazy
 * swap sites (one loop word per admitted loop) and tier-1 unit objects carry
 * no loop entries; an entry object is lowered for one loop when that loop
 * requests it:
 * - `LazyCheck`: no loop word is ever wanted (the cost of the lazy check);
 * - `Lazy`: at a unit's tier-1 publication each of its loop words is set to
 *   the countdown `kTierLoopRequestAfter`; the back edge that counts it to 0
 *   requests the loop's entry, which the engine lowers, links and arms;
 * - `LazyOnly`: as `Lazy` with a countdown of 1, the slots never redirected
 *   and the requesting back edge waiting until its entry is armed or refused
 *   (the deterministic test leg; needs sync mode and a counting detector).
 */
enum class TierSwap : uint8_t { Off, Check, On, Only, Lazy, LazyCheck, LazyOnly };

// Whether `s` is one of the lazy modes.
constexpr bool tierSwapLazy(TierSwap s) {
    return s == TierSwap::Lazy || s == TierSwap::LazyCheck || s == TierSwap::LazyOnly;
}

// Returns "off", "check", "on", "only", "lazy", "lazy-check" or "lazy-only".
const char *tierSwapName(TierSwap s);

// Parses one of the seven names into `out`; returns false for anything else.
bool parseTierSwap(const std::string &text, TierSwap &out);

// The loop-swap mode of every tiered run of the product eco-run (user ruling
// U13, 2026-12-20): lazy loop entries. Off in every other host unless set.
inline constexpr TierSwap kDefaultTierSwap = TierSwap::Lazy;

// The product switch ECO_RUN_TIER_SWAP: `off` or `lazy`; unset gives
// kDefaultTierSwap. Anything else returns false with `error` set to
// "ECO_RUN_TIER_SWAP: expected off or lazy, got '<v>'". A test host's
// ECO_RUN_TIER_TEST_SWAP, applied after it, overrides it.
bool resolveProductTierSwap(TierSwap &out, std::string &error);

// The tier-0 target profile and the guarded arms it feeds (CGEN_112,
// CGEN_113; plans/jit-runtime-opt-01-branch-hints-and-guarded-inlining.md
// P4): on in every tiered run of the product eco-run at base level 0 since
// user ruling U20 (2026-12-21), unless ECO_RUN_TIER_PROFILE=off. Every other
// host leaves it off unless it sets it.
inline constexpr bool kDefaultTierProfileOn = true;

// The product switch ECO_RUN_TIER_PROFILE: `off` or `on`; unset gives
// kDefaultTierProfileOn. Anything else returns false with `error` set to
// "ECO_RUN_TIER_PROFILE: expected off or on, got '<v>'". Run-only (the
// ECO_RUN_ prefix, JITC_002; plan 01 OQ3): the switch only selects request
// fields, and the tier-0 request's `profiling=` line and the tier-1
// request's `feedback=` line carry the difference into every key. A test
// host's ECO_RUN_TIER_TEST_PROFILE, applied after it, overrides it.
bool resolveProductTierProfile(bool &on, std::string &error);

// Plan 02's Design 13 rule (LB off while the tier-0 profile runs) was
// retired by the user's OD11 ruling (2026-12-21): LB runs beside the
// tier-0 profile. A unit LB tiers early snapshots a smaller profile; when
// that changes its feedback key, U21's feedback fallback (JITC_001) finds
// the object the last run built.

// The countdown of a lazy loop word (HEAP_108): a loop requests its entry at
// the `kTierLoopRequestAfter`-th tier-0 back edge after its unit's tier-1
// publication. Provisional (step 11's measurement checks it). At most
// `kTierLoopRequestAfterMax`, below the word's `never` value.
inline constexpr uint64_t kTierLoopRequestAfter = 4096;
inline constexpr uint64_t kTierLoopRequestAfterMax = 65534;

// The count (entries of a unit's bodies, plus loop iterations under
// `CountLoops`) at which a counting detector finds a unit hot. Calibrated on
// the development set against theta (`kTierHotCpu`) by the rule of
// plans/eco-run-tiering-06x5-counting-detector.md, Design 5. Frozen by step
// 09 (plans/eco-run-tiering-09-tuning.md, decision record): against 10,000,
// 30,000 and 300,000, one run each under `CountLoops`, no candidate was more
// than 2 % better. The compiler's self-compile took 108.3, 107.1, 106.3 (this
// value) and 107.2 s; lower thresholds tier 1.7 to 2.4 times the units for
// no gain and back the tier queue up; 300,000 saves 5 % of CPU but is 2.5 %
// slower on the benchmark suite's tuning half.
// ECO_RUN_TIER_TEST_HOT_CALLS overrides it in a test host.
inline constexpr uint64_t kTierHotCalls = 102400;

// The run profile's low bar (JitRunProfile, plans/jit-runtime-opt-02-cached-profiles.md Design
// 7): a unit the profile predicts hot is over at max(1, threshold / kProfileLowBarDivisor).
// Provisional, not tuned (the plan measures this one value).
inline constexpr uint64_t kProfileLowBarDivisor = 16;

// The largest threshold a test host may ask for: nothing reaches it, so
// counted tier-0 code runs and nothing tiers (the detector-only rows).
inline constexpr uint64_t kTierHotCallsMax = 1ull << 62;

// The most tier jobs lowered at once (HEAP_106): the effective number is
// `tierThreadCount`. Step 01's measured choice (ruling R-B2), frozen by step
// 09 without tuning: at the frozen threshold and cap the tier queue is not
// backed up (wait from verdict to job start: median 4 ms, 95th percentile
// 0.1 s on the compiler's self-compile with 2 tier threads).
inline constexpr unsigned kTierThreadsMax = 2;

// U21: while a tier job waits for the program's module (it loads in the
// background on a warm start) a tier thread with nothing else to do looks
// again this often; the load sends no notification (HEAP_106).
inline constexpr unsigned kTierModulePollMs = 10;

// A unit with more ops than this is never lowered again: its tier-1 emission
// would be the longest thing an exit may wait for (HEAP_106). Frozen by step
// 09 (plans/eco-run-tiering-09-tuning.md, decision record): the smallest of
// 8192, 32768 and no cap that beat step 00's 2048, and the larger two were no
// better. Against 2048 the benchmark suite is 3.0 to 3.6 % faster (one hot
// function of 8,036 ops, 2.6 times faster once it tiers) and the compiler's
// self-compile 0.7 to 1.7 % faster. The price: the longest single tier-1
// lowering seen rose from 0.15 s to 0.41 s on 12 CPUs, above the 0.25 s
// that step 00's rule (D7) allowed. 16 units of the compiler stay above it.
inline constexpr uint64_t kTierMaxUnitOps = 8192;

// Memory admission of one tier job, beside `kSpeculationMemoryFloor`: the
// value of `kSpeculativeJobBytes` (EcoSpeculation.h, measured at -O2), which
// EcoTiering.cpp checks.
inline constexpr uint64_t kTierJobBytes = 32ull << 20;

// Memory admission of the build of the tier-up level's split facts: step 00
// measured at most 158 MiB of resident growth on the compiler. Frozen by step
// 09 at that value, not tuned.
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

// The policy of an eco-run at an explicit -O<n> whose command line and
// environment give none (a run with no -O<n> tiers: `run::chooseRunLevel`).
// Test hosts never read it: for them an undecided policy is `Off`.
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
    Timer,         // the sample signal or the sample timer cannot be had (a sampling detector only)
    Census,        // ECO_CALL_CENSUS (step 06)
    Debugger,      // a tracer is attached: it would stop at every sample (a sampling detector only)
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

// The probes a run under detector `d` asks. A detector that counts alone
// (`Count`, `CountLoops`: the default) uses no signal and no timer, so the
// three sampler probes (`reserveSignal`, `timer`, `tracerPid`) are null and
// the reasons `Timer` and `Debugger` cannot arise. `Both` and `BothLoops` do
// not ask the timer (a sampler that cannot start leaves them counting alone).
TierProbes tierProbesFor(TierDetect d, TierProbes probes);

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
// would otherwise be on, and only under a sampling detector
// (`tierProbesFor`): the default detector counts and asks none of them.
TierPolicy resolveTierPolicy(TierPolicy requested, bool lazy, unsigned baseLevel, unsigned threads,
                             std::string &error, TierOff &why,
                             TierDetect detect = kDefaultTierDetect);

// What a run that would tier must have and can only learn by asking the
// kernel: registers the process for membarrier's SYNC_CORE command
// (`CoreSync::registerProcess`, idempotent; HEAP_105). Returns `None`, or
// `CoreSync` when the kernel or a seccomp filter refuses. The eco-run driver
// calls it before it chooses the base level of an --optimize run
// (`eco::run::chooseRunLevel`), so a refusal gives -O2 and never untiered
// -O0. The sample timer of a sampling detector is asked by
// `resolveTierPolicyWith` (`TierProbes::timer`), also before the level.
TierOff tierPreflight();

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
    bool selection = false;      // a forced run tiers only some eligible units (`TierSelection`)
    uint64_t eligible = 0;       // units that may tier (`tier_eligible`)
    uint64_t queued = 0, published = 0, abandoned = 0, cancelled = 0;
    uint64_t entries = 0, firstCallsTier0 = 0;
    // Loop swapping (CGEN_109): the mode, and what `LazyTotals` counted.
    TierSwap swap = TierSwap::Off;
    uint64_t swapSites = 0, swapUnits = 0, swapArmed = 0, swapRefused = 0, swaps = 0;
    // Lazy loop entries (HEAP_108): loop words wanted, requests seen, entry
    // objects lowered, armed, refused and failed, and seen requests that did
    // not end armed.
    uint64_t loopWanted = 0, loopRequested = 0, loopLowered = 0, loopArmed = 0, loopRefused = 0,
             loopFailed = 0, loopNotArmed = 0;
    bool loopWait = false;   // `LazyOnly`: the wait word was set when main started
};

// The record (a copy), and the engine's store.
TierTestSnapshot tierTestSnapshot();
void setTierTestSnapshot(const TierTestSnapshot &snapshot);

} // namespace eco::jit

#endif // ECO_TIERING_H
