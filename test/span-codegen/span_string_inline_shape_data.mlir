// RUN: %ecoc %s -emit=llvm -opt 2>&1 | %FileCheck %s --check-prefix=IR
// RUN: %ecoc %s -emit=jit 2>&1 | %FileCheck %s --check-prefix=JIT
//
// plans/eco-span-04, inline follow-up: eco.string.shape and a String cursor's data pointer are read
// inline (the __eco_string_shape_inline / __eco_string_data_inline markers, EcoBackend). Shape over
// each form: Empty 0, UTF-8 leaf 1, UTF-8 view 1, UTF-16 leaf 2, slice 2, rope 3 (and eco.string.width
// true for a rope). A cursor over each flat form reads its first unit: the two leaf forms inline, a
// slice and a UTF-8 view through eco_string_data on the cold edge. A cursor over a UTF-16 leaf live
// across minor GCs is rebuilt from the String and still reads it.
//
// The slice/large/view follow-up: a large String (8 Ki UTF-16 units, its units in a pinned body), a
// slice of it, and a large all-ASCII String (a UTF-8 view over large Bytes) and a view of that, each
// read through a cursor made after two more minor GCs (so the headers have moved): shapes 2 2 1 1,
// then 'h', 'l', 'a', 'c'.
//
// After RS4GC no marker and no __eco_hptr_to_raw barrier is left; the leaf data pointer is an
// addrspacecast, and eco_string_width / eco_string_shape are gone.
// IR-NOT: __eco_string_shape_inline
// IR-NOT: __eco_string_data_inline
// IR-NOT: __eco_hptr_to_raw
// IR-NOT: @eco_string_width
// IR-NOT: @eco_string_shape
// IR: addrspacecast ptr addrspace(1)

// JIT: [eco.dbg] 0
// JIT: [eco.dbg] 1
// JIT: [eco.dbg] 1
// JIT: [eco.dbg] 2
// JIT: [eco.dbg] 2
// JIT: [eco.dbg] 3
// JIT: [eco.dbg] 1
// JIT: [eco.dbg] 104
// JIT: [eco.dbg] 120
// JIT: [eco.dbg] 108
// JIT: [eco.dbg] 99
// JIT: [eco.dbg] 104
// JIT: [eco.dbg] 233
// JIT: [eco.dbg] 2
// JIT: [eco.dbg] 2
// JIT: [eco.dbg] 1
// JIT: [eco.dbg] 1
// JIT: [eco.dbg] 104
// JIT: [eco.dbg] 108
// JIT: [eco.dbg] 97
// JIT: [eco.dbg] 99

