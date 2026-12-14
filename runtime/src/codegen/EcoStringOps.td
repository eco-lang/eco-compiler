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

// String compare ops. Unlike the primitive cmp_order ops (EcoArithOps.td, EcoCharOps.td) (which read no
// heap), these read string CONTENTS through their operands. [Pure] — i.e.
// CSE/hoist/DCE-able — is sound only because Eco strings are immutable after
// construction: every chars[]/byte write in StringOps.hpp targets a freshly
// allocated, not-yet-published `out` object, and SSA dominance already prevents
// motion above the operands' defs. If a mutable string form (in-place builder)
// is ever added, revisit these traits FIRST. The hash slot fill (HEAP_088) is
// invisible to Elm and to these ops: equality only uses a filled slot to answer
// False sooner, and a slot holds the hash of units that never change.

def Eco_StringCmpOrderOp : Eco_Op<"string.cmp_order", [Pure]> {
  let summary = "Compare two strings; return Order singleton (LT/EQ/GT)";
  let description = [{
    Returns a pre-allocated Order Custom value as `!eco.value`. Operands are
    boxed strings (REP_ABI_001: String crosses every ABI as `!eco.value`).
    Empty is the embedded constant, ordered below every non-empty string.

    ```mlir
    %ord = eco.string.cmp_order %a, %b : !eco.value
    ```
  }];
  let arguments = (ins Eco_Value:$lhs, Eco_Value:$rhs);
  let results = (outs Eco_Value:$result);
  let assemblyFormat = "$lhs `,` $rhs attr-dict `:` type($lhs)";
}

def Eco_StringCmp3Op : Eco_Op<"string.cmp3", [Pure]> {
  let summary = "Three-way compare of two strings; return an UNCLAMPED sign";
  let description = [{
    Returns a sign integer: negative if lhs < rhs, zero if equal, positive if
    lhs > rhs. The magnitude is UNCLAMPED (a code-unit difference, a memcmp
    result, or a size difference) — consumers must test `<0` / `==0` / `>0`
    and never compare against ±1.

    Produced by the compare-case rewrite (EcoCompareCaseRewrite) as the
    Order-free replacement for `eco.string.cmp_order` feeding a case on Order.

    ```mlir
    %sign = eco.string.cmp3 %a, %b : !eco.value -> i64
    ```
  }];
  let arguments = (ins Eco_Value:$lhs, Eco_Value:$rhs);
  let results = (outs Eco_Int:$result);
  let assemblyFormat = "$lhs `,` $rhs attr-dict `:` type($lhs) `->` type($result)";
}

def Eco_StringEqOp : Eco_Op<"string.eq", [Pure, Commutative]> {
  let summary = "Whether two Strings are equal; returns i1";
  let description = [{
    `==` on two Strings (plans/native-vs-js-gaps-2.md M4). Lowers to a call of
    the gc-leaf `eco_string_eq`: the same word, the Empty constant against a
    String of length 0, and otherwise `StringOps::equal` on the two objects,
    without the polymorphic path's dispatch (`Elm_Kernel_Utils_equal`). `Pure`
    for the reason eco.string.cmp3 is: Strings are immutable after
    construction.

    ```mlir
    %eq = eco.string.eq %a, %b : !eco.value
    ```
  }];
  let arguments = (ins Eco_Value:$lhs, Eco_Value:$rhs);
  let results = (outs Eco_Bool:$result);
  let assemblyFormat = "$lhs `,` $rhs attr-dict `:` type($lhs)";
}

//===----------------------------------------------------------------------===//
// String shape ops (plans/eco-span-04)
//===----------------------------------------------------------------------===//

def Eco_StringWidthOp : Eco_Op<"string.width", [MemoryEffects<[MemRead]>]> {
  let summary = "Whether a flat String is UTF-16";
  let description = [{
    True when `string`, a flat String, is a UTF-16 form (a leaf, a large
    String, a slice); false for a UTF-8 form and for the Empty constant. A
    rope reports true; a loop asks each leaf instead. `eco.string.shape >= 2`,
    read inline.
  }];

  let arguments = (ins Eco_Value:$string);
  let results = (outs I1:$isU16);

  let assemblyFormat = "$string attr-dict `:` type($string)";
}

