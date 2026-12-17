// eco-run fixture (plans/eco-run-jit-07-host-binary.md): parses, and the lowering pipeline fails
// with "failed to legalize operation" on an operation of no known dialect.
module {
  func.func @main() -> i64 {
    %x = "eco_run_test.unknown"() : () -> i64
    return %x : i64
  }
}
