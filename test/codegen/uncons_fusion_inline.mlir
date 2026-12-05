// RUN: %ecoc %s -emit=mlir-eco 2>&1 | %FileCheck %s --check-prefix=IR
// RUN: %ecoc %s -emit=mlir-llvm 2>&1 | %FileCheck %s --check-prefix=LL
// RUN: %ecoc %s -emit=jit 2>&1 | %FileCheck %s
//
// EcoUnconsFusion reads a flat String's first code point inline and builds its rest inline
// (plans/native-vs-js-gaps.md N5): eco.string.shape picks the inline path, a span cursor reads the code
// point, and eco.string.rest_view builds the rest as a slice (UTF-16) or a UTF-8 view, collapsed onto the
// root base. The Empty constant, a rope and a one-unit String keep the runtime calls. The JIT run walks
// every form: an ASCII literal (a UTF-8 leaf), a UTF-16 leaf, an astral code point first, a one-unit
// String, the empty String, and the rest of a rest (a slice of a slice, a view of a view).

module {
  func.func private @Elm_Kernel_String_uncons(%s: !eco.value) -> !eco.value attributes {is_kernel = true}

  // Prints the first Char of `s` and returns the rest, or "<none>" when `s` is empty.
  func.func @first_rest(%s: !eco.value) -> !eco.value {
    %m = "eco.call"(%s) {callee = @Elm_Kernel_String_uncons} : (!eco.value) -> !eco.value
    %tag = eco.get_tag %m : !eco.value -> i32
    %zero = arith.constant 0 : i32
    %isJ = arith.cmpi eq, %tag, %zero : i32
    %res = scf.if %isJ -> (!eco.value) {
      %t = eco.project.custom %m[0] : !eco.value -> !eco.value
      %c = eco.project.tuple2 %t[0] : !eco.value -> i32
      %rest = eco.project.tuple2 %t[1] : !eco.value -> !eco.value
      eco.dbg %c : i32
      scf.yield %rest : !eco.value
    } else {
      %e = eco.string_literal "<none>" : !eco.value
      scf.yield %e : !eco.value
    }
    eco.return %res : !eco.value
  }
  // IR-LABEL: @first_rest
  // IR: eco.string.shape
  // IR: eco.span.read_char
  // IR: eco.string.rest_view
  // IR: eco_string_uncons_rest
  // IR-NOT: callee = @Elm_Kernel_String_uncons
  // The rest is a 24-byte inline allocation (HEAP_034), its base read after the bump.
  // LL-LABEL: llvm.func @first_rest
  // LL: llvm.call @__eco_alloc_inline
  // LL-NEXT: llvm.call @__eco_resolve_fwd

  func.func @main() -> i64 {
    %ascii = eco.string_literal "hello" : !eco.value
    %r1 = "eco.call"(%ascii) {callee = @first_rest} : (!eco.value) -> !eco.value
    eco.dbg %r1 : !eco.value
    // CHECK: [eco.dbg] 'h'
    // CHECK: [eco.dbg] "ello"
    %r2 = "eco.call"(%r1) {callee = @first_rest} : (!eco.value) -> !eco.value
    eco.dbg %r2 : !eco.value
    // CHECK: [eco.dbg] 'e'
    // CHECK: [eco.dbg] "llo"

    %wide = eco.string_literal "étéz" : !eco.value
    %w1 = "eco.call"(%wide) {callee = @first_rest} : (!eco.value) -> !eco.value
    eco.dbg %w1 : !eco.value
    // CHECK: [eco.dbg] 'é'
    // CHECK: [eco.dbg] "téz"
    %w2 = "eco.call"(%w1) {callee = @first_rest} : (!eco.value) -> !eco.value
    eco.dbg %w2 : !eco.value
    // CHECK: [eco.dbg] 't'
    // CHECK: [eco.dbg] "éz"

    %astral = eco.string_literal "😀ab" : !eco.value
    %a1 = "eco.call"(%astral) {callee = @first_rest} : (!eco.value) -> !eco.value
    eco.dbg %a1 : !eco.value
    // CHECK: [eco.dbg] '😀'
    // CHECK: [eco.dbg] "ab"

    %one = eco.string_literal "z" : !eco.value
    %o1 = "eco.call"(%one) {callee = @first_rest} : (!eco.value) -> !eco.value
    eco.dbg %o1 : !eco.value
    // CHECK: [eco.dbg] 'z'
    // CHECK: [eco.dbg] <empty>

    %empty = eco.string_literal "" : !eco.value
    %e1 = "eco.call"(%empty) {callee = @first_rest} : (!eco.value) -> !eco.value
    eco.dbg %e1 : !eco.value
    // CHECK: [eco.dbg] "<none>"

    %z = arith.constant 0 : i64
    eco.return %z : i64
  }
}
