//===- EcoCharOps.td - eco.char operations -----------------*- tablegen -*-===//
//
// The eco.char.* ops on unboxed Chars (i32 code points). Included from Ops.td.
//
//===----------------------------------------------------------------------===//

def Eco_CharToIntOp : Eco_Op<"char.toInt", [Pure]> {
  let summary = "Convert Char to Int (Char.toCode)";
  let description = [{
    Get the Unicode code point of a character as an integer: the Char value
    zero-extended to i64 (a Char is one code point, KERN_008).

    ```mlir
    %code = eco.char.toInt %c : i32 -> i64
    ```
  }];
  let arguments = (ins Eco_Char:$value);
  let results = (outs Eco_Int:$result);
  let assemblyFormat = "$value attr-dict `:` type($value) `->` type($result)";
}

def Eco_CharFromIntOp : Eco_Op<"char.fromInt", [Pure]> {
  let summary = "Convert Int to Char (Char.fromCode)";
  let description = [{
    Create a character from a Unicode code point. Values outside the valid
    range 0..0x10FFFF become U+FFFD (Elm semantics); surrogate codes pass
    through unchanged.

    ```mlir
    %c = eco.char.fromInt %code : i64 -> i32
    ```
  }];
  let arguments = (ins Eco_Int:$value);
  let results = (outs Eco_Char:$result);
  let assemblyFormat = "$value attr-dict `:` type($value) `->` type($result)";
}

// Char comparisons - all return i1 (Bool)
// Char is i32 holding one code point (KERN_008). Ordering is the unsigned
// compare of the code points; eq/ne are plain integer equality.

def Eco_CharLtOp : Eco_Op<"char.lt", [Pure]> {
  let summary = "Char less-than comparison (unsigned)";
  let arguments = (ins Eco_Char:$lhs, Eco_Char:$rhs);
  let results = (outs Eco_Bool:$result);
  let assemblyFormat = "$lhs `,` $rhs attr-dict `:` type($lhs)";
}

def Eco_CharLeOp : Eco_Op<"char.le", [Pure]> {
  let summary = "Char less-than-or-equal comparison (unsigned)";
  let arguments = (ins Eco_Char:$lhs, Eco_Char:$rhs);
  let results = (outs Eco_Bool:$result);
  let assemblyFormat = "$lhs `,` $rhs attr-dict `:` type($lhs)";
}

def Eco_CharGtOp : Eco_Op<"char.gt", [Pure]> {
  let summary = "Char greater-than comparison (unsigned)";
  let arguments = (ins Eco_Char:$lhs, Eco_Char:$rhs);
  let results = (outs Eco_Bool:$result);
  let assemblyFormat = "$lhs `,` $rhs attr-dict `:` type($lhs)";
}

def Eco_CharGeOp : Eco_Op<"char.ge", [Pure]> {
  let summary = "Char greater-than-or-equal comparison (unsigned)";
  let arguments = (ins Eco_Char:$lhs, Eco_Char:$rhs);
  let results = (outs Eco_Bool:$result);
  let assemblyFormat = "$lhs `,` $rhs attr-dict `:` type($lhs)";
}

def Eco_CharEqOp : Eco_Op<"char.eq", [Pure, Commutative]> {
  let summary = "Char equality comparison";
  let arguments = (ins Eco_Char:$lhs, Eco_Char:$rhs);
  let results = (outs Eco_Bool:$result);
  let assemblyFormat = "$lhs `,` $rhs attr-dict `:` type($lhs)";
}

def Eco_CharNeOp : Eco_Op<"char.ne", [Pure, Commutative]> {
  let summary = "Char not-equal comparison";
  let arguments = (ins Eco_Char:$lhs, Eco_Char:$rhs);
  let results = (outs Eco_Bool:$result);
  let assemblyFormat = "$lhs `,` $rhs attr-dict `:` type($lhs)";
}

// The Char compare-to-Order op; the Int and Float ones are in EcoArithOps.td and
// the String ones in EcoStringOps.td. Each returns one of the three Order
// singletons (LT/EQ/GT) instead of allocating an Order per call, for
// `Utils.compare` on monomorphic operands.

def Eco_CharCmpOrderOp : Eco_Op<"char.cmp_order", [Pure]> {
  let summary = "Compare two chars; return Order singleton (LT/EQ/GT)";
  let description = [{
    Returns a pre-allocated Order Custom value as `!eco.value`. Char compares
    are unsigned compares of the code points (mirrors `eco.char.lt`, KERN_008).

    ```mlir
    %ord = eco.char.cmp_order %a, %b : i32
    ```
  }];
  let arguments = (ins Eco_Char:$lhs, Eco_Char:$rhs);
  let results = (outs Eco_Value:$result);
  let assemblyFormat = "$lhs `,` $rhs attr-dict `:` type($lhs)";
}
