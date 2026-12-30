//===- EcoLazyEngine.h - The engine that lowers a program as it runs ------===//
//
// `LazyEngine` runs a program from its LLVM-dialect MLIR module, lowering most of it to machine code
// only when it is needed.
//
// The module comes with the whole-program MLIR pipeline and `prepareSplitSource` already done. It does
// not change after that, and is called the frozen module. A plan (`UnitPlan`) divides its functions
// into units. A unit is what is lowered and linked at once: one or more functions, its members, of
// which the first is its head. One more unit, the data unit, has no functions. It defines the program's
// global data, and can be several objects.
//
// Every function has a stub, whose address is the function's address for the whole run
// (EcoStubBlock.h). A stub jumps through a slot, which holds the function's body once the unit is
// published. Before that it leads to the resolver, which calls `LazyEngine::resolve`. That waits, on
// the program's own thread, while a compile thread makes the unit.
//
// `start` links the data unit, the start-up units (those of `__eco_init_globals` and `eco_main`) and
// the pinned units, which cannot wait for a first call. In eager mode it links every unit, so no call
// of the program's main needs the resolver.
//
// A unit is made in three stages:
//
// 1. `buildUnitModule` clones it from the frozen module.
// 2. `lowerUnitModule` (EcoUnitLowering.h) turns the clone into an object.
// 3. `linkAndPublish` links the object into the code slab and stores the addresses of its bodies in the
//    slots.
//
// With a unit cache, an object found there takes the place of stage 2, and often of stage 1. Linked
// code stays until the engine is destroyed.
//
// Speculation: once the program's main has started, compile threads with nothing else to do run stages
// 1 and 2 for units that nobody has called yet. Each result is kept as a `HeldUnit`, and stage 3
// follows when the unit is first called. An ordinary lowering error is not reported, because the unit
// is then lowered again on its first call.
//
// Tiering: a run can start with quickly made code (tier 0) and replace the code of hot units by better
// code (tier 1), lowered at `kTierUpLevel`. This takes these parts:
//
// - A `HotSource` measures how hot units are. By default it reads counters that tier-0 code increments.
//   Test hosts can have it sample the program's thread instead.
// - The thread of a `HotMonitor` reads the source and asks the scheduler to lower each unit found hot
//   again.
// - `prepareTier` provides the split facts of `kTierUpLevel`, once. `lowerHot` makes the tier-1 object
//   or takes it from the cache, and `publishHotUnit` publishes it.
// - A tier-0 loop that is still running in a hot unit can move into tier-1 code through a loop entry, a
//   function lowered for that purpose. This is called loop swapping.
//
// If a unit's tier job returns an error, the unit stays at tier 0. Some failures end the run instead:
// see `publishHot` and `absorbSpeculativeFatal`.
//
// So units are published in two ways. `linkAndPublish` publishes a unit for the first time. It may make
// pages of published code writable for a moment, so it runs only before main or while the program's
// thread is not running JIT code. `publishHot` publishes a tier-1 object while the program runs. It
// links on fresh pages, and changes the slots after a barrier that reaches every core (`CoreSync`).
//
// The thread that runs the program's compiled code is called the mutator below.
//
//===----------------------------------------------------------------------===//

#ifndef ECO_JIT_LAZY_ENGINE_H
#define ECO_JIT_LAZY_ENGINE_H

#include "EcoCoreSync.h"
#include "EcoHotSampler.h"
#include "EcoJIT.h"
#include "EcoJITTypes.h"
#include "EcoJitResolver.h"
#include "EcoLoopSwapPage.h"
#include "EcoSpeculation.h"
#include "EcoStubBlock.h"
#include "EcoTiering.h"
#include "EcoUnitCache.h"
#include "EcoUnitCounters.h"
#include "EcoUnitProfile.h"
#include "EcoProgramManifest.h"
#include "EcoProgramModuleLoad.h"
#include "EcoUnitScheduler.h"

#include "EcoObjectLowering.h"
#include "EcoUnitLowering.h"
#include "EcoUnitPlan.h"

#include "mlir/IR/BuiltinOps.h"
#include "mlir/IR/MLIRContext.h"
#include "mlir/IR/OwningOpRef.h"
#include "llvm/ADT/StringSet.h"
#include "llvm/Support/Error.h"

#include "llvm/Support/MemoryBuffer.h"

#include <atomic>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace eco {
class LoweringStats;
}

