// RUN: %ecoc %s -emit=jit 2>&1 | %FileCheck %s
//
// eco.span.require takes the untruncated i64 length read from the data
// (BFOPS_013, plans/eco-span-01 D4). Before, the emitter truncated the length
// to i32 first, so 2^32 + 4 became 4 and passed on a 16-byte buffer, where Elm
// under JS gives Nothing. The i64 count must fail; 4 and 16 pass, 17 fails.

// CHECK: [eco.dbg] 0
// CHECK: [eco.dbg] 1
// CHECK: [eco.dbg] 1
// CHECK: [eco.dbg] 0

module {
  func.func @main() -> i64 {
    %size = arith.constant 16 : i32
    %buffer, %unused = eco.span.alloc %size : i32 -> !eco.value, !eco.span.cursor<bytes, u8>
    %cursor = eco.span.cursor %buffer : !eco.value -> !eco.span.cursor<bytes, u8>

    %huge = arith.constant 4294967300 : i64
    %four = arith.constant 4 : i64
    %sixteen = arith.constant 16 : i64
    %seventeen = arith.constant 17 : i64
    %ok0 = eco.span.require %cursor, %huge : !eco.span.cursor<bytes, u8>, i64
    %ok1 = eco.span.require %cursor, %four : !eco.span.cursor<bytes, u8>, i64
    %ok2 = eco.span.require %cursor, %sixteen : !eco.span.cursor<bytes, u8>, i64
    %ok3 = eco.span.require %cursor, %seventeen : !eco.span.cursor<bytes, u8>, i64
    %i0 = arith.extui %ok0 : i1 to i64
    %i1 = arith.extui %ok1 : i1 to i64
    %i2 = arith.extui %ok2 : i1 to i64
    %i3 = arith.extui %ok3 : i1 to i64
    eco.dbg %i0 : i64
    eco.dbg %i1 : i64
    eco.dbg %i2 : i64
    eco.dbg %i3 : i64

    %zero = arith.constant 0 : i64
    return %zero : i64
  }
}
