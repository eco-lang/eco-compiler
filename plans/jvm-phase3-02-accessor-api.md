---
status: done
updated: 2026-12-13
---

As built (2026-12-12/13): the five shape classes got the accessor API (`arity`, `kind(i)`, `get(i)`,
`getLong/getDouble/getChar(i)`, `Custom.tag()`, `Cons.head()/tail()/headKind()/headLong()/headDouble()/headChar()`)
and the factory `eco.runtime.Shapes` (`record`, `custom`, `tuple2`, `tuple3`, `cons` and typed `cons`
variants, `kindOf`); every Java site outside the shape classes was moved onto them, enforced by
`test/scripts/check-jvm-shape-access.sh` (javac + constant-pool scan). Generated code was left unchanged.
Gated with E2E 1,913 pass / 6 skip, stress 115, 42 self-tests. Sub-plan 07 then turned the classes into
abstract bases (design_docs/jvm-backend/values-and-shapes.md §2).

# JVM phase 3 — 02: accessor API for the generic shapes

Parent: [jvm-phase3-00-master.md](jvm-phase3-00-master.md) (F8). Research: `design_docs/jvm-backend/values-and-shapes.md` §5.1,
`RA-shapes-java-inventory.tsv`, `RA-shapes-java-top30.tsv`.

## Goal

No Java code outside `eco.runtime`'s shape classes touches `Record.fields`, `Custom.fields`,
`Tuple2.a`, `Cons.head` and friends directly, so sub-plan 07 can change the classes underneath
without touching 70 files again. No behaviour change.

## Work

1. Add to the existing concrete classes (unchanged representation): `int tag()` (Custom),
   `int arity()`, `int kind(int i)`, `Object get(int i)`, `long getLong(int i)`,
   `double getDouble(int i)`, `int getChar(int i)`, and for Cons `Object head()`, `Object tail()`,
   `int headKind()`; and factories `Shapes.record(Object... boxed)`, `Shapes.custom(int tag,
   Object... boxed)`, `Shapes.tuple2/3`, `Shapes.cons(head, tail)` that today build the generic
   classes. `kind(i)` on the generic classes is derived from the runtime class of the field.
2. Migrate every site in the inventory (about 1,165 in 70 files): kernels that know their Elm
   type use the typed getters; generic walkers use `kind`/`get`. Hot list loops keep their shape
   (`head()`/`tail()` are trivially inlined).
3. Make the fields and constructors package-private at the end, and add a source guard script
   (`test/scripts/check-jvm-shape-access.sh`) that fails on direct field access or `new
   Record(`/`new Custom(`/… outside `eco.runtime`.
4. Generated code still reads fields directly (the lowering is unchanged in this step): keep
   whatever the lowering needs accessible, and list it.

## Done when

All gates pass with identical results; the guard passes; the E2E output is unchanged (the suite
is the byte-exact oracle for printer, equality and hashing).

## Owner

Two agents split by package (`eco.runtime` + `eco.kernel.elm` | `eco.kernel.eco`, `platform`,
`io`), the first one landing the API within the first half hour.
