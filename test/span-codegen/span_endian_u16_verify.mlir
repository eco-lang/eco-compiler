// RUN: %ecoc %s -emit=jit 2>&1 | %FileCheck %s
//
// Test that BE vs LE gives different byte order

module {
  func.func @main() -> i64 {
    %val = arith.constant 0x1234 : i64  // 4660

    // Write as big-endian
    %size = arith.constant 4 : i32
    %be_buf, %be_c0 = eco.span.alloc %size : i32 -> !eco.value, !eco.span.cursor<bytes, u8>
    %be_c1 = eco.span.write_scalar %be_buf, %be_c0, %val u16 (be) : i64 -> !eco.span.cursor<bytes, u8>

    // Write as little-endian
    %le_buf, %le_c0 = eco.span.alloc %size : i32 -> !eco.value, !eco.span.cursor<bytes, u8>
    %le_c1 = eco.span.write_scalar %le_buf, %le_c0, %val u16 (le) : i64 -> !eco.span.cursor<bytes, u8>

    // Read first byte of each
    %be_rc0 = eco.span.cursor %be_buf : !eco.value -> !eco.span.cursor<bytes, u8>
    %be_b1, %be_rc1 = eco.span.read %be_buf, %be_rc0 : i64, !eco.span.cursor<bytes, u8>

    %le_rc0 = eco.span.cursor %le_buf : !eco.value -> !eco.span.cursor<bytes, u8>
    %le_b1, %le_rc1 = eco.span.read %le_buf, %le_rc0 : i64, !eco.span.cursor<bytes, u8>

    // BE: first byte is 0x12 (18)
    eco.dbg %be_b1 : i64
    // CHECK: 18

    // LE: first byte is 0x34 (52)
    eco.dbg %le_b1 : i64
    // CHECK: 52

    %zero = arith.constant 0 : i64
    return %zero : i64
  }
}
