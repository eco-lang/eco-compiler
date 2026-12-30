//===- EcoOps.td - Eco dialect operations -------------------------*- tablegen -*-===//
//
// MLIR ODS definitions for the Eco dialect operations.
//
// The Eco dialect represents Elm programs after monomorphization, before
// lowering to LLVM. It captures functional programming constructs (ADTs,
// closures, pattern matching) in a form amenable to compilation with a
// tracing garbage collector.
//
// This file holds the core ops every pass touches. The ops of one value family
// are in their own files, included at the end: EcoArrayOps.td (the JsArray
// callback ops), EcoArithOps.td (Int and Float), EcoBoolOps.td, EcoCharOps.td,
// EcoSpanOps.td (spans and their cursor type), EcoStringOps.td and
// EcoBytesOps.td.
//
//===----------------------------------------------------------------------===//

include "mlir/IR/OpBase.td"
include "mlir/IR/SymbolInterfaces.td"
include "mlir/IR/EnumAttr.td"
include "mlir/Interfaces/SideEffectInterfaces.td"
include "mlir/Interfaces/ControlFlowInterfaces.td"

//===----------------------------------------------------------------------===//
// Dialect Definition
//===----------------------------------------------------------------------===//

def Eco_Dialect : Dialect {
  let name = "eco";
  let cppNamespace = "::eco";
  let summary = "Eco dialect for compiled Elm programs";
  let description = [{
    The Eco dialect represents Elm programs after monomorphization,
    before lowering to LLVM. It captures functional programming constructs
    (ADTs, closures, pattern matching) in a form amenable to compilation
    with a tracing garbage collector.

    Key design decisions:
    - `eco.value` is an opaque pointer to heap-allocated Elm values
    - Int, Float and Char can be unboxed as i64, f64, i32 (in SSA and in
      heap/closure fields); Bool is i1 in SSA only and is always
      `!eco.value` (embedded True/False constant) in heap/closure storage
    - No write barriers needed due to Elm's immutability
    - GC integration via safepoints and stack maps
  }];
  let useDefaultTypePrinterParser = 1;
  // Checks the discardable `eco.*` attributes it knows (EcoDialect.cpp): `eco.flags_type`.
  let hasOperationAttrVerify = 1;
  // Strict properties (LLVM's default since 24): a custom assembly format names
  // every inherent attribute or prints them with `prop-dict`, never through the
  // discardable `attr-dict`.
}

//===----------------------------------------------------------------------===//
// Type Definitions
//===----------------------------------------------------------------------===//

class Eco_Type<string name, string typeMnemonic, list<Trait> traits = []>
    : TypeDef<Eco_Dialect, name, traits> {
  let mnemonic = typeMnemonic;
}

def Eco_ValueType : Eco_Type<"Value", "value"> {
  let summary = "Eco heap value pointer";
  let description = [{
    An opaque pointer to a heap-allocated Elm value. Represents boxed
    values including ADTs, records, closures, and strings. During
    lowering, this becomes `ptr addrspace(1)` in LLVM IR.

    The underlying heap object has a 64-bit header containing:
    - tag: identifies the object type (Int, String, Cons, Custom, etc.)
    - GC metadata: color, age, pin, builder (a refcount field exists but is
      unused; collection is tracing)
    - size: type-specific size information
  }];

  // Builder call enables auto-generation in assembly formats
  let builderCall = "$_builder.getType<eco::ValueType>()";
}

//===----------------------------------------------------------------------===//
// Value-level Aggregate Types (Phase 0 escape-analysis plumbing)
//===----------------------------------------------------------------------===//
//
// These types are an SSA-only representation independent of heap layout
// (REP_AGG_001). They lower to LLVM struct values held in registers, never
// to ptr addrspace(1). Heap-layout artifacts (slot_kinds, field_count,
// tag, head_kind) live on heap construct/`eco.to_heap`/`eco.make.closure`
// ops, never on these types.
//
// Parameterisation: each carries its element types so the EcoTypeConverter
// can map it to LLVMStructType without an op context.
//

def Eco_Tuple2Type : Eco_Type<"Tuple2", "tuple2"> {
  let summary = "Unboxed logical 2-tuple";
  let description = [{
    Logical representation of a 2-tuple at the SSA level. Lowers to
    LLVM struct of two converted element types. Does not imply any
    particular heap layout.
  }];
  let parameters = (ins "::mlir::Type":$first, "::mlir::Type":$second);
  let assemblyFormat = "`<` $first `,` $second `>`";
}

def Eco_Tuple3Type : Eco_Type<"Tuple3", "tuple3"> {
  let summary = "Unboxed logical 3-tuple";
  let parameters = (ins "::mlir::Type":$first,
                        "::mlir::Type":$second,
                        "::mlir::Type":$third);
  let assemblyFormat = "`<` $first `,` $second `,` $third `>`";
}

def Eco_RecordType : Eco_Type<"Record", "record"> {
  let summary = "Unboxed logical record";
  let description = [{
    Logical representation of a record. Field types are carried directly
    on the type. Does not carry slot kinds — those live on heap
    construct ops (and are derived from the field types by to_heap).
  }];
  let parameters = (ins ArrayRefParameter<"::mlir::Type">:$fields);
  let assemblyFormat = "`<` $fields `>`";
}

def Eco_CustomType : Eco_Type<"Custom", "custom"> {
  let summary = "Unboxed logical custom ADT value";
  let description = [{
    Logical representation of a Custom ADT value. The constructor tag is
    structural (op attribute on `eco.make.custom` and `eco.to_heap`), not
    on the type — the type stays generic over field types.
  }];
  let parameters = (ins ArrayRefParameter<"::mlir::Type">:$fields);
  let assemblyFormat = "`<` $fields `>`";
}

def Eco_ConsType : Eco_Type<"Cons", "cons"> {
  let summary = "Unboxed logical cons cell";
  let description = [{
    Logical representation of a list node (head/tail) at the SSA level.
    Tail is fixed to !eco.value (matches the existing heap list spine);
    fully unboxed list spines are out of scope for the initial phase.
  }];
  let parameters = (ins "::mlir::Type":$head, "::mlir::Type":$tail);
  let assemblyFormat = "`<` $head `,` $tail `>`";
}

def Eco_ClosureEnvType : Eco_Type<"ClosureEnv", "closure_env"> {
  let summary = "Unboxed closure environment";
  let description = [{
    Logical representation of a closure environment. Carries captured
    value slot types, not the function symbol or arity — those are
    attached at heap-realisation time by `eco.make.closure`.
  }];
  let parameters = (ins ArrayRefParameter<"::mlir::Type">:$captures);
  let assemblyFormat = "`<` $captures `>`";
}

//===----------------------------------------------------------------------===//
// Type Constraints
//===----------------------------------------------------------------------===//

// Boxed heap value
def Eco_Value : Type<CPred<"llvm::isa<eco::ValueType>($_self)">,
                     "eco.value",
                     "eco::ValueType">,
                     BuildableType<"$_builder.getType<eco::ValueType>()">;

// Aggregate type constraints — used as op operand/result constraints.
def Eco_Tuple2     : Type<CPred<"llvm::isa<eco::Tuple2Type>($_self)">,
                          "eco.tuple2", "eco::Tuple2Type">;
def Eco_Tuple3     : Type<CPred<"llvm::isa<eco::Tuple3Type>($_self)">,
                          "eco.tuple3", "eco::Tuple3Type">;
def Eco_Record     : Type<CPred<"llvm::isa<eco::RecordType>($_self)">,
                          "eco.record", "eco::RecordType">;
def Eco_Custom     : Type<CPred<"llvm::isa<eco::CustomType>($_self)">,
                          "eco.custom", "eco::CustomType">;
def Eco_Cons       : Type<CPred<"llvm::isa<eco::ConsType>($_self)">,
                          "eco.cons", "eco::ConsType">;
def Eco_ClosureEnv : Type<CPred<"llvm::isa<eco::ClosureEnvType>($_self)">,
                          "eco.closure_env", "eco::ClosureEnvType">;

// Data aggregates (everything except closure env). Used to constrain the
// `eco.to_heap` operand: the verifier rejects `!eco.closure_env` here
// because closure realisation goes through `eco.make.closure`.
def Eco_DataAggregate : AnyTypeOf<[Eco_Tuple2, Eco_Tuple3, Eco_Record,
                                   Eco_Custom, Eco_Cons],
                                  "eco data aggregate">;

// Operand constraints for projection ops: accept either the heap form
// (!eco.value) or the matching value-aggregate form. Lowering dispatches
// on the converted operand LLVM type (struct vs ptr addrspace(1)).
def Eco_Tuple2OrValue : AnyTypeOf<[Eco_Value, Eco_Tuple2],
                                  "!eco.value or !eco.tuple2">;
def Eco_Tuple3OrValue : AnyTypeOf<[Eco_Value, Eco_Tuple3],
                                  "!eco.value or !eco.tuple3">;
def Eco_RecordOrValue : AnyTypeOf<[Eco_Value, Eco_Record],
                                  "!eco.value or !eco.record">;
def Eco_CustomOrValue : AnyTypeOf<[Eco_Value, Eco_Custom],
                                  "!eco.value or !eco.custom">;
def Eco_ConsOrValue   : AnyTypeOf<[Eco_Value, Eco_Cons],
                                  "!eco.value or !eco.cons">;
def Eco_ClosureOrEnv  : AnyTypeOf<[Eco_Value, Eco_ClosureEnv],
                                  "!eco.value or !eco.closure_env">;

//===----------------------------------------------------------------------===//
// Constant Attribute Definition
//===----------------------------------------------------------------------===//

// ConstantKind enum matching the Heap.hpp Constant enum (2-bit code): bit 0 is
// the Bool value, bit 1 is the Empty flag. The five former empty constants
// (Unit/EmptyRec/Nil/Nothing/EmptyString) are unified into Empty. See plan D3.
def Eco_ConstantKind : I32EnumAttr<"ConstantKind", "Eco embedded constant kind", [
  I32EnumAttrCase<"False", 0>,   // Const_False
  I32EnumAttrCase<"True", 1>,    // Const_True
  I32EnumAttrCase<"Empty", 2>    // Const_Empty (unified Unit/EmptyRec/Nil/Nothing/"")
]> {
  let cppNamespace = "::eco";
}

// Unboxed primitive types matching Elm semantics
def Eco_Int   : I<64>;   // Elm Int (64-bit signed)
def Eco_Float : F<64>;   // Elm Float (IEEE 754 double)
// Elm Char is one Unicode code point 0..0x10FFFF in i32 (CGEN_015, KERN_008);
// a kind-3 heap/closure slot holds it zero-extended to 64 bits (REP_HEAP_002).
// Note
// i32 is ALSO the ctor-tag type (eco.get_tag) and the BytesFusion counter
// type: those never reach a slot-kind classifier (eco::isEcoCharType).
def Eco_Char  : I<32>;   // Elm Char (one code point, KERN_008)
def Eco_Bool  : I<1>;    // Elm Bool (True/False)

// Any value that can appear in Eco operations (boxed or unboxed)
def Eco_AnyValue : AnyTypeOf<[Eco_Value, Eco_Int, Eco_Float, Eco_Char, Eco_Bool],
                              "eco value or primitive">;

