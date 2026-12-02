// RUN: %ecoc %s -emit=jit 2>&1 | %FileCheck %s
//
// Test successful decode returns Just (simulated)

module {
  func.func @main() -> i64 {
    // Create buffer with valid data
    %size = arith.constant 4 : i32
    %buffer = eco.bf.alloc %size : !eco.value
    %cursor0 = eco.bf.cursor.init %buffer : !eco.value -> !eco.bf.cursor

    %val = arith.constant 42 : i64
    %cursor1 = eco.bf.write.u8 %cursor0, %val : !eco.bf.cursor

    // Decode with bounds check
    %rc0 = eco.bf.decoder.cursor.init %buffer : !eco.value -> !eco.bf.cursor
    %needed = arith.constant 1 : i32
    %ok = eco.bf.require %rc0, %needed : i1

    // If ok, read value (simulating Just)
    %result, %rc1 = eco.bf.read.u8 %rc0 : i64, !eco.bf.cursor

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
