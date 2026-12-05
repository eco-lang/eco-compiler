// RUN: not %ecoc %s -emit=mlir-llvm 2>&1 | %FileCheck %s
//
// plans/eco-span-04 D5: eco.span.view shares its buffer's storage, so a view of a String
// builder before its eco.span.finish would publish an alias of an object still being written.
// CHECK: a view of a builder before its eco.span.finish

module {
  func.func @main() -> i64 {
    %n = arith.constant 4 : i32
    %one = arith.constant 1 : i64
    %b, %c = eco.span.alloc %n : i32 -> !eco.value, !eco.span.cursor<string, u16>
    %v, %c2 = eco.span.view %b, %c, %one : i64 -> !eco.value, !eco.span.cursor<string, u16>
    eco.span.finish %b, %c2 : !eco.value, !eco.span.cursor<string, u16>
    %z = arith.constant 0 : i64
    return %z : i64
  }
}
