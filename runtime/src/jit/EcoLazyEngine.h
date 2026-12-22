//===- EcoLazyEngine.h - The lazy JIT engine ------------------------------===//
//
// The lazy engine (plans/eco-run-jit-05-lazy-engine.md) runs a program whose
// whole-program MLIR pipeline has already run: it keeps the frozen
// LLVM-dialect module for the whole run, writes a stub for every function,
// links the data unit and the start-up units before `main`, and lowers and
// links every other unit on a compile thread the first time one of its
// functions is called, while the mutator waits in the resolver. In eager mode
// every unit is lowered before `main`, with the same objects.
//
// A unit is made in three stages (13's R2): `buildUnitModule` (clone it out
// of the frozen module), `lowerUnitModule` (EcoUnitLowering.h) and
// `linkAndPublish` (link it into the code slab and publish it in the order of
// HEAP_102: stack map section, unwind data and instruction cache, listeners,
// initialisers, then one release store per slot, then the mutator released).
// Units are never freed until the engine is destroyed.
//
// There are two publication paths. `linkAndPublish` is the first publication
// of a unit (tier 0): it links packed, so it runs only before `main` or while
// the mutator is parked in the resolver. `publishHot` publishes a second
// object of an already published unit (tier 1, CGEN_107) while the mutator
// runs and may be walking its stack: it links on fresh pages and redirects
// the unit's slots after a process-wide barrier (HEAP_105). Both call the
// publication hooks just before their slot stores.
//
// Hot detection (plans/eco-run-tiering-05-hot-sampler.md, SYS_014): with
// tiering on, a hot source (`HotSampler`) measures the mutator from
// `markMainStarted` on and a monitor thread (`HotMonitor`) notes which units
// cross the threshold; `finishForExit` stops both and writes the unit log's
// `hot.csv`.
//
// Tier-up (plans/eco-run-tiering-06-tier-scheduler.md, HEAP_106): the monitor
// tells the scheduler of each hot unit (`UnitScheduler::requestTierUp`). A
// tier thread builds the split facts of `kTierUpLevel` once (`prepareTier`),
// then lowers each queued unit again at that level (`lowerHot`: stages 1-2
// with `hotUnitRequestFor`, no cache, no statistics), and compile thread 0
// links it and redirects the unit's slots (`publishHotUnit`, which calls
// `publishHot`). A tier job that fails leaves the unit at tier 0.
//
// Speculation (plans/eco-run-jit-06-speculative-lowering.md, HEAP_103): after
// `main` starts, idle compile threads run stages 1-2 of units nobody has
// called yet (`produceHeld`) and keep each result as a `HeldUnit`; stage 3 of
// a held unit (`publishHeld`) runs only on its first call, on compile thread
// 0, while the mutator waits for it. A speculative failure is never
// reported: the unit is lowered again on its first call.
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

/**
 * `linkAndPublish` failed before anything of the unit stayed linked (Design 9
 * step 6), so the unit may be linked again (13's R1). `message()` is the
 * inner error's text.
 */
class LinkLeftNoTrace : public llvm::ErrorInfo<LinkLeftNoTrace> {
public:
    static char ID;
    explicit LinkLeftNoTrace(std::string text) : text_(std::move(text)) {}
    void log(llvm::raw_ostream &os) const override { os << text_; }
    std::error_code convertToErrorCode() const override { return llvm::inconvertibleErrorCode(); }

private:
    std::string text_;
};

// What the host does with a unit that fails after the guest started (M33g):
// `function` is the public name of the function whose call requested the
// unit. It must not return (07 flushes and `_Exit`s 125).
using LateFailure = std::function<void(llvm::StringRef function, llvm::StringRef error)>;

// Called for every code-unit object an engine publishes, after the object is
// linked and before any slot points at it (HEAP_105): `unit` is the unit,
// `tier` 0 for its first publication (`linkAndPublish`) and 1 for a tier-up
// (`publishHot`), and [codeLo, codeHi) the lowest start and highest end of
// the object's code ranges (one object's code: links are serialised and code
// is handed out in address order). Never called for the data unit or the
// stub block.
//
// It runs under the engine's link lock, on a compile thread or, for a test,
// the thread that calls a publication function. It must not take the link,
// slab or stack map lock, wait for the mutator or for a compile thread,
// allocate on the Elm heap or throw; it may take a leaf lock of its own.
// Hooks of one engine never run at the same time.
using PublishHook =
    std::function<void(uint32_t unit, int tier, uint64_t codeLo, uint64_t codeHi)>;

// Whether an engine can publish tier-1 objects (`LazyEngine::publishHot`),
// and if not, why.
enum class HotPublication {
    Off,                // not asked for (`LazyEngineOptions::coreSync` unset); `publishHot` registers late
    Ready,              // the cross-core barrier is registered
    NoMembarrier,       // the kernel or a seccomp filter has no membarrier SYNC_CORE
    UnwinderUnlocked,   // the public libunwind has no FDE-cache lock (ECO_PUBLIC_UNWIND_LOCKED)
    Platform,           // not Linux x86-64
};

/**
 * Where `LazyEngineOptions::tierSeam` is called, for tests that inject a
 * fault. The seam's result matters only where said.
 */
enum class TierSeam {
    TierZeroLowered,   // a fresh tier-0 lowering of `unit`: `lowered` may be changed (abiStable)
    HotBeforeLink,     // in `publishHot` after its refusals, before the link begins; may throw
    HotAfterLink,      // in `publishHot` once the object is linked; may throw
    HotBeforeStores,   // in `publishHot` before the slot stores; true skips the stores
    // Lazy loop entries (HEAP_108): in `lowerLoopEntry` after a lowering
    // (`lowered` may be changed; true fails the entry), and in
    // `publishLoopEntry` before its facts check (`lowered` may be changed).
    EntryLowered,
    EntryBeforeLink,
};

/**
 * The settings of one engine (13's name).
 */
