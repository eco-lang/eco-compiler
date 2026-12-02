// RUN: %ecoc %s -emit=jit 2>&1 | %FileCheck %s
//
// Test eco.bf.read.utf8 - read UTF-8 encoded string

module {
  func.func @main() -> i64 {
    // Create buffer with ASCII UTF-8 bytes "Hi"
    %size = arith.constant 8 : i32
    %buffer = eco.bf.alloc %size : !eco.value
    %cursor0 = eco.bf.cursor.init %buffer : !eco.value -> !eco.bf.cursor

    // Write "Hi" as UTF-8 bytes (ASCII)
    %h = arith.constant 72 : i64   // 'H'
    %cursor1 = eco.bf.write.u8 %cursor0, %h : !eco.bf.cursor
    %i = arith.constant 105 : i64  // 'i'
    %cursor2 = eco.bf.write.u8 %cursor1, %i : !eco.bf.cursor

    // Read 2 bytes as UTF-8
    %read_cursor0 = eco.bf.decoder.cursor.init %buffer : !eco.value -> !eco.bf.cursor
    %len = arith.constant 2 : i32
    %string, %read_cursor1, %ok = eco.bf.read.utf8 %read_cursor0, %len : !eco.value, !eco.bf.cursor, i1

    // Verify ok flag
    %ok_int = arith.extui %ok : i1 to i64
    eco.dbg %ok_int : i64
    // CHECK: 1

    // Check string UTF-8 width
    %width = eco.bf.utf8_width %string : !eco.value -> i32
    %width64 = arith.extsi %width : i32 to i64
    eco.dbg %width64 : i64
    // CHECK: 2

    %zero = arith.constant 0 : i64
    return %zero : i64
  }
}
