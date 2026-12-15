// The list tag peepholes (JVM phase 6 K2, JVM_CGEN_011; EcoToJvmHeap.cpp lowerTagTest): an
// eco.get_tag used only by compares with 0xFFFD becomes `== Empty.INSTANCE` (@sum's loop test, @len's
// `!=` with the constant first, @tags' third test), and one used only by compares with 1 on a value proven
// a list (projected by list_head/list_tail, or a list_tail result) becomes `instanceof Cons` (@len). A
// value with no proof keeps Rt.getTag: @tags tests a constructor of tag 1, True, Empty, a Just and a list
// against 1 (eq and ne), 0xFFFD, and 0 and 0xFFFD from one get_tag (mixed uses: not elided). The JVM
// dialect fixture list-tag-tests.mlir checks which ops are emitted. Expected output: native
// `ecoc -emit=jit` of this file (2026-12-14).
// CHECK: [eco.dbg] 42
// CHECK: [eco.dbg] 0
// CHECK: [eco.dbg] 3
// CHECK: [eco.dbg] 0
// CHECK: [eco.dbg] 1
// CHECK: [eco.dbg] 0
// CHECK: [eco.dbg] 0
// CHECK: [eco.dbg] 0
// CHECK: [eco.dbg] 0
// CHECK: [eco.dbg] 1
// CHECK: [eco.dbg] 0
// CHECK: [eco.dbg] 0
// CHECK: [eco.dbg] 0
// CHECK: [eco.dbg] 0
// CHECK: [eco.dbg] 0
// CHECK: [eco.dbg] 1
// CHECK: [eco.dbg] 1
// CHECK: [eco.dbg] 0
// CHECK: [eco.dbg] 1
// CHECK: [eco.dbg] 0
// CHECK: [eco.dbg] 1
// CHECK: [eco.dbg] 0
// CHECK: [eco.dbg] 1
// CHECK: [eco.dbg] 0
// CHECK: [eco.dbg] 1
// CHECK: [eco.dbg] 0
// CHECK: [eco.dbg] 0
// CHECK: [eco.dbg] 0
// CHECK: [eco.dbg] 0
module {
  // sum xs, the compiler's list walk: the loop test is `get_tag l == 0xFFFD` (Empty).
  func.func private @sum(%xs: !eco.value) -> i64 {
    %z = arith.constant 0 : i64
    %acc, %rest = scf.while (%a = %z, %l = %xs) : (i64, !eco.value) -> (i64, !eco.value) {
      %t = eco.get_tag %l : !eco.value -> i32
      %nil = arith.constant 65533 : i32
      %isnil = arith.cmpi eq, %t, %nil : i32
      %true = arith.constant true
      %cons = arith.xori %isnil, %true : i1
      scf.condition(%cons) %a, %l : i64, !eco.value
    } do {
    ^bb0(%a: i64, %l: !eco.value):
      %h = eco.project.list_head %l : !eco.value -> i64
      %tl = eco.project.list_tail %l : !eco.value -> !eco.value
      %a2 = arith.addi %a, %h : i64
      scf.yield %a2, %tl : i64, !eco.value
    }
    eco.return %acc : i64
  }

  // length xs by recursion, the case's cons test `get_tag xs == 1` (xs is projected in the cons arm),
  // and a second test of the tail `!= 0xFFFD`.
  func.func private @len(%xs: !eco.value) -> i64 {
    %t = eco.get_tag %xs : !eco.value -> i32
    %c1 = arith.constant 1 : i32
    %iscons = arith.cmpi eq, %t, %c1 : i32
    %r = eco.case %iscons : i1 [1, 0] -> (i64) {case_kind = "bool"} {
      %tl = eco.project.list_tail %xs : !eco.value -> !eco.value
      %t2 = eco.get_tag %tl : !eco.value -> i32
      %nil = arith.constant 65533 : i32
      %more = arith.cmpi ne, %nil, %t2 : i32
      %n = eco.case %more : i1 [1, 0] -> (i64) {case_kind = "bool"} {
        %m = "eco.call"(%tl) <{callee = @len}> : (!eco.value) -> i64
        %one = arith.constant 1 : i64
        %m1 = arith.addi %m, %one : i64
        eco.yield %m1 : i64
      }, {
        %one = arith.constant 1 : i64
        eco.yield %one : i64
      }
      eco.yield %n : i64
    }, {
      %zero = arith.constant 0 : i64
      eco.yield %zero : i64
    }
    eco.return %r : i64
  }

  // A tag test of a value not proven a list keeps the full tag: a constructor of tag 1, True, Empty,
  // a Just (tag 0); compared with 1 (eq and ne), with 0xFFFD, and with both 0 and 0xFFFD (mixed uses).
  func.func private @tags(%v: !eco.value) -> i64 {
    %t = eco.get_tag %v : !eco.value -> i32
    %c1 = arith.constant 1 : i32
    %is1 = arith.cmpi eq, %t, %c1 : i32
    %ext1 = arith.extui %is1 : i1 to i64
    eco.dbg %ext1 : i64
    %t2 = eco.get_tag %v : !eco.value -> i32
    %not1 = arith.cmpi ne, %c1, %t2 : i32
    %ext2 = arith.extui %not1 : i1 to i64
    eco.dbg %ext2 : i64
    %t3 = eco.get_tag %v : !eco.value -> i32
    %nil = arith.constant 65533 : i32
    %isnil = arith.cmpi eq, %t3, %nil : i32
    %ext3 = arith.extui %isnil : i1 to i64
    eco.dbg %ext3 : i64
    %t4 = eco.get_tag %v : !eco.value -> i32
    %c0 = arith.constant 0 : i32
    %is0 = arith.cmpi eq, %t4, %c0 : i32
    %isnil4 = arith.cmpi eq, %t4, %nil : i32
    %ext4 = arith.extui %is0 : i1 to i64
    %ext5 = arith.extui %isnil4 : i1 to i64
    eco.dbg %ext4 : i64
    eco.dbg %ext5 : i64
    %r = arith.constant 0 : i64
    eco.return %r : i64
  }

  func.func @main() -> i64 {
    %e = eco.constant Empty : !eco.value
    %x1 = arith.constant 5 : i64
    %x2 = arith.constant 7 : i64
    %x3 = arith.constant 30 : i64
    %l1 = "eco.construct.list"(%x3, %e) {head_kind = 1 : i64, head_unboxed = true} : (i64, !eco.value) -> !eco.value
    %l2 = "eco.construct.list"(%x2, %l1) {head_kind = 1 : i64, head_unboxed = true} : (i64, !eco.value) -> !eco.value
    %l3 = "eco.construct.list"(%x1, %l2) {head_kind = 1 : i64, head_unboxed = true} : (i64, !eco.value) -> !eco.value
    %s = "eco.call"(%l3) <{callee = @sum}> : (!eco.value) -> i64
    eco.dbg %s : i64
    %s0 = "eco.call"(%e) <{callee = @sum}> : (!eco.value) -> i64
    eco.dbg %s0 : i64
    %n = "eco.call"(%l3) <{callee = @len}> : (!eco.value) -> i64
    eco.dbg %n : i64
    %n0 = "eco.call"(%e) <{callee = @len}> : (!eco.value) -> i64
    eco.dbg %n0 : i64
    %k = arith.constant 9 : i64
    %c = eco.construct.custom(%k) <tag = 1, size = 1, constructor = "B", slot_kinds = [1]> : (i64) -> !eco.value
    %r1 = "eco.call"(%c) <{callee = @tags}> : (!eco.value) -> i64
    %tr = eco.constant True : !eco.value
    %r2 = "eco.call"(%tr) <{callee = @tags}> : (!eco.value) -> i64
    %r3 = "eco.call"(%e) <{callee = @tags}> : (!eco.value) -> i64
    %j = eco.construct.custom(%k) <tag = 0, size = 1, constructor = "Just", slot_kinds = [1]> : (i64) -> !eco.value
    %r4 = "eco.call"(%j) <{callee = @tags}> : (!eco.value) -> i64
    %r5 = "eco.call"(%l3) <{callee = @tags}> : (!eco.value) -> i64
    %zero = arith.constant 0 : i64
    return %zero : i64
  }
}
