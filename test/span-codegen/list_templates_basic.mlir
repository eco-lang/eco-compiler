// RUN: %ecoc %s -emit=jit 2>&1 | %FileCheck %s
//
// plans/eco-span-05: each List template op over a five-element cons spine: map, filter, foldr and foldl
// (an order-dependent step: foldr runs last element first, SPAN_014), length, reverse, append onto a
// chunked list, take and drop, and a foldl sum of the appended list. Results under four elements are cons
// cells; the rest one chunk.

// CHECK: [eco.dbg] [2,4,6,8,10]
// CHECK: [eco.dbg] [1,3,5]
// CHECK: [eco.dbg] 4739715
// CHECK: [eco.dbg] 986115
// CHECK: [eco.dbg] 5
// CHECK: [eco.dbg] [5,4,3,2,1]
// CHECK: [eco.dbg] [1,2,3,4,5,2,4,6,8,10]
// CHECK: [eco.dbg] [1,2,3]
// CHECK: [eco.dbg] [4,5,2,4,6,8,10]
// CHECK: [eco.dbg] 45

module {
  func.func @dbl(%x: i64) -> i64 {
    %c2 = arith.constant 2 : i64
    %r = arith.muli %x, %c2 : i64
    return %r : i64
  }
  func.func @odd(%x: i64) -> !eco.value {
    %c2 = arith.constant 2 : i64
    %m = arith.remsi %x, %c2 : i64
    %z = arith.constant 0 : i64
    %t = arith.cmpi ne, %m, %z : i64
    %b = eco.box %t : i1 -> !eco.value
    return %b : !eco.value
  }
  func.func @step(%x: i64, %acc: i64) -> i64 {
    %c31 = arith.constant 31 : i64
    %a = arith.muli %acc, %c31 : i64
    %r = arith.addi %a, %x : i64
    return %r : i64
  }
  func.func @sum(%l: !eco.value) -> i64 {
    %z = arith.constant 0 : i64
    %f = "eco.papCreate"() <{arity = 2 : i64, function = @plus, num_captured = 0 : i64, _result_kind = 1 : i8}> : () -> !eco.value
    %r = "eco.list.foldl"(%f, %z, %l) <{in_kinds = array<i64: 1>, result_kind = 1 : i64, callee = @plus}> : (!eco.value, i64, !eco.value) -> i64
    return %r : i64
  }
  func.func @plus(%x: i64, %acc: i64) -> i64 {
    %r = arith.addi %x, %acc : i64
    return %r : i64
  }
  func.func @main() -> i64 {
    %nil = eco.constant Empty : !eco.value
    %c1 = arith.constant 1 : i64
    %c2 = arith.constant 2 : i64
    %c3 = arith.constant 3 : i64
    %c4 = arith.constant 4 : i64
    %c5 = arith.constant 5 : i64
    %l5 = eco.construct.list %c5, %nil <{head_unboxed = true, head_kind = 1}> : i64, !eco.value -> !eco.value
    %l4 = eco.construct.list %c4, %l5 <{head_unboxed = true, head_kind = 1}> : i64, !eco.value -> !eco.value
    %l3 = eco.construct.list %c3, %l4 <{head_unboxed = true, head_kind = 1}> : i64, !eco.value -> !eco.value
    %l2 = eco.construct.list %c2, %l3 <{head_unboxed = true, head_kind = 1}> : i64, !eco.value -> !eco.value
    %l1 = eco.construct.list %c1, %l2 <{head_unboxed = true, head_kind = 1}> : i64, !eco.value -> !eco.value
    %fd = "eco.papCreate"() <{arity = 1 : i64, function = @dbl, num_captured = 0 : i64, _result_kind = 1 : i8}> : () -> !eco.value
    %m = "eco.list.map"(%fd, %l1) <{in_kinds = array<i64: 1>, result_kind = 1 : i64, callee = @dbl}> : (!eco.value, !eco.value) -> !eco.value
    eco.dbg %m : !eco.value
    %fo = "eco.papCreate"() <{arity = 1 : i64, function = @odd, num_captured = 0 : i64, _result_kind = 0 : i8}> : () -> !eco.value
    %fl = "eco.list.filter"(%fo, %l1) <{in_kinds = array<i64: 1>, result_kind = 0 : i64, callee = @odd}> : (!eco.value, !eco.value) -> !eco.value
    eco.dbg %fl : !eco.value
    %fs = "eco.papCreate"() <{arity = 2 : i64, function = @step, num_captured = 0 : i64, _result_kind = 1 : i8}> : () -> !eco.value
    %z = arith.constant 0 : i64
    %fr = "eco.list.foldr"(%fs, %z, %l1) <{in_kinds = array<i64: 1>, result_kind = 1 : i64, callee = @step}> : (!eco.value, i64, !eco.value) -> i64
    eco.dbg %fr : i64
    %flr = "eco.list.foldl"(%fs, %z, %l1) <{in_kinds = array<i64: 1>, result_kind = 1 : i64, callee = @step}> : (!eco.value, i64, !eco.value) -> i64
    eco.dbg %flr : i64
    %len = eco.list.length %m : !eco.value
    eco.dbg %len : i64
    %rv = eco.list.reverse %l1 <{kind = 1 : i64}> : !eco.value
    eco.dbg %rv : !eco.value
    %ap = eco.list.append %l1, %m <{kind = 1 : i64}> : !eco.value
    eco.dbg %ap : !eco.value
    %tk = eco.list.take %c3, %ap <{kind = 1 : i64}> : !eco.value
    eco.dbg %tk : !eco.value
    %dr = eco.list.drop %c3, %ap <{kind = 1 : i64}> : !eco.value
    eco.dbg %dr : !eco.value
    %s = func.call @sum(%ap) : (!eco.value) -> i64
    eco.dbg %s : i64
    %r0 = arith.constant 0 : i64
    return %r0 : i64
  }
}
