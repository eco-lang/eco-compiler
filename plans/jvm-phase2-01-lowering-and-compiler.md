---
status: done
updated: 2026-12-13
---

# JVM phase 2 — 01: lowering additions and compiler switches

Parent: [jvm-phase2-00-master.md](jvm-phase2-00-master.md) (E1, E2, E3). Research:
`design_docs/jvm-backend/lowering.md` §6, `design_docs/jvm-backend/README.md` §7.4, `design_docs/jvm-backend/kernels-and-platform.md` §1.5

## Goal

Everything the C++ lowering and the Elm compiler must change so that programs using any kernel
package, the compiler itself, and the tier-1/2 `.mlir` fixtures lower.

## Work

1. **Kernel binding (E1).** Replace the `Elm_Kernel_` prefix rule in `JvmSymbols` with a table:
   `Elm_Kernel_<M>_` → `eco/kernel/elm/<M>`, `Eco_Kernel_<M>_` → `eco/kernel/eco/<M>`, plus an
   explicit row for any other prefix the compiler emits (survey the corpora in
   `build/test-jvm/corpus/jvm` and `design_docs/jvm-backend/README.md` §7.4). Kernels in closure position keep
   working. Extend `jvm-check-kernel-abi.sh` to the same table.
2. **Bytes decode fusion switch (E2).** Add a config switch (name it beside `bytesFusion`,
   for example `bytesFusion.decode`, default true) gating the decode-side fusion in
   `GenerateMlir/Expr.elm` (around lines 3396, 529, 2980, 4604) so that with it off no
   `eco.span.*`, `eco.string.utf8_*` or `eco.bytes.*` op is emitted and plain `Elm_Kernel_Bytes_*`
   calls remain. Same pattern as `spanIntrinsics`: hash token only when off; prove default
   output byte-identical on 20 tests including bytes tests; add it to the profile and SPAN-family
   invariant. If any other unconditional intrinsic still emits span ops for json/parser/bytes
   programs or the compiler, gate it the same way and list it.
3. **Lower plain-value ops.** `eco.int.bitmap_index` (exact semantics from `Ops.td` and the
   native lowering), `eco.hash*` only if the corpora show it under the profile, float
   `arith.*` ops, `arith.bitcast` (i64↔f64 raw bits), `arith.remsi`/`divsi` with the native
   semantics, `scf.for`.
4. **Fixture shapes (tier 1).** `main` returning `i64` or nothing; `func.return`; `func.call`;
   untyped `eco.dbg` (one `[eco.dbg] …` line per operand through the untyped printer, text equal
   to native `eco_dbg_print*`); modules with no `eco.type_table`; public functions.
5. **Fixture ops (tier 2).** `eco.joinpoint`/`eco.jump` (loop with parameters as locals; jumps
   from nested cases), non-CAF `eco.global` with `eco.load_global`/`eco.store_global` and
   initialiser order as native, indirect `eco.call`, `eco.crash`, invalid-UTF-8 string literals
   as native stores them.
6. **`eco.case` (E3).** Read `EcoControlFlowToSCF.cpp` and make the dispatch agree for every
   kind and arity, including no-match. Add fixtures for the no-match cases. Re-run both phase-1
   gates.
7. **Scale checks for the compiler module** (59k functions, 963k ops): lowering time, class
   count, constant pools; keep output deterministic. Report `--method-stats` for the self-compile
   MLIR once it lowers.
8. Regenerate the corpus under the new profile for the already-passing suites and re-run them.

## Done when

- The compiler's own MLIR (built per `design_docs/jvm-backend/README.md` §7.4 with the updated profile)
  lowers with no unsupported op; remaining failures are only missing Java kernels at run time.
- Tier-1/2 fixtures lower (their results belong to sub-plan 07).
- Phase-1 gates still pass: 961 and 78.
- `jvm-lowering-test`, `jvm-classfile-test` pass; default-config MLIR is byte-identical.

## Owner and files

One agent, the only C++/Elm builder while it runs. Owns `runtime/src/codegen/jvm/**`,
`compiler/src/Compiler/Config.elm`, `compiler/src/Compiler/GenerateMlir/Expr.elm` (the gate
only), `test/jvm/eco-jvm-profile.json`, `test/jvm/lowering/**`, `design_docs/jvm-backend/README.md §2`.

## As built (2026-12-13)

Done. The compiler's MLIR lowers with no unsupported op (151 classes under `-Xverify:all`); 199 of 355 kind-A
fixtures lower and every run row of `jvm-fixtures` passes (sub-plan 07); `eco.hash`, `eco.int.bitmap_index`,
`arith.bitcast`, `arith.divsi`/`remsi`, `scf.for`, `eco.joinpoint`/`eco.jump`, indirect `eco.call` and non-CAF
globals are lowered. Kernel binding is one table with three rows and the reserved-word rule (JVM_KERN_001);
`bytesFusion.decode` is SPAN_021; `eco.case` dispatch is JVM_CGEN_008. Item 8 (corpus regeneration under
`bytesFusion.decode=false`) was done by the master with the runner's whole-tier compile; the tiers pass
(tier `e2e` 1,913 pass, 6 skips; `stress` 115/115). JVM_CGEN_001 and JVM_CGEN_002 were corrected in the close-out
to say that join points, `scf.for` and indirect calls now lower.
