// RUN: %ecoc %s -emit=llvm -opt 2>&1 | %FileCheck %s
//
// plans/eco-span-06 D2: a template op that names its callback (`callee`) calls it directly, and LLVM's
// inliner then pastes a small callee into the loop, so a kernel callback whose forwarder is an intrinsic
// (`(+)` as `eco.int.add`, a Char case mapping as arithmetic) costs no call per element. The callback
// operand is a closure of an unrelated function, so a closure wrapper cannot be the caller of a callee:
// any `call` of one left in the optimized IR is the template's.

// CHECK-LABEL: define {{.*}}@sum(
// CHECK-NOT: call {{.*}}@plus(
// CHECK-NOT: call {{.*}}@twice(
// CHECK-NOT: call {{.*}}@shift(

module {
  func.func @unused(%x: i64) -> i64 {
    return %x : i64
  }
  func.func @plus(%x: i64, %acc: i64) -> i64 {
    %r = eco.int.add %x, %acc : i64
    return %r : i64
  }
  func.func @twice(%x: i64) -> i64 {
    %c2 = arith.constant 2 : i64
    %r = arith.muli %x, %c2 : i64
    return %r : i64
  }
  func.func @shift(%c: i32) -> i32 {
    %one = arith.constant 1 : i32
    %r = arith.addi %c, %one : i32
    return %r : i32
  }
  func.func @sum(%l: !eco.value) -> i64 {
    %z = arith.constant 0 : i64
    %f = "eco.papCreate"() <{arity = 1 : i64, function = @unused, num_captured = 0 : i64, _result_kind = 1 : i8}> : () -> !eco.value
    %r = "eco.list.foldl"(%f, %z, %l) <{in_kinds = array<i64: 1>, result_kind = 1 : i64, callee = @plus}> : (!eco.value, i64, !eco.value) -> i64
    return %r : i64
  }
  func.func @doubled(%arr: !eco.value) -> !eco.value {
    %f = "eco.papCreate"() <{arity = 1 : i64, function = @unused, num_captured = 0 : i64, _result_kind = 1 : i8}> : () -> !eco.value
    %r = "eco.array.map"(%f, %arr) {elem_kind = 1 : i64, result_kind = 1 : i64, callee = @twice} : (!eco.value, !eco.value) -> !eco.value
    return %r : !eco.value
  }
  func.func @shifted(%s: !eco.value) -> !eco.value {
    %f = "eco.papCreate"() <{arity = 1 : i64, function = @unused, num_captured = 0 : i64, _result_kind = 1 : i8}> : () -> !eco.value
    %r = "eco.string.map"(%f, %s) <{result_kind = 3 : i64, callee = @shift}> : (!eco.value, !eco.value) -> !eco.value
    return %r : !eco.value
  }
}
