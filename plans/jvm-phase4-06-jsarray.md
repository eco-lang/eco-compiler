---
status: done
updated: 2026-12-13
---

# JVM phase 4 — 06: arrays by kind

Parent: [jvm-phase4-00-master.md](jvm-phase4-00-master.md) (G10). Research: `design_docs/jvm-backend/values-and-shapes.md` §7

## Work

1. Representation: `long[]`, `double[]`, `int[]` (Char), `Object[]`; one shared empty array; the
   rule for the kind of an array born empty and of arrays of arrays; one helper class
   (`eco.runtime.Arrays`) with the kind test and generic accessors.
2. `JsArray` kernel: every function and typed variant on the typed storage; canonical kind kept
   on every operation (a push of an Int onto the empty array makes a `long[]`).
3. Every other user of arrays as `Object[]` (about 25 files): printer, equality, hash, Json
   `decodeArray`, port and flags codecs, Dynamic, list↔array conversions.
4. Remove the varargs confusion: no API takes a JsArray where a field array is expected.
5. Guard script for raw array casts outside the helper.
6. Self-tests and the array-heavy E2E tests; elm/core's `Array` (tree of arrays) exercised at
   size.

## Done when

Census: no boxes attributed to array storage; all gates; bootstrap fixed point.

## Owner

One agent on the Java track.

## As built (close-out, 2026-12-13)

Done as planned; contract `design_docs/jvm-backend/values-and-shapes.md §7`, invariant JVM_REP_005. What this plan's front
matter left open is closed: the `jvm-bootstrap` fixed point with the typed arrays held at sub-plan 07's run and at
the final run (`design_docs/jvm-backend/strings-bytes-lists.md §4` §4.5, §6.1) and again at the close-out; the boundary boxes went with sub-plans 04
(typed callback entries) and 07 (`unsafeGet_Int$JO_J/D/C`): `KJ elm.JsArray` and `RJ JsArrays` are 0 on the E2E
tier at the final run (§6.2).
