// eco-run crash fixture (plans/eco-run-jit-15-tooling-and-release.md, review R1 and R2): the
// global initialiser calls Crash_null, which loads through a null pointer, before main. Run at
// -O0 so the volatile load stays where it is.
module {
  func.func @Crash_null(%x: i64) -> i64 {
    %p = llvm.mlir.zero : !llvm.ptr
    %v = llvm.load volatile %p : !llvm.ptr -> i64
    %r = arith.addi %v, %x : i64
    return %r : i64
  }
  func.func @__eco_init_globals() {
    %c = arith.constant 7 : i64
    %r = func.call @Crash_null(%c) : (i64) -> i64
    return
  }
  func.func @main() -> i64 {
    %c = arith.constant 7 : i64
    return %c : i64
  }
}
