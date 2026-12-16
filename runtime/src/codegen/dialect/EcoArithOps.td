//===- EcoArithOps.td - eco Int and Float arithmetic -------*- tablegen -*-===//
//
// The eco.int.* and eco.float.* ops, with Elm's semantics, on unboxed i64
// and f64, and the value hash ops (eco.hash, hash.mix, hash.walk, hash.finish,
// hashed.value, hashed.view, CGEN_095/CGEN_097), lowered with them in
// Passes/EcoToLLVMArith.cpp. Included from Ops.td.
//
//===----------------------------------------------------------------------===//

// Eco-specific arithmetic operations with Elm semantics.
// All ops work on unboxed primitives (i64, f64) for efficiency.
// Key Elm semantics:
//   - Division by zero returns 0 (not exception)
//   - Integer to negative power returns 0
//   - modBy uses floored (Euclidean) modulo
//   - Integer overflow wraps (wrong answer preferred over exception)
//

//===----------------------------------------------------------------------===//
// 9.1 Integer Arithmetic
//===----------------------------------------------------------------------===//

def Eco_IntAddOp : Eco_Op<"int.add", [Pure, Commutative]> {
  let summary = "Elm integer addition";
  let description = [{
    Add two 64-bit signed integers. Overflow wraps.

    Example:
    ```mlir
    %sum = eco.int.add %a, %b : i64
    ```
  }];
  let arguments = (ins Eco_Int:$lhs, Eco_Int:$rhs);
  let results = (outs Eco_Int:$result);
  let assemblyFormat = "$lhs `,` $rhs attr-dict `:` type($result)";
}

def Eco_IntSubOp : Eco_Op<"int.sub", [Pure]> {
  let summary = "Elm integer subtraction";
  let description = [{
    Subtract two 64-bit signed integers. Overflow wraps.

    Example:
    ```mlir
    %diff = eco.int.sub %a, %b : i64
    ```
  }];
  let arguments = (ins Eco_Int:$lhs, Eco_Int:$rhs);
  let results = (outs Eco_Int:$result);
  let assemblyFormat = "$lhs `,` $rhs attr-dict `:` type($result)";
}

def Eco_IntMulOp : Eco_Op<"int.mul", [Pure, Commutative]> {
  let summary = "Elm integer multiplication";
  let description = [{
    Multiply two 64-bit signed integers. Overflow wraps.

    Example:
    ```mlir
    %prod = eco.int.mul %a, %b : i64
    ```
  }];
  let arguments = (ins Eco_Int:$lhs, Eco_Int:$rhs);
  let results = (outs Eco_Int:$result);
  let assemblyFormat = "$lhs `,` $rhs attr-dict `:` type($result)";
}

def Eco_IntDivOp : Eco_Op<"int.div", [Pure]> {
  let summary = "Elm integer division (returns 0 on divide-by-zero)";
  let description = [{
    Integer division with Elm semantics: division by zero returns 0
    instead of throwing an exception. Truncates toward zero.

    Examples:
      7 // 3 = 2
      7 // 0 = 0 (Elm semantics)
      -7 // 3 = -2 (truncated toward zero)
      MIN_INT // -1 = MIN_INT (wrapping; CGEN_084)

    ```mlir
    %quot = eco.int.div %a, %b : i64
    ```
  }];
  let arguments = (ins Eco_Int:$lhs, Eco_Int:$rhs);
  let results = (outs Eco_Int:$result);
  let assemblyFormat = "$lhs `,` $rhs attr-dict `:` type($result)";
}

def Eco_IntModByOp : Eco_Op<"int.modby", [Pure]> {
  let summary = "Elm modBy (floored/Euclidean modulo)";
  let description = [{
    Floored modulo operation. Result has same sign as modulus.
    Returns 0 if modulus is 0.

    Examples:
      modBy 4 7 = 3
      modBy 4 (-7) = 1  (not -3, floored)
      modBy (-4) 7 = -1 (not 3, floored)
      modBy 0 7 = 0     (Elm semantics)
      modBy -1 MIN_INT = 0 (CGEN_084)

    ```mlir
    %rem = eco.int.modby %modulus, %x : i64
    ```
  }];
  let arguments = (ins Eco_Int:$modulus, Eco_Int:$x);
  let results = (outs Eco_Int:$result);
  let assemblyFormat = "$modulus `,` $x attr-dict `:` type($result)";
}

def Eco_IntRemainderByOp : Eco_Op<"int.remainderby", [Pure]> {
  let summary = "Elm remainderBy (truncated modulo)";
  let description = [{
    Truncated modulo operation. Result has same sign as dividend.
    Returns 0 if divisor is 0.

    Examples:
      remainderBy 4 7 = 3
      remainderBy 4 (-7) = -3 (not 1, truncated)
      remainderBy 0 7 = 0     (Elm semantics)
      remainderBy -1 MIN_INT = 0 (CGEN_084)

    ```mlir
    %rem = eco.int.remainderby %divisor, %x : i64
    ```
  }];
  let arguments = (ins Eco_Int:$divisor, Eco_Int:$x);
  let results = (outs Eco_Int:$result);
  let assemblyFormat = "$divisor `,` $x attr-dict `:` type($result)";
}

