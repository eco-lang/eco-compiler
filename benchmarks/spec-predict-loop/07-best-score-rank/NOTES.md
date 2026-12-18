# 07-best-score-rank: notes

Base: 05b-depth-near-wrappers-narrow (the best passing method: E1 wasted 101.3 CPU-s; 06 passed but did not
beat it), which includes 05, 04 and 01; `step.patch` is the whole change against `ref`.

## Rule (frozen)

05b unchanged (graphs, near wrappers, limit 32, reach 3, quiet stop, anchors, depth, the three kind classes),
except the order inside a class: among the offers of one anchor and depth the queue takes closures' generic
entries first, then every unit that is not wrapper-only, then saturated-call entries (05b's ranks 2 / 1 / 0),
and within each class the unit with the highest fixed score first, in steps of half a unit of log-odds; ties
(scores less than a step apart) keep 05b's unit-id order. The score is the log-odds of a logistic model that
the offered unit is called, from the unit's own facts. Order only: no cutoff, the offered set is 05b's.

rank(u) = 85 x band(kind) + clamp(round(2 x (score(u) - ln 1.5 + 7)), 0, 84);  band: generic 2, other 1, sat 0.
Heap order unchanged from 05b: highest anchor, smallest depth, highest rank, smallest id.

| term (constant in `runtime/src/jit/EcoSpeculation.h`) | weight |
|---|---|
| wrapper-only unit with a generic entry (`kSpeculationScoreGenericWrapper`) | +1.800 |
| wrapper-only unit of saturated-call entries (`...SatWrapper`) | +0.449 |
| head is a CAF: `eco.caf_memo` or `CafHoist_*` (`...Caf`) | +1.442 |
| head is a lambda `*_lambda_*` (`...Lambda`) | +1.246 |
| head is a helper `_tail_*` / `__eco_*` (`...Helper`) | +0.933 |
| head is a constructor function `<..>_<Capital>_$_<n>` (`...Constructor`) | -0.595 |
| ordinary function | 0 |
| reached only as a closure: a wrapper-only unit refers to it, no non-wrapper unit calls it (`...ClosureOnly`) | -0.821 |
| per log2(ops) (`...Log2Ops`) | +0.2355 |
| per log2(1 + fan-in), units whose unit-log `refs` name it (`...Log2FanIn`) | +0.2891 |
| per log2(1 + fan-out), the length of its own `refs` (`...Log2FanOut`) | -0.3272 |
| cost term - ln(base + perOp x ops) (`kSpeculationJobBaseMs` 1.5, `kSpeculationJobMsPerOp` 0) | constant -ln 1.5 |
| rank step (`kSpeculationRankScale` 2, `kSpeculationRankOffset` 7) | 0.5 log-odds |

(The two wrapper weights matter only for the order among wrappers of one class: the bands separate the classes.)

## Where the facts come from

All from the frozen LLVM-dialect module after `runEcoToLLVMPipeline` and the unit plan, computed once on
speculative thread 1 with the other graphs (`SpeculationOptions::buildOfferRank`, as in 05b):

- `speculationOfferFeatures(facts, plan, cancel)` (`runtime/src/codegen/EcoUnitPlan.{h,cpp}`): kind from the
  members' names (`wrapperOnlyUnits`, `kClosureWrapperPrefix`) and the head's name and `eco.caf_memo` (new
  `splitFactsSymbolHasAttr`, `EcoSplit.{h,cpp}`); ops = `Unit::ops`; fan-in / fan-out over `buildUnitRefs`
  (every edge kind: the unit log's graph); "closure only" from that graph's edges out of wrapper-only units and
  `buildUnitRefs` over `Call | CallMismatch` out of the other units (two graph builds more than 05b on the
  same thread, before speculation starts).
- `speculationOfferPriority`, `speculationOfferRank(kind, priority, model)` (`kOfferRankBand` = 85),
  `speculationOfferRanks(facts, plan, model, cancel)` (same file) replace 05b's `speculationOfferRanks(plan)`.
  `OfferScoreModel` holds the weights; `speculationOfferModel()` (`EcoLazyEngine.{h,cpp}`) fills it from the
  constants.
- Scheduler unchanged (05b's `Offer {anchor, depth, rank, unit}`). Unchanged: the unit plan (CGEN_106), cache
  keys, unit log `refs`, AOT output, reach 3, quiet stop, graphs, near-wrapper limit.

## Fit (development set only; scripts and outputs in `raw/fit/`)

Training data: the baseline's unit logs (first calls do not depend on the policy) of Bench's 11 D2 runs
(`predloop-inputs/baseline/probe`, `00-setup/probe`) and the setup's three D3 logs (Bench `--list`, Bench
expr-parser once, Hello; `00-setup/d3log`). Not the compiler, and not the study's models (its Bench-trained
model uses eco-dialect features the plan does not have: same module, loop, closure flow, cold arms).

- Edge kinds: `ecoc --emit=mlir-llvm` of `bench-opt.mlir` and `hello-opt.mlir` parsed into a unit graph with
  kinds (`llgraph.py`: direct `llvm.call`, or an addressof used as an indirect callee = call; any other
  reference = address; globals' initialisers entered). Its lists equal the unit logs' `refs` on every unit
  (6,652 / 6,652 Bench, 65 / 65 Hello).
- Rows (`dataset.py`): 05b's graphs replayed on each run's first-call timeline (start units, then every first
  call is an anchor; depth-1 offers from 05b's first-step graph, depth 2-3 from the deep graph, as if every
  offer were held); one row per unit the first time it is offered; label = first-called after the offer.
  21,078 rows, 1,100 positives (Bench 21,015 / 1,077; Hello 63 / 23).
- Model (`fit.py`, `VARIANT=target`): logistic regression, Newton's method, L2 1e-4; features depth 2 / 3
  (fitted, -2.50 / -2.97, dropped from the score: depth is its own key), kind indicators, closure-only, log2
  ops / 10, log2(1 + fan-in) / 4, log2(1 + fan-out) / 4 (the table's per-log2 weights are these / 10 and / 4).
  Fitted on the D2 rows only, AUC on held-out D3: Bench list 0.702, Bench ep1 0.809 (05b's key 0.658 / 0.742,
  depth alone 0.644 / 0.739); Hello 0.407 (05b's key 0.388; Hello's 23 calls are mostly deep calls of start-up
  code, n = 63). Final weights: fit on every dev row (`fit-target.txt`, `model-target.json`).
- Tried on the replay and rejected: per-edge features (reached through a wrapper / near / direct call /
  address; `VARIANT=edge`): no better than per-unit and would need per-edge ranks in the scheduler; a label
  "called within 50 ms of the offer" (`model-urgent50.json`, row tune2/tune4); a cost model 1.5 + 0.049 ms/op
  (`costfit.py`, least squares on log time of 05b's 3,682 D2 jobs) for calls per lowering millisecond
  (tune1, tune3, tune5).

## Tuning rows (development set: D3 + D2 legs, one logged Hello run, and back-to-back Hello controls)

Raw: `/tmp/ecorun/predloop/07-best-score-rank-tune{1..6}-{d3,d2}.txt`, logged Hello runs
`/tmp/ecorun/predloop/07-best-score-rank/hello-diag/tune*.ulog.*`, controls `.../07-best-score-rank/ctl*.txt`.
Limits for hello/run:opt: exit 0.192, first output 0.189.

| row | rule | hello/run:opt exit / first (D3 leg) | Hello back to back with 05b (exit) | bench ep1:opt exit | D2 sum of 10: jobs / used / waste CPU-s / demand / pauses s |
|---|---|---|---|---|---|
| (05b dev stage) | | 0.190 / 0.180 | | 2.364 | 2,380 / 519 / 14.00 / 363 / 6.80 |
| tune1 | score/cost, one rank for all kinds | 0.201 / 0.190 | - | 2.477 | 2,532 / 520 / 13.90 / 362 / 7.08 |
| tune2 | urgent-label score/cost, one rank | 0.198 / 0.186 | 05b 0.186 0.198, t2 0.231 0.208 | 2.458 | 2,531 / 524 / 13.89 / 358 / 7.04 |
| tune3 | 05b's bands + score/cost (step 1/8) | 0.196 / 0.184 | 05b 0.186 0.185, t3 0.195 0.201 | 2.373 | 2,483 / 523 / 14.02 / 359 / 6.98 |
| tune4 | bands + urgent-label score/cost | 0.199 / 0.189 | t4 0.205 0.200 (same pairs) | 2.398 | 2,546 / 508 / 14.01 / 374 / 7.15 |
| tune5 | bands + score/cost, step 1/2 | 0.203 / 0.192 | 05b 0.181 0.182, t5 0.200 0.203 | 2.362 | 2,460 / 527 / 13.79 / 355 / 6.71 |
| **tune6 (frozen)** | bands + score (no cost), step 1/2 | 0.183 / 0.171 | 05b 0.185 0.185, t6 0.183 0.185 | 2.388 | 2,235 / 501 / 14.32 / 381 / 6.85 |

Why tune6 (from the logged Hello runs): Hello's start-up is a chain of calls, each waiting for the next unit
(foldl, reverse, list_append, Path_fromParts, dropLeft); 05b's unit-id order happens to follow it (plan order
is module order). Ordering by calls per lowering millisecond put the large units of that chain (Path_fromParts
872 ops, __eco_list_append_k0 830) behind small units called 80 ms later (System_archFromString,
System_platformFromString): Path_fromParts waited 48.8 ms instead of 17.9 (tune5), +15-20 ms exit in every
cost variant, against 05b back to back. Without one class per kind (tune1, tune2) the sat entries and lambdas
also went before generic wrappers Hello calls first. The urgent label did not fix the chain. The frozen rule
keeps 05b's classes, ranks by the chance of a call alone (which favours larger units: +0.2355 per doubling),
and keeps plan order inside half-unit steps (the model's held-out AUC is 0.70-0.81, so smaller differences are
mostly its error): Hello equal to 05b back to back, D2 pauses between 05b's dev and tune rows (6.72-6.80),
D2 jobs -6 % (more of the queue left at the quiet stop is the cheap tail). The code and constants of the
frozen binary are tune6's; its sha differs (`75eff23739a28763` vs `4887cb7a69124cd3`) because comments and
tests changed line numbers after the row.

- No cutoff (`raw/fit/cutoff.txt`): dropping offers below p = 1 % / 2 % saves 9 % / 33 % of Bench's
  never-called lowering cost but loses 37 / 119 of 1,077 Bench calls and 1 / 3 of Hello's 23 (Hello's calls
  score low); 02 and 03 showed that losing references costs E1 wall and D3. Not safe on the dev set.
- Depth stays the primary key within an anchor (05b's structure): on the replay putting the score first did not
  lower the lead of urgent calls (Bench D3 24.4 vs 24.6 ms; Hello 18.1 vs 12.2), and a depth-2 offer exists
  only after its depth-1 unit is held, so it would mostly reorder leftovers.

## Tests (written first and seen failing)

- `JitSpec/OfferPriority` (new): each term of the priority, the log cost, ops 0, ranks: bands of 85, rounding,
  clamping, infinities, NaN. Failed on the stubs (priority 0), then on a first band implementation with bands
  of 86 (rank overflowed 255: `failfirst-bands.txt`, fixed to 85).
- `JitSpec/OfferFeatures` (new): on kDeepRefs, generic / sat wrapper kinds, @Target and @DeepTarget closure-only,
  @Called and @Deeper not, ops / fan-in / fan-out equal to the plan and `buildUnitRefs`; on a new module
  kOfferKinds: CAF (`eco.caf_memo`), constructor, lambda, helper, CafHoist, ordinary. Failed on the stubs.
- `JitSpec/RefsScoreOrderRun` (new): main offers @S1, @S2 (4 ops) and @Big (400 ops, highest unit id), all
  ordinary, at one anchor and depth; the model ranks @Big higher and under refs with one speculative thread it
  is lowered before both (05b: id order, @S1 first). Seen failing with the cost term on (per op 0.049:
  `failfirst-scoreorder.txt`) and on the stubs (`failfirst-jitspec.txt`).
- `JitSpec/RefsNearWrappersGraph` (changed: 05b's fixed ranks 2 / 1 / 0 no longer exist): rank == the rank of
  each unit's kind and priority; generic entries above every non-wrapper unit, those above sat entries. Failed
  on the stubs and on the pre-band rank function.
- Fail-first outputs: `/tmp/ecorun/predloop/07-best-score-rank/failfirst-{jitspec,bands,scoreorder}.txt`.

## What it does NOT do

- No cutoff, no budget, no change to the set offered, the graphs, reach, quiet stop, anchors, depth or classes.
- No cost term (fitted, tried, rejected on Hello). No per-edge features. No dynamic fan-in from published
  units: on the replay every offer has exactly one published referrer at offer time (a unit offered earlier is
  not offered again), so it carries no information. No eco-dialect facts. Call and CallMismatch are not told
  apart (the offline graph cannot).
- Docs: HEAP_103's clause and `design_docs/theory/backend/native-drivers.md` state the scored order. No source
  file added (no reconfigure on restore). `jit-scheduler-tsan` not built: no lock or thread change.
