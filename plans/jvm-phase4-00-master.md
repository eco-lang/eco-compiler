---
status: done
updated: 2026-12-13
---

# JVM backend phase 4 — master plan: typed closures and no primitive boxes

Phase 3 (`plans/jvm-phase3-00-master.md`) gave records, constructors, tuples and list cells
classes with primitive fields. What still boxes an Int, Float or Char on the JVM is everything
that crosses a closure, plus Java-side code: kernel-built values, arrays, runtime state and the
callbacks of higher-order kernels. Phase 4 removes those, aiming for what native has: no program
boxes a primitive (REP_BOX_002).

Decisions D1–D11, E1–E12 and F1–F12 hold unless replaced below (G1–G6 replace D5 and F10's
closure and JsArray exclusions).

| # | Sub-plan | Delivers |
|---|---|---|
| 01 | [jvm-phase4-01-box-census.md](jvm-phase4-01-box-census.md) | Box census, `-- BOXES:` enforced on the JVM, forbid mode, static gate |
| 02 | [jvm-phase4-02-closure-runtime.md](jvm-phase4-02-closure-runtime.md) | Abstract `Closure` with virtual entries, generic apply, PAPs; kernels on the new API |
| 03 | [jvm-phase4-03-closure-lowering.md](jvm-phase4-03-closure-lowering.md) | A generated class per closure target; typed call sites; typed captures |
| 04 | [jvm-phase4-04-kernel-callbacks.md](jvm-phase4-04-kernel-callbacks.md) | Higher-order kernels call typed entries; typed variants stop boxing inside |
| 05 | [jvm-phase4-05-kernel-shapes.md](jvm-phase4-05-kernel-shapes.md) | Typed factories, fixed small families, Json numbers, decoder tuples, id tables |
| 06 | [jvm-phase4-06-jsarray.md](jvm-phase4-06-jsarray.md) | Arrays stored by kind: `long[]`, `double[]`, `int[]`, `Object[]` |
| 07 | [jvm-phase4-07-kernel-twins.md](jvm-phase4-07-kernel-twins.md) | Primitive-typed kernel twins and the peephole that selects them |
| 08 | [jvm-phase4-08-state-holders.md](jvm-phase4-08-state-holders.md) | Task, MVar, port, model and message values, as far as the census justifies |
| 09 | [jvm-phase4-09-gates-and-measure.md](jvm-phase4-09-gates-and-measure.md) | Burn-down, census before and after, benchmarks, bootstrap |
| 10 | [jvm-phase4-10-close-out.md](jvm-phase4-10-close-out.md) | Invariants, theory, docs, native regression |

Research: `design_docs/jvm-backend/README.md §7` — `design_docs/jvm-backend/closures-and-calls.md §13` (how the JVM implements
closures; nine eco patterns under six lowerings, measured; re-runnable in `RA-method/`),
`design_docs/jvm-backend/values-and-shapes.md §8.1` (how native reached zero; static and run-time census by cause; census agent in
`RB-method/`), `design_docs/jvm-backend/closures-and-calls.md §3` (what the compiler proves at each creation and call site).

## Requirements (from the user, 2026-12-13)

1. Type-specialised versions of: closure application, kernel-built records, constructors and
   tuples, `JsArray`, Task payloads, MVar contents and port values, and higher-order typed
   kernel variants.
2. Get as close as possible to native in never creating a boxed Int, Float or Char; always know
   the shape of a record or constructor and access its fields directly.
3. Align eco's closures with what the JVM itself provides, decided from compiled Java programs
   that use closures the way eco does.
4. Research, plan, then implement and test.

## What the research settled

- **The JVM's own closure is a class.** A `javac` lambda becomes, at run time, a final class
  holding its captures in typed fields and forwarding to a static method; the JIT inlines calls
  to it through its type profile and removes non-escaping instances. Classes generated ahead of
  time run at the same speed as `invokedynamic` lambdas in steady state (3.94 against 3.93 ns
  per call) and avoid 75–115 µs of run-time spinning per site. A `MethodHandle` held in a field,
  today's design, is never inlined.
- **Measured gain per call**, today against a class per target: a known callback 17.3 → 3.9 ns
  and 96 → 24 bytes; a saturated call through a function value 17.8 → 0.7 ns with no
  allocation; a typed kernel fold 12.7 → 1.6 ns.
