// RUN: %ecoc %s -emit=jit 2>&1 | %FileCheck %s
//
// Test eco.span.read_scalar i16 signed big-endian

module {
  func.func @main() -> i64 {
    // Create buffer
    %size = arith.constant 8 : i32
    %buffer, %cursor0 = eco.span.alloc %size : i32 -> !eco.value, !eco.span.cursor<bytes, u8>

    // Write values that will be negative when read as i16
    // -1 = 0xFFFF, -32768 = 0x8000
    %neg1 = arith.constant 65535 : i64  // 0xFFFF
    %cursor1 = eco.span.write_scalar %buffer, %cursor0, %neg1 u16 (be) : i64 -> !eco.span.cursor<bytes, u8>
    %neg32768 = arith.constant 32768 : i64  // 0x8000
    %cursor2 = eco.span.write_scalar %buffer, %cursor1, %neg32768 u16 (be) : i64 -> !eco.span.cursor<bytes, u8>

    // Read back as signed
    %read_cursor0 = eco.span.cursor %buffer : !eco.value -> !eco.span.cursor<bytes, u8>
    %r0, %read_cursor1 = eco.span.read_scalar %buffer, %read_cursor0 i16 (be) : i64, !eco.span.cursor<bytes, u8>
    %r1, %read_cursor2 = eco.span.read_scalar %buffer, %read_cursor1 i16 (be) : i64, !eco.span.cursor<bytes, u8>

    eco.dbg %r0 : i64
    // CHECK: -1
    eco.dbg %r1 : i64
    // CHECK: -32768

    %zero = arith.constant 0 : i64
    return %zero : i64
  }
}
