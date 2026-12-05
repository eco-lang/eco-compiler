// RUN: %ecoc %s -emit=jit 2>&1 | %FileCheck %s
//
// plans/eco-span-03 P1, D2: a boxed array builder filled across minor GCs. Each
// element is a fresh nursery String (eco.string.append), and two minor GCs run
// between the stores, so the builder and the strings already stored move. The
// collector traces a boxed array only up to its length, which eco.span.store
// keeps at the number of elements stored; a store that left it at 0 would let
// the GC drop the strings, and the reads after eco.span.finish would see stale
// memory.

// CHECK: [eco.dbg] "ab"
// CHECK: [eco.dbg] "cd"
// CHECK: [eco.dbg] "ef"
// CHECK: [eco.dbg] 3

module {
  llvm.func @eco_minor_gc()

  func.func @main() -> i64 {
    %n3 = arith.constant 3 : i32
    %i0 = arith.constant 0 : i64
    %i1 = arith.constant 1 : i64
    %i2 = arith.constant 2 : i64
    %a = eco.string_literal "a" : !eco.value
    %b = eco.string_literal "b" : !eco.value
    %c = eco.string_literal "c" : !eco.value
    %d = eco.string_literal "d" : !eco.value
    %e = eco.string_literal "e" : !eco.value
    %f = eco.string_literal "f" : !eco.value

    %arr, %w = eco.span.alloc %n3 : i32 -> !eco.value, !eco.span.cursor<array, boxed>
    %s0 = eco.string.append %a, %b : !eco.value
    eco.span.store %arr, %w, %i0, %s0 : !eco.span.cursor<array, boxed>, !eco.value
    llvm.call @eco_minor_gc() : () -> ()
    llvm.call @eco_minor_gc() : () -> ()
    %s1 = eco.string.append %c, %d : !eco.value
    eco.span.store %arr, %w, %i1, %s1 : !eco.span.cursor<array, boxed>, !eco.value
    llvm.call @eco_minor_gc() : () -> ()
    llvm.call @eco_minor_gc() : () -> ()
    %s2 = eco.string.append %e, %f : !eco.value
    eco.span.store %arr, %w, %i2, %s2 : !eco.span.cursor<array, boxed>, !eco.value
    llvm.call @eco_minor_gc() : () -> ()
    eco.span.finish %arr, %w : !eco.value, !eco.span.cursor<array, boxed>
    llvm.call @eco_minor_gc() : () -> ()

    %rc = eco.span.cursor %arr : !eco.value -> !eco.span.cursor<array, boxed>
    %x0 = eco.span.load %arr, %rc, %i0 : !eco.span.cursor<array, boxed> -> !eco.value
    %x1 = eco.span.load %arr, %rc, %i1 : !eco.span.cursor<array, boxed> -> !eco.value
    %x2 = eco.span.load %arr, %rc, %i2 : !eco.span.cursor<array, boxed> -> !eco.value
    eco.dbg %x0 : !eco.value
    eco.dbg %x1 : !eco.value
    eco.dbg %x2 : !eco.value
    %len = eco.span.length array %arr : !eco.value -> i32
    %len64 = arith.extui %len : i32 to i64
    eco.dbg %len64 : i64
    return %i0 : i64
  }
}
