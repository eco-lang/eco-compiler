// The value-hash ops as the JVM lowering emits them (EcoToJvmHash.cpp; JVM phase 5 H10): over the
// lowering fixtures hash-mix.mlir, hash-walk.mlir and hashed-view.mlir, each op is one jvm.invokestatic
// of a typed helper of eco.kernel.eco.HashOps (or ValueHash's existing entry points), with the operand
// at its JVM type (no box for an Int, Float, Char or i1 Bool); eco.hash.walk's packed result is
// unpacked with a mask (the state) and an arithmetic shift (the items, which may be negative); a
// hash_slot construct is the layout's generated <Layout>$H class; ECO_HASH_INLINE=0 sends a Hashed
// through the walker (ValueHash.hash, HashOps.walk) and a Bool through ValueHash.hash, as natively.
//
// RUN: %eco-jvmc %S/../lowering/hash-mix.mlir --emit=jvm-mlir -o - | %FileCheck %s
// RUN: %eco-jvmc %S/../lowering/hash-walk.mlir --emit=jvm-mlir -o - | %FileCheck %s --check-prefix=WALK
// RUN: %eco-jvmc %S/../lowering/hashed-view.mlir --emit=jvm-mlir -o - | %FileCheck %s --check-prefix=VIEW
// RUN: ECO_HASH_INLINE=0 %eco-jvmc %S/../lowering/hash-mix.mlir --emit=jvm-mlir -o - | %FileCheck %s --check-prefix=NOINL
//
// CHECK-LABEL: jvm.method @main
// CHECK: @"eco/kernel/eco/HashOps"::@mixMarker({{.*}}) "(JI)J" : (i64, i32) -> i64
// CHECK-NEXT: @"eco/kernel/eco/HashOps"::@mixInt({{.*}}) "(JJ)J" : (i64, i64) -> i64
// CHECK-NEXT: @"eco/kernel/eco/HashOps"::@mixString({{.*}}) "(JLjava/lang/Object;)J"
// CHECK-NEXT: @"eco/kernel/eco/HashOps"::@finish({{.*}}) "(J)J"
// CHECK: @"eco/kernel/eco/ValueHash"::@hash({{.*}}) "(Ljava/lang/Object;)J"
// CHECK: @"eco/kernel/eco/HashOps"::@mixFloat({{.*}}) "(JD)J" : (i64, f64) -> i64
// CHECK-NEXT: @"eco/kernel/eco/HashOps"::@mixChar({{.*}}) "(JI)J" : (i64, i32) -> i64
// CHECK-NEXT: @"eco/kernel/eco/HashOps"::@mixBool({{.*}}) "(JI)J" : (i64, i32) -> i64
// CHECK: @"eco/program/shapes/CustomJ$H"::@"<init>"
// CHECK: @"eco/kernel/eco/HashOps"::@view({{.*}}) "(Ljava/lang/Object;)Ljava/lang/Object;"
// CHECK: @"eco/kernel/eco/HashOps"::@mixBoolWord({{.*}}) "(JLjava/lang/Object;)J"
// CHECK: @"eco/kernel/eco/HashOps"::@mixHashed({{.*}}) "(JLjava/lang/Object;)J"
// CHECK: @"eco/kernel/eco/HashOps"::@hashHashed({{.*}}) "(Ljava/lang/Object;)J"
// CHECK-NEXT: @"eco/kernel/eco/ValueHash"::@hashInt({{.*}}) "(J)J"
// CHECK-NEXT: @"eco/kernel/eco/HashOps"::@hashBool({{.*}}) "(I)J" : (i32) -> i64
// CHECK: @"eco/kernel/eco/HashOps"::@hashString({{.*}}) "(Ljava/lang/Object;)J"
// CHECK-NOT: @"eco/kernel/eco/HashOps"::@walk
//
// WALK-LABEL: jvm.method @main
// WALK: jvm.invokestatic @"eco/kernel/eco/HashOps"::@walk({{.*}}) "(JJLjava/lang/Object;I)J" : (i64, i64, {{.*}}, i32) -> i64
// WALK-NEXT: jvm.lconst 4294967295
// WALK-NEXT: jvm.land
// WALK: jvm.lshr
//
// VIEW-LABEL: jvm.class @"eco/program/shapes/CustomOJO2" extends "eco/runtime/Custom" access public|super
// VIEW-LABEL: jvm.class @"eco/program/shapes/CustomOJ$H" extends "eco/runtime/shape/CustomOJ" access public|final|super implements ["eco/runtime/HashSlot"]
// VIEW: jvm.field @hashSlot : "I" access public
// VIEW: jvm.method @getHashSlot "()I"
// VIEW: jvm.method @setHashSlot "(I)V"
// VIEW-LABEL: jvm.class @"eco/program/shapes/CustomOJO2$H" extends "eco/program/shapes/CustomOJO2"
//
// NOINL-LABEL: jvm.method @main
// NOINL-NOT: @mixHashed
// NOINL-NOT: @hashHashed
// NOINL-NOT: @hashBool
// NOINL: @"eco/kernel/eco/HashOps"::@walk({{.*}}) "(JJLjava/lang/Object;I)J"
// NOINL-NEXT: jvm.lconst 4294967295
// NOINL-NEXT: jvm.land
