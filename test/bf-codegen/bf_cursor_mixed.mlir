// RUN: %ecoc %s -emit=jit 2>&1 | %FileCheck %s
//
// Test interleaved cursor operations with different sizes

module {
  func.func @main() -> i64 {
    // Create buffer for mixed types
    %size = arith.constant 32 : i32
    %buffer = eco.bf.alloc %size : !eco.value
    %c0 = eco.bf.cursor.init %buffer : !eco.value -> !eco.bf.cursor

    // Write: u8, u32, u8, u16, f64
    %v_u8_1 = arith.constant 0xAA : i64
    %c1 = eco.bf.write.u8 %c0, %v_u8_1 : !eco.bf.cursor

    %v_u32 = arith.constant 0x12345678 : i64
    %c2 = eco.bf.write.u32 %c1, %v_u32 (le) : !eco.bf.cursor

    %v_u8_2 = arith.constant 0xBB : i64
    %c3 = eco.bf.write.u8 %c2, %v_u8_2 : !eco.bf.cursor

    %v_u16 = arith.constant 0xCCDD : i64
    %c4 = eco.bf.write.u16 %c3, %v_u16 (be) : !eco.bf.cursor

    %v_f64 = arith.constant 3.14 : f64
    %c5 = eco.bf.write.f64 %c4, %v_f64 (le) : !eco.bf.cursor

    // Read back with correct threading
    %rc0 = eco.bf.decoder.cursor.init %buffer : !eco.value -> !eco.bf.cursor
    %r_u8_1, %rc1 = eco.bf.read.u8 %rc0 : i64, !eco.bf.cursor
    %r_u32, %rc2 = eco.bf.read.u32 %rc1 (le) : i64, !eco.bf.cursor
    %r_u8_2, %rc3 = eco.bf.read.u8 %rc2 : i64, !eco.bf.cursor
    %r_u16, %rc4 = eco.bf.read.u16 %rc3 (be) : i64, !eco.bf.cursor
    %r_f64, %rc5 = eco.bf.read.f64 %rc4 (le) : f64, !eco.bf.cursor

    eco.dbg %r_u8_1 : i64
    // CHECK: 170
    eco.dbg %r_u32 : i64
    // CHECK: 305419896
    eco.dbg %r_u8_2 : i64
    // CHECK: 187
    eco.dbg %r_u16 : i64
    // CHECK: 52445
    eco.dbg %r_f64 : f64
    // CHECK: 3.14

    %zero = arith.constant 0 : i64
    return %zero : i64
  }
}
