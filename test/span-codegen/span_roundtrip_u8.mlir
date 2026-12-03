// RUN: %ecoc %s -emit=jit 2>&1 | %FileCheck %s
//
// Test roundtrip: write u8, read back, verify match

module {
  func.func @main() -> i64 {
    // Test values
    %val1 = arith.constant 0 : i64
    %val2 = arith.constant 127 : i64
    %val3 = arith.constant 255 : i64

    // Create buffer and write
    %size = arith.constant 4 : i32
    %buffer, %cursor0 = eco.span.alloc %size : i32 -> !eco.value, !eco.span.cursor<bytes, u8>
    %cursor1 = eco.span.write %buffer, %cursor0, %val1 : i64, !eco.span.cursor<bytes, u8>
    %cursor2 = eco.span.write %buffer, %cursor1, %val2 : i64, !eco.span.cursor<bytes, u8>
    %cursor3 = eco.span.write %buffer, %cursor2, %val3 : i64, !eco.span.cursor<bytes, u8>

    // Read back
    %read_cursor0 = eco.span.cursor %buffer : !eco.value -> !eco.span.cursor<bytes, u8>
    %r1, %read_cursor1 = eco.span.read %buffer, %read_cursor0 : i64, !eco.span.cursor<bytes, u8>
    %r2, %read_cursor2 = eco.span.read %buffer, %read_cursor1 : i64, !eco.span.cursor<bytes, u8>
    %r3, %read_cursor3 = eco.span.read %buffer, %read_cursor2 : i64, !eco.span.cursor<bytes, u8>

    // Verify match
    %match1 = arith.cmpi eq, %val1, %r1 : i64
    %match2 = arith.cmpi eq, %val2, %r2 : i64
    %match3 = arith.cmpi eq, %val3, %r3 : i64
    %all_match = arith.andi %match1, %match2 : i1
    %all_match2 = arith.andi %all_match, %match3 : i1
    %result = arith.extui %all_match2 : i1 to i64
    eco.dbg %result : i64
    // CHECK: 1

    %zero = arith.constant 0 : i64
    return %zero : i64
  }
}
