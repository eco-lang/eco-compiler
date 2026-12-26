//===- EcoProgramLoader.h - Load a whole program into the lazy JIT --------===//
//
// Several hosts run Elm programs through the JIT, and all of them have to turn a program into a running engine in the
// same way. This component is the one place where that is done.
//
// A program arrives as MLIR that mixes the eco dialect with standard ones, in one module or as a bundle of fragments
// (see EcoProgramModule.h). `loadProgram` takes these steps:
//
// 1. Parse the input as one module and verify it.
// 2. Run the whole-program passes, closed world: of the module's symbols, only `main` and `__eco_init_globals`, the
//    initialiser of the program's globals, are used from outside.
// 3. Shorten the calls to functions that the module only declares (`prepareSplitSource`). From here on the module is
//    frozen: it is not changed again, because the engine's threads copy parts out of it at the same time.
// 4. Cut the program into units, the groups of functions that are lowered together. The result is the unit plan.
// 5. Create the object engine, `EcoJIT`, give it the addresses of the runtime's and the kernels' functions, and check
//    that it knows the symbols that the program needs from outside, as `externalDeclarationNames` lists them. A
//    missing one is so reported before `main`.
// 6. Create the lazy engine, `LazyEngine`, and start it. That links the program's global data, and the units that have
//    to be there before `main`: normally those of the initialiser and of `main`, and the pinned units, which hold a
//    function that cannot be compiled on its first call. In eager mode it is every unit.
//
// A host that has a program cache can skip most of steps 1 to 4. The cache holds the frozen module and the results
// computed from it, as EcoProgramCache.h describes. If it holds enough of them, the engine can start while the module
// is still being read on another thread. What this run had to compute is stored after the start, also on another
// thread.
//
// The speculation and tiering policies, the thresholds for a hot unit and the choice of linker are checked before the
// program is parsed. The decisions that lowering, linking and the object cache's key must agree on, which are the
// linker and whether thread-local words are read inline, come from the same functions for all three.
//
// The host runs the loaded program on one thread, in this order: `LinkedProgram::stackMapsComplete`, then
// `initGlobals` if there is one, then `LazyEngine::markMainStarted`, then `entry`. Before the process exits, it calls
// `LinkedProgram::finishForExit`.
//
//===----------------------------------------------------------------------===//

#ifndef ECO_PROGRAM_LOADER_H
#define ECO_PROGRAM_LOADER_H

#include "EcoJIT.h"
#include "EcoJITTypes.h"
#include "EcoLazyEngine.h"
#include "EcoPartCache.h"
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

namespace eco { class PartStore; }

namespace eco::jit {

/// How a program that the program cache does not have is lowered.
enum class ProgramLinkMode {
    Whole,    ///< All of it at once.
    Parts,    ///< Fragment by fragment, with the results for unchanged fragments from the cache, or else whole.
    Verify,   ///< As `Parts` and also as `Whole`. The load fails if the two differ.
};
/// Sets `mode` to what the environment variable `ECO_RUN_LINK` names: `parts`, which is the default, `whole` or `verify`.
/// Returns false, with `error` set, for any other value.
bool programLinkModeFromEnvironment(ProgramLinkMode &mode, std::string &error);

/// The settings of one load, and of the engine that it makes.
///
/// Members marked as being for test hosts should be left at their defaults by any other host. `LazyEngineOptions` says
/// more about those that are passed on to the engine.
///
/// The objects that the pointers refer to, those in `engine` included, are not owned. They must outlive the
/// `LinkedProgram` that the load returns.
struct LoadOptions {
    /// The optimisation level, 0 to 3; a higher number counts as 3. In a run that tiers it is the base level, and busy
    /// units are lowered again at `kTierUpLevel`.
    unsigned optLevel = 2;
    unsigned jitThreads = 0;               ///< Compile threads; see `effectiveJitThreads`, which also resolves 0.
    /// Whether to lower every unit before `main`. `ECO_JIT_EAGER=1` asks for the same, and it is always done where
    /// `lazyUnsupportedReason` gives a reason. Speculation and tiering are then off.
    bool eager = false;
    /// Must be true. If it is false, `parseAndPrepareSource` refuses the program. A module that comes from the program
    /// cache was prepared closed world, and the member is not looked at.
    bool closedWorld = true;
    bool verbose = false;                  ///< Print progress lines, which start with `fatalPrefix`, on stderr.
    LoweringStats *stats = nullptr;        ///< Receives the times of the load and of the units; null for none.
    /// The settings of the object engine. `hostTls` is ignored: the load decides it.
    EcoJITOptions engine;
    std::string fatalPrefix = "eco-run: "; ///< Starts the messages that the engine prints.
    /// Called to report a unit that cannot be lowered or linked, once the load has ended and if the run cannot go on
    /// without it. If it returns, the engine ends the process with status 125. If it is empty, the engine prints a
    /// message and does the same.
    LateFailure lateFailure;
    /// Called on the engine's threads, and on those that check names, load the module and store the program.
    CompileThreadHooks compileThreadHooks;
    UnitObjectCache *unitCache = nullptr;  ///< The cache of single objects, or null for none.
    uint64_t epochMonotonicNs = 0;         ///< The zero of the unit log's times, on the monotonic clock; 0 means now.

