// RUN: env ECO_JIT_UNIT_MAX_OPS=0 ECO_NURSERY_BULK_CLEAR=1 %ecoc %s -emit=jit 2>&1 | %FileCheck %s
//
// GC across lazily lowered units (plans/eco-run-jit-05-lazy-engine.md, HEAP_100, HEAP_102):
// with one function per unit, main -> f1 -> f2 -> f3 are four units, each lowered on its first
// call through the resolver. Each level keeps its own tuple live across the call to the next;
// the innermost forces a minor and a major collection, and ECO_NURSERY_BULK_CLEAR clears the
// nursery afterwards, so a root the walk missed (a frame of a unit whose stack map section is
// not in the stack map) would read cleared memory. Every level reads its tuples back after the
// call: 3300 + 30 + 300 + 3 + 30 + 3 = 3666.
//
// CHECK: [eco.dbg] 3666
// CHECK: main() returned: 0

module {
  llvm.func @eco_minor_gc()
  llvm.func @eco_major_gc()

  func.func @pair(%a: i64, %b: i64) -> !eco.value {
    %ba = eco.box %a : i64 -> !eco.value
    %bb = eco.box %b : i64 -> !eco.value
    %t = eco.construct.tuple2 %ba, %bb <{unboxed_bitmap = 0}> : !eco.value, !eco.value -> !eco.value
    eco.return %t : !eco.value
  }
  func.func @sum(%t: !eco.value) -> i64 {
    %f0 = eco.project.tuple2 %t[0] : !eco.value -> !eco.value
    %u0 = eco.unbox %f0 : !eco.value -> i64
    %f1 = eco.project.tuple2 %t[1] : !eco.value -> !eco.value
    %u1 = eco.unbox %f1 : !eco.value -> i64
    %s = eco.int.add %u0, %u1 : i64
    eco.return %s : i64
  }
  func.func @f3(%x: !eco.value) -> i64 {
    %a = arith.constant 1000 : i64
    %b = arith.constant 2000 : i64
    %t = "eco.call"(%a, %b) {callee = @pair} : (i64, i64) -> !eco.value
    llvm.call @eco_minor_gc() : () -> ()
    llvm.call @eco_major_gc() : () -> ()
    %sx = "eco.call"(%x) {callee = @sum} : (!eco.value) -> i64
    %st = "eco.call"(%t) {callee = @sum} : (!eco.value) -> i64
    %r = eco.int.add %sx, %st : i64
    eco.return %r : i64
  }
  func.func @f2(%x: !eco.value) -> i64 {
    %a = arith.constant 100 : i64
    %b = arith.constant 200 : i64
    %t = "eco.call"(%a, %b) {callee = @pair} : (i64, i64) -> !eco.value
    %inner = "eco.call"(%t) {callee = @f3} : (!eco.value) -> i64
    %sx = "eco.call"(%x) {callee = @sum} : (!eco.value) -> i64
    %st = "eco.call"(%t) {callee = @sum} : (!eco.value) -> i64
    %r0 = eco.int.add %inner, %sx : i64
    %r = eco.int.add %r0, %st : i64
    eco.return %r : i64
  }
  func.func @f1(%x: !eco.value) -> i64 {
    %a = arith.constant 10 : i64
    %b = arith.constant 20 : i64
    %t = "eco.call"(%a, %b) {callee = @pair} : (i64, i64) -> !eco.value
    %inner = "eco.call"(%t) {callee = @f2} : (!eco.value) -> i64
    %sx = "eco.call"(%x) {callee = @sum} : (!eco.value) -> i64
    %st = "eco.call"(%t) {callee = @sum} : (!eco.value) -> i64
    %r0 = eco.int.add %inner, %sx : i64
    %r = eco.int.add %r0, %st : i64
    eco.return %r : i64
  }
  func.func @main() -> i64 {
    %a = arith.constant 1 : i64
    %b = arith.constant 2 : i64
    %t = "eco.call"(%a, %b) {callee = @pair} : (i64, i64) -> !eco.value
    %inner = "eco.call"(%t) {callee = @f1} : (!eco.value) -> i64
    %st = "eco.call"(%t) {callee = @sum} : (!eco.value) -> i64
    %r = eco.int.add %inner, %st : i64
    eco.dbg %r : i64
    %z = arith.constant 0 : i64
    return %z : i64
  }
}
