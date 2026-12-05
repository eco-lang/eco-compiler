// RUN: %ecoc %s -emit=jit 2>&1 | %FileCheck %s
//
// Test decode u32 BE then encode, compare bytes

module {
  func.func @main() -> i64 {
    // Create buffer with u32 BE value
    %size = arith.constant 8 : i32
    %buffer, %cursor0 = eco.span.alloc %size : i32 -> !eco.value, !eco.span.cursor<bytes, u8>

    %orig = arith.constant 0x12345678 : i64
    %cursor1 = eco.span.write_scalar %buffer, %cursor0, %orig u32 (be) : i64 -> !eco.span.cursor<bytes, u8>

    // Decode
    %read_cursor0 = eco.span.cursor %buffer : !eco.value -> !eco.span.cursor<bytes, u8>
    %val, %read_cursor1 = eco.span.read_scalar %buffer, %read_cursor0 u32 (be) : i64, !eco.span.cursor<bytes, u8>

    // Re-encode to new buffer
    %new_buffer, %new_cursor0 = eco.span.alloc %size : i32 -> !eco.value, !eco.span.cursor<bytes, u8>
    %new_cursor1 = eco.span.write_scalar %new_buffer, %new_cursor0, %val u32 (be) : i64 -> !eco.span.cursor<bytes, u8>

    // Verify by comparing individual bytes
    %orig_read0 = eco.span.cursor %buffer : !eco.value -> !eco.span.cursor<bytes, u8>
    %new_read0 = eco.span.cursor %new_buffer : !eco.value -> !eco.span.cursor<bytes, u8>

    %ob1, %orig_read1 = eco.span.read %buffer, %orig_read0 : i64, !eco.span.cursor<bytes, u8>
    %nb1, %new_read1 = eco.span.read %new_buffer, %new_read0 : i64, !eco.span.cursor<bytes, u8>
    %m1 = arith.cmpi eq, %ob1, %nb1 : i64

    %ob2, %orig_read2 = eco.span.read %buffer, %orig_read1 : i64, !eco.span.cursor<bytes, u8>
    %nb2, %new_read2 = eco.span.read %new_buffer, %new_read1 : i64, !eco.span.cursor<bytes, u8>
    %m2 = arith.cmpi eq, %ob2, %nb2 : i64

    %ob3, %orig_read3 = eco.span.read %buffer, %orig_read2 : i64, !eco.span.cursor<bytes, u8>
    %nb3, %new_read3 = eco.span.read %new_buffer, %new_read2 : i64, !eco.span.cursor<bytes, u8>
    %m3 = arith.cmpi eq, %ob3, %nb3 : i64

    %ob4, %orig_read4 = eco.span.read %buffer, %orig_read3 : i64, !eco.span.cursor<bytes, u8>
    %nb4, %new_read4 = eco.span.read %new_buffer, %new_read3 : i64, !eco.span.cursor<bytes, u8>
    %m4 = arith.cmpi eq, %ob4, %nb4 : i64

    %all = arith.andi %m1, %m2 : i1
    %all2 = arith.andi %all, %m3 : i1
    %all3 = arith.andi %all2, %m4 : i1
    %result = arith.extui %all3 : i1 to i64
    eco.dbg %result : i64
    // CHECK: 1

    %zero = arith.constant 0 : i64
    return %zero : i64
  }
}