struct LazyEngineOptions {
    unsigned threads = 0;                    // --jit-threads; 0 automatic
    bool eager = false;
    bool verbose = false;                    // `<fatalPrefix>...` progress lines on stderr
    std::string fatalPrefix = "eco-run: ";
    LateFailure lateFailure;                 // 07; null: the default (Design 14)
    CompileThreadHooks compileThreadHooks;   // 15
    UnitObjectCache *unitCache = nullptr;    // 13; null: no cache
    LoweringStats *stats = nullptr;
    uint64_t epochMonotonicNs = 0;           // unit log epoch (07 passes processEpoch); 0: now
    // 06: the resolved speculation policy (Off or Plan; `loadProgram`
    // resolves it), and the held-object budget (0: kDefaultSpeculationHeldBytes).
    SpeculatePolicy speculate = SpeculatePolicy::Off;
    uint64_t speculationHeldBytes = 0;
    // Tiering (HEAP_105): `start` registers the process for the cross-core
    // barrier (`CoreSync`), and `hotPublication()` says whether it worked.
    // Unset, `start` registers nothing and the first `publishHot` does.
    bool coreSync = false;
    // Publication hooks, registered by `create` in this order (after the
    // engine's own), so they see every publication `start` makes.
    std::vector<PublishHook> publishHooks;
    // Tiering, resolved (`resolveTierPolicy`; `loadProgram` does it): `Off`
    // with its reason, or `On` (`tierOff` is then ignored). `tierHotNs` is
    // theta, the sampled CPU of one unit that makes it hot.
    TierPolicy tier = TierPolicy::Off;
    TierOff tierOff = TierOff::Default;
    // 0 is forced mode: every eligible unit is hot at its publication, units
    // published before main at `markMainStarted`.
    uint64_t tierHotNs = (uint64_t)kTierHotCpu.count();
    // Plain fields no shipped host sets (the test hosts do, EcoTierTesting.h).
    // `tierSelect`: which eligible units forced mode tiers. `tierDrainLimit`:
    // `finishForExit` first waits this long at most for the tier queues to
    // empty (0: no wait). `tierSync`: forced mode in which each unit is at
    // tier 1 before its first call returns (speculation is then off).
    // `tierHoldLower`: a tier job waits for its cancel flag before it lowers
    // (a job held in flight for the exit tests). `tierSeam`: fault injection.
    TierSelection tierSelect;
    std::chrono::milliseconds tierDrainLimit{0};
    bool tierSync = false;
    bool tierHoldLower = false;
    // Called at the points of `TierSeam`; see there. Null: nothing.
    std::function<bool(TierSeam point, uint32_t unit, LoweredUnit *lowered)> tierSeam;
    // The hot detector (CGEN_108). The default, `CountLoops`, is what every
    // host uses; the others are chosen by a test host. With `Count` or `CountLoops` and
    // tiering on, every unit that may tier is lowered at tier 0 with a
    // counting form (`UnitRequest::counting`), no sample signal or timer is
    // used, and the monitor reads the counter page instead: a unit is hot
    // when its count reaches `tierHotCalls` (at least 1; 0 means
    // `kTierHotCalls`). `tierCountScanNs` is the period of that scan (0:
    // `kTierMonitorPeriod`). With `Both` or `BothLoops` the sampler runs as
    // well and a unit is hot when either finds it so (`EitherSource`). With
    // tiering off they change nothing.
    TierDetect tierDetect = kDefaultTierDetect;
    uint64_t tierHotCalls = 0;
    uint64_t tierCountScanNs = 0;
    // Hot loop swapping (CGEN_109, HEAP_107; `TierSwap` says what each value
    // does). `Off` in every shipped host. With tiering off, or at a base
    // level other than 0, it changes nothing.
    TierSwap tierSwap = TierSwap::Off;
    // The lazy modes' countdown `N` (HEAP_108): 0 is `kTierLoopRequestAfter`
    // (1 under `LazyOnly`); otherwise at most `kTierLoopRequestAfterMax`.
    uint64_t tierLoopRequestAfter = 0;
    // The tier-0 profile (CGEN_112; `UnitProfiling` says what each value
    // records). `Targets` in eco-run's tiered runs unless
    // ECO_RUN_TIER_PROFILE=off (user ruling U20), `None` in every other host
    // unless set; a test host's ECO_RUN_TIER_TEST_PROFILE overrides it. Only
    // with tiering on at base level 0, and only units that may tier.
    // `tierProfileMin`: the least samples a site's table needs for arms; -1
    // is `kTierSiteSamplesMin`, 0 arms every named target with a count.
    UnitProfiling tierProfile = UnitProfiling::None;
    int64_t tierProfileMin = -1;
    // U21 (JITC_001's lookup fallback): when a tier job's lookup with this run's feedback misses,
    // look up the tier-1 entry the program manifest recorded for the unit with the feedback of
    // the request that recorded it. Only with a manifest and `tierProfile` not `None`. True in
    // every host; a test host's ECO_RUN_TIER_TEST_FALLBACK=off clears it (for measurement).
    bool tierFeedbackFallback = true;
    // The run profile (JitRunProfile, JITC_007; plans/jit-runtime-opt-02-cached-profiles.md):
    // `runProfile` is ECO_RUN_KEEP_PROFILE (the cache's mode; nothing without `unitCache` or with
    // tiering off); `runProfileUse` the techniques `On` uses (kRunProfileLB, SD, PT bits;
    // kRunProfileKeptUse in shipped hosts, ECO_RUN_TIER_TEST_RUNPROF in test hosts). LB runs
    // beside the tier-0 profile (OD11, 2026-12-21). `runProfileTrust` (test hosts,
    // ECO_RUN_TIER_TEST_RUNPROF_TRUST=1): every record of the own section is predicted.
    eco::run::cache::RunProfileMode runProfile = eco::run::cache::RunProfileMode::Off;
    uint8_t runProfileUse = 0;
    bool runProfileTrust = false;
    // Today's start-up before tiering 12 (`ECO_RUN_TIER_TEST_STARTUP=eager`,
    // test hosts only): the data unit's slices cloned from the whole data
    // unit and lowered one after another, the engine's symbols defined at
    // start. The objects are the same either way (the object-identity gate).
    bool startupEager = false;
    // Tiering 12, B4: called once, before `create` returns an error and so
    // before the module and the JIT it was given are destroyed; the loader
    // joins its background external-name check there (that job reads both).
    std::function<void()> beforeCreateFails;
    // Tiering 12, A2/A3: the base split facts loaded from the program cache
    // (decoded against the frozen module); null: `create` builds them.
    std::unique_ptr<SplitFacts> prebuiltFacts;
    // Tiering 12, A4: the unit manifest of the run's program set, or null.
    // Read by every lookup with a cache; filled by every key computed.
    std::shared_ptr<ProgramManifest> manifest;
    // R-B37, test hosts only (ECO_RUN_TIER_TEST_MANIFEST_VERIFY=1): a reused manifest key is
    // recomputed and compared (the manifest's keysChecked and keysDiffer), and the computed key
    // is the one used.
    bool manifestVerifyKeys = false;
    // Tiering 12, A5: the module loaded in the background (EcoProgramModuleLoad.h), when
    // `create` is given no module; the base facts (`prebuiltFacts`) are then decoded unbound and
    // the loader binds them. Every reader of the module waits on its latch (`sourceModule`).
    std::shared_ptr<ProgramModuleLoad> moduleLoad;
    // Tiering 12, A5 (S9): the program set's `tierfacts` item, decoded and bound by `prepareTier`
    // (after the module latch) instead of a build; a bad item is reported with `tierFactsBad` and
    // the facts are built as without it. `storeTierFacts`: facts that `prepareTier` builds are
    // encoded and handed to the sink (`setTierFactsSink`).
    std::unique_ptr<llvm::MemoryBuffer> cachedTierFacts;
    std::function<void(const std::string &why)> tierFactsBad;
    bool storeTierFacts = false;
};

/**
 * The object cache's view of one object of a held unit
 * (plans/eco-run-jit-13-warm-start-cache.md, Design 1): the key computed when
 * it was looked up, and whether it came from the cache.
 */
