// RUN: %ecoc %s -emit=jit 2>&1 | %FileCheck %s
//
// Test eco.span.copy - copy ByteBuffer payload

module {
  func.func @main() -> i64 {
    // Create source ByteBuffer with 4 bytes
    %src_size = arith.constant 4 : i32
    %src_buffer, %src_cursor0 = eco.span.alloc %src_size : i32 -> !eco.value, !eco.span.cursor<bytes, u8>

    // Fill source with known values
    %v1 = arith.constant 0x11 : i64
    %src_cursor1 = eco.span.write %src_buffer, %src_cursor0, %v1 : i64, !eco.span.cursor<bytes, u8>
    %v2 = arith.constant 0x22 : i64
    %src_cursor2 = eco.span.write %src_buffer, %src_cursor1, %v2 : i64, !eco.span.cursor<bytes, u8>
    %v3 = arith.constant 0x33 : i64
    %src_cursor3 = eco.span.write %src_buffer, %src_cursor2, %v3 : i64, !eco.span.cursor<bytes, u8>
    %v4 = arith.constant 0x44 : i64
    %src_cursor4 = eco.span.write %src_buffer, %src_cursor3, %v4 : i64, !eco.span.cursor<bytes, u8>

    // Create destination buffer and copy bytes
    %dst_size = arith.constant 8 : i32
    %dst_buffer, %dst_cursor0 = eco.span.alloc %dst_size : i32 -> !eco.value, !eco.span.cursor<bytes, u8>

    %copy_src1 = eco.span.cursor %src_buffer : !eco.value -> !eco.span.cursor<bytes, u8>
    %copy_len1 = eco.span.length bytes %src_buffer : !eco.value -> i32
    %dst_cursor1, %copy_end1 = eco.span.copy %dst_buffer, %dst_cursor0, %src_buffer, %copy_src1, %copy_len1 : !eco.span.cursor<bytes, u8>, !eco.span.cursor<bytes, u8>, i32

    // Read back from destination
    %read_cursor0 = eco.span.cursor %dst_buffer : !eco.value -> !eco.span.cursor<bytes, u8>
    %r1, %read_cursor1 = eco.span.read %dst_buffer, %read_cursor0 : i64, !eco.span.cursor<bytes, u8>
    %r2, %read_cursor2 = eco.span.read %dst_buffer, %read_cursor1 : i64, !eco.span.cursor<bytes, u8>
    %r3, %read_cursor3 = eco.span.read %dst_buffer, %read_cursor2 : i64, !eco.span.cursor<bytes, u8>
    %r4, %read_cursor4 = eco.span.read %dst_buffer, %read_cursor3 : i64, !eco.span.cursor<bytes, u8>

    eco.dbg %r1 : i64
    // CHECK: 17
    eco.dbg %r2 : i64
    // CHECK: 34
    eco.dbg %r3 : i64
    // CHECK: 51
    eco.dbg %r4 : i64
    // CHECK: 68

    %zero = arith.constant 0 : i64
    return %zero : i64
  }
}