// Phase 3.4 #1: eco.case may carry an aggregate-typed result when
// cross-spec promotes a join chain whose every alternative's eco.yield
// produces an aggregate. Scrutinees stay `Eco_AnyValue` (Q4: aggregate
// scrutinees are forbidden), only result-side widening applies.
def Eco_AnyValueOrAggregate :
    AnyTypeOf<[Eco_Value, Eco_Int, Eco_Float, Eco_Char, Eco_Bool,
               Eco_Tuple2, Eco_Tuple3, Eco_Record, Eco_Custom, Eco_Cons],
              "eco value, primitive, or value-level aggregate">;

//===----------------------------------------------------------------------===//
// Base Op Class
//===----------------------------------------------------------------------===//

class Eco_Op<string mnemonic, list<Trait> traits = []>
    : Op<Eco_Dialect, mnemonic, traits>;

//===----------------------------------------------------------------------===//
// 1. Control Flow Operations
//===----------------------------------------------------------------------===//

def Eco_CaseOp : Eco_Op<"case", [
    RecursiveMemoryEffects,
    SingleBlockImplicitTerminator<"YieldOp">
]> {
  let summary = "Pattern match on a value and produce results";
  let description = [{
    Pattern match on a value and execute one of several alternative regions,
    producing SSA results. Each region handles a specific tag value and must
    terminate with eco.yield whose operand types match this op's result types.

    **Scrutinee Types and case_kind (required):**
    - `!eco.value` + `case_kind="ctor"`: ADT constructor matching (extract tag via eco.get_tag)
    - `!eco.value` + `case_kind="str"`: String pattern matching. Requires `string_patterns`
      attribute containing N-1 string literals (one per non-default alternative).
      The last alternative region is the default. Lowering uses string equality chain.
    - `i1` + `case_kind="bool"`: Boolean fanout (True/False patterns)
    - `i1` + `case_kind="ctor"`: Boolean from Chain lowering (legacy compatibility)
    - `i64` + `case_kind="int"`: Integer literal matching (direct comparison)
    - `i32` + `case_kind="chr"`: Character literal matching (direct comparison)

    eco.case is a value-producing expression op, NOT a terminator. It produces
    SSA results that can be used by subsequent operations. Each alternative
    region must terminate with eco.yield (not eco.return).

    Example (ADT matching):
    ```mlir
    %result = eco.case %scrutinee [0, 1] -> (!eco.value) { case_kind = "ctor" } {
      eco.yield %nil_result : !eco.value
    }, {
      %head = eco.project.list_head %scrutinee : !eco.value -> !eco.value
      eco.yield %head : !eco.value
    }
    ```

    Example (integer matching):
    ```mlir
    %result = eco.case %x [0, 1, 2] -> (!eco.value) { case_kind = "int" } {
      eco.yield %zero_result : !eco.value
    }, {
      eco.yield %one_result : !eco.value
    }, {
      eco.yield %two_result : !eco.value
    }
    ```

    Regions take no arguments; code inside uses eco.project to extract fields
    from the scrutinee. Each region must terminate with eco.yield. eco.return,
    eco.jump, eco.crash are forbidden inside eco.case alternatives.
  }];

  let arguments = (ins
    Eco_AnyValue:$scrutinee,                   // !eco.value, i1, i32 (Char), or i64
    DenseI64ArrayAttr:$tags,
    StrAttr:$case_kind,                        // Required: "ctor", "int", "chr", "str", or "bool"
    OptionalAttr<ArrayAttr>:$string_patterns   // For case_kind="str": N-1 string literals
  );
  let regions = (region VariadicRegion<SizedRegion<1>>:$alternatives);
  // Phase 3.4 #1: results may be aggregate-typed when cross-spec
  // promotes a join chain. Scrutinee stays Eco_AnyValue (Q4).
  let results = (outs Variadic<Eco_AnyValueOrAggregate>:$results);

  let hasVerifier = 1;
  let hasCustomAssemblyFormat = 1;
}

def Eco_ReturnOp : Eco_Op<"return", [
    Pure,
    Terminator,
    ReturnLike
]> {
  let summary = "Return from Eco function or joinpoint body";
  let description = [{
    Return from an Eco function or joinpoint body with optional result values.

    eco.return is used ONLY for:
    - Function body returns (terminating a func.func body)
    - Joinpoint body exits (exiting from eco.joinpoint body region)

    eco.return is NOT valid inside eco.case alternatives. Use eco.yield instead
    to terminate case alternatives.

    Example:
    ```mlir
    eco.return %result : !eco.value
    eco.return  // void return
    ```
  }];

  // Phase 3.4 #1: eco.return operands widen to aggregate types so
  // cross-spec workers (which run before EcoToLLVMControlFlow lowers
  // eco.return → func.return) can terminate with aggregate-typed
  // operands matching the worker's promoted result signature.
  let arguments = (ins Variadic<Eco_AnyValueOrAggregate>:$results);
  let results = (outs);

  let builders = [
    OpBuilder<(ins), [{
      build($_builder, $_state, ValueRange{});
    }]>
  ];

  let assemblyFormat = "($results^ `:` type($results))? attr-dict";
}

def Eco_YieldOp : Eco_Op<"yield", [
    Pure,
    Terminator,
    HasParent<"::eco::CaseOp">
]> {
  let summary = "Yield values from eco.case alternative";
  let description = [{
    Terminates an alternative region in eco.case, yielding values back to the
    parent case expression. The number and types of yielded values must match
    the result types declared by the parent eco.case.

    eco.yield is ONLY valid inside eco.case alternatives. For function returns,
    use eco.return.

    Example:
    ```mlir
    %result = eco.case %scrutinee [0, 1] -> (!eco.value) { case_kind = "ctor" } {
      eco.yield %nil_result : !eco.value
    }, {
      %head = eco.project.list_head %scrutinee : !eco.value -> !eco.value
      eco.yield %head : !eco.value
    }
    ```
  }];

  // Phase 3.4 #1: yield operands widen in lockstep with eco.case
  // results. The YieldOp verifier still enforces yield-types ==
  // parent-case-result-types, so the two stay structurally aligned.
  let arguments = (ins Variadic<Eco_AnyValueOrAggregate>:$values);
  let results = (outs);

  let assemblyFormat = "($values^ `:` type($values))? attr-dict";

  let hasVerifier = 1;
}

def Eco_JoinpointOp : Eco_Op<"joinpoint", [
    RecursiveMemoryEffects
]> {
  let summary = "Define joinpoint for local loops/tail recursion";
  let description = [{
    Defines a joinpoint (local label/loop head) with parameters and a body
    region, plus a continuation region for code after the joinpoint.
    Used for efficient local loops and tail recursion.

    The joinpoint body region's block arguments serve as the joinpoint
    parameters. These are passed via eco.jump operations.

    The `result_types` attribute specifies the MLIR representation types
    of values ultimately returned via `eco.return` reachable from this
    joinpoint and its continuation. Typically matches the enclosing
    function's return types.

    Example:
    ```mlir
    eco.joinpoint 0(%acc: i64, %n: i64) result_types [i64] {
      // Loop body - can jump back or fall through
      %done = arith.cmpi eq, %n, %c0 : i64
      cf.cond_br %done, ^exit, ^recurse
    ^exit:
      eco.return %acc : i64
    ^recurse:
      %new_acc = arith.addi %acc, %n : i64
      %new_n = arith.subi %n, %c1 : i64
      eco.jump 0(%new_acc, %new_n : i64, i64)
    } continuation {
      // Code after joinpoint definition
    }
    ```
  }];

  let arguments = (ins
    I64Attr:$id,
    OptionalAttr<ArrayAttr>:$jpResultTypes  // Array of TypeAttr for SCF lowering
  );
  let regions = (region
    AnyRegion:$body,
    AnyRegion:$continuation
  );
  let results = (outs);

  let hasVerifier = 1;
  let hasCustomAssemblyFormat = 1;
}

def Eco_JumpOp : Eco_Op<"jump", [Terminator]> {
  let summary = "Jump to joinpoint";
  let description = [{
    Jump to a previously-defined eco.joinpoint, passing arguments that match
    the joinpoint's parameters. This is like a tail call to a local function.

    Example:
    ```mlir
    eco.jump 0(%new_acc, %new_n : i64, i64)
    ```
  }];

  let arguments = (ins
    I64Attr:$target,
    Variadic<Eco_AnyValue>:$args
  );
  let results = (outs);

  let assemblyFormat = "$target `(` $args `:` type($args) `)` attr-dict";
}

def Eco_CrashOp : Eco_Op<"crash", [Terminator]> {
  let summary = "Unconditional crash/panic";
  let description = [{
    Unconditional crash (panic). Lowers to a call into the Eco runtime
    panic handler followed by unreachable.

    Example:
    ```mlir
    eco.crash %error_message : !eco.value
    ```
  }];

  let arguments = (ins Eco_Value:$message);
  let results = (outs);

  let assemblyFormat = "$message attr-dict `:` type($message)";
}

def Eco_ExpectOp : Eco_Op<"expect"> {
  let summary = "Debug assertion (Elm's Debug.todo/crash path)";
  let description = [{
    Runtime assertion that checks a condition and crashes with a message
    if false. The passthrough value flows through unchanged when the
    condition is true.

    Example:
    ```mlir
    %result = eco.expect %cond, %msg, %value : !eco.value -> !eco.value
    ```
  }];

  let arguments = (ins
    Eco_Bool:$condition,
    Eco_Value:$message,
    Eco_AnyValue:$passthrough
  );
  let results = (outs Eco_AnyValue:$result);

  let assemblyFormat = "$condition `,` $message `,` $passthrough attr-dict `:` type($passthrough) `->` type($result)";
}

