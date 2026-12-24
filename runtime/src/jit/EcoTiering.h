//===- EcoTiering.h - eco-run's tiering constants and policy --------------===//
//
// Compiling a program at a high optimisation level makes it start slowly, and
// compiling it at a low one makes it run slowly. Tiering gives a run of the JIT
// both: it starts at a low level, and compiles again, at a higher one, only the
// parts in which the program turns out to be busy. The scheduler, the engine and
// the lowering must agree on how that is done, and this header is where the
// numbers, modes and decisions they share are kept.
//
// The JIT compiles a program in units, normally of one or more functions. Lowering a unit turns it into an object
// file, and publishing it links the object and makes its code callable. A function is normally reached through its
// slot, a word that holds the address of its current body. Tier 0 is the code at the level the run starts with, its
// base level. Tier 1 is the same functions at `kTierUpLevel`. Publishing a unit at tier 1 normally points its slots
// at the new bodies, while calls already running continue in the old ones.
//
// The rest of the header follows from five questions:
//
// - Does the run tier at all? `TierPolicy` is the answer and `TierOff` the reason
//   for a no. Tiering must be asked for, and it needs Linux x86-64, a base level
//   below `kTierUpLevel`, functions compiled on their first call, and at least two
//   compile threads.
// - Which units may tier? `tierEligible` decides that from the unit plan.
// - Which of them are hot, that is, busy enough to be lowered again? A detector
//   finds out while the program runs. The default one, `TierDetect::CountLoops`,
//   counts, and its threshold is `kTierHotCalls`. A sampling one measures CPU
//   time, and its threshold is called theta. A theta of 0 means forced mode, under
//   any detector: every eligible unit is hot as soon as it is published and `main`
//   has started, unless a `TierSelection` narrows the set.
// - What may tier-1 work cost? The limits on threads, memory and code space are meant to
//   keep it from holding up the program's first calls.
// - How does a long-running loop reach tier-1 code? Its function is not called
//   again, so the slot does not help. Loop swapping (`TierSwap`) moves a running
//   loop from tier 0 to tier 1.
//
// The environment variables named `ECO_RUN_TIER_TEST_*` are read only by test hosts
// (`EcoTierTesting.h`). They are read after `ECO_RUN_TIER_SWAP` and
// `ECO_RUN_TIER_PROFILE`, and the two that set the same things win.
//
// The header includes nothing of LLVM or MLIR and must stay so, because components
// that use neither include it, such as `EcoHotSampler`.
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

/// The optimisation level of every tier-1 lowering.
///
/// A tier-1 unit module is also extracted from the program with the split facts of
/// this level: the whole-program facts that say, among other things, which small
/// functions are copied into a unit so that they can be inlined.
inline constexpr unsigned kTierUpLevel = 2;

/// The name under which building the split facts of `kTierUpLevel` is announced to
/// the host's `CompileThreadHooks::unitBegins`.
///
/// The build is work of a compile thread but belongs to no unit. The name lets a
/// report of a crash in it say what the thread was doing.
inline constexpr const char kTierSplitFactsName[] = "<tier split facts>";

/// The free bytes that a tier-1 link must leave in the code slab, the block of memory
/// of fixed size that holds the JIT's code and its data.
///
/// The engine refuses to link a tier-1 object or a loop entry that could leave less.
/// Tier-1 code therefore never takes the last of the room that first calls need.
inline constexpr uint64_t kTierSlabReserve = 64ull << 20;

/// A text that the engine's error contains when it refuses a link because of
/// `kTierSlabReserve`. Other text may come before it.
///
/// The engine searches the error for it. A tier-1 object from the object cache that
/// was refused for this reason is not at fault, so its cache entry is kept.
inline constexpr const char *kTierSlabReserveRefusal = "the code slab's tier reserve: ";

/// The number of the real-time signal that the sampling detector uses.
///
/// It is `eco::platform::kSampleSignal`, repeated so that this header needs no
/// platform header. `EcoTiering.cpp` checks that the two agree.
inline constexpr int kTierSampleSignal = 61;

