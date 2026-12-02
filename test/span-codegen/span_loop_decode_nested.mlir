// RUN: %ecoc %s -emit=jit 2>&1 | %FileCheck %s
//
// Test nested loop decode (list of lists conceptually)

module {
  func.func @main() -> i64 {
    // Create buffer with two groups
    // Group 1: count=2, items [1, 2]
    // Group 2: count=3, items [3, 4, 5]
    %size = arith.constant 32 : i32
    %buffer, %c0 = eco.span.alloc bytes %size : i32 -> !eco.value, !eco.span.cursor<u8>

    // Outer count = 2 (two groups)
    %outer_count = arith.constant 2 : i64
    %c1 = eco.span.write_scalar %c0, %outer_count u32 (le) : i64 -> !eco.span.cursor<u8>

    // Group 1: count=2, items [1, 2]
    %g1_count = arith.constant 2 : i64
    %c2 = eco.span.write_scalar %c1, %g1_count u32 (le) : i64 -> !eco.span.cursor<u8>
    %g1_v1 = arith.constant 1 : i64
    %c3 = eco.span.write %c2, %g1_v1 : !eco.span.cursor<u8>
    %g1_v2 = arith.constant 2 : i64
    %c4 = eco.span.write %c3, %g1_v2 : !eco.span.cursor<u8>

    // Group 2: count=3, items [3, 4, 5]
    %g2_count = arith.constant 3 : i64
    %c5 = eco.span.write_scalar %c4, %g2_count u32 (le) : i64 -> !eco.span.cursor<u8>
    %g2_v1 = arith.constant 3 : i64
    %c6 = eco.span.write %c5, %g2_v1 : !eco.span.cursor<u8>
    %g2_v2 = arith.constant 4 : i64
    %c7 = eco.span.write %c6, %g2_v2 : !eco.span.cursor<u8>
    %g2_v3 = arith.constant 5 : i64
    %c8 = eco.span.write %c7, %g2_v3 : !eco.span.cursor<u8>

    // Read back
    %rc0 = eco.span.cursor bytes %buffer : !eco.value -> !eco.span.cursor<u8>
    %r_outer, %rc1 = eco.span.read_scalar %rc0 u32 (le) : i64, !eco.span.cursor<u8>

    // Group 1
    %r_g1_count, %rc2 = eco.span.read_scalar %rc1 u32 (le) : i64, !eco.span.cursor<u8>
    %r_g1_v1, %rc3 = eco.span.read %rc2 : i64, !eco.span.cursor<u8>
    %r_g1_v2, %rc4 = eco.span.read %rc3 : i64, !eco.span.cursor<u8>

    // Group 2
    %r_g2_count, %rc5 = eco.span.read_scalar %rc4 u32 (le) : i64, !eco.span.cursor<u8>
    %r_g2_v1, %rc6 = eco.span.read %rc5 : i64, !eco.span.cursor<u8>
    %r_g2_v2, %rc7 = eco.span.read %rc6 : i64, !eco.span.cursor<u8>
    %r_g2_v3, %rc8 = eco.span.read %rc7 : i64, !eco.span.cursor<u8>

    eco.dbg %r_outer : i64
    // CHECK: 2
    eco.dbg %r_g1_count : i64
    // CHECK: 2
    eco.dbg %r_g2_count : i64
    // CHECK: 3

    // Sum all items: 1+2+3+4+5 = 15
    %s1 = arith.addi %r_g1_v1, %r_g1_v2 : i64
    %s2 = arith.addi %s1, %r_g2_v1 : i64
    %s3 = arith.addi %s2, %r_g2_v2 : i64
    %s4 = arith.addi %s3, %r_g2_v3 : i64
    eco.dbg %s4 : i64
    // CHECK: 15

    %zero = arith.constant 0 : i64
    return %zero : i64
  }
}
