// RUN: not %ecoc %s -emit=mlir 2>&1 | %FileCheck %s
//
// The eco.span verifiers (EcoOps.cpp) reject a cursor over u16 in the bytes family, not a legal
// (family, elem) pair (SPAN_001).

// CHECK: has a cursor over u16 in the bytes family, which is not a legal pair

module {
  func.func @f(%b: !eco.value, %c: !eco.span.cursor<bytes, u8>, %i: i64) {
    %d = eco.span.cursor %b : !eco.value -> !eco.span.cursor<bytes, u16>
    return
  }

  func.func @main() -> i64 {
    %zero = arith.constant 0 : i64
    return %zero : i64
  }
}