def Eco_DbgOp : Eco_Op<"dbg", [DeclareOpInterfaceMethods<SymbolUserOpInterface>]> {
  let summary = "Debug/logging operation";
  let description = [{
    Debug/log operation for development. Can be lowered to runtime
    debug print calls or stripped entirely in release builds.

    When `arg_type_ids` is present, uses the global type graph for
    pretty-printing with full Elm syntax (field names, constructor names).

    `arg_types` is the position-independent form of `arg_type_ids` (CGEN_036, CGEN_114): one
    `eco.type_desc` symbol per operand. An op carries at most one of the two.
    `eco::lowerTypeDescsToTable` rewrites `arg_types` to `arg_type_ids` (the descriptors' ranks).

    Example:
    ```mlir
    eco.dbg %value1, %value2 : !eco.value, i64
    eco.dbg %x : !eco.value <{arg_type_ids = [0 : i64]}>
    eco.dbg %s, %x : !eco.value, i64 <{arg_types = [@__eco_type_0000000000003_0000000000001,
                                                    @__eco_type_0000000000001_0000000000001]}>
    ```
  }];

  let arguments = (ins
    Variadic<Eco_AnyValue>:$args,
    OptionalAttr<DenseI64ArrayAttr>:$arg_type_ids,
    OptionalAttr<FlatSymbolRefArrayAttr>:$arg_types
  );
  let results = (outs);
  let hasVerifier = 1;

  let assemblyFormat = "($args^ `:` type($args))? prop-dict attr-dict";
}

def Eco_TypeTableOp : Eco_Op<"type_table", [HasParent<"::mlir::ModuleOp">]> {
  let summary = "Global type information graph for debug/reflection";
  let description = [{
    Module-level operation that holds the serialized type graph for the
    compiled Elm program. Used by eco.dbg with arg_type_ids for typed
    debug printing with full Elm syntax.

    Lowered to LLVM globals that form the EcoTypeGraph struct, which the
    runtime accesses via the __eco_type_graph symbol.

    Example:
    ```mlir
    eco.type_table <{types = [...], fields = [...], ctors = [...], func_args = [...], strings = [...], type_meta = [...]}>
    ```

    `type_meta`, when present, has one entry per entry of `types`, in the same order:
    `[name_index, builtin, flags, item...]`, where `name_index` is a string index or -1, `builtin` an
    `EcoBuiltin`, `flags` the `kType*` bits, and the items a custom type's argument type ids or a record's
    slot indices in field-name order (allocator/TypeInfo.hpp, `EcoTypeMeta`).

    `type_keys`, when present, has one stable type key (at least 2^32) per entry of `types`, in the
    same order, ascending (CGEN_099, NAME_001). The front end then writes keys, not indices, at every
    type-id site outside the table (`eco.dbg` `arg_type_ids`, a `type_id` attribute, an
    `arith.constant` marked `eco.type_key`, `eco.flags_type`), while the table's own ids are indices.
    `EcoDensifyTypeIds` (`eco::densifyTypeIds`), the first step of every backend, rewrites each key
    to its index and removes `type_keys`, so no later pass or reader ever sees a key.

    A module never holds an `eco.type_table` together with `eco.type_desc` ops (CGEN_035; the
    verifier rejects it). `eco::lowerTypeDescsToTable` replaces a module's descriptors by the
    equivalent table.
  }];

  let arguments = (ins
    OptionalAttr<ArrayAttr>:$types,
    OptionalAttr<ArrayAttr>:$fields,
    OptionalAttr<ArrayAttr>:$ctors,
    OptionalAttr<ArrayAttr>:$func_args,
    OptionalAttr<ArrayAttr>:$strings,
    OptionalAttr<ArrayAttr>:$type_meta,
    OptionalAttr<DenseI64ArrayAttr>:$type_keys
  );
  let results = (outs);

  let assemblyFormat = "prop-dict attr-dict";
  let hasVerifier = 1;
}

def Eco_TypeDescOp : Eco_Op<"type_desc", [
    Symbol,
    SymbolName,
    HasParent<"::mlir::ModuleOp">,
    DeclareOpInterfaceMethods<SymbolUserOpInterface>
]> {
  let summary = "One type of the program's type graph, named by its stable key";
  let description = [{
    The position-independent form of one entry of `eco.type_table` (CGEN_114): one module-level
    symbol per type, named `__eco_type_<A>_<B>` after the type's stable key, two 52-bit lanes
    written as 13 lowercase hex digits each (`key = array<i64: A, B>`; the verifier checks the
    name). It refers to other types only by their descriptor symbols, never by number, so adding
    a type to a program changes no other descriptor and no function body. Code names a type by
    `eco.type_id`, `eco.dbg`'s `arg_types`, `eco.value.eq`'s discardable `type` and `@main`'s
    `eco.flags_type`, all symbol references.

    `shape` is the hash of the descriptor's own content with its children written by key; two
    copies of one key must have equal shapes (the runtime checks this at registration, HEAP_109).
    `kind` is the `EcoTypeKind` (runtime TypeInfo.hpp); `type_name` ("Module.Name" of a custom
    type), `builtin` (`EcoBuiltin`), `flags` (`kTypeOpaque` 1, `kTypeFunctionBearing` 2) and
    `type_args` are the type's metadata. The other attributes depend on the kind, and each kind
    takes exactly its own:

      - Primitive (0): `prim`, an `EcoPrimKind`.
      - List (1): `elem`.
      - Tuple (2): `elems`, at least two.
      - Record (3): `fields` = `[[name, @type], ...]` in heap-layout order, and `name_order`, the
        slot indices in field-name order (a permutation).
      - Custom (4), Wrapper (7), Tagged (9): `ctors` = `[[tag, name, bare, [[field name, @type],
        ...]], ...]` by strictly ascending tag; `bare` (0 or 1) only in a Tagged type, on a
        constructor of one field; a Wrapper has exactly one constructor of one field.
      - Function (5): `args` (at least one) and `ret`.
      - Polymorphic (6): `constraint`, an `EcoConstraintKind`.
      - Nullable (8): `field`, `null_name`, `value_name` and `null_word` (bit 0 null-cons, bits
        1-10 the word's index, HEAP_085; bit 11 set when the constructor `null_name` is declared
        before `value_name`).

    `type_name` and `type_args` belong to the custom-family kinds (Custom, Wrapper, Nullable,
    Tagged) only.

    ```mlir
    eco.type_desc @__eco_type_0000000000005_0000000000001 <{key = array<i64: 5, 1>,
        shape = 77 : i64, kind = 4 : i32, type_name = "Main.Tree",
        ctors = [[0, "Leaf", 0, []],
                 [1, "Node", 0, [["field0", @__eco_type_0000000000005_0000000000001],
                                 ["field1", @__eco_type_0000000000001_0000000000001]]]]}>
    ```
  }];

  let arguments = (ins
    SymbolNameAttr:$sym_name,
    DenseI64ArrayAttr:$key,
    I64Attr:$shape,
    I32Attr:$kind,
    OptionalAttr<StrAttr>:$type_name,
    DefaultValuedAttr<I32Attr, "0">:$builtin,
    DefaultValuedAttr<I32Attr, "0">:$flags,
    OptionalAttr<FlatSymbolRefArrayAttr>:$type_args,
    OptionalAttr<I32Attr>:$prim,
    OptionalAttr<I32Attr>:$constraint,
    OptionalAttr<FlatSymbolRefAttr>:$elem,
    OptionalAttr<FlatSymbolRefArrayAttr>:$elems,
    OptionalAttr<ArrayAttr>:$fields,
    OptionalAttr<DenseI32ArrayAttr>:$name_order,
    OptionalAttr<ArrayAttr>:$ctors,
    OptionalAttr<FlatSymbolRefArrayAttr>:$args,
    OptionalAttr<FlatSymbolRefAttr>:$ret,
    OptionalAttr<FlatSymbolRefAttr>:$field,
    OptionalAttr<StrAttr>:$null_name,
    OptionalAttr<StrAttr>:$value_name,
    OptionalAttr<I32Attr>:$null_word
  );
  let results = (outs);

  let assemblyFormat = "$sym_name prop-dict attr-dict";
  let hasVerifier = 1;

  // SymbolOpInterface has no default visibility accessors since LLVM 24; these
  // read and write `sym_visibility` as its old defaults did.
  let extraClassDeclaration = [{
    ::mlir::SymbolTable::Visibility getVisibility() {
      return ::mlir::SymbolTable::getSymbolVisibility(getOperation());
    }
    void setVisibility(::mlir::SymbolTable::Visibility vis) {
      ::mlir::SymbolTable::setSymbolVisibility(getOperation(), vis);
    }
  }];
}

def Eco_TypeIdOp : Eco_Op<"type_id", [
    Pure,
    DeclareOpInterfaceMethods<SymbolUserOpInterface>
]> {
  let summary = "The runtime type id of a type descriptor";
  let description = [{
    The type id of the type `desc` names (an `eco.type_desc`), as an `i64`, for the kernels that
    take a type id (`Debug.toString`, the Dynamic kernels, port and flags registration). The id
    is not known at compile time: it is the runtime's dense number for the descriptor's key
    (HEAP_109), so it is a symbol reference here and a load of the descriptor's first word once
    lowered, never a constant (FORBID_DBG_002). Two `eco.type_id` of one symbol are equal, so the
    op is `Pure` and may be CSE'd; it has no folder.

    `eco::lowerTypeDescsToTable` replaces it by an `arith.constant` of the descriptor's rank.

    ```mlir
    %t = eco.type_id @__eco_type_0000000000005_0000000000001 : i64
    ```
  }];

  let arguments = (ins FlatSymbolRefAttr:$desc);
  let results = (outs I64:$result);

  let assemblyFormat = "$desc attr-dict `:` type($result)";
}

//===----------------------------------------------------------------------===//
// 2. ADT Construction and Projection
//===----------------------------------------------------------------------===//

def Eco_GetTagOp : Eco_Op<"get_tag", [Pure]> {
  let summary = "Extract constructor tag from ADT value";
  let description = [{
    Extract the constructor tag (discriminant) from an ADT value.
    This encapsulates the header/ctor field extraction logic.

    Used by SCF lowering to implement pattern matching via scf.if/scf.index_switch.

    Example:
    ```mlir
    %tag = eco.get_tag %value : !eco.value -> i32
    ```
  }];

  let arguments = (ins Eco_Value:$value);
  let results = (outs I32:$tag);

  let assemblyFormat = "$value attr-dict `:` type($value) `->` type($tag)";
  let hasFolder = 1; // kernel-opt-10: fold through a dominating eco.construct.*
}

def Eco_IsConstantOp : Eco_Op<"is_constant", [Pure]> {
  let summary = "Test whether a value is an embedded constant";
  let description = [{
    True when `value` is an embedded constant: its `ptr_ind` bit (bit 2) is set
    (HEAP_014, FORBID_HEAP_001). The compiler uses it to test for the nullary
    constructor of a nullable Maybe-shaped user type, whose other values are
    never constants (CGEN_087, plans/constructor-representation-levels.md N1b).

    Example:
    ```mlir
    %c = eco.is_constant %value : !eco.value -> i1
    ```
  }];

  let arguments = (ins Eco_Value:$value);
  let results = (outs I1:$result);

  let assemblyFormat = "$value attr-dict `:` type($value) `->` type($result)";
}

def Eco_WordTagOp : Eco_Op<"word_tag", [Pure]> {
  let summary = "Constructor index of a tagged-union word";
  let description = [{
    The constructor declaration index a value of a tagged union carries in bits
    43-52 of its word (HEAP_086): `(ptrtoint v >> 43) & 1023`, for a heap word
    and for a constant word alike (a null-cons word's index is in the same bits).
    Lowered to a same-block `ptrtoint`, `lshr`, `and` (REP_LLVM_001(d)). An `i64`,
    so that it is the scrutinee of an `int` `eco.case` as it is. Emitted only for
    tagged types (CGEN_091).

    Example:
    ```mlir
    %idx = eco.word_tag %v : !eco.value -> i64
    ```
  }];

  let arguments = (ins Eco_Value:$value);
  let results = (outs I64:$tag);

  let assemblyFormat = "$value attr-dict `:` type($value) `->` type($tag)";
}

def Eco_TagWordOp : Eco_Op<"tag_word", [Pure]> {
  let summary = "Tag a word with a constructor index";
  let description = [{
    The word `v | (index << 43)` (HEAP_086): for a heap word, a pointer derived
    from `v` by `getelementptr i8, ptr addrspace(1) v, i64 (index << 43)` (not
    `inbounds`), which the collectors relocate keeping its tag; for a constant
    word, the same bits. `index` is 0 to 1023; 0 gives `v` itself. Emitted only
    for tagged types (CGEN_092).

    Example:
    ```mlir
    %t = eco.tag_word %v [3] : !eco.value -> !eco.value
    ```
  }];

  let arguments = (ins Eco_Value:$value, I64Attr:$index);
  let results = (outs Eco_Value:$result);

  let hasVerifier = 1;

  let assemblyFormat = "$value `[` $index `]` attr-dict `:` type($value) `->` type($result)";
}

def Eco_UntagOp : Eco_Op<"untag", [Pure]> {
  let summary = "Clear a tagged-union word's constructor index";
  let description = [{
    The word with bits 43-52 cleared (HEAP_086): `llvm.ptrmask(v, ~(1023 << 43))`,
    which keeps the result a pointer derived from `v`. Emitted only for tagged
    types, before a projection or before passing a bare field on (CGEN_093).

    Example:
    ```mlir
    %f = eco.untag %t : !eco.value -> !eco.value
    ```
  }];

  let arguments = (ins Eco_Value:$value);
  let results = (outs Eco_Value:$result);

  let assemblyFormat = "$value attr-dict `:` type($value) `->` type($result)";
}

def Eco_IsWordOp : Eco_Op<"is_word", [Pure]> {
  let summary = "Test whether a value is exactly one embedded constant word";
  let description = [{
    True when `value` is the word `(index << 43) | 0b100 | constant`: with
    `constant` 2, the Empty constant (`index` 0) or the spare word of level
    `index`; with `constant` 3, the null-cons word of declaration index `index`.
    The compiler uses it to test for the nullary constructor of a nullable type,
    which is that type's null word (CGEN_090, HEAP_085). The word is given by its
    two parts so that no attribute is wider than 52 bits.

    Example:
    ```mlir
    %c = eco.is_word %value [2, 1] : !eco.value -> i1
    ```
  }];

  let arguments = (ins Eco_Value:$value, I64Attr:$constant, I64Attr:$index);
  let results = (outs I1:$result);

  let hasVerifier = 1;

  let assemblyFormat = "$value `[` $constant `,` $index `]` attr-dict `:` type($value) `->` type($result)";
}

//===----------------------------------------------------------------------===//
// 3. Type-Specific Construction and Projection Operations
//===----------------------------------------------------------------------===//
//
// Type-specific construction and projection ops enforce HEAP_015: header tag
// must match the concrete runtime type.
//

//===----------------------------------------------------------------------===//
// List Operations (Cons / Nil)
//===----------------------------------------------------------------------===//

def Eco_ListConstructOp : Eco_Op<"construct.list", [Pure]> {
  let summary = "Construct a list Cons cell";
  let description = [{
    Allocate a list cons cell: head :: tail.

    Head can be boxed (!eco.value) or unboxed primitive (i64, f64, i32 Char).
    Tail is always boxed (!eco.value). Nil is represented as an embedded
    constant via `eco.constant Nil`, not heap-allocated.

    `head_unboxed` is a boolean flag (true iff head is a primitive).
    `head_kind` is the 2-bit slot kind stored into `cons->header.unboxed`
    slot 0: `00` = boxed HPointer, `01` = Int, `10` = Float, `11` = Char.

    Example:
    ```mlir
    %cons = eco.construct.list %head, %tail <{head_unboxed = false, head_kind = 0}>
      : !eco.value, !eco.value -> !eco.value
    ```
  }];

  let arguments = (ins
    Eco_AnyValueOrAggregate:$head,
    Eco_Value:$tail,
    DefaultValuedAttr<BoolAttr, "false">:$head_unboxed,
    DefaultValuedAttr<I64Attr, "0">:$head_kind
  );
  let results = (outs Eco_Value:$result);

  // SD-4: head_kind must equal the head's type kind (CGEN_026).
  let hasVerifier = 1;

  let assemblyFormat = "$head `,` $tail prop-dict attr-dict `:` type($head) `,` type($tail) `->` type($result)";
}

def Eco_ListHeadOp : Eco_Op<"project.list_head", [Pure]> {
  let summary = "Project head of a list Cons cell";
  let description = [{
    Project the head field of a non-empty list (Cons cell).
    Result type depends on whether head is unboxed.

    Operand may be either `!eco.value` (heap Cons — current heap-load
    lowering) or `!eco.cons<head, tail>` (value-level cons — lowers to
    LLVM extractvalue at index 0).

    Example:
    ```mlir
    %head = eco.project.list_head %list : !eco.value -> !eco.value
    ```
  }];

  let arguments = (ins Eco_ConsOrValue:$list);
  let results = (outs Eco_AnyValueOrAggregate:$head);

  let assemblyFormat = "$list attr-dict `:` type($list) `->` type($head)";
  let hasFolder = 1; // kernel-opt-10: fold through a dominating eco.construct.*
}

def Eco_ListTailOp : Eco_Op<"project.list_tail", [Pure]> {
  let summary = "Project tail of a list Cons cell";
  let description = [{
    Project the tail field of a non-empty list (Cons cell).
    Tail is always a boxed list pointer (!eco.value).

    Operand may be either `!eco.value` (heap Cons) or
    `!eco.cons<head, tail>` (value-level cons; tail is fixed to
    `!eco.value` for now). Lowering dispatches on the converted operand
    LLVM type.

    Example:
    ```mlir
    %tail = eco.project.list_tail %list : !eco.value -> !eco.value
    ```
  }];

  let arguments = (ins Eco_ConsOrValue:$list);
  let results = (outs Eco_Value:$tail);

  let assemblyFormat = "$list attr-dict `:` type($list) `->` type($tail)";
  let hasFolder = 1; // kernel-opt-10: fold through a dominating eco.construct.*
}

//===----------------------------------------------------------------------===//
// Tuple Operations
//===----------------------------------------------------------------------===//

def Eco_Tuple2ConstructOp : Eco_Op<"construct.tuple2", [Pure]> {
  let summary = "Construct a 2-tuple";
  let description = [{
    Construct a 2-tuple value. Elements may be boxed (!eco.value) or
    unboxed primitives (i64, f64, i32 Char).

    Each slot occupies 2 bits of `unboxed_bitmap`: `00` = boxed HPointer,
    `01` = Int, `10` = Float, `11` = Char. Slot i's kind lives at bits
    [2i, 2i+1]. Tuple2 uses 4 bits (slots 0 and 1).

    Example:
    ```mlir
    %tuple = eco.construct.tuple2 %a, %b <{unboxed_bitmap = 0}>
      : !eco.value, !eco.value -> !eco.value
    ```
  }];

  let arguments = (ins
    Eco_AnyValueOrAggregate:$a,
    Eco_AnyValueOrAggregate:$b,
    DefaultValuedAttr<I64Attr, "0">:$unboxed_bitmap
  );
  let results = (outs Eco_Value:$result);

  // SD-4: unboxed_bitmap must equal the operand type kinds (CGEN_026).
  let hasVerifier = 1;

  let assemblyFormat = "$a `,` $b prop-dict attr-dict `:` type($a) `,` type($b) `->` type($result)";
}

def Eco_Tuple3ConstructOp : Eco_Op<"construct.tuple3", [Pure]> {
  let summary = "Construct a 3-tuple";
  let description = [{
    Construct a 3-tuple value.

    Each slot occupies 2 bits of `unboxed_bitmap`: `00` = boxed HPointer,
    `01` = Int, `10` = Float, `11` = Char. Slot i's kind lives at bits
    [2i, 2i+1]. Tuple3 uses 6 bits (slots 0, 1, 2).

    Example:
    ```mlir
    %tuple = eco.construct.tuple3 %a, %b, %c <{unboxed_bitmap = 0}>
      : !eco.value, !eco.value, !eco.value -> !eco.value
    ```
  }];

  let arguments = (ins
    Eco_AnyValueOrAggregate:$a,
    Eco_AnyValueOrAggregate:$b,
    Eco_AnyValueOrAggregate:$c,
    DefaultValuedAttr<I64Attr, "0">:$unboxed_bitmap
  );
  let results = (outs Eco_Value:$result);

  // SD-4: unboxed_bitmap must equal the operand type kinds (CGEN_026).
  let hasVerifier = 1;

  let assemblyFormat = "$a `,` $b `,` $c prop-dict attr-dict `:` type($a) `,` type($b) `,` type($c) `->` type($result)";
}

def Eco_Tuple2ProjectOp : Eco_Op<"project.tuple2", [Pure]> {
  let summary = "Project field from 2-tuple";
  let description = [{
    Project element 0 or 1 from a 2-tuple. Result type is the concrete
    SSA type (primitive or !eco.value) based on unboxed status.

    Operand may be either `!eco.value` (heap-backed Tuple2 — existing
    heap-load lowering) or `!eco.tuple2<...>` (value-level aggregate —
    lowers to LLVM extractvalue).

    `layout` (optional; set by the compiler only under the JVM profile's
    `projectionLayouts` switch, JVM_CGEN_009) is the layout of the object read:
    one slot kind per slot, in slot order (0 boxed, 1 Int, 2 Float, 3 Char),
    as `slot_kinds` on the construct op of the same object. Unlike a
    construct, whose layout the lowering derives from its operand types, a
    projection has no operand that carries the layout, so the compiler states
    it here. The verifier checks that `field` is within it, that it has
    exactly 2 entries, and that the kind at `field` is the result type's (i64 1, f64 2, i32 3,
    anything else 0; a Bool field is boxed and read as `!eco.value`). The
    native lowering ignores it; the JVM backend keys its per-layout classes
    by it (plans/jvm-phase3-01-layout-attribute.md, F5/F6).

    Example:
    ```mlir
    %first = eco.project.tuple2 %tuple[0] : !eco.value -> !eco.value
    %n     = eco.project.tuple2 %tuple[1] <{layout = array<i8: 0, 1>}> : !eco.value -> i64
    %a     = eco.project.tuple2 %agg[0]   : !eco.tuple2<i64, !eco.value> -> i64
    ```
  }];

  let arguments = (ins Eco_Tuple2OrValue:$tuple, I64Attr:$field,
                       OptionalAttr<DenseI8ArrayAttr>:$layout);
  let results = (outs Eco_AnyValueOrAggregate:$result);

  let assemblyFormat = "$tuple `[` $field `]` prop-dict attr-dict `:` type($tuple) `->` type($result)";
  let hasVerifier = 1; // `layout` against field and result type (JVM_CGEN_009)
  let hasFolder = 1; // kernel-opt-10: fold through a dominating eco.construct.*
}

def Eco_Tuple3ProjectOp : Eco_Op<"project.tuple3", [Pure]> {
  let summary = "Project field from 3-tuple";
  let description = [{
    Project element 0, 1, or 2 from a 3-tuple.

    Operand may be either `!eco.value` or `!eco.tuple3<...>`; lowering
    dispatches on the converted operand LLVM type.

    `layout` (optional; set by the compiler only under the JVM profile's
    `projectionLayouts` switch, JVM_CGEN_009) is the layout of the object read:
    one slot kind per slot, in slot order (0 boxed, 1 Int, 2 Float, 3 Char),
    as `slot_kinds` on the construct op of the same object. Unlike a
    construct, whose layout the lowering derives from its operand types, a
    projection has no operand that carries the layout, so the compiler states
    it here. The verifier checks that `field` is within it, that it has
    exactly 3 entries, and that the kind at `field` is the result type's (i64 1, f64 2, i32 3,
    anything else 0; a Bool field is boxed and read as `!eco.value`). The
    native lowering ignores it; the JVM backend keys its per-layout classes
    by it (plans/jvm-phase3-01-layout-attribute.md, F5/F6).

    Example:
    ```mlir
    %second = eco.project.tuple3 %tuple[1] : !eco.value -> !eco.value
    %x      = eco.project.tuple3 %tuple[2] <{layout = array<i8: 0, 0, 2>}> : !eco.value -> f64
    ```
  }];

  let arguments = (ins Eco_Tuple3OrValue:$tuple, I64Attr:$field,
                       OptionalAttr<DenseI8ArrayAttr>:$layout);
  let results = (outs Eco_AnyValueOrAggregate:$result);

  let assemblyFormat = "$tuple `[` $field `]` prop-dict attr-dict `:` type($tuple) `->` type($result)";
  let hasVerifier = 1; // `layout` against field and result type (JVM_CGEN_009)
  let hasFolder = 1; // kernel-opt-10: fold through a dominating eco.construct.*
}