namespace eco::jit {

class UnitLog;

/// The error of a `linkAndPublish` that failed before anything of the unit stayed linked.
///
/// The unit may therefore be linked again, from another object. `message` returns the text that the
/// error was created with.
class LinkLeftNoTrace : public llvm::ErrorInfo<LinkLeftNoTrace> {
public:
    static char ID;   ///< Identifies the class to LLVM's error handling, by its address.
    /// Creates an error with the message `text`.
    explicit LinkLeftNoTrace(std::string text) : text_(std::move(text)) {}
    void log(llvm::raw_ostream &os) const override { os << text_; }
    std::error_code convertToErrorCode() const override { return llvm::inconvertibleErrorCode(); }

private:
    std::string text_;   // the message
};

/// A function a host supplies to end the run when a unit fails and `start` cannot return the error.
///
/// That is so once `start` has succeeded, and at any time for an initialiser that calls an unpublished
/// function.
///
/// `function` is the public name of the function that the unit was made for: the one whose call
/// requested it, or the unit's head. `error` is a one-line message. Both are valid only during the
/// call.
///
/// It is called at most once in a process, on the thread that found the failure, normally a compile
/// thread. It must not return. If it does, the engine ends the process with status 125.
using LateFailure = std::function<void(llvm::StringRef function, llvm::StringRef error)>;

/// A function called for every object with code of the program's units that an engine publishes, once
/// the object is linked and before a slot or a loop's word leads to its code.
///
/// `tier` is 0 for the first object of `unit`, and 1 for its tier-1 object and for each of its loop
/// entries. The object's code lies in [codeLo, codeHi), from the lowest start to the highest end of its
/// code ranges, and no code of another object lies between them. It is not called for the data unit or
/// for the stub block.
///
/// It runs under the engine's link lock, so the hooks of one engine never run at the same time. The
/// thread is the one that publishes, normally a compile thread. The hook must not take the lock of the
/// link, the code slab or the stack map, wait for the mutator or a compile thread, allocate on the Elm
/// heap, or throw. It may take a lock of its own if nothing else is locked while that one is held.
using PublishHook =
    std::function<void(uint32_t unit, int tier, uint64_t codeLo, uint64_t codeHi)>;

/// Whether an engine can publish tier-1 objects with `LazyEngine::publishHot`, and if not, why.
enum class HotPublication {
    /// `LazyEngineOptions::coreSync` was not set, or `start` has not run. In the first case a later
    /// publication tries to register the barrier.
    Off,
    Ready,              ///< The process is registered for the barrier.
    NoMembarrier,       ///< The kernel, or a seccomp filter, does not provide the barrier.
    /// The unwinder does not lock its cache of unwind data, so code cannot be registered while another
    /// thread walks a stack.
    UnwinderUnlocked,
    Platform,           ///< The host is not x86-64 Linux.
};

/// The points at which the engine calls `LazyEngineOptions::tierSeam`, with which tests inject faults.
///
/// The seam is given a unit, and at some points a lowered object that it may change. Its result is
/// ignored except where stated.
enum class TierSeam {
    /// After the scheduler's job for a code unit lowered its tier-0 object, not taken from the cache.
    /// It may be changed.
    TierZeroLowered,
    HotBeforeLink,     ///< In `publishHot`, after its refusals and before the link. It may throw.
    HotAfterLink,      ///< In `publishHot`, once the object is linked. It may throw.
    /// In `publishHot`, before the slots change. If the seam returns true, `publishHot` returns success
    /// there and changes no slot.
    HotBeforeStores,
    /// In `lowerLoopEntry`, after the entry was lowered. The object may be changed. If the seam returns
    /// true, the entry has failed.
    EntryLowered,
    /// In `publishLoopEntry`, before the entry is compared with the unit's tier-0 code. The object may
    /// be changed.
    EntryBeforeLink,
};

/// The settings of one engine.
///
/// They must already be resolved: the engine reads no environment variable for them. `loadProgram`
/// fills them from its `LoadOptions`. The settings for test hosts are left at their defaults by the
/// shipped hosts.
struct LazyEngineOptions {
    /// The number of compile threads. 0 chooses one from the number of CPUs (`effectiveJitThreads`).
    unsigned threads = 0;
    bool eager = false;                      ///< Whether `start` lowers and links every unit.
    bool verbose = false;                    ///< Whether to print progress lines on stderr.
    std::string fatalPrefix = "eco-run: ";   ///< What the engine's lines on stderr begin with.
    LateFailure lateFailure;                 ///< If null, the engine prints a line and exits with 125.
    CompileThreadHooks compileThreadHooks;   ///< Called on the engine's background threads.
    /// The object cache, or null for none. Not owned; it must outlive the engine.
    UnitObjectCache *unitCache = nullptr;
    /// Where to record the times of start-up and lowering, or null. Not owned; it must outlive the
    /// engine.
    LoweringStats *stats = nullptr;
    /// The time that the unit log's times count from, on the clock of `hotMonotonicNs`. 0 stands for
    /// the time `create` runs.
    uint64_t epochMonotonicNs = 0;
    /// Which units are lowered ahead of their first call. Must not be `Default`. `create` changes it to
    /// `Off` in eager mode, if no thread is left for speculation, or if `tier` is `On` and `tierSync`
    /// is set.
    SpeculatePolicy speculate = SpeculatePolicy::Off;
    /// No speculative job begins while the lowered but unlinked objects take this many bytes or more. 0
    /// stands for `kDefaultSpeculationHeldBytes`.
    uint64_t speculationHeldBytes = 0;
    /// Whether `start` registers the process for the barrier that `publishHot` needs. If it is not set,
    /// the first `publishHot` or `publishLoopEntry` does so, where `hotPublication` is `Off`. Tiering
    /// sets it.
    bool coreSync = false;
    /// Hooks that `create` adds after the engine's own, in this order. Unlike those added between
    /// `create` and `start` by `addPublishHook`, they can be given to `loadProgram`.
    std::vector<PublishHook> publishHooks;
    /// Whether the run tiers. Must not be `Default`. `create` can still turn tiering off; see
    /// `LazyEngine::tierPolicy`.
    TierPolicy tier = TierPolicy::Off;
    TierOff tierOff = TierOff::Default;   ///< Why `tier` is `Off`. Ignored if it is `On`.
    /// The CPU time, in nanoseconds, that a sampling detector must find in a unit to call it hot.
    ///
    /// 0 is forced mode, whatever the detector: units that may tier and that `tierSelect` includes are
    /// queued for tier 1 without being found hot, when they are published, or when main starts if they
    /// were published before.
    uint64_t tierHotNs = (uint64_t)kTierHotCpu.count();
    /// Which of the units that may tier do so in forced mode. In any other mode, a selection other than
    /// `All` keeps every unit at tier 0. For test hosts.
    TierSelection tierSelect;
    /// How long `finishForExit` waits, at most, for the tier work to finish before it stops it. 0 is no
    /// wait. For test hosts.
    std::chrono::milliseconds tierDrainLimit{0};
    /// Forced mode in which a first call waits while its unit is brought to tier 1, if the unit may
    /// tier and `tierSelect` includes it. If the tier job returns an error, the call goes on at tier 0.
    /// In a run that tiers it turns speculation off. For test hosts.
    bool tierSync = false;
    /// Whether a tier job waits to be cancelled before it lowers, so that one is in flight at exit. For
    /// test hosts.
    bool tierHoldLower = false;
    /// Called at the points of `TierSeam`, if not null. `lowered` is null at the points that give no
    /// object. For test hosts.
    std::function<bool(TierSeam point, uint32_t unit, LoweredUnit *lowered)> tierSeam;
    /// How hot units are found. A value other than the default is for test hosts.
    ///
    /// With a detector that counts, units that may tier get counters in their tier-0 code, and a unit
    /// is hot at the latest when a reading finds its count at `tierHotCalls`. It has no effect if the
    /// run does not tier.
    TierDetect tierDetect = kDefaultTierDetect;
    /// The count that makes a unit hot. A lower one does for a unit that the run profile predicts to be
    /// hot, if `kRunProfileLB` is in use. 0 stands for `kTierHotCalls`.
    uint64_t tierHotCalls = 0;
    /// The time between two readings of the counters, in nanoseconds. 0 stands for
    /// `kTierMonitorPeriod`. Used only with a detector that counts.
    uint64_t tierCountScanNs = 0;
    /// The loop-swapping mode. It has no effect unless the run tiers and starts at optimisation level
    /// 0. eco-run sets it with `resolveProductTierSwap`, which gives `kDefaultTierSwap` if the user
    /// does not say otherwise.
    TierSwap tierSwap = TierSwap::Off;
    /// In the lazy modes, the number of back edges after which a loop asks for its entry. 0 stands for
    /// `kTierLoopRequestAfter`, or for 1 under `LazyOnly`. A value above `kTierLoopRequestAfterMax`
    /// counts as that.
    uint64_t tierLoopRequestAfter = 0;
    /// What tier-0 code records about the targets of its calls, to guide the unit's tier-1 lowering.
    ///
    /// It has no effect unless the run tiers and starts at optimisation level 0, and only units that
    /// may tier record. eco-run sets it with `resolveProductTierProfile`. This profile is of the
    /// present run only, unlike the run profile below.
    UnitProfiling tierProfile = UnitProfiling::None;
    /// The fewest calls a call site must have counted for its targets to be used. A negative value
    /// stands for `kTierSiteSamplesMin`. 0 uses every counted target whose name is known, up to
    /// `kTierArmsMax` of a site.
    int64_t tierProfileMin = -1;
    /// Whether a tier job that finds no object for this run's call targets looks for the one that the
    /// manifest recorded for the unit, made with the targets of an earlier run.
    ///
    /// It applies only with `manifest` and `tierProfile`. Test hosts can turn it off, to measure its
    /// effect.
    bool tierFeedbackFallback = true;
    /// How the run uses the run profile, the cache's record of which units earlier runs of the program
    /// found hot. It has no effect without `unitCache` or tiering.
    eco::run::cache::RunProfileMode runProfile = eco::run::cache::RunProfileMode::Off;
    /// What the run profile is used for in mode `On`: a set of the bits `kRunProfileLB`,
    /// `kRunProfileSD` and `kRunProfilePT`. `create` drops `kRunProfileLB` if the detector does not
    /// count, and always drops `kRunProfilePT`, which is not built.
    uint8_t runProfileUse = 0;
    /// Whether every unit in the program's own record is predicted to be hot, however weak the
    /// evidence, up to `kProfilePredictMax` of them. For test hosts.
    bool runProfileTrust = false;
    /// Whether `start` works in a simpler and slower order: the data unit's slices are cloned from a
    /// clone of the whole data unit and lowered one after another, and the symbols of the stubs, slots,
    /// counters and swap words are defined at once. The objects are meant to be the same. For test
    /// hosts.
    bool startupEager = false;
    /// Called once before `create` returns an error, if not null. The module, its context and the
    /// `EcoJIT` still exist then, so a caller can wait here for a thread of its own that uses them.
    std::function<void()> beforeCreateFails;
    /// The split facts of the frozen module, bound to it, or null if `create` is to compute them. With
    /// `moduleLoad` they must be given, and that load binds them.
    std::unique_ptr<SplitFacts> prebuiltFacts;
    /// The scan of the frozen module, or null. It must be set if the bodies of some functions have not been read. The split
    /// facts are computed from it. It is kept after `create` only if the facts for tier 1 may need it.
    std::shared_ptr<symscan::ProgramScan> scan;
    /// The cache keys that earlier runs of the program recorded for its units, or null. The engine
    /// reads it, and records the keys it computes, only with `unitCache`.
    std::shared_ptr<ProgramManifest> manifest;
    /// Whether a key from the manifest under which the cache had no object is also computed, and the
    /// two compared. The computed key is then the one used. For test hosts.
    bool manifestVerifyKeys = false;
    /// The load of the frozen module on another thread, if `create` is given no module, or null. See
    /// `LazyEngine::sourceModule`.
    std::shared_ptr<ProgramModuleLoad> moduleLoad;
    /// The encoded split facts of `kTierUpLevel` from the program cache, or null. `prepareTier` decodes
    /// them. If they are bad it calls `tierFactsBad` and computes them.
    std::unique_ptr<llvm::MemoryBuffer> cachedTierFacts;
    /// Called with the reason when `cachedTierFacts` are bad, if not null, on the thread that runs
    /// `prepareTier`.
    std::function<void(const std::string &why)> tierFactsBad;
    /// Whether split facts that `prepareTier` computes are to be encoded for the sink of
    /// `LazyEngine::setTierFactsSink`.
    bool storeTierFacts = false;
};

/// What the unit cache knows about one object of a unit that is not linked yet.
struct HeldCacheEntry {
    UnitCacheKey key;    ///< The key the object is stored under, or is to be stored under.
    bool hit = false;    ///< Whether the object came from the cache.
    /// The facts to store with the object, already encoded, if they were encoded when the object was
    /// made. That is so for the slices of the data unit, whose facts are merged into one `LoweredUnit`
    /// afterwards. Otherwise empty.
    std::string facts;
};

/// A lowered unit that waits to be linked.
struct HeldUnit {
    LoweredUnit lowered;      ///< The objects. Their diagnostics are printed when the unit is published.
    /// The size of the objects, their diagnostics, and the names of their bodies and external symbols,
    /// in bytes.
    uint64_t bytes = 0;
    /// One entry for each object, first `lowered.object` and then those of `lowered.moreObjects`, or
    /// empty if there is no cache.
    std::vector<HeldCacheEntry> cached;
};

/// Returns why the calling thread is making a unit. It is `TierUp` also while the thread prepares the
/// split facts for tier 1, and normally `LowerReason::Start` while it does no such work.
///
/// `Start` is also the reason for the units that `start` makes outside eager mode. The value is set
/// before `CompileThreadHooks::unitBegins` is called, so that hook may ask.
LowerReason currentLoweringReason();

/// Parks the calling thread for ever if the LLVM fatal error it is in need not end the run. Returns if
/// it must.
///
/// A host calls it from its handlers of LLVM's fatal errors and failed allocations. LLVM ends the
/// process when such a handler returns, so a thread that must not end the run can only stop.
///
/// A thread that has set a `ThreadFatalPark` calls that function, which does not return. Otherwise the
/// thread is parked if all of this holds: it is a compile thread, an engine is running, the thread is
/// at work for a reason that `absorbableLowerReason` accepts, it is inside the backend stage
/// (`inUnitBackendStage`), and the scheduler counts the work as such a job. The backend stage is
/// required because before it the thread may hold a lock of the shared MLIR context, which would then
/// never be released.
///
/// The unit's speculative job is taken as failed, so a first call lowers it again; a tier job leaves
/// its unit at tier 0, and a loop entry that was being lowered is given up. `beforePark` may be null.
/// Otherwise it is called with `reason` on this thread, once it is certain that the thread will be
/// parked. It must not call the engine, whose scheduler may be locked then.
void absorbSpeculativeFatal(const char *reason, void (*beforePark)(const char *reason) = nullptr);

/// A function that `absorbSpeculativeFatal` calls first on the thread that set it. It is passed the
/// arguments of that call, must do with `beforePark` as described there, and must not return.
using ThreadFatalPark = void (*)(const char *reason, void (*beforePark)(const char *reason));
/// Sets the `ThreadFatalPark` of the calling thread, or clears it if `park` is null.
///
/// It is for a thread that is not a compile thread but whose LLVM fatal errors must not end the run.
void setThreadFatalPark(ThreadFatalPark park);

/// Returns whether an LLVM fatal error in work done for `reason` may be absorbed, which is so for
/// speculative and tier jobs. They hold no lock of the link, the code slab or the stack map while they
/// lower, and the run can go on without their result. A first call cannot.
constexpr bool absorbableLowerReason(LowerReason reason) {
    return reason == LowerReason::Speculative || reason == LowerReason::TierUp;
}

/// Installs handlers for LLVM's fatal errors and failed allocations, for a host that has none.
///
/// They call `absorbSpeculativeFatal`. If that returns, they print a line and end the process with
/// status 125, without `exit`, so that no compile thread runs exit handlers. The line is
/// "<prefix>cannot lower or link <function>: LLVM error: <reason>" on a compile thread that is making a
/// unit, and "<prefix>LLVM error: <reason>" otherwise.
///
/// Only the first call in a process has an effect, so its `prefix` stays.
void installDefaultFatalHandlers(llvm::StringRef prefix);

/// Returns the public name of the function that the calling thread is making a unit for, "<data unit>"
/// while it makes the data unit, or an empty string if it is making none.
///
/// In work on tier-0 code that was begun for a first call, it is the function that was called. In
/// other work on a code unit it is the unit's head, except that while a loop entry is lowered it is
/// the function with the loop. It is meant for a host's handler of LLVM's fatal errors. The name is
/// valid until the work ends.
llvm::StringRef currentLoweringFunction();

/// Where the split facts of `kTierUpLevel` came from.
enum class TierFactsSource : uint8_t {
    None,     ///< There are none: `prepareTier` has not run or has failed.
    Base,     ///< They are the facts of the base level, which has the same parameters.
    Built,    ///< `prepareTier` computed them.
    Loaded,   ///< They were decoded from the program cache.
};
/// Returns "none", "base", "built" or "loaded". The text is static.
const char *tierFactsSourceName(TierFactsSource s);

/// A program that is lowered while it runs.
///
/// `create` makes an engine and `start` gets it ready. The host then runs the program:
///
/// 1. It calls `stackMapsComplete` on the mutator, the thread that will run the program.
/// 2. It calls `markMainStarted` on the mutator, and enters `address("eco_main")`. The program's calls
///    then reach `resolve` when they need a unit that is not published.
/// 3. It calls `finishForExit` before the process exits, on every path.
///
/// Destroying the engine frees the program's code, so nothing of the program may run after that. The
/// destructor waits for the compile threads to end, except those that `absorbSpeculativeFatal` has
/// parked.
///
/// At most one engine per process is started at a time. It is registered as the target of the resolver
/// from `start` until it is destroyed.
class LazyEngine final : public ResolveTarget {
public:
    /// Creates an engine for a program, with its compile threads, and lowers nothing yet.
    ///
    /// `frozen` is the program's module after the closed-world pipeline and `prepareSplitSource`, in
    /// `context`, with multithreading enabled. It may be null if `options` have both `moduleLoad` and
    /// `prebuiltFacts`. `plan` is the module's unit plan. `jit` must have the runtime's symbols
    /// registered, and must not be used by another engine.
    ///
    /// The split facts are computed here unless `options` have them. Settings that cannot work together
    /// are resolved here too: speculation and tiering may be turned off, as `speculatePolicy` and
    /// `tierPolicy` then show.
    ///
    /// Returns an error if a started engine exists, if the context has multithreading off or no LLVM
    /// dialect, if there is neither a module nor both of what may replace it, if the split facts cannot
    /// be computed, if the unit log that `ECO_RUN_UNIT_LOG` asks for cannot be opened, or, in a run
    /// that tiers, if `options.tierSelect` names a function that is not the head of a unit.
    /// `options.beforeCreateFails` runs before that.
    static llvm::Expected<std::unique_ptr<LazyEngine>>
    create(std::unique_ptr<mlir::MLIRContext> context, mlir::OwningOpRef<mlir::ModuleOp> frozen,
           UnitPlan plan, ObjectLoweringOptions lowering, std::unique_ptr<EcoJIT> jit,
           LazyEngineOptions options);

