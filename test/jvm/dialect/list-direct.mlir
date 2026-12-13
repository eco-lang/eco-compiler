// List templates with a named `callee` expanded inline with direct, typed calls (EcoToJvmList.cpp
// lowerListDirect; plans/jvm-phase3-08-shape-lowering.md): over test/jvm/lowering/lists-direct.mlir (Int
// lists), each of map, indexed_map, filter, filter_map, foldl, foldr, any, all, map2 and map3 reads
// the heads with getfield ConsJ.head J, calls the callee with jvm.invokestatic (no Closure.apply, no
// argument array, the element not boxed), and builds an Int result with ListBuilder.addJ/buildJ. foldr
// collects the heads and calls the callee from the last (ListBuilder.size/getJ). The callback closures
// they no longer read are not built; sort_with keeps ListOps.sortWith (the native merge sort's
// comparator sequence) and its closure. CHECK-NOT means absent from the whole output.
//
// RUN: %eco-jvmc %S/../lowering/lists-direct.mlir --emit=jvm-mlir -o - | %FileCheck %s
//
// CHECK-NOT: @"eco/runtime/Closure"::@apply
// CHECK-NOT: @"eco/runtime/ListOps"::@map
// CHECK-NOT: @"eco/runtime/ListOps"::@filter
// CHECK-NOT: @"eco/runtime/ListOps"::@fold
// CHECK-NOT: @"eco/runtime/ListOps"::@any
// CHECK-NOT: @"eco/runtime/ListOps"::@all
// CHECK-NOT: @"eco/runtime/ListOps"::@add
// CHECK-NOT: jvm.getstatic @"eco/program/fn/logm"::@INSTANCE
// CHECK-NOT: jvm.getstatic @"eco/program/fn/step"::@INSTANCE
// CHECK-LABEL: jvm.method @lists_main
// map
// CHECK: @"eco/runtime/ListBuilder"::@"<init>"
// CHECK: jvm.getfield %{{[0-9]+}}, @"eco/runtime/shape/ConsJ"::@head "J"
// CHECK-NEXT: jvm.invokestatic @"eco/program/P0"::@logm(%{{[0-9]+}}) "(J)J" : (i64) -> i64
// CHECK-NEXT: jvm.invokevirtual @"eco/runtime/ListBuilder"::@addJ
// CHECK: jvm.invokevirtual @"eco/runtime/ListBuilder"::@buildJ
// indexed_map: the index is a long; result_kind 0 here, so the Int result is boxed into the builder
// CHECK: jvm.invokestatic @"eco/program/P0"::@pairIdx(%{{[0-9]+}}, %{{[0-9]+}}) "(JJ)J"
// CHECK: jvm.invokevirtual @"eco/runtime/ListBuilder"::@buildO
// filter: the kept element is the head read once
// CHECK: jvm.invokestatic @"eco/program/P0"::@isEven(%{{[0-9]+}}) "(J)Ljava/lang/Object;"
// CHECK-NEXT: jvm.invokestatic @"eco/runtime/Rt"::@unboxBool
// CHECK: jvm.invokevirtual @"eco/runtime/ListBuilder"::@addJ
// filter_map
// CHECK: jvm.invokestatic @"eco/program/P0"::@half(%{{[0-9]+}}) "(J)Ljava/lang/Object;"
// CHECK: jvm.invokevirtual @"eco/runtime/ListBuilder"::@addJ
// foldl: the accumulator is a long block argument
// CHECK: jvm.invokestatic @"eco/program/P0"::@step(%{{[0-9]+}}, %{{[0-9]+}}) "(JJ)J"
// foldr
// CHECK: jvm.invokevirtual @"eco/runtime/ListBuilder"::@size
// CHECK: jvm.invokevirtual @"eco/runtime/ListBuilder"::@getJ
// CHECK-NEXT: jvm.invokestatic @"eco/program/P0"::@step(%{{[0-9]+}}, %{{[0-9]+}}) "(JJ)J"
// any, all
// CHECK: jvm.invokestatic @"eco/program/P0"::@isEven
// CHECK: jvm.invokestatic @"eco/program/P0"::@isEven
// map2, map3: one head per list
// CHECK: jvm.invokestatic @"eco/program/P0"::@add2(%{{[0-9]+}}, %{{[0-9]+}}) "(JJ)J"
// CHECK: jvm.invokestatic @"eco/program/P0"::@sum3(%{{[0-9]+}}, %{{[0-9]+}}, %{{[0-9]+}}) "(JJJ)J"
// sort_with stays on ListOps
// CHECK: jvm.getstatic @"eco/program/fn/cmpLog"::@INSTANCE
// CHECK: jvm.invokestatic @"eco/runtime/ListOps"::@sortWith
// a map with a captured Int: the capture is passed first, as a long
// CHECK: jvm.invokestatic @"eco/program/P0"::@addk$cap(%{{[0-9]+}}, %{{[0-9]+}}) "(JJ)J"
