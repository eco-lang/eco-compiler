//===- EcoUnitScheduler.h - Compile threads and unit states of the lazy JIT ===//
//
// The lazy JIT (plans/eco-run-jit-05-lazy-engine.md, Design 12) lowers and
// links units on compile threads, never on the mutator's stack (M33d). This
// is the LLVM-free half of the engine: the threads, the queues of units to
// make, each unit's state, the mutator's wait for a unit (`demand`), the
// totals of the run, and the exit handshake (`finishForExit`). What making a
// unit means is the engine's two callbacks: `Lower` (stages 1-2: an object
// in memory) and `Publish` (stage 3: link it and point its slots at it).
//
// A unit moves NotStarted -> InProgress -> Published | Failed, under the
// scheduler's mutex. With speculation (plans/eco-run-jit-06-speculative-
// lowering.md) a unit nobody has called yet may also be lowered ahead on an
// idle compile thread and kept as `Held`: InProgress (speculative) -> Held
// -> InProgress (publishing) -> Published. Lowering ahead never links: every
// unit is published by `Publish` on compile thread 0 after main, while the
// mutator waits for that unit, so links and publications keep the order of
// HEAP_102 (HEAP_103 JitSpeculativeLowering).
//
// Tiering (plans/eco-run-tiering-06-tier-scheduler.md, HEAP_106): beside its
// unit state every unit has a tier state. A published unit found hot is
// queued (`requestTierUp`), lowered again by a tier thread (`TierOptions::
// lower`: an idle compile thread above the speculative ones) and its object
// handed to compile thread 0, which alone links it (`TierOptions::publish`).
// A tier job is never a first call, a pause or a demand ordinal.
//
// The scheduler allocates nothing on the Elm heap and holds no lock the
// mutator or a collector needs while it runs compiled code (HEAP_102, M33e).
//
//===----------------------------------------------------------------------===//

#ifndef ECO_JIT_UNIT_SCHEDULER_H
#define ECO_JIT_UNIT_SCHEDULER_H

#include "EcoJITTypes.h"
#include "EcoTiering.h"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <span>
#include <vector>

