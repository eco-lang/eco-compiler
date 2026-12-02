// RUN: %ecoc %s -emit=jit 2>&1 | %FileCheck %s
//
// Test eco.bf.write.utf8 with empty string

module {
  func.func @main() -> i64 {
    // Empty string should have 0 UTF-8 width
    %str = eco.string_literal "" : !eco.value
    %width = eco.bf.utf8_width %str : !eco.value -> i32
    %width64 = arith.extsi %width : i32 to i64
    eco.dbg %width64 : i64
    // CHECK: 0

    // Allocate buffer and write empty string
    %size = arith.constant 8 : i32
    %buffer = eco.bf.alloc %size : !eco.value
    %cursor0 = eco.bf.cursor.init %buffer : !eco.value -> !eco.bf.cursor

    // Write marker before
    %marker1 = arith.constant 0xAA : i64
    %cursor1 = eco.bf.write.u8 %cursor0, %marker1 : !eco.bf.cursor

    // Write empty string (should not advance cursor)
    %cursor2 = eco.bf.write.utf8 %cursor1, %str : (!eco.value) -> !eco.bf.cursor

    // Write marker after
    %marker2 = arith.constant 0xBB : i64
    %cursor3 = eco.bf.write.u8 %cursor2, %marker2 : !eco.bf.cursor

    // Read back - markers should be adjacent
    %read_cursor0 = eco.bf.decoder.cursor.init %buffer : !eco.value -> !eco.bf.cursor
    %r1, %read_cursor1 = eco.bf.read.u8 %read_cursor0 : i64, !eco.bf.cursor
    %r2, %read_cursor2 = eco.bf.read.u8 %read_cursor1 : i64, !eco.bf.cursor

    eco.dbg %r1 : i64
    // CHECK: 170
    eco.dbg %r2 : i64
    // CHECK: 187

    %zero = arith.constant 0 : i64
    return %zero : i64
  }
}
