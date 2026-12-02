// RUN: %ecoc %s -emit=jit 2>&1 | %FileCheck %s
//
// Test eco.bf.write.u8 - write single unsigned 8-bit value

module {
  func.func @main() -> i64 {
    // Allocate buffer and init cursor
    %size = arith.constant 4 : i32
    %buffer = eco.bf.alloc %size : !eco.value
    %cursor0 = eco.bf.cursor.init %buffer : !eco.value -> !eco.bf.cursor

    // Write u8 value (42)
    %val = arith.constant 42 : i64
    %cursor1 = eco.bf.write.u8 %cursor0, %val : !eco.bf.cursor

    // Read back via decoder cursor
    %read_cursor0 = eco.bf.decoder.cursor.init %buffer : !eco.value -> !eco.bf.cursor
    %read_val, %read_cursor1 = eco.bf.read.u8 %read_cursor0 : i64, !eco.bf.cursor

    eco.dbg %read_val : i64
    // CHECK: 42

    %zero = arith.constant 0 : i64
    return %zero : i64
  }
}
