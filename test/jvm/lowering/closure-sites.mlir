// Every closure site form of design_docs/jvm-backend/closures-and-calls.md §8, §9, run (checked against the
// output of the phase-3 lowering, which applied every closure generically) and inspected in SSA form by
// test/jvm/dialect/closure-sites.mlir: a traced saturating site (direct call, the creation not emitted);
// a traced typed partial application with a primitive (typed PAP class) and without (the base entry's
// generic Pap); an untraceable typed site (the runtime entry call_J_J); generic sites with a runtime
// signature, a program signature (eco/program/Fn's guarded entry), an all-boxed one and five arguments
// (Closure.apply); a stamped site with `_pap_prefix` (instanceof the typed PAP class, else the entry);
// over-application of a traced closure (the target called directly, the rest on its result); a closure of six typed captures (stackify: a constructor of many typed fields); a
// group (non-final sibling fields of the layout class); a kernel target; a wide target (129 Float
// parameters: 258 slots, the array convention); eco.project.closure of a partial application.
// CHECK: direct: 123
// CHECK: typed_pap: 456
// CHECK: direct_chain: 412
// CHECK: generic_pap: "ab"
// CHECK: all_boxed: "ba"
// CHECK: runtime_entry: 10
// CHECK: generic_runtime_entry: 11
// CHECK: program_entry: 5.5
// CHECK: pap_then_rest: 2.5
// CHECK: five: 15
// CHECK: over: 13
// CHECK: six_captures: 140
// CHECK: group: 2
// CHECK: kernel: 1
// CHECK: wide: 8256
// CHECK: stamped_pap: 234
// CHECK: stamped_generic_pap: 567
// CHECK: project_typed_pap: 430
// CHECK: project_generic_pap: 1030
"builtin.module"() ({
  "func.func"() <{function_type = (i64, i64, i64) -> i64, sym_name = "add3", sym_visibility = "private"}> ({
  ^bb0(%a: i64, %b: i64, %c: i64):
    %h = "arith.constant"() <{value = 100 : i64}> : () -> i64
    %t = "arith.constant"() <{value = 10 : i64}> : () -> i64
    %x = "eco.int.mul"(%a, %h) : (i64, i64) -> i64
    %y = "eco.int.mul"(%b, %t) : (i64, i64) -> i64
    %s = "eco.int.add"(%x, %y) : (i64, i64) -> i64
    %r = "eco.int.add"(%s, %c) : (i64, i64) -> i64
    "eco.return"(%r) : (i64) -> ()
  }) : () -> ()
  "func.func"() <{function_type = (!eco.value, !eco.value) -> !eco.value, sym_name = "pair", sym_visibility = "private"}> ({
  ^bb0(%a: !eco.value, %b: !eco.value):
    %r = "eco.string.append"(%a, %b) : (!eco.value, !eco.value) -> !eco.value
    "eco.return"(%r) : (!eco.value) -> ()
  }) : () -> ()
  "func.func"() <{function_type = (i64, !eco.value, !eco.value) -> f64, sym_name = "mixF", sym_visibility = "private"}> ({
  ^bb0(%j: i64, %a: !eco.value, %b: !eco.value):
    %f = "eco.int.toFloat"(%j) : (i64) -> f64
    %h = "arith.constant"() <{value = 0.5 : f64}> : () -> f64
    %r = "eco.float.add"(%f, %h) : (f64, f64) -> f64
    "eco.return"(%r) : (f64) -> ()
  }) : () -> ()
  "func.func"() <{function_type = (i64, i64, i64, i64, i64) -> i64, sym_name = "sum5", sym_visibility = "private"}> ({
  ^bb0(%a: i64, %b: i64, %c: i64, %d: i64, %e: i64):
    %1 = "eco.int.add"(%a, %b) : (i64, i64) -> i64
    %2 = "eco.int.add"(%1, %c) : (i64, i64) -> i64
    %3 = "eco.int.add"(%2, %d) : (i64, i64) -> i64
    %4 = "eco.int.add"(%3, %e) : (i64, i64) -> i64
    "eco.return"(%4) : (i64) -> ()
  }) : () -> ()
  "func.func"() <{function_type = (i64, f64, i32, i64, f64, i32, i64) -> i64, sym_name = "six$cap", sym_visibility = "private"}> ({
  ^bb0(%a: i64, %b: f64, %c: i32, %d: i64, %e: f64, %f: i32, %x: i64):
    %bi = "eco.float.truncate"(%b) : (f64) -> i64
    %ci = "eco.char.toInt"(%c) : (i32) -> i64
    %ei = "eco.float.truncate"(%e) : (f64) -> i64
    %fi = "eco.char.toInt"(%f) : (i32) -> i64
    %1 = "eco.int.add"(%a, %bi) : (i64, i64) -> i64
    %2 = "eco.int.add"(%1, %ci) : (i64, i64) -> i64
    %3 = "eco.int.add"(%2, %d) : (i64, i64) -> i64
    %4 = "eco.int.add"(%3, %ei) : (i64, i64) -> i64
    %5 = "eco.int.add"(%4, %fi) : (i64, i64) -> i64
    %6 = "eco.int.add"(%5, %x) : (i64, i64) -> i64
    "eco.return"(%6) : (i64) -> ()
  }) : () -> ()
  "func.func"() <{function_type = (i64) -> !eco.value, sym_name = "mk2", sym_visibility = "private"}> ({
  ^bb0(%a: i64):
    %c = "eco.papCreate"(%a) {arity = 2 : i64, function = @addk$cap, num_captured = 1 : i64, slot_kinds = array<i8: 1>} : (i64) -> !eco.value
    "eco.return"(%c) : (!eco.value) -> ()
  }) : () -> ()
  "func.func"() <{function_type = (i64, i64) -> i64, sym_name = "addk$cap", sym_visibility = "private"}> ({
  ^bb0(%k: i64, %x: i64):
    %r = "eco.int.add"(%k, %x) : (i64, i64) -> i64
    "eco.return"(%r) : (i64) -> ()
  }) : () -> ()
  "func.func"() <{function_type = (i64, !eco.value, i64) -> i64, sym_name = "ev$cap", sym_visibility = "private"}> ({
  ^bb0(%k: i64, %sib: !eco.value, %n: i64):
    %c0 = "arith.constant"() <{value = 0 : i64}> : () -> i64
    %eq = "eco.int.eq"(%n, %c0) : (i64, i64) -> i1
    %r = "eco.case"(%eq) ({
      %b = "arith.constant"() <{value = 1 : i64}> : () -> i64
      %bk = "eco.int.add"(%b, %k) : (i64, i64) -> i64
      "eco.yield"(%bk) : (i64) -> ()
    }, {
      %c1 = "arith.constant"() <{value = 1 : i64}> : () -> i64
      %m = "eco.int.sub"(%n, %c1) : (i64, i64) -> i64
      %o = "eco.papExtend"(%sib, %m) {remaining_arity = 1 : i64, slot_kinds = array<i8: 1>} : (!eco.value, i64) -> i64
      "eco.yield"(%o) : (i64) -> ()
    }) {case_kind = "bool", tags = array<i64: 1, 0>} : (i1) -> i64
    "eco.return"(%r) : (i64) -> ()
  }) : () -> ()
  "func.func"() <{function_type = (i64, !eco.value, i64) -> i64, sym_name = "od$cap", sym_visibility = "private"}> ({
  ^bb0(%k: i64, %sib: !eco.value, %n: i64):
    %c0 = "arith.constant"() <{value = 0 : i64}> : () -> i64
    %eq = "eco.int.eq"(%n, %c0) : (i64, i64) -> i1
    %r = "eco.case"(%eq) ({
      %b = "arith.constant"() <{value = 0 : i64}> : () -> i64
      %bk = "eco.int.add"(%b, %k) : (i64, i64) -> i64
      "eco.yield"(%bk) : (i64) -> ()
    }, {
      %c1 = "arith.constant"() <{value = 1 : i64}> : () -> i64
      %m = "eco.int.sub"(%n, %c1) : (i64, i64) -> i64
      %o = "eco.papExtend"(%sib, %m) {remaining_arity = 1 : i64, slot_kinds = array<i8: 1>} : (!eco.value, i64) -> i64
      "eco.yield"(%o) : (i64) -> ()
    }) {case_kind = "bool", tags = array<i64: 1, 0>} : (i1) -> i64
    "eco.return"(%r) : (i64) -> ()
  }) : () -> ()
  "func.func"() <{function_type = (!eco.value) -> i64, sym_name = "Elm_Kernel_String_length", sym_visibility = "private"}> ({
  ^bb0(%arg0: !eco.value):
    %0 = "arith.constant"() <{value = 0 : i64}> : () -> i64
    "eco.return"(%0) : (i64) -> ()
  }) {is_kernel = true} : () -> ()
  "func.func"() <{function_type = (f64, f64, f64, f64, f64, f64, f64, f64, f64, f64, f64, f64, f64, f64, f64, f64, f64, f64, f64, f64, f64, f64, f64, f64, f64, f64, f64, f64, f64, f64, f64, f64, f64, f64, f64, f64, f64, f64, f64, f64, f64, f64, f64, f64, f64, f64, f64, f64, f64, f64, f64, f64, f64, f64, f64, f64, f64, f64, f64, f64, f64, f64, f64, f64, f64, f64, f64, f64, f64, f64, f64, f64, f64, f64, f64, f64, f64, f64, f64, f64, f64, f64, f64, f64, f64, f64, f64, f64, f64, f64, f64, f64, f64, f64, f64, f64, f64, f64, f64, f64, f64, f64, f64, f64, f64, f64, f64, f64, f64, f64, f64, f64, f64, f64, f64, f64, f64, f64, f64, f64, f64, f64, f64, f64, f64, f64, f64, f64, f64) -> f64, sym_name = "wide129", sym_visibility = "private"}> ({
  ^bb0(%p0: f64, %p1: f64, %p2: f64, %p3: f64, %p4: f64, %p5: f64, %p6: f64, %p7: f64, %p8: f64, %p9: f64, %p10: f64, %p11: f64, %p12: f64, %p13: f64, %p14: f64, %p15: f64, %p16: f64, %p17: f64, %p18: f64, %p19: f64, %p20: f64, %p21: f64, %p22: f64, %p23: f64, %p24: f64, %p25: f64, %p26: f64, %p27: f64, %p28: f64, %p29: f64, %p30: f64, %p31: f64, %p32: f64, %p33: f64, %p34: f64, %p35: f64, %p36: f64, %p37: f64, %p38: f64, %p39: f64, %p40: f64, %p41: f64, %p42: f64, %p43: f64, %p44: f64, %p45: f64, %p46: f64, %p47: f64, %p48: f64, %p49: f64, %p50: f64, %p51: f64, %p52: f64, %p53: f64, %p54: f64, %p55: f64, %p56: f64, %p57: f64, %p58: f64, %p59: f64, %p60: f64, %p61: f64, %p62: f64, %p63: f64, %p64: f64, %p65: f64, %p66: f64, %p67: f64, %p68: f64, %p69: f64, %p70: f64, %p71: f64, %p72: f64, %p73: f64, %p74: f64, %p75: f64, %p76: f64, %p77: f64, %p78: f64, %p79: f64, %p80: f64, %p81: f64, %p82: f64, %p83: f64, %p84: f64, %p85: f64, %p86: f64, %p87: f64, %p88: f64, %p89: f64, %p90: f64, %p91: f64, %p92: f64, %p93: f64, %p94: f64, %p95: f64, %p96: f64, %p97: f64, %p98: f64, %p99: f64, %p100: f64, %p101: f64, %p102: f64, %p103: f64, %p104: f64, %p105: f64, %p106: f64, %p107: f64, %p108: f64, %p109: f64, %p110: f64, %p111: f64, %p112: f64, %p113: f64, %p114: f64, %p115: f64, %p116: f64, %p117: f64, %p118: f64, %p119: f64, %p120: f64, %p121: f64, %p122: f64, %p123: f64, %p124: f64, %p125: f64, %p126: f64, %p127: f64, %p128: f64):
    %s0 = "eco.float.add"(%p0, %p1) : (f64, f64) -> f64
    %s1 = "eco.float.add"(%s0, %p2) : (f64, f64) -> f64
    %s2 = "eco.float.add"(%s1, %p3) : (f64, f64) -> f64
    %s3 = "eco.float.add"(%s2, %p4) : (f64, f64) -> f64
    %s4 = "eco.float.add"(%s3, %p5) : (f64, f64) -> f64
    %s5 = "eco.float.add"(%s4, %p6) : (f64, f64) -> f64
    %s6 = "eco.float.add"(%s5, %p7) : (f64, f64) -> f64
    %s7 = "eco.float.add"(%s6, %p8) : (f64, f64) -> f64
    %s8 = "eco.float.add"(%s7, %p9) : (f64, f64) -> f64
    %s9 = "eco.float.add"(%s8, %p10) : (f64, f64) -> f64
    %s10 = "eco.float.add"(%s9, %p11) : (f64, f64) -> f64
    %s11 = "eco.float.add"(%s10, %p12) : (f64, f64) -> f64
    %s12 = "eco.float.add"(%s11, %p13) : (f64, f64) -> f64
    %s13 = "eco.float.add"(%s12, %p14) : (f64, f64) -> f64
    %s14 = "eco.float.add"(%s13, %p15) : (f64, f64) -> f64
    %s15 = "eco.float.add"(%s14, %p16) : (f64, f64) -> f64
    %s16 = "eco.float.add"(%s15, %p17) : (f64, f64) -> f64
    %s17 = "eco.float.add"(%s16, %p18) : (f64, f64) -> f64
    %s18 = "eco.float.add"(%s17, %p19) : (f64, f64) -> f64
    %s19 = "eco.float.add"(%s18, %p20) : (f64, f64) -> f64
    %s20 = "eco.float.add"(%s19, %p21) : (f64, f64) -> f64
    %s21 = "eco.float.add"(%s20, %p22) : (f64, f64) -> f64
    %s22 = "eco.float.add"(%s21, %p23) : (f64, f64) -> f64
    %s23 = "eco.float.add"(%s22, %p24) : (f64, f64) -> f64
    %s24 = "eco.float.add"(%s23, %p25) : (f64, f64) -> f64
    %s25 = "eco.float.add"(%s24, %p26) : (f64, f64) -> f64
    %s26 = "eco.float.add"(%s25, %p27) : (f64, f64) -> f64
    %s27 = "eco.float.add"(%s26, %p28) : (f64, f64) -> f64
    %s28 = "eco.float.add"(%s27, %p29) : (f64, f64) -> f64
    %s29 = "eco.float.add"(%s28, %p30) : (f64, f64) -> f64
    %s30 = "eco.float.add"(%s29, %p31) : (f64, f64) -> f64
    %s31 = "eco.float.add"(%s30, %p32) : (f64, f64) -> f64
    %s32 = "eco.float.add"(%s31, %p33) : (f64, f64) -> f64
    %s33 = "eco.float.add"(%s32, %p34) : (f64, f64) -> f64
    %s34 = "eco.float.add"(%s33, %p35) : (f64, f64) -> f64
    %s35 = "eco.float.add"(%s34, %p36) : (f64, f64) -> f64
    %s36 = "eco.float.add"(%s35, %p37) : (f64, f64) -> f64
    %s37 = "eco.float.add"(%s36, %p38) : (f64, f64) -> f64
    %s38 = "eco.float.add"(%s37, %p39) : (f64, f64) -> f64
    %s39 = "eco.float.add"(%s38, %p40) : (f64, f64) -> f64
    %s40 = "eco.float.add"(%s39, %p41) : (f64, f64) -> f64
    %s41 = "eco.float.add"(%s40, %p42) : (f64, f64) -> f64
    %s42 = "eco.float.add"(%s41, %p43) : (f64, f64) -> f64
    %s43 = "eco.float.add"(%s42, %p44) : (f64, f64) -> f64
    %s44 = "eco.float.add"(%s43, %p45) : (f64, f64) -> f64
    %s45 = "eco.float.add"(%s44, %p46) : (f64, f64) -> f64
    %s46 = "eco.float.add"(%s45, %p47) : (f64, f64) -> f64
    %s47 = "eco.float.add"(%s46, %p48) : (f64, f64) -> f64
    %s48 = "eco.float.add"(%s47, %p49) : (f64, f64) -> f64
    %s49 = "eco.float.add"(%s48, %p50) : (f64, f64) -> f64
    %s50 = "eco.float.add"(%s49, %p51) : (f64, f64) -> f64
    %s51 = "eco.float.add"(%s50, %p52) : (f64, f64) -> f64
    %s52 = "eco.float.add"(%s51, %p53) : (f64, f64) -> f64
    %s53 = "eco.float.add"(%s52, %p54) : (f64, f64) -> f64
    %s54 = "eco.float.add"(%s53, %p55) : (f64, f64) -> f64
    %s55 = "eco.float.add"(%s54, %p56) : (f64, f64) -> f64
    %s56 = "eco.float.add"(%s55, %p57) : (f64, f64) -> f64
    %s57 = "eco.float.add"(%s56, %p58) : (f64, f64) -> f64
    %s58 = "eco.float.add"(%s57, %p59) : (f64, f64) -> f64
    %s59 = "eco.float.add"(%s58, %p60) : (f64, f64) -> f64
    %s60 = "eco.float.add"(%s59, %p61) : (f64, f64) -> f64
    %s61 = "eco.float.add"(%s60, %p62) : (f64, f64) -> f64
    %s62 = "eco.float.add"(%s61, %p63) : (f64, f64) -> f64
    %s63 = "eco.float.add"(%s62, %p64) : (f64, f64) -> f64
    %s64 = "eco.float.add"(%s63, %p65) : (f64, f64) -> f64
    %s65 = "eco.float.add"(%s64, %p66) : (f64, f64) -> f64
    %s66 = "eco.float.add"(%s65, %p67) : (f64, f64) -> f64
    %s67 = "eco.float.add"(%s66, %p68) : (f64, f64) -> f64
    %s68 = "eco.float.add"(%s67, %p69) : (f64, f64) -> f64
    %s69 = "eco.float.add"(%s68, %p70) : (f64, f64) -> f64
    %s70 = "eco.float.add"(%s69, %p71) : (f64, f64) -> f64
    %s71 = "eco.float.add"(%s70, %p72) : (f64, f64) -> f64
    %s72 = "eco.float.add"(%s71, %p73) : (f64, f64) -> f64
    %s73 = "eco.float.add"(%s72, %p74) : (f64, f64) -> f64
    %s74 = "eco.float.add"(%s73, %p75) : (f64, f64) -> f64
    %s75 = "eco.float.add"(%s74, %p76) : (f64, f64) -> f64
    %s76 = "eco.float.add"(%s75, %p77) : (f64, f64) -> f64
    %s77 = "eco.float.add"(%s76, %p78) : (f64, f64) -> f64
    %s78 = "eco.float.add"(%s77, %p79) : (f64, f64) -> f64
    %s79 = "eco.float.add"(%s78, %p80) : (f64, f64) -> f64
    %s80 = "eco.float.add"(%s79, %p81) : (f64, f64) -> f64
    %s81 = "eco.float.add"(%s80, %p82) : (f64, f64) -> f64
    %s82 = "eco.float.add"(%s81, %p83) : (f64, f64) -> f64
    %s83 = "eco.float.add"(%s82, %p84) : (f64, f64) -> f64
    %s84 = "eco.float.add"(%s83, %p85) : (f64, f64) -> f64
    %s85 = "eco.float.add"(%s84, %p86) : (f64, f64) -> f64
    %s86 = "eco.float.add"(%s85, %p87) : (f64, f64) -> f64
    %s87 = "eco.float.add"(%s86, %p88) : (f64, f64) -> f64
    %s88 = "eco.float.add"(%s87, %p89) : (f64, f64) -> f64
    %s89 = "eco.float.add"(%s88, %p90) : (f64, f64) -> f64
    %s90 = "eco.float.add"(%s89, %p91) : (f64, f64) -> f64
    %s91 = "eco.float.add"(%s90, %p92) : (f64, f64) -> f64
    %s92 = "eco.float.add"(%s91, %p93) : (f64, f64) -> f64
    %s93 = "eco.float.add"(%s92, %p94) : (f64, f64) -> f64
    %s94 = "eco.float.add"(%s93, %p95) : (f64, f64) -> f64
    %s95 = "eco.float.add"(%s94, %p96) : (f64, f64) -> f64
    %s96 = "eco.float.add"(%s95, %p97) : (f64, f64) -> f64
    %s97 = "eco.float.add"(%s96, %p98) : (f64, f64) -> f64
    %s98 = "eco.float.add"(%s97, %p99) : (f64, f64) -> f64
    %s99 = "eco.float.add"(%s98, %p100) : (f64, f64) -> f64
    %s100 = "eco.float.add"(%s99, %p101) : (f64, f64) -> f64
    %s101 = "eco.float.add"(%s100, %p102) : (f64, f64) -> f64
    %s102 = "eco.float.add"(%s101, %p103) : (f64, f64) -> f64
    %s103 = "eco.float.add"(%s102, %p104) : (f64, f64) -> f64
    %s104 = "eco.float.add"(%s103, %p105) : (f64, f64) -> f64
    %s105 = "eco.float.add"(%s104, %p106) : (f64, f64) -> f64
    %s106 = "eco.float.add"(%s105, %p107) : (f64, f64) -> f64
    %s107 = "eco.float.add"(%s106, %p108) : (f64, f64) -> f64
    %s108 = "eco.float.add"(%s107, %p109) : (f64, f64) -> f64
    %s109 = "eco.float.add"(%s108, %p110) : (f64, f64) -> f64
    %s110 = "eco.float.add"(%s109, %p111) : (f64, f64) -> f64
    %s111 = "eco.float.add"(%s110, %p112) : (f64, f64) -> f64
    %s112 = "eco.float.add"(%s111, %p113) : (f64, f64) -> f64
    %s113 = "eco.float.add"(%s112, %p114) : (f64, f64) -> f64
    %s114 = "eco.float.add"(%s113, %p115) : (f64, f64) -> f64
    %s115 = "eco.float.add"(%s114, %p116) : (f64, f64) -> f64
    %s116 = "eco.float.add"(%s115, %p117) : (f64, f64) -> f64
    %s117 = "eco.float.add"(%s116, %p118) : (f64, f64) -> f64
    %s118 = "eco.float.add"(%s117, %p119) : (f64, f64) -> f64
    %s119 = "eco.float.add"(%s118, %p120) : (f64, f64) -> f64
    %s120 = "eco.float.add"(%s119, %p121) : (f64, f64) -> f64
    %s121 = "eco.float.add"(%s120, %p122) : (f64, f64) -> f64
    %s122 = "eco.float.add"(%s121, %p123) : (f64, f64) -> f64
    %s123 = "eco.float.add"(%s122, %p124) : (f64, f64) -> f64
    %s124 = "eco.float.add"(%s123, %p125) : (f64, f64) -> f64
    %s125 = "eco.float.add"(%s124, %p126) : (f64, f64) -> f64
    %s126 = "eco.float.add"(%s125, %p127) : (f64, f64) -> f64
    %s127 = "eco.float.add"(%s126, %p128) : (f64, f64) -> f64
    "eco.return"(%s127) : (f64) -> ()
  }) : () -> ()
  "func.func"() <{function_type = (!eco.value, i64) -> i64, sym_name = "useJJ", sym_visibility = "private"}> ({
  ^bb0(%f: !eco.value, %x: i64):
    %r = "eco.papExtend"(%f, %x) {remaining_arity = 1 : i64, slot_kinds = array<i8: 1>} : (!eco.value, i64) -> i64
    "eco.return"(%r) : (i64) -> ()
  }) : () -> ()
  "func.func"() <{function_type = (!eco.value, i64) -> i64, sym_name = "useGenericJJ", sym_visibility = "private"}> ({
  ^bb0(%f: !eco.value, %x: i64):
    %r = "eco.papExtend"(%f, %x) {_call_kind = "segmentation_unknown", slot_kinds = array<i8: 1>} : (!eco.value, i64) -> i64
    "eco.return"(%r) : (i64) -> ()
  }) : () -> ()
  "func.func"() <{function_type = (!eco.value, i64, !eco.value, !eco.value) -> f64, sym_name = "useProg", sym_visibility = "private"}> ({
  ^bb0(%f: !eco.value, %j: i64, %a: !eco.value, %b: !eco.value):
    %r = "eco.papExtend"(%f, %j, %a, %b) {_call_kind = "segmentation_unknown", _result_kind = 2 : i8, slot_kinds = array<i8: 1, 0, 0>} : (!eco.value, i64, !eco.value, !eco.value) -> f64
    "eco.return"(%r) : (f64) -> ()
  }) : () -> ()
  "func.func"() <{function_type = (!eco.value, !eco.value, !eco.value) -> !eco.value, sym_name = "useBoxed", sym_visibility = "private"}> ({
  ^bb0(%f: !eco.value, %a: !eco.value, %b: !eco.value):
    %r = "eco.papExtend"(%f, %a, %b) {_call_kind = "segmentation_unknown", slot_kinds = array<i8: 0, 0>} : (!eco.value, !eco.value, !eco.value) -> !eco.value
    "eco.return"(%r) : (!eco.value) -> ()
  }) : () -> ()
  "func.func"() <{function_type = (!eco.value) -> i64, sym_name = "use5", sym_visibility = "private"}> ({
  ^bb0(%f: !eco.value):
    %1 = "arith.constant"() <{value = 1 : i64}> : () -> i64
    %2 = "arith.constant"() <{value = 2 : i64}> : () -> i64
    %3 = "arith.constant"() <{value = 3 : i64}> : () -> i64
    %4 = "arith.constant"() <{value = 4 : i64}> : () -> i64
    %5 = "arith.constant"() <{value = 5 : i64}> : () -> i64
    %r = "eco.papExtend"(%f, %1, %2, %3, %4, %5) {_call_kind = "segmentation_unknown", slot_kinds = array<i8: 1, 1, 1, 1, 1>} : (!eco.value, i64, i64, i64, i64, i64) -> i64
    "eco.return"(%r) : (i64) -> ()
  }) : () -> ()
  "func.func"() <{function_type = (!eco.value, i64, i64) -> i64, sym_name = "useStampedPap", sym_visibility = "private"}> ({
  ^bb0(%f: !eco.value, %b: i64, %c: i64):
    %r = "eco.papExtend"(%f, %b, %c) <{_call_kind = "singleton_fast", _fast_evaluator = @add3, remaining_arity = 2 : i64, slot_kinds = array<i8: 1, 1>}> {_capture_abi = [i64], _pap_prefix = 1 : i64} : (!eco.value, i64, i64) -> i64
    "eco.return"(%r) : (i64) -> ()
  }) : () -> ()
  "func.func"() <{function_type = (!eco.value, !eco.value) -> i64, sym_name = "foldPap", sym_visibility = "private"}> ({
  ^bb0(%f: !eco.value, %l: !eco.value):
    %k = "eco.project.closure"(%f) <{index = 0 : i64, is_unboxed = true}> : (!eco.value) -> i64
    %z = "arith.constant"() <{value = 0 : i64}> : () -> i64
    %r = "eco.list.foldl"(%f, %z, %l, %k) {callee = @add3, in_kinds = array<i64: 1>, result_kind = 1 : i64} : (!eco.value, i64, !eco.value, i64) -> i64
    "eco.return"(%r) : (i64) -> ()
  }) : () -> ()
  "func.func"() <{function_type = () -> !eco.value, sym_name = "main", sym_visibility = "private"}> ({
    %k1 = "arith.constant"() <{value = 1 : i64}> : () -> i64
    %k2 = "arith.constant"() <{value = 2 : i64}> : () -> i64
    %k3 = "arith.constant"() <{value = 3 : i64}> : () -> i64
    %k4 = "arith.constant"() <{value = 4 : i64}> : () -> i64
    %k5 = "arith.constant"() <{value = 5 : i64}> : () -> i64
    %k6 = "arith.constant"() <{value = 6 : i64}> : () -> i64
    %k7 = "arith.constant"() <{value = 7 : i64}> : () -> i64
    %cA = "arith.constant"() <{value = 65 : i32}> : () -> i32
    %cB = "arith.constant"() <{value = 66 : i32}> : () -> i32
    %fh = "arith.constant"() <{value = 1.5 : f64}> : () -> f64
    %ft = "arith.constant"() <{value = 2.25 : f64}> : () -> f64
    %sa = "eco.string_literal"() {value = "a"} : () -> !eco.value
    %sb = "eco.string_literal"() {value = "b"} : () -> !eco.value
    %add3 = "eco.papCreate"() {arity = 3 : i64, function = @add3, num_captured = 0 : i64} : () -> !eco.value
    %t1 = "eco.papExtend"(%add3, %k1, %k2, %k3) {remaining_arity = 3 : i64, slot_kinds = array<i8: 1, 1, 1>} : (!eco.value, i64, i64, i64) -> i64
    %l_direct = "eco.string_literal"() {value = "direct"} : () -> !eco.value
    "eco.dbg"(%l_direct, %t1) {arg_type_ids = array<i64: 4, 0>} : (!eco.value, i64) -> ()
    %add3b = "eco.papCreate"() {arity = 3 : i64, function = @add3, num_captured = 0 : i64} : () -> !eco.value
    %p1 = "eco.papExtend"(%add3b, %k4) {remaining_arity = 3 : i64, slot_kinds = array<i8: 1>} : (!eco.value, i64) -> !eco.value
    %p2 = "eco.papExtend"(%p1, %k5) {remaining_arity = 2 : i64, slot_kinds = array<i8: 1>} : (!eco.value, i64) -> !eco.value
    %t2 = "eco.call"(%p2, %k6) {callee = @useJJ} : (!eco.value, i64) -> i64
    %l_typed_pap = "eco.string_literal"() {value = "typed_pap"} : () -> !eco.value
    "eco.dbg"(%l_typed_pap, %t2) {arg_type_ids = array<i64: 4, 0>} : (!eco.value, i64) -> ()
    %t3 = "eco.papExtend"(%p1, %k1, %k2) {remaining_arity = 2 : i64, slot_kinds = array<i8: 1, 1>} : (!eco.value, i64, i64) -> i64
    %l_direct_chain = "eco.string_literal"() {value = "direct_chain"} : () -> !eco.value
    "eco.dbg"(%l_direct_chain, %t3) {arg_type_ids = array<i64: 4, 0>} : (!eco.value, i64) -> ()
    %pairc = "eco.papCreate"() {arity = 2 : i64, function = @pair, num_captured = 0 : i64} : () -> !eco.value
    %pp = "eco.papExtend"(%pairc, %sa) {remaining_arity = 2 : i64, slot_kinds = array<i8: 0>} : (!eco.value, !eco.value) -> !eco.value
    %t4 = "eco.papExtend"(%pp, %sb) {_call_kind = "segmentation_unknown", slot_kinds = array<i8: 0>} : (!eco.value, !eco.value) -> !eco.value
    %l_generic_pap = "eco.string_literal"() {value = "generic_pap"} : () -> !eco.value
    "eco.dbg"(%l_generic_pap, %t4) {arg_type_ids = array<i64: 4, 4>} : (!eco.value, !eco.value) -> ()
    %t4b = "eco.call"(%pairc, %sb, %sa) {callee = @useBoxed} : (!eco.value, !eco.value, !eco.value) -> !eco.value
    %l_all_boxed = "eco.string_literal"() {value = "all_boxed"} : () -> !eco.value
    "eco.dbg"(%l_all_boxed, %t4b) {arg_type_ids = array<i64: 4, 4>} : (!eco.value, !eco.value) -> ()
    %ak = "eco.call"(%k7) {callee = @mk2} : (i64) -> !eco.value
    %t5 = "eco.call"(%ak, %k3) {callee = @useJJ} : (!eco.value, i64) -> i64
    %l_runtime_entry = "eco.string_literal"() {value = "runtime_entry"} : () -> !eco.value
    "eco.dbg"(%l_runtime_entry, %t5) {arg_type_ids = array<i64: 4, 0>} : (!eco.value, i64) -> ()
    %t5b = "eco.call"(%ak, %k4) {callee = @useGenericJJ} : (!eco.value, i64) -> i64
    %l_generic_runtime_entry = "eco.string_literal"() {value = "generic_runtime_entry"} : () -> !eco.value
    "eco.dbg"(%l_generic_runtime_entry, %t5b) {arg_type_ids = array<i64: 4, 0>} : (!eco.value, i64) -> ()
    %mf = "eco.papCreate"() {arity = 3 : i64, function = @mixF, num_captured = 0 : i64} : () -> !eco.value
    %t6 = "eco.call"(%mf, %k5, %sa, %sb) {callee = @useProg} : (!eco.value, i64, !eco.value, !eco.value) -> f64
    %l_program_entry = "eco.string_literal"() {value = "program_entry"} : () -> !eco.value
    "eco.dbg"(%l_program_entry, %t6) {arg_type_ids = array<i64: 4, 1>} : (!eco.value, f64) -> ()
    %mfp = "eco.papExtend"(%mf, %k2) {_call_kind = "segmentation_unknown", slot_kinds = array<i8: 1>} : (!eco.value, i64) -> !eco.value
    %t6b = "eco.papExtend"(%mfp, %sa, %sb) {_call_kind = "segmentation_unknown", _result_kind = 2 : i8, slot_kinds = array<i8: 0, 0>} : (!eco.value, !eco.value, !eco.value) -> f64
    %l_pap_then_rest = "eco.string_literal"() {value = "pap_then_rest"} : () -> !eco.value
    "eco.dbg"(%l_pap_then_rest, %t6b) {arg_type_ids = array<i64: 4, 1>} : (!eco.value, f64) -> ()
    %s5 = "eco.papCreate"() {arity = 5 : i64, function = @sum5, num_captured = 0 : i64} : () -> !eco.value
    %t7 = "eco.call"(%s5) {callee = @use5} : (!eco.value) -> i64
    %l_five = "eco.string_literal"() {value = "five"} : () -> !eco.value
    "eco.dbg"(%l_five, %t7) {arg_type_ids = array<i64: 4, 0>} : (!eco.value, i64) -> ()
    %mk = "eco.papCreate"() {arity = 1 : i64, function = @mk2, num_captured = 0 : i64} : () -> !eco.value
    %t8 = "eco.papExtend"(%mk, %k6, %k7) {_call_kind = "segmentation_unknown", slot_kinds = array<i8: 1, 1>} : (!eco.value, i64, i64) -> i64
    %l_over = "eco.string_literal"() {value = "over"} : () -> !eco.value
    "eco.dbg"(%l_over, %t8) {arg_type_ids = array<i64: 4, 0>} : (!eco.value, i64) -> ()
    %six = "eco.papCreate"(%k1, %fh, %cA, %k2, %ft, %cB) {arity = 7 : i64, function = @six$cap, num_captured = 6 : i64, slot_kinds = array<i8: 1, 2, 3, 1, 2, 3>} : (i64, f64, i32, i64, f64, i32) -> !eco.value
    %t9 = "eco.call"(%six, %k3) {callee = @useJJ} : (!eco.value, i64) -> i64
    %l_six_captures = "eco.string_literal"() {value = "six_captures"} : () -> !eco.value
    "eco.dbg"(%l_six_captures, %t9) {arg_type_ids = array<i64: 4, 0>} : (!eco.value, i64) -> ()
    %g:2 = "eco.papCreateGroup"(%k1, %k2) {arities = [3, 3], capture_counts = [1, 1], cross_edges = [1, 0, 1, 0, 1, 1], fast_evaluators = [@ev$cap, @od$cap], functions = [@ev$cap, @od$cap], num_captured = [2, 2], slot_kinds = [array<i8: 1, 0>, array<i8: 1, 0>]} : (i64, i64) -> (!eco.value, !eco.value)
    %t10 = "eco.call"(%g#0, %k7) {callee = @useJJ} : (!eco.value, i64) -> i64
    %l_group = "eco.string_literal"() {value = "group"} : () -> !eco.value
    "eco.dbg"(%l_group, %t10) {arg_type_ids = array<i64: 4, 0>} : (!eco.value, i64) -> ()
    %kl = "eco.papCreate"() {arity = 1 : i64, function = @Elm_Kernel_String_length, num_captured = 0 : i64, _result_kind = 1 : i8} : () -> !eco.value
    %t11 = "eco.papExtend"(%kl, %sa) {_call_kind = "segmentation_unknown", slot_kinds = array<i8: 0>} : (!eco.value, !eco.value) -> i64
    %l_kernel = "eco.string_literal"() {value = "kernel"} : () -> !eco.value
    "eco.dbg"(%l_kernel, %t11) {arg_type_ids = array<i64: 4, 0>} : (!eco.value, i64) -> ()
    %w0 = "arith.constant"() <{value = 0.0 : f64}> : () -> f64
    %w1 = "arith.constant"() <{value = 1.0 : f64}> : () -> f64
    %w2 = "arith.constant"() <{value = 2.0 : f64}> : () -> f64
    %w3 = "arith.constant"() <{value = 3.0 : f64}> : () -> f64
    %w4 = "arith.constant"() <{value = 4.0 : f64}> : () -> f64
    %w5 = "arith.constant"() <{value = 5.0 : f64}> : () -> f64
    %w6 = "arith.constant"() <{value = 6.0 : f64}> : () -> f64
    %w7 = "arith.constant"() <{value = 7.0 : f64}> : () -> f64
    %w8 = "arith.constant"() <{value = 8.0 : f64}> : () -> f64
    %w9 = "arith.constant"() <{value = 9.0 : f64}> : () -> f64
    %w10 = "arith.constant"() <{value = 10.0 : f64}> : () -> f64
    %w11 = "arith.constant"() <{value = 11.0 : f64}> : () -> f64
    %w12 = "arith.constant"() <{value = 12.0 : f64}> : () -> f64
    %w13 = "arith.constant"() <{value = 13.0 : f64}> : () -> f64
    %w14 = "arith.constant"() <{value = 14.0 : f64}> : () -> f64
    %w15 = "arith.constant"() <{value = 15.0 : f64}> : () -> f64
    %w16 = "arith.constant"() <{value = 16.0 : f64}> : () -> f64
    %w17 = "arith.constant"() <{value = 17.0 : f64}> : () -> f64
    %w18 = "arith.constant"() <{value = 18.0 : f64}> : () -> f64
    %w19 = "arith.constant"() <{value = 19.0 : f64}> : () -> f64
    %w20 = "arith.constant"() <{value = 20.0 : f64}> : () -> f64
    %w21 = "arith.constant"() <{value = 21.0 : f64}> : () -> f64
    %w22 = "arith.constant"() <{value = 22.0 : f64}> : () -> f64
    %w23 = "arith.constant"() <{value = 23.0 : f64}> : () -> f64
    %w24 = "arith.constant"() <{value = 24.0 : f64}> : () -> f64
    %w25 = "arith.constant"() <{value = 25.0 : f64}> : () -> f64
    %w26 = "arith.constant"() <{value = 26.0 : f64}> : () -> f64
    %w27 = "arith.constant"() <{value = 27.0 : f64}> : () -> f64
    %w28 = "arith.constant"() <{value = 28.0 : f64}> : () -> f64
    %w29 = "arith.constant"() <{value = 29.0 : f64}> : () -> f64
    %w30 = "arith.constant"() <{value = 30.0 : f64}> : () -> f64
    %w31 = "arith.constant"() <{value = 31.0 : f64}> : () -> f64
    %w32 = "arith.constant"() <{value = 32.0 : f64}> : () -> f64
    %w33 = "arith.constant"() <{value = 33.0 : f64}> : () -> f64
    %w34 = "arith.constant"() <{value = 34.0 : f64}> : () -> f64
    %w35 = "arith.constant"() <{value = 35.0 : f64}> : () -> f64
    %w36 = "arith.constant"() <{value = 36.0 : f64}> : () -> f64
    %w37 = "arith.constant"() <{value = 37.0 : f64}> : () -> f64
    %w38 = "arith.constant"() <{value = 38.0 : f64}> : () -> f64
    %w39 = "arith.constant"() <{value = 39.0 : f64}> : () -> f64
    %w40 = "arith.constant"() <{value = 40.0 : f64}> : () -> f64
    %w41 = "arith.constant"() <{value = 41.0 : f64}> : () -> f64
    %w42 = "arith.constant"() <{value = 42.0 : f64}> : () -> f64
    %w43 = "arith.constant"() <{value = 43.0 : f64}> : () -> f64
    %w44 = "arith.constant"() <{value = 44.0 : f64}> : () -> f64
    %w45 = "arith.constant"() <{value = 45.0 : f64}> : () -> f64
    %w46 = "arith.constant"() <{value = 46.0 : f64}> : () -> f64
    %w47 = "arith.constant"() <{value = 47.0 : f64}> : () -> f64
    %w48 = "arith.constant"() <{value = 48.0 : f64}> : () -> f64
    %w49 = "arith.constant"() <{value = 49.0 : f64}> : () -> f64
    %w50 = "arith.constant"() <{value = 50.0 : f64}> : () -> f64
    %w51 = "arith.constant"() <{value = 51.0 : f64}> : () -> f64
    %w52 = "arith.constant"() <{value = 52.0 : f64}> : () -> f64
    %w53 = "arith.constant"() <{value = 53.0 : f64}> : () -> f64
    %w54 = "arith.constant"() <{value = 54.0 : f64}> : () -> f64
    %w55 = "arith.constant"() <{value = 55.0 : f64}> : () -> f64
    %w56 = "arith.constant"() <{value = 56.0 : f64}> : () -> f64
    %w57 = "arith.constant"() <{value = 57.0 : f64}> : () -> f64
    %w58 = "arith.constant"() <{value = 58.0 : f64}> : () -> f64
    %w59 = "arith.constant"() <{value = 59.0 : f64}> : () -> f64
    %w60 = "arith.constant"() <{value = 60.0 : f64}> : () -> f64
    %w61 = "arith.constant"() <{value = 61.0 : f64}> : () -> f64
    %w62 = "arith.constant"() <{value = 62.0 : f64}> : () -> f64
    %w63 = "arith.constant"() <{value = 63.0 : f64}> : () -> f64
    %w64 = "arith.constant"() <{value = 64.0 : f64}> : () -> f64
    %w65 = "arith.constant"() <{value = 65.0 : f64}> : () -> f64
    %w66 = "arith.constant"() <{value = 66.0 : f64}> : () -> f64
    %w67 = "arith.constant"() <{value = 67.0 : f64}> : () -> f64
    %w68 = "arith.constant"() <{value = 68.0 : f64}> : () -> f64
    %w69 = "arith.constant"() <{value = 69.0 : f64}> : () -> f64
    %w70 = "arith.constant"() <{value = 70.0 : f64}> : () -> f64
    %w71 = "arith.constant"() <{value = 71.0 : f64}> : () -> f64
    %w72 = "arith.constant"() <{value = 72.0 : f64}> : () -> f64
    %w73 = "arith.constant"() <{value = 73.0 : f64}> : () -> f64
    %w74 = "arith.constant"() <{value = 74.0 : f64}> : () -> f64
    %w75 = "arith.constant"() <{value = 75.0 : f64}> : () -> f64
    %w76 = "arith.constant"() <{value = 76.0 : f64}> : () -> f64
    %w77 = "arith.constant"() <{value = 77.0 : f64}> : () -> f64
    %w78 = "arith.constant"() <{value = 78.0 : f64}> : () -> f64
    %w79 = "arith.constant"() <{value = 79.0 : f64}> : () -> f64
    %w80 = "arith.constant"() <{value = 80.0 : f64}> : () -> f64
    %w81 = "arith.constant"() <{value = 81.0 : f64}> : () -> f64
    %w82 = "arith.constant"() <{value = 82.0 : f64}> : () -> f64
    %w83 = "arith.constant"() <{value = 83.0 : f64}> : () -> f64
    %w84 = "arith.constant"() <{value = 84.0 : f64}> : () -> f64
    %w85 = "arith.constant"() <{value = 85.0 : f64}> : () -> f64
    %w86 = "arith.constant"() <{value = 86.0 : f64}> : () -> f64
    %w87 = "arith.constant"() <{value = 87.0 : f64}> : () -> f64
    %w88 = "arith.constant"() <{value = 88.0 : f64}> : () -> f64
    %w89 = "arith.constant"() <{value = 89.0 : f64}> : () -> f64
    %w90 = "arith.constant"() <{value = 90.0 : f64}> : () -> f64
    %w91 = "arith.constant"() <{value = 91.0 : f64}> : () -> f64
    %w92 = "arith.constant"() <{value = 92.0 : f64}> : () -> f64
    %w93 = "arith.constant"() <{value = 93.0 : f64}> : () -> f64
    %w94 = "arith.constant"() <{value = 94.0 : f64}> : () -> f64
    %w95 = "arith.constant"() <{value = 95.0 : f64}> : () -> f64
    %w96 = "arith.constant"() <{value = 96.0 : f64}> : () -> f64
    %w97 = "arith.constant"() <{value = 97.0 : f64}> : () -> f64
    %w98 = "arith.constant"() <{value = 98.0 : f64}> : () -> f64
    %w99 = "arith.constant"() <{value = 99.0 : f64}> : () -> f64
    %w100 = "arith.constant"() <{value = 100.0 : f64}> : () -> f64
    %w101 = "arith.constant"() <{value = 101.0 : f64}> : () -> f64
    %w102 = "arith.constant"() <{value = 102.0 : f64}> : () -> f64
    %w103 = "arith.constant"() <{value = 103.0 : f64}> : () -> f64
    %w104 = "arith.constant"() <{value = 104.0 : f64}> : () -> f64
    %w105 = "arith.constant"() <{value = 105.0 : f64}> : () -> f64
    %w106 = "arith.constant"() <{value = 106.0 : f64}> : () -> f64
    %w107 = "arith.constant"() <{value = 107.0 : f64}> : () -> f64
    %w108 = "arith.constant"() <{value = 108.0 : f64}> : () -> f64
    %w109 = "arith.constant"() <{value = 109.0 : f64}> : () -> f64
    %w110 = "arith.constant"() <{value = 110.0 : f64}> : () -> f64
    %w111 = "arith.constant"() <{value = 111.0 : f64}> : () -> f64
    %w112 = "arith.constant"() <{value = 112.0 : f64}> : () -> f64
    %w113 = "arith.constant"() <{value = 113.0 : f64}> : () -> f64
    %w114 = "arith.constant"() <{value = 114.0 : f64}> : () -> f64
    %w115 = "arith.constant"() <{value = 115.0 : f64}> : () -> f64
    %w116 = "arith.constant"() <{value = 116.0 : f64}> : () -> f64
    %w117 = "arith.constant"() <{value = 117.0 : f64}> : () -> f64
    %w118 = "arith.constant"() <{value = 118.0 : f64}> : () -> f64
    %w119 = "arith.constant"() <{value = 119.0 : f64}> : () -> f64
    %w120 = "arith.constant"() <{value = 120.0 : f64}> : () -> f64
    %w121 = "arith.constant"() <{value = 121.0 : f64}> : () -> f64
    %w122 = "arith.constant"() <{value = 122.0 : f64}> : () -> f64
    %w123 = "arith.constant"() <{value = 123.0 : f64}> : () -> f64
    %w124 = "arith.constant"() <{value = 124.0 : f64}> : () -> f64
    %w125 = "arith.constant"() <{value = 125.0 : f64}> : () -> f64
    %w126 = "arith.constant"() <{value = 126.0 : f64}> : () -> f64
    %w127 = "arith.constant"() <{value = 127.0 : f64}> : () -> f64
    %w128 = "arith.constant"() <{value = 128.0 : f64}> : () -> f64
    %wc = "eco.papCreate"(%w0) {arity = 129 : i64, function = @wide129, num_captured = 1 : i64, slot_kinds = array<i8: 2>} : (f64) -> !eco.value
    %t12 = "eco.papExtend"(%wc, %w1, %w2, %w3, %w4, %w5, %w6, %w7, %w8, %w9, %w10, %w11, %w12, %w13, %w14, %w15, %w16, %w17, %w18, %w19, %w20, %w21, %w22, %w23, %w24, %w25, %w26, %w27, %w28, %w29, %w30, %w31, %w32, %w33, %w34, %w35, %w36, %w37, %w38, %w39, %w40, %w41, %w42, %w43, %w44, %w45, %w46, %w47, %w48, %w49, %w50, %w51, %w52, %w53, %w54, %w55, %w56, %w57, %w58, %w59, %w60, %w61, %w62, %w63, %w64, %w65, %w66, %w67, %w68, %w69, %w70, %w71, %w72, %w73, %w74, %w75, %w76, %w77, %w78, %w79, %w80, %w81, %w82, %w83, %w84, %w85, %w86, %w87, %w88, %w89, %w90, %w91, %w92, %w93, %w94, %w95, %w96, %w97, %w98, %w99, %w100, %w101, %w102, %w103, %w104, %w105, %w106, %w107, %w108, %w109, %w110, %w111, %w112, %w113, %w114, %w115, %w116, %w117, %w118, %w119, %w120, %w121, %w122, %w123, %w124, %w125, %w126, %w127, %w128) {_call_kind = "segmentation_unknown", _result_kind = 2 : i8, slot_kinds = array<i8: 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2>} : (!eco.value, f64, f64, f64, f64, f64, f64, f64, f64, f64, f64, f64, f64, f64, f64, f64, f64, f64, f64, f64, f64, f64, f64, f64, f64, f64, f64, f64, f64, f64, f64, f64, f64, f64, f64, f64, f64, f64, f64, f64, f64, f64, f64, f64, f64, f64, f64, f64, f64, f64, f64, f64, f64, f64, f64, f64, f64, f64, f64, f64, f64, f64, f64, f64, f64, f64, f64, f64, f64, f64, f64, f64, f64, f64, f64, f64, f64, f64, f64, f64, f64, f64, f64, f64, f64, f64, f64, f64, f64, f64, f64, f64, f64, f64, f64, f64, f64, f64, f64, f64, f64, f64, f64, f64, f64, f64, f64, f64, f64, f64, f64, f64, f64, f64, f64, f64, f64, f64, f64, f64, f64, f64, f64, f64, f64, f64, f64, f64, f64) -> f64
    %l_wide = "eco.string_literal"() {value = "wide"} : () -> !eco.value
    "eco.dbg"(%l_wide, %t12) {arg_type_ids = array<i64: 4, 1>} : (!eco.value, f64) -> ()
    %add3c = "eco.papCreate"() {arity = 3 : i64, function = @add3, num_captured = 0 : i64} : () -> !eco.value
    %tp = "eco.papExtend"(%add3c, %k2) {remaining_arity = 3 : i64, slot_kinds = array<i8: 1>} : (!eco.value, i64) -> !eco.value
    %t13 = "eco.call"(%tp, %k3, %k4) {callee = @useStampedPap} : (!eco.value, i64, i64) -> i64
    %l_stamped_pap = "eco.string_literal"() {value = "stamped_pap"} : () -> !eco.value
    "eco.dbg"(%l_stamped_pap, %t13) {arg_type_ids = array<i64: 4, 0>} : (!eco.value, i64) -> ()
    %gp = "eco.papExtend"(%add3c, %k5) {_call_kind = "segmentation_unknown", slot_kinds = array<i8: 1>} : (!eco.value, i64) -> !eco.value
    %t13b = "eco.call"(%gp, %k6, %k7) {callee = @useStampedPap} : (!eco.value, i64, i64) -> i64
    %l_stamped_generic_pap = "eco.string_literal"() {value = "stamped_generic_pap"} : () -> !eco.value
    "eco.dbg"(%l_stamped_generic_pap, %t13b) {arg_type_ids = array<i64: 4, 0>} : (!eco.value, i64) -> ()
    %nil = "eco.constant"() {kind = 2 : i32} : () -> !eco.value
    %c2 = "eco.construct.list"(%k2, %nil) {head_kind = 1 : i64, head_unboxed = true} : (i64, !eco.value) -> !eco.value
    %c1 = "eco.construct.list"(%k1, %c2) {head_kind = 1 : i64, head_unboxed = true} : (i64, !eco.value) -> !eco.value
    %t14 = "eco.call"(%tp, %c1) {callee = @foldPap} : (!eco.value, !eco.value) -> i64
    %l_project_typed_pap = "eco.string_literal"() {value = "project_typed_pap"} : () -> !eco.value
    "eco.dbg"(%l_project_typed_pap, %t14) {arg_type_ids = array<i64: 4, 0>} : (!eco.value, i64) -> ()
    %t14b = "eco.call"(%gp, %c1) {callee = @foldPap} : (!eco.value, !eco.value) -> i64
    %l_project_generic_pap = "eco.string_literal"() {value = "project_generic_pap"} : () -> !eco.value
    "eco.dbg"(%l_project_generic_pap, %t14b) {arg_type_ids = array<i64: 4, 0>} : (!eco.value, i64) -> ()
    %unit = "eco.constant"() {kind = 2 : i32} : () -> !eco.value
    "eco.return"(%unit) : (!eco.value) -> ()
  }) : () -> ()
  "eco.type_table"() {types = [[0, 0, 0], [1, 0, 1], [2, 0, 2], [3, 0, 3], [4, 0, 4], [5, 0, 5]], fields = [], ctors = [], func_args = [], strings = []} : () -> ()
}) : () -> ()
