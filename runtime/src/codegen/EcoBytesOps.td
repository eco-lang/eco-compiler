//===- EcoBytesOps.td - eco.bytes encoder operations --------*- tablegen -*-===//
//
// The `eco.bytes.encoder_*` ops: the escape hatch for a Bytes.Encode.Encoder
// subtree that BytesFusion could not reify at compile time. They hand the
// runtime Encoder value to the C++ walker, which measures it or writes it at
// a u8 cursor, and are lowered by SpanToLLVM (Passes/SpanToLLVM.cpp)
// (BFUSE_001).
//
// Included from Ops.td after EcoSpanOps.td, whose cursor type they use.
//
//===----------------------------------------------------------------------===//

def Eco_BytesEncoderWidthOp : Eco_Op<"bytes.encoder_width", [MemoryEffects<[MemRead]>]> {
  let summary = "Byte width of a Bytes.Encode.Encoder tree";
  let description = [{
    Returns the number of bytes `encoder`, a runtime Encoder Custom, writes.
    Calls elm_encoder_size, which walks the tree (Seq and Utf8 widths are
    cached in the Encoder layout).
  }];

  let arguments = (ins Eco_Value:$encoder);
  let results = (outs I32:$width);

  let assemblyFormat = "$encoder attr-dict `:` type($encoder) `->` type($width)";
}

def Eco_BytesEncoderWriteOp : Eco_Op<"bytes.encoder_write",
                                     [MemoryEffects<[MemRead, MemWrite]>,
                                      AllTypesMatch<["cursor", "result"]>]> {
  let summary = "Write a Bytes.Encode.Encoder tree at a u8 cursor";
  let description = [{
    Writes `encoder`, a runtime Encoder Custom, at the cursor's position
    with the C++ walker and advances the cursor by the bytes written. Calls
    elm_encoder_write_into, which does not allocate, so the cursor's buffer
    does not move during the call.
  }];

  let arguments = (ins Eco_SpanCursor:$cursor, Eco_Value:$encoder);
  let results = (outs Eco_SpanCursor:$result);

  let assemblyFormat =
    "$cursor `,` $encoder attr-dict `:` `(` type($encoder) `)` `->` qualified(type($result))";
  let hasVerifier = 1;
}
