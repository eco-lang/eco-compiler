//===- EcoSplit.h - Partition in MLIR, translate and lower in parallel ----===//
//
// Translating a large program from one MLIR module into one `llvm::Module` is serial work. This
// component cuts the program up while it is still a single module of MLIR's LLVM dialect, so that
// translation, and everything after it, can run on several threads or for a piece at a time.
//
// There are two kinds of piece. A *partition* is a part of the program compiled ahead of time:
// `lowerMlirSplit` cuts a module into partitions and lowers each to an object file. A *unit* is a
// part that a JIT lowers by itself: `cloneUnitModule` builds the module of a unit for a chosen set
// of functions, and `cloneDataSliceModule` builds a module that holds a share of the program's
// global data. The main difference is what happens to the source. A partition takes its definitions
// out of the source module, which is of no use afterwards. A unit gets clones, and the source stays
// as it was, so many units can be built from one module.
//
// Both rest on facts about the whole program, such as who calls whom and how big each function is.
// `SplitFacts` holds them. They are computed for one choice of settings, and can be stored as bytes
// and read back.
//
// A piece is a module of its own, so it must say something about every symbol it names. Three cases
// arise.
//
// - An *owned* symbol has its definition here. In a split into partitions, each function and
//   global the source defines has exactly one *owner*, the partition that holds its definition.
//
// - An *import copy*, as `EcoBackend.h` defines it, is an `available_externally` clone of a
//   function owned elsewhere, present so that it can be inlined.
//
// - Anything else is a *declaration*: a function or global with external linkage and no body or
//   initial value, but with the definition's other attributes. In a partition its visibility is
//   default. In a unit of a JIT (`UnitModuleSpec::hiddenProgramDecls`) a symbol that the source
//   defines is declared hidden, and an array is declared with length 0, so that the unit does not
//   change when the array grows.
//
// Owners are chosen by longest-processing-time scheduling. The *cost* of a function is the number
// of operations nested in it plus 2. Each function counts at its cost, except that one costing more
// than a tenth of the average partition counts as at least a whole average partition, unless
// `ECO_SPLIT_SOLO_BIG` is `0`. Functions are taken in order of falling count, ties broken by name,
// and each goes to the partition with the lowest total count so far, so the result is
// deterministic. A global goes to the owner of the first function, or already placed global, in
// module order that refers to it, and to partition 0 if there is none. Type descriptor globals,
// their root array and its count always go to partition 0, because otherwise they would move
// between partitions as code is edited. Partition 0 also holds the module's top-level operations
// that are not symbols, and declares what they name. The module flags are the exception: every
// piece has them.
//
// Two kinds of function are worth importing. Both are followed through direct calls, from the
// functions a piece owns and from the copies themselves, because inlining is recursive.
//
// - A `$cap` function is the fast entry point of a closure. The backend inlines small ones in a
//   prepass, so they are copied above optimization level `None`, unless `ECO_CAP_INLINE_MAX_INSTS`
//   (64 by default) is 0. One estimated to have more instructions than that limit is taken to be
//   too big for the prepass, so this rule does not copy it, unless `ECO_SPLIT_SKIP_BIG_CAP` is `0`.
//
// - A *leaf import copy* is of a function that is stamped `gc-leaf-function`, is not a `$cap`,
//   and costs at most `ECO_SPLIT_IMPORT_LEAF_MAX_OPS` (128 by default; 0 turns these copies off).
//   RS4GC gives such a copy no statepoint, so it can stay for LLVM's ordinary inliner. In
//   partitions these copies are made only above `None` and under `ParallelOpt::Cgu`. The backend
//   also keeps a `$cap` copy with that stamp for the inliner under `Cgu`, unless
//   `ECO_SPLIT_KEEP_LEAF_CAP_COPIES` is `0`.
//
// A *solo callee* is a defined function stamped `gc-leaf-function`, other than `main`, to which the
// symbol graph (`EcoSymbolGraph.h`) has references of the kind `Call` only, all from one other
// function, where exactly one `llvm.call` names it as its callee. LLVM inlines a local function at
// almost any size where the call is its last use. A piece often has to export a solo callee, which
// loses that bonus. So its definitions and copies carry the attribute `function-inline-threshold`,
// with the value of `ECO_SPLIT_SOLO_INLINE_THRESHOLD`: 15225 by default, which is 225 plus 15000,
// meant as LLVM's default threshold plus that bonus. At 0 there is no attribute. In partitions this
// too is done only above `None` and under `Cgu`.
//
// The backend's hoisting of capacity checks reads the `eco-cap-*` attributes of a callee, which say
// how much nursery space it needs and whether it relies on its caller to have checked for it. They
// are unrelated to `$cap`. A declaration or copy that lost one of them, such as `eco-cap-covered`,
// could lead to a missing check and a corrupted heap. So building a piece fails if those attributes
// of a copy or a function declaration differ from the owner's. This is the *fact check*. For tests
// of the check, the environment variable `ECO_SPLIT_FAULT_DROP_COVERED` removes `eco-cap-covered`
// from the copies and declarations of the function it names, or of all with `*`.
//
// A module that is not split here is lowered whole by `runEcoBackend`, which may split it later as
// LLVM IR.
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

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <memory>
#include <vector>

