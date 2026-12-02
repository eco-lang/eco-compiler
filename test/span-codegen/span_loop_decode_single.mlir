// RUN: %ecoc %s -emit=jit 2>&1 | %FileCheck %s
//
// Test loop decode with single item

module {
  func.func @main() -> i64 {
    // Create buffer: count (4 bytes) + one u8 item
    %size = arith.constant 8 : i32
    %buffer, %cursor0 = eco.span.alloc bytes %size : i32 -> !eco.value, !eco.span.cursor<u8>

    // Write count = 1
    %count = arith.constant 1 : i64
    %cursor1 = eco.span.write_scalar %cursor0, %count u32 (le) : i64 -> !eco.span.cursor<u8>

    // Write single item
    %item = arith.constant 42 : i64
    %cursor2 = eco.span.write %cursor1, %item : !eco.span.cursor<u8>

    // Read count and item
    %rc0 = eco.span.cursor bytes %buffer : !eco.value -> !eco.span.cursor<u8>
    %read_count, %rc1 = eco.span.read_scalar %rc0 u32 (le) : i64, !eco.span.cursor<u8>
    %read_item, %rc2 = eco.span.read %rc1 : i64, !eco.span.cursor<u8>

    eco.dbg %read_count : i64
    // CHECK: 1
    eco.dbg %read_item : i64
    // CHECK: 42

    %zero = arith.constant 0 : i64
    return %zero : i64
  }
}
