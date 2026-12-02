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
// This file accepts only element `u8` and family `bytes` (SPAN_001). The
// other elements and families arrive with plans/eco-span-03..05.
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
    A position in a span together with the end of that span. The parameter
    is the element the span holds. A `u8` cursor lowers to `{ ptr, ptr }`
    (current, end) in LLVM IR; raw pointers exist only after lowering,
    between GC points (BFOPS_025, BFOPS_039).
  }];
  let parameters = (ins EnumParameter<Eco_SpanElem>:$elem);
  let assemblyFormat = "`<` $elem `>`";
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
    Allocates an object of the family holding `size` elements, and returns
    it with a cursor over its whole body. For `bytes`, this calls
    elm_alloc_bytebuffer(size) (which returns the Empty constant for 0),
    then elm_bytebuffer_data and elm_bytebuffer_len. It may run a GC.

    SpanToLLVM sets the unit attribute `eco.builder` when the encoder writes
    across a GC point; the lowering then calls elm_bytebuffer_builder_begin
    right after the allocation (BFOPS_039, HEAP_BUILDER_001).
  }];

  let arguments = (ins Eco_SpanFamily:$family, I32:$size);
  let results = (outs Eco_Value:$buffer, Eco_SpanCursor:$cursor);

  let assemblyFormat =
    "$family $size attr-dict `:` type($size) `->` type($buffer) `,` qualified(type($cursor))";
  let hasVerifier = 1;
}

def Eco_SpanCursorOp : Eco_Op<"span.cursor", []> {
  let summary = "A cursor over an existing span";
  let description = [{
    Returns a cursor over the whole body of `buffer`, an object of the
    family. For `bytes`, from elm_bytebuffer_data and elm_bytebuffer_len, so
    a ByteBuffer, a ByteBufferSlice and the Empty constant all work.
  }];

  let arguments = (ins Eco_SpanFamily:$family, Eco_Value:$buffer);
  let results = (outs Eco_SpanCursor:$cursor);

  let assemblyFormat = "$family $buffer attr-dict `:` type($buffer) `->` qualified(type($cursor))";
  let hasVerifier = 1;
}

