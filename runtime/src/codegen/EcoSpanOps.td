//===- EcoSpanOps.td - eco.span operations ------------------*- tablegen -*-===//
//
// The `eco.span.*` ops: reads and writes through a cursor over a span, a run
// of elements in the body of a heap object. BytesFusion
// (compiler/src/Compiler/GenerateMlir/BytesFusion/) emits them for fused
// Bytes encoders and decoders, and SpanToLLVM (Passes/SpanToLLVM.cpp) lowers
// them to LLVM just before EcoToLLVM. Design: design_docs/span-fusion.md.
//
// Included from Ops.td: these ops belong to the eco dialect, and their heap
// operands and results are `!eco.value`.
//
// A cursor, `!eco.span.cursor<elem>`, is a position in a span together with
// the end of that span. An op that reads or writes takes a cursor and returns
// a new one advanced past the elements it touched, so the order of accesses
// is carried by SSA values rather than by memory. The u8 cursor of the bytes
// family lowers to `{ptr, ptr}` (current, end); runtime helpers handle the
// heap layout, so no generated code reads a header.
//
// The ops are one vocabulary over every family (design_docs/span-fusion.md
// §3.3a): the cursor type `!eco.span.cursor<family, elem>` says which object
// a span is in and what it holds, and every access op takes the object
// (`buffer`) as well as the cursor. Today `bytes` with `u8` and `array` with
// `int`, `float`, `char` or `boxed` are accepted (SPAN_001); `string` and
// `chunk` arrive with plans/eco-span-04..05. A `bytes` cursor lowers to raw
// pointers that SpanToLLVM re-derives across GC points; any other cursor is
// an index pair, `{i64, i64}`, that holds no pointer (SPAN_004).
//
// Three ops are internal: eco.span.cursor_offsets, eco.span.cursor_rebase and
// eco.span.builder_end are inserted only by SpanToLLVM's GC-safety analysis,
// never by the emitter (SPAN_002, BFOPS_039).
//
//===----------------------------------------------------------------------===//

//===----------------------------------------------------------------------===//
// Enums
//===----------------------------------------------------------------------===//

def Eco_SpanElem : I32EnumAttr<"SpanElem", "span element", [
  I32EnumAttrCase<"U8", 0, "u8">, I32EnumAttrCase<"U16", 1, "u16">,
  I32EnumAttrCase<"Boxed", 2, "boxed">, I32EnumAttrCase<"Int", 3, "int">,
  I32EnumAttrCase<"Float", 4, "float">, I32EnumAttrCase<"Char", 5, "char">]> {
  let cppNamespace = "::eco";
}

def Eco_SpanFamily : I32EnumAttr<"SpanFamily", "span family", [
  I32EnumAttrCase<"Bytes", 0, "bytes">, I32EnumAttrCase<"String", 1, "string">,
  I32EnumAttrCase<"Array", 2, "array">, I32EnumAttrCase<"Chunk", 3, "chunk">]> {
  let cppNamespace = "::eco";
}

def Eco_SpanScalar : I32EnumAttr<"SpanScalar", "scalar read or written on a byte span", [
  I32EnumAttrCase<"I8", 0, "i8">,  I32EnumAttrCase<"U16", 1, "u16">,
  I32EnumAttrCase<"I16", 2, "i16">, I32EnumAttrCase<"U32", 3, "u32">,
  I32EnumAttrCase<"I32", 4, "i32">, I32EnumAttrCase<"F32", 5, "f32">,
  I32EnumAttrCase<"F64", 6, "f64">]> {
  let cppNamespace = "::eco";
}

// The codes equal those of the byte-order enum this replaced, so the emitter's attribute values
// did not change.
def Eco_SpanEndian : I32EnumAttr<"SpanEndian", "byte order", [
  I32EnumAttrCase<"LE", 0, "le">, I32EnumAttrCase<"BE", 1, "be">]> {
  let cppNamespace = "::eco";
}

//===----------------------------------------------------------------------===//
// Cursor type
//===----------------------------------------------------------------------===//

