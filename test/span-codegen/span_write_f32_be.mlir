// RUN: %ecoc %s -emit=jit 2>&1 | %FileCheck %s
//
// Test eco.span.write_scalar f32 with big-endian

module {
  func.func @main() -> i64 {
    // Allocate buffer
    %size = arith.constant 8 : i32
    %buffer, %cursor0 = eco.span.alloc %size : i32 -> !eco.value, !eco.span.cursor<bytes, u8>

    // Write f32 big-endian (3.14159)
    %val = arith.constant 3.14159 : f64
    %cursor1 = eco.span.write_scalar %buffer, %cursor0, %val f32 (be) : f64 -> !eco.span.cursor<bytes, u8>

    // Read back
    %read_cursor0 = eco.span.cursor %buffer : !eco.value -> !eco.span.cursor<bytes, u8>
    %read_val, %read_cursor1 = eco.span.read_scalar %buffer, %read_cursor0 f32 (be) : f64, !eco.span.cursor<bytes, u8>

    // Compare - f32 has limited precision, so round to ~5 decimal places
    // 3.14159 stored as f32 becomes approximately 3.1415901184082
    eco.dbg %read_val : f64
    // CHECK: 3.14159

    %zero = arith.constant 0 : i64
    return %zero : i64
  }
}
