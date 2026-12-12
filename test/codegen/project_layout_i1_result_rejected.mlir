// RUN: not %ecoc %s -emit=mlir 2>&1 | %FileCheck %s
//
// JVM_CGEN_009: a Bool field is boxed: a projection with a `layout` never yields i1 (it reads
// !eco.value and unboxes).

module {
  func.func @bad(%v: !eco.value) -> i1 {
    %x = eco.project.custom %v[0] <{layout = array<i8: 0>}> : !eco.value -> i1
    return %x : i1
  }
}

// CHECK: error: 'eco.project.custom' op has i1 result with a layout
