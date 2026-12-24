//===- EcoUnitScheduler.h - Compile threads and unit states of the lazy JIT ===//
//
// A lazy run of the JIT compiles most of the program while the program runs, on
// threads of its own. This component decides which of those compile threads does
// what, and when, so that the program waits as little as possible for code it
// needs at once, and other work uses the threads that are left.
//
// The JIT works on units, normally of one or more functions. Lowering a unit turns it into an object file in memory.
// Publishing it links the object and makes its code callable. The scheduler knows units only by number. What lowering
// and publishing mean is supplied by the engine as callbacks, `UnitScheduler::Lower` and `UnitScheduler::Publish`.
//
// The thread that runs the program, called the mutator, never lowers or links. When
// it calls a function whose unit is not published, it waits in
// `UnitScheduler::demand` until a compile thread has published the unit. That is a
// first call. Two kinds of work are done besides, both optional:
//
// - Speculation lowers a unit before anything has called it. The unit is then held:
//   its object is kept, unlinked, until a first call needs it. If the first call
//   comes while the unit is still being lowered, it joins the job, which means that
//   it waits for that job instead of starting another. `EcoSpeculation.h` describes
//   the bounds on this work.
// - Tiering lowers a published unit again, at a higher optimisation level, once the
//   unit is found to be hot. `EcoTiering.h` describes it. A loop entry is a smaller
//   piece of the same work: tier-1 code that a loop already running can continue in.
//
// If a speculative job fails, the unit is lowered again on its first call. If a tier
// job fails, the unit stays at tier 0, the level it was first lowered at.
//
// Compile threads are numbered from 0. Until main starts, and in a run that does not
// speculate, every thread that is not parked (see below) serves first calls. In a run
// that speculates, with S speculative threads and k tier threads, the threads have
// these roles after main has started:
//
// - Thread 0 serves first calls. When none is queued it links loop entries, and then
//   the tier-1 objects of units.
// - Threads 1 to S lower ahead. If k is 0, they also lower tier jobs when they have no
//   speculative job they may start. That is the fallback.
// - The first k threads above S that are not parked lower tier jobs, loop entries
//   first. A thread is parked, and never works again, after an LLVM fatal error in a
//   job that could be given up.
// - Any other thread does nothing.
//
// So in such a run thread 0 makes every link of work taken after main has started, one
// at a time, and a queued first call has at most one tier link to wait for. Without
// speculation, thread 0 still makes the tier links, and tier threads serve first calls
// too. The exception is sync mode, for tests, in which the thread that serves a first
// call also takes the unit to tier 1 (`TierOptions::sync`).
//
// Exit is the last concern. `UnitScheduler::finishForExit` stops the scheduler from
// taking work and waits for the work in flight, which is what compile threads have
// begun and not ended.
//
// The scheduler allocates nothing on the Elm heap. It does not hold its mutex while a
// unit is lowered or linked. The header and its source include nothing of LLVM and must
// stay so, because a test builds them without it.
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

/// The largest number of compile threads that `effectiveJitThreads` chooses by itself.
constexpr unsigned kDefaultJitThreadsCap = 8;
/// The largest number of compile threads that can be asked for. `effectiveJitThreads`
/// reduces a larger request to it.
constexpr unsigned kMaxJitThreads = 256;
/// The stack size, in bytes, that the engine gives each compile thread.
///
/// Translating MLIR, LLVM's optimiser and its code generator recurse deeply on large
/// functions, and the default size differs between platforms and can be too small.
constexpr size_t kCompileThreadStackBytes = 8u << 20;

/// How far a unit has got on the way to being callable.
///
/// A unit normally goes from `NotStarted` through `InProgress` to `Published` or
/// `Failed`, which are final. A speculative job takes it from `NotStarted` through
/// `InProgress` to `Held`, or back to `NotStarted` if the job fails or is cancelled. If a
/// first call has joined the job, the unit stays `InProgress` when the job ends. A first
/// call takes a held unit back to `InProgress`, to be published.
///
/// `InProgress` covers a unit that is queued as well as one that a thread is lowering or
/// linking. `Held` means that the unit was lowered ahead of its first call and is kept, not
/// linked. `Failed` means that it could not be lowered or published when it was needed.
enum class UnitState : uint8_t { NotStarted, InProgress, Held, Published, Failed };

/// The kind of work a queued unit needs.
///
/// Only `Demand` and `Publish` are used. Speculative and tier jobs are not queued as
/// items of a `WorkKind`.
enum class WorkKind : uint8_t {
    Demand,        ///< Lower the unit, then publish it.
    Publish,       ///< Publish a unit that has been lowered ahead.
    Speculative,   ///< Not used.
    TierUp,        ///< Not used.
};

/// How far a unit has got towards tier 1. It is kept beside the unit's `UnitState`.
///
/// A unit leaves `Cold` at most once and never returns to it. `Ineligible`, `Hot`,
/// `Abandoned` and `Cancelled` are final.
enum class TierState : uint8_t {
    Ineligible,   ///< `TierOptions::eligible` does not allow it to be lowered again.
    Cold,         ///< At tier 0, or not published yet, and not chosen for tier 1.
    /// Chosen for tier 1 and waiting for a thread to lower it, or for the split facts. A
    /// unit still waiting when the scheduler stops for exit keeps this state.
    Queued,
    /// Being lowered, or looked up, at the tier-1 level. In a first call under sync mode, being
    /// linked as well.
    Lowering,
    Linking,      ///< Lowered. It waits for compile thread 0, or is being linked by it.
    Hot,          ///< Its tier-1 object is published.
    Abandoned,    ///< Given up. The unit stays at tier 0 for the run.
    Cancelled,    ///< Its job, or its lowered object, was stopped by the exit.
};

/// Returns "ineligible", "cold", "queued", "lowering", "linking", "hot", "abandoned" or
/// "cancelled". The text is static.
const char *tierStateName(TierState s);

/// How a call that lowers or looks up tier-1 work ended.
///
/// - `Lowered`: the callee has kept an object to be published.
/// - `Abandoned`: there is no object. The unit stays at tier 0, or the loop entry fails.
/// - `Cancelled`: there is no object, because the cancel flag was set.
/// - `Deferred`: the object was not found and nothing was kept, so the unit must wait for the
///   split facts. It is meant for `TierOptions::lookup` only. From any other callback it counts
///   as `Abandoned`.
enum class TierLowerResult : uint8_t { Lowered, Abandoned, Cancelled, Deferred };

/// How far the entry of one loop has got. Each loop that may get an entry has a number,
/// its site.
///
/// A site leaves `None` at most once, and the last five states are final. What becomes of
/// an entry does not change the `TierState` of its unit.
enum class EntryState : uint8_t {
    None,        ///< Never queued: no request for it has been passed on and accepted.
    Queued,      ///< Waiting for a thread to lower it.
    Lowering,    ///< Its entry object is being lowered.
    Linking,     ///< Lowered. It waits for compile thread 0, or is being linked by it.
    Armed,       ///< Linked, and its address is stored where the loop looks for it.
    Refused,     ///< Not linked, because the tier-0 and tier-1 code disagree about the loop.
    Failed,      ///< The lowering or the link failed.
    Cancelled,   ///< Stopped by the exit.
    Abandoned,   ///< Stopped because tiering stopped.
};