struct HeldCacheEntry {
    UnitCacheKey key;
    bool hit = false;
    // The facts to store with a missed object, when they were encoded at
    // production (a data unit's slices, whose facts are merged afterwards);
    // empty: encoded from the unit's LoweredUnit at the link.
    std::string facts;
};

/**
 * A lowered unit kept until its first call links it (Design 4).
 */
struct HeldUnit {
    LoweredUnit lowered;      // its diagnostics are printed when it is published
    uint64_t bytes = 0;       // object + body names + external names + diagnostics
    // With a cache: one entry per object (`lowered.object`, then
    // `lowered.moreObjects`); empty without one.
    std::vector<HeldCacheEntry> cached;
};

// On a compile thread inside a unit's work: why the unit is being made. Set
// before `unitBegins` is called and reset after `unitEnds`; Start otherwise.
LowerReason currentLoweringReason();

// For a host's LLVM fatal-error and bad-alloc handlers (Design 8): on a
// compile thread running a speculative job inside the backend stage
// (`inUnitBackendStage`), marks the unit (it is lowered again on its first
// call), calls `beforePark(reason)` (when given) on this thread once the
// thread is certain to park, parks it for ever and never returns. Returns at
// once anywhere else, also on a speculative job before the backend stage,
// whose fatal error then ends the run as a demand job's does; `beforePark` is
// then not called (sub-plan 15's crash report lists only parked threads).
void absorbSpeculativeFatal(const char *reason, void (*beforePark)(const char *reason) = nullptr);

// Tiering 12, A3 (1): a thread that is no compile thread and whose LLVM fatal
// error must not end the run (the program-item serialiser, EcoProgramStore.h)
// sets `park` for itself; `absorbSpeculativeFatal` then calls it on that thread
// first, and it never returns. Null clears it.
using ThreadFatalPark = void (*)(const char *reason, void (*beforePark)(const char *reason));
void setThreadFatalPark(ThreadFatalPark park);

// Whether an LLVM fatal error of a job made for `reason` may be absorbed
// (inside the backend stage): a speculative job and a tier job, which hold no
// link, slab or stack map lock while they lower. Never a first call's.
constexpr bool absorbableLowerReason(LowerReason reason) {
    return reason == LowerReason::Speculative || reason == LowerReason::TierUp;
}

// Installs, once per process, LLVM fatal-error and bad-alloc handlers that call
// `absorbSpeculativeFatal`, then print "<prefix>cannot lower or link
// <function>: LLVM error: <reason>" (on a compile thread) or "<prefix>LLVM
// error: <reason>", flush stdio and `_Exit(125)`. No compile thread then ever
// calls `exit`. For EcoRunner and `ecoc`; eco-run installs its own (07). The
// prefix of the first call stays.
void installDefaultFatalHandlers(llvm::StringRef prefix);

// On a compile thread lowering or linking a unit: the public name of the
// function whose call requested it (the head for start-up, pinned and eager
// units); empty otherwise. For the host's LLVM fatal-error handler (07); the
// engine installs no such handler itself.
llvm::StringRef currentLoweringFunction();

// Tiering 12, A5 (S9): where the tier split facts came from.
enum class TierFactsSource : uint8_t {
    None,     // not prepared (tiering off, or not yet hot)
    Base,     // the base facts (same parameters)
    Built,    // built on the tier thread
    Loaded,   // the program set's `tierfacts` item
};
const char *tierFactsSourceName(TierFactsSource s);

/**
 * One lazily lowered program. Created by `create`, started by `start`; at most
 * one engine runs (is the resolve target) per process.
 */
class LazyEngine final : public ResolveTarget {
public:
    // Takes the context and the frozen module (after the closed-world
    // pipeline and `prepareSplitSource`), the unit plan, the lowering options
    // and an object-mode `EcoJIT` with the runtime symbols registered. Builds
    // the split facts and starts the compile threads. Returns an error if
    // another engine is running.
    static llvm::Expected<std::unique_ptr<LazyEngine>>
    create(std::unique_ptr<mlir::MLIRContext> context, mlir::OwningOpRef<mlir::ModuleOp> frozen,
           UnitPlan plan, ObjectLoweringOptions lowering, std::unique_ptr<EcoJIT> jit,
           LazyEngineOptions options);

    // Design 2 steps 6-8: writes the stub block, makes this the resolve
    // target, links the data unit, then lowers and links the start-up units
    // (those of `__eco_init_globals` and `eco_main`) and the pinned units in
    // parallel on the compile threads (in eager mode every unit). Returns a
    // `LoweringError` naming the first failure. 08 registers its JitCode
    // ranges here.
    llvm::Error start();

