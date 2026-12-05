// RUN: %ecoc %s -emit=jit 2>&1 | %FileCheck %s
//
// Test eco.string.utf8_encode with ASCII-only string

module {
  func.func @main() -> i64 {
    // Test UTF-8 width computation for ASCII
    // ASCII characters are 1 byte each in UTF-8
    %str = eco.string_literal "Hello" : !eco.value
    %width = eco.string.utf8_width %str : !eco.value -> i32
    %width64 = arith.extsi %width : i32 to i64
    eco.dbg %width64 : i64
    // CHECK: 5

    // Allocate buffer and write
    %size = arith.constant 16 : i32
    %buffer, %cursor0 = eco.span.alloc %size : i32 -> !eco.value, !eco.span.cursor<bytes, u8>

    %cursor1 = eco.string.utf8_encode %cursor0, %str : (!eco.value) -> !eco.span.cursor<bytes, u8>

    // Read back first byte ('H' = 72)
    %read_cursor0 = eco.span.cursor %buffer : !eco.value -> !eco.span.cursor<bytes, u8>
    %r1, %read_cursor1 = eco.span.read %buffer, %read_cursor0 : i64, !eco.span.cursor<bytes, u8>
    eco.dbg %r1 : i64
    // CHECK: 72

    %zero = arith.constant 0 : i64
    return %zero : i64
  }
}
