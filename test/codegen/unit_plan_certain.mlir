// RUN: env ECO_JIT_UNIT_MAX_OPS=1024 %ecoc %s -emit=unit-plan 2>&1 | %FileCheck %s
//
// The lazy JIT's unit plan (plans/eco-run-jit-05-lazy-engine.md, Design 3, CGEN_106) with
// larger units allowed: a unit is a
// head plus the callees certain to run with it. A callee in a block every entry-to-return path
// passes through joins the caller's unit (@a, @c); one in an `if` arm does not (@b); one in a loop
// body that contains a certain block or is entered from one does (@d); one in a block that can
// only reach `llvm.unreachable` does not (@e). Heads follow a depth-first walk from main, so @b and
// @e head the next units, in that order.
//
// CHECK: unit 0 ops {{[0-9]+}}: eco_main a c d
// CHECK-NEXT: unit 1 ops {{[0-9]+}}: b
// CHECK-NEXT: unit 2 ops {{[0-9]+}}: e
// CHECK-NEXT: units: 3

module {
  llvm.func @abort()
  llvm.func @a(%x: i64) -> i64 {
    %one = llvm.mlir.constant(1 : i64) : i64
    %r = llvm.add %x, %one : i64
    llvm.return %r : i64
  }
  llvm.func @b(%x: i64) -> i64 {
    %two = llvm.mlir.constant(2 : i64) : i64
    %r = llvm.mul %x, %two : i64
    llvm.return %r : i64
  }
  llvm.func @c(%x: i64) -> i64 {
    %three = llvm.mlir.constant(3 : i64) : i64
    %r = llvm.sub %x, %three : i64
    llvm.return %r : i64
  }
  llvm.func @d(%x: i64) -> i64 {
    %one = llvm.mlir.constant(1 : i64) : i64
    %r = llvm.sub %x, %one : i64
    llvm.return %r : i64
  }
  llvm.func @e(%x: i64) -> i64 {
    llvm.return %x : i64
  }
  llvm.func @main() -> i64 {
    %zero = llvm.mlir.constant(0 : i64) : i64
    %ten = llvm.mlir.constant(10 : i64) : i64
    %a = llvm.call @a(%ten) : (i64) -> i64
    %big = llvm.icmp "sgt" %a, %ten : i64
    llvm.cond_br %big, ^then, ^else
  ^then:
    %b = llvm.call @b(%a) : (i64) -> i64
    llvm.br ^join(%b : i64)
  ^else:
    llvm.br ^join(%a : i64)
  ^join(%j: i64):
    %c = llvm.call @c(%j) : (i64) -> i64
    llvm.br ^head(%c : i64)
  ^head(%h: i64):
    %more = llvm.icmp "sgt" %h, %zero : i64
    llvm.cond_br %more, ^body, ^after
  ^body:
    %d = llvm.call @d(%h) : (i64) -> i64
    llvm.br ^head(%d : i64)
  ^after:
    %neg = llvm.icmp "slt" %h, %zero : i64
    llvm.cond_br %neg, ^dead, ^ret
  ^dead:
    %e = llvm.call @e(%h) : (i64) -> i64
    llvm.call @abort() : () -> ()
    llvm.unreachable
  ^ret:
    llvm.return %h : i64
  }
}
