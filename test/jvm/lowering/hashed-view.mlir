// A hash_slot construct and its eco.hashed.view (HEAP_090/091 on the JVM, phase 5 H10): the constructor
// is an instance of the generated eco/program/shapes/<Layout>$H, a subclass of its layout class (a runtime
// class for C:OJ, the program's own non-final class for C:OJO2) implementing eco.runtime.HashSlot. Shown:
// the view's stored hash equals the walker's hash of the same value built without a slot; eco.hashed.value
// gives the object back, which projections still read (its layout class's checkcast); a top-level hash of
// it reads its slot; a nested slotted object hashes as an unslotted one; == of the object and the plain
// value. Then, JVM only (eco/system kernels, which `ecoc -emit=jit` does not link): FNV.hashed of the
// slotted object again (from its slot), a Hashed Int's raw value and stored hash, and == of a view and a
// wrapper. The first ten numbers are native's (`ecoc -emit=jit` of this file without the kernel part,
// 2026-12-13); the last four are the same numbers (2162937790 above; -12's Int hash 1741852376 is
// hash-mix.mlir's) and True.
// CHECK: [eco.dbg] 2162937790
// CHECK: [eco.dbg] 2162937790
// CHECK: [eco.dbg] -12
// CHECK: [eco.dbg] 2162937790
// CHECK: [eco.dbg] 175632152
// CHECK: [eco.dbg] 175632152
// CHECK: [eco.dbg] 113501620
// CHECK: [eco.dbg] 113501620
// CHECK: [eco.dbg] -12
// CHECK: [eco.dbg] 1
// CHECK: [eco.dbg] 2162937790
// CHECK: [eco.dbg] -12
// CHECK: [eco.dbg] 1741852376
// CHECK: [eco.dbg] 1
module {
  func.func private @Eco_Kernel_FNV_hashed(%a: !eco.value) -> !eco.value attributes {is_kernel = true}
  func.func private @Eco_Kernel_FNV_hashed_Int(%a: i64) -> !eco.value attributes {is_kernel = true}
  func.func @main() -> i64 {
    %z0 = arith.constant 0 : i64
    %k = arith.constant -12 : i64
    %s = eco.string_literal "mono" : !eco.value
    %e = eco.constant Empty : !eco.value
    %o = "eco.construct.custom"(%s, %k) {tag = 3 : i64, size = 2 : i64, slot_kinds = array<i8: 0, 1>, hash_slot} : (!eco.value, i64) -> !eco.value
    %v = eco.hashed.view %o, %z0 : !eco.value, i64 -> !eco.value
    %p = "eco.construct.custom"(%s, %k) {tag = 3 : i64, size = 2 : i64, slot_kinds = array<i8: 0, 1>} : (!eco.value, i64) -> !eco.value
    %hv = eco.hash %v <{kind = "hashed"}> : !eco.value -> i64
    %hp = eco.hash %p <{kind = "value"}> : !eco.value -> i64
    %back = eco.hashed.value %v : !eco.value -> !eco.value
    %f1 = "eco.project.custom"(%back) {field_index = 1 : i64} : (!eco.value) -> i64
    %ho = eco.hash %back <{kind = "value"}> : !eco.value -> i64
    eco.dbg %hv, %hp, %f1, %ho : i64, i64, i64, i64
    %w = "eco.construct.custom"(%s, %k, %e, %v) {tag = 5 : i64, size = 4 : i64, slot_kinds = array<i8: 0, 1, 0, 0>, hash_slot} : (!eco.value, i64, !eco.value, !eco.value) -> !eco.value
    %wv = eco.hashed.view %w, %z0 : !eco.value, i64 -> !eco.value
    %wp = "eco.construct.custom"(%s, %k, %e, %v) {tag = 5 : i64, size = 4 : i64, slot_kinds = array<i8: 0, 1, 0, 0>} : (!eco.value, i64, !eco.value, !eco.value) -> !eco.value
    %hwv = eco.hash %wv <{kind = "hashed"}> : !eco.value -> i64
    %hwp = eco.hash %wp <{kind = "value"}> : !eco.value -> i64
    %wb = eco.hashed.value %wv : !eco.value -> !eco.value
    %t1 = "eco.construct.tuple2"(%wb, %e) {unboxed_bitmap = 0 : i64} : (!eco.value, !eco.value) -> !eco.value
    %t2 = "eco.construct.tuple2"(%wp, %e) {unboxed_bitmap = 0 : i64} : (!eco.value, !eco.value) -> !eco.value
    %ht1 = eco.hash %t1 <{kind = "value"}> : !eco.value -> i64
    %ht2 = eco.hash %t2 <{kind = "value"}> : !eco.value -> i64
    %wf = "eco.project.custom"(%wb) {field_index = 1 : i64} : (!eco.value) -> i64
    eco.dbg %hwv, %hwp, %ht1, %ht2, %wf : i64, i64, i64, i64, i64
    %r = eco.hashed.value %wv : !eco.value -> !eco.value
    %eq = "eco.value.eq"(%r, %wp) : (!eco.value, !eco.value) -> i1
    %eq64 = arith.extui %eq : i1 to i64
    eco.dbg %eq64 : i64
    // JVM only (eco/system kernels; the numbers are the native ones above and in hash-mix.mlir):
    // Hash.hashed of the slotted object again (FNV.hashed reads its slot), a Hashed Int's raw value and
    // stored hash, and == of a view and a wrapper of equal values.
    %again = "eco.call"(%back) {callee = @Eco_Kernel_FNV_hashed} : (!eco.value) -> !eco.value
    %ha = eco.hash %again <{kind = "hashed"}> : !eco.value -> i64
    %hi = "eco.call"(%k) {callee = @Eco_Kernel_FNV_hashed_Int} : (i64) -> !eco.value
    %raw = eco.hashed.value %hi : !eco.value -> i64
    %hih = eco.hash %hi <{kind = "hashed"}> : !eco.value -> i64
    %wrap = "eco.call"(%wp) {callee = @Eco_Kernel_FNV_hashed} : (!eco.value) -> !eco.value
    %veq = "eco.value.eq"(%wv, %wrap) : (!eco.value, !eco.value) -> i1
    %veq64 = arith.extui %veq : i1 to i64
    eco.dbg %ha, %raw, %hih, %veq64 : i64, i64, i64, i64
    %z = arith.constant 0 : i64
    return %z : i64
  }
}
