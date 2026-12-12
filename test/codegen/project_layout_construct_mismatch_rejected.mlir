// RUN: not %ecoc %s -emit=mlir 2>&1 | %FileCheck %s
//
// JVM_CGEN_009: a projection's `layout` equals the slot kinds of the construct that defines its
// operand. Here the record holds (Int, boxed) and the projection claims (Int, Float); the projected
// slot itself agrees.

module {
  func.func @bad(%n: i64, %e: !eco.value) -> i64 {
    %r = eco.construct.record(%n, %e) <{field_count = 2 : i64, slot_kinds = array<i8: 1, 0>}> : (i64, !eco.value) -> !eco.value
    %x = eco.project.record %r[0] <{layout = array<i8: 1, 2>}> : !eco.value -> i64
    return %x : i64
  }
}

// CHECK: error: 'eco.project.record' op layout differs from the slot kinds of the construct
