// RUN: %ecoc %s -emit=jit 2>&1 | %FileCheck %s
//
// The `tag_form` attribute of eco.get_tag and of a constructor eco.case (CGEN_114) changes which tests the
// lowering makes, never the answer: each value is read with the form of its type and must give the tag that
// `eco.get_tag` without the attribute gives. The reads are in functions of their own so that no fold sees the
// value being built.

module {
  func.func private @tag_none(%v: !eco.value) -> i64 {
    %t = eco.get_tag %v : !eco.value -> i32
    %r = arith.extui %t : i32 to i64
    return %r : i64
  }
  func.func private @tag_enum(%v: !eco.value) -> i64 {
    %t = eco.get_tag %v {tag_form = "enum"} : !eco.value -> i32
    %r = arith.extui %t : i32 to i64
    return %r : i64
  }
  func.func private @tag_union(%v: !eco.value) -> i64 {
    %t = eco.get_tag %v {tag_form = "union"} : !eco.value -> i32
    %r = arith.extui %t : i32 to i64
    return %r : i64
  }
  func.func private @tag_maybe(%v: !eco.value) -> i64 {
    %t = eco.get_tag %v {tag_form = "maybe"} : !eco.value -> i32
    %r = arith.extui %t : i32 to i64
    return %r : i64
  }
  func.func private @tag_boxed(%v: !eco.value) -> i64 {
    %t = eco.get_tag %v {tag_form = "boxed"} : !eco.value -> i32
    %r = arith.extui %t : i32 to i64
    return %r : i64
  }
  func.func private @tag_list(%v: !eco.value) -> i64 {
    %t = eco.get_tag %v {tag_form = "list"} : !eco.value -> i32
    %r = arith.extui %t : i32 to i64
    return %r : i64
  }
  func.func private @case_enum(%v: !eco.value) -> i64 {
    %r = eco.case %v : !eco.value [0, 7, 1] -> (i64) {case_kind = "ctor", tag_form = "enum"} {
      %a = arith.constant 100 : i64
      eco.yield %a : i64
    }, {
      %b = arith.constant 107 : i64
      eco.yield %b : i64
    }, {
      %c = arith.constant 101 : i64
      eco.yield %c : i64
    }
    return %r : i64
  }
  func.func private @case_union(%v: !eco.value) -> i64 {
    %r = eco.case %v : !eco.value [0, 7, 1] -> (i64) {case_kind = "ctor", tag_form = "union"} {
      %a = arith.constant 100 : i64
      eco.yield %a : i64
    }, {
      %b = arith.constant 107 : i64
      eco.yield %b : i64
    }, {
      %c = arith.constant 101 : i64
      eco.yield %c : i64
    }
    return %r : i64
  }
  func.func private @case_maybe(%v: !eco.value) -> i64 {
    %r = eco.case %v : !eco.value [0, 65533, 1] -> (i64) {case_kind = "ctor", tag_form = "maybe"} {
      %a = arith.constant 100 : i64
      eco.yield %a : i64
    }, {
      %b = arith.constant 107 : i64
      eco.yield %b : i64
    }, {
      %c = arith.constant 101 : i64
      eco.yield %c : i64
    }
    return %r : i64
  }
  func.func private @case_boxed(%v: !eco.value) -> i64 {
    %r = eco.case %v : !eco.value [0, 7, 1] -> (i64) {case_kind = "ctor", tag_form = "boxed"} {
      %a = arith.constant 100 : i64
      eco.yield %a : i64
    }, {
      %b = arith.constant 107 : i64
      eco.yield %b : i64
    }, {
      %c = arith.constant 101 : i64
      eco.yield %c : i64
    }
    return %r : i64
  }

  func.func @main() -> i64 {
    %one = arith.constant 1 : i64
    %box = eco.box %one : i64 -> !eco.value
    %empty = eco.constant Empty : !eco.value
    %nullary = eco.constant.null_cons 7 : !eco.value
    %heap = eco.construct.custom(%box) <{slot_kinds = array<i8: 0>, tag = 1 : i64, size = 1 : i64}> : (!eco.value) -> !eco.value
    %cons = eco.construct.list %box, %empty <{head_unboxed = false}> : !eco.value, !eco.value -> !eco.value

    %r0 = func.call @tag_none(%nullary) : (!eco.value) -> i64
    eco.dbg %r0 : i64
    // CHECK: [eco.dbg] 7
    %r1 = func.call @tag_enum(%nullary) : (!eco.value) -> i64
    eco.dbg %r1 : i64
    // CHECK: [eco.dbg] 7
    %r2 = func.call @tag_union(%nullary) : (!eco.value) -> i64
    eco.dbg %r2 : i64
    // CHECK: [eco.dbg] 7
    %r3 = func.call @tag_none(%heap) : (!eco.value) -> i64
    eco.dbg %r3 : i64
    // CHECK: [eco.dbg] 1
    %r4 = func.call @tag_union(%heap) : (!eco.value) -> i64
    eco.dbg %r4 : i64
    // CHECK: [eco.dbg] 1
    %r5 = func.call @tag_maybe(%heap) : (!eco.value) -> i64
    eco.dbg %r5 : i64
    // CHECK: [eco.dbg] 1
    %r6 = func.call @tag_boxed(%heap) : (!eco.value) -> i64
    eco.dbg %r6 : i64
    // CHECK: [eco.dbg] 1
    %r7 = func.call @tag_none(%empty) : (!eco.value) -> i64
    eco.dbg %r7 : i64
    // CHECK: [eco.dbg] 65533
    %r8 = func.call @tag_maybe(%empty) : (!eco.value) -> i64
    eco.dbg %r8 : i64
    // CHECK: [eco.dbg] 65533
    %r9 = func.call @tag_list(%empty) : (!eco.value) -> i64
    eco.dbg %r9 : i64
    // CHECK: [eco.dbg] 65533
    %r10 = func.call @tag_none(%cons) : (!eco.value) -> i64
    eco.dbg %r10 : i64
    // CHECK: [eco.dbg] 1
    %r11 = func.call @tag_list(%cons) : (!eco.value) -> i64
    eco.dbg %r11 : i64
    // CHECK: [eco.dbg] 1
    %r12 = func.call @case_enum(%nullary) : (!eco.value) -> i64
    eco.dbg %r12 : i64
    // CHECK: [eco.dbg] 107
    %r13 = func.call @case_union(%nullary) : (!eco.value) -> i64
    eco.dbg %r13 : i64
    // CHECK: [eco.dbg] 107
    %r14 = func.call @case_union(%heap) : (!eco.value) -> i64
    eco.dbg %r14 : i64
    // CHECK: [eco.dbg] 101
    %r15 = func.call @case_maybe(%empty) : (!eco.value) -> i64
    eco.dbg %r15 : i64
    // CHECK: [eco.dbg] 107
    %r16 = func.call @case_maybe(%heap) : (!eco.value) -> i64
    eco.dbg %r16 : i64
    // CHECK: [eco.dbg] 101
    %r17 = func.call @case_boxed(%heap) : (!eco.value) -> i64
    eco.dbg %r17 : i64
    // CHECK: [eco.dbg] 101

    %zero = arith.constant 0 : i64
    return %zero : i64
  }
}
