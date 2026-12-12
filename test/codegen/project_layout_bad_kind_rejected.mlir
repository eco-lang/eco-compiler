// RUN: not %ecoc %s -emit=mlir 2>&1 | %FileCheck %s
//
// JVM_CGEN_009: every entry of a projection's `layout` is a slot kind, 0 to 3.

module {
  func.func @bad(%v: !eco.value) -> !eco.value {
    %x = eco.project.tuple3 %v[0] <{layout = array<i8: 0, 4, 0>}> : !eco.value -> !eco.value
    return %x : !eco.value
  }
}

// CHECK: error: 'eco.project.tuple3' op layout[1] = 4 is not a kind (0..3)