namespace eco::jit {

// The automatic compile-thread count is min(available CPUs, this cap) (M35f;
// set by 06's SP-2).
constexpr unsigned kDefaultJitThreadsCap = 8;
// The largest `--jit-threads` value.
constexpr unsigned kMaxJitThreads = 256;
// Each compile thread's stack: MLIR translation, LLVM's optimiser and code
// generation recurse deeply on large functions, and platform defaults differ
// (static musl's is small).
constexpr size_t kCompileThreadStackBytes = 8u << 20;

/**
 * The state of one unit. `Held`: lowered ahead of its first call and kept,
 * not linked.
 */
enum class UnitState : uint8_t { NotStarted, InProgress, Held, Published, Failed };

/**
 * The kind of work a compile thread does for a unit.
 */
enum class WorkKind : uint8_t {
    Demand,        // lower then publish (after main only on thread 0 while speculating)
    Publish,       // publish a held unit, on thread 0
    Speculative,   // lower and hold, on threads 1..S; lowest priority
    TierUp,        // lower a published unit again (a tier thread), then link it (thread 0)
};

/**
 * The tier state of one unit, beside its `UnitState` (HEAP_106). A unit
 * leaves `Cold` once and never returns to it.
 */
enum class TierState : uint8_t {
    Ineligible,   // never lowered again: the data unit, a pinned unit, too many ops
    Cold,         // at tier 0 (or not made yet)
    Queued,       // found hot, waiting for a tier thread
    Lowering,     // a tier thread lowers it at the tier-up level
    Linking,      // lowered; waiting for compile thread 0, or being linked by it
    Hot,          // its slots hold its tier-1 bodies
    Abandoned,    // it stays at tier 0 for the run
    Cancelled,    // its tier job was stopped at exit
};

// Returns "ineligible", "cold", "queued", "lowering", "linking", "hot",
// "abandoned" or "cancelled".
const char *tierStateName(TierState s);

/**
 * How a `TierOptions::lower` or `TierOptions::lookup` call ended. `Deferred`
 * comes only from `lookup`: the unit's object was not found without the
 * module and nothing was kept, so the unit waits, parked, for the tier facts
 * (user ruling U21).
 */
enum class TierLowerResult : uint8_t { Lowered, Abandoned, Cancelled, Deferred };

/**
 * The state of one lazy loop site's entry job (HEAP_108,
 * plans/eco-run-tiering-11-lazy-loop-entries.md), beside its unit's tier
 * state, which stays `Hot` whatever the entry comes to. A site leaves `None`
 * once; the last five are final.
 */
enum class EntryState : uint8_t {
    None,        // not requested (or requested and not seen yet)
    Queued,      // seen requested, waiting for a tier thread
    Lowering,    // a tier thread lowers its entry object
    Linking,     // lowered; waiting for compile thread 0, or being linked by it
    Armed,       // its loop word holds the entry's address
    Refused,     // its tier-0 and tier-1 loop plans differ: nothing linked
    Failed,      // the lowering or the link failed (or an absorbed fatal error)
    Cancelled,   // stopped at exit
    Abandoned,   // stopped by `stopTiering`
};

// Returns "none", "queued", "lowering", "linking", "armed", "refused",
// "failed", "cancelled" or "abandoned".
const char *entryStateName(EntryState s);

/**
 * How a scheduler tiers (HEAP_106). The default tiers nothing.
 */
struct TierOptions {
    TierPolicy policy = TierPolicy::Off;   // resolved: Off or On
    // k: after main the first k compile threads above the speculative ones
    // (S+1 .. S+k) lower tier jobs, at most k at once.
    unsigned threads = 0;
    // With k == 0: a speculative thread lowers tier jobs, one at a time, when
    // speculation has no job for it.
    bool fallback = false;
    // Per unit (the data unit included): whether it may ever be lowered again.
    // A missing entry is not eligible.
    std::vector<uint8_t> eligible;
    // Every eligible unit is hot from its publication (units published before
    // main: from `markMainStarted`), in id order.
    bool forced = false;
    // Per unit, when not empty: only these are queued by the forced rule, and
    // `requestTierUp` refuses every unit (the set is fixed for the run).
    std::vector<uint8_t> select;
    // With `forced`: a unit published on a first call after main is lowered
    // and linked at tier 1 by the thread that published it, before the unit is
    // marked Published, so its first call already runs tier-1 code; units
    // published before main go through the tier queue and `markMainStarted`
    // waits for them. `requestTierUp` refuses every unit. For tests.
    bool sync = false;
    // Memory admission: may tier work that needs `bytes` start while
    // `running` background jobs (speculative and tier jobs, and the facts
    // build) run? Under the mutex: it must not block. Null: always.
    std::function<bool(unsigned running, uint64_t bytes)> admit;
    // Refreshes what `admit` reads; called without the mutex. Null: nothing.
    std::function<void()> refreshAdmission;
    // Called once on each tier thread, on that thread and without the mutex,
    // before its first tier work, when there are speculative threads (then a
    // tier thread never serves a first call): the engine lowers the thread's
    // priority here. Never called without speculative threads, and never on a
    // speculative thread under the fallback (it entered its own role).
    std::function<void()> enterTierRole;
    // Builds what every tier job needs (the engine: the split facts of the
    // tier-up level), once, on the first thread that has a tier job to take,
    // without the mutex, as work in flight. `cancel` is set by
    // `finishForExit`. False (or std::bad_alloc) stops tiering for the run
    // unless the scheduler is closing. Null: nothing to build.
    std::function<bool(const std::atomic<bool> &cancel)> prepare;
    // U21 (plans/jit-runtime-opt-01-branch-hints-and-guarded-inlining.md P6):
    // whether the program's module is there for `prepare`, which would wait for
    // it while holding a tier thread. Non-blocking, called under the mutex; once
    // true it is not asked again. Null: always. The facts are built only once it
    // is true; tier threads look again every kTierModulePollMs while a job waits.
    std::function<bool()> moduleReady;
    // U21: the part of a tier job that needs neither the module nor the facts
    // (the engine: its cache lookups through the program manifest), run instead
    // of `lower` for a job taken before the facts are prepared. Lowered: the
    // object is kept for `publish` as `lower`'s; Deferred: nothing kept, and the
    // unit goes back to Queued, parked (it holds no thread), until the facts
    // are prepared, then to the front of its class's queue in the order it
    // became hot; Abandoned and Cancelled as `lower`'s. Null: no job is taken
    // before the facts are prepared (the behaviour before U21).
    std::function<TierLowerResult(uint32_t unit, std::chrono::steady_clock::time_point queuedAt,
                                  const std::atomic<bool> *cancel)>
        lookup;
    // Lowers `unit` at the tier-up level and keeps the object for `publish`.
    // `queuedAt` is when the unit became hot. Once `cancel` is set it may
    // return Cancelled. std::bad_alloc counts as Abandoned. Never on compile
    // thread 0 outside sync mode.
    std::function<TierLowerResult(uint32_t unit, std::chrono::steady_clock::time_point queuedAt,
                                  const std::atomic<bool> *cancel)>
        lower;
    // Links and publishes the object `lower` kept for `unit`; false when the
    // unit stays at tier 0. Only on compile thread 0 (in sync mode: on the
    // thread that published the unit), never on a thread `enterTierRole` ran
    // on.
    std::function<bool(uint32_t unit)> publish;
    // Called under the mutex for each lowered unit whose object will never be
    // linked (dropped by `finishForExit` or `stopTiering`), with the state it
    // moved to: the engine frees the object and writes the log row. Null:
    // nothing.
    std::function<void(uint32_t unit, TierState state)> dropped;
    // Lazy loop entries (HEAP_108): the number of site ids (0: none);
    // `lowerEntry` lowers site `site`'s entry object of Hot unit `unit` on a
    // tier thread (as `lower`; `queuedAt` is when the request was seen);
    // `publishEntry` links and arms it on compile thread 0 and says how that
    // ended (Armed, Refused or Failed); `droppedEntry` is called under the
    // mutex for each site that ends in a state the engine did not report
    // (Cancelled, Abandoned, or Failed after an absorbed fatal error), after
    // `lowerEntry` returned Lowered or not. Entry jobs come before unit jobs
    // on tier threads and before unit links on thread 0. Null `lowerEntry` or
    // `publishEntry`: no entry is ever queued.
    uint32_t entrySites = 0;
    std::function<TierLowerResult(uint32_t unit, uint32_t site,
                                  std::chrono::steady_clock::time_point queuedAt,
                                  const std::atomic<bool> *cancel)>
        lowerEntry;
    std::function<EntryState(uint32_t unit, uint32_t site)> publishEntry;
    std::function<void(uint32_t unit, uint32_t site, EntryState state)> droppedEntry;
};

/**
 * How a `Lower` call ended.
 */
enum class LowerResult : uint8_t { Lowered, Failed, Cancelled };

/**
 * What a `Lower` call returns: its result and, for a lowered unit, the bytes
 * the engine keeps for it until it is published.
 */
struct LowerOutcome {
    LowerResult result = LowerResult::Failed;
    uint64_t heldBytes = 0;
};

/**
 * How a scheduler speculates (plans/eco-run-jit-06-speculative-lowering.md,
 * Design 3, 6 and 7). The default speculates nothing.
 */
struct SpeculationOptions {
    SpeculatePolicy policy = SpeculatePolicy::Off;   // resolved: Off or Plan
    unsigned speculativeThreads = 0;                 // S: threads 1..S speculate after main
    uint64_t heldBytes = 0;                          // no new job while this much is held (0: no limit)
    // Memory admission: may a new speculative job start while `running` run?
    // Called under the scheduler's mutex, so it must not block (read a cached
    // value). Null: always.
    std::function<bool(unsigned running)> admit;
    // Refreshes what `admit` reads (it may read files). Called by speculative
    // threads without the mutex: after each job and while a budget holds them
    // back. Null: nothing to refresh.
    std::function<void()> refreshAdmission;
    // Policy Refs: the unit reference graph (per unit, the units it refers
    // to), built once on speculative thread 1 after main starts, without the
    // mutex. Until it is built Refs takes nothing. The build counts as work in
    // flight: `finishForExit` sets `cancel` and waits for it to return (its
    // result is then dropped), so it should check `cancel` now and then.
    std::function<std::vector<std::vector<uint32_t>>(const std::atomic<bool> &cancel)> buildRefs;
    // Policy Refs, optional: the graph followed beyond the first step. Offers at
    // depth 1 (the references of a published unit or a seed) come from
    // `buildRefs`' graph; offers at depth 2 and beyond (the references of a unit
    // held at depth 1 or more) come from this one. Built right after `buildRefs`,
    // on the same thread and under the same rules (`cancel`, in flight). Null:
    // `buildRefs`' graph at every depth.
    std::function<std::vector<std::vector<uint32_t>>(const std::atomic<bool> &cancel)> buildDeepRefs;
    // Bounded speculation (plans/eco-run-jit-06-speculative-lowering.md, "Bounded
    // speculation (2026-12-17)"). Policy Refs offers a unit only within `reach` reference
    // steps of a unit a first call published (or a start-up unit or a seed); the first call
    // of a held unit offers its references afresh. Every policy starts no new job once the
    // quiet window has passed since the latest first call after main (until the first one,
    // speculation is armed): the window is `quiet`, or `quietPercent` % of the time from
    // main's start to that first call when that is longer. The next first call re-arms it.
    // The defaults bound nothing; the engine passes kSpeculationReach, kSpeculationQuiet and
    // kSpeculationQuietPercent (EcoSpeculation.h).
    uint32_t reach = UINT32_MAX;
    std::chrono::steady_clock::duration quiet = std::chrono::steady_clock::duration::max();
    unsigned quietPercent = 0;
    // Called once on each speculative thread, on that thread and without the mutex, before
    // it does any speculative work (the reference graph build or a job): the engine lowers
    // the thread's priority here. Null: nothing.
    std::function<void()> enterSpeculativeRole;
};

// The quiet window after a first call made `firstCallSinceMain` after main started:
// max(`quiet`, `quietPercent` % of `firstCallSinceMain`). A program that has kept reaching
// new code for longer keeps speculation armed for longer between its first calls.
constexpr std::chrono::steady_clock::duration
speculationQuietWindow(std::chrono::steady_clock::duration firstCallSinceMain,
                       std::chrono::steady_clock::duration quiet, unsigned quietPercent) {
    const auto share = firstCallSinceMain * quietPercent / 100;
    return share > quiet ? share : quiet;
}

// Whether speculative threads may start a new job `sinceFirstCall` after the latest first
// call: until the quiet window `window` has passed.
constexpr bool speculationArmed(std::chrono::steady_clock::duration sinceFirstCall,
                                std::chrono::steady_clock::duration window) {
    return sinceFirstCall < window;
}

// Whether policy Refs may offer a unit `depth` reference steps from a unit a first call
// published (depth 1: a unit it refers to).
constexpr bool withinSpeculationReach(uint32_t depth, uint32_t reach) { return depth <= reach; }

/**
 * What one call of `finishForExit` saw (the unit log's `exit` row).
 */
struct ExitWait {
    bool first = false;          // this call stopped the scheduler (later calls only wait)
    unsigned jobsWaited = 0;     // items in flight when it started
    uint64_t heldBytesDropped = 0;   // held objects never published
    std::chrono::steady_clock::duration wait{};
    // Tier work in flight when it started: tier jobs lowering, the facts
    // build, and compile thread 0's tier link.
    unsigned tierJobsWaited = 0;
};

/**
 * What became of a unit's speculation, for the unit log's `spec` column of
 * its `call:` row.
 */
enum class SpeculationNote : uint8_t {
    None,     // lowered on demand, never speculated
    Held,     // published from a held object
    Joined,   // a first call waited for its running speculative job
    Failed,   // its speculative job failed; it was lowered again on demand
};

/**
 * The totals of one run (07's lowering report, 01's rows).
 */
struct LazyTotals {
    using Duration = std::chrono::steady_clock::duration;
    uint64_t functions = 0, units = 0;   // the plan (stub object and data unit not counted)
    uint64_t unitsLowered = 0, functionsLowered = 0;
    Duration unitTime{};                 // sum of lowering-plus-link wall time of those units
    uint64_t opsPlanned = 0, opsLoweredBeforeMain = 0, opsLoweredAfterMain = 0;
    uint64_t unitsLoweredBeforeMain = 0, functionsLoweredBeforeMain = 0;
    uint64_t pauses = 0, pausesBeforeMain = 0;
    Duration pauseTotal{}, pauseTotalBeforeMain{}, pauseMax{};
    // Speculation (plans/eco-run-jit-06-speculative-lowering.md, Design 13).
    // 05's counts above keep their meaning for published units.
    uint8_t policy = 0;           // 0 off, 1 plan, 2 refs (resolved)
    uint16_t specThreads = 0;     // S
    uint32_t specLowered = 0;     // speculative jobs that produced a held unit
    uint32_t specUsed = 0;        // of those, published on a first call (held or joined)
    uint32_t specFailed = 0;      // speculative jobs that failed (recoverable)
    uint32_t specFatal = 0;       // speculative jobs that hit an LLVM fatal error (absorbed)
    uint32_t specCancelled = 0;   // stopped at exit
    uint64_t specNs = 0;          // lowering work of speculative jobs, summed over threads
    uint64_t specUnusedNs = 0;    // the part of specNs for held units not published when read
    uint64_t heldPeakBytes = 0;
    uint64_t exitWaitNs = 0;
    // Hot detection (plans/eco-run-tiering-05-hot-sampler.md, SYS_014),
    // filled by the engine from its hot source; 0 with tiering off and for a
    // source that takes no samples.
    uint64_t tierSamples = 0;          // sample signals attributed
    uint64_t tierSampledNs = 0;        // the mutator CPU they stand for
    uint64_t tierSamplesDropped = 0;   // samples lost to a full ring
    // Tier-up (plans/eco-run-tiering-06-tier-scheduler.md, HEAP_106). None of
    // it counts in the unit, pause or speculation totals above.
    uint8_t tierPolicy = 0;           // 1 when tiering was running as main started
    uint16_t tierThreads = 0;         // k (1 under the fallback)
    uint32_t tierQueued = 0;          // units queued
    uint32_t tierLowBarQueued = 0;    // of them, in class B (JitRunProfile's low bar)
    uint32_t tierLowered = 0;         // tier jobs that produced an object
    uint32_t tierPublished = 0;       // units that reached Hot
    uint32_t tierAbandoned = 0;       // units abandoned
    uint32_t tierCancelled = 0;       // tier jobs and lowered objects stopped at exit
    uint64_t tierNs = 0;              // wall time of lower + publish, summed over threads
    uint64_t tierFactsNs = 0;         // wall time of `prepare`
    uint64_t tierExitWaitNs = 0;      // from finishForExit to the last tier work in flight ending
    // U21: jobs `lookup` ran (before the facts were prepared), those it published,
    // and the units it parked, with their parked time (summed and longest; a unit
    // dropped at exit or by a stop counts until then).
    uint32_t tierLookups = 0;
    uint32_t tierLookupHits = 0;
    uint32_t tierParked = 0;
    uint64_t tierParkedNs = 0;
    uint64_t tierParkedMaxNs = 0;
    // Filled by the engine: first calls after main that returned a tier-1
    // body (plus 1 when eco_main's unit is Hot as main starts), and, in sync
    // mode, first calls of a unit of the sync set that returned a tier-0 body.
    uint64_t tierEntries = 0;
    uint64_t tierFirstCallsTier0 = 0;
    // Loop swapping (CGEN_109), filled by the engine, all 0 with it off:
    // swap sites in the tier-0 objects linked, the units those are in, units
    // armed, units published at tier 1 but not armed although one of their
    // two objects had sites or entries, and transfers taken.
    uint64_t tierSwapSites = 0;
    uint32_t tierSwapUnits = 0;
    uint32_t tierSwapArmed = 0;
    uint32_t tierSwapRefused = 0;
    uint64_t tierSwaps = 0;
    // Lazy loop entries (HEAP_108), 0 unless a lazy mode ran: sites wanted
    // and seen requested (the engine's), entry jobs queued, lowered, and how
    // they ended; the wall of lowering and linking them, summed; the latency
    // from a request seen to its entry armed (sum and maximum); and the text
    // of the entries linked.
    uint64_t tierLoopWanted = 0, tierLoopRequested = 0;
    uint32_t tierLoopQueued = 0, tierLoopLowered = 0, tierLoopArmed = 0, tierLoopRefused = 0,
             tierLoopFailed = 0, tierLoopCancelled = 0, tierLoopAbandoned = 0;
    uint64_t tierLoopNs = 0, tierLoopLatencyNsSum = 0, tierLoopLatencyNsMax = 0;
    uint64_t tierLoopTextBytes = 0;
    // The run profile (JitRunProfile, plans/jit-runtime-opt-02-cached-profiles.md Design 11),
    // filled by the engine, all 0 with it off: the own section's records and runs as read, units
    // predicted (LB vote), units seeded (SD), snapshots noted, units published with a key ready,
    // low-bar verdicts (class B), and the time from main to the join (0: not joined).
    uint32_t runProfRecords = 0, runProfRuns = 0, runProfPredicted = 0, runProfSeeded = 0;
    uint32_t runProfSnapshots = 0, runProfUnits = 0, runProfLowBarVerdicts = 0;
    uint64_t runProfJoinNs = 0;
};

// The requester of a unit no call asked for (start-up, pinned and eager
// units): the engine reports such a unit by its head.
constexpr uint32_t kNoRequester = UINT32_MAX;

// Returns the compile-thread count for a request of `requested` (0
// automatic: min(cpus, kDefaultJitThreadsCap), at least 1). `cpus` is the
// CPUs the process may use (the engine passes Elm::gc::availableCpus()); 0
// means the hardware threads.
unsigned effectiveJitThreads(unsigned requested, unsigned cpus = 0);

/**
 * The compile threads, the queues and the unit states of one engine.
 *
 * Destroying it stops the threads after the item each is working on and joins
 * them (a thread parked after an absorbed LLVM fatal error is detached);
 * units still queued are left as they are.
 */
class UnitScheduler {
public:
    // Stages 1-2 of `unit`, requested by function `requester` (kNoRequester
    // for start-up, pinned, eager and speculative units), for `reason`
    // (Demand for every queued item: the engine tells Start and Eager apart;
    // Speculative for a speculative job). For a non-speculative reason a
    // failure is reported by the callee and returns Failed; for Speculative
    // the callee reports nothing. `cancel` is non-null only for speculative
    // jobs; once it is set the callee may return Cancelled. Runs on compile
    // threads only.
    using Lower = std::function<LowerOutcome(uint32_t unit, uint32_t requester, LowerReason reason,
                                             const std::atomic<bool> *cancel)>;
    // Stage 3 of a lowered or held unit: links and publishes it (its slots
    // point at its bodies) and returns true; or reports the failure itself and
    // returns false. Runs on compile threads only (after main, while
    // speculating, on thread 0 only).
    using Publish = std::function<bool(uint32_t unit, uint32_t requester)>;