def Eco_SpanCursorType : Eco_Type<"SpanCursor", "span.cursor"> {
  let summary = "Cursor over a span of elements";
  let description = [{
    A position in a span together with the end of that span. The parameters
    are the family of the object the span is in and the element it holds
    (design_docs/span-fusion.md §3.3a). A `bytes` cursor lowers to
    `{ ptr, ptr }` (current, end), raw pointers that exist only after
    lowering, between GC points (BFOPS_025, BFOPS_039); a cursor of any other
    family lowers to `{ i64, i64 }` (position, end) and holds no pointer
    (SPAN_004).
  }];
  let parameters = (ins EnumParameter<Eco_SpanFamily>:$family, EnumParameter<Eco_SpanElem>:$elem);
  let assemblyFormat = "`<` $family `,` $elem `>`";
}

// Not a BuildableType: a parameterized type cannot be built without its
// parameter, so formats print the cursor type or infer it (AllTypesMatch).
def Eco_SpanCursor : Type<CPred<"llvm::isa<eco::SpanCursorType>($_self)">,
                          "!eco.span.cursor", "eco::SpanCursorType">;

//===----------------------------------------------------------------------===//
// Creating spans
//===----------------------------------------------------------------------===//

def Eco_SpanAllocOp : Eco_Op<"span.alloc", [MemoryEffects<[MemWrite]>]> {
  let summary = "Allocate a span's object and a cursor at its start";
  let description = [{
    Allocates an object of the cursor's family holding `size` elements, and
    returns it with a cursor over its whole body. It may run a GC.

    For `bytes`, this calls elm_alloc_bytebuffer(size) (which returns the
    Empty constant for 0), then elm_bytebuffer_data and elm_bytebuffer_len.
    SpanToLLVM sets the unit attribute `eco.builder` when the encoder writes
    across a GC point; the lowering then calls elm_bytebuffer_builder_begin
    right after the allocation (BFOPS_039, HEAP_BUILDER_001).

    For `string` with a u8 cursor and the unit attribute `eco.small_u8`, the
    emitter guarantees 1 <= size <= 31 and that UTF-8 Strings are enabled
    (eco.string.utf8_enabled): the UTF-8 leaf is allocated inline (HEAP_034,
    the run-time sized marker), its header word and last word stored, its
    bytes left for the cursor (plans/native-vs-js-gaps.md N6).

    For `array`, this calls eco_array_builder_alloc(size, kind), which returns
    an array of capacity `size` and length 0, of the cursor's element kind
    (kind 0 when `size` is 0), already a builder: its fill may call back into
    Elm (HEAP_BUILDER_001). The cursor is `{0, size}`.
  }];

  let arguments = (ins I32:$size);
  let results = (outs Eco_Value:$buffer, Eco_SpanCursor:$cursor);

  let assemblyFormat =
    "$size attr-dict `:` type($size) `->` type($buffer) `,` qualified(type($cursor))";
  let hasVerifier = 1;
}

def Eco_SpanCursorOp : Eco_Op<"span.cursor",
    [DeclareOpInterfaceMethods<MemoryEffectsOpInterface>]> {
  let summary = "A cursor over an existing span";
  let description = [{
    Returns a cursor over the whole body of `buffer`, an object of the
    cursor's family. For `bytes`, from elm_bytebuffer_data and
    elm_bytebuffer_len, so a ByteBuffer, a ByteBufferSlice and the Empty
    constant all work. For `array`, `{0, length}`, the length read through
    the forwarding check; a heap-validating build also checks that a
    non-empty array has the cursor's element kind (eco_array_check_kind,
    HEAP_046). With `published`, `buffer` is immutable and the op has no
    memory effect, as eco.span.load `published`.
  }];

  let arguments = (ins Eco_Value:$buffer, UnitAttr:$published);
  let results = (outs Eco_SpanCursor:$cursor);

  let assemblyFormat = "$buffer (`published` $published^)? attr-dict `:` type($buffer) `->` qualified(type($cursor))";
  let hasVerifier = 1;
}

def Eco_SpanLengthOp : Eco_Op<"span.length",
    [DeclareOpInterfaceMethods<MemoryEffectsOpInterface>]> {
  let summary = "Number of elements in a span";
  let description = [{
    Returns the length of `buffer`'s span, as an i32 or an i64. For `bytes`,
    elm_bytebuffer_len; for `array`, the array's length, read through the
    forwarding check. It has no cursor, so it names its family. With
    `published`, `buffer` is immutable and the op has no memory effect, as
    eco.span.load `published`.
  }];

  let arguments = (ins Eco_SpanFamily:$family, Eco_Value:$buffer, UnitAttr:$published);
  let results = (outs AnyTypeOf<[I32, I64]>:$length);

  let assemblyFormat = "$family $buffer (`published` $published^)? attr-dict `:` type($buffer) `->` type($length)";
  let hasVerifier = 1;
}

