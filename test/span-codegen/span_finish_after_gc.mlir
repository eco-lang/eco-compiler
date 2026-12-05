// RUN: %ecoc %s -emit=mlir-llvm 2>&1 | %FileCheck %s --check-prefix=IR
// RUN: %ecoc %s -emit=jit 2>&1 | %FileCheck %s --check-prefix=JIT
//
// An encoder written across a GC point, closed by eco.span.finish as the
// emitter closes every fused encoder (SPAN_003). Its buffer has survived a GC
// when the last write lands, so SpanToLLVM marks the alloc `eco.builder`
// (HEAP_BUILDER_001, HEAP_SNAPSHOT_001): elm_bytebuffer_builder_begin follows
// the allocation call, and elm_bytebuffer_builder_end follows the finish,
// which is the last use of the encoder's cursor (BFOPS_039). The finish itself
// lowers to nothing.

// IR: llvm.call @elm_alloc_bytebuffer(
// IR-NEXT: llvm.call @elm_bytebuffer_builder_begin(
// IR: llvm.call @eco_minor_gc()
// IR: llvm.store
// IR: llvm.store
// IR: llvm.call @elm_bytebuffer_builder_end(
// IR-NOT: eco.span.finish

// JIT: [eco.dbg] 17
// JIT: [eco.dbg] 34
// JIT: [eco.dbg] 51

module {
  llvm.func @eco_minor_gc()

  func.func @main() -> i64 {
    %size = arith.constant 3 : i32
    %buffer, %c0 = eco.span.alloc %size : i32 -> !eco.value, !eco.span.cursor<bytes, u8>
    %v1 = arith.constant 17 : i64
    %v2 = arith.constant 34 : i64
    %v3 = arith.constant 51 : i64
    %c1 = eco.span.write %buffer, %c0, %v1 : i64, !eco.span.cursor<bytes, u8>

    llvm.call @eco_minor_gc() : () -> ()
    llvm.call @eco_minor_gc() : () -> ()

    %c2 = eco.span.write %buffer, %c1, %v2 : i64, !eco.span.cursor<bytes, u8>
    %c3 = eco.span.write %buffer, %c2, %v3 : i64, !eco.span.cursor<bytes, u8>
    eco.span.finish %buffer, %c3 : !eco.value, !eco.span.cursor<bytes, u8>

    %r0 = eco.span.cursor %buffer : !eco.value -> !eco.span.cursor<bytes, u8>
    %a, %r1 = eco.span.read %buffer, %r0 : i64, !eco.span.cursor<bytes, u8>
    %b, %r2 = eco.span.read %buffer, %r1 : i64, !eco.span.cursor<bytes, u8>
    %c, %r3 = eco.span.read %buffer, %r2 : i64, !eco.span.cursor<bytes, u8>
    eco.dbg %a : i64
    eco.dbg %b : i64
    eco.dbg %c : i64

    %zero = arith.constant 0 : i64
    return %zero : i64
  }
}
