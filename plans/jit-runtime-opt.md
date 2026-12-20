---
status: not-started
updated: 2026-12-20
---

# JIT run-time optimisation (series index)

This file is the **index** of the series `plans/jit-runtime-opt-NN-<slug>.md`. Its purpose: make
`eco-run`'s JIT faster at start-up and in steady state by using feedback from the running program
and from earlier runs. It builds on the `eco run` tiering series (`plans/eco-run-tiering.md`, "the
tiering index"), which provides the engine this series uses: tier-0 (`-O0`) code, tier-1 (`-O2`)
re-lowering of hot units, the entry counters, and the tier-1 object cache.

**Origin.** The literature review `design_docs/jit-literature-review.md` (2026-12-20) and three user
rulings, all recorded in the tiering index Part 9 under their numbers there:

- **U15** (2026-12-20, confirmed the same day): run profiles kept between runs are in scope. The user:
  "Confirm U15, profiles between runs are in scope". The tiering index's non-goal now reads
  "profile-guided code from an earlier run". A profile may choose when and in which order units are
  looked up, lowered, linked and tiered. It never chooses what an object contains.
- **U16** (2026-12-20): lambda-set dispatch is in scope of plan 01 ("include lambda-set dispatch in
  plan 13", 13 being plan 01's number then), together with branch hints and guarded inlining. The
  JVM backend is out of scope. Every default switch-on needs its own later ruling.
- **U17** (2026-12-20): the new series. The user: "Lets actually change these from being 13 and 14 of
  the eco run tiering series, and instead start a new plan series in plans/ for JIT runtime
  optimization, of which these will be plans 01 and 02."

---

## Relationship to the tiering series

This series inherits the tiering index's contract and does not repeat it:

- **Rules for every sub-plan:** the tiering index Part 2, "Rules for every sub-plan", applies to every
  plan here: front matter, requirements only on later steps, the read list, verified current state,
  tests first, six-field invariant rows, no test hooks in shipped code, and commits only on request.
- **The contract:** the tiering index Part 3 applies. That covers names and constants (3.1), the
  tier state machine (3.2), threads and queues (3.3), failures (3.4), the unit log (3.5), cache key
  fields (3.6), invariant rows (3.7) and what is test-build only (3.8). Where a plan here and that
  contract disagree, the contract wins until the plan's "Contract changes" are applied. **A change to
  the contract is made in the tiering index, in the same change that lands the plan part that needs
  it.** This index lists the series' plans, their order and their open decisions. It does not fork the
  contract.
- **Measurement:** the tiering index Part 5 ("Measurement rules") applies, except where a plan or a
  user ruling says otherwise. The user's standing rule overrides Part 5's interleaved A/B pairs:
  **measure once against a recorded baseline, with no alternating A/B reruns.** Noise rule R-H is
  applied with the spread already recorded for that workload on that machine. **Every result names
  the machine** (CPU model, CPU count, RAM, container or host), and results from different machines
  are never compared.
- **Paths:** scratch files go under `/tmp/ecorun/jit-opt/<NN>/`. Durable small results go under
  `benchmarks/jit-runtime-opt-<NN>/`. Nothing goes under `local-dev/`.
- **Cadence:** U7's measurement trim and U14's testing cadence apply as tiering plan 12 states them.
  Plan 02's Open decision 3 asks the user to confirm this for plan 02. The full gate and bootstrap run
  only on the user's go.

---

## The series

| NN | file | scope | depends on | kind | done means |
|---|---|---|---|---|---|
| 01 | `jit-runtime-opt-01-branch-hints-and-guarded-inlining.md` | One tier-0 profile, two consumers, one static source. **P0** measures first, against go/no-go bars written in the plan: the branch skew of `case`, the dynamic share of generic calls after LSS, set sizes, target monomorphism, counter cost and descriptor uniqueness. **P1, static lambda-set dispatch:** the compiler writes `_dispatch` (the emitted targets of a complete lambda set of 2..4 members) on generic `eco.papExtend`s. Closure lowering emits an `__eco_sat_arms` marker. After the fast edge's checks and before the `sat[N]` load, `expandSatMarkers` adds one descriptor compare per arm and a direct call of that descriptor's `sat[N]` entry, which the pre-RS4GC prepass can inline. P1 changes AOT output only behind its setting. **P2, the profile:** per member, the ordinals of the conditional terminators and fast-edge sites in translated IR, with a CFG hash. Plain increments after RS4GC go into a per-unit block `__eco_prof.<head>` of a profile arena in the slab. The layout is in the facts section `profile`. The keyed request fields are `profiling` (tier 0) and `feedback` (tier 1, the digest of a quantised canonical text). **P3, branch hints:** quantised `branch_weights` on the tier-1 unit's translated terminators, on a hash match only, above a minimum sample count, never zero. **P4, guarded inlining:** tier-0 target feedback (a V8-style 4-entry table per site) gives tier-1 arms in observed order (an `eco-sat-arms` call-site attribute, no added instruction). It adds targets outside the static set, imports their bodies as `available_externally` copies and inlines them per arm (`inlineArmCalls`). No miss counters, no re-tier. Profiling runs only at base level 0. Switches: the compiler setting and `ECO_SAT_ARMS`; on test hosts `ECO_RUN_TIER_TEST_PROFILE`; the product switch `ECO_RUN_TIER_PROFILE` only at a part's switch-on. Defaults change only on user rulings (scope: U16). Each part has bars, a keep/drop rule and a removal list. | tiering 10, 11 (and 6.5, 07); P0-P1 after tiering 11; P2-P4 after tiering 12; not 02 | product (switches) + measurement | P0's record exists. Each built part's tests and legs are green. With every switch off, the tier-0, AOT and compiler MLIR hashes are unchanged. With each part on, outputs are identical, including under the walk check and the tiny nursery. Each part has a decision record against its bars. CGEN_112 and CGEN_113 are added; CGEN_106, 107, 108, 109, 110 and JITC_001 are amended. |
| 02 | `jit-runtime-opt-02-cached-profiles.md` | Run profiles kept between runs (U15, confirmed). A per-program file in the cache directory (`v1/last/<profile id>.prof`) holds records keyed by each unit's tier-0 entry key, so an edited unit has no record. Records are merged over the last 8 runs per engine key. The cache's writer writes the file from monitor snapshots, never at exit, and the engine joins it asynchronously after `main`. Each technique is measured and kept or removed on its own. **LB:** predicted units queue at a sixteenth of the detector's threshold, and the tier facts are built from the join (fix B, in profiled runs only, pending the decision-record 7.4 ruling). **SD:** speculation is seeded from the last-run record in first-link order (eco-run-jit 13 Design 10.3 (a)). **PT** (optional): a confident unit's tier-1 object is prepared ahead and published by `publishHot` inside its first demand pause, right after tier 0. The profile never supplies a key, an object or a fact. With plan 01's profiling on, LB and PT are off. Development runs on Hello and Bench jit-core warm; the self-compile runs only in the evaluation round; one run per arm against a recorded baseline. Also fixes `lastRunHeads` reading this run's record (six cache tests rewritten). Switch: `ECO_RUN_KEEP_PROFILE=off\|record\|on`, default `off` until its bars. Names apart from plan 01's: `ECO_RUN_TIER_TEST_RUNPROF*`, `JitRunProfTest.cpp`, `runprof.csv`, `tier-runprof`. | tiering 12 (lands first; files), 07, 11; not 01 | product | Every bar is evaluated, with the machine named in each row. Kept techniques' tests and the `tier-runprof` leg are green. Every object produced in both runs is byte-identical with the profile off and on. JITC_007 is added; HEAP_106, JITC_001, JITC_003, CGEN_108 and SYS_009 are amended (HEAP_105 too if PT is kept). |

### Dependency and merge order

`tiering ... -> 10 -> 11 -> 12`, then the plans of this series:

- **Plan 01:** P0 and P1 may run after tiering step 11, in parallel with tiering step 12. P1 touches
  the compiler, `EcoToLLVMClosures.cpp`, `expandSatMarkers` and the split's import rule, none of
  which step 12 edits. This is UNVERIFIED for step 12's S1 data-unit slicing, which reads globals, so
  the implementer re-checks. P2-P4 run after tiering step 12 lands, because both edit
  `EcoLazyEngine.cpp`.
- **Plan 02:** after tiering step 12 lands. Both edit `EcoLazyEngine.cpp`, `EcoRunCache.{h,cpp}` and
  the driver. If step 12 is dropped, plan 02 is built on the tree as step 11 left it, without PT's
  manifest form.
- **01 and 02 may land in either order, and neither requires the other.** Plan 02 may later carry plan
  01's data (the canonical profile text, the `feedback` key line) in its file format. Plan 02 Design 13
  gives the rule for when both are on: LB and PT are off while plan 01's profiling form is not
  `None`. Whichever plan lands second re-reads the files the first changed.

### Reserved invariant ids

These ids are also listed in the tiering index 3.7, which remains the single list of reserved ids
for both series.

| id | row name | content (short) | owner |
|---|---|---|---|
| CGEN_112 | `JitUnitProfile` | the tier-0 profile: branch and call-site points, CFG hash, the keyed `profiling` / `feedback` request fields, tier-1 branch weights | 01 |
| CGEN_113 | `GuardedDirectCalls` | guarded direct calls at generic closure sites, from the static lambda set (`_dispatch`) or from tier-0 target feedback | 01 |
| JITC_007 | `JitRunProfile` | the run profile kept between runs, which never supplies a key, an object or a fact | 02 |

### Hand-off (what each plan's implementer reads, besides the plan)

| NN | read |
|---|---|
| 01 | the tiering index (Parts 2, 3, 5, 9); tiering plans 02, 06, 06x5, 07, 8.5, 10, 11, 12 and the decision record; `design_docs/jit-literature-review.md` 2.2, 2.3, 4, 5; `design_docs/theory/closures-and-calls.md`; `design_docs/theory/compiler/lambda-set-specialization.md`; the invariant rows listed in the plan's "Implementation steps" |
| 02 | the run profile file, merge and votes; the reader, the record-at-open fix and six test rewrites; snapshots and the asynchronous join on the monitor; LB with early facts; SD; optional PT. Code: `EcoRunCache.{h,cpp}` (record, prefetch, writer, cleanup, evictToCap), `EcoUnitCache.h`, `EcoLazyEngine.{h,cpp}` (cacheLookup, publishHeldWith, linkAndPublish, publishHot, lowerHot, publishHotUnit, markMainStarted, finishForExit), `EcoUnitScheduler.{h,cpp}` (takeSpeculative, seeds, requestTierUp, queueTierLocked, takeTier, tierTurn, wantTierPrepare, waitTierIdle, runTierSync), `EcoUnitCounters.{h,cpp}`, `EcoHotSampler.h` (afterPoll), `EcoRunDriver.cpp`, `EcoTierTesting.h`, `EcoRunCacheEnv.def`, `test/jit/EcoRunCacheTest.cpp`. Plans: tiering 07 and 12, eco-run-jit 13, this series' 01. Also `design_docs/jit-literature-review.md` 2.1, 3.3, 3.4 and the rows JITC_001-003, HEAP_105, HEAP_106, CGEN_108, SYS_009 |

**Risks** are in each plan's own Risks section. Plan 02 has three risks that last across runs: a
profile that confirms itself, a profile that contradicts the run, and a burst in LB's queue.

---

## Open decisions for the user

U15 is **decided** (confirmed 2026-12-20). The other decisions are listed here with the plan item
that holds the full text and when each must be answered.

| plan, item | decision | needed before |
|---|---|---|
| 01, OQ4 | the go/no-go bars of Acceptance: confirm or change | **P0** |
| 01, OQ5 | AOT output change for P1 only, behind its setting, only when S1-S3 pass and on a switch-on ruling | **P0** |
| 01, OQ1 | order P0, P1, P2, P3, P4; P1 before or beside tiering step 12, P2-P4 after it (a recommendation) | P1 |
| 01, OQ2 | `_dispatch` for ⊤-with-members and lower-bound sets too (L7)? | after P0.3 reports their share |
| 01, OQ3 | `ECO_RUN_TIER_PROFILE` run-only, or keyed like `ECO_RUN_TIER_SWAP` | a switch-on (P3.5 / P4.6) |
| 01, OQ6 | a passing record is presented to the user, not acted on | any switch-on (P1.6, P3.5, P4.6) |
| 01, OQ7 | go for the compiler self-build needed by P1's JIT self-compile row, or judge P1's JIT bar on Bench only | P1.5 |
| 02, OD3 | development benchmarks and cadence; do U11 and U14 apply to plan 02? | **02.0** |
| 02, OD4 | build PT at all (only after LB is kept and leaves a visible gap)? | **02.0** (and 02.6) |
| 02, OD10 | early tier facts: fix B in profiled runs only, the decision record's 7.4 ruling, or none | **02.0** |
| 02, OD2 | the default when bar 6 does not set it: `off`, `record`, or removal | after 02.7 |
| 02, OD5-OD9 | exit flush, record key, constants, seeding source, racing writers (recommendations given) | no deadline stated; the recommendations stand unless changed |
| 02, OD11 | plan 01 together with LB/PT: keep Design 13's rule, or later key both | when both plans' techniques are kept |

---

## Candidate future plans (not planned)

These come from the literature review's ranked list. None of them is planned yet, and each would
need its own plan and a user ruling.

- The whole-program pipeline cache (review S1, S6) is **tiering step 12**, not a plan of this series.
- Cut the per-unit fixed cost of LLVM: reuse TargetMachine and pass pipelines per thread, turn the
  verifier off, count FastISel fallbacks, merge tiny units (review S4).
- Partial escape analysis or allocation sinking after plan 01's inlining, in eco-dialect MLIR before
  RS4GC (review R4).
- Keep the allocation pointer in a register, or hoist the TLS base once per function, in JIT code
  (review R5; overlaps `plans/eco-run-jit-12-tls-fast-paths.md`).
- Profile-guided unit composition (call-site counts choose which callees a hot unit copies in) and
  slab ordering of tier-1 objects (review R6).
- Per-site pretenuring from a per-allocation-site lifetime profile (review R7).
- Restart from entry as eco's deopt: a failed guard tail-calls the unguarded function (review R8;
  plan 01 Later phases L3).
- Offline use of the profiles for `eco make --optimize`, one profile format for both sides (review
  section 8, item 4).

---

## History

- **2026-12-20:** both plans were drafted as steps 13 and 14 of the tiering series, from the
  literature review and user rulings U15 and U16. Each had an adversarial review (26 findings each,
  all checked against the code, and corrected), followed by a coordinator cross-plan pass on names,
  dependencies and the measurement rule. The same day, user ruling U17 moved them into this series
  as plans 01 and 02. The tiering index keeps the rulings, the reserved ids (3.7), the contract and a
  "Moved" note in its Part 2. The user confirmed U15 the same day.
