// RUN: %ecoc %s -emit=jit 2>&1 | %FileCheck %s
//
// Test eco.span.read_scalar u16 with little-endian

module {
  func.func @main() -> i64 {
    // Create buffer
    %size = arith.constant 4 : i32
    %buffer, %cursor0 = eco.span.alloc bytes %size : i32 -> !eco.value, !eco.span.cursor<u8>

    // Write u16 little-endian (0xABCD = 43981)
    %val = arith.constant 43981 : i64
    %cursor1 = eco.span.write_scalar %cursor0, %val u16 (le) : i64 -> !eco.span.cursor<u8>

    // Read back
    %read_cursor0 = eco.span.cursor bytes %buffer : !eco.value -> !eco.span.cursor<u8>
    %read_val, %read_cursor1 = eco.span.read_scalar %read_cursor0 u16 (le) : i64, !eco.span.cursor<u8>

    eco.dbg %read_val : i64
    // CHECK: 43981

    %zero = arith.constant 0 : i64
    return %zero : i64
  }
}