def Eco_IntNegateOp : Eco_Op<"int.negate", [Pure]> {
  let summary = "Elm integer negation";
  let description = [{
    Negate an integer. Overflow wraps (MIN_INT negates to MIN_INT).

    ```mlir
    %neg = eco.int.negate %x : i64
    ```
  }];
  let arguments = (ins Eco_Int:$value);
  let results = (outs Eco_Int:$result);
  let assemblyFormat = "$value attr-dict `:` type($result)";
}

def Eco_IntAbsOp : Eco_Op<"int.abs", [Pure]> {
  let summary = "Elm integer absolute value";
  let description = [{
    Absolute value of an integer. Note: abs(MIN_INT) = MIN_INT (overflow wraps).

    ```mlir
    %abs = eco.int.abs %x : i64
    ```
  }];
  let arguments = (ins Eco_Int:$value);
  let results = (outs Eco_Int:$result);
  let assemblyFormat = "$value attr-dict `:` type($result)";
}

def Eco_IntPowOp : Eco_Op<"int.pow", [Pure]> {
  let summary = "Elm integer exponentiation";
  let description = [{
    Integer exponentiation. Overflow wraps. A negative exponent gives the
    truncation of the real result: 1 for base 1, 1 or -1 for base -1 (by the
    parity of the exponent), and 0 for every other base, 0 included
    (The Definition of Standard Elm, ruling A43).

    Examples:
      2 ^ 3 = 8
      2 ^ 0 = 1
      2 ^ -1 = 0 (mathematically 0.5, truncated to keep an Int)
      1 ^ -1 = 1
      (-1) ^ -3 = -1

    ```mlir
    %pow = eco.int.pow %base, %exp : i64
    ```
  }];
  let arguments = (ins Eco_Int:$base, Eco_Int:$exp);
  let results = (outs Eco_Int:$result);
  let assemblyFormat = "$base `,` $exp attr-dict `:` type($result)";
}

//===----------------------------------------------------------------------===//
// 9.2 Float Arithmetic
//===----------------------------------------------------------------------===//

def Eco_FloatAddOp : Eco_Op<"float.add", [Pure, Commutative]> {
  let summary = "Elm float addition";
  let description = [{
    Add two IEEE 754 double-precision floats.

    ```mlir
    %sum = eco.float.add %a, %b : f64
    ```
  }];
  let arguments = (ins Eco_Float:$lhs, Eco_Float:$rhs);
  let results = (outs Eco_Float:$result);
  let assemblyFormat = "$lhs `,` $rhs attr-dict `:` type($result)";
}

def Eco_FloatSubOp : Eco_Op<"float.sub", [Pure]> {
  let summary = "Elm float subtraction";
  let description = [{
    Subtract two IEEE 754 double-precision floats.

    ```mlir
    %diff = eco.float.sub %a, %b : f64
    ```
  }];
  let arguments = (ins Eco_Float:$lhs, Eco_Float:$rhs);
  let results = (outs Eco_Float:$result);
  let assemblyFormat = "$lhs `,` $rhs attr-dict `:` type($result)";
}

def Eco_FloatMulOp : Eco_Op<"float.mul", [Pure, Commutative]> {
  let summary = "Elm float multiplication";
  let description = [{
    Multiply two IEEE 754 double-precision floats.

    ```mlir
    %prod = eco.float.mul %a, %b : f64
    ```
  }];
  let arguments = (ins Eco_Float:$lhs, Eco_Float:$rhs);
  let results = (outs Eco_Float:$result);
  let assemblyFormat = "$lhs `,` $rhs attr-dict `:` type($result)";
}

def Eco_FloatDivOp : Eco_Op<"float.div", [Pure]> {
  let summary = "Elm float division (IEEE 754)";
  let description = [{
    Float division with IEEE 754 semantics.
    Division by zero returns Infinity or -Infinity.
    0/0 returns NaN.

    ```mlir
    %quot = eco.float.div %a, %b : f64
    ```
  }];
  let arguments = (ins Eco_Float:$lhs, Eco_Float:$rhs);
  let results = (outs Eco_Float:$result);
  let assemblyFormat = "$lhs `,` $rhs attr-dict `:` type($result)";
}

def Eco_FloatNegateOp : Eco_Op<"float.negate", [Pure]> {
  let summary = "Elm float negation";
  let description = [{
    Negate a float (flip sign bit).

    ```mlir
    %neg = eco.float.negate %x : f64
    ```
  }];
  let arguments = (ins Eco_Float:$value);
  let results = (outs Eco_Float:$result);
  let assemblyFormat = "$value attr-dict `:` type($result)";
}

def Eco_FloatAbsOp : Eco_Op<"float.abs", [Pure]> {
  let summary = "Elm float absolute value";
  let description = [{
    Absolute value of a float (clear sign bit).

    ```mlir
    %abs = eco.float.abs %x : f64
    ```
  }];
  let arguments = (ins Eco_Float:$value);
  let results = (outs Eco_Float:$result);
  let assemblyFormat = "$value attr-dict `:` type($result)";
}