/// Returns "none", "queued", "lowering", "linking", "armed", "refused", "failed",
/// "cancelled" or "abandoned". The text is static.
const char *entryStateName(EntryState s);

/// How a scheduler tiers, and the callbacks that do the work. The default tiers nothing.
///
/// Tier work needs the split facts, which are facts about the whole program that every tier-1 lowering reads.
/// `prepare` builds them. Until then a tier job can only be looked up (`lookup`). A unit whose lookup gives
/// `Deferred` is normally parked: it waits for the facts without occupying a thread.
///
/// Whatever the callbacks refer to must outlive the scheduler. A callback described as
/// called under the mutex must not block and must not call the scheduler. The others may be
/// called on several compile threads at once, unless their comment says otherwise.
struct TierOptions {
    /// Anything but `On` means off. Tiering is also off if `lower` or `publish` is null, or
    /// if there is no thread to lower on.
    TierPolicy policy = TierPolicy::Off;
    /// The number of tier threads wanted, called k. The scheduler reduces it to the number of
    /// compile threads above thread 0 and the speculative ones. At most k queued tier jobs, or one
    /// under the fallback, are lowered at once.
    unsigned threads = 0;
    /// Whether speculative threads lower the tier jobs, one job at a time. The scheduler sets
    /// this itself, when k is 0 and there are speculative threads, and ignores the value given.
    bool fallback = false;
    /// For each unit, whether it may be lowered again. A missing entry means no.
    std::vector<uint8_t> eligible;
    /// Forced mode: every eligible unit counts as hot once it is published and main has
    /// started. Units published before main are queued by `markMainStarted`, in the order of
    /// their numbers.
    bool forced = false;
    /// If not empty, the units, one entry for each, to which forced mode is limited. A missing
    /// entry means no. The set is then fixed, and `requestTierUp` refuses every unit.
    std::vector<uint8_t> select;
    /// Sync mode, for tests. It implies `forced`. An eligible unit that `select` allows, if
    /// published after main has started, is lowered and linked at tier 1 by the thread that
    /// published it, before its first call goes on. Units published before main are queued
    /// as usual, and `markMainStarted` waits for them. `requestTierUp` refuses every unit.
    bool sync = false;
    /// Returns whether there is memory for tier work that needs `bytes`, while `running` background
    /// jobs run: speculative jobs, tier jobs and the build of the split facts. It is called under
    /// the mutex. If it returns false, the work is tried again later. It is not asked for the units
    /// that sync mode takes to tier 1 during a first call, nor for a build of the split facts that
    /// such a call starts. Null means yes.
    std::function<bool(unsigned running, uint64_t bytes)> admit;
    /// Brings up to date what `admit` reads. It is called without the mutex, after each
    /// queued tier job, after each loop entry is lowered, after the build of the split facts, and
    /// while `admit` holds work back. May be null.
    std::function<void()> refreshAdmission;
    /// Called once on each tier thread, without the mutex, before its first tier work. It is
    /// where the engine lowers the thread's priority, so it is called only if there are
    /// speculative threads, because otherwise a tier thread also serves first calls. It is not
    /// called under the fallback. May be null.
    std::function<void()> enterTierRole;
    /// Builds the split facts. It is called without the mutex, at most once, when there is tier
    /// work, or earlier if `profileJoined` asked for that. `cancel` is set when the scheduler
    /// stops for exit. If it returns false or throws `std::bad_alloc`, tiering stops for the
    /// run, unless the scheduler is stopping for exit. Null means that nothing need be built.
    std::function<bool(const std::atomic<bool> &cancel)> prepare;
    /// Returns whether the program's module has been loaded, so that `prepare` would not have to
    /// wait for it. It is called under the mutex, and not again once it has returned true. While
    /// it returns false, `prepare` is not started, and tier threads with work ask again later.
    /// Sync mode does not ask it during a first call. Null means yes.
    std::function<bool()> moduleReady;
    /// Does the part of a tier job that needs neither the module nor the split facts, which for
    /// the engine is looking for the object in its cache. It takes the place of `lower` for a
    /// queued job that is taken before the split facts are ready.
    ///
    /// `Lowered` means that an object is kept for `publish`, as by `lower`. Unless tiering has stopped or the exit
    /// has begun, `Deferred` parks the unit. Once the facts are ready, the parked units go to the front of their
    /// queue, in the order in which they became hot, and a unit parked after that goes to the front by itself.
    /// Throwing `std::bad_alloc` counts as `Abandoned`. If this is null, no job is taken before the facts are ready.
    std::function<TierLowerResult(uint32_t unit, std::chrono::steady_clock::time_point queuedAt,
                                  const std::atomic<bool> *cancel)>
        lookup;
    /// Lowers `unit` at the tier-1 level and keeps the object for `publish`.
    ///
    /// `queuedAt` is when the unit became hot. Once `*cancel` is set, the callee may return
    /// `Cancelled`. `cancel` is null when sync mode calls this during a first call. That is also
    /// the only case in which it can run on compile thread 0. Throwing `std::bad_alloc` counts
    /// as `Abandoned`.
    std::function<TierLowerResult(uint32_t unit, std::chrono::steady_clock::time_point queuedAt,
                                  const std::atomic<bool> *cancel)>
        lower;
    /// Links and publishes the object kept for `unit`. Returns false if the unit stays at
    /// tier 0.
    ///
    /// It is called on compile thread 0, except when sync mode calls it during a first call,
    /// which is on the thread that serves the call. It must not throw, because nothing catches
    /// the exception.
    std::function<bool(uint32_t unit)> publish;
    /// Called under the mutex for each lowered unit whose object will never be linked, because
    /// of the exit or because tiering stopped. `state` is the unit's final state, `Cancelled` or
    /// `Abandoned`. The callee can free the object. May be null.
    std::function<void(uint32_t unit, TierState state)> dropped;
    /// The number of sites, which are numbered from 0. It has an effect only if `lowerEntry` and
    /// `publishEntry` are both set.
    uint32_t entrySites = 0;
    /// Lowers the entry of loop `site`, which is in `unit`, and keeps the object for
    /// `publishEntry`. It is called on a thread that lowers tier jobs, and before any queued
    /// unit is lowered.
    ///
    /// `queuedAt` is when the request reached the scheduler. `cancel` is not null, and works as
    /// in `lower`. Any result but `Lowered` and `Cancelled` fails the entry, and so does
    /// throwing `std::bad_alloc`.
    std::function<TierLowerResult(uint32_t unit, uint32_t site,
                                  std::chrono::steady_clock::time_point queuedAt,
                                  const std::atomic<bool> *cancel)>
        lowerEntry;
    /// Links the object kept for `site` and arms the entry, on compile thread 0. Returns `Armed`,
    /// `Refused` or `Failed`; any other value counts as `Failed`, and so does throwing
    /// `std::bad_alloc`.
    std::function<EntryState(uint32_t unit, uint32_t site)> publishEntry;
    /// Called under the mutex for each site that the scheduler itself ends: `Cancelled` by the
    /// exit, `Abandoned` because tiering stopped, or `Failed` after an LLVM fatal error. An
    /// object may have been kept for the site or not. A site is not reported here if
    /// `lowerEntry` or `publishEntry` ended it, by its result or by `std::bad_alloc`. May be
    /// null.
    std::function<void(uint32_t unit, uint32_t site, EntryState state)> droppedEntry;
};