    // Starts `threads` compile threads (at least 1) with stacks of
    // `stackBytes` for `units` units, all NotStarted. `speculation` takes
    // effect at `markMainStarted`.
    // `tier` takes effect at `markMainStarted` too.
    UnitScheduler(uint32_t units, unsigned threads, size_t stackBytes,
                  const CompileThreadHooks &hooks, Lower lower, Publish publish,
                  SpeculationOptions speculation = {}, TierOptions tier = {});
    ~UnitScheduler();
    UnitScheduler(const UnitScheduler &) = delete;
    UnitScheduler &operator=(const UnitScheduler &) = delete;

    // Queues every unit of `units` that is NotStarted, with requester
    // `kNoRequester` (the engine names the unit's head), and waits until each
    // of them is Published or Failed. Returns false if one Failed. After
    // `finishForExit` it calls the after-exit handler instead.
    bool runAll(std::span<const uint32_t> units);

    // The mutator's wait (05 Design 8): returns once `unit` is Published. A
    // NotStarted unit is queued for lowering, a Held one for publishing; a
    // unit a speculative job is lowering is waited for (joined), so nothing is
    // lowered twice. Waits for ever on Failed (the failure ends the process).
    // For a unit not in flight after `finishForExit` it calls the after-exit
    // handler (JIT code ran after the engine stopped for exit). After main, a
    // demand of a unit not yet published is a first call: it re-arms the quiet
    // window of bounded speculation.
    void demand(uint32_t unit, uint32_t requester);

