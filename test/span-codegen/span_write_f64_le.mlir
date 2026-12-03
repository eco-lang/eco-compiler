// RUN: %ecoc %s -emit=jit 2>&1 | %FileCheck %s
//
// Test eco.span.write_scalar f64 with little-endian

module {
  func.func @main() -> i64 {
    // Allocate buffer
    %size = arith.constant 16 : i32
    %buffer, %cursor0 = eco.span.alloc %size : i32 -> !eco.value, !eco.span.cursor<bytes, u8>

    // Write f64 little-endian (2.718281828459045)
    %val = arith.constant 2.718281828459045 : f64
    %cursor1 = eco.span.write_scalar %buffer, %cursor0, %val f64 (le) : f64 -> !eco.span.cursor<bytes, u8>

    // Read back
    %read_cursor0 = eco.span.cursor %buffer : !eco.value -> !eco.span.cursor<bytes, u8>
    %read_val, %read_cursor1 = eco.span.read_scalar %buffer, %read_cursor0 f64 (le) : f64, !eco.span.cursor<bytes, u8>

    eco.dbg %read_val : f64
    // CHECK: 2.71828

    %zero = arith.constant 0 : i64
    return %zero : i64
  }
}
