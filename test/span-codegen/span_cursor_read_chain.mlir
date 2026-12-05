// RUN: %ecoc %s -emit=jit 2>&1 | %FileCheck %s
//
// Test cursor threading through multiple reads

module {
  func.func @main() -> i64 {
    // Create buffer with known values
    %size = arith.constant 16 : i32
    %buffer, %cursor0 = eco.span.alloc %size : i32 -> !eco.value, !eco.span.cursor<bytes, u8>

    // Write sequence 10, 20, 30, 40, 50
    %v10 = arith.constant 10 : i64
    %cursor1 = eco.span.write %buffer, %cursor0, %v10 : i64, !eco.span.cursor<bytes, u8>
    %v20 = arith.constant 20 : i64
    %cursor2 = eco.span.write %buffer, %cursor1, %v20 : i64, !eco.span.cursor<bytes, u8>
    %v30 = arith.constant 30 : i64
    %cursor3 = eco.span.write %buffer, %cursor2, %v30 : i64, !eco.span.cursor<bytes, u8>
    %v40 = arith.constant 40 : i64
    %cursor4 = eco.span.write %buffer, %cursor3, %v40 : i64, !eco.span.cursor<bytes, u8>
    %v50 = arith.constant 50 : i64
    %cursor5 = eco.span.write %buffer, %cursor4, %v50 : i64, !eco.span.cursor<bytes, u8>

    // Chain of reads - verify cursor advances correctly
    %rc0 = eco.span.cursor %buffer : !eco.value -> !eco.span.cursor<bytes, u8>
    %r1, %rc1 = eco.span.read %buffer, %rc0 : i64, !eco.span.cursor<bytes, u8>
    %r2, %rc2 = eco.span.read %buffer, %rc1 : i64, !eco.span.cursor<bytes, u8>
    %r3, %rc3 = eco.span.read %buffer, %rc2 : i64, !eco.span.cursor<bytes, u8>
    %r4, %rc4 = eco.span.read %buffer, %rc3 : i64, !eco.span.cursor<bytes, u8>
    %r5, %rc5 = eco.span.read %buffer, %rc4 : i64, !eco.span.cursor<bytes, u8>

    // Sum all values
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
