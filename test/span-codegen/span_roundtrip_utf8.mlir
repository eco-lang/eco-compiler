// RUN: %ecoc %s -emit=jit 2>&1 | %FileCheck %s
//
// Test roundtrip: write UTF-8 string, read back

module {
  func.func @main() -> i64 {
    // Create string "Hi"
    %str = eco.string_literal "Hi" : !eco.value

    // Get UTF-8 width
    %width = eco.string.utf8_width %str : !eco.value -> i32
    %width64 = arith.extsi %width : i32 to i64
    eco.dbg %width64 : i64
    // CHECK: 2

    // Allocate buffer and write
    %size = arith.constant 8 : i32
    %buffer, %cursor0 = eco.span.alloc %size : i32 -> !eco.value, !eco.span.cursor<bytes, u8>
    %cursor1 = eco.string.utf8_encode %cursor0, %str : (!eco.value) -> !eco.span.cursor<bytes, u8>

    // Read back as UTF-8
    %read_cursor0 = eco.span.cursor %buffer : !eco.value -> !eco.span.cursor<bytes, u8>
    %result_str, %read_cursor1, %ok = eco.string.utf8_decode %read_cursor0, %width : !eco.value, !eco.span.cursor<bytes, u8>, i1

    // Verify ok
    %ok_int = arith.extui %ok : i1 to i64
    eco.dbg %ok_int : i64
    // CHECK: 1

    // Verify result has same UTF-8 width
    %result_width = eco.string.utf8_width %result_str : !eco.value -> i32
    %result_width64 = arith.extsi %result_width : i32 to i64
    eco.dbg %result_width64 : i64
    // CHECK: 2

    %zero = arith.constant 0 : i64
    return %zero : i64
  }
}
