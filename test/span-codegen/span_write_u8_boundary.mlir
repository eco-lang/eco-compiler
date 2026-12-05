// RUN: %ecoc %s -emit=jit 2>&1 | %FileCheck %s
//
// Test eco.span.write edge cases: 0, 127, 255

module {
  func.func @main() -> i64 {
    // Allocate buffer for 3 bytes
    %size = arith.constant 3 : i32
    %buffer, %cursor0 = eco.span.alloc %size : i32 -> !eco.value, !eco.span.cursor<bytes, u8>

    // Write boundary values
    %val0 = arith.constant 0 : i64
    %cursor1 = eco.span.write %buffer, %cursor0, %val0 : i64, !eco.span.cursor<bytes, u8>

    %val127 = arith.constant 127 : i64
    %cursor2 = eco.span.write %buffer, %cursor1, %val127 : i64, !eco.span.cursor<bytes, u8>

    %val255 = arith.constant 255 : i64
    %cursor3 = eco.span.write %buffer, %cursor2, %val255 : i64, !eco.span.cursor<bytes, u8>

    // Read back all values
    %read_cursor0 = eco.span.cursor %buffer : !eco.value -> !eco.span.cursor<bytes, u8>
    %r0, %read_cursor1 = eco.span.read %buffer, %read_cursor0 : i64, !eco.span.cursor<bytes, u8>
    %r1, %read_cursor2 = eco.span.read %buffer, %read_cursor1 : i64, !eco.span.cursor<bytes, u8>
    %r2, %read_cursor3 = eco.span.read %buffer, %read_cursor2 : i64, !eco.span.cursor<bytes, u8>

    eco.dbg %r0 : i64
    // CHECK: 0
    eco.dbg %r1 : i64
    // CHECK: 127
    eco.dbg %r2 : i64
    // CHECK: 255

    %zero = arith.constant 0 : i64
    return %zero : i64
  }
}
