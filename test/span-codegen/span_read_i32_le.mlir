// RUN: %ecoc %s -emit=jit 2>&1 | %FileCheck %s
//
// Test eco.span.read_scalar i32 signed little-endian

module {
  func.func @main() -> i64 {
    // Create buffer
    %size = arith.constant 16 : i32
    %buffer, %cursor0 = eco.span.alloc %size : i32 -> !eco.value, !eco.span.cursor<bytes, u8>

    // Write positive and negative values
    %pos = arith.constant 123456789 : i64
    %cursor1 = eco.span.write_scalar %buffer, %cursor0, %pos u32 (le) : i64 -> !eco.span.cursor<bytes, u8>
    %neg1000 = arith.constant 4294966296 : i64  // -1000 as u32
    %cursor2 = eco.span.write_scalar %buffer, %cursor1, %neg1000 u32 (le) : i64 -> !eco.span.cursor<bytes, u8>

    // Read back
    %read_cursor0 = eco.span.cursor %buffer : !eco.value -> !eco.span.cursor<bytes, u8>
    %r0, %read_cursor1 = eco.span.read_scalar %buffer, %read_cursor0 i32 (le) : i64, !eco.span.cursor<bytes, u8>
    %r1, %read_cursor2 = eco.span.read_scalar %buffer, %read_cursor1 i32 (le) : i64, !eco.span.cursor<bytes, u8>

    eco.dbg %r0 : i64
    // CHECK: 123456789
    eco.dbg %r1 : i64
    // CHECK: -1000

    %zero = arith.constant 0 : i64
    return %zero : i64
  }
}
