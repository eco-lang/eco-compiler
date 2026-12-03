// RUN: not %ecoc %s -emit=mlir 2>&1 | %FileCheck %s
//
// The eco.span verifiers (EcoOps.cpp) reject read_scalar f64 with an i64 result (SPAN_001).

// CHECK: carries scalar f64 as f64, not 'i64'

module {
  func.func @f(%b: !eco.value, %c: !eco.span.cursor<bytes, u8>, %i: i64) {
    %v, %d1 = eco.span.read_scalar %b, %c f64 (le) : i64, !eco.span.cursor<bytes, u8>
    return
  }

  func.func @main() -> i64 {
    %zero = arith.constant 0 : i64
    return %zero : i64
  }
}
