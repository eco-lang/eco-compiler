// Uncons fusion (JVM phase 5 H9; EcoToJvmUncons.cpp): `String.uncons` read only by its tag and its
// tuple becomes Elm_Kernel_String_unconsChar / unconsRest, and with a `String.dropLeft` (recognised by
// its body, directly or through a forwarding wrapper) whose result has no other use, charFrom /
// restFrom. Covered: the lexer's `uncons (dropLeft i s)` for i below 0, inside, on both halves of an
// astral pair, on a lone surrogate, at and past the end, and on Empty; the rest through the wrapper;
// a plain uncons of a mixed String, of Empty and of a lone astral Char; a Maybe that escapes (not
// fused); a dropped String with a second use (uncons fused, dropLeft kept); and the Nothing test the
// compiler emits under the JVM profile, `tag == 0xFFFD` (the tag of Empty; a JVM-only match). The runner also lowers it
// with ECO_UNCONS_FUSION=0. Expected output: native `ecoc -emit=jit` of this file (2026-12-13).
// CHECK: [eco.dbg] 'a'
// CHECK: [eco.dbg] 'a'
// CHECK: [eco.dbg] '😀'
// CHECK: [eco.dbg] '�'
// CHECK: [eco.dbg] 'b'
// CHECK: [eco.dbg] '�'
// CHECK: [eco.dbg] 'c'
// CHECK: [eco.dbg] '�'
// CHECK: [eco.dbg] '�'
// CHECK: [eco.dbg] "b�c"
// CHECK: [eco.dbg] "�c"
// CHECK: [eco.dbg] "none"
// CHECK: [eco.dbg] 0
// CHECK: [eco.dbg] ('a',"😀b�c")
// CHECK: [eco.dbg] ('?',<empty>)
// CHECK: [eco.dbg] ('😀',<empty>)
// CHECK: [eco.dbg] Ctor0 ('😀',<empty>)
// CHECK: [eco.dbg] <empty>
// CHECK: [eco.dbg] "�c"
// CHECK: [eco.dbg] "empty"
// CHECK: [eco.dbg] '😀'
// CHECK: [eco.dbg] '-'
module {
  func.func private @Elm_Kernel_String_uncons(%s: !eco.value) -> !eco.value attributes {is_kernel = true}
  func.func private @Elm_Kernel_String_slice(%a: i64, %b: i64, %s: !eco.value) -> !eco.value attributes {is_kernel = true}
  // elm/core's String.dropLeft as the compiler emits it.
  func.func private @String_dropLeft_$_1(%arg0: i64, %arg1: !eco.value) -> !eco.value {
    %c1_i64 = arith.constant 1 : i64
    %0 = eco.int.lt %arg0, %c1_i64 : i64
    %1 = eco.case %0 : i1 [1, 0] -> (!eco.value) {case_kind = "bool"} {
      eco.yield %arg1 : !eco.value
    }, {
      %2 = eco.span.length string %arg1 : !eco.value -> i64
      %3 = "eco.call"(%arg0, %2, %arg1) <{callee = @Elm_Kernel_String_slice}> : (i64, i64, !eco.value) -> !eco.value
      eco.yield %3 : !eco.value
    }
    eco.return %1 : !eco.value
  }
  // A wrapper that only forwards to it.
  func.func private @drop2(%n: i64, %s: !eco.value) -> !eco.value {
    %r = "eco.call"(%n, %s) <{callee = @String_dropLeft_$_1}> : (i64, !eco.value) -> !eco.value
    eco.return %r : !eco.value
  }
  // case uncons (dropLeft i s) of Just (c, _) -> c; Nothing -> -2   (the lexer's unsafeIndex)
  func.func private @charAt(%s: !eco.value, %i: i64) -> i32 {
    %0 = "eco.call"(%i, %s) <{callee = @String_dropLeft_$_1}> : (i64, !eco.value) -> !eco.value
    %1 = "eco.call"(%0) <{callee = @Elm_Kernel_String_uncons}> : (!eco.value) -> !eco.value
    %2 = eco.get_tag %1 : !eco.value -> i32
    %c0 = arith.constant 0 : i32
    %3 = arith.cmpi eq, %2, %c0 : i32
    %4 = eco.case %3 : i1 [1, 0] -> (i32) {case_kind = "bool"} {
      %5 = eco.project.custom %1[0] : !eco.value -> !eco.value
      %6 = eco.project.tuple2 %5[0] : !eco.value -> i32
      eco.yield %6 : i32
    }, {
      %m = arith.constant -2 : i32
      eco.yield %m : i32
    }
    eco.return %4 : i32
  }
  // The rest after dropLeft through the wrapper: case uncons (drop2 i s) of Just (_, r) -> r; Nothing -> "none"
  func.func private @restAt(%s: !eco.value, %i: i64) -> !eco.value {
    %0 = "eco.call"(%i, %s) <{callee = @drop2}> : (i64, !eco.value) -> !eco.value
    %1 = "eco.call"(%0) <{callee = @Elm_Kernel_String_uncons}> : (!eco.value) -> !eco.value
    %2 = eco.get_tag %1 : !eco.value -> i32
    %c0 = arith.constant 0 : i32
    %3 = arith.cmpi ne, %2, %c0 : i32
    %4 = eco.case %3 : i1 [1, 0] -> (!eco.value) {case_kind = "bool"} {
      %n = eco.string_literal "none" : !eco.value
      eco.yield %n : !eco.value
    }, {
      %5 = eco.project.custom %1[0] : !eco.value -> !eco.value
      %6 = eco.project.tuple2 %5[1] : !eco.value -> !eco.value
      eco.yield %6 : !eco.value
    }
    eco.return %4 : !eco.value
  }
  // Plain uncons, both parts: (c, rest) or ('?', "")
  func.func private @split1(%s: !eco.value) -> !eco.value {
    %1 = "eco.call"(%s) <{callee = @Elm_Kernel_String_uncons}> : (!eco.value) -> !eco.value
    %2 = eco.get_tag %1 : !eco.value -> i32
    %c0 = arith.constant 0 : i32
    %3 = arith.cmpi eq, %2, %c0 : i32
    %4 = eco.case %3 : i1 [1, 0] -> (!eco.value) {case_kind = "bool"} {
      %5 = eco.project.custom %1[0] : !eco.value -> !eco.value
      %6 = eco.project.tuple2 %5[0] : !eco.value -> i32
      %7 = eco.project.tuple2 %5[1] : !eco.value -> !eco.value
      %c = eco.box %6 : i32 -> !eco.value
      %t = "eco.construct.tuple2"(%c, %7) {unboxed_bitmap = 0 : i64} : (!eco.value, !eco.value) -> !eco.value
      eco.yield %t : !eco.value
    }, {
      %q = arith.constant 63 : i32
      %c = eco.box %q : i32 -> !eco.value
      %e = eco.constant Empty : !eco.value
      %t = "eco.construct.tuple2"(%c, %e) {unboxed_bitmap = 0 : i64} : (!eco.value, !eco.value) -> !eco.value
      eco.yield %t : !eco.value
    }
    eco.return %4 : !eco.value
  }
  // Not fused: the Maybe escapes (returned).
  func.func private @escapes(%s: !eco.value) -> !eco.value {
    %1 = "eco.call"(%s) <{callee = @Elm_Kernel_String_uncons}> : (!eco.value) -> !eco.value
    eco.return %1 : !eco.value
  }
  // Fused uncons, but the dropped String has a second use, so dropLeft stays.
  func.func private @dropShared(%s: !eco.value, %i: i64) -> !eco.value {
    %0 = "eco.call"(%i, %s) <{callee = @String_dropLeft_$_1}> : (i64, !eco.value) -> !eco.value
    %1 = "eco.call"(%0) <{callee = @Elm_Kernel_String_uncons}> : (!eco.value) -> !eco.value
    %2 = eco.get_tag %1 : !eco.value -> i32
    %c0 = arith.constant 0 : i32
    %3 = arith.cmpi eq, %2, %c0 : i32
    %4 = eco.case %3 : i1 [1, 0] -> (!eco.value) {case_kind = "bool"} {
      eco.yield %0 : !eco.value
    }, {
      %n = eco.string_literal "empty" : !eco.value
      eco.yield %n : !eco.value
    }
    eco.return %4 : !eco.value
  }
  // The Nothing test the compiler emits under the JVM profile: tag == 0xFFFD (Empty's tag).
  func.func private @firstOr(%s: !eco.value) -> i32 {
    %1 = "eco.call"(%s) <{callee = @Elm_Kernel_String_uncons}> : (!eco.value) -> !eco.value
    %2 = eco.get_tag %1 : !eco.value -> i32
    %cn = arith.constant 65533 : i32
    %3 = arith.cmpi eq, %2, %cn : i32
    %4 = eco.case %3 : i1 [1, 0] -> (i32) {case_kind = "bool"} {
      %m = arith.constant 45 : i32
      eco.yield %m : i32
    }, {
      %5 = eco.project.custom %1[0] : !eco.value -> !eco.value
      %6 = eco.project.tuple2 %5[0] : !eco.value -> i32
      eco.yield %6 : i32
    }
    eco.return %4 : i32
  }
  func.func @main() -> i64 {
    %s = eco.string_literal "a\F0\9F\98\80b\ED\A0\80c" : !eco.value
    %e = eco.constant Empty : !eco.value
    %m1 = arith.constant -1 : i64
    %c0 = arith.constant 0 : i64
    %c1 = arith.constant 1 : i64
    %c2 = arith.constant 2 : i64
    %c3 = arith.constant 3 : i64
    %c4 = arith.constant 4 : i64
    %c5 = arith.constant 5 : i64
    %c6 = arith.constant 6 : i64
    %c9 = arith.constant 9 : i64
    %a0 = func.call @charAt(%s, %m1) : (!eco.value, i64) -> i32
    %a1 = func.call @charAt(%s, %c0) : (!eco.value, i64) -> i32
    %a2 = func.call @charAt(%s, %c1) : (!eco.value, i64) -> i32
    %a3 = func.call @charAt(%s, %c2) : (!eco.value, i64) -> i32
    %a4 = func.call @charAt(%s, %c3) : (!eco.value, i64) -> i32
    %a5 = func.call @charAt(%s, %c4) : (!eco.value, i64) -> i32
    %a6 = func.call @charAt(%s, %c5) : (!eco.value, i64) -> i32
    %a7 = func.call @charAt(%s, %c6) : (!eco.value, i64) -> i32
    %a8 = func.call @charAt(%e, %c0) : (!eco.value, i64) -> i32
    eco.dbg %a0, %a1, %a2, %a3, %a4, %a5, %a6, %a7, %a8 : i32, i32, i32, i32, i32, i32, i32, i32, i32
    %r1 = func.call @restAt(%s, %c1) : (!eco.value, i64) -> !eco.value
    %r2 = func.call @restAt(%s, %c3) : (!eco.value, i64) -> !eco.value
    %r3 = func.call @restAt(%s, %c5) : (!eco.value, i64) -> !eco.value
    %r4 = func.call @restAt(%s, %c9) : (!eco.value, i64) -> !eco.value
    %l3 = eco.span.length string %r3 : !eco.value -> i64
    eco.dbg %r1, %r2, %r4, %l3 : !eco.value, !eco.value, !eco.value, i64
    %p1 = func.call @split1(%s) : (!eco.value) -> !eco.value
    %p2 = func.call @split1(%e) : (!eco.value) -> !eco.value
    %x = eco.string_literal "\F0\9F\98\80" : !eco.value
    %p3 = func.call @split1(%x) : (!eco.value) -> !eco.value
    eco.dbg %p1, %p2, %p3 : !eco.value, !eco.value, !eco.value
    %q1 = func.call @escapes(%x) : (!eco.value) -> !eco.value
    %q2 = func.call @escapes(%e) : (!eco.value) -> !eco.value
    %d1 = func.call @dropShared(%s, %c4) : (!eco.value, i64) -> !eco.value
    %d2 = func.call @dropShared(%s, %c9) : (!eco.value, i64) -> !eco.value
    eco.dbg %q1, %q2, %d1, %d2 : !eco.value, !eco.value, !eco.value, !eco.value
    %f1 = func.call @firstOr(%x) : (!eco.value) -> i32
    %f2 = func.call @firstOr(%e) : (!eco.value) -> i32
    eco.dbg %f1, %f2 : i32, i32
    %z = arith.constant 0 : i64
    return %z : i64
  }
}