def Eco_StringShapeOp : Eco_Op<"string.shape", [MemoryEffects<[MemRead]>]> {
  let summary = "What form a String has";
  let description = [{
    0 for the Empty constant, 1 for a UTF-8 form, 2 for a flat UTF-16 form
    (a leaf, a large String, a slice), 3 for a rope: what a String template
    needs before its loop, read from the object's tag. Lowered to the
    `__eco_string_shape_inline` marker, which EcoBackend expands inline
    (plans/eco-span-04, inline follow-up). Never collects.
  }];

  let arguments = (ins Eco_Value:$string);
  let results = (outs I32:$shape);

  let assemblyFormat = "$string attr-dict `:` type($string)";
}

def Eco_StringRestViewOp : Eco_Op<"string.rest_view", [MemoryEffects<[MemRead, MemWrite]>]> {
  let summary = "The units of a flat String after its first code point, shared";
  let description = [{
    `string` is a flat String (not a rope, not the Empty constant), `used`
    (1 or 2) the units of its first code point and `length` (at least 1) the
    units after them. The result is those units as a new 24-byte object that
    shares them, as StringOps::unconsRest builds the rest of String.uncons: a
    StringSlice of a UTF-16 form, a UTF-8 view of a UTF-8 form, collapsed onto
    the root base (a slice's or view's own base, else `string` itself: a large
    String's header, never its body). Allocated inline (HEAP_034), so a GC
    point (plans/native-vs-js-gaps.md N5).
  }];

  let arguments = (ins Eco_Value:$string, I64:$used, I64:$length);
  let results = (outs Eco_Value:$rest);

  let assemblyFormat = "$string `,` $used `,` $length attr-dict `:` type($string)";
}

def Eco_StringUtf8EnabledOp : Eco_Op<"string.utf8_enabled", [Pure]> {
  let summary = "Whether UTF-8 Strings are enabled";
  let description = [{
    The runtime's `utf8_strings_enabled` setting, fixed for the process
    (eco_utf8_strings_enabled). Code that builds a UTF-8 String itself tests
    it first (plans/native-vs-js-gaps.md N6).
  }];

  let results = (outs I1:$enabled);

  let assemblyFormat = "attr-dict";
}

def Eco_StringAsciiUnitOp : Eco_Op<"string.ascii_unit", [Pure]> {
  let summary = "The shared one-unit String of an ASCII code";
  let description = [{
    The UTF-8 leaf holding the one byte `unit` (below 128) that the runtime
    keeps in PermanentSpace for every ASCII code (eco_g_ascii_unit_strings,
    plans/native-perf-gaps-from-jvm-study.md P8.2), or the Empty constant
    when it keeps none, in which case the caller builds the String itself.
    Lowered to a call of the gc-leaf eco_ascii_unit_string, which EcoBackend
    turns into a load of the table entry. Emitted only where UTF-8 Strings
    are enabled.

    Example:
    ```mlir
    %s = eco.string.ascii_unit %c
    ```
  }];

  let arguments = (ins I64:$unit);
  let results = (outs Eco_Value:$string);

  let assemblyFormat = "$unit attr-dict";
}

def Eco_StringFlatOp : Eco_Op<"string.flat", [MemoryEffects<[MemRead, MemWrite]>]> {
  let summary = "A String that is not a rope";
  let description = [{
    Returns `string` itself when it is not a rope, and a flat UTF-16 copy of
    a rope otherwise (eco_string_flat). The copy allocates, so a GC point.
    Used by the elm/parser sequences; the String templates walk a rope's
    leaves instead of flattening it.
  }];

  let arguments = (ins Eco_Value:$string);
  let results = (outs Eco_Value:$flat);

  let assemblyFormat = "$string attr-dict `:` type($string)";
}

def Eco_StringReverseOp : Eco_Op<"string.reverse"> {
  let summary = "String.reverse";
  let description = [{
    The code points of `string` in reverse order, a surrogate pair kept in
    order as one code point and a lone surrogate moved as a unit. Expanded by
    EcoSpanTemplate (plans/eco-span-04, rope follow-up): a flat String into
    one String of its length and width; a rope walked backward over its
    leaves into the String unit scratch, without flattening it.
  }];
  let arguments = (ins Eco_Value:$string);
  let results = (outs Eco_Value:$result);
  let assemblyFormat = "$string attr-dict `:` type($string)";
}

//===----------------------------------------------------------------------===//
// String callback ops (plans/eco-span-04-string.md P4)
//===----------------------------------------------------------------------===//
//
// The String and Parser kernels that call back into Elm once per character, as
// span templates: code generation emits one in place of a saturated kernel call
// when `stringTemplates` is on; EcoSpanTemplate expands it into a loop over the
// String's units (a rope flattened first, then a u8 or a u16 body chosen by the
// String's width) that reads each code point with eco.span.read_char (foldr:
// eco.span.read_char_back) and calls `$callback` on it: first to last, except
// foldr, last to first, whose result depends on the order. any and all run
// forward and stop at the first Char that decides them (callback order is not
// kept for Debug.log alone, SPAN_014; elm/core walks them from the end).
// `map` and `filter` build their result in the String unit scratch.
//
// `$callee`, when present, is the code the callback can only be (AbiCloning's
// `callbackStamp`, SPAN_006), called directly with `$captures` and then the
// arguments; without it the closure is applied with `eco.papExtend`. A Char is
// passed as i32 (kind 3). `result_kind` is the slot kind of the callback's result:
// 0 (a boxed Bool) for any, all, filter and is_sub_char, 3 (Char) for map, and the
// accumulator's kind for the folds. Not `Pure`: they allocate and run Elm code.
class Eco_StringCallbackOp<string mnemonic, dag kernelOperands, Type resultType, string summ>
    : Eco_Op<mnemonic> {
  let summary = summ;
  let arguments = !con((ins Eco_Value:$callback), kernelOperands,
                       (ins Variadic<Eco_AnyValueOrAggregate>:$captures,
                            I64Attr:$result_kind,
                            OptionalAttr<FlatSymbolRefAttr>:$callee));
  let results = (outs resultType:$result);
  let hasVerifier = 1;
}

def Eco_StringFoldlOp : Eco_StringCallbackOp<"string.foldl", (ins Eco_AnyValue:$acc, Eco_Value:$string),
    Eco_AnyValue, "String.foldl as a span template: f over the code points first to last">;
def Eco_StringFoldrOp : Eco_StringCallbackOp<"string.foldr", (ins Eco_AnyValue:$acc, Eco_Value:$string),
    Eco_AnyValue, "String.foldr as a span template: f over the code points last to first">;
def Eco_StringAnyOp : Eco_StringCallbackOp<"string.any", (ins Eco_Value:$string),
    Eco_Value, "String.any as a span template: True at the first code point f accepts">;
def Eco_StringAllOp : Eco_StringCallbackOp<"string.all", (ins Eco_Value:$string),
    Eco_Value, "String.all as a span template: False at the first code point f rejects">;
def Eco_StringMapOp : Eco_StringCallbackOp<"string.map", (ins Eco_Value:$string),
    Eco_Value, "String.map as a span template: the String of f(c) for each code point c">;
def Eco_StringFilterOp : Eco_StringCallbackOp<"string.filter", (ins Eco_Value:$string),
    Eco_Value, "String.filter as a span template: the code points f accepts">;
def Eco_ParserIsSubCharOp : Eco_StringCallbackOp<"parser.is_sub_char", (ins I64:$offset, Eco_Value:$string),
    I64, "elm/parser isSubChar as a span template: the offset after the Char at `offset` if f accepts it">;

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
