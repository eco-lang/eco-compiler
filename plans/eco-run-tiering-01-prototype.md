---
status: done
updated: 2026-12-18
---

# `eco run` tiering 01: prototype of hot re-lowering on the self-build (throw-away patch)

Step 01 of the series indexed in `plans/eco-run-tiering.md` (the index). It is plan 14's Appendix
A.13 item 2. Kind: **prototype**. The code is hard-coded and throw-away. It is kept as a patch
under `benchmarks/eco-run-tiering-proto/`, never landed, and the tree is restored (D11 (a)). Where
this plan and the index disagree, the index wins. "Index issues" at the end lists the
differences.

"Verified" means read in the code on 2026-12-18. Facts that were not checked are marked
**UNVERIFIED**. The prototype is built from the tree as it is when 01 starts. Step 0 re-checks
every line cited here.

---

## Goal

Build tier-1 objects of real units and redirect their slots while the compiler builds itself, in
dev and optimized mode, with threads, slab and mutator all real. Then measure the real effects
against the bars step 00 proposed (D12; the series proceeds with them, the user may change them). Units come from a fixed hot list out
of 00's profile.

The prototype answers:

| question | answered by |
|---|---|
| **correctness:** mixed tier-0/tier-1 execution under `ECO_GC_WALK_CHECK=1` and the tiny nursery, with tier-0 frames live while their slots are redirected | arm P1 |
| **D3**, which threads run tier jobs: (a) idle threads S+1..T-1, (b') speculative threads after the quiet stop, (b) speculative threads ahead of new speculative work; and **k** | arms P2 (k = 2 and k = T-1-S), P3, P4 |
| **D2**, how a tier object is linked while the mutator runs: (a) fresh pages always, (a') packed at demand pauses, fresh pages only after N ms without one | P5 (the fresh-page placement of the thread arms) against P6 |
| **layout cost:** hot code all on fresh pages against all packed, in steady state on Bench | arm P7 |
| **sampler cost** alone (timer, handler, ring, no consumer) and any breakage under it (not `EINTR` evidence: a CPU-time timer never fires while the mutator blocks, Design 8) | arm P8 |
| **small machine:** the best arm under `taskset -c 0-3` | 4-CPU rows |
| **D13**, if 00 left it open: the best arm with base-level facts | arm Pb |

It ends with **GO or NO-GO per use** (A-opt, A-dev), recorded and carried to the series' final
decision record (index Part 5, "Final decision"). **No verdict stops the series** (user ruling U3):
step 02 follows whatever 01 finds; only a correctness blocker the design cannot avoid (Step 5
item 3) stops it until fixed.

### Non-goals

- Landing anything. No invariant row changes, no documentation changes, no CMake target, and no
  test is left in the tree.
- Real hot detection: the sampler of step 05 and its monitor. P8 measures only the sampler's
  cost. Hot units come from 00's list at 00's predicted hot times.
- The cache (07), tooling names (08), the `EINTR` audit and fixes (04), the D6 cache variant, the
  exit tests (06: the in-flight hold and the atexit checker), macOS and Windows.
- RuntimeDyld performance. The prototype implements fresh pages for both linkers, but only one P1
  correctness row runs on RuntimeDyld.
- Tuning constants. Theta, period, k and the ops cap stay 00's proposals, and step 09 freezes them
  on the development set.

---

## Depends on / provides

### Depends on

- **Step 00 done** (its verdicts, whatever they are, U3) and its proposed bars (D12). From 00's
  decision record and `/home/dev/ecorun-keep/tier00/` (sha256 in its
  `SHA256SUMS`):
  - `hotlist-<mode>-<a|b>.csv` (columns `head,unit,ops,hot_s,l2_s,k2_s,t0_s`);
  - `compiler-dev.mlir`, the pinned dev-mode MLIR of the compiler;
  - the proposed `kTierMaxUnitOps`, theta and k;
  - the filled bars 1-5, and 00's plain walls P0, P2 and P_short;
  - 00's bar-4 baselines: jit-core `peak-o2.json` of lazy `-O2` and json-long's `medianMs`.
- The bootstrap MLIR `build/compiler/build-kernel/bin/eco-compiler-boot.mlir`, the same sha256 as
  00's session.
- The spec-predict fixed inputs (`/home/dev/ecorun-keep/predloop-inputs/`: `bench-opt.mlir`,
  `jit-core.txt`, `baseline/peak-o2.json`, `benchmarks/`).
- `membarrier(MEMBARRIER_CMD_REGISTER_PRIVATE_EXPEDITED_SYNC_CORE)` in this container. Plan 14's
  Current state 9 says it is available, but that was not re-checked here (**UNVERIFIED**; step 0
  checks it).

### Provides

| what | where | read by |
|---|---|---|
| decision record: GO / NO-GO per use, D2, D3, k (12 and 4 CPUs), D13 if open, P7's layout cost, P8's overhead and breakage list | this file, "Decision record" | master (index Part 3.3, Part 4 D2/D3/D13, Part 1), 03, 04, 05, 06, 09 |
| the patch | `benchmarks/eco-run-tiering-proto/step.patch` | 02, 03, 06 (as a sketch, never applied as is) |
| notes | `benchmarks/eco-run-tiering-proto/NOTES.md`: what each part of the patch does, the proto's `ECO_PROTO_*` variables, what it does NOT do, its known shortcuts | 02-06 |
| results | `benchmarks/eco-run-tiering-proto/results.md`: every row and the decision tables (small; raw output stays under `/tmp/ecorun/tier/01/`) | master, 09 |
| the harness | `benchmarks/eco-run-tiering-proto/proto-run.py` (row runner and summary; standard library only) | 09 may reuse its row runner |
| the prototype binary | `/home/dev/ecorun-keep/tier01/eco-run-proto` (+ sha256) | repeating 01 |

Names from index 3.1 that the prototype uses **with the index's meaning**: `__eco_hot.<n>`,
`eco-hot-<head>`, `LinkPlacement { Packed, FreshPages }`, `CodeSlab::prepareLink(bytes,
placement)`, `LazyUnitNames::bodyPrefix`, `publishHot`, `kTierUpLevel` = 2. Prototype-only names
start with `proto` or `ECO_PROTO_`, and none of them is a contract name.

---

## Current state (verified 2026-12-18)

### Scheduler (`runtime/src/jit/EcoUnitScheduler.cpp`)

**Roles.**

- `speculativeRole(number)` is `mainStarted_ && policy != Off && number >= 1` (`:152-154`).
- `takeItem` returns false for any such thread, so after `main` only thread 0 serves demand and
  publication (`:156-174`).
- In `threadMain` (`:272-356`), threads 1..S run the speculative branch (`:283-349`).
- Threads S+1..T-1 fall through to `queueCv_.wait(lock)` (`:351`) and **take no work after main**.

**Speculative work.**

- `takeSpeculative` (`:176-234`) stops when the quiet window has passed since the latest first
  call (`:202-207`, "quiet stop"), or on a budget, with `budgetBound` set (`:209-214`).
- `runSpeculative` (`:394-461`) marks `Thread::speculative`, so `finishForExit` cancels it
  (`:657-691`; the cancel loop is at `:670-672`).

**Demand.**

- `runItem` (`:358-392`) calls `publish_` and only afterwards takes the mutex and sets
  `states_[u] = Published` (`:375`).
- The mutator waits in `demand` until that state (`:516-572`; wait at `:564`).
- So between `publish_` returning and the state change, the mutator is still parked.

**Threads.**

- T = min(cpus, 8) (`effectiveJitThreads`, `:59-65`).
- S = max(1, (T-1)/2), at most cpus-1 (`EcoSpeculation.cpp:107-114`).
- So T = 8, S = 3 on 12 CPUs, and T = 4, S = 1 on 4 CPUs.

### Engine (`runtime/src/jit/EcoLazyEngine.cpp`)

**Facts and modules.**

- One fact set at the base level (`create`, `:266-271`).
- `buildUnitModule(u)` = `buildUnitModuleFor(*module_, *facts_, plan_, u)` (`:393-395`).
- `produce` clones, optionally looks up the cache, then `lowerUnitModule(**m, req, stats,
  cancel)` (`:531-570`).
- `request(u)` = `unitRequestFor(plan_, u, lowering_)` (`:758`).

**`linkAndPublish`** (`:1108-1243`):

- **Abort check:** it aborts when the engine is loaded and no `MutatorParked` scope is live
  (`:1112-1119`).
- **Link lock:** it takes `linkMutex_` (`:1120`).
- **Body check:** it refuses `__eco_body.` external names (`:1141-1144`), checks symbols and the
  GC-leaf ledger, then `jit_->linkObject(object, bodies)` (`:1158`).
- **Initialisers:** it runs `.init_array` (`:1183-1188`).
- **Slots:** after finding body addresses it stores one release per slot (`stubs_->publish`,
  `:1228-1233`).

**`resolve`** (`:1245-1262`) holds a `MutatorParked` scope around `scheduler_->demand`, and then
calls `serializeInstructionStream()` (`:1260`) before jumping through the slot.

**Fatal errors.** `absorbSpeculativeFatal` (`:1323-1345`) absorbs only when
`tlLoweringReason == Speculative` on a compile thread inside the backend stage.

**`markMainStarted`** (`:1274-1281`) runs on the mutator (the unit log's `main` row carries its
tid).

### Slab and linkers

**Packing.**

- `CodeSlab::allocateCode` packs code from `low_` (`CodeSlab.cpp:116-130`).
- `prepareLink(bytes)` makes writable "the page holding the current end" up to `bytes` beyond it
  (`:164-188`).
- `endLink` makes that range executable again (`:190-208`).
- So a link while the mutator runs can fault the mutator on the shared page.
- `allocate` hands out whole pages from `roundUp(low_)` (`:102-113`).

**JITLink.**

- The memory manager places each graph `Packed` or `Pages` by its `layout_` member
  (`EcoJITLink.cpp:168-237`; the `Pages` branch is `:195-211`, from `slab_.allocate`).
- The engine fixes `Packed` for its one `ObjectLinkingLayer` (`EcoJIT.cpp:585`).
- `EcoJIT::linkObject` calls `slab_->prepareLink(need)` for every link, under either linker
  (`EcoJIT.cpp:748`).
- It refuses initialiser sections before the window opens (`:739-740`).

**RuntimeDyld** allocates code through `slab_.allocateCode` and data through `allocateData`
(`EcoJIT.cpp:203-212`).

**Slots.**

- `StubBlock::publish(i, body)` is one release store (`EcoStubBlock.h:82-84`).
- Calls between units load the slot each time (volatile load, `EcoBackend.cpp:950-951`).

### Unit lowering

- `renameLazyUnitBodies` (`EcoBackend.cpp:964-995`) hard-codes `"__eco_body." + n` (`:974`).
- `lowerUnitModule` builds `LazyUnitNames names` (`EcoUnitLowering.cpp:269-270`) and returns
  `out.bodies = names.bodies` (`:302`).
- Translation comes before the backend stage (`:236-246`; translation at `:240`), and `UnitBackendStage` starts at
  `:251`.

### Code-quality reference

The slab's own note: "one page per unit cost the run 20 % on Bench" (`CodeSlab.h:14-17`).

### Invariant

HEAP_102 (`design_docs/invariants.csv:967`) says "lowering and linking run on compile threads
(never on the mutator stack)" and that every link after start happens while the mutator is
parked. The prototype breaks the second rule on purpose in its fresh-page arms. That is what
HEAP_105 (step 03) will allow. The prototype never links on the mutator stack.

---

## Design

### 1. What the prototype adds (one patch, about 700-900 lines)

All additions are inert unless `ECO_PROTO_TIER` is set. With the variables unset, the prototype
must behave as stock (checked by row `off` and the smoke legs).

| # | file | change |
|---|---|---|
| 1 | `runtime/src/jit/CodeSlab.{h,cpp}` | `enum class LinkPlacement { Packed, FreshPages }`; `prepareLink(bytes, placement = Packed)`. Under `FreshPages` it first sets `low_ = roundUp(low_, pageSize())` under the mutex, so `codeLo` is page-aligned and no page holding published code is made writable; the rest is as today. `endLink` is unchanged. |
| 2 | `runtime/src/jit/EcoJITLink.{h,cpp}` | Unchanged. The JITLink memory manager stays `Packed` per engine: with the code end on a fresh page its packed allocation already puts the object's code there, and its data stays packed at the slab's top. A per-link `SlabLayout::Pages` would place data segments in the low region, which `endLink` then re-protects read-execute (`CodeSlab.cpp:190-206`; index Rulings R3). |
| 3 | `runtime/src/jit/EcoJIT.{h,cpp}` | `linkObject(object, anchors, placement = Packed)`. It passes `placement` to `prepareLink`, the same under both linkers (links are serialised: `linkMutex_`, and `codeInFlight_` in the memory manager). |
| 4 | `runtime/src/codegen/EcoBackend.{h,cpp}` | `LazyUnitNames::bodyPrefix` (default `"__eco_body."`), used at `:974`. `LazyUnitNames::abiBefore` (one string per owned function, empty means no check). When it is not empty, `renameLazyUnitBodies` compares each body's final ABI with it and fails with `"lazy unit: ABI of '<n>' changed"`. The ABI string covers the function type, calling convention, GC name, and the return and parameter attributes `zeroext signext inreg byval sret nest swiftself swifterror swiftasync preallocated inalloca byref` (14 A.4). |
| 5 | `runtime/src/codegen/EcoUnitLowering.cpp` | `void protoSetTierLowering(bool on)`, a thread-local switch. When on, `lowerUnitModule` sets `names.bodyPrefix = "__eco_hot."` and fills `names.abiBefore` from the translated module (after `:240`, before the backend stage at `:251`). Tier-0 lowerings never set it, so their objects are unchanged. |
| 6 | `runtime/src/jit/EcoUnitScheduler.{h,cpp}` | Prototype tier support (Design 3). |
| 7 | `runtime/src/jit/EcoLazyEngine.{h,cpp}` | The configuration, tier facts, tier job, `publishHot`, the list monitor, the sampler, the proto log (Design 2-5). |
| 8 | `test/jit/JitLinkTest.cpp`, `test/jit/JitLazyTest.cpp` | The prototype's tests (Tests). They are appended to existing files, so no CMake change and no `cmake --preset` is needed. |

### 2. Configuration (`ECO_PROTO_*`, read once in `LazyEngine::create`)

Every variable is read only by the prototype binary. The harness passes them through `env -i`.

| variable | values | meaning |
|---|---|---|
| `ECO_PROTO_TIER` | `off` (unset), `list`, `all` | `list`: 00's hot list at its `hot_s` times. `all`: every eligible unit at its publication; units published before main at `markMainStarted` (forced, as the index's `ECO_RUN_TIER_HOT_MS=0`). |
| `ECO_PROTO_TIER_LIST` | path | the hot list (`head,...,hot_s,...`). Heads are mapped to units by `plan_.index.byName`. Unknown heads are counted (`list_missing`) and skipped. |
| `ECO_PROTO_TIER_THREADS` | `idle`, `quiet`, `ahead` | D3: P2 (a), P3 (b'), P4 (b). |
| `ECO_PROTO_TIER_K` | n >= 1 | most tier jobs in flight |
| `ECO_PROTO_TIER_PLACE` | `fresh`, `fresh-self`, `pause:<ms>`, `sync-fresh`, `sync-packed` | D2: P5, P6 (packed at a demand pause, fresh after `<ms>` without one), and P7's synchronous arms (Design 5). |
| `ECO_PROTO_TIER_FACTS` | `tier` (default), `base` | D13 (a): a second `SplitFacts` built with `splitFactsParamsForLevel(2)`. D13 (b): the engine's `facts_`. |
| `ECO_PROTO_TIER_MAX_OPS` | n | eligibility cap; default 00's proposed `kTierMaxUnitOps` |
| `ECO_PROTO_TIER_DRAIN` | `1` | before `finishForExit` cancels anything, wait until the tier queue is empty and no tier job runs, at most 120 s (P1's forced rows) |
| `ECO_PROTO_TIER_LOG` | path | the proto log (Design 6) |
| `ECO_PROTO_SAMPLER` | period in µs | P8: start the sampler at `markMainStarted` |

**Eligible units** (index 3.2): not the data unit, not pinned, and `plan_.units[u].ops <=
max_ops`. The init unit and `eco_main`'s unit are eligible.

**Tier level** is 2 (`kTierUpLevel`).

**Registration.** When `ECO_PROTO_TIER` is not `off`, `start()` registers
`membarrier(MEMBARRIER_CMD_REGISTER_PRIVATE_EXPEDITED_SYNC_CORE)`. If that fails it prints
`eco-run-proto: membarrier unavailable` and `_Exit(3)`s. The prototype does not degrade
silently.

### 3. Scheduler: the tier queue and the three thread rules

New members, all under `mutex_`:

- `std::deque<uint32_t> tierQueue_`;
- `std::vector<char> tierRequested_`;
- `unsigned tierRunning_`;
- `ProtoTier proto_` (mode, k, and the callbacks `tierUp(unit, cancel)` and
  `afterDemandPublish(unit)`).

**`requestTierUp(u)`** pushes `u` when it is `Published`, not yet requested, and `!closing_`. Then
it calls `queueCv_.notify_all()`. A unit is never requested twice; FIFO order is the order it
became hot (index 3.3 rule 4).

**`runTier(lock, number)`:**

1. Pop `u`. Increment `tierRunning_` and `inFlight_`. Mark `self.unit = u` and
   `self.speculative = true`, so that `finishForExit`'s cancel loop and `absorbFatalOnThisThread`
   treat the tier job as speculative work. Reset `self.cancel`.
2. Unlock and call `proto_.tierUp(u, &self.cancel)`.
3. Lock, decrement both counters, clear `self`, and notify `stateCv_` and `queueCv_`.
4. Before a thread's first tier job, call `enterSpeculativeRole` once (nice +10, index 3.3 rule
   2), unlocked as the speculative branch does.

The three thread rules, in `threadMain`, after `takeItem`:

| mode | rule |
|---|---|
| `idle` (P2, D3 (a)) | a thread with `mainStarted_ && number > speculativeThreads` and `!closing_` runs `runTier` while `tierQueue_` is non-empty and `tierRunning_ < k`; otherwise it waits as today |
| `quiet` (P3, D3 (b')) | in the speculative branch, when `takeSpeculative` returns false and `budgetBound` is false (heap empty or quiet window passed), run `runTier` if allowed (as above) |
| `ahead` (P4, D3 (b)) | in the speculative branch, before `takeSpeculative`: if `tierQueue_` is non-empty and `tierRunning_ < k`, run `runTier` |

**At the pause** (P6, P7): in `runItem`, when `publish_` succeeded for an item whose `requester !=
kNoRequester` and `mainStarted_`, call `proto_.afterDemandPublish(u)` **before** `lock.lock()`
and the `Published` state change. The mutator is still waiting in `demand` (Current state), so it
is parked.

**Forced queueing** (`all` with `fresh`, `fresh-self` or `pause:N`):

- in `runItem` after `Published`, `requestTierUp(u)` for an eligible `u` (unlocked notify);
- in `markMainStarted`, every eligible unit already `Published`.

**Synchronous arms** (`sync-*`, P7; review A9). They must not tier a unit twice, and nothing but
the placement may differ between them:

- no tier queue and no tier threads: forced queueing is off, `requestTierUp` is a no-op, the
  thread rules never run `runTier`, and `TIER_K` is ignored;
- speculation is off (`ECO_RUN_SPECULATE=off` in the wrapper), so every unit reached after main is
  published by a demand pause and tiered in it;
- **start-up units** (published before `markMainStarted`, including the init unit and `eco_main`'s
  unit when eligible): `markMainStarted` tiers every eligible one synchronously on the mutator,
  before main runs, with the arm's placement (the mutator is the caller, so it is not running
  tier-0 code at that point and `Packed` is safe). The time is in the row's start-up, not in
  Bench's steady state; the proto log counts them as `startup_tiered=<n>`;
- a unit is tiered at most once (`tierRequested_` is set before the synchronous call).

**Exit:**

- `finishForExit` clears `tierQueue_` along with the seeds and heap, and the tier jobs are
  cancelled by the existing loop.
- With `ECO_PROTO_TIER_DRAIN=1`, it first waits (on `stateCv_`, up to 120 s) for `tierQueue_`
  empty and `tierRunning_ == 0`.
- A tier link in progress is not cancellable. It finishes, and is counted in `inFlight_`.

### 4. Engine: tier facts, tier job, `publishHot`

**Tier facts** (D13 (a)): `std::once_flag` plus `std::unique_ptr<SplitFacts> tierFacts_`. They are
built by the first tier job, without any scheduler lock, with `splitFactsParamsForLevel(2)`. Under
`FACTS=base`, `tierFactsPtr = facts_.get()`. The build time is logged (`facts_ms`).

**`tierUp(u, cancel)`** runs on a tier thread:

1. `tlLoweringReason = Speculative`, so a fatal error inside the backend stage is absorbed and
   the thread parks (index 3.4, D9 (a)).
2. `m = buildUnitModuleFor(*module_, *tierFacts, plan_, u)`. The request is `unitRequestFor(plan_,
   u, lowering_)` with `lowering.optLevel = 2` and `moduleName = "eco-hot-" + head`.
3. `protoSetTierLowering(true)`, then `lowerUnitModule(**m, req, nullptr, cancel)`, then
   `protoSetTierLowering(false)`. The stats are null: tier jobs add no rows to the shared report
   phases (index 3.1).
4. On `LoweringCancelled` the outcome is `cancelled`. On any other error it is `abandoned:<first
   60 chars>`, and the ABI check's error is counted as `abandoned:abi`.
5. Placement (Design 5):
   - `fresh`: put `{u, lowered, t}` on `readyHot_` (mutex `readyMutex_`) and return: **thread 0
     links it** with `publishHot(u, lowered, FreshPages)` when `takeItem` finds no demand item
     (review ruling R-A: tier threads only lower; no niced thread holds `linkMutex_` or the public
     unwinder's write lock). Thread 0's idle wait wakes on `readyCv_`. This is the arrangement 06
     builds, and P5 measures it: the `linked_s - lowered_s` wait and the demand pauses that
     started while thread 0 was linking (counted as `pauses_behind_link=<n>` with their total wait
     `behind_link_ms=<x>`, appended to the `# end` line).
   - `fresh-self` (control, P5 only): the tier thread links it itself, as the plan first had it;
     run once beside P5 on the loaded machine of the P2 rows, to record the priority-inversion cost
     R-A avoids (demand pause p99 against P5's).
   - `pause:N`: put it on `readyHot_` as for `fresh`; thread 0 links it `Packed` at the next demand
     pause, or `FreshPages` when it is idle after N ms without one (its idle wait is
     `wait_until` the oldest deadline). The tier thread does not wait and keeps no k slot.

**`publishHot(u, lowered, placement)`** is a copy of `linkAndPublish`'s steps for a code unit,
with these differences:

- **Mutator check:** no `parked_` check for `FreshPages`. For `Packed` it asserts `parked_ > 0`.
- **Lock and name checks:** `linkMutex_`, the `__eco_body.` external-name refusal,
  `checkUnitSymbols` and `ledger_.check`, as in `linkAndPublish`.
- **Link:** `jit_->linkObject(object, bodies, placement)`.
- **Initialisers:** a non-empty `initArray` means abandon (`abandoned:init`). It never runs
  initialisers.
- **Body addresses:** found as in `linkAndPublish`.
- **No unit log:** no rows go to the unit log's `code.csv` or `objects.csv`, so r14's readers and
  14's attribution stay valid.
- **Sync and stores:** for `FreshPages`, one
  `membarrier(MEMBARRIER_CMD_PRIVATE_EXPEDITED_SYNC_CORE, 0, 0)`; then
  `stubs_->publish(member, hotBody)` per member.
- **Coherence for `Packed`:** no membarrier. The mutator is parked and runs
  `serializeInstructionStream()` before it leaves `resolve`.
- **Order:** link (stack-map section, unwind, listeners: `publishLinked`), coherence, slot stores.
  This is index HEAP_105's order, minus the publication hook, which does not exist yet.

**`afterDemandPublish(u)`** runs on thread 0, with the mutator parked:

- `pause:N`: take every entry of `readyHot_` (at most 8 per pause, so a pause grows by at most
  eight links), `publishHot(..., Packed)` each, and notify `readyCv_`.
- `sync-*` (P7): run `tierUp(u)` synchronously, here, for the unit just published, with `Packed`
  or `FreshPages`, if it is eligible and not yet tiered (Design 3, "Synchronous arms").

**The list monitor** (`list`) is one thread, started at `markMainStarted`:

- It loads the list sorted by `hot_s`. For each entry it sleeps until `main + hot_s`, then calls
  `requestTierUp(u)` if the unit is `Published`.
- Otherwise it keeps the entry and re-checks every 10 ms. A unit never published is never queued.
- It stops when `finishForExit` begins.
- It never touches the heap and blocks every asynchronous signal (index 3.3 rules 9-10).

**The sampler** (P8):

- **Timer:** at `markMainStarted` (on the mutator), `timer_create` on
  `pthread_getcpuclockid(pthread_self())` with `SIGEV_THREAD_ID` to `gettid()`, signal
  `SIGRTMIN + 4`, the period from `ECO_PROTO_SAMPLER`.
- **Handler:** `SA_SIGINFO | SA_RESTART`. It stores `uc_mcontext.gregs[REG_RIP]` and `si_overrun`
  into a 4096-entry ring through an atomic index. No consumer; nothing else happens in it.
- **Stop:** `timer_delete` at `finishForExit`, before anything else. The handler and ring are
  never freed.
- **Totals:** samples, overruns and ring wraps go into the proto log's last line.

### 5. Placement arms in detail

| arm | placement value | the mutator during the tier link | what it isolates |
|---|---|---|---|
| P5 | `fresh` | runs | D2 (a): every tier link on fresh pages, with `membarrier`, linked by thread 0 (R-A); `fresh-self` once as the control |
| P6 | `pause:100` | parked (packed), or runs (fresh after 100 ms) | D2 (a'): packing kept for most tier links, at the price of longer pauses |
| P7 fresh | `sync-fresh` with `all` | parked (synchronous tier-up inside the pause) | layout alone: every unit's tier-1 code on fresh pages |
| P7 packed | `sync-packed` with `all` | parked | the same, packed |

- **P7's arms** differ only in placement, so their steady-state difference is the layout cost.
  Timing, threads and the set of tier-1 units are identical (index issue 3).
- **N = 100 ms for P6** is a prototype choice. On the `-O0` self-build, pauses come about every
  7 ms on average while new code is reached (about 17,800 pauses in about 130 s; 14's record), and
  then stop.
- **What P6 records:** the share of tier links that went packed, and how long pauses grew.

### 6. The proto log (`ECO_PROTO_TIER_LOG`, CSV)

```
# eco-run proto v1 mode=<list|all> threads=<idle|quiet|ahead> k=<n> place=<...> facts=<tier|base> max_ops=<n> T=<n> S=<n>
unit,head,ops,hot_s,queued_s,start_s,lowered_s,linked_s,published_s,thread,placement,object_bytes,slab_bytes,outcome
...
# end queued=<n> lowered=<n> published=<n> abandoned=<n> abandoned_abi=<n> cancelled=<n> packed=<n> fresh=<n> tier_cpu_s=<x> facts_ms=<x> exit_wait_ms=<x> list_missing=<n> samples=<n> overruns=<n> wraps=<n>
```

- Times are seconds after `main`.
- `slab_bytes` is the slab bytes the link consumed: `usedBytes()` after minus before.
- `tier_cpu_s` is the sum of `CLOCK_THREAD_CPUTIME_ID` over tier jobs.
- **`Hot`** is the `published` count. A forced (`all`) row with `Hot = 0` fails (index Part 5,
  "Forced legs").

### 7. The harness (`benchmarks/eco-run-tiering-proto/proto-run.py`)

It imports `benchmarks/eco-run-r14.py` with `importlib`, as the self-test does, and reuses
`run_one`'s command shape, `long_args`, `SHORT_ARGS`, `time_file`, `read_unit_log`, `main_row`,
`call_rows` and 00's `gate_wait`.

```
proto-run.py row --arm=<id> --mode=dev|opt --probe=long|short [--cpus=0-3] [--walk-check]
proto-run.py bench --arm=<id> [--tiny-nursery --walk-check --linker=rtdyld]   # P1 Bench rows
proto-run.py summary
```

**`row`** runs one P_long or P_short run of the compiler:

- the binary is `/home/dev/ecorun-keep/tier01/eco-run-proto`;
- with `--no-cache -O0 --program-name=eco` and the arm's `ECO_PROTO_*`;
- the dev MLIR is `tier00/compiler-dev.mlir`, the opt MLIR the bootstrap's;
- `ECO_RUN_UNIT_LOG` and `ECO_PROTO_TIER_LOG` point into `/tmp/ecorun/tier/01/rows/<row>/`;
- `--cpus` wraps the command in `taskset -c <list>`;
- exceptions: the baseline rows `off-O2` pass `-O2`, and arm `Pb` reads the `-b` hot list.

It appends to `/tmp/ecorun/tier/01/rows.csv`: arm, mode, probe, cpus, wall (`/usr/bin/time`),
`main_s`, max RSS, rc, output sha256 (P_long: must equal the bootstrap MLIR's), load at start,
affinity, events header `threads`/`spec_threads`, pause count/total/max (`call:` rows), the proto
log's end line, and the environment. A non-zero status, a wrong output, or `Hot = 0` in a
`list`/`all` row fails the row and stops the session.

**`bench`** runs Bench's 26 `jit-core` workloads one process each:

- each is `eco-run-proto --no-cache -O0 bench-opt.mlir -- --json --warmup 1 --runs 5
  <w>=<size>` with sizes from `predloop-inputs/baseline/peak-o2.json`, plus json-long;
- forced (`all`, `fresh`, drain);
- under `ECO_HEAP_CONFIG=/work/test/support/heap-tiny-nursery.json` and `ECO_GC_WALK_CHECK=1`
  when asked.

It checks `ok` and `size` against the baseline JSON, and `Hot > 0` per process.

**`summary`** writes the tables of the decision record into `results.md`.

**P7 and P8's peak rows** use `/tmp/ecorun/tier/00/bin/spec-predict-peak.sh` (00's scratch copy,
`RAW_ROOT=/tmp/ecorun/tier/00/raw`; 01 copies it to `/tmp/ecorun/tier/01/bin/` with
`RAW_ROOT=/tmp/ecorun/tier/01/raw`). `WRAP_ERUN` is a wrapper script per arm, e.g.
`/tmp/ecorun/tier/01/bin/erun-p7fresh.sh` = `#!/bin/sh` plus `ECO_PROTO_TIER=all
ECO_PROTO_TIER_PLACE=sync-fresh ECO_RUN_SPECULATE=off exec /home/dev/ecorun-keep/tier01/eco-run-proto "$@"`.

The peak script hard-codes `FLAGS="--no-cache -O2"` (`spec-predict-peak.sh:23`) and launches
`$WRAP_ERUN $FLAGS "<mlir>" -- <args>`, so a `-O0` appended to `"$@"` in the wrapper would land
after `--`, among the program's arguments (review A9). Instead, **01's copy of the peak script is
`peak-o0.sh`, with `FLAGS="--no-cache -O0"`** (one `sed` on the copy; the `P7lazy` and `P8` rows
use an unchanged copy, `peak.sh`, at `-O2`). Step 4 checks the level of one P7 process with
`--verbose`'s `preparing ... at -O0` line (`EcoRunDriver.cpp:916`) before the rows count.

### 8. The rows (the order below; every row behind the gate, load < 1.5)

All P_long rows run at base `-O0` except `off-O2`. Hot list `a` except `Pb`.

**Repeats (review ruling R-H).** Every row whose wall decides something runs **twice, in an
interleaved A-B-B-A order**: block A runs once at the session's start and again after block C
(`off-*-r2`); block B runs its four arms in the order `P2k2 P3 P2k4 P4` and then again reversed
(`-r2` ids); block C runs `P6` twice around a second `P2k2`-placement row of the chosen arm; block E
runs `P7packed P7fresh P7fresh P7packed` for the peak row and alternates the two five times for
json-long; block G runs `P8off P8s1 P8s1 P8off`. An arm's value is the mean of its two walls, and
its spread is `|run1 - run2| / mean`.

| block | arm id | `ECO_PROTO_*` | modes / probe | CPUs | purpose |
|---|---|---|---|---|---|
| A | `off-O0` | none (`-O0`) | dev, opt / long | 12 | **01's own baseline P0** (bars 2 and A-opt's untiered tier 0); 00's P0 is only a drift check (Design 9) |
| A | `off-O2` | none (`-O2`) | dev, opt / long | 12 | **01's own baseline P2** (bar 1; the dev row for bar 2's information); 00's P2 is a drift check |
| B | `P2k2` | `TIER=list THREADS=idle K=2 PLACE=fresh` | dev, opt / long | 12 | D3 (a), k = 2; is also **P5** |
| B | `P2k4` | as P2k2 with `K=4` (T-1-S) | dev, opt / long | 12 | k |
| B | `P3` | `THREADS=quiet K=2 PLACE=fresh` | dev, opt / long | 12 | D3 (b') |
| B | `P4` | `THREADS=ahead K=2 PLACE=fresh` | dev, opt / long | 12 | D3 (b) |
| C | `P6` | best of block B (Design 9), `PLACE=pause:100` | dev, opt / long | 12 | D2 (a') |
| C | `Pb` | best so far, `FACTS=base`, hot list `b` | dev, opt / long | 12 | D13 (b); deciding only if 00 left D13 open |
| D | `best-short` | the chosen arm | dev, opt / short | 12 | bar 3 |
| E | `P7packed`, `P7fresh` | `TIER=all PLACE=sync-packed` / `sync-fresh` (base `-O0`) | Bench: jit-core peak row and json-long | 12 | layout cost; bar 4 |
| E | `P7lazy` | none (`-O2`) | Bench: jit-core peak row and json-long | 12 | same-day lazy `-O2` reference (00's values beside it) |
| F | `small-O0`, `small-O2`, `small-best` | off `-O0`, off `-O2`, the chosen arm (effective k = 1 by index 3.1: min(2, T-1-S = 2, max(1, 4-2-1)) = 1) | dev, opt / long | `taskset -c 0-3` | the 4-CPU row (reported, not a veto) |
| G | `P8off`, `P8s1` | none / `SAMPLER=1000` | opt / long; Bench jit-core peak row | 12 | sampler overhead at 1 ms |
| H | `P1walk` | the chosen arm + `ECO_GC_WALK_CHECK=1` | dev, opt / long (untimed) | 12 | correctness on the self-build |
| H | `P1bench`, `P1rtdyld` | `TIER=all PLACE=fresh DRAIN=1`, tiny nursery, walk check; the second with `ECO_JIT_LINKER=rtdyld` | Bench `bench` (27 processes each) | 12 | correctness, many redirects, live frames, both linkers |
| H | `P8legs` | `ECO_PROTO_SAMPLER=100` exported | `run-eco-run-tests`, `run-jit-run-e2e-quick` | 12 | breakage with a signal arriving in the mutator's own computation (not `EINTR` evidence, see below) |

**What P8 cannot show (review A7).** The timer counts the mutator's own CPU time
(`pthread_getcpuclockid`), so it never expires while the mutator is blocked in a system call, and
the CPU-time timers are checked at the scheduler tick (about 250 Hz on this kernel), so
`SAMPLER=100` does not deliver 10 kHz. A blocked call is therefore never interrupted, and P8's legs
are **no evidence about `EINTR`** either way. The `EINTR` question stays with 04's audit (D1); P8
measures the overhead and lists breakage of other kinds.

That is about 44 compiler-scale runs, 8 peak rows, and the legs: about 4.5 hours with the gate
waits.

The decision blocks run first (A-D), so that their verdicts are known early. Correctness (H) runs after
the timed rows, so that a correctness fix in the patch does not invalidate earlier timings without
saying so: if H finds a prototype bug, the fix is a new patch version, and every timed row on the
changed path is measured again under new arm ids, as the spec-predict loop's "-b" rule does.

### 9. Decision rules (written before any row runs)

**The noise threshold (review ruling R-H).** For a comparison of arms X and Y in one mode, the
threshold is **n = max(1 %, 2 x the larger of the two arms' spreads)** (Design 8). "X beats Y" means
mean(X) < (1 - n) x mean(Y); "not worse" means mean(X) <= (1 + n) x mean(Y). If n exceeds 3 %, the
comparison is **inconclusive**: the record says so, and the rule takes the index's recommended
default (D3 (a), k = 2, D2 (a)) and flags it for the master.

**D3 and k.** On 12 CPUs, per mode, using the means of block B:

- **(a)** if `P2k2` beats `P3` in at least one mode and is not worse in the other;
- else **(b')**.
- `P4` is information. If it beats both in both modes, the record says so and flags it for the
  master (the index does not recommend (b)); the series proceeds with this rule's pick.
- **k:** 4 (T-1-S) if `P2k4` beats `P2k2` in one mode and is not worse in the other; else 2. This
  k is the series' value (review ruling R-G: 09 does not re-tune it).
- **"Best of block B"** is the arm these rules pick.

**D2.** Let layout cost be max(jit-core geomean of `P7fresh` / `P7packed`, json-long median of
`P7fresh` / `P7packed`) - 1, each the ratio of the means of block E's interleaved repeats (json-long:
the pooled medians of the five runs per arm, as 00's `json_median`).

- If layout cost <= max(2 %, 2 x its spread): **(a)**.
- If it is above that and `P6` is not worse than P5 (the best arm's fresh row) in either mode:
  **(a')**.
- If it is above 2 % and `P6` is slower: **(a)** (packing at pauses buys nothing); both numbers
  are recorded and listed for the user in the final decision record (U3: no wait).
- **The chosen arm** is the best of block B with the chosen placement. If (a') is chosen, the
  chosen arm's rows are `P6`'s.

**D13** (only if 00 left it open): (a) unless `Pb` is not worse than the chosen arm in both modes
(the threshold above; `Pb` then runs twice too). Otherwise `Pb` is information.

**GO per use** (00's filled bars):

| use | condition |
|---|---|
| **A-opt** | bar 1: chosen arm, opt, long wall + the sampler cost (below) <= 00's bar-1 value rescaled to 01's own P2 **and** <= 0.95 x 01's own P2. Bar 3 (opt short). Bar 4: chosen placement's P7 row against lazy `-O2`: jit-core geomean <= 1.10 and json median <= 1.05; P7 tiers every unit, so it bounds the code-quality part of bar 4. Bar 5 (opt: RSS <= 12 GiB and <= 00's RSS_{opt,0} + 1 GiB). Bar 6 (every row's output, and P1 clean) |
| **A-dev** | bar 2: chosen arm, dev, long wall + the sampler cost <= 00's bar-2 value rescaled to 01's own P0 **and** <= 0.90 x 01's own P0. Bar 3 (dev short). Bar 4 as above. Bar 5 (dev). Bar 6 |

- **Baselines (review A8):** every bar is computed against **01's own `off` rows** (the mean of
  each row's two runs, taken on the same day, binary and load as the arms). 00's filled bars are
  carried over as ratios: "00's bar-x value rescaled" is bar-x / P_00 x P_01, where P_00 is 00's
  baseline wall and P_01 01's own. **Drift check:** if an own `off` mean differs from 00's by more
  than 3 %, or the two runs of one `off` row differ by more than 2 %, the record says so and the
  master decides whether the session stands (the machine, kernel or binary may have changed); the
  bars stay on 01's own baselines either way.
- **The hot list is an oracle (review A10).** `list` tiers 00's hot units at the times 00 measured
  them hot: perfect foresight, no detection lag, no sampler cost, and no wrong guesses. Every
  `list` row is therefore **optimistic**, and the record labels it so. The GO arithmetic adds the
  sampler's measured cost: "+ the sampler cost" is P8's overhead (`P8s1` / `P8off` - 1, the mean
  ratio of its interleaved pairs) times the arm's wall. The detection lag is not covered; 05 and 09
  measure the real detector, and a 01 GO is, like 00's, necessary, not sufficient.
- **4-CPU rows** are reported as "would pass / would fail" against the same bars, computed from
  the `small-O0` and `small-O2` baselines. They are not a veto (index Part 5).
- **P8:** the overhead is (`P8s1` / `P8off`) - 1 for the self-build and for the jit-core
  geomean, from the interleaved pairs, with its spread. It is recorded as the measured cost of a
  1 ms sampler; the bound that 05 and 09 must meet is the index's single sampler-cost bound (Part
  5, "Sampler cost"), not this number. **"Breakage"** is any leg failure
  with the sampler that is absent without it. Each is listed with its test name and error text
  (evidence for 04's audit; it vetoes nothing here).

---

## Implementation steps

All commands run from `/work`. Rules that apply to every step:

- `ulimit -c 0`.
- Every command runs once, with output to a file under `/tmp/ecorun/tier/01/`, which is then read.
- Never two heavy jobs at once.
- `rm -rf` only on absolute paths.
- Nothing is written under `/work/local-dev/`.
- No `full`, `check`, Gate B2 or bootstrap.
- Commit messages only when the user asks.

### Step 0: preconditions

1. 00's record exists (its verdicts do not gate this step, U3) with its proposed bars (D12).
   Copy the bar values into `/tmp/ecorun/tier/01/bars.json`.
2. `cd /home/dev/ecorun-keep/tier00 && sha256sum --quiet -c SHA256SUMS`.
3. `sha256sum build/compiler/build-kernel/bin/eco-compiler-boot.mlir` equals 00's.
   `sha256sum build/runtime/src/codegen/eco-run` is recorded as `start.sha`, the stock binary the
   tree must return to.
4. Re-read every file:line of "Current state" in today's tree. Any difference goes into
   NOTES.md, and the patch follows the code.
5. `membarrier` check: a 10-line C file in `/tmp/ecorun/tier/01/mb.c` that registers
   `PRIVATE_EXPEDITED_SYNC_CORE` and issues one call. Build it with `cc` and run it; it must print
   `0 0`. If not, stop: the fresh-page arms cannot be measured here.
6. **Backup:** `tar -C /work -cf /tmp/ecorun/tier/01/orig.tar runtime/src/jit runtime/src/codegen
   test/jit`.

**Check:** all six hold.

### Step 1: the prototype's tests first (they must fail)

Append to `test/jit/JitLinkTest.cpp`, on both linkers:

- **`ProtoFreshPagesPlacement`:** link a small object packed, seal it, and record the page of its
  code end. `prepareLink(need, FreshPages)` and link a second object. The second object's code
  starts on a page boundary above the first's end page. `/proc/self/maps` shows the first's page
  still `r-x` while the link window is open; the check runs in a link plugin or between
  `prepareLink` and `endLink` in a direct `CodeSlab` test.
- **`ProtoRedirectWhileRunning`:** using `JitLazyTest`'s helpers, a program whose `main` loops,
  calling a function of another unit 10^6 times. A second thread lowers that unit with
  `protoSetTierLowering(true)` and `publishHot(..., FreshPages)` while the loop runs. The result
  equals the untiered result, and the slot holds an address of an `__eco_hot.` symbol at the end.
  The redirect must happen **mid-loop** (review A16): the callee counts its calls into a global the
  test reads, the second thread starts publishing only after the count passes 1,000, and the test
  records the count when the slot store returns; it asserts that count is at most 10^6 - 1,000, so
  at least 1,000 calls went through the redirected slot. Otherwise a fast loop could finish before the redirect and the test
  would pass vacuously.

Append to `test/jit/JitLazyTest.cpp`:

- **`ProtoHotBodyPrefix`:** lowering a real unit with `protoSetTierLowering(true)` yields `bodies`
  all starting with `__eco_hot.`, the same members as the tier-0 lowering, and an object with no
  `__eco_body.` symbol.
- **`ProtoAbiCheck`:** with `abiBefore` deliberately altered for one member, the lowering fails
  with `ABI of '<n>' changed`.

**Check:** `cmake --build build --target test > /tmp/ecorun/tier/01/build-red.txt 2>&1` fails to
compile (`LinkPlacement`, `protoSetTierLowering` and `publishHot` do not exist). That is the
failing state.

### Step 2: implement Design 1-6

Implement in the order of Design 1's table (1-7), building `eco-run` and `test` after items 3, 5
and 7. The tests turn green in the order: placement (after 3), prefix and ABI (after 5), redirect
(after 7).

**Check:**

- `build/test/test --filter Proto > /tmp/ecorun/tier/01/proto-tests.txt 2>&1`: all four pass.
- **Smoke legs**, each once, prototype off, the loop's reference counts or more and none failing:
  - `build/test/test --filter Unit`;
  - `build/test/test --filter Jit`;
  - `cmake --build build --target run-eco-run-tests`.
- **Prototype on, Hello** (untimed):
  - `ECO_PROTO_TIER=all ECO_PROTO_TIER_PLACE=fresh ECO_PROTO_TIER_THREADS=idle ECO_PROTO_TIER_K=2
    ECO_PROTO_TIER_DRAIN=1 ECO_PROTO_TIER_LOG=... eco-run -O0 --no-cache
    predloop-inputs/hello-opt.mlir` prints Hello's usual output, and the log shows `published >
    0`.
  - The same with each `THREADS` and `PLACE` value.

### Step 3: freeze, save and restore

1. Write the patch:
   - `mkdir -p /tmp/ecorun/tier/01/orig && tar -C /tmp/ecorun/tier/01/orig -xf
     /tmp/ecorun/tier/01/orig.tar`;
   - one `diff -ruN` per directory the backup holds, run from the backup's root so the paths are
     relative (review A12; a diff of `orig/runtime` against `/work/runtime` would add every file of
     `runtime/include`, `runtime/jvm`, `runtime/third_party` and the other `src` folders as new):
     `cd /tmp/ecorun/tier/01/orig && for d in runtime/src/jit runtime/src/codegen test/jit; do
     diff -ruN "$d" "/work/$d"; done > /work/benchmarks/eco-run-tiering-proto/step.patch` (status 1
     means differences; 2 is an error and stops the step);
   - `grep -c '^+++ ' step.patch` equals the number of files the patch changed (Design 1), and no
     path outside those three directories appears.
2. `mkdir -p /home/dev/ecorun-keep/tier01 && cp build/runtime/src/codegen/eco-run
   /home/dev/ecorun-keep/tier01/eco-run-proto`, and record its sha256.
3. Write `NOTES.md`:
   - each part of the patch;
   - the variables;
   - the shortcuts: hot list instead of detection; tier facts on the first tier job; no publication hook; no unit-log rows for tier
     objects; `SIGRTMIN + 4` chosen without the reservation API; membarrier failure exits 3;
   - what it does not do.
4. **Restore:**
   - `tar -C /work -xf /tmp/ecorun/tier/01/orig.tar`;
   - `cmake --build build --target eco-run test > /tmp/ecorun/tier/01/build-restore.txt 2>&1`;
   - `sha256sum build/runtime/src/codegen/eco-run` equals `start.sha`. If not, stop and
     investigate.
   - The rest of the session uses only the kept binary.

**Check:** `step.patch` applies cleanly to the restored tree (`patch -p0 --dry-run` from `/`, with
the paths adjusted as written). The tree's sha check passes.

### Step 4: the timed rows (blocks A-G)

1. `/tmp/ecorun/tier/01/bin/`: copy 00's `spec-predict-{common,peak,wrap}.sh` with
   `RAW_ROOT=/tmp/ecorun/tier/01/raw`, and write the `erun-*.sh` wrappers (Design 7). Check the
   `-O0` override once with `--verbose` (Design 7).
2. Run block A (first round). Apply the drift check against 00 (Design 9); the bars use 01's own
   `off` means once block A's second round has run.
3. Run block B and apply the D3 and k rules. Write the choice into `rows.csv`'s notes.
4. Run block E (P7), then block C (`P6`, `Pb`), and apply the D2 (and D13) rules.
5. Run block D (short) with the chosen arm, then block F (4 CPUs). Each `small-*` row must report
   `threads=4 spec_threads=1` in its events header; if not, stop. That would mean `taskset` did
   not reach the CPU count, and `availableCpus` is **UNVERIFIED** to read the affinity.
6. Run block G (P8 timed).

Each row is one command of the form below:

```sh
python3 -I benchmarks/eco-run-tiering-proto/proto-run.py row --arm=P2k2 --mode=opt --probe=long \
    > /tmp/ecorun/tier/01/log/P2k2-opt.txt 2>&1
```

**Check:** `rows.csv` has every row of blocks A-G with `ok=true`. Every P_long output equals the
bootstrap MLIR, and every `list`/`all` row has `Hot > 0`.

### Step 5: correctness (block H)

1. `P1walk` for both modes; `P1bench`; `P1rtdyld`. Each must finish with `ok` outputs, and its
   proto log must show `published > 0` and `abandoned_abi = 0` (or the count is recorded and
   explained).
2. `P8legs`: apply the patch again to a copy of the tree? No. The legs run the tree's
   `build/runtime/src/codegen/eco-run`, so for this step only:
   - re-apply `step.patch` and rebuild `eco-run`;
   - run, with output to files:
     `ECO_PROTO_SAMPLER=100 cmake --build build --target run-eco-run-tests` and
     `ECO_PROTO_SAMPLER=100 cmake --build build --target run-jit-run-e2e-quick`. Whether the
     latter's runner passes `ECO_*` through to `eco-run` is **UNVERIFIED**; docs say inherited
     `ECO_*` variables reach the engine for Gate B2. Check one program's proto log, or the
     samples count in a probe run, and record "not exercised" if they do not.
   - The same two legs without the variable, as the reference.
   - Then restore as in step 3.4.
3. A correctness failure caused by the prototype: fix, make a new patch version, and re-run what
   Design 8 says. A failure that is the design's (for example the public libunwind under
   concurrent FDE registration, index Part 6): record it, with the evidence, as a finding for 03.
   Only if the design cannot avoid it is it a correctness blocker, which stops the series until
   03's design answers it (U3 keeps correctness blockers; the record says which).

**Check:** block H recorded; the tree restored and the sha matching.

### Step 6: summary and decision record

1. `python3 -I benchmarks/eco-run-tiering-proto/proto-run.py summary` writes `results.md`:
   - every row with 00's reference beside it;
   - the D3, k, D2 and D13 tables;
   - the GO table per use and bar;
   - the 4-CPU table;
   - P7;
   - P8.
2. Add `## Decision record (<date>)` to this file:
   - **Inputs:** binary sha256, patch sha256, 00's inputs, loads.
   - **The decisions** (D2, D3, k, D13 if open), each with its numbers and rule.
   - **GO / NO-GO per use** (recorded for the final decision record; no stop, U3).
   - **The findings** for 03 (placement, libunwind, membarrier), 04 (P8's breakage list; no `EINTR` evidence), 05 (P8's measured
     cost, beside the index's sampler-cost bound) and 06 (exit wait, abandoned counts, the tier-facts build time on a tier thread).
   - **Index changes for the master:** 3.3 rules 2-3 per D3; D2's choice; `kTierThreadsMax`;
     possibly a pack-wait constant (Index issues).
3. Front matter `status: done`, `updated: <date>`.

**Check:** the section exists, `results.md` has every table, and `head -4` shows `status: done`.

---

## Tests

| test | asserts | where it lives |
|---|---|---|
| `ProtoFreshPagesPlacement` (both linkers) | a fresh-page link never makes a page holding published code writable; the code starts on a new page | `test/jit/JitLinkTest.cpp`, in the patch only |
| `ProtoRedirectWhileRunning` | a slot redirected to an `__eco_hot.` body while the mutator loops through it gives unchanged results | same |
| `ProtoHotBodyPrefix` | the tier-1 lowering has the same members, `__eco_hot.` bodies and no `__eco_body.` symbol | `test/jit/JitLazyTest.cpp`, in the patch only |
| `ProtoAbiCheck` | a changed ABI fails the tier-1 lowering | same |
| smoke legs, prototype off | Unit, Jit, `run-eco-run-tests` as on the reference | step 2 |
| P1 rows | outputs identical, `Hot > 0`, under walk check and the tiny nursery, on both linkers | step 5 |

None of these tests stays in the tree. The product versions belong to 02 (prefix, ABI), 03
(placement, redirect, `jit-tier-tsan`) and 06 (forced legs).

---

## Acceptance criteria

- [ ] The four prototype tests were seen failing (build-red) and then passing. The smoke legs pass
      with the prototype off.
- [ ] `step.patch`, `NOTES.md`, `results.md` and `proto-run.py` are under
      `benchmarks/eco-run-tiering-proto/`. The prototype binary is kept with its sha256.
- [ ] The tree is restored: the stock `eco-run` sha256 equals `start.sha`, and no file under
      `runtime/` or `test/` differs from the backup.
- [ ] Every row of blocks A-H ran as Design 8 says (deciding rows twice, interleaved), behind the
      gate (load < 1.5), with outputs identical to the bootstrap MLIR and `Hot > 0` where tiering
      was on. The bars use 01's own `off` means; the drift check against 00 is recorded.
- [ ] Every decision states its threshold n = max(1 %, 2 x spread) and the spreads it came from;
      `list` rows are labelled optimistic, and the GO arithmetic includes P8's cost.
- [ ] The record states D2, D3, k (12 CPUs, and the 4-CPU result), D13 if 00 left it open, the
      layout cost, the sampler's overhead and breakage list, and GO / NO-GO per use against
      00's bars.
- [ ] Nothing is written under `/work/local-dev/`. Raw data is under `/tmp/ecorun/tier/01/`.
- [ ] Front matter `status: done`.

---

## Invariants and documentation

- **No invariant row is added or changed.** The prototype is not landed.
- **While applied**, the patch deliberately does what HEAP_102 forbids: it links after start
  without a `MutatorParked` scope (fresh-page arms). That is exactly what HEAP_105 (step 03) will
  permit. It never links on the mutator's stack, which HEAP_102 keeps. CGEN_106's "no code stores
  a body address except its slot" holds: tier-1 bodies are stored only in slots.
- **Rows the record must address** for later steps:
  - HEAP_100 (concurrent `addSection`, relied on);
  - HEAP_101 (the public-libunwind step under concurrent FDE registration: what P1 showed);
  - HEAP_102 and HEAP_103 (which D3 option, so 06 knows whether HEAP_103's "speculative threads
    never take a link lock" needs the index's amendment);
  - CGEN_106 (the prefix).
- **Documentation:** none. `NOTES.md` and `results.md` are the durable notes. The master updates
  the index (3.3, Part 4, the constants).

---

## Gates

- Run once each, output to files: the four prototype tests; the smoke legs with the prototype
  off; blocks A-H; the restore build and sha check.
- **Not run:** `full`, Gate B2 (`run-jit-run-e2e`), `run-jit-run-e2e-gc`, `ECO_HEAP_VALIDATE`,
  `bootstrap`, the static musl Docker check, Mac or Windows. The prototype lands nothing, so the
  index's "on the user's go" gates do not apply.
- Block H's legs are no `EINTR` evidence (Design 8). If the user wants a test of `EINTR`, it
  needs a sender that fires while the mutator blocks (a `CLOCK_MONOTONIC` timer or another thread's
  `pthread_kill`); that belongs to 04's audit, and the eco/system subset of Gate B2 under such a
  sender is offered there on the user's go. Whether `run-jit-run-e2e`
  accepts a filter is **UNVERIFIED**.

---

## Risks and fallbacks

| risk | how it shows | what to do |
|---|---|---|
| the real effects erase the model's gain (thread competition, live tier-0 frames, 14's "late share") | block B walls above the bars | NO-GO for that use, recorded; the series continues (U3, index Part 6) |
| the hot list's timing is pessimistic (units queued at 00's predicted times, not when this run finds them hot) | units published earlier than `hot_s` | errs towards NO-GO; recorded. Real detection is 05/09's |
| public libunwind not safe against concurrent FDE registration (HEAP_101) | a crash or hang in `P1walk` / `P1bench` | record as 03's finding; try `PLACE=pause:100` with packed-only links (no concurrent registration) once, under a new arm id, to show whether (a') avoids it |
| `membarrier` unavailable in the container | step 0.5 | stop; fresh-page arms cannot be measured; the master decides (D2 (a') only or a different machine) |
| thread 0's tier links delay demand pauses (R-A) | `pauses_behind_link` and `behind_link_ms` in P5/P6 | 06 caps tier links per second on thread 0, or prefers D2 (a') packing |
| a tier link lengthens a demand pause (rule 6) or P6 pauses grow | pause max/total in `rows.csv` against 00's | recorded; feeds D2 |
| the prototype's patch is buggy and a timed row is invalid | block H finds it | new patch version, re-run the affected rows under new ids (Design 8) |
| memory: tier facts plus k `-O2` lowerings on top of a 10 GiB `-O0` self-build | RSS column | bar 5; the machine has about 29 GiB; one heavy job at a time |
| the `off` rows drift from 00's | block A | stop and investigate before any arm |
| the slab fills with fresh-page padding | `abandoned:` slab errors in the proto log | record bytes; informs `kTierSlabReserve` (03); no change to the slab size in 01 |
| `taskset` does not change eco-run's thread counts | events header in `small-*` | stop block F, record, ask the master |

---

## Contract changes

None. The prototype is a patch that never lands (D11); its `ECO_PROTO_*` variables and `proto-
run.py` are not contract names. Its answers (D2, D3, k, the provisional `kTierPackWaitMs`) are
values of names the index owns (3.1, Part 4).

## Open questions for the master

Ruled in the index, 2026-12-18 (Part 9):

1. **The list instead of real detection:** kept; 05 measures detection, 09 everything together.
2. **N = 100 ms for P6's pack wait:** named `kTierPackWaitMs`, owned by **06** (the tier queue
   decides when to wait for a pause; 03 provides only the placement argument), 100 ms
   provisional, 09 freezes. `kTierLinksPerPause` likewise.
3. **Bar 4 in 01:** accepted on P7's rows; 09 measures bar 4 on the real tiered Bench.

---

## Index issues

1. The hot list is missing from 00's deliverables: resolved in the index, 2026-12-18.
2. Where thread 0 may link packed tier objects: resolved in the index, 2026-12-18.
3. P7's "all packed" arm needs the mutator parked: resolved in the index, 2026-12-18.
4. D2 (a') leaves N unnamed: resolved in the index, 2026-12-18 (owner 06, not 03).
5. FreshPages under JITLink: resolved in the index, 2026-12-18 (03's mechanism for both linkers;
   no per-allocation JITLink layout; Design 1 rows 2-3 follow).
6. P5 is not a separate run: resolved in the index, 2026-12-18.
7. The harness file `proto-run.py`: resolved in the index, 2026-12-18.
8. Which bars each use needs: resolved in the index, 2026-12-18.

UNVERIFIED in this plan:

- `membarrier` in this container (step 0.5 checks);
- that `-O0` after `-O2` in the peak wrapper sets the base level (step 4.1 checks);
- whether `availableCpus` follows `taskset` (step 4.5 checks);
- whether `run-jit-run-e2e-quick` passes `ECO_PROTO_*` to `eco-run` (step 5.2 checks);
- whether `run-jit-run-e2e` takes a filter;
- the patch size estimate.

---

## Decision record (2026-12-18)

All tables, every row and the notes are in `benchmarks/eco-run-tiering-proto/results.md`; what the
patch is and is not is in `benchmarks/eco-run-tiering-proto/NOTES.md`. Every `list` row is
**optimistic** (step 00's hot units tiered at the modelled times: no detection lag, no wrong
guesses). No verdict here stops the series (U3).

### Inputs

- Prototype binary `/tmp/ecorun/tier-build/keep/tier01/eco-run-proto`, sha256
  `a8672092ee228915b829fb6b50f4964c1c1b69e79158384855ccac895073fbd5`; `step.patch` sha256
  `f33edee30e901788911bab600e6ba7d7cbb1469b47a5de7ee3c91e89903c623f` (15 files). The tree was
  restored: stock `eco-run` is `2f82eb2c6908…` again.
- Step 00's inputs from `/tmp/ecorun/tier-build/keep/tier00/` (checksums verified): the dev-mode
  compiler MLIR, `hotlist-<mode>-<a|b>.csv` (theta 10 ms, k 2, cap 2,048 ops; 864 dev and 781 opt
  units under (a)). Compiler MLIR `78a2e6c2…`. The keep and scratch folders are those of the
  series' brief, not the `/home/dev/ecorun-keep/tier0x` and `/tmp/ecorun/tier/01` of this plan.
- 12 CPUs (T = 8, S = 3), about 24 GiB free. Every timed row started at a 1-minute load below 1.5
  (largest 1.49), one at a time. 57 compiler rows, 9 jit-core peak rows, 15 json-long runs, 54
  Bench correctness processes; every compiler row wrote the fixed-point output.
- Drift against step 00: own untiered means are +0.6 % to +1.0 % above 00's (within 3 %); every
  repeat pair is within 2 %.

### The decisions

Self-build wall, mean of two interleaved runs (spread):

| arm | dev | opt |
|---|---|---|
| untiered `-O0` | 180.05 s (1.24 %) | 149.56 s (0.96 %) |
| untiered `-O2` | 170.45 s (0.52 %) | 142.99 s (0.10 %) |
| P2k2, idle threads, k = 2 (D3 (a)) | 139.73 s (0.17 %) | 111.38 s (0.58 %) |
| P2k4, idle threads, k = 4 | 138.66 s (0.24 %) | 111.21 s (0.27 %) |
| P3, quiet (D3 (b')) | 139.37 s (0.35 %) | 111.27 s (0.13 %) |
| P4, ahead (D3 (b)) | 139.00 s (0.42 %) | 111.16 s (0.16 %) |
| P6, `pause:100` (D2 (a')) | 138.86 s (0.09 %) | 111.24 s (0.36 %) |

- **D3 = (b') by the written rule, and the rule decides nothing.** Thresholds n = 1.00 % (dev) and
  1.17 % (opt, from P2k2's 0.58 % spread). P2k2 against P3 is "not worse" in both modes
  (+0.26 %, +0.10 %), so (a) does not beat (b') and the rule's "else" gives (b'). The four arms
  lie within 0.8 % of each other in dev and 0.2 % in opt: on this workload and this hot list the
  thread rule does not matter. **For the master:** the rule's asymmetry picked (b') over the
  index's default (a) without evidence for either; (a) costs nothing measurable and leaves
  HEAP_103 unamended. P4 does not beat both.
- **k = 2.** P2k4 against P2k2: -0.77 % dev, -0.15 % opt, "not worse", no win. The median wait of
  a tier job for a thread is 0.1 ms at k = 2. On 4 CPUs the effective k is 1.
- **D2 = (a), fresh pages.** Layout cost = max(jit-core 0.9885, json-long 1.0427) - 1 = +4.27 %,
  threshold max(2 %, 2 x 5.13 %) = 10.26 %. On jit-core fresh pages are 1.2 % faster than packed
  (pairs 0.9861, 0.9909); the json-long figure is inside its own run-to-run spread. P6 is not
  worse than P5 either (dev 138.86 against 139.24 s, opt 111.24 against 111.33 s), and packing
  saves about 0.6 MiB of 5.6 MiB of slab. `kTierPackWaitMs` is not needed.
- **D13 stays (a)** (step 00). Information: `Pb` (base facts, hot list b), one run per mode, is
  136.06 s dev and 109.89 s opt, 2.3 % and 1.3 % below the chosen arm. The tier facts cost 0.25 to
  0.37 s once, on the first tier job.
- **Layout cost and steady state.** jit-core against lazy `-O2`: 0.983 (fresh), 0.995 (packed).
  json-long pooled medians: fresh 61.0 ms, packed 58.5 ms, lazy `-O2` 64.5 ms (lazy was bimodal,
  8.5 % spread; 00 had 62.0 ms).
- **4 CPUs** (`taskset -c 0-3`, T = 4, S = 1, k = 1, one run each): dev 144.22 s against 189.64 s
  (`-O0`) and 196.01 s (`-O2`); opt 119.89 s against 159.28 s and 175.18 s. Both would pass bars
  1 and 2 (limits 156.22 s opt, 169.46 s dev), before the sampler's cost.
- **P8, a 1 ms sampler with no consumer:** +1.24 % on the self-build (pairs 1.0176, 1.0073; the
  off rows' own spread is 0.68 %) and +0.30 % on the jit-core geomean (pairs 1.0125, 0.9936).
  **The timer delivered one signal per 4 ms of mutator CPU time** (about 29,000 samples and
  87,000 overruns per run): per-thread CPU-time timers fire on the scheduler tick. No leg broke
  with the sampler at 100 us (`run-eco-run-tests` 109 / 0 failed; quick list 138 pass, and the
  same 20 "no JIT-suite MLIR" failures with and without it).

### GO / NO-GO per use

| use | bar | value | limit | result |
|---|---|---|---|---|
| A-opt | 1: long wall + sampler cost | 111.33 s x 1.0124 = 112.71 s | 127.51 s (00's bar rescaled) and 135.84 s (0.95 x own `-O2`) | PASS |
| A-opt | 3: short wall | 31.13 s | 32.58 s (1.05 x own 31.02 s) | PASS |
| A-opt | 4: steady state | jit-core 0.983, json-long 0.946 of lazy `-O2` | 1.10, 1.05 | PASS |
| A-opt | 5: peak RSS | 10.18 GiB | 12 GiB; 11.07 GiB (00) | PASS |
| A-dev | 2: long wall + sampler cost | 139.24 s x 1.0124 = 140.97 s | 160.88 s (00's bar rescaled) and 162.04 s (0.90 x own `-O0`) | PASS |
| A-dev | 3: short wall | 31.23 s | 32.69 s (1.05 x own 31.13 s) | PASS |
| A-dev | 4: steady state | as A-opt | | PASS |
| A-dev | 5: peak RSS | 10.03 GiB | 12 GiB; 10.97 GiB (00) | PASS |
| both | 6: correctness | every row's output equal; `P1walk` clean; Bench under forced tiering 26 of 27 on both linkers, the one failure a stock GC abort (below) | | PASS for tiering |

**A-opt: GO. A-dev: GO.** Necessary, not sufficient: the detector's lag and wrong guesses are not
in these rows. The tiered self-build is 22 % (dev) and 26 % (opt) below untiered `-O0`, and 18 %
and 22 % below untiered `-O2`; step 00's model predicted 140.5 s and 111.9 s, and the measured
walls are 139.2 s and 111.3 s.

### Findings for later steps

- **03 (placement, libunwind, membarrier).** Fresh-page links with the mutator running, a
  `membarrier(PRIVATE_EXPEDITED_SYNC_CORE)` per publication and slot stores gave no wrong output
  in any row: 16 list rows of about 860 and 780 publications, forced tiering of 11,079 units on
  the Hello build under the walk check, and 2,709 publications over Bench on each linker under
  the tiny nursery and the walk check. HEAP_100 (concurrent `addSection`) and HEAP_101 (the
  public libunwind under concurrent FDE registration) showed no failure; that is absence of
  evidence from these runs, not a proof, and no TSan leg was run. With thread 0 linking (R-A),
  27 to 64 demand pauses per self-build waited behind a tier link, 4 to 10 ms in total; a tier
  object waits 0.18 ms (median) for thread 0, up to 25 ms. Letting the tier thread link its own
  object changes no wall time. Tier-1 code took 5.6 MiB (dev) and 4.9 MiB (opt) of slab with
  fresh pages; 133 to 150 KB against 57 KB packed for a 30-unit program, so the page rounding is
  what a small program pays.
- **03 (redirect).** A slot redirected while the mutator loops through it works
  (`ProtoRedirectWhileRunning`). The test needs the callee in another unit than the loop: a
  function called from a certain block joins the caller's unit.
- **02 (prefix, ABI).** `__eco_hot.` bodies and the ABI comparison work; `abandoned_abi` was 0 in
  every run (no unit's ABI changed between the tier-0 and the tier-1 lowering). No tier-1
  lowering lost a GC-leaf stamp.
- **04 (signals).** No breakage with a 100 us sampler in the two script legs. No `EINTR`
  evidence: the legs' programs are too short to be sampled much. The self-build ran to the
  fixed point with about 29,000 signals delivered to the mutator, twice.
- **05 (sampler).** Measured cost +1.24 % (self-build) and +0.30 % (jit-core) for a timer asked
  for at 1 ms that fires every 4 ms. A `kTierSamplePeriod` below the tick (4 ms here) is not
  delivered by `timer_create` on the thread CPU clock; the overrun count says how many periods a
  signal stands for.
- **06 (scheduler).** Exit wait for tier work: 0.1 to 12 ms when the queue is dropped. No unit was
  abandoned. The tier facts build takes 0.25 to 0.37 s on the first tier job on 12 CPUs, up to
  0.57 s on 4 (fanned out over the MLIR pool in the prototype). On the short probe the chosen
  (b') rule published 36 of 37 queued units in dev mode but only 21 of 55 in opt mode (34 still
  queued at exit, the speculative threads being busy until then); an untimed trial of (a) on the
  same probe published 55 of 55. The short walls do not differ. Tier lowering CPU: 17.2 s (dev) and 15.3 s (opt) for the list.
  The last publication is at 122 s of 139 s (dev) and 93 s of 111 s (opt). Sync tiering inside
  the demand pause needs the start-up units handled apart (the prototype tiers them on the
  compile threads before `main`).
- **09 (theta, information).** The theta = 1 ms lists (3,810 and 3,590 units) give 134.80 s dev
  and 107.09 s opt, 3.2 % and 3.8 % below the 10 ms lists, for 36 s more CPU and 21 MiB of tier
  code; one run per mode, oracle lists. At k = 2 the opt run's tier jobs then wait 0.46 s
  (median) for a thread.
- **Outside the series: a stock GC abort.** `bench-opt.mlir` with
  `string-search-split-rope=2900` under `test/support/heap-tiny-nursery.json` aborts with
  `[gc] FATAL: tenure grant: exhausted (the per-class survivor histogram is wrong) (class 3, 0 / 0)`
  on the stock `eco-run` (`-O0` and `-O2`) and on the prototype with tiering off.
- **Outside the series: `run-jit-run-e2e-quick` as a target.** Its two `sh -c "[ -n … ] || …"`
  commands fail with `/bin/sh: 1:  sh /work/test/scripts/…: not found` in this tree, with stock
  or prototype `eco-run`.

### Index changes for the master

- Part 3.3 rules 2-3 and Part 4 D3: the measurement does not separate (a), (b') and (b). The
  written rule gives (b'); the master should choose between following it and keeping (a).
- Part 4 D2: (a). `kTierPackWaitMs` can go.
- `kTierThreadsMax` = 2, with the effective-k formula as written (k = 1 on 4 CPUs measured).
- Part 5, "Sampler cost": note the 4 ms delivery floor of the CPU-time timer on this kernel.
- The short probe's untiered walls were 3 % (dev) and 6 % (opt) above step 00's single runs;
  bar 3 was judged on this session's own rows.
