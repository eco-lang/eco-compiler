// RUN: not env ECO_RUNNER_FLAGS=--split=4 %ecoc %s -emit=jit 2>&1 | %FileCheck %s
//
// ECO_RUNNER_FLAGS takes only the engine flags of eco-run's spelling (-O0..-O3, --eager,
// --jit-threads=<n>; plans/eco-run-jit-05-lazy-engine.md, Design 16): the eager draft's
// --split is refused, naming the variable and the flag.
//
// CHECK: ECO_RUNNER_FLAGS: unknown flag '--split=4'

module {
  func.func @main() -> i64 {
    %z = arith.constant 0 : i64
    return %z : i64
  }
}