//===----------------------------------------------------------------------===//
// Bounds check
//===----------------------------------------------------------------------===//

def Eco_SpanRequireOp : Eco_Op<"span.require", []> {
  let summary = "Check that a cursor has enough elements left";
  let description = [{
    Returns true when at least `count` elements remain before the cursor's
    end. The comparison is unsigned and in 64 bits: an `i32` count is
    zero-extended, an `i64` count is taken as it is. A length read from the
    data is passed untruncated as `i64`, so a negative Elm Int or one of
    2^32 or more fails the check (BFOPS_013).

    Every read must be dominated by a require that covers it.
  }];

  let arguments = (ins Eco_SpanCursor:$cursor, AnyTypeOf<[I32, I64]>:$count);
  let results = (outs I1:$ok);

  let assemblyFormat = "$cursor `,` $count attr-dict `:` qualified(type($cursor)) `,` type($count)";
  let hasVerifier = 1;
}

def Eco_SpanAdvanceOp : Eco_Op<"span.advance", [Pure, AllTypesMatch<["cursor", "result"]>]> {
  let summary = "Move a cursor forward";
  let description = [{
    Returns the cursor `count` elements further on, with the same end. The
    caller guarantees that many remain (`Array.slice`'s start, a skipped
    field).
  }];

  let arguments = (ins Eco_SpanCursor:$cursor, AnyTypeOf<[I32, I64]>:$count);
  let results = (outs Eco_SpanCursor:$result);

  let assemblyFormat = "$cursor `,` $count attr-dict `:` qualified(type($cursor)) `,` type($count)";
  let hasVerifier = 1;
}

//===----------------------------------------------------------------------===//
// Element reads and writes
//===----------------------------------------------------------------------===//

def Eco_SpanReadOp : Eco_Op<"span.read", [AllTypesMatch<["cursor", "result"]>]> {
  let summary = "Read one element and advance";
  let description = [{
    Reads the element at the cursor of `buffer` and advances the cursor by
    one. A `u8` element is zero-extended to i64; an array element is an i64
    (`int`), f64 (`float`), i32 (`char`) or `!eco.value` (`boxed`), read as
    eco.span.load reads it. The caller guarantees the bounds (eco.span.require
    or a counted loop).
  }];

  let arguments = (ins Eco_Value:$buffer, Eco_SpanCursor:$cursor);
  let results = (outs Eco_AnyValue:$value, Eco_SpanCursor:$result);

  let assemblyFormat = "$buffer `,` $cursor attr-dict `:` type($value) `,` qualified(type($result))";
  let hasVerifier = 1;
}

def Eco_SpanWriteOp : Eco_Op<"span.write", [MemoryEffects<[MemWrite]>,
                                             AllTypesMatch<["cursor", "result"]>]> {
  let summary = "Write one element and advance";
  let description = [{
    Writes `value` at the cursor of `buffer` and advances the cursor by one.
    For `u8`, the low byte of an i64. For an array cursor, as eco.span.store
    writes it, into a builder; a boxed array's length then covers it
    (SPAN_005).
  }];

  let arguments = (ins Eco_Value:$buffer, Eco_SpanCursor:$cursor, Eco_AnyValue:$value);
  let results = (outs Eco_SpanCursor:$result);

  let assemblyFormat =
    "$buffer `,` $cursor `,` $value attr-dict `:` type($value) `,` qualified(type($result))";
  let hasVerifier = 1;
}

def Eco_SpanLoadOp : Eco_Op<"span.load",
    [DeclareOpInterfaceMethods<MemoryEffectsOpInterface>]> {
  let summary = "Read the element at an index";
  let description = [{
    Returns element `position + index` of `buffer`, whose cursor is `cursor`,
    as an i64 (`int`), f64 (`float`), i32 (`char`) or `!eco.value` (`boxed`).
    The slot is addressed through the forwarding check, and a boxed slot
    becomes a GC value through the slot-cast barrier. Nothing checks the
    index against the end.

    With `resolved`, `buffer` is already the result of eco.span.resolve and
    the slot is addressed from it directly, with no forwarding check per
    access (plans/eco-span-03 P3.7). With `published`, `buffer` is an
    immutable object, not a builder, and the op has no memory effect, so it
    folds and CSEs as eco.array.get did (`Pure`).
  }];

  let arguments = (ins Eco_Value:$buffer, Eco_SpanCursor:$cursor, I64:$index,
                       UnitAttr:$resolved, UnitAttr:$published);
  let results = (outs Eco_AnyValue:$value);

  let assemblyFormat =
    "$buffer `,` $cursor `,` $index (`resolved` $resolved^)? (`published` $published^)? attr-dict `:` qualified(type($cursor)) `->` type($value)";
  let hasVerifier = 1;
}

