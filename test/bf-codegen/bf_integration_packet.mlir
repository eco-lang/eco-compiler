// RUN: %ecoc %s -emit=jit 2>&1 | %FileCheck %s
//
// Test encode/decode full packet structure:
// [version: u8] [flags: u8] [payload_len: u16] [payload: bytes] [checksum: u32]

module {
  func.func @main() -> i64 {
    // Encode packet
    %size = arith.constant 32 : i32
    %buffer = eco.bf.alloc %size : !eco.value
    %c0 = eco.bf.cursor.init %buffer : !eco.value -> !eco.bf.cursor

    // Write header
    %version = arith.constant 1 : i64
    %c1 = eco.bf.write.u8 %c0, %version : !eco.bf.cursor

    %flags = arith.constant 0x42 : i64
    %c2 = eco.bf.write.u8 %c1, %flags : !eco.bf.cursor

    %payload_len = arith.constant 4 : i64
    %c3 = eco.bf.write.u16 %c2, %payload_len (be) : !eco.bf.cursor

    // Write 4-byte payload
    %p1 = arith.constant 0xDE : i64
    %c4 = eco.bf.write.u8 %c3, %p1 : !eco.bf.cursor
    %p2 = arith.constant 0xAD : i64
    %c5 = eco.bf.write.u8 %c4, %p2 : !eco.bf.cursor
    %p3 = arith.constant 0xBE : i64
    %c6 = eco.bf.write.u8 %c5, %p3 : !eco.bf.cursor
    %p4 = arith.constant 0xEF : i64
    %c7 = eco.bf.write.u8 %c6, %p4 : !eco.bf.cursor

    // Write checksum
    %checksum = arith.constant 0x12345678 : i64
    %c8 = eco.bf.write.u32 %c7, %checksum (be) : !eco.bf.cursor

    // Decode packet
    %rc0 = eco.bf.decoder.cursor.init %buffer : !eco.value -> !eco.bf.cursor
    %r_version, %rc1 = eco.bf.read.u8 %rc0 : i64, !eco.bf.cursor
    %r_flags, %rc2 = eco.bf.read.u8 %rc1 : i64, !eco.bf.cursor
    %r_payload_len, %rc3 = eco.bf.read.u16 %rc2 (be) : i64, !eco.bf.cursor

    // Read payload bytes
    %rp1, %rc4 = eco.bf.read.u8 %rc3 : i64, !eco.bf.cursor
    %rp2, %rc5 = eco.bf.read.u8 %rc4 : i64, !eco.bf.cursor
    %rp3, %rc6 = eco.bf.read.u8 %rc5 : i64, !eco.bf.cursor
    %rp4, %rc7 = eco.bf.read.u8 %rc6 : i64, !eco.bf.cursor

    %r_checksum, %rc8 = eco.bf.read.u32 %rc7 (be) : i64, !eco.bf.cursor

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
