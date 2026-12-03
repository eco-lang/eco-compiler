// RUN: not %ecoc %s -emit=mlir 2>&1 | %FileCheck %s
//
// The eco.span verifiers (EcoOps.cpp) reject read_scalar u16 without endian (SPAN_001).

// CHECK: takes a byte order exactly when the scalar is wider than one byte; u16 needs one

module {
  func.func @f(%b: !eco.value, %c: !eco.span.cursor<bytes, u8>, %i: i64) {
    %v, %d1 = eco.span.read_scalar %b, %c u16 : i64, !eco.span.cursor<bytes, u8>
    return
  }

  func.func @main() -> i64 {
    %zero = arith.constant 0 : i64
    return %zero : i64
  }
}
