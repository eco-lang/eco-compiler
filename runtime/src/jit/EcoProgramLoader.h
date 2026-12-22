//===- EcoProgramLoader.h - Load a whole program into the lazy JIT --------===//
//
// The one loader every JIT host uses (eco-run, EcoRunner, `ecoc -emit=jit`;
// plans/eco-run-jit-05-lazy-engine.md, Design 2 and 12): parse and verify the
// MLIR, run the whole-program MLIR pipeline closed world, compact calls, cut
// the unit plan, create the object engine with the runtime symbols and check
// every external declaration against them, then start the lazy engine (stub
// block, data unit, start-up and pinned units, or every unit in eager mode).
//
// The host then runs 02's `eco::runProgram` with these hooks: installStackMap
// calls `stackMapsComplete()` on the mutator, initGlobals calls
// `initGlobals`, the last hook before main calls `engine->markMainStarted()`,
// and callMain calls `entry`. `finishForExit()` runs on every exit path.
//
//===----------------------------------------------------------------------===//

#ifndef ECO_PROGRAM_LOADER_H
#define ECO_PROGRAM_LOADER_H

#include "EcoJIT.h"
#include "EcoJITTypes.h"
#include "EcoLazyEngine.h"
#include "EcoProgramCache.h"
#include "EcoProgramStore.h"
#include "EcoProgramModuleLoad.h"
#include "EcoTiering.h"
#include "EcoObjectLowering.h"
#include "EcoUnitScheduler.h"

#include "mlir/IR/BuiltinOps.h"
#include "mlir/IR/MLIRContext.h"
#include "mlir/IR/OwningOpRef.h"
#include "llvm/ADT/StringRef.h"
#include "llvm/Support/Error.h"
#include "llvm/Support/MemoryBuffer.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace eco {
class LoweringStats;
}