//===----------------------------------------------------------------------===//
// Record Operations
//===----------------------------------------------------------------------===//

def Eco_RecordConstructOp : Eco_Op<"construct.record", [Pure]> {
  let summary = "Construct an Elm record";
  let description = [{
    Construct a record with a fixed set of fields. `field_count` gives
    the slot count.

    `slot_kinds` holds one kind per field (0 boxed, 1 Int, 2 Float, 3 Char)
    and must equal the kinds of the field operands (REP_BOUNDARY_002); the
    lowering packs slots 0..31 into the header bitmap and the rest into
    tail kind words (HEAP_019); field_count <= 2047.

    Example:
    ```mlir
    %rec = eco.construct.record(%x, %y) <{field_count = 2, slot_kinds = array<i8: 0, 0>}>
      : (!eco.value, !eco.value) -> !eco.value
    ```
  }];

  let arguments = (ins
    Variadic<Eco_AnyValueOrAggregate>:$fields,
    I64Attr:$field_count,
    // One kind (0 boxed, 1 Int, 2 Float, 3 Char) per field (HEAP_019).
    DenseI8ArrayAttr:$slot_kinds
  );
  let results = (outs Eco_Value:$result);

  let assemblyFormat = "`(` $fields `)` prop-dict attr-dict `:` functional-type($fields, $result)";

  let hasVerifier = 1;
}