    /// Gets the program ready to run. Must be called once.
    ///
    /// It writes the stubs, registers this engine as the target of the resolver, and links the data
    /// unit. It then has the compile threads lower and link the start-up units and the pinned units, or
    /// every unit in eager mode, and waits for them.
    ///
    /// Returns a `LoweringError` with the first failure, or one if another engine is already
    /// registered. The engine is then of no further use, but may stay registered until it is destroyed.
    llvm::Error start();

    /// Returns a module with the members of `unit` and what they need, cloned from the frozen module:
    /// stage 1 for a code unit. It waits as `sourceModule` does, and fails when that fails.
    llvm::Expected<mlir::OwningOpRef<mlir::ModuleOp>> buildUnitModule(uint32_t unit);
    /// Returns a module with the program's global data, cloned from the frozen module.
    ///
    /// If `maxGlobalsPerObject` is not 0, the data are divided into slices of about that many
    /// definitions, and the module is slice `part`. `definitions`, if not null, then receives the
    /// number of definitions in all slices. See `buildDataUnitModuleFor`. It waits as `sourceModule`
    /// does.
    llvm::Expected<mlir::OwningOpRef<mlir::ModuleOp>>
    buildDataUnitModule(unsigned maxGlobalsPerObject = 0, unsigned part = 0,
                        uint64_t *definitions = nullptr);
    /// Links `lowered`, the tier-0 objects of `unit`, and publishes the unit: stage 3.
    ///
    /// `unit` is a code unit that is not published yet, or `dataUnitId()`. Once `start` has returned, a
    /// `MutatorParked` must exist during the call, held by any thread, or the process is aborted, since
    /// the link may make pages with published code writable. Calls wait for each other and for the
    /// other functions that link.
    ///
    /// It checks the symbols that the objects use, links them, runs the initialisers in the first
    /// object, calls the publication hooks, and stores the address of each body in its slot. The
    /// mutator runs the new code once it has made its own instruction stream coherent, as `resolve`
    /// does.
    ///
    /// The error is a `LinkLeftNoTrace` if nothing of the unit stayed linked. After any other error the
    /// unit must not be linked again.
    llvm::Error linkAndPublish(uint32_t unit, LoweredUnit lowered);
    /// Links `lowered`, a tier-1 object of the published code unit `unit`, and points the unit's slots
    /// at it, while the mutator may be running JIT code or walking its stack.
    ///
    /// `lowered` must come from a request of `hotUnitRequestFor`. It may be called on any thread but
    /// the mutator, once `start` has returned. Calls wait for each other and for the other functions
    /// that link. No `MutatorParked` is needed.
    ///
    /// It returns an error, before it links anything, if:
    ///
    /// - `start` has not returned, or the engine cannot publish tier-1 objects (`hotPublication`);
    /// - `unit` is the data unit, unknown, pinned, not wholly published, or has a tier-1 object;
    /// - `lowered` did not keep the ABI of its members (`abiStable`), has more than one object or none,
    ///   or its bodies are not `__eco_hot.<n>` for the members `n` in order;
    /// - the object refers to a body that it does not define, or to the unit's counters, profile block
    ///   or swap words, apart from the parts of the swap page that its loop entries use;
    /// - the object uses an unknown symbol, or its record of which functions cannot collect garbage
    ///   contradicts what earlier units relied on;
    /// - the link, by an estimate that can be too high, would leave less than `kTierSlabReserve` of the
    ///   code slab free.
    ///
    /// The object is linked on pages that hold no other code, and described to the unwinder, the stack
    /// map and the object listeners. The publication hooks are called with tier 1. Then comes the
    /// barrier of `CoreSync`, after which every core sees the new code, and then one store for each
    /// member's slot, which cannot fail. Under a mode of `TierSwap` that keeps the slots at tier 0
    /// there are no such stores. Loops of the unit may then ask for their entries or move, as the mode
    /// says.
    ///
    /// An error here never ends the run, and the unit keeps running its tier-0 code. If the link
    /// failed, nothing of the object is defined. If a later step failed, the object stays linked but
    /// cannot be reached. If the link or a later step throws `std::bad_alloc`, the run does end.
    ///
    /// It writes rows to the unit log but none to the lowering statistics. It runs no initialiser: the
    /// link refuses an object that has one. The tier-0 object stays linked, since frames of it can be
    /// on the stack.
    llvm::Error publishHot(uint32_t unit, LoweredUnit lowered);
    /// Returns whether `publishHot` can work, and if not why.
    ///
    /// The value is `Off` until `start` runs. If `start` leaves it `Off`, the first `publishHot` or
    /// `publishLoopEntry` after it has succeeded changes it to `Ready` or `NoMembarrier`. May be called
    /// on any thread.
    HotPublication hotPublication() const { return hotPublication_.load(); }
    /// The type of a publication hook, `eco::jit::PublishHook`.
    using PublishHook = eco::jit::PublishHook;
    /// Adds `hook`, to be called after the hooks added before it.
    ///
    /// It must be called before `start`, on the thread that will call that. A later call prints a
    /// message and aborts the process, because the hooks are read without a lock. Callers of
    /// `loadProgram` pass hooks in `LoadOptions::publishHooks`.
    void addPublishHook(PublishHook hook);
    /// Returns the request with which stage 2 lowers the tier-0 object of `unit`, which may be
    /// `dataUnitId()`.
    ///
    /// It is the same at every call once `start` has begun to lower units, even after tiering has
    /// stopped, so the unit's cache key is too.
    UnitRequest request(uint32_t unit) const;
    /// Makes the tier-0 objects of `unit`, which may be `dataUnitId()`: stages 1 and 2.
    ///
    /// With a unit cache the objects are looked up there first. A cached object is used only if it
    /// defines what the unit must define. If `cancel` is not null and becomes true, the work may stop,
    /// with a `LoweringCancelled` error. Several threads may call this at once.
    llvm::Expected<HeldUnit> produceHeld(uint32_t unit, const std::atomic<bool> *cancel);
    /// Prints the diagnostics of `held` on stderr and publishes the unit: stage 3 for a unit from
    /// `produceHeld`.
    ///
    /// The rules of `linkAndPublish` apply. If the link of a cached object failed and left no trace,
    /// the unit is lowered again and linked once more, and the entries that may be at fault are removed
    /// from the cache, unless the new objects fail with the same message. New objects are handed to the
    /// cache only after the unit is published.
    llvm::Error publishHeld(uint32_t unit, HeldUnit held);
    /// Puts `units` first in the order of speculative lowering. See `UnitScheduler::seedSpeculation`.
    void seedSpeculation(std::span<const uint32_t> units);
    /// Returns which units are lowered ahead of their first call. Does not change after `create`.
    SpeculatePolicy speculatePolicy() const { return options_.speculate; }
    /// Returns the number of compile threads that may lower ahead.
    unsigned speculativeThreads() const;

