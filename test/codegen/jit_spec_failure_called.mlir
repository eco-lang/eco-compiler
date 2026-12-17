// RUN: not --status=125 env ECO_RUN_SPECULATE=plan ECO_RUNNER_FLAGS=--jit-threads=4 %ecoc %s -emit=jit 2>&1 | %FileCheck %s
// RUN: not --status=125 env ECO_RUN_SPECULATE=off %ecoc %s -emit=jit 2>&1 | %FileCheck %s
// UNSETENV: ECO_JIT_EAGER ECO_RUNNER_FLAGS ECO_RUN_SPECULATE
//
// A unit whose speculative lowering fails and which the run then calls fails on that call
// exactly as without speculation (plans/eco-run-jit-06-speculative-lowering.md, Design 8, M33g):
// as jit_spec_failure_uncalled.mlir, but main sets @flag to 1 after counting, so @bad is called,
// lowered again on demand, and fails: status 125 and one line naming it with the assembler's
// message. Lazy whatever the environment says (UNSETENV).
//
// CHECK: eco-run: cannot lower or link bad: {{.*}}invalid instruction mnemonic 'eco_not_an_instruction'
// CHECK-NOT: LLVM ERROR
// CHECK-NOT: main() returned

module {
  llvm.mlir.global internal @flag(0 : i64) : i64
  llvm.mlir.global internal @counter(0 : i64) : i64
  llvm.func @bad() -> i64 {
    llvm.inline_asm has_side_effects "eco_not_an_instruction", "" : () -> ()
    %r = llvm.mlir.constant(7 : i64) : i64
    llvm.return %r : i64
  }
  func.func @main() -> i64 {
    %z = arith.constant 0 : i64
    %cnt = llvm.mlir.addressof @counter : !llvm.ptr
    %lim = arith.constant 200000000 : i64
    %one = arith.constant 1 : i64
    cf.br ^loop
  ^loop:
    %v = llvm.load volatile %cnt : !llvm.ptr -> i64
    %v1 = arith.addi %v, %one : i64
    llvm.store volatile %v1, %cnt : i64, !llvm.ptr
    %more = arith.cmpi slt, %v1, %lim : i64
    cf.cond_br %more, ^loop, ^counted
  ^counted:
    %p = llvm.mlir.addressof @flag : !llvm.ptr
    %c1 = arith.constant 1 : i64
    llvm.store volatile %c1, %p : i64, !llvm.ptr
    %f = llvm.load volatile %p : !llvm.ptr -> i64
    %on = arith.cmpi ne, %f, %z : i64
    cf.cond_br %on, ^call, ^skip
  ^call:
    %r = llvm.call @bad() : () -> i64
    return %r : i64
  ^skip:
    return %z : i64
  }
}
