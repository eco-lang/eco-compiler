// RUN: %ecoc %s -emit=jit 2>&1 | %FileCheck %s
//
// Test roundtrip: write u16 BE, read back, verify match

module {
  func.func @main() -> i64 {
    %val = arith.constant 0xABCD : i64

    // Create buffer and write
    %size = arith.constant 4 : i32
    %buffer = eco.bf.alloc %size : !eco.value
    %cursor0 = eco.bf.cursor.init %buffer : !eco.value -> !eco.bf.cursor
    %cursor1 = eco.bf.write.u16 %cursor0, %val (be) : !eco.bf.cursor

    // Read back
    %read_cursor0 = eco.bf.decoder.cursor.init %buffer : !eco.value -> !eco.bf.cursor
    %result, %read_cursor1 = eco.bf.read.u16 %read_cursor0 (be) : i64, !eco.bf.cursor

    // Verify match
    %match = arith.cmpi eq, %val, %result : i64
    %match_int = arith.extui %match : i1 to i64
    eco.dbg %match_int : i64
    // CHECK: 1

    %zero = arith.constant 0 : i64
    return %zero : i64
  }
}
