// Instruction patterns of the phase-3 lowering (before phase 4's closure classes; the eco -> jvm
// conversion no longer emits the closure ones: closures-and-calls.md §12), kept as stack-form encodings of
// common shapes with JDK classes standing in for eco.runtime: a CAF thunk with its memo prologue
// (getstatic; ifnull; getstatic; areturn) and epilogue (dup; putstatic), members in IR order (the
// `~caf` field before its method, a static field before the method that fills it), a method that
// unboxes Object[] slots and calls through a MethodHandle (the old closure entry, `add~entry`), a
// lazily created shared value (getstatic; ifnonnull; ...; putstatic: the old `~clo`), and
// Main.<clinit> building a String[] with `dup; iconst; ldc; aastore`. Names carry `~` as the
// lowering's do.
//
// RUN: %tool %s -o %t/1.mlir && %tool %t/1.mlir -o %t/2.mlir && cmp %t/1.mlir %t/2.mlir
// RUN: %tool %s --emit=jar -o %t/a.jar && %java -jar %t/a.jar | %FileCheck %s
// RUN: %tool %s --emit=classes -o %t/classes && %javap -p %t/classes/eco/program/P0.class | %FileCheck %s --check-prefix=MEMBERS
//
// CHECK: computing
// CHECK-NEXT: 42
// CHECK-NEXT: 42
// CHECK-NEXT: 7
// CHECK-NEXT: true
// CHECK-NEXT: chunk-a,chunk-b
//
// The class file keeps fields and methods in separate tables, each in IR order; the interleaving
// in the IR fixes the constant-pool order.
// MEMBERS: private static java.lang.Object answer~caf;
// MEMBERS-NEXT: private static java.lang.Object add~clo0;
// MEMBERS-NEXT: public static java.lang.Object answer();
// MEMBERS-NEXT: public static long add(long, long);
// MEMBERS-NEXT: public static java.lang.Object add~entry(java.lang.Object[]);
// MEMBERS-NEXT: public static java.lang.Object add~clo();

