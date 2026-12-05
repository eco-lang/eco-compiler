// RUN: %ecoc %s -emit=jit 2>&1 | %FileCheck %s
//
// kernel-opt-10 Phase 1: values are UNCHANGED whether or not MLIR CSE merged
// structurally identical pure ops. Two textually identical constructs project
// to the same values with CSE on (one allocation) and off (two).
//
// (b) is the Phase-0.1 purity-audit regression lock, in its span form
// (plans/eco-span-03 follow-up 2): an `eco.span.load … published` and its
// `eco.span.cursor … published` have no memory effect, and CSE merges them
// REGARDLESS of intervening effects, so this is only sound because
// `published` is never put on a builder and every array writer (the
// eco.span sequence for Array.set) builds a new array. `%v0` (load before the
// set) and `%v1` (the same load repeated after it; CSE may merge it with %v0)
// must BOTH read the OLD value, and `%v2` (a load of the set's result) the new
// one. This fixture fails loudly the day someone writes into a published array
// in place while its loads keep `published`.

module {
  func.func @main() -> i64 {
    %c1 = arith.constant 1 : i64
    %c2 = arith.constant 2 : i64

    %b1 = eco.box %c1 : i64 -> !eco.value
    %b2 = eco.box %c2 : i64 -> !eco.value

    // (a) two identical constructs: CSE may merge the allocations; the
    // projected values must not change.
    %x = eco.construct.custom(%b1, %b2) <{slot_kinds = array<i8: 0, 0>, tag = 0 : i64, size = 2 : i64}> : (!eco.value, !eco.value) -> !eco.value
    %y = eco.construct.custom(%b1, %b2) <{slot_kinds = array<i8: 0, 0>, tag = 0 : i64, size = 2 : i64}> : (!eco.value, !eco.value) -> !eco.value

    %px = eco.project.custom %x[0] : !eco.value -> !eco.value
    %vx = eco.unbox %px : !eco.value -> i64
    eco.dbg %vx : i64
    // CHECK: [eco.dbg] 1

    %py = eco.project.custom %y[1] : !eco.value -> !eco.value
    %vy = eco.unbox %py : !eco.value -> i64
    eco.dbg %vy : i64
    // CHECK: [eco.dbg] 2

    // (b) the array clone invariant: Array.singleton 1, then Array.set 0 2, as
    // Compiler.GenerateMlir.ArraySpan emits them.
    %n1 = arith.constant 1 : i32
    %arr, %w0 = eco.span.alloc %n1 : i32 -> !eco.value, !eco.span.cursor<array, int>
    %w1 = eco.span.write %arr, %w0, %c1 : i64, !eco.span.cursor<array, int>
    eco.span.finish %arr, %w1 : !eco.value, !eco.span.cursor<array, int>
    %i0 = arith.constant 0 : i64

    %r0 = eco.span.cursor %arr published : !eco.value -> !eco.span.cursor<array, int>
    %v0 = eco.span.load %arr, %r0, %i0 published : !eco.span.cursor<array, int> -> i64
    eco.dbg %v0 : i64
    // CHECK: [eco.dbg] 1

    %n = eco.span.length array %arr published : !eco.value -> i64
    %n32 = arith.trunci %n : i64 to i32
    %arr2, %d0 = eco.span.alloc %n32 : i32 -> !eco.value, !eco.span.cursor<array, int>
    %s0 = eco.span.cursor %arr published : !eco.value -> !eco.span.cursor<array, int>
    %d1, %s1 = eco.span.copy %arr2, %d0, %arr, %s0, %n : !eco.span.cursor<array, int>, !eco.span.cursor<array, int>, i64
    eco.span.store %arr2, %d0, %i0, %c2 : !eco.span.cursor<array, int>, i64
    eco.span.finish %arr2, %d1 : !eco.value, !eco.span.cursor<array, int>

    // Identical to %v0's load: CSE may merge them across the set. Sound only
    // because the set builds a new array.
    %r1 = eco.span.cursor %arr published : !eco.value -> !eco.span.cursor<array, int>
    %v1 = eco.span.load %arr, %r1, %i0 published : !eco.span.cursor<array, int> -> i64
    eco.dbg %v1 : i64
    // CHECK: [eco.dbg] 1

    %r2 = eco.span.cursor %arr2 published : !eco.value -> !eco.span.cursor<array, int>
    %v2 = eco.span.load %arr2, %r2, %i0 published : !eco.span.cursor<array, int> -> i64
    eco.dbg %v2 : i64
    // CHECK: [eco.dbg] 2

    %z = arith.constant 0 : i64
    return %z : i64
  }
}
