// RUN: %ecoc %s -emit=jit 2>&1 | %FileCheck %s
//
// Test failed decode returns Nothing (simulated)

module {
  func.func @main() -> i64 {
    // Create empty buffer
    %size = arith.constant 0 : i32
    %buffer, %unused = eco.span.alloc %size : i32 -> !eco.value, !eco.span.cursor<bytes, u8>

    // Try to decode with bounds check
    %rc0 = eco.span.cursor %buffer : !eco.value -> !eco.span.cursor<bytes, u8>
    %needed = arith.constant 1 : i32
    %ok = eco.span.require %rc0, %needed : !eco.span.cursor<bytes, u8>, i32

    // Fail = 0 (Nothing semantics)
    %ok_int = arith.extui %ok : i1 to i64
    eco.dbg %ok_int : i64
    // CHECK: 0

    %zero = arith.constant 0 : i64
    return %zero : i64
  }
}
