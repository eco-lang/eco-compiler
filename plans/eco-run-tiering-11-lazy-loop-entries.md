---
status: done
updated: 2026-12-20
---

# `eco run` tiering, step 11: lazy loop entries for hot loop swapping

Step 11 of the series indexed in `plans/eco-run-tiering.md` (the index). Added by user ruling U9
(2026-12-20, `/tmp/ecorun/tier-build/RULINGS.md` R-B27): "Lets keep loop swapping behind a switch
for now. Add a new step to the plan, 11, for the implementation of lazy entries, and then measure
with lazy swapping on vs off, and compare." Its sub-steps are named E0-E11.

Kind: **product code behind a test-only switch, plus a measurement** (the form of phases 6.5 and
8.5). It builds on phase 8.5 (`plans/eco-run-tiering-08x5-loop-swapping.md`, called "8.5" below)
and changes no default.

"Verified" below means read in the code or checked on an existing artifact on 2026-12-20, in the
tree as step 10, the end-of-series gates and the R-B25 test-side changes left it. Another agent is
changing the eco-run driver for user ruling U8 (dev mode tiers by default) while this plan is
written; file:line references into `EcoLazyEngine.cpp`, `EcoRunDriver.cpp` and the test scripts
may move. E0 re-finds them. Anything not checked is marked **UNVERIFIED**.

**Terms** (8.5's terms hold: *activation*, *loop*, *header*, *latch*, *back edge*, *translated IR*,
*live-in*, *swap site*, *loop entry*, *transfer area*, *transfer*).

- *Eager entries*: 8.5 as built. Every tier-1 object of a unit with swap sites carries one loop
  entry per admitted loop, and the unit's one swap word arms all its sites at once.
- *Lazy entries*: this step. A tier-1 object carries no entries. One loop's entry is lowered, as an
  object of its own, only when tier-0 code asks for it.
- *Site number* `K`: a site's index in the unit's swap facts (`LoopSwapFacts::entries`, unit
  order), as in 8.5. One per admitted loop; a loop with two latches has two back edges and one `K`.
- *Loop word*: one 8-byte word per site, in the swap page. Lazy sites test it instead of the unit's
  swap word.
- *Unit region*: the words of one unit in the swap page under lazy entries: its transfers word,
  then one loop word per possible site.
- *Entry object*: a tier-1 object that defines one loop entry `__eco_loop.<k>.<f>` and nothing else.
- *Entry job*: a tier thread lowering one entry object, then compile thread 0 linking it.
- *Want*: the engine's store, at a unit's tier-1 publication, that turns a loop word from 0 into a
  countdown `N`. *Request*: tier-0 code's store of 0 when the countdown ends. *Arm*: the engine's
  store of the entry's address. *Never*: the engine's store of `kLoopWordNever`, only in the wait
  mode (below).
- *Seen*: the monitor thread observed a request.
- *Wait mode*: the deterministic test mode `lazy-only`, in which tier-0 code waits at the
  requesting back edge until its loop is armed or refused.

---

## Goal

1. **A unit goes hot and is lowered at `-O2` exactly as without swapping.** Under the new modes its
   tier-1 request carries no loop-swap form: the tier-1 unit object is byte-identical to the one a
   run with swapping off makes, and shares its cache entry.
2. **Tier-0 code keeps a cheap check on each admitted back edge**: a volatile load of its loop's
   own word, a compare and a branch that is not taken while the word is 0. Its loop word is 0 for
   the whole run unless its unit becomes hot.
3. **A running call asks for one loop's entry.** At its unit's tier-1 publication the engine sets
   each of the unit's loop words to a countdown. Tier-0 back edges count it down on the cold path;
   the back edge that reaches 0 has requested that loop's entry and goes on in tier-0 code.
4. **One entry is lowered and published.** The monitor thread sees the request on its next round
   and asks the scheduler for an entry job. A tier thread lowers just that loop's entry (an entry
   object); compile thread 0 links it on fresh pages and arms that one loop word.
5. **The call transfers at a later back edge**, exactly as an eager transfer does (8.5 Design 3-5).
6. **A switch, test hosts only.** `ECO_RUN_TIER_TEST_SWAP` gains `lazy`, `lazy-check` and
   `lazy-only`. The eager values `check`, `on`, `only` stay as built, for comparison. Default `off`;
   with `off` every object, key, hash and leg is as before.
7. **A measurement with a verdict rule fixed in advance**: off, lazy, eager and the lazy check
   alone, on the long-loop separators, the optimized self-compile, Bench jit-core and the Hello
   build.

Expected (stated as an expectation, not a result): the long-loop win of eager entries stays
(OneLongCall 8.5 s to about 5.2 s), and the cost on ordinary programs falls from eager's +3 to 5 %
wall to about the check's 1 %, because the self-compile asks for about a hundred entries instead
of lowering about two thousand.

Under U3 no figure stops the step. A wrong output, a failing test or a soundness failure does.

### Non-goals

- No change to detection, thresholds, `kTierHotCalls`, the unit tier-up or the scheduler's unit
  states. No new unit `TierState`.
- No shipping: no product spelling, no default, no `docs/` or `--help` text. Shipped hosts never
  set the switch.
