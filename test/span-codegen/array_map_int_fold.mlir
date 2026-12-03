// RUN: %ecoc %s -emit=llvm -opt 2>&1 | %FileCheck %s
//
// plans/eco-span-03 P3.6/P3.7: Array.map (\x -> x * 2 + 1) over an Array Int, as the
// eco.array.template EcoSpanTemplate expands. The callback is GC-free, so after
// EcoGcFreePropagation, RS4GC and -O3 with the host target:
//   - the re-resolve after the callback keeps the previous base
//     (expandReresolveMarkers), so the loop does no forwarding check per element;
//   - the input load stays `noalias` with the stores into the new array (its alias
//     scope, restored after RS4GC), so the loop vectorizes;
//   - the vectorized body holds no call, so no statepoint: the only one is the
//     allocation's, before the loop.

// CHECK-LABEL: define {{.*}} @map_it(
// CHECK: gc.statepoint{{.*}}@eco_array_builder_alloc
// CHECK: llvm.experimental.noalias.scope.decl
// CHECK: load <{{[0-9]+}} x i64>{{.*}}!noalias
// CHECK: store <{{[0-9]+}} x i64>{{.*}}!alias.scope
// CHECK: call void @eco_array_builder_finish
// CHECK: ret

module {
  func.func @twice_plus1(%x: i64) -> i64 {
    %c2 = arith.constant 2 : i64
    %c1 = arith.constant 1 : i64
    %m = arith.muli %x, %c2 : i64
    %r = arith.addi %m, %c1 : i64
    return %r : i64
  }
  func.func @map_it(%f: !eco.value, %arr: !eco.value) -> !eco.value {
    %r = "eco.array.template"(%f, %arr) {kind = 0 : i64, num_args = 1 : i64, elem_kind = 1 : i64, result_kind = 1 : i64, callee = @twice_plus1} : (!eco.value, !eco.value) -> !eco.value
    return %r : !eco.value
  }
  func.func @main() -> i64 {
    %z = arith.constant 0 : i64
    return %z : i64
  }
}
