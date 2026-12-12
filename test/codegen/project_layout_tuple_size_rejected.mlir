// RUN: not %ecoc %s -emit=mlir 2>&1 | %FileCheck %s
//
// JVM_CGEN_009: a pair projection's `layout` has exactly two entries.

module {
  func.func @bad(%v: !eco.value) -> !eco.value {
    %x = eco.project.tuple2 %v[0] <{layout = array<i8: 0, 0, 0>}> : !eco.value -> !eco.value
    return %x : !eco.value
  }
}

// CHECK: error: 'eco.project.tuple2' op layout has 3 entries; expected exactly 2