def Eco_RecordProjectOp : Eco_Op<"project.record", [Pure]> {
  let summary = "Project a record field";
  let description = [{
    Project the field at a given index from a record. Result type is
    the concrete SSA type based on unboxed status.

    Operand may be either `!eco.value` (heap record — current heap-load
    lowering) or `!eco.record<...>` (value-level aggregate — lowers to
    LLVM extractvalue).

    `layout` (optional; set by the compiler only under the JVM profile's
    `projectionLayouts` switch, JVM_CGEN_009) is the layout of the object read:
    one slot kind per slot, in slot order (0 boxed, 1 Int, 2 Float, 3 Char),
    as `slot_kinds` on the construct op of the same object. Unlike a
    construct, whose layout the lowering derives from its operand types, a
    projection has no operand that carries the layout, so the compiler states
    it here. The verifier checks that `field_index` is within it, that it has
    at most 2047 entries (HEAP_019), and that the kind at `field_index` is the result type's (i64 1, f64 2, i32 3,
    anything else 0; a Bool field is boxed and read as `!eco.value`). The
    native lowering ignores it; the JVM backend keys its per-layout classes
    by it (plans/jvm-phase3-01-layout-attribute.md, F5/F6).

    Example:
    ```mlir
    %x = eco.project.record %rec[0] : !eco.value -> !eco.value
    %n = eco.project.record %rec[0] <{layout = array<i8: 1, 0>}> : !eco.value -> i64
    ```
  }];

  let arguments = (ins Eco_RecordOrValue:$record, I64Attr:$field_index,
                       OptionalAttr<DenseI8ArrayAttr>:$layout);
  let results = (outs Eco_AnyValueOrAggregate:$result);

  let assemblyFormat = "$record `[` $field_index `]` prop-dict attr-dict `:` type($record) `->` type($result)";
  let hasVerifier = 1; // `layout` against field and result type (JVM_CGEN_009)
  let hasFolder = 1; // kernel-opt-10: fold through a dominating eco.construct.*
}

//===----------------------------------------------------------------------===//
// Custom ADT Operations
//===----------------------------------------------------------------------===//

def Eco_CustomConstructOp : Eco_Op<"construct.custom", [Pure]> {
  let summary = "Construct a custom ADT value";
  let description = [{
    Create a custom algebraic data type (ADT) value for a user-defined type.
    This is ONLY for custom ADTs (Maybe, Result, user types), NOT for:
    - Lists (use eco.construct.list)
    - Tuples (use eco.construct.tuple2, eco.construct.tuple3)
    - Records (use eco.construct.record)

    The tag is the numeric constructor discriminant. The size must match
    the number of field operands.

    `slot_kinds` holds one kind per field (0 boxed, 1 Int, 2 Float, 3 Char)
    and must equal the kinds of the field operands; the lowering packs
    slots 0..23 into the header bitmap (beside the 16-bit ctor) and the rest
    into tail kind words (HEAP_019); size <= 2040.

    The optional constructor attribute is for MLIR readability only and is
    not stored at runtime. Debug printing uses generic Ctor1, Ctor2, etc.

    With `hash_slot`, the object ends in a hash slot (HEAP_090): one more word
    after the extension kind words, and `Header.refcount` bit 14 set. The slot
    is written by the `eco.hashed.view` that must use the result; the front end
    sets the attribute only for `Hash.hashed (Ctor ...)` (CGEN_097). Such a
    construct is never merged into an allocation group.

    Example:
    ```mlir
    %just = eco.construct.custom(%inner) <{tag = 1, size = 1, slot_kinds = array<i8: 0>, constructor = "Just"}> : (!eco.value) -> !eco.value
    ```
  }];

  let arguments = (ins
    Variadic<Eco_AnyValueOrAggregate>:$fields,
    I64Attr:$tag,
    I64Attr:$size,
    OptionalAttr<StrAttr>:$constructor,
    // One kind (0 boxed, 1 Int, 2 Float, 3 Char) per field (HEAP_019).
    DenseI8ArrayAttr:$slot_kinds,
    // The object ends in a hash slot (HEAP_090).
    UnitAttr:$hash_slot
  );
  let results = (outs Eco_Value:$result);

  let hasVerifier = 1;

  let assemblyFormat = "`(` $fields `)` prop-dict attr-dict `:` functional-type($fields, $result)";
}

def Eco_CustomProjectOp : Eco_Op<"project.custom", [Pure]> {
  let summary = "Project field from custom ADT value";
  let description = [{
    Project field at given index from a Custom ADT value.
    Only use for Custom ADTs, not for Lists/Tuples/Records.

    Operand may be either `!eco.value` (heap Custom — current heap-load
    lowering) or `!eco.custom<...>` (value-level aggregate — lowers to
    LLVM extractvalue).

    `layout` (optional; set by the compiler only under the JVM profile's
    `projectionLayouts` switch, JVM_CGEN_009) is the layout of the object read:
    one slot kind per slot, in slot order (0 boxed, 1 Int, 2 Float, 3 Char),
    as `slot_kinds` on the construct op of the same object. Unlike a
    construct, whose layout the lowering derives from its operand types, a
    projection has no operand that carries the layout, so the compiler states
    it here. The verifier checks that `field_index` is within it, that it has
    at most 2040 entries (HEAP_019), and that the kind at `field_index` is the result type's (i64 1, f64 2, i32 3,
    anything else 0; a Bool field is boxed and read as `!eco.value`). The
    native lowering ignores it; the JVM backend keys its per-layout classes
    by it (plans/jvm-phase3-01-layout-attribute.md, F5/F6). It names no
    constructor tag: those classes are keyed by layout alone (F5), and the
    object's tag is read from the object (`eco.get_tag`).

    Example:
    ```mlir
    %inner = eco.project.custom %just[0] : !eco.value -> !eco.value
    %c     = eco.project.custom %ctor[1] <{layout = array<i8: 0, 3>}> : !eco.value -> i32
    ```
  }];

  let arguments = (ins Eco_CustomOrValue:$container, I64Attr:$field_index,
                       OptionalAttr<DenseI8ArrayAttr>:$layout);
  let results = (outs Eco_AnyValueOrAggregate:$result);

  let assemblyFormat = "$container `[` $field_index `]` prop-dict attr-dict `:` type($container) `->` type($result)";
  let hasVerifier = 1; // `layout` against field and result type (JVM_CGEN_009)
  let hasFolder = 1; // kernel-opt-10: fold through a dominating eco.construct.*
}

//===----------------------------------------------------------------------===//
// 4. Call and Closure Operations
//===----------------------------------------------------------------------===//

def Eco_CallOp : Eco_Op<"call", [
    DeclareOpInterfaceMethods<SymbolUserOpInterface>,
    DeclareOpInterfaceMethods<MemoryEffectsOpInterface>
]> {
  let summary = "Call function or closure";
  let description = [{
    Function/closure application. Used for both direct calls to known
    functions and indirect calls through closures.

    For direct calls, specify the callee attribute:
    ```mlir
    %result = eco.call @function_name(%arg1, %arg2)
      : (!eco.value, i64) -> !eco.value
    ```

    For indirect calls, omit callee and pass closure as first operand.
    The remaining_arity attribute specifies how many arguments the closure
    needs. This must equal the number of additional operands (saturated call).
    ```mlir
    %result = "eco.call"(%closure, %arg) {remaining_arity = 1 : i64}
      : (!eco.value, !eco.value) -> !eco.value
    ```

    For partial application of closures, use eco.papExtend instead.

    Set musttail = true for tail calls that must be compiled as proper
    tail calls (for tail recursion). The call must be in tail position.

    Purity channel (kernel-opt-12). The discardable unit attribute
    `eco.cse_safe` is stamped at emission for direct calls whose
    Compiler.IR.Kernel.Facts row derives `droppable`
    (cseSafe && totality == Total). It licenses exactly two transforms:

      * MERGE two identical calls that are in the same dominance scope;
      * ERASE a call whose results are unused.

    It does NOT license speculation or motion (eco.call implements no
    ConditionallySpeculatable), and it is INVALID after EcoGCPrepare, which
    strips the attribute. A call
    WITHOUT the attribute reports conservative read+write on the default
    resource — identical in practice to having no effect interface at all.
    Never valid on an indirect call or a musttail call.
  }];

  let arguments = (ins
    Variadic<Eco_AnyValueOrAggregate>:$operands,
    OptionalAttr<FlatSymbolRefAttr>:$callee,
    OptionalAttr<BoolAttr>:$musttail,
    OptionalAttr<I64Attr>:$remaining_arity  // For indirect calls
  );
  let results = (outs Variadic<Eco_AnyValue>:$results);

  let hasVerifier = 1;
}