    // Sets what `demand` and `runAll` do when asked for a unit after
    // `finishForExit` (review finding F7); `what` names the request. The
    // default prints "eco JIT: <what> after the JIT stopped for exit" on
    // stderr and ends the process with `_Exit(125)`. The handler must not
    // return into the scheduler's caller: it is called without the mutex.
    void setAfterExitHandler(std::function<void(const char *what)> handler);

    // Runs `part(k)` once for every k in [0, count) on the compile threads,
    // before main (plans/eco-run-tiering-12-lazy-cached-startup.md, B1): the
    // calling thread takes parts itself until none is left, idle compile
    // threads take the others, and the call returns once every part ran.
    // Must be called on a compile thread (a unit's work), so that with one
    // compile thread every part runs on the caller. Returns false, running
    // nothing, after `markMainStarted` or once `finishForExit` began, or while
    // another call is running. `part` must not throw; parts on other threads
    // run with no unit state of their own (the callee sets what it needs).
    bool runPartsBeforeMain(uint32_t count, const std::function<void(uint32_t)> &part);

    // Returns `unit`'s state.
    UnitState state(uint32_t unit) const;

    // From now on lowered units count as after main, and with a speculation
    // policy thread 0 serves first calls and publications only while threads
    // 1..S lower units ahead.
    void markMainStarted();
    // Returns whether `markMainStarted` was called.
    bool mainStarted() const;

