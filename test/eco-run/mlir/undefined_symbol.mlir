// eco-run fixture (plans/eco-run-jit-07-host-binary.md): lowers; the up-front check of every
// external declaration against the JIT symbol table fails before main, naming the function.
module {
  llvm.func @eco_run_test_no_such_function() -> i64
  func.func @main() -> i64 {
    %r = llvm.call @eco_run_test_no_such_function() : () -> i64
    return %r : i64
  }
}
