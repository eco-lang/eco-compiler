// eco-run fixture (plans/eco-run-jit-13-warm-start-cache.md, "13 review fixes", K6): a constant
// of 4 MiB that main reads, so the program's objects do not fit a 1 MiB code slab
// (ECO_RUN_CODE_SLAB_MB=1). Exits with the constant's last element, 37.
module {
  llvm.func @eco_set_exit_code(i32)
  llvm.mlir.global internal constant @eco_test_large(dense<37> : tensor<1048576xi32>) {addr_space = 0 : i32} : !llvm.array<1048576 x i32>
  func.func @main() -> i64 {
    %p = llvm.mlir.addressof @eco_test_large : !llvm.ptr
    %q = llvm.getelementptr %p[0, 1048575] : (!llvm.ptr) -> !llvm.ptr, !llvm.array<1048576 x i32>
    %c = llvm.load volatile %q : !llvm.ptr -> i32
    llvm.call @eco_set_exit_code(%c) : (i32) -> ()
    %r = arith.constant 999 : i64
    return %r : i64
  }
}
