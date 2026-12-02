// RUN: %ecoc %s -emit=jit 2>&1 | %FileCheck %s
//
// Test eco.span.copy with empty ByteBuffer

module {
  func.func @main() -> i64 {
    // Create empty source ByteBuffer
    %src_size = arith.constant 0 : i32
    %src_buffer, %unused = eco.span.alloc bytes %src_size : i32 -> !eco.value, !eco.span.cursor<u8>

    // Create destination buffer
    %dst_size = arith.constant 4 : i32
    %dst_buffer, %dst_cursor0 = eco.span.alloc bytes %dst_size : i32 -> !eco.value, !eco.span.cursor<u8>

    // Write a marker first
    %marker = arith.constant 0xFF : i64
    %dst_cursor1 = eco.span.write %dst_cursor0, %marker : !eco.span.cursor<u8>

    // Copy empty bytes (should not advance cursor)
    %dst_cursor2 = eco.span.copy bytes %dst_cursor1, %src_buffer : (!eco.value) -> !eco.span.cursor<u8>

    // Write another marker
    %marker2 = arith.constant 0xEE : i64
    %dst_cursor3 = eco.span.write %dst_cursor2, %marker2 : !eco.span.cursor<u8>

    // Read back - should see both markers adjacent
    %read_cursor0 = eco.span.cursor bytes %dst_buffer : !eco.value -> !eco.span.cursor<u8>
    %r1, %read_cursor1 = eco.span.read %read_cursor0 : i64, !eco.span.cursor<u8>
    %r2, %read_cursor2 = eco.span.read %read_cursor1 : i64, !eco.span.cursor<u8>

    eco.dbg %r1 : i64
    // CHECK: 255
    eco.dbg %r2 : i64
    // CHECK: 238

    %zero = arith.constant 0 : i64
    return %zero : i64
  }
}
