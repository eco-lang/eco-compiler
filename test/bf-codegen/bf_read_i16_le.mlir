// RUN: %ecoc %s -emit=jit 2>&1 | %FileCheck %s
//
// Test eco.bf.read.i16 signed little-endian

module {
  func.func @main() -> i64 {
    // Create buffer
    %size = arith.constant 8 : i32
    %buffer = eco.bf.alloc %size : !eco.value
    %cursor0 = eco.bf.cursor.init %buffer : !eco.value -> !eco.bf.cursor

    // Write positive and negative values
    %pos = arith.constant 1000 : i64
    %cursor1 = eco.bf.write.u16 %cursor0, %pos (le) : !eco.bf.cursor
    %neg = arith.constant 65535 : i64  // -1 as i16
    %cursor2 = eco.bf.write.u16 %cursor1, %neg (le) : !eco.bf.cursor

    // Read back
    %read_cursor0 = eco.bf.decoder.cursor.init %buffer : !eco.value -> !eco.bf.cursor
    %r0, %read_cursor1 = eco.bf.read.i16 %read_cursor0 (le) : i64, !eco.bf.cursor
    %r1, %read_cursor2 = eco.bf.read.i16 %read_cursor1 (le) : i64, !eco.bf.cursor

    eco.dbg %r0 : i64
    // CHECK: 1000
    eco.dbg %r1 : i64
    // CHECK: -1

    %zero = arith.constant 0 : i64
    return %zero : i64
  }
}
