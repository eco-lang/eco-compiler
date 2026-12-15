//===- EcoToJvmShapes.h - per-layout shape classes (the eco -> jvm conversion) ===//
//
// design_docs/jvm-backend/values-and-shapes.md §2 (the contract; plans/jvm-phase3-08-shape-lowering.md):
//
//   * a slot's letter is its kind: O boxed (Object; Bool included), J Int (long), D Float
//     (double), C Char (int code point);
//   * a record or constructor layout of 1..125 slots (MaxTypedArity) is narrow and gets one
//     generated class, eco/program/shapes/Record<RLE> or Custom<RLE>, keyed `R:<letters>` /
//     `C:<letters>` (§5); wider layouts are wide: built through Rt.record/Rt.custom and projected
//     through the base accessors (§6);
//   * tuples and list cells use the runtime's fixed families eco/runtime/shape/Tuple2xy,
//     Tuple3xyz and Cons<x> (§7).
//
// The module's layouts are collected over the whole module before any function is converted
// (collectLayoutKeys): every construct site (kinds from its operand types) and every projection's
// `layout` attribute, so a layout that a program only reads (a value a kernel built) has its
// class too. The classes are emitted in key order and registered in key order from the main
// class's <clinit> (Shapes.register), before anything else.
//
//===----------------------------------------------------------------------===//

#ifndef ECO_JVM_ECOTOJVMSHAPES_H
#define ECO_JVM_ECOTOJVMSHAPES_H

#include "JvmSsaBuilder.h"
#include "JvmTypes.h"

#include "mlir/IR/BuiltinOps.h"

#include <string>
#include <vector>

namespace eco::jvm::shapes {

// Shapes.MAX_TYPED_ARITY: a record or constructor layout of more slots is wide.
constexpr size_t MaxTypedArity = 125;
// Shapes.SMALL_SLOTS: layouts of 1..3 slots are runtime classes in eco/runtime/shape (G9).
constexpr size_t SmallFixedSlots = 3;

constexpr const char *ShapesC = "eco/runtime/Shapes";

// The slot letter of a value of kind `k` stored in a heap slot (an i1 is a boxed Bool: O).
char letterOf(SsaKind k);
// The letter of a `layout` / `slot_kinds` entry (0 O, 1 J, 2 D, 3 C); 0 for anything else.
char letterOfKind(int k);
// The field descriptor of a slot letter.
const char *descOf(char letter);
// The SSA kind a slot letter is read as.
SsaKind kindOfLetter(char letter);

// "eco/program/shapes/Record<RLE>" (`record`) or ".../Custom<RLE>"; for a layout of at most
// SmallFixedSlots slots the runtime's fixed class "eco/runtime/shape/Record<RLE>" / "Custom<RLE>".
std::string shapeClass(bool record, const std::string &letters);
// The key "R:<letters>" or "C:<letters>".
std::string layoutKey(bool record, const std::string &letters);
// "eco/runtime/shape/Tuple2<xy>" / "Tuple3<xyz>" for 2 or 3 letters.
std::string tupleClass(const std::string &letters);
// "eco/runtime/shape/Cons<x>".
std::string consClass(char letter);
// "eco/runtime/shape/Chunk<x>": a chunk view (plan 04, K7) extending Cons<x>, its run the elements
// a[off, end) of its backing `a`, then `next`; its head field is a[off], its tail field null while the
// run continues (Cons.tail() computes it).
std::string chunkClass(char letter);
// The descriptor of a Chunk<x>'s backing `a`: [J, [D, [I (code points) or [Ljava/lang/Object;.
const char *chunkArrayDesc(char letter);
// The array load of that backing (laload, daload, iaload, aaload).
Op chunkArrayLoad(char letter);

// The letters of the operands of a construct op, in order.
std::string operandLetters(mlir::Operation *op);
// The letters of a projection's `layout` attribute, or "" when it has none.
std::string layoutLetters(mlir::Operation *op);

// Every narrow record and constructor layout of the module with more than SmallFixedSlots slots
// (the smaller ones are runtime classes), as keys, sorted.
std::vector<std::string> collectLayoutKeys(mlir::ModuleOp module);

// Emits the class of `key` (values-and-shapes.md §2.4), not final when `open` (a hash-slotted subclass
// extends it). Returns "" or an error.
std::string emitShapeClass(ModuleBuilder &builder, const std::string &key, bool open = false);

// ----- Hash slots (JVM phase 5 H10; HEAP_090's analogue) -----
// A constructor built with `hash_slot` is an instance of "eco/program/shapes/Custom<RLE>$H", a
// subclass of its layout's class (shapeClass(false, letters): a program class, or for 1..3 slots the
// runtime's, which are not final for this) that implements eco/runtime/HashSlot with one int
// field `hashSlot` (0: not computed). Wide layouts (Rt.custom) have no slotted class: their hash_slot
// is ignored and a view of one is a plain wrapper.
std::string slottedClass(const std::string &letters);
// The letters of every narrow constructor layout the module builds with `hash_slot`, sorted.
std::vector<std::string> collectSlottedLayouts(mlir::ModuleOp module);
// Emits slottedClass(letters). Returns "" or an error.
std::string emitSlottedClass(ModuleBuilder &builder, const std::string &letters);

// Registers every class of `keys` with Shapes.register (values-and-shapes.md §3.2).
void emitRegistrations(MethodBuilder &cb, const std::vector<std::string> &keys);

} // namespace eco::jvm::shapes

#endif // ECO_JVM_ECOTOJVMSHAPES_H
