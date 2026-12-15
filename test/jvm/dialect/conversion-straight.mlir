// The eco -> jvm conversion of straight-line op groups (test/jvm/lowering): arithmetic, boxing and
// unboxing at the seams (D4), record construction and projection, calls, closures and their
// generic entries. Each eco value is one jvm SSA value; nothing goes through a local. (Heap objects
// follow design_docs/jvm-backend/values-and-shapes.md §2 since sub-plan 08; test/jvm/dialect/shapes.mlir has the
// typed sites in detail.)
//
// RUN: %eco-jvmc %S/../lowering/scalar.mlir --emit=jvm-mlir -o - | %FileCheck %s --check-prefix=SCALAR
// RUN: %eco-jvmc %S/../lowering/heap.mlir --emit=jvm-mlir -o - | %FileCheck %s --check-prefix=HEAP
// RUN: %eco-jvmc %S/../lowering/closures.mlir --emit=jvm-mlir -o - | %FileCheck %s --check-prefix=CLO
//
// SCALAR-NOT: jvm.store
// SCALAR-LABEL: jvm.method @scalar_main
// SCALAR: jvm.ladd
// Debug.log of an Int: Rt.dbg2J, the value raw (no box).
// SCALAR-NOT: @"eco/runtime/Rt"::@boxInt
// SCALAR: jvm.invokestatic @"eco/runtime/Rt"::@dbg2J({{.*}}) "(JJLjava/lang/Object;J)V"
//
// A record of an Int and a Float: an instance of its layout's class, built from the primitives
// (no boxing); heap.mlir's projections have no `layout`, so they read through the base accessor of
// their result type, marked jvm.sink. A list of Ints is ConsJ cells, read with getfield head J.
// HEAP-NOT: jvm.store
// HEAP-LABEL: jvm.method @heap_main
// HEAP: jvm.invokespecial_init %{{[0-9]+}}(%{{[0-9]+}}, %{{[0-9]+}}) @"eco/runtime/shape/RecordJD"::@"<init>" "(JD)V"
// HEAP: jvm.checkcast {{.*}} {jvm.sink} : !jvm.ref<"eco/runtime/shape/RecordJD"> -> !jvm.ref<"eco/runtime/Record">
// HEAP: jvm.invokevirtual @"eco/runtime/Record"::@getDouble({{.*}} {jvm.sink}
// HEAP: jvm.getfield {{.*}}, @"eco/runtime/shape/ConsJ"::@head "J" {jvm.sink}
//
// Closures (design_docs/jvm-backend/closures-and-calls.md): a capture-free closure is its class's shared
// INSTANCE; a saturating application of a closure created in the same function is a direct call
// (no closure read, no box); a typed partial application with a primitive builds the typed PAP class
// add~p1, which a later generic Int site calls through the runtime's typed entry call_J_J; the class
// of a target forwards call<m> (unbox, call, box) and call_<sig> (raw) to the target.
// CLO-NOT: jvm.store
// CLO-NOT: @"eco/runtime/Closure"::@apply
// CLO-NOT: ~entry
// CLO-LABEL: jvm.method @add "(JJ)J"
// CLO-NEXT: ^bb0(%arg0: i64, %arg1: i64):
// CLO-NEXT: %0 = jvm.ladd %arg0, %arg1
// CLO-NEXT: jvm.return %0 : i64
// CLO-LABEL: jvm.method @closures_main
// CLO: jvm.getstatic @"eco/program/fn/add"::@INSTANCE "Leco/program/fn/add;"
// CLO-NEXT: jvm.lconst 40
// CLO-NEXT: jvm.lconst 2
// CLO-NEXT: jvm.invokestatic @"eco/program/P0"::@add(
// CLO: jvm.new : !jvm.uninit<"eco/program/fn/add~p1">
// CLO-NEXT: jvm.invokespecial_init %{{[0-9]+}}(%{{[0-9]+}}) @"eco/program/fn/add~p1"::@"<init>" "(J)V"
// CLO: jvm.invokevirtual @"eco/runtime/Closure"::@call_J_J(
// Debug.log of a Float and of a Char result: Rt.dbg2D / Rt.dbg2C, the value raw.
// CLO: jvm.invokestatic @"eco/runtime/Rt"::@dbg2D({{.*}}) "(DJLjava/lang/Object;J)V"
// CLO: jvm.invokestatic @"eco/runtime/Rt"::@dbg2C({{.*}}) "(IJLjava/lang/Object;J)V"
// CLO-LABEL: jvm.class @"eco/program/Fn" extends "eco/runtime/Closure" access public|super|abstract
// CLO-LABEL: jvm.class @"eco/program/fn/add" extends "eco/program/Fn"
// CLO: jvm.field @INSTANCE : "Leco/program/fn/add;" access public|static|final
// CLO: jvm.method @call2 "(Ljava/lang/Object;Ljava/lang/Object;)Ljava/lang/Object;" access public
// CLO: jvm.invokestatic @"eco/runtime/Rt"::@unboxInt
// CLO: jvm.invokestatic @"eco/program/P0"::@add(
// CLO: jvm.invokestatic @"eco/runtime/Rt"::@boxInt
// CLO: jvm.method @call_JJ_J "(JJ)J" access public
// CLO-NEXT: ^bb0(%arg0: !jvm.ref<"eco/program/fn/add">, %arg1: i64, %arg2: i64):
// CLO-NEXT: jvm.invokestatic @"eco/program/P0"::@add(%arg1, %arg2) "(JJ)J"
// CLO-LABEL: jvm.class @"eco/program/fn/add~p1" extends "eco/program/Fn"
// CLO: jvm.field @c0 : "J" access public|final
// CLO: jvm.method @call_J_J "(J)J" access public
// CLO: jvm.method @heldValue "(I)Ljava/lang/Object;"
