// elm/core's List.range lowered to one runtime call (JVM phase 6 plan 04 S5, JVM_CGEN_013), over
// test/jvm/lowering/list-range.mlir: the method of @"List_range_$_1" (elm/core's exact body) is
// ChunkBuilder.range(lo, hi, Empty.INSTANCE) and nothing else; @"List_range_$_3" (another tail) and
// @"List_range_$_4x" (not a mono symbol) keep their call of List_rangeHelp_$_2.
//
// RUN: %eco-jvmc %S/../lowering/list-range.mlir --emit=jvm-mlir -o - | %FileCheck %s
//
// CHECK-LABEL: jvm.method @List_range_$_1 "(JJ)Ljava/lang/Object;"
// CHECK-NEXT: ^bb0(
// CHECK-NEXT: jvm.getstatic @"eco/runtime/Empty"::@INSTANCE
// CHECK-NEXT: jvm.invokestatic @"eco/runtime/ChunkBuilder"::@range({{.*}}) "(JJLjava/lang/Object;)Ljava/lang/Object;"
// CHECK-NEXT: jvm.return
// CHECK-LABEL: jvm.method @List_range_$_3 
// CHECK: jvm.invokestatic @"eco/program/P0"::@List_rangeHelp_$_2(
// CHECK-LABEL: jvm.method @List_range_$_4x 
// CHECK: jvm.invokestatic @"eco/program/P0"::@List_rangeHelp_$_2(
// CHECK-LABEL: jvm.method @main "()J"
