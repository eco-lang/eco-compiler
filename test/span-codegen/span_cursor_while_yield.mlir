// RUN: %ecoc %s -emit=jit 2>&1 | %FileCheck %s
//
// A span cursor carried through scf.while and yielded by a span op alone: EcoToLLVM must convert the
// scf.yield whose operand is a cursor, not only one holding an !eco.value (found by plans/eco-span-04
// P3's String.reverse loop; BytesFusion's loops always yield an eco.value beside the cursor).
// CHECK: [eco.dbg] "aaa"

module {
  func.func @main() -> i64 {
    %n = arith.constant 3 : i64
    %n32 = arith.constant 3 : i32
    %b, %c = eco.span.alloc %n32 : i32 -> !eco.value, !eco.span.cursor<string, u16>
    %r:2 = scf.while (%i = %n, %cc = %c) : (i64, !eco.span.cursor<string, u16>) -> (i64, !eco.span.cursor<string, u16>) {
      %z = arith.constant 0 : i64
      %more = arith.cmpi sgt, %i, %z : i64
      scf.condition(%more) %i, %cc : i64, !eco.span.cursor<string, u16>
    } do {
    ^bb0(%i: i64, %cc: !eco.span.cursor<string, u16>):
      %ch = arith.constant 97 : i32
      %next = eco.span.write_char %b, %cc, %ch : !eco.span.cursor<string, u16>
      %one = arith.constant 1 : i64
      %j = arith.subi %i, %one : i64
      scf.yield %j, %next : i64, !eco.span.cursor<string, u16>
    }
    eco.span.finish %b, %r#1 : !eco.value, !eco.span.cursor<string, u16>
    eco.dbg %b : !eco.value
    %z = arith.constant 0 : i64
    return %z : i64
  }
}
