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
// (CGEN_106: every owned `n` becomes `__eco_body.n`, every address of `n` is
// its stub, program symbols are declared hidden). `GcLeafLedger` keeps the
// cross-partition GC-leaf check of CGEN_072 across units linked one by one.
//
//===----------------------------------------------------------------------===//

#ifndef ECO_UNIT_LOWERING_H
#define ECO_UNIT_LOWERING_H

#include "EcoBackend.h"
#include "EcoObjectLowering.h"
#include "EcoSplit.h"
#include "EcoUnitPlan.h"

#include "mlir/IR/BuiltinOps.h"
#include "mlir/IR/OwningOpRef.h"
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

namespace eco {

/**
 * Every argument of `lowerUnitModule` other than the module (13 keys it).
 */
struct UnitRequest {
    std::string moduleName;               // "eco-unit-<head public name>"; "eco-data"
    std::vector<std::string> owned;       // public names, member order (empty for the data unit)
    ObjectLoweringOptions lowering;       // level, flavour Jit
};

/**
 * One lowered unit: its object in memory and what the engine checks before
 * linking it.
 */
struct LoweredUnit {
    std::unique_ptr<llvm::MemoryBuffer> object;
    std::vector<std::string> bodies;          // "__eco_body.<n>" per member, member order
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
};

// The target-machine options of every JIT unit: the one source 13 keys.
// `dwarfUnwindAlways` on Apple, `useInitArray` elsewhere.
EcoObjectCodegenOptions unitCodegenOptions();

// Returns the request for unit `u` of `plan`: module name
// `eco-unit-<head public name>`, the members' public names, `lowering`.
UnitRequest unitRequestFor(const UnitPlan &plan, uint32_t u,
                           const ObjectLoweringOptions &lowering);

// Returns the request for the data unit: module name `eco-data`, no member.
UnitRequest dataUnitRequest(const ObjectLoweringOptions &lowering);

// Stage 1 for a unit of `plan`: clones unit `u` out of `module` (prepared by
// `prepareSplitSource` and frozen) with hidden program declarations.
// Thread-safe for one frozen module.
llvm::Expected<mlir::OwningOpRef<mlir::ModuleOp>>
buildUnitModuleFor(mlir::ModuleOp module, const SplitFacts &facts,
                   const UnitPlan &plan, uint32_t u);

// Stage 1 for the data unit: every global definition of `module`, with the
// declarations its initialisers need (hidden for program symbols).
//
// With `maxGlobalsPerObject` > 0, only slice `part`: the `part`-th run of at
// most that many global definitions in module order. The others become
// hidden declarations where the slice references them (so references between
// slices reach through the code slab as between units); unused declarations
// are dropped. A `part` past the last slice gives a module that defines no
// global. `definitions`, when not null, gets the number of global
// definitions the slicing indexed (of the cloned data unit, so the number of
// slices is that over `maxGlobalsPerObject`). Used by the lazy engine under
// JITLink and by eco-jit-link-bench's configurations B-D
// (plans/eco-run-jit-11-jitlink.md, step 0).
llvm::Expected<mlir::OwningOpRef<mlir::ModuleOp>>
buildDataUnitModuleFor(mlir::ModuleOp module, const SplitFacts &facts,
                       unsigned maxGlobalsPerObject = 0, unsigned part = 0,
                       uint64_t *definitions = nullptr);

// Stage 2: translates `unitModule` (one LLVMContext per call), runs the eco
// backend as a partition worker with the request's level, renames the bodies
// (CGEN_106) and emits one object into memory named `request.moduleName`.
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

private:
    llvm::StringSet<> defs_, stamped_, pendingLeafDecls_;
};

} // namespace eco

#endif // ECO_UNIT_LOWERING_H
