// RUN: %ecoc %s -emit=jit 2>&1 | %FileCheck %s
//
// Test eco.span.read edge cases

module {
  func.func @main() -> i64 {
    // Create buffer with boundary values
    %size = arith.constant 4 : i32
    %buffer, %cursor0 = eco.span.alloc %size : i32 -> !eco.value, !eco.span.cursor<bytes, u8>

    // Write: 0, 127, 128, 255
    %v0 = arith.constant 0 : i64
    %cursor1 = eco.span.write %buffer, %cursor0, %v0 : i64, !eco.span.cursor<bytes, u8>
    %v127 = arith.constant 127 : i64
    %cursor2 = eco.span.write %buffer, %cursor1, %v127 : i64, !eco.span.cursor<bytes, u8>
    %v128 = arith.constant 128 : i64
    %cursor3 = eco.span.write %buffer, %cursor2, %v128 : i64, !eco.span.cursor<bytes, u8>
    %v255 = arith.constant 255 : i64
    %cursor4 = eco.span.write %buffer, %cursor3, %v255 : i64, !eco.span.cursor<bytes, u8>

    // Read back
    %read_cursor0 = eco.span.cursor %buffer : !eco.value -> !eco.span.cursor<bytes, u8>
    %r0, %read_cursor1 = eco.span.read %buffer, %read_cursor0 : i64, !eco.span.cursor<bytes, u8>
    %r1, %read_cursor2 = eco.span.read %buffer, %read_cursor1 : i64, !eco.span.cursor<bytes, u8>
    %r2, %read_cursor3 = eco.span.read %buffer, %read_cursor2 : i64, !eco.span.cursor<bytes, u8>
    %r3, %read_cursor4 = eco.span.read %buffer, %read_cursor3 : i64, !eco.span.cursor<bytes, u8>

    eco.dbg %r0 : i64
    // CHECK: 0
    eco.dbg %r1 : i64
    // CHECK: 127
    eco.dbg %r2 : i64
    // CHECK: 128
    eco.dbg %r3 : i64
    // CHECK: 255

    %zero = arith.constant 0 : i64
    return %zero : i64
  }
}