def Eco_PapCreateOp : Eco_Op<"papCreate", [
    Pure,
    DeclareOpInterfaceMethods<SymbolUserOpInterface>]> {
  let summary = "Create partial application closure";
  let description = [{
    Create a closure representing a partial application (PAP) of a function
    with some captured arguments. The remaining arity after creation is
    (arity - num_captured).

    `slot_kinds[i]` in {0 boxed, 1 Int, 2 Float, 3 Char} is the kind of
    captured operand i; it must equal the operand's MLIR type kind (i64 -> 1,
    f64 -> 2, i32 -> 3, !eco.value -> 0); an empty array for zero captures.
    The closure's kinds for uncaptured params come from the target
    signature. Stage arity <= 2047, captures
    <= 2046 (HEAP_078).

    `function` names the closure's evaluator, whose parameters are the
    captures followed by the remaining params (`arity` in all). For a
    closure with captures that is the fast clone (funcName$cap), and
    closures with captures also have:
    - `_fast_evaluator`: the same symbol as `function` (verified)
    - `_closure_kind`: Integer ID or "heterogeneous" (omit if unknown)

    Zero-capture closures have no _fast_evaluator or _closure_kind; their
    `function` is the target itself (a kernel function for kernel PAPs).

    Example:
    ```mlir
    // Partially apply `add` with first argument captured as i64
    %add_5 = eco.papCreate @add$cap(%five) {
      arity = 2 : i64,
      num_captured = 1 : i64,
      slot_kinds = array<i8: 1>,
      _fast_evaluator = @add$cap,
      _closure_kind = 42 : i64
    } : (i64) -> !eco.value
    ```
  }];

  let arguments = (ins
    Variadic<Eco_AnyValue>:$captured,
    FlatSymbolRefAttr:$function,
    I64Attr:$arity,
    I64Attr:$num_captured,
    // One kind per captured operand. Defaults to the empty array: the front end
    // omits it on a zero-capture papCreate; a missing non-empty one fails the
    // verifier's length check (slot_kinds length (0) != capture count).
    DefaultValuedAttr<DenseI8ArrayAttr, "{}">:$slot_kinds,
    OptionalAttr<FlatSymbolRefAttr>:$_fast_evaluator,
    OptionalAttr<AnyAttr>:$_closure_kind,
    DefaultValuedAttr<I8Attr, "0">:$_result_kind
  );
  let results = (outs Eco_Value:$result);

  let hasVerifier = 1;
}

