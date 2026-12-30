// The operations of the `eco` dialect state things that MLIR cannot check or work out by itself, such as how the
// fields of a new object are stored. This component gives C++ code the classes of those operations, and supplies the
// checks and other behaviour that need hand-written code.
//
// The operations are declared in TableGen, in `Ops.td` and the files it includes, and TableGen generates their
// classes, which this header includes. `EcoOps.cpp` holds what is written by hand: the verifiers, the checks of
// references to symbols, the memory effects of `eco.call` and of three span operations, the folders (functions that
// replace an operation by a value already known) of projections and `eco.get_tag`, and the textual syntax of
// `eco.case` and `eco.joinpoint`.
//
// One fact shapes most of that code. The compiler decides how each value is laid out in the heap and records the
// decision in attributes, while the SSA types of the operands say the same thing again. A field or a closure's
// captured value is stored in a slot, and a slot kind is the number that says how: 0 boxed (`!eco.value`), 1 Int
// (`i64`), 2 Float (`f64`), 3 Char (`i32`). Bool (`i1`) has no kind and must be boxed before it is stored. The native
// lowerings of tuples and cons cells copy such an attribute into the heap header but store each field by its SSA
// type. Those of records and custom values take the layout from the types and leave the attribute only to be checked.
// If the two disagreed, the error would show only later, for example as a field that the native collector reads with
// the wrong kind. So the verifiers compare them.
//
// A verifier runs when MLIR verifies the operation. In an ordinary build `runEcoToLLVMPipeline` and `eco-boot` do not
// verify the module after each pass, so a pass that breaks one of these rules is not caught there. The build option
// `ECO_LOWERING_VALIDATION` turns that verification on for them. The `EcoFoldProject` pass folds several functions at
// once on different threads, so a folder must not change anything outside its operation.
//
// Any MLIR code that folds operations may call the folders, not only the `EcoFoldProject` pass. Setting
// `ECO_MLIR_FOLD=0` removes that pass and does not turn the folders off.
//
// Some diagnostics contain an identifier in capitals, which names a rule in the project's list of invariants.

#ifndef ECO_ECOOPS_H
#define ECO_ECOOPS_H

#include "mlir/IR/Builders.h"
#include "mlir/IR/BuiltinOps.h"
#include "mlir/IR/BuiltinTypes.h"
#include "mlir/IR/Dialect.h"
#include "mlir/IR/OpDefinition.h"
#include "mlir/IR/OpImplementation.h"
#include "mlir/IR/SymbolTable.h"
#include "mlir/Interfaces/SideEffectInterfaces.h"
#include "mlir/Interfaces/ControlFlowInterfaces.h"

#include "EcoDialect.h"

#define GET_OP_CLASSES
#include "eco/EcoOps.h.inc"

namespace eco {
/// The name of the unit attribute that marks an `eco.call` as free of memory effects.
///
/// MLIR may merge two identical calls that carry it, or erase one whose result is unused. It does not make a call
/// speculatable, so it gives no permission to hoist the call or to run it speculatively. The verifier accepts it only
/// on a direct call that is not `musttail`. The pass from `createEcoGCPreparePass` removes it from the calls in every
/// function of the module, so no later pass may rely on it.
inline constexpr llvm::StringLiteral kCseSafeAttrName{"eco.cse_safe"};

/// The name of the unit attribute on a module that holds one fragment of a program and not the whole of it.
///
/// `lowerProgramInParts` sets it while it runs passes on a fragment and removes it before the fragments are joined.
/// A fragment may name a type descriptor that another fragment defines, so in such a module the verifier accepts a
/// descriptor symbol that the module does not define. `lowerProgramInParts` refuses a program in which a fragment
/// names something that no fragment defines.
inline constexpr llvm::StringLiteral kProgramFragmentAttrName{"eco.program_fragment"};

/// The width in bits of the integer type that holds an Elm Char, one Unicode code point, as an SSA value, in a call
/// and in an LLVM struct. In the native heap, a slot of kind 3 (Char) holds the code point zero-extended to 64 bits.
inline constexpr unsigned kEcoCharBits = 32;

/// Returns whether `t` is `i32`, the type of a Char. Code that tests for a Char type should use this and not write
/// the width.
///
/// An `i32` is also the type of a constructor tag (`eco.get_tag`) and of the counters in fused Bytes code, and this
/// function cannot tell them apart. It must be used only where an `i32` can be nothing but a Char.
inline bool isEcoCharType(mlir::Type t) { return t.isInteger(kEcoCharBits); }

/// Returns `i32`, the type of a Char. Like every MLIR type, it belongs to `ctx`.
inline mlir::IntegerType getEcoCharType(mlir::MLIRContext *ctx) {
  return mlir::IntegerType::get(ctx, kEcoCharBits);
}
} // namespace eco

#endif // ECO_ECOOPS_H
