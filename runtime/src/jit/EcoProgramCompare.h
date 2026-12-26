//===- EcoProgramCompare.h - Compare two lowered forms of a program -------===//
//
// A program can be lowered whole, by `runEcoToLLVMPipeline`, or fragment by fragment, by `lowerProgramInParts`, and both
// must give the same machine code. This compares two results where it counts: the units and data slices that are cut from
// them and compiled. The order of the functions in the modules may differ, and so may the indices that follow from it.
//
//===----------------------------------------------------------------------===//

#ifndef ECO_PROGRAM_COMPARE_H
#define ECO_PROGRAM_COMPARE_H

#include "EcoSplit.h"

#include "mlir/IR/BuiltinOps.h"
#include "llvm/ADT/ArrayRef.h"
#include "llvm/Support/Error.h"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>

namespace eco {

/// Returns `module` as MLIR text in the generic syntax, with source locations and with large constants in full. This is
/// the form that `eco::jit::unitContentDigest` hashes for the JIT's object cache.
std::string printModuleInFull(mlir::ModuleOp module);

/// Returns a message with `what`, the number of the first line in which `x` and `y` differ, and that line of both, each cut
/// to 400 characters. The texts must differ.
std::string firstDifference(const std::string &x, const std::string &y, const std::string &what);

/// What `comparePrograms` compared, and how it came out.
struct ProgramComparison {
    unsigned differences = 0;
    size_t units = 0;           ///< The units of the first program.
    unsigned dataSlices = 0;    ///< The data slices of the first program.
    unsigned movedFunctions = 0;   ///< Functions with another index, which is not a difference.
};

/// Compares `a` and `b`, which must share a context and have been through `prepareSplitSource`.
///
/// Compared are the external names, the functions, the unit plans for the cap `unitMaxOps`, every unit under each of the
/// settings in `levels`, and the data slices of about `globalsPerSlice` globals. The units are skipped once anything
/// before them has differed.
///
/// `report` is called with a text for each of the first 12 differences, one call at a time. `differing`, if set, is
/// called with the texts of each two units or slices that differ. Returns an error if a plan or the facts cannot be made.
///
/// `scanB`, which may be null, is the scan of `b`. What is made from `b` is then made as a run makes it, from the scan and
/// with the bodies of functions read when they are needed.
llvm::Expected<ProgramComparison>
comparePrograms(mlir::ModuleOp a, mlir::ModuleOp b, uint64_t unitMaxOps, llvm::ArrayRef<SplitFactsParams> levels,
                unsigned globalsPerSlice, const std::function<void(const std::string &)> &report,
                const std::function<void(const std::string &, const std::string &)> &differing = nullptr,
                symscan::ProgramScan *scanB = nullptr);

} // namespace eco

#endif // ECO_PROGRAM_COMPARE_H
