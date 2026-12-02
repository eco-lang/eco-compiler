// RUN: %ecoc %s -emit=jit 2>&1 | %FileCheck %s
//
// Test eco.span.write_scalar f32 with little-endian

module {
  func.func @main() -> i64 {
    // Allocate buffer
    %size = arith.constant 8 : i32
    %buffer, %cursor0 = eco.span.alloc bytes %size : i32 -> !eco.value, !eco.span.cursor<u8>

    // Write f32 little-endian (2.71828)
    %val = arith.constant 2.71828 : f64
    %cursor1 = eco.span.write_scalar %cursor0, %val f32 (le) : f64 -> !eco.span.cursor<u8>

    // Read back
    %read_cursor0 = eco.span.cursor bytes %buffer : !eco.value -> !eco.span.cursor<u8>
    %read_val, %read_cursor1 = eco.span.read_scalar %read_cursor0 f32 (le) : f64, !eco.span.cursor<u8>

    eco.dbg %read_val : f64
    // CHECK: 2.71828

    %zero = arith.constant 0 : i64
    return %zero : i64
  }
}
