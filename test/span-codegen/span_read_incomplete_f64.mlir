// RUN: %ecoc %s -emit=jit 2>&1 | %FileCheck %s
//
// Test read f64 with only 4 bytes available

module {
  func.func @main() -> i64 {
    // Create buffer with only 4 bytes
    %size = arith.constant 4 : i32
    %buffer, %unused = eco.span.alloc %size : i32 -> !eco.value, !eco.span.cursor<bytes, u8>

    %cursor = eco.span.cursor %buffer : !eco.value -> !eco.span.cursor<bytes, u8>

    // Check if we can read f64 (8 bytes) - should fail
    %needed = arith.constant 8 : i32
    %ok = eco.span.require %cursor, %needed : !eco.span.cursor<bytes, u8>, i32
    %ok_int = arith.extui %ok : i1 to i64
    eco.dbg %ok_int : i64
    // CHECK: 0

    %zero = arith.constant 0 : i64
    return %zero : i64
  }
}
