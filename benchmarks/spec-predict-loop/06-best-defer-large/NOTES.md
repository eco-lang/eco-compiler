# 06-best-defer-large: notes

Base: 05b-depth-near-wrappers-narrow (the best passing method at the start: E1 wasted 101.3 CPU-s),
which includes 05, 04 and 01; `step.patch` is the whole change against `ref`.

## Rule

05b unchanged (graphs, near wrappers, limit 32, ranks, reach 3, quiet stop), plus: when a unit offers
a unit of more than `kSpeculationDeferOps` = 1024 ops (`Unit::ops`) that it does not call on every path,
the offer is **deferred**: the queue takes it only after every offer of the same anchor (the same first
call) that is not deferred, at any depth. Anchors still come first (latest first call first), so a
deferred offer of a newer first call goes before the other offers of an older one; nothing is excluded,
a deferred unit is lowered once its anchor has nothing else left, if speculation is still armed.
Heap order: highest anchor, then not deferred, then smallest depth, then highest rank, then smallest id.

## Where the facts come from

- Size: `Unit::ops` of the unit plan (sum of the members' op counts on the LLVM-dialect module after
  `runEcoToLLVMPipeline`). Under the default cap (1024) a unit above 1024 ops is a single function the
  planner could not keep within the cap (a unit grows past the cap only when its head alone does).
- "Called on every path": `certainCallees` (`runtime/src/codegen/EcoUnitPlan.cpp`, the planner's own
  analysis: direct `llvm.call`s in blocks that run whenever the function runs) of the offering unit's
  members; every member of a unit runs whenever its head does (the planner adds only certain callees),
  so certain from a member = certain from the unit. New `certainlyCalledUnits`
  (`runtime/src/codegen/EcoSplit.{h,cpp}`): per unit, the flagged (large) units some member calls
  certainly; only members with a `Call` edge (split facts' symbol graph, `Graph::outKind`) into a large
  unit are walked (`g.nodes[i].op`, the facts' frozen module). New `largeUnitCalls(facts, plan, largeOps)`
  (`EcoUnitPlan.{h,cpp}`) returns the large flags and these lists. 1.95 ms on Bench's plan (6,652 units,
  28 large; one temporary measurement, removed).
- Scheduler (`runtime/src/jit/EcoUnitScheduler.{h,cpp}`): new `LargeUnits` and optional
  `SpeculationOptions::buildLargeUnits`, built on speculative thread 1 right after the graphs and ranks,
  same rules (in flight, `cancel`, bad_alloc -> dropped, nothing deferred). `Offer` gains `deferred`,
  computed in `noteReferencesLocked` from the offering unit (`unit`) and the target. Same mutex, no new
  lock or wait (`jit-scheduler-tsan` not rebuilt).
- Engine (`runtime/src/jit/EcoLazyEngine.cpp`): `buildLargeUnits` = `largeUnitCalls(..., kSpeculationDeferOps)`.
- Unchanged: the unit plan (CGEN_106), cache keys, unit log `refs`, AOT output, reach 3, quiet stop,
  05b's graphs and ranks, policy `plan`, seeds.

## What the JIT can and cannot distinguish

- Can: the reference's edge kind (`Call`, `CallMismatch`, `Address`: closure creation, address taken,
  global initialiser), a path through transparent closure wrappers (then the offering unit does not
  call the target itself: conditional), and whether a direct call sits in a block that runs on every
  path through the calling function (`certainCallees`).
