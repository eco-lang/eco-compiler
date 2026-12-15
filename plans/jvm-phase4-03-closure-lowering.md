---
status: done
updated: 2026-12-13
---

# JVM phase 4 — 03: closure lowering

Parent: [jvm-phase4-00-master.md](jvm-phase4-00-master.md) (G1–G7). Needs 02. Contract:
`design_docs/jvm-backend/closures-and-calls.md`. Research: `design_docs/jvm-backend/closures-and-calls.md §3` (site forms and counts).

## Work

1. Collect closure targets and signatures over the module; choose the program's typed entries
   (G3) deterministically; emit `eco/program/Fn`.
2. One `jvm.class` per target: typed capture fields, constructor, `sat`, the boxed entry for its
   stage arity, its typed entry when in the set; `static final INSTANCE` for zero captures.
3. `eco.papCreate` → `new` of the target's class with captures at their kinds; self captures as
   `this`; `papCreateGroup` → create, then write sibling fields; a create whose only uses are
   direct calls is dropped.
4. `eco.papExtend` by form: stamped → `invokestatic` (as today); typed saturating → the typed or
   boxed entry; typed partial → generated PAP class or `Pap` (G5); generic → entry by the op's
   own kinds, or `Closure.apply` above four arguments.
5. Kernels in closure position: a class per kernel target forwarding to the kernel method.
6. Delete `~entry` stubs, `~clo` interning methods, `HandleClosure`, and the handle-based
   `Closure.create`.
7. Wide targets (over 255 parameter slots, over the capture limit) on the array convention.
8. Fixtures per site form (`--emit=jvm-mlir` CHECKs: no `Object[]` at typed calls, no box calls),
   stackify coverage for the new class members.
9. Measure before deleting the old path: jar size and class count for the compiler, cold start,
   hello-world start-up, lowering time and memory, bootstrap stage times (G7 budgets).

## Done when

All regression gates and the bootstrap fixed point; the static census shows no box at a typed
closure site; budgets reported.

## Owner

The C++ track owner.

## Outcome (2026-12-13)

Landed as `design_docs/jvm-backend/closures-and-calls.md` (revised: capture-layout classes §4.2, traced sites
§5.2/§6/§7) in `runtime/src/codegen/jvm/EcoToJvmClosures.{h,cpp}` and `EcoToJvmCall.cpp`; the
transitional members are deleted. Measurements, census and budgets: `design_docs/jvm-backend/strings-bytes-lists.md §4` §3. A stamp
proves the capture layout, not the closure's class (§3.1 there): an invariant for sub-plan 10.

## As built (close-out, 2026-12-13)

Where the result differs from the plan: the class a stamped site casts to is the capture-layout class, not the
target's (the stamp rule, JVM_CLOSURE_006); traced over-application (`DirectOver`) was added in the final round
(JVM_CLOSURE_005); the compiler jar grew by +12.6 MB here and +12.8 MB at the final run against G7's estimate of
+7–9 MB (class bytes +9.1 MB, the rest zip headers of about 19,200 entries), with `--version` and hello-world
start-up below phase 3, so G7's fallback (one class per signature shape) was not needed (`design_docs/jvm-backend/strings-bytes-lists.md §4` §3.4,
§6.3).
