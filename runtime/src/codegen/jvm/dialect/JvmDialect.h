//===- JvmDialect.h - the `jvm` MLIR dialect --------------------------------===//
//
// A compiler that produces JVM class files can check and rewrite them as MLIR
// if the JVM's classes and instructions exist as MLIR operations. The `jvm`
// dialect provides those operations, and this header makes it available to C++:
// the dialect class, its types, enums and operations and the `SimpleInsn` op
// interface, all generated from JvmDialect.td and JvmOps.td, and the functions
// below. An op that has the `SimpleInsn` interface is an instruction that is
// only an opcode, and the interface gives that opcode and the kinds of its
// operands and results. Most of the functions classify MLIR types or relate
// them to the way a class file names types. `isAssignable` decides whether a
// value of one type may stand where another is expected.
//
// A class, a field and a method are each one op, and so is each JVM
// instruction the dialect covers. A method body takes one of two forms. In SSA
// form, an op's operands are ordinary MLIR values. In stack form, they are the
// top of the JVM's operand stack, and local variables are explicit. Stack form
// is what JvmEmitter.h turns into class files.
//
// MLIR types stand for JVM types as follows. A class is named by its internal
// name, which has slashes, such as `java/lang/Object`. A descriptor is the
// class file's own spelling of a type.
//
//   MLIR type                      descriptor    JVM type
//   i32, i64, f32, f64             I, J, F, D    int, long, float, double
//   !jvm.ref<"java/lang/Object">   L...;         reference to a class instance
//   !jvm.array<T>                  [...          array with elements of type T
//   i1, i8, ui16, i16              Z, B, C, S    boolean, byte, char, short
//   !jvm.uninit<"C">               none          object of class C whose
//                                                constructor has not run
//
// In SSA form, an `!jvm.uninit` value must be used exactly once, as the receiver
// of a `jvm.invokespecial_init`.
//
// The JVM computes with ints and has no narrower values: a boolean, byte, char
// or short is an int once it is out of an array or a field. The four narrow
// types therefore occur only as the element types of arrays. That is why a
// descriptor can be read in two ways, by `elementTypeFromDescriptor`, which
// keeps the narrow types, and by `valueTypeFromDescriptor`, which gives i32 for
// them.
//
// The enums `ir::Cond` and `ir::RefKind` are not the enums of the same names in
// `eco::jvm`. `JvmSsaBuilder` converts both by number, and `JvmEmitter` converts
// `RefKind` by number, so the numbers must stay equal.
//
// A `ctx` parameter of the functions below must not be null.
//
// Besides MLIR, the dialect needs only the class-file library (ClassFile.h and
// CodeBuilder.h), whose descriptor parser and `Op` enum it uses. The verifiers
// of the operations are in JvmOps.cpp.
//
//===----------------------------------------------------------------------===//

#ifndef ECO_JVM_DIALECT_JVMDIALECT_H
#define ECO_JVM_DIALECT_JVMDIALECT_H

#include "ClassFile.h"
#include "CodeBuilder.h"

#include "mlir/Bytecode/BytecodeOpInterface.h"
#include "mlir/IR/BuiltinOps.h"
#include "mlir/IR/BuiltinTypes.h"
#include "mlir/IR/Dialect.h"
#include "mlir/IR/OpDefinition.h"
#include "mlir/IR/OpImplementation.h"
#include "mlir/IR/SymbolTable.h"
#include "mlir/Interfaces/ControlFlowInterfaces.h"
#include "mlir/Interfaces/SideEffectInterfaces.h"

#include <optional>
#include <string>

#include "JvmDialect.h.inc"
#include "JvmEnums.h.inc"

#define GET_TYPEDEF_CLASSES
#include "JvmTypes.h.inc"

