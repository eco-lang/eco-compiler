// Standalone eco --jit-exec fixture for run_runtime_test.py at O0 and O2.
// Explicit initialization exercises GC before main, not a lazy main-side initializer.
module {
  // External storage avoids asking the lowering to synthesize a second initializer.
  llvm.mlir.global external @initialized_pair(0 : i64) : i64
  llvm.mlir.global external @initializer_checked(0 : i32) : i32

  llvm.func @eco_gc_add_root(!llvm.ptr)
  llvm.func @eco_gc_jit_root_count() -> i64
  llvm.func @eco_minor_gc()
  llvm.func @eco_set_exit_code(i32)

  func.func @__eco_init_globals() {
    %slot = llvm.mlir.addressof @initialized_pair : !llvm.ptr
    llvm.call @eco_gc_add_root(%slot) : (!llvm.ptr) -> ()

    %a = arith.constant 41 : i64
    %b = arith.constant 43 : i64
    %ba = eco.box %a : i64 -> !eco.value
    %bb = eco.box %b : i64 -> !eco.value
    %live = eco.construct.tuple2 %ba, %bb <{unboxed_bitmap = 0}> : !eco.value, !eco.value -> !eco.value

    // No global points at live yet: the initializer's stack map must keep it alive.
    llvm.call @eco_minor_gc() : () -> ()
    %first = eco.project.tuple2 %live[0] : !eco.value -> !eco.value
    %value = eco.unbox %first : !eco.value -> i64
    %correct = arith.cmpi eq, %value, %a : i64
    %flag = arith.extui %correct : i1 to i32
    %checked = llvm.mlir.addressof @initializer_checked : !llvm.ptr
    llvm.store %flag, %checked : i32, !llvm.ptr
    eco.store_global %live, @initialized_pair
    return
  }

  func.func @main() -> i64 {
    // The initializer frame is gone; only the registered global now owns the pair.
    llvm.call @eco_minor_gc() : () -> ()
    %pair = eco.load_global @initialized_pair
    %first = eco.project.tuple2 %pair[0] : !eco.value -> !eco.value
    %second = eco.project.tuple2 %pair[1] : !eco.value -> !eco.value
    %a = eco.unbox %first : !eco.value -> i64
    %b = eco.unbox %second : !eco.value -> i64
    %expected_a = arith.constant 41 : i64
    %expected_b = arith.constant 43 : i64
    %ok_a = arith.cmpi eq, %a, %expected_a : i64
    %ok_b = arith.cmpi eq, %b, %expected_b : i64
    %checked = llvm.mlir.addressof @initializer_checked : !llvm.ptr
    %flag = llvm.load %checked : !llvm.ptr -> i32
    %one32 = arith.constant 1 : i32
    %initialized = arith.cmpi eq, %flag, %one32 : i32
    %roots = llvm.call @eco_gc_jit_root_count() : () -> i64
    %one64 = arith.constant 1 : i64
    %registered = arith.cmpi uge, %roots, %one64 : i64
    %values_ok = arith.andi %ok_a, %ok_b : i1
    %startup_ok = arith.andi %initialized, %registered : i1
    %ok = arith.andi %values_ok, %startup_ok : i1
    %zero = arith.constant 0 : i32
    %failure = arith.constant 91 : i32
    %status = arith.select %ok, %zero, %failure : i32
    llvm.call @eco_set_exit_code(%status) : (i32) -> ()
    %ignored = arith.constant 999 : i64
    return %ignored : i64
  }
}