/// The interval of the sampling detector's timer, in CPU time of the program's
/// thread, and so the unit in which samples are weighed.
///
/// It is not the time between two signals. The design assumes that Linux checks a
/// thread's CPU-time timer only at the scheduler tick. With a period shorter than the
/// tick there is then at most one signal per tick, and its overrun count says how many
/// further periods have passed. A sample therefore stands for `1 + overrun` periods. A
/// shorter period would give neither more signals nor a finer resolution, and one
/// longer than the tick would give fewer signals.
inline constexpr std::chrono::nanoseconds kTierSamplePeriod = std::chrono::milliseconds(1);

/// The default theta: the sampled CPU time of the program's thread inside one unit
/// at which a sampling detector finds the unit hot.
///
/// The time is the sum of what the unit's samples stand for. `resolveTierHotNs` says
/// how a run gets another value.
inline constexpr std::chrono::nanoseconds kTierHotCpu = std::chrono::milliseconds(10);

/// The number of entries in the ring that carries samples from the signal handler to
/// the monitor thread. It must be a power of two.
///
/// A sample that finds the ring full is dropped and counted.
inline constexpr uint32_t kTierSampleRing = 4096;

/// How often the monitor thread asks the detector which units have become hot, unless
/// a test host sets another period.
inline constexpr std::chrono::nanoseconds kTierMonitorPeriod = std::chrono::milliseconds(10);

/// The largest value that `ECO_RUN_TIER_HOT_MS` may have, in milliseconds. It is one
/// hour.
inline constexpr uint64_t kTierHotMsMax = 3'600'000;

/// How a run finds its hot units.
///
/// A counting detector adds counting to the tier-0 code of the units that may tier, and
/// the monitor thread reads the counts. It needs no signal and no timer. `Count` counts
/// the entries to a unit's functions, and `CountLoops` counts loop iterations as well.
///
/// The sampling detector, `Sample`, interrupts the program's thread with a signal, driven
/// by a timer on that thread's CPU time.
///
/// `Both` samples and counts as `Count` does, and `BothLoops` samples and counts as
/// `CountLoops` does. A unit is hot when either finds it so. If the sampler cannot start
/// its timer, the run goes on with counting alone.
///
/// Every shipped host uses `kDefaultTierDetect`. The other values are for test hosts.
enum class TierDetect : uint8_t { Sample, Count, CountLoops, Both, BothLoops };

/// The detector of a run whose host does not choose one.
inline constexpr TierDetect kDefaultTierDetect = TierDetect::CountLoops;

/// Returns "sample", "count", "count-loops", "both" or "both-loops". The text is
/// static.
const char *tierDetectName(TierDetect d);

/// Parses a name that `tierDetectName` returns into `out`. For any other text, returns
/// false and leaves `out` alone.
bool parseTierDetect(const std::string &text, TierDetect &out);

/// Returns whether detector `d` counts, alone or beside sampling.
constexpr bool tierDetectCounts(TierDetect d) { return d != TierDetect::Sample; }
/// Returns whether detector `d` counts loop iterations.
constexpr bool tierDetectCountsLoops(TierDetect d) {
    return d == TierDetect::CountLoops || d == TierDetect::BothLoops;
}
/// Returns whether detector `d` samples, alone or beside counting.
constexpr bool tierDetectSamples(TierDetect d) {
    return d == TierDetect::Sample || d == TierDetect::Both || d == TierDetect::BothLoops;
}

