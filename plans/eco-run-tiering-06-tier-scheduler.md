---
status: partial
updated: 2026-12-19
remaining: "Held gates, on the user's go: the whole test binary and stress-test (plain, tiny-nursery, and the forced and sampler-driven tier legs beyond the families that ran), `full`, `check`, `bootstrap`, the static musl Docker check, Mac and Windows builds (compile only; tiering off, reason `platform`). Tests of the plan's table not written: FactsSerial, the cache-store half of TierZeroAbiUnstable, an ASan child for DestroyWithoutFinish, a fatal error inside a tier job's backend stage (no trigger known). Everything else is built (As built)."
---

# `eco run` tiering 06: the tier scheduler (tiering end to end, off by default)

Step 06 of the series indexed in `plans/eco-run-tiering.md` (the index). The index's Part 3 (the
contract) binds this plan. Where this plan adds a member or a rule the index does not name, it
says so under "Contract changes", and the index is updated in the same change.

"Verified" means read in the code on 2026-12-18, **before** steps 00-05 landed. Steps 02, 03 and 05
will have changed some of the files cited here. Each sub-step below therefore starts by re-reading
the files it edits as landed (index Part 2, "Steps that edit the same file later re-read it as
landed"). Anything not checked is marked **UNVERIFIED**.

**This is the largest step, so it lands as six sub-steps (06.1-06.6).** Each one lands with the
tree green and tiering off by default. A seventh, 06.4b, is built only if step 01 chose D2 (a').
Nothing turns tiering on by default (index Part 2; only step 10 changes a default).

---

## Goal

Tiering works end to end when it is asked for (`--tier=on`, `ECO_RUN_TIER=on`,
`ECO_RUNNER_FLAGS=--tier=on`), and stays off otherwise. The steps are:

1. A unit becomes hot: 05's monitor finds it so after main, or with `ECO_RUN_TIER_HOT_MS=0` it is
   hot at its publication (units published before main are hot at `markMainStarted`).
2. It is queued.
3. A tier thread builds the `kTierUpLevel` split facts once (D13 (a)), extracts the tier-1 unit
   module, and lowers it at `kTierUpLevel` with `__eco_hot.` bodies. Tier jobs bypass the cache
   (`CacheUse::None` until 07).
4. The tier thread checks the result and hands the object to compile thread 0, which calls 03's
   `LazyEngine::publishHot` (review ruling R-A: tier threads only lower; thread 0 links), and that
   redirects the unit's slots.

Around that the step delivers:

- the per-unit `TierState` of index 3.2 and the thread rule of index 3.3 (D3 as 01 decided);
- memory admission and the slab reserve;
- cancellation, and `finishForExit` covering tier work;
- the failure semantics of index 3.4, including LLVM fatal errors (D9 (a));
- the tiering-off reasons;
- totals, report rows, `--verbose` lines and the unit log's tier rows and columns;
- plumbing through `LoadOptions`, `EcoRunner` and `ecoc`;
- the test build (`ECO_RUN_TIER_TESTING`: select, sync mode, drain, the "tier-1 code ran" check);
- the exit tests with the atexit checker and the answer to 14 A.8's question about LLVM statics.

**Non-goals.**

- The cache (07): tier jobs never look up or store.
- Tooling names and crash-report frames (08).
- Constants tuning (09).
- Any default change (10).
- Placement and publication mechanics: `FreshPages`, `publishHot`, `StubBlock::redirect`,
  `CoreSync`. These are 03's; this step calls them.
- The sampler itself, `UnitCodeIndex`, the monitor thread and `hot.csv` (05's). This step makes the
  monitor queue units and adds the `0` mode.
- `-O1` as a tier level (D5).
- Anything under `runtime/src/allocator/`. No sub-step touches it, so `tla-canary` is not needed.

## Depends on / provides

**Depends on (as landed):**

- **02:** `runtime/src/jit/EcoTiering.h` with `kTierUpLevel`; `hotUnitRequestFor(plan, u,
  lowering)`; `UnitRequest::bodyPrefix`; `LoweredUnit::abiStable` and `abiChanged`; extraction of a
  tier-1 unit with tier facts (`buildSplitFacts` with
  `splitFactsParamsForLevel(kTierUpLevel)`, then `buildUnitModuleFor`); the refusal of an
  initialiser, data or a foreign global in a tier-1 object, `eco::hotObjectRefusal`, run by
  `lowerUnitModule` (index 3.1, R8); `CGEN_107`.
- **03:** `LazyEngine::publishHot(uint32_t unit, LoweredUnit lowered) -> llvm::Error` (under D2
  (a') also `LinkPlacement placement = FreshPages, const PauseHold *hold = nullptr`, 03 Design 8);
  `LazyEngine::PublishHook` and `LazyEngineOptions::publishHooks` (06 registers nothing);
  `StubBlock::redirect`; `LazyEngineOptions::coreSync` and `start()`'s non-fatal note on a failed
  registration; `hotPublication()`; `kTierSlabReserve`; `HEAP_105`; `jit-tier-tsan`. Settled by the
  index (R5): `publishHot` enforces the slab reserve itself and writes no unit-log rows (06 adds
  them inside it, section 8).
- **04 (D1 = sampling):** the reserved signal (only through 05).
- **05:** `TierPolicy`, `tierPolicyName`, `parseTierPolicy`, `kDefaultTierPolicy = Off`;
  `HotSampler` and `UnitCodeIndex`; the monitor thread and its hotness sums; `--tier`,
  `ECO_RUN_TIER`, `ECO_RUN_TIER_HOT_MS`, `eco::run::Options::{tier, tierHotMs}`,
  `applyLoadFlags --tier=`; the totals `tierSamples` and `tierSampledNs`; the report rows `tiering`
  and `tier samples`; `hot.csv`; the `events.csv` header keys `tier` and `tier_hot_ms`.
- **01's decision record:** the answers to D2 and D3, and k on 12 and 4 CPUs.
- **00's decision record:** the value of `kTierMaxUnitOps`. D13 stays (a) unless 00 changed it.

**Provides (names other steps use; index Part 3 names unchanged):**

| name | where | used by |
|---|---|---|
| `TierState { Ineligible, Cold, Queued, Lowering, Linking, Hot, Abandoned, Cancelled }`, `tierStateName` | `EcoUnitScheduler.h` | 05's `hot.csv` `state` column, 07, 09 |
| `UnitScheduler::tierState(unit)`, `UnitScheduler::requestTierUp(unit) -> bool`, `UnitScheduler::waitTierIdle(limit) -> bool` | `EcoUnitScheduler.h` | 05's monitor, 07, the test hosts |
| `TierOptions` (index members plus those under "Contract changes") | `EcoUnitScheduler.h` | the engine |
| `WorkKind::TierUp`, `LowerReason::TierUp` (`currentLoweringReason()` returns it inside tier jobs) | `EcoUnitScheduler.h`, `EcoJITTypes.h` | 07 (cache report reason `tier`), 08 |
| the `Level`, `OneThread`, `CoreSync`, `Census` checks of 05's `resolveTierPolicy` (05 created it with `TierOff`, `tierOffName` and `resolveTierHotNs`, index 3.1), `tierThreadCount(threads, spec, cpus)`, `tierEligible(...)`, `kTierThreadsMax`, `kTierMaxUnitOps`, `kTierJobBytes`, and under D2 (a') `kTierPackWaitMs`, `kTierLinksPerPause` | `EcoTiering.h` / `.cpp` | 09, 10 |
| `LazyEngineOptions::{tierSelect, tierDrainLimit, tierSync, tierHoldLower}`, `LoadOptions::{tierSelect, tierDrainLimit, tierSync, tierHoldLower}`, `LinkedProgram::tierThreads`, `EcoRunner::Options::tier`, `RunResult::{tierOn, tierPublished}` (05 added `tier`, `tierHotNs`, `LinkedProgram::{tier, tierOff}`, index 3.1) | loader, engine, runner | 07-10 |
| `LazyTotals::{tierPolicy, tierThreads, tierQueued, tierLowered, tierPublished, tierAbandoned, tierCancelled, tierNs, tierFactsNs, tierExitWaitNs, tierEntries, tierFirstCallsTier0}` | `EcoUnitScheduler.h` | 09, 10 |
| the tier job's engine functions `LazyEngine::lowerHot`, `LazyEngine::publishHotUnit`, the tier facts `tierFacts_`, the per-unit `tierLowered_` slot (07 widens it with the tier cache state) and the tier-0 ABI flag `tierZeroAbiStable_` (D19) | `EcoLazyEngine.{h,cpp}` | 07 adds the cache lookup in `lowerHot` and the store in `publishHotUnit` |
| unit log: `events.csv` triggers `tier` and `tier-check`; header keys `tier_level`, `tier_threads`, `tier_eligible`; `code.csv` column `tier`; `objects.csv` kind `hot` | `EcoLazyEngine.cpp` | 09, 10, the r14 reader |
| `ECO_RUN_TIER_TESTING`, `eco-run-tiertest`, `run-eco-run-tests-tier`, `run-eco-run-tests-tier-drain`, `EcoTierTesting.h`, `test/jit/JitTierTestEnvTest.cpp` | CMake, `runtime/src/jit/`, `test/jit/` | 07-10 forced and parity legs |
| `eco::callCensusEnabled()` (exported) | `EcoBackend.h` | the `census` off reason |
| `HEAP_106`; amended `HEAP_102`, `HEAP_103`, `HEAP_105`, `SYS_009`, `CGEN_107` and `JITC_003` (D19) | `design_docs/invariants.csv` | everyone |

## Current state (verified 2026-12-18, before 00-05)

**Scheduler** (`runtime/src/jit/EcoUnitScheduler.{h,cpp}`, LLVM-free):

1. **States.** `UnitState { NotStarted, InProgress, Held, Published, Failed }`
   (`EcoUnitScheduler.h:58`). `WorkKind { Demand, Publish, Speculative }` (`:63-67`).
   `SpeculationOptions` carries `admit`, `refreshAdmission`, `buildRefs`, `buildDeepRefs`, the
   bounds and `enterSpeculativeRole` (`:87-128`). `LazyTotals` has no tier field (`:175-197`).
2. **Which thread takes what.** `speculativeRole(n)` is `mainStarted_ && policy != Off && n >= 1`
   (`EcoUnitScheduler.cpp:152-154`). `takeItem` returns nothing to such a thread (`:170-171`). In
   `threadMain` only threads `1..S` enter the speculative branch (`:286`); every other thread falls
   to `queueCv_.wait` (`:351`). **So after main, with speculation on, threads S+1..T-1 take no
   work.** With speculation off, `speculativeRole` is false and every thread takes demand items
   (`:170-173`).
3. **Work in flight.** The reference graph build is in flight: it increments `inFlight_`, runs
   without the mutex, and `refsCancel_` cancels it (`:299-332`). A budget-bound speculative thread
   refreshes admission without the mutex and retries every 50 ms (`:339-349`).
4. **Speculative jobs and exit.** `runSpeculative` catches `std::bad_alloc` as a failed job
   (`:406-412`). `finishForExit` sets `closing_`, drops seeds and the heap, cancels running
   speculative jobs no first call waits for, sets `refsCancel_` (`:661-675`), and waits for
   `inFlight_ <= own` (`:679-683`). `absorbFatalOnThisThread` acts only when `self.speculative`
   (`:700-701`).
5. **No LLVM.** `test/jit-scheduler-tsan/CMakeLists.txt:17` compiles `EcoUnitScheduler.cpp` alone,
   with no LLVM. Every scheduler addition must stay LLVM-free. `SpeculatePolicy` lives in the
   LLVM-free `EcoJITTypes.h:94-101`.

**Engine** (`runtime/src/jit/EcoLazyEngine.{h,cpp}`):

6. **Facts and speculation setup.** One `SplitFacts` set is built at the base level in `create`
   (`EcoLazyEngine.cpp:266-271`). T and S are computed at `:299-305`. Memory admission reads a
   cached value under the mutex and refreshes at most every 100 ms outside it (`:312-334`).
   `enterSpeculativeRole = setSpeculativePriority` (`:343`). The scheduler is built at `:355-361`.
7. **The cache is reached only through `produce`.** `produce` -> `cacheLookup` keys every unit as
   `CodeUnit` or `DataUnit` (`:490`). A tier job must therefore never call `produce`.
   `lowerUnitModule(module, req, options_.stats, cancel)` (`:552`) records the backend's
   `(sum over workers)` rows when `stats` is not null (`EcoUnitLowering.cpp:233-236`).
8. **Unit log.** The `events.csv` header and columns are at `:805-812`; `code.csv` is
   `function,start,size` (`:813`); `objects.csv` is at `:814-815`. Code rows are written per member
   in `linkAndPublish` (`:1209-1217`). The `exit` row is written only when speculation is on
   (`:1316`).
9. **Tier-0 lowering and publication.** `lowerUnit` sets `tlLoweringReason`, `tlLoweringFunction`
   and `setOnCompileThread`, and calls the `unitBegins` hook (`:957-964`). `publishUnit` records
   totals and the `call:` row (`:1033-1063`). `linkAndPublish` aborts a link after start without a
   `MutatorParked` scope (`:1112-1119`), refuses a reference to another unit's `__eco_body.`
   (`:1141-1144`), runs initialisers (`:1183-1187`) and stores slots (`:1227-1232`).
10. **Fatal errors.** `absorbSpeculativeFatal` acts only for `LowerReason::Speculative` on a compile
    thread inside `inUnitBackendStage()` (`:1324-1345`), and writes a `spec ... fatal` row.
    `defaultFatalHandler` calls it, then prints and `_Exit(125)`s (`:1352-1364`).
    `inUnitBackendStage` is true from after translation until the object is made
    (`EcoUnitLowering.cpp:38-43, 251`).
11. **Main and exit.** `markMainStarted` calls the scheduler, then writes the `main` row
    (`:1274-1281`). The before-exit hook calls `finishForExit` (`:220-224`). The runtime runs that
    hook once, before `std::exit`, from `eco_terminate_process` and `System.exit`
    (`RuntimeExports.cpp:3288-3313`; `system-kernel/src/eco-system/System/System.cpp:298`).

**Types and settings:**

12. `LowerReason { Start, Eager, Demand, Speculative }` (`EcoJITTypes.h:131-136`). The cache's
    `whyName` switches over it (`EcoRunCache.cpp:101-107`).
13. `kSpeculativeNice = 10`, `kSpeculationMemoryFloor = 1 GiB`, `kSpeculativeJobBytes = 32 MiB`
    (`EcoSpeculation.h:36-43`). `setSpeculativePriority` raises nice relative to the current value,
    and an unprivileged thread cannot lower it again (`EcoSpeculation.h:100-106`,
    `EcoSpeculation.cpp:140-153`).
14. `callCensusEnabled()` is in an anonymous namespace (`EcoBackend.cpp:103` to `:1000`,
    definition `:202-208`). Nothing outside `EcoBackend.cpp` can ask whether the census is on.

**Hosts:**

15. **Loader.** `LoadOptions` has no tier field (`EcoProgramLoader.h:47-78`), and neither has
    `LinkedProgram` (`:83-96`). `applyLoadFlags` knows `-O<n>`, `--eager`, `--jit-threads=`,
    `--speculate=` (`EcoProgramLoader.cpp:109-135`). `loadProgram` resolves eager, threads and
    speculation first (`:209-215`), then fills `LazyEngineOptions` (`:243-254`).
    `LoadOptions::dataSliceGlobals` is a shipped option field that exists "to let callers and tests
    choose the slicing" (`EcoProgramLoader.h:72-77`).
16. **EcoRunner.** It reads `ECO_RUNNER_FLAGS` once (`EcoRunner.cpp:104-109`) and maps its
    `Options` to `LoadOptions` (`:125-135`). `RunResult` has no tier field (`EcoRunner.hpp:76-86`).
    EcoRunner is linked only by the test binaries `test` and `stress-test`
    (`test/CMakeLists.txt:313-400`; no other `target_link_libraries` names it).
17. **ecoc.** `runJIT` applies `ECO_RUNNER_FLAGS` (`ecoc.cpp:418-424`) and calls `finishForExit`
    after `runProgram` (`:463`). ecoc has no install rule: only `eco` and `eco-run` are installed
    (`compiler/CMakeLists.txt:1146-1174`).
18. **eco-run driver.** `beforeMain` ends with `markMainStarted` (`EcoRunDriver.cpp:259`). The crash
    hook reports `currentLoweringReason() == Speculative` (`:284-288`). `finishRun` calls
    `finishForExit`, then records the report rows (`:354-366`) and the verbose lines (`:371-379`).
    `printSpeculateLine` is at `:441-454`. `LoadOptions` is filled at `:775-789`.
19. **Test-build precedent.** `ECO_RUN_CACHE_TESTING` compiles `EcoRunCache.cpp` a second time for a
    test-only target (`EcoRun.cmake:107-118`).
20. **Test harness and r14 reader.** The JIT E2E harness runs a `jit` RUN line in-process through
    EcoRunner unless the fixture exits, crashes, sets env or passes ecoc arguments; otherwise it runs
    an ecoc subprocess (`test/codegen/CodegenIsolatedTest.hpp:360-365, 371-390, 395+`).
    `run-eco-run-tests.sh` unsets eco-run's variables at its top (`:38-43`). The r14 reader reads
    CSV columns by header name and counts unknown triggers as skipped
    (`benchmarks/eco-run-r14.py:136-171, 203-211`).

## Design

### 1. Where the logic lives

- **The scheduler (LLVM-free)** keeps per-unit `TierState`, the tier queue, the thread rule,
  admission, cancellation, the exit and the totals.
- **The engine** supplies the callbacks:
  - `prepare`: build the tier facts (on a tier thread);
  - `lower`: stages 1-2 of a tier-1 object (on a tier thread);
  - `publish`: the checks, then `publishHot` (**only on compile thread 0**, index 3.3 rule 1,
    review ruling R-A: no thread with a raised nice ever holds `linkMutex_`, the slab's link
    window or the public unwinder's write lock while the mutator is parked waiting for thread 0 or
    walks its stack);
  - the unit-log rows.
- **The hosts** resolve the policy, print `--verbose` lines and report rows, and (test build only)
  read the test variables.

*Why:* the scheduler is what `jit-scheduler-tsan` and `UnitSchedulerTest` can drive with fakes
(Current state 5). This is the same split speculation uses. *Rejected:* a separate
`TierScheduler` class with its own threads. It would duplicate the exit handshake and the
compile-thread hooks, and it could not use the idle threads S+1..T-1, which belong to
`UnitScheduler`.

### 2. Tier state (index 3.2)

`std::vector<TierState> tier_` sits beside `states_` under `mutex_`, one entry per unit including
the data unit.

**At construction** each entry is `Ineligible` or `Cold`, from `TierOptions::eligible`. The engine
computes eligibility with `tierEligible(unit, isData, plan)`:

- the data unit and pinned units are ineligible;
- so is any unit whose `ops > kTierMaxUnitOps`;
- the init unit and `eco_main`'s unit are eligible (index 3.2).

**Transitions, all under `mutex_`:**

- `requestTierUp(u)` moves `Cold -> Queued` only when all of these hold: `states_[u] ==
  Published`, `!closing_`, tiering is running, the facts build did not fail, and `select` does not
  refuse it. It pushes the unit onto `tierQueue_` (FIFO, rule 4) and returns true. In every other
  case it returns false and changes nothing, so a unit is never queued twice and never returns to
  `Cold`.
- **Forced mode** (`TierOptions::forced`, from `ECO_RUN_TIER_HOT_MS=0`) queues units from inside
  the scheduler:
  - in `runItem`, right after `states_[u] = Published` when `mainStarted_`;
  - in `markMainStarted`, every `Published` eligible unit in id order.

  Queueing here avoids a lock-order question: the engine's publication hook runs under the link
  lock, and the unit is not yet `Published` when it runs.
- **Sync mode** (`TierOptions::sync`, test build only, `ECO_RUN_TIER_TEST_SYNC=1`, review ruling
  R-B; requires forced mode). Forced mode alone tiers asynchronously: a millisecond program's last
  Elm call returns before any tier-up lands, so tier-1 code never runs and a drain at exit only
  links objects nobody calls. In sync mode:
  - in `runItem`, after a demand publication of an eligible unit that `select` admits (every
    eligible unit when `select` is empty) succeeds and **before**
    `states_[u] = Published` releases the mutator, thread 0 itself runs `lower` and then `publish`
    for that unit (`FreshPages`, the product placement), so the mutator's `resolve` reads a slot
    that already holds `__eco_hot.<n>` and the unit's first call runs tier-1 code;
  - `markMainStarted` puts every eligible, selected unit published before main into thread 0's sync list and
    waits on `stateCv_` until each is terminal (`Hot` or `Abandoned`); `eco_main` is entered
    through its stub (`EcoProgramLoader.cpp:263`), so it too starts in tier 1;
  - speculation is off in sync mode (as `ECO_RUN_SPECULATE=off`), so every unit published after
    main is a demand publication; the drain leg (section 10) keeps covering tier-ups beside
    speculation;
  - the monitor's requests are refused (the set is fixed), and the tier threads have nothing to
    take except what `select` leaves to the asynchronous path (nothing in sync mode);
  - thread 0 runs `prepare` (the tier split facts, section 5) itself before its first sync
    `lower`, with the same admission and cancel flag, so the first tiered pause (or
    `markMainStarted`) pays the facts build once; a facts failure stops tiering as in section 5,
    and the per-program check then fails (`tier-1 code did not run`) unless no unit was
    eligible.
- The tier job moves the unit `Queued -> Lowering` on a tier thread, `Lowering -> Linking` when
  the object enters `tierLinkQueue_`, and thread 0 moves it `Linking -> Hot | Abandoned`; or
  `Lowering -> Cancelled | Abandoned`, or `Linking -> Cancelled` at exit (section 4, index 3.2).
- A memory-admission refusal leaves the unit `Queued`.
- **Tier-0 ABI (D19, recommended (a)).** D6 (a) proves that a redirect keeps a function's ABI only
  when **both** lowerings report "final ABI == translated ABI" (CGEN_107). The engine keeps
  `tierZeroAbiStable_` (`std::vector<uint8_t>`, one per unit, written once by the tier-0
  publication under `linkMutex_`): `lowered.abiStable` of a fresh tier-0 lowering; 1 for a tier-0
  cache hit, because from 06 on `produce` does not store a tier-0 object that is not `abiStable`
  (the store copy is dropped before `cache->linked`; tier-0 keys and objects are unchanged). A unit
  whose flag is 0 goes `Cold -> Abandoned` right after its tier-0 publication, before any forced
  or sync queueing (index 3.2): the engine's publish callback calls the new
  `UnitScheduler::abandonTier(u)` (takes `mutex_`, `Cold -> Abandoned` only) before `runItem` sets
  `Published`; under `--verbose` one line `eco-run: tier: not tiering
  <head>: tier-0 ABI changed: <abiChanged names>` (02 Q1's ruling). It counts in `tierAbandoned`,
  and `tierFirstCallsTier0` skips it (it is `Abandoned`). Test `JitTier/TierZeroAbiUnstable` (a
  test seam that reports `abiStable = false` for one tier-0 unit: that unit is never `Hot`, the
  line is printed once, its tier-0 object is not stored, the run's result is exact).
- `stopTiering()` (a `CoreSync` or timer failure, section 9) and a facts failure (section 5) both
  move every `Queued` unit to `Abandoned` and every not yet taken `Linking` unit to `Abandoned`,
  so `waitTierIdle` and `finishForExit` never wait for a queue that no thread will serve (the
  drain would otherwise time out after 120 s).

### 3. Threads (index 3.3; D3 provisional on 01)

The effective k is `tierThreadCount(T, S, cpus)`:

```
k = min(kTierThreadsMax, T-1-S, max(1, cpus-2-S))
```

Compute it in signed arithmetic, so `cpus-2-S < 0` gives 1.

- **D3 (a), the recommendation.** `tierRole(n)` is `mainStarted_ && tiering running && S+1 <= n <=
  S+k`. In `threadMain`, after `takeItem` and before the speculative branch, a thread with the tier
  role runs this sequence (it lowers only; thread 0 links, below):
  1. **Enter the role once** (`TierOptions::enterTierRole`, without the mutex). It is skipped when
     S = 0; see the paragraph after this list.
  2. **Build the tier facts** if the queue is non-empty, they are not built, and nobody is building
     them (section 5).
  3. **Take a job** with `takeTier(u, budgetBound)`: front of `tierQueue_`, at most k running,
     admission passed. If it gets one, `runTier`.
  4. **Otherwise wait.** If only admission refused, refresh and wait 50 ms, as speculation does
     (Current state 3). Otherwise wait on `queueCv_`.
- **Thread 0 never lowers a tier job** (rule 1; sync mode excepted, section 2). `tierRole(0)` is
  false, since S+1 >= 1. **Thread 0 links every tier object** (review ruling R-A): in
  `threadMain`, when `takeItem` finds no demand or publish item and `tierLinkQueue_` is not empty,
  thread 0 pops its front and runs `runTierLink` (section 4) at normal priority; then it loops
  back to `takeItem`, so a demand item waits at most one tier link. Its wait predicate on
  `queueCv_` gains `!tierLinkQueue_.empty()`; a tier thread notifies `queueCv_` after pushing.
  *Why:* a tier thread with nice +10 holding `linkMutex_` (which thread 0 needs to serve the
  parked mutator's demand) or the public unwinder's write lock (which the mutator's GC walk takes
  for reading) is a priority inversion on a busy machine, the case speculation's nice exists for;
  a demand pause would wait for a thread the kernel runs last. Linking is short (relocation,
  registration, barrier, stores); lowering is the long part and stays on the niced thread.
  Prototype 01 measures this arrangement (its P-rows time links on thread 0 beside demand).
- **Fallback (rule 3) when k = 0 and S >= 1** (e.g. T = 2). This is D3 (b'). In the speculative
  branch, when `takeSpeculative` returns false without `budgetBound` (no work, or the quiet window
  has passed), the speculative thread may take a tier job if none is running (limit 1). If 01 chose
  (b) instead, `takeTier` is tried before `takeSpeculative`, still limit 1.
- **Speculation off (S = 0).** `takeItem` already gives threads 1..T-1 demand items first (Current
  state 2). Threads 1..k then take tier jobs when no demand item is queued (rule 3's last sentence).
  These threads also serve first calls, and a raised nice cannot be lowered again (Current state
  13), so **they do not enter the tier role's priority when S = 0** (index 3.3 rule 2, ruled
  2026-12-18). They too only lower; thread 0 links.
- **T = 1:** tiering is off, reason `OneThread`.
- **Signals (rule 9).** Every compile thread blocks asynchronous signals. Today's compile threads
  inherit the loading thread's mask (**UNVERIFIED** whether it blocks the sampler's signal). The
  sampler is thread-directed to the mutator (05), so a tier thread never receives it. 06 adds a
  `pthread_sigmask(SIG_BLOCK, ...)` at the start of `threadMain` blocking every signal except
  index 3.3 rule 9's list (`SIGSEGV`, `SIGBUS`, `SIGILL`, `SIGFPE`, `SIGABRT`, `SIGTRAP`,
  `SIGSYS`; the same list as 05's monitor, a superset of the crash reporter's `kSignals`,
  `JitCrashReport.cpp:54-56`), so every compile thread, tier or not, blocks the rest whatever the
  creator's mask, and an `abort()` on a compile thread still reaches the crash report.

**What 01's decision changes:**

| 01 chose | change |
|---|---|
| (a) | as above |
| (b') | no tier role; the fallback rule with limit k is the only rule |
| (b) | no tier role; `takeTier` before `takeSpeculative` with limit k |
| (c) | k extra threads beyond T, started at `markMainStarted` and dedicated to the tier role; `--jit-threads` docs gain the sentence; index 3.3 updated |

In every variant, 06 updates index 3.3 in the same change (index 3.3's first paragraph).

### 4. The tier job

```
runTier(lock, n, u):                                  // a tier thread (or the fallback's)
  tier_[u] = Lowering; ++inFlight_; ++tierRunning_; self.unit = u; self.tier = true; self.cancel = false
  unlock
  r = tier.lower(u, queuedAt[u], &self.cancel)       // bad_alloc -> Abandoned (no link window open)
  tier.refreshAdmission()
  lock
  if r == Lowered:
      tier_[u] = Linking; ++tierLowered; tierLinkQueue_.push_back(u)   // thread 0 links it
  else tier_[u] = (r == Cancelled ? Cancelled : Abandoned)
  totals; --tierRunning_; --inFlight_; clear self; notify both condition variables

runTierLink(lock, u):                                 // compile thread 0 only (R-A)
  pop u from tierLinkQueue_; ++inFlight_; self.unit = u; self.tierLinking = true
  unlock
  ok = tier.publish(u)        // llvm::Error -> false; bad_alloc or a fatal error once the slab's
                              // link window is open -> one line, 125 (R-I); before it -> false
  lock; tier_[u] = ok ? Hot : Abandoned
  totals; --inFlight_; clear self; notify both condition variables
```

**`bad_alloc` in a link (review ruling R-I).** `publishHotUnit` catches `std::bad_alloc` around
`publishHot`. If the slab's link window was not yet opened (`CodeSlab::prepareLink` not reached,
`EcoJIT.cpp:748, 922`), the unit is `Abandoned` like any refusal. Once it is open the run ends
with one line `<fatalPrefix>tier: out of memory while linking <head>` and status 125: the link's
error paths close the window only through explicit `endLink` calls (`EcoJIT.cpp:737-820,
922-934`), which an exception skips, so a slab left mid-link (pages writable, `low_`/`high_`
moved) cannot be trusted by the next link. The engine records "window open" in a flag the
linker sets after `prepareLink` returns and clears after `endLink`.

**`LazyEngine::lowerHot(u, queuedAt, cancel)`, the engine's `lower`:**

1. Set the thread's lowering context: `setOnCompileThread(true)`, `tlLoweringReason =
   LowerReason::TierUp`, `tlLoweringFunction` = the head's public name, `tlInUnit = true`, then call
   the `unitBegins(head)` hook.
2. Extract and lower: `buildUnitModuleFor(*module_, *tierFacts_, plan_, u)`, then
   `lowerUnitModule(m, hotUnitRequestFor(plan_, u, lowering_), /*stats=*/nullptr, cancel)`.
   - `stats` is null, so tier work never enters the shared `(sum over workers)` phases (index 3.1,
     last paragraph).
   - No `produce`, no `cacheLookup`: this is `CacheUse::None` by construction (Current state 7).
3. Classify the result:
   - `LoweringCancelled` -> `Cancelled`.
   - Any other `llvm::Error` -> `Abandoned` with reason `lowering: <one line>`. This includes
     `renameLazyUnitBodies`' missing owned body and an MLIR or LLVM error diagnostic.
   - `!abiStable` -> `Abandoned`, reason `ABI changed: <abiChanged names>`.
   - 02's initialiser refusal -> `Abandoned`, reason `initialiser`.
   - Otherwise `Lowered`: the `LoweredUnit` goes into `tierLowered_[u]` (`std::optional<LoweredUnit>`
     per unit; 03's `hot_` is the per-unit "tier 1 published" flag, index 3.1; the same single-writer and single-reader rule as `held_`, `EcoLazyEngine.h:359-362`).
4. **Drop the job's warnings:** `diagnostics` is cleared, never printed (index 3.4).
5. **Record the times** for the unit log in `tierRecords_[u]` (hot, start, lowered, object bytes,
   outcome).
6. Run `unitEnds`, reset the thread-locals and `setOnCompileThread(false)` on every path, as
   `lowerUnit`'s `finish` does (`EcoLazyEngine.cpp:965-976`).

**`LazyEngine::publishHotUnit(u)`, the engine's `publish`** (thread 0 only; it asserts
`onCompileThread0()`):

1. Set the same thread-locals as `lowerHot`; `tlLoweringReason` stays `TierUp`, so a linker fatal
   error names the head.
2. **Slab reserve.** 03's `publishHot` enforces it (index 3.1, refusal 7); its refusal becomes
   `Abandoned` with reason `link: <one line>` like any other.
3. Call `publishHot(u, std::move(*tierLowered_[u]))`. Any `llvm::Error` -> `Abandoned`, reason
   `link: <one line>`. It is never `reportFailure`, never `LinkLeftNoTrace`'s retry, never 125. A
   `std::bad_alloc` follows R-I above.
4. Write the `tier` row (section 8), run `unitEnds` and reset the thread-locals.

**Abandonment is silent** except under `--verbose`. The engine prints
`<fatalPrefix>tier: abandoned <head>: <reason>` with one `fprintf` to stderr from the thread that
abandoned it (a tier thread, or thread 0 for a link refusal).

**What `publishHot` must do and what it must not touch.** Under D2 (a), `publishHot` uses
`FreshPages`, so it needs no `MutatorParked` (`HEAP_105`, 03's amended `HEAP_102`). It takes
`linkMutex_` for one object (rule 6) and changes no other unit's slot. It never calls
`recordUnit`, `recordPause`, `noteReferences` or `offerRefsLocked`, so a tier publication is not a
first call, not a pause, not a demand ordinal and offers no refs (rule 5). The quiet stop does not
apply to tier jobs: `takeTier` does not read `firstCallSeen_` or the quiet window.

**D2 (a') (sub-step 06.4b, only if 01 chose it).** A lowered tier object waits in
`tierLinkQueue_`.

- Thread 0, inside `runItem`, after a demand publication succeeds and **before**
  `states_[u] = Published` releases the mutator, links up to `kTierLinksPerPause` queued tier
  objects with `Packed` placement (the mutator is parked). 06 owns `kTierLinksPerPause` (index
  3.1; 01 informs, 09 freezes); until 01 informs it, it is 1.
- A tier object that has waited more than `kTierPackWaitMs` (06 owns it, 100 ms provisional from
  01's N, 09 freezes) is linked by **thread 0** with `FreshPages` when it is otherwise idle (R-A;
  never by its tier thread). The pack-wait queue is `tierLinkQueue_` itself, owned by the
  scheduler under `mutex_`, each entry stamped with the time it was pushed; thread 0's idle wait
  on `queueCv_` becomes `wait_until(oldest stamp + kTierPackWaitMs)` while the queue is not empty,
  so an expired object is linked without any other wake-up.
- `waitTierIdle` waits for an object waiting for a pause like any `Linking` entry: thread 0 links
  it with `FreshPages` when its deadline passes. `finishForExit` drops the not yet taken entries
  (`Cancelled`), as under D2 (a).

### 5. The tier split facts (D13 (a), rule 12)

- **Built lazily, once.** `TierOptions::prepare(cancel) -> bool` runs on the first tier thread when
  the tier queue first becomes non-empty, without the mutex. It counts in `inFlight_`, as the refs
  build does (Current state 3), and `tierPrepareCancel_` cancels it.
- **The build (review ruling R-C).** The engine's `prepare` calls
  `splitFactsParamsForLevel(kTierUpLevel)` and `buildSplitFacts(*module_, ..., cancel)` into
  `tierFacts_`. It returns false on an `llvm::Error`, `std::bad_alloc` or a cancel.
  - **Serial, at the tier thread's priority.** `computeSplitFacts` is **not** serial today
    (re-verified 2026-12-18, Part 10 B2): it has no `parallelForEach` (that fan-out is in
    `buildPartitions`, `:759-824`, which tiering never calls), but it calls `eco::forEachChunk`
    three times (`EcoSplit.cpp:395` op counts, `:434` solo sites, `:462` `$cap` fold checks), and
    `symgraph::build` (called at `:384`) once more (`EcoSymbolGraph.cpp:193`). `forEachChunk`
    (`Passes/EcoParallel.h:39-55`) runs `mlir::parallelFor` on the context's pool whenever the
    context has multithreading on, as the JIT's has (`EcoProgramLoader.cpp:154`, HEAP_102). The
    context's setting cannot be switched off for the build (clones and lowerings share it). So 06
    adds a defaulted `bool serial = false` to `forEachChunk`, `symgraph::build`,
    `computeSplitFacts` and `buildSplitFacts` (serial means one chunk on the calling thread);
    the tier build passes `true`, every existing caller nothing, so AOT and base-facts builds are
    unchanged, and the facts are equal either way (each chunk writes only its own indices;
    `FactsSerial` also compares them). `FactsSerial` (a counting pool) then checks that the build
    schedules no task on the pool, so the work stays on the niced tier thread and never competes
    at normal priority with the mutator.
  - **Cancellable.** 06 adds a defaulted `const std::atomic<bool> *cancel = nullptr` to
    `buildSplitFacts` and `computeSplitFacts`, checked once per top-level function walked and
    between its phases; a set flag returns `LoweringCancelled`. AOT and every existing caller pass
    nothing, so their objects are unchanged.
  - **Admitted.** `prepare` starts only when `admit` passes with `kTierFactsBytes` (index 3.1;
    step 00's facts probe measures the RSS growth); a refusal leaves the queue as it is and is
    re-checked after 50 ms, as a job's.
  - **Measured by step 00** after main, serial and niced (its facts probe), and by 06's exit-wait
    test (section 7).
- **Crash wording.** 08 wraps the build in the `unitBegins` / `unitEnds` hooks with the name
  `<tier split facts>` and `tlLoweringReason = TierUp`, so a signal during it is reported as
  `... while lowering <tier split facts> (tier-up)` (DD12); 06 leaves the hook calls out.
- **Why lazily.** A run that never finds a hot unit (P_short, bar 3) pays nothing for the facts.
- **On failure** the scheduler sets `tierStopped_`: the queue is dropped, queued units become
  `Abandoned`, and later `requestTierUp` calls return false. `--verbose` prints
  `eco-run: tier: stopped (tier split facts: <reason>)` (Index issue 7). The run continues at
  tier 0.
- **Readers.** Tier jobs read `tierFacts_` only after `prepare` returned true under the mutex: a
  release and acquire through `mutex_`.
- **Concurrency.** `buildSplitFacts` "reads `module` without changing it" (`EcoSplit.h:177-179`).
  That it runs safely beside concurrent `cloneUnitModule` calls on the same frozen module and
  context is **UNVERIFIED**. The forced legs exercise it, and the context has multithreading on
  (`EcoLazyEngine.cpp:251-254`).
- **Under D13 (b):** no `prepare`, `tierFacts_` is the base `facts_`, and `lowerHot` calls
  `buildUnitModule(u)`.

### 6. Admission and slab (rule 7)

- `TierOptions::admit(running, bytes)` reads the engine's cached `availableMemoryBytes()` reading
  (the same `Reading` as speculation, `EcoLazyEngine.cpp:312-334`). `running` is
  `backgroundRunning_` = `speculativeRunning_ + tierRunning_` (+1 while the facts build runs). It
  returns true when `available >= kSpeculationMemoryFloor + running * kTierJobBytes + bytes`,
  with `bytes` = `kTierJobBytes` (= `kSpeculativeJobBytes`) for a job and `kTierFactsBytes` for
  the facts build.
- **Speculation's admission counts tier work too.** Today speculation's `admit` sees only
  `speculativeRunning_` (`EcoUnitScheduler.cpp:215`, `EcoLazyEngine.cpp:322-325`), so it would
  ignore running tier jobs and the facts build; 06 passes it `backgroundRunning_` as well. With
  tiering off the two counts are equal, so speculation is unchanged.
- `TierOptions::refreshAdmission` is the same refresh.
- A refused unit stays `Queued` and is looked at again after 50 ms.
- The slab reserve is section 4's check, or 03's.
- The cached reading is set up whenever tiering **or** speculation is on. Today it is set up only
  when speculation is on (`:318-321`).

### 7. Exit (rule 8, 14 A.8)

**`UnitScheduler::finishForExit` gains these steps:**

- clear `tierQueue_`; the units stay `Queued` (index 3.2);
- clear `tierLinkQueue_`; its units become `Cancelled` (their objects are dropped unlinked);
- set `cancel` on each tier thread; thread 0's link in progress finishes (thread 0 is the caller's
  demand server, so `finishForExit`'s wait covers it as `inFlight_`);
- set `tierPrepareCancel_` (now checked inside the facts build, R-C), and wait as today;
- record `tierExitWaitNs`: the time from `closing_` until the last tier job or facts build left
  flight, 0 if none was in flight;
- `ExitWait` gains `tierJobsWaited`.

After it returns, `takeTier` returns false (`closing_`), so no tier work starts.

**The exit-wait bound.** D7's "one emission bounds the exit wait" holds only with the facts build
cancellable (above). The bound is the longest of: one tier-1 emission of a unit of at most
`kTierMaxUnitOps` ops (cancellation is checked between stages and after emission only), one tier
link, and one cancellation interval of the facts build (one top-level function). 06.3 measures it:
a test starts the facts build on the largest module of the JIT E2E corpus (and the compiler's own
module once, recorded) and calls `finishForExit` 10 ms in; `tierExitWaitNs` is recorded and must
stay under 1 s (provisional; 09 freezes it as a bar beside bar 3).

**The engine's `finishForExit`:**

1. Under the test build's drain (section 10): `scheduler_->waitTierIdle(tierDrainLimit)`
   (idle = both tier queues empty and nothing in flight, or tiering stopped and nothing in flight).
2. Then the scheduler's `finishForExit`.
3. Then 05's sampler stop (`timer_delete` first; 05's order).
4. Then the test build's snapshot (section 10): the tier totals are copied into a process-static
   `TierTestSnapshot`, which the hosts' checks read.

**`~LazyEngine`** (`EcoLazyEngine.cpp:366-389`) calls `scheduler_->finishForExit()`, not the
engine's `finishForExit`. 06 makes it stop 05's sampler and monitor first (idempotent; a no-op
after `finishForExit`), before the scheduler and the `UnitCodeIndex` are destroyed, so a host that
destroys the engine without `finishForExit` (a failed run, a unit test, an exception path) leaves
no monitor reading a freed index and no timer signalling a thread that ran this engine.

The monitor stops in 05's stop path; 06 only makes sure the monitor's `requestTierUp` returns false
once `closing_` is set.

**`absorbFatalOnThisThread`** also handles a tier thread with `self.tier` (it never links). It
marks the unit `Abandoned`, increments `tierAbandoned`, decrements `tierRunning_` and `inFlight_`,
and parks the thread. Thread 0 with `tierLinking` is never absorbed (thread 0 is never absorbed
today either: it serves demand). The engine's `absorbSpeculativeFatal` already returns outside the
backend stage (Current state 10); during the link thread 0 is not in it, so a linker fatal error
reaches the handler's 125 path.

**The engine's `absorbSpeculativeFatal`** accepts `LowerReason::TierUp` as well as `Speculative`,
through a pure predicate `absorbableLowerReason(LowerReason)`. For a tier job it writes the `tier`
row with outcome `fatal` instead of the `spec` row (D9 (a)).

**A.8 (LLVM statics).**

- **The concern.** 14 A.8 worries about statics that only a `kTierUpLevel` pass constructs, first
  constructed on a tier thread after main. Their destructors register with `__cxa_atexit` after
  eco-run's `atExit` handler, so they run **before** it. If some exit path reached `std::exit`
  without the before-exit hook, a tier job could still be running while they are destroyed.
- **The known paths are covered.** `eco_terminate_process` and `System.exit` run the hook first
  (Current state 11), and `finishRun` runs after `runProgram` returns.
- **06.4 settles it with two checks:**
  - **An audit.** `grep` for `exit(`, `std::exit`, `quick_exit` and `_exit` in `runtime/src`, the
    kernel folders and `eco_run_main.cpp`. Every call reachable while compile threads run must be
    preceded by `eco_run_before_exit_hook`, or be `_Exit`/`_exit`. The audit table is recorded in
    this plan's As built.
  - **The atexit checker** (test build): `applyTierTestEnvironment` registers, before the load
    (so it runs **after** every handler registered later, including LLVM statics first constructed
    after main), an `atexit` handler that reads the scheduler's process-static in-flight count
    (`UnitScheduler::tierWorkInFlightForTest()`, an atomic the scheduler keeps) and `_Exit(125)`s
    with `tier test: tier work in flight at exit` if it is not 0. Exit tests (Tests, E2E) drive
    every audited exit site (`System.exit`, `eco_terminate_process`, a return from main, an
    uncaught crash path that exits) with a tier job held in flight by a test-build latch
    (`ECO_RUN_TIER_TEST_HOLD=lower`: the tier job's `lower` blocks until its cancel flag is set, so
    the job is in flight with certainty when the exit runs, and `finishForExit` ends it).
    `ECO_RUN_TIER_TEST_HOLD=lower-no-finish` also makes the test host skip `finishForExit` on
    that exit, the control that shows the checker fires. Base `-O0`, so no `-O2`
    pipeline ran before main. This replaces "20 exits, at least 5 with a job in flight", which
    could neither fail on A.8 (a destroyed static is not observed) nor guarantee the in-flight
    cases.
- **If either finds a gap,** the fix is the index's: in `LazyEngine::start`, when tiering is on and
  the base level is below `kTierUpLevel`, lower one tiny unit at `kTierUpLevel` before main and
  discard the object. Before main, `atExit` is not yet registered (`runPreparedProgram` registers
  it, **UNVERIFIED** line), so those statics are destroyed after it.

### 8. Observability

**Totals (`LazyTotals`, index 3.1).**

| field | meaning |
|---|---|
| `tierPolicy` | 1 when tiering is running at main, else 0 |
| `tierThreads` | k, or 1 under the fallback |
| `tierQueued` | units queued |
| `tierLowered` | tier jobs that produced an object |
| `tierPublished` | units that reached `Hot` (the `Hot` count) |
| `tierAbandoned` | units abandoned |
| `tierCancelled` | tier jobs cancelled at exit |
| `tierNs` | wall time of `lower` + `publish` summed over the threads that ran them |
| `tierFactsNs` | wall time of `prepare` (the tier facts build) |
| `tierExitWaitNs` | section 7 |
| `tierEntries` | evidence that tier-1 code ran (R-B, index 3.1): resolves after main that returned a `__eco_hot.` body (the engine compares the loaded slot value with the unit's tier-1 body addresses, `hot_[unit]` set), plus 1 if `eco_main`'s unit is `Hot` when `markMainStarted` returns |
| `tierFirstCallsTier0` | sync mode only: resolves after main of an eligible unit in the sync set (selected by `select`, all eligible units when it is empty) and not `Abandoned` that returned a tier-0 body; must be 0 (unselected units are not counted) |

`tierSamples` and `tierSampledNs` stay 05's.

**Report rows** in `finishRun`, after the speculation rows (`EcoRunDriver.cpp:361-366`), each
prefixed `eco-run: ` and outside the percentage base:

- `tier-up units`: `ns(tierNs)`, `tierPublished`;
- `tier-up units abandoned`: zero, `tierAbandoned`;
- `tier exit wait`: `ns(tierExitWaitNs)`, `tierExitWaitNs ? 1 : 0`.

**`--verbose`** (06's final form, `printTierLine` beside `printSpeculateLine`):

- `eco-run: tier: on (to -O<kTierUpLevel>, <k> threads, hot <theta> ms)`, where theta is the
  resolved value (`0` in forced mode), or
- `eco-run: tier: off (<reason>)`, with reasons `default` (neither `--tier` nor `ECO_RUN_TIER`
  decided: `eco-run: tier: off (default)`, review ruling R-J, the same line 05 prints),
  `--tier=off`, `ECO_RUN_TIER=off`, `level`, `eager`, `platform`, `one compile thread`,
  `membarrier`, `timer`, `census`, `debugger` (D16);
- `eco-run: tier: not tiering <head>: tier-0 ABI changed: <names>`, once per such unit (D19,
  section 2).

`membarrier` is known after `start()`, and the line is printed after `loadProgram`. `timer` is
known only at `markMainStarted`, so that case prints a second line,
`eco-run: tier: off (timer)`, at main. Each abandonment prints its own line (section 4), and so
does a facts stop (section 5).

**Unit log (index 3.5):**

- **`events.csv` header:** 06 appends `tier_level=<kTierUpLevel> tier_threads=<k>
  tier_eligible=<n>` (`n` = eligible units; 10's `--require-hot` exempts programs with 0) after
  05's `tier` and `tier_hot_ms` keys.
- **`events.csv` rows:** one `tier` row per finished tier job, written by the thread that ends it
  (compile thread 0 after `publishHot`, R-A; the tier thread for a job abandoned or cancelled while
  lowering; `finishForExit` for an untaken link it cancels):
  `unit,tier,,<hot_s>,<start_s>,<lowered_s>,<published_s>,,<thread>,<object_bytes>,none,<outcome>`,
  with outcome `hot`, `abandoned`, `cancelled` or `fatal`. Empty times stay empty.
  - `hot_s` is the queue time. The scheduler keeps `steady_clock` time points, which the engine
    converts to its `CLOCK_MONOTONIC` seconds. On Linux, libstdc++'s and libc++'s `steady_clock` is
    `CLOCK_MONOTONIC`; the driver already relies on this when it passes
    `LoweringStats::processEpoch()` as the log epoch (`EcoRunDriver.cpp:784-787`). That it holds
    for static musl is **UNVERIFIED**; it is checked in 06.3's log test.
- **`tier-check` row** (review DD5; 10's `--require-hot` reads it): `finishForExit`, on its first
  call, when tiering ran and a log is open, writes after filling the `TierTestSnapshot`
  `-5,tier-check,,<now_s>,,,,,,,none,entries=<tierEntries> first_calls_tier0=<tierFirstCallsTier0>
  published=<tierPublished>`. Not the `exit` row: that one is written only with speculation on
  (Current state 8), and sync mode runs with speculation off. Written in every build (it is a log
  row, not a test hook); `first_calls_tier0` is 0 outside sync mode.
- **`code.csv`:** the header becomes `function,start,size,tier`. Every row written today gains
  `,0`, including the stub row `-2` (`:861`) and members (`:1215`). Tier-1 member rows carry `,1`
  and repeat the function index.
- **`objects.csv`:** a tier-1 object writes kind `hot` with `unit` = the unit id.
- **Who writes the tier-1 rows.** They need the body addresses, which the publication hook does not
  carry, so they are written where `publishHot` has the linked object: after its step 3 (body
  addresses) and before step 5's barrier and the slot stores (03 Design 2). 03's `publishHot` writes none (index 3.1), so 06 adds them there as a step of this plan
  and amends HEAP_105's "writes no unit log or statistics row" (Invariants).
- **The publication hook.** 06 registers nothing on it (Index issue 4).
- **Reader.** The r14 reader is unchanged: it reads by header and skips `tier` rows. Its self-test
  gains case R3 (Tests).

### 9. Policy resolution and plumbing

**`resolveTierPolicy(requested, lazy, baseLevel, threads, error) -> TierPolicy`** (in
`EcoTiering.cpp`, with an out-parameter `TierOff &why`; **created by 05**, index 3.1; 06 adds the
checks of item 3 and keeps 05's items 1-2):

1. `requested` unless it is `Default`; else `ECO_RUN_TIER` (`off` or `on`, anything else is an
   error: `ECO_RUN_TIER: expected off or on, got '<v>'`, which fails the load at stage Pipeline as
   speculation does); else `Off`. Only the eco-run driver maps an undecided `Default` to
   `kDefaultTierPolicy` before loading (index 3.1), so test hosts stay off whatever the constant.
2. If the result is `Off`, the reason is `Flag` when `requested` was `Off`, `Environment` when the
   variable said `off`, and `Default` when neither decided (prints `off (default)`, R-J). The
   driver prints the reason given by the source.
3. Then, in order: `Platform` (`lazyUnsupportedReason()` is not empty, or
   `!CoreSync::publicUnwinderLocked()`: 03's configure-time `ECO_PUBLIC_UNWIND_LOCKED`, so a build
   whose public libunwind takes no FDE-cache lock is off before the base level is chosen; review
   finding DD2; glibc and static musl are verified locked, index D14 resolved, so this is the net
   for a future toolchain built without threads), `Eager`,
   `Level` (`baseLevel >= kTierUpLevel`), `OneThread` (`threads < 2`), `Census`
   (`eco::callCensusEnabled()`; 06.1 moves it out of the anonymous namespace and declares it in
   `EcoBackend.h`; no object changes).

After `start()`, `hotPublication()` (03) other than `Ready` or `Off` stops tiering: `NoMembarrier`
sets `CoreSync`, `UnwinderUnlocked` and `Platform` set `Platform` (index R23; with the check in
step 3 these two are not expected here, the mapping is the net). At
`markMainStarted`, a failed sampler start (05) sets `Timer`, **except in forced mode**
(`ECO_RUN_TIER_HOT_MS=0`), which needs no sampler: there it is reported under `--verbose` as
`tier: sampling off (timer)` and tiering goes on. The engine starts 05's sampler **before** it
calls the scheduler's `markMainStarted`, so a `Timer` stop happens before forced mode queues
anything. Both stops go through `UnitScheduler::stopTiering()`, which makes `tierRole` false,
`requestTierUp` refuse, and moves every `Queued` and not yet taken `Linking` unit to `Abandoned`
(section 2).

There is one reader of `ECO_RUN_TIER` (`resolveTierPolicy`) and one of `ECO_RUN_TIER_HOT_MS`
(`resolveTierHotNs(requested, error)`, unset means `kTierHotCpu`). If 05 landed a read in the
driver or elsewhere, 06.3 moves it here. `EcoRunCacheEnv.def` keeps both run-only (05).

**Plumbing:**

- `LoadOptions::{tier (Default), tierHotNs (unset: std::optional<uint64_t>), tierSelect,
  tierDrainLimit, tierSync, tierHoldLower}` (08 later adds `tierIgnoreTracer`).
- `loadProgram` resolves the policy beside speculation (`EcoProgramLoader.cpp:209-215`) and fills
  `LazyEngineOptions::{tier, tierHotNs, tierSelect, tierDrainLimit, tierSync, tierHoldLower}`, and
  `coreSync = (tier == On)`.
- `LinkedProgram::{tier, tierOff, tierThreads}` read the engine's resolved state after `start()`.
- `EcoRunner::Options::tier` (Default) maps to `LoadOptions::tier`.
- `RunResult::{tierOn, tierPublished}` are filled from `lazyTotals()` after `finishForExit`.
- ecoc takes the policy only through `ECO_RUNNER_FLAGS` and `ECO_RUN_TIER` (05's `applyLoadFlags`).

The selection, sync, drain and hold options are shipped option fields with no shipped reader, the same pattern
as `LoadOptions::dataSliceGlobals` (Current state 15). They are set only by the test build's code
(section 10).

**The monitor (05's thread)** calls `scheduler.requestTierUp(u)` when a unit's sampled CPU first
reaches theta (05's sum). It reads `tierState(u)` for `hot.csv`'s `state` column through
`tierStateName`. The monitor holds no engine lock (rule 10); `requestTierUp` takes only the
scheduler mutex, briefly.

### 10. The test build (`ECO_RUN_TIER_TESTING`)

- **`runtime/src/jit/EcoTierTesting.h`** is header-only and `#error`s unless the macro is defined.
  It provides `applyTierTestEnvironment(LoadOptions&, std::string &error)`, which reads:
  - `ECO_RUN_TIER_TEST_SELECT`:
    - `half`: every second eligible unit in id order, starting with the first (index 3.8, ruled
      2026-12-18; a program with one eligible unit still tiers it);
    - `list:<file>`: units whose head public name is a line of the file (unknown names are an
      error).

    A selection requires `ECO_RUN_TIER_HOT_MS=0`, and the monitor's requests are refused, so the
    set is fixed for the whole run.
  - `ECO_RUN_TIER_TEST_SYNC=1` (review ruling R-B): `tierSync = true`; requires
    `ECO_RUN_TIER_HOT_MS=0` (an error otherwise); section 2's sync mode. This is the forced legs'
    mode.
  - `ECO_RUN_TIER_TEST_DRAIN=1`: `tierDrainLimit = 120 s` (both tier queues empty and nothing in
    flight, or tiering stopped). On a timeout it prints `tier test: drain timed out` and goes on.
    It covers the exit path only (one drain leg, index Part 5).
  - `ECO_RUN_TIER_TEST_HOLD=lower|lower-no-finish`: `tierHoldLower = true` (the engine's
    `lowerHot` then waits on its cancel flag before stage 1), the exit tests' hold; `lower-no-finish`
    also tells the host to skip `finishForExit` on that exit, the control (section 7).

  It also provides `tierTestCheck()`, which reads the process-static `TierTestSnapshot` the
  engine's `finishForExit` filled (section 7), **not** a `LinkedProgram`: ecoc's `linked` is a
  local of its run function (`ecoc.cpp:430-475`), destroyed before `atexit` handlers run, so a
  check bound to it would read freed memory. When tiering ran and main was entered:
  - under sync: it fails unless `tierEntries >= 1` and `tierFirstCallsTier0 == 0` (`tier test:
    tier-1 code did not run` / `tier test: <n> first calls ran tier 0`);
  - under drain alone: it fails unless `tierPublished >= 1` (`tier test: no unit tiered up`);
  - a program whose `tier_eligible` is 0 is exempt (prints `tier test: no eligible unit`, which the
    leg lists).
  A failure prints `<prefix>tier test: ...` and `_Exit(125)`s (EcoRunner sets `success = false`).
- **The engine stays free of the macro.** The engine library (`EcoProgramLoader`) is **not**
  compiled twice.
- **Where the macro is defined:**

  | host | how |
  |---|---|
  | **eco-run** | `EcoRunDriverTierTest`, a second static library from `EcoRunDriver`'s three or four sources with `ECO_RUN_TIER_TESTING=1`. A CMake function makes both libraries from one source list. `eco-run-tiertest` (`EXCLUDE_FROM_ALL`) is `eco_run_main.cpp` linked as `eco-run` is, against it. The driver calls `applyTierTestEnvironment` in `prepareProgram` before `loadProgram`, and `tierTestCheck` at the end of `finishRun`, which every exit path that runs `atexit` reaches. |
  | **EcoRunner** | `target_compile_definitions(obj.EcoRunner PRIVATE ECO_RUN_TIER_TESTING=1)`. EcoRunner is linked only by test binaries (Current state 16). `run` calls `applyTierTestEnvironment` and sets `success = false` with the check's message instead of `_Exit`. |
  | **ecoc** | the macro on `ecoc`, which is not installed (Current state 17). It calls `applyTierTestEnvironment` after `ECO_RUNNER_FLAGS`, and registers `tierTestCheck` with `std::atexit` after the load, so the `System.exit` path is checked too; the check reads the snapshot, never `linked`. |

- **Cost:** three or four translation units and one link for `eco-run-tiertest`; nothing extra for
  EcoRunner or ecoc. That this is small is **UNVERIFIED** until measured in 06.5.
- *Rejected:* compiling `EcoProgramLoader` (14 sources, `codegen/CMakeLists.txt:824-839`) a second
  time for each test host. It costs more, and a second engine archive in the `test` link (which
  whole-archives EcoRunner) risks duplicate definitions.

## Implementation steps

Each sub-step starts by re-reading the landed files it edits, writes its tests first and sees them
fail, lands with tiering off by default, and runs its gates once into `/tmp/ecorun/tier/06/`.

### 06.1 Types, constants, policy (no behaviour)

**Change:**

1. `EcoJITTypes.h`: `LowerReason::TierUp`. `EcoRunCache.cpp:101-107`: `case LowerReason::TierUp:
   return "tier";`. The crash hook (`EcoRunDriver.cpp:286`) is unchanged; 08 decides how tier jobs
   show.
2. `EcoTiering.h` stays free of LLVM and MLIR includes (index 3.1, ruled 2026-12-18), so
   `TierPolicy` stays there and the scheduler, which includes it, stays LLVM-free (Current state
   5). Check it as landed; an include found there is a defect of the step that added it, fixed
   here.
3. `EcoTiering.{h,cpp}`:
   - check that 05's `tierOffName` already spells every reason of section 8 (05 writes them all,
     index 3.1); `TierOff` itself is 05's;
   - the `Level`, `OneThread`, `Census` checks in 05's `resolveTierPolicy` (and `CoreSync` /
     `Timer` stops after `start()`); `resolveTierHotNs` is 05's;
   - `tierThreadCount(T, S, cpus)`;
   - `tierEligible(const Unit&, bool isData)`;
   - `kTierThreadsMax = 2`, `kTierMaxUnitOps` (00's value), `kTierJobBytes = kSpeculativeJobBytes`,
     `kTierFactsBytes` (00's facts probe).
4. `EcoBackend.{h,cpp}`: move `callCensusEnabled` out of the anonymous namespace into `eco::` and
   declare it in `EcoBackend.h`.

**Tests first** (`test/jit/JitTierTest.cpp`, suite `JitTier`, which 03 created and registered;
this step extends it, index 3.1):

- `JitTier/ThreadCount`: (T, S, cpus) = (8, 3, 12) -> 2; (4, 1, 4) -> 1; (2, 1, 2) -> 0;
  (8, 0, 12) -> 2; (3, 1, 1) -> 1 (signed rule).
- `JitTier/Resolve`: each reason in order, the env value error, and the default `Off` with reason
  `Default` (spelled `default`, R-J).
- `JitTier/Eligible`: data, pinned and ops-over-cap are ineligible; the init unit is eligible.

**Check:** AOT objects hash-identical (the census change moves a function only); `test/jit` unit
tests green.

### 06.2 Scheduler tier machinery (LLVM-free; engine passes nothing yet)

**Change** (`EcoUnitScheduler.{h,cpp}`):

1. `TierState`, `tierStateName` and `WorkKind::TierUp`.
2. `TierOptions`: index members `policy`, `threads`, `admit`, `enterTierRole`, plus `eligible`,
   `forced`, `select`, `sync`, `fallback`, `prepare`, `lower`, `publish`, `refreshAdmission`. The
   constructor takes it as a new last parameter defaulting to off.
3. Per-unit `tier_` and `tierQueuedAt_`; `tierQueue_`; `tierLinkQueue_` (with push stamps);
   `tierRunning_`; `backgroundRunning_` (speculative + tier + facts, passed to both admissions);
   `tierPrepared_`, `tierPreparing_`, `tierStopped_`; `tierPrepareCancel_`; the atomic
   `tierWorkInFlight` read by the test build's atexit checker; and `Thread::{tier, tierLinking,
   tierEntered}`.
4. `requestTierUp`, `tierState`, `stopTiering` (abandons `Queued` and untaken `Linking` units),
   `waitTierIdle`.
5. Forced queueing in `runItem` and `markMainStarted`; sync mode's in-pause `lower` + `publish` on
   thread 0 and `markMainStarted`'s wait (section 2).
6. `tierRole`, `takeTier`, `runTier` (lower, then push to `tierLinkQueue_`), thread 0's
   `runTierLink` when no demand item is queued, and the fallback in the speculative branch.
7. The `finishForExit` and `absorbFatalOnThisThread` changes of section 7.
8. The tier totals; `ExitWait::tierJobsWaited`.
9. `pthread_sigmask` at the start of `threadMain` (non-Windows).

**Tests first:** the `UnitSchedulerTest` cases and the `jit-scheduler-tsan` tier rounds listed
under Tests.

**Check:** the existing `UnitScheduler/*` and `JitSpec/*` tests are unchanged and green, which
proves default-off behaviour; `jit-scheduler-tsan` is clean.

### 06.3 Engine tier job and loader plumbing (tiering available through `LoadOptions`)

**Change** (`EcoLazyEngine.{h,cpp}`):

1. `LazyEngineOptions::{tier, tierHotNs, tierSelect, tierDrainLimit, tierSync, tierHoldLower}`
   (03's `coreSync` is set by the loader).
2. `tierFacts_`, `tierLowered_`, `tierRecords_` and `tierZeroAbiStable_` (D19: set by the tier-0
   publication, `UnitScheduler::abandonTier` for a 0, and `produce` skips the cache store of a
   tier-0 object that is not `abiStable`). Eligibility goes into `TierOptions::eligible`; `k`, the
   fallback, `admit`, `refreshAdmission`, `enterTierRole = setSpeculativePriority` (only if
   S >= 1), `prepare`, `lower = lowerHot` and `publish = publishHotUnit` are wired in `create`.
   The admission reading is set up when tiering is on (section 6); speculation's `admit` is
   passed `backgroundRunning_` (section 6).
2b. `buildSplitFacts`/`computeSplitFacts` gain the defaulted cancel flag and the defaulted
   `serial` flag (also on `forEachChunk` and `symgraph::build`, section 5, R-C, Part 10 B2), with
   `JitTier/FactsCancel` and `JitTier/FactsSerial` (Tests); AOT objects hash-identical.
2c. `publishHotUnit`'s `bad_alloc` rule (section 4, R-I) and the linker's "window open" flag.
2d. `resolve` counts `tierEntries` and, in sync mode, `tierFirstCallsTier0` (section 8).
3. `absorbableLowerReason`; the `tier ... fatal` row in `absorbSpeculativeFatal`.
4. The unit-log changes of section 8:
   - header keys;
   - `code.csv` `tier` column (`,0` on tier-0 rows);
   - tier-1 rows in `publishHot` (03's writes none);
   - the `tier` events row;
   - `objects.csv` kind `hot`.
5. `finishForExit`: drain, then the scheduler, then the sampler, then the test snapshot; it
   records nothing new in the `exit` row, and writes the `tier-check` row (section 8; index 3.5). `~LazyEngine` stops 05's sampler and
   monitor before the scheduler and the index are destroyed (section 7).
6. `LazyEngine::stopTiering(TierOff)`, called by `start()` on a failed `CoreSync` and by
   `markMainStarted` on 05's sampler failure (not in forced mode); `markMainStarted` starts the
   sampler before the scheduler's `markMainStarted`; `LazyEngine::tierOff()`.

**Change** (`EcoProgramLoader.{h,cpp}`): the `LoadOptions` and `LinkedProgram` fields; resolution in
`loadProgram`; moving any `ECO_RUN_TIER` or `ECO_RUN_TIER_HOT_MS` read that 05 placed elsewhere into
`resolveTierPolicy` / `resolveTierHotNs`.

**Tests first:** the `JitTier` engine cases (Tests), each in a forked child as `JitSpec` does
(`test/jit/JitSpeculationTest.cpp:602-675` pattern).

**Check:** tier-0 objects byte-identical with tiering off and on (`JitTier/TierZeroUnchanged`); AOT
objects hash-identical; the engine legs green with default settings.

### 06.4 Hosts, monitor queueing, the exit question

**Change:**

1. **eco-run driver:**
   - `printTierLine` (final form) and the second `timer` line at main;
   - the three report rows;
   - the off reasons from `LinkedProgram::tierOff`.
2. **05's monitor** calls `requestTierUp`, and `hot.csv`'s `state` uses `tierStateName`.
3. **EcoRunner:** `Options::tier`, `RunResult::{tierOn, tierPublished}`.
4. **ecoc:** nothing beyond flags; its report line is unchanged.
5. **The A.8 audit** (section 7); its table goes into this plan's As built. Add the pre-main warm-up
   only if the audit or the exit tests (06.5, with the atexit checker) find a gap.
6. **`benchmarks/eco-run-r14-selftest.py`:** case R3.
7. **`run-eco-run-tests.sh`:** the 06 cases (Tests, E2E) that need no test build
   (`tier-verbose-*`, `tier-default-off`, `tier-report`, `tier-forced-no-drain`); `tier-unit-log`
   and the exit tests need the test build's sync mode, latch and checker and land in 06.5. The
   script's unset block (`:36-42`) gains `ECO_RUN_TIER_TEST_SELECT`, `ECO_RUN_TIER_TEST_SYNC`,
   `ECO_RUN_TIER_TEST_DRAIN` and `ECO_RUN_TIER_TEST_HOLD` (05 added `ECO_RUN_TIER` and
   `ECO_RUN_TIER_HOT_MS`), so a developer's environment cannot change the default-run cases. Also
   a new program `test/eco-run/src/TierExitRun.elm` (it folds a list whose length comes from argv,
   then ends by `now <n>`, `set <n>`, a return from main, or a crash, as `ExitRun.elm` does).

**Check:** `run-eco-run-tests` green, including the new cases; the default-run cases unchanged.

### 06.4b (only if 01 chose D2 (a')) Packed tier links at demand pauses

Section 4's D2 (a') paragraph:

- thread 0's `Packed` links in `runItem` before the mutator is released, with
  `kTierLinksPerPause` (`tierLinkQueue_` exists from 06.2 under every D2 choice), each passing
  the `PauseHold` that `runItem` makes for the demand item it is serving while that item's unit is
  not yet `Published` (03 Design 8; `parked_ > 0` is no proof, Part 10 B7);
- the `kTierPackWaitMs` `FreshPages` fallback, linked by thread 0, whose idle wait becomes
  `wait_until(oldest stamp + kTierPackWaitMs)`;
- `waitTierIdle` and `finishForExit` treat queued links as in section 4.

**Tests:**

- `UnitScheduler/TierLinkAtPause`: a fake demand pause links a queued tier object before `Published`
  is set.
- `UnitScheduler/TierLinkFallback`: no pause for `kTierPackWaitMs` means thread 0 links it with
  `FreshPages`, with no other wake-up (no demand item, no notify: the deadline alone wakes it); the
  tier thread never calls `publish`.
- The `jit-scheduler-tsan` round with pauses.

### 06.5 The test build and the forced legs

**Change:**

1. `EcoTierTesting.h`; `EcoRunDriverTierTest` and `eco-run-tiertest` (`EcoRun.cmake`, beside the
   cache test targets at `:107-118`); the macro on `obj.EcoRunner` and on `ecoc`.
2. `run-eco-run-tests.sh` gains an optional 8th argument, `tier`. In tier mode, after the unset
   block (`:38-43`), the script:
   - exports `ECO_RUN_TIER=on ECO_RUN_TIER_HOT_MS=0 ECO_RUN_TIER_TEST_SYNC=1` (the forced leg;
     with a 9th argument `drain` it exports `ECO_RUN_TIER_TEST_DRAIN=1` without sync instead: the
     exit-path leg);
   - expects `<eco-run>` to be `eco-run-tiertest`;
   - removes lines matching `^eco-run: tier` from `.err` files before any exact comparison
     (`filt_err`);
   - runs the cases that deliberately end without main or exhaust the slab with
     `ECO_RUN_TIER_TEST_SYNC= ECO_RUN_TIER_TEST_DRAIN=` (no check), and lists each such case in a
     comment;
   - collects every `tier test: no eligible unit` line and prints the exempt programs;
   - skips 06's own tier-off cases (with a `SKIP` line).
3. New targets `run-eco-run-tests-tier` (sync) and `run-eco-run-tests-tier-drain` (top-level
   `CMakeLists.txt` beside `:1985-1993`).
4. The E2E cases that need the test build: `tier-unit-log`, `tier-sync-ran`, `tier-exit-*`
   (Tests, E2E), with `eco-run-tiertest`.

**Tests:** the forced legs themselves (Gates). `JitTier/TestEnvSelect` checks `half`, `list:` and
`SYNC` (an error without `HOT_MS=0`) parsing through `applyTierTestEnvironment`, in the new source
`test/jit/JitTierTestEnvTest.cpp`, the only `test` source that includes `EcoTierTesting.h`: it gets
the macro on itself (`set_source_files_properties(test/jit/JitTierTestEnvTest.cpp PROPERTIES
COMPILE_DEFINITIONS ECO_RUN_TIER_TESTING=1)` in `test/CMakeLists.txt`). Linking EcoRunner does not
make the header available: `obj.EcoRunner`'s definition is `PRIVATE` (`codegen/CMakeLists.txt:519-533`
sets every option of it `PRIVATE`). The header's functions are `inline`, so its copies in
`obj.EcoRunner` and in this source are one definition.
`JitTier/TestCheckFails` (same source) shows the check can fail: a sync run with a `select` that refuses every
unit makes `tierTestCheck` report `tier-1 code did not run`; a sync run through a test-only engine
seam whose `publishHot` reports success without storing the slots makes it report `<n> first calls
ran tier 0`.

**Check:** `eco-run-tiertest` builds; the forced legs are green (Gates).

### 06.6 Invariants, documentation, status

**Change:**

- `HEAP_106` added; `HEAP_102`, `HEAP_103`, `HEAP_105`, `SYS_009` and `CGEN_107` amended (exact text
  below).
- `docs/eco-run.md`:
  - the report table at `:312-313` gains the three rows;
  - the unit-log paragraph at `:65` gains the `tier` row, the `code.csv` `tier` column and the
    `objects.csv` `hot` kind;
  - the `--verbose` lines.
- `docs/options.md:461` (`ECO_RUN_UNIT_LOG`) mentions the tier rows.
- The index: Part 3.3 rewritten to what was built (D3 as decided). The `TierOptions` members, the
  new names, the 3.8 wording and the forced-leg filter are already there (ruled 2026-12-18).
- This plan's front matter: `status: done`, or `partial` with `remaining` naming the user-go gates.

## Tests

**`UnitSchedulerTest` (fakes; written in 06.2).**

| case | what it checks |
|---|---|
| `TierOffByDefault` | without `TierOptions`, `requestTierUp` is false and no tier callback runs |
| `TierRequestOnlyPublishedCold` | `NotStarted`, `Held`, `InProgress`, `Ineligible` and already-queued units are refused; a published cold unit is queued once |
| `TierThreadsAreTheIdleOnes` | T = 8, S = 3, k = 2: every tier `lower` runs on thread 4 or 5, never on 0..3; every tier `publish` runs on thread 0 (R-A) |
| `TierDemandFirst` | thread 0 never lowers a tier job; with demand items queued it takes no tier link; a demand item queued while thread 0 links waits for at most that one link |
| `TierLinkOnlyOnThreadZero` | under the fallback (T = 2, S = 1) and with S = 0 too, `publish` runs only on thread 0 and never on a thread for which `enterTierRole` ran |
| `TierSync` | sync mode: a demand item for an eligible unit runs `lower` and `publish` for it on thread 0 before `Published` is set (the fake mutator, waiting on `stateCv_`, observes `tier_[u] == Hot` when it wakes); `markMainStarted` returns only after every pre-main eligible unit is terminal |
| `TierStopAbandonsQueued` | `stopTiering` with units `Queued` and in `tierLinkQueue_`: all become `Abandoned`; `waitTierIdle(120 s)` returns true at once |
| `TierAdmissionShared` | speculation's `admit` sees running tier jobs and the facts build (`backgroundRunning_`), and the tier `admit` sees running speculative jobs |
| `TierFallbackAfterQuiet` | T = 2, S = 1, k = 0: no tier job starts while speculation has work and the window is armed; one starts after the quiet stop; never two at once |
| `TierSpecOffServesDemandFirst` | S = 0: a queued demand item is taken before a tier job on threads 1..k; `enterTierRole` is never called |
| `TierAdmission` | a refusing `admit` keeps units `Queued`; once it passes they run (50 ms retry) |
| `TierPrepareOnceBeforeFirstJob` | `prepare` runs exactly once, only after the first `requestTierUp`, before any `lower` |
| `TierPrepareFailureStops` | `prepare` returns false or throws `bad_alloc`: queued units become `Abandoned`, later requests are refused, demand still works |
| `TierPrepareCancelled` | `finishForExit` while a fake `prepare` loops checking its cancel flag: `prepare` returns, the exit returns, `tierExitWaitNs` is bounded by the fake's check interval |
| `TierFifo` | the order of `lower` calls is the queue order |
| `TierForced` | at publication after main, and at `markMainStarted` for units published before |
| `TierSelect` | only selected units are queued by the forced rule; `requestTierUp` is refused |
| `TierExit` | `finishForExit` leaves queued units `Queued`, cancels a lowering job (it returns `Cancelled`), turns untaken `tierLinkQueue_` entries `Cancelled`, lets thread 0's link finish (the fake `publish` waits on a latch), and nothing runs after it returns |
| `TierAbsorbedFatal` | a fake `lower` calls `absorbFatalOnThisThread`: the unit is `Abandoned`, the thread parks, later units still tier |
| `TierAbsorbNotWhileLinking` | `absorbFatalOnThisThread` from inside `publish` (thread 0) returns without parking |
| `TierBadAlloc` | `lower` throwing `bad_alloc` -> `Abandoned`; `publish` returning false for a `bad_alloc` before the window -> `Abandoned` (the 125 case after the window is the engine case `JitTier/LinkBadAllocEnds125`) |
| `TierWaitIdle` | `waitTierIdle` returns true once the queue is empty and nothing runs; false on its limit |
| `TierNeverTwice` | requests on `Hot`, `Abandoned` and `Cancelled` units are refused |
| `TierIndependentOfSpeculation` | a tier publication changes no `noteReferences` heap entry, no demand ordinal and no pause total |
| `TierTotals` | every counter of section 8 |

**`jit-scheduler-tsan` (06.2).** New tier rounds with 10,000 units, threads in {2, 4, 8} and S in
{0, 1, 3}, k from `tierThreadCount`. The fake tier `lower` sleeps 0-200 us and fails 2 %. The fake
`publish` writes a second value into the slot with a release store. Each round:

- a monitor thread calls `requestTierUp` on random published units, or forced mode is on;
- exit rounds call `finishForExit` at a random point.

Each round checks:

- no unit is tier-lowered twice;
- every `Hot` unit's slot holds the tier value, read with acquire by the demanding thread;
- nothing tier-related runs after `finishForExit` returns;
- tier `lower` runs only on tier-role threads, or on a speculative thread under the fallback;
  tier `publish` only on thread 0;
- with speculation's `admit` and the tier `admit` both counting `backgroundRunning_`, the fake
  memory figure is never overcommitted;
- `waitTierIdle` rounds end with an empty queue.

The program prints `ok`, with no TSan warning.

**`JitTier` engine cases** (forked children; `test/jit/many_units_2000.mlir`, base `-O0` unless
said):

| case | what it checks |
|---|---|
| `ForcedAllHot` | tier On, `tierHotNs = 0`, drain set. Result 1667225; every published eligible unit is `Hot`; `tierPublished` equals their number; every slot of a `Hot` unit points into an object named `eco-hot-*` (code map / object listener) |
| `SyncRunsTierOne` | tier On, `tierHotNs = 0`, `tierSync`. Result 1667225; `tierEntries` >= the number of eligible units first called after main; `tierFirstCallsTier0 == 0`; with `tierSync` off and no drain on the same program `tierEntries` is 0 or small and the comparison is printed (the control that shows the async forced mode runs little tier-1 code) |
| `LinkBadAllocEnds125` | a test seam throws `std::bad_alloc` inside `publishHot` after `prepareLink`: exit 125 and one `tier: out of memory while linking <head>` line; thrown before `prepareLink`: `Abandoned`, status 0 |
| `FactsCancel` | the tier facts build on the largest module of the JIT E2E corpus is cancelled 10 ms in: it returns `LoweringCancelled` within one function's work; `tierExitWaitNs` is recorded (bound: section 7) |
| `FactsSerial` | the tier facts build (`serial = true`) schedules no task on the `MLIRContext`'s thread pool (a counting pool installed by the test), while the same build with `serial = false` on a multithreaded context does schedule tasks (the control: today's build fans out, Part 10 B2); both builds' facts are equal |
| `DestroyWithoutFinish` | an engine with tiering on and the monitor running is destroyed without `finishForExit`: no use-after-free (ASan child), the sampler is stopped, no thread remains |
| `TierZeroUnchanged` | the `objects.csv` `unit` rows' sha256 are equal with tiering off and on (`ECO_RUN_UNIT_LOG`) |
| `CountsUnchanged` | with speculation off, `unitsLowered`, `pauses` and `opsLoweredAfterMain` are equal with tiering off and forced on; no `(sum over workers)` row differs in call count |
| `OffReasons` | base `-O2` -> `Level`; eager -> `Eager`; one thread -> `OneThread`; `ECO_CALL_CENSUS=1` -> `Census`; `ECO_RUN_TIER=bogus` fails the load; forced mode with a failing timer stays on (`tierPolicy` 1) and a non-forced one goes `Timer` with every queued unit `Abandoned` |
| `IneligibleUnits` | the data unit and pinned units report `Ineligible`; the init unit becomes `Hot` |
| `TierZeroAbiUnstable` | D19: a test seam reports `abiStable = false` for one fresh tier-0 lowering: that unit goes `Abandoned` at its publication and is never `Hot`, `--verbose` prints `tier: not tiering <head>: tier-0 ABI changed: ...` once, its tier-0 object is not stored (fake cache), the result is exact; a tier-0 cache hit of another unit counts as stable and tiers |
| `SlabReserveAbandons` | `engine.codeSlabBytes` set so that free bytes after start are below `kTierSlabReserve`: every tier-up is `Abandoned`, the result is exact, the status is 0, nothing is printed without verbose |
| `LinkFailureAbandons` | an `engine.objectTransform` that truncates objects named `eco-hot-*`: `Abandoned`, never 125 |
| `ExitCancels` | forced, no drain, `finishForExit` right after `markMainStarted`: it returns; totals do not change over the next 200 ms; `tierCancelled + tierPublished + tierAbandoned <= tierQueued` |
| `FatalBeforeBackendEnds125` | a `unitBegins` hook raising `report_fatal_error` when `currentLoweringReason() == TierUp`: exit 125 and one line `JitTier: cannot lower or link <head>: LLVM error: ...` |
| `AbsorbablePredicate` | `absorbableLowerReason` is true for `Speculative` and `TierUp` only |
| `LogRows` | `events.csv` has `tier` rows with outcome `hot`, header keys `tier_level`, `tier_threads` and `tier_eligible`, `code.csv` has the `tier` column with `1` rows repeating function indices, `objects.csv` has `hot` rows; the `hot_s <= start_s <= lowered_s <= published_s` ordering holds |
| `TestEnvSelect` | 06.5 |

An engine-level test of a fatal error **inside** the backend stage of a tier job has no known
trigger: no construct is known that lowers at `-O0` and is fatal only at `-O2`. That case is
covered by `TierAbsorbedFatal`, by `AbsorbablePredicate`, and by `JitSpec/FatalParks` for the shared
absorption path. It is listed as an open question.

**r14 self-test (06.4).** `R3`: an events file with `tier` rows and a `code.csv` with the `tier`
column. The reader skips the `tier` rows (counted under `skipped["tier"]`) and attributes a tier-1
body address to its function's unit.

**E2E (`run-eco-run-tests.sh`, 06.4):**

| case | what it checks |
|---|---|
| `tier-verbose-on` | `--tier=on --verbose -O0`: one `eco-run: tier: on (to -O2, <k> threads, hot 10 ms)` line, with `<k>` per `tierThreadCount` for the machine |
| `tier-verbose-off-*` | `--tier=off`, `ECO_RUN_TIER=off`, `-O2 --tier=on` (`level`), `--eager`, `--jit-threads=1`, `ECO_CALL_CENSUS=1`: each prints its reason |
| `tier-default-off` | no flag: `eco-run: tier: off (default)` (R-J); report rows `tiering` count 0, `tier-up units` count 0 |
| `tier-report` | `ECO_RUN_TIER=on ECO_RUN_TIER_HOT_MS=0 --report-lowering` on `HelloRun`: the rows `tier-up units`, `tier-up units abandoned` and `tier exit wait` are present (`csv_calls`); output exact |
| `tier-unit-log` (06.5) | as `JitTier/LogRows` on `HelloRun`, through `eco-run-tiertest` with `ECO_RUN_TIER_TEST_SYNC=1` (so every `tier` row is written before exit, not dropped by it) |
| `tier-sync-ran` (06.5) | `eco-run-tiertest`, sync, on `HelloRun` and `TierExitRun`: the checker passes; with a `list:` file naming no unit the checker fails with `tier-1 code did not run` (the case expects status 125: the check can fail) |
| `tier-exit-<site>` (06.5) | `eco-run-tiertest`, `ECO_RUN_TIER=on ECO_RUN_TIER_HOT_MS=0 ECO_RUN_TIER_TEST_HOLD=lower ECO_RUN_UNIT_LOG=...`, base `-O0`, `TierExitRun` once per exit site of the A.8 audit (`now`, `set`, return from main, `Debug.todo` crash): the program's status and output, no stderr line beyond the crash's own, no core, the `tier` row of the held job says `cancelled`, and the atexit checker found no tier work in flight (it `_Exit(125)`s otherwise). A control run with `ECO_RUN_TIER_TEST_HOLD=lower-no-finish` (the exit skips `finishForExit`) shows the checker fires (status 125), proving the test can fail |
| `tier-forced-no-drain` | the release binary forced without drain on `HelloRun`: status 0, output exact, nothing on stderr |

**Existing suites that must stay green, unchanged, with tiering off:**

- `UnitScheduler/*`, `JitSpec/*`, `JitLazy/*` and every `test/jit` suite;
- the JIT E2E suite, `stress-test`, the tiny-nursery run;
- `run-eco-run-tests`, `run-eco-run-cache-test`, `check-run-cache-env`;
- `jit-codemap-tsan`, `jit-tier-tsan`.

## Acceptance criteria

1. **Default off, nothing changed.** With no tier setting:
   - every existing leg is green;
   - AOT objects are hash-identical to 06's start;
   - tier-0 objects are byte-identical (`JitTier/TierZeroUnchanged`);
   - `--verbose` says `tier: off (default)` (R-J);
   - every report row of today is unchanged in value.
2. **Forced legs** (Part 5 of the index, as Gates below) are green with identical outputs: the JIT
   E2E suites through EcoRunner and ecoc, `stress-test`, one tiny-nursery `stress-test` run, and
   `run-eco-run-tests-tier`, all in sync mode (R-B). **Every program run to main with tiering on
   ran tier-1 code** (`tierEntries >= 1` and `tierFirstCallsTier0 == 0`; the check of section 10
   enforces it; 0 failures from it; the `tier_eligible=0` exemptions listed). The drain leg
   (`run-eco-run-tests-tier-drain` and the JIT E2E suites once) is green with `tierPublished >= 1`
   per program.
3. The forced JIT E2E leg passes once under `ECO_GC_WALK_CHECK=1`.
4. Every `tier-exit-<site>` case passes, and its `lower-no-finish` control fails as expected.
4b. `JitTier/FactsCancel`'s measured exit wait is under the section 7 bound; `tierExitWaitNs` of
   every `tier-exit-<site>` run is under it too.
5. `jit-scheduler-tsan` (extended) prints `ok` with no TSan warning.
6. `HEAP_106` added and `HEAP_102`, `HEAP_103`, `HEAP_105`, `SYS_009` and `CGEN_107` (D19) amended, and `JITC_003` gains
   one sentence (D19), with the text below; each row keeps 6 fields.
7. The A.8 audit table is recorded and has no unhooked `std::exit` reachable while compile threads
   run. If one is found, it is routed through the hook or the warm-up is built, and the exit tests
   stay green.
8. No file under `runtime/src/allocator/` changed.

## Invariants and documentation

**New row (6 fields, no `;` inside a field):**

```
HEAP_106;Runtime_Heap;JitTierScheduling;enforced;TIER-UP JOBS (added 2026-12-18 via plans/eco-run-tiering-06-tier-scheduler.md, off unless --tier=on or ECO_RUN_TIER=on or ECO_RUNNER_FLAGS=--tier=on). Tiering is resolved off for --tier=off or ECO_RUN_TIER=off or the default, an attached tracer, the platform, eager mode, a base level at or above kTierUpLevel, one compile thread and ECO_CALL_CENSUS, and stops for the run when the membarrier registration or (outside ECO_RUN_TIER_HOT_MS=0) the mutator's sample timer fails or the kTierUpLevel split facts cannot be built (then every Queued unit and every lowered unit not yet linked becomes Abandoned and --verbose prints one line). Each unit has a tier state beside its unit state under the scheduler's mutex: the data unit, pinned units and units above kTierMaxUnitOps ops are Ineligible, every other unit starts Cold and moves to Queued only while its unit state is Published (when the sampler's monitor finds it hot after main, or with ECO_RUN_TIER_HOT_MS=0 at its publication and for units published before main at markMainStarted), then Lowering, Linking and Hot or Abandoned, or Cancelled at exit, and never returns to Cold or is lowered at the tier level twice. A unit whose tier-0 lowering was not abiStable goes from Cold to Abandoned at its tier-0 publication (JitHotUnits), and a tier-0 object that is not abiStable is never stored in the unit cache. Tier jobs are lowered after main on the idle compile threads S+1..S+k (k = min(kTierThreadsMax, T-1-S, max(1, cpus-2-S))) which raise their nice once when S is at least 1, or when k is 0 on a speculative thread after speculation has no new job, one at a time. Compile thread 0 never lowers one (outside the test build's sync mode) and alone links every lowered tier object, at normal priority, taking one only when no demand item is queued, so no thread with a raised nice ever holds the link lock or the slab's link window or the public libunwind's write lock. The queue is FIFO by the time a unit became hot, a job starts only while memory admission passes with kTierJobBytes per running background job (speculative and tier jobs counted together by both admissions), a refused unit stays Queued. The kTierUpLevel split facts are built once on the first tier thread when the queue first holds a unit and memory admission passes with kTierFactsBytes, serially at that thread's priority, without a scheduler lock, cancellable, as work in flight. A tier job clones the unit with those facts, lowers it at kTierUpLevel with __eco_hot. bodies and no lowering statistics and no cache, drops its warnings, and hands the object to compile thread 0, which calls publishHot (JitHotPublication) holding the link lock for one object, and a link that would leave less than kTierSlabReserve free is abandoned. A tier publication is not a first call, not a pause and not a demand ordinal, offers no speculation references and does not re-arm the quiet window, and the quiet stop does not apply to tier jobs. An llvm::Error, an error diagnostic, a missing owned body, an ABI change, an initialiser, std::bad_alloc before the slab's link window opens, a full or reserved slab or a failed link abandons the unit silently (one line under --verbose) and leaves tier 0 in place. An LLVM fatal error or bad-alloc report inside lowerUnitModule's backend stage is absorbed by absorbSpeculativeFatal (the thread parks holding no link or slab or stack map lock), one before the backend stage or during the tier link, or a std::bad_alloc once the link window is open, ends the run with one line and 125. finishForExit (after the test build's optional drain) drops the tier queue (units stay Queued) and the lowered objects thread 0 has not taken (Cancelled), cancels tier jobs that are lowering and the facts build at their cancellation points, lets thread 0's tier link in progress finish, and after it returns no tier work starts, so the exit waits at most one emission or one link or one cancellation interval of the facts build. The engine's destructor stops the sampler and its monitor before the scheduler. Tier jobs record no backend phase rows and no cache rows and never count in units lowered after main, lazy pauses or the longest lazy pause. Compile threads and the monitor block every signal except SIGSEGV SIGBUS SIGILL SIGFPE SIGABRT SIGTRAP and SIGSYS;runtime/src/jit/EcoUnitScheduler.cpp, runtime/src/jit/EcoLazyEngine.cpp, runtime/src/jit/EcoTiering.cpp, runtime/src/jit/EcoProgramLoader.cpp, runtime/src/jit/EcoRunDriver.cpp, test/jit/UnitSchedulerTest.cpp, test/jit/JitTierTest.cpp, test/jit-scheduler-tsan/scheduler_race.cpp, test/eco-run/run-eco-run-tests.sh, HEAP_102, HEAP_103, HEAP_105
```

**`HEAP_102` (06's part).** 03 rewrote this sentence (03, "HEAP_102 `JitLazyResolve`": its first
and third replacements both fall in it), so 06 amends the text 03 left, not today's. As 03 leaves
it, the sentence reads:

> A compile thread never calls the allocator and holds no lock the mutator or a collector needs
> except the public libunwind's FDE-cache lock for the length of one unwind registration of a
> FreshPages link (JitHotPublication), compile threads may lower while the mutator runs
> (JitSpeculativeLowering), and after start a link needs a MutatorParked scope (resolve holds one)
> or FreshPages placement (publishHot, JitHotPublication): linkAndPublish links packed and aborts
> without one.

06 inserts after "(JitSpeculativeLowering),":

> tier jobs may be lowered while it runs and compile thread 0 alone links and publishes their
> objects, at normal priority (JitTierScheduling, JitHotPublication),

and changes "the public libunwind's FDE-cache lock for the length of one unwind registration of a
FreshPages link" to "... of a FreshPages link, which only compile thread 0 holds". Nothing else in
the row changes. Before editing, 06.6 checks that the row holds 03's sentence exactly; if 03 landed
other words, 06 applies the same two insertions to them.

**`HEAP_103` amendments:**

- "Compile thread 0 alone takes first calls and publications after main so every link and
  publication happens before main or while the mutator is parked in the order of JitLazyResolve"
  becomes:

  > Compile thread 0 alone takes first calls and tier-0 publications after main so every tier-0
  > link and publication happens before main or while the mutator is parked in the order of
  > JitLazyResolve, tier publications follow JitTierScheduling

- "Speculative threads never allocate on the Elm heap or reach a safepoint or take a link or slab
  or stack map lock" stays **unchanged** (review ruling R-A): a speculative thread that lowers a
  tier job under the k = 0 fallback hands the object to compile thread 0 for the link, so it never
  takes the link, slab or stack-map lock. (The earlier "except while running a tier job" clause is
  dropped.)

- The quiet-stop sentence gains:

  > the quiet window bounds speculative jobs only, never tier jobs

**`CGEN_107` amendment (D19, recommended (a)).** 02's sentence "The data unit and pinned units are
never re-lowered (the scheduler's eligibility, plans/eco-run-tiering.md 3.2)" becomes:

> The data unit and pinned units are never re-lowered (the scheduler's eligibility,
> plans/eco-run-tiering.md 3.2), and neither is a unit whose tier-0 lowering was not abiStable,
> whose tier-0 object is then never stored in the unit cache either, so a tier-0 cache hit is
> abiStable (JitTierScheduling)

so "abiStable on both sides" holds for every redirect. 06.6 checks 02's landed wording first.

**`JITC_003` amendment (D19).** After "Compile threads only enqueue and never wait for the
writer." insert the sentence:

> A code unit object whose lowering did not report abiStable (JitHotUnits) is never queued for
> storing (JitTierScheduling).

07 later inserts its tier-1 sentence after the speculative-job sentence, earlier in the row; it
re-reads the row as 06 left it, and its elided `[...]` part carries this sentence.

**`HEAP_105` amendment (ruled in the index 2026-12-18).** 03's sentence "A tier publication changes
no other unit's slot, frees nothing and writes no unit log or statistics row" becomes:

> A tier publication changes no other unit's slot, frees nothing and writes no statistics row, and
> while a unit log is open it writes the tier-1 code.csv and objects.csv rows before the slot
> stores (JitTierScheduling)

**`SYS_009` amendment.** After "A failure of a speculative job is never reported and never ends the
run, except an LLVM fatal error outside the backend stage, which ends it like one on demand", add:

> A failure of a tier job (JitTierScheduling) is never reported except under --verbose and never
> ends the run, except an LLVM fatal error or bad-alloc report before its backend stage or during
> its tier link, or a std::bad_alloc once the slab's link window is open, which ends it with one
> line and 125.

None of these texts contains `;`; each row keeps 6 fields.

**Documentation (06.6):**

- `docs/eco-run.md`: the report rows, the unit log and the `--verbose` lines.
- `docs/options.md:461`: the tier rows.
- The theory doc (`design_docs/theory/backend/native-drivers.md`) is left to step 10, per the
  index's hand-off, since tiering is off by default here.

## Gates

Each command runs once, with output to a file under `/tmp/ecorun/tier/06/` that is then read from
there.

**For each sub-step:**

- its new tests;
- `build/test/test` (the JIT unit suites and the JIT E2E suite);
- `build/test/stress-test`, plus one tiny-nursery `stress-test` run;
- `run-eco-run-tests`;
- AOT objects hash-identical to 06's start;
- from 06.2, `jit-scheduler-tsan`; from 06.3, `jit-tier-tsan` (03's, unchanged), `check-run-cache-env`
  and `run-eco-run-cache-test`.

Every test program is built with `--optimize`, plus `--debug` where it uses `Debug.*`.

**Forced legs (06.5 and 06.6):**

1. `ECO_RUN_TIER=on ECO_RUN_TIER_HOT_MS=0 ECO_RUNNER_FLAGS=--tier=on ECO_RUN_TIER_TEST_SYNC=1
   build/test/test --filter <JIT E2E suites>` (sync mode, R-B: every program runs tier-1 code and
   the per-program check of section 10 enforces it). The filter names are **UNVERIFIED**: those
   `TEST_FILTER=codegen` and `elm` select. The filter matters because the JIT unit suites in the
   same binary resolve `Default` from the environment (Index issue 5).
2. The same leg once more with `ECO_GC_WALK_CHECK=1`.
3. `build/test/stress-test` forced in sync mode, plus one tiny-nursery forced sync run.
4. `cmake --build build --target run-eco-run-tests-tier`.
5. The exit-path leg, once: leg 1 with `ECO_RUN_TIER_TEST_DRAIN=1` instead of `SYNC`, and
   `run-eco-run-tests-tier-drain` (check: `tierPublished >= 1` per program).
6. The release `eco-run` forced without drain (`tier-forced-no-drain` is in `run-eco-run-tests`).
7. A sampler-on (not forced) JIT E2E leg is 05's; the forced legs need no sampler.

**On the user's go only:** `full`, Gate B2, `run-jit-run-e2e-gc`, `ECO_HEAP_VALIDATE`,
`--target bootstrap`, the static musl Docker check (including the `steady_clock` question), Mac and
Windows. If those are owed when the targeted legs are green, 06 lands `partial`, with `remaining`
naming them. Never two heavy jobs at once.

**Measurements:** none are required by 06. The cost of the `eco-run-tiertest` build is recorded
as a plain number, not a timing claim. Any timing taken follows the index's measurement rules
(load < 1.5, `/tmp/ecorun/tier/06/`).

## Risks and fallbacks

| risk | how it shows | what to do |
|---|---|---|
| `buildSplitFacts` beside concurrent clones is not thread-safe | a crash or TSan-like corruption in forced legs | build the tier facts before main on the loading thread (cost on every tiered run; 00's RSS number), or under a reader/writer lock against clones (slows demand) |
| the facts build is long, so exit waits for it | `JitTier/FactsCancel` over the bound | the cancel flag is built from the start (R-C); if one function's walk is still too long, check it inside the walk; or build before main |
| forced legs are slow: every unit is `-O2`-lowered and drained, about 6 ms per unit | leg time | the forced legs are not in `full` until step 10; a per-leg timeout; `half` for long suites (10's decision) |
| a selection leaves a program with no tier-1 unit | `tier-half` leg (10) | `half` takes every second eligible unit starting with the first (R15), so a program with one eligible unit still tiers it; `tier_eligible=0` programs are exempt and listed |
| the crash report shows tier jobs as non-speculative until 08 | crash report wording only | 08 |
| a tier job races the mutator's GC walk through the public libunwind | walk-check leg crash | 03's check (HEAP_101 risk in the index); tiering off where unsafe |
| test-build code drifts from release | forced legs miss a release-only path | `tier-forced-no-drain` runs the release binary; the engine library is the same in both (section 10) |
| thread 0 links tier objects, so demand pauses wait for one tier link (R-A) | demand pause percentiles in 01's P-rows and 09 | links are short; if one is not, cap tier links per second on thread 0 or bring back D2 (a') packing |
| an unhooked `std::exit` path | A.8 audit or the `tier-exit-<site>` tests with the atexit checker | route through `eco_terminate_process`, or the pre-main warm-up (section 7) |
| a compile thread's signal mask change blocks something a kernel expects on compile threads | a hang in an E2E I/O test | compile threads run no kernel code (HEAP_102); revert to blocking only the sampler's signal |
| the nice rule with S = 0 (Index issue 1) | tier jobs at normal priority compete with the mutator | only in `--speculate=off` runs; 09 measures if it matters |

**What changes under the other options:**

- **D3:** section 3's table.
- **D2 (a'):** 06.4b.
- **D9 (b):** `absorbableLowerReason` excludes `TierUp`, `TierAbsorbedFatal` expects 125, and
  `HEAP_106` and `SYS_009` say every tier fatal error is 125.
- **D7 (b):** no ops cap; `tierEligible` ignores ops; the exit tests gain a bound check on
  `tier exit wait`.
- **D10 (b):** drop the EcoRunner and ecoc plumbing and their macro; the forced legs are only
  `run-eco-run-tests-tier`.
- **D13 (b):** no `prepare` and no `tierFacts_`; `lowerHot` uses `buildUnitModule`.
- **D1 (b):** the monitor is replaced by 05's counter reader; queueing through `requestTierUp` is
  unchanged.

## Contract changes

These were applied to the index on 2026-12-18 (Part 3.1, Part 9, and Part 10 for the review
corrections); 06.6 has nothing left to add.

- **`TierOptions`** gains, beyond `{ policy, threads, admit, enterTierRole }`:
  - `eligible` (`std::vector<uint8_t>`);
  - `forced` (`bool`);
  - `select` (`std::vector<uint8_t>`, empty for all);
  - `sync` (`bool`, test build only, R-B);
  - `fallback` (`bool`, k = 0 with S >= 1);
  - `prepare` (`std::function<bool(const std::atomic<bool>&)>`);
  - `lower` (`std::function<TierLowerResult(uint32_t, steady_clock::time_point, const std::atomic<bool>*)>`);
  - `publish` (`std::function<bool(uint32_t)>`; called only on compile thread 0, R-A);
  - `refreshAdmission`.
- **New scheduler and engine names:** `UnitScheduler::waitTierIdle(limit)`,
  `UnitScheduler::stopTiering()`, `LazyEngine::stopTiering(TierOff)`, `LazyEngine::tierOff()`.
- **New option fields:** `LazyEngineOptions::{tierSelect, tierDrainLimit, tierSync, tierHoldLower}`,
  `LoadOptions::{tierSelect, tierDrainLimit, tierSync, tierHoldLower}`, `RunResult::{tierOn,
  tierPublished}`.
- **D19:** `LazyEngine::tierZeroAbiStable_`, `UnitScheduler::abandonTier(u)`, the tier-0 store skip,
  the `--verbose` line `tier: not tiering <head>: tier-0 ABI changed: <names>`, the `CGEN_107`
  amendment.
- **Unit log:** the `tier-check` row (index 3.5).
- **New totals:** `tierFactsNs`, `tierEntries`, `tierFirstCallsTier0` (index 3.1).
- **New constant:** `kTierFactsBytes` (index 3.1; 00 measures).
- **`buildSplitFacts` / `computeSplitFacts`:** a defaulted `const std::atomic<bool> *cancel`
  parameter and a defaulted `bool serial` (also on `forEachChunk` and `symgraph::build`) (R-C,
  Part 10 B2).
- **New `EcoTiering` names:** `tierThreadCount`, `tierEligible` (`resolveTierHotNs` and `tierOffName` are 05's, index 3.1).
- **Export:** `eco::callCensusEnabled()` in `EcoBackend.h`.
- **New targets:** `EcoRunDriverTierTest`, `run-eco-run-tests-tier`, `run-eco-run-tests-tier-drain`;
  `EcoTierTesting.h` (`ECO_RUN_TIER_TEST_SYNC`, `ECO_RUN_TIER_TEST_HOLD`, `TierTestSnapshot`) and
  the test source `test/jit/JitTierTestEnvTest.cpp` compiled with the macro.
- **New verbose line:** `eco-run: tier: stopped (tier split facts: <reason>)`.
- **`ExitWait::tierJobsWaited`.**
- **`code.csv`'s `tier` column** appears in every log, tiering off included; the `,0` rows are
  allowed by index 3.5's append rule.

## Open questions for the master

Ruled in the index, 2026-12-18 (Part 9):

1. **`ECO_RUN_TIER_TESTING` on `ecoc` and `EcoRunner`:** acceptable. Neither is installed (only
   `eco` and `eco-run` are, `compiler/CMakeLists.txt:1146-1174`); M8 concerns shipped code. No
   `ecoc-tiertest` target.
2. **The sampler in forced mode:** yes, it starts with `ECO_RUN_TIER_HOT_MS=0`; a timer failure
   there no longer stops tiering (review, Part 10).
3. **The in-backend fatal path:** the scheduler fake plus the shared absorb predicate suffice; no
   test-only LLVM pass.
4. **`tierStopped_` after a facts failure:** queued units become `Abandoned`; the index's state
   machine has the edge.

## Index issues

1. Rule 2 against rule 3 (nice with S = 0): resolved in the index, 2026-12-18.
2. 3.8 / 3.1 "the test binary's engine built with the macro": resolved in the index, 2026-12-18.
3. Owner of the `tier` / `tierHotNs` option fields: resolved in the index, 2026-12-18 (05).
4. The publication hook: resolved in the index, 2026-12-18 (06 registers nothing).
5. Forced legs on the test binary: resolved in the index, 2026-12-18.
6. `half`: resolved in the index, 2026-12-18 (every second eligible unit; this plan builds it).
7. A facts-build failure: resolved in the index, 2026-12-18.
8. `TierOptions` members: resolved in the index, 2026-12-18.
9. `TierPolicy` placement: resolved in the index, 2026-12-18 (`EcoTiering.h` stays LLVM-free).
10. `LowerReason::TierUp`: resolved in the index, 2026-12-18.
11. `ECO_CALL_CENSUS` reader: resolved in the index, 2026-12-18.
12. `kTierMaxUnitOps`: resolved in the index, 2026-12-18.

## UNVERIFIED items

- The landed shapes of:
  - 02: `abiChanged`'s type, `hotUnitRequestFor`'s header (the refusal is `hotObjectRefusal`,
    R8);
  - 03: the accessor for the `CoreSync` note (the index fixes that `publishHot` enforces
    `kTierSlabReserve` and writes no unit-log rows);
  - 05: the monitor's API, the sampler's failure report (the index fixes that 05 reads
    `ECO_RUN_TIER` in `resolveTierPolicy` and `ECO_RUN_TIER_HOT_MS` in `resolveTierHotNs`).
- Whether the loading thread's signal mask blocks the sampler's signal in compile threads today.
- Whether `buildSplitFacts` runs safely beside concurrent `cloneUnitModule` calls; its time and
  memory on the compiler (00 measures).
- `steady_clock` == `CLOCK_MONOTONIC` under static musl.
- The line where `runPreparedProgram` registers `atExit`; whether every `std::exit` reachable while
  compile threads run is preceded by the before-exit hook (the 06.4 audit).
- The `test` binary's filter names for the JIT E2E suites.
- The build cost of `eco-run-tiertest`.
- A construct that lowers at `-O0` but raises an LLVM fatal error only at `-O2`.

## As built (2026-12-19)

Sub-steps 06.1 to 06.6 are built (06.4b does not exist: D2 = fresh pages, R-B3) and the targeted
tests are green; the held gates are in the front matter. The step report
(`/tmp/ecorun/tier-build/reports/step06.md` during the build) has the test counts and the full
measurement tables. Tiering stays opt-in (`--tier=on`); the default is off until step 10.

Coordinator rulings acted on: R-B1 (theta stays 10 ms, provisional, not re-tuned here), R-B2
(D3 = (a): tier work on idle compile threads, k = 2, effective 1 on 4 CPUs), R-B3 (D2 = fresh
pages: no `kTierPackWaitMs`, no `kTierLinksPerPause`, no 06.4b), R-B5 (scratch under
`/tmp/ecorun/tier-build/step06/`, kept inputs in `/tmp/ecorun/tier-build/keep/`), R-B6 (known
defects left alone: the tiny-nursery tenure-grant abort on Bench string-search, and the broken
`run-jit-run-e2e-quick` target), R-B8 (load gate only: 1-minute load below 1.5 at each start),
R-B9 (the untiered self-compile check against the references), R-B10, R-B11 (the names phase 6.5
needs; its detector variable is `ECO_RUN_TIER_TEST_DETECT`), R-B12 (gdb and signal 61), R-B13.

### Names as landed

| name | where | note |
|---|---|---|
| `TierState { Ineligible, Cold, Queued, Lowering, Linking, Hot, Abandoned, Cancelled }`, `tierStateName` | `runtime/src/jit/EcoTiering.h` | as the index's 3.2 |
| `tierThreadCount(threads, speculative, cpus)`, `tierEligible(ops, pinned, isData)` | `EcoTiering.h` | `constexpr`. **Deviation:** `tierEligible` takes the three facts, not a plan and a unit, so the header stays LLVM-free and plan-free; the engine computes them once per unit in `create` |
| `kTierThreadsMax` 2, `kTierMaxUnitOps` 2048, `kTierJobBytes` 32 MiB, `kTierFactsBytes` 160 MiB, `kTierSlabReserve` 64 MiB | `EcoTiering.h` | all provisional until 09 |
| `TierOff::{Level, OneThread, CoreSync, Census}` beside 05's | `EcoTiering.h` | `--verbose` reasons `level`, `one compile thread`, `membarrier`, `census` |
| `TierSelection { All, Half, Heads }` | `EcoTiering.h` | the test hosts' select |
| `UnitScheduler::requestTierUp(unit)`, `tierState(unit)`, `TierOptions` | `EcoUnitScheduler.{h,cpp}` | the one way detection reaches the scheduler |
| `LazyEngine::{prepareTier, lowerHot, publishHotUnit, stopTiering, tierThreads, tierEligible, tierEligibleUnits, tierState}` | `EcoLazyEngine.{h,cpp}` | `lowerHot` builds its request with `hotUnitRequestFor(plan_, unit, lowering_)` |
| `TierSeam { TierZeroLowered, HotBeforeLink, HotAfterLink, HotBeforeStores }`, `LazyEngineOptions::tierSeam` | `EcoLazyEngine.h` | **new, not in the plan:** fault-injection points for the unit tests; a plain `std::function`, null in every host |
| `LoadOptions::{tierSelect, tierDrainLimit, tierSync, tierHoldLower, tierSeam}`, `LinkedProgram::tierThreads` | `EcoProgramLoader.h` | plain fields; no shipped host sets them |
| `applyTierTestEnvironment`, `tierTestCheck`, `installTierExitChecker`, `kTierTestDrainLimit` (120 s) | new `runtime/src/jit/EcoTierTesting.h` | included only where `ECO_RUN_TIER_TESTING` is defined |
| `eco-run-tiertest` (library `EcoRunDriverTierTest`), the macro on `obj.EcoRunner`, `ecoc` and `test/jit/JitTierTestEnvTest.cpp` | `runtime/src/jit/EcoRun.cmake`, `runtime/src/codegen/CMakeLists.txt`, `test/CMakeLists.txt` | `eco-run-tiertest` is `EXCLUDE_FROM_ALL` and differs from `eco-run` only by the macro on the driver library |
| `ECO_RUN_TIER_TEST_SELECT`, `_SYNC`, `_DRAIN`, `_HOLD` | `EcoTierTesting.h` | read by the test hosts only; the shipped `eco-run` reads none (case `tier-test-env`) |
| targets `run-eco-run-tests-tier`, `run-eco-run-tests-tier-drain` | top-level `CMakeLists.txt` | the forced legs of the eco-run script (8th and 9th script arguments `tier [drain]`) |
| `test/jit/JitTierUpTest.cpp` (17 `JitTier/` cases), `test/jit/JitTierTestEnvTest.cpp` (2) | | **Deviation:** the plan's file name `JitTierTest.cpp` was taken by 03's publication tests |
| HEAP_106 (new); HEAP_102, HEAP_103, HEAP_105, SYS_009, SYS_014, CGEN_107, JITC_003 (amended) | `design_docs/invariants.csv` | SYS_014's amendment (the listener, the stop order, `hot.csv`'s states and `tier1_s`) is beyond the plan's list |

### Observability as landed

- `--verbose`: `eco-run: tier: on (to -O2, <k> threads, hot <theta> ms)`; `tier: off (<reason>)`;
  `tier: not tiering <head>: tier-0 ABI changed: <names>`; `tier: abandoned <head>: <reason>`;
  `tier: stopped (tier split facts: <why>)`; `tier: sampling off (timer)` (forced mode, whose
  tiering goes on without the timer); at exit `tier: <n> units tiered up of <m> queued (...)`.
- Report rows: `eco-run: tier-up units`, `eco-run: tier-up units abandoned`, `eco-run: tier exit
  wait` (26 rows in all).
- Unit log: `events.csv` first-line pairs `tier_level=2 tier_threads=<k> tier_eligible=<n>`; one
  `tier` row per tier job that ended (`unit,tier,,hot_s,start_s,lowered_s,published_s,,thread,
  object_bytes,none,<hot|abandoned|cancelled|fatal>`); a last row `-5,tier-check,...,entries=<n>
  first_calls_tier0=<n> published=<n>`; `code.csv` column `tier`; `objects.csv` kind `hot`;
  `hot.csv` state is the unit's tier state at exit, and its first line gains the pair `tier1_s`
  (**new, not in the plan**: sampled CPU in tier-1 bodies).
- A crash backtrace and the perf map name tier-1 code `__eco_hot.<f>`.

### Deviations from the plan

1. **Which threads are tier threads.** The plan fixes them as S+1..S+k. As built they are the
   first k compile threads above the speculative ones that are **not parked**: an absorbed LLVM
   fatal error parks its thread for ever, and with fixed numbers a parked tier thread would have
   taken its share of the tier work with it. HEAP_106 says so.
2. **The k = 0 fallback** (S >= 1) lowers a tier job whenever speculation has no job it may take,
   including while speculation is held back by its byte budget, not only "after speculation has no
   new job". Found by test: with the plan's rule a budget-bound speculation starved the tier queue
   for the whole run.
3. **`-O2 --tier=on` is `tier: off (level)`**, so the eco-run script's forced and sampling legs
   run at `-O0` (`$LV`); its other cases keep `-O2`.
4. **Eight eco-run script cases run untiered inside the forced legs** (`t0` / `$T0`): they assert
   tier-0 specifics (`__eco_body.` names in a crash report or the perf map, speculation counts)
   that a forced run legitimately changes: speculate-verbose, exit-now-speculate, perf-map-lazy,
   crash-null, crash-null-all-fp, crash-null-stubs, crash-long-name, crash-null-cached.
5. **Sync mode** lowers and links a unit's tier-1 object on the compile thread that serves its
   first call (thread 0 after main), before the unit is `Published`; speculation is off in sync
   mode.
6. **A `std::bad_alloc` while a tier job lowers** (before any link) abandons the unit with its row
   written; it does not end the run.
7. **Exit order:** the sample timer and the monitor stop **before** the scheduler closes (so
   nothing is queued while it closes), and `hot.csv` is written after it (so it has the final tier
   states).
8. **Tests of the plan's table not written:** `FactsSerial` (needs a counting thread pool);
   the cache-store half of `TierZeroAbiUnstable` (needs a fake cache; the "never queued for
   storing" rule is one branch in `cacheStore`); the census case of the engine-level `OffReasons`
   (`callCensusEnabled()` caches the environment once per process: covered at policy level and
   by the script); the "at most one link" timing detail of `TierDemandFirst`; an ASan child for
   `DestroyWithoutFinish` (the case runs under the normal build); a fatal error inside the backend
   stage of a tier job (no construct known that lowers at `-O0` and is fatal only at `-O2`; the
   fatal paths before the backend and during the link are tested through `TierSeam`).

### The exit audit (06.4, 14 A.8)

Every way the process ends while compile threads may run, and what stops tier work first:

| exit path | where | tier work stopped by |
|---|---|---|
| `main` returns | `runPreparedProgram` -> `finishRun` (`EcoRunDriver.cpp`) | `finishForExit` |
| `Process.exit` / `System.exit` (`std::exit`) | `system-kernel/src/eco-system/System/System.cpp:300` | `eco_run_before_exit_hook()` just before it -> `stopEngineBeforeExit` -> `finishForExit` |
| `eco_terminate_process` (`std::exit`): `Debug.todo`, crash with a message, `exitNow` | `runtime/src/allocator/RuntimeExports.cpp:3322` | the same hook, called at `:3312` |
| an LLVM fatal error, a failed link, an unresolved symbol, incomplete stack maps (`_Exit(125)`) | `EcoJitResolver.cpp`, `EcoRunDriver.cpp`, `EcoLazyEngine.cpp`, `EcoUnitScheduler.cpp` | nothing, by design: `_Exit` runs no destructor and no `atexit`, so no thread is joined or freed under |
| a fatal signal (SIGSEGV and the like) | the crash reporter, then the default action | nothing, by design (the process dies with its threads) |
| `runtime/src/jit/eco_jit_link_bench.cpp:85` (`std::exit`) | a bench tool, not a host of the lazy engine | not applicable |

No path was found on which `std::exit` (so static destructors) runs while tier work is in flight
without the hook before it; the script's `tier-exit-{return,set,now,crash}` cases and their
control pass in the forced legs, and the test hosts' exit checker ("tier test: tier work in flight
at exit", 125) never fired. No pre-main warm-up was added.

### Requires of phase 6.5 (its items 7 to 12)

| item | state |
|---|---|
| 7. detection reaches the scheduler only through `requestTierUp` | met: the monitor's over-listener calls it; no scheduler file names `HotSampler`; the engine names it once, in `create` |
| 8. tier-0 requests in `LazyEngine::request`, tier-1 with `hotUnitRequestFor(plan_, unit, lowering_)` | met (`lowerHot`); no tier-0 `UnitRequest` is copied |
| 9. eligibility and the resolved policy known in `create` | met: `tierEligible_` and the policy are set in `create`, readable through `tierEligible(u)`, `tierEligibleUnits()`, `tierPolicy()` before `start()` |
| 10. `hot.csv` rows and `tier` rows | met: one `hot.csv` row per unit with a score, `over_s` for every verdict whether or not its job ran; one `tier` row per tier job that ended, with the four times |
| 11. one function reads the test variables; `eco-run-tiertest` differs only by the macro | met (`applyTierTestEnvironment`; the same driver sources) |
| 12. `ECO_RUN_TIER_HOT_MS=3600000` keeps sampler and monitor running and queues nothing | met (only 0 is forced mode). Checked by hand on `GcChurnRun` (18 samples, 0 units over, 0 queued, no `tier` row, `tier-check ... published=0`; the same run at 10 ms tiers 1 unit); no script case runs at 3600000 |


### Measured (12 CPUs, load gate 1.5, serial; full tables in the step report)

| job | untiered `-O0` | untiered `-O2` | tiered from `-O0` | prototype (01) | bar |
|---|---|---|---|---|---|
| compiler self-build, optimized compiler MLIR, wall | 149.62 / 150.22 s | 142.41 / 143.21 / 141.78 s | 108.53 / 107.82 / 108.77 / 108.30 / 108.27 s | 111.3 s | 126.31 s: met |
| the same, user+sys | 269.9 s | 387.6 s | 246.5 to 249.9 s | | |
| the same, dev-mode compiler MLIR, wall | 178.01 s | 170.66 s | 134.60 / 133.79 s | 139.2 s | 159.35 s: met |
| the same on 4 CPUs (`taskset -c 0-3`), optimized MLIR, wall | 159.89 s | 173.79 s | 117.97 / 117.85 s | 119.9 s | |
| Hello build, wall (3 runs each) | 30.63 / 30.45 / 30.14 s | | 30.30 / 30.31 / 30.78 s | | 31.67 s: met |
| Bench jit-core, 26 workloads, geomean of medians | 190.5 ms | 88.0 / 88.6 ms | 96.2 / 96.1 ms (1.093x and 1.085x of `-O2`) | | 1.10x: met, narrowly |

A tiered self-build tiers 818 to 832 units (943 and 981 with the dev-mode MLIR) with 15.0 to 15.6 s
of tier lowering; none was abandoned or cancelled; publication follows the hot verdict by 13 ms
(median) and 55 to 70 ms (p95), and by 1.3 to 1.7 s for the first units, which wait for the tier
split facts. Tier-1 code is 1.5 MB in about 940 fresh pages (3.7 MiB), against a reserve of 64 MiB
and a slab of 1536 MiB. Peak RSS is unchanged (10.5 GiB either way). The exit wait was 0.5 to
1.4 ms. Every output was equal to the untiered one.

Two things 09 should know. **`kTierMaxUnitOps` costs Bench its worst workload:** `dc-list-mapn`
spends 0.72 s of its 0.95 s in one function of 8036 ops, which is ineligible, and runs at 2.6x of
`-O2` (160 ms against 61). **The tier split facts delay the first tier-ups of a short run:** on
Bench they take 0.18 s, so `array-map-captured` (32 ms a run at `-O2`) gets its tier-1 code 0.4 s
after `main`, when most of its timed runs are over (60 ms against 32). Its later runs still
take about 52 ms in a single diagnostic run, which the delay does not explain; not looked into.
