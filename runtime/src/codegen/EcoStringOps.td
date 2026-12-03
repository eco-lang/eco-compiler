//===- EcoStringOps.td - eco string operations ------------------*- tablegen -*-===//
//
// The string ops: `eco.string_literal` and the eco.string.* ops on ElmString
// values, then the `eco.string.utf8_*` ops, the UTF-8 conversions between an
// ElmString and a u8 span that BytesFusion emits for Bytes.Encode.string,
// Bytes.Encode.getStringWidth and Bytes.Decode.string and SpanToLLVM
// (Passes/SpanToLLVM.cpp) lowers through the elm_utf8_* runtime helpers.
//
// Included from Ops.td after EcoSpanOps.td, whose cursor type the utf8 ops use.
//
//===----------------------------------------------------------------------===//

def Eco_StringLiteralOp : Eco_Op<"string_literal", [Pure]> {
  let summary = "Create Eco string from literal";
  let description = [{
    Creates an Eco string value from a compile-time literal. The string
    is stored in read-only memory and the operation returns a pointer to it.

    Strings are UTF-16 encoded internally (matching Elm's String type).

    Representation: this op always lowers to a flat `Tag_String` leaf in the
    runtime heap. The runtime String operations (StringOps, kernel String
    module) may transform results into structural views (`Tag_StringSlice`,
    Phase 1) or rope nodes (`Tag_StringRope`, Phase 2). MLIR/codegen never
    directly produces those tags — they arise only from runtime operations.

    Example:
    ```mlir
    %hello = eco.string_literal "Hello, World!"
    ```
  }];

  let arguments = (ins StrAttr:$value);
  let results = (outs Eco_Value:$result);

  let assemblyFormat = "$value attr-dict `:` type($result)";
}

def Eco_StringFromIntOp : Eco_Op<"string.from_int"> {
  let summary = "Convert unboxed Int to String (String.fromInt)";
  let description = [{
    Allocates a String representation of the integer. Operand is unboxed i64;
    result is `!eco.value` carrying a Tag_String leaf. Allocates — RS4GC
    inserts statepoint at the lowered call site.
  }];
  let arguments = (ins Eco_Int:$value);
  let results = (outs Eco_Value:$result);
  let assemblyFormat = "$value attr-dict `:` type($value) `->` type($result)";
}

def Eco_StringFromFloatOp : Eco_Op<"string.from_float"> {
  let summary = "Convert unboxed Float to String (String.fromFloat)";
  let description = [{
    Allocates a String representation of the float. Operand is unboxed f64;
    result is `!eco.value` carrying a Tag_String leaf. Allocates.
  }];
  let arguments = (ins Eco_Float:$value);
  let results = (outs Eco_Value:$result);
  let assemblyFormat = "$value attr-dict `:` type($value) `->` type($result)";
}

// String ops that READ heap through their operand. [Pure] is sound only because
// Eco strings are immutable after construction (every chars[]/byte write in
// StringOps.hpp targets a freshly allocated, not-yet-published `out` object) and
// SSA dominance already prevents motion above the operand's def. If a mutable
// string form (in-place builder) is ever added, revisit these traits FIRST.
// The one later write into a String, its hash slot (HEAP_088), is invisible to
// Elm: it caches a number that depends only on the units, which never change.

def Eco_StringLengthOp : Eco_Op<"string.length", [Pure]> {
  let summary = "Logical UTF-16 length of a String (String.length)";
  let description = [{
    Reads `header.size`, which HEAP_025/HEAP_032 define as the logical UTF-16 unit
    count for ALL SIX String forms (Tag_String, Tag_StringRope, Tag_StringSlice,
    Tag_LargeStringHeader, Tag_StringUtf8View, Tag_StringUtf8Leaf) - so there is no
    per-tag dispatch. Any embedded constant (ptr_ind set) yields 0. Result is an
    unboxed Elm Int; the observable result is IDENTICAL to Elm_Kernel_String_length
    (elm-kernel-cpp/src/core/StringExports.cpp:18-27).

    ```mlir
    %len = eco.string.length %s
    ```
  }];
  let arguments = (ins Eco_Value:$str);
  let results = (outs Eco_Int:$result);
  let assemblyFormat = "$str attr-dict";
}

def Eco_StringAppendOp : Eco_Op<"string.append"> {
  let summary = "Concatenate two Strings (a ++ b), typed";
  let description = [{
    Typed replacement for `Elm_Kernel_Utils_append` at `(String, String)` mono
    sites. Operands are boxed strings (REP_ABI_001: String crosses every ABI as
    `!eco.value`) and accept the FULL string-shape domain - leaf, UTF-8 view,
    slice and rope - because either side may be a view. Allocates a
    VARIABLE-size result (flat leaf below `string_flatten_limit`,
    `Tag_StringRope` above), so it is NOT fixed-size-groupable and is
    deliberately trait-free; RS4GC inserts the statepoint at the lowered call.

    ```mlir
    %s = eco.string.append %a, %b : !eco.value
    ```
  }];
  let arguments = (ins Eco_Value:$lhs, Eco_Value:$rhs);
  let results = (outs Eco_Value:$result);
  let assemblyFormat = "$lhs `,` $rhs attr-dict `:` type($lhs)";
}

//===----------------------------------------------------------------------===//
// UTF-8 conversions over a u8 span
//===----------------------------------------------------------------------===//

def Eco_StringUtf8WidthOp : Eco_Op<"string.utf8_width", [MemoryEffects<[MemRead]>]> {
  let summary = "UTF-8 byte width of a string";
  let description = [{
    Returns the number of bytes `string`, an ElmString, takes as UTF-8.
    Calls elm_utf8_width.
  }];

  let arguments = (ins Eco_Value:$string);
  let results = (outs I32:$width);

  let assemblyFormat = "$string attr-dict `:` type($string) `->` type($width)";
}

def Eco_StringUtf8EncodeOp : Eco_Op<"string.utf8_encode",
                                    [MemoryEffects<[MemRead, MemWrite]>,
                                     AllTypesMatch<["cursor", "result"]>]> {
  let summary = "Write a string as UTF-8 at a u8 cursor";
  let description = [{
    Encodes `string`, an ElmString, as UTF-8 at the cursor's position and
    advances the cursor past the bytes written. Calls elm_utf8_copy, which
    does not allocate.
  }];

  let arguments = (ins Eco_SpanCursor:$cursor, Eco_Value:$string);
  let results = (outs Eco_SpanCursor:$result);

  let assemblyFormat =
    "$cursor `,` $string attr-dict `:` `(` type($string) `)` `->` qualified(type($result))";
  let hasVerifier = 1;
}

def Eco_StringUtf8DecodeOp : Eco_Op<"string.utf8_decode",
                                    [MemoryEffects<[MemRead, MemWrite]>,
                                     AllTypesMatch<["cursor", "result"]>]> {
  let summary = "Decode the next bytes of a u8 span as a UTF-8 string";
  let description = [{
    Decodes the next `count` bytes as UTF-8 into a new ElmString and
    advances the cursor past them. `ok` is false when the bytes are not
    valid UTF-8. Calls elm_utf8_decode, which allocates and so may run a GC;
    the lowering re-derives the cursor from its buffer afterwards
    (BFOPS_039). The caller guarantees the bounds with eco.span.require.
  }];

  let arguments = (ins Eco_SpanCursor:$cursor, I32:$count);
  let results = (outs Eco_Value:$value, Eco_SpanCursor:$result, I1:$ok);

  let assemblyFormat =
    "$cursor `,` $count attr-dict `:` type($value) `,` qualified(type($result)) `,` type($ok)";
  let hasVerifier = 1;
}
