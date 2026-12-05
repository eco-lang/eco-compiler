// RUN: %ecoc %s -emit=jit 2>&1 | %FileCheck %s
//
// Test eco.string.utf8_decode with multi-byte UTF-8 characters

module {
  func.func @main() -> i64 {
    // Create buffer with "é" encoded as UTF-8 (0xC3 0xA9)
    %size = arith.constant 8 : i32
    %buffer, %cursor0 = eco.span.alloc %size : i32 -> !eco.value, !eco.span.cursor<bytes, u8>

    // Write UTF-8 encoding of "é"
    %b1 = arith.constant 195 : i64  // 0xC3
    %cursor1 = eco.span.write %buffer, %cursor0, %b1 : i64, !eco.span.cursor<bytes, u8>
    %b2 = arith.constant 169 : i64  // 0xA9
    %cursor2 = eco.span.write %buffer, %cursor1, %b2 : i64, !eco.span.cursor<bytes, u8>

    // Read 2 bytes as UTF-8
    %read_cursor0 = eco.span.cursor %buffer : !eco.value -> !eco.span.cursor<bytes, u8>
    %len = arith.constant 2 : i32
    %string, %read_cursor1, %ok = eco.string.utf8_decode %read_cursor0, %len : !eco.value, !eco.span.cursor<bytes, u8>, i1

    // Verify ok flag (valid UTF-8)
    %ok_int = arith.extui %ok : i1 to i64
    eco.dbg %ok_int : i64
    // CHECK: 1

    // The string "é" should have UTF-8 width of 2
    %width = eco.string.utf8_width %string : !eco.value -> i32
    %width64 = arith.extsi %width : i32 to i64
    eco.dbg %width64 : i64
    // CHECK: 2

    %zero = arith.constant 0 : i64
    return %zero : i64
  }
}