namespace eco::jit {

/**
 * How `loadProgram` loads a program.
 */
struct LoadOptions {
    unsigned optLevel = 2;                 // every unit; ECO_JIT_UNIT_MAX_OPS is read here too
    unsigned jitThreads = 0;               // --jit-threads, 0..256 (0 automatic)
    bool eager = false;                    // --eager; ECO_JIT_EAGER=1 also sets it
    bool closedWorld = true;               // false is refused: Pipeline, "open world is not supported"
    bool verbose = false;                  // `<fatalPrefix>...` progress lines on stderr
    LoweringStats *stats = nullptr;        // phases of the load and of every unit
    EcoJITOptions engine;                  // slab size, stack map, objectListeners (15)
    std::string fatalPrefix = "eco-run: ";
    LateFailure lateFailure;               // 07
    CompileThreadHooks compileThreadHooks; // 15
    UnitObjectCache *unitCache = nullptr;  // 13
    uint64_t epochMonotonicNs = 0;         // unit log epoch
    // 06: the speculation policy; Default: ECO_RUN_SPECULATE, else
    // kDefaultSpeculatePolicy; Off in eager mode and with one compile thread
    // (`resolveSpeculatePolicy`). A bad ECO_RUN_SPECULATE fails the load
    // (stage Pipeline).
    SpeculatePolicy speculate = SpeculatePolicy::Default;
    uint64_t speculationHeldBytes = 0;     // held-object budget; 0: kDefaultSpeculationHeldBytes
    // Tiering (plans/eco-run-tiering-05-hot-sampler.md): Default: ECO_RUN_TIER,
    // else Off (`resolveTierPolicy`; a host that wants another default maps
    // Default itself before it loads, as eco-run does). A bad ECO_RUN_TIER
    // fails the load (stage Pipeline). When the policy resolves to On, the
    // load reserves the sample signal (SYS_013).
    TierPolicy tier = TierPolicy::Default;
    // Theta in nanoseconds; unset: ECO_RUN_TIER_HOT_MS, else kTierHotCpu
    // (`resolveTierHotNs`; a bad value fails the load, stage Pipeline).
    std::optional<uint64_t> tierHotNs;
    // Plain fields no shipped host sets; the test hosts fill them from their
    // variables (EcoTierTesting.h). They go to the engine as they are
    // (`LazyEngineOptions` says what each does). `tierSync` also turns
    // speculation off for the run.
    TierSelection tierSelect;
    std::chrono::milliseconds tierDrainLimit{0};
    bool tierSync = false;
    bool tierHoldLower = false;
    std::function<bool(TierSeam point, uint32_t unit, LoweredUnit *lowered)> tierSeam;
    // The hot detector (CGEN_108; `LazyEngineOptions` says what each does).
    // Every host leaves the default, `CountLoops`; a test host may choose
    // another (`ECO_RUN_TIER_TEST_DETECT`). `tierProbesFor` says what the
    // load probes: under `Count` or `CountLoops` none of the sampler's
    // probes, under `Both` or `BothLoops` not the sample timer (a sampler
    // that cannot start leaves the run on counting alone). `tierHotCalls` 0 is `kTierHotCalls`; a value above
    // `kTierHotCallsMax` fails the load (stage Pipeline).
    TierDetect tierDetect = kDefaultTierDetect;
    uint64_t tierHotCalls = 0;
    uint64_t tierCountScanNs = 0;
    // The tier-0 profile (CGEN_112; `LazyEngineOptions` says what each does).
    // eco-run's driver sets `Targets` unless ECO_RUN_TIER_PROFILE=off (user
    // ruling U20, resolveProductTierProfile); every other host leaves the
    // default; a test host may set both (`ECO_RUN_TIER_TEST_PROFILE`,
    // `ECO_RUN_TIER_TEST_PROFILE_MIN`).
    UnitProfiling tierProfile = UnitProfiling::None;
    int64_t tierProfileMin = -1;
    // U21: `LazyEngineOptions::tierFeedbackFallback`; a test host's ECO_RUN_TIER_TEST_FALLBACK=off
    // clears it.
    bool tierFeedbackFallback = true;
    // The run profile (JitRunProfile; `LazyEngineOptions` says what each does). The driver sets
    // the mode from ECO_RUN_KEEP_PROFILE and `runProfileUse` to kRunProfileKeptUse; a test host
    // may choose the techniques (ECO_RUN_TIER_TEST_RUNPROF) and trust (…_RUNPROF_TRUST).
    eco::run::cache::RunProfileMode runProfile = eco::run::cache::RunProfileMode::Off;
    uint8_t runProfileUse = 0;
    bool runProfileTrust = false;
    // Hot loop swapping (CGEN_109; `TierSwap` says what each value does).
    // `Off` in every shipped host; a test host may choose another
    // (`ECO_RUN_TIER_TEST_SWAP`). With tiering off it changes nothing.
    TierSwap tierSwap = TierSwap::Off;
    // `LazyEngineOptions::startupEager` (tiering 12; ECO_RUN_TIER_TEST_STARTUP).
    bool startupEager = false;
    // Tiering 12, B4 (test hosts, ECO_RUN_TIER_TEST_HOLD=extern-check): the background
    // external-name check waits until the loader joins it, after every other start-up stage
    // finished or failed, so the error precedence is shown, not hoped for.
    bool externCheckHold = false;
    // Tiering 12, Part A: the program cache and this input's program key (the
    // driver computes it when the cache is open and its program level on).
    // With both set the load tries the prepared set first and stores what it
    // computed after `start` (EcoProgramStore.h). `programStoreHold`: test
    // hosts only (ECO_RUN_TIER_TEST_HOLD=serialise...).
    ProgramCache *programCache = nullptr;
    std::optional<ProgramKey> programKey;
    ProgramStoreHold programStoreHold = ProgramStoreHold::None;
    // Test hosts only (ECO_RUN_TIER_TEST_HOLD=module-load, module-load-exit): the background
    // module load's hold (EcoProgramModuleLoad.h).
    ModuleLoadHold moduleLoadHold = ModuleLoadHold::None;
    // Test hosts only (ECO_RUN_TIER_TEST_MODULE_LOAD=fail-parse): the background load's parse
    // fails, so its fallback (R-B38) runs.
    bool moduleLoadFailParse = false;
    // R-B37, test hosts only (ECO_RUN_TIER_TEST_MANIFEST_VERIFY=1): LazyEngineOptions'.
    bool manifestVerifyKeys = false;
    // Under the lazy swap modes (HEAP_108), the back edges a wanted loop
    // word counts down before its site requests an entry; 0 is the mode's
    // default (`kTierLoopRequestAfter`, 1 under `LazyOnly`), at most
    // `kTierLoopRequestAfterMax`. A test host's knob
    // (`ECO_RUN_TIER_TEST_LOOP_AFTER`).
    uint64_t tierLoopRequestAfter = 0;
    // At most this many global definitions per data-unit object under JITLink
    // (ObjectLoweringOptions::dataSliceGlobals); empty: kJITLinkDataSliceGlobals.
    // Must be at least 1. Under RuntimeDyld the data unit is one object and a
    // value here fails the load (11 review L3: lets callers and tests choose
    // the slicing).
    std::optional<unsigned> dataSliceGlobals;
    // Publication hooks (HEAP_105; `eco::jit::PublishHook` has the contract),
    // registered by `LazyEngine::create` in this order, so they see every
    // unit published while the program loads as well.
    std::vector<PublishHook> publishHooks;
    // A test seam: called with the engine after `LazyEngine::create` and
    // before `start()`. Shipped callers leave it empty.
    std::function<void(LazyEngine &)> beforeStart;
};

/**
 * A loaded program: the running engine and its entry points.
 */
struct LinkedProgram {
    std::unique_ptr<LazyEngine> engine;    // engine->jit() is the EcoJIT
    int64_t (*entry)() = nullptr;          // the stub of eco_main
    void (*initGlobals)() = nullptr;       // the stub of __eco_init_globals, or null
    bool lazy = true;                      // false when eager, or by platform
    unsigned compileThreads = 0;           // the effective count
    unsigned pinnedUnits = 0;              // Design 8; 07 prints it under --verbose
    SpeculatePolicy speculate = SpeculatePolicy::Off;   // resolved (06)
    unsigned speculativeThreads = 0;       // S (06)
    // Tiering as the load resolved it: On, or Off with the reason. The
    // engine's `tierPolicy()` and `tierOff()` also show a hot source that
    // failed to start at main.
    TierPolicy tier = TierPolicy::Off;
    TierOff tierOff = TierOff::Default;
    unsigned tierThreads = 0;              // k: tier jobs lowered at once (0 when off)