module {
  llvm.func @eco_minor_gc()
  func.func @main() -> i64 {
    %i0 = arith.constant 0 : i64
    %i1 = arith.constant 1 : i64
    %i2 = arith.constant 2 : i64
    %i3 = arith.constant 3 : i64

    %u16 = eco.string_literal "héllo😀x" : !eco.value
    %ascii = eco.string_literal "abcdef" : !eco.value
    // A UTF-8 leaf: extract of an ASCII run (always copies, narrowed to UTF-8).
    %a0 = eco.span.cursor %ascii : !eco.value -> !eco.span.cursor<string, u16>
    %u8, %ac1 = eco.span.extract %ascii, %a0, %i3 : i64 -> !eco.value, !eco.span.cursor<string, u16>
    // The Empty constant.
    %emp, %ac2 = eco.span.extract %ascii, %a0, %i0 : i64 -> !eco.value, !eco.span.cursor<string, u16>
    // A UTF-8 view: a view of the UTF-8 leaf, from its second byte.
    %b0 = eco.span.cursor %u8 : !eco.value -> !eco.span.cursor<string, u8>
    %b1 = eco.span.advance %b0, %i2 : !eco.span.cursor<string, u8>, i64
    %u8v, %bc = eco.span.view %u8, %b1, %i1 : i64 -> !eco.value, !eco.span.cursor<string, u8>
    // A slice: a view of the UTF-16 leaf at unit 2.
    %c0 = eco.span.cursor %u16 : !eco.value -> !eco.span.cursor<string, u16>
    %c2 = eco.span.advance %c0, %i2 : !eco.span.cursor<string, u16>, i64
    %slc, %vc = eco.span.view %u16, %c2, %i3 : i64 -> !eco.value, !eco.span.cursor<string, u16>
    // A rope: 8 units doubled to 128 Ki (STRING_FLATTEN_LIMIT, flat), then appended to itself.
    %r1 = eco.string.append %u16, %u16 : !eco.value
    %r2 = eco.string.append %r1, %r1 : !eco.value
    %r3 = eco.string.append %r2, %r2 : !eco.value
    %r4 = eco.string.append %r3, %r3 : !eco.value
    %r5 = eco.string.append %r4, %r4 : !eco.value
    %r6 = eco.string.append %r5, %r5 : !eco.value
    %r7 = eco.string.append %r6, %r6 : !eco.value
    %r8 = eco.string.append %r7, %r7 : !eco.value
    %r9 = eco.string.append %r8, %r8 : !eco.value
    %r10 = eco.string.append %r9, %r9 : !eco.value
    %r11 = eco.string.append %r10, %r10 : !eco.value
    %r12 = eco.string.append %r11, %r11 : !eco.value
    %r13 = eco.string.append %r12, %r12 : !eco.value
    %r14 = eco.string.append %r13, %r13 : !eco.value
    %rope = eco.string.append %r14, %r14 : !eco.value

    %s0 = eco.string.shape %emp : !eco.value
    %s1 = eco.string.shape %u8 : !eco.value
    %s2 = eco.string.shape %u8v : !eco.value
    %s3 = eco.string.shape %u16 : !eco.value
    %s4 = eco.string.shape %slc : !eco.value
    %s5 = eco.string.shape %rope : !eco.value
    %w0 = arith.extui %s0 : i32 to i64
    eco.dbg %w0 : i64
    %w1 = arith.extui %s1 : i32 to i64
    eco.dbg %w1 : i64
    %w2 = arith.extui %s2 : i32 to i64
    eco.dbg %w2 : i64
    %w3 = arith.extui %s3 : i32 to i64
    eco.dbg %w3 : i64
    %w4 = arith.extui %s4 : i32 to i64
    eco.dbg %w4 : i64
    %w5 = arith.extui %s5 : i32 to i64
    eco.dbg %w5 : i64
    %rw = eco.string.width %rope : !eco.value
    %rw64 = arith.extui %rw : i1 to i64
    eco.dbg %rw64 : i64

    // First units: UTF-16 leaf 'h', UTF-8 leaf 'b'... read through fresh cursors.
    %d0 = eco.span.cursor %u16 : !eco.value -> !eco.span.cursor<string, u16>
    %h, %d1 = eco.span.read_char %u16, %d0 : !eco.span.cursor<string, u16>
    %h64 = arith.extui %h : i32 to i64
    eco.dbg %h64 : i64
    %x = eco.string_literal "xyz" : !eco.value
    %e0 = eco.span.cursor %x : !eco.value -> !eco.span.cursor<string, u8>
    %xc, %e1 = eco.span.read_char %x, %e0 : !eco.span.cursor<string, u8>
    %xc64 = arith.extui %xc : i32 to i64
    eco.dbg %xc64 : i64
    // Slice (cold): 'l'.
    %f0 = eco.span.cursor %slc : !eco.value -> !eco.span.cursor<string, u16>
    %l, %f1 = eco.span.read_char %slc, %f0 : !eco.span.cursor<string, u16>
    %l64 = arith.extui %l : i32 to i64
    eco.dbg %l64 : i64
    // UTF-8 view (cold): 'c' (byte 2 of "bcd").
    %g0 = eco.span.cursor %u8v : !eco.value -> !eco.span.cursor<string, u8>
    %cc, %g1 = eco.span.read_char %u8v, %g0 : !eco.span.cursor<string, u8>
    %cc64 = arith.extui %cc : i32 to i64
    eco.dbg %cc64 : i64

    // A cursor over a fresh UTF-16 leaf, live across minor GCs: rebuilt, reads 'h' then 'é'.
    %fresh = eco.string.append %u16, %emp : !eco.value
    %k0 = eco.span.cursor %fresh : !eco.value -> !eco.span.cursor<string, u16>
    llvm.call @eco_minor_gc() : () -> ()
    llvm.call @eco_minor_gc() : () -> ()
    %k1c, %k1 = eco.span.read_char %fresh, %k0 : !eco.span.cursor<string, u16>
    %k2c, %k2 = eco.span.read_char %fresh, %k1 : !eco.span.cursor<string, u16>
    %k1c64 = arith.extui %k1c : i32 to i64
    %k2c64 = arith.extui %k2c : i32 to i64
    eco.dbg %k1c64 : i64
    eco.dbg %k2c64 : i64

    // Large forms: 8 units doubled ten times, as UTF-16 (a large String) and as ASCII (a UTF-8 view
    // over large Bytes); a slice of the first and a view of the second, at unit 2, 3 long.
    %lw1 = eco.string.append %u16, %u16 : !eco.value
    %lw2 = eco.string.append %lw1, %lw1 : !eco.value
    %lw3 = eco.string.append %lw2, %lw2 : !eco.value
    %lw4 = eco.string.append %lw3, %lw3 : !eco.value
    %lw5 = eco.string.append %lw4, %lw4 : !eco.value
    %lw6 = eco.string.append %lw5, %lw5 : !eco.value
    %lw7 = eco.string.append %lw6, %lw6 : !eco.value
    %lw8 = eco.string.append %lw7, %lw7 : !eco.value
    %lw9 = eco.string.append %lw8, %lw8 : !eco.value
    %lw10 = eco.string.append %lw9, %lw9 : !eco.value
    %asc0 = eco.string_literal "abcdefgh" : !eco.value
    %la1 = eco.string.append %asc0, %asc0 : !eco.value
    %la2 = eco.string.append %la1, %la1 : !eco.value
    %la3 = eco.string.append %la2, %la2 : !eco.value
    %la4 = eco.string.append %la3, %la3 : !eco.value
    %la5 = eco.string.append %la4, %la4 : !eco.value
    %la6 = eco.string.append %la5, %la5 : !eco.value
    %la7 = eco.string.append %la6, %la6 : !eco.value
    %la8 = eco.string.append %la7, %la7 : !eco.value
    %la9 = eco.string.append %la8, %la8 : !eco.value
    %la10 = eco.string.append %la9, %la9 : !eco.value
    %lc0 = eco.span.cursor %lw10 : !eco.value -> !eco.span.cursor<string, u16>
    %lc2 = eco.span.advance %lc0, %i2 : !eco.span.cursor<string, u16>, i64
    %lslc, %lvc = eco.span.view %lw10, %lc2, %i3 : i64 -> !eco.value, !eco.span.cursor<string, u16>
    %lac0 = eco.span.cursor %la10 : !eco.value -> !eco.span.cursor<string, u8>
    %lac2 = eco.span.advance %lac0, %i2 : !eco.span.cursor<string, u8>, i64
    %lav, %lavc = eco.span.view %la10, %lac2, %i3 : i64 -> !eco.value, !eco.span.cursor<string, u8>
    llvm.call @eco_minor_gc() : () -> ()
    llvm.call @eco_minor_gc() : () -> ()
    %ls0 = eco.string.shape %lw10 : !eco.value
    %ls1 = eco.string.shape %lslc : !eco.value
    %ls2 = eco.string.shape %la10 : !eco.value
    %ls3 = eco.string.shape %lav : !eco.value
    %lw0x = arith.extui %ls0 : i32 to i64
    %lw1x = arith.extui %ls1 : i32 to i64
    %lw2x = arith.extui %ls2 : i32 to i64
    %lw3x = arith.extui %ls3 : i32 to i64
    eco.dbg %lw0x : i64
    eco.dbg %lw1x : i64
    eco.dbg %lw2x : i64
    eco.dbg %lw3x : i64
    %m0 = eco.span.cursor %lw10 : !eco.value -> !eco.span.cursor<string, u16>
    %mh, %m1 = eco.span.read_char %lw10, %m0 : !eco.span.cursor<string, u16>
    %n0 = eco.span.cursor %lslc : !eco.value -> !eco.span.cursor<string, u16>
    %nl, %n1 = eco.span.read_char %lslc, %n0 : !eco.span.cursor<string, u16>
    %o0 = eco.span.cursor %la10 : !eco.value -> !eco.span.cursor<string, u8>
    %oa, %o1 = eco.span.read_char %la10, %o0 : !eco.span.cursor<string, u8>
    %q0 = eco.span.cursor %lav : !eco.value -> !eco.span.cursor<string, u8>
    %qc, %q1 = eco.span.read_char %lav, %q0 : !eco.span.cursor<string, u8>
    %mh64 = arith.extui %mh : i32 to i64
    %nl64 = arith.extui %nl : i32 to i64
    %oa64 = arith.extui %oa : i32 to i64
    %qc64 = arith.extui %qc : i32 to i64
    eco.dbg %mh64 : i64
    eco.dbg %nl64 : i64
    eco.dbg %oa64 : i64
    eco.dbg %qc64 : i64
    return %i0 : i64
  }
}
