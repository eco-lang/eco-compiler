// RUN: %ecoc %s -emit=jit 2>&1 | %FileCheck %s
//
// Test that BE vs LE gives different byte order

module {
  func.func @main() -> i64 {
    %val = arith.constant 0x1234 : i64  // 4660

    // Write as big-endian
    %size = arith.constant 4 : i32
    %be_buf = eco.bf.alloc %size : !eco.value
    %be_c0 = eco.bf.cursor.init %be_buf : !eco.value -> !eco.bf.cursor
    %be_c1 = eco.bf.write.u16 %be_c0, %val (be) : !eco.bf.cursor

    // Write as little-endian
    %le_buf = eco.bf.alloc %size : !eco.value
    %le_c0 = eco.bf.cursor.init %le_buf : !eco.value -> !eco.bf.cursor
    %le_c1 = eco.bf.write.u16 %le_c0, %val (le) : !eco.bf.cursor

    // Read first byte of each
    %be_rc0 = eco.bf.decoder.cursor.init %be_buf : !eco.value -> !eco.bf.cursor
    %be_b1, %be_rc1 = eco.bf.read.u8 %be_rc0 : i64, !eco.bf.cursor

    %le_rc0 = eco.bf.decoder.cursor.init %le_buf : !eco.value -> !eco.bf.cursor
    %le_b1, %le_rc1 = eco.bf.read.u8 %le_rc0 : i64, !eco.bf.cursor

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
