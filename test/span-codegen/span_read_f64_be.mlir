// RUN: %ecoc %s -emit=jit 2>&1 | %FileCheck %s
//
// Test eco.span.read_scalar f64 with big-endian

module {
  func.func @main() -> i64 {
    // Create buffer
    %size = arith.constant 16 : i32
    %buffer, %cursor0 = eco.span.alloc %size : i32 -> !eco.value, !eco.span.cursor<bytes, u8>

    // Write f64 big-endian (1.7976931348623157e+308 - close to max f64)
    %val = arith.constant 1.23456789012345678 : f64
    %cursor1 = eco.span.write_scalar %buffer, %cursor0, %val f64 (be) : f64 -> !eco.span.cursor<bytes, u8>

    // Read back
    %read_cursor0 = eco.span.cursor %buffer : !eco.value -> !eco.span.cursor<bytes, u8>
    %read_val, %read_cursor1 = eco.span.read_scalar %buffer, %read_cursor0 f64 (be) : f64, !eco.span.cursor<bytes, u8>

    eco.dbg %read_val : f64
    // CHECK: 1.2345678901234567

    %zero = arith.constant 0 : i64
    return %zero : i64
  }
}
