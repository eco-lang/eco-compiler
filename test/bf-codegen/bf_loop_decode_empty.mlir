// RUN: %ecoc %s -emit=jit 2>&1 | %FileCheck %s
//
// Test loop decode with count=0 (empty list)

module {
  func.func @main() -> i64 {
    // Create buffer with count=0
    %size = arith.constant 4 : i32
    %buffer = eco.bf.alloc %size : !eco.value
    %cursor0 = eco.bf.cursor.init %buffer : !eco.value -> !eco.bf.cursor

    // Write count = 0
    %count = arith.constant 0 : i64
    %cursor1 = eco.bf.write.u32 %cursor0, %count (le) : !eco.bf.cursor

    // Read count
    %rc0 = eco.bf.decoder.cursor.init %buffer : !eco.value -> !eco.bf.cursor
    %read_count, %rc1 = eco.bf.read.u32 %rc0 (le) : i64, !eco.bf.cursor

    eco.dbg %read_count : i64
    // CHECK: 0

    %zero = arith.constant 0 : i64
    return %zero : i64
  }
}