    /// Returns the address of the stub of the function with the public name `n`, or 0 if the program
    /// has no such function or `start` has not written the stubs yet.
    uint64_t address(llvm::StringRef n) const;
    /// Returns the address of the present body of function `i`, after waiting until its unit is
    /// published.
    ///
    /// It is called by the resolver, on the mutator. If the unit cannot be made, the run ends and this
    /// does not return.
    void *resolve(uint32_t i) override;

    /// Declares, for as long as it lives, that the mutator runs no JIT code.
    ///
    /// Either the mutator waits in the resolver, or it is the thread that publishes a unit itself.
    /// `linkAndPublish` needs one once `start` has returned, since a link may make pages with published
    /// code writable, and such a page may not be executable meanwhile. The engine only counts these
    /// objects and does not check that the claim is true. The engine must outlive them.
    class MutatorParked {
    public:
        /// Declares that the mutator is parked, for the engine `e`.
        explicit MutatorParked(LazyEngine &e) : e_(e) { e_.parked_.fetch_add(1); }
        ~MutatorParked() { e_.parked_.fetch_sub(1); }
        MutatorParked(const MutatorParked &) = delete;
        MutatorParked &operator=(const MutatorParked &) = delete;

    private:
        LazyEngine &e_;   // the engine whose `parked_` counts this object
    };
    /// Ends the run because an initialiser of a unit called function `i` through its stub while the
    /// function was not published.
    ///
    /// The initialiser runs under the link lock, so waiting for the unit would never end.
    [[noreturn]] void failFromInitialiser(uint32_t i) override;
    /// Tells the engine that the program's main is about to start.
    ///
    /// It must be called once, on the mutator, as the last thing before main. It starts the search for
    /// hot units if the run tiers, and speculation if the policy has any. If a sampling detector cannot
    /// start, tiering is turned off (`tierOff`), unless the run is in forced mode or also counts. With
    /// `tierSync`, it waits before it returns for the tier jobs of the units published so far that may
    /// tier and are selected.
    void markMainStarted();
    /// Checks that the program's code can run on the calling thread, which must be the mutator, and
    /// gets the thread ready for it.
    ///
    /// Call it after `start` and before any code of the program runs. It makes the thread's instruction
    /// stream coherent with what the compile threads wrote. It returns whether the stack maps of the
    /// units linked so far are consistent, and prints a message on stderr if they are not. If the code
    /// uses thread-local offsets that are wrong for this thread, it ends the process with status 125.
    bool stackMapsComplete();
    /// Returns the run's counts so far. May be called on any thread. Those of a running program are not
    /// from a single moment.
    LazyTotals totals() const;
    /// Returns whether the run tiers: `On`, or `Off` if it was not asked for, cannot work in this run,
    /// or `stopTiering` was called. It stays `On` if tiering ends because `prepareTier` failed. May be
    /// called on any thread.
    TierPolicy tierPolicy() const { return tierOn_.load() ? TierPolicy::On : TierPolicy::Off; }
    /// Returns why tiering is off, or `None` while `tierPolicy` is `On`. May be called on any thread.
    TierOff tierOff() const { return tierOff_.load(); }
    /// Returns the reason a detector gave for not starting in `markMainStarted`, or an empty string.
    ///
    /// It can be set while tiering goes on, in forced mode. Read it on the thread that called
    /// `markMainStarted`. The reference is valid as long as the engine.
    const std::string &tierOffDetail() const { return tierOffDetail_; }
    /// Returns `LazyEngineOptions::tierHotNs`: the sampled CPU time, in nanoseconds, that makes a unit
    /// hot, or 0.
    uint64_t tierHotNs() const { return options_.tierHotNs; }
    /// Returns how the run finds hot units. It is `Sample` also when `create` turned tiering off.
    TierDetect tierDetect() const { return counting_.empty() ? TierDetect::Sample : options_.tierDetect; }
    /// Returns the count that makes a unit hot when the detector counts. A unit that the run profile
    /// predicts to be hot needs fewer, if `kRunProfileLB` is in use.
    uint64_t tierHotCalls() const { return options_.tierHotCalls; }
    /// Returns the hot source if it both samples and counts, or null. It lives as long as the engine.
    const EitherSource *eitherSource() const { return eitherSource_; }
    /// Returns why sampling could not start in a run that then went on with counting alone, or an empty
    /// string.
    ///
    /// Read it on the thread that called `markMainStarted`. The reference is valid as long as the
    /// engine.
    const std::string &tierSamplingOffDetail() const { return tierSamplingOffDetail_; }
    /// Returns what the tier-0 code of `unit` counts. It is `None` for a unit that may not tier, for
    /// the data unit and for an unknown unit. Does not change after `create`.
    UnitCounting unitCounting(uint32_t unit) const {
        return unit < counting_.size() ? (UnitCounting)counting_[unit] : UnitCounting::None;
    }
    /// Returns the run's loop-swapping mode.
    ///
    /// It is `Off` if `create` found that the run does not tier or does not start at optimisation level
    /// 0. It does not change when tiering stops later.
    TierSwap tierSwap() const { return swapSites_.empty() ? TierSwap::Off : options_.tierSwap; }
    /// Returns the kind of call-target profile that was asked for. Whether a unit has one is for
    /// `unitProfiling`.
    UnitProfiling tierProfile() const { return options_.tierProfile; }
    /// Returns how the run uses the run profile, the record of earlier runs. It is `Off` if that was
    /// asked for, if there is no unit cache, or if `create` found that the run does not tier.
    eco::run::cache::RunProfileMode runProfileMode() const;
    /// Returns why the run uses no run profile, or an empty string if it uses one.
    std::string runProfileOffReason() const;
    /// Returns the techniques that the run profile is used for, a set of the `kRunProfile...` bits. It
    /// is 0 unless `runProfileMode` is `On`.
    uint8_t runProfileUse() const;
    /// Returns which of the techniques asked for were dropped and why, or an empty string.
    std::string runProfileUseDropped() const;
    /// Adds the present state of the run to the run profile now, as if the units had been observed for
    /// long enough. For test hosts. It does nothing without a run profile, before main has started,
    /// or if the monitor of hot units was never started. It must not be called on the monitor's thread.
    void runProfileFlush();
    /// Returns whether the tier-0 code of `unit` is lowered with points at which its loops, if it has
    /// any that qualify, can move to tier 1. Does not change after `create`.
    bool unitSwapSites(uint32_t unit) const { return unit < swapSites_.size() && swapSites_[unit]; }
    /// Returns the page with the words that loop swapping uses, or null if there is none: before
    /// `start`, and when the mode is `Off`. It lives as long as the engine.
    const SwapPage *swapPage() const { return swapPage_.get(); }
    /// Returns the site id of loop site `k` of `unit`, or UINT32_MAX if it has none.
    ///
    /// In the lazy modes each unit that may tier owns a range of site ids, enough for every site it can
    /// have. An id therefore does not mean that the site exists.
    uint32_t loopSiteId(uint32_t unit, uint32_t k) const;
    /// Looks for loops that have asked for an entry, and returns the site ids of those that were not
    /// seen before.
    ///
    /// The monitor thread calls it after each of its rounds. If `forward` is true, each request is
    /// passed to the scheduler. A loop whose request it does not accept gets no entry.
    std::vector<uint32_t> scanLoopRequests(bool forward);
    /// Returns what the scheduler did about the loop entry of site id `site`: `None` if it was never
    /// asked for it.
    EntryState loopEntryState(uint32_t site) const;
    /// Lowers the entry for the loop of site id `site` of `unit`, as an object of its own, and keeps it
    /// for `publishLoopEntry`. The unit cache is not used.
    ///
    /// The scheduler calls it on a compile thread. `queuedAt` is when the request reached the
    /// scheduler. If `cancel` is not null and becomes true, the work may stop.
    TierLowerResult lowerLoopEntry(uint32_t unit, uint32_t site,
                                   std::chrono::steady_clock::time_point queuedAt,
                                   const std::atomic<bool> *cancel);
    /// Links the loop entry that `lowerLoopEntry` kept and lets the loop use it. Returns `Armed`, or
    /// another state if there will be no entry.
    ///
    /// The unit must be published at tier 1. It must not be called on the mutator, which may be running
    /// JIT code. The rules on running out of memory are those of `publishHot`.
    EntryState publishLoopEntry(uint32_t unit, uint32_t site);
    /// Returns the words that tier-0 code counts in, or null if the detector does not count or `start`
    /// has not taken them yet. They live as long as the engine.
    const CounterPage *counterPage() const { return counterPage_.get(); }
    /// Returns what the tier-0 code of `unit` records about its call targets. It is `None` for a unit
    /// that may not tier and for the data unit. `start` changes it to `None` for all units if the code
    /// slab has no room for the profile.
    UnitProfiling unitProfiling(uint32_t unit) const {
        return unit < profiling_.size() ? (UnitProfiling)profiling_[unit] : UnitProfiling::None;
    }
    /// Returns the memory of the call-target profile, or null if there is none: before `start`, and
    /// without profiling. It lives as long as the engine.
    const ProfileArena *profileArena() const { return profileArena_.get(); }
    /// Returns a text if `start` turned the call-target profile off because the code slab has no room
    /// for it, and otherwise an empty string. The reference is valid as long as the engine.
    const std::string &profileOff() const { return profileOff_; }
    /// Returns the address that the tier-0 code of `unit` counts its call targets at, or 0 if there is
    /// none yet or it does not count them. It is the unit's profile block, or the arena's shared sink
    /// if there was no room for one. May be called on any thread.
    uint64_t profileBlock(uint32_t unit) const;
    /// Returns what the words of `unit`'s profile block mean, or an empty layout if it has none. May be
    /// called on any thread.
    ProfileLayout profileLayout(uint32_t unit) const;
    /// Returns the feedback made from the call-target profile of `unit`, or null if there is none, for
    /// example because the profile was not read yet or no call site qualified. May be called on any
    /// thread.
    std::shared_ptr<const UnitFeedback> profileFeedback(uint32_t unit) const;
    /// Returns the totals of the call-target profile over all units. May be called on any thread.
    ProfileSummary profileSummary() const;
    /// Returns the evaluator descriptors of the program by address, or null if there is no call-target
    /// profile or the data unit is not linked yet. The table does not change once it is returned, and
    /// lives as long as the engine.
    const DescriptorNames *descriptorNames() const {
        return descNamesReady_.load(std::memory_order_acquire) ? &descNames_ : nullptr;
    }
    /// Returns how many tier jobs may be lowered at once. It is 0 if `create` found that the run does
    /// not tier, and 1 if a speculative thread does the work for want of a tier thread.
    unsigned tierThreads() const { return tierThreads_; }
    /// Returns whether `unit` may be lowered at tier 1, by the rule of `eco::jit::tierEligible`. The
    /// data unit may not. Does not change after `create`, and does not depend on whether the run tiers.
    bool tierEligible(uint32_t unit) const {
        return unit < tierEligible_.size() && tierEligible_[unit] != 0;
    }
    /// Returns the number of units for which `tierEligible` is true.
    uint32_t tierEligibleUnits() const { return tierEligibleCount_; }
    /// Returns how far `unit` has come towards tier 1. May be called on any thread.
    TierState tierState(uint32_t unit) const;
    /// Stops tiering for the rest of the run, with the reason `why`, which `tierOff` returns from then
    /// on.
    ///
    /// Tier work that is queued or not linked yet is dropped. Units already at tier 1 stay there. If
    /// tiering is off already, only the reason changes. May be called on any thread.
    void stopTiering(TierOff why);
    /// Gets the split facts of `kTierUpLevel` ready for the tier jobs. Returns false if it failed or
    /// was cancelled. A `cancel` that is set may be noticed late or not at all.
    ///
    /// They are the base facts if the two levels have the same parameters. Otherwise they are decoded
    /// from the program cache or computed on the calling thread, once the frozen module is there. The
    /// scheduler calls it at most once, on a compile thread, before it calls `lowerHot`.
    bool prepareTier(const std::atomic<bool> &cancel);
    /// Makes the tier-1 object of `unit`, or finds it in the unit cache, and keeps it for
    /// `publishHotUnit`.
    ///
    /// The scheduler calls it, on a compile thread, after `prepareTier` returned true. `queuedAt` is
    /// when the unit was queued. If `cancel` is not null and becomes true, the work may stop. The
    /// result says whether an object was kept.
    TierLowerResult lowerHot(uint32_t unit, std::chrono::steady_clock::time_point queuedAt,
                             const std::atomic<bool> *cancel);
    /// Looks for the tier-1 object of `unit` in the unit cache through the program's manifest. This
    /// needs neither the frozen module nor the facts of `prepareTier`.
    ///
    /// Returns `Lowered` if it found the object, which is kept for `publishHotUnit`. Otherwise returns
    /// `Deferred` or, if cancelled, `Cancelled`, or `Abandoned` if memory ran out. A later `lowerHot`
    /// of the unit, if there is one, does not repeat a lookup made here. The scheduler calls it as it
    /// does `lowerHot`, but before the facts are ready.
    TierLowerResult lookupHot(uint32_t unit, std::chrono::steady_clock::time_point queuedAt,
                              const std::atomic<bool> *cancel);
    /// Publishes the object that `lowerHot` or `lookupHot` kept for `unit`, with `publishHot`. Returns
    /// whether that worked. If not, the unit stays at tier 0.
    ///
    /// The scheduler calls it. An object that was not in the unit cache is handed to it afterwards.
    bool publishHotUnit(uint32_t unit);
    /// Returns whether `LazyEngineOptions::tierFeedbackFallback` is set.
    bool tierFeedbackFallback() const { return options_.tierFeedbackFallback; }
    /// Returns the source that says how hot units are, or null if `create` found that the run does not
    /// tier. It lives as long as the engine.
    HotSource *hotSource() const { return hotSource_.get(); }
    /// Returns the monitor that reads the hot source, or null in the same case. It lives as long as the
    /// engine.
    HotMonitor *hotMonitor() const { return hotMonitor_.get(); }
    /// Returns how many units the monitor has found hot so far.
    uint32_t tierUnitsOver() const { return hotMonitor_ ? hotMonitor_->unitsOver() : 0; }
    /// Returns what speculation did for `unit` before its first call. May be called on any thread.
    SpeculationNote speculationNote(uint32_t unit) const;
    /// Stops the engine's background work, for the exit of the process.
    ///
    /// Queued speculative and tier work is dropped. Speculative jobs that no first call waits for, and
    /// tier jobs that are being lowered, are told to stop, and then work in progress is waited for.
    /// Units published so far can still run. A first call of another unit is in general not served any
    /// more, and then does not return. With `tierDrainLimit` it waits for the tier work, up to that
    /// limit, before it drops or stops any. At the end the search for hot units is over, the last lines
    /// of the unit log are written, and the values for `tierTestCheck` are recorded.
    ///
    /// A later call does nothing more. It must not be called on a compile thread. The engine also calls
    /// it through `eco_set_before_exit_hook`, when the runtime exits.
    void finishForExit();
    /// Returns the number of compile threads.
    unsigned compileThreads() const;
    /// Returns the number of units that `start` had to link because one of their members cannot wait
    /// for a first call.
    unsigned pinnedUnits() const { return pinnedUnits_; }
    /// Returns whether units are lowered when first called, which is so except in eager mode.
    bool lazy() const { return !options_.eager; }
    /// Returns the object that links and holds the code. It lives as long as the engine.
    EcoJIT &jit() { return *jit_; }
    /// Returns the frozen module, or null if it is loaded by `moduleLoad`, even once that is done. It
    /// belongs to the engine and must only be read.
    mlir::ModuleOp frozenModule() const { return module_ ? *module_ : mlir::ModuleOp(); }
    /// Returns the frozen module, waiting for `moduleLoad` if it loads it.
    ///
    /// The caller must hold no lock. Returns an error if the load failed or was stopped for the exit.
    /// The module must only be read, and lives as long as the engine.
    llvm::Expected<mlir::ModuleOp> sourceModule();
    /// Returns the load of the module on another thread, or null. It is valid as long as the engine.
    ProgramModuleLoad *moduleLoad() const { return options_.moduleLoad.get(); }
    /// Returns where the split facts of `kTierUpLevel` came from. May be called on any thread.
    TierFactsSource tierFactsSource() const { return tierFactsSource_.load(std::memory_order_acquire); }
    /// Returns how long `prepareTier` took to decode or compute the facts, in nanoseconds, without the
    /// wait for the module. It is 0 unless that gave the facts.
    uint64_t tierFactsWorkNs() const { return tierFactsWorkNs_.load(std::memory_order_relaxed); }
    /// Sets the function that receives, encoded, the facts that `prepareTier` computed, if
    /// `storeTierFacts` is set.
    ///
    /// Encoded facts that wait for a sink are passed to it at once, or dropped if `sink` is null. The
    /// sink is called under a lock, on the thread of `prepareTier` or of this call, so it must not call
    /// this function. May be called on any thread.
    void setTierFactsSink(std::function<void(std::string)> sink);
    /// Returns the split facts of the level the run starts with. They live as long as the engine.
    const SplitFacts &baseFacts() const { return *facts_; }
    /// Returns the unit plan. It lives as long as the engine.
    const UnitPlan &plan() const { return plan_; }
    /// Returns the stubs, or null before `start` has written them. They live as long as the engine.
    const StubBlock *stubs() const { return stubs_.get(); }
    /// Returns the id of the data unit, which is one more than the last id in the plan.
    uint32_t dataUnitId() const { return (uint32_t)plan_.units.size(); }
    /// Returns the engine that is the target of the resolver, or null. The pointer is valid until that
    /// engine is destroyed.
    static LazyEngine *running();

