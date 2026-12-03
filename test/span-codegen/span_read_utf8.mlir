// RUN: %ecoc %s -emit=jit 2>&1 | %FileCheck %s
//
// Test eco.string.utf8_decode - read UTF-8 encoded string

module {
  func.func @main() -> i64 {
    // Create buffer with ASCII UTF-8 bytes "Hi"
    %size = arith.constant 8 : i32
    %buffer, %cursor0 = eco.span.alloc %size : i32 -> !eco.value, !eco.span.cursor<bytes, u8>

    // Write "Hi" as UTF-8 bytes (ASCII)
    %h = arith.constant 72 : i64   // 'H'
    %cursor1 = eco.span.write %buffer, %cursor0, %h : i64, !eco.span.cursor<bytes, u8>
    %i = arith.constant 105 : i64  // 'i'
    %cursor2 = eco.span.write %buffer, %cursor1, %i : i64, !eco.span.cursor<bytes, u8>

    // Read 2 bytes as UTF-8
    %read_cursor0 = eco.span.cursor %buffer : !eco.value -> !eco.span.cursor<bytes, u8>
    %len = arith.constant 2 : i32
    %string, %read_cursor1, %ok = eco.string.utf8_decode %read_cursor0, %len : !eco.value, !eco.span.cursor<bytes, u8>, i1

    // Verify ok flag
    %ok_int = arith.extui %ok : i1 to i64
    eco.dbg %ok_int : i64
    // CHECK: 1

    // Check string UTF-8 width
    %width = eco.string.utf8_width %string : !eco.value -> i32
    %width64 = arith.extsi %width : i32 to i64
    eco.dbg %width64 : i64
    // CHECK: 2

    %zero = arith.constant 0 : i64
    return %zero : i64
  }
}
