//===- JvmTypes.h - Eco SSA types on the JVM --------------------------------===//
//
// An Elm program reaches the JVM back end as MLIR, whose types say nothing about
// the JVM. This component decides how a JVM method normally holds a value of
// each MLIR type. It also names many of the runtime classes that generated code
// refers to.
//
// A value is normally held in one of five ways, its `SsaKind`: as a long, a
// double, an int that is a number, an int that is a condition such as a Bool, or
// an object reference. An exception is a list that a loop walks, which may be
// held as a reference and an index. A type without a kind is one the back end
// does not support.
//
// A kind describes a value in a method. Where an object is needed instead, the
// lowering boxes the value. Each kind but `Ref` has its own box:
//
//   `I64`   `java.lang.Long`
//   `F64`   `java.lang.Double`
//   `I32`   `eco.runtime.ElmChar`
//   `I1`    `java.lang.Boolean`, only ever `TRUE` or `FALSE`
//   `Ref`   none, as the value is an object already
//
// MLIR's `i32` is the type of an Elm Char, but also of internal numbers such as
// constructor tags, and neither the type nor the kind tells them apart. An
// `I32` that is boxed, stored in a field of a heap object or captured by a
// closure is taken to be a Char, so no other `I32` may be put to those uses.
//
//===----------------------------------------------------------------------===//

#ifndef ECO_JVM_JVMTYPES_H
#define ECO_JVM_JVMTYPES_H

#include "ClassFile.h"

#include "mlir/IR/Types.h"

#include <optional>
#include <string>

namespace eco::jvm {

/// The way a JVM method normally holds an SSA value.
///
/// This is finer than `JType`, the JVM's own division: `I32` and `I1` are both ints to the JVM, but they are boxed
/// differently.
enum class SsaKind : u8 {
    I64, ///< A long, such as an Elm Int.
    F64, ///< A double, such as an Elm Float.
    I32, ///< An int: a Char's code point, an internal number such as a constructor tag, or a position in some bytes.
    I1,  ///< An int that is 0 or 1: a Bool or another condition.
    Ref, ///< An object: an `!eco.value`, or a tuple, record, constructor or list cell, held as its heap object.
};

/// Returns the kind of a value of type `t`, or `std::nullopt` if the JVM back end does not support the type or `t` is
/// null.
///
/// The supported types are the integers of 1, 32 and 64 bits, `f64`, `!eco.value`, `!eco.tuple2`, `!eco.tuple3`,
/// `!eco.record`, `!eco.custom`, `!eco.cons`, and the `!eco.span.cursor` of family `bytes` and element `u8`. In MLIR
/// that cursor is a position in a run of bytes together with the run's end. On the JVM it is an `I32`, the position
/// alone. A closure environment, `!eco.closure_env`, is not supported.
std::optional<SsaKind> ssaKind(mlir::Type t);

/// Returns the JVM's own type for a value of kind `k`: `Long`, `Double`, `Int` or `Ref`.
JType jtypeOf(SsaKind k);

/// Returns the descriptor of a field, parameter or result that holds a value of kind `k` unboxed: `J`, `D`, `I`, or
/// `Ljava/lang/Object;` for a `Ref`. The string is a constant that stays valid for the whole run.
const char *descOf(SsaKind k);

/// Returns `t` as MLIR prints it, for use in messages, or `<null type>` if `t` is null.
std::string typeStr(mlir::Type t);

/// Classes that generated code refers to, by internal name, and two descriptors made from `java/lang/Object`. The
/// `eco/runtime` classes are written in Java. The list is not complete: other files of the lowering name further
/// classes themselves.
namespace rt {
/// The root of all Java classes, and the declared type that `descOf` gives a `Ref`.
constexpr const char *Object = "java/lang/Object";
/// Java's own string class, which is the type of text constants. Non-empty Elm String literals are made from them.
constexpr const char *String = "java/lang/String";
/// The class of general helpers, such as the static methods that box and unbox values.
constexpr const char *Rt = "eco/runtime/Rt";
/// The base class of function values.
constexpr const char *Closure = "eco/runtime/Closure";
/// The base class of the objects that hold a constructor's fields.
constexpr const char *Custom = "eco/runtime/Custom";
/// The base class of records that have fields.
constexpr const char *Record = "eco/runtime/Record";
/// The base class of list nodes: single cells and chunk views.
constexpr const char *Cons = "eco/runtime/Cons";
/// The interface of a chunk view, which is a `Cons` whose elements come from a run of an array and are followed by
/// another list, which may be empty. As an interface, it is called with `invokeinterface`, unlike the classes here.
constexpr const char *ListChunk = "eco/runtime/ListChunk";
/// The base class of pairs.
constexpr const char *Tuple2 = "eco/runtime/Tuple2";
/// The base class of triples.
constexpr const char *Tuple3 = "eco/runtime/Tuple3";
/// The class whose only instance, in its field `INSTANCE`, stands for `()`, `{}`, `[]` and `""`, among others.
constexpr const char *Empty = "eco/runtime/Empty";
/// The class whose `run` method starts the program.
constexpr const char *EcoMain = "eco/runtime/EcoMain";
/// The class whose `register` method takes the description of the program's types.
constexpr const char *TypeTable = "eco/runtime/TypeTable";
/// The descriptor of an `Object`.
constexpr const char *ObjDesc = "Ljava/lang/Object;";
/// The descriptor of an `Object[]`.
constexpr const char *ObjArrDesc = "[Ljava/lang/Object;";
} // namespace rt

} // namespace eco::jvm

#endif // ECO_JVM_JVMTYPES_H