    // The three stages (13's R2). Stage 1 for a unit, and for the data unit.
    llvm::Expected<mlir::OwningOpRef<mlir::ModuleOp>> buildUnitModule(uint32_t unit);
    // `maxGlobalsPerObject` and `part` slice the data unit
    // (buildDataUnitModuleFor; eco-jit-link-bench only); 0 is the whole unit.
    llvm::Expected<mlir::OwningOpRef<mlir::ModuleOp>>
    buildDataUnitModule(unsigned maxGlobalsPerObject = 0, unsigned part = 0,
                        uint64_t *definitions = nullptr);
    // Stage 3 (Design 9 steps 6-8): the per-unit symbol check, the GC-leaf
    // check, the link (`EcoJIT::linkObject`), the ledger commit, the unit's
    // initialisers, the unit log's code rows and the slot stores. A failure
    // before the link took is a `LinkLeftNoTrace`. Serialised (`linkMutex_`).
    // `unit` is the data unit for `dataUnitId()`.
    llvm::Error linkAndPublish(uint32_t unit, LoweredUnit lowered);
    // Publishes `lowered`, a tier-1 object of the already published code unit
    // `unit` (a `hotUnitRequestFor` lowering: bodies `__eco_hot.<n>` of the
    // unit's members), while the mutator runs JIT code and may be walking its
    // stack (HEAP_105). Call it on any thread but the mutator, after `start`
    // returned; it needs no `MutatorParked` scope. Serialised with every
    // other link (`linkMutex_`).
    //
    // It first refuses, with a plain error and no slot changed: a call before
    // `start` returned; an engine that cannot publish hot (`hotPublication`);
    // the data unit, an unknown unit or a pinned unit; a unit whose slots are
    // not all published, or that was published hot before; a lowering that is
    // not `abiStable`, has further objects, or whose bodies are not
    // `__eco_hot.<n>` of the members in order; an object that names a body it
    // does not define, fails the symbol check or the GC-leaf ledger (also: a
    // tier-1 body that lost a stamp, `GcLeafLedger::checkRelower`); and an
    // object whose link would leave less than `kTierSlabReserve` of the slab
    // free.
    //
    // Then, in this order: the link on fresh pages (`LinkPlacement::
    // FreshPages`; inside it the unwind registration, the stack map section
    // and the object listeners), the ledger commit, the members' tier-1 body
    // addresses, the publication hooks with tier 1, the cross-core barrier
    // (`CoreSync::beforeRedirect`), then one release store per member slot
    // (`StubBlock::redirect`). Nothing after the first store can fail. An
    // error is never a `LinkLeftNoTrace` and never ends the run; after a
    // failed link nothing of the object is defined, and after a failure
    // between the link and the stores the object stays linked and
    // unreachable. Running out of memory once the link has started is not an
    // error: it ends the run (the late-failure report, exit 125), because the
    // slab's link window is closed only by the link's own return paths.
    //
    // It writes no statistics row, runs no initialiser (the link refuses an
    // object that has one) and changes no other unit's slot; while a unit log
    // is open it writes the object's `code.csv` rows (tier 1) and its
    // `objects.csv` row (kind `hot`) before the slot stores. The tier-0
    // object stays linked and described for ever.
    llvm::Error publishHot(uint32_t unit, LoweredUnit lowered);
    // Whether `publishHot` can work on this engine, and if not why. `Off`
    // before `start`, and after it when `LazyEngineOptions::coreSync` is
    // unset (the first `publishHot` then registers and turns it into `Ready`
    // or `NoMembarrier`). Safe on any thread.
    HotPublication hotPublication() const { return hotPublication_.load(); }
    // The type of a publication hook (see `eco::jit::PublishHook`).
    using PublishHook = eco::jit::PublishHook;
    // Adds `hook` after the hooks registered so far. Only before `start`
    // begins: the list is read without a lock afterwards, so a later call
    // prints a message naming HEAP_105 and aborts. Callers of `loadProgram`
    // pass their hooks in `LoadOptions::publishHooks` instead.
    void addPublishHook(PublishHook hook);
    // The request stage 2 gets for `unit` (or the data unit): the one place a
    // tier-0 request is made, with the unit's counting form (CGEN_108).
    UnitRequest request(uint32_t unit) const;
    // Stages 1-2 of `unit` (or the data unit) into a `HeldUnit`:
    // `buildUnitModule`, then, with a cache, the content digest, the lookup
    // and the pre-link check of a hit (13), then on a miss `lowerUnitModule`
    // with `cancel` (null outside speculative jobs). A cancelled job returns
    // `LoweringCancelled`.
    llvm::Expected<HeldUnit> produceHeld(uint32_t unit, const std::atomic<bool> *cancel);
    // Stage 3 of a held unit, on the publishing compile thread: prints its
    // held diagnostics on stderr, then `linkAndPublish`. With a cache: a
    // missed object is queued for storing only after the link succeeded; a
    // cached object whose link failed without trace is deleted from the cache
    // and the unit lowered afresh and linked (13 Design 8, M33g).
    llvm::Error publishHeld(uint32_t unit, HeldUnit held);
    // Puts `units` first in the speculative order (13's seeding).
    void seedSpeculation(std::span<const uint32_t> units);
    // The resolved speculation policy, and the number of speculative threads.
    SpeculatePolicy speculatePolicy() const { return options_.speculate; }
    unsigned speculativeThreads() const;

    // Returns the address of function `n` (its stub), or 0 for an unknown name.
    uint64_t address(llvm::StringRef n) const;
    // Design 8: on the mutator, waits until function `i`'s unit is published
    // and returns its body.
    void *resolve(uint32_t i) override;

    /**
     * Declares, for its lifetime, that the mutator runs no JIT code: it is
     * parked in the resolver (`resolve` holds one) or is the calling thread,
     * which publishes a unit itself. `linkAndPublish` after `start` returned
     * requires one (review finding F2): a link may make pages holding
     * published code writable (CodeSlab.h, HEAP_102).
     */
    class MutatorParked {
    public:
        explicit MutatorParked(LazyEngine &e) : e_(e) { e_.parked_.fetch_add(1); }
        ~MutatorParked() { e_.parked_.fetch_sub(1); }
        MutatorParked(const MutatorParked &) = delete;
        MutatorParked &operator=(const MutatorParked &) = delete;