module attributes {jvm.main_class = "eco/program/Main"} {
  // Printers: t/Out.i(I)V, l(J)V, f(F)V, d(D)V, s(Ljava/lang/String;)V, o(Ljava/lang/Object;)V.
  jvm.class @"t/Out" extends "java/lang/Object" access public|super {
    jvm.method @i "(I)V" access public|static stack locals [i32] {
      %o = jvm.getstatic @"java/lang/System"::@out "Ljava/io/PrintStream;" : !jvm.ref<"java/io/PrintStream">
      %v = jvm.load 0 : i32
      jvm.invokevirtual @"java/io/PrintStream"::@println(%o, %v) "(I)V" : (!jvm.ref<"java/io/PrintStream">, i32) -> ()
      jvm.return
    }
    jvm.method @l "(J)V" access public|static stack locals [i64] {
      %o = jvm.getstatic @"java/lang/System"::@out "Ljava/io/PrintStream;" : !jvm.ref<"java/io/PrintStream">
      %v = jvm.load 0 : i64
      jvm.invokevirtual @"java/io/PrintStream"::@println(%o, %v) "(J)V" : (!jvm.ref<"java/io/PrintStream">, i64) -> ()
      jvm.return
    }
    jvm.method @f "(F)V" access public|static stack locals [f32] {
      %o = jvm.getstatic @"java/lang/System"::@out "Ljava/io/PrintStream;" : !jvm.ref<"java/io/PrintStream">
      %v = jvm.load 0 : f32
      jvm.invokevirtual @"java/io/PrintStream"::@println(%o, %v) "(F)V" : (!jvm.ref<"java/io/PrintStream">, f32) -> ()
      jvm.return
    }
    jvm.method @d "(D)V" access public|static stack locals [f64] {
      %o = jvm.getstatic @"java/lang/System"::@out "Ljava/io/PrintStream;" : !jvm.ref<"java/io/PrintStream">
      %v = jvm.load 0 : f64
      jvm.invokevirtual @"java/io/PrintStream"::@println(%o, %v) "(D)V" : (!jvm.ref<"java/io/PrintStream">, f64) -> ()
      jvm.return
    }
    jvm.method @s "(Ljava/lang/String;)V" access public|static stack locals [!jvm.ref<"java/lang/String">] {
      %o = jvm.getstatic @"java/lang/System"::@out "Ljava/io/PrintStream;" : !jvm.ref<"java/io/PrintStream">
      %v = jvm.load 0 : !jvm.ref<"java/lang/String">
      jvm.invokevirtual @"java/io/PrintStream"::@println(%o, %v) "(Ljava/lang/String;)V" : (!jvm.ref<"java/io/PrintStream">, !jvm.ref<"java/lang/String">) -> ()
      jvm.return
    }
    jvm.method @o "(Ljava/lang/Object;)V" access public|static stack locals [!jvm.ref<"java/lang/Object">] {
      %o = jvm.getstatic @"java/lang/System"::@out "Ljava/io/PrintStream;" : !jvm.ref<"java/io/PrintStream">
      %v = jvm.load 0 : !jvm.ref<"java/lang/Object">
      jvm.invokevirtual @"java/io/PrintStream"::@println(%o, %v) "(Ljava/lang/Object;)V" : (!jvm.ref<"java/io/PrintStream">, !jvm.ref<"java/lang/Object">) -> ()
      jvm.return
    }
  }
  jvm.class @"eco/program/P0" extends "java/lang/Object" access public|final|super source "eco-program" {
    jvm.field @"answer~caf" : "Ljava/lang/Object;" access private|static
    jvm.method @answer "()Ljava/lang/Object;" access public|static stack locals [] {
      %c = jvm.getstatic @"eco/program/P0"::@"answer~caf" "Ljava/lang/Object;" : !jvm.ref<"java/lang/Object">
      jvm.ifnull %c, ^compute, ^cached : !jvm.ref<"java/lang/Object">
    ^cached:
      %c2 = jvm.getstatic @"eco/program/P0"::@"answer~caf" "Ljava/lang/Object;" : !jvm.ref<"java/lang/Object">
      jvm.return %c2 : !jvm.ref<"java/lang/Object">
    ^compute:
      %msg = jvm.ldc_string "computing"
      jvm.invokestatic @"t/Out"::@s(%msg) "(Ljava/lang/String;)V" : (!jvm.ref<"java/lang/String">) -> ()
      %v = jvm.lconst 42
      %b = jvm.invokestatic @"java/lang/Long"::@valueOf(%v) "(J)Ljava/lang/Long;" : (i64) -> !jvm.ref<"java/lang/Long">
      %b1, %b2 = jvm.dup %b : !jvm.ref<"java/lang/Long">
      jvm.putstatic %b2, @"eco/program/P0"::@"answer~caf" "Ljava/lang/Object;" : !jvm.ref<"java/lang/Long">
      jvm.return %b1 : !jvm.ref<"java/lang/Long">
    }
    jvm.method @add "(JJ)J" access public|static stack locals [i64, i64] {
      %a = jvm.load 0 : i64
      %b = jvm.load 1 : i64
      %s = jvm.ladd %a, %b
      jvm.return %s : i64
    }
    // The closure entry: unbox each slot, call, box.
    jvm.method @"add~entry" "([Ljava/lang/Object;)Ljava/lang/Object;" access public|static stack
        locals [!jvm.array<!jvm.ref<"java/lang/Object">>] {
      %a0 = jvm.load 0 : !jvm.array<!jvm.ref<"java/lang/Object">>
      %i0 = jvm.iconst 0
      %e0 = jvm.aaload %a0[%i0] : !jvm.array<!jvm.ref<"java/lang/Object">> -> !jvm.ref<"java/lang/Object">
      %l0 = jvm.checkcast %e0 : !jvm.ref<"java/lang/Object"> -> !jvm.ref<"java/lang/Long">
      %x = jvm.invokevirtual @"java/lang/Long"::@longValue(%l0) "()J" : (!jvm.ref<"java/lang/Long">) -> i64
      %a1 = jvm.load 0 : !jvm.array<!jvm.ref<"java/lang/Object">>
      %i1 = jvm.iconst 1
      %e1 = jvm.aaload %a1[%i1] : !jvm.array<!jvm.ref<"java/lang/Object">> -> !jvm.ref<"java/lang/Object">
      %l1 = jvm.checkcast %e1 : !jvm.ref<"java/lang/Object"> -> !jvm.ref<"java/lang/Long">
      %y = jvm.invokevirtual @"java/lang/Long"::@longValue(%l1) "()J" : (!jvm.ref<"java/lang/Long">) -> i64
      %r = jvm.invokestatic @"eco/program/P0"::@add(%x, %y) "(JJ)J" : (i64, i64) -> i64
      %rb = jvm.invokestatic @"java/lang/Long"::@valueOf(%r) "(J)Ljava/lang/Long;" : (i64) -> !jvm.ref<"java/lang/Long">
      jvm.return %rb : !jvm.ref<"java/lang/Long">
    }
    jvm.field @"add~clo0" : "Ljava/lang/Object;" access private|static
    // Made on first use: a handle to the entry.
    jvm.method @"add~clo" "()Ljava/lang/Object;" access public|static stack locals [] {
      %c = jvm.getstatic @"eco/program/P0"::@"add~clo0" "Ljava/lang/Object;" : !jvm.ref<"java/lang/Object">
      jvm.ifnonnull %c, ^have, ^make : !jvm.ref<"java/lang/Object">
    ^make:
      %h = jvm.ldc_mh invokestatic @"eco/program/P0"::@"add~entry" "([Ljava/lang/Object;)Ljava/lang/Object;"
      jvm.putstatic %h, @"eco/program/P0"::@"add~clo0" "Ljava/lang/Object;" : !jvm.ref<"java/lang/invoke/MethodHandle">
      jvm.fallthrough ^have
    ^have:
      %c2 = jvm.getstatic @"eco/program/P0"::@"add~clo0" "Ljava/lang/Object;" : !jvm.ref<"java/lang/Object">
      jvm.return %c2 : !jvm.ref<"java/lang/Object">
    }
  }

