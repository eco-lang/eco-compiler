// RUN: %ecoc %s -emit=jit 2>&1 | %FileCheck %s
//
// Test eco.span.extract with zero length

module {
  func.func @main() -> i64 {
    // Create buffer
    %size = arith.constant 8 : i32
    %buffer, %cursor0 = eco.span.alloc bytes %size : i32 -> !eco.value, !eco.span.cursor<u8>

    // Write some data
    %v = arith.constant 0xFF : i64
    %cursor1 = eco.span.write %cursor0, %v : !eco.span.cursor<u8>

    // Read 0 bytes
    %read_cursor0 = eco.span.cursor bytes %buffer : !eco.value -> !eco.span.cursor<u8>
    %len = arith.constant 0 : i32
    %bytes, %read_cursor1 = eco.span.extract bytes %read_cursor0, %len : !eco.value, !eco.span.cursor<u8>

    // Empty bytes should have width 0
    %width = eco.span.length bytes %bytes : !eco.value -> i32
    %width64 = arith.extsi %width : i32 to i64
    eco.dbg %width64 : i64
    // CHECK: 0

    %zero = arith.constant 0 : i64
    return %zero : i64
  }
}
