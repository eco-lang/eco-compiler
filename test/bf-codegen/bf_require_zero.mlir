// RUN: %ecoc %s -emit=jit 2>&1 | %FileCheck %s
//
// Test eco.bf.require with zero bytes (always succeeds)

module {
  func.func @main() -> i64 {
    // Create empty buffer
    %size = arith.constant 0 : i32
    %buffer = eco.bf.alloc %size : !eco.value
    %cursor = eco.bf.decoder.cursor.init %buffer : !eco.value -> !eco.bf.cursor

    // Require 0 bytes (should succeed even on empty buffer)
    %req_bytes = arith.constant 0 : i32
    %ok = eco.bf.require %cursor, %req_bytes : i1

    %ok_int = arith.extui %ok : i1 to i64
    eco.dbg %ok_int : i64
    // CHECK: 1

    %zero = arith.constant 0 : i64
    return %zero : i64
  }
}
