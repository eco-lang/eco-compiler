//===- EcoSplit.h - Partition in MLIR, translate and lower in parallel ----===//
//
// Translating a large program's final LLVM-dialect MLIR module into one
// `llvm::Module` is serial, so this component splits the module while it is
// still MLIR and translates and lowers the pieces in parallel (CGEN_083).
//
// A *partition* is a self-contained module made from part of the source
// module. Every defined symbol has exactly one *owner*, the partition that
// holds its definition. Functions are assigned by longest-processing-time
// scheduling on their MLIR operation counts: largest first, each to the
// partition with the least work so far, ties broken by name, so the result is
// deterministic. A global goes with the first function, or global already
// placed, in module order that references it; anything else defined goes to
// partition 0. Partition 0 also holds the module's non-symbol top-level
// operations and declares what they name. Within a partition, every symbol it
// does not own but names, other than an import copy (below), becomes a
// *declaration*: a function or global with external linkage, default
// visibility and no body or initializer, but otherwise with all of the
// definition's attributes. An *import copy*, as `EcoBackend.h` defines it, is
// an `available_externally` clone of a `$cap` function owned elsewhere, made
// so the backend's `$cap` inline prepass can inline it. Import copies are
// made only at an optimization level above `None` and when
// `ECO_CAP_INLINE_MAX_INSTS` is not 0 (default 64), and they cover every
// `$cap` reachable from the partition's own definitions through direct calls,
// because inlining is recursive.
//
// A *leaf import copy* (plan 08, option P) is an `available_externally` clone
// of a function owned elsewhere that is stamped `gc-leaf-function`, is not a
// `$cap`, and has at most K MLIR operations, where K comes from
// `ECO_SPLIT_IMPORT_LEAF_MAX_OPS` (default 128; 0 turns them off). They are
// made only under parallel-opt `cgu`, for every such function reachable
// through direct calls from the partition's own definitions or copies. Unlike
// `$cap` copies they survive the prepass and RS4GC, which gives them no
// statepoint, so the -O2 inliner can inline them; the rest are discarded and
// never emitted. Under `cgu` the backend also keeps a `$cap` import copy
// stamped `gc-leaf-function` the same way, unless
// `ECO_SPLIT_KEEP_LEAF_CAP_COPIES` is `0`.
//
// A *solo callee* is a GC-free function other than `main` with exactly one
// direct call site in the module, no address taken and no reference from a
// non-symbol operation. In the whole module LLVM would inline it at almost
// any size, as the last use of a local function; in a partition it is often
// exported, which loses that bonus. So under `cgu` every definition of a solo
// callee, owned or copied, carries `function-inline-threshold`, 15225 by
// default (LLVM's 225 plus its 15,000 bonus), from
// `ECO_SPLIT_SOLO_INLINE_THRESHOLD`; 0 turns the stamp off.
//
// The backend's capacity-check hoisting reads the `eco-cap-*` function
// attributes of callees, and a declaration or import copy missing one of its
// owner's, such as `eco-cap-covered`, could corrupt the heap. So the split
// fails if any of them differs from the owner's (the fact check; the
// environment variable `ECO_SPLIT_FAULT_DROP_COVERED` removes
// `eco-cap-covered` from the copies and declarations of the symbol it names,
// or of all with `*`, so that tests can see the check fire).
//
// Each partition is then translated on its own thread into its own
// `llvm::LLVMContext` and lowered by `runEcoBackend` as a partition worker,
// with its own target machine. When this path is not taken, `runEcoBackend`
// lowers the whole module and may split it later with `llvm::SplitModule`.
// The split runs at every optimization level, -O0 included (CGEN_083); at
// -O0 there are no import copies and no solo stamps.
//
// The split is built in two layers. `buildSplitFacts` computes the
// whole-module facts once (the symbol graph, costs, solo callees, import
// candidates). On top of them, `lowerMlirSplit` assigns owners and MOVES
// each owned definition into its partition, while `cloneUnitModule` builds
// one module for any set of functions, CLONING them and leaving the source
// unchanged: the lazy JIT's units (plans/eco-run-jit-05-lazy-engine.md,
// CGEN_106), built from one frozen module by several threads at once.
//
//===----------------------------------------------------------------------===//
#ifndef ECO_SPLIT_H
#define ECO_SPLIT_H

