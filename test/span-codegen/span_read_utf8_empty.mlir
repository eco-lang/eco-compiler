// RUN: %ecoc %s -emit=jit 2>&1 | %FileCheck %s
//
// Test eco.string.utf8_decode with zero length (empty string)

module {
  func.func @main() -> i64 {
    // Create buffer
    %size = arith.constant 8 : i32
    %buffer, %unused = eco.span.alloc %size : i32 -> !eco.value, !eco.span.cursor<bytes, u8>

    // Read 0 bytes as UTF-8
    %read_cursor0 = eco.span.cursor %buffer : !eco.value -> !eco.span.cursor<bytes, u8>
    %len = arith.constant 0 : i32
    %string, %read_cursor1, %ok = eco.string.utf8_decode %read_cursor0, %len : !eco.value, !eco.span.cursor<bytes, u8>, i1

    // Verify ok flag
    %ok_int = arith.extui %ok : i1 to i64
    eco.dbg %ok_int : i64
    // CHECK: 1

    // Empty string should have UTF-8 width of 0
    %width = eco.string.utf8_width %string : !eco.value -> i32
    %width64 = arith.extsi %width : i32 to i64
    eco.dbg %width64 : i64
    // CHECK: 0

    %zero = arith.constant 0 : i64
    return %zero : i64
  }
}