    private:
        LazyEngine &e_;
    };
    [[noreturn]] void failFromInitialiser(uint32_t i) override;
    // From now on units count as lowered after main; writes the unit log's
    // `main` row. Call it last before the guest's main.
    void markMainStarted();
    // The ready check (02's installStackMap hook, on the mutator): true once
    // every unit linked so far has added its stack map section and the
    // sections verify. Also makes the calling thread's instruction stream
    // coherent with what compile threads wrote (Design 9).
    bool stackMapsComplete();
    // The run's totals; safe on any thread.
    LazyTotals totals() const;
    // Whether hot detection is on for this run: `On` from `create` when the
    // options asked for it, `Off` from the moment the hot source failed to
    // start in `markMainStarted`. Safe on any thread.
    TierPolicy tierPolicy() const { return tierOn_.load() ? TierPolicy::On : TierPolicy::Off; }
    // Why tiering is off (`None` while it is on). Safe on any thread.
    TierOff tierOff() const { return tierOff_.load(); }
    // The hot source's own words for a failed start (after `tierOff()`
    // turned `Timer` in `markMainStarted`); empty otherwise. Read it on the
    // thread that called `markMainStarted`.
    const std::string &tierOffDetail() const { return tierOffDetail_; }
    // Theta in nanoseconds (0: forced mode).
    uint64_t tierHotNs() const { return options_.tierHotNs; }
    // The detector of this run (CGEN_108): the options' (`kDefaultTierDetect`
    // unless a test host chose another) when it counts and tiering was on in
    // `create`, else `Sample`.
    TierDetect tierDetect() const { return counting_.empty() ? TierDetect::Sample : options_.tierDetect; }
    // The count that makes a unit hot under a counting detector.
    uint64_t tierHotCalls() const { return options_.tierHotCalls; }
    // Under either detector (`Both`, `BothLoops`): the source over the two,
    // else null; and the sampler's own words when it could not start in
    // `markMainStarted` and the run went on with counting alone (empty
    // otherwise; read it on the thread that called `markMainStarted`).
    const EitherSource *eitherSource() const { return eitherSource_; }
    const std::string &tierSamplingOffDetail() const { return tierSamplingOffDetail_; }
    // What `unit`'s tier-0 object counts: `None` under the sampler, with
    // tiering off, and for a unit that may not tier or the data unit. Fixed
    // in `create` for the run.
    UnitCounting unitCounting(uint32_t unit) const {
        return unit < counting_.size() ? (UnitCounting)counting_[unit] : UnitCounting::None;
    }
    // Loop swapping (CGEN_109): the mode of this run (`Off` unless a test
    // host chose another and tiering was on at base level 0 in `create`),
    // whether `unit`'s tier-0 request has swap sites, and the swap page (null
    // with the mode `Off`, and before `start`).
    TierSwap tierSwap() const { return swapSites_.empty() ? TierSwap::Off : options_.tierSwap; }
    // The profiling form asked for (CGEN_112; `Targets` by default in eco-run, U20).
    UnitProfiling tierProfile() const { return options_.tierProfile; }
    // The run profile (JitRunProfile): the mode in effect (`Off` when the run has none: no cache,
    // tiering off, or the switch), the reason it is off (empty when on), the techniques in use
    // (after Design 13's rule) and why some were dropped ("" when none).
    eco::run::cache::RunProfileMode runProfileMode() const;
    std::string runProfileOffReason() const;
    uint8_t runProfileUse() const;
    std::string runProfileUseDropped() const;
    // Test hosts (ECO_RUN_TIER_TEST_RUNPROF_FLUSH=1): builds the run's last snapshot now, with
    // the settle time 0, and notes it with the cache. Any thread but the monitor's.
    void runProfileFlush();
    bool unitSwapSites(uint32_t unit) const { return unit < swapSites_.size() && swapSites_[unit]; }
    const SwapPage *swapPage() const { return swapPage_.get(); }
    // Lazy loop entries (CGEN_110, HEAP_108; the lazy modes only). The site
    // id of site `k` of `unit` (UINT32_MAX when it has none). `scanLoopRequests`
    // reads the loop words of the sites wanted and not yet seen (the
    // monitor's `afterPoll` does, after each round) and returns the site ids
    // seen requested; with `forward` it hands each to the scheduler
    // (`requestLoopEntry`), and a site the scheduler does not take ends
    // there. `lowerLoopEntry` lowers a site's entry object (a tier thread;
    // the scheduler's `lowerEntry`); `publishLoopEntry` links it and arms its
    // loop word (compile thread 0, or any thread but the mutator in tests;
    // the scheduler's `publishEntry`).
    uint32_t loopSiteId(uint32_t unit, uint32_t k) const;
    std::vector<uint32_t> scanLoopRequests(bool forward);
    // The scheduler's state of site id `site`'s entry job (None: never queued).
    EntryState loopEntryState(uint32_t site) const;
    TierLowerResult lowerLoopEntry(uint32_t unit, uint32_t site,
                                   std::chrono::steady_clock::time_point queuedAt,
                                   const std::atomic<bool> *cancel);
    EntryState publishLoopEntry(uint32_t unit, uint32_t site);
    // The counter words of a run whose detector counts (null otherwise, and
    // before `start`).
    const CounterPage *counterPage() const { return counterPage_.get(); }
    // The tier-0 profile (CGEN_112): what `unit`'s tier-0 object records
    // (fixed in `create`; `None` after `start` found no room for the arena),
    // the arena (null without profiling, and before `start`), why profiling is
    // off for the run although asked for (empty otherwise), `unit`'s block (0
    // before its first tier-0 object linked) and its layout, and the feedback
    // its tier job made from its snapshot (null before, or when no site got
    // arms).
    UnitProfiling unitProfiling(uint32_t unit) const {
        return unit < profiling_.size() ? (UnitProfiling)profiling_[unit] : UnitProfiling::None;
    }
    const ProfileArena *profileArena() const { return profileArena_.get(); }
    const std::string &profileOff() const { return profileOff_; }
    uint64_t profileBlock(uint32_t unit) const;
    ProfileLayout profileLayout(uint32_t unit) const;
    std::shared_ptr<const UnitFeedback> profileFeedback(uint32_t unit) const;
    // The run's totals of the above (the `--verbose` profile line, CGEN_112).
    ProfileSummary profileSummary() const;
    // The descriptors by address (P4), null until the data unit linked with
    // target profiling on.
    const DescriptorNames *descriptorNames() const {
        return descNamesReady_.load(std::memory_order_acquire) ? &descNames_ : nullptr;
    }
    // k: how many tier jobs are lowered at once (1 under the fallback; 0 with
    // tiering off).
    unsigned tierThreads() const { return tierThreads_; }
    // Whether `unit` may ever be lowered again (the plan-time rule,
    // `eco::jit::tierEligible`); known from `create` on. The data unit is not.
    bool tierEligible(uint32_t unit) const {
        return unit < tierEligible_.size() && tierEligible_[unit] != 0;
    }
    // The number of eligible units (the unit log's `tier_eligible`).
    uint32_t tierEligibleUnits() const { return tierEligibleCount_; }
    // `unit`'s tier state; safe on any thread.
    TierState tierState(uint32_t unit) const;
    // Stops tiering for the run with reason `why` (`tierOff()` returns it):
    // queued and not yet linked tier work is abandoned and nothing is tiered
    // again. Units already hot stay hot.
    void stopTiering(TierOff why);
    // The scheduler's tier callbacks (HEAP_106), public for tests. `prepareTier`
    // builds the split facts of `kTierUpLevel` serially on the calling thread
    // (or reuses the base facts when the levels' parameters agree); false
    // when it failed or `cancel` was set. `lowerHot` runs stages 1-2 of
    // `unit`'s tier-1 object and keeps it; `publishHotUnit` links and
    // publishes the kept object (`publishHot`) and writes the unit log's
    // `tier` row; false leaves the unit at tier 0.
    bool prepareTier(const std::atomic<bool> &cancel);
    TierLowerResult lowerHot(uint32_t unit, std::chrono::steady_clock::time_point queuedAt,
                             const std::atomic<bool> *cancel);
    // U21: the scheduler's `lookup`, a tier job taken before the tier facts are prepared: the
    // manifest lookups of `lowerHot` (this run's feedback, then the fallback) without the module
    // or the facts. Lowered keeps a hit for `publishHotUnit`; Deferred keeps nothing, and the
    // unit's later `lowerHot` does not repeat these lookups.
    TierLowerResult lookupHot(uint32_t unit, std::chrono::steady_clock::time_point queuedAt,
                              const std::atomic<bool> *cancel);
    bool publishHotUnit(uint32_t unit);
    // U21: whether a tier job's lookup falls back to the manifest's recorded feedback.
    bool tierFeedbackFallback() const { return options_.tierFeedbackFallback; }
    // The hot source and its monitor; null unless the engine was created
    // with tiering on. They live as long as the engine.
    HotSource *hotSource() const { return hotSource_.get(); }
    HotMonitor *hotMonitor() const { return hotMonitor_.get(); }
    // How many units the monitor found hot so far.
    uint32_t tierUnitsOver() const { return hotMonitor_ ? hotMonitor_->unitsOver() : 0; }
    // What speculation did for `unit` (the unit log's `spec` column of its
    // first call: held, joined, failed or none); safe on any thread.
    SpeculationNote speculationNote(uint32_t unit) const;
    // Stops lowering for exit (UnitScheduler::finishForExit): queued work is
    // dropped, speculative and tier jobs stop at a cancellation point, and the
    // unit log gets its `exit` row. With `tierDrainLimit` it first waits for
    // the tier queues to empty. Then the hot source and its monitor stop, the
    // unit log gets `hot.csv` and its `tier-check` row, and the process-wide
    // `TierTestSnapshot` is filled. Idempotent. The before-exit hook
    // (eco_run_before_exit_hook) calls it on `System.exit` and
    // `eco_terminate_process`.
    void finishForExit();
    // The number of compile threads.
    unsigned compileThreads() const;
    // The number of pinned units (Design 8).
    unsigned pinnedUnits() const { return pinnedUnits_; }
    // Whether units are lowered on first call (false in eager mode).
    bool lazy() const { return !options_.eager; }
    // The object engine.
    EcoJIT &jit() { return *jit_; }
    // The frozen module and the base split facts (read-only, for the
    // program-item serialiser, EcoProgramStore.h).
    // Null while the module is loaded in the background (A5); the serialiser reads it only to
    // store a module this run parsed itself.
    mlir::ModuleOp frozenModule() const { return module_ ? *module_ : mlir::ModuleOp(); }
    // The program's module (A5): at once, or after the background load's latch opened (the
    // caller holding no lock); an error when that load failed or the run is exiting.
    llvm::Expected<mlir::ModuleOp> sourceModule();
    // The background load, or null.
    ProgramModuleLoad *moduleLoad() const { return options_.moduleLoad.get(); }
    // A5 (S9): how the tier facts came; and where built ones go (the program-item serialiser).
    // Facts built before the sink is set are handed to it when it is. Any thread.
    TierFactsSource tierFactsSource() const { return tierFactsSource_.load(std::memory_order_acquire); }
    // The time of the decode or build itself (the scheduler's `tierFactsNs` includes the wait on
    // the module latch).
    uint64_t tierFactsWorkNs() const { return tierFactsWorkNs_.load(std::memory_order_relaxed); }
    void setTierFactsSink(std::function<void(std::string)> sink);
    const SplitFacts &baseFacts() const { return *facts_; }
    // The unit plan.
    const UnitPlan &plan() const { return plan_; }
    // The stub block (null before `start`).
    const StubBlock *stubs() const { return stubs_.get(); }
    // The id the data unit has in the scheduler (one past the plan's units).
    uint32_t dataUnitId() const { return (uint32_t)plan_.units.size(); }
    // The engine that is the resolve target, or null.
    static LazyEngine *running();

