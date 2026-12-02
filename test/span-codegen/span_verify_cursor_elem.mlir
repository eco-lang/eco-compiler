// RUN: not %ecoc %s -emit=mlir 2>&1 | %FileCheck %s
//
// The eco.span verifiers (EcoOps.cpp) reject a <u16> cursor (SPAN_001).

// CHECK: supports only !eco.span.cursor<u8> so far

module {
  func.func @f(%b: !eco.value, %c: !eco.span.cursor<u8>, %i: i64) {
    %d = eco.span.cursor bytes %b : !eco.value -> !eco.span.cursor<u16>
    return
  }

  func.func @main() -> i64 {
    %zero = arith.constant 0 : i64
    return %zero : i64
  }
}