def Eco_SpanLengthOp : Eco_Op<"span.length", [MemoryEffects<[MemRead]>]> {
  let summary = "Number of elements in a span";
  let description = [{
    Returns the length of `buffer`'s span. For `bytes`, elm_bytebuffer_len.
  }];

  let arguments = (ins Eco_SpanFamily:$family, Eco_Value:$buffer);
  let results = (outs I32:$length);

  let assemblyFormat = "$family $buffer attr-dict `:` type($buffer) `->` type($length)";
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

//===----------------------------------------------------------------------===//
// Element reads and writes
//===----------------------------------------------------------------------===//

def Eco_SpanReadOp : Eco_Op<"span.read", [AllTypesMatch<["cursor", "result"]>]> {
  let summary = "Read one element";
  let description = [{
    For a u8 span, loads one byte zero-extended to i64 and advances the
    cursor by one. The caller guarantees the bounds with eco.span.require.
  }];

  let arguments = (ins Eco_SpanCursor:$cursor);
  let results = (outs I64:$value, Eco_SpanCursor:$result);

  let assemblyFormat = "$cursor attr-dict `:` type($value) `,` qualified(type($result))";
  let hasVerifier = 1;
}

def Eco_SpanWriteOp : Eco_Op<"span.write", [MemoryEffects<[MemWrite]>,
                                             AllTypesMatch<["cursor", "result"]>]> {
  let summary = "Write one element";
  let description = [{
    For a u8 span, stores the low byte of `value` and advances the cursor by
    one.
  }];

  let arguments = (ins Eco_SpanCursor:$cursor, I64:$value);
  let results = (outs Eco_SpanCursor:$result);

  let assemblyFormat = "$cursor `,` $value attr-dict `:` qualified(type($result))";
  let hasVerifier = 1;
}

def Eco_SpanReadScalarOp : Eco_Op<"span.read_scalar",
                                  [AllTypesMatch<["cursor", "result"]>]> {
  let summary = "Read a multi-byte scalar from a byte span";
  let description = [{
    Reads the scalar `scalar` (i8, u16, i16, u32, i32, f32 or f64) at the
    cursor, in byte order `endian`, which is present exactly when the
    scalar is wider than one byte. Integers are extended to i64 (signed or
    unsigned as named) and floats to f64. The bytes are loaded one at a
    time, so the read is independent of alignment. Advances the cursor by
    the scalar's width. The caller guarantees the bounds with
    eco.span.require.
  }];

  let arguments = (ins Eco_SpanCursor:$cursor, Eco_SpanScalar:$scalar,
                       OptionalAttr<Eco_SpanEndian>:$endian);
  let results = (outs AnyTypeOf<[I64, F64]>:$value, Eco_SpanCursor:$result);

  let assemblyFormat =
    "$cursor $scalar (`(` $endian^ `)`)? attr-dict `:` type($value) `,` qualified(type($result))";
  let hasVerifier = 1;
}

def Eco_SpanWriteScalarOp : Eco_Op<"span.write_scalar",
                                   [MemoryEffects<[MemWrite]>,
                                    AllTypesMatch<["cursor", "result"]>]> {
  let summary = "Write a multi-byte scalar into a byte span";
  let description = [{
    Writes `value` as the scalar `scalar` (u16, i16, u32, i32, f32 or f64;
    a signed and an unsigned integer of one width write the same bits) in
    byte order `endian`, with an unaligned store, and advances the cursor by
    the scalar's width. An f32 is rounded from the f64 value. A one-byte
    write is eco.span.write.
  }];

  let arguments = (ins Eco_SpanCursor:$cursor, AnyTypeOf<[I64, F64]>:$value,
                       Eco_SpanScalar:$scalar, OptionalAttr<Eco_SpanEndian>:$endian);
  let results = (outs Eco_SpanCursor:$result);

  let assemblyFormat =
    "$cursor `,` $value $scalar (`(` $endian^ `)`)? attr-dict `:` type($value) `->` qualified(type($result))";
  let hasVerifier = 1;
}

//===----------------------------------------------------------------------===//
// Whole-span copies
//===----------------------------------------------------------------------===//

def Eco_SpanCopyOp : Eco_Op<"span.copy", [MemoryEffects<[MemRead, MemWrite]>,
                                           AllTypesMatch<["cursor", "result"]>]> {
  let summary = "Copy a whole span to the cursor";
  let description = [{
    Copies every element of `source`, an object of the family, to the
    cursor's position and advances the cursor past them. For `bytes`, a
    memcpy of elm_bytebuffer_len(source) bytes from elm_bytebuffer_data.
  }];

  let arguments = (ins Eco_SpanFamily:$family, Eco_SpanCursor:$cursor, Eco_Value:$source);
  let results = (outs Eco_SpanCursor:$result);

  let assemblyFormat =
    "$family $cursor `,` $source attr-dict `:` `(` type($source) `)` `->` qualified(type($result))";
  let hasVerifier = 1;
}

def Eco_SpanExtractOp : Eco_Op<"span.extract", [MemoryEffects<[MemRead, MemWrite]>,
                                                 AllTypesMatch<["cursor", "result"]>]> {
  let summary = "Copy the next elements into a new object";
  let description = [{
    Allocates a new object of the family holding the next `count` elements,
    copies them, and advances the cursor past them. The allocation may run a
    GC; the lowering re-derives the cursor and the source pointer from the
    cursor's buffer afterwards (BFOPS_039). The caller guarantees the bounds
    with eco.span.require.
  }];

  let arguments = (ins Eco_SpanFamily:$family, Eco_SpanCursor:$cursor, I32:$count);
  let results = (outs Eco_Value:$value, Eco_SpanCursor:$result);

  let assemblyFormat =
    "$family $cursor `,` $count attr-dict `:` type($value) `,` qualified(type($result))";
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
    right after it.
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
