// Control flow: jvm.if with all six conditions, jvm.if_icmp with all six, jvm.if_acmp eq/ne,
// jvm.ifnull, jvm.ifnonnull, jvm.goto forward and backward, jvm.fallthrough (no bytes),
// jvm.tableswitch (negative low key, default), jvm.lookupswitch (the extreme int keys), the five
// typed returns and `return`, and jvm.athrow (uncaught: the program exits 1). A method whose
// entry falls into a loop head gets the lead nop (a frame cannot be at offset 0).
//
// RUN: %tool %s -o %t/1.mlir && %tool %t/1.mlir -o %t/2.mlir && cmp %t/1.mlir %t/2.mlir
// RUN: %tool %s --mlir-print-op-generic -o %t/g.mlir && %tool %t/g.mlir -o %t/3.mlir && cmp %t/1.mlir %t/3.mlir
// RUN: %tool %s --emit=jar -o %t/a.jar
// RUN: not %java -jar %t/a.jar > %t/out.txt 2> %t/err.txt
// RUN: cat %t/out.txt | %FileCheck %s
// RUN: grep -q 'java.lang.RuntimeException: boom' %t/err.txt
// RUN: %tool %s --emit=classes -o %t/classes && %javap -c -p %t/classes/t/Main.class | %FileCheck %s --check-prefix=CODE
//
// Bits: eq 1, ne 2, lt 4, ge 8, gt 16, le 32.
// CHECK: 38
// CHECK-NEXT: 41
// CHECK-NEXT: 26
// CHECK-NEXT: 38
// CHECK-NEXT: 41
// CHECK-NEXT: 26
// CHECK-NEXT: 1
// CHECK-NEXT: 2
// CHECK-NEXT: 1
// CHECK-NEXT: 2
// CHECK-NEXT: 99
// CHECK-NEXT: 101
// CHECK-NEXT: -1
// CHECK-NEXT: 1
// CHECK-NEXT: 2
// CHECK-NEXT: 3
// CHECK-NEXT: 0
// CHECK-NEXT: 0
// CHECK-NEXT: -3
// CHECK-NEXT: 7
// CHECK-NEXT: 8
// CHECK-NEXT: 1.25
// CHECK-NEXT: 2.5
// CHECK-NEXT: obj
// CHECK-NEXT: throwing
// CHECK-NOT: unreachable
//
// CODE-LABEL: public static int ifz(int);
// CODE: ifeq
// CODE: ifne
// CODE: iflt
// CODE: ifge
// CODE: ifgt
// CODE: ifle
// CODE-LABEL: public static int icmp(int, int);
// CODE: if_icmpeq
// CODE: if_icmpne
// CODE: if_icmplt
// CODE: if_icmpge
// CODE: if_icmpgt
// CODE: if_icmple
// CODE-LABEL: public static int refs(java.lang.Object, java.lang.Object);
// CODE: if_acmpeq
// CODE: if_acmpne
// CODE-LABEL: public static int nulls(java.lang.Object);
// CODE: ifnull
// CODE: ifnonnull
// CODE-LABEL: public static int ts(int);
// CODE: tableswitch   { // -1 to 1
// CODE-LABEL: public static int ls(int);
// CODE: lookupswitch  { // 3
// CODE-LABEL: public static int countdown(int);
// CODE-NEXT: Code:
// CODE-NEXT: 0: nop
// CODE: goto
// CODE-LABEL: public static long rl();
// CODE: lreturn
// CODE: freturn
// CODE: dreturn
// CODE: areturn
// CODE: athrow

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
    jvm.method @ifz "(I)I" access public|static stack locals [i32, i32] {
      %z = jvm.iconst 0
      jvm.store %z, 1 : i32
      jvm.fallthrough ^c0
    ^c0:
      %v0_0 = jvm.load 0 : i32
      jvm.if eq %v0_0, ^s0, ^n0
    ^n0:
      jvm.goto ^c1
    ^s0:
      jvm.iinc 1, 1
      jvm.fallthrough ^c1
    ^c1:
      %v1_0 = jvm.load 0 : i32
      jvm.if ne %v1_0, ^s1, ^n1
    ^n1:
      jvm.goto ^c2
    ^s1:
      jvm.iinc 1, 2
      jvm.fallthrough ^c2
    ^c2:
      %v2_0 = jvm.load 0 : i32
      jvm.if lt %v2_0, ^s2, ^n2
    ^n2:
      jvm.goto ^c3
    ^s2:
      jvm.iinc 1, 4
      jvm.fallthrough ^c3
    ^c3:
      %v3_0 = jvm.load 0 : i32
      jvm.if ge %v3_0, ^s3, ^n3
    ^n3:
      jvm.goto ^c4
    ^s3:
      jvm.iinc 1, 8
      jvm.fallthrough ^c4
    ^c4:
      %v4_0 = jvm.load 0 : i32
      jvm.if gt %v4_0, ^s4, ^n4
    ^n4:
      jvm.goto ^c5
    ^s4:
      jvm.iinc 1, 16
      jvm.fallthrough ^c5
    ^c5:
      %v5_0 = jvm.load 0 : i32
      jvm.if le %v5_0, ^s5, ^n5
    ^n5:
      jvm.goto ^c6
    ^s5:
      jvm.iinc 1, 32
      jvm.fallthrough ^c6
    ^c6:
      %r = jvm.load 1 : i32
      jvm.return %r : i32
    }
    jvm.method @icmp "(II)I" access public|static stack locals [i32, i32, i32] {
      %z = jvm.iconst 0
      jvm.store %z, 2 : i32
      jvm.fallthrough ^c0
    ^c0:
      %v0_0 = jvm.load 0 : i32
      %v0_1 = jvm.load 1 : i32
      jvm.if_icmp eq %v0_0, %v0_1, ^s0, ^n0
    ^n0:
      jvm.goto ^c1
    ^s0:
      jvm.iinc 2, 1
      jvm.fallthrough ^c1
    ^c1:
      %v1_0 = jvm.load 0 : i32
      %v1_1 = jvm.load 1 : i32
      jvm.if_icmp ne %v1_0, %v1_1, ^s1, ^n1
    ^n1:
      jvm.goto ^c2
    ^s1:
      jvm.iinc 2, 2
      jvm.fallthrough ^c2
    ^c2:
      %v2_0 = jvm.load 0 : i32
      %v2_1 = jvm.load 1 : i32
      jvm.if_icmp lt %v2_0, %v2_1, ^s2, ^n2
    ^n2:
      jvm.goto ^c3
    ^s2:
      jvm.iinc 2, 4
      jvm.fallthrough ^c3
    ^c3:
      %v3_0 = jvm.load 0 : i32
      %v3_1 = jvm.load 1 : i32
      jvm.if_icmp ge %v3_0, %v3_1, ^s3, ^n3
    ^n3:
      jvm.goto ^c4
    ^s3:
      jvm.iinc 2, 8
      jvm.fallthrough ^c4
    ^c4:
      %v4_0 = jvm.load 0 : i32
      %v4_1 = jvm.load 1 : i32
      jvm.if_icmp gt %v4_0, %v4_1, ^s4, ^n4
    ^n4:
      jvm.goto ^c5
    ^s4:
      jvm.iinc 2, 16
      jvm.fallthrough ^c5
    ^c5:
      %v5_0 = jvm.load 0 : i32
      %v5_1 = jvm.load 1 : i32
      jvm.if_icmp le %v5_0, %v5_1, ^s5, ^n5
    ^n5:
      jvm.goto ^c6
    ^s5:
      jvm.iinc 2, 32
      jvm.fallthrough ^c6
    ^c6:
      %r = jvm.load 2 : i32
      jvm.return %r : i32
    }
    // eq -> +1, ne -> +2.
    jvm.method @refs "(Ljava/lang/Object;Ljava/lang/Object;)I" access public|static stack
        locals [!jvm.ref<"java/lang/Object">, !jvm.ref<"java/lang/Object">, i32] {
      %z = jvm.iconst 0
      jvm.store %z, 2 : i32
      %a = jvm.load 0 : !jvm.ref<"java/lang/Object">
      %b = jvm.load 1 : !jvm.ref<"java/lang/Object">
      jvm.if_acmp eq %a, %b, ^eq, ^next : !jvm.ref<"java/lang/Object">, !jvm.ref<"java/lang/Object">
    ^next:
      jvm.goto ^ne
    ^eq:
      jvm.iinc 2, 1
      jvm.fallthrough ^ne
    ^ne:
      %c = jvm.load 0 : !jvm.ref<"java/lang/Object">
      %d = jvm.load 1 : !jvm.ref<"java/lang/Object">
      jvm.if_acmp ne %c, %d, ^isne, ^end : !jvm.ref<"java/lang/Object">, !jvm.ref<"java/lang/Object">
    ^end:
      %r = jvm.load 2 : i32
      jvm.return %r : i32
    ^isne:
      jvm.iinc 2, 2
      jvm.goto ^end
    }
    // null -> +1, non-null -> +2.
    jvm.method @nulls "(Ljava/lang/Object;)I" access public|static stack locals [!jvm.ref<"java/lang/Object">, i32] {
      %z = jvm.iconst 0
      jvm.store %z, 1 : i32
      %a = jvm.load 0 : !jvm.ref<"java/lang/Object">
      jvm.ifnull %a, ^isnull, ^next : !jvm.ref<"java/lang/Object">
    ^next:
      %b = jvm.load 0 : !jvm.ref<"java/lang/Object">
      jvm.ifnonnull %b, ^nonnull, ^end : !jvm.ref<"java/lang/Object">
    ^end:
      %r = jvm.load 1 : i32
      jvm.return %r : i32
    ^isnull:
      jvm.iinc 1, 1
      jvm.goto ^end
    ^nonnull:
      jvm.iinc 1, 2
      jvm.goto ^end
    }
    // key -1, 0, 1 -> 99, 100, 101; else -1.
    jvm.method @ts "(I)I" access public|static stack locals [i32] {
      %k = jvm.load 0 : i32
      jvm.tableswitch %k low -1 default ^d [^m1, ^z, ^p1]
    ^m1:
      %a = jvm.iconst 99
      jvm.return %a : i32
    ^z:
      %b = jvm.iconst 100
      jvm.return %b : i32
    ^p1:
      %c = jvm.iconst 101
      jvm.return %c : i32
    ^d:
      %e = jvm.iconst -1
      jvm.return %e : i32
    }
    // MIN -> 1, 0 -> 2, MAX -> 3, else 0.
    jvm.method @ls "(I)I" access public|static stack locals [i32] {
      %k = jvm.load 0 : i32
      jvm.lookupswitch %k keys [-2147483648, 0, 2147483647] default ^d [^a, ^b, ^c]
    ^a:
      %one = jvm.iconst 1
      jvm.return %one : i32
    ^b:
      %two = jvm.iconst 2
      jvm.return %two : i32
    ^c:
      %three = jvm.iconst 3
      jvm.return %three : i32
    ^d:
      %zero = jvm.iconst 0
      jvm.return %zero : i32
    }
    // while (n > 0) n--; return n. The loop head is at offset 0 without the lead nop.
    jvm.method @countdown "(I)I" access public|static stack locals [i32] {
      jvm.fallthrough ^head
    ^head:
      %n = jvm.load 0 : i32
      jvm.if le %n, ^done, ^body
    ^body:
      jvm.iinc 0, -1
      jvm.goto ^head
    ^done:
      %r = jvm.load 0 : i32
      jvm.return %r : i32
    }
    jvm.method @ri "()I" access public|static stack locals [] {
      %v = jvm.iconst 7
      jvm.return %v : i32
    }
    jvm.method @rl "()J" access public|static stack locals [] {
      %v = jvm.lconst 8
      jvm.return %v : i64
    }
    jvm.method @rf "()F" access public|static stack locals [] {
      %v = jvm.fconst 1.25
      jvm.return %v : f32
    }
    jvm.method @rd "()D" access public|static stack locals [] {
      %v = jvm.dconst 2.5
      jvm.return %v : f64
    }
    jvm.method @ra "()Ljava/lang/Object;" access public|static stack locals [] {
      %v = jvm.ldc_string "obj"
      jvm.return %v : !jvm.ref<"java/lang/String">
    }
    jvm.method @main "([Ljava/lang/String;)V" access public|static stack
        locals [!jvm.array<!jvm.ref<"java/lang/String">>, !jvm.ref<"java/lang/Object">] {
      %a1 = jvm.iconst -5
      %r1 = jvm.invokestatic @"t/Main"::@ifz(%a1) "(I)I" : (i32) -> i32
      jvm.invokestatic @"t/Out"::@i(%r1) "(I)V" : (i32) -> ()
      %a2 = jvm.iconst 0
      %r2 = jvm.invokestatic @"t/Main"::@ifz(%a2) "(I)I" : (i32) -> i32
      jvm.invokestatic @"t/Out"::@i(%r2) "(I)V" : (i32) -> ()
      %a3 = jvm.iconst 7
      %r3 = jvm.invokestatic @"t/Main"::@ifz(%a3) "(I)I" : (i32) -> i32
      jvm.invokestatic @"t/Out"::@i(%r3) "(I)V" : (i32) -> ()
      %b1 = jvm.iconst 3
      %b2 = jvm.iconst 5
      %r4 = jvm.invokestatic @"t/Main"::@icmp(%b1, %b2) "(II)I" : (i32, i32) -> i32
      jvm.invokestatic @"t/Out"::@i(%r4) "(I)V" : (i32) -> ()
      %b3 = jvm.iconst 5
      %b4 = jvm.iconst 5
      %r5 = jvm.invokestatic @"t/Main"::@icmp(%b3, %b4) "(II)I" : (i32, i32) -> i32
      jvm.invokestatic @"t/Out"::@i(%r5) "(I)V" : (i32) -> ()
      %b5 = jvm.iconst 6
      %b6 = jvm.iconst 5
      %r6 = jvm.invokestatic @"t/Main"::@icmp(%b5, %b6) "(II)I" : (i32, i32) -> i32
      jvm.invokestatic @"t/Out"::@i(%r6) "(I)V" : (i32) -> ()
      %s = jvm.ldc_string "x"
      jvm.store %s, 1 : !jvm.ref<"java/lang/String">
      %c1 = jvm.load 1 : !jvm.ref<"java/lang/Object">
      %c2 = jvm.load 1 : !jvm.ref<"java/lang/Object">
      %r7 = jvm.invokestatic @"t/Main"::@refs(%c1, %c2) "(Ljava/lang/Object;Ljava/lang/Object;)I"
          : (!jvm.ref<"java/lang/Object">, !jvm.ref<"java/lang/Object">) -> i32
      jvm.invokestatic @"t/Out"::@i(%r7) "(I)V" : (i32) -> ()
      %c3 = jvm.load 1 : !jvm.ref<"java/lang/Object">
      %c4 = jvm.aconst_null : !jvm.ref<"java/lang/Object">
      %r8 = jvm.invokestatic @"t/Main"::@refs(%c3, %c4) "(Ljava/lang/Object;Ljava/lang/Object;)I"
          : (!jvm.ref<"java/lang/Object">, !jvm.ref<"java/lang/Object">) -> i32
      jvm.invokestatic @"t/Out"::@i(%r8) "(I)V" : (i32) -> ()
      %n1 = jvm.aconst_null : !jvm.ref<"java/lang/Object">
      %r9 = jvm.invokestatic @"t/Main"::@nulls(%n1) "(Ljava/lang/Object;)I" : (!jvm.ref<"java/lang/Object">) -> i32
      jvm.invokestatic @"t/Out"::@i(%r9) "(I)V" : (i32) -> ()
      %n2 = jvm.load 1 : !jvm.ref<"java/lang/Object">
      %r10 = jvm.invokestatic @"t/Main"::@nulls(%n2) "(Ljava/lang/Object;)I" : (!jvm.ref<"java/lang/Object">) -> i32
      jvm.invokestatic @"t/Out"::@i(%r10) "(I)V" : (i32) -> ()
      %k1 = jvm.iconst -1
      %r11 = jvm.invokestatic @"t/Main"::@ts(%k1) "(I)I" : (i32) -> i32
      jvm.invokestatic @"t/Out"::@i(%r11) "(I)V" : (i32) -> ()
      %k2 = jvm.iconst 1
      %r12 = jvm.invokestatic @"t/Main"::@ts(%k2) "(I)I" : (i32) -> i32
      jvm.invokestatic @"t/Out"::@i(%r12) "(I)V" : (i32) -> ()
      %k3 = jvm.iconst 5
      %r13 = jvm.invokestatic @"t/Main"::@ts(%k3) "(I)I" : (i32) -> i32
      jvm.invokestatic @"t/Out"::@i(%r13) "(I)V" : (i32) -> ()
      %m1 = jvm.iconst -2147483648
      %r14 = jvm.invokestatic @"t/Main"::@ls(%m1) "(I)I" : (i32) -> i32
      jvm.invokestatic @"t/Out"::@i(%r14) "(I)V" : (i32) -> ()
      %m2 = jvm.iconst 0
      %r15 = jvm.invokestatic @"t/Main"::@ls(%m2) "(I)I" : (i32) -> i32
      jvm.invokestatic @"t/Out"::@i(%r15) "(I)V" : (i32) -> ()
      %m3 = jvm.iconst 2147483647
      %r16 = jvm.invokestatic @"t/Main"::@ls(%m3) "(I)I" : (i32) -> i32
      jvm.invokestatic @"t/Out"::@i(%r16) "(I)V" : (i32) -> ()
      %m4 = jvm.iconst 1
      %r17 = jvm.invokestatic @"t/Main"::@ls(%m4) "(I)I" : (i32) -> i32
      jvm.invokestatic @"t/Out"::@i(%r17) "(I)V" : (i32) -> ()
      %w1 = jvm.iconst 10
      %r18 = jvm.invokestatic @"t/Main"::@countdown(%w1) "(I)I" : (i32) -> i32
      jvm.invokestatic @"t/Out"::@i(%r18) "(I)V" : (i32) -> ()
      %w2 = jvm.iconst -3
      %r19 = jvm.invokestatic @"t/Main"::@countdown(%w2) "(I)I" : (i32) -> i32
      jvm.invokestatic @"t/Out"::@i(%r19) "(I)V" : (i32) -> ()
      %ri = jvm.invokestatic @"t/Main"::@ri() "()I" : () -> i32
      jvm.invokestatic @"t/Out"::@i(%ri) "(I)V" : (i32) -> ()
      %rl = jvm.invokestatic @"t/Main"::@rl() "()J" : () -> i64
      jvm.invokestatic @"t/Out"::@l(%rl) "(J)V" : (i64) -> ()
      %rf = jvm.invokestatic @"t/Main"::@rf() "()F" : () -> f32
      jvm.invokestatic @"t/Out"::@f(%rf) "(F)V" : (f32) -> ()
      %rd = jvm.invokestatic @"t/Main"::@rd() "()D" : () -> f64
      jvm.invokestatic @"t/Out"::@d(%rd) "(D)V" : (f64) -> ()
      %ra = jvm.invokestatic @"t/Main"::@ra() "()Ljava/lang/Object;" : () -> !jvm.ref<"java/lang/Object">
      jvm.invokestatic @"t/Out"::@o(%ra) "(Ljava/lang/Object;)V" : (!jvm.ref<"java/lang/Object">) -> ()
      %th = jvm.ldc_string "throwing"
      jvm.invokestatic @"t/Out"::@s(%th) "(Ljava/lang/String;)V" : (!jvm.ref<"java/lang/String">) -> ()
      %eu = jvm.new : !jvm.uninit<"java/lang/RuntimeException">
      %eu1, %eu2 = jvm.dup %eu : !jvm.uninit<"java/lang/RuntimeException">
      %msg = jvm.ldc_string "boom"
      %ex = jvm.invokespecial_init keep %eu1, %eu2(%msg) @"java/lang/RuntimeException"::@"<init>" "(Ljava/lang/String;)V"
          : keep !jvm.uninit<"java/lang/RuntimeException">, !jvm.uninit<"java/lang/RuntimeException">, !jvm.ref<"java/lang/String">
          -> !jvm.ref<"java/lang/RuntimeException">
      jvm.athrow %ex : !jvm.ref<"java/lang/RuntimeException">
    ^unreachable:
      // Code after athrow that nothing branches to: the builder gives it a frame.
      %u = jvm.ldc_string "unreachable"
      jvm.invokestatic @"t/Out"::@s(%u) "(Ljava/lang/String;)V" : (!jvm.ref<"java/lang/String">) -> ()
      jvm.return
    }
  }
}
