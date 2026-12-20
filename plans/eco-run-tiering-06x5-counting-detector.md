---
status: partial
updated: 2026-12-19
remaining: "Built and measured (C0 to C9), plus the either detector (both, both-loops; addenda to 'Decision record' and 'As built'). Record: entry counting is worse than sampling by the fixed rule; count-loops and both are no different; both-loops reads better on the optimized self-compile. A user ruling relayed by the coordinator on 2026-12-19 chooses count-loops going forward and re-explores sampling at the end of the series; that ruling cut the either-detector measurement short (Bench jit-core has under 3 passes there and is not read). Owed: a new plan for what that ruling sets in motion (Design 9's list); 09 re-takes the detector rows on its frozen binary; held gates on the user's go: the whole test binary and stress-test, full, check, bootstrap, the static musl Docker check, Mac and Windows builds. Known and left alone: three eco-system programs fail under the tiny nursery with the walk check with tiering off as well (As built)."
---

# `eco run` tiering, phase 6.5: a counting detector beside the sampler (exploration)

Phase 6.5 of the series indexed in `plans/eco-run-tiering.md` (the index; its Part 3 is the
contract and wins over this file on every name and constant it fixes). It runs **after step 06
(tier scheduler) and before step 07 (cache)**. It is **not** plan 06's internal sub-step 06.5
("The test build and the forced legs"); to keep the two apart this plan is always called
"phase 6.5 (counting detector)" and its own sub-steps are named C1-C9.

Kind: **product code behind a test-only switch, plus a measurement.** The series detects hot units
by sampling (index D1 (a)). This phase builds D1 (b), entry counters in tier-0 code, as a second
detector that can be chosen per run in the test hosts, measures both on the same binary, and
records a comparison. It changes no default.

"Verified" means read in the code on 2026-12-19. Steps 05 and 06 are not built yet; what they will
provide is taken from the index and their plans and marked **(05)**, **(06)**. Anything not checked
is **UNVERIFIED**.

---

## Goal

1. **Counters in tier-0 code.** A unit that may tier gets one 8-byte counter in a counter page of
   the code slab. Every body of the unit adds 1 to it at its entry with a plain (non-atomic) load,
   add and store. Tier-1 objects carry no counters.
2. **A second detector.** The monitor thread reads the counters every `kTierMonitorPeriod` and
   reports a unit as hot when its count reaches a threshold in calls. No signal, no timer and no
   handler are used in that mode. The verdict reaches the scheduler exactly as the sampler's does
   (`requestTierUp`).
3. **A switch, test hosts only.** `ECO_RUN_TIER_TEST_DETECT=sample|count|count-loops`, default
   `sample`. Nothing is documented as a product option.
4. **A loop variant, last and reduced.** `count-loops` also adds 1 at every loop back edge, so a
   unit that spends a long time in one call is visible (Design 3).
5. **The comparison.** Self-compile (optimized and dev), the compiler building Hello, Bench
   jit-core and json-long, and four workloads chosen to separate the detectors, each run with
   tiering off, with `sample`, with `count`, and with each detector alone (tier-up disabled).
   Detection lag, wrong picks and misses, the cost of the increments, wall time, CPU, RSS and code
   size.
6. **A decision record** with a fixed table and a rule written before any row is taken (Design 9).

Under user ruling U3 no figure of this phase stops the series. Its result is evidence for the
final keep-or-drop record (index Part 5) and for a later choice of detector.

**The shipped detector stays sampling.** Step 10 switches `--optimize` on with the sampler unless
the user rules otherwise after seeing this phase's record (and 09's detector rows on the frozen
constants). This plan does not design "counting as the product detector"; Design 9 lists what the
record must hold so that the user can rule, and what such a ruling would set in motion.

### Non-goals

- No on-stack replacement. A call that is running in tier 0 finishes in tier 0 under every
  detector.
- No type, branch or call-site profiles; no profile kept between runs; no use of the counts by the
  optimiser.
- No change to any default, to `--tier`, `ECO_RUN_TIER`, `ECO_RUN_TIER_HOT_MS`, or to the
  sampler's constants. This phase tunes nothing of the sampling path (09 stays its only tuner).
- No counting stubs (D1 (c)): calls between units load the slot and call the body directly
  (`applyLazyCallForms`, `runtime/src/codegen/EcoBackend.cpp:919-956`), so stubs see only calls
  through function addresses. Stub counts would miss most calls.
- No threshold check in JIT code (count down, branch, call a runtime function). Rejected for this
  phase in Design 2.
- No new eco dialect op, no change to the MLIR pipeline, to AOT objects, or under
  `runtime/src/allocator/`.
- No removal of the sampler, of step 04's work, or of signal 61's reservation.
- macOS, Windows, eager mode: tiering is off there; nothing here changes that.

---

## Depends on / provides

**Depends on:**

| from | what this phase uses |
|---|---|
| 02 | `UnitRequest`, `hotUnitRequestFor`, `LazyUnitNames`, the key guards, `eco-native-lower-check --hot-all` (verified, Current state) |
| 03 | `publishHot`, the publication hooks, `jit-tier-tsan`, the probe fixture of `JitTierRun/RedirectWhileRunning` (verified) |
| 04 | nothing new. It stays whole (Design 6) |
| 05 | the monitor thread, `hot.csv`, `TierPolicy`, `LoadOptions::{tier, tierHotNs}`, the sampler **(05)**; see "Requires of 05/06" |
| 06 | `requestTierUp`, `TierState`, `tierEligible`, the `tier` rows, the test build (`ECO_RUN_TIER_TESTING`, `EcoTierTesting.h`, `eco-run-tiertest`, sync and drain modes), `LazyTotals::{tierEntries, tierPublished}` **(06)**; see "Requires of 05/06" |
| 00 | the oracle hot lists `hotlist-{opt,dev}-a.csv` (columns `head,unit,ops,hot_s,l2_s,k2_s,t0_s`; 781 and 864 units at theta 10 ms) and the pinned `compiler.mlir` / `compiler-dev.mlir`, in `/tmp/ecorun/tier-build/keep/tier00/` (ruling R-B5) |
| 01 | `benchmarks/eco-run-tiering-proto/proto-run.py` (the row runner; reused if it fits, C8) |

**Provides** (names later steps may meet; all are removed if counting is not kept, "Removal"):

