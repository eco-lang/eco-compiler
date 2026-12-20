// eco-run fixture (plans/eco-run-tiering-12-lazy-cached-startup.md, B4): two functions and two
// data globals name symbols the JIT symbol table lacks (functions and a global, some named twice).
// The up-front external-name check, now on its own thread and joined before main, fails the run
// before main with every missing name, sorted, in the message of before: whichever start-up stage
// fails first (the data unit's slices link against the missing global and function too).
module {
  llvm.func @eco_run_test_missing_b(i64) -> i64
  llvm.func @eco_run_test_missing_a() -> i64
  llvm.func @eco_run_test_missing_d() -> i64
  llvm.mlir.global external @eco_run_test_missing_c() : i64
  llvm.mlir.global internal @eco_run_test_table() : !llvm.ptr {
    %a = llvm.mlir.addressof @eco_run_test_missing_d : !llvm.ptr
    llvm.return %a : !llvm.ptr
  }
  llvm.mlir.global internal @eco_run_test_ref() : !llvm.ptr {
    %a = llvm.mlir.addressof @eco_run_test_missing_c : !llvm.ptr
    llvm.return %a : !llvm.ptr
  }
  llvm.func @eco_run_test_helper(%x: i64) -> i64 {
    %r = llvm.call @eco_run_test_missing_b(%x) : (i64) -> i64
    llvm.return %r : i64
  }
  func.func @main() -> i64 {
    %a = llvm.call @eco_run_test_missing_a() : () -> i64
    %r = llvm.call @eco_run_test_helper(%a) : (i64) -> i64
    %t = llvm.mlir.addressof @eco_run_test_table : !llvm.ptr
    %tv = llvm.load %t : !llvm.ptr -> !llvm.ptr
    %ti = llvm.ptrtoint %tv : !llvm.ptr to i64
    %f = llvm.mlir.addressof @eco_run_test_ref : !llvm.ptr
    %fv = llvm.load %f : !llvm.ptr -> !llvm.ptr
    %fi = llvm.ptrtoint %fv : !llvm.ptr to i64
    %s1 = llvm.add %r, %ti : i64
    %s2 = llvm.add %s1, %fi : i64
    return %s2 : i64
  }
}
