// RUN: %ecoc %s -emit=jit 2>&1 | %FileCheck %s
//
// Test loop decode with multiple items

module {
  func.func @main() -> i64 {
    // Create buffer: count (4 bytes) + 5 u8 items
    %size = arith.constant 16 : i32
    %buffer, %cursor0 = eco.span.alloc %size : i32 -> !eco.value, !eco.span.cursor<bytes, u8>

    // Write count = 5
    %count = arith.constant 5 : i64
    %cursor1 = eco.span.write_scalar %buffer, %cursor0, %count u32 (le) : i64 -> !eco.span.cursor<bytes, u8>

    // Write 5 items: 10, 20, 30, 40, 50
    %v1 = arith.constant 10 : i64
    %cursor2 = eco.span.write %buffer, %cursor1, %v1 : i64, !eco.span.cursor<bytes, u8>
    %v2 = arith.constant 20 : i64
    %cursor3 = eco.span.write %buffer, %cursor2, %v2 : i64, !eco.span.cursor<bytes, u8>
    %v3 = arith.constant 30 : i64
    %cursor4 = eco.span.write %buffer, %cursor3, %v3 : i64, !eco.span.cursor<bytes, u8>
    %v4 = arith.constant 40 : i64
    %cursor5 = eco.span.write %buffer, %cursor4, %v4 : i64, !eco.span.cursor<bytes, u8>
    %v5 = arith.constant 50 : i64
    %cursor6 = eco.span.write %buffer, %cursor5, %v5 : i64, !eco.span.cursor<bytes, u8>

    // Read count and items
    %rc0 = eco.span.cursor %buffer : !eco.value -> !eco.span.cursor<bytes, u8>
    %read_count, %rc1 = eco.span.read_scalar %buffer, %rc0 u32 (le) : i64, !eco.span.cursor<bytes, u8>
    %r1, %rc2 = eco.span.read %buffer, %rc1 : i64, !eco.span.cursor<bytes, u8>
    %r2, %rc3 = eco.span.read %buffer, %rc2 : i64, !eco.span.cursor<bytes, u8>
    %r3, %rc4 = eco.span.read %buffer, %rc3 : i64, !eco.span.cursor<bytes, u8>
    %r4, %rc5 = eco.span.read %buffer, %rc4 : i64, !eco.span.cursor<bytes, u8>
    %r5, %rc6 = eco.span.read %buffer, %rc5 : i64, !eco.span.cursor<bytes, u8>

    eco.dbg %read_count : i64
    // CHECK: 5

    // Sum all items
    %sum1 = arith.addi %r1, %r2 : i64
    %sum2 = arith.addi %sum1, %r3 : i64
    %sum3 = arith.addi %sum2, %r4 : i64
    %sum4 = arith.addi %sum3, %r5 : i64
    eco.dbg %sum4 : i64
    // CHECK: 150

    %zero = arith.constant 0 : i64
    return %zero : i64
  }
}
