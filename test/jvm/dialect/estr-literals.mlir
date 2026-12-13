// EStr literal emission (JVM phase 5 H6; EcoToJvmHeap.cpp emitClassLiterals), over
// test/jvm/lowering/string-literals.mlir: one private static final field $s<k> per distinct non-empty
// literal text of the class in first-use order ("ab", used by two functions, is one field), set in
// <clinit> by ldc + EStrs.lit + putstatic; a use is a getstatic of the field (marked jvm.remat); ""
// is Empty.INSTANCE; the case-on-String patterns read the same fields. With --literal-split-bytes the
// initialiser moves into $lits<j> helpers that <clinit> calls in order, and the fields are not final
// (putstatic of a final field outside <clinit> does not verify). This is the only literal emission
// (H8 step 4 removed the ldc of java.lang.String at each use).
//
// RUN: %eco-jvmc %S/../lowering/string-literals.mlir --emit=jvm-mlir -o - | %FileCheck %s
// RUN: %eco-jvmc %S/../lowering/string-literals.mlir --literal-split-bytes=20 --emit=jvm-mlir -o - | %FileCheck %s --check-prefix=SPLIT
//
// CHECK-LABEL: jvm.class @"eco/program/P0"
// CHECK: jvm.method @classify
// CHECK: jvm.getstatic @"eco/runtime/Empty"::@INSTANCE
// CHECK: jvm.getstatic @"eco/program/P0"::@"$s0" "Ljava/lang/Object;"
// CHECK: jvm.method @again
// CHECK: jvm.getstatic @"eco/program/P0"::@"$s0" "Ljava/lang/Object;" {jvm.remat}
// CHECK: jvm.method @main
// CHECK: jvm.getstatic @"eco/program/P0"::@"$s0" "Ljava/lang/Object;" {jvm.remat}
// CHECK: jvm.field @"$s0" : "Ljava/lang/Object;" access private|static|final
// CHECK: jvm.field @"$s5" : "Ljava/lang/Object;" access private|static|final
// CHECK-NOT: jvm.field @"$s6"
// CHECK: jvm.method @"<clinit>" "()V" access static
// CHECK: jvm.ldc_string "ab"
// CHECK-NEXT: jvm.invokestatic @"eco/runtime/EStrs"::@lit({{.*}}) "(Ljava/lang/String;)Ljava/lang/Object;"
// CHECK-NEXT: jvm.putstatic {{.*}} @"eco/program/P0"::@"$s0" "Ljava/lang/Object;"
// CHECK: @"java/lang/String"::@concat
//
// SPLIT: jvm.field @"$s0" : "Ljava/lang/Object;" access private|static{{$}}
// SPLIT: jvm.method @"$lits0" "()V" access private|static|synthetic
// SPLIT: jvm.method @"$lits1" "()V" access private|static|synthetic
// SPLIT: jvm.method @"<clinit>" "()V" access static
// SPLIT-NEXT: jvm.invokestatic @"eco/program/P0"::@"$lits0"() "()V"
// SPLIT-NEXT: jvm.invokestatic @"eco/program/P0"::@"$lits1"() "()V"
