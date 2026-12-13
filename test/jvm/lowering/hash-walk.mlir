// eco.hash.walk (two results: the state and the items left, JVM phase 5 H10; EcoToJvmHash.cpp) in the
// typed hash of a record { xs : List Int, n : Int } whose list has 300 elements: the walk spends the
// 256 items and more (the record's own item for the field makes them negative, so the unpacking must
// be an arithmetic shift), and the next field is then skipped through arith.select, as the walker
// skips it. Printed: the chain's hash, the walker's hash of the same record (equal, CGEN_095), the
// items after the field (negative) and a walk at depth 15 of a nested pair (the depth bound). Every
// number is native's: `ecoc -emit=jit` of this file (2026-12-13).
// CHECK: [eco.dbg] 2557986014
// CHECK: [eco.dbg] 2557986014
// CHECK: [eco.dbg] -1
// CHECK: [eco.dbg] 1941765331
// CHECK: [eco.dbg] 256
module {
  func.func @ints(%n: i64) -> !eco.value {
    %z = arith.constant 0 : i64
    %one = arith.constant 1 : i64
    %nil = eco.constant Empty : !eco.value
    %r = scf.for %i = %z to %n step %one iter_args(%acc = %nil) -> (!eco.value) : i64 {
      %v = arith.subi %i, %n : i64
      %c = "eco.construct.list"(%v, %acc) {head_kind = 1 : i64, head_unboxed = true} : (i64, !eco.value) -> !eco.value
      scf.yield %c : !eco.value
    }
    return %r : !eco.value
  }

  func.func @main() -> i64 {
    %off = arith.constant 2166136261 : i64
    %c256 = arith.constant 256 : i64
    %c0 = arith.constant 0 : i64
    %c1 = arith.constant 1 : i64
    %n300 = arith.constant 300 : i64
    %k = arith.constant 42 : i64
    %xs = func.call @ints(%n300) : (i64) -> !eco.value
    %m = eco.hash.mix %off, %off <{kind = "marker", marker = 11 : i64}> : i64 -> i64
    %s1, %i1 = eco.hash.walk %m, %c256, %xs <{depth = 1 : i64}> : !eco.value
    %i2 = arith.subi %i1, %c1 : i64
    %live = arith.cmpi sgt, %i2, %c0 : i64
    %s2m = eco.hash.mix %s1, %k <{kind = "int"}> : i64 -> i64
    %s2 = arith.select %live, %s2m, %s1 : i64
    %h = eco.hash.finish %s2 : i64
    %bk = eco.box %k : i64 -> !eco.value
    %rec = "eco.construct.record"(%xs, %bk) {field_count = 2 : i64, slot_kinds = array<i8: 0, 0>} : (!eco.value, !eco.value) -> !eco.value
    %w = eco.hash %rec <{kind = "value"}> : !eco.value -> i64
    %p = "eco.construct.tuple2"(%bk, %xs) {unboxed_bitmap = 0 : i64} : (!eco.value, !eco.value) -> !eco.value
    %d1, %d2 = eco.hash.walk %off, %c256, %p <{depth = 15 : i64}> : !eco.value
    %dh = eco.hash.finish %d1 : i64
    eco.dbg %h, %w, %i2, %dh, %d2 : i64, i64, i64, i64, i64
    %z = arith.constant 0 : i64
    return %z : i64
  }
}
