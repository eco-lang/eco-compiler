// RUN: %ecoc %s -emit=jit 2>&1 | %FileCheck %s
//
// Test eco.string.utf8_encode with multi-byte UTF-8 characters

module {
  func.func @main() -> i64 {
    // Test with string containing multi-byte characters
    // "é" (U+00E9) encodes as 2 bytes: 0xC3 0xA9
    // "日" (U+65E5) encodes as 3 bytes: 0xE6 0x97 0xA5
    %str = eco.string_literal "\C3\A9" : !eco.value
    %width = eco.string.utf8_width %str : !eco.value -> i32
    %width64 = arith.extsi %width : i32 to i64
    eco.dbg %width64 : i64
    // CHECK: 2

    // Allocate buffer and write
    %size = arith.constant 8 : i32
    %buffer, %cursor0 = eco.span.alloc %size : i32 -> !eco.value, !eco.span.cursor<bytes, u8>

    %cursor1 = eco.string.utf8_encode %cursor0, %str : (!eco.value) -> !eco.span.cursor<bytes, u8>

    // Read back first byte (0xC3 = 195)
    %read_cursor0 = eco.span.cursor %buffer : !eco.value -> !eco.span.cursor<bytes, u8>
    %r1, %read_cursor1 = eco.span.read %buffer, %read_cursor0 : i64, !eco.span.cursor<bytes, u8>
    eco.dbg %r1 : i64
    // CHECK: 195

    // Read second byte (0xA9 = 169)
    %r2, %read_cursor2 = eco.span.read %buffer, %read_cursor1 : i64, !eco.span.cursor<bytes, u8>
    eco.dbg %r2 : i64
    // CHECK: 169

    %zero = arith.constant 0 : i64
    return %zero : i64
  }
}
