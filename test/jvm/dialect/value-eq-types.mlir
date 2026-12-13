// eco.value.eq with a type_id as the JVM lowering emits it (EcoToJvmEquality.h; valueEqTypes, H14
// stage 2), over the lowering fixture value-eq-types.mlir: a site of a specialised type calls the
// generated <pkg>Eq.eq$<id> (Object,Object)Z; a String site Rt.stringEq; a recursive type (Tree, id 7)
// and a site without type_id Rt.valueEq. The constructor method checks identity, both operands
// Customs, equal tags within the type's, then instanceof the constructor's layout class, compares a
// Float slot with dcmpl and a type-variable slot through slot$, and leaves every other pair to
// Structural.equal; the List Float method loops over ConsD cells (a jvm.goto back to the loop head,
// no call of itself); slot$ compares a Double pair by value before Structural.equal.
//
// RUN: %eco-jvmc %S/../lowering/value-eq-types.mlir --emit=jvm-mlir -o - | %FileCheck %s
// RUN: %eco-jvmc %S/../lowering/value-eq-types.mlir --emit=jvm-mlir -o - | %FileCheck %s --check-prefix=EQ
// RUN: %eco-jvmc %S/../lowering/value-eq-types.mlir --emit=jvm-stack-mlir -o %t/s.mlir
// RUN: %eco-jvmc %S/../lowering/heap.mlir --emit=jvm-mlir -o - | %FileCheck %s --check-prefix=UNTYPED
//
// CHECK-LABEL: jvm.method @main
// CHECK: jvm.invokestatic @"eco/program/Eq"::@eq$6({{.*}}) "(Ljava/lang/Object;Ljava/lang/Object;)Z"
// CHECK: jvm.invokestatic @"eco/runtime/Rt"::@valueEq({{.*}}) "(Ljava/lang/Object;Ljava/lang/Object;)I" : (!jvm.ref<"eco/runtime/shape/CustomOJO">
// CHECK: jvm.invokestatic @"eco/program/Eq"::@eq$8(
// CHECK: jvm.invokestatic @"eco/program/Eq"::@eq$9(
// CHECK: jvm.invokestatic @"eco/runtime/Rt"::@stringEq(
// CHECK: jvm.invokestatic @"eco/program/Eq"::@eq$10(
// CHECK: jvm.invokestatic @"eco/runtime/Rt"::@valueEq(
//
// EQ-LABEL: jvm.class @"eco/program/Eq" extends "java/lang/Object" access public|final|super source "eco-equality"
// EQ-LABEL: jvm.method @eq$6 "(Ljava/lang/Object;Ljava/lang/Object;)Z" access public|static
// EQ: jvm.if_acmp ne %arg0, %arg1
// EQ: jvm.instanceof %arg0, !jvm.ref<"eco/runtime/Custom">
// EQ: jvm.getfield {{.*}} @"eco/runtime/Custom"::@tag "I"
// EQ: jvm.instanceof %arg0, !jvm.ref<"eco/runtime/shape/CustomDO">
// EQ: jvm.getfield {{.*}} @"eco/runtime/shape/CustomDO"::@f0 "D"
// EQ: jvm.dcmpl
// EQ: jvm.invokestatic @"eco/program/Eq"::@slot$(
// EQ: jvm.invokestatic @"eco/runtime/Structural"::@equal(%arg0, %arg1)
// EQ-LABEL: jvm.method @eq$8
// EQ: jvm.instanceof {{.*}} !jvm.ref<"eco/runtime/shape/ConsD">
// EQ: jvm.getfield {{.*}} @"eco/runtime/shape/ConsD"::@head "D"
// EQ: jvm.getfield {{.*}} @"eco/runtime/Cons"::@tail
// EQ-NEXT: jvm.getfield {{.*}} @"eco/runtime/Cons"::@tail
// EQ-NEXT: jvm.goto ^bb1(
// EQ: jvm.invokestatic @"eco/runtime/Structural"::@equal(
// EQ-LABEL: jvm.method @eq$9
// EQ: jvm.instanceof %arg0, !jvm.ref<"eco/runtime/shape/RecordDO">
// EQ: jvm.invokestatic @"eco/runtime/Rt"::@stringEq(
// EQ-LABEL: jvm.method @eq$10
// EQ: jvm.instanceof %arg0, !jvm.ref<"eco/runtime/shape/CustomJO">
// EQ: jvm.lcmp
// EQ: jvm.invokestatic @"eco/runtime/Structural"::@equal(
// EQ-LABEL: jvm.method @slot$
// EQ: jvm.instanceof %arg0, !jvm.ref<"java/lang/Double">
// EQ: jvm.dcmpl
// EQ: jvm.invokestatic @"eco/runtime/Structural"::@equal(
// EQ-NOT: jvm.method @eq$7
//
// UNTYPED-NOT: eco/program/Eq
// UNTYPED: jvm.invokestatic @"eco/runtime/Rt"::@valueEq(
// UNTYPED-NOT: eco/program/Eq
