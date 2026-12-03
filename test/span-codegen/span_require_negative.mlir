// RUN: %ecoc %s -emit=jit 2>&1 | %FileCheck %s
//
// span_require_zero.mlir and span_require_fail.mlir are the controls.
//
// eco.span.require compares unsigned, in 64 bits (BFOPS_013). The require op
// it replaced computed end = GEP(ptr, len) with len a signed i32, so a
// negative length put the "end" BEFORE the cursor and the check passed; a read
// guarded by it then read with that length (this fixture was XFAIL until
// plans/eco-span-01). Now an i32 count of -1 is zero-extended to 2^32 - 1,
// which no buffer has. span_require_huge.mlir checks an i64 count of 2^32 + 4.
//
// The correct result: requiring -1 bytes fails (0).
//
// CHECK: [eco.dbg] 0

module {
  func.func @main() -> i64 {
    %size = arith.constant 4 : i32
    %buffer, %unused = eco.span.alloc %size : i32 -> !eco.value, !eco.span.cursor<bytes, u8>
    %cursor = eco.span.cursor %buffer : !eco.value -> !eco.span.cursor<bytes, u8>

    %neg = arith.constant -1 : i32
    %ok = eco.span.require %cursor, %neg : !eco.span.cursor<bytes, u8>, i32

    %ok_int = arith.extui %ok : i1 to i64
    eco.dbg %ok_int : i64

    %zero = arith.constant 0 : i64
    return %zero : i64
  }
}