    ~LazyEngine() override;

private:
    /// Creates an engine that has nothing, for `create` to fill in.
    LazyEngine() = default;
    friend void absorbSpeculativeFatal(const char *reason, void (*beforePark)(const char *reason));

    /// Does the `Lower` step of the scheduler for `unit`: makes its objects and keeps them in `held_`.
    ///
    /// `requester` is the function whose call asked for the unit, or `kNoRequester`. A failure is
    /// reported with `reportFailure`, except that of a speculative job.
    LowerOutcome lowerUnit(uint32_t unit, uint32_t requester, LowerReason reason,
                           const std::atomic<bool> *cancel);
    /// What `produce` uses the unit cache for: to look the objects up, only to compute the keys that
    /// new objects are stored under, or nothing.
    enum class CacheUse { Lookup, KeyOnly, None };
    /// Does the work of `produceHeld`, using the cache as `use` says.
    llvm::Expected<HeldUnit> produce(uint32_t unit, const std::atomic<bool> *cancel, CacheUse use);
    /// Makes the objects of the data unit when it is divided into slices, several at once if the
    /// scheduler can run them so.
    llvm::Expected<HeldUnit> produceDataSlices(const std::atomic<bool> *cancel, CacheUse use);
    /// Makes the same objects as `produceDataSlices` in the way of `startupEager`: one after another,
    /// each cloned from a module with the whole data unit.
    llvm::Expected<HeldUnit> produceDataSlicesSerial(const std::atomic<bool> *cancel, CacheUse use);
    /// Computes the cache key of the object that `request` makes from `module`, an object of `unit`,
    /// and puts it in `entry.key`. If `lookup` is true, also looks the object up.
    ///
    /// Returns true, with the object in `out` and `entry.hit` set, if an object was found and may be
    /// used. An object of kind `HotUnit` must also be one that `hotObjectRefusal` accepts, as a tier-1
    /// object made in this run must. An entry that fails the checks is reported to the cache, which
    /// removes it.
    ///
    /// The key is recorded in the manifest under `manifestId`, which is the unit's id or the slice's
    /// number, unless that is UINT32_MAX. `known`, if not null, is the key that the manifest had for
    /// this request and under which the cache had no object. It is then used as the key, with no digest
    /// of `module` and no lookup, unless `manifestVerifyKeys` is set. If `recordStats` is false, the
    /// lowering statistics get nothing.
    bool cacheLookup(uint32_t unit, CachedKind kind, mlir::ModuleOp module,
                     const UnitRequest &request, bool lookup, bool recordStats,
                     HeldCacheEntry &entry, LoweredUnit &out, uint32_t manifestId,
                     const UnitCacheKey *known = nullptr);
    /// Looks an object up under the key that the program's manifest has for `request`, without its
    /// module.
    ///
    /// Returns true, with the object in `out` and its key in `entry`, if one was found and may be used.
    /// Otherwise the caller must do it the usual way. That includes the case that there is no manifest.
    /// An entry that fails the checks is reported to the cache, which removes it.
    ///
    /// `manifestId` is as in `cacheLookup`. `dataNames` is needed for the data unit only: the names
    /// that the object must define. If the manifest has a key but the cache has no object for it,
    /// `*absent` receives the key, if `absent` is not null. `count` is whether the lookup counts in the
    /// statistics of the manifest.
    bool manifestLookup(uint32_t unit, uint32_t manifestId, CachedKind kind,
                        const UnitRequest &request, const std::vector<std::string> *dataNames,
                        HeldCacheEntry &entry, LoweredUnit &out,
                        std::optional<UnitCacheKey> *absent = nullptr, bool count = true);
    /// Looks up the tier-1 object of `unit` that the manifest recorded, which was made with the
    /// feedback of an earlier run.
    ///
    /// `request` is the present request, whose own object was not found. The recorded feedback takes
    /// the place of its feedback, and the result is used only if that gives exactly the recorded
    /// request. Returns true under the same conditions as `manifestLookup`.
    bool fallbackLookup(uint32_t unit, const UnitRequest &request, HeldCacheEntry &entry,
                        LoweredUnit &out);
    /// Does the work of `lowerHot`, and of `lookupHot` if `lookupOnly` is true.
    TierLowerResult tierJob(uint32_t unit, std::chrono::steady_clock::time_point queuedAt,
                            const std::atomic<bool> *cancel, bool lookupOnly);
    /// Does the `Publish` step of the scheduler for `unit`: publishes what `lowerUnit` kept, and writes
    /// the row of a published code unit in the unit log. Returns false if the unit was not published,
    /// after passing the error to `reportFailure`.
    bool publishUnit(uint32_t unit, uint32_t requester);
    /// Returns the public name of the head of `unit`, or "<data unit>". Valid as long as the engine.
    const char *headName(uint32_t unit) const;
    /// Writes the unit log's `spec` row for a speculative job of `unit` that ended with `outcome`:
    /// "held", "failed" or "cancelled". The row of a fatal error is written by
    /// `absorbSpeculativeFatal`.
    void logSpecRow(uint32_t unit, const char *outcome, uint64_t objectBytes);
    /// Reports that `unit` could not be made.
    ///
    /// Until `start` has succeeded it only keeps the first failure, for `start` to return. After that
    /// the program is running and may be waiting for the unit, so it ends the run with `reportFatal`.
    void reportFailure(uint32_t unit, uint32_t requester, LoweringStage stage,
                       const std::string &text);
    /// Ends the run because the unit asked for by `function` failed, with the message `line`.
    ///
    /// Calls the host's `lateFailure`, or prints the message if there is none. If `lateFailure` returns
    /// or there is none, exits with status 125 without running exit handlers. Only one thread in the
    /// process does this. Any later caller blocks for ever, so that the first report is the only one.
    [[noreturn]] void reportFatal(const std::string &function, const std::string &line);
    /// Returns the public name of the function `requester`. If there is no requester, returns that of
    /// the head of `unit`, or "<data unit>" for the data unit. The reference is valid as long as the
    /// engine.
    const std::string &requesterName(uint32_t unit, uint32_t requester) const;
    /// Whether the tier-0 code of a unit kept the calling convention of its functions, so that tier-1
    /// code can take its place.
    struct TierZeroAbi {
        bool stable = true;                  ///< `LoweredUnit::abiStable` of the published object.
        std::vector<std::string> changed;    ///< The functions that did not keep it.
    };
    /// Does the work of `publishHeld`, and sets `abi` for the object that was published.
    llvm::Error publishHeldWith(uint32_t unit, HeldUnit held, TierZeroAbi &abi);
    /// Writes the unit log's `tier` row for the tier job of `unit`, which ended with `outcome`: "hot",
    /// "abandoned", "cancelled" or "fatal".
    void logTierRow(uint32_t unit, const char *outcome);
    /// Prints that the tier job of `unit` was given up for `reason`, if the engine is verbose.
    void noteTierAbandoned(uint32_t unit, const std::string &reason);
    /// Stops the hot source and its monitor and waits for the monitor's thread. May be called
    /// repeatedly, but not on that thread.
    ///
    /// If `writeLog` is true, there is a unit log and the monitor ran, it also writes `hot.csv` and the
    /// other files of the log's end, once.
    void stopHotDetection(bool writeLog);

