// eco-jvmc takes jvm-dialect input (plans/jvm-phase3-03 item 4): a module whose top level holds
// jvm.class ops continues the pipeline after the conversion (jvm-peephole, jvm-stackify, the
// emitter; a stack-form method passes through unchanged), with the jar's Main-Class from
// `jvm.main_class`; --emit=jvm-stack-mlir and --emit=jvm-mlir print it; --emit=classes writes class
// files; an SSA-form module is stackified (plans/jvm-phase3-05, condition 2: eco-jvmc continues
// from SSA-form jvm input); --emit-map needs eco input.
//
// RUN: %eco-jvmc %s -o %t/a.jar && %java -jar %t/a.jar | %FileCheck %s
// RUN: %eco-jvmc %s --emit=classes -o %t/classes && %java -cp %t/classes t.Main | %FileCheck %s
// RUN: %eco-jvmc %s --emit=jvm-stack-mlir -o - | %FileCheck %s --check-prefix=PRINT
// RUN: %eco-jvmc %S/ssa-form.mlir -o %t/b.jar
// RUN: %eco-jvmc %S/ssa-form.mlir --emit=jvm-stack-mlir -o - 2>&1 | %FileCheck %s --check-prefix=SSAPRINT
// RUN: not %eco-jvmc %s -o %t/c.jar --emit-map %t/c.map 2>&1 | %FileCheck %s --check-prefix=MAP
//
// CHECK: hello from jvm input
// PRINT: module attributes {jvm.main_class = "t/Main"} {
// PRINT: jvm.method @main "([Ljava/lang/String;)V" access public|static stack
// SSAPRINT: jvm.method @"<init>" "(J)V" access public stack
// SSAPRINT: jvm.invokespecial_init
// SSAPRINT: jvm.putfield
// MAP: --emit-map needs an eco-dialect input

module attributes {jvm.main_class = "t/Main"} {
  jvm.class @"t/Main" extends "java/lang/Object" access public|final|super {
    jvm.method @main "([Ljava/lang/String;)V" access public|static stack
        locals [!jvm.array<!jvm.ref<"java/lang/String">>] {
      %o = jvm.getstatic @"java/lang/System"::@out "Ljava/io/PrintStream;" : !jvm.ref<"java/io/PrintStream">
      %s = jvm.ldc_string "hello from jvm input"
      jvm.invokevirtual @"java/io/PrintStream"::@println(%o, %s) "(Ljava/lang/String;)V"
          : (!jvm.ref<"java/io/PrintStream">, !jvm.ref<"java/lang/String">) -> ()
      jvm.return
    }
  }
}
