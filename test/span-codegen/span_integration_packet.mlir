// RUN: %ecoc %s -emit=jit 2>&1 | %FileCheck %s
//
// Test encode/decode full packet structure:
// [version: u8] [flags: u8] [payload_len: u16] [payload: bytes] [checksum: u32]

module {
  func.func @main() -> i64 {
    // Encode packet
    %size = arith.constant 32 : i32
    %buffer, %c0 = eco.span.alloc %size : i32 -> !eco.value, !eco.span.cursor<bytes, u8>

    // Write header
    %version = arith.constant 1 : i64
    %c1 = eco.span.write %buffer, %c0, %version : i64, !eco.span.cursor<bytes, u8>

    %flags = arith.constant 0x42 : i64
    %c2 = eco.span.write %buffer, %c1, %flags : i64, !eco.span.cursor<bytes, u8>

    %payload_len = arith.constant 4 : i64
    %c3 = eco.span.write_scalar %buffer, %c2, %payload_len u16 (be) : i64 -> !eco.span.cursor<bytes, u8>

    // Write 4-byte payload
    %p1 = arith.constant 0xDE : i64
    %c4 = eco.span.write %buffer, %c3, %p1 : i64, !eco.span.cursor<bytes, u8>
    %p2 = arith.constant 0xAD : i64
    %c5 = eco.span.write %buffer, %c4, %p2 : i64, !eco.span.cursor<bytes, u8>
    %p3 = arith.constant 0xBE : i64
    %c6 = eco.span.write %buffer, %c5, %p3 : i64, !eco.span.cursor<bytes, u8>
    %p4 = arith.constant 0xEF : i64
    %c7 = eco.span.write %buffer, %c6, %p4 : i64, !eco.span.cursor<bytes, u8>

    // Write checksum
    %checksum = arith.constant 0x12345678 : i64
    %c8 = eco.span.write_scalar %buffer, %c7, %checksum u32 (be) : i64 -> !eco.span.cursor<bytes, u8>

    // Decode packet
    %rc0 = eco.span.cursor %buffer : !eco.value -> !eco.span.cursor<bytes, u8>
    %r_version, %rc1 = eco.span.read %buffer, %rc0 : i64, !eco.span.cursor<bytes, u8>
    %r_flags, %rc2 = eco.span.read %buffer, %rc1 : i64, !eco.span.cursor<bytes, u8>
    %r_payload_len, %rc3 = eco.span.read_scalar %buffer, %rc2 u16 (be) : i64, !eco.span.cursor<bytes, u8>

    // Read payload bytes
    %rp1, %rc4 = eco.span.read %buffer, %rc3 : i64, !eco.span.cursor<bytes, u8>
    %rp2, %rc5 = eco.span.read %buffer, %rc4 : i64, !eco.span.cursor<bytes, u8>
    %rp3, %rc6 = eco.span.read %buffer, %rc5 : i64, !eco.span.cursor<bytes, u8>
    %rp4, %rc7 = eco.span.read %buffer, %rc6 : i64, !eco.span.cursor<bytes, u8>

    %r_checksum, %rc8 = eco.span.read_scalar %buffer, %rc7 u32 (be) : i64, !eco.span.cursor<bytes, u8>

    eco.dbg %r_version : i64
    // CHECK: 1
    eco.dbg %r_flags : i64
    // CHECK: 66
    eco.dbg %r_payload_len : i64
    // CHECK: 4
    eco.dbg %r_checksum : i64
    // CHECK: 305419896

    %zero = arith.constant 0 : i64
    return %zero : i64
  }
}
