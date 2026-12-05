// RUN: %ecoc %s -emit=jit 2>&1 | %FileCheck %s
//
// SD-22 (plans/review-bug-list-fixes.md): a !eco.span.cursor<bytes, u8> is a pair of RAW pointers into the
// ByteBuffer body ({ptr, end}, BFOPS_025). A buffer under the 8 KiB large-
// object threshold is allocated in the nursery (allocByteBufferBlank), and
// fused code allocates while a cursor is live: every cons cell of a fused
// decode loop, the new buffer of eco.span.extract (allocated BEFORE the memcpy
// from the old cursor pointer), the string of eco.string.utf8_decode (elm_utf8_decode
// allocates between its validate and copy passes), and any value expression
// of a fused encoder compiled after eco.span.alloc. Any of those may run a minor
// GC, which moves the buffer; nothing re-derives the cursor afterwards.
//
// This fixture makes that GC explicit (eco_minor_gc at the point where fused
// code would allocate) and then keeps using the cursors:
//   A. decoder: eco.span.cursor, minor GC, eco.span.read x4 -> must
//      still read 0x11 0x22 0x33 0x44 (printed as 2017, 2034, 2051, 2068).
//   B. decoder: eco.span.extract through the stale cursor -> first byte must
//      still be 0x11 (printed as 3017).
//   C. encoder: eco.span.alloc, two writes, minor GC, two more writes, then
//      read the (moved) buffer through a fresh cursor -> must hold all four
//      bytes 0xA1 0xA2 0xA3 0xA4 (printed as 4161 .. 4164).
// Each GC point runs two minor GCs (one is enough under the region nursery,
// the legacy semi-space nursery needs two), and then the fixture allocates
// and fills 260 fresh 16-byte nursery buffers with 0xEE, which reuse the
// evacuated nursery memory the stale cursors point at.
// The buffers stay live (eco.span.length at the end), so the GC moves them
// rather than freeing them.
//
// Observed 2026-10-24 (ecoc -emit=jit, both ECO_NURSERY_REGIONS=1 and =0):
// 2014 2000 2000 2000 3014 4161 4162 4000 4000.
//
// Fixed 2026-10-24 (BFOPS_039): SpanToLLVM re-derives every cursor live across
// an op that may collect (eco.span.cursor_offsets / eco.span.cursor_rebase), and
// eco.span.extract re-derives its source pointer after its own allocation.

// CHECK: [eco.dbg] 2017
// CHECK: [eco.dbg] 2034
// CHECK: [eco.dbg] 2051
// CHECK: [eco.dbg] 2068
// CHECK: [eco.dbg] 3017
// CHECK: [eco.dbg] 4161
// CHECK: [eco.dbg] 4162
// CHECK: [eco.dbg] 4163
// CHECK: [eco.dbg] 4164

