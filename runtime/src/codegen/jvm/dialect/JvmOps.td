//===- JvmOps.td - the `jvm` dialect: operations -------------------*- tablegen -*-===//
//
// Every JVM instruction the backend can emit is one op here, and every op
// encodes to exactly one CodeBuilder call (JvmEmitter.cpp). The instructions
// without inline operands come from one table (SimpleInsns below), which gives
// for each the mnemonic, the CodeBuilder Op, the opcode and the operand and
// result types; the dialect, the verifier (ODS type constraints), the emitter
// (the SimpleInsn interface) and the table self-check all read that row. The
// instructions with inline operands, symbols or successors are written out
// after it, then the module structure (jvm.class, jvm.field, jvm.method).
//
// Forms (README.md): an op marked "stack form only" is rejected in an SSA-form
// method; every other op is valid in both forms.
//
//===----------------------------------------------------------------------===//

#ifndef ECO_JVM_OPS_TD
#define ECO_JVM_OPS_TD

include "JvmDialect.td"

//===----------------------------------------------------------------------===//
// The instruction table
//===----------------------------------------------------------------------===//

// One instruction without inline operands. `fmt` is the assembly format (the
// default suits operands and results of builtin types, which the parser infers);
// `pure` marks instructions that cannot throw and touch no memory; `verify`
// adds a C++ verifier (the element type of aaload/aastore).
class InsnSpec<string mnem, string cpp, int opc, list<Type> ins, list<Type> outs,
               bit pure = 1, string fmt = "operands attr-dict", bit verify = 0> {
  string Mnem = mnem;
  string Cpp = cpp;
  int Opcode = opc;
  list<Type> Ins = ins;
  list<Type> Outs = outs;
  bit IsPure = pure;
  string Fmt = fmt;
  bit Verify = verify;
}

// The kind letter of a table type (SimpleInsn::signature).
class KindOf<Type t> {
  string L = !cond(!eq(t, I32) : "I", !eq(t, I64) : "J", !eq(t, F32) : "F", !eq(t, F64) : "D",
                   !eq(t, Jvm_AnyRef) : "A", !eq(t, Jvm_AnyArray) : "[*",
                   !eq(t, Jvm_IntArray) : "[I", !eq(t, Jvm_LongArray) : "[J",
                   !eq(t, Jvm_FloatArray) : "[F", !eq(t, Jvm_DoubleArray) : "[D",
                   !eq(t, Jvm_RefArray) : "[L", !eq(t, Jvm_ByteArray) : "[B",
                   !eq(t, Jvm_CharArray) : "[C", !eq(t, Jvm_ShortArray) : "[S");
}