    // Speculation: lowering units ahead of their first call
    /// `resolveSpeculatePolicy` resolves it. A bad `ECO_RUN_SPECULATE`, if it is read, fails the load.
    SpeculatePolicy speculate = SpeculatePolicy::Default;
    uint64_t speculationHeldBytes = 0;     ///< See `kDefaultSpeculationHeldBytes`, which 0 stands for.

    // Tiering: lowering busy units again at a higher level
    /// `resolveTierPolicyWith` resolves it, and gives `Off` for `Default` unless `ECO_RUN_TIER` says otherwise. A bad
    /// `ECO_RUN_TIER`, if it is read, fails the load. A host that wants another default must set `On` or `Off` itself.
    TierPolicy tier = TierPolicy::Default;
    /// Theta, the sampled CPU time in nanoseconds that makes a unit hot for a sampling detector; 0 is forced mode with
    /// any detector. If it is not set, `ECO_RUN_TIER_HOT_MS` is read, and a bad value fails the load even when the run
    /// does not tier.
    std::optional<uint64_t> tierHotNs;
    TierSelection tierSelect;              ///< For test hosts: which units tier in forced mode.
    /// For test hosts: how long at most the engine's `finishForExit` waits for queued tier-1 work. 0 for no wait.
    std::chrono::milliseconds tierDrainLimit{0};
    /// For test hosts: sync mode, in which a unit normally gets to tier 1 before its first call goes on. In a run that
    /// tiers, it turns speculation off.
    bool tierSync = false;
    bool tierHoldLower = false;            ///< For test hosts: a tier-1 job waits until it is cancelled.
    /// For test hosts: called at the points that `TierSeam` lists, to inject faults.
    std::function<bool(TierSeam point, uint32_t unit, LoweredUnit *lowered)> tierSeam;
    /// How hot units are found. Another detector than the default is for test hosts. A sampling one needs the sample
    /// signal, so a load that would otherwise tier then reserves that signal for the life of the process.
    TierDetect tierDetect = kDefaultTierDetect;
    /// The threshold of a counting detector; 0 stands for `kTierHotCalls`. A value above `kTierHotCallsMax` fails the
    /// load, even when the run does not tier.
    uint64_t tierHotCalls = 0;
    uint64_t tierCountScanNs = 0;          ///< The time between two reads of the counts; 0 for `kTierMonitorPeriod`.
    /// What tier-0 code records for tier 1. It has an effect only in a run that tiers from base level 0. eco-run asks
    /// for `Targets` unless `ECO_RUN_TIER_PROFILE` is `off`.
    UnitProfiling tierProfile = UnitProfiling::None;
    /// The fewest calls that must have been counted at a call site before tier 1 makes use of its counted targets. A
    /// negative value stands for `kTierSiteSamplesMin`, and 0 sets no minimum.
    int64_t tierProfileMin = -1;
    /// Whether a tier-1 lookup in `unitCache` that misses with this run's profile is tried again with the profile
    /// recorded in the program cache's manifest. Turning it off is for test hosts.
    bool tierFeedbackFallback = true;
    /// What to do with the run profile, the record of earlier runs. It has no effect without `unitCache` or tiering.
    eco::run::cache::RunProfileMode runProfile = eco::run::cache::RunProfileMode::Off;
    uint8_t runProfileUse = 0;             ///< The techniques of mode `On`, as `kRunProfileLB` and its neighbours.
    /// For test hosts: every record in the run's own section of the profile is taken as a prediction that its unit
    /// becomes hot, up to `kProfilePredictMax` of them.
    bool runProfileTrust = false;
    /// How running loops move to tier-1 code. It has an effect only in a run that tiers from base level 0. The default
    /// is `Off`, but eco-run takes the mode from `resolveProductTierSwap`, which is `Lazy` unless
    /// `ECO_RUN_TIER_SWAP` is `off`.
    TierSwap tierSwap = TierSwap::Off;