    // Stops lowering, clears the resolve target, joins the compile threads,
    // then destroys the stubs and the object engine (which takes its stack map
    // sections out first).
    ~LazyEngine() override;

private:
    LazyEngine() = default;
    friend void absorbSpeculativeFatal(const char *reason, void (*beforePark)(const char *reason));

    // The scheduler's `Lower` for `unit`: stages 1-2 into `held_`, the hooks,
    // the unit log's `spec` row. A failure of a non-speculative reason is
    // reported (`reportFailure`); a speculative one is not.
    LowerOutcome lowerUnit(uint32_t unit, uint32_t requester, LowerReason reason,
                           const std::atomic<bool> *cancel);
    // How `produce` uses the cache: look up and use hits, or only compute
    // the keys (the fresh lowering after a failed load), or neither.
    enum class CacheUse { Lookup, KeyOnly, None };
    // Stages 1-2 of `unit` (`produceHeld`), with the cache used as `use` says.
    llvm::Expected<HeldUnit> produce(uint32_t unit, const std::atomic<bool> *cancel, CacheUse use);
    // Stages 1-2 of the data unit in slices (ObjectLoweringOptions::dataSliceGlobals).
    llvm::Expected<HeldUnit> produceDataSlices(const std::atomic<bool> *cancel, CacheUse use);
    // The same as before tiering 12 (`startupEager`): each slice cloned from
    // the whole data unit, one after another on the calling thread.
    llvm::Expected<HeldUnit> produceDataSlicesSerial(const std::atomic<bool> *cancel, CacheUse use);
    // The key of `module` lowered by `request` as an object of `unit`; with
    // `lookup`, a verified entry that passes the pre-link check goes into
    // `out` and true is returned (13 Design 1, 8).
    // `kind` is the entry's: `CodeUnit` or `DataUnit` for a tier-0 object,
    // `HotUnit` for a tier-1 one, whose pre-link check also runs
    // `hotObjectRefusal` (JITC_001). With `recordStats` false nothing goes
    // into the lowering statistics (a tier job records none).
    // `manifestId` (tiering 12, A4): the id the key is recorded under in the
    // program manifest (the unit, or the data slice), or UINT32_MAX for none.
    // `known` (R-B37): the manifest's key for this request, whose entry was absent; used as
    // the key with no digest (and no second lookup), or, with `manifestVerifyKeys`, checked
    // against the digest computed as before.
    bool cacheLookup(uint32_t unit, CachedKind kind, mlir::ModuleOp module,
                     const UnitRequest &request, bool lookup, bool recordStats,
                     HeldCacheEntry &entry, LoweredUnit &out, uint32_t manifestId,
                     const UnitCacheKey *known = nullptr);
    // Tiering 12, A4: the lookup through the program manifest, with no unit
    // module built: true with `entry` and `out` on a verified hit. A data
    // slice's pre-link check takes `dataNames`. On anything else (no manifest,
    // no entry, another request, a miss, a failed check: the entry is then
    // reported and deleted) false, and the caller takes the usual path.
    bool manifestLookup(uint32_t unit, uint32_t manifestId, CachedKind kind,
                        const UnitRequest &request, const std::vector<std::string> *dataNames,
                        HeldCacheEntry &entry, LoweredUnit &out,
                        std::optional<UnitCacheKey> *absent = nullptr, bool count = true);
    // U21 (JITC_001's lookup fallback): after the manifest lookup of tier-1 unit `unit` with
    // `request` (this run's feedback) missed, the lookup of the request the manifest recorded for
    // the unit: `request` with the recorded feedback, used only when its key lines give the
    // recorded request digest. True on a verified hit, as `manifestLookup`.
    bool fallbackLookup(uint32_t unit, const UnitRequest &request, HeldCacheEntry &entry,
                        LoweredUnit &out);
    // The body of `lowerHot` and `lookupHot`.
    TierLowerResult tierJob(uint32_t unit, std::chrono::steady_clock::time_point queuedAt,
                            const std::atomic<bool> *cancel, bool lookupOnly);
    // The scheduler's `Publish` for `unit`: stage 3 of `held_[unit]`, the
    // totals, the unit log's `call:` or start row, the hooks. Returns false
    // after reporting a failure.
    bool publishUnit(uint32_t unit, uint32_t requester);
    // The head's public name of `unit`, or "<data unit>".
    const char *headName(uint32_t unit) const;
    // The unit log's `spec` row of a speculative job of `unit` that ended with
    // `outcome` ("held", "failed", "fatal" or "cancelled").
    void logSpecRow(uint32_t unit, const char *outcome, uint64_t objectBytes);
    // Reports a unit's failure: before `start` returned, keeps the first text
    // for `start`; afterwards (M33g) the host's `lateFailure` or the default
    // line and `_Exit(125)`. One reporter: a later failing thread blocks.
    void reportFailure(uint32_t unit, uint32_t requester, LoweringStage stage,
                       const std::string &text);
    // The failure after the guest started (M33g): the host's `lateFailure`,
    // or `<fatalPrefix>cannot lower or link <function>: <line>`; then stdio
    // flushed and `_Exit(125)`. One reporter: a later caller blocks for ever.
    [[noreturn]] void reportFatal(const std::string &function, const std::string &line);
    // The public name of the function that requested `unit`.
    const std::string &requesterName(uint32_t unit, uint32_t requester) const;
    // What a tier-0 publication was lowered with, for the tier-0 ABI rule.
    struct TierZeroAbi {
        bool stable = true;
        std::vector<std::string> changed;
    };
    // `publishHeld`, also reporting the published object's ABI facts.
    llvm::Error publishHeldWith(uint32_t unit, HeldUnit held, TierZeroAbi &abi);
    // The unit log's `tier` row of `unit`'s tier job, which ended with
    // `outcome` ("hot", "abandoned", "cancelled" or "fatal").
    void logTierRow(uint32_t unit, const char *outcome);
    // Under --verbose: "<prefix>tier: abandoned <head>: <reason>".
    void noteTierAbandoned(uint32_t unit, const std::string &reason);
    // Stops the hot source and joins the monitor (SYS_014's order), once;
    // with `writeLog`, the unit log's `hot.csv` is then written if hot
    // detection ran. Any thread but the monitor's.
    void stopHotDetection(bool writeLog);

