// RUN: %ecoc %s -emit=mlir-llvm 2>&1 | %FileCheck %s --check-prefix=GUARD
// RUN: %ecoc %s -emit=jit 2>&1 | %FileCheck %s --check-prefix=JIT
//
// Scalar CAF memoization (CGEN_068, HEAP_035; plans/eco-0.3.0-elm-exp-issue-fixes.md F6):
// a nullary thunk tagged `eco.caf_memo` that returns i64 (Int), f64 (Float) or i32 (Char)
// keeps its value's bits in an `__eco_cafs$<name>` slot and sets an `__eco_cafs_init$<name>`
// flag, because every bit pattern is a valid scalar; the slot holds raw bits, so it is never
// a GC root and the value does not go through eco_caf_promote. Each body's eco.dbg marker
// proves single evaluation; the i64 thunk returns 0, which a pointer-style "slot != 0" test
// would take for "not computed" and recompute every time.

module {
  eco.global @__eco_cafs$make_int
  eco.global @__eco_cafs$make_float
  eco.global @__eco_cafs$make_char

  func.func private @make_int() -> i64 attributes { eco.caf_memo } {
    %marker = arith.constant 901 : i64
    eco.dbg %marker : i64
    %c = arith.constant 0 : i64
    eco.return %c : i64
  }

  func.func private @make_float() -> f64 attributes { eco.caf_memo } {
    %marker = arith.constant 902 : i64
    eco.dbg %marker : i64
    %c = arith.constant 2.5 : f64
    eco.return %c : f64
  }

  func.func private @make_char() -> i32 attributes { eco.caf_memo } {
    %marker = arith.constant 903 : i64
    eco.dbg %marker : i64
    %c = arith.constant 67 : i32
    eco.return %c : i32
  }

  func.func @main() -> i64 {
    %i1 = "eco.call"() {callee = @make_int} : () -> i64
    eco.dbg %i1 : i64
    %i2 = "eco.call"() {callee = @make_int} : () -> i64
    eco.dbg %i2 : i64
    %i3 = "eco.call"() {callee = @make_int} : () -> i64
    eco.dbg %i3 : i64
    %f1 = "eco.call"() {callee = @make_float} : () -> f64
    eco.dbg %f1 : f64
    %f2 = "eco.call"() {callee = @make_float} : () -> f64
    eco.dbg %f2 : f64
    %c1 = "eco.call"() {callee = @make_char} : () -> i32
    eco.dbg %c1 : i32
    %c2 = "eco.call"() {callee = @make_char} : () -> i32
    eco.dbg %c2 : i32
    %z = arith.constant 0 : i64
    return %z : i64
  }
}

// ---- Guard shape (post-EcoToLLVM MLIR) -------------------------------------
// The value slots are the lowered eco.globals, internal i64 globals initialized to 0:
// GUARD-DAG: llvm.mlir.global internal @__eco_cafs$make_int(0 : i64)
// GUARD-DAG: llvm.mlir.global internal @__eco_cafs$make_float(0 : i64)
// GUARD-DAG: llvm.mlir.global internal @__eco_cafs$make_char(0 : i64)
// The thunk tests its flag, not its slot, and publishes the bits, then sets the flag, with no
// promotion and no pointer barrier:
// GUARD-LABEL: llvm.func @make_float
// GUARD: llvm.mlir.addressof @__eco_cafs_init$make_float
// GUARD-NEXT: llvm.load {{.*}} -> i8
// GUARD: llvm.icmp "ne"
// GUARD-NEXT: llvm.cond_br
// GUARD: llvm.mlir.addressof @__eco_cafs$make_float
// GUARD-NEXT: llvm.bitcast {{.*}} : f64 to i64
// GUARD-NEXT: llvm.store
// GUARD-NEXT: llvm.mlir.addressof @__eco_cafs_init$make_float
// GUARD-NEXT: llvm.mlir.constant(1 : i8)
// GUARD-NEXT: llvm.store
// GUARD-NEXT: llvm.return
// The hit block loads the slot and turns the bits back into an f64:
// GUARD-NEXT: ^bb2:
// GUARD-NEXT: llvm.mlir.addressof @__eco_cafs$make_float
// GUARD-NEXT: llvm.load {{.*}} -> i64
// GUARD-NEXT: llvm.bitcast {{.*}} : i64 to f64
// GUARD-NEXT: llvm.return
// A Char is kept zero-extended and truncated back:
// GUARD-LABEL: llvm.func @make_char
// GUARD: llvm.zext {{.*}} : i32 to i64
// GUARD: llvm.trunc {{.*}} : i64 to i32
// Callers test the flag first (the caller fast path) and call the thunk only on a miss:
// GUARD-LABEL: llvm.func @main
// GUARD: llvm.mlir.addressof @__eco_cafs_init$make_int
// GUARD: llvm.call @make_int
// The flags are internal i8 globals initialized to 0, made by the lowering:
// GUARD-DAG: llvm.mlir.global internal @__eco_cafs_init$make_int(0 : i8)
// GUARD-DAG: llvm.mlir.global internal @__eco_cafs_init$make_float(0 : i8)
// GUARD-DAG: llvm.mlir.global internal @__eco_cafs_init$make_char(0 : i8)
// No scalar slot or flag is ever registered as a root, and nothing is promoted:
// GUARD-NOT: eco_gc_add_root
// GUARD-NOT: eco_caf_promote

// ---- Runtime behavior ------------------------------------------------------
// Each marker printed ONCE, then every call observes the cached value (0 included):
// JIT: 901
// JIT-NEXT: 0
// JIT-NEXT: 0
// JIT-NEXT: 0
// JIT-NEXT: 902
// JIT-NEXT: 2.5
// JIT-NEXT: 2.5
// JIT-NEXT: 903
// JIT-NEXT: 'C'
// JIT-NEXT: 'C'
