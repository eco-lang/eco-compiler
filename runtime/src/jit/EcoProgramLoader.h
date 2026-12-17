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
#include "EcoObjectLowering.h"
#include "EcoUnitScheduler.h"

#include "mlir/IR/BuiltinOps.h"
#include "mlir/IR/MLIRContext.h"
#include "mlir/IR/OwningOpRef.h"
#include "llvm/ADT/StringRef.h"
#include "llvm/Support/Error.h"
#include "llvm/Support/MemoryBuffer.h"

#include <cstdint>
#include <memory>
#include <optional>
#include <string>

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
    // At most this many global definitions per data-unit object under JITLink
    // (ObjectLoweringOptions::dataSliceGlobals); empty: kJITLinkDataSliceGlobals.
    // Must be at least 1. Under RuntimeDyld the data unit is one object and a
    // value here fails the load (11 review L3: lets callers and tests choose
    // the slicing).
    std::optional<unsigned> dataSliceGlobals;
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

    LazyTotals lazyTotals() const { return engine->totals(); }
    bool stackMapsComplete() const { return engine->stackMapsComplete(); }
    void finishForExit() { engine->finishForExit(); }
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
// --jit-threads=<n> (0..256), --speculate=off|plan|refs. The last occurrence wins.
// For ECO_RUNNER_FLAGS.
// Returns false with a message naming the flag in `error`.
bool applyLoadFlags(llvm::StringRef flags, LoadOptions &options, std::string &error);

// Empty where lazy lowering is supported (Linux x86-64); otherwise "platform"
// (M33c): `loadProgram` runs eager there.
llvm::StringRef lazyUnsupportedReason();

} // namespace eco::jit

#endif // ECO_PROGRAM_LOADER_H
