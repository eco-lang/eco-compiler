// RUN: %ecoc %s -emit=jit 2>&1 | %FileCheck %s
//
// Test eco.bf.write.utf8 with ASCII-only string

module {
  func.func @main() -> i64 {
    // Test UTF-8 width computation for ASCII
    // ASCII characters are 1 byte each in UTF-8
    %str = eco.string_literal "Hello" : !eco.value
    %width = eco.bf.utf8_width %str : !eco.value -> i32
    %width64 = arith.extsi %width : i32 to i64
    eco.dbg %width64 : i64
    // CHECK: 5

    // Allocate buffer and write
    %size = arith.constant 16 : i32
    %buffer = eco.bf.alloc %size : !eco.value
    %cursor0 = eco.bf.cursor.init %buffer : !eco.value -> !eco.bf.cursor

    %cursor1 = eco.bf.write.utf8 %cursor0, %str : (!eco.value) -> !eco.bf.cursor

    // Read back first byte ('H' = 72)
    %read_cursor0 = eco.bf.decoder.cursor.init %buffer : !eco.value -> !eco.bf.cursor
    %r1, %read_cursor1 = eco.bf.read.u8 %read_cursor0 : i64, !eco.bf.cursor
    eco.dbg %r1 : i64
    // CHECK: 72

    %zero = arith.constant 0 : i64
    return %zero : i64
  }
}