/// How a `UnitScheduler::Lower` call ended.
enum class LowerResult : uint8_t { Lowered, Failed, Cancelled };

/// What a `UnitScheduler::Lower` call returns.
struct LowerOutcome {
    LowerResult result = LowerResult::Failed;
    /// The bytes the callee keeps for the unit until it is published. The scheduler reads it
    /// only for a speculative job that lowered its unit.
    uint64_t heldBytes = 0;
};

/// How a scheduler lowers units ahead of their first call, and the callbacks it uses. The
/// default does not speculate.
///
/// Work is offered in two ways. Units given to `seedSpeculation` come first, under either
/// policy. After them, `Plan` takes units in the order of their numbers, and `Refs` takes
/// units that others refer to, as `SpeculatePolicy` describes. `Refs` needs to know which
/// unit refers to which, the reference graph, and `buildRefs` supplies it.
///
/// Whatever the callbacks refer to must outlive the scheduler.
struct SpeculationOptions {
    /// `Default` counts as `Off`. The policy is also `Off` if there is no speculative thread.
    SpeculatePolicy policy = SpeculatePolicy::Off;
    /// The number of speculative threads, called S. The scheduler reduces it to one less than
    /// the number of compile threads.
    unsigned speculativeThreads = 0;
    /// The size of the held objects, in bytes, from which no new job starts. 0 means no limit.
    uint64_t heldBytes = 0;
    /// Returns whether there is memory for one more speculative job while `running` background
    /// jobs run. Tier jobs and the build of the split facts count as well as speculative jobs.
    ///
    /// It is called under the mutex, so it must not block or call the scheduler. Null means yes.
    std::function<bool(unsigned running)> admit;
    /// Brings up to date what `admit` reads, and may block. Speculative threads call it without
    /// the mutex, after each job and while a limit on memory or held bytes holds them back. May
    /// be null.
    std::function<void()> refreshAdmission;
    /// Returns the reference graph: for each unit, the units it refers to. Only `Refs` uses it.
    ///
    /// It is called at most once, on compile thread 1 after main has started, without the mutex.
    /// Until both graphs are built, no unit is offered because a published or held unit refers to
    /// it. `cancel` is set when the scheduler stops for exit. The exit waits for this call, so the
    /// callee should look at `cancel` now and then. The result is then dropped. If this or
    /// `buildDeepRefs` throws `std::bad_alloc`, both graphs are left empty. Null means an empty
    /// graph.
    std::function<std::vector<std::vector<uint32_t>>(const std::atomic<bool> &cancel)> buildRefs;
    /// Returns the graph that `Refs` follows after the first step. It is called right after
    /// `buildRefs`, in the same way.
    ///
    /// The first step leads from a published unit or a seed to the units it refers to, and uses
    /// the graph of `buildRefs`. If this is null, every step uses that graph.
    std::function<std::vector<std::vector<uint32_t>>(const std::atomic<bool> &cancel)> buildDeepRefs;
    /// The largest number of steps from a published unit, or a seed, to a unit that `Refs`
    /// offers. A held unit becomes a new starting point when it is published. The default sets
    /// no limit.
    uint32_t reach = UINT32_MAX;
    /// The shortest quiet window. The default never ends.
    ///
    /// The quiet window is the time after a first call in which new speculative jobs may start,
    /// under either policy. Only first calls after main has started count, and until the first of
    /// them there is no limit. `speculationQuietWindow` gives its length.
    std::chrono::steady_clock::duration quiet = std::chrono::steady_clock::duration::max();
    /// The quiet window as a percentage of the time from the start of main to the latest first
    /// call, for when that is longer than `quiet`.
    unsigned quietPercent = 0;
    /// Called once on each speculative thread, without the mutex, before it does any speculative
    /// work. It is where the engine lowers the thread's priority. May be null.
    std::function<void()> enterSpeculativeRole;
};

/// Returns how long after a first call new speculative jobs may start, if the call came
/// `firstCallSinceMain` after main started.
///
/// It is `quiet`, or `quietPercent` percent of `firstCallSinceMain` if that is longer. So a
/// program that has gone on reaching new code for a long time may pause for longer before
/// speculation stops.
constexpr std::chrono::steady_clock::duration
speculationQuietWindow(std::chrono::steady_clock::duration firstCallSinceMain,
                       std::chrono::steady_clock::duration quiet, unsigned quietPercent) {
    const auto share = firstCallSinceMain * quietPercent / 100;
    return share > quiet ? share : quiet;
}

/// Returns whether a quiet window of length `window` is still open `sinceFirstCall` after the
/// first call that began it.
constexpr bool speculationArmed(std::chrono::steady_clock::duration sinceFirstCall,
                                std::chrono::steady_clock::duration window) {
    return sinceFirstCall < window;
}

/// Returns whether a unit that is `depth` reference steps from a starting point may be offered
/// under a limit of `reach` steps. A unit that the starting point itself refers to has depth 1.
constexpr bool withinSpeculationReach(uint32_t depth, uint32_t reach) { return depth <= reach; }

/// What one call of `UnitScheduler::finishForExit` found and waited for.
///
/// If `first` is false, every other member is 0.
struct ExitWait {
    bool first = false;              ///< This call stopped the scheduler. Later calls only wait.
    unsigned jobsWaited = 0;         ///< The pieces of work in flight when the call began.
    uint64_t heldBytesDropped = 0;   ///< The size of the objects still held when the wait ended.
    std::chrono::steady_clock::duration wait{};
    /// The tier work in flight when the call began: jobs being lowered, the build of the split
    /// facts, and links.
    unsigned tierJobsWaited = 0;
};

/// What speculation did for one unit.
enum class SpeculationNote : uint8_t {
    None,     ///< No speculative job has lowered the unit, failed on it or been joined.
    Held,     ///< The unit was lowered ahead, and no first call had to wait for that job.
    Joined,   ///< A first call waited for the speculative job.
    Failed,   ///< The speculative job failed, so a first call has to lower the unit again.
};

