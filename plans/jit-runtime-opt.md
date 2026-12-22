---
status: partial
updated: 2026-12-22
remaining: "Plan 01 (partial): U20 (P3 removed, P4 on by default) and U21 (P6, warm-run tier stall) applied 2026-12-21. Plan 02 (partial): OD11 ruled (Design 13's rule retired), OD2 ruled (LB + SD, run profile on by default). Plan 03 done (U20). Gates on the user's go (2026-12-21/22, this machine): bootstrap passed; `full` passed after a test-harness fix (11 JitProfile cases that run a program on a heap moved to the isolated suite JitProfileRun, HEAP_007: the whole suite had left the parent with a live heap; whole unit binary 4041/4041) except run-eco-run-tests 168/170 (the 2 gdb cases crash-parked-listed(-tier), since removed by the user's ruling of 2026-12-22); run-max-smoke passed alone; run-jit-run-e2e-tier 1726/1735, the same 9 parity failures in every leg, all unmasked nondeterministic output (temp paths, ports, timings, backtrace addresses, a port mask hitting a line number), not this series; the user's ruling of 2026-12-22 removed parity checking (plans/eco-run-jit-10-parity-gate.md, \"Ruling 2026-12-22\"), so the tier legs now judge each program by its own checks. Plan 02 still owes the measurements and legs in its own remaining field."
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

