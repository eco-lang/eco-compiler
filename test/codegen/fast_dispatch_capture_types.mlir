// RUN: %ecoc %s -emit=mlir-llvm 2>&1 | %FileCheck %s
// RUN: %ecoc %s -emit=jit 2>&1 | %FileCheck %s --check-prefix=JIT
//
// A call of a known evaluator through a closure loads each capture with the type of the parameter it
// is passed to: a heap value as ptr<1>, a Char as i32, a Float as f64 and an Int as i64
// (plans/spooky-relation-cures.md step 15). The type of the call is then that of the function. With a
// heap value or a Char passed as i64 it was not, and EcoSymbolGraph counted @lam$cap as used in an
// unknown way, which changed the code of every caller of it.
//
// CHECK-LABEL: llvm.func @consume(
// CHECK: llvm.load {{.*}} -> !llvm.ptr<1>
// CHECK: llvm.trunc {{.*}} : i64 to i32
// CHECK: llvm.bitcast {{.*}} : i64 to f64
// CHECK: llvm.call {{.*}} : !llvm.ptr, (!llvm.ptr<1>, i32, f64, i64, i64) -> i64
//
// JIT: [eco.dbg] [1]
// JIT: [eco.dbg] 'a'
// JIT: [eco.dbg] 2.5
// JIT: [eco.dbg] 12

module {
  func.func private @lam$cap(%xs: !eco.value, %c: i32, %f: f64, %i: i64, %y: i64) -> i64 {
    eco.dbg %xs : !eco.value
    eco.dbg %c : i32
    eco.dbg %f : f64
    %r = eco.int.add %i, %y : i64
    eco.return %r : i64
  }

  func.func @consume(%pap: !eco.value, %y: i64) -> i64 {
    %r = "eco.papExtend"(%pap, %y) {
      remaining_arity = 1 : i64,
      slot_kinds = array<i8: 1>,
      _call_kind = "singleton_fast",
      _fast_evaluator = @lam$cap,
      _capture_abi = [!eco.value, i32, f64, i64]
    } : (!eco.value, i64) -> i64
    eco.return %r : i64
  }

  func.func @main() -> i64 {
    %c1 = arith.constant 1 : i64
    %e = eco.constant Empty : !eco.value
    %xs = eco.construct.list %c1, %e <head_unboxed = true, head_kind = 1> : i64, !eco.value -> !eco.value
    %a = arith.constant 97 : i32
    %f = arith.constant 2.5 : f64
    %c7 = arith.constant 7 : i64
    %c5 = arith.constant 5 : i64
    %pap = "eco.papCreate"(%xs, %a, %f, %c7) {
      function = @lam$cap,
      _fast_evaluator = @lam$cap,
      arity = 5 : i64,
      num_captured = 4 : i64,
      slot_kinds = array<i8: 0, 3, 2, 1>
    } : (!eco.value, i32, f64, i64) -> !eco.value
    %r = func.call @consume(%pap, %c5) : (!eco.value, i64) -> i64
    eco.dbg %r : i64
    %z = arith.constant 0 : i64
    return %z : i64
  }
}
