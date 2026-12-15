// Tuple scrutinee forwarding (P6-06, JVM_CGEN_015) in the conversion's SSA form, over
// test/jvm/lowering/tuple-forward.mlir: the `case (xs, ys)` walks @dot and @dot3 build no Tuple2OO or
// Tuple3OOO (each projection of the tuple is the list itself), so both lists are carried as (node, idx)
// cursors (JVM_CGEN_012): the tail field is read and null-tested and chunk runs are read from their
// backings, with no Cons.tail() call. @keep's tuple is also printed and stays. With
// ECO_JVM_TUPLE_FORWARD=0 (OFF) the tuple is built and the walks step through Cons.tail().
//
// RUN: %eco-jvmc %S/../lowering/tuple-forward.mlir --emit=jvm-mlir -o - | %FileCheck %s
// RUN: ECO_JVM_TUPLE_FORWARD=0 %eco-jvmc %S/../lowering/tuple-forward.mlir --emit=jvm-mlir -o - | %FileCheck %s --check-prefix=OFF
//
// CHECK-LABEL: jvm.method @dot "
// CHECK-NOT: Tuple2OO
// CHECK-NOT: @"eco/runtime/Cons"::@tail(
// CHECK: jvm.getfield {{.*}}@"eco/runtime/shape/ChunkJ"::@a "[J"
// CHECK: jvm.getfield {{.*}}@"eco/runtime/Cons"::@tail "Ljava/lang/Object;"
// CHECK-NEXT: jvm.ifnull
// CHECK-LABEL: jvm.method @dot3 "
// CHECK-NOT: Tuple3OOO
// CHECK-NOT: @"eco/runtime/Cons"::@tail(
// CHECK: jvm.getfield {{.*}}@"eco/runtime/shape/ChunkJ"::@a "[J"
// CHECK-LABEL: jvm.method @keep "
// CHECK: jvm.new : !jvm.uninit<"eco/runtime/shape/Tuple2JJ">
//
// OFF-LABEL: jvm.method @dot "
// OFF: jvm.new : !jvm.uninit<"eco/runtime/shape/Tuple2OO">
// OFF: jvm.invokevirtual @"eco/runtime/Cons"::@tail(
// OFF-LABEL: jvm.method @dot3 "
// OFF: jvm.new : !jvm.uninit<"eco/runtime/shape/Tuple3OOO">
