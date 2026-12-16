// jvm-peephole's kernel-twin rewrite (design_docs/jvm-backend/closures-and-calls.md §14.5), on hand-written
// SSA form with the table kernel-twins-fixture.tsv: an argument twin (the box goes); a result twin
// (the unbox goes); a call where several twins fit takes the one with the most changed positions;
// a box with a second use (kept for it); not selected: an unbox of another kind, an argument that is not a box, a
// table row whose owner is a class of the module; without the table nothing changes. The result
// stackifies and verifies.
//
// RUN: %eco-jvmc %s --kernel-twins %S/kernel-twins-fixture.tsv --emit=jvm-mlir -o - | %FileCheck %s
// RUN: %eco-jvmc %s --kernel-twins %S/kernel-twins-fixture.tsv --emit=jvm-stack-mlir -o %t/s.mlir
// RUN: %eco-jvmc %s --emit=jvm-mlir -o - | %FileCheck %s --check-prefix=NONE
// RUN: not %eco-jvmc %s --kernel-twins %S/kernel-twins.mlir --emit=jvm-mlir -o %t/bad.mlir
//
// Compiler-shaped input (test/jvm/lowering/kernel-twins.mlir, which runs both ways) with the real
// table (kernel-twins-v1.tsv, a copy of build/jvm/kernel-twins.tsv): every eligible call is a twin.
// RUN: %eco-jvmc %S/../lowering/kernel-twins.mlir --kernel-twins %S/kernel-twins-v1.tsv --emit=jvm-mlir -o - | %FileCheck %s --check-prefix=REAL
// REAL-LABEL: jvm.method @main
// REAL: @"eco/kernel/elm/String"::@foldl$OJO_J(
// REAL: @"eco/kernel/elm/String"::@foldl$ODO_D(
// REAL: @"eco/kernel/elm/String"::@foldl$OCO_C(
// REAL: @"eco/kernel/elm/String"::@foldr$OJO_J(
// REAL: @"eco/kernel/elm/String"::@foldr$ODO_D(
// REAL: @"eco/kernel/elm/String"::@foldr$OCO_C(
// REAL: @"eco/kernel/system/FNV"::@hash$J_J(
// REAL: @"eco/kernel/system/FNV"::@hash$D_J(
// REAL: @"eco/kernel/system/FNV"::@hash$C_J(
// A box with a second use stays for it; the call takes the twin, its result goes raw to Rt.dbg2J.
// REAL: @"eco/runtime/Rt"::@boxInt(
// REAL: @"eco/kernel/system/FNV"::@hash$J_J(
// REAL: @"eco/runtime/Rt"::@dbg2J(
// REAL: @"eco/runtime/Rt"::@dbgUntyped(
// REAL: @"eco/kernel/elm/JsArray"::@unsafeGet_Int$JO_D(
// REAL: @"eco/kernel/elm/JsArray"::@unsafeGet_Int$JO_D(
// REAL-NEXT: jvm.getstatic @"eco/program/P0"::@"$s{{[0-9]+}}" "Ljava/lang/Object;"
// REAL: @"eco/runtime/Rt"::@dbg2D(
// REAL: @"eco/kernel/elm/JsArray"::@foldl$ODO_D(
// REAL: @"eco/kernel/elm/JsArray"::@foldr$ODO_D(
//
// CHECK-LABEL: jvm.method @argTwin "(J)J"
// CHECK-NEXT: ^bb0(%arg0: i64):
// CHECK-NEXT: %0 = jvm.invokestatic @"eco/kernel/t/K"::@hash$J_J(%arg0) "(J)J" : (i64) -> i64
// CHECK-NEXT: jvm.return %0 : i64
//
// CHECK-LABEL: jvm.method @charArg "(I)J"
// CHECK: @"eco/kernel/t/K"::@hash$C_J(%arg0) "(I)J"
//
// CHECK-LABEL: jvm.method @resultTwin "(JLjava/lang/Object;)D"
// CHECK-NEXT: ^bb0(%arg0: i64, %arg1: !jvm.ref<"java/lang/Object">):
// CHECK-NEXT: %0 = jvm.invokestatic @"eco/kernel/t/K"::@get$JO_D(%arg0, %arg1) "(JLjava/lang/Object;)D" : (i64, !jvm.ref<"java/lang/Object">) -> f64
// CHECK-NEXT: jvm.return %0 : f64
//
// Both positions cancellable: both$JO_J (two changed) beats both$JO_O (one).
// CHECK-LABEL: jvm.method @bothWays "(JLjava/lang/Object;)J"
// CHECK-NEXT: ^bb0(
// CHECK-NEXT: %0 = jvm.invokestatic @"eco/kernel/t/K"::@both$JO_J(%arg0, %arg1) "(JLjava/lang/Object;)J"
// CHECK-NEXT: jvm.return %0 : i64
//
// The result is returned boxed: only the argument twin fits.
// CHECK-LABEL: jvm.method @argOnly "(JLjava/lang/Object;)Ljava/lang/Object;"
// CHECK: @"eco/kernel/t/K"::@both$JO_O(%arg0, %arg1)
//
// A box with a second use: the twin takes the raw value, the box stays for the other use (a box has
// no observable identity).
// CHECK-LABEL: jvm.method @sharedBox "(J)J"
// CHECK: @"eco/runtime/Rt"::@boxInt
// CHECK: @"eco/kernel/t/K"::@hash$J_J(%arg0)
//
// CHECK-LABEL: jvm.method @otherKind "(JLjava/lang/Object;)J"
// CHECK: @"eco/kernel/t/K"::@get(
// CHECK-NEXT: @"eco/runtime/Rt"::@unboxInt
//
// CHECK-LABEL: jvm.method @notABox "(Ljava/lang/Object;)J"
// CHECK: @"eco/kernel/t/K"::@hash(%arg0)
//
// A chain (Array.foldl: the inner fold's result is the outer fold's accumulator): both twins, the
// value raw between them.
// CHECK-LABEL: jvm.method @chain "(Ljava/lang/Object;JLjava/lang/Object;)J"
// CHECK-NEXT: ^bb0(
// CHECK-NEXT: %0 = jvm.invokestatic @"eco/kernel/t/K"::@fold$OJO_J(%arg0, %arg1, %arg2) "(Ljava/lang/Object;JLjava/lang/Object;)J"
// CHECK-NEXT: %1 = jvm.invokestatic @"eco/kernel/t/K"::@fold$OJO_J(%arg0, %0, %arg2) "(Ljava/lang/Object;JLjava/lang/Object;)J"
// CHECK-NEXT: jvm.return %1 : i64
//
// CHECK-LABEL: jvm.method @localOwner "(J)J"
// CHECK: @"t/Local"::@f(
//
// NONE-NOT: $J_J
// NONE-NOT: $JO_D
// NONE-LABEL: jvm.method @argTwin "(J)J"
// NONE: @"eco/kernel/t/K"::@hash(

