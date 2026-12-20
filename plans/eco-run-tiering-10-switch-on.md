---
status: partial
updated: 2026-12-20
remaining: "Built and measured; the decision record is plans/eco-run-tiering-decision-record.md. Open: the user's keep-or-drop and the other decisions of that record's section 7; the held gates (--target full, check, bootstrap, whole build/test/test, stress, run-jit-run-e2e-tier and run-jit-run-e2e over the whole corpus, run-eco-run-cli-tests with its new case opt-explicit-O2, the static musl Docker image, macOS, Windows); tests not written (FactsSerial, ASan DestroyWithoutFinish, fatal-in-tier-backend, the cache-store half of TierZeroAbiUnstable); three gdb tier-job cases still depend on timing; the proposed CI legs."
---

# `eco run` tiering 10: switch it on (defaults, `--optimize`, parity legs, docs)

Step 10, the last of the series indexed in `plans/eco-run-tiering.md` (the index; its Part 3 is the
contract and wins over this file on every name). Kind: **product**. The only step that changes a
default (index Part 2).

"Verified" means read in the code on 2026-12-18. Steps 00-09 do not exist yet when this plan is
written; facts about their code come from the index and are marked **(index)**; facts about today's
tree carry file:line. Anything not checked is **UNVERIFIED**.

---

## Goal

Make tiering the default of `--optimize` (D4, ruled by the user 2026-12-18, index Part 9 U1 as
amended by U3: whatever 09's bars say), and nowhere else; then hand the user the series' final
decision record for the keep-or-drop decision (item 6):

1. **A-opt (D4 (a), ruled):** `eco-run --optimize` starts every unit at `-O0` and tiers hot
   units to `kTierUpLevel`; `--optimize --tier=off` (or `ECO_RUN_TIER=off`, or any reason tiering is
   off) lowers every unit at `-O2`, today's meaning. `eco run --optimize` passes `--optimize`
   instead of `-O2`. Requires `eco::run::Options::optimize`, kept apart from `optLevel`.
2. **Dev mode stays off** (D4 as ruled): `eco-run` with no level, `-O0`, and `eco run` without
   `--optimize` do not tier by default, whatever 09's A-dev rows say (they are information for a
   later decision). `kDefaultTierPolicy` stays `TierPolicy::Off`, `--verbose` says `eco-run: tier:
   off (default)`, and `--tier=on` / `ECO_RUN_TIER=on` opt in.
3. **Parity legs** `tier-all` and `tier-half` in the gate of `plans/eco-run-jit-10-parity-gate.md`,
   on the test build's sync mode, with "tier-1 code ran" per tiered program (index Part 5, R-B);
   `tier-default` (the shipped binary with the shipped defaults, outputs only); `ECO_CAF_PERMANENT` on and `=0` under the tiny
   nursery with tiering forced; an `ECO_JIT_LINKER=rtdyld` leg.
4. **Docs and contract rows:** `docs/eco-run.md`, `docs/options.md`,
   `design_docs/theory/backend/native-drivers.md`, `plans/eco-run-jit.md` 3.2 and 3.5,
   `JIT_PARITY_001`, `SYS_010`.
5. **The user's full gate and bootstrap** recorded, or listed as remaining with `status: partial`;
   the index's status `done`.
6. **The final decision record** (index Part 5, "Final decision"): every bar PASS / FAIL on 12 and
   4 CPUs, 00's, 01's and 09's figures, the known costs (D17's `cold_hot_share`, D18's stack depth,
   RSS and tier background CPU, the sampler cost), the product choices that proceeded on their
   recommendations, and what was left UNVERIFIED; the keep-or-drop decision is the user's alone.
   Drop means, at the user's choice, that the branch is not merged or that the default is reverted
   to off (`--optimize` back to `-O2`, D4 (b)); this step does not design it.

### Non-goals

- `EcoRunner` and `ecoc -emit=jit` keep tiering **off by default for ever** (D10); only
  `ECO_RUNNER_FLAGS=--tier=on` turns it on there.
- No change to `-O<n>`'s meaning: "the base level of every unit"; `-O2` and `-O3` give today's lazy
  `-O2`/`-O3` with tiering off (reason `level`).
- No change to the front end's modes (`Config.devDefaults` / `Config.default`), to AOT `eco make`,
  to the cache key, or to any constant 09 froze.
- No tiering on macOS or Windows (`TierOff::Platform`, index non-goals).

---

## Depends on / provides

### Depends on

