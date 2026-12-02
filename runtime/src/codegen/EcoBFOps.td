//===- EcoBFOps.td - eco.bf (BytesFusion) operations -------*- tablegen -*-===//
//
// The `eco.bf.*` ops: fused byte encoding and decoding for Elm's Bytes.Encode
// and Bytes.Decode modules, emitted by BytesFusion
// (compiler/src/Compiler/GenerateMlir/BytesFusion/) and lowered to LLVM by
// BFToLLVM (Passes/BFToLLVM.cpp), which runs just before EcoToLLVM.
//
// Included from Ops.td: these ops belong to the eco dialect, and their heap
// operands and results are `!eco.value`. They were once a separate `bf`
// dialect.
//
// The family rests on one idea, the cursor. An `!eco.bf.cursor` is a position
// in a byte buffer together with the end of that buffer: a pair of pointers,
// current and end, which lowering turns into `{ ptr, ptr }`. An op that writes
// or reads takes a cursor and returns a new one advanced past the bytes it
// touched, so the order of byte accesses is carried by SSA values rather than
// by memory. Runtime helpers handle the heap layout (no GEPs into headers).
//
//===----------------------------------------------------------------------===//

//===----------------------------------------------------------------------===//
// Cursor type
//===----------------------------------------------------------------------===//

def Eco_BFCursorType : Eco_Type<"BFCursor", "bf.cursor"> {
  let summary = "Cursor for byte buffer traversal";
  let description = [{
    A cursor into a byte buffer, represented as a pair of pointers:
    (current_ptr, end_ptr). Write operations advance current_ptr
    and return a new cursor. Read operations advance and check bounds.
    During lowering, this becomes `{ ptr, ptr }` in LLVM IR.
  }];
  let builderCall = "$_builder.getType<eco::BFCursorType>()";
}

def Eco_BFCursor : Type<CPred<"llvm::isa<eco::BFCursorType>($_self)">,
                        "!eco.bf.cursor",
                        "eco::BFCursorType">,
                   BuildableType<"$_builder.getType<eco::BFCursorType>()">;

//===----------------------------------------------------------------------===//
// Endianness attribute
//===----------------------------------------------------------------------===//

def Eco_BFEndianness : I32EnumAttr<"BFEndianness", "Byte order", [
  I32EnumAttrCase<"LE", 0, "le">,  // Little-endian
  I32EnumAttrCase<"BE", 1, "be">   // Big-endian
]> {
  let cppNamespace = "::eco";
}

//===----------------------------------------------------------------------===//
// Buffer Allocation
//===----------------------------------------------------------------------===//

def Eco_BFAllocOp : Eco_Op<"bf.alloc", [MemoryEffects<[MemWrite]>]> {
  let summary = "Allocate a ByteBuffer of given size";
  let description = [{
    Allocates a ByteBuffer with the specified number of bytes.
    Returns an !eco.value (heap pointer) to the allocated ByteBuffer.

    This calls the runtime helper elm_alloc_bytebuffer(size).
  }];

  let arguments = (ins I32:$size);
  let results = (outs Eco_Value:$buffer);

  let assemblyFormat = "$size attr-dict `:` type($buffer)";
}

//===----------------------------------------------------------------------===//
// Cursor Operations
//===----------------------------------------------------------------------===//

def Eco_BFCursorInitOp : Eco_Op<"bf.cursor.init", []> {
  let summary = "Initialize a cursor from a ByteBuffer for encoding";
  let description = [{
    Creates a cursor pointing to the start of a ByteBuffer.
    The buffer argument is an !eco.value (heap pointer to a ByteBuffer).

    This calls elm_bytebuffer_data(buffer) to get the data pointer
    and elm_bytebuffer_len(buffer) to compute the end pointer.
  }];

  let arguments = (ins Eco_Value:$buffer);
  let results = (outs Eco_BFCursor:$cursor);

  let assemblyFormat = "$buffer attr-dict `:` type($buffer) `->` type($cursor)";
}

def Eco_BFCursorPtrOp : Eco_Op<"bf.cursor.ptr", [Pure]> {
  let summary = "Extract the current pointer from a cursor";
  let description = [{
    Returns the current byte pointer from the cursor.
    Used for getting the raw pointer to the buffer data.
  }];

  let arguments = (ins Eco_BFCursor:$cursor);
  let results = (outs I64:$ptr);  // Raw pointer as i64

  let assemblyFormat = "$cursor attr-dict `:` type($ptr)";
}

