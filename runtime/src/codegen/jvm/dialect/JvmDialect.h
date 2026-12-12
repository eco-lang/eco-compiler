//===- JvmDialect.h - the `jvm` MLIR dialect --------------------------------===//
//
// The `jvm` dialect: JVM classes, fields and methods as ops, and one op per JVM
// instruction (plans/jvm-phase3-00-master.md F1-F3). Including this header gives
// the dialect class (eco::jvm::ir::JvmDialect), its types (RefType, ArrayType,
// UninitType), its enums, the SimpleInsn interface, every op class, and the
// helpers below that relate MLIR types to JVM descriptors.
//
// The dialect needs only MLIR core and the std-only class-file library
// (ClassFile.h, CodeBuilder.h), whose descriptor parser and Op enum it shares.
// README.md in this directory describes the two forms, the op families and the
// verifier rules; JvmEmitter.h turns stack-form classes into class files.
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

// ========== Type predicates (also used by the ODS type constraints) ==========

/**
 * The element kinds of the table-generated array instructions.
 */
enum class ElemKind {
    Int,           // i32 ([I).
    Long,          // i64 ([J).
    Float,         // f32 ([F).
    Double,        // f64 ([D).
    Ref,           // A reference or an array ([L... or [[...).
    ByteOrBoolean, // i8 or i1 ([B or [Z): baload and bastore take both.
    Char,          // ui16 ([C).
    Short,         // i16 ([S).
};

// True for !jvm.ref and !jvm.array.
bool isReference(mlir::Type t);
// True for a type an operand, a result, a local or a field can have: i32, i64, f32, f64 or a
// reference.
bool isValueType(mlir::Type t);
// True for a category-1 operand-stack value: i32, f32, a reference or !jvm.uninit.
bool isCategory1(mlir::Type t);
// True for a type an array element can have: a value type, or i1, i8, ui16, i16.
bool isArrayElementType(mlir::Type t);
// True for an array whose element kind is `kind`.
bool isArrayOf(mlir::Type t, ElemKind kind);
// True for !jvm.ref<class_name>.
bool isRefTo(mlir::Type t, llvm::StringRef class_name);

// ========== Types and descriptors ==========

// The computational type of a value type (Int for i32, Ref for references), or nullopt.
std::optional<JType> computationalType(mlir::Type t);
// The field descriptor of a value or array-element type ("J", "Z" for i1, "Ljava/lang/Object;",
// "[J"), or "" if `t` has none.
std::string descriptorOf(mlir::Type t);
// The CONSTANT_Class name of a reference type: the internal name of a !jvm.ref or !jvm.uninit,
// the descriptor of an array ("[J"); "" otherwise.
std::string classConstantOf(mlir::Type t);
// The type of a field descriptor as an array element (`Z` gives i1, `C` ui16), or null on a
// malformed descriptor. `rest`, when given, receives the text after the descriptor.
mlir::Type elementTypeFromDescriptor(mlir::MLIRContext *ctx, llvm::StringRef desc,
                                     llvm::StringRef *rest = nullptr);
// The type of a value of a field descriptor (`Z`, `B`, `C`, `S` and `I` give i32), or null on a
// malformed descriptor or one with text after it.
mlir::Type valueTypeFromDescriptor(mlir::MLIRContext *ctx, llvm::StringRef desc);
// The type a CONSTANT_Class names: an array for "[...", else !jvm.ref; null if malformed.
mlir::Type typeFromClassConstant(mlir::MLIRContext *ctx, llvm::StringRef name);
// The value type of one element of a parsed method descriptor; null for Void.
mlir::Type typeOfDescType(mlir::MLIRContext *ctx, const DescType &d);

/**
 * Parsed method descriptor with MLIR types.
 */
struct MethodTypes {
    std::vector<mlir::Type> params; // Parameter types, receiver excluded.
    mlir::Type result;              // Result type; null for V.
};

// Parses a method descriptor into MLIR types. On a malformed descriptor returns nullopt and sets
// `error` (when given) to the parser's message.
std::optional<MethodTypes> parseMethodTypes(mlir::MLIRContext *ctx, llvm::StringRef desc,
                                            std::string *error = nullptr);

// ========== Assignability ==========

// Whether a value of type `from` may be used where `to` is expected (an operand, a stored local,
// a returned value): equal types; any reference to java/lang/Object; arrays to
// java/lang/Cloneable and java/io/Serializable; arrays of references element-wise; and a class
// of the module (jvm.class) to any class or interface reached through its declared superclasses
// and interfaces. A class outside the module has an unknown hierarchy and is trusted, except
// java/lang/Object, which is assignable only to itself. `scope` is the op whose module holds the
// classes (may be null: no module classes).
bool isAssignable(mlir::Type from, mlir::Type to, mlir::Operation *scope);

// The jvm.class named `name` in the module enclosing `scope`, or null.
mlir::Operation *lookupModuleClass(mlir::Operation *scope, llvm::StringRef name);

} // namespace eco::jvm::ir

#include "JvmInterfaces.h.inc"

#define GET_OP_CLASSES
#include "JvmOps.h.inc"

namespace eco::jvm::ir {

// The jvm.method enclosing `op`, or null (an op being converted inside a func.func).
MethodOp enclosingMethod(mlir::Operation *op);

} // namespace eco::jvm::ir

#endif // ECO_JVM_DIALECT_JVMDIALECT_H
