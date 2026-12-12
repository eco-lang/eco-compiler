// Every constant op and the encodings the emitter picks for them (iconst_<n>, bipush, sipush, ldc;
// lconst_<n>, the 16-bit `iconst + i2l` idiom, ldc2_w; fconst_<n>/dconst_<n> only for exact bit
// patterns, so -0.0 goes through the pool; NaN payloads kept), ldc of String (NUL and a
// supplementary character: modified UTF-8), Class (a class and arrays), MethodHandle (static
// method, static field getter, constructor, interface static method with `itf`) and MethodType,
// aconst_null, and a static field set by <clinit>.
//
// RUN: %tool %s -o %t/1.mlir && %tool %t/1.mlir -o %t/2.mlir && cmp %t/1.mlir %t/2.mlir
// RUN: %tool %s --mlir-print-op-generic -o %t/g.mlir && %tool %t/g.mlir -o %t/3.mlir && cmp %t/1.mlir %t/3.mlir
// RUN: %tool %s --emit=jar -o %t/a.jar && %java -jar %t/a.jar | %FileCheck %s
// RUN: %tool %s --emit=classes -o %t/classes && %javap -c -p %t/classes/t/Main.class | %FileCheck %s --check-prefix=CODE
//
// CHECK: -1
// CHECK-NEXT: 0
// CHECK-NEXT: 5
// CHECK-NEXT: 6
// CHECK-NEXT: -128
// CHECK-NEXT: 128
// CHECK-NEXT: -32768
// CHECK-NEXT: 32768
// CHECK-NEXT: -2147483648
// CHECK-NEXT: 0
// CHECK-NEXT: 1
// CHECK-NEXT: -2
// CHECK-NEXT: 32767
// CHECK-NEXT: 32768
// CHECK-NEXT: 9223372036854775807
// CHECK-NEXT: 2.0
// CHECK-NEXT: -0.0
// CHECK-NEXT: NaN
// CHECK-NEXT: 1.0
// CHECK-NEXT: -0.0
// CHECK-NEXT: 2147483647
// CHECK-NEXT: 0.1
// CHECK-NEXT: null
// CHECK-NEXT: 5
// CHECK-NEXT: 128512
// CHECK-NEXT: 0
// CHECK-NEXT: [J
// CHECK-NEXT: [Ljava.lang.String;
// CHECK-NEXT: java.lang.String
// CHECK-NEXT: 42
// CHECK-NEXT: 99
// CHECK-NEXT: built
// CHECK-NEXT: []
// CHECK-NEXT: (long,long)long
//
// CODE-LABEL: public static void main(java.lang.String[]);
// CODE: iconst_m1
// CODE: iconst_0
// CODE: iconst_5
// CODE: bipush        6
// CODE: bipush        -128
// CODE: sipush        128
// CODE: sipush        -32768
// CODE: ldc           #{{[0-9]+}}{{ +}}// int 32768
// CODE: ldc           #{{[0-9]+}}{{ +}}// int -2147483648
// CODE: lconst_0
// CODE: lconst_1
// CODE: bipush        -2
// CODE-NEXT: i2l
// CODE: sipush        32767
// CODE-NEXT: i2l
// CODE: ldc2_w        #{{[0-9]+}}{{ +}}// long 32768l
// CODE: ldc2_w        #{{[0-9]+}}{{ +}}// long 9223372036854775807l
// CODE: fconst_2
// CODE: ldc           #{{[0-9]+}}{{ +}}// float -0.0f
// CODE: ldc           #{{[0-9]+}}{{ +}}// float NaNf
// CODE: dconst_1
// CODE: ldc2_w        #{{[0-9]+}}{{ +}}// double -0.0d
// CODE: ldc2_w        #{{[0-9]+}}{{ +}}// double 0.1d
// CODE: aconst_null
// CODE: ldc           #{{[0-9]+}}{{ +}}// class "[J"
// CODE: ldc           #{{[0-9]+}}{{ +}}// MethodHandle REF_invokeStatic t/Main.add:(JJ)J
// CODE: ldc           #{{[0-9]+}}{{ +}}// MethodHandle REF_getStatic t/Main.k:J
// CODE: ldc           #{{[0-9]+}}{{ +}}// MethodHandle REF_newInvokeSpecial java/lang/StringBuilder."<init>":(Ljava/lang/String;)V
// CODE: ldc           #{{[0-9]+}}{{ +}}// MethodHandle REF_invokeStatic java/util/List.of:()Ljava/util/List;
// CODE: ldc           #{{[0-9]+}}{{ +}}// MethodType (JJ)J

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
    jvm.field @k : "J" access public|static
    jvm.method @"<clinit>" "()V" access static stack locals [] {
      %v = jvm.lconst 99
      jvm.putstatic %v, @"t/Main"::@k "J" : i64
      jvm.return
    }
    jvm.method @add "(JJ)J" access public|static stack locals [i64, i64] {
      %a = jvm.load 0 : i64
      %b = jvm.load 1 : i64
      %s = jvm.ladd %a, %b
      jvm.return %s : i64
    }
    jvm.method @main "([Ljava/lang/String;)V" access public|static stack
        locals [!jvm.array<!jvm.ref<"java/lang/String">>] {
      %i1 = jvm.iconst -1
      jvm.invokestatic @"t/Out"::@i(%i1) "(I)V" : (i32) -> ()
      %i2 = jvm.iconst 0
      jvm.invokestatic @"t/Out"::@i(%i2) "(I)V" : (i32) -> ()
      %i3 = jvm.iconst 5
      jvm.invokestatic @"t/Out"::@i(%i3) "(I)V" : (i32) -> ()
      %i4 = jvm.iconst 6
      jvm.invokestatic @"t/Out"::@i(%i4) "(I)V" : (i32) -> ()
      %i5 = jvm.iconst -128
      jvm.invokestatic @"t/Out"::@i(%i5) "(I)V" : (i32) -> ()
      %i6 = jvm.iconst 128
      jvm.invokestatic @"t/Out"::@i(%i6) "(I)V" : (i32) -> ()
      %i7 = jvm.iconst -32768
      jvm.invokestatic @"t/Out"::@i(%i7) "(I)V" : (i32) -> ()
      %i8 = jvm.iconst 32768
      jvm.invokestatic @"t/Out"::@i(%i8) "(I)V" : (i32) -> ()
      %i9 = jvm.iconst -2147483648
      jvm.invokestatic @"t/Out"::@i(%i9) "(I)V" : (i32) -> ()
      %l1 = jvm.lconst 0
      jvm.invokestatic @"t/Out"::@l(%l1) "(J)V" : (i64) -> ()
      %l2 = jvm.lconst 1
      jvm.invokestatic @"t/Out"::@l(%l2) "(J)V" : (i64) -> ()
      %l3 = jvm.lconst -2
      jvm.invokestatic @"t/Out"::@l(%l3) "(J)V" : (i64) -> ()
      %l4 = jvm.lconst 32767
      jvm.invokestatic @"t/Out"::@l(%l4) "(J)V" : (i64) -> ()
      %l5 = jvm.lconst 32768
      jvm.invokestatic @"t/Out"::@l(%l5) "(J)V" : (i64) -> ()
      %l6 = jvm.lconst 9223372036854775807
      jvm.invokestatic @"t/Out"::@l(%l6) "(J)V" : (i64) -> ()
      %f1 = jvm.fconst 2.0
      jvm.invokestatic @"t/Out"::@f(%f1) "(F)V" : (f32) -> ()
      %f2 = jvm.fconst -0.0
      jvm.invokestatic @"t/Out"::@f(%f2) "(F)V" : (f32) -> ()
      %f3 = jvm.fconst 0x7FC00001
      jvm.invokestatic @"t/Out"::@f(%f3) "(F)V" : (f32) -> ()
      %d1 = jvm.dconst 1.0
      jvm.invokestatic @"t/Out"::@d(%d1) "(D)V" : (f64) -> ()
      %d2 = jvm.dconst -0.0
      jvm.invokestatic @"t/Out"::@d(%d2) "(D)V" : (f64) -> ()
      // The NaN payload survives: floatToRawIntBits of the pool constant.
      %f4 = jvm.fconst 0x7FFFFFFF
      %fb = jvm.invokestatic @"java/lang/Float"::@floatToRawIntBits(%f4) "(F)I" : (f32) -> i32
      jvm.invokestatic @"t/Out"::@i(%fb) "(I)V" : (i32) -> ()
      %d3 = jvm.dconst 0.1
      jvm.invokestatic @"t/Out"::@d(%d3) "(D)V" : (f64) -> ()
      %null = jvm.aconst_null : !jvm.ref<"java/lang/Object">
      jvm.invokestatic @"t/Out"::@o(%null) "(Ljava/lang/Object;)V" : (!jvm.ref<"java/lang/Object">) -> ()
      // "a", NUL, "b", U+1F600: 5 UTF-16 units; the code point at 3; the NUL.
      %s1 = jvm.ldc_string "a\00b\F0\9F\98\80"
      %n1 = jvm.invokevirtual @"java/lang/String"::@length(%s1) "()I" : (!jvm.ref<"java/lang/String">) -> i32
      jvm.invokestatic @"t/Out"::@i(%n1) "(I)V" : (i32) -> ()
      %s2 = jvm.ldc_string "a\00b\F0\9F\98\80"
      %k3 = jvm.iconst 3
      %cp = jvm.invokevirtual @"java/lang/String"::@codePointAt(%s2, %k3) "(I)I" : (!jvm.ref<"java/lang/String">, i32) -> i32
      jvm.invokestatic @"t/Out"::@i(%cp) "(I)V" : (i32) -> ()
      %s3 = jvm.ldc_string "a\00b\F0\9F\98\80"
      %k1 = jvm.iconst 1
      %nul = jvm.invokevirtual @"java/lang/String"::@charAt(%s3, %k1) "(I)C" : (!jvm.ref<"java/lang/String">, i32) -> i32
      jvm.invokestatic @"t/Out"::@i(%nul) "(I)V" : (i32) -> ()
      %c1 = jvm.ldc_class !jvm.array<i64>
      %cn1 = jvm.invokevirtual @"java/lang/Class"::@getName(%c1) "()Ljava/lang/String;" : (!jvm.ref<"java/lang/Class">) -> !jvm.ref<"java/lang/String">
      jvm.invokestatic @"t/Out"::@s(%cn1) "(Ljava/lang/String;)V" : (!jvm.ref<"java/lang/String">) -> ()
      %c2 = jvm.ldc_class !jvm.array<!jvm.ref<"java/lang/String">>
      %cn2 = jvm.invokevirtual @"java/lang/Class"::@getName(%c2) "()Ljava/lang/String;" : (!jvm.ref<"java/lang/Class">) -> !jvm.ref<"java/lang/String">
      jvm.invokestatic @"t/Out"::@s(%cn2) "(Ljava/lang/String;)V" : (!jvm.ref<"java/lang/String">) -> ()
      %c3 = jvm.ldc_class !jvm.ref<"java/lang/String">
      %cn3 = jvm.invokevirtual @"java/lang/Class"::@getName(%c3) "()Ljava/lang/String;" : (!jvm.ref<"java/lang/Class">) -> !jvm.ref<"java/lang/String">
      jvm.invokestatic @"t/Out"::@s(%cn3) "(Ljava/lang/String;)V" : (!jvm.ref<"java/lang/String">) -> ()
      // MethodHandles, called with the signature-polymorphic invokeExact.
      %h1 = jvm.ldc_mh invokestatic @"t/Main"::@add "(JJ)J"
      %a = jvm.lconst 40
      %b = jvm.lconst 2
      %r1 = jvm.invokevirtual @"java/lang/invoke/MethodHandle"::@invokeExact(%h1, %a, %b) "(JJ)J"
          : (!jvm.ref<"java/lang/invoke/MethodHandle">, i64, i64) -> i64
      jvm.invokestatic @"t/Out"::@l(%r1) "(J)V" : (i64) -> ()
      %h2 = jvm.ldc_mh getstatic @"t/Main"::@k "J"
      %r2 = jvm.invokevirtual @"java/lang/invoke/MethodHandle"::@invokeExact(%h2) "()J"
          : (!jvm.ref<"java/lang/invoke/MethodHandle">) -> i64
      jvm.invokestatic @"t/Out"::@l(%r2) "(J)V" : (i64) -> ()
      %h3 = jvm.ldc_mh newinvokespecial @"java/lang/StringBuilder"::@"<init>" "(Ljava/lang/String;)V"
      %bs = jvm.ldc_string "built"
      %r3 = jvm.invokevirtual @"java/lang/invoke/MethodHandle"::@invokeExact(%h3, %bs) "(Ljava/lang/String;)Ljava/lang/StringBuilder;"
          : (!jvm.ref<"java/lang/invoke/MethodHandle">, !jvm.ref<"java/lang/String">) -> !jvm.ref<"java/lang/StringBuilder">
      %r3s = jvm.invokevirtual @"java/lang/StringBuilder"::@toString(%r3) "()Ljava/lang/String;"
          : (!jvm.ref<"java/lang/StringBuilder">) -> !jvm.ref<"java/lang/String">
      jvm.invokestatic @"t/Out"::@s(%r3s) "(Ljava/lang/String;)V" : (!jvm.ref<"java/lang/String">) -> ()
      %h4 = jvm.ldc_mh invokestatic @"java/util/List"::@of "()Ljava/util/List;" itf
      %r4 = jvm.invokevirtual @"java/lang/invoke/MethodHandle"::@invokeExact(%h4) "()Ljava/util/List;"
          : (!jvm.ref<"java/lang/invoke/MethodHandle">) -> !jvm.ref<"java/util/List">
      jvm.invokestatic @"t/Out"::@o(%r4) "(Ljava/lang/Object;)V" : (!jvm.ref<"java/util/List">) -> ()
      %mt = jvm.ldc_mt "(JJ)J"
      jvm.invokestatic @"t/Out"::@o(%mt) "(Ljava/lang/Object;)V" : (!jvm.ref<"java/lang/invoke/MethodType">) -> ()
      jvm.return
    }
  }
}