def Eco_PapCreateGroupOp : Eco_Op<"papCreateGroup", [
    Pure,
    DeclareOpInterfaceMethods<SymbolUserOpInterface>]> {
  let summary = "Create a group of mutually-recursive PAP closures atomically";
  let description = [{
    Allocates N sibling closures in a single contiguous runtime region and
    wires cross-sibling captures after all HPointers are known. This
    eliminates the SSA-dominance problem of mutual let-rec closures (where
    sibling A needs sibling B's HPointer as a capture, but B is not yet
    defined at A's papCreate) without introducing a write barrier: all
    siblings are co-allocated in the same generation so there is no
    old->young pointer.

    Operand layout:
      [sibling0_captures..., sibling1_captures..., ...,
       siblingN-1_captures...]
    Per-sibling capture count is `capture_counts[i]`; the captures for
    sibling i live at operands[prefix_i .. prefix_i + capture_counts[i]),
    and the operand count equals `sum(capture_counts)`.

    Results: N `!eco.value` HPointers in sibling order.

    Attributes:
    - `functions`: ArrayAttr of FlatSymbolRefAttr, one per sibling,
      the sibling's evaluator: its $cap clone. Group members all have
      captures (cross-edges count as captures), so every sibling has one.
    - `fast_evaluators`: ArrayAttr of FlatSymbolRefAttr, one per sibling,
      equal to `functions` (verified).
    - `arities`: I64 ArrayAttr, one entry per sibling.
    - `num_captured`: I64 ArrayAttr, single source of truth for each
      sibling's Closure.n_values. Must satisfy
      `num_captured[i] == capture_counts[i] +
        count{(p,c,s) in cross_edges | c == i}`.
    - `slot_kinds`: ArrayAttr with one DenseI8ArrayAttr per sibling, of
      length num_captured[i]: the kinds of the non-sibling captures
      (0 boxed, 1 Int, 2 Float, 3 Char; equal to the operand's MLIR type
      kind), then 0 for each sibling-closure slot.
    - `capture_counts`: I64 ArrayAttr, non-sibling capture count per
      sibling, used to partition the operand list.
    - `cross_edges`: I64 ArrayAttr, flat triples of
      [producer, consumer, slot]. Cross-edge slots must be boxed
      (slot_kinds[consumer][slot] == 0).
  }];

  let arguments = (ins
    Variadic<Eco_AnyValue>:$operands,
    ArrayAttr:$functions,
    ArrayAttr:$fast_evaluators,
    I64ArrayAttr:$arities,
    I64ArrayAttr:$num_captured,
    ArrayAttr:$slot_kinds,                             // per sibling: DenseI8ArrayAttr, length num_captured[i]
    I64ArrayAttr:$capture_counts,
    I64ArrayAttr:$cross_edges,
    OptionalAttr<I64ArrayAttr>:$_result_kinds
  );
  let results = (outs Variadic<Eco_Value>:$closures);

  let hasVerifier = 1;
}

def Eco_PapExtendOp : Eco_Op<"papExtend", [
    DeclareOpInterfaceMethods<SymbolUserOpInterface>]> {
  let summary = "Extend closure with more arguments (typed or generic apply)";
  let description = [{
    Extend an existing partial application (closure) with more arguments.
    Operates in two modes:

    **Typed mode** (remaining_arity present):
    Compile-time saturation check. If remaining_arity == newargs.size(), this
    is a saturated call that invokes the evaluator and returns the result.
    Otherwise, returns a new closure with additional captured arguments.
    CGEN_052 and CGEN_056 are enforced. Result type may be a typed ABI value.
    A saturated call stamped with `_fast_evaluator` and `_capture_abi` calls
    the fast clone directly; otherwise it goes through the runtime.

    **Generic mode** (remaining_arity absent):
    Saturation is decided at RUNTIME, inside `eco_apply_closure_eval` — the
    lowering does NOT branch on it. It builds a typed args buffer plus an
    `EvalParamLayout` and calls that helper, which reads the closure header and
    handles under-/exactly-/over-saturated itself:
    - Under-saturated: returns new PAP (!eco.value)
    - Exactly saturated: calls evaluator, returns result
    - Over-saturated: saturates, then chains to result closure

    With `ECO_SAT_FAST` on, EcoToLLVM additionally brackets that sequence with
    the `__eco_sat_begin`/`__eco_sat_end` markers, and the backend's
    `expandSatMarkers` puts a compiled fast edge in front of it that calls the
    closure's arity-monomorphised `$sat` entry directly when the closure's
    remaining arity, result kind and slot kinds all match the site.
    Result type may be !eco.value, or a primitive (i64/f64/i32) when Mono
    types the call as a primitive return — in that case the JIT lowers
    with the matching `desired_kind` and the runtime writes the primitive
    straight into the result slot. CGEN_052/CGEN_056 do not apply. Typed
    closure calling attributes are ignored. `_call_kind =
    "segmentation_unknown"` selects the typed-args-buffer lowering; any other
    value, or none, selects the generic-apply lowering.

    `slot_kinds[i]` in {0 boxed, 1 Int, 2 Float, 3 Char} is the kind of
    new-arg i; it must equal the operand's MLIR type kind. At most 2047
    new-args.

    For typed closure calling (typed mode only):
    - `_fast_evaluator`: Fast clone symbol (the `$cap` clone)
    - `_capture_abi`: Capture types of that clone's leading parameters

    `_call_kind` records the front end's call classification
    (e.g. "generic_apply", "segmentation_unknown", "singleton_fast",
    "direct_known_segmentation"); only generic-mode lowering reads it.

    `_stage_hint = h` (a discardable i64 attribute of generic mode, not
    declared below) says that the closure's lambda set takes h arguments in
    its first stage. It is advisory (CGEN_094): only EcoPAPSimplify reads it,
    to keep from fusing a following extend into this one past h, and no
    lowering does.

    Examples:
    ```mlir
    // Typed mode: saturated call with known remaining arity
    %result = eco.papExtend %closure(%arg) {
      remaining_arity = 1 : i64,
      slot_kinds = array<i8: 1>,
      _fast_evaluator = @add$cap
    } : !eco.value, (i64) -> i64

    // Generic mode: runtime saturation check, result always !eco.value
    %result = eco.papExtend %closure(%arg0, %arg1) {
      slot_kinds = array<i8: 0, 0>
    } : !eco.value, (!eco.value, !eco.value) -> !eco.value
    ```
  }];

  let arguments = (ins
    Eco_Value:$closure,
    Variadic<Eco_AnyValue>:$newargs,
    OptionalAttr<I64Attr>:$remaining_arity,
    // One kind per newarg; defaults to empty as on papCreate.
    DefaultValuedAttr<DenseI8ArrayAttr, "{}">:$slot_kinds,
    OptionalAttr<FlatSymbolRefAttr>:$_fast_evaluator,
    OptionalAttr<StrAttr>:$_call_kind,
    DefaultValuedAttr<I8Attr, "0">:$_result_kind
  );
  let results = (outs Eco_AnyValue:$result);

  let hasVerifier = 1;
}

def Eco_ProjectClosureOp : Eco_Op<"project.closure", [Pure]> {
  let summary = "Project a captured value from a closure";
  let description = [{
    Load a captured value from a closure at the specified index.
    Used in the generic clone body to extract captures before
    calling the fast clone.

    The `index` attribute specifies which capture to load (0-indexed).
    The `is_unboxed` attribute indicates whether the capture is stored
    as an unboxed primitive.

    Operand may be either `!eco.value` (heap closure — existing closure
    lowering in `EcoToLLVMClosures.cpp`) or `!eco.closure_env<...>`
    (value-level env — handled by a small parallel pattern in
    `EcoToLLVMValueAgg.cpp` that emits `extractvalue` at the requested
    index). The heavy closure dispatch file is intentionally untouched
    in Phase 0.

    Example:
    ```mlir
    // Load the first capture (unboxed i64) from closure
    %cap0 = eco.project.closure %closure {
      index = 0 : i64,
      is_unboxed = true
    } : (!eco.value) -> i64

    // Load the second capture (boxed value) from closure
    %cap1 = eco.project.closure %closure {
      index = 1 : i64,
      is_unboxed = false
    } : (!eco.value) -> !eco.value
    ```
  }];

  let arguments = (ins
    Eco_ClosureOrEnv:$closure,
    I64Attr:$index,
    DefaultValuedAttr<BoolAttr, "false">:$is_unboxed
  );
  let results = (outs Eco_AnyValue:$result);

  let hasVerifier = 1;
}

//===----------------------------------------------------------------------===//
// 5. Allocation and GC Operations
//===----------------------------------------------------------------------===//

def Eco_AllocateOp : Eco_Op<"allocate"> {
  let summary = "Generic heap allocation";
  let description = [{
    Allocate a heap object of the specified size. This is a low-level
    operation typically introduced during lowering of eco.construct.

    The type attribute identifies the object type for GC purposes.
    If needs_root is true, the allocation is registered as a GC root
    during construction (for multi-field objects being initialized).

    Example:
    ```mlir
    %obj = eco.allocate %size <{type = @"Custom.MyType", needs_root = true}> : (i64) -> !eco.value
    ```
  }];

  let arguments = (ins
    Eco_Int:$size,
    FlatSymbolRefAttr:$type,
    BoolAttr:$needs_root
  );
  let results = (outs Eco_Value:$result);

  let assemblyFormat = "$size prop-dict attr-dict `:` type($size) `->` type($result)";
}

def Eco_AllocateStringOp : Eco_Op<"allocate_string"> {
  let summary = "Allocate string storage";
  let description = [{
    Allocate storage for a string of the specified length (in UTF-16 code
    units). The string content must be written separately after allocation.

    Representation: always allocates a flat `Tag_String` leaf. Runtime ops
    may later return slices (`Tag_StringSlice`) or ropes (`Tag_StringRope`)
    when transforming such leaves; allocate_string itself does not.

    Example:
    ```mlir
    %str = eco.allocate_string <{length = 100 : i64}> : !eco.value
    ```
  }];

  let arguments = (ins
    I64Attr:$length
  );
  let results = (outs Eco_Value:$result);

  let assemblyFormat = "prop-dict attr-dict `:` type($result)";
}

def Eco_AllocateClosureOp : Eco_Op<"allocate_closure", [
    DeclareOpInterfaceMethods<SymbolUserOpInterface>]> {
  let summary = "Allocate closure object";
  let description = [{
    Allocate a closure object for the specified function with space for
    values. The `arity` specifies the total number of value slots (max_values),
    which should equal num_captured + num_remaining_args.

    Example:
    ```mlir
    %closure = eco.allocate_closure <{function = @my_func, arity = 3 : i64}> : !eco.value
    ```
  }];

  let arguments = (ins
    FlatSymbolRefAttr:$function,
    I64Attr:$arity
  );
  let results = (outs Eco_Value:$result);

  let assemblyFormat = "prop-dict attr-dict `:` type($result)";
}

//===----------------------------------------------------------------------===//
// 6. Global State Operations
//===----------------------------------------------------------------------===//

def Eco_GlobalOp : Eco_Op<"global", [
    Symbol,
    SymbolName,
    DeclareOpInterfaceMethods<SymbolUserOpInterface>
]> {
  let summary = "Declare global variable";
  let description = [{
    Declare a global variable managed by the runtime/GC. Global variables
    are registered as GC roots and can hold eco.value pointers.

    Example:
    ```mlir
    eco.global @my_global : !eco.value
    eco.global @initialized_global = @init_func : !eco.value
    ```
  }];

  let arguments = (ins
    SymbolNameAttr:$sym_name,
    OptionalAttr<FlatSymbolRefAttr>:$initializer
  );
  let results = (outs);

  let assemblyFormat = "$sym_name (`=` $initializer^)? attr-dict";

  // SymbolOpInterface has no default visibility accessors since LLVM 24; these
  // read and write `sym_visibility` as its old defaults did.
  let extraClassDeclaration = [{
    ::mlir::SymbolTable::Visibility getVisibility() {
      return ::mlir::SymbolTable::getSymbolVisibility(getOperation());
    }
    void setVisibility(::mlir::SymbolTable::Visibility vis) {
      ::mlir::SymbolTable::setSymbolVisibility(getOperation(), vis);
    }
  }];
}

def Eco_LoadGlobalOp : Eco_Op<"load_global", [
    DeclareOpInterfaceMethods<SymbolUserOpInterface>
]> {
  let summary = "Load from global variable";
  let description = [{
    Load the current value from a global variable.

    Example:
    ```mlir
    %value = eco.load_global @my_global : !eco.value
    ```
  }];

  let arguments = (ins FlatSymbolRefAttr:$global);
  let results = (outs Eco_Value:$result);

  let assemblyFormat = "$global attr-dict";
}

def Eco_StoreGlobalOp : Eco_Op<"store_global", [
    DeclareOpInterfaceMethods<SymbolUserOpInterface>
]> {
  let summary = "Store to global variable";
  let description = [{
    Store a value to a global variable.

    Example:
    ```mlir
    eco.store_global %value, @my_global : !eco.value
    ```
  }];

  let arguments = (ins
    Eco_Value:$value,
    FlatSymbolRefAttr:$global
  );
  let results = (outs);

  let assemblyFormat = "$value `,` $global attr-dict";
}

//===----------------------------------------------------------------------===//
// 7. Type Conversion Operations
//===----------------------------------------------------------------------===//

def Eco_BoxOp : Eco_Op<"box", [Pure]> {
  let summary = "Box primitive value to eco.value";
  let description = [{
    Box an unboxed primitive value (i64, f64, i32, i1) into an eco.value.
    This allocates an ElmInt, ElmFloat, or ElmChar object; Bool (i1) maps
    to the embedded True/False constant; no allocation occurs for Bool.

    Example:
    ```mlir
    %boxed = eco.box %int_val : i64 -> !eco.value
    %boxed_float = eco.box %float_val : f64 -> !eco.value
    ```
  }];

  let arguments = (ins Eco_AnyValue:$value);
  let results = (outs Eco_Value:$result);

  let assemblyFormat = "$value attr-dict `:` type($value) `->` type($result)";
}

def Eco_UnboxOp : Eco_Op<"unbox", [Pure]> {
  let summary = "Unbox eco.value to primitive";
  let description = [{
    Unbox an eco.value to extract its primitive value. The eco.value must
    be of the appropriate type (ElmInt, ElmFloat, ElmChar, or Bool).

    Example:
    ```mlir
    %int_val = eco.unbox %boxed : !eco.value -> i64
    %float_val = eco.unbox %boxed_float : !eco.value -> f64
    ```
  }];

  let arguments = (ins Eco_Value:$value);
  let results = (outs Eco_AnyValue:$result);

  let assemblyFormat = "$value attr-dict `:` type($value) `->` type($result)";
}

//===----------------------------------------------------------------------===//
// 8. Constant Values (Embedded in Tagged Pointer)
//===----------------------------------------------------------------------===//

def Eco_ConstantOp : Eco_Op<"constant", [Pure]> {
  let summary = "Create embedded constant value";
  let description = [{
    Creates an embedded constant value stored directly in the HPointer word
    without heap allocation. The kind is one of the Constant codes in Heap.hpp:
    False, True, or Empty (the unified nullary/empty constant — Unit, EmptyRec,
    Nil, Nothing, and the empty string all lower to Empty). See plan D3/D6.

    Lowering sets ptr_ind (bit 2) and the 2-bit constant field (bits 0-1); the
    ptr / null_cons_idx / padding fields are 0. So the words are:
    - False → 0x4
    - True  → 0x5
    - Empty → 0x6

    Example:
    ```mlir
    %false = eco.constant False : !eco.value
    %true  = eco.constant True  : !eco.value
    %empty = eco.constant Empty : !eco.value
    ```
  }];

  let arguments = (ins Eco_ConstantKind:$kind);
  let results = (outs Eco_Value:$result);

  let assemblyFormat = "$kind attr-dict `:` type($result)";
}

def Eco_ConstantNullConsOp : Eco_Op<"constant.null_cons", [Pure]> {
  let summary = "Embedded nullary-constructor constant";
  let description = [{
    Materializes the HPointer word for a nullary constructor:
    (idx << 43) | 0b111, where idx is the ctor's zero-based declaration
    index (constant code 3 is the null-cons discriminant, HEAP_044).
    See plans/null-cons-hpointer-embedding.md §2.1.

    Example:
    ```mlir
    %lt = eco.constant.null_cons 0 : !eco.value
    ```
  }];

  let arguments = (ins I64Attr:$tag);        // declaration index
  let results = (outs Eco_Value:$result);

  let hasVerifier = 1;

  let assemblyFormat = "$tag attr-dict `:` type($result)";
}

def Eco_ConstantSpareOp : Eco_Op<"constant.spare", [Pure]> {
  let summary = "Spare null word of a nullable type";
  let description = [{
    Materializes the spare word of level `level`: `(level << 43) | 0b110`, the
    Empty constant's word with a non-zero `null_cons_idx` (HEAP_085). It is the
    null word of a nullable type whose field type can be the Empty constant or a
    null-cons word (plans/constructor-representation-followups.md F2); levels
    1 to 1023 keep nested nullable types apart.

    Example:
    ```mlir
    %n = eco.constant.spare 1 : !eco.value
    ```
  }];

  let arguments = (ins I64Attr:$level);
  let results = (outs Eco_Value:$result);

  let hasVerifier = 1;

  let assemblyFormat = "$level attr-dict `:` type($result)";
}

//===----------------------------------------------------------------------===//
// 9. Reference Counting Placeholders (Future Perceus Support)
//===----------------------------------------------------------------------===//
//
// Note: The current GC design uses tracing GC, not reference counting.
// These operations are kept as placeholders for potential future
// Perceus-style memory management experimentation. They should be
// eliminated before codegen in the current implementation.
//

def Eco_IncrefOp : Eco_Op<"incref"> {
  let summary = "Increment reference count (placeholder)";
  let description = [{
    Increment the reference count of a heap object.

    Note: Placeholder for potential Perceus-style memory management.
    Should be eliminated before LLVM lowering in tracing GC mode.
  }];

  let arguments = (ins
    Eco_Value:$value,
    I64Attr:$amount
  );
  let results = (outs);
}

def Eco_DecrefOp : Eco_Op<"decref"> {
  let summary = "Decrement reference count (placeholder)";
  let description = [{
    Decrement reference count; if it reaches zero, recursively free children.

    Note: Placeholder for potential Perceus-style memory management.
    Should be eliminated before LLVM lowering in tracing GC mode.
  }];

  let arguments = (ins Eco_Value:$value);
  let results = (outs);
}

def Eco_DecrefShallowOp : Eco_Op<"decref_shallow"> {
  let summary = "Decrement reference count non-recursively (placeholder)";
  let description = [{
    Decrement reference count without recursively freeing children (shallow).

    Note: Placeholder for potential Perceus-style memory management.
    Should be eliminated before LLVM lowering in tracing GC mode.
  }];

  let arguments = (ins Eco_Value:$value);
  let results = (outs);
}

def Eco_FreeOp : Eco_Op<"free"> {
  let summary = "Free unique object (placeholder)";
  let description = [{
    Free an object known to have reference count 1 (unique/owned).

    Note: Placeholder for potential Perceus-style memory management.
    Should be eliminated before LLVM lowering in tracing GC mode.
  }];

  let arguments = (ins Eco_Value:$value);
  let results = (outs);
}

def Eco_ResetOp : Eco_Op<"reset"> {
  let summary = "Reset object for reuse (placeholder)";
  let description = [{
    Reset an object for in-place reuse if unique; otherwise perform
    appropriate decrefs/frees.

    Note: Placeholder for potential Perceus-style memory management.
    Should be eliminated before LLVM lowering in tracing GC mode.
  }];

  let arguments = (ins Eco_Value:$value);
  let results = (outs Eco_AnyValue:$result);
}

def Eco_ResetRefOp : Eco_Op<"reset_ref"> {
  let summary = "Reset reference with update mode (placeholder)";
  let description = [{
    Variant of reset that updates a reference (pointer slot) in-place
    depending on update mode.

    Note: Placeholder for potential Perceus-style memory management.
    Should be eliminated before LLVM lowering in tracing GC mode.
  }];

  let arguments = (ins Eco_Value:$ref);
  let results = (outs Eco_AnyValue:$result);
}

//===----------------------------------------------------------------------===//
// 10. Value-level Aggregate Operations (Phase 0 escape-analysis plumbing)
//===----------------------------------------------------------------------===//
//
// `eco.make.*` ops produce SSA-only aggregate values; they are Pure, never
// allocate, and never carry heap-layout artifacts
// (`slot_kinds`, `field_count`, `head_kind`).  Phase 1 escape analysis
// rewrites non-escaping `eco.construct.*` heap ops into these.
//
// `eco.to_heap` is the boxing op for the four data-aggregate shapes
// (tuple2/3, record, custom, cons); it allocates and is not `Pure`.
// Closure realisation goes through the dedicated `eco.make.closure` op
// (Q-A): it is the only `make.*` that allocates, the only one returning
// `!eco.value`, and the only one carrying a function symbol + arity.
//

//=== Value-level constructors ============================================//

def Eco_Tuple2MakeOp : Eco_Op<"make.tuple2", [Pure]> {
  let summary = "Create unboxed 2-tuple aggregate";
  let description = [{
    Build a value-level 2-tuple aggregate. Pure; never allocates. Result is `!eco.tuple2<T0, T1>` with element types
    matching the operand SSA types.
  }];

  let arguments = (ins Eco_AnyValueOrAggregate:$a, Eco_AnyValueOrAggregate:$b);
  let results = (outs Eco_Tuple2:$result);
  // functional-type renders `(T0, T1) -> !eco.tuple2<T0, T1>` so the
  // dialect-qualified result type is preserved on round-trip.
  let assemblyFormat =
    "$a `,` $b attr-dict `:` functional-type(operands, $result)";

  let hasVerifier = 1;
}

def Eco_Tuple3MakeOp : Eco_Op<"make.tuple3", [Pure]> {
  let summary = "Create unboxed 3-tuple aggregate";

  let arguments = (ins Eco_AnyValueOrAggregate:$a, Eco_AnyValueOrAggregate:$b, Eco_AnyValueOrAggregate:$c);
  let results = (outs Eco_Tuple3:$result);
  let assemblyFormat =
    "$a `,` $b `,` $c attr-dict `:` functional-type(operands, $result)";

  let hasVerifier = 1;
}

def Eco_RecordMakeOp : Eco_Op<"make.record", [Pure]> {
  let summary = "Create unboxed record aggregate";
  let description = [{
    Build a value-level record aggregate. Field types are taken from the
    operand SSA types; the result type's parameter list must match.
  }];

  let arguments = (ins Variadic<Eco_AnyValueOrAggregate>:$fields);
  let results = (outs Eco_Record:$result);
  let assemblyFormat = "`(` $fields `)` attr-dict `:` functional-type($fields, $result)";

  let hasVerifier = 1;
}

def Eco_CustomMakeOp : Eco_Op<"make.custom", [Pure]> {
  let summary = "Create unboxed custom ADT aggregate";
  let description = [{
    Build a value-level Custom ADT aggregate. The tag attribute is the
    structural constructor discriminant (Q-B: tag stays on the op, never
    on the type).
  }];

  let arguments = (ins
    Variadic<Eco_AnyValueOrAggregate>:$fields,
    I64Attr:$tag,
    OptionalAttr<StrAttr>:$constructor
  );
  let results = (outs Eco_Custom:$result);
  let assemblyFormat = "`(` $fields `)` prop-dict attr-dict `:` functional-type($fields, $result)";

  let hasVerifier = 1;
}

def Eco_ConsMakeOp : Eco_Op<"make.cons", [Pure]> {
  let summary = "Create unboxed cons cell aggregate";
  let description = [{
    Build a value-level cons cell. Tail is fixed to `!eco.value` (matches
    the existing heap list spine); fully unboxed list spines are out of
    scope for this phase. Naming asymmetry with the existing heap op
    `eco.construct.list` is deliberate (Q-D): heap-level list constructor
    vs value-level cons cell constructor.
  }];

  let arguments = (ins Eco_AnyValueOrAggregate:$head, Eco_Value:$tail);
  let results = (outs Eco_Cons:$result);
  let assemblyFormat =
    "$head `,` $tail attr-dict `:` functional-type(operands, $result)";

  let hasVerifier = 1;
}

def Eco_ClosureEnvMakeOp : Eco_Op<"make.closure_env", [Pure]> {
  let summary = "Create unboxed closure environment aggregate";
  let description = [{
    Build a value-level closure environment from a list of captured
    values. Captures only — no function symbol or arity. Heap closures
    are realised by `eco.make.closure`, which combines this env with
    a function/arity into `!eco.value`.
  }];

  let arguments = (ins Variadic<Eco_AnyValueOrAggregate>:$captures);
  let results = (outs Eco_ClosureEnv:$result);
  let assemblyFormat = "`(` $captures `)` attr-dict `:` functional-type($captures, $result)";

  let hasVerifier = 1;
}

//=== Heap/value boundary ops =============================================//

def Eco_ToHeapOp : Eco_Op<"to_heap"> {
  let summary = "Box a data aggregate into a heap object";
  let description = [{
    Allocate a heap object matching the input aggregate kind and store
    the aggregate's fields into it. Output layout is identical to what
    the corresponding `eco.construct.*` heap op produces.

    Accepts only data-aggregate inputs (tuple2/3, record, custom, cons).
    `!eco.closure_env` is rejected by the verifier (CGEN_062) — closure
    realisation goes through `eco.make.closure`.

    Heap-layout attributes (custom `tag`, cons `head_unboxed`/`head_kind`)
    live on this op, mirroring the corresponding `eco.construct.*` shapes
    (Q-B). Unspecified attributes default to zero / inferred from operand
    types at lowering time. Tuple/record/custom kinds are always derived
    from the element types (record/custom slots past 31 / 23 in tail kind
    words, HEAP_019); the optional record/custom `slot_kinds` is verified
    when present, never trusted.

    Example:
    ```mlir
    %heap = eco.to_heap %t : !eco.tuple2<i64, !eco.value> -> !eco.value
    ```
  }];

  let arguments = (ins
    Eco_DataAggregate:$value,

    // Heap-layout attributes (per kind; only the relevant ones are read
    // at lowering time):
    DefaultValuedAttr<I64Attr, "0">:$tag,              // custom
    DefaultValuedAttr<I64Attr, "0">:$head_kind,        // cons
    DefaultValuedAttr<BoolAttr, "false">:$head_unboxed, // cons
    OptionalAttr<DenseI8ArrayAttr>:$slot_kinds          // record/custom: check only
  );
  let results = (outs Eco_Value:$result);

  let hasVerifier = 1;

  let assemblyFormat =
    "$value prop-dict attr-dict "
    "`:` functional-type($value, $result)";
}

def Eco_FromHeapOp : Eco_Op<"from_heap", [Pure]> {
  let summary = "Unbox a heap aggregate into a value-level aggregate";
  let description = [{
    Read a heap aggregate (tuple2/3, record, custom, cons) addressed by
    `!eco.value` and pack its fields into the corresponding aggregate
    SSA value (`!eco.tuple2<...>`, `!eco.record<...>`, etc.).

    `Pure` (no memory effect: the heap object is immutable in Elm).
    Mirror of `eco.to_heap` — together they form the entry/exit points
    of worker functions in Phase 3 cross-function specialisation.

    Accepts only data-aggregate result types; `!eco.closure_env` is
    rejected (CGEN_063) — closure environments come out of the
    eco_alloc_closure header path, not from a heap object.

    Example:
    ```mlir
    %t = eco.from_heap %hp : !eco.value -> !eco.tuple2<i64, i64>
    ```
  }];

  let arguments = (ins Eco_Value:$value);
  let results = (outs Eco_DataAggregate:$result);

  let hasVerifier = 1;

  let assemblyFormat =
    "$value attr-dict `:` functional-type($value, $result)";
}

def Eco_MakeClosureOp : Eco_Op<"make.closure", [
    DeclareOpInterfaceMethods<SymbolUserOpInterface>]> {
  let summary = "Realise a heap closure from a value-level environment";
  let description = [{
    Allocate a heap closure for `function` with `arity` total value slots
    and populate its captures from the input `!eco.closure_env`. Layout
    matches what `eco.allocate_closure` + capture stores produces today.

    This is the **only** `eco.make.*` op that allocates; it is the only
    one that returns `!eco.value`; it is the only one that is not
    `Pure`. Documented exception to the
    `make.*` family convention (Q-A-b, see CGEN_061).

    Example:
    ```mlir
    %clo = eco.make.closure @add$cap, %env {
      arity = 2 : i64
    } : !eco.closure_env<i64> -> !eco.value
    ```
  }];

  let arguments = (ins
    Eco_ClosureEnv:$env,
    FlatSymbolRefAttr:$function,
    I64Attr:$arity
  );
  let results = (outs Eco_Value:$result);

  let hasVerifier = 1;

  let assemblyFormat =
    "$function `,` $env prop-dict attr-dict "
    "`:` functional-type($env, $result)";
}

//===----------------------------------------------------------------------===//
// Span operations (eco.span.*, eco.string.utf8_*, eco.bytes.encoder_*)
//===----------------------------------------------------------------------===//

def Eco_ValueEqOp : Eco_Op<"value.eq", [Pure, Commutative,
    DeclareOpInterfaceMethods<SymbolUserOpInterface>]> {
  let summary = "Structural equality of two boxed values; returns i1";
  let description = [{
    Bit-exact replacement for a call to `Elm_Kernel_Utils_equal` followed by a
    boxed-Bool decode. Operands are boxed (REP_ABI_001), the result is the SSA
    i1 Bool.

    Lowers to the declare-only marker `__eco_value_eq`, which
    `expandValueEqFastPath` (EcoBackend.cpp) expands pre-RS4GC into:
      (1) word equality -> true (Utils.cpp's `if (a == b) return true` runs
          BEFORE the tag switch, so this never disagrees with the kernel --
          pointer-equal closures included);
      (2) either word has bit 2 (ptr_ind) set -> false, exactly
          equalRespectingConstants;
      (3) otherwise a gc-leaf call to Elm_Kernel_Utils_equal, decoded by
          comparing against the True word (0x5).

    `Pure` is sound for the same reason as eco.string.cmp_order: every Eco heap
    value is immutable after construction, and SSA dominance already prevents
    motion above the operands' defs. It ALSO required the tag-mismatch stderr
    trace to be gone -- kernel-opt-07 deleted it, which is what unblocked this
    trait; do not re-introduce an observable effect on the equality path.

    The JVM lowering reads a discardable type of the operands (JVM_EQ_002): `type_id`, a
    type-table id, or `type`, a symbol naming an `eco.type_desc` (the verifier checks it does;
    `eco::lowerTypeDescsToTable` rewrites it to `type_id`). The native lowering ignores both.

    ```mlir
    %eq = eco.value.eq %a, %b : !eco.value
    %eq2 = eco.value.eq %a, %b {type = @__eco_type_0000000000003_0000000000001} : !eco.value
    ```
  }];
  let arguments = (ins Eco_Value:$lhs, Eco_Value:$rhs);
  let results = (outs Eco_Bool:$result);
  let assemblyFormat = "$lhs `,` $rhs attr-dict `:` type($lhs)";
}

include "EcoArrayOps.td"
include "EcoArithOps.td"
include "EcoBoolOps.td"
include "EcoCharOps.td"
include "EcoSpanOps.td"
include "EcoStringOps.td"
include "EcoBytesOps.td"
include "EcoListOps.td"