def Eco_FloatPowOp : Eco_Op<"float.pow", [Pure]> {
  let summary = "Elm float exponentiation";
  let description = [{
    Float exponentiation. Follows IEEE 754 semantics.
    (-2.0) ^ 0.5 returns NaN.

    ```mlir
    %pow = eco.float.pow %base, %exp : f64
    ```
  }];
  let arguments = (ins Eco_Float:$base, Eco_Float:$exp);
  let results = (outs Eco_Float:$result);
  let assemblyFormat = "$base `,` $exp attr-dict `:` type($result)";
}

def Eco_FloatSqrtOp : Eco_Op<"float.sqrt", [Pure]> {
  let summary = "Elm square root";
  let description = [{
    Square root of a float. Returns NaN for negative inputs.

    ```mlir
    %sqrt = eco.float.sqrt %x : f64
    ```
  }];
  let arguments = (ins Eco_Float:$value);
  let results = (outs Eco_Float:$result);
  let assemblyFormat = "$value attr-dict `:` type($result)";
}

//===----------------------------------------------------------------------===//
// 9.2b Trigonometric Functions
//===----------------------------------------------------------------------===//

def Eco_FloatSinOp : Eco_Op<"float.sin", [Pure]> {
  let summary = "Sine function";
  let description = [{
    Compute sine of angle in radians.

    ```mlir
    %result = eco.float.sin %x : f64
    ```
  }];
  let arguments = (ins Eco_Float:$value);
  let results = (outs Eco_Float:$result);
  let assemblyFormat = "$value attr-dict `:` type($result)";
}

def Eco_FloatCosOp : Eco_Op<"float.cos", [Pure]> {
  let summary = "Cosine function";
  let description = [{
    Compute cosine of angle in radians.

    ```mlir
    %result = eco.float.cos %x : f64
    ```
  }];
  let arguments = (ins Eco_Float:$value);
  let results = (outs Eco_Float:$result);
  let assemblyFormat = "$value attr-dict `:` type($result)";
}

def Eco_FloatTanOp : Eco_Op<"float.tan", [Pure]> {
  let summary = "Tangent function";
  let description = [{
    Compute tangent of angle in radians.

    ```mlir
    %result = eco.float.tan %x : f64
    ```
  }];
  let arguments = (ins Eco_Float:$value);
  let results = (outs Eco_Float:$result);
  let assemblyFormat = "$value attr-dict `:` type($result)";
}

def Eco_FloatAsinOp : Eco_Op<"float.asin", [Pure]> {
  let summary = "Arc sine function";
  let description = [{
    Compute arc sine (inverse sine). Returns value in radians.
    Input must be in range [-1, 1], otherwise returns NaN.

    ```mlir
    %result = eco.float.asin %x : f64
    ```
  }];
  let arguments = (ins Eco_Float:$value);
  let results = (outs Eco_Float:$result);
  let assemblyFormat = "$value attr-dict `:` type($result)";
}

def Eco_FloatAcosOp : Eco_Op<"float.acos", [Pure]> {
  let summary = "Arc cosine function";
  let description = [{
    Compute arc cosine (inverse cosine). Returns value in radians.
    Input must be in range [-1, 1], otherwise returns NaN.

    ```mlir
    %result = eco.float.acos %x : f64
    ```
  }];
  let arguments = (ins Eco_Float:$value);
  let results = (outs Eco_Float:$result);
  let assemblyFormat = "$value attr-dict `:` type($result)";
}

def Eco_FloatAtanOp : Eco_Op<"float.atan", [Pure]> {
  let summary = "Arc tangent function";
  let description = [{
    Compute arc tangent (inverse tangent). Returns value in radians
    in range [-pi/2, pi/2].

    ```mlir
    %result = eco.float.atan %x : f64
    ```
  }];
  let arguments = (ins Eco_Float:$value);
  let results = (outs Eco_Float:$result);
  let assemblyFormat = "$value attr-dict `:` type($result)";
}

def Eco_FloatAtan2Op : Eco_Op<"float.atan2", [Pure]> {
  let summary = "Two-argument arc tangent";
  let description = [{
    Compute arc tangent of y/x, using signs to determine quadrant.
    Returns value in radians in range [-pi, pi].

    ```mlir
    %result = eco.float.atan2 %y, %x : f64
    ```
  }];
  let arguments = (ins Eco_Float:$y, Eco_Float:$x);
  let results = (outs Eco_Float:$result);
  let assemblyFormat = "$y `,` $x attr-dict `:` type($result)";
}

def Eco_FloatLogOp : Eco_Op<"float.log", [Pure]> {
  let summary = "Natural logarithm";
  let description = [{
    Compute natural logarithm (base e).
    Returns -Infinity for 0, NaN for negative inputs.

    ```mlir
    %result = eco.float.log %x : f64
    ```
  }];
  let arguments = (ins Eco_Float:$value);
  let results = (outs Eco_Float:$result);
  let assemblyFormat = "$value attr-dict `:` type($result)";
}

