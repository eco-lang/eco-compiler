---
status: done
updated: 2026-12-17
---

# `eco run` JIT 14: hot re-lowering, tiering (measurement and design)

Part of the series indexed in `plans/eco-run-jit.md`. The file name keeps "speculation" for
history only: **speculative lowering is sub-plan 06** (`plans/eco-run-jit-06-speculative-lowering.md`,
built in this series, M34 U9). This plan is about tiering alone (M35l).

**Changes in the lazy rewrite.** This file replaces `eco-run-jit-12-lazy-and-tiered.md`. That
plan measured lazy linking and lazy lowering of EcoSplit partitions and then built tiering on an
eager tier 0. Lazy lowering is now the engine itself (sub-plan 05, user decision M32 U8), and
tiering is not built in this series (M32 U8, answer 3). The partition first-touch measurement, its
page-fault engine and the host-wide `--fault-around-4k` switch are gone: partitions no longer
exist, and the lazy engine reports what it lowers itself. The stub, slot and exit-hook ideas moved
into 05; the soundness arguments that still hold are in Appendix A, restated for units.

**Changes in the reconciliation round (2026-12-15).** Rule R-14B, Model B and Appendix B
(speculative lowering) moved to 06, which starts from them and builds speculation (M34 U9, M35l);
this plan measures tiering only, with rules R-14A-dev and R-14A-opt. The engine it measures has
speculation on by default, so every run keeps `--speculate` at its default and Design 3 says how
that affects attribution. The unit log is 05's (its Design 18, with 06's extensions); the readers
skip what they do not know. The eager runs, which only Model B needed, are gone: twelve runs
instead of sixteen.

## Goal

This plan answers one question with measurements of 05's lazy engine (with 06's speculation, as
shipped), and builds nothing:

- **Hot re-lowering (tiering).** Units are lowered at the requested level on their first call.
  Should the engine also re-lower the units that turn out hot at `-O2`, on background threads,
  and redirect their functions' slots (`__eco_slot.<n>`, 05 Design 7) to the new bodies? Two
  uses, with one rule each:
  - **A-dev:** dev mode runs at `-O0` (index D2); hot units would move to `-O2` (rule R-14A-dev).
  - **A-opt:** an `--optimize` run would start at `-O0` and move hot units to `-O2`, instead of
    lowering every unit at `-O2` on its first call (rule R-14A-opt).

When this plan is done:

- `local-dev/bench-run-history/bin/r14.py` (new) records one session of instrumented `eco-run`
  runs of the compiler, attributes time to units, runs the tiering model, and prints the two
  verdicts in M12's form (`=> GO`, `=> NO-GO`, `=> not evaluated (<reason>)`).
  `bin/r14_selftest.py` (new) checks the model and the unit-log reader on hand-made inputs.
- One session is recorded under `local-dev/bench-run-history/r14/<machine>/`.
- The section "Decision record" of this file holds the inputs, the tables and the two verdicts,
  and the front matter says `done`.
- Appendix A (tiering) holds a design for a later series that is sound on the lazy engine with
  speculation. It is **not implementation-ready** and **not part of this series**.

Non-goals:

- Any code in `eco-run`, `eco`, the runtime, the backend, the compiler or the kernels. The one
  diagnostic output the measurement needs is 05's unit log (05 Design 18).
- Speculative lowering: 06 builds and measures it (rules SP-1 to SP-3).
- New invariant rows (no product code; contract section 5 withdrew CGEN_106 and HEAP_102 from 14).
- Bench, Hello or the E2E corpus as deciding programs: the compiler decides (Design 2).
- Any measurement that changes a host-wide setting.

## Depends on / provides

### Depends on

