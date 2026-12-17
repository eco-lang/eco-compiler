// RUN: not --status=125 %ecoc %s -emit=jit 2>&1 | %FileCheck %s
// UNSETENV: ECO_JIT_EAGER ECO_RUNNER_FLAGS ECO_RUN_SPECULATE
//
// A unit initialiser that reaches a function through its stub ends the run (plans/eco-run-jit-
// 05-lazy-engine.md, deviation 8; review finding: no test reached failFromInitialiser). The
// initialiser runs on a compile thread under the link lock, so it can neither wait for another
// unit nor return an error: the resolver sees a compile thread and the engine reports the
// initialiser and the function, then exits 125. @init is a global constructor, so it is called
// from the data unit's .init_array through its stub.
//
// CHECK: eco-run: cannot lower or link <data unit>: a unit initialiser called init through its stub
// CHECK-NOT: main() returned

module {
  llvm.mlir.global_ctors ctors = [@init], priorities = [65535 : i32], data = [#llvm.zero]
  llvm.mlir.global internal @flag(1 : i64) : i64
  llvm.func @g() -> i64 {
    %c = llvm.mlir.constant(3 : i64) : i64
    llvm.return %c : i64
  }
  llvm.func @init() {
    %p = llvm.mlir.addressof @flag : !llvm.ptr
    %f = llvm.load volatile %p : !llvm.ptr -> i64
    %z = llvm.mlir.constant(0 : i64) : i64
    %on = llvm.icmp "ne" %f, %z : i64
    llvm.cond_br %on, ^call, ^skip
  ^call:
    %r = llvm.call @g() : () -> i64
    llvm.return
  ^skip:
    llvm.return
  }
  llvm.func @main() -> i64 {
    %z = llvm.mlir.constant(0 : i64) : i64
    llvm.return %z : i64
  }
}