- **The compiler already proves what a typed call needs.** Kinds at a call site equal the
  callee's slot kinds in every traceable case (0 mismatches in 15,175); 62% of calls through
  function values in the compiler and 83% in the corpus name their callee and can be direct
  calls; only 93 distinct signatures exist in the compiler, 111 in the corpus.
- **Where boxes come from today**: 15.3 million in one compiler run (53% closure arguments, 20%
  entry results, 21% kernels, 6% captures); 436 million across the E2E suite (40% Java kernels,
  31% closure arguments, 19% captures). Generated code boxes nothing at joins, returns or
  direct calls. Of the 33 tests carrying `-- BOXES: 0`, 2 pass on the JVM.

## Decisions

**G1. A closure is an instance of a class generated for its target.** `eco.runtime.Closure`
becomes an abstract class. Each closure target gets one final generated subclass whose fields
are its captures at their JVM types and whose methods forward to the target's existing static
method. This is the shape `javac` gives a lambda, produced at compile time. No `invokedynamic`,
no `LambdaMetafactory`, no `MethodHandle` on the call path.

**G2. Calls dispatch through virtual entries on the base class, unguarded.** `Closure` declares
boxed entries `call1`…`call4` and typed entries named by signature (`call_J_J`, `call_JJ_J`, …).
The base implementations are the generic path: they box, run generic apply, and convert by slot
kind, so any closure answers any entry correctly. A generated class overrides the entries that
match its own stage. A call site emits `checkcast Closure` and one `invokevirtual`; a mismatch
in arity or kinds lands in the base implementation instead of failing. Generic apply stays
always correct, as natively.

**G3. The typed entry set is bounded and deterministic.** The runtime declares the signatures
kernels call. Each program adds its own most-used signatures in a generated
`eco/program/Fn extends Closure` that its closure classes extend, up to a fixed budget chosen by
site count with ties broken by signature text. All-boxed signatures need no typed entry. A
signature outside the set uses the boxed entries.

**G4. A named callee is called directly.** Stamped applications and list templates already are
`invokestatic`. A closure created only to be called directly is not created.

**G5. Partial application keeps primitives raw.** An under-application of a known target with a
primitive among the held values gets a generated PAP class with typed fields; all others use one
generic `Pap` holding boxed-kind values, which by definition contain no Int, Float or Char.
Over-application is the chain of applications the compiler already emits.

**G6. Captures are typed fields.** A self capture is `this`. Siblings of a `papCreateGroup` are
non-final fields written before any closure of the group escapes. Zero-capture closures are a
`static final` instance. Targets with more capture or parameter slots than the JVM allows keep
the array convention.

**G7. Class count is accepted and measured.** The compiler jar gains about 18,700 classes and
7–9 MB. Budgets: hello-world start-up unchanged; the compiler's cold start at most 10% slower;
the bootstrap fixed point holds. If a budget fails, the fallback is one class per signature
shape. Shipping a CDS or AOT-cache archive is noted for later, not done here.

**G8. Kernels call typed entries with what they hold.** A higher-order kernel casts its callback
to `Closure` once and calls the entry matching the kinds it has in hand. The base fallback makes
any choice correct, so no compiler change is needed to tell a kernel its callback's signature.
Kernels create closures as subclasses of `Closure`, not through handles.

**G9. Kernel-built values use typed factories and shared small classes.** Tuples and list cells
get typed factory overloads. Record and constructor layouts of up to three slots become fixed
classes in the runtime, used by programs and kernels alike; larger layouts are generated per
program as today. Json numbers, decoder result tuples and similar hot kernel values are built
without boxes.

**G10. An array has one kind and is stored as that Java array.** `JsArray` values are `long[]`,
`double[]`, `int[]` or `Object[]`, told apart by class, with one shared empty array. The kind is
canonical as natively (HEAP_046): an array of Int is always a `long[]`.

**G11. Kernel twins remove boxes at the kernel boundary.** Where the compiler's call passes a
boxed primitive to an `Object` parameter or unboxes an `Object` result, a kernel may offer a
twin method with the primitive type. A table generated from the kernel classes tells the
lowering which twins exist; a `jvm` peephole selects one when the box or unbox is the only use.
This is box/unbox cancellation across a call, not a second calling-convention decision.

