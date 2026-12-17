// RUN: env ECO_RUN_SPECULATE=plan ECO_RUNNER_FLAGS=--jit-threads=4 %ecoc %s -emit=jit 2>&1 | %FileCheck %s
// RUN: env ECO_RUN_SPECULATE=off %ecoc %s -emit=jit 2>&1 | %FileCheck %s
// UNSETENV: ECO_JIT_EAGER ECO_RUNNER_FLAGS ECO_RUN_SPECULATE
//
// A unit whose speculative lowering fails and which the run never calls changes nothing
// (plans/eco-run-jit-06-speculative-lowering.md, Design 8, U11). main reads @flag (0) with a
// volatile load and calls @bad, whose inline assembly is not an instruction, only if it is not
// zero: closed-world reachability keeps @bad, speculation lowers it ahead and fails, and nothing
// is printed. main then counts to 2e8 over a volatile counter, giving speculation time. The same
// with speculation off. Lazy whatever the environment says (UNSETENV): in eager mode @bad fails
// before main.
//
// CHECK-NOT: eco-run:
// CHECK-NOT: LLVM ERROR
// CHECK: main() returned: 0

module {
  llvm.mlir.global internal @flag(0 : i64) : i64
  llvm.mlir.global internal @counter(0 : i64) : i64
  llvm.func @bad() -> i64 {
    llvm.inline_asm has_side_effects "eco_not_an_instruction", "" : () -> ()
    %r = llvm.mlir.constant(7 : i64) : i64
    llvm.return %r : i64
  }
  func.func @main() -> i64 {
    %p = llvm.mlir.addressof @flag : !llvm.ptr
    %f = llvm.load volatile %p : !llvm.ptr -> i64
    %z = arith.constant 0 : i64
    %on = arith.cmpi ne, %f, %z : i64
    cf.cond_br %on, ^call, ^count
  ^call:
    %r = llvm.call @bad() : () -> i64
    return %r : i64
  ^count:
    %cnt = llvm.mlir.addressof @counter : !llvm.ptr
    %lim = arith.constant 200000000 : i64
    %one = arith.constant 1 : i64
    cf.br ^loop
  ^loop:
    %v = llvm.load volatile %cnt : !llvm.ptr -> i64
    %v1 = arith.addi %v, %one : i64
    llvm.store volatile %v1, %cnt : i64, !llvm.ptr
    %more = arith.cmpi slt, %v1, %lim : i64
    cf.cond_br %more, ^loop, ^done
  ^done:
    return %z : i64
  }
}