namespace eco::symscan {
struct ProgramScan;
}

namespace eco {

/// Returns how many partitions `lowerMlirSplit` should make of `module` for `job`, where 1 means
/// that the module should not be split in MLIR.
///
/// The result is 1 when the environment variable `ECO_MLIR_SPLIT` is `0`, when `job` is not an
/// `EmitObjectFile` job or sets `rs4gcAfterOpt`, when its `optLevel` is above `None` and its
/// `parallelOpt` is neither `Cgu` nor `Dev`, or when multithreading is disabled in the module's
/// MLIRContext. Otherwise it is what `choosePartitionCountForCount` gives for the number of
/// functions that `module` defines, `job.splitCodegen` and `job.splitEligible`. At `None`,
/// `parallelOpt` has no effect on the result.
unsigned mlirSplitPartitionCount(mlir::ModuleOp module,
                                 const EcoBackendJob &job);

/// Splits `module` into `numPartitions` partitions and lowers each to an object file on a thread of
/// its own, as `runEcoBackend` would for `base`. Each thread translates its partition in an
/// `llvm::LLVMContext` of its own. Returns when all of them are done.
///
/// `numPartitions` must be at least 1; `mlirSplitPartitionCount` gives a suitable count. `base`
/// supplies the settings. Its `kind` must be `EmitObjectFile`, its `objectFilePath` must be set,
/// and its `objectBuffer` and `lazyUnit` must be null. Its target machine, partition and split
/// fields are replaced for each partition. At most `ECO_SPLIT_MAX_WORKERS` partitions are lowered
/// at once, by default one per core, and 0 removes the limit. The program's `main` must still have
/// that name in `module`. It becomes `eco_main` in the objects.
///
/// Partition 0 is written to `base.objectFilePath` and the others to new temporary files. On
/// success, if `result` is not null, its `objectFiles` lists all of them, partition 0 first, and
/// its `ownedTempFiles` lists the temporary ones, which the caller must delete. On failure `result`
/// is not written and the temporary files are removed, but whatever was written to
/// `base.objectFilePath` is left.
///
/// The contents of `module` must not be used after the call, whether it succeeds or fails:
/// definitions are moved out of it, and a failure does not put them back. The threads share the
/// MLIRContext, so multithreading must be enabled on it, and it must outlive the call.
///
/// Returns an error if the fact check fails, if a temporary file cannot be created, or if a
/// partition cannot be translated or lowered, in which case it is a string error with the message
/// of the lowest-numbered partition that failed. It also returns an error if the owner's prepass
/// deleted a `$cap` function and another partition's prepass marked its copy for inlining but left
/// it in place, which could be an undefined reference at link time, and if
/// `joinPartitionGcLeafReports` does.
llvm::Error lowerMlirSplit(mlir::ModuleOp module, const EcoBackendJob &base,
                           unsigned numPartitions, EcoBackendResult *result);

/// The facts about a whole module that splitting it needs: its symbol graph, the cost of each
/// function, the solo callees, and which functions may be imported, all as the file comment
/// describes.
///
/// `buildSplitFacts` computes them, and `encodeSplitFacts` and `decodeSplitFacts` store and restore
/// them. Facts are *bound* when they refer to a module. Bound facts point to the module's
/// operations, so they must not be used once the module has changed or been destroyed. Facts
/// decoded without a module are *unbound* until `bindSplitFacts`, and only the functions that say
/// so accept them. All facts keep names interned in an MLIRContext, which must outlive them.
///
/// A symbol is identified by its *node index*, its position in the symbol graph, which lists the
/// module's top-level symbols in module order.
///
/// The functions below only read facts, apart from `bindSplitFacts`, so several threads may share
/// them, provided that multithreading is enabled on the MLIRContext. Some of the functions create
/// attributes in it, even to look up a name.
struct SplitFacts;

} // namespace eco

