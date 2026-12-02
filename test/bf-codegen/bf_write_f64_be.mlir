// RUN: %ecoc %s -emit=jit 2>&1 | %FileCheck %s
//
// Test eco.bf.write.f64 with big-endian

module {
  func.func @main() -> i64 {
    // Allocate buffer
    %size = arith.constant 16 : i32
    %buffer = eco.bf.alloc %size : !eco.value
    %cursor0 = eco.bf.cursor.init %buffer : !eco.value -> !eco.bf.cursor

    // Write f64 big-endian (3.141592653589793)
    %val = arith.constant 3.141592653589793 : f64
    %cursor1 = eco.bf.write.f64 %cursor0, %val (be) : !eco.bf.cursor

    // Read back
    %read_cursor0 = eco.bf.decoder.cursor.init %buffer : !eco.value -> !eco.bf.cursor
    %read_val, %read_cursor1 = eco.bf.read.f64 %read_cursor0 (be) : f64, !eco.bf.cursor

    eco.dbg %read_val : f64
    // CHECK: 3.14159

    %zero = arith.constant 0 : i64
    return %zero : i64
  }
}