**G12. Runtime state is specialised where the census says it matters.** A box per effect is
negligible (at most about 100 per program). Task, MVar, port, model and message values get typed
holders only where the run-time census shows them on a hot path; the rest stay boxed and are
listed with their counts.

**G13. No compiler change is assumed.** The research found the existing attributes sufficient.
If the burn-down shows a site class that needs a compiler fact, it is added as before: behind a
JVM-profile switch, off by default, proven byte-identical at default.

**G14. The box census is the acceptance measure.** A runtime switch counts every primitive box
by site; the JVM runner enforces `-- BOXES: n` as the native runner does; a forbid mode throws
on any box outside a written allow-list; a static check counts box calls in generated code.

## Order

```
wave 1:  01 census and gates           │ 02 closure runtime (Java, generated code unchanged)
wave 2:  03 closure lowering (C++)      │ 05 kernel-built shapes (Java)
wave 3:  06 JsArray (Java)
wave 4:  04 kernel callbacks (Java)     │ 07 kernel twins (C++ peephole; twins written with 04)
wave 5:  08 state holders → 09 gates and measure → 10 close-out
```

The Java sub-plans touch overlapping kernel files, so at most two run at once and each brief
names its files. The C++ track (03, 07) has one owner.

## Orchestration

As before (`/tmp/jvm4/COMMON.md`): Fable plans and reviews, Opus agents implement, one owner per
file, `cmake` under `flock /tmp/jvm/cmake.lock`, heavy jobs under `flock /tmp/jvm2/heavy.lock`
and never beside a native `full` run. No test edited or weakened; native behaviour unchanged.

Regression gates at every step that changes generated code or the runtime: `jvm-selftest`,
`jvm-classfile-test`, `jvm-dialect-test`, `jvm-lowering-test`, `run-jvm-fixtures.js` (243),
`run-jvm-e2e.js --tier e2e` (1,913 pass, 6 skip), `--tier stress` (115), `run-jar-output-tests`,
kernel ABI checks, shape-access guard, determinism on 1, 4 and 12 threads, `jvm-bootstrap`.

## Acceptance

1. Every closure is an instance of a generated class or a `Closure` subclass in the runtime or
   kernels; no `MethodHandle` entry, no `~entry` stub, no `Object[]` argument array at a typed
   call.
2. Static: generated code contains no primitive box or unbox outside the allow-list, counted
   over the compiler and the corpus.
3. Run time: the census is reported before and after for the compiler run, the benchmarks and
   the E2E suite, by cause. Target: at least 95% fewer boxes on each, with every remaining cause
   named and justified.
4. The `-- BOXES:` tests pass on the JVM, or each failure is explained by an allow-listed cause.
5. Every regression gate passes; `jvm-bootstrap` reaches its fixed point; budgets in G7 hold.
6. Closure and benchmark timings are reported against the phase-3 figures.
7. `elm-tests` and native `full` pass; default MLIR is byte-identical.
8. Invariants, theory, docs and plan front matter are current.

## Risks

| Risk | Mitigation |
|---|---|
| 18,700 more classes slow start-up or the bootstrap | Measured in 03 before deleting the old path; fallback in G7 |
| A site calls an entry the closure does not override | The base implementation is the generic path (G2): slower, never wrong; the census shows where |
| Megamorphic call sites | Virtual dispatch on one base class; measured at 8 classes per site: within 10% of monomorphic |
| Raw Java arrays for `JsArray` confused with internal `Object[]` | Class-based kind test in one helper; the varargs trap removed by typed factories; guard script |
| Fixed small families change the shape contract | `design_docs/jvm-backend/values-and-shapes.md §2` and JVM_SHAPE_003 reworded in the same step; ShapeClassesTest extended |
| Kernel twins drift from their boxed originals | Twin delegates to or is delegated by the original; a self-test compares both on shared inputs |
| Order of effects changes when closures stop being created | Creation has no observable effect; allocation order is not observable; E2E ordering tests are the net |

## As built (close-out, 2026-12-13)