/// The totals of one run.
///
/// The scheduler counts most of them. Where a comment says so, `LazyEngine::totals` fills them
/// in, and `UnitScheduler::totals` leaves them 0. Members named `...Ns` are in nanoseconds.
///
/// Speculation and tiering have counts of their own. A unit that was lowered ahead enters the
/// unit counts only when it is published, and tier work does not enter the unit, pause or
/// speculation counts.
struct LazyTotals {
    using Duration = std::chrono::steady_clock::duration;   ///< The type of times that are not counts of nanoseconds.
    // The units the program has, as given to `setPlanTotals`, and those `recordUnit` reported.
    // `unitTime` is the sum of the times reported for them. The engine leaves the data unit, which
    // holds the program's global definitions, out of both.
    uint64_t functions = 0, units = 0;
    uint64_t unitsLowered = 0, functionsLowered = 0;
    Duration unitTime{};
    uint64_t opsPlanned = 0, opsLoweredBeforeMain = 0, opsLoweredAfterMain = 0;
    uint64_t unitsLoweredBeforeMain = 0, functionsLoweredBeforeMain = 0;
    // The mutator's waits, as `recordPause` reported them.
    uint64_t pauses = 0, pausesBeforeMain = 0;
    Duration pauseTotal{}, pauseTotalBeforeMain{}, pauseMax{};
    // Speculation
    uint8_t policy = 0;           ///< The policy in effect: 0 for off, 1 for plan, 2 for refs.
    uint16_t specThreads = 0;     ///< The number of speculative threads.
    uint32_t specLowered = 0;     ///< Speculative jobs that lowered their unit.
    uint32_t specUsed = 0;        ///< Of those units, the ones published since.
    uint32_t specFailed = 0;      ///< Speculative jobs that failed, other than by an LLVM fatal error.
    uint32_t specFatal = 0;       ///< Speculative jobs that an LLVM fatal error ended.
    uint32_t specCancelled = 0;   ///< Speculative jobs stopped by the exit.
    uint64_t specNs = 0;          ///< The time of the speculative jobs that ended without a fatal error, summed.
    uint64_t specUnusedNs = 0;    ///< The part of `specNs` spent on units lowered ahead and not published.
    uint64_t heldPeakBytes = 0;   ///< The largest size of the held objects at any time.
    uint64_t exitWaitNs = 0;      ///< How long the first `finishForExit` waited.
    // Sampling for hot units. The engine fills these in; they are 0 if the run did not sample.
    uint64_t tierSamples = 0;          ///< Samples that fell inside a unit.
    uint64_t tierSampledNs = 0;        ///< The CPU time of the mutator that they stand for.
    uint64_t tierSamplesDropped = 0;   ///< Samples lost because their buffer was full.
    // Tiering
    uint8_t tierPolicy = 0;           ///< 1 if tiering was on when main started.
    uint16_t tierThreads = 0;         ///< The number of tier threads, or 1 under the fallback.
    uint32_t tierQueued = 0;          ///< Units chosen for tier 1.
    uint32_t tierLowBarQueued = 0;    ///< Of those, the units queued with `lowBar` set.
    uint32_t tierLowered = 0;         ///< Units for which a tier-1 object was lowered or found.
    uint32_t tierPublished = 0;       ///< Units that became `Hot`.
    uint32_t tierAbandoned = 0;       ///< Units that became `Abandoned`.
    uint32_t tierCancelled = 0;       ///< Units that became `Cancelled`.
    /// The time spent looking up, lowering and publishing units, summed, less jobs that a fatal
    /// error ended.
    uint64_t tierNs = 0;
    uint64_t tierFactsNs = 0;         ///< The time spent in `TierOptions::prepare`.
    /// The time from the start of the exit until the last tier work in flight ended, or 0 if there
    /// was none.
    uint64_t tierExitWaitNs = 0;
    // Tier jobs taken before the split facts were ready.
    uint32_t tierLookups = 0;       ///< Calls of `TierOptions::lookup`, less those that a fatal error ended.
    uint32_t tierLookupHits = 0;    ///< Of those, the calls that gave an object.
    uint32_t tierParked = 0;        ///< Of those, the calls that gave `Deferred`.
    uint64_t tierParkedNs = 0;      ///< The time units spent parked, summed. The exit or a stop ends it.
    uint64_t tierParkedMaxNs = 0;   ///< The longest time one unit spent parked.
    /// First calls after main started that got a tier-1 body, and one more if main itself started
    /// in one. The engine fills it in.
    uint64_t tierEntries = 0;
    /// In sync mode, first calls that got a tier-0 body although their unit should have been at
    /// tier 1. The engine fills it in.
    uint64_t tierFirstCallsTier0 = 0;
    // Moving running loops to tier 1, as `TierSwap` describes. The engine fills these in; they are
    // 0 if it was off.
    uint64_t tierSwapSites = 0;     ///< Swap sites in the linked tier-0 objects.
    uint32_t tierSwapUnits = 0;     ///< The units that contain them.
    uint32_t tierSwapArmed = 0;     ///< Units armed.
    /// Units published at tier 1 and not armed, although one of their two objects had sites or
    /// entries.
    uint32_t tierSwapRefused = 0;
    uint64_t tierSwaps = 0;         ///< The number of times a running loop moved.
    // Loop entries lowered as objects of their own, which only the lazy modes of `TierSwap` do.
    /// Sites from which a request was wanted, and requests seen. The engine fills these in.
    uint64_t tierLoopWanted = 0, tierLoopRequested = 0;
    /// Entries queued, entries lowered, and entries by their final state.
    uint32_t tierLoopQueued = 0, tierLoopLowered = 0, tierLoopArmed = 0, tierLoopRefused = 0,
             tierLoopFailed = 0, tierLoopCancelled = 0, tierLoopAbandoned = 0;
    /// The time spent lowering and linking entries, summed, less those that a fatal error ended,
    /// and then the sum and the maximum, over the armed entries, of the time from
    /// `requestLoopEntry` to the end of the link.
    uint64_t tierLoopNs = 0, tierLoopLatencyNsSum = 0, tierLoopLatencyNsMax = 0;
    uint64_t tierLoopTextBytes = 0;   ///< The code size of the armed entries. The engine fills it in.
    // The run profile, a record of which units were hot in earlier runs (`EcoRunProfile.h`). The
    // engine fills these in; they are 0 if it was off.
    /// The records and runs that were read, the published units that were predicted to be hot, and
    /// the units given to `seedSpeculation`.
    uint32_t runProfRecords = 0, runProfRuns = 0, runProfPredicted = 0, runProfSeeded = 0;
    /// The snapshots taken for later runs, the units published that a profile can name, and the
    /// units found hot at the lower threshold for predicted units.
    uint32_t runProfSnapshots = 0, runProfUnits = 0, runProfLowBarVerdicts = 0;
    uint64_t runProfJoinNs = 0;   ///< The time from main until the engine saw the profile read, or 0 if it did not.
};

/// The requester of a unit that no call asked for. Other requesters are numbers of
/// functions.
constexpr uint32_t kNoRequester = UINT32_MAX;

