// RUN: %ecoc %s -emit=jit 2>&1 | %FileCheck %s
//
// Test eco.span.read - read single unsigned 8-bit value

module {
  func.func @main() -> i64 {
    // Create buffer with known value
    %size = arith.constant 4 : i32
    %buffer, %cursor0 = eco.span.alloc bytes %size : i32 -> !eco.value, !eco.span.cursor<u8>

    %val = arith.constant 200 : i64
    %cursor1 = eco.span.write %cursor0, %val : !eco.span.cursor<u8>

    // Read back
    %read_cursor0 = eco.span.cursor bytes %buffer : !eco.value -> !eco.span.cursor<u8>
    %read_val, %read_cursor1 = eco.span.read %read_cursor0 : i64, !eco.span.cursor<u8>

    eco.dbg %read_val : i64
    // CHECK: 200

    %zero = arith.constant 0 : i64
    return %zero : i64
  }
}
