// RUN: %ecoc %s -emit=jit 2>&1 | %FileCheck %s
//
// Test decode mixed sequence then encode, compare

module {
  func.func @main() -> i64 {
    // Create buffer with u8 + u16 + u32
    %size = arith.constant 8 : i32
    %buffer, %cursor0 = eco.span.alloc bytes %size : i32 -> !eco.value, !eco.span.cursor<u8>

    %v_u8 = arith.constant 99 : i64
    %cursor1 = eco.span.write %cursor0, %v_u8 : !eco.span.cursor<u8>
    %v_u16 = arith.constant 0x1234 : i64
    %cursor2 = eco.span.write_scalar %cursor1, %v_u16 u16 (le) : i64 -> !eco.span.cursor<u8>
    %v_u32 = arith.constant 0xDEADBEEF : i64
    %cursor3 = eco.span.write_scalar %cursor2, %v_u32 u32 (be) : i64 -> !eco.span.cursor<u8>

    // Decode sequence
    %read_cursor0 = eco.span.cursor bytes %buffer : !eco.value -> !eco.span.cursor<u8>
    %d_u8, %read_cursor1 = eco.span.read %read_cursor0 : i64, !eco.span.cursor<u8>
    %d_u16, %read_cursor2 = eco.span.read_scalar %read_cursor1 u16 (le) : i64, !eco.span.cursor<u8>
    %d_u32, %read_cursor3 = eco.span.read_scalar %read_cursor2 u32 (be) : i64, !eco.span.cursor<u8>

    // Re-encode to new buffer
    %new_buffer, %new_cursor0 = eco.span.alloc bytes %size : i32 -> !eco.value, !eco.span.cursor<u8>
    %new_cursor1 = eco.span.write %new_cursor0, %d_u8 : !eco.span.cursor<u8>
    %new_cursor2 = eco.span.write_scalar %new_cursor1, %d_u16 u16 (le) : i64 -> !eco.span.cursor<u8>
    %new_cursor3 = eco.span.write_scalar %new_cursor2, %d_u32 u32 (be) : i64 -> !eco.span.cursor<u8>

    // Verify by reading back
    %verify_cursor0 = eco.span.cursor bytes %new_buffer : !eco.value -> !eco.span.cursor<u8>
    %r_u8, %verify_cursor1 = eco.span.read %verify_cursor0 : i64, !eco.span.cursor<u8>
    %r_u16, %verify_cursor2 = eco.span.read_scalar %verify_cursor1 u16 (le) : i64, !eco.span.cursor<u8>
    %r_u32, %verify_cursor3 = eco.span.read_scalar %verify_cursor2 u32 (be) : i64, !eco.span.cursor<u8>

    %m1 = arith.cmpi eq, %v_u8, %r_u8 : i64
    %m2 = arith.cmpi eq, %v_u16, %r_u16 : i64
    %m3 = arith.cmpi eq, %v_u32, %r_u32 : i64
    %all = arith.andi %m1, %m2 : i1
    %all2 = arith.andi %all, %m3 : i1
    %result = arith.extui %all2 : i1 to i64
    eco.dbg %result : i64
    // CHECK: 1

    %zero = arith.constant 0 : i64
    return %zero : i64
  }
}