namespace eco::jvm::ir {

// ========== Type predicates (most are also used by the type constraints in JvmDialect.td) ==========

/// The kinds of array element that the JVM's array load and store instructions tell apart.
enum class ElemKind {
    Int,
    Long,
    Float,
    Double,
    Ref,           ///< A reference to a class instance or to another array.
    ByteOrBoolean, ///< `i8` or `i1`: `baload` and `bastore` serve both.
    Char,          ///< `ui16`.
    Short,         ///< `i16`.
};

/// Returns whether `t` is `!jvm.ref` or `!jvm.array`. An `!jvm.uninit` is not a reference in this sense.
bool isReference(mlir::Type t);
/// Returns whether `t` is the type of a complete JVM value: `i32`, `i64`, `f32`, `f64` or a reference. The narrow
/// integer types and `!jvm.uninit` are not.
bool isValueType(mlir::Type t);
/// Returns whether a value of type `t` takes one slot of the operand stack, which the JVM calls category 1: `i32`,
/// `f32`, a reference or `!jvm.uninit`. An `i64` or `f64` takes two.
bool isCategory1(mlir::Type t);
/// Returns whether an array can have elements of type `t`: a value type, or one of `i1`, `i8`, `ui16` and `i16`.
bool isArrayElementType(mlir::Type t);
/// Returns whether `t` is an array whose elements are of kind `kind`.
bool isArrayOf(mlir::Type t, ElemKind kind);
/// Returns whether `t` is an `!jvm.ref` to exactly the class with internal name `class_name`. Subclasses do not count.
bool isRefTo(mlir::Type t, llvm::StringRef class_name);

// ========== Types and descriptors ==========

/// Returns the kind of value that JVM instructions see in a value of type `t`: `Ref` for a reference or `!jvm.uninit`,
/// and the matching number kind for `i32`, `i64`, `f32` and `f64`. Any other type, the narrow integers included, gives
/// `std::nullopt`.
std::optional<JType> computationalType(mlir::Type t);
/// Returns the field descriptor of a value type or an array element type, such as `J`, `Z` for `i1`,
/// `Ljava/lang/Object;` or `[J`. Any other type, `!jvm.uninit` included, gives an empty string.
std::string descriptorOf(mlir::Type t);
/// Returns the name by which a class constant (`CONSTANT_Class`) of a class file refers to `t`: the internal name of
/// the class for `!jvm.ref` and `!jvm.uninit`, and the descriptor for an array, such as `[J`. Any other type gives an
/// empty string.
std::string classConstantOf(mlir::Type t);
/// Returns the type that the field descriptor at the start of `desc` has as an array element, so that `Z` gives `i1`
/// and `C` gives `ui16`. Returns a null type if `desc` does not start with a well-formed descriptor.
///
/// Text after the descriptor is not an error. If `rest` is not null, it is set to that text, or left unchanged on
/// failure. It refers to the characters of `desc` and is valid only as long as they are.
mlir::Type elementTypeFromDescriptor(mlir::MLIRContext *ctx, llvm::StringRef desc,
                                     llvm::StringRef *rest = nullptr);
/// Returns the type of a value described by the field descriptor `desc`, so that `Z`, `B`, `C`, `S` and `I` all give
/// `i32`. The elements of an array keep their narrow type. Returns a null type if `desc` is malformed or has text after
/// the descriptor.
mlir::Type valueTypeFromDescriptor(mlir::MLIRContext *ctx, llvm::StringRef desc);
/// Returns the type that `name` refers to in a class constant: an array if it starts with `[`, as a descriptor does,
/// and otherwise an `!jvm.ref` to the class with that internal name. Returns a null type if `name` is malformed.
mlir::Type typeFromClassConstant(mlir::MLIRContext *ctx, llvm::StringRef name);
/// Returns the type of a value described by `d`, one parameter or result of a parsed descriptor. Returns a null type
/// for `Void`, and for a `Ref` whose `ref_class` is malformed.
mlir::Type typeOfDescType(mlir::MLIRContext *ctx, const DescType &d);

/// The parameters and result of a method as MLIR value types.
struct MethodTypes {
    std::vector<mlir::Type> params; ///< Without the receiver, which a descriptor does not mention.
    mlir::Type result;              ///< Null if the method returns nothing.
};

/// Parses a method descriptor, such as `(IJ)V`, into MLIR types, reading each type as `valueTypeFromDescriptor` does.
///
/// Returns `std::nullopt` if `desc` is malformed or its parameters take more than 255 slots, a long or a double taking
/// two. If `error` is not null, it is then set to a message for a person to read. It is left unchanged on success.
std::optional<MethodTypes> parseMethodTypes(mlir::MLIRContext *ctx, llvm::StringRef desc,
                                            std::string *error = nullptr);

// ========== Assignability ==========

/// Returns whether a value of type `from` may stand where `to` is expected, by the rules below. A reference that is
/// refused needs a `jvm.checkcast` first. The operands of `jvm.goto` follow a stricter rule, not checked here.
///
/// Equal types are assignable. Otherwise both must be references, and these are:
///
///   * any reference to `java/lang/Object`;
///   * an array to `java/lang/Cloneable` or `java/io/Serializable`;
///   * an array of references to another, if the element types are assignable;
///   * a class to another class or interface, as far as the module shows.
///
/// For the last rule, `scope` gives the module: it is the module op, or an op inside it. Only a class with a
/// `jvm.class` op in that module has a known hierarchy. It is assignable to what its declared superclasses and
/// interfaces lead to. It is also assignable to any class if its chain of superclasses leaves the module at a class
/// other than `java/lang/Object`, because the hierarchy is unknown from there. An interface from outside the module
/// counts only as itself, not for the interfaces it may extend. A path is given up after about 64 steps, and then
/// does not make the class assignable.
///
/// A class not in the module is trusted: it is assignable to any class. The exception is `java/lang/Object`, which is
/// assignable only to itself. If `scope` is null or not in a module, every class counts as not in the module.
bool isAssignable(mlir::Type from, mlir::Type to, mlir::Operation *scope);

/// Returns the `jvm.class` op with internal name `name` in the module that `scope` is or lies in. Returns null if
/// there is none, if `scope` is null, or if it is in no module, as when a class has been detached from its module.
/// The pointer is valid until the op is erased. Each call may scan every op at the top level of the module.
mlir::Operation *lookupModuleClass(mlir::Operation *scope, llvm::StringRef name);

} // namespace eco::jvm::ir

#include "JvmInterfaces.h.inc"

#define GET_OP_CLASSES
#include "JvmOps.h.inc"

namespace eco::jvm::ir {

/// Returns the nearest `jvm.method` that `op` lies in, not counting `op` itself, or a null op if there is none. `op`
/// must not be null. The result is a handle on the op, valid until the op is erased.
MethodOp enclosingMethod(mlir::Operation *op);

} // namespace eco::jvm::ir

#endif // ECO_JVM_DIALECT_JVMDIALECT_H
