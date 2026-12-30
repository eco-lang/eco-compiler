//===- EcoPipeline.h - Shared Eco lowering pipeline -----------------------===//
//
// The MLIR passes that lower a program from the Eco dialect to the LLVM dialect depend on one another's output, so they
// must run in one fixed order. This component is the one place where that order is written down for the native
// lowering. The JVM back end does not use it.
//
// The lowering is three nested pipelines, each a prefix of the next, so that a tool can stop early and still have run
// the same passes as a full lowering:
//
//   - `buildEcoToEcoPipeline` adds Stage 1, which checks Eco ops and rewrites them in place.
//   - `buildEcoToOptPipeline` adds Stage 2, which turns eligible Eco control flow into the `scf` dialect and expands
//     list, array and String templates, and then the M4 slot.
//   - `buildEcoToLLVMPipeline` adds Stage 2.5, which prepares for garbage collection, and Stage 3, which lowers to the
//     LLVM dialect and makes the plans that the backend (`EcoBackend.h`) reads.
//
// The M4 slot is the place, just before GC preparation, for optional optimisations of Eco ops. It is the last place
// where a pass may rely on `eco.cse_safe`, the attribute that marks a call as safe to merge or erase, because GC
// preparation strips it.
//
// Three rules explain most of the order:
//
//   - A pass that relies on `eco.cse_safe` runs no later than the M4 slot.
//   - A Stage 1 pass that adds calls to runtime or kernel functions, with their declarations, runs before
//     `UndefinedFunction`, which checks that the function named by each direct `eco.call` is defined or declared. A
//     pass that adds an `eco.call` of a kernel function runs before `EcoMarkGCLeafCalls`, which marks such calls when
//     the kernel function is declared unable to start a collection.
//   - No pass that changes function bodies runs after `EcoGcFreePropagation`, because a change could make false the
//     stamps it writes, which say that a function cannot reach a collection.
//
// Whether some passes are added depends on the build, on `EcoPipelineOptions` or on environment variables, as each
// builder's comment says. A pass that is added may still be turned off by an environment variable that it reads itself.
// What a pass does is described at its factory function in `Passes.h`.
//
//===----------------------------------------------------------------------===//

#ifndef ECO_PIPELINE_H
#define ECO_PIPELINE_H

#include <string>
#include <memory>
#include <vector>

#include "llvm/Support/LogicalResult.h"

namespace mlir {
class PassManager;
class MLIRContext;
class DialectRegistry;
class ModuleOp;
} // namespace mlir

namespace eco::symscan {
struct ProgramScan;
}

namespace eco {

//===----------------------------------------------------------------------===//
// Pipeline Construction
//===----------------------------------------------------------------------===//

/// Adds to `registry` the extensions of the `func` dialect and the inliner interface of the LLVM dialect. It registers
/// no dialects: `loadRequiredDialects` loads those.
void registerRequiredDialects(mlir::DialectRegistry &registry);

/// Loads into `context` the dialects used by the lowering and its input: eco, func, cf, arith, scf and llvm.
void loadRequiredDialects(mlir::MLIRContext &context);

/// Which of the memory passes to add (see `Passes.h`), and whether they report what they did.
///
/// They look at a whole program and need its `main` in the module. So they are for the ahead-of-time lowering of an
/// executable, and are off by default, also in `closedWorldPipelineOptions`. A part of a program never gets them.
struct MemoryPasses {
    bool lists = false;    ///< `EcoListFusion`, and the short form of `eco.list.foldr`.
    bool tokens = false;   ///< `EcoOwnerTokens`.
    bool stack = false;    ///< `EcoStackObjects` and its lowering.
    bool scopes = false;   ///< `EcoScopes`.
    bool report = false;

