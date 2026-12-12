// RUN: not %ecoc %s -emit=mlir 2>&1 | %FileCheck %s
//
// JVM_CGEN_009: a projection's `field_index` must lie within its `layout`.

module {
  func.func @bad(%v: !eco.value) -> !eco.value {
    %x = eco.project.custom %v[2] <{layout = array<i8: 0, 0>}> : !eco.value -> !eco.value
    return %x : !eco.value
  }
}

// CHECK: error: 'eco.project.custom' op field_index 2 is outside layout of 2 entries
