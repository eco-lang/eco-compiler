// Chunk-aware list consumers in the conversion's SSA form (JVM phase 6 plan 04 S3), over
// test/jvm/lowering/list-chunks.mlir. A walk carried as a (node, idx) cursor (EcoToJvmListCursor.cpp)
// reads its head from the node's head field at idx 0 and from a[off + idx] of the Chunk<x> of the
// head's letter inside a run, and steps by testing the node's tail field for null (a cell, or a run's
// last element: (tail, 0)), else within the run's end - off (or ListChunk.run()/next() when the walk
// reads no head), never through the allocating Cons.tail(); a position escaping through a result slot
// becomes ListChunk.viewAt(idx) once, after the loop. A non-loop list_tail (@lenRec) keeps
// Cons.tail(). The inline templates test each list node for the Chunk<x> of their element letter and
// read its run from the backing (laload, aaload for a boxed list).
//
// RUN: %eco-jvmc %S/../lowering/list-chunks.mlir --emit=jvm-mlir -o - | %FileCheck %s
//
// CHECK-LABEL: jvm.method @wsum
// CHECK: jvm.getfield {{.*}}@"eco/runtime/shape/ConsJ"::@head "J"
// CHECK: jvm.getfield {{.*}}@"eco/runtime/shape/ChunkJ"::@a "[J"
// CHECK: jvm.getfield {{.*}}@"eco/runtime/shape/ChunkJ"::@off "I"
// CHECK: jvm.laload
// CHECK: jvm.getfield {{.*}}@"eco/runtime/Cons"::@tail "Ljava/lang/Object;"
// CHECK-NEXT: jvm.ifnull
// CHECK: jvm.getfield {{.*}}@"eco/runtime/shape/ChunkJ"::@end "I"
// CHECK: jvm.getfield {{.*}}@"eco/runtime/shape/ChunkJ"::@next "Ljava/lang/Object;"
// CHECK-LABEL: jvm.method @lenw
// CHECK: jvm.getfield {{.*}}@"eco/runtime/Cons"::@tail "Ljava/lang/Object;"
// CHECK-NEXT: jvm.ifnull
// CHECK: jvm.invokeinterface @"eco/runtime/ListChunk"::@run(
// CHECK: jvm.invokeinterface @"eco/runtime/ListChunk"::@next(
// CHECK-LABEL: jvm.method @dropLt
// CHECK: jvm.laload
// CHECK: jvm.getfield {{.*}}@"eco/runtime/Cons"::@tail "Ljava/lang/Object;"
// CHECK: jvm.invokeinterface @"eco/runtime/ListChunk"::@viewAt({{.*}}) "(I)Leco/runtime/Cons;"
// CHECK-LABEL: jvm.method @nested
// CHECK: jvm.getfield {{.*}}@"eco/runtime/Cons"::@tail "Ljava/lang/Object;"
// CHECK-NEXT: jvm.ifnull
// CHECK: jvm.getfield {{.*}}@"eco/runtime/Cons"::@tail "Ljava/lang/Object;"
// CHECK-NEXT: jvm.ifnull
// CHECK-LABEL: jvm.method @lastOf
// CHECK: jvm.getfield {{.*}}@"eco/runtime/Cons"::@tail "Ljava/lang/Object;"
// CHECK: jvm.getfield {{.*}}@"eco/runtime/Cons"::@tail "Ljava/lang/Object;"
// CHECK-LABEL: jvm.method @caseWalk
// CHECK: jvm.invokestatic @"eco/runtime/Rt"::@getTag(
// CHECK: jvm.laload
// CHECK-LABEL: jvm.method @wsumF
// CHECK: jvm.getfield {{.*}}@"eco/runtime/shape/ChunkD"::@a "[D"
// CHECK: jvm.daload
// CHECK-LABEL: jvm.method @wsumC
// CHECK: jvm.getfield {{.*}}@"eco/runtime/shape/ChunkC"::@a "[I"
// CHECK: jvm.iaload
// CHECK-LABEL: jvm.method @wsumO
// CHECK: jvm.getfield {{.*}}@"eco/runtime/shape/ChunkO"::@a "[Ljava/lang/Object;"
// CHECK: jvm.aaload
// CHECK-LABEL: jvm.method @lenRec
// CHECK: jvm.invokevirtual @"eco/runtime/Cons"::@tail({{.*}}) "()Ljava/lang/Object;"
// CHECK-LABEL: jvm.method @main
// CHECK: jvm.instanceof {{.*}}!jvm.ref<"eco/runtime/shape/ChunkJ">
// CHECK: jvm.getfield {{.*}}@"eco/runtime/shape/ChunkJ"::@a "[J"
// CHECK: jvm.laload
// CHECK: jvm.getfield {{.*}}@"eco/runtime/shape/ChunkJ"::@next "Ljava/lang/Object;"
// CHECK: jvm.instanceof {{.*}}!jvm.ref<"eco/runtime/shape/ChunkO">
// CHECK: jvm.aaload
