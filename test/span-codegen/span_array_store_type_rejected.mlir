// RUN: not %ecoc %s -emit=mlir-llvm 2>&1 | %FileCheck %s
//
// plans/eco-span-03 P1: eco.span.store carries an element in its cursor's type;
// an f64 stored through an int cursor is rejected.

// CHECK: carries a int element as 'f64'

module {
  func.func @main() -> i64 {
    %n = arith.constant 1 : i32
    %i0 = arith.constant 0 : i64
    %a, %c = eco.span.alloc %n : i32 -> !eco.value, !eco.span.cursor<array, int>
    %f = arith.constant 1.5 : f64
    eco.span.store %a, %c, %i0, %f : !eco.span.cursor<array, int>, f64
    return %i0 : i64
  }
}