/// How a run moves loops that are already running from tier-0 to tier-1 code.
///
/// A swap site is a check on the back edges of a loop in tier-0 code. A loop entry is
/// tier-1 code that continues the function from the start of that loop. When a site
/// finds that its loop's entry is armed, which means that the entry is linked and its
/// address is stored for the site, the running call jumps there. Only some loops
/// can take part; they are called admitted here.
///
/// Swapping happens only in a run that tiers from base level 0, and only units that may
/// tier have swap sites. `Off` turns it off. Without a test host, only `Off` and `Lazy` can
/// be chosen.
///
/// In the eager modes, except `Check`, a unit's tier-1 object holds the entries of all its
/// admitted loops, and they are armed together:
/// - `On`: a unit is armed when it is published at tier 1, if the loops of its two objects
///   agree. A running loop then moves at its next back edge.
/// - `Only`: as `On`, but the slots keep their tier-0 bodies, so that tier-1 code is reached
///   only from loops. A test host allows it only in sync mode, where a unit normally gets to
///   tier 1 before the first call of it goes on.
/// - `Check`: tier-0 code has the swap sites, but tier-1 objects have no entries, so no loop
///   moves. It shows what the check costs.
///
/// In the lazy modes an entry is lowered as an object of its own when its loop asks for it.
/// Each loop has a loop word, in which, except in `LazyCheck`, the engine starts a countdown
/// when it publishes the unit at tier 1. Each pass over a back edge takes 1 off, and the pass that reaches 0
/// requests the entry:
/// - `Lazy`: the countdown starts at `kTierLoopRequestAfter`, unless a test host sets another
///   number. The loop goes on in tier-0 code until the entry is armed.
/// - `LazyOnly`: as `Lazy`, but the countdown starts at 1 by default, the slots keep their
///   tier-0 bodies, and a loop that has requested its entry waits until the entry is armed or
///   the engine gives up on it. It does not wait if the monitor thread, which sees the
///   requests, could not start. A test host allows it only in sync mode and with a detector
///   that counts.
/// - `LazyCheck`: tier-0 code has the lazy swap sites, but no countdown is started. It shows
///   what the lazy check costs.
enum class TierSwap : uint8_t { Off, Check, On, Only, Lazy, LazyCheck, LazyOnly };

/// Returns whether `s` is one of the lazy modes.
constexpr bool tierSwapLazy(TierSwap s) {
    return s == TierSwap::Lazy || s == TierSwap::LazyCheck || s == TierSwap::LazyOnly;
}

/// Returns "off", "check", "on", "only", "lazy", "lazy-check" or "lazy-only". The text
/// is static.
const char *tierSwapName(TierSwap s);

/// Parses a name that `tierSwapName` returns into `out`. For any other text, returns
/// false and leaves `out` alone.
bool parseTierSwap(const std::string &text, TierSwap &out);

/// The loop-swapping mode that `resolveProductTierSwap` gives when
/// `ECO_RUN_TIER_SWAP` is not set. Hosts that do not call that function leave loop
/// swapping off unless they set a mode.
inline constexpr TierSwap kDefaultTierSwap = TierSwap::Lazy;

/// Reads the switch `ECO_RUN_TIER_SWAP` into `out`: `Off` for `off`, `Lazy` for `lazy`,
/// and `kDefaultTierSwap` if it is not set.
///
/// For any other value, including an empty one, returns false, leaves `out` alone and
/// sets `error` to a message for the user. Otherwise `error` is left alone.
bool resolveProductTierSwap(TierSwap &out, std::string &error);

/// Whether the target profile is on when `ECO_RUN_TIER_PROFILE` is not set, in a host
/// that calls `resolveProductTierProfile`.
///
/// The target profile is recorded by tier-0 code: which functions the calls through
/// closures reach, and how often. The tier-1 code of the unit then tests for the
/// common targets and calls them directly. It is recorded only in a run that tiers from
/// base level 0. Hosts that do not call the function leave it off unless they set it.
inline constexpr bool kDefaultTierProfileOn = true;

/// Reads the switch `ECO_RUN_TIER_PROFILE` into `on`: true for `on`, false for `off`,
/// and `kDefaultTierProfileOn` if it is not set.
///
/// For any other value, including an empty one, returns false, leaves `on` alone and
/// sets `error` to a message for the user. Otherwise `error` is left alone.
///
/// The variable itself is not part of the key that cached objects are stored under. It
/// need not be, because it only selects fields of the lowering requests, and those are
/// in the key.
bool resolveProductTierProfile(bool &on, std::string &error);

