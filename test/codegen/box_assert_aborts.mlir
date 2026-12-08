// RUN: not --crash %ecoc %s -emit=jit -forbid-primitive-boxes 2>&1 | %FileCheck %s
//
// The box assert (REP_BOX_002, plans/primitive-boxing-zero.md §7): with ECO_FORBID_PRIMITIVE_BOXES at 1, creating a
// boxed Int aborts the program with a FATAL naming the type. ecoc permits boxes for the hand-written MLIR of these
// tests; -forbid-primitive-boxes withdraws that, as for a program.

module {
  func.func @main() -> i64 {
    %c7 = arith.constant 7 : i64
    %b = eco.box %c7 : i64 -> !eco.value
    eco.dbg %b : !eco.value
    %c0 = arith.constant 0 : i64
    return %c0 : i64
  }
}

// CHECK: FATAL: a boxed Int was created (ECO_FORBID_PRIMITIVE_BOXES, REP_BOX_002)