//===----------------------------------------------------------------------===//
// Write Operations (Encoder)
//===----------------------------------------------------------------------===//

def Eco_BFWriteU8Op : Eco_Op<"bf.write.u8", [MemoryEffects<[MemWrite]>]> {
  let summary = "Write an unsigned 8-bit integer";
  let description = [{
    Writes the low 8 bits of the value to the cursor position.
    Returns a new cursor with advanced position.
  }];

  let arguments = (ins Eco_BFCursor:$cursor, I64:$value);
  let results = (outs Eco_BFCursor:$result);

  let assemblyFormat = "$cursor `,` $value attr-dict `:` type($result)";
}

def Eco_BFWriteU16Op : Eco_Op<"bf.write.u16", [MemoryEffects<[MemWrite]>]> {
  let summary = "Write an unsigned 16-bit integer";
  let description = [{
    Writes the low 16 bits of the value to the cursor position.
    Byte order is determined by the endianness attribute.
    Returns a new cursor with advanced position.
  }];

  let arguments = (ins Eco_BFCursor:$cursor, I64:$value, Eco_BFEndianness:$endianness);
  let results = (outs Eco_BFCursor:$result);

  let assemblyFormat = "$cursor `,` $value `(` $endianness `)` attr-dict `:` type($result)";
}

def Eco_BFWriteU32Op : Eco_Op<"bf.write.u32", [MemoryEffects<[MemWrite]>]> {
  let summary = "Write an unsigned 32-bit integer";
  let description = [{
    Writes the low 32 bits of the value to the cursor position.
    Byte order is determined by the endianness attribute.
    Returns a new cursor with advanced position.
  }];

  let arguments = (ins Eco_BFCursor:$cursor, I64:$value, Eco_BFEndianness:$endianness);
  let results = (outs Eco_BFCursor:$result);

  let assemblyFormat = "$cursor `,` $value `(` $endianness `)` attr-dict `:` type($result)";
}

def Eco_BFWriteF32Op : Eco_Op<"bf.write.f32", [MemoryEffects<[MemWrite]>]> {
  let summary = "Write a 32-bit float";
  let description = [{
    Casts f64 to f32 and writes 4 bytes to the cursor position.
    Byte order is determined by the endianness attribute.
    Returns a new cursor with advanced position.
  }];

  let arguments = (ins Eco_BFCursor:$cursor, F64:$value, Eco_BFEndianness:$endianness);
  let results = (outs Eco_BFCursor:$result);

  let assemblyFormat = "$cursor `,` $value `(` $endianness `)` attr-dict `:` type($result)";
}

def Eco_BFWriteF64Op : Eco_Op<"bf.write.f64", [MemoryEffects<[MemWrite]>]> {
  let summary = "Write a 64-bit float";
  let description = [{
    Writes 8 bytes of f64 to the cursor position.
    Byte order is determined by the endianness attribute.
    Returns a new cursor with advanced position.
  }];

  let arguments = (ins Eco_BFCursor:$cursor, F64:$value, Eco_BFEndianness:$endianness);
  let results = (outs Eco_BFCursor:$result);

  let assemblyFormat = "$cursor `,` $value `(` $endianness `)` attr-dict `:` type($result)";
}

def Eco_BFWriteBytesOp : Eco_Op<"bf.write.bytes", [MemoryEffects<[MemRead, MemWrite]>]> {
  let summary = "Copy bytes from a ByteBuffer";
  let description = [{
    Copies all bytes from the source ByteBuffer to the cursor position.
    The source is an !eco.value representing a ByteBuffer.
    Returns a new cursor with advanced position.
  }];

  let arguments = (ins Eco_BFCursor:$cursor, Eco_Value:$bytes);
  let results = (outs Eco_BFCursor:$result);

  let assemblyFormat = "$cursor `,` $bytes attr-dict `:` `(` type($bytes) `)` `->` type($result)";
}

