// RUN: %ecoc %s -emit=jit 2>&1 | %FileCheck %s
//
// plans/eco-span-04 P1/P2: String cursors (pointer cursors over a String's UTF-16 units, D1).
// A UTF-16 leaf with a two-byte letter and an astral code point is read forwards with
// eco.span.read_char (the surrogate pair is one code point) and backwards with
// eco.span.read_char_back; eco.string.width and eco.span.length agree. eco.span.extract of an
// ASCII run gives a UTF-8 form (width false), read as u8; eco.span.view gives a slice read at
// its offset. A builder of each width is filled with eco.span.write_char (a pair on u16) and
// read back. A cursor live across a minor GC is rebased from its String.

// CHECK: [eco.dbg] 8
// CHECK: [eco.dbg] 1
// CHECK: [eco.dbg] 104
// CHECK: [eco.dbg] 233
// CHECK: [eco.dbg] 128512
// CHECK: [eco.dbg] 120
// CHECK: [eco.dbg] 120
// CHECK: [eco.dbg] 128512
// CHECK: [eco.dbg] 0
// CHECK: [eco.dbg] 98
// CHECK: [eco.dbg] "bcd"
// CHECK: [eco.dbg] 1
// CHECK: [eco.dbg] 108
// CHECK: [eco.dbg] "a😀b"
// CHECK: [eco.dbg] "xyz"
// CHECK: [eco.dbg] 0
// CHECK: [eco.dbg] 104