- **U18** (2026-12-20): build the series. The user: "Implement the jit-runtime-opt.md plans series.
  Use running the optimized compiler .mlir under the JIT building Hello.elm as a benchmark, with cold
  and warm caches, to evaluate performance during development. A more comprehensive run including
  self-build and benchmark suites at the end of each plan." The coordinator's reading, recorded as
  such: (1) the development benchmark of both plans is the Hello build (tiering step 10's W3: the
  optimized compiler MLIR, `build/compiler/build-kernel/bin/eco-compiler-boot.mlir`, copied to
  `/tmp/ecorun/jit-opt/keep/compiler.mlir`, under `eco-run --optimize` building `src/Hello.elm` of
  `examples/system`), arms cold (`--no-cache`) and warm (a filled `--cache-dir`), one run per arm
  against a recorded baseline; the P0 censuses of plan 01 are counts, not timings, and keep their
  workloads; (2) at the end of each plan, one evaluation round: the JIT self-compile, Bench jit-core,
  AOT Bench, and for plan 01 P1 a compiler self-build with `lss-dispatch` on (this answers plan 01
  OQ7 and plan 02 OD3); the per-part keep/drop bars are judged in that round; (3) the open decisions
  without a user answer take each plan's recommendation (01 OQ1-OQ5, 02 OD4-OD11); in particular
  every part stays default **off** after it is built, and passing bars are presented for a switch-on
  ruling (01 OQ6); (4) corrected by the user the same day: tiering step 12 is fully built in this
  tree (its plan stays unmarked until its full gates finish on another machine), so both plans are
  built after it, as their merge order says, and each re-checks its "Current state" against the
  files step 12 changed before relying on it; (5) the full gate runs only on the user's go.
  Added by the user the same day: JIT figures in other plans may come from another machine, so this
  series records its own fresh baselines (and any noise spread) on its machine and compares only
  against those.
  Changed by the user the same day: the development benchmark is the **JIT self-compile** (the
  same compiler MLIR under `eco-run --optimize` compiling `compiler/src/Terminal/Main.elm`, output
  checked equal to the input MLIR; arms cold and warm), not the Hello build: Hello tests start-up
  but is too short to show run-time performance. The Hello build stays as a start-up row (recorded
  at the baseline and in each plan's evaluation round).
- **U19** (2026-12-21): assess plan 01's parts on long runs. The user, after plan 01's evaluation
  round came out inconclusive: "Which benchmarks might show improvement with branch hinting ? ...
  Also write some temporary ones (not added to the benchmark suite, at least not yet), that will
  stress branching or inlining of functions continuation passing style. ... Aim to run these
  benchmarks for longer - 10 or 30 seconds at least. Long enough to allow the profiling to gather
  some accurate data, and lower code with branch hinting to O2. Now assess whether it is worth
  keeping based on that. Write this up as plan 03, and continue executing on plan 02." Plan 03 is
  measurement only; plan 02 continues alongside it, and both serialise timed runs and builds on
  `/tmp/ecorun/jit-opt/measure.lock`.
- **U20** (2026-12-21): drop P3, keep P4 and switch it on. User, 2026-12-21: "Can we drop the
  Branch hits (P3) code entirely, and keep the Guarded inling (P4) code ? ... Also if we keep P4, I
  want it default ON, not off. - No workload is reliably worse. And some are notably better, so lets
  have it." Applied the same day (plan 01, As built "U20"):
  - P3's code, and P3.5's branch parts, are removed: branch points, the spanning tree, the flow
    solve, the classes and the branch weights.
  - P4 and the P2 infrastructure it needs are kept.
  - The product switch `ECO_RUN_TIER_PROFILE=off|on` is on by default in `eco-run`, and
    `ECO_SAT_ARMS=0` stays the arms' kill switch.
  - OQ3 takes plan 01's recommendation: the switch is run-only.
  - Plan 02's Design 13 rule is kept as it is. LB and PT are off while the tier-0 profile is on,
    and the profile is now on in every default tiered run. This holds until OD11 is answered.
- **U21** (2026-12-21): fix the warm-run tier stall found while U20 was measured. User,
  2026-12-21: "Lets do this", approving both proposed fixes. Applied the same day (plan 01, step
  P6 and As built "P6"):
  - **Scheduler.** A tier job taken while the program's module is still loading in the background
    only looks its unit up in the program manifest. A hit is published at once. A miss is parked:
    it holds no tier thread and goes back to the front of its queue once the module is there and
    the tier facts are prepared. The facts build itself now waits for the module without holding
    a tier thread. Diagnosis corrected U20's explanation: two feedback jobs did not hold both tier
    threads. The facts build waited on the module latch on one tier thread, and no tier job, hit
    or miss, could start before the facts were prepared (HEAP_106).
  - **Lookup fallback.** A unit's tier-1 object stays keyed by exactly the feedback that built it.
    When a later run's lookup misses, the job looks up the request the manifest recorded for the
    unit, rebuilt from that request's recorded feedback digest (manifest version 2). On a hit it
    publishes that object, which is correct in any run because every arm is guarded (CGEN_113,
    JITC_001). There is no plausibility check (plan 01, P6). A test host can turn the fallback off
    with `ECO_RUN_TIER_TEST_FALLBACK=off`.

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
| 01 | `jit-runtime-opt-01-branch-hints-and-guarded-inlining.md` | One tier-0 profile, two consumers, one static source. **P0** measures first, against go/no-go bars written in the plan: the branch skew of `case`, the dynamic share of generic calls after LSS, set sizes, target monomorphism, counter cost and descriptor uniqueness. **P1, static lambda-set dispatch:** the compiler writes `_dispatch` (the emitted targets of a complete lambda set of 2..4 members) on generic `eco.papExtend`s. Closure lowering emits an `__eco_sat_arms` marker. After the fast edge's checks and before the `sat[N]` load, `expandSatMarkers` adds one descriptor compare per arm and a direct call of that descriptor's `sat[N]` entry, which the pre-RS4GC prepass can inline. P1 changes AOT output only behind its setting. **P2, the profile:** per member, the ordinals of the conditional terminators and fast-edge sites in translated IR, with a CFG hash. Plain increments after RS4GC go into a per-unit block `__eco_prof.<head>` of a profile arena in the slab. The layout is in the facts section `profile`. The keyed request fields are `profiling` (tier 0) and `feedback` (tier 1, the digest of a quantised canonical text). **P3, branch hints:** quantised `branch_weights` on the tier-1 unit's translated terminators, on a hash match only, above a minimum sample count, never zero. **P4, guarded inlining:** tier-0 target feedback (a V8-style 4-entry table per site) gives tier-1 arms in observed order (an `eco-sat-arms` call-site attribute, no added instruction). It adds targets outside the static set, imports their bodies as `available_externally` copies and inlines them per arm (`inlineArmCalls`). No miss counters, no re-tier. Profiling runs only at base level 0. Switches: the compiler setting and `ECO_SAT_ARMS`; on test hosts `ECO_RUN_TIER_TEST_PROFILE`; the product switch `ECO_RUN_TIER_PROFILE` only at a part's switch-on. Defaults change only on user rulings (scope: U16). Each part has bars, a keep/drop rule and a removal list. | tiering 10, 11 (and 6.5, 07); P0-P1 after tiering 11; P2-P4 after tiering 12; not 02 | product (switches) + measurement | P0's record exists. Each built part's tests and legs are green. With every switch off, the tier-0, AOT and compiler MLIR hashes are unchanged. With each part on, outputs are identical, including under the walk check and the tiny nursery. Each part has a decision record against its bars. CGEN_112 and CGEN_113 are added; CGEN_106, 107, 108, 109, 110 and JITC_001 are amended. **Status 2026-12-21 (partial):** P0 record exists; P1 not built (bar failed); P2, P3, P3.5 and P4 are built, default off, with tests and suites green. With every switch off, the tier-0 and tier-1 objects are byte-identical, and so are the AOT objects (Bench and compiler, `-O0` and `-O2`). With `all`, outputs are identical under the walk check and the tiny nursery (P4 leg). The evaluation round's decision record is in the plan and `benchmarks/jit-runtime-opt-01/results.md`: H3, G3 and K1 pass; H1, H2, G1 and G2 are inconclusive (R-H), so for both parts the record goes to the user, who decides (keep off, switch on, re-measure or drop). CGEN_112/113 are added and the amendments applied (P5). Owed: the user's rulings; the full gate and bootstrap on the user's go. **U20 (2026-12-21):** P3's code removed (and P3.5's branch parts); P4 on by default in `eco-run` through `ECO_RUN_TIER_PROFILE=off\|on` (run-only; `ECO_SAT_ARMS=0` the kill switch); CGEN_112 rewritten for the site profile, CGEN_113 default on, branch-weight sentences removed from CGEN_109/110, JITC_001 and JITC_007 amended; with the switch off, tier-0/tier-1 objects equal the pre-U20 binary's; AOT unchanged. Measured in `benchmarks/jit-runtime-opt-01/results.md` (section "U20: P3 removed, P4 default on"). **U21 (2026-12-21), step P6:** the warm-run tier stall is fixed. Tier jobs taken before the tier facts only look up the manifest; misses are parked without holding a thread, and the facts wait for the background module without a thread. A miss on a changed feedback digest falls back to the object built from the manifest's recorded feedback (manifest v2; `ECO_RUN_TIER_TEST_FALLBACK`). Hello warm tier-ups went from 0/34 to 32/32; the AOT objects and the cold JIT objects with the fallback off are unchanged. HEAP_106, JITC_001, JITC_006, CGEN_111 and CGEN_113 are amended. Results: section "U21: warm-run tier stall". |
| 02 | `jit-runtime-opt-02-cached-profiles.md` | Run profiles kept between runs (U15, confirmed). A per-program file in the cache directory (`v1/last/<profile id>.prof`) holds records keyed by each unit's tier-0 entry key, so an edited unit has no record. Records are merged over the last 8 runs per engine key. The cache's writer writes the file from monitor snapshots, never at exit, and the engine joins it asynchronously after `main`. Each technique is measured and kept or removed on its own. **LB:** predicted units queue at a sixteenth of the detector's threshold, and the tier facts are built from the join (fix B, in profiled runs only, pending the decision-record 7.4 ruling). **SD:** speculation is seeded from the last-run record in first-link order (eco-run-jit 13 Design 10.3 (a)). **PT** (optional): a confident unit's tier-1 object is prepared ahead and published by `publishHot` inside its first demand pause, right after tier 0. The profile never supplies a key, an object or a fact. With plan 01's profiling on, LB and PT are off. The development benchmark is the JIT self-compile, cold and warm (U18; Hello is a start-up row only, Bench jit-core where a bar needs it); one run per arm against a recorded baseline. **Built 2026-12-21, uncommitted, default off (`partial`)**: LB, SD and recording built; PT not built (OD4); no technique switched on, the keep and default rulings are the user's (see the plan's As built). Also fixes `lastRunHeads` reading this run's record (six cache tests rewritten). Switch: `ECO_RUN_KEEP_PROFILE=off\|record\|on`, default `off` until its bars. Names apart from plan 01's: `ECO_RUN_TIER_TEST_RUNPROF*`, `JitRunProfTest.cpp`, `runprof.csv`, `tier-runprof`. | tiering 12 (lands first; files), 07, 11; not 01 | product | Every bar is evaluated, with the machine named in each row. Kept techniques' tests and the `tier-runprof` leg are green. Every object produced in both runs is byte-identical with the profile off and on. JITC_007 is added; HEAP_106, JITC_001, JITC_003, CGEN_108 and SYS_009 are amended (HEAP_105 too if PT is kept). |
| 03 | `jit-runtime-opt-03-long-run-hint-assessment.md` | Measurement only (U19). Re-judges plan 01's P3 (branch hints, with P3.5) and P4 (guarded inlining) on long processes (at least 20 s, 3 per arm) after tier-up has settled. The B-set: 10 Bench workloads picked from P0.1's census (merkletrees, seqdict-int, word-freq, matmul, list-fold, cb-list-filter-pap, and, after their census, brainfuck, sudoku, sexpr, json-parser), plus 2 controls. The C-set: temporary continuation-passing and branch workloads in `/tmp` modelled on the type checker's `solveGo` (cps-solve, cps-unify, cps-mono, cps-poly, branch-skew, branch-phase). A late-verdict arm (16x hot threshold) tests whether the profile snapshot point limits P3. Bars written before measuring; R-H applies. | 01 (built); runs beside 02 | measurement | A decision record per part (keep and recommend switch-on / keep off / recommend drop), presented to the user; no code or default change. **Done 2026-12-21 (`done`)**: P3 recommend drop (B-set -1.9 % inconclusive, targeted C-set +2.1 % worse, branch-skew +5.7 %); P4 keep off (targeted C-set -9.6 %, B-set -2.9 % inconclusive by R-H, json-parser -16 %); late arm no finding. Results: `benchmarks/jit-runtime-opt-03/results.md`. The user ruled on it: U20 (drop P3, keep P4 and switch it on). |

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
| 01, OQ3 | `ECO_RUN_TIER_PROFILE` run-only, or keyed like `ECO_RUN_TIER_SWAP` | **recorded at U20 (2026-12-21): run-only**, the plan's recommendation |
| 01, OQ6 | a passing record is presented to the user, not acted on | **ruled by U20 (2026-12-21)** for P3 (dropped) and P4 (on) |
| 01, OQ7 | go for the compiler self-build needed by P1's JIT self-compile row, or judge P1's JIT bar on Bench only | P1.5 |
| 02, OD3 | development benchmarks and cadence; do U11 and U14 apply to plan 02? | **02.0** |
| 02, OD4 | build PT at all (only after LB is kept and leaves a visible gap)? | **02.0** (and 02.6) |
| 02, OD10 | early tier facts: fix B in profiled runs only, the decision record's 7.4 ruling, or none | **02.0** |
| 02, OD2 | the default when bar 6 does not set it: `off`, `record`, or removal | after 02.7 |
| 02, OD5-OD9 | exit flush, record key, constants, seeding source, racing writers (recommendations given) | no deadline stated; the recommendations stand unless changed |
| 02, OD11 | plan 01 together with LB/PT | **ruled 2026-12-21: retire Design 13's LB half** (user: "Yes.", after 3 quiet runs each: LB + SD with P4 -3.2 %, decided); rule and its test override removed |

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
