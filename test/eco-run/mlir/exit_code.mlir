// eco-run fixture (plans/eco-run-jit-07-host-binary.md): main sets exit code 37 and returns 999;
// eco-run must exit 37. The test script derives exit_125.mlir and exit_255.mlir from it.
module {
  llvm.func @eco_set_exit_code(i32)
  func.func @main() -> i64 {
    %c = arith.constant 37 : i32
    llvm.call @eco_set_exit_code(%c) : (i32) -> ()
    %r = arith.constant 999 : i64
    return %r : i64
  }
}
