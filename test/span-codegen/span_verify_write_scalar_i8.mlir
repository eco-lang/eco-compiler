// RUN: not %ecoc %s -emit=mlir 2>&1 | %FileCheck %s
//
// The eco.span verifiers (EcoOps.cpp) reject write_scalar i8 (SPAN_001).

// CHECK: cannot write a one-byte scalar; use eco.span.write

module {
  func.func @f(%b: !eco.value, %c: !eco.span.cursor<bytes, u8>, %i: i64) {
    %c1 = eco.span.write_scalar %b, %c, %i i8 : i64 -> !eco.span.cursor<bytes, u8>
    return
  }

  func.func @main() -> i64 {
    %zero = arith.constant 0 : i64
    return %zero : i64
  }
}
