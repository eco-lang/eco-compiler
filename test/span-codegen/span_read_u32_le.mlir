// RUN: %ecoc %s -emit=jit 2>&1 | %FileCheck %s
//
// Test eco.span.read_scalar u32 with little-endian

module {
  func.func @main() -> i64 {
    // Create buffer
    %size = arith.constant 8 : i32
    %buffer, %cursor0 = eco.span.alloc %size : i32 -> !eco.value, !eco.span.cursor<bytes, u8>

    // Write u32 little-endian (0xCAFEBABE = 3405691582)
    %val = arith.constant 3405691582 : i64
    %cursor1 = eco.span.write_scalar %buffer, %cursor0, %val u32 (le) : i64 -> !eco.span.cursor<bytes, u8>

    // Read back
    %read_cursor0 = eco.span.cursor %buffer : !eco.value -> !eco.span.cursor<bytes, u8>
    %read_val, %read_cursor1 = eco.span.read_scalar %buffer, %read_cursor0 u32 (le) : i64, !eco.span.cursor<bytes, u8>

    eco.dbg %read_val : i64
    // CHECK: 3405691582

    %zero = arith.constant 0 : i64
    return %zero : i64
  }
}