def Eco_SpanStoreOp : Eco_Op<"span.store", [MemoryEffects<[MemWrite]>]> {
  let summary = "Write the element at an index of a span being built";
  let description = [{
    Stores `value` as element `position + index` of `buffer`, an object from
    eco.span.alloc that eco.span.finish has not yet published. For a `boxed`
    array it then sets the array's length to that index plus one, so the
    collector, which traces a boxed array up to its length, sees every
    element stored so far (plans/eco-span-03 D2, SPAN_005). For `int`,
    `float` and `char` the length is set by eco.span.finish. Elements must be
    stored in index order. With `resolved`, `buffer` is the result of
    eco.span.resolve, as for eco.span.load.
  }];

  let arguments = (ins Eco_Value:$buffer, Eco_SpanCursor:$cursor, I64:$index,
                       Eco_AnyValue:$value, UnitAttr:$resolved);

  let assemblyFormat =
    "$buffer `,` $cursor `,` $index `,` $value (`resolved` $resolved^)? attr-dict `:` qualified(type($cursor)) `,` type($value)";
  let hasVerifier = 1;
}

def Eco_SpanReadScalarOp : Eco_Op<"span.read_scalar",
                                  [AllTypesMatch<["cursor", "result"]>]> {
  let summary = "Read a multi-byte scalar from a byte span";
  let description = [{
    Reads the scalar `scalar` (i8, u16, i16, u32, i32, f32 or f64) at the
    cursor of `buffer`, in byte order `endian`, which is present exactly when
    the scalar is wider than one byte. Integers are extended to i64 (signed or
    unsigned as named) and floats to f64. The bytes are loaded one at a
    time, so the read is independent of alignment. Advances the cursor by
    the scalar's width. Bytes only (§3.3a). The caller guarantees the bounds
    with eco.span.require.
  }];

  let arguments = (ins Eco_Value:$buffer, Eco_SpanCursor:$cursor, Eco_SpanScalar:$scalar,
                       OptionalAttr<Eco_SpanEndian>:$endian);
  let results = (outs AnyTypeOf<[I64, F64]>:$value, Eco_SpanCursor:$result);

  let assemblyFormat =
    "$buffer `,` $cursor $scalar (`(` $endian^ `)`)? attr-dict `:` type($value) `,` qualified(type($result))";
  let hasVerifier = 1;
}

def Eco_SpanWriteScalarOp : Eco_Op<"span.write_scalar",
                                   [MemoryEffects<[MemWrite]>,
                                    AllTypesMatch<["cursor", "result"]>]> {
  let summary = "Write a multi-byte scalar into a byte span";
  let description = [{
    Writes `value` as the scalar `scalar` (u16, i16, u32, i32, f32 or f64;
    a signed and an unsigned integer of one width write the same bits) in
    byte order `endian`, with an unaligned store, at the cursor of `buffer`,
    and advances the cursor by the scalar's width. An f32 is rounded from the
    f64 value. A one-byte write is eco.span.write. Bytes only (§3.3a).
  }];

  let arguments = (ins Eco_Value:$buffer, Eco_SpanCursor:$cursor, AnyTypeOf<[I64, F64]>:$value,
                       Eco_SpanScalar:$scalar, OptionalAttr<Eco_SpanEndian>:$endian);
  let results = (outs Eco_SpanCursor:$result);

  let assemblyFormat =
    "$buffer `,` $cursor `,` $value $scalar (`(` $endian^ `)`)? attr-dict `:` type($value) `->` qualified(type($result))";
  let hasVerifier = 1;
}

//===----------------------------------------------------------------------===//
// Bulk ops
//===----------------------------------------------------------------------===//

