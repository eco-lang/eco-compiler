// RUN: %ecoc %s -emit=jit 2>&1 | %FileCheck %s
//
// Test eco.bf.write.utf8 - write string as UTF-8 bytes

module {
  func.func @main() -> i64 {
    // Create a string "Hi"
    %str = eco.string_literal "Hi" : !eco.value

    // Get UTF-8 width (should be 2 for "Hi")
    %width = eco.bf.utf8_width %str : !eco.value -> i32
    %width64 = arith.extsi %width : i32 to i64
    eco.dbg %width64 : i64
    // CHECK: 2

    // Allocate buffer for UTF-8 output
    %size = arith.constant 16 : i32
    %buffer = eco.bf.alloc %size : !eco.value
    %cursor0 = eco.bf.cursor.init %buffer : !eco.value -> !eco.bf.cursor

    // Write "Hi" as UTF-8
    %cursor1 = eco.bf.write.utf8 %cursor0, %str : (!eco.value) -> !eco.bf.cursor

    // Read back first byte ('H' = 72)
    %read_cursor0 = eco.bf.decoder.cursor.init %buffer : !eco.value -> !eco.bf.cursor
    %byte1, %read_cursor1 = eco.bf.read.u8 %read_cursor0 : i64, !eco.bf.cursor
    eco.dbg %byte1 : i64
    // CHECK: 72

    // Read back second byte ('i' = 105)
    %byte2, %read_cursor2 = eco.bf.read.u8 %read_cursor1 : i64, !eco.bf.cursor
    eco.dbg %byte2 : i64
    // CHECK: 105

    %zero = arith.constant 0 : i64
    return %zero : i64
  }
}
