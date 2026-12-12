// jvm-stackify from hand-written SSA form: phi elimination as a parallel copy (a swap cycle in a
// loop needs no temporary: every source is pushed before any argument local is stored), a join
// reached from both edges of a conditional (the trampoline is an ordinary goto), a not-taken
// successor that is not the next block (a hop block is inserted), values live across a loop
// (their locals are not shared with the loop's own values), long and double values in two-slot
// locals, a single-use value kept on the operand stack, a multi-use value dup'ed, constants and
// `jvm.remat` reads rematerialised at each use (the wide convention: arguments read from the
// Object[] parameter where they are used, with no locals), `jvm.sink` chains evaluated at their
// use, `jvm.new` + `jvm.invokespecial_init` becoming new; dup; ...; invokespecial.
//
// RUN: %tool %s --stackify | %FileCheck %s --check-prefix=STACK
// RUN: %tool %s --stackify -o %t/s.mlir && %tool %t/s.mlir -o %t/s2.mlir && cmp %t/s.mlir %t/s2.mlir
// RUN: %tool %s --stackify --emit=jar -o %t/a.jar && %java -jar %t/a.jar | %FileCheck %s
// RUN: %tool %s --stackify --emit=jar -o %t/b.jar && cmp %t/a.jar %t/b.jar
//
// CHECK: 21
// CHECK-NEXT: 1
// CHECK-NEXT: 1
// CHECK-NEXT: -1
// CHECK-NEXT: 5050
// CHECK-NEXT: 15.0
// CHECK-NEXT: 6
// CHECK-NEXT: 3
// CHECK-NEXT: sb:42
//
// swap(a, b, n): n times (a, b) := (b, a + b). The copy into the arguments pushes both values,
// then stores in reverse: no temporary.
// STACK-LABEL: jvm.method @fib "(JJI)J"
// STACK-SAME: stack locals [i64, i64, i32, i64, i64, i32]
// STACK: jvm.load 4 : i64
// STACK-NEXT: jvm.load 3 : i64
// STACK-NEXT: jvm.load 4 : i64
// STACK-NEXT: jvm.ladd
// STACK-NEXT: jvm.load 5 : i32
// STACK-NEXT: jvm.iconst 1
// STACK-NEXT: jvm.iadd
// STACK-NEXT: jvm.store {{.*}}, 5 : i32
// STACK-NEXT: jvm.store {{.*}}, 4 : i64
// STACK-NEXT: jvm.store {{.*}}, 3 : i64
//
// The not-taken successor of the branch is not the next block: a hop block jumps to it.
// STACK-LABEL: jvm.method @sign "(J)I"
// STACK: jvm.if ge {{.*}}, ^bb2, ^bb1
// STACK-NEXT: ^bb1:
// STACK-NEXT: jvm.goto ^bb4
//
// The wide convention: argument 1 is read from the Object[] at each use, no local.
// STACK-LABEL: jvm.method @wide "([Ljava/lang/Object;)J"
// STACK-SAME: locals [!jvm.array<!jvm.ref<"java/lang/Object">>] {
// STACK: jvm.aaload
// STACK: jvm.invokevirtual @"java/lang/Long"::@longValue
// STACK: jvm.aaload
// STACK: jvm.invokevirtual @"java/lang/Long"::@longValue
//
// new + init: new; dup; arguments; invokespecial keep.
// STACK-LABEL: jvm.method @sb "(J)Ljava/lang/String;"
// STACK: jvm.new : !jvm.uninit<"java/lang/StringBuilder">
// STACK-NEXT: jvm.dup
// STACK-NEXT: jvm.ldc_string "sb:"
// STACK-NEXT: jvm.invokespecial_init keep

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
    // Returns a after n steps of (a, b) := (b, a + b).
    jvm.method @fib "(JJI)J" access public|static {
    ^bb0(%a0: i64, %b0: i64, %n: i32):
      %z = jvm.iconst 0
      jvm.goto ^head(%a0, %b0, %z : i64, i64, i32)
    ^head(%a: i64, %b: i64, %i: i32):
      jvm.if_icmp ge %i, %n, ^done, ^body
    ^body:
      %s = jvm.ladd %a, %b
      %one = jvm.iconst 1
      %i2 = jvm.iadd %i, %one
      jvm.goto ^head(%b, %s, %i2 : i64, i64, i32)
    ^done:
      jvm.return %a : i64
    }
    // 1 for x >= 0, -1 otherwise; the not-taken successor comes last.
    jvm.method @sign "(J)I" access public|static {
    ^bb0(%x: i64):
      %z = jvm.lconst 0
      %c = jvm.lcmp %x, %z
      jvm.if ge %c, ^pos, ^neg
    ^pos:
      %p = jvm.iconst 1
      jvm.goto ^join(%p : i32)
    ^join(%r: i32):
      jvm.return %r : i32
    ^neg:
      %m = jvm.iconst -1
      jvm.goto ^join(%m : i32)
    }
    // sum 1..n with a double accumulator live across the loop, returned as a long.
    jvm.method @sum "(J)J" access public|static {
    ^bb0(%n: i64):
      %one = jvm.lconst 1
      %zd = jvm.dconst 0.0
      jvm.goto ^head(%one, %zd : i64, f64)
    ^head(%k: i64, %acc: f64):
      %c = jvm.lcmp %k, %n
      jvm.if gt %c, ^done, ^body
    ^body:
      %kd = jvm.l2d %k
      %acc2 = jvm.dadd %acc, %kd
      %k2 = jvm.ladd %k, %one
      jvm.goto ^head(%k2, %acc2 : i64, f64)
    ^done:
      %r = jvm.d2l %acc
      jvm.return %r : i64
    }
    // x/2 + x/2, x used twice in one block (dup'ed or reloaded), a double result.
    jvm.method @half "(D)D" access public|static {
    ^bb0(%x: f64):
      %two = jvm.dconst 2.0
      %h = jvm.ddiv %x, %two
      %s = jvm.dadd %h, %h
      %q = jvm.dconst 0.5
      %r = jvm.dmul %s, %q
      %t = jvm.dconst 10.0
      %u = jvm.dadd %r, %t
      jvm.return %u : f64
    }
    // The wide convention: (args[0] + args[1]) * args[1], each argument read at its use.
    jvm.method @wide "([Ljava/lang/Object;)J" access public|static {
    ^bb0(%args: !jvm.array<!jvm.ref<"java/lang/Object">>):
      %i0 = jvm.iconst 0 {jvm.remat}
      %o0 = jvm.aaload %args[%i0] {jvm.remat} : !jvm.array<!jvm.ref<"java/lang/Object">> -> !jvm.ref<"java/lang/Object">
      %l0 = jvm.checkcast %o0 {jvm.remat} : !jvm.ref<"java/lang/Object"> -> !jvm.ref<"java/lang/Long">
      %a = jvm.invokevirtual @"java/lang/Long"::@longValue(%l0) "()J" {jvm.remat} : (!jvm.ref<"java/lang/Long">) -> i64
      %i1 = jvm.iconst 1 {jvm.remat}
      %o1 = jvm.aaload %args[%i1] {jvm.remat} : !jvm.array<!jvm.ref<"java/lang/Object">> -> !jvm.ref<"java/lang/Object">
      %l1 = jvm.checkcast %o1 {jvm.remat} : !jvm.ref<"java/lang/Object"> -> !jvm.ref<"java/lang/Long">
      %b = jvm.invokevirtual @"java/lang/Long"::@longValue(%l1) "()J" {jvm.remat} : (!jvm.ref<"java/lang/Long">) -> i64
      %z = jvm.lconst 0
      %c = jvm.lcmp %b, %z
      jvm.if eq %c, ^zero, ^go
    ^go:
      %s = jvm.ladd %a, %b
      %m = jvm.lmul %s, %b
      jvm.return %m : i64
    ^zero:
      jvm.return %a : i64
    }
    // The first field of a Long[] holder, read where it is used (a jvm.sink chain).
    jvm.method @first "([Ljava/lang/Object;)J" access public|static {
    ^bb0(%arr: !jvm.array<!jvm.ref<"java/lang/Object">>):
      %i = jvm.iconst 0 {jvm.sink}
      %o = jvm.aaload %arr[%i] {jvm.sink} : !jvm.array<!jvm.ref<"java/lang/Object">> -> !jvm.ref<"java/lang/Object">
      %l = jvm.checkcast %o {jvm.sink} : !jvm.ref<"java/lang/Object"> -> !jvm.ref<"java/lang/Long">
      %v = jvm.invokevirtual @"java/lang/Long"::@longValue(%l) "()J" {jvm.sink} : (!jvm.ref<"java/lang/Long">) -> i64
      %one = jvm.lconst 0
      %c = jvm.lcmp %one, %one
      jvm.if ne %c, ^never, ^use
    ^use:
      jvm.return %v : i64
    ^never:
      %m = jvm.lconst -1
      jvm.return %m : i64
    }
    jvm.method @sb "(J)Ljava/lang/String;" access public|static {
    ^bb0(%x: i64):
      %u = jvm.new : !jvm.uninit<"java/lang/StringBuilder">
      %p = jvm.ldc_string "sb:"
      %b = jvm.invokespecial_init %u(%p) @"java/lang/StringBuilder"::@"<init>" "(Ljava/lang/String;)V"
          : !jvm.uninit<"java/lang/StringBuilder">, !jvm.ref<"java/lang/String"> -> !jvm.ref<"java/lang/StringBuilder">
      %b2 = jvm.invokevirtual @"java/lang/StringBuilder"::@append(%b, %x) "(J)Ljava/lang/StringBuilder;"
          : (!jvm.ref<"java/lang/StringBuilder">, i64) -> !jvm.ref<"java/lang/StringBuilder">
      %s = jvm.invokevirtual @"java/lang/StringBuilder"::@toString(%b2) "()Ljava/lang/String;"
          : (!jvm.ref<"java/lang/StringBuilder">) -> !jvm.ref<"java/lang/String">
      jvm.return %s : !jvm.ref<"java/lang/String">
    }
    jvm.method @main "([Ljava/lang/String;)V" access public|static {
    ^bb0(%argv: !jvm.array<!jvm.ref<"java/lang/String">>):
      %a = jvm.lconst 0
      %b = jvm.lconst 1
      %n = jvm.iconst 8
      %f = jvm.invokestatic @"t/Main"::@fib(%a, %b, %n) "(JJI)J" : (i64, i64, i32) -> i64
      jvm.invokestatic @"t/Out"::@l(%f) "(J)V" : (i64) -> ()
      %b5 = jvm.lconst 5
      %f2 = jvm.invokestatic @"t/Main"::@fib(%b5, %b5, %n) "(JJI)J" : (i64, i64, i32) -> i64
      %eight = jvm.lconst 170
      %d = jvm.ldiv %f2, %eight
      jvm.invokestatic @"t/Out"::@l(%d) "(J)V" : (i64) -> ()
      %p = jvm.lconst 7
      %s1 = jvm.invokestatic @"t/Main"::@sign(%p) "(J)I" : (i64) -> i32
      jvm.invokestatic @"t/Out"::@i(%s1) "(I)V" : (i32) -> ()
      %q = jvm.lconst -7
      %s2 = jvm.invokestatic @"t/Main"::@sign(%q) "(J)I" : (i64) -> i32
      jvm.invokestatic @"t/Out"::@i(%s2) "(I)V" : (i32) -> ()
      %h = jvm.lconst 100
      %s3 = jvm.invokestatic @"t/Main"::@sum(%h) "(J)J" : (i64) -> i64
      jvm.invokestatic @"t/Out"::@l(%s3) "(J)V" : (i64) -> ()
      %x = jvm.dconst 5.0
      %h2 = jvm.invokestatic @"t/Main"::@half(%x) "(D)D" : (f64) -> f64
      %h3 = jvm.dconst 2.5
      %h4 = jvm.dsub %h2, %h3
      %h5 = jvm.dconst 5.0
      %h6 = jvm.dadd %h4, %h5
      jvm.invokestatic @"t/Out"::@d(%h6) "(D)V" : (f64) -> ()
      %two = jvm.iconst 2
      %arr = jvm.anewarray %two : !jvm.array<!jvm.ref<"java/lang/Object">>
      %k0 = jvm.iconst 0
      %v0 = jvm.lconst 1
      %bx0 = jvm.invokestatic @"java/lang/Long"::@valueOf(%v0) "(J)Ljava/lang/Long;" : (i64) -> !jvm.ref<"java/lang/Long">
      jvm.aastore %arr[%k0], %bx0 : !jvm.array<!jvm.ref<"java/lang/Object">>, !jvm.ref<"java/lang/Long">
      %k1 = jvm.iconst 1
      %v1 = jvm.lconst 2
      %bx1 = jvm.invokestatic @"java/lang/Long"::@valueOf(%v1) "(J)Ljava/lang/Long;" : (i64) -> !jvm.ref<"java/lang/Long">
      jvm.aastore %arr[%k1], %bx1 : !jvm.array<!jvm.ref<"java/lang/Object">>, !jvm.ref<"java/lang/Long">
      %w = jvm.invokestatic @"t/Main"::@wide(%arr) "([Ljava/lang/Object;)J" : (!jvm.array<!jvm.ref<"java/lang/Object">>) -> i64
      jvm.invokestatic @"t/Out"::@l(%w) "(J)V" : (i64) -> ()
      %fst = jvm.invokestatic @"t/Main"::@first(%arr) "([Ljava/lang/Object;)J" : (!jvm.array<!jvm.ref<"java/lang/Object">>) -> i64
      %fst3 = jvm.lconst 2
      %fst4 = jvm.ladd %fst, %fst3
      jvm.invokestatic @"t/Out"::@l(%fst4) "(J)V" : (i64) -> ()
      %sv = jvm.lconst 42
      %sbs = jvm.invokestatic @"t/Main"::@sb(%sv) "(J)Ljava/lang/String;" : (i64) -> !jvm.ref<"java/lang/String">
      jvm.invokestatic @"t/Out"::@s(%sbs) "(Ljava/lang/String;)V" : (!jvm.ref<"java/lang/String">) -> ()
      jvm.return
    }
  }
}
