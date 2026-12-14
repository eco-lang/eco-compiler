---
status: done
updated: 2026-12-13
---

# JVM phase 5 — 07: array templates

Parent: [jvm-phase5-00-master.md](jvm-phase5-00-master.md) (H11). Research: RD §2–§4 (ops and the
phase-3 recipe), `runtime/src/codegen/jvm/EcoToJvmList.cpp` as the model.

1. Java: `JsArrays.longsOf/doublesOf/charsOf/objectsOf` — the typed view of an array operand,
   returning an empty array of the right type for the shared empty array and throwing on a real
   kind mismatch; `-Deco.arrays.check=true` for the tier run.
2. C++ (`EcoToJvmArray.cpp`): `eco.array.foldl`, `foldr`, `map`, `indexed_map`, `initialize`. With
   a direct callee (same acceptance rule as lists): counted loop, typed load, `invokestatic`
   captures first, typed store into a typed result array. Without: one kernel/twin call. Add the
   ops to `directCallbackUse` so the closure is not built. Order of calls as SPAN_014.
3. Fixtures: lowering pairs per op and kind (direct, fallback, empty array, captures, boxed
   accumulator), dialect fixture if new jvm ops are needed (none expected).
4. Ask plan 05 for the `arrayTemplates` flip; full tier once with the arrays check on; box census
   unchanged or better.

## Done when

Gates pass with the flag on; an Int `Array.foldl` micro-benchmark shows the direct loop.

## As built (2026-12-13)

Built: `JsArrays.longsOf/doublesOf/charsOf/objectsOf` and `ofLongs/ofDoubles/ofChars/ofObjects`,
`runtime/src/codegen/jvm/EcoToJvmArray.cpp` (direct loops and the kernel/twin fallback; the ops added to
`directCallbackUse`), fixtures `arrays.mlir`, `arrays-direct.mlir` (which prints exactly `arrays.mlir`'s
output) and dialect `array-direct.mlir`, and `JsArraysViewTest`. The flip is in; the e2e and stress tiers passed with the
flag on and `-Deco.arrays.check=true` at the third profile flip (1,913 and 115 passed,
`/tmp/jvm5/p05/flip3/`), and the run-time box census is unchanged (8,232 / 150 / 418, report §2.1). `FoldBench` runs 3.6 times faster
(report §4.3). Invariant JVM_ARRAY_001. No difference from the plan.