def Eco_BFWriteUtf8Op : Eco_Op<"bf.write.utf8", [MemoryEffects<[MemRead, MemWrite]>]> {
  let summary = "Write string as UTF-8 bytes";
  let description = [{
    Encodes an ElmString as UTF-8 and writes to the cursor position.
    The string is an !eco.value representing an ElmString.
    Returns a new cursor with advanced position.

    This calls elm_utf8_copy(string, cursor.ptr) internally.
  }];

  let arguments = (ins Eco_BFCursor:$cursor, Eco_Value:$string);
  let results = (outs Eco_BFCursor:$result);

  let assemblyFormat = "$cursor `,` $string attr-dict `:` `(` type($string) `)` `->` type($result)";
}

//===----------------------------------------------------------------------===//
// Width Computation Operations
//===----------------------------------------------------------------------===//

def Eco_BFUtf8WidthOp : Eco_Op<"bf.utf8_width", [MemoryEffects<[MemRead]>]> {
  let summary = "Compute UTF-8 byte width of a string";
  let description = [{
    Returns the number of bytes needed to encode the string as UTF-8.
    The string is an !eco.value representing an ElmString.

    This calls elm_utf8_width(string) internally.
  }];

  let arguments = (ins Eco_Value:$string);
  let results = (outs I32:$width);

  let assemblyFormat = "$string attr-dict `:` type($string) `->` type($width)";
}

def Eco_BFBytesWidthOp : Eco_Op<"bf.bytes_width", [MemoryEffects<[MemRead]>]> {
  let summary = "Get byte length of a ByteBuffer";
  let description = [{
    Returns the number of bytes in the ByteBuffer.
    The buffer is an !eco.value representing a ByteBuffer.

    This calls elm_bytebuffer_len(buffer) internally.
  }];

  let arguments = (ins Eco_Value:$buffer);
  let results = (outs I32:$width);

  let assemblyFormat = "$buffer attr-dict `:` type($buffer) `->` type($width)";
}

def Eco_BFEncoderWidthOp : Eco_Op<"bf.encoder.width", [MemoryEffects<[MemRead]>]> {
  let summary = "Compute byte width of a Bytes.Encode.Encoder tree";
  let description = [{
    Returns the total number of bytes the encoder tree would write when
    encoded. The argument is an !eco.value representing a runtime
    Encoder Custom (any of the I8/I16/I32/U8/U16/U32/F32/F64/Seq/Utf8/Bytes
    constructors).

    This is the escape-hatch counterpart to eco.bf.bytes_width — used when
    the compile-time reifier couldn't recognise an encoder subtree
    (e.g. higher-order map functions with function-typed parameters)
    and routes width computation back to the runtime walker.

    Calls elm_encoder_size(encoder) internally, which walks the tree
    once (sub-linear per-leaf because Seq/Utf8 widths are pre-cached
    in the encoder Custom layout).
  }];

  let arguments = (ins Eco_Value:$encoder);
  let results = (outs I32:$width);

  let assemblyFormat = "$encoder attr-dict `:` type($encoder) `->` type($width)";
}

def Eco_BFWriteEncoderOp : Eco_Op<"bf.write.encoder", [MemoryEffects<[MemRead, MemWrite]>]> {
  let summary = "Write a Bytes.Encode.Encoder tree via the runtime walker";
  let description = [{
    Escape hatch for encoder subtrees the bytes-fusion reifier did not
    statically recognise. Delegates to the existing C++ writeEncoder
    walker, which writes the encoder's bytes starting at the cursor's
    current position. Returns a new cursor advanced by bytes-written.

    The encoder argument is an !eco.value representing a runtime
    Encoder Custom. The runtime walker is GC-leaf (no Eco-heap
    allocation), so the cursor's underlying ByteBuffer is not relocated
    during the call.

    This calls elm_encoder_write_into(encoder, cursor.ptr) internally,
    which returns the number of bytes written.
  }];

  let arguments = (ins Eco_BFCursor:$cursor, Eco_Value:$encoder);
  let results = (outs Eco_BFCursor:$result);

  let assemblyFormat = "$cursor `,` $encoder attr-dict `:` `(` type($encoder) `)` `->` type($result)";
}

//===----------------------------------------------------------------------===//
// Read Operations (Decoder) - Phase 2
//===----------------------------------------------------------------------===//

