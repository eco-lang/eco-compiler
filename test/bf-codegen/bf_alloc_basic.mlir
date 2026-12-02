// RUN: %ecoc %s -emit=jit 2>&1 | %FileCheck %s
//
// Test eco.bf.alloc with small buffer size

module {
  func.func @main() -> i64 {
    // Allocate a small buffer (16 bytes)
    %size = arith.constant 16 : i32
    %buffer = eco.bf.alloc %size : !eco.value

    // Verify allocation works by writing and reading back a byte
    %c0 = eco.bf.cursor.init %buffer : !eco.value -> !eco.bf.cursor
    %val = arith.constant 42 : i64
    %c1 = eco.bf.write.u8 %c0, %val : !eco.bf.cursor
    %rc0 = eco.bf.decoder.cursor.init %buffer : !eco.value -> !eco.bf.cursor
    %read_val, %rc1 = eco.bf.read.u8 %rc0 : i64, !eco.bf.cursor
    eco.dbg %read_val : i64
    // CHECK: 42

    %zero = arith.constant 0 : i64
    return %zero : i64
  }
}
