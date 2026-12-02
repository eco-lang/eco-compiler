// RUN: %ecoc %s -emit=jit 2>&1 | %FileCheck %s
//
// Test eco.span.read_scalar i8 - read signed 8-bit value

module {
  func.func @main() -> i64 {
    // Create buffer with signed values
    %size = arith.constant 4 : i32
    %buffer, %cursor0 = eco.span.alloc bytes %size : i32 -> !eco.value, !eco.span.cursor<u8>

    // Write: 50 (positive), 127 (max positive)
    %v50 = arith.constant 50 : i64
    %cursor1 = eco.span.write %cursor0, %v50 : !eco.span.cursor<u8>
    %v127 = arith.constant 127 : i64
    %cursor2 = eco.span.write %cursor1, %v127 : !eco.span.cursor<u8>

    // Read back as signed
    %read_cursor0 = eco.span.cursor bytes %buffer : !eco.value -> !eco.span.cursor<u8>
    %r0, %read_cursor1 = eco.span.read_scalar %read_cursor0 i8 : i64, !eco.span.cursor<u8>
    %r1, %read_cursor2 = eco.span.read_scalar %read_cursor1 i8 : i64, !eco.span.cursor<u8>

    eco.dbg %r0 : i64
    // CHECK: 50
    eco.dbg %r1 : i64
    // CHECK: 127

    %zero = arith.constant 0 : i64
    return %zero : i64
  }
}