    // Puts `units` first in the speculative threads' order, once each (13's
    // seeding). Units not NotStarted when their turn comes are skipped.
    void seedSpeculation(std::span<const uint32_t> units);

    // Policy Refs (Design 5): offers the units `refs` that `unit` refers to,
    // at `depth`, for the demand ordinal `anchor`. Speculative threads take
    // the highest anchor first, then the smallest depth, then the smallest
    // unit id. The scheduler calls it itself when a unit is published (depth
    // 1, the anchor of the first call that published it; start-up units 0)
    // and when a speculative job ends Held (the job's anchor, depth + 1); those
    // take `refs` from the `buildRefs` graph at depth 1 and from the
    // `buildDeepRefs` graph, when given, deeper.
    // Nothing is offered at a depth beyond `SpeculationOptions::reach`.
    // Takes the mutex; a no-op for other policies.
    void noteReferences(uint32_t anchor, uint32_t depth, uint32_t unit,
                        std::span<const uint32_t> refs);

    // Sets the plan's totals.
    void setPlanTotals(uint64_t functions, uint64_t units, uint64_t ops);
    // Adds one made unit to the totals: its functions, ops and wall time.
    // Called by `Publish` before it returns.
    void recordUnit(uint64_t functions, uint64_t ops, LazyTotals::Duration time);
    // Adds one mutator pause (a resolve that had to wait).
    void recordPause(LazyTotals::Duration pause);
    // Returns a copy of the totals; safe on any thread at any time.
    LazyTotals totals() const;
    // Returns what speculation did for `unit` (for its `call:` row).
    SpeculationNote speculationNote(uint32_t unit) const;