def Eco_BFRequireOp : Eco_Op<"bf.require", []> {
  let summary = "Check if cursor has enough bytes remaining";
  let description = [{
    Bounds check for decoder operations.
    Returns true if cursor has at least 'bytes' remaining.
    Used in scf.if for fail-fast pattern.
  }];

  let arguments = (ins Eco_BFCursor:$cursor, I32:$bytes);
  let results = (outs I1:$ok);

  let assemblyFormat = "$cursor `,` $bytes attr-dict `:` type($ok)";
}

//===----------------------------------------------------------------------===//
// Scalar Read Operations (Decoder)
//===----------------------------------------------------------------------===//
//
// Safety model: Caller MUST emit eco.bf.require + fail-fast control flow BEFORE
// calling these read ops. The read ops perform unconditional loads - safe
// because bounds have already been verified by eco.bf.require.
//
// Return values use Elm-level types:
// - Integer reads (u8/i8/u16/i16/u32/i32) return i64 (Elm Int representation)
// - Float reads (f32/f64) return f64 (Elm Float representation)

def Eco_BFReadU8Op : Eco_Op<"bf.read.u8", []> {
  let summary = "Read unsigned 8-bit integer";
  let description = [{
    Reads 1 byte and zero-extends to i64 (Elm Int).
    Advances cursor by 1 byte.
    SAFETY: Caller must ensure bounds via eco.bf.require before this op.
  }];

  let arguments = (ins Eco_BFCursor:$cursor);
  let results = (outs I64:$value, Eco_BFCursor:$newCursor);

  let assemblyFormat = "$cursor attr-dict `:` type($value) `,` type($newCursor)";
}

def Eco_BFReadI8Op : Eco_Op<"bf.read.i8", []> {
  let summary = "Read signed 8-bit integer";
  let description = [{
    Reads 1 byte and sign-extends to i64 (Elm Int).
    Advances cursor by 1 byte.
    SAFETY: Caller must ensure bounds via eco.bf.require before this op.
  }];

  let arguments = (ins Eco_BFCursor:$cursor);
  let results = (outs I64:$value, Eco_BFCursor:$newCursor);

  let assemblyFormat = "$cursor attr-dict `:` type($value) `,` type($newCursor)";
}

def Eco_BFReadU16Op : Eco_Op<"bf.read.u16", []> {
  let summary = "Read unsigned 16-bit integer";
  let description = [{
    Reads 2 bytes with specified endianness and zero-extends to i64 (Elm Int).
    Advances cursor by 2 bytes.
    SAFETY: Caller must ensure bounds via eco.bf.require before this op.
  }];

  let arguments = (ins Eco_BFCursor:$cursor, Eco_BFEndianness:$endianness);
  let results = (outs I64:$value, Eco_BFCursor:$newCursor);

  let assemblyFormat = "$cursor `(` $endianness `)` attr-dict `:` type($value) `,` type($newCursor)";
}

def Eco_BFReadI16Op : Eco_Op<"bf.read.i16", []> {
  let summary = "Read signed 16-bit integer";
  let description = [{
    Reads 2 bytes with specified endianness and sign-extends to i64 (Elm Int).
    Advances cursor by 2 bytes.
    SAFETY: Caller must ensure bounds via eco.bf.require before this op.
  }];

  let arguments = (ins Eco_BFCursor:$cursor, Eco_BFEndianness:$endianness);
  let results = (outs I64:$value, Eco_BFCursor:$newCursor);

  let assemblyFormat = "$cursor `(` $endianness `)` attr-dict `:` type($value) `,` type($newCursor)";
}

def Eco_BFReadU32Op : Eco_Op<"bf.read.u32", []> {
  let summary = "Read unsigned 32-bit integer";
  let description = [{
    Reads 4 bytes with specified endianness and zero-extends to i64 (Elm Int).
    Advances cursor by 4 bytes.
    SAFETY: Caller must ensure bounds via eco.bf.require before this op.
  }];

  let arguments = (ins Eco_BFCursor:$cursor, Eco_BFEndianness:$endianness);
  let results = (outs I64:$value, Eco_BFCursor:$newCursor);

  let assemblyFormat = "$cursor `(` $endianness `)` attr-dict `:` type($value) `,` type($newCursor)";
}

