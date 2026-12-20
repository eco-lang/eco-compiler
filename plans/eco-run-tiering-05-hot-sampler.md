---
status: partial
updated: 2026-12-19
remaining: "Held gates, on the user's go: the whole test binary and stress-test with and without `ECO_RUNNER_FLAGS=--tier=on` (the full sampling legs; targeted families ran), `full`, Gate B2, the static musl Docker check (the `SIGEV_THREAD_ID` shim and `REG_RIP` under musl, `timer_create` under Docker's seccomp profile), Mac and Windows builds (compile only; tiering off, reason `platform`). Acceptance 4 (sampler cost on Bench json and the Hello build) is undecided at 10 pairs and carried to 09 (As built)."
---

# `eco run` tiering 05: hot detection by sampling the mutator (no tier-ups yet)

Step 05 of the series indexed in `plans/eco-run-tiering.md` (the index; it wins on every name,
constant and rule of its Part 3 until this plan's "Index issues" are taken into it). It builds 14
A.3's recommended detector (D1 (a)) and the switches that turn it on, and stops there: with
`--tier=on` a run samples its mutator, decides which units are hot, and writes `hot.csv`; nothing is
re-lowered (step 06).

"Verified" means read in the code on 2026-12-18. Code that steps 02-04 create is described by the
index's contract and marked **(02)**, **(03)**, **(04)**; this plan re-reads it as landed before
building on it. Anything not checked is marked **UNVERIFIED**.

---

## Goal

1. **`HotSampler`**: a per-thread CPU-time timer on the mutator (`timer_create` on the clock of
   `pthread_getcpuclockid`, `SIGEV_THREAD_ID`, period `kTierSamplePeriod`), whose async-signal-safe
   handler stores the interrupted PC and the timer's overrun count into a lock-free ring. Never
   libunwind, never an allocation, never a lock.
2. **`UnitCodeIndex`**: address → (unit, tier), fed by the engine's publication hook (03) in both
   `linkAndPublish` and `publishHot`, read by the monitor.
3. **The monitor thread**: drains the ring every `kTierMonitorPeriod`, attributes samples to units,
   sums each unit's sampled CPU (weight `(1 + overrun) x period`), and notes when a unit crosses
   `kTierHotCpu` (theta). In this step it queues nothing.
4. **Switches**: `--tier=off|on`, `ECO_RUN_TIER`, `ECO_RUN_TIER_HOT_MS`, `TierPolicy`,
   `eco::run::Options::{tier, tierHotMs}`, `--tier=` in `applyLoadFlags`; the `--verbose` line, the
   two report rows, the `events.csv` first-line keys and the new `hot.csv`.
5. **Measure** the real timer granularity, the sampler's cost, and the agreement of `hot.csv` with
   a perf attribution of the same run.

### Non-goals

- Re-lowering, the tier queue, `TierState`, `requestTierUp`, the forced mode's queueing at
  publication or at `markMainStarted` (`ECO_RUN_TIER_HOT_MS=0` means only "theta 0" here), the
  off reasons `level`, `one compile thread`, `membarrier`, `census` (all step 06).
- Any change to tier-0 or AOT objects (none: the sampler reads PCs, it changes no code).
- Defaults: `kDefaultTierPolicy = TierPolicy::Off` (step 10 leaves it `Off`: D4 as ruled 2026-12-18,
  `--optimize` maps `Default` to `On` by itself).
- macOS and Windows: tiering is off there with reason `platform` (index Non-goals, 14 A.11).
- Any change under `runtime/src/allocator/`.

---

## Depends on / provides

**Depends on:**

| from | what this step uses |
|---|---|
| 02 | `runtime/src/jit/EcoTiering.h` exists (with `kTierUpLevel`); this step adds to it and creates `EcoTiering.cpp` |
| 03 | `LazyEngine::PublishHook` (`void(uint32_t unit, int tier, uint64_t codeLo, uint64_t codeHi)`), called under the link lock by `linkAndPublish` and `publishHot` after the link and before any slot store, one hook list in registration order (index 3.3 rule 11); the hook's registration function `LazyEngine::addPublishHook(PublishHook)` (before `start()`; called once per code-unit object with the lowest start and highest end of its code, index 3.1); `jit-tier-tsan` (`test/jit-tier-tsan/`) |
| 04 | `eco::platform::kSampleSignal` (61), `eco_signal_reserve`, `eco_signal_reserved`, `kSampleSignalFlags` (`SA_SIGINFO \| SA_RESTART \| SA_ONSTACK`), SYS_013, the `EINTR` audit (04's plan, audit table) |
| 01 | arm P8's measured sampler cost (information beside Acceptance 4's bound, which is the index's Part 5 "Sampler cost") |
| 00 | the `-O0` opt self-build perf attribution (`<tag>.samples.csv.gz`, `benchmarks/eco-run-r14.py reduce_perf`) for the reported cross-run comparison |

If D1 = counters, see "Under D1 (b)" at the end of Design.

**Provides** (names other steps use):

| name | meaning | where |
|---|---|---|
| `eco::jit::TierPolicy { Default, Off, On }`, `tierPolicyName`, `parseTierPolicy` | the switch | `EcoTiering.h` |
| `eco::jit::kDefaultTierPolicy` = `TierPolicy::Off` | stays `Off` in 10 (D4 as ruled) | `EcoTiering.h` |
| `kTierSamplePeriod` (1 ms, provisional), `kTierHotCpu` (10 ms, provisional), `kTierSampleRing` (4096), `kTierMonitorPeriod` (10 ms) | index 3.1 | `EcoTiering.h` |
| `eco::jit::kTierSampleSignal` | alias of `eco::platform::kSampleSignal`, added by this step (index 3.1) | `EcoTiering.h` |
| `eco::jit::TierOff` (all eleven reasons of index 3.1), `tierOffName(TierOff)` (every `--verbose` spelling of index 3.1, those 06 produces included), `resolveTierPolicy(TierPolicy requested, bool lazy, unsigned baseLevel, unsigned threads, std::string &error, TierOff &why) -> TierPolicy` and `resolveTierHotNs(std::optional<uint64_t> requested, std::string &error) -> uint64_t` (the one reader of `ECO_RUN_TIER_HOT_MS`) | 05 produces `Default`, `Flag`, `Environment`, `Eager`, `Platform`, `Timer`, `Debugger` (D16); 06 adds the checks for `Level`, `OneThread`, `CoreSync`, `Census` (index 3.1: owner 05) | `EcoTiering.{h,cpp}` |
| `eco::jit::HotSampler`, `eco::jit::UnitCodeIndex`, `eco::jit::SampleRing` | Design 2-5 | new `runtime/src/jit/EcoHotSampler.{h,cpp}` |
| `HotSampler::unitCpuNs(unit)`, `HotSampler::overAt(unit)`, `HotSampler::setOverListener(fn)` | per-unit sampled CPU; when the unit crossed theta (monotonic ns, 0 = never); a callback the monitor calls once per unit as it crosses theta, on the monitor thread, with no lock held (06 registers its queueing here) | `EcoHotSampler.h` |
| `LoadOptions::{tier, tierHotNs}`, `LazyEngineOptions::{tier, tierHotNs}`, `LinkedProgram::{tier, tierOff}` | carried from the hosts to the engine (index 3.1: owner 05) | `EcoProgramLoader.h`, `EcoLazyEngine.h` |
| `applyLoadFlags` accepts `--tier=off\|on` | `ECO_RUNNER_FLAGS` | `EcoProgramLoader.cpp` |
| `eco::run::Options::{tier, tierHotMs}` | `eco-run`'s command line | `EcoRunDriver.h` |
| `LazyTotals::{tierSamples, tierSampledNs, tierSamplesDropped}` | index 3.1 | `EcoUnitScheduler.h` |
| report rows `eco-run: tiering`, `eco-run: tier samples` | index 3.1 | `EcoRunDriver.cpp` |
| `events.csv` first-line keys `tier=<off\|on> tier_hot_ms=<theta>`; `<prefix>.hot.csv` | index 3.5 | `EcoLazyEngine.cpp` |
| SYS_014 `JitHotSampling` | new row | `design_docs/invariants.csv` |

---

## Current state (verified 2026-12-18)

- **Driver.** `parseCommandLine` (`runtime/src/jit/EcoRunDriver.cpp:477-605`) accepts `-O<n>`,
  `--optimize` (sets `optLevel = 2`, `:502-505`), `--eager`, `--no-cache`, `--delete-input`,
  `--report-lowering`, `--verbose`, and `--jit-threads=`, `--program-name=`, `--cache-dir=`,
  `--ready-file=`, `--speculate=` (`:527-570`); it checks `ECO_RUN_SPECULATE`'s value so the message
  reaches the user (`:596-603`). `Options` (`EcoRunDriver.h:44-59`) has no tier field. The usage
  text is `:607-657`. `prepareProgram` fills `jit::LoadOptions` (`:774-791`), `runTool` starts
  with `initProgramProcess` and the crash reporter (`:876-899`).
- **Program hooks.** `beforeMain` (`:230-261`) runs on the mutator and calls
  `engine->markMainStarted()` last; `finishRun` (`:308-391`) calls `linked.finishForExit()` first
  (`:319`), then prints the report rows (`:341-369`, `recordTotal`) and the `--verbose` lines
  (`:371-390`). `printSpeculateLine` (`:442-454`) is the model for the tier line.
- **Loader.** `LoadOptions` (`EcoProgramLoader.h:47-73`) and `LinkedProgram` (`:77-90`) have no tier
  fields; `loadProgram` resolves the speculation policy first, failing the load on a bad
  `ECO_RUN_SPECULATE` (`EcoProgramLoader.cpp:197-208`). `applyLoadFlags`
  (`EcoProgramLoader.cpp:109-135`) knows `-O<n>`, `--eager`, `--jit-threads=`, `--speculate=`; no
  test calls it (grep of `test/`).
- **Test hosts.** `EcoRunner` reads `ECO_RUNNER_FLAGS` once (`runtime/src/codegen/EcoRunner.cpp:
  102-110`), calls `markMainStarted` (`:166`) and `finishForExit` (`:183`); `ecoc -emit=jit` the same
  (`ecoc.cpp:418-423, 441, 459, 470`).
- **Engine.** `LazyEngineOptions` (`EcoLazyEngine.h:89-102`); `LazyEngine::create`
  (`EcoLazyEngine.cpp:239-364`) builds the split facts, opens the unit log when `ECO_RUN_UNIT_LOG` is
  set (`:290-296`) and creates the scheduler; `start` (`:768-...`) writes the unit-log headers,
  among them `events.csv`'s first line `# eco-run unit events v1 epoch_monotonic_ns=... level=...
  mode=... threads=... plan_hash=... speculate=... spec_threads=...` (`:805-810`), creates the stub
  block **inside the code slab** (`StubBlock::create(jit_->codeSlab(), ...)`, `:820`) and registers
  the `JitCode` ranges: the slab, the stubs' code range, the resolver (`:846-857`).
  `markMainStarted` (`:1274-1281`) runs on the mutator and writes the `main` row;
  `finishForExit` (`:1311-1322`) stops the scheduler and writes the `exit` row; the before-exit
  hook calls it on `System.exit` (`:220-224`, `:874`).
- **Objects have code ranges, not one range.** `linkAndPublish` describes each linked object's code
  as `JitObject::code`, a list of ranges summed by `span` (`EcoLazyEngine.cpp:226-235, 1219`);
  units' slot stores come last (`:1227-1232`).
- **The unit log** (`EcoLazyEngine.cpp:111-192`) writes five files, one `write` per row
  (`writeAll`, `:177-189`, which gives up at the first `-1`, `EINTR` included: 04's audit row M21).
- **Speculation's model for a background role.** `setSpeculativePriority` (`EcoSpeculation.cpp:
  150-165`), `resolveSpeculatePolicy` (`:89-104`), `availableCpuCount` (`:115`).
- **Signals.** The crash reporter installs `SA_SIGINFO | SA_ONSTACK` handlers whose mask holds only
  the crash signals (`JitCrashReport.cpp:296-314`). No real-time signal is used in the tree (04's
  Current state).
- **Cache environment.** `ECO_RUN_*` is a run-only prefix (`EcoRunCacheEnv.def:28`), so
  `ECO_RUN_TIER` and `ECO_RUN_TIER_HOT_MS` are run-only without a new line; JITC_002's checker
  requires engine-archive names to be `ECO_RUN_*`/`ECO_JIT_*` or classified, which they are.
- **14's attribution, which this step must match.** `benchmarks/eco-run-r14.py` attributes each
  `perf record -e cpu-clock -F 997` sample of the mutator after main by its **IP only**: a body of a
  function of unit u counts for u, the stub object (`code.csv` function `-2`) for "engine", anything
  else for "host" (`CodeTable`, `:200-223`; `reduce_perf`, `:450-497`; `unit_time`, `:783-790`).
  Its reader ignores files it does not know and keeps extra `key=value` pairs of a first line
  (`read_unit_log`, `:137-174`).

---

## Design

### 1. Where the sampler lives, and who reserves the signal

The sampler belongs to the **engine** (`LazyEngine`), so every host that runs the lazy engine
(`eco-run`, `EcoRunner`, `ecoc -emit=jit`) gets it through `LoadOptions::tier` (D10 (a)): the
engine starts it in `markMainStarted` (on the mutator, which every host calls last before main),
**before** the scheduler's `markMainStarted` queues anything (so a timer failure is known before
any unit is queued), and stops it in `finishForExit` (every exit path) and again, idempotently, in
`~LazyEngine` before the scheduler and the `UnitCodeIndex` are destroyed: `~LazyEngine` calls
`scheduler_->finishForExit()` and not the engine's `finishForExit` (`EcoLazyEngine.cpp:366-389`),
so a host that destroys the engine without `finishForExit` (a failed run, a test) would otherwise
leave the monitor reading a freed index.

- **`eco-run` reserves `kTierSampleSignal` always** (in `runTool`, right after
  `initProgramProcess`, Linux only), tiering on or off, so the declared difference ("an embedded
  `SignalService` cannot subscribe signal 61") does not depend on a switch (04 open question 2).
  A failed reservation (`EBUSY`, `EINVAL`) is remembered and turns tiering off with reason `timer`.
- **`EcoRunner` and `ecoc`** (test hosts): `loadProgram` reserves the signal when the policy
  resolves `On`. A second reservation is a no-op (04).

### 2. The timer and the handler

At `markMainStarted`, on the mutator (`HotSampler::start(const UnitCodeIndex&, Config)`):

1. `pthread_getcpuclockid(pthread_self(), &clk)`.
2. Install the handler: `sigaction(kTierSampleSignal, {onSample, kSampleSignalFlags, empty mask})`,
   refusing (off, reason `timer`) when the current action is a handler other than ours (someone
   else owns it despite the reservation, e.g. 04's storm hook).
3. `timer_create(clk, &sev, &timer)` with `sev.sigev_notify = SIGEV_THREAD_ID`, the tid from
   `syscall(SYS_gettid)` (`sigev_notify_thread_id`, or `sev._sigev_un._tid` where the libc lacks
   the macro: glibc before 2.35 and musl are **UNVERIFIED**; Step 3 compiles a shim and tests
   both), `sev.sigev_signo = kTierSampleSignal`, `sev.sigev_value.sival_int = generation` (a
   process-wide counter, one per `start`).
4. `timer_settime(timer, 0, {kTierSamplePeriod, kTierSamplePeriod})`.

Any failure: delete what was made, report `TierOff::Timer`; the run goes on untiered (06: in
forced mode, `ECO_RUN_TIER_HOT_MS=0`, the sampler is not needed and a timer failure leaves forced
tiering on, with no sampling).

**The handler** `onSample(int, siginfo_t *si, void *uc)`, async-signal-safe:

- If `si->si_code != SI_TIMER` or `si->si_value.sival_int != gGeneration.load(relaxed)` or
  `syscall(SYS_gettid) != gMutatorTid.load(relaxed)` (a raw syscall, async-signal-safe; the tid is
  stored by `start` before `timer_settime`): count a stray (atomic) and return. This drops
  `kill`/`sigqueue` instances from outside, late instances of an earlier run's timer, and an
  instance that reaches another thread (an in-process host's next run on a new thread, a reused
  tid).
- Save `errno`; read the PC from `((ucontext_t *)uc)->uc_mcontext.gregs[REG_RIP]` (x86-64 glibc;
  musl spells the same fields under `_GNU_SOURCE`: **UNVERIFIED**, Step 3 checks); `weight = 1 +
  max(0, si->si_overrun)`; push `{pc, weight}` into the ring or count a drop; restore `errno`.
- Never libunwind, never `malloc`, never a lock, no TLS other than `errno`.

**Why the CPU clock and overrun weights.** A per-thread CPU timer expires only while the mutator
runs, so a mutator blocked in a call or parked in a demand pause is not sampled (as perf's
`cpu-clock` of 14) and is rarely interrupted (04 Design 2). Linux checks CPU timers at the
scheduler tick, so the effective period is a tick (with `CONFIG_HZ=250`, 4 ms; **UNVERIFIED**,
measured in Step 9); the kernel counts the periods that passed meanwhile in `si_overrun` (an
expiry while one is still queued also becomes an overrun), so `(1 + overrun) x period` is the CPU
the sample stands for (index 3.1 `kTierSamplePeriod`).

Rejected: a wall-clock `CLOCK_MONOTONIC` timer with the thread's CPU delta read in the handler
(precise at 1 ms, but it fires while the mutator sleeps: thousands of interruptions of blocking
calls per second, and wake-ups of an idle program); `SIGPROF`/`setitimer` (process-wide, D8);
`perf_event_open` (not available unprivileged here, 14 A.3).

### 3. The ring

`SampleRing`: a single-producer single-consumer ring of `kTierSampleRing` (4096) entries
`{uint64_t pc; uint32_t weight; uint32_t generation}` (the handler stores the generation it
checked), with `std::atomic<uint32_t> head, tail` (lock-free:
`static_assert(is_always_lock_free)`). The producer is the handler, on the mutator only (a signal
handler cannot interrupt itself: the signal is blocked while it runs), the consumer the monitor.
Push: load `head` (acquire); full → `dropped.fetch_add(1, relaxed)`; else write the slot, store
`tail` (release). Pop in batches: load `tail` (acquire), read the slots, store `head` (release).
The ring is a process-lifetime static shared by every `start`, so the monitor discards (as
strays) entries whose `generation` is not its own: a sample pushed by an earlier run's late
instance, or left unread when that run's monitor stopped, is never attributed to this run's
`UnitCodeIndex`. `start` also empties the ring (`head = tail`) before `timer_settime`.

**Never freed:** the ring, the generation, the counters and the handler are process-lifetime
statics; the handler stays installed after `stop` (index 3.3 rule 9), so a late instance runs it
harmlessly (stray or a push nobody reads). At 4 ms effective and 10 ms drains the ring holds about
2.5 samples between drains; 4096 covers a monitor delayed by 16 s.

### 4. `UnitCodeIndex`: an append-only log and a private map

`add(lo, hi, unit, tier)` is called on one thread at a time (under the link lock, from the
publication hook; or on the loading thread in `start` before the program runs); `find(pc)` only by
the monitor. So:

- **Writer side:** an append-only log of `{lo, hi, unit, tier}` records in fixed chunks (a fixed
  table of 1024 chunk pointers, chunks of 4096 records allocated on demand and never freed or
  moved), and `std::atomic<uint32_t> count` published with a release store after each record. A
  full log (4M records) counts `full` and drops further records (their PCs then count as host).
- **Reader side** (monitor only): `find(pc)` first takes every record below `count` (acquire) not
  yet taken into a private `std::map<uint64_t lo, Entry>`, then looks up `pc` with `upper_bound`.
  Returns `{unit, tier}`, or `kHostUnit` / `kEngineUnit`.
- **Order that makes a sample's PC always findable:** the hook adds the record before the slot
  stores (03), so no code of an object runs before its record is in the log; the monitor drains
  the ring first and syncs the log afterwards, so every PC it holds belongs to a record it can see.
- **Overlap:** a record whose range overlaps a taken one is kept out of the map and counted
  (`overlaps`, reported in `hot.csv`'s first line). Objects are linked one at a time into the slab,
  so their code ranges should never overlap. The hook passes one bounding range per code-unit
  object (index 3.1, ruled 2026-12-18): links are serialised and code is bump-allocated, so one
  object's code is contiguous up to alignment and its data lives at the slab's top.
- **Engine range:** `start` adds the stub block's code range (`stubs_->codeRange()`) as
  `kEngineUnit`; the resolver lies outside the slab and counts as host, as in r14.

Rejected: a lock-free per-page table (more code and memory for a structure only one thread reads);
a mutex shared with the link (a demand publication would wait for the monitor, against index 3.3
rule 10's spirit); copy-on-write sorted snapshots (quadratic copying over 37,000 objects).

### 5. The monitor

One thread (not a compile thread), started in `markMainStarted` after the timer when the policy is
on (index 3.3 rule 10). Created with every asynchronous signal blocked (the mutator blocks
everything but the synchronous and crash signals of index 3.3 rule 9 (`SIGSEGV`, `SIGBUS`,
`SIGILL`, `SIGFPE`, `SIGABRT`, `SIGTRAP`, `SIGSYS`: a superset of the crash reporter's
`kSignals`, `JitCrashReport.cpp:54-56`, so `abort()` on the thread still reaches the report) around
`std::thread`'s construction and restores its mask; the new thread inherits the blocked mask, rule
9), normal priority, registered with the crash reporter through the engine's
`CompileThreadHooks`-like pair if the host gave one (**the same hooks as compile threads**:
`threadStarted` / `threadEnding`; it lowers nothing, so `unitBegins` is never called).

Loop: wait on its own condition variable for `kTierMonitorPeriod` or a stop; pop every sample;
sync and look up each PC; add `weight x period` to `cpuNs[unit]`, 1 to `samples[unit]` (arrays of
`plan.units.size()` entries plus host and engine, owned by the monitor, read by others only after
`stop` joined it, or through the atomic totals); when `cpuNs[u]` first reaches theta, set
`overAt[u] = now` and call the over-listener (none in this step). Totals for `LazyTotals`
(`tierSamples`, `tierSampledNs`, `tierSamplesDropped`) are relaxed atomics the monitor updates.
It never touches the Elm heap, never takes the link, slab or stack-map lock, never calls the
scheduler in this step.

### 6. Stop order at exit

`LazyEngine::finishForExit`, first call only, before stopping the scheduler (06 may reorder around
its own tier queue):

1. `timer_delete(timer)` (from any thread: POSIX timers are process objects; if the mutator has
   already ended, the delete still succeeds). No new expiry is generated afterwards; one already
   queued may still run the handler, which is harmless (Design 3).
2. Stop the monitor: set the flag, notify, join. The monitor drains once more before it returns.
3. Write `hot.csv` (when the unit log is open), then everything else as today.

`stop` is idempotent; `finishForExit` already is.

### 7. Policy resolution, switches and output

- **Resolution** (`resolveTierPolicy`, called by `loadProgram` right after the speculation policy):
  `requested` if not `Default` (from `--tier` or `ECO_RUNNER_FLAGS`), else `ECO_RUN_TIER`
  (`off`/`on`; anything else fails the load, stage `Pipeline`, `"ECO_RUN_TIER: expected off or on,
  got '<v>'"`), else `Off` (test hosts stay off whatever `kDefaultTierPolicy` is; index 3.1, ruled
  2026-12-18). The eco-run driver alone maps a `Default` that neither `--tier` nor `ECO_RUN_TIER`
  decides to `kDefaultTierPolicy` before it loads, so step 10 adds only its `--optimize` case (the
  constant stays `Off`, D4 as ruled 2026-12-18). Then `Off` with a reason: `Flag` (requested off),
  `Environment` (`ECO_RUN_TIER=off`), `Eager` (eager run, `ECO_JIT_EAGER` or `--eager`),
  `Platform` (`lazyUnsupportedReason()` not empty, or not Linux x86-64), `Timer` (the reservation
  failed, or a probe `timer_create` + `timer_delete` on the loading thread's CPU clock fails, e.g.
  under a seccomp filter), `Debugger` (D16 (a), recommended: `/proc/self/status` shows a
  `TracerPid` other than 0 at resolution; a tracer would stop or report on every sample). The probe
  and the tracer check run only when the policy would be on. `Default`: neither `--tier` nor
  `ECO_RUN_TIER` decided and the policy is `Off`.
  `ECO_RUN_TIER_HOT_MS` (read only by `resolveTierHotNs`, which `loadProgram` and the driver's
  check both call): a whole number 0..3,600,000; unset means `kTierHotCpu`; anything else
  fails the load (`"ECO_RUN_TIER_HOT_MS: expected a whole number of milliseconds, got '<v>'"`).
  `0` here means theta 0 (every sampled unit is over at its first sample); 06 gives it the forced
  meaning (index 3.1).
- **`eco-run`**: `--tier=off|on` (the later occurrence wins) sets `Options::tier`;
  `parseCommandLine` checks `ECO_RUN_TIER` and `ECO_RUN_TIER_HOT_MS` the way it checks
  `ECO_RUN_SPECULATE` (`:596-603`), so a bad value is a usage error with exit 125 and one
  `eco-run: ` line; `Options::tierHotMs` (`std::optional<uint64_t>`) holds the parsed variable.
  Usage text: `--tier=off|on   sample the mutator to find hot units (default off; this version
  only reports them, see ECO_RUN_UNIT_LOG)` and the two variables under "Environment".
- **`--verbose`**: after the speculate line, `eco-run: tier: on (sampling only, hot <theta> ms)` or
  `eco-run: tier: off (<reason>)` with the reasons `default`, `--tier=off`, `ECO_RUN_TIER=off`,
  `eager`, `platform`, `timer`, `debugger` (index 3.1's spelling). Policy `Off` by default prints
  `eco-run: tier: off (default)` (review ruling R-J; the same line 06 prints). At exit: `eco-run: tier: <n> samples, <s> s sampled CPU,
  <k> units over <theta> ms, <d> dropped`. A `timer_create` failure at main (after the probe
  passed) prints `eco-run: tier: off (timer)` there.
- **Report rows** (`finishRun`, after the speculation rows, out of the percentage base like every
  `eco-run: ` row): `eco-run: tiering` (time 0, count 1 when on, 0 when off) and
  `eco-run: tier samples` (time = sampled CPU, count = samples).
- **Unit log**: `events.csv`'s first line gains ` tier=<off|on> tier_hot_ms=<theta>` (appended
  pairs, index 3.5); `hot.csv` is written at the exit report as above:
  `# eco-run hot samples v1 period_ns=<p> samples=<n> weight=<w> dropped=<d> stray=<s>
  overlaps=<o> log_full=<f> host_s=<h> engine_s=<e> theta_ms=<t>` then the header
  `unit,samples,cpu_s,state,over_s` and one row per unit with at least one sample, in unit order;
  `state` is `over` (crossed theta) or `cold`; `over_s` is the time after main it crossed theta
  (empty for `cold`). With tiering off no `hot.csv` is created and a stale `<prefix>.hot.csv` is
  removed when the log opens, so a log set never mixes two runs. `over_s` and the first line are
  additions to index 3.5 (Index issue 5); 06 replaces `state`'s values with `TierState` names.
- **Unit-log hardening** (04's M21): `UnitLog::writeAll` retries on `EINTR` (one line).

### 8. The crash reporter

`installHandlers` (`JitCrashReport.cpp:296-314`) adds `kTierSampleSignal` to its handlers'
`sa_mask`, so a sample never interrupts a crash report. No other change (08 owns the report).

### Under D1 (b) (if the user picks counters)

04 is dropped; this step becomes "entry counters": `ObjectLoweringOptions` gains a keyed field
`unitEntryCounters` set only when tiering is on, the backend adds one 8-byte counter per unit in a
counter page of the slab and an increment at each body's entry; tier-0 objects then differ between
tiering on and off (parity compares outputs only); the monitor reads the counters every 10 ms and
theta is in calls; `SampleRing`, the handler and the timer are not built; `UnitCodeIndex` is not
needed (counters are per unit); SYS_014 describes counters; `hot.csv` has `calls` instead of
`samples,cpu_s`.

---

## Implementation steps

Tests first, seen failing where they test new behaviour; each step ends with its check. Scratch and
logs under `/tmp/ecorun/tier/05/`. Re-read `EcoLazyEngine.{h,cpp}`, `EcoTiering.h` and
`test/jit-tier-tsan/` as 02 and 03 landed them before Step 4.

1. **Policy in `EcoTiering.{h,cpp}`.** Tests first (`test/jit/JitTieringTest.cpp`, new, in the
   `test` target's jit list, `test/CMakeLists.txt:172-184`): `parseTierPolicy("on"/"off")`, refusal
   of `"yes"`, `tierPolicyName`, and `resolveTierPolicy` for each reason this step produces
   (environment set and unset with `setenv` in a child scenario). Add the enum, functions, the
   constants of Provides, and `kTierSampleSignal` if 04 did not; create `EcoTiering.cpp` and add it
   to `EcoProgramLoader`'s sources (`runtime/src/codegen/CMakeLists.txt:824-...`). Check: tests pass.
2. **`SampleRing` and `UnitCodeIndex`.** New `runtime/src/jit/EcoHotSampler.{h,cpp}` with no LLVM
   or MLIR include (so `jit-tier-tsan`, built with g++, compiles it). Tests first in
   `JitTieringTest.cpp`: ring push/pop order, wrap-around, full → drop count, batch pop; index
   add/find on page and object boundaries, `kHostUnit` below, between and above records,
   `kEngineUnit`, overlap refused and counted, log-full behaviour with a small test capacity (a
   constructor argument, not a global). Extend `test/jit-tier-tsan/` with two cases: one thread
   `add`s 100,000 records while another calls `find` in a loop; one producer thread pushes a
   million entries while a consumer pops (the handler's producer stands in as a thread). Check:
   unit tests pass; `jit-tier-tsan` clean.
3. **`HotSampler`.** Tests first, each in a child scenario (dispositions and timers must not
   leak): (a) a thread spins for 300 ms of CPU in a loop; the sampler on it with a stub index
   (`find` → unit 0) yields samples whose total weight is within 15 % of the thread's CPU time
   (`clock_gettime(CLOCK_THREAD_CPUTIME_ID)`) and at least one sample with weight > 1 if the tick
   is coarser than the period (records the measured mean weight); (b) a thread that sleeps 300 ms
   gets no sample; (c) `kill(getpid(), 61)` and `sigqueue` with another value are counted as
   strays and stored nowhere; (d) `stop` then a second `start` (new generation) works, and an
   instance queued before `stop` is a stray; (e) a failed `sigaction` precondition (a foreign
   handler installed) gives `Timer` and leaves the foreign handler alone; (f) the
   `SIGEV_THREAD_ID` shim compiles and works (glibc here; musl in the Docker check); (g) entries of
   an earlier generation left in the ring (pushed by hand) are discarded by the next `start`'s
   monitor and counted as strays; (h) `onSample` called directly on a second thread with a forged
   `SI_TIMER` siginfo of the current generation is a stray (the tid check; fails without it);
   (i) the engine-level case of 4 below. Then implement
   Designs 2, 3, 5, 6 (the monitor with an injectable clock and attributor for the tests). Check:
   tests pass, `jit-tier-tsan` clean.
4. **Engine plumbing.** Tests first in `test/jit/JitTieringTest.cpp` with the JIT test support
   (`test/jit/JitTestSupport.hpp`): load a small program whose `main` spends about 200 ms in one
   function (a loop over a list) with `LoadOptions::tier = On`, `ECO_RUN_UNIT_LOG` set to a
   temporary prefix; after `finishForExit`: `hot.csv` exists, its first unit by `cpu_s` is the
   loop's unit, `state` of that unit is `over` with the default theta; `events.csv`'s first line
   has `tier=on tier_hot_ms=10`; `lazyTotals().tierSamples > 0`. With `tier = Off`: no `hot.csv`,
   `tier=off`, totals 0. Then: `LoadOptions::{tier, tierHotNs}`, `LazyEngineOptions::{tier,
   tierHotNs}`, `LinkedProgram::{tier, tierOff}`; `loadProgram` resolves (Design 7) and reserves
   the signal for test hosts; `LazyEngine::create` makes the `UnitCodeIndex` (when on) and
   registers it on 03's publication hook (`add(codeLo, codeHi, unit, tier)`) with
   `addPublishHook` inside `create`, before the caller's `LazyEngineOptions::publishHooks`, so it
   sees `start()`'s publications too (R-D, Part 10 B1; `loadProgram` gives no caller a moment
   between `create` and `start`, `EcoProgramLoader.cpp:254-259`); `start` adds the
   stub range; `markMainStarted` starts the sampler and the monitor; `finishForExit` stops them and
   writes `hot.csv`; `totals()` merges the sampler's counters; the first-line keys; the stale
   `hot.csv` removal; `UnitLog::writeAll` retries `EINTR`; the cache report's `write`
   (`EcoRunCache.cpp:450-470`, 04's row M27) gets the same `EINTR`/short-write loop. Two more
   tests: an engine with tiering on destroyed without `finishForExit` (the monitor running) joins
   the monitor and deletes the timer in `~LazyEngine` (ASan build: no use-after-free; the sampler's
   `running()` is false afterwards); `resolveTierPolicy` with an injected `TracerPid` of 1 gives
   `Debugger` and with 0 gives `On` (D16). Check: tests pass; tier-off unit logs are
   byte-identical to before apart from the two appended first-line pairs.
5. **`applyLoadFlags --tier=`.** Test first (`JitTieringTest.cpp`): `--tier=on` and `--tier=off`
   set `LoadOptions::tier`; `--tier=maybe` fails with the extended "accepted:" list. Change
   `EcoProgramLoader.cpp:109-135`. Check: test passes.
6. **`eco-run` driver.** Tests first in `test/eco-run/run-eco-run-tests.sh` (new cases, beside the
   speculate cases): `--tier=on --verbose` prints `eco-run: tier: on (sampling only, hot 10 ms)`;
   `--tier=on --tier=off` prints `off (--tier=off)`; `ECO_RUN_TIER=on` without the flag is on and
   `--tier=off` beats it; `ECO_RUN_TIER=maybe` exits 125 with one `eco-run: ECO_RUN_TIER: ...`
   line; `ECO_RUN_TIER_HOT_MS=x` the same; `--eager --tier=on` is `off (eager)`;
   `--report-lowering` with `--tier=on` has both rows; `ECO_RUN_UNIT_LOG` with `--tier=on` writes
   `hot.csv`; outputs identical with and without `--tier=on` for the script's programs. Then
   implement Design 7 in `EcoRunDriver.{h,cpp}` and the reservation in `runTool`; Design 8 in
   `JitCrashReport.cpp`. Check: `run-eco-run-tests` passes; `check-run-cache-env` passes.
7. **14's reader.** `benchmarks/eco-run-r14-selftest.py` gains a case whose `events.csv` first line
   carries `tier=on tier_hot_ms=10` and whose prefix has a `hot.csv`: the reader's results are
   unchanged (index 3.5's rule; `tier` rows arrive with 06, whose self-test case 06 adds). Check:
   the self-test passes.
8. **Invariants and docs** (section below).
9. **Measurements** (unloaded machine, index Part 5 rules: load below 1.5 at the start of each row,
   record `llvm_assertions`, the `eco-run` sha256, flags, environment, CPU count and affinity,
   compile threads and `spec_threads`; scratch under `/tmp/ecorun/tier/05/`; nothing under
   `local-dev/`):
   - **M1 granularity** (development set): Bench `json=25000 --warmup 262 --runs 10` under
     `eco-run --optimize --tier=on --verbose` with `ECO_RUN_UNIT_LOG`; from `hot.csv`'s first line
     the mean weight `weight / samples` and so the effective period; repeat with
     `kTierSamplePeriod` unchanged (no tuning here). Records the effective tick.
   - **M2 cost** (development set): the same Bench row once with `--tier=off` (the recorded
     baseline) and once with `--tier=on` (index Part 5: measure once, no alternating re-runs),
     comparing the medians of the 10 timed runs; and the Hello build (P_short, opt) once each.
     Compared with 01's P8.
   - **M3 agreement** (evaluation set, as 00 and 01 use the compiler: nothing is tuned on it): the
     optimized self-build at `-O0` with `--tier=on` and `ECO_RUN_UNIT_LOG`, under 14's perf command
     (`eco-run-r14.py run_one(..., perf=True)`), its samples reduced by `reduce_perf`; per unit,
     perf's time against `hot.csv`'s `cpu_s`; Spearman's rho over units with perf time at least
     50 ms; the totals; the recall of units over 2 x theta by perf among `over` units. Also reported
     (not a bar): rho against 00's `opt-O0-long-perf` attribution (a different run). A small script
     `benchmarks/eco-run-tiering-hotcheck.py` (with a self-test on a synthetic pair) computes it.
   Results into this plan's "As built" section (small tables only).
10. **Legs** (Gates), once each.

---

## Tests

| where | what |
|---|---|
| `test/jit/JitTieringTest.cpp` (new) | policy parse and resolution; ring; index; sampler in child scenarios; engine end to end with `hot.csv`; `applyLoadFlags --tier=` |
| `test/jit-tier-tsan/` (03's; extended) | `UnitCodeIndex::add` against `find`; ring producer against consumer |
| `test/eco-run/run-eco-run-tests.sh` | `--tier`, `ECO_RUN_TIER`, `ECO_RUN_TIER_HOT_MS`, `--verbose` lines (incl. `tier: off (default)`), report rows, `hot.csv`, identical outputs; the script's unset block (`:36-42`) gains `ECO_RUN_TIER` and `ECO_RUN_TIER_HOT_MS` so a developer's environment cannot change the default cases (the sampling leg sets them after the block) |
| `benchmarks/eco-run-r14-selftest.py` | reader unchanged on a tiering-on log |
| `benchmarks/eco-run-tiering-hotcheck.py` (self-test) | the M3 computation |
| sampling legs (Gates) | the engine legs with sampling on: identical outputs |

---

## Acceptance criteria

1. All tests above pass; `jit-tier-tsan` clean; `check-run-cache-env` passes.
2. With tiering off (the default): every engine leg unchanged; tier-0 and AOT objects
   hash-identical to the step's start; unit logs identical apart from ` tier=off tier_hot_ms=10`
   on `events.csv`'s first line.
3. With sampling on (`ECO_RUNNER_FLAGS=--tier=on` for the JIT E2E suite and stress,
   `ECO_RUN_TIER=on` for `run-eco-run-tests`): outputs identical to the tiering-off legs.
4. **Cost (M2):** the index's single sampler-cost bound (Part 5, "Sampler cost", review A7):
   Bench json median with `--tier=on` at most 1.01 x `--tier=off`, Hello build within 1.01 x. 01's
   P8 figure is information only; it does not loosen the bound (if P8 measured more than 1 %, the
   period is the lever, 09 Design 2 item 1). Measured
   as interleaved on/off pairs (index Part 5 measurement rules, ruling R-H), at least 10 pairs; the
   bar is met when the median ratio of the pairs is within it. If the run-to-run spread of the
   off/off control pairs is above half the bar (0.5 %), the bar cannot be decided at that size:
   repeats are added until twice the spread is below the bar, or the criterion is reported
   undecided to 09 (never passed on noise). A miss or an undecided result is recorded and carried to
   09 and the series' final decision record; it does not stop this step (user ruling U3, index
   Part 9); 09's period choice is the lever.
5. **Agreement (M3):** Spearman's rho at least 0.9 between `hot.csv` and the same run's perf
   attribution over units with at least 50 ms of perf time; the sum of `cpu_s` over units within
   5 % of perf's unit time; every unit with at least 2 x theta + 4 x the measured effective period
   of perf time is `over` (recall 1.0; a miss fails the criterion; the margin absorbs one tick's
   granularity and is the only allowance). Rho against 00's run reported.
6. **Granularity (M1)** recorded: the effective period and the mean weight; if the effective period
   is above 10 ms, an open question to 09 (theta may need to rise).
7. Dropped samples 0 on M3's run (the ring never filled), strays 0, overlaps 0, log full 0.

---

## Invariants and documentation

**New row** (six fields, no `;` inside a field), after SYS_013:

```
SYS_014;Runtime;JitHotSampling;enforced;HOT DETECTION BY SAMPLING THE MUTATOR (plans/eco-run-tiering-05-hot-sampler.md). With tiering on (--tier=on or ECO_RUN_TIER=on or ECO_RUNNER_FLAGS --tier=on and not eager and Linux x86-64) the lazy engine's HotSampler arms at markMainStarted on the mutator a POSIX timer on the mutator's own CPU-time clock (pthread_getcpuclockid) with SIGEV_THREAD_ID naming the mutator and the reserved signal kTierSampleSignal (SYS_013) and period kTierSamplePeriod. Its handler is async-signal-safe: it ignores an instance whose si_code is not SI_TIMER or whose value is not the run's generation or that arrives on a thread other than the mutator (gettid) and otherwise stores the interrupted pc and 1 + si_overrun and the generation into a single-producer single-consumer ring of kTierSampleRing entries (a full ring drops and counts) and never calls libunwind or allocates or locks. A sample weighs (1 + overrun) x kTierSamplePeriod of mutator CPU. One monitor thread (not a compile thread) blocks every signal except SIGSEGV SIGBUS SIGILL SIGFPE SIGABRT SIGTRAP and SIGSYS and every kTierMonitorPeriod drains the ring (discarding entries of another generation) and attributes each pc through UnitCodeIndex (an append-only record log written under the link lock by the publication hook before any slot store and read only by the monitor) to a unit or to engine (the stub block) or host (anything else) as eco-run-r14.py does and sums each unit's sampled CPU against kTierHotCpu. It never touches the Elm heap and never takes the link or slab or stack-map lock. finishForExit deletes the timer first then stops and joins the monitor then writes <prefix>.hot.csv when ECO_RUN_UNIT_LOG is set, and the engine's destructor does the same stop (without the file) before the scheduler and the index are freed. The ring and the counters and the handler are never freed or uninstalled. eco-run reserves kTierSampleSignal before main whether tiering is on or not.;runtime/src/jit/EcoHotSampler.cpp, runtime/src/jit/EcoTiering.h, runtime/src/jit/EcoLazyEngine.cpp, test/jit/JitTieringTest.cpp
```

No existing row changes in this step (HEAP_102's lock rules are untouched: the hook runs under the
link lock and does an append; 06 amends HEAP_102/103).

**Docs.**

- `docs/eco-run.md`: options (`--tier=off|on`, "samples only in this version"), environment
  (`ECO_RUN_TIER`, `ECO_RUN_TIER_HOT_MS`), the unit log's `hot.csv`, and the declared difference:
  "`eco-run` reserves real-time signal 61 for its sampler; an embedded `SignalService` cannot
  subscribe it. Elm programs can subscribe only `SIGINT`, `SIGTERM` and `SIGWINCH`, so no Elm
  program sees a difference" (04's Index issue 4).
- `docs/eco-run.md`, debugging: tiering is off under a tracer (D16, reason `debugger`); a debugger
  attached later sees signal 61: gdb `handle SIG61 nostop noprint pass`, lldb `process handle
  SIG61 -s false -p true -n false` (review ruling R-E). Every test that runs a tiering program
  under gdb passes the gdb line.
- `eco-run --help` (usage text, Design 7).
- `docs/options.md`: no change until 10 (`eco run` passes nothing new).
- `design_docs/theory/backend/native-drivers.md`: one paragraph on the sampler beside the
  speculation paragraph (where 06's lazy-engine text lives; **UNVERIFIED** location of that
  paragraph, checked at writing time).

---

## Gates

Once each, output to files under `/tmp/ecorun/tier/05/`, read from there:

- the new tests (`build/test/test --filter <JitTiering names>`), `jit-tier-tsan`,
  `check-run-cache-env`, the r14 self-test, the hotcheck self-test;
- the engine legs: `build/test/test` (JIT E2E), `build/test/stress-test`, one tiny-nursery
  `stress-test` run, `run-eco-run-tests`, the `test/jit` unit tests;
- the **sampling legs**: the same engine legs once more with `ECO_RUNNER_FLAGS=--tier=on` (and
  `ECO_RUN_TIER=on` for `run-eco-run-tests`), once of them under `ECO_GC_WALK_CHECK=1`; outputs
  must equal the tiering-off legs;
- AOT objects hash-identical to the step's start.

Measurements M1-M3 follow Part 5's rules (unloaded machine, once each). On the user's go only:
`full`, Gate B2, the static musl Docker check (the `SIGEV_THREAD_ID` shim and `REG_RIP` under
musl), Mac and Windows builds (compile only; tiering off, reason `platform`). The step lands
`partial` with `remaining` naming them if the targeted legs are green and those are owed.

---

## Risks and fallbacks

| risk | shows as | what to do |
|---|---|---|
| the tick is coarse (4 ms or 10 ms), so a 10 ms theta is 1-3 samples | M1; noisy `over` set in M3 | overrun weights keep the CPU sum right; 09 tunes theta and period on the development set; a unit must still reach theta in sampled CPU, not in sample count |
| a sample's PC lands in runtime code called from a unit (allocation, kernels) and counts for host | M3 host share | the same attribution as 14's model (IP only); a caller walk would need frame reading in the handler (rejected: unsafe outside JIT frames) |
| `SIGEV_THREAD_ID` or `REG_RIP` spelled differently under musl | build failure in the Docker check | the shim of Step 3; tiering off on that build (`platform`) until fixed |
| seccomp (Docker's default profile) forbids `timer_create` on a thread CPU clock | probe fails | tiering off, reason `timer`; **UNVERIFIED** whether Docker's default profile allows it |
| the monitor is starved on a loaded small machine | samples queue, ring fills | 4096 entries cover 16 s at 4 ms; drops are counted; 09's 4-CPU row |
| an object's code ranges are not contiguous, so 03's one bounding range covers another object's code | overlaps counted | overlaps > 0 fails Acceptance 7; then the index's hook rule (one bounding range per object) is wrong and comes back to the index (one call per code range) |
| the sampler perturbs the run (signals on the mutator) | M2 above the bar | recorded (U3: no stop); raise the period (fewer signals) before 06 if that meets it; the bound is the index's Part 5 "Sampler cost" (01's P8 is information) |
| a blocking call 04 missed meets a sample | an E2E failure under the sampling legs | 04's procedure: reproduce, test, fix |

---

## Contract changes

Applied to the index on 2026-12-18 (review E, Part 10): `tierOffName(TierOff)` spells every reason,
those 06 produces included; `resolveTierHotNs(std::optional<uint64_t> requested, std::string &error)
-> uint64_t` is the one reader of `ECO_RUN_TIER_HOT_MS`; `resolveTierPolicy`'s full signature (index
3.1). Earlier: `hot.csv`'s first line and `over_s` (index 3.5, R28). Nothing else.

## Open questions for the master

Ruled in the index, 2026-12-18 (Part 9):

1. **`state` in `hot.csv`:** `cold` / `over` in this step; 06 switches the column to
   `tierStateName` values.
2. **Monitor and the crash reporter:** registered like a compile thread (Design 5); 08's SYS_011
   row covers it.
3. **Reserve 61 with tiering off:** yes, `eco-run` reserves it always; test hosts only when tiering
   is on.

---

## Index issues

1. Owners of the option fields: resolved in the index, 2026-12-18.
2. `resolveTierPolicy` and `TierOff`: resolved in the index, 2026-12-18.
3. Dropped samples (`tierSamplesDropped`): resolved in the index, 2026-12-18.
4. The publication hook's range: resolved in the index, 2026-12-18 (once per code-unit object,
   lowest start to highest end; one link's code is contiguous).
5. `hot.csv`'s format: resolved in the index, 2026-12-18.
6. `EcoRunCacheEnv.def`: resolved in the index, 2026-12-18.
7. `kTierSampleSignal`'s home: resolved in the index, 2026-12-18.

---

## UNVERIFIED items (summary)

- `CONFIG_HZ` of the measurement machine and the effective sampling period (M1 measures it).
- `sigev_notify_thread_id` / `_sigev_un._tid` and `uc_mcontext.gregs[REG_RIP]` under musl and older
  glibc (Step 3 shim and tests; musl in the Docker check).
- Docker's default seccomp profile and `timer_create` on a thread CPU clock.
- The paragraph location in `design_docs/theory/backend/native-drivers.md`.
- The pattern names used with `--filter` for the new tests (checked when the tests are added).

---

## As built (2026-12-19)

Everything in the Goal is built and its targeted tests are green; the held gates are in the front
matter. The step report (`/tmp/ecorun/tier-build/reports/step05.md` during the build) has the test
counts and the full measurement tables. Coordinator rulings acted on: R-B1 (theta stays the
provisional 10 ms), R-B4 (overrun weights; what the period means, below), R-B5 (scratch under
`/tmp/ecorun/tier-build/step05/`), R-B8 and R-B9 (load gate only; the untiered self-compile check),
R-B11 (the structure phase 6.5 asks of this step, below), R-B12 (the debugger commands in
`docs/eco-run.md`), U3 (the sampler-cost bound is recorded, not a stop). Step 04's hand-overs: M21
(`UnitLog::writeFd`) and M27 (`EcoRunCache.cpp` `writeLine`) now loop on `EINTR` and short writes.

### What `kTierSamplePeriod` means (R-B4)

The kernel expires a CPU-time timer on its scheduler tick, so it sends **at most one signal per
tick** (4 ms here, `CONFIG_HZ=250`) whatever interval is asked, and reports the expirations it
folded as the overrun. So `kTierSamplePeriod` (1 ms) is the timer's interval and the **unit of
weight**: a signal stands for `1 + overrun` periods of mutator CPU, and the sum of weights times
the period is CPU time. It is **not** the time between signals. A period below the tick costs no
extra signal and buys no resolution; only a period above the tick lowers the signal rate. Measured:
mean weight 3.96 to 4.00 at 1 ms, so the effective period is 4 ms. Step 09's "period lever" can
therefore only act above 4 ms on this kernel. No code and no test assumes one signal per period;
`SamplerWeights` checks that sampled CPU, not the signal count, follows CPU time.

### Structure: a hot source behind the monitor (R-B11, phase 6.5 "Requires of 05")

The plan's one class `HotSampler` landed as three, all in `runtime/src/jit/EcoHotSampler.{h,cpp}`
(LLVM-free):

| name | what |
|---|---|
| `HotSource` | the seam: `start(std::string &why)`, `stop()`, `poll(nowNs, std::vector<HotVerdict>&)`, `name()`, `describe(HotLog&)`, `score(unit)`, `totals()` |
| `HotSampler : HotSource` (name `sample`) | signal action, timer, handler, ring, `UnitCodeIndex` attribution, theta; also `unitCpuNs`, `unitSamples`, `weight`, `strays` |
| `HotMonitor` | the thread; holds a `HotSource&`; `overAt(unit)`, `setOverListener(fn)`, `unitsOver()`, `startedNs()`, `pollNow()` |
| `formatHotCsv(log, monitor, mainNs, state)` | `hot.csv` from `describe`'s output |

Differences from the plan's Provides, all structure only: `overAt` and `setOverListener` are on
`HotMonitor`, not `HotSampler`; `HotSampler::start` takes `std::string &why` (index and
configuration go to the constructor); `LazyEngine::create` is the one place that names
`HotSampler`. A source that fails to start leaves the run untiered: `TierOff::Timer`, with the
source's text in `LazyEngine::tierOffDetail()`; `eco-run --verbose` prints `eco-run: tier: off
(timer)` and a second line `eco-run: tier: sample source: <why>` (an addition to Design 7).

### Other differences from the plan

- `TierOff` has a twelfth enumerator `None` (the value when tiering is on).
- `resolveTierPolicyWith(..., const TierProbes &, ...)` is the testable core; `resolveTierPolicy`
  calls it with `processTierProbes()`. `LazyEngineOptions` also carries `tierOff`.
- `resolveTierHotNs`'s `requested` is in nanoseconds (the hosts convert).
- `hot.csv` is written once, at exit; a stale one is removed when the unit log is opened, so a run
  with tiering off never leaves an old file beside its log.
- **The storm hook and the sampler never share a run.** The test hook `ECO_TEST_SIGNAL_STORM_HZ`
  installs its handler on signal 61 first (in `runOnThisThread`); `HotSampler::start` refuses a
  signal that has a handler other than its own, so under the storm a run asked to tier goes on
  untiered with reason `timer` and detail `signal 61 has another handler`. `run-eco-run-tests`
  expects exactly that when the storm variable is set. For step 10: a default-on tier under the
  storm leg tests no tiering. (Obsolete since step 07 and user ruling U6: the default detector
  counts and uses no signal, so a counting run tiers under the storm; only the test host's sampler
  still refuses. `test/scripts/run-signal-storm.sh` expects exactly that, checked in step 10.)
- Tests were written beside the code, not before it. The "seen failing" evidence is a mutation
  run: with the handler's thread check removed, the weight forced to 1 and the generation check
  removed, `SamplerWeighsCpu`, `SamplerWeights` and `SamplerStrays` failed, and passed again on
  the restored source.
- Test (d) of the plan (a late instance after `stop`) uses a forged late instance: Linux
  `timer_delete` discards a pending instance, so a real one cannot be produced on demand.
- `SamplerSkipsBlockedThread` asserts sampled CPU at most the thread's CPU time plus one period,
  not "no sample": a thread that blocks still spends a little CPU.
- `test/scripts/check-run-cache-env.py` classifies two new file sites (`hot.csv`, an output; the
  `/proc/self/status` read of D16).
- `docs/options.md` gained rows for `ECO_RUN_TIER` and `ECO_RUN_TIER_HOT_MS` (the plan said no
  change; the page's table lists every `ECO_RUN_*` variable).
- New target `run-eco-run-tests-sampling` (the script with `ECO_RUN_TESTS_TIER=on`, which sets
  `ECO_RUN_TIER=on` for every run); `jit-tier-tsan` has the arms `index` and `ring`.

### Measurements (2026-12-19; 12 CPUs, LLVM assertions off, `eco-run` sha256 `40baeb1fc339a5aa`, load gate below 1.5 at every start, serial)

**M1 granularity.** Mean weight 4.00 on Bench json (10 runs, about 3,980 signals each), 4.01 on
the self-build (28,981 signals): the effective period is 4.0 ms, the scheduler tick. On the Hello
build the mean weight is 4.8 (165 signals for 0.8 s of mutator CPU): a thread that runs in bursts
shorter than a tick collects expirations until a tick finds it running, and one signal then
carries them all. The sum stays right; the attribution of that signal is to one address.

**M2 cost** (Acceptance 4), 10 blocks of on, off and a second off per workload, order rotated:

| workload | measure | on/off, median of pairs | off/off, median distance from 1 | verdict |
|---|---|---|---|---|
| Bench json, `--optimize` | median of the 10 timed runs | 0.992 | 3.2 % | undecided |
| Bench json | user+sys CPU of the process | 1.003 | 0.7 % | undecided |
| Hello build, `-O0` | wall | 1.003 | 0.8 % | undecided |
| Hello build | user+sys CPU | 0.997 | 0.6 % | undecided |

The off/off spread is above half the bar (0.5 %) everywhere, so by the criterion's own rule the
bar is not decided at this size; it goes to 09 undecided, not passed. No row shows a cost. A
microbenchmark of the sampler alone (one thread, fixed work, alternately sampled and not, 100
rounds, off/off spread 0.1 %) gives the figure the benchmarks cannot: **0.79 % more thread CPU
with the sampler on at the 4 ms effective period, about 31 us per signal**, the same with and
without a draining thread, and 0.20 % at a 16 ms period. So the cost is per signal, it is under
the 1 % bound at 250 signals a second, and a period above the tick lowers it in proportion. perf
attributes under 0.1 % of that loop's cycles to the kernel and the handler, so where the 31 us go
is not explained.

**M3 agreement** (Acceptance 5 and 7), the optimized self-build at `-O0` under perf (997 Hz):

| | same run | 00's run |
|---|---|---|
| Spearman's rho, units with at least 50 ms of perf time | 0.956 (264 units) | 0.957 (266 units) |
| unit time, `hot.csv` / perf | 84.47 s / 84.04 s = 1.005 | 1.010 |
| recall above 2 x theta + 4 effective periods (36 ms) | 339 of 339 | 341 of 341 |
| dropped, strays, overlaps, log full | 0, 0, 0, 0 | |

All of Acceptance 5 and 7 hold. Host share: 27.1 % by `hot.csv`, 27.4 % by perf. At theta itself
the set is noisy, as the risk table expected: of 863 units `over`, 150 have under 10 ms by perf
(38 under 4 ms: three signals, or one heavy one, in a unit perf barely saw), and 168 units with
at least 10 ms by perf (none above 32 ms) are not `over`. The `over` units hold 89 % of perf's
unit time. For 06 and 09: about one tier-up in six would go to a unit below theta.

**Self-build with sampling on, no tier-up** (output equal to the compiler MLIR in every row;
off, on, on, off per level):

| level | off wall s | on wall s | on/off | off CPU s | on CPU s | peak RSS GiB off / on | signals | overruns | dropped |
|---|---|---|---|---|---|---|---|---|---|
| `-O0` | 150.56, 150.73 | 149.13, 151.37 | 0.997 | 274.88, 271.48 | 269.49, 270.37 | 10.09 / 10.06 | 28,616; 29,118 | 85,994; 87,615 | 0 |
| `-O2` | 142.19, 141.57 | 142.28, 142.83 | 1.005 | 385.08, 384.73 | 384.34, 387.29 | 10.10 / 10.03 | 15,424; 15,523 | 46,524; 46,694 | 0 |

The off rows are R-B9's untiered check: inside the references (149-151 s and 142-144 s; the second
`-O2` row is 0.3 % below). 01's prototype measured +1.24 % for its sampler on the `-O0` row; here
the difference is inside the two rows' spread. jit-core (26 workloads, `-O2`, off, on, on, off):
geomean 87.72, 88.28, 89.54, 89.51 ms, on/off 1.003 (01: +0.30 %); the two off rows differ by
2 %.
