// A `$hashed` worker (hashedSpine, CGEN_098; JVM phase 5 H10): @build$hashed returns the Hash.Hashed of a
// tree whose every leaf and node is a hash_slot construct and its eco.hashed.view, calling itself for
// the subtrees ("$" in a symbol is an ordinary character of the method name). The tree's stored hash, the
// walker's hash of the plain tree read back (its top-level slot), and the walker's hash of the same
// tree built without slots are equal. Every number is native's: `ecoc -emit=jit` of this file
// (2026-12-13).
// CHECK: [eco.dbg] 78689470
// CHECK: [eco.dbg] 78689470
// CHECK: [eco.dbg] 78689470
// MAP: build$hashed	eco/program/P0.build$hashed	(JJ)Ljava/lang/Object;
module {
  func.func private @build$hashed(%n: i64, %base: i64) -> !eco.value {
    %c0 = arith.constant 0 : i64
    %c1 = arith.constant 1 : i64
    %z = arith.constant 0 : i64
    %leaf = eco.int.le %n, %c0 : i64
    %r = eco.case %leaf : i1 [1, 0] -> (!eco.value) {case_kind = "bool"} {
      %l = "eco.construct.custom"(%base) {tag = 0 : i64, size = 1 : i64, slot_kinds = array<i8: 1>, hash_slot} : (i64) -> !eco.value
      %lv = eco.hashed.view %l, %z : !eco.value, i64 -> !eco.value
      eco.yield %lv : !eco.value
    }, {
      %m = eco.int.sub %n, %c1 : i64
      %a = "eco.call"(%m, %base) {callee = @build$hashed} : (i64, i64) -> !eco.value
      %b2 = eco.int.add %base, %n : i64
      %b = "eco.call"(%m, %b2) {callee = @build$hashed} : (i64, i64) -> !eco.value
      %node = "eco.construct.custom"(%a, %b) {tag = 1 : i64, size = 2 : i64, slot_kinds = array<i8: 0, 0>, hash_slot} : (!eco.value, !eco.value) -> !eco.value
      %nv = eco.hashed.view %node, %z : !eco.value, i64 -> !eco.value
      eco.yield %nv : !eco.value
    }
    return %r : !eco.value
  }

  func.func private @plain(%n: i64, %base: i64) -> !eco.value {
    %c0 = arith.constant 0 : i64
    %c1 = arith.constant 1 : i64
    %leaf = eco.int.le %n, %c0 : i64
    %r = eco.case %leaf : i1 [1, 0] -> (!eco.value) {case_kind = "bool"} {
      %l = "eco.construct.custom"(%base) {tag = 0 : i64, size = 1 : i64, slot_kinds = array<i8: 1>} : (i64) -> !eco.value
      eco.yield %l : !eco.value
    }, {
      %m = eco.int.sub %n, %c1 : i64
      %a = "eco.call"(%m, %base) {callee = @plain} : (i64, i64) -> !eco.value
      %b2 = eco.int.add %base, %n : i64
      %b = "eco.call"(%m, %b2) {callee = @plain} : (i64, i64) -> !eco.value
      %ha = "eco.call"(%a) {callee = @wrap} : (!eco.value) -> !eco.value
      %hb = "eco.call"(%b) {callee = @wrap} : (!eco.value) -> !eco.value
      %node = "eco.construct.custom"(%ha, %hb) {tag = 1 : i64, size = 2 : i64, slot_kinds = array<i8: 0, 0>} : (!eco.value, !eco.value) -> !eco.value
      eco.yield %node : !eco.value
    }
    return %r : !eco.value
  }

  // The Hash.Hashed of a plain node, made as the kernel-free way to get one natively: a slotted copy
  // of the node (one level, the same fields) and its view.
  func.func private @wrap(%v: !eco.value) -> !eco.value {
    %z = arith.constant 0 : i64
    %r = eco.case %v : !eco.value [0, 1] -> (!eco.value) {case_kind = "ctor"} {
      %x = "eco.project.custom"(%v) {field_index = 0 : i64} : (!eco.value) -> i64
      %l = "eco.construct.custom"(%x) {tag = 0 : i64, size = 1 : i64, slot_kinds = array<i8: 1>, hash_slot} : (i64) -> !eco.value
      %lv = eco.hashed.view %l, %z : !eco.value, i64 -> !eco.value
      eco.yield %lv : !eco.value
    }, {
      %a = "eco.project.custom"(%v) {field_index = 0 : i64} : (!eco.value) -> !eco.value
      %b = "eco.project.custom"(%v) {field_index = 1 : i64} : (!eco.value) -> !eco.value
      %n = "eco.construct.custom"(%a, %b) {tag = 1 : i64, size = 2 : i64, slot_kinds = array<i8: 0, 0>, hash_slot} : (!eco.value, !eco.value) -> !eco.value
      %nv = eco.hashed.view %n, %z : !eco.value, i64 -> !eco.value
      eco.yield %nv : !eco.value
    }
    return %r : !eco.value
  }

  func.func @main() -> i64 {
    %d = arith.constant 6 : i64
    %b = arith.constant -3 : i64
    %h = "eco.call"(%d, %b) {callee = @build$hashed} : (i64, i64) -> !eco.value
    %hh = eco.hash %h <{kind = "hashed"}> : !eco.value -> i64
    %v = eco.hashed.value %h : !eco.value -> !eco.value
    %hv = eco.hash %v <{kind = "value"}> : !eco.value -> i64
    %p = "eco.call"(%d, %b) {callee = @plain} : (i64, i64) -> !eco.value
    %hp = eco.hash %p <{kind = "value"}> : !eco.value -> i64
    eco.dbg %hh, %hv, %hp : i64, i64, i64
    %z = arith.constant 0 : i64
    return %z : i64
  }
}