    // Starting up, and the program cache
    /// For test hosts: the plain start-up. The names are checked on the loading thread, a cached module is read before
    /// the engine starts, and the engine lowers the parts of the data unit one after another. The objects are meant to
    /// be the same as otherwise.
    bool startupEager = false;
    /// For test hosts: the background check of the external names waits until the load joins it. Every other step has
    /// then finished or failed, which shows that the error of the check still comes first.
    bool externCheckHold = false;
    /// The program cache, or null for none. It is used only if `programKey` is set as well.
    ProgramCache *programCache = nullptr;
    /// Where the results for single fragments are kept, or null for nowhere. Used when a program is lowered in parts.
    PartCache *partCache = nullptr;
    /// Set by `loadProgram` around `partCache`. Callers leave it null.
    eco::PartStore *partStore = nullptr;
    /// Where to leave the scan of the program for the steps after the lowering, or null. Set by the loader itself.
    std::shared_ptr<symscan::ProgramScan> scan;
    /// Where to leave what the program cache keeps in place of the module if the program is lowered in parts, or null. Set
    /// by the loader itself.
    std::string *recipe = nullptr;
    /// Decides how the program is lowered in place of `ECO_RUN_LINK`. Set by the loader itself.
    std::optional<ProgramLinkMode> link;
    std::optional<ProgramKey> programKey;  ///< The key of the input that is loaded. The load does not check that it is.
    ProgramStoreHold programStoreHold = ProgramStoreHold::None;   ///< For test hosts.
    ModuleLoadHold moduleLoadHold = ModuleLoadHold::None;         ///< For test hosts.
    bool moduleLoadFailParse = false;      ///< For test hosts: a background load of the module takes its fallback.
    bool manifestVerifyKeys = false;       ///< For test hosts: object keys taken from the manifest are computed again.