/// The number that a loop word counts down from under `TierSwap::Lazy`.
///
/// After its unit's tier-1 publication, a loop that is still running tier-0 code
/// requests its entry at this many passes over its back edges. Calls that start later
/// normally run tier-1 code already, so an entry is worth making only for a loop that
/// goes on for long.
inline constexpr uint64_t kTierLoopRequestAfter = 4096;
/// The largest number a loop word may count down from. It is one less than
/// `kLoopWordNever`, because a loop word of that value or more is not a countdown.
inline constexpr uint64_t kTierLoopRequestAfterMax = 65534;

/// The count at which a counting detector finds a unit hot.
///
/// It is the number of entries to the unit's functions, plus the loop iterations if the
/// detector counts them. The value is a compromise. A lower one lowers many more units
/// again and lengthens their queue, and a higher one leaves busy units at tier 0 for
/// longer. Only a test host sets another value for the whole run, but
/// `kProfileLowBarDivisor` lowers it for some units.
inline constexpr uint64_t kTierHotCalls = 102400;

/// The number that the counting threshold is divided by for a unit that the run profile
/// predicts to be hot.
///
/// The run profile is a record, kept in the cache, that says which units were hot in
/// earlier runs. The lowered threshold is at least 1.
inline constexpr uint64_t kProfileLowBarDivisor = 16;

/// The largest counting threshold a host may set. A count is not expected to reach it,
/// so a test host can use it to run counting code without any unit becoming hot.
inline constexpr uint64_t kTierHotCallsMax = 1ull << 62;

/// The largest number of threads that `tierThreadCount` sets aside for tier-1 lowering,
/// and so the most tier-1 lowerings that those threads run at once.
inline constexpr unsigned kTierThreadsMax = 2;

/// The time limit, in milliseconds, of a compile thread's wait when only the loading of
/// the program's module holds up its tier-1 work. After the wait it checks again.
///
/// The module may still be loading in the background when a unit becomes hot, and the
/// end of the load wakes no compile thread.
inline constexpr unsigned kTierModulePollMs = 10;

/// The largest number of operations, as `Unit::ops` counts them, in a unit that may
/// tier.
///
/// A program that exits may have to wait for a tier-1 lowering in progress, and a
/// larger unit takes longer. The value is a compromise between that wait and leaving
/// large busy functions at tier 0.
inline constexpr uint64_t kTierMaxUnitOps = 8192;

/// The memory, in bytes, that one tier-1 lowering is assumed to take when deciding
/// whether it may start.
///
/// A lowering taken from a tier-1 queue starts only if the memory reading covers this,
/// `kSpeculationMemoryFloor` and the jobs already running in the background. In sync mode
/// (see `TierTestSnapshot::sync`) a unit published after `main` has started does not go
/// through a queue, and is lowered without this check. The value is that of
/// `kSpeculativeJobBytes`, which `EcoTiering.cpp` checks.
inline constexpr uint64_t kTierJobBytes = 32ull << 20;

/// The memory, in bytes, that building the split facts of `kTierUpLevel` is assumed to
/// take. It takes the place of `kTierJobBytes` in the same check, which is likewise not made
/// when the build is started by a unit that did not go through a queue.
inline constexpr uint64_t kTierFactsBytes = 160ull << 20;

/// Returns how many compile threads a run sets aside for tier-1 lowering.
///
/// `threads` is the number of compile threads, `speculative` how many of them lower
/// units ahead of their first call once `main` has started, and `cpus` the number of
/// CPUs. The result is at most `kTierThreadsMax`, and at most the number of threads left
/// besides thread 0 and the speculative ones. It is also at most the number of CPUs left
/// after two and one for each speculative thread, but that limit is never below 1.
///
/// For a result of k, they are normally the threads numbered `speculative + 1` to
/// `speculative + k`. If the result is 0 and there is a speculative thread, tier-1 work
/// is done by a speculative thread instead, one job at a time, when it has no
/// speculative job it may start. This is called the fallback.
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

