# 05b-depth-near-wrappers-narrow: notes

Base: 05-depth-near-wrappers (which includes 04 and 01); `step.patch` is the whole change against `ref`.
Inserted by the master on 2026-12-18 after 05 passed every check but gave back most of 04's gain on
the compiler (E1 wasted 70.5 -> 108.4 CPU-s): on the compiler called code refers directly to ~16.6 k
wrapper-only units, 93 % never called, and ranked first they crowded out real code.

## Rule

05's rule (04's graphs; a published unit or a seed also offers, at depth 1, the wrapper-only units it
refers to directly), narrowed two ways:

1. **Limit.** A published unit (or seed) offers its near wrappers only when it refers directly to at
   most `kSpeculationNearWrapperLimit` = 32 wrapper-only units (generic and saturated-call entries
   counted together). A unit that refers to more is a table of closures: none of its wrappers is
   offered (they stay transparent, as for a held unit; their targets are still offered).
2. **Order.** Within an anchor and depth: wrapper-only units holding a generic entry (`__closure_wrapper_*`)
   first (rank 2), then every unit that is not wrapper-only (rank 1, the depth-1 targets included), then
   wrapper-only units of saturated-call entries only (`__closure_sat_*`, rank 0); each in id order. Anchor
   (latest first call first) and depth still come before rank. (05: generic 2, sat 1, rest 0.)

## Where the facts come from

- `buildSpeculationRefs(facts, plan, cancel, edgeKinds, SpeculationWrappers::KeepNear, nearLimit)`
  (`runtime/src/codegen/EcoUnitPlan.{h,cpp}`): new `nearLimit` argument (default UINT32_MAX = 05's
  behaviour). For each unit u it counts the wrapper-only units in `buildUnitRefs[u]` (the unit log's
  graph over every edge kind, on the split facts' symbol graph of the frozen LLVM-dialect module after
  `runEcoToLLVMPipeline`); u keeps them in its list only if the count is <= nearLimit.
- `speculationOfferRanks(plan)` (same file): from the plan's member names only (`wrapperOnlyUnits`,
  `kClosureWrapperPrefix`).
- Engine (`runtime/src/jit/EcoLazyEngine.cpp`): `buildRefs` passes `kSpeculationNearWrapperLimit`
  (new, `runtime/src/jit/EcoSpeculation.h`). Scheduler unchanged from 05.
- Unchanged: the unit plan (CGEN_106), cache keys, unit log `refs`, AOT output, reach 3, quiet stop,
  deep graph, policy `plan`, seeds.

## Constants and choices (development set only)

Dev analysis (baseline unit logs, where first calls do not depend on the policy: Bench's 11 D2 runs
plus the setup's three D3 logs; `scripts/nearwrap2.py`, `scripts/fanlist.py`, copies in
`/tmp/ecorun/predloop/05b-depth-near-wrappers-narrow/scripts/`):

| near wrappers by creator's fan-out (wrapper-only units it refers to) | generic: near / called | sat: near / called |
|---|---|---|
| <= 32 | 1,060 / 260 (25 %) | 1,006 / 82 (8 %) |
| > 32 (only two creators: `Bench_ecoOnlyWorkloads` 116, `Bench_portableWorkloads` 350) | 3,029 / 0 | 3,029 / 12 (0.4 %) |
| non-wrapper units published units refer to directly (depth-1 code) | 1,163 / 693 (60 %) | |

- No published unit has a fan-out between 31 and 115; every called generic near wrapper's creator has
  fan-out <= 20; Hello's largest is 16. K = 32: the power of two above the largest small creator.
  Any K in 30..115 gives the same dev result.
