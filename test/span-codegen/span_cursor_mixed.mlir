// RUN: %ecoc %s -emit=jit 2>&1 | %FileCheck %s
//
// Test interleaved cursor operations with different sizes

module {
  func.func @main() -> i64 {
    // Create buffer for mixed types
    %size = arith.constant 32 : i32
    %buffer, %c0 = eco.span.alloc %size : i32 -> !eco.value, !eco.span.cursor<bytes, u8>

    // Write: u8, u32, u8, u16, f64
    %v_u8_1 = arith.constant 0xAA : i64
    %c1 = eco.span.write %buffer, %c0, %v_u8_1 : i64, !eco.span.cursor<bytes, u8>

    %v_u32 = arith.constant 0x12345678 : i64
    %c2 = eco.span.write_scalar %buffer, %c1, %v_u32 u32 (le) : i64 -> !eco.span.cursor<bytes, u8>

    %v_u8_2 = arith.constant 0xBB : i64
    %c3 = eco.span.write %buffer, %c2, %v_u8_2 : i64, !eco.span.cursor<bytes, u8>

    %v_u16 = arith.constant 0xCCDD : i64
    %c4 = eco.span.write_scalar %buffer, %c3, %v_u16 u16 (be) : i64 -> !eco.span.cursor<bytes, u8>

    %v_f64 = arith.constant 3.14 : f64
    %c5 = eco.span.write_scalar %buffer, %c4, %v_f64 f64 (le) : f64 -> !eco.span.cursor<bytes, u8>

    // Read back with correct threading
    %rc0 = eco.span.cursor %buffer : !eco.value -> !eco.span.cursor<bytes, u8>
    %r_u8_1, %rc1 = eco.span.read %buffer, %rc0 : i64, !eco.span.cursor<bytes, u8>
    %r_u32, %rc2 = eco.span.read_scalar %buffer, %rc1 u32 (le) : i64, !eco.span.cursor<bytes, u8>
    %r_u8_2, %rc3 = eco.span.read %buffer, %rc2 : i64, !eco.span.cursor<bytes, u8>
    %r_u16, %rc4 = eco.span.read_scalar %buffer, %rc3 u16 (be) : i64, !eco.span.cursor<bytes, u8>
    %r_f64, %rc5 = eco.span.read_scalar %buffer, %rc4 f64 (le) : f64, !eco.span.cursor<bytes, u8>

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
