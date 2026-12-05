// RUN: %ecoc %s -emit=jit 2>&1 | %FileCheck %s
//
// plans/eco-span-03 P1: array spans of each element kind. An eco.span.alloc array
// of kind int, float and char is filled with eco.span.store, published with
// eco.span.finish, and read back through eco.span.cursor array and eco.span.load,
// ascending and descending (foldr's order). eco.span.length gives the length.

// CHECK: [eco.dbg] 3
// CHECK: [eco.dbg] 10
// CHECK: [eco.dbg] 20
// CHECK: [eco.dbg] 30
// CHECK: [eco.dbg] 30
// CHECK: [eco.dbg] 20
// CHECK: [eco.dbg] 10
// CHECK: [eco.dbg] 1.5
// CHECK: [eco.dbg] 2.5
// CHECK: [eco.dbg] 120
// CHECK: [eco.dbg] 0

module {
  func.func @main() -> i64 {
    %n3 = arith.constant 3 : i32
    %i0 = arith.constant 0 : i64
    %i1 = arith.constant 1 : i64
    %i2 = arith.constant 2 : i64

    %a, %ac = eco.span.alloc %n3 : i32 -> !eco.value, !eco.span.cursor<array, int>
    %v10 = arith.constant 10 : i64
    %v20 = arith.constant 20 : i64
    %v30 = arith.constant 30 : i64
    eco.span.store %a, %ac, %i0, %v10 : !eco.span.cursor<array, int>, i64
    eco.span.store %a, %ac, %i1, %v20 : !eco.span.cursor<array, int>, i64
    eco.span.store %a, %ac, %i2, %v30 : !eco.span.cursor<array, int>, i64
    eco.span.finish %a, %ac : !eco.value, !eco.span.cursor<array, int>

    %len = eco.span.length array %a : !eco.value -> i32
    %len64 = arith.extui %len : i32 to i64
    eco.dbg %len64 : i64
    %rc = eco.span.cursor %a : !eco.value -> !eco.span.cursor<array, int>
    %x0 = eco.span.load %a, %rc, %i0 : !eco.span.cursor<array, int> -> i64
    %x1 = eco.span.load %a, %rc, %i1 : !eco.span.cursor<array, int> -> i64
    %x2 = eco.span.load %a, %rc, %i2 : !eco.span.cursor<array, int> -> i64
    eco.dbg %x0 : i64
    eco.dbg %x1 : i64
    eco.dbg %x2 : i64
    %y2 = eco.span.load %a, %rc, %i2 : !eco.span.cursor<array, int> -> i64
    %y1 = eco.span.load %a, %rc, %i1 : !eco.span.cursor<array, int> -> i64
    %y0 = eco.span.load %a, %rc, %i0 : !eco.span.cursor<array, int> -> i64
    eco.dbg %y2 : i64
    eco.dbg %y1 : i64
    eco.dbg %y0 : i64

    %n2 = arith.constant 2 : i32
    %f, %fc = eco.span.alloc %n2 : i32 -> !eco.value, !eco.span.cursor<array, float>
    %f15 = arith.constant 1.5 : f64
    %f25 = arith.constant 2.5 : f64
    eco.span.store %f, %fc, %i0, %f15 : !eco.span.cursor<array, float>, f64
    eco.span.store %f, %fc, %i1, %f25 : !eco.span.cursor<array, float>, f64
    eco.span.finish %f, %fc : !eco.value, !eco.span.cursor<array, float>
    %frc = eco.span.cursor %f : !eco.value -> !eco.span.cursor<array, float>
    %g0 = eco.span.load %f, %frc, %i0 : !eco.span.cursor<array, float> -> f64
    %g1 = eco.span.load %f, %frc, %i1 : !eco.span.cursor<array, float> -> f64
    eco.dbg %g0 : f64
    eco.dbg %g1 : f64

    %n1 = arith.constant 1 : i32
    %c, %cc = eco.span.alloc %n1 : i32 -> !eco.value, !eco.span.cursor<array, char>
    %ch = arith.constant 120 : i32
    eco.span.store %c, %cc, %i0, %ch : !eco.span.cursor<array, char>, i32
    eco.span.finish %c, %cc : !eco.value, !eco.span.cursor<array, char>
    %crc = eco.span.cursor %c : !eco.value -> !eco.span.cursor<array, char>
    %d0 = eco.span.load %c, %crc, %i0 : !eco.span.cursor<array, char> -> i32
    %d064 = arith.extui %d0 : i32 to i64
    eco.dbg %d064 : i64

    %n0 = arith.constant 0 : i32
    %e, %ec = eco.span.alloc %n0 : i32 -> !eco.value, !eco.span.cursor<array, int>
    eco.span.finish %e, %ec : !eco.value, !eco.span.cursor<array, int>
    %elen = eco.span.length array %e : !eco.value -> i32
    %elen64 = arith.extui %elen : i32 to i64
    eco.dbg %elen64 : i64

    return %i0 : i64
  }
}
