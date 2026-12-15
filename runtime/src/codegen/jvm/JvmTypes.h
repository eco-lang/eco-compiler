//===- JvmTypes.h - Eco SSA types on the JVM --------------------------------===//
//
// The JVM representation model of plans/jvm-backend-00-master.md D4, as the
// lowering uses it: one SsaKind per MLIR type that may appear on a value, its
// computational type in a method and at calls (long, double, int, int,
// reference), its descriptor letter, and the runtime helpers that box it into
// and unbox it from a heap slot (java.lang.Long, Double, eco.runtime.ElmChar,
// Boolean).
//
// An i32 is boxed as an ElmChar: in eco an i32 that crosses into a heap or
// closure slot, or into !eco.value through eco.box, is always a Char (tags are
// i32 too, but never leave SSA).
//
//===----------------------------------------------------------------------===//

#ifndef ECO_JVM_JVMTYPES_H
#define ECO_JVM_JVMTYPES_H

#include "ClassFile.h"

#include "mlir/IR/Types.h"

#include <optional>
#include <string>

namespace eco::jvm {

/**
 * How an MLIR type is held in a JVM method (D4).
 */
enum class SsaKind : u8 {
    I64, // Int: long.
    F64, // Float: double.
    I32, // Char, tag, or a bytes span cursor (JVM_SPAN_001): int.
    I1,  // Bool in SSA: int 0/1.
    Ref, // !eco.value and every SSA aggregate: java.lang.Object.
};

// The kind of `t`, or nullopt for a type the JVM backend does not support (any integer width
// other than 1, 32 and 64, any float other than f64, span cursors other than the bytes family's u8
// cursor, which is an int position (JVM_SPAN_001), foreign types).
std::optional<SsaKind> ssaKind(mlir::Type t);

// The computational type of a kind.
JType jtypeOf(SsaKind k);

// The field/method descriptor of a kind: "J", "D", "I", "I" or "Ljava/lang/Object;".
const char *descOf(SsaKind k);

// The MLIR type printed, for messages.
std::string typeStr(mlir::Type t);

// Internal names of the runtime classes the lowering references.
namespace rt {
constexpr const char *Object = "java/lang/Object";
constexpr const char *String = "java/lang/String";
constexpr const char *Rt = "eco/runtime/Rt";
constexpr const char *Closure = "eco/runtime/Closure";
constexpr const char *Custom = "eco/runtime/Custom";
constexpr const char *Record = "eco/runtime/Record";
constexpr const char *Cons = "eco/runtime/Cons";
// A chunk view (plan 04, K7): a Cons over a run of a typed backing array (run(), next(), viewAt(k)).
constexpr const char *ListChunk = "eco/runtime/ListChunk";
constexpr const char *Tuple2 = "eco/runtime/Tuple2";
constexpr const char *Tuple3 = "eco/runtime/Tuple3";
constexpr const char *Empty = "eco/runtime/Empty";
constexpr const char *EcoMain = "eco/runtime/EcoMain";
constexpr const char *TypeTable = "eco/runtime/TypeTable";
constexpr const char *ObjDesc = "Ljava/lang/Object;";
constexpr const char *ObjArrDesc = "[Ljava/lang/Object;";
} // namespace rt

} // namespace eco::jvm

#endif // ECO_JVM_JVMTYPES_H
