// RUN: not %ecoc %s -emit=mlir-llvm 2>&1 | %FileCheck %s
//
// plans/eco-span-04 D3: a String has no builder bit, so a String builder written after an op
// that may run a GC is rejected; a String of unknown length is built in the unit scratch.
// CHECK: a String builder is written across an op that may run a GC

module {
  llvm.func @eco_minor_gc()
  func.func @main() -> i64 {
    %n = arith.constant 2 : i32
    %a = arith.constant 97 : i32
    %b, %c = eco.span.alloc %n : i32 -> !eco.value, !eco.span.cursor<string, u16>
    %c1 = eco.span.write_char %b, %c, %a : !eco.span.cursor<string, u16>
    llvm.call @eco_minor_gc() : () -> ()
    %c2 = eco.span.write_char %b, %c1, %a : !eco.span.cursor<string, u16>
    eco.span.finish %b, %c2 : !eco.value, !eco.span.cursor<string, u16>
    %z = arith.constant 0 : i64
    return %z : i64
  }
}
