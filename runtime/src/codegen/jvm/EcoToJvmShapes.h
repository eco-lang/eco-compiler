//===- EcoToJvmShapes.h - per-layout shape classes (the eco -> jvm conversion) ===//
//
// On the JVM, an Int, Float or Char field of an Elm record or constructor can be
// stored without a box only if the object's class declares the field with a
// primitive type. This component decides which class an object belongs to, given
// the kinds of its fields, and generates those classes that belong to the program
// rather than to the runtime library.
//
// A field of a heap object is called a slot here. Its kind is written as a letter:
//
//   O   an object reference, for every value that is not one of the following. A
//       Bool is one of these, held as a `java.lang.Boolean`.
//   J   an Int, held as a long
//   D   a Float, held as a double
//   C   a Char, held as an int that is its code point
//
// The letters of an object's slots, in order, are its layout, and the layout
// decides the class. A constructor's tag is not part of the layout, so
// constructors with the same letters share a class. A constructor object that
// can keep its own hash belongs to a subclass of that class, described under
// "Hash slots" below. An object has at least one slot: the record `{}` and
// constructors without fields are constants of the runtime.
//
// A layout has two written forms. The layout key has every letter, after `R:` for
// a record or `C:` for a constructor, as in `R:JJDO`. The class name shortens a
// run of equal letters to the letter and a count, as in `RecordJ2DO`; "<RLE>"
// below stands for that form.
//
// How a record or constructor is represented depends on its number of slots:
//
//   1 to 3     A fixed class of the runtime, `eco/runtime/shape/Record<RLE>` or
//              `Custom<RLE>`.
//   4 to 125   A class generated for the program, `eco/program/shapes/Record<RLE>`
//              or `Custom<RLE>`, with the same kinds of members, if
//              `collectLayoutKeys` finds the layout in the program's module. An
//              object that a kernel builds in any other such layout has a class of
//              the runtime.
//   over 125   No class of its own. Such a layout is called wide. Compiled code
//              builds its objects with `Rt.record` and `Rt.custom` and reads them
//              through the accessors of the base classes `Record` and `Custom`.
//
// Tuples and list cells always use fixed classes of the runtime:
// `eco/runtime/shape/Tuple2<xy>`, `Tuple3<xyz>` and `Cons<x>`, where x, y and z
// are slot letters, and `Chunk<x>` for a view of a run of an array.
//
// Compiled code that knows a layout casts to its class and reads the fields
// directly. The object may have been built by a kernel, though, in Java code that
// was compiled without the program's classes. For the cast to succeed that code must
// use the program's class, so the program registers its generated classes by key with
// `eco.runtime.Shapes`. A layout of 4 to 125 slots therefore needs a class even if
// compiled code only reads it. `collectLayoutKeys` finds the layouts, and the
// registration must run before any Elm code does.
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

/// The largest number of slots of a record or constructor layout that can have a class of its own. A layout with more
/// is wide.
///
/// The JVM limits the parameters of a method to 255 units, of which a long or a double takes two and any other
/// parameter one. With this limit a class's constructor has room for the receiver, the tag and the fields, whatever
/// their kinds. The value must equal `MAX_TYPED_ARITY` of the Java class `eco.runtime.Shapes`, which is not checked
/// here.
constexpr size_t MaxTypedArity = 125;
/// The largest number of slots of a record or constructor layout whose class is one of the runtime's own. For such a
/// layout the program generates at most a slotted class, described under "Hash slots" below. The value must equal
/// `SMALL_SLOTS` of the Java class `eco.runtime.Shapes`, which is not checked here.
constexpr size_t SmallFixedSlots = 3;

/// The internal name, which is the full class name written with slashes, of the Java class that picks the classes of
/// the objects built by Java code, and with which the generated classes are registered.
constexpr const char *ShapesC = "eco/runtime/Shapes";

/// Returns the letter of the slot that holds a value of kind `k`.
///
/// An `I1` gives `O`, so it must be boxed before it is stored. An `I32` gives `C`, as if it were a Char.
char letterOf(SsaKind k);
/// Returns the letter for a slot kind as the eco dialect numbers it, for example in the attributes `layout` and
/// `slot_kinds`: `J` for 1, `D` for 2, `C` for 3, and `O` for 0 and any other number.
char letterOfKind(int k);
/// Returns the JVM descriptor of a field that is a slot with letter `letter`: `J`, `D`, `I` for `C`, and
/// `Ljava/lang/Object;` for `O` and any other character. The string is a constant that stays valid for the whole run.
const char *descOf(char letter);
/// Returns the kind of the value that reading a slot with letter `letter` gives: `I64` for `J`, `F64` for `D`, `I32`
/// for `C`, and `Ref` for `O` and any other character. A Bool is therefore read as a `Ref`, its box.
SsaKind kindOfLetter(char letter);

