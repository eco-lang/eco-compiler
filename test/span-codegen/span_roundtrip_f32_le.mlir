// RUN: %ecoc %s -emit=jit 2>&1 | %FileCheck %s
//
// Test roundtrip: write f32 LE, read back, verify match

module {
  func.func @main() -> i64 {
    %val = arith.constant -2.25 : f64

    // Create buffer and write
    %size = arith.constant 8 : i32
    %buffer, %cursor0 = eco.span.alloc bytes %size : i32 -> !eco.value, !eco.span.cursor<u8>
    %cursor1 = eco.span.write_scalar %cursor0, %val f32 (le) : f64 -> !eco.span.cursor<u8>

    // Read back
    %read_cursor0 = eco.span.cursor bytes %buffer : !eco.value -> !eco.span.cursor<u8>
    %result, %read_cursor1 = eco.span.read_scalar %read_cursor0 f32 (le) : f64, !eco.span.cursor<u8>

    // Verify match (-2.25 is exactly representable)
    %match = arith.cmpf oeq, %val, %result : f64
    %match_int = arith.extui %match : i1 to i64
    eco.dbg %match_int : i64
    // CHECK: 1

    %zero = arith.constant 0 : i64
    return %zero : i64
  }
}