/// Returns the number of compile threads for a run that asked for `requested`, where 0 means
/// that the choice is left to this function.
///
/// A request is reduced to `kMaxJitThreads`. Without one, the result is the number of CPUs, at
/// least 1 and at most `kDefaultJitThreadsCap`. `cpus` is the number of CPUs the process may
/// use. If it is 0, the hardware's number is used, or 1 if that is not known.
unsigned effectiveJitThreads(unsigned requested, unsigned cpus = 0);

/// The compile threads of one engine, with the state of each unit and the work that waits.
///
/// The constructor starts the threads. The destructor calls `finishForExit`, so it blocks until
/// the work in flight has ended, and then ends the threads and joins them. A thread parked after
/// an LLVM fatal error cannot be joined and is detached instead. Units still queued are left as
/// they are. The scheduler must not be destroyed on one of its own compile threads.
///
/// Every public function takes the scheduler's mutex, except `threads`,
/// `tierWorkInFlightForTest` and `currentThreadNumber`. The functions may be called from any
/// thread, unless their comment says otherwise, but not from a callback that is called under the
/// mutex. A `unit` parameter must be less than the number of units, unless the function says what
/// it does with a larger one.
class UnitScheduler {
public:
    /// Lowers `unit` and keeps the object for `Publish`. It is called on compile threads only,
    /// without the mutex, and possibly on several at once.
    ///
    /// `requester` is the function whose first call asked for the unit, or `kNoRequester`.
    /// `reason` is `Speculative` for a speculative job and `Demand` for all other work, start-up
    /// units included.
    ///
    /// For `Demand`, the callee must report a failure itself before it returns `Failed`. If it
    /// returns `Lowered`, `Publish` follows on the same thread. It must not throw.
    ///
    /// For `Speculative`, the callee should not report a failure, because the unit is lowered
    /// again on its first call. Throwing `std::bad_alloc` counts as a failure. `cancel` is not
    /// null in this case only, and once `*cancel` is set the callee may return `Cancelled`.
    using Lower = std::function<LowerOutcome(uint32_t unit, uint32_t requester, LowerReason reason,
                                             const std::atomic<bool> *cancel)>;
    /// Links the object kept for `unit`, makes its functions callable, and returns true. If that
    /// fails, the callee must report the failure itself and return false. It must not throw.
    ///
    /// It is called on compile threads only, without the mutex. In a run that speculates, it is
    /// called only on thread 0 for work taken after main has started. Otherwise it may be called on
    /// several threads at once.
    using Publish = std::function<bool(uint32_t unit, uint32_t requester)>;

    /// Starts `threads` compile threads, or 1 if that is 0, for `units` units that are all
    /// `NotStarted`. Each thread has a stack of `stackBytes` bytes. If a thread cannot be started,
    /// the process is aborted with a message.
    ///
    /// Whatever `lower`, `publish` and the callbacks of `speculation` and `tier` refer to must
    /// outlive the scheduler. Speculation and tiering begin at `markMainStarted`.
    UnitScheduler(uint32_t units, unsigned threads, size_t stackBytes,
                  const CompileThreadHooks &hooks, Lower lower, Publish publish,
                  SpeculationOptions speculation = {}, TierOptions tier = {});
    ~UnitScheduler();
    UnitScheduler(const UnitScheduler &) = delete;
    UnitScheduler &operator=(const UnitScheduler &) = delete;

    /// Queues each of `units` that is `NotStarted`, with requester `kNoRequester`, and waits until
    /// none of them is `NotStarted` or `InProgress`. Returns whether all of them are `Published`.
    ///
    /// If `finishForExit` has begun, it calls the handler that `setAfterExitHandler` describes, and
    /// does not return. If `finishForExit` begins during the wait, the wait may never end,
    /// because queued units are dropped.
    ///
    /// It must not be called on a compile thread, because it could then wait for its own thread.
    bool runAll(std::span<const uint32_t> units);

    /// Waits until `unit` is `Published`, and has it lowered or published if nothing else does.
    /// `requester` is the function whose call needs the unit.
    ///
    /// A held unit is only published. A unit that a speculative job is lowering is waited for, and
    /// is lowered again if that job fails. If the unit was not published, and main has started, the
    /// call opens the quiet window of speculation afresh.
    ///
    /// The call does not return if the unit is `Failed`, because the engine is expected to end the
    /// process then. Once `finishForExit` has begun, a unit that is `NotStarted`, `Held`, or being
    /// lowered by a speculative job that no call has joined will never be published. The call then
    /// calls the handler that `setAfterExitHandler` describes, and does not return. Nor does it
    /// return for a unit that was queued when `finishForExit` began and that no thread had taken,
    /// except one whose speculative job a call had joined.
    ///
    /// It must not be called on a compile thread, because it could then wait for its own thread.
    void demand(uint32_t unit, uint32_t requester);

    /// Sets the function that `demand` and `runAll` call when they are asked for a unit that will
    /// not be made because `finishForExit` has begun.
    ///
    /// `what` says what was asked for, in words. The handler is called without the mutex, on the
    /// thread that asked, and is expected to end the process. If it returns, or if it is empty as it
    /// is at first, the process flushes its output, prints "eco JIT: <what> after the JIT stopped
    /// for exit" on stderr and ends with status 125, without running exit handlers.
    void setAfterExitHandler(std::function<void(const char *what)> handler);

    /// Calls `part(k)` once for each k below `count`, spread over the compile threads, and returns
    /// true once all the calls have ended.
    ///
    /// It is for work inside one unit, before main. The caller must be a compile thread that is
    /// lowering a unit. It takes parts itself until none is left, and compile threads that have
    /// nothing queued help. So with one compile thread the caller runs them all.
    ///
    /// Returns false, and runs nothing, if main has started, if `finishForExit` has begun, or if
    /// another such call is running. `part` must not throw. It is called without the mutex, and the
    /// helping threads have not been set up for the unit.
    bool runPartsBeforeMain(uint32_t count, const std::function<void(uint32_t)> &part);

    /// Returns `unit`'s state.
    UnitState state(uint32_t unit) const;

    /// Tells the scheduler that main is about to start. It is to be called once.
    ///
    /// The threads take the roles that the file comment describes, and units and pauses recorded
    /// from now on count as after main. In forced mode, the units already published are queued for
    /// tier 1. In sync mode the call also waits until each of those is `Hot`, `Abandoned` or
    /// `Cancelled`. It must then not be called on a compile thread, and it may never return if
    /// `finishForExit` begins during the wait.
    void markMainStarted();
    /// Returns whether `markMainStarted` has been called.
    bool mainStarted() const;

    /// Adds `units` to the seeds, the units that speculative threads lower first, in the order
    /// given.
    ///
    /// A unit that is not `NotStarted` when its turn comes, or whose speculative job has failed, is
    /// skipped. Numbers that are too large are ignored, and so is the whole call once
    /// `finishForExit` has begun. The limits on speculation apply to seeds too, except for
    /// `SpeculationOptions::reach`.
    void seedSpeculation(std::span<const uint32_t> units);

