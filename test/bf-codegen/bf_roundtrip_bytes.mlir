// RUN: %ecoc %s -emit=jit 2>&1 | %FileCheck %s
//
// Test roundtrip: write bytes, read back, verify

module {
  func.func @main() -> i64 {
    // Create source buffer with 4 bytes
    %src_size = arith.constant 4 : i32
    %src = eco.bf.alloc %src_size : !eco.value
    %src_cursor0 = eco.bf.cursor.init %src : !eco.value -> !eco.bf.cursor

    // Write known pattern
    %v1 = arith.constant 0x11 : i64
    %src_cursor1 = eco.bf.write.u8 %src_cursor0, %v1 : !eco.bf.cursor
    %v2 = arith.constant 0x22 : i64
    %src_cursor2 = eco.bf.write.u8 %src_cursor1, %v2 : !eco.bf.cursor
    %v3 = arith.constant 0x33 : i64
    %src_cursor3 = eco.bf.write.u8 %src_cursor2, %v3 : !eco.bf.cursor
    %v4 = arith.constant 0x44 : i64
    %src_cursor4 = eco.bf.write.u8 %src_cursor3, %v4 : !eco.bf.cursor

    // Create destination and copy
    %dst_size = arith.constant 8 : i32
    %dst = eco.bf.alloc %dst_size : !eco.value
    %dst_cursor0 = eco.bf.cursor.init %dst : !eco.value -> !eco.bf.cursor
    %dst_cursor1 = eco.bf.write.bytes %dst_cursor0, %src : (!eco.value) -> !eco.bf.cursor

    // Read back from destination as bytes
    %read_cursor0 = eco.bf.decoder.cursor.init %dst : !eco.value -> !eco.bf.cursor
    %len = arith.constant 4 : i32
    %bytes, %read_cursor1, %ok = eco.bf.read.bytes %read_cursor0, %len : !eco.value, !eco.bf.cursor, i1

    // Verify by reading first byte of result
    %bytes_cursor = eco.bf.decoder.cursor.init %bytes : !eco.value -> !eco.bf.cursor
    %r1, %bytes_cursor1 = eco.bf.read.u8 %bytes_cursor : i64, !eco.bf.cursor

    eco.dbg %r1 : i64
    // CHECK: 17

    %zero = arith.constant 0 : i64
    return %zero : i64
  }
}
