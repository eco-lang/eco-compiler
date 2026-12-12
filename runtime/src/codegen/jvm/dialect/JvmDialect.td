//===- JvmDialect.td - the `jvm` dialect: dialect, types, enums ---*- tablegen -*-===//
//
// The `jvm` dialect models JVM bytecode (plans/jvm-phase3-00-master.md F1-F3;
// design_docs/jvm-backend/research3/RB-jvm-dialect.md). This file holds the
// dialect, its three types, the enums and the interface of the table-generated
// instructions; the ops are in JvmOps.td. README.md in this directory describes
// the two forms, every op family and the verifier rules.
//
//===----------------------------------------------------------------------===//

#ifndef ECO_JVM_DIALECT_TD
#define ECO_JVM_DIALECT_TD

include "mlir/IR/OpBase.td"
include "mlir/IR/AttrTypeBase.td"
include "mlir/IR/EnumAttr.td"
include "mlir/IR/SymbolInterfaces.td"
include "mlir/Interfaces/SideEffectInterfaces.td"
include "mlir/Interfaces/ControlFlowInterfaces.td"

def Jvm_Dialect : Dialect {
  let name = "jvm";
  let cppNamespace = "::eco::jvm::ir";
  let summary = "JVM bytecode: classes, fields, methods and one op per instruction";
  let description = [{
    A method is in SSA form (free SSA, block arguments as phis) or in stack
    form (`stack` on the method: every op is one JVM instruction, its operands
    are the top of the operand stack, locals are explicit). The emitter
    (JvmEmitter.h) accepts stack form only and makes one CodeBuilder call per
    op. See runtime/src/codegen/jvm/dialect/README.md.
  }];
  let useDefaultTypePrinterParser = 1;
  // Checks the `jvm.main_class` module attribute.
  let hasOperationAttrVerify = 1;
  // Strict properties (LLVM's default since 24): every custom assembly format
  // below names each inherent attribute; `attr-dict` prints only discardable ones.
}

//===----------------------------------------------------------------------===//
// Types
//===----------------------------------------------------------------------===//

class Jvm_Type<string name, string typeMnemonic, list<Trait> traits = []>
    : TypeDef<Jvm_Dialect, name, traits> {
  let mnemonic = typeMnemonic;
}

def Jvm_RefType : Jvm_Type<"Ref", "ref"> {
  let summary = "a reference to an instance of a class";
  let description = [{
    `!jvm.ref<"java/lang/String">`: a reference whose static class is the
    named class (internal name, `/`-separated). Null has every reference type.
  }];
  let parameters = (ins StringRefParameter<"internal class name">:$className);
  let assemblyFormat = "`<` $className `>`";
  let genVerifyDecl = 1;
}

def Jvm_ArrayType : Jvm_Type<"Array", "array"> {
  let summary = "a JVM array";
  let description = [{
    `!jvm.array<T>`: an array whose element type is T. T is a value type
    (`i32`, `i64`, `f32`, `f64`, a reference or an array) or one of the
    narrow element types that exist only in arrays and descriptors: `i1`
    (boolean, `Z`), `i8` (byte, `B`), `ui16` (char, `C`), `i16` (short, `S`).
  }];
  let parameters = (ins "::mlir::Type":$elementType);
  let assemblyFormat = "`<` $elementType `>`";
  let genVerifyDecl = 1;
}

def Jvm_UninitType : Jvm_Type<"Uninit", "uninit"> {
  let summary = "an object whose constructor has not run";
  let description = [{
    `!jvm.uninit<"C">`: the result of `jvm.new` (and the receiver of an
    instance `<init>` of C before its super or this constructor call). Only
    `jvm.dup` and `jvm.invokespecial_init` take it.
  }];
  let parameters = (ins StringRefParameter<"internal class name">:$className);
  let assemblyFormat = "`<` $className `>`";
  let genVerifyDecl = 1;
}

//===----------------------------------------------------------------------===//
// Type constraints
//===----------------------------------------------------------------------===//

class Jvm_TypePred<string body> : CPred<"::eco::jvm::ir::" # body>;

def Jvm_AnyRef : Type<Jvm_TypePred<"isReference($_self)">, "JVM reference (!jvm.ref or !jvm.array)">;
def Jvm_AnyArray : Type<CPred<"::llvm::isa<::eco::jvm::ir::ArrayType>($_self)">, "JVM array">;
def Jvm_Value : Type<Jvm_TypePred<"isValueType($_self)">,
                     "JVM value (i32, i64, f32, f64 or a reference)">;
