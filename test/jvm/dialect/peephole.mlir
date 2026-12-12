// jvm-peephole on hand-written SSA form: Rt.unbox*(Rt.box*(x)) is x (the box goes when nothing
// else uses it); a box that is still used elsewhere stays; a mismatched pair (unboxInt of
// boxFloat) stays; a checkcast to the operand's own type or to Object is its operand; a checkcast
// to a narrower type stays (it can throw); dead pure ops go, and so do the ops that only fed them;
// a call that is not a box (it may have effects) stays though its result is unused. A stack-form
// method is left alone. The result stackifies.
//
// RUN: %tool %s --peephole | %FileCheck %s
// RUN: %tool %s --peephole --stackify -o %t/s.mlir
//
// CHECK-LABEL: jvm.method @cancel "(J)J"
// CHECK-NEXT: ^bb0(%arg0: i64):
// CHECK-NEXT: jvm.return %arg0 : i64
//
// CHECK-LABEL: jvm.method @shared "(J)Ljava/lang/Object;"
// CHECK-NEXT: ^bb0(%arg0: i64):
// CHECK-NEXT: %0 = jvm.invokestatic @"eco/runtime/Rt"::@boxInt(%arg0)
// CHECK-NEXT: %1 = jvm.lmul %arg0, %arg0
//
// CHECK-LABEL: jvm.method @mismatch "(D)J"
// CHECK: @boxFloat
// CHECK-NEXT: @unboxInt
//
// (CHECK-NOT here means absent from the whole output.)
// CHECK-NOT: jvm.checkcast {{.*}} -> !jvm.ref<"java/lang/Object">
// CHECK-NOT: jvm.imul
// CHECK-LABEL: jvm.method @casts "(Ljava/lang/String;Ljava/lang/Object;)Ljava/lang/String;"
// CHECK-NEXT: ^bb0(
// CHECK-NEXT: %0 = jvm.checkcast %arg1 : !jvm.ref<"java/lang/Object"> -> !jvm.ref<"java/lang/String">
// CHECK-NEXT: jvm.invokestatic @"t/Fx"::@use2(%arg0, %0)
// CHECK-NEXT: jvm.return %arg0
//
// CHECK-LABEL: jvm.method @dead "(II)V"
// CHECK-NEXT: ^bb0(
// CHECK-NEXT: jvm.invokestatic @"t/Fx"::@effect
// CHECK-NEXT: jvm.return
//
// CHECK-LABEL: jvm.method @stack "(I)V"
// CHECK: jvm.iadd
// CHECK: jvm.pop

module {
  jvm.class @"t/P" extends "java/lang/Object" access public|final|super {
    jvm.method @cancel "(J)J" access public|static {
    ^bb0(%x: i64):
      %b = jvm.invokestatic @"eco/runtime/Rt"::@boxInt(%x) "(J)Ljava/lang/Object;" : (i64) -> !jvm.ref<"java/lang/Object">
      %u = jvm.invokestatic @"eco/runtime/Rt"::@unboxInt(%b) "(Ljava/lang/Object;)J" : (!jvm.ref<"java/lang/Object">) -> i64
      jvm.return %u : i64
    }
    jvm.method @shared "(J)Ljava/lang/Object;" access public|static {
    ^bb0(%x: i64):
      %b = jvm.invokestatic @"eco/runtime/Rt"::@boxInt(%x) "(J)Ljava/lang/Object;" : (i64) -> !jvm.ref<"java/lang/Object">
      %u = jvm.invokestatic @"eco/runtime/Rt"::@unboxInt(%b) "(Ljava/lang/Object;)J" : (!jvm.ref<"java/lang/Object">) -> i64
      %sq = jvm.lmul %u, %u
      jvm.invokestatic @"t/Fx"::@keep(%sq) "(J)V" : (i64) -> ()
      jvm.return %b : !jvm.ref<"java/lang/Object">
    }
    jvm.method @mismatch "(D)J" access public|static {
    ^bb0(%d: f64):
      %b = jvm.invokestatic @"eco/runtime/Rt"::@boxFloat(%d) "(D)Ljava/lang/Object;" : (f64) -> !jvm.ref<"java/lang/Object">
      %u = jvm.invokestatic @"eco/runtime/Rt"::@unboxInt(%b) "(Ljava/lang/Object;)J" : (!jvm.ref<"java/lang/Object">) -> i64
      jvm.return %u : i64
    }
    jvm.method @casts "(Ljava/lang/String;Ljava/lang/Object;)Ljava/lang/String;" access public|static {
    ^bb0(%s: !jvm.ref<"java/lang/String">, %o: !jvm.ref<"java/lang/Object">):
      %same = jvm.checkcast %s : !jvm.ref<"java/lang/String"> -> !jvm.ref<"java/lang/String">
      %up = jvm.checkcast %same : !jvm.ref<"java/lang/String"> -> !jvm.ref<"java/lang/Object">
      %down = jvm.checkcast %o : !jvm.ref<"java/lang/Object"> -> !jvm.ref<"java/lang/String">
      jvm.invokestatic @"t/Fx"::@use2(%up, %down) "(Ljava/lang/Object;Ljava/lang/String;)V"
          : (!jvm.ref<"java/lang/Object">, !jvm.ref<"java/lang/String">) -> ()
      jvm.return %same : !jvm.ref<"java/lang/String">
    }
    jvm.method @dead "(II)V" access public|static {
    ^bb0(%a: i32, %b: i32):
      %s = jvm.iadd %a, %b
      %p = jvm.imul %s, %s
      %r = jvm.invokestatic @"t/Fx"::@effect(%a) "(I)I" : (i32) -> i32
      jvm.return
    }
    jvm.method @stack "(I)V" access public|static stack locals [i32] {
      %0 = jvm.load 0 : i32
      %1 = jvm.iconst 1
      %2 = jvm.iadd %0, %1
      jvm.pop %2 : i32
      jvm.return
    }
  }
}
