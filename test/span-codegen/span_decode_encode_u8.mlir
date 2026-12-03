// RUN: %ecoc %s -emit=jit 2>&1 | %FileCheck %s
//
// Test decode then encode: start from known bytes

module {
  func.func @main() -> i64 {
    // Create buffer with known bytes
    %size = arith.constant 4 : i32
    %buffer, %cursor0 = eco.span.alloc %size : i32 -> !eco.value, !eco.span.cursor<bytes, u8>

    // Write original bytes: 0xAA, 0xBB, 0xCC
    %b1 = arith.constant 170 : i64  // 0xAA
    %cursor1 = eco.span.write %buffer, %cursor0, %b1 : i64, !eco.span.cursor<bytes, u8>
    %b2 = arith.constant 187 : i64  // 0xBB
    %cursor2 = eco.span.write %buffer, %cursor1, %b2 : i64, !eco.span.cursor<bytes, u8>
    %b3 = arith.constant 204 : i64  // 0xCC
    %cursor3 = eco.span.write %buffer, %cursor2, %b3 : i64, !eco.span.cursor<bytes, u8>

    // Decode
    %read_cursor0 = eco.span.cursor %buffer : !eco.value -> !eco.span.cursor<bytes, u8>
    %v1, %read_cursor1 = eco.span.read %buffer, %read_cursor0 : i64, !eco.span.cursor<bytes, u8>
    %v2, %read_cursor2 = eco.span.read %buffer, %read_cursor1 : i64, !eco.span.cursor<bytes, u8>
    %v3, %read_cursor3 = eco.span.read %buffer, %read_cursor2 : i64, !eco.span.cursor<bytes, u8>

    // Encode to new buffer
    %new_size = arith.constant 4 : i32
    %new_buffer, %new_cursor0 = eco.span.alloc %new_size : i32 -> !eco.value, !eco.span.cursor<bytes, u8>
    %new_cursor1 = eco.span.write %new_buffer, %new_cursor0, %v1 : i64, !eco.span.cursor<bytes, u8>
    %new_cursor2 = eco.span.write %new_buffer, %new_cursor1, %v2 : i64, !eco.span.cursor<bytes, u8>
    %new_cursor3 = eco.span.write %new_buffer, %new_cursor2, %v3 : i64, !eco.span.cursor<bytes, u8>

    // Verify by reading back
    %verify_cursor0 = eco.span.cursor %new_buffer : !eco.value -> !eco.span.cursor<bytes, u8>
    %r1, %verify_cursor1 = eco.span.read %new_buffer, %verify_cursor0 : i64, !eco.span.cursor<bytes, u8>
    %r2, %verify_cursor2 = eco.span.read %new_buffer, %verify_cursor1 : i64, !eco.span.cursor<bytes, u8>
    %r3, %verify_cursor3 = eco.span.read %new_buffer, %verify_cursor2 : i64, !eco.span.cursor<bytes, u8>

    eco.dbg %r1 : i64
    // CHECK: 170
    eco.dbg %r2 : i64
    // CHECK: 187
    eco.dbg %r3 : i64
    // CHECK: 204

    %zero = arith.constant 0 : i64
    return %zero : i64
  }
}