//===----------------------------------------------------------------------===//
// 9.2c Float Classification
//===----------------------------------------------------------------------===//

def Eco_FloatIsNaNOp : Eco_Op<"float.isNaN", [Pure]> {
  let summary = "Check if float is NaN";
  let description = [{
    Returns true if the value is NaN (Not a Number).

    ```mlir
    %result = eco.float.isNaN %x : f64
    ```
  }];
  let arguments = (ins Eco_Float:$value);
  let results = (outs Eco_Bool:$result);
  let assemblyFormat = "$value attr-dict `:` type($value)";
}

def Eco_FloatIsInfiniteOp : Eco_Op<"float.isInfinite", [Pure]> {
  let summary = "Check if float is infinite";
  let description = [{
    Returns true if the value is positive or negative infinity.

    ```mlir
    %result = eco.float.isInfinite %x : f64
    ```
  }];
  let arguments = (ins Eco_Float:$value);
  let results = (outs Eco_Bool:$result);
  let assemblyFormat = "$value attr-dict `:` type($value)";
}

//===----------------------------------------------------------------------===//
// 9.3 Type Conversions
//===----------------------------------------------------------------------===//

def Eco_IntToFloatOp : Eco_Op<"int.toFloat", [Pure]> {
  let summary = "Convert Int to Float";
  let description = [{
    Convert a 64-bit integer to IEEE 754 double.
    May lose precision for large integers.

    ```mlir
    %f = eco.int.toFloat %i : i64 -> f64
    ```
  }];
  let arguments = (ins Eco_Int:$value);
  let results = (outs Eco_Float:$result);
  let assemblyFormat = "$value attr-dict `:` type($value) `->` type($result)";
}

def Eco_FloatRoundOp : Eco_Op<"float.round", [Pure]> {
  let summary = "Round Float to nearest Int";
  let description = [{
    Round float to nearest integer (half away from zero).

    ```mlir
    %i = eco.float.round %f : f64 -> i64
    ```
  }];
  let arguments = (ins Eco_Float:$value);
  let results = (outs Eco_Int:$result);
  let assemblyFormat = "$value attr-dict `:` type($value) `->` type($result)";
}

def Eco_FloatFloorOp : Eco_Op<"float.floor", [Pure]> {
  let summary = "Round Float down to Int";
  let description = [{
    Round float down (toward negative infinity) to integer.

    ```mlir
    %i = eco.float.floor %f : f64 -> i64
    ```
  }];
  let arguments = (ins Eco_Float:$value);
  let results = (outs Eco_Int:$result);
  let assemblyFormat = "$value attr-dict `:` type($value) `->` type($result)";
}

def Eco_FloatCeilingOp : Eco_Op<"float.ceiling", [Pure]> {
  let summary = "Round Float up to Int";
  let description = [{
    Round float up (toward positive infinity) to integer.

    ```mlir
    %i = eco.float.ceiling %f : f64 -> i64
    ```
  }];
  let arguments = (ins Eco_Float:$value);
  let results = (outs Eco_Int:$result);
  let assemblyFormat = "$value attr-dict `:` type($value) `->` type($result)";
}

def Eco_FloatTruncateOp : Eco_Op<"float.truncate", [Pure]> {
  let summary = "Truncate Float toward zero to Int";
  let description = [{
    Truncate float toward zero to integer.

    ```mlir
    %i = eco.float.truncate %f : f64 -> i64
    ```
  }];
  let arguments = (ins Eco_Float:$value);
  let results = (outs Eco_Int:$result);
  let assemblyFormat = "$value attr-dict `:` type($value) `->` type($result)";
}

//===----------------------------------------------------------------------===//
// 9.4 Comparison Operations
//===----------------------------------------------------------------------===//

// Integer comparisons - all return i1 (Bool)

def Eco_IntLtOp : Eco_Op<"int.lt", [Pure]> {
  let summary = "Integer less-than comparison";
  let description = [{
    Compare two integers for less-than. Returns i1 (Bool).

    ```mlir
    %result = eco.int.lt %a, %b : i64
    ```
  }];
  let arguments = (ins Eco_Int:$lhs, Eco_Int:$rhs);
  let results = (outs Eco_Bool:$result);
  let assemblyFormat = "$lhs `,` $rhs attr-dict `:` type($lhs)";
}

def Eco_IntLeOp : Eco_Op<"int.le", [Pure]> {
  let summary = "Integer less-than-or-equal comparison";
  let description = [{
    Compare two integers for less-than-or-equal. Returns i1 (Bool).

    ```mlir
    %result = eco.int.le %a, %b : i64
    ```
  }];
  let arguments = (ins Eco_Int:$lhs, Eco_Int:$rhs);
  let results = (outs Eco_Bool:$result);
  let assemblyFormat = "$lhs `,` $rhs attr-dict `:` type($lhs)";
}

