// RUN: %ecoc %s -emit=llvm -opt 2>&1 | %FileCheck %s
//
// plans/eco-span-03 P3.6/P3.7: a template whose callback allocates (a String per
// element) keeps the callback's statepoint in the loop, and resolves the arrays
// again after it, since a GC may have run: expandReresolveMarkers turns the
// re-resolve into the relocated array value itself (no forwarding check since
// plans/native-perf-gaps-from-jvm-study.md P6.3; RS4GC relocates the base).

// CHECK-LABEL: define {{.*}} @map_alloc(
// CHECK: gc.statepoint{{.*}}@eco_array_builder_alloc
// CHECK: gc.statepoint{{.*}}@bang
// CHECK-NOT: eco.isfwd
// CHECK: call void @eco_array_builder_finish

module {
  func.func @bang(%s: !eco.value) -> !eco.value {
    %b = eco.string_literal "!" : !eco.value
    %r = eco.string.append %s, %b : !eco.value
    return %r : !eco.value
  }
  func.func @map_alloc(%f: !eco.value, %arr: !eco.value) -> !eco.value {
    %r = "eco.array.map"(%f, %arr) {elem_kind = 0 : i64, result_kind = 0 : i64, callee = @bang} : (!eco.value, !eco.value) -> !eco.value
    return %r : !eco.value
  }
  func.func @main() -> i64 {
    %z = arith.constant 0 : i64
    return %z : i64
  }
}
