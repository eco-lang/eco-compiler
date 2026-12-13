// eco.array.* templates with a `callee` (the compiler's stamp under arrayTemplates, JVM phase 5 H11):
// each is expanded at its call site into a counted loop over the array in its element class (long[],
// double[], int[], Object[] through JsArrays.longsOf/...), calling the callee with invokestatic,
// captures first (EcoToJvmArray.cpp). The output must be exactly arrays.mlir's (the same program without
// callees, through the JsArray kernels and twins). test/jvm/dialect/array-direct.mlir checks the form.
// Expected output: native `ecoc -emit=jit` of arrays-direct.mlir (2026-12-13); both files must print it.
// The lines are: initialize's callback order (1000 + i, first to last), map's (each x), foldl's and
// foldr's (foldr last to first), the folds' results, then a Float map and foldr, an indexed_map summed
// by a callee with a capture slot, a Char initialize summed, a map with a capture operand, a foldr
// with a boxed accumulator (x :: acc, giving the list in order), boxed elements (singleton lists)
// summed, and the empty-array cases (no callback runs; a fold gives its accumulator).
// CHECK: [eco.dbg] 1000
// CHECK: [eco.dbg] 1001
// CHECK: [eco.dbg] 1002
// CHECK: [eco.dbg] 1003
// CHECK: [eco.dbg] 1004
// CHECK: [eco.dbg] -5
// CHECK: [eco.dbg] -2
// CHECK: [eco.dbg] 1
// CHECK: [eco.dbg] 4
// CHECK: [eco.dbg] 7
// CHECK: [eco.dbg] 1001
// CHECK: [eco.dbg] 1002
// CHECK: [eco.dbg] 1003
// CHECK: [eco.dbg] 1004
// CHECK: [eco.dbg] -2
// CHECK: [eco.dbg] 1
// CHECK: [eco.dbg] 4
// CHECK: [eco.dbg] 7
// CHECK: [eco.dbg] 7
// CHECK: [eco.dbg] 4
// CHECK: [eco.dbg] 1
// CHECK: [eco.dbg] -2
// CHECK: [eco.dbg] 25
// CHECK: [eco.dbg] 4
// CHECK: [eco.dbg] 1
// CHECK: [eco.dbg] 16
// CHECK: [eco.dbg] 49
// CHECK: [eco.dbg] -1853
// CHECK: [eco.dbg] 7408
// CHECK: [eco.dbg] 254309
// CHECK: [eco.dbg] 2.5
// CHECK: [eco.dbg] 60005
// CHECK: [eco.dbg] 495
// CHECK: [eco.dbg] 2
// CHECK: [eco.dbg] 5
// CHECK: [eco.dbg] 8
// CHECK: [eco.dbg] 11
// CHECK: [eco.dbg] 14
// CHECK: [eco.dbg] 25924
// CHECK: [eco.dbg] 5
// CHECK: [eco.dbg] -5
// CHECK: [eco.dbg] 5
// CHECK: [eco.dbg] 7
// CHECK: [eco.dbg] 0
// CHECK: [eco.dbg] 5
// CHECK: [eco.dbg] 4
module {
  // init: i -> 3i - 5 (logs i)
  func.func private @init3(%i: i64) -> i64 {
    %t = arith.constant 1000 : i64
    %li = arith.addi %i, %t : i64
    eco.dbg %li : i64
    %c3 = arith.constant 3 : i64
    %c5 = arith.constant 5 : i64
    %m = arith.muli %i, %c3 : i64
    %r = arith.subi %m, %c5 : i64
    return %r : i64
  }
  // map: x -> x * x (logs x)
  func.func private @sq(%x: i64) -> i64 {
    eco.dbg %x : i64
    %r = arith.muli %x, %x : i64
    return %r : i64
  }
  // fold: x acc -> acc * 10 + x, order-revealing (logs x)
  func.func private @digit(%x: i64, %acc: i64) -> i64 {
    eco.dbg %x : i64
    %c10 = arith.constant 10 : i64
    %m = arith.muli %acc, %c10 : i64
    %r = arith.addi %m, %x : i64
    return %r : i64
  }
  func.func private @toF(%x: i64) -> f64 {
    %f = arith.sitofp %x : i64 to f64
    %h = arith.constant 0.5 : f64
    %r = arith.mulf %f, %h : f64
    return %r : f64
  }
  func.func private @addF(%x: f64, %acc: f64) -> f64 {
    %r = arith.addf %x, %acc : f64
    return %r : f64
  }
  // indexed: i x -> 1000 i + x
  func.func private @pairIdx(%i: i64, %x: i64) -> i64 {
    %c = arith.constant 1000 : i64
    %m = arith.muli %i, %c : i64
    %r = arith.addi %m, %x : i64
    return %r : i64
  }
  // a Char from an index: 'a' + i
  func.func private @chr(%i: i64) -> i32 {
    %t = arith.trunci %i : i64 to i32
    %a = arith.constant 97 : i32
    %r = arith.addi %t, %a : i32
    return %r : i32
  }
  func.func private @sumC(%c: i32, %acc: i64) -> i64 {
    %e = arith.extui %c : i32 to i64
    %r = arith.addi %e, %acc : i64
    return %r : i64
  }
  // captures first: k x -> x + k
  func.func private @addk$cap(%k: i64, %x: i64) -> i64 {
    %r = arith.addi %x, %k : i64
    return %r : i64
  }
  // a boxed accumulator: x acc -> x :: acc
  func.func private @cons(%x: i64, %acc: !eco.value) -> !eco.value {
    %r = "eco.construct.list"(%x, %acc) {head_kind = 1 : i64, head_unboxed = true} : (i64, !eco.value) -> !eco.value
    return %r : !eco.value
  }
  // boxed elements: a list -> its head + acc
  func.func private @headSum(%l: !eco.value, %acc: i64) -> i64 {
    %h = "eco.project.list_head"(%l) : (!eco.value) -> i64
    %r = arith.addi %h, %acc : i64
    return %r : i64
  }
  func.func private @single(%x: i64) -> !eco.value {
    %e = eco.constant Empty : !eco.value
    %r = "eco.construct.list"(%x, %e) {head_kind = 1 : i64, head_unboxed = true} : (i64, !eco.value) -> !eco.value
    return %r : !eco.value
  }
  func.func @main() -> i64 {
    %c0 = arith.constant 0 : i64
    %c4 = arith.constant 4 : i64
    %c5 = arith.constant 5 : i64
    %cm3 = arith.constant -3 : i64
    %c10 = arith.constant 10 : i64
    %c7 = arith.constant 7 : i64
    %f0 = arith.constant 0.0 : f64
    %cinit = "eco.papCreate"() {arity = 1 : i64, function = @init3, num_captured = 0 : i64} : () -> !eco.value
    %a = "eco.array.initialize"(%cinit, %c5, %c0) <{callee = @init3, elem_kind = 0 : i64, result_kind = 1 : i64}> : (!eco.value, i64, i64) -> !eco.value
    %csq = "eco.papCreate"() {arity = 1 : i64, function = @sq, num_captured = 0 : i64} : () -> !eco.value
    %b = "eco.array.map"(%csq, %a) <{callee = @sq, elem_kind = 1 : i64, result_kind = 1 : i64}> : (!eco.value, !eco.value) -> !eco.value
    %cdig = "eco.papCreate"() {arity = 2 : i64, function = @digit, num_captured = 0 : i64} : () -> !eco.value
    %c1 = arith.constant 1 : i64
    %d = "eco.array.initialize"(%cinit, %c4, %c1) <{callee = @init3, elem_kind = 0 : i64, result_kind = 1 : i64}> : (!eco.value, i64, i64) -> !eco.value
    %sl = "eco.array.foldl"(%cdig, %c0, %d) <{callee = @digit, elem_kind = 1 : i64, result_kind = 1 : i64}> : (!eco.value, i64, !eco.value) -> i64
    %sr = "eco.array.foldr"(%cdig, %c0, %d) <{callee = @digit, elem_kind = 1 : i64, result_kind = 1 : i64}> : (!eco.value, i64, !eco.value) -> i64
    %ssq = "eco.array.foldl"(%cdig, %c0, %b) <{callee = @digit, elem_kind = 1 : i64, result_kind = 1 : i64}> : (!eco.value, i64, !eco.value) -> i64
    eco.dbg %sl, %sr, %ssq : i64, i64, i64
    %ctoF = "eco.papCreate"() {arity = 1 : i64, function = @toF, num_captured = 0 : i64} : () -> !eco.value
    %fa = "eco.array.map"(%ctoF, %a) <{callee = @toF, elem_kind = 1 : i64, result_kind = 2 : i64}> : (!eco.value, !eco.value) -> !eco.value
    %caddF = "eco.papCreate"() {arity = 2 : i64, function = @addF, num_captured = 0 : i64} : () -> !eco.value
    %fs = "eco.array.foldr"(%caddF, %f0, %fa) <{callee = @addF, elem_kind = 2 : i64, result_kind = 2 : i64}> : (!eco.value, f64, !eco.value) -> f64
    %cpi = "eco.papCreate"() {arity = 2 : i64, function = @pairIdx, num_captured = 0 : i64} : () -> !eco.value
    %ia = "eco.array.indexed_map"(%cpi, %c10, %a) <{callee = @pairIdx, elem_kind = 1 : i64, result_kind = 1 : i64}> : (!eco.value, i64, !eco.value) -> !eco.value
    %cadd = "eco.papCreate"() {arity = 2 : i64, function = @addk$cap, num_captured = 0 : i64} : () -> !eco.value
    %isum = "eco.array.foldl"(%cadd, %c0, %ia) <{callee = @addk$cap, elem_kind = 1 : i64, result_kind = 1 : i64}> : (!eco.value, i64, !eco.value) -> i64
    %cchr = "eco.papCreate"() {arity = 1 : i64, function = @chr, num_captured = 0 : i64} : () -> !eco.value
    %ca = "eco.array.initialize"(%cchr, %c5, %c0) <{callee = @chr, elem_kind = 0 : i64, result_kind = 3 : i64}> : (!eco.value, i64, i64) -> !eco.value
    %csumC = "eco.papCreate"() {arity = 2 : i64, function = @sumC, num_captured = 0 : i64} : () -> !eco.value
    %csum = "eco.array.foldl"(%csumC, %c0, %ca) <{callee = @sumC, elem_kind = 3 : i64, result_kind = 1 : i64}> : (!eco.value, i64, !eco.value) -> i64
    eco.dbg %fs, %isum, %csum : f64, i64, i64
    // captures: map (x + 7) with the capture an operand of the op
    %ck = "eco.papCreate"(%c7) {arity = 2 : i64, function = @addk$cap, num_captured = 1 : i64, slot_kinds = array<i8: 1>} : (i64) -> !eco.value
    %k = "eco.project.closure"(%ck) {index = 0 : i64, is_unboxed = true} : (!eco.value) -> i64
    %ka = "eco.array.map"(%ck, %a, %k) <{callee = @addk$cap, elem_kind = 1 : i64, result_kind = 1 : i64}> : (!eco.value, !eco.value, i64) -> !eco.value
    %ksum = "eco.array.foldl"(%cdig, %c0, %ka) <{callee = @digit, elem_kind = 1 : i64, result_kind = 1 : i64}> : (!eco.value, i64, !eco.value) -> i64
    // a boxed accumulator: foldr (::) [] a is the list of a
    %e = eco.constant Empty : !eco.value
    %ccons = "eco.papCreate"() {arity = 2 : i64, function = @cons, num_captured = 0 : i64} : () -> !eco.value
    %lst = "eco.array.foldr"(%ccons, %e, %a) <{callee = @cons, elem_kind = 1 : i64, result_kind = 0 : i64}> : (!eco.value, !eco.value, !eco.value) -> !eco.value
    %ll = "eco.list.length"(%lst) : (!eco.value) -> i64
    %lh = "eco.project.list_head"(%lst) : (!eco.value) -> i64
    // boxed elements: an array of singleton lists, summed through their heads
    %csingle = "eco.papCreate"() {arity = 1 : i64, function = @single, num_captured = 0 : i64} : () -> !eco.value
    %oa = "eco.array.map"(%csingle, %a) <{callee = @single, elem_kind = 1 : i64, result_kind = 0 : i64}> : (!eco.value, !eco.value) -> !eco.value
    %chs = "eco.papCreate"() {arity = 2 : i64, function = @headSum, num_captured = 0 : i64} : () -> !eco.value
    %osum = "eco.array.foldr"(%chs, %c0, %oa) <{callee = @headSum, elem_kind = 0 : i64, result_kind = 1 : i64}> : (!eco.value, i64, !eco.value) -> i64
    eco.dbg %ksum, %ll, %lh, %osum : i64, i64, i64, i64
    // empty arrays: initialize of a negative size calls nothing; map and folds over it neither
    %z = "eco.array.initialize"(%cinit, %cm3, %c0) <{callee = @init3, elem_kind = 0 : i64, result_kind = 1 : i64}> : (!eco.value, i64, i64) -> !eco.value
    %zm = "eco.array.map"(%csq, %z) <{callee = @sq, elem_kind = 1 : i64, result_kind = 1 : i64}> : (!eco.value, !eco.value) -> !eco.value
    %zf = "eco.array.map"(%ctoF, %zm) <{callee = @toF, elem_kind = 1 : i64, result_kind = 2 : i64}> : (!eco.value, !eco.value) -> !eco.value
    %zs = "eco.array.foldl"(%cdig, %c7, %zm) <{callee = @digit, elem_kind = 1 : i64, result_kind = 1 : i64}> : (!eco.value, i64, !eco.value) -> i64
    %zfs = "eco.array.foldr"(%caddF, %f0, %zf) <{callee = @addF, elem_kind = 2 : i64, result_kind = 2 : i64}> : (!eco.value, f64, !eco.value) -> f64
    %zo = "eco.array.map"(%csingle, %z) <{callee = @single, elem_kind = 1 : i64, result_kind = 0 : i64}> : (!eco.value, !eco.value) -> !eco.value
    %zos = "eco.array.foldl"(%chs, %c5, %zo) <{callee = @headSum, elem_kind = 0 : i64, result_kind = 1 : i64}> : (!eco.value, i64, !eco.value) -> i64
    %zc = "eco.array.indexed_map"(%cpi, %c10, %zm) <{callee = @pairIdx, elem_kind = 1 : i64, result_kind = 1 : i64}> : (!eco.value, i64, !eco.value) -> !eco.value
    %zcs = "eco.array.foldr"(%cdig, %c4, %zc) <{callee = @digit, elem_kind = 1 : i64, result_kind = 1 : i64}> : (!eco.value, i64, !eco.value) -> i64
    eco.dbg %zs, %zfs, %zos, %zcs : i64, f64, i64, i64
    return %c0 : i64
  }
}