def Eco_IntGtOp : Eco_Op<"int.gt", [Pure]> {
  let summary = "Integer greater-than comparison";
  let description = [{
    Compare two integers for greater-than. Returns i1 (Bool).

    ```mlir
    %result = eco.int.gt %a, %b : i64
    ```
  }];
  let arguments = (ins Eco_Int:$lhs, Eco_Int:$rhs);
  let results = (outs Eco_Bool:$result);
  let assemblyFormat = "$lhs `,` $rhs attr-dict `:` type($lhs)";
}

def Eco_IntGeOp : Eco_Op<"int.ge", [Pure]> {
  let summary = "Integer greater-than-or-equal comparison";
  let description = [{
    Compare two integers for greater-than-or-equal. Returns i1 (Bool).

    ```mlir
    %result = eco.int.ge %a, %b : i64
    ```
  }];
  let arguments = (ins Eco_Int:$lhs, Eco_Int:$rhs);
  let results = (outs Eco_Bool:$result);
  let assemblyFormat = "$lhs `,` $rhs attr-dict `:` type($lhs)";
}

def Eco_IntEqOp : Eco_Op<"int.eq", [Pure, Commutative]> {
  let summary = "Integer equality comparison";
  let description = [{
    Compare two integers for equality. Returns i1 (Bool).

    ```mlir
    %result = eco.int.eq %a, %b : i64
    ```
  }];
  let arguments = (ins Eco_Int:$lhs, Eco_Int:$rhs);
  let results = (outs Eco_Bool:$result);
  let assemblyFormat = "$lhs `,` $rhs attr-dict `:` type($lhs)";
}

def Eco_IntNeOp : Eco_Op<"int.ne", [Pure, Commutative]> {
  let summary = "Integer not-equal comparison";
  let description = [{
    Compare two integers for inequality. Returns i1 (Bool).

    ```mlir
    %result = eco.int.ne %a, %b : i64
    ```
  }];
  let arguments = (ins Eco_Int:$lhs, Eco_Int:$rhs);
  let results = (outs Eco_Bool:$result);
  let assemblyFormat = "$lhs `,` $rhs attr-dict `:` type($lhs)";
}

// Float comparisons - all return i1 (Bool)
// Use ordered comparisons: return false if either operand is NaN

def Eco_FloatLtOp : Eco_Op<"float.lt", [Pure]> {
  let summary = "Float less-than comparison";
  let description = [{
    Compare two floats for less-than. Returns i1 (Bool).
    Returns false if either operand is NaN (ordered comparison).

    ```mlir
    %result = eco.float.lt %a, %b : f64
    ```
  }];
  let arguments = (ins Eco_Float:$lhs, Eco_Float:$rhs);
  let results = (outs Eco_Bool:$result);
  let assemblyFormat = "$lhs `,` $rhs attr-dict `:` type($lhs)";
}

def Eco_FloatLeOp : Eco_Op<"float.le", [Pure]> {
  let summary = "Float less-than-or-equal comparison";
  let description = [{
    Compare two floats for less-than-or-equal. Returns i1 (Bool).
    Returns false if either operand is NaN (ordered comparison).

    ```mlir
    %result = eco.float.le %a, %b : f64
    ```
  }];
  let arguments = (ins Eco_Float:$lhs, Eco_Float:$rhs);
  let results = (outs Eco_Bool:$result);
  let assemblyFormat = "$lhs `,` $rhs attr-dict `:` type($lhs)";
}

def Eco_FloatGtOp : Eco_Op<"float.gt", [Pure]> {
  let summary = "Float greater-than comparison";
  let description = [{
    Compare two floats for greater-than. Returns i1 (Bool).
    Returns false if either operand is NaN (ordered comparison).

    ```mlir
    %result = eco.float.gt %a, %b : f64
    ```
  }];
  let arguments = (ins Eco_Float:$lhs, Eco_Float:$rhs);
  let results = (outs Eco_Bool:$result);
  let assemblyFormat = "$lhs `,` $rhs attr-dict `:` type($lhs)";
}

def Eco_FloatGeOp : Eco_Op<"float.ge", [Pure]> {
  let summary = "Float greater-than-or-equal comparison";
  let description = [{
    Compare two floats for greater-than-or-equal. Returns i1 (Bool).
    Returns false if either operand is NaN (ordered comparison).

    ```mlir
    %result = eco.float.ge %a, %b : f64
    ```
  }];
  let arguments = (ins Eco_Float:$lhs, Eco_Float:$rhs);
  let results = (outs Eco_Bool:$result);
  let assemblyFormat = "$lhs `,` $rhs attr-dict `:` type($lhs)";
}

def Eco_FloatEqOp : Eco_Op<"float.eq", [Pure, Commutative]> {
  let summary = "Float equality comparison";
  let description = [{
    Compare two floats for equality. Returns i1 (Bool).
    Returns false if either operand is NaN (ordered comparison).
    Note: NaN != NaN per IEEE 754.

    ```mlir
    %result = eco.float.eq %a, %b : f64
    ```
  }];
  let arguments = (ins Eco_Float:$lhs, Eco_Float:$rhs);
  let results = (outs Eco_Bool:$result);
  let assemblyFormat = "$lhs `,` $rhs attr-dict `:` type($lhs)";
}