def Eco_BFReadI32Op : Eco_Op<"bf.read.i32", []> {
  let summary = "Read signed 32-bit integer";
  let description = [{
    Reads 4 bytes with specified endianness and sign-extends to i64 (Elm Int).
    Advances cursor by 4 bytes.
    SAFETY: Caller must ensure bounds via eco.bf.require before this op.
  }];

  let arguments = (ins Eco_BFCursor:$cursor, Eco_BFEndianness:$endianness);
  let results = (outs I64:$value, Eco_BFCursor:$newCursor);

  let assemblyFormat = "$cursor `(` $endianness `)` attr-dict `:` type($value) `,` type($newCursor)";
}

def Eco_BFReadF32Op : Eco_Op<"bf.read.f32", []> {
  let summary = "Read 32-bit float";
  let description = [{
    Reads 4 bytes with specified endianness, interprets as float32,
    and extends to f64 (Elm Float).
    Advances cursor by 4 bytes.
    SAFETY: Caller must ensure bounds via eco.bf.require before this op.
  }];

  let arguments = (ins Eco_BFCursor:$cursor, Eco_BFEndianness:$endianness);
  let results = (outs F64:$value, Eco_BFCursor:$newCursor);

  let assemblyFormat = "$cursor `(` $endianness `)` attr-dict `:` type($value) `,` type($newCursor)";
}

def Eco_BFReadF64Op : Eco_Op<"bf.read.f64", []> {
  let summary = "Read 64-bit float";
  let description = [{
    Reads 8 bytes with specified endianness and interprets as f64 (Elm Float).
    Advances cursor by 8 bytes.
    SAFETY: Caller must ensure bounds via eco.bf.require before this op.
  }];

  let arguments = (ins Eco_BFCursor:$cursor, Eco_BFEndianness:$endianness);
  let results = (outs F64:$value, Eco_BFCursor:$newCursor);

  let assemblyFormat = "$cursor `(` $endianness `)` attr-dict `:` type($value) `,` type($newCursor)";
}

//===----------------------------------------------------------------------===//
// Heap Read Operations (Decoder)
//===----------------------------------------------------------------------===//
//
// These ops read variable-length data into Elm heap objects.
// - BOUNDS safety: Caller must ensure via eco.bf.require before calling.
// - ok flag: Indicates non-bounds failure (e.g., invalid UTF-8).

def Eco_BFReadBytesOp : Eco_Op<"bf.read.bytes", [MemoryEffects<[MemRead, MemWrite]>]> {
  let summary = "Read bytes into a new ByteBuffer";
  let description = [{
    Reads 'len' bytes into a newly allocated ByteBuffer.
    Returns the ByteBuffer as an !eco.value.
    Advances cursor by 'len' bytes.
    ok is true on success (allocation succeeded).
    SAFETY: Caller must ensure bounds via eco.bf.require before this op.
  }];

  let arguments = (ins Eco_BFCursor:$cursor, I32:$len);
  let results = (outs Eco_Value:$bytes, Eco_BFCursor:$newCursor, I1:$ok);

  let assemblyFormat = "$cursor `,` $len attr-dict `:` type($bytes) `,` type($newCursor) `,` type($ok)";
}

def Eco_BFReadUtf8Op : Eco_Op<"bf.read.utf8", [MemoryEffects<[MemRead, MemWrite]>]> {
  let summary = "Decode bytes as UTF-8 string";
  let description = [{
    Reads 'len' bytes and decodes them as UTF-8 into an ElmString.
    Returns the string as an !eco.value.
    Advances cursor by 'len' bytes.
    ok is true if UTF-8 decoding succeeded (valid UTF-8).
    SAFETY: Caller must ensure bounds via eco.bf.require before this op.
  }];

  let arguments = (ins Eco_BFCursor:$cursor, I32:$len);
  let results = (outs Eco_Value:$string, Eco_BFCursor:$newCursor, I1:$ok);

  let assemblyFormat = "$cursor `,` $len attr-dict `:` type($string) `,` type($newCursor) `,` type($ok)";
}

//===----------------------------------------------------------------------===//
// Cursor Init for Decoder
//===----------------------------------------------------------------------===//

