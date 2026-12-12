// Locals and the operand stack: jvm.load / jvm.store of every type (parameters and declared
// locals, a String stored into an Object local), the default-initialising prologue the `locals`
// table implies, the short, normal and wide local forms (a local at slot 260), jvm.iinc in its
// three encodings (iinc, wide iinc, iload/ldc/iadd/istore), and every stack op: dup (dup2 for a
// long), dup2, dup_x1, swap, pop (pop2 for a double), pop2.
//
// RUN: %tool %s -o %t/1.mlir && %tool %t/1.mlir -o %t/2.mlir && cmp %t/1.mlir %t/2.mlir
// RUN: %tool %s --mlir-print-op-generic -o %t/g.mlir && %tool %t/g.mlir -o %t/3.mlir && cmp %t/1.mlir %t/3.mlir
// RUN: %tool %s --emit=jar -o %t/a.jar && %java -jar %t/a.jar | %FileCheck %s
// RUN: %tool %s --emit=classes -o %t/classes && %javap -c -p %t/classes/t/Main.class | %FileCheck %s --check-prefix=CODE
//
// CHECK: 2.5
// CHECK-NEXT: -0.5
// CHECK-NEXT: kept
// CHECK-NEXT: 101043
// CHECK-NEXT: 101052
// CHECK-NEXT: 42
// CHECK-NEXT: 7000000000
// CHECK-NEXT: 14
// CHECK-NEXT: 25
// CHECK-NEXT: -1
// CHECK-NEXT: 12
// CHECK-NEXT: 10
// CHECK-NEXT: -7
// CHECK-NEXT: done
//
// The prologue initialises the declared locals (float, double, Object, int) before the body.
// CODE-LABEL: public static long locals(int, long);
// CODE-NEXT: Code:
// CODE-NEXT: 0: fconst_0
// CODE-NEXT: 1: fstore_3
// CODE-NEXT: 2: dconst_0
// CODE-NEXT: 3: dstore        4
// CODE-NEXT: 5: aconst_null
// CODE-NEXT: 6: astore        6
// CODE-NEXT: 8: iconst_0
// CODE-NEXT: 9: istore        7
// CODE: iinc          7, 1
// CODE: iinc_w        7, 1000
// CODE: iload         7
// CODE-NEXT: ldc           #{{[0-9]+}}{{ +}}// int 100000
// CODE-NEXT: iadd
// CODE-NEXT: istore        7
// CODE-LABEL: public static long wide();
// CODE: lstore_w      258
// CODE: istore_w      260
// CODE: iinc_w        260, 9
// CODE: iload_w       260
// CODE: lload_w       258
// CODE-LABEL: public static void main(java.lang.String[]);
// CODE: dup
// CODE: dup2
// CODE: dup2
// CODE: dup_x1
// CODE: swap
// CODE: pop
// CODE: pop2
// CODE: pop2