  jvm.class @"eco/program/Main" extends "java/lang/Object" access public|final|super source "eco-program" {
    jvm.field @chunks : "[Ljava/lang/String;" access public|static
    jvm.method @"<clinit>" "()V" access static stack locals [] {
      %n = jvm.iconst 2
      %arr = jvm.anewarray %n : !jvm.array<!jvm.ref<"java/lang/String">>
      %a1, %a2 = jvm.dup %arr : !jvm.array<!jvm.ref<"java/lang/String">>
      %i0 = jvm.iconst 0
      %s0 = jvm.ldc_string "chunk-a"
      jvm.aastore %a2[%i0], %s0 : !jvm.array<!jvm.ref<"java/lang/String">>, !jvm.ref<"java/lang/String">
      %a3, %a4 = jvm.dup %a1 : !jvm.array<!jvm.ref<"java/lang/String">>
      %i1 = jvm.iconst 1
      %s1 = jvm.ldc_string "chunk-b"
      jvm.aastore %a4[%i1], %s1 : !jvm.array<!jvm.ref<"java/lang/String">>, !jvm.ref<"java/lang/String">
      jvm.putstatic %a3, @"eco/program/Main"::@chunks "[Ljava/lang/String;" : !jvm.array<!jvm.ref<"java/lang/String">>
      jvm.return
    }
    jvm.method @main "([Ljava/lang/String;)V" access public|static stack
        locals [!jvm.array<!jvm.ref<"java/lang/String">>] {
      %v1 = jvm.invokestatic @"eco/program/P0"::@answer() "()Ljava/lang/Object;" : () -> !jvm.ref<"java/lang/Object">
      jvm.invokestatic @"t/Out"::@o(%v1) "(Ljava/lang/Object;)V" : (!jvm.ref<"java/lang/Object">) -> ()
      %v2 = jvm.invokestatic @"eco/program/P0"::@answer() "()Ljava/lang/Object;" : () -> !jvm.ref<"java/lang/Object">
      jvm.invokestatic @"t/Out"::@o(%v2) "(Ljava/lang/Object;)V" : (!jvm.ref<"java/lang/Object">) -> ()
      // add~entry([3, 4]) through the shared handle.
      %clo = jvm.invokestatic @"eco/program/P0"::@"add~clo"() "()Ljava/lang/Object;" : () -> !jvm.ref<"java/lang/Object">
      %h = jvm.checkcast %clo : !jvm.ref<"java/lang/Object"> -> !jvm.ref<"java/lang/invoke/MethodHandle">
      %two = jvm.iconst 2
      %args = jvm.anewarray %two : !jvm.array<!jvm.ref<"java/lang/Object">>
      %g1, %g2 = jvm.dup %args : !jvm.array<!jvm.ref<"java/lang/Object">>
      %k0 = jvm.iconst 0
      %x = jvm.lconst 3
      %xb = jvm.invokestatic @"java/lang/Long"::@valueOf(%x) "(J)Ljava/lang/Long;" : (i64) -> !jvm.ref<"java/lang/Long">
      jvm.aastore %g2[%k0], %xb : !jvm.array<!jvm.ref<"java/lang/Object">>, !jvm.ref<"java/lang/Long">
      %g3, %g4 = jvm.dup %g1 : !jvm.array<!jvm.ref<"java/lang/Object">>
      %k1 = jvm.iconst 1
      %y = jvm.lconst 4
      %yb = jvm.invokestatic @"java/lang/Long"::@valueOf(%y) "(J)Ljava/lang/Long;" : (i64) -> !jvm.ref<"java/lang/Long">
      jvm.aastore %g4[%k1], %yb : !jvm.array<!jvm.ref<"java/lang/Object">>, !jvm.ref<"java/lang/Long">
      %r = jvm.invokevirtual @"java/lang/invoke/MethodHandle"::@invokeExact(%h, %g3) "([Ljava/lang/Object;)Ljava/lang/Object;"
          : (!jvm.ref<"java/lang/invoke/MethodHandle">, !jvm.array<!jvm.ref<"java/lang/Object">>) -> !jvm.ref<"java/lang/Object">
      jvm.invokestatic @"t/Out"::@o(%r) "(Ljava/lang/Object;)V" : (!jvm.ref<"java/lang/Object">) -> ()
      // The handle is made once.
      %c1 = jvm.invokestatic @"eco/program/P0"::@"add~clo"() "()Ljava/lang/Object;" : () -> !jvm.ref<"java/lang/Object">
      %c2 = jvm.invokestatic @"eco/program/P0"::@"add~clo"() "()Ljava/lang/Object;" : () -> !jvm.ref<"java/lang/Object">
      %same = jvm.invokestatic @"java/util/Objects"::@equals(%c1, %c2) "(Ljava/lang/Object;Ljava/lang/Object;)Z"
          : (!jvm.ref<"java/lang/Object">, !jvm.ref<"java/lang/Object">) -> i32
      %sb = jvm.invokestatic @"java/lang/Boolean"::@toString(%same) "(Z)Ljava/lang/String;" : (i32) -> !jvm.ref<"java/lang/String">
      jvm.invokestatic @"t/Out"::@s(%sb) "(Ljava/lang/String;)V" : (!jvm.ref<"java/lang/String">) -> ()
      %sep = jvm.ldc_string ","
      %ch = jvm.getstatic @"eco/program/Main"::@chunks "[Ljava/lang/String;" : !jvm.array<!jvm.ref<"java/lang/String">>
      %j = jvm.invokestatic @"java/lang/String"::@join(%sep, %ch) "(Ljava/lang/CharSequence;[Ljava/lang/CharSequence;)Ljava/lang/String;"
          : (!jvm.ref<"java/lang/String">, !jvm.array<!jvm.ref<"java/lang/String">>) -> !jvm.ref<"java/lang/String">
      jvm.invokestatic @"t/Out"::@s(%j) "(Ljava/lang/String;)V" : (!jvm.ref<"java/lang/String">) -> ()
      jvm.return
    }
  }
}
