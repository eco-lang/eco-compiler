// RUN: %ecoc %s -emit=jit 2>&1 | %FileCheck %s
//
// plans/eco-span-05: templates across segment boundaries (510 elements per backing). A 2000-element cons
// spine is mapped (four chunks), mapped again over that chunked list, filtered, reversed, appended onto
// the cons spine (shared), and cut by take and drop at 509, 510, 1021 and past the end. Each result prints
// its length, sum, and a foldl and a foldr hash (order-dependent), as Python computes them.

// CHECK: [eco.dbg] 2000
// CHECK: [eco.dbg] 3998000
// CHECK: [eco.dbg] 480437
// CHECK: [eco.dbg] 171701
// CHECK: [eco.dbg] 2000
// CHECK: [eco.dbg] 7996000
// CHECK: [eco.dbg] 859702
// CHECK: [eco.dbg] 242230
// CHECK: [eco.dbg] 1333
// CHECK: [eco.dbg] 2665334
// CHECK: [eco.dbg] 122497
// CHECK: [eco.dbg] 575279
// CHECK: [eco.dbg] 2000
// CHECK: [eco.dbg] 3998000
// CHECK: [eco.dbg] 171701
// CHECK: [eco.dbg] 480437
// CHECK: [eco.dbg] 4000
// CHECK: [eco.dbg] 5997000
// CHECK: [eco.dbg] 779112
// CHECK: [eco.dbg] 143696
// CHECK: [eco.dbg] 1021
// CHECK: [eco.dbg] 1041420
// CHECK: [eco.dbg] 498034
// CHECK: [eco.dbg] 539004
// CHECK: [eco.dbg] 3491
// CHECK: [eco.dbg] 5738428
// CHECK: [eco.dbg] 530737
// CHECK: [eco.dbg] 939460
// CHECK: [eco.dbg] 1490
// CHECK: [eco.dbg] 3738410
// CHECK: [eco.dbg] 104498
// CHECK: [eco.dbg] 9787
// CHECK: [eco.dbg] 500
// CHECK: [eco.dbg] 874750
// CHECK: [eco.dbg] 367073
// CHECK: [eco.dbg] 705804

