// RUN: %ecoc %s -emit=jit 2>&1 | %FileCheck %s
//
// Test f64 BE vs LE byte order

module {
  func.func @main() -> i64 {
    // 1.0 as f64 = 0x3FF0000000000000
    %val = arith.constant 1.0 : f64

    // Write as big-endian
    %size = arith.constant 16 : i32
    %be_buf, %be_c0 = eco.span.alloc %size : i32 -> !eco.value, !eco.span.cursor<bytes, u8>
    %be_c1 = eco.span.write_scalar %be_buf, %be_c0, %val f64 (be) : f64 -> !eco.span.cursor<bytes, u8>

    // Write as little-endian
    %le_buf, %le_c0 = eco.span.alloc %size : i32 -> !eco.value, !eco.span.cursor<bytes, u8>
    %le_c1 = eco.span.write_scalar %le_buf, %le_c0, %val f64 (le) : f64 -> !eco.span.cursor<bytes, u8>

    // Read first byte of each
    %be_rc0 = eco.span.cursor %be_buf : !eco.value -> !eco.span.cursor<bytes, u8>
    %be_b1, %be_rc1 = eco.span.read %be_buf, %be_rc0 : i64, !eco.span.cursor<bytes, u8>

    %le_rc0 = eco.span.cursor %le_buf : !eco.value -> !eco.span.cursor<bytes, u8>
    %le_b1, %le_rc1 = eco.span.read %le_buf, %le_rc0 : i64, !eco.span.cursor<bytes, u8>

    // BE: first byte is 0x3F (63)
    eco.dbg %be_b1 : i64
    // CHECK: 63

    // LE: first byte is 0x00 (0)
    eco.dbg %le_b1 : i64
    // CHECK: 0

    %zero = arith.constant 0 : i64
    return %zero : i64
  }
}