/// Returns whether a unit may tier, which means that it may be lowered again at
/// `kTierUpLevel` in a run that tiers.
///
/// `ops` is the unit's number of operations. `pinned` says that it holds a function that
/// cannot be compiled on its first call. `isData` says that it is the data unit, which
/// holds the program's global data and no functions. The units that run first, those of
/// the program's initialisation and of `main`, get no special treatment.
constexpr bool tierEligible(uint64_t ops, bool pinned, bool isData) {
    return !isData && !pinned && ops <= kTierMaxUnitOps;
}

/// Whether a run tiers. `Default` means that this is not decided yet, and
/// `resolveTierPolicy` never returns it.
enum class TierPolicy : uint8_t { Default, Off, On };

/// The policy of an `eco-run` that is given an explicit level, `-O<n>`, when neither its
/// command line nor `ECO_RUN_TIER` decides.
///
/// Without `-O<n>` such a run asks for tiering instead (see `run::chooseRunLevel`).
/// `resolveTierPolicy` does not use this constant: for it, undecided means `Off`.
inline constexpr TierPolicy kDefaultTierPolicy = TierPolicy::Off;

/// Returns "default", "off" or "on". The text is static.
const char *tierPolicyName(TierPolicy p);

/// Parses "off" or "on" into `out`. For any other text, "default" included, returns
/// false and leaves `out` alone.
bool parseTierPolicy(const std::string &text, TierPolicy &out);

/// Why tiering is off in a run.
///
/// `resolveTierPolicy` gives most of the reasons. `CoreSync` comes from `tierPreflight`
/// or from the engine, which can also turn tiering off for some of the other reasons.
enum class TierOff : uint8_t {
    None,        ///< Tiering is on.
    Default,     ///< Nobody asked for it.
    Flag,        ///< The host asked for `Off`, as `eco-run --tier=off` does.
    Environment, ///< `ECO_RUN_TIER` is `off`, or has a value that is not allowed.
    Level,       ///< The base level is already `kTierUpLevel` or higher.
    Eager,       ///< Every unit is lowered before `main`.
    /// Not Linux x86-64, or the build has not recorded that the public libunwind locks its
    /// cache (see `CoreSync::publicUnwinderLocked`).
    Platform,
    OneThread,   ///< There is only one compile thread.
    CoreSync,    ///< The process cannot use the cross-core barrier (see `CoreSync::registerProcess`).
    /// A sampling detector cannot have its signal, or `TierDetect::Sample` cannot have its
    /// timer. The engine also gives this reason when it turns tiering off because the
    /// detector failed to start. It does not do that in forced or sync mode.
    Timer,
    Census,      ///< The call census, a diagnostic mode of the lowering, is on.
    /// Another process traces this one, as a debugger does, so this process would
    /// stop at every sample. Only a sampling detector is refused for this.
    Debugger,
};

/// Returns the text for `why` that `eco-run --verbose` prints between the brackets of
/// "tier: off (...)". It is empty for `None`. The text is static.
const char *tierOffName(TierOff why);

/// What `resolveTierPolicyWith` needs to know about the process. A test can supply its
/// own answers.
///
/// Each function pointer is a question that is asked only when tiering would otherwise be
/// on. A null one is not asked and rules nothing out.
struct TierProbes {
    /// The value of `ECO_RUN_TIER`, or null if it is not set. It is not owned, and must stay
    /// valid while the probes are used.
    const char *environment = nullptr;
    /// Whether this is Linux x86-64 with a public libunwind known to lock its cache.
    bool platform = false;
    bool census = false;                 ///< Whether the call census is on.
    /// Reserves `kTierSampleSignal` for the runtime, and returns whether it is reserved. The
    /// reservation lasts for the life of the process.
    bool (*reserveSignal)() = nullptr;
    /// Returns whether a sample timer can be created on the calling thread.
    bool (*timer)() = nullptr;
    /// Returns the process id of the process that traces this one, or 0 if there is none.
    long (*tracerPid)() = nullptr;
};

