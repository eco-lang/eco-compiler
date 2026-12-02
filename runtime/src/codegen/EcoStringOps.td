//===- EcoStringOps.td - eco.string span operations ---------*- tablegen -*-===//
//
// The `eco.string.utf8_*` ops: the UTF-8 conversions between an ElmString and
// a u8 span, emitted by BytesFusion for Bytes.Encode.string,
// Bytes.Encode.getStringWidth and Bytes.Decode.string, and lowered by
// SpanToLLVM (Passes/SpanToLLVM.cpp) through the elm_utf8_* runtime helpers.
//
// Included from Ops.td after EcoSpanOps.td, whose cursor type they use. The
// other eco.string.* ops move here with plans/eco-span-04.
//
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
