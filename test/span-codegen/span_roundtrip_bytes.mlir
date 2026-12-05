// RUN: %ecoc %s -emit=jit 2>&1 | %FileCheck %s
//
// Test roundtrip: write bytes, read back, verify

module {
  func.func @main() -> i64 {
    // Create source buffer with 4 bytes
    %src_size = arith.constant 4 : i32
    %src, %src_cursor0 = eco.span.alloc %src_size : i32 -> !eco.value, !eco.span.cursor<bytes, u8>

    // Write known pattern
    %v1 = arith.constant 0x11 : i64
    %src_cursor1 = eco.span.write %src, %src_cursor0, %v1 : i64, !eco.span.cursor<bytes, u8>
    %v2 = arith.constant 0x22 : i64
    %src_cursor2 = eco.span.write %src, %src_cursor1, %v2 : i64, !eco.span.cursor<bytes, u8>
    %v3 = arith.constant 0x33 : i64
    %src_cursor3 = eco.span.write %src, %src_cursor2, %v3 : i64, !eco.span.cursor<bytes, u8>
    %v4 = arith.constant 0x44 : i64
    %src_cursor4 = eco.span.write %src, %src_cursor3, %v4 : i64, !eco.span.cursor<bytes, u8>

    // Create destination and copy
    %dst_size = arith.constant 8 : i32
    %dst, %dst_cursor0 = eco.span.alloc %dst_size : i32 -> !eco.value, !eco.span.cursor<bytes, u8>
    %copy_src1 = eco.span.cursor %src : !eco.value -> !eco.span.cursor<bytes, u8>
    %copy_len1 = eco.span.length bytes %src : !eco.value -> i32
    %dst_cursor1, %copy_end1 = eco.span.copy %dst, %dst_cursor0, %src, %copy_src1, %copy_len1 : !eco.span.cursor<bytes, u8>, !eco.span.cursor<bytes, u8>, i32

    // Read back from destination as bytes
    %read_cursor0 = eco.span.cursor %dst : !eco.value -> !eco.span.cursor<bytes, u8>
    %len = arith.constant 4 : i32
    %bytes, %read_cursor1 = eco.span.extract %dst, %read_cursor0, %len : i32 -> !eco.value, !eco.span.cursor<bytes, u8>

    // Verify by reading first byte of result
    %bytes_cursor = eco.span.cursor %bytes : !eco.value -> !eco.span.cursor<bytes, u8>
    %r1, %bytes_cursor1 = eco.span.read %bytes, %bytes_cursor : i64, !eco.span.cursor<bytes, u8>

    eco.dbg %r1 : i64
    // CHECK: 17

    %zero = arith.constant 0 : i64
    return %zero : i64
  }
}