def Eco_FloatNeOp : Eco_Op<"float.ne", [Pure, Commutative]> {
  let summary = "Float not-equal comparison";
  let description = [{
    Compare two floats for inequality. Returns i1 (Bool).
    Returns true if either operand is NaN (the unordered comparison `une`).
    Note: NaN != NaN per IEEE 754.

    ```mlir
    %result = eco.float.ne %a, %b : f64
    ```
  }];
  let arguments = (ins Eco_Float:$lhs, Eco_Float:$rhs);
  let results = (outs Eco_Bool:$result);
  let assemblyFormat = "$lhs `,` $rhs attr-dict `:` type($lhs)";
}

def Eco_IntMinOp : Eco_Op<"int.min", [Pure, Commutative]> {
  let summary = "Elm integer minimum";
  let description = [{
    Return the smaller of two integers.

    ```mlir
    %min = eco.int.min %a, %b : i64
    ```
  }];
  let arguments = (ins Eco_Int:$lhs, Eco_Int:$rhs);
  let results = (outs Eco_Int:$result);
  let assemblyFormat = "$lhs `,` $rhs attr-dict `:` type($result)";
}

def Eco_IntMaxOp : Eco_Op<"int.max", [Pure, Commutative]> {
  let summary = "Elm integer maximum";
  let description = [{
    Return the larger of two integers.

    ```mlir
    %max = eco.int.max %a, %b : i64
    ```
  }];
  let arguments = (ins Eco_Int:$lhs, Eco_Int:$rhs);
  let results = (outs Eco_Int:$result);
  let assemblyFormat = "$lhs `,` $rhs attr-dict `:` type($result)";
}

def Eco_FloatMinOp : Eco_Op<"float.min", [Pure, Commutative]> {
  let summary = "Elm float minimum";
  let description = [{
    Return the smaller of two floats.
    If either is NaN, returns NaN; -0 is below +0 (IEEE 754-2019 minimum).

    ```mlir
    %min = eco.float.min %a, %b : f64
    ```
  }];
  let arguments = (ins Eco_Float:$lhs, Eco_Float:$rhs);
  let results = (outs Eco_Float:$result);
  let assemblyFormat = "$lhs `,` $rhs attr-dict `:` type($result)";
}

def Eco_FloatMaxOp : Eco_Op<"float.max", [Pure, Commutative]> {
  let summary = "Elm float maximum";
  let description = [{
    Return the larger of two floats.
    If either is NaN, returns NaN; +0 is above -0 (IEEE 754-2019 maximum).

    ```mlir
    %max = eco.float.max %a, %b : f64
    ```
  }];
  let arguments = (ins Eco_Float:$lhs, Eco_Float:$rhs);
  let results = (outs Eco_Float:$result);
  let assemblyFormat = "$lhs `,` $rhs attr-dict `:` type($result)";
}

//===----------------------------------------------------------------------===//
// 9.5 Bitwise Operations
//===----------------------------------------------------------------------===//

def Eco_IntAndOp : Eco_Op<"int.and", [Pure, Commutative]> {
  let summary = "Bitwise AND";
  let description = [{
    Bitwise AND of two integers.

    ```mlir
    %and = eco.int.and %a, %b : i64
    ```
  }];
  let arguments = (ins Eco_Int:$lhs, Eco_Int:$rhs);
  let results = (outs Eco_Int:$result);
  let assemblyFormat = "$lhs `,` $rhs attr-dict `:` type($result)";
}

def Eco_IntOrOp : Eco_Op<"int.or", [Pure, Commutative]> {
  let summary = "Bitwise OR";
  let description = [{
    Bitwise OR of two integers.

    ```mlir
    %or = eco.int.or %a, %b : i64
    ```
  }];
  let arguments = (ins Eco_Int:$lhs, Eco_Int:$rhs);
  let results = (outs Eco_Int:$result);
  let assemblyFormat = "$lhs `,` $rhs attr-dict `:` type($result)";
}

def Eco_IntXorOp : Eco_Op<"int.xor", [Pure, Commutative]> {
  let summary = "Bitwise XOR";
  let description = [{
    Bitwise XOR of two integers.

    ```mlir
    %xor = eco.int.xor %a, %b : i64
    ```
  }];
  let arguments = (ins Eco_Int:$lhs, Eco_Int:$rhs);
  let results = (outs Eco_Int:$result);
  let assemblyFormat = "$lhs `,` $rhs attr-dict `:` type($result)";
}

def Eco_IntComplementOp : Eco_Op<"int.complement", [Pure]> {
  let summary = "Bitwise NOT (complement)";
  let description = [{
    Bitwise complement (NOT) of an integer.

    ```mlir
    %not = eco.int.complement %x : i64
    ```
  }];
  let arguments = (ins Eco_Int:$value);
  let results = (outs Eco_Int:$result);
  let assemblyFormat = "$value attr-dict `:` type($result)";
}

