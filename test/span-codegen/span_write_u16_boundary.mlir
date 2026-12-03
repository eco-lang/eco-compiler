// RUN: %ecoc %s -emit=jit 2>&1 | %FileCheck %s
//
// Test eco.span.write_scalar u16 edge cases: 0, 32767, 65535

module {
  func.func @main() -> i64 {
    // Allocate buffer for 6 bytes (3 x u16)
    %size = arith.constant 6 : i32
    %buffer, %cursor0 = eco.span.alloc %size : i32 -> !eco.value, !eco.span.cursor<bytes, u8>

    // Write boundary values (little-endian)
    %val0 = arith.constant 0 : i64
    %cursor1 = eco.span.write_scalar %buffer, %cursor0, %val0 u16 (le) : i64 -> !eco.span.cursor<bytes, u8>

    %val32767 = arith.constant 32767 : i64
    %cursor2 = eco.span.write_scalar %buffer, %cursor1, %val32767 u16 (le) : i64 -> !eco.span.cursor<bytes, u8>

    %val65535 = arith.constant 65535 : i64
    %cursor3 = eco.span.write_scalar %buffer, %cursor2, %val65535 u16 (le) : i64 -> !eco.span.cursor<bytes, u8>

    // Read back all values
    %read_cursor0 = eco.span.cursor %buffer : !eco.value -> !eco.span.cursor<bytes, u8>
    %r0, %read_cursor1 = eco.span.read_scalar %buffer, %read_cursor0 u16 (le) : i64, !eco.span.cursor<bytes, u8>
    %r1, %read_cursor2 = eco.span.read_scalar %buffer, %read_cursor1 u16 (le) : i64, !eco.span.cursor<bytes, u8>
    %r2, %read_cursor3 = eco.span.read_scalar %buffer, %read_cursor2 u16 (le) : i64, !eco.span.cursor<bytes, u8>

    eco.dbg %r0 : i64
    // CHECK: 0
    eco.dbg %r1 : i64
    // CHECK: 32767
    eco.dbg %r2 : i64
    // CHECK: 65535

    %zero = arith.constant 0 : i64
    return %zero : i64
  }
}