module {
  jvm.class @"t/P" extends "java/lang/Object" access public|final|super {
    jvm.method @argTwin "(J)J" access public|static {
    ^bb0(%x: i64):
      %b = jvm.invokestatic @"eco/runtime/Rt"::@boxInt(%x) "(J)Ljava/lang/Object;" : (i64) -> !jvm.ref<"java/lang/Object">
      %h = jvm.invokestatic @"eco/kernel/t/K"::@hash(%b) "(Ljava/lang/Object;)J" : (!jvm.ref<"java/lang/Object">) -> i64
      jvm.return %h : i64
    }
    jvm.method @charArg "(I)J" access public|static {
    ^bb0(%c: i32):
      %b = jvm.invokestatic @"eco/runtime/Rt"::@boxChar(%c) "(I)Ljava/lang/Object;" : (i32) -> !jvm.ref<"java/lang/Object">
      %h = jvm.invokestatic @"eco/kernel/t/K"::@hash(%b) "(Ljava/lang/Object;)J" : (!jvm.ref<"java/lang/Object">) -> i64
      jvm.return %h : i64
    }
    jvm.method @resultTwin "(JLjava/lang/Object;)D" access public|static {
    ^bb0(%i: i64, %a: !jvm.ref<"java/lang/Object">):
      %g = jvm.invokestatic @"eco/kernel/t/K"::@get(%i, %a) "(JLjava/lang/Object;)Ljava/lang/Object;" : (i64, !jvm.ref<"java/lang/Object">) -> !jvm.ref<"java/lang/Object">
      %d = jvm.invokestatic @"eco/runtime/Rt"::@unboxFloat(%g) "(Ljava/lang/Object;)D" : (!jvm.ref<"java/lang/Object">) -> f64
      jvm.return %d : f64
    }
    jvm.method @bothWays "(JLjava/lang/Object;)J" access public|static {
    ^bb0(%x: i64, %a: !jvm.ref<"java/lang/Object">):
      %b = jvm.invokestatic @"eco/runtime/Rt"::@boxInt(%x) "(J)Ljava/lang/Object;" : (i64) -> !jvm.ref<"java/lang/Object">
      %r = jvm.invokestatic @"eco/kernel/t/K"::@both(%b, %a) "(Ljava/lang/Object;Ljava/lang/Object;)Ljava/lang/Object;" : (!jvm.ref<"java/lang/Object">, !jvm.ref<"java/lang/Object">) -> !jvm.ref<"java/lang/Object">
      %u = jvm.invokestatic @"eco/runtime/Closure"::@resultJ(%r) "(Ljava/lang/Object;)J" : (!jvm.ref<"java/lang/Object">) -> i64
      jvm.return %u : i64
    }
    jvm.method @argOnly "(JLjava/lang/Object;)Ljava/lang/Object;" access public|static {
    ^bb0(%x: i64, %a: !jvm.ref<"java/lang/Object">):
      %b = jvm.invokestatic @"eco/runtime/Rt"::@boxInt(%x) "(J)Ljava/lang/Object;" : (i64) -> !jvm.ref<"java/lang/Object">
      %r = jvm.invokestatic @"eco/kernel/t/K"::@both(%b, %a) "(Ljava/lang/Object;Ljava/lang/Object;)Ljava/lang/Object;" : (!jvm.ref<"java/lang/Object">, !jvm.ref<"java/lang/Object">) -> !jvm.ref<"java/lang/Object">
      jvm.return %r : !jvm.ref<"java/lang/Object">
    }
    jvm.method @sharedBox "(J)J" access public|static {
    ^bb0(%x: i64):
      %b = jvm.invokestatic @"eco/runtime/Rt"::@boxInt(%x) "(J)Ljava/lang/Object;" : (i64) -> !jvm.ref<"java/lang/Object">
      %h = jvm.invokestatic @"eco/kernel/t/K"::@hash(%b) "(Ljava/lang/Object;)J" : (!jvm.ref<"java/lang/Object">) -> i64
      jvm.invokestatic @"t/Fx"::@keep(%b) "(Ljava/lang/Object;)V" : (!jvm.ref<"java/lang/Object">) -> ()
      jvm.return %h : i64
    }
    jvm.method @otherKind "(JLjava/lang/Object;)J" access public|static {
    ^bb0(%i: i64, %a: !jvm.ref<"java/lang/Object">):
      %g = jvm.invokestatic @"eco/kernel/t/K"::@get(%i, %a) "(JLjava/lang/Object;)Ljava/lang/Object;" : (i64, !jvm.ref<"java/lang/Object">) -> !jvm.ref<"java/lang/Object">
      %d = jvm.invokestatic @"eco/runtime/Rt"::@unboxInt(%g) "(Ljava/lang/Object;)J" : (!jvm.ref<"java/lang/Object">) -> i64
      jvm.return %d : i64
    }
    jvm.method @notABox "(Ljava/lang/Object;)J" access public|static {
    ^bb0(%a: !jvm.ref<"java/lang/Object">):
      %h = jvm.invokestatic @"eco/kernel/t/K"::@hash(%a) "(Ljava/lang/Object;)J" : (!jvm.ref<"java/lang/Object">) -> i64
      jvm.return %h : i64
    }
    jvm.method @chain "(Ljava/lang/Object;JLjava/lang/Object;)J" access public|static {
    ^bb0(%f: !jvm.ref<"java/lang/Object">, %x: i64, %a: !jvm.ref<"java/lang/Object">):
      %b = jvm.invokestatic @"eco/runtime/Rt"::@boxInt(%x) "(J)Ljava/lang/Object;" : (i64) -> !jvm.ref<"java/lang/Object">
      %r1 = jvm.invokestatic @"eco/kernel/t/K"::@fold(%f, %b, %a) "(Ljava/lang/Object;Ljava/lang/Object;Ljava/lang/Object;)Ljava/lang/Object;" : (!jvm.ref<"java/lang/Object">, !jvm.ref<"java/lang/Object">, !jvm.ref<"java/lang/Object">) -> !jvm.ref<"java/lang/Object">
      %r2 = jvm.invokestatic @"eco/kernel/t/K"::@fold(%f, %r1, %a) "(Ljava/lang/Object;Ljava/lang/Object;Ljava/lang/Object;)Ljava/lang/Object;" : (!jvm.ref<"java/lang/Object">, !jvm.ref<"java/lang/Object">, !jvm.ref<"java/lang/Object">) -> !jvm.ref<"java/lang/Object">
      %u = jvm.invokestatic @"eco/runtime/Rt"::@unboxInt(%r2) "(Ljava/lang/Object;)J" : (!jvm.ref<"java/lang/Object">) -> i64
      jvm.return %u : i64
    }
    jvm.method @localOwner "(J)J" access public|static {
    ^bb0(%x: i64):
      %b = jvm.invokestatic @"eco/runtime/Rt"::@boxInt(%x) "(J)Ljava/lang/Object;" : (i64) -> !jvm.ref<"java/lang/Object">
      %h = jvm.invokestatic @"t/Local"::@f(%b) "(Ljava/lang/Object;)J" : (!jvm.ref<"java/lang/Object">) -> i64
      jvm.return %h : i64
    }
  }
  jvm.class @"t/Local" extends "java/lang/Object" access public|final|super {
    jvm.method @f "(Ljava/lang/Object;)J" access public|static {
    ^bb0(%a: !jvm.ref<"java/lang/Object">):
      %u = jvm.invokestatic @"eco/runtime/Rt"::@unboxInt(%a) "(Ljava/lang/Object;)J" : (!jvm.ref<"java/lang/Object">) -> i64
      jvm.return %u : i64
    }
  }
}
