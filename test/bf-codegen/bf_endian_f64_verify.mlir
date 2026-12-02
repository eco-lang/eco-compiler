// RUN: %ecoc %s -emit=jit 2>&1 | %FileCheck %s
//
// Test f64 BE vs LE byte order

module {
  func.func @main() -> i64 {
    // 1.0 as f64 = 0x3FF0000000000000
    %val = arith.constant 1.0 : f64

    // Write as big-endian
    %size = arith.constant 16 : i32
    %be_buf = eco.bf.alloc %size : !eco.value
    %be_c0 = eco.bf.cursor.init %be_buf : !eco.value -> !eco.bf.cursor
    %be_c1 = eco.bf.write.f64 %be_c0, %val (be) : !eco.bf.cursor

    // Write as little-endian
    %le_buf = eco.bf.alloc %size : !eco.value
    %le_c0 = eco.bf.cursor.init %le_buf : !eco.value -> !eco.bf.cursor
    %le_c1 = eco.bf.write.f64 %le_c0, %val (le) : !eco.bf.cursor

    // Read first byte of each
    %be_rc0 = eco.bf.decoder.cursor.init %be_buf : !eco.value -> !eco.bf.cursor
    %be_b1, %be_rc1 = eco.bf.read.u8 %be_rc0 : i64, !eco.bf.cursor

    %le_rc0 = eco.bf.decoder.cursor.init %le_buf : !eco.value -> !eco.bf.cursor
    %le_b1, %le_rc1 = eco.bf.read.u8 %le_rc0 : i64, !eco.bf.cursor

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
