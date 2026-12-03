// RUN: %ecoc %s -emit=jit 2>&1 | %FileCheck %s
//
// plans/eco-span-03 P3: eco.array.template expanded by EcoSpanTemplate. Over the
// Int array [1, 2, 3]: map with a direct callee and through the closure
// (segmentation_unknown papExtend), indexed_map (offset 100), initialize
// (size 3, offset 10), and foldl / foldr with a callee whose result shows the
// order (acc * 10 + x).

// CHECK: [eco.dbg] 3
// CHECK: [eco.dbg] 5
// CHECK: [eco.dbg] 7
// CHECK: [eco.dbg] 3
// CHECK: [eco.dbg] 7
// CHECK: [eco.dbg] 101
// CHECK: [eco.dbg] 105
// CHECK: [eco.dbg] 21
// CHECK: [eco.dbg] 25
// CHECK: [eco.dbg] 123
// CHECK: [eco.dbg] 321
// CHECK: [eco.dbg] 321

module {
  func.func @twice_plus1(%x: i64) -> i64 {
    %c2 = arith.constant 2 : i64
    %c1 = arith.constant 1 : i64
    %m = arith.muli %x, %c2 : i64
    %r = arith.addi %m, %c1 : i64
    return %r : i64
  }

  func.func @add2(%i: i64, %x: i64) -> i64 {
    %r = arith.addi %i, %x : i64
    return %r : i64
  }

  func.func @shift(%x: i64, %acc: i64) -> i64 {
    %c10 = arith.constant 10 : i64
    %m = arith.muli %acc, %c10 : i64
    %r = arith.addi %m, %x : i64
    return %r : i64
  }

  func.func @print3(%a: !eco.value, %i0: i64, %i2: i64) -> i64 {
    %c = eco.span.cursor array %a : !eco.value -> !eco.span.cursor<int>
    %x0 = eco.span.load array %a, %c, %i0 : !eco.span.cursor<int> -> i64
    %x2 = eco.span.load array %a, %c, %i2 : !eco.span.cursor<int> -> i64
    eco.dbg %x0 : i64
    eco.dbg %x2 : i64
    return %i0 : i64
  }

  func.func @main() -> i64 {
    %n3 = arith.constant 3 : i32
    %i0 = arith.constant 0 : i64
    %i1 = arith.constant 1 : i64
    %i2 = arith.constant 2 : i64
    %v3 = arith.constant 3 : i64
    %arr, %w = eco.span.alloc array %n3 : i32 -> !eco.value, !eco.span.cursor<int>
    eco.span.store array %arr, %w, %i0, %i1 : !eco.span.cursor<int>, i64
    eco.span.store array %arr, %w, %i1, %i2 : !eco.span.cursor<int>, i64
    eco.span.store array %arr, %w, %i2, %v3 : !eco.span.cursor<int>, i64
    eco.span.finish %arr, %w : !eco.value, !eco.span.cursor<int>

    %f = "eco.papCreate"() {arity = 1 : i64, function = @twice_plus1, num_captured = 0 : i64, _result_kind = 1 : i8} : () -> !eco.value
    %m1 = "eco.array.template"(%f, %arr) {kind = 0 : i64, num_args = 1 : i64, elem_kind = 1 : i64, result_kind = 1 : i64, callee = @twice_plus1} : (!eco.value, !eco.value) -> !eco.value
    %m1c = eco.span.cursor array %m1 : !eco.value -> !eco.span.cursor<int>
    %m1x0 = eco.span.load array %m1, %m1c, %i0 : !eco.span.cursor<int> -> i64
    %m1x1 = eco.span.load array %m1, %m1c, %i1 : !eco.span.cursor<int> -> i64
    %m1x2 = eco.span.load array %m1, %m1c, %i2 : !eco.span.cursor<int> -> i64
    eco.dbg %m1x0 : i64
    eco.dbg %m1x1 : i64
    eco.dbg %m1x2 : i64

    %m2 = "eco.array.template"(%f, %arr) {kind = 0 : i64, num_args = 1 : i64, elem_kind = 1 : i64, result_kind = 1 : i64} : (!eco.value, !eco.value) -> !eco.value
    %p2 = func.call @print3(%m2, %i0, %i2) : (!eco.value, i64, i64) -> i64

    %off = arith.constant 100 : i64
    %g = "eco.papCreate"() {arity = 2 : i64, function = @add2, num_captured = 0 : i64, _result_kind = 1 : i8} : () -> !eco.value
    %im = "eco.array.template"(%g, %off, %arr) {kind = 1 : i64, num_args = 2 : i64, elem_kind = 1 : i64, result_kind = 1 : i64} : (!eco.value, i64, !eco.value) -> !eco.value
    %p3 = func.call @print3(%im, %i0, %i2) : (!eco.value, i64, i64) -> i64

    %off10 = arith.constant 10 : i64
    %ini = "eco.array.template"(%f, %v3, %off10) {kind = 2 : i64, num_args = 2 : i64, elem_kind = 0 : i64, result_kind = 1 : i64, callee = @twice_plus1} : (!eco.value, i64, i64) -> !eco.value
    %p4 = func.call @print3(%ini, %i0, %i2) : (!eco.value, i64, i64) -> i64

    %h = "eco.papCreate"() {arity = 2 : i64, function = @shift, num_captured = 0 : i64, _result_kind = 1 : i8} : () -> !eco.value
    %fl = "eco.array.template"(%h, %i0, %arr) {kind = 3 : i64, num_args = 2 : i64, elem_kind = 1 : i64, result_kind = 1 : i64, callee = @shift} : (!eco.value, i64, !eco.value) -> i64
    eco.dbg %fl : i64
    %fr = "eco.array.template"(%h, %i0, %arr) {kind = 4 : i64, num_args = 2 : i64, elem_kind = 1 : i64, result_kind = 1 : i64, callee = @shift} : (!eco.value, i64, !eco.value) -> i64
    eco.dbg %fr : i64
    %frg = "eco.array.template"(%h, %i0, %arr) {kind = 4 : i64, num_args = 2 : i64, elem_kind = 1 : i64, result_kind = 1 : i64} : (!eco.value, i64, !eco.value) -> i64
    eco.dbg %frg : i64
    return %i0 : i64
  }
}