    // Stops taking work and waits until nothing is in flight: queued items
    // and the speculative order are dropped, running speculative jobs that no
    // first call waits for are cancelled (they stop at their next cancellation
    // point), and a speculative job a first call joined still finishes and is
    // published. Idempotent; callable from any thread. Afterwards no compile
    // thread takes an item or ends until the scheduler is destroyed, a
    // `demand` for a unit not in flight blocks for ever, and nothing more is
    // recorded.
    ExitWait finishForExit();

    // On a compile thread whose current job is speculative and hit an LLVM
    // fatal error: marks the unit speculation-failed (or queues it for the
    // first call that waits for it), finishes the job and parks the thread for
    // ever. `beforePark(reason)` (when given) runs first, under the scheduler's
    // lock and before any of that is visible, so it must not call back into the
    // scheduler. Returns at once on any other thread, without calling it.
    void absorbFatalOnThisThread(void (*beforePark)(const char *reason) = nullptr,
                                 const char *reason = nullptr);

    // Returns the number of compile threads.
    unsigned threads() const { return (unsigned)threads_.size(); }

    // --- Tiering (HEAP_106) ---

    // Returns `unit`'s tier state. Any thread.
    TierState tierState(uint32_t unit) const;
    // `unit` was found hot: queues it for a tier job and returns true, when it
    // is Cold, its unit state is Published, main has started, tiering runs
    // (on, not stopped, not closing), and neither a selection nor sync mode
    // fixes the set. Otherwise returns false and changes nothing, so a unit
    // is queued at most once. The one way detection reaches the scheduler;
    // any thread, takes only the mutex.
    // `lowBar` (JitRunProfile, plans/jit-runtime-opt-02-cached-profiles.md Design 7): the verdict
    // came at the run profile's low bar, below the detector's full bar: the unit is queued in
    // class B, after every class-A unit (full-bar verdicts, FIFO); class B is FIFO too.
    bool requestTierUp(uint32_t unit, bool lowBar = false);
    // The run profile joined (Design 6, step 3): with `prepareEarly` the tier facts are built as
    // soon as a tier thread is free, before any unit is queued (the early facts, Open decision
    // 10). Any thread, takes only the mutex.
    void profileJoined(bool prepareEarly);
    // Lazy loop entries (HEAP_108): site `site` of `unit` was seen requested.
    // Queues its entry job and returns true when the site is None, `unit` is
    // Hot, main has started and tiering runs (on, not stopped, not closing);
    // allowed in sync mode and under a selection. When tiering stopped or the
    // scheduler is closing the site becomes Abandoned or Cancelled instead
    // (and false is returned). Otherwise false and nothing changes. Any
    // thread; takes only the mutex.
    bool requestLoopEntry(uint32_t unit, uint32_t site);
    // Site `site`'s entry state; any thread.
    EntryState entryState(uint32_t site) const;
    // Moves a Cold `unit` to Abandoned (the engine: its tier-0 lowering
    // changed an ABI); false when it was not Cold. Any thread.
    bool abandonTier(uint32_t unit);
    // Stops tiering for the run: every Queued unit and every lowered unit
    // compile thread 0 has not taken becomes Abandoned, no unit is queued
    // again, and no tier job starts. Jobs in flight finish. Idempotent.
    void stopTiering();
    // Whether tiering is on and not stopped.
    bool tieringRunning() const;
    // Waits until no tier work is queued or in flight (both queues empty, no
    // job lowering, no facts build, no link), or tiering stopped and nothing
    // is in flight; false when `limit` passed first. True at once with
    // tiering off.
    bool waitTierIdle(std::chrono::steady_clock::duration limit);
    // The tier jobs, facts builds and tier links in flight in this process,
    // over every scheduler. For a host's check at exit.
    static unsigned tierWorkInFlightForTest();