    // Destroyed last to first: the module needs the context.
    std::unique_ptr<mlir::MLIRContext> context_;
    mlir::OwningOpRef<mlir::ModuleOp> module_;
    std::unique_ptr<SplitFacts> facts_;
    // The split facts of `kTierUpLevel`, built by `prepareTier` when they
    // differ from `facts_`; `tierFactsUsed_` is the set tier jobs clone with
    // (written by `prepareTier` before it returns true, read by tier jobs
    // afterwards: ordered through the scheduler's mutex).
    std::unique_ptr<SplitFacts> tierFacts_;
    const SplitFacts *tierFactsUsed_ = nullptr;
    // A5 (S9): how the tier facts came (set by `prepareTier` before it returns true).
    std::atomic<TierFactsSource> tierFactsSource_{TierFactsSource::None};
    std::atomic<uint64_t> tierFactsWorkNs_{0};   // the decode or build, after the module latch
    // The sink of built tier facts, and facts built before it was set.
    std::mutex tierFactsSinkMutex_;
    std::function<void(std::string)> tierFactsSink_;
    std::string tierFactsPending_;
    UnitPlan plan_;
    ObjectLoweringOptions lowering_;
    LazyEngineOptions options_;
    std::unique_ptr<EcoJIT> jit_;
    std::unique_ptr<StubBlock> stubs_;
    std::unique_ptr<UnitLog> log_;
    // Hot detection (SYS_014), all null with tiering off. Declared before
    // the scheduler and stopped by `stopHotDetection` before anything is
    // freed: the monitor reads the index through the source.
    std::unique_ptr<UnitCodeIndex> codeIndex_;
    std::unique_ptr<HotSource> hotSource_;
    std::unique_ptr<HotMonitor> hotMonitor_;
    // The counting detector (CGEN_108), all empty under the sampler. Per unit
    // (and the data unit): its `UnitCounting`, fixed in `create`; the words,
    // taken from the slab in `start` before any unit is linked; and
    // `hotSource_` again when it is the count source, to attach the words.
    std::vector<uint8_t> counting_;
    std::unique_ptr<CounterPage> counterPage_;
    // The tier-0 profile (CGEN_112), all empty without it. Per unit: its
    // `UnitProfiling`, fixed in `create`; its block's address (set under the
    // link lock before its first tier-0 object links, read by the symbol
    // generator and the tier job); and, under `profileMutex_`, its layout,
    // whether its block is the sink, and the feedback and statistics of its
    // tier job's snapshot (profile.csv).
    struct ProfileRecord {
        ProfileLayout layout;
        bool linked = false, isVoid = false, read = false;
        bool byTier = false;   // read for tier-up (verdict, tier job or loop entry), not at exit
        std::shared_ptr<const UnitFeedback> feedback;
        ProfileStats stats;
        // The tier job's lowering with that feedback: whether it was a cache
        // hit, and what `applyUnitFeedback` did when it was not.
        bool tierHit = false;
        // U21: whether the tier job looked up the manifest's recorded feedback, and found its
        // object that way (profile.csv's `fallback`).
        bool fallbackLooked = false, fallbackHit = false;
        ProfileApplied applied;
        // With the unit log on (P3.5's diagnosis, Design 5a):
        // the snapshot's words, the unit's counter word and the time when
        // the block was read (`feedback.txt`).
        std::vector<uint64_t> snapWords;
        uint64_t snapCount = 0;
        int64_t snapNs = 0;
    };
    std::vector<uint8_t> profiling_;
    // Target feedback (P4): the descriptors by address, filled when the data
    // unit links (thread 0, before main) and immutable once ready.
    DescriptorNames descNames_;
    std::atomic<bool> descNamesReady_{false};
    std::unique_ptr<ProfileArena> profileArena_;
    std::unique_ptr<std::atomic<uint64_t>[]> profileBlocks_;
    mutable std::mutex profileMutex_;
    std::vector<ProfileRecord> profileRecords_;
    std::string profileOff_;
    // Reads `unit`'s block once and keeps its feedback: the monitor thread in
    // the poll that finds the unit hot (P3.5, Design 5a (e)), else the tier
    // job before stage 1 or a loop entry's job, whichever comes first (all
    // `byTier`), or the unit log at exit for a unit that never tiered. Never
    // fails: a unit without a usable block gets none.
    void readProfile(uint32_t unit, bool byTier);
    // The unit log's `feedback.txt` (P3.5, Design 5a; sites only since U20).
    std::string feedbackDump() const;
    // Loop swapping (CGEN_109, HEAP_107), all empty with the mode `Off`. Per
    // unit: whether its tier-0 request has swap sites, fixed in `create`; the
    // swap facts of its tier-0 object, kept at its publication; and its swap
    // table once armed (the entries' addresses by site number), which tier-0
    // code may read for the rest of the run. Written under the link lock.
    std::vector<uint8_t> swapSites_;
    std::unique_ptr<SwapPage> swapPage_;
    std::vector<LoopSwapFacts> swapFacts_;
    std::vector<std::unique_ptr<uint64_t[]>> swapTables_;
    std::atomic<uint64_t> swapSitesLinked_{0};
    std::atomic<uint32_t> swapUnitsLinked_{0}, swapArmed_{0}, swapRefused_{0};
    // Lazy loop entries (HEAP_108), all empty unless a lazy mode runs: each
    // unit's first site id (`siteBase_[u] + k`, the bound kSwapMaxLoops x
    // members per unit), the countdown, the wait mode, the request scanner;
    // per site with an entry job, what the unit log and the publication need
    // (under `entryMutex_`); and the totals the engine keeps.
    struct LoopEntryJob {
        std::optional<LoweredUnit> lowered;   // between lowerLoopEntry and publishLoopEntry
        int64_t seenNs = 0, startNs = 0, loweredNs = 0, armedNs = 0;
        int thread = -1;
        uint64_t objectBytes = 0;
        bool logged = false;   // its tier-loop row is written
    };
    std::vector<uint32_t> siteBase_;
    uint32_t loopSites_ = 0;
    uint64_t loopRequestAfter_ = 0;
    bool loopWait_ = false;
    std::unique_ptr<LoopRequestScanner> loopScanner_;
    std::mutex entryMutex_;
    std::unordered_map<uint32_t, LoopEntryJob> entryJobs_;
    std::atomic<uint64_t> loopWanted_{0}, loopRequested_{0}, loopTextBytes_{0};
    bool loopWaitOn_ = false;   // the wait word was set (markMainStarted)
    // Whether tier-1 publications keep the slots at tier 0 (`Only`,
    // `LazyOnly`): tier-1 code is then reached through transfers alone.
    bool slotsKept() const {
        return (options_.tierSwap == TierSwap::Only || options_.tierSwap == TierSwap::LazyOnly) &&
               !swapSites_.empty();
    }
    // The unit and site number of a site id.
    std::pair<uint32_t, uint32_t> siteOf(uint32_t site) const;
    // The tier-loop row of site `site` (once), with `outcome`; and the end
    // of a wait-mode request that was not armed (the `never` store).
    void logLoopRow(uint32_t site, const char *outcome);
    void endLoopWait(uint32_t site);
    // The run profile (JitRunProfile; null when the run has none). Defined in EcoLazyEngine.cpp.
    struct RunProf;
    std::unique_ptr<RunProf> runProf_;
    std::string runProfOff_;   // why the run has none (set in `create`)
    // The monitor's round (afterPoll): the join, then a snapshot when one is due.
    void runProfileTick(int64_t nowNs, bool last);
    void runProfileJoin(int64_t nowNs);
    eco::run::cache::ProfileSnapshot runProfileSnapshot(int64_t nowNs, int64_t settleNs);
    // A code unit's tier-0 publication with its key (publishHeldWith).
    void runProfilePublished(uint32_t unit, const UnitCacheKey &key);
    CountSource *countSource_ = nullptr;
    // `hotSource_` again when it is the source over the sampler and the count
    // source (either detector); `countSource_` is then its count source.
    EitherSource *eitherSource_ = nullptr;
    std::string tierSamplingOffDetail_;   // written by `markMainStarted` only
    std::atomic<bool> tierOn_{false};
    std::atomic<TierOff> tierOff_{TierOff::Default};
    std::string tierOffDetail_;          // written by `markMainStarted` only
    std::atomic<int64_t> mainNs_{0};     // when the monitor started
    std::mutex hotStopMutex_;            // one `stopHotDetection` at a time
    bool hotLogWritten_ = false;         // guarded by hotStopMutex_
    std::unique_ptr<UnitScheduler> scheduler_;
    // HEAP_101: the JitCode ids of the slab, the stub block's code and the resolver; removed by ~LazyEngine.
    std::vector<uint64_t> jitCodeIds_;

