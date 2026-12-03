// RUN: %ecoc %s -emit=jit 2>&1 | %FileCheck %s
//
// eco.span.alloc of 0 bytes returns the Empty constant (elm_alloc_bytebuffer(0)),
// whose cursor is empty. eco.span.finish right after it, with no writes, lowers
// to nothing (SPAN_003). The buffer has length 0 and a zero-byte require on
// its cursor passes, a one-byte one fails.

// CHECK: [eco.dbg] 0
// CHECK: [eco.dbg] 1
// CHECK: [eco.dbg] 0

module {
  func.func @main() -> i64 {
    %size = arith.constant 0 : i32
    %buffer, %cursor = eco.span.alloc %size : i32 -> !eco.value, !eco.span.cursor<bytes, u8>
    eco.span.finish %buffer, %cursor : !eco.value, !eco.span.cursor<bytes, u8>

    %len = eco.span.length bytes %buffer : !eco.value -> i32
    %len64 = arith.extui %len : i32 to i64
    eco.dbg %len64 : i64

    %r = eco.span.cursor %buffer : !eco.value -> !eco.span.cursor<bytes, u8>
    %z = arith.constant 0 : i32
    %one = arith.constant 1 : i32
    %ok0 = eco.span.require %r, %z : !eco.span.cursor<bytes, u8>, i32
    %ok1 = eco.span.require %r, %one : !eco.span.cursor<bytes, u8>, i32
    %i0 = arith.extui %ok0 : i1 to i64
    %i1 = arith.extui %ok1 : i1 to i64
    eco.dbg %i0 : i64
    eco.dbg %i1 : i64

    %zero = arith.constant 0 : i64
    return %zero : i64
  }
}
