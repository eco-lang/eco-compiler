// RUN: %ecoc %s -emit=jit 2>&1 | %FileCheck %s
//
// Test length-prefixed string roundtrip:
// [length: u32] [utf8_bytes]

module {
  func.func @main() -> i64 {
    // Create string "ABC"
    %str = eco.string_literal "ABC" : !eco.value

    // Get UTF-8 width
    %width = eco.string.utf8_width %str : !eco.value -> i32
    %width64 = arith.extsi %width : i32 to i64

    // Allocate buffer: 4 (length) + width
    %four = arith.constant 4 : i32
    %total = arith.addi %four, %width : i32
    %buffer, %c0 = eco.span.alloc %total : i32 -> !eco.value, !eco.span.cursor<bytes, u8>

    // Write length prefix
    %c1 = eco.span.write_scalar %buffer, %c0, %width64 u32 (le) : i64 -> !eco.span.cursor<bytes, u8>

    // Write UTF-8 string
    %c2 = eco.string.utf8_encode %c1, %str : (!eco.value) -> !eco.span.cursor<bytes, u8>

    // Decode: read length then string
    %rc0 = eco.span.cursor %buffer : !eco.value -> !eco.span.cursor<bytes, u8>
    %read_len, %rc1 = eco.span.read_scalar %buffer, %rc0 u32 (le) : i64, !eco.span.cursor<bytes, u8>

    eco.dbg %read_len : i64
    // CHECK: 3

    // Read UTF-8 string
    %read_len32 = arith.trunci %read_len : i64 to i32
    %read_str, %rc2, %ok = eco.string.utf8_decode %rc1, %read_len32 : !eco.value, !eco.span.cursor<bytes, u8>, i1

    %ok_int = arith.extui %ok : i1 to i64
    eco.dbg %ok_int : i64
    // CHECK: 1

    // Verify string has same UTF-8 width
    %result_width = eco.string.utf8_width %read_str : !eco.value -> i32
    %result_width64 = arith.extsi %result_width : i32 to i64
    eco.dbg %result_width64 : i64
    // CHECK: 3

    %zero = arith.constant 0 : i64
    return %zero : i64
  }
}