| from | what |
|---|---|
| 09 | the A-opt and A-dev verdicts and every bar's figures (evidence for the final decision record; no gate, U3), the stack check, any minimum-CPU proposal; frozen constants |
| 05, 06 | `TierPolicy`, `resolveTierPolicy(requested, lazy, baseLevel, threads, error, &why)` (05's signature, index 3.1; 06 adds its checks) and `TierOff {Default, Flag, Environment, Level, Eager, Platform, OneThread, CoreSync, Timer, Census, Debugger}` in `EcoTiering.h` (`Platform` includes `!CoreSync::publicUnwinderLocked()`, DD2); `LoadOptions::{tier, tierHotNs}`; the test build `ECO_RUN_TIER_TESTING` (`eco-run-tiertest`, `ECO_RUN_TIER_TEST_SELECT=half\|list:<file>`, `ECO_RUN_TIER_TEST_SYNC=1`, `ECO_RUN_TIER_TEST_DRAIN=1`, and its per-program check `tierTestCheck`); `LazyTotals::{tierEntries, tierFirstCallsTier0}` and their unit-log form (below, Design 5); `--verbose` `eco-run: tier: on (...)` / `off (<reason>)`; unit-log `tier` rows with outcome `hot` **(index)** |
| 05 | `--tier=off\|on`, `ECO_RUN_TIER`, `ECO_RUN_TIER_HOT_MS`, `eco::run::Options::{tier, tierHotMs}`, `applyLoadFlags --tier=`, `kDefaultTierPolicy = TierPolicy::Off`; D16 (`TierOff::Debugger` under a tracer) and the gdb/lldb `SIG61` paragraph of `docs/eco-run.md` **(index)** |
| 03 | `eco::jit::CoreSync::registerProcess()` **(index)** |
| 10 of the JIT series | the parity runner (`test/aot_e2e_main.cpp`), `ECO_RUN_EXTRA_FLAGS`, `ECO_RUN_E2E_TAG`, `ECO_RUN`, the targets `run-jit-run-e2e`, `run-jit-run-e2e-gc` (verified, Current state) |

### Provides

| thing | name |
|---|---|
| driver option | `eco::run::Options::optimize` (`bool`) (index 3.1, owner 10) |
| default | `kDefaultTierPolicy` stays `TierPolicy::Off` (index 3.1, D4 as ruled); `--optimize` maps `Default` to `On` (Design 2) |
| run-level choice | `eco::run::RunLevel chooseRunLevel(const Options &, const TierInputs &)` in `EcoRunDriver.{h,cpp}` (pure; tested) |
| pre-flight | `eco::jit::tierPreflight(std::string &reason) -> std::optional<TierOff>` in `EcoTiering.{h,cpp}` (CoreSync registration and a timer probe before the base level is chosen; Design 3; contract change, Index issues 2) |
| launcher | `eco::platform::EcoRunRequest::optimize`; `ecoRunArgv` sends `--optimize` instead of `-O<n>`; `kEcoRunOptimizeLevel = -2` accepted by `eco_native_run_jit` (Design 4) |
| runner option | `aot-e2e-runner --require-hot` / `ECO_RUN_E2E_REQUIRE_HOT=1` (Design 5: "tier-1 code ran" from the unit log) |
| target | `run-jit-run-e2e-tier` (the tier parity legs, `tier-default` and the tier gc legs; not in `full`) |
| rows | `JIT_PARITY_001` and `SYS_010` amended |

---

## Current state (verified 2026-12-18)

### `eco-run`'s level today

- `Options` has one level field: `unsigned optLevel = 0; // -O0..-O3 or --optimize (-O2)`
  (`runtime/src/jit/EcoRunDriver.h:45`); no `optimize`, no `tier` yet (05 adds `tier`, `tierHotMs`).
- `parseCommandLine`: `-O<n>` sets `optLevel` (`EcoRunDriver.cpp:496-499`); `--optimize` sets
  `optLevel = 2` (`:500-505`), "the later of it and -O<n> wins".
- `prepareProgram` copies it to `jit::LoadOptions::optLevel` (`:774-775`); `--verbose` prints
  `eco-run: preparing <path> at -O<n>` (`:916`) **before** `prepareProgram` and the lazy line
  (`:917-924`).
- Usage text: `-O0 | -O1 | -O2 | -O3  level of every unit (default 0, as eco's dev mode)` and
  `--optimize  same as -O2 ...` (`:615-619`).
- `run-eco-run-tests.sh:213-226`, case `opt-level`: no level -> `-O0`, `--optimize` -> `-O2`,
  `--optimize -O1` -> `-O1`, `-O1 --optimize` -> `-O2`, read from the `preparing` line; the help text
  must mention `--optimize`.
- Test hosts: `LoadOptions::optLevel = 2` by default (`EcoProgramLoader.h:48`); `EcoRunner` reads
  `ECO_RUNNER_FLAGS` once through `applyLoadFlags` (`runtime/src/codegen/EcoRunner.cpp:102-108`;
  `EcoProgramLoader.cpp:109-138`, today `-O<n>`, `--eager`, `--jit-threads=`, `--speculate=`).
- Compile threads before load: `effectiveJitThreads(options.jitThreads, availableCpuCount())`
  (`EcoProgramLoader.cpp:202`; `EcoUnitScheduler.cpp:59-64`), callable from the driver, so the
  `OneThread` reason can be decided before `loadProgram`.

### `eco run`'s hand-over today

- The front end decides the level: `Terminal.Make.handleRunOutput` returns
  `Just ( nativeSettings ctx.ecoConfig.native, launch )` (`compiler/src/Terminal/Make.elm:947`);
  `nativeSettings` copies `native.optLevel` (`:663-677`). `native.optLevel` is the merged setting:
  mode default (`Config.defaultNative.optLevel = 2`, `compiler/src/Compiler/Config.elm:691-696`;
  dev: `0`, `:861`), then `eco-config.json`, `ECO_OPT_LEVEL`, `--opt-level`/`-O`
  (`compiler/src/Builder/Eco/Config.elm:286`). Whether it was set explicitly is not kept.
  `BuildContext` has `desiredMode : DesiredMode` (`Make.elm:342-359`), `DesiredMode = Debug | Dev |
  Prod { debugAllowed : Bool }` (`:304-307`).
- `Eco.NativeDriver.runJit settings launch` passes `settings.optLevel` as the kernel's first
  argument (`eco-kernel/src/Eco/NativeDriver.elm:174-188`); the C++ kernel
  `Eco_Kernel_NativeDriver_runJit(int64_t optLevel, ...)` (`eco-kernel/src/eco-kernel/
  NativeDriverExports.cpp:34-40`) and `runJitBody` (`NativeDriver.cpp:150-...`) pass it through to
  `eco_native_run_jit(..., int optLevel, ...)` (`runtime/src/codegen/EcoNativeAPI.h:102-105`), which
  puts it in `EcoRunRequest::optLevel` (`runtime/src/codegen/EcoRunLaunch.cpp:79-83`).
- `ecoRunArgv` sends `-O<min(n,3)>` when `optLevel >= 0` (`runtime/src/platform/EcoRunLaunch.hpp:
  159-188`); a negative level is left out.
- `NativeDriver.cpp` and `NativeDriverExports.cpp` are pinned by sha256 for three kernels in
  `compiler/src/Compiler/Monomorphize/Solver/kernel-license-files.csv` (checked by
  `kernel-license-check`, in ALL; `test/scripts/check-kernel-license-manifest.sh`): any edit to them
  needs a re-audit row (09 of the JIT series did one).
- Tests of the hand-over: `test/platform/EcoRunLaunchTest.cpp:123-175` (`ecoRunArgv`);
  `test/scripts/check-eco-run-cli.sh` (target `run-eco-run-cli-tests`, run last by `bootstrap`,
  `compiler/CMakeLists.txt:1328-1334`): `argv-contract` expects `-O2` for `eco run --optimize`
  (`:302-303`), `dev-*` expects `-O0` (`:324`), `settings-env` / `settings-flag` expect `-O1` / `-O3`
  (`:332-334`).
- `SYS_010` (`ExecHandOver`, 6 fields) says "Of the lowering options eco run passes eco-run only
  -O<n>" (`design_docs/invariants.csv`).

### The parity gate today

- `run-jit-run-e2e` runs `aot-e2e-runner --engine=${ECO_RUN_E2E_ENGINE:-parity}
  --eco-run=<eco-run>` then the census, process script and controls (`CMakeLists.txt:2037-2045`);
  `run-jit-run-e2e-gc` the same under `test/support/heap-tiny-nursery.json`, parity only
  (`:2046-2052`). The runner passes `-O2` (`-O0` in dev mode) then the forwarded flags
  (`ECO_RUN_EXTRA_FLAGS`, `--eco-run-flag`), last wins (`aot_e2e_main.cpp:1151-1225`; plan 10 of
  the JIT series Design 2, 2a); `ECO_RUN=<path>` replaces the binary; every child inherits the
  runner's environment.
- Per child the runner builds an extra environment vector (`run_program`,
  `aot_e2e_main.cpp:620-655`: `ECO_TEST_PORT`, `-- ENV:` lines), so a per-program variable is
  possible. It unsets `ECO_RUN_REPORT_LOWERING` and sets `ECO_RUN_CRASH_REPORT=0` (`:1479-1484`), and
  compares merged stdout and stderr: a report on stderr would break parity, so a `Hot` count cannot
  come from the lowering report there.
- `ECO_RUN_UNIT_LOG=<prefix>` writes five CSV files and prints nothing unless a file cannot be
  created (`EcoLazyEngine.cpp:112-138, 290-296`).
- `JIT_PARITY_001` (6 fields) lists the legs lazy, `--eager`, one function per unit with walk check,
  `--speculate=off`, speculation forced.
- `ECO_CAF_PERMANENT` starting with `0` disables CAF promotion (`runtime/src/allocator/
  PermanentSpace.cpp:87`); `ECO_JIT_LINKER=rtdyld|jitlink` (`EcoJITLink.cpp:343-358`).

### Docs and contract rows that state today's meaning

- `docs/eco-run.md:32-46` (dev and optimized mode: "`--optimize` for `-O2`"), `:357-358` and
  `:373-374` (the option table and "for the level, `--optimize` counts as `-O2`").
- `docs/options.md:111-123` ("`eco run` always passes its level to `eco-run` as `-O<n>`";
  "`--optimize` is `-O2`").
- `plans/eco-run-jit.md` 3.2 (`:584-650`) is already stale (default `2`, no `--optimize`; rule 4
  "There are no partition, tier or lazy options"; "What `eco run` passes: `-O<n>` ...").
- `design_docs/theory/backend/native-drivers.md:94-98` (the `eco-run` paragraphs; no level text).

---

## Design

### 1. The defaults

D4 is ruled (index Part 9 U1, amended by U3): step 10 switches `--optimize` whatever 09's bars say;
dev mode does not tier by default, so `kDefaultTierPolicy` stays `Off`. 09's verdicts are recorded
in "As built" and go into the final decision record (Goal item 6); nothing here depends on them.

| `kDefaultTierPolicy` | `--optimize` | `eco run --optimize` passes | `eco run` (dev) passes |
|---|---|---|---|
| `Off` | (a): base `-O0`, tier to `-O2` (an undecided `Default` counts as `On`); tiering off -> every unit `-O2` | `--optimize` | `-O0` (untiered: `tier: off (default)`) |

D4 (b) (`--optimize` = `-O2`, tiering an opt-in) is not built here; it is only what "drop" could
fall back to at the final decision.

**If the user rules D5 = `-O1` for dev** (index D5: only if 00's `-O1` rows met D5's condition and
09's scratch binary confirmed it; adoption is this step's, index R33): `LoadOptions::tierLevel` and
`LazyEngineOptions::tierLevel` (`unsigned`, default `kTierUpLevel`), set by the eco-run driver to 1
for a run whose base level comes from dev mode (not `--optimize`) and to `kTierUpLevel` otherwise;
`hotUnitRequestFor(plan, u, lowering, level)` gains the level (02's function, changed here: a later
step may change an earlier step's code); 06's tier split facts and the `Level` off reason use
`tierLevel` (`baseLevel >= tierLevel`); the `--verbose` line prints `to -O<tierLevel>`; the cache
key already carries the level (07). Tests: `JitRunLevel/*` gains a dev row (`-O0`, tier level 1)
and `JitTier/ForcedAllHot` runs once at tier level 1. With D5 = `-O2` (the recommendation) none of
this is built.

**If the user rules D18 (c)** (a larger program-thread stack under `--optimize`): this step raises
the reserved stack of the mutator thread for an `--optimize` run that tiers by 09's measured depth
ratio (virtual address space only), documents it in "Limits", and 09's stack check is re-run on
that binary before the default flips. Under D18 (b) (the recommendation) nothing is built here.

### 2. The meaning of `--optimize` under D4 (a)

1. **Parsing.** `--optimize` sets `optimize = true` and `optLevel = 2`; `-O<n>` sets `optLevel = n`
   and `optimize = false`. "The later wins" stays true: `--optimize -O1` is base `-O1`;
   `-O1 --optimize` is optimize. `--tier=` and `ECO_RUN_TIER` are independent of the order.
2. **Requested policy.** `--tier=on|off`, else `ECO_RUN_TIER`, else `Default`.
3. **Resolution** (`chooseRunLevel`, pure):
   - `optimize`: `Default` counts as `On` (independently of `kDefaultTierPolicy`: A-opt's default is
     carried by `--optimize` itself). If the policy is `On` and `resolveTierPolicy(On, lazy, 0,
     threads)` gives on, and `tierPreflight` gives no reason: base level 0, tiering on. Otherwise
     base level 2, tiering off, with the first reason found (flag, environment, eager, platform
     (including a public libunwind without the FDE-cache lock, DD2), one compile thread, census,
     debugger (D16: started under gdb, lldb or strace), membarrier, timer). **Turning tiering off
     before the level is chosen never gives untiered `-O0`.** The ways tiering stops *after* the
     level is chosen (a tier split facts failure, units above `kTierMaxUnitOps`, abandoned units)
     leave those units at `-O0`; D17 rules them (Design 3, last paragraph).
   - not `optimize`: base level = `optLevel`; `Default` counts as `kDefaultTierPolicy`; then 06's
     `resolveTierPolicy` (`level` when base >= `kTierUpLevel`) and the pre-flight if on.
4. **Report and `--verbose`.** The `preparing` line moves after the choice and prints the base level
   (`eco-run: preparing x.mlir at -O0`); 06's tier line follows (`eco-run: tier: on (to -O2, <k>
   threads, hot <theta> ms)` or `off (<reason>)`). No new line: the pair says what `--optimize` did.
5. **Test hosts.** `LoadOptions::tier`'s `Default` must resolve to `Off` in the loader, whatever
   `kDefaultTierPolicy` is: the mapping `Default -> kDefaultTierPolicy` lives in the eco-run driver
   only (D10, "default off for ever"). The index (3.1, ruled 2026-12-18) has 05 build it that way:
   `resolveTierPolicy` resolves an undecided `Default` to `Off`, and 05's driver maps it to
   `kDefaultTierPolicy`; this step moves that driver mapping into `chooseRunLevel` and adds the
   `--optimize` case (step 2 below checks).

Alternatives rejected: **`--optimize` = `-O2` plus `--tier=on`** (base `-O2`, nothing to tier: 06
turns tiering off for base >= `kTierUpLevel`); **a new flag `--tiered`**: D4 (a) is the user's
ruling, and a flag users must know defeats the point (the 58 s of `-O2` pauses are the
default `eco run --optimize` experience, 14); **falling back to untiered `-O0` when membarrier is
missing**: a user asking for optimized code would silently get `-O0` code (2.07 x slower, index
evidence).

### 3. The pre-flight (`tierPreflight`)

06's reasons `CoreSync` and `Timer` are found late: CoreSync registers in `LazyEngine::start()`
(index 3.1, `coreSync` row) and the per-thread CPU timer is created on the mutator at
`markMainStarted` (index 3.1, `sampler` row), both after the base level is fixed by `loadProgram`.
Under (a) a late failure would leave an `--optimize` run at untiered `-O0`. So the driver, before
`prepareProgram`, when tiering would be on:

1. calls `CoreSync::registerProcess()` (`membarrier(MEMBARRIER_CMD_REGISTER_PRIVATE_EXPEDITED_
   SYNC_CORE)`; registering twice is harmless, UNVERIFIED in the kernel docs, step 3 tests it);
2. probes the timer on the calling thread: `pthread_getcpuclockid(pthread_self())`,
   `timer_create` with `SIGEV_THREAD_ID` to the calling thread and signal `kTierSampleSignal`, then
   `timer_delete` without arming it (no signal is ever delivered).

Failure of either gives `TierOff::CoreSync` / `TierOff::Timer` before the level is chosen. If a later
real registration still fails (not expected), the run keeps its level and prints the reason under
`--verbose`; the docs say so. Without `optimize` (dev path) the pre-flight is run too, so the reason
appears in the same place.

The unwinder condition (03's `HotPublication::UnwinderUnlocked`) needs no probe: it is the
configure-time constant `CoreSync::publicUnwinderLocked()`, which 06's `resolveTierPolicy` checks
as part of `Platform` (DD2), so `chooseRunLevel` sees it before the level is chosen. Without that
check a binary whose public libunwind took no FDE-cache lock would choose `-O0` under `--optimize`
and then stop tiering at `start()`, leaving every unit at untiered `-O0`. No shipped build is such
a binary today: glibc and static musl are verified locked (index D14, resolved 2026-12-18); the
check is the net for a future toolchain built without threads, and `check-public-unwind` confirms
it per build.

**Late ways off (D17, recommended (a)).** Three things can still leave `--optimize` code at `-O0`
after the level is chosen, none of which a pre-flight can foresee:

- the tier split facts build fails (06 section 5: `llvm::Error`, `bad_alloc`; built after main,
  serial and cancellable, review ruling R-C), which stops tiering for the run;
- a unit above `kTierMaxUnitOps` is never tier-eligible (D7 (a));
- a unit's tier-up is abandoned (ABI changed, initialiser, link refusal, slab reserve; 06 section 4).

Under D17 (a) the run goes on at `-O0` for those units: `--verbose` already prints the facts stop
and each abandonment (06), and this step adds the count of hot units that are not eligible to the
report row `tier-up units` (`<k> hot units above the size cap stay at -O0` under `--verbose`, from
05's sampler, which samples every unit). The docs' "Limits" state all three. 09 measures, per bar
program, the share of sampled CPU time in units tier-1 never served, and A-opt's recommendation
requires it to stay under the bound D17 names (09, A-opt gauge).

### 4. `eco run`: decide in the front end, carry one integer

The front end is the only place that knows the mode. In `Terminal.Make.handleRunOutput` the level
handed to `runJit` becomes:

```elm
runLevel : DesiredMode -> Config.NativeConfig -> Int
runLevel mode native =
    case mode of
        Prod _ ->
            if native.optLevel == Config.defaultNative.optLevel then
                optimizeLevel      -- -2: eco-run --optimize
            else
                native.optLevel    -- an explicit other level: -O<n>

        _ ->
            native.optLevel
```

`optimizeLevel = -2` is a private constant of `Terminal.Make` whose comment names
`EcoNativeAPI.h`. `eco_native_run_jit` maps `-2` to `EcoRunRequest::optimize = true` (and no
`-O<n>`); `-1` keeps meaning "leave out", `0..3` `-O<n>`. `ecoRunArgv` sends `--optimize` in the
place of `-O<n>`.

Why an integer code and not a new kernel argument: the kernel's C++ (`NativeDriver.cpp`,
`NativeDriverExports.cpp`) passes the integer through unchanged, so no pinned file changes (no
license re-audit), the kernel's arity stays (no JS twin `F5` -> `F6`, no JVM twin change), and the
Stage 1 JavaScript `eco`, whose `runJit` is a stub, is unaffected. The cost is one documented code
in `EcoNativeAPI.h` and `Eco.NativeDriver.runJit`'s doc comment. An old `eco-run` given `--optimize`
accepts it (it means `-O2` there), so a mixed install degrades to today's behaviour.

Known limit: `eco run --optimize -O2` (or `ECO_OPT_LEVEL=2` with `--optimize`) cannot be told from
`eco run --optimize`, so it is tiered too; any other explicit level is passed as `-O<n>`. To get
lazy `-O2` from `eco run`: `ECO_RUN_TIER=off eco run --optimize ...`. Docs say this.

### 5. The parity legs and the `Hot` check

| leg | how | runs |
|---|---|---|
| `tier-all` | `ECO_RUN=<eco-run-tiertest> ECO_RUN_EXTRA_FLAGS="--optimize --tier=on" ECO_RUN_TIER_HOT_MS=0 ECO_RUN_TIER_TEST_SYNC=1 ECO_RUN_E2E_REQUIRE_HOT=1`, runner `--tag=tier-all` | series gate (user's go); quick list targeted |
| `tier-half` | `ECO_RUN=<eco-run-tiertest> ECO_RUN_EXTRA_FLAGS="-O0 --tier=on" ECO_RUN_TIER_HOT_MS=0 ECO_RUN_TIER_TEST_SYNC=1 ECO_RUN_TIER_TEST_SELECT=half ECO_RUN_E2E_REQUIRE_HOT=1`, runner `--tag=tier-half` | as above |
| `tier-drain` | `tier-all` with `ECO_RUN_TIER_TEST_DRAIN=1` instead of `ECO_RUN_TIER_TEST_SYNC=1` (the exit path, index Part 5; `--require-hot` then checks `published >= 1`), runner `--tag=tier-drain` | user's go |
| `tier-default` | the shipped `eco-run` (no `ECO_RUN`), `ECO_RUN_EXTRA_FLAGS=--optimize`, no tier variable, no `--require-hot`, runner `--tag=tier-default`: the default users get (Design 1's row), outputs only. Most corpus programs never reach theta, so it shows the default path is harmless, not that tier-1 code is right | quick list targeted; whole corpus on the user's go |
| `tier-gc-caf` | the runner called directly, as `run-jit-run-e2e-gc` calls it (`--engine=parity --eco-run=<eco-run>`, `ECO_HEAP_CONFIG=test/support/heap-tiny-nursery.json`), with `tier-all`'s variables, once with `ECO_CAF_PERMANENT` unset and once with `ECO_CAF_PERMANENT=0`, runner `--tag=tier-gc` / `--tag=tier-gc-caf0`. Not through the target `run-jit-run-e2e-gc`: it passes its own `--tag=gc` (`CMakeLists.txt:2046-2052`), and the runner applies `ECO_RUN_E2E_TAG` only when no `--tag` was given (`aot_e2e_main.cpp:1224-1226`), so the legs would overwrite the `gc` leg's results | user's go |
| `tier-rtdyld` | `tier-all` with `ECO_JIT_LINKER=rtdyld`, runner `--tag=tier-rtdyld` | user's go |
| JIT suite, the same four settings | `build/test/test` (06's test build of the JIT E2E binary) with `ECO_RUNNER_FLAGS="-O0 --tier=on" ECO_RUN_TIER_HOT_MS=0 ECO_RUN_TIER_TEST_SYNC=1` (EcoRunner's `tierTestCheck` fails a program in which tier-1 code did not run), plus `ECO_HEAP_CONFIG=.../heap-tiny-nursery.json` with and without `ECO_CAF_PERMANENT=0`, plus `ECO_JIT_LINKER=rtdyld` | targeted |

Every tier leg except `tier-default` is a separate invocation of the runner with its own `--tag`
(the runner's results directory per tag), built into `run-jit-run-e2e-tier` (below), so no leg's
results overwrite another's.

The forwarded `--optimize` / `-O0` comes after the runner's own `-O2`, so it wins (the runner's
rule); the native executable is still built at `-O2`: only outputs, statuses and signals are
compared, as in every leg. `tier-all` exercises the A-opt path end to end (D4 (a)); `tier-half` the
dev path with a fixed set (every second eligible unit in id order, starting with the first,
index 3.8), so a failure is reproducible.

**`--require-hot`** (runner option; `ECO_RUN_E2E_REQUIRE_HOT=1`): for each `eco-run` child the
runner adds `ECO_RUN_UNIT_LOG=<run-out>/<stem>.ulog` to that child's environment (not the native
child's), and after the run reads `<stem>.ulog.events.csv`. Under sync mode (the child's
environment has `ECO_RUN_TIER_TEST_SYNC=1`) the check is index Part 5's **"tier-1 code ran"**:
`entries >= 1` and `first_calls_tier0 == 0`, read from the `tier-check` row (below).
A `tier` row with outcome `hot` is not evidence: under a drain at exit (06's async forced mode)
every unit can be `hot` while no tier-1 code ever ran (Part 10 C1). Under drain alone the check is
`published >= 1` in the same row (index Part 5: `tierPublished >= 1`). A program that ran
(not an expected start-up failure, not `-- PARITY: skip`) and fails the check fails the leg with
`tier leg: tier-1 code did not run (<e> entries, <f> first calls at tier 0)` or `tier leg: no Hot
unit`, unless the first line of its `events.csv` says `tier_eligible=0` (06's key, index 3.5): such
a program is exempt and listed (`tier leg: no eligible unit: <stem>`). The unit log is silent on
success and never enters the compared output.

The test build's own check (`tierTestCheck`, 06 section 10) already ends a failing child with
status 125, which the runner sees as a parity failure; `--require-hot` keeps the reason readable
and covers the exempt list. **One unit-log row** (06's, named here because 10 reads it; index
3.5): the `exit` row cannot carry the counts, because it is written only when speculation is on
(`EcoLazyEngine.cpp:1316`) and sync mode runs with speculation off. So `finishForExit`, on its
first call, when tiering ran and a log is open, writes a new row with trigger `tier-check` after
it filled the `TierTestSnapshot`: `-5,tier-check,,<now_s>,,,,,,,none,entries=<e>
first_calls_tier0=<f> published=<p>` (the `key=value` pairs in the last column). The `call:`,
`exit` and other rows are unchanged (index 3.5's rule: new trigger values only), so 14's reader
skips it as it skips `tier` rows.

Why not the report: the runner compares stderr and unsets `ECO_RUN_REPORT_LOWERING`; why not a new
test variable: the unit log already carries the evidence (06), and test variables are limited to
those the index names (3.8).

**Target:** `run-jit-run-e2e-tier` runs `tier-all`, `tier-half`, `tier-drain`, `tier-default`,
`tier-gc` and `tier-gc-caf0` over the whole corpus, each as its own runner invocation with its own
`--tag` (DEPENDS `aot-e2e-runner aot-port-host eco-run eco-run-tiertest eco-boot-native
eco-boot-2`), not in `full`
(a whole-corpus parity run takes 14-18 min, JIT plan 10 Design 9a). The quick variants run the
runner's `--engine=eco-run --mlir-from=jit` over `test/eco-run-quick.txt` with the same variables
(no new target: a documented command).

### 6. Defaults and the cache

`eco run --optimize` keeps its cache directory (`<stuff>/jit-cache`). Under (a) its entries become
`-O0` unit objects and (with 07) tier-1 `HotUnit` objects keyed at `kTierUpLevel`; the old lazy
`-O2` entries are no longer looked up and age out by eviction (13's cap). The first run after the
upgrade is cold once. Nothing is keyed differently (tiering settings are run-only, index 3.6).

---

## Implementation steps

Each step: tests first, seen failing; then the change; then the check. Logs under
`/tmp/ecorun/tier/10/`.

0. **Read 09's decision record** and copy its verdicts and figures to the top of this plan's "As
   built" (input to step 13); they do not change Design 1.
1. **Driver tests first** (`test/jit/EcoRunLevelTest.cpp`, new, registered beside
   `JitToolingTest.cpp`, `test/CMakeLists.txt:180`, and in `test/main.cpp` as
   `registerJitToolingTests` is; its cases are named `JitRunLevel/<case>`, because `--filter`
   matches case names and `--filter Jit` must select them; the existing `JitTooling/cliOptLevel`
   stays green unchanged, since `--optimize` still sets `optLevel = 2`): `parseCommandLine` +
   `chooseRunLevel` over a table of inputs:
   `[]`, `[-O0]`, `[--optimize]`, `[--optimize --tier=off]`, `[--optimize -O1]`, `[-O1 --optimize]`,
   `[--optimize --eager]`, `[--optimize --jit-threads=1]`, `[--optimize]` with `ECO_RUN_TIER=off`,
   `[--optimize]` with a pre-flight `CoreSync` failure (injected through `TierInputs`, a plain
   struct: no hook in shipped code), `[--optimize]` with `publicUnwinderLocked = false` (-> `-O2`,
   `platform`; DD2), `[--optimize]` with a tracer (`TracerPid` 1 -> `-O2`, `debugger`; D16),
   `[-O2]`, `[-O2 --tier=on]`, `[-O0 --tier=on]`, with the expected `{base level,
   tier on/off, reason}` of Design 1 (`[]` and `[-O0]` give `-O0`, off, `default`, and
   `[-O0 --tier=on]` gives `-O0`, on: D4 as ruled). They fail to compile first (no
   `Options::optimize`, no `chooseRunLevel`).
2. **Test hosts stay off.** A test in the same file: `LoadOptions{}` with `tier = Default` resolves
   off for any `kDefaultTierPolicy` (call 05's `resolveTierPolicy` with `Default` and
   `ECO_RUN_TIER` unset; index 3.1: it resolves `Off`, and only the eco-run driver maps an
   undecided `Default` to `kDefaultTierPolicy`). The driver's mapping moves into `chooseRunLevel`
   (Design 2 item 5).
3. **Pre-flight.** `tierPreflight` in `EcoTiering.{h,cpp}`; a test in `test/jit/` that it returns no
   reason on this host and that calling it twice is harmless; a `run-eco-run-tests` case
   `tier-preflight-seccomp` is **not** added (no portable way to deny `membarrier` in the harness;
   the path is covered by the injected unit test of step 1).
3a. **Audit the existing tests before the flip** (DD3). From this step on, a test that runs
   `eco-run --optimize` or `eco run --optimize` runs tiered by default (Design 1);
   no-level and `-O0` runs stay untiered (D4 as ruled). Before step 4 (which changes the constant and `--optimize`): (1) list every such call in
   `test/eco-run/run-eco-run-tests.sh` (16 runs pass `-O0`, the no-level runs and `opt-level` are
   listed by `grep -nE '"\$R"( |$)'`), `test/eco-run/run_cache_test.py` (passes `-O2` first,
   `:78-80, 232, 264-293`: untouched), `test/scripts/check-eco-run-process.sh` (`--optimize` /
   `-O2`, `:29-30`), `check-eco-run-controls.sh` (`-O2`, `:115`) and `check-eco-run-cli.sh`
   (every `eco run --optimize` case, `:221-415`); (2) for each, record in "As built" whether it
   asserts something tiering can change (exact stderr, the cache report's `linked` lines, timing,
   a level line), and pin those with `--tier=off` / `ECO_RUN_TIER=off` or an explicit level, or
   make them accept the tier lines (`cache-warm` in the CLI script: `hot` lines are allowed in its
   `linked` set); (3) run `run-eco-run-tests` once against the
   pre-flip binary, with a local, uncommitted edit that exports `ECO_RUN_TIER=on` after the script's unset block (05 unsets it) (the
   preview leg: for `--optimize` runs it shows tiering, not the base-level switch, which step 5's
   case covers; `-O0` and no-level runs stay untiered after the flip, and the preview shows only
   that their opt-in `--tier=on` path is green; the
   JIT E2E suite is not previewed, test hosts stay off, D10), into `/tmp/ecorun/tier/10/preview.txt`,
   and fix what it shows before step 4 lands. The CLI script runs only after a bootstrap (user's
   go); its audit is by reading.
4. **Driver.** `Options::optimize`; parsing per Design 2 item 1; `chooseRunLevel`; `prepareProgram`
   uses its base level and tier decision (`lo.optLevel`, `lo.tier`); the `preparing` line after the
   choice; usage text (`--optimize  start every unit at -O0 and re-lower hot units at -O2; with
   --tier=off, every unit at -O2`; `--tier=off|on  ... (default: on with --optimize, off
   otherwise)`); `kDefaultTierPolicy` stays `Off` (Design 1). Step 1's tests pass.
5. **`run-eco-run-tests.sh` first, then green.** Rewrite case `opt-level` (`:213-226`) per Design 1's
   row: under (a) `lv-optimize` reads the `tier:` line first and expects either `at -O0` with a
   `tier: on (to -O2` line, or `at -O2` with `tier: off (<r>)` where `<r>` is one of the reasons
   the host may legitimately give (`platform`, `membarrier`, `timer`, `one compile thread`,
   `debugger`); any other pair (in particular `at -O0` with `tier: off`) fails. The case prints
   which branch it took, so a CI host without tiering is visible rather than red;
   `lv-optimize-off` (`--optimize --tier=off`) and `lv-optimize-env-off` (`ECO_RUN_TIER=off`) expect
   `at -O2` and `tier: off (--tier=off)` / `(ECO_RUN_TIER=off)`; `lv-optimize-eager` expects `at
   -O2` and `tier: off (eager)`; `lv-optimize-O1` stays `-O1`; `lv-O1-optimize` becomes the
   optimize row; `lv-default` expects `-O0` and `tier: off (default)` (D4: dev mode stays off); help mentions
   `--tier`. Run once against the old binary (fails), then against the new one. Also check the
   deep-recursion case (`:501-530`) still runs `-O2` explicitly (it does), so it does not change.
6. **Launcher tests first.** `EcoRunLaunchTest.cpp`: `ecoRunArgv` with `optimize = true` gives
   `exe --optimize --program-name=... --cache-dir=... --delete-input <mlir> -- ...` and no `-O`;
   `optimize` with a level set still sends only `--optimize`; `eco_native_run_jit`'s mapping of
   `-2` (test the helper that maps it, `ecoRunRequestLevel(int, EcoRunRequest &)`, made a pure
   inline function in `EcoRunLaunch.hpp` so the unit test reaches it). They fail; then change
   `EcoRunLaunch.hpp` (`EcoRunRequest::optimize`, `ecoRunArgv`, the helper and its header comment),
   `EcoRunLaunch.cpp` (use the helper), `EcoNativeAPI.h` (document `-2`).
7. **Front end.** Elm test first in `compiler/tests/Terminal/MakeModeTest.elm` (or a new
   `RunLevelTest.elm`): `runLevel (Prod {debugAllowed = False}) Config.defaultNative == -2`;
   `Prod` with `optLevel = 1` or `3` -> `1` / `3`; `Dev` with `0` -> `0`; `Dev` with `2` -> `2`
   (`runLevel` exposed for tests as the module already exposes `getMode`). Then
   `handleRunOutput`'s `Just ( { settings | optLevel = runLevel ctx.desiredMode ctx.ecoConfig.native
   }, launch )`; `Eco.NativeDriver.runJit`'s doc comment names `-2`. Run `elm-tests` once
   (`cmake --build build --target elm-tests 2>&1 | tee /tmp/ecorun/tier/10/elm-tests.txt`). Check
   `kernel-license-check` stays green (no pinned file changed).
8. **`check-eco-run-cli.sh` expectations.** `argv-contract` (`:302-303`) expects `--optimize` in
   place of `-O2`; add `opt-explicit-O2`: `eco run --optimize -O2` also sends `--optimize`
   (documented limit); `settings-env` / `settings-flag` unchanged (`-O1`, `-O3`). This script runs
   only through `run-eco-run-cli-tests` after a bootstrap (user's go).
9. **Runner option** (`aot_e2e_main.cpp`): `--require-hot` / `ECO_RUN_E2E_REQUIRE_HOT=1` per
   Design 5; its `--self-test` gains the cases of "Tests" (the `tier-check` row under sync and
   drain, the exempt program). Usage text and the file's header list (`:40-50`) updated.
   Target `run-jit-run-e2e-tier` in `CMakeLists.txt` beside `run-jit-run-e2e` (guarded like it, and
   on `TARGET eco-run-tiertest`).
10. **Targeted legs** (Gates, "Targeted"); fix what fails (a failing program is a defect of the step
    that owns the code, recorded there; tests first).
11. **Invariants and docs** (next section), in the same change.
12. **The user's go:** the full gate (Gates, "On the user's go"). Record results in "As built".
    Front matter `done`, or `partial` with `remaining` naming each owed item. Index: Part 2 row 10
    status, Part 3.1 `kDefaultTierPolicy` (still `Off`) and `--optimize` rows confirmed; index front matter
    `status: done` when nothing remains anywhere in the series.
13. **The final decision record** (Goal item 6) in "As built", linked from the index's Part 5
    "Final decision", and handed to the user. Nothing in this step waits for the decision.

---

## Tests

| test | asserts | where |
|---|---|---|
| `JitRunLevel/*` (new, `EcoRunLevelTest.cpp`) | Design 2's table (`[]`, `[-O0]`: `-O0`, off, `default`; `[-O0 --tier=on]`: on; `[--optimize]`: `-O0`, on, in Design 1's first row), incl. the pre-flight failure, the unlocked unwinder, a tracer, and "never untiered `-O0`" under `--optimize` | `test/jit/`, in `build/test/test --filter Jit` |
| test hosts off | `LoadOptions` `Default` resolves off whatever `kDefaultTierPolicy` | same file |
| `tierPreflight` | no reason here; idempotent | `test/jit/` |
| `opt-level` case (rewritten) | levels and tier lines of `eco-run` per option order; an off reason the host gives is accepted with `-O2` | `run-eco-run-tests` |
| preview leg (step 3a) | the existing suites with `ECO_RUN_TIER=on` before the flip | `/tmp/ecorun/tier/10/preview.txt` |
| `EcoRunLaunchTest` (extended) | `--optimize` in argv; `-2` mapping; old cases unchanged | `test/platform/` |
| Elm `runLevel` | mode x level -> code | `elm-tests` |
| `check-eco-run-cli.sh` | `argv-contract` with `--optimize`; `opt-explicit-O2` | `run-eco-run-cli-tests` (bootstrap) |
| runner `--self-test` | `--require-hot` pass and fail on hand-made unit logs: a `tier-check` row with `entries=2 first_calls_tier0=0` passes; `entries=0`, or `first_calls_tier0=1`, or only `tier` rows with outcome `hot` and no `tier-check` row, fails under sync; `published=1` passes under drain; `tier_eligible=0` is exempt | `aot-e2e-runner --self-test` |
| parity legs | Design 5, every tiered program "tier-1 code ran" (sync legs), `published >= 1` (drain leg), outputs only (`tier-default`) | `run-jit-run-e2e-tier`, the quick list |

---

## Acceptance criteria

1. The defaults are Design 1's: `kDefaultTierPolicy` stays `Off` (no level, `-O0` and `eco run`
   in dev mode print `tier: off (default)`), and `--optimize` tiers; `eco-run --optimize --tier=off` and every tiering-off reason decided before the level
   (including `platform` for an unlocked unwinder and `debugger`) under `--optimize` give `-O2`
   (step 1's table and the `opt-level` case); the late ways off are D17's.
2. `EcoRunner` and `ecoc -emit=jit` without `--tier=on` run untiered (step 2's test; the JIT suite
   reports no `tiering` row by default).
3. `eco run --optimize` hands `--optimize` to eco-run (EcoRunLaunchTest; `argv-contract` after the
   bootstrap); `eco run` in dev mode hands `-O0`; explicit levels other than 2 hand `-O<n>`.
4. Targeted legs green; the quick-list `tier-all` and `tier-half` green with "tier-1 code ran"
   for every tiered program, and `tier-default` green; the JIT-suite tier legs (tiny nursery with and without `ECO_CAF_PERMANENT=0`,
   rtdyld) green with identical outputs.
5. On the user's go: `run-jit-run-e2e-tier` (both legs, whole corpus), the gc/CAF and rtdyld parity
   legs, `full`, Gate B2, `run-jit-run-e2e-gc`, `ECO_HEAP_VALIDATE`, `--target bootstrap` (which
   runs `run-eco-run-cli-tests`), and the compiler's self-build through `eco-run --optimize` with
   the new defaults writing the fixed point: recorded, or listed in `remaining` with
   `status: partial`.
6. AOT objects hash-identical to the step's start; tier-0 objects unchanged (no codegen change).
7. `JIT_PARITY_001` and `SYS_010` amended; docs updated; `plans/eco-run-jit.md` 3.2/3.5 current.
8. Index Part 2 row 10 and front matter updated.
9. The final decision record exists in "As built" with every item of Goal item 6.

---

## Invariants and documentation

Read first: `design_docs/invariants.csv` rows `JIT_PARITY_001`, `SYS_009`, `SYS_010`, and 06's
`HEAP_106` (if its text says "off by default", amend that sentence to name `kDefaultTierPolicy` and
`--optimize`; same field count).

**`JIT_PARITY_001`** (6 fields; amend the sentence listing the legs, no `;` added). Replace
"or with speculation forced (--speculate=plan on every hardware thread)." with:

> or with speculation forced (--speculate=plan on every hardware thread), and with tiering
> (plans/eco-run-tiering-10-switch-on.md): tier-all (--optimize --tier=on, ECO_RUN_TIER_HOT_MS=0,
> the tier test build eco-run-tiertest in sync mode ECO_RUN_TIER_TEST_SYNC=1, so every eligible
> unit runs tier-1 code from its first call), tier-half (the same at -O0 with
> ECO_RUN_TIER_TEST_SELECT=half), tier-drain (tier-all draining the tier queue before exit instead
> of sync), tier-default (the shipped eco-run with --optimize and no tier variable), and tier-all
> also under the tiny nursery with and without ECO_CAF_PERMANENT=0 and under ECO_JIT_LINKER=rtdyld;
> in a sync leg every program that runs must have run tier-1 code with no first call at tier 0, and
> in the drain leg must publish at least one tier-1 unit (aot-e2e-runner --require-hot reads the
> unit log's tier-check row), so a leg that runs no tier-1 code fails.

**`SYS_010`** (6 fields). Replace "Of the lowering options eco run passes eco-run only -O<n>:" with:

> Of the lowering options eco run passes eco-run only its level: --optimize when the build is in
> optimized mode at the mode's default level (eco-run then starts every unit at -O0 and re-lowers hot
> units at -O2, or lowers every unit at -O2 when tiering is off; plans/eco-run-tiering-10-switch-on.md),
> else -O<n>; the front end hands the kernel the level code -2 for --optimize
> (runtime/src/codegen/EcoNativeAPI.h).

**Docs:**

- `docs/eco-run.md`: "Dev and optimized mode" (`:32-46`): `--optimize` starts at `-O0` and moves
  hot code to `-O2` in the background; `--tier=off` gives every unit `-O2`; dev mode does not tier
  by default (`--tier=on` or `ECO_RUN_TIER=on` opts in; D4); the explicit-`-O2` limit and `ECO_RUN_TIER=off eco run --optimize`. A new section
  "Tiering" (after "Speculative lowering"): what is hot (sampled CPU over theta, the frozen value),
  the background threads, what `--verbose` and the report show, the reasons tiering is off, no OSR
  (a long loop inside one call stays in tier 0 until it returns), tier-0 code kept for the run.
  "Limits": deep non-tail recursion under `--optimize` uses `-O0` frames (09's measured ratio;
  `--tier=off` restores `-O2` frames); code that stays at `-O0` under `--optimize` although it is
  hot (D17 (a)): units above the size cap, units whose tier-up was abandoned, and every unit after
  a tier split facts failure (each named under `--verbose`; `--tier=off` gives `-O2` everywhere).
  "Debugging": tiering is off when eco-run starts under gdb, lldb or strace (`--verbose`: `tier:
  off (debugger)`, D16), so `--optimize` then gives `-O2` everywhere; a debugger attached later
  sees signal 61: gdb `handle SIG61 nostop noprint pass`, lldb `process handle SIG61 -s false -p
  true -n false` (R-E; 05 writes the paragraph, this step checks it names the `--optimize`
  consequence). The option table (`:357-358`) and the order rule
  (`:373-374`). "Environment variables": `ECO_RUN_TIER`, `ECO_RUN_TIER_HOT_MS` (if 05 did not add
  them). "Platform support": tiering is Linux x86-64 only.
- `docs/options.md:111-123`: `eco run` passes `--optimize` in optimized mode at the default level,
  `-O<n>` otherwise (replacing ":116-117", "`eco run` always passes its level to `eco-run` as
  `-O<n>`"); `eco-run`'s `--optimize` meaning (replacing "`--optimize` is `-O2`", `:119`); and
  ":121-122", "no environment variable sets its level", becomes "no environment variable sets its
  level directly; under `--optimize`, `ECO_RUN_TIER=off` chooses `-O2` for every unit".
- `compiler/src/Terminal/Main.elm:435` (`eco run`'s help): "eco-run compiles each part of the
  program to machine code the first time it is called, at the level --opt-level gives" gains "; in
  optimized mode at the default level it starts at -O0 and compiles hot parts again at -O2 in the
  background (ECO_RUN_TIER=off: every part at -O2)".
- `eco-kernel/src/eco-kernel/KernelExports.h:201-205` and `NativeDriver.hpp:52-59` (the `runJit`
  comments, "with the level `optLevel`"): "with the level `optLevel` (0-3, or a code from
  `EcoNativeAPI.h`: -1 none, -2 `--optimize`)". Neither header is pinned in
  `kernel-license-files.csv` (only `NativeDriver.cpp` and `NativeDriverExports.cpp` are), so no
  re-audit; `kernel-license-check` confirms.
- `design_docs/theory/backend/native-drivers.md` (the `eco-run` paragraph, `:98`): one paragraph on
  tiering: hot units sampled on the mutator, re-lowered at `-O2` on spare compile threads, slots
  redirected while the program runs; `--optimize` starts at `-O0`. In the same paragraph the
  listener sentence ("before its slots are published") becomes "before its slots are published or
  redirected; tier-1 objects pass the same listener" (08's finding, index Part 9 R32).
- `plans/eco-run-jit.md` 3.2 (`:584-650`): the usage block (default `0`, `--optimize`, `--tier`),
  rule 4 (tier options exist; partition options are still rejected), the `--verbose` tier lines,
  "What `eco run` passes" (Design 4), the report rows of tiering (index 3.1); 3.5: `EcoTiering.h`,
  `ECO_RUN_TIER`, `ECO_RUN_TIER_HOT_MS`, `eco-run-tiertest`, `run-jit-run-e2e-tier`.
- `docs/build-targets.md`: `run-jit-run-e2e-tier`; the tier legs in the `run-jit-run-e2e` row.
- `eco-run --help` (usage text, step 4).

---

## Gates

**Targeted** (each once; output to `/tmp/ecorun/tier/10/<leg>.txt`, read with grep/tail):

```
ulimit -c 0; T=/tmp/ecorun/tier/10; mkdir -p $T
build/test/test --filter Jit > $T/jit.txt 2>&1                       # incl. EcoRunLevelTest
build/test/test > $T/e2e.txt 2>&1                                      # JIT E2E, defaults
build/test/stress-test > $T/stress.txt 2>&1
ECO_HEAP_CONFIG=test/support/heap-tiny-nursery.json build/test/stress-test > $T/stress-tiny.txt 2>&1
cmake --build build --target run-eco-run-tests > $T/eco-run-tests.txt 2>&1
cmake --build build --target elm-tests > $T/elm-tests.txt 2>&1
<06's forced legs>                                                      # index Part 5
<Design 5's JIT-suite tier legs: tiny nursery +/- ECO_CAF_PERMANENT=0, rtdyld>
<the quick list under tier-all and tier-half (sync) with --require-hot, and under tier-default>
<AOT object hash check of the series>
```

Test programs built with `--optimize` (plus `--debug` where they use `Debug.*`), as CLAUDE.md says.
With the new defaults the default legs themselves now run tiered where Design 1 turns it on (e.g.
`build/test/test` does **not**: test hosts stay off; `run-eco-run-tests` cases that pass no level
or `-O0` do not (dev mode stays off, D4), and `--optimize` cases do under A-opt; step 3a pinned
the ones that must not).

**On the user's go only:** `full`; Gate B2 (`run-aot-e2e`, `run-jit-run-e2e`); `run-jit-run-e2e-gc`;
`run-jit-run-e2e-tier`; the gc/CAF and rtdyld parity legs; `ECO_HEAP_VALIDATE`; `--target
bootstrap` (runs `run-eco-run-cli-tests` last, which carries the `argv-contract` change); the
compiler's self-build through `eco-run --optimize` (the "bootstrap under eco-run": EV1's command of
step 09 with no tier flags, output the fixed point; Index issues 7); the static musl Docker check;
Mac and Windows runs (tiering must report `off (platform)` there and `--optimize` must give `-O2`).
`.github/workflows` are not edited; if a CI leg should run the tier legs, propose it to the user.

No file under `runtime/src/allocator/` changes; no TLA+ canary is involved.

---

## Risks and fallbacks

| risk | how it shows | what to do |
|---|---|---|
| a tiered program differs from its native output | a parity leg | a defect of the step owning that code (02-08), fixed there with a failing test first; a correctness blocker: this step does not land until fixed (U3 keeps correctness stops) |
| a corpus program ran no tier-1 code in a sync leg | `--require-hot` (`tier-check` row) | a program with `tier_eligible=0` is exempt and listed; any other is a defect of 06 |
| `eco run --optimize` users relying on `-O2` frame sizes overflow the stack | issue reports; 09's stack check | `ECO_RUN_TIER=off` restores `-O2`; docs "Limits" |
| membarrier or the CPU timer refused in a container | pre-flight reason | `--optimize` falls back to `-O2` (Design 3); `--verbose` names it |
| a future static Release toolchain builds libunwind without its FDE-cache lock (today's is verified locked, index D14 resolved) | `check-public-unwind` fails in the musl Docker check; `tier: off (platform)` on that build | the net: `Platform` is decided in `resolveTierPolicy` (DD2), so `--optimize` gives `-O2` there; rebuild the archive with threads |
| started under a debugger or tracer | `tier: off (debugger)` (D16) | `--optimize` gives `-O2`; docs "Debugging" |
| hot code stays at `-O0` under `--optimize` after the level was chosen (facts failure, units above the cap, abandoned tier-ups) | `--verbose` lines; 09's A-opt gauge | D17 (a): documented and bounded by 09's gauge; (b) is a later plan if the gauge fails |
| a CI or developer host where tiering is off makes `opt-level` red | the case | the case accepts the off reasons with `-O2` and prints the branch (step 5) |
| a late registration failure after the pre-flight passed | `tier: off (membarrier)` in a run that chose `-O0` | the run continues at `-O0`; reported; investigate (should not happen) |
| first `eco run --optimize` after the upgrade is cold | longer first run | expected once (Design 6); docs mention it |
| the front end cannot see an explicit `-O2` | `eco run --optimize -O2` tiers | documented (Design 4); `ECO_RUN_TIER=off` |
| 4-CPU machines regress | 09's 4-CPU rows | apply 09's minimum-CPU recommendation if the user rules for it (open question 1) |

---

## Contract changes

None beyond index 3.1 (`Options::optimize`, `chooseRunLevel`, `tierPreflight`,
`EcoRunRequest::optimize`, level code `-2`, `--require-hot`, `run-jit-run-e2e-tier`). If the user
rules D5 = `-O1`: `LoadOptions` / `LazyEngineOptions::tierLevel` and `hotUnitRequestFor`'s `level`
parameter (Design 1); under D15: `kTierMinCpus`, `TierOff::Cpus`, reason `cpus` (reserved in index
3.1); under D18 (c): the larger mutator stack under `--optimize`.

## Open questions for the master

Ruled in the index, 2026-12-18 (Part 9):

1. **Minimum CPU count:** a user decision, index **D15**. If the user rules for it after 09, this
   step adds `kTierMinCpus`, `TierOff::Cpus` and the `--verbose` reason `cpus` (names reserved in
   index 3.1).
2. **A program with no eligible unit:** 06 writes `tier_eligible=<n>` in `events.csv`'s first line;
   `--require-hot` exempts and lists programs with 0 (Design 5).
3. **`eco run --optimize -O2`:** accepted that it tiers; the limit is stated in the index's D4 and
   in `docs/eco-run.md`.
4. **D4 itself:** ruled by the user, 2026-12-18 (index Part 9 U1, amended by U3): `--optimize`
   tiers whatever 09's bars say; dev mode stays off by default; every bar goes into the final
   decision record. D14 resolved the same day (U2):
   the static musl libunwind is locked.

---

## Index issues

1. `SYS_010` missing from the amendment list: resolved in the index, 2026-12-18.
2. Late tiering-off reasons against `--optimize` (`tierPreflight`): resolved in the index,
   2026-12-18.
3. Where `eco run` decides (`Terminal/Make.elm`, code `-2`): resolved in the index, 2026-12-18.
4. Explicit `-O2` is invisible to the front end: resolved in the index, 2026-12-18.
5. `kDefaultTierPolicy` and the test hosts: resolved in the index, 2026-12-18.
6. `Hot` count in the parity runner: resolved in the index, 2026-12-18.
7. "Bootstrap under eco-run": resolved in the index, 2026-12-18 (this plan's definition).
8. `plans/eco-run-jit.md` 3.2: resolved in the index, 2026-12-18.

---

## UNVERIFIED

- Every name and behaviour of steps 02-09 (from the index; where `Default` resolves is now fixed
  there), in particular which binary 06 calls the JIT E2E test build, `eco-run-tiertest`'s path, and 06's
  `HEAP_106` text.
- That `membarrier` registration is idempotent and that a non-armed `timer_create` on the driver
  thread predicts the mutator's.
- That `--target bootstrap` involves no `eco-run` stage.

## As built

Built 2026-12-20. The final decision record is `plans/eco-run-tiering-decision-record.md`
(measurements, bars, costs, the decisions left to the user, the held gates).

**What differs from the plan above.**

- The detector is count-loops (user ruling U6), not the sampler, so there is no timer probe in
  the pre-flight: `tierPreflight` only registers `membarrier`. A run under a debugger tiers.
- `chooseRunLevel` (`runtime/src/jit/EcoRunDriver.h/.cpp`) is the one place that decides: under
  `--optimize` an undecided policy becomes on; the policy is resolved with base level 0 (options,
  environment, platform, eager, thread count, census), then the pre-flight is asked; if tiering is
  on the base level is 0, else 2. An explicit `-O<n>` never tiers by itself. An optimized run is
  never at untiered `-O0` (test `JitRunLevel/optimizeNeverUntieredO0`).
- `eco run` sends level code -2 for optimized mode at the mode's default level
  (`Terminal.Make.runLevel`, `ecoRunRequestLevel`, `EcoRunRequest::optimize`); `eco run --optimize
  -O2` cannot be told apart and tiers too (documented; `ECO_RUN_TIER=off` gives `-O2`).
- No threshold option. A non-zero `ECO_RUN_TIER_HOT_MS` is ignored under counting and `--verbose`
  says so. Chosen because 09's sweep (30,000 to 300,000) moved a long run by under 2 %.
- Loop swapping stays off behind `ECO_RUN_TIER_TEST_SWAP` (documented as an experiment).
- Dev mode does not tier by default (`--tier=on` opts in). Superseded on 2026-12-20 by user
  ruling U8: see the addendum at the end of this section.

**Parity legs.** `test/scripts/run-eco-run-tier-parity.sh` (legs `tier-all`, `tier-half`,
`tier-drain`, `tier-default`, `tier-gc`, `tier-gc-caf0`, `tier-rtdyld`); target
`run-jit-run-e2e-tier` runs them over the whole corpus (held). `aot-e2e-runner --require-hot`
fails a program that had eligible units and ran no tier-1 code. Run in this step: the legs on the
quick list (138 of 158 pass in every leg; the 20 others have no JIT-suite MLIR without the whole
`build/test/test`, and fail the same with tiering off; under the tiny nursery `FlateNativeTest`
and `WebSocketHttp2ManyTest` fail too, also with tiering off), and all 1,630 programs with
JIT-suite MLIR under `eco-run --optimize`, `--optimize --tier=off`, and forced sync tiering with
`--require-hot`: 1,630 pass in each.

**Stack.** No program that passes under `--optimize --tier=off` fails under the new default
(1,630 of 1,630 both ways). The limit (about two thirds of the `-O2` recursion depth while a
function runs `-O0` code) and `--tier=off` as the way out are in `docs/eco-run.md`.

**Test repairs.** The timing-based tier tooling cases of `run-eco-run-tests.sh` are deterministic
(test host, sync mode, a one-unit list) or out of the gate (`crash-in-cold-after-redirect`,
behind `ECO_RUN_TESTS_DEV_TIMING=1`). The forced sync leg `run-eco-run-tests-tier`, not run since
step 06, failed four gdb cases because a run under gdb now tiers; those cases run with tiering
off. `check-run-cache-env.py` failed since phase 8.5 on an unclassified file write in
`EcoTierTesting.h`; classified. The test host no longer demands that tier-1 code ran under a unit
selection.

**Owed.** The held gates and the tests not written are in the front matter. Three gdb tier-job
cases still rest on a wide timing margin. `eco-kernel`'s `KernelExports.h` and
`NativeDriver.hpp` comments still say "the level `optLevel`" without naming the code -2.

### Addendum 2026-12-20: dev mode tiers too (user ruling U8)

The user: "Since tiering is a win on wall time and performance, lets change what --optimize does.
For `eco run` --optimize mode means to run the same front-end optimizations that `eco make` does,
LSS and so on, and to run tiered JIT. And `eco run` without optimize, so dev mode, means to run the
same dev mode level that `eco make` does, but also with tiered JIT." This replaces "Dev mode does
not tier by default" above (and U1's reading of dev mode).

- `eco::run::Options::levelGiven` (true after `-O<n>`, false with no level option and after
  `--optimize`). `chooseRunLevel`: a run with no `-O<n>` is in a mode, and an undecided policy is
  on in both modes; tiering on gives base `-O0`; tiering off gives `-O0` in dev mode and `-O2`
  under `--optimize`. An explicit `-O<n>` keeps `kDefaultTierPolicy` (`Off`) and never tiers by
  itself. Every off-reason (flag, environment, eager, one thread, platform, census, membarrier)
  is reported by `--verbose` as `tier: off (<reason>)` in both modes.
- `eco run`: `Terminal.Make.runLevel` sends level code -1 (no level option) for a dev- or
  debug-mode build at the mode's default level (`-O0`); -2 (`--optimize`) as before; `-O<n>`
  for any other level. `eco run -O0` in dev mode cannot be told from `eco run` and tiers too
  (documented, like `--optimize -O2`). No C++ change was needed for the hand-over: a negative
  level other than -2 already left the level out.
- Cache: a tiered dev run looks up counted tier-0 objects (their own key line), so the first dev
  run after this change lowers its units once more (docs/eco-run.md). `--tier=off` dev keys equal
  `-O0 --tier=off` keys (cache case `count-keys-apart`).
- Stack depth: unchanged for dev mode (it ran at `-O0` before it tiered).
- Flows: no test, script or build flow had to be pinned to `ECO_RUN_TIER=off`; every
  `run-eco-run-tests.sh` and `run_cache_test.py` run already names a level. Test hosts
  (`build/test/test`, `aot-e2e-runner`, which always sends `-O0`/`-O2`) and every benchmark
  harness pass explicit levels: their defaults do not change. Changed to expect the new default:
  `run-eco-run-tests.sh` `opt-level` (7 new runs without a level or at `-O0`), `run_cache_test.py`
  `count-keys-apart`, `check-eco-run-cli.sh` `dev-argv` and new `dev-explicit-level`,
  `JitRunLevel` (table, environment, process reasons, the every-combination test now covers no
  level), `MakeModeTest` `runLevel`.
- Tests (once each, /tmp/ecorun/tier-build/u8/): JitRunLevel 7/7, EcoRunLaunch 22/22, `--filter
  Jit` 198/198, `--filter Unit` 71/71, elm-tests 22,739 pass, `run-eco-run-tests` / `-tiered` 137
  cases, `-tier` / `-tier-drain` 112 cases, 0 failed; cache test 45/45; cache-env checks 3/3;
  `run-eco-run-cli-tests` 25/25 on the rebuilt `eco`. Whole corpus, `eco-run` with no flags
  against `--tier=off`: 1,702 of 1,703 each (the one failure in both is
  TestRunThunkStackOverflowTest, which has no current JIT-suite MLIR).
- Measured (one run per row, 12 CPUs, `--no-cache`, quiet gate 0.03-0.12): self-compile on the
  dev-MLIR compiler 130.49 s tiered / 178.36 s `--tier=off`; on the optimized-MLIR compiler
  103.99 s / 141.29 s; Bench jit-core geomean, dev-mode Bench 108.11 / 218.89 ms, optimized Bench
  88.40 / 88.06 ms. `eco run` end to end: Hello 0.33 s dev / 0.37 s optimized; Bench (three
  workloads) 8.28 s dev / 8.62 s optimized. Report: /tmp/ecorun/tier-build/reports/u8.md.
