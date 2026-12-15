// elm/core's List.range lowered to eco.runtime.ChunkBuilder.range (JVM phase 6 plan 04 S5,
// JVM_CGEN_013, EcoToJvmList.cpp lowerListRangeBody): @"List_range_$_1" has elm/core's exact body (an
// Empty constant, a call of List_rangeHelp_$_2 on its two parameters and that constant, its return), so
// its method is one ChunkBuilder.range call: cells up to 32 elements, chunk views above. The negative
// cases keep their own code: @"List_range_$_3" passes a non-empty tail, @"List_range_$_4x" is not a
// mono symbol, and both must give the lists their bodies build. Covered: empty ranges (lo > hi), one
// element, 5, 32, 33, 40 and 100 elements (printed, or as a weighted sum and a non-loop length),
// negative bounds and ranges ending at Long.MAX_VALUE and starting at Long.MIN_VALUE (there the
// compiled rangeHelp would wrap hi - 1 past Long.MIN_VALUE and never end; ChunkBuilder.range gives the
// list elm/core means).
// test/jvm/dialect/list-range.mlir checks the emitted forms.
// CHECK: [eco.dbg] <empty>
// CHECK: [eco.dbg] [7]
// CHECK: [eco.dbg] [1,2,3,4,5]
// CHECK: [eco.dbg] [-3,-2,-1,0,1,2,3]
// CHECK: [eco.dbg] [1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16,17,18,19,20,21,22,23,24,25,26,27,28,29,30,31,32]
// CHECK: [eco.dbg] [1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16,17,18,19,20,21,22,23,24,25,26,27,28,29,30,31,32,33]
// CHECK: [eco.dbg] [1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16,17,18,19,20,21,22,23,24,25,26,27,28,29,30,31,32,33,34,35,36,37,38,39,40]
// CHECK: [eco.dbg] 338350
// CHECK: [eco.dbg] 100
// CHECK: [eco.dbg] [9223372036854775805,9223372036854775806,9223372036854775807]
// CHECK: [eco.dbg] [-9223372036854775808,-9223372036854775807,-9223372036854775806]
// CHECK: [eco.dbg] 9223372036854775807
// CHECK: [eco.dbg] [1,2,3,4,5,-7]
// CHECK: [eco.dbg] [1,2,3,4,5]
module {
  // elm/core's List.rangeHelp as the compiler emits it.
  func.func private @"List_rangeHelp_$_2"(%arg0: i64, %arg1: i64, %arg2: !eco.value) -> !eco.value {
    %false = arith.constant false
    %0 = eco.constant Empty : !eco.value
    %1:5 = scf.while (%arg3 = %arg0, %arg4 = %arg1, %arg5 = %arg2, %arg6 = %false, %arg7 = %0) : (i64, i64, !eco.value, i1, !eco.value) -> (i64, i64, !eco.value, i1, !eco.value) {
      %true = arith.constant true
      %2 = arith.xori %arg6, %true : i1
      scf.condition(%2) %arg3, %arg4, %arg5, %arg6, %arg7 : i64, i64, !eco.value, i1, !eco.value
    } do {
    ^bb0(%arg3: i64, %arg4: i64, %arg5: !eco.value, %arg6: i1, %arg7: !eco.value):
      %2 = eco.int.le %arg3, %arg4 : i64
      %3:5 = eco.case %2 : i1 [1, 0] -> (i64, i64, !eco.value, i1, !eco.value) {case_kind = "bool"} {
        %c1_i64 = arith.constant 1 : i64
        %4 = eco.int.sub %arg4, %c1_i64 : i64
        %5 = eco.construct.list %arg4, %arg5 <head_unboxed = true, head_kind = 1> : i64, !eco.value -> !eco.value
        %false_0 = arith.constant false
        %6 = eco.constant Empty : !eco.value
        eco.yield %arg3, %4, %5, %false_0, %6 : i64, i64, !eco.value, i1, !eco.value
      }, {
        %true = arith.constant true
        eco.yield %arg3, %arg4, %arg5, %true, %arg5 : i64, i64, !eco.value, i1, !eco.value
      }
      scf.yield %3#0, %3#1, %3#2, %3#3, %3#4 : i64, i64, !eco.value, i1, !eco.value
    }
    eco.return %1#4 : !eco.value
  }

  // elm/core's List.range: lowered to ChunkBuilder.range.
  func.func private @"List_range_$_1"(%arg0: i64, %arg1: i64) -> !eco.value {
    %0 = eco.constant Empty : !eco.value
    %1 = "eco.call"(%arg0, %arg1, %0) <{callee = @"List_rangeHelp_$_2"}> : (i64, i64, !eco.value) -> !eco.value
    eco.return %1 : !eco.value
  }

  // Not elm/core's body (a non-empty tail): lowered as written.
  func.func private @"List_range_$_3"(%arg0: i64, %arg1: i64) -> !eco.value {
    %e = eco.constant Empty : !eco.value
    %m7 = arith.constant -7 : i64
    %t = eco.construct.list %m7, %e <head_unboxed = true, head_kind = 1> : i64, !eco.value -> !eco.value
    %1 = "eco.call"(%arg0, %arg1, %t) <{callee = @"List_rangeHelp_$_2"}> : (i64, i64, !eco.value) -> !eco.value
    eco.return %1 : !eco.value
  }

  // Not a mono symbol: lowered as written.
  func.func private @"List_range_$_4x"(%arg0: i64, %arg1: i64) -> !eco.value {
    %0 = eco.constant Empty : !eco.value
    %1 = "eco.call"(%arg0, %arg1, %0) <{callee = @"List_rangeHelp_$_2"}> : (i64, i64, !eco.value) -> !eco.value
    eco.return %1 : !eco.value
  }

  // sum of k * x_k over the list, k from 1 (a cursor walk).
  func.func private @wsum(%xs: !eco.value) -> i64 {
    %z = arith.constant 0 : i64
    %one = arith.constant 1 : i64
    %r:3 = scf.while (%l = %xs, %k = %one, %acc = %z) : (!eco.value, i64, i64) -> (!eco.value, i64, i64) {
      %t = eco.get_tag %l : !eco.value -> i32
      %nil = arith.constant 65533 : i32
      %cons = arith.cmpi ne, %t, %nil : i32
      scf.condition(%cons) %l, %k, %acc : !eco.value, i64, i64
    } do {
    ^bb0(%l: !eco.value, %k: i64, %acc: i64):
      %h = eco.project.list_head %l : !eco.value -> i64
      %tl = eco.project.list_tail %l : !eco.value -> !eco.value
      %m = eco.int.mul %k, %h : i64
      %acc2 = eco.int.add %acc, %m : i64
      %k2 = eco.int.add %k, %one : i64
      scf.yield %tl, %k2, %acc2 : !eco.value, i64, i64
    }
    eco.return %r#2 : i64
  }

  // The length, by a non-loop recursion (Cons.tail()).
  func.func private @lenRec(%xs: !eco.value) -> i64 {
    %t = eco.get_tag %xs : !eco.value -> i32
    %nil = arith.constant 65533 : i32
    %isnil = arith.cmpi eq, %t, %nil : i32
    %r = eco.case %isnil : i1 [1, 0] -> (i64) {case_kind = "bool"} {
      %z = arith.constant 0 : i64
      eco.yield %z : i64
    }, {
      %tl = eco.project.list_tail %xs : !eco.value -> !eco.value
      %n = "eco.call"(%tl) <{callee = @lenRec}> : (!eco.value) -> i64
      %one = arith.constant 1 : i64
      %n1 = eco.int.add %n, %one : i64
      eco.yield %n1 : i64
    }
    eco.return %r : i64
  }

  // The last element of a non-empty list (a cursor walk).
  func.func private @last(%xs: !eco.value) -> i64 {
    %z = arith.constant 0 : i64
    %r:2 = scf.while (%l = %xs, %x = %z) : (!eco.value, i64) -> (!eco.value, i64) {
      %t = eco.get_tag %l : !eco.value -> i32
      %nil = arith.constant 65533 : i32
      %cons = arith.cmpi ne, %t, %nil : i32
      scf.condition(%cons) %l, %x : !eco.value, i64
    } do {
    ^bb0(%l: !eco.value, %x: i64):
      %h = eco.project.list_head %l : !eco.value -> i64
      %tl = eco.project.list_tail %l : !eco.value -> !eco.value
      scf.yield %tl, %h : !eco.value, i64
    }
    eco.return %r#1 : i64
  }

  func.func private @range(%lo: i64, %hi: i64) -> !eco.value {
    %r = "eco.call"(%lo, %hi) <{callee = @"List_range_$_1"}> : (i64, i64) -> !eco.value
    eco.return %r : !eco.value
  }

  func.func @main() -> i64 {
    %c1 = arith.constant 1 : i64
    %c4 = arith.constant 4 : i64
    %c5 = arith.constant 5 : i64
    %c7 = arith.constant 7 : i64
    %c3 = arith.constant 3 : i64
    %cm3 = arith.constant -3 : i64
    %c32 = arith.constant 32 : i64
    %c33 = arith.constant 33 : i64
    %c40 = arith.constant 40 : i64
    %c100 = arith.constant 100 : i64
    %max = arith.constant 9223372036854775807 : i64
    %maxm2 = arith.constant 9223372036854775805 : i64
    %min = arith.constant -9223372036854775808 : i64
    %minp2 = arith.constant -9223372036854775806 : i64
    %maxm99 = arith.constant 9223372036854775708 : i64
    %e = "eco.call"(%c5, %c4) <{callee = @range}> : (i64, i64) -> !eco.value
    eco.dbg %e : !eco.value
    %one = "eco.call"(%c7, %c7) <{callee = @range}> : (i64, i64) -> !eco.value
    eco.dbg %one : !eco.value
    %r5 = "eco.call"(%c1, %c5) <{callee = @range}> : (i64, i64) -> !eco.value
    eco.dbg %r5 : !eco.value
    %rn = "eco.call"(%cm3, %c3) <{callee = @range}> : (i64, i64) -> !eco.value
    eco.dbg %rn : !eco.value
    %r32 = "eco.call"(%c1, %c32) <{callee = @range}> : (i64, i64) -> !eco.value
    eco.dbg %r32 : !eco.value
    %r33 = "eco.call"(%c1, %c33) <{callee = @range}> : (i64, i64) -> !eco.value
    eco.dbg %r33 : !eco.value
    %r40 = "eco.call"(%c1, %c40) <{callee = @range}> : (i64, i64) -> !eco.value
    eco.dbg %r40 : !eco.value
    %r100 = "eco.call"(%c1, %c100) <{callee = @range}> : (i64, i64) -> !eco.value
    %w = "eco.call"(%r100) <{callee = @wsum}> : (!eco.value) -> i64
    eco.dbg %w : i64
    %n = "eco.call"(%r100) <{callee = @lenRec}> : (!eco.value) -> i64
    eco.dbg %n : i64
    %rmax = "eco.call"(%maxm2, %max) <{callee = @range}> : (i64, i64) -> !eco.value
    eco.dbg %rmax : !eco.value
    %rmin = "eco.call"(%min, %minp2) <{callee = @range}> : (i64, i64) -> !eco.value
    eco.dbg %rmin : !eco.value
    %rmax100 = "eco.call"(%maxm99, %max) <{callee = @range}> : (i64, i64) -> !eco.value
    %lm = "eco.call"(%rmax100) <{callee = @last}> : (!eco.value) -> i64
    eco.dbg %lm : i64
    %neg3 = "eco.call"(%c1, %c5) <{callee = @"List_range_$_3"}> : (i64, i64) -> !eco.value
    eco.dbg %neg3 : !eco.value
    %neg4 = "eco.call"(%c1, %c5) <{callee = @"List_range_$_4x"}> : (i64, i64) -> !eco.value
    eco.dbg %neg4 : !eco.value
    %z = arith.constant 0 : i64
    eco.return %z : i64
  }
}
