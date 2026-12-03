// RUN: %ecoc %s -emit=jit 2>&1 | %FileCheck %s
//
// A buffer above the 8 KiB large-object threshold (LARGE_OBJECT_THRESHOLD) has
// a pinned large body that a GC does not move (HEAP_081). Its encoder cursor
// and a decoder cursor both cross forced minor GCs, so SpanToLLVM re-derives
// them (cursor_offsets / cursor_rebase, BFOPS_039) and marks the encoder's
// alloc a builder; both still read and write the right bytes afterwards.
//   - writes 0x5A at offset 0 and 0xA5 at offset 1 before the GC, then 0x3C
//     at offset 2 after it, through the encoder cursor;
//   - reads offsets 0..2 through a decoder cursor made before the GC.

// CHECK: [eco.dbg] 90
// CHECK: [eco.dbg] 165
// CHECK: [eco.dbg] 60
// CHECK: [eco.dbg] 20000

module {
  llvm.func @eco_minor_gc()

  func.func @main() -> i64 {
    %size = arith.constant 20000 : i32
    %buffer, %e0 = eco.span.alloc %size : i32 -> !eco.value, !eco.span.cursor<bytes, u8>
    %v0 = arith.constant 90 : i64
    %v1 = arith.constant 165 : i64
    %v2 = arith.constant 60 : i64
    %e1 = eco.span.write %buffer, %e0, %v0 : i64, !eco.span.cursor<bytes, u8>
    %e2 = eco.span.write %buffer, %e1, %v1 : i64, !eco.span.cursor<bytes, u8>

    %r0 = eco.span.cursor %buffer : !eco.value -> !eco.span.cursor<bytes, u8>

    llvm.call @eco_minor_gc() : () -> ()
    llvm.call @eco_minor_gc() : () -> ()

    %e3 = eco.span.write %buffer, %e2, %v2 : i64, !eco.span.cursor<bytes, u8>
    eco.span.finish %buffer, %e3 : !eco.value, !eco.span.cursor<bytes, u8>

    %three = arith.constant 3 : i32
    %ok = eco.span.require %r0, %three : !eco.span.cursor<bytes, u8>, i32
    %a, %r1 = eco.span.read %buffer, %r0 : i64, !eco.span.cursor<bytes, u8>
    %b, %r2 = eco.span.read %buffer, %r1 : i64, !eco.span.cursor<bytes, u8>
    %c, %r3 = eco.span.read %buffer, %r2 : i64, !eco.span.cursor<bytes, u8>
    eco.dbg %a : i64
    eco.dbg %b : i64
    eco.dbg %c : i64

    %len = eco.span.length bytes %buffer : !eco.value -> i32
    %len64 = arith.extui %len : i32 to i64
    eco.dbg %len64 : i64

    %zero = arith.constant 0 : i64
    return %zero : i64
  }
}