/// Returns the probes of this process, with every question set.
///
/// `environment` points into the process's environment, so it is valid until the
/// environment is changed. `tracerPid` also gives 0 where it cannot find out.
TierProbes processTierProbes();

/// Returns `probes` without the questions that do not matter to detector `d`.
///
/// A detector that only counts uses no signal and no timer, so it asks none of the three,
/// and `TierOff::Timer` and `TierOff::Debugger` cannot come from its probes. `Both` and
/// `BothLoops` do not ask about the timer, because they can go on without the sampler.
TierProbes tierProbesFor(TierDetect d, TierProbes probes);

/// Decides whether this process may tier a run, as `resolveTierPolicyWith` does, with the
/// probes of the process that matter to `detect`.
TierPolicy resolveTierPolicy(TierPolicy requested, bool lazy, unsigned baseLevel, unsigned threads,
                             std::string &error, TierOff &why,
                             TierDetect detect = kDefaultTierDetect);

/// Registers the process for the cross-core barrier, and returns `None`, or `CoreSync` if
/// the barrier cannot be used.
///
/// Without it, slots cannot be redirected while the program runs, so the run cannot tier
/// (see `CoreSync::registerProcess`). A further call returns the same answer.
/// `resolveTierPolicy` does not ask this. A host that chooses the base level by whether the
/// run tiers should call it before it chooses. Otherwise a refusal found later would leave
/// the whole run at the low level meant for tier 0.
TierOff tierPreflight();

/// Decides whether a run tiers. Returns `On` or `Off`, and sets `why` to the reason, which
/// is `None` for `On`.
///
/// `requested` decides unless it is `Default`. Then `probes.environment` decides, and if
/// that is null the result is `Off`. If the environment is asked and holds neither `off`
/// nor `on`, the result is `Off` and `error` is set to a message for the user. In every
/// other case `error` is left alone.
///
/// A run that asks for tiering is still refused for the first of these that applies:
/// - `Platform`: `probes.platform` is false. It comes first because runs off Linux x86-64
///   are not lazy either, and the platform is the reason worth showing.
/// - `Eager`: `lazy` is false, which means that units are not lowered on their first call.
/// - `Level`: `baseLevel` is `kTierUpLevel` or higher.
/// - `OneThread`: `threads`, the number of compile threads, is below 2.
/// - `Census`: `probes.census` is true.
/// - `Timer`: `probes.reserveSignal` or `probes.timer` is set and returns false.
/// - `Debugger`: `probes.tracerPid` is set and does not return 0.
TierPolicy resolveTierPolicyWith(TierPolicy requested, bool lazy, unsigned baseLevel,
                                 unsigned threads, const TierProbes &probes, std::string &error,
                                 TierOff &why);

/// Returns the run's theta in nanoseconds: `requested` if it is set, otherwise the value of
/// `ECO_RUN_TIER_HOT_MS`, otherwise `kTierHotCpu`.
///
/// 0 means forced mode, under any detector. Other values matter only to a sampling
/// detector. If the variable is read and `parseTierHotMs` does not accept it, the function
/// returns `kTierHotCpu` and sets `error` to a message for the user. Otherwise `error` is
/// left alone. Code that needs the variable's value should call this rather than parse the
/// variable itself.
uint64_t resolveTierHotNs(std::optional<uint64_t> requested, std::string &error);

/// Parses a value of `ECO_RUN_TIER_HOT_MS`, a whole number of milliseconds from 0 to
/// `kTierHotMsMax` written in at most seven decimal digits, into `ms`. For any other text,
/// returns false and leaves `ms` alone.
bool parseTierHotMs(const std::string &text, uint64_t &ms);

