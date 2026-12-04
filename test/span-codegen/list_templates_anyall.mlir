// RUN: %ecoc %s -emit=jit 2>&1 | %FileCheck %s
//
// plans/eco-span-06 D3: eco.list.any and eco.list.all walk the list first to last and stop at the first
// element the callback accepts (any) or rejects (all), over a cons spine and over a chunked list (List.reverse
// builds chunks), and give elm/core's answers for the empty list (any False, all True). The noisy callbacks
// print each element they are called with, so the early exit shows: any stops at 4, all at 3.

// CHECK: [eco.dbg] 1
// CHECK-NEXT: [eco.dbg] 2
// CHECK-NEXT: [eco.dbg] 3
// CHECK-NEXT: [eco.dbg] 4
// CHECK-NEXT: [eco.dbg] True
// CHECK-NEXT: [eco.dbg] 1
// CHECK-NEXT: [eco.dbg] 2
// CHECK-NEXT: [eco.dbg] 3
// CHECK-NEXT: [eco.dbg] False
// CHECK-NEXT: [eco.dbg] False
// CHECK-NEXT: [eco.dbg] True
// CHECK-NEXT: [eco.dbg] False
// CHECK-NEXT: [eco.dbg] True
// CHECK-NEXT: [eco.dbg] True
// CHECK-NEXT: [eco.dbg] False
// CHECK-NEXT: [eco.dbg] True
// CHECK-NEXT: [eco.dbg] False

module {
  func.func @noisyGt3(%x: i64) -> !eco.value {
    eco.dbg %x : i64
    %c3 = arith.constant 3 : i64
    %t = arith.cmpi sgt, %x, %c3 : i64
    %b = eco.box %t : i1 -> !eco.value
    return %b : !eco.value
  }
  func.func @noisyLt3(%x: i64) -> !eco.value {
    eco.dbg %x : i64
    %c3 = arith.constant 3 : i64
    %t = arith.cmpi slt, %x, %c3 : i64
    %b = eco.box %t : i1 -> !eco.value
    return %b : !eco.value
  }
  func.func @gt9(%x: i64) -> !eco.value {
    %c9 = arith.constant 9 : i64
    %t = arith.cmpi sgt, %x, %c9 : i64
    %b = eco.box %t : i1 -> !eco.value
    return %b : !eco.value
  }
  func.func @pos(%x: i64) -> !eco.value {
    %c0 = arith.constant 0 : i64
    %t = arith.cmpi sgt, %x, %c0 : i64
    %b = eco.box %t : i1 -> !eco.value
    return %b : !eco.value
  }
  func.func @gt4(%x: i64) -> !eco.value {
    %c4 = arith.constant 4 : i64
    %t = arith.cmpi sgt, %x, %c4 : i64
    %b = eco.box %t : i1 -> !eco.value
    return %b : !eco.value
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
    %ch = eco.list.reverse %l1 <{kind = 1 : i64}> : !eco.value
    %f1 = "eco.papCreate"() <{arity = 1 : i64, function = @noisyGt3, num_captured = 0 : i64}> : () -> !eco.value
    %a1 = "eco.list.any"(%f1, %l1) <{in_kinds = array<i64: 1>, result_kind = 0 : i64, callee = @noisyGt3}> : (!eco.value, !eco.value) -> !eco.value
    eco.dbg %a1 : !eco.value
    %f2 = "eco.papCreate"() <{arity = 1 : i64, function = @noisyLt3, num_captured = 0 : i64}> : () -> !eco.value
    %a2 = "eco.list.all"(%f2, %l1) <{in_kinds = array<i64: 1>, result_kind = 0 : i64, callee = @noisyLt3}> : (!eco.value, !eco.value) -> !eco.value
    eco.dbg %a2 : !eco.value
    %f3 = "eco.papCreate"() <{arity = 1 : i64, function = @gt9, num_captured = 0 : i64}> : () -> !eco.value
    %a3 = "eco.list.any"(%f3, %l1) <{in_kinds = array<i64: 1>, result_kind = 0 : i64, callee = @gt9}> : (!eco.value, !eco.value) -> !eco.value
    eco.dbg %a3 : !eco.value
    %f4 = "eco.papCreate"() <{arity = 1 : i64, function = @pos, num_captured = 0 : i64}> : () -> !eco.value
    %a4 = "eco.list.all"(%f4, %l1) <{in_kinds = array<i64: 1>, result_kind = 0 : i64, callee = @pos}> : (!eco.value, !eco.value) -> !eco.value
    eco.dbg %a4 : !eco.value
    %a5 = "eco.list.any"(%f4, %nil) <{in_kinds = array<i64: 1>, result_kind = 0 : i64, callee = @pos}> : (!eco.value, !eco.value) -> !eco.value
    eco.dbg %a5 : !eco.value
    %a6 = "eco.list.all"(%f3, %nil) <{in_kinds = array<i64: 1>, result_kind = 0 : i64, callee = @gt9}> : (!eco.value, !eco.value) -> !eco.value
    eco.dbg %a6 : !eco.value
    %f5 = "eco.papCreate"() <{arity = 1 : i64, function = @gt4, num_captured = 0 : i64}> : () -> !eco.value
    %a7 = "eco.list.any"(%f5, %ch) <{in_kinds = array<i64: 1>, result_kind = 0 : i64, callee = @gt4}> : (!eco.value, !eco.value) -> !eco.value
    eco.dbg %a7 : !eco.value
    %a8 = "eco.list.all"(%f5, %ch) <{in_kinds = array<i64: 1>, result_kind = 0 : i64, callee = @gt4}> : (!eco.value, !eco.value) -> !eco.value
    eco.dbg %a8 : !eco.value
    %a9 = "eco.list.all"(%f4, %ch) <{in_kinds = array<i64: 1>, result_kind = 0 : i64, callee = @pos}> : (!eco.value, !eco.value) -> !eco.value
    eco.dbg %a9 : !eco.value
    %a10 = "eco.list.any"(%f3, %ch) <{in_kinds = array<i64: 1>, result_kind = 0 : i64}> : (!eco.value, !eco.value) -> !eco.value
    eco.dbg %a10 : !eco.value
    %z = arith.constant 0 : i64
    return %z : i64
  }
}
