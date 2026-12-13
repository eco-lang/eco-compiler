---
status: partial
updated: 2026-12-13
remaining: "the arrayTemplates profile flip (plan 05, H16), then the full tier with the flag on and the box census"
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