    // Names the program defines (functions and globals), which a unit's
    // external names may use without the table.
    llvm::StringSet<> programNames_;
    std::mutex linkMutex_;            // one link at a time (Design 9)
    GcLeafLedger ledger_;             // guarded by linkMutex_
    std::atomic<bool> loaded_{false}; // start() returned: failures are late
    std::atomic<bool> started_{false};   // start() began: the hook list is fixed
    // The publication hooks, in registration order; immutable once `started_`.
    std::vector<PublishHook> publishHooks_;
    std::atomic<HotPublication> hotPublication_{HotPublication::Off};
    // Per code unit: its tier-1 object was published. Guarded by linkMutex_.
    std::vector<uint8_t> hot_;
    std::atomic<int> parked_{0};      // live MutatorParked scopes
    std::mutex startErrorMutex_;
    std::string startError_;          // the first failure before start() returned
    LoweringStage startErrorStage_ = LoweringStage::Backend;   // guarded by startErrorMutex_
    unsigned pinnedUnits_ = 0;
    // Per unit: why it was made (for the unit log): trigger, request time,
    // tid; and when its lowering started and ended (a held unit keeps its
    // speculative job's times), with its object's size.
    struct Request {
        std::atomic<int64_t> requestNs{0};
        std::atomic<int64_t> tid{0};
        std::atomic<int64_t> startNs{0};
        std::atomic<int64_t> loweredNs{0};
        std::atomic<uint64_t> objectBytes{0};
        std::atomic<uint8_t> cache{0};   // the unit log's cache column: 0 none, 1 hit, 2 miss
    };
    std::unique_ptr<Request[]> requests_;
    // Per unit: the lowered object between `Lower` and `Publish`. Written only
    // by the thread that lowers it, before it reports to the scheduler; read
    // only by the thread the scheduler then gives the unit's `Publish`.
    std::vector<std::optional<HeldUnit>> held_;

    // Tier-up (HEAP_106). Per unit: whether it is eligible and (when a
    // selection was given) selected; whether its tier-0 publication came from
    // a lowering that kept every member's ABI (written before the unit is
    // Published); and the lowered tier-1 object between `lowerHot` and
    // `publishHotUnit` (the same single-writer, single-reader rule as
    // `held_`; the scheduler's `dropped` callback frees one nobody links).
    std::vector<uint8_t> tierEligible_, tierSelected_, tierZeroAbiStable_;
    // What `lowerHot` hands to `publishHotUnit` for one unit: the whole
    // lowered unit (from the backend or from the cache), and the cache's
    // view of it (plans/eco-run-tiering-07-cache.md): the key and whether it
    // was a hit, the copy to store after a miss once the unit is published
    // (JITC_003), and the unit log's cache column (0 none, 1 hit, 2 miss).
    struct TierJob {
        LoweredUnit lowered;
        HeldCacheEntry entry;
        std::optional<CachedUnit> copy;
        uint8_t cache = 0;
    };
    std::vector<std::optional<TierJob>> tierLowered_;
    uint32_t tierEligibleCount_ = 0;
    unsigned tierThreads_ = 0;
    // Per unit: the times of its tier job for the unit log (monotonic ns; 0:
    // not reached), its thread and its object's size.
    struct TierRecord {
        std::atomic<int64_t> hotNs{0}, startNs{0}, loweredNs{0}, publishedNs{0};
        std::atomic<int> thread{-1};
        std::atomic<uint64_t> objectBytes{0};
        std::atomic<uint8_t> cache{0};   // the `tier` row's cache column: 0 none, 1 hit, 2 miss, 3 fallback
    };
    std::unique_ptr<TierRecord[]> tierRecords_;
    // U21: per unit, what its `lookupHot` found before it was parked (its manifest lookups were
    // made, and R-B37's key when the manifest's object was absent), read by its later `lowerHot`.
    // Written and read only by the thread running the unit's tier job; the scheduler's mutex
    // orders the two jobs.
    struct TierLookupNote {
        bool done = false;
        std::optional<UnitCacheKey> absent;
    };
    std::vector<TierLookupNote> tierLookupNotes_;
    // Per function: its tier-1 body once its unit was published hot (0 before).
    std::unique_ptr<std::atomic<uint64_t>[]> hotBody_;
    std::atomic<bool> mainStartedFlag_{false};
    // Set by `markMainStarted` before the scheduler is told: from then on a
    // tier job may look its unit up in the cache, never before (JITC_001).
    std::atomic<bool> tierLookupsOpen_{false};
    std::atomic<uint64_t> tierEntries_{0}, tierFirstCallsTier0_{0};
    std::atomic<bool> exitNoted_{false};   // the first `finishForExit` began
};

} // namespace eco::jit

#endif // ECO_JIT_LAZY_ENGINE_H
