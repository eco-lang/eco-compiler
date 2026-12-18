# 05-depth-near-wrappers: notes

Base: 04-wrappers-depth (which includes 01-wrappers); `step.patch` is the whole change against `ref`.
Not in the protocol's original method list: inserted by the master after 01 and 04 failed D3
hello/run:opt because the wrapper-only units Hello calls right after main were lowered on demand.

## Rule

04's rule (01's transparent wrapper-only units; every reference is followed one step from called code,
only direct calls beyond that, reach 3), PLUS: a published unit (a first call, a start-up unit) or a seed,
when it offers its references at depth 1, also offers the wrapper-only units it refers to
directly: one reference in the unit log's graph (`buildUnitRefs`, every edge kind), including through
the evaluator-descriptor global of a closure the unit creates. A wrapper-only unit that only a held
(speculated, not yet called) unit refers to stays transparent and is never speculated, as in 01/04.
Queue order: among offers with the same anchor and depth, wrapper-only units holding a generic entry
(`__closure_wrapper_*`) go first (rank 2), then wrapper-only units of saturated-call entries only
(`__closure_sat_*`, rank 1), then the rest (rank 0, the depth-1 targets included), each in unit-id order.
Anchor (latest first call first) and depth still come before rank.

## Where the facts come from

- Graph: `buildSpeculationRefs(facts, plan, cancel, edgeKinds, SpeculationWrappers)`
  (`runtime/src/codegen/EcoUnitPlan.{h,cpp}`). New enum `SpeculationWrappers {Transparent, KeepNear}`;
  `KeepNear` adds each wrapper-only unit in `buildUnitRefs[u]` to u's contracted list. Same
  `referencedUnits` over the split facts' symbol graph of the frozen LLVM-dialect module after
  `runEcoToLLVMPipeline` as 01/04. Wrapper-only = `wrapperOnlyUnits(plan)` (factored out of 01's code:
  every member's `mlirName` passes `isClosureWrapperName`).
- Engine (`runtime/src/jit/EcoLazyEngine.cpp`): `buildRefs` (the depth-1 graph) = every kind with
  `KeepNear`; `buildDeepRefs` unchanged (calls only, `Transparent`); new `buildOfferRank` =
  `speculationOfferRanks(plan)` (`EcoUnitPlan.cpp`; from the plan's member names only).
- Scheduler (`runtime/src/jit/EcoUnitScheduler.{h,cpp}`): new optional
  `SpeculationOptions::buildOfferRank` (per unit `uint8_t`), built on speculative thread 1 right after
  the two graphs, same rules (in flight, `cancel`, bad_alloc -> dropped). `Offer` gains `rank`; heap
  order = highest anchor, smallest depth, highest rank, smallest id. Null builder = rank 0 for all
  (the old order). Same mutex, no new lock or wait (`jit-scheduler-tsan` not rebuilt).
- Unchanged: the unit plan (CGEN_106), cache keys, unit log `refs`, AOT output, reach 3, quiet stop,
  policy `plan`, seeds' mechanism.

## Constants and choices (development set only)

The order was chosen on three tuning variants (rows `05-depth-near-wrappers-tune1..3`: D3 leg,
D2 leg, one logged Hello run each; raw `/tmp/ecorun/predloop/05-depth-near-wrappers-tune*-{d3,d2}.txt`,
`/tmp/ecorun/predloop/05-depth-near-wrappers/hello-diag/tune{A,B,C}.*`):

| variant | order | D3 hello/run:opt exit / first | Hello demand-lowered wrappers (1 logged run) | D2 sum of 10: jobs / used / waste CPU-s / demand-lowered calls / pauses s |
|---|---|---|---|---|
| A (tune1) | unit id (no rank) | 0.191 / 0.177 | 4 | 2,324 / 497 / 13.91 / 385 / 6.73 |
| B (tune2) | wrapper-only first | 0.187 / 0.175 | 4 | 3,439 / 539 / 13.10 / 343 / 6.88 |
| C (tune3) | generic-entry wrappers, then sat-entry wrappers, then rest | 0.188 / 0.176 | 2 | 3,498 / 550 / 13.18 / 332 / 6.68 |

Why C: Hello's late wrappers (`__closure_wrapper_typed_Hello_lambda_{24,30,35}$cap`) are referred to by
`Hello_lambda_16` / `_18$cap`, units that were held (so their wrappers stayed transparent) and first
called at ~0.172 s; their wrappers are offered only then and are called 1-8 ms later. Under A the
depth-1 targets (lower ids) go first; under B the saturated-call entries (lower ids, rarely called) go
first. The dev-set unit logs of the baseline (D2 + d3log, `scripts/nearwrap.py`) show that wrapper-only
units referenced by called code are first-called 7 % of the time for generic entries (237 / 3,538) and
2 % for saturated-call entries (89 / 3,635); Hello 6/17 vs 1/17. C gives the fewest on-demand lowerings
and the lowest pauses on D2 and halves Hello's demand-lowered wrappers. Its cost: more speculative jobs
on Bench (Bench's start-up code refers to ~600 wrapper-only units, ~4 % called) - small CPU, since a
wrapper lowers in 1-3 ms. D3 timings between the variants are within run-to-run noise (tune2/3 ran at
load 1.3-1.5, tune1 at 0.9).

No numeric constant; ranks 2/1/0 are an order, not a tuned weight.

## Tests (written first)

- Changed (behaviour changes with this method, so the old assertion no longer holds):
  `JitSpec/RefsWrappersRun` (01's: asserted no `__closure_` unit is ever speculated; now: main's
  closure's two wrappers and `Target` are all speculated); `JitSpec/RefsDeepRun` (04's: now also
  requires `Target`'s wrappers, created by main, to be speculated, and still forbids `DeepTarget` and
  its wrappers, created only by held `Called`). Both failed against a stub (`SpeculationWrappers`
  ignored), at the new `waitFor`s.
- New `JitSpec/RefsNearWrappersGraph` (kDeepRefs): the KeepNear graph = contracted graph + exactly the
  wrapper-only units in `buildUnitRefs[u]`; main's list holds `Target`'s wrappers, not `DeepTarget`'s;
  plus the offer ranks (2 generic, 1 sat, 0 others). The list check failed on the stub; the rank checks
  were added with the rank function (not seen failing).
- New `UnitScheduler: refs takes higher offer ranks first within an anchor and depth`: order
  7, 6, 1, 2, 4, 3. Seen failing against a stub scheduler that ignored the (then boolean) builder;
  generalised to ranks after variant B, then passing.
- Fail-first output: `/tmp/ecorun/predloop/05-depth-near-wrappers/failfirst-{jit,unit}.txt`.
- Smoke: Unit 53/53, Jit 89/89, run-eco-run-tests 129 cases 0 failed.

## What it does NOT do

- No speculation of wrappers that only held (not called) units refer to; no change to reach, the
  quiet stop, deep edges, seeds, policy `plan`, the unit plan, cache keys, unit-log `refs`, AOT.
- Docs: HEAP_103's buildSpeculationRefs clause and `design_docs/theory/backend/native-drivers.md`
  state the near-wrapper rule and the rank order. No source file added (no reconfigure on restore).
