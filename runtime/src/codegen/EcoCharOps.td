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

//===----------------------------------------------------------------------===//
// 9.5 Compare-to-Order Intrinsics
//===----------------------------------------------------------------------===//
//
// Direct primitive `compare` ops that return one of three pre-allocated Order
// singletons (LT/EQ/GT) instead of allocating a fresh Order Custom per call.
// These intrinsics are dispatched in MLIRGen for `Utils.compare` on monomorphic
// Int/Float/Char operands and replace the usual `eco.box`+kernel call shape.

def Eco_IntCmpOrderOp : Eco_Op<"int.cmp_order", [Pure]> {
  let summary = "Compare two ints; return Order singleton (LT/EQ/GT)";
  let description = [{
    Returns a pre-allocated Order Custom value as `!eco.value`.

    ```mlir
    %ord = eco.int.cmp_order %a, %b : i64
    ```
  }];
  let arguments = (ins Eco_Int:$lhs, Eco_Int:$rhs);
  let results = (outs Eco_Value:$result);
  let assemblyFormat = "$lhs `,` $rhs attr-dict `:` type($lhs)";
}

def Eco_FloatCmpOrderOp : Eco_Op<"float.cmp_order", [Pure]> {
  let summary = "Compare two floats; return Order singleton (LT/EQ/GT)";
  let description = [{
    Returns a pre-allocated Order Custom value as `!eco.value`. Uses ordered
    `<` and `>`, so any NaN routes to EQ (matches Elm's Basics.compare).

    ```mlir
    %ord = eco.float.cmp_order %a, %b : f64
    ```
  }];
  let arguments = (ins Eco_Float:$lhs, Eco_Float:$rhs);
  let results = (outs Eco_Value:$result);
  let assemblyFormat = "$lhs `,` $rhs attr-dict `:` type($lhs)";
}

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

// String compare ops. Unlike the primitive cmp_order ops above (which read no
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

def Eco_ValueEqOp : Eco_Op<"value.eq", [Pure, Commutative]> {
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

    ```mlir
    %eq = eco.value.eq %a, %b : !eco.value
    ```
  }];
  let arguments = (ins Eco_Value:$lhs, Eco_Value:$rhs);
  let results = (outs Eco_Bool:$result);
  let assemblyFormat = "$lhs `,` $rhs attr-dict `:` type($lhs)";
}
