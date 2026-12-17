// RUN: not env ECO_RUNNER_FLAGS=--speculate=maybe %ecoc %s -emit=jit 2>&1 | %FileCheck %s --check-prefix=FLAGS
// RUN: not env ECO_RUN_SPECULATE=maybe %ecoc %s -emit=jit 2>&1 | %FileCheck %s --check-prefix=ENV
// UNSETENV: ECO_RUNNER_FLAGS ECO_RUN_SPECULATE
//
// The speculation switches take off, plan or refs only (plans/eco-run-jit-06-speculative-lowering.md,
// Design 11): a bad ECO_RUNNER_FLAGS --speculate= value is refused naming the variable, and a
// bad ECO_RUN_SPECULATE fails the load naming the variable and the value.
//
// FLAGS: ECO_RUNNER_FLAGS: --speculate expects off, plan or refs
// ENV: ECO_RUN_SPECULATE: expected off, plan or refs, got 'maybe'

module {
  func.func @main() -> i64 {
    %z = arith.constant 0 : i64
    return %z : i64
  }
}
