// RUN: %ecoc %s -emit=jit 2>&1 | %FileCheck %s
//
// Test count-prefixed list roundtrip:
// [count: u32] [items: count x u16]

module {
  func.func @main() -> i64 {
    // Allocate buffer for: u32 count + 3 x u16
    %size = arith.constant 16 : i32
    %buffer, %c0 = eco.span.alloc %size : i32 -> !eco.value, !eco.span.cursor<bytes, u8>

    // Write count = 3
    %count = arith.constant 3 : i64
    %c1 = eco.span.write_scalar %buffer, %c0, %count u32 (le) : i64 -> !eco.span.cursor<bytes, u8>

    // Write 3 items: 100, 200, 300
    %v1 = arith.constant 100 : i64
    %c2 = eco.span.write_scalar %buffer, %c1, %v1 u16 (le) : i64 -> !eco.span.cursor<bytes, u8>
    %v2 = arith.constant 200 : i64
    %c3 = eco.span.write_scalar %buffer, %c2, %v2 u16 (le) : i64 -> !eco.span.cursor<bytes, u8>
    %v3 = arith.constant 300 : i64
    %c4 = eco.span.write_scalar %buffer, %c3, %v3 u16 (le) : i64 -> !eco.span.cursor<bytes, u8>

    // Decode: read count then items
    %rc0 = eco.span.cursor %buffer : !eco.value -> !eco.span.cursor<bytes, u8>
    %read_count, %rc1 = eco.span.read_scalar %buffer, %rc0 u32 (le) : i64, !eco.span.cursor<bytes, u8>

    eco.dbg %read_count : i64
    // CHECK: 3

    // Read 3 items
    %r1, %rc2 = eco.span.read_scalar %buffer, %rc1 u16 (le) : i64, !eco.span.cursor<bytes, u8>
    %r2, %rc3 = eco.span.read_scalar %buffer, %rc2 u16 (le) : i64, !eco.span.cursor<bytes, u8>
    %r3, %rc4 = eco.span.read_scalar %buffer, %rc3 u16 (le) : i64, !eco.span.cursor<bytes, u8>

    eco.dbg %r1 : i64
    // CHECK: 100
    eco.dbg %r2 : i64
    // CHECK: 200
    eco.dbg %r3 : i64
    // CHECK: 300

    // Verify sum: 100 + 200 + 300 = 600
    %sum1 = arith.addi %r1, %r2 : i64
    %sum2 = arith.addi %sum1, %r3 : i64
    eco.dbg %sum2 : i64
    // CHECK: 600

    %zero = arith.constant 0 : i64
    return %zero : i64
  }
}
