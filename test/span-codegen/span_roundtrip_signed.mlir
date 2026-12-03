// RUN: %ecoc %s -emit=jit 2>&1 | %FileCheck %s
//
// Test roundtrip of signed values (i8, i16, i32)

module {
  func.func @main() -> i64 {
    // Create buffer
    %size = arith.constant 16 : i32
    %buffer, %cursor0 = eco.span.alloc %size : i32 -> !eco.value, !eco.span.cursor<bytes, u8>

    // Write negative values (stored as unsigned bit patterns)
    %neg1_i8 = arith.constant 255 : i64    // -1 as u8
    %cursor1 = eco.span.write %buffer, %cursor0, %neg1_i8 : i64, !eco.span.cursor<bytes, u8>

    %neg100_i16 = arith.constant 65436 : i64  // -100 as u16
    %cursor2 = eco.span.write_scalar %buffer, %cursor1, %neg100_i16 u16 (le) : i64 -> !eco.span.cursor<bytes, u8>

    %neg1000_i32 = arith.constant 4294966296 : i64  // -1000 as u32
    %cursor3 = eco.span.write_scalar %buffer, %cursor2, %neg1000_i32 u32 (le) : i64 -> !eco.span.cursor<bytes, u8>

    // Read back as signed
    %read_cursor0 = eco.span.cursor %buffer : !eco.value -> !eco.span.cursor<bytes, u8>
    %r_i8, %read_cursor1 = eco.span.read_scalar %buffer, %read_cursor0 i8 : i64, !eco.span.cursor<bytes, u8>
    %r_i16, %read_cursor2 = eco.span.read_scalar %buffer, %read_cursor1 i16 (le) : i64, !eco.span.cursor<bytes, u8>
    %r_i32, %read_cursor3 = eco.span.read_scalar %buffer, %read_cursor2 i32 (le) : i64, !eco.span.cursor<bytes, u8>

    eco.dbg %r_i8 : i64
    // CHECK: -1
    eco.dbg %r_i16 : i64
    // CHECK: -100
    eco.dbg %r_i32 : i64
    // CHECK: -1000

    %zero = arith.constant 0 : i64
    return %zero : i64
  }
}