    // Returns the calling compile thread's number (0-based, per scheduler),
    // or -1 on any other thread.
    static int currentThreadNumber();

private:
    /**
     * One queued unit. A continuation finishes a speculative job a first call
     * joined: it is already counted in flight and is taken even after
     * `finishForExit` started.
     */
    struct Item {
        uint32_t unit;
        uint32_t requester;
        WorkKind kind;
        bool continuation = false;
    };

    void threadMain(int number);
    // Under mutex_: whether thread `number` may take an item now, and which.
    bool takeItem(int number, Item &out);
    // Under mutex_: the next unit a speculative thread lowers, or false;
    // `budgetBound` says a unit was available but a budget refused it (the quiet
    // window does not count: a first call ends it, with a notification).
    bool takeSpeculative(uint32_t &unit, bool &budgetBound);
    // Under mutex_: whether thread `number` is a speculative thread now.
    bool speculativeRole(int number) const;
    // Runs a Demand or Publish item (lock held on entry and exit).
    void runItem(std::unique_lock<std::mutex> &lock, const Item &item);
    // Runs a speculative job of `unit` (lock held on entry and exit).
    void runSpeculative(std::unique_lock<std::mutex> &lock, int number, uint32_t unit);
    // Under mutex_: noteReferences' work.
    void noteReferencesLocked(uint32_t anchor, uint32_t depth, uint32_t unit,
                              std::span<const uint32_t> refs);
    // Under mutex_: noteReferences of a unit's own references, when the graph
    // exists (depth and anchor as noteReferences says).
    void offerRefsLocked(uint32_t unit, uint32_t anchor, uint32_t depth);
    // Under mutex_: a speculative job of `unit` ended without an object
    // (failed or absorbed fatal): back to NotStarted, or on to a first call
    // that joined it.
    void speculationFailedLocked(uint32_t unit);

    // --- Tiering; all under mutex_ unless said ---
    // Whether tiering is on and not stopped.
    bool tierOn() const { return tier_.policy == TierPolicy::On && !tierStopped_; }
    // Whether thread `number` is a tier thread now: after main, one of the
    // first k threads above the speculative ones that is not parked.
    bool tierRole(int number) const;
    // Whether `unit` is eligible, Cold and admitted by the selection.
    bool tierCandidate(uint32_t unit) const;
    // Queues a candidate (Cold -> Queued).
    void queueTierLocked(uint32_t unit, bool lowBar = false);
    // Whether any tier unit job (class A or B, parked ones included) or entry job is queued.
    bool tierWorkQueuedLocked() const {
        return !tierQueue_.empty() || !tierLowQueue_.empty() || !entryQueue_.empty() ||
               !tierParked_.empty();
    }
    // U21: whether the program's module is there (`TierOptions::moduleReady`, asked until true).
    bool moduleThereLocked();
    // U21: the parked units leave the park: back to the front of their class's queue in the
    // order they became hot (`Requeue`, once the facts are prepared), Abandoned (`Abandon`, a
    // stop) or left Queued and never run (`Drop`, the exit). Their parked time is counted.
    enum class Unpark { Requeue, Abandon, Drop };
    void unparkLocked(Unpark how);
    // The speculative and tier jobs running and the facts build.
    unsigned backgroundRunning() const {
        return speculativeRunning_ + tierRunning_ + (tierPreparing_ ? 1u : 0u);
    }
    // Whether the facts build should start now on the calling thread;
    // `budgetBound` says only admission refused it.
    bool wantTierPrepare(bool &budgetBound) const;
    // Runs the facts build (lock held on entry and exit).
    void runTierPrepare(std::unique_lock<std::mutex> &lock);
    // The next tier job, or false; `budgetBound` says only admission refused
    // it. At most `limit` run at once.
    bool takeTier(uint32_t &unit, bool &budgetBound, unsigned limit);
    // Runs a tier job of `unit` on thread `number` (lock held on entry and exit).
    void runTier(std::unique_lock<std::mutex> &lock, int number, uint32_t unit);
    // Compile thread 0: links the front of the tier link queue (lock held on
    // entry and exit).
    void runTierLink(std::unique_lock<std::mutex> &lock);
    // Sync mode, on the thread that just published `unit` on a first call:
    // lowers and links its tier-1 object (lock held on entry and exit).
    void runTierSync(std::unique_lock<std::mutex> &lock, uint32_t unit);
    // One tier-thread turn of thread `number`: enters the role, builds the
    // facts or runs a job. Returns true when the thread should look for work
    // again at once (something ran or it waited out a budget), false when it
    // has nothing to do.
    bool tierTurn(std::unique_lock<std::mutex> &lock, int number, unsigned limit, bool enterRole);
    // Lazy loop entries: the next entry job (or false; `budgetBound` as
    // `takeTier`); runs one on thread `number`; compile thread 0 links the
    // front of the entry link queue; ends a site Cancelled or Abandoned (with
    // the count and `droppedEntry`).
    struct EntryJob {
        uint32_t unit = 0, site = 0;
        std::chrono::steady_clock::time_point queuedAt{};
    };
    bool takeEntry(EntryJob &job, bool &budgetBound, unsigned limit);
    void runEntry(std::unique_lock<std::mutex> &lock, int number, const EntryJob &job);
    void runEntryLink(std::unique_lock<std::mutex> &lock);
    void dropEntryLocked(const EntryJob &job, EntryState state);
    // stopTiering's work.
    void stopTieringLocked();
    // A piece of tier work in flight ended: the exit wait's end.
    void tierWorkEndedLocked();
    // Whether tier work is in flight.
    bool tierBusy() const { return tierRunning_ > 0 || tierPreparing_ || tierLinking_ > 0; }

