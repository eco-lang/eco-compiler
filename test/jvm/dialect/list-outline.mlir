// List-template outlining (P6-06, JVM_CGEN_014) in the conversion's SSA form, over
// test/jvm/lowering/list-chunks.mlir. A function whose method would be over the outlining budget with its
// list templates inline is converted again with them as calls of private static synthetic helpers of its
// class (<method>~lt<n>), each the same inline expansion over its live-in values: chunk arms and the direct
// callee stay, in the helper. With the default budget (8,000 bytes) @main (3,031 bytes measured) keeps its
// templates inline. With --arm-budget=2500 outlining its mapN and filter_map instances is enough (2,091 bytes):
// its two map2 instances share one helper (the same op, attributes and value kinds) and its filter_map gets
// its own. With --arm-budget=2000 every template is outlined (471 bytes, 14 helpers for 15 instances).
// With --arm-budget=100 outlining cannot bring it under the budget, so it is left as it is (inline).
// test/jvm/lowering/list-chunks-budget.mlir runs the program lowered with --arm-budget=2000.
//
// RUN: %eco-jvmc %S/../lowering/list-chunks.mlir --emit=jvm-mlir -o - | %FileCheck %s --check-prefix=INLINE
// RUN: %eco-jvmc %S/../lowering/list-chunks.mlir --emit=jvm-mlir --arm-budget=2500 -o - | %FileCheck %s --check-prefix=MAPN
// RUN: %eco-jvmc %S/../lowering/list-chunks.mlir --emit=jvm-mlir --arm-budget=2000 -o - | %FileCheck %s --check-prefix=ALL
// RUN: %eco-jvmc %S/../lowering/list-chunks.mlir --emit=jvm-mlir --arm-budget=100 -o - | %FileCheck %s --check-prefix=LEFT
//
// INLINE-NOT: ~lt
// INLINE-LABEL: jvm.method @main "()J"
// INLINE: jvm.instanceof {{.*}}!jvm.ref<"eco/runtime/shape/ChunkJ">
//
// MAPN-LABEL: jvm.method @"main~lt0" "(Ljava/lang/Object;Ljava/lang/Object;)Ljava/lang/Object;" access private|static|synthetic
// MAPN: jvm.instanceof {{.*}}!jvm.ref<"eco/runtime/shape/ChunkJ">
// MAPN: jvm.invokestatic @"eco/program/P0"::@sub2(
// MAPN-LABEL: jvm.method @"main~lt1" "(Ljava/lang/Object;)Ljava/lang/Object;" access private|static|synthetic
// MAPN: jvm.instanceof {{.*}}!jvm.ref<"eco/runtime/shape/ChunkJ">
// MAPN-NOT: ~lt2
// MAPN-LABEL: jvm.method @main "()J"
// MAPN: jvm.invokestatic @"eco/program/P0"::@"main~lt0"(
// MAPN: jvm.invokestatic @"eco/program/P0"::@"main~lt0"(
// MAPN: jvm.invokestatic @"eco/program/P0"::@"main~lt1"(
//
// ALL: jvm.method @"main~lt13"
// ALL-NOT: ~lt14
// ALL-LABEL: jvm.method @main "()J"
// ALL: jvm.invokestatic @"eco/program/P0"::@"main~lt0"(
//
// LEFT-NOT: ~lt
// LEFT-LABEL: jvm.method @main "()J"
// LEFT: jvm.instanceof {{.*}}!jvm.ref<"eco/runtime/shape/ChunkJ">
