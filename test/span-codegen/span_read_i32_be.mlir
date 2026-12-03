// RUN: %ecoc %s -emit=jit 2>&1 | %FileCheck %s
//
// Test eco.span.read_scalar i32 signed big-endian

module {
  func.func @main() -> i64 {
    // Create buffer
    %size = arith.constant 16 : i32
    %buffer, %cursor0 = eco.span.alloc %size : i32 -> !eco.value, !eco.span.cursor<bytes, u8>

    // Write values that will be negative as i32
    // -1 = 0xFFFFFFFF, -2147483648 = 0x80000000
    %neg1 = arith.constant 4294967295 : i64  // 0xFFFFFFFF
    %cursor1 = eco.span.write_scalar %buffer, %cursor0, %neg1 u32 (be) : i64 -> !eco.span.cursor<bytes, u8>
    %min_i32 = arith.constant 2147483648 : i64  // 0x80000000
    %cursor2 = eco.span.write_scalar %buffer, %cursor1, %min_i32 u32 (be) : i64 -> !eco.span.cursor<bytes, u8>

    // Read back as signed
    %read_cursor0 = eco.span.cursor %buffer : !eco.value -> !eco.span.cursor<bytes, u8>
    %r0, %read_cursor1 = eco.span.read_scalar %buffer, %read_cursor0 i32 (be) : i64, !eco.span.cursor<bytes, u8>
    %r1, %read_cursor2 = eco.span.read_scalar %buffer, %read_cursor1 i32 (be) : i64, !eco.span.cursor<bytes, u8>

    eco.dbg %r0 : i64
    // CHECK: -1
    eco.dbg %r1 : i64
    // CHECK: -2147483648

    %zero = arith.constant 0 : i64
    return %zero : i64
  }
}