    /// The number that a loop counts down from before it asks for its tier-1 entry, in the lazy modes of `tierSwap`. 0
    /// stands for the default of the mode, and a value above `kTierLoopRequestAfterMax` counts as that. For test hosts.
    uint64_t tierLoopRequestAfter = 0;
    /// The most global definitions that an object of the data unit holds on average when JITLink links. One object can
    /// hold more. If it is not set, `kJITLinkDataSliceGlobals` is used. 0, or any value with RuntimeDyld, which gets
    /// the data unit as one object, fails the load.
    std::optional<unsigned> dataSliceGlobals;
    /// Called for each object with code that the engine publishes, those published during the load included, in the
    /// order of the list. `PublishHook` has the rules for a hook.
    std::vector<PublishHook> publishHooks;
    /// For tests: called with the engine after it was created and before it starts, on the loading thread.
    std::function<void(LazyEngine &)> beforeStart;
};

/// A loaded program: the started engine, the program's entry points, and what the load decided.
///
/// `loadProgram` makes it. Destroying it stops the thread that stores the program, if there is one, and then destroys
/// the engine with all its code. The member functions need `engine`, which is null in a moved-from object. Do not
/// assign to an object that holds a program: its engine would be destroyed before the store that reads it.
struct LinkedProgram {
    std::unique_ptr<LazyEngine> engine;
    /// Runs the program's `main`. Like `initGlobals`, it is the fixed address of a stub, valid until `engine` is
    /// destroyed. Neither may be called before `stackMapsComplete` has returned true.
    int64_t (*entry)() = nullptr;
    void (*initGlobals)() = nullptr;       ///< Initialises the program's globals. Null if there is nothing to run.
    bool lazy = true;                      ///< Whether units are lowered on their first call; false in eager mode.
    unsigned compileThreads = 0;
    unsigned pinnedUnits = 0;              ///< Units lowered before `main` because they cannot wait for a call.
    SpeculatePolicy speculate = SpeculatePolicy::Off;   ///< As resolved, so never `Default`.
    unsigned speculativeThreads = 0;       ///< How many of the compile threads speculate.
    /// Whether the run tiers, as known when the load ended, and in `tierOff` why not. The engine's `tierPolicy` and
    /// `tierOff` also show a detector that failed to start at `markMainStarted`.
    TierPolicy tier = TierPolicy::Off;
    TierOff tierOff = TierOff::Default;
    /// How many tier-1 lowerings can run at once. It can be above 0 in a run whose tiering was turned off only when the
    /// engine started, so ask `tier` whether the run tiers.
    unsigned tierThreads = 0;

    /// The store that puts what this run computed into the program cache, or null without that cache.
    ///
    /// It reads the engine's module, plan and facts. It is declared after `engine` so that it is destroyed first.
    /// Nothing else may keep it beyond that.
    std::shared_ptr<ProgramStore> programStore;
    /// The object keys recorded by this run and by earlier ones, or null without a program cache.
    std::shared_ptr<ProgramManifest> manifest;
    /// The items that had not been handed to the cache when `finishForExit` was last called, the manifest not counted.
    unsigned programItemsNotStored = 0;

