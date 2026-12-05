// RUN: %ecoc %s -emit=jit 2>&1 | %FileCheck %s
//
// Test eco.span.copy with empty ByteBuffer

module {
  func.func @main() -> i64 {
    // Create empty source ByteBuffer
    %src_size = arith.constant 0 : i32
    %src_buffer, %unused = eco.span.alloc %src_size : i32 -> !eco.value, !eco.span.cursor<bytes, u8>

    // Create destination buffer
    %dst_size = arith.constant 4 : i32
    %dst_buffer, %dst_cursor0 = eco.span.alloc %dst_size : i32 -> !eco.value, !eco.span.cursor<bytes, u8>

    // Write a marker first
    %marker = arith.constant 0xFF : i64
    %dst_cursor1 = eco.span.write %dst_buffer, %dst_cursor0, %marker : i64, !eco.span.cursor<bytes, u8>

    // Copy empty bytes (should not advance cursor)
    %copy_src1 = eco.span.cursor %src_buffer : !eco.value -> !eco.span.cursor<bytes, u8>
    %copy_len1 = eco.span.length bytes %src_buffer : !eco.value -> i32
    %dst_cursor2, %copy_end1 = eco.span.copy %dst_buffer, %dst_cursor1, %src_buffer, %copy_src1, %copy_len1 : !eco.span.cursor<bytes, u8>, !eco.span.cursor<bytes, u8>, i32

    // Write another marker
    %marker2 = arith.constant 0xEE : i64
    %dst_cursor3 = eco.span.write %dst_buffer, %dst_cursor2, %marker2 : i64, !eco.span.cursor<bytes, u8>

    // Read back - should see both markers adjacent
    %read_cursor0 = eco.span.cursor %dst_buffer : !eco.value -> !eco.span.cursor<bytes, u8>
    %r1, %read_cursor1 = eco.span.read %dst_buffer, %read_cursor0 : i64, !eco.span.cursor<bytes, u8>
    %r2, %read_cursor2 = eco.span.read %dst_buffer, %read_cursor1 : i64, !eco.span.cursor<bytes, u8>

    eco.dbg %r1 : i64
    // CHECK: 255
    eco.dbg %r2 : i64
    // CHECK: 238

    %zero = arith.constant 0 : i64
    return %zero : i64
  }
}