    /// Returns the choice for an executable: all four, unless the environment variable `ECO_MEMORY_PASSES` is set. It is
    /// then `0` for none, or a comma-separated list of the members' names. An unknown name is ignored, with a warning on
    /// stderr. `report` is whether `ECO_MEMORY_REPORT` is `1`.
    static MemoryPasses forExecutable();
};

/// The settings of a lowering, passed to the pipeline builders.
///
/// The defaults describe open-world output, such as a shared library, whose symbols may be used from outside. For an
/// executable or a JIT program, start from `closedWorldPipelineOptions`. `buildEcoToEcoPipeline` and
/// `buildEcoToOptPipeline` read only `typeDescsTable` and `memory`.
struct EcoPipelineOptions {
    /// Whether the output is closed-world: an executable, a JIT program, or an object whose users refer only to
    /// `capRoots`. The capacity-hoisting plan (see `createEcoCapHoistPlanPass`) records the value. It must equal
    /// `EcoBackendJob::capClosedWorld`, because the backend fails with an error on a plan made with the other value.
    bool capClosedWorld = false;
    /// The symbols that code outside the module may refer to when the output is closed-world. The list is not used when
    /// `capClosedWorld` and `reachability` are both false. The names are those in the MLIR module, so the program's
    /// entry point is `main` here, even if it is renamed after the lowering.
    std::vector<std::string> capRoots;
    /// Whether to add `EcoReachability`, with `capRoots` as its roots. The pass erases unreachable symbols and
    /// gives internal linkage to the external definitions it keeps, other than the roots. See
    /// `createEcoReachabilityPass` for what counts as reachable. Set this only if nothing outside the module refers to
    /// a symbol that is not in `capRoots`, which is not checked. The pass is not added when `capRoots` is empty or when
    /// the environment variable `ECO_REACH_MLIR` is exactly `0`.
    bool reachability = false;
    /// Whether to turn type descriptors (`eco.type_desc`) into one `eco.type_table` before anything else, so that type
    /// ids are fixed at compile time. If false, each descriptor becomes a global of its own, code refers to it by
    /// symbol, and ids are assigned when the program starts. The table form is a fallback for diagnosis.
    ///
    /// The default is read from the environment each time an options object is made, `{}` arguments included.
    bool typeDescsTable = typeDescsTableDefault();

    /// Returns whether the environment variable `ECO_TYPE_DESCS` selects the table form: true for `table`, and false
    /// for `native`, an empty value or no value. Any other value gives false, with a warning on stderr the first time.
    static bool typeDescsTableDefault();

    /// The memory passes to add. `buildEcoToOptPipeline` adds only those of `lists` and `tokens`.
    MemoryPasses memory;

