// RUN: %ecoc %s -emit=jit 2>&1 | %FileCheck %s
//
// Test writing multiple values sequentially with cursor threading

module {
  func.func @main() -> i64 {
    // Allocate buffer: 1 + 2 + 4 + 8 = 15 bytes
    %size = arith.constant 15 : i32
    %buffer, %cursor0 = eco.span.alloc bytes %size : i32 -> !eco.value, !eco.span.cursor<u8>

    // Write sequence: u8, u16, u32, f64
    %val_u8 = arith.constant 42 : i64
    %cursor1 = eco.span.write %cursor0, %val_u8 : !eco.span.cursor<u8>

    %val_u16 = arith.constant 1234 : i64
    %cursor2 = eco.span.write_scalar %cursor1, %val_u16 u16 (le) : i64 -> !eco.span.cursor<u8>

    %val_u32 = arith.constant 567890 : i64
    %cursor3 = eco.span.write_scalar %cursor2, %val_u32 u32 (le) : i64 -> !eco.span.cursor<u8>

    %val_f64 = arith.constant 3.14 : f64
    %cursor4 = eco.span.write_scalar %cursor3, %val_f64 f64 (le) : f64 -> !eco.span.cursor<u8>

    // Read back all values
    %read_cursor0 = eco.span.cursor bytes %buffer : !eco.value -> !eco.span.cursor<u8>
    %r_u8, %read_cursor1 = eco.span.read %read_cursor0 : i64, !eco.span.cursor<u8>
    %r_u16, %read_cursor2 = eco.span.read_scalar %read_cursor1 u16 (le) : i64, !eco.span.cursor<u8>
    %r_u32, %read_cursor3 = eco.span.read_scalar %read_cursor2 u32 (le) : i64, !eco.span.cursor<u8>
    %r_f64, %read_cursor4 = eco.span.read_scalar %read_cursor3 f64 (le) : f64, !eco.span.cursor<u8>

    eco.dbg %r_u8 : i64
    // CHECK: 42
    eco.dbg %r_u16 : i64
    // CHECK: 1234
    eco.dbg %r_u32 : i64
    // CHECK: 567890
    eco.dbg %r_f64 : f64
    // CHECK: 3.14

    %zero = arith.constant 0 : i64
    return %zero : i64
  }
}
