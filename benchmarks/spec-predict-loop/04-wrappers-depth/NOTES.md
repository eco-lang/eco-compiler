# 04-wrappers-depth: notes

## Rule

Method 01 (a unit whose members are all closure wrappers is transparent: never offered on its own;
reaching it counts as reaching what it reaches) PLUS a depth-dependent edge filter. One step from
called code (the references of a unit a first call published, or of a seed) every reference is
followed, as in 01: calls, closure creations, other addresses taken, globals' initialisers.
Further steps (the references of a unit held speculatively, offered at depths 2 and 3 within
`kSpeculationReach` = 3) follow direct calls only (`Call` and `CallMismatch` symbol-graph edges,
as 02 defined them).

## Distance through transparent wrappers (definition)

- Distance is the scheduler's `Offer::depth`: a published unit (a first call, a start-up unit) or a
  seed is distance 0 and offers its list at depth 1; a unit held at depth d offers its list at
  d + 1; nothing beyond `reach` (3) is offered. The first call of a held unit makes it distance 0
  again and offers its depth-1 list afresh (unchanged from ref).
- A wrapper-only unit adds no step: 01's contraction runs inside each graph, so u -> evaldesc ->
  wrapper -> target is one reference u -> target. In the depth-1 graph (every kind) it is followed;
  in the deep graph (calls only) the path is followed only if every edge on it is a call, and a
  closure creation's first edge (the `addressof @__eco_evaldesc_*`) is `Address`, so a closure
  created by a held unit is not followed. A wrapper unit itself, when it is called and published
  on demand, is distance 0 and offers its target at depth 1 (it calls it: in both graphs).
- So: a closure created by called code is speculated (depth 1), as in 01; a closure created by
  code that is only speculated is not; a direct call is followed to depth 3, as in 01.

## Where the facts come from

- Edge kinds: `symgraph::Graph::outKind` of the split facts' symbol graph
  (`runtime/src/codegen/Passes/EcoSymbolGraph.{h,cpp}`) over the frozen LLVM-dialect module after
  `runEcoToLLVMPipeline` (`EcoProgramLoader.cpp` step 2). `referencedUnits`
  (`runtime/src/codegen/EcoSplit.{h,cpp}`) takes an edge-kind set (default
  `symgraph::AllEdgeKinds`, new) and follows only edges whose kinds meet it, from members and from
  globals reached (a reference to a global is always `Address`, so the call-only set enters none).
  Same code as 02's.
- `buildUnitRefs(facts, plan, cancel, edgeKinds)` (`runtime/src/codegen/EcoUnitPlan.{h,cpp}`)
  passes the set through (default every kind: the unit log's `refs`, unchanged).
  `buildSpeculationRefs(facts, plan, cancel, edgeKinds)` = 01's wrapper contraction over that
  graph. `kSpeculationDeepEdgeKinds = Call | CallMismatch` (`EcoUnitPlan.h`).
- Scheduler (`runtime/src/jit/EcoUnitScheduler.{h,cpp}`): new optional
  `SpeculationOptions::buildDeepRefs`, built right after `buildRefs` on speculative thread 1 under
  the same rules (in flight, `cancel`, bad_alloc -> no graph). `offerRefsLocked` takes a unit's
  list from `refs_` at depth 1 and from `deepRefs_` at depth > 1 (when `buildDeepRefs` was given;
  null keeps the old behaviour: one graph at every depth). Same mutex, no new lock or wait.
- Engine (`runtime/src/jit/EcoLazyEngine.cpp`): `buildRefs` = `buildSpeculationRefs(..., every
  kind)` (01's graph), `buildDeepRefs` = `buildSpeculationRefs(..., kSpeculationDeepEdgeKinds)`.
- Wrapper identity: 01's `isClosureWrapperName` (`runtime/src/codegen/Passes.h`), names built by
  `EcoToLLVMClosures.cpp` from the same constants.
- Unchanged: the unit plan (CGEN_106), cache keys, the unit log's `refs`, AOT output, reach (3),
  the quiet stop, the queue order (anchor, depth, unit id), policy `plan`, seeds.

## Constants and choices (development set only)

- No new numeric constant. Reach stays 3 (as the brief says). The split point (depth 1 = every
  kind, depth >= 2 = calls) is the method's definition, not tuned.
- `CallMismatch` counts as a call: 02's decision, made on the development set (Bench baseline unit
  logs: mismatch-only targets of called units were first-called 93 % of the time, 14 of 15;
  `02-wrappers-calls/raw/edge-kinds-dev.txt`), reused as the brief asks ("as 02 defined them").
- No tuning rows were run (`04-wrappers-depth-tune*`: none).

## Tests (written first; seen failing against stubs: `buildSpeculationRefs` ignoring `edgeKinds`,
the scheduler ignoring `buildDeepRefs`; `/tmp/ecorun/predloop/04-wrappers-depth/failfirst-{jit,unit}.txt`)

- `UnitScheduler: refs follows the deep graph beyond the first step` (`test/jit/UnitSchedulerTest.cpp`,
  `testDeepRefs`): reach 3, first graph and deep graph differ; after unit 0's first call exactly
  1, 2 (depth 1, first graph), 3 (depth 2, deep), 5 (depth 3, deep) are lowered, not 4, 6, 7, 9;
  the first call of held 3 offers its first-graph list afresh (6). Failed first at
  `specLowered == 4`.
- `JitSpec/RefsDeepGraph` (`test/jit/JitSpeculationTest.cpp`, module `kDeepRefs`: main calls
  @Called and creates a closure of @Target; @Called calls @Deeper and creates a closure of
  @DeepTarget): first-step graph main -> {Called, Target}, Called -> {Deeper, DeepTarget}; deep
  graph main -> Called only, Called -> {Deeper} exactly; a DeepTarget wrapper's deep list holds
  DeepTarget; no list names a wrapper-only unit. Failed first at `has(deep[m], c) && !has(deep[m], t)`.
- `JitSpec/RefsDeepEdgeKinds` (02's `kEdgeKinds` module): deep list of main is exactly {called,
  mismatched}; first-step list and `buildUnitRefs` name all four (+ taken, viaGlobal). Failed first
  at the deep-list equality.
- `JitSpec/RefsDeepRun`: end to end under refs, reach 3: Called, Target, Deeper are lowered
  speculatively; DeepTarget and every `__closure_*` are not, within the following second. Failed
  first at that check.
- No existing test changed (01's two tests and `RefsRun`, `RefsGraph` pass unchanged: their
  targets are all at depth 1). Helper `boundedScheduler` got an optional `deep` argument.

## What it does NOT do

- No change to depth-1 references (01's set), reach, the quiet stop, the queue order, seeds,
  policy `plan`, the unit plan or cache keys; no eco-dialect analysis.
- It does not tell applied closures from stored ones (03's idea), and it drops closures created
  by speculated code whether or not they are applied later.
- `jit-scheduler-tsan` not built or run: no lock, wait or thread role changed (two vectors and a
  flag more under the existing mutex, built in the existing unlocked build section).
- Docs: HEAP_103's clause on `buildSpeculationRefs` and the theory sentence in
  `design_docs/theory/backend/native-drivers.md` (both from 01) state the depth rule. No source
  file added (no reconfigure needed on restore).
