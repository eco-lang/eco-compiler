// The list tag peepholes in the conversion's SSA form (JVM phase 6 K2, JVM_CGEN_011; EcoToJvmHeap.cpp
// lowerTagTest), over test/jvm/lowering/list-tag-tests.mlir: @sum's loop test `get_tag == 0xFFFD` is a
// reference compare with Empty.INSTANCE, and @len's cons test of a list it projects is `instanceof Cons`,
// neither calling Rt.getTag; @tags, whose operand is not proven a list, keeps Rt.getTag for its tests
// against 1 and for the get_tag that is also compared with 0, and compares with Empty only where a
// get_tag's every use is a test against 0xFFFD.
//
// RUN: %eco-jvmc %S/../lowering/list-tag-tests.mlir --emit=jvm-mlir -o - | %FileCheck %s
//
// CHECK-LABEL: jvm.method @sum
// CHECK: ^bb1(%{{[0-9]+}}: !jvm.ref
// CHECK-NEXT: jvm.getstatic @"eco/runtime/Empty"::@INSTANCE
// CHECK-NEXT: jvm.if_acmp eq
// CHECK-LABEL: jvm.method @len
// CHECK: ^bb0(%arg0
// CHECK-NEXT: jvm.instanceof %arg0, !jvm.ref<"eco/runtime/Cons">
// CHECK: jvm.invokevirtual @"eco/runtime/Cons"::@tail({{.*}}) "()Ljava/lang/Object;"
// CHECK-NEXT: jvm.getstatic @"eco/runtime/Empty"::@INSTANCE
// CHECK-NEXT: jvm.if_acmp ne
// CHECK-LABEL: jvm.method @tags
// CHECK: ^bb0(%arg0
// CHECK-NEXT: @"eco/runtime/Rt"::@getTag(%arg0)
// CHECK: @"eco/runtime/Rt"::@getTag(%arg0)
// CHECK: jvm.getstatic @"eco/runtime/Empty"::@INSTANCE
// CHECK: @"eco/runtime/Rt"::@getTag(%arg0)
// CHECK-LABEL: jvm.method @main
