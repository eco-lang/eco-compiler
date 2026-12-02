// RUN: %ecoc %s -emit=jit 2>&1 | %FileCheck %s
//
// Test eco.bf.write.bytes with empty ByteBuffer

module {
  func.func @main() -> i64 {
    // Create empty source ByteBuffer
    %src_size = arith.constant 0 : i32
    %src_buffer = eco.bf.alloc %src_size : !eco.value

    // Create destination buffer
    %dst_size = arith.constant 4 : i32
    %dst_buffer = eco.bf.alloc %dst_size : !eco.value
    %dst_cursor0 = eco.bf.cursor.init %dst_buffer : !eco.value -> !eco.bf.cursor

    // Write a marker first
    %marker = arith.constant 0xFF : i64
    %dst_cursor1 = eco.bf.write.u8 %dst_cursor0, %marker : !eco.bf.cursor

    // Copy empty bytes (should not advance cursor)
    %dst_cursor2 = eco.bf.write.bytes %dst_cursor1, %src_buffer : (!eco.value) -> !eco.bf.cursor

    // Write another marker
    %marker2 = arith.constant 0xEE : i64
    %dst_cursor3 = eco.bf.write.u8 %dst_cursor2, %marker2 : !eco.bf.cursor

    // Read back - should see both markers adjacent
    %read_cursor0 = eco.bf.decoder.cursor.init %dst_buffer : !eco.value -> !eco.bf.cursor
    %r1, %read_cursor1 = eco.bf.read.u8 %read_cursor0 : i64, !eco.bf.cursor
    %r2, %read_cursor2 = eco.bf.read.u8 %read_cursor1 : i64, !eco.bf.cursor

    eco.dbg %r1 : i64
    // CHECK: 255
    eco.dbg %r2 : i64
    // CHECK: 238

    %zero = arith.constant 0 : i64
    return %zero : i64
  }
}
