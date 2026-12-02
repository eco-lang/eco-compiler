// RUN: %ecoc %s -emit=jit 2>&1 | %FileCheck %s
//
// Test eco.bf.write.bytes - copy ByteBuffer payload

module {
  func.func @main() -> i64 {
    // Create source ByteBuffer with 4 bytes
    %src_size = arith.constant 4 : i32
    %src_buffer = eco.bf.alloc %src_size : !eco.value
    %src_cursor0 = eco.bf.cursor.init %src_buffer : !eco.value -> !eco.bf.cursor

    // Fill source with known values
    %v1 = arith.constant 0x11 : i64
    %src_cursor1 = eco.bf.write.u8 %src_cursor0, %v1 : !eco.bf.cursor
    %v2 = arith.constant 0x22 : i64
    %src_cursor2 = eco.bf.write.u8 %src_cursor1, %v2 : !eco.bf.cursor
    %v3 = arith.constant 0x33 : i64
    %src_cursor3 = eco.bf.write.u8 %src_cursor2, %v3 : !eco.bf.cursor
    %v4 = arith.constant 0x44 : i64
    %src_cursor4 = eco.bf.write.u8 %src_cursor3, %v4 : !eco.bf.cursor

    // Create destination buffer and copy bytes
    %dst_size = arith.constant 8 : i32
    %dst_buffer = eco.bf.alloc %dst_size : !eco.value
    %dst_cursor0 = eco.bf.cursor.init %dst_buffer : !eco.value -> !eco.bf.cursor

    %dst_cursor1 = eco.bf.write.bytes %dst_cursor0, %src_buffer : (!eco.value) -> !eco.bf.cursor

    // Read back from destination
    %read_cursor0 = eco.bf.decoder.cursor.init %dst_buffer : !eco.value -> !eco.bf.cursor
    %r1, %read_cursor1 = eco.bf.read.u8 %read_cursor0 : i64, !eco.bf.cursor
    %r2, %read_cursor2 = eco.bf.read.u8 %read_cursor1 : i64, !eco.bf.cursor
    %r3, %read_cursor3 = eco.bf.read.u8 %read_cursor2 : i64, !eco.bf.cursor
    %r4, %read_cursor4 = eco.bf.read.u8 %read_cursor3 : i64, !eco.bf.cursor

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
