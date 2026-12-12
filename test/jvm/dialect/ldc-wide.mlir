// ldc versus ldc_w: 130 distinct long constants fill 260 pool slots, so the String and int
// constants after them get indices above 255 and the emitter writes ldc_w (the choice the bridge's
// byte identity depends on: the pool order follows the op order).
//
// RUN: %tool %s -o %t/1.mlir && %tool %t/1.mlir -o %t/2.mlir && cmp %t/1.mlir %t/2.mlir
// RUN: %tool %s --emit=jar -o %t/a.jar && %java -jar %t/a.jar | %FileCheck %s
// RUN: %tool %s --emit=classes -o %t/classes && %javap -c -p %t/classes/t/Main.class | %FileCheck %s --check-prefix=CODE
//
// CHECK: before
// CHECK-NEXT: after
// CHECK-NEXT: 100000
//
// CODE-LABEL: public static void main(java.lang.String[]);
// CODE: ldc           #{{[0-9]+}}{{ +}}// String before
// CODE: ldc2_w        #{{[0-9]+}}{{ +}}// long 1000000000000l
// CODE: ldc_w         #{{[0-9]+}}{{ +}}// String after
// CODE: ldc_w         #{{[0-9]+}}{{ +}}// int 100000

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
    jvm.method @main "([Ljava/lang/String;)V" access public|static stack
        locals [!jvm.array<!jvm.ref<"java/lang/String">>] {
      %b = jvm.ldc_string "before"
      jvm.invokestatic @"t/Out"::@s(%b) "(Ljava/lang/String;)V" : (!jvm.ref<"java/lang/String">) -> ()
      %c0 = jvm.lconst 1000000000000
      jvm.pop %c0 : i64
      %c1 = jvm.lconst 1000000000001
      jvm.pop %c1 : i64
      %c2 = jvm.lconst 1000000000002
      jvm.pop %c2 : i64
      %c3 = jvm.lconst 1000000000003
      jvm.pop %c3 : i64
      %c4 = jvm.lconst 1000000000004
      jvm.pop %c4 : i64
      %c5 = jvm.lconst 1000000000005
      jvm.pop %c5 : i64
      %c6 = jvm.lconst 1000000000006
      jvm.pop %c6 : i64
      %c7 = jvm.lconst 1000000000007
      jvm.pop %c7 : i64
      %c8 = jvm.lconst 1000000000008
      jvm.pop %c8 : i64
      %c9 = jvm.lconst 1000000000009
      jvm.pop %c9 : i64
      %c10 = jvm.lconst 1000000000010
      jvm.pop %c10 : i64
      %c11 = jvm.lconst 1000000000011
      jvm.pop %c11 : i64
      %c12 = jvm.lconst 1000000000012
      jvm.pop %c12 : i64
      %c13 = jvm.lconst 1000000000013
      jvm.pop %c13 : i64
      %c14 = jvm.lconst 1000000000014
      jvm.pop %c14 : i64
      %c15 = jvm.lconst 1000000000015
      jvm.pop %c15 : i64
      %c16 = jvm.lconst 1000000000016
      jvm.pop %c16 : i64
      %c17 = jvm.lconst 1000000000017
      jvm.pop %c17 : i64
      %c18 = jvm.lconst 1000000000018
      jvm.pop %c18 : i64
      %c19 = jvm.lconst 1000000000019
      jvm.pop %c19 : i64
      %c20 = jvm.lconst 1000000000020
      jvm.pop %c20 : i64
      %c21 = jvm.lconst 1000000000021
      jvm.pop %c21 : i64
      %c22 = jvm.lconst 1000000000022
      jvm.pop %c22 : i64
      %c23 = jvm.lconst 1000000000023
      jvm.pop %c23 : i64
      %c24 = jvm.lconst 1000000000024
      jvm.pop %c24 : i64
      %c25 = jvm.lconst 1000000000025
      jvm.pop %c25 : i64
      %c26 = jvm.lconst 1000000000026
      jvm.pop %c26 : i64
      %c27 = jvm.lconst 1000000000027
      jvm.pop %c27 : i64
      %c28 = jvm.lconst 1000000000028
      jvm.pop %c28 : i64
      %c29 = jvm.lconst 1000000000029
      jvm.pop %c29 : i64
      %c30 = jvm.lconst 1000000000030
      jvm.pop %c30 : i64
      %c31 = jvm.lconst 1000000000031
      jvm.pop %c31 : i64
      %c32 = jvm.lconst 1000000000032
      jvm.pop %c32 : i64
      %c33 = jvm.lconst 1000000000033
      jvm.pop %c33 : i64
      %c34 = jvm.lconst 1000000000034
      jvm.pop %c34 : i64
      %c35 = jvm.lconst 1000000000035
      jvm.pop %c35 : i64
      %c36 = jvm.lconst 1000000000036
      jvm.pop %c36 : i64
      %c37 = jvm.lconst 1000000000037
      jvm.pop %c37 : i64
      %c38 = jvm.lconst 1000000000038
      jvm.pop %c38 : i64
      %c39 = jvm.lconst 1000000000039
      jvm.pop %c39 : i64
      %c40 = jvm.lconst 1000000000040
      jvm.pop %c40 : i64
      %c41 = jvm.lconst 1000000000041
      jvm.pop %c41 : i64
      %c42 = jvm.lconst 1000000000042
      jvm.pop %c42 : i64
      %c43 = jvm.lconst 1000000000043
      jvm.pop %c43 : i64
      %c44 = jvm.lconst 1000000000044
      jvm.pop %c44 : i64
      %c45 = jvm.lconst 1000000000045
      jvm.pop %c45 : i64
      %c46 = jvm.lconst 1000000000046
      jvm.pop %c46 : i64
      %c47 = jvm.lconst 1000000000047
      jvm.pop %c47 : i64
      %c48 = jvm.lconst 1000000000048
      jvm.pop %c48 : i64
      %c49 = jvm.lconst 1000000000049
      jvm.pop %c49 : i64
      %c50 = jvm.lconst 1000000000050
      jvm.pop %c50 : i64
      %c51 = jvm.lconst 1000000000051
      jvm.pop %c51 : i64
      %c52 = jvm.lconst 1000000000052
      jvm.pop %c52 : i64
      %c53 = jvm.lconst 1000000000053
      jvm.pop %c53 : i64
      %c54 = jvm.lconst 1000000000054
      jvm.pop %c54 : i64
      %c55 = jvm.lconst 1000000000055
      jvm.pop %c55 : i64
      %c56 = jvm.lconst 1000000000056
      jvm.pop %c56 : i64
      %c57 = jvm.lconst 1000000000057
      jvm.pop %c57 : i64
      %c58 = jvm.lconst 1000000000058
      jvm.pop %c58 : i64
      %c59 = jvm.lconst 1000000000059
      jvm.pop %c59 : i64
      %c60 = jvm.lconst 1000000000060
      jvm.pop %c60 : i64
      %c61 = jvm.lconst 1000000000061
      jvm.pop %c61 : i64
      %c62 = jvm.lconst 1000000000062
      jvm.pop %c62 : i64
      %c63 = jvm.lconst 1000000000063
      jvm.pop %c63 : i64
      %c64 = jvm.lconst 1000000000064
      jvm.pop %c64 : i64
      %c65 = jvm.lconst 1000000000065
      jvm.pop %c65 : i64
      %c66 = jvm.lconst 1000000000066
      jvm.pop %c66 : i64
      %c67 = jvm.lconst 1000000000067
      jvm.pop %c67 : i64
      %c68 = jvm.lconst 1000000000068
      jvm.pop %c68 : i64
      %c69 = jvm.lconst 1000000000069
      jvm.pop %c69 : i64
      %c70 = jvm.lconst 1000000000070
      jvm.pop %c70 : i64
      %c71 = jvm.lconst 1000000000071
      jvm.pop %c71 : i64
      %c72 = jvm.lconst 1000000000072
      jvm.pop %c72 : i64
      %c73 = jvm.lconst 1000000000073
      jvm.pop %c73 : i64
      %c74 = jvm.lconst 1000000000074
      jvm.pop %c74 : i64
      %c75 = jvm.lconst 1000000000075
      jvm.pop %c75 : i64
      %c76 = jvm.lconst 1000000000076
      jvm.pop %c76 : i64
      %c77 = jvm.lconst 1000000000077
      jvm.pop %c77 : i64
      %c78 = jvm.lconst 1000000000078
      jvm.pop %c78 : i64
      %c79 = jvm.lconst 1000000000079
      jvm.pop %c79 : i64
      %c80 = jvm.lconst 1000000000080
      jvm.pop %c80 : i64
      %c81 = jvm.lconst 1000000000081
      jvm.pop %c81 : i64
      %c82 = jvm.lconst 1000000000082
      jvm.pop %c82 : i64
      %c83 = jvm.lconst 1000000000083
      jvm.pop %c83 : i64
      %c84 = jvm.lconst 1000000000084
      jvm.pop %c84 : i64
      %c85 = jvm.lconst 1000000000085
      jvm.pop %c85 : i64
      %c86 = jvm.lconst 1000000000086
      jvm.pop %c86 : i64
      %c87 = jvm.lconst 1000000000087
      jvm.pop %c87 : i64
      %c88 = jvm.lconst 1000000000088
      jvm.pop %c88 : i64
      %c89 = jvm.lconst 1000000000089
      jvm.pop %c89 : i64
      %c90 = jvm.lconst 1000000000090
      jvm.pop %c90 : i64
      %c91 = jvm.lconst 1000000000091
      jvm.pop %c91 : i64
      %c92 = jvm.lconst 1000000000092
      jvm.pop %c92 : i64
      %c93 = jvm.lconst 1000000000093
      jvm.pop %c93 : i64
      %c94 = jvm.lconst 1000000000094
      jvm.pop %c94 : i64
      %c95 = jvm.lconst 1000000000095
      jvm.pop %c95 : i64
      %c96 = jvm.lconst 1000000000096
      jvm.pop %c96 : i64
      %c97 = jvm.lconst 1000000000097
      jvm.pop %c97 : i64
      %c98 = jvm.lconst 1000000000098
      jvm.pop %c98 : i64
      %c99 = jvm.lconst 1000000000099
      jvm.pop %c99 : i64
      %c100 = jvm.lconst 1000000000100
      jvm.pop %c100 : i64
      %c101 = jvm.lconst 1000000000101
      jvm.pop %c101 : i64
      %c102 = jvm.lconst 1000000000102
      jvm.pop %c102 : i64
      %c103 = jvm.lconst 1000000000103
      jvm.pop %c103 : i64
      %c104 = jvm.lconst 1000000000104
      jvm.pop %c104 : i64
      %c105 = jvm.lconst 1000000000105
      jvm.pop %c105 : i64
      %c106 = jvm.lconst 1000000000106
      jvm.pop %c106 : i64
      %c107 = jvm.lconst 1000000000107
      jvm.pop %c107 : i64
      %c108 = jvm.lconst 1000000000108
      jvm.pop %c108 : i64
      %c109 = jvm.lconst 1000000000109
      jvm.pop %c109 : i64
      %c110 = jvm.lconst 1000000000110
      jvm.pop %c110 : i64
      %c111 = jvm.lconst 1000000000111
      jvm.pop %c111 : i64
      %c112 = jvm.lconst 1000000000112
      jvm.pop %c112 : i64
      %c113 = jvm.lconst 1000000000113
      jvm.pop %c113 : i64
      %c114 = jvm.lconst 1000000000114
      jvm.pop %c114 : i64
      %c115 = jvm.lconst 1000000000115
      jvm.pop %c115 : i64
      %c116 = jvm.lconst 1000000000116
      jvm.pop %c116 : i64
      %c117 = jvm.lconst 1000000000117
      jvm.pop %c117 : i64
      %c118 = jvm.lconst 1000000000118
      jvm.pop %c118 : i64
      %c119 = jvm.lconst 1000000000119
      jvm.pop %c119 : i64
      %c120 = jvm.lconst 1000000000120
      jvm.pop %c120 : i64
      %c121 = jvm.lconst 1000000000121
      jvm.pop %c121 : i64
      %c122 = jvm.lconst 1000000000122
      jvm.pop %c122 : i64
      %c123 = jvm.lconst 1000000000123
      jvm.pop %c123 : i64
      %c124 = jvm.lconst 1000000000124
      jvm.pop %c124 : i64
      %c125 = jvm.lconst 1000000000125
      jvm.pop %c125 : i64
      %c126 = jvm.lconst 1000000000126
      jvm.pop %c126 : i64
      %c127 = jvm.lconst 1000000000127
      jvm.pop %c127 : i64
      %c128 = jvm.lconst 1000000000128
      jvm.pop %c128 : i64
      %c129 = jvm.lconst 1000000000129
      jvm.pop %c129 : i64
      %a = jvm.ldc_string "after"
      jvm.invokestatic @"t/Out"::@s(%a) "(Ljava/lang/String;)V" : (!jvm.ref<"java/lang/String">) -> ()
      %n = jvm.iconst 100000
      jvm.invokestatic @"t/Out"::@i(%n) "(I)V" : (i32) -> ()
      jvm.return
    }
  }
}