def Jvm_StackValue : Type<Or<[Jvm_TypePred<"isValueType($_self)">,
                              CPred<"::llvm::isa<::eco::jvm::ir::UninitType>($_self)">]>,
                          "JVM operand-stack value (a value or !jvm.uninit)">;
def Jvm_Cat1Value : Type<Jvm_TypePred<"isCategory1($_self)">,
                         "category-1 JVM value (i32, f32, a reference or !jvm.uninit)">;

// Arrays by element kind, for the table-generated array instructions.
class Jvm_ArrayOf<string pred, string what>
    : Type<Jvm_TypePred<"isArrayOf($_self, ::eco::jvm::ir::ElemKind::" # pred # ")">,
           "!jvm.array of " # what>;
def Jvm_IntArray : Jvm_ArrayOf<"Int", "i32">;
def Jvm_LongArray : Jvm_ArrayOf<"Long", "i64">;
def Jvm_FloatArray : Jvm_ArrayOf<"Float", "f32">;
def Jvm_DoubleArray : Jvm_ArrayOf<"Double", "f64">;
def Jvm_RefArray : Jvm_ArrayOf<"Ref", "references">;
def Jvm_ByteArray : Jvm_ArrayOf<"ByteOrBoolean", "i8 or i1">;
def Jvm_CharArray : Jvm_ArrayOf<"Char", "ui16">;
def Jvm_ShortArray : Jvm_ArrayOf<"Short", "i16">;

// Fixed result types that the parser can infer.
def Jvm_StringRef : Type<Jvm_TypePred<"isRefTo($_self, \"java/lang/String\")">, "!jvm.ref<\"java/lang/String\">">,
    BuildableType<"::eco::jvm::ir::RefType::get($_builder.getContext(), \"java/lang/String\")">;
def Jvm_ClassRef : Type<Jvm_TypePred<"isRefTo($_self, \"java/lang/Class\")">, "!jvm.ref<\"java/lang/Class\">">,
    BuildableType<"::eco::jvm::ir::RefType::get($_builder.getContext(), \"java/lang/Class\")">;
def Jvm_MethodHandleRef
    : Type<Jvm_TypePred<"isRefTo($_self, \"java/lang/invoke/MethodHandle\")">,
           "!jvm.ref<\"java/lang/invoke/MethodHandle\">">,
      BuildableType<"::eco::jvm::ir::RefType::get($_builder.getContext(), \"java/lang/invoke/MethodHandle\")">;
def Jvm_MethodTypeRef
    : Type<Jvm_TypePred<"isRefTo($_self, \"java/lang/invoke/MethodType\")">,
           "!jvm.ref<\"java/lang/invoke/MethodType\">">,
      BuildableType<"::eco::jvm::ir::RefType::get($_builder.getContext(), \"java/lang/invoke/MethodType\")">;

//===----------------------------------------------------------------------===//
// Enums
//===----------------------------------------------------------------------===//

// The condition of `jvm.if`, `jvm.if_icmp` and `jvm.if_acmp` (CodeBuilder's Cond).
def Jvm_Cond : I32EnumAttr<"Cond", "branch condition", [
    I32EnumAttrCase<"eq", 0>, I32EnumAttrCase<"ne", 1>, I32EnumAttrCase<"lt", 2>,
    I32EnumAttrCase<"ge", 3>, I32EnumAttrCase<"gt", 4>, I32EnumAttrCase<"le", 5>]> {
  let cppNamespace = "::eco::jvm::ir";
}

// The reference_kind of a CONSTANT_MethodHandle (JVMS table 5.4.3.5-A; ClassFile.h RefKind).
def Jvm_RefKind : I32EnumAttr<"RefKind", "method handle kind", [
    I32EnumAttrCase<"getfield", 1>, I32EnumAttrCase<"getstatic", 2>,
    I32EnumAttrCase<"putfield", 3>, I32EnumAttrCase<"putstatic", 4>,
    I32EnumAttrCase<"invokevirtual", 5>, I32EnumAttrCase<"invokestatic", 6>,
    I32EnumAttrCase<"invokespecial", 7>, I32EnumAttrCase<"newinvokespecial", 8>,
    I32EnumAttrCase<"invokeinterface", 9>]> {
  let cppNamespace = "::eco::jvm::ir";
}