class Jvm_SimpleInsn<InsnSpec s>
    : Jvm_Op<s.Mnem, !if(s.IsPure, [Pure, Jvm_SimpleInsnInterface], [Jvm_SimpleInsnInterface])> {
  let summary = "the JVM instruction `" # s.Mnem # "`";
  let arguments = !dag(ins, s.Ins, !foreach(i, !range(!size(s.Ins)), "x" # i));
  let results = !dag(outs, s.Outs, !foreach(i, !range(!size(s.Outs)), "r" # i));
  let assemblyFormat = s.Fmt;
  let hasVerifier = s.Verify;
  let extraClassDeclaration =
      "static ::eco::jvm::Op cbOp() { return ::eco::jvm::Op::" # s.Cpp # "; }\n"
      "static unsigned opcode() { return " # s.Opcode # "; }\n"
      "static ::llvm::StringRef signature() { return \""
          # !interleave(!foreach(t, s.Ins, KindOf<t>.L), "") # ">"
          # !interleave(!foreach(t, s.Outs, KindOf<t>.L), "") # "\"; }";
}

defvar ArrLoadFmt = "$x0 `[` $x1 `]` attr-dict `:` type($x0)";
defvar ArrStoreFmt = "$x0 `[` $x1 `]` `,` $x2 attr-dict `:` type($x0)";

defvar SimpleInsns = [
  InsnSpec<"nop", "Nop", 0x00, [], [], 0, "attr-dict">,
  // Arithmetic. Integer division and remainder throw ArithmeticException.
  InsnSpec<"iadd", "IAdd", 0x60, [I32, I32], [I32]>,
  InsnSpec<"ladd", "LAdd", 0x61, [I64, I64], [I64]>,
  InsnSpec<"fadd", "FAdd", 0x62, [F32, F32], [F32]>,
  InsnSpec<"dadd", "DAdd", 0x63, [F64, F64], [F64]>,
  InsnSpec<"isub", "ISub", 0x64, [I32, I32], [I32]>,
  InsnSpec<"lsub", "LSub", 0x65, [I64, I64], [I64]>,
  InsnSpec<"fsub", "FSub", 0x66, [F32, F32], [F32]>,
  InsnSpec<"dsub", "DSub", 0x67, [F64, F64], [F64]>,
  InsnSpec<"imul", "IMul", 0x68, [I32, I32], [I32]>,
  InsnSpec<"lmul", "LMul", 0x69, [I64, I64], [I64]>,
  InsnSpec<"fmul", "FMul", 0x6a, [F32, F32], [F32]>,
  InsnSpec<"dmul", "DMul", 0x6b, [F64, F64], [F64]>,
  InsnSpec<"idiv", "IDiv", 0x6c, [I32, I32], [I32], 0>,
  InsnSpec<"ldiv", "LDiv", 0x6d, [I64, I64], [I64], 0>,
  InsnSpec<"fdiv", "FDiv", 0x6e, [F32, F32], [F32]>,
  InsnSpec<"ddiv", "DDiv", 0x6f, [F64, F64], [F64]>,
  InsnSpec<"irem", "IRem", 0x70, [I32, I32], [I32], 0>,
  InsnSpec<"lrem", "LRem", 0x71, [I64, I64], [I64], 0>,
  InsnSpec<"frem", "FRem", 0x72, [F32, F32], [F32]>,
  InsnSpec<"drem", "DRem", 0x73, [F64, F64], [F64]>,
  InsnSpec<"ineg", "INeg", 0x74, [I32], [I32]>,
  InsnSpec<"lneg", "LNeg", 0x75, [I64], [I64]>,
  InsnSpec<"fneg", "FNeg", 0x76, [F32], [F32]>,
  InsnSpec<"dneg", "DNeg", 0x77, [F64], [F64]>,
  InsnSpec<"ishl", "IShl", 0x78, [I32, I32], [I32]>,
  InsnSpec<"lshl", "LShl", 0x79, [I64, I32], [I64]>,
  InsnSpec<"ishr", "IShr", 0x7a, [I32, I32], [I32]>,
  InsnSpec<"lshr", "LShr", 0x7b, [I64, I32], [I64]>,
  InsnSpec<"iushr", "IUShr", 0x7c, [I32, I32], [I32]>,
  InsnSpec<"lushr", "LUShr", 0x7d, [I64, I32], [I64]>,
  InsnSpec<"iand", "IAnd", 0x7e, [I32, I32], [I32]>,
  InsnSpec<"land", "LAnd", 0x7f, [I64, I64], [I64]>,
  InsnSpec<"ior", "IOr", 0x80, [I32, I32], [I32]>,
  InsnSpec<"lor", "LOr", 0x81, [I64, I64], [I64]>,
  InsnSpec<"ixor", "IXor", 0x82, [I32, I32], [I32]>,
  InsnSpec<"lxor", "LXor", 0x83, [I64, I64], [I64]>,
  // Conversions.
  InsnSpec<"i2l", "I2L", 0x85, [I32], [I64]>,
  InsnSpec<"i2f", "I2F", 0x86, [I32], [F32]>,
  InsnSpec<"i2d", "I2D", 0x87, [I32], [F64]>,
  InsnSpec<"l2i", "L2I", 0x88, [I64], [I32]>,
  InsnSpec<"l2f", "L2F", 0x89, [I64], [F32]>,
  InsnSpec<"l2d", "L2D", 0x8a, [I64], [F64]>,
  InsnSpec<"f2i", "F2I", 0x8b, [F32], [I32]>,
  InsnSpec<"f2l", "F2L", 0x8c, [F32], [I64]>,
  InsnSpec<"f2d", "F2D", 0x8d, [F32], [F64]>,
  InsnSpec<"d2i", "D2I", 0x8e, [F64], [I32]>,
  InsnSpec<"d2l", "D2L", 0x8f, [F64], [I64]>,
  InsnSpec<"d2f", "D2F", 0x90, [F64], [F32]>,
  InsnSpec<"i2b", "I2B", 0x91, [I32], [I32]>,
  InsnSpec<"i2c", "I2C", 0x92, [I32], [I32]>,
  InsnSpec<"i2s", "I2S", 0x93, [I32], [I32]>,
  // Comparisons producing an int.
  InsnSpec<"lcmp", "LCmp", 0x94, [I64, I64], [I32]>,
  InsnSpec<"fcmpl", "FCmpL", 0x95, [F32, F32], [I32]>,
  InsnSpec<"fcmpg", "FCmpG", 0x96, [F32, F32], [I32]>,
  InsnSpec<"dcmpl", "DCmpL", 0x97, [F64, F64], [I32]>,
  InsnSpec<"dcmpg", "DCmpG", 0x98, [F64, F64], [I32]>,
  // Array element loads and stores (they throw on null and on a bad index).
  InsnSpec<"iaload", "IALoad", 0x2e, [Jvm_IntArray, I32], [I32], 0, ArrLoadFmt>,
  InsnSpec<"laload", "LALoad", 0x2f, [Jvm_LongArray, I32], [I64], 0, ArrLoadFmt>,
  InsnSpec<"faload", "FALoad", 0x30, [Jvm_FloatArray, I32], [F32], 0, ArrLoadFmt>,
  InsnSpec<"daload", "DALoad", 0x31, [Jvm_DoubleArray, I32], [F64], 0, ArrLoadFmt>,
  InsnSpec<"aaload", "AALoad", 0x32, [Jvm_RefArray, I32], [Jvm_AnyRef], 0,
           "$x0 `[` $x1 `]` attr-dict `:` type($x0) `->` type($r0)", 1>,
  InsnSpec<"baload", "BALoad", 0x33, [Jvm_ByteArray, I32], [I32], 0, ArrLoadFmt>,
  InsnSpec<"caload", "CALoad", 0x34, [Jvm_CharArray, I32], [I32], 0, ArrLoadFmt>,
  InsnSpec<"saload", "SALoad", 0x35, [Jvm_ShortArray, I32], [I32], 0, ArrLoadFmt>,
  InsnSpec<"iastore", "IAStore", 0x4f, [Jvm_IntArray, I32, I32], [], 0, ArrStoreFmt>,
  InsnSpec<"lastore", "LAStore", 0x50, [Jvm_LongArray, I32, I64], [], 0, ArrStoreFmt>,
  InsnSpec<"fastore", "FAStore", 0x51, [Jvm_FloatArray, I32, F32], [], 0, ArrStoreFmt>,
  InsnSpec<"dastore", "DAStore", 0x52, [Jvm_DoubleArray, I32, F64], [], 0, ArrStoreFmt>,
  InsnSpec<"aastore", "AAStore", 0x53, [Jvm_RefArray, I32, Jvm_AnyRef], [], 0,
           "$x0 `[` $x1 `]` `,` $x2 attr-dict `:` type($x0) `,` type($x2)", 1>,
  InsnSpec<"bastore", "BAStore", 0x54, [Jvm_ByteArray, I32, I32], [], 0, ArrStoreFmt>,
  InsnSpec<"castore", "CAStore", 0x55, [Jvm_CharArray, I32, I32], [], 0, ArrStoreFmt>,
  InsnSpec<"sastore", "SAStore", 0x56, [Jvm_ShortArray, I32, I32], [], 0, ArrStoreFmt>,
  InsnSpec<"arraylength", "ArrayLength", 0xbe, [Jvm_AnyArray], [I32], 0,
           "$x0 attr-dict `:` type($x0)">,
];

foreach s = SimpleInsns in
  def Jvm_ # s.Cpp # Op : Jvm_SimpleInsn<s>;

//===----------------------------------------------------------------------===//
// Constants
//===----------------------------------------------------------------------===//

// Constants: the emitter picks the shortest encoding (iconst_<n>, bipush, sipush, ldc, ldc_w;
// lconst_<n>, bipush/sipush + i2l, ldc2_w; fconst_<n>/dconst_<n> for exact bit patterns).
def Jvm_IConstOp : Jvm_Op<"iconst", [Pure, ConstantLike]> {
  let summary = "push an int constant";
  let arguments = (ins I32Attr:$value);
  let results = (outs I32:$r);
  let assemblyFormat = "$value attr-dict";
  let hasFolder = 1;
}
def Jvm_LConstOp : Jvm_Op<"lconst", [Pure, ConstantLike]> {
  let summary = "push a long constant";
  let arguments = (ins I64Attr:$value);
  let results = (outs I64:$r);
  let assemblyFormat = "$value attr-dict";
  let hasFolder = 1;
}
def Jvm_FConstOp : Jvm_Op<"fconst", [Pure, ConstantLike]> {
  let summary = "push a float constant";
  let arguments = (ins F32Attr:$value);
  let results = (outs F32:$r);
  let assemblyFormat = "$value attr-dict";
  let hasFolder = 1;
}
def Jvm_DConstOp : Jvm_Op<"dconst", [Pure, ConstantLike]> {
  let summary = "push a double constant";
  let arguments = (ins F64Attr:$value);
  let results = (outs F64:$r);
  let assemblyFormat = "$value attr-dict";
  let hasFolder = 1;
}
def Jvm_AConstNullOp : Jvm_Op<"aconst_null", [Pure]> {
  let summary = "push null, typed as any reference";
  let results = (outs Jvm_AnyRef:$r);
  let assemblyFormat = "attr-dict `:` type($r)";
}
def Jvm_LdcStringOp : Jvm_Op<"ldc_string", [Pure]> {
  let summary = "push a String constant (UTF-8 contents, at most 65,535 modified-UTF-8 bytes)";
  let arguments = (ins StrAttr:$value);
  let results = (outs Jvm_StringRef:$r);
  let assemblyFormat = "$value attr-dict";
  let hasVerifier = 1;
}
def Jvm_LdcClassOp : Jvm_Op<"ldc_class", [Pure]> {
  let summary = "push the Class of a reference or array type";
  let arguments = (ins TypeAttrOf<Jvm_AnyRef>:$target);
  let results = (outs Jvm_ClassRef:$r);
  let assemblyFormat = "$target attr-dict";
}
def Jvm_LdcMethodHandleOp : Jvm_Op<"ldc_mh", [Pure, DeclareOpInterfaceMethods<SymbolUserOpInterface>]> {
  let summary = "push a MethodHandle constant";
  let arguments = (ins Jvm_RefKind:$kind, SymbolRefAttr:$target, StrAttr:$descriptor, UnitAttr:$itf);
  let results = (outs Jvm_MethodHandleRef:$r);
  let assemblyFormat = "$kind $target $descriptor (`itf` $itf^)? attr-dict";
  let hasVerifier = 1;
}
def Jvm_LdcMethodTypeOp : Jvm_Op<"ldc_mt", [Pure]> {
  let summary = "push a MethodType constant";
  let arguments = (ins StrAttr:$descriptor);
  let results = (outs Jvm_MethodTypeRef:$r);
  let assemblyFormat = "$descriptor attr-dict";
  let hasVerifier = 1;
}

//===----------------------------------------------------------------------===//
// Locals and the operand stack (stack form only)
//===----------------------------------------------------------------------===//

def Jvm_LoadOp : Jvm_Op<"load"> {
  let summary = "push a local (stack form only)";
  let description = [{
    `%v = jvm.load 3 : i64` pushes local 3 of the method's `locals` table
    (declaration index: receiver, parameters, then the other locals). The
    emitter picks `<t>load_<n>`, `<t>load` or `wide <t>load` from the slot.
  }];
  let arguments = (ins ConfinedAttr<I32Attr, [IntNonNegative]>:$local);
  let results = (outs Jvm_StackValue:$r);
  let assemblyFormat = "$local attr-dict `:` type($r)";
  let hasVerifier = 1;
}
def Jvm_StoreOp : Jvm_Op<"store"> {
  let summary = "pop into a local (stack form only)";
  let arguments = (ins Jvm_Value:$value, ConfinedAttr<I32Attr, [IntNonNegative]>:$local);
  let assemblyFormat = "$value `,` $local attr-dict `:` type($value)";
  let hasVerifier = 1;
}
def Jvm_IIncOp : Jvm_Op<"iinc"> {
  let summary = "add a constant to an int local (stack form only)";
  let description = [{
    `jvm.iinc 2, -1`. The emitter writes `iinc`, `wide iinc`, or (an increment
    beyond 16 bits) `iload; ldc; iadd; istore`, as CodeBuilder::iinc does.
  }];
  let arguments = (ins ConfinedAttr<I32Attr, [IntNonNegative]>:$local, I32Attr:$delta);
  let assemblyFormat = "$local `,` $delta attr-dict";
  let hasVerifier = 1;
}

def Jvm_DupOp : Jvm_Op<"dup", [AllTypesMatch<["x", "a", "b"]>]> {
  let summary = "duplicate the top value (stack form only)";
  let description = [{
    `%a, %b = jvm.dup %x : T` pushes two copies of %x (%b on top). For a long
    or double the emitter writes `dup2`, which is the same instruction on a
    category-2 value.
  }];
  let arguments = (ins Jvm_StackValue:$x);
  let results = (outs Jvm_StackValue:$a, Jvm_StackValue:$b);
  let assemblyFormat = "$x attr-dict `:` type($x)";
  let hasVerifier = 1;
}
def Jvm_Dup2Op : Jvm_Op<"dup2", [AllTypesMatch<["x", "x1", "x2"]>, AllTypesMatch<["y", "y1", "y2"]>]> {
  let summary = "duplicate the top two category-1 values (stack form only)";
  let arguments = (ins Jvm_Cat1Value:$x, Jvm_Cat1Value:$y);
  let results = (outs Jvm_Cat1Value:$x1, Jvm_Cat1Value:$y1, Jvm_Cat1Value:$x2, Jvm_Cat1Value:$y2);
  let assemblyFormat = "$x `,` $y attr-dict `:` type($x) `,` type($y)";
  let hasVerifier = 1;
}
def Jvm_DupX1Op : Jvm_Op<"dup_x1", [AllTypesMatch<["top", "top1", "top2"]>, AllTypesMatch<["under", "under1"]>]> {
  let summary = "insert a copy of the top value below the second (stack form only)";
  let description = [{
    `%t1, %u1, %t2 = jvm.dup_x1 %u, %t : U, T`: the stack `u t` becomes
    `t u t` (both category 1).
  }];
  let arguments = (ins Jvm_Cat1Value:$under, Jvm_Cat1Value:$top);
  let results = (outs Jvm_Cat1Value:$top1, Jvm_Cat1Value:$under1, Jvm_Cat1Value:$top2);
  let assemblyFormat = "$under `,` $top attr-dict `:` type($under) `,` type($top)";
  let hasVerifier = 1;
}
def Jvm_SwapOp : Jvm_Op<"swap", [AllTypesMatch<["top", "top1"]>, AllTypesMatch<["under", "under1"]>]> {
  let summary = "swap the top two category-1 values (stack form only)";
  let arguments = (ins Jvm_Cat1Value:$under, Jvm_Cat1Value:$top);
  let results = (outs Jvm_Cat1Value:$top1, Jvm_Cat1Value:$under1);
  let assemblyFormat = "$under `,` $top attr-dict `:` type($under) `,` type($top)";
  let hasVerifier = 1;
}
def Jvm_PopOp : Jvm_Op<"pop"> {
  let summary = "discard the top value (stack form only; `pop2` for a long or double)";
  let arguments = (ins Jvm_StackValue:$x);
  let assemblyFormat = "$x attr-dict `:` type($x)";
  let hasVerifier = 1;
}
def Jvm_Pop2Op : Jvm_Op<"pop2"> {
  let summary = "discard the top two category-1 values (stack form only)";
  let arguments = (ins Jvm_Cat1Value:$x, Jvm_Cat1Value:$y);
  let assemblyFormat = "$x `,` $y attr-dict `:` type($x) `,` type($y)";
  let hasVerifier = 1;
}

//===----------------------------------------------------------------------===//
// Fields and methods
//===----------------------------------------------------------------------===//

// A member reference is @"owner"::@member plus the descriptor. When the owner is a jvm.class of
// the module the member must exist with that descriptor and staticness; any other owner (the
// runtime, kernels, the JDK) is trusted.
class Jvm_MemberOp<string mnem, list<Trait> traits = []>
    : Jvm_Op<mnem, !listconcat(traits, [DeclareOpInterfaceMethods<SymbolUserOpInterface>])> {
  let hasVerifier = 1;
}

def Jvm_GetStaticOp : Jvm_MemberOp<"getstatic"> {
  let summary = "read a static field";
  let arguments = (ins SymbolRefAttr:$field, StrAttr:$descriptor);
  let results = (outs Jvm_Value:$r);
  let assemblyFormat = "$field $descriptor attr-dict `:` type($r)";
}
def Jvm_PutStaticOp : Jvm_MemberOp<"putstatic"> {
  let summary = "write a static field";
  let arguments = (ins Jvm_Value:$value, SymbolRefAttr:$field, StrAttr:$descriptor);
  let assemblyFormat = "$value `,` $field $descriptor attr-dict `:` type($value)";
}
def Jvm_GetFieldOp : Jvm_MemberOp<"getfield"> {
  let summary = "read an instance field";
  let arguments = (ins Jvm_AnyRef:$object, SymbolRefAttr:$field, StrAttr:$descriptor);
  let results = (outs Jvm_Value:$r);
  let assemblyFormat = "$object `,` $field $descriptor attr-dict `:` type($object) `->` type($r)";
}
def Jvm_PutFieldOp : Jvm_MemberOp<"putfield"> {
  let summary = "write an instance field";
  let arguments = (ins Jvm_AnyRef:$object, Jvm_Value:$value, SymbolRefAttr:$field, StrAttr:$descriptor);
  let assemblyFormat = "$object `,` $value `,` $field $descriptor attr-dict `:` type($object) `,` type($value)";
}

// `%r = jvm.invokestatic @"O"::@m(%a, %b) "(JJ)J" : (i64, i64) -> i64`. For the instance forms
// the first operand is the receiver. `itf` (static and special only) references an
// InterfaceMethodref; invokeinterface always does.
class Jvm_InvokeOp<string mnem, bit has_itf> : Jvm_MemberOp<mnem> {
  let arguments = !if(has_itf,
      (ins SymbolRefAttr:$callee, StrAttr:$descriptor, Variadic<Jvm_Value>:$args, UnitAttr:$itf),
      (ins SymbolRefAttr:$callee, StrAttr:$descriptor, Variadic<Jvm_Value>:$args));
  let results = (outs Optional<Jvm_Value>:$r);
  let assemblyFormat = !if(has_itf,
      "$callee `(` $args `)` $descriptor (`itf` $itf^)? attr-dict `:` functional-type($args, $r)",
      "$callee `(` $args `)` $descriptor attr-dict `:` functional-type($args, $r)");
}
def Jvm_InvokeStaticOp : Jvm_InvokeOp<"invokestatic", 1> { let summary = "call a static method"; }
def Jvm_InvokeVirtualOp : Jvm_InvokeOp<"invokevirtual", 0> { let summary = "call an instance method"; }
def Jvm_InvokeSpecialOp : Jvm_InvokeOp<"invokespecial", 1> {
  let summary = "call a private or superclass instance method (not <init>)";
}
def Jvm_InvokeInterfaceOp : Jvm_InvokeOp<"invokeinterface", 0> { let summary = "call an interface method"; }

def Jvm_InvokeSpecialInitOp : Jvm_MemberOp<"invokespecial_init", [AttrSizedOperandSegments]> {
  let summary = "run a constructor on an uninitialised object";
  let description = [{
    SSA form: `%o = jvm.invokespecial_init %u(%args) @C::@"<init>" "(J)V"`
    initialises %u (`!jvm.uninit<C>`, used only here) and yields it as
    `!jvm.ref<C>`. In an `<init>` of C the receiver may be the uninitialised
    `this` and the constructor C's superclass's or C's own.

    Stack form: `new; dup; <args>; invokespecial` is
    `%o = jvm.invokespecial_init keep %u1, %u2(%args) ...`: %u2 and the
    arguments are popped, and %u1, the copy below them, is replaced by the
    initialised %o (which is how the JVM's verifier sees it). Without `keep`
    (the `this` of an `<init>`, or a discarded object) there is no result.
  }];
  let arguments = (ins Optional<Jvm_UninitType>:$kept, Jvm_UninitType:$receiver,
                       Variadic<Jvm_Value>:$args, SymbolRefAttr:$ctor, StrAttr:$descriptor);
  let results = (outs Optional<Jvm_RefType>:$r);
  let assemblyFormat = [{
    (`keep` $kept^ `,`)? $receiver `(` $args `)` $ctor $descriptor attr-dict
      `:` (`keep` qualified(type($kept))^ `,`)? qualified(type($receiver)) (`,` type($args)^)?
      (`->` qualified(type($r))^)?
  }];
}

//===----------------------------------------------------------------------===//
// Objects and arrays
//===----------------------------------------------------------------------===//

def Jvm_NewOp : Jvm_Op<"new"> {
  let summary = "allocate an object of a class (its constructor not yet run)";
  let results = (outs Jvm_UninitType:$r);
  let assemblyFormat = "attr-dict `:` qualified(type($r))";
}
def Jvm_CheckCastOp : Jvm_Op<"checkcast"> {
  let summary = "check that a reference is an instance of the result type";
  let arguments = (ins Jvm_AnyRef:$x);
  let results = (outs Jvm_AnyRef:$r);
  let assemblyFormat = "$x attr-dict `:` type($x) `->` type($r)";
}
def Jvm_InstanceOfOp : Jvm_Op<"instanceof"> {
  let summary = "1 if the reference is a non-null instance of the target type, else 0";
  let arguments = (ins Jvm_AnyRef:$x, TypeAttrOf<Jvm_AnyRef>:$target);
  let results = (outs I32:$r);
  let assemblyFormat = "$x `,` $target attr-dict `:` type($x)";
}
def Jvm_ANewArrayOp : Jvm_Op<"anewarray"> {
  let summary = "allocate an array of references (the element type from the result)";
  let arguments = (ins I32:$length);
  let results = (outs Jvm_AnyArray:$r);
  let assemblyFormat = "$length attr-dict `:` type($r)";
  let hasVerifier = 1;
}
def Jvm_NewArrayOp : Jvm_Op<"newarray"> {
  let summary = "allocate an array of a primitive element type (from the result)";
  let arguments = (ins I32:$length);
  let results = (outs Jvm_AnyArray:$r);
  let assemblyFormat = "$length attr-dict `:` type($r)";
  let hasVerifier = 1;
}

//===----------------------------------------------------------------------===//
// Control flow
//===----------------------------------------------------------------------===//

// Values reach a join only through jvm.goto's operands (SSA form); conditional branches and
// switches carry none, so phi elimination needs no edge splitting. In stack form there are no
// block arguments, and the not-taken successor of a conditional branch is the next block.

def Jvm_GotoOp : Jvm_Op<"goto", [Terminator, Pure,
    DeclareOpInterfaceMethods<BranchOpInterface, ["getSuccessorForOperands", "areTypesCompatible"]>]> {
  let summary = "unconditional branch (goto or goto_w)";
  let description = [{
    SSA form: `jvm.goto ^bb(%v : T)` passes values to the target's block
    arguments. An operand has the argument's type, except that any reference
    may be passed to a `!jvm.ref<"java/lang/Object">` argument.
  }];
  let arguments = (ins Variadic<Jvm_Value>:$destOperands);
  let successors = (successor AnySuccessor:$dest);
  let assemblyFormat = "$dest (`(` $destOperands^ `:` type($destOperands) `)`)? attr-dict";
}
def Jvm_FallthroughOp : Jvm_Op<"fallthrough", [Terminator, Pure, DeclareOpInterfaceMethods<BranchOpInterface>]> {
  let summary = "continue at the next block (stack form only; encodes to nothing)";
  let successors = (successor AnySuccessor:$dest);
  let assemblyFormat = "$dest attr-dict";
  let hasVerifier = 1;
}

class Jvm_CondBranchOp<string mnem> : Jvm_Op<mnem, [Terminator, Pure,
    DeclareOpInterfaceMethods<BranchOpInterface>]> {
  let successors = (successor AnySuccessor:$taken, AnySuccessor:$notTaken);
}
def Jvm_IfOp : Jvm_CondBranchOp<"if"> {
  let summary = "branch if an int compares with zero (if<cond>)";
  let arguments = (ins Jvm_Cond:$cond, I32:$x);
  let assemblyFormat = "$cond $x `,` $taken `,` $notTaken attr-dict";
}
def Jvm_IfICmpOp : Jvm_CondBranchOp<"if_icmp"> {
  let summary = "branch on comparing two ints (if_icmp<cond>)";
  let arguments = (ins Jvm_Cond:$cond, I32:$lhs, I32:$rhs);
  let assemblyFormat = "$cond $lhs `,` $rhs `,` $taken `,` $notTaken attr-dict";
}
def Jvm_IfACmpOp : Jvm_CondBranchOp<"if_acmp"> {
  let summary = "branch on reference identity (if_acmpeq / if_acmpne)";
  let arguments = (ins Jvm_Cond:$cond, Jvm_AnyRef:$lhs, Jvm_AnyRef:$rhs);
  let assemblyFormat = "$cond $lhs `,` $rhs `,` $taken `,` $notTaken attr-dict `:` type($lhs) `,` type($rhs)";
  let hasVerifier = 1;
}
def Jvm_IfNullOp : Jvm_CondBranchOp<"ifnull"> {
  let summary = "branch if a reference is null";
  let arguments = (ins Jvm_AnyRef:$x);
  let assemblyFormat = "$x `,` $taken `,` $notTaken attr-dict `:` type($x)";
}
def Jvm_IfNonNullOp : Jvm_CondBranchOp<"ifnonnull"> {
  let summary = "branch if a reference is not null";
  let arguments = (ins Jvm_AnyRef:$x);
  let assemblyFormat = "$x `,` $taken `,` $notTaken attr-dict `:` type($x)";
}

def Jvm_TableSwitchOp : Jvm_Op<"tableswitch", [Terminator, Pure, DeclareOpInterfaceMethods<BranchOpInterface>]> {
  let summary = "jump table over keys low .. low + n - 1";
  let arguments = (ins I32:$key, I32Attr:$low);
  let successors = (successor AnySuccessor:$defaultDest, VariadicSuccessor<AnySuccessor>:$targets);
  let assemblyFormat = "$key `low` $low `default` $defaultDest `[` $targets `]` attr-dict";
  let hasVerifier = 1;
}
def Jvm_LookupSwitchOp : Jvm_Op<"lookupswitch", [Terminator, Pure, DeclareOpInterfaceMethods<BranchOpInterface>]> {
  let summary = "sorted key/target pairs";
  let arguments = (ins I32:$key, DenseI32ArrayAttr:$keys);
  let successors = (successor AnySuccessor:$defaultDest, VariadicSuccessor<AnySuccessor>:$targets);
  let assemblyFormat = "$key `keys` $keys `default` $defaultDest `[` $targets `]` attr-dict";
  let hasVerifier = 1;
}
def Jvm_ReturnOp : Jvm_Op<"return", [Terminator, Pure, ReturnLike]> {
  let summary = "return from the method (the opcode follows the descriptor's result)";
  let arguments = (ins Optional<Jvm_Value>:$value);
  let assemblyFormat = "($value^ `:` type($value))? attr-dict";
  let hasVerifier = 1;
}
def Jvm_AThrowOp : Jvm_Op<"athrow", [Terminator]> {
  let summary = "throw a Throwable";
  let arguments = (ins Jvm_AnyRef:$x);
  let assemblyFormat = "$x attr-dict `:` type($x)";
}

//===----------------------------------------------------------------------===//
// Module structure
//===----------------------------------------------------------------------===//

def Jvm_ClassOp : Jvm_Op<"class", [Symbol, SymbolName, SymbolVisibility, SymbolTable, NoTerminator,
                                   SingleBlock, NoRegionArguments, IsolatedFromAbove]> {
  let summary = "a class file";
  let description = [{
    `jvm.class @"eco/program/P0" extends "java/lang/Object" access public|final|super
     implements ["I"] source "eco-program" { members }`. The members (jvm.field,
    jvm.method) are in class-file order, which is also the order the emitter
    writes them and so the order of the constant pool.
  }];
  let arguments = (ins SymbolNameAttr:$sym_name, OptionalAttr<StrAttr>:$sym_visibility,
                       StrAttr:$super_name, Jvm_ClassAccess:$access,
                       DefaultValuedAttr<StrArrayAttr, "{}">:$interfaces,
                       OptionalAttr<StrAttr>:$source_file);
  let regions = (region SizedRegion<1>:$body);
  let assemblyFormat = [{
    ($sym_visibility^)? $sym_name `extends` $super_name `access` custom<ClassAccess>($access)
      (`implements` $interfaces^)? (`source` $source_file^)? attr-dict-with-keyword $body
  }];
  let hasVerifier = 1;
  let extraClassDeclaration = [{
    // The class's members in order.
    ::mlir::Block &getMembers() { return getBody().front(); }
  }];
}

def Jvm_FieldOp : Jvm_Op<"field", [Symbol, SymbolName, SymbolVisibility, HasParent<"ClassOp">]> {
  let summary = "a field";
  let arguments = (ins SymbolNameAttr:$sym_name, OptionalAttr<StrAttr>:$sym_visibility,
                       StrAttr:$descriptor, Jvm_FieldAccess:$access);
  let assemblyFormat = "($sym_visibility^)? $sym_name `:` $descriptor `access` custom<FieldAccess>($access) attr-dict";
  let hasVerifier = 1;
}

def Jvm_MethodOp : Jvm_Op<"method", [Symbol, SymbolName, SymbolVisibility, HasParent<"ClassOp">,
                                     IsolatedFromAbove]> {
  let summary = "a method";
  let description = [{
    `jvm.method @name "(J)J" access public|static { ... }` in SSA form;
    `... stack locals [i64, i32] { ... }` in stack form, where `locals` lists
    every local's type in declaration order (receiver, parameters, others) and
    the emitter initialises each non-parameter local at entry. An abstract or
    native method has an empty body.
  }];
  let arguments = (ins SymbolNameAttr:$sym_name, OptionalAttr<StrAttr>:$sym_visibility,
                       StrAttr:$descriptor, Jvm_MethodAccess:$access, UnitAttr:$stack,
                       OptionalAttr<TypeArrayAttr>:$locals);
  let regions = (region AnyRegion:$body);
  let assemblyFormat = [{
    ($sym_visibility^)? $sym_name $descriptor `access` custom<MethodAccess>($access) (`stack` $stack^)?
      (`locals` $locals^)? attr-dict-with-keyword $body
  }];
  let hasVerifier = 1;
  let hasRegionVerifier = 1;
  let extraClassDeclaration = [{
    // True for a static method (no receiver).
    bool isStatic() { return ::eco::jvm::ir::bitEnumContainsAny(getAccess(), ::eco::jvm::ir::MethodAccess::Static); }
    // True for a method in stack form.
    bool isStackForm() { return getStack(); }
  }];
}

#endif // ECO_JVM_OPS_TD
