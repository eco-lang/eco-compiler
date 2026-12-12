// The shape lowering in the conversion's SSA form (design_docs/jvm-backend/shapes.md §3.2, §5;
// plans/jvm-phase3-08-shape-lowering.md): over test/jvm/lowering/shapes.mlir (records, constructors,
// pairs, triples and lists with Int, Float and Char slots), no Rt.box* or Rt.unbox* call remains:
// typed sites neither box nor unbox (CHECK-NOT here means absent from the whole output). A typed
// construct is jvm.new + jvm.invokespecial_init of the layout's class with the primitives as they
// are; a typed projection is jvm.getfield at the slot's type. The generated classes come in key
// order after the program class, with typed fields, the constructor, create, arity, kind, get and
// the typed getters, and Main's <clinit> registers them in key order first. Over
// test/jvm/lowering/shapes-wide.mlir: a 126-slot layout gets no class and is read through the base
// accessors; a projection without `layout` reads through the accessor of its result type.
//
// RUN: %eco-jvmc %S/../lowering/shapes.mlir --emit=jvm-mlir -o - | %FileCheck %s
// RUN: %eco-jvmc %S/../lowering/shapes.mlir --emit=jvm-stack-mlir -o - | %FileCheck %s --check-prefix=REG
// RUN: %eco-jvmc %S/../lowering/shapes-wide.mlir --emit=jvm-mlir -o - | %FileCheck %s --check-prefix=WIDE
//
// CHECK-NOT: @"eco/runtime/Rt"::@box
// CHECK-NOT: @"eco/runtime/Rt"::@unbox
// CHECK-LABEL: jvm.method @main "()Ljava/lang/Object;"
// CHECK: jvm.invokespecial_init %{{[0-9]+}}(%0, %2, %3, %5) @"eco/program/shapes/RecordJDCO"::@"<init>" "(JDILjava/lang/Object;)V"
// CHECK-NEXT: jvm.getfield %8, @"eco/program/shapes/RecordJDCO"::@f0 "J"
// CHECK-NEXT: jvm.getfield %8, @"eco/program/shapes/RecordJDCO"::@f1 "D"
// CHECK-NEXT: jvm.getfield %8, @"eco/program/shapes/RecordJDCO"::@f2 "I"
// CHECK: @"eco/program/shapes/CustomJDC"::@"<init>" "(IJDI)V"
// CHECK: @"eco/runtime/shape/Tuple2JD"::@"<init>" "(JD)V"
// CHECK: @"eco/runtime/shape/Tuple3DCO"::@"<init>" "(DILjava/lang/Object;)V"
// CHECK: @"eco/runtime/shape/ConsC"::@"<init>" "(ILjava/lang/Object;)V"
// CHECK: jvm.getfield %34, @"eco/runtime/shape/ConsC"::@head "I"
// CHECK: @"eco/runtime/shape/ConsD"::@"<init>" "(DLjava/lang/Object;)V"
// CHECK: jvm.getfield %39, @"eco/runtime/Cons"::@tail "Ljava/lang/Object;"
// CHECK: jvm.class @"eco/program/shapes/CustomJ" extends "eco/runtime/Custom" access public|final|super source "eco-shapes"
// CHECK: jvm.class @"eco/program/shapes/CustomJDC" extends "eco/runtime/Custom"
// CHECK: jvm.class @"eco/program/shapes/RecordJ" extends "eco/runtime/Record"
// CHECK: jvm.class @"eco/program/shapes/RecordJDCO" extends "eco/runtime/Record"
// CHECK-NEXT: jvm.field @f0 : "J" access public|final
// CHECK-NEXT: jvm.field @f1 : "D" access public|final
// CHECK-NEXT: jvm.field @f2 : "I" access public|final
// CHECK-NEXT: jvm.field @f3 : "Ljava/lang/Object;" access public|final
// CHECK-NEXT: jvm.method @"<init>" "(JDILjava/lang/Object;)V" access public {
// CHECK: jvm.invokespecial_init %arg0() @"eco/runtime/Record"::@"<init>" "()V"
// CHECK: jvm.method @create "([Ljava/lang/Object;)Ljava/lang/Object;" access public|static {
// CHECK: jvm.method @arity "()I" access public {
// CHECK: jvm.method @kind "(I)I" access public {
// CHECK: jvm.method @get "(I)Ljava/lang/Object;" access public {
// CHECK: jvm.method @getLong "(I)J" access public {
// CHECK: jvm.invokespecial @"eco/runtime/Record"::@getLong(%arg0, %arg1) "(I)J"
// CHECK: jvm.method @getDouble "(I)D" access public {
// CHECK: jvm.method @getChar "(I)I" access public {
// CHECK: jvm.class @"eco/program/Main"
//
// REG-LABEL: jvm.method @"<clinit>" "()V" access static stack
// REG-NEXT: jvm.ldc_string "C:J"
// REG-NEXT: jvm.ldc_mh invokestatic @"eco/program/shapes/CustomJ"::@create "(I[Ljava/lang/Object;)Ljava/lang/Object;"
// REG-NEXT: jvm.invokestatic @"eco/runtime/Shapes"::@register
// REG-NEXT: jvm.ldc_string "C:JDC"
// REG: jvm.ldc_string "R:J"
// REG: jvm.ldc_string "R:JDCO"
// REG-NEXT: jvm.ldc_mh invokestatic @"eco/program/shapes/RecordJDCO"::@create "([Ljava/lang/Object;)Ljava/lang/Object;"
// REG-NEXT: jvm.invokestatic @"eco/runtime/Shapes"::@register
// REG: @"eco/runtime/TypeTable"::@register
//
// WIDE-LABEL: jvm.method @main "()Ljava/lang/Object;"
// WIDE: jvm.invokestatic @"eco/runtime/Rt"::@record
// WIDE: jvm.invokevirtual @"eco/runtime/Record"::@getLong
// WIDE: jvm.invokevirtual @"eco/runtime/Record"::@getDouble
// WIDE: jvm.invokevirtual @"eco/runtime/Record"::@getChar
// WIDE: jvm.invokevirtual @"eco/runtime/Record"::@get(
// WIDE: jvm.invokestatic @"eco/runtime/Rt"::@custom
// WIDE: jvm.invokevirtual @"eco/runtime/Custom"::@getLong
// WIDE: jvm.invokevirtual @"eco/runtime/Custom"::@getDouble
// WIDE: @"eco/program/shapes/RecordJDC"::@"<init>" "(JDI)V"
// WIDE-NEXT: jvm.checkcast
// WIDE-NEXT: jvm.iconst 0
// WIDE-NEXT: jvm.invokevirtual @"eco/runtime/Record"::@getLong
// WIDE-NOT: jvm.class @"eco/program/shapes/RecordJ123DCO"
// WIDE: jvm.class @"eco/program/shapes/RecordJDC"
// WIDE-NOT: jvm.class @"eco/program/shapes/Custom
