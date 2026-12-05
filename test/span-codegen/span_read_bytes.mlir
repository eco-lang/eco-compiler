// RUN: %ecoc %s -emit=jit 2>&1 | %FileCheck %s
//
// Test eco.span.extract - read bytes with known length

module {
  func.func @main() -> i64 {
    // Create buffer with some bytes
    %size = arith.constant 8 : i32
    %buffer, %cursor0 = eco.span.alloc %size : i32 -> !eco.value, !eco.span.cursor<bytes, u8>

    // Write known byte pattern
    %v1 = arith.constant 0x11 : i64
    %cursor1 = eco.span.write %buffer, %cursor0, %v1 : i64, !eco.span.cursor<bytes, u8>
    %v2 = arith.constant 0x22 : i64
    %cursor2 = eco.span.write %buffer, %cursor1, %v2 : i64, !eco.span.cursor<bytes, u8>
    %v3 = arith.constant 0x33 : i64
    %cursor3 = eco.span.write %buffer, %cursor2, %v3 : i64, !eco.span.cursor<bytes, u8>
    %v4 = arith.constant 0x44 : i64
    %cursor4 = eco.span.write %buffer, %cursor3, %v4 : i64, !eco.span.cursor<bytes, u8>

    // Read 4 bytes
    %read_cursor0 = eco.span.cursor %buffer : !eco.value -> !eco.span.cursor<bytes, u8>
    %len = arith.constant 4 : i32
    %bytes, %read_cursor1 = eco.span.extract %buffer, %read_cursor0, %len : i32 -> !eco.value, !eco.span.cursor<bytes, u8>

    // Read back from the new ByteBuffer
    %new_read_cursor = eco.span.cursor %bytes : !eco.value -> !eco.span.cursor<bytes, u8>
    %r1, %new_read_cursor1 = eco.span.read %bytes, %new_read_cursor : i64, !eco.span.cursor<bytes, u8>
    eco.dbg %r1 : i64
    // CHECK: 17

    %zero = arith.constant 0 : i64
    return %zero : i64
  }
}
