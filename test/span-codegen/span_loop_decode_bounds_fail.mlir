// RUN: %ecoc %s -emit=jit 2>&1 | %FileCheck %s
//
// Test loop decode that would exceed bounds

module {
  func.func @main() -> i64 {
    // Create buffer with count claiming more items than exist
    %size = arith.constant 8 : i32
    %buffer, %cursor0 = eco.span.alloc %size : i32 -> !eco.value, !eco.span.cursor<bytes, u8>

    // Write count = 10 (but only provide 2 items)
    %count = arith.constant 10 : i64
    %cursor1 = eco.span.write_scalar %buffer, %cursor0, %count u32 (le) : i64 -> !eco.span.cursor<bytes, u8>

    // Write only 2 items
    %v1 = arith.constant 1 : i64
    %cursor2 = eco.span.write %buffer, %cursor1, %v1 : i64, !eco.span.cursor<bytes, u8>
    %v2 = arith.constant 2 : i64
    %cursor3 = eco.span.write %buffer, %cursor2, %v2 : i64, !eco.span.cursor<bytes, u8>

    // Check bounds after reading count
    %rc0 = eco.span.cursor %buffer : !eco.value -> !eco.span.cursor<bytes, u8>
    %read_count, %rc1 = eco.span.read_scalar %buffer, %rc0 u32 (le) : i64, !eco.span.cursor<bytes, u8>

    // Check if we have enough bytes for 10 items
    %needed = arith.constant 10 : i32  // 10 u8 items
    %ok = eco.span.require %rc1, %needed : !eco.span.cursor<bytes, u8>, i32
    %ok_int = arith.extui %ok : i1 to i64
    eco.dbg %ok_int : i64
    // CHECK: 0

    %zero = arith.constant 0 : i64
    return %zero : i64
  }
}