- No caching of entry objects in this step (Design 6, decision D6).
- No transfer anywhere but a back edge; no deoptimisation; no third level (8.5's non-goals).
- No new eco dialect op, no compiler change, no MLIR pipeline change, nothing under
  `runtime/src/allocator/`.
- No removal of eager entries. Eager modes keep working, objects byte for byte (E0's hashes).
- Linux x86-64, base level 0 only, as 8.5 (8.5 Design 9).

---

## Depends on / provides

**Depends on** (all verified as built): 8.5 (`planLoopSwaps`, `addLoopSwapSites`,
`addLoopEntries`, `checkLoopSwapSites`, `SwapPage`, the swap facts and their facts section, the
link-time name rules, `TierSwap`, `ECO_RUN_TIER_TEST_SWAP`, CGEN_109, HEAP_107); 03 (`publishHot`'s
order, `LinkPlacement::FreshPages`, `CoreSync::beforeRedirect`, HEAP_105); 06 (`UnitScheduler`
tier queues, tier threads, thread 0 as the only linker, `finishForExit`, `stopTiering`,
`absorbFatalOnThisThread`, HEAP_106); 6.5 (`HotMonitor`, `CountSource`, the counter page as the
model of a plain-store word read by the monitor, CGEN_108); 07 (`CachedKind`, `cacheLookup`;
nothing new is cached); 08 (object listeners take every named code symbol; `CrashLoweringKind`);
step 10 and U8 (tiering on by default in eco-run; the test host `eco-run-tiertest`).

**Provides** (names fixed here; E1 may rename only with a note in "As built"):

| name | meaning | where |
|---|---|---|
| `TierSwap::{Lazy, LazyCheck, LazyOnly}`; names `lazy`, `lazy-check`, `lazy-only` | the new modes | `runtime/src/jit/EcoTiering.h` |
| `LoopSwap::{LazySites, Entry}`; names `lazy-sites`, `entry` | the new request forms | `runtime/src/codegen/EcoObjectLowering.h` |
| `UnitRequest::loopEntry` (`std::string`, seventh field, keyed by a line only when not empty) | the one entry an `Entry` request lowers | `EcoUnitLowering.h`, `EcoUnitLoweringKey.cpp` |
| `LoopSwapFacts::siteDigests` | per site, the digest of that loop's plan text | `EcoObjectLowering.h` |
| `kSwapRequestsName` = `"__eco_swap_requests"`, `kSwapWaitName` = `"__eco_swap_wait"`, `kLoopWordLimit` = 65536, `kLoopWordNever` = 65535 | names and word values | `EcoObjectLowering.h` |
| `kTierLoopRequestAfter` = 4096 (**provisional**, E10 checks it), `kTierLoopRequestAfterMax` = 65534 | the countdown `N` | `EcoTiering.h` |
| `addLazyLoopSwapSites`, `addLoopEntry`, `checkLoopSwapSites(m, minSites, lazy)` | the lazy site; one entry; the post-backend check | `runtime/src/codegen/EcoLoopSwap.{h,cpp}` |
| `SwapPage` unit regions, `wantLoop`, `armLoop`, `neverLoop`, `loopWord`, `requests`, `setWait`; `LoopRequestScanner` | the words and the LLVM-free request scan | `runtime/src/jit/EcoLoopSwapPage.{h,cpp}` |
| `EntryState`, `entryStateName`, `UnitScheduler::requestLoopEntry`, `entryState`, `TierOptions::{entrySites, lowerEntry, publishEntry, droppedEntry}` | entry jobs | `EcoUnitScheduler.{h,cpp}` |
| `LazyEngine::{scanLoopRequests, lowerLoopEntry, publishLoopEntry, loopSiteId}` | the engine's side | `EcoLazyEngine.{h,cpp}` |
| `HotMonitor::Config::afterPoll` | a callback after each poll round, on the monitor thread | `EcoHotSampler.{h,cpp}` |
| `LazyEngineOptions::tierLoopRequestAfter` (0: the constant), `TierSeam::{EntryLowered, EntryBeforeLink}` | test fields | `EcoLazyEngine.h` |
| `LazyTotals::tierLoop*` (below), `TierTestSnapshot` loop fields | totals | `EcoUnitScheduler.h`, `EcoTiering.h` |
| `ECO_RUN_TIER_TEST_SWAP=…|lazy|lazy-check|lazy-only`, `ECO_RUN_TIER_TEST_LOOP_AFTER=<n>` | test-host switches | `EcoTierTesting.h` |
| unit log: `objects.csv` kind `loop`; `events.csv` row `tier-loop`; pairs added to the `tier-swap` row | | `EcoLazyEngine.cpp` |
| `eco-native-lower-check --swap-sites=lazy`, `--lazy-entries` | tool dumps | `EcoNativeLowerCheck.cpp` |
| CGEN_110 `JitLazyLoopEntries`, HEAP_108 `JitLazyLoopArming` | new invariant rows (reserved, "For the index") | `design_docs/invariants.csv` |
| `benchmarks/eco-run-tiering-swap/results-lazy.md`, `runs-lazy.csv` | the record | |

---

## Current state (verified 2026-12-20)

### What eager entries cost, and why

- 8.5's decision record (`plans/eco-run-tiering-08x5-loop-swapping.md:1009-1035`) and
  `benchmarks/eco-run-tiering-swap/results.md`: under count-loops, swapping `on` made the
  self-compile 105.66/105.50 s into 108.74/110.54 s (CPU 266 to 295-299 s), Bench whole list
  91.87 to 94.23 ms, Hello 31.27 to 31.84 s; OneLongCall 8.53 to 5.15 s, LongCalls 5.54 to 5.13 s.
  The check alone (`check`) cost about 1 % on the self-compile (106.67/106.87 s) and 0 % on Bench
  (91.83 ms).
- Step 10 confirmed it (`/tmp/ecorun/tier-build/reports/step10.md`, section 5 D): self-compile
  103.14 off vs 107.12 s on (CPU 265 vs 300, tier lowering 36.3 vs 63.0 s); Bench 88.26 vs 93.34
  ms; OneLongCall 8.54 vs 5.12 s.
- The cause is the entries, not the check (`reports/step08x5.md` section 6): tier lowering 33.0 to
  55.3 s and tier-1 text 2.98 to 5.52 MB on the self-compile, for **903 armed units and 108-123
  transfers**. Bench: 108 armed units, 59 transfers; Hello: 13 armed, 0 transfers.

So about 2,000 entries are lowered on the self-compile and about a hundred are ever entered.

### The eager code that this step builds on

- **Planner.** `planLoopSwaps(Function&)` (`runtime/src/codegen/EcoLoopSwap.cpp:244-446`) admits
  loops on the translated IR and writes one text line per admitted loop plus a `function` line
  (`:422-443`); `LoopSwapLoop::number` is the loop's preorder index among all loops of the function
  (`:272-282`), so `__eco_loop.<k>.<f>` names a loop independently of which others were admitted.
- **Eager site.** `addLoopSwapSites` (`EcoLoopSwap.cpp:475-563`): per back edge a `check` block
  (`load volatile ptr @__eco_swap.<head>`, never-taken branch, `:512-516`) and a cold `swap` block
  that adds 1 to the unit's transfers word (word + 8, `:519-522`), stores the live-ins into
  `__eco_swap_area`, reloads the word, loads `table[K]` and makes the `musttail`
  `gc-leaf-function` `eco-swap-site` call (`:533-556`). The word is declared `[2 x i64]` (`:493`).
- **Eager entries.** `addLoopEntries` (`EcoLoopSwap.cpp:565-650`) clones each owned function once
  per admitted loop, keeps its linkage (`:584-587`), loads live-ins from the area, rewrites
  enclosing-loop definitions with `SSAUpdater` (`:616-633`) and removes unreachable blocks.
- **Request forms.** `enum class LoopSwap { None, Sites, Entries }` and `LoopSwapFacts { digest,
  entries }` (`runtime/src/codegen/EcoObjectLowering.h:76-116`); `kSwapAreaWords` 32,
  `kSwapMaxLoops` 4 (`:99-100`). `UnitRequest::loopSwap` (`EcoUnitLowering.h:84-89`);
  `kUnitRequestFields = 6` and the key line `loopSwap=` (`runtime/src/jit/EcoUnitLoweringKey.cpp:29,
  166-168`). The facts section `swap` is optional and last (`runtime/src/jit/EcoUnitDigest.cpp:96,
  143-149, 191-219`).
- **Lowering.** `lowerUnitModule` refuses `Sites` with the hot prefix, `Entries` without it and
  either for the data unit (`EcoUnitLowering.cpp:342-349`), applies the form right after the
  translated ABI is recorded (`:400-423`), exports entries (`:433-436`), checks each entry's ABI
  against its function's (`:480-490`) and calls `hotObjectRefusal` with bodies and entries
  (`:495-501`).
- **Engine.** The mode is fixed in `create` for eligible units at base level 0
  (`runtime/src/jit/EcoLazyEngine.cpp:440-446`); `request(unit)` sets `Sites` (`:1024-1025`);
  `start` takes the swap page from the slab and defines `__eco_swap_area` and one
  `__eco_swap.<head>` per sited unit as absolute symbols (`:1197-1220`); `linkAndPublish` allows a
  unit only its own word and the area (`:1525-1557`) and keeps its facts (`:1585-1593`);
  `publishHot` refuses a unit published hot before (`:1723-1724`), allows the area only with
  entries (`:1751-1763`), compares facts (`:1792-1800`), fills the table (`:1830-1841`), and after
  the barrier and slot stores arms the unit word with one release store (`:1877-1892`); `lowerHot`
  sets `Entries` unless the mode is `Check` (`:2278-2282`).
- **Swap page.** `SwapPage` (`runtime/src/jit/EcoLoopSwapPage.h:38-69`, `.cpp:19-49`): the area,
  then 16 bytes per unit (swap word, transfers word); `arm` is a release store.
- **Scheduler.** `TierState` (`runtime/src/jit/EcoUnitScheduler.h:82-91`), `TierOptions`
  (`:105-163`), queues `tierQueue_`, `tierLinkQueue_` (`:630`). Thread 0 links tier objects when no
  demand or publish item waits (`EcoUnitScheduler.cpp:355-361`); `requestTierUp` takes only the
  mutex (`:911-923`); `tierTurn`/`runTier`/`runTierLink`/`runTierSync` (`:1036-1204`);
  `finishForExit` drops the tier link queue and cancels tier jobs (`:790-809`);
  `absorbFatalOnThisThread` marks a tier job's unit Abandoned (`:847-856`).
- **Monitor.** `HotMonitor` polls its source every `kTierMonitorPeriod` = 10 ms
  (`EcoTiering.h:79`; `EcoHotSampler.cpp:514-532`); under counting `tierCountScanNs` sets the
  period (`EcoLazyEngine.cpp:474-475`), and the test host sets it with
  `ECO_RUN_TIER_TEST_COUNT_SCAN_MS` (`EcoTierTesting.h:169-175`).
- **Call forms.** Calls of hidden declarations and hidden `available_externally` copies become
  volatile slot loads and indirect calls (`applyLazyCallForms`, `runtime/src/codegen/
  EcoBackend.cpp:924-960`); only `names.owned` definitions are renamed to the body prefix
  (`renameLazyUnitBodies`, `:970-1004`). Calls between functions of one unit are direct (CGEN_106),
  so after a tier-up a still-running tier-0 activation keeps calling its siblings' tier-0 bodies.
- **Test switch.** `ECO_RUN_TIER_TEST_SWAP=off|check|on|only`, `only` needs sync
  (`runtime/src/jit/EcoTierTesting.h:63, 176-188`); per-program check for `only`
  (`:230-239`); swap log line (`:211-222`). Script selector `ECO_RUNNER_TESTS_TIER_SWAP=check|on`
  (`test/eco-run/run-eco-run-tests.sh:72-104`). The variable is run-only by the `ECO_RUN_` prefix
  (`runtime/src/jit/EcoRunCacheEnv.def:28`).
- **Tests as built.** `test/jit/JitSwapTest.cpp` (5 cases: `ObjectsAndFacts`, `TransferMidCall`
  `:366-416`, `OnlyMode` `:424-452`, `PlansDiffer`, `ForeignNamesRefused`); a probe kernel lets a
  test publish at a fixed iteration from another thread, which is how a test gets a deterministic
  transfer without a timed wait. TSan arm `swap` (`test/jit-tier-tsan/tier_race.cpp:556-617`).
  Scheduler tier tests are in `test/jit/UnitSchedulerTest.cpp:1457-1469`; its TSan driver
  `test/jit-scheduler-tsan/scheduler_race.cpp` (`tierRound`, `:262`).
- **Collector fact** (R-B20, HEAP_107): no collector needs mutator roots between statepoints; the
  only root walk runs on the owner thread at a statepoint. `design_docs/theory/runtime/
  garbage-collector.md:70`: "The collector never stops the mutator from outside … a loop that does
  not allocate … never needs to stop."

### Numbers that size the design

- Loops per unit, from 8.5's census (`/tmp/ecorun/tier-build/step08x5/census2/*/swap-census.txt`,
  admitted loops only): compiler 12,550 admitted loops in 5,533 units, 1 per unit in 2,826 units,
  4 in 1,739, more than 8 in 12, **at most 17**; Bench 965 units, at most 7.
- The compiler's plan: 74,265 units and 81,357 functions (an old unit log,
  `/tmp/ecorun/pred/runs/c-help.plan.csv`; the count moves a little with the compiler).
- The code slab is 1.5 GiB by default (`runtime/src/jit/CodeSlab.h:58`); `kTierSlabReserve` is
  64 MiB (`EcoTiering.h:40`). A FreshPages link costs at least one 4 KiB page (R-B10).

---

## Design

### 1. The request path: a plain store, seen by the monitor

**Recommended: (R1) the cold block writes its loop word and one page-wide counter with plain
stores; the monitor thread scans for requests after each of its rounds.** No call, no lock, no
system call and no heap allocation on the mutator; no new safepoint; the hot path stays one load,
one compare and one branch.

- A lazy site's cold block, on a loop word that holds a countdown value `c` (1 <= `c` < 65535),
  stores `c - 1`. When it stores 0 it has requested its loop's entry: it adds 1 to the page-wide
  requests word `__eco_swap_requests` (plain load, add, store) and goes on to the header.
- After every poll round the monitor calls `HotMonitor::Config::afterPoll(nowNs, last)`. The
  engine's callback, `LazyEngine::scanLoopRequests(/*forward=*/true)`, reads the requests word
  (relaxed); when it changed since the last round, it reads (relaxed) the loop word of each site
  in the *wanted list* (sites the engine wanted and has not seen requested); each word that reads
  0 is seen: it leaves the list, its seen time is recorded, and `UnitScheduler::requestLoopEntry
  (unit, site)` queues an entry job (it takes only the scheduler mutex, like `requestTierUp`).
- **Repeated back edges do not re-request**: after the request the word is 0, which the check
  never branches on. The loop runs at the plain check's cost until it is armed, and for ever if it
  never is.

The detection is a heuristic in the same sense as the counters (CGEN_108): a stale read delays a
request by one round (10 ms) and changes nothing else.

**Rejected:**

- **(R2) A call into the runtime from the cold block** (`eco_tier_request_loop(site)`, gc-leaf).
  It would request at once instead of within 10 ms. Rejected: it puts a call, a new runtime symbol
  and a mutex the compile threads also take into tier-0 code; the cold block would then need its
  own argument for HEAP_107's "no call between the first store into the area and the last load
  out of it" (true, since the request path stores nothing into the area, but one more thing to
  keep true); and 10 ms is negligible for a loop worth swapping (it must run for longer than an
  entry takes to lower and link anyway).
- **(R3) A signal, an `eventfd` or a futex wake from JIT code.** A system call from generated code;
  rejected outright.
- **(R4) Keep the unit's one swap word as the gate and give it a per-unit table of per-loop states**
  (the eager layout with states in the table). Two dependent loads on the hot path, and once the
  unit word is non-zero every back edge of every loop of the unit takes the cold path until that
  loop is armed or refused, and for ever when a loop is refused. Rejected for R1's per-loop word.
- **(R5) Let the latch counter decide** (under count-loops the unit's counter keeps growing from
  tier-0 code after the tier-up). The counter is per unit, not per loop: it cannot say which loop
  runs, and it mixes loop turns with entries of sibling bodies. It does not exist under the
  sampler. Rejected; the policy is the per-loop countdown of Design 5.

### 2. The words, their states and their memory order

**Layout.** Under a lazy mode `SwapPage::create(slab, areaWords, wordsPerUnit, error)` takes, from
the slab in `start` before any unit is linked (as today):

```
area           kSwapAreaWords words           __eco_swap_area
requests       1 word                         __eco_swap_requests
wait           1 word                         __eco_swap_wait
unit regions   for each unit u with sites:    __eco_swap.<head public name of u>
                 word 0: transfers
                 words 1 .. B(u): loop words, site K at word 1 + K
```

