---
status: done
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

## As built (2026-12-13)

Stage 1: `Structural.equal` and `cmp` are small entries with one loop per family and a work list created
only past depth 6 (JVM_EQ_001). `StructuralAgreementTest` compares them with the old walker, kept as
`jvm/test/runtime/support/StructuralOracle.java`, on random values over every family; the shape guard
allow-lists it (user-approved). The micro-benchmark shows no regression beyond ±1.5 ns (report §4.4).

Stage 2 ran, because stage 1 left about 6.7 s of the self-compile in `Structural`. `valueEqTypes` is on,
and `runtime/src/codegen/jvm/EcoToJvmEquality.{h,cpp}` generates `eco/program/Eq.eq$<id>` per type it can
specialise, with `Rt.stringEq` for Strings and `Rt.valueEq` otherwise (JVM_EQ_002). Fixtures
`value-eq-types.mlir`, `value-eq-program.mlir` and dialect `value-eq-types.mlir`. Structural equality went
from 9.33% to 7.13% of the self-compile (about 6.7 to 5.0 s).

Not done or open:

- No generated method for recursive types, type variables, functions, builtin Dict/Set/Array, wrapper,
  nullable or tagged kinds, or types with reserved tags (by design: no generated method recurses with the
  data). The hottest remaining key type is `Hashed MonoType`.
- One `Data.HashMap` `Kv_getHelp` specialisation (`P73.Kv_getHelp_$_38427`, about 1.8 s) still calls
  `Rt.valueEq` while others use `Eq.eq$`; the cause was not investigated (report §9.3).
- The randomised agreement harness between `eq$` methods and `Structural.equal` exists only in scratch
  (`/tmp/jvm5/eq2/agree/`), not in the test tree; the tree has the fixtures.
