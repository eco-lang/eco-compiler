// eco.case dispatch agrees with the native lowering (E3), including keys that match no tag:
// a two-way case that EcoControlFlowToSCF lowers to scf.if (every region yields, no joinpoint
// ancestor, no nested str case) takes region 1 iff the key equals tags[1], else region 0; every
// other case takes the first region whose tag equals the key, else the last.
// Expected output: native `ecoc -emit=jit` (2026-12-12), its banner lines aside.
// CHECK: [eco.dbg] 10
// CHECK: [eco.dbg] 11
// CHECK: [eco.dbg] 10
// CHECK: [eco.dbg] 20
// CHECK: [eco.dbg] 21
// CHECK: [eco.dbg] 20
// CHECK: [eco.dbg] 40
// CHECK: [eco.dbg] 41
// CHECK: [eco.dbg] 50
// CHECK: [eco.dbg] 50
// CHECK: [eco.dbg] 60
// CHECK: [eco.dbg] 61
// CHECK: [eco.dbg] 62
// CHECK: [eco.dbg] 71
// CHECK: [eco.dbg] 72
// CHECK: [eco.dbg] 80
// CHECK: [eco.dbg] 81
// CHECK: [eco.dbg] 82
module {
  func.func private @two_ctor(%v: !eco.value) -> i64 {
    %r = eco.case %v : !eco.value [0, 1] -> (i64) {case_kind = "ctor"} {
      %a = arith.constant 10 : i64
      eco.yield %a : i64
    }, {
      %b = arith.constant 11 : i64
      eco.yield %b : i64
    }
    return %r : i64
  }
  func.func private @two_int(%n: i64) -> i64 {
    %r = eco.case %n : i64 [5, 7] -> (i64) {case_kind = "int"} {
      %a = arith.constant 20 : i64
      eco.yield %a : i64
    }, {
      %b = arith.constant 21 : i64
      eco.yield %b : i64
    }
    return %r : i64
  }
  func.func private @two_bool(%c: i1) -> i64 {
    %r = eco.case %c : i1 [1, 0] -> (i64) {case_kind = "ctor"} {
      %a = arith.constant 40 : i64
      eco.yield %a : i64
    }, {
      %b = arith.constant 41 : i64
      eco.yield %b : i64
    }
    return %r : i64
  }
  func.func private @two_chr(%c: i32) -> i64 {
    %r = eco.case %c : i32 [65, 66] -> (i64) {case_kind = "chr"} {
      %a = arith.constant 50 : i64
      eco.yield %a : i64
    }, {
      %b = arith.constant 51 : i64
      eco.yield %b : i64
    }
    return %r : i64
  }
  // A nested str case keeps the outer two-way case out of the scf.if rule.
  func.func private @two_ctor_nested_str(%v: !eco.value, %s: !eco.value) -> i64 {
    %r = eco.case %v : !eco.value [0, 1] -> (i64) {case_kind = "ctor"} {
      %i = eco.case %s : !eco.value [0, 1] -> (i64) {case_kind = "str", string_patterns = ["x"]} {
        %a = arith.constant 60 : i64
        eco.yield %a : i64
      }, {
        %b = arith.constant 61 : i64
        eco.yield %b : i64
      }
      eco.yield %i : i64
    }, {
      %c = arith.constant 62 : i64
      eco.yield %c : i64
    }
    return %r : i64
  }
  func.func private @multi_ctor(%v: !eco.value) -> i64 {
    %r = eco.case %v : !eco.value [0, 1, 2] -> (i64) {case_kind = "ctor"} {
      %a = arith.constant 70 : i64
      eco.yield %a : i64
    }, {
      %b = arith.constant 71 : i64
      eco.yield %b : i64
    }, {
      %c = arith.constant 72 : i64
      eco.yield %c : i64
    }
    return %r : i64
  }
  func.func private @multi_int_large(%n: i64) -> i64 {
    %r = eco.case %n : i64 [5000000000, -3, 0] -> (i64) {case_kind = "int"} {
      %a = arith.constant 80 : i64
      eco.yield %a : i64
    }, {
      %b = arith.constant 81 : i64
      eco.yield %b : i64
    }, {
      %c = arith.constant 82 : i64
      eco.yield %c : i64
    }
    return %r : i64
  }
  func.func @main() -> i64 {
    %nil = eco.constant Empty : !eco.value
    %t0 = eco.construct.custom(%nil) <{slot_kinds = array<i8: 0>, tag = 0 : i64, size = 1 : i64}> : (!eco.value) -> !eco.value
    %t1 = eco.construct.custom(%nil) <{slot_kinds = array<i8: 0>, tag = 1 : i64, size = 1 : i64}> : (!eco.value) -> !eco.value
    %t3 = eco.construct.custom(%nil) <{slot_kinds = array<i8: 0>, tag = 3 : i64, size = 1 : i64}> : (!eco.value) -> !eco.value
    %r1 = func.call @two_ctor(%t0) : (!eco.value) -> i64
    eco.dbg %r1 : i64
    %r2 = func.call @two_ctor(%t1) : (!eco.value) -> i64
    eco.dbg %r2 : i64
    %r3 = func.call @two_ctor(%t3) : (!eco.value) -> i64
    eco.dbg %r3 : i64
    %c5 = arith.constant 5 : i64
    %c7 = arith.constant 7 : i64
    %c9 = arith.constant 9 : i64
    %r4 = func.call @two_int(%c5) : (i64) -> i64
    eco.dbg %r4 : i64
    %r5 = func.call @two_int(%c7) : (i64) -> i64
    eco.dbg %r5 : i64
    %r6 = func.call @two_int(%c9) : (i64) -> i64
    eco.dbg %r6 : i64
    %true = arith.constant true
    %false = arith.constant false
    %r9 = func.call @two_bool(%true) : (i1) -> i64
    eco.dbg %r9 : i64
    %r10 = func.call @two_bool(%false) : (i1) -> i64
    eco.dbg %r10 : i64
    %cA = arith.constant 65 : i32
    %cZ = arith.constant 90 : i32
    %r11 = func.call @two_chr(%cA) : (i32) -> i64
    eco.dbg %r11 : i64
    %r12 = func.call @two_chr(%cZ) : (i32) -> i64
    eco.dbg %r12 : i64
    %sx = eco.string_literal "x" : !eco.value
    %sy = eco.string_literal "y" : !eco.value
    %r13 = func.call @two_ctor_nested_str(%t0, %sx) : (!eco.value, !eco.value) -> i64
    eco.dbg %r13 : i64
    %r14 = func.call @two_ctor_nested_str(%t0, %sy) : (!eco.value, !eco.value) -> i64
    eco.dbg %r14 : i64
    %r15 = func.call @two_ctor_nested_str(%t3, %sx) : (!eco.value, !eco.value) -> i64
    eco.dbg %r15 : i64
    %r16 = func.call @multi_ctor(%t1) : (!eco.value) -> i64
    eco.dbg %r16 : i64
    %r17 = func.call @multi_ctor(%t3) : (!eco.value) -> i64
    eco.dbg %r17 : i64
    %big = arith.constant 5000000000 : i64
    %m3 = arith.constant -3 : i64
    %r18 = func.call @multi_int_large(%big) : (i64) -> i64
    eco.dbg %r18 : i64
    %r19 = func.call @multi_int_large(%m3) : (i64) -> i64
    eco.dbg %r19 : i64
    %r20 = func.call @multi_int_large(%c9) : (i64) -> i64
    eco.dbg %r20 : i64
    %z = arith.constant 0 : i64
    return %z : i64
  }
}
