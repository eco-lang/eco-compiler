// RUN: not %ecoc %s -emit=mlir 2>&1 | %FileCheck %s
//
// JVM_CGEN_009: in the block of the construct that defines its operand, a constructor projection's
// `layout` equals the construct's slot kinds. Here the constructor holds (Int, Int) and the
// projection claims (Int, Float); the projected slot itself agrees. In a branch such a difference
// is allowed: see project_layout_other_constructor_jit.mlir.

module {
  func.func @bad(%n: i64) -> i64 {
    %v = eco.construct.custom(%n, %n) <{size = 2 : i64, tag = 1 : i64, constructor = "Pair", slot_kinds = array<i8: 1, 1>}> : (i64, i64) -> !eco.value
    %x = eco.project.custom %v[0] <{layout = array<i8: 1, 2>}> : !eco.value -> i64
    return %x : i64
  }
}

// CHECK: error: 'eco.project.custom' op layout differs from the slot kinds of the construct
