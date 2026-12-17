// eco-run crash fixture (plans/eco-run-jit-15-tooling-and-release.md): main calls
// Crash_outer, which calls Crash_null, which loads through a null pointer. Run at -O0 so the
// volatile load stays where it is.
module {
  func.func @Crash_null(%x: i64) -> i64 {
    %p = llvm.mlir.zero : !llvm.ptr
    %v = llvm.load volatile %p : !llvm.ptr -> i64
    %r = arith.addi %v, %x : i64
    return %r : i64
  }
  func.func @Crash_outer(%x: i64) -> i64 {
    %r = func.call @Crash_null(%x) : (i64) -> i64
    %one = arith.constant 1 : i64
    %s = arith.addi %r, %one : i64
    return %s : i64
  }
  func.func @main() -> i64 {
    %c = arith.constant 7 : i64
    %r = func.call @Crash_outer(%c) : (i64) -> i64
    return %r : i64
  }
}