`B(u) = kSwapMaxLoops x members(u)`, the most sites `planLoopSwaps` can admit in `u` (at most 4
per function), known from the plan in `create`. For the compiler that is about 325,000 loop words
(2.6 MB of the 1.5 GiB slab, untouched pages cost no memory); the census shows at most 17 used per
unit. A tier-0 object with more than `B(u)` sites is refused at link (it cannot be made by
`planLoopSwaps`; the check is a guard). Under the eager modes the layout stays 8.5's (area, then
16 bytes per unit) and so do the symbols. A *site id* (the scheduler's index of a site) is
`siteBase[u] + K`, where `siteBase` is the running sum of `B(u)`.

**Rejected:** allocating each unit's exact region at its tier-0 link and defining its symbol then
(saves the bound, but adds symbol definitions after `start`, a second-definition problem for a
unit relinked after a `LinkLeftNoTrace`, and an arena that can run out); one fixed number of words
per unit (wastes more than the bound for small units and drops sites of the 12 units above 8).

**Values of a loop word** (one 64-bit word, read and written whole):

| value | meaning | written by |
|---|---|---|
| 0 | idle: never wanted, or requested and not armed, or refused | initial; the mutator's request store |
| 1 .. 65534 | countdown: wanted, `c` back edges to go | the engine's want (once); the mutator's `c - 1` |
| 65535 (`kLoopWordNever`) | wait mode only: this request ends without an entry | the engine, only after it saw the request |
| >= 65536 (`kLoopWordLimit`) | armed: the entry's address | the engine, only after it saw the request |

Slab addresses are far above 65,536 (the slab is an `mmap` reservation); `armLoop` asserts it.

**Who writes when.** The engine writes a loop word at most twice: want (0 to `N`, once, at the
unit's tier-1 publication) and then, only after the monitor saw that word read 0 after the want,
arm (to the address) or never (wait mode only). The mutator writes a loop word only after it read a
countdown value (store `c - 1`) or `kLoopWordNever` (store 0, wait mode). So no two threads ever
store to one word without an order between them:

- the want store happens before the site joins the wanted list (both on thread 0, the list under
  its own mutex), and the monitor reads the list under that mutex, so a 0 the monitor reads
  afterwards is the mutator's request, not the initial 0 (read-read and write-read coherence);
- the monitor's load that read the request happens before (through the scheduler's mutex, the
  tier thread, the link queue) thread 0's arm store, so the arm comes after the request in the
  word's modification order and no later mutator store exists (the mutator stores again only after
  reading a countdown or `kLoopWordNever`, which coherence no longer lets it read).

**Memory order.** Mutator side: plain stores and volatile loads in JIT code (on x86-64 a load has
acquire semantics); the TSan model uses relaxed atomics for them, as for the counters. Engine:
want and never are relaxed stores (they carry no payload); the arm store is a release store made
after the link, the stack-map and unwind registration, the publication hooks and
`membarrier(SYNC_CORE)` (`CoreSync::beforeRedirect`). That is HEAP_105's argument for a slot,
applied to one more word: a core that reads the address has executed a full barrier and a
core-serialising instruction after everything the entry's code needs was written. The monitor's
reads (requests word, loop words) are relaxed. The page-wide requests word is written by the
mutator only.

**Arming while the mutator is at that very back edge.** The mutator's check reads 0 (it goes on in
tier-0 code and transfers at the next back edge) or the address (everything is published). It
cannot read a half-written value (an aligned 8-byte store).

### 3. The lazy swap site (tier 0)

`addLazyLoopSwapSites(module, owned)` (form `LoopSwap::LazySites`) runs where `addLoopSwapSites`
runs (`EcoUnitLowering.cpp:400-406`) and admits loops with the same `planLoopSwaps`. On each back
edge of each admitted loop `K` of the unit:

```
latch:                                     ; as before, its edge to the header moved:
  %w = load volatile i64, ptr <word K>     ; gep [1+S x i64] @__eco_swap.<head>, 0, 1+K
  %nz = icmp ne i64 %w, 0
  br i1 %nz, label %swap.K, label %header  ; branch weights: never taken
swap.K:                                    ; cold; also reached again from spin.K
  %e = load volatile i64, ptr <word K>
  %addr = icmp uge i64 %e, 65536
  br i1 %addr, label %go.K, label %state.K
state.K:
  %nv = icmp eq i64 %e, 65535
  br i1 %nv, label %never.K, label %count.K
never.K:                                   ; wait mode only
  store volatile i64 0, ptr <word K>
  br label %resume.K
count.K:
  %c = sub i64 %e, 1
  store volatile i64 %c, ptr <word K>
  %req = icmp eq i64 %c, 0
  br i1 %req, label %request.K, label %resume.K
request.K:
  ; requests word += 1 (plain load, add, store of @__eco_swap_requests)
  %wait = load volatile i64, ptr @__eco_swap_wait
  %sync = icmp ne i64 %wait, 0
  br i1 %sync, label %spin.K, label %resume.K
spin.K:                                    ; wait mode only: until armed or never
  %s = load volatile i64, ptr <word K>
  %idle = icmp eq i64 %s, 0
  br i1 %idle, label %spin.K, label %swap.K
resume.K:
  br label %header                         ; header phis: the latch's values, as from the check
go.K:
  ; transfers word += 1; live-in stores into @__eco_swap_area; reload <word K> as ptr;
  ; musttail call <f's type> %entry(args) "gc-leaf-function" "eco-swap-site"; ret
```

- `S` is the unit's site count; every new block is named `eco.swap.*`.
- `go.K` is 8.5's cold block from its live-in stores on (same stores, same argument passing with
  `poison` for parameters the loop does not use, same call-site attributes, same `ret`), with the
  entry address taken from the loop word instead of `table[K]`.
- The header gets two new predecessors (the check block and `resume.K`) in place of the latch;
  each header phi takes the latch's incoming value on both.
- **No call in any `eco.swap.*` block except the swap call.** So none is a statepoint, and the
  transfer's GC argument (HEAP_107: no collection between the first store into the area and the
  last load out of it) is unchanged: the area is written only in `go.K`, after any spin.
- The spin has no `pause`: an intrinsic call there would need its own RS4GC argument. It runs only
  in wait mode.
- Its new undefined symbols are exactly the unit's region, the area, the requests word and the wait
  word; it defines no data (as 8.5's sites).
- `checkLoopSwapSites(m, minSites, /*lazy=*/true)` additionally refuses (CGEN_110) a call other
  than the swap call in a block named `eco.swap.*`, after the backend.
- **The hot-path cost** is the same three instructions as eager (`mov`, `cmp`, `jne` on
  `List.foldl` at `-O0`, 8.5 L4); E3 disassembles the same function to confirm and records the
  bytes. Under count-loops the spin is a loop of its own and gets a latch counter
  (`addUnitCounters` runs after); harmless, wait mode only.

### 4. What is lowered for one entry: an entry object

**Recommended: (O1) a separate tier-1 object per requested loop**, lowered from the tier-1 unit
module, so the split facts, import copies and the translated IR of the loop's function are those of
the unit's tier-1 object, and the loop's plan text, and its digest, match the tier-0 site's
(CGEN_107: the owned definitions of the two modules differ only in attributes, and the plan text
holds none).

The entry job (`LazyEngine::lowerLoopEntry(unit, site, queuedAt, cancel)`, on a tier thread):

1. `buildUnitModuleFor(*module_, *tierFactsUsed_, plan_, unit)`, as `lowerHot` does.
2. `lowerUnitModule` with the request `hotUnitRequestFor(plan_, unit, lowering_)` changed to:
   `loopSwap = LoopSwap::Entry`, `loopEntry = "__eco_loop.<k>.<f>"`, `moduleName =
   "eco-loop-<k>.<f>"`. Inside, after the translated ABI is recorded:
   - `addLoopEntry(m, owned, entry)`: `planLoopSwaps(f)`; the admitted loop numbered `k` or an
     error ("loop not admitted", the facts check then refuses nothing because nothing was made);
     the clone, built by the same code as eager (E4 refactors `addLoopEntries` into a loop over
     `addLoopEntry`, eager output byte-equal); facts `{digest = site digest of loop k, entries =
     {entry}, siteDigests = {site digest}}`.
   - **Isolation**: every owned function becomes, before the backend runs, either a hidden
     `available_externally` definition (if the entry reaches it by direct calls, transitively) or a
     hidden declaration (otherwise; its body deleted). `f` itself is one of them. `names.owned` and
     `names.bodies` are empty and `info.exports = {entry}`. The backend then treats the members as
     it treats another unit's import copies: the optimiser may inline them, and every call it did
     not inline becomes a slot call (`applyLazyCallForms`), which after the unit's tier-up reaches
     the `__eco_hot.` bodies; every non-callee use of a member names its stub (CGEN_106).
   - The ABI check of the entry against `f`'s translated ABI (8.5's), `hotObjectRefusal(object,
     {entry})`, the gc report, no counting form (refused), no other form.
3. The result is kept as `entryLowered_[site]` (single writer, single reader, as `tierLowered_`).

The entry code differs from the eager clone in one way: a sibling call the optimiser did not
inline is an indirect call through the slot instead of a direct call. Measured by E10's
OneLongCall and LongCalls rows against eager.

**Rejected:**

- **(O2) Re-lower the whole unit with that entry added and publish it as the unit's tier-1 object
  again.** Every request costs a whole-unit `-O2` lowering (the eager cost per unit again, per
  request), a second whole tier-1 object, a second redirect of every slot of a Hot unit, and a
  `TierState` that leaves `Hot`. Rejected.
- **(O3) Lower all the unit's entries at the first request.** Most of the eager cost comes back
  for units whose other loops never run. Rejected.
- **(O4) Keep the members as owned definitions with local linkage** (direct calls kept). Their
  non-callee uses would name the local copy, not the stub, breaking CGEN_106's "every function
  address is its stub", unless the renaming is extended to a third prefix. Rejected for O1's
  import-copy treatment, which reuses an existing path.

**What a second object of a Hot unit needs** (all checked against the code named in Current state):

- *Object size*: one function plus what the optimiser inlined; at least one 4 KiB page per link
  (R-B10), about 0.4 MB of slab for a hundred entries.
- *Lowering time*: the whole unit module is still cloned and translated (stage 1 and translation
  are per unit), but only the entry and the members it reaches are optimised and only the entry is
  emitted. E4's tool run records it per entry against the unit's tier-1 lowering. **UNVERIFIED**
  until then.
