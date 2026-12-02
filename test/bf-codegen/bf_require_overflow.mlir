// RUN: %ecoc %s -emit=jit 2>&1 | %FileCheck %s
//
// Test eco.bf.require with more bytes than available

module {
  func.func @main() -> i64 {
    // Create buffer with 100 bytes
    %size = arith.constant 100 : i32
    %buffer = eco.bf.alloc %size : !eco.value

    %cursor = eco.bf.decoder.cursor.init %buffer : !eco.value -> !eco.bf.cursor

    // Require 200 bytes (should fail)
    %needed = arith.constant 200 : i32
    %ok = eco.bf.require %cursor, %needed : i1
    %ok_int = arith.extui %ok : i1 to i64
    eco.dbg %ok_int : i64
    // CHECK: 0

    %zero = arith.constant 0 : i64
    return %zero : i64
  }
}
