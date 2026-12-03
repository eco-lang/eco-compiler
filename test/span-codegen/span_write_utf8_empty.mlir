// RUN: %ecoc %s -emit=jit 2>&1 | %FileCheck %s
//
// Test eco.string.utf8_encode with empty string

module {
  func.func @main() -> i64 {
    // Empty string should have 0 UTF-8 width
    %str = eco.string_literal "" : !eco.value
    %width = eco.string.utf8_width %str : !eco.value -> i32
    %width64 = arith.extsi %width : i32 to i64
    eco.dbg %width64 : i64
    // CHECK: 0

    // Allocate buffer and write empty string
    %size = arith.constant 8 : i32
    %buffer, %cursor0 = eco.span.alloc %size : i32 -> !eco.value, !eco.span.cursor<bytes, u8>

    // Write marker before
    %marker1 = arith.constant 0xAA : i64
    %cursor1 = eco.span.write %buffer, %cursor0, %marker1 : i64, !eco.span.cursor<bytes, u8>

    // Write empty string (should not advance cursor)
    %cursor2 = eco.string.utf8_encode %cursor1, %str : (!eco.value) -> !eco.span.cursor<bytes, u8>

    // Write marker after
    %marker2 = arith.constant 0xBB : i64
    %cursor3 = eco.span.write %buffer, %cursor2, %marker2 : i64, !eco.span.cursor<bytes, u8>

    // Read back - markers should be adjacent
    %read_cursor0 = eco.span.cursor %buffer : !eco.value -> !eco.span.cursor<bytes, u8>
    %r1, %read_cursor1 = eco.span.read %buffer, %read_cursor0 : i64, !eco.span.cursor<bytes, u8>
    %r2, %read_cursor2 = eco.span.read %buffer, %read_cursor1 : i64, !eco.span.cursor<bytes, u8>

    eco.dbg %r1 : i64
    // CHECK: 170
    eco.dbg %r2 : i64
    // CHECK: 187

    %zero = arith.constant 0 : i64
    return %zero : i64
  }
}
