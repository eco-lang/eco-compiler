// RUN: %ecoc %s -emit=jit 2>&1 | %FileCheck %s
//
// Test eco.string.utf8_encode - write string as UTF-8 bytes

module {
  func.func @main() -> i64 {
    // Create a string "Hi"
    %str = eco.string_literal "Hi" : !eco.value

    // Get UTF-8 width (should be 2 for "Hi")
    %width = eco.string.utf8_width %str : !eco.value -> i32
    %width64 = arith.extsi %width : i32 to i64
    eco.dbg %width64 : i64
    // CHECK: 2

    // Allocate buffer for UTF-8 output
    %size = arith.constant 16 : i32
    %buffer, %cursor0 = eco.span.alloc %size : i32 -> !eco.value, !eco.span.cursor<bytes, u8>

    // Write "Hi" as UTF-8
    %cursor1 = eco.string.utf8_encode %cursor0, %str : (!eco.value) -> !eco.span.cursor<bytes, u8>

    // Read back first byte ('H' = 72)
    %read_cursor0 = eco.span.cursor %buffer : !eco.value -> !eco.span.cursor<bytes, u8>
    %byte1, %read_cursor1 = eco.span.read %buffer, %read_cursor0 : i64, !eco.span.cursor<bytes, u8>
    eco.dbg %byte1 : i64
    // CHECK: 72

    // Read back second byte ('i' = 105)
    %byte2, %read_cursor2 = eco.span.read %buffer, %read_cursor1 : i64, !eco.span.cursor<bytes, u8>
    eco.dbg %byte2 : i64
    // CHECK: 105

    %zero = arith.constant 0 : i64
    return %zero : i64
  }
}
