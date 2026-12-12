// The eco -> jvm conversion of straight-line op groups (test/jvm/lowering): arithmetic, boxing and
// unboxing at the seams (D4), record construction and projection, calls, closures and their
// generic entries. Each eco value is one jvm SSA value; nothing goes through a local. (Heap objects
// follow design_docs/jvm-backend/shapes.md since sub-plan 08; test/jvm/dialect/shapes.mlir has the
// typed sites in detail.)
//
// RUN: %eco-jvmc %S/../lowering/scalar.mlir --emit=jvm-mlir -o - | %FileCheck %s --check-prefix=SCALAR
// RUN: %eco-jvmc %S/../lowering/heap.mlir --emit=jvm-mlir -o - | %FileCheck %s --check-prefix=HEAP
// RUN: %eco-jvmc %S/../lowering/closures.mlir --emit=jvm-mlir -o - | %FileCheck %s --check-prefix=CLO
//
// SCALAR-NOT: jvm.store
// SCALAR-LABEL: jvm.method @scalar_main
// SCALAR: jvm.ladd
// SCALAR: jvm.invokestatic @"eco/runtime/Rt"::@boxInt
//
// A record of an Int and a Float: an instance of its layout's class, built from the primitives
// (no boxing); heap.mlir's projections have no `layout`, so they read through the base accessor of
// their result type, marked jvm.sink. A list of Ints is ConsJ cells, read with getfield head J.
// HEAP-NOT: jvm.store
// HEAP-LABEL: jvm.method @heap_main
// HEAP: jvm.invokespecial_init %{{[0-9]+}}(%{{[0-9]+}}, %{{[0-9]+}}) @"eco/program/shapes/RecordJD"::@"<init>" "(JD)V"
// HEAP: jvm.checkcast {{.*}} {jvm.sink} : !jvm.ref<"eco/program/shapes/RecordJD"> -> !jvm.ref<"eco/runtime/Record">
// HEAP: jvm.invokevirtual @"eco/runtime/Record"::@getDouble({{.*}} {jvm.sink}
// HEAP: jvm.getfield {{.*}}, @"eco/runtime/shape/ConsJ"::@head "J" {jvm.sink}
//
// A function, its generic entry (unbox each slot, call, box) and the shared capture-free closure.
// CLO-NOT: jvm.store
// CLO-LABEL: jvm.method @add "(JJ)J"
// CLO-NEXT: ^bb0(%arg0: i64, %arg1: i64):
// CLO-NEXT: %0 = jvm.ladd %arg0, %arg1
// CLO-NEXT: jvm.return %0 : i64
// CLO-LABEL: jvm.method @"add~entry" "([Ljava/lang/Object;)Ljava/lang/Object;"
// CLO: jvm.aaload %arg0[
// CLO: jvm.invokestatic @"eco/runtime/Rt"::@unboxInt
// CLO: jvm.invokestatic @"eco/program/P0"::@add(
// CLO: jvm.invokestatic @"eco/runtime/Rt"::@boxInt
// CLO-LABEL: jvm.method @"add~clo" "()Ljava/lang/Object;"
// CLO: jvm.ifnonnull
// CLO: jvm.ldc_mh invokestatic @"eco/program/P0"::@"add~entry"
// CLO: jvm.invokestatic @"eco/runtime/Closure"::@create(
