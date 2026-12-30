# M1 — audit log

Dated entries, newest last. Each records what was checked against which tree, the verdicts, and
every change to the model. A canary re-audit (parent plan §7.4) adds an entry here quoting the new
hash prefix. The canary (`tla-canary`, `test/tla/manifest.txt`) has run in every build since
2026-09-29 (entry below).

## 2026-09-28 — first implementation

**Tree:** 2026-09-28, post-7c (the tree the plan's adversarial review used). **Tools:** the dev
image: tla2tools 1.8.0 (TLC 2026.09.25 rev 8f4bc8b), Apalache 0.62.2.

### Results

Quick tier (`tla-check`), 18 rows. The state counts are TLC's distinct states:

| Configuration | Expected | Result | States |
|---|---|---|---|
| `MC_quick` | pass | pass, all nine invariants | 2,915,545 |
| `MC_quick_sync` | pass | pass | 216,800 |
| `MC_quick_region_nomajor` | pass | pass | 1,028,216 |
| `MC_quick_region` | violates `MarkerFootprint` (CR-017) | as expected | — |
| 14 mutants (`mutants/*.cfg`) | each its target | each as expected | 346 – 79,098 |

Deep tier (`tla-check-deep`):

| Configuration | Expected | Result | States | Time |
|---|---|---|---|---|
| `MC_deep_ops3` (3 operations per run) | pass | pass | 32,011,689 | 3 min 42 s, 12 workers |
| `MC_deep_long` (6 minors, T = 3, 2 stops, 2 majors) | pass | pass | 21,950,853 | 6 min, 4 workers |
| `MC_deep_wide` (6 ids, 2 fields) | pass | pass | 36,358,263 | 13 min 20 s, 4 workers |
| `MC_deep_region` (region mode, 3 operations, no major) | pass | pass | 9,043,480 | 3 min 16 s, 4 workers |
| `MC_deep_liveness` (`CycleEnds`, fair mutator) | pass | pass | 168,649 | 11 s |
| `mutants/closing_never` | violates `CycleEnds` | as expected | 211,859 | — |

### Counterexamples (the plan's §2.4 timelines, now produced by TLC)

Every counterexample was read, to check that it is the intended story and not another path to
the same invariant. The starting heap: old `1 → 2` and `4`, young `3 → 4`, `r1 → 1`, `r2 → 3`,
empty `c1`. The shortest counterexamples below mostly end at a **pressure finish** at minor 2,
which hands off early. That path was missing from the model before the plan's review.

- **`p1_violation` → `IM1`** (timeline (a), short form). The steps: minor 1, then t0 greys `{1, 4}`.
  A kernel writes `1.f := Nil`. The marker scans 1 (no children) and then 4. Minor 2 promotes 3
  black, and a pressure finish drains and hands off. At `H_Free`, 2 is in `t0Reach` but unmarked.
  In this short form 2 is garbage by then, so no live object is lost.
- **`p1_violation_live` → `NoLostObject`** (timeline (a) as written). The steps: minor 1 and t0.
  `r2 := 1.f`, so the mutator holds 2. `1.f := Nil`. The marker scans 1 after the write. Minor 2,
  a pressure finish, and `H_Free` frees 2 while `r2` points at it.
- **`no_alloc_black` → `IM2`** (timeline (b)). The steps: minor 1 ages 3, and t0 greys `{1, 4}`.
  The marker scans 1 and 4. Minor 2 promotes 3 without marking it. A pressure finish, then at
  `H_Free` 3 is live (via `r2`), old and unmarked.
- **`release_during_cycle` → `IM1`** (timeline (c)). The steps: minor 1 and t0 (grey `{1, 4}`).
  `r1 := 1.f` makes 1 unreachable, with `r1` holding 2. A runtime path frees 1 before it is
  scanned. The marker skips the freed entry and scans 4. Minor 2, a pressure finish, then at
  `H_Free` 2 is live and unmarked.
- **`skip_young_walk` → `IM1`** (timeline (d)). The steps: minor 1, then t0 without the young walk:
  grey `{1}`, so 4 is not greyed. The marker scans 1 and 2. Minor 2 promotes 3 black, and black
  objects are never scanned. A pressure finish, then at `H_Free` 4 is reachable through 3 and
  unmarked.
- **`MC_quick_region` → `MarkerFootprint`** (CR-017, region mode). The steps: minor 1 ages 3. Drop
  `r2`, so 3 is dead. A STW major frees 4, which only the dead 3 referenced. Minor 2 hands 3's
  extent over and keeps the dead 3 as a zombie. The trigger fires, and t0's young walk greys the
  freed 4 (grey `{1, 4}`, `t0Old = {1, 2}`).

The other mutants were read too: each is the plan's story, in its shortest form.
- `lazy_external`: the store is overwritten with `Nil` after t0, before any late read.
- `skip_ylos`: the live YLOS cell itself is left unmarked.
- `hidden_root`: it resurfaces the old garbage object 4.
- `promote_ignores_builder`: it uses the free id 6: builder 6, age it, allocate 5, `6.f := 5`,
  promote 6.
- `handoff_skips_drain`: the full schedule, handing off at minor 4 with greys left.

### Changes from the plan's sketch (plan §4.5), and why

1. **A TLC evaluation error in the sketch.** The builder write's guard
   `await root[r2] = Nil \/ ~builder[root[r2]]` applied `builder` to `Nil`. TLC evaluates both
   sides of a disjunction in an action to enumerate successors, so the left side does not guard
   the right. SANY cannot see this. Fix: `IsBuilder(v) == v # Nil /\ builder[v]`.
2. **The quick bounds.** The plan's `MaxOps = 2` per epoch over four epochs gave more than 6.6
   million distinct states after two minutes, still growing. Measured: 4,893 states with no
   mutator operations, 168,649 with one per run, 2,915,545 with two. Each operation multiplies the
   space by about 17 to 34. New constants:
   - `MaxTotalOps` (the operations per run);
   - `Ops` (the operation kinds explored).

   Every quick configuration explores every kind with two operations per run. Each mutant enables
   only the operations its story needs. That is sound for a negative control, because removing
   behaviours cannot create a violation.
3. **Dead-state hygiene** (primer §4.2). A free resets the freed id's fields, age, builder flag and
   mark, and `mark` and `grey` are cleared outside a cycle. A freed id's `gen` is kept, because
   CR-017's path reads it. The state count barely changed, and the model got simpler to read.
4. **`ReachIn`**: an early-stopping `RECURSIVE` fixpoint (TLC only), in place of the `|Obj|`-round
   recursive function. It gives the same state counts and is about 4× faster (`MC_quick`: 84 s →
   20 s on 10 workers).
5. **Mutants added** so that every invariant and property has one (rule A6). The plan's table had
   none for `NoLostObject`, `DeferredOK` or `CycleEnds`:
   - `p1_violation_live` targets `NoLostObject`;
   - `defer_live_ylos` targets `DeferredOK`;
   - `closing_never` targets `CycleEnds`.
6. **`CycleEnds` needs the mutator's procedure steps under fairness.** PlusCal's `Mutator` action
   excludes its procedures, so the fair action is `MutatorAll`.
7. **`SnapshotLemma.tla`** (the plan's §4.7) was written for Apalache. Its results and changes are
   in the next section.

### The snapshot-closure lemma (`SnapshotLemma.tla`, plan §4.7)

Apalache 0.62.2, 5 objects, 1 field, 2 roots, 1 store. The inductive step was checked one action
at a time, 10 to 12 checks in parallel on 12 cores. The times are wall-clock under that load.

| Check (`lemma/*.args`) | Expected | Result | Time |
|---|---|---|---|
| `base5`: `LemmaInv` holds in the starting heap | pass | pass | 30 s |
| `step5_<A>`: `LemmaStep` for each of the 15 actions | pass | **pass, all 15** | from 5 min (`Handoff`) to about an hour: `MinorT0` 64 min, `MinorCycle` 62 min, `BWrite` 33 min, `MinorIdle` 30 min, `Alloc` 25 min, the rest 7 to 22 min |
| `im2_5`: `LemmaImpliesIM2` in every state satisfying `LemmaInv` | pass | pass | 20 s |
| `neg5_P1Write`: a kernel write to an old object | violates `LemmaCoreStep` | as expected | 67 s |

**Verdict: `LemmaInv` is an inductive invariant of the heap actions for 5 objects.** It holds in
the starting heap, and every one of the 15 actions preserves it from any state that satisfies it.
So it holds in every reachable state, with no bound on time or on the number of cycles. With the
grey set empty it implies IM2: every reachable old-gen cell is marked. The snapshot-closure lemma
(`SnapshotClosure`) and the marker's completeness are proved at this heap size, not just
model-checked.

The module text that was checked is the committed one, except for two things. The header comment
changed, and `P1Write` / `LemmaCore` / `LemmaCoreStep` were added. Those definitions are outside
`Next`, `Init`, `IndInit`, `LemmaInv` and `LemmaStep`. Every checked copy was diffed against the
committed file.

The negative control fails in `OldSHClosed`, not in `FieldsFrozen` (which only restates P1, and
is left out of `LemmaCore` on purpose). The counterexample: post-t0 black 3 → t0-old 4, and the
write `4.f := 3`. So S_H's old graph is no longer closed under fields. That conjunct is where P1
enters the argument: it is what makes "trace today's heap" equal "trace the t0 graph". So the
lemma needs P1 beyond the statement of P1 itself.

**How the lemma was made checkable.** Each problem was found in a run and fixed:
1. **The plan's `LemmaInv` was not yet inductive.** Four counterexamples to induction (CTIs), all
   from unreachable states:
   - `AgeOrder` must cover only **live** young objects. A dead object can point at a freed id
     that a later allocation reuses. This was found by hand while writing the module.
   - An idle state needs `IdleClean`: no greys, no deferred frees, no marks. Also found by hand.
   - `YlosShapes`: `deferred` and `t0Ylos` hold young large objects only. The first run's CTIs
     for `MinorCycle` and `Handoff` both started from an old or non-YLOS id in `deferred` or
     `t0Ylos`.
2. **The encoding stalled Z3.** Reachability was a fold of set comprehensions over symbolic sets,
   and `Live` and `WhiteReachable` repeat it in several conjuncts. No single action's step
   finished in 35 minutes. The rewrite:
   - reachability became a boolean vector over the concrete ids, iterated N times;
   - `SuccIn` and `Held` became filters over `Obj`;
   - `WhiteReachable` became one vector from the whole grey set, instead of a fold per (object,
     grey) pair. The two are equivalent.
3. **Checking the type predicate stalled.** `x \in SUBSET Obj` as a *checked* conjunct makes
   Apalache expand the powerset. The module keeps `TypeGen` for generating `IndInit`, and
   `TypeInv` (`\subseteq`, pointwise ranges) inside `LemmaInv`.
4. **The inductive step is an action invariant** (`LemmaStep == LemmaInv'`), checked on the
   transition only, one action per run. Otherwise Apalache first re-checks all of `LemmaInv` on
   the `IndInit` state, which is true by construction and was the costliest query.

**Scope.** 5 objects, not the plan's 6 then 8: at N = 5 the slowest action already takes about
an hour on a loaded machine (`MinorT0`, `MinorCycle`). N = 6 is the next step; run it overnight with
`run_models.py --tier deep --config lemma/`, after changing `CInit5` to `CInit6` in the
`.args` files. The lemma covers legacy mode only, because region mode has CR-017.

### Not done in this step

- The canary (`TLA-REGION` markers, `test/tla/manifest.txt`, `tla-canary`): parent plan Step 1.
- Trace validation (plan §8): hooks, the cycle projection, and the tiny-graph driver.
- The weak-memory companions W3/W4 (M1's A4 row).

## 2026-09-29 — trace validation (plan §8, rule A5)

**Tree:** 2026-09-29 (post-7c, with the compiled-out `ECO_TLA_TRACE` hooks added this day).
**Tools:** the dev image: tla2tools 1.8.0 with CommunityModules (Json, IOUtils), g++ 12, cmake,
ninja. The shared infrastructure (hooks header, recorder, merger, `common/Trace*.tla`, runner,
`tla-trace`) is described in `test/tla/README.md`, "Trace validation"; the events and hook points
in MAPPING.md §10.

### What was built

- **Hooks** (compiled out unless `-DECO_TLA_TRACE=1`) in `ThreadLocalHeap.cpp` (`minorGC`,
  `majorGC`, `startMarkCycle`, `finishMarkCycleNow`, `completeMarkCycle`), `OldGenSpace.cpp`
  (`greyObject`, `scanEntry`, `runPostMarkTail`, `beginMarkCycle`, `launchBackground`,
  `reapBackground`, `assistEpisode`, `closingFinish`, `runCycleStepConcurrent`) and
  `GCHelperPool.cpp` (`GCMarkGang::memberLoop` / `run`, `GCBackgroundGang::memberLoop` / `launch`
  / `joinLocked`, `stopAllForFork`). The production objects compile unchanged: with the build
  tree's own flags (clang, `-O2`, asserts on), the preprocessed `EcoRuntimeStatic` sources of the
  three files contain no trace token, only one `((void)0);` per hook.
- **(a) Cycle projection**: `TraceCycle.tla`, on the trace build of `heap_driver.cpp`
  (`gc-heap-trace cycle <scenario>`): 200 steps, a cycle forced every 20 minors (the old graph of
  60,000 pairs), a mutator fork two or three steps after each t0, an explicit major every 60 steps
  mid-cycle. Five scenarios: `legacy-b2` (B = 2, T = 4), `legacy-b4-t8` (B = 4, T = 8),
  `parminor-b2` (4 parallel minor workers), `region-b2` (region nursery, mode 2) and
  `pressure-b2` (a 20 MiB heap: cycles start on global pressure and about half end on the
  pressure finish).
- **(b) Tiny graph**: `TraceHeap.tla`, on `test/gc-heap-tsan/tiny_graph.cpp`
  (`gc-heap-trace tiny <seed> <steps> <B> <T> <jitter>`): at most 8 Tuple2 objects (one pointer
  field; the id in the unboxed field), two roots, an external root scanner as `c1`, random loads,
  drops, store writes and reads, chain-shaped allocations, triggers, forks and majors, with the
  background members started up to `jitter` µs late so that they scan while the mutator runs.
- **Negative controls**: each trace spec has doctored-log rows (`mutate=`) that must be rejected.

### Results (`tla-trace`, 2 rows at a time, 2 TLC workers each)

| Row | Events | Expected | Result | TLC states | Time |
|---|---|---|---|---|---|
| (a) `cycle,legacy-b2` | 340 | accept | accept | 5,798 | 2.7 s |
| (a) `cycle,legacy-b4-t8` | 384 | accept | accept | 7,688 | 2.7 s |
| (a) `cycle,parminor-b2` | 302 | accept | accept | 4,537 | 2.8 s |
| (a) `cycle,region-b2` | 347 | accept | accept | 6,086 | 2.5 s |
| (a) `cycle,pressure-b2` | 495 | accept | accept | 10,032 | 3.2 s |
| (a) `legacy-b2`, `drop:closing:1` (no closing join at k = T) | 339 | reject | reject at event 19 of 339 | 393 | 1.9 s |
| (a) `legacy-b2`, `set:step:2:k=5` (a wrong k) | 340 | reject | reject at 12 | 272 | 1.7 s |
| (a) `legacy-b2`, `drop:minor:6` (a handoff without its minor) | 339 | reject | reject at 20 | 398 | 1.9 s |
| (a) `pressure-b2`, `swap:pressure:1` (a reap before the pressure decision) | 495 | reject | reject | 7,451 | 2.5 s |
| (b) `tiny,1,60,2,2,300` | 313 | accept | accept | 1,586 | 3.2 s |
| (b) `tiny,3,80,2,4,2000` | 417 | accept | accept | 2,395 | 3.4 s |
| (b) `tiny,14,80,1,4,1500` | 436 | accept | accept | 2,045 | 3.2 s |
| (b) `tiny,25,80,2,3,800` | 465 | accept | accept | 2,882 | 3.7 s |
| (b) `tiny,25`, `drop:scan:1` (a scan that never happened) | 464 | reject | reject | 198 | 2.4 s |
| (b) `tiny,25`, `set:t0end:1:greys=99` (a wrong snapshot) | 465 | reject | reject at 7 | 30 | 2.2 s |
| (b) `tiny,25`, `set:heap:1:old=510` (a heap the model cannot have) | 465 | reject | reject | 58 | 2.3 s |
| (b) `tiny,25`, `set:marks:1:marked=510` (a liveness decision the model cannot make) | 465 | reject | reject | 302 | 2.5 s |
| (b) `tiny,25`, `drop:closing:1` | 464 | reject | reject | 285 | 2.4 s |

18/18 as expected in 26 s. The logs depend on the schedule, so every run is different. Beyond
the registered rows: 15 more cycle runs (each scenario three times) and 24 more tiny-graph seeds
(B = 1 or 2, T = 2 to 4, jitter 100 to 2,200 µs) were all accepted. Across those runs the logs
held every cycle path M1 has: scheduled handoffs, pressure finishes, joins (a major during
marking, and after the closing), fork stops with and without work left (relaunch or finished),
stops after the members had already finished, early done, assists, closings with and without
work, and, in (b), scans by the background members and by the mutator as member 0 of the
in-pause gang runs (676 and 49 scans in the kept logs).

### Finding: a model error, fixed

**The model's assist could not stop while grey entries were left.** Trace (a) rejected
`pressure-b2` and `parminor-b2` runs at the same pattern: a step with an assist, then a fork stop,
then at the next step `reap done = false`, `relaunch`: the code still had work. The model could not
relaunch, because its `A_Loop` (`while n < AssistMax /\ grey # {}`) had to scan until the grey set
of the static heap was empty. The code's assist does not: an Assist leaves as soon as its own grey
set is empty and a steal finds nothing ("never idles: leave", `runMarkerLoop`,
`MarkWork.hpp:461-462`), so it scans fewer entries than its budget while other entries sit in the
background members' private stacks and rings; and one that joins a stopped control scans nothing.
The model was more restrictive than the code (it missed behaviours), a gap the model checks could
not see.

Fix: `A_Loop` may leave early (`either` scan `or goto A_Done`). PlusCal re-translated; MAPPING.md
§2, §3 and §8 updated. `run_models.py --model M1`: **18/18 as expected** in 100 s (2 × 2 workers);
`MC_quick` 3,005,665 states (was 2,915,545), `MC_quick_region_nomajor` 1,066,396 (was 1,028,216),
`MC_quick_sync` 216,800 (unchanged), every mutant still fails with its target. The deep tier was
not re-run: every configuration uses `AssistMax = 1`, where an assist that stops at once reaches
the same state as P_Decide's "no assist" branch (only `pc` differs), so the reachable heap, cycle
and episode states, and with them every invariant's verdict, are unchanged. The lemma
(`SnapshotLemma.tla`) has no `Assist`: its `Scan` action covers every scan.

### Found on the way (harness and spec, not the model or the code)

- `MaxMinors` equal to the log's number of minors stopped the model's mutator loop before the
  log's last operations: the trace specs use the count plus one.
- Outside a cycle the mark bitmap is not the allocation record (reachable old objects read 0 after
  a handoff or a STW major), so "unreachable and bit clear" cannot tell a free after the pause.
  The driver reads the marks with a probe at `runPostMarkTail`'s entry, where they are the
  liveness decision.
- A STW major moves nothing: an unreachable young object stays until the next minor.
- A `.cfg` bound computed over the whole log made TLC's initial states take 25 s; the merger now
  counts events in the header (`TraceCount`).

### No code defect found

Every run of the real allocator is a behaviour of M1 at the projection of (a) and at the object
level of (b): the snapshot's greys, every scan, every mark at every handoff and STW major, every
promotion and every free agree with the model, in legacy mode, with 1 or 2 background members,
fork stops and joins.

### Limits

- (b) runs legacy mode only, without young large objects, builders or pressure finishes; region
  mode is in (a) only (CR-017 stays M1's `quick_region`).
- In (b) the second foreground member (`eco-mark1`) never took work: the mutator, as member 0 of
  the assist and closing runs, scanned every in-pause entry. The spec maps a foreground member's
  scan like the mutator's (`A_Loop` / `D_Loop`), but no log has exercised that case yet.
- Allocate-black is checked through its effect (a promotion left unmarked would be freed at the
  handoff, and `marks` and `heap` would differ from the model), not event by event.
- Mark bytes are not ordered: a `grey` logs no byte value. M1's steps on different objects commute,
  and bytes are M4's (its trace can add `rmw` fields; the merger chains them).
- The fork stop comes from the mutator between pauses (a real `fork()`), never from another
  thread during a pause (CR-003/004/005 are M6's).

### Not done

- The canary lines for M1 (`TLA-REGION` markers, `test/tla/manifest.txt`): parent plan Step 1.
  The hooks sit inside functions M1's A9 row lists; a pin taken before them sees them as a change.
- The weak-memory companions W3/W4: see MAPPING.md §7.

## 2026-09-29 — canary baseline (test/tla/README.md "The canary")

The canary (`test/tla/manifest.txt`, `tla-canary` in every build) was first pinned today: 69 pins
name this model (8 census, 3 file, 19 grep, 39 region); the list is in MAPPING.md's "Canary pins (A9)" block. This is the
baseline: the pinned code is the code this model was checked against today (after the trace hooks,
wave 3's fixes and the `TLA-REGION` markers landed). From now on, a pin that fires needs an entry
here quoting the new hash prefix before `check-tla-manifest.sh --update` accepts it.

## 2026-09-29 — the snapshot-closure lemma at 6 objects (partial; stopped)

The same `lemma/*.args` checks with `CInit6` in place of `CInit5` (Apalache 0.62.2, `nice -n 19`,
two to eight at once on the shared 12-core machine). Stopped on the owner's request after about
10 hours; the unfinished steps were not run to completion.

| Check | Result | Time |
|---|---|---|
| `base` (LemmaInv holds in the starting heap) | pass | 12 s |
| `im2` (LemmaInv implies IM2) | pass | 126 s |
| `neg_P1Write` (P1 broken) | violates `LemmaCoreStep`, as expected | 56 s |
| step `Alloc` | pass | 15,108 s (4.2 h) |
| step `BAlloc` | pass | 11,037 s (3.1 h) |
| step `Closing` | pass | 10,622 s (3.0 h) |
| step `CellW` | pass | 14,108 s (3.9 h) |
| steps `BClear`, `BWrite`, `CellR`, `Drop`, `Scan`, `MinorT0`, `MinorCycle` | stopped unfinished (up to 4.6 h in) | — |
| steps `Load`, `Handoff`, `MajorIdle`, `MinorIdle` | not started | — |

So at 6 objects the base case, the IM2 consequence, the negative control and 4 of the 15 inductive
steps check out; the lemma is **proved** only at 5 objects (above). Each step costs 3–4+ hours
here at 6 objects, against 5–64 minutes at 5, so 8 objects is out of reach on this machine. The
nightly workflow (`.github/workflows/tla-nightly.yml`, `lemma` matrix) runs the 5-object rows.


## 2026-09-29 — ABA audit: a freed cell reused at the same id

**Why:** register CR-034, a structure that remembered an object by address after a STW major freed
it (ABA). The models name objects by logical ids, so they rarely reuse an id while something still
refers to it. This entry checks M1's scope: deferred frees, the t0 YLOS snapshot, the cycle's grey
entries and the cycle blocks. **Tree:** 2026-09-29.

### Code verdicts (M1's scope)

- `deferred_frees_` (`OldGenSpace.hpp:1501`; filled `sweepNurseryLargeBodies` `OGS:7656-7661`,
  consumed `processDeferredFrees` `OGS:5077-5085` at the handoff, before reclaim): **safe**. The
  deferral unlinks the index key and recycles the id, but the cell stays allocated until the
  handoff, and IM5 (no release during a cycle) keeps its block. No other object can occupy the
  address, so `freeLargeBodyCell`'s erase by address hits the same cell. The model says the same
  with `DeferredOK` (`deferred ⊆ alloc`).
- The t0 YLOS set (`snapshotYoungLarge` `OGS:4426`, validate-only `mark_view_.ylos_t0`):
  **safe**. A t0 YLOS is either promoted in place (the same object) or deferred when it dies, so
  its address is never reused before the handoff (`NoReleaseInCycle`).
- `cycle_alloc_log_`, `cycle_t0_reach_`, `im11_t0_greys_` (validate-only): **safe**, for the same
  reason (no free of a logged cell during a cycle; the checks run before the handoff frees).
- `nursery_visited_` (`OGS:3345`): **safe**. It is cleared by every `prepareMark` (`OGS:3051`) and
  used only by a serial STW mark, inside one pause, while nothing moves.
- **The cycle's grey entries: hazard, a consequence of CR-017.** The t0 walk can grey an old cell
  that a STW major freed (CR-017). That grey entry is an address kept across a point where the cell
  can be reused. During the cycle the cell is handed out again through the mixed free lists:
  `allocateFromSizeClassBitmap` rungs 2 and 4 (`OGS:977`, `:988`) and `allocateFromBagPage` step 1
  (`OGS:2581`). `prepareMark` does not clear the free lists at t0. A background marker that pops the
  stale entry after the reuse scans the new object, because `scanObject` skips only `Tag_Free` and
  `Tag_Forward` (`OGS:3599`). The new object may be:
  - a YLOS being filled by the mutator, or with young children. Then `greyObject<ParallelMark>`
    aborts in every build ("parallel marker reached nursery object", `OGS:3310-3313`);
  - a promoted copy in the middle of its minor. Its fields still name from-space objects until the
    copy is scanned.

  Either way the marker's reads race the writer's plain writes (S2). Validate builds abort earlier,
  in IM4 (`assertCellWasWhite`), at the pop. CR-017's fix removes the stale entry and this with it.

### Model changes

- **New invariant `MarkerNoYoungKid`** (MODEL_M1_2): `MarkerFootprint`'s second conjunct, on its
  own. A marker never holds an allocated object with a young child. It is split out so that a
  configuration can target the reuse consequence: in CR-017's configuration the first conjunct
  fails at t0, before any reuse.
- **New configurations.** Each puts the old id 4 in `YlosIds`, so the mutator's `alloc` may give
  the freed old cell 4 to a young large object. That is the one mutator allocation that lands in an
  old-gen cell. No new constant; the existing rows are unchanged (`MC_quick` still has 3,005,665
  states).
  - `MC_quick_reuse` (legacy, one STW major, all nine invariants plus `MarkerNoYoungKid`): **pass**,
    2,976,835 states, 82 s on 2 workers.
  - `MC_quick_region_reuse` (region, one STW major, the story's operations): **violates
    `MarkerNoYoungKid`**, 126,734 states, 20-state counterexample. Minor 1 ages 3 (alive through r2).
    The mutator allocates YLOS 5 into r2, so 3 dies. A STW major frees 4. Minor 2 keeps the dead 3
    as a zombie. The t0 walk greys the freed 4 (CR-017). The mutator reallocates 4 as a YLOS whose
    field is 5, while the stale entry is still grey. This is exactly the code chain above.
  - `MC_quick_region_reuse_live` (the same bounds, the other eight invariants): **pass**, 3,721,152
    states, 111 s on 2 workers. In M1's abstraction the stale grey plus the reuse loses no reachable
    object. The byte-level consequences are M4's (BitFaithful).
- **New mutant `defer_released`:** `P_Minor` releases a deferred cell at once but keeps it on
  `deferred`, so `H_Free` frees whatever holds the id by then. It **violates `NoLostObject`**:
  291,679 states, 28-state counterexample (t0; YLOS 5 allocated and dropped; the next minor defers
  and releases 5; 5 is reallocated and rooted; a pressure finish frees it). This shows M1 would see
  the ABA if the code ever released a deferred cell early.
- `MAPPING.md` §3 (the reuse row), §5 (`MarkerNoYoungKid`), §8.

### Results

- `run_models.py --model M1` (quick tier, 2 × 2 workers): **22/22 as expected** in 230 s. Every
  earlier row's state count is unchanged (`MC_quick` 3,005,665; `MC_quick_region_nomajor`
  1,066,396).
- New rows (runner counts): `MC_quick_reuse` pass, 2,976,835 states; `MC_quick_region_reuse`
  violates `MarkerNoYoungKid`, 121,924 states; `mutants/defer_released` violates `NoLostObject`,
  298,511 states; `MC_quick_region_reuse_live` pass, 3,721,152 states.
- `run_traces.py --model M1`: **18/18 as expected** in 23 s. The trace specs extend the model, and
  the new invariant and mutant branch do not change them.

Register: the stale-grey reuse is a new consequence of CR-017, reported to the orchestrator as a
candidate entry. It flips to `pass` together with `MC_quick_region` in CR-017's fix.


## 2026-09-30 — canary: HEAP_071 and HEAP_072 merged (test/tla/README.md "The canary")

New hash prefixes: 3c350fb64616 (`NR.minorGCRegion`), dbff5f1887fb (grep H8).

The canary fired after the SG4 and LB3 changes (gc-opt-loop rows, 2026-09-29) were merged onto the
TLA+ tree, which had been pinned from `keep-TA2`. The two changes are the two fixes of `2-gc-bugs.md`.
Snapshots `keep-TA2` and `keep-LB3` show the exact diff: reversing the edits below reproduces every
old manifest hash, and the current `NurseryRegion.cpp` is `keep-LB3`'s apart from the markers.

- **Bug 1, HEAP_071** (SG4): no header-only heap object; the default shadow granule is 16 B.
  `copyClaimedR` (`NR:406-412`): the "survivor under 16 B" abort also fires in validate builds at any
  granule, and reports the tag. This is a validate-only check before the copy, not a protocol step.
- **Bug 2, CR-034 → HEAP_072** (LB3): a region generation's YLOS member is an incarnation, not an
  address. `reachYoungLargeR` stamps `LargeBodyMeta::join_minor = R.minor_seq` inside the existing
  `ylos_mu_` section (`NR:538`). The hand-over and ageing preps of `minorGCRegion` accept an entry
  only through `youngLargeMember(y, X.gen_minor)` (`NR:758`, `:780`), and so does the validate-only
  P1 census (`NurserySpace.cpp:2830`, which is why grep H8 lost that line).

Neither fix adds an atomic, a lock, a memory order or a shared location (the censuses did not
fire). The rest of both changes is not pinned: `youngLargeMember` and the `join_minor` field
(`OldGenSpace.hpp`), a validate-only HEAP_051 check at the end of `markLiveMergeAll`, the empty-Bytes
constant in the kernels and heap helpers, and the defaults (`shadow_granule_log2` 4,
`major_gc_live_budget` 3.0).

**Verdict: no model change.** H8 (the YLOS index) is still written only by the minor, which now also
writes `join_minor` under `ylos_mu_`, and release-build markers still read only `MarkView::ylos_t0`
(`gen`, `t0Ylos` here). The census line that left H8 is validate-only. The `minorGCRegion` edits are
in the hand-over prep, which M1 models only as the minor's object-level footprint (`P_Minor`), and
that footprint is unchanged. CR-017 is not touched by either fix: `MC_quick_region` still violates
`MarkerFootprint`.

Runs (2026-09-30, this tree): `run_models.py --tier quick`, 3 jobs × 4 workers: M5 64/64 in 159 s,
M1 22/22 in 63 s, M2 33/33 in 57 s, M3 12/12 in 8 s, all as expected. M5 deep rows `--config boundary`,
`ylos_stamp_k2` and `ylos_drop_k2`, one row at a time, 8 workers: 11/11 as expected in 1,173 s, with
state counts identical to the entries of 2026-09-29. `tla-trace` (harnesses rebuilt on this tree):
135/135 as expected in 140 s.

## 2026-09-30 — register-fixes §3.2: CR-018 fixed, live_bytes counted in every phase (test/tla/README.md "The canary")

Pins fired: region `OGS.initObjectHeaderWithSize` (new hash prefix **2d1af3f18a67**), region
`OGS.finalizePoppedCellW` (new hash prefix **26356efabd55**).

Change (plans/threaded-gc-register-fixes.md §3.2; HEAP_073 new, HEAP_051 amended): both functions
now add the cell's bytes to `BufferMetadata::live_bytes` in EVERY phase (before: only while
`marking_active || gc_phase_ != Idle`). The allocate-black part M1 models (colour, the TV5/IM4
checks, `setMarkBitAtomic`) is unchanged and still gated on the phase; during a cycle the add is the
same relaxed `atomic_ref` `fetch_add` as before. At Idle (no cycle, so no marker exists) the add is
a plain owner write in `initObjectHeaderWithSize` (atomic while `par_promo_active_`) and a relaxed
`fetch_add` in `finalizePoppedCellW`. No step of M1's cycle (t0, slices, handoff, IM4/IM5) reads or
writes `live_bytes` outside that window differently. A negative-control flag
`test_idle_uncounted_` restores the pre-fix Idle gate (tests only).

**Verdict: no model change needed.**

## 2026-09-30 — register-fixes Phase 2 (§4.1-§4.4): CR-014, CR-001 (race), CR-002, CR-028 fixed (test/tla/README.md "The canary", one audit for the batch)

Pins fired for M1: region `OGS.finalizePoppedCellW` (**4d8b93453093**), region `OGS.finalizeBitmapCellW` (**296d0825c9c5**), Census `runtime/src/allocator/OldGenSpace.cpp` (**2afe7bc4cf4d**: the relaxed `std::atomic_ref<GCPhase>(gc_phase_)` store in `lazySweep`'s `completeSweep` and the relaxed loads in `finalizePoppedCellW`, `finalizeBitmapCellW` and the validate-only PM8 check) and census `runtime/src/allocator/OldGenSpace.hpp` (**493c238780a8**: `static_assert(std::atomic_ref<GCPhase>::is_always_lock_free)`).

Change: the two promotion finalizers read `gc_phase_` with a relaxed `atomic_ref` load instead of a plain read (CR-001's race half, HEAP_067); the allocate-black decision (`marking_active || phase != Idle`), the colour, the `setMarkBitAtomic` and IM4 are unchanged. M1 models the cycle's allocate-black as a decision of the phase; how the phase word is loaded is not M1 state (M4's `NoRacePhase` and W3d cover the access).

**Verdict: no model change needed.**

## 2026-09-30 — register-fixes Phase 3 (§5.2): CR-017 fixed, model first (HEAP_074; test/tla/README.md "The canary")

Pins fired for M1: region `TLH.majorGC` (**dde8f0dcca5e**), region `NT.mergeJob` (**2892c92bf479**),
and the new region pin `NR.zapDeadAfterMajor` (M1, M5; added with `-`, hash filled by `--update`).

**Model updated first (NEW RULE, passed TLC before any code).** `J_STW` (PlusCal, re-translated): in
region mode, unless `MUTANT = "no_cr017_fix"`, the major also frees and scrubs
`zap == {o \in YoungObjs \ Live : age[o] = 1 /\ o \notin YlosIds}` (the Young extents' survivors the
mark did not reach = `NR.zapDeadAfterMajor` over `nursery_visited_`), and `zombie := zombie \ zap`
(a no-op: zombies are not in `YoungObjs`; the Tenuring extent is never zapped).
- `MC_quick_region`: **pass** with every invariant (all nine plus `MarkerNoYoungKid`), 3,076,632 states
  (was `violates:MarkerFootprint`). `MC_quick_region_reuse`: **pass**, every invariant, 3,695,406 states
  (was `violates:MarkerNoYoungKid`).
- New mutants (A6): `mutants/no_cr017_fix.cfg` violates `MarkerFootprint` (117,025 states);
  `mutants/no_cr017_fix_reuse.cfg` violates `MarkerNoYoungKid` (152,512 states).
- Quick tier 24/24 as expected (87 s). Deep `MC_deep_region` pass, 9,354,285 states, 50 s (it has
  `MaxMajors = 0`: unchanged by construction). Apalache `lemma/step5_MajorIdle` pass (141 s; the
  lemma is legacy-mode only and does not include `SnapshotMark`, so its rows cannot change).
- `NT.mergeJob` (CR-038's step 5c, slot clearing of dead ageing-generation YLOS): M1 has no ageing
  generations (k = 1); no M1 change. `TLH.majorGC`: the zap hook, as above.
- Trace: `TraceCycle` keeps only cycle events (`.keep`), so the new `mzap` event is dropped there;
  the cycle rows still pass (see the M5 entry for the run).

**Verdict: model updated (J_STW zap), MAPPING.md updated (J_STW row, region-mode row, the lemma note,
canary pin `NR.zapDeadAfterMajor`).**

## 2026-10-01 — register-fixes §6.1: CR-019 fixed, relaxed atomic whole-word YLOS header access (test/tla/README.md "The canary")

Pins fired: region `OGS.promoteYoungLarge`, new hash prefix **ab64ef2a56ee**.

Change (plans/threaded-gc-register-fixes.md §6.1, CR-019; HEAP_062/HEAP_067 amended): every
access to a header word that another thread may touch during a legacy parallel minor is a relaxed
atomic whole-word access through the new helpers `loadHeaderRelaxed` / `storeHeaderRelaxed`
(`AllocatorCommon.hpp`, newly census-pinned for M3, M4). Writers: `reachYoungLargeP` (age++ under
`ylos_mu_`), `promoteYoungLarge` (age = 0), region `reachYoungLargeR` (age = 1). Readers:
`lazySweep`'s gap sweep (one load per live object, reused for the trace event), the header walk
(one load reused for tag, sentinel and pin), the large-block branch's pin read, and the
validate-only `validateV11` walk. The values written are unchanged (tag/size/pin kept); no lock,
step order or memory order beyond "relaxed" is added, so no happens-before edge changes. TSan:
`det-cr019` both orders and `ylos-sweep` are clean (were: a report every run).

M1 reads no YLOS header bit (its snapshot keys on the mark bitmap and the body index); the age write is the same value change as before, now one atomic word store. **Verdict: no model change needed.**

## 2026-10-01 — register-fixes §6.3: CR-007 fixed, no-wait acquire for a promotion holder with n > 1 (test/tla/README.md "The canary")

Pins fired: regions `OGS.releaseBlockToAllocator` (**2dc05c9c0440**), `OGS.releaseUnassignedBlockToAllocator` (**b1038520c58f**).

Change (plans/threaded-gc-register-fixes.md §6.3, CR-007; HEAP_058/HEAP_059 amended): a promotion
holder of a parallel promotion with n > 1 workers (`OldGenSpace::acquireWaitPolicy()` =
`AcquireWait::AvoidUnderPromo`, passed at `ensureBagPageAvailable`, `allocateFromBagPage` and
`allocateLargeBlock`) gets the no-wait policy in `Allocator::acquireOldGenBlock` (modes 1/2 with
decommit on): (1) the first fitting **Pending** extent (`PageWork::isPending`, job-blind; `onReuse`
cancels it, never waits), (2) else a fresh bump, (3) else -- the old-gen cap leaves no bump room --
today's first fit (may wait; counted). The first-fit body was factored into a `takeFreeAt` lambda
(no behaviour change for `Allowed`). New PageWork API: `isPending`, `decommitOn`, `noteNoWait` (the
counters `nowait_pending_reuse_bytes`, `nowait_fresh_bytes`, `nowait_fallback_waits` and the M7 trace
event `nw`), `noteNoWaitSkip` (`nowait_skipped_extents`). Validate builds: a no-wait Pending reuse
must not raise `reuse_waits`, and `releaseBlockToAllocator` / `releaseUnassignedBlockToAllocator` abort
while `acquireWaitPolicy() != Allowed`. No lock, atomic or memory order is added; every new
PageWork call runs under `thread_mutex_` like the old ones.

Only a validate-only abort was added at the top of the two release functions (no release inside a parallel promotion with n > 1, already true since CR-014/CR-016). Nothing M1 models changes. **Verdict: no model change needed.**


## 2026-10-01 — register-fixes Phase 5: fork, exit and gangs (CR-003/004/005/013/015/023/031/032) (test/tla/README.md "The canary")

Pins fired: regions `OGS.afterSnapshot` (**3bea1fd891bb**), `OGS.launchBackground` (**011248915015**), `OGS.runCycleStepConcurrent` (**289cdccf4bd4**), `OGS.closingFinish` (**af1f59d07ebb**), `TLH.minorGC` (**896f924a1e35**), `TLH.majorGC` (**69a04246e15b**); census `P1Census.cpp` (**ce0924594df0**); grep `F.bgEp` (**add33fc189d1**).

Change (plans/threaded-gc-register-fixes.md §7, Phase 5; HEAP_007 fork contract, HEAP_058, HEAP_065,
HEAP_070 amended, HEAP_075 new): (1) `GCFork.{hpp,cpp}`: ONE `pthread_atfork` registration with fixed
layers (gangs: registry -> each background gang's `m_` to set `fork_hold_` -> `stopAllForFork` -> each
gang's `m_` held -> `GCMarkGang` `run_m_` -> its `m_`; allocator: `thread_mutex_`; census: the P1 census
mutex and detector N's; pool: `GCHelperPool::m_`, drained and held); the three old registrations are
gone. (2) No teardown holds `thread_mutex_` while it takes a gang lock (`cleanupThread`,
`finishTenureForExit`, `reset`, `~Allocator`). (3) CR-003/015: `post`'s Idle->Posted CAS and the enqueue
in one `m_` section; the pool prepare drains and keeps `m_` in one section; the allocator layer locks
`thread_mutex_`, the child re-creates it and records `fork_child_` / `fork_owner_`. (4) CR-013/004:
`GCBackgroundGang::launch` returns false (refuses) while `fork_hold_`; `launchBackground` then leaves
`bg_ep_ = None` (`cm.episodes_refused`), `tenureLaunch` / `tenureConcLaunch` count `rs.fork_refusals`
and the join's orphan path finishes the job. (5) CR-023: `stopAndJoin` waits for
`generation_ != my_gen || finished_ >= members` and clears `running_` only for its own generation;
`launch` notifies `cv_done_`. (6) CR-005: `closingFinish` accepts `bg_ep_ == None`. (7) CR-031:
`~Allocator` (and `initThread`, `getCombinedStats`, `validatePageWork`) never touch a heap the forker
does not own in a forked child; validate builds check `ThreadLocalHeap::owner_` in `minorGC` /
`majorGC`. (8) CR-032: the census layer; `atexitReport` returns in a forked child. Trace-only: the
probe `m6.tm.held` in `onGCPauseEnd` (under `thread_mutex_`), `fork.bghold`, `gang.refuse`, the step
event's `refused` field and an M1 `stop` after a refused launch.

M1's cycle sees a stopped episode as the Forker's step (`F_Loop`: `episode := "none"`, the work stays
grey). A launch refused under a fork's hold is exactly that: the episode was launched and stopped at
once; the next step relaunches, the closing drains. So no M1 step changes. The M1 trace logs a refusal
that way: `launch`, then (t0) a `stop` right away, or (relaunch) the step with `ep = "running"` and then
a `stop`. New trace row `cycle,refuse-b2` (a test-hook hold around the t0 minor of every second cycle
and around the relaunch after each fork; 15 refusals in the run): **accept** (398 events, 9,377 states),
and its negative control `drop:stop:1` **reject**. `run_traces.py --model M1`: 20/20. The closing's
assert now accepts `None` (M1's `D_Done` already models a drain after a stopped episode). The P1 census
gained a fork layer (a mutex held across fork, a flag set in the child): no census decision changes.
`TLH.minorGC` / `majorGC` gained a validate-only owner check at entry. **Verdict: no model change
needed (trace projection extended for refusals).**

## 2026-10-01 — frontend-heap-release P1: new pin TLH.majorGCAndShrink (test/tla/README.md "The canary")

New pin (no hash fired in M1): region `TLH.majorGCAndShrink` (M1, M4, M8).

plans/frontend-heap-release.md P1 (§3, HEAP_076): the explicit release. New `ThreadLocalHeap::majorGCAndShrink` (TLA-REGION `TLH.majorGCAndShrink`): ONE pause and ONE sync point (an outermost `PauseEndHook` around a nested `majorGC(MajorReason::Explicit)`, then `OldGenSpace::finishSweepForRelease` (lazy sweep driven to Idle, `while (gc_phase_ != GCPhase::Idle)`, aborts if a cycle is active) and `shrinkToFloorForRelease` = `maybeShrinkCapacity(0, ShrinkPass::Forced)`). New `Allocator::collectMajorAndRelease` (after that pause, under `thread_mutex_` only: TLA-REGION `AL.releaseDiscard` = `page_work_->drainAll(decommitOn())` + counter reads; `malloc_trim` after the lock) and `Allocator::collectMinor` (two `thread_mutex_` snapshot sections around a plain `minorGC`). Both are fatal inside a pause (`pause_depth_ != 0`).

Re-audit (M1's part): the nested `majorGC` is the existing STW major (`J_Join` when a cycle is active:
`finishMarkCycleNow(Join)` then the STW mark, `J_STW`); the outer `PauseEndHook` only defers the sync
point to the end of the outer pause, and the sweep-to-Idle and the forced shrink run after the mark with
no cycle active (`finishSweepForRelease` aborts if one is). Nothing in M1's mark cycle (t0 snapshot,
slices, handoff, join) changes. **Verdict: no model change needed.**

## 2026-10-04 — remove-cellstore: F.externalRoots loses the CellStore scanner (test/tla/README.md "The canary")

Fired: grep `F.externalRoots` (M1), new hash prefix 631d334f9bcf.

plans/remove-cellstore.md deletes the `Eco.CellStore` kernel module (the compiler's union-find point
store is an immutable `Array` again), and with it the one line the grep lost:
`eco-kernel-cpp/src/eco-kernel/CellStore.cpp: ...addExternalRootScanner(`. No atomic step, lock, memory
order or scanner protocol changes; one external root scanner less registers at start-up. M1's
`cell[c]` / `CellSlots` abstraction (off-heap stores read and overwritten at any time, scanned through
`forEachMajorRoot` `kind == 2`) still describes every remaining scanner (MVar, Runtime, scheduler,
ports, Http, Time), so only comments change: the CellStore mentions in `SnapshotMark.tla` (the
`CellSlots` constant and the `cellw`/`cellr` actions), in MAPPING.md's `cell[c]` row, and in
`M5-tenuring/Tenuring.tla`'s `Roots` comment. **Verdict: no model change needed.**


## 2026-10-05 — wide objects Phase 1d: D-semantics walker split (test/tla/README.md "The canary")

Pins fired: none (unpinned shared walkers HeapChildWalk / NurseryChildWalk / OldGenSpace
scanChildren / NurserySpace scanObject). Voluntary entry (plans/wide-object-tail-kind-words.md §5).

Change (plans/wide-object-tail-kind-words-phase-1.md §1d): the Custom/Record arms of scanEntryP
scan all `hdr->size` slots (header-bitmap loop, then a tail loop treating slots past 24/32 as
boxed); the Closure arm reads kinds through `closureSlotKind` (UB-free for n_values >= 32). The
object is frozen (HEAP_SNAPSHOT_001); kinds are plain reads of the object, as before; no atomic,
lock, memory order or step is added or reordered. The tail loop is dead in production (verifier
caps; builder asserts). **Verdict: no model change needed.**

The mark pass (`OldGenSpace` scanChildren) and the compaction fix pass use the same accessors, so
they still visit exactly the same slots.

## 2026-10-05 — wide objects Phase 2: closure packed word n:11|max:11|rk:2|kinds:40 + tail kind words (test/tla/README.md "The canary")

Pins fired: census `runtime/src/allocator/RuntimeExports.cpp` (**7b4ec951a253**).

Census lines added: `std::mutex g_wide_boxed_layout_mutex` and its `std::lock_guard` in
`Elm::getAllBoxedLayout` (plans/wide-object-tail-kind-words-phase-2.md 2.3, B19): an interned cache
of all-boxed `EvalParamLayout`s for n > 64. It is a leaf lock around an `unordered_map` lookup and a
`new[]`; nothing inside it allocates on the Elm heap, reaches a safepoint, touches a GC-shared
location or takes another lock, and no collector thread calls it. None of M1's actions, variables or
footprint rows (MAPPING.md) involves it.

Also in this commit (voluntary, unpinned walkers): the Closure arms of `HeapChildWalk.hpp`,
`OldGenSpace` scanChildren (mark) and the compaction fix pass read kinds through `closureSlotKind`,
whose body now adds the extension-word branch (inline kinds for params 0..19; params 20.. in
K = extWords(max_values, 20) ext words, the LAST K words of the object; header.size = value slots +
K). Kinds and n_values are written only at allocation (HEAP_077, HEAP_SNAPSHOT_001); the walkers read
a frozen object and visit exactly the slots below n_values, as before. Object size is still a
function of the header word alone. No atomic, lock or memory order is added on a GC path.
**Verdict: no model change needed.**

## 2026-10-05 — wide-object-tail-kind-words Phase 3A (Custom/Record ext kind words) (test/tla/README.md "The canary")

No pin fired; voluntary entry (unpinned walkers HeapChildWalk / OldGenSpace scanChildren and the
compaction fix pass, plans/wide-object-tail-kind-words.md §5).

Change: Custom/Record objects may carry K = header.unboxed extension kind words after
values[size] (HEAP_019, HEAP_077). Object size is still a function of the header word alone
(getObjectSizeFromHeader adds hdr->unboxed, which shares the 32-bit word with tag). The tail loop of
the Custom/Record scan arms reads the slot kind through customSlotKind / recordSlotKind, whose bodies
now add the ext-word branch (header bitmap, then the ext words, bounded by header.unboxed); the
walker text itself has been unchanged since Phase 1d. Ext words and K are written only at
allocation, before the object is reachable by any GC (HEAP_031/034/SNAPSHOT_001): initHeaderForTag
composes the header in a local and writes it with one 8-byte store, and the YLOS header fix-up in
OldGenSpace::allocateYoungLarge (not a TLA region) is one relaxed whole-word load/edit/store
(loadHeaderRelaxed / storeHeaderRelaxed). No atomic, lock, memory order, claim or publish is added;
the header word is the same modelled location; children are read from a frozen object.
Validate builds add validateExtKinds (K, padding, inertness census) in the serial scan, the
validate pre-walk and OldGenSpace scanChildren: reads only, abort on failure.
`tla-trace` after the change: 150/150 rows as expected.

**Verdict: no model change needed.**

## 2026-10-06 — eco-kernel-cpp/src/eco renamed to src/eco-kernel (test/tla/README.md "The canary")

Pin `F.externalRoots` (grep) moved, new hash prefix `5a5733b39b1c`. The kernel C++ directory was
renamed so it no longer collides with `src/Eco` on case-insensitive filesystems. The grep still finds
the same two `addExternalRootScanner(` calls (MVar.cpp, Runtime.cpp) with identical text; only the
path prefix in the census lines changed. No code, atomic, lock, memory order or root-scanner
registration changed.

**Verdict: no model change needed.**

## 2026-10-05 — Windows link: the paced assist's expected-work product without __int128 (test/tla/README.md "The canary")

Pin fired: region `OGS.runCycleStepConcurrent` (**d618e7fcb354**).

Change: the paced assist's `expected = cycle_predicted_ * num / H` (P§3.5, GC_DET_001) was computed
in `unsigned __int128`, whose divide lowers to `__udivti3`, which the MSVC runtime lacks (`ecoc.exe`
failed to link on Windows). It is now `q * num + (r * num) / H` with `q, r = predicted / H,
predicted % H`: exact, because `num <= H` keeps `q * num <= predicted`, and `T` is a `uint32_t`, so
`r * num < H * H < 2^62`. Checked against the `__int128` form on 20,000,075 cases, the edges included
(predicted = 2^64 - 1, H = 2^31): no mismatch. Same value on every platform, so the decision stays
deterministic. No atomic step, lock, shared location or memory order changed. M1 maps the paced assist
to `P_Decide`, "a decision with no shared reads" (IM16); its inputs and its result are unchanged.

**Verdict: no model change needed.**

## 2026-10-06 — generic-call reason census counters in RuntimeExports.cpp (test/tla/README.md "The canary")

Census pin `runtime/src/allocator/RuntimeExports.cpp` moved, new hash prefix `2e8487fd3e9f`
(plans/staging-honesty-and-production-test-pipeline.md P0.4). Added `g_gencall_counts`, a private
16-entry `std::atomic<uint64_t>` array bumped with relaxed `fetch_add` by `eco_gencall_stats` (a
GC-leaf census hook emitted only by ECO_GENCALL_COUNTERS lowerings and active only under
ECO_DISPATCH_STATS), and read with relaxed loads by the exit-time dump. It is a statistics counter
like the existing `g_dispatch_*_total` counters: no heap object, header, mark bit, root, GC phase
or lock is read or written, and no ordering is relied on.

**Verdict: no model change needed.**

## 2026-10-07 — process exit code and main-thread record in RuntimeExports.cpp (test/tla/README.md "The canary")

Census pin `runtime/src/allocator/RuntimeExports.cpp` moved, new hash prefix `e6ce850a9a95`
(plans/eco-system-library.md Phase 2 steps 2.2 and 2.7). Added `g_eco_exit_code`, a process-wide
`std::atomic<int>` written with a relaxed store by `eco_set_exit_code` and read with a relaxed load by
`eco_get_exit_code` (the value `eco_entry`/`eco_embed`/`EcoRunner` return on a normal exit), and
`g_eco_main_thread_recorded`, a `std::atomic<bool>` published with a release store after the process
main thread's `pthread_t` is recorded (`eco_set_process_main_thread`) and read with an acquire load by
`eco_process_main_thread`. Neither is GC state: no heap object, header, mark bit, root, GC phase,
helper-pool slot or lock is read or written, and M1's actions (`P_*`, `M_*`) do not touch them. The
release/acquire pair only orders the plain `pthread_t` store for the reader.

**Verdict: no model change needed.**

## 2026-10-09 — plans/large-object-space.md: the large-object space, header-less bodies, O7 (test/tla/README.md "The canary")

Change (plans/large-object-space.md, HEAP_080/HEAP_081): every old-gen-direct large object (split String/Bytes bodies, YLOS, pinned pointer-free objects, the permanent fallback) now lives in LOS blocks: ordinary `alloc_buffer_size` blocks acquired like bag pages and materialized with `BlockInfo::los` (page index, mark arena, region bounds unchanged), whose free space a mutator-only `LargeObjectSpace` manages (1 KiB granules, a bitmap per block); larger objects keep is_large blocks. Every LOS object is tracked in `large_bodies_` (kind 0 body, 1 YLOS, 2 old: `promoteYoungLarge` and `promoteLargeHeader` re-kind to 2 instead of erasing); `losSweepAtMarkEnd` (inside `finalizeMetaAfterMark`) frees unmarked tracked LOS entries and sets LOS `live_bytes` to used granules; empty LOS blocks beyond `los_empty_keep` are released after the reclaim. LOS blocks are excluded from the flip, reclaim, shrink, evacuation and lazy sweep (`fully_swept` stays true). Bodies are header-less in raw blocks (`kLosRaw`): `greyObject` marks them without a push. O7: `takeFreeAt` releases a reused extent's tail.

Pins fired: regions `OGS.greyObject` (**beee5d40d9af**), `OGS.scanObject` (**4fb61e486f99**), `OGS.classifyBlocksAfterMark` (**71443a1141f0**), `OGS.sweepNurseryLargeBodies` (**5eae8e786621**), `OGS.freeLargeBodyCell` (**bf5198fc3e22**), `OGS.promoteYoungLarge` (**c9b5ac30eae3**); census `OldGenSpace.cpp` (**714b07d48107**); greps `H2` (**548900ba8616**), `H9` (**88d1d8251ae0**), `F.deferredFrees` (**3ebe21704a10**).

Re-audit against MAPPING. `greyObject`: after `testAndSetMark` a raw block's object returns without a push. A header-less body has no children (pointer-free), so its scan was a no-op: the marked set and every `SnapshotClosure`/IM1/IM2 fact are unchanged; it simply consumes no ticket (IM11's closure skips raw bodies, IM12 unchanged). `scanObject` gains only a validate abort. `classifyBlocksAfterMark`: an LOS block is skipped (its dead objects were freed earlier in the same handoff tail by `losSweepAtMarkEnd`, still with no cycle active: IM5's `!cycleActive()` assert in `freeLargeBodyCell` precedes the new LOS arm, and the release asserts are unchanged); the is_large arm no longer reads a raw block's header. `sweepNurseryLargeBodies`: a kind-2 entry is dropped without a free; deferral during a cycle is unchanged (`F.deferredFrees` adds only a validate reader). `promoteYoungLarge` still touches only the index entry and `Header.age` (it re-kinds instead of erasing; `youngLargeMeta` sees kind 1 only, as before after an erase). H2/H9: the LOS allocation calls `noteCycleAllocation` (IM4) and materializes its block exactly like a bag page; allocate-black is `attributeNewCell` (the census line: the same relaxed `atomic_ref` add on `live_bytes` as `initObjectHeaderWithSize`, same word, same order). **Verdict: no model change needed.**

Also fired in the same run, from an unrelated change (the 2026-10-09 tree sync, not plans/large-object-space.md): grep `F.vnodeRegistry` (**e3b0c44298fc**, the empty match: every line removed). The pinned footprint is the latent unregistered store `static std::vector<VNodePtr> vnodeRegistry` in `elm-kernel-cpp/src/virtual-dom/VirtualDom.cpp`, which the sync deleted (the virtual-dom kernels are now `HtmlWriter.cpp`, `VirtualDomExports.cpp`, `XssFilters.cpp`). Checked: none of them keeps a namespace-scope or static mutable container (grep of `elm-kernel-cpp/src/virtual-dom/*.cpp` for static/namespace-scope stores: none), so no off-heap store of heap values replaced it. A removed store cannot hide a root. **Verdict: no model change needed** (the grep now pins the absence).

## 2026-10-09 — plans/region-nursery-everywhere.md: mergeJob records in-place YLOS promotions for P1 detector O (test/tla/README.md "The canary")

Pin fired: region `NT.mergeJob` (**cce0534231b1**).

Change: census builds only (`ECO_HEAP_VALIDATE || P1_CENSUS_COMPILED`). Step (4) of the merge, which
promotes the tenured generation's reached YLOS objects in place, now collects them in a local vector.
After the loop it calls `p1::recordPromoted` with that vector, so detector O watches those objects
from their promotion, as it already watched the job's copies (step (2)) and the legacy minor's
in-place promotions. The region unit tests found the gap. It is the same mutator thread in the same
pause, and the same census lock as step (2)'s existing call, taken after step (4)'s child-slot
resolution and before the heal. No atomic step, GC lock, shared heap location or memory order
changed; in release builds the region compiles to the same code. **Verdict: no model change needed.**

## 2026-10-29 — evacuateJitPtr delegates to evacuate (cpp-review-bugs.md, "evacuateJitPtr promotion skips promoteLargeHeader")

Change: `NurserySpace::evacuateJitPtr`, the serial semi-space minor's JIT-root (raw-address) copier, kept its own
copy of `evacuate`, whose promotion branch skipped `OldGenSpace::promoteLargeHeader` and the colour reset. A large
String/Bytes header reached only from a JIT root was promoted with its body still nursery-owned, and the next minor
freed the body (reproduced: GcSafetyRepro unit test). The function now filters constants, null and out-of-heap
addresses, wraps the address in an `HPointer` and calls `evacuate`, as the parallel (`evacuateRawP`) and region
(`NurseryRegion.cpp` root loop) minors already did.

Pin fired: grep `H8` (**9be75da1f771**): the private copy's `oldgen.mayBeYoungLarge(obj)` line is gone; `evacuate`'s
own test, which the JIT-root path now reaches, is unchanged. Serial, mutator-only, inside the STW pause; no atomic
step, lock, shared location or memory order changed, and the MarkView/YLOS-at-t0 abstraction is unaffected.
**Verdict: no model change needed.**

## 2026-10-29 — comments-only re-commenting pass over runtime/src (test/tla/README.md "The canary")

Pins fired: file `runtime/src/allocator/ReservedArray.hpp` (**d191396a3ab5**); file `runtime/src/allocator/TlaTrace.hpp` (**e351c414173c**); census `runtime/src/allocator/RootSet.hpp` (**e3b0c44298fc**).

Change: comments and whitespace only, from the C++ re-commenting pass. The `RootSet.hpp` census is now empty (its hash is that of no lines): the one line it held was a comment that mentioned a mutex, and the file has no concurrency code. No atomic step, lock, shared location or memory order changed. Method: the snapshot `snapshots/pre-repro-fixes-2026-10-28.tgz` reproduces every one of these pins' recorded hashes, so it is the audited baseline. Each file was compared with it after stripping comments (`gcc -fpreprocessed -dD -E -P`) and collapsing whitespace: the code is identical. Grep pins that fired matched comment lines only. MAPPING.md cites the tree of 2026-09-28/29 by line number and names functions because lines drift; no function or variable named here was renamed. `tla-trace` was re-run after the change (see the entry's last line). **Verdict: no model change needed.**

`tla-trace` 2026-10-29, after the two standalone harness projects were given `ECO_CHAR_CASE_EXPANSION` (their builds had failed since the flag landed on 2026-10-28): 141 rows as expected. The 9 `M6:TraceGangs` baseline rows are rejected at the first gang event: the fork harness now also runs a tenure gang (`eco-tenure0`, region mode default since 2026-10-09), which `TraceGangs` does not model. That is independent of this change, which alters comments only; see M6's entry.

## 2026-10-30 — majorGC heap-trace dumps gated on heapTraceEnabled() (cpp-review-bugs.md "majorGC trace dumps are not gated by the runtime switch")

Pin fired: region `runtime/src/allocator/ThreadLocalHeap.cpp` `TLH.majorGC` (**1b502d5256e8**).

Change: the two `parent_->dumpHeapState("majorGC begin" / "majorGC end")` calls are now wrapped in `if (Allocator::heapTraceEnabled())`, as minorGC's and every other dump site are. `dumpHeapState` only reads counters and prints to stderr; with heap tracing compiled out (the default) `heapTraceEnabled()` is a constant false and the calls are dead. No atomic step, lock, shared location or memory order changed. **Verdict: no model change needed.**

## 2026-11-04 — WPZ (plans/kernel-lib-bug-fixes.md D21): external root scanners registered once per heap generation (test/tla/README.md "The canary")

Pin fired: grep `F.externalRoots` (M1). The code change alone gave new hash prefix `3907b4102a79`; with the
grep's globs widened (below) the recorded hash prefix is **4c5ed5ff4c9e**.

Change: `PortRuntime::ensureRuntimeHooks` now registers its "port-runtime" scanner once per heap generation
(`roots.addExternalRootScanner(`, `roots` = `getRootSetSlow()`), and on a test-only heap reset first zeroes every
port's `decoder` and `subs` word under `portsMutex_`. `Scheduler` (`syncHeapGeneration` / `resetForNewHeap`) and
`PlatformRuntime::syncHeapGeneration` likewise drop their old-heap words and re-register their scanners when they
first see a new generation; MVar, eco-kernel Runtime, Http and Time effect managers, the list scratch and
eco/system's `Registry` do the same. Re-audit against M1:
- No atomic step, GC lock, memory order or GC-shared heap location changed. `RootSet::addExternalRootScanner`
  is unchanged; registration still runs on the one mutator thread (HEAP_007, CR-012 option F) outside any pause,
  and every reader of the scanner vector (`forEachMajorRoot` at t0, the STW major, the minors' root phases) runs on
  that thread or its helpers inside a pause. No scanner body calls a sync function, so no registration can happen
  while the vector is being iterated (at a new generation the module's old scanner is already gone with the old
  root set, `RootSet::reset`).
- A scanner registered mid-cycle is a `cell[c]` that was `Nil` at t0 (`MC_Cell` is all `Nil`) and is written later
  by `cellw`; every module registers before it stores a word (ports: `setIncomingSubs` now calls
  `ensureRuntimeHooks` first; Runtime: `saveStateBody`). SATB needs nothing more: the stored value was reachable
  at t0 or allocated after it. Lazy and mid-cycle registration is not new (Time, Http, list scratch, Registry
  already did it).
- Zeroing a decoder or clearing a module table is a `cellw` of `Nil`. A heap reset itself (`Allocator::reset`)
  is outside M1, which models one heap generation.
- The scanner bodies' locks (`portsMutex_`, `resumeMutex_`, `g_timerMutex`, `g_trackedMutex`) are unchanged
  leaf locks; the reset paths take them without allocating.

Canary row fix (found on the way): `F.externalRoots` did not glob `system-kernel-cpp/src`, so eco/system's
`Registry::ensure` scanner (`Core/Registry.hpp`, changed by RESET-05) was never pinned. `footprint-greps.txt`
now adds `system-kernel-cpp/src/*/*/*.cpp` and `*.hpp`; the census gains that one line. Its scanner is the same
`cell` abstraction (per-generation, registered before any entry is stored).

**Verdict: no model change needed.** `tla-check` not re-run (no spec or config change); the change is not in a
traced path.

## 2026-11-08 — the deferred-bytes finish (plans/large-body-deferral-pacing.md, HEAP_084)

Pins fired: region `runtime/src/allocator/ThreadLocalHeap.cpp` `TLH.stepMarkCycle` (**0fdbb7e9cd70**), region
`TLH.completeMarkCycle` (**3e2395f85ec9**), region `runtime/src/allocator/OldGenSpace.cpp` `OGS.beginMarkCycle`
(**8d544627d1fe**), grep `F.deferredFrees` (**577b224fcc19**). (`OGS.reset`, also changed, is M6's: its AUDIT.md.)

Change: a running cycle now also finishes early when the dead young large bodies it has deferred to its handoff
reach max(`incremental_mark_deferred_finish` x `pacing_t0_.live_ref`, floor).
- `TLH.stepMarkCycle`: a second finish condition, `old_gen_.cycleDeferredFinishDue(deferredFinishFloor())`,
  directly after the pressure check and before `cycleStep`; when it holds, a stats counter and
  `finishMarkCycleNow(CycleFinish::Pressure)`, exactly the pressure finish's path.
- `TLH.completeMarkCycle`: reads `cycleDeferredBytes()` before the handoff for a stats maximum and the
  `[gc-profile] cycle handoff ... deferred=` field. Statistics only.
- `OGS.beginMarkCycle`: resets the accessor's two running-sum fields beside the existing `deferred_frees_.clear()`.
- `F.deferredFrees`: the new lines are `cycleDeferredBytes`'s loop, which sums `cell_size` over the entries pushed
  since its last call (`processDeferredFrees` and the t0 clear reset the sums), and `cycleDeferredFinishDue`'s call
  of it. Region `OGS.sweepNurseryLargeBodies` (the push, pinned to M1, M5, M8) is unchanged.

Re-audit against MAPPING.md:
- `P_Marking` already chooses `goto P_Pressure` nondeterministically at any `k`, before the step's reap or relaunch
  ("every real schedule is a model schedule", §2 abstractions). The new condition only adds real schedules that
  take that branch; the fixed schedule (handoff at t0 + T + 1) is unchanged for cycles where it does not hold.
  `P_Pressure` → `DrainAll` → `Handoff` is the code's `finishMarkCycleNow` → `drainCycleMark` → `completeMarkCycle`
  for both reasons.
- No atomic step, lock, memory order or shared location is added. `cycleDeferredFinishDue` reads
  `deferred_frees_` (pushed only by `sweepNurseryLargeBodies` in the minor's epilogue, after the parallel minor's
  join, on the mutator: M3 MAPPING, M5 `MN_Epilogue`), the `mutable` sum fields (mutator only), `pacing_t0_`
  (written at t0 in the pause) and the configuration. No helper progress (`bg_ep_`, `finishedApprox`) is read: it
  is a policy decision under IM16's `DecisionScope` (GC_DET_001). `deferred` in the model is unchanged: the same
  cells are deferred and the same handoff frees them, only sooner.
- Trace rule (§ trace events): the new finish emits `pressure` from `finishMarkCycleNow` before any reap in that
  minor, as the old one does, so `TraceCycle` maps it to `P_Marking`'s pressure branch. A new trace row,
  `cycle,deferred-b2` (`test/gc-heap-tsan/heap_driver.cpp` `deferredKnobs`: 16 dying 60 KiB Bytes per step at the
  default 512 MiB cap, so the pressure line is never reached and every `pressure` event is the new finish), gives
  398 of 400 cycles ending `why: "pressure"` (395 at `k` = 2, 2 at `k` = 3, 1 at `k` = 1): accepted (4427 events),
  and its `swap:pressure:1` negative control is rejected. `tla-check` (M1 quick tier, mutants included): 24/24 as
  expected; `tla-trace`: 152/152 as expected.

MAPPING.md: the `P_Marking` and `P_Pressure` rows name `cycleDeferredFinishDue` and the current lines; the
abstractions row "pacing (assist, pressure)" names the new finish. **Verdict: no model change needed.**

## 2026-11-20 — tag-preserving write-back (F1.1, HEAP_086)

Pins fired: region `NR.minorGCRegion` (**63ba92283901**); region `NT.mergeJob` (**76a020e69d9e**).

Change (plans/constructor-representation-followups.md F1.1, HEAP_086 — the runtime tolerates tagged-union
heap words, `addr | (idx << 43)`): every place a collector writes a slot word back after forwarding or
copying its object — `slot = Allocator::toPointerRaw(addr)` — now writes `slot = retarget(slot, addr)`
(`Heap.hpp`), the new address with bits 43-52 of the word it replaces. The tenure engine's `Env::word(obj)`
became `word(old, obj)` with the same meaning (`*s = env_.word(*s, tenure(t))`), so `TenureWork.hpp`'s
contract comment and three call sites changed; the GenMC drivers' `CollectorEnv` never instantiates `word`.
The JIT-root loops (`NR.minorGCRegion`, the serial `evacuateJitPtr`, `evacuateRawP`) decode the word with
`hpToAddr` before their heap-range test and write back `hpBits` of the evacuated `HPointer` instead of
round-tripping through `fromPointerRaw`; for every untagged word (all words today: nothing produces a tagged
one before F1.4) the values computed and stored are bit-identical to before.

Each store is the same single 64-bit store to the same slot by the same thread as before; the extra input is
the slot's own previous value, which that thread had already read (to find the object) and which no other
thread writes (M3 A2: "slots are whole words, owner-only"; the heal slots are written only by the merge's
heal, serially or one contiguous range per gang member). No atomic step, lock, shared location or memory
order is added, removed or reordered, and no footprint row changes meaning. The bits the store keeps are
outside every model's abstraction of a slot (a reference to an object). **Verdict: no model change needed.**
Covered by `test/allocator/TaggedWordGcTest.cpp` (serial, parallel and region minors, tenuring, a major, CAF
promotion), which failed before the change and passes after.


## 2026-11-24 — String hash slots (HEAP_088, plans/hash-reuse-explicit-vs-cached.md Part B)

Pins fired: region `NR.minorGCRegion` (**41a2e6dcdb60**).

Change: the region minor's validate-only eden pre-walk (`#if ECO_HEAP_VALIDATE`) also calls `checkStringHashSlot` on each young object: reads only, in the exclusive pause. Full argument in test/tla/M5-tenuring/AUDIT.md (same date): the hash slot is a non-pointer
word outside this model's state; no atomic step, lock, shared location of a modelled protocol or memory order
is added, removed or reordered. **Verdict: no model change needed.**


## 2026-11-25 — Eco.Runtime removed (plans/compiler-io-on-eco-system.md P7)

Pins fired: grep `F.externalRoots` (**c19c6595ad18**, was **4c5ed5ff4c9e**).

Change: eco/kernel's `Eco.Runtime` module was deleted with the rest of the compiler's eco/kernel IO
(the compiler's IO is eco/system's now). Its `Runtime.cpp` held one `addExternalRootScanner` call:
the scanner for the REPL state that `Eco.Runtime.saveState` kept off the heap. That scanner and the
state it rooted are gone; no other registration changed. The aggregate hook
`Eco_Kernel_register_all_gc_roots` moved unchanged from `RuntimeExports.cpp` to `MVarExports.cpp` and
now registers the MVar scanner and elm-kernel-cpp's Order scanner only.

In the model an external root scanner is one `cell[c]` (MAPPING.md, `CellSlots`): an off-heap store
read at t0. One fewer store means one fewer cell instance; the remaining scanners are registered, read
and overwritten exactly as before. No atomic step, lock, shared location of a modelled protocol or memory
order is added, removed or reordered. **Verdict: no model change needed.**


## 2026-12-04 — String rope flatten cache and leaf stack (plans/eco-span-04-string.md, its rope follow-up)

Pins fired: grep `F.externalRoots` (**2ac0d92f71c3**).

Change: `runtime/src/allocator/RuntimeExports.cpp` registers two more external root scanners, both per
thread and once per heap generation (the WPZ pattern of 2026-11-04): `eco_string_flat`'s one-entry cache
(the last rope flattened and its flat copy, two HPointer words), and the String templates' leaf stack (a
vector of HPointer words, the leaves of the ropes being walked, pushed and popped by the owning mutator
thread). Each scanner evacuates its words through the `RootSet::EvacuateFn` it is given, as the MVar and
scratch-stack scanners do.

In the model an external root scanner is one `cell[c]` (MAPPING.md, `CellSlots`): an off-heap store,
overwritable at any time by the mutator and read at t0. Two more stores are two more cell instances; they
are registered, read and overwritten as the existing ones are. No atomic step, lock, shared location of a
modelled protocol or memory order is added, removed or reordered. **Verdict: no model change needed.**

## 2026-12-07: snapshot space (plans/native-port-values.md step 1) — new census pins SnapshotSpace.cpp `cf36fbc92f03`, SnapshotSpace.hpp `00af54a14ecd`

Change: new `runtime/src/allocator/SnapshotSpace.{hpp,cpp}` (HEAP_095), a reservation below
`HPOINTER_ADDRESS_LIMIT` and outside the heap range holding heap-layout copies of values that hosts keep
(snapshots). Its mutex guards only its own run allocator; its atomics are chunk and snapshot reference counts
and test counters. Like permanent space it is outside the heap range, so `isInHeap` is false for every
snapshot address: the marker's `greyHPointer` and every minor collector skip them, and nothing in the heap
points into snapshot space (materialize copies, and validate builds check its output).

In the model snapshot space is outside `Obj` exactly as permanent space is: no marked set, no grey work, no
store the mutator makes into a modelled object. No atomic step, lock, shared location of a modelled protocol or
memory order is added, removed or reordered. **Verdict: no model change needed.**

## 2026-12-07: the type graph pointer becomes atomic (plans/native-port-values.md step 2) — new census pin TypeGraph.cpp `15538d06159c`

Change: `tg::g_graph` (the registered type graph) is now `std::atomic<const EcoTypeGraph*>` with acquire loads
and a release store, plus a `g_graphGeneration` counter bumped by `setGraph`, because host threads now read the
graph while the eco thread may register it. Neither is collector state: the graph is static program data, and no
collector reads it. **Verdict: no model change needed.**

## 2026-12-08: native port values step 8 (collections inside host callbacks, the direct builder)

Change: `ThreadLocalHeap` gains two plain, eco-thread-only fields, `host_boundary_` (the transition frame's captured
context, HEAP_096) and `allowed_depth_`, and `collectStackRootsFromStackMap` now captures its own context in its
live frame with `captureHere` and, while a boundary is set, starts the walk there. A direct-builder call lifts the
no-collection depth for its own duration (`AllowCollectScope`); collections it triggers are ordinary minor and major
pauses from the eco thread. The direct builders' stacks (`dyn::ScannedStack`, DirectStore.cpp) are reported through
the port runtime's external root scanner, which the pause runs as it runs every external scanner, at t0 for a
cycle; a value a builder holds was reachable at t0 or allocated since (black under the snapshot), as for any root.
None of this is inside a TLA region, adds or reorders an atomic step, a lock or a shared heap location, and the
census is unchanged (DirectStore.cpp keeps its test hook a plain eco-thread int). The root set a pause sees is the
same kind of set the models abstract (stack-map slots, ranges, external words); only the frames the stack walk
starts from change. **Verdict: no model change needed.** Canary green.

## 2026-12-08: native port values step 9 (external bodies, HEAP_097) — census SnapshotSpace.cpp `7c1655d91e69`; new census pins ExternalBody.cpp `81894732fcab`, ExternalBody.hpp `6b573f21bc92`

Change: a large String or Bytes may now have an *external* body: its header carries `kLargeExternalFlag` (a
`header.refcount` bit) and its `body` word addresses an `ExternalBodyEntry { data, buffer }` in a header-less,
raw large-object cell, registered in the large-object index as a body is (kind 0, nursery-owned, re-kinded to 2 at
promotion). The collector cannot tell the entry from a body and never reads it: `greyObject`'s raw arm marks it
without a push, the minor colour, `promoteLargeHeader`, `losSweepAtMarkEnd` and the deferred frees treat it as a
body. The one difference is in `OldGenSpace::freeLosCell` (no TLA region), which, when the cell is in the plain
eco-thread map `external_.cells`, drops the entry's reference on its `ext::Buffer`; the last reference queues the
host's release, which the event loop runs outside every pause.

New census pins: ExternalBody.cpp/.hpp hold the buffers' atomic refcount (relaxed add, acq_rel subtract; the
last subtract frees) and the release queue (a mutex-guarded vector with an atomic count read lock-free by the
scheduler's readiness check). SnapshotSpace.cpp gains `chunk->refs.fetch_add(1, relaxed)` in `materialize`: a
snapshot chunk holding a large body of its own is handed to the heap as an external body's buffer, which takes a
reference on the chunk. Neither is collector state: no marker, sweeper, helper or gang reads a buffer, a queue
or a snapshot chunk, and the drop in `freeLosCell` runs where the cell is freed, on the eco thread inside a
pause or at the handoff (deferred frees), as before. In the model an external entry is a raw body: an object
with no children, marked by the no-push arm, freed by the free path. No atomic step, lock, shared location of a
modelled protocol or memory order of the collector is added, removed or reordered. **Verdict: no model change
needed.** (plans/native-port-values.md step 9 had planned the entries in a reservation of their own with an
entry mark bitmap set in `greyHPointer`, which would have changed this model; the LOS-cell layout was chosen so
that it does not.)

## 2026-12-11: the stack map index is built once, lazily (plans/lazy-stackmap-index.md) — new census pin StackMap.cpp `25208234e641`

Change: `StackMap` (runtime/src/allocator/StackMap.cpp) no longer decodes the `__LLVM_StackMaps` section at
startup. A parse only records where the section is; the first `StackMap::lookup` builds an index from return
address to record, under a `std::once_flag`, then stores an atomic `ready` flag with release, which every later
lookup reads with acquire. The census lines are that flag, its two memory orders and `<mutex>`. The index is not
collector state: it is built from the read-only section inside the mutator's own pause (the first
`collectStackRootsFromStackMap`, before any root is read), is never written again until the next parse (which must
not race with any lookup, HEAP_098), and no marker, sweeper, helper or gang reads it. The walk reads the same
stack slots, in the same t0 pause, as before (`root[r]`, `RootSlots`). No atomic step, lock, shared location of a
modelled protocol or memory order of the collector is added, removed or reordered. **Verdict: no model change
needed.**

## 2026-12-14: the type graph accessors become inline (plans/native-perf-gaps-from-jvm-study.md P9.2) — census TypeGraph.cpp `014bd8331f1a`; new census pin TypeGraph.hpp `bfd6a8f4d353`

Change: `tg::graph()`, `string`, `ctorAt`, `ctorName`, `fieldType`, `ctorFieldType`, `meta`, `builtinOf` (its
metadata path), `isOpaque` and `isFunctionBearing` move from TypeGraph.cpp into TypeGraph.hpp as inline functions,
so a kernel walking typed values (Json.Auto, Dynamic) calls none of them. `g_graph` moves from TypeGraph.cpp's
anonymous namespace to `tg::detail` (declared `extern` in the header) so the inline `graph()` can read it. The
census lines that left TypeGraph.cpp are those functions' `g_graph.load(std::memory_order_acquire)`; the header's
are the one acquire load in `graph()`, which the others now call. The same atomic, the same acquire loads at the
same points of the same readers; `setGraph`'s release store and `g_graphGeneration` are unchanged. The graph is
still static program data that no collector reads. **Verdict: no model change needed.**

## 2026-12-16: kernel folders renamed (plans/jvm-source-layout-and-build.md step 1) — grep F.externalRoots `aa2c1da831f4`

Change: `elm-kernel-cpp/`, `eco-kernel-cpp/` and `system-kernel-cpp/` are now `elm-kernel/`, `eco-kernel/` and
`system-kernel/`. The census lines of F.externalRoots are the same source lines in the same files; only the path prefix of
each line, and the folder names in footprint-greps.txt, changed. No source line, atomic step, lock, shared location
of a modelled protocol or memory order changes. **Verdict: no model change needed.**

## 2026-12-16: the stack map holds several sections (plans/eco-run-jit-04-multi-section-stackmap.md) — census StackMap.cpp `7ef2ab3eeb70`

Change: `StackMap` (runtime/src/allocator/StackMap.cpp) holds a set of sections. Each change
(addSection, removeSection(s), parse) is made under a new writer lock and publishes an
immutable snapshot through an atomic pointer; a snapshot of added sections is two immutable
levels, built by the writer before the publishing store. A stack walk pins the snapshot it
uses: an `entering` counter covers the three instructions from loading the pointer to
incrementing the snapshot's pin count; a writer waits for `entering` to be 0 after each
publish, and frees a retired snapshot only when its pins are 0. A parsed section's index is
still built once, under call_once and a release-stored ready flag; an added section is
indexed by the adding thread before it is published. None of this is collector state: the
walk reads the same stack slots, in the same pauses, before any root is read (`root[r]`,
`RootSlots`); no marker, sweeper, helper or gang reads the map; the new lock is a leaf no
pause takes, and it is not a GCFork layer (HEAP_100). No atomic step, lock, shared location
of a modelled protocol or memory order of the collector is added, removed or reordered.
**Verdict: no model change needed.**

## 2026-12-16: the guest argv override (plans/eco-run-jit-02-program-start.md, audited with sub-plan 04) — census RuntimeExports.cpp `c824a06ac459`

Change: sub-plan 02 added `eco_set_guest_argv` and `eco::guestArgv` to RuntimeExports.cpp: a
`std::mutex g_guest_argv_mu` guarding a copy of the guest's arguments, set by a JIT host before
the program's thread starts and read by the System kernel on the mutator. The census lines are
that mutex and its two `lock_guard`s. The lock is a leaf that guards no heap object and is never
taken by a collection, a marker, a sweeper, a helper or a gang; the copy is plain `std::string`
data. (02 landed without this entry; the canary reported the pin when 04 ran it.) No atomic
step, lock, shared location of a modelled protocol or memory order of the collector is added,
removed or reordered. **Verdict: no model change needed.**

## 2026-12-16: stack map review fixes (plans/eco-run-jit-04-multi-section-stackmap.md, "Review fixes") — census StackMap.cpp `1b4b8657f024`

Change: three census lines of `StackMap` (runtime/src/allocator/StackMap.cpp). (1) `removeSections`
no longer holds the writer lock while it waits for the lookups that can still see a removed
section: it publishes under the lock as before, then polls the retired snapshots' pin counts
under a fresh `lock_guard` per poll and yields between polls (the new `lock_guard` line). The
wait's condition, the pin loads (acquire) and the reclaim are unchanged; a pinned snapshot is
never freed, so it stays in the retired list for the poll to see, and no later snapshot names a
removed id (ids are never reused). It removes a deadlock between a removal and a thread that
holds the awaited lookup and then adds a section. (2) `State::current` and `State::writer` are
`alignas(64)`: `current` and `entering` now share a cache line apart from the writer's lock and
bookkeeping. A layout change only; no access, order or memory order changes. (3) Not a census
line: a lookup records its taking thread (the address of the thread-local count) and aborts when
destroyed on another thread; a moved-from lookup's span is emptied. The stack map is still no
collector state: the walk reads the same stack slots in the same pauses, no marker, sweeper,
helper or gang reads the map, and the writer lock stays a leaf no pause takes and not a GCFork
layer (HEAP_100). No atomic step, lock, shared location of a modelled protocol or memory order of
the collector is added, removed or reordered. **Verdict: no model change needed.**

## 2026-12-16: the before-exit hook (plans/eco-run-jit-06-speculative-lowering.md, step 1) — census RuntimeExports.cpp `b36f425d9b8b`

Change: sub-plan 06 added `eco_set_before_exit_hook` and `eco_run_before_exit_hook` to
RuntimeExports.cpp: an `std::atomic` function pointer (release store by the JIT engine when it
starts and clears it, acquire load by the runner) and an `std::atomic<bool>` exchanged once
(acq_rel) so the hook runs at most once per process. `eco_terminate_process` and `System.exit`
call the runner first, on the mutator, before any flush or `std::exit`; the lazy JIT's hook
stops its speculative compile threads (`finishForExit`), which never touch the heap, a collector
structure or a lock a collection takes (HEAP_102, HEAP_103). The two atomics guard no heap object
and are never read by a collection, a marker, a sweeper, a helper or a gang; an AOT executable
never sets the hook. No atomic step, lock, shared location of a modelled protocol or memory order
of the collector is added, removed or reordered. **Verdict: no model change needed.**

## 2026-12-17: the before-exit hook waits for a concurrent run (06 review S9, carried out by plans/eco-run-jit-07-host-binary.md) — census RuntimeExports.cpp `e8081f50a107`

Change: `eco_run_before_exit_hook`'s once-flag (`std::atomic<bool>` exchanged acq_rel) becomes a three-state
`std::atomic<int>` (0 not started, 1 running, 2 done): the first caller moves it 0 to 1 with an acq_rel CAS, runs the
hook and stores 2 (release) with `notify_all`; a concurrent caller waits (`wait(1)`, acquire loads) until it is 2, so
its `std::exit` cannot overtake the hook that stops the JIT's speculative compile threads. A thread-local flag lets a
nested call from the hook return at once. The atomic still guards no heap object and is never read by a collection,
a marker, a sweeper, a helper or a gang; it runs on exiting threads only, before any flush or `std::exit`. No atomic
step, lock, shared location of a modelled protocol or memory order of the collector is added, removed or reordered.
**Verdict: no model change needed.**

## 2026-12-21: type-descriptor registry and graph dump (typeinfo design §2.10 step 5) — census TypeGraph.cpp `e53e1dcc4bff`

Change: the descriptor registry behind `eco_register_type_descs` moves from namespace-scope statics to function-local
ones (`descMutex()` returns a function-local `std::mutex`; the graph map is a leaked function-local `new std::map`), so
registration from a static initializer or an embedder's load is safe from static-init order. The reuse check also
requires each root's `runtime_id` to be set. `dumpGraphIfRequested` adds a function-local
`std::atomic<const EcoTypeGraph*>` exchanged once per graph so `ECO_DUMP_TYPE_GRAPH` writes each graph once. The mutex
is a leaf taken only by the registering thread at program or embed start, never by a collection, a marker, a sweeper,
a helper or a gang, and is not a GCFork layer; the dump atomic guards no heap object. Publication of the graph still
goes through the existing `g_graph` release store. No atomic step, lock, shared location of a modelled protocol or
memory order of the collector is added, removed or reordered. **Verdict: no model change needed.**

## 2026-12-30: the object stack's root scanner — grep F.externalRoots `7ad877e17807`

Change: ObjectStack.cpp registers one more external root scanner, `object-stack`, from `eco_object_stack_init` on the
mutator, at the start of the `main` of a program built with the stack memory pass (HEAP_111). It reports the child slots
of the objects on the object stack, which is storage outside the heap that only the mutator writes. That is M1's
`CellSlots`: overwritable at any time and read at t0. Checked: every caller of the scanners (`forEachMajorRoot` for the t0
snapshot, the stop-the-world major and the reachability check; phase 1d of the serial, parallel and region minors) runs in
a pause. `forEachMajorRoot` holds `ObjectStack::ScanAll`, so the t0 read leaves out no slot, which is what the mutant
`skip_external` would break. A minor may skip a chunk of objects that has not changed and referred to nothing young when it
was scanned last; whether a reference is young is asked after the slot was reported, and one that is not yet updated
counts as young. The markers never read the area, as its addresses are not in the heap. The writes in place of
HEAP_110 are to objects that have survived no collection, so they are not t0-old and P1 holds. No atomic step, lock,
shared location or memory order is added, removed or reordered. **Verdict: no model change needed.**
