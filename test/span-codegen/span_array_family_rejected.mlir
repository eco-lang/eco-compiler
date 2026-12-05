// RUN: not %ecoc %s -emit=mlir-llvm 2>&1 | %FileCheck %s
//
// SPAN_001: the cursor type names its family and element, and the array family
// holds int, float, char or boxed elements, not u8.

// CHECK: has a cursor over u8 in the array family, which is not a legal pair

module {
  func.func @main() -> i64 {
    %n = arith.constant 1 : i32
    %a, %c = eco.span.alloc %n : i32 -> !eco.value, !eco.span.cursor<array, u8>
    %z = arith.constant 0 : i64
    return %z : i64
  }
}
