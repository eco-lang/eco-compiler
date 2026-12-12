// The eco -> jvm conversion (eco-jvmc --emit=jvm-mlir) on the control-flow
// shapes of test/jvm/lowering: genuine SSA form, with no locals, no load/store/dup/pop, and block
// arguments only at real joins: a case's results, the values a loop carries, a joinpoint's
// parameters. Constants are defined once (jvm.remat: jvm-stackify re-emits them at their uses);
// a projection used once in its eco block is marked jvm.sink.
//
// RUN: %eco-jvmc %S/../lowering/control.mlir --emit=jvm-mlir -o - | %FileCheck %s
// RUN: %eco-jvmc %S/../lowering/joinpoints.mlir --emit=jvm-mlir -o - | %FileCheck %s --check-prefix=JP
// RUN: %eco-jvmc %S/../lowering/fixture-shapes.mlir --emit=jvm-mlir -o - | %FileCheck %s --check-prefix=FOR
//
// CHECK-NOT: jvm.load
// CHECK-NOT: jvm.store
// CHECK-NOT: jvm.dup
// CHECK-NOT: jvm.pop
// CHECK-NOT: locals [
//
// A multi-way case on an int with a default: one switch, every alternative passes its value to the
// join's one argument.
// CHECK-LABEL: jvm.method @classifyChar "(I)J" access public|static {
// CHECK-NEXT: ^bb0(%arg0: i32):
// CHECK-NEXT: jvm.lookupswitch %arg0 keys [97, 98, 128512] default ^bb4[^bb1, ^bb3, ^bb2]
// CHECK: jvm.lconst 1 {jvm.remat}
// CHECK-NEXT: jvm.goto ^bb5(%{{[0-9]+}} : i64)
// CHECK: ^bb5(%{{[0-9]+}}: i64):  // 4 preds: ^bb1, ^bb2, ^bb3, ^bb4
// CHECK-NEXT: jvm.return %{{[0-9]+}} : i64
//
// A two-way constructor case: the native rule (region 1 when the tag equals tags[1]); a projection
// used once is marked jvm.sink.
// CHECK-LABEL: jvm.method @withDefault "(Ljava/lang/Object;)J"
// CHECK: jvm.invokestatic @"eco/runtime/Rt"::@getTag(%arg0)
// CHECK: jvm.if_icmp eq
// CHECK: jvm.checkcast %arg0 {jvm.sink}
// CHECK: jvm.invokevirtual @"eco/runtime/Custom"::@getLong({{.*}} {jvm.sink}
// CHECK: ^bb3(%{{[0-9]+}}: i64):  // 2 preds: ^bb1, ^bb2
//
// A case with two results joins with two arguments.
// CHECK-LABEL: jvm.method @signPair "(J)Ljava/lang/Object;"
// CHECK: ^bb{{[0-9]+}}(%{{[0-9]+}}: i64, %{{[0-9]+}}: !jvm.ref<"java/lang/Object">):
// CHECK: jvm.invokespecial_init %{{[0-9]+}}(%{{[0-9]+}}, %{{[0-9]+}}) @"eco/runtime/shape/Tuple2JO"::@"<init>"
//
// scf.while with four carried values (a case inside the loop): the loop head takes four arguments.
// CHECK-LABEL: jvm.method @sumTo "(J)J"
// CHECK: jvm.goto ^bb1(%{{[0-9]+}}, %arg0, %{{[0-9]+}}, %{{[0-9]+}} : i32, i64, i64, i64)
// CHECK-NEXT: ^bb1(%{{[0-9]+}}: i32, %{{[0-9]+}}: i64, %{{[0-9]+}}: i64, %{{[0-9]+}}: i64):  // 2 preds:
// CHECK: jvm.if le
// CHECK: jvm.goto ^bb1(
//
// scf.if with a result: a diamond and one argument.
// CHECK-LABEL: jvm.method @pick "(J)J"
// CHECK: jvm.lmul %arg0, %arg0
// CHECK: jvm.lneg %arg0
// CHECK: ^bb{{[0-9]+}}(%{{[0-9]+}}: i64):  // 2 preds:
// CHECK-NEXT: jvm.return
//
// eco.joinpoint / eco.jump: the jumps pass their operand to the body's argument.
// JP-NOT: jvm.load
// JP-LABEL: jvm.method @main "()V"
// JP: jvm.if ne
// JP: jvm.goto ^bb3(%0 : i64)
// JP: jvm.goto ^bb3(%2 : i64)
// JP: ^bb3(%{{[0-9]+}}: i64):  // 2 preds: ^bb1, ^bb2
//
// scf.for: the induction variable and the accumulator are the loop head's arguments.
// FOR-LABEL: jvm.method @sum_to "(J)J"
// FOR: jvm.goto ^bb1(%0, %0 : i64, i64)
// FOR-NEXT: ^bb1(%{{[0-9]+}}: i64, %{{[0-9]+}}: i64):  // 2 preds: ^bb0, ^bb2
// FOR: jvm.if ge
// FOR: jvm.goto ^bb1(
