// RUN: %ecoc %s -emit=jit 2>&1 | %FileCheck %s
//
// Test eco.span.require succeeds when bytes are available

module {
  func.func @main() -> i64 {
    // Create buffer with 8 bytes
    %size = arith.constant 8 : i32
    %buffer, %unused = eco.span.alloc %size : i32 -> !eco.value, !eco.span.cursor<bytes, u8>
    %cursor = eco.span.cursor %buffer : !eco.value -> !eco.span.cursor<bytes, u8>

    // Require 4 bytes (should succeed)
    %req_bytes = arith.constant 4 : i32
    %ok = eco.span.require %cursor, %req_bytes : !eco.span.cursor<bytes, u8>, i32

    %ok_int = arith.extui %ok : i1 to i64
    eco.dbg %ok_int : i64
    // CHECK: 1

    %zero = arith.constant 0 : i64
    return %zero : i64
  }
}
