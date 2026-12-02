// RUN: %ecoc %s -emit=jit 2>&1 | %FileCheck %s
//
// Test eco.bf.cursor.init from allocated buffer

module {
  func.func @main() -> i64 {
    // Allocate buffer
    %size = arith.constant 32 : i32
    %buffer = eco.bf.alloc %size : !eco.value

    // Initialize cursor from buffer
    %cursor = eco.bf.cursor.init %buffer : !eco.value -> !eco.bf.cursor

    // Extract pointer - should be non-null
    %ptr = eco.bf.cursor.ptr %cursor : i64
    %zero64 = arith.constant 0 : i64
    %is_valid = arith.cmpi ne, %ptr, %zero64 : i64
    %valid_int = arith.extui %is_valid : i1 to i64
    eco.dbg %valid_int : i64
    // CHECK: 1

    %zero = arith.constant 0 : i64
    return %zero : i64
  }
}
