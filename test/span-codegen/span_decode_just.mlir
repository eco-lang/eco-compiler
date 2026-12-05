// RUN: %ecoc %s -emit=jit 2>&1 | %FileCheck %s
//
// Test successful decode returns Just (simulated)

module {
  func.func @main() -> i64 {
    // Create buffer with valid data
    %size = arith.constant 4 : i32
    %buffer, %cursor0 = eco.span.alloc %size : i32 -> !eco.value, !eco.span.cursor<bytes, u8>

    %val = arith.constant 42 : i64
    %cursor1 = eco.span.write %buffer, %cursor0, %val : i64, !eco.span.cursor<bytes, u8>

    // Decode with bounds check
    %rc0 = eco.span.cursor %buffer : !eco.value -> !eco.span.cursor<bytes, u8>
    %needed = arith.constant 1 : i32
    %ok = eco.span.require %rc0, %needed : !eco.span.cursor<bytes, u8>, i32

    // If ok, read value (simulating Just)
    %result, %rc1 = eco.span.read %buffer, %rc0 : i64, !eco.span.cursor<bytes, u8>

    // Success = 1 (Just semantics)
    %ok_int = arith.extui %ok : i1 to i64
    eco.dbg %ok_int : i64
    // CHECK: 1

    eco.dbg %result : i64
    // CHECK: 42

    %zero = arith.constant 0 : i64
    return %zero : i64
  }
}
