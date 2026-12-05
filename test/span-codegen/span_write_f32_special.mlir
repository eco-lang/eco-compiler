// RUN: %ecoc %s -emit=jit 2>&1 | %FileCheck %s
//
// Test eco.span.write_scalar f32 special values: Inf, -Inf, 0.0, -0.0

module {
  func.func @main() -> i64 {
    // Allocate buffer for 4 f32 values
    %size = arith.constant 16 : i32
    %buffer, %cursor0 = eco.span.alloc %size : i32 -> !eco.value, !eco.span.cursor<bytes, u8>

    // Write special values (little-endian)
    %inf = arith.constant 0x7FF0000000000000 : i64  // +Inf as f64 bits
    %inf_f64 = arith.bitcast %inf : i64 to f64
    %cursor1 = eco.span.write_scalar %buffer, %cursor0, %inf_f64 f32 (le) : f64 -> !eco.span.cursor<bytes, u8>

    %neg_inf = arith.constant 0xFFF0000000000000 : i64  // -Inf as f64 bits
    %neg_inf_f64 = arith.bitcast %neg_inf : i64 to f64
    %cursor2 = eco.span.write_scalar %buffer, %cursor1, %neg_inf_f64 f32 (le) : f64 -> !eco.span.cursor<bytes, u8>

    %zero_f = arith.constant 0.0 : f64
    %cursor3 = eco.span.write_scalar %buffer, %cursor2, %zero_f f32 (le) : f64 -> !eco.span.cursor<bytes, u8>

    %neg_zero = arith.constant -0.0 : f64
    %cursor4 = eco.span.write_scalar %buffer, %cursor3, %neg_zero f32 (le) : f64 -> !eco.span.cursor<bytes, u8>

    // Read back
    %read_cursor0 = eco.span.cursor %buffer : !eco.value -> !eco.span.cursor<bytes, u8>
    %r0, %read_cursor1 = eco.span.read_scalar %buffer, %read_cursor0 f32 (le) : f64, !eco.span.cursor<bytes, u8>
    %r1, %read_cursor2 = eco.span.read_scalar %buffer, %read_cursor1 f32 (le) : f64, !eco.span.cursor<bytes, u8>
    %r2, %read_cursor3 = eco.span.read_scalar %buffer, %read_cursor2 f32 (le) : f64, !eco.span.cursor<bytes, u8>
    %r3, %read_cursor4 = eco.span.read_scalar %buffer, %read_cursor3 f32 (le) : f64, !eco.span.cursor<bytes, u8>

    eco.dbg %r0 : f64
    // CHECK: Infinity
    eco.dbg %r1 : f64
    // CHECK: -Infinity
    eco.dbg %r2 : f64
    // CHECK: 0
    eco.dbg %r3 : f64
    // CHECK: 0

    %zero = arith.constant 0 : i64
    return %zero : i64
  }
}
