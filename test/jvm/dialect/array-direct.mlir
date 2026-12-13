// Array templates with a named `callee` expanded at the call site (EcoToJvmArray.cpp; JVM phase 5 H11):
// over test/jvm/lowering/arrays-direct.mlir, each eco.array.* op reads its array through
// JsArrays.longsOf/doublesOf/charsOf/objectsOf in the element class, loads elements with the typed
// array load, calls the callee with jvm.invokestatic (no Closure application, no JsArray kernel, the
// element not boxed) and stores a map's results into a new typed array adopted by JsArrays.ofLongs/...;
// the callback closures are not built. Over arrays.mlir (no callees) each op is one kernel call: the
// typed twin by the fold accumulator's kind, the kernel variant by the result kind. CHECK-NOT means
// absent from the whole output.
//
// RUN: %eco-jvmc %S/../lowering/arrays-direct.mlir --emit=jvm-mlir -o - | %FileCheck %s
// RUN: %eco-jvmc %S/../lowering/arrays.mlir --emit=jvm-mlir -o - | %FileCheck %s --check-prefix=FALLBACK
//
// CHECK-NOT: @"eco/kernel/elm/JsArray"
// CHECK-NOT: @"eco/runtime/Closure"::@call
// CHECK-NOT: jvm.getstatic @"eco/program/fn/init3"::@INSTANCE
// CHECK-LABEL: jvm.method @main
// initialize: the size through JsArrays.templateSize, a long[] filled from the callee
// CHECK: @"eco/runtime/JsArrays"::@templateSize({{.*}}) "(J)I"
// CHECK-NEXT: jvm.newarray {{.*}} : !jvm.array<i64>
// CHECK: jvm.invokestatic @"eco/program/P0"::@init3({{.*}}) "(J)J" : (i64) -> i64
// CHECK: @"eco/runtime/JsArrays"::@ofLongs({{.*}}) "([J)Ljava/lang/Object;"
// map: the Int view, laload, the callee, a long[] result
// CHECK: @"eco/runtime/JsArrays"::@longsOf({{.*}}) "(Ljava/lang/Object;)[J"
// CHECK: jvm.laload
// CHECK-NEXT: jvm.invokestatic @"eco/program/P0"::@sq({{.*}}) "(J)J" : (i64) -> i64
// foldl and foldr: the accumulator a long, the element first
// CHECK: jvm.invokestatic @"eco/program/P0"::@digit({{.*}}) "(JJ)J" : (i64, i64) -> i64
// a Float result and fold
// CHECK: @"eco/runtime/JsArrays"::@ofDoubles({{.*}}) "([D)Ljava/lang/Object;"
// CHECK: @"eco/runtime/JsArrays"::@doublesOf({{.*}}) "(Ljava/lang/Object;)[D"
// CHECK: jvm.daload
// CHECK-NEXT: jvm.invokestatic @"eco/program/P0"::@addF({{.*}}) "(DD)D" : (f64, f64) -> f64
// indexed_map: offset + i as a long, then the element
// CHECK: jvm.invokestatic @"eco/program/P0"::@pairIdx({{.*}}) "(JJ)J"
// Chars: an int[] built and read
// CHECK: jvm.newarray {{.*}} : !jvm.array<i32>
// CHECK: @"eco/runtime/JsArrays"::@charsOf({{.*}}) "(Ljava/lang/Object;)[I"
// CHECK: jvm.iaload
// CHECK-NEXT: jvm.invokestatic @"eco/program/P0"::@sumC({{.*}}) "(IJ)J" : (i32, i64) -> i64
// a boxed result: an Object[] adopted by ofObjects, read by objectsOf with aaload
// CHECK: @"eco/runtime/JsArrays"::@ofObjects({{.*}}) "([Ljava/lang/Object;)Ljava/lang/Object;"
// CHECK: @"eco/runtime/JsArrays"::@objectsOf({{.*}}) "(Ljava/lang/Object;)[Ljava/lang/Object;"
// CHECK: jvm.aaload
// CHECK-NEXT: jvm.invokestatic @"eco/program/P0"::@headSum({{.*}}) "(Ljava/lang/Object;J)J"
//
// FALLBACK-LABEL: jvm.method @main
// FALLBACK: @"eco/kernel/elm/JsArray"::@initialize_Int_Int({{.*}}) "(JJLjava/lang/Object;)Ljava/lang/Object;"
// FALLBACK: @"eco/kernel/elm/JsArray"::@map_Int({{.*}}) "(Ljava/lang/Object;Ljava/lang/Object;)Ljava/lang/Object;"
// FALLBACK: @"eco/kernel/elm/JsArray"::@foldl$OJO_J({{.*}}) "(Ljava/lang/Object;JLjava/lang/Object;)J"
// FALLBACK: @"eco/kernel/elm/JsArray"::@foldr$OJO_J({{.*}}) "(Ljava/lang/Object;JLjava/lang/Object;)J"
// FALLBACK: @"eco/kernel/elm/JsArray"::@map_Float(
// FALLBACK: @"eco/kernel/elm/JsArray"::@foldr$ODO_D({{.*}}) "(Ljava/lang/Object;DLjava/lang/Object;)D"
// FALLBACK: @"eco/kernel/elm/JsArray"::@indexedMap_Int_Int({{.*}}) "(Ljava/lang/Object;JLjava/lang/Object;)Ljava/lang/Object;"
// FALLBACK: @"eco/kernel/elm/JsArray"::@initialize_Int_Char(
// FALLBACK: @"eco/kernel/elm/JsArray"::@foldr({{.*}}) "(Ljava/lang/Object;Ljava/lang/Object;Ljava/lang/Object;)Ljava/lang/Object;"
// FALLBACK: @"eco/kernel/elm/JsArray"::@map({{.*}}) "(Ljava/lang/Object;Ljava/lang/Object;)Ljava/lang/Object;"
// FALLBACK-NOT: @"eco/runtime/JsArrays"::@longsOf
