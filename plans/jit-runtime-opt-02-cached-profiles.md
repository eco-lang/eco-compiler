---
status: partial
updated: 2026-12-22
remaining: "Ruled 2026-12-21: OD11, Design 13's rule (LB off while profiling) retired; OD2, LB + SD ship (kRunProfileKeptUse) and the run profile is on by default (ECO_RUN_KEEP_PROFILE, `off` to disable); PT not built (Open decision 4). Gates on the user's go (2026-12-21/22, this machine): bootstrap passed; `full` passed after a test-harness fix (11 JitProfile cases that run a program on a heap moved to the isolated suite JitProfileRun, HEAP_007: the whole suite had left the parent with a live heap; whole unit binary 4041/4041) except run-eco-run-tests 168/170 (the 2 gdb cases crash-parked-listed(-tier), since removed by the user's ruling of 2026-12-22); run-max-smoke passed alone; run-jit-run-e2e-tier 1726/1735, the same 9 parity failures in every leg, all unmasked nondeterministic output (temp paths, ports, timings, backtrace addresses, a port mask hitting a line number), not this series; the user's ruling of 2026-12-22 removed parity checking (plans/eco-run-jit-10-parity-gate.md, \"Ruling 2026-12-22\"), so the tier legs now judge each program by its own checks. Not run: Hello start-up rows with the profile on by default on a quiet machine, the whole-corpus `tier-runprof` parity leg with walk check and tiny nursery (only its quick form ran), `stress`, `eco run` through the launcher. Open: Open decision 10 (early facts in profiled runs only, built), the plan-12 cadence rulings U11/U14 for this plan (Open decision 3)."
---

# JIT run-time optimisation 02: run profiles kept between runs

Plan 02 of the series indexed in `plans/jit-runtime-opt.md` (JIT run-time optimisation; drafted as
step 14 of the `eco run` tiering series and moved by user ruling U17, 2026-12-20). It builds on the
tiering series, whose index `plans/eco-run-tiering.md` ("the tiering index") Part 3 is the contract
and wins over this plan on any name, constant or rule until this plan's "Contract changes" are
applied to it. This file was a plan only; it is now built in part (section "As built", 2026-12-21). Another agent implemented it from this
file alone, after re-reading every file it cites.

**Scope ruling: U15, confirmed (Open decision 1).** The tiering index's Part 1 non-goals said
"Profile data kept between runs (hotness is static and in-run only ...)". The user asked for this
plan, which keeps hotness between runs, after being told that it needs their decision. The request is
recorded as user ruling **U15** (plan 01 uses U16) in the tiering index Part 9, and the user confirmed
it on 2026-12-20: "Confirm U15, profiles between runs are in scope". The tiering index's non-goal now
reads "Profile-guided code from an earlier run" and names this plan ("Applied to the tiering index").

**Schedule.** After tiering step 12 lands (both edit `EcoLazyEngine.cpp`, `EcoRunCache.{h,cpp}` and
the driver; 12 reshapes the warm path this plan reads keys from). **Plan 01**
(`plans/jit-runtime-opt-01-branch-hints-and-guarded-inlining.md`) is independent: this plan's core
(recording, the low bar, seeding) does **not** depend on it, and Design 13 states how this plan's
file can later carry plan 01's data and the rule when both are on. Plans 01 and 02 land in either
order; whichever lands second re-reads the files the first changed. If tiering step 12 is dropped,
this plan is built on the tree as tiering step 11 left it, and only the "manifest form" of PT
disappears.

House form (the tiering index, "Rules for every sub-plan"; the form of tiering plans 07 and 12): Goal; Non-goals; Depends on /
provides; Current state; Design; Implementation steps; Tests; Acceptance criteria and measurement;
Invariants and documentation; Risks and fallbacks; Removal list; Contract changes; Open decisions;
UNVERIFIED; Applied to the tiering index; Adversarial review.

Terms:

- **Run profile** (profile): the per-program file this plan adds, holding one record per unit that
  was hot in a recent run.
- **Unit key**: the unit's **tier-0 entry key** in the object cache: BLAKE3 of the engine key, kind
  `code`, the content digest of its tier-0 unit module and its request lines (`entryKey`,
  `EcoRunCache.cpp:329`; JITC_001). An edited unit has another content digest and so another key.
- **Full bar**: the detector's threshold, `CountSource::Config::hotCalls` (`kTierHotCalls` = 102,400,
  `EcoTiering.h:189`, or `ECO_RUN_TIER_TEST_HOT_CALLS` in a test host). **Low bar**: full bar / 16
  (at least 1), used for units the profile predicts hot.
- **Techniques** (each measured and kept or removed on its own; named with letters so they are not
  confused with the implementation steps 02.0-02.8):
  - **LB**, the low bar (plus early tier facts) for predicted units (Design 7);
  - **SD**, seeding speculation in last run's first-link order (Design 9);
  - **PT**, prepared tier-1: a confident unit's tier-1 object is made ready before its first call and
    published inside that call's demand pause right after its tier-0 publication (Design 8).
- **The self-compile**, **the Hello build**, **Bench jit-core**: the workloads of tiering step 10's decision
  round (decision record section 2) and plan 12's "The benchmark".

---

## Goal

A program run under `eco-run` (and so under `eco run`) remembers which of its units became hot and
in which order its units were first called, keyed by each unit's content, and the next run of the
same program uses that to reach tier-1 code sooner:

- **(a) Known-hot units tier sooner (LB).** A unit the profile predicts hot is queued for its tier-up
  when its tier-0 counter reaches the low bar instead of the full bar, and the `kTierUpLevel` split
  facts are built from `main` on instead of when the first unit turns hot. Tier 0 still serves the
  first call (no `-O2` lowering ever lengthens a pause); the cost argument is Design 7.
- **(b) Cached tier-1 objects are used before the unit is hot in this run.** Through LB, a predicted
  unit's tier job hits the step-07 `HotUnit` entry soon after its first call. Optionally (PT, kept
  only if measured worth it), a unit predicted hot with high confidence gets its tier-1 object (a
  cache hit, or an `-O2` lowering on an idle tier thread) ready before its first call, and that call
  publishes it right after the tier-0 publication, in the same pause, as the test build's sync mode
  does today; its tier-0 code never runs.
- **(c) Work starts early in last run's order (SD).** Speculative threads are seeded with the units
  the previous run linked, in first-link order (plan 13 of the eco-run-jit series, Design 10.3 (a), never
  built), and the cache's prefetch keeps reading the last-run record in that order (built,
  unchanged).

A profile never changes the **bytes** of any object: every object still comes from this run's module
through this run's keys (JITC_001). It changes which objects are linked and when: LB and PT link
tier-1 objects for units that might not have reached the full bar, and the set of tier-ups, the GC
leaf ledger's contents and the moment each publication happens differ. So a stale, wrong or hostile
profile costs CPU on idle threads, memory within fixed bounds, slab and cache disk, never correctness
or output. (With plan 01's profiling on, tier-1 bytes depend on in-run counts; Design 13 gives the
rule.) The detector keeps running in every run (JEP 515's principle): units the profile misses tier as
today, and every run records again.

Default off until measured (`ECO_RUN_KEEP_PROFILE`, Design 11); each technique is kept or removed by a
decision bar written below before any measurement.

## Non-goals

- No profile-guided **code**: object bytes, keys, split facts and unit plans are unchanged by this
  plan's switch (with plan 01's switches off; Design 13). Branch weights and call-target feedback are
  plan 01's.
- No preloading or linking of anything **before `main`**, and nothing before `main` waits for the
  profile: it is read on a background thread and joined asynchronously after `main` (Design 6).
