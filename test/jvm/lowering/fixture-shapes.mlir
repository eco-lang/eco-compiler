// The shapes of the hand-written .mlir fixtures (test/codegen, test/span-codegen), as native
// `ecoc -emit=jit` runs them: a public @main returning nothing, func.call / func.return, untyped
// eco.dbg (one "[eco.dbg] " line per operand), no eco.type_table, non-CAF eco.global with
// load_global / store_global (an initializer is ignored, as natively), an indirect eco.call,
// scf.for, float and integer arith ops, eco.int.bitmap_index and invalid UTF-8 literals.
// Expected output: native `ecoc -emit=jit` (2026-12-12), its banner lines aside.
// CHECK: [eco.dbg] -42
// CHECK: [eco.dbg] 2.5
// CHECK: [eco.dbg] 'λ'
// CHECK: [eco.dbg] "s"
// CHECK: [eco.dbg] Ctor0 -42 <empty>
// CHECK: [eco.dbg] Ctor0 -42 <empty>
// CHECK: [eco.dbg] "s"
// CHECK: [eco.dbg] 1.25
// CHECK: [eco.dbg] 45
// CHECK: [eco.dbg] 0
// CHECK: [eco.dbg] 7.5
// CHECK: [eco.dbg] 6.5
// CHECK: [eco.dbg] 3.5
// CHECK: [eco.dbg] -7
// CHECK: [eco.dbg] Infinity
// CHECK: [eco.dbg] NaN
// CHECK: [eco.dbg] -3
// CHECK: [eco.dbg] -2
// CHECK: [eco.dbg] -17
// CHECK: [eco.dbg] 4619567317775286272
// CHECK: [eco.dbg] 7
// CHECK: [eco.dbg] 5
// CHECK: [eco.dbg] 5
// CHECK: [eco.dbg] 2
// CHECK: [eco.dbg] "A�B"
// CHECK: [eco.dbg] "�À"
module {
  eco.global @g1
  eco.global @g2

  func.func @half(%x: f64) -> f64 {
    %c2 = arith.constant 2.0 : f64
    %r = arith.divf %x, %c2 : f64
    return %r : f64
  }

  func.func @sum_to(%n: i64) -> i64 {
    %z = arith.constant 0 : i64
    %one = arith.constant 1 : i64
    %r = scf.for %i = %z to %n step %one iter_args(%acc = %z) -> (i64) : i64 {
      %next = arith.addi %acc, %i : i64
      scf.yield %next : i64
    }
    return %r : i64
  }

  func.func @main() {
    %i = arith.constant -42 : i64
    %f = arith.constant 2.5 : f64
    %c = arith.constant 955 : i32
    %s = eco.string_literal "s" : !eco.value
    eco.dbg %i, %f, %c, %s : i64, f64, i32, !eco.value
    %nil = eco.constant Empty : !eco.value
    %b7 = eco.box %i : i64 -> !eco.value
    %cell = eco.construct.custom(%b7, %nil) <{slot_kinds = array<i8: 0, 0>, tag = 0 : i64, size = 2 : i64}> : (!eco.value, !eco.value) -> !eco.value
    eco.dbg %cell : !eco.value
    // Globals.
    eco.store_global %cell, @g1
    %l1 = eco.load_global @g1
    eco.dbg %l1 : !eco.value
    %bf = eco.box %f : f64 -> !eco.value
    eco.store_global %bf, @g2
    eco.store_global %s, @g2
    %l2 = eco.load_global @g2
    eco.dbg %l2 : !eco.value
    // Indirect call of a closure.
    %clo = "eco.papCreate"() {_result_kind = 2 : i8, function = @half, arity = 1 : i64, num_captured = 0 : i64, slot_kinds = array<i8>} : () -> !eco.value
    %h = "eco.call"(%clo, %f) {remaining_arity = 1 : i64} : (!eco.value, f64) -> f64
    eco.dbg %h : f64
    // scf.for through func.call.
    %c10 = arith.constant 10 : i64
    %sum = func.call @sum_to(%c10) : (i64) -> i64
    eco.dbg %sum : i64
    %c0 = arith.constant 0 : i64
    %none = func.call @sum_to(%c0) : (i64) -> i64
    eco.dbg %none : i64
    // Float arith.
    %x = arith.constant 7.0 : f64
    %y = arith.constant 0.5 : f64
    %a1 = arith.addf %x, %y : f64
    %a2 = arith.subf %x, %y : f64
    %a3 = arith.mulf %x, %y : f64
    %a4 = arith.negf %x : f64
    eco.dbg %a1, %a2, %a3, %a4 : f64, f64, f64, f64
    %zf = arith.constant 0.0 : f64
    %inf = arith.divf %x, %zf : f64
    %nan = arith.divf %zf, %zf : f64
    eco.dbg %inf, %nan : f64, f64
    // Integer arith.
    %m = arith.constant -17 : i64
    %d5 = arith.constant 5 : i64
    %q = arith.divsi %m, %d5 : i64
    %rm = arith.remsi %m, %d5 : i64
    %fl = arith.sitofp %m : i64 to f64
    %bits = arith.bitcast %x : f64 to i64
    %back = arith.bitcast %bits : i64 to f64
    eco.dbg %q, %rm, %fl, %bits, %back : i64, i64, f64, i64, f64
    // bitmap_index: set bits of the low 32 bits below index & 31.
    %bm = arith.constant -1 : i64
    %i5 = arith.constant 5 : i64
    %i37 = arith.constant 37 : i64
    %bi1 = eco.int.bitmap_index %bm, %i5 : i64
    %bi2 = eco.int.bitmap_index %bm, %i37 : i64
    %bm2 = arith.constant 4294967306 : i64
    %i4 = arith.constant 4 : i64
    %bi3 = eco.int.bitmap_index %bm2, %i4 : i64
    eco.dbg %bi1, %bi2, %bi3 : i64, i64, i64
    // Invalid UTF-8 literals, stored as native stores them.
    %u1 = eco.string_literal "A\80B" : !eco.value
    %u2 = eco.string_literal "\FF\C3" : !eco.value
    eco.dbg %u1, %u2 : !eco.value, !eco.value
    return
  }
}
