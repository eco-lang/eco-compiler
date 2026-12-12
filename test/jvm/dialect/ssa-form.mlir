// SSA form (no `stack`, no `locals`): parameters are entry-block arguments (the receiver first; in
// an <init> it is !jvm.uninit until the superclass constructor runs), values reach joins as
// block arguments through jvm.goto only, an object from jvm.new is used once, by
// jvm.invokespecial_init, which yields it initialised. Every op that is valid in SSA form appears.
// The module verifies and round-trips (custom and generic form); the emitter rejects it (it takes
// stack form only: jvm-stackify, sub-plan 05, produces that).
//
// RUN: %tool %s -o %t/1.mlir && %tool %t/1.mlir -o %t/2.mlir && cmp %t/1.mlir %t/2.mlir
// RUN: %tool %s --mlir-print-op-generic -o %t/g.mlir && %tool %t/g.mlir -o %t/3.mlir && cmp %t/1.mlir %t/3.mlir
// RUN: %tool %s | %FileCheck %s
// RUN: not %tool %s --emit=jar -o %t/a.jar 2>&1 | %FileCheck %s --check-prefix=EMIT
//
// CHECK: jvm.method @"<init>" "(J)V" access public {
// CHECK-NEXT: ^bb0(%arg0: !jvm.uninit<"t/Box">, %arg1: i64):
// CHECK-NEXT: %0 = jvm.invokespecial_init %arg0() @"java/lang/Object"::@"<init>" "()V" : !jvm.uninit<"t/Box"> -> !jvm.ref<"t/Box">
// CHECK-LABEL: jvm.method @max "(JJ)J" access public|static {
// CHECK: jvm.goto ^bb3(%arg0 : i64)
// CHECK: ^bb3(%{{.*}}: i64):
//
// EMIT: the emitter takes stack form only (this method is in SSA form; run jvm-stackify)

