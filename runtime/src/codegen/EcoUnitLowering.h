//===- EcoUnitLowering.h - Lower one JIT unit through the AOT backend -----===//
//
// The lazy JIT (plans/eco-run-jit-05-lazy-engine.md) makes a unit's code in
// three separate stages:
//
//   1. extraction: `buildUnitModuleFor` (or the engine's `buildUnitModule`)
//      clones the unit out of the frozen LLVM-dialect module with EcoSplit's
//      `cloneUnitModule`;
//   2. lowering: `lowerUnitModule` translates that module, runs the eco
//      backend on it as an EcoSplit partition worker would (the eco-tuned
//      optimiser, the pinned target CPU) and emits one object into memory;
//   3. linking and publishing: the engine's `linkAndPublish`.
//
// The objects differ from AOT partition objects only in their flavour
// (CGEN_103: TLS by calls, DWARF unwind on Apple) and the lazy renaming
// (CGEN_106: every owned `n` becomes the request's body prefix plus `n`,
// `__eco_body.n` at tier 0 and `__eco_hot.n` at tier 1; every address of `n`
// is its stub; program symbols are declared hidden). `GcLeafLedger` keeps the
// cross-partition GC-leaf check of CGEN_072 across units linked one by one.
//
// A unit has up to two objects (CGEN_107, plans/eco-run-tiering.md). Its
// tier-0 object is lowered with `unitRequestFor` from the unit module
// extracted with the run's base split facts. Its tier-1 object is lowered
// with `hotUnitRequestFor` from the tier-1 unit module: the same call,
// `buildUnitModuleFor(module, tierFacts, plan, u)`, with
// `tierFacts = buildSplitFacts(module, p.imports, p.leafMaxOps,
// p.soloThreshold)` for `p = splitFactsParamsForLevel(eco::jit::kTierUpLevel)`
// over the same frozen module. That module has the unit's members in the same
// order (the unit plan has no level) and the import copies and solo stamps a
// lazy run at that level has. When the base level's parameters equal the tier
// level's, the base facts are the tier facts. `lowerUnitModule` checks, for
// both tiers, that no member's calling interface changed between translation
// and emission (`LoweredUnit::abiStable`), which is what lets a slot switch
// from the tier-0 body to the tier-1 body.
//
//===----------------------------------------------------------------------===//

#ifndef ECO_UNIT_LOWERING_H
#define ECO_UNIT_LOWERING_H

#include "EcoBackend.h"
#include "EcoObjectLowering.h"
#include "EcoProfileLayout.h"
#include "EcoSplit.h"
#include "EcoUnitPlan.h"

#include "mlir/IR/BuiltinOps.h"
#include "mlir/IR/OwningOpRef.h"
#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/StringSet.h"
#include "llvm/Support/Error.h"
#include "llvm/Support/MemoryBuffer.h"

#include <atomic>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace mlir {
class MLIRContext;
}
namespace llvm {
class Function;
}

