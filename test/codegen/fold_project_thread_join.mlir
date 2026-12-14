// RUN: %ecoc %s -emit=llvm 2>&1 | %FileCheck %s
// RUN: env ECO_MLIR_THREAD_JOINS=0 %ecoc %s -emit=llvm 2>&1 | %FileCheck %s --check-prefix=OFF
//
// EcoFoldProject threads a join (plans/native-perf-gaps-from-jvm-study.md P5.2): a `Maybe` built in the branches
// of an `scf.if` and matched right after it (`case (if c then Just x else Nothing) of`) reads its tag and field from
// the branches, through extra `scf.if` results, so the `Just` is never allocated and its tag is never loaded. The
// `Nothing` branch yields 0 for the field, which only the `Just` arm reads. With `ECO_MLIR_THREAD_JOINS=0` the
// `Just` is built (`eco_bump_state`) and its tag read.
//
// The test harness reads CHECK-NOT over the whole output (test/CheckPatterns.hpp), where the module declares
// `eco_bump_state`, so the pattern names the call.
// CHECK-LABEL: define i64 @maybeDouble(
// CHECK-NOT: call ptr @eco_bump_state
// CHECK-NOT: eco_get_tag
// CHECK-NOT: call
// CHECK: ret i64
// CHECK-NEXT: }
//
// OFF-LABEL: define i64 @maybeDouble(
// OFF: call ptr @eco_bump_state
// OFF: ret i64

module {
  func.func @maybeDouble(%c: i1, %x: i64) -> i64 {
    %m = scf.if %c -> (!eco.value) {
      %j = eco.construct.custom(%x) <{tag = 0 : i64, size = 1 : i64, slot_kinds = array<i8: 1>}> : (i64) -> !eco.value
      scf.yield %j : !eco.value
    } else {
      %n = eco.constant Empty : !eco.value
      scf.yield %n : !eco.value
    }
    %t = eco.get_tag %m : !eco.value -> i32
    %zero = arith.constant 0 : i32
    %isJust = arith.cmpi eq, %t, %zero : i32
    %r = scf.if %isJust -> (i64) {
      %v = eco.project.custom %m[0] : !eco.value -> i64
      %d = arith.addi %v, %v : i64
      scf.yield %d : i64
    } else {
      %m1 = arith.constant -1 : i64
      scf.yield %m1 : i64
    }
    return %r : i64
  }
}