    /// Offers `refs`, the units that `unit` refers to, to the speculative threads, as units `depth`
    /// steps from a starting point. It does nothing unless the policy is `Refs`, or if `depth` is
    /// beyond `SpeculationOptions::reach`.
    ///
    /// `anchor` ranks the starting point. Threads take the highest anchor first, then the smallest
    /// depth, then the smallest unit number. The first calls that publish a unit after main are
    /// numbered from 1, and the number is the unit's anchor, so what the latest call may lead to
    /// comes first. A unit published before main, or for no call, has anchor 0, and a seed the
    /// largest number.
    ///
    /// The scheduler offers the references of published and held units itself, so this is needed
    /// only for further ones.
    void noteReferences(uint32_t anchor, uint32_t depth, uint32_t unit,
                        std::span<const uint32_t> refs);

    /// Sets the number of functions, units and operations that the program has.
    void setPlanTotals(uint64_t functions, uint64_t units, uint64_t ops);
    /// Adds one unit to the totals, with its number of functions and operations and the time it
    /// took. `Publish` should call it before it returns, so that the unit is counted before the
    /// first call that waits for it goes on.
    void recordUnit(uint64_t functions, uint64_t ops, LazyTotals::Duration time);
    /// Adds one wait of the mutator to the totals. It is ignored once `finishForExit` has begun.
    void recordPause(LazyTotals::Duration pause);
    /// Returns a copy of the totals so far. The members that the engine fills in are 0.
    LazyTotals totals() const;
    /// Returns what speculation has done for `unit` so far.
    SpeculationNote speculationNote(uint32_t unit) const;

    /// Stops the scheduler for good, and waits until the work in flight has ended.
    ///
    /// Queued work is dropped. Running speculative jobs that no first call has joined, tier jobs
    /// and the builds of the reference graph and the split facts are told to cancel, and end at the
    /// next point where they look. A speculative job that a first call has joined is finished and
    /// its unit published. Units being lowered or published for a call are finished, and so is a
    /// link of tier work.
    ///
    /// It may be called more than once, from any thread. Every call waits, but only the first stops
    /// anything. When the caller is a compile thread that is lowering or linking, the call does not
    /// wait for that piece of work, which cannot end meanwhile.
    ///
    /// On a compile thread it can wait for ever, because it does wait for a build of the reference
    /// graph or the split facts that the thread itself is running, and for other work that needs
    /// the thread. So it must not be called from `buildRefs`, `buildDeepRefs`, `prepare` or
    /// `TierOptions::refreshAdmission`, from a part that `runPartsBeforeMain` runs on another
    /// thread than its caller's, on two compile threads at once, or on thread 0 while a first call
    /// that thread 0 is not serving has joined a speculative job.
    ///
    /// Afterwards the compile threads take no more work, except what is needed to finish the
    /// caller's own piece of work if the caller is a compile thread. They stay alive until the
    /// scheduler is destroyed. `enterSpeculativeRole`, `enterTierRole` and `refreshAdmission` can
    /// still run after this returns. `demand` and `runAll` say what they do from then on.
    ExitWait finishForExit();

    /// Gives up the job of the calling thread after an LLVM fatal error, and does not return. LLVM
    /// does not allow its fatal-error handler to return, so the thread is parked for ever.
    ///
    /// This is possible only on a compile thread that is running a speculative job, or a tier job
    /// or loop entry that is being lowered. On any other thread, and during any other work, the
    /// function returns at once and has no effect. A unit in a speculative job is lowered again on
    /// its first call, or at once if a first call has joined the job. A unit in a tier job becomes
    /// `Abandoned`, and a loop entry `Failed`.
    ///
    /// `beforePark(reason)` is called first, under the mutex, before another thread can see any of
    /// this, so it must not call the scheduler. It may be null. `reason` is only passed on to it.
    void absorbFatalOnThisThread(void (*beforePark)(const char *reason) = nullptr,
                                 const char *reason = nullptr);

    /// Returns the number of compile threads, parked ones included.
    unsigned threads() const { return (unsigned)threads_.size(); }

    // Tiering

    /// Returns `unit`'s tier state, or `Ineligible` if there is no such unit.
    TierState tierState(uint32_t unit) const;
    /// Queues `unit`, which has been found hot, to be lowered at tier 1. Returns whether it was
    /// queued.
    ///
    /// It is queued only if it is `Cold` and `Published`, main has started, tiering is on and has
    /// not stopped, and `finishForExit` has not begun. It is also refused in sync mode or if
    /// `TierOptions::select` is set, because the set of units is fixed then. If it is refused,
    /// nothing changes.
    ///
    /// `lowBar` says that the unit was found hot at the lower threshold for units that the run
    /// profile predicts (`kProfileLowBarDivisor`). Such a unit gives way to units queued without
    /// `lowBar`, except parked ones. Each of the two groups is a queue in the order in which units
    /// became hot, except that a unit that was parked goes back to the front.
    bool requestTierUp(uint32_t unit, bool lowBar = false);
    /// Tells the scheduler that the run profile has been read. If `prepareEarly` is true, the split
    /// facts are built once main has started and a thread that lowers tier jobs is free, without
    /// waiting for a unit to be hot. The memory and the module must still allow it.
    ///
    /// It is ignored if tiering is off or has stopped, or if `finishForExit` has begun.
    void profileJoined(bool prepareEarly);
    /// Queues the entry of loop `site`, which is in `unit`, after the loop has asked for it. Returns
    /// whether it was queued.
    ///
    /// The site must be `None`, and main must have started. Otherwise, or if there is no such unit
    /// or site, nothing changes. If `finishForExit` has begun the site becomes `Cancelled`, and
    /// otherwise, if tiering has stopped, `Abandoned`; `TierOptions::droppedEntry` is told in both
    /// cases. The function does not test whether the unit is `Hot`. That is for the caller to know,
    /// because a request can be seen just before the unit is marked so. Unlike `requestTierUp`, it
    /// also works in sync mode and with `TierOptions::select`.
    bool requestLoopEntry(uint32_t unit, uint32_t site);
    /// Returns the state of the entry of loop `site`, or `None` if there is no such site.
    EntryState entryState(uint32_t site) const;
    /// Makes `unit` `Abandoned` if it is `Cold`, so that it is never lowered at tier 1. Returns
    /// false, and changes nothing, if it is not `Cold` or there is no such unit.
    bool abandonTier(uint32_t unit);
    /// Stops tiering for the rest of the run.
    ///
    /// Units and loop entries that are queued, parked, or lowered and waiting for their link become
    /// `Abandoned`. Work in flight goes on. A link in progress still takes effect, but outside
    /// sync mode an object whose lowering ends afterwards is dropped. Calling it again has no
    /// effect.
    void stopTiering();
    /// Returns whether tiering is on and has not been stopped. The exit does not change the answer.
    bool tieringRunning() const;
    /// Waits, for at most `limit`, until no tier work is queued or in flight, and returns whether
    /// that was reached.
    ///
    /// If tiering has stopped or `finishForExit` has begun, only work in flight counts. If tiering
    /// is off, the function returns true at once.
    bool waitTierIdle(std::chrono::steady_clock::duration limit);
    /// Returns the amount of tier work in flight in this process, over every scheduler. A test host
    /// can check at exit that it is 0.
    static unsigned tierWorkInFlightForTest();