namespace eco {

/**
 * Every argument of `lowerUnitModule` other than the module (13 keys it).
 */
struct UnitRequest {
    // "eco-unit-<head public name>"; "eco-hot-<head public name>" (tier 1); "eco-data"
    std::string moduleName;
    std::vector<std::string> owned;       // public names, member order (empty for the data unit)
    // `kLazyBodyPrefix` (tier 0) or `kHotBodyPrefix` (tier 1, CGEN_107);
    // keyed when it is not the default.
    std::string bodyPrefix = kLazyBodyPrefix;
    ObjectLoweringOptions lowering;       // level, flavour Jit
    // What the object counts (CGEN_108): `None` except for a tier-0 unit that
    // may tier in a run of a test host whose detector counts. Keyed when it
    // is not `None`. Never set with `kHotBodyPrefix` or for the data unit:
    // `lowerUnitModule` refuses both.
    UnitCounting counting = UnitCounting::None;
    // The loop-swap form (CGEN_109): `None` except in a run of a test host
    // with loop swapping selected, where a tier-0 unit that may tier has
    // `Sites` and its tier-1 request `Entries`. Keyed when it is not `None`.
    // `lowerUnitModule` refuses `Sites` with `kHotBodyPrefix`, `Entries` with
    // `kLazyBodyPrefix`, and either for the data unit. The lazy forms
    // (CGEN_110): `LazySites` at tier 0, `Entry` at tier 1, refused likewise.
    LoopSwap loopSwap = LoopSwap::None;
    // With `Entry` only (CGEN_110): the one loop entry `__eco_loop.<k>.<f>`
    // the object defines. Keyed by a line when it is not empty.
    std::string loopEntry;
    // The profiling form (CGEN_112): `None` except for a tier-0 unit that may
    // tier in a run with profiling on at base level 0. Keyed when it is not
    // `None`. `lowerUnitModule` refuses it with `kHotBodyPrefix` and for the
    // data unit.
    UnitProfiling profiling = UnitProfiling::None;
    // The tier-1 feedback (CGEN_112): set only on a tier-1 request. Keyed by
    // `feedback=<digest>` when set. `lowerUnitModule` refuses it with
    // `kLazyBodyPrefix`. Applied by `applyUnitFeedback` (arms, CGEN_113).
    std::shared_ptr<const UnitFeedback> feedback;
};

/**
 * One lowered unit: its object in memory and what the engine checks before
 * linking it.
 */
struct LoweredUnit {
    std::unique_ptr<llvm::MemoryBuffer> object;
    // The request's body prefix plus `<n>` per member, member order
    // ("__eco_body.<n>" at tier 0, "__eco_hot.<n>" at tier 1).
    std::vector<std::string> bodies;
    GcLeafPartitionReport gcReport;           // original names
    std::vector<std::string> externalNames;   // of the final LLVM module, for 03's per-unit check
    // The data unit's further objects when it is sliced
    // (ObjectLoweringOptions::dataSliceGlobals): `object` is slice 0, these
    // the rest, in order; linked together (EcoJIT::linkDataObjects). Empty
    // for every other unit.
    std::vector<std::unique_ptr<llvm::MemoryBuffer>> moreObjects;
    // The warnings and remarks LLVM and MLIR reported while the unit was
    // lowered, one per line, held back so that a unit prints them only when
    // it is published (a speculatively lowered unit that is never called
    // prints nothing, plans/eco-run-jit-06-speculative-lowering.md Design 8).
    std::string diagnostics;
    // The calling-interface check (CGEN_107): whether every member's final
    // `memberAbiSignature` (the body, after optimisation and renaming) equals
    // the one it had right after translation. `abiChanged` names the members,
    // by public name in member order, for which it does not. Set by
    // `lowerUnitModule` only (true for the data unit, which has no member);
    // the check reads the module and never changes the object.
    // `decodeUnitFacts` does not set them, so a unit read from the cache has
    // `abiStable` false, "not known", until its reader says otherwise.
    bool abiStable = false;
    std::vector<std::string> abiChanged;
    // What a request with a loop-swap form made (CGEN_109): empty otherwise,
    // and when no loop of the unit is admitted. With `Entries` the object
    // defines `swap.entries` beside `bodies`, and `abiStable` covers them.
    LoopSwapFacts swap;
    // What a request with a profiling form records (CGEN_112): empty
    // otherwise. The object names `__eco_prof.<head>` exactly when `words`
    // is not 0.
    ProfileLayout profile;
    // What the request's feedback did (CGEN_112, `applyUnitFeedback`): all
    // zero without feedback. Not in the facts.
    ProfileApplied profileApplied;
};

// Translates `unitModule` as `lowerUnitModule` does and returns the profile
// layout its owned functions would get under `Targets` (the numbering and
// hash of CGEN_112), whatever `request.profiling` says.
// Lowers nothing. Used by `eco-native-lower-check --profile` and the tests
// that compare the tiers' numbering.
llvm::Expected<ProfileLayout> profileCensus(mlir::ModuleOp unitModule, const UnitRequest &request);

// Translates `unitModule` as `lowerUnitModule` does up to the backend: the
// tier-1 feedback of `request` (CGEN_112, `applyUnitFeedback`) and then its
// tier-1 loop-swap form (`Entries` or `Entry`) are applied, and the module's
// text is returned, with what the feedback did in `applied` (when not null).
// Lowers nothing. For the tests that read the arms' call-site attributes of
// the translated module (`JitProfile/ArmsAddNoInstruction`).
llvm::Expected<std::string> feedbackCensus(mlir::ModuleOp unitModule, const UnitRequest &request,
                                           ProfileApplied *applied);

/**
 * One loop of a unit, for the census of loop swapping
 * (`eco-native-lower-check --swap-census`).
 */
struct LoopCensusRow {
    std::string function;
    unsigned number = 0, depth = 1;
    std::string refusal;        // empty when admitted
    unsigned liveIns = 0, slots = 0, localAllocas = 0;
};

// Translates `unitModule` as `lowerUnitModule` does and returns the loop plan
// (`planLoopSwaps`) of each function of `request.owned`, one row per loop.
// Lowers nothing. With `dump`, appends the translated IR of each function
// that has a loop to it.
llvm::Expected<std::vector<LoopCensusRow>> loopSwapCensus(mlir::ModuleOp unitModule,
                                                          const UnitRequest &request,
                                                          std::string *dump = nullptr);

// The target-machine options of every JIT unit: the one source 13 keys.
// `dwarfUnwindAlways` on Apple, `useInitArray` elsewhere.
EcoObjectCodegenOptions unitCodegenOptions();

// Returns the request for unit `u` of `plan`: module name
// `eco-unit-<head public name>`, the members' public names, `lowering`.
UnitRequest unitRequestFor(const UnitPlan &plan, uint32_t u,
                           const ObjectLoweringOptions &lowering);

// Returns the tier-1 request for code unit `u` of `plan` (CGEN_107): the
// members of `unitRequestFor`, module name `eco-hot-<head public name>`, body
// prefix `kHotBodyPrefix`, and `lowering` with `optLevel` set to
// `eco::jit::kTierUpLevel` (every other field unchanged: one flavour, cap and
// TLS form per run). The unit module to lower with it is the tier-1 unit
// module (the header comment above). `u` must be a code unit; whether a unit
// may be re-lowered at all (not pinned) is the caller's check.
UnitRequest hotUnitRequestFor(const UnitPlan &plan, uint32_t u,
                              const ObjectLoweringOptions &lowering);

// Returns the request for the data unit: module name `eco-data`, no member.
UnitRequest dataUnitRequest(const ObjectLoweringOptions &lowering);

// Stage 1 for a unit of `plan`: clones unit `u` out of `module` (prepared by
// `prepareSplitSource` and frozen) with hidden program declarations.
// Thread-safe for one frozen module.
//
// `extraImports` (tier 1 with feedback arms, CGEN_113): symbols the module
// must hold besides what the members name (`UnitModuleSpec::extraImports`;
// names not in the module are ignored), as `armImportNames` lists them.
llvm::Expected<mlir::OwningOpRef<mlir::ModuleOp>>
buildUnitModuleFor(mlir::ModuleOp module, const SplitFacts &facts,
                   const UnitPlan &plan, uint32_t u,
                   llvm::ArrayRef<std::string> extraImports = {});

// The feedback arms resolved (CGEN_113, P4, Design 8): a copy of `feedback`
// in which each site's `entries` holds, per descriptor, the `sat[n]` entry
// its initializer in `facts`' module names (the symbol of the address at
// position [6, n] of the descriptor's initializer), or "" when the slot is
// null, the descriptor is not a global with such an initializer, or the
// site's n is 0. Text and digest are kept (the key does not change). Null
// stays null; a feedback without sites is returned as it is.
std::shared_ptr<const UnitFeedback> resolveFeedbackArms(const SplitFacts &facts,
                                                        std::shared_ptr<const UnitFeedback> feedback);

// What a tier-1 unit module needs for the resolved arms of `feedback`
// (Design 9): every arm's descriptor and entry, and the functions each entry
// calls directly (its typed target), in a fixed order without repeats.
std::vector<std::string> armImportNames(const SplitFacts &facts, const UnitFeedback &feedback);

// The number of data slices for `definitions` global definitions at most
// `perSlice` to a slice on average: the least power of two B with
// B * perSlice >= definitions (1 for none). A pure function of the count, a
// size class with no memory of an earlier build, so a clean build and an
// incremental one slice alike (B8a). `perSlice` must be at least 1.
unsigned dataSliceCount(uint64_t definitions, unsigned perSlice);

// The slice of the global named `name` among `slices` (a power of two): the
// top log2(slices) bits of xxh3_64 of the name.
unsigned dataSliceOf(llvm::StringRef name, unsigned slices);

// Stage 1 for the data unit: every global definition of `module`, with the
// declarations its initialisers need (hidden for program symbols).
//
// With `maxGlobalsPerObject` > 0, only slice `part` of
// `dataSliceCount(definitions, maxGlobalsPerObject)`: the definitions whose
// name `dataSliceOf` puts there, in name order (plans/incremental-front-end-
// 03-order-free-output.md B8a, CGEN_106), so adding or removing one global
// changes its own slice only, unless the count crosses a size class. The
// others become hidden declarations where the slice references them (so
// references between slices reach through the code slab as between units;
// an array is declared with length 0, B8c); unused declarations are dropped.
// A `part` past the last slice gives a module that defines no global.
// `definitions`, when not null, gets the number of global definitions the
// slicing indexed (of the cloned data unit). Used by the lazy engine under
// JITLink and by eco-jit-link-bench's configurations B-D
// (plans/eco-run-jit-11-jitlink.md, step 0).
llvm::Expected<mlir::OwningOpRef<mlir::ModuleOp>>
buildDataUnitModuleFor(mlir::ModuleOp module, const SplitFacts &facts,
                       unsigned maxGlobalsPerObject = 0, unsigned part = 0,
                       uint64_t *definitions = nullptr);

// Returns the text `lowerUnitModule` compares to decide that a member's
// calling interface did not change (CGEN_107): the function type, the calling
// convention, the GC strategy and, for the return value and each parameter,
// the attributes LLVM classes as ABI-affecting (`llvm::Attribute::isABIAttr`:
// zeroext, signext, inreg, byval, sret and the like, with their types), plus
// `align` where the slot is passed in memory (byval, byref, sret, inalloca or
// preallocated; elsewhere `align` is a hint the optimiser may change). Two
// functions with equal texts can be called through one call site. Attributes
// that do not change how a call is made (noundef, nonnull, function
// attributes) are not part of it.
std::string memberAbiSignature(const llvm::Function &function);

// Returns why `object` is not acceptable as a tier-1 object (CGEN_107), or an
// empty string when it is. A tier-1 object is linked beside its unit's tier-0
// object and may define nothing but its bodies:
// - "initialiser section <name>": a section `.init_array`, `.fini_array`,
//   `.ctors`, `.dtors` or `.preinit_array` (or a prioritised `<name>.<n>`
//   variant), `__mod_init_func` or `__mod_term_func`;
// - "defines <name>, not a body": a defined non-local symbol whose name is
//   not one of `bodies` (data, or a function another object may define too);
// - "writable data section <name>": a writable section that is not empty
//   (ELF objects only), so unnamed state is refused too; read-only data
//   (constant pools, jump tables, stack maps) is not;
// - "does not parse: <text>".
// `bodies` are `LoweredUnit::bodies`. Reads only.
std::string hotObjectRefusal(llvm::MemoryBufferRef object,
                             llvm::ArrayRef<std::string> bodies);

// Stage 2: translates `unitModule` (one LLVMContext per call), runs the eco
// backend as a partition worker with the request's level, renames the bodies
// (CGEN_106) and emits one object into memory named `request.moduleName`.
// `request.bodyPrefix` must be `kLazyBodyPrefix` or `kHotBodyPrefix`; the hot
// prefix needs at least one owned function (the data unit has no tier 1), and
// an object lowered with it that `hotObjectRefusal` does not accept fails the
// call. Every call fills `LoweredUnit::abiStable` and `abiChanged`.
// Thread-safe. An error diagnostic of LLVM (an inline assembly error, for
// example) or of MLIR during translation makes the unit fail with its text
// instead of LLVM's default handling; warnings and remarks are returned in
// `LoweredUnit::diagnostics`. `stats`, when not null, receives the backend's
// "(sum over workers)" rows.
//
// `cancel`, when not null, is a speculative job's flag (plans/eco-run-jit-06-
// speculative-lowering.md): it is checked before and after translation and
// at the backend's cancellation points (`EcoBackendJob::cancel`), and once it
// is set the call returns `LoweringCancelled` and no object. While it stays
// clear the object is byte-identical to one lowered without a flag. It is not
// part of `UnitRequest`, so 13's key does not see it.
llvm::Expected<LoweredUnit> lowerUnitModule(mlir::ModuleOp unitModule,
                                            const UnitRequest &request,
                                            LoweringStats *stats = nullptr,
                                            const std::atomic<bool> *cancel = nullptr);

// Whether the calling thread is inside `lowerUnitModule`'s backend stage:
// after the unit was translated to LLVM IR, until the object is made. There
// the work touches only the call's own LLVMContext, TargetMachine and module,
// so an LLVM fatal error cannot leave a lock of shared state held (the
// speculative absorption of plans/eco-run-jit-06-speculative-lowering.md,
// Design 8, is limited to it).
bool inUnitBackendStage();

// Installs on `context` the diagnostic handler that sends an MLIR error
// raised on a thread inside `lowerUnitModule` to that unit's error text, and
// passes every other diagnostic on. Call it once per context, before units
// are lowered from it.
void installUnitDiagnosticRouting(mlir::MLIRContext &context);

/**
 * The incremental form of the cross-partition GC-leaf check (CGEN_072 X):
 * a gc-leaf declaration of a program function is sound only if that
 * function's definition, in whichever unit holds it, is stamped too. The
 * ledger keeps what the units linked so far define and stamp, and the leaf
 * declarations whose definitions have not been seen. Not thread-safe (the
 * engine calls it under its link lock).
 */
class GcLeafLedger {
public:
    // Returns an error, with `checkCrossPartitionGcLeaf`'s text, if `report`
    // declares as leaf a function some committed unit defines unstamped, or
    // defines unstamped a function a committed unit declared as leaf. Changes
    // nothing.
    llvm::Error check(const GcLeafPartitionReport &report) const;
    // Records `report` (after its unit linked).
    void commit(const GcLeafPartitionReport &report);
    // For the tier-1 object of a unit whose tier-0 report is committed
    // (CGEN_107, HEAP_105): returns an error naming the first function the
    // committed report stamped gc-leaf that `report` defines unstamped. A
    // unit linked since may call that function without a safepoint on the
    // strength of the stamp, so a body that can collect must never replace
    // it. The same for a loop entry `__eco_loop.<k>.<f>` the report defines
    // (CGEN_109): an error when the committed report stamped `f` and the
    // entry is unstamped. Changes nothing.
    llvm::Error checkRelower(const GcLeafPartitionReport &report) const;
    // Records the tier-1 `report` of a unit whose tier-0 report is committed:
    // its leaf declarations only. The definitions and their stamps stay the
    // tier-0 report's, so a stamp tier 1 gained is never relied on while
    // tier-0 code of the function can still run.
    void commitRelower(const GcLeafPartitionReport &report);

private:
    llvm::StringSet<> defs_, stamped_, pendingLeafDecls_;
};

} // namespace eco

#endif // ECO_UNIT_LOWERING_H
