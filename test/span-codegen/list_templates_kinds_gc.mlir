// RUN: %ecoc %s -emit=jit 2>&1 | %FileCheck %s
//
// plans/eco-span-05: a boxed map whose callback allocates and forces minor GCs mid-segment (the builder
// backing stays young and its zeroed slots are traced); the same map with no callee (generic apply); map3
// to the shortest of three inputs (one chunked); indexed_map; a Float map folded with foldr; filter_map
// through its is_just and payload regions; concat with an empty inner list and the last one shared; and
// results of zero, three and four elements (cons cells below four).

// CHECK: [eco.dbg] 719400
// CHECK: [eco.dbg] 1200
// CHECK: [eco.dbg] 719400
// CHECK: [eco.dbg] 700
// CHECK: [eco.dbg] 733950
// CHECK: [eco.dbg] 720119400
// CHECK: [eco.dbg] 359700
// CHECK: [eco.dbg] 600
// CHECK: [eco.dbg] 3594000
// CHECK: [eco.dbg] 1903
// CHECK: [eco.dbg] 1453353
// CHECK: [eco.dbg] <empty>
// CHECK: [eco.dbg] [0,0.5,1]
// CHECK: [eco.dbg] [0,0.5,1,1.5]
// CHECK: [eco.dbg] [2,1,0]