    // Tiering 12: the program-item serialiser, or null. Declared after
    // `engine`, so it is destroyed first (it reads the engine's module).
    std::shared_ptr<ProgramStore> programStore;   // shared: the tier facts sink holds a weak one
    // The run's unit manifest (tiering 12, A4), or null without the program cache.
    std::shared_ptr<ProgramManifest> manifest;
    // Program items not handed to the cache when `finishForExit` stopped the serialiser.
    unsigned programItemsNotStored = 0;

    LazyTotals lazyTotals() const { return engine->totals(); }
    bool stackMapsComplete() const { return engine->stackMapsComplete(); }
    // The serialiser stops (waiting only while it writes the module item,
    // JITC_003 as amended by U15), then the engine's work in flight.
    void finishForExit() {
        if (programStore)
            programItemsNotStored = programStore->stopForExit();
        engine->finishForExit();
    }
};

/**
 * A program ready for the lazy engine: the loader's steps 1-4 done (parsed
 * and verified, the closed-world pipeline run, calls compacted, the unit plan
 * cut), with the lowering options of the run. What `LazyEngine::create` takes
 * besides the object engine.
 */
struct PreparedLowering {
    std::unique_ptr<mlir::MLIRContext> context;
    mlir::OwningOpRef<mlir::ModuleOp> module;   // frozen from here on
    UnitPlan plan;
    ObjectLoweringOptions lowering;
};

// Steps 1-4 of `loadProgram` on `mlir`: parse and verify, the closed-world
// pipeline, `prepareSplitSource` and the unit plan (cap from
// ECO_JIT_UNIT_MAX_OPS), each timed in `options.stats`. Every failure is a
// `LoweringError` naming its stage; a program without `main` is refused
// (stage Plan). Also used by `eco-jit-link-bench`
// (plans/eco-run-jit-11-jitlink.md, step 0).
llvm::Expected<PreparedLowering> prepareLoweringModule(std::unique_ptr<llvm::MemoryBuffer> mlir,
                                                       const LoadOptions &options);

// Steps 1-3 of `loadProgram` on `mlir` in `context` (set up as `prepareLoweringModule` sets up its
// own): parse and verify, the closed-world pipeline and `prepareSplitSource`, timed in `stats`
// when given. Also the background module load's fallback (tiering 12, R-B38).
llvm::Expected<mlir::OwningOpRef<mlir::ModuleOp>>
parseAndPrepareSource(std::unique_ptr<llvm::MemoryBuffer> mlir, mlir::MLIRContext &context,
                      const LoadOptions &options, LoweringStats *stats);

// Loads the whole-program eco MLIR (text or bytecode) in `mlir` as the file
// comment says. Every failure is a `LoweringError` naming its stage. The
// entry points are stubs, valid when it returns; calling them before the
// stack maps are installed is the host's error.
llvm::Expected<LinkedProgram> loadProgram(std::unique_ptr<llvm::MemoryBuffer> mlir,
                                          const LoadOptions &options);

// The one source of a run's lowering options (13 keys it): {optLevel,
// ObjectFlavour::Jit, unitMaxOpsFromEnvironment(), verbose}.
llvm::Expected<ObjectLoweringOptions> objectLoweringOptionsFor(const LoadOptions &options);

/**
 * What the engine `loadProgram` makes from a `LoadOptions` does to linking,
 * for the object cache's engine key (plans/eco-run-jit-13-warm-start-cache.md,
 * Design 4.4).
 */
struct EngineKeyFacts {
    std::string linker = "rtdyld";             // "rtdyld" | "jitlink"
    bool inlineTls = false;
    int64_t tlsBumpState = 0, tlsRootSp = 0;   // meaningful only when inlineTls
};

// The engine facts of `options`, decided by the functions the engine itself
// calls (selectJITLinker, decideHostTls), so the two cannot disagree. A bad
// ECO_JIT_LINKER is an error (which loadProgram then reports too).
llvm::Expected<EngineKeyFacts> engineKeyFacts(const LoadOptions &options);

// Applies blank-separated flags in eco-run's spelling: -O0..-O3, --eager,
// --jit-threads=<n> (0..256), --speculate=off|plan|refs, --tier=off|on. The
// last occurrence wins.
// For ECO_RUNNER_FLAGS.
// Returns false with a message naming the flag in `error`.
bool applyLoadFlags(llvm::StringRef flags, LoadOptions &options, std::string &error);

// Empty where lazy lowering is supported (Linux x86-64); otherwise "platform"
// (M33c): `loadProgram` runs eager there.
llvm::StringRef lazyUnsupportedReason();

} // namespace eco::jit

#endif // ECO_PROGRAM_LOADER_H