- *GC leaf ledger*: `ledger_.check(report)` and `checkRelower(report)` (a stamped `f` needs a
  stamped entry, 8.5's rule), then `commitRelower` (leaf declarations only), as `publishHot` does.
- *Stack maps and unwind data*: registered by the FreshPages link, as for any tier-1 object; an
  entry frame is walked by its own records.
- *Unit state*: no new `TierState`. The unit stays `Hot`; each site has an `EntryState` in the
  scheduler (Design 7). `publishHot`'s "already published hot" refusal stays; entry objects go
  through `publishLoopEntry`, a third publication path.
- *Code map, perf map, jitdump, gdb*: the object listeners take every named code symbol (08), so
  `__eco_loop.<k>.<f>` appears under its raw name, as in eager. The publication hooks run with tier
  1 (the sampler's `UnitCodeIndex` is a range log, `EcoHotSampler.h:186-226`, so a second tier-1
  range of a unit is attributed to the unit's tier 1). Hooks and their tests must accept more than
  one tier-1 publication of a unit (true of every hook in the tree: they record or count).
- *Unit log*: `objects.csv` gets one row of kind `loop` (`loop,<unit>,<code start>,<code bytes>,
  <data start>,<data bytes>,<time>,<sha>`); `code.csv` gets no row (it stays one row per body and
  tier); `events.csv` gets one `tier-loop` row per entry job (Design 8).
- *Crash reports*: an entry job announces itself with `unitBegins("__eco_loop.<k>.<f>")` and
  `CrashLoweringKind::TierUp`, so a crash on its thread names the entry `(tier-up)` (SYS_011's
  form). `tlLoweringFunction` is `f`'s public name; a thread-local site id tells
  `absorbSpeculativeFatal` to log a `tier-loop` row `fatal` and the scheduler to mark the entry
  `Failed`, **not** the unit `Abandoned` (the unit's tier-1 object is linked and live).

### 5. The policy: one constant, the countdown `N`

At the unit's tier-1 publication the engine writes `N = kTierLoopRequestAfter` into each of the
unit's loop words. A loop requests its entry at the `N`-th tier-0 back edge after that (over all
its tier-0 activations). Only loops still running in tier-0 code after their unit's calls already
go to tier-1 code count down at all: activations that were running at the tier-up, and sibling
calls they make inside the unit (direct calls stay tier 0).

- **Provisional `N` = 4096.** At tens of nanoseconds per `-O0` iteration that is 0.1 to 0.5 ms of
  the loop: it filters out activations that were about to finish, and costs a long loop nothing
  visible (the request, the 10 ms round and the entry's lowering dominate). It must be below
  65,535 (`kTierLoopRequestAfterMax` = 65534).
- `lazy-only` uses `N` = 1 (request at the first back edge). `LazyEngineOptions::
  tierLoopRequestAfter` (test field, 0 = the constant) and `ECO_RUN_TIER_TEST_LOOP_AFTER=<n>`
  (1 to 65534, test host) override it.
- **The rule E10 applies to it**: on the self-compile `lazy` row, let *waste* = entries lowered
  minus entries with at least one transfer (from the `tier-loop` rows and the transfers words).
  If waste is more than half of the entries lowered **and** the entries' lowering CPU is more than
  1 % of the row's CPU, E10 takes two more rows with `ECO_RUN_TIER_TEST_LOOP_AFTER=32768`
  (self-compile and OneLongCall) and keeps the value whose self-compile wall is lower (the lower
  CPU on a tie within 1 %), provided OneLongCall still meets the verdict's first condition with it.
  The kept value is written into `kTierLoopRequestAfter` and the record. Otherwise 4096 stays.

**Rejected:** detector-driven policies (R5 above); a time-based policy (a clock read in tier-0
code is a call or a system instruction on the hot path); requesting at want time (that is O3).

### 6. Facts, keys, the cache and the live-in check

- **Per-site digest.** `planLoopSwaps` already writes one text line per admitted loop and one
  `function` line; the site digest is xxh3 of that loop's line followed by its function's line
  (16 hex digits, as the unit digest). `addLazyLoopSwapSites` returns `LoopSwapFacts{digest,
  entries, siteDigests}`; the eager forms leave `siteDigests` empty, so eager facts text is
  unchanged.
- **Facts section.** An optional section `swap-sites` (the site digests, one per entry), written
  only when `siteDigests` is not empty and accepted by the decoder only directly after `swap` and
  only with as many lines as `swap` has entries. No header version change (8.5 added `swap` the
  same way; E2 confirms the decoder accepts it).
- **The check at publication** (`publishLoopEntry`, before the link): the entry object's
  `swap.entries` must be `{tier-0 entries[K]}` and its `swap.digest` must equal the tier-0
  `siteDigests[K]` kept at the unit's tier-0 link. Otherwise nothing is linked, the site becomes
  `Refused`, `tierLoopRefused` counts it, `--verbose` prints `tier: swap: <entry> not armed: its
  tier-0 and tier-1 loop plans differ`, and the loop word stays 0 (wait mode: never). A loop that
  `planLoopSwaps` does not admit in the tier-1 IR fails the lowering (`Failed`), the same outcome.
- **Keys.** `loopSwap=lazy-sites` on lazy tier-0 requests; `loopSwap=entry` and `loopEntry=<name>`
  on entry requests (a line each, only when set). `kUnitRequestFields` becomes 7. Requests without
  the forms keep their lines, so no existing key or object changes. Tier-1 unit requests under the
  lazy modes carry no form: their keys and objects are those of a run with swapping off.
- **Cache: entry objects are not cached in this step.** No new `CachedKind`; `lowerLoopEntry`
  makes no lookup and queues no store. Reasons: about a hundred small objects per self-compile,
  every measured row runs `--no-cache`, and a cached kind needs its own pre-link check, store rule
  (JITC_003: only after the arm) and tests. Named follow-up: `CachedKind::LoopEntry = 4`, key = the
  tier-1 unit module digest plus the entry request lines. Tier-0 lazy-sites objects and tier-1 unit
  objects are cached as today.

### 7. Scheduling an entry job

In `UnitScheduler`, under its mutex, beside the unit tier state:

- `enum class EntryState : uint8_t { None, Queued, Lowering, Linking, Armed, Refused, Failed,
  Cancelled, Abandoned }`, one per site id (`TierOptions::entrySites` of them), and
  `entryStateName`.
- `bool requestLoopEntry(uint32_t unit, uint32_t site)`: queues the site (None to Queued) when
  tiering runs (on, not stopped, not closing), main started, `tierStates_[unit] == Hot` and the
  site is None; otherwise false and nothing changes, so a site is queued at most once. Allowed in
  sync mode and under a unit selection (unlike `requestTierUp`).
- Queues `entryQueue_`, `entryLinkQueue_` (FIFO by seen time). **Entry jobs come before unit tier
  jobs** on a tier thread, and thread 0 links an entry object before a unit tier object (an entry
  job exists only because an activation is running `-O0` code right now; a unit job serves future
  calls). Both still yield to demand and publish items on thread 0. Entry jobs count in
  `tierRunning_` (limit k) and in memory admission with `kTierJobBytes`, and need `tierPrepared_`
  (always true: the unit is Hot).
- `TierOptions::lowerEntry(unit, site, queuedAt, cancel)` returns a `TierLowerResult`;
  `publishEntry(unit, site)` returns `Armed`, `Refused` or `Failed`; `droppedEntry(unit, site,
  state)` frees a lowered object nobody will link.
- **Exit** (`finishForExit`): queued entries become `Cancelled`; lowered ones not yet taken by
  thread 0 are dropped (`Cancelled`, `droppedEntry`); a running entry job gets its thread's cancel
  flag; an entry link in progress finishes. **`stopTiering`**: queued and unlinked entries become
  `Abandoned`. **Absorbed fatal error** in an entry job: the entry is `Failed`, the unit stays
  `Hot` (Design 4). **No second attempt**: a site leaves `None` once, and its loop word stays 0
  after any outcome but `Armed`.
- `Thread` gains `uint32_t entrySite = UINT32_MAX` (the site of the job it runs, under the mutex).
- Totals (`LazyTotals`): `tierLoopWanted`, `tierLoopRequested` (seen), `tierLoopQueued`,
  `tierLoopLowered`, `tierLoopArmed`, `tierLoopRefused`, `tierLoopFailed`, `tierLoopCancelled`,
  `tierLoopAbandoned`, `tierLoopNs` (lower + link wall, summed), `tierLoopLatencyNsSum`,
  `tierLoopLatencyNsMax` (seen to armed), `tierLoopTextBytes`. `tierSwaps` stays the sum of the
  transfers words.
- `waitTierIdle` and the exit checker (`tierWorkInFlightForTest`) count entry work too.

### 8. Publishing one entry (`publishLoopEntry`)

`LazyEngine::publishLoopEntry(unit, site, LoweredUnit)`, called by the scheduler's `publishEntry`
on compile thread 0 (on any thread but the mutator in tests), under `linkMutex_`.

**Refusals, before the link, with nothing changed** (each returns `Failed` except the facts
mismatch, which returns `Refused`): engine not started; `hotPublication()` not `Ready`; the data
unit, an unknown or pinned unit; `hot_[unit] == 0`; a mode that is not lazy; `K` outside the unit's
tier-0 facts; no object, further objects, not `abiStable`, any body name; **the facts check of
Design 6** (`Refused`); an external name that is a body of either tier, a counter, a swap word or
unit region, the requests or wait word, or a loop entry (the area is allowed); the per-unit symbol
check; `ledger_.check` and `checkRelower`; the slab reserve (`kTierSlabReserve`).

**Then, in this order** (HEAP_105's order, with an arm store in place of slot stores): the link on
fresh pages with anchors `{entry}`; `ledger_.commitRelower`; the entry's address, which must lie
in the slab; the unit log's `objects.csv` row `loop`; the publication hooks with `(unit, 1, lo,
hi)`; `CoreSync::beforeRedirect()`; `swapPage_->armLoop(unit, K, address)` (one release store).
Nothing after the barrier can fail. Running out of memory after the link began ends the run as in
`publishHot`. The tier-0 object, the unit's tier-1 object and its slots are not touched.

**Want at the tier-1 publication.** In `publishHot`, after the slot stores (where eager arms), in
the lazy modes except `lazy-check`, for each site `K` of the unit's tier-0 facts:
`swapPage_->wantLoop(unit, K, N)`, then the site joins the wanted list (`LoopRequestScanner::add`).
`tierLoopWanted` counts them. In `lazy-only` the slot stores are skipped, as in `only`.

**Unit log.** `events.csv` row per entry job end:
`<unit>,tier-loop,<K>,<seen s>,<start s>,<lowered s>,<armed s>,,<thread>,<object bytes>,none,
<outcome>` with outcome `armed|refused|failed|cancelled|abandoned|fatal`; the run's `tier-swap`
row gains `wanted= requested= lowered= loop_armed= loop_refused= loop_failed= loop_cancelled=`
beside its pairs. `--verbose` prints one line per entry not armed.

### 9. Exit, cancellation, failures

- An entry job stops at its cancellation points at exit; a lowered entry not linked is dropped; an
  entry link in progress finishes (Design 7).
- A failed entry lowering (an error, `bad_alloc`, an ABI change, a loop not admitted, an absorbed
  fatal error) leaves the loop unarmed for the run and counts `tierLoopFailed`. A plan mismatch
  counts `tierLoopRefused`. Neither is retried.
- After `stopTiering` or at exit, requests the monitor sees are not queued (`requestLoopEntry`
  returns false) and count as `Abandoned` or `Cancelled`.
- The monitor's last round (`afterPoll(now, /*last=*/true)`, from `stopHotDetection`) scans once
  more and marks every request it sees without queuing it.
- **Wait mode** must never leave the mutator spinning: whenever a seen site of a wait-mode run ends
  in any state but `Armed` (refused, failed, cancelled, abandoned, dropped, or seen after tiering
  stopped) the engine stores `kLoopWordNever` into its word. The mutator's spin then re-dispatches,
  stores 0 and goes on in tier-0 code.

### 10. Thread-safety argument (and the TSan arms)

Threads: the mutator (JIT code: loop words, requests word, transfers words, area); the monitor
(relaxed reads; the wanted list under its mutex; `requestLoopEntry` under the scheduler mutex);
tier threads (entry lowering, no shared engine state but `entryLowered_[site]`, single writer then
single reader through the scheduler mutex, as `tierLowered_`); thread 0 (want stores inside
`publishHot`, arm and never stores, all under `linkMutex_`).

- No word has two concurrent writers (Design 2).
- The only payload a reader depends on is the entry's code and registrations, published by the
  release store after `membarrier`, the slot argument of HEAP_105.
- No lock is taken on the mutator. The scheduler mutex is never held while waiting on the mutator
  (the scheduler holds it only to change states and queues). The monitor takes the wanted list's
  mutex and the scheduler's mutex in that order, and nothing takes them in the other order.
- In wait mode the mutator spins in JIT code holding nothing; every thread that must act for it
  (monitor, tier thread, thread 0) needs nothing from it: entry lowering reads the frozen module
  and the tier facts, the link uses fresh pages, the barrier is an IPI. A collection cannot be
  needed: only the mutator collects (HEAP_007), and it is not at a statepoint.

TSan (JIT code is not instrumented, so the arms model it with relaxed atomics, like 8.5's `swap`
arm; they are evidence for the C++ side and for the protocol, not for generated code):

- `jit-tier-tsan` arm **`lazy`**: a real `SwapPage` over a slab; a stand-in mutator runs many
  sites (countdown, request, the requests word, the wait-mode spin), a monitor thread runs the real
  `LoopRequestScanner::scan` and hands seen sites through a mutex-protected queue to a publisher
  thread, which writes a stand-in "code" word, then calls `armLoop` (or `neverLoop` for every
  third site in the wait-mode round). Checks: every request seen exactly once; no site armed
  without a request; a stand-in transfer never reads the code word unwritten; every spinner
  released; no lost countdown step.
- `jit-scheduler-tsan` arm **`entries`**: the scheduler with fake callbacks; a monitor thread
  calls `requestLoopEntry` for random sites while units go Hot, with `stopTiering` and
  `finishForExit` racing; checks the state machine (each site queued at most once, every queued
  site ends in a final state, exit waits for entry work).

### 11. The switch and the test modes

| value | tier-0 objects | tier-1 unit objects | loop words | slots | use |
|---|---|---|---|---|---|
| `off` (default) | as today | as today | none | redirected | everything unchanged |
| `check`, `on`, `only` | eager sites | eager entries (`on`, `only`) | eager | as 8.5 | eager, for comparison |
| `lazy-check` | lazy sites | as `off` | never wanted | redirected | the cost of the lazy check alone |
| `lazy` | lazy sites | as `off` | wanted at tier-up, `N` | redirected | the feature |
| `lazy-only` | lazy sites | as `off` | wanted, `N` = 1, wait word 1 | **not redirected** | deterministic legs: needs `ECO_RUN_TIER_TEST_SYNC=1`, forced mode and a counting detector (`sample` is refused: without its monitor nobody would serve the spin) |

In `lazy-only` every unit tiers inside its first call's pause (sync), its slots keep tier-0
bodies, and every admitted loop of a tiered unit that runs a back edge requests at that first back
edge, waits there, and transfers there (or goes on in tier 0 if its entry is refused). That is the
coordinator's "requested and lowered synchronously at the first back edge", done by the mutator
waiting in its own code rather than by a call. The legs set `ECO_RUN_TIER_TEST_COUNT_SCAN_MS=1` so
the monitor serves a request within about 1 ms. If the monitor is not running when main starts,
the engine leaves the wait word 0 (no spin) and the host's check fails the program.

`tierTestCheck` for `lazy-only`: "tier test: no unit tiered up" when none did; "tier test: <n>
loop entries not armed" when any seen request ended in a state other than `Armed`. The swap log
line (`ECO_RUN_TIER_TEST_SWAP_LOG`) gains `requested= lowered= loop_armed= loop_refused=
loop_failed=`.

With the switch `off`, or tiering off, or a base level other than 0, the lazy code does nothing and
no object changes (E0's hashes).

### 12. What is removed or simplified relative to eager

- **Under the lazy modes tier-1 unit objects carry no entries at all**: `lowerHot` sets no form,
  so `addLoopEntries` never runs on a unit, the unit object is the switch-off object and shares
  its cache entry, `publishHot`'s table, facts comparison and unit-word arm are not used, and the
  tier-1 text and tier lowering time are those of a run with swapping off plus the entries actually
  requested.
- `addLoopEntries` becomes a loop over `addLoopEntry` (one shared clone routine, eager output
  byte-equal), so the two forms cannot drift.
- Eager keeps working unchanged; its removal is a later decision (Removal, below).

---

## Implementation steps

Tests first, seen failing where they test new behaviour. Each test command runs once,
`2>&1 | tee /tmp/ecorun/tier-build/step11/<name>.txt`, read from the file. Every sub-step leaves
the tree building and its targeted tests green with the switch `off`. Read
`design_docs/invariants.csv` (CGEN_106-109, HEAP_007, HEAP_101, HEAP_105-107, JITC_001, JITC_003,
SYS_011, SYS_014) before E1. Deterministic tests only: no timing assertion, no retry until pass,
no sleep-then-assert; a wait is for a state, bounded by an amount of work or a hang guard that is
never the condition tested.

- **E0. Re-check against the tree as U8 left it.** Read the U8 report and the shadow diff
  (`GIT_DIR=/tmp/ecorun/shadow.git GIT_WORK_TREE=/work git diff --stat`). Re-find every file:line
  of "Current state". Record the start hashes with 8.5's script adapted
  (`/tmp/ecorun/tier-build/step08x5/l0-hash.sh` into `step11/e0-hash.sh`): tier-0 (`t0`), AOT,
  counted tier-0 and tier-1 (`cnt`, `hot`), **and the eager sets**: Bench and HttpEcho tier-0
  objects with `--swap-sites` and tier-1 with `--loop-entries` (the hash of eager output that E3-E4
  must not change). Run `--filter Jit` and `--filter Unit` once as the baseline. *Tests:* none new.
- **E1. Names, forms, request field and key.** `TierSwap::{Lazy, LazyCheck, LazyOnly}` with
  `tierSwapName` and `parseTierSwap` (the parser is used by hosts only from E8);
  `LoopSwap::{LazySites, Entry}`; `UnitRequest::loopEntry`; the key lines; `kUnitRequestFields` 7;
  the constants of "Provides"; `lowerUnitModule` refuses `LazySites` with the hot prefix, `Entry`
  without it or without `loopEntry`, `loopEntry` without `Entry`, `Entry` with a counting form,
  and either for the data unit. *Tests:* `EcoUnitDigestTest` `LoopEntryRequestKey` (lines exactly
  when set; two entries of one unit give different keys; `lazy-sites` differs from `sites`;
  requests without the forms keep their bytes), `KeyFieldCounts`; `JitSwap/RefusedRequests`
  extended with each new refusal.
- **E2. Site digests and the facts section.** `planLoopSwaps` keeps each loop's text line;
  `LoopSwapFacts::siteDigests`; `swap-sites` in `encodeUnitFacts`/`decodeUnitFacts`. *Tests:*
  `JitSwap/SiteDigests` (on IR fixtures: deterministic; equal for a solo-stamped copy; different
  when a live-in's type or order changes; one per admitted loop), `FactsRoundTrip` with and
  without `swap-sites`, a decoder refusal for `swap-sites` with the wrong count or without `swap`,
  and a golden check that eager facts text is byte-equal to before.
- **E3. Lazy sites (tier 0).** `addLazyLoopSwapSites`, `checkLoopSwapSites(..., lazy)`, the tool
  option `--swap-sites=lazy`. Disassemble `List.foldl`'s body in Bench with lazy sites and record
  the check's instructions and bytes and the cold blocks' size. *Tests:* `JitSwap/LazySiteObject`
  (new undefined symbols exactly the region, area, requests and wait words; no data defined;
  `abiStable`), `JitSwap/LazySiteNoCall` (no call but the swap call in `eco.swap.*` blocks, after
  the backend; a fixture whose site gets a call injected by a seam is refused), `LazySitesOnlyWhen
  Asked` (with `None` byte-equal to today), two tool runs byte-identical. *Gate:* lazy-site tier-0
  dumps of Bench and HttpEcho, every unit lowered, text recorded; E0's eager hashes unchanged.
- **E4. Entry objects.** `addLoopEntry` (and `addLoopEntries` over it), the isolation, the `Entry`
  form in `lowerUnitModule`, the tool option `--lazy-entries` (with `--hot-all`: every admitted
  loop's entry object of every unit, one lowering each; prints per entry the result, object size
  and lowering time, and per unit its tier-1 lowering time for comparison). *Tests:*
  `JitSwap/EntryObjectAlone` (defines only the entry; references members only as stubs or slots,
  no `__eco_hot.`/`__eco_body.` name; `abiStable`), `EntryCloneMatchesEager` (the entry function's
  IR before the backend equals the eager clone of the same loop), `EntryStampedLeaf`,
  `EntryAbiChangedRefused`, `EntryLoopNotAdmitted` (an entry name whose loop is refused fails with
  that reason), `EntryDigestEqualsSite` (each entry's facts digest equals the lazy tier-0 object's
  `siteDigests[K]` for every site of the fixtures), deterministic across two lowerings. *Gate:*
  `--lazy-entries` over Bench and the pinned compiler MLIR: number lowered, failed (by reason) and
  refused; total entry text against eager tier-1 entry text; median and maximum entry lowering
  time against the unit's tier-1 lowering time. If any entry fails because of the isolation
  (capacity hoisting or the leaf ledger, Risks), fix it with a failing test first; the fallback is
  declarations for every member (no import copies), recorded as a deviation.
- **E5. The page, the symbols and the link rules.** `SwapPage` unit regions and its new
  accessors, `LoopRequestScanner`; `create` fixes `B(u)` and `siteBase`; `request(unit)` gives
  `LazySites` in the lazy modes; `start` defines the region, requests and wait symbols (and sets
  the wait word in `lazy-only`); `linkAndPublish` accepts exactly the unit's own region, the area,
  requests and wait words for a lazy-sited unit, refuses more sites than `B(u)`, keeps the facts.
  Nothing is wanted yet, so `lazy` behaves as `lazy-check`. *Tests:* `JitSwap/LazyPageLayout`
  (offsets; pages read-write after `Packed` and `FreshPages` links; `armLoop` asserts its address),
  `JitSwap/LazyForeignWordRefused`, `JitSwap/LazyCheckNeverWants` (a run with sites, nothing
  wanted, 0 transfers, exact result).
- **E6. Entry jobs in the scheduler** (LLVM-free). Design 7. *Tests* in `test/jit/
  UnitSchedulerTest.cpp`, fake callbacks, deterministic: `tier: an entry is queued once, only for
  a Hot unit`, `tier: entry jobs before unit jobs; entry links before unit links`, `tier: exit
  cancels and drops entries`, `tier: stopTiering abandons entries`, `tier: an absorbed fatal in an
  entry job fails the entry and keeps the unit Hot`, `tier: entries in sync mode and under a
  selection`; the `jit-scheduler-tsan` arm `entries`.
- **E7. The engine wiring.** Want in `publishHot`; `HotMonitor::Config::afterPoll`;
  `scanLoopRequests`; `lowerLoopEntry`; `publishLoopEntry`; never stores in wait mode; the
  `TierSeam` points `EntryLowered` and `EntryBeforeLink`; totals; unit-log rows; `--verbose` lines;
  crash naming and the absorbed-fatal path; `TierTestSnapshot` fields. *Tests* (`JitSwapTest.cpp`,
  forked children, both linkers where marked):
  - `LazyTransferMidCall` (both linkers): the 8.5 fixture with `tierLoopRequestAfter = 3`; the
    probe, at a fixed iteration, publishes the unit hot from a helper thread (as `TransferMidCall`
    does); at a later fixed iteration it calls, on a helper thread, `scanLoopRequests(false)` (it
    must return exactly that one site), `lowerLoopEntry` and `publishLoopEntry`, and joins. Checks:
    the request happened at exactly the third back edge after the want; the transfer at the first
    back edge after the arm; exact result; `tierLoopArmed == 1`, transfers 1; a second call enters
    tier-1 code through the slot without a transfer.
  - `LazyPlansDiffer`: the seam alters the entry's facts; `Refused`, nothing linked, word 0, exact
    result, the loop finishes in tier 0.
  - `LazyEntryFails`: the seam fails the entry lowering; `Failed`, unit still `Hot`, no second job
    after another scan.
  - `LazyExitCancels`: an entry job held by a test latch; `finishForExit` cancels it; totals.
  - `LazyOnlyMode`: sync, `lazy-only`, the 8.5 fixture: exact transfers and entries lowered,
    derived from the fixture and written down in the test as `OnlyMode` does (the counts may
    differ from eager's: an entry calls siblings in other units through their slots, which in this
    mode hold tier-0 bodies, so their own loops transfer too).
  - `LazyCollectAfterTransfer`: `lazy-only`, tiny nursery and `ECO_GC_WALK_CHECK=1`; the loop
    allocates every iteration.
  - `LazyLeafFunctionTransfer`: a stamped function transfers; walk check on.
  - `LazyWaitReleased`: `lazy-only` with the seam refusing every entry: each requesting loop
    finishes in tier 0 with the exact result (the never store released the spin).
  - `jit-tier-tsan` arm `lazy`.
- **E8. Hosts and scripts.** `EcoTierTesting.h`: the three values (`lazy-only` needs sync mode and
  refuses `ECO_RUN_TIER_TEST_DETECT=sample`), `ECO_RUN_TIER_TEST_LOOP_AFTER`, the check and log
  line of Design 11; `run-eco-run-tests.sh`'s selector accepts `lazy` and `lazy-check` and its unset
  lists name `ECO_RUN_TIER_TEST_LOOP_AFTER`; the same unset list in `run-eco-run-tier-parity.sh`;
  `benchmarks/eco-run-r14-selftest.py` gains a case with the new `tier-swap` pairs and a
  `tier-loop` row. *Tests:* `JitTier/TestEnvSelect` (new names, a bad name, `lazy-only` without
  sync, `lazy-only` with `sample`, the loop-after range), `check-run-cache-env` (the new variable
  is run-only by its prefix).
- **E9. Legs** (section Tests).
- **E10. Measurement** (section Measurement).
- **E11. Record.** `benchmarks/eco-run-tiering-swap/results-lazy.md`, this plan's "Decision
  record" and "As built", the invariants (below), the front matter; the report.

---

## Tests (the trimmed list of R-B16 plus this step's risk)

Commands as step 10's gate script (`/tmp/ecorun/tier-build/step10/gates.sh`), each once. With
`FORCED="ECO_RUNNER_FLAGS=--tier=on ECO_RUN_TIER_HOT_MS=0 ECO_RUN_TIER_TEST_SYNC=1"` and
`LAZY="ECO_RUN_TIER_TEST_SWAP=lazy-only ECO_RUN_TIER_TEST_COUNT_SCAN_MS=1
ECO_RUN_TIER_TEST_SWAP_LOG=$S/<leg>.swaplog"`:

1. The new tests of E1-E8; `build/test/test --filter Jit`; `--filter Unit`;
   `run-eco-unit-digest-test`; `check-run-cache-env`.
2. `run-eco-run-tests` plain and `run-eco-run-tests-tiered` (count-loops), switch off; and once
   `ECO_RUN_TESTS_TIER_SWAP=lazy` (outputs and exit statuses only).
3. **Lazy-only legs**, outputs compared with the forced-sync legs without swapping:
   `env $FORCED $LAZY ECO_GC_WALK_CHECK=1 build/test/test --filter elm-core/`;
   `env $FORCED $LAZY ECO_GC_WALK_CHECK=1 build/test/test --filter elm/`;
   `env $FORCED $LAZY ECO_GC_WALK_CHECK=1 ECO_HEAP_CONFIG=test/support/heap-tiny-nursery.json
   build/test/test --filter elm-core/`; `env $FORCED $LAZY build/test/test --filter eco-system/`.
   Each leg reports programs with transfers, requests, entries lowered, armed, refused and failed
   from its swap log (8.5's `swaplog.py`, extended). Pass: every program passes its check (no
   request ends unarmed) and every output matches. Known failures outside the series do not fail
   a leg (R-B6, R-B15, R-B23, R-B25: FlateNativeTest, WebSocketHttp2ManyTest, LiveHttpUpgradeGone
   Test and the other tiny-nursery BOTH-FAIL tests), each named in the report.
4. One eager `only` leg over `elm-core/` with the walk check, to show eager still works.
5. `jit-tier-tsan` (all arms, `lazy` new) and `jit-scheduler-tsan` (all arms, `entries` new): 0
   ThreadSanitizer reports.
6. Hashes with the switch off: tier-0, AOT, counted tier-0 and tier-1 equal to E0's; eager sites
   and entries sets equal to E0's.

Held: the end-of-series gates (`--target full`, `bootstrap`, the whole test binary, stress,
Docker/musl, macOS, Windows) are not this step's; list them as remaining unless the coordinator
says otherwise.

---

## Measurement

**Rules** (R-B16, R-B17). One binary for every row: `eco-run-tiertest` built from the finished
tree (sha256 recorded). Before every row the quiet gate `/tmp/ecorun/tier-build/bin/quiet-gate.py`
(busy CPUs over 5 s below 0.5), its reading recorded beside the figure; no other waits; rows
strictly serial; no build, test or background job during a session; `ulimit -c 0`. **One run per
arm.** A second run of a row is taken only to decide a difference in the 1-3 % band (below).
`--no-cache`, `--tier=on`, base level `-O0`, count-loops (the default), `ECO_RUN_UNIT_LOG` set in
every row. Every row's output is checked (the self-compile's fixed point, Bench digests against an
untiered run of the same binary, the separators' expected lines); a mismatch stops the session as
a correctness blocker. Harness: `/tmp/ecorun/tier-build/step11/meas/run.py`, adapted from
`/tmp/ecorun/tier-build/step08x5/meas/run.py` (which drives `benchmarks/eco-run-tiering-detect/
detect-run.py`'s workloads) with the rows below. Results: `benchmarks/eco-run-tiering-swap/
results-lazy.md` and `runs-lazy.csv`; raw data under `/tmp/ecorun/tier-build/step11/meas/`.

**Arms** (environment on top of `--tier=on`):

| arm | setting |
|---|---|
| `off` | `ECO_RUN_TIER_TEST_SWAP` unset |
| `lazy-check` | `=lazy-check` (the check-only arm: lazy sites, never wanted) |
| `lazy` | `=lazy` |
| `eager` | `=on` (reference) |

**Workloads and rows:**

| workload | arms |
|---|---|
| W7 OneLongCall (`/tmp/ecorun/tier-build/step08x5/synth/OneLongCall.mlir`, expects `sum 253318`) | off, lazy-check, lazy, eager |
| W6a LongCalls (`/tmp/ecorun/tier-build/step06x5/synth/LongCalls.mlir`, expects `sum 18659`) | off, lazy-check, lazy, eager |
| W1 optimized self-compile (8.5's W1 command through `detect-run.py`) | off, lazy-check, lazy, eager |
| W4 Bench jit-core, one pass: whole-list geomean, plus array-map-captured, list-fold, kernel-callbacks, list-map, json, dc-list-mapn | off, lazy-check, lazy, eager |
| W3 Hello build | off, lazy |

If the two `.mlir` separators no longer load on the finished tree (the compiler or the pipeline
changed since 8.5), E10 regenerates them from `benchmarks/eco-run-tiering-swap/src/OneLongCall.elm`
and `benchmarks/eco-run-tiering-detect/src/LongCalls.elm` with the optimized compiler and records
the new expected lines.

Order: per workload, the arms in the order of the table; workloads in the order W7, W6a, W1, W4,
W3.

**Metrics per row**: wall; user + sys CPU; peak RSS (`/usr/bin/time -v`); units tiered; tier
lowering time of unit jobs and, separately, of entry jobs (sums of `lowered - start` over the
`tier` and `tier-loop` rows; wall on the tier threads, which is CPU for a lowering); entries
wanted, requested (seen), lowered, armed, refused, failed, cancelled; transfers; request-to-armed
latency, median and maximum of `armed - seen` (the delay from the mutator's request to the
monitor's round, at most one period, is not measured and is said so); tier-1 text (`objects.csv`
kinds `hot` plus `loop`); tier-0 text. For W4 the per-workload milliseconds (whole-millisecond
medians from one pass: a single workload's difference below about 5 % is not a result) with
transfers and entries per workload.

**The second-run rule.** For each of W1 and W4, if `lazy` or `lazy-check` differs from `off` by
between 1 % and 3 %, the `off`, `lazy-check` and `lazy` rows of that workload are run once more
(in the same order, each after the gate) and the mean of the two runs is used for the verdict;
both runs are reported.

**The verdict, fixed now.** Let `gain(X) = OneLongCall(off) - OneLongCall(X)` and, for W1 and W4,
`cost(X) = X / off - 1`.

- **Lazy entries are worth it** if both hold:
  1. `gain(lazy) >= 0.8 x gain(eager)`, and the `lazy` OneLongCall run took at least one transfer;
  2. `cost(lazy) <= max(cost(lazy-check), 0) + 1 %` on W1 (wall) **and** on W4 (whole-list
     geomean).
- **Otherwise not worth it**, naming which condition failed and by how much.

W6a, W3, CPU and the per-workload Bench figures are reported beside the word and do not enter it.
Two flags are reported, each yes or no: **"lazy costs less than eager"** (`cost(lazy) <
cost(eager)` on W1 and W4) and **"the countdown wastes"** (Design 5's rule fired; then its two
extra rows and the kept `N`).

---

## Invariants

**New rows** (six fields, no `;` inside a field), written by E11 after CGEN_109 and HEAP_107; the
index reserves the ids ("For the index").

- **CGEN_110 `JitLazyLoopEntries`** (experiment only): the forms `LazySites` and `Entry` and the
  field `loopEntry` (keyed, a line each only when set, never in a shipped host); a lazy swap site
  is a volatile load of its loop's own word in the unit's region and a never-taken branch on each
  admitted back edge, whose cold blocks count the word down, request by storing 0 and adding 1 to
  `__eco_swap_requests`, in wait mode spin until the word is not 0, and transfer exactly as a
  CGEN_109 site when the word holds an address, with no call in any `eco.swap.*` block but the swap
  call; under the lazy modes tier-1 unit requests carry no form; an entry object is lowered from
  the tier-1 unit module with request `Entry`, defines only `__eco_loop.<k>.<f>`, treats every
  member as a hidden `available_externally` copy or a hidden declaration (calls through slots),
  carries no counter and no check, and its facts are the loop's site digest; the site digest is
  the xxh3 of the loop's plan line and its function's line, carried by the tier-0 facts in the
  optional section `swap-sites`; entry objects are not cached; AOT output is unchanged byte for
  byte.
- **HEAP_108 `JitLazyLoopArming`** (experiment only): the lazy swap page (area, requests word,
  wait word, unit regions of `kSwapMaxLoops x members` loop words, never a root, never
  re-protected); the loop-word values and the rule that the engine writes a loop word only to want
  it (once, after the unit's slot stores in `publishHot`) and, only after the monitor saw its
  request, to arm it (one release store after the FreshPages link, the ledger commit, the hooks and
  `membarrier`, in `publishLoopEntry` on compile thread 0 under the link lock) or, in wait mode
  only, to never; the mutator writes it only after reading a countdown or never; the monitor reads
  with relaxed loads and requests through `requestLoopEntry` (the scheduler mutex only); entry jobs
  come before unit jobs on tier threads and on thread 0, count against k and memory admission,
  and end Armed, Refused, Failed, Cancelled or Abandoned once, never retried, with the unit staying
  Hot; the tier-0 site digest must equal the entry's or nothing is linked; HEAP_107's GC argument
  holds unchanged because no lazy cold block contains a call and the area is written only on the
  transfer path; one mutator (HEAP_007).

**Amended rows** (each keeps its six fields):

- CGEN_106: "and loop-swap form (JitLoopSwap)" gains "and loop entry (JitLazyLoopEntries)".
- CGEN_107: the sentence on what a tier-1 object may define gains "or, for an entry object, only
  its one loop entry (JitLazyLoopEntries)".
- CGEN_109: the request forms list gains `LazySites` and `Entry` (JitLazyLoopEntries); the test
  switch values gain `lazy|lazy-check|lazy-only`.
- HEAP_105: a third publication path, `publishLoopEntry`, with its refusals and order
  (JitLazyLoopArming); the want stores after the slot stores of `publishHot`.
- HEAP_106: entry jobs and `EntryState` beside the unit tier states; `finishForExit`,
  `stopTiering`, absorbed fatal errors (JitLazyLoopArming).
- HEAP_107: the swap page has a second layout under the lazy modes (JitLazyLoopArming).
- JITC_001: `UnitRequest`'s field count and the `loopEntry` line; entry objects are never looked up
  or stored.
- SYS_011: a compile thread lowering an entry object is named by the entry and marked `(tier-up)`.

**Not touched:** HEAP_101, HEAP_102, JITC_003 (nothing new is stored), CGEN_108 (entry objects are
refused a counting form under the existing rule's spirit; the refusal is CGEN_110's), `docs/`,
`--help`, `THEORY.md`, `design_docs/theory/`.

---

## Acceptance

1. All tests of E1-E8 and the section Tests pass; both TSan drivers report nothing;
   `check-run-cache-env` passes.
2. Switch off: tier-0, AOT, counted tier-0 and tier-1 hashes equal to E0's. Eager sites and
   entries sets equal to E0's.
3. The lazy-only legs: every output equals the forced-sync leg without swapping, every program
   passes its check, and the swap logs give programs with transfers, requests and entries.
4. E4's tool gate recorded: entries lowered, failed and refused by reason, entry text and time
   against the unit's.
5. The measurement recorded with every row, its gate reading, and the verdict derived by the rule;
   the countdown rule applied and its outcome recorded.
6. No shipped host names a new value; no default changed; nothing in `docs/` or `--help`.
7. This plan's front matter, "Decision record" and "As built" updated; the invariants written.

A performance figure fails no criterion (U3).

---

## Risks

| risk | shows as | what to do |
|---|---|---|
| the isolation (members as `available_externally` or declarations) breaks a backend assumption: capacity hoisting (CGEN_074) or the leaf ledger for a covered sibling | E4's tool gate, `EntryObjectAlone` | fix with a failing test; fallback: declarations for every member, recorded |
| an entry lowering takes about as long as the whole unit's (stage 1 and translation are per unit) | E4's timing table, the `tier-loop` rows | recorded; follow-up: a unit module of the function and its reachable members only |
| entries requested in large numbers on the self-compile (sibling tier-0 calls of long activations count down too) | E10 `requested`, Design 5's rule | the rule's extra rows; `N` raised |
| the wait-mode spin hangs a leg (a request never seen, or seen and never ended) | a leg stops progressing | a correctness blocker; the never store on every non-armed end (Design 9) and `LazyWaitReleased` cover it; the leg's runner has its usual per-program timeout |
| sibling calls in an entry go through slots and make the entry slower than eager's clone | OneLongCall/LongCalls lazy vs eager | recorded; if it fails the verdict's condition 1, the follow-up is direct calls to members the entry reaches |
| a hook or a tool assumes one tier-1 publication per unit | a failing hook test under `lazy` | hooks record or count; fix the assumption with a test |
| the 10 ms monitor round delays the transfer of a loop that runs only somewhat longer than an entry's lowering | OneLongCall gain short of eager | recorded; the request could use a test-only shorter period; a call (R2) stays rejected unless the user rules |
| the lazy cold blocks enlarge tier-0 code more than eager's and slow `-O0` code by placement | tier-0 text, `lazy-check` vs `off` | recorded; the verdict uses `lazy-check` as the check's cost |
| one-run rows are noisy (Bench's whole-ms medians, the self-compile's unexplained outliers, R-B9) | readings inside 1-3 % | the second-run rule; stated in the record |
| eager and lazy code drift | E0's eager hashes, `EntryCloneMatchesEager` | `addLoopEntries` over `addLoopEntry`, one clone routine |
| the U8 change moves code this plan cites | E0 | re-find; nothing in U8 is expected to touch the swap code (UNVERIFIED) |

---

## Removal list

**If lazy entries are not kept** (one change): `addLazyLoopSwapSites`, `addLoopEntry`'s isolation
and the `Entry` form (keep `addLoopEntry` as eager's helper or fold it back), `LoopSwap::
{LazySites, Entry}`, `UnitRequest::loopEntry` and the field count back to 6, the key lines,
`siteDigests` and the `swap-sites` section, the lazy page layout, `LoopRequestScanner`, the new
constants, `EntryState` and the scheduler's entry queues, options and totals,
`HotMonitor::Config::afterPoll`, `scanLoopRequests`, `lowerLoopEntry`, `publishLoopEntry`, the
want stores, the seams, the test fields and variables, the three switch values, the script
selector values, the tool options, the new tests and TSan arms, the unit-log additions; CGEN_110
and HEAP_108 set to `retired` and the amendments reverted. Kept: this plan and
`benchmarks/eco-run-tiering-swap/results-lazy.md`. Check: hashes equal to before, every leg green.

**If lazy is kept and eager dropped** (a later decision): `TierSwap::{Check, On, Only}`,
`LoopSwap::{Sites, Entries}`, `addLoopSwapSites`, `addLoopEntries`, the eager page layout and
`SwapPage::arm`, `swapTables_`, `publishHot`'s facts comparison, table and unit-word arm,
`tierSwapArmed`/`tierSwapRefused` of eager, the eager script selector values, `JitSwap/
{ObjectsAndFacts, TransferMidCall, OnlyMode, PlansDiffer}` (or rewritten for lazy), the TSan arm
`swap`; CGEN_109 and HEAP_107 rewritten around the lazy forms.

**If loop swapping is dropped altogether**: both lists, plus 8.5's own removal list.

---

## Open decisions for the user

1. **Whether lazy entries are kept** after the record (and, if "worth it", whether eager is then
   removed: Removal list, second part).
2. **Whether loop swapping ships**, and under which spelling and default. Not this step; a ruling
   to ship is a new plan (8.5's "Gives to 09/10" lists what it must settle: product spelling,
   parity legs, SYS_011's third frame form, tier-0 differing from untiered under the sampler,
   08's three fixtures).
3. **The countdown `N`**: provisional 4096; E10's rule may change it; the user may set it.
4. **Caching entry objects** (`CachedKind::LoopEntry`), a follow-up once the warm-cache case
   matters.

Decided here, open to the coordinator: the request path is a plain store seen by the monitor (R1),
not a call; one entry object per requested loop (O1); members as import copies (O4 rejected); no
cache in this step; `lazy-only` waits in tier-0 code rather than calling the runtime; entries
before unit jobs.

---

## UNVERIFIED

- That the backend accepts the isolation (owned members as hidden `available_externally` copies)
  with capacity hoisting and the leaf ledger (E4).
- Entry lowering time against the unit's (E4).
- That the lazy check compiles to the same three instructions as eager's at `-O0` (E3).
- That the decoder accepts an optional `swap-sites` section without a version change (E2).
- How many entries the self-compile requests with `N` = 4096 (E10).
- That nothing in the U8 change touches the code cited (E0).
- That every publication hook and its tests accept a second tier-1 publication of one unit (E7).
- That 8.5's separator `.mlir` files still load on the finished tree (E10).

---

## Decision record

**Verdict (E10, the rule fixed in Measurement): lazy entries are worth it.** OneLongCall: off
8.54 s, lazy 5.12 s, eager 5.13 s, so gain(lazy) = 1.00 x gain(eager), with 1 transfer. The cost
against off was within the check's cost + 1 % on the self-compile wall (lazy +0.90 %, lazy-check
+0.64 %, one run each) and on the Bench jit-core whole-list geomean (lazy +0.88 %, lazy-check
+0.48 %, the mean of two runs under the second-run rule). Flags: "lazy costs less than eager"
yes (W1 +0.90 % against +2.46 %, W4 +0.88 % against +6.5 %; W1 CPU +1.2 % against +11.7 %). "The
countdown wastes" no (W1: 4 entries lowered, about 1 used, but 0.075 s of entry lowering against
273 s of CPU, below the rule's 1 %). `kTierLoopRequestAfter` stays 4096. Figures, the arms and
the gate readings: `benchmarks/eco-run-tiering-swap/results-lazy.md` and `runs-lazy.csv`.

Nothing ships and no default changes (U9). Keeping lazy entries, dropping eager (Removal list),
shipping, `N` and caching remain the user's (Open decisions 1-4).

## As built

E0-E11 as planned, with these deviations (each the smallest the code forced):

1. **`requestLoopEntry` does not require the unit to be Hot in the scheduler.** `publishHot`
   stores the wants before the scheduler marks the unit Hot, and with a countdown of 1 the monitor
   can see a request in that gap. The engine's `publishLoopEntry` checks the unit itself (its
   tier-1 object is published).
2. **Entry jobs wait for the split facts.** `wantTierPrepare` also looks at the entry queue, and
   `takeEntry` takes a job only once `prepare` has run. Without this, an entry requested before any
   unit job ran found no facts.
3. **Unit log.** The `tier-swap` row carries the loop pairs (Design 11). Added to it:
   - one `tier-transfers` row per unit with an armed entry (`transfers= armed=`), because the
     transfers word is per unit and E10's waste rule needs entries used: estimated as Σ
     min(armed, transfers);
   - `TierTestSnapshot::loopWait` with the check "tier test: the loop wait was not set", the
     plan's "the host's check fails the program" when the monitor did not run;
   - `LazyEngine::loopEntryState` for tests.
4. **`LazyOnlyMode` counts.** Three entries and three transfers, as eager `only`, not the more the
   plan expected: main's entry has its own import copy of `spin` (a leaf, CGEN_107), so spin's
   later calls never reach its slot.
5. **Tests not written as unit cases.** `LazyCollectAfterTransfer` and `LazyLeafFunctionTransfer`
   are covered by other runs:
   - the lazy-only legs with `ECO_GC_WALK_CHECK=1` (76 elm-core programs with transfers, also under
     the tiny nursery, 288 elm programs);
   - `LazyOnlyMode`, where spin, a stamped leaf, transfers;
   - `LazyObjects`, which checks the entry is stamped.

   `LazyWaitReleased` is folded into `LazyOnlyMode`, `LazyPlansDiffer` and `LazyEntryFails` (each
   run ends, so every wait was released). `RefusedRequests` is a new case,
   `LazyRefusedRequests`.
6. **`run-eco-run-tests-tiered` with `ECO_RUN_TESTS_TIER_SWAP=lazy`.** 134 of 137 cases pass. The 3
   failures (`tier-unit-log`, `tier-detect-sample`, `tier-detect-both`) are exact-format checks of
   the events.csv header, which under any swap mode carries 8.5's `tier_swap=` pair. Every
   output and exit status matches.
7. **E10, W1.** The kept `compiler.mlir` is no longer the self-compile's output, so detect-run's
   fixed-point check failed every arm (off included). W1 was rerun (r2) with the reference set to
   the `off` row's output: all arms were byte-identical. The r1 rows are kept and marked.
8. **Invariants.** CGEN_106's row had two `;` inside its description (8 fields). They are now `,`,
   so the amended row has six fields.

Tests (`/tmp/ecorun/tier-build/step11/gates/`):
- `--filter Jit`: 211 / 211. Includes JitSwap 18 cases, 13 of them new.
- `--filter Unit`: 74 / 74. Includes three new entry cases.
- `run-eco-unit-digest-test`: 17 / 17, new `LoopEntryRequestKey` and `SwapSitesFacts`.
- `check-run-cache-env`: 3 / 3.
- r14 selftest: new R5.
- `run-eco-run-tests` and `-tiered`: 137 / 137 each.
- Lazy-only legs, every program passing its check: elm-core walk 117 / 117 (76 with transfers,
  270 entries armed), elm walk 851 / 851, elm-core tiny nursery walk 117 / 117, eco-system
  300 / 301. The one failure is `LiveHttpUpgradeGoneTest`, R-B25, outside the series.
- Eager `only` elm-core walk: 117 / 117.
- `jit-tier-tsan` (new arm `lazy`) and `jit-scheduler-tsan` (new entry rounds): 0 reports.
- Switch-off hashes (tier-0, AOT, counted tier-0, tier-1) and eager sites and entries: equal to E0's.

### Addendum, 2026-12-20: user ruling U13 (step 11b)

After this step's verdict (worth it), the user: "Make lazy the default for loop swapping and enable it." Built the same day in the
same tree:

- **On by default.** `kDefaultTierSwap = Lazy` (`EcoTiering.h`). The eco-run driver sets
  `LoadOptions::tierSwap` from `resolveProductTierSwap` before the load, so every tiered run of
  eco-run (dev and optimized mode alike, U8) carries lazy sites and lazy entries. The engine's rule
  is unchanged: sites only with tiering on and at base level 0, only on units that may tier. Other
  hosts (EcoRunner, ecoc -emit=jit) leave the mode off.
- **The product switch** `ECO_RUN_TIER_SWAP=off|lazy` (default lazy), no command-line flag. A bad
  value fails in `parseCommandLine` before any work (status 125, "ECO_RUN_TIER_SWAP: expected off
  or lazy, got '<v>'"). It is listed `KEYED` in `EcoRunCacheEnv.def` before the `ECO_RUN_`
  run-only prefix (the classifier takes the first match); `check-run-cache-env.py` now honours an
  exact class over a prefix and gained rule 5 (no name of another class listed after a run-only
  prefix it starts with). The request key already differs (`loopSwap=lazy-sites` is a key line,
  absent when off).
- **The test switch.** `ECO_RUN_TIER_TEST_SWAP` keeps every value (off, check, on, only, lazy,
  lazy-check, lazy-only) and, applied after the product default in the test host, overrides it.
  Eager modes are reachable only through it.
- **--verbose.** The tier line ends in `, swap <mode>`
  (`eco-run: tier: on (to -O2, 2 threads, count-loops, hot 102400 calls, swap lazy)`); the unit
  log header already carried `tier_swap=`.
- **Invariants and docs.** CGEN_109 and HEAP_107 now say only the eager forms are test-only.
  CGEN_110 and HEAP_108 describe the shipped default and the switch. SYS_010 names the default.
  Also updated: `docs/eco-run.md` (limits, verbose line, environment), `docs/options.md` (a row for
  `ECO_RUN_TIER_SWAP`), and `design_docs/theory/backend/native-drivers.md`.
- **Gates (all passed):** JIT and Unit suites, the cache tests and `check-run-cache-env`, the r14
  selftest, the four eco-run script legs (138 / 138 / 112 / 112, 0 failed) and the tiered leg with
  lazy swapping, the lazy-only and eager-only walk legs, both TSan drivers (0 reports), the
  switch-off object hashes (all six sets equal E0), stress, `full` (3993 / 3993, 158 / 158,
  399 / 399, eco-run 138 / 138) and `bootstrap` (Stage 4b, 8c and 9b fixed points; eco-run CLI
  25 / 25).
- **Skipped by the user's ruling (not run, not failed):** the `run-jit-run-e2e-tier` parity legs
  (stopped in the first leg, `tier-all`), the whole-corpus run of the default against
  `ECO_RUN_TIER_SWAP=off`, and the two sanity rows with the shipped default (stopped in the first
  row). The user declared step 11 complete on 2026-12-20 with these not run. No figure was taken
  with the shipped default; step 11's `lazy` arm, measured on the test host with the same code
  path, stands for it.

---

## For the index

Text for the coordinator to put into `plans/eco-run-tiering.md`. Nothing here is applied by this
plan's author.

**Front matter** `remaining`: add "step 11 (lazy loop entries, U9) planned, not started".

**Part 2 row** (after row 10):

| 11 | `eco-run-tiering-11-lazy-loop-entries.md` | **Step 11 (lazy loop entries), user ruling U9.** Loop swapping stays behind `ECO_RUN_TIER_TEST_SWAP`, off. A unit tiers without loop entries (its tier-1 object is the switch-off object). Tier-0 code carries a lazy swap site per admitted back edge: a volatile load of the loop's own word in the swap page. At the unit's tier-1 publication the engine sets each loop word to a countdown (`kTierLoopRequestAfter`, provisional 4096); the back edge that counts it to 0 requests that loop's entry with a plain store; the monitor sees it after its round and queues an entry job (`requestLoopEntry`); a tier thread lowers one entry object (`__eco_loop.<k>.<f>` only, from the tier-1 unit module, members as import copies), thread 0 links it on fresh pages and arms the loop word after `membarrier`; the running call transfers at a later back edge. Entry jobs come before unit jobs; no retry; not cached. New switch values `lazy`, `lazy-check`, `lazy-only` (deterministic: sync, slots not redirected, the requesting back edge waits until armed); eager modes kept for comparison. Measured: off, lazy-check, lazy, eager on OneLongCall, LongCalls, the optimized self-compile, Bench jit-core, Hello (off, lazy). | 8.5, 10, U8 | product (test switch) + measurement | CGEN_110 and HEAP_108 added, CGEN_106, 107, 109, HEAP_105, 106, 107, JITC_001, SYS_011 amended; tests and lazy-only legs green; switch-off hashes unchanged; verdict by the rule fixed in the plan (worth it: at least 80 % of eager's OneLongCall gain and a cost on the self-compile and Bench within the lazy check's cost + 1 %). |

**Merge order**: "... -> 09 -> 10 -> 11" (11 after the U8 change has landed).

**Part 9, User rulings, row U9:**

| U9 (2026-12-20) | loop swapping (phase 8.5's open decision; decision record section 7) | After the loop-swapping figures, the user: "Lets keep loop swapping behind a switch for now. Add a new step to the plan, 11, for the implementation of lazy entries, and then measure with lazy swapping on vs off, and compare. Write the plan, then implement it." The coordinator's reading, recorded as such: (1) eager loop swapping stays in the tree behind `ECO_RUN_TIER_TEST_SWAP`, off, unchanged; (2) a new step 11, `eco-run-tiering-11-lazy-loop-entries.md`, builds lazy entries behind the same switch (values `lazy`, `lazy-check`, `lazy-only`) and measures lazy against off, with eager and the lazy check alone as reference arms; (3) under U3 no figure stops the step; (4) nothing ships and no default changes; keeping or dropping either form, and shipping, are later rulings on step 11's record | index front matter, Part 2 (row 11, merge order), 3.7 (CGEN_110, HEAP_108), Part 6 (risk row), Part 8; the new plan |

**3.7 reserved rows:**

| CGEN_110 | `JitLazyLoopEntries` | experiment only: the lazy-sites and entry request forms and the keyed `loopEntry` field; a lazy site tests its loop's own word, counts down, requests with a plain store, waits only in the test wait mode, and transfers as a CGEN_109 site, with no call in its cold blocks but the swap call; lazy-mode tier-1 unit objects carry no form; an entry object defines only its entry, from the tier-1 unit module with members as import copies or declarations; site digests in the optional facts section `swap-sites`; entry objects not cached; `retired` if lazy entries are not kept (full text: step 11) | 11 |
| HEAP_108 | `JitLazyLoopArming` | experiment only: the lazy swap page (area, requests and wait words, per-unit regions of loop words; never a root, never re-protected); who writes a loop word when (want once after `publishHot`'s slot stores; arm, by one release store after the FreshPages link and `membarrier` in `publishLoopEntry` on thread 0, or never, only after the monitor saw the request); entry jobs and their states, priority, exit and no retry, the unit staying Hot; the site-digest check; HEAP_107's GC argument unchanged; `retired` if lazy entries are not kept (full text: step 11) | 11 |

**3.7 amended rows** (table "Existing rows each step amends"): CGEN_106, CGEN_107, CGEN_109,
HEAP_105, HEAP_106, HEAP_107, JITC_001, SYS_011, amended by 11 as this plan's section Invariants
says.

**Part 6 risk row:** "Lazy loop entries (11): an entry object lowered with the unit's members as
import copies is a new shape for the backend (capacity hoisting, leaf ledger) | 11's E4 tool gate
over Bench and the compiler; fallback: members as declarations."

**Part 8 history line:** "2026-12-20, user ruling U9: loop swapping stays behind its test switch;
step 11 (lazy loop entries) planned in `plans/eco-run-tiering-11-lazy-loop-entries.md`."
