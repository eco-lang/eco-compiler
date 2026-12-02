// RUN: %ecoc %s -emit=jit 2>&1 | %FileCheck %s
//
// Test roundtrip: write bytes, read back, verify

module {
  func.func @main() -> i64 {
    // Create source buffer with 4 bytes
    %src_size = arith.constant 4 : i32
    %src, %src_cursor0 = eco.span.alloc bytes %src_size : i32 -> !eco.value, !eco.span.cursor<u8>

    // Write known pattern
    %v1 = arith.constant 0x11 : i64
    %src_cursor1 = eco.span.write %src_cursor0, %v1 : !eco.span.cursor<u8>
    %v2 = arith.constant 0x22 : i64
    %src_cursor2 = eco.span.write %src_cursor1, %v2 : !eco.span.cursor<u8>
    %v3 = arith.constant 0x33 : i64
    %src_cursor3 = eco.span.write %src_cursor2, %v3 : !eco.span.cursor<u8>
    %v4 = arith.constant 0x44 : i64
    %src_cursor4 = eco.span.write %src_cursor3, %v4 : !eco.span.cursor<u8>

    // Create destination and copy
    %dst_size = arith.constant 8 : i32
    %dst, %dst_cursor0 = eco.span.alloc bytes %dst_size : i32 -> !eco.value, !eco.span.cursor<u8>
    %dst_cursor1 = eco.span.copy bytes %dst_cursor0, %src : (!eco.value) -> !eco.span.cursor<u8>

    // Read back from destination as bytes
    %read_cursor0 = eco.span.cursor bytes %dst : !eco.value -> !eco.span.cursor<u8>
    %len = arith.constant 4 : i32
    %bytes, %read_cursor1 = eco.span.extract bytes %read_cursor0, %len : !eco.value, !eco.span.cursor<u8>

    // Verify by reading first byte of result
    %bytes_cursor = eco.span.cursor bytes %bytes : !eco.value -> !eco.span.cursor<u8>
    %r1, %bytes_cursor1 = eco.span.read %bytes_cursor : i64, !eco.span.cursor<u8>

    eco.dbg %r1 : i64
    // CHECK: 17

    %zero = arith.constant 0 : i64
    return %zero : i64
  }
}
