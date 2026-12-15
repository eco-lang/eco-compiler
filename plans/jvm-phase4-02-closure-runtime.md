---
status: done
updated: 2026-12-13
---

# JVM phase 4 — 02: closure runtime

Parent: [jvm-phase4-00-master.md](jvm-phase4-00-master.md) (G1, G2, G3, G5, G6, G8). Research:
`design_docs/jvm-backend/closures-and-calls.md §13` (recommended design, measurements), `design_docs/jvm-backend/closures-and-calls.md` §3, §3.6; theory
`design_docs/jvm-backend/closures-and-calls.md`.

## Goal

The runtime half of the new closures, with every kernel moved onto it, while generated code is
unchanged and still creates closures the old way.

## Work

1. `eco.runtime.Closure` abstract: final `arity`; abstract `sat(Object[])`; virtual boxed
   `call1`…`call4`; the typed entries kernels need (from RB's callback table and RA's list);
   generic apply as a loop over stages (under-, exact and over-application; slot-kind conversion
   as native `eco_apply_closure_eval`); `toString` `<function>`; identity equality.
2. `Pap`: generic partial application holding a target and boxed-kind values; the contract for
   generated typed PAP classes.
3. A transitional `HandleClosure` subclass implementing today's `Closure.create(MethodHandle,
   int, Object[])` so current generated code keeps working until 03 lands. `patchSelf` and
   interning keep their behaviour.
4. Kernel-side API: creating closures as `Closure` subclasses (replacing `ofFn1/2/3`), and
   calling them through `callN` now and typed entries later (04). Migrate every kernel and
   runtime call site (`Closure.apply*`, `ListOps`, platform, managers, ports, Json decoders…).
5. `design_docs/jvm-backend/closures-and-calls.md`: the contract sub-plan 03 emits to — class naming,
   fields, which entries a generated class overrides and their bodies, `sat`, the per-program
   `Fn` base and how its typed entries are chosen, PAP classes, self and group captures,
   interning, wide arities, what a call site emits for each form in RC's table.
6. Self-tests: every entry on every kind of closure (generated-style hand-written classes,
   kernel closures, `Pap`, `HandleClosure`), mismatched kinds and arities through the base
   fallback, over-application chains, recursion depth, 2,047-arity.
7. Re-run RA's benchmarks against the real runtime classes.

## Done when

All regression gates pass with generated code unchanged; `design_docs/jvm-backend/closures-and-calls.md` is written; kernels no
longer reference `MethodHandle` for callbacks.

## Owner

One agent on the Java track: `eco.runtime.Closure` and friends, all callback call sites.

## As built (close-out, 2026-12-13)

Done as planned (`design_docs/jvm-backend/closures-and-calls.md` §2, §5, §10, §11; JVM_CLOSURE_001, 003, 004, 007). Two
things differ from this plan as written: the runtime set R had 43 signatures when this sub-plan ended and was
completed to 78 (every one- and two-argument signature that is not all O) in the sub-plan 08 round, with
`Closure.resultKind` and the typed tails `sat_<sig>` that let a generic `Pap` forward typed entries; and the
transitional `HandleClosure` was deleted by sub-plan 03 as planned.