/// Which of the units that may tier do so in forced mode.
///
/// It is meant for test hosts, and for forced mode only. Any kind but `All` fixes the set
/// for the run: the detector's findings then cause no unit to be lowered again.
struct TierSelection {
    /// How the units are chosen.
    enum class Kind : uint8_t {
        All,   ///< Every unit that may tier.
        Half,  ///< Every second unit that may tier, in the order of the unit plan, from the first.
        Heads, ///< The units that may tier and whose head, their first function, is in `heads`.
    };
    Kind kind = Kind::All;
    /// The public names of the heads, used only with `Kind::Heads`. In a run that tiers,
    /// the engine cannot be created if one of them is not the head of a unit.
    std::vector<std::string> heads;
};

/// What the tiering of a run came to, for a test host to check when the process exits.
///
/// The engine may be destroyed by then, so the first call of its `finishForExit` stores
/// this record for the process (see `setTierTestSnapshot`). Most of the counts are copied
/// from the engine's `LazyTotals`.
struct TierTestSnapshot {
    bool filled = false;         ///< Whether an engine has stored the record.
    bool ran = false;            ///< Whether tiering was on when `main` started.
    bool mainStarted = false;
    /// Whether the run was in sync mode, in which a unit normally gets to tier 1 before the
    /// first call of it goes on.
    bool sync = false;
    bool drained = false;        ///< Whether the exit was to wait for the queued tier-1 work.
    bool drainTimedOut = false;  ///< Whether that wait reached its time limit.
    bool selection = false;      ///< Whether a `TierSelection` other than `All` was set.

    // Units
    uint64_t eligible = 0;       ///< Units that may tier.
    /// Counts of units over the run. `queued` counts the units ever chosen to be lowered at
    /// tier 1, not those still queued at the end. `published` counts those that reached tier 1,
    /// `abandoned` those given up, which need not have been queued, and `cancelled` those whose
    /// tier-1 work had begun and was stopped by the exit.
    uint64_t queued = 0, published = 0, abandoned = 0, cancelled = 0;

    /// `entries` counts first calls after `main` started that entered a tier-1 body, and one
    /// more if `main` itself started in one. `firstCallsTier0` counts, in sync mode, first
    /// calls that entered tier 0 although their unit should have been at tier 1.
    uint64_t entries = 0, firstCallsTier0 = 0;

    // Loop swapping
    TierSwap swap = TierSwap::Off; ///< Also `Off` if the engine was created with tiering off or a base level above 0.
    /// In order: the admitted loops in the tier-0 objects linked, the units those are in, the
    /// units armed, the units published at tier 1 but not armed although one of their objects
    /// had sites or entries, and the jumps made to loop entries. Units are armed, or refused,
    /// only in the eager modes.
    uint64_t swapSites = 0, swapUnits = 0, swapArmed = 0, swapRefused = 0, swaps = 0;
    /// The lazy modes. In order: the loops whose countdown was started, those whose request was
    /// seen, the entries lowered, armed, refused because the loop differed between the tiers,
    /// and failed, and the requests seen that did not end with an armed entry.
    uint64_t loopWanted = 0, loopRequested = 0, loopLowered = 0, loopArmed = 0, loopRefused = 0,
             loopFailed = 0, loopNotArmed = 0;
    /// Whether the waiting of `TierSwap::LazyOnly` was switched on as `main` started. It is
    /// false if the monitor thread had not started, and true does not mean that a loop waited.
    bool loopWait = false;
};

/// Returns a copy of the process's record, whose `filled` is false if none has been stored.
/// May be called from any thread.
TierTestSnapshot tierTestSnapshot();
/// Stores `snapshot` as the process's record, in place of any earlier one. May be called
/// from any thread.
void setTierTestSnapshot(const TierTestSnapshot &snapshot);

} // namespace eco::jit

#endif // ECO_TIERING_H
