// RUN: %ecoc %s -emit=llvm -opt 2>&1 | %FileCheck %s --check-prefix=IR
// RUN: %ecoc %s -emit=jit 2>&1 | %FileCheck %s --check-prefix=JIT
//
// plans/eco-span-04, inline follow-up: String.foldl over a UTF-8 view (a cold form, whose data pointer
// comes from eco_string_data) with a callback that cannot collect. SpanGCSafety rebuilds the cursor
// around the call (cursor_offsets before, cursor_rebase after), but the callback is stamped GC-free
// (CGEN_072), so expandStringDataMarkers reuses the data read taken for the offsets and the rebuild folds
// away: eco_string_data is called per leaf, at the cursor's creation, not twice per code point, and the
// u8 loop (the callback inlined, no call left) vectorizes.
// span_string_inline_shape_data.mlir pins the other side: across a call that may collect, the read is
// taken again.
// The vectorized loop is the check: a data read left in the loop is a call, which blocks vectorization
// (this harness's CHECK-NOT is over the whole output, so it cannot scope a check to the loop).
// IR: vector.body:
// JIT: [eco.dbg] 300

module {
  func.func @add(%c: i32, %acc: i64) -> i64 {
    %c64 = arith.extui %c : i32 to i64
    %r = arith.addi %acc, %c64 : i64
    return %r : i64
  }
  func.func @main() -> i64 {
    %i0 = arith.constant 0 : i64
    %i1 = arith.constant 1 : i64
    %i4 = arith.constant 4 : i64
    // "dddd" as a UTF-8 view: an extract of the ASCII literal (a UTF-8 form, read through a u8 cursor), viewed
    // from its second byte.
    %src = eco.string_literal "xdddddx" : !eco.value
    %c0 = eco.span.cursor %src : !eco.value -> !eco.span.cursor<string, u8>
    %leaf, %c1 = eco.span.extract %src, %c0, %i4 : i64 -> !eco.value, !eco.span.cursor<string, u8>
    %b0 = eco.span.cursor %leaf : !eco.value -> !eco.span.cursor<string, u8>
    %b1 = eco.span.advance %b0, %i1 : !eco.span.cursor<string, u8>, i64
    %i3 = arith.constant 3 : i64
    %view, %bc = eco.span.view %leaf, %b1, %i3 : i64 -> !eco.value, !eco.span.cursor<string, u8>
    %f = "eco.papCreate"() <{arity = 2 : i64, function = @add, num_captured = 0 : i64, _result_kind = 1 : i8}> : () -> !eco.value
    %r = "eco.string.foldl"(%f, %i0, %view) <{callee = @add, result_kind = 1 : i64}> : (!eco.value, i64, !eco.value) -> i64
    %r2 = arith.addi %r, %i0 : i64
    eco.dbg %r2 : i64
    return %i0 : i64
  }
}