- No ordering of the slab or the cache by first-call order (the literature review's 2.1 item 3).
- No profile when the object cache is off (`--no-cache`, `ECO_RUN_CACHE=0`, a bypass variable, no
  cache directory): the unit key needs the cache and the file lives in its directory.
- No profile with tiering off: a run whose tiering resolves off (any `TierOff` reason) neither reads
  nor writes one.
- No change to the detector's full bar, `kTierThreadsMax`, the thread rule R-A, `publishHot`,
  FreshPages, the ledger, or loop swapping.
- No lock shared between processes and no wait at exit (JITC_003 stays as it is).
- macOS and Windows: tiering is off there, so the profile is too.

## Depends on / provides

**Depends on:** tiering steps 00-11 as built; tiering step 12 (lands first; this plan reads its manifest and cached
tier facts where present, Design 14); plan 13 of the eco-run-jit series (the cache, the last-run record, the
prefetch, `seedSpeculation`'s scheduler half); plan 06 of the eco-run-jit series (speculation, seeds);
step 07 (`CachedKind::HotUnit`, the tier job's lookup); step 06's sync mode (the path PT reuses).
**Not** plan 01.

**Provides:**

| thing | name and place |
|---|---|
| profile file | `<D>/v1/last/<profile id>.prof` (format `eco-run-profile=1`, Design 3) |
| cache library | `eco::run::cache::RunProfile` (parsed file), `encodeRunProfile` (enforces every bound) / `decodeRunProfile`, `mergeRunProfile`, `profileVote` (pure, in new `runtime/src/jit/EcoRunProfile.{h,cpp}`, LLVM Support only, linked into the cache library); `decodeLastRunRecord` (the record parser, made a pure public function so tests read the file without a hook); `UnitObjectCache::runProfile()` (non-blocking: null until the reader is done) and `UnitObjectCache::noteProfile(ProfileSnapshot)`; `Cache` serves `lastRunHeads` from the record as read at open |
| engine | per-unit unit-key store; `LazyEngineOptions::runProfile` (`RunProfileUse` bits); the asynchronous join (Design 6); the snapshot builder on the monitor's `afterPoll`; seeding when the join happens; PT's prepare jobs and the first-call publication of a prepared object (only if PT is kept) |
| scheduler | three tier-queue classes (detector, low bar, prepare); `TierOptions::prepareEarly` (also read by `tierTurn`); `TierState::Prepared` (PT only); `UnitScheduler::profileJoined(...)` (sets early facts, queues PT candidates, seeds) |
| detector | `CountSource::setLowBar(unit)` (per-unit threshold `config.hotCalls / 16`, at least 1) |
| constants | `kProfileLowBarDivisor` (16), `kProfileWindowRuns` (8), `kProfileFirstSnapshot` (1 s), `kProfileSnapshotPeriod` (2 s), `kProfileSettle` (4 s), `kProfileMaxBytes` (4 MiB), `kProfileSectionsMax` (4), `kProfileRecordsMax` (16,384), `kProfileHeadMax` (1 KiB), `kProfileFilesMax` (32), `kProfilePredictMax` (4,096), `kProfilePrepareMax` (1,024), `kProfilePreparedBytes` (64 MiB), `kProfileMaxAgeSeconds` (30 days) (Design 3-8; `kProfileLowBarDivisor` in `EcoTiering.h`, the file constants in `EcoRunProfile.h`) |
| switches | `ECO_RUN_KEEP_PROFILE=off\|record\|on` (shipped, run-only); test hosts: `ECO_RUN_TIER_TEST_RUNPROF=<lb,sd,pt>`, `ECO_RUN_TIER_TEST_RUNPROF_FLUSH=1`, `ECO_RUN_TIER_TEST_RUNPROF_WAIT=1`, `ECO_RUN_TIER_TEST_RUNPROF_TRUST=1`, `ECO_RUN_TIER_TEST_RUNPROF_LB_WITH_PROFILE=1` (OD11) |
| tool | `eco-run-cache-tool runprof <file>` (prints the records; used by the E2E cases) |
| tests | `test/jit/EcoRunProfileTest.cpp` (target `run-eco-run-cache-test`), `test/jit/JitRunProfTest.cpp` (suite `JitRunProf`), scheduler cases, `run_cache_test.py` cases `runprof-*`, parity leg `tier-runprof` |
| unit log | `events.csv` first-line keys `runprof=...`; new file `runprof.csv` |
| invariants | JITC_007 `JitRunProfile` added; HEAP_106, JITC_001, JITC_003, CGEN_108, SYS_009 amended (HEAP_105 one clause if PT is kept) |

---

## Current state (verified 2026-12-20, with file:line)

Read on 2026-12-20 on the tree with tiering steps 00-11 built and step 12 not started. The implementer
re-reads every site after tiering step 12 (and plan 01, if it landed first) (step 02.0).

### 1. Tiering as shipped

1. Detector: count-loops in every host (U6; `kDefaultTierDetect = TierDetect::CountLoops`,
   `EcoTiering.h:100`). `CountSource::poll` reads each counted unit without a verdict and reports it
   when its word is at or above one threshold for all units, `config_.hotCalls`
   (`EcoUnitCounters.cpp:69-87`, threshold `:74`; drops a unit from `pending_` after its verdict,
   `:79-82`; `Config::hotCalls = kTierHotCalls`, `EcoUnitCounters.h:91`). Full bar `kTierHotCalls =
   102400` (`EcoTiering.h:189`), frozen by 09: "against 10,000, 30,000 and 300,000 ... no candidate was
   more than 2 % better ... lower thresholds tier 1.7 to 2.4 times the units for no gain and back the
   tier queue up" (`EcoTiering.h:178-187`). The monitor's verdict listener calls
   `UnitScheduler::requestTierUp` (`EcoLazyEngine.cpp:636-637`). Tier-1 code never counts (CGEN_108).
2. `requestTierUp` queues only a unit whose `UnitState` is `Published` and whose `TierState` is
   `Cold` (`EcoUnitScheduler.cpp:958-970`); `queueTierLocked` appends to one FIFO, `tierQueue_`
   (`:951-956`); `takeTier` takes its front (`:1078-1089`). Forced mode (`ECO_RUN_TIER_HOT_MS=0`)
   queues every eligible unit at its publication (`:494-497`) and at `markMainStarted` for earlier
   ones (`:700-713`); `TierOptions::select` narrows the forced set and then makes `requestTierUp`
   refuse every unit (`EcoUnitScheduler.h:141-143`).
3. `TierState` has eight values: `Ineligible, Cold, Queued, Lowering, Linking, Hot, Abandoned,
   Cancelled` (`EcoUnitScheduler.h:82-91`). `UnitState` already has a `Held` value ("lowered ahead of
   its first call and kept, not linked", `:62-66`), so PT's new tier state is named `Prepared`.
4. The `kTierUpLevel` split facts are built only once a unit is queued: `wantTierPrepare` returns
   false while `tierQueue_` and `entryQueue_` are empty (`EcoUnitScheduler.cpp:1034-1044`), and
   `tierTurn` returns at once in the same case (`:1091-1093`), so a tier thread never even reaches
   the prepare step. The decision record measured "the first second is wasted ... about 1.4 s on the
   compiler" and listed fix A and fix B (start building facts at `main`) as not built and not ruled
   (decision record sections 6 and 7.4; 7.4 recommends fix A; the tiering index's `remaining` lists the
   facts delay as open).
5. The monitor (`HotMonitor`) calls one `afterPoll(nowNs, last)` callback after each poll round
   (`EcoHotSampler.h:336-340`); step 11 uses it (`EcoLazyEngine.cpp:518`). `finishForExit` stops hot
   detection first, then closes the scheduler (`EcoLazyEngine.cpp:2155-2185`). The driver calls
   `finishForExit` (`EcoRunDriver.cpp:343`) and later `Cache::processExiting` (`:367`).
6. Demand items run on compile thread 0 only while speculating; with speculation off on any compile
   thread (`EcoUnitScheduler.h:72`). So "the publishing thread" is not always thread 0.
7. Sync mode (test build, `ECO_RUN_TIER_TEST_SYNC=1`, R-B): after a demand item's tier-0 lowering
   and publication, still inside the pause and before the unit is marked `Published`, the scheduler
   runs `runTierSync`, which lowers the tier-1 object and links it with the normal tier publication
   (`publishHot`, FreshPages) (`EcoUnitScheduler.cpp:484-494`, `runTierSync` `:1223-1265`;
   tiering index 3.2). This is the tested path PT reuses.
8. `waitTierIdle` (the drain at exit) waits while a tier job is busy or `tierQueue_`,
   `tierLinkQueue_`, `entryQueue_` or `entryLinkQueue_` is non-empty (`EcoUnitScheduler.cpp:1014-1022`).

### 2. Tier-1 objects in the cache (07), links and the ledger

1. `lowerHot` looks a `HotUnit` entry up only when a cache is open and `tierLookupsOpen_` is set
   (`EcoLazyEngine.cpp:2427-2431`); `markMainStarted` sets the flag (`:2062`). The key needs the
   tier-1 unit module, built with the tier facts (a job without them is abandoned, `:2405-2406`). A
   job clears the tier-1 lowering's diagnostics ("the unit printed its own at tier 0", `:2471`). A
   miss's copy is stored only after `publishHot` (`publishHotUnit`, `:2496-2516`, `linked` `:2509`).
2. JITC_001 (row JITC_001) says: "A hot entry is looked up only in its unit's tier job (lowerHot)
   after main started and after the unit became hot in this run: no cached tier-1 object is used or
   prefetched into code on the strength of an earlier run." It lists the run-only settings and says
   a failed tier publication is abandoned "with no second link (HEAP_106)".
3. **Why a tier-1 object must not be a unit's first link.** `linkAndPublish` (the tier-0 path)
   commits the unit's GC-leaf report as its **definitions** (`ledger_.commit`, `:1661`) and stores the
   object's loop-entry facts as the unit's swap facts (`:1664-1670`). `publishHot` instead checks the
   tier-1 report against tier 0's (`checkRelower`, `:1854`) and commits only leaf declarations
   (`commitRelower`, `:1896`): a stamp only the tier-1 body has must never be relied on (HEAP_105). A
   tier-1 report committed as definitions could make a later tier-0 unit that declares the function
   leaf fail the ledger check (`LinkLeftNoTrace`), and a relower fails the same way, so the unit fails
   (`:1040-1050`). And after `linkObject` succeeds the ledger is already committed, so "fall back to a
   tier-0 link of the same unit" is not available. So PT keeps the tier-0 publication first
   (Design 8).
4. `publishHot` refuses a unit whose slots still hold the lazy entry (`:1795-1799`), one already hot,
   an object that is not `abiStable`, wrong body names, foreign references, ledger failures, and a
   slab short of `kTierSlabReserve` (`:1758-1860`). It may run inside a demand pause (sync mode does).

### 3. The unit key is known at every publication with a cache

`produce` computes the content digest and entry key of every unit it builds when a cache is open
(`cacheLookup`, `EcoLazyEngine.cpp:771-816`), and `publishHeldWith` passes the key to
`cache->linked` after the publication (`:1060-1062`). Under step 12's manifest (not built) the key
comes from the manifest (12 Design A4, **UNVERIFIED until 12 lands**).

### 4. The last-run record, prefetch and seeding

1. The record `v1/last/<program id>.run`, program id = BLAKE3 of the current directory, a newline and
   `--program-name` (`EcoRunCache.cpp:1430-1433`); the program name defaults to the input file's stem
   (`EcoRunDriver.cpp:728-729`), so `a/main.mlir` and `b/main.mlir` run from one directory share it.
   It lists `<kind> <entry key> <head>` per linked entry in first-link order (`:958-961`), kinds
   `code`, `data`, `hot` (`:101-118`); rewritten at the writer's first idle point and then at most once
   a second (`:980-982`, `writeRecord` `:916-941`); never at exit.
2. Prefetch: a detached thread started by `Cache::open` when the record exists (`:1438-1440`)
   `posix_fadvise`s the entries in order, for at most 2 s (`:1325-1362`, `kPrefetchMaxMillis` `:85`).
3. **Defect:** `Cache::lastRunHeads(kind)` re-reads the file when called (`:1651-1684`). The writer's
   `recordLines` start empty in each process (`:628`) and its first idle write replaces the file with
   this run's lines, so a call after start-up units linked can return this run's own lines. No
   product code calls it. Six cache tests rely on exactly that to watch this process's writer:
   `LastRecordRoundTrip` (`test/jit/EcoRunCacheTest.cpp:850-874`), `ChangedSettings` (`:886`),
   `PrefetchStops` (`:904`), `RecordFifo` (`:1024`, and `:1036` after a reopen), `HotRecordLines`
   (`:1325-1353`).
4. Seeding exists only on the scheduler side: `UnitScheduler::seedSpeculation`
   (`EcoUnitScheduler.h:460`, `.cpp:730-740`), `LazyEngine::seedSpeculation`
   (`EcoLazyEngine.cpp:688-690`); seeds come before the policy's own order and are subject to the quiet
   stop and both budgets (`takeSpeculative`, `EcoUnitScheduler.cpp:262-321`). Callers are tests only.
   eco-run-jit plan 13 As built: "Step 10: neither seeding nor preload was built".
5. Clean-up removes `.run` names older than 30 days (`cleanup`, `:1084-1091`). The size cap counts
   only `.o` entries (`evictToCap`, `:1155-1185`, `isKeyName(e, ".o")`): `v1/last/` is outside it.
6. Stores stop for the rest of a run once the keyed environment changed (`environmentChanged`,
   `:1598-1608`).

### 5. Writer and exit rules

One detached writer per cache, every signal blocked, lowered priority (`writerMain`, `:966-1015`),
jobs `Store, Touch, Linked` (`:570-571`); compile threads only enqueue. `processExiting` drops pending
writes (JITC_003). Files are written as `v1/tmp/<pid>-<16 hex>.tmp` and renamed (`:916-941`), relative
to the cache's directory descriptor; reads use `openReadAt` (`:845-850`). The directory is refused when
not private or on a network file system (`Cache::open`, `:1367-1406`). The run-cache environment audit
is a script (`test/scripts/check-run-cache-env.py`) run inside the `check` target
(`CMakeLists.txt:1921-1928`); there is no separate `check-run-cache-env` target.

### 6. Tiering plan 12 (not started) and plan 01 (planned)

- 12 plans a program cache keyed by the input bytes (A1), a manifest including `hot` lines (A4),
  cached tier facts (A5, S9), a `program <key>` record line (A4), and
  `ECO_RUN_TIER_TEST_CACHE_SETTLE`. 12's Non-goals keep "Cross-run hotness prediction stays
  forbidden".
- Plan 01 (`plans/jit-runtime-opt-01-branch-hints-and-guarded-inlining.md`, 2026-12-20) adds a tier-0
  profile (counts in a slab arena) whose quantised feedback becomes a **keyed input of the tier-1
  object**: a point gets a weight only above a minimum sample count, and the feedback digest enters
  the `HotUnit` request lines (CGEN_112; plan 01's Design 6). Plan 01 owns the names
  `ECO_RUN_TIER_TEST_PROFILE`, `ECO_RUN_TIER_PROFILE`, `test/jit/JitProfileTest.cpp` / suite
  `JitProfile`, the unit-log file `profile.csv` and the `run-eco-run-tests` case `tier-profile`; this
  plan uses none of them.

### 7. Anchors (recorded figures, not taken by this plan)

From the decision record ("a quiet 12-CPU machine", decision record line 23; CPU model, RAM and
container not recorded there):

- Optimized self-compile, `eco-run --optimize`: tiered warm 90.5 s (three runs, 90.0 to 90.8 s), `-O2`
  warm 88.0 s ("plain `-O2` is 2.5 s faster than tiering because nothing has to be found hot first"),
  first tier-1 code at 2.5 s warm, 2,398 tier-ups, tier lowering 1.8 s, all tier lookups hits.
- Tiered cold: 2,410 tier-ups for 36.6 s of tier lowering (about 15 ms each); cache after one run
  138 MiB, hot entries 2,409 files, 14.3 MiB.
- Per-unit lowering `-O0` against `-O2`: 1.5 ms against 5.8 ms on average (tiering index Part 1, Evidence).
- Hello build: 34 units tiered, tier facts 1.483 s (plan 12 Current state 1).

---

## Design

### 1. Principles

1. **The profile names units and orders; it never supplies a key, an object or a fact.** Every
   lookup key is computed by this run from this run's module (or taken from step 12's manifest of the
   same program key and set id, which 12 proves sound by the same argument). The bytes of every object
   produced are what this run would have produced at that tier anyway (with plan 01's profiling off;
   Design 13). Which units get tier-1 code, and when, does change.
2. **In-run evidence stays in charge.** The detector runs in every run; LB lowers the bar a predicted
   unit must reach, it never tiers a unit that shows no use. Only PT acts without in-run evidence,
   and only for high-confidence units with periodic re-checks (Design 4).
3. **Bounded waste.** Every use is capped (units per run, prepared bytes, jobs) and runs on idle
   compile threads at tier priority; the mutator never waits for anything the profile started.
4. **Advisory file.** Missing, old, corrupt, foreign, concurrently rewritten: each is "no profile" or
   "an older profile", never a failure, never 125 (SYS_009).

### 2. What is recorded

Per run, per unit first called in the run, the engine keeps atomics (written by the publishing
thread, whichever compile thread that is, and by the monitor; read by the monitor):

| field | meaning | written by |
|---|---|---|
| unit key | tier-0 entry key, from the publication's `HeldCacheEntry` (release store, then a ready flag) | the publishing thread, at publication |
| `ord` | first-call ordinal: the scheduler's demand ordinal (`demandOrdinal_`, `EcoUnitScheduler.cpp:501`); 0 before main | scheduler, at publication |
| `first_ms` | ms from `main` to the first publication (0 before main) | same |
| verdict | `hot` (a detector verdict at the unit's bar, or forced), `seen` (no verdict, and first called at least `kProfileSettle` = 4 s before the snapshot), `none` (called more recently, or PT-published: no tier-0 counts exist) | snapshot builder |
| `hot_ms` | ms from `main` to its verdict | monitor |
| head | the head's public name (join hint for PT and seeding, and for diagnostics) | plan |

Not recorded: counter totals (they stop at tier-up), sampler hits (no shipped sampler, U6; the format
can take a `samples=` field later), tier-1 keys (never used for a lookup, Principle 1; prefetch has
them in the record's `hot` lines).

**Why a predicted unit's verdict is honest.** A unit tiered early stops counting, so "tiered" alone
would make the profile confirm itself. With LB, a predicted unit's verdict is "its tier-0 counter
reached the low bar in this run": a unit not used this run never reaches it, casts a `seen` vote and is
not tiered (Design 4 then drops it). The measurement reports precision against a profile-off run.

**Settle rule and late-hot bias.** `kProfileSettle` = 4 s (longer than the 2.5 s to first tier-1 code
on the warm self-compile): a unit called for less than 4 s before a snapshot casts no `seen` vote, so
runs shorter than about 5 s vote only for units that became hot. A unit that becomes hot only after
the run's last snapshot (at most 2 s before exit) is still counted `seen`; this bias against late-hot
units is accepted, bounded by the half-of-runs vote (one late-hot miss does not drop a unit that was
hot in the other run) and named in Risks.

**Phase behaviour** (start-up-hot against steady-hot): both are recorded through `hot_ms` and
`first_ms`, and the run length at the snapshot is in the section header (`run_ms`). PT orders its jobs
by `ord`; LB needs no order.

### 3. The file

**Location:** `<D>/v1/last/<profile id>.prof`, beside the last-run record. **Profile id** = BLAKE3 of
the current directory, a newline, `--program-name`, a newline and the input's canonical absolute path.
The input path is added (unlike the record's id) so that two programs with the same stem run from one
directory (`a/main.mlir`, `b/main.mlir`; Current state 4.1) do not age each other's records; it does not
change when the program is edited. Under `eco run`, whether the MLIR path eco-run receives is stable
per program is **UNVERIFIED** (checked in 02.0; if it is not, the id falls back to the record's id and
the collision stays a named risk). Reasons for one file per program, against the alternatives:

- **Inside step 12's program set or manifest: rejected.** 12's program key digests the input bytes,
  so any edit makes a new set and would drop every unit's profile; the user's rule is that only an
  edited unit loses its profile.
- **Extending the last-run record: rejected.** The record is last-run only, rewritten from the first
  idle point on, refused whole by older readers on an unknown line kind (`readRecord`,
  `EcoRunCache.cpp:1283`), and feeds prefetch with every linked entry, while the profile holds hot units.
- **One side file per unit: rejected.** About 2,400 files per self-compile written and read per run.
- **Chosen: one file per program, records keyed by unit key.** Continuity across edits, exact
  per-unit validation, one read and one rename per write.

**Key per record: the unit's tier-0 entry key**, not the bare content digest: it is what the engine
holds at every publication and what step 12's manifest gives without a digest, and it includes the
engine key, so CPU and features (JDK-8377319's rule), the base level, the build ID and keyed variables
all invalidate a record. Cost: a rebuilt `eco-run` starts with no usable records. Open decision 6.

**Format** (text, version 1; every line ends with `\n`):

```
eco-run-profile=1
section engine=<engine key hex> runs=<n> run_ms=<n> written=<unix s>
u <unit key hex> seen=<2 hex> hot=<2 hex> ord=<n> first_ms=<n> hot_ms=<n|-> head=<escaped head>
... (u lines of this section)
section ... (at most kProfileSectionsMax sections)
end <BLAKE3 hex of every byte before this line>
```

- `seen` and `hot` are 8-bit masks over the section's last `kProfileWindowRuns` = 8 runs (bit 0 = the
  latest run that wrote this section); `hot` implies `seen`.
- Within a `u` line the fields before `head=` are `key=value` pairs in any order; **unknown keys are
  ignored**; `head=` is the rest of the line (escaped by `escapeKeyValue`, `EcoRunCache.cpp:211`).
  **Unknown line kinds are ignored.** A change of meaning of an existing field bumps the version; a
  reader refuses any other version (the file is absent for that run and replaced at its next write).
- Sections are keyed by engine key (dev-mode and optimized-mode runs never age each other's records).

**Bounds, enforced by the encoder** (so the writer never produces a file a reader refuses): at most
`kProfileSectionsMax` = 4 sections, at most `kProfileRecordsMax` = 16,384 records per section, heads
at most `kProfileHeadMax` = 1 KiB (a longer head is written empty: it is only a hint), and the whole
file at most `kProfileMaxBytes` = 4 MiB. The encoder first applies the record cap per section, then,
while the encoded size exceeds 4 MiB, drops the least recently written section other than the run's
own, then the run's own section's records in eviction order (Design 4, step 5). A reader treats any
file breaking a bound, missing the `end` line or failing its digest as **absent** (never partly
used). Estimated size for the self-compile: about 2,500 lines of about 150 bytes, 0.4 MB
(**UNVERIFIED**; measured in 02.1).

**Security and robustness** (as plan 13 of the eco-run-jit series did for entries): opened by `openReadAt`
relative to the cache's descriptor (no symlink followed, non-blocking), `fstat` must show a regular
file owned by the effective user without group or other write (`privateOk`, `EcoRunCache.cpp:231`),
size within the bound; read into an owned buffer, digest checked, then parsed with bounds and range
checks (`ord` < 2^32, ms < 2^40). The directory checks of `Cache::open` already apply. Written as a
temporary file under `v1/tmp/` and renamed. A hostile but well-formed profile can choose which units
get the low bar (at most `kProfilePredictMax`), which are seeded (within speculation's budgets) and,
under PT, which get prepare jobs (at most `kProfilePrepareMax`, within `kProfilePreparedBytes`):
idle-CPU, memory and slab waste within those caps, no code (Principle 1).

**Disk:** clean-up removes `.prof` files older than `kProfileMaxAgeSeconds` = 30 days (the record's
rule, `cleanup`, `EcoRunCache.cpp:1084-1091`) and keeps at most `kProfileFilesMax` = 32 `.prof` files
(oldest by mtime removed first): at most 128 MiB, outside the 1 GiB cap of `.o` entries, as the
records already are (Current state 4.5; named in Risks).

### 4. Merge across runs, vote, decay, racing processes

**Read once, merge on every write.** The profile as read at the run's start (`P_old`) is the base of
every write of the run: write k writes `merge(P_old, S_k)` with the run's latest snapshot `S_k`, so a
run is never counted twice.

**`merge(P_old, S)`** for the run's section (created if missing); other sections copied unchanged:

1. Every record of the section: `seen <<= 1`, `hot <<= 1` (8 bits kept); `runs += 1`.
2. Every observation of `S` with verdict `hot`: `seen |= 1`, `hot |= 1`, creating the record if
   missing; `seen`: `seen |= 1` (existing records only); `none`: nothing.
3. Observed records: `ord`, `first_ms`, `hot_ms` become the mean of the old value and this run's
   (decay by 1/2; `hot_ms` only when hot this run).
4. Records with `seen == 0` after steps 1-2 are dropped.
5. Above `kProfileRecordsMax` (and in the encoder's byte loop): drop the records whose newest hot bit
   is oldest, then those with the fewest hot bits, then by key.

**Votes** (pure `profileVote`, tested by table):

- **Predicted (LB):** `hot != 0` and `2 x popcount(hot) >= popcount(seen)`. One hot run is enough (a
  wrong LB prediction costs only the low bar).
- **Confident (PT):** predicted, `popcount(hot) >= 2`, and `hot & 0b11 != 0` (hot in one of the
  section's last two runs). A PT-published unit casts no vote, and every run shifts the masks, so
  after a hot run the unit is PT-published in at most **two** following runs, then falls back to LB
  for at least one run, which re-checks it with the low bar (the bounded exploration that keeps PT
  honest; eco has no deopt to correct a wrong choice).
- Test hosts only: `ECO_RUN_TIER_TEST_RUNPROF_TRUST=1` makes every record predicted and confident
  (so a one-run test profile exercises PT).
- Caps per run: at most `kProfilePredictMax` = 4,096 predicted units (most hot bits, then lowest
  `ord`), at most `kProfilePrepareMax` = 1,024 PT candidates (lowest `ord`).

**When a write is worth it:** the writer skips a write whose merged bytes equal the last bytes it
wrote in this run.

**Racing processes:** last writer wins. Two runs of one profile id each write `merge(P_old, S_own)`;
one run's observations can be lost, never mixed (whole file renamed into place). No inter-process
lock (JITC_003). A failed write leaves the old file and never fails the run.

### 5. When it is written

- **Snapshots** are built on the monitor thread in its `afterPoll` (composed with step 11's callback),
  at `kProfileFirstSnapshot` = 1 s after `main` and then every `kProfileSnapshotPeriod` = 2 s, only when
  something changed. The builder reads per-unit atomics only (no scheduler lock, no Elm heap, no link,
  slab or stack-map lock: tiering index 3.3 rule 10) and calls `UnitObjectCache::noteProfile(snapshot)`, which
  **replaces** a profile job still queued. Estimated well under 1 ms per snapshot (**UNVERIFIED**,
  timed in 02.3).
- **The writer** merges and writes at its next idle point, at most once per `kProfileSnapshotPeriod`.
  It never waits for the reader: until the reader has parsed record and profile it **skips** record and
  profile writes (they stay pending; the next idle point tries again). Once the keyed environment
  changed (`environmentChanged`, Current state 4.6) it writes no profile for the rest of the run.
- **Exit:** the monitor's last round builds **no** snapshot, nothing waits, `processExiting` drops a
  queued profile job (JITC_003 unchanged). A run that ends less than 1 s after `main` writes nothing.
  Test hosts only: `ECO_RUN_TIER_TEST_RUNPROF_FLUSH=1` builds a final snapshot (with `kProfileSettle`
  treated as 0) and waits at most 2 s for its write. If step 12's `ECO_RUN_TIER_TEST_CACHE_SETTLE` has
  landed, step 02.3 of **this** plan also makes it wait for a queued profile write.
- **Crash:** the previous complete file stays; partial observations already written are harmless.

### 6. Reading and joining (asynchronous)

- **Reader thread.** `Cache::open` starts the cache's reader whenever the cache opens (today's
  prefetch thread, which starts only when a record exists, `EcoRunCache.cpp:1438-1440`): it parses the
  record (if any) via `decodeLastRunRecord`, then the profile, publishes both (an atomic pointer to an
  immutable object; `runProfile()` returns null until then), then prefetches as today. `lastRunHeads`
  serves the record parsed at open (fixing Current state 4.3).
- **No wait anywhere.** `markMainStarted` does not wait for the reader. The engine **joins** when both
  `main` has started and `runProfile()` is non-null; the monitor checks this in its `afterPoll` each
  round (10 ms) until it has joined once. The join, on the monitor thread:
  1. builds a hash map from unit key to vote for the run's own engine section, and publishes it
     (atomic pointer);
  2. for every unit already published (unit key ready flag set), sets the low-bar flag of predicted
     eligible units (`CountSource::setLowBar(u)`, a relaxed byte the next poll reads);
  3. calls `UnitScheduler::profileJoined(prepareEarly, candidates, seeds)`, which takes the scheduler
     mutex (as `requestTierUp` from the monitor already does; rule 10 forbids only the heap and the
     link, slab and stack-map locks), sets `prepareEarly`, queues PT candidates (class C) and passes the
     seeds to `seedSpeculation`.
  After the join, a publishing thread looks up its unit's key in the published map and sets the low-bar
  flag itself. A unit published before the map existed is covered by step 2 (the two are ordered by the
  key-ready flag and the map pointer: whichever happens second sets the flag; setting it twice is
  harmless).
- **Hinted join for PT and seeding:** before a unit is published its key is not known without building
  and digesting its module. PT maps record heads to this run's units through `plan_.index.byName` and
  validates each candidate in its job (Design 8). Seeding needs no validation (the speculative job
  computes its own key).
- With step 12's ~2 s warm path to `main`, the reader has normally finished before `main`; on a cold
  disk it may finish later, and the join simply happens later (`--verbose` reports the join time).

### 7. Use (a): known-hot units tier sooner (LB)

**Options considered for "lower known-hot units at `-O2` right away":**

| option | first call | cost on the mutator's path | cost of a wrong prediction | needs |
|---|---|---|---|---|
| (a1) lazy `-O2` on demand | `-O2` in the pause | each predicted unit's pause grows from a tier-0 lowering to an `-O2` one (about 1.5 against 5.8 ms on average, about 15 ms for hot units, Current state 7) on a cold cache, and the tier facts (1.4 s serial) must exist before the first predicted call | a slower pause | tier facts before main |
| (a2) tier-up queued at publication (forced mode per unit) | tier 0 | none | one tier job, slab and cache bytes; and the profile confirms itself (tier-1 code does not count) | nothing new |
| **(a3) tier-up at the low bar** | tier 0 | none | none: an unused unit never reaches the low bar | a per-unit threshold |

**Chosen: (a3)**, plus **early tier facts** when the run's section has at least one predicted record:
`prepareEarly` makes `wantTierPrepare` true from the join on, **and** `tierTurn`'s early return
(`EcoUnitScheduler.cpp:1092-1093`) gains "unless `prepareEarly` and the facts are not built yet", so a
tier thread reaches the prepare step with empty queues (same admission `kTierFactsBytes`, serial,
cancellable, R-C). This is the decision record's "fix B", which the user has not ruled (7.4 recommends
fix A); here it is limited to profiled runs, and Open decision 10 asks the user. If the user rules
against it, LB is measured without early facts.

**Relation to step 09's finding.** 09 found that a **global** lower threshold (10,000 or 30,000) tiers
1.7 to 2.4 times the units for no gain and backs the tier queue up (`EcoTiering.h:178-187`). LB lowers
the bar only for units hot in an earlier run of the same program (about the set a profile-off run tiers
anyway), so it should not multiply tier-ups; it does bring them forward, which can produce a burst at
start (up to about 2,400 low-bar verdicts on the self-compile). Class ordering (below) keeps full-bar
units first. The measurement reports tier-ups and queue wait per arm; if LB tiers more than 1.2 times
`W-base`'s units, that is reported as a finding against 09's.

The divisor 16 is provisional and **not tuned** in this plan (Acceptance, "The benchmarks": constants
are tuned only on Bench and Hello, and one value is measured); changing it is a new method.

**Queue classes** (tiering index 3.3 rule 4 amended): tier threads take (A) detector verdicts at the full bar,
FIFO by verdict time; then (B) low-bar verdicts, FIFO; then (C) PT prepare jobs, by recorded `ord`.
Entry jobs (step 11) still come before unit jobs. A class-B unit is not moved when its count later
crosses the full bar (its verdict was given once; `EcoUnitCounters.cpp:79-82`). `waitTierIdle` (drain)
waits for classes A and B as for today's queue; class C is dropped, not drained (its jobs prepare for
first calls that, at exit, will not come).

**State machine** (tiering index 3.2): no new state for LB. The edge `Cold --(UnitState Published; hot by the
monitor after main ...)--> Queued` reads "hot by the monitor at the full bar, or at the low bar when
the run profile predicts the unit (JitRunProfile)".

### 8. Use (b): cached tier-1 objects before the unit is hot in this run

**Through LB (always, when LB is kept).** A predicted unit's tier job is today's `lowerHot`; with a
warm cache it hits its `HotUnit` entry and `publishHot` links it, typically milliseconds after the unit
reached the low bar. Nothing in 07's lookup changes but its trigger.

**Prepared tier-1 (PT; separately measured, removed if it misses its bar).** For a confident unit
(Design 4) that is tier-eligible and not yet called when the join happens:

- **Prepare job** (class C, on a tier thread when classes A and B are empty and prepared bytes are
  below `kProfilePreparedBytes` = 64 MiB): validates the candidate (builds its tier-0 unit module with
  the base facts and digests it, or takes the key from step 12's manifest, and compares with the
  record's unit key; a mismatch drops the candidate with no state change). Then, under the scheduler
  mutex, it moves `Cold -> Lowering` **only if** the unit's `TierState` is still `Cold` (the detector
  may have queued it meanwhile: then the candidate is dropped) and its `UnitState` is still
  `NotStarted`. It builds the tier-1 module (tier facts), looks up `HotUnit` (07's code) and on a miss
  lowers it at `kTierUpLevel`. When it ends `Lowered`: if the unit is still not published, the object
  is kept (`TierState::Prepared`, bytes counted); if the unit was published meanwhile, it goes to
  `Linking` as any tier job.
- **First call of a `Prepared` unit** (its demand item, whichever compile thread runs it): the item
  lowers (or takes the cache hit for) and publishes **tier 0** exactly as today (`linkAndPublish`:
  ledger definitions, swap facts, diagnostics, `code.csv` tier 0). Then, still inside the pause and
  before the unit is marked `Published`, as sync mode does (`EcoUnitScheduler.cpp:488-491`), it
  publishes the prepared object through the unchanged tier publication (`publishHotUnit` ->
  `publishHot`, FreshPages, `checkRelower` / `commitRelower`, slab reserve; then `cache->linked` for a
  miss's copy). The unit goes `Prepared -> Linking -> Hot`; its first call is released into tier-1 code.
  The tier-0 body exists (so its loop words, ledger, swap facts and breakpoints behave as for any
  tiered unit) but never runs, so its counter stays 0.
- **Thread rule.** In the product, `publishHot` runs only on compile thread 0 (R-A, HEAP_105). With
  speculation on, demand items run on thread 0 anyway. With speculation off (demand items on any
  compile thread, Current state 1.6), a non-zero thread does not publish the prepared object itself:
  it hands the unit to thread 0's tier link queue as an ordinary `Linking` unit and releases the call
  into tier 0 (PT degrades to "tier-up right after the first call").
- **Fallbacks:** a first call that finds the unit still `Queued` in class C or `Lowering` does not
  wait: tier 0 as today, and the job continues as an ordinary tier-up. A failed `publishHot` is a
  failed tier publication as today: `Abandoned`, the cache entry deleted unless the slab, its reserve
  or memory was the cause (07's rule), no second link (JITC_001 unchanged); the tier-0 publication
  already happened, so the call proceeds in tier 0.
- **Warnings and output.** Tier 0 prints its own diagnostics as today, and the tier-1 job clears its
  own (`EcoLazyEngine.cpp:2471`), so stderr is the same as a profile-off run's.
- **Gain and cost.** Against LB, PT saves the wait to the low bar and the tier queue for confident
  units; it costs a FreshPages padding per unit published this way (as every tier-up does) and the tier
  publication's time inside a pause (thread 0, mutator parked; about the cost of a cached tier-0 link).
  Estimated small on the self-compile (Acceptance).

**Why changing 07's rule is safe.** 07 restricted hot lookups to after the unit is hot in this run
because a pre-main hit would have nowhere to go, and an earlier run's prediction might select a stale
object. The first stays (nothing runs before `main`; `tierLookupsOpen_` unchanged). The second is
answered by Principle 1: the object is selected by a key this run computes from its own tier-1 module
(or by 12's manifest of the same program key and set id) and checked on every hit (pre-link check,
`hotObjectRefusal`), and published only by `publishHot` after the unit's tier-0 publication, with all
of its checks. A wrong prediction picks a correct object of a unit that turns out cold (waste, not
error).

### 9. Use (c): seeding and prefetch in last run's order (SD)

- **Seeding** (eco-run-jit plan 13 Design 10.3 (a)): at the join, when speculation is on, the engine maps
  `lastRunHeads(CodeUnit)` (the record as read at open, first-link order) to units through
  `plan_.index.byName`, drops heads that no longer exist, units already published and PT candidates,
  and passes the list **in record order** to `seedSpeculation`. Speculative threads take seeds first,
  under the quiet stop and both budgets. No validation: the job's own key decides hit or miss.
- Under the record's id collision (Current state 4.1), seeds may come from another program with the
  same stem; the waste is bounded by speculation's budgets (Risks).
- **Prefetch:** unchanged.
- Seeding does not depend on LB.

### 10. Threads, memory, cancellation, failures

- **Threads** (tiering index 3.3): the reader (signals blocked, lowered priority, LLVM Support only); the
  monitor builds snapshots and joins (rule 10 holds; it takes the cache's queue mutex inside
  `noteProfile` and the scheduler mutex in `profileJoined`, as it does for `requestTierUp`); the writer
  merges and writes. Low-bar flags are set by the monitor or the publishing thread. PT prepare jobs run
  on tier threads (raised nice) and never link; the prepared object's link is a normal tier publication
  on compile thread 0 (rule 1, R-A).
- **Memory admission:** LB's jobs are tier jobs (`kTierJobBytes`). PT jobs are admitted the same way
  and also need prepared bytes below `kProfilePreparedBytes`; prepared objects are dropped at exit.
  Profile buffers: at most 4 MiB read, one snapshot and one merged copy in the writer.
- **Slab:** every tier-1 link goes through `publishHot` and its `kTierSlabReserve`.
- **Cancellation and exit** (rule 8): `finishForExit` drops classes B and C with A, cancels PT jobs in
  `Lowering` like tier jobs, drops prepared objects (`Prepared -> Cancelled`, nothing linked or
  stored); the exit bound is unchanged. The monitor's last round builds no snapshot.
- **Failures** (3.4): reading, parsing, merging and writing never fail the run and print only under
  `--verbose` and in the cache report (`ECO_RUN_CACHE_REPORT`: `runprof-read`, `runprof-ignored
  <reason>`, `runprof-write`, `runprof-dropped`). An LLVM fatal error in a PT job's backend stage is
  absorbed like a tier job's; elsewhere 125 as for every lowering and link.

### 11. Switches, verbose, report, unit log, totals

- **`ECO_RUN_KEEP_PROFILE=off|record|on`** (shipped; no command-line flag, as `ECO_RUN_TIER_SWAP`,
  U13; named apart from plan 01's `ECO_RUN_TIER_PROFILE`): `off` neither reads nor writes; `record`
  writes only; `on` reads, uses the kept techniques and writes. Default **`off`** until the keep rule.
  A bad value fails before any work. Run-only through the `ECO_RUN_` prefix (`EcoRunCacheEnv.def`),
  correct because no object depends on it; JITC_001's run-only list gains it; the audit script
  (`check-run-cache-env.py`) covers it.
- **Test hosts only** (`ECO_RUN_TIER_TESTING`): `ECO_RUN_TIER_TEST_RUNPROF=<list of lb, sd, pt>`
  (techniques for the measurement arms; plain field `LoadOptions::runProfileUse`),
  `ECO_RUN_TIER_TEST_RUNPROF_FLUSH=1` (Design 5), `ECO_RUN_TIER_TEST_RUNPROF_WAIT=1` (the join waits
  on the monitor, at most 120 s, until every PT candidate is `Prepared`, dropped or terminal, before
  `main` returns its first demand: so the parity leg's PT path is deterministic), and
  `ECO_RUN_TIER_TEST_RUNPROF_TRUST=1` (Design 4), and (added 2026-12-21 for Open decision 11's
  measurement) `ECO_RUN_TIER_TEST_RUNPROF_LB_WITH_PROFILE=1` (`LoadOptions::runProfileLbWithTierProfile`:
  LB runs beside plan 01's tier-0 profile, bypassing `kTierProfileTurnsLowBarOff` for the run).
- **`--verbose`:** `eco-run: run profile: on (<r> records of <n> runs; joined at <ms> ms; <p>
  predicted, <c> prepare candidates, <s> units seeded)`, `eco-run: run profile: record`, or `eco-run:
  run profile: off (<reason>)` with `default`, `ECO_RUN_KEEP_PROFILE=off`, `no cache`, `tiering off`,
  `unreadable: <why>`.
- **Report rows** (prefixed `eco-run: `, out of the percentage base): `run profile` (records),
  `run profile low-bar tier-ups`, `run profile prepared units`, `run profile prepare jobs` (time,
  count), `run profile seeds`.
- **Unit log** (3.5 rules): `events.csv` first line gains `runprof=<off|record|on> runprof_runs=<n>
  runprof_records=<n> runprof_predicted=<n> runprof_candidates=<n> runprof_seeded=<n>`; new `tier`
  row outcome `prepared` for a PT-published unit; new file `runprof.csv` written with `hot.csv`:
  `unit,predicted,candidate,seeded,verdict,class,first_s,hot_s,tier_state`.
- **Totals:** `LazyTotals::{runProfRecords, runProfPredicted, runProfLowBarQueued,
  runProfCandidates, runProfPrepared, runProfPreparedPublished, runProfPreparedFailed, runProfSeeded,
  runProfSnapshots, runProfJoinNs}`.

### 12. Determinism and correctness

- Program output (stdout and stderr) must be identical with the profile off, recording, and on with
  each technique: mixed execution is correct at every instant (tiering index 3.2). **Every object produced in
  both runs is byte-identical** (unit log `objects.csv` hashes per unit and tier, compared on the
  objects both runs produced; the sets differ). With plan 01's profiling on, this holds for tier-0
  objects only (Design 13).
- **Parity leg `tier-runprof`** (target `run-jit-run-e2e-tier`): each program three times on one fresh
  cache directory. Passes 1 and 2: `ECO_RUN_KEEP_PROFILE=record ECO_RUN_TIER_HOT_MS=0
  ECO_RUN_TIER_TEST_RUNPROF_FLUSH=1` (forced: every eligible unit hot, recorded twice, so confident).
  Pass 3: `ECO_RUN_KEEP_PROFILE=on ECO_RUN_TIER_TEST_RUNPROF=lb,sd,pt ECO_RUN_TIER_TEST_RUNPROF_WAIT=1
  ECO_RUN_TIER_TEST_DRAIN=1`; outputs equal the AOT reference; per program pass 3 shows
  `runprof_predicted >= 1` and (PT kept) `runProfPreparedPublished >= 1`, or `tier_eligible=0` (exempt,
  listed). Pass 3 once more under `ECO_GC_WALK_CHECK=1` and once under the tiny nursery.

### 13. Plan 01 (branch hints, guarded inlining): format room and the rule when both are on

- **Format.** Plan 01 can add per-unit data without a version bump: fields of `u` lines or its own line kind
  (`e <unit key> ...`), ignored by older readers, keyed by the same unit key. Plan 01 leaves hysteresis
  and stored feedback to this plan (plan 01's Design 5 and Risks); if the user wants either, it is a later step
  that adds such lines; this plan does not design it.
- **The rule when both are on.** Under plan 01, a tier-1 object depends on its unit's tier-0 counts at the
  moment of its tier-up (quantised feedback, a point only above a minimum sample count, the feedback
  digest keyed, CGEN_112). Then LB (tier-up at a sixteenth of the counts) gives different feedback, so a
  different `HotUnit` key and object, and PT has no tier-0 counts at all. So **when plan 01's profiling form
  is not `None` in a run** (its `ECO_RUN_TIER_TEST_PROFILE` or `ECO_RUN_TIER_PROFILE` on), this plan
  uses **only recording and SD**; LB and PT are off for that run (`--verbose` says `run profile: on
  (lb, pt off: tier profile on)`). SD is unaffected: tier-0 keys do not depend on counts. Correctness
  never depends on this rule (every object is still made from this run's data and keyed); it keeps
  Principle 1 true and keeps plan 01's measurements clean. Open decision 11 offers a later combined design
  (keying both) instead.
- **Since user ruling U20 (2026-12-21)** plan 01's target profile is on by default in `eco-run`
  (`ECO_RUN_TIER_PROFILE=off|on`, default `on`, at base level 0 with tiering on), and its branch
  profile is removed. The rule above is kept exactly as it was, so **LB and PT are off in every
  default tiered run**. With `ECO_RUN_KEEP_PROFILE=on` a default run uses recording and SD only;
  LB needs `ECO_RUN_TIER_PROFILE=off`. The rule hangs on one constant,
  `kTierProfileTurnsLowBarOff` (`runtime/src/jit/EcoTiering.h`), read at the one check in
  `EcoLazyEngine.cpp`. A change after Open decision 11 is answered is therefore that constant, plus
  a key for LB-shaped feedback if both are kept. Pending the user's OD11 answer.
- Plan 01's earlier note that this plan depends on its P2 was corrected by the coordinator (neither
  plan depends on the other).

### 14. Interplay with step 12

- 12's warm path skips parse and pipeline; the profile needs neither. Unit keys come from 12's manifest
  at publication (12 A4 keeps `HeldCacheEntry::key` filled; **UNVERIFIED until 12 lands**, checked in
  02.0).
- 12's cached tier facts (S9) shorten early facts and PT jobs; 12's manifest gives PT's validation key
  without a module.
- 12's `program <key>` record line and this plan's reader both use the record parser
  (`decodeLastRunRecord` keeps 12's line kinds).
- 12's Non-goals bullet on cross-run prediction stays true of 12 and has a pointer to this plan
  (added by the coordinator, 2026-12-20; "Applied to the tiering index").

---

## Notes (02.0, re-verified against the code on 2026-12-21)

Tiering step 12 and plan 01 are built (uncommitted). Corrections to "Current state" and to names this
plan used:

- **Step 12's manifest fills the entry key.** `LazyEngine::manifestLookup`
  (`EcoLazyEngine.cpp`, the function around `manifest->find(...)`) sets `entry.key.digest` from the
  manifest before its lookup, and every computed key is recorded with `manifest->record`. So the key
  the run profile records at publication (`HeldCacheEntry::key` of the first object, in
  `publishHeldWith` after `cache->linked`) is the tier-0 entry key whether it came from the manifest
  or was computed. No new UNVERIFIED item.
- **Record line kinds.** `readRecord` accepted step 12's `program <hex>` line and `hot` entries
  (kind `HotUnit`); `decodeLastRunRecord` keeps both. The settle switch exists:
  `ECO_RUN_TIER_TEST_CACHE_SETTLE=1` (driver `finishRun`, `Cache::waitIdleForTest`), which now also
  waits for a pending profile snapshot.
- **`lastRunHeads` and seeding.** `lastRunHeads` re-read the record file on every call (so it could
  return this run's own lines: Current state 4.3 confirmed), and **nothing in the product called it
  or `seedSpeculation`**: only tests did. SD is therefore the first product caller of either.
- **Prefetch thread.** Started in `Cache::open` only when a record existed (`lstatAt` of the record
  path). It is now the cache's reader, started on every open.
- **Line numbers.** The `file:line` anchors of Current state predate step 12 and plan 01 and are off by
  60 to 800 lines throughout (`EcoRunCache.cpp` grew to 2,372 lines; `EcoLazyEngine.cpp` to about
  3,400). Functions are named below instead of lines: `Cache::open`, `prefetchMain` (now
  `readerMain`), `writerMain`, `writeRecord`, `cleanup`, `processExiting`, `LazyEngine::create` (the
  hot-monitor block and the over-listener), `publishHeldWith`, `markMainStarted`, `stopHotDetection`,
  `UnitScheduler::{requestTierUp, queueTierLocked, takeTier, tierTurn, wantTierPrepare,
  waitTierIdle, stopTieringLocked, finishForExit}`, `CountSource::poll`.
- **The monitor's afterPoll** was set only with lazy loop sites (`loopSites_`); it is now set when
  either loop sites or the run profile exist and calls both.
- **Plan 01's additions** (request fields, unit-log fields, `feedback=`/`profiling=` key lines,
  `profile.csv`, `feedback.txt`) do not touch this plan's format: the profile keys records by the
  tier-0 entry key, which already digests plan 01's request lines when its profiling is on; Design
  13's rule (LB off under `tierProfile != None`) is built as written.
- **Input path under `eco run`** (Design 3's open question): **not stable.** `eco run` writes the
  program to `eco-stuff/.../build/eco-run-<Root>-<pid>.mlir` (`Terminal/Make.elm`, the `Run` output)
  and passes `--delete-input`. The profile id therefore uses the input's canonical path only when
  eco-run is not given `--delete-input`, and falls back to the record's id (current directory and
  program name) otherwise, as Design 3 provided; the same-stem collision stays a named risk for
  `eco run`. A direct `eco-run <file>` uses the canonical path.
- **Events first line.** The run's records, runs and predictions are known only after the join, which
  comes after the unit log's first line is written. The first line carries `runprof=<mode>
  runprof_use=<list>` only; the counts are in `runprof.csv`'s first line (`# eco-run run profile v1
  runprof=... runprof_runs= runprof_records= runprof_predicted= runprof_seeded= runprof_snapshots=
  runprof_join_s=`), written with `hot.csv`.

### Open decisions: the choices taken for this implementation (each the plan's recommendation)

| OD | choice | note |
|---|---|---|
| 2 | not applied: the coordinator's instruction forbids switching anything on, so `on` uses nothing (`kRunProfileKeptUse = 0`) and the default stays `off` whatever the bars say; the decision record gives each bar's verdict for the user's ruling; no code is removed | a part whose keep rule says drop is reported, not removed |
| 3 | the coordinator's instruction replaced it: the JIT self-compile is the development benchmark (cold and warm), Hello the start-up row; one checkpoint of the eco-run script legs | |
| 4 | PT not built: LB was not kept | |
| 5 | never at exit (JITC_003); test hosts flush (`ECO_RUN_TIER_TEST_RUNPROF_FLUSH=1`) | |
| 6 | the tier-0 entry key | |
| 7 | divisor 16, window 8, one hot run predicts, settle 4 s, untuned | |
| 8 | seeds from the last-run record | |
| 9 | last writer wins | |
| 10 | fix B in profiled runs only (`UnitScheduler::profileJoined(prepareEarly)`), built with LB | needs the user's ruling to stay |
| 11 | Design 13's rule | user 2026-12-21: keep the rule, re-measure; re-measured (Open decisions, 11): recommend keep the rule |

## As built (2026-12-21)

Built by an agent on the coordinator's instructions, uncommitted, **every part default off**.
`ECO_RUN_KEEP_PROFILE` defaults to `off`; `on` uses `kRunProfileKeptUse`, which is empty (no technique
switched on: the coordinator's instruction, whatever the bars say), so in the product `on` records
and reads but changes nothing. The techniques run only in test
hosts (`ECO_RUN_TIER_TEST_RUNPROF`). Numbers: `benchmarks/jit-runtime-opt-02/results.md`.

Per step:

- **02.0** Notes above. Corrections: line anchors stale, `lastRunHeads` and `seedSpeculation` had no
  product caller, manifest fills the entry key, `eco run`'s input is not stable (profile id falls
  back to the record id under `--delete-input`).
- **02.1** `runtime/src/jit/EcoRunProfile.{h,cpp}`: the format of Design 3 (`eco-run-profile=1`,
  `section`, `u`, `end <BLAKE3>`), merge (mask shift, hot creates, seen updates, halving means,
  eviction), votes, head escaping, every bound and refusal. `RunProfile::section`/`records` are
  inline (ecoc links the engine without the cache library). Tests `test/jit/EcoRunProfileTest.cpp`
  (round trip, 15 refused files plus 1,000 random mutations, encoder fit with timing, merge and
  votes, switch parsing).
- **02.2** `EcoRunCache.{h,cpp}`: the prefetch thread became the reader, started on every open; it
  parses the record and the profile (owner-only, regular, bounded) before prefetching;
  `lastRunHeads` serves the record read at open (waits at most 2 s), fixing the read of this run's
  own record; the writer writes the record and profile only once the reader is done; snapshots
  merged with the profile read at open, written by tmp+rename, skipped when the bytes are equal;
  `processExiting` drops a pending snapshot; `.prof` clean-up (30 days, 32 newest, never the
  run's own); report events `runprof-read|ignored|write|write-failed|dropped`;
  `eco-run-cache-tool runprof` (smoke-tested by hand on one profile, no test); `UnitObjectCache::{runProfile, noteProfile}` with empty defaults.
  The five record tests named in 02.2 decode the record file; new cases `RecordReadAtOpen`,
  `ProfileReaderAsync`, `ProfileTwoRuns`, `ProfileRefusedFile`, `ProfileExitDrops`,
  `ProfileIdInput`, `ProfileCleanup`.
- **02.3** Engine recording (`EcoLazyEngine.cpp`, struct `RunProf`): per-unit key, publication
  order and first-call time captured at publication (`publishHeldWith`), verdict from the counting
  detector; snapshots on the hot monitor's `afterPoll` (first at 1 s after main, then every 2 s,
  skipped when nothing changed); `runprof.csv`, events first-line keys, `--verbose` line, report
  rows; test flush. Off reasons: `off`, `no cache`, `tiering off`.
- **02.4** Join on the monitor (never on the mutator; a late reader joins later); SD seeds the
  scheduler from the last-run record mapped to unit heads not yet published.
- **02.5** LB: `CountSource::setLowBar` (one atomic byte per unit), verdict at
  max(1, hotCalls/16), queued in a second, lower class (`UnitScheduler`); early facts from the join
  (fix B, OD10). Off with plan 01's `tierProfile != None` ("lb off: tier profile on") and without
  the counting detector.
- **02.6** PT **not built** (OD4: LB is not kept until the user rules; nothing is). `_WAIT` and the
  `prepared` outcome do not exist.
- **02.7/02.8** below; the held gates are not run.

Deviations from the plan text:

- `TierOptions::prepareEarly` is `UnitScheduler::profileJoined(bool prepareEarly)`.
- The events first line carries only `runprof=` and `runprof_use=`; the counts are in the first
  line of `runprof.csv` (the join comes after the first line is written).
- `runprof_predicted` counts predicted units **published in this run**, not the profile's votes.
- The JitRunProf cases are `recordsVerdicts`, `offModes` (covers no cache, tiering off, `off`),
  `lowBarTiersPredicted`, `lbOffUnderTierProfile`, `joinIsAsynchronous`, `seedsFromRecord`. Not
  written: `shortRunWritesNothing` (covered by the cache case `ProfileExitDrops` and the snapshot
  timer), `objectsUnchanged` (byte identity is not a test; Acceptance 2 was checked once by script, see Verification state),
  `lateReaderJoinsLater`, `seedSkipsPublishedAndMissing`, `editedUnitNotPredicted`, `fullBarFirst`
  (covered at scheduler level by `testTierClassesAThenB`), `contradictingProfileTiersNothingExtra`,
  `earlyFacts` (scheduler level: `testTierPrepareEarly`).
- **Tests were written together with the code, not shown red first**, against the plan's
  tests-first rule.
- `tier-runprof` parity leg: three passes (record forced with flush, again, then `on` with `lb,sd`
  without the drain, because the drain's "no unit tiered up" exit check fails unforced runs). All
  programs of the leg share one cache directory, so only 32 profiles survive clean-up: pass 3
  exercises a profile for at most 32 programs. The runner cannot check per-program predictions.

### Decision record (2026-12-21; machine Intel Xeon 6521P, 24 CPUs, 15 GiB, Docker; rows in the results file)

The development benchmark is the JIT self-compile (U18, as the coordinator applied it to this plan);
Hello is the start-up row; Bench jit-core ran once because bars 1 and 2 name it. One run per arm;
the self and Hello rows were taken before the shared measurement lock existed (another agent may have
shared the machine); the Bench pass ran under the lock.

- **Bar 1 (LB): met on the self-compile only.** Warm -2.9 % against T = 1.8 % (plan 01's recorded
  spread 0.9 %, confirmed by three off rows at 0.66 %); contra (Hello's profile) +0.6 %; RSS lower.
  Hello +1.6 % and Bench -0.48 % are inside their T (5 % and 1 %). By the plan's own text (Hello or
  Bench) it is not met.
- **Bar 2 (SD): met on the self-compile only.** -3.3 %, not worse on Hello (0.0 %) or Bench (+0.01 %).
- **LB and SD together: -1.4 %** on the self-compile, inside T and worse than either alone, which
  argues that one run per arm cannot separate these techniques from noise and from each other.
- **Bar 3** holds; **bar 4** holds (recording costs nothing visible); **bar 5**: PT not built.
- **Bar 6 / OD2:** the rule would switch `on` on by default; not applied. Nothing is switched on and
  nothing is removed: the user rules whether LB and/or SD are kept (`kRunProfileKeptUse`), whether
  `ECO_RUN_KEEP_PROFILE` gets a default other than `off`, whether OD10's early facts stay, and whether
  PT is built. A repeat of the self-compile rows under the lock would make the ruling safer.

### Verification state (2026-12-21)

Green: `run-eco-run-cache-test` (66/0, second run after a test race fixed in the test),
`JitRunProf` 6/6, `UnitScheduler` 51/51, `JitTier` 66/66, `JitCount` 21/21, `JitProfile` 36/36,
`JitSwap` 18/18, `JitSpec` 22/22, `check-run-cache-env.py`; quick `tier-runprof` parity leg 153/5
(the 5: "no current JIT-suite MLIR", environmental); `run-eco-run-tests` 167 passed, 2 failed
(`crash-parked-listed`, `crash-parked-listed-tier`: gdb cannot call into the inferior, "Couldn't
write extended state status", failing the same way in every plan-01 run). The legs `-tiered` (167/2), `-tier` (118/1) and `-tier-drain` (118/1)
fail only the same gdb case(s), run under the measurement lock. Outputs identical in every
measured row. **Closed in the verification round of 2026-12-21** (all under the measurement lock; results file,
"Verification round"):

- **Acceptance 2 holds on both workloads.** Across off, record and on (`lb,sd`), every tier-0,
  tier-1 and data object compared at the same run is byte-identical (self-compile 18,006 / 2,434 /
  data; Bench 5,582 / 388 / 52), every cache entry present in two modes' directories is identical
  (20,480 and 3,063), no object made under record or on has bytes off never made for that object,
  and loop entries keyed by (unit, loop) are identical where off made them too (22 and 55). Which
  loops get an entry depends on timing (off itself differs between its runs); those made only under
  record or on are not compared.
- **TSan:** `jit-scheduler-tsan` and `jit-tier-tsan` green on the final sources, with new run-profile
  cases (the join and low-bar requests in tier rounds; `count-lowbar`).
- **Suites re-run on the final binary:** `run-eco-run-cache-test` 66/0, `test --filter Jit` 261/261
  (JitRunProf included), `UnitScheduler` 51/51.
- **JIT E2E corpus** (`aot-e2e-runner --engine=eco-run --mlir-from=jit`, test host): off, then on
  cold, then on warm on one cache directory: 1,693 passed and the same 9 failed in each pass, all
  "no current JIT-suite MLIR". Only 32 programs could have read a profile in the warm pass (clean-up
  keeps 32 per directory).

**Not run:** the whole-corpus `tier-runprof` leg with walk check and tiny nursery, `stress`, `eco run`
through the launcher, the edited-compiler and 4-CPU rows, a repeat of the self-compile timings under
the lock, and `full` / `bootstrap` (the user's go). The JIT-suite MLIR of the 9 programs is written by
the JIT E2E cases of the unit test binary `build/test/test` (target `check`, or
`build/test/test --filter <stem>` per program); that is not the full gate, and it was not run.

## Implementation steps (tests first)

Scratch and logs under `/tmp/ecorun/jit-opt/02/` (the series index; tiering index Part 5). Builds `cmake --build build --target
<t>`; test programs with `--optimize` (plus `--debug` where they use `Debug.*`). Cadence: **U14 as
plan 12 applies it** (plan 12 line 1120, recorded in the tiering index Part 9 as a step-12 ruling, so Open decision 3
asks the user to confirm it for this plan): each step builds what changed and runs its own new tests plus the named
targeted extras once into a file; **one** checkpoint (after 02.5) runs the eco-run script legs; the
tier parity legs, TSan projects in full and the held gates run once, at the end (02.8). A step that adds
a technique ends with a short report (`/tmp/ecorun/jit-opt/02/reports/step02-<n>.md`: what was built, the
rows, the bar, kept or not), sent to the coordinator before the next technique starts.

**02.0. Re-read and confirm.** U15 is confirmed (Open decision 1). Wait for the answers to Open
decisions 3, 4 and 10. Re-read the files tiering step 12 and plan 01 changed:
`EcoLazyEngine.{h,cpp}`, `EcoRunCache.{h,cpp}`, `EcoUnitScheduler.{h,cpp}`, `EcoUnitCounters.{h,cpp}`,
`EcoHotSampler.h`, `EcoRunDriver.cpp`, `EcoTierTesting.h`. Record in a "Notes" section every name or
line that differs, whether 12's manifest fills the entry key, and whether `eco run` passes eco-run a
stable input path per program (Design 3). Check: the notes exist.

**02.1. The file library.** Tests first (`EcoRunProfileTest.cpp`, cases under Tests), red. Then
`EcoRunProfile.{h,cpp}`. Check: the cases green; a generated maximal file encodes within 4 MiB and its
decode time is printed.

**02.2. Reader, writer, record fix.** Tests first, red, including the **rewrites of the six cache tests
that watch this process's writer through `lastRunHeads`** (Current state 4.3): `LastRecordRoundTrip`,
`ChangedSettings`, `PrefetchStops`, `RecordFifo`, `HotRecordLines` wait for the record **file** to exist
and decode it with `decodeLastRunRecord` (the in-process `lastRunHeads` checks become checks on the
decoded file); their second-open checks (`c2->lastRunHeads(...)`, `:873`, `:1036`, `:1351-1352`) stay
as they are (they test read-at-open); new `RecordReadAtOpen`. Then the reader, `runProfile()`,
`decodeLastRunRecord`, the writer's skip-until-read rule, `noteProfile`, merge and write,
`environmentChanged` stop, `processExiting` drop, clean-up of `.prof` (age and count),
`eco-run-cache-tool runprof`, report lines; `EcoUnitCache.h` gains the two virtuals (fakes gain empty
overrides). Check: `run-eco-run-cache-test` green; `python3 test/scripts/check-run-cache-env.py <src>
<archives>` passes; the unchanged `run_cache_test.py` cases green.

**02.3. Recording (`ECO_RUN_KEEP_PROFILE=record`).** Tests first (`JitRunProf/recordsVerdicts`,
`shortRunWritesNothing`, `noCacheNoProfile`, `tieringOffNoProfile`, `objectsUnchanged`), red. Per-unit
atomics; the snapshot builder; the switch; `--verbose`, report rows, `runprof.csv`, first-line keys;
the test flush (and 12's settle switch if landed). Check: green; one Hello warm run with `record`:
snapshot build time printed. **Measure** `rec` (bar 4).

**02.4. Join and SD.** Tests first (`JitRunProf/joinIsAsynchronous`, `lateReaderJoinsLater`,
`seedsInRecordOrder`, `seedSkipsPublishedAndMissing`), red. The join on the monitor, `profileJoined`,
seeding. Check: green; `jit-scheduler-tsan` green. **Measure** `sd`; report; keep or remove by bar 2.

**02.5. LB and early facts.** Tests first: `UnitSchedulerTest` cases for the classes, `prepareEarly`
through `tierTurn`, the drain rule; a `CountSource` low-bar case (also under a test `hotCalls`);
`JitRunProf/predictedTierAtLowBar`, `editedUnitNotPredicted`, `fullBarFirst`,
`contradictingProfileTiersNothingExtra`, `earlyFacts`, `tierProfileTurnsLbOff`, red. Then the
implementation. Check: green; `jit-scheduler-tsan`, `jit-tier-tsan`; **checkpoint**: the eco-run script
legs (`run-eco-run-tests`, `-tiered`, `-tier`, `-tier-drain`) once. **Measure** `lb` (and `lb+sd`) and
`contra`; report; keep or remove by bars 1 and 3.

**02.6. PT (only after LB is kept and Open decision 4 says build it).** Tests first: scheduler cases
for `Prepared` (`preparedThenFirstCall`, `firstCallDuringLowering`, `publishedMeanwhileGoesLinking`,
`detectorQueuedDuringValidation`, `exitCancelsPrepared`, `preparedBudget`, `nonZeroThreadHandsToThread0`),
a `jit-scheduler-tsan` race of a first call against a prepare job's end, `JitRunProf/preparedPublishedInPause`,
`preparedPublishFailsStaysTier0`, `preparedUnderWalkCheck`, `preparedCounterZero`,
`preparedStderrUnchanged`, `validationMismatchStaysCold`, red. Then the implementation (the
manifest form only if 12's manifest exists). Check: green. **Measure** `pt`; report; keep or remove by
bar 5.

**02.7. Final measurement round** (Acceptance).

**02.8. Gates, invariants, docs.** Once, at the end: the parity legs of `run-jit-run-e2e-tier` including
`tier-runprof` (with walk check and tiny nursery), both TSan projects, the eco-run script legs, `stress`,
the JIT E2E corpus cold then warm on one cache directory with `ECO_RUN_KEEP_PROFILE=on` (today's failure
set), and `full` / `bootstrap` **on the user's explicit go only**. Then `kDefaultRunProfile`, invariants,
docs, the "As built" section.

---

## Tests

### Unit, file and cache library (`test/jit/EcoRunProfileTest.cpp`, `test/jit/EcoRunCacheTest.cpp`; target `run-eco-run-cache-test`)

| case | shows |
|---|---|
| `ProfileRoundTrip` | encode then decode gives the same records; unknown keys and line kinds ignored; field order free |
| `ProfileRefused` | wrong version, missing or wrong `end`, truncation, > 4 MiB, a section with 16,385 lines, a 1,025-byte head, bad hex, out-of-range numbers, a `hot` bit without `seen`: each "absent" with a reason; 1,000 random mutations never crash and never decode partly |
| `ProfileEncoderFits` | 4 sections of 16,384 records with 1 KiB heads encode to at most 4 MiB, evicting other sections first, then records in eviction order; the result decodes |
| `ProfileMergeVotes` | Design 4's table; no double count within a run; sections apart; fifth section evicts the oldest; the LB and PT votes, including the PT re-check cycle (two PT runs, then LB) |
| `ProfileFileRules` | symlink, directory, other owner (where possible), group write: absent; written files 0600, appear only by rename |
| `ProfileWriterNeverWaits` | `noteProfile` returns at once with the writer blocked; a second replaces the first; `processExiting` drops it; the writer skips record and profile writes while the reader is blocked by a hook and writes them afterwards, without waiting |
| `ProfileEnvironmentChanged` | after the keyed environment changes, no profile write |
| `ProfileSkipsEqualWrite` | equal snapshots give one write |
| `RecordReadAtOpen` | `lastRunHeads` returns the record parsed at open after this run's writer replaced the file (red before 02.2) |
| `ProfileCleanup` | `.prof` older than 30 days removed; beyond 32 files the oldest removed; other names kept |
| `ProfileRacingWriters` | two forked processes write 50 snapshots each: the file always decodes and ends equal to one process's last merge |
| the six rewritten record cases | as before, reading the decoded file for in-process checks (02.2) |

### Engine (`test/jit/JitRunProfTest.cpp`, suite `JitRunProf`, `build/test/test --filter JitRunProf`)

As `JitTierCache/*`: forked children, a small `llvm.func` program with one function per unit, tiering
on, the in-memory cache of `JitTierCacheTest.cpp` extended with `runProfile` / `noteProfile`,
`LoadOptions` plain fields only.

| case | shows |
|---|---|
| `recordsVerdicts` | loop unit hot, once-called unit seen (settle 0 in the test config), late unit none; unit keys equal the cache's `linked` keys |
| `shortRunWritesNothing`, `noCacheNoProfile`, `tieringOffNoProfile` | no snapshot / no reader use |
| `objectsUnchanged` | hashes of every object produced in both runs equal between `off`, `record`, `on` |
| `joinIsAsynchronous`, `lateReaderJoinsLater` | `markMainStarted` returns with the reader blocked; the join happens when it unblocks; units published before and after the join both get the low bar |
| `predictedTierAtLowBar` | predicted X queued at the low bar in class B; others at the full bar in class A |
| `fullBarFirst` | A before B |
| `editedUnitNotPredicted` | one function changed: that unit not predicted, the others are |
| `contradictingProfileTiersNothingExtra` | every unit predicted, each called once: no low-bar verdict, tier totals equal a profile-off run |
| `earlyFacts` | with a predicted record the facts build starts after the join with empty queues; without one it does not |
| `tierProfileTurnsLbOff` | with plan 01's profiling form set (if plan 01 landed; else skipped and listed): LB and PT off, SD on |
| `seedsInRecordOrder`, `seedSkipsPublishedAndMissing` | as named; none with speculation off |
| PT: `preparedPublishedInPause` | wait switch: the first call returns a `__eco_hot.` body; `code.csv` has the tier-0 rows then tier-1 rows; tier row outcome `prepared`; counter 0 |
| PT: `preparedPublishFailsStaysTier0` | a refused `publishHot` (a fake entry naming an unknown external): `Abandoned`, entry deleted, call runs tier 0, output unchanged |
| PT: `firstCallDuringLowering` | first call does not wait; the job ends as an ordinary tier-up |
| PT: `detectorQueuedDuringValidation` | the detector queues the unit while its candidate validates: the candidate is dropped, the tier-up proceeds once |
| PT: `preparedUnderWalkCheck` | `ECO_GC_WALK_CHECK=1`, 64 KiB nursery, deep allocating recursion through the unit: no walk failure |
| PT: `preparedStderrUnchanged` | a unit with a lowering warning: stderr equal with PT on and off |
| PT: `validationMismatchStaysCold`, `exitCancelsPrepared` | as named; the exit wait within today's bound |

### Scheduler (`test/jit/UnitSchedulerTest.cpp`, `test/jit-scheduler-tsan/`)

Classes A/B/C order; `prepareEarly` through `tierTurn`; drain waits for A and B, drops C; `Prepared`
edges; `profileJoined`; a first call racing a prepare job's end under TSan.

### E2E (`test/eco-run/run_cache_test.py`; `--tier-eco-run` for the test-host cases)

Cases hold whatever was stored (stores race exit), with the test flush where a profile must exist.

| case | shows |
|---|---|
| `runprof-record-and-use` | run 1 `record` + flush + `HOT_MS=0`, run 2 `on`: `run profile: on (<r> records ...)` with r > 0 and predicted > 0; outputs equal |
| `runprof-racing-processes` | three runs of one profile id at once: outputs equal; the file decodes (`eco-run-cache-tool runprof`) |
| `runprof-evict-while-running` | during a long run the profile is deleted, replaced by garbage, by a symlink: output unchanged; the next run reports `unreadable` for garbage and symlink and replaces the file at its next write |
| `runprof-corrupt` | wrong digest: ignored, reported |
| `runprof-off-switch` | `off`: no `runprof-*` report lines, mtime unchanged; a bad value fails before any work |
| `runprof-edit` | `CacheEditA` then `CacheEditB`: every recorded unit predicted but the edited one (`runprof.csv`) |
| `runprof-same-stem` | two programs named `main.mlir` in two directories, run from one cwd: two `.prof` files (or, if the input-path id is dropped in 02.0, the collision listed) |
| `runprof-no-cache` | `--no-cache`: `run profile: off (no cache)` |

### Existing suites that stay green

`run-eco-run-cache-test` (with the six rewritten cases), the run-cache environment audit (inside
`check`; run directly in 02.2), `run-eco-unit-digest-test`, `build/test/test --filter
'JitTierCache|JitTier|JitSpec|JitLazy|JitObjectEvents|UnitScheduler|JitCount|JitSwap'`, every
`run_cache_test.py` case (`racing-processes` and `evict-while-running` also with the profile on), the
eco-run script legs, `jit-scheduler-tsan`, `jit-tier-tsan`, step 10's parity legs, and (plan 01 landed)
plan 01's `JitProfile` suite and `tier-profile` case.

---

## Acceptance criteria and measurement

### Rules

- **Measure once against a recorded baseline** (the user's standing rule, Dec 4; U7): in each session
  the baseline row (`base`) is recorded once with the frozen binary, then each arm once. No alternating
  A/B reruns. Thresholds use the spread **recorded** for that workload (the decision record's for the
  self-compile: 90.0 to 90.8 s over three runs, 0.8 s; for Hello and Bench, the spread plan 12 or step
  10 recorded, else one extra baseline run at the start of the session, recorded as the spread).
- **Every row names the machine:** CPU model, CPU count, RAM, container or host, and the quiet-gate
  reading. Numbers from another machine are never compared with these (the anchors of Current state 7
  are context, not baselines).
- Outputs checked in every row; nothing in `local-dev/`; scratch under `/tmp/ecorun/jit-opt/02/`.
- Constants are **not tuned** in this plan (tiering index Part 5 tunes constants only on Bench and Hello; the
  self-compile is evaluation). The divisor 16 and the vote rules are provisional values, measured once.

### The benchmarks

**Development benchmark: the Hello build, warm** (plan 12's discipline; U11 chose it for step 12 and
Open decision 3 asks whether it holds for this plan), plus **Bench jit-core warm** (where LB can matter:
long-running workloads whose hot units are known). Both under `eco-run --optimize --cache-dir=<D>
--program-name=<fixed>` from **one fixed directory**, with `<D>` filled by two `record` runs and the
`.prof` and `.run` files restored from saved copies before every row (so every arm sees the same
profile). Arms on `eco-run-tiertest` with `ECO_RUN_TIER_TEST_RUNPROF`:

| arm | settings |
|---|---|
| `base` | `ECO_RUN_KEEP_PROFILE=off` |
| `rec` | `record` |
| `sd` | `on`, `sd` |
| `lb` | `on`, `lb` (and `lb,sd` if SD kept) |
| `pt` | `on`, kept set plus `pt` |
| `contra` | `on`, kept set, with another program's profile restored under this program's id (Hello gets the self-compile's; each Bench workload another workload's) |

Bench workloads that end within 1 s of `main` record nothing and are listed.

**Evaluation round** (02.7, frozen binary, once per arm): the **optimized self-compile warm** (`base`,
kept set, `contra` with the Hello profile, `-O2` warm as the bound); an **edited compiler** (compiler
MLIR built from sources with one function body changed, warm, with the unedited compiler's profile:
partial staleness, and the fraction of unit keys that survive, **UNVERIFIED** today); the self-compile
on 4 CPUs (`taskset -c 0-3`, `base` against kept set); `eco run` building Hello through the launcher
(once, `on`). Recorded per row: wall, CPU, peak RSS, time to `main`, join time, `--verbose` lines,
units tiered, tier queue wait, tier lowering time, tier hits, first tier-1 code at, lazy pauses, the
report rows, `du` of `<D>`. Precision and recall of predictions against `base`'s verdicts from
`runprof.csv` (untimed rows), reported.

### Decision bars (written before measuring)

`T(w)` = max(1 %, 2 x recorded spread of workload w).

1. **LB is kept** iff on Bench jit-core warm the geomean of `lb` is at least `T` better than `base`, or
   Hello warm `lb` at least `T` better, and `contra` is not worse than `base` by more than `T` on either,
   and peak RSS within `base + 256 MiB`.
2. **SD is kept** iff `sd` (or `lb,sd` against `lb`) is at least `T` better on Hello warm or Bench, and
   not worse than `T` on the other.
3. **No kept technique regresses the evaluation round:** no row worse than its `base` by more than
   `T` (a miss removes the technique that row isolates, or is reported to the user, who rules).
4. **Recording cost:** `rec` not worse than `base` by more than `T` on both workloads; else recording is
   tied to `on` only, and the row is reported.
5. **PT is kept** iff `pt` is at least `T` better than the best kept arm on Hello or Bench, every PT
   test and the `tier-runprof` leg are green; else PT is removed.
6. **Default:** `kDefaultRunProfile = On` iff bar 1 or 2 kept a technique and bars 3 and 4 hold;
   otherwise the user chooses (Open decision 2).

**Expected and inconclusive outcomes** (estimates, not measurements): the self-compile's gap to `-O2`
warm is 2.5 s, against a recorded spread of 0.8 s (2 x spread = 1.6 s), so any gain there is probably
**inconclusive** with one run per arm; that is why the self-compile is evaluation only and bars 1, 2
and 5 are judged on Hello and Bench. If every development row is inside `T`, the outcome is
"inconclusive": no technique becomes default-on, and the user decides between keeping the code off and
removal (Open decision 2). Hello tiers only 34 units, so LB may show nothing there; Bench is where LB can
move a geomean.

### Acceptance

1. Every bar evaluated and recorded with its rows and machine; every kept technique's tests green;
   every dropped technique removed.
2. Every object produced in both runs byte-identical across `off`, `record`, `on` (with plan 01's
   switches off); AOT hashes unchanged.
3. `tier-runprof` green (walk check, tiny nursery); the JIT E2E corpus cold then warm with
   `ECO_RUN_KEEP_PROFILE=on` has today's failure set.
4. JITC_007 added, the rows below amended, six fields each where new (`awk -F';'` check).
5. `docs/eco-run.md`, `docs/options.md`, `design_docs/theory/backend/native-drivers.md` updated.
6. The held gates (full, bootstrap, Gate B2, static musl, other platforms) run on the user's go or are
   listed in `remaining` with `status: partial`.

---

## Invariants and documentation

**New row (six fields, no `;` inside a field):**

```
JITC_007;Runtime;JitRunProfile;enforced;ECO-RUN RUN PROFILE (plans/jit-runtime-opt-02-cached-profiles.md). With the object cache open and tiering on and ECO_RUN_KEEP_PROFILE record or on eco-run keeps one file per profile id (the current directory and --program-name and the input's canonical path) at <cache dir>/v1/last/<profile id>.prof: per engine key at most kProfileSectionsMax sections and in each at most kProfileRecordsMax records keyed by a unit's tier-0 entry key (JitCache) with 8-run seen and hot masks and the mean first-call ordinal and first-call and hot times. The encoder keeps every file within kProfileMaxBytes and its other bounds. The file is read once per run by the cache's reader thread (opened relative to the cache directory without following symlinks and without blocking as a regular file of the effective user without group or other write and within its bounds with a BLAKE3 end line) and any other file is no profile for the run. Nothing before main waits for it: the engine joins it on the monitor thread after main once the reader is done. It is written only by the cache's writer as a temporary file renamed into place from the run's latest snapshot merged into the profile as read at the run's start (last writer wins between processes and no lock is shared) and never at exit (a queued write is dropped like a store and the monitor builds no snapshot at exit) and not after the keyed environment changed. Snapshots are built on the monitor thread from per-unit atomics without the scheduler's lock. The profile never supplies a key or an object or a fact: every lookup key is computed by the run from its own module (or taken from the program cache's manifest of the same program key and set id JitUnitManifest) so with the tier-0 profiling form None every object produced is the same with the profile off or on and outputs are the same. A predicted unit (hot in the window and in at least half of the runs that judged it) is queued when its tier-0 counter reaches a sixteenth of the detector's threshold in a queue class after the full-bar verdicts (JitTierScheduling) and a run with a predicted record builds the kTierUpLevel split facts from the join on. With the tier-0 profiling form not None (JitUnitProfile) predicted units keep the full threshold. Speculative threads are seeded at the join with the last-run record's code heads in first-link order as read at the cache's opening. Reading or writing or parsing the profile never fails the run. ECO_RUN_KEEP_PROFILE is run-only.;runtime/src/jit/EcoRunProfile.cpp, runtime/src/jit/EcoRunCache.cpp, runtime/src/jit/EcoLazyEngine.cpp, runtime/src/jit/EcoUnitScheduler.cpp, runtime/src/jit/EcoUnitCounters.cpp, test/jit/EcoRunProfileTest.cpp, test/jit/JitRunProfTest.cpp, test/eco-run/run_cache_test.py
```

If PT is kept, JITC_007 gains (before "Reading or writing"): "A confident unit (predicted and hot in at
least two runs of the window and in one of its last two) not yet called at the join may get a prepare
job on a tier thread after the detector's and the low bar's jobs (validated by its tier-0 key first,
else dropped, and started only while its tier state is Cold) whose tier-1 object is kept within
kProfilePreparedBytes and published by publishHot on compile thread 0 inside the unit's first demand
pause right after its tier-0 publication and before the unit is marked Published (else as an ordinary
tier-up)."

**Amended rows** (texts written against the rows as they are when 02.8 runs):

| row | change |
|---|---|
| HEAP_106 `JitTierScheduling` | "moves to Queued only while its unit state is Published (when the sampler's monitor finds it hot after main, or ...)" gains "or when its counter reaches the low bar and the run profile predicts it (JitRunProfile)"; "The queue is FIFO by the time a unit became hot" becomes "Tier threads take full-bar verdicts first, then low-bar verdicts, each FIFO by verdict time, then (PT) prepare jobs by recorded first-call order"; the facts sentence gains "or, in a run whose profile predicts a unit, from the profile's join on"; the drain waits for full-bar and low-bar jobs and drops prepare jobs; PT only: `Prepared`, its edges and its exit rule |
| JITC_001 `JitCache` | the sentence "A hot entry is looked up only in its unit's tier job (lowerHot) after main started and after the unit became hot in this run: no cached tier-1 object is used or prefetched into code on the strength of an earlier run." becomes "A hot entry is looked up only after main started: in a tier job of a unit hot in this run or predicted hot by the run profile (JitRunProfile) or (PT) in a prepare job of a confident unit. Its key is always computed from this run's tier-1 unit module or taken from the manifest of the same program key and set id, so the profile decides when a lookup happens and never what is looked up. A hot object is linked only by publishHot after its unit's tier-0 publication."; the run-only list gains ECO_RUN_KEEP_PROFILE; the "no second link" sentence is unchanged |
| JITC_003 `JitCache` | after the writer sentence: "The writer also writes the run profile (JitRunProfile) as a temporary file renamed into place and never at exit, and skips writing the last-run record and the profile until the reader parsed them (it never waits for the reader)." |
| CGEN_108 `JitUnitCounters` | "The monitor thread reads it with a relaxed load." gains "and compares it with the detector's threshold, or with a sixteenth of it for a unit the run profile predicts (JitRunProfile)" |
| SYS_009 `EcoRunHostContract` | the run profile's read, parse, merge and write never end a run or change its status |
| HEAP_105 `JitHotPublication` (PT only) | "publishHot runs on any thread but the mutator (in the product only compile thread 0 ...)" gains "including inside a unit's first demand pause right after its tier-0 publication (JitRunProfile; the test build's sync mode does the same)" |

CGEN_106, CGEN_107 and HEAP_108 need no change: PT never makes a tier-1 object a unit's first link.

**Docs.** `docs/eco-run.md`: a section "Run profiles" (what is kept, where, `ECO_RUN_KEEP_PROFILE`,
that it needs the cache, never changes output, how to delete it); the cache section names `.prof` files
and their count cap; `docs/options.md`: `ECO_RUN_KEEP_PROFILE`; `native-drivers.md`: one paragraph
beside the tiering paragraph. Tiering plans 07 and 12 and eco-run-jit plan 13 are not edited by this plan;
the pointers in 07 and 12 were added by the coordinator ("Applied to the tiering index").

---

## Risks and fallbacks

| risk | how it shows | what to do |
|---|---|---|
| the profile confirms itself | precision against `base` falls over runs | LB's low bar is the honest verdict; PT's re-check cycle; precision reported in every evaluation row; a precision below 0.5 is reported to the user (the divisor is not tuned here) |
| a contradicting profile (another input) | `contra` rows | bar 1's limit; under LB the cost is only earlier tier-ups of units that reach the low bar |
| LB brings 09's queue backup back (a burst of low-bar verdicts) | tier queue wait, units tiered > 1.2 x `base` | class A first; reported as a finding against 09's; LB removed if bar 3 fails |
| late-hot units counted `seen` (hot after the last snapshot) | units that flip in and out of the prediction | the half-of-runs vote; `kProfileSettle`; reported via `runprof.csv` |
| unit keys change widely on an edit | the edited-compiler row | accepted, reported with the surviving fraction |
| every `eco-run` rebuild drops all records | development churn | accepted as for the object cache; Open decision 6 |
| two programs with the same stem from one directory | shared `.run` (seeds from the other program; prefetch of foreign entries) | the profile id adds the input path; the record's id is unchanged (pre-existing), its waste bounded by speculation's budgets and prefetch's 2 s |
| `.prof` and `.run` files outside the 1 GiB cap | disk use | `.prof`: 32 files x 4 MiB at most; `.run`: as today (30-day rule) |
| early facts cost 1.4 s CPU and 160 MiB admission in profiled runs that tier nothing | profiled short runs | only with a predicted record; Open decision 10 |
| plan 01's feedback makes LB and PT change tier-1 objects | plan 01's switches on | Design 13's rule: LB and PT off when plan 01's profiling is on |
| PT's in-pause tier publication lengthens first-call pauses | pause time per PT unit | measured (`runprof` report rows); PT removed by bar 5 or 3 |
| a reader that finishes late (huge record, slow disk) | late join | no wait; `--verbose` join time; parse the profile before the record if seen |
| the profile file grows with dead sections | size | encoder bounds, aging, clean-up |

## Removal list (if a part is not kept)

- **Everything:** `EcoRunProfile.{h,cpp}`, `EcoRunProfileTest.cpp`, `JitRunProfTest.cpp`, the `runprof-*`
  cases, the parity leg `tier-runprof`, `ECO_RUN_KEEP_PROFILE` and the test-host variables, the two
  `UnitObjectCache` virtuals and their fakes' overrides, the snapshot builder, the join,
  `profileJoined`, `eco-run-cache-tool runprof`, the report rows, `runprof.csv` and the first-line keys,
  the `.prof` clean-up, JITC_007 and the amendments, the docs. **Kept even then:** the record read at
  open, `decodeLastRunRecord`, the writer's skip-until-read rule, `RecordReadAtOpen` and the six
  rewritten cache tests (a defect fix of Current state 4.3).
- **SD alone:** the seeding call in the join and its tests.
- **LB alone:** `CountSource::setLowBar`, the join's low-bar part, class B (and C without PT),
  `prepareEarly` and the `tierTurn` change, their tests; HEAP_106 and CGEN_108 amendments.
- **PT alone:** `TierState::Prepared`, class C, the prepare job, the first-call tier publication, the
  manifest form, `ECO_RUN_TIER_TEST_RUNPROF_WAIT` and `_TRUST`, the PT tests, the PT parts of HEAP_106,
  JITC_001, JITC_007, HEAP_105.

## Contract changes

To be applied to the tiering index (Part 3, the contract this series keeps) in the same change that
lands each part:

- 3.1 names: `EcoRunProfile.{h,cpp}` and its functions; `decodeLastRunRecord`;
  `UnitObjectCache::{runProfile, noteProfile}`; `CountSource::setLowBar`; `TierOptions::prepareEarly`;
  `UnitScheduler::profileJoined`; `LoadOptions::runProfileUse`; the constants of Design 3-8
  (`kProfileLowBarDivisor` in `EcoTiering.h`); the switches and `--verbose` form of Design 11; totals and
  report rows; `eco-run-cache-tool runprof`.
- 3.2: the low-bar wording of the `Cold -> Queued` edge; PT's edges `Cold --(validated candidate, tier
  state Cold, UnitState NotStarted, a tier thread takes it)--> Lowering`, `Lowering --(lowered, unit not
  yet Published)--> Prepared`, `Prepared --(first call, after its tier-0 publication, on thread 0)-->
  Linking --> Hot`, `Prepared --(first call on another thread)--> Linking` (thread 0's link queue),
  `Prepared --(finishForExit)--> Cancelled`.
- 3.3 rule 4: the three classes; rule 12: facts "when the queue first holds a unit, or from the profile's
  join on in a run whose profile predicts a unit" (`tierTurn` and `wantTierPrepare`); the drain.
- 3.5: the `events.csv` first-line keys, the `tier` outcome `prepared`, the file `runprof.csv`.
- 3.6: the last bullet gains the profile triggers of JITC_001 as amended.
- 3.7: JITC_007 `JitRunProfile`, reserved (owner jit-runtime-opt 02; also in the series index).
- 3.8: `ECO_RUN_TIER_TEST_RUNPROF`, `_FLUSH`, `_WAIT`, `_TRUST` (test hosts only).

## Open decisions for the user

1. **U15 (the scope change): decided.** Confirmed by the user on 2026-12-20: "Confirm U15, profiles
   between runs are in scope". Hotness and first-call order may be kept between runs, keyed by unit
   content, used only to choose when and in which order units are looked up, lowered, linked and
   tiered, never the bytes of any object.
2. **Default when bar 6 does not set it** (incl. an inconclusive outcome): `off` with the code kept,
   `record` by default, or removal. *Recommendation:* remove what misses its bar; `record` only if bar
   4 holds and a technique was kept.
3. **Benchmark and cadence:** development on Hello warm and Bench jit-core warm, the self-compile only
   in the evaluation round, one run per arm against a recorded baseline, U14's cadence (one checkpoint)
   as plan 12 applies it. U11 and U14 were step-12 rulings: does the user apply them to this plan?
   *Recommendation: yes.*
4. **Build PT at all?** It adds a state and an in-pause tier publication for a gain the estimates put
   below LB's. *Recommendation:* build it only after LB is kept, and only if LB's rows leave a visible
   gap (Hello or Bench) between first call and tier-1 code.
5. **Exit flush:** keep "never at exit" (JITC_003), or a bounded flush at exit. *Recommendation:* keep.
6. **Record key:** the tier-0 entry key (dies with every `eco-run` rebuild) or the bare content digest
   plus request lines. *Recommendation:* entry key.
7. **Constants:** divisor 16, window 8, one hot run to predict, PT's two runs and last-two rule, settle
   4 s. *Recommendation:* as given, untuned in this plan.
8. **Seeding source:** the last-run record (chosen) or the profile. *Recommendation:* the record.
9. **Racing writers:** last writer wins (chosen) or re-read and merge before each write.
   *Recommendation:* last writer wins.
10. **Early tier facts (decision record 7.4, not ruled):** fix B limited to profiled runs (this plan), or
    wait for the user's 7.4 ruling (fix A recommended there), or none. *Recommendation:* fix B only in
    profiled runs; if the user rules fix A for all runs, LB drops its own early-facts part.
11. **Plan 01 together with LB/PT:** keep Design 13's rule (LB and PT off when plan 01's profiling is on), or
    plan a later step that keys both. *Recommendation:* the rule now; a combined design only if both
    plans' techniques are kept.

    **User ruling (2026-12-21):** "Keep the rule for now, and re-measure LB on/off with P4 to base the
    decision on measurements."

    **OD11 measurements (2026-12-21; machine Intel Xeon 6521P, 24 CPUs, 15 GiB, Docker; rows in
    `benchmarks/jit-runtime-opt-02/results.md`, section "OD11 measurements (2026-12-21)").** A test-host
    override was added for the measurement, `ECO_RUN_TIER_TEST_RUNPROF_LB_WITH_PROFILE=1`
    (`LoadOptions::runProfileLbWithTierProfile`, test `JitRunProf/lbWithTierProfileOverride`); the
    product rule (`kTierProfileTurnsLowBarOff = true`) is unchanged. One run per arm, self-compile warm
    unless named:
    - LB added under P4 (B vs A, `lb,sd` with the override against the rule's SD-only): **-4.6 %**
      against the mean of A and its noise run (-6.2 % / -3.0 % against each); LB alone under P4 (B-lb vs
      E) -1.1 %; Hello B vs A +1.8 %.
    - Without P4: LB alone -3.7 % (D-lb vs C), LB added to SD -2.0 %. SD shows nothing (+0.2 % with P4,
      -0.8 % without).
    - **The session's noise run of A differs by 3.4 %** (plan 02's recorded spread 0.66 to 0.9 %), so
      T(self) = 6.8 % and every LB delta is **inconclusive by R-H**; Hello is inside its T (5 %).
    - Cost of LB with P4: low-bar units read their feedback at a sixteenth of the counts, so 9 fewer
      units get feedback (303 against 312) and about 21 feedback digests differ from the fill run's,
      missing the cache and being lowered again (tier-1 hits 2286 against 2305, tier lowering 1.37 s
      against 0.76 s, on the tier threads). Outputs identical in every row.
    - Known module-load wait: present in every warm row (4 waits, 12 to 14 s of tier-thread waiting); LB
      rows wait about 1 s more. On Hello, A tiered nothing (the U20 head-of-line block) while B tiered 34
      units; one row each, wall time equal within T.

    **Recommendation: keep the rule.** LB with P4 is not shown to pay: every LB pair points the same way
    (-1.1 % to -4.6 % on the self-compile) but none clears this session's noise, Hello does not move,
    and LB costs P4 feedback quality and tier-1 cache hits (the key divergence Design 13 was written
    for). Not "drop LB": its direction is consistent with and without P4, and it is off by default
    anyway. Not "let both run": that would make low-bar feedback the product's and needs either a
    clear win or the combined keyed design (feedback stable at the low bar). A repeat with three runs
    per arm under the lock (B vs A, plus Bench jit-core) would settle the direction if the user wants
    the question reopened. Nothing changed in the product.

## UNVERIFIED (facts this plan could not check)

- ~~Step 12's manifest path filling `HeldCacheEntry::key` ...~~ Checked 2026-12-21: built, and the
  manifest fills the key (Notes).
- ~~Whether `eco run` gives eco-run a stable input path per program (Design 3's profile id).~~ Checked
  2026-12-21: it does not (Notes); the profile id falls back to the record's.
- Profile size, decode time and snapshot build time (estimates; timed in 02.1 and 02.3).
- What fraction of unit keys survives a one-function edit of the compiler.
- Any gain of LB, SD or PT, and whether LB brings a tier-queue backup like 09's lower global bars.
- The machine of the decision record's anchors beyond "a quiet 12-CPU machine".
- The cost of a tier publication inside a pause on the product path (sync mode is tested, not timed
  as a product path).
- Plan 01's final names and rows: the names quoted are from its corrected 2026-12-20 text.
- Literature figures as quoted in `design_docs/jit-literature-review.md` sections 2.1, 3.3, 3.4.

---

## Applied to the tiering index (2026-12-20)

U15 was confirmed by the user on 2026-12-20, and the coordinator applied what this plan asked of
`plans/eco-run-tiering.md` (then as step 14):

- **Part 1, Non-goals:** the bullet "Profile data kept between runs (hotness is static and in-run only
  ...)" is replaced by "Profile-guided code from an earlier run (branch weights, inlining or any other
  change to what an object contains ...)", which names this plan: since U15 a run profile is kept
  between runs and used only to choose when and in which order units are looked up, lowered, linked and
  tiered; a cached tier-1 object is used after `main` only, once its unit is hot in this run or
  predicted hot; its key is always computed by this run (JITC_001, JitRunProfile); plan 01's in-run
  feedback is not affected; the prepared-set cache (tiering step 12) is not profile data.
- **3.6, last bullet:** from this plan on (U15), a tier job also runs for a unit the run profile
  predicts once it reaches the low bar, and (PT) a prepare job looks a hot entry up for a confident
  unit; the key rule is unchanged.
- **3.7:** JITC_007 `JitRunProfile` reserved, owner jit-runtime-opt 02 (U15 confirmed).
- **Part 9:** the row U15, marked confirmed with the user's words; U17 records the move to this series.
- **Pointers in tiering plans 07 and 12:** step 07's Non-goals ("Any change to *when* units tier") and
  step 12's Non-goals ("Cross-run hotness prediction stays forbidden", for step 12) name this plan as
  the one that adds prediction under U15.
- **Part 2:** no row for this plan; a "Moved" note (U17) points to the series index.
- **Plan 01's** note that this plan depends on its P2 is corrected: neither plan depends on the other
  (Design 13 here).

Moved to the series index (`plans/jit-runtime-opt.md`) instead of the tiering index: this plan's row,
the dependency and merge order (after tiering step 12; plans 01 and 02 in either order, the second
re-reading the files the first changed), the hand-off reading list, and the summary of the cross-run
risks (a self-confirming profile, a contradicting profile, LB's queue burst; full rows in Risks
above).

---

## Adversarial review (2026-12-20)

An independent review raised 26 findings. Each was checked in the code or the plans before acting.

| # | finding | outcome |
|---|---|---|
| 1 | names and files collide with plan 01 (then step 13); wrong path for it; its independence stated loosely | **Fixed.** Verified in plan 01 (lines 125-126, 750, 905, 966 of its draft): it owns `ECO_RUN_TIER_TEST_PROFILE`, `ECO_RUN_TIER_PROFILE`, `JitProfileTest.cpp` / `JitProfile`, `profile.csv`, `tier-profile`. Renamed here: `ECO_RUN_KEEP_PROFILE`, `ECO_RUN_TIER_TEST_RUNPROF*`, `JitRunProfTest.cpp` / `JitRunProf`, `runprof.csv`, `tier-runprof`, `runprof-*` cases, `runprof=` first-line keys, `run profile` report rows. Path corrected; dependency stated as "not plan 01", with Design 13 giving the format room and the both-on rule. |
| 2 | publishing a tier-1 object as a unit's first link is unsound (ledger commit as definitions, swap facts, no tier-0 fallback after a traced failure, warnings lost) | **Fixed.** Verified: `ledger_.commit` at `EcoLazyEngine.cpp:1661` against `checkRelower` / `commitRelower` at `:1854`, `:1896`; swap facts `:1664-1670`; relower failure `:1040-1050`; diagnostics cleared `:2471`. `publishFirstHot` dropped. PT now publishes tier 0 normally, then the prepared object through the unchanged `publishHot` in the same pause before `Published`, as sync mode does (`EcoUnitScheduler.cpp:488-491`, `runTierSync` `:1223`). CGEN_106 and HEAP_108 amendments dropped; HEAP_105 gains one clause; JITC_001's "no second link" unchanged. |
| 3 | plan 01's feedback breaks "objects identical" and PT | **Fixed.** Verified in plan 01's CGEN_112 text (line 1079 of its draft: feedback keyed, points only above a minimum sample count). Design 13 now states the rule: with plan 01's profiling form not `None`, LB and PT are off, recording and SD stay; Principle 1, JITC_007 and Acceptance 2 are conditional on it; Open decision 11. |
| 4 | the `lastRunHeads` change breaks six cache tests | **Fixed.** Verified at `EcoRunCacheTest.cpp:864-873, 886, 904, 1024, 1036, 1337-1352`. Step 02.2 rewrites the in-process checks to decode the record file with the new pure `decodeLastRunRecord` (no test hook); second-open checks stay. |
| 5 | "never what is linked" overstates | **Fixed.** Goal, Principle 1, Non-goals and Acceptance 2 now say "never the bytes of any object"; the linked set, ledger contents and timing change. |
| 6 | `markMainStarted` waiting up to 100 ms delays `main` | **Fixed.** The join is asynchronous on the monitor's `afterPoll` once main started and the reader is done; seeding, early facts and PT candidates follow the join (Design 6); tests `joinIsAsynchronous`, `lateReaderJoinsLater`. |
| 7 | the size bounds are inconsistent; a writer could produce a refused file | **Fixed.** The encoder enforces every bound and evicts until within 4 MiB (Design 3); test `ProfileEncoderFits`. |
| 8 | early facts need a `tierTurn` change; fix B is unruled | **Fixed.** Verified `tierTurn` returns at `EcoUnitScheduler.cpp:1092-1093`. The change is named (Design 7, Contract changes); Open decision 10 asks about decision record 7.4. |
| 9 | the measurement breaks tiering-series rules and the user's rule; machine not named; bar 1 likely undecidable; 09's finding not discussed | **Fixed.** Verified: 90.0-90.8 s spread (decision record line 97), "quiet 12-CPU machine" (line 23), 09's note at `EcoTiering.h:178-187`. Development moves to Hello and Bench jit-core; the self-compile is evaluation only; one run per arm against a recorded baseline; every row names CPU model, count, RAM, container or host; no constant tuned; the self-compile's gain is marked probably inconclusive and the consequence stated; 09's finding discussed (Design 7, Risks); Open decision 3 asks whether U11 and U14 apply. |
| 10 | the parity leg cannot reach PT; drain behaviour for the new classes undefined | **Fixed.** Two recording passes make units confident, and `ECO_RUN_TIER_TEST_RUNPROF_TRUST` lets engine tests skip the vote; the drain waits for classes A and B and drops C (Design 7, verified against `waitTierIdle`, `EcoUnitScheduler.cpp:1014-1022`). |
| 11 | "R2" meant both a technique and a step | **Fixed.** Techniques are LB, SD, PT; steps are 02.0-02.8 (numbered 02.0-02.8 before U17). |
| 12 | per-stage cadence exceeds U14 | **Fixed.** U14 applied as plan 12 does: one checkpoint after 02.5, parity legs and full TSan at the end; Open decision 3 asks the user to confirm it for this plan. |
| 13 | program-id collisions; profiles outside the disk cap | **Fixed.** Verified `EcoRunDriver.cpp:728-729` and `evictToCap` counting only `.o` (`EcoRunCache.cpp:1155-1185`). The profile id adds the input's canonical path (stability under `eco run` UNVERIFIED, checked in 02.0); at most 32 `.prof` files; both named in Risks; test `runprof-same-stem`. |
| 14 | `kProfileSettle` had no value | **Fixed.** 4 s, with the reason (Design 2). |
| 15 | the PT re-check allows three tier-first runs, not two | **Fixed.** Rule changed to `hot & 0b11` (at most two PT runs, then LB); test in `ProfileMergeVotes`. |
| 16 | `TierState::Held` collides with `UnitState::Held` | **Fixed.** Verified at `EcoUnitScheduler.h:62-66`; renamed `Prepared`. |
| 17 | missing amendments (HEAP_105, JITC_001 run-only list and "no second link", tiering index 3.6 stores) | **Fixed** in part, **rejected** in part. HEAP_105 clause and the run-only list added. With finding 2's fix, PT goes through `publishHot`, so "no second link" and "only objects whose `publishHot` succeeded are stored" stay true and need no change. |
| 18 | "07: no edit" contradicts "For the index"; extending 12's settle switch puts work on step 12 | **Fixed.** Tiering plans 07 and 12 and plan 01 are edited only by the coordinator's pointers (applied 2026-12-20, "Applied to the tiering index"); extending 12's settle switch is part of step 02.3 of this plan. |
| 19 | no `check-run-cache-env` target | **Fixed.** Verified (`CMakeLists.txt:1921-1928`): the plan names the script, run inside `check` and directly in 02.2. |
| 20 | publications are not always on thread 0 | **Fixed.** Verified `EcoUnitScheduler.h:72`. Key and low-bar flag set by whichever thread publishes; PT on a non-zero thread hands the unit to thread 0's tier link queue (Design 8). |
| 21 | the writer must not wait on the reader; stop after an environment change | **Fixed.** The writer skips record and profile writes until the reader is done, with no timed wait; no profile write after `environmentChanged` (verified `EcoRunCache.cpp:1598-1608`). |
| 22 | `eco-run-cache-tool` sub-command missing from Provides and Removal | **Fixed.** `eco-run-cache-tool runprof` added to both. |
| 23 | the low bar on test hosts with `ECO_RUN_TIER_TEST_HOT_CALLS` | **Fixed.** Low bar = `config.hotCalls / 16`, at least 1. |
| 24 | validation race: the detector can queue the unit during validation | **Fixed.** The move to `Lowering` also requires `TierState == Cold`; test `detectorQueuedDuringValidation`. |
| 25 | `seen` votes biased against late-hot units | **Fixed** as a named, bounded bias: settle 4 s, the half-of-runs vote, a Risks row. Not removed: removing it would need an exit snapshot, which JITC_003 forbids. |
| 26 | scratch path differs from the index | **Fixed** (then under the tiering index's `/tmp/ecorun/tier/<NN>/`); since U17 `/tmp/ecorun/jit-opt/02/` (the series index). |

New open questions for the user from this review: Open decisions 3 (do U11 and U14 apply to this plan),
10 (decision record 7.4: early facts) and 11 (plan 01 together with LB and PT).


### OD11 follow-up result (2026-12-21)

Three quiet runs per arm (`benchmarks/jit-runtime-opt-02/results.md`, "OD11 follow-up"; Intel Xeon 6521P,
24 CPUs, 15 GiB, Docker), after U21:

- **B (LB + SD, rule bypassed) against A (rule on, SD only): −3.2 % warm self-compile**, spreads 1.45 % and
  0.93 %. That is decided, and bar 1 is met.
- The U21 feedback fallback served every unit whose feedback key LB changed (32-36 hits per run).

**Recommendation to the user:** retire Design 13's LB half (`kTierProfileTurnsLowBarOff = false`), so that LB
runs with P4. PT is not built, so its half is moot. This changes nothing in default runs while
`ECO_RUN_KEEP_PROFILE` stays off (OD2). Whether to turn the run profile on by default is a separate ruling,
best decided with 3 quiet runs of E (the product default, no run profile) against B.

### OD11 ruled (2026-12-21)

**The ruling.** The user, on "Retire the rule, so LB runs together with P4?": "Yes." Design 13's LB half
is retired.

**Code removed:**
- `kTierProfileTurnsLowBarOff` (`EcoTiering.h`) and its check in `LazyEngine` construction, together
  with the "lb off: tier profile on" drop reason;
- the measurement override `ECO_RUN_TIER_TEST_RUNPROF_LB_WITH_PROFILE`
  (`LoadOptions`/`EngineOptions::runProfileLbWithTierProfile`, `EcoTierTesting.h`).

**Tests.** `JitRunProf/lbOffUnderTierProfile` and `lbWithTierProfileOverride` are replaced by
`JitRunProf/lbRunsUnderTierProfile`: 25 of 25 predicted units take the low bar with the tier-0 profile
on. `--filter Jit` passes 252/252.

**Invariants.** JITC_007 is amended to "the low bar runs beside the tier-0 profile". The rewrite also
removes a stray `;` from the row, which had split it into 8 fields; it now has 6, as JITC_006 does.

**Not changed:**
- PT is still not built.
- LB still needs `ECO_RUN_KEEP_PROFILE=on`, and the product's `kRunProfileKeptUse` is 0. So no shipped
  run uses LB until OD2 is decided.

### Shipped techniques ruled (2026-12-21)

**The ruling.** The user: "Ship LB only, leave SD out". So `kRunProfileKeptUse = kRunProfileLB`
(`EcoRunProfile.h`), and `ECO_RUN_KEEP_PROFILE=on` in the product uses LB. This supersedes the "uses
nothing" statements above (bar 6's row and the As built note).

**SD.** SD stays built for test hosts (`ECO_RUN_TIER_TEST_RUNPROF=sd`). It showed no effect in any row.
Removing its code is a separate ruling, not asked for.

**The default.** It stays `off` until OD2 is ruled. OD2 is being measured now: 3 quiet runs of the product
default against `on` with LB.

**Check.** `--filter JitRunProf` passes 6/6 after the change.

### SD shipped, run profile on by default (2026-12-21)

**The rulings.** The user, after the quiet E/L/LS set (`benchmarks/jit-runtime-opt-02/results.md`,
"OD2 and SD"): "1. Yes ship SD as well as LB 2. Turn the run profile on by default."

**Code:**
- `kRunProfileKeptUse = kRunProfileLB | kRunProfileSD`.
- `kRunProfileDefaultMode = "on"`: an unset `ECO_RUN_KEEP_PROFILE` means `on`, both in the driver's
  load options and in the cache config. `ECO_RUN_KEEP_PROFILE=off` turns it off.

**Docs:** JITC_007, `docs/eco-run.md` and `docs/options.md` are updated. This supersedes the earlier "Ship
LB only" note.

**Checks:**
- `--filter Jit` 252/252 and `run-eco-run-cache-test` 66/0.
- The full gate, bootstrap and `run-jit-run-e2e-tier` follow on the user's go (2026-12-21).
- Hello start-up with the profile on by default was not re-measured on the quiet machine: an earlier
  single run showed recording at +2.3 %.
