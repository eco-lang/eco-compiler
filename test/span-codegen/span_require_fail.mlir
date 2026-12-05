// RUN: %ecoc %s -emit=jit 2>&1 | %FileCheck %s
//
// Test eco.span.require fails at end of buffer

module {
  func.func @main() -> i64 {
    // Create buffer with 4 bytes
    %size = arith.constant 4 : i32
    %buffer, %unused = eco.span.alloc %size : i32 -> !eco.value, !eco.span.cursor<bytes, u8>
    %cursor0 = eco.span.cursor %buffer : !eco.value -> !eco.span.cursor<bytes, u8>

    // Read all 4 bytes to advance cursor to end
    %v1, %cursor1 = eco.span.read %buffer, %cursor0 : i64, !eco.span.cursor<bytes, u8>
    %v2, %cursor2 = eco.span.read %buffer, %cursor1 : i64, !eco.span.cursor<bytes, u8>
    %v3, %cursor3 = eco.span.read %buffer, %cursor2 : i64, !eco.span.cursor<bytes, u8>
    %v4, %cursor4 = eco.span.read %buffer, %cursor3 : i64, !eco.span.cursor<bytes, u8>

    // Now require 1 more byte (should fail)
    %req_bytes = arith.constant 1 : i32
    %ok = eco.span.require %cursor4, %req_bytes : !eco.span.cursor<bytes, u8>, i32

    %ok_int = arith.extui %ok : i1 to i64
    eco.dbg %ok_int : i64
    // CHECK: 0

    %zero = arith.constant 0 : i64
    return %zero : i64
  }
}