| plan | what this plan uses | when |
|---|---|---|
| 01 | the history folder `local-dev/bench-run-history/`, its session lock, `bin/tree-hash.sh`, its machine-name rule; a peak session with the engines `eco-run-dev-O0` and `eco-run-dev-O2` on `jit-core` (01's `peak.sh --engines=eco-run-dev-O0,eco-run-dev-O2`; CSV `peak/<machine>/<run-id>.csv`, columns read: `engine`, `name`, `ok`, `median_ms`) | step 0, rule (a1) |
| 07 | `eco-run` options `-O<n>`, `--no-cache`, `--program-name` (contract 3.8); exit status 125 for engine failures (M33g) | step 1 |
| 05 | the lazy engine (contract 3); the unit log `ECO_RUN_UNIT_LOG` (05 Design 18: `functions.csv`, `plan.csv`, `events.csv`, `code.csv` with the columns of Design 4 below, plus `objects.csv`, which 14 ignores); the unit plan's independence of level, mode, threads and speculation (CGEN_106, 05 Design 5) | steps 1-4 |
| 06 | speculative lowering, on by default: the run option `--speculate=<off\|plan\|refs>` and `ECO_RUN_SPECULATE` (run-only); the unit log's extensions (`speculate=`/`spec_threads=` on the first line of `events.csv`, a `spec` column, `trigger` values `spec` and `exit`); its default policy `kDefaultSpeculatePolicy`; Model B, rule R-14B and Appendix B of this plan's draft, which 06 now owns (its rules SP-1 to SP-3) | steps 1-4 |
| 08 | landed, so that compiler-sized runs measure lowering and not the linear FDE scan (M20); this plan reads nothing of 08 | step 0 |
| 13 | none: every run passes `--no-cache` | |
| 15 | none for the measurement (15 lands after 14, M34); Appendix A.12 lists what a later series needs from 15 | |
| a bootstrap | `build/compiler/build-kernel/bin/eco` and `bin/eco-compiler-boot.mlir` (the compiler's optimized MLIR) | every rule; without it every rule is `not evaluated` |

This plan is linker-neutral (M21): it measures `eco-run` as built, with RuntimeDyld or JITLink,
and the decision record names the linker.

### Requirements on other plans

Under M29 a plan places requirements only on plans that land after it. The only plan after 14 is
15, and the measurement needs nothing from it. What this plan needed from 05 is in 05's revised
plan (Design 18, CGEN_106); what it needs from 01 is under "Contract changes", with what 14 does
if it is not placed.

### Provides

| name | kind | location |
|---|---|---|
| `bin/r14.py` (`collect`, `rules`), `bin/r14_selftest.py` | scripts | `local-dev/bench-run-history/bin/` |
| `r14/<machine>/runs.csv`, `r14/<machine>/<run-id>/` | session records | `local-dev/bench-run-history/` |
| rules R-14A-dev, R-14A-opt | verdicts | `r14.py rules`; this file's decision record |
| decision record | section of this file | step 5 |
| reserved for a later series: tier-1 body name `__eco_hot.<n>` | name | Appendix A.2 |

Nothing in this series uses these.

## Current state (verified 2026-12-15)

### 1. The engine under measurement does not exist yet

05 and 06 are plans (`plans/eco-run-jit-05-lazy-engine.md`,
`plans/eco-run-jit-06-speculative-lowering.md`, both `not-started`); their interfaces are taken from those plans and the contract
(`CONTRACT-LAZY.md` section 3), not from code. The facts this plan rests on:

- The whole-program MLIR pipeline runs up front; only LLVM work is lazy (contract 1, answer 1).
  The pipeline has no level: `EcoPipelineOptions` holds only `capClosedWorld`, `capRoots` and
  `reachability` (`runtime/src/codegen/EcoPipeline.h:72-88`). The LLVM-dialect module stays alive,
  read-only, for the whole run (contract 3.1).
- A unit is a function plus the callees certain to run with it; the plan is computed from the
  post-pipeline module alone and is deterministic (M33h). Every unit is lowered by one compile
  thread while the mutator that called it is parked (contract 3.2, 3.5, M33d).
- A function `n` has a stub `n` (one indirect jump through `__eco_slot.n`) and a body
  `__eco_body.n` in its unit. Calls inside a unit go to bodies directly; every other use of the
  function names `n` (contract 3.2, 3.4).
- Units are never freed; publication follows M33f's order (link, stack map section, unwind data,
  tooling events, instruction cache, slot stores, release of the mutator).
- Data is never lazy: one data unit defines every global (M33i).
- Unit lowering reuses EcoSplit's partition building and the partition worker of
  `runEcoBackend` (contract 3.6), in three stages: `LazyEngine::buildUnitModule`,
  `eco::lowerUnitModule`, `linkAndPublish` (05 Design 5, 9).
- 05's unit log (`ECO_RUN_UNIT_LOG`, 05 Design 18) writes `functions.csv`, `plan.csv`,
  `events.csv` and `code.csv` with this plan's columns, and `objects.csv`.
- 15 adds speculative lowering, on by default (`kDefaultSpeculatePolicy`): idle compile threads
  lower units not yet called at nice +10 and hold the objects; a first call of a held unit only
  links it. `--speculate=off|plan|refs` and `ECO_RUN_SPECULATE` select the policy (run-only).
  06 adds `spec` and `exit` rows, a `spec` column and the `speculate=`/`spec_threads=` header keys
  to `events.csv` (06 Design 12).

### 2. The partition worker, which lowers units

- When `job.partition` is set, the worker rejects unnamed globals and calls `externalizeAllLocals`
  (`runtime/src/codegen/EcoBackend.cpp:5480-5489`), which gives every local function, global,
  alias and ifunc external linkage and hidden visibility (`:839-857`). This happens before RS4GC
  (`:5619-5622`) and before the per-partition optimiser (`partition opt`, `:5625-5631`), and
  emission follows (`:5631-5639`).
- No `available_externally` function except a leaf import copy reaches RS4GC (`:5491-5497`);
  `isLeafImportCopy` (`:996-999`). Such copies are never emitted.
- EcoSplit makes import copies only above `-O0`: `imports` needs `optLevel != None`
  (`runtime/src/codegen/EcoSplit.cpp:847-848`), and so do leaf import copies (`cguOpt`,
  `:856-861`).
- Capacity hoisting runs at every level (`EcoBackend.cpp:5341-5360`, no level test); the GC-free
  stamps it needs come from the MLIR pipeline (CGEN_072, CGEN_074).
- The target machine is PIC, small code model, function and data sections (`:972-980`).
- EcoSplit splits at `-O0` too (`EcoSplit.cpp:812-826`). Two texts still say it needs a level
  above None: the comment at `runtime/src/codegen/EcoSplit.h:75-80` and CGEN_083
  (`design_docs/invariants.csv:725`). They are stale.
- The two largest functions of the compiler (about 35k MLIR ops) made their partitions finish up
  to 17 s after the rest at `-O2` (comment at `EcoSplit.cpp:364-369`).

### 3. Same signature at both levels: the spike on real partition objects

The archived plan's spike (2026-12-15, `/tmp/claude-1000/s/431616078055/scratchpad/jit-series/12/real/RESULTS.txt`)
lowered three programs of the JIT suite with `eco-boot-native -O0` and `-O2`
(`--split-codegen=4 --parallel-opt=cgu --emit=obj`) and compared the final IR of each partition:

- non-local functions defined at both levels: 2,076, 1,459 and 32; LLVM function type, calling
  convention (C for all), ABI attributes and GC strategy differ in **0** of them;
- no local function, alias or local global at either level; every non-local global has the same
  type, initialiser, alignment and constness at both levels;
- a mixed executable (tier-0 bodies renamed, tier-1 bodies renamed, jump stubs through slots,
  slots redirected by another thread with release stores at random moments) ran under a
  two-block nursery (5,414 minor and 13 major collections) with unchanged output. In that spike
  calls inside one object went to bodies directly and calls between objects through stubs, which
  is the call shape of 05's units.

The spike did not show in-process linking, compiler-sized objects, units (as opposed to
partitions) or arm64.

### 4. What lowering costs, by level (eager, whole compiler)

`eco-boot-native` lowering the compiler on this machine (24 cores, no SMT; `lscpu`), from the
lowering histories:

| run | MLIR, level | wall | user CPU | peak RSS |
|---|---|---|---|---|
| `bench-dev-history/lowering/devbox-xeon6/raw/20261212-222421-pr55-fe-off.txt` | dev (today's dev mode), `-O0` | 8.69 s | 115.08 s | 3.34 GB |
| `.../raw/20261212-220617-o0-pr44.txt` | dev, front-end switches on, `-O0` | 9.54 s | 120.00 s | 3.67 GB |
| `.../raw/20261212-134728-dev-baseline.txt` | dev, front-end switches on, `-O2` | 32.98 s | 513.97 s | 4.12 GB |
| `bench-history/lowering/devbox-xeon6/raw/20261214-163230-native-perf-final.txt` | optimized, `-O2` | 22.84 s | 389.12 s | 3.79 GB |

(The `bench-dev-history` paths are under `local-dev/`; RSS is `/usr/bin/time -v`'s maximum in
kB / 10^6.) The up-front part (parse, verify, MLIR pipeline) is about 3.9 s of wall in each
(`MLIR parse + verify` 0.85 s, `MLIR lowering pipeline` 3.02 s in `o0-pr44`). The rest is per
partition: at `-O0`, `partition emit` 55.90 s, `partition translate` 17.77 s, `partition RS4GC`
17.04 s (sums over workers); at `-O2` (`dev-baseline`) `partition emit` 254.31 s and
`partition opt` 197.79 s. Optimized-mode MLIR at `-O0` has not been lowered in any history.

**Consequence for a lazy engine.** A lazy run lowers each unit on one thread while the mutator
waits, so its total pause is roughly the single-thread lowering cost of the units it touches.
For the whole compiler that cost is of the order of its user CPU above, less the up-front part:
about 110 s at `-O0` and 385-510 s at `-O2`. A run that touches a share f of the lowering cost
pauses about f x 110 s (dev, `-O0`) or f x 385 s (optimized, `-O2`), against an eager wall of
8.7 s or 22.8 s on 24 cores. Contention in the eager runs makes the true single-thread cost
somewhat lower; per-unit fixed costs (one module, pass pipeline and emission per unit instead of
per partition) make it higher. Neither is measured.

### 5. What code costs, by level

- Dev suite history, 228 workloads with both rows `ok` (`local-dev/bench-dev-history/suite/devbox-xeon6/`,
  computed 2026-12-15 from the CSVs): `-O0` / `-O2` time, same front end (`20261212-221528-o0-pr44`
  against `20261212-135358-dev-baseline`): geomean **2.21**, median 1.98, range 1.00-11.67.
  Today's dev mode (`20261212-223419-pr55-fe-off`) against the same `-O2` row: geomean 2.60.
- Self-builds (`local-dev/bench-dev-history/selfbuild/devbox-xeon6/selfbuild.csv`, wall of three
  runs): `dev-baseline` (`-O2`) 61.8-63.5 s; `o0-pr44` (`-O0`, same front end) 135.1-137.4 s;
  `pr55-fe-off` (today's dev mode) 118.6-119.3 s. GC time is the same at both levels
  (3.5-3.8 s). Optimized mode today (`local-dev/bench-history/selfbuild/devbox-xeon6/selfbuild.csv`,
  `20261214-162609-native-perf-final`): 56.2-57.2 s, peak RSS 7.2-7.3 GB.
- `plans/dev-and-optimized-modes.md:385-389` records the same: lowering 9.4 s at `-O0` and 32.0 s
  at `-O2`; the `-O0` compiler self-compiles in 136 s against about 62 s.

### 6. Program state, roots and initialisers

- `__eco_init_globals` registers the type graph and the non-CAF, non-string-literal globals as GC
  roots (`runtime/src/codegen/Passes/EcoToLLVMGlobals.cpp:572-629`). CAF slots are rooted by
  `eco_caf_promote` at their first evaluation (`runtime/src/allocator/PermanentSpace.cpp:82-96`).
- The only global constructor the backend emits is the call census's, under `ECO_CALL_CENSUS`
  (`EcoBackend.cpp:396-400`).
- A saturated closure call goes to `_fast_evaluator` directly (comment at
  `runtime/src/codegen/Passes/EcoToLLVMClosures.cpp:2392-2401`); no code compares code addresses.

### 7. Exit paths

- `eco_terminate_process` flushes and calls `std::exit(code)` (`runtime/src/allocator/RuntimeExports.cpp:3246-3258`);
  `System.exit` records the code and calls `std::exit(code)`
  (`system-kernel/src/eco-system/System/System.cpp:284-297`). The third exit is the return
  from the guest's `main` through 07's driver. A grep for `std::exit(` over `runtime/src`,
  `elm-kernel/src` and `system-kernel/src` finds only these two.
- The runtime registers `std::atexit` handlers for its statistics dumps
  (`RuntimeExports.cpp:479`, `:1062`, `:1231`, `:1398`, `:1531`, `:1621`), so a later design
  cannot end the process with `_exit` without losing them.

### 8. Threads and the collector

- One mutator per process; collector helpers mark and promote in the background; service threads
  never touch the heap (`THEORY.md:25`, `:27`). Background marking is the default
  (`CONC_MARK = 2`, up to 4 markers, `runtime/src/allocator/AllocatorCommon.hpp:313-324`).
- The collector's helper threads are named (`runtime/src/allocator/GCHelperPool.cpp:224-226`);
  the mutator is not, so a profile must learn its thread id another way (Design 3).
- A stack map record is found by return address (`StackMapLookup::find(uint64_t returnAddress)`,
  `runtime/src/allocator/StackMap.hpp:174`), so two bodies of one function never share a record.

### 9. Profiling on this host

- `/proc/sys/kernel/perf_event_paranoid` is 3: unprivileged `perf_event_open` is refused.
- `sudo -n perf --version` prints `perf version 6.1.194`; `/usr/bin/setpriv` exists.
- Checked 2026-12-15 with a 0.15 s Python loop:
  `sudo -n perf record -q -e cpu-clock -F 997 -k CLOCK_MONOTONIC -o f -- setpriv --reuid=... -- <cmd>`,
  then `perf script -i f -F tid,time,period,ip --ns` prints `<tid> <seconds>: <period ns> <hex ip>`
  (for example `2480391 4486476.135409080:    1003009            4d49da`), on the same clock as
  Python's `time.clock_gettime(time.CLOCK_MONOTONIC)`; kernel-mode samples have `ffffffff...`
  addresses; `perf report --stats` prints `SAMPLE events:` (and `LOST` lines when events are lost).
- `membarrier(MEMBARRIER_CMD_REGISTER_PRIVATE_EXPEDITED_SYNC_CORE)` and
  `MEMBARRIER_CMD_PRIVATE_EXPEDITED_SYNC_CORE` both return 0 (the archived spike's binary
  `/tmp/claude-1000/s/431616078055/scratchpad/jit-series/12/mb/mb`, run again 2026-12-15).
- `MemTotal` 16,374,632 kB.

### 10. What LLVM's ORC offers for these features

`ReOptimizeLayer` (`/opt/llvm-mlir/include/llvm/ExecutionEngine/Orc/ReOptimizeLayer.h:28`,
call-count threshold 10 at `:82`) and `IRSpeculationLayer` (`Orc/Speculation.h:171`, with the
`BlockFreqQuery` and `SequenceBBQuery` analyses at `Orc/SpeculateAnalyses.h:36`, `:48`) are IR
layers. `eco-run` lowers units through its own backend to objects (contract 3.6), so neither
applies. Their ideas appear as a CPU-time threshold in Model A (call counts are the
alternative of A.3) and, for likely callees, in 06's speculation policies.

### 11. What existing data cannot tell

The share f of the lowering cost a run touches, the per-unit costs, and how concentrated a run's
time is in few units. (How well a unit's references predict the next first calls is 06's
question.) The archived
plan's page-fault measurement counted EcoSplit partitions, which mix functions without regard to
calls, so it says nothing about units. Every rule therefore reads measurements of the lazy engine.

## Design

### 1. Questions and rules

| rule | question | deciding runs | verdict sets |
|---|---|---|---|
| R-14A-dev | Would re-lowering hot units at `-O2` make long dev-mode runs at least 15 % faster, at bounded memory, while `-O2` everywhere is not simply affordable? | the compiler's dev MLIR, `-O0` and `-O2`, short and long probe | whether the later series builds tiering for dev mode |
| R-14A-opt | Would an `--optimize` run that starts at `-O0` and re-lowers hot units beat lazy `-O2` on short runs without losing on long ones? | the compiler's optimized MLIR, `-O0` and `-O2` | whether tiering also serves `--optimize` |

Speculative lowering, which the draft measured here as R-14B, is 06's (rules SP-1 to SP-3; M35l).

Each rule prints GO, NO-GO or `not evaluated (<reason>)` (M12). A GO is **provisional**: the
model is optimistic (Design 4), and the later series' first step is a prototype measured against
the same bars. A NO-GO on an optimistic model is final for this engine.

### 2. The runs

One program decides: the compiler, because it is the compiler-sized program of the series and
its lowering costs dominate (Current state 4). Two probes:

- **P_short:** the compiler makes Hello: a copy of `examples/system/elm.json` and
  `examples/system/src/` in a temporary folder, then
  `make src/Hello.elm --optimize --local-package eco/system=/work/system-kernel
  --local-package eco/experimental=/work/experimental-kernel --output=<tmp>/hello.mlir`.
  Check: status 0 and a non-empty `hello.mlir`.
- **P_long:** the compiler makes itself, in `build/compiler/build-kernel`:
  `make --optimize --kernel-package eco/compiler --local-package eco/kernel=/work/eco-kernel
  --builddir=r14-<tag> --output=<tmp>/self-<tag>.mlir /work/compiler/src/Terminal/Main.elm`,
  after removing `eco-stuff/*/r14-<tag>` (cold), which is removed again afterwards. This is the
  self-build's command (`benchmarks/fe-loop-run.sh:14-19`) without `--stats` and without its
  environment, in a build directory of its own so the bootstrap's cache is not touched. Check:
  status 0, and the output byte-identical across every P_long run of the session (the program
  must behave the same at every level).

Two MLIR files of the compiler: the optimized one, `build/compiler/build-kernel/bin/eco-compiler-boot.mlir`,
and the dev one, made at the start of the session as `local-dev/bench-dev-history/bin/lowering.sh:61-65`
makes it (`./bin/eco make --builddir=r14-devmlir --kernel-package eco/compiler
--local-package eco/kernel=/work/eco-kernel --output=<f> /work/compiler/src/Terminal/Main.elm`,
then the build directory is removed).

Every run is `eco-run --no-cache -O<l> --program-name=eco <mlir> -- <probe args>`, with
`ECO_RUN_UNIT_LOG=<run dir>/<tag>` and no other `ECO_` variable. No run passes `--speculate`:
the engine measured is the one users get, with 06's speculation at its default policy and thread
count, which each run's unit log records (`speculate=`, `spec_threads=` on the first line of
`events.csv`; Design 3 says what speculation changes in the attribution). The matrix, for mode m
in {dev, opt} and level l in {0, 2}:

| tag | probe | perf | used for |
|---|---|---|---|
| `<m>-O<l>-long` | P_long | no | the observed exit time and peak RSS; the perturbation check's twin |
| `<m>-O<l>-long-perf` | P_long | yes | per-unit time (A); at `-O2` also the per-unit lowering and link costs L_2, K_2 (Design 4) |
| `<m>-O<l>-short` | P_short | no | rules (a2) and (o1) |

Twelve runs, each once (measure-once rule), one at a time under 01's session lock. The P_long
runs dominate: about 2 minutes each at `-O0` (dev self-build 119 s AOT), plus the lazy pauses.
(The draft's four `--eager` runs gave per-unit costs for Model B only; they are gone with it.)

### 3. Attributing mutator time to units

The perf runs wrap the command as Current state 9 shows (`-e cpu-clock -F 997 -k
CLOCK_MONOTONIC`, the user's ids through `setpriv`, the environment through `env -i`). Then:

1. The **mutator** is the thread whose id appears as `requester_tid` in the unit log's `main` and
   `call:` rows (05 Design 18). No other thread runs Elm code (`THEORY.md:25`). Rows with other
   `trigger` values (06's `spec` and `exit`, and any later one) are skipped (step 2).
2. A sample counts if its tid is the mutator's and its time lies between the `main` row and the
   end of the process. Its weight is its period (ns).
3. Its address is attributed with the unit log's code table: inside a body of function i, to i's
   unit; inside the stub object, to `ENGINE`; anywhere else (runtime, kernels, libc, the kernel's
   `ffffffff...` addresses), to `HOST`.
4. For each unit u: T_l(u), the seconds of mutator samples in u, and N_l(u), their count, per
   level l.

A sample is never attributed to a unit across objects, because units never inline each other's
bodies (cross-unit calls go through stubs). One exception: at `-O2` EcoSplit's import copies
(Current state 2) can inline a small leaf of another unit into a caller; its time then counts for
the caller at `-O2` and for the callee at `-O0`. This shifts per-unit ratios slightly; the model
clamps them (Design 4).

**What speculation changes.** Every run has 06's speculation on (its default), so:

- *Samples.* Speculative threads run MLIR and LLVM, never Elm code, so step 2's thread filter
  drops their samples; they reach no unit's T_l(u). They compete with the mutator for cores and
  memory bandwidth (at nice +10, 06), which slows the mutator a little in every run alike; the
  ratios r(u) compare two runs that both carry it.
- *Addresses.* A held unit (lowered, not linked) has no code row: `code.csv` lists linked bodies
  only (05 Design 18), and the mutator can only run linked code. So every mutator sample in a
  unit still finds its range.
- *Pauses.* A `call:` row's pause (`released_s - request_s`) is shorter when its unit was held
  (`spec` `held`: a link only) or joined (`spec` `joined`: the rest of a running job). Model A
  keeps the `-O0` run's pauses as they are (tiering does not touch first calls), so the measured
  speculation benefit stays in both sides of (a3) and (o2).
- *Costs.* For units in `call:` rows with `spec` `held` or `joined`, `start_s` and `lowered_s`
  are the speculative job's (06 Design 12), lowered at nice +10 beside other jobs: L_2(u) is then
  an overestimate of a tier job's cost, which errs towards NO-GO.
- *Threads.* Tier jobs would share the compile threads with speculative jobs (06's requirement on
  14, Appendix A.7). Model A gives tiering k = 2 threads of its own, which is optimistic while
  speculation is busy. The script prints, for information, the prediction with tier jobs held
  back until the last `spec` row's `lowered_s` (speculation idle); a GO whose margin vanishes in
  that variant is reported as such in the decision record.

The same attribution with `--speculate=off` would give larger pauses and the same samples; it is
not run (the users' engine is the default one, and the measure-once rule holds).

### 4. Model A: tiering

Inputs for one mode: the `-O0` perf run of P_long (the run being tiered), the `-O2` perf run of
P_long (code speed per unit), and the `-O2` unit logs (lowering cost per unit).

- `samples`: the `-O0` run's mutator samples in time order, as (t, unit, d).
- `pauses`: the `-O0` run's lazy pauses, `(request_s - main_s, released_s - request_s)` per
  `call:` row, whatever its `spec` value. Tiering does not change them: first calls still lower
  at `-O0` on demand (or link a held `-O0` object).
- `residual`: the `-O0` run's exit time after `main` minus the sample time and the pauses (time
  the mutator was off CPU for other reasons: I/O, sleeps). Unchanged by tiering.
- r(u) = T_2(u) / T_0(u), clamped to [0.1, 1.0], when N_0(u) and N_2(u) are both at least 20;
  otherwise the whole program's ratio over unit samples, clamped the same way.
- L_2(u), K_2(u): lowering and link-plus-publish seconds of u at `-O2`, from the `-O2` perf
  P_long log's `call:` row of u: L_2 = `lowered_s - start_s`, K_2 = `published_s -
  max(lowered_s, request_s)` (for a unit lowered on demand the link follows the lowering; for a
  held one it follows the call). A unit with no `call:` row in that log is not eligible (the
  `-O2` run never called it, so no cost was measured; the P_long outputs are identical, so this
  happens only to units whose first call depends on timing, which the decision record counts).

The model replays the `-O0` run on a virtual clock. A unit becomes **hot** when its accumulated
`-O0` CPU reaches theta = 10 ms. A hot unit is queued if it is **eligible**: it is not the unit
of `__eco_init_globals` (run once) and L_2(u) <= Lmax = 0.25 s (the exit bound, Appendix A.8).
k = 2 background threads lower queued units in order, each taking L_2 + K_2. From the moment a
unit's job ends, its samples advance the clock by d x r(u) instead of d. The predicted time
after `main` is the final clock plus `residual`.

What the model leaves out, all of which make a real tiered run slower: background threads
competing with the mutator, the collector's markers and 06's speculative threads for cores and
memory bandwidth (Design 3); tier-0
frames that stay live after the switch (a long-running loop in a tier-0 body, and calls inside a
unit, which go to the tier-0 bodies directly and never through a slot); the stub's indirect jump.
So a NO-GO is safe, and a GO needs a prototype.

The code (it goes into `r14.py`; step 3):

```python
HOST, ENGINE = -1, -2

def clamp(x, lo, hi):
    return max(lo, min(hi, x))

@dataclass(frozen=True)
class Sample:
    t: float    # seconds since the guest's main, mutator thread only
    unit: int   # unit id, or HOST / ENGINE
    d: float    # the sample's period in seconds

@dataclass(frozen=True)
class Pause:
    t: float    # request time, seconds since the guest's main
    dur: float  # released - request

@dataclass(frozen=True)
class TierParams:
    theta: float = 0.010   # s of tier-0 CPU in one unit before it is queued
    k: int = 2             # background threads
    lmax: float = 0.25     # s: units whose -O2 lowering takes longer are never re-lowered
    min_samples: int = 20

def simulate_tiering(samples, pauses, residual, counts2, time2, L2, K2, excluded, p):
    """Model A. samples/pauses: the tier-0 run; counts2/time2: per-unit samples and seconds of
    the plain run at the higher level; L2/K2: per-unit lowering and link+publish seconds at
    that level; excluded: units never re-lowered."""
    counts0, time0 = {}, {}
    for s in samples:
        if s.unit >= 0:
            counts0[s.unit] = counts0.get(s.unit, 0) + 1
            time0[s.unit] = time0.get(s.unit, 0.0) + s.d
    elm0, elm2 = sum(time0.values()), sum(time2.values())
    r_all = clamp(elm2 / elm0, 0.1, 1.0) if elm0 > 0 and elm2 > 0 else 1.0

    def ratio(u):
        if counts0.get(u, 0) >= p.min_samples and counts2.get(u, 0) >= p.min_samples:
            return clamp(time2[u] / time0[u], 0.1, 1.0)
        return r_all

    def eligible(u):
        return u not in excluded and u in L2 and u in K2 and L2[u] <= p.lmax

    free = [0.0] * p.k
    queue = deque()          # (unit, enqueue time)
    running = []             # heap of (finish, unit)
    up = {}                  # unit -> virtual time its tier-1 code is published
    cum, queued = {}, set()
    bg_cpu = 0.0

    def advance(v):
        nonlocal bg_cpu
        while True:
            nc = running[0][0] if running else None
            ns = None
            if queue:
                i = min(range(p.k), key=lambda j: free[j])
                ns = max(free[i], queue[0][1])
            if nc is not None and nc <= v and (ns is None or nc <= ns):
                f, u = heapq.heappop(running)
                up[u] = f
            elif ns is not None and ns <= v:
                u, _ = queue.popleft()
                f = ns + L2[u] + K2[u]
                free[i] = f
                bg_cpu += L2[u] + K2[u]
                heapq.heappush(running, (f, u))
            else:
                return

    stream = [(q.t, 0, q) for q in pauses] + [(s.t, 1, s) for s in samples]
    stream.sort(key=lambda x: (x[0], x[1]))
    v, late = 0.0, 0.0
    for _, kind, x in stream:
        advance(v)
        if kind == 0:
            v += x.dur
            continue
        u = x.unit
        if u >= 0 and u in up and up[u] <= v:
            v += x.d * ratio(u)
            late += x.d
        else:
            v += x.d
        if u >= 0:
            cum[u] = cum.get(u, 0.0) + x.d
            if u not in queued and cum[u] >= p.theta and eligible(u):
                queued.add(u)
                queue.append((u, v))
    advance(v)
    return {"t_pred": v + residual, "switched": len(up), "bg_cpu": bg_cpu,
            "late_share": late / elm0 if elm0 > 0 else 0.0}
```

`late_share` is the share of tier-0 unit time that ran after its unit switched. The script also
prints, for information only, the prediction for theta in {1, 10, 100} ms, k in {1, 2, 4} and
Lmax in {0.1, 0.25, 1.0} s, and the share of unit time spent in eligible units.

**Memory.** A tiered run holds the `-O0` run's memory, the `-O2` code of the switched units and
the `-O2` lowering's working memory on k threads. The rules bound it from above by
Mpred = RSS_0 + max(0, RSS_2 - RSS_0) + sum of `object_bytes` at `-O2` of the switched units,
with RSS_l the peak RSS of the plain P_long run at level l. Both RSS figures include speculation's
held objects (at most 06's 256 MiB budget), as a tiered run with speculation would.

### 5. Model B (moved to 06)

The draft's speculation model, its policies and its code are 06's (M35l); 06 measures speculation
on the engine itself and needs no model.

### 6. The rules

Notation: S_{m,l} is the exit time (process start to end, seconds) of the plain P_short run of
mode m at level l, and RSS_{m,l} the peak RSS of the plain P_long run. P_{m,l} is the exit time
of the **perf** P_long run and M_{m,l} its `main` time (from the unit log). Model A replays a perf
run, so its prediction is compared with perf runs only: both sides carry the same profiling
overhead, which Design 7 bounds at 10 %.

**R-14A-dev** (dev mode):

- (a1) the `jit-core` geomean of `eco-run-dev-O0` / `eco-run-dev-O2` in 01's peak session is at
  least **1.5**, over the workloads `ok` in both engines;
- (a2) `-O2` is not simply affordable in dev mode: S_{dev,2} - S_{dev,0} >= **2.0 s**;
- (a3) M_{dev,0} + Tpred <= **0.85** x P_{dev,0}, and P_{dev,0} - (M_{dev,0} + Tpred) >= **5.0 s**,
  where Tpred is Model A on the dev `-O0` perf run, with `-O2` from the dev `-O2` runs;
- (a4) Mpred <= **12 GiB**.

GO if all hold; NO-GO if one fails. If (a2) fails, the verdict line says
`NO-GO (dev mode could run at -O2: <n> s more on P_short)`, and the decision record passes that
to the master as a question about dev mode's default level, which is not 14's to decide.

**R-14A-opt** (`--optimize`):

- (o1) a short run gains: S_{opt,0} <= **0.7** x S_{opt,2} and S_{opt,2} - S_{opt,0} >= **1.0 s**;
- (o2) a long run does not lose: M_{opt,0} + Tpred_opt <= P_{opt,2}, Tpred_opt being Model A on the
  optimized `-O0` perf run with `-O2` from the optimized `-O2` runs (no margin: the model is
  optimistic);
- (o3) Mpred_opt <= **12 GiB**.

GO if all hold; NO-GO if one fails. Speculation is on in both `-O2` runs this rule reads
(Design 2), so the `-O2` pauses it compares against are those of the shipped engine.

Why these numbers:

- **1.5 (a1)** is 01's R-14b bar (pre-round 01, D-7): a gap below it does not pay for a second
  compilation of the hot code. AOT measures 2.21 (Current state 5).
- **2.0 s (a2)**: if `-O2` costs a short dev run less than that, making dev mode `-O2` is simpler
  than any tiering.
- **0.85 and 5.0 s (a3)**: 15 % of a run of minutes is a gain a user notices; 5.0 s is 01's
  compile-cost bar of R-14b.
- **0.7 and 1.0 s (o1)**: starting at `-O0` must save a visible share of a short run's wait.
- **12 GiB (a4, o3)**: 77 % of this machine's 15.6 GiB, the archived plan's bar: a compiler-sized
  program must not need a bigger machine than the series measures on.

### 7. Validity: when a rule is `not evaluated`

| check | reason printed |
|---|---|
| a run of the matrix that a rule needs is missing, failed its probe check, or ended with a status other than 0 | `run <tag> missing or failed` |
| the P_long outputs differ between runs | `P_long output differs (<tag>)` |
| the `plan_hash` of the logs differs within one mode | `unit plan differs between runs of <mode>` |
| the `speculate=` or `spec_threads=` values of the logs differ (a log without them counts as `off`, 0) | `speculation differs between runs (<tag>)` |
| a log has no `main` row, or no `requester_tid` | `unit log incomplete (<tag>)` |
| a perf run lost events (`LOST` in `perf report --stats`) or has fewer than 1,000 mutator samples | `perf data unusable (<tag>)` |
| a perf run's exit time is above 1.10 x its plain twin's | `perf perturbed <tag> (<ratio>)` |
| 01's peak session is missing, or its `ok` sets differ between the two engines | `no peak session` / `ok sets differ` |
| no bootstrap (no compiler MLIR) | `no bootstrap` |
| `llvm-config --assertion-mode` differs from the mode the peak session recorded (M31 U4) | `assertion modes differ` |

### 8. Predicted outcome from existing data

These are expectations, not inputs. Each depends on f, the share of the compiler's lowering cost
a run touches, which no existing data gives (Current state 11). The figures use f = 0.3 for
P_long to show the scale.

- **A-dev: GO expected, for long runs only.** (a1): AOT 2.21. (a2): `-O2` adds about
  f_short x 400 s of lowering to a short run (user CPU 514 s against 115 s), so any P_short that
  touches more than 0.5 % of the lowering cost passes. (a3): the dev self-build runs 119 s at
  `-O0` and about 62 s with the same front end at `-O2`; GC (3.6 s) does not change. If the hot
  units lower in about 10 s on two threads and 80 % of the mutator's time is in units, the saving
  is about (119 - 10) x 0.8 x (1 - 1/2.2) = 48 s, far above 15 %. The risks are a flat profile,
  units above Lmax (the compiler's 35k-op functions), and long-lived tier-0 frames, which the
  model does not see.
- **A-opt: open; speculation decides it.** (o1): a short run pays `-O0` lowering instead of
  `-O2` (about a quarter of the CPU). (o2): with f = 0.3 and no speculation a lazy `-O2`
  self-build would take about 57 + 115 = 172 s, a tiered one about 33 s of `-O0` pauses plus a
  run between 57 s and 119 s, so (o2) would hold. With speculation on (the measured engine), the
  lazy `-O2` run approaches 57-65 s if 06's SP rules hold, below the tiered run, and (o2) fails.
  The measurement says which.

### 9. Alternatives considered for the measurement

| alternative | why it lost |
|---|---|
| page faults of the AOT executable (the archived plan) | measures partitions or pages, not units; units exist only in the lazy engine |
| counters compiled into the units | product code (non-goal); perf on an unchanged engine gives time directly |
| 15's perf map for attribution | 15 lands after 14 (M33b); the unit log's code table gives the same ranges from the engine that owns them |
| running each P_long configuration several times | the measure-once rule; the perturbation check uses one plain twin |
| Bench and Hello as deciding programs | their whole `-O2` lowering is 1-3 s (`plans/dev-and-optimized-modes.md:441-443`); they cannot reach the bars, and the compiler is the case that matters |
| deriving per-unit costs from the eager lowering histories | they record partition totals, not units |
| measuring with `--speculate=off` | it measures an engine users do not get; tiering's gain would be judged against pauses speculation removes |

### 10. Platforms

The measurement runs on Linux x86-64 glibc only (perf, `sudo`, `setpriv`, `/usr/bin/time -v`),
as 01's harness does. The appendices say what each design needs elsewhere.

## Implementation steps

All paths are under `/work`. Rules for every step:

- Commands run once, output to a file under `/tmp` (`2>&1 | tee /tmp/...`), and the file is read.
  Temporary files only under `/tmp`. Never `pkill -f` or `pgrep -f`. `ulimit -c 0` before
  anything that may crash.
- No `full`, `check`, `bootstrap` or `ECO_HEAP_VALIDATE` build is part of this plan.
- Nothing under `runtime/`, `compiler/`, `elm-kernel/`, `eco-kernel/`,
  `system-kernel/`, `experimental-kernel/` or `design_docs/` changes.

### Step 0: preconditions

1. `head -4` of the plan files of 01, 07, 05, 08 and 06 shows `status: done`. `grep -n
   'ECO_RUN_UNIT_LOG' runtime/src/jit/*.cpp` finds 05's unit log, and `grep -n
   'kDefaultSpeculatePolicy' runtime/src/jit/*.h` 06's default (write both lines into
   `session.json` in step 1). If the unit log is missing, stop and tell the master.
2. `build/runtime/src/codegen/eco-run` exists; `build/compiler/build-kernel/bin/eco` and
   `bin/eco-compiler-boot.mlir` exist (a bootstrap of the current tree; do not start one for this
   plan).
3. `sudo -n true && sudo -n perf --version && ls /usr/bin/setpriv /usr/bin/time` succeed.
4. 01's peak session with `eco-run-dev-O0` and `eco-run-dev-O2` exists for the current tree
   (`tree_hash` equals `local-dev/bench-run-history/bin/tree-hash.sh`'s output). If not, record it
   with 01's command (`ECO_RUN=build/runtime/src/codegen/eco-run
   local-dev/bench-run-history/bin/peak.sh --engines=eco-run-dev-O0,eco-run-dev-O2 r14-peak-dev`)
   and note its run id.

**Check:** the four items hold; the decision record's "Inputs" can be filled.

### Step 1: `bin/r14.py collect`

New file `local-dev/bench-run-history/bin/r14.py` (Python 3.11, standard library only, run with
`python3 -I`). Usage:

```
r14.py collect [--hist DIR] [--eco-run PATH] [--force] <label>
r14.py rules --run=<run-id> --peak-dev=<01 peak run id> [--hist DIR]
```

`collect`:

1. Refuses to start if any environment variable starts with `ECO_` (as 01's scripts do), if the
   1-minute load is above 1.0 (`--force` overrides), or if a precondition of step 0 items 2-3
   fails. Takes 01's session lock (the lock file 01's scripts take; `LOCK` at the top of `r14.py`
   holds its path) for the whole session.
2. Run id `YYYYMMDD-HHMMSS-<label>`; run directory `r14/<machine>/<run-id>/`, the machine name as
   01 determines it. Writes `session.json`: run id, `tree_hash`, `eco-run`'s sha256,
   `llvm-config --assertion-mode` (`/opt/llvm-mlir/bin/llvm-config`), the JIT linker
   (RuntimeDyld, or JITLink if 11's front matter records GO), `nproc`, `MemTotal`, the grep line
   of 06's `kDefaultSpeculatePolicy` (step 0). After the runs it adds `speculate` and
   `spec_threads` from the first run's `events.csv` header (Design 7 checks that all agree).
3. Makes the dev MLIR (Design 2) into `/tmp/eco-r14.<id>/eco-dev.mlir`, untimed.
4. Runs the twelve runs of Design 2 in this order: the four short runs, then for each (mode,
   level) the plain P_long run followed by its perf twin. Each run (no `--speculate`, no
   `ECO_RUN_SPECULATE`: the default policy, Design 2):

   ```python
   def run_one(sess, tag, mlir, level, argv, cwd, perf=False):
       d = sess.dir
       env = ["HOME=" + os.environ["HOME"], "PATH=/usr/bin:/bin", "LANG=C.UTF-8",
              f"ECO_RUN_UNIT_LOG={d}/{tag}"]
       cmd = [sess.eco_run, "--no-cache", f"-O{level}", "--program-name=eco"]
       cmd += [mlir, "--"] + argv
       cmd = ["/usr/bin/time", "-v", "-o", f"{d}/{tag}.time"] + cmd
       if perf:
           cmd = ["sudo", "-n", "perf", "record", "-q", "-e", "cpu-clock", "-F", "997",
                  "-k", "CLOCK_MONOTONIC", "-o", f"{sess.tmp}/{tag}.perf.data", "--",
                  "setpriv", f"--reuid={os.getuid()}", f"--regid={os.getgid()}",
                  "--init-groups", "--", "env", "-i"] + env + cmd
       else:
           cmd = ["env", "-i"] + env + cmd
       t0 = time.clock_gettime(time.CLOCK_MONOTONIC)
       with open(f"{d}/{tag}.out", "wb") as o, open(f"{d}/{tag}.err", "wb") as e:
           rc = subprocess.run(cmd, cwd=cwd, stdout=o, stderr=e).returncode
       t1 = time.clock_gettime(time.CLOCK_MONOTONIC)
       return {"tag": tag, "rc": rc, "start_mono": t0, "end_mono": t1, "exit_s": t1 - t0}
   ```

   then the probe's check (Design 2), and for a perf run step 2's reduction. A run's record
   (`tag`, `rc`, `ok`, `start_mono`, `end_mono`, `exit_s`, `max_rss_kb` from the `.time` file's
   `Maximum resident set size (kbytes):` line) is appended to `<run-id>/runs.csv`.
5. Removes `/tmp/eco-r14.<id>/` (MLIR copies, perf data, probe folders) and the `r14-*` build
   directories under `build/compiler/build-kernel/eco-stuff/*/`. Appends one line to
   `r14/<machine>/runs.csv`: `run_id,tree_hash,eco_run_sha256,assertion_mode,linker,ok_runs`.
   Gzips the unit logs (`*.events.csv`, `*.code.csv` and the plan files stay readable through
   `gzip.open`).

**Check:** on a tree without a bootstrap, `collect` stops with `no bootstrap` and exit 1; with
`ECO_RUN_UNIT_LOG=x` in the environment it refuses with the variable's name.

### Step 2: readers and the perf reduction

In `r14.py`:

1. `read_unit_log(prefix)` returns `(functions, plan, events, header)`:
   `functions` maps a function index to `(name, unit)`; `plan` maps a unit to
   `(ops, members, refs)`; `events` is the list of rows as dicts with floats for the times and
   `None` for empty cells; `header` the `key=value` pairs of the events file's first line. Every
   file's first line must name version `v1`, else `ValueError`. The reader follows 05 Design 18's
   extension rules: it reads columns by their header names (with `csv.DictReader`), so appended
   columns (`ops`, `cache`, 06's `spec`, later ones) are carried but ignored; it accepts any
   further `key=value` pairs on a first line (06's `speculate=` and `spec_threads=` are read,
   others kept); it keeps only `events` rows whose `trigger` is `main`, `start`, `eager` or starts
   with `call:` and counts the skipped rows per `trigger` value (06's `spec` and `exit`, or any
   other) for the run's record; it opens only the four files it reads, so `objects.csv` and any
   later file are never looked at.
2. `code_table(prefix)` reads `<prefix>.code.csv` into two sorted lists (`starts`, entries
   `(end, unit)`), `unit` = the function's unit for a body row and `ENGINE` for a stub-object row;
   `attribute(ip)` does a `bisect` on `starts`.
3. `reduce_perf(tag)`:

   ```sh
   sudo -n chown $(id -u):$(id -g) <tmp>/<tag>.perf.data
   perf report -i <tmp>/<tag>.perf.data --stats > <dir>/<tag>.perfstats.txt
   perf script -i <tmp>/<tag>.perf.data -F tid,time,period,ip --ns > <tmp>/<tag>.script.txt
   ```

   Each script line splits into `tid`, `time` (strip the trailing `:`), `period` (ns) and `ip`
   (hex), as Current state 9 shows; a line that does not split into four such fields is an error
   that prints it. Kept: lines with the mutator's tid and `main_abs <= time <= end_mono`, where
   `main_abs = epoch_monotonic_ns / 1e9 + main row's request_s`. Each becomes `(time - main_abs,
   attribute(ip), period / 1e9)`. Written as `<tag>.samples.csv.gz` (`t_s,unit,d_s`). The
   `perfstats` file's `LOST` lines and the kept count go into the run's record.

**Check:** on the first session, `zcat <tag>.samples.csv.gz | head` shows times from 0 upward and
units mostly `>= 0`; `r14.py` prints the share of samples per class (unit, host, engine) for each
perf run.

### Step 3: the model and the self-test

1. Put `simulate_tiering` (Design 4) into `r14.py` with its imports (`heapq`,
   `collections.deque`, `dataclasses.dataclass`).
2. `tiering_inputs(run, mode)` builds its arguments from step 2's readers as Design 4 defines
   them: `unit_costs(events)` returns L2 and K2 from the `call:` rows (`L = lowered_s -
   start_s`, `K = published_s - max(lowered_s, request_s)`), and the count of units the `-O0`
   run called but the `-O2` run did not is printed. A second call with `hold_until` = the
   largest `lowered_s` over the `-O2` log's skipped `spec` rows (step 2 keeps that maximum) gives
   the information-only variant of Design 3 (tier jobs start no earlier than that time).
3. New file `local-dev/bench-run-history/bin/r14_selftest.py`, run as
   `python3 -I local-dev/bench-run-history/bin/r14_selftest.py`; it imports `r14` from its own
   folder and asserts (tolerance 1e-3):

   | case | input | expected |
   |---|---|---|
   | A1 | unit 0: 10,000 samples of 1 ms at `-O0`; at `-O2` 5,000 samples, 5.0 s; L2 0.1 s, K2 0.01 s | `t_pred` 5.06, `switched` 1, `bg_cpu` 0.11, `late_share` 0.988 |
   | A2 | as A1 with L2 0.3 s (above Lmax) | `t_pred` 10.0, `switched` 0 |
   | A3 | as A1, unit 0 excluded, one pause of 1 s at 5 s, residual 2 s | `t_pred` 13.0 |
   | R1 | a unit log written by the test into its temp folder: `events.csv` first line with `speculate=plan spec_threads=7 future=1`, header with `cache,spec,extra` appended, rows `main`, `call:3` (`spec` `held`), `call:4` (`spec` `none`), two `spec` rows, one `exit` row, one row with trigger `later`; an `objects.csv` with a malformed line; a file `<prefix>.other.csv` | `read_unit_log` returns 3 events (`main`, both `call:`), header `speculate` = `plan`; skipped counts `spec` 2, `exit` 1, `later` 1; no error |
   | R2 | R1's two `call:` rows: held (`request_s` 2.0, `start_s` 0.5, `lowered_s` 0.9, `published_s` 2.02), demand (`request_s` 3.0, `start_s` 3.0, `lowered_s` 3.2, `published_s` 3.21) | L 0.4 and 0.2, K 0.02 and 0.01 |

   A1-A3 passed in the scratch prototype of the draft
   (`/tmp/claude-1000/s/431616078055/scratchpad/jit-series/lazy/12/selftest.py`); R1 and R2 are
   new.

**Check:** the self-test prints `ALL OK` and exits 0. Changing A2's expected `t_pred` to 9.0 makes
it fail with the actual value printed.

### Step 4: `bin/r14.py rules`

`rules --run=<id> --peak-dev=<id>` loads the session, evaluates Design 7's checks, runs the model
and prints, for each rule, the input lines and then one verdict line:

```
R-14A-dev hot re-lowering in dev mode: (a1) geomean 2.31 >= 1.5; (a2) +14.20 s >= 2.0 s;
  (a3) 81.4 s <= 0.85 x 121.9 s, saving 40.5 s >= 5.0 s; (a4) 9.1 GiB <= 12 GiB
  => GO
```

(numbers illustrative). Verdicts are computed by `verdict_a_dev(o)` and `verdict_a_opt(o)`,
which return `"GO"` or `"NO-GO"` or raise `NotEvaluated(reason)`, so the record and the tests can
call them. The input lines include the policy (`speculate=<p> spec_threads=<n>`) and, per
`-O2` run, the pause total split by the `call:` rows' `spec` values (`none`, `held`, `joined`).
It writes `<run-id>/models.csv` (one row per model evaluation:
rule, configuration, parameters, every output of the model) and exits 0, or 1 if a rule is
`not evaluated` because a run failed.

Rule (a1) reads 01's peak session CSV through one function, `peak_geomean(peak_id)`, which is the
only place that knows 01's file layout (01 Provides: `peak/<machine>/<run-id>.csv`, columns
read by name: `engine`, `name`, `ok`, `median_ms`).

**Check:** on a copy of a session with the `dev-O0-long-perf` run's record set to `ok=false`,
R-14A-dev prints `not evaluated (run dev-O0-long-perf missing or failed)` and R-14A-opt still
evaluates; with `--peak-dev` naming a missing run, R-14A-dev prints `not evaluated (no peak
session)`; with one `events.csv` header's `speculate=` edited to `off`, both rules print
`not evaluated (speculation differs between runs (<tag>))`.

### Step 5: record the session and the decision

1. On an idle machine:

   ```sh
   cd /work; B=local-dev/bench-run-history/bin
   python3 -I $B/r14.py collect r14-lazy 2>&1 | tee /tmp/eco-r14-collect.txt
   python3 -I $B/r14.py rules --run=<run id> --peak-dev=<peak id> 2>&1 | tee /tmp/eco-r14-rules.txt
   ```

   Expected duration: 25-40 minutes, dominated by the eight P_long runs. One compiler-sized
   process at a time; the peak RSS of a P_long run is about the self-build's (7.2 GB) plus the
   kept module and lowering memory (05's measurement, contract 3.7).
2. Add a section `## Decision record` to this file, above "Tests":
   - **Inputs:** run ids (this session, 01's peak session), tree hash, `eco-run` sha256, linker,
     assertion mode, `nproc`, `MemTotal`, the speculation policy and thread count.
   - **Tables:** per configuration, the plain P_long exit, `main` time, pause count, total and
     maximum (split by `spec` value), units lowered (and speculated, from the skipped `spec`
     rows), share of unit time in the top 10 / 100 / 1,000 units, RSS; Model A's outputs for both
     modes, with the held-back variant of Design 3.
   - **The two verdicts**, pasted from `/tmp/eco-r14-rules.txt`.
   - **Consequences:** for each GO, "a later series builds <A-dev | A-opt> from Appendix A,
     starting with its 'verify first' list" (and, if the held-back variant loses the margin, that
     tiering needs compile threads of its own beside speculation); for a NO-GO, "not pursued on
     this engine", with the numbers; for `not evaluated`, what is missing. If (a2) failed, the
     question on dev mode's level for the master.
3. Front matter: `status: done`, `updated: <date>`. In the index's Part 4, row 14 gets the two
   verdicts (the master edits the index).

**Check:** the section exists with its four parts, and `head -4` shows `status: done`.

### Step 6: commit message

Following `GITSTYLE.md` (no attribution trailers):

```
Measure hot re-lowering (tiering) of eco-run's lazy units

Add local-dev/bench-run-history/bin/r14.py, which records instrumented eco-run runs of the
compiler (unit log and perf samples, dev and optimized MLIR, -O0 and -O2, speculation at its
default) and evaluates rules R-14A-dev and R-14A-opt of
plans/eco-run-jit-14-tiering-and-speculation.md by replaying each run under a tiering model.
r14_selftest.py checks the model and the unit-log reader on hand-made cases.

Record the first session and the decision: <verdicts in one sentence each>.
```

## Decision record (2026-12-17)

All numbers below carry `llvm_assertions=OFF` and come from one session on `devbox-i5-12600h`. They
are scratch data under `/tmp/ecorun/14/meas/` (the user's ruling of 2026-12-17: nothing under
`local-dev/`). The way they were taken is in "As built", item "Method".

### Inputs

| input | value |
|---|---|
| session | `20261217-112802-r14-lazy`, `/tmp/ecorun/14/meas/hist/r14/devbox-i5-12600h/` (started 11:28:02, load 0.97; 12 of 12 runs `ok`) |
| peak session (rule a1) | `20261217-111240-r14-peak-dev`, `/tmp/ecorun/14/meas/hist/peak/devbox-i5-12600h/` (engines `eco-run-dev-O0`, `eco-run-dev-O2`, set `jit-core`, 26 workloads; started at load 0.63) |
| tree | 01's `tree-hash.sh` gives `b14d67567ec77bf7` for both sessions. The script's own hash, `72daee689580cef4`, sorts paths in byte order and so differs from 01's value; both describe the same tree |
| `eco-run` | sha256 `fe2c9c871624d8a2…`, `eco-run 0.3.0-dev`, LLVM 24.0.0git, assertions OFF, JIT linker **JITLink** (inline TLS, plan 12) |
| compiler MLIR | optimized: `eco-compiler-boot.mlir` (bootstrap of 2026-12-17 10:20, sha256 `6df292a9…`); dev: made at the start of the session (`5688a6dc…`) |
| machine | i5-12600H, `nproc` 12, MemTotal 30,807,176 kB |
| speculation | `plan`, `spec_threads=3` in every unit log (`EcoSpeculation.h:26`, `kDefaultSpeculatePolicy = SpeculatePolicy::Plan`); default compile threads (8) |
| cache | every run `--no-cache` |

### Tables

Exit is the `eco-run` process's wall time (`/usr/bin/time`). Main is the unit log's `main` row.
Pauses are the `call:` rows' `released_s - request_s`. RSS is the plain run's maximum.

| run | exit s | main s | pauses: n / s / max | by `spec`: none / held / joined | units called | spec rows (held) | RSS GiB |
|---|---|---|---|---|---|---|---|
| dev `-O0` P_short | 34.10 | 15.33 | | | | | 2.99 |
| dev `-O2` P_short | 84.79 | 15.35 | | | | | 3.04 |
| opt `-O0` P_short | 33.62 | 17.13 | | | | | 3.37 |
| opt `-O2` P_short | 78.09 | 17.26 | | | | | 3.06 |
| dev `-O0` P_long | 180.98 | 15.61 | 23,327 / 18.04 / 0.204 | 15.96 / 2.01 / 0.07 s | 23,327 | 66,864 | 9.91 |
| dev `-O2` P_long | 167.90 | 15.46 | 16,501 / 57.81 / 1.144 | 56.30 / 1.20 / 0.31 s | 16,501 | 67,499 | 9.88 |
| opt `-O0` P_long | 153.30 | 17.52 | 17,860 / 17.28 / 0.218 | 15.69 / 1.52 / 0.07 s | 17,860 | 65,465 | 10.14 |
| opt `-O2` P_long | 147.76 | 17.72 | 14,352 / 58.13 / 1.192 | 56.49 / 1.28 / 0.36 s | 14,352 | 61,284 (+3 cancelled) | 9.95 |

| perf run | exit s (x plain) | mutator samples | unit / host / engine share | unit time in the top 10 / 100 / 1,000 units |
|---|---|---|---|---|
| dev `-O0` | 179.86 (0.994) | 144,842 | 0.660 / 0.334 / 0.006 | 0.213 / 0.530 / 0.901 |
| dev `-O2` | 171.20 (1.020) | 93,660 | 0.474 / 0.517 / 0.009 | 0.189 / 0.510 / 0.900 |
| opt `-O0` | 153.33 (1.000) | 117,207 | 0.722 / 0.276 / 0.002 | 0.217 / 0.585 / 0.919 |
| opt `-O2` | 150.08 (1.016) | 70,771 | 0.539 / 0.458 / 0.003 | 0.185 / 0.549 / 0.911 |

No perf run lost events. Every P_long run wrote the same MLIR: byte-identical to
`eco-compiler-boot.mlir`, because the compiler made itself (the fixed point). The plan hashes agree
within each mode, and the speculation headers agree across all twelve logs.

**What the tables show.** Up front costs 15-18 s before `main` at either level, so the parse,
the pipeline and the data unit dominate a short run at `-O0`. At `-O2` the shipped lazy engine
spends 57-58 s of a self-build in on-demand pauses (`spec` `none`: about 9,400 units at about 6 ms
each, longest 1.1-1.2 s). At `-O0` those pauses are 16 s. That cost eats most of `-O2`'s faster
code: a long `-O2` run is only 7 % (dev) and 4 % (opt) faster than `-O0`. A short `-O2` run is
2.3-2.5 x slower than `-O0`. Speculation (`plan`, 3 threads) already lowers about 65,000 units
ahead in every run. Even so, at `-O2` most first calls come before speculation reaches their
units: the last `-O2` speculative lowering ends about 132-135 s after `main`. The hot code is
concentrated: about 1,000 units hold 90 % of the mutator's unit time.

### Model A

The rule's parameters are theta 10 ms, k = 2 and Lmax 0.25 s. Predicted exit is `main` + t_pred.

| mode | samples / pauses (s) / residual (s) | units with `-O2` costs | called at `-O0` only | eligible share of unit time | switched | bg CPU s | late share | predicted exit s | perf P_long `-O0` / `-O2` s | Mpred GiB |
|---|---|---|---|---|---|---|---|---|---|---|
| dev | 144,842 / 17.90 / 1.27 | 16,501 | 6,826 | 0.896 | 880 | 20.17 | 0.716 | **143.60** | 179.86 / 171.20 | 9.92 |
| opt | 117,207 / 17.31 / 1.17 | 14,352 | 3,508 | 0.959 | 828 | 19.50 | 0.770 | **116.77** | 153.33 / 150.08 | 10.14 |

"Called at `-O0` only" counts units whose functions are first called through a stub at `-O0` and
not at `-O2`. At `-O2`, EcoSplit's import copies inline small leaves into their callers. Such
units have no measured `-O2` cost, so the model never re-lowers them, which errs towards NO-GO.

**Held-back variants** (Design 3, information only). These start no tier job before speculation
is idle. Taking the `-O2` log's last speculative lowering, as step 3.2 says (dev 135.0 s, opt 132.0 s
after `main`), gives a predicted exit of 172.90 s for dev (switched 880) and 152.96 s for opt
(switched 270). Both margins vanish: dev fails (a3)'s 152.9 s bar, and opt exceeds `-O2`'s 150.08 s.
Taking the `-O0` log's, which is the tiered run's own speculation (dev 34.5 s, opt 35.0 s after
`main`), gives 146.84 s for dev and 122.25 s for opt. Both GOs hold there.

**Sweep** (`models.csv`, 27 parameter sets per mode: theta in {1, 10, 100} ms, k in {1, 2, 4},
Lmax in {0.1, 0.25, 1.0} s). Predicted exit ranges over 137.5-157.9 s (dev) and 111.0-130.0 s
(opt). Each end of the range:

- theta 1 ms with k = 4 switches about 3,950 (dev) and 3,630 (opt) units for 56-65 s of background
  CPU.
- theta 100 ms switches about 160 units for 3-4 s of CPU and still predicts 157 s (dev) and
  129 s (opt).

k = 1 and k = 2 differ by less than 0.2 s at theta 10 ms. Lmax hardly matters.

### Verdicts

Pasted from `/tmp/ecorun/14/meas/rules.txt`:

```
R-14A-dev hot re-lowering in dev mode: (a1) geomean 2.07 >= 1.5 (26 workloads); (a2) +50.69 s >= 2.0 s; (a3) 143.6 s <= 0.85 x 179.9 s (152.9 s), saving 36.3 s >= 5.0 s; (a4) 9.9 GiB <= 12 GiB
  => GO
R-14A-opt hot re-lowering from -O0 in --optimize: (o1) 33.62 s <= 0.7 x 78.09 s (54.66 s), gain 44.47 s >= 1.0 s; (o2) 116.8 s <= 150.1 s; (o3) 10.1 GiB <= 12 GiB
  => GO
```

Both GOs are **provisional** (Design 1): the model is optimistic.

### Consequences and the design conclusion

- **A later series builds tiering, both A-dev and A-opt, from Appendix A**, starting with its
  "verify first" list (A.13). The prototype must beat (a3) and (o2) with real hot detection, real
  thread competition and live tier-0 frames. On the compiler's self-build the model predicts
  about 20 % (dev, 179.9 s to 143.6 s) and 24 % (opt, 153.3 s to 116.8 s). It does that by
  re-lowering about 850 units at `-O2` for about 20 s of background CPU.
- **A-opt is the stronger case.** In the shipped engine, `--optimize` (lazy `-O2`) pays 58 s of
  on-demand `-O2` pauses on a self-build. A short run then takes 78 s instead of 34 s at `-O0`.
  Starting at `-O0` and moving only the hot units to `-O2` wins on short runs (o1: 2.3 x) and on
  long ones (o2: 117 s against 150 s). This also answers a question this plan did not pose: the
  `-O2` first-call level is what makes `eco run --optimize` slow on compiler-sized programs. The
  pauses, not the code, are the cost.
- **Tier jobs must not queue behind speculation.** With tier jobs held back until speculation is
  idle, the `-O2` variant loses both margins. The tiered run's own (`-O0`) speculation finishes
  early, but the design must say so. Appendix A.7 ("tier jobs go after speculative jobs") is
  therefore reversed: once a unit is hot, its tier job goes before further speculative jobs. Or
  tiering gets its k threads beside speculation's S. The prototype measures both. Appendix A.7 is
  amended below.
- **Memory:** Mpred is 9.9 and 10.1 GiB against the 12 GiB bar (open decision 20). The plain
  P_long runs already peak at 9.9-10.1 GiB. The margin is about 2 GiB.
- **Not a question for the master from (a2):** (a2) holds (+50.7 s), so `-O2` everywhere is not
  affordable in dev mode.

## As built (2026-12-17)

No product code changed: nothing under `runtime/`, `compiler/`, the kernel folders or
`design_docs/`. Therefore no legs were run, and the AOT objects are untouched by construction.

### Deviations from the text above

1. **Where the scripts and records live.** The user removed `local-dev/bench-run-history` and
   ruled that measurements are scratch under `/tmp/ecorun/` and never under `local-dev/`. Hence:
   - `bin/r14.py` is `benchmarks/eco-run-r14.py`, and `bin/r14_selftest.py` is
     `benchmarks/eco-run-r14-selftest.py`, which loads the script with `importlib` because of the
     hyphenated name;
   - the history folder is a required `--hist=DIR`, here `/tmp/ecorun/14/meas/hist`, with the
     machine name read from `<hist>/machine-name`;
   - 01's session lock is `<hist>/.session.lock`, taken with `fcntl.flock`;
   - 01's `tree-hash.sh` is reimplemented in the script (`tree_hash()`, same directories and
     prunes, paths sorted in byte order, so its value differs from 01's);
   - the "README line" of "Invariants and documentation" has no README to go into.
2. **01's peak session was taken again**, the one session rule (a1) needs: engines
   `eco-run-dev-O0,eco-run-dev-O2` only. 01's history was gone, so 01's `peak.sh`,
   `eco-run-wrap.sh`, `peak-to-csv.py`, `jit-core.txt`, `tree-hash.sh` and `llvm-assertions.sh`
   (from 01's Appendix B, `/tmp/ecorun/01/ext/`) were copied to `/tmp/ecorun/14/meas/bin/` and
   changed in two ways: the scratch folder `/tmp/ecorun/14/meas/tmp`, and the closing `compare.py`
   calls dropped (`compare.py` is not needed; `peak_geomean` reads the CSV). 01's two later fixes,
   stripping the GC statistics from the hashed stdout and a front-end warm-up, are in
   `startup.py`, which this plan does not use.
3. **P_long passes `--local-package eco/system=/work/system-kernel`.** Under `eco-run` the guest's
   `System.applicationPath` is the `eco-run` binary (M6), so the compiler's look-up of the bundled
   eco/system beside its executable fails (`BUNDLED PACKAGE NOT FOUND`). That first session,
   `20261217-111834-r14-lazy`, was stopped at its first P_long run and withdrawn to
   `/tmp/ecorun/14/meas/withdrawn/`; the recorded session ran all twelve runs afresh. The fix was
   checked once before the session: an `-O2` self-build under `eco-run` wrote MLIR byte-identical
   to `eco-compiler-boot.mlir`.
4. **The environment refusal uses 01's pattern** (`ECO_(MONO|OPT|SPLIT|...|RUN_|RUNNER|JIT_)`)
   rather than every `ECO_` name: the container sets `ECO_JDK_HOME` and `ECO_LLVM_COMMIT`. Every
   run starts from `env -i` with `HOME`, `PATH`, `LANG` and `ECO_RUN_UNIT_LOG`, as Design 2 says.
5. **`registry.dat` is touched before every run** (as `benchmarks/fe-loop-run.sh` does): the front
   end otherwise asks the package server for news once the file is 30 minutes old
   (`Registry.elm`, `update`), which put a network round trip into the first trial run.
6. **Exit time.** `exit_s` is `/usr/bin/time -v`'s elapsed time of the `eco-run` process, for plain
   and perf runs alike. That excludes `sudo`, `perf`'s start-up and its data-file teardown. The
   script's own wall (`wall_s`) is kept beside it. Mutator samples are kept from `main` on, with
   no upper bound: the process lifetime bounds them already.
7. **Version check.** Only `plan.csv` and `events.csv` have a `# eco-run unit ... v1` first line.
   `functions.csv` and `code.csv` start with their header, so they are read without one.
8. **Model code:** `TierParams` gains `hold` (no tier job starts earlier), and
   `simulate_tiering` also returns `switched_units` (Mpred needs their `-O2` `object_bytes`).
   Design 3's held-back variant is printed twice: with the `-O2` log's last `spec` lowering (step
   3.2's text) and with the `-O0` log's, the tiered run's own speculation.
9. **`perf script` is streamed** into the reduction, not written to a text file first. Each
   `perf.data` is deleted after its reduction.
10. **The JIT linker** is read from one untimed `eco-run --verbose` run of the first P_short's
    Hello MLIR (`eco-run: JIT linker: jitlink`).
11. **Self-test cases added:** the code table (stub, body and host addresses), a refused `v2` first
    line, and the two verdict functions on hand-made inputs (V1, V2).
12. **Load.** Both sessions started below 1.0 (0.63 and 0.97). The per-run loads in `runs.csv`
    (1.3-4.5) are the session's own previous run: 8 compile threads, 3 of them speculative.
    Nothing else ran, so no run was discarded (01's As built item 9 records the same effect).
13. **Machine.** 29.4 GiB, not Current state 9's 16 GB. The 12 GiB bar is kept as open decision 20
    recommends.

### Method (to repeat)

```sh
cd /work; M=/tmp/ecorun/14/meas      # scratch; <hist>/machine-name holds devbox-i5-12600h
python3 -I benchmarks/eco-run-r14-selftest.py                             # ALL OK
ECO_RUN=build/runtime/src/codegen/eco-run $M/bin/peak.sh --hist=$M/hist \
    --engines=eco-run-dev-O0,eco-run-dev-O2 r14-peak-dev                  # rule (a1), ~4 min
python3 -I benchmarks/eco-run-r14.py collect --hist=$M/hist --tmp-root=$M/tmp r14-lazy   # ~30 min
python3 -I benchmarks/eco-run-r14.py rules --hist=$M/hist --run=<run id> --peak-dev=<peak id>
```

- **Peak (a1):** `examples/benchmarks/run.mjs --skip-elm --skip-js --warmup 1 --runs 5` on the 26
  `jit-core` workloads at the native sizes. Each workload is one `eco-run` process on dev mode's
  Bench MLIR (Stage 1 front end without `--optimize`) at `-O0` or `-O2`, uncached and lazy. The
  timed quantity is run.mjs's median of 5 runs after one warm-up run.
- **Collect:** 12 runs, each once, in this order: the four P_short runs (dev and opt, `-O0` then
  `-O2`), then for each (mode, level) the plain P_long run and its perf twin. Each run is
  `env -i HOME PATH LANG ECO_RUN_UNIT_LOG=<run dir>/<tag> /usr/bin/time -v eco-run --no-cache -O<l>
  --program-name=eco <mlir> -- <probe>`, and the perf twin wraps the same command in
  `sudo -n perf record -q -e cpu-clock -F 997 -k CLOCK_MONOTONIC -- setpriv --reuid --regid
  --init-groups --`. The probes:
  - P_short: in a fresh copy of `examples/system`, `make src/Hello.elm --optimize --local-package
    eco/system=… --local-package eco/experimental=… --output=<tmp>`;
  - P_long: in `build/compiler/build-kernel`, `make --optimize --kernel-package eco/compiler
    --local-package eco/kernel=… --local-package eco/system=… --builddir=r14-<tag> --output=<tmp>
    /work/compiler/src/Terminal/Main.elm`, with its build directory removed before and after.

  The checks are status 0 and a non-empty output, and every P_long output carries the same sha256.
- **Attribution:** the perf samples of the mutator thread (the `main` row's `requester_tid`) at or
  after `main` are attributed through `code.csv`: to a unit for a body, to the engine for the stub
  object, to the host for anything else. Body sizes sum exactly to the unit objects' code sizes,
  checked on a trial log.
- **Rules:** Design 6 and Design 7 as written. The model uses the `-O0` perf run's samples and
  pauses, the `-O2` perf run's samples, and the `-O2` perf log's `call:` costs.

Raw data: the session folder (`runs.csv`, `session.json`, `models.csv`, per run
`.out/.err/.time`, gzipped unit logs, `*.samples.csv.gz`, `*.perfstats.txt`), the peak CSV, and
`/tmp/ecorun/14/meas/{peak-session.txt,collect.txt,rules.txt}`.

### Step and acceptance status

| item | result |
|---|---|
| step 0 | the unit log and `kDefaultSpeculatePolicy` are present; `eco-run`, `eco` and `eco-compiler-boot.mlir` exist; `sudo -n perf` (6.1), `setpriv` and `/usr/bin/time` work. Plans 01 and 05-08 say `partial`, not `done`: their open items are bootstrap, full-gate and Mac items, none of which this measurement reads |
| self-test | `ALL OK`; with A2's expected `t_pred` changed to 9.0 it prints `FAIL A2: t_pred = 9.999999999999897, expected 9.0` and exits 1 |
| `collect` refusals | `ECO_RUN_UNIT_LOG=x` gives `unset these first ... ECO_RUN_UNIT_LOG`, exit 1; with no bootstrap (the build-kernel path patched to a missing folder in a copy) it prints `no bootstrap`, exit 1 |
| `rules` negative paths (on a copy of the session) | `dev-O0-long-perf` set to `ok=false`: R-14A-dev `not evaluated (run dev-O0-long-perf missing or failed)`, R-14A-opt still GO, exit 1. `--peak-dev=nope`: R-14A-dev `not evaluated (no peak session)`. One `events.csv` header edited to `speculate=off`: both rules `not evaluated (speculation differs between runs (dev-O2-short))` |
| session | 12 of 12 runs `ok`; both verdicts printed |
| no product code changed | yes |

### Appendix A.7 amended by the measurement

Read A.7's sentence "tier jobs go after speculative jobs" with the decision record's held-back
result: a hot unit's tier job goes before speculative jobs not yet started, or tiering has threads
of its own. The prototype (A.13 item 2) measures which.

## Tests

| test | asserts | run |
|---|---|---|
| `local-dev/bench-run-history/bin/r14_selftest.py` | the five cases of step 3 (three of the model, two of the unit-log reader) | `python3 -I local-dev/bench-run-history/bin/r14_selftest.py` |
| `collect` refusals (step 1 check) | no bootstrap; an `ECO_` variable set | by hand, once |
| `rules` negative paths (step 4 check) | a failed run, a missing peak session and differing speculation headers give `not evaluated` with the reason | by hand, on a copy of the session |

The scripts are not part of any CMake target (local-dev history scripts never are). No product
code changes, so no existing suite is affected; nothing needs to stay green beyond what 01-14
already require.

## Acceptance criteria

- [ ] `r14.py` and `r14_selftest.py` exist; the self-test prints `ALL OK`.
- [ ] One session is recorded under `local-dev/bench-run-history/r14/<machine>/` with twelve runs
      whose probe checks passed, all with speculation at its default, or the decision record says
      which failed and why.
- [ ] `r14.py rules` printed a verdict line for each of R-14A-dev and R-14A-opt.
- [ ] The decision record holds the inputs, tables, verdicts and consequences.
- [ ] No file under `runtime/`, `compiler/`, the kernel folders or `design_docs/` was changed by
      this plan.
- [ ] Front matter `status: done`.

## Invariants and documentation

- No row is added or changed: the plan adds no product code.
- Rows a later series must respect (Appendix A.13): CGEN_072 GcLeafPropagation, CGEN_074
  CapacityCheckHoisting, CGEN_083 EcoSplit (whose "-O>0" text is stale; fixing it belongs to the
  plan that next edits EcoSplit, not to 14), HEAP_035 CafSlotRooting, HEAP_036 PermanentSpace,
  and the rows this series adds: CGEN_103 ObjectFlavour, CGEN_106 JitLazyUnits, HEAP_100
  StackMapSections (04), HEAP_101 (08's walk), HEAP_102 JitLazyResolve, and 06's
  `JitSpeculativeLowering` (a speculated unit is linked only on its first call; a speculative
  failure is reported only on that call), which tier jobs would share threads with.
- A row a later series would add, by name (ids from that series' master, M1): "JIT unit
  re-lowering" (same unit, same module, bodies never local during optimisation, data only
  declared, redirect after M33f's publication order).
- `local-dev/bench-run-history/README.md` (01's) gains one line for `r14/` and the two scripts.

## Risks and fallbacks

| risk | how it shows | what to do |
|---|---|---|
| 05 does not provide the unit log | step 0 item 1 | 05 Design 18 promises it; if it is missing, the master decides (a step adding it to 05's engine would make 14 change product code) |
| a later plan extends the unit log | new columns, header keys, `trigger` values or files | the reader follows 05 Design 18's extension rules (step 2, self-test R1) and needs no change |
| speculation perturbs the samples or hides the pauses | the perturbation check; pauses split by `spec` value | the same speculation runs in every run of a session (Design 7); its effects are listed in Design 3; the held-back variant shows the thread competition |
| perf on the JIT perturbs the run | Design 7's 1.10 check | record again with `-F 499`; if still perturbed, `not evaluated` for A |
| the mutator spends much time in kernels and the runtime | small unit share in step 2's class print | nothing to do: tiering cannot speed host code; the model accounts for it |
| a P_long run exceeds memory with the kept module | `/usr/bin/time` shows RSS near `MemTotal`, or the run is killed | record when the machine is idle; the 12 GiB bar is not lowered |
| unit lowering costs are dominated by per-unit fixed costs | L(u) of tiny units near a constant | the model uses measured L(u), so its verdicts stay valid; the record notes it for 05 |
| plans differ between levels | Design 7's plan-hash check | a defect of 05 (M33h, CGEN_106): report it; Model A cannot join the runs |
| the dev MLIR changes between sessions | different `plan_hash` across sessions | never compare sessions of different tree hashes |

## Contract changes

1. **05's unit log (done in 05).** The draft asked 05 for `ECO_RUN_UNIT_LOG` with four files;
   05 Design 18 provides them with this plan's columns (plus appended `ops` and `cache`), a fifth
   file `objects.csv` that 14 does not read, and three extension rules every reader accepts
   (appended columns, appended `key=value` pairs, new `trigger` values). 06 extends it (`spec`,
   `exit` triggers, `spec` column, `speculate=`/`spec_threads=`). Step 2's reader follows those
   rules. Nothing remains to place.
2. **The plan's independence of level (done in 05).** CGEN_106 now says the plan and unit ids do
   not depend on the level, `--eager`, the thread count, the cache or lowering on or ahead of
   demand.
3. **Bodies non-local while LLVM optimises, no stored body address but the slot (done in 05).**
   CGEN_106 says both; Appendix A rests on them.
4. **01 (done in 01).** R-14a is withdrawn (M35l; 06's SP rules replace what it asked); R-14b
   stays as information for 14; 01 keeps the peak session with `eco-run-dev-O0` and
   `eco-run-dev-O2`, its lock, `tree-hash.sh` and machine-name rule, which `r14.py` reuses.
5. **M23:** "14's tier switches" (`ECO_JIT_TIER*`) are withdrawn; 14 adds no variable. "14's
   tracing" is `ECO_RUN_UNIT_LOG`, owned by 05.
6. **Index open decision 14 (consent for `--fault-around-4k`) is closed:** no measurement needs it.
7. **Index Part 4, row 14:** file `eco-run-jit-14-tiering-and-speculation.md` (name kept), title
   "hot re-lowering, tiering (measurement and design)"; kind "measurement and design"; depends on
   01, 07, 05, 08, 06 (and a bootstrap); rules R-14A-dev, R-14A-opt. R-14B and Model B moved to
   06 (M35l).
8. **06's requirements on 14 are met:** R-14B, Appendix B and Model B removed (Design 1, 5; this
   file's former Appendix B is 06's starting point); runs record the policy (`speculate=`,
   `spec_threads=` in `session.json` and the decision record, checked equal across runs in
   Design 7); readers skip `spec` and `exit` rows (step 2); tiering's background re-lowering
   shares the compile threads with speculation under 06's demand-priority rule (Appendix A.7).

## Open questions for the master

1. **The 12 GiB memory bar** is absolute, sized for this machine (Design 6). Recommendation: keep
   it; a relative bar would let a bigger machine hide a memory problem. Assumed: 12 GiB.

(The draft's questions on the unit log's form and on moving speculation into this series are
answered: 05 owns `ECO_RUN_UNIT_LOG` (Design 18), and the user moved speculation into the series
as 06 (M34 U9).)

## Appendix A: hot re-lowering on the same slots (design for a later series)

Not implementation-ready; not part of this series. A later series starts with A.13.

### A.1 Scope

One more lowering of a unit, at a higher level, on a background compile thread, then the
redirect of the unit's functions' slots. No on-stack replacement; no third level; tier-0 code is
never freed (units are never freed, M33f). `eco-run` only. Linux x86-64 first (A.11).

### A.2 Objects and names

- The tier-1 object of unit U is U extracted again from the kept LLVM-dialect module (contract
  3.1) and lowered by the unit worker at the higher level (05's `buildUnitModule`, which clones
  and never changes the source, then `lowerUnitModule` at the higher `optLevel`). The extraction
  is repeatable and leaves the module unchanged (CGEN_106).
- Its bodies are named `__eco_hot.<n>` (reserved name) instead of `__eco_body.<n>`, so they never
  collide with tier 0's in the engine's symbol table; the renaming is the unit flavour's with a
  different prefix. Calls inside the tier-1 unit go to tier-1 bodies; every other reference names
  `n` (the stub), as in tier 0.
- It defines no data: every unit only declares data (M33i). So one copy of program state exists
  by construction, without the archived plan's tier-1 data transform.
- The unit holding `__eco_init_globals` is never re-lowered (it ran once). `eco_main`'s unit may
  be; only calls that enter its functions through stubs then benefit.
- Functions that the higher level deletes (for example `$cap` copies inlined by the `-O2` prepass)
  have no tier-1 body; their slots keep tier 0. The redirect set is the set of functions defined
  in both objects.

### A.3 Hot detection

| option | for | against |
|---|---|---|
| **sampling** (recommended): a per-thread CPU timer on the mutator (`timer_create` on `pthread_getcpuclockid(mutator)`, `SIGEV_THREAD_ID`), a real-time signal whose handler stores the interrupted PC into a lock-free ring; a tier thread maps PCs to units (the code table of item 1) and keeps per-unit CPU | measures time, which is what the models of this plan used; tier-0 objects unchanged, so the cache and the parity gate see the same objects with tiering on or off | a signal on the mutator: every blocking system call of the runtime and kernels must handle `EINTR` (many files do: `IoReactor.cpp`, `WaitService.cpp`, `FdChannel.cpp`; not audited), and the signal number must not collide with one an Elm program can handle (`SignalService.cpp`); macOS needs a different method (`thread_get_state` from a profiler thread) |
| counters in tier-0 units (one 8-byte counter per unit, incremented at each body's entry, read every 10 ms) | no signals; portable | changes tier-0 objects (13's key); counts calls, not time; a different hotness than the models measured |
| counting stubs (`incq counter; jmp *slot`) | counts exactly the calls a redirect can switch | changes the stub object and the stub cost of every call (05) |

`perf_event_open` self-sampling is not available to unprivileged processes here (Current state 9).
The threshold is CPU time per unit (the model's theta).

### A.4 ABI identity between levels

The argument, for a function n in unit U lowered at levels l0 < l1:

1. Both lowerings start from the same unit of the same module. The MLIR pipeline has no level
   (`EcoPipeline.h:72-88`) and ran once; MLIR-to-LLVM translation fixes each function's type and
   calling convention.
2. In the unit worker every member is non-local before RS4GC and the optimiser (CGEN_106; the
   partition worker does it with `externalizeAllLocals`,
   `EcoBackend.cpp:5480-5489`). LLVM's interprocedural passes change a signature or a calling
   convention (dead arguments, argument promotion, return values, `fastcc`) only for functions
   with local linkage, because only then do they see every caller. So both bodies keep the
   translated signature and convention. (The rule is LLVM's; this tree ships no LLVM source to
   cite. The spike, Current state 3, found 0 differences in 3,567 functions.)
3. The GC-free stamps and capacity facts come from the MLIR pipeline (CGEN_072, CGEN_074) and are
   the same for both lowerings; capacity hoisting runs at every level (`EcoBackend.cpp:5341-5360`).
4. Import copies exist only at l1 > 0 (`EcoSplit.cpp:847-848`) and are never emitted.

A run-time check backs the argument: when tier 0 lowers U, the engine records per member a hash
of its final LLVM function type, calling convention, GC strategy and the ABI attributes of the
return value and each parameter (`zeroext`, `signext`, `inreg`, `byval`, `sret`, `nest`,
`swiftself`, `swifterror`, `swiftasync`, `preallocated`, `inalloca`, `byref`); the tier-1
lowering compares before emission, and any difference abandons that unit's tier-up (tier 0 stays,
nothing is printed unless `--verbose`). For cached tier-1 objects the hashes travel in an
excluded section (`!exclude`, flag `E` without `A`: no linker loads it; the archived spike's
`excl/` result).

### A.5 Redirecting a slot while tier-0 frames are live

- **Publication** follows M33f exactly (link, stack map section, unwind data, tooling events,
  instruction cache), then the slot stores, then nothing else: the mutator is not parked.
- **Each store** is `std::atomic_ref<uint64_t>(*slot).store(addr, std::memory_order_release)` on
  the 8-byte, 8-aligned slot; the stub reads it with one 8-byte load (`jmp *slot(%rip)`). Both are
  single-copy atomic on x86-64 and AArch64, so a stub jumps to one body or the other, never to a
  mix.
- **Instruction and data visibility.** Before the stores the tier thread calls
  `membarrier(MEMBARRIER_CMD_PRIVATE_EXPEDITED_SYNC_CORE)` (registered at engine start; available
  here, Current state 9). Every thread then executes a core-serialising instruction and a full
  barrier after all publication writes, so a mutator that reads a new slot value fetches the new
  instructions and sees the registries (04, 08) that describe them.
- **Live tier-0 frames** return into tier-0 code, which stays mapped, registered and described:
  its stack map section, unwind entries and `JitCode` registration are never removed. Their later
  calls through stubs reach tier 1; their calls inside the unit stay in tier 0 until they return.
- **Mixed execution is correct at every instant.** Each body is a correct compilation of the same
  IR; both use the same data (declared, bound to the data unit), the same function addresses (the
  stubs `n`; no body address is ever stored except in its slot, CGEN_106), the same GC protocol
  (statepoints with their own records) and the same leaf stamps. So no group of slots has to
  switch together, and the redirect order does not matter. The archived spike redirected all
  slots of a program at random moments under a two-block nursery with unchanged output.
- **Tail calls.** A tail call jumps to the stub, which jumps to the body with every register and
  the stack unchanged; `musttail` needs matching prototypes, which A.4 gives.
- **Safepoints.** A stub has no call and no record, so a collection never starts inside it;
  collections start only on the mutator, inside bodies of either level.

### A.6 GC and stack maps for two bodies of one function

- Each tier-1 object brings its own `.llvm_stackmaps` section, added with 04's `addSection` before
  the slot stores. Records are found by return address (`StackMap.hpp:174`), and the two bodies
  have disjoint addresses, so a frame of either level finds its own record.
- Tier-1 code lives in the one code slab (M19); 08's frame-record walk covers it as it covers
  tier 0, and 08's frame-pointer check runs on every emitted object, tier-1 ones included.
- CAF slots are rooted at first evaluation with the one slot address both levels use
  (`PermanentSpace.cpp:82-96`); `__eco_init_globals` ran once (A.2).
- **What the series must add:** today's contract publishes only while the mutator is parked
  (M33e, M33f). A redirect publishes while the mutator runs and may be walking its stack in a
  collection. 04's `addSection`, 08's `JitCode` registration and the unwind registration must
  then be safe concurrently with a walk on the mutator. 04 and 08 should keep designs (snapshots
  read with acquire, published with release) that allow it; the alternative, publishing only at a
  mutator safepoint, would add a hand-shake to `runtime/src/allocator/` (TLA+-modelled code,
  `test/tla/README.md`).

### A.7 Threads

Tier-1 lowering runs on the engine's compile threads, the same pool 06's speculative jobs use,
and follows 06's rule for background work: demand work (a first call) goes before any background
job, a background job runs at nice +10 and never holds a lock a demand needs while it lowers, and
the demand thread never runs one. Tier jobs and speculative jobs share the background queue:
never more than k tier jobs at a time (Model A used k = 2), and tier jobs go after speculative
jobs (a held unit saves a whole pause, a tier-up only part of a unit's time; the decision record's
held-back variant of Design 3 measures the cost of that order). Tier threads block asynchronous
signals.
In-process lowering (not the archived plan's child process): the module is already in memory
(contract 3.1), so a child would repeat the 3.9 s up-front work and copy the MLIR, and memory is
bounded by the rules' Mpred.

### A.8 Exit

Background lowering may be running when the guest exits, and static destructors must not run
while a thread is inside LLVM.

- 15 builds the exit path this needs: `eco_set_before_exit_hook`, run on all three exit paths
  (Current state 7) before `std::exit` and before 07's driver returns, calls 06's
  `finishForExit`, which empties the background queue, cancels jobs in flight between passes
  (`EcoBackendJob::cancel`) and waits for them. Tier jobs use the same hook, queue and
  cancellation; nothing new is needed. Units above Lmax are never re-lowered, so the wait is
  bounded by about one Lmax plus one link (Model A used Lmax = 0.25 s; the measurement shows how
  much hot time that excludes), the bound 15's SP-3 rule already measures.
- 06's fallback covers an exit path added later; tiering adds none.
- LLVM statics first constructed by a pass that only the higher level runs would be constructed
  after that hook and destroyed before it runs. A dev-mode run never ran an `-O2` pipeline before
  `main`; so the series either lowers one small unit at `-O2` before `main` (constructing those
  statics early) or the hook must also run before such destructors. To be decided with a test.
- `_exit` is not an option: the runtime's statistics dumps are `atexit` handlers (Current state 7).

### A.9 Failures

A tier-1 lowering or link that fails with an `llvm::Error` abandons that unit's tier-up: tier 0
stays, nothing is printed unless `--verbose`, the status is unchanged. A fatal LLVM error ends the
process with status 125, as any lazy lowering does (M33g); with non-asserting LLVM (M31 U4) this
is the same exposure an `--optimize` lazy run already has.

### A.10 Cache (13)

Tier-1 objects are cached per unit. Their key differs from tier 0's through the lowering options
(`optLevel`) and the body prefix, which the series adds to `ObjectLoweringOptions` or
`UnitRequest`; both are field-counted in 13's key (13 Design 4.2), so the compiler forces the
key change. They are committed after they linked (13's rule, JITC_003). A cached tier-1 entry is
used when the unit becomes hot (no lowering), never before `main`.

### A.11 The `--optimize` variant and platforms

- **A-opt** starts every unit at `-O0`. `-O0` frames are larger: a deep recursion that `-O2`
  survives on the 64 MiB mutator stack can overflow in tier 0. The series runs the deepest
  recursion tests of the E2E corpus at `-O0` before enabling A-opt.
- **Linux x86-64**: everything above is available (stub, `membarrier`, per-thread CPU timers).
- **macOS arm64**: no `membarrier`; the instruction-cache step needs `sys_icache_invalidate` and a
  context synchronisation on the mutator's core, which has no cross-thread call on Darwin
  (UNVERIFIED: a future check is whether a mutator-side `isb` at a safepoint can stand in); the
  slot load must be a single `ldr`; sampling needs `thread_get_state`. Off there until shown.
- **Windows**: the JIT registers no unwind data (M31 U2's known defect); tiering adds code such a
  walk misses. Off there.

### A.12 Tooling (15)

15's perf map, jitdump and crash-report code map are incremental per published object (15's lazy
amendment); tier-1 objects are more published objects whose bodies are named `__eco_hot.<n>`, so
a profile shows both levels. The crash report steps through stubs as for tier 0.

### A.13 What the later series verifies first

1. R-14A-dev (or R-14A-opt) GO on that day's engine (re-run `r14.py`).
2. A prototype: tier-1 objects of real units, linked into one engine under the linker 11 chose,
   redirected while the compiler self-builds, with `ECO_GC_WALK_CHECK=1` and the tiny nursery
   (`test/support/heap-tiny-nursery.json`); measured against (a3) with the real detection, the
   real thread competition and live tier-0 frames.
3. The signal audit of A.3 (every blocking call in `runtime/src` and the kernels handles `EINTR`),
   or the choice of counters.
4. 04 and 08 accept publication while the mutator runs and walks (A.6).
5. The exit hook against a test that exits while a tier-1 job is in flight, 20 times.

Tests the series needs: the parity gate (10) with tiering forced on and with every hot threshold
at zero (every unit re-lowered as soon as it is called); a test that redirects half the units for
the whole run; `ECO_CAF_PERMANENT` on and `=0` under the tiny nursery; hooks only in a test build
(M8).

## Appendix B (moved to 06)

The draft's design for speculative background lowering is the starting point of
`plans/eco-run-jit-06-speculative-lowering.md`, which builds it in this series (M35l).
