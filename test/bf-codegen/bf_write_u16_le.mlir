// RUN: %ecoc %s -emit=jit 2>&1 | %FileCheck %s
//
// Test eco.bf.write.u16 with little-endian

module {
  func.func @main() -> i64 {
    // Allocate buffer
    %size = arith.constant 4 : i32
    %buffer = eco.bf.alloc %size : !eco.value
    %cursor0 = eco.bf.cursor.init %buffer : !eco.value -> !eco.bf.cursor

    // Write u16 little-endian (0x1234 = 4660)
    %val = arith.constant 4660 : i64
    %cursor1 = eco.bf.write.u16 %cursor0, %val (le) : !eco.bf.cursor

    // Read back
    %read_cursor0 = eco.bf.decoder.cursor.init %buffer : !eco.value -> !eco.bf.cursor
    %read_val, %read_cursor1 = eco.bf.read.u16 %read_cursor0 (le) : i64, !eco.bf.cursor

    eco.dbg %read_val : i64
    // CHECK: 4660

    %zero = arith.constant 0 : i64
    return %zero : i64
  }
}
