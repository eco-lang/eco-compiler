// RUN: not %ecoc %s -emit=mlir 2>&1 | %FileCheck %s
//
// JVM_CGEN_009: the kind at the projected index of a projection's `layout` must be the result
// type's (i64 1, f64 2, i32 3, else 0). Slot 1 is boxed here, but the projection reads it as i64.

module {
  func.func @bad(%r: !eco.value) -> i64 {
    %x = eco.project.record %r[1] <{layout = array<i8: 1, 0>}> : !eco.value -> i64
    return %x : i64
  }
}

// CHECK: error: 'eco.project.record' op layout[1] = 0 does not match result type 'i64' (kind 1)