- Order: hits per lowering cost. On the same dev logs a speculative wrapper-only job takes 1.8 ms, any
  other job 15.0 ms (2,806 / 1,414 jobs; `scripts/wrapjobs.py`). Per CPU-ms: generic 0.14 hits, depth-1
  code 0.04, sat 0.045. So generic first is clear; sat vs code is a tie per CPU-ms, and sat goes last
  because per job it is 8 % against 60 %: the code a first call is most likely to wait for is not
  queued behind a burst of entries that are rarely called (tune1 vs tune2 differ within noise). Generic
  near wrappers (25 % hit, called a median 0.6 ms (p10) .. 135 ms (p50) after their creator) earn the
  first place; sat entries (8 %) earn less per CPU-ms than depth-1 code (60 %), so they go last.

Tuning rows (D3 and D2 legs plus one logged Hello run each; raw
`/tmp/ecorun/predloop/05b-depth-near-wrappers-narrow-tune{1,2,3}-{d3,d2}.txt`, Hello logs in
`/tmp/ecorun/predloop/05b-depth-near-wrappers-narrow/hello-diag/tune{1,2,3}.*`):

| row | rule | D3 hello/run:opt exit / first (limit 0.192 / 0.189) | Hello demand-lowered wrappers | D2 sum of 10: jobs / used / waste CPU-s / demand-lowered / pauses s |
|---|---|---|---|---|
| (05, its tune3) | no limit; generic 2, sat 1, rest 0 | 0.188 / 0.176 | 2 | 3,498 / 550 / 13.18 / 332 / 6.68 |
| tune1 | K 32; 05's order | 0.178 / 0.169 | 2 | 2,361 / 508 / 14.04 / 374 / 6.90 |
| tune2 (chosen) | K 32; generic 2, rest 1, sat 0 | 0.179 / 0.168 | 2 | 2,375 / 513 / 14.04 / 369 / 6.72 |
| tune3 | K 32; generic only (sat never offered); generic 2, rest 1 | 0.189 / 0.178 | 3 (`__closure_sat_Hello_lambda_16_n1` now on demand) | 1,882 / 506 / 13.42 / 376 / 6.71 |

Why tune2: tune1 and tune2 are equal on Hello; tune2 has the lower D2 pauses and puts the low-yield
sat entries behind real code (the crowd-out 05 showed on E3), so they use only capacity left over.
tune3 removes 20 % of D2's jobs but costs Hello one more on-demand wrapper and leaves 3 ms of D3
margin (vs 13 ms), within run-to-run noise of a fail. D2 waste differences (13.4-14.0) are within the
05 tune rows' spread (12.8-13.9).

## Tests (written first)

- New `JitSpec/RefsNearWrappersLimit` (module `kNearLimit`: main creates closures of @A, @B, @Called one
  of @C; no closure is applied, so each has only its generic entry): limit 1 -> main's list is the
  contracted list (no wrapper), @Called's keeps its wrapper; limit 2 -> both keep all; default (no
  limit) == limit 2. Failed on the stub (nearLimit ignored) at `near1[m] == first[m]`.
- New `JitSpec/RefsNearWrappersTableRun`: main creates closures of kSpeculationNearWrapperLimit + 1
  functions; under refs every target is speculated and no `__closure_*` unit within 1 s. Failed on the
  stub at the no-wrapper check.
- Changed `JitSpec/RefsNearWrappersGraph`: rank assertions now generic 2, sat 0, others 1 (behaviour
  change of this method). Failed against 05's rank function at the rank check.
- Fail-first output: `/tmp/ecorun/predloop/05b-depth-near-wrappers-narrow/failfirst-{jit,rank}.txt`.
- Smoke: Unit 53/53, Jit 91/91, run-eco-run-tests 129 cases 0 failed.

## What it does NOT do

- No time or first-call budget (option iii's N/T); no per-unit top-K (a table offers none, not its
  first K: which table entries get called is not predictable from the graph).
- No change to reach, quiet stop, deep edges, seeds, the unit plan, cache keys, unit-log `refs`, AOT.
- Docs: HEAP_103's clause and `design_docs/theory/backend/native-drivers.md` state the limit and the
  new order. No source file added (no reconfigure on restore). `jit-scheduler-tsan` not built: no lock
  or thread change.
