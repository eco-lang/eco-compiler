// RUN: %ecoc %s -emit=jit 2>&1 | %FileCheck %s
//
// Test length-prefixed string roundtrip:
// [length: u32] [utf8_bytes]

module {
  func.func @main() -> i64 {
    // Create string "ABC"
    %str = eco.string_literal "ABC" : !eco.value

    // Get UTF-8 width
    %width = eco.bf.utf8_width %str : !eco.value -> i32
    %width64 = arith.extsi %width : i32 to i64

    // Allocate buffer: 4 (length) + width
    %four = arith.constant 4 : i32
    %total = arith.addi %four, %width : i32
    %buffer = eco.bf.alloc %total : !eco.value
    %c0 = eco.bf.cursor.init %buffer : !eco.value -> !eco.bf.cursor

    // Write length prefix
    %c1 = eco.bf.write.u32 %c0, %width64 (le) : !eco.bf.cursor

    // Write UTF-8 string
    %c2 = eco.bf.write.utf8 %c1, %str : (!eco.value) -> !eco.bf.cursor

    // Decode: read length then string
    %rc0 = eco.bf.decoder.cursor.init %buffer : !eco.value -> !eco.bf.cursor
    %read_len, %rc1 = eco.bf.read.u32 %rc0 (le) : i64, !eco.bf.cursor

    eco.dbg %read_len : i64
    // CHECK: 3

    // Read UTF-8 string
    %read_len32 = arith.trunci %read_len : i64 to i32
    %read_str, %rc2, %ok = eco.bf.read.utf8 %rc1, %read_len32 : !eco.value, !eco.bf.cursor, i1

    %ok_int = arith.extui %ok : i1 to i64
    eco.dbg %ok_int : i64
    // CHECK: 1

    // Verify string has same UTF-8 width
    %result_width = eco.bf.utf8_width %read_str : !eco.value -> i32
    %result_width64 = arith.extsi %result_width : i32 to i64
    eco.dbg %result_width64 : i64
    // CHECK: 3

    %zero = arith.constant 0 : i64
    return %zero : i64
  }
}
