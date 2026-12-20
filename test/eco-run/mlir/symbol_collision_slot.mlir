// eco-run fixture (plans/eco-run-tiering-12-lazy-cached-startup.md, B2): a program function
// named as another function's slot symbol (__eco_slot.<f>). Start fails with the duplicate
// definition of before, now found by the check that guards the lazily generated names.
module {
  llvm.func @eco_run_test_helper(%x: i64) -> i64 {
    llvm.return %x : i64
  }
  llvm.func @"__eco_slot.eco_run_test_helper"(%x: i64) -> i64 {
    llvm.return %x : i64
  }
  func.func @main() -> i64 {
    %c = llvm.mlir.constant(37 : i64) : i64
    %r = llvm.call @eco_run_test_helper(%c) : (i64) -> i64
    %s = llvm.call @"__eco_slot.eco_run_test_helper"(%r) : (i64) -> i64
    return %s : i64
  }
}