module attributes {jvm.main_class = "t/Box"} {
  jvm.class @"t/Box" extends "java/lang/Object" access public|final|super {
    jvm.field @v : "J" access private|final
    jvm.field @made : "I" access public|static
    jvm.method @"<init>" "(J)V" access public {
    ^bb0(%self: !jvm.uninit<"t/Box">, %v: i64):
      %this = jvm.invokespecial_init %self() @"java/lang/Object"::@"<init>" "()V" : !jvm.uninit<"t/Box"> -> !jvm.ref<"t/Box">
      jvm.putfield %this, %v, @"t/Box"::@v "J" : !jvm.ref<"t/Box">, i64
      %m = jvm.getstatic @"t/Box"::@made "I" : i32
      %one = jvm.iconst 1
      %m1 = jvm.iadd %m, %one
      jvm.putstatic %m1, @"t/Box"::@made "I" : i32
      jvm.return
    }
    jvm.method @get "()J" access public {
    ^bb0(%this: !jvm.ref<"t/Box">):
      %v = jvm.getfield %this, @"t/Box"::@v "J" : !jvm.ref<"t/Box"> -> i64
      jvm.return %v : i64
    }
    jvm.method @max "(JJ)J" access public|static {
    ^bb0(%a: i64, %b: i64):
      %c = jvm.lcmp %a, %b
      %z = jvm.iconst 0
      jvm.if_icmp ge %c, %z, ^ge, ^lt
    ^lt:
      jvm.goto ^join(%b : i64)
    ^ge:
      jvm.goto ^join(%a : i64)
    ^join(%m: i64):
      jvm.return %m : i64
    }
    // Dispatch on a key; a value through a block argument from three predecessors.
    jvm.method @classify "(ILjava/lang/Object;)Ljava/lang/String;" access public|static {
    ^bb0(%k: i32, %o: !jvm.ref<"java/lang/Object">):
      jvm.tableswitch %k low 0 default ^other [^zero, ^one]
    ^zero:
      %s0 = jvm.ldc_string "zero"
      jvm.goto ^done(%s0 : !jvm.ref<"java/lang/String">)
    ^one:
      jvm.ifnull %o, ^isnull, ^notnull : !jvm.ref<"java/lang/Object">
    ^isnull:
      %s1 = jvm.ldc_string "one, null"
      jvm.goto ^done(%s1 : !jvm.ref<"java/lang/String">)
    ^notnull:
      %isbox = jvm.instanceof %o, !jvm.ref<"t/Box"> : !jvm.ref<"java/lang/Object">
      jvm.if ne %isbox, ^box, ^other
    ^box:
      %bx = jvm.checkcast %o : !jvm.ref<"java/lang/Object"> -> !jvm.ref<"t/Box">
      %bv = jvm.invokevirtual @"t/Box"::@get(%bx) "()J" : (!jvm.ref<"t/Box">) -> i64
      %bs = jvm.invokestatic @"java/lang/Long"::@toString(%bv) "(J)Ljava/lang/String;" : (i64) -> !jvm.ref<"java/lang/String">
      jvm.goto ^done(%bs : !jvm.ref<"java/lang/String">)
    ^other:
      jvm.lookupswitch %k keys [-1, 7] default ^unknown [^unknown, ^seven]
    ^seven:
      %s7 = jvm.ldc_string "seven"
      jvm.goto ^done(%s7 : !jvm.ref<"java/lang/String">)
    ^unknown:
      %u = jvm.new : !jvm.uninit<"java/lang/IllegalStateException">
      %e = jvm.invokespecial_init %u() @"java/lang/IllegalStateException"::@"<init>" "()V"
          : !jvm.uninit<"java/lang/IllegalStateException"> -> !jvm.ref<"java/lang/IllegalStateException">
      jvm.athrow %e : !jvm.ref<"java/lang/IllegalStateException">
    ^done(%r: !jvm.ref<"java/lang/String">):
      jvm.return %r : !jvm.ref<"java/lang/String">
    }
    jvm.method @main "([Ljava/lang/String;)V" access public|static {
    ^bb0(%args: !jvm.array<!jvm.ref<"java/lang/String">>):
      %n = jvm.arraylength %args : !jvm.array<!jvm.ref<"java/lang/String">>
      %u = jvm.new : !jvm.uninit<"t/Box">
      %l = jvm.i2l %n
      %box = jvm.invokespecial_init %u(%l) @"t/Box"::@"<init>" "(J)V" : !jvm.uninit<"t/Box">, i64 -> !jvm.ref<"t/Box">
      %s = jvm.invokestatic @"t/Box"::@classify(%n, %box) "(ILjava/lang/Object;)Ljava/lang/String;"
          : (i32, !jvm.ref<"t/Box">) -> !jvm.ref<"java/lang/String">
      %out = jvm.getstatic @"java/lang/System"::@out "Ljava/io/PrintStream;" : !jvm.ref<"java/io/PrintStream">
      jvm.invokevirtual @"java/io/PrintStream"::@println(%out, %s) "(Ljava/lang/String;)V"
          : (!jvm.ref<"java/io/PrintStream">, !jvm.ref<"java/lang/String">) -> ()
      %two = jvm.iconst 2
      %arr = jvm.newarray %two : !jvm.array<i64>
      %i = jvm.iconst 1
      %x = jvm.lconst 5
      jvm.lastore %arr[%i], %x : !jvm.array<i64>
      %y = jvm.laload %arr[%i] : !jvm.array<i64>
      %objs = jvm.anewarray %two : !jvm.array<!jvm.ref<"java/lang/Object">>
      jvm.aastore %objs[%i], %box : !jvm.array<!jvm.ref<"java/lang/Object">>, !jvm.ref<"t/Box">
      %back = jvm.aaload %objs[%i] : !jvm.array<!jvm.ref<"java/lang/Object">> -> !jvm.ref<"java/lang/Object">
      jvm.if_acmp eq %back, %box, ^same, ^diff : !jvm.ref<"java/lang/Object">, !jvm.ref<"t/Box">
    ^same:
      %h = jvm.ldc_mh invokestatic @"t/Box"::@max "(JJ)J"
      %r = jvm.invokevirtual @"java/lang/invoke/MethodHandle"::@invokeExact(%h, %y, %l) "(JJ)J"
          : (!jvm.ref<"java/lang/invoke/MethodHandle">, i64, i64) -> i64
      %f = jvm.l2f %r
      %d = jvm.f2d %f
      %t = jvm.ldc_mt "()V"
      %c = jvm.ldc_class !jvm.array<i64>
      %nl = jvm.aconst_null : !jvm.ref<"java/lang/Object">
      jvm.ifnonnull %nl, ^diff, ^end : !jvm.ref<"java/lang/Object">
    ^diff:
      jvm.goto ^end
    ^end:
      jvm.return
    }
  }
}
