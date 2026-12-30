// RUN: %ecoc %s -emit=jit 2>&1 | %FileCheck %s
//
// JVM_CGEN_009: a `case` on a value built just above it, `Pair 30 12` of
// `type T = Lone Float | Pair Int Int`. The branch for `Lone` reads the value with `Lone`'s layout,
// which is not the layout of the construct. The branch never runs, and the verifier accepts it. The
// other branch reads the value that was built.

module {
  func.func @main() -> i64 {
    %a = arith.constant 30 : i64
    %b = arith.constant 12 : i64
    %v = eco.construct.custom(%a, %b) <{size = 2 : i64, tag = 1 : i64, constructor = "Pair", slot_kinds = array<i8: 1, 1>}> : (i64, i64) -> !eco.value
    %r = eco.case %v : !eco.value [0, 1] -> (i64) {case_kind = "ctor"} {
      %n = eco.project.custom %v[0] <{layout = array<i8: 2>}> : !eco.value -> f64
      %m = eco.float.round %n : f64 -> i64
      eco.yield %m : i64
    }, {
      %x = eco.project.custom %v[0] <{layout = array<i8: 1, 1>}> : !eco.value -> i64
      %y = eco.project.custom %v[1] <{layout = array<i8: 1, 1>}> : !eco.value -> i64
      %s = eco.int.add %x, %y : i64
      eco.yield %s : i64
    }
    eco.dbg %r : i64
    // CHECK: [eco.dbg] 42
    %zero = arith.constant 0 : i64
    return %zero : i64
  }
}
