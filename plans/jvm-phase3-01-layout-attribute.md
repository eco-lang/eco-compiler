---
status: done
updated: 2026-12-13
---

# JVM phase 3 — 01: `layout` on projection ops

Parent: [jvm-phase3-00-master.md](jvm-phase3-00-master.md) (F5, F6). Research: `design_docs/jvm-backend/values-and-shapes.md` §3.1

## Goal

A typed projection names the layout of the object it reads, decided by the compiler.

## Work

1. `Ops.td`: an optional `layout` attribute (`DenseI8ArrayAttr`, one kind per slot: 0 boxed,
   1 Int, 2 Float, 3 Char) on `eco.project.record`, `eco.project.custom` (plus the constructor
   `tag` if not already present), `eco.project.tuple2`, `eco.project.tuple3`. Verifier: when
   present, `field_index` is in range and the kind at that index agrees with the result type.
   The native lowering ignores it.
2. Compiler: a config switch (name it beside the other JVM-profile switches, default off, hash
   token only when on, on in `Config.jvmProfile` and `test/jvm/eco-jvm-profile.json`). When on,
   every projection emitter passes the layout it already computes (`computeRecordLayout`,
   `lookupCtorFieldInfo`, the tuple type). About 40 call sites in 6 modules; none may be missed:
   under the switch a projection without `layout` is a compiler bug, checked by a test that
   scans the compiler's own MLIR and the corpus.
3. Mind the trap RA found: the bytecode writer drops an attribute named `_operand_types`; pick a
   name it keeps and prove the attribute survives a bytecode round trip.
4. Check construct ops carry enough for the class key: operand types give the kinds; custom has
   `tag`. If anything is missing, add it under the same switch.
5. Proof of neutrality: default-config MLIR and settings hash byte-identical on ≥ 30 tests
   against the pre-edit bundle; `elm-tests` pass; the equality test between the embedded profile
   and the JSON profile passes; the JVM gates pass unchanged (the lowering ignores the attribute
   for now).
6. Regenerate the corpus under the new profile.

## Done when

Every projection of the four kinds in the corpus and in the compiler's MLIR carries `layout`;
neutrality is proven; `guida`, `ecoc`, `eco-jvmc` rebuilt; gates green.

## Owner

One agent, holding the C++/Elm build slot.

## Outcome (2026-12-12)

Attribute `layout` (optional `DenseI8ArrayAttr`, printed `<layout = [1, 0]>`) on
`eco.project.record/custom/tuple2/tuple3`, verified (`EcoOps.cpp` `verifyProjectionLayout`,
JVM_CGEN_009); no constructor tag (classes keyed by kinds, F5; construct ops already carry
everything the class key needs). Switch `projectionLayouts` (default off, token `playout=1` only
when on, on in the profile). Neutrality, completeness and gates: design_docs/jvm-backend/README.md §2
§4c. Checker: `test/scripts/jvm-check-projection-layouts.sh`.