    // Members are destroyed from the last to the first. The module and the facts need the context.
    std::unique_ptr<mlir::MLIRContext> context_;
    mlir::OwningOpRef<mlir::ModuleOp> module_;
    // The split facts of the level the run starts with. Set in `create`; bound later if `moduleLoad`
    // does it.
    std::unique_ptr<SplitFacts> facts_;
    // The split facts of `kTierUpLevel` if they are not `facts_`, and the set that tier jobs use. Both
    // are written by `prepareTier`. Tier jobs read them afterwards; the scheduler's mutex orders the
    // two.
    std::unique_ptr<SplitFacts> tierFacts_;
    // Null until `prepareTier` has succeeded. Points to `*tierFacts_` or `*facts_`.
    const SplitFacts *tierFactsUsed_ = nullptr;
    // Set by `prepareTier` before it returns true.
    std::atomic<TierFactsSource> tierFactsSource_{TierFactsSource::None};
    std::atomic<uint64_t> tierFactsWorkNs_{0};   // time to decode or compute them, without the wait for the module
    // Guards the sink and the encoded facts that wait for one.
    std::mutex tierFactsSinkMutex_;
    std::function<void(std::string)> tierFactsSink_;
    std::string tierFactsPending_;
    UnitPlan plan_;
    // How the run's units are lowered at the level it starts with.
    ObjectLoweringOptions lowering_;
    // As given, except for what `create` resolves. Not changed once `create` has returned, except that
    // `prepareTier` takes `cachedTierFacts` out.
    LazyEngineOptions options_;
    std::unique_ptr<EcoJIT> jit_;
    // Null until `start` writes the stubs.
    std::unique_ptr<StubBlock> stubs_;
    // Null unless `ECO_RUN_UNIT_LOG` asks for a unit log.
    std::unique_ptr<UnitLog> log_;
    // The search for hot units. All three are null if `create` found that the run does not tier.
    // `codeIndex_` is also null if the detector only counts. The monitor's thread reads the index
    // through the source, so `stopHotDetection` must run before they are destroyed.
    std::unique_ptr<UnitCodeIndex> codeIndex_;
    std::unique_ptr<HotSource> hotSource_;
    std::unique_ptr<HotMonitor> hotMonitor_;
    // For each unit and the data unit, its `UnitCounting`. Set in `create`. Empty if the detector does
    // not count.
    std::vector<uint8_t> counting_;
    // The counters. Taken from the code slab in `start`, before any unit is linked.
    std::unique_ptr<CounterPage> counterPage_;
    // What is known about the call-target profile of one unit. Guarded by `profileMutex_`.
    struct ProfileRecord {
        ProfileLayout layout;   // what the words of the block mean
        // Whether the unit has a layout, uses the arena's shared sink for want of room, and has been
        // read.
        bool linked = false, isVoid = false, read = false;
        bool byTier = false;   // whether it was read for tier 1 and not for the unit log at exit
        std::shared_ptr<const UnitFeedback> feedback;   // null if there is none
        ProfileStats stats;   // what the reading found
        bool tierHit = false;   // whether the tier-1 object for this feedback was in the unit cache
        // Whether the tier-1 object of an earlier run's feedback was looked up, and was found.
        bool fallbackLooked = false, fallbackHit = false;
        ProfileApplied applied;   // what the tier-1 lowering did with the feedback
        // Kept only for the unit log's `feedback.txt`: the words that were read, the unit's counter
        // then, and the time.
        std::vector<uint64_t> snapWords;
        uint64_t snapCount = 0;
        int64_t snapNs = 0;
    };
    // For each unit, its `UnitProfiling`. Set in `create`, and cleared by `start` if the slab has no
    // room. Empty without profiling.
    std::vector<uint8_t> profiling_;
    // The evaluator descriptors by address. Filled when the data unit is linked, and not changed once
    // `descNamesReady_` is set.
    DescriptorNames descNames_;
    std::atomic<bool> descNamesReady_{false};
    // Taken from the code slab in `start`, before any unit is linked. Blocks are allocated under
    // `linkMutex_`.
    std::unique_ptr<ProfileArena> profileArena_;
    // For each unit, the address of its profile block or of the shared sink, or 0. Set under
    // `linkMutex_` before the unit's first object is linked, which may use it. Read on any thread.
    std::unique_ptr<std::atomic<uint64_t>[]> profileBlocks_;
    // Guards `profileRecords_`.
    mutable std::mutex profileMutex_;
    // One record for each unit.
    std::vector<ProfileRecord> profileRecords_;
    // Why `start` turned the profile off, or empty.
    std::string profileOff_;
    /// Reads the call-target profile of `unit`, once, and keeps the feedback made from it. A later call
    /// does nothing, as does one for a unit that has no profile.
    ///
    /// The moment decides what tier 1 sees. The monitor's thread reads it as soon as it finds the unit
    /// hot, so that this depends on the count and not on how long the tier job is queued. A tier job,
    /// or the job of a loop entry, reads it if that has not happened. In these cases `byTier` is true.
    /// It is false for a unit that is read at exit for the unit log.
    void readProfile(uint32_t unit, bool byTier);
    /// Returns the text of the unit log's `feedback.txt`: the profile of each unit that was read.
    std::string feedbackDump() const;
    // Loop swapping. All of it is empty or null if the mode is `Off`. For each unit, whether its tier-0
    // code is lowered with swap sites for the loops that qualify. Set in `create`.
    std::vector<uint8_t> swapSites_;
    // The words that tier-0 loops test. Taken from the code slab in `start`, before any unit is linked.
    std::unique_ptr<SwapPage> swapPage_;
    // For each unit, the loops of its tier-0 object. Set under `linkMutex_` when that is published.
    std::vector<LoopSwapFacts> swapFacts_;
    // For each unit that was given one, the addresses of its loop entries by site number. Tier-0 code
    // can read a table for the rest of the run, so it is never freed before the engine.
    std::vector<std::unique_ptr<uint64_t[]>> swapTables_;
    // Counts for `totals`.
    std::atomic<uint64_t> swapSitesLinked_{0};
    std::atomic<uint32_t> swapUnitsLinked_{0}, swapArmed_{0}, swapRefused_{0};
    // The entry job of one loop, from its request to its end. Guarded by `entryMutex_`.
    struct LoopEntryJob {
        std::optional<LoweredUnit> lowered;   // the entry's object, from `lowerLoopEntry` until `publishLoopEntry`
        // When the request was seen, lowering began and ended, and the entry was armed. 0 is not yet.
        int64_t seenNs = 0, startNs = 0, loweredNs = 0, armedNs = 0;
        int thread = -1;   // the compile thread that lowered it
        uint64_t objectBytes = 0;
        bool logged = false;   // whether its row in the unit log is written
    };
    // The lazy modes. All of it is empty, null or 0 in another mode. For each unit, the site id of its
    // first loop site. A unit that may tier has `kSwapMaxLoops` ids for each member, and any other unit
    // none.
    std::vector<uint32_t> siteBase_;
    // How many site ids there are.
    uint32_t loopSites_ = 0;
    // How many back edges a loop takes before it asks for its entry.
    uint64_t loopRequestAfter_ = 0;
    // Whether a loop that has asked is to wait for its entry (`LazyOnly`).
    bool loopWait_ = false;
    // Finds the loops that have asked.
    std::unique_ptr<LoopRequestScanner> loopScanner_;
    // Guards `entryJobs_`, whose keys are site ids.
    std::mutex entryMutex_;
    std::unordered_map<uint32_t, LoopEntryJob> entryJobs_;
    // Counts for `totals`.
    std::atomic<uint64_t> loopWanted_{0}, loopRequested_{0}, loopTextBytes_{0};
    bool loopWaitOn_ = false;   // whether waiting was switched on in `markMainStarted`
    /// Returns whether tier-1 code is published without changing the slots, so that only a loop can
    /// move to it (`Only` and `LazyOnly`).
    bool slotsKept() const {
        return (options_.tierSwap == TierSwap::Only || options_.tierSwap == TierSwap::LazyOnly) &&
               !swapSites_.empty();
    }
    /// Returns the unit and the number within the unit of the site id `site`. Both are UINT32_MAX if
    /// there is no such id.
    std::pair<uint32_t, uint32_t> siteOf(uint32_t site) const;
    /// Writes the unit log's `tier-loop` row for the loop of site id `site`, with `outcome`, unless it
    /// has been written.
    void logLoopRow(uint32_t site, const char *outcome);
    /// Lets the loop of site id `site` go on in tier 0 if it waits for an entry that will not come.
    /// Does nothing outside the mode in which loops wait.
    void endLoopWait(uint32_t site);
    /// The state of the run profile, the record of which units earlier runs found hot.
    struct RunProf;
    // Null if the run uses no run profile.
    std::unique_ptr<RunProf> runProf_;
    std::string runProfOff_;   // why the run has none (set in `create`)
    /// Does the run profile's part of one round of the monitor: reads the record once the cache has
    /// loaded it, and makes a snapshot of the run if one is due.
    ///
    /// `nowNs` is the time on the clock of `hotMonotonicNs`. `last` is true in the monitor's last
    /// round, in which no snapshot is made.
    void runProfileTick(int64_t nowNs, bool last);
    /// Takes the record that the cache has loaded, once, if it is there. In mode `On` it keeps which
    /// units the record predicts to be hot, up to `kProfilePredictMax` of them, marks those already
    /// published and, with `kRunProfileSD` in use, seeds speculation from the cache's list of what the
    /// last run linked.
    void runProfileJoin(int64_t nowNs);
    /// Returns what this run knows so far for the run profile. A unit that is not hot counts as
    /// observed only if it was published at least `settleNs` before `nowNs`.
    eco::run::cache::ProfileSnapshot runProfileSnapshot(int64_t nowNs, int64_t settleNs);
    /// Notes for the run profile that `unit` was published, if it may tier. `key` is the cache key of
    /// its tier-0 object.
    void runProfilePublished(uint32_t unit, const UnitCacheKey &key);
    // The counting source within `hotSource_`, or null if the detector does not count. Not owned.
    CountSource *countSource_ = nullptr;
    // `hotSource_` if the detector both samples and counts, or null. Not owned.
    EitherSource *eitherSource_ = nullptr;
    std::string tierSamplingOffDetail_;   // written in `markMainStarted` only
    // Whether the run tiers, and why not. `stopTiering` changes both, on any thread.
    std::atomic<bool> tierOn_{false};
    std::atomic<TierOff> tierOff_{TierOff::Default};
    std::string tierOffDetail_;          // written in `markMainStarted` only
    std::atomic<int64_t> mainNs_{0};     // when the monitor started, or 0
    std::mutex hotStopMutex_;            // lets one `stopHotDetection` run at a time
    bool hotLogWritten_ = false;         // guarded by `hotStopMutex_`
    // The compile threads and their queues. They call back into the engine, so the destructor ends them
    // before it frees what they use.
    std::unique_ptr<UnitScheduler> scheduler_;
    // What `JitCode::add` returned for the code slab, the stubs and the resolver. Removed by the
    // destructor.
    std::vector<uint64_t> jitCodeIds_;

