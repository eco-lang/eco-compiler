// RUN: %ecoc %s -emit=jit 2>&1 | %FileCheck %s
//
// The array cells of the unified span vocabulary (design_docs/span-fusion.md
// §3.3a, plans/eco-span-03 follow-up 2, Step B): eco.span.write and read on an
// index cursor, eco.span.copy between two arrays, eco.span.advance and
// eco.span.extract (Array.slice's shape), eco.span.fill, and eco.span.length as
// an i64 and `published`. The boxed half copies three fresh strings into a new
// builder and runs minor GCs after the copy and after the fill: the copy and
// the fill must leave the builder's length covering their slots (SPAN_005), or
// the collector drops the strings and the reads see stale memory.

// CHECK: [eco.dbg] 10
// CHECK: [eco.dbg] 20
// CHECK: [eco.dbg] 4
// CHECK: [eco.dbg] 10
// CHECK: [eco.dbg] 20
// CHECK: [eco.dbg] 30
// CHECK: [eco.dbg] 7
// CHECK: [eco.dbg] 2
// CHECK: [eco.dbg] 20
// CHECK: [eco.dbg] 30
// CHECK: [eco.dbg] "ab"
// CHECK: [eco.dbg] "cd"
// CHECK: [eco.dbg] "ef"
// CHECK: [eco.dbg] "cd"
// CHECK: [eco.dbg] "zz"
// CHECK: [eco.dbg] "zz"
// CHECK: [eco.dbg] 6

