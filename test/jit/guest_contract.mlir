// A standalone guest for test/jit/run_runtime_test.py, not an ecoc RUN fixture.
// The Elm return word deliberately differs from the process exit code.
module {
  llvm.func @eco_set_exit_code(i32)

  func.func @main() -> i64 {
    %status = arith.constant 37 : i32
    llvm.call @eco_set_exit_code(%status) : (i32) -> ()
    %value = arith.constant 999 : i64
    return %value : i64
  }
}
