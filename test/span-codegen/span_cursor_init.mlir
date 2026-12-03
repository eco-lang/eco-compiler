// RUN: %ecoc %s -emit=jit 2>&1 | %FileCheck %s
//
// Test the cursor eco.span.alloc returns: it starts at the buffer's first byte
// and ends at its last. Checked through a write and a read: two bytes written
// through the alloc's cursor read back through a fresh eco.span.cursor, and the
// write cursor still has room for exactly the remaining 30 bytes.

module {
  func.func @main() -> i64 {
    %size = arith.constant 32 : i32
    %buffer, %cursor = eco.span.alloc %size : i32 -> !eco.value, !eco.span.cursor<bytes, u8>

    %v1 = arith.constant 171 : i64
    %v2 = arith.constant 205 : i64
    %c1 = eco.span.write %buffer, %cursor, %v1 : i64, !eco.span.cursor<bytes, u8>
    %c2 = eco.span.write %buffer, %c1, %v2 : i64, !eco.span.cursor<bytes, u8>

    %r0 = eco.span.cursor %buffer : !eco.value -> !eco.span.cursor<bytes, u8>
    %a, %r1 = eco.span.read %buffer, %r0 : i64, !eco.span.cursor<bytes, u8>
    %b, %r2 = eco.span.read %buffer, %r1 : i64, !eco.span.cursor<bytes, u8>
    eco.dbg %a : i64
    // CHECK: [eco.dbg] 171
    eco.dbg %b : i64
    // CHECK: [eco.dbg] 205

    %thirty = arith.constant 30 : i32
    %thirtyone = arith.constant 31 : i32
    %fits = eco.span.require %c2, %thirty : !eco.span.cursor<bytes, u8>, i32
    %over = eco.span.require %c2, %thirtyone : !eco.span.cursor<bytes, u8>, i32
    %fits64 = arith.extui %fits : i1 to i64
    %over64 = arith.extui %over : i1 to i64
    eco.dbg %fits64 : i64
    // CHECK: [eco.dbg] 1
    eco.dbg %over64 : i64
    // CHECK: [eco.dbg] 0

    %zero = arith.constant 0 : i64
    return %zero : i64
  }
}