    // The functions and globals that the program defines. A unit may refer to them although the symbol
    // table lacks them.
    llvm::StringSet<> programNames_;
    std::mutex linkMutex_;            // lets one link run at a time, with its publication
    GcLeafLedger ledger_;             // which functions cannot collect garbage; guarded by `linkMutex_`
    std::atomic<bool> loaded_{false}; // whether `start` succeeded, after which a failure ends the run
    std::atomic<bool> started_{false};   // whether `start` has begun, after which hooks are fixed
    // The publication hooks, in the order they are called. Not changed once `started_` is set.
    std::vector<PublishHook> publishHooks_;
    std::atomic<HotPublication> hotPublication_{HotPublication::Off};
    // For each unit, whether it has been published at tier 1. Guarded by `linkMutex_`.
    std::vector<uint8_t> hot_;
    std::atomic<int> parked_{0};      // how many `MutatorParked` objects exist
    // Guards `startError_` and `startErrorStage_`.
    std::mutex startErrorMutex_;
    std::string startError_;          // the first failure before `start` succeeded, or empty
    LoweringStage startErrorStage_ = LoweringStage::Backend;   // the stage of that failure
    unsigned pinnedUnits_ = 0;
    // How a unit was made, for the unit log. Times are on the clock of `hotMonotonicNs`.
    struct Request {
        std::atomic<int64_t> requestNs{0};     // when a call, or `start`, asked for it
        std::atomic<int64_t> tid{0};           // the thread that asked
        std::atomic<int64_t> startNs{0};       // when its lowering started, maybe long before the call
        std::atomic<int64_t> loweredNs{0};     // when its lowering ended
        std::atomic<uint64_t> objectBytes{0};  // the size of its objects
        std::atomic<uint8_t> cache{0};   // 0 no cache, 1 found there, 2 not found
    };
    // One for each unit and the data unit.
    std::unique_ptr<Request[]> requests_;
    // For each unit and the data unit, its objects between `lowerUnit` and `publishUnit`. One thread
    // writes an entry and reports to the scheduler, and the thread that the scheduler then has publish
    // the unit reads it.
    std::vector<std::optional<HeldUnit>> held_;