    /// Where the passes over the whole program keep what they read of its functions, for each other and for the caller.
    /// If null, they share it only among themselves. A caller's object must not have been made, or be of the module as it is
    /// when those passes start.
    std::shared_ptr<symscan::ProgramScan> scan;
};

/// Adds Stage 1 to `pm`. Here and in the two builders below, `pm` must be anchored on `builtin.module`, as
/// `PassManager(module->getName())` is.
///
/// The passes are, in order:
///
/// - `EcoTypeDescsToTable`, only with `opts.typeDescsTable`;
/// - `EcoDensifyTypeIds`, which turns stable type keys into indices of the type table;
/// - `RCElimination`, which fails on any reference-counting op;
/// - `CheckEcoClosureCaptures`, only in `ECO_LOWERING_VALIDATION` builds;
/// - `EcoPAPSimplify`, which removes closures built only to be applied;
/// - a verification of the whole module, only in `ECO_HEAP_VALIDATE` builds or when the environment variable
///   `ECO_VERIFY_AFTER_PAPSIMPLIFY` is set to a non-empty value that does not start with `0`;
/// - `EcoCompareCaseRewrite`, which turns a `compare` followed by a case on its `Order` into direct comparisons;
/// - `EcoUnconsFusion`, which avoids building the `Maybe` and tuple of a `String.uncons`;
/// - `UndefinedFunction`, which fails on a direct `eco.call` of a function that is neither defined nor declared.
void buildEcoToEcoPipeline(mlir::PassManager &pm,
                           const EcoPipelineOptions &opts = {});

/// Adds to `pm` what `buildEcoToEcoPipeline` adds, then Stage 2 and the M4 slot, stopping just before GC preparation.
///
/// Stage 2 is `JoinpointNormalization`, `EcoControlFlowToSCF`, `EcoListTemplate`, `EcoListFusion` and
/// `EcoOwnerTokens` as `opts.memory` says, `EcoEarlyGcFreeCensus` (a measurement
/// that does nothing unless `ECO_GCFREE_CENSUS` asks for it) and `EcoSpanTemplate`.
///
/// The M4 slot is `EcoFoldProject`, unless the environment variable `ECO_MLIR_FOLD` is exactly `0`, and then MLIR's CSE
/// on each `func.func`, only when `ECO_MLIR_CSE` is set to a non-empty value other than `0`.
///
/// Of the three pipelines, this is the one to stop at to see what the folds did: they have run, and the Eco `construct`
/// and `project` ops they work on have not been lowered yet.
void buildEcoToOptPipeline(mlir::PassManager &pm,
                           const EcoPipelineOptions &opts = {});

/// Adds to `pm` the full lowering from Eco to the LLVM dialect: what `buildEcoToOptPipeline` adds, then Stage 2.5 and
/// Stage 3.
///
/// As `opts.memory` says, `EcoScopes` runs before the M4 slot, `EcoStackObjects` after it, and `EcoStackObjectsLower`
/// right after `EcoToLLVM`.
///
/// Stage 2.5 is `EcoMarkGCLeafCalls`, `EcoGCPrepare` (which strips `eco.cse_safe`) and, only in
/// `ECO_LOWERING_VALIDATION` builds, `EcoGCLivenessAudit`.
///
/// Stage 3 is, in order:
///
/// - `SpanToLLVM`, `EcoToLLVM` and `EcoListCursor`;
/// - `EcoBoxedStoreVerify`, only in `ECO_LOWERING_VALIDATION` builds;
/// - `EcoTailConversions`;
/// - `EcoReachability`, as `EcoPipelineOptions::reachability` describes. It runs before the two passes below, so that
///   they do not see the functions it erases;
/// - `EcoCapHoistPlan`, which plans where one check for free nursery space can serve several allocations;
/// - `EcoGcFreePropagation`, which stamps the functions that cannot reach a collection, and reads that plan;
/// - `EcoEarlyGcFreeCensusReport`, which, if the census of Stage 2 ran, prints how its verdicts compare with those
///   stamps.
void buildEcoToLLVMPipeline(mlir::PassManager &pm,
                            const EcoPipelineOptions &opts = {});

struct PartProducts;

/// The three stretches of `buildEcoToLLVMPipeline`, for lowering the parts of a program one by one. The first two are run on
/// each part and the third once on the program, after the lowered parts have been spliced and linked (`linkProgramParts`).
///
/// This is the first stretch: Stage 1 and Stage 2, up to and including `EcoSpanTemplate`. `part` says
/// whether the module is one part of a program, and `listChunks`, for such a part, whether a function of the program carries
/// `eco.list_chunks`. For a whole program `EcoEarlyGcFreeCensus` is added too.
void buildPartEarlyPipeline(mlir::PassManager &pm, const EcoPipelineOptions &opts, bool part, bool listChunks);

/// Adds the second stretch: the M4 slot, Stage 2.5, and Stage 3 up to and including `EcoTailConversions`. `part` goes to
/// `EcoToLLVM` and must outlive `pm`. It is null for a whole program. `memory` says whether to add `EcoStackObjects`; for a
/// part it must not.
void buildPartLatePipeline(mlir::PassManager &pm, PartProducts *part, const MemoryPasses &memory = {});

/// Adds the third stretch: `EcoReachability`, `EcoCapHoistPlan`, `EcoGcFreePropagation` and the census report.
void buildProgramPipeline(mlir::PassManager &pm, const EcoPipelineOptions &opts);

/// Selects how type descriptors are lowered, for the command-line option `--type-descs=<mode>`, by setting
/// `ECO_TYPE_DESCS` in this process's environment. `mode` is `table` or `native`.
///
/// For those two values it returns true, without checking that the variable could be set. An empty `mode` changes
/// nothing and returns true. Any other value changes nothing and returns false.
///
/// The setting reaches every `EcoPipelineOptions` made afterwards, and child processes that inherit the environment.
/// Objects made earlier keep their value. Call it before starting threads, since other threads may be reading the
/// environment.
bool applyTypeDescsFlag(const std::string &mode);

class LoweringStats;

/// Returns the options for a program in which nothing outside the module refers to its symbols except `main` and
/// `__eco_init_globals`, such as an executable or a JIT program. `capClosedWorld` and `reachability` are on, and those
/// two symbols are the roots.
EcoPipelineOptions closedWorldPipelineOptions();

/// Lowers `module` in place with the passes of `buildEcoToLLVMPipeline`, and returns failure if a pass fails, which can
/// leave the module partly lowered.
///
/// `module` should already have been verified: the verifier runs after each pass only in `ECO_LOWERING_VALIDATION`
/// builds. If `stats` is not null, the time of each pass is recorded in it. It is not used after the call.
///
/// `applyCLOptions` applies MLIR's pass-manager command-line options, and failing to apply them is a failure too. Set
/// it only in a program that has registered those options with `mlir::registerPassManagerCLOptions`.
llvm::LogicalResult runEcoToLLVMPipeline(mlir::ModuleOp module,
                                         const EcoPipelineOptions &opts,
                                         LoweringStats *stats,
                                         bool applyCLOptions = false);

} // namespace eco

#endif // ECO_PIPELINE_H
