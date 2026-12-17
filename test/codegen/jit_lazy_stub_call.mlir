// RUN: %ecoc %s -emit=jit -opt 2>&1 | %FileCheck %s
//
// The stub cost fixture of plans/eco-run-jit-05-lazy-engine.md, step 13.2: main calls the small,
// never inlined @callee 2e8 times in a loop and returns the sum. With the default unit cap the
// callee is a certain callee of main (in its loop) and the call is direct; with
// ECO_JIT_UNIT_MAX_OPS=0 it is in another unit and every call goes through RuntimeDyld's stub
// and eco's stub. The suite checks the result only: sum of (i + 3) for i < 2e8.
//
// CHECK: main() returned: 20000000500000000

module {
  llvm.func @callee(%x: i64) -> i64 attributes {no_inline} {
    %c3 = llvm.mlir.constant(3 : i64) : i64
    %r = llvm.add %x, %c3 : i64
    llvm.return %r : i64
  }
  llvm.func @main() -> i64 {
    %zero = llvm.mlir.constant(0 : i64) : i64
    %one = llvm.mlir.constant(1 : i64) : i64
    %n = llvm.mlir.constant(200000000 : i64) : i64
    llvm.br ^loop(%zero, %zero : i64, i64)
  ^loop(%i: i64, %acc: i64):
    %more = llvm.icmp "slt" %i, %n : i64
    llvm.cond_br %more, ^body, ^done
  ^body:
    %c = llvm.call @callee(%i) : (i64) -> i64
    %acc2 = llvm.add %acc, %c : i64
    %i2 = llvm.add %i, %one : i64
    llvm.br ^loop(%i2, %acc2 : i64, i64)
  ^done:
    llvm.return %acc : i64
  }
}
