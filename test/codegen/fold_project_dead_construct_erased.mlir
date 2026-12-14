// RUN: %ecoc %s -emit=llvm 2>&1 | %FileCheck %s
//
// EcoFoldProject folds `eco.project.tuple2` of an `eco.construct.tuple2` to the stored operand, and then
// erases the ops its folds left dead (plans/native-perf-gaps-from-jvm-study.md P3.3). The construct here has
// no other use, so no allocation is emitted: the function returns its first argument. With `ECO_MLIR_DCE=0`
// the dead construct stays and is lowered to a bump allocation (`eco_bump_state`), which LLVM cannot remove.
// A `case (a, b) of` over two values builds such a tuple, as in Levenshtein's inner loop.
//
// CHECK-LABEL: define i64 @firstOfPair(
// CHECK-NEXT: ret i64 %0
// CHECK-NEXT: }

module {
  func.func @firstOfPair(%a: i64, %b: i64) -> i64 {
    %t = eco.construct.tuple2 %a, %b <{unboxed_bitmap = 5}> : i64, i64 -> !eco.value
    %x = eco.project.tuple2 %t[0] : !eco.value -> i64
    return %x : i64
  }
}