def Eco_SpanCopyOp : Eco_Op<"span.copy", [MemoryEffects<[MemRead, MemWrite]>,
                                           AllTypesMatch<["dstCursor", "dstResult"]>,
                                           AllTypesMatch<["srcCursor", "srcResult"]>]> {
  let summary = "Copy elements from one cursor to another";
  let description = [{
    Copies `count` elements from `src` at `srcCursor` to `dst` at
    `dstCursor`, and advances both cursors past them. Both cursors have the
    same family and element. One memcpy, with no GC point inside: for
    `bytes`, of `count` bytes between the raw cursors; for `array`, of
    `count` 8-byte slots through the arrays' resolved bases, after which a
    `boxed` destination's length covers them (SPAN_005). The destination is
    an object being built (a young builder for arrays, so no write barrier
    is needed, HEAP_BUILDER_001); the source keeps every copied pointer
    reachable. The caller guarantees both bounds.
  }];

  let arguments = (ins Eco_Value:$dst, Eco_SpanCursor:$dstCursor,
                       Eco_Value:$src, Eco_SpanCursor:$srcCursor,
                       AnyTypeOf<[I32, I64]>:$count);
  let results = (outs Eco_SpanCursor:$dstResult, Eco_SpanCursor:$srcResult);

  let assemblyFormat =
    "$dst `,` $dstCursor `,` $src `,` $srcCursor `,` $count attr-dict `:` qualified(type($dstCursor)) `,` qualified(type($srcCursor)) `,` type($count)";
  let hasVerifier = 1;
}

def Eco_SpanExtractOp : Eco_Op<"span.extract", [MemoryEffects<[MemRead, MemWrite]>,
                                                 AllTypesMatch<["cursor", "result"]>]> {
  let summary = "Copy the next elements into a new object";
  let description = [{
    Allocates a new object of the cursor's family holding the next `count`
    elements of `buffer`, copies them, and advances the cursor past them. The
    allocation may run a GC; for `bytes` the lowering re-derives the cursor
    and the source pointer from the cursor's buffer afterwards (BFOPS_039),
    and for `array` the index cursor needs nothing (SPAN_004). The caller
    guarantees the bounds.
  }];

  let arguments = (ins Eco_Value:$buffer, Eco_SpanCursor:$cursor, AnyTypeOf<[I32, I64]>:$count);
  let results = (outs Eco_Value:$value, Eco_SpanCursor:$result);

  let assemblyFormat =
    "$buffer `,` $cursor `,` $count attr-dict `:` type($count) `->` type($value) `,` qualified(type($result))";
  let hasVerifier = 1;
}

def Eco_SpanFillOp : Eco_Op<"span.fill", [MemoryEffects<[MemWrite]>,
                                           AllTypesMatch<["cursor", "result"]>]> {
  let summary = "Write one value a number of times";
  let description = [{
    Writes `value` `count` times at the cursor of `buffer`, an object being
    built, and advances the cursor past them; a `boxed` array's length then
    covers them (SPAN_005). For `Array.repeat`, String padding, List.repeat.
  }];

  let arguments = (ins Eco_Value:$buffer, Eco_SpanCursor:$cursor, Eco_AnyValue:$value, I64:$count);
  let results = (outs Eco_SpanCursor:$result);

  let assemblyFormat =
    "$buffer `,` $cursor `,` $value `,` $count attr-dict `:` type($value) `,` qualified(type($result))";
  let hasVerifier = 1;
}

def Eco_SpanViewOp : Eco_Op<"span.view", [MemoryEffects<[MemRead, MemWrite]>,
                                           AllTypesMatch<["cursor", "result"]>]> {
  let summary = "An object sharing the next elements";
  let description = [{
    Returns a new object of the cursor's family whose elements are the next
    `count` elements of `buffer`, sharing its storage rather than copying
    them, and advances the cursor past them. `buffer` must be published:
    SpanToLLVM rejects a view of an eco.span.alloc result before its
    eco.span.finish, which would publish an alias of a builder. Only
    eco.span.view shares; eco.span.extract always copies
    (design_docs/span-fusion.md §3.3a).

    For `string`: a `StringSlice` or UTF-8 view collapsed onto the root base
    (views never chain), a large String sliced through its header, a rope as
    the shared slices of its children (eco_string_view). Allocates, so a GC
    point. Other families: not yet (plans/eco-span-05).
  }];

  let arguments = (ins Eco_Value:$buffer, Eco_SpanCursor:$cursor, AnyTypeOf<[I32, I64]>:$count);
  let results = (outs Eco_Value:$value, Eco_SpanCursor:$result);

  let assemblyFormat =
    "$buffer `,` $cursor `,` $count attr-dict `:` type($count) `->` type($value) `,` qualified(type($result))";
  let hasVerifier = 1;
}

