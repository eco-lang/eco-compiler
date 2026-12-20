// eco-run fixture (plans/eco-run-tiering-12-lazy-cached-startup.md, B2): a program function
// named as a runtime symbol. The stub symbols are generated lazily now, so start checks the
// program's names against the eagerly defined ones and fails with the duplicate definition of before.
module {
  llvm.func @eco_alloc_int(%x: i64) -> i64 {
    llvm.return %x : i64
  }
  func.func @main() -> i64 {
    %c = llvm.mlir.constant(37 : i64) : i64
    %r = llvm.call @eco_alloc_int(%c) : (i64) -> i64
    return %r : i64
  }
}
