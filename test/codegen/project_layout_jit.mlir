// RUN: %ecoc %s -emit=jit 2>&1 | %FileCheck %s
//
// JVM_CGEN_009: the optional `layout` of eco.project.record / custom / tuple2 / tuple3 (the slot
// kinds of the object read, 0 boxed, 1 Int, 2 Float, 3 Char), which the compiler writes under the
// JVM profile's `projectionLayouts` switch. The verifier accepts a layout that agrees with the
// field index, the result type and the defining construct; the native lowering ignores it, so
// each projection reads what it reads without one.

module {
  func.func @main() -> i64 {
    %i7 = arith.constant 7 : i64
    %f = arith.constant 2.5 : f64
    %c = arith.constant 66 : i32
    %e = eco.constant Empty : !eco.value
    %t = eco.constant True : !eco.value

    // A record {n : Int, x : Float, flag : Bool, rest : List a}: unboxed fields first.
    %rec = eco.construct.record(%i7, %f, %t, %e) <{field_count = 4 : i64, slot_kinds = array<i8: 1, 2, 0, 0>}> : (i64, f64, !eco.value, !eco.value) -> !eco.value
    %rn = eco.project.record %rec[0] <{layout = array<i8: 1, 2, 0, 0>}> : !eco.value -> i64
    eco.dbg %rn : i64
    // CHECK: [eco.dbg] 7
    %rx = eco.project.record %rec[1] <{layout = array<i8: 1, 2, 0, 0>}> : !eco.value -> f64
    eco.dbg %rx : f64
    // CHECK: [eco.dbg] 2.5
    // A Bool field is boxed: read as !eco.value, then unboxed.
    %rb = eco.project.record %rec[2] <{layout = array<i8: 1, 2, 0, 0>}> : !eco.value -> !eco.value
    %rbu = eco.unbox %rb : !eco.value -> i1
    %rbi = arith.extui %rbu : i1 to i64
    eco.dbg %rbi : i64
    // CHECK: [eco.dbg] 1

    // A constructor with a Char and a boxed field.
    %ctor = eco.construct.custom(%e, %c) <{tag = 3 : i64, size = 2 : i64, slot_kinds = array<i8: 0, 3>}> : (!eco.value, i32) -> !eco.value
    %cc = eco.project.custom %ctor[1] <{layout = array<i8: 0, 3>}> : !eco.value -> i32
    eco.dbg %cc : i32
    // CHECK: [eco.dbg] 'B'

    // Tuples.
    %p = eco.construct.tuple2 %i7, %e <{unboxed_bitmap = 1}> : i64, !eco.value -> !eco.value
    %p0 = eco.project.tuple2 %p[0] <{layout = array<i8: 1, 0>}> : !eco.value -> i64
    eco.dbg %p0 : i64
    // CHECK: [eco.dbg] 7
    %q = eco.construct.tuple3 %e, %c, %f <{unboxed_bitmap = 44}> : !eco.value, i32, f64 -> !eco.value
    %q2 = eco.project.tuple3 %q[2] <{layout = array<i8: 0, 3, 2>}> : !eco.value -> f64
    eco.dbg %q2 : f64
    // CHECK: [eco.dbg] 2.5

    %zero = arith.constant 0 : i64
    return %zero : i64
  }
}
