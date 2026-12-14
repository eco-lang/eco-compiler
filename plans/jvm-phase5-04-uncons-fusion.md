---
status: done
updated: 2026-12-13
---

# JVM phase 5 — 04: uncons fusion

Parent: [jvm-phase5-00-master.md](jvm-phase5-00-master.md) (H9). Needs 02 and the four kernels
from 03-A. Research: RA §8, RD §5.

1. Share the matcher of `runtime/src/codegen/Passes/EcoUnconsFusion.cpp` (refactor only; native
   output unchanged, proved by `full` at close-out) or write `JvmUnconsFusion.cpp` beside the JVM
   lowering with the same match conditions.
2. Rewrites: uncons alone → `unconsChar` / `unconsRest`; `uncons (dropLeft n s)` with the slice
   otherwise unused → `charFrom` / `restFrom`. `dropLeft` recognised by body shape (a call to
   `Elm_Kernel_String_slice` from `n` to the length, with elm/core's guard), through one level of
   specialised wrapper.
3. Runs in `eco-jvmc` before `convert-eco-to-jvm`; `ECO_UNCONS_FUSION=0` disables it;
   `--emit` can show the fused eco MLIR.
4. Fixtures under `test/jvm/lowering/`: fused, not fused (rest escapes, tuple escapes, slice has a
   second use), empty string, astral first char, lone surrogate. E2E: the elm-conformance
   `UnconsFusion`/`UnconsForms` tests and the compiler's lexer (bootstrap smoke).

## Done when

Fixtures and the full E2E tier pass with the pass on and with it off; the compiler jar's
`unsafeIndex` allocates nothing per character (JFR or the box/alloc census).

## As built (2026-12-13)

Built as `runtime/src/codegen/jvm/EcoToJvmUncons.cpp`, a JVM pass with native's match conditions (option
2 of item 1: the native pass is not shared, because its rewrite builds span operations), run by
`EcoJvmDriver.cpp` before `convert-eco-to-jvm`. Fixtures `test/jvm/lowering/uncons-fusion.mlir` and
`test/jvm/dialect/uncons-fusion.mlir`; E2E `UnconsFusionTest` and `UnconsFormsTest`; the bootstrap smoke
set. `eco-jvmc --emit=eco-mlir` shows the rewritten module. Invariant JVM_STR_007.

Differs from the plan: the pass also matches a tag test against 0xFFFD (`Empty`, `Nothing` under the JVM
profile), which native never sees.

Not done: 13 of the compiler's 14 `String.uncons` sites are fused; the one left is not, because its result
escapes through `Maybe.map`. The lexer's `unsafeIndex` is fused and allocates nothing (report §3.3). The count of 13 is the C++ lane's report;
the only census line kept in scratch (`/tmp/jvm5/cpp/fuse/census.txt`, an earlier build) reads
`rewritten=10 with-dropLeft=1 skipped=4`, and the close-out did not re-run the pass on the compiler to
reconcile the two.
