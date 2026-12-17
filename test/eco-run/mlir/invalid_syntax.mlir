// eco-run fixture (plans/eco-run-jit-07-host-binary.md): a parse error, the region is never closed.
module {
  func.func @main() -> i64 {
    %r = arith.constant 0 : i64
    return %r : i64