/// The deleter of `std::unique_ptr<eco::SplitFacts>`. `SplitFacts` is complete only in
/// EcoSplit.cpp, where this is defined, so that such a pointer can be destroyed in any file.
template <> struct std::default_delete<eco::SplitFacts> {
    /// Destroys `*facts` and frees it.
    void operator()(eco::SplitFacts *facts) const;
};

namespace eco {

/// The settings that `buildSplitFacts` takes, which decide what a piece imports and stamps.
struct SplitFactsParams {
    bool imports = false; ///< Whether `$cap` functions get import copies.
    unsigned leafMaxOps = 0; ///< The highest cost of a leaf import copy; 0 for none.
    unsigned soloThreshold = 0; ///< The inline threshold stamped on solo callees; 0 for no stamp.
};

/// Returns the settings that `lowerMlirSplit` uses at optimization level `optLevel` (0 to 3) under
/// `ParallelOpt::Cgu`. At 0 nothing is imported or stamped. Above it, the settings are those of the
/// environment variables `ECO_CAP_INLINE_MAX_INSTS` (0 turns `imports` off),
/// `ECO_SPLIT_IMPORT_LEAF_MAX_OPS` and `ECO_SPLIT_SOLO_INLINE_THRESHOLD`, or their defaults. The
/// last two are read once per process.
SplitFactsParams splitFactsParamsForLevel(unsigned optLevel);

/// Prepares `module` as the source of units: registers the LLVM translations on its context, as
/// `registerSplitTranslations` does, and replaces plain calls to functions it only declares with a
/// smaller operation, `eco.mcall`, which translates to the same call.
///
/// The calls are replaced whatever `ECO_SPLIT_COMPACT_CALLS` says; only `lowerMlirSplit` reads that
/// variable. After this the module must not change while units are cloned from it.
///
/// `scan`, which may be null, is the scan of the module. It is needed if the bodies of some functions have not been read.
void prepareSplitSource(mlir::ModuleOp module, const symscan::ProgramScan *scan = nullptr);

/// Registers on `ctx` the translations to LLVM IR that a piece needs, including that of
/// `eco.mcall`. This is all the preparation needed by a module that was stored after
/// `prepareSplitSource` and loaded again.
void registerSplitTranslations(mlir::MLIRContext &ctx);

/// Returns `facts` as bytes for `decodeSplitFacts`: the settings, the symbol graph, the facts about
/// each function, whether the program may build chunked lists, and the number of top-level
/// operations that are not symbols. Equal facts give equal bytes. `facts` must be bound, because
/// unbound facts would be written with 0 such operations.
std::string encodeSplitFacts(const SplitFacts &facts);

/// Decodes bytes that `encodeSplitFacts` wrote, and binds the facts to `module`, which must be the
/// module they were computed from or an equal copy, such as one loaded from its bytecode.
///
/// Returns an error under the conditions that `decodeSplitFactsUnbound` and `bindSplitFacts` give.
/// `bytes` is not kept.
llvm::Expected<std::unique_ptr<SplitFacts>> decodeSplitFacts(mlir::ModuleOp module,
                                                             llvm::StringRef bytes,
                                                             const symscan::ProgramScan *scan = nullptr);

/// Decodes bytes that `encodeSplitFacts` wrote without needing the module, for a module that is
/// still being loaded. The facts are unbound, with their names interned in `ctx`.
///
/// Until `bindSplitFacts` binds them, they serve only `referencedUnits`, `splitFactsNodes`,
/// `splitFactsCallees`, `splitFactsGlobalDefinitions`, `dataSliceExportedNames`,
/// `forEachSplitFactsGlobal` and `splitFactsBound`.
///
/// Returns an error if the bytes are cut short, malformed or followed by others, if an index, a
/// flag or a set of edge kinds is out of range, if a name occurs twice, or if the array sizes or
/// the list of defined functions do not fit the nodes. Not every contradiction is noticed: a cost,
/// for example, is not compared with anything. `bytes` is not kept.
llvm::Expected<std::unique_ptr<SplitFacts>> decodeSplitFactsUnbound(mlir::MLIRContext *ctx,
                                                                    llvm::StringRef bytes);
/// Binds unbound facts to `module`, which must be in the context they were decoded in. The module's
/// top-level symbols must match the facts one by one, in order, in name and kind (function or
/// global, definition or declaration, and the linkage classes in `symgraph::Node`), and it must
/// have as many top-level operations that are not symbols.
///
/// Returns an error, and changes nothing, if they do not match, the context is another one, or the
/// facts are already bound. The functions that `decodeSplitFactsUnbound` lists, except
/// `splitFactsBound`, read nothing that this writes, so binding does not interfere with a call of
/// one on another thread. No other function that takes these facts may run meanwhile.
///
/// `scan`, which may be null, is the scan of the module. It is needed if the bodies of some functions have not been read.
llvm::Error bindSplitFacts(SplitFacts &facts, mlir::ModuleOp module, const symscan::ProgramScan *scan = nullptr);
/// Returns whether `facts` are bound to a module. It must not run while another thread binds them.
bool splitFactsBound(const SplitFacts &facts);
/// Calls `f` with the name of each global of the facts' module, declared ones included, in module
/// order. The facts may be unbound. A name stays valid for as long as the facts' MLIRContext.
void forEachSplitFactsGlobal(const SplitFacts &facts, llvm::function_ref<void(llvm::StringRef)> f);

/// Returns whether `a` and `b` hold the same facts, comparing what `encodeSplitFacts` writes, with
/// nodes compared by name and kind. Both must be bound, since unbound facts count as having 0
/// operations that are not symbols. If they differ, `why` is set to a description of the first
/// difference; otherwise it is left alone.
bool splitFactsEqual(const SplitFacts &a, const SplitFacts &b, std::string &why);

/// Computes the facts of `module`, which is read and not changed. The settings `imports`,
/// `leafMaxOps` and `soloThreshold` mean what the members of `SplitFactsParams` with those names
/// do.
///
/// `cancel` may be null. Otherwise it is read from time to time during the work, and if it is found
/// set, the call returns `LoweringCancelled` and no facts. That is the only error. A flag set near
/// the end may not be seen. Once set, it must stay set until the call returns.
///
/// With `serial`, all the work is done on the calling thread. Otherwise it is spread over the
/// thread pool of the module's context, if multithreading is on there. The facts are the same
/// either way.
///
/// `scan` is the scan of the module, or null to have the module scanned here.
llvm::Expected<std::unique_ptr<SplitFacts>> buildSplitFacts(
    mlir::ModuleOp module, bool imports, unsigned leafMaxOps,
    unsigned soloThreshold, const std::atomic<bool> *cancel = nullptr,
    bool serial = false, const symscan::ProgramScan *scan = nullptr);

/// Returns the node index of each name in `names`, in the same order, or `UINT32_MAX` for a name
/// that is not a top-level symbol of the facts' module. The facts may be unbound.
std::vector<uint32_t> splitFactsNodes(const SplitFacts &facts,
                                      llvm::ArrayRef<llvm::StringRef> names);

/// Returns, for each unit, the other units that it refers to, in ascending order. A unit is a
/// position in `members`, which gives the MLIR names of the unit's functions. A name that is not a
/// top-level symbol of the facts' module is ignored.
///
/// A unit refers to the units of the functions that its members call or take the address of. It
/// also refers to the units of the functions named in the initializers of the globals that its
/// members use, and of the globals that those initializers name in turn. `unitOf` gives the unit of
/// a defined function, or `UINT32_MAX` for one that is in no unit, which is then ignored. It is
/// called once per function that the module defines.
///
/// Only references with at least one kind in `edgeKinds` (bits of `symgraph::EdgeKind`) are
/// followed. A reference to a global is always an `Address` one, so without `Address` no global is
/// entered.
///
/// `cancel` may be null. Once it is set the call stops before the next unit, and the lists of the
/// units not reached stay empty. The facts may be unbound.
std::vector<std::vector<uint32_t>> referencedUnits(
    const SplitFacts &facts, llvm::ArrayRef<std::vector<llvm::StringRef>> members,
    llvm::function_ref<uint32_t(llvm::StringRef)> unitOf,
    const std::atomic<bool> *cancel = nullptr, uint8_t edgeKinds = symgraph::AllEdgeKinds);

/// What `cloneUnitModule` is to build.
///
/// The arrays are borrowed, and must stay valid for the call.
struct UnitModuleSpec {
    llvm::ArrayRef<uint32_t> owned; ///< Node indices of the functions to define.
    bool withGlobals = false; ///< Whether to add the data unit: all global definitions.
    /// Whether to give hidden visibility to the import copies and to the declarations of symbols
    /// that the source defines, and to declare array globals with length 0.
    bool hiddenProgramDecls = false;
    /// Node indices of further symbols that the module must hold even if no owned function names
    /// them, such as the direct call targets added on the evidence of a profile. A defined function
    /// that costs at most `kArmImportMaxOps` becomes an import copy, whose own calls are followed
    /// for imports as an owned function's are. Anything else becomes a declaration, unless the
    /// ordinary import rules make it a copy. An index that is owned or out of range is ignored.
    llvm::ArrayRef<uint32_t> extraImports;
};

/// The highest cost, as the file comment defines it, at which a defined function in
/// `UnitModuleSpec::extraImports` that is not owned is copied whatever the ordinary import rules
/// say. The value is provisional.
inline constexpr uint64_t kArmImportMaxOps = 128;

/// Returns the top-level operation named `name`, or null if there is none or the facts are unbound.
/// The facts' module owns it, and the pointer is valid until the operation is erased.
mlir::Operation *splitFactsOp(const SplitFacts &facts, llvm::StringRef name);
/// Returns the names of the functions that `name` calls directly, each once, in module order. The
/// list is empty if there is no such symbol. Calls that `prepareSplitSource` had replaced when the
/// facts were computed are not counted, so a function that is only declared can be missing. The
/// facts may be unbound.
std::vector<std::string> splitFactsCallees(const SplitFacts &facts, llvm::StringRef name);

/// Builds a module that defines the functions `spec.owned`, as clones, with the import copies and
/// declarations they need by the rules of the file comment.
///
/// The owned functions keep their linkage. With `spec.withGlobals` the module also holds every
/// global definition with its initial value, and the source's top-level operations that are not
/// symbols. With `spec.hiddenProgramDecls` the import copies are hidden, as well as the
/// declarations of symbols that the source defines. Definitions come first, then import copies,
/// then declarations, each group in byte order of the names, so the order of the symbols does not
/// depend on the source. The clones of operations that are not symbols come last, in the source's
/// order.
///
/// On success `info.exports` names every owned function and `info.exportsLate` is empty. On failure
/// `info` is not changed.
///
/// `module` and `facts` are only read, so several threads may call this at once, each with its own
/// `info`, on the condition that `SplitFacts` gives. Returns an error if `facts` are not bound to
/// `module`, if an index in `spec.owned` is not that of a defined function, or if the fact check
/// fails.
llvm::Expected<mlir::OwningOpRef<mlir::ModuleOp>> cloneUnitModule(
    mlir::ModuleOp module, const SplitFacts &facts, const UnitModuleSpec &spec,
    PartitionWorkerInfo &info);

/// Returns the number of globals that the facts' module defines, with a value or an initializer.
/// These are the definitions that data slices share out. The facts may be unbound.
uint64_t splitFactsGlobalDefinitions(const SplitFacts &facts);

/// Returns the number of data slices for `definitions` global definitions with at most `perSlice`
/// to a slice on average: the least power of two that, multiplied by `perSlice`, is at least
/// `definitions`. A `perSlice` of 0 counts as 1.
///
/// This limits the average and not the size of any one slice. The result depends on nothing else,
/// so an incremental build and a clean one slice alike.
unsigned dataSliceCount(uint64_t definitions, unsigned perSlice);

/// Returns which of `slices` data slices the global named `name` belongs to: the top log2(`slices`)
/// bits of the xxh3 hash of the name. `slices` must be a power of two.
///
/// Adding or removing a global changes no other global's slice, unless it changes the number of
/// slices.
unsigned dataSliceOf(llvm::StringRef name, unsigned slices);

/// The division of a program's global data into *data slices*, the shares that
/// `cloneDataSliceModule` builds modules for.
///
/// `planDataSlices` makes one, and any slice can be built from it. Besides the assignment, it
/// records which symbols the modules name, so that a slice can be built without cloning the
/// definitions of the others. In the module of one slice, a definition that belongs to another is
/// *demoted*: it is turned into a hidden declaration, or left out if nothing names it.
///
/// Symbols are given by node index, so a plan means something only together with the facts it was
/// computed from, or equal ones. It is not to be changed once built; several threads may then read
/// it. An *ordinal* is a position in `defs`.
struct DataSlicePlan {
    unsigned maxGlobals = 0; ///< The most definitions per slice, as an average over the slices.
    unsigned count = 1; ///< The number of slices, a power of two.
    std::vector<uint32_t> defs; ///< The global definitions, in byte order of the names.
    std::vector<uint32_t> defSlice; ///< The slice of each definition, by ordinal.
    /// The ordinals of the definitions of slice `s` are `sliceDefs[k]` for
    /// `sliceBegin[s] <= k < sliceBegin[s + 1]`.
    std::vector<uint32_t> sliceBegin, sliceDefs;
    /// The symbols of a module that holds all the global data, in the order `cloneUnitModule`
    /// gives. The second number is 1 for a definition, 2 for an import copy and 3 for a
    /// declaration.
    std::vector<std::pair<uint32_t, uint8_t>> members;
    std::vector<char> baseUsed; ///< Per node, whether it is taken as named in every slice.
    /// The symbols that definition `d` (an ordinal) names even when it is demoted are
    /// `demotedUses[k]` for `demotedBegin[d] <= k < demotedBegin[d + 1]`.
    std::vector<uint32_t> demotedBegin, demotedUses;
    std::vector<uint32_t> demotedCount; ///< Per node, how many definitions name it when demoted.
    /// Returns the number of slices, which is at least 1.
    unsigned slices() const { return count; }
};

/// Returns the names that the object of slice `part` must define, in byte order, without building
/// the slice: the global definitions that `dataSliceOf` puts there, leaving out private, internal
/// and `available_externally` ones. The slices are those of `planDataSlices` with the same
/// `maxGlobals`. The facts may be unbound.
std::vector<std::string> dataSliceExportedNames(const SplitFacts &facts, unsigned maxGlobals,
                                                unsigned part);

/// Divides the global definitions of `module` into slices that hold at most `maxGlobals` on
/// average, as `dataSliceCount` counts them. Reads `module` and `facts` only. Returns an error if
/// `facts` are not bound to `module` or `maxGlobals` is 0.
llvm::Expected<DataSlicePlan> planDataSlices(mlir::ModuleOp module, const SplitFacts &facts,
                                             unsigned maxGlobals);

/// Builds the module of data slice `part`. It defines the globals of that slice, and declares what
/// they and the module's top-level operations that are not symbols need.
///
/// The module is the one that `cloneUnitModule` would build with `withGlobals` and
/// `hiddenProgramDecls`, after two changes: each definition of another slice is demoted, losing its
/// initial value and comdat and becoming external and hidden, with length 0 if it is an array; and
/// every function or global declaration that nothing in the module names is dropped, where a name
/// in a declaration that is itself dropped still counts. The definitions of the other slices are
/// never cloned with their initializers.
///
/// `plan` must come from `planDataSlices` with these facts or equal ones. All the arguments are
/// only read, so several threads may call this at once, on the condition that `SplitFacts` gives.
/// Returns an error if `facts` are not bound to `module`, if there is no slice `part`, or if the
/// fact check fails.
llvm::Expected<mlir::OwningOpRef<mlir::ModuleOp>>
cloneDataSliceModule(mlir::ModuleOp module, const SplitFacts &facts, const DataSlicePlan &plan,
                     unsigned part);

} // namespace eco

#endif // ECO_SPLIT_H
