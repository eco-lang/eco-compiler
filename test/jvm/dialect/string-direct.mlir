// String callback templates with a named `callee` expanded at the call site (EcoToJvmString.cpp; JVM
// phase 5 H12), over test/jvm/lowering/strings-direct.mlir: the String operand is flattened once
// (StringLoops.flat), the loop reads each Char with EStr.codePointAt (foldr: codePointBefore) and
// calls the callee with jvm.invokestatic, the Char as an int (no Closure application, no kernel call);
// map and filter append to an EStrBuilder; is_sub_char reads one Char (StringLoops.subCharAt /
// subCharNext). Over strings.mlir (no callees) each op is one kernel call.
//
// RUN: %eco-jvmc %S/../lowering/strings-direct.mlir --emit=jvm-mlir -o - | %FileCheck %s
// RUN: %eco-jvmc %S/../lowering/strings.mlir --emit=jvm-mlir -o - | %FileCheck %s --check-prefix=FALLBACK
//
// CHECK-NOT: @"eco/kernel/elm/String"::@fold
// CHECK-NOT: @"eco/kernel/elm/Parser"::@isSubChar
// CHECK-NOT: @"eco/runtime/Closure"::@call
// CHECK-LABEL: jvm.method @main
// CHECK: @"eco/runtime/StringLoops"::@flat({{.*}}) "(Ljava/lang/Object;)Leco/runtime/EStr;"
// CHECK: @"eco/runtime/StringLoops"::@length(
// CHECK: jvm.invokevirtual @"eco/runtime/EStr"::@codePointAt({{.*}}) "(I)I"
// CHECK: jvm.invokestatic @"eco/program/P0"::@logsum({{.*}}) "(IJ)J" : (i32, i64) -> i64
// CHECK: jvm.invokevirtual @"eco/runtime/EStr"::@codePointBefore({{.*}}) "(I)I"
// CHECK: jvm.invokestatic @"eco/program/P0"::@addk$cap({{.*}}) "(JIJ)J"
// CHECK: jvm.invokestatic @"eco/program/P0"::@big({{.*}}) "(I)Ljava/lang/Object;"
// CHECK: @"eco/runtime/EStrBuilder"::@"<init>"
// CHECK: jvm.invokestatic @"eco/program/P0"::@succ({{.*}}) "(I)I"
// CHECK: @"eco/runtime/StringLoops"::@append(
// CHECK: @"eco/runtime/EStrBuilder"::@build
// CHECK: @"eco/runtime/StringLoops"::@subCharAt(
// CHECK: jvm.invokestatic @"eco/program/P0"::@emojiOrNl(
// CHECK: @"eco/runtime/StringLoops"::@subCharNext(
//
// FALLBACK-LABEL: jvm.method @main
// FALLBACK: @"eco/kernel/elm/String"::@foldl$OJO_J({{.*}}) "(Ljava/lang/Object;JLjava/lang/Object;)J"
// FALLBACK: @"eco/kernel/elm/String"::@foldr$OJO_J(
// FALLBACK: @"eco/kernel/elm/String"::@any({{.*}}) "(Ljava/lang/Object;Ljava/lang/Object;)Ljava/lang/Object;"
// FALLBACK: @"eco/kernel/elm/String"::@all(
// FALLBACK: @"eco/kernel/elm/String"::@map(
// FALLBACK: @"eco/kernel/elm/String"::@filter(
// FALLBACK: @"eco/kernel/elm/Parser"::@isSubChar({{.*}}) "(Ljava/lang/Object;JLjava/lang/Object;)J"
// FALLBACK-NOT: StringLoops