def Eco_BFDecoderCursorInitOp : Eco_Op<"bf.decoder.cursor.init", []> {
  let summary = "Initialize cursor from Bytes for decoding";
  let description = [{
    Creates a cursor for decoding from a Bytes (ByteBuffer) value.
    The bytes argument is an !eco.value (heap pointer to a ByteBuffer).
    This is the decoder counterpart to eco.bf.cursor.init.
  }];

  let arguments = (ins Eco_Value:$bytes);
  let results = (outs Eco_BFCursor:$cursor);

  let assemblyFormat = "$bytes attr-dict `:` type($bytes) `->` type($cursor)";
}

//===----------------------------------------------------------------------===//
// Cursor Re-derivation across GC points (BFOPS_039)
//===----------------------------------------------------------------------===//
//
// A cursor holds raw pointers into its buffer's body, and a GC may move the
// buffer (a nursery ByteBuffer under the large-object threshold). BFToLLVM
// inserts this pair around every op that may collect while a cursor is live:
// eco.bf.cursor.offsets before the op, eco.bf.cursor.rebase after it. The buffer is
// an !eco.value, so the GC relocates it across the op; the rebase rebuilds the
// cursor at the same offsets in the (possibly moved) body.
//
// An encoder that keeps writing after a GC point writes into an object that
// has survived a GC, which HEAP_SNAPSHOT_001 forbids unless the object is a
// builder (the concurrent tenure job may be copying it). BFToLLVM brackets
// such a buffer with eco.bf.builder.begin right after its eco.bf.alloc and
// eco.bf.builder.end after its last write (HEAP_BUILDER_001..003).

def Eco_BFCursorOffsetsOp : Eco_Op<"bf.cursor.offsets", [MemoryEffects<[MemRead]>]> {
  let summary = "Offsets of a cursor's pointers from its buffer's data start";
  let description = [{
    Returns (ptr - data, end - data) for a cursor into `buffer`, where data is
    elm_bytebuffer_data(buffer). Paired with eco.bf.cursor.rebase across an op
    that may run a GC (BFOPS_039).
  }];

  let arguments = (ins Eco_BFCursor:$cursor, Eco_Value:$buffer);
  let results = (outs I64:$pos, I64:$end);

  let assemblyFormat = "$cursor `,` $buffer attr-dict `:` type($buffer)";
}

def Eco_BFCursorRebaseOp : Eco_Op<"bf.cursor.rebase", [MemoryEffects<[MemRead]>]> {
  let summary = "Rebuild a cursor from its buffer and offsets";
  let description = [{
    Returns the cursor (data + pos, data + end), where data is
    elm_bytebuffer_data(buffer) read now, after a possible GC moved the
    buffer. The offsets come from eco.bf.cursor.offsets (BFOPS_039).
  }];

  let arguments = (ins Eco_Value:$buffer, I64:$pos, I64:$end);
  let results = (outs Eco_BFCursor:$cursor);

  let assemblyFormat = "$buffer `,` $pos `,` $end attr-dict `:` type($buffer) `->` type($cursor)";
}

def Eco_BFBuilderBeginOp : Eco_Op<"bf.builder.begin", [MemoryEffects<[MemWrite]>]> {
  let summary = "Mark a fresh ByteBuffer as a builder while it is filled";
  let description = [{
    Sets the builder bit of a ByteBuffer just allocated by eco.bf.alloc, so the
    GC keeps it young and never tenures it while fused code writes into it
    across GC points (HEAP_BUILDER_001, HEAP_SNAPSHOT_001). Lowers to
    elm_bytebuffer_builder_begin. Inserted by BFToLLVM (BFOPS_039).
  }];

  let arguments = (ins Eco_Value:$buffer);

  let assemblyFormat = "$buffer attr-dict `:` type($buffer)";
}

def Eco_BFBuilderEndOp : Eco_Op<"bf.builder.end", [MemoryEffects<[MemWrite]>]> {
  let summary = "Clear the builder bit of a ByteBuffer after its last write";
  let description = [{
    Clears the builder bit set by eco.bf.builder.begin, before the buffer is
    published (HEAP_BUILDER_003). Lowers to elm_bytebuffer_builder_end.
    Inserted by BFToLLVM (BFOPS_039).
  }];

  let arguments = (ins Eco_Value:$buffer);

  let assemblyFormat = "$buffer attr-dict `:` type($buffer)";
}
