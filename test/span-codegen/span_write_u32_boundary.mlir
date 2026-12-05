// RUN: %ecoc %s -emit=jit 2>&1 | %FileCheck %s
//
// Test eco.span.write_scalar u32 edge cases: 0, max_i32 (2147483647), max_u32 (4294967295)

module {
  func.func @main() -> i64 {
    // Allocate buffer for 12 bytes (3 x u32)
    %size = arith.constant 12 : i32
    %buffer, %cursor0 = eco.span.alloc %size : i32 -> !eco.value, !eco.span.cursor<bytes, u8>

    // Write boundary values (little-endian)
    %val0 = arith.constant 0 : i64
    %cursor1 = eco.span.write_scalar %buffer, %cursor0, %val0 u32 (le) : i64 -> !eco.span.cursor<bytes, u8>

    %val_max_i32 = arith.constant 2147483647 : i64
    %cursor2 = eco.span.write_scalar %buffer, %cursor1, %val_max_i32 u32 (le) : i64 -> !eco.span.cursor<bytes, u8>

    %val_max_u32 = arith.constant 4294967295 : i64
    %cursor3 = eco.span.write_scalar %buffer, %cursor2, %val_max_u32 u32 (le) : i64 -> !eco.span.cursor<bytes, u8>

    // Read back all values
    %read_cursor0 = eco.span.cursor %buffer : !eco.value -> !eco.span.cursor<bytes, u8>
    %r0, %read_cursor1 = eco.span.read_scalar %buffer, %read_cursor0 u32 (le) : i64, !eco.span.cursor<bytes, u8>
    %r1, %read_cursor2 = eco.span.read_scalar %buffer, %read_cursor1 u32 (le) : i64, !eco.span.cursor<bytes, u8>
    %r2, %read_cursor3 = eco.span.read_scalar %buffer, %read_cursor2 u32 (le) : i64, !eco.span.cursor<bytes, u8>

    eco.dbg %r0 : i64
    // CHECK: 0
    eco.dbg %r1 : i64
    // CHECK: 2147483647
    eco.dbg %r2 : i64
    // CHECK: 4294967295

    %zero = arith.constant 0 : i64
    return %zero : i64
  }
}