    /// Returns the number of the calling compile thread in its scheduler, or -1 on any other
    /// thread.
    static int currentThreadNumber();

private:
    /// A queued unit, and what it needs.
    struct Item {
        uint32_t unit;
        uint32_t requester;
        WorkKind kind;   ///< `Demand` or `Publish`.
        /// The item finishes a speculative job that a first call joined. It is already counted in
        /// `inFlight_`, and is taken even after `finishForExit` has begun.
        bool continuation = false;
    };

    // The functions that take a `lock` need `mutex_` to be held through it, and it is held again when
    // they return. They release it while a callback runs, unless the callback is described as called
    // under the mutex. The other private functions, except `threadMain`, are called with `mutex_` held
    // and keep it.

    /// Runs compile thread `number` until the scheduler is destroyed.
    void threadMain(int number);
    /// Takes the next publication or demand into `out`, if thread `number` may serve first calls.
    /// Returns false if it may not or if there is none.
    bool takeItem(int number, Item &out);
    /// Takes the next unit to lower ahead into `unit`. Returns false if there is none that may start
    /// now.
    ///
    /// `budgetBound` is set to whether the only obstacle was the limit on held bytes or memory. The
    /// caller must then look again after a while, because a change in memory sends no
    /// notification. When the quiet window is the obstacle, the next first call notifies.
    bool takeSpeculative(uint32_t &unit, bool &budgetBound);
    /// Returns whether thread `number` is one that does not serve first calls now. That is every
    /// thread but 0, once main has started, in a run that speculates.
    bool speculativeRole(int number) const;
    /// Lowers and publishes, or only publishes, the unit of `item`.
    void runItem(std::unique_lock<std::mutex> &lock, const Item &item);
    /// Lowers `unit` ahead of its first call, on thread `number`.
    void runSpeculative(std::unique_lock<std::mutex> &lock, int number, uint32_t unit);
    /// Does the work of `noteReferences`, without notifying the threads.
    void noteReferencesLocked(uint32_t anchor, uint32_t depth, uint32_t unit,
                              std::span<const uint32_t> refs);
    /// Offers what `unit` refers to, by the reference graph for `depth`. `anchor` and `depth` are as
    /// in `noteReferences`. Until the graphs are built, an offer at depth 1 is kept for later and a
    /// deeper one is lost.
    void offerRefsLocked(uint32_t unit, uint32_t anchor, uint32_t depth);
    /// Records that a speculative job of `unit` ended without an object. The unit goes back to
    /// `NotStarted`, or is queued again for the first call that joined the job.
    void speculationFailedLocked(uint32_t unit);

    // Tiering

    /// Returns whether tiering is on and has not been stopped.
    bool tierOn() const { return tier_.policy == TierPolicy::On && !tierStopped_; }
    /// Returns whether thread `number` is a tier thread now: one of the first k threads above the
    /// speculative ones that are not parked, once main has started. It is false if tiering is off or
    /// has stopped.
    bool tierRole(int number) const;
    /// Returns whether `unit` is `Cold` and `TierOptions::select` does not leave it out.
    bool tierCandidate(uint32_t unit) const;
    /// Makes `unit` `Queued` and adds it to the queue that `lowBar` names. The caller has checked
    /// that it may be queued.
    void queueTierLocked(uint32_t unit, bool lowBar = false);
    /// Returns whether a unit or loop entry waits to be lowered, parked units included.
    bool tierWorkQueuedLocked() const {
        return !tierQueue_.empty() || !tierLowQueue_.empty() || !entryQueue_.empty() ||
               !tierParked_.empty();
    }
    /// Returns whether the program's module has been loaded. It asks `TierOptions::moduleReady` until
    /// that has returned true.
    bool moduleThereLocked();
    /// What `unparkLocked` does with the parked units. `Requeue` puts them at the front of their
    /// queues, in the order in which they became hot. `Abandon` makes them `Abandoned`. `Drop` leaves
    /// them `Queued` but in no queue, so that they never run.
    enum class Unpark { Requeue, Abandon, Drop };
    /// Ends the parking of every parked unit in the way `how` says, and counts the time they were
    /// parked.
    void unparkLocked(Unpark how);
    /// Returns the number of background jobs running: speculative jobs, tier jobs being lowered, and
    /// the build of the split facts.
    unsigned backgroundRunning() const {
        return speculativeRunning_ + tierRunning_ + (tierPreparing_ ? 1u : 0u);
    }
    /// Returns whether the calling thread should build the split facts now. `budgetBound` is set to
    /// whether memory admission was the only obstacle.
    bool wantTierPrepare(bool &budgetBound) const;
    /// Builds the split facts. Success requeues the parked units, and failure stops tiering, unless
    /// the scheduler is stopping for exit.
    void runTierPrepare(std::unique_lock<std::mutex> &lock);
    /// Takes the next unit to lower at tier 1 into `unit`. Returns false if there is none, if `limit`
    /// tier jobs are running already, if the split facts are not ready and there is no
    /// `TierOptions::lookup`, or if memory admission refuses, which `budgetBound` reports.
    bool takeTier(uint32_t &unit, bool &budgetBound, unsigned limit);
    /// Lowers `unit` at tier 1 on thread `number`, or looks it up if the split facts are not ready.
    void runTier(std::unique_lock<std::mutex> &lock, int number, uint32_t unit);
    /// Links the unit at the front of `tierLinkQueue_`, which must not be empty. Only compile thread 0
    /// calls it.
    void runTierLink(std::unique_lock<std::mutex> &lock);
    /// Takes `unit` to tier 1 in sync mode, on the thread that has just published it, before it is
    /// marked `Published`.
    void runTierSync(std::unique_lock<std::mutex> &lock, uint32_t unit);
    /// Does one piece of tier work on thread `number`: entering the role if `enterRole` is set,
    /// building the split facts, or lowering a loop entry or unit while fewer than `limit` tier jobs
    /// run. If only memory or the module holds the work back, it waits a short time instead.
    ///
    /// Returns true if the thread should look for work again at once, and false if there is nothing
    /// for it to do.
    bool tierTurn(std::unique_lock<std::mutex> &lock, int number, unsigned limit, bool enterRole);
    /// A request for the entry of one loop.
    struct EntryJob {
        uint32_t unit = 0, site = 0;
        std::chrono::steady_clock::time_point queuedAt{};
    };
    /// Takes the next loop entry to lower into `job`, on the same terms as `takeTier`. It never takes
    /// one before the split facts are ready.
    bool takeEntry(EntryJob &job, bool &budgetBound, unsigned limit);
    /// Lowers the loop entry `job` on thread `number`.
    void runEntry(std::unique_lock<std::mutex> &lock, int number, const EntryJob &job);
    /// Links the entry at the front of `entryLinkQueue_`, which must not be empty. Only compile thread
    /// 0 calls it.
    void runEntryLink(std::unique_lock<std::mutex> &lock);
    /// Ends the site of `job` in `state`, which must be `Cancelled` or `Abandoned`, counts it, and
    /// reports it to `TierOptions::droppedEntry`. The caller removes it from any queue.
    void dropEntryLocked(const EntryJob &job, EntryState state);
    /// Does the work of `stopTiering`, without notifying the threads.
    void stopTieringLocked();
    /// Records how long the exit had to wait for tier work, if the piece that has just ended was the
    /// last in flight.
    void tierWorkEndedLocked();
    /// Returns whether tier work is in flight.
    bool tierBusy() const { return tierRunning_ > 0 || tierPreparing_ || tierLinking_ > 0; }

