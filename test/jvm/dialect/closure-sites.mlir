// The closure site forms in the conversion's SSA form (design_docs/jvm-backend/closures-and-calls.md §6, §10;
// plans/jvm-phase4-03-closure-lowering.md), over test/jvm/lowering/closure-sites.mlir (which runs them)
// and closure-layout-stamp.mlir. No Object[] and no Rt.box* at a typed saturating site; a traced
// application is a direct invokestatic and its creation is not emitted; typed sites call the runtime's
// typed entry unguarded, a program signature the guarded eco/program/Fn entry; above four arguments
// Closure.apply; a stamped site reads the captures by position from the capture-layout class.
//
// RUN: %eco-jvmc %S/../lowering/closure-sites.mlir --emit=jvm-mlir -o - | %FileCheck %s
// RUN: %eco-jvmc %S/../lowering/closure-sites.mlir --emit=jvm-stack-mlir -o - | %FileCheck %s --check-prefix=STACK
// RUN: %eco-jvmc %S/../lowering/closure-layout-stamp.mlir --emit=jvm-mlir -o - | %FileCheck %s --check-prefix=LAYOUT
//
// The untraceable typed site and the generic one with a runtime signature: one checkcast, call_J_J.
// CHECK-LABEL: jvm.method @useJJ "(Ljava/lang/Object;J)J"
// CHECK-NEXT: ^bb0(
// CHECK-NEXT: jvm.checkcast %arg0 : !jvm.ref<"java/lang/Object"> -> !jvm.ref<"eco/runtime/Closure">
// CHECK-NEXT: jvm.invokevirtual @"eco/runtime/Closure"::@call_J_J({{.*}}) "(J)J"
// CHECK-LABEL: jvm.method @useGenericJJ
// CHECK: jvm.invokevirtual @"eco/runtime/Closure"::@call_J_J(
// A program signature (JOO_D, not in the runtime's set): instanceof eco/program/Fn, else boxed_JOO_D.
// CHECK-LABEL: jvm.method @useProg
// CHECK: jvm.instanceof %arg0, !jvm.ref<"eco/program/Fn">
// CHECK: jvm.invokevirtual @"eco/program/Fn"::@call_JOO_D(
// CHECK: jvm.invokestatic @"eco/program/Fn"::@boxed_JOO_D(
// An all-boxed signature: call2 on Closure, nothing boxed.
// CHECK-LABEL: jvm.method @useBoxed
// CHECK: jvm.invokevirtual @"eco/runtime/Closure"::@call2(
// Five arguments with a program signature (up to eight): the guarded Fn entry, no array.
// CHECK-LABEL: jvm.method @use5
// CHECK: jvm.instanceof %arg0, !jvm.ref<"eco/program/Fn">
// CHECK: jvm.invokevirtual @"eco/program/Fn"::@call_JJJJJ_J(
// CHECK: jvm.invokestatic @"eco/program/Fn"::@boxed_JJJJJ_J(
// A stamped site with _pap_prefix 1: instanceof the typed PAP class, its field, the evaluator.
// CHECK-LABEL: jvm.method @useStampedPap
// CHECK: jvm.instanceof %arg0, !jvm.ref<"eco/program/fn/add3~p1">
// CHECK: jvm.getfield {{.*}} @"eco/program/fn/add3~p1"::@c0 "J"
// CHECK-NEXT: jvm.invokestatic @"eco/program/P0"::@add3(
// CHECK: jvm.invokevirtual @"eco/runtime/Closure"::@call_JJ_J(
// eco.project.closure of a partial application: the typed PAP class's field, else heldValue.
// CHECK-LABEL: jvm.method @foldPap
// CHECK: jvm.instanceof %arg0, !jvm.ref<"eco/program/fn/add3~p1">
// CHECK: jvm.getfield {{.*}} @"eco/program/fn/add3~p1"::@c0 "J"
// CHECK: jvm.invokevirtual @"eco/runtime/Closure"::@heldValue(
// CHECK-NEXT: jvm.invokestatic @"eco/runtime/Closure"::@resultJ(
// main: the traced saturating site is a direct call (the shared add3 closure is not read); a partial
// application traced through another one builds add3~p2 with both held Ints; the generic all-boxed
// partial application goes through call1 (the base builds a Pap); six typed captures go to one
// constructor; the group writes its sibling fields into the layout class; the kernel target's class.
// CHECK-LABEL: jvm.method @main
// CHECK: jvm.invokestatic @"eco/program/P0"::@add3(
// CHECK: jvm.invokespecial_init {{.*}} @"eco/program/fn/add3~p2"::@"<init>" "(JJ)V"
// CHECK: jvm.invokestatic @"eco/program/P0"::@add3(
// CHECK: jvm.getstatic @"eco/program/fn/pair"::@INSTANCE
// CHECK: jvm.invokevirtual @"eco/runtime/Closure"::@call1(
// Over-application of a traced closure (DirectOver): the target with its stage's argument, then the
// rest through the entry choice on its result.
// CHECK: jvm.invokestatic @"eco/program/P0"::@use5(
// CHECK: jvm.invokestatic @"eco/program/P0"::@mk2(
// CHECK-NEXT: jvm.checkcast
// CHECK-NEXT: jvm.invokevirtual @"eco/runtime/Closure"::@call_J_J(
// CHECK: jvm.invokespecial_init {{.*}} @"eco/program/fn/six$cap"::@"<init>" "(JDIJDI)V"
// CHECK: jvm.invokespecial_init {{.*}} @"eco/program/fn/ev$cap"::@"<init>" "(J)V"
// CHECK: jvm.invokespecial_init {{.*}} @"eco/program/fn/od$cap"::@"<init>" "(J)V"
// CHECK: jvm.putfield {{.*}} @"eco/program/fn/caps/CapsJO"::@c1 "Ljava/lang/Object;"
// CHECK: jvm.putfield {{.*}} @"eco/program/fn/caps/CapsJO"::@c1 "Ljava/lang/Object;"
// CHECK: jvm.getstatic @"eco/program/fn/Elm_Kernel_String_length"::@INSTANCE
// CHECK: jvm.invokevirtual @"eco/runtime/Closure"::@call_O_J(
// The wide target: its captures boxed in one array, its class overrides sat only.
// CHECK: jvm.invokespecial_init {{.*}} @"eco/program/fn/wide129"::@"<init>" "([Ljava/lang/Object;)V"
// The program's Fn with its one entry and slow path; the layout classes; the classes.
// CHECK-LABEL: jvm.class @"eco/program/Fn" extends "eco/runtime/Closure" access public|super|abstract
// CHECK: jvm.method @call_JOO_D
// CHECK: jvm.invokevirtual @"eco/runtime/Closure"::@call3(
// CHECK: jvm.invokestatic @"eco/runtime/Closure"::@resultD(
// CHECK: jvm.method @boxed_JOO_D "(Ljava/lang/Object;JLjava/lang/Object;Ljava/lang/Object;)D" access public|static
// CHECK-LABEL: jvm.class @"eco/program/fn/caps/CapsJDCJDC" extends "eco/program/Fn" access public|super|abstract
// CHECK: jvm.field @c0 : "J" access public|final
// CHECK: jvm.field @c5 : "I" access public|final
// CHECK: jvm.method @"<init>" "(IIJDIJDI)V" access protected
// CHECK-LABEL: jvm.class @"eco/program/fn/caps/CapsJO" extends "eco/program/Fn"
// CHECK: jvm.field @c0 : "J" access public|final
// CHECK-NEXT: jvm.field @c1 : "Ljava/lang/Object;" access public
// CHECK-LABEL: jvm.class @"eco/program/fn/add3" extends "eco/program/Fn"
// CHECK: jvm.method @call3
// CHECK-NEXT: ^bb0(
// CHECK: jvm.return
// CHECK-NEXT: }
// CHECK-NEXT: }
// CHECK-LABEL: jvm.class @"eco/program/fn/mixF" extends "eco/program/Fn"
// CHECK: jvm.method @call_JOO_D "(JLjava/lang/Object;Ljava/lang/Object;)D" access public
// CHECK-LABEL: jvm.class @"eco/program/fn/six$cap" extends "eco/program/fn/caps/CapsJDCJDC"
// CHECK: jvm.method @call_J_J "(J)J" access public
// CHECK: jvm.getfield %arg0, @"eco/program/fn/caps/CapsJDCJDC"::@c5 "I"
// CHECK-LABEL: jvm.class @"eco/program/fn/ev$cap" extends "eco/program/fn/caps/CapsJO"
// CHECK: jvm.method @"<init>" "(J)V" access public
// CHECK: jvm.aconst_null
// CHECK-LABEL: jvm.class @"eco/program/fn/wide129" extends "eco/program/Fn"
// CHECK: jvm.field @cs : "[Ljava/lang/Object;" access public|final
// CHECK: jvm.method @sat "([Ljava/lang/Object;)Ljava/lang/Object;"
// CHECK: jvm.invokestatic @"eco/runtime/Closure"::@concat(
// CHECK-LABEL: jvm.class @"eco/program/fn/add3~p1" extends "eco/program/Fn"
// CHECK: jvm.field @c0 : "J" access public|final
// CHECK: jvm.method @call2
// CHECK: jvm.method @call_JJ_J "(JJ)J" access public
// CHECK: jvm.method @heldCount "()I"
// CHECK: jvm.method @heldValue "(I)Ljava/lang/Object;"
// CHECK-LABEL: jvm.class @"eco/program/fn/add3~p2" extends "eco/program/Fn"
// CHECK: jvm.method @call_J_J "(J)J" access public
//
// Stack form (jvm-stackify): the six-capture constructor takes its arguments from the stack in order,
// and a sibling field write is checkcast + putfield of the layout class's non-final field.
// STACK-LABEL: jvm.method @main "()Ljava/lang/Object;"
// STACK: @"eco/program/fn/six$cap"::@"<init>" "(JDIJDI)V"
// STACK: jvm.checkcast {{.*}} -> !jvm.ref<"eco/program/fn/caps/CapsJO">
// STACK: jvm.putfield {{.*}} @"eco/program/fn/caps/CapsJO"::@c1 "Ljava/lang/Object;"
// STACK-LABEL: jvm.method @"<init>" "(IIJDIJDI)V" access protected stack
// STACK: jvm.invokespecial_init
// STACK: jvm.putfield
//
// A stamped site whose closure may be any member of the layout group: checkcast the layout class
// (not the stamped target's), every slot by position, the stamped evaluator; and the template's
// eco.project.closure reads the same class.
// LAYOUT-LABEL: jvm.method @useStamped
// LAYOUT: jvm.checkcast %arg0 : !jvm.ref<"java/lang/Object"> -> !jvm.ref<"eco/program/fn/caps/CapsJO">
// LAYOUT: jvm.getfield {{.*}} @"eco/program/fn/caps/CapsJO"::@c0 "J"
// LAYOUT: jvm.getfield {{.*}} @"eco/program/fn/caps/CapsJO"::@c1 "Ljava/lang/Object;"
// LAYOUT-NEXT: jvm.invokestatic @"eco/program/P0"::@rep$cap(
// LAYOUT-LABEL: jvm.method @foldStamped
// LAYOUT: jvm.checkcast %arg0 : !jvm.ref<"java/lang/Object"> -> !jvm.ref<"eco/program/fn/caps/CapsJO">
// LAYOUT: jvm.getfield {{.*}} @"eco/program/fn/caps/CapsJO"::@c0 "J"
// LAYOUT-LABEL: jvm.class @"eco/program/fn/caps/CapsJO" extends "eco/program/Fn" access public|super|abstract
// LAYOUT: jvm.class @"eco/program/fn/caps/CapsO" extends "eco/program/Fn" access public|super|abstract
// LAYOUT-NEXT: jvm.field @c0 : "Ljava/lang/Object;" access public{{$}}
// LAYOUT: jvm.class @"eco/program/fn/rep$cap" extends "eco/program/fn/caps/CapsJO"
// LAYOUT: jvm.class @"eco/program/fn/copy$cap" extends "eco/program/fn/caps/CapsJO"
// LAYOUT: jvm.class @"eco/program/fn/factRep$cap" extends "eco/program/fn/caps/CapsO"
// LAYOUT: jvm.putfield %{{[0-9]+}}, %{{[0-9]+}}, @"eco/program/fn/caps/CapsO"::@c0 "Ljava/lang/Object;"
