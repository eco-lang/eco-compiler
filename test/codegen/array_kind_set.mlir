// RUN: %ecoc %s -emit=jit 2>&1 | %FileCheck %s
//
// HEAP_046, codegen half: an Array Int built by Array.push and changed by Array.set, as
// Compiler.GenerateMlir.ArraySpan emits them (eco.span sequences over !eco.span.cursor<array, int>,
// plans/eco-span-03 follow-up 2), is an Int array (kind 1) holding its elements raw: eco.span.alloc
// gives the builder the cursor's kind, eco.span.copy keeps the source's slots, and every element reads
// back as its value after a minor collection. The runtime half (elm_array_push_box binding the kind of
// an empty array from its first boxed element) is test/kernel/JsArrayKernelTest.cpp's.

// CHECK: [eco.dbg] 10
// CHECK: [eco.dbg] 99
// CHECK: [eco.dbg] 30

module {
  llvm.func @eco_minor_gc()

  // Array.push %v onto %a.
  func.func @push(%v: i64, %a: !eco.value) -> !eco.value {
    %n = eco.span.length array %a published : !eco.value -> i64
    %one = arith.constant 1 : i64
    %n1 = arith.addi %n, %one : i64
    %n32 = arith.trunci %n1 : i64 to i32
    %r, %d0 = eco.span.alloc %n32 : i32 -> !eco.value, !eco.span.cursor<array, int>
    %s0 = eco.span.cursor %a published : !eco.value -> !eco.span.cursor<array, int>
    %d1, %s1 = eco.span.copy %r, %d0, %a, %s0, %n : !eco.span.cursor<array, int>, !eco.span.cursor<array, int>, i64
    %d2 = eco.span.write %r, %d1, %v : i64, !eco.span.cursor<array, int>
    eco.span.finish %r, %d2 : !eco.value, !eco.span.cursor<array, int>
    return %r : !eco.value
  }

  func.func @main() -> i64 {
    %c10 = arith.constant 10 : i64
    %c20 = arith.constant 20 : i64
    %c30 = arith.constant 30 : i64
    %c99 = arith.constant 99 : i64
    %z32 = arith.constant 0 : i32
    %e, %ec = eco.span.alloc %z32 : i32 -> !eco.value, !eco.span.cursor<array, int>
    eco.span.finish %e, %ec : !eco.value, !eco.span.cursor<array, int>
    %a1 = func.call @push(%c10, %e) : (i64, !eco.value) -> !eco.value
    %a2 = func.call @push(%c20, %a1) : (i64, !eco.value) -> !eco.value
    %a3 = func.call @push(%c30, %a2) : (i64, !eco.value) -> !eco.value

    %i0 = arith.constant 0 : i64
    %i1 = arith.constant 1 : i64
    %i2 = arith.constant 2 : i64
    // Array.set 1 99
    %n = eco.span.length array %a3 published : !eco.value -> i64
    %n32 = arith.trunci %n : i64 to i32
    %s, %d0 = eco.span.alloc %n32 : i32 -> !eco.value, !eco.span.cursor<array, int>
    %c0 = eco.span.cursor %a3 published : !eco.value -> !eco.span.cursor<array, int>
    %d1, %c1 = eco.span.copy %s, %d0, %a3, %c0, %n : !eco.span.cursor<array, int>, !eco.span.cursor<array, int>, i64
    eco.span.store %s, %d0, %i1, %c99 : !eco.span.cursor<array, int>, i64
    eco.span.finish %s, %d1 : !eco.value, !eco.span.cursor<array, int>

    llvm.call @eco_minor_gc() : () -> ()

    %rc = eco.span.cursor %s published : !eco.value -> !eco.span.cursor<array, int>
    %v0 = eco.span.load %s, %rc, %i0 published : !eco.span.cursor<array, int> -> i64
    eco.dbg %v0 : i64
    %v1 = eco.span.load %s, %rc, %i1 published : !eco.span.cursor<array, int> -> i64
    eco.dbg %v1 : i64
    %v2 = eco.span.load %s, %rc, %i2 published : !eco.span.cursor<array, int> -> i64
    eco.dbg %v2 : i64

    %z = arith.constant 0 : i64
    return %z : i64
  }
}
