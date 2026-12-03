// RUN: not %ecoc %s -emit=mlir-llvm 2>&1 | %FileCheck %s
//
// plans/eco-span-03 P1 (SPAN_001): the array family takes an array cursor, not
// a u8 one; the string and chunk families are not accepted yet.

// CHECK: over the array family needs an int, float, char or boxed cursor

module {
  func.func @main() -> i64 {
    %n = arith.constant 1 : i32
    %a, %c = eco.span.alloc array %n : i32 -> !eco.value, !eco.span.cursor<u8>
    %z = arith.constant 0 : i64
    return %z : i64
  }
}