module attributes {jvm.main_class = "t/Main"} {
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
  jvm.class @"t/Main" extends "java/lang/Object" access public|final|super {
    // Parameters: 0 int (slot 0), 1 long (slots 1-2); locals: 2 float (3), 3 double (4-5),
    // 4 Object (6), 5 int (7).
    jvm.method @locals "(IJ)J" access public|static stack
        locals [i32, i64, f32, f64, !jvm.ref<"java/lang/Object">, i32] {
      %f = jvm.fconst 2.5
      jvm.store %f, 2 : f32
      %fl = jvm.load 2 : f32
      jvm.invokestatic @"t/Out"::@f(%fl) "(F)V" : (f32) -> ()
      %d = jvm.dconst -0.5
      jvm.store %d, 3 : f64
      %dl = jvm.load 3 : f64
      jvm.invokestatic @"t/Out"::@d(%dl) "(D)V" : (f64) -> ()
      %s = jvm.ldc_string "kept"
      jvm.store %s, 4 : !jvm.ref<"java/lang/String">
      %o = jvm.load 4 : !jvm.ref<"java/lang/Object">
      jvm.invokestatic @"t/Out"::@o(%o) "(Ljava/lang/Object;)V" : (!jvm.ref<"java/lang/Object">) -> ()
      %p = jvm.load 0 : i32
      jvm.store %p, 5 : i32
      jvm.iinc 5, 1
      jvm.iinc 5, 1000
      jvm.iinc 5, 100000
      %v = jvm.load 5 : i32
      jvm.invokestatic @"t/Out"::@i(%v) "(I)V" : (i32) -> ()
      %v2 = jvm.load 5 : i32
      %w = jvm.i2l %v2
      %pl = jvm.load 1 : i64
      %sum = jvm.ladd %w, %pl
      jvm.return %sum : i64
    }
    // 130 longs fill slots 0-259; local 130 is an int at slot 260.
    jvm.method @wide "()J" access public|static stack
        locals [i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i32] {
      %a = jvm.lconst 7000000000
      jvm.store %a, 129 : i64
      %b = jvm.iconst 33
      jvm.store %b, 130 : i32
      jvm.iinc 130, 9
      %c = jvm.load 130 : i32
      jvm.invokestatic @"t/Out"::@i(%c) "(I)V" : (i32) -> ()
      %r = jvm.load 129 : i64
      jvm.return %r : i64
    }
    jvm.method @main "([Ljava/lang/String;)V" access public|static stack
        locals [!jvm.array<!jvm.ref<"java/lang/String">>] {
      %p0 = jvm.iconst 42
      %p1 = jvm.lconst 9
      %r = jvm.invokestatic @"t/Main"::@locals(%p0, %p1) "(IJ)J" : (i32, i64) -> i64
      jvm.invokestatic @"t/Out"::@l(%r) "(J)V" : (i64) -> ()
      %w = jvm.invokestatic @"t/Main"::@wide() "()J" : () -> i64
      jvm.invokestatic @"t/Out"::@l(%w) "(J)V" : (i64) -> ()
      // dup: 7 + 7.
      %a = jvm.iconst 7
      %a1, %a2 = jvm.dup %a : i32
      %a3 = jvm.iadd %a1, %a2
      jvm.invokestatic @"t/Out"::@i(%a3) "(I)V" : (i32) -> ()
      // dup of a long is dup2: 5 * 5.
      %l = jvm.lconst 5
      %l1, %l2 = jvm.dup %l : i64
      %l3 = jvm.lmul %l1, %l2
      jvm.invokestatic @"t/Out"::@l(%l3) "(J)V" : (i64) -> ()
      // dup2 of two ints: 3 4 -> 3 4 3 4; 3 - 4, then 3 * 4.
      %x = jvm.iconst 3
      %y = jvm.iconst 4
      %x1, %y1, %x2, %y2 = jvm.dup2 %x, %y : i32, i32
      %d = jvm.isub %x2, %y2
      jvm.invokestatic @"t/Out"::@i(%d) "(I)V" : (i32) -> ()
      %m = jvm.imul %x1, %y1
      jvm.invokestatic @"t/Out"::@i(%m) "(I)V" : (i32) -> ()
      // dup_x1: 10 3 -> 3 10 3; 10 - 3, then 3 + 7.
      %u = jvm.iconst 10
      %t = jvm.iconst 3
      %t1, %u1, %t2 = jvm.dup_x1 %u, %t : i32, i32
      %e = jvm.isub %u1, %t2
      %f = jvm.iadd %t1, %e
      jvm.invokestatic @"t/Out"::@i(%f) "(I)V" : (i32) -> ()
      // swap: 10 3 -> 3 10; 3 - 10.
      %g = jvm.iconst 10
      %h = jvm.iconst 3
      %h1, %g1 = jvm.swap %g, %h : i32, i32
      %k = jvm.isub %h1, %g1
      jvm.invokestatic @"t/Out"::@i(%k) "(I)V" : (i32) -> ()
      // pop, pop of a double (pop2), pop2 of two ints.
      %q = jvm.ldc_string "dropped"
      jvm.pop %q : !jvm.ref<"java/lang/String">
      %qd = jvm.dconst 1.0
      jvm.pop %qd : f64
      %q1 = jvm.iconst 1
      %q2 = jvm.fconst 1.0
      jvm.pop2 %q1, %q2 : i32, f32
      %done = jvm.ldc_string "done"
      jvm.invokestatic @"t/Out"::@s(%done) "(Ljava/lang/String;)V" : (!jvm.ref<"java/lang/String">) -> ()
      jvm.return
    }
  }
}
