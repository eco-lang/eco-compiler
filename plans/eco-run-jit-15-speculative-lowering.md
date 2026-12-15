---
status: not-started
updated: 2026-12-15
---

# `eco run` JIT 15: speculative background lowering

Part of the series indexed in `plans/eco-run-jit.md`. Contract: `CONTRACT-LAZY.md` section 3 (the
lazy engine) and master ruling M34 (U9: speculative background lowering is built in this series,
right after 08 and before 03; order 01, 02, 04, 07, 08, **15**, 03, 14, 05, 06, 09, 10, 11, 12,
13). Rulings applied: M33a-M33j (M33k is reversed for speculation by U9), M8 (no test hooks in the
shipped binary), M23 (environment prefixes), M29 (requirements only on later plans; changes to
earlier plans' code are this plan's own steps), M12 and M35a (01 owns the rules and the report
contract), M35d (`ECO_JIT_UNIT_MAX_OPS=0`), M35f (thread cap), M35g (before-exit hook), M35h (13's
hook shape), M35i (`ecoc -jit-arg` and the `ecoc-*` engines stay), M35n (06's legs), M35r (SP rules
through `compare.py`), M35s (this plan's review ruling).

**Origin.** This plan replaces rule R-12B and Appendix B of
`plans/eco-run-jit-12-tiering-and-speculation.md` (M35l), which were its starting point.

**Revision after review (2026-12-15).** After `reviews/15.md` (NOT READY) and M35s: the design now
extends revised 08's LLVM-free `UnitScheduler` (its states, items and callbacks) instead of an
engine that no longer exists; lowering and publishing are two callbacks so a lowered object can be
held; all links after `main` happen on the demand thread. `plan` is built first and is the
provisional default; `refs` is a later, conditional step kept only if the SP rules say so. A
speculative failure, including an LLVM fatal error, never ends the run: the unit is lowered again
on its first call. Thread counts come from `Elm::gc::availableCpus()`; a memory admission check
bounds concurrent speculative jobs. Acceptance gates 01's LZ-L on 01's Bench work probes. The SP
rules are evaluated by 01's `compare.py`; `spec15.py` is gone. 13's hook shape is kept. Bench's
output is compared by its check column. Tests and fixtures are repaired.

## Goal

When this plan is done, the lazy engine of 08 has **speculation**. After the guest's `main` starts,
compile threads that no first call needs lower units that nobody has called yet. They work in unit
plan order (policy `plan`) and keep each resulting object in memory (**held**). The first call of a
function of a held unit then only links and publishes it, as 08 does for a unit lowered on demand:
on the demand thread, while the mutator is parked in the resolver, in M33f's order.

1. A program's output, objects, links, publication order and exit status do not depend on
   speculation. Objects are the same bytes (M33h; Acceptance 4 checks it). Publication is
   unchanged (M33f). A failure of a speculative job is never reported, and its unit is lowered
   again on its first call.
2. **Queue level:** a first call (**demand**) never waits for speculative work on another unit.
   After `main`, thread 0 takes demand and publish work only. A first call of a unit that a
   speculative job is lowering waits for that job, so nothing is lowered twice. Contention below
   the queue (caches, memory bandwidth, shared locks) is measured by SP-4, not claimed away.
3. Policies: `off` and `plan` (step 4). `refs` (units referenced by the units called so far) is
   built in step 10 only as an experiment. It is kept only if SP-1, measured once, shows it beats
   `plan` on short runs without losing LZ-L; otherwise step 11 deletes it.
4. Switches: `--speculate=off|plan[|refs]` (03 adds it to `eco-run`), `ECO_RUN_SPECULATE`,
   `EcoRunner::Options::speculate` and `ECO_RUNNER_FLAGS --speculate=`. None of them changes an
   object, so none is part of 11's key.
5. Every exit through `std::exit` (`System.exit`, `eco_terminate_process`) first stops speculation.
   Queued work is dropped, and running jobs stop at their next cancellation point. So no static
   destructor runs while a compile thread is inside MLIR or LLVM.
6. **LZ-L passes** on 01's Bench work probes (`bench/ep1`, `bench/bt`, `bench/ep`) in both modes
   (M35a: LZ-L is gated here). The compiler's rows are owed to a bootstrap and evaluated in 03's
   sessions.

**Non-goals.**

- Linking or publishing ahead of the first call (Design 2).
- Tiering (12).
- Speculation in eager mode (`--eager` lowers every unit before `main`).
- Speculation on macOS and Windows, which run eager in this series (M33c).
- Splitting one unit over several threads.
- Changing units, the unit plan or any object byte.

## Depends on / provides

**Depends on** (all land before 15):

| plan | what this plan uses | if the landed text differs |
|---|---|---|
| 08 | `eco::jit::UnitScheduler` (`UnitState`, `WorkKind`, `Work`, `demand`, `runAll`, `markMainStarted`, `totals`, `finishForExit`, `threads`), `LazyTotals`, `kDefaultJitThreadsCap` (`EcoUnitScheduler.h`); `LazyEngine` (`buildUnitModule`, `linkAndPublish`, `resolve`, `markMainStarted`, `finishForExit`, `running()`), `LazyEngineOptions`, `LateFailure`, `currentLoweringFunction()` (`EcoLazyEngine.h`); `eco::lowerUnitModule`, `UnitRequest`, `LoweredUnit` (`EcoUnitLowering.h`); `EcoBackendJob::{lazyUnit, objectBuffer}`; `CompileThreadHooks` (13's shape, `EcoJITTypes.h`); `LoadOptions`, `LinkedProgram`, `applyLoadFlags`, `lazyUnsupportedReason`; `EcoRunner::Options::{optLevel, jitThreads, eager}`; `ecoc -emit=jit -jit-arg`; the unit log (08 Design 18); `jit-scheduler-tsan` and its `scheduler_race.cpp`; `jit_lazy_late_failure.mlir`; the suites and legs of 08 | each step names the 08 member it edits; a rename in 08 is followed by name only |
| 02 | `eco::runProgram` hooks (08's hosts call `markMainStarted` from `beforeMain`) | none |
| 04, 07 | nothing new: speculative jobs never link (Design 2) | none |
| 01 | `startup.py` (engines `ecoc-lazy`, `ecoc-eager`, `--eco-run-flags`, `Probe`, `PROBES`, `COLUMNS`, the 21 reserved `eco-run: ` rows, `unit_log`), `compare.py rules` (`--lazy-engine`, `--eager-engine`, `--sp-off`, `--sp-plan`, `--sp-refs`, `--sp-threads`, `sp1_verdict`), the history conventions | step 8 edits 01's scripts (M29) |
| runtime | `Elm::gc::availableCpus()` (`runtime/src/allocator/GCHelperPool.hpp:510-516`) | none |

**Provides** (all new unless marked):

| thing | name | used by |
|---|---|---|
| types (LLVM-free, `EcoJITTypes.h`) | `enum class eco::jit::SpeculatePolicy : uint8_t { Default, Off, Plan, Refs }`; `enum class eco::jit::LowerReason : uint8_t { Start, Eager, Demand, Speculative }`; `speculatePolicyName`, `parseSpeculatePolicy` | 03, 11, 13 |
| scheduler extension (08's `EcoUnitScheduler.h`, edited) | `UnitState::Held`; `WorkKind::{Publish, Speculative}`; `UnitScheduler::Lower`, `Publish`, `LowerOutcome`, `LowerResult`, `SpeculationOptions`; `UnitScheduler::seedSpeculation`; `kDefaultJitThreadsCap` (value set by SP-2, still defined only here) | the engine; 11 (seeding) |
| speculation support | `runtime/src/jit/EcoSpeculation.{h,cpp}`: `kDefaultSpeculatePolicy` (`Plan`), `kDefaultSpeculationHeldBytes`, `kSpeculativeNice`, `kSpeculationMemoryFloor`, `kSpeculativeJobBytes`, `resolveSpeculatePolicy`, `speculativeThreadCount`, `availableMemoryBytes`, `setSpeculativePriority` | the engine, the loader |
| engine (08's `EcoLazyEngine.h`, edited) | `HeldUnit`; `LazyEngine::produceHeld`, `publishHeld`, `seedSpeculation`; `currentLoweringReason()`; `absorbSpeculativeFatal(const char *reason)`; `installDefaultFatalHandlers(llvm::StringRef prefix)`; `LazyEngineOptions::{speculate, speculationHeldBytes}`; `LazyTotals` fields (Design 13) | 03, 11, 13 |
| loader (08's, edited) | `LoadOptions::speculate`; `applyLoadFlags` accepts `--speculate=<p>` | 03, 06 |
| lowering (08's, edited) | `eco::lowerUnitModule(unitModule, request, const std::atomic<bool> *cancel = nullptr)`; `EcoBackendJob::cancel`; `eco::LoweringCancelled` (`EcoObjectLowering.h`) | 10, 11 |
| before-exit hook (runtime) | `eco_set_before_exit_hook(void (*)(void))`, `eco_run_before_exit_hook(void)` in `RuntimeExports.{h,cpp}` (unless 08's step 11 added them, M35g) | the engine; 03 |
| options | `--speculate=off\|plan[\|refs]`, `ECO_RUN_SPECULATE` (run-only, M23), `EcoRunner::Options::speculate` | 03, 06, 13 |
| unit log (08's, extended) | `events.csv`: header keys `speculate=`, `spec_threads=`; triggers `spec`, `exit`; column `spec` after `cache`. `objects.csv`: column `sha256` | 01, 11, 12, 13 |
| report rows (reserved by 01, printed by 03) | `eco-run: speculation`, `eco-run: speculative units lowered`, `eco-run: speculative units used`, `eco-run: speculative units unused`, `eco-run: speculation exit wait` | 01, 03 |
| rules (defined here, computed by 01's `compare.py`, M35a, M35r) | SP-1 (policy), SP-2 (thread cap), SP-3 (exit wait), SP-4 (demand slowdown) | 01, 03 |
| `refs` (conditional, step 10) | `eco::buildUnitRefs` (`EcoUnitPlan.{h,cpp}`), `UnitScheduler::noteReferences` | kept only by SP-1 |
| invariant row | `JitSpeculativeLowering` (id from the master; HEAP_103 is free) | everyone |

## Current state (verified 2026-12-15)

08 is a plan, not code, when this plan is written. "08 Design n" cites revised 08
(`plans/eco-run-jit-08-lazy-engine.md`). Everything else cites today's tree.

### 1. What 08 gives this plan

- **Units are static** (08 Design 3, M33h). The plan depends only on the frozen module. A unit's
  object depends only on its unit module and the lowering options (CGEN_106, 08:1670). So a unit
  lowered early gives the same bytes as one lowered on its first call.
- **Three stages** (08 Design 5, 08:445-480):
  - stage 1 `LazyEngine::buildUnitModule(u)`;
  - stage 2 `eco::lowerUnitModule(module, UnitRequest)`, which keeps no state outside its own
    `LLVMContext` and result;
  - stage 3 `LazyEngine::linkAndPublish(u, LoweredUnit)`.

  `UnitRequest` holds "every argument of `lowerUnitModule` other than the module (11 keys it,
  field-counted)" (08:451). So a cancel flag must be a separate parameter. 08 notes that "15 adds
  `EcoBackendJob::cancel` checks at those boundaries" (08:477-480).
- **`UnitScheduler`** (08 Design 12, 08:965-1043) is LLVM-free:
  - `UnitState { NotStarted, InProgress, Published, Failed }`, `WorkKind { Demand }`;
  - one callback `Work = std::function<bool(uint32_t unit, uint32_t requester)>` that "makes and
    publishes unit u" or reports the failure itself;
  - `demand`, `runAll`, `markMainStarted`, `totals`, `finishForExit`, `threads`;
  - items `{unit, requester, WorkKind}`, taken highest priority first, arrival order within a
    kind.

  08 says 15 adds a lower-priority `WorkKind` and possibly a state between `InProgress` and
  `Published` (08:1007-1013).
- **Threads:** `--jit-threads` 0..256; 0 means `min(std::thread::hardware_concurrency(),
  kDefaultJitThreadsCap)` with `kDefaultJitThreadsCap = 8` in `EcoUnitScheduler.h`. "15 raises the
  value, not the rule" (08:1015-1017; M35f). Stacks are 8 MiB.
- **Publication** (08 Design 9, steps 6-10, 08:824-836): runs under `linkMutex_`. Step 10, the
  thread's last action for the unit, is `state = Published`, `inFlight -= 1`, `notify_all`.
- **`finishForExit`** (08:1026-1031) sets `closing_` and waits until `inFlight` is 0. Afterwards
  "no compile thread takes an item"; idle threads stay waiting. 08 needs no before-exit hook,
  because its compile threads never work while the mutator runs. 08's step 11 checks that premise
  and adds `eco_set_before_exit_hook` under 15's name only if it fails (08:1033-1043, M35g).
- **Diagnostics** (08:1096-1102): the per-unit `LLVMContext` handler records `DS_Error` and fails
  the unit. The MLIR handler routes errors of the calling thread's unit and passes everything else
  on. 08 installs no LLVM fatal-error or bad-alloc handler: "the host owns those".
- **Errors** (08 Design 14, 08:1161-1188): a failure after `loadProgram` returned goes to
  `lateFailure`, or to the default line plus `_Exit(125)`. One reporter wins a process-wide flag;
  later failing threads block for ever.
- **The unit log** (08 Design 18, 08:1238-1277) already defines `plan.csv` `refs` with references
  through global initialisers, as the spike below asked. It allows three extensions: appended
  columns, appended header keys, new `events.csv` triggers that readers skip. It names 15's
  triggers `spec` and `exit` and its column `spec`.
- **TSan:** `jit-scheduler-tsan` builds `EcoUnitScheduler.cpp` with a standalone driver
  `scheduler_race.cpp`, LLVM-free (08 step 8.2, 08:1441-1457). It is the race test this plan
  extends.
- **`ecoc -emit=jit -jit-arg=<s>`** is 08's (08:1217-1223). This plan adds no `ecoc` option.

### 2. Exit paths in today's code

- `eco_terminate_process` flushes, then calls `std::exit(code)` on POSIX
  (`runtime/src/allocator/RuntimeExports.cpp:3246-3258`; declared at `RuntimeExports.h:772`).
  `eco_crash` reaches it (`:3243`).
- `System.exit` calls `std::fflush(nullptr)` (`System.cpp:295`) and `std::exit(code)` (`:296`)
  outside embed mode (`system-kernel-cpp/src/eco-system/System/System.cpp:284-297`). `System.cpp`
  includes `allocator/RuntimeExports.h` (`:14`).
- The runtime registers `std::atexit` handlers lazily, at first use:
  - `RuntimeExports.cpp:479`, `:1062`, `:1231`, `:1398`, `:1531`, `:1621`;
  - `StringOps.cpp:938`; `ValueHash.cpp:299`; `GCStats.cpp:2489`;
  - `GCHelperPool.cpp:582` (`stopAllAtExit`).

Handlers and the destructors of function-local statics run in reverse order of construction. A
function-local static that a speculative job first constructs after 03's `atExit` registration is
therefore destroyed before 03's handler runs. So speculation must be stopped before `std::exit` is
called (Design 9). The reviewer confirmed that every `exit` call in `runtime/src`,
`system-kernel-cpp/src` and the kernels runs on the mutator (`reviews/15.md`, checked claim 3).

### 3. Threads, priority, CPUs

- The background markers set a priority once, at thread start, on Linux
  (`runtime/src/allocator/GCHelperPool.cpp:626-636`):
  - 1-19 is a nice value set with `setpriority(PRIO_PROCESS, tid, ...)`;
  - 20 is `SCHED_IDLE`;
  - the default `CONC_MARK_PRIORITY` is 0, inherit (`AllocatorCommon.hpp:319-323`).
- `RLIMIT_NICE` is 0 on this host (`ulimit -e`, reviewer), so an unprivileged thread cannot lower
  its nice value again.
- `Elm::gc::availableCpus()` (`GCHelperPool.hpp:510-516`) is the affinity mask, lowered to the
  cgroup v2 quota in `/sys/fs/cgroup/cpu.max`. `hardware_concurrency()` ignores the quota. Under a
  quota, CFS throttling stops every thread of the cgroup, the mutator included, and nice does not
  help.
- No runtime helper reads available memory (grep for `MemAvailable` and `memory.max` in
  `runtime/src`: no hit).
- This host has 24 CPUs and 1 thread per core (`lscpu`, reviewer). SMT effects cannot be seen
  here.

### 4. Where a unit's lowering can stop early

- The single-object tail runs RS4GC, the GC-leaf report, `optimizePartitionModule` and
  `emitObjectFile`, in that order (`runtime/src/codegen/EcoBackend.cpp:5617-5640`).
- The optimiser is a new-PM pipeline built in `runEcoModuleOpt` (`:570-600`, with a
  `ShouldRunOptionalPass` callback at `:579-581`) or in `runNoInlineFunctionPipeline`
  (`:532-559`). `optimizePartitionModule` chooses between them (`:610-616`). The callback type is
  `bool(StringRef, IRUnitRef)` (`llvm/IR/PassInstrumentation.h:79`).
- Emission is a legacy `PassManager` (`emitObjectFile`, `:415-433`). Its required passes cannot be
  skipped.

### 5. No production fork

No production path calls `fork()`; children start with `posix_spawn` (`invariants.csv:797`, SYS_007;
`runtime/src/platform/Spawn.cpp:685`). There is one mutator per process (`THEORY.md:25`; HEAP_007,
`invariants.csv:396`).

### 6. The spike: the reference graph of Bench

Spike folder `/tmp/claude-1000/s/431616078055/scratchpad/jit-series/lazy/15/` (`RESULTS.txt`,
`refgraph.py`, `refgraph.txt`). It ran on 08's spike module `../08/bench-llvm.mlir`: Bench, closed
world, 8,129 functions, 661,759 ops, 4,579 globals.

- From the roots, direct calls reach 5 functions, and direct calls plus `addressof` in bodies
  also reach 5.
- Adding "a global's initialiser names functions" reaches all 8,129, at depths 0-23. Closures are
  built from eval-descriptor globals.
- 3,806 functions are named by a global initialiser.
- Fan-out of the full edge set: median 1, p90 3, p99 13, maximum 350.

### 7. The spike: first-call orders

`bench-O0` is Bench's AOT executable at -O0 (nothing inlined, so every call is real).
`firstcall.py` records the first-call order and the mutator's on-CPU time under gdb. Mapped to
08's unit plan at cap 4,096 (6,524 units):

| trace | arguments | first calls | units demanded | mutator CPU |
|---|---|---|---|---|
| `list` | `--list` (01's `bench/list`) | 64 | 35 | ~0 s |
| `ep1` | `expr-parser=160 --warmup 0 --runs 1` (01's `bench/ep1`) | 266 | 184 | 0.27 s |
| `all` | all 230 workloads at reduced sizes (`args-all.txt`) | 4,544 | 2,995 | 12.59 s |

`all` is a breadth run: it keeps reaching new code for its whole length, as a compiler moving
through its phases does. It is spike evidence only, not a probe of any rule (M35s).

### 8. The spike: replaying the traces

`sim15.py` replays a trace with this model:

- **Lowering cost per unit:** L(u) = 0.5 ms + 10.5 us/op at -O0; 1.5 ms + 41 us/op at -O2.
- **Link and publish:** K = 0.2 ms.
- **Threads:** one demand thread plus T - 1 speculative threads.

Pause total / exit time from `main`, in seconds:

| run | none | `plan` (12's P0) | P1 | P2 | `refs` | P1 without global edges | eager (model) |
|---|---|---|---|---|---|---|---|
| `all`, -O2, T = 8 | 28.48 / 34.20 | 4.19 / 9.91 | 5.12 / 10.84 | 4.68 / 10.41 | 5.09 / 10.81 | 16.93 / 22.65 | 10.33 |
| `all`, -O2, T = 16 | 28.48 / 34.20 | 2.41 / 8.13 | | | 2.74 / 8.46 | | 8.03 |
| `all`, -O0, T = 8 | 8.09 / 20.68 | 1.18 / 13.77 | 1.32 / 13.91 | 1.21 / 13.80 | 1.23 / 13.82 | 4.66 / 17.26 | 13.87 |
| `ep1`, -O2, T = 8 | 2.25 | 1.60 | 1.57 | 1.34 | 1.01 | 1.62 | |
| `ep1`, -O0, T = 8 | 0.62 | 0.41 | 0.41 | 0.37 | 0.25 | 0.45 | |
| `list`, -O2, T = 8 | 1.19 | 0.91 | 0.76 | 0.60 | 0.69 | 0.83 | |
| `list`, -O0, T = 8 | 0.31 | 0.24 | 0.20 | 0.16 | 0.18 | 0.22 | |

Findings:

- **Without speculation, the breadth run fails an LZ-L-shaped bar** in the model (34.2 s against
  1.10 x 10.33 + 0.25 = 11.6 s). `plan` passes it.
- `plan` is best on breadth. `refs` saves 0.2-0.6 s on short runs at -O2 and costs 0.9 s on
  breadth. This is why `plan` comes first and `refs` must earn its place (M35s).
- Global edges are required for any reference policy.
- Waste: about 9.0 CPU-s on `all` at -O2 for every covering policy. On `ep1`, 12.1 CPU-s for
  `plan` and 5.4 for `refs`.
- Held objects peak below 19 MB.
- The largest exit wait for a complete job is 0.53 s (`plan`, `ep1`, -O2, the 20,647-op unit in
  flight).

**Known biases, all in the optimistic direction** (reviewer R15-19). No model number is an
acceptance criterion; the criteria are measured.

- The fixed cost per unit is low: 08 spike 6 measured about 0.8 ms at -O0 and 1.86 ms at -O2
  before clone and translation.
- Demands during `__eco_init_globals` are replayed as if speculation had already started.
- Eager scales perfectly in the model, where 01 measured 81 % at 24 workers.
- The model assumes no contention.

### 9. A bound for the compiler (back of the envelope, 01 D-8)

With `plan`, after `main` every thread lowers until the whole plan is lowered: thread 0 lowers
demands, the others lower in plan order, and each unit is lowered once. From then on every first
call only links. So lazy exit is at most about M + W / (T - 1) + R, plus the same links eager does.
Eager is M + W / T + L + R. With D-8's numbers (`compiler/self` optimized: M = 3.80 s,
W = 361.2 CPU-s, R about 57 s):

| T | eager (D-8) | LZ-L bar 1.10 x eager + 0.25 | lazy `plan` bound |
|---|---|---|---|
| 8 | 106.4 s | 117.3 s | 3.8 + 51.6 + 57 = 112.4 s |
| 16 | about 83.4 s + L | about 92 s | 3.8 + 24.1 + 57 = 84.9 s |

`compiler/make-hello` optimized (R about 1 s, UNVERIFIED) is tighter: at T = 8 the bound is 56.4 s
against a bar of 55.7 s. That is close to a fail, and it is why SP-2 may raise the cap on 03's
compiler session.

The bound ignores contention (SP-4) and memory (Design 7). Without speculation, D-8 predicts a fail
on both compiler probes. Measuring this is 03's job (owed to a bootstrap, M35s).

### 10. The JIT suite runs its tests in parallel children

`build/test/test` runs the MLIR tests in parallel child processes, one per hardware thread
(`test/ElmE2ETestBase.hpp:99-102`, `:1902-1903`). With speculation, every child gets up to T - 1
more busy threads (Risks).

## Design

### 1. Vocabulary

| term | meaning |
|---|---|
| demand | the first call of a function whose unit is not published (08's `demand`) |
| demand thread | compile thread 0. After `main` it takes only `Demand` and `Publish` items |
| speculative thread | compile threads 1..S after `main` (S in Design 6) |
| speculative job | lowering (stages 1-2) of a unit nobody has called yet, on a speculative thread |
| held | a unit whose `HeldUnit` (object and facts) is kept and not yet linked |
| joined | a demand that found its unit's speculative job running and waited for it |
| speculation-failed | a unit whose speculative job failed (error, diagnostic or absorbed fatal). It is never speculated again and is lowered on its first call |
| exit wait | time from `finishForExit`'s start until no job is in flight |

### 2. The invariant: lower ahead, link on the first call

A speculative job runs stages 1 and 2 and stops. It keeps a `HeldUnit` and never calls
`linkAndPublish`, `EcoJIT::linkObject`, `addSection`, a listener or a slot store. A held unit is
linked by the demand thread, as `Publish` work, on its first call, while the mutator is parked
(08 Design 9 steps 1-10, unchanged). Every link after `main` therefore happens on thread 0, at
normal priority, while the mutator is parked, and every link before `main` happens as in 08. So:

- M33f is unchanged;
- 07, 13 and 14 see the same events at the same moments;
- 08 Design 10 items 1-5 hold;
- a speculative thread never holds `linkMutex_`, the slab mutex, 07's writer lock or ORC's locks.

**Why not link ahead.** Linking ahead would save the link of each held hit, about 0.15 ms (08
spike 1). That is about 0.38 s of 5.09 s of remaining pauses on the spike's breadth run. The costs:

- Every speculated unit would fill the code slab. A full slab would fail a later demand link with
  125 that `off` does not fail, so behaviour would change.
- 07, 13 and 14 would see links while the mutator runs.
- 11 would store never-called units.

Step 9 records the median pause of held hits so a later series can revisit this with a number.

### 3. The scheduler, extended (`EcoUnitScheduler.{h,cpp}`, 08's files)

08's `Work` callback is split into `Lower` and `Publish`, because a held object exists between the
two. The scheduler stays LLVM-free: held results live in the engine, indexed by unit, and the
scheduler only sees their byte counts.

```cpp
// runtime/src/jit/EcoUnitScheduler.h (08's file; 15's additions marked)
namespace eco::jit {
enum class UnitState : uint8_t {
    NotStarted, InProgress, Held /* 15 */, Published, Failed };
enum class WorkKind : uint8_t {
    Demand,        // lower then publish, on the demand thread (before main: any thread)
    Publish,       // 15: publish a held unit, on the demand thread
    Speculative,   // 15: lower and hold, on a speculative thread; lowest priority
};
enum class LowerResult : uint8_t { Lowered, Failed, Cancelled };     // 15
struct LowerOutcome { LowerResult result = LowerResult::Failed; uint64_t heldBytes = 0; };
struct SpeculationOptions {                                          // 15
    SpeculatePolicy policy = SpeculatePolicy::Off;   // resolved (Design 11)
    unsigned speculativeThreads = 0;                 // S (Design 6)
    uint64_t heldBytes = 0;                          // held budget (Design 7)
    // Memory admission (Design 7): may a new speculative job start with `running` jobs running?
    std::function<bool(unsigned running)> admit;
};
class UnitScheduler {
public:
    // Stages 1-2 of `unit`. For `Demand` and `Start`/`Eager` reasons a failure is reported by the
    // callee (08's path) and returns Failed. For `Speculative` the callee reports nothing. `cancel`
    // is non-null only for speculative jobs.
    using Lower = std::function<LowerOutcome(uint32_t unit, uint32_t requester, LowerReason,
                                             const std::atomic<bool> *cancel)>;
    // Stage 3 of a lowered or held unit (08 Design 9 steps 1-9). True on success; on failure the
    // callee reported it (08's path).
    using Publish = std::function<bool(uint32_t unit, uint32_t requester)>;
    UnitScheduler(uint32_t units, unsigned threads, size_t stackBytes, const CompileThreadHooks &,
                  Lower lower, Publish publish, SpeculationOptions speculation = {});
    bool runAll(std::span<const uint32_t> units);        // 08
    void demand(uint32_t unit, uint32_t requester);      // 08, joined semantics below
    void markMainStarted();                              // 08; 15 starts speculation here
    // 15: units speculative threads take before the policy's own order, in this order, once each
    // (11's seeding). Units not NotStarted are skipped.
    void seedSpeculation(std::span<const uint32_t> units);
    LazyTotals totals() const;
    void finishForExit();                                // 08; 15 adds cancellation (Design 9)
    unsigned threads() const;
    // 15: the calling compile thread's job hit an LLVM fatal error (Design 8). If it is a
    // speculative job: mark the unit speculation-failed, finish the item, and never return.
    // Otherwise return.
    void absorbFatalOnThisThread();
};
constexpr unsigned kDefaultJitThreadsCap = 8;   // 15's SP-2 sets the value (step 9); defined only here
}
```

**Per-unit data under the scheduler's mutex:**

- `state[u]`;
- `speculative[u]`: the job in progress is speculative;
- `demanded[u]`: a demand waits for `u`;
- `requester[u]`;
- `specFailed[u]`;
- the cursor `next_` of the `plan` order;
- the seed list.

**Transitions of `demand(u, i)`** (the mutator, under the mutex):

| state found | action | the mutator waits for |
|---|---|---|
| `Published` | return | nothing |
| `NotStarted` | `InProgress`, `demanded`, not speculative; push `Demand{u, i}` | L(u) + link |
| `InProgress`, speculative | `demanded = true`, `requester = i` (joined) | the rest of the job + link |
| `InProgress`, not speculative | wait (a start-up unit before `main`) | 08's wait |
| `Held` | `InProgress`, `demanded`; push `Publish{u, i}` | link |
| `Failed` | wait for ever (08: the reporter ends the process) | |

**End of a speculative job** (its thread, under the mutex):

| result | `demanded` | action |
|---|---|---|
| `Lowered` | no | `Held`; `heldBytes += outcome.heldBytes` |
| `Lowered` | yes | `Held`, then at once `InProgress`; push `Publish{u, requester[u]}` |
| `Failed` | no | `NotStarted`; `specFailed = true` |
| `Failed` | yes | `specFailed = true`; `InProgress` not speculative; push `Demand{u, requester[u]}` |
| `Cancelled` | (never demanded: only at exit) | `NotStarted` |

`Publish{u}` on thread 0 calls `publish(u, requester)`. The engine takes the `HeldUnit` from its
table, calls `linkAndPublish`, and 08's step 10 sets `Published`; the scheduler then subtracts the
held bytes. A `Demand` item calls `lower(u, i, Demand, nullptr)` and then `publish`, which is
exactly 08's `Work`. Before `main`, `runAll` and start-up demands use the same pair on any thread.

**Who takes what.** Before `markMainStarted` every thread takes `Demand` items (08). After it,
thread 0 takes `Publish` and `Demand` items, in that priority, and nothing else. Threads 1..S take
speculative work only. Threads above S (an explicit `--jit-threads` larger than the CPUs, Design 6)
then idle.

A speculative thread picks its next unit (under the mutex):

1. the seed list, front first;
2. otherwise the policy's order: `plan` advances `next_` over unit ids and takes the first unit
   that is `NotStarted` and not `specFailed`; `refs` uses its heap (Design 5);
3. it takes the unit only if `heldBytes < speculation.heldBytes` and `admit(running)`. Otherwise it
   waits on the condition variable with a 50 ms timeout and tries again.

The taken unit becomes `InProgress`, speculative.

**A unit is lowered at most once, except a speculation-failed unit,** which is lowered once more
on demand. Every lowering starts from `NotStarted` under the mutex. A demand never queues behind
speculative work on another unit: thread 0 never runs speculative work, and the mutator is parked
while thread 0 works.

**`inFlight`** counts items taken and not finished, speculative jobs included. 08's
`finishForExit` waits for it (Design 9).

**Race test.** `scheduler_race.cpp` (08 step 8.2) gains a speculative mode (step 3), with fake
`Lower` and `Publish`:

- `Lower` sleeps 0-50 us; it returns `Failed` for 2 % of speculative calls (seeded random) and
  `Cancelled` when the flag is set;
- `Publish` writes the unit's slots with release stores;
- one demanding thread demands random units and reads the slots with acquire loads;
- 2, 3 and 8 compile threads, `plan` policy, the held budget at 1 or 4 units, seeds;
- `finishForExit` at random points from another thread.

It asserts:

- each unit is lowered at most once, or twice when its speculative lowering failed;
- every demanded unit is published;
- `heldBytes` never goes negative;
- no ThreadSanitizer report.

### 4. The engine side (`EcoLazyEngine.{h,cpp}`, 08's files)

```cpp
// runtime/src/jit/EcoLazyEngine.h (additions)
namespace eco::jit {
// A lowered unit kept until its first call links it. 11 adds its cache key and hit flag here.
struct HeldUnit {
    LoweredUnit lowered;
    std::string diagnostics;   // buffered warnings and remarks (Design 8), printed when published
    uint64_t bytes = 0;        // object + bodies + externalNames + diagnostics
};
// On a compile thread inside a job: why the unit is being made. Set before unitBegins is called;
// reset after unitEnds. LowerReason::Start otherwise.
LowerReason currentLoweringReason();
// For hosts' LLVM fatal-error and bad-alloc handlers (Design 8): never returns when the calling
// thread runs a speculative job; returns otherwise.
void absorbSpeculativeFatal(const char *reason);
// Installs LLVM fatal-error and bad-alloc handlers (once per process) that call
// absorbSpeculativeFatal, then print "<prefix>cannot lower or link <function>: LLVM error:
// <reason>" (or "<prefix>LLVM error: <reason>" off a compile thread), flush stdio and _Exit(125).
// For EcoRunner and ecoc; eco-run installs its own (03).
void installDefaultFatalHandlers(llvm::StringRef prefix);
struct LazyEngineOptions {   // 08's; 15 adds
    // ...
    SpeculatePolicy speculate = SpeculatePolicy::Default;  // resolved in loadProgram
    uint64_t speculationHeldBytes = 0;                     // 0: kDefaultSpeculationHeldBytes
};
class LazyEngine {           // 08's; 15 adds
public:
    // Stages 1-2 for a speculative job: buildUnitModule, lowerUnitModule with `cancel`, the
    // diagnostics buffer. 11 inserts its lookup between the stages (11 Design 1, "produce").
    llvm::Expected<HeldUnit> produceHeld(uint32_t unit, const std::atomic<bool> *cancel);
    // Stage 3 of a held unit on the demand thread: print its diagnostics, linkAndPublish. 11 calls
    // cache.linked with the held key after success.
    llvm::Error publishHeld(uint32_t unit, HeldUnit held);
    void seedSpeculation(std::span<const uint32_t> units);   // forwards to the scheduler
};
}
```

**The engine's `Lower` callback** (speculative reason):

1. Set `currentLoweringReason()` and `currentLoweringFunction()` to the head, then call
   `hooks.unitBegins(head)`, in that order (M35h).
2. `produceHeld(u, cancel)`.
3. On success: store the result in `held_[u]` (a `std::vector<std::optional<HeldUnit>>`). The slot
   is written only by the thread running the job, before it takes the scheduler's mutex to report
   `Lowered`. The demand thread reads it only after seeing `Held` under the mutex.
4. Write the unit log's `spec` row.
5. Call `hooks.unitEnds()`, reset the reason, and return the outcome.

For `Demand`, `Start` and `Eager` reasons the callback is 08's stages 1-2, with the result kept in
`held_[u]` until `Publish` takes it, so both paths share one table.

**The engine's `Publish` callback:** `publishHeld(u, std::move(*held_[u]))` and then 08's step 9
recording. On a link failure, 08's failure path applies (M33g, 125). A link failure of a held unit
is a link failure of that unit, as on demand: the object is the same bytes.

### 5. Policies

| policy | built in | what speculative threads take | when it wins (Current state 8) |
|---|---|---|---|
| `off` | step 4 | nothing | the control |
| `plan` | step 4 | every unit not yet started, in unit id order (08's plan order: the roots' DFS, then by name) | breadth runs; it bounds lazy at about eager (Current state 9) |
| `refs` | step 10, conditional | the units the called units refer to, nearest the latest demand first | short runs in the model |

**`refs`** (built only in step 10, deleted in step 11 unless SP-1 keeps it):

- `eco::buildUnitRefs(module, plan)` (new, in `EcoUnitPlan.cpp`) returns per unit the ascending
  unit ids its members call, take the address of, or name through global initialisers,
  transitively through globals. This is 08 Design 18's `refs` definition; 08's unit log calls the
  same function (one builder). The data unit is never a source.
- `UnitScheduler::noteReferences(uint32_t anchor, uint32_t unit, std::span<const uint32_t> refs)`
  (new) pushes `{anchor, depth, unit}` entries into a binary heap. The order is `anchor` descending
  (the ordinal of the demand that published the source unit), then depth ascending, then unit id.
- The engine calls it when a unit is published (depth 1, anchor = that demand's ordinal) and when a
  speculative job ends `Held` (anchor kept, depth + 1). Start units have anchor 0.
- Seeds sit above every anchor.
- The graph is built on thread 1 at `markMainStarted`, so it costs the time to `main` nothing.
  Until it exists, `refs` takes nothing.

### 6. Threads

- **Total T.** `--jit-threads=0` (automatic) resolves to `min(Elm::gc::availableCpus(),
  kDefaultJitThreadsCap)`, at least 1. That is 08's rule with `availableCpus()` in place of
  `hardware_concurrency()` (step 4 edits 08's loader), because the quota is what the process may
  use. The cap stays 8 until SP-2 sets it (M35f).
- **Speculative threads S** = `speculativeThreadCount(T, lazy, policy) = (lazy && policy != Off) ?
  min(T - 1, availableCpus() - 1) : 0`. One CPU is left for the mutator even with an explicit
  `--jit-threads` above the quota. `--verbose` (03) says `eco-run: speculate: off (one compile
  thread)` when S = 0 because T = 1.
- **Roles.** Before `main` every thread serves start-up work at normal priority (08). From
  `markMainStarted`, thread 0 is the demand thread and threads 1..S speculate.
- **Priority.** A speculative thread calls `setSpeculativePriority()` once, before its first
  speculative job. On Linux that is `setpriority(PRIO_PROCESS, gettid(), kSpeculativeNice)` with
  `kSpeculativeNice = 10`, as the markers do. It never needs to go back: it never takes demand or
  publish work.
  - A joined demand waits at nice 10 for the rest of one job. This is accepted, and SP-4 measures
    the cost.
  - `SCHED_IDLE` was rejected: it can starve for a long time on a busy machine, and a joined demand
    would wait for it.
- **Hooks.** 13's shape is unchanged (M35h): `unitBegins(const char *rootFunction)`,
  `unitEnds()`. A hook reads `currentLoweringReason()`, which is set before `unitBegins`.
- **MLIR's thread pool.** The engine's `MLIRContext` runs the pipeline with threading before
  `main`, so its pool threads are created at normal priority by the loading thread. Whether stages
  1-2 use the pool is UNVERIFIED (step 4 checks with a breakpoint count on
  `llvm::StdThreadPool::grow`). If they do, the pool threads keep normal priority.
- **08's extraction-mutex fallback.** If 08 adopted the fallback of its Risks row 5, "extract units
  under one mutex", step 4 makes a speculative job take that mutex with `try_lock` and retry after
  100 us. A demand then never waits for a nice-10 holder's whole extraction.

### 7. Memory

| item | bound |
|---|---|
| held results | `speculationHeldBytes`, default `kDefaultSpeculationHeldBytes` = 256 MiB (12's b5). Counted over the whole `HeldUnit`. The check precedes a job, so the real peak is at most the budget plus S x the largest `HeldUnit` |
| concurrent speculative jobs | admission (below) |
| code slab, stack map sections | unchanged: only called units are linked |
| MLIR context growth | every unit is cloned at most once (twice for a speculation-failed one), as in `--eager` |

**Admission.** A speculative job starts only if

`availableMemoryBytes() >= kSpeculationMemoryFloor + (running + 1) x kSpeculativeJobBytes`

where `running` is the number of speculative jobs in progress.

- `availableMemoryBytes()` (new, Linux) is the minimum of:
  - `MemAvailable` from `/proc/meminfo`;
  - when `/sys/fs/cgroup/memory.max` holds a number, `memory.max - memory.current`.

  It is read at most every 100 ms; the cached value is shared under the scheduler's mutex.
- `kSpeculationMemoryFloor` = 1 GiB.
- `kSpeculativeJobBytes` = 256 MiB, provisional. Step 9 measures the peak RSS of `ecoc-eager` at
  T = 8 and T = 1 on Bench -O2 and sets the constant to the next power of two above
  2 x (RSS(8) - RSS(1)) / 7. The factor 2 allows for the compiler's larger units.

So a run never adds a speculative job when the machine or the cgroup has less than a gigabyte to
spare. Speculation stops before it can push a run that `off` completes into OOM.

Total lowering CPU never exceeds `--eager`'s plus the speculation-failed units. Each unit is
lowered at most once otherwise.

### 8. Failures and diagnostics (M35s)

| what happens in a speculative job | result |
|---|---|
| an `llvm::Error` from stages 1-2, an MLIR or LLVM error diagnostic, 04's per-unit check (it runs in `Publish`, so it is not speculative) | `LowerResult::Failed`; nothing printed; the unit becomes speculation-failed and is lowered again on its first call on thread 0, where a failure is M33g's (one line, 125) |
| an LLVM `report_fatal_error` or bad-alloc report | the host's handler calls `absorbSpeculativeFatal(reason)` first (below) |
| a crash (signal) | the process ends as it would in `--eager` (13's crash report names the unit and "speculative" from `currentLoweringReason()`) |

**`absorbSpeculativeFatal(reason)`**, on a compile thread whose `currentLoweringReason()` is
`Speculative`:

1. Write the unit log's `spec` row with `fatal`.
2. Call `scheduler.absorbFatalOnThisThread()`. Under the mutex it:
   - marks the unit speculation-failed and `NotStarted`, or, if a demand waits for it, queues
     `Demand` for thread 0;
   - adds 1 to `specFatal` and subtracts the job from `inFlight` and from the running count;
   - marks the thread parked;
   - notifies.
3. Park for ever: `for (;;) ::pause();`. The handler never returns, as LLVM requires.

On any other thread, `absorbSpeculativeFatal` returns and the host continues with its own path.

- **Parked threads.** A parked thread holds its leaked `LLVMContext` and stack and takes no further
  work. `~UnitScheduler` detaches parked threads instead of joining them. No `threadEnding` hook
  runs for them. The scheduler loses one speculative thread per absorbed fatal.
- **Risk.** A fatal error inside stage 1 (MLIR) could leave a lock of the shared `MLIRContext`
  held, and a later demand could then block. This is the reviewer's residual risk; Risks row 6
  covers it.
- **UNVERIFIED:** LLVM's `report_fatal_error` releases its handler mutex before calling the
  handler. If it does not, a second fatal error on another thread would block instead of ending
  the process. `JitSpec/FatalParks` measures that a later fatal on demand still ends with 125.

**Hosts.** Step 6 makes 08's hosts call `installDefaultFatalHandlers` (`EcoRunner` with
`"EcoRunner: "`, `ecoc -emit=jit` with `"eco-run: "`). Today they have none, and LLVM's default
calls `exit(1)` from the failing thread: a compile thread would run static destructors under a
live mutator. After this plan no compile thread calls `exit`. 03 installs its own handlers and
must call `absorbSpeculativeFatal` before any output or exit (13's slot note
`noteCrashReporterParked` may come before it; Requirements).

**Diagnostics are buffered.** The engine's per-unit `LLVMContext` handler, and the MLIR handler's
routing for the calling thread's unit, append every non-error diagnostic (warnings, remarks) to
`HeldUnit::diagnostics`. That applies to demand jobs too, so the behaviour is uniform. `Publish`
writes them to stderr just before the link. A unit never linked prints nothing, so speculation
adds no stderr output.

### 9. Exit: stop speculation before `exit`

**`finishForExit()` (08's, extended):**

1. Under the mutex: if already finished, return. Set `closing_`, clear the seed list and the
   `refs` heap, stop the `plan` cursor, set `cancel_` (a `std::atomic<bool>` passed to every
   speculative `Lower`), notify all.
2. Wait until `inFlight == 0`. Demand and publish items cannot be in flight: the caller is the
   mutator, or runs after it returned.
3. Record `exitWaitNs` and the unit log's `exit` row. Mark finished.

After it, compile threads stay blocked on the scheduler's condition variable: none returns from
its loop or runs `threadEnding` until `~UnitScheduler` sets `shutdown_` and joins them. So no
compile thread exits, and no `thread_local` destructor runs, while `std::exit` destroys statics.
This is 08's "no compile thread takes an item" made explicit for speculative threads.

**Cancellation points** of a speculative job (`cancel` non-null):

| point | where |
|---|---|
| before stage 1, after stage 1 | the engine's `Lower` |
| before translation, after translation | `lowerUnitModule` |
| before RS4GC, before the optimiser, before emission, **after emission** | `runEcoBackend`'s single-object tail, `job.cancel` |
| inside the optimiser | `registerShouldRunOptionalPassCallback` in `runEcoModuleOpt` and `runNoInlineFunctionPipeline` returns false once `*cancel` is set (folded into the existing callback at `:579-581`) |

The check after emission discards the object. So a cancelled job never yields a kept object,
whatever the optimiser skipped. A job that is not cancelled runs exactly the passes a demand job
runs: the callback returns true while the flag is clear. No `OptPassGate` is installed, so code
generation is identical for every job (reviewer R15-8). The worst wait is therefore one emission
stage of the largest unit in flight. SP-3 measures it.

**Every exit path calls `finishForExit()` before destructors run:**

| path | how |
|---|---|
| the guest returns in `eco-run` | 03's `finishRun` (N5) |
| the guest returns in `EcoRunner`, `ecoc` | 08: `finishForExit` after `runProgram`; `~LazyEngine` calls it again (idempotent) |
| `System.exit` | `eco_run_before_exit_hook()` before `std::fflush(nullptr)` (`System.cpp:295`), not in the embed branch |
| `eco_terminate_process` (crashes, `Debug.todo`) | `eco_run_before_exit_hook()` as its first statement (`RuntimeExports.cpp:3246`), every platform |
| late failures, fatal handlers | `_Exit(125)`: no destructors run |

```cpp
// runtime/src/allocator/RuntimeExports.h (new, beside eco_terminate_process; skipped if 08 step 11
// added them, M35g)
// Sets the function the runtime calls on the calling thread right before it ends the process with
// std::exit (eco_terminate_process, System.exit), before any flush, atexit handler or static
// destructor. One hook per process; null clears it. Atomic.
void eco_set_before_exit_hook(void (*hook)(void));
// Calls the hook once per process; later calls, and calls with no hook, do nothing.
void eco_run_before_exit_hook(void);
```

`LazyEngine::start` sets the hook to a static function that calls `running()->finishForExit()` when
`running()` is not null. `~LazyEngine` clears it. AOT executables never set it: one acquire load and
a branch on two exit paths, with no object or behaviour change (M33j).

Waiting in the hook is safe:

- The mutator, inside `finishForExit`, holds no runtime lock and allocates nothing.
- The markers never wait for it (08 Design 10 item 4).
- A speculative job takes only the scheduler's mutex (briefly), MLIR's and LLVM's internal locks
  and `malloc`'s. None of these is held by the mutator at an exit call.

### 10. GC, M33e and locks, re-checked (08 Design 10 item 6)

08 Design 10 items 1-5 hold: speculative jobs run the same stages 1-2 code, which never calls the
allocator and never reaches a safepoint. Item 5's lock list for speculative threads is smaller
than 08's: no link lock, no slab, no ORC, no `__register_frame`, no 07 writer lock (Design 2).

Item 6 is replaced. **Links and publications happen only before `main` or while the mutator is
parked; speculative lowering may run at any time.** 08 used item 6 for the fork rule of HEAP_100
only. No production path forks (SYS_007; `posix_spawn`, `Spawn.cpp:685`), so no child ever runs
with a compile thread's locks held. HEAP_102's text changes accordingly (Invariants).

Speculative threads compete with the background markers for CPUs.
`CONC_MARK_ASSIST_LAG` (`AllocatorCommon.hpp:324-325`) makes mutator assists depend on marker
progress. Acceptance 9 checks that major GC counts are unchanged.

### 11. Switches, the default and the rules

| setting | effect | changes objects? |
|---|---|---|
| `--speculate=off\|plan[\|refs]` (03, `eco-run`) | the policy; the last occurrence wins | no (run-only) |
| `ECO_RUN_SPECULATE=off\|plan[\|refs]` | the policy when no option gives one. Any other value is a start-up error `ECO_RUN_SPECULATE: expected off or plan, got '<v>'` (`off, plan or refs` while `refs` exists): 125 in `eco-run`, `Failed to create execution engine: ...` in `EcoRunner` | no; `ECO_RUN_*` (M23), outside 11's key |
| `ECO_RUNNER_FLAGS=--speculate=<p>`, `EcoRunner::Options::speculate`, `ecoc-lazy`'s `--eco-run-flags` | the same for the test hosts and 01's engines | no |
| `--eager`, `ECO_JIT_EAGER=1`, the platform rule (M33c) | speculation off | no |
| `--jit-threads=1`, or one available CPU | speculation off | no |

`resolveSpeculatePolicy(requested, lazy, threads, error)`:

1. `requested` if it is not `Default`;
2. else `ECO_RUN_SPECULATE` if set;
3. else `kDefaultSpeculatePolicy`;
4. then `Off` if not lazy or S = 0.

**Forced aggressive** (Tests, 06): `--speculate=plan` with `--jit-threads` at the CPU count
speculates every unit from `main` on; with `ECO_JIT_UNIT_MAX_OPS=0` every function is its own unit.
These are ordinary product settings, not test hooks (M8).

**The rules.** Defined here, computed by 01's `compare.py rules` (M35a, M35r; step 8 extends it).
The objective is stated: **LZ-L first, then short-run time.** Sessions are 01's `startup.py` with
engines `ecoc-lazy,ecoc-eager` before 03 (Bench, step 9) and `eco-run,eco-run-eager` in 03 (the
compiler).

- **SP-1 (policy).** Inputs: one session per policy p in {`off`, `plan`, `refs` if built}, run with
  `--eco-run-flags=--speculate=<p>`, both modes. For each p other than `off`:
  - (a) every row's status and `out_sha256` equal the `off` row's of the same probe and mode.
    Bench's `out_sha256` hashes only the workload, size and check columns of its table (step 8),
    because Bench prints its timings (`Bench.elm:620`; 01:245).
  - (b) 01's LZ-L PASS for p's lazy rows against the eager rows. Bench: `bench/ep1`, `bench/bt`,
    `bench/ep`. Compiler: `compiler/self` (M35r); `compiler/make-hello`'s LZ-L is reported, not
    used.
  - (c) on the short probes, `exit_s(p) <= 1.05 x exit_s(off) + 0.05 s`. Bench: `hello/run`,
    `bench/list`. Compiler: `compiler/version`, `compiler/help`.

  Let Q(p) be the sum of `exit_s` over both modes and the short and work-small probes (Bench:
  `hello/run`, `bench/list`, `bench/ep1`; compiler: `compiler/version`, `compiler/help`). The
  verdict:
  1. if only one policy passes (a)-(c), it;
  2. if both pass, `refs` iff Q(refs) <= 0.97 x Q(plan), else `plan`;
  3. if neither passes (b) but `plan` passes (a) and (c), `plan`, and the stop rule applies;
  4. a policy failing (a) is a bug: stop and report.
- **SP-2 (thread cap).** Default policy, optimized mode. One session per T in {8, 16, 24} (each at
  most `availableCpus()`) with `--eco-run-flags=--jit-threads=<T>`. E(T) is the sum of `exit_s`
  over the work probes (Bench: `bench/ep1`, `bench/bt`, `bench/ep`; compiler: `compiler/self`).
  The cap is the smallest T with E(T) <= 1.05 x the smallest E and peak `run_rss_kb` <= 1.5 x
  T = 8's. It is written into `kDefaultJitThreadsCap`.
- **SP-3 (exit wait).** The longest `exit_wait_s` over the rows of the **chosen default policy**
  is at most 0.5 s. On FAIL, Risks row 1's fallback applies.
- **SP-4 (demand slowdown).** From the unit logs of SP-1's sessions, optimized, on `bench/ep1` and
  `bench/ep` (compiler: `compiler/self`): μ(p) = Σ(`lowered_s - start_s`) / Σ ops over `call:` rows
  with `spec` = `none`, ops from `plan.csv`. **PASS** if μ(default) <= 1.25 x μ(off). On FAIL,
  S becomes `max(1, (T - 1) / 2)` and SP-4 is measured once more.

**Why these numbers:**

- 1.05 and 0.05 s are the user's 5 % flag (memory `wall-time-tolerance`) plus a fixed allowance
  for sub-second probes.
- 0.97 asks `refs` to beat `plan` by more than twice 01's start-up noise (1.3 %) before its code is
  kept.
- 1.5 x RSS for up to three times the threads allows each added thread at most a quarter of the
  T = 8 footprint.
- 0.5 s is the longest wait a short probe can absorb under LZ-S's Bench bar (0.80 x eager) in the
  spike's numbers.
- 1.25 for SP-4 is the threshold above which the demand thread is materially slowed by contention
  (caches, memory bandwidth, shared locks). Below it, the measured noise of per-op times over a
  few hundred units dominates.

### 12. The unit log, extended (08 Design 18's extension rules)

- `events.csv` first line gains ` speculate=<off|plan|refs> spec_threads=<S>`. The column `spec`
  is appended after `cache` on the header and every row:
  - `call:<i>` rows: `none` (lowered on demand), `held` (the speculative job's `start_s` and
    `lowered_s`), `joined`, or `failed` (lowered on demand after a speculative failure);
  - new `spec` rows, one per speculative job, written by its thread when the job ends:
    - `unit`, `trigger` `spec`, `requester_tid` empty;
    - `request_s` = when it was taken, `start_s`, `lowered_s`;
    - `published_s` and `released_s` empty;
    - `thread`, `object_bytes` (0 unless held), `cache` (`none` until 11);
    - `spec` one of `held`, `failed`, `fatal`, `cancelled`;
  - a new `exit` row, written by `finishForExit` when speculation was on:
    - `unit` -4, `trigger` `exit`;
    - `requester_tid` the calling thread, `request_s` its start, `released_s` its end;
    - `thread` the number of jobs it waited for, `object_bytes` the held bytes dropped,
      `spec` `exit`;
  - `main`, `start` and `eager` rows have `spec` = `none`.
- `objects.csv` gains a column `sha256`: the first 16 hex digits of the SHA-256 of the object
  buffer, for every linked unit and the data unit. Acceptance 4 reads it. The hash is computed only
  when the log is on.

### 13. Totals and the lowering report

`LazyTotals` gains these fields. The names are those 01 and 03 already use:

```cpp
uint8_t  policy = 0;          // 0 off, 1 plan, 2 refs (resolved)
uint16_t specThreads = 0;     // S
uint32_t specLowered = 0;     // speculative jobs that produced a held unit
uint32_t specUsed = 0;        // of those, published on a first call (held or joined)
uint32_t specFailed = 0;      // speculative jobs that failed (recoverable)
uint32_t specFatal = 0;       // speculative jobs that hit an LLVM fatal error (absorbed)
uint32_t specCancelled = 0;   // stopped at exit
uint64_t specNs = 0;          // lowering work of speculative jobs, summed over threads
uint64_t specUnusedNs = 0;    // the part of specNs for held units not published when read
uint64_t heldPeakBytes = 0;
uint64_t exitWaitNs = 0;
```

08's counts keep their meaning for published units: `unitsLowered`, `opsLoweredAfterMain` and
`unitTime` count every published unit, speculated or not. `pauses` and `pauseTotal` count every
wait in the resolver.

The five report rows are reserved by 01 (01:183-188) and printed by 03 (03:545-549):
`eco-run: speculation`, `eco-run: speculative units lowered`, `eco-run: speculative units used`,
`eco-run: speculative units unused`, `eco-run: speculation exit wait`.

### 14. The cache (11, later): hooks this plan provides

11 lands after 15. Its `produce` sequence (11 Design 1) maps onto this plan as follows:

- **A speculative job calls `LazyEngine::produceHeld`.** That is the one place 11 inserts its
  lookup, between `buildUnitModule` and `lowerUnitModule`, with `why = Speculative`. A hit that
  passes 11's facts and pre-link check becomes a `HeldUnit` without lowering. A miss is lowered
  and held.
- **`HeldUnit` keeps the cache key.** 11 adds its `UnitCacheKey` and hit flag to the struct, so
  the store after the link uses the key computed at lookup time.
- **The store happens only after the link.** `LazyEngine::publishHeld` runs `linkAndPublish` on
  thread 0. 11 calls `cache.linked(key, why, copy)` there only after success, and 11's load-failure
  rule applies to a held hit whose link fails. A unit speculated but never called is never linked,
  hence never stored.
- **The spec row's `cache` column** says `hit` or `miss`.
- **Links always happen on the demand thread.** 11's text "or the speculative thread a demand
  joined" no longer applies (Requirements, 11).
- **Seeding:** `LazyEngine::seedSpeculation(units)` puts units ahead of the policy's order. It
  replaces `SpeculationQueue::push(SpeculationKey{UINT32_MAX, 0, u}, ticket)` and the `Queued`
  state, which this plan no longer has.
- **The cancel flag** is a separate parameter of `lowerUnitModule`, never a field of
  `UnitRequest`, so 11's field-counted key is unchanged.

### 15. Alternatives considered

| alternative | why it lost |
|---|---|
| link ahead, publish on first call | Design 2 |
| a speculative thread links a joined unit itself | it would hold `linkMutex_` at nice 10 (inversion), and a fatal error there would park the link lock; the hand-over costs one wake-up |
| keep a speculative failure and report it on first call (the draft) | M35s: the unit is lowered again on demand, so the behaviour is `off`'s exactly |
| `refs` as the default from the start | M35s; the model's gain is 0.2-0.6 s on short runs, and its loss 0.9 s on breadth |
| 12's P1, P2, depth limits, plan-order fill | Current state 8: none better than `plan` or `refs` |
| an `OptPassGate` to stop emission early | gates every codegen pass for every job and needs UNVERIFIED LLVM behaviour; a check after emission is enough |
| a size cap on speculated units | costs 0.8-1.5 s on breadth in the model; only the SP-3 fallback |
| stopping speculation only in an `atexit` handler | Current state 2 |
| `SCHED_IDLE` | Design 6 |
| a `bench/all` breadth probe in 01's harness | M35s: no invented probes as gates; the spike keeps it as evidence |

### 16. Platforms

Speculation runs where lazy mode runs: Linux x86-64, glibc and static musl (M33c). `setpriority`
on a thread id, `/proc/meminfo` and cgroup v2 files are available in both C libraries. On macOS and
Windows the policy resolves to `Off`, and 03 prints `eco-run: speculate: off (platform)` (03's
wording). When the Mac step of 08 makes lazy the default there, that step decides the priority
call (`setpriority(PRIO_DARWIN_THREAD, 0, PRIO_DARWIN_BG)`, UNVERIFIED) and the memory reading.

## Implementation steps

Common setup:

```sh
mkdir -p /tmp/eco-jit-15; cd /tmp/eco-jit-15; ulimit -c 0
B=/work/build; C=$B/runtime/src/codegen; T=$B/test
```

Each build is `cmake --build $B --target <t> 2>&1 | tee <file>`. Each test command runs once, into
a file. "The suites" means 08's: `$T/test --filter elm`, `$T/test --filter codegen` and
`$T/stress-test`, each once (build `test stress-test` by name). After every step the tree builds
and the suites have step 0's totals. The full gate and `ECO_HEAP_VALIDATE` run only at the end,
on the user's go. New test sources go into `add_executable(test ...)` (`test/CMakeLists.txt:121`
onward), with a `register...Tests` call in `test/main.cpp` beside the others (`:678` onward).

### Step 0: baselines

1. AOT object hashes: repeat 08 step 0.1 (`Bench.mlir`, `HttpEcho.mlir`, -O0 and -O2, both
   worlds) into `aot-before.txt`.
2. The suites, with `/usr/bin/time -f "%e %M"` on `--filter elm` (wall `T0`); totals in
   `NOTES.txt`. `lscpu` and `cat /sys/fs/cgroup/cpu.max /sys/fs/cgroup/memory.max` into NOTES.txt.
3. 01's session `startup.py --programs=hello,bench
   --probes=hello/run,bench/list,bench/ep1,bench/bt,bench/ep --modes=dev,optimized
   --engines=ecoc-lazy,ecoc-eager s15-pre`. This is 08's state with no speculation. `compare.py
   rules --lazy-engine=ecoc-lazy --eager-engine=ecoc-eager --startup=s15-pre` prints LZ-S and LZ-L.

### Step 1: the before-exit hook

Skip this step if 08's step 11 added the hook (M35g); then only check it.

Files: `runtime/src/allocator/RuntimeExports.{h,cpp}`,
`system-kernel-cpp/src/eco-system/System/System.cpp`, new `test/jit/BeforeExitHookTest.cpp`.

1. Declare the two functions of Design 9 in `RuntimeExports.h`. In `RuntimeExports.cpp`:

   ```cpp
   namespace { std::atomic<void (*)(void)> gBeforeExitHook{nullptr};
               std::atomic<bool> gBeforeExitRan{false}; }
   extern "C" void eco_set_before_exit_hook(void (*hook)(void)) {
       gBeforeExitHook.store(hook, std::memory_order_release);
   }
   extern "C" void eco_run_before_exit_hook(void) {
       if (gBeforeExitRan.exchange(true, std::memory_order_acq_rel)) return;
       if (auto *h = gBeforeExitHook.load(std::memory_order_acquire)) h();
   }
   ```

2. `eco_run_before_exit_hook();` as the first statement of `eco_terminate_process`
   (`RuntimeExports.cpp:3246`), and in `systemExitWithCodeBody` before `std::fflush(nullptr);`
   (`System.cpp:295`).

Check: build `eco-boot-native ecoc EcoRunner test`. AOT hashes equal. `$T/test --filter
BeforeExitHook` passes; it runs in process and never calls an exit function. The suites.

### Step 2: cancellation in lowering

Files: `runtime/src/codegen/EcoBackend.{h,cpp}`, `EcoObjectLowering.h`, `EcoUnitLowering.{h,cpp}`
(08's).

1. `EcoBackendJob::cancel` (`const std::atomic<bool> *`, default null). In the single-object tail
   (`EcoBackend.cpp:5617-5640`), check it before RS4GC, before `optimizePartitionModule`, before
   `emitObjectFile` and after it. When set: clear the object buffer and return
   `llvm::make_error<eco::LoweringCancelled>()`.
2. `optimizePartitionModule`, `runEcoModuleOpt` and `runNoInlineFunctionPipeline` gain a last
   parameter `const std::atomic<bool> *cancel = nullptr`. Each registers:

   ```cpp
   pic.registerShouldRunOptionalPassCallback([cancel](StringRef pass, IRUnitRef) {
       if (cancel && cancel->load(std::memory_order_relaxed)) return false;
       return pass != "CalledValuePropagationPass";   // runEcoModuleOpt only (today's filter)
   });
   ```

   AOT passes null (`:761` and the tail), so its behaviour is unchanged.
3. `EcoObjectLowering.h`: `class LoweringCancelled : public llvm::ErrorInfo<LoweringCancelled>`
   (message `lowering cancelled at exit`).
4. `eco::lowerUnitModule(unitModule, request, const std::atomic<bool> *cancel = nullptr)`: checks
   before and after translation and sets `job.cancel`. `UnitRequest` is unchanged.

Check: build. AOT hashes equal. `$T/test --filter JitLazy` (08's) passes. `$T/test --filter
JitSpec/CancelStopsLowering` passes (the file is created here with this one test). The suites.

### Step 3: the scheduler

Files: `runtime/src/jit/EcoJITTypes.h` (`SpeculatePolicy`, `LowerReason`, name and parse
helpers); `runtime/src/jit/EcoUnitScheduler.{h,cpp}` (Design 3); `test/jit/UnitSchedulerTest.cpp`
and `test/jit-scheduler-tsan/scheduler_race.cpp` (08's, extended).

1. Design 3: the `Lower`/`Publish` split (08's `Work` becomes `lower` then `publish`; 08's tests
   adapt their fakes), `Held`, the item kinds, thread roles, the `plan` cursor, seeds, the held
   budget, `admit`, `absorbFatalOnThisThread`, parked-thread detach, `finishForExit` with
   `cancel_`, threads blocked until `shutdown_`.
2. The race driver's speculative mode (Design 3, "Race test").

Check:

- `$T/test --filter UnitScheduler` passes, with 08's rows and these new rows:
  - a held unit's demand publishes without lowering;
  - a joined demand waits and the unit is lowered once;
  - a failed speculative unit is lowered once more on demand;
  - the budget stops speculation at the cap;
  - `admit` false stops it;
  - seeds come first;
  - `finishForExit` returns after a cancelled job and the threads are still alive.
- `cmake --build $B --target jit-scheduler-tsan && $B/test/jit-scheduler-tsan/jit-scheduler-tsan
  2>&1 | tee s3-tsan.txt` prints `ok` and no `WARNING: ThreadSanitizer`.
- The suites (no speculation yet: the engine passes `SpeculationOptions{}`).

### Step 4: the engine; speculation on (`plan`)

Files: new `runtime/src/jit/EcoSpeculation.{h,cpp}`; `EcoLazyEngine.{h,cpp}`,
`EcoProgramLoader.{h,cpp}` (08's); `CMakeLists` entries into `EcoProgramLoader`; new
`test/jit/JitSpeculationTest.cpp` rows; new `test/jit/gen_many_units.py` and the generated
`test/jit/many_units_2000.mlir` (checked in).

1. `HeldUnit`, `held_`, the `Lower` and `Publish` callbacks (Design 4), `produceHeld`,
   `publishHeld`, `seedSpeculation`, `currentLoweringReason()` (set before `unitBegins`), the
   diagnostics buffer (Design 8), the before-exit hook set and cleared (Design 9), `LazyTotals`
   (Design 13), the unit log (Design 12).
2. `EcoSpeculation.cpp`: the constants, `resolveSpeculatePolicy`, `speculativeThreadCount`,
   `availableMemoryBytes`, `setSpeculativePriority`.
3. Loader: T from `availableCpus()` (Design 6), `LazyEngineOptions::speculate` resolved with
   `kDefaultSpeculatePolicy = Plan`.
4. If 08 adopted its extraction mutex (Design 6), the speculative `try_lock`.
5. Check whether stages 1-2 use MLIR's thread pool: a `gdb -batch` breakpoint count on
   `llvm::StdThreadPool::grow` during a lazy Bench run after `main`. Record it in NOTES.txt.

Check:

- `$T/test --filter JitSpec` (rows `HeldHit`, `Joined`, `Budget`, `Priority`, `Off`,
  `ExitCancels`, `SameBytes`, `FailureUncalled`, `Admission`, `Seeds`) passes.
- `$T/test --filter JitLazy` passes.
- **The suites, with speculation on by default.**
- `ECO_RUN_SPECULATE=off $T/test --filter elm` once.

### Step 5: options and flags

Files: `EcoProgramLoader.{h,cpp}`, `runtime/src/codegen/EcoRunner.{hpp,cpp}`; new fixture
`test/codegen/jit_spec_flags_bad.mlir`.

1. `LoadOptions::speculate` (default `Default`). `loadProgram` resolves it; a bad
   `ECO_RUN_SPECULATE` fails at `LoweringStage::Pipeline`.
2. `applyLoadFlags` accepts `--speculate=off|plan`, with the error `--speculate expects off or
   plan`.
3. `EcoRunner::Options::speculate`, passed through.

Check: the fixture passes. `ECO_RUNNER_FLAGS=--speculate=plan $T/test --filter JitLazy` passes. The
suites.

### Step 6: fatal handlers in 08's hosts (M29: 15's step in 08's code)

Files: `EcoLazyEngine.cpp` (`absorbSpeculativeFatal`, `installDefaultFatalHandlers`),
`EcoRunner.cpp` (`Impl::run` calls `installDefaultFatalHandlers("EcoRunner: ")` once per process,
`std::call_once`), `ecoc.cpp` (`runJIT`, `"eco-run: "`).

Check: `$T/test --filter JitSpec/FatalParks` passes. The suites.

### Step 7: the legs with speculation

Run once each (Tests, "Legs"). Check: every leg has step 0's totals, and its peak RSS is recorded.

### Step 8: 01's harness (01 landed first; M29)

Files: `local-dev/bench-run-history/bin/startup.py`, `bin/compare.py` (01's).

1. **Check only:** the five rows of Design 13 and the columns `speculate`, `spec_units`,
   `spec_used`, `spec_unused`, `spec_cpu_s`, `spec_unused_s`, `exit_wait_s` are present (01
   B.2, 01:183-188). Add nothing if so.
2. `Probe` gains a field `out_filter` (default `None`). For every `bench/*` probe except
   `bench/list` it is a function that keeps, from each table row, only the workload, size and check
   columns. `out_sha256` hashes the filtered stdout (SP-1 (a)).
3. `compare.py rules --sp-*` already evaluates SP-1 to SP-3 as Design 11 defines them (01 did
   it in the reconciliation round; check only). Fill in 01's `sp4` stub from the unit logs (01's
   `unit_log` gains the `spec` column and `plan.csv` ops), and make `startup.py` keep the unit
   log of `eco-run` rows too (`ECO_RUN_UNIT_LOG` per run), or SP-4 can never be evaluated on the
   compiler. Each verdict is `PASS`, `FAIL` or `not evaluated (<reason>)` (M12).
4. 01's self-test (`bin/selftest.py`) gains synthetic sessions for the new verdicts.

Check: `selftest.py` passes. `compare.py rules` on step 0's `s15-pre` prints SP-1 to SP-4 as `not
evaluated` with reasons.

### Step 9: measurement and the defaults

On a quiet machine (load below 1.0 at each start), each command once:

1. `startup.py --programs=hello,bench --probes=hello/run,bench/list,bench/ep1,bench/bt,bench/ep
   --modes=dev,optimized --engines=ecoc-lazy,ecoc-eager --eco-run-flags=--speculate=<p> s15-<p>`
   for p in `off`, `plan`. Then `compare.py rules --lazy-engine=ecoc-lazy --eager-engine=ecoc-eager
   --sp-off=s15-off --sp-plan=s15-plan --startup=s15-plan`.
2. SP-2: `startup.py --programs=bench --probes=bench/ep1,bench/bt,bench/ep --modes=optimized
   --engines=ecoc-lazy --eco-run-flags=--jit-threads=<T> s15-t<T>` for T in 8, 16, 24, then
   `compare.py rules --sp-threads=s15-t8,s15-t16,s15-t24`. Write the cap into
   `kDefaultJitThreadsCap` (`EcoUnitScheduler.h`) and rebuild.
3. `kSpeculativeJobBytes`: `/usr/bin/time -f %M` of `ecoc Bench.mlir -emit=jit -opt
   -jit-load-only` with `ECO_RUNNER_FLAGS="--eager --jit-threads=1"` and `="--eager
   --jit-threads=8"`. Apply Design 7's formula and rebuild.
4. Byte identity (Acceptance 4): compare `objects.csv` `sha256` per unit between the `off` and
   `plan` raw unit logs of `bench/ep` at both modes.
5. GC (Acceptance 9): `ECO_GC_EVENT_LOG=<file>` (`GCStats.cpp:2473-2477`, a TSV with a `kind`
   column, flushed at exit) for `ecoc -emit=jit -jit-arg=...` on `bench/ep1` and `bench/ep` under
   `off` and `plan`, both modes. Compare the counts of major rows and the sums of
   `promoted_bytes`.
6. Breadth evidence (information, not a gate): the spike's `args-all.txt` through `ecoc-lazy` at
   -O2 under `off` and `plan`, with `/usr/bin/time`. Record it in NOTES.txt.
7. SP-3 or SP-4 FAIL: apply the fallback (Risks rows 1 and 7), rebuild, rerun once the session the
   rule reads, and use its verdict.
8. Write in this plan's "Decision record" section (new, appended): the session ids, every rule
   line, the constants, and the median pause of `held` call rows (Design 2).

Check: the rules printed; Acceptance 4-9 hold, or the stop rule applies.

### Step 10: `refs` (conditional experiment)

Files: `EcoUnitPlan.{h,cpp}` (`buildUnitRefs`; 08's unit log switches to it), `EcoUnitScheduler`
(`noteReferences`, the heap), `EcoLazyEngine.cpp` (calls, graph on thread 1), `applyLoadFlags` and
`ECO_RUN_SPECULATE` accept `refs`; `JitSpec/RefsGraph` (Tests).

Then: the session `s15-refs` as step 9.1 and `compare.py rules --sp-off=s15-off --sp-plan=s15-plan
--sp-refs=s15-refs --startup=s15-refs`.

Check: `JitSpec/RefsGraph`, the race driver with `refs`, and the suites with
`ECO_RUN_SPECULATE=refs`.

### Step 11: keep or delete `refs`; rows; status

1. If SP-1 chose `plan`: delete step 10's code, except `buildUnitRefs`, which 08's unit log uses.
   `refs` is then not a value of any switch. Record "refs: not kept (Q(refs) = ..., Q(plan) =
   ...)". If SP-1 chose `refs`: set `kDefaultSpeculatePolicy = Refs` and rerun SP-3 and SP-4 on its
   sessions.
2. `design_docs/invariants.csv`: add `JitSpeculativeLowering`; edit HEAP_102 (Invariants).
3. Front matter: `status: done` when Acceptance holds, or `partial` with `remaining:`.
4. Commit message following `GITSTYLE.md`, with no tool or assistant attribution trailers:

   ```
   jit: lower units ahead on idle compile threads

   After main starts, compile threads that no first call needs lower units in unit plan
   order and keep the objects; a first call only links and publishes them while the
   program waits, on the demand thread, as before. A speculative failure is never
   reported; the unit is lowered again on its first call. Exit paths stop speculation
   first. --speculate / ECO_RUN_SPECULATE / ECO_RUNNER_FLAGS choose off or plan.
   ```

Check: `cmake --build $B --target check 2>&1 | tee s11-check.txt` green. Then, on the user's go,
`--target full` and the `ECO_HEAP_VALIDATE` gate.

## Tests

| file (new unless noted) | assertion | command | target |
|---|---|---|---|
| `test/jit/BeforeExitHookTest.cpp` (`BeforeExitHook`) | with no hook, `eco_run_before_exit_hook()` does nothing. With a counting hook, the first call runs it once and later calls do nothing. Runs in process and calls no exit function (the exit order is covered by `jit_spec_system_exit.mlir`) | `$T/test --filter BeforeExitHook` | `test` |
| `test/jit/UnitSchedulerTest.cpp` (08's, extended) | step 3's rows | `$T/test --filter UnitScheduler` | `test` |
| `test/jit-scheduler-tsan/scheduler_race.cpp` (08's, extended) | Design 3 "Race test" | `$B/test/jit-scheduler-tsan/jit-scheduler-tsan` | `jit-scheduler-tsan` |
| `test/jit/JitSpeculationTest.cpp` (`JitSpec/CancelStopsLowering`) | `lowerUnitModule` of the fixture's largest unit with `cancel` set before the call returns `LoweringCancelled`. With `cancel` set from another thread after 0, 1, 5 and 20 ms, the call returns `LoweringCancelled` or an object; a returned object is byte-identical to an uncancelled lowering of the same unit (never a partly optimised one) | `$T/test --filter JitSpec` | `test` |
| same (`JitSpec/HeldHit`) | policy `plan`, `jitThreads = 2`, fixture `many_units_2000.mlir`. After `loadProgram` and `markMainStarted`, poll `lazyTotals().specLowered` until it equals the unpublished units (at most 30 s), then call `entry()`. The result is exact, `specUsed` equals the units the run calls, and every `call:` row has `spec` = `held` | same | `test` |
| same (`JitSpec/Joined`) | the test's `unitBegins` hook, when `rootFunction` is `f` and `currentLoweringReason()` is `Speculative`, signals a latch and sleeps 200 ms (test-only hook). The test waits on the latch, then calls `entry()`, which calls `f` at once. The unit log has a `call:` row `joined` and a `spec` row `held` for `f`'s unit; the unit was lowered once; the result is exact | same | `test` |
| same (`JitSpec/Budget`) | `jitThreads = 2` (S = 1), `speculationHeldBytes = 1`: `heldPeakBytes` is at most the largest single `HeldUnit`'s bytes; the result is exact | same | `test` |
| same (`JitSpec/Priority`) | in `unitBegins` with reason `Speculative`, `getpriority(PRIO_PROCESS, gettid())` is 10; with `Start` or `Demand` it is the process's | same | `test` |
| same (`JitSpec/Off`) | `--speculate=off`, `--jit-threads=1` and `--eager` each give `policy` 0 or `specThreads` 0 and no `spec` rows | same | `test` |
| same (`JitSpec/ExitCancels`) | `many_units_2000.mlir`, policy `plan`, `jitThreads = 8`. After `markMainStarted`, wait until `specLowered >= 10`, then `finishForExit()`. `specCancelled + specLowered + specFailed` equals the speculative `unitBegins` count, the `exit` row's `thread` is at least 1 or `specCancelled > 0`, the compile threads are still alive, and totals do not change afterwards | same | `test` |
| same (`JitSpec/SameBytes`) | for every unit of `many_units_2000.mlir` at -O0 and -O2, `produceHeld(u, &flag)` (flag clear) and 08's demand stages give byte-identical objects | same | `test` |
| same (`JitSpec/FailureUncalled`) | fixture as `jit_spec_failure_uncalled.mlir`, policy `plan`. Poll `specFailed >= 1` (at most 10 s), then `entry()` returns the `off` result; no line on stderr | same | `test` |
| same (`JitSpec/FatalParks`) | the test's `unitBegins` hook calls `llvm::report_fatal_error` when the reason is `Speculative` and the unit is `g`'s (test-only). With `installDefaultFatalHandlers`, `specFatal` becomes 1, a thread is parked, `entry()` (which calls `g`) returns the exact result because `g` is lowered on demand, and the engine is destroyed without hanging | same | `test` |
| same (`JitSpec/Admission`) | with an `admit` that returns false, no speculative job starts after `markMainStarted` (100 ms); switched to true, jobs start | same | `test` |
| same (`JitSpec/Seeds`) | `seedSpeculation({u7, u3})` before `markMainStarted`: the first two `spec` rows are `u7`, `u3` | same | `test` |
| same (`JitSpec/RefsGraph`, step 10 only) | `buildUnitRefs` on a fixture whose `main` builds a closure through an eval-descriptor global: `refs(unit(main))` contains `unit(g)` | same | `test` |
| `test/codegen/jit_spec_failure_uncalled.mlir` (negative) | `main` reads a global `@flag` (0) with a **volatile** `llvm.load`, and only if it is non-zero calls `@bad`, which holds 08's invalid `llvm.inline_asm`. The call exists, so closed-world reachability keeps `@bad`; it is never executed. `main` then loops 2e8 times over a volatile counter, giving speculation time. With `ECO_RUNNER_FLAGS="--speculate=plan --jit-threads=4"`: status 0, `main() returned: 0`, no stderr line. Under `off`: the same | `$T/test --filter codegen` | `test` |
| `test/codegen/jit_spec_failure_called.mlir` (negative) | the same, with `@flag` set to 1 after the loop, so `@bad` is called: `not --status=125`, exactly one stderr line `eco-run: cannot lower or link bad: ` with the assembler's message, the same as `--speculate=off` | same | `test` |
| `test/codegen/jit_spec_system_exit.mlir` | `many_units_2000.mlir`'s functions plus a `main` that calls `eco_terminate_process(7)` after 50 ms of work, with `--speculate=plan --jit-threads=8`: `not --status=7`, no crash, no `LLVM ERROR` (the deterministic in-flight check is `JitSpec/ExitCancels`) | same | `test` |
| `test/codegen/jit_spec_flags_bad.mlir` (negative) | `ECO_RUNNER_FLAGS=--speculate=maybe` fails with `ECO_RUNNER_FLAGS: --speculate expects off or plan`; `ECO_RUN_SPECULATE=maybe` fails with `ECO_RUN_SPECULATE: expected off or plan, got 'maybe'` | same | `test` |

`gen_many_units.py` writes `many_units_2000.mlir`: 2,000 functions, each in its own unit (no
certain callees). `main` reaches them through a table global and calls 50 of them. It is run once
by hand and its output is checked in.

**Legs** (step 7; each once; totals equal to step 0's; `/usr/bin/time -f "%e %M"` on each):

```sh
$T/test --filter elm 2>&1 | tee leg-default-elm.txt                       # default (plan)
ECO_RUN_SPECULATE=off $T/test --filter elm 2>&1 | tee leg-off-elm.txt
ECO_RUNNER_FLAGS="--speculate=plan --jit-threads=4" $T/test --filter elm 2>&1 | tee leg-plan4-elm.txt
ECO_RUNNER_FLAGS="--speculate=plan --jit-threads=4" ECO_JIT_UNIT_MAX_OPS=0 \
    $T/test --filter elm 2>&1 | tee leg-plan4-unit0-elm.txt
ECO_RUNNER_FLAGS=--eager $T/test --filter elm 2>&1 | tee leg-eager-elm.txt
$T/stress-test 2>&1 | tee leg-default-stress.txt
ECO_RUN_SPECULATE=off $T/stress-test 2>&1 | tee leg-off-stress.txt
ECO_RUNNER_FLAGS="--speculate=plan --jit-threads=24" $T/stress-test 2>&1 | tee leg-plan24-stress.txt
$T/test --filter codegen 2>&1 | tee leg-codegen.txt
```

The parallel `elm` suite gets `--jit-threads=4` (three speculative threads per child) so that 24
children do not start 552 threads on a shared 15 GB machine. `stress-test` gets the full count.

## Acceptance criteria

1. Steps 0-11 done; every check passed; NOTES.txt holds every number; the decision record is in
   this file.
2. Every leg has step 0's totals; AOT hashes equal step 0's (M33j).
3. `leg-default-elm` wall at most 1.10 x `leg-off-elm` wall.
4. **Same bytes:** every unit linked in both the `off` and the `plan` run of `bench/ep`, at -O0 and
   -O2, has the same `sha256` in `objects.csv`.
5. **LZ-L and LZ-S** (M35a, M35s): with the default policy and threads, `compare.py rules
   --lazy-engine=ecoc-lazy --eager-engine=ecoc-eager` prints LZ-L PASS on `bench/ep1`, `bench/bt`
   and `bench/ep`, and LZ-S PASS on `hello/run` and `bench/list` (01's bars), in both modes.
6. SP-1 to SP-4 evaluated and recorded; `kDefaultSpeculatePolicy`, `kDefaultJitThreadsCap` and
   `kSpeculativeJobBytes` set from them.
7. Peak RSS of `bench/ep` at -O2 with the defaults is at most 1.10 x `ecoc-eager`'s at the same T.
8. No unit lowered twice in any session, except speculation-failed units. A unit appears at most
   once among `start`/`eager` rows, `spec` rows `held`, and `call:` rows with `spec` = `none`.
9. The major collection count (step 9.5) equal under `off` and `plan` for `bench/ep1` and `bench/ep` in both modes, or
   each difference explained in NOTES.txt.
10. `JitSpeculativeLowering` present once; HEAP_102 edited.
11. Every time-bearing row carries `llvm_assertions` (M31 U4).
12. The compiler rows (`compiler/make-hello`, `compiler/self`) are owed to a bootstrap and
    evaluated in 03's sessions (M35s). If a bootstrap MLIR exists at step 9, step 9.1 also runs
    them through `ecoc-lazy` and records them.

**Stop rule.** If 5 fails, keep the numbers, set `status: partial` with `remaining: "LZ-L on
<probe>"`, and report to the master with the pause profile (`compare.py pauses`) and these
levers, in this order:

1. the thread cap (SP-2 with 32);
2. `refs` if not yet tried;
3. 08's per-unit fixed cost (its Risks row 2 levers);
4. a larger `ECO_JIT_UNIT_MAX_OPS`.

Nothing else is weakened to make a bar pass.

## Invariants and documentation

Rows read before this work: HEAP_102 `JitLazyResolve` and CGEN_106 `JitLazyUnits` (08's text at
08:1670-1671), HEAP_100 (07: links only), HEAP_007 (one mutator), SYS_007 (no fork), CGEN_072 (the
ledger at publish: unchanged), CGEN_081 (closed world).

Row to add (six fields; id from the master; HEAP_103 is free):

```
<id>;Runtime_Heap;JitSpeculativeLowering;enforced;SPECULATIVE LOWERING LOWERS AND NEVER LINKS (plans/eco-run-jit-15-speculative-lowering.md). In lazy mode after main starts compile threads 1..S may lower units nobody has called yet (policy off or plan from --speculate or ECO_RUN_SPECULATE or ECO_RUNNER_FLAGS; S at most min(T-1 and availableCpus-1)) at nice 10 on Linux and keep each result in memory within a byte budget and only while available memory (MemAvailable and the cgroup limit) exceeds a floor plus a per-job allowance. Compile thread 0 alone takes first calls and publications after main so every link and publication happens before main or while the mutator is parked in the order of JitLazyResolve; a first call of a unit being lowered speculatively waits for that job and every unit is lowered at most once except a unit whose speculative lowering failed which is lowered again on its first call. Speculation changes no object (cancellation is checked between stages and after emission and a cancelled result is discarded) and no link and no publication order and no output and no stderr (non-error diagnostics are printed only when their unit is published) and it is not part of the JIT cache key. A speculative failure is never reported: an Error or error diagnostic marks the unit and an LLVM fatal error or bad-alloc report is absorbed by absorbSpeculativeFatal which marks the unit and parks the thread for ever; no compile thread ever calls exit. Speculative threads never allocate on the Elm heap or reach a safepoint or take a link or slab or stack map lock. Before the process ends through std::exit (System.exit or eco_terminate_process via eco_run_before_exit_hook, or a host's return) finishForExit drops queued work and waits until every running job reached a cancellation point and compile threads stay blocked (never exit) until the engine is destroyed;RuntimeExports.cpp|System.cpp|EcoUnitScheduler.cpp|EcoLazyEngine.cpp|EcoSpeculation.cpp|EcoBackend.cpp|EcoUnitLowering.cpp
```

Row to edit, HEAP_102 (08's text, 08:1671):

- "A compile thread never calls the allocator and holds no lock the mutator or a collector needs."
  becomes "A compile thread never calls the allocator and holds no lock the mutator or a collector
  needs; compile threads may lower while the mutator runs (JitSpeculativeLowering) but every link
  and publication happens before main or while the mutator is parked."
- "After finishForExit returns no compile thread lowers or links or records anything." becomes
  "After finishForExit returns no compile thread lowers or links or records anything, speculative
  jobs have stopped at a cancellation point, and compile threads stay blocked until the engine is
  destroyed; exits through std::exit call finishForExit first (eco_run_before_exit_hook)."
- Append to the failure sentence: "a speculative job's failure is not reported (JitSpeculativeLowering)".

CGEN_106 needs no edit: it already says the plan does not depend on "whether a unit is lowered on
demand or ahead of demand" (08:1670).

Documents: none in `design_docs/` besides the rows. 13 writes the user page.

## Risks and fallbacks

| # | risk | sign | fallback |
|---|---|---|---|
| 1 | A large unit in its emission stage makes the exit wait long | SP-3 FAIL | speculate units above `kSpeculateMaxOps` (new) only after every smaller unit; the value is the largest power of two such that every unit at or below it had `lowered_s - start_s <= 0.25 s` in the session's `spec` rows; `JitSpec/MaxOps` |
| 2 | CPU contention in the parallel JIT suite | Acceptance 3 fails or tests time out | `ElmE2ETestBase.hpp`'s child runs pass `jitThreads = 2` (one speculative thread per child); the forced legs keep their counts |
| 3 | Unused CPU on short runs (spike: 12 CPU-s on `ep1` at -O2 for `plan`) | `spec_unused_s` | niced; bounded by `--eager`'s CPU; `--speculate=off`; open question 1 for the user |
| 4 | `plan` loses LZ-L on the compiler (03's session) | 03's SP-1 (b) FAIL | the stop rule's levers; 03 records it |
| 5 | Memory on a compiler-sized program | admission waits often; `heldPeakBytes` at the budget | admission already bounds it; raise `kDefaultSpeculationHeldBytes` if memory allows |
| 6 | An absorbed fatal left an MLIR or LLVM lock held | a hang after a `spec` row `fatal` | `--speculate=off`; the backend bug is fixed at its source; 13's crash report names the unit |
| 7 | Contention slows the demand thread | SP-4 FAIL | S halved (Design 11); on SMT machines count physical cores (a later step, with a measurement on such a machine) |
| 8 | Speculative threads slow background marking | Acceptance 9 | lower `kSpeculativeNice` priority (nice 15) and re-measure |
| 9 | `report_fatal_error` holds its mutex while calling the handler | `JitSpec/FatalParks` hangs | handle only bad-alloc by parking; for fatal errors use `_Exit(125)` with the speculative tag, and report the deviation from M35s to the master |

## Contract changes

1. **M33k is reversed for speculation (M34 U9).** This plan owns it. Index row 15 depends on 01 and
   08 (M35o).
2. **Contract 3.5 (threads):** the automatic count uses `Elm::gc::availableCpus()`. The cap stays
   `kDefaultJitThreadsCap` (8) until SP-2. After `main`, thread 0 serves first calls and
   publications only; threads 1..S speculate; S <= availableCpus - 1.
3. **Contract 3.8 / index 3.2:** `--speculate=off|plan` (`refs` only if step 11 keeps it) and
   `ECO_RUN_SPECULATE` (run-only).
4. **08 Design 10 item 6 / HEAP_102** as in Invariants.
5. **08's scheduler:** `Work` becomes `Lower` + `Publish`; `UnitState::Held`; `WorkKind::{Publish,
   Speculative}`; `seedSpeculation`; `lowerUnitModule` gains a `cancel` parameter, outside
   `UnitRequest`.
6. **Failures:** a speculative failure is never reported; the unit is lowered on demand; LLVM
   fatal errors on speculative jobs are absorbed (M35s). 03's ` (speculative)` tag in its fatal
   line has no remaining use.
7. **Exit:** `eco_set_before_exit_hook` / `eco_run_before_exit_hook` (M35g).
8. **Unit log:** `spec`/`exit` triggers, `spec` column, `objects.csv` `sha256`.
9. **Rules:** SP-1 is redefined (LZ-L first, then short-run time; Bench via check-column hashes);
   SP-3 applies to the chosen policy only; SP-4 is new. 01's D-7 rows follow (Requirements on 01).
10. `spec15.py` and the `bench/all` probe are dropped.

## Open questions for the master

Both answered by the user on 2026-12-15 (index M36): (1) on by default (U10); (2) silent, as
described (U11). The text below is kept as the record.

1. **Default on.** `plan` speculation on by default spends idle CPU on every lazy run, up to the
   eager lowering CPU of the whole program for a run long enough (the compiler at -O2: about
   361 CPU-s, D-8), even when the run needs little of it. M35s makes `plan` the provisional
   default. Should the user confirm "on by default" (laptops, shared machines)? Assumed: on.
2. **Absorbed fatal errors are silent** apart from the unit log, `specFatal`, and 03's `--verbose`
   line. Is that the intended visibility? Assumed: yes.

## Requirements on later plans

| plan | requirement |
|---|---|
| 03 | **Fatal handlers:** `fatalLlvmError` and the bad-alloc handler call `eco::jit::absorbSpeculativeFatal(reason)` before any output or exit (only 13's `noteCrashReporterParked` slot note may precede it) (it never returns on a speculative job); drop the ` (speculative)` tag from the fatal line (a speculative fatal never reaches it) and the table row that names it; no handler path calls `exit`. **Options:** `--speculate=off\|plan` (`refs` only if 15 step 11 kept it) into `LoadOptions::speculate`; the `--verbose` lines of 03's table (`off (platform)`, `off (eager)`, `off (one compile thread)`, `off`, `plan`), plus, at exit, `eco-run: speculative lowering failed for <k> units (lowered on first call)` when `specFailed + specFatal > 0`. **Report:** the five rows from `lazyTotals()`. **Sessions:** SP-1, SP-3 and SP-4 on the compiler with `compare.py rules --sp-off/--sp-plan[/--sp-refs]`, SP-2 with `--sp-threads` on `compiler/self` (M35r); if the compiler's verdict differs from 15's, change `kDefaultSpeculatePolicy` or `kDefaultJitThreadsCap` and record why; LZ-L and LZ-S on the compiler with the defaults |
| 05 | none |
| 06 | legs (M35n): `spec-off` (`--speculate=off`) and `spec-plan` (`--speculate=plan --jit-threads=<CPUs>`), with `ECO_JIT_UNIT_MAX_OPS=0` folded into the `spec-plan` leg (06 runs no separate cap-0 speculation leg); run `jit_spec_failure_called.mlir` and `jit_spec_failure_uncalled.mlir` as the B2 controls `spec-called` and `spec-uncalled` in the series gate |
| 09 | `linkObject` takes an object lowered earlier on another thread (ownership moves with the `MemoryBuffer`); every link after `main` is on the demand thread while the mutator is parked |
| 10 | keep `lowerUnitModule`'s `cancel` parameter and the cancellation points when adding `jitInlineTls` |
| 11 | the speculative lookup goes into `LazyEngine::produceHeld` (between `buildUnitModule` and `lowerUnitModule`, `why = Speculative`); a hit becomes a `HeldUnit` without lowering; add `UnitCacheKey` and the hit flag to `HeldUnit`; call `cache.linked` in `publishHeld` only after `linkAndPublish` succeeded (a held hit whose link fails follows 11's load-failure rule); fill the `spec` row's `cache` column; links of held units are always on the demand thread (drop "or the speculative thread a demand joined"); seeding uses `LazyEngine::seedSpeculation(units)` (not `SpeculationQueue::push` / `SpeculationKey` / a `Queued` state, which do not exist); pass the speculative job's `cancel` to `lowerUnitModule` |
| 12 | R-12B and Appendix B are dropped (M35l); readers skip `spec` and `exit` rows; tiering's background re-lowering shares the speculative threads and keeps the rule that demand work never waits for it |
| 13 | document `--speculate`, `ECO_RUN_SPECULATE`, the CPU it uses, absorbed failures and the exit behaviour; keep `LowerReason` in `EcoJITTypes.h`; the crash report labels a unit lowered speculatively from `currentLoweringReason()` (set before `unitBegins`); parked threads appear in a crash report as `parked after LLVM error`; tooling events only for linked units (held units are never announced) |
| 14 | none beyond 08's: compile threads may run MLIR and LLVM while a GC walk runs; `JitCode` ranges are added and removed only in `LazyEngine::start()` / `~LazyEngine()`, and links, which never change them, happen only while the mutator is parked |
| 01 (landed earlier) | none (M29); step 8 edits the harness. Requests while 01 is a plan: replace D-7's SP-1 to SP-3 rows with Design 11's SP-1 to SP-4; drop `spec15.py`, `bench/all` and the "15 step 8 item 2" request; the Probe field `out_filter` for Bench |
| 08 (landed earlier) | none (M29); steps 2-6 edit 08's code. Request while 08 is a plan: none beyond the names above |