/// Returns the internal name of the class of a record, or if `record` is false of a constructor, with the slots
/// `letters`.
///
/// It is in `eco/runtime/shape/` if there are at most `SmallFixedSlots` slots, and otherwise in `eco/program/shapes/`.
/// There must be 1 to `MaxTypedArity` letters, which is not checked. A class in `eco/program/shapes/` exists only if it
/// is generated.
std::string shapeClass(bool record, const std::string &letters);
/// Returns the layout key of a record, or if `record` is false of a constructor, with the slots `letters`.
std::string layoutKey(bool record, const std::string &letters);
/// Returns the internal name of the runtime's class for a pair or triple with the slots `letters`, such as
/// `eco/runtime/shape/Tuple2JJ`. Runs of letters are not shortened. There must be 2 or 3 letters, which is not checked.
std::string tupleClass(const std::string &letters);
/// Returns the internal name of the runtime's class for a list cell whose head has the letter `letter`, such as
/// `eco/runtime/shape/ConsJ`.
std::string consClass(char letter);
/// Returns the internal name of the runtime's class for a chunk view whose elements have the letter `letter`, such as
/// `eco/runtime/shape/ChunkJ`.
///
/// A chunk view is a non-empty list whose first elements are a run of an array. It has the fields `a`, the array; `off`
/// and `end`, the index of the run's first element and one past that of its last; and `next`, the list after the run.
/// The class extends `consClass(letter)`, and the inherited `head` is `a[off]`. The inherited `tail` is null if the run
/// has more than one element, so the tail must be read with the method `Cons.tail()`.
std::string chunkClass(char letter);
/// Returns the descriptor of the field `a` of `chunkClass(letter)`: `[J`, `[D`, `[I` for the code points of `C`, and
/// `[Ljava/lang/Object;` for `O` and any other character. The string is a constant that stays valid for the whole run.
const char *chunkArrayDesc(char letter);
/// Returns the instruction that loads an element of an array of type `chunkArrayDesc(letter)`.
Op chunkArrayLoad(char letter);

/// Returns the letters of the operands of `op`, in order. For an op that constructs a record, a constructor or a tuple
/// this is the layout of the object. An operand whose type the JVM back end does not support gives `O`.
std::string operandLetters(mlir::Operation *op);
/// Returns the letters of the `layout` attribute of `op`, with which an op that reads a field may state the layout of
/// the object it reads. Returns an empty string if `op` has no such attribute.
std::string layoutLetters(mlir::Operation *op);

/// Returns the keys of the layouts for which the program needs a generated class, sorted and without repeats.
///
/// They are the record and constructor layouts of more than `SmallFixedSlots` and at most `MaxTypedArity` slots that
/// `module` mentions in one of three places: an op that constructs an object, by its operands; an op that reads a
/// field, by its `layout` attribute; and the module's `eco.type_table`. The table counts because kernels build values
/// from it, such as a program's flags, and the module may have no op that mentions their layouts. Type descriptors,
/// `eco.type_desc`, are not read, so they must have been turned into the table before. The table must have no bare
/// constructors of tagged unions, which is not checked.
std::vector<std::string> collectLayoutKeys(mlir::ModuleOp module);

/// Generates the class for the layout `key`, which must be one that `collectLayoutKeys` can return. Returns an empty
/// string, or a message that names the class if it fails.
///
/// The class is final unless `open` is true, which it must be if `emitSlottedClass` makes a subclass for the layout. It
/// extends `eco/runtime/Record` or `eco/runtime/Custom` and has these public members:
///
///   * the final fields `f0`, `f1` and so on, one for each slot, of the types that `descOf` gives;
///   * a constructor that takes the slots, for a constructor layout after the tag;
///   * the static method `create`, which takes the slots boxed in an `Object[]`, for a constructor layout after the
///     tag, and returns a new object;
///   * `arity`, `kind` and `get`, which give the number of slots, and the kind number and the boxed value of slot `i`.
///     The last two throw `IndexOutOfBoundsException` if there is no slot `i`;
///   * `getLong`, `getDouble` and `getChar`, each only if the layout has a slot of its kind. They read such a slot
///     without boxing. For any other index they call the base class's method, which unboxes what `get` returns and
///     throws if that is not a box of the right kind.
std::string emitShapeClass(ModuleBuilder &builder, const std::string &key, bool open = false);

// Hash slots
//
// An `eco.construct.custom` with the attribute `hash_slot` asks for an object that can keep its own hash. Such an
// object belongs to a subclass of its layout's class, called the slotted class here, with one more field for the hash.
// That field is not a slot in the sense of the layout: it has no letter, and `arity` does not count it. Code that casts
// to the layout's class accepts the object too. Wide layouts have no slotted class. For them `hash_slot` is ignored,
// and the object does not keep its hash.

/// Returns the internal name of the slotted class for constructors with the slots `letters`,
/// `eco/program/shapes/Custom<RLE>$H`.
///
/// The class is generated for the program even if its superclass, `shapeClass(false, letters)`, is one of the
/// runtime's. There must be 1 to `MaxTypedArity` letters, which is not checked.
std::string slottedClass(const std::string &letters);
/// Returns the layouts for which `module` needs a slotted class, as letters without the `C:` of a key, sorted and
/// without repeats. They are the layouts of 1 to `MaxTypedArity` slots that an `eco.construct.custom` with `hash_slot`
/// builds.
std::vector<std::string> collectSlottedLayouts(mlir::ModuleOp module);
/// Generates the class `slottedClass(letters)`. Returns an empty string, or a message that names the class if it fails.
///
/// The class is final and has a constructor with the parameters of its superclass's. It implements
/// `eco/runtime/HashSlot` with a public int field `hashSlot`, which is 0 until a hash is stored. If the superclass is a
/// generated one, it must be generated with `open` set. `emitRegistrations` does not register slotted classes.
std::string emitSlottedClass(ModuleBuilder &builder, const std::string &letters);

/// Appends code to the method `cb` that registers the generated class of each layout in `keys` with
/// `eco.runtime.Shapes`, in the order given.
///
/// The keys must be ones for which `emitShapeClass` makes a class. The code must run before any Elm code does. It
/// leaves nothing on the stack. An error is recorded in `cb`.
void emitRegistrations(MethodBuilder &cb, const std::vector<std::string> &keys);

} // namespace eco::jvm::shapes

#endif // ECO_JVM_ECOTOJVMSHAPES_H
