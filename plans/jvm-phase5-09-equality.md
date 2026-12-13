---
status: not-started
updated: 2026-12-13
---

# JVM phase 5 — 09: equality and compare

Parent: [jvm-phase5-00-master.md](jvm-phase5-00-master.md) (H14). Research: RD §6–§7.

## Stage 1 (Java only: `Structural.java`, `Rt.valueEq`)

- Entry under 325 bytes: identity; either side a string; different classes; scalars; customs with
  different tags — all without allocating. Then per-family methods: records, customs, tuples,
  cons lists, each with its own slot loop (no shared megamorphic loop), raw `long`/`double`/`int`
  slots compared without boxing through the layout classes' own accessors.
- The explicit work list is created only on the first nested structure; never recursion
  proportional to depth.
- Semantics kept: Empty equals "", Floats by IEEE `==`, Dict by in-order pairs, registered
  Json/Bytes equality, closures unequal (throwing as native where native throws).
- `Structural.cmp`: the same split.
- Self-test: randomised agreement with the old implementation (kept in the test tree as the
  oracle) over all value families; `javap -c` sizes recorded; RD's benchmark re-run in one shared
  JVM (the Record row must not regress).

## Stage 2 (only if stage 1 leaves more than 2 s of the self-compile in `Structural`)

`valueEqTypes` on (plan 05); `eco-jvmc` generates `eq$<type>` static methods per type id
(`EcoToJvmEquality.cpp`) and calls them from `eco.value.eq` sites; fixtures; flip.

## Done when

Stage 1 gates pass and the self-compile JFR share of `Structural` is reported; stage 2 decided by
the criterion.
