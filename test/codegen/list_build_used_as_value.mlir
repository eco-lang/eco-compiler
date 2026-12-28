// RUN: %ecoc %s -emit=mlir-opt 2>&1 | %FileCheck %s
// RUN: %ecoc %s -emit=jit 2>&1 | %FileCheck %s --check-prefix=JIT
//
// EcoListTemplate decides from the body of a function alone whether it builds its list on the scratch
// stack (plans/spooky-relation-cures.md step 16). It splits the function: @upto$push pushes the
// elements and calls itself, and @upto marks the stack, calls it and builds the list. So the callers
// stay as they are, and one that takes the function as a value, as @main does here, does not take the
// fast form away from the others.
//
//   upto k n = if n <= 0 then [] else (n * k) :: upto k (n - 1)
//
// CHECK-LABEL: func.func private @upto(
// CHECK: eco_scratch_mark
// CHECK: callee = @upto$push
// CHECK: eco_scratch_finish_fwd
// CHECK-LABEL: func.func private @upto$push(
// CHECK: eco_scratch_push_scalar
// CHECK: callee = @upto$push
// CHECK-LABEL: func.func private @caller(
// CHECK-NEXT: callee = @upto}
// CHECK-NEXT: eco.return
// CHECK-LABEL: func.func @main(
// CHECK: function = @upto,
//
// JIT: [eco.dbg] [6,4,2]
// JIT: [eco.dbg] [15,10,5]

module {
  func.func private @upto(%k: i64, %n: i64) -> !eco.value attributes {eco.list_chunks} {
    %zero = arith.constant 0 : i64
    %done = arith.cmpi sle, %n, %zero : i64
    %r = scf.if %done -> (!eco.value) {
      %e = eco.constant Empty : !eco.value
      scf.yield %e : !eco.value
    } else {
      %h = eco.int.mul %n, %k : i64
      %one = arith.constant 1 : i64
      %n1 = eco.int.sub %n, %one : i64
      %t = "eco.call"(%k, %n1) <{callee = @upto}> : (i64, i64) -> !eco.value
      %l = eco.construct.list %h, %t <head_unboxed = true, head_kind = 1> : i64, !eco.value -> !eco.value
      scf.yield %l : !eco.value
    }
    eco.return %r : !eco.value
  }

  func.func private @caller(%k: i64, %n: i64) -> !eco.value {
    %r = "eco.call"(%k, %n) <{callee = @upto}> : (i64, i64) -> !eco.value
    eco.return %r : !eco.value
  }

  func.func private @apply(%f: !eco.value, %n: i64) -> !eco.value {
    %r = "eco.papExtend"(%f, %n) {
      remaining_arity = 1 : i64,
      slot_kinds = array<i8: 1>
    } : (!eco.value, i64) -> !eco.value
    eco.return %r : !eco.value
  }

  func.func @main() -> i64 {
    %c2 = arith.constant 2 : i64
    %c3 = arith.constant 3 : i64
    %c5 = arith.constant 5 : i64
    %a = "eco.call"(%c2, %c3) <{callee = @caller}> : (i64, i64) -> !eco.value
    eco.dbg %a : !eco.value
    %f = "eco.papCreate"(%c5) {
      function = @upto,
      arity = 2 : i64,
      num_captured = 1 : i64,
      slot_kinds = array<i8: 1>
    } : (i64) -> !eco.value
    %b = "eco.call"(%f, %c3) <{callee = @apply}> : (!eco.value, i64) -> !eco.value
    eco.dbg %b : !eco.value
    %z = arith.constant 0 : i64
    return %z : i64
  }
}