module {
  func.func @dbl(%x: i64) -> i64 {
    %c2 = arith.constant 2 : i64
    %r = arith.muli %x, %c2 : i64
    return %r : i64
  }
  func.func @odd(%x: i64) -> !eco.value {
    %c3 = arith.constant 3 : i64
    %m = arith.remsi %x, %c3 : i64
    %z = arith.constant 0 : i64
    %t = arith.cmpi ne, %m, %z : i64
    %b = eco.box %t : i1 -> !eco.value
    return %b : !eco.value
  }
  func.func @plus(%x: i64, %acc: i64) -> i64 {
    %r = arith.addi %x, %acc : i64
    return %r : i64
  }
  func.func @step(%x: i64, %acc: i64) -> i64 {
    %c31 = arith.constant 31 : i64
    %p = arith.constant 1000003 : i64
    %a = arith.muli %acc, %c31 : i64
    %r = arith.addi %a, %x : i64
    %q = arith.remsi %r, %p : i64
    return %q : i64
  }
  func.func @sum(%l: !eco.value) -> i64 {
    %z = arith.constant 0 : i64
    %f = "eco.papCreate"() <{arity = 2 : i64, function = @plus, num_captured = 0 : i64, _result_kind = 1 : i8}> : () -> !eco.value
    %r = "eco.list.foldl"(%f, %z, %l) <{in_kinds = array<i64: 1>, result_kind = 1 : i64, callee = @plus}> : (!eco.value, i64, !eco.value) -> i64
    return %r : i64
  }
  func.func @hash(%l: !eco.value) -> i64 {
    %z = arith.constant 7 : i64
    %f = "eco.papCreate"() <{arity = 2 : i64, function = @step, num_captured = 0 : i64, _result_kind = 1 : i8}> : () -> !eco.value
    %r = "eco.list.foldl"(%f, %z, %l) <{in_kinds = array<i64: 1>, result_kind = 1 : i64, callee = @step}> : (!eco.value, i64, !eco.value) -> i64
    return %r : i64
  }
  func.func @hashr(%l: !eco.value) -> i64 {
    %z = arith.constant 7 : i64
    %f = "eco.papCreate"() <{arity = 2 : i64, function = @step, num_captured = 0 : i64, _result_kind = 1 : i8}> : () -> !eco.value
    %r = "eco.list.foldr"(%f, %z, %l) <{in_kinds = array<i64: 1>, result_kind = 1 : i64, callee = @step}> : (!eco.value, i64, !eco.value) -> i64
    return %r : i64
  }
  // cells n: [0 .. n-1] as a cons spine
  func.func @cells(%n: i64) -> !eco.value {
    %nil = eco.constant Empty : !eco.value
    %z = arith.constant 0 : i64
    %one = arith.constant 1 : i64
    %r = scf.for %i = %z to %n step %one iter_args(%acc = %nil) -> (!eco.value) : i64 {
      %k = arith.subi %n, %i : i64
      %v = arith.subi %k, %one : i64
      %c = eco.construct.list %v, %acc <{head_unboxed = true, head_kind = 1}> : i64, !eco.value -> !eco.value
      scf.yield %c : !eco.value
    }
    return %r : !eco.value
  }
  func.func @report(%l: !eco.value) {
    %len = eco.list.length %l : !eco.value
    %s = func.call @sum(%l) : (!eco.value) -> i64
    %h = func.call @hash(%l) : (!eco.value) -> i64
    %hr = func.call @hashr(%l) : (!eco.value) -> i64
    eco.dbg %len : i64
    eco.dbg %s : i64
    eco.dbg %h : i64
    eco.dbg %hr : i64
    return
  }
  func.func @main() -> i64 {
    %n = arith.constant 2000 : i64
    %xs = func.call @cells(%n) : (i64) -> !eco.value
    %fd = "eco.papCreate"() <{arity = 1 : i64, function = @dbl, num_captured = 0 : i64, _result_kind = 1 : i8}> : () -> !eco.value
    %m = "eco.list.map"(%fd, %xs) <{in_kinds = array<i64: 1>, result_kind = 1 : i64, callee = @dbl}> : (!eco.value, !eco.value) -> !eco.value
    func.call @report(%m) : (!eco.value) -> ()
    %m2 = "eco.list.map"(%fd, %m) <{in_kinds = array<i64: 1>, result_kind = 1 : i64, callee = @dbl}> : (!eco.value, !eco.value) -> !eco.value
    func.call @report(%m2) : (!eco.value) -> ()
    %fo = "eco.papCreate"() <{arity = 1 : i64, function = @odd, num_captured = 0 : i64, _result_kind = 0 : i8}> : () -> !eco.value
    %fl = "eco.list.filter"(%fo, %m) <{in_kinds = array<i64: 1>, result_kind = 0 : i64, callee = @odd}> : (!eco.value, !eco.value) -> !eco.value
    func.call @report(%fl) : (!eco.value) -> ()
    %rv = eco.list.reverse %m <{kind = 1 : i64}> : !eco.value
    func.call @report(%rv) : (!eco.value) -> ()
    %ap = eco.list.append %m, %xs <{kind = 1 : i64}> : !eco.value
    func.call @report(%ap) : (!eco.value) -> ()
    %k509 = arith.constant 509 : i64
    %k510 = arith.constant 510 : i64
    %k1021 = arith.constant 1021 : i64
    %k3500 = arith.constant 3500 : i64
    %t1 = eco.list.take %k1021, %ap <{kind = 1 : i64}> : !eco.value
    func.call @report(%t1) : (!eco.value) -> ()
    %d1 = eco.list.drop %k509, %ap <{kind = 1 : i64}> : !eco.value
    func.call @report(%d1) : (!eco.value) -> ()
    %d2 = eco.list.drop %k510, %m <{kind = 1 : i64}> : !eco.value
    func.call @report(%d2) : (!eco.value) -> ()
    %d3 = eco.list.drop %k3500, %ap <{kind = 1 : i64}> : !eco.value
    func.call @report(%d3) : (!eco.value) -> ()
    %r0 = arith.constant 0 : i64
    return %r0 : i64
  }
}