module {
  llvm.func @eco_minor_gc()

  func.func @fill_ee() -> !eco.value {
    %n = arith.constant 16 : i32
    %b, %c0 = eco.span.alloc %n : i32 -> !eco.value, !eco.span.cursor<bytes, u8>
    %v = arith.constant 4008636142 : i64
    %c1 = eco.span.write_scalar %b, %c0, %v u32 (le) : i64 -> !eco.span.cursor<bytes, u8>
    %c2 = eco.span.write_scalar %b, %c1, %v u32 (le) : i64 -> !eco.span.cursor<bytes, u8>
    %c3 = eco.span.write_scalar %b, %c2, %v u32 (le) : i64 -> !eco.span.cursor<bytes, u8>
    %c4 = eco.span.write_scalar %b, %c3, %v u32 (le) : i64 -> !eco.span.cursor<bytes, u8>
    return %b : !eco.value
  }

  // Allocates and fills %n 16-byte buffers (garbage once returned).
  func.func @fill_n(%n: i64) -> i64 {
    %z = arith.constant 0 : i64
    %one = arith.constant 1 : i64
    %done = arith.cmpi sle, %n, %z : i64
    %r = scf.if %done -> i64 {
      scf.yield %z : i64
    } else {
      %b = func.call @fill_ee() : () -> !eco.value
      %m = arith.subi %n, %one : i64
      %x = func.call @fill_n(%m) : (i64) -> i64
      scf.yield %x : i64
    }
    return %r : i64
  }

  func.func @main() -> i64 {
    %nfill = arith.constant 256 : i64
    // ---- A/B: decoder cursor across a minor GC ----
    %size = arith.constant 16 : i32
    %buf, %w0 = eco.span.alloc %size : i32 -> !eco.value, !eco.span.cursor<bytes, u8>
    %v11 = arith.constant 17 : i64
    %v22 = arith.constant 34 : i64
    %v33 = arith.constant 51 : i64
    %v44 = arith.constant 68 : i64
    %w1 = eco.span.write %buf, %w0, %v11 : i64, !eco.span.cursor<bytes, u8>
    %w2 = eco.span.write %buf, %w1, %v22 : i64, !eco.span.cursor<bytes, u8>
    %w3 = eco.span.write %buf, %w2, %v33 : i64, !eco.span.cursor<bytes, u8>
    %w4 = eco.span.write %buf, %w3, %v44 : i64, !eco.span.cursor<bytes, u8>

    %r0 = eco.span.cursor %buf : !eco.value -> !eco.span.cursor<bytes, u8>
    %rb0 = eco.span.cursor %buf : !eco.value -> !eco.span.cursor<bytes, u8>

    // A GC point inside fused code (a cons cell, a read.bytes buffer, ...).
    // Two minors: under the region nursery (HEAP_069) one is enough for the
    // evacuated memory to be reused at once; the legacy semi-space nursery
    // (ECO_NURSERY_REGIONS=0) hands it back only at the second.
    llvm.call @eco_minor_gc() : () -> ()
    llvm.call @eco_minor_gc() : () -> ()
    %f1 = func.call @fill_ee() : () -> !eco.value
    %f2 = func.call @fill_ee() : () -> !eco.value
    %f3 = func.call @fill_ee() : () -> !eco.value
    %f4 = func.call @fill_ee() : () -> !eco.value
    %fn1 = func.call @fill_n(%nfill) : (i64) -> i64

    %a1, %r1 = eco.span.read %buf, %r0 : i64, !eco.span.cursor<bytes, u8>
    %a2, %r2 = eco.span.read %buf, %r1 : i64, !eco.span.cursor<bytes, u8>
    %a3, %r3 = eco.span.read %buf, %r2 : i64, !eco.span.cursor<bytes, u8>
    %a4, %r4 = eco.span.read %buf, %r3 : i64, !eco.span.cursor<bytes, u8>
    %base2 = arith.constant 2000 : i64
    %p1 = arith.addi %base2, %a1 : i64
    %p2 = arith.addi %base2, %a2 : i64
    %p3 = arith.addi %base2, %a3 : i64
    %p4 = arith.addi %base2, %a4 : i64
    eco.dbg %p1 : i64
    eco.dbg %p2 : i64
    eco.dbg %p3 : i64
    eco.dbg %p4 : i64

    %four = arith.constant 4 : i32
    %copied, %rb1 = eco.span.extract %buf, %rb0, %four : i32 -> !eco.value, !eco.span.cursor<bytes, u8>
    %cc0 = eco.span.cursor %copied : !eco.value -> !eco.span.cursor<bytes, u8>
    %b1, %cc1 = eco.span.read %copied, %cc0 : i64, !eco.span.cursor<bytes, u8>
    %base3 = arith.constant 3000 : i64
    %q1 = arith.addi %base3, %b1 : i64
    eco.dbg %q1 : i64

    // ---- C: encoder cursor across a minor GC ----
    %esize = arith.constant 16 : i32
    %ebuf, %e0 = eco.span.alloc %esize : i32 -> !eco.value, !eco.span.cursor<bytes, u8>
    %va1 = arith.constant 161 : i64
    %va2 = arith.constant 162 : i64
    %va3 = arith.constant 163 : i64
    %va4 = arith.constant 164 : i64
    %e1 = eco.span.write %ebuf, %e0, %va1 : i64, !eco.span.cursor<bytes, u8>
    %e2 = eco.span.write %ebuf, %e1, %va2 : i64, !eco.span.cursor<bytes, u8>

    // A GC point between two writes of a fused encoder (an allocating
    // value expression compiled after eco.span.alloc).
    llvm.call @eco_minor_gc() : () -> ()
    llvm.call @eco_minor_gc() : () -> ()
    %g1 = func.call @fill_ee() : () -> !eco.value
    %g2 = func.call @fill_ee() : () -> !eco.value
    %fn2 = func.call @fill_n(%nfill) : (i64) -> i64

    %e3 = eco.span.write %ebuf, %e2, %va3 : i64, !eco.span.cursor<bytes, u8>
    %e4 = eco.span.write %ebuf, %e3, %va4 : i64, !eco.span.cursor<bytes, u8>

    %d0 = eco.span.cursor %ebuf : !eco.value -> !eco.span.cursor<bytes, u8>
    %x1, %d1 = eco.span.read %ebuf, %d0 : i64, !eco.span.cursor<bytes, u8>
    %x2, %d2 = eco.span.read %ebuf, %d1 : i64, !eco.span.cursor<bytes, u8>
    %x3, %d3 = eco.span.read %ebuf, %d2 : i64, !eco.span.cursor<bytes, u8>
    %x4, %d4 = eco.span.read %ebuf, %d3 : i64, !eco.span.cursor<bytes, u8>
    %base4 = arith.constant 4000 : i64
    %y1 = arith.addi %base4, %x1 : i64
    %y2 = arith.addi %base4, %x2 : i64
    %y3 = arith.addi %base4, %x3 : i64
    %y4 = arith.addi %base4, %x4 : i64
    eco.dbg %y1 : i64
    eco.dbg %y2 : i64
    eco.dbg %y3 : i64
    eco.dbg %y4 : i64

    // Keep every buffer live to the end so the GCs move (not free) them.
    %l0 = eco.span.length bytes %buf : !eco.value -> i32
    %l1 = eco.span.length bytes %f1 : !eco.value -> i32
    %l2 = eco.span.length bytes %f2 : !eco.value -> i32
    %l3 = eco.span.length bytes %f3 : !eco.value -> i32
    %l4 = eco.span.length bytes %f4 : !eco.value -> i32
    %l5 = eco.span.length bytes %g1 : !eco.value -> i32
    %l6 = eco.span.length bytes %g2 : !eco.value -> i32
    %l7 = eco.span.length bytes %ebuf : !eco.value -> i32
    %s1 = arith.addi %l0, %l1 : i32
    %s2 = arith.addi %s1, %l2 : i32
    %s3 = arith.addi %s2, %l3 : i32
    %s4 = arith.addi %s3, %l4 : i32
    %s5 = arith.addi %s4, %l5 : i32
    %s6 = arith.addi %s5, %l6 : i32
    %s7 = arith.addi %s6, %l7 : i32
    %s64 = arith.extui %s7 : i32 to i64
    eco.dbg %s64 : i64
    // CHECK: [eco.dbg] 128

    %zero = arith.constant 0 : i64
    return %zero : i64
  }
}
