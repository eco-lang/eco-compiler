// eco-run fixture (plans/eco-run-jit-07-host-binary.md): the JIT stack map must be installed
// before __eco_init_globals runs. __eco_init_globals and @control_setup have the same body: build
// a tuple of two unboxed Ints (kinds 01|01 = 5, no primitive box, REP_BOX_002), collect while the
// tuple is referenced only from the function's frame, then store it in a registered global.
// __eco_init_globals runs before main; @control_setup runs inside main. Only the moment differs.
// Status (exit code and main's result): 0 both pairs intact; 91 only the pair made in
// __eco_init_globals is wrong (the stack map was not installed yet); 92 the control pair is
// wrong; 93 both wrong; 94 fewer than two registered roots.
module {
  llvm.mlir.global external @init_pair(0 : i64) : i64
  llvm.mlir.global external @control_pair(0 : i64) : i64

  llvm.func @eco_gc_add_root(!llvm.ptr)
  llvm.func @eco_gc_jit_root_count() -> i64
  llvm.func @eco_minor_gc()
  llvm.func @eco_set_exit_code(i32)

  func.func @__eco_init_globals() {
    %slot = llvm.mlir.addressof @init_pair : !llvm.ptr
    llvm.call @eco_gc_add_root(%slot) : (!llvm.ptr) -> ()
    %a = arith.constant 41 : i64
    %b = arith.constant 43 : i64
    %live = eco.construct.tuple2 %a, %b <{unboxed_bitmap = 5}> : i64, i64 -> !eco.value
    llvm.call @eco_minor_gc() : () -> ()
    eco.store_global %live, @init_pair
    return
  }

  func.func @control_setup() {
    %slot = llvm.mlir.addressof @control_pair : !llvm.ptr
    llvm.call @eco_gc_add_root(%slot) : (!llvm.ptr) -> ()
    %a = arith.constant 41 : i64
    %b = arith.constant 43 : i64
    %live = eco.construct.tuple2 %a, %b <{unboxed_bitmap = 5}> : i64, i64 -> !eco.value
    llvm.call @eco_minor_gc() : () -> ()
    eco.store_global %live, @control_pair
    return
  }

  func.func @pair_ok(%pair: !eco.value) -> i1 {
    %a = eco.project.tuple2 %pair[0] : !eco.value -> i64
    %b = eco.project.tuple2 %pair[1] : !eco.value -> i64
    %ea = arith.constant 41 : i64
    %eb = arith.constant 43 : i64
    %oka = arith.cmpi eq, %a, %ea : i64
    %okb = arith.cmpi eq, %b, %eb : i64
    %ok = arith.andi %oka, %okb : i1
    return %ok : i1
  }

  func.func @main() -> i64 {
    func.call @control_setup() : () -> ()
    llvm.call @eco_minor_gc() : () -> ()
    %roots = llvm.call @eco_gc_jit_root_count() : () -> i64
    %two = arith.constant 2 : i64
    %enough = arith.cmpi uge, %roots, %two : i64
    %init = eco.load_global @init_pair
    %ctrl = eco.load_global @control_pair
    %init_ok = func.call @pair_ok(%init) : (!eco.value) -> i1
    %ctrl_ok = func.call @pair_ok(%ctrl) : (!eco.value) -> i1
    %c0 = arith.constant 0 : i64
    %c91 = arith.constant 91 : i64
    %c92 = arith.constant 92 : i64
    %c93 = arith.constant 93 : i64
    %c94 = arith.constant 94 : i64
    %if_ctrl_ok = arith.select %init_ok, %c0, %c91 : i64
    %if_ctrl_bad = arith.select %init_ok, %c92, %c93 : i64
    %pairs = arith.select %ctrl_ok, %if_ctrl_ok, %if_ctrl_bad : i64
    %status = arith.select %enough, %pairs, %c94 : i64
    %status32 = arith.trunci %status : i64 to i32
    llvm.call @eco_set_exit_code(%status32) : (i32) -> ()
    return %status : i64
  }
}
