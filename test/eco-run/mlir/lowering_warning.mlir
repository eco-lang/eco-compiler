// eco-run fixture (plans/eco-run-jit-13-warm-start-cache.md, "13 review fixes", K5): main's
// lowering prints an assembler warning, and exits 37. A warm run (main's object from the cache)
// must print the warning as the cold run did.
module {
  llvm.func @eco_set_exit_code(i32)
  func.func @main() -> i64 {
    llvm.inline_asm has_side_effects ".warning \"eco-run cache fixture warning\"", "" : () -> ()
    %c = arith.constant 37 : i32
    llvm.call @eco_set_exit_code(%c) : (i32) -> ()
    %r = arith.constant 999 : i64
    return %r : i64
  }
}
