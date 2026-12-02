// RUN: %ecoc %s -emit=jit 2>&1 | %FileCheck %s
//
// Test eco.bf.read.i16 signed big-endian

module {
  func.func @main() -> i64 {
    // Create buffer
    %size = arith.constant 8 : i32
    %buffer = eco.bf.alloc %size : !eco.value
    %cursor0 = eco.bf.cursor.init %buffer : !eco.value -> !eco.bf.cursor

    // Write values that will be negative when read as i16
    // -1 = 0xFFFF, -32768 = 0x8000
    %neg1 = arith.constant 65535 : i64  // 0xFFFF
    %cursor1 = eco.bf.write.u16 %cursor0, %neg1 (be) : !eco.bf.cursor
    %neg32768 = arith.constant 32768 : i64  // 0x8000
    %cursor2 = eco.bf.write.u16 %cursor1, %neg32768 (be) : !eco.bf.cursor

    // Read back as signed
    %read_cursor0 = eco.bf.decoder.cursor.init %buffer : !eco.value -> !eco.bf.cursor
    %r0, %read_cursor1 = eco.bf.read.i16 %read_cursor0 (be) : i64, !eco.bf.cursor
    %r1, %read_cursor2 = eco.bf.read.i16 %read_cursor1 (be) : i64, !eco.bf.cursor

    eco.dbg %r0 : i64
    // CHECK: -1
    eco.dbg %r1 : i64
    // CHECK: -32768

    %zero = arith.constant 0 : i64
    return %zero : i64
  }
}
