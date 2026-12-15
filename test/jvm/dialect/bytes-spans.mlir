// The bytes family's encoder-side span ops in the conversion's SSA form (JVM phase 6 K1/K10,
// JVM_SPAN_001; EcoToJvmSpan.cpp), over test/jvm/lowering/bytes-spans.mlir: an eco.span.alloc is
// SpanBytes.alloc into the class's hidden byte[] and ElmBytes.wrap of it; every write passes that array
// and the int cursor to a SpanBytes put helper and gets the advanced cursor back (no write re-reads the
// buffer object); utf8_encode / encoder_write, which carry only a cursor, write into their class's array;
// a copy source is SpanBytes.arrayOf / offsetOf and System.arraycopy; two allocations keep two arrays.
//
// RUN: %eco-jvmc %S/../lowering/bytes-spans.mlir --emit=jvm-mlir -o - | %FileCheck %s
//
// CHECK-LABEL: jvm.method @dump
// CHECK: @"eco/kernel/elm/bytes/ElmBytes"::@width(%arg0) "(Ljava/lang/Object;)I"
// CHECK-LABEL: jvm.method @scalars
// CHECK: jvm.invokestatic @"eco/kernel/elm/bytes/SpanBytes"::@alloc({{.*}}) "(I)[B" : (i32) -> !jvm.array<i8>
// CHECK-NEXT: jvm.invokestatic @"eco/kernel/elm/bytes/ElmBytes"::@wrap(%{{[0-9]+}}) "([B)Ljava/lang/Object;"
// CHECK: @"eco/kernel/elm/bytes/SpanBytes"::@putU8(%{{[0-9]+}}, {{.*}}) "([BIJ)I"
// CHECK: @"eco/kernel/elm/bytes/SpanBytes"::@putU16LE(%{{[0-9]+}},
// CHECK: @"eco/kernel/elm/bytes/SpanBytes"::@putU16BE(%{{[0-9]+}},
// CHECK: @"eco/kernel/elm/bytes/SpanBytes"::@putI16LE(%{{[0-9]+}},
// CHECK: @"eco/kernel/elm/bytes/SpanBytes"::@putI16BE(%{{[0-9]+}},
// CHECK: @"eco/kernel/elm/bytes/SpanBytes"::@putU32LE(%{{[0-9]+}},
// CHECK: @"eco/kernel/elm/bytes/SpanBytes"::@putU32BE(%{{[0-9]+}},
// CHECK: @"eco/kernel/elm/bytes/SpanBytes"::@putI32LE(%{{[0-9]+}},
// CHECK: @"eco/kernel/elm/bytes/SpanBytes"::@putI32BE(%{{[0-9]+}},
// CHECK: @"eco/kernel/elm/bytes/SpanBytes"::@putF32LE(%{{[0-9]+}}, {{.*}}) "([BID)I"
// CHECK: @"eco/kernel/elm/bytes/SpanBytes"::@putF32BE(%{{[0-9]+}},
// CHECK: @"eco/kernel/elm/bytes/SpanBytes"::@putF64LE(%{{[0-9]+}},
// CHECK: @"eco/kernel/elm/bytes/SpanBytes"::@putF64BE(%{{[0-9]+}},
// CHECK-LABEL: jvm.method @utf8
// CHECK: @"eco/kernel/elm/bytes/Utf8"::@width(%arg0) "(Ljava/lang/Object;)J"
// CHECK: jvm.invokestatic @"eco/kernel/elm/bytes/SpanBytes"::@alloc(
// CHECK: @"eco/kernel/elm/bytes/Utf8"::@encodeInto(%arg0, %{{[0-9]+}}, {{.*}}) "(Ljava/lang/Object;[BI)I"
// CHECK-LABEL: jvm.method @copy
// CHECK: jvm.invokestatic @"eco/kernel/elm/bytes/SpanBytes"::@alloc(
// CHECK: jvm.invokestatic @"eco/kernel/elm/bytes/SpanBytes"::@arrayOf(%arg0) "(Ljava/lang/Object;)[B"
// CHECK: @"eco/kernel/elm/bytes/SpanBytes"::@offsetOf(%arg0) "(Ljava/lang/Object;)I"
// CHECK: jvm.invokestatic @"java/lang/System"::@arraycopy(%{{[0-9]+}}, {{.*}}, %{{[0-9]+}}, {{.*}}) "(Ljava/lang/Object;ILjava/lang/Object;II)V"
// CHECK-LABEL: jvm.method @opaque
// CHECK: @"eco/kernel/elm/bytes/SpanBytes"::@encoderWidth(%arg0) "(Ljava/lang/Object;)I"
// CHECK: jvm.invokestatic @"eco/kernel/elm/bytes/SpanBytes"::@alloc(
// CHECK: @"eco/kernel/elm/bytes/Encoder"::@writeAt(%arg0, %{{[0-9]+}}, {{.*}}) "(Ljava/lang/Object;[BI)I"
// CHECK-LABEL: jvm.method @two
// CHECK: jvm.invokestatic @"eco/kernel/elm/bytes/SpanBytes"::@alloc(
// CHECK: jvm.invokestatic @"eco/kernel/elm/bytes/SpanBytes"::@alloc(
// CHECK: @"eco/kernel/elm/bytes/SpanBytes"::@putU8(%{{[0-9]+}},
// CHECK: @"eco/kernel/elm/bytes/SpanBytes"::@putU8(%{{[0-9]+}},
// CHECK: @"eco/kernel/elm/bytes/SpanBytes"::@putU8(%{{[0-9]+}},
// CHECK: @"eco/kernel/elm/bytes/SpanBytes"::@putU16BE(%{{[0-9]+}},