    // For each unit and the data unit: whether it may tier; whether the host selected it, empty for no
    // selection; and whether its tier-0 code kept the ABI of its functions, written before the unit
    // counts as published.
    std::vector<uint8_t> tierEligible_, tierSelected_, tierZeroAbiStable_;
    // A tier-1 object between the job that made it and `publishHotUnit`.
    struct TierJob {
        LoweredUnit lowered;
        HeldCacheEntry entry;             // what the unit cache knows about it
        std::optional<CachedUnit> copy;   // what to store in the unit cache once it is published; empty for nothing
        uint8_t cache = 0;                // the code for the unit log, as in `TierRecord`
    };
    // For each unit. As for `held_`, one thread writes an entry and another then reads it. The
    // scheduler's `dropped` callback frees one that nobody will publish.
    std::vector<std::optional<TierJob>> tierLowered_;
    uint32_t tierEligibleCount_ = 0;
    unsigned tierThreads_ = 0;
    // The course of a unit's tier job, for the unit log. A time of 0 is not reached.
    struct TierRecord {
        // When it was queued as hot, began and ended lowering, and was published.
        std::atomic<int64_t> hotNs{0}, startNs{0}, loweredNs{0}, publishedNs{0};
        std::atomic<int> thread{-1};           // the compile thread that lowered it
        std::atomic<uint64_t> objectBytes{0};  // the size of its object
        std::atomic<uint8_t> cache{0};   // 0 no cache, 1 found, 2 not found, 3 found with an earlier run's feedback
    };
    // One for each unit.
    std::unique_ptr<TierRecord[]> tierRecords_;
    // What `lookupHot` leaves for a later `lowerHot` of the unit. The scheduler's mutex orders the two.
    struct TierLookupNote {
        bool done = false;                    // whether the manifest lookups were made
        std::optional<UnitCacheKey> absent;   // the manifest's key, if the cache had no object under it
    };
    std::vector<TierLookupNote> tierLookupNotes_;
    // For each function, the address of its tier-1 body, or 0 before its unit is published at tier 1.
    std::unique_ptr<std::atomic<uint64_t>[]> hotBody_;
    // Whether `markMainStarted` has told the scheduler.
    std::atomic<bool> mainStartedFlag_{false};
    // Whether tier jobs may use the unit cache. Set in `markMainStarted`, before the scheduler is told,
    // since sync mode tiers units inside that call.
    std::atomic<bool> tierLookupsOpen_{false};
    // First calls after main that entered tier-1 code, and those in sync mode that entered tier 0
    // although their unit was to tier.
    std::atomic<uint64_t> tierEntries_{0}, tierFirstCallsTier0_{0};
    std::atomic<bool> exitNoted_{false};   // whether `finishForExit` has been called
};

} // namespace eco::jit

#endif // ECO_JIT_LAZY_ENGINE_H
