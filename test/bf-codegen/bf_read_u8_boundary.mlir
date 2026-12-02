// RUN: %ecoc %s -emit=jit 2>&1 | %FileCheck %s
//
// Test eco.bf.read.u8 edge cases

module {
  func.func @main() -> i64 {
    // Create buffer with boundary values
    %size = arith.constant 4 : i32
    %buffer = eco.bf.alloc %size : !eco.value
    %cursor0 = eco.bf.cursor.init %buffer : !eco.value -> !eco.bf.cursor

    // Write: 0, 127, 128, 255
    %v0 = arith.constant 0 : i64
    %cursor1 = eco.bf.write.u8 %cursor0, %v0 : !eco.bf.cursor
    %v127 = arith.constant 127 : i64
    %cursor2 = eco.bf.write.u8 %cursor1, %v127 : !eco.bf.cursor
    %v128 = arith.constant 128 : i64
    %cursor3 = eco.bf.write.u8 %cursor2, %v128 : !eco.bf.cursor
    %v255 = arith.constant 255 : i64
    %cursor4 = eco.bf.write.u8 %cursor3, %v255 : !eco.bf.cursor

    // Read back
    %read_cursor0 = eco.bf.decoder.cursor.init %buffer : !eco.value -> !eco.bf.cursor
    %r0, %read_cursor1 = eco.bf.read.u8 %read_cursor0 : i64, !eco.bf.cursor
    %r1, %read_cursor2 = eco.bf.read.u8 %read_cursor1 : i64, !eco.bf.cursor
    %r2, %read_cursor3 = eco.bf.read.u8 %read_cursor2 : i64, !eco.bf.cursor
    %r3, %read_cursor4 = eco.bf.read.u8 %read_cursor3 : i64, !eco.bf.cursor

    eco.dbg %r0 : i64
    // CHECK: 0
    eco.dbg %r1 : i64
    // CHECK: 127
    eco.dbg %r2 : i64
    // CHECK: 128
    eco.dbg %r3 : i64
    // CHECK: 255

    %zero = arith.constant 0 : i64
    return %zero : i64
  }
}