    /// Returns the engine's counts for the run so far.
    LazyTotals lazyTotals() const { return engine->totals(); }
    /// Returns whether the stack maps, by which the collector finds roots in compiled code, are in place for all the
    /// code linked so far, and prepares the calling thread to run that code.
    ///
    /// Call it on the thread that will run the program, before any of the program's code runs. If it returns false, the
    /// program must not be run. If the thread-local words are not where the compiled code expects them on this thread,
    /// it ends the process with status 125.
    bool stackMapsComplete() const { return engine->stackMapsComplete(); }
    /// Stops the background work, so that the process can exit. May be called more than once.
    ///
    /// It first stops the store, which blocks only while the module item is being written, and then the engine, as
    /// `LazyEngine::finishForExit` does. The code stays valid.
    void finishForExit() {
        if (programStore)
            programItemsNotStored = programStore->stopForExit();
        engine->finishForExit();
    }
};

/// A program after steps 1 to 4 of the file comment, ready to be given to `LazyEngine::create` together with an object
/// engine.
///
/// `module` lives in `context`, so it must be destroyed first. The order of the members makes the destructor do so, but
/// not an assignment to an object that holds a program.
struct PreparedLowering {
    std::unique_ptr<mlir::MLIRContext> context;
    mlir::OwningOpRef<mlir::ModuleOp> module;   ///< Frozen: it must not be changed.
    UnitPlan plan;
    ObjectLoweringOptions lowering;        ///< As `objectLoweringOptionsFor` gives them.
    std::shared_ptr<symscan::ProgramScan> scan; ///< Of the module.
    std::string recipe;                    ///< Not empty if the program was lowered in parts.
};

/// Prepares the program in `mlir` for an engine, which is steps 1 to 4 of the file comment, without the program cache.
///
/// `mlir` must not be null. The first call in a process also initialises LLVM. The times are recorded in
/// `options.stats`, if it is set. Returns a `LoweringError` that names the stage that failed. A program that defines no
/// `main` is refused, at stage `Plan`.
llvm::Expected<PreparedLowering> prepareLoweringModule(std::unique_ptr<llvm::MemoryBuffer> mlir,
                                                       const LoadOptions &options);

/// Creates the frozen module of the program in `mlir` in `context`, which is steps 1 to 3 of the file comment.
///
/// `mlir` must not be null. `context` must outlive the module. It must have eco's dialects loaded, with the extensions
/// that `registerRequiredDialects` registers, and must allow unregistered dialects. Of `options` only `closedWorld` is
/// used. The times are recorded in `stats` unless it is null, and `options.stats` is ignored. Returns a `LoweringError`
/// of stage `Parse` or `Pipeline`.
llvm::Expected<mlir::OwningOpRef<mlir::ModuleOp>>
parseAndPrepareSource(std::unique_ptr<llvm::MemoryBuffer> mlir, mlir::MLIRContext &context,
                      const LoadOptions &options, LoweringStats *stats);

/// Loads the program in `mlir`, as the file comment describes, and returns it with its engine started.
///
/// `mlir` must not be null and holds text, bytecode or a bundle. If `options` names a program cache, `mlir` must be the
/// input that `options.programKey` was computed from. Only one program can be loaded at a time: the load fails if the
/// process has another started engine.
///
/// Returns a `LoweringError` that names the stage that failed. A symbol that the check in step 5 finds missing is
/// reported in preference to a failure to create or start the lazy engine. An LLVM fatal error is not returned as an
/// error: what happens then is up to the handler that the host has installed.
llvm::Expected<LinkedProgram> loadProgram(std::unique_ptr<llvm::MemoryBuffer> mlir,
                                          const LoadOptions &options);

/// Returns how the objects of a run with `options` are to be lowered, for the engine and for the object cache's key.
///
/// The level is limited to 3 and the flavour is `Jit`. The cap on a unit's size comes from `ECO_JIT_UNIT_MAX_OPS`. The
/// data unit is cut into several objects only if the linker is JITLink. Thread-local words are read inline if
/// `decideHostTls` allows it.
///
/// Returns a string error, not a `LoweringError`, if `ECO_JIT_UNIT_MAX_OPS` or `options.dataSliceGlobals` has a value
/// that is not allowed, or if `selectJITLinker` refuses the linker. `ECO_JIT_LINKER` is read only if `options` names no
/// linker.
llvm::Expected<ObjectLoweringOptions> objectLoweringOptionsFor(const LoadOptions &options);

/// The facts about linking that decide whether an object made in one run can be linked in another. They are meant for
/// the object cache's engine key.
struct EngineKeyFacts {
    std::string linker = "rtdyld";             ///< The name that `jitLinkerName` gives, "rtdyld" or "jitlink".
    bool inlineTls = false;                    ///< Whether objects read the runtime's thread-local words inline.
    int64_t tlsBumpState = 0, tlsRootSp = 0;   ///< The words' `HostTlsOffsets`. 0 unless `inlineTls`.
};

/// Returns the facts about the engine that `loadProgram` makes from `options`.
///
/// They come from the functions that the load itself uses, `selectJITLinker` and `decideHostTls`, so the two agree as
/// long as `ECO_JIT_LINKER` does not change in between. Returns an error if the linker that `options` or that variable
/// names cannot be used.
llvm::Expected<EngineKeyFacts> engineKeyFacts(const LoadOptions &options);

/// Applies the engine flags in `flags`, which are separated by spaces, to `options`.
///
/// The flags are `-O0` to `-O3`, `--eager`, `--jit-threads=<n>` with n from 0 to 256, `--speculate=off|plan|refs` and
/// `--tier=off|on`. A later flag replaces an earlier one, except that nothing takes back `--eager`.
///
/// Returns false at the first flag that is unknown or has a bad value, with a message for the user in `error`. The
/// flags before it have then been applied. On success `error` is left alone.
bool applyLoadFlags(llvm::StringRef flags, LoadOptions &options, std::string &error);

/// Returns why this build cannot lower units on their first call: an empty string on Linux x86-64, where it can, and
/// "platform" elsewhere, where `loadProgram` lowers every unit before `main`. The string is a literal.
llvm::StringRef lazyUnsupportedReason();

} // namespace eco::jit

#endif // ECO_PROGRAM_LOADER_H