#include "EcoBackend.h"
#include "Passes/EcoSymbolGraph.h"

#include "mlir/IR/BuiltinOps.h"
#include "mlir/IR/OwningOpRef.h"
#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/STLFunctionalExtras.h"
#include "llvm/ADT/StringRef.h"
#include "llvm/Support/Error.h"

#include <atomic>
#include <cstdint>
#include <memory>
#include <vector>

namespace eco {

// Returns how many partitions `lowerMlirSplit` should make of `module` for
// `job`, where 1 means that the module should not be split in MLIR.
//
// The result is 1 when the environment variable `ECO_MLIR_SPLIT` is `0`, when
// `job` is not an `EmitObjectFile` job, asks for `rs4gcAfterOpt`, or is above
// `None` with a `parallelOpt` other than `Cgu` or `Dev` (at `None` the split
// runs whatever the tier, since PR 43), or when the module's MLIRContext has
// multithreading disabled. Otherwise it is what
// `choosePartitionCountForCount` gives for the module's defined functions,
// `job.splitCodegen` and `job.splitEligible`.
unsigned mlirSplitPartitionCount(mlir::ModuleOp module,
                                 const EcoBackendJob &job);

// Splits `module` into `numPartitions` partitions and lowers each to an
// object file on its own thread, as `runEcoBackend` would lower the whole
// module for `base`. A function named `main` is renamed `eco_main` in the
// objects; the caller must not rename it beforehand.
//
// `numPartitions` must be at least 1, normally the count from
// `mlirSplitPartitionCount`. Partition 0 is written to `base.objectFilePath`
// and the others to new temporary files. On success, if `result` is not null,
// its `objectFiles` lists all of them, partition 0 first, and its
// `ownedTempFiles` the temporary ones, which the caller must delete.
//
// Once the partitions are built, the operations in `module`'s body are erased
// on another thread, which is joined before the call returns. The caller must
// not use the module's contents after the call, even on failure; only when
// building the partitions fails is the module left as it was. Its
// MLIRContext is shared by the partitions and must outlive the call.
//
// Returns an error if a declaration or import copy does not carry its
// owner's `eco-cap-*` attributes, if a temporary file cannot be created, if
// translating, finishing reachability, creating the target machine or
// `runEcoBackend` fails for a partition (the error of the lowest-numbered
// failing partition is returned), if a partition kept an import copy whose
// owner's prepass deleted the body, which would leave an undefined reference
// at link time, or if `joinPartitionGcLeafReports` fails. On any
// error after the partitions are built, the temporary files are removed;
// `base.objectFilePath` is not.
llvm::Error lowerMlirSplit(mlir::ModuleOp module, const EcoBackendJob &base,
                           unsigned numPartitions, EcoBackendResult *result);

/**
 * The whole-module facts of a split: symbol graph, op costs, solo callees,
 * import candidates, the `$cap` and leaf import rules. Built once by
 * `buildSplitFacts`; read-only afterwards; shared by threads. It holds
 * pointers into its module, which must not change while it is used.
 */
struct SplitFacts;

} // namespace eco

// `SplitFacts` is complete only in EcoSplit.cpp, which defines its deleter, so
// a `std::unique_ptr<SplitFacts>` can be destroyed anywhere.
template <> struct std::default_delete<eco::SplitFacts> {
    void operator()(eco::SplitFacts *facts) const;
};