//===----------------------------------------------------------------------===//
// String-only ops (design_docs/span-fusion.md §3.3a; plans/eco-span-04)
//===----------------------------------------------------------------------===//
//
// A String has a width decided at run time (u8 for the all-ASCII UTF-8 forms,
// HEAP_032; u16 otherwise) and may be a rope; eco.string.width and
// eco.string.flat (EcoStringOps.td) are String ops, since a span is always
// contiguous. A string cursor is over one flat String or one rope leaf.
// Positions are UTF-16 code units on both widths.

def Eco_SpanReadCharOp : Eco_Op<"span.read_char", [AllTypesMatch<["cursor", "result"]>]> {
  let summary = "Read one code point and advance";
  let description = [{
    Reads the code point at the cursor of `buffer`, a String cursor, and
    advances past it. On u8 one byte. On u16 a high surrogate followed by a
    low one before the end is one code point (two units); any other unit, a
    lone surrogate included, is a code point of its own value
    (StringOps::nextCodePoint). The caller guarantees one unit remains.
  }];

  let arguments = (ins Eco_Value:$buffer, Eco_SpanCursor:$cursor);
  let results = (outs I32:$codePoint, Eco_SpanCursor:$result);

  let assemblyFormat = "$buffer `,` $cursor attr-dict `:` qualified(type($result))";
  let hasVerifier = 1;
}

def Eco_SpanReadCharBackOp : Eco_Op<"span.read_char_back", []> {
  let summary = "Read the code point that ends at a position";
  let description = [{
    `cursor` is a String cursor at the start of `buffer`'s units (not
    advanced) and `pos` a unit position, greater than 0, just past a code
    point. Returns that code point and the position of its first unit. A low
    surrogate combines only with a high one right before it
    (StringOps::prevCodePoint); on u8 one byte. For foldr and reverse, which
    walk `pos` down to 0.
  }];

  let arguments = (ins Eco_Value:$buffer, Eco_SpanCursor:$cursor, I64:$pos);
  let results = (outs I32:$codePoint, I64:$start);

  let assemblyFormat = "$buffer `,` $cursor `,` $pos attr-dict `:` qualified(type($cursor))";
  let hasVerifier = 1;
}

def Eco_SpanWriteCharOp : Eco_Op<"span.write_char", [MemoryEffects<[MemWrite]>,
                                                     AllTypesMatch<["cursor", "result"]>]> {
  let summary = "Write one code point and advance";
  let description = [{
    Writes `codePoint` at the cursor of `buffer`, a String being built, and
    advances past it: one byte on u8 (it must be below 0x80, HEAP_032), one
    unit or a surrogate pair on u16.
  }];

  let arguments = (ins Eco_Value:$buffer, Eco_SpanCursor:$cursor, I32:$codePoint);
  let results = (outs Eco_SpanCursor:$result);

  let assemblyFormat = "$buffer `,` $cursor `,` $codePoint attr-dict `:` qualified(type($result))";
  let hasVerifier = 1;
}

//===----------------------------------------------------------------------===//
// Publication
//===----------------------------------------------------------------------===//

// Never Pure or NoMemoryEffect: it has no results, and the greedy pattern
// driver erases effect-free ops whose results are unused (SPAN_003).
def Eco_SpanFinishOp : Eco_Op<"span.finish", [MemoryEffects<[MemWrite]>]> {
  let summary = "Mark the point where a filled buffer is published";
  let description = [{
    Follows the last write of a fused encoder and takes its final cursor, so
    it is the last use of the encoder's cursor class. Nothing writes into
    `buffer` after it (SPAN_003). For `bytes` it lowers to nothing; when
    SpanToLLVM marked the buffer a builder, eco.span.builder_end is placed
    right after it. For an array cursor it calls
    eco_array_builder_finish(buffer, end), which sets the array's length to
    the cursor's end and clears its builder bit (HEAP_BUILDER_003).
  }];

  let arguments = (ins Eco_Value:$buffer, Eco_SpanCursor:$cursor);

  let assemblyFormat = "$buffer `,` $cursor attr-dict `:` type($buffer) `,` qualified(type($cursor))";
  let hasVerifier = 1;
}

