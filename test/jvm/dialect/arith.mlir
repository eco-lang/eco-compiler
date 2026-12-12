// Every arithmetic, logic, shift, conversion and comparison instruction of the instruction table
// (JvmOps.td SimpleInsns), in stack form, emitted and run under -Xverify:all. The expected lines are
// what javac's code for the same expressions prints. Also: parse/print and generic-form round trips.
//
// RUN: %tool %s -o %t/1.mlir && %tool %t/1.mlir -o %t/2.mlir && cmp %t/1.mlir %t/2.mlir
// RUN: %tool %s --mlir-print-op-generic -o %t/g.mlir && %tool %t/g.mlir -o %t/3.mlir && cmp %t/1.mlir %t/3.mlir
// RUN: %tool %s --emit=jar -o %t/a.jar && %java -jar %t/a.jar | %FileCheck %s
// CHECK: begin
// CHECK-NEXT: -4
// CHECK-NEXT: -10
// CHECK-NEXT: -21
// CHECK-NEXT: -2
// CHECK-NEXT: -1
// CHECK-NEXT: 1
// CHECK-NEXT: -5
// CHECK-NEXT: -6
// CHECK-NEXT: -56
// CHECK-NEXT: -1
// CHECK-NEXT: 536870911
// CHECK-NEXT: -2147483648
// CHECK-NEXT: -2147483648
// CHECK-NEXT: 2
// CHECK-NEXT: 15
// CHECK-NEXT: -2147483648
// CHECK-NEXT: -5
// CHECK-NEXT: -8999999993
// CHECK-NEXT: -9000000007
// CHECK-NEXT: -63000000000
// CHECK-NEXT: -1285714285
// CHECK-NEXT: -5
// CHECK-NEXT: 0
// CHECK-NEXT: -8999999993
// CHECK-NEXT: -8999999993
// CHECK-NEXT: -2
// CHECK-NEXT: -9223372036854775808
// CHECK-NEXT: -246913578024
// CHECK-NEXT: -61728394506
// CHECK-NEXT: 9223371975126381302
// CHECK-NEXT: -9223372036854775808
// CHECK-NEXT: -42
// CHECK-NEXT: 5.5
// CHECK-NEXT: 9.5
// CHECK-NEXT: -15.0
// CHECK-NEXT: -3.75
// CHECK-NEXT: 1.5
// CHECK-NEXT: -Infinity
// CHECK-NEXT: NaN
// CHECK-NEXT: 0.0
// CHECK-NEXT: -3.25
// CHECK-NEXT: -5.5
// CHECK-NEXT: -9.5
// CHECK-NEXT: -15.0
// CHECK-NEXT: -3.75
// CHECK-NEXT: -1.5
// CHECK-NEXT: -Infinity
// CHECK-NEXT: NaN
// CHECK-NEXT: 0.0
// CHECK-NEXT: -0.1
// CHECK-NEXT: -5
// CHECK-NEXT: 1.6777216E7
// CHECK-NEXT: -2.147483648E9
// CHECK-NEXT: 1
// CHECK-NEXT: 9.007199E15
// CHECK-NEXT: 9.007199254740992E15
// CHECK-NEXT: 0
// CHECK-NEXT: -3
// CHECK-NEXT: 9223372036854775807
// CHECK-NEXT: 0.10000000149011612
// CHECK-NEXT: 2147483647
// CHECK-NEXT: -9223372036854775808
// CHECK-NEXT: 0
// CHECK-NEXT: 0.1
// CHECK-NEXT: -56
// CHECK-NEXT: 65535
// CHECK-NEXT: -25536
// CHECK-NEXT: -1
// CHECK-NEXT: 0
// CHECK-NEXT: 1
// CHECK-NEXT: -1
// CHECK-NEXT: 0
// CHECK-NEXT: 0
// CHECK-NEXT: -1
// CHECK-NEXT: -1
// CHECK-NEXT: 0
// CHECK-NEXT: 0
// CHECK-NEXT: 1
// CHECK-NEXT: 1
// CHECK-NEXT: -1
// CHECK-NEXT: 1
// CHECK-NEXT: 1
// CHECK-NEXT: end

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

  jvm.class @"t/Main" extends "java/lang/Object" access public|super {
    jvm.method @main "([Ljava/lang/String;)V" access public|static stack
        locals [!jvm.array<!jvm.ref<"java/lang/String">>] {
      %begin = jvm.ldc_string "begin"
      jvm.invokestatic @"t/Out"::@s(%begin) "(Ljava/lang/String;)V" : (!jvm.ref<"java/lang/String">) -> ()
      jvm.nop
      %a0 = jvm.iconst -7
      %b0 = jvm.iconst 3
      %r0 = jvm.iadd %a0, %b0
      jvm.invokestatic @"t/Out"::@i(%r0) "(I)V" : (i32) -> ()
      %a1 = jvm.iconst -7
      %b1 = jvm.iconst 3
      %r1 = jvm.isub %a1, %b1
      jvm.invokestatic @"t/Out"::@i(%r1) "(I)V" : (i32) -> ()
      %a2 = jvm.iconst -7
      %b2 = jvm.iconst 3
      %r2 = jvm.imul %a2, %b2
      jvm.invokestatic @"t/Out"::@i(%r2) "(I)V" : (i32) -> ()
      %a3 = jvm.iconst -7
      %b3 = jvm.iconst 3
      %r3 = jvm.idiv %a3, %b3
      jvm.invokestatic @"t/Out"::@i(%r3) "(I)V" : (i32) -> ()
      %a4 = jvm.iconst -7
      %b4 = jvm.iconst 3
      %r4 = jvm.irem %a4, %b4
      jvm.invokestatic @"t/Out"::@i(%r4) "(I)V" : (i32) -> ()
      %a5 = jvm.iconst -7
      %b5 = jvm.iconst 3
      %r5 = jvm.iand %a5, %b5
      jvm.invokestatic @"t/Out"::@i(%r5) "(I)V" : (i32) -> ()
      %a6 = jvm.iconst -7
      %b6 = jvm.iconst 3
      %r6 = jvm.ior %a6, %b6
      jvm.invokestatic @"t/Out"::@i(%r6) "(I)V" : (i32) -> ()
      %a7 = jvm.iconst -7
      %b7 = jvm.iconst 3
      %r7 = jvm.ixor %a7, %b7
      jvm.invokestatic @"t/Out"::@i(%r7) "(I)V" : (i32) -> ()
      %a8 = jvm.iconst -7
      %b8 = jvm.iconst 3
      %r8 = jvm.ishl %a8, %b8
      jvm.invokestatic @"t/Out"::@i(%r8) "(I)V" : (i32) -> ()
      %a9 = jvm.iconst -7
      %b9 = jvm.iconst 3
      %r9 = jvm.ishr %a9, %b9
      jvm.invokestatic @"t/Out"::@i(%r9) "(I)V" : (i32) -> ()
      %a10 = jvm.iconst -7
      %b10 = jvm.iconst 3
      %r10 = jvm.iushr %a10, %b10
      jvm.invokestatic @"t/Out"::@i(%r10) "(I)V" : (i32) -> ()
      %a11 = jvm.iconst 2147483647
      %b11 = jvm.iconst 1
      %r11 = jvm.iadd %a11, %b11
      jvm.invokestatic @"t/Out"::@i(%r11) "(I)V" : (i32) -> ()
      %a12 = jvm.iconst -2147483648
      %b12 = jvm.iconst -1
      %r12 = jvm.idiv %a12, %b12
      jvm.invokestatic @"t/Out"::@i(%r12) "(I)V" : (i32) -> ()
      %a13 = jvm.iconst 1
      %b13 = jvm.iconst 33
      %r13 = jvm.ishl %a13, %b13
      jvm.invokestatic @"t/Out"::@i(%r13) "(I)V" : (i32) -> ()
      %a14 = jvm.iconst -1
      %b14 = jvm.iconst 28
      %r14 = jvm.iushr %a14, %b14
      jvm.invokestatic @"t/Out"::@i(%r14) "(I)V" : (i32) -> ()
      %a15 = jvm.iconst -2147483648
      %r15 = jvm.ineg %a15
      jvm.invokestatic @"t/Out"::@i(%r15) "(I)V" : (i32) -> ()
      %a16 = jvm.iconst 5
      %r16 = jvm.ineg %a16
      jvm.invokestatic @"t/Out"::@i(%r16) "(I)V" : (i32) -> ()
      %a17 = jvm.lconst -9000000000
      %b17 = jvm.lconst 7
      %r17 = jvm.ladd %a17, %b17
      jvm.invokestatic @"t/Out"::@l(%r17) "(J)V" : (i64) -> ()
      %a18 = jvm.lconst -9000000000
      %b18 = jvm.lconst 7
      %r18 = jvm.lsub %a18, %b18
      jvm.invokestatic @"t/Out"::@l(%r18) "(J)V" : (i64) -> ()
      %a19 = jvm.lconst -9000000000
      %b19 = jvm.lconst 7
      %r19 = jvm.lmul %a19, %b19
      jvm.invokestatic @"t/Out"::@l(%r19) "(J)V" : (i64) -> ()
      %a20 = jvm.lconst -9000000000
      %b20 = jvm.lconst 7
      %r20 = jvm.ldiv %a20, %b20
      jvm.invokestatic @"t/Out"::@l(%r20) "(J)V" : (i64) -> ()
      %a21 = jvm.lconst -9000000000
      %b21 = jvm.lconst 7
      %r21 = jvm.lrem %a21, %b21
      jvm.invokestatic @"t/Out"::@l(%r21) "(J)V" : (i64) -> ()
      %a22 = jvm.lconst -9000000000
      %b22 = jvm.lconst 7
      %r22 = jvm.land %a22, %b22
      jvm.invokestatic @"t/Out"::@l(%r22) "(J)V" : (i64) -> ()
      %a23 = jvm.lconst -9000000000
      %b23 = jvm.lconst 7
      %r23 = jvm.lor %a23, %b23
      jvm.invokestatic @"t/Out"::@l(%r23) "(J)V" : (i64) -> ()
      %a24 = jvm.lconst -9000000000
      %b24 = jvm.lconst 7
      %r24 = jvm.lxor %a24, %b24
      jvm.invokestatic @"t/Out"::@l(%r24) "(J)V" : (i64) -> ()
      %a25 = jvm.lconst 9223372036854775807
      %b25 = jvm.lconst 2
      %r25 = jvm.lmul %a25, %b25
      jvm.invokestatic @"t/Out"::@l(%r25) "(J)V" : (i64) -> ()
      %a26 = jvm.lconst -9223372036854775808
      %b26 = jvm.lconst -1
      %r26 = jvm.ldiv %a26, %b26
      jvm.invokestatic @"t/Out"::@l(%r26) "(J)V" : (i64) -> ()
      %a27 = jvm.lconst -123456789012
      %b27 = jvm.iconst 65
      %r27 = jvm.lshl %a27, %b27
      jvm.invokestatic @"t/Out"::@l(%r27) "(J)V" : (i64) -> ()
      %a28 = jvm.lconst -123456789012
      %b28 = jvm.iconst 65
      %r28 = jvm.lshr %a28, %b28
      jvm.invokestatic @"t/Out"::@l(%r28) "(J)V" : (i64) -> ()
      %a29 = jvm.lconst -123456789012
      %b29 = jvm.iconst 65
      %r29 = jvm.lushr %a29, %b29
      jvm.invokestatic @"t/Out"::@l(%r29) "(J)V" : (i64) -> ()
      %a30 = jvm.lconst -9223372036854775808
      %r30 = jvm.lneg %a30
      jvm.invokestatic @"t/Out"::@l(%r30) "(J)V" : (i64) -> ()
      %a31 = jvm.lconst 42
      %r31 = jvm.lneg %a31
      jvm.invokestatic @"t/Out"::@l(%r31) "(J)V" : (i64) -> ()
      %a32 = jvm.fconst 7.5
      %b32 = jvm.fconst -2.0
      %r32 = jvm.fadd %a32, %b32
      jvm.invokestatic @"t/Out"::@f(%r32) "(F)V" : (f32) -> ()
      %a33 = jvm.fconst 7.5
      %b33 = jvm.fconst -2.0
      %r33 = jvm.fsub %a33, %b33
      jvm.invokestatic @"t/Out"::@f(%r33) "(F)V" : (f32) -> ()
      %a34 = jvm.fconst 7.5
      %b34 = jvm.fconst -2.0
      %r34 = jvm.fmul %a34, %b34
      jvm.invokestatic @"t/Out"::@f(%r34) "(F)V" : (f32) -> ()
      %a35 = jvm.fconst 7.5
      %b35 = jvm.fconst -2.0
      %r35 = jvm.fdiv %a35, %b35
      jvm.invokestatic @"t/Out"::@f(%r35) "(F)V" : (f32) -> ()
      %a36 = jvm.fconst 7.5
      %b36 = jvm.fconst -2.0
      %r36 = jvm.frem %a36, %b36
      jvm.invokestatic @"t/Out"::@f(%r36) "(F)V" : (f32) -> ()
      %a37 = jvm.fconst 1.0
      %b37 = jvm.fconst -0.0
      %r37 = jvm.fdiv %a37, %b37
      jvm.invokestatic @"t/Out"::@f(%r37) "(F)V" : (f32) -> ()
      %a38 = jvm.fconst 0x7FC00000
      %b38 = jvm.fconst 2.0
      %r38 = jvm.frem %a38, %b38
      jvm.invokestatic @"t/Out"::@f(%r38) "(F)V" : (f32) -> ()
      %a39 = jvm.fconst -0.0
      %r39 = jvm.fneg %a39
      jvm.invokestatic @"t/Out"::@f(%r39) "(F)V" : (f32) -> ()
      %a40 = jvm.fconst 3.25
      %r40 = jvm.fneg %a40
      jvm.invokestatic @"t/Out"::@f(%r40) "(F)V" : (f32) -> ()
      %a41 = jvm.dconst -7.5
      %b41 = jvm.dconst 2.0
      %r41 = jvm.dadd %a41, %b41
      jvm.invokestatic @"t/Out"::@d(%r41) "(D)V" : (f64) -> ()
      %a42 = jvm.dconst -7.5
      %b42 = jvm.dconst 2.0
      %r42 = jvm.dsub %a42, %b42
      jvm.invokestatic @"t/Out"::@d(%r42) "(D)V" : (f64) -> ()
      %a43 = jvm.dconst -7.5
      %b43 = jvm.dconst 2.0
      %r43 = jvm.dmul %a43, %b43
      jvm.invokestatic @"t/Out"::@d(%r43) "(D)V" : (f64) -> ()
      %a44 = jvm.dconst -7.5
      %b44 = jvm.dconst 2.0
      %r44 = jvm.ddiv %a44, %b44
      jvm.invokestatic @"t/Out"::@d(%r44) "(D)V" : (f64) -> ()
      %a45 = jvm.dconst -7.5
      %b45 = jvm.dconst 2.0
      %r45 = jvm.drem %a45, %b45
      jvm.invokestatic @"t/Out"::@d(%r45) "(D)V" : (f64) -> ()
      %a46 = jvm.dconst -1.0
      %b46 = jvm.dconst 0.0
      %r46 = jvm.ddiv %a46, %b46
      jvm.invokestatic @"t/Out"::@d(%r46) "(D)V" : (f64) -> ()
      %a47 = jvm.dconst 0x7FF0000000000000
      %b47 = jvm.dconst 1.0
      %r47 = jvm.drem %a47, %b47
      jvm.invokestatic @"t/Out"::@d(%r47) "(D)V" : (f64) -> ()
      %a48 = jvm.dconst -0.0
      %r48 = jvm.dneg %a48
      jvm.invokestatic @"t/Out"::@d(%r48) "(D)V" : (f64) -> ()
      %a49 = jvm.dconst 0.1
      %r49 = jvm.dneg %a49
      jvm.invokestatic @"t/Out"::@d(%r49) "(D)V" : (f64) -> ()
      %a50 = jvm.iconst -5
      %r50 = jvm.i2l %a50
      jvm.invokestatic @"t/Out"::@l(%r50) "(J)V" : (i64) -> ()
      %a51 = jvm.iconst 16777217
      %r51 = jvm.i2f %a51
      jvm.invokestatic @"t/Out"::@f(%r51) "(F)V" : (f32) -> ()
      %a52 = jvm.iconst -2147483648
      %r52 = jvm.i2d %a52
      jvm.invokestatic @"t/Out"::@d(%r52) "(D)V" : (f64) -> ()
      %a53 = jvm.lconst 4294967297
      %r53 = jvm.l2i %a53
      jvm.invokestatic @"t/Out"::@i(%r53) "(I)V" : (i32) -> ()
      %a54 = jvm.lconst 9007199254740993
      %r54 = jvm.l2f %a54
      jvm.invokestatic @"t/Out"::@f(%r54) "(F)V" : (f32) -> ()
      %a55 = jvm.lconst 9007199254740993
      %r55 = jvm.l2d %a55
      jvm.invokestatic @"t/Out"::@d(%r55) "(D)V" : (f64) -> ()
      %a56 = jvm.fconst 0x7FC00000
      %r56 = jvm.f2i %a56
      jvm.invokestatic @"t/Out"::@i(%r56) "(I)V" : (i32) -> ()
      %a57 = jvm.fconst -3.99
      %r57 = jvm.f2i %a57
      jvm.invokestatic @"t/Out"::@i(%r57) "(I)V" : (i32) -> ()
      %a58 = jvm.fconst 0x7F800000
      %r58 = jvm.f2l %a58
      jvm.invokestatic @"t/Out"::@l(%r58) "(J)V" : (i64) -> ()
      %a59 = jvm.fconst 0.1
      %r59 = jvm.f2d %a59
      jvm.invokestatic @"t/Out"::@d(%r59) "(D)V" : (f64) -> ()
      %a60 = jvm.dconst 10000000000.0
      %r60 = jvm.d2i %a60
      jvm.invokestatic @"t/Out"::@i(%r60) "(I)V" : (i32) -> ()
      %a61 = jvm.dconst -1.0e+19
      %r61 = jvm.d2l %a61
      jvm.invokestatic @"t/Out"::@l(%r61) "(J)V" : (i64) -> ()
      %a62 = jvm.dconst 0x7FF8000000000000
      %r62 = jvm.d2l %a62
      jvm.invokestatic @"t/Out"::@l(%r62) "(J)V" : (i64) -> ()
      %a63 = jvm.dconst 0.1
      %r63 = jvm.d2f %a63
      jvm.invokestatic @"t/Out"::@f(%r63) "(F)V" : (f32) -> ()
      %a64 = jvm.iconst 200
      %r64 = jvm.i2b %a64
      jvm.invokestatic @"t/Out"::@i(%r64) "(I)V" : (i32) -> ()
      %a65 = jvm.iconst -1
      %r65 = jvm.i2c %a65
      jvm.invokestatic @"t/Out"::@i(%r65) "(I)V" : (i32) -> ()
      %a66 = jvm.iconst 40000
      %r66 = jvm.i2s %a66
      jvm.invokestatic @"t/Out"::@i(%r66) "(I)V" : (i32) -> ()
      %a67 = jvm.lconst 1
      %b67 = jvm.lconst 2
      %r67 = jvm.lcmp %a67, %b67
      jvm.invokestatic @"t/Out"::@i(%r67) "(I)V" : (i32) -> ()
      %a68 = jvm.lconst 2
      %b68 = jvm.lconst 2
      %r68 = jvm.lcmp %a68, %b68
      jvm.invokestatic @"t/Out"::@i(%r68) "(I)V" : (i32) -> ()
      %a69 = jvm.lconst 3
      %b69 = jvm.lconst 2
      %r69 = jvm.lcmp %a69, %b69
      jvm.invokestatic @"t/Out"::@i(%r69) "(I)V" : (i32) -> ()
      %a70 = jvm.fconst 1.0
      %b70 = jvm.fconst 2.0
      %r70 = jvm.fcmpl %a70, %b70
      jvm.invokestatic @"t/Out"::@i(%r70) "(I)V" : (i32) -> ()
      %a71 = jvm.fconst 2.0
      %b71 = jvm.fconst 2.0
      %r71 = jvm.fcmpl %a71, %b71
      jvm.invokestatic @"t/Out"::@i(%r71) "(I)V" : (i32) -> ()
      %a72 = jvm.fconst -0.0
      %b72 = jvm.fconst 0.0
      %r72 = jvm.fcmpl %a72, %b72
      jvm.invokestatic @"t/Out"::@i(%r72) "(I)V" : (i32) -> ()
      %a73 = jvm.fconst 0x7FC00000
      %b73 = jvm.fconst 1.0
      %r73 = jvm.fcmpl %a73, %b73
      jvm.invokestatic @"t/Out"::@i(%r73) "(I)V" : (i32) -> ()
      %a74 = jvm.fconst 1.0
      %b74 = jvm.fconst 2.0
      %r74 = jvm.fcmpg %a74, %b74
      jvm.invokestatic @"t/Out"::@i(%r74) "(I)V" : (i32) -> ()
      %a75 = jvm.fconst 2.0
      %b75 = jvm.fconst 2.0
      %r75 = jvm.fcmpg %a75, %b75
      jvm.invokestatic @"t/Out"::@i(%r75) "(I)V" : (i32) -> ()
      %a76 = jvm.fconst -0.0
      %b76 = jvm.fconst 0.0
      %r76 = jvm.fcmpg %a76, %b76
      jvm.invokestatic @"t/Out"::@i(%r76) "(I)V" : (i32) -> ()
      %a77 = jvm.fconst 0x7FC00000
      %b77 = jvm.fconst 1.0
      %r77 = jvm.fcmpg %a77, %b77
      jvm.invokestatic @"t/Out"::@i(%r77) "(I)V" : (i32) -> ()
      %a78 = jvm.dconst 3.0
      %b78 = jvm.dconst 2.0
      %r78 = jvm.dcmpl %a78, %b78
      jvm.invokestatic @"t/Out"::@i(%r78) "(I)V" : (i32) -> ()
      %a79 = jvm.dconst 0x7FF8000000000000
      %b79 = jvm.dconst 0x7FF8000000000000
      %r79 = jvm.dcmpl %a79, %b79
      jvm.invokestatic @"t/Out"::@i(%r79) "(I)V" : (i32) -> ()
      %a80 = jvm.dconst 3.0
      %b80 = jvm.dconst 2.0
      %r80 = jvm.dcmpg %a80, %b80
      jvm.invokestatic @"t/Out"::@i(%r80) "(I)V" : (i32) -> ()
      %a81 = jvm.dconst 0x7FF8000000000000
      %b81 = jvm.dconst 0x7FF8000000000000
      %r81 = jvm.dcmpg %a81, %b81
      jvm.invokestatic @"t/Out"::@i(%r81) "(I)V" : (i32) -> ()
      %end = jvm.ldc_string "end"
      jvm.invokestatic @"t/Out"::@s(%end) "(Ljava/lang/String;)V" : (!jvm.ref<"java/lang/String">) -> ()
      jvm.return
    }
  }
}