namespace eco {

/**
 * The import settings `buildSplitFacts` takes, as a partition worker at one
 * optimization level uses them.
 */
struct SplitFactsParams {
    bool imports = false;          // `$cap` import copies
    unsigned leafMaxOps = 0;       // leaf import copies of at most this many ops; 0 none
    unsigned soloThreshold = 0;    // solo-callee inline threshold; 0 none
};

// Returns the settings `lowerMlirSplit` uses at `optLevel` (0..3) under the
// drivers' default tier `cgu`: no imports and no solo stamps at 0; otherwise
// `$cap` imports (unless `ECO_CAP_INLINE_MAX_INSTS` is 0), leaf imports
// (`ECO_SPLIT_IMPORT_LEAF_MAX_OPS`) and solo stamps
// (`ECO_SPLIT_SOLO_INLINE_THRESHOLD`).
SplitFactsParams splitFactsParamsForLevel(unsigned optLevel);

// Prepares a module for unit extraction as `lowerMlirSplit` prepares it:
// registers the LLVM translations (including the compact-call one) on its
// context and replaces plain calls to declared functions with compact calls.
// Always compacts (`ECO_SPLIT_COMPACT_CALLS` is not read). After this the
// module must not change while units are cloned from it.
void prepareSplitSource(mlir::ModuleOp module);

// Computes the split facts of `module` (see `SplitFacts`): `$cap` import
// copies only when `imports` is set, leaf import copies of at most
// `leafMaxOps` ops only when it is above 0, and solo-callee stamps with
// `soloThreshold` only when it is above 0. Reads `module` without changing it.
//
// `cancel`, when given, is read once per top-level function walked and
// between the phases of the build: once it is set the call returns
// `LoweringCancelled` and no facts. With `serial` the whole build runs on the
// calling thread and schedules nothing on the context's thread pool (the
// facts are the same either way); otherwise it fans out over the pool when
// the context has multithreading on.
llvm::Expected<std::unique_ptr<SplitFacts>> buildSplitFacts(
    mlir::ModuleOp module, bool imports, unsigned leafMaxOps,
    unsigned soloThreshold, const std::atomic<bool> *cancel = nullptr,
    bool serial = false);

// Returns the graph node index of each name in `names`, or UINT32_MAX for a
// name that is not a top-level symbol of the facts' module.
std::vector<uint32_t> splitFactsNodes(const SplitFacts &facts,
                                      llvm::ArrayRef<llvm::StringRef> names);

// For each unit, given its members' MLIR names, returns the ascending ids of
// the other units whose functions the members call or take the address of,
// plus the units of functions named by the initialiser of any global the
// members reference, transitively through globals named by such
// initialisers (the unit log's `refs`, plans/eco-run-jit-05-lazy-engine.md
// Design 18). `unitOf` gives a function's unit, or UINT32_MAX. Once `cancel`
// is set it stops before the next unit (the units not reached stay empty).
// Only edges with at least one kind in `edgeKinds` (`symgraph::EdgeKind`
// bits) are followed, from the members and from the globals reached; a
// reference to a global is always an `Address` edge, so without `Address` no
// global is entered.
std::vector<std::vector<uint32_t>> referencedUnits(
    const SplitFacts &facts, llvm::ArrayRef<std::vector<llvm::StringRef>> members,
    llvm::function_ref<uint32_t(llvm::StringRef)> unitOf,
    const std::atomic<bool> *cancel = nullptr, uint8_t edgeKinds = symgraph::AllEdgeKinds);

/**
 * What `cloneUnitModule` builds.
 */
struct UnitModuleSpec {
    llvm::ArrayRef<uint32_t> owned;   // graph node indices of the unit's functions
    bool withGlobals = false;         // the data unit: every global definition, no function
    bool hiddenProgramDecls = false;  // lazy units: program symbols declared hidden
};

// Builds one module holding `spec.owned` (cloned, never moved), their import
// copies and the declarations they need, as `lowerMlirSplit` builds a
// partition: the owned functions keep their linkage and get the solo stamp,
// import copies are `available_externally` and fact-checked, everything else
// they name is declared (hidden for symbols the source defines when
// `spec.hiddenProgramDecls`, default otherwise), the module flags are copied.
// With `spec.withGlobals` it also holds every global definition with its
// initializer and the source's non-symbol operations (the data unit).
// The members keep the source's order. Fills `info.exports` with every owned
// function and empties `info.exportsLate`. Reads `module` and `facts` only,
// so several threads may call it at once. Returns an error if `facts` are of
// another module, a node is not a defined function, or the fact check fails.
llvm::Expected<mlir::OwningOpRef<mlir::ModuleOp>> cloneUnitModule(
    mlir::ModuleOp module, const SplitFacts &facts, const UnitModuleSpec &spec,
    PartitionWorkerInfo &info);

} // namespace eco

#endif // ECO_SPLIT_H