//===----------------------------------------------------------------------===//
// Internal: cursor re-derivation across GC points (BFOPS_039, SPAN_002)
//===----------------------------------------------------------------------===//
//
// A lowered cursor holds raw pointers into its buffer's body, and a GC may
// move the buffer (a nursery ByteBuffer under the large-object threshold).
// SpanToLLVM inserts eco.span.cursor_offsets before every op that may collect
// while a cursor is live, and eco.span.cursor_rebase after it. The buffer is
// an !eco.value, so the GC relocates it across the op; the rebase rebuilds
// the cursor at the same offsets in the (possibly moved) body.
//
// An encoder that keeps writing after a GC point writes into an object that
// has survived a GC, which HEAP_SNAPSHOT_001 forbids unless the object is a
// builder. SpanToLLVM sets `eco.builder` on the buffer's eco.span.alloc and
// puts eco.span.builder_end after its last cursor use (HEAP_BUILDER_001..003).
//
// The emitter never emits these ops.

def Eco_SpanCursorOffsetsOp : Eco_Op<"span.cursor_offsets", [MemoryEffects<[MemRead]>]> {
  let summary = "Offsets of a cursor's pointers from its buffer's data start (internal)";
  let description = [{
    Returns (ptr - data, end - data) for a cursor into `buffer`, where data is
    elm_bytebuffer_data(buffer). Paired with eco.span.cursor_rebase across an
    op that may run a GC. Inserted only by SpanToLLVM (BFOPS_039).
  }];

  let arguments = (ins Eco_SpanCursor:$cursor, Eco_Value:$buffer);
  let results = (outs I64:$pos, I64:$end);

  let assemblyFormat = "$cursor `,` $buffer attr-dict `:` qualified(type($cursor)) `,` type($buffer)";
  let hasVerifier = 1;
}

def Eco_SpanCursorRebaseOp : Eco_Op<"span.cursor_rebase", [MemoryEffects<[MemRead]>]> {
  let summary = "Rebuild a cursor from its buffer and offsets (internal)";
  let description = [{
    Returns the cursor (data + pos, data + end), where data is
    elm_bytebuffer_data(buffer) read now, after a possible GC moved the
    buffer; the end pointer is recomputed too. The offsets come from
    eco.span.cursor_offsets. Inserted only by SpanToLLVM (BFOPS_028,
    BFOPS_039).
  }];

  let arguments = (ins Eco_Value:$buffer, I64:$pos, I64:$end);
  let results = (outs Eco_SpanCursor:$cursor);

  let assemblyFormat = "$buffer `,` $pos `,` $end attr-dict `:` type($buffer) `->` qualified(type($cursor))";
  let hasVerifier = 1;
}

def Eco_SpanResolveOp : Eco_Op<"span.resolve", [MemoryEffects<[MemRead]>]> {
  let summary = "Follow a forwarding word once for many accesses (internal)";
  let description = [{
    Returns `buffer`, an array, after the forwarding check (HEAP_030), for
    eco.span.load and eco.span.store marked `resolved`. A forward is only
    written during a collection, so the result stays resolved until the next
    op that may run a GC; SpanGCSafety re-resolves after each such op, as it
    re-derives a u8 cursor (plans/eco-span-03 P3.7). Emitted by
    EcoSpanTemplate and SpanGCSafety only. Lowers to the `__eco_resolve_fwd`
    marker, whose result RS4GC relocates like any heap pointer.

    A re-resolve SpanGCSafety places after an op that may collect names the
    resolved base it replaces as `prev`, and lowers to the
    `__eco_reresolve_fwd` marker: the backend keeps `prev` when no call that
    may collect lies between them (the op turned out GC-free, CGEN_072), and
    resolves `buffer` again otherwise.
  }];

  let arguments = (ins Eco_SpanFamily:$family, Eco_Value:$buffer, Optional<Eco_Value>:$prev);
  let results = (outs Eco_Value:$base);

  let assemblyFormat = "$family $buffer (`after` $prev^)? attr-dict";
}

def Eco_SpanBuilderEndOp : Eco_Op<"span.builder_end", [MemoryEffects<[MemWrite]>]> {
  let summary = "Clear a buffer's builder bit after its last write (internal)";
  let description = [{
    Clears the builder bit that an eco.span.alloc marked `eco.builder` set,
    before the buffer is published (HEAP_BUILDER_003). Lowers to
    elm_bytebuffer_builder_end. Inserted only by SpanToLLVM (BFOPS_039).
  }];

  let arguments = (ins Eco_Value:$buffer);

  let assemblyFormat = "$buffer attr-dict `:` type($buffer)";
}
