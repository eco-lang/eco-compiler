// RUN: %ecoc %s -emit=mlir-opt 2>&1 | %FileCheck %s
//
// EcoListTemplate turns the prepends of a self-recursive function, and of a loop with an accumulator,
// into pushes on the scratch stack. A prepend or a self-call that was made before the branch that
// yields it runs whichever branch is taken, so its pushes would leave elements that are not in the
// list. The pass must leave such a function as it is.
//
// list_build_inside_branch.mlir has the same functions with the value made inside the branch, which are
// rewritten. test/elm-core/src/ListBuildOutsideBranchTest.elm runs programs with these shapes.
//
//   rec_out:  let rest = f t in h :: (if h == 5 then [] else rest)
//   loop_out: let r = h :: acc in loop (if h == 5 then acc else r) t
//
// CHECK-NOT: eco_scratch
// CHECK-LABEL: @rec_out(
// CHECK: eco.construct.list
// CHECK-LABEL: @loop_out(
// CHECK: eco.construct.list
// CHECK-LABEL: @main(

module {
  func.func private @rec_out(%xs: !eco.value) -> !eco.value attributes {eco.list_chunks} {
    %tag = eco.get_tag %xs : !eco.value -> i32
    %nil = arith.constant 65533 : i32
    %isNil = arith.cmpi eq, %tag, %nil : i32
    %r = scf.if %isNil -> (!eco.value) {
      %e = eco.constant Empty : !eco.value
      scf.yield %e : !eco.value
    } else {
      %h = eco.project.list_head %xs : !eco.value -> i64
      %t = eco.project.list_tail %xs : !eco.value -> !eco.value
      %rest = "eco.call"(%t) <{callee = @rec_out}> : (!eco.value) -> !eco.value
      %c5 = arith.constant 5 : i64
      %stop = arith.cmpi eq, %h, %c5 : i64
      %tail = scf.if %stop -> (!eco.value) {
        %e = eco.constant Empty : !eco.value
        scf.yield %e : !eco.value
      } else {
        scf.yield %rest : !eco.value
      }
      %l = eco.construct.list %h, %tail <head_unboxed = true, head_kind = 1> : i64, !eco.value -> !eco.value
      scf.yield %l : !eco.value
    }
    eco.return %r : !eco.value
  }

  func.func private @loop_out(%acc0: !eco.value, %xs0: !eco.value) -> !eco.value attributes {eco.list_chunks} {
    %r:2 = scf.while (%acc = %acc0, %xs = %xs0) : (!eco.value, !eco.value) -> (!eco.value, !eco.value) {
      %tag = eco.get_tag %xs : !eco.value -> i32
      %nil = arith.constant 65533 : i32
      %more = arith.cmpi ne, %tag, %nil : i32
      scf.condition(%more) %acc, %xs : !eco.value, !eco.value
    } do {
    ^bb0(%acc: !eco.value, %xs: !eco.value):
      %h = eco.project.list_head %xs : !eco.value -> i64
      %t = eco.project.list_tail %xs : !eco.value -> !eco.value
      %l = eco.construct.list %h, %acc <head_unboxed = true, head_kind = 1> : i64, !eco.value -> !eco.value
      %c5 = arith.constant 5 : i64
      %skip = arith.cmpi eq, %h, %c5 : i64
      %next = scf.if %skip -> (!eco.value) {
        scf.yield %acc : !eco.value
      } else {
        scf.yield %l : !eco.value
      }
      scf.yield %next, %t : !eco.value, !eco.value
    }
    eco.return %r#0 : !eco.value
  }

  func.func @main() -> i64 attributes {eco.list_chunks} {
    %e = eco.constant Empty : !eco.value
    %a = "eco.call"(%e) <{callee = @rec_out}> : (!eco.value) -> !eco.value
    %b = "eco.call"(%e, %a) <{callee = @loop_out}> : (!eco.value, !eco.value) -> !eco.value
    eco.dbg %b : !eco.value
    %z = arith.constant 0 : i64
    return %z : i64
  }
}