    // runPartsBeforeMain's job while one runs, under mutex_.
    struct Parts {
        const std::function<void(uint32_t)> *part = nullptr;
        uint32_t count = 0, next = 0, done = 0;
    };
    Parts *parts_ = nullptr;
    // Under mutex_: takes the next part of `parts_` and runs it without the
    // mutex; returns false when none is left to take.
    bool runOnePart(std::unique_lock<std::mutex> &lock);
    mutable std::mutex mutex_;
    std::condition_variable queueCv_;   // a worker may take an item, or must stop
    std::condition_variable stateCv_;   // a unit changed state, or inFlight_ dropped
    std::deque<Item> publishQueue_, demandQueue_;
    std::vector<UnitState> states_;
    unsigned inFlight_ = 0;
    bool closing_ = false;    // finishForExit: take no more work
    bool stopping_ = false;   // destructor: threads end
    bool mainStarted_ = false;
    LazyTotals totals_;
    CompileThreadHooks hooks_;
    Lower lower_;
    Publish publish_;
    SpeculationOptions speculation_;
    std::function<void(const char *)> afterExit_;
    // Per unit, under mutex_ (Design 3): the job in progress is speculative;
    // a first call waits for it; who asked; its speculation failed; a first
    // call joined its speculative job; it was lowered ahead; its held bytes
    // and speculative lowering time.
    std::vector<uint8_t> speculative_, demanded_, specFailed_, joined_, specLowered_;
    std::vector<uint32_t> requester_;
    std::vector<uint64_t> heldBytesOf_, specNsOf_;
    uint32_t next_ = 0;                 // the `plan` cursor
    std::deque<uint32_t> seeds_;
    uint64_t heldBytes_ = 0, heldNs_ = 0;
    // Policy Refs: the graphs (once built: depth 1 and, when given, deeper),
    // the heap of offered units, the anchor and depth each unit was offered or
    // published with, the demand ordinals, and the units published before the
    // graphs existed.
    struct Offer {
        uint32_t anchor, depth, unit;
        // The heap's top is the highest anchor, then the smallest depth and id.
        bool operator<(const Offer &o) const {
            if (anchor != o.anchor) return anchor < o.anchor;
            if (depth != o.depth) return depth > o.depth;
            return unit > o.unit;
        }
    };
    std::vector<std::vector<uint32_t>> refs_, deepRefs_;
    bool deepRefsBuilt_ = false;   // buildDeepRefs was given and its graph is deepRefs_
    bool refsReady_ = false, refsBuilding_ = false;
    std::atomic<bool> refsCancel_{false};   // set by finishForExit while the graph is built
    std::vector<Offer> heap_;
    std::vector<uint32_t> anchorOf_, depthOf_;
    uint32_t demandOrdinal_ = 0;
    std::vector<std::pair<uint32_t, uint32_t>> publishedBeforeRefs_;   // (unit, anchor)
    unsigned speculativeRunning_ = 0;
    // Main's start, whether a first call (a demand of a unit not yet published)
    // came after it, and the latest one: the quiet window counts from there.
    std::chrono::steady_clock::time_point mainStartedAt_{}, lastFirstCall_{};
    bool firstCallSeen_ = false;
    // Tiering (HEAP_106), under mutex_: the options, each unit's tier state
    // and when it was queued, the units to lower (FIFO) and the lowered units
    // compile thread 0 links (FIFO), the tier jobs lowering, the links and
    // sync publications in progress, and the facts build's state.
    TierOptions tier_;
    std::vector<TierState> tierStates_;
    std::vector<std::chrono::steady_clock::time_point> tierQueuedAt_;
    std::deque<uint32_t> tierQueue_, tierLinkQueue_;
    std::deque<uint32_t> tierLowQueue_;   // class B: low-bar verdicts (JitRunProfile)
    std::vector<uint8_t> tierLowBar_;     // per unit: queued in class B
    // U21: units whose `lookup` deferred them, with when; parked until the facts are prepared.
    std::vector<std::pair<uint32_t, std::chrono::steady_clock::time_point>> tierParked_;
    bool moduleSeen_ = false;             // `moduleReady` said true (or there is none)
    bool prepareEarly_ = false;           // the run profile asked for early facts
    unsigned tierRunning_ = 0, tierLinking_ = 0;
    bool tierPrepared_ = false, tierPreparing_ = false, tierStopped_ = false;
    std::atomic<bool> tierPrepareCancel_{false};   // set by finishForExit
    std::chrono::steady_clock::time_point closingAt_{};
    bool tierExitPending_ = false;   // tier work was in flight when finishForExit began
    // Lazy loop entries (HEAP_108), under mutex_: each site's state, the
    // queued entry jobs and the lowered ones thread 0 links (both FIFO).
    std::vector<EntryState> entryStates_;
    std::deque<EntryJob> entryQueue_, entryLinkQueue_;
    /**
     * A started compile thread and, under mutex_, its current job.
     */
    struct Thread;
    std::vector<std::unique_ptr<Thread>> threads_;
};

} // namespace eco::jit

#endif // ECO_JIT_UNIT_SCHEDULER_H