| name | meaning | where |
|---|---|---|
| `eco::UnitCounting { None, Entries, EntriesAndLoops }`, `eco::kUnitCounterPrefix` = `"__eco_count."` | what a tier-0 object counts; the counter symbol's prefix | `runtime/src/codegen/EcoObjectLowering.h` |
| `UnitRequest::counting` (fifth field, default `None`; **keyed**, a key line only when it is not `None`) | the request's counting form | `EcoUnitLowering.h` |
| `LazyUnitNames::counting` (fifth field; input, from the request) | the same, for the backend | `EcoBackend.h` |
| `eco::jit::CounterPage`, `eco::jit::CountSource` | the counter words in the slab; the detector that reads them | new `runtime/src/jit/EcoUnitCounters.{h,cpp}` (LLVM-free header) |
| `eco::jit::TierDetect { Sample, Count, CountLoops }`, `tierDetectName`, `parseTierDetect`; `kTierHotCalls` (*provisional*, set by C8's calibration) | the detector choice; the default threshold in calls | `EcoTiering.h` |
| `LoadOptions::{tierDetect, tierHotCalls}`, `LazyEngineOptions::{tierDetect, tierHotCalls}` | plain fields; no shipped host sets them | `EcoProgramLoader.h`, `EcoLazyEngine.h` |
| `ECO_RUN_TIER_TEST_DETECT=sample\|count\|count-loops`, `ECO_RUN_TIER_TEST_HOT_CALLS=<n>` | read only by the test hosts | `EcoTierTesting.h` (06's) |
| `eco-native-lower-check --count-units[=loops]` | dump tier-0 objects lowered with counters | `EcoNativeLowerCheck.cpp` |
| `events.csv` first-line pairs `tier_detect=<name> tier_hot_calls=<n>` (only when the detector is not `sample`); `hot.csv` column `calls` and first-line pairs `detect= hot_calls=` (only when not `sample`) | unit log | `EcoLazyEngine.cpp` |
| CGEN_108 `JitUnitCounters` | new invariant row | `design_docs/invariants.csv` |
| `benchmarks/eco-run-tiering-detect/` | `detect-run.py`, `detect-analyse.py` (with a self-test), `results.md`, the two synthetic programs | |

### Requires of 05/06

05 and 06 are not built when this plan is written. The coordinator may pass these on. The
index's rule still holds ("a plan places requirements only on later steps"): **whatever 05 and 06
land without is done by C1 of this phase as a refactor**, with the sample path's behaviour and
tests unchanged. The implementer of this phase re-reads the as-built code first (C0) and records
which items were already met.

Requires of 05:

1. The monitor does not read the sample ring directly. It reads hotness through one seam,
   `eco::jit::HotSource` in `EcoHotSampler.h` (LLVM-free):
   `bool start(std::string &why)` (on the mutator, in `markMainStarted`);
   `void stop()` (idempotent, any thread);
   `void poll(int64_t nowNs, std::vector<HotVerdict> &over)` (monitor thread only; called every
   `kTierMonitorPeriod` and once more after `stop`; appends each unit that crossed the source's
   threshold since the last call, as `{unit, score}`);
   `const char *name()`; and `void describe(HotLog &log)` (the first-line pairs and per-unit rows
   of `hot.csv`). `HotSampler` (timer, handler, ring, `UnitCodeIndex` attribution, theta) is the
   implementation named `sample`.
2. The monitor (thread, period, stop and join order, crash-reporter registration, `overAt`,
   `setOverListener`) is a class of its own that holds a `HotSource &`. It calls the over-listener
   once per unit, on the monitor thread, with no lock held.
3. `sigaction`, `timer_create`, the ring and the handler are touched only inside the sample
   source's `start` and `stop`. A run with another source installs no handler and arms no timer.
   `eco-run` still reserves signal 61 always.
4. A timer failure at `markMainStarted` is the source's `start` returning false with `why`; the
   engine maps that to `TierOff::Timer` and the driver prints the source's text.
5. `hot.csv` is written by one function from the source's `describe` output. With the sample
   source the file is byte for byte what 05's plan says.
6. `LazyTotals::{tierSamples, tierSampledNs, tierSamplesDropped}` are filled from the source and
   are 0 for a source without samples.

Requires of 06:

7. Detection reaches the scheduler only through `UnitScheduler::requestTierUp(unit)`, called from
   the monitor's over-listener. No scheduler code names `HotSampler`; the engine names it in one
   place, where the source is constructed.
8. The engine builds every tier-0 request in `LazyEngine::request(unit)` and every tier-1 request
   with `hotUnitRequestFor(plan_, unit, lowering_)` from the run's base `ObjectLoweringOptions`,
   never by copying a tier-0 `UnitRequest`.
9. Per-unit eligibility (`tierEligible`) and the resolved policy are known in `LazyEngine::create`
   and readable by the engine before `start()` lowers its first unit.
10. `hot.csv` has one row for every unit with a score, with `over_s` set for every unit that got a
    verdict, whether or not its tier job ran before exit. `events.csv` has a `tier` row with
    `hot_s`, `start_s`, `lowered_s`, `published_s` for every tier job that ended.
11. The test hosts read their variables in one function (`applyTierTestEnvironment`).
    `eco-run-tiertest` accepts every option `eco-run` accepts and differs from it only by the
    macro on the driver library.
12. `ECO_RUN_TIER_HOT_MS=3600000` in a full tiering run keeps the sampler and the monitor running
    and queues nothing (09's TD4 relies on the same).

---

## Current state

Verified 2026-12-19 in the tree as steps 00-03 left it (04 is finishing).

- **Requests.** `UnitRequest { moduleName, owned, bodyPrefix, lowering }`
  (`runtime/src/codegen/EcoUnitLowering.h:71-79`). `unitRequestFor` names the module
  `eco-unit-<head>` where the head is `members[0]`, so `owned[0]` is the head's public name
  (`EcoUnitLowering.cpp:103-112`). `hotUnitRequestFor` starts from `unitRequestFor` and sets the
  module name, the prefix and the level (`:114-122`). The engine's one tier-0 request builder is
  `LazyEngine::request` (`runtime/src/jit/EcoLazyEngine.cpp:773-777`).
- **Lowering options.** `ObjectLoweringOptions` has seven fields
  (`runtime/src/codegen/EcoObjectLowering.h:52-68`). Its lines are part of the **engine key**
  (`appendObjectLoweringKey`, `runtime/src/jit/EcoRunDriver.cpp:693, 716`;
  `EcoRunCache.cpp:296`), so a new field there would key every entry of the run apart, the data
  unit and tier-1 objects included.
- **Key guards.** `runtime/src/jit/EcoUnitLoweringKey.cpp:27-67`: field counts of
  `ObjectLoweringOptions` (7), `UnitRequest` (4), `EcoObjectCodegenOptions` (3), `EcoBackendJob`
  (18), `PartitionWorkerInfo` (6), `LazyUnitNames` (4), each a `static_assert`.
  `appendUnitRequestKey` (`:139-157`) writes `bodyPrefix=` only when it is not the default, so
  tier-0 key lines did not change in step 02. The entry key is built from the request lines at
  `EcoLazyEngine.cpp:507`.
- **Where bodies are named.** In the partition worker, after RS4GC (`EcoBackend.cpp:5821`) and
  after the optimiser (`:5829`): `renameLazyUnitBodies`, `applyLazyCallForms`, then
  `collectExternalNames` (`:5833-5838`), then emission. `renameLazyUnitBodies` (`:965-996`) names
  each owned definition `bodyPrefix + n`. Direct calls inside a unit keep the body; calls into
  other units load `__eco_slot.n` (`:919-956`).
- **External names are checked.** `linkAndPublish` refuses a unit that references a body it does
  not define and sends every external name that is not a program name or a known `__eco_slot.`
  to `checkUnitSymbols` (`EcoLazyEngine.cpp:1175-1187`). `publishHot` does the same for tier-1
  objects (`:1361-1371`). The cache's pre-link check is `preLinkCheck` (`:444`, called `:523`).
- **Tier-1 objects define nothing but bodies.** `hotObjectRefusal`
  (`EcoUnitLowering.cpp:164-214`) refuses initialisers, other global definitions and writable
  sections. An undefined reference is not refused by it.
- **The slab.** `CodeSlab::allocate(bytes)` hands out whole pages, readable and writable, from
  the code end (`runtime/src/jit/CodeSlab.cpp:144-155`). The stub block takes its slots part that
  way before any link (`EcoStubBlock.cpp:219`; created in `start()`, `EcoLazyEngine.cpp:853`),
  and its symbols are absolute symbols of the engine (`defineAbsolute`, `:866-871`).
  `prepareLink` opens its window at the page holding the code end and `endLink` re-protects from
  there to the new code end (`CodeSlab.cpp:210-262`), so pages handed out by `allocate` before a
  link are never re-protected. One `JitCode` `Code` range covers the whole slab (`:882`).
- **The unit log.** A unit published after main has one `call:<requester>` row whose `request_s`
  is the time of its first call (`EcoLazyEngine.cpp:1076-1094`; `requestNs` is set in `resolve`,
  `:1435-1444`). `objects.csv` has `code_size` and `data_size` per object (`:847-848`).
- **A counting pass already exists, for another purpose.** `ECO_CALL_CENSUS` adds counter
  increments before calls and registers them through an initialiser
  (`instrumentCallCensus`, `EcoBackend.cpp:287-414`); 06 turns tiering off under it. It is not
  reused: it counts call sites by kind, defines data in every object, and needs `.init_array`.
- **Invariants.** CGEN_106: "a unit's object depends only on its unit module and the lowering
  options"; the plan and unit ids depend on no run setting. CGEN_107: tier-1 objects; "UnitRequest
  bodyPrefix is keyed (a key line only when it is not kLazyBodyPrefix ...)". HEAP_105: publication
  order, tier-0 code stays linked for ever. JITC_001: the key holds "every field of
  ObjectLoweringOptions ..." in the engine key and "every field of UnitRequest guarded by a field
  count" in the entry key. JITC_002: `ECO_RUN_*` names are run-only. The rows end at CGEN_107,
  HEAP_105, SYS_013 today (`design_docs/invariants.csv:964-976`); 05 adds SYS_014, 06 HEAP_106.
- **Measured so far** (step reports 00-03, `RULINGS.md`). The sampler's timer delivers one signal
  per 4 ms kernel tick whatever period is asked (R-B4). Sampler cost: +1.24 % on the self-build,
  +0.30 % on jit-core (01 P8). Oracle hot lists at theta 10 ms: 864 units (dev), 781 (opt).
  Self-build tiered with an oracle list: 111.3 s (opt), 139.2 s (dev); untiered `-O2` 143.0 /
  170.5 s; untiered `-O0` 149.6 / 180.1 s. `-O0` steady state is 2.09 x `-O2`. Tier-0 objects are
  byte-identical before and after every step so far (13,934 files, by sha256). Single runs have
  shown outliers of 3 % and 9 % that did not repeat (R-B9).

---

## Design

### 1. Where the count lives

**One counter per unit, not per function.** Tiering works on whole units, so the detector needs
one number per unit. Every member of a unit adds to the same word. Per-function counters would
double the page for no decision this phase takes.

**Only units that may tier have a counter.** The engine sets `UnitRequest::counting` for unit `u`
when tiering is resolved on in `create`, the detector is `Count` or `CountLoops`, and `u` is
eligible (06's `tierEligible`: not the data unit, not pinned, at most `kTierMaxUnitOps` ops). The
choice is fixed for the run: if tiering stops later (membarrier, facts failure), the units keep
counting and nobody reads the page.

**The counter page.** `CounterPage::create(slab, units)` takes `roundUp(8 x units, page)` bytes
with `CodeSlab::allocate` in `start()`, right after the stub block and before any unit is linked.
The pages are readable and writable for ever and zero at the start (fresh anonymous pages). Word
`u` belongs to unit `u`. The compiler has 74,818 units (step 02): 147 pages. The engine defines
one absolute symbol per counting unit, `__eco_count.<head public name>`, with `defineAbsolute`
(not callable), as it does for `__eco_slot.n`. The page is in the slab so that code reaches it
with a 32-bit PC-relative displacement. It is announced as one `objects.csv` row of kind
`counters` (code size 0), so the slab accounting stays complete.

Why a page of the engine and not a global in each object: a tier-0 object then defines no data of
its own, the monitor reads one dense array, and the counter's address needs no lookup after the
link.

**Why this is safe beside the GC, links and redirects.**

- The page holds integers, never a heap pointer. It is not a root and is never scanned. The
  `JitCode` range of the slab classifies return addresses only; no PC is ever in the page.
- `prepareLink` and `endLink` re-protect only pages from the code end at `prepareLink` upward
  (Current state), so a packed or fresh-page link never touches the counter pages. A test checks
  this on `CodeSlab::pageStates()`.
- The increment is not a call. It adds no safepoint and no stack-map record, and it is inserted
  after RS4GC and after the optimiser, so statepoints and gc-leaf stamps are those of the
  uncounted lowering. A test compares the two lowerings' `gcReport`.
- A redirect changes slots, never counters. After a tier-up, tier-0 frames still running and
  direct calls inside tier-0 bodies keep counting; the monitor ignores a unit after its verdict.

### 2. The increment, and why the monitor polls

`addUnitCounters(Module &, const LazyUnitNames &)` (new, `EcoBackend.cpp`) runs between
`applyLazyCallForms` and `collectExternalNames` (`:5836-5837`), so the counter symbol is in the
unit's external names. It declares `@__eco_count.<owned[0]>` (an `i64`, external, hidden,
`dso_local`, align 8) and inserts at the first insertion point after the allocas of each body's
entry block:

```
%c  = load i64, ptr @__eco_count.<head>, align 8
%c1 = add i64 %c, 1
store i64 %c1, ptr @__eco_count.<head>, align 8
```

Not volatile, not atomic. It skips a `naked` function (none is expected in an eligible unit).

**Cost at `-O0`.** Expected: three instructions (load, add, store through a PC-relative address),
about 21 bytes, one load and one store per call, no branch. With instruction selection that folds,
one `add` to memory. Which form eco's `-O0` code generation emits is **UNVERIFIED**; C3 reads it
from a disassembly and records instructions and bytes per increment. The counters of 8 units share
a cache line; the measurement (Design 8, rows `count-only`) shows what that costs.

**Plain, not atomic.** Only the mutator runs program code, so each word has one writer. The
monitor reads a word with a relaxed atomic load of an aligned 8-byte value: on x86-64 it sees some
value the mutator stored. The count is a heuristic; a stale read delays a verdict by one period.
A `lock add` would cost an order of magnitude more per call for nothing. (That no second thread
ever runs program code is **UNVERIFIED** here; if one did, increments could be lost, which
undercounts and breaks nothing.)

**The count is never exact about source calls.** At base `-O1` the optimiser may have inlined or
merged calls inside the unit before the increment is added. Nothing but the detector reads a
counter, so no program behaviour depends on it. Whether any code-generation pass after the
insertion uses a body's memory-effect attributes is **UNVERIFIED**; the worst outcome is a wrong
count.

**The monitor polls; JIT code never checks the threshold.** `CountSource::poll` reads the words of
the units that have no verdict yet and reports those at or above the threshold. Rejected: the
count-down form (subtract, branch on zero, call a runtime function). It gives a verdict with no
polling delay, but it puts a branch and a cold call in every function, the call needs a gc-leaf
callee and changes what a leaf function contains, and the objects grow more. The polling delay is
at most one monitor period (10 ms), the same order as the sampler's (a 4 ms tick plus the same
monitor period). If Design 8 shows the delay or the scan is what hurts counting, the count-down
form is named in the record as the follow-up; it is not built here.

**The scan's cost.** One pass reads at most 8 x (counting units without a verdict) bytes: about
600 KiB for the compiler, every 10 ms. Reading a line the mutator is writing moves that line
between cores. `count-only` rows measure the increments and the scan together. Only if that cost
is above the sampler's (Design 9, secondary table) is one diagnostic pair taken with the scan
period raised to 100 ms (plain field `LazyEngineOptions::tierCountScanNs`, test hosts only, from
`ECO_RUN_TIER_TEST_COUNT_SCAN_MS`), to split the two.

### 3. Entries and loops

An entry count sees calls. A unit that runs for seconds inside a few calls (a tail-recursive loop
compiled to a jump, an `scf.while`) stays below any useful threshold: a **miss by construction**.
The sampler sees it after theta of CPU time. Without OSR the call in progress stays in tier 0
either way, but later calls of the unit run tier 1 only if it was detected.

The comparison exposes this in three places (Design 8): the two "few long calls" workloads (the
synthetic `LongCalls` and the jit-core workload the selection rule picks), the misses by hot-time
weight on the self-compile, and the offline table "sampled CPU in units whose final count is below
the threshold".

**A back-edge variant is in scope, last and on a reduced row set** (`count-loops`,
`UnitCounting::EntriesAndLoops`). Reason: the user asked for counting "as the JVM does", and the
JVM counts back edges for this exact case; a comparison of entry counts alone would be known in
advance to be unfair on loop-heavy code. It is bounded: the same counter word, the same pass, the
same monitor. `addUnitCounters` builds the dominator tree and `LoopInfo` of each final body and
puts the same three instructions in every latch block before its terminator (a latch with a
conditional branch over-counts iterations slightly; irreducible cycles are not found and stay
uncounted). One back edge weighs 1, as one entry: no second threshold. C9 builds and measures it
after the entry-count record is written, so that record never waits for it. It still gives no OSR:
it only makes the unit hot for its later calls.

### 4. The key, CGEN_106 and object identity

- **The counting form is a field of the request, not of `ObjectLoweringOptions`.** The index's D1
  row and 05's "Under D1 (b)" sketch an `ObjectLoweringOptions` field. That would enter the
  engine key (Current state) and key the data unit and every tier-1 object apart per detector, and
  `hotUnitRequestFor` would have to clear it. With `UnitRequest::counting` the engine key is
  unchanged, the choice is per unit, and a tier-1 request is uncounted by construction.
- **Key line.** `appendUnitRequestKey` writes `counting=entries` or `counting=entries+loops` only
  when the field is not `None` (as `bodyPrefix`), so uncounted key lines do not change and the
  golden test `Tier0RequestLinesUnchanged` stays as it is. Field counts: `UnitRequest` 5,
  `LazyUnitNames` 5. `LazyUnitNames::counting` is classified "from `UnitRequest::counting`
  (keyed)".
- **No cross-use.** A counted object is stored under a key that holds the `counting=` line. A run
  whose request for that unit is uncounted computes a key without it, and the reverse. The
  facts of a counted entry list `__eco_count.<head>` among the external names; `linkAndPublish`
  accepts that name only for a unit whose own request counts and whose head it names, and
  otherwise fails the link with no trace, which deletes a cached entry and lowers afresh.
- **The switch is run-only; the request field carries the difference.** `ECO_RUN_TIER_TEST_DETECT`
  is an `ECO_RUN_*` name and never keyed (JITC_002). That is sound for the same reason `--tier` is
  (index 3.6): it selects requests, and requests are keyed. `check-run-cache-env` must stay green.
- **CGEN_106.** "A unit's object depends only on its unit module and the lowering options" becomes
  "... and its request (the lowering options, the body prefix and the counting form)". The unit
  plan and unit ids still depend on nothing of this. The counter symbol's name comes from
  `owned[0]`, which is in the request.
- **Tier-1 carries no counters**, enforced three times: `hotUnitRequestFor` leaves `counting` at
  `None`; `lowerUnitModule` refuses the hot prefix with any counting form, and any counting form
  for the data unit, before translation; `publishHot` refuses a lowered unit with an external name
  that starts with `kUnitCounterPrefix`.
- **The hash check used so far** (step 02's `t0-hash.sh` over Bench and HttpEcho at `-O0` and
  `-O2`, 13,934 files, and `aot-hash.sh`): with no counting form, tier-0 and AOT objects are
  sha256-equal to this phase's start. With `--count-units` the tool writes a second set; it is
  equal across two tool runs (deterministic) and is recorded with its total bytes.
- **Parity compares outputs only.** Objects differ between detector settings by design; every
  gate compares program output and exit status.

### 5. The threshold, and comparing it with theta

`kTierHotCalls` is the count at which a unit is hot. `ECO_RUN_TIER_TEST_HOT_CALLS=<n>` overrides it
(a whole number 1..2^62; `0` is an error: forced mode stays `ECO_RUN_TIER_HOT_MS=0`, which needs no
detector under either setting). Under `count`, `ECO_RUN_TIER_HOT_MS` values other than `0` are
ignored and the `--verbose` line reads `hot <n> calls`.

A count and a CPU time are different units. The phase makes them comparable in three ways, all
written down before any tiered row is taken:

1. **Calibrated out of sample (the headline rows).** On the development set only (Bench jit-core's
   tuning half by 09 Design 1's split rule, json-long, Hello as a guest) take one `sample-only` and
   one `count-only` run per workload. `S_w` = eligible units with `cpu_s >= 10 ms`; `C_w(N)` =
   units with `calls >= N`. `N_cal` is the value on the grid 50 x 2^k (k = 0..11) that minimises
   `|sum_w C_w(N) - sum_w S_w|`; a tie takes the larger N. `kTierHotCalls = N_cal` is frozen
   before any compiler row is run under `count`.
2. **Equal picks in sample (one extra arm on the optimized self-compile).** `N_eq` is the grid
   value whose pick count on that workload's `count-only` run is nearest to the number of units
   the `sample` rows queued there. Labelled in-sample.
3. **A fixed sweep.** Online, single runs, on the optimized self-compile, the Hello build and
   json-long: N in {100, 1,000, 10,000, 100,000} and theta in {1, 10, 100} ms. Offline, for every
   workload, from the detector-only rows' final per-unit scores: picks, precision and recall at
   every grid value (no extra runs). Sweep rows are labelled "1 run, not decision-grade".

### 6. The monitor under `count`; what stays from step 04

- **Same thread, no signal.** `CountSource` implements `HotSource` (Requires 1). Its `start` does
  nothing that can fail; `stop` does nothing; `poll` scans. The monitor thread, its period, its
  stop order and its listener are 05's. Under `count` no `sigaction` is made for signal 61, no
  timer is created, the ring is not used, and `UnitCodeIndex` is not registered on the
  publication hook.
- **`poll`.** For each counting unit without a verdict, in unit order: read the word; at or above
  the threshold, append a verdict with the count and mark the unit. The final `poll` after `stop`
  also reads every counting unit's word for `hot.csv`. `over_s` is the poll's time.
- **Verdict to scheduler.** The monitor's listener calls `requestTierUp(u)` (Requires 7). A false
  return is final for that unit, as under sampling. A unit with a nonzero count is `Published`:
  the mutator leaves the demand pause only after the scheduler marked it so.
- **`hot.csv` under `count`:** the first line gains `detect=count hot_calls=<N> counted=<units>
  scans=<k>`; the header gains a last column `calls`; `samples` is 0 and `cpu_s` 0. Under
  `sample` the file is unchanged.
- **Policy resolution is not touched.** `resolveTierPolicy` still turns tiering off for a failed
  timer probe or a tracer, under `count` too, although counting needs neither. Lifting that is
  part of what a ruling for counting would order; the record lists it (Design 9).
- **What stays from step 04 whatever the detector:** `eco-run` reserves signal 61 always (guest
  behaviour must not depend on a switch); `SignalService` refuses it; exec and spawn reset it; the
  `EINTR` and short-transfer fixes; SYS_013; `run-signal-storm`. Counting removes the *use* of
  the signal on the mutator in its mode, not the hardening.

### 7. The switch

- **Test hosts only.** `ECO_RUN_TIER_TEST_DETECT=sample|count|count-loops` and
  `ECO_RUN_TIER_TEST_HOT_CALLS` are read by `applyTierTestEnvironment` (`EcoTierTesting.h`,
  behind `ECO_RUN_TIER_TESTING`: `eco-run-tiertest`, `EcoRunner`, `ecoc`). They set the plain
  fields `LoadOptions::{tierDetect, tierHotCalls}`. The engine stays macro-free (index 3.8, M8).
  A value other than the three names is an error of the host. `count` and `count-loops` with
  tiering off change nothing: no unit counts.
- **Name.** The index's test variables are `ECO_RUN_TIER_TEST_*`; a bare `ECO_RUN_TIER_DETECT`
  would read as a shipped setting beside `ECO_RUN_TIER` and `ECO_RUN_TIER_HOT_MS`. That bare name
  is left free for the product spelling, should the user rule that counting ships.
- **Not documented** in `docs/eco-run.md`, `docs/options.md` or `--help`.
- **Same binary.** Every measured row of this phase runs on `eco-run-tiertest`, including the
  `off` rows. Its engine library is the shipped one (06 Design 10). One control pair per long
  workload (`eco-run` against `eco-run-tiertest`, `--tier=off`) shows the host makes no
  difference.

### 8. Measurement protocol

**Rules.** Index Part 5's measurement rules and the build brief: one timed run at a time, started
only when the 1-minute load is below 1.5, no idle waits (R-B8), the load recorded beside each
figure, `ulimit -c 0`, no build or test beside a run. Every row is `--no-cache` and sets
`ECO_RUN_UNIT_LOG` (the metrics below read the unit log; the `off` rows set it too, so its cost is
in every arm). Every row's
output is checked (the self-build writes the fixed point; Bench digests against an untiered run of
the same binary); a mismatch stops the session and is a correctness blocker. Scratch under
`/tmp/ecorun/tier-build/step06x5/`; small result files under `benchmarks/eco-run-tiering-detect/`;
nothing under `local-dev/`.

**Workloads.**

| id | workload | kind | oracle |
|---|---|---|---|
| W1 | optimized self-compile (`compiler.mlir` of `keep/tier00`, the command of step 02's report, section 5) | long | 00's `hotlist-opt-a.csv` |
| W2 | dev self-compile (`compiler-dev.mlir`; the index's dev-mode exception) | long | 00's `hotlist-dev-a.csv` |
| W3 | the compiler building Hello (P_short, optimized compiler MLIR) | short | reference run |
| W4 | Bench jit-core, geomean (`spec-predict-peak.sh` method). All 26 workloads run; the primary figure is the geomean of the **held-out half** (11, 09 Design 1's split), which `N_cal` never saw; the tuning half's and the whole list's are given beside it | steady state | reference run |
| W5 | Bench `json=25000 --warmup 262 --runs 10`, median timed run (in the calibration set: `N_cal` saw its pick counts, never its times; labelled so) | steady state | reference run |
| W6a | `LongCalls` (synthetic: one tail-recursive loop of about 1 s at `-O0`, called 8 times from `main` through a non-certain block so that it is a unit of its own) | separator, few long calls | by design |
| W6b | `ShortCalls` (synthetic: several hundred small functions in separate units, each called a few thousand times and holding under 1 ms of CPU, then one hot kernel of a few seconds) | separator, many short calls | by design |
| W6c | the tuning-half jit-core workload with the largest share of sampled CPU in units whose final count is below `N_cal` | separator, picked by rule | reference run |
| W6d | the tuning-half jit-core workload with the most units at or above `N_cal` whose sampled CPU is below theta | separator, picked by rule | reference run |

W6c and W6d are picked from the calibration runs before any tiered row. The synthetic programs are
built with `--optimize` by the Stage 1 front end; C8 checks in their unit logs that the intended
functions are units of their own.

**Rows** (base level `-O0` except `off-O2`; all on `eco-run-tiertest`):

| row | setting |
|---|---|
| `off-O0` | `-O0 --tier=off` |
| `off-O2` | `-O2 --tier=off` (what `--optimize` means today) |
| `sample` | `--tier=on`, detector `sample`, the constants as 06 landed them (theta 10 ms, period 1 ms, k 2) |
| `count` | `--tier=on`, detector `count`, `N_cal` |
| `sample-only` | as `sample` with `ECO_RUN_TIER_HOT_MS=3600000`: the detector runs, nothing tiers |
| `count-only` | as `count` with `ECO_RUN_TIER_TEST_HOT_CALLS=4611686018427387904`: counted tier-0 code and the scan, nothing tiers |
| `count-eq` | W1 only: `count` at `N_eq` |
| `count-loops`, `count-loops-only` | C9 only, on W1, W4, W5, W6a-d |

`sample-only` and `count-only` isolate each detector's overhead against `off-O0`. On W4 and W5
`count-only` is the upper bound of the increments' steady-state cost: all code stays at `-O0` and
every call of an eligible unit pays.

**Repeats and spread.** Every figure a conclusion rests on comes from **at least 3 repeats**. A
repeat is one pass over all rows of a workload; the order rotates by two positions each pass, so
no row always follows the same neighbour. Reported per arm: every run, the median, and the spread
`s = (max - min) / median`. If an arm's spread is above 3 %, two more whole passes are taken for
that workload (5 at most) and the median of all is used. No run is ever dropped. A difference
between two arms counts only if it is larger than `n = max(1 %, 2 x the larger spread)` (ruling
R-H); inside `n` it is "no different". 4 CPUs: W1 and W3 with rows `off-O0`, `sample`, `count`
under `taskset -c 0-3`, 3 passes, reported.

**Metrics and where each comes from.**

| metric | source |
|---|---|
| wall, user + sys CPU, peak RSS | `/usr/bin/time -v` around the process |
| units picked `P` | units with `over_s` set in `hot.csv` (Requires 10) |
| units tiered; tier work time | `tier` rows of `events.csv` with outcome `hot`; `lowered_s - start_s` summed over all `tier` rows, plus `LazyTotals::tierFactsNs`. This is thread wall time, the engine logs no per-thread CPU; the row's user + sys minus its detector-only row's is given beside it |
| detection lag, per unit published after main | verdict lag `hot_s - request_s` and tier-1 lag `published_s - request_s`, with `hot_s`, `published_s` from the unit's `tier` row and `request_s` from its `call:` row. Median, 90th percentile, maximum. Units published before main have no first-call time; their lags are counted from the `main` row and listed apart |
| wrong picks and misses | below |
| cost of the increments | `count-only` against `off-O0` (wall and user + sys); on W4 and W5 the timed-run ratio; statically, instructions and bytes per increment from C3's disassembly |
| residual steady-state cost | `count` against `sample` on W5's timed runs (hot code is tier 1 and uncounted in both) |
| code size | sum of `code_size` in `objects.csv` by object kind; the counter page's bytes; total object bytes of `eco-native-lower-check` with and without `--count-units` |

**Wrong picks and misses, defined.** `E` = the eligible units of the run. `O` = the oracle set,
`w(u)` = the oracle weight.

- W1, W2: `O` = the heads of 00's hot list for the mode, matched by head name; `w(u)` = its `t0_s`
  (tier-0 mutator seconds by perf). The list is independent of both detectors. It is valid only
  if the run's `plan_hash` (first line of `events.csv`) equals 00's (`9d342357ad7f58ca` opt,
  `c95fe05563edc055` dev); otherwise the metric is `not evaluated (plan hash)` and the reference
  rule below is used and labelled.
- Other workloads: `O` = units of `E` with `cpu_s >= theta` in the workload's `sample-only` run,
  `w(u)` = that `cpu_s`. This reference is the sampler's own measure. On these workloads the
  sampler's scores are a self-check, and only counting's scores and the wall times are read.
- Precision by unit = `|P ∩ O| / |P|`. Recall by unit = `|P ∩ O| / |O|`.
- Recall by hot-time weight = `sum of w over P ∩ O / sum of w over O`. Its complement is the share
  of hot time the detector never saw: the measure of the entry counter's blind spot.
- Wasted tier work = tier work time of the units in `P \ O` over the tier work time of all of `P`.
  This is the time-weighted form of a wrong pick (a wrong pick costs its tier job, not its weight).
- All four are computed twice: from the tiered row (`sample`, `count`), and offline from the
  detector-only row's final scores at the same threshold (picks without the feedback of tier-ups).

### 9. The decision record

Written into this file's "Decision record" by C8 (and extended by C9). Fixed form:

**Primary table**, one line per workload W1-W5: medians of `off-O0`, `off-O2`, `sample`, `count`;
`d = count / sample - 1`; `n`; the reading. Readings: **better** if `d < -n`, **worse** if
`d > +n`, else **no different**.

**The rule** (fixed now, so that the result is not argued afterwards):

- **Counting is better** if it is better on W1 or W3 and worse on none of W1, W3, W4, W5.
- **Counting is worse** if it is worse on any of W1, W3, W4, W5 and better on none of them.
- **Mixed** if it is better on some and worse on others of W1, W3, W4, W5; both sides are stated.
- **No different** otherwise.

W1, W3, W4 and W5 are the optimized-mode rows, the use step 10 switches on. W2 (dev mode) is
reported beside them and does not enter the word.

**Secondary table** (reported; none changes the word): W2; W6a-d with each detector's wall and
picks; the 4-CPU rows; detector-only overhead of each detector on every workload; lag
distributions; precision, recall, weighted recall and wasted tier work; peak RSS; code size; the
sweep; `count-eq`; and, after C9, the `count-loops` rows with one flag, **"entry counts miss long
calls: yes / no"** (yes if `count` is worse than `sample` on W6a or W6c by more than `n` and
`count-loops` is not).

**Qualitative table** (facts, not measurements): signal on the mutator; exposure to blocking
calls, tracers and seccomp; whether tier-0 objects equal untiered ones; cache key sets; whether the
picks of a deterministic program repeat between runs (C8 checks it on W5 for both detectors);
visibility of long calls; what each detector measures.

**What the record must hold for the user's ruling:** the three tables; the word and the rule that
gave it; every run with its load, in a linked file; the sha256 of the binaries and inputs; every
UNVERIFIED item; and two lists:

- *If counting is not kept:* the removal list ("Removal" below).
- *If the user rules that counting ships or becomes the default:* this is a new plan before
  step 10, not designed here. It would have to settle at least: the product spelling of the
  switch and whether the sampler stays as an alternative; `resolveTierPolicy` without the timer
  and tracer reasons under counting; SYS_014 and the docs; the parity legs of step 10 run under
  the shipped detector; whether step 04's reservation is still wanted; and 09's constants for the
  chosen detector.

**The default does not move in this phase or because of it.** Step 10 ships sampling unless the
user rules otherwise on this record and 09's detector rows.

### Alternatives rejected

- **An `ObjectLoweringOptions` field** (the index's sketch): Design 4.
- **Per-function counters; a counter global in each object; atomic increments; the count-down
  form; counting stubs:** Designs 1, 2 and Non-goals.
- **Both detectors at once in one run** (the sampler observing while counts decide): one more
  mode to test, and the counted run would carry the sampler's cost. The programs are
  deterministic, so per-unit calls and per-unit CPU from two runs are joined by head name.
- **A shipped `--tier-detect=` option now:** it would be a product surface for an experiment.

---

## Implementation steps

Tests first, seen failing where they test new behaviour. Each test command runs once, output to
`/tmp/ecorun/tier-build/step06x5/<name>.txt`. Read `design_docs/invariants.csv` (CGEN_072, 103,
106, 107, HEAP_100-106, JITC_001-003, SYS_013, SYS_014) before C2.

- **C0. Re-check against the as-built code.** Read 05's and 06's step reports and the landed
  `EcoHotSampler.{h,cpp}`, `EcoTiering.{h,cpp}`, `EcoUnitScheduler.{h,cpp}`, `EcoLazyEngine.{h,cpp}`,
  `EcoTierTesting.h`. Fill a table "Requires 1-12: met / done in C1" into "As built". Re-find every
  file:line of "Current state". Record the phase-start hashes (`t0-hash.sh`, `aot-hash.sh`).
- **C1. The seam** (only what C0 found missing). `HotSource`, the monitor holding one, the single
  construction site. Check: 05's and 06's tests and `jit-tier-tsan` pass unchanged; `hot.csv` and
  unit logs of a sampling run are byte-identical to before (timestamps aside); tier-0 hashes
  equal.
- **C2. Request and key.** Tests first: `EcoUnitDigestTest` `CountingRequestKey` (the line is
  present exactly when counting; two forms give two keys), `Tier0RequestLinesUnchanged` unchanged,
  `KeyFieldCounts`. Then `UnitCounting`, `kUnitCounterPrefix`, `UnitRequest::counting`,
  `LazyUnitNames::counting`, the key line and the field counts; `lowerUnitModule`'s two refusals.
- **C3. The backend pass.** Tests first (`test/jit/JitCountTest.cpp`, suite `JitCount`):
  `ObjectHasCounter`, `UncountedObjectUnchanged`, `GcReportUnchanged`, `RefusedRequests` (Tests).
  Then `addUnitCounters` (entries only) and `eco-native-lower-check --count-units`. Disassemble one
  counted and one uncounted body of the same function; record the increment's instructions and
  bytes. Check: uncounted hashes equal to C0's; counted set equal across two tool runs.
- **C4. `CounterPage` and `CountSource`.** Tests first: `CounterPage`, `CountSourcePoll`, and the
  `jit-tier-tsan` arm. Then `EcoUnitCounters.{h,cpp}`.
- **C5. Engine.** Tests first: `EngineCounts`, `NoCountersWhenSample`, `ForeignCounterRefused`,
  `HotObjectWithCounterRefused`. Then: the per-unit counting choice in `create`; the page and the
  absolute symbols in `start()` after the stub block; `request(unit)` sets the field; the
  external-name rule in `linkAndPublish` and the refusal in `publishHot`; the source chosen by
  `LazyEngineOptions::tierDetect`; the `events.csv` and `hot.csv` additions; the `objects.csv`
  row; the `--verbose` form.
- **C6. Hosts.** `EcoTierTesting.h` reads the two variables (and `COUNT_SCAN_MS`); test
  `JitTier/TestEnvSelect` gains the cases. `run-eco-run-tests.sh`'s unset block gains the new
  names. `benchmarks/eco-run-r14-selftest.py` gains a case with the appended first-line pairs.
- **C7. End-to-end tests and legs.** `TierUpByCount`, `RedirectWithCounters`, the count legs
  (Tests, Gates). Invariants (below).
- **C8. Measurement, entries.** The two synthetic programs and the scripts with their self-test;
  calibration; freeze `kTierHotCalls`; the sessions of Design 8; the decision record. Untiered
  check per ruling R-B9 (one self-compile at `-O2` and one at `-O0` with the rebuilt stock
  `eco-run`).
- **C9. Loops.** Tests first: `LoopCounter` (Tests). `addUnitCounters` for `EntriesAndLoops`,
  `--count-units=loops`, the `count-loops` legs once, the reduced rows, the record's extension.

---

## Tests

Product quality, although the detector is experiment-only. No test asserts a duration, a relative
speed or an RSS figure; a wait is always for a state, bounded by an amount of work.

| test | what |
|---|---|
| `EcoUnitDigestTest` `CountingRequestKey`, `KeyFieldCounts` | C2 |
| `JitCount/ObjectHasCounter` | a unit lowered with `Entries`: the object has the undefined symbol `__eco_count.<head>` and no other new symbol; `externalNames` holds it; `abiStable` is true. Linked into an engine and called k times, the word reads exactly k; a two-member unit's word reads the sum of both members' entries (a fixed fixture, exact numbers) |
| `JitCount/UncountedObjectUnchanged` | with `None` the object has no symbol starting with `__eco_count.`, its key lines hold no `counting=` line, and two lowerings give equal bytes. That uncounted objects equal those from before this phase is the gate's hash check, not a baked hash in a test |
| `JitCount/GcReportUnchanged` | counted and uncounted lowerings of the fixtures give equal `gcReport` (definitions, stamps, leaf declarations) |
| `JitCount/RefusedRequests` | hot prefix with a counting form; the data unit with one: an error naming CGEN_108, before translation |
| `JitCount/CounterPage` | words 8 bytes apart, zero at the start; after a `Packed` and a `FreshPages` link the page states of the counter pages are still read-write and never `code` (`CodeSlab::trackPages`); a slab too small gives the slab's exhausted message |
| `JitCount/CountSourcePoll` | `poll` called directly, no thread: threshold met and not met; one verdict per unit ever; verdicts in unit order; a unit without a counter is never read; the final poll's totals; threshold 1 |
| `jit-tier-tsan`, new arm | `CountSource`'s own state under `poll`, `stop` and the listener. The stand-in writer uses relaxed atomic stores; the arm is not race evidence for JIT code (TSan does not see it), Design 2's argument is |
| `JitCount/EngineCounts` | a program with tiering on, detector `Count`, threshold at the maximum: `hot.csv`'s `calls` for the fixture's units are the exact expected numbers; `tier_detect=count` is on `events.csv`'s first line; no handler is installed for signal 61 (`sigaction` query; the case runs in a child process, because an earlier sampling case leaves its handler installed for the life of a process) and no sample was taken |
| `JitCount/NoCountersWhenSample` | detector `Sample`: no `__eco_count.` symbol is defined, no `counters` row, and every object sha256 in `objects.csv` equals the tiering-off run's |
| `JitCount/ForeignCounterRefused`, `HotObjectWithCounterRefused` | a tier-0 object that names another unit's counter fails its link with no trace; `publishHot` refuses a lowered unit whose external names hold a counter |
| `JitCount/TierUpByCount` (spawned process, both linkers) | 03's probe fixture with detector `Count` and threshold 1,000: the mutator calls `f` in a loop until the probe has been called from the tier-1 body, then stops; it fails if 3 x 10^8 calls pass first. Checks `tierPublished >= 1` and that the verdict's count was at least the threshold |
| `JitCount/RedirectWithCounters` | 03's `RedirectWhileRunning` with counted tier-0 objects, `ECO_JIT_TIER_ROUNDS` rounds, both linkers; in the gates also under `ECO_GC_WALK_CHECK=1` and the tiny nursery |
| `JitCount/LoopCounter` (C9) | a unit whose one function loops m times per call: after k calls the word reads at least k + k x (m - 1) and `count-loops` reaches a threshold that `count` does not |
| `JitTier/TestEnvSelect` (06's, extended) | the three detector names, a bad name, `HOT_CALLS` bounds |
| `run_cache_test.py` case `count-keys-apart` (best effort, stores race exit) | a cold run under `count`, then a warm run under `sample`: the counted units miss, the data unit hits, output identical. The proof is `CountingRequestKey` |
| detect scripts' self-test | the metric computations on a synthetic log pair |

---

## Acceptance

1. All tests above pass; `jit-tier-tsan`, `jit-scheduler-tsan` clean; `check-run-cache-env` green.
2. With the detector at its default: tier-0 and AOT objects sha256-equal to the phase's start;
   every existing leg unchanged; unit logs of a sampling run unchanged.
3. Under `count`: the count legs (Gates) give outputs identical to the tiering-off legs; in the
   sync leg every tiered program ran tier-1 code (06's `tierTestCheck`).
4. The decision record is complete in the form of Design 9, with at least 3 repeats behind every
   primary figure, every run listed with its load, and the word derived by the rule.
5. `kTierHotCalls` is the calibrated value and was frozen before the first compiler row under
   `count` (the record gives both times).
6. Nothing in `docs/`, `--help` or a shipped host names the detector switch. No default changed.
7. This file's front matter and "As built" are updated; the index's Part 2 row says "built".

A performance figure fails no criterion (U3). A wrong output, a failing test, or an object set that
differs under the default detector does.

---

## Invariants and documentation

**New row** (six fields, no `;` inside a field), after CGEN_107:

```
CGEN_108;MLIR_Codegen;JitUnitCounters;tested;UNIT ENTRY COUNTERS, EXPERIMENT ONLY (plans/eco-run-tiering-06x5-counting-detector.md). A tier-0 request may carry a counting form (UnitRequest counting: None or Entries or EntriesAndLoops). It is None in every shipped host. A test host sets it through the plain engine field tierDetect and then only for units that may tier while tiering is on. A counted object adds after optimisation and renaming and after RS4GC a plain non-atomic load and add 1 and store of the i64 __eco_count.<head public name> at the entry of each body (and under EntriesAndLoops in each loop latch). It adds no call and no safepoint and defines no data. The symbol is an absolute symbol of the engine naming the unit's word in a counter page taken from the code slab before any unit is linked. The page is readable and writable for ever and holds no heap pointer and is never a root. A unit references only its own counter and linkAndPublish refuses any other. A tier-1 object never counts: hotUnitRequestFor leaves the form None and lowerUnitModule refuses it with the hot prefix or for the data unit and publishHot refuses an object that names a counter. The form is keyed in the request lines (a line only when it is not None) so counted and uncounted objects never share a cache entry and uncounted keys and objects are unchanged. Only the mutator writes a counter. The monitor thread reads it with a relaxed load. A count is a heuristic and no program behaviour depends on it. AOT output is unchanged byte for byte;EcoBackend.cpp|EcoUnitLowering.cpp|EcoObjectLowering.h|runtime/src/jit/EcoUnitCounters.cpp|runtime/src/jit/EcoUnitLoweringKey.cpp|runtime/src/jit/EcoLazyEngine.cpp|test/jit/JitCountTest.cpp
```

**Amended rows** (each keeps its field count; CGEN_106 has eight):

- CGEN_106: "a unit's object depends only on its unit module and the lowering options" gains "and
  its request's body prefix and counting form (JitUnitCounters)".
- SYS_014 (05's): after the sentence that arms the timer, "unless the engine's test-only detector
  field selects counting, when no handler is installed and no timer is armed (JitUnitCounters)".
- JITC_001 needs no change: "every field of UnitRequest guarded by a field count" covers the
  field.

**Not touched:** HEAP_102, HEAP_105, HEAP_106 (no lock, no publication rule and no scheduler rule
changes), SYS_013, `docs/eco-run.md`, `docs/options.md`, `--help`,
`design_docs/theory/backend/native-drivers.md` (the detector is not a product feature; this plan
and CGEN_108 are its record). `THEORY.md` is not touched.

### Removal (if counting is not kept)

One change, after the final decision: `EcoUnitCounters.{h,cpp}`; `UnitCounting`,
`kUnitCounterPrefix`, `UnitRequest::counting`, `LazyUnitNames::counting`, the key line and the
field counts back to 4 and 4; `addUnitCounters`; the two `lowerUnitModule` refusals; the engine's
counting choice, page, symbols, external-name rule and `publishHot` refusal; `TierDetect`,
`kTierHotCalls`, the four option fields and `tierCountScanNs`; the three test variables; the tool
option; `JitCountTest.cpp`, the TSan arm, the cache case; the unit-log additions; CGEN_108 set to
`retired` and the two amendments reverted. Kept: the `HotSource` seam (harmless), this plan and
`benchmarks/eco-run-tiering-detect/` as the record. The check of the removal: tier-0 and AOT
hashes equal to before it, every leg green.

---

## Gates

Once each, output to files, read from there. The build brief's held gates stay held (`full`,
`check`, bootstrap, Docker, Mac, Windows: "remaining, on the user's go").

- The new tests; `build/test/test --filter Jit`; `--filter Unit`; `run-eco-unit-digest-test`;
  `jit-tier-tsan`; `jit-scheduler-tsan`; `check-run-cache-env`; `run-eco-run-tests`;
  `run-eco-run-cache-test`; `run-eco-run-tests-tier` (06's sync leg, default detector).
- **Count legs**, on the test build, outputs compared with the tiering-off legs:
  1. *counted code under GC:* the JIT E2E suites (filtered as 06's forced legs) and
     `run-eco-run-tests-tier` with `ECO_RUN_TIER=on ECO_RUN_TIER_TEST_DETECT=count` and the
     threshold at the maximum, so every eligible unit runs counted tier-0 code for the whole
     program; once plain and once under `ECO_GC_WALK_CHECK=1` with the tiny nursery;
  2. *tier-ups by count:* the same with `ECO_RUN_TIER_TEST_HOT_CALLS=1` and
     `ECO_RUN_TIER_TEST_DRAIN=1` (06's check `tierPublished >= 1`);
  3. *sync under count:* `run-eco-run-tests-tier` with `ECO_RUN_TIER_HOT_MS=0
     ECO_RUN_TIER_TEST_SYNC=1 ECO_RUN_TIER_TEST_DETECT=count` (tier-1 code ran while counted
     tier-0 objects are linked beside it).
  C9 repeats leg 1 once with `count-loops`.
- Tier-0 and AOT hashes (default detector) equal to the phase's start; the counted hash set
  recorded.
- R-B6's two known defects do not fail a leg.

---

## Risks

| risk | shows as | what to do |
|---|---|---|
| 05 or 06 land without the seam | C0's table | C1 does the refactor; the sample path's tests must not change |
| the increment is costlier than expected at `-O0` (three instructions, a shared cache line, the scan) | `count-only` above `sample-only` | recorded (U3); the scan-period diagnostic splits increments from scan; the record names the count-down form and per-unit padding as follow-ups, not built |
| entry counts miss long calls | W6a, W6c, weighted recall on W1 | expected; `count-loops` (C9) measures the remedy |
| the oracle lists no longer match the plan (unit planner changed since 00) | `plan_hash` differs | the metric is `not evaluated (plan hash)`; the reference rule is used and labelled; walls are unaffected |
| outside W1 and W2 the reference is the sampler's own measure | precision and recall of `sample` near 1 by construction | stated in the record; only counting's scores are read there |
| single-run outliers of 3-9 % (seen in steps 02, 03) | a spread above 3 % | the 3-to-5-pass rule; medians; nothing dropped |
| which units tier differs between detectors and exposes a latent tiering bug | a wrong output in a count leg | a correctness blocker for this phase; fix with a failing test first |
| a second thread runs program code | lost increments | undercount only; UNVERIFIED, noted |
| a counted object reused where it must not be | a link error naming a counter | the key line; the engine's external-name rule turns it into a miss |
| the phase's rows are taken with provisional sampler constants | 09 later changes the period | 09 re-takes the detector rows on the frozen binary (below) |
| the experiment's code stays in the tree unowned | drift | the removal list; step 10's record must say keep or remove |

---

## Contract changes

For the index, applied with this plan on 2026-12-19: the Part 2 row; D1's note; user ruling U4;
CGEN_108 reserved in 3.7; the hand-off row; step 07 lands after this phase. The names of
"Provides" are this plan's until the phase lands; the index's Part 3 takes them then (3.1 names,
3.5 unit-log pairs, 3.8 test variables), in the same change as "As built".

**What later steps do differently because this phase exists:**

- **07 (cache):** re-reads `EcoUnitLoweringKey.cpp` and `LazyEngine::request` as this phase left
  them. A `HotUnit` request never counts, and the engine key is unchanged, so tier-1 entries are
  shared between detector settings while counted tier-0 entries are not; 07's JITC_001 text names
  the `counting` line; one engine test warms under one detector and runs under the other.
- **08 (tooling):** nothing. The counter page is not an object for the perf map, jitdump or gdb,
  and no frame is ever in it.
- **09 (tuning):** does not tune `kTierHotCalls` and reads none of this phase's rows for its own
  choices. After its freeze it takes **detector rows**: EV1-EV3, TD1-H and json-long under
  `count` on the test host built from the frozen tree, interleaved with its tiered rows, into its
  decision record. If counting was already removed, it says so instead.
- **10 (switch-on):** ships sampling. Its final decision record gains a section "Detector" with
  this phase's record, 09's detector rows, and the keep-or-remove state of the counting code. If
  the user has ruled for counting, a new plan precedes step 10.

---

## Open questions

None blocks the phase. For the user, after the record exists:

1. Which detector ships, and whether the other stays in the tree (Design 9's two lists).
2. If the flag "entry counts miss long calls" is yes and `count-loops` closes it: whether a
   counting detector would mean `count-loops`.

Decided here, open to the coordinator: the switch is `ECO_RUN_TIER_TEST_DETECT` (test hosts only)
and not the bare `ECO_RUN_TIER_DETECT` of the request's example (Design 7); the counting form is a
`UnitRequest` field and not the `ObjectLoweringOptions` field of the index's D1 sketch (Design 4).

---

## UNVERIFIED

- Everything about 05's and 06's code (not built): the monitor's shape, `hot.csv`'s writer,
  `tierEligible`'s availability in `create`, `EcoTierTesting.h`, `eco-run-tiertest`.
- The instruction form and size of the increment at `-O0` (C3 measures).
- That no pass between the insertion and emission uses a body's memory-effect attributes.
- That only one thread ever runs program code.
- That `proto-run.py` and the `spec-predict` scripts can drive `eco-run-tiertest` with extra
  environment for every workload here (C8 checks; else `detect-run.py` drives the rows itself).
- That the pinned compiler inputs still give 00's plan hashes on the tree as 06 leaves it.
- The duration of a jit-core peak pass, and so the length of the sessions.
- That the synthetic programs' functions end up in units of their own (C8 checks in the unit log).
- That the oracle's `t0_s` of the `-a` lists (D13 (a), cap 2,048, theta 10 ms) is the right weight
  if 09 later changes theta: the record states the theta it was scored at.

---

## Decision record

Written by C8 and C9 on 2026-12-19. Machine `devbox-i5-12600h`, 12 CPUs. Every run started with
the 1-minute load below 1.5; every run, with its load, is in
`benchmarks/eco-run-tiering-detect/runs.csv` (360 runs; all outputs checked; none failed, none
dropped), and every table in `benchmarks/eco-run-tiering-detect/results.md`. Binaries:
`eco-run-tiertest` sha256 c0716835d4f10657..., stock `eco-run` 289a220911dbd888...; inputs:
`compiler.mlir` 78a2e6c2c2b738fe..., `compiler-dev.mlir` 2f13471e4fd5bfac..., `bench-opt.mlir`
88aecd0ab76abc62.... Both self-compile plan hashes equal step 00's, so 00's hot lists are the
oracle on W1 and W2. The sampler's constants are 06's (theta 10 ms, period 1 ms).

**Calibration.** 34 detector-only runs on the development set (the 15 tuning-half jit-core
workloads, json-long, Hello), on the build before the freeze with explicit thresholds. Sum of
`S_w` = 78 units; sum of `C_w(N)` falls from 3,311 (N = 50) to 113 at N = 102,400, the top of the
grid, where the difference (35) is smallest. **`N_cal` = 102,400, a grid-edge value**: the grid does
not reach equal picks, counting still picks 45 % more units than the sampler there.
`kTierHotCalls = 102400` was frozen at 05:35:44 UTC; the first compiler row under `count` started
at 06:12 UTC. `N_eq` (W1, in-sample) is the same grid edge (count-only picks 2,203 against the 816
units the sampler queued), so `count-eq` repeats `count`'s setting; it read 106.72 s. W6c =
`list-fold` (all of its sampled CPU is in units below `N_cal`), W6d = `kernel-callbacks` (8 units
above `N_cal` with under 10 ms of CPU).

**Primary table** (medians; 3 passes on W1, 5 on W3, W4, W5 because a spread was above 3 %).

| workload | figure | off-O0 | off-O2 | sample | count | d | n | reading |
|---|---|---|---|---|---|---|---|---|
| W1 optimized self-compile | s wall | 149.48 | 141.25 | 108.18 | 106.22 | -1.8 % | 1.9 % | no different |
| W3 Hello build | s wall | 30.32 | 65.00 | 30.52 | 31.07 | +1.8 % | 4.3 % | no different |
| W4 jit-core, held-out half | ms geomean | 169.66 | 77.99 | 80.97 | 94.51 | +16.7 % | 11.3 % | **worse** |
| W5 json-long | ms median | 68 | 60 | 62.5 | 64 | +2.4 % | 26.6 % | no different |

**The word, by the rule: counting (entries) is WORSE** (worse on W4, better on none of W1, W3, W4,
W5). W4's tuning half and whole list say the same (120.9 against 106.6 ms, 109.2 against 94.5 ms).
Eleven of the 26 workloads are 17 % to 89 % slower under `count` than under `sample`
(`cb-list-filter-pap` 136 against 72 ms, `list-map` 102 against 55, `base64` 187 against 121), one
is faster (`array-map-captured` 34 against 47), the rest are within 6 %.

**Secondary table.**

| item | result |
|---|---|
| W2 dev self-compile | sample 133.86 s, count 132.89 s, d -0.7 %, n 2.3 %: no different (off-O0 177.99, off-O2 169.73) |
| W6a LongCalls | off-O0 8.57 s, sample 5.60 s, **count 8.62 s (never tiers: 0 picks at every grid value)**, count-loops 5.55 s |
| W6b ShortCalls | off-O0 3.70 s, sample 3.71, count 4.20 (+13.2 %, n 11.9 %: worse), count-loops 4.87; the cost is the counted tier-0 code itself (count-only 4.19, count-loops-only 4.76). At `N_cal` counting picks 1 unit, as the sampler; at any N up to 1,600 it would pick all 602 |
| W6c list-fold | off-O0 68 ms, sample 62 (runs 39 to 66, spread 43 %), count 66 (0 picks), count-loops 44 (41 to 66); no pair differs outside n |
| W6d kernel-callbacks | off-O0 156 ms, sample 97, **count 150 (+54.6 %, n 28.9 %: worse)**, count-loops 89 |
| 4 CPUs | W1: off-O0 157.80 s, sample 118.10, count 116.78 (-1.1 %, n 1.7 %: no different). W3: 37.99, 38.23, 38.35 (no different) |
| detector-only overhead against off-O0 | sample-only: W1 +0.0 %, W2 +0.2 %, W3 -0.4 %, W4 +0.9 %, W5 -1.5 % (all inside n). count-only: W1 +0.6 %, W3 +1.2 %, W5 -2.9 % (inside n); **W2 +1.4 % (n 1.1 %), W4 +2.4 % (n 2.1 %), W6b +13.2 %: worse**. count-loops-only: W4 +4.5 %, W6b +28.6 %, W6d +11.5 %: worse |
| user + sys CPU, W1 | sample 246.5 s, count 257.9 s (+4.6 %), count-loops 263.7 s; tier lowering 15.5 s for 817 units against 25.2 s for 2,095 and 32.7 s for 2,390 |
| peak RSS | W1 10,322 MiB sample, 10,382 count; W3 3,407 and 3,437; W4 geomean 705.5 and 709.8 MiB |
| detection lag, W1 (first call to verdict) | sample p50 6.65 s, p90 34.3 s; count p50 3.67 s, p90 22.2 s; count-loops 2.86 s, 20.3 s. First tier-1 publication after main: 4.32 s sample, 4.23 s count (the facts build, 1.5 s, and the first units' own lag bound both) |
| detection lag, W5 | sample p50 1.84 s, last publish 9.0 s; count p50 0.16 s, last publish 0.54 s |
| wrong picks and misses, W1 (oracle: 00's 781 units) | sample: 845 picks, precision 0.754, recall 0.816, weighted recall 0.971, wasted tier work 0.203. count: 2,094 picks, 0.352, 0.944, 0.990, 0.459. count-loops: 2,388 picks, 0.322, 0.986, 0.998, 0.556 |
| the same, W2 (864 units) | sample 959 picks, 0.731, 0.811, 0.970, 0.160; count 2,922 picks, 0.274, 0.928, 0.986, 0.472 |
| the same, W4 (reference: the sampler's own 121 units) | count 140 picks, precision 0.579, recall 0.669, **weighted recall 0.893**; count-loops 193 picks, 0.627, 1.000, 1.000 |
| W3 | no unit reaches 10 ms of sampled CPU in the median sample-only run, so there is no reference set; sample tiers 5 units, count 26 |
| code size | the increment is 3 instructions, 18 bytes (`mov disp(%rip),%rax; add $1,%rax; mov %rax,disp(%rip)`). Bench at -O0: text 8,853,970 bytes uncounted, 8,995,799 counted (+1.6 %), 9,056,735 with loops (+2.3 %); object bytes 22.95, 23.98, 24.20 MB. Counter page: 8 bytes per unit, 602,112 bytes on W1 |
| the sweep (single runs, not decision-grade) | W1 count at N = 100, 1,000, 10,000, 100,000: 112.2, 109.2, 106.1, 106.8 s with 13,518, 10,005, 5,410, 2,111 units tiered and 110, 88, 55, 25 s of tier lowering; sample at theta 1, 10, 100 ms: 104.9, 107.8, 119.7 s with 2,126, 828, 142 units |
| entry counts miss long calls | **yes** (W6a: count is worse than sample by 53.9 % and count-loops is not) |
| count-loops against sample | W1 -2.9 % (n 2.6 %: better), W4 -5.7 % (n 11.3 %: no different), W5 +1.6 % (no different), W6a -0.9 %, W6c, W6d no different, **W6b +31.3 % (worse)**. By the same rule over W1, W3 (not measured under count-loops), W4, W5 it would read better on W1 and worse on none; W3 was outside C9's reduced rows, so no word is given for it |

**Qualitative table.**

| | sample | count |
|---|---|---|
| signal on the mutator | yes (signal 61, a CPU-time timer) | none; no handler, no timer |
| blocking calls, tracers, seccomp | needs SA_RESTART-safe mutator calls (SYS_013), off under a tracer, needs `timer_create` | none of these matter to detection (the tracer rule was kept in the experiment) |
| tier-0 objects equal untiered ones | yes (13,934 hashes equal) | no: every eligible unit's object differs, +1.6 % text |
| cache key sets | one | counted objects have their own keys (`counting=` line) |
| picks of a deterministic program repeat (W5, 3 runs each) | no: 9, 8, 7 picks, 7 in common | yes: the same 9 units every run |
| long calls | seen within a few ms of CPU | invisible to entries (W6a: 0 picks at any threshold); loops close it |
| what it measures | CPU time in a unit's own code | how often a unit is entered (plus loop iterations under count-loops), whatever each entry costs |

**For the ruling.** If counting is not kept: "Removal". If it is to ship or become the default: a
new plan before step 10, with the list of Design 9. The default did not move.

**UNVERIFIED after the phase:** that only one thread ever runs program code (the experiment
assumes it); the cache case `count-keys-apart` was not written (the key test `CountingRequestKey`
is the proof); the comparison was taken with 06's provisional sampler constants (09 re-takes
it); W4's and W5's noise bands are wide (n 11 % and 27 %), so only large differences read there;
the calibration grid's edge was reached, so "equal picks" was never achieved.

### Addendum 2026-12-19: the either detector measured (`both`, `both-loops`)

Taken after the record above with the same protocol; 166 runs, every output checked, none
failed, none dropped; rows in `benchmarks/eco-run-tiering-detect/runs.csv` (label prefix
`6x5b-`), tables in `results.md` ("Follow-up"). All five arms were re-taken together, so each
table is one session on one binary. The branch was rebased onto master during the session: W1
and the sweep are on the binary from before the rebase (`eco-run-tiertest` 00683a90e1dd685a...),
W2, W3, W4, W6a, W6b on the rebuilt one (141e822319da10b5...). Check rows on the rebuilt
binaries: stock `eco-run` `-O2` 141.72 s and `-O0` 149.42 s, `sample` 107.25 s, `both-loops`
105.52 s, all within 0.8 % of W1's medians: the rebase did not move the baseline.

A user ruling relayed by the coordinator (2026-12-19: `count-loops` is the detector going
forward, sampling is re-explored at the end of the series, testing is trimmed) cut the session
short: **W4 has one whole pass and part of a second and is not read by the rule**; no extension
passes were taken after it.

Medians; `d` against `sample`; reading by the rule's `n = max(1 %, 2 x the larger spread)`.

| workload (passes) | off-O0 | off-O2 | sample | count | count-loops | both | both-loops |
|---|---|---|---|---|---|---|---|
| W1 optimized self-compile, s (5) | 149.17 | 141.98 | 108.05 | 106.21 (-1.7 %, no different) | 105.62 (-2.2 %, n 6.7 %, no different) | 107.05 (-0.9 %, no different) | **105.47 (-2.4 %, n 2.1 %, better)** |
| W2 dev self-compile, s (3) | 176.95 | 168.20 | 132.96 | 131.88 (-0.8 %, no different) | **131.15 (-1.4 %, n 1.0 %, better)** | 131.99 (-0.7 %, no different) | 131.68 (-1.0 %, no different) |
| W3 Hello build, s (5) | 30.22 | - | 30.44 | 30.61 (no different) | 30.72 (no different) | 30.51 (no different) | 30.84 (no different) |
| W4 jit-core held-out, ms (1 to 2, not read) | 169.11 | - | 78.79 | 94.02 | 77.02 | 77.31 | 76.88 |
| W6a LongCalls, s (3) | 8.55 | - | 5.60 | **8.64 (worse)** | 5.55 | 5.62 | 5.61 |
| W6b ShortCalls, s (5) | 3.68 | - | 3.72 | **4.17 (worse)** | **4.78 (worse)** | **4.20 (worse)** | **4.81 (worse)** |

By the rule over the optimized-mode workloads read here (W1, W3; W4 not read, W5 not retaken):
`count`, `count-loops` and `both` are **no different** from sampling, `both-loops` is **better**
(on W1 only, by 2.4 % against a band of 2.1 %). On W1 `count-loops` has the same median
advantage but one slow run of five (108.56 s) widens its band to 6.7 %.

| W1 (5 passes) | user+sys s | units tiered | tier lowering s | precision | recall by unit | recall by hot time | wasted tier work |
|---|---|---|---|---|---|---|---|
| sample | 247.0 | 818 | 15.3 | 0.76 | 0.82 | 0.971 | 0.18 |
| count | 256.5 | 2,094 | 25.0 | 0.35 | 0.94 | 0.990 | 0.46 |
| count-loops | 263.9 | 2,389 | 32.5 | 0.32 | 0.99 | 0.998 | 0.56 |
| both | 258.9 | 2,153 (219 by sample, 1,963 by count) | 27.2 | 0.35 | 0.98 | 0.997 | 0.47 |
| both-loops | 265.8 | 2,417 (111 by sample, 2,332 by count) | 33.4 | 0.32 | 0.99 | 0.999 | 0.56 |

W2 reads the same way (precision 0.75, 0.28, 0.27, 0.28, 0.26; recall by hot time 0.970, 0.986,
0.997, 0.995, 0.998; tiered 921, 2,919, 3,216, 3,003, 3,245). Peak RSS is the same in every arm
(10.2 to 10.4 GiB on W1 and W2). First tier-1 publication on W1 is 4.2 to 4.3 s after main in
every arm.

**Detector-only overhead** (nothing tiers) against `off-O0`: W1 `both-only` +1.5 %,
`both-loops-only` +2.4 %, both inside the band (the second arm has one run of 215.91 s among
five, kept). W4, not decision-grade: `both-only` +2.5 % (2 runs), `both-loops-only` +5.0 %
(1 run); 6.5 had count-only +2.4 % and count-loops-only +4.5 % there.

**Sweep on W1** (single runs, not decision-grade).

| setting | s wall | units tiered | tier lowering s | user+sys s |
|---|---|---|---|---|
| sample, theta 10 ms (median of 5, for reference) | 108.05 | 818 | 15.3 | 247.0 |
| sample, theta 3 ms | 106.00 | 2,147 | 34.1 | 265.0 |
| sample, theta 1 ms | 106.12 | 2,189 | 35.4 | 266.6 |
| both-loops, theta 10 ms, N 102,400 | 106.48 | 2,413 | 33.9 | 268.5 |
| both-loops, theta 3 ms | 106.03 | 3,022 (1,375 by sample) | 42.3 | 275.5 |
| both-loops, theta 1 ms (extra) | 105.55 | 3,062 (1,451 by sample) | 43.6 | 277.1 |

What the sweep says: **most of counting's lead over the sampler on the self-compile is its
lower effective threshold, not the method.** The sampler at theta 1 ms or 3 ms tiers about as
many units as counting does (2,150 to 2,190 against 2,094 and 2,389) and lands at 106.0 to
106.1 s, where `count` (106.2) and `count-loops` (105.6) are. Theta 1 ms and 3 ms are the same
setting in practice: a signal arrives once per 4 ms tick and stands for about 4 ms, so any
theta at or below 4 ms means "one sample". Past about 2,100 units more tiering buys nothing
measurable here: 3,000 units read 105.6 to 106.0 s for 8 to 10 s more lowering CPU. What the
method itself changes is elsewhere: which units are picked (the same ones every run under
counting), how soon (median verdict lag 2.8 to 3.7 s against 6.9 s), the cost of counted
tier-0 code (ShortCalls +12 % and +29 %), and that entry counts alone never see a long call.

**What `both` buys and costs.** Over sampling alone: counting's earlier and wider picks, which
is 0.9 % (`both`, inside the band) to 2.4 % (`both-loops`) on the optimized self-compile, for
10 to 19 s more CPU and the counted code's cost on small-call code. Over `count` alone: the
sampler catches the long calls entry counts cannot see (LongCalls 5.62 s against 8.64 s; on
jit-core's one pass `both` reads as `count-loops` does, not as `count`), and about 100 hot-list
units per self-compile get their verdict from the sampler first. Over `count-loops` alone:
nothing measurable (W1 105.47 against 105.62 s, W2 131.68 against 131.15 s; the sampler gives
111 of 2,417 verdicts), while the signal, the timer and the sampler's exposure come back. `both`
also keeps tiering alive on counts when the sampler cannot start. The ship decision is not made
here.

**UNVERIFIED in this addendum:** W4 under the rule (cut); the 215.91 s run's cause; the storm
leg's form of the script case `tier-detect-both` (written, not run: `run-signal-storm` was not
in this follow-up's gates).

## As built

Built 2026-12-19, C0 to C9. Report: `/tmp/ecorun/tier-build/reports/step06x5.md` (scratch).

**C0, Requires 1-12.** All twelve were met by 05 and 06 as landed (the `HotSource` seam, the
monitor class, the one construction site in `LazyEngine::create`, `describe` and `formatHotCsv`,
the totals, `requestTierUp` from the over-listener, `LazyEngine::request`, `hotUnitRequestFor`,
eligibility in `create`, the `hot.csv` and `tier` rows, `applyTierTestEnvironment`, the one-hour
theta). C1 added one thing: `HotLog::tailColumns` and `HotLog::Row::tail`, columns after `over_s`
(counting's `calls`); a sampling run's `hot.csv` is unchanged. Phase-start hashes: 13,934 tier-0
files and 10 AOT hashes equal to step 04's; equal again on the final build.

**What is in the tree.** As designed: `UnitCounting`, `kUnitCounterPrefix`,
`UnitRequest::counting`, `LazyUnitNames::counting`, the key line and field counts 5 and 5, the two
`lowerUnitModule` refusals, `addUnitCounters` (entries and loop latches), `eco-native-lower-check
--count-units[=loops]`, `EcoUnitCounters.{h,cpp}`, the engine's counting choice, page, symbols,
external-name rule and `publishHot` refusal, `TierDetect`, `kTierHotCalls = 102400` (calibrated),
`kTierHotCallsMax`, the option fields, the three test variables, the unit-log additions, CGEN_108
and the two amendments, `test/jit/JitCountTest.cpp` (13 cases), `JitCount/RedirectWithCounters`
(two linkers, in the `JitTierRun` suite), `CountingRequestKey`, the `TestEnvSelect` cases, the
TSan arm `count`, `benchmarks/eco-run-tiering-detect/`.

**Deviations.**

- Tests were not all written first and seen failing: most were written with the code. The
  exception is the drain change below, whose failure was seen in a gate first.
- **A drain takes a final count** (coordinator ruling, 2026-12-19). Under a counting detector
  `finishForExit` stops the monitor before the drain waits, so the monitor's last round gives a
  verdict to every unit at or above the threshold when the program ended, and those units are
  queued and drained. Without it leg 2 failed 51 of 117 `elm-core/` programs and 14 script cases
  with "tier test: no unit tiered up": programs that end before the first 10 ms scan. A 1 ms scan
  (diagnostic only) still failed 28. Test `JitCount/DrainTakesFinalCount` (scan period one minute,
  thresholds 1 and the maximum). The leg keeps the plan's design, the forced threshold
  `ECO_RUN_TIER_TEST_HOT_CALLS=1`; the "no unit tiered up" check is unchanged. The sampler's order
  (stop after the drain) and 06's forced legs are unchanged.
- The count legs of `run-eco-run-tests.sh` are selected by `ECO_RUN_TESTS_TIER_DETECT` and
  `ECO_RUN_TESTS_TIER_HOT_CALLS`; leg 1 is the sampling leg's form on `eco-run-tiertest`; the case
  that asserts a shipped host ignores the test variables expects the test host's refusal there.
- `check-run-cache-env.py` lists `EcoUnitCounters.cpp` with one site: the member `CounterPage::read`
  matches its pattern and reads no file.
- Under a counting detector the load does not ask the sample-timer probe; the signal reservation
  and the tracer rule stay.
- `count-loops` rows are 3 passes each (no extension passes), on W1, W4, W5, W6a-d.
- The cache case `count-keys-apart` was not written.
- W3 has no reference set (see the record), and W4's accuracy uses one process per workload.

**Known, left alone.** `eco-system/` FlateNativeTest, HashTypedTest and HashedViewTest fail under
`ECO_HEAP_CONFIG=test/support/heap-tiny-nursery.json` with `ECO_GC_WALK_CHECK=1` with tiering off,
under the sampler and under counting alike (298 passed, 3 failed each): a defect of that heap
configuration, beside R-B6's tenure-grant abort, not of this phase.

**Owed on the user's go.** The ruling on the record; the held gates named in the front matter.

### Addendum 2026-12-19: the either detector (`both`, `both-loops`)

Built after the record above, on the user's ruling that no detector is chosen before step 10 and
that sampling, counting and both together are carried forward (RULINGS R-B15). Report:
`/tmp/ecorun/tier-build/reports/step06x5b.md` (scratch).

**What was added.**

- `TierDetect::{Both, BothLoops}` (`EcoTiering.{h,cpp}`; names `both`, `both-loops`;
  `tierDetectCounts`, `tierDetectCountsLoops`, `tierDetectSamples`). The test hosts' switch
  `ECO_RUN_TIER_TEST_DETECT` takes the two new names (`EcoTierTesting.h`). Nothing else reads them.
- `eco::jit::EitherSource` (`EcoUnitCounters.{h,cpp}`): one `HotSource` that owns the sampler and
  the `CountSource`. The `HotMonitor`, its one over-listener call and `requestTierUp` are
  unchanged; `requestTierUp` already ignores a unit that is not Cold, and the source itself
  reports a unit only the first time either part names it and records which part did
  (`by(unit)`, `verdictsBy`).
  - `start`: the count source first (it needs nothing from the system), then the sampler. A
    sampler that cannot start (no timer, another handler on signal 61) leaves the run tiering on
    counts alone: `start` still returns true, `sampling()` is false, `sampleOff()` has the
    sampler's words, and `--verbose` prints `tier: sampling off (<reason>), counting alone`.
    The reverse cannot happen. The load does not ask the sample-timer probe under any counting
    detector (as under `count`); the signal reservation and the tracer rule stay.
  - `stop`: the sampler first (its timer is deleted), then the count source. With a drain
    `finishForExit` stops the source before the drain waits, as under `count` (the rule keys on
    "the run counts"), so the final count poll comes before the drain and the sample timer is
    gone before the scheduler closes. Without a drain the order is the sampler's.
  - `poll`: the sampler, then the counters.
- Engine (`EcoLazyEngine.{h,cpp}`): the one construction site builds the sampler when the
  detector samples, the count source when it counts, and the either source over the two when
  both; counted units, the counter page and the request field are exactly `count`'s (`both`) and
  `count-loops`'s (`both-loops`), so the counted tier-0 objects and their cache keys are the
  same as under counting alone. `eitherSource()`, `tierSamplingOffDetail()`.
- Unit log: `events.csv`'s first line ends `tier_detect=both tier_hot_calls=<n>` (or
  `both-loops`). `hot.csv` in the two new modes only: the sampler's pairs with their real
  values, then `detect=both hot_calls= counted= scans=`, then `sampling=on|off by_sample=<n>
  by_count=<n>`; header `unit,samples,cpu_s,state,over_s,calls,by`; `by` is `sample`, `count`
  or empty for a unit without a verdict. The files of `sample` and of `count` / `count-loops`
  runs are byte for byte what they were.
- `--verbose` (`EcoRunDriver.cpp`): `tier: on (to -O2, <k> threads, both, hot <theta> ms or <n>
  calls)` and at exit `tier: both: <n> units over (<a> by <theta> ms sampled, <b> by <n>
  calls), <s> samples, <t> s sampled CPU, <d> dropped`.
- Tests: `JitCount/EitherSourcePoll` (either part gives a verdict once; the exact `hot.csv`
  text), `EitherSampleCannotStart`, `EngineBoth` (both forms), `BothSamplerCannotStart`
  (another handler on signal 61: the run tiers by count), `BothDrainTakesFinalCount`,
  `TierUpByEither` (by count with theta out of reach, by sample with the count out of reach,
  and `both-loops`); the two names in `JitTier/TestEnvSelect`; `jit-tier-tsan` arm `either`
  (the two parts race to give a unit its verdict while a third thread reads the source's
  state); script case `tier-detect-both` in `run-eco-run-tests.sh`, and the detector legs run
  under `ECO_RUN_TESTS_TIER_DETECT=both|both-loops`.
- Invariants: SYS_014 and CGEN_108 amended (the either detector; the drain order under a
  counting detector, which CGEN_108 did not state).
- Harness: `detect-run.py` rows `both`, `both-loops`, `both-only`, `both-loops-only`;
  `detect-analyse.py arms` (one table per workload over every arm, each read against `sample`
  by the same `d` and `n`) and `csv`.

**Not changed.** With the switch unset or at `sample`, `count`, `count-loops`: behaviour, unit
logs, and the 13,934 tier-0 and 10 AOT object hashes (equal to step 04's, before and after the
rebase onto master of 2026-12-19). No default, no documented option.

**Removal.** If the either mode is not kept: `EitherSource`, the two enumerators and their three
helpers, the engine's third branch and two accessors, the two `--verbose` forms, the six
`JitCount` cases, the TSan arm, the script case, the invariants' either sentences. If counting
goes, this goes with it.

### Addendum 2026-12-19: user ruling U6 applied (`count-loops` is what `--tier=on` does)

Done with step 07 (`plans/eco-run-tiering-07-cache.md`, part A of its build). The ruling is U6 of
`plans/eco-run-tiering.md`: counting with loops is the detector going forward, and sampling is
looked at again only in step 10's decision round. `--tier` itself stays opt-in (default off).

What changed:

- **Default.** `kDefaultTierDetect = TierDetect::CountLoops` (`EcoTiering.h`) is the default of
  `LoadOptions::tierDetect` and `LazyEngineOptions::tierDetect`, so `--tier=on`, `ECO_RUN_TIER=on`
  and `ECO_RUNNER_FLAGS=--tier=on` count in every host: `eco-run`, `eco-run-tiertest`, the JIT
  E2E runner. With tiering on, tier-0 code of the units that may tier carries entry and loop-latch
  counters; no sample handler is installed and no timer is armed.
- **Still test-host only.** `sample`, `count`, `both`, `both-loops` through
  `ECO_RUN_TIER_TEST_DETECT`. No product option names a detector (step 10 decides).
- **Policy.** `tierProbesFor(detect, probes)` (`EcoTiering.cpp`) is the one place that says which
  probes a detector asks. A detector that counts alone asks none of the sampler's three (signal
  reservation, sample timer, tracer), so `tier: off (timer)` and `tier: off (debugger)` no longer
  arise under the default; a run tiers under a debugger and under the signal storm hook. `both` /
  `both-loops` ask for the signal and the tracer, not the timer (as before). Signal 61 stays
  reserved by `eco-run` before `main` (SYS_013 unchanged).
- **`--verbose`.** The load line is `tier: on (to -O2, <k> threads, count-loops, hot 102400
  calls)`, with `, forced` after `calls` under `ECO_RUN_TIER_HOT_MS=0` (new); the exit line is
  `tier: count-loops: <n> units over 102400 calls`. The sampler's lines are unchanged and appear
  only under the switch.
- **`ECO_RUN_TIER_HOT_MS`.** Under the default only `0` (forced mode) has an effect; other valid
  values are accepted and ignored by counting. The help text and `docs/options.md` say so.
- **Unit log.** A default tiered run's `events.csv` head ends `tier_detect=count-loops
  tier_hot_calls=102400` and its `hot.csv` is the counting form (`... detect=count-loops
  hot_calls= counted= scans=`, column `calls`), as 6.5 built them.
- **Objects.** With tiering off: unchanged (hashes equal to step 04's). With tiering on: tier-0
  objects are the counted ones, under their own key line (`counting=entries+loops`).
- **Tests.** `JitTiering/*` (the sampler's suite) and `JitTier/LogRows` name `Sample`
  explicitly; `JitTiering/Policy` gained the `tierProbesFor` cases; `run-eco-run-tests.sh`
  expects counting in its tiering cases (`tier-verbose-on`, `tier-report`,
  `tier-unit-log-counting`), also under the storm, and keeps one sampler case behind the switch
  (`tier-detect-sample`, with its storm branch); the CMake leg `run-eco-run-tests-sampling` is now
  `run-eco-run-tests-tiered`.
- **Invariants and docs.** CGEN_108 (no longer "experiment only") and SYS_014 (the sampler is a
  test-host detector) reworded; `docs/eco-run.md` ("Hot detection" under "Tiering", the debugger
  note, the cache section), `docs/options.md`, `docs/build-targets.md`.

The "Removal" lists above now describe removing the *default*, not an experiment: if sampling is
chosen at step 10, set `kDefaultTierDetect` back to `Sample` and revert the texts named here.
