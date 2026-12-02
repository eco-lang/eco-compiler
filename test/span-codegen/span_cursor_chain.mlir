// RUN: %ecoc %s -emit=jit 2>&1 | %FileCheck %s
//
// Test cursor threading through multiple writes

module {
  func.func @main() -> i64 {
    // Allocate buffer
    %size = arith.constant 16 : i32
    %buffer, %c0 = eco.span.alloc bytes %size : i32 -> !eco.value, !eco.span.cursor<u8>

    // Chain of writes - each uses result of previous
    %v1 = arith.constant 1 : i64
    %c1 = eco.span.write %c0, %v1 : !eco.span.cursor<u8>
    %v2 = arith.constant 2 : i64
    %c2 = eco.span.write %c1, %v2 : !eco.span.cursor<u8>
    %v3 = arith.constant 3 : i64
    %c3 = eco.span.write %c2, %v3 : !eco.span.cursor<u8>
    %v4 = arith.constant 4 : i64
    %c4 = eco.span.write %c3, %v4 : !eco.span.cursor<u8>
    %v5 = arith.constant 5 : i64
    %c5 = eco.span.write %c4, %v5 : !eco.span.cursor<u8>

    // Read back to verify correct cursor threading
    %read_cursor0 = eco.span.cursor bytes %buffer : !eco.value -> !eco.span.cursor<u8>
    %r1, %read_cursor1 = eco.span.read %read_cursor0 : i64, !eco.span.cursor<u8>
    %r2, %read_cursor2 = eco.span.read %read_cursor1 : i64, !eco.span.cursor<u8>
    %r3, %read_cursor3 = eco.span.read %read_cursor2 : i64, !eco.span.cursor<u8>
    %r4, %read_cursor4 = eco.span.read %read_cursor3 : i64, !eco.span.cursor<u8>
    %r5, %read_cursor5 = eco.span.read %read_cursor4 : i64, !eco.span.cursor<u8>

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