def Eco_HashOp : Eco_Op<"hash", [Pure]> {
  let summary = "The value hash of a value of a known type";
  let description = [{
    eco's value hash (design_docs/theory/runtime/value-hash.md; eco/system's `Hash.hash` and
    `FNV.hash`), emitted by the front end where the hash kernel is called at a known type
    (plans/seq-data-structures-performance.md D1). `kind` says how the operand is held: `int` (i64),
    `float` (f64), `char` (i32) and `bool` (i1) are hashed inline exactly as the runtime walker hashes
    them; `string` and `value` (`!eco.value`) call `eco_hash_string` and `eco_hash_value`; `hashed`
    (`!eco.value`, an eco/system `Hash.Hashed`, HEAP_089) is the object's stored hash, one inline load.
    The result is in [1, 2^32). With ECO_HASH_INLINE=0 at lowering time every kind calls the runtime
    instead.

    ```mlir
    %h = eco.hash %k <{kind = "int"}> : i64 -> i64
    ```
  }];
  let arguments = (ins AnyType:$value, StrAttr:$kind, OptionalAttr<I64Attr>:$type_id);
  let results = (outs Eco_Int:$result);
  let assemblyFormat = "$value prop-dict attr-dict `:` type($value) `->` type($result)";
  let hasVerifier = 1;
}

def Eco_HashMixOp : Eco_Op<"hash.mix", [Pure]> {
  let summary = "One step of the value hash: a field mixed into the running state";
  let description = [{
    The runtime walker's step for one field of a tuple or record (design_docs/theory/runtime/
    value-hash.md), applied to the running 32-bit FNV state `state` (held in an i64), for a field of
    kind `int` (i64), `float` (f64), `char` (i32), `bool` (i1), `boolword` (a Bool as its True or False
    constant word, `!eco.value`), `string` (`!eco.value`, through `eco_hash_mix_string`) or `hashed`
    (`!eco.value`, a `Hash.Hashed`: the walker's `kHashed` marker, then the stored hash, loaded inline),
    or the bare marker `marker` when `kind` is `marker` (operand unused, i64).
    The front end emits a chain of these for `eco.hash` of a tuple or record of such fields, ending in
    `eco.hash.finish` (plans/seq-data-structures-performance.md D2).
  }];
  let arguments = (ins Eco_Int:$state, AnyType:$value, StrAttr:$kind, OptionalAttr<I64Attr>:$marker);
  let results = (outs Eco_Int:$result);
  let assemblyFormat = "$state `,` $value prop-dict attr-dict `:` type($value) `->` type($result)";
  let hasVerifier = 1;
}

def Eco_HashWalkOp : Eco_Op<"hash.walk", [Pure]> {
  let summary = "The runtime walker resumed for one field of a typed hash chain";
  let description = [{
    The walker's `boxed(value, depth)` (design_docs/theory/runtime/value-hash.md) applied to the
    running 32-bit FNV state `state` with `items` items left, for a field the front end does not unroll
    (a list, a custom type, any other boxed value; plans/seq-data-structures-performance.md D2). Its
    results are the new state and the items left. Lowers to one call of `eco_hash_walk`, which
    allocates nothing.
  }];
  let arguments = (ins Eco_Int:$state, Eco_Int:$items, Eco_Value:$value, I64Attr:$depth);
  let results = (outs Eco_Int:$newState, Eco_Int:$newItems);
  let assemblyFormat = "$state `,` $items `,` $value prop-dict attr-dict `:` type($value)";
}

def Eco_HashedValueOp : Eco_Op<"hashed.value", [Pure]> {
  let summary = "The value of a Hash.Hashed";
  let description = [{
    The value of an eco/system `Hash.Hashed` (HEAP_089): eco/system's `Hash.value`, read inline instead
    of calling `Eco_Kernel_FNV_value`. A view (HEAP_091) is its word without bit 53; a wrapper (an
    ElmHashed) has it in its `value` slot, loaded through the forwarding check. Bit 53 selects, without a
    branch. Neither is written after it is made, so the op is pure. With an `!eco.value` result the value is
    boxed. With an `i64`, `f64` or `i32` result (a `Hashed Int`, `Float` or `Char`) it is the wrapper's raw
    value slot (HEAP_089: a primitive is stored raw with its kind; a view never holds one), loaded without
    a box (plans/primitive-boxing-elimination.md step 6f).

    ```mlir
    %v = eco.hashed.value %h : !eco.value -> !eco.value
    %n = eco.hashed.value %h : !eco.value -> i64
    ```
  }];
  let arguments = (ins Eco_Value:$hashed);
  let results = (outs Eco_AnyValue:$result);
  let assemblyFormat = "$hashed attr-dict `:` type($hashed) `->` type($result)";
}

