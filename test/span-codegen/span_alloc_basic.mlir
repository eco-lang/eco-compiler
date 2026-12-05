// RUN: %ecoc %s -emit=jit 2>&1 | %FileCheck %s
//
// Test eco.span.alloc with small buffer size

module {
  func.func @main() -> i64 {
    // Allocate a small buffer (16 bytes)
    %size = arith.constant 16 : i32
    %buffer, %c0 = eco.span.alloc %size : i32 -> !eco.value, !eco.span.cursor<bytes, u8>

    // Verify allocation works by writing and reading back a byte
    %val = arith.constant 42 : i64
    %c1 = eco.span.write %buffer, %c0, %val : i64, !eco.span.cursor<bytes, u8>
    %rc0 = eco.span.cursor %buffer : !eco.value -> !eco.span.cursor<bytes, u8>
    %read_val, %rc1 = eco.span.read %buffer, %rc0 : i64, !eco.span.cursor<bytes, u8>
    eco.dbg %read_val : i64
    // CHECK: 42

    %zero = arith.constant 0 : i64
    return %zero : i64
  }
}
