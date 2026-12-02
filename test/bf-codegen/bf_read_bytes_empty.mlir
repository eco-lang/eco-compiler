// RUN: %ecoc %s -emit=jit 2>&1 | %FileCheck %s
//
// Test eco.bf.read.bytes with zero length

module {
  func.func @main() -> i64 {
    // Create buffer
    %size = arith.constant 8 : i32
    %buffer = eco.bf.alloc %size : !eco.value
    %cursor0 = eco.bf.cursor.init %buffer : !eco.value -> !eco.bf.cursor

    // Write some data
    %v = arith.constant 0xFF : i64
    %cursor1 = eco.bf.write.u8 %cursor0, %v : !eco.bf.cursor

    // Read 0 bytes
    %read_cursor0 = eco.bf.decoder.cursor.init %buffer : !eco.value -> !eco.bf.cursor
    %len = arith.constant 0 : i32
    %bytes, %read_cursor1, %ok = eco.bf.read.bytes %read_cursor0, %len : !eco.value, !eco.bf.cursor, i1

    // Verify ok flag
    %ok_int = arith.extui %ok : i1 to i64
    eco.dbg %ok_int : i64
    // CHECK: 1

    // Empty bytes should have width 0
    %width = eco.bf.bytes_width %bytes : !eco.value -> i32
    %width64 = arith.extsi %width : i32 to i64
    eco.dbg %width64 : i64
    // CHECK: 0

    %zero = arith.constant 0 : i64
    return %zero : i64
  }
}