Results and numbers: `design_docs/jvm-backend/README.md §6.4` (§6 the final run, "Close-out" the re-run on
the final tree). Invariants: JVM_CLOSURE_001–007, JVM_REP_005, JVM_REP_009, JVM_SHAPE_003/005, JVM_KERN_005,
JVM_TEST_005 and the rows reworded with them.

**Where the result differs from the decisions.**

- G1–G6 as decided, with one correction found by sub-plan 03: a stamp proves a closure's capture *layout*,
  not its class (AbiCloning stamps a layout group's representative), so stamped sites cast to an abstract
  capture-layout class `eco/program/fn/caps/Caps<RLE>` that every target class of that layout extends
  (JVM_CLOSURE_006). Traced over-application (`DirectOver`) was added to G4's direct calls.
- G3: R grew from 43 signatures (sub-plan 02) to 78, every one- and two-argument signature that is not all
  boxed, with `Closure.resultKind` and the typed tails that let the generic `Pap` forward typed entries. P is
  at most 32 signatures of 2–8 arguments.
- G7: the compiler jar grew by +12.8 MB (20.42 → 33.24 MB, 20,256 entries) against the estimate of +7–9 MB
  (class bytes +9.1 MB, the rest zip headers). Every timing budget holds (`--version` 219 → 210 ms,
  hello-world start-up 54 → 50 ms, fixed point), so the fallback (one class per signature shape) was not
  used.
- G9: as decided, plus three kernel-built wider fixed layouts; F9's last gap (a layout only a kernel builds
  from the type table, the flags' `Dict String Int` node `C:OOJOO`) was closed by giving every layout the
  module's `eco.type_table` names a class (JVM_SHAPE_003).
- G12 was widened by the master's ruling from "hot paths only" to every runtime state holder (Task, MVar,
  ports, flags, model and messages, streams, `Hashed`, `Dynamic`), so that the `-- BOXES:` tests, which pin
  these at 0 natively, pass.
- G13: no compiler change. No file under `compiler/src` changed during phase 4 (the newest is of
  2026-12-12 19:15, before the phase-3 report), so default MLIR is byte-identical by construction.
- G14: the run-time allow-list ended at exactly four causes, W1 (layouts over 125 slots, functions over
  255 parameter slots), W3 (closure stages over 8 parameters), U1 (under-application through a typed entry)
  and K3 (kernels applying a 3+-argument callback). `-- BOXES:` is enforced by default and counts only boxes
  outside them; natively the bound is absolute. KernelCallOverAppliedTest passes only through U1.

**Acceptance.** 1–6 hold (design_docs/jvm-backend/strings-bytes-lists.md §4). 7: met at the close-out: `elm-tests` passed (918 + 22,566), native `full` with `ECO_HOME` unset passed the first time (native test binary 3,448/3,448), default MLIR unchanged because the compiler is (G13); then every JVM gate and the bootstrap fixed point again on the final tree (report §7). After the close-out the P8 (`List.sortWith`) slowdown was fixed by splitting `ListOps.apply2*` (and `applyStaged`, `Pap`'s typed `O`/`OO` entries) under C2's inlining limit; all gates and the fixed point rerun (report §7.3, §7.5). 8: invariants, theory, docs and every
sub-plan's front matter updated at the close-out.

**Open.**

- Removal routes for the allowed causes, none planned: U1 a generic `Pap` with typed held slots (a `long[]`
  plus a kind mask) and typed tails reading them; K3 a raw-bits apply convention (a `long[]` of bits and a
  kind mask, or `satRaw(long[], Object[])` on generated classes); W3 (and W1) entries taking one array per
  kind. W1/W3 occur only in test programs.
- `eco-system/LiveHttpUpgradeGoneTest` has a 200 ms timing margin that a cold, loaded JVM sometimes misses
  (evidence in `/tmp/jvm4/flake/`); awaiting the user's decision. The test is not edited or skipped.
- Phase-2 leftovers: the jar driver is unverified on a full-bootstrap `eco`; no install/CPack rule puts
  `eco-runtime.jar` at `lib/eco-runtime/jvm/`.
- The generic `Pap` answers a typed entry it cannot saturate through the base (box, `call<N>`); a
  per-held-count override would remove most `RC` boxes seen before the final round (recorded in §4.3, not
  needed for acceptance).