    /// The work of one `runPartsBeforeMain` call, guarded by `mutex_`. It lives on that call's stack.
    struct Parts {
        const std::function<void(uint32_t)> *part = nullptr;   ///< The caller's function, not owned.
        uint32_t count = 0, next = 0, done = 0;   ///< All the parts, the next to take, and those that have ended.
    };
    Parts *parts_ = nullptr;   ///< The call that is running, or null. Guarded by `mutex_`.
    /// Takes the next part of `parts_` and runs it. Returns false if there is none to take.
    bool runOnePart(std::unique_lock<std::mutex> &lock);
    /// Guards the state below, except the atomics, `hooks_`, `lower_`, `publish_`, the callbacks in
    /// `speculation_` and `tier_`, and `threads_` itself.
    /// It is `mutable` so that `const` functions can lock it.
    mutable std::mutex mutex_;
    std::condition_variable queueCv_;   ///< Notified when a compile thread may find work, or must end.
    std::condition_variable stateCv_;   ///< Notified when a state changes or work in flight ends.
    std::deque<Item> publishQueue_, demandQueue_;
    std::vector<UnitState> states_;   ///< By unit.
    /// The work in flight that the exit waits for. A piece of work adds 1 when a thread takes it. A
    /// speculative job that was joined keeps its 1 until its unit has been published.
    unsigned inFlight_ = 0;
    bool closing_ = false;    ///< `finishForExit` has begun.
    bool stopping_ = false;   ///< The destructor has begun to end the threads.
    bool mainStarted_ = false;
    LazyTotals totals_;
    CompileThreadHooks hooks_;
    Lower lower_;
    Publish publish_;
    SpeculationOptions speculation_;
    std::function<void(const char *)> afterExit_;
    // What speculation knows of each unit: whether its job in progress is speculative, whether a first
    // call waits for it, whether a speculative job of it has failed, whether a first call joined one,
    // and whether one has lowered it. Then the function that asked for it, the size of its held object
    // and the time the job took.
    std::vector<uint8_t> speculative_, demanded_, specFailed_, joined_, specLowered_;
    std::vector<uint32_t> requester_;
    std::vector<uint64_t> heldBytesOf_, specNsOf_;
    uint32_t next_ = 0;   ///< Policy `Plan`: the next unit to consider.
    std::deque<uint32_t> seeds_;
    uint64_t heldBytes_ = 0, heldNs_ = 0;   ///< Size and job time of the units lowered ahead and not published.
    // Policy `Refs`

    /// A unit that may be lowered ahead because another refers to it. The members are as in
    /// `noteReferences`.
    struct Offer {
        uint32_t anchor, depth, unit;
        /// Returns whether `o` is to be taken before this offer, so that the top of a heap is the
        /// next to take.
        bool operator<(const Offer &o) const {
            if (anchor != o.anchor) return anchor < o.anchor;
            if (depth != o.depth) return depth > o.depth;
            return unit > o.unit;
        }
    };
    std::vector<std::vector<uint32_t>> refs_, deepRefs_;   ///< The graphs of `buildRefs` and `buildDeepRefs`.
    bool deepRefsBuilt_ = false;   ///< Steps after the first follow `deepRefs_`.
    bool refsReady_ = false, refsBuilding_ = false;
    std::atomic<bool> refsCancel_{false};   ///< Tells the build of the graphs to cancel.
    /// A heap of offers. It can hold a unit more than once, and units that have been started since.
    std::vector<Offer> heap_;
    std::vector<uint32_t> anchorOf_, depthOf_;   ///< For each unit taken from a seed or an offer, its rank.
    uint32_t demandOrdinal_ = 0;   ///< The number of the latest first call that published a unit.
    /// The offers at depth 1 made before the graphs were ready, as pairs of unit and anchor.
    std::vector<std::pair<uint32_t, uint32_t>> publishedBeforeRefs_;
    unsigned speculativeRunning_ = 0;
    std::chrono::steady_clock::time_point mainStartedAt_{}, lastFirstCall_{};
    bool firstCallSeen_ = false;   ///< `lastFirstCall_` is set: a first call has come after main.
    // Tiering. All queues are taken from the front.
    TierOptions tier_;
    std::vector<TierState> tierStates_;   ///< By unit.
    std::vector<std::chrono::steady_clock::time_point> tierQueuedAt_;   ///< By unit, when it became hot.
    std::deque<uint32_t> tierQueue_, tierLinkQueue_;   ///< Units to lower, and lowered units to link.
    std::deque<uint32_t> tierLowQueue_;   ///< Units to lower that were queued with `lowBar`.
    std::vector<uint8_t> tierLowBar_;     ///< By unit, whether it was queued with `lowBar`.
    /// The parked units, and when each was parked.
    std::vector<std::pair<uint32_t, std::chrono::steady_clock::time_point>> tierParked_;
    bool moduleSeen_ = false;             ///< The module is known to be loaded.
    bool prepareEarly_ = false;           ///< The split facts are wanted although nothing is queued.
    /// Tier jobs being lowered, and tier work of thread 0 or of sync mode's first calls.
    unsigned tierRunning_ = 0, tierLinking_ = 0;
    bool tierPrepared_ = false, tierPreparing_ = false, tierStopped_ = false;
    std::atomic<bool> tierPrepareCancel_{false};   ///< Tells the build of the split facts to cancel.
    std::chrono::steady_clock::time_point closingAt_{};   ///< When `finishForExit` began.
    bool tierExitPending_ = false;   ///< The exit is waiting for tier work, and the time is not recorded yet.
    std::vector<EntryState> entryStates_;   ///< By site. Empty if there are no loop entries.
    std::deque<EntryJob> entryQueue_, entryLinkQueue_;   ///< Entries to lower, and lowered entries to link.
    struct Thread;
    /// The compile threads, by number. The constructor fills it before there is any work, and it
    /// does not change afterwards.
    std::vector<std::unique_ptr<Thread>> threads_;
};

} // namespace eco::jit

#endif // ECO_JIT_UNIT_SCHEDULER_H
