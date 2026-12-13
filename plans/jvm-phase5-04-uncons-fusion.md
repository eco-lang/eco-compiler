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
