// RUN: %ecoc %s -emit=jit 2>&1 | %FileCheck %s
//
// Test reading multiple values sequentially with cursor threading

module {
  func.func @main() -> i64 {
    // Create buffer with various types
    %size = arith.constant 20 : i32
    %buffer, %cursor0 = eco.span.alloc %size : i32 -> !eco.value, !eco.span.cursor<bytes, u8>

    // Write: u8, i16, u32, f64
    %v_u8 = arith.constant 99 : i64
    %cursor1 = eco.span.write %buffer, %cursor0, %v_u8 : i64, !eco.span.cursor<bytes, u8>

    %v_i16 = arith.constant 30000 : i64
    %cursor2 = eco.span.write_scalar %buffer, %cursor1, %v_i16 u16 (le) : i64 -> !eco.span.cursor<bytes, u8>

    %v_u32 = arith.constant 1000000 : i64
    %cursor3 = eco.span.write_scalar %buffer, %cursor2, %v_u32 u32 (le) : i64 -> !eco.span.cursor<bytes, u8>

    %v_f64 = arith.constant 2.5 : f64
    %cursor4 = eco.span.write_scalar %buffer, %cursor3, %v_f64 f64 (le) : f64 -> !eco.span.cursor<bytes, u8>

    // Read back sequence
    %read_cursor0 = eco.span.cursor %buffer : !eco.value -> !eco.span.cursor<bytes, u8>
    %r_u8, %read_cursor1 = eco.span.read %buffer, %read_cursor0 : i64, !eco.span.cursor<bytes, u8>
    %r_i16, %read_cursor2 = eco.span.read_scalar %buffer, %read_cursor1 i16 (le) : i64, !eco.span.cursor<bytes, u8>
    %r_u32, %read_cursor3 = eco.span.read_scalar %buffer, %read_cursor2 u32 (le) : i64, !eco.span.cursor<bytes, u8>
    %r_f64, %read_cursor4 = eco.span.read_scalar %buffer, %read_cursor3 f64 (le) : f64, !eco.span.cursor<bytes, u8>

    eco.dbg %r_u8 : i64
    // CHECK: 99
    eco.dbg %r_i16 : i64
    // CHECK: 30000
    eco.dbg %r_u32 : i64
    // CHECK: 1000000
    eco.dbg %r_f64 : f64
    // CHECK: 2.5

    %zero = arith.constant 0 : i64
    return %zero : i64
  }
}
