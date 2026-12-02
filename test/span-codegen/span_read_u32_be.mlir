// RUN: %ecoc %s -emit=jit 2>&1 | %FileCheck %s
//
// Test eco.span.read_scalar u32 with big-endian

module {
  func.func @main() -> i64 {
    // Create buffer
    %size = arith.constant 8 : i32
    %buffer, %cursor0 = eco.span.alloc bytes %size : i32 -> !eco.value, !eco.span.cursor<u8>

    // Write u32 big-endian (0xDEADBEEF = 3735928559)
    %val = arith.constant 3735928559 : i64
    %cursor1 = eco.span.write_scalar %cursor0, %val u32 (be) : i64 -> !eco.span.cursor<u8>

    // Read back
    %read_cursor0 = eco.span.cursor bytes %buffer : !eco.value -> !eco.span.cursor<u8>
    %read_val, %read_cursor1 = eco.span.read_scalar %read_cursor0 u32 (be) : i64, !eco.span.cursor<u8>

    eco.dbg %read_val : i64
    // CHECK: 3735928559

    %zero = arith.constant 0 : i64
    return %zero : i64
  }
}