def Eco_HashedViewOp : Eco_Op<"hashed.view", [MemoryEffects<[MemWrite]>]> {
  let summary = "Make a Hash.Hashed view of a freshly built hash-slotted object";
  let description = [{
    Stores `hash` (the low 32 bits; the high half of the slot is 0) in the hash
    slot (HEAP_090) of `object`, the result of an `eco.construct.custom` with
    `hash_slot`, and returns its `Hash.Hashed` view (HEAP_091): the object's word
    with bit 53 set, `getelementptr i8, v, 1 << 53` (not `inbounds`), a pointer
    derived from `object`, as `eco.tag_word` makes one. `object` may be a tagged
    word (`eco.tag_word` of the construct); the view keeps its tag. No call that
    can collect comes between the construct and this op (CGEN_097).

    ```mlir
    %h = eco.hashed.view %obj, %hash : !eco.value, i64 -> !eco.value
    ```
  }];
  let arguments = (ins Eco_Value:$object, Eco_Int:$hash);
  let results = (outs Eco_Value:$result);
  let assemblyFormat = "$object `,` $hash attr-dict `:` type($object) `,` type($hash) `->` type($result)";
}

def Eco_HashFinishOp : Eco_Op<"hash.finish", [Pure]> {
  let summary = "The value hash's finaliser";
  let description = [{
    fmix32 of the running 32-bit FNV state, with 0 mapped to 1: the end of an `eco.hash.mix` chain.
  }];
  let arguments = (ins Eco_Int:$state);
  let results = (outs Eco_Int:$result);
  let assemblyFormat = "$state attr-dict `:` type($result)";
}

def Eco_IntBitmapIndexOp : Eco_Op<"int.bitmap_index", [Pure]> {
  let summary = "Count the set bits of a 32-bit bitmap below a bit index";
  let description = [{
    The number of set bits of `bitmap & (2^(index & 31) - 1) & 0xFFFFFFFF`: only the low 32 bits of
    `bitmap` count, and `index` is taken mod 32. eco/system's `Bitmap.index`
    (Compiler.IR.Kernel.Intrinsics); it lowers to `llvm.intr.ctpop`.

    ```mlir
    %i = eco.int.bitmap_index %bitmap, %index : i64
    ```
  }];
  let arguments = (ins Eco_Int:$bitmap, Eco_Int:$index);
  let results = (outs Eco_Int:$result);
  let assemblyFormat = "$bitmap `,` $index attr-dict `:` type($result)";
}

def Eco_IntPopCount32Op : Eco_Op<"int.popcount32", [Pure]> {
  let summary = "Count the set bits among the low 32 bits of an integer";
  let description = [{
    The number of set bits of `value & 0xFFFFFFFF`. eco/system's `Bitmap.popCount32`; it lowers to
    `llvm.intr.ctpop`.

    ```mlir
    %n = eco.int.popcount32 %x : i64
    ```
  }];
  let arguments = (ins Eco_Int:$value);
  let results = (outs Eco_Int:$result);
  let assemblyFormat = "$value attr-dict `:` type($result)";
}

def Eco_IntShiftLeftOp : Eco_Op<"int.shl", [Pure]> {
  let summary = "Shift left by n bits";
  let description = [{
    Shift left by n bits. Matches Elm's Bitwise.shiftLeftBy.
    Note: Elm argument order is (amount, value). The amount is taken
    modulo 64 (amount & 63), as in the kernel (CGEN_085).

    ```mlir
    %shl = eco.int.shl %amount, %value : i64
    ```
  }];
  let arguments = (ins Eco_Int:$amount, Eco_Int:$value);
  let results = (outs Eco_Int:$result);
  let assemblyFormat = "$amount `,` $value attr-dict `:` type($result)";
}

def Eco_IntShiftRightOp : Eco_Op<"int.shr", [Pure]> {
  let summary = "Arithmetic shift right by n bits";
  let description = [{
    Arithmetic shift right by n bits (preserves sign).
    Matches Elm's Bitwise.shiftRightBy. The amount is taken modulo 64
    (CGEN_085).

    ```mlir
    %shr = eco.int.shr %amount, %value : i64
    ```
  }];
  let arguments = (ins Eco_Int:$amount, Eco_Int:$value);
  let results = (outs Eco_Int:$result);
  let assemblyFormat = "$amount `,` $value attr-dict `:` type($result)";
}

def Eco_IntShiftRightZfOp : Eco_Op<"int.shru", [Pure]> {
  let summary = "Logical shift right by n bits (zero-fill)";
  let description = [{
    Logical shift right by n bits (fills with zeros).
    Matches Elm's Bitwise.shiftRightZfBy. The amount is taken modulo 64
    (CGEN_085).

    ```mlir
    %shru = eco.int.shru %amount, %value : i64
    ```
  }];
  let arguments = (ins Eco_Int:$amount, Eco_Int:$value);
  let results = (outs Eco_Int:$result);
  let assemblyFormat = "$amount `,` $value attr-dict `:` type($result)";
}

// Compare-to-Order: one of the three Order singletons (LT/EQ/GT) instead of an
// Order allocated per call, for `Utils.compare` on monomorphic Int and Float.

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