- Cannot: `case` context (which arm, crash or error arms: eco dialect only, method 3's cost), whether a
  closure is applied, branch probabilities, loop trip counts. "Certain" is relative to the offering
  unit running: for a held (speculated) offerer it is only as likely as that unit's own call.
- Indirect but certain calls (`CallMismatch`, a known closure's fast call) count as conditional
  (`certainCallees` reads direct `llvm.call`s only).

## Constants and choices (development set only)

The dev set has few large units, so the threshold is justified from the plan's size distribution and
the dev logs, not tuned (analysis: `/tmp/ecorun/predloop/06-best-defer-large/scripts/sizes.py` over the baseline setup's D2/D3 unit logs and
05b's D2 logs; dev only):

- Bench plan: 28 of 6,652 units above 1,024 ops (13 % of all ops), 8 above 2,048, 5 above 4,096; Hello:
  none (largest 911), so Hello and D3 hello rows cannot change except by the builder's cost.
- Lowering time per job (05b D2 logs, speculative and demand): median 1.9 ms at <= 64 ops, 36 ms at
  513-1,024, 48 ms at 1,025-2,048, 136 ms at 2,049-4,096, 152 ms above 4,096. Per op it does not grow
  on Bench (the study's "cost grows faster than size" is a self-build observation); one large job
  costs 25 to 80 median small jobs.
- Large units Bench touches: Bench_parseArgs (2,087; certain from Bench_lambda_16; speculated and
  joined in every run: deferring it would lengthen a pause, so the certain-call exemption is needed);
  Bench_ecoOnlyWorkloads (4,238) and Bench_portableWorkloads (12,732), referenced by Bench_workloads
  in a branch (deferred; the second is first-called 3 ms after its caller and always demand-lowered,
  the first ~230 ms after while the second lowers on demand); and the only wasted large jobs,
  HashCons_benchStructKeys{Hashed,Plain} and SeqLargeKeys_benchPrefixKey (1,294-1,346 ops, ~50 ms each,
  never called, reached through a workload table's closures: deferred). A threshold of 2,048 or more
  would defer none of the wasted ones, so 1,024 (= `kDefaultUnitMaxOps`, the planner's own size limit)
  is the only round value at which the method acts on the dev set at all.
- Per anchor, not across anchors: the policy's principle is that the latest first call's
  neighbourhood is what the program needs next; deferring behind every older anchor's small offers
  would starve large units on a program with thousands of anchors in the heap, close to excluding
  them (the study's 4,096-op cap lost Bench json 21 % of lead). Across depths within the anchor, so the
  large unit really waits for the smaller candidates of its first call. Not tuned (the dev set cannot
  tell the variants apart: on Bench the deferred offers are a handful per run).
- All large units vs only conditional ones: only offers not certainly called by the offering unit
  (Bench_parseArgs shows why).
- Tuning rows: `06-best-defer-large-tune1` (D3 and D2 legs of the rule as built; a regression check
  against 05b's dev rows, not a choice between variants). Result (raw `/tmp/ecorun/predloop/06-best-defer-large-tune1-{d3,d2}.txt`, binary
  sha `b99127af2daa4c22` = the frozen one): D3 all six within limits (hello/run:opt exit 0.192 against
  0.192, first 0.180; Hello has no large unit, so the rule does not act there; bench/ep1:opt 2.432
  against 2.516, load rose 1.26 -> 1.69 during it); D2 sum of 10: jobs 2,378 / used 509 / waste 14.42
  CPU-s / demand-lowered 373 / pauses 6.90 s (05b dev stage: 2,380 / 519 / 14.00 / 363 / 6.80; 05b's
  tune rows 14.04-14.04, 05's 12.8-13.9). Per unit (`scripts/sizes.py` on the tune row's D2 logs): the
  three wasted large units of 05b's D2 runs (HashCons x2, SeqLargeKeys) are no longer lowered at all;
  Bench_parseArgs still starts ~1.27 s and is joined as in 05b; Bench_ecoOnlyWorkloads (deferred)
  still starts within 2 ms of its referrer's call and is held when called. Nothing was changed after
  this row.

## Tests (written first; seen failing against stubs: `largeUnitCalls` returning no large unit, the
scheduler ignoring `buildLargeUnits`; `/tmp/ecorun/predloop/06-best-defer-large/failfirst-{defer,defer2,large}.txt`)

- `UnitScheduler: refs takes a large unit only after the smaller offers of its anchor`
  (`testDeferLarge`): offers 1 (large, conditional), 2, 3 (large, certain); order 2, 3, 4 (depth 2 from
  held 2), 1; all lowered. Stub: 1, 2, 3, 4.
- `UnitScheduler: refs defers large units within an anchor, not across anchors` (`testDeferLargeAnchor`):
  order 2, 7, 6, 3, 1 (a newer anchor's deferred 6 before the older anchor's small 3).
- `JitSpec/LargeUnitCalls`: largeUnitCalls flags exactly the units above the threshold; main's certain
  list is {Certain} (not Cond, called in a branch, nor Clo, a closure); Clo's wrappers list {Clo}.
- `JitSpec/RefsDeferLargeRun`: end to end under refs, main offers @Big (> kSpeculationDeferOps,
  conditional, lowest unit id), @S1, @S2: both small ones lowered before @Big, and @Big is lowered.
- No existing test changed. Helper `boundedScheduler` got an optional `LargeUnits` argument.

## What it does NOT do

- No exclusion, no budget, no change to which units are offered: order only. It can save CPU only
  where the quiet stop or the exit comes while deferred offers are still queued.
- No `case`-arm or closure-application facts; no lowering-cost model beyond the op count.
- Docs: HEAP_103's clause and `design_docs/theory/backend/native-drivers.md` state the deferral. No
  source file added (no reconfigure on restore).

## Note on the E3 large-unit table

`scripts/largediag.py` (the diagnostics' script) was first run on the baseline's and 05b's E3 logs after
every choice above was made and before the snapshot; nothing was changed after it.
