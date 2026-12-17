// RUN: %ecoc %s -emit=jit --exe-reachability 2>&1 | %FileCheck %s
//
// The JIT is closed world (CGEN_081, plans/eco-run-jit-05-lazy-engine.md): it lowers with
// reachability and internalization rooted at main and __eco_init_globals, as an executable, so
// --exe-reachability with -emit=jit runs (it was refused while the JIT's packed wrappers needed
// open-world functions). The dead function is erased; main still runs and returns its result.
//
// CHECK: main() returned: 42
// CHECK: JIT execution completed successfully

module {
  func.func @dead() -> i64 {
    %z = arith.constant 7 : i64
    return %z : i64
  }
  func.func @main() -> i64 {
    %r = arith.constant 42 : i64
    return %r : i64
  }
}
