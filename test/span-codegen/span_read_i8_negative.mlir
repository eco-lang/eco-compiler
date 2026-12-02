// RUN: %ecoc %s -emit=jit 2>&1 | %FileCheck %s
//
// Test eco.span.read_scalar i8 negative values (-128, -1)

module {
  func.func @main() -> i64 {
    // Create buffer
    %size = arith.constant 4 : i32
    %buffer, %cursor0 = eco.span.alloc bytes %size : i32 -> !eco.value, !eco.span.cursor<u8>

    // Write bytes that represent negative i8 values
    // -128 = 0x80 (128), -1 = 0xFF (255)
    %v128 = arith.constant 128 : i64  // -128 as i8
    %cursor1 = eco.span.write %cursor0, %v128 : !eco.span.cursor<u8>
    %v255 = arith.constant 255 : i64  // -1 as i8
    %cursor2 = eco.span.write %cursor1, %v255 : !eco.span.cursor<u8>

    // Read back as signed
    %read_cursor0 = eco.span.cursor bytes %buffer : !eco.value -> !eco.span.cursor<u8>
    %r0, %read_cursor1 = eco.span.read_scalar %read_cursor0 i8 : i64, !eco.span.cursor<u8>
    %r1, %read_cursor2 = eco.span.read_scalar %read_cursor1 i8 : i64, !eco.span.cursor<u8>

    eco.dbg %r0 : i64
    // CHECK: -128
    eco.dbg %r1 : i64
    // CHECK: -1

    %zero = arith.constant 0 : i64
    return %zero : i64
  }
}