module {
  llvm.func @eco_minor_gc()
  // boxed: x -> [x] (a fresh cons per element), collecting every 97th element
  func.func @wrap(%x: i64) -> !eco.value {
    %nil = eco.constant Empty : !eco.value
    %c97 = arith.constant 97 : i64
    %z = arith.constant 0 : i64
    %m = arith.remsi %x, %c97 : i64
    %t = arith.cmpi eq, %m, %z : i64
    scf.if %t {
      llvm.call @eco_minor_gc() : () -> ()
    }
    %c = eco.construct.list %x, %nil <{head_unboxed = true, head_kind = 1}> : i64, !eco.value -> !eco.value
    return %c : !eco.value
  }
  func.func @headsum(%l: !eco.value, %acc: i64) -> i64 {
    %h = eco.project.list_head %l : !eco.value -> i64
    %r = arith.addi %h, %acc : i64
    return %r : i64
  }
  func.func @add3(%x: i64, %y: i64, %z: i64) -> i64 {
    %a = arith.addi %x, %y : i64
    %b = arith.addi %a, %z : i64
    return %b : i64
  }
  func.func @idx(%i: i64, %x: i64) -> i64 {
    %c1000 = arith.constant 1000 : i64
    %a = arith.muli %i, %c1000 : i64
    %b = arith.addi %a, %x : i64
    return %b : i64
  }
  func.func @half(%x: i64) -> f64 {
    %f = arith.sitofp %x : i64 to f64
    %h = arith.constant 0.5 : f64
    %r = arith.mulf %f, %h : f64
    return %r : f64
  }
  func.func @fplus(%x: f64, %acc: f64) -> f64 {
    %r = arith.addf %x, %acc : f64
    return %r : f64
  }
  func.func @plus(%x: i64, %acc: i64) -> i64 {
    %r = arith.addi %x, %acc : i64
    return %r : i64
  }
  // Just (x * 10) for even x, Nothing otherwise, as a boxed Maybe Int: Nothing = Empty constant, Just = a 1-cons
  func.func @evenTen(%x: i64) -> !eco.value {
    %nil = eco.constant Empty : !eco.value
    %c2 = arith.constant 2 : i64
    %z = arith.constant 0 : i64
    %m = arith.remsi %x, %c2 : i64
    %t = arith.cmpi eq, %m, %z : i64
    %r = scf.if %t -> (!eco.value) {
      %c10 = arith.constant 10 : i64
      %y = arith.muli %x, %c10 : i64
      %c = eco.construct.list %y, %nil <{head_unboxed = true, head_kind = 1}> : i64, !eco.value -> !eco.value
      scf.yield %c : !eco.value
    } else {
      scf.yield %nil : !eco.value
    }
    return %r : !eco.value
  }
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
  func.func @isum(%l: !eco.value) -> i64 {
    %z = arith.constant 0 : i64
    %f = "eco.papCreate"() <{arity = 2 : i64, function = @plus, num_captured = 0 : i64, _result_kind = 1 : i8}> : () -> !eco.value
    %r = "eco.list.foldl"(%f, %z, %l) <{in_kinds = array<i64: 1>, result_kind = 1 : i64, callee = @plus}> : (!eco.value, i64, !eco.value) -> i64
    return %r : i64
  }
  func.func @main() -> i64 {
    %n = arith.constant 1200 : i64
    %xs = func.call @cells(%n) : (i64) -> !eco.value
    // boxed map across GCs, then a boxed foldl
    %fw = "eco.papCreate"() <{arity = 1 : i64, function = @wrap, num_captured = 0 : i64, _result_kind = 0 : i8}> : () -> !eco.value
    %bx = "eco.list.map"(%fw, %xs) <{in_kinds = array<i64: 1>, result_kind = 0 : i64, callee = @wrap}> : (!eco.value, !eco.value) -> !eco.value
    llvm.call @eco_minor_gc() : () -> ()
    %fh = "eco.papCreate"() <{arity = 2 : i64, function = @headsum, num_captured = 0 : i64, _result_kind = 1 : i8}> : () -> !eco.value
    %z = arith.constant 0 : i64
    %bs = "eco.list.foldl"(%fh, %z, %bx) <{in_kinds = array<i64: 0>, result_kind = 1 : i64, callee = @headsum}> : (!eco.value, i64, !eco.value) -> i64
    eco.dbg %bs : i64
    %bl = eco.list.length %bx : !eco.value
    eco.dbg %bl : i64
    // generic callback (no callee)
    %bg = "eco.list.map"(%fw, %xs) <{in_kinds = array<i64: 1>, result_kind = 0 : i64}> : (!eco.value, !eco.value) -> !eco.value
    %bgs = "eco.list.foldl"(%fh, %z, %bg) <{in_kinds = array<i64: 0>, result_kind = 1 : i64}> : (!eco.value, i64, !eco.value) -> i64
    eco.dbg %bgs : i64
    // map3 with unequal lengths (1200, 700 chunked, 1200)
    %c700 = arith.constant 700 : i64
    %ys = eco.list.take %c700, %bg <{kind = 0 : i64}> : !eco.value
    %ys2 = func.call @cells(%c700) : (i64) -> !eco.value
    %f3 = "eco.papCreate"() <{arity = 3 : i64, function = @add3, num_captured = 0 : i64, _result_kind = 1 : i8}> : () -> !eco.value
    %m3 = "eco.list.map3"(%f3, %xs, %ys2, %xs) <{in_kinds = array<i64: 1, 1, 1>, result_kind = 1 : i64, callee = @add3}> : (!eco.value, !eco.value, !eco.value, !eco.value) -> !eco.value
    %m3l = eco.list.length %m3 : !eco.value
    %m3s = func.call @isum(%m3) : (!eco.value) -> i64
    eco.dbg %m3l : i64
    eco.dbg %m3s : i64
    // indexed_map
    %fi = "eco.papCreate"() <{arity = 2 : i64, function = @idx, num_captured = 0 : i64, _result_kind = 1 : i8}> : () -> !eco.value
    %im = "eco.list.indexed_map"(%fi, %xs) <{in_kinds = array<i64: 1>, result_kind = 1 : i64, callee = @idx}> : (!eco.value, !eco.value) -> !eco.value
    %ims = func.call @isum(%im) : (!eco.value) -> i64
    eco.dbg %ims : i64
    // floats
    %fhf = "eco.papCreate"() <{arity = 1 : i64, function = @half, num_captured = 0 : i64, _result_kind = 2 : i8}> : () -> !eco.value
    %fm = "eco.list.map"(%fhf, %xs) <{in_kinds = array<i64: 1>, result_kind = 2 : i64, callee = @half}> : (!eco.value, !eco.value) -> !eco.value
    %fpl = "eco.papCreate"() <{arity = 2 : i64, function = @fplus, num_captured = 0 : i64, _result_kind = 2 : i8}> : () -> !eco.value
    %zf = arith.constant 0.0 : f64
    %fs = "eco.list.foldr"(%fpl, %zf, %fm) <{in_kinds = array<i64: 2>, result_kind = 2 : i64, callee = @fplus}> : (!eco.value, f64, !eco.value) -> f64
    eco.dbg %fs : f64
    // filter_map: region unwraps a Maybe whose Just is a 1-cons
    %fe = "eco.papCreate"() <{arity = 1 : i64, function = @evenTen, num_captured = 0 : i64, _result_kind = 0 : i8}> : () -> !eco.value
    %fmp = "eco.list.filter_map"(%fe, %xs) <{in_kinds = array<i64: 1>, result_kind = 1 : i64, callee = @evenTen}> ({
    ^bb0(%mb: !eco.value):
      %k = eco.list.node_kind %mb : !eco.value
      %one = arith.constant 1 : i32
      %isj = arith.cmpi eq, %k, %one : i32
      eco.list.unwrap_yield %isj : i1
    }, {
    ^bb0(%mb2: !eco.value):
      %hh = eco.list.cons_head %mb2 : !eco.value -> i64
      eco.list.unwrap_yield %hh : i64
    }) : (!eco.value, !eco.value) -> !eco.value
    %fml = eco.list.length %fmp : !eco.value
    %fms = func.call @isum(%fmp) : (!eco.value) -> i64
    eco.dbg %fml : i64
    eco.dbg %fms : i64
    // concat of [xs, [], m3, cells 3]
    %nil = eco.constant Empty : !eco.value
    %c3 = arith.constant 3 : i64
    %s3 = func.call @cells(%c3) : (i64) -> !eco.value
    %o3 = eco.construct.list %s3, %nil <{head_unboxed = false, head_kind = 0}> : !eco.value, !eco.value -> !eco.value
    %o2 = eco.construct.list %m3, %o3 <{head_unboxed = false, head_kind = 0}> : !eco.value, !eco.value -> !eco.value
    %o1 = eco.construct.list %nil, %o2 <{head_unboxed = false, head_kind = 0}> : !eco.value, !eco.value -> !eco.value
    %o0 = eco.construct.list %xs, %o1 <{head_unboxed = false, head_kind = 0}> : !eco.value, !eco.value -> !eco.value
    %cc = eco.list.concat %o0 <{kind = 1 : i64}> : !eco.value
    %ccl = eco.list.length %cc : !eco.value
    %ccs = func.call @isum(%cc) : (!eco.value) -> i64
    eco.dbg %ccl : i64
    eco.dbg %ccs : i64
    // short lists 0..4
    %c0 = arith.constant 0 : i64
    %c4 = arith.constant 4 : i64
    %e0 = func.call @cells(%c0) : (i64) -> !eco.value
    %e4 = func.call @cells(%c4) : (i64) -> !eco.value
    %fd = "eco.papCreate"() <{arity = 1 : i64, function = @half, num_captured = 0 : i64, _result_kind = 2 : i8}> : () -> !eco.value
    %r0 = "eco.list.map"(%fd, %e0) <{in_kinds = array<i64: 1>, result_kind = 2 : i64, callee = @half}> : (!eco.value, !eco.value) -> !eco.value
    eco.dbg %r0 : !eco.value
    %r3 = "eco.list.map"(%fd, %s3) <{in_kinds = array<i64: 1>, result_kind = 2 : i64, callee = @half}> : (!eco.value, !eco.value) -> !eco.value
    eco.dbg %r3 : !eco.value
    %r4 = "eco.list.map"(%fd, %e4) <{in_kinds = array<i64: 1>, result_kind = 2 : i64, callee = @half}> : (!eco.value, !eco.value) -> !eco.value
    eco.dbg %r4 : !eco.value
    %rr3 = eco.list.reverse %s3 <{kind = 1 : i64}> : !eco.value
    eco.dbg %rr3 : !eco.value
    %ret = arith.constant 0 : i64
    return %ret : i64
  }
}
