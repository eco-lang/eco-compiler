// RUN: %ecoc %s -emit=jit 2>&1 | %FileCheck %s
//
// Test cursor threading through multiple writes

module {
  func.func @main() -> i64 {
    // Allocate buffer
    %size = arith.constant 16 : i32
    %buffer, %c0 = eco.span.alloc %size : i32 -> !eco.value, !eco.span.cursor<bytes, u8>

    // Chain of writes - each uses result of previous
    %v1 = arith.constant 1 : i64
    %c1 = eco.span.write %buffer, %c0, %v1 : i64, !eco.span.cursor<bytes, u8>
    %v2 = arith.constant 2 : i64
    %c2 = eco.span.write %buffer, %c1, %v2 : i64, !eco.span.cursor<bytes, u8>
    %v3 = arith.constant 3 : i64
    %c3 = eco.span.write %buffer, %c2, %v3 : i64, !eco.span.cursor<bytes, u8>
    %v4 = arith.constant 4 : i64
    %c4 = eco.span.write %buffer, %c3, %v4 : i64, !eco.span.cursor<bytes, u8>
    %v5 = arith.constant 5 : i64
    %c5 = eco.span.write %buffer, %c4, %v5 : i64, !eco.span.cursor<bytes, u8>

    // Read back to verify correct cursor threading
    %read_cursor0 = eco.span.cursor %buffer : !eco.value -> !eco.span.cursor<bytes, u8>
    %r1, %read_cursor1 = eco.span.read %buffer, %read_cursor0 : i64, !eco.span.cursor<bytes, u8>
    %r2, %read_cursor2 = eco.span.read %buffer, %read_cursor1 : i64, !eco.span.cursor<bytes, u8>
    %r3, %read_cursor3 = eco.span.read %buffer, %read_cursor2 : i64, !eco.span.cursor<bytes, u8>
    %r4, %read_cursor4 = eco.span.read %buffer, %read_cursor3 : i64, !eco.span.cursor<bytes, u8>
    %r5, %read_cursor5 = eco.span.read %buffer, %read_cursor4 : i64, !eco.span.cursor<bytes, u8>

    eco.dbg %r1 : i64
    // CHECK: 1
    eco.dbg %r2 : i64
    // CHECK: 2
    eco.dbg %r3 : i64
    // CHECK: 3
    eco.dbg %r4 : i64
    // CHECK: 4
    eco.dbg %r5 : i64
    // CHECK: 5

    %zero = arith.constant 0 : i64
    return %zero : i64
  }
}
