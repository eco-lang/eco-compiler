// String callback templates with a `callee` (stringTemplates, JVM phase 5 H12): each is a loop over the
// Chars of the flat String at the call site (EStr.codePointAt / codePointBefore), calling the callee
// with invokestatic, captures first (EcoToJvmString.cpp). The output must be exactly strings.mlir's
// (the same program without callees, through the String and Parser kernels).
// test/jvm/dialect/string-direct.mlir checks the form.
// Expected output: native `ecoc -emit=jit` of strings-direct.mlir (2026-12-13); both files must print it.
// Covered: foldl and foldr over a String with ASCII, Latin-1, an astral pair, a lone surrogate and a
// newline (the callback logs each Char: foldr last to first), a fold over Empty, folds over a rope (two
// literals appended past the copy limit), a fold whose callee takes a capture, any / all stopping at
// the deciding Char (the callback logs), any / all over Empty, map (Char + 1, an astral result) and
// filter (keeping a lone surrogate as itself), map of Empty, and elm/parser's isSubChar at an astral
// pair (2 units on), a low surrogate, a lone surrogate, a newline (-2), past the end, a negative
// offset and Empty (-1).
// CHECK: [eco.dbg] 'a'
// CHECK: [eco.dbg] 'é'
// CHECK: [eco.dbg] '😀'
// CHECK: [eco.dbg] 'b'
// CHECK: [eco.dbg] '�'
// CHECK: [eco.dbg] 'c'
// CHECK: [eco.dbg] '\n'
// CHECK: [eco.dbg] '\n'
// CHECK: [eco.dbg] 'c'
// CHECK: [eco.dbg] '�'
// CHECK: [eco.dbg] 'b'
// CHECK: [eco.dbg] '😀'
// CHECK: [eco.dbg] 'é'
// CHECK: [eco.dbg] 'a'
// CHECK: [eco.dbg] 326629117
// CHECK: [eco.dbg] 141938509
// CHECK: [eco.dbg] 7
// CHECK: [eco.dbg] 272991
// CHECK: [eco.dbg] 272991
// CHECK: [eco.dbg] 184394
// CHECK: [eco.dbg] 'a'
// CHECK: [eco.dbg] 'é'
// CHECK: [eco.dbg] True
// CHECK: [eco.dbg] False
// CHECK: [eco.dbg] True
// CHECK: [eco.dbg] False
// CHECK: [eco.dbg] 'a'
// CHECK: [eco.dbg] 'é'
// CHECK: [eco.dbg] '😀'
// CHECK: [eco.dbg] 'b'
// CHECK: [eco.dbg] '�'
// CHECK: [eco.dbg] 'c'
// CHECK: [eco.dbg] '\n'
// CHECK: [eco.dbg] "bê😁c�d\v"
// CHECK: [eco.dbg] <empty>
// CHECK: [eco.dbg] "abc\n"
// CHECK: [eco.dbg] 8
// CHECK: [eco.dbg] 4
// CHECK: [eco.dbg] -1
// CHECK: [eco.dbg] 4
// CHECK: [eco.dbg] -1
// CHECK: [eco.dbg] -2
// CHECK: [eco.dbg] -1
// CHECK: [eco.dbg] -1
// CHECK: [eco.dbg] -1
// CHECK: [eco.dbg] -1
module {
  func.func private @logsum(%c: i32, %acc: i64) -> i64 {
    eco.dbg %c : i32
    %e = arith.extui %c : i32 to i64
    %k = arith.constant 7 : i64
    %m = arith.muli %acc, %k : i64
    %r = arith.addi %m, %e : i64
    return %r : i64
  }
  func.func private @sum(%c: i32, %acc: i64) -> i64 {
    %e = arith.extui %c : i32 to i64
    %r = arith.addi %acc, %e : i64
    return %r : i64
  }
  func.func private @big(%c: i32) -> !eco.value {
    eco.dbg %c : i32
    %k = arith.constant 127 : i32
    %b = arith.cmpi sgt, %c, %k : i32
    %r = eco.box %b : i1 -> !eco.value
    return %r : !eco.value
  }
  func.func private @ascii(%c: i32) -> !eco.value {
    %k = arith.constant 128 : i32
    %b = arith.cmpi slt, %c, %k : i32
    %r = eco.box %b : i1 -> !eco.value
    return %r : !eco.value
  }
  func.func private @succ(%c: i32) -> i32 {
    %one = arith.constant 1 : i32
    %r = arith.addi %c, %one : i32
    return %r : i32
  }
  func.func private @addk$cap(%k: i64, %c: i32, %acc: i64) -> i64 {
    %e = arith.extui %c : i32 to i64
    %s = arith.addi %acc, %e : i64
    %r = arith.addi %s, %k : i64
    return %r : i64
  }
  func.func private @emojiOrNl(%c: i32) -> !eco.value {
    %e = arith.constant 128512 : i32
    %n = arith.constant 10 : i32
    %b1 = arith.cmpi eq, %c, %e : i32
    %b2 = arith.cmpi eq, %c, %n : i32
    %b = arith.ori %b1, %b2 : i1
    %r = eco.box %b : i1 -> !eco.value
    return %r : !eco.value
  }
  func.func @main() -> i64 {
    %s = eco.string_literal "a\C3\A9\F0\9F\98\80b\ED\A0\80c\0A" : !eco.value
    %e = eco.constant Empty : !eco.value
    %l1 = eco.string_literal "xxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxx" : !eco.value
    %l2 = eco.string_literal "yyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyy\F0\9F\98\80" : !eco.value
    %rope = "eco.string.append"(%l1, %l2) : (!eco.value, !eco.value) -> !eco.value
    %z = arith.constant 0 : i64
    %c7 = arith.constant 7 : i64
    %clog = "eco.papCreate"() {arity = 2 : i64, function = @logsum, num_captured = 0 : i64} : () -> !eco.value
    %f1 = "eco.string.foldl"(%clog, %z, %s) <{callee = @logsum, result_kind = 1 : i64}> : (!eco.value, i64, !eco.value) -> i64
    %f2 = "eco.string.foldr"(%clog, %z, %s) <{callee = @logsum, result_kind = 1 : i64}> : (!eco.value, i64, !eco.value) -> i64
    %f3 = "eco.string.foldl"(%clog, %c7, %e) <{callee = @logsum, result_kind = 1 : i64}> : (!eco.value, i64, !eco.value) -> i64
    eco.dbg %f1, %f2, %f3 : i64, i64, i64
    %csum = "eco.papCreate"() {arity = 2 : i64, function = @sum, num_captured = 0 : i64} : () -> !eco.value
    %r1 = "eco.string.foldl"(%csum, %z, %rope) <{callee = @sum, result_kind = 1 : i64}> : (!eco.value, i64, !eco.value) -> i64
    %r2 = "eco.string.foldr"(%csum, %z, %rope) <{callee = @sum, result_kind = 1 : i64}> : (!eco.value, i64, !eco.value) -> i64
    %ck = "eco.papCreate"(%c7) {arity = 3 : i64, function = @addk$cap, num_captured = 1 : i64, slot_kinds = array<i8: 1>} : (i64) -> !eco.value
    %k = "eco.project.closure"(%ck) {index = 0 : i64, is_unboxed = true} : (!eco.value) -> i64
    %r3 = "eco.string.foldl"(%ck, %z, %s, %k) <{callee = @addk$cap, result_kind = 1 : i64}> : (!eco.value, i64, !eco.value, i64) -> i64
    eco.dbg %r1, %r2, %r3 : i64, i64, i64
    %cbig = "eco.papCreate"() {arity = 1 : i64, function = @big, num_captured = 0 : i64} : () -> !eco.value
    %cascii = "eco.papCreate"() {arity = 1 : i64, function = @ascii, num_captured = 0 : i64} : () -> !eco.value
    %a1 = "eco.string.any"(%cbig, %s) <{callee = @big, result_kind = 0 : i64}> : (!eco.value, !eco.value) -> !eco.value
    %a2 = "eco.string.all"(%cascii, %s) <{callee = @ascii, result_kind = 0 : i64}> : (!eco.value, !eco.value) -> !eco.value
    %a3 = "eco.string.all"(%cascii, %e) <{callee = @ascii, result_kind = 0 : i64}> : (!eco.value, !eco.value) -> !eco.value
    %a4 = "eco.string.any"(%cbig, %e) <{callee = @big, result_kind = 0 : i64}> : (!eco.value, !eco.value) -> !eco.value
    eco.dbg %a1, %a2, %a3, %a4 : !eco.value, !eco.value, !eco.value, !eco.value
    %csucc = "eco.papCreate"() {arity = 1 : i64, function = @succ, num_captured = 0 : i64} : () -> !eco.value
    %m1 = "eco.string.map"(%csucc, %s) <{callee = @succ, result_kind = 3 : i64}> : (!eco.value, !eco.value) -> !eco.value
    %m2 = "eco.string.map"(%csucc, %e) <{callee = @succ, result_kind = 3 : i64}> : (!eco.value, !eco.value) -> !eco.value
    %p1 = "eco.string.filter"(%cascii, %s) <{callee = @ascii, result_kind = 0 : i64}> : (!eco.value, !eco.value) -> !eco.value
    %p2 = "eco.string.filter"(%cbig, %s) <{callee = @big, result_kind = 0 : i64}> : (!eco.value, !eco.value) -> !eco.value
    %ml = eco.span.length string %m1 : !eco.value -> i64
    %pl = eco.span.length string %p2 : !eco.value -> i64
    eco.dbg %m1, %m2, %p1, %ml, %pl : !eco.value, !eco.value, !eco.value, i64, i64
    %ce = "eco.papCreate"() {arity = 1 : i64, function = @emojiOrNl, num_captured = 0 : i64} : () -> !eco.value
    %o0 = arith.constant 0 : i64
    %o3 = arith.constant 2 : i64
    %o4 = arith.constant 5 : i64
    %o6 = arith.constant 7 : i64
    %o8 = arith.constant 8 : i64
    %o9 = arith.constant 9 : i64
    %on = arith.constant -1 : i64
    %i0 = "eco.parser.is_sub_char"(%ce, %o0, %s) <{callee = @emojiOrNl, result_kind = 0 : i64}> : (!eco.value, i64, !eco.value) -> i64
    %i3 = "eco.parser.is_sub_char"(%ce, %o3, %s) <{callee = @emojiOrNl, result_kind = 0 : i64}> : (!eco.value, i64, !eco.value) -> i64
    %i4 = "eco.parser.is_sub_char"(%ce, %o4, %s) <{callee = @emojiOrNl, result_kind = 0 : i64}> : (!eco.value, i64, !eco.value) -> i64
    %i6 = "eco.parser.is_sub_char"(%ce, %o6, %s) <{callee = @emojiOrNl, result_kind = 0 : i64}> : (!eco.value, i64, !eco.value) -> i64
    %i8 = "eco.parser.is_sub_char"(%ce, %o8, %s) <{callee = @emojiOrNl, result_kind = 0 : i64}> : (!eco.value, i64, !eco.value) -> i64
    %i9 = "eco.parser.is_sub_char"(%ce, %o9, %s) <{callee = @emojiOrNl, result_kind = 0 : i64}> : (!eco.value, i64, !eco.value) -> i64
    %in = "eco.parser.is_sub_char"(%ce, %on, %s) <{callee = @emojiOrNl, result_kind = 0 : i64}> : (!eco.value, i64, !eco.value) -> i64
    %ie = "eco.parser.is_sub_char"(%ce, %o0, %e) <{callee = @emojiOrNl, result_kind = 0 : i64}> : (!eco.value, i64, !eco.value) -> i64
    eco.dbg %i0, %i3, %i4, %i6, %i8, %i9, %in, %ie : i64, i64, i64, i64, i64, i64, i64, i64
    return %z : i64
  }
}