// Access flags (JVMS tables 4.1-B, 4.5-A, 4.6-A). Three enums because the same
// bit means different things on classes, fields and methods (0x20 is ACC_SUPER
// on a class and ACC_SYNCHRONIZED on a method).
def Jvm_ClassAccess : I32BitEnumAttr<"ClassAccess", "class access flags", [
    I32BitEnumAttrCaseNone<"None", "none">,
    I32BitEnumAttrCaseBit<"Public", 0, "public">, I32BitEnumAttrCaseBit<"Final", 4, "final">,
    I32BitEnumAttrCaseBit<"Super", 5, "super">, I32BitEnumAttrCaseBit<"Interface", 9, "interface">,
    I32BitEnumAttrCaseBit<"Abstract", 10, "abstract">, I32BitEnumAttrCaseBit<"Synthetic", 12, "synthetic">,
    I32BitEnumAttrCaseBit<"Annotation", 13, "annotation">, I32BitEnumAttrCaseBit<"Enum", 14, "enum">]> {
  let cppNamespace = "::eco::jvm::ir";
  let printBitEnumQuoted = 0;
}
def Jvm_FieldAccess : I32BitEnumAttr<"FieldAccess", "field access flags", [
    I32BitEnumAttrCaseNone<"None", "none">,
    I32BitEnumAttrCaseBit<"Public", 0, "public">, I32BitEnumAttrCaseBit<"Private", 1, "private">,
    I32BitEnumAttrCaseBit<"Protected", 2, "protected">, I32BitEnumAttrCaseBit<"Static", 3, "static">,
    I32BitEnumAttrCaseBit<"Final", 4, "final">, I32BitEnumAttrCaseBit<"Volatile", 6, "volatile">,
    I32BitEnumAttrCaseBit<"Transient", 7, "transient">, I32BitEnumAttrCaseBit<"Synthetic", 12, "synthetic">,
    I32BitEnumAttrCaseBit<"Enum", 14, "enum">]> {
  let cppNamespace = "::eco::jvm::ir";
  let printBitEnumQuoted = 0;
}
def Jvm_MethodAccess : I32BitEnumAttr<"MethodAccess", "method access flags", [
    I32BitEnumAttrCaseNone<"None", "none">,
    I32BitEnumAttrCaseBit<"Public", 0, "public">, I32BitEnumAttrCaseBit<"Private", 1, "private">,
    I32BitEnumAttrCaseBit<"Protected", 2, "protected">, I32BitEnumAttrCaseBit<"Static", 3, "static">,
    I32BitEnumAttrCaseBit<"Final", 4, "final">, I32BitEnumAttrCaseBit<"Synchronized", 5, "synchronized">,
    I32BitEnumAttrCaseBit<"Bridge", 6, "bridge">, I32BitEnumAttrCaseBit<"Varargs", 7, "varargs">,
    I32BitEnumAttrCaseBit<"Native", 8, "native">, I32BitEnumAttrCaseBit<"Abstract", 10, "abstract">,
    I32BitEnumAttrCaseBit<"Strict", 11, "strict">, I32BitEnumAttrCaseBit<"Synthetic", 12, "synthetic">]> {
  let cppNamespace = "::eco::jvm::ir";
  let printBitEnumQuoted = 0;
}

//===----------------------------------------------------------------------===//
// Interfaces
//===----------------------------------------------------------------------===//

def Jvm_SimpleInsnInterface : OpInterface<"SimpleInsn"> {
  let cppNamespace = "::eco::jvm::ir";
  let description = [{
    An instruction without inline operands, generated from the instruction
    table in JvmOps.td: one `CodeBuilder::op(Op)` call. `signature` gives its
    operand and result kinds from the same table row, so a self-check can
    confirm that CodeBuilder's own operand table agrees (`jvm-dialect-tool
    --check-insn-table`).
  }];
  let methods = [
    StaticInterfaceMethod<"The CodeBuilder op this instruction encodes to.",
                          "::eco::jvm::Op", "cbOp", (ins)>,
    StaticInterfaceMethod<"The JVM opcode.", "unsigned", "opcode", (ins)>,
    StaticInterfaceMethod<[{The operand and result kinds, e.g. "JI>J" for lshl:
        I J F D a reference, [I [J [F [D [B [C [S [L arrays (B: byte or
        boolean; L: of references), [* any array, then `>` and the results.}],
                          "::llvm::StringRef", "signature", (ins)>,
  ];
}

class Jvm_Op<string mnemonic, list<Trait> traits = []> : Op<Jvm_Dialect, mnemonic, traits>;

#endif // ECO_JVM_DIALECT_TD
