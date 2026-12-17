// eco-run crash fixture (plans/eco-run-jit-15-tooling-and-release.md, review R2): the global
// initialiser recurses without bound (no tail call: each level adds one after the call), so the
// program thread's stack overflows before main.
module {
  func.func @Overflow_down(%x: i64) -> i64 {
    %one = arith.constant 1 : i64
    %n = arith.addi %x, %one : i64
    %r = func.call @Overflow_down(%n) : (i64) -> i64
    %s = arith.addi %r, %one : i64
    return %s : i64
  }
  func.func @__eco_init_globals() {
    %z = arith.constant 0 : i64
    %r = func.call @Overflow_down(%z) : (i64) -> i64
    return
  }
  func.func @main() -> i64 {
    %c = arith.constant 7 : i64
    return %c : i64
  }
}
