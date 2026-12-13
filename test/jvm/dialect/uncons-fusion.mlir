// Uncons fusion as the eco module stands before the conversion (eco-jvmc --emit=eco-mlir; JVM phase 5
// H9, EcoToJvmUncons.cpp), over test/jvm/lowering/uncons-fusion.mlir: @charAt's
// `uncons (dropLeft i s)` becomes one Elm_Kernel_String_charFrom call (no dropLeft, no uncons, no
// tag); @restAt's, through the forwarding wrapper @drop2, a charFrom and a restFrom; @split1's plain
// uncons an unconsChar and an unconsRest; @escapes keeps its uncons (the Maybe is returned);
// @dropShared fuses the uncons but keeps the dropLeft its result also returns; @firstOr's Nothing test
// `tag == 0xFFFD` becomes `c < 0`. ECO_UNCONS_FUSION=0
// leaves every uncons.
//
// RUN: %eco-jvmc %S/../lowering/uncons-fusion.mlir --emit=eco-mlir -o - | %FileCheck %s
// RUN: ECO_UNCONS_FUSION=0 %eco-jvmc %S/../lowering/uncons-fusion.mlir --emit=eco-mlir -o - | %FileCheck %s --check-prefix=OFF
//
// CHECK-LABEL: func.func private @charAt
// CHECK-NEXT: "eco.call"(%arg1, %arg0) <{callee = @Elm_Kernel_String_charFrom}> : (i64, !eco.value) -> i32
// CHECK: arith.cmpi sge
// CHECK-LABEL: func.func private @restAt
// CHECK-NEXT: callee = @Elm_Kernel_String_charFrom
// CHECK: arith.cmpi slt
// CHECK: callee = @Elm_Kernel_String_restFrom
// CHECK-LABEL: func.func private @split1
// CHECK-NEXT: callee = @Elm_Kernel_String_unconsChar
// CHECK: callee = @Elm_Kernel_String_unconsRest
// CHECK-LABEL: func.func private @escapes
// CHECK-NEXT: callee = @Elm_Kernel_String_uncons}
// CHECK-LABEL: func.func private @dropShared
// CHECK-NEXT: callee = @String_dropLeft_$_1
// CHECK-NEXT: callee = @Elm_Kernel_String_unconsChar
// CHECK-LABEL: func.func private @firstOr
// CHECK-NEXT: callee = @Elm_Kernel_String_unconsChar
// CHECK: arith.cmpi slt
// CHECK-LABEL: func.func @main
// CHECK: func.func private @Elm_Kernel_String_charFrom(i64, !eco.value) -> i32 attributes {is_kernel = true}
// CHECK: func.func private @Elm_Kernel_String_restFrom(i64, !eco.value) -> !eco.value attributes {is_kernel = true}
//
// OFF-NOT: unconsChar
// OFF-NOT: charFrom
// OFF-LABEL: func.func private @charAt
// OFF-NEXT: callee = @String_dropLeft_$_1
// OFF-NEXT: callee = @Elm_Kernel_String_uncons}