module {
  llvm.func @eco_minor_gc()
  func.func @main() -> i64 {
    %i0 = arith.constant 0 : i64
    %i1 = arith.constant 1 : i64
    %i2 = arith.constant 2 : i64
    %n2 = arith.constant 2 : i32
    %n4 = arith.constant 4 : i32

    // write and read: [10, 20]
    %a, %ac0 = eco.span.alloc %n2 : i32 -> !eco.value, !eco.span.cursor<array, int>
    %v10 = arith.constant 10 : i64
    %v20 = arith.constant 20 : i64
    %ac1 = eco.span.write %a, %ac0, %v10 : i64, !eco.span.cursor<array, int>
    %ac2 = eco.span.write %a, %ac1, %v20 : i64, !eco.span.cursor<array, int>
    eco.span.finish %a, %ac2 : !eco.value, !eco.span.cursor<array, int>
    %ar0 = eco.span.cursor %a published : !eco.value -> !eco.span.cursor<array, int>
    %r0, %ar1 = eco.span.read %a, %ar0 : i64, !eco.span.cursor<array, int>
    %r1, %ar2 = eco.span.read %a, %ar1 : i64, !eco.span.cursor<array, int>
    eco.dbg %r0 : i64
    eco.dbg %r1 : i64

    // copy, write, fill: [10, 20, 30, 7] (push's shape, then a fill of one)
    %b, %bc0 = eco.span.alloc %n4 : i32 -> !eco.value, !eco.span.cursor<array, int>
    %as = eco.span.cursor %a published : !eco.value -> !eco.span.cursor<array, int>
    %alen = eco.span.length array %a published : !eco.value -> i64
    %bc1, %as1 = eco.span.copy %b, %bc0, %a, %as, %alen : !eco.span.cursor<array, int>, !eco.span.cursor<array, int>, i64
    %v30 = arith.constant 30 : i64
    %bc2 = eco.span.write %b, %bc1, %v30 : i64, !eco.span.cursor<array, int>
    %v7 = arith.constant 7 : i64
    %bc3 = eco.span.fill %b, %bc2, %v7, %i1 : i64, !eco.span.cursor<array, int>
    eco.span.finish %b, %bc3 : !eco.value, !eco.span.cursor<array, int>
    %blen = eco.span.length array %b published : !eco.value -> i64
    eco.dbg %blen : i64
    %bs = eco.span.cursor %b published : !eco.value -> !eco.span.cursor<array, int>
    %i3 = arith.constant 3 : i64
    %b0 = eco.span.load %b, %bs, %i0 published : !eco.span.cursor<array, int> -> i64
    %b1 = eco.span.load %b, %bs, %i1 published : !eco.span.cursor<array, int> -> i64
    %b2 = eco.span.load %b, %bs, %i2 published : !eco.span.cursor<array, int> -> i64
    %b3 = eco.span.load %b, %bs, %i3 published : !eco.span.cursor<array, int> -> i64
    eco.dbg %b0 : i64
    eco.dbg %b1 : i64
    eco.dbg %b2 : i64
    eco.dbg %b3 : i64

    // advance and extract: slice 1 3 of b = [20, 30]
    %bs1 = eco.span.advance %bs, %i1 : !eco.span.cursor<array, int>, i64
    %sl, %bs2 = eco.span.extract %b, %bs1, %i2 : i64 -> !eco.value, !eco.span.cursor<array, int>
    %sllen = eco.span.length array %sl : !eco.value -> i64
    eco.dbg %sllen : i64
    %slc = eco.span.cursor %sl : !eco.value -> !eco.span.cursor<array, int>
    %s0 = eco.span.load %sl, %slc, %i0 : !eco.span.cursor<array, int> -> i64
    %s1 = eco.span.load %sl, %slc, %i1 : !eco.span.cursor<array, int> -> i64
    eco.dbg %s0 : i64
    eco.dbg %s1 : i64

    // boxed: copy three fresh strings, GC, extract one, fill two, GC
    %n3 = arith.constant 3 : i32
    %la = eco.string_literal "a" : !eco.value
    %lb = eco.string_literal "b" : !eco.value
    %lc = eco.string_literal "c" : !eco.value
    %ld = eco.string_literal "d" : !eco.value
    %le = eco.string_literal "e" : !eco.value
    %lf = eco.string_literal "f" : !eco.value
    %lz = eco.string_literal "z" : !eco.value
    %src, %w0 = eco.span.alloc %n3 : i32 -> !eco.value, !eco.span.cursor<array, boxed>
    %x0 = eco.string.append %la, %lb : !eco.value
    %w1 = eco.span.write %src, %w0, %x0 : !eco.value, !eco.span.cursor<array, boxed>
    %x1 = eco.string.append %lc, %ld : !eco.value
    %w2 = eco.span.write %src, %w1, %x1 : !eco.value, !eco.span.cursor<array, boxed>
    %x2 = eco.string.append %le, %lf : !eco.value
    %w3 = eco.span.write %src, %w2, %x2 : !eco.value, !eco.span.cursor<array, boxed>
    eco.span.finish %src, %w3 : !eco.value, !eco.span.cursor<array, boxed>
    // Slice out "cd" first, so after the copy only dst holds the three strings.
    %sc2 = eco.span.cursor %src published : !eco.value -> !eco.span.cursor<array, boxed>
    %sc3 = eco.span.advance %sc2, %i1 : !eco.span.cursor<array, boxed>, i64
    %one, %sc4 = eco.span.extract %src, %sc3, %i1 : i64 -> !eco.value, !eco.span.cursor<array, boxed>
    %oc = eco.span.cursor %one : !eco.value -> !eco.span.cursor<array, boxed>
    %o0 = eco.span.load %one, %oc, %i0 : !eco.span.cursor<array, boxed> -> !eco.value
    %n6 = arith.constant 6 : i32
    %dst, %d0 = eco.span.alloc %n6 : i32 -> !eco.value, !eco.span.cursor<array, boxed>
    %sc = eco.span.cursor %src published : !eco.value -> !eco.span.cursor<array, boxed>
    %i3b = arith.constant 3 : i64
    %d1, %sc1 = eco.span.copy %dst, %d0, %src, %sc, %i3b : !eco.span.cursor<array, boxed>, !eco.span.cursor<array, boxed>, i64
    llvm.call @eco_minor_gc() : () -> ()
    %g0 = eco.string.append %lz, %la : !eco.value
    %g1 = eco.string.append %lz, %lb : !eco.value
    %g2 = eco.string.append %lz, %lc : !eco.value
    llvm.call @eco_minor_gc() : () -> ()
    %g3 = eco.string.append %lz, %ld : !eco.value
    %g4 = eco.string.append %lz, %le : !eco.value
    %g5 = eco.string.append %lz, %lf : !eco.value
    %zz = eco.string.append %lz, %lz : !eco.value
    %d2 = eco.span.fill %dst, %d1, %zz, %i2 : !eco.value, !eco.span.cursor<array, boxed>
    llvm.call @eco_minor_gc() : () -> ()
    %d3 = eco.span.write %dst, %d2, %o0 : !eco.value, !eco.span.cursor<array, boxed>
    eco.span.finish %dst, %d3 : !eco.value, !eco.span.cursor<array, boxed>
    llvm.call @eco_minor_gc() : () -> ()
    %dc = eco.span.cursor %dst : !eco.value -> !eco.span.cursor<array, boxed>
    %y0 = eco.span.load %dst, %dc, %i0 : !eco.span.cursor<array, boxed> -> !eco.value
    %y1 = eco.span.load %dst, %dc, %i1 : !eco.span.cursor<array, boxed> -> !eco.value
    %y2 = eco.span.load %dst, %dc, %i2 : !eco.span.cursor<array, boxed> -> !eco.value
    %y5 = arith.constant 5 : i64
    %y3 = eco.span.load %dst, %dc, %i3b : !eco.span.cursor<array, boxed> -> !eco.value
    %y4i = arith.constant 4 : i64
    %y4 = eco.span.load %dst, %dc, %y4i : !eco.span.cursor<array, boxed> -> !eco.value
    eco.dbg %y0 : !eco.value
    eco.dbg %y1 : !eco.value
    eco.dbg %y2 : !eco.value
    %y5v = eco.span.load %dst, %dc, %y5 : !eco.span.cursor<array, boxed> -> !eco.value
    eco.dbg %y5v : !eco.value
    eco.dbg %y3 : !eco.value
    eco.dbg %y4 : !eco.value
    %dlen = eco.span.length array %dst : !eco.value -> i64
    eco.dbg %dlen : i64
    return %i0 : i64
  }
}