module {
  llvm.func @eco_minor_gc()
  func.func @main() -> i64 {
    %i0 = arith.constant 0 : i64
    %i1 = arith.constant 1 : i64
    %i3 = arith.constant 3 : i64

    // "héllo😀x": 8 UTF-16 units, 7 code points.
    %s = eco.string_literal "héllo😀x" : !eco.value
    %len = eco.span.length string %s : !eco.value -> i64
    eco.dbg %len : i64
    %isU16 = eco.string.width %s : !eco.value
    %w = arith.extui %isU16 : i1 to i64
    eco.dbg %w : i64

    %c0 = eco.span.cursor %s : !eco.value -> !eco.span.cursor<string, u16>
    %h, %c1 = eco.span.read_char %s, %c0 : !eco.span.cursor<string, u16>
    %e, %c2 = eco.span.read_char %s, %c1 : !eco.span.cursor<string, u16>
    %c3 = eco.span.advance %c2, %i3 : !eco.span.cursor<string, u16>, i64
    %emo, %c4 = eco.span.read_char %s, %c3 : !eco.span.cursor<string, u16>
    %x, %c5 = eco.span.read_char %s, %c4 : !eco.span.cursor<string, u16>
    %h64 = arith.extui %h : i32 to i64
    %e64 = arith.extui %e : i32 to i64
    %emo64 = arith.extui %emo : i32 to i64
    %x64 = arith.extui %x : i32 to i64
    eco.dbg %h64 : i64
    eco.dbg %e64 : i64
    eco.dbg %emo64 : i64
    eco.dbg %x64 : i64

    // Backwards from the end: 'x' then the pair, whose start is unit 5.
    %bx, %p1 = eco.span.read_char_back %s, %c0, %len : !eco.span.cursor<string, u16>
    %be, %p2 = eco.span.read_char_back %s, %c0, %p1 : !eco.span.cursor<string, u16>
    %bx64 = arith.extui %bx : i32 to i64
    %be64 = arith.extui %be : i32 to i64
    eco.dbg %bx64 : i64
    eco.dbg %be64 : i64

    // extract of "bcd" from "abcdef" (an ASCII literal, so a UTF-8 form read through a u8 cursor): a UTF-8 copy.
    %a = eco.string_literal "abcdef" : !eco.value
    %ac = eco.span.cursor %a : !eco.value -> !eco.span.cursor<string, u8>
    %ac1 = eco.span.advance %ac, %i1 : !eco.span.cursor<string, u8>, i64
    %bcd, %ac2 = eco.span.extract %a, %ac1, %i3 : i64 -> !eco.value, !eco.span.cursor<string, u8>
    %bw = eco.string.width %bcd : !eco.value
    %bw64 = arith.extui %bw : i1 to i64
    eco.dbg %bw64 : i64
    %bc = eco.span.cursor %bcd : !eco.value -> !eco.span.cursor<string, u8>
    %b0, %bc1 = eco.span.read_char %bcd, %bc : !eco.span.cursor<string, u8>
    %b064 = arith.extui %b0 : i32 to i64
    eco.dbg %b064 : i64
    eco.dbg %bcd : !eco.value

    // view of "llo" from "héllo😀x": a UTF-16 slice at offset 2.
    %c2b = eco.span.advance %c0, %i1 : !eco.span.cursor<string, u16>, i64
    %c2c = eco.span.advance %c2b, %i1 : !eco.span.cursor<string, u16>, i64
    %llo, %vc = eco.span.view %s, %c2c, %i3 : i64 -> !eco.value, !eco.span.cursor<string, u16>
    %lw = eco.string.width %llo : !eco.value
    %lw64 = arith.extui %lw : i1 to i64
    eco.dbg %lw64 : i64
    %lc = eco.span.cursor %llo : !eco.value -> !eco.span.cursor<string, u16>
    %l0, %lc1 = eco.span.read_char %llo, %lc : !eco.span.cursor<string, u16>
    %l064 = arith.extui %l0 : i32 to i64
    eco.dbg %l064 : i64

    // Builders: "a😀b" in u16 (4 units), "xyz" in u8.
    %n4 = arith.constant 4 : i32
    %ca = arith.constant 97 : i32
    %cb = arith.constant 98 : i32
    %ce = arith.constant 128512 : i32
    %u, %u0 = eco.span.alloc %n4 : i32 -> !eco.value, !eco.span.cursor<string, u16>
    %u1 = eco.span.write_char %u, %u0, %ca : !eco.span.cursor<string, u16>
    %u2 = eco.span.write_char %u, %u1, %ce : !eco.span.cursor<string, u16>
    %u3 = eco.span.write_char %u, %u2, %cb : !eco.span.cursor<string, u16>
    eco.span.finish %u, %u3 : !eco.value, !eco.span.cursor<string, u16>
    eco.dbg %u : !eco.value
    %n3 = arith.constant 3 : i32
    %cx = arith.constant 120 : i32
    %cy = arith.constant 121 : i32
    %cz = arith.constant 122 : i32
    %v, %v0 = eco.span.alloc %n3 : i32 -> !eco.value, !eco.span.cursor<string, u8>
    %v1 = eco.span.write_char %v, %v0, %cx : !eco.span.cursor<string, u8>
    %v2 = eco.span.write_char %v, %v1, %cy : !eco.span.cursor<string, u8>
    %v3 = eco.span.write_char %v, %v2, %cz : !eco.span.cursor<string, u8>
    eco.span.finish %v, %v3 : !eco.value, !eco.span.cursor<string, u8>
    eco.dbg %v : !eco.value

    // The Empty constant has length 0. A cursor across minor GCs is rebased.
    %emp, %ec = eco.span.extract %a, %ac, %i0 : i64 -> !eco.value, !eco.span.cursor<string, u8>
    %elen = eco.span.length string %emp : !eco.value -> i64
    eco.dbg %elen : i64
    %g = eco.string.append %s, %s : !eco.value
    %gc0 = eco.span.cursor %g : !eco.value -> !eco.span.cursor<string, u16>
    llvm.call @eco_minor_gc() : () -> ()
    llvm.call @eco_minor_gc() : () -> ()
    %gh, %gc1 = eco.span.read_char %g, %gc0 : !eco.span.cursor<string, u16>
    %gh64 = arith.extui %gh : i32 to i64
    eco.dbg %gh64 : i64
    return %i0 : i64
  }
}
