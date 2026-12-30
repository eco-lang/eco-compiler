// RUN: %ecoc %s -emit=mlir-opt 2>&1 | %FileCheck %s
//
// EcoListTemplate turns the prepends of these functions into pushes on the scratch stack, and builds the
// list at the end. Every prepend and self-call is made in the branch that yields it.
// list_build_outside_branch.mlir has the same functions with the value made before the branch, which
// must not be rewritten.
//
//   rec_in:  h :: (if h == 5 then [] else f t)
//   loop_in: loop (if h == 5 then acc else h :: acc) t
//
// CHECK-NOT: eco.construct.list
// CHECK-LABEL: @rec_in(
// CHECK: eco_scratch_mark
// CHECK: callee = @rec_in$push
// CHECK: eco_scratch_finish_fwd
// CHECK-LABEL: @rec_in$push(
// CHECK: eco_scratch_push_scalar
// CHECK: callee = @rec_in$push
// CHECK-LABEL: @loop_in(
// CHECK: eco_scratch_mark
// CHECK: eco_scratch_push_scalar
// CHECK: eco_scratch_finish
// CHECK-LABEL: @main(
// CHECK: callee = @rec_in}

module {
  func.func private @rec_in(%xs: !eco.value) -> !eco.value attributes {eco.list_chunks} {
    %tag = eco.get_tag %xs : !eco.value -> i32
    %nil = arith.constant 65533 : i32
    %isNil = arith.cmpi eq, %tag, %nil : i32
    %r = scf.if %isNil -> (!eco.value) {
      %e = eco.constant Empty : !eco.value
      scf.yield %e : !eco.value
    } else {
      %h = eco.project.list_head %xs : !eco.value -> i64
      %t = eco.project.list_tail %xs : !eco.value -> !eco.value
      %c5 = arith.constant 5 : i64
      %stop = arith.cmpi eq, %h, %c5 : i64
      %tail = scf.if %stop -> (!eco.value) {
        %e = eco.constant Empty : !eco.value
        scf.yield %e : !eco.value
      } else {
        %rest = "eco.call"(%t) <{callee = @rec_in}> : (!eco.value) -> !eco.value
        scf.yield %rest : !eco.value
      }
      %l = eco.construct.list %h, %tail <head_unboxed = true, head_kind = 1> : i64, !eco.value -> !eco.value
      scf.yield %l : !eco.value
    }
    eco.return %r : !eco.value
  }

  func.func private @loop_in(%acc0: !eco.value, %xs0: !eco.value) -> !eco.value attributes {eco.list_chunks} {
    %r:2 = scf.while (%acc = %acc0, %xs = %xs0) : (!eco.value, !eco.value) -> (!eco.value, !eco.value) {
      %tag = eco.get_tag %xs : !eco.value -> i32
      %nil = arith.constant 65533 : i32
      %more = arith.cmpi ne, %tag, %nil : i32
      scf.condition(%more) %acc, %xs : !eco.value, !eco.value
    } do {
    ^bb0(%acc: !eco.value, %xs: !eco.value):
      %h = eco.project.list_head %xs : !eco.value -> i64
      %t = eco.project.list_tail %xs : !eco.value -> !eco.value
      %c5 = arith.constant 5 : i64
      %skip = arith.cmpi eq, %h, %c5 : i64
      %next = scf.if %skip -> (!eco.value) {
        scf.yield %acc : !eco.value
      } else {
        %l = eco.construct.list %h, %acc <head_unboxed = true, head_kind = 1> : i64, !eco.value -> !eco.value
        scf.yield %l : !eco.value
      }
      scf.yield %next, %t : !eco.value, !eco.value
    }
    eco.return %r#0 : !eco.value
  }

  func.func @main() -> i64 attributes {eco.list_chunks} {
    %e = eco.constant Empty : !eco.value
    %a = "eco.call"(%e) <{callee = @rec_in}> : (!eco.value) -> !eco.value
    %b = "eco.call"(%e, %a) <{callee = @loop_in}> : (!eco.value, !eco.value) -> !eco.value
    eco.dbg %b : !eco.value
    %z = arith.constant 0 : i64
    return %z : i64
  }
}
