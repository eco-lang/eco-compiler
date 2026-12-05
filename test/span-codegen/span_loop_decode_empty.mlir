// RUN: %ecoc %s -emit=jit 2>&1 | %FileCheck %s
//
// Test loop decode with count=0 (empty list)

module {
  func.func @main() -> i64 {
    // Create buffer with count=0
    %size = arith.constant 4 : i32
    %buffer, %cursor0 = eco.span.alloc %size : i32 -> !eco.value, !eco.span.cursor<bytes, u8>

    // Write count = 0
    %count = arith.constant 0 : i64
    %cursor1 = eco.span.write_scalar %buffer, %cursor0, %count u32 (le) : i64 -> !eco.span.cursor<bytes, u8>

    // Read count
    %rc0 = eco.span.cursor %buffer : !eco.value -> !eco.span.cursor<bytes, u8>
    %read_count, %rc1 = eco.span.read_scalar %buffer, %rc0 u32 (le) : i64, !eco.span.cursor<bytes, u8>

    eco.dbg %read_count : i64
    // CHECK: 0

    %zero = arith.constant 0 : i64
    return %zero : i64
  }
}
