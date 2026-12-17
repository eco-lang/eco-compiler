---
status: partial
updated: 2026-12-16
remaining: "compiler rows, predict and TLS self-build (steps 9.4, 9.5): need a bootstrap of the current tree (and, on devbox-i5-12600h, local-dev/bench-history/bin/selfbuild.sh, absent there); the selfbuild.sh edit (step 7) and the README cross-references (step 8) wait for those files"
---

# `eco run` JIT 01: baselines and the measurement harness

Part of the series indexed in `plans/eco-run-jit.md`. The series contract for the lazy engine
(master rulings M33a-k, "the contract" below) and the master rulings M9 (cache switches), M12 (the
lowering report), M13 (the TLS rule), M23 (environment prefixes), M29 (order) and M31 U4 (the LLVM
images rebuilt without assertions) apply and are written into this plan, with M34 (order; sub-plan
06, speculative lowering, built in this series) and M35 (the reconciliation rulings). This plan is
implemented FIRST (M34: 01, 02, 03, 04, 05, 06, 07, 08, 09, 10, 11, 12, 13, 14, 15): everything it
needs from `eco-run` is a requirement on a later plan, and every `eco-run` engine is skipped until
sub-plan 07 has built the binary on sub-plan 05's lazy engine (the `ecoc-lazy` and `ecoc-eager`
engines until 05 has given `ecoc` the option `-jit-arg`).

**Changes in the lazy rewrite (2026-12-15).** The engine is now lazy (contract section 3): the
MLIR pipeline runs up front, and each unit (a function plus the callees certain to run with it) is
lowered on its first call while the program waits. A lazy engine is judged on short runs and on
long runs differently, so this plan now measures time to `main`, to first output and to exit,
lowered units, functions and ops, and lazy pauses, on short probes and on new probes in which the
program does real work (the compiler making Hello and making itself; Bench workloads of about
40 s). The engines are `eco-run` (lazy) and `eco-run-eager` (`--eager`) beside the AOT engines.
The lowering report is printed at exit and gains `eco-run: ` rows for counts and pauses. The
rules are re-based: B-07 (start-up), T-05 (code and lowering against AOT), R-12 (unchanged),
the series' central claim as LZ-S (lazy wins short runs) and LZ-L (lazy loses little on work),
and R-14b (an input to sub-plan 14's tiering study). Section D-8 shows what the existing histories
predict for LZ-L on the compiler: a real risk, which sub-plan 06's speculation answers (M34 U9).

**Changes in the reconciliation round (2026-12-15).** Master ruling M35a: this plan owns every
numeric rule, B-07, T-05, LZ-S, LZ-L, R-12 and the rules SP-1 to SP-4 that sub-plan 06 defines
(06 Design 11); 07's own B-07 proposal and its 1.25 x long-run proposal are withdrawn. Rule R-14a
is replaced by 06's SP rules (M35l): `compare.py rules --sp-*` evaluates SP-1 to SP-3 for any
program in the sessions it is given, from start-up sessions run with `--speculate=<policy>` (06 on
Bench and Hello through `ecoc-lazy`/`ecoc-eager`, 07 on the compiler, M35r); SP-4 reads the unit
logs' `spec` column, which exists only once 06 lands, and 06's step 8 adds it, with the `Probe`
field `out_filter` that makes Bench's `out_sha256` hash only its check columns. 06 has no script
and no probe of its own (M35s). `compare.py pauses` prints the pause profile R-14a
used to print. The lowering report reserves 21 `eco-run: `
rows (M35m: 07's ten, M12's first row among them; this plan's six; 06's five). The engines `ecoc-lazy` and
`ecoc-eager` (05's measurement through `ecoc -emit=jit -jit-arg`, read from 05's unit log) are in
this plan's scripts and stay as developer tools after 07 (M35i). `--jit-threads` takes 0..256
(M35f). Names are 05's final ones (`LazyTotals`, `markMainStarted`, the unit log of 05 Design
18, `kDefaultJitThreadsCap`).

## Goal

When this plan is done:

- A new benchmark history, `local-dev/bench-run-history/`, sits beside the optimized history
  (`local-dev/bench-history/`) and the dev-mode history (`local-dev/bench-dev-history/`), with the
  same conventions: a machine folder, one CSV per session, a `runs.csv` index, raw logs kept.
- It holds three kinds of session:
  - **start-up** (`startup/`): for Hello, the benchmark program and the compiler, in dev and
    optimized mode, through every engine that exists, each **probe** (an argument list) timed
    from process start to `main`, to the first output and to exit, with the lowering phases, the
    lowered share of the program and the lazy pauses where the engine reports them. Short probes
    print and exit; work probes make the program do real work, small (the compiler makes Hello)
    or large (the compiler makes itself; one Bench workload for about 40 s);
  - **peak** (`peak/`): the compute benchmarks run through two or more engines (AOT, AOT without
    the TLS fast paths, `eco-run`, `eco-run --eager`), so that "is JIT code as fast as AOT code"
    has a number;
  - **TLS self-build** (`tls-selfbuild/`): the compiler, lowered without the TLS fast paths,
    compiling itself, as the compiler-sized allocation workload for sub-plan 12.
- `bin/compare.py rules` evaluates the series' numeric rules (section D-7) from recorded sessions
  and prints GO / NO-GO, PASS / FAIL, or `not evaluated` when an input is missing (M12).
  `bin/compare.py predict` prints what the AOT rows predict for the lazy engine (D-8), before any
  lazy engine exists.
- Every recorded row carries the assertion mode of the LLVM it was measured on
  (`llvm_assertions`, `ON` or `OFF`), and `compare.py` never compares rows of different modes
  (D-9, M31 U4). Before any baseline is recorded, the user rebuilds the LLVM images without
  assertions on the host (step 0, M31 U4).
- It owns **the lowering report contract** (M12, section "The lowering report"), which 05 and 06
  record, 07 prints and 11, 13 and 15 keep, and **every numeric rule of the series** (M35a): its
  own, and 06's SP-1 to SP-4, recorded through this harness (D-7).
- The first sessions are recorded: the start-up baseline (short probes and Bench's work probes),
  the TLS probe, and, when a bootstrap of the tree exists, the compiler rows, the TLS self-build
  and the first `compare.py predict`.

**Non-goals.** No product code: nothing under `compiler/`, `runtime/`, the kernels, `test/` or any
`CMakeLists.txt` changes, and no CMake target is added. The only edits outside the new folder are
step 0's one line in each of `docker/llvm-debian.Dockerfile` and `docker/llvm-alpine.Dockerfile`
(M31 U4; the user rebuilds the images on the host), a three-line change to
`local-dev/bench-history/bin/selfbuild.sh` and two cross-reference lines in the two existing
history READMEs (`local-dev/` is git-ignored, `.gitignore:29`). No full gate is needed. The
scripts run on Linux only (they use `/proc`, GNU `/usr/bin/time`, `flock`, and for one engine
`sudo -n perf`); macOS and Windows are not covered, so the lazy engine's macOS and Windows modes
(contract M33c: eager there) have no numbers in this history.

## Depends on / provides

**Depends on:** nothing. The harness detects later sub-plans' binaries and uses them when present.

**Provides:**

| interface | where | used by |
|---|---|---|
| start-up session | `local-dev/bench-run-history/bin/startup.py [options] <label>` | 07, 09, 05 (step 13), 13, 06, 14 |
| peak session | `local-dev/bench-run-history/bin/peak.sh [--set S] [--engines E,..] [--cache] <label>`; its CSV `peak/<machine>/<run-id>.csv` with the columns of D-5 (`engine`, `name`, `ok`, `median_ms`, ...) | 07, 12, 14 (rule (a1) reads `engine,name,ok,median_ms`) |
| TLS self-build | `local-dev/bench-run-history/bin/tls-selfbuild.sh <label>` (needs a bootstrap) | 12 |
| rule evaluation | `local-dev/bench-run-history/bin/compare.py rules --startup <id> ...`, with `--lazy-engine`, `--eager-engine` (LZ-S, LZ-L on the `ecoc-*` pair) and `--sp-off`, `--sp-plan`, `--sp-refs` (only while 06's `refs` exists), `--sp-threads` (SP-1 to SP-3 for any program; SP-4 from 06 step 8) | 07, 05, 12, 06 |
| prediction | `compare.py predict --startup <id> [--threads <n>]` (D-8; information only) | master, 05, 06 |
| pause profile | `compare.py pauses <run-id>` (information; the profile rule R-14a printed) | 05, 06, 14 |
| session comparison | `compare.py startup <old> <new>`, `compare.py peak <id> <engine> <base>` | all |
| workload set | `local-dev/bench-run-history/bin/jit-core.txt` (26 workloads, 4 categories) | 07, 12, 14 |
| engines | `aot`, `aot-serial`, `aot-profile`, `aot-notls`, `eco-make`, `ecoc-jit` (history), `ecoc-lazy`, `ecoc-eager` (developer tools, M35i), `eco-run`, `eco-run-eager`, `eco-run-cli`, `eco-run-dev-O0`, `eco-run-dev-O2` (D-3, D-5) | all |
| probes | `hello/run`, `bench/list`, `bench/ep1`, `bench/bt`, `bench/ep`, `compiler/version`, `compiler/help`, `compiler/make-hello`, `compiler/self`; classes `short`, `work-small`, `work-large` (D-2) | 07, 05, 13, 06, 14 |
| the lowering report contract | section "The lowering report" below (M12) | 07, 05, 11, 13, 15, 06 |
| rules | B-07, T-05, R-12, LZ-S, LZ-L; SP-1 to SP-4 (defined by 06 Design 11, evaluated by `compare.py rules`; SP-4 added by 06 step 8); R-14b (information for 14) (D-7) | 07, 05, 12, 06, 14 |
| history conventions | the folder `local-dev/bench-run-history/`; the session lock `<history>/.session.lock` (exclusive `flock`, non-blocking; exit 1 when held); `bin/tree-hash.sh` (16 hex digits); the machine name (`ECO_BENCH_MACHINE` or `<history>/machine-name`); `bin/llvm-assertions.sh`; the load check (1-minute load above 1.0 refused without `--force`) | 14 (`r14.py`), 06 (its sessions are ordinary start-up sessions) |
| `ECO_RUN` | environment variable naming the `eco-run` binary for the harness | 07 onward |
| `SELFBUILD_OUT` | environment variable: `selfbuild.sh` records into another machine folder | this plan |
| `ECO_BENCH_HIST` | environment variable: `compare.py` reads another (scratch) history | this plan |
| extension points | `startup.py`: `PROGRAMS`, `PROBES`, `Probe`, `LONG_SIZES`, `ENGINES`, `ENGINE_CLASSES`, `COLUMNS`, `ECO_RUN_ROWS`, `report`, `unit_log`, `timed`, `timed_reps`, `eco_run_flags`; `compare.py`: `RULE_OPTS`, `rule`, `cmd_rules`, `NotEvaluated`, `need`, `session`, `pairs`, `startup_rows`, `index_row`, and the quiet verdicts `r12b_verdict(o)`, `sp1_verdict(o)` (return a verdict string, raise `NotEvaluated`); `sp4` (a stub that 06 step 8 fills) | 14, 06 (add probes, engines, `Probe` fields such as 06's `out_filter`, or rules additively; the names stay) |

All options of all scripts that take a value accept both `--name value` and `--name=value`.

### The lowering report (master ruling M12; this plan owns the contract)

The harness reads `eco-run`'s phase times, lowered counts and pauses from this report and from
nothing else of `eco-run`'s output. `--verbose` lines are progress messages (07 owns them), not a
contract; the harness never parses them. The `eco-run: ` rows below come from three plans (M35m):
sub-plan 07's ten, M12's first row among them ("The lowering report at exit" of
`plans/eco-run-jit-07-host-binary.md`, which prints all 21); six of this plan; and sub-plan 06's
five (its Design 13, `plans/eco-run-jit-06-speculative-lowering.md`). The spellings are those
plans' exactly (checked against 07's table and 06's Design 13 on 2026-12-15). The
`ecoc-lazy` and `ecoc-eager` engines have no report: they read 05's unit log (D-3, D-4).

1. **When.** `eco-run --report-lowering` (or `ECO_RUN_REPORT_LOWERING=1`; the harness always uses
   the flag) records into one `eco::LoweringStats` for the whole run and prints it once, **at
   process exit**, with the title `eco-run lowering stats`, on stderr; with
   `ECO_LOWERING_STATS_CSV` set, `print` also writes the CSV the harness reads (header
   `section,name,seconds,calls`, `runtime/src/codegen/LoweringStats.h:116-124`). "At exit" means
   both on the return of the guest's `main` and on the guest's own `exit(n)`, only when `main` was
   entered; there is no report for a failure before `main`, for a status 125 after it, or for a
   crash (the harness marks those rows by their status). The print runs only after every compile
   thread has stopped recording (`LoweringStats.h:122-124`).
2. **Encoding.** Every row is a `phase` row. A row that counts something carries the count in
   `calls` and 0 seconds (07's `recordTotal(name, total, count)`). No new CSV section, no new
   `LoweringStats` method beyond 07's `recordTotal`, `processEpoch()` and the titled `print`.
3. **Reserved times** (top level, exact spelling):

   | phase | what it times | recorded | column |
   |---|---|---|---|
   | `MLIR parse + verify` | reading and verifying the MLIR (the name of `eco-boot.cpp:800`) | before `main` | `parse_s` |
   | `MLIR lowering pipeline` | the whole-program MLIR pipeline (as `eco-boot.cpp:821`) | before `main` | `mlir_pipeline_s` |
   | `JIT unit plan` | the unit plan and the program index (contract 3.1); optional, 05 decides whether to time it | before `main` | `plan_s` |
   | `JIT link + load` | all linking, relocation, symbol resolution, eh-frame and stack-map registration of the stub object, the data unit and every unit, whenever linked (07's definition; 05 Design 9 times its link steps 1-4 under it, summed over links, from any thread) | whole run | `link_s` |
   | `Runtime start` | 07: from the end of the up-front engine work to `beforeMain`, minus the lazy pauses before `main` | once | `start_s` |
   | any other top-level name not beginning `eco-run: ` | backend work (05 chooses the names) | whole run | summed into `llvm_backend_s` |

   Top-level times may be sums over compile threads (work, not elapsed time) and may include
   work done in pauses. Rules read only `to_main_s`, `start_s`, the `eco-run: ` rows and the
   harness's own clocks, so they do not depend on how 05 splits its backend phases. Indented names
   are sub-phases and are ignored, except EcoSplit's `  partition ... (sum over workers)` rows,
   which the unit worker also records (05 Design 5, field `stats`) and which go to `part_cpu_s`
   and `emit_cpu_s`; so 05's `  JIT link (RuntimeDyld)` and `  JIT publish` (Design 9) stay inside
   `link_s` and are not counted twice.
4. **The `eco-run: ` rows.** All 21 are required in every `eco-run` report (with 0 where nothing
   happened). "Units" are the function units of the plan (not the stub object or the data unit);
   "ops" are the operations in the bodies of the defined functions of the up-front LLVM-dialect
   module, the measure `ECO_JIT_UNIT_MAX_OPS` caps (05 defines it). "Before `main`" means before
   07's `beforeMain` hook, where 07 snapshots `lazyTotals()` and 05's `markMainStarted()` runs (05
   Design 12, Requirements row 07). The column "from" names the plan that owns the row and the
   field it prints (05's `LazyTotals`, 05 Design 12; 06's additions, 06 Design 13; `m` is 07's
   snapshot at `beforeMain`, `t` the totals at exit).

   | row | seconds | calls | columns | from |
   |---|---|---|---|---|
   | `eco-run: process start to guest main` | from `LoweringStats::processEpoch()` to `beforeMain` | 1 | `to_main_s` | M12; 07 |
   | `eco-run: process start to exit report` | from `processEpoch()` to the print | 1 | `report_exit_s` | 07 |
   | `eco-run: functions` | 0 | functions in the program index | `plan_fns` | 07: `t.functions` |
   | `eco-run: units` | 0 | units in the plan | `plan_units` | 07: `t.units` |
   | `eco-run: ops` | 0 | ops of the program | `plan_ops` | **01**: `t.opsPlanned` |
   | `eco-run: units lowered before main` | lowering-plus-link work of those units (sum over threads) | units lowered at `beforeMain` | `units_main`; seconds into `unit_cpu_s` | 07: `m.unitTime`, `m.unitsLowered` |
   | `eco-run: functions lowered before main` | 0 | their functions | `fns_main` | 07: `m.functionsLowered` |
   | `eco-run: ops lowered before main` | 0 | their ops | `ops_main` | **01**: `t.opsLoweredBeforeMain` |
   | `eco-run: units lowered after main` | the same work after `beforeMain` | units lowered after it | `units_exit` = before + after; seconds into `unit_cpu_s` | 07: growth of `unitTime`, `unitsLowered` |
   | `eco-run: functions lowered after main` | 0 | their functions | `fns_exit` = before + after | 07: growth of `functionsLowered` |
   | `eco-run: ops lowered after main` | 0 | their ops | `ops_exit` = before + after | **01**: `t.opsLoweredAfterMain` |
   | `eco-run: lazy pauses` | total time the mutator waited in `eco_jit_resolve` | number of waits | `pause_s`, `pauses` | 07: `t.pauseTotal`, `t.pauses` |
   | `eco-run: lazy pauses before main` | the part of that before `beforeMain` | its waits | `pause_main_s`, `pauses_main` | **01**: `t.pauseTotalBeforeMain`, `t.pausesBeforeMain` |
   | `eco-run: longest lazy pause` | the longest wait | 1, or 0 without a pause | `pause_max_s` | 07: `t.pauseMax` |
   | `eco-run: compile threads` | 0 | compile threads the run used (`--jit-threads`, resolved) | `jit_threads` | **01**: `LinkedProgram::compileThreads` |
   | `eco-run: lazy` | 0 | 1 if lazy, 0 if eager (`--eager`, `ECO_JIT_EAGER=1`, or the platform rule M33c) | `lazy` | **01**: `LinkedProgram::lazy` |
   | `eco-run: speculation` | 0 | the resolved policy: 0 off, 1 `plan`, 2 `refs` | `speculate` | 06: `policy` |
   | `eco-run: speculative units lowered` | lowering work of speculative jobs (sum over threads) | jobs that produced an object | `spec_cpu_s`, `spec_units` | 06: `specNs`, `specLowered` |
   | `eco-run: speculative units used` | 0 | of those, linked on a first call | `spec_used` | 06: `specUsed` |
   | `eco-run: speculative units unused` | the part of that work for units not used | `specLowered - specUsed` | `spec_unused_s`, `spec_unused` | 06: `specUnusedNs` |
   | `eco-run: speculation exit wait` | time `finishForExit` waited for speculative jobs | 1 if it waited, else 0 | `exit_wait_s` | 06: `exitWaitNs` |

   The used speculative units are also counted in the `units lowered` rows (06 Design 13: 05's
   counts keep their meaning for used units), so `ops_share_exit` is the share of the program a
   run published, speculated or not.

   The harness computes `fns_share_exit = fns_exit / plan_fns` and `ops_share_exit = ops_exit /
   plan_ops`: the **lowered share of the program**.
5. **Timeline.** With `ECO_LOWERING_TIMELINE` set, each wait in the resolver writes a begin and an
   end line through `LoweringStats::timelineMark("lazy pause", begin)` (`LoweringStats.h:60-69`;
   the line is `[timeline] <seconds> <thread id> +lazy pause` or `-lazy pause`, seconds with three
   decimals, `LoweringStats.cpp:39-46`). 05 writes them in `LazyEngine::resolve` on the mutator,
   around the wait (05 Design 8). The harness's `--pause-timeline` reads them (D-4).
6. **The process epoch.** `kProcessEpoch` is file-local today (`LoweringStats.cpp:28-31`, an
   anonymous namespace); 07 adds `eco::LoweringStats::processEpoch()`.
7. `eco-run` prints the guest's output on its own stdout and nothing of its own on stdout.
8. A rule of this plan that lacks an input (for example no bootstrapped compiler) reports
   `not evaluated`, never GO, NO-GO, PASS or FAIL.

**The harness is strict for `eco-run`.** A row of `eco-run` or `eco-run-eager` gets the status
`phase-contract:<problems>` instead of `ok`, and the session exits 1, when the stats CSV is
missing (`no-report`); when any row of item 4 is missing; when a top-level name begins
`eco-run: ` and is not one of item 4 (a misspelt row); or, for `eco-run-eager`, when `lazy` is
not 0, or not every unit was lowered before `main`, or a pause happened, or `speculate` is not 0
(06: eager turns speculation off). An `eco-run` row with `lazy` 0 gets the status `lazy-off` (it
would not measure the lazy engine). The AOT engines' reports are read leniently: their link names
(`Link (clang++ driver)`, `eco-boot.cpp:907`, `:1139`; `Link (system ld)`,
`EcoNativeDriver.cpp:271`) count as `link_s`.

**The unit log (the `ecoc-*` engines).** `ecoc` prints no report, so the engines `ecoc-lazy` and
`ecoc-eager` run with `ECO_RUN_UNIT_LOG=<raw>/<tag>.<rep>` and `startup.py`'s `unit_log` reads
three of the five files of 05 Design 18: `functions.csv` (`index,name,unit,ops`), `plan.csv`
(first-line keys `units=`, `functions=`; rows `unit,ops,members,refs`) and `events.csv` (first-line
keys `epoch_monotonic_ns=`, `mode=`, `threads=`, from 06 `speculate=`; rows
`unit,trigger,requester_tid,request_s,start_s,lowered_s,published_s,released_s,thread,object_bytes,cache`,
from 06 `,spec`). `code.csv` and `objects.csv` are not read (14 reads `code.csv`; `objects.csv`
is 05's own). As Design 18 allows, an appended column, an appended first-line key and an unknown
trigger are ignored. The columns: `to_main_s` from the `main` row (its `released_s`, else its
`request_s`); a pause per `call:` row, `released_s - request_s`; units before `main` are those of
`start` and `eager` rows, units at exit add those of `call:` rows; functions and ops by unit from
`functions.csv`; `unit_cpu_s` sums `published_s - start_s` of those rows; 06's `spec` rows (one
per speculative job, `spec` `held`, `failed`, `fatal` or `cancelled`), the `spec` column of `call:`
rows (`none`, `held`, `joined`, `failed`) and the `exit` row give the speculation columns. Log times count from the
log's epoch (`CLOCK_MONOTONIC`, any value: 05 lets `ecoc` use "now"); the harness takes
`time.monotonic_ns()` (the same clock on Linux) just before each spawn and shifts every log time by
the difference, so `to_main_s` and the pauses before the first output are measured from the spawn,
like `first_output_s`. A missing `events.csv` is `phase-contract:no-unit-log`; a log without a
`main` row is `phase-contract:no main row`; for `ecoc-eager`, `mode=lazy`, a `call:` row or a
policy other than `off` is a contract problem; an `ecoc-lazy` row with `mode=eager` is `lazy-off`.

### Requirements on later sub-plans

This plan lands first (M29), so every requirement below is on a plan that lands after it. Where a
plan's text of the reconciliation round (2026-12-15) already does what is asked, the row says so.

| sub-plan | requirement |
|---|---|
| 05 | **Met by 05's text:** `LazyTotals` carries `opsPlanned`, `opsLoweredBeforeMain`, `opsLoweredAfterMain`, `pausesBeforeMain`, `pauseTotalBeforeMain` (Design 12); `LazyEngine::resolve` writes `timelineMark("lazy pause", true/false)` around the wait, on the mutator (Design 8); links are timed under `JIT link + load` with indented sub-phases, and no 05 phase begins `eco-run: ` (Design 9); `--jit-threads` takes 0..256 (Design 12, M35f), so T-05's lowering arm can give eager the 24 threads `aot` uses; the unit log keeps the format of Design 18. **Still asked:** (1) the `main` row of `events.csv` carries its time in `request_s` and `released_s` (Design 18 names the row, not the column; `unit_log` reads `released_s`, else `request_s`); (2) `ecoc --help` lists `-jit-arg` (llvm::cl does, `ecoc.cpp:500`), which is how the harness detects the `ecoc-*` engines; (3) step 13.1 finds the engines `ecoc-lazy`, `ecoc-eager` and `compare.py rules --lazy-engine/--eager-engine` already in this plan's scripts (B.2, B.8): 05 checks them against its unit log instead of adding them; its `main_s` is the column `to_main_s` (measured from the spawn, D-4), `units_lowered` is `units_exit`, and step 13.5's steady state is `exit_s - to_main_s`; step 13.4's cap sweep runs `startup.py --unit-max-ops=<cap>` (no rule reads such a session) |
| 06 | **Met by this plan:** step 8 item 1 (the five rows of 06 Design 13 required in every report, the columns `speculate`, `spec_units`, `spec_used`, `spec_unused`, `spec_cpu_s`, `spec_unused_s`, `exit_wait_s`, and `speculate` 0 on eager rows) is already in B.2; `compare.py rules --sp-off/--sp-plan/--sp-refs/--sp-threads` evaluates SP-1 to SP-3 exactly as 06 Design 11 defines them, for any program in the sessions (the probe sets `SP_SHORT`, `SP_WORK`, `SP_REPORTED`, `SP_Q` of B.8; the engine pair of `--lazy-engine`/`--eager-engine`), with `sp1_verdict` returning 06's verdict (LZ-L first, then Q), so 06's step 8 item 3 needs only SP-4. **Left to 06's step 8** (M29; they read what only 06 writes): the `Probe` field `out_filter` (default `None`; for every `bench/*` probe except `bench/list`, keep only each table row's workload, size and check columns, so `out_sha256` hashes the filtered stdout: Bench prints its times, `examples/benchmarks/src/Bench.elm:620`); `sp4` (B.8's stub) from the unit logs, with `unit_log` reading the `spec` column of `call:` rows and `plan.csv`'s `ops`; synthetic sessions for SP-4 in `selftest.py`. 15 runs its sessions with this plan's `startup.py` and its probes (M35s) |
| 07 | prints the report as "The lowering report" items 1-6 say: all 21 rows (**met by 07's text**: its table "The lowering report at exit" lists exactly these 21 spellings); accepts `--eager`, `--jit-threads=<n>` (0..256), `-O<n>` (the last `-O` wins), `--speculate=<p>` (06), `--cache-dir=<dir>`, `--no-cache` (M9) and `--report-lowering`; `--version` exits 0 (the harness's untimed warm-up exec); builds at `build/runtime/src/codegen/eco-run`; cites B-07, T-05, LZ-S and LZ-L of D-7 (its own B-07 proposal is withdrawn, M35a) and runs step 10's sessions for 07, which record B-07 (its acceptance), T-05, LZ-S and LZ-L, and SP-1 to SP-4 on the compiler (06's Requirements on 07) through `compare.py rules --sp-off/--sp-plan[/--sp-refs][/--sp-threads]` with `eco-run` and `eco-run-eager` rows in each `--speculate` session (SP-1 (b) is LZ-L) (Contract changes item 9) |
| 09 | `eco run` writes nothing of its own on stdout (M10); `ECO_RUN`; `--builddir=<name>`, `--local-package`, `--`; the JIT cache under the build dir (M9), so wiping the build dir makes a cold start |
| 11 | JITLink's link work stays under `JIT link + load`; its step 0 uses its own tool, not this harness |
| 12 | step 0 runs this plan's sessions 9.3 and 9.5 and reads R-12 (M13); no scripts, bar or folder of its own |
| 13 | cache work recorded under `JIT link + load` or as sub-phases (13 names them); no default cache in `eco-run`; `ECO_LOWERING_STATS_CSV`, `ECO_LOWERING_TIMELINE` and `ECO_RUN_UNIT_LOG` are run-only (outside its key); its switches are `ECO_RUN_*` or `ECO_JIT_*`, which the harness refuses as leaks, so a session chooses the cache only by `--cache-dir` and `--no-cache` |
| 14 | uses the history conventions of Provides (lock, `tree-hash.sh`, machine name), the peak session with `eco-run-dev-O0` and `eco-run-dev-O2` (its rule (a1) reads the peak CSV's `engine,name,ok,median_ms`) and may print R-14b; R-14a is gone (M35l); may extend `startup.py` and `compare.py` additively (the names stay) |
| 15 | keeps the report of "The lowering report" in the shipped `eco-run` (names, encoding, timeline marks) and documents it |

## Current state (verified 2026-12-15)

### How the project measures today

- **Optimized history** `local-dev/bench-history/` (README): one folder per kind (`selfbuild/`,
  `suite/`, `lowering/`), one folder per machine inside, named by `machine-name` (`devbox-xeon6`)
  or `ECO_BENCH_MACHINE`, never by hostname. Run ids are `YYYYMMDD-HHMMSS-<label>`. Each kind has
  a `runs.csv` index and one CSV per run (`suite/`, `lowering/`) or one appended CSV
  (`selfbuild/selfbuild.csv`). Raw logs go to `raw/`. Every script refuses to start when the
  1-minute load is above 1.0 unless `--force`. `tree_hash` is always `unknown`:
  `bench-history/bin/lowering.sh:94` writes the literal.
- **Dev-mode history** `local-dev/bench-dev-history/` (README): the same layout for builds without
  `--optimize`; the two histories are never mixed. Dev mode's native settings are kept as
  `eco-boot-native` flags in `bin/dev-native-flags.sh:15` (`DEV_NATIVE_FLAGS="-O=0"`); dev
  scripts refuse a list of `ECO_` prefixes in the environment
  (`bench-dev-history/bin/lowering.sh:45`).
- **Measure once against a recorded baseline** (user rule, memory
  `feedback-measure-once-vs-baseline`): record the baseline, then measure the changed tree once
  and compare; no alternating A/B reruns. Small wall changes are not chased; about 5 % and more is
  flagged (memory `wall-time-tolerance`).
- **The machine:** 24 cores, one thread per core, one socket (Intel Xeon 6521P, `lscpu`).
- **Lowering history** (`lowering/`): `eco-boot-native` lowering the compiler's MLIR with
  `ECO_LOWERING_STATS_CSV`. Latest optimized run `20261214-163230-native-perf-final` (MLIR
  15,474,012 bytes): wall 22.84 s; `MLIR parse + verify` 0.86 s, `MLIR lowering pipeline` 2.94 s,
  backend 18.54 s, link 0.45 s; peak RSS 3,788,680 kB; the EcoSplit work summed over the workers
  (96 partitions): emit 178.36 s, opt 153.23 s, translate 17.67 s, RS4GC 11.91 s, together
  **361.2 CPU-s**. Latest dev run (`bench-dev-history/lowering`, `20261212-222421-pr55-fe-off`):
  wall 8.69 s; parse 0.72 s, pipeline 2.52 s, backend 4.90 s, link 0.49 s; peak RSS 3,336,844 kB;
  emit 57.98 s, translate 17.42 s, RS4GC 16.48 s, together **91.9 CPU-s**. Repeated runs of nearly
  the same code moved the wall by at most ±1.3 % (`mem-M2` to `mem-M6c`, 46.64-47.88 s).
- **Self-build history**: the compiler (optimized, -O2 code) compiling itself with `--optimize`,
  three cold runs: `20261214-162609-native-perf-final` 56.23-57.16 s, max RSS about 7.2-7.3 GB;
  "a difference under about 1 s of wall is noise" (`selfbuild/README.md`). The dev history's
  self-build is the dev-mode compiler at -O0 compiling itself: `20261212-221653-pr55-fe-off`
  118.60-119.34 s; `20261212-215741-o0-pr44` 135.10-137.38 s against `20261212-134200-dev-baseline`
  61.76-63.47 s, the same compiler lowered at -O2 before PR 44: -O0 code made the self-build 2.2x
  slower. `bin/selfbuild.sh` sets the output folder at line 32 (`OUT=$HIST/selfbuild/$MACHINE`),
  makes the candidate's MLIR with `ECO_MONO_ENGINE=solver ECO_MONO_LSS=1` (`:38`, `:57-60`; both
  are the defaults under `--optimize`, `compiler/src/Builder/Eco/Config.elm:195`, `:202`), lowers
  it with the tree's `eco-boot-native` (`:61`), refuses a stale bootstrap (`:75-78`), and compares
  with the previous session at line 103, which raises `IndexError` when there is none. Without
  `--no-build` it runs `cmake --build build` (`:47-48`).
- **Suite history** (`suite/`): `examples/benchmarks/run.mjs` with `--skip-elm --skip-js
  --warmup 1 --runs 5`, native sizes. "Accept ±8 % per workload as noise"
  (`suite/README.md:56`). Two runs of nearly the same code (`npl-P12`, `native-perf-final`) give a
  geometric mean of 1.0004 over 229 workloads, 5th and 95th percentile ratios 0.942 and 1.070,
  and 15 workloads beyond ±8 %. Between consecutive full sessions of 2026-12-14 (nine pairs, with
  code changes) the all-workload geomean moved by at most 1.3 % and the `jit-core` geomean by at
  most 1.4 %: upper bounds on the session noise. The dev history's suite gives -O0 against -O2
  code (`o0-pr44` against `dev-baseline`): geomean 2.21 over 228 workloads, 2.17 over the 25
  `jit-core` workloads it has (all but `list-prepend-append`).

(The numbers of this section were computed from the history files on 2026-12-15.)

### The suite harness

- `examples/benchmarks/run.mjs` builds `src/Bench.elm` once with `$ECO make src/Bench.elm
  --optimize --output=build/bench` (`run.mjs:140`, `:148`), then runs **each workload in a fresh
  process**; "inside that process the warm-up runs and the timed runs share the heap and the
  JIT, which is what the warm-up is for" (`run.mjs:162-165`; `runEco`, `:199`). So in a peak
  session a lazy engine's pauses fall into the warm-up run, and the timed runs measure the code
  as it runs once lowered. Timings are taken by the program itself (`Time.now`), so start-up is
  outside them. With `--skip-elm --skip-js` every workload runs at its native size
  (`run.mjs:212-213`); `results.json` is written at `:267`. A failed check gives `ok: false` and exit 1.
- `run.mjs` writes `build/` inside its own folder: any session run in `examples/benchmarks/`
  overwrites the suite history's `build/bench`.
- `Bench.elm` parses its arguments in `parseArgs` (`Bench.elm:425-455`): `--list`, `--warmup n`,
  `--runs n`, and workloads as `name` or `name=size`. `binary-trees` defaults to size 1,100
  (`:170`) and `expr-parser` to 160 (`:194`).

### Timing and counting sources in the code

- `eco::LoweringStats` (`runtime/src/codegen/LoweringStats.h`): phases (`record`, `:79`;
  `Scope`, `:89`) and MLIR passes; a name recorded more than once accumulates its time and count
  (`:11`); `print` writes `section,name,seconds,calls` to the file `ECO_LOWERING_STATS_CSV` names
  (`:28-32`, `:116-120`); sections today are `phase` and `pass` only. `ECO_LOWERING_TIMELINE`
  makes every `Scope` and `timelineMark` write a line (`:23-26`, `:60-69`), measured from
  `kProcessEpoch` (`LoweringStats.cpp:31`, file-local). There is no count and no maximum.
- `eco-boot-native` prints its stats unless `--lowering-stats=false` (`eco-boot.cpp:272-275`). Its
  top-level phases: `MLIR parse + verify` (`:800`), `MLIR lowering pipeline` (`:821`), either
  `LLVM backend (EcoSplit: translate + lower per partition)` (`:884`) or `MLIR -> LLVM IR
  translation` (`:923`), `TargetMachine init` (`:941`) and `LLVM backend (RS4GC + opt + object
  emission)` (`:1078`), and `Link (clang++ driver)` (`:907`, `:1139`). `--split-codegen=1` turns
  the split off (`:219-225`).
- **Split and workers.** A module with fewer than 256 defined functions is not split
  (`kMinFnsToSplit`, `EcoBackend.cpp:877-883`); auto makes up to 4 partitions per core, about one
  per 128 functions (`:884-899`); at most one worker per hardware thread runs at once
  (`EcoSplit.cpp:174-178`). With `ECO_MLIR_SPLIT_OWNERS=<file>` EcoSplit writes one line per
  defined function: name, owner partition, **op count**, `leaf` or `gc`, and the partitions
  holding a copy (`EcoSplit.cpp:759-776`). `aot-profile` (D-3) uses it.
- The native `eco` lowers in process with **no** stats: `eco_native_lower_and_link`
  (`EcoNativeDriver.cpp:1486-1499`) leaves `EcoNativeOptions::stats` null; it links with `Link
  (system ld)` (`:269-271`).
- `eco-boot-native` links jemalloc (`CMakeLists.txt:613-619`; the comment: with glibc malloc the
  compiler's lowering peaked at 10.7 GiB); jemalloc cut the compiler's lowering wall by 7.14 % and
  its peak to 5.86 GiB (`benchmarks/lowering-mem-loop.md:249`). `eco-run` links `eco`'s malloc
  (M17): glibc malloc on glibc builds.
- The compiler's `--version` writes to stdout and exits 0; `--help` writes the overview, which
  starts "Hi, thank you for trying out Eco", and exits 0 (`compiler/src/Terminal/Terminal.elm:88-94`,
  `compiler/src/Terminal/Main.elm:86-98`); "Every message goes to stderr, the successful help and
  overview included" (`compiler/src/Terminal/Terminal/Error.elm:14`). So `compiler/help`'s first
  output is read on stderr.
- `sudo -n perf record -q -F 999 --all-user -o <f> -- setpriv --reuid=<uid> --regid=<gid>
  --init-groups -- env -i ... <program>` works in the dev container, and `sudo -n perf script -i
  <f> -F pid,ip,sym` prints `<pid> <ip> <symbol>` per sample (checked 2026-12-15 on a shell loop;
  perf 6.1).

### Which binaries exist without the bootstrap

| binary | from | can do |
|---|---|---|
| `build/runtime/src/codegen/eco-boot-native` | `cmake --build build` | lower MLIR to an executable with stats; what the wrappers and histories use |
| `build/runtime/src/codegen/ecoc` | `cmake --build build` | `-emit=jit`: compile a module with today's `EcoJIT` and call `main` |
| `build/compiler/build-xhr/bin/guida.js` | `cmake --build build` | the Stage 1 front end, run by `node compiler/bin/index.js` |
| `build/compiler/build-kernel/bin/eco` | `cmake --build build --target bootstrap` only | the native `eco make` (and later `eco run`) |
| `build/compiler/build-kernel/bin/eco-compiler-boot.mlir` | bootstrap only | the compiler's optimized MLIR |

On 2026-12-15 the bootstrap outputs are absent (`build/compiler/build-kernel/bin/` is empty) and
`eco-run` does not exist. `build/eco-system-examples/Hello.mlir` (23,467 bytes) and `Bench.mlir`
(1,586,226 bytes) exist (`full` makes Bench's, `compiler/CMakeLists.txt:279-286`).

### `ecoc -emit=jit` is history only

`ecoc -emit=jit` (`ecoc.cpp:388`, `runJIT`) is today's IR-path JIT, which sub-plan 05 replaces
(contract 3.6). It is open world (executable reachability is refused with `-emit=jit`,
`ecoc.cpp:186-193`, `:264-271`) and cannot resolve the eco/system kernels: on 2026-12-15
`ecoc build/eco-system-examples/Hello.mlir -emit=jit` ended with `Symbols not found: [
Eco_Kernel_Stream_stringToUtf8, Eco_Kernel_Stream_write, Eco_Kernel_System_environmentNow,
Eco_Kernel_System_setExitCode, Eco_System_registerManager_System ]` after compiling the module.
It is recorded once, in the baseline session, as the row `ecoc-jit` (status `compile-only`): the
cost of the JIT the series starts from. No rule reads it, and no session after 05 requests it.
Sub-plan 05 makes `ecoc -emit=jit` a host of its lazy engine, closed world, with `-jit-arg=<s>`
for the guest's argv and `ECO_RUNNER_FLAGS` for `-O<n>`, `--eager` and `--jit-threads` (05 Design
16); that `ecoc` is the host of the engines `ecoc-lazy` and `ecoc-eager` (D-3), which 05 measures
with before `eco-run` exists and which stay as developer tools after 07 (M35i).

### Indicative numbers of the first draft (2026-12-14, single runs, not re-measured)

| what | wall | peak RSS |
|---|---|---|
| Bench MLIR, `eco-boot-native -O=0` (EcoSplit, 63 partitions), to an executable | 1.10 s, of which parse 0.086 s, pipeline 0.42 s, backend 0.44 s | 653 MiB |
| same, `--split-codegen=1` (`aot-serial`) | 6.21 s | 389 MiB |
| same, `ecoc -emit=jit` until the symbol failure | 36.81 s | 742 MiB |
| `bench --list` from the AOT executable, to first output | 14 ms | |
| Hello (dev), `eco-boot-native -O=0` / executable to first output | 0.165 s / 9.1 ms | |
| `binary-trees`, AOT / AOT without TLS fast paths, median of 5 | 107 / 120 ms | |
| Bench at -O0: calls to `eco_bump_state` in the executable, fast paths on / off | 0 / 9,947 | |
| compiler `--version` (AOT, `plans/lazy-stackmap-index.md:949-955`) | 11.4 ms | 34,100 kB |

### Earlier evidence on the TLS fast paths

- Inlining the bump-state TLS read alone: self-compile wall "FLAT (-0.03 %)"
  (`plans/inline-bump-state-tls.md:8-9`), on a tree 3-4 months old; the TLS shadow root stack:
  -2.1 % self-compile wall, most of it from other changes
  (`plans/gc-root-registration-cost.md:8-16`). Neither measured allocation-heavy user programs.
- Both switches are read by the backend only: `ECO_INLINE_BUMP_STATE` (`EcoBackend.cpp:1443`) and
  `ECO_TLS_ROOT_STACK` (`:1759`). They gate exactly the paths `allowTls` gates (`allowTls &&
  bumpStateInlineEnabled()` at `:1554`, `:1680`, `:4802`; `!allowTls || !rootStackInlineEnabled()`
  at `:1795`), and only object-file output gets `allowTls` (`job.kind ==
  BackendKind::EmitObjectFile`, `:5374-5375`, `:5386`). The JIT's units are made without the TLS
  fast paths until sub-plan 12 (contract 4, row 12).

## Design

### D-1. One new history folder, keyed by mode

```
local-dev/bench-run-history/
  README.md                 what is measured, the rules, the decision rules' summary
  machine-name              devbox-xeon6
  .session.lock             flock target: one session of this history at a time
  bin/
    startup.py              one start-up session
    peak.sh                 one peak session
    tls-selfbuild.sh        one TLS self-build session (needs a bootstrap)
    compare.py              compare sessions; evaluate the decision rules; predict
    peak-to-csv.py          results.json -> the peak session's CSV
    eco-run-wrap.sh         ECO wrapper: the benchmark program run through eco-run
    aot-notls-wrap.sh       ECO wrapper: AOT with the TLS fast paths off
    tree-hash.sh            the source-tree hash (git does not run in the container)
    llvm-assertions.sh      the LLVM assertion mode, ON or OFF (D-9)
    jit-core.txt            the 26-workload set and its categories
    selftest.py             checks startup.py and compare.py on synthetic data
  startup/
    README.md
    <machine>/machine.json  runs.csv  <run-id>.csv  raw/<run-id>.tar.gz
  peak/
    README.md
    <machine>/machine.json  runs.csv  <run-id>.csv  raw/<run-id>-<engine>.txt.gz
  tls-selfbuild/
    README.md
    <machine>/machine.json  selfbuild.csv  assertions.csv  raw/<run-id>/runs.tar.gz
  r14/<machine>/            sub-plan 14's sessions (bin/r14.py; not this plan's)
```

- **Why a new folder.** `eco run` measures what the other histories do not: the whole path from
  source to first output and exit, lazy against eager, and JIT code against AOT code. Its
  sessions compare engines within one session, which the other histories never do.
- **Dev and optimized in one folder.** A start-up session measures both modes of the same tree on
  purpose: `eco run` defaults to dev mode while benchmarks use optimized mode. "Never mix" is kept
  by making `mode` part of every row's key: `compare.py` only ever compares a row with the row of
  the same program, probe, mode and engine, and every rule names its mode. (Open question 1.)
- **Machine and naming** as in the other histories; `machine.json` copied once from
  `local-dev/bench-history/suite/devbox-xeon6/machine.json` with its `notes` saying so.
- **Tree state.** `bin/tree-hash.sh` hashes every file under `compiler/src`, `compiler/scripts`,
  `runtime/src`, the four kernel folders and the two example `src` folders, in sorted path order.
  Each session also records the SHA-256 (16 hex digits) and size of every binary it ran, which
  pins what ran exactly, and the index records `cores` (`os.cpu_count()`).
- **One session at a time.** `startup.py` (`fcntl.flock`), `peak.sh` and `tls-selfbuild.sh`
  (`flock -n` on fd 9) take an exclusive lock on `<history>/.session.lock` and exit 1 when it is
  held.

### D-2. Programs and probes

| program | source | why |
|---|---|---|
| `hello` | `examples/system/src/Hello.elm` | the smallest real eco/system program: fixed costs only; not split |
| `bench` | `examples/benchmarks/src/Bench.elm` | mid-size: MLIR 1.59 MB, about a tenth of the compiler's; deterministic, no network; the peak workloads' program, so start-up and peak sessions describe one MLIR |
| `compiler` | `compiler/src/Terminal/Main.elm` | the largest program there is, and the one `eco run` of the compiler is about (needs a bootstrap) |

A **probe** is the argument list a program runs with. Its **class** says what it measures:

| probe | class | arguments | first output (`expect`, stream) | done when |
|---|---|---|---|---|
| `hello/run` | short | none | `Hello World!`, stdout | exit 0 and the text seen |
| `bench/list` | short | `--list` | `fib`, stdout | same |
| `compiler/version` | short | `--version` | `.`, stdout | same |
| `compiler/help` | short | `--help` | `Hi,`, stderr | same |
| `bench/ep1` | work-small | `expr-parser --warmup 0 --runs 1` (size 160, about 0.1 s) | `expr-parser`, stdout | same |
| `compiler/make-hello` | work-small | `make --optimize src/Hello.elm --builddir=<bd> --output=<tmp>/cm.mlir --local-package eco/system=...`, in the session's copy of `examples/system` | first stdout byte | exit 0 and the MLIR file written |
| `bench/bt` | work-large | `binary-trees=<LONG_SIZES> --warmup 0 --runs 1` (about 40 s at -O2) | `binary-trees`, stdout | exit 0 and the text seen |
| `bench/ep` | work-large | `expr-parser=<LONG_SIZES> --warmup 0 --runs 1` (about 40 s at -O2) | `expr-parser`, stdout | same |
| `compiler/self` | work-large | `make --optimize --kernel-package eco/compiler --local-package eco/kernel=... --builddir=<bd> --output=<tmp>/self.mlir .../Main.elm`, in `build/compiler/build-kernel` (`selfbuild.sh:57-60`'s command); needs 12 GiB available | first stdout byte | exit 0 and the MLIR file written |

- **Why these classes.** A lazy engine saves the lowering of code a run never calls and pays a
  pause for every unit it does call, one at a time. Short probes call little: lazy should win
  clearly. Work probes call much: `compiler/make-hello` runs most of the compiler's front end on
  a tiny input (much code, little run time: the worst case for lazy), `compiler/self` runs it on
  the largest input (much code, long run), and Bench's long probes run one workload for 40 s
  (little code, long run). Together they bound the claim from both sides.
- **Default probes: `short`.** Work probes run only when named (`--probes work` or a list):
  `compiler/self` takes about 1 minute (optimized) to 2 minutes (dev) per engine.
- **Build dirs and outputs.** `<bd>` is a build-dir name of the run, wiped before and after it;
  the output file is deleted before and after; the compiler's work probes leave nothing in the
  tree (the compiler's project is `build/compiler/build-kernel`, as for its dev front end).
- **Long sizes.** `LONG_SIZES` in `startup.py` holds the two Bench sizes, calibrated once to about
  40 s on the `aot` executable of optimized mode (step 4; sub-plan 14's earlier draft measured
  binary-trees 1,100 at 133 ms and expr-parser 160 at 114 ms on 2026-12-15, which gives about
  330,000 and 56,000; both scale linearly). With a size of 0 the probe refuses to run.
- The other `examples/system` programs were rejected as the mid-size program: the largest
  (`WsChat`, 240 KB of MLIR) is six times smaller than Bench, and they need sockets or a network.

### D-3. Modes and engines

A session makes each program's MLIR **once per mode** and gives that same file to every engine
(the row records its SHA-256).

| mode | front end | `aot` lowering | `aot-serial` | `eco-run`, `eco-run-eager` |
|---|---|---|---|---|
| `dev` | `make` without `--optimize` | `eco-boot-native $DEV_NATIVE_FLAGS` | the same plus `--split-codegen=1` | `-O<n>` from `DEV_NATIVE_FLAGS` (`-O=0` gives `-O0`); its `--split-codegen`/`--parallel-opt` have no `eco-run` counterpart (contract 3.8) and are left out |
| `optimized` | `make --optimize` | `eco-boot-native` defaults (-O2, split auto, cgu) | `--split-codegen=1` | none: `eco-run`'s defaults (-O2) |

Engines (a row per program, probe, mode and engine):

| engine | command | probes | available | default |
|---|---|---|---|---|
| `aot` | `eco-boot-native [flags] <mlir> -o <exe>` with `ECO_LOWERING_STATS_CSV`, then `<exe> <probe>` | all | always | yes |
| `aot-serial` | the same with `--split-codegen=1`: the **serial cost of lowering the whole program**, the reference for D-8's model; the compiler only with 10 GiB available | short | always | yes |
| `aot-profile` | `eco-boot-native` with `ECO_MLIR_SPLIT_OWNERS` (untimed), then each work probe once under `sudo -n perf record -F 999 --all-user`: `program_share` (samples in program functions over all user-space samples: the share of run time in program code, which a re-lowering at a higher level could speed up) and `sampled_ops_share` (ops of the functions sampled at least once over all ops: a lower bound of the share a lazy run must lower); its times are perturbed and read by no rule | work | passwordless sudo; split programs only (status `not-split` for Hello) | no |
| `eco-make` | native `eco make <src> [--optimize] --builddir=make --output=<exe>`, then the short probes; fused, no phases | short | with a bootstrap | yes |
| `ecoc-jit` | `ecoc <mlir> -emit=jit [-opt]`; history of the pre-series JIT (Current state); the compiler only with `--compiler-ecoc` and 10 GiB available | one row per program and mode | always | no (the baseline session asks for it) |
| `eco-run` | `eco-run --report-lowering [flags] <mlir> -- <probe>` with `ECO_LOWERING_STATS_CSV`: the lazy engine | all | sub-plan 07 onward; `ECO_RUN`, `--eco-run`, or `build/runtime/src/codegen/eco-run` | yes, when present |
| `eco-run-eager` | the same plus `--eager`: every unit lowered and linked before `main` (the contract's control mode); the same units, so the same code | all | same | yes, when present |
| `eco-run-cli` | native `eco run <src> [--optimize] --builddir=cli -- <probe>`; fused, no phases; build dir (and its JIT cache) wiped before each run | short, not the compiler | sub-plan 09 onward | no |
| `ecoc-lazy` | `ecoc <mlir> -emit=jit [-opt] -jit-arg=<arg>...` with `ECO_RUNNER_FLAGS=<level>` (`-O0` dev, `-O2` optimized, plus the `--eco-run-flags` tokens `ECO_RUNNER_FLAGS` accepts: `-O<n>`, `--jit-threads=<n>`, from 06 `--speculate=<p>`) and `ECO_RUN_UNIT_LOG`: 05's lazy engine in its own host, columns from the unit log ("The lowering report", last paragraph); a developer tool (M35i) | all | sub-plan 05 onward (`ecoc --help` lists `-jit-arg`) | no |
| `ecoc-eager` | the same with `--eager` in `ECO_RUNNER_FLAGS` | all | same | no |

- Why `aot` lowers with `eco-boot-native` and not with `eco make`: `eco make` reports no phases,
  and the histories already use `eco-boot-native` with the same settings. `eco-make` is kept so
  the real user path has a number when a bootstrap exists.
- **Threads.** `aot` lowers with one worker per hardware thread (24 here). `eco-run` and
  `eco-run-eager` use `eco-run`'s default `--jit-threads`: 0, which is `Elm::gc::availableCpus()`
  (the affinity mask lowered to the cgroup quota; 06 Design 6 replaces 05's
  `hardware_concurrency()`) capped by `eco::jit::kDefaultJitThreadsCap` (8 in 05, Design 12; 06's
  rule SP-2 sets the value; M35f). The product's defaults are what LZ-S and LZ-L judge. T-05's lowering arm needs
  the same thread count on both sides and reads only a session run with
  `--eco-run-flags=--jit-threads=<cores>` (D-7); `--jit-threads` takes 0..256 (07's
  `kMaxJitThreads`, M35f).
- **Speculation** (06). The `eco-run` engines run `eco-run`'s default policy
  (`kDefaultSpeculatePolicy`, `plan` provisionally, M35s; 06 confirms it by SP-1): LZ-S, LZ-L,
  B-07 and T-05 judge the product's default, and every one of them refuses a session whose
  `--eco-run-flags` contain `--speculate=`. Only SP-1, SP-3 and SP-4 read such sessions (D-7). `--eager` turns speculation
  off (06), which the strict check enforces.
- **The unit cap.** `--unit-max-ops=<n>` sets `ECO_JIT_UNIT_MAX_OPS` for the `eco-run` and `ecoc-*`
  engines of one session (05's cap sweep, step 13.4; 0 is one function per unit, M35d). The index
  records it (`unit_max_ops`) and no rule reads such a session: the rules judge the default cap.
- **The front end.** Stage 1 (`node compiler/bin/index.js`, `fe_tool=stage1`) without a
  bootstrap, the native `eco` (`fe_tool=eco`) with one; `--fe` forces either. The example
  projects are copied (`elm.json` and `src/`) into the session's `/tmp/eco-startup.*` folder and
  every command on them runs there, so the tree's `eco-stuff/` is never written. Each timed
  front-end run gets an empty `--builddir` of its own: project modules cold, package caches warm
  (`~/.eco`). The compiler's front end is not timed: its optimized MLIR is the bootstrap's
  `eco-compiler-boot.mlir` (`fe_tool=bootstrap`), its dev MLIR is made untimed by the native `eco`
  (`fe_tool=untimed`). `fe_s` compares only between rows of the same `fe_tool`.
- **The object cache** (sub-plan 13, M9). `eco-run` has no default cache directory, so `eco-run`
  rows are cold unless `--eco-run-flags` passes `--cache-dir=<dir>`; then one untimed run of each
  probe fills the cache first and the row is a warm start (use a fresh directory under `/tmp`).
  Every rule reads cache-off sessions only. `eco-run-cli` wipes its build dir before each run, so
  its row is a cold start.

### D-4. What is measured, and where each number comes from

| metric | column | source |
|---|---|---|
| time to `main` | `to_main_s` | report row `eco-run: process start to guest main` (`eco-run` engines); the unit log's `main` row, from the spawn (`ecoc-*` engines); the AOT executables have neither |
| time to first output | `first_output_s` | the harness's clock: from just before the spawn to the moment the probe's `expect` bytes first appear on its stream (D-2); bytes a driver prints first do not end it |
| time to exit | `exit_s` | the harness's clock: from the spawn to the process's exit |
| process time to the report | `report_exit_s` | report row `eco-run: process start to exit report` (a check on `exit_s`) |
| up-front and backend phases | `parse_s`, `mlir_pipeline_s`, `plan_s`, `llvm_backend_s`, `link_s`, `start_s` | report phases ("The lowering report", item 3) |
| lowered units, functions and ops: program totals, before `main`, at exit; lowered share | `plan_units`, `plan_fns`, `plan_ops`, `units_main`, `fns_main`, `ops_main`, `units_exit`, `fns_exit`, `ops_exit`, `fns_share_exit`, `ops_share_exit` | report rows (item 4) |
| unit lowering work, all units, all threads | `unit_cpu_s` | seconds of the two `units lowered` rows |
| lazy pauses: count, total, maximum, before `main` | `pauses`, `pause_s`, `pause_max_s`, `pauses_main`, `pause_main_s` | report rows (item 4) |
| pause profile; pauses before the first output | `pause_hist` (`a/b/c/d/e`: under 1 ms, 1-10 ms, 10-100 ms, 0.1-1 s, 1 s and over), `pauses_pre_output`, `pause_pre_output_s` | `eco-run` engines only with `--pause-timeline`: the `lazy pause` timeline lines (item 5), and `first_output_s`; `ecoc-*` engines always, from the unit log's `call:` rows |
| engine mode and threads | `lazy`, `jit_threads` | report rows (item 4); the unit log's first line (`mode=`, `threads=`) |
| speculation (06): policy; units lowered ahead, used, unused, and their work; the exit wait | `speculate`, `spec_units`, `spec_used`, `spec_unused`, `spec_cpu_s`, `spec_unused_s`, `exit_wait_s` | report rows (item 4); the unit log's `spec` and `exit` rows |
| the output | `out_sha256` | SHA-256 (16 hex digits) of the probe's stdout followed by the file it must create, if any (compared by SP-1 (a)); from 06's step 8, a probe with an `out_filter` hashes its filtered stdout (Bench: each table row's workload, size and check columns, because Bench prints its times) |
| AOT lowering | `backend_wall_s`, `backend_rss_kb`; `part_cpu_s`, `emit_cpu_s` | `/usr/bin/time` of `eco-boot-native`; its stats sub-phases (`  partition ... (sum over workers)`) |
| peak RSS of the running process | `run_rss_kb` | `/usr/bin/time -f %M` (for `eco-run` this includes the JIT and the MLIR module kept for the run, contract 3.7) |
| share of run time in program code; sampled ops share | `program_share`, `sampled_ops_share`, `samples` | `aot-profile`: `perf script` samples classified by the owners file (D-3) |
| from source | `ttfo_s` = `fe_s + backend_wall_s + first_output_s`; `total_s` the same to exit | computed |

- **Repetitions.** "Measure once" holds per session: each timed command runs once, except that a
  command whose first run takes under 2.0 s is run 5 times and the median kept (`reps`), as the
  suite takes 5 samples. This holds for lowering and probes alike. Each repetition writes its own
  stats CSV, and a row's report columns come from the repetition with the median wall.
- **Conditions.** Warm page cache (each binary is exec'd once untimed, `--version`, before the
  first timed command); load above 1.0 refused without `--force`, `load_1m` recorded per row;
  every file outside the history in a `/tmp/eco-startup.*` folder that is deleted.
- **Environment.** A session refuses to start when any variable matching
  `ECO_(MONO|OPT|SPLIT|PARALLEL|INLINE|REPORT|VALIDATE|TLS|LOWERING|HEAP|GC|NURSERY|TENURE|REACH|ALLOC|GCFREE|CAP|RUN_|RUNNER|JIT_)`
  is set: the session measures the defaults. By M23 that covers every `ECO_RUN_*` run setting and
  every `ECO_JIT_*` object setting, the contract's `ECO_JIT_EAGER` and `ECO_JIT_UNIT_MAX_OPS`
  included (eager is chosen only by the engines `eco-run-eager` and `ecoc-eager`), and 06's
  `ECO_RUN_SPECULATE` (a policy is chosen only by `--eco-run-flags=--speculate=<p>`). `ECO_RUN`
  itself, the path of `eco-run`, is allowed. The variables a command needs
  (`ECO_LOWERING_STATS_CSV`, `ECO_LOWERING_TIMELINE`, `ECO_MLIR_SPLIT_OWNERS`, `ECO_RUN_UNIT_LOG`,
  `ECO_RUNNER_FLAGS`, and with `--unit-max-ops` `ECO_JIT_UNIT_MAX_OPS`) are set per command.
- **`--pause-timeline`** sets `ECO_LOWERING_TIMELINE=1` for the `eco-run` engines; each row's
  pauses go to `raw/<tag>.pauses.csv` (`begin_s,end_s` from `eco-run`'s process epoch, a few
  milliseconds after the spawn) and give `pause_hist`; the pauses that ended before the first
  output give `pauses_pre_output` and `pause_pre_output_s`. The timeline writes perturb the run,
  so the index records `pause_timeline=1` and every rule refuses such a session; `compare.py
  pauses <run-id>` prints the profile of any session (the profile rule R-14a used to print; R-14a
  is withdrawn, M35l). The `ecoc-*` engines need no timeline: their unit log has every pause.

**One session's CSV** (`startup/<machine>/<run-id>.csv`), one row per program, probe, mode and
engine: the key `run_id, program, probe, class, mode, engine`; `llvm_assertions`; `fe_tool, mlir,
mlir_bytes, mlir_sha256, fe_s`; the columns of the table above; `reps, load_1m, status`. Status
values: `ok`, `compile-only` (`ecoc-jit`), `ran`, `skipped-memory`, `not-split`, `rc=<n>`,
`build-rc=<n>`, `unexpected-output`, `no-output-file`, `no-samples`, `lazy-off`,
`phase-contract:<problems>` (for the `ecoc-*` engines also `no-unit-log`).

**The session index** (`startup/<machine>/runs.csv`): `run_id, timestamp, label, machine,
tree_hash, llvm_assertions, cores, binaries, binary_bytes, dev_native_flags, fe_tool,
eco_run_flags, unit_max_ops, programs, probes, modes, engines, pause_timeline, load_1m_start,
load_1m_end, mem_avail_gib, file`.

### D-5. Peak performance: JIT code against AOT code

- **How a workload runs through `eco-run`.** `run.mjs` runs "the program" `build/bench` with the
  workload's arguments, in a fresh process per workload. `bin/eco-run-wrap.sh`, used as `ECO`,
  makes `build/bench.mlir` with the same front end as `bench-eco-wrap.sh` and writes `build/bench`
  as a two-line launcher, `exec "$ECO_RUN" $RUN_WRAP_FLAGS <abs>/bench.mlir -- "$@"` (the
  wrapper's own variables are `RUN_WRAP_*`, not `ECO_RUN_*`, which M23 reserves). `run.mjs` is
  unchanged; its warm-up run absorbs the lazy pauses (Current state), so the timed runs measure
  the lowered code: the units' code quality, the cost of calls through stubs (one indirect jump
  per call into another unit, contract 3.2) and the inlining lost at unit boundaries.
- **Engines:** `aot` (`local-dev/bench-eco-wrap.sh`, the suite history's build), `aot-notls`
  (`bin/aot-notls-wrap.sh`: the same with `ECO_INLINE_BUMP_STATE=0 ECO_TLS_ROOT_STACK=0` for the
  build only), `eco-run` (lazy), `eco-run-eager` (`--eager`; same units, other placement), and
  for R-14b's information `eco-run-dev-O0` and `eco-run-dev-O2` (dev mode's MLIR at both levels,
  compared only with each other).
- **`aot-notls` is the JIT's TLS form.** The JIT's units are made without the TLS fast paths
  until sub-plan 12, which is what the two variables give an AOT build. So `aot-notls / aot`
  measures what 12 can win, before any JIT work, on all 229 workloads, and `eco-run /
  aot-notls` measures everything else (stubs, unit boundaries, the loader's memory layout). It is
  a lower bound of 12's gain: JIT calls to `eco_bump_state` may also go through stubs.
- **The switches are checked.** After each `aot` and `aot-notls` build, `peak.sh` counts
  `call.*<eco_bump_state>` in `objdump -d` of `build/bench`; `aot-notls` with fewer than 1,000 is
  not recorded.
- **Workload set `jit-core`.** Each `eco-run` process runs the MLIR pipeline again (and
  `eco-run-eager` lowers everything), so the full suite through `eco-run` is slow without 13's
  cache. `jit-core` has 26 workloads in four categories:

  | category | workloads | why |
  |---|---|---|
  | `alloc` | binary-trees, list-map, list-fold, list-prepend-append, dict, set-algebra, merkletrees, ctor-tokens, hashed-spine | allocation-dominated: the nursery bump path (HEAP_034) |
  | `closure` | kernel-callbacks, hot-lambda, cb-list-filter-pap, array-map-captured, dc-list-mapn | closure calls through args arrays: the shadow root-stack registration |
  | `numeric` | fib, nbody, mandelbrot, spectral-norm, matmul | arithmetic: optimiser and target quality |
  | `kernel` | string-append, string-search-split-rope, json, base64, word-freq, bytes-dynamic, seqdict-int | calls into the C++ kernels |

  All 26 exist in the suite history's latest session (checked 2026-12-15). The categories are by
  the workloads' design, not measured; they are reported and decide nothing.
- **The cache.** `peak.sh --cache` adds `--cache-dir=<session tmp>/jit-cache-<engine>` to the
  `eco-run` engines' flags (from 13 on; accepted and ignored before, M9).
- **Isolation.** `peak.sh` copies `elm.json`, `run.mjs` and `src/` of `examples/benchmarks` into a
  `/tmp/eco-peak.*` folder and runs there. `--hist DIR` records into another history.
- **Measure once.** Each engine runs once per session. A later session that only needs `eco-run`
  passes `--engines eco-run` and compares with an earlier session's AOT rows (`compare.py peak
  <new> eco-run aot --base-run <old>`, which notes when the tree hashes differ).
- **The peak CSV** (`peak/<machine>/<run-id>.csv`): `engine, name, size, ok, median_ms, mean_ms,
  fastest_ms, times_ms, peak_mib, llvm_assertions`. **The index** (`peak/<machine>/runs.csv`):
  `run_id, timestamp, label, tree_hash, llvm_assertions, machine, engines, set, warmup, runs,
  mlir_sha256, eco_boot_native, eco_run, load_1m, engine_loads, cache, file`.

### D-6. The TLS self-build

Unchanged by the lazy rewrite. `tls-selfbuild.sh` takes the history's session lock, sets
`ECO_INLINE_BUMP_STATE=0 ECO_TLS_ROOT_STACK=0` and `SELFBUILD_OUT=<this
history>/tls-selfbuild/<machine>`, and runs `local-dev/bench-history/bin/selfbuild.sh --no-build`:
the candidate compiler is lowered without the fast paths (`selfbuild.sh:61`), and its three cold
self-builds are recorded here. The variables do nothing else in those runs: the timed runs emit
MLIR, which the backend never sees (`benchmarks/fe-loop-run.sh:10-21`). The baseline is the
self-build history's session of the same tree, taken just before with `selfbuild.sh --no-build`.
Both need a bootstrap of the current tree, which `selfbuild.sh`'s fixed-point check enforces.

### D-7. Decision rules

Each rule names the sessions it reads; `compare.py rules` prints its numbers and one verdict.
This plan owns every numeric rule of the series (M35a): the plans named in the column "for" cite
these rules and do not restate their numbers. SP-1 to SP-4 are defined in sub-plan 06 (Design 11,
"The rules") and only recorded and evaluated here; the rows below restate them as 06 defines them.

- **Geomean** is the geometric mean of per-workload ratios of median times.
- **Same `ok` set.** A comparison of two engines requires that every workload is present on both
  sides with the same `ok` value. If not, the comparison lists the workloads and FAILS, and
  `compare.py` exits 1. A JIT that computes wrong answers can never pass by dropping out of a mean.
- **Missing input.** A rule whose session, row or value is missing prints `not evaluated
  (<reason>)` (M12). It never turns a missing input into GO, NO-GO, PASS or FAIL. A rule whose
  evaluated checks all pass but which lacks the check it exists for (LZ-S and LZ-L without the
  compiler; T-05 with one arm) is `not evaluated`, with the partial results printed.
- **Cold, untraced, default sessions.** Every rule reads start-up sessions run without
  `--cache-dir` (13's warm start is 13's own target), without `--pause-timeline` and without
  `--unit-max-ops`; and with `eco-run`'s default speculation policy (no `--speculate=` in
  `--eco-run-flags`), except SP-1, SP-3 and SP-4, which read exactly the sessions of the policy they
  name, and SP-2, whose sessions may name the default policy.
- **Rows** are compared only with the row of the same program, probe and mode (D-1), and only
  within one LLVM assertion mode (D-9).

| id | for | rule | evaluated on |
|---|---|---|---|
| **B-07** | 07's acceptance (contract row 07: "bound B-07 re-defined with 01"; 07 cites it, its own proposal is withdrawn, M35a) | **PASS** if for every short probe with `ok` `eco-run` and `aot` rows: (1) `eco-run`'s `to_main_s` <= 1.5 x (`aot`'s `parse_s` + `mlir_pipeline_s`) + 0.25 s, **and** (2) `eco-run`'s `first_output_s` <= `aot`'s `backend_wall_s` + `aot`'s `first_output_s` | 07's start-up session (step 10) |
| **T-05** | 05, evaluated in 07's session (M34, 05's contract change 7); 05 records an early warning through `ecoc-eager` (05 Acceptance 6) | **PASS** if (run time) the `jit-core` geomean of `eco-run / aot` <= 1.10 with the same `ok` set, **and** (lowering) for each program and mode, `eco-run-eager`'s `to_main_s - start_s` <= 1.10 x `aot`'s `backend_wall_s`, in a session run with `--eco-run-flags=--jit-threads=<cores>` (the threads `aot` uses). Printed for information: `eco-run / aot-notls`, `eco-run-eager / aot`, `JIT link + load` against `aot`'s link, unit work against partition work, and the memory table of contract 3.7 | a peak session with `aot`, `aot-notls`, `eco-run` (and `eco-run-eager`); a start-up session with `--jit-threads=24` |
| **R-12** | 12 (TLS fast paths), M13 | unchanged: **GO** if the all-workload geomean of `aot-notls / aot` >= 1.03 (same `ok` set), **or** the TLS-off self-build median wall >= 3 % above the same tree's base self-build. Otherwise **NO-GO**. If the suite is under 1.03 and there is no self-build pair, `not evaluated` | one peak session `--set all --engines aot,aot-notls`; with a bootstrap, `selfbuild.sh --no-build` then `tls-selfbuild.sh`, same tree |
| **LZ-S** | the series' claim, short side: 05 must pass it on Bench and Hello (05 Acceptance 5, through `ecoc-lazy`/`ecoc-eager`, M35a); 07 records it with the compiler | **PASS** if for every short probe with `ok` lazy and eager rows of the same MLIR, lazy `exit_s` <= bar x eager `exit_s`; bars: compiler 0.60 (dev) and 0.40 (optimized), Bench 0.80, Hello 1.10. `not evaluated` if every evaluated probe passes but there is no compiler row. The pair is `eco-run`/`eco-run-eager`, or with `--lazy-engine=ecoc-lazy --eager-engine=ecoc-eager` 05's pair | a default start-up session (cold, default `--jit-threads`, default policy) |
| **LZ-L** | the series' claim, long side: recorded by 05 on Bench (05 Acceptance 5), **gated in 06** (06 must make it pass; 05 lands `done` if its own acceptance holds and LZ-L fails, M35a); 07 records it with the compiler | **PASS** if for every work probe with `ok` lazy and eager rows, lazy `exit_s` <= 1.10 x eager `exit_s` + 0.25 s. `not evaluated` if all evaluated probes pass but `compiler/self` was not evaluated. Prints per probe the pauses and the serial model (D-8): `ops_share_exit` x `aot`'s `part_cpu_s`, and x `aot-serial`'s `llvm_backend_s`. Engines as LZ-S | a start-up session with `--probes=all` (default policy) |
| **SP-1** | 06: the default speculation policy (`kDefaultSpeculatePolicy`; `plan` provisionally, M35s) | 06's rule (Design 11). Sessions: one per policy p in {`off`, `plan`, `refs` only while 06's step 10 experiment exists}, run with `--eco-run-flags=--speculate=<p>`, both modes, lazy and eager engines. For each p other than `off`: (a) every row's status and `out_sha256` equal the `off` row's of the same probe and mode (Bench: the filtered digest, D-4); (b) LZ-L PASS for p's lazy rows against p's eager rows on the work probes (Bench `bench/ep1`, `bench/bt`, `bench/ep`; the compiler `compiler/self`; `compiler/make-hello`'s LZ-L printed, not used, M35r); (c) on the short probes (Hello `hello/run`, Bench `bench/list`; the compiler `compiler/version`, `compiler/help`) `exit_s(p)` <= 1.05 x `exit_s(off)` + 0.05 s. Q(p) = the sum of `exit_s` over both modes and the probes `hello/run`, `bench/list`, `bench/ep1`, `compiler/version`, `compiler/help` present. Verdict: (1) if only one policy passes (a)-(c), it; (2) if both pass, `refs` iff Q(refs) <= 0.97 x Q(plan), else `plan`; (3) if neither passes (b) but `plan` passes (a) and (c), `plan`, and 06's stop rule applies (printed as FAIL); (4) a policy failing (a) is a bug: stop and report (FAIL); otherwise `none`, reported to the master (FAIL) | `compare.py rules --sp-off=<id> --sp-plan=<id> [--sp-refs=<id>]` with the engine pair of `--lazy-engine`/`--eager-engine`. Bench and Hello: 06 step 9 (`ecoc-lazy`, `ecoc-eager`). The compiler: 07 step 5.1 (`eco-run`, `eco-run-eager`); if its verdict differs from 06's, 07 changes the default and records why (06's Requirements on 07) |
| **SP-2** | 06: the compile-thread cap (`kDefaultJitThreadsCap`) | 06's rule: default policy, optimized mode, one session per T in {8, 16, 24} (each at most `Elm::gc::availableCpus()`) with `--eco-run-flags=--jit-threads=<T>`. E(T) = the sum of `exit_s` over the work probes (Bench `bench/ep1`, `bench/bt`, `bench/ep`; the compiler `compiler/self`). The cap is the smallest T with E(T) <= 1.05 x the smallest E and peak `run_rss_kb` <= 1.5 x T = 8's | `compare.py rules --sp-threads=<id8>,<id16>,<id24>`: 06 step 9 on Bench; 07 on `compiler/self` |
| **SP-3** | 06: the exit wait | 06's rule: **PASS** if the longest `exit_wait_s` over the lazy rows of the **chosen default policy** (SP-1's verdict when it names one, else `plan`) is at most 0.5 s; on FAIL 06's Risks row 1 fallback applies | the `--sp-plan` or `--sp-refs` session of that policy |
| **SP-4** | 06: the demand slowdown | 06's rule: from the unit logs of SP-1's sessions, optimized, on `bench/ep1` and `bench/ep` (the compiler: `compiler/self`): μ(p) = Σ(`lowered_s - start_s`) / Σ ops over `call:` rows whose `spec` is `none`, ops from `plan.csv`. **PASS** if μ(default) <= 1.25 x μ(off). On FAIL, S becomes `max(1, (T - 1) / 2)` and SP-4 is measured once more | SP-1's sessions; `compare.py`'s `sp4` is a stub (`not evaluated`) until 06's step 8 fills it, because the `spec` column exists only once 06 lands |
| **R-14b** | information for 14 (tiering; 14's rules R-14A-dev and R-14A-opt decide, 14's `r14.py`, M35l) | Dev mode, lazy, -O0 against -O2. Guest work = `exit_s - to_main_s - pause_s`. **GO** if (a) on some work-large probe -O2 code saves >= 1.0 s **and** >= 10 % of the -O0 `exit_s` in guest work, **and** (b) dev at -O2 is slower than 1.05 x dev at -O0 in `exit_s` on some dev probe. (a) without (b): **NO-GO (dev at -O2)**: run dev mode at -O2, no tiering needed. Without (a): **NO-GO**. Printed for information: `aot-profile`'s `program_share` (share of run time in program code at -O0) and the `jit-core` peak gap `eco-run-dev-O0 / eco-run-dev-O2` | two dev start-up sessions, the second with `--eco-run-flags=-O2` (the last `-O` wins); optionally a peak session with both dev engines |

**Why these numbers.** The noise bounds they are set against (Current state): one suite session's
all-workload geomean moves by at most 1.3 %, `jit-core`'s by at most 1.4 %; a single workload by
±8 %; a lowering phase by ±1.3 %; the self-build by under 1 s of 57 s. The user flags wall
regressions of about 5 % (memory `wall-time-tolerance`).

- **B-07** replaces M14's "to `main` within 1.5 x a one-module AOT lowering", which described an
  engine that lowers everything before `main`. A lazy engine's start is the whole-program MLIR
  work plus a little: (1) bounds it by the same MLIR work in `aot` (identical code, M33a), with
  1.5 x for `eco-run`'s glibc malloc against `eco-boot-native`'s jemalloc (M17; jemalloc cut
  the compiler's whole lowering by 7.14 %, `lowering-mem-loop.md:249`, and the MLIR stages are
  allocation-heavy) and 0.25 s for the plan, the stub object, the data unit, the start-up units
  and the runtime start (all of Hello's AOT lowering, about 0.165 s, is less). Bars: the
  compiler 5.11 s (dev) and 5.95 s (optimized), Hello about 0.36 s. (2) is item 3 of 07's
  withdrawn proposal: from the MLIR file, `eco-run` reaches the first output no later than
  building and starting the executable. Its items 1 and 2 (lazy against eager) are LZ-S here.
- **T-05's run-time arm** is 1.10 on `jit-core`, seven times its 1.4 % noise bound. It now
  includes what laziness costs in the code itself: a call into another unit goes through a stub
  (one indirect jump, contract 3.4) and cannot be inlined across the unit boundary. AOT's EcoSplit
  partitions cut inlining too, at about 128 functions per partition with copies of shared
  functions (`EcoBackend.cpp:892-896`; the copies column of `EcoSplit.cpp:759-776`); units are
  smaller, so there are more boundaries. Peak sessions time steady state: `run.mjs`'s warm-up run
  takes the pauses (Current state). **The lowering arm** compares wall clock to wall clock: from
  process start until the code is ready, eager `eco-run` (to `main` minus runtime start) against
  `eco-boot-native` lowering and linking an executable; same threads, so the difference is the
  per-unit overhead of many small units against 96 large partitions. 1.10 is far beyond the
  ±1.3 % lowering noise. The arm reads eager rows only, because a lazy run lowers little before
  `main`.
- **R-12** is M13's, unchanged in intent: 1.03 is more than twice the 1.3 % bound on the
  all-workload geomean, and 3 % of the self-build (1.7 s of 57 s) is above "under about 1 s is
  noise". The earlier evidence (flat for the bump state alone, -2.1 % for a larger package, both on
  older trees) does not predict the suite arm, which was never measured.
- **LZ-S.** On a short probe lazy saves at most what eager spends beyond the MLIR stages. From the
  lowering histories (eager approximated by `aot` with 24 workers): the compiler dev 1 - 3.24 /
  8.69 = **62 %**, optimized 1 - 3.80 / 22.84 = **83 %**; Bench dev (first draft) 1 - 0.51 / 1.10
  = 54 %; Hello is not split and saves about nothing. With `eco-run`'s default of at most 8
  threads eager is slower and the saving larger (compiler: 79 % dev, 92 % optimized; D-8). The
  bars ask for 40 % (dev) and 60 % (optimized) on the compiler, about two thirds to three
  quarters of the 24-thread maximum; 20 % on Bench, whose start-up units are a larger share of a
  smaller program; and no loss beyond 10 % on Hello, where both modes do the same work. Every bar
  is many times the noise; they are product judgements of "clearly wins" (Open question 3).
- **LZ-L.** Lazy pays every pause serially on the guest's critical path, while eager lowers
  before `main` with all its threads, so on long runs lazy can lose (D-8). 1.10 x eager is twice
  the user's ~5 % flag and seven times the session noise: a loss a user would notice but call
  bounded. The 0.25 s keeps sub-second work probes from failing on fixed costs. 07's proposal of
  1.25 x is withdrawn (M35a); 1.25 would hide a quarter of a run. Speculation (06) is the remedy
  where on-demand lowering alone fails it.
- **SP-1 to SP-4** are 06's numbers, with 06's reasons (06 Design 11, "Why these numbers"); this
  plan does not change them. On the compiler, SP-1 (a) compares `out_sha256`, which includes the
  MLIR file `compiler/make-hello` and `compiler/self` write: the compiler is deterministic and its
  MLIR names no path (a grep of `build/eco-system-examples/Hello.mlir` for `loc(` and `/work`
  finds nothing), so equal output means equal behaviour. On Bench raw stdout cannot be compared
  (it prints its times), so 06's `out_filter` hashes only the check columns (D-4).
- **R-14a is withdrawn** (M35l): it asked whether speculation could pay, which 06 now builds (M34
  U9) and judges with SP-1 to SP-4. Its pause profile is `compare.py pauses`.
- **R-14b** (information for 14). AOT code at -O0 is 2.2 x slower than at -O2 (dev history: suite geomean 2.21 over 228
  workloads, `jit-core` 2.17; the dev-mode compiler's self-build 119-136 s against 62 s), and -O2
  lowering costs about 3.9 times the CPU of -O0 (compiler: 361 against 92 CPU-s). Tiering pays
  only if both gaps survive in a lazy engine: (a) the code gap on a long run, with 1.0 s and
  10 % far above noise; (b) a lowering cost large enough that "just lower dev mode at -O2" loses
  more than 5 % (the user's flag) somewhere. Because lazy lowers only what runs, (b) may fail
  where eager would not: that outcome is "NO-GO (dev at -O2)", which feeds the user's decision on
  dev mode's level (index open decision D2). `program_share` says how much of a dev run is
  program code at all (the rest is the C++ runtime and kernels, compiled at -O2 in both).

14's rules R-14A-dev and R-14A-opt are 14's (its `r14.py` records its own sessions under this
history's conventions); R-14c and later ids of the earlier sub-plan 14 are not defined here.

### D-8. What the existing data predicts for LZ-L

Not a rule; the reason LZ-L is a real risk, and what `compare.py predict` computes from AOT rows
before 05 exists.

**Model.** M = parse + MLIR pipeline; W = EcoSplit's backend work summed over workers (the serial
cost of lowering everything, approximately; `aot-serial` measures it directly for short probes);
T = compile threads (default at most `kDefaultJitThreadsCap`, 8 in 05; 06's SP-2 sets the value); L = link; R = the guest's run time at the
same optimisation level; f = the share of the program's ops a run lowers.

- eager ~ M + W / T + L + R (perfect scaling; `aot` reached 81 % of it at 24 workers: 18.54 s
  against 361.2 / 24 = 15.05 s);
- lazy ~ M + f x W + R, plus per-unit overhead (one pause at a time: the guest is single-threaded,
  and a unit is lowered by one thread, contract 3.5);
- LZ-L holds iff f x W <= 0.10 x (M + R) + 1.10 x (W / T + L) + 0.25 s, roughly.

| probe (mode) | M | W (CPU-s) | R | eager at T = 8 | LZ-L holds if f <= |
|---|---|---|---|---|---|
| compiler/self (optimized, -O2) | 3.80 | 361.2 | about 57 (self-build history) | 106.4 s | **0.16** |
| compiler/self (dev, -O0) | 3.24 | 91.9 | about 119 (dev self-build history) | 134.2 s | **0.28** |
| compiler/make-hello (optimized) | 3.80 | 361.2 | about 1, UNVERIFIED | 50.4 s | **0.14** |
| compiler/make-hello (dev) | 3.24 | 91.9 | about 1, UNVERIFIED | 16.2 s | **0.15** |
| bench/bt, bench/ep (optimized) | about 0.5 | a few, UNVERIFIED | about 40 | | far above what one workload touches |

M, W and the walls are the lowering histories' latest runs (Current state); R for the compiler is
the self-build histories'; make-hello's R is a guess (step 9.4 measures it).

**Reading.** Short probes and Bench's long probes should pass easily. The compiler doing real work
passes only if it lowers at most about 15 % of its ops (-O2) or 15-28 % (-O0). Making even Hello
runs the parser, canonicaliser, type checker, optimiser, monomorphiser and MLIR generator, so a
share of 15 % or less is not likely; no measurement of f exists. **Prediction: LZ-L is at risk of
FAILING on `compiler/make-hello` and `compiler/self` with on-demand lowering alone,** most at -O2;
the remedy is speculative lowering, which the user brought into this series as sub-plan 06
(M34 U9; LZ-L is gated in 06, M35a). `compare.py predict` replaces the guess by measurement as
soon as a bootstrap exists (step 9.4): `aot-profile`'s `sampled_ops_share` is a **lower bound** of
f (a function lowered but never sampled is missed; a unit lowers callees with its function), and
the table above is recomputed from the same session's rows. The model has no speculation term:
it predicts on-demand lowering alone (`--speculate=off`), the case 15 must improve on.

### D-9. Platforms and the LLVM assertion mode (master ruling M31 U4)

**Platforms.** Linux glibc only (`/proc/loadavg`, `/proc/meminfo`, GNU `/usr/bin/time`, `flock`,
`perf`), as the other histories. Lazy runs only on Linux x86-64 in this series (M33c), so no rule
needs another platform; macOS and Windows numbers are out of scope.

**Assertion mode.** An asserting LLVM does work a non-asserting one does not (JITLink's
duplicate-name scan in `LinkGraph::addDefinedSymbol`, M21; `LiveRange::verify` and other checks in
the code generator, `plans/backend-lowering-optimization.md` A2). A row measured on one is not
comparable with a row measured on the other. The user rebuilds the images without assertions
(step 0), but a plan may run before that happens, so the mode is recorded, not assumed.

- **Source.** `bin/llvm-assertions.sh` (B.10) prints `ON` or `OFF`: `llvm-config
  --assertion-mode` of the LLVM the build tree `/work/build` was configured with (`LLVM_DIR` in
  its `CMakeCache.txt`, today `/opt/llvm-mlir/lib/cmake/llvm`). It exits 2 when it cannot tell,
  and the session stops before anything runs. Every binary a session measures links that LLVM, so
  one value per session is exact.
- **Rows.** `startup.py` writes it into every row and the index row (`llvm_assertions`);
  `peak.sh` passes it to `peak-to-csv.py`, which writes it into every row and the index row;
  `tls-selfbuild.sh` records `<run-id>,<mode>` in `tls-selfbuild/<machine>/assertions.csv`, for
  its own session and, with `--note-base <run-id>`, for the self-build history's base session.
- **Comparison.** `compare.py` reads one mode per session (`assertion_mode`); a session whose rows
  have no mode or more than one is `not evaluated`. `compare.py startup`, `compare.py peak
  --base-run`, `compare.py rules` and `compare.py predict` refuse sessions of different modes
  before anything is compared: `compare.py: LLVM assertion modes differ: ...`, exit 1. Sessions of
  the other histories are compared by hand only, with their mode stated.

## Implementation steps

All paths are under `/work`. Nothing here runs `cmake --build`, ninja or a test binary. Step 0 is
the user's, on the host; steps 1-8 write files; step 9 records the baselines; step 10 lists the
sessions later plans record.

0. **Pre-step, the user on the host, before any baseline is recorded: LLVM without assertions
   (M31 U4).** Today both Linux LLVM images are built with assertions, and so is the dev
   container's LLVM: `/opt/llvm-mlir/bin/llvm-config --assertion-mode` printed `ON` on
   2026-12-15, and `/opt/llvm-mlir/lib/cmake/llvm/LLVMConfig.cmake` has
   `set(LLVM_ENABLE_ASSERTIONS ON)` (`:184`) and `set(LLVM_ABI_BREAKING_CHECKS WITH_ASSERTS)`
   (`:176`). The macOS and Windows LLVM builds already have them off
   (`experiments/mac-llvm-build/build.sh:72`, `experiments/win-llvm-build/build.ps1:77`).
   1. **The edits (DONE 2026-12-15; items 2-4, the rebuild, its check and what it changes, stay the user's)** (the only place each Linux build sets the mode; a grep of the repo for
      `LLVM_ENABLE_ASSERTIONS` finds no other eco LLVM build, only the vendored `julia/` tree):
      - `docker/llvm-debian.Dockerfile:58`: `      -DLLVM_ENABLE_ASSERTIONS=ON \` becomes
        `      -DLLVM_ENABLE_ASSERTIONS=OFF \`;
      - `docker/llvm-alpine.Dockerfile:86`: the same line, the same change.
      `LLVM_ENABLE_ABI_BREAKING_CHECKS` is left at its default `WITH_ASSERTS`, so it follows.
   2. **The rebuild.** The image tag is `$(scripts/deps.sh artifact <platform>)`: the pinned commit
      plus a hash of the Dockerfile (`scripts/deps.sh:119-125`), so the edit gives new tags and
      overwrites nothing. Either push the edit to a `ci/**` branch or `master`, where the
      `llvm-build` workflow runs on a change to either Dockerfile
      (`.github/workflows/llvm-build.yml:20-33`; or start it by hand, `workflow_dispatch`), then on
      the host `local-dev/build-images.sh --static`; or build on the host with
      `local-dev/build-images.sh --local --static` (about an hour per LLVM image,
      `local-dev/build-images.sh:5`; `:46` runs the `docker build`). Then restart the dev
      container with `local-dev/dev.sh`.
   3. **The check, inside the dev container:**
      ```sh
      /opt/llvm-mlir/bin/llvm-config --assertion-mode          # OFF (printed ON on 2026-12-15)
      grep -n 'LLVM_ENABLE_ASSERTIONS\|LLVM_ABI_BREAKING_CHECKS' /opt/llvm-mlir/lib/cmake/llvm/LLVMConfig.cmake
      grep -n 'define LLVM_ENABLE_ABI_BREAKING_CHECKS' /opt/llvm-mlir/include/llvm/Config/abi-breaking.h   # 0
      ```
      For the musl LLVM (the release image copies it, `docker/static-build.Dockerfile:225`), on
      the host: `docker run --rm --entrypoint /opt/llvm-mlir/bin/llvm-config eco-static-dev:local
      --assertion-mode` prints `OFF` (the LLVM image itself is `FROM scratch`,
      `llvm-alpine.Dockerfile:124`; UNVERIFIED here, no Docker in the container).
   4. **What else the rebuild changes:**
      - **ABI.** `LLVM_ENABLE_ABI_BREAKING_CHECKS` follows the assertions
        (`/opt/llvm-mlir/include/llvm/Config/abi-breaking.h:19` is 1 today) and changes the layout
        of LLVM classes; a mismatch fails at link time (`abi-breaking.h:74-80`). Delete every build
        tree (`build`, `build-*`, the E2E caches under `build/test/*/eco-stuff`) and configure
        again. `local-dev/dev.sh` checks only the LLVM commit label (`dev.sh:58-70`).
      - **`NDEBUG` in the codegen directory.** `runtime/src/codegen/CMakeLists.txt` includes
        `HandleLLVMOptions` (`:68`), which adds `-UNDEBUG` there only under an asserting LLVM
        (comment `:122-128`). After the rebuild the `release` preset's `-DNDEBUG`
        (`CMakePresets.json:154-155`) reaches that directory too; `eco_runtime_asserts` keeps the
        program-side runtime targets on `ECO_ASSERTS_ON` (`:129-135`). The `build` preset passes
        `-UNDEBUG` itself (`CMakePresets.json:34-35`), so the everyday build keeps every eco
        assert.
      - **LLVM's own checks** are gone in every build; the IR verifier passes eco runs explicitly
        are unaffected.
      - **Speed.** `plans/backend-lowering-optimization.md` A2 estimated -25 to -50 s of the
        compiler's lowering before A1 (`:230-231`) and "15-30 % of LLVM CPU" (`:238`); A2 was
        never run (`:54`). Every timing of the other histories so far has mode `ON`.
   **Check:** item 3's output in the log of step 9; step 9's rows then carry `llvm_assertions`
   `OFF`. If the rebuild has not happened when step 9 runs, the sessions still run and their rows
   say `ON` (M31 U4); they are then compared only with other `ON` rows.

1. **Create the folder.**
   - `mkdir -p local-dev/bench-run-history/{bin,startup/devbox-xeon6,peak/devbox-xeon6,tls-selfbuild/devbox-xeon6}`
   - `echo devbox-xeon6 > local-dev/bench-run-history/machine-name`
   - Copy `local-dev/bench-history/suite/devbox-xeon6/machine.json` into the three machine folders,
     changing `recorded` to the day and `notes` to "Copied from bench-history/suite/devbox-xeon6
     when the eco-run history started."
   - Seed the indexes:
     ```sh
     H=local-dev/bench-run-history
     echo run_id,timestamp,label,machine,tree_hash,llvm_assertions,cores,binaries,binary_bytes,dev_native_flags,fe_tool,eco_run_flags,unit_max_ops,programs,probes,modes,engines,pause_timeline,load_1m_start,load_1m_end,mem_avail_gib,file > $H/startup/devbox-xeon6/runs.csv
     echo run_id,timestamp,label,tree_hash,llvm_assertions,machine,engines,set,warmup,runs,mlir_sha256,eco_boot_native,eco_run,load_1m,engine_loads,cache,file > $H/peak/devbox-xeon6/runs.csv
     echo run_id,wall_s,pcb_s,mono_s,representation_s,mlir_codegen_s,gc_s,minor_gc,major_gc,promoted_mib,max_rss_kb > $H/tls-selfbuild/devbox-xeon6/selfbuild.csv
     echo run_id,llvm_assertions > $H/tls-selfbuild/devbox-xeon6/assertions.csv
     ```
     (the first header is `startup.py`'s `INDEX`; the third is the self-build history's
     `selfbuild.csv` header).
   - Write the four READMEs (Appendix A).
   - **Check:** `ls -R local-dev/bench-run-history` shows the layout of D-1.

2. **`bin/tree-hash.sh`** (B.1) and **`bin/llvm-assertions.sh`** (B.10), `chmod +x`.
   **Check:** `tree-hash.sh` prints 16 hex digits in well under a second, twice the same.
   `llvm-assertions.sh` prints `ON` before step 0's rebuild and `OFF` after it;
   `llvm-assertions.sh /nonexistent` prints a message on stderr and exits 2.

3. **`bin/startup.py`** (B.2) and **`bin/selftest.py`** (B.11), `chmod +x`.
   **Check 1, the pure functions** (no binary needed): `local-dev/bench-run-history/bin/selftest.py
   2>&1 | tee /tmp/eco-run-selftest.txt` prints `selftest: startup.py ok` and `selftest:
   compare.py ok` and exits 0. It checks `report` on a lazy, an eager, a misspelt and an AOT
   report (all 21 rows; an eager report with speculation on is flagged), `unit_log` on a synthetic
   unit log of 05's format with 06's `spec`, `exit` rows and an unknown trigger (columns from the
   spawn, pauses, shares, speculation; an eager log with a `call:` row and a missing log flagged),
   `pause_timeline`, `pause_hist`, `profile_shares`, `program_symbol`, `select_probes` and
   `eco_run_flags` (part 1), and the verdicts of step 6 (part 2). (Run on 2026-12-15 against
   this appendix in a scratch folder: both parts ok.)
   **Check 2, a smoke session** (about 30 s, into a scratch history so nothing is recorded):
   ```sh
   S=/tmp/eco-run-hist-check; rm -rf $S; mkdir -p $S/startup/devbox-xeon6 $S/peak/devbox-xeon6
   echo devbox-xeon6 > $S/machine-name
   head -1 local-dev/bench-run-history/startup/devbox-xeon6/runs.csv > $S/startup/devbox-xeon6/runs.csv
   head -1 local-dev/bench-run-history/peak/devbox-xeon6/runs.csv > $S/peak/devbox-xeon6/runs.csv
   ls -l --time-style=full-iso examples/system/eco-stuff/*/ > /tmp/eco-stuff-before.txt
   local-dev/bench-run-history/bin/startup.py --hist=$S --force --programs=hello --engines=aot,aot-serial,ecoc-jit check 2>&1 | tee /tmp/startup-check.txt
   ls -l --time-style=full-iso examples/system/eco-stuff/*/ | diff /tmp/eco-stuff-before.txt -
   ```
   It prints six rows (two modes; `aot`, `aot-serial` on `hello/run`, and `ecoc-jit`) with status
   `ok`, `ok`, `compile-only`, writes the session CSV and `raw/<run-id>.tar.gz`, appends one index
   row, exits 0, leaves no `/tmp/eco-startup.*` folder, and the `diff` prints nothing. (The first
   draft's run of the same harness gave Hello `aot` lowering 0.160 s, first output 8.7 ms,
   `ecoc-jit` 0.40 s `compile-only`.)
   **Check 3, a work probe** (needs no bootstrap): `startup.py --hist=$S --force --programs=bench
   --probes=bench/ep1 --modes=optimized --engines=aot,aot-profile check-work` gives two rows `ok`,
   the `aot-profile` row with `samples` > 0 and `program_share` and `sampled_ops_share` between 0
   and 1 (UNVERIFIED until run: whether `perf script` resolves Bench's symbols; if `samples` is 0
   the row is `no-samples` and the engine is dropped from step 9 with a note).

4. **Calibrate `LONG_SIZES`.** On an idle machine, the optimized Bench executable of the `aot`
   engine (`eco-boot-native build/eco-system-examples/Bench.mlir -o /tmp/eco-calib/bench`; that
   MLIR is optimized, `compiler/CMakeLists.txt:280-284`), run once each:
   `/usr/bin/time -f %e /tmp/eco-calib/bench binary-trees=330000 --warmup 0 --runs 1` and
   `... expr-parser=56000 ...` (sizes from sub-plan 14's earlier draft: 1,100 in 133 ms and 160 in
   114 ms, both linear, UNVERIFIED). Set each size to `round(size x 40 / seconds, -3)` in
   `LONG_SIZES` of `startup.py` and in Appendix B.2; run each once more: 32-48 s, else repeat the
   scaling once. Delete `/tmp/eco-calib`. **Check:** `startup.py --probes=bench/bt x` no longer
   exits with "LONG_SIZES is not calibrated"; the two values and their times are written into this
   plan's "Results".

5. **The peak harness:** `bin/jit-core.txt` (B.3), `bin/eco-run-wrap.sh` (B.4),
   `bin/aot-notls-wrap.sh` (B.5), `bin/peak-to-csv.py` (B.6), `bin/peak.sh` (B.7); `chmod +x`.
   **Check** (about 1 minute, into the scratch history of step 3):
   ```sh
   printf 'fib numeric\nbinary-trees alloc\n' > /tmp/two.txt
   ls -l --time-style=+%T examples/benchmarks/build/bench > /tmp/bench-before.txt
   local-dev/bench-run-history/bin/peak.sh --hist=$S --force --set=/tmp/two.txt --engines=aot,aot-notls check 2>&1 | tee /tmp/peak-check.txt
   ls -l --time-style=+%T examples/benchmarks/build/bench | diff /tmp/bench-before.txt -
   ```
   It records 4 rows, both engines with the same `mlir_sha256` in the index row, raw logs with an
   `eco_bump_state` count of 0 for `aot` and over 1,000 for `aot-notls`, prints `aot-notls / aot`
   with 2 workloads and "ok on one side only: 0", and the `diff` prints nothing.
   `peak.sh --engines=aot,nope x` and `peak.sh --engines=eco-run-eager x` without `ECO_RUN` exit
   2 before running anything.

6. **`bin/compare.py`** (B.8), `chmod +x`.
   **Check:** `selftest.py` part 2 (step 3) builds a synthetic history in a temporary folder and
   asserts these verdicts (each run on 2026-12-15 against this appendix's `compare.py` in a
   scratch history, with these results):
   - session `s1` (dev; compiler, Hello; lazy, eager, `aot`, `aot-serial`, `aot-profile` rows):
     B-07 FAIL (Hello's first output 0.205 s against `aot`'s 0.165 + 0.008 s; the compiler PASSes
     at 4.10 s to `main` against a bar of 5.11 s); LZ-S PASS (compiler 0.28, Hello 1.05); LZ-L
     FAIL (make-hello 1.765, self 1.250); no R-14a line; R-14b, R-12, T-05, SP-1, SP-2, SP-3 and
     SP-4 `not evaluated`; exit 1; `pauses s5` prints `compiler/self/dev/eco-run: exit 190.00 s,
     pauses 9000 (50.00 s = 26.3 %` with the buckets `1/2/3/4/0` and the eager 152.000 s;
   - `s3` (`s1` run with `--jit-threads=24`): T-05's lowering arm FAIL (ratio 1.71);
   - `s1` with `--startup-o2=s2`: R-14b GO (self saves 80.9 s of guest work, 42.6 %; version
     -O2/-O0 1.19);
   - peak `p1`: R-12 `not evaluated` (geomean 1.0296, no self-build pair); T-05 FAIL (the `ok`
     sets differ on `binary-trees`);
   - `s4` (`s1` with `OFF` in every row) given with `s1`: `compare.py: LLVM assertion modes
     differ: --startup s1 ON, --startup-o2 s4 OFF; ...`, exit 1, before any rule;
   - `s5` (`s1` recorded with `pause_timeline=1`): every start-up rule `not evaluated` (pause
     timeline); `predict --startup=s5` exits 1; `s6` (`--unit-max-ops=0`) and `sp0`
     (`--speculate=off`): B-07, LZ-S and LZ-L `not evaluated`, naming the cap or the policy;
   - `--lazy-engine=eco-run-eager --eager-engine=eco-run` on `s1`: LZ-S compares the swapped pair
     (`lazy 15.000 s, eager 4.200 s`);
   - SP sessions `sp0`, `spp`, `spr` (compiler, both modes, `eco-run` and `eco-run-eager` rows;
     `off`, `plan`, `refs`) and `t8`, `t16`, `t24` (`--jit-threads=<T>`, default policy): SP-1
     `default: refs` (`plan` fails (c) on `compiler/version`, 1.200 s against a bar of 1.10 s;
     (b) `compiler/self` 150 s against eager 150 s holds; `compiler/make-hello` printed as
     "reported, not used"), SP-2 `cap: 16` (E = 150, 120, 118 s; RSS 6, 8, 10 GiB), SP-3 PASS on
     `refs`'s rows (0.300 s), SP-4 `not evaluated`, exit 0; with `spr2` (refs whose
     `compiler/make-hello` output differs): SP-1 `default: bug: refs ...` with an "(a) FAIL"
     line, exit 1; `--sp-off=sp0 --sp-plan=spp2` (plan only, exit waits 0.7 s): SP-1 `default:
     plan`, SP-3 FAIL, exit 1; `spp3` (plan whose `compiler/self` misses LZ-L): SP-1 `default:
     plan (stop rule ...)`; `--sp-off` naming a `plan` session: SP-1 `not evaluated`;
   - `predict --startup=s1`: `compiler/self/dev`: eager about 151.2 s at 8 threads, lazy at least
     160.2 s, ratio at least 1.06.

7. **The TLS self-build** (unchanged by the lazy rewrite).
   - In `local-dev/bench-history/bin/selfbuild.sh`:
     - line 32: `OUT=$HIST/selfbuild/$MACHINE` becomes `OUT=${SELFBUILD_OUT:-$HIST/selfbuild/$MACHINE}`;
     - in the header comment, after the `--keep` line, add:
       `#   SELFBUILD_OUT=<dir>  record into <dir> (a machine folder of another history) instead`;
     - line 103 (104 after the comment line): `prev = [s for s in order[: order.index(sys.argv[2])] if s in sessions][-1]`
       becomes
       ```python
       prevs = [s for s in order[: order.index(sys.argv[2])] if s in sessions]
       if not prevs: print(f"== wall: median {now:.2f} s (first session)"); sys.exit(0)
       prev = prevs[-1]
       ```
   - `bin/tls-selfbuild.sh` (B.9), `chmod +x`.
   **Check:** `bash -n` on both; without `SELFBUILD_OUT` the default path is unchanged.

8. **Cross-references.** In `local-dev/bench-history/README.md` and
   `local-dev/bench-dev-history/README.md`, after the first paragraph, add: "`eco run` and the JIT
   have their own history, `../bench-run-history/` (plans/eco-run-jit-01-baselines.md): start-up
   and real work through the lazy JIT and its eager control, and JIT code against AOT code, in
   both modes."

9. **The baseline sessions.** On an idle machine (load under 1.0, no build, test or other
   benchmark running), with a current build:
   1. **Short probes:** `local-dev/bench-run-history/bin/startup.py --engines=aot,aot-serial,ecoc-jit baseline 2>&1 | tee /tmp/startup-baseline.txt`.
      Without a bootstrap this is Hello and Bench, both modes: about 5-10 minutes, most of it
      `ecoc-jit` on Bench (37 s with -O0 IR in the first draft; -O3 IR UNVERIFIED). Every row
      `ok` or `compile-only`. Later sessions leave `ecoc-jit` out.
   2. **Bench's work probes:** `startup.py --programs=bench --probes=work --engines=aot,aot-profile baseline-work`
      (about 10 minutes: 40 s probes at -O2, about 90 s at -O0, each run once by `aot` and once by
      `aot-profile`).
   3. **TLS probe:** `local-dev/bench-run-history/bin/peak.sh --set=all --engines=aot,aot-notls tls-probe 2>&1 | tee /tmp/peak-tls.txt`
      (about 10 minutes); then `compare.py rules --peak-tls=<run-id>`.
   4. **With a bootstrap of the current tree** (only when one exists; Open question 2):
      `startup.py --programs=compiler --probes=all --engines=aot,aot-serial,aot-profile,eco-make baseline-compiler`
      (the compiler's `aot` lowering about 23 s optimized and 9 s dev from the lowering
      histories; `compiler/self` about 1 minute optimized and 2 dev per engine; `aot-serial`
      UNVERIFIED, needs 10 GiB), then `compare.py predict --startup=<its run id>` and, with
      `--threads=24`, again: D-8's table measured. If `compiler/make-hello` is not `ok` on `aot`
      (for example the compiler does not find a package it needs: the executable lies in `/tmp`,
      so the bundled packages beside it, `compiler/src/Builder/Stuff.elm:362-367`, are absent and
      the package cache is used), fix the probe's `--local-package` list in `PROBES` and say so
      in "Results".
   5. **TLS self-build**, with the same bootstrap: `local-dev/bench-history/bin/selfbuild.sh
      --no-build tls-base`, then `local-dev/bench-run-history/bin/tls-selfbuild.sh --note-base
      <its run id>`, then `local-dev/bench-run-history/bin/tls-selfbuild.sh tls-off`; then
      `compare.py rules --peak-tls=<id> --selfbuild-base=<id> --selfbuild-tls=<id>`.
   6. **Record** in this plan, under a new section "Results" (above "Tests"): the run ids; per
      start-up session a table headed by its `llvm_assertions` (program, probe, mode, engine,
      `parse_s`, `mlir_pipeline_s`, `backend_wall_s`, `first_output_s`, `exit_s`, `run_rss_kb`,
      `program_share`, `sampled_ops_share`, `status`); the calibrated `LONG_SIZES`; the peak
      summary of `compare.py peak`; R-12's verdict or `not evaluated`; `predict`'s output if 9.4
      ran.

10. **The sessions later sub-plans record** (this plan defines them; each sub-plan runs its own):

    | sub-plan | sessions | rules |
    |---|---|---|
    | 05 | step 13: `startup.py --programs=hello,bench --probes=hello/run,bench/list,bench/ep1,bench/ep --modes=dev,optimized --engines=aot,ecoc-lazy,ecoc-eager l08`, then `compare.py rules --lazy-engine=ecoc-lazy --eager-engine=ecoc-eager --startup=<l08>`; the cap sweep with `--unit-max-ops=<cap> --engines=ecoc-lazy` (one session per cap; read with `compare.py startup`, no rule) | LZ-S (05 must pass on Bench and Hello), LZ-L (recorded; gated in 06), T-05's early warning (`ecoc-eager`'s `exit_s - to_main_s` against `aot`'s `exit_s` on `bench/ep`) |
    | 06 | step 0: `startup.py --programs=hello,bench --probes=hello/run,bench/list,bench/ep1,bench/bt,bench/ep --modes=dev,optimized --engines=ecoc-lazy,ecoc-eager s15-pre`; step 9: the same with `--eco-run-flags=--speculate=<p>` for p in `off`, `plan` (`s15-<p>`; step 10 adds `refs` only as its experiment), then `compare.py rules --lazy-engine=ecoc-lazy --eager-engine=ecoc-eager --sp-off=s15-off --sp-plan=s15-plan --startup=s15-plan`; SP-2: `--programs=bench --probes=bench/ep1,bench/bt,bench/ep --modes=optimized --engines=ecoc-lazy --eco-run-flags=--jit-threads=<T> s15-t<T>` for T in 8, 16, 24 and `--sp-threads=s15-t8,s15-t16,s15-t24` | SP-1 to SP-4 on Bench and Hello; LZ-L gated on `bench/ep1`, `bench/bt`, `bench/ep` and LZ-S on `hello/run`, `bench/list` (06 Acceptance 5, M35s) |
    | 07 | SP on the compiler (07 step 5.1): `startup.py --programs=compiler --probes=all --engines=eco-run,eco-run-eager --eco-run-flags=--speculate=<p> l03-spec-<p>` for p in `off`, `plan` (and `refs` only if 06's step 11 kept it), then `compare.py rules --sp-off=<id> --sp-plan=<id> [--sp-refs=<id>]`; optionally, memory allowing, `startup.py --programs=compiler --probes=compiler/self --modes=optimized --engines=eco-run --eco-run-flags=--jit-threads=<T> l03-t<T>` for T in 8, 16, 24 and `--sp-threads=<id8>,<id16>,<id24>`. Then, with the defaults that left: `startup.py --probes=all l03` (default engines now include `eco-run` and `eco-run-eager`); `startup.py --probes=short --eco-run-flags=--jit-threads=24 l03-threads`; `ECO_RUN=/work/build/runtime/src/codegen/eco-run peak.sh --engines=eco-run,eco-run-eager l03-peak` compared with 9.3's `aot`/`aot-notls` (`--base-run`) or a fresh `--engines=aot,aot-notls,eco-run,eco-run-eager` | SP-1, SP-3, SP-4 (and SP-2) on the compiler (SP-1's work probe `compiler/self`; `compiler/make-hello`'s LZ-L reported, not used, M35r); a verdict different from 06's changes 06's default and is recorded (06's Requirements on 07); then B-07 (07's acceptance), T-05, LZ-S, LZ-L (T-05 is 05's bar measured in 07's session) |
    | 09 | `startup.py --engines=eco-run-cli,eco-run <label>` | the user path end to end, cold |
    | 12 | step 0 (M13): 9.3 on the day's tree, and with a bootstrap 9.5; `compare.py rules` | R-12 |
    | 13 | `startup.py --engines=eco-run` cold, and again with `--eco-run-flags=--cache-dir=/tmp/<fresh>` (warm); `peak.sh --cache` | 13's own warm-start targets |
    | 14 | its own `r14.py` sessions (14's step 4), under this history's lock, tree hash and machine name; the peak session `peak.sh --engines=eco-run-dev-O0,eco-run-dev-O2` its rule (a1) reads; optionally `startup.py --modes=dev --probes=all --engines=eco-run,eco-run-eager,aot-profile r14` and the same with `--eco-run-flags=-O2` for R-14b | 14's R-14A-dev, R-14A-opt (14's); R-14b (information) |

    Before 07 has built `eco-run`, no `eco-run` engine runs: `startup.py` leaves both out of its
    default engines when `build/runtime/src/codegen/eco-run` is absent, `peak.sh` leaves them out
    unless `ECO_RUN` names an executable, and naming them without the binary exits 2 before
    anything runs. The rules that read `eco-run` rows then print `not evaluated`. The same holds
    for `ecoc-lazy` and `ecoc-eager` until `ecoc --help` lists `-jit-arg` (05 step 12).

11. **Close the plan.** When step 9's sessions are recorded:
    - front matter: `status: done` and `updated: <day>`, or `status: partial`, `updated: <day>` and
      `remaining: "compiler rows, predict and TLS self-build (steps 9.4, 9.5): need a bootstrap of
      the current tree"`;
    - the index `plans/eco-run-jit.md`, Part 4, row 01: append "Landed <day>: start-up baseline
      `<run-id>`, Bench work `<run-id>`, TLS probe `<run-id>`; R-12 <verdict>; predict <ratio or
      'owed (bootstrap)'>.";
    - the index "Known unverified" row on R-12: append "; 01 baseline <date>: <verdict>
      (<run-id>)". 12's step 0 still decides on its own day's sessions (M13).
    **Check:** `head -6 plans/eco-run-jit-01-baselines.md` shows the new status; `grep -n "Landed"
    plans/eco-run-jit.md` shows the row.

12. **Commit message.** Write it to `/work/commit.txt` (git runs on the host; append below a
    separator line if the file already holds another message). Follow `GITSTYLE.md`: imperative
    subject of about 50-70 characters with no prefix, a blank line, a body wrapped at 100
    columns, present tense, exact names. **No tool or assistant attribution trailers.**
    `local-dev/` is git-ignored (`.gitignore:29`), so the commit carries the plan files and the
    two Dockerfiles of step 0 if the user made that edit in the tree. Suggested text:

    ```
    Record the eco-run benchmark baselines and the TLS probe

    Add the results of plans/eco-run-jit-01-baselines.md: the start-up baseline <run-id> (Hello
    and Bench, dev and optimized, engines aot, aot-serial and ecoc-jit), Bench's work probes
    <run-id> with their profile, and the peak session <run-id> of aot against aot-notls over all
    workloads. Rule R-12 (master ruling M13) is <verdict>. The harness, local-dev/bench-run-history/
    with startup.py, peak.sh, tls-selfbuild.sh and compare.py, is git-ignored; its full text is
    the plan's Appendix B.

    Mark the plan <done | partial: the compiler rows, the prediction and the TLS self-build need a
    bootstrap> and record the outcome in the index row of plans/eco-run-jit.md.
    ```
    **Check:** `cat /work/commit.txt` holds the message; `grep -ci co-authored /work/commit.txt`
    prints 0.

## Results (2026-12-16)

Machine `devbox-i5-12600h` (12 cores; see "As built" item 1), tree hash `cd4759948ba628b9`, the
build of 2026-12-16 16:54 ("As built" item 6), front end Stage 1. **Every row has
`llvm_assertions` `ON`: the LLVM rebuild of step 0 (M31 U4) had not happened**
(`/opt/llvm-mlir/bin/llvm-config --assertion-mode` prints `ON`). These rows are compared only with
other `ON` rows.

Run ids: start-up `20261216-165801-baseline`, Bench work `20261216-170241-baseline-work`, peak
`20261216-171317-tls-probe`. MLIR: Hello dev `2bc4e514c48e77cf` (23,066 bytes), optimized
`9a692642a8359eb4` (23,467); Bench dev `20733080779b6812` (1,305,518), optimized
`88aecd0ab76abc62` (1,587,113).

**`20261216-165801-baseline`** (`llvm_assertions` ON; times in seconds, RSS in kB):

| program | probe | mode | engine | parse_s | mlir_pipeline_s | backend_wall_s | first_output_s | exit_s | run_rss_kb | status |
|---|---|---|---|---|---|---|---|---|---|---|
| hello | run | dev | aot | 0.0098 | 0.0120 | 0.3777 | 0.0068 | 0.0085 | 20192 | ok |
| hello | run | dev | aot-serial | 0.0088 | 0.0125 | 0.3822 | 0.0072 | 0.0089 | 20308 | ok |
| hello | run | dev | ecoc-jit | | | | | 0.3338 | 90736 | compile-only |
| hello | run | optimized | aot | 0.0088 | 0.0165 | 0.6589 | 0.0092 | 0.0109 | 20032 | ok |
| hello | run | optimized | aot-serial | 0.0079 | 0.0123 | 0.6533 | 0.0073 | 0.0088 | 20320 | ok |
| hello | run | optimized | ecoc-jit | | | | | 0.5358 | 96712 | compile-only |
| bench | list | dev | aot | 0.0616 | 0.4296 | 1.9379 | 0.0099 | 0.0120 | 28436 | ok |
| bench | list | dev | aot-serial | 0.0574 | 0.4486 | 6.0592 | 0.0096 | 0.0117 | 26220 | ok |
| bench | list | dev | ecoc-jit | | | | | 30.3213 | 650996 | compile-only |
| bench | list | optimized | aot | 0.0711 | 0.5406 | 6.4445 | 0.0087 | 0.0102 | 27688 | ok |
| bench | list | optimized | aot-serial | 0.0728 | 0.5503 | 33.2922 | 0.0082 | 0.0102 | 25928 | ok |
| bench | list | optimized | ecoc-jit | | | | | 62.6454 | 826580 | compile-only |

Front end (`fe_s`, median): Hello 0.96 s dev, 1.10 s optimized; Bench 13.45 s dev, 21.23 s
optimized (one run each, over 2 s).

**`20261216-170241-baseline-work`** (`llvm_assertions` ON; `aot-profile` timings are perturbed):

| program | probe | mode | engine | parse_s | mlir_pipeline_s | backend_wall_s | first_output_s | exit_s | run_rss_kb | program_share | sampled_ops_share | status |
|---|---|---|---|---|---|---|---|---|---|---|---|---|
| bench | ep1 | dev | aot | 0.0606 | 0.4267 | 1.9035 | 0.3768 | 0.3810 | 238668 | | | ok |
| bench | bt | dev | aot | 0.0606 | 0.4267 | 1.9035 | 62.3332 | 62.3376 | 236608 | | | ok |
| bench | ep | dev | aot | 0.0606 | 0.4267 | 1.9035 | 110.7815 | 110.7851 | 238800 | | | ok |
| bench | ep1 | dev | aot-profile | | | | 0.5340 | 1.1080 | 238380 | 0.7875 | 0.0098 | ok |
| bench | bt | dev | aot-profile | | | | 61.8268 | 62.1575 | 236376 | 0.9684 | 0.0040 | ok |
| bench | ep | dev | aot-profile | | | | 111.0523 | 111.2110 | 238756 | 0.7802 | 0.0134 | ok |
| bench | ep1 | optimized | aot | 0.0729 | 0.5422 | 6.4094 | 0.1449 | 0.1485 | 235376 | | | ok |
| bench | bt | optimized | aot | 0.0729 | 0.5422 | 6.4094 | 38.6458 | 38.6488 | 235288 | | | ok |
| bench | ep | optimized | aot | 0.0729 | 0.5422 | 6.4094 | 38.1820 | 38.1857 | 235964 | | | ok |
| bench | ep1 | optimized | aot-profile | | | | 0.3050 | 1.1151 | 235692 | 0.6515 | 0.0101 | ok |
| bench | bt | optimized | aot-profile | | | | 39.0205 | 39.1260 | 235344 | 0.9519 | 0.0001 | ok |
| bench | ep | optimized | aot-profile | | | | 38.4470 | 39.1279 | 236168 | 0.7543 | 0.0113 | ok |

`aot-profile` samples: 367, 62,609, 110,926 (dev), 132, 39,802, 38,400 (optimized): `perf script`
resolves Bench's symbols, so the engine stays.

**`LONG_SIZES`:** binary-trees 375,000, expr-parser 50,000 (step 4; 38.65 s and 38.19 s on this
build's optimized `aot`).

**Peak `20261216-171317-tls-probe`** (`--set=all --engines=aot,aot-notls`, `llvm_assertions` ON;
both engines compiled the same MLIR `88aecd0ab76abc62`; `eco_bump_state` calls: `aot` 0, `aot-notls`
11,238; engine start loads 0.70 and 1.37, the latter the `aot` run's own residue).
`compare.py peak 20261216-171317-tls-probe aot-notls aot`:

```
  all workloads (229): geomean 1.039
  alloc (9): geomean 1.022
  closure (5): geomean 1.079
  kernel (7): geomean 1.037
  numeric (5): geomean 1.114
  beyond 1.15: 28  (largest: cb-array-filter-kernel 1.62, matmul 1.52, array-get-32 1.45,
                    floyd-warshall 1.38, array-get-1k 1.38, ki-string-cons 1.33, ...)
  ok on one side only: 0
```

**R-12: GO** (`compare.py rules --peak-tls=20261216-171317-tls-probe`: suite geomean 1.0392 >=
1.03, same `ok` set; self-build not measured). The margin is 0.9 % above the bar, under the 1.3 %
session noise of the Xeon's suite history; 12's step 0 decides on its own day's session (M13).

**Not run (need a bootstrap of the current tree; open decision 9):** step 9.4 (the compiler rows,
`eco-make`, and `predict` on the compiler) and step 9.5 (the TLS self-build; on this machine also
`local-dev/bench-history/bin/selfbuild.sh`, which does not exist here). For information only,
`compare.py predict --startup=20261216-170241-baseline-work` on Bench (8 threads): `bench/ep1`
lazy/eager >= 0.39 (dev) and >= 0.16 (optimized); `bench/bt` >= 0.98 / 0.84; `bench/ep` >= 0.99 /
0.85; all far inside LZ-L's 1.10 x + 0.25 s, as D-8 expected for Bench.

## As built (2026-12-16)

Implemented on a different machine from the one this plan was written on, which changes some
steps. Everything below is in `local-dev/` (git-ignored) unless it names a plan file.

1. **Machine.** This container runs on a 12th Gen Intel Core i5-12600H (12 cores, one thread per
   core, KVM guest, 29.4 GiB RAM, 2 GiB swap), not on `devbox-xeon6` (Xeon 6521P, 24 cores). The
   machine folder is therefore `devbox-i5-12600h` (`machine-name`), and its `machine.json` was
   written from `lscpu`, `/proc/meminfo` and `/etc/os-release`: the file step 1 copies
   (`local-dev/bench-history/suite/devbox-xeon6/machine.json`) is not on this disk. `aot` lowers
   with 12 workers here, so T-05's lowering arm needs `--eco-run-flags=--jit-threads=12` on this
   machine (D-3's "24 here" is the Xeon's). No number of this history may be compared with the
   Xeon's histories.
2. **The other histories are absent on this disk.** `local-dev/bench-history/` (with
   `bin/selfbuild.sh`, its README and its sessions), `local-dev/bench-dev-history/` and
   `local-dev/bench-eco-wrap.sh` do not exist here. Consequences:
   - `local-dev/bench-dev-history/bin/dev-native-flags.sh` was re-created with the one line the
     plan quotes, `DEV_NATIVE_FLAGS="-O=0"` (dev mode's `native.optLevel` 0, `Config.elm`), because
     `startup.py` reads it for dev mode;
   - `local-dev/bench-eco-wrap.sh` was re-created (native output only: Stage 1 front end with the
     tree's `guida.js`, `--optimize` passed through, `--local-package` eco/system and
     eco/experimental, then `eco-boot-native <mlir> -o <exe>` at its defaults), as
     `plans/eco-span-01-core-and-bf-migration.md` records it was once before; `peak.sh` (`aot`) and
     `aot-notls-wrap.sh` call it;
   - **step 7 not done:** `selfbuild.sh` does not exist, so its `SELFBUILD_OUT` and first-session
     edits could not be made; `tls-selfbuild.sh` is installed (and passes `bash -n`) but cannot run
     until `selfbuild.sh` exists here, and needs a bootstrap anyway (9.5);
   - **step 8 not done:** the two README files to cross-reference do not exist;
   - `compare.py`'s `--selfbuild-base` reads `../bench-history/selfbuild/<machine>/selfbuild.csv`,
     absent here, so R-12's self-build arm stays `not evaluated` on this machine.
3. **Fix: `out_sha256` hashed the runtime's exit statistics.** The `build` preset's runtime prints
   its GC statistics on stdout at exit (`GCStats.cpp:975`, `"\n=== GC Statistics ==="`), and they
   hold CPU times (`process cpu 0.007 s`), so two runs of the same program had different digests
   (seen in the step-3 smoke session: `hello/run` optimized `aot` 2c98… against `aot-serial`
   a6a6…). SP-1 (a) would then fail every policy as a "bug". `startup.py` gains
   `program_stdout(out)` (stdout up to `EXIT_STATS`) and hashes that; `selftest.py` part 1 gained
   the check "program stdout drops the runtime's exit statistics" (failed before the fix, passes
   after). Bench's stdout still holds its times: 06's `out_filter` is still needed.
4. **Fix: the first front-end run was not package-warm.** D-3 says each timed front-end run has
   "packages warm (`~/.eco`)", but nothing made them warm: in the first smoke session Hello's dev
   front end took 6.95 s (a registry update and dependency verification) against 0.99 s for the
   optimized mode right after, and since the first run was over 2 s it was not repeated. `startup.py`
   now runs the front end once untimed (`<key>.fe.warm`, own build dir, wiped) before the timed runs.
5. **Step 0:** the two Dockerfile lines already read `-DLLVM_ENABLE_ASSERTIONS=OFF`
   (`docker/llvm-debian.Dockerfile:58`, `docker/llvm-alpine.Dockerfile:86`); the rebuild has not
   happened: `/opt/llvm-mlir/bin/llvm-config --assertion-mode` prints `ON` on 2026-12-16, so every
   row of this history says `llvm_assertions` `ON`.
6. **The build tree was stale, and the first sessions were withdrawn.** `build/` had been built on
   2026-12-15 from an older tree: its Stage 1 `guida.js` had no `Config.devDefaults`, so dev and
   optimized mode gave byte-identical MLIR (Hello `1511963c…`, Bench `db005f3f…`), and at -O0
   `eco-boot-native` did not run EcoSplit (no `ECO_MLIR_SPLIT_OWNERS` file, so the dev
   `aot-profile` rows were `not-split`). The sessions `20261216-163624-baseline` and
   `20261216-164146-baseline-work` recorded on it were moved out of the history (to
   `/tmp/ecorun/01/stale-build/`, with their index rows), and a `tls-probe` peak session was
   stopped before it recorded anything. `cmake --build build` (the plain build, no gate) then
   failed in `SpanToLLVM.cpp` (`no member named 'StringAsciiUnitOp'`): the tablegen output had
   moved to `build/runtime/src/codegen/dialect/include/eco/`, and the stale copies of 2026-12-15
   in `build/runtime/src/codegen/include/eco/Eco*.inc` came first on the include path. Moving
   those stale generated files aside (`/tmp/ecorun/01/stale-inc/`; `EcoBootConfig.h` stays) let
   the build finish, and every session of "Results" was recorded on that build.
7. **Step 4 (calibration):** `LONG_SIZES` binary-trees 375,000 (39.69 s) and expr-parser 50,000
   (40.16 s), from 330,000 in 35.17 s and 56,000 in 45.14 s, on the `aot` executable of an
   optimized Bench MLIR made by the stale build of item 6 (`db005f3f8d6ec707`). On the current
   build the `baseline-work` session's optimized `aot` rows ran them in 38.65 s and 38.19 s,
   inside 32-48 s, so the sizes were kept. Appendix B.2 and B.11 hold the installed text.
8. **Scratch:** the checks of steps 3 and 5 used `/tmp/ecorun/01/hist` instead of
   `/tmp/eco-run-hist-check` (the series' scratch rule).
9. **Per-row load.** The rows' `load_1m` reaches 2-3 during Bench sessions: it is the session's own
   12-worker `eco-boot-native` lowering, not another job (the start load was under 0.8 and nothing
   else ran).

## Tests

No product code, so no test target. The scripts are checked by:

| check | command | asserts |
|---|---|---|
| self-test | `bin/selftest.py` (step 3) | `report` maps all 21 reserved rows, computes the shares and unit work, flags a missing row, a misspelt `eco-run: ` row, an eager run that reports lazy, lowers after `main` or speculates, ignores indented sub-phases such as `  JIT link (RuntimeDyld)`, and is lenient for AOT reports; `unit_log` on 05's format with 06's additions; the timeline and profile parsers; and every verdict listed in step 6 (SP-1 to SP-4 and `pauses` included), exit statuses included |
| start-up smoke | step 3, check 2 | 6 rows, statuses `ok`/`compile-only`, CSV, tarball and index row in the scratch history, the tree's `eco-stuff` unchanged |
| work probe and profile | step 3, check 3 | `ok` rows; `samples` > 0; shares in [0, 1] |
| peak smoke | step 5 | 4 rows, equal MLIR hashes, the `eco_bump_state` counts, `examples/benchmarks/build/` untouched |
| negative: environment | `ECO_HEAP_CONFIG=x startup.py --hist=$S --programs=hello x`; `ECO_RUN_CACHE=0 peak.sh --hist=$S --engines=aot x`; `ECO_JIT_EAGER=1 startup.py --hist=$S --programs=hello x`; `ECO_RUN_SPECULATE=plan startup.py --hist=$S --programs=hello x` | each exits 2 with "unset these first ...", records nothing |
| negative: load | `startup.py --hist=$S x` at load above 1.0 without `--force` | exits 1, records nothing |
| negative: engine | `peak.sh --hist=$S --engines=aot,eco-run x` without `ECO_RUN` | exits 2 "needs ECO_RUN" before running `aot` |
| negative: missing binary | `startup.py --hist=$S --engines=eco-make x` without a bootstrap; `startup.py --hist=$S --engines=eco-run-eager x` without `eco-run`; `startup.py --hist=$S --engines=ecoc-lazy x` before 05 | exit 2 naming the binary (for `ecoc-lazy`: "needs ecoc -jit-arg") |
| negative: unit cap | `startup.py --hist=$S --unit-max-ops=x x` | exit 2 "--unit-max-ops needs a number" |
| negative: probes | `startup.py --hist=$S --probes=bench/bt x` before step 4; `--probes=nope` | exit 2 ("not calibrated"; "unknown probe") |
| negative: lock | `flock $S/.session.lock sleep 30 &` then `startup.py --hist=$S --force x` | exits 1 "another session" |
| assertion mode | step 2; `selftest.py` | `ON`/`OFF` or exit 2; mixed sessions refused with exit 1 |

Existing suites are unaffected; no gate runs. Each check runs once with its output in a file under
`/tmp/`, as CLAUDE.md asks.

## Acceptance criteria

- [ ] `local-dev/bench-run-history/` has the layout of D-1, the READMEs of Appendix A and the
      scripts of Appendix B, executable.
- [ ] Step 0's check printed `OFF` before step 9, or step 9's rows say `ON` and "Results" says the
      rebuild of M31 U4 had not happened.
- [ ] `selftest.py` exits 0; the checks of steps 2-7 and the negative checks pass.
- [ ] `LONG_SIZES` is calibrated (step 4) and recorded in "Results" and Appendix B.2.
- [ ] Every start-up and peak row and every index row has `llvm_assertions`; `assertions.csv`
      holds both self-build sessions of step 9.5.
- [ ] `selfbuild.sh` honours `SELFBUILD_OUT` and survives a first session; its default is unchanged.
- [ ] Sessions `baseline` (short probes; Hello and Bench, both modes; `aot`, `aot-serial`,
      `ecoc-jit`) and `baseline-work` (Bench's work probes; `aot`, `aot-profile`) are recorded,
      every row `ok` or `compile-only`.
- [ ] The peak session `tls-probe` is recorded and R-12's verdict or `not evaluated` is in
      "Results".
- [ ] Either the compiler rows, `predict`'s output and the TLS self-build are recorded, or the plan
      is `partial` with that as `remaining`.
- [ ] No `eco-run` or `ecoc-lazy`/`ecoc-eager` engine ran (none exists yet); nothing in the
      harness requires one.
- [ ] Step 11: front matter and the index row updated. Step 12: `/work/commit.txt` holds the
      message, with no attribution trailer.

## Invariants and documentation

- No codegen, runtime or representation code changes, so no row of `design_docs/invariants.csv`
  constrains this work and none is added (contract section 5 assigns this plan no id). The harness
  relies on, and does not change: HEAP_034 (the inline bump path whose TLS form `aot-notls` turns
  off) and the `allowTls` rule of `EcoBackend.cpp` described above.
- Documentation: the four READMEs of Appendix A; step 8's cross-references; this plan's "Results".
  `examples/benchmarks/README.md` is not changed (`run.mjs` is not changed).

## Risks and fallbacks

| risk | shows as | what to do |
|---|---|---|
| LZ-L fails on the compiler's work probes (D-8) | `compare.py rules` LZ-L FAIL in 07's session | not a harness problem: 06's policy and thread cap (SP-1, SP-2 on the compiler) are the levers; `compare.py pauses` gives the pause profile; the verdict goes to the master |
| SP-1 (a) fails on the compiler although behaviour is equal | `out_sha256` differs between the `off` and a policy session (for example a compiler message that names a time) | look at the two rows' raw `.out` files and the output MLIR in the tarballs; if the difference is not behaviour, hash only the output file for that probe (a `Probe` field) and say so in the plan |
| The unit log's format moves (05, 06) | `ecoc-*` rows `phase-contract:...` or columns empty | Design 18's extension rule keeps old readers working; a renamed column is a defect of the engine plan, fixed there |
| `aot-profile` misses lowered-but-cold functions | `sampled_ops_share` lower than the lazy `ops_share_exit` | intended: it is a lower bound; `predict` says so; 07's session gives the real share |
| `perf` cannot resolve the executable's symbols (stripped, or a `perf`/kernel mismatch) | `samples` 0, status `no-samples` | drop `aot-profile` from that session and say so; the rules read it only for information |
| Stage 1's front-end time is not the native front end's | `fe_s`, `ttfo_s`, `total_s` dominated by node | compare `fe_s` only within one `fe_tool`; rules never read `fe_s` |
| `eco-run` uses glibc malloc, `eco-boot-native` jemalloc (M17) | B-07 (1) or T-05's lowering arm fail although the work is the same | B-07 allows 1.5 x; 07 records the allocator with B-07; a change is the user's open decision in the index |
| A workload crashes or prints no JSON under `eco-run` | `run.mjs` exits 2; `peak.sh` records nothing for that engine | a bug for the parity gate (10); rerun without it only to get the other numbers, said in the label; no rule passes on such a session |
| `compiler/self` needs too much memory beside other agents | status `skipped-memory` (12 GiB checked at its start) | run it alone on an idle machine; LZ-L is `not evaluated` until it runs |
| The calibrated 40 s grows at -O0 | dev `bench/bt` about 90 s | accepted (dev is 2.2 x slower); the sizes are set once, at -O2 |
| `ecoc-jit` on the compiler needs too much memory | out of memory on 15 GB shared | only with `--compiler-ecoc` and 10 GiB available, else `skipped-memory` |
| The machine is shared by other agents | load above 1.0; noisy rows | the load check; `load_1m` per row; repeat a session only if its rows' load was above 2 |
| Build dirs leak after a crash | a `/tmp/eco-startup.*` or `/tmp/eco-peak.*` folder, or `probe-*`/`bench-run-*` under `build/compiler/build-kernel/eco-stuff/*/` | safe to delete by hand |
| The `ECO_` refusal pattern misses a new variable | a session measures non-default settings | the pattern is in `startup.py` (`LEAK`) and `peak.sh` (`leak`); extend both |
| An `eco-run` report row drifts from the contract | rows with status `phase-contract:...`; the session exits 1 | fix the name in the engine (the contract wins), not in the harness |
| Sessions of both LLVM assertion modes in the history | `compare.py` exits 1 "LLVM assertion modes differ" | intended (D-9); take a new baseline on the rebuilt LLVM |
| A build tree configured before the rebuild is reused | link errors naming `EnableABIBreakingChecks` | delete the build trees after step 0 |

## Contract changes

Changes to the index and the contract that this plan makes or needs (the master edits the index):

1. **The lowering report** (index 3.2, M12, contract rows 07 and 15): printed once at exit, both on
   `main`'s return and on the guest's `exit(n)`, not for a failure before `main`, a 125 after it
   or a crash; title `eco-run lowering stats`. Agreed with 07's rewrite.
2. **Report names** (index 3.5 should list them): top-level `JIT unit plan` (new, optional); the
   21 `eco-run: ` rows of "The lowering report" item 4 (M35m): 07's ten, this plan's six
   (`eco-run: ops`, `eco-run: ops lowered before main`, `eco-run: ops lowered after main`,
   `eco-run: lazy pauses before main`, `eco-run: compile threads`, `eco-run: lazy`; the last two
   replace, for the harness, 07's `--verbose` mode lines) and 06's five (`eco-run: speculation`,
   `eco-run: speculative units lowered`, `eco-run: speculative units used`, `eco-run: speculative
   units unused`, `eco-run: speculation exit wait`). The timeline mark `lazy pause`. Counts go in
   the `calls` column (07's `recordTotal`), so there is no new CSV section.
3. **The strict reading changes**: the earlier `CONTRACT_SUSPECT` word test is withdrawn (07
   noted it would have flagged its own rows); instead every `eco-run: ` row is required and a
   misspelt one is an error. Backend phase names are free.
4. **B-07 is re-defined** (contract row 07): M14's bound is replaced by D-7's two-part bound, which
   includes item 3 of 07's withdrawn proposal; its items 1 and 2 became LZ-S (M35a).
5. **New rules LZ-S and LZ-L** (the series' central claim), D-7; **R-14a withdrawn** for 06's
   SP-1 to SP-4, which this plan records and evaluates (`compare.py rules --sp-*` for any program:
   Bench and Hello in 06's step 9, the compiler in 07; SP-4 filled by 06's step 8) without
   changing their numbers (M35a, M35l, M35r); **R-14b** kept as
   information for 14, whose R-14A-dev and R-14A-opt decide. Index 3.5 should list `compare.py
   pauses` and the options `--lazy-engine`, `--eager-engine`, `--sp-off`, `--sp-plan`,
   `--sp-refs`, `--sp-threads`.
6. **T-05's lowering arm** now compares eager `eco-run` (to `main` minus runtime start) with
   `aot`'s whole lowering wall at the same thread count; `--jit-threads` takes 0..256 (M35f), so it
   can.
7. **Engines and probes** (index 3.5): engines `eco-run-eager`, `aot-profile`, `eco-run-cli`, and
   the developer tools `ecoc-lazy` and `ecoc-eager` (M35i; read from 05's unit log); the option
   `startup.py --unit-max-ops`; the index column `unit_max_ops`; the row column `out_sha256`;
   probe classes `short`, `work-small`, `work-large` and the nine probes of D-2.
8. **Contract 3.7** (peak RSS on the compiler at -O0 and -O2, lazy and `--eager`): measured by
   the `compiler/version` and `compiler/self` rows of both modes; printed by T-05 as information,
   with no bar (the contract gives none).
9. **SP rules: one tool** (M35r). `compare.py rules --sp-off/--sp-plan[/--sp-refs]/--sp-threads`
   evaluates 06's SP-1 to SP-3 for every program in the sessions it is given, with 06's probe sets
   (Design 11) and the engine pair of `--lazy-engine`/`--eager-engine`; 06's step 8 adds SP-4 and
   the `Probe` field `out_filter`. 07 step 5.1 calls it on the compiler; 06 adds no script of its
   own and no probe. SP-1's long side is LZ-L on
   `compiler/self` only (`compiler/make-hello` reported), as M35r settles.

## Open questions for the master

1. **One history folder with `mode` in the key?** (a) one folder, `mode` a key column,
   `compare.py` never crossing modes; (b) a fourth folder for dev-mode `eco run`. Recommendation
   (a); the plan assumes it.
2. **The compiler rows, `predict` and the TLS self-build need a bootstrap**
   (`build/compiler/build-kernel/bin/` is empty today). Recommendation: take them at the next
   bootstrap the user runs (step 9.4/9.5, `partial` otherwise). Consequence: without a bootstrap
   R-12 can come out GO but not NO-GO, and D-8's risk stays a prediction. The index carries this as
   open decision 9 for the user.
3. **The LZ bars are product judgements.** LZ-S: 0.60 / 0.40 (compiler), 0.80 (Bench), 1.10
   (Hello). LZ-L: 1.10 x eager + 0.25 s (07's 1.25 x is withdrawn, M35a). Recommendation: these
   values; the user may prefer others.
4. **Closed (M34 U9):** LZ-L's risk on compiler-sized work (D-8) is answered by sub-plan 06's
   speculation, and LZ-L is gated in 06 (M35a). `predict` at the first bootstrap still shows the
   on-demand-only case.
5. **Closed (M35r):** the SP rules on the compiler are `compare.py rules --sp-*` (Contract changes
   item 9).

---

## Appendix A: README texts

### A.1 `local-dev/bench-run-history/README.md`

```markdown
# eco-run benchmark history

The history of `eco run` and its lazy JIT (plans/eco-run-jit.md; method in
plans/eco-run-jit-01-baselines.md). It sits beside `../bench-history/` (optimized builds) and
`../bench-dev-history/` (dev-mode builds) and follows their conventions: one folder per kind, one
per machine inside, `machine-name` or `ECO_BENCH_MACHINE`, run ids `YYYYMMDD-HHMMSS-<label>`, one
CSV per session plus a `runs.csv` index, raw logs kept.

| Folder | What is measured | Results |
|---|---|---|
| `startup/` | Hello, Bench and the compiler, dev and optimized mode, short probes (print and exit) and work probes (real work): time to `main`, to first output and to exit, lowered share, lazy pauses, peak RSS, per engine (AOT split, serial and profiled; eco-run lazy and `--eager`) | `startup/<machine>/<run-id>.csv`: one row per program, probe, mode and engine |
| `peak/` | the compute benchmarks run through several engines: JIT code against AOT code | `peak/<machine>/<run-id>.csv`: one row per engine and workload |
| `tls-selfbuild/` | the compiler, lowered without the TLS fast paths, compiling itself | `tls-selfbuild/<machine>/selfbuild.csv`, as `../bench-history/selfbuild/` |

**Modes are never compared with each other.** A start-up session holds both modes on purpose
(`eco run` defaults to dev mode, benchmarks use optimized mode), so `mode` is part of every row's
key; `bin/compare.py` compares only rows of the same program, probe, mode and engine.

**LLVM assertion modes are never compared with each other** (plan D-9, master ruling M31 U4).
Every row records `llvm_assertions` (`ON` or `OFF`, from `bin/llvm-assertions.sh`), and
`bin/compare.py` refuses sessions of different modes.

**Decision rules.** `bin/compare.py rules` evaluates B-07, T-05, R-12, LZ-S, LZ-L, R-14b
(information for sub-plan 14) and sub-plan 06's SP-1 to SP-4 (D-7; SP-4 once 06 has landed) from
the sessions named on its command line, for the compiler and for Bench alike. A rule with a missing input
says `not evaluated`; a comparison whose two engines do not have the same `ok` workloads FAILS.
`bin/compare.py predict` shows what AOT rows predict for the lazy engine (D-8);
`bin/compare.py pauses <run-id>` prints a session's lazy pause profile.

**Run one session at a time** (the scripts lock `.session.lock`), on an idle machine, never beside
a run of the other histories, a build or a test. **`local-dev/` is git-ignored,** so this history
lives only on this disk; the scripts' text is kept in the plan.

| Script | What it does |
|---|---|
| `bin/startup.py <label>` | one start-up session |
| `bin/peak.sh <label>` | one peak session |
| `bin/tls-selfbuild.sh <label>` | one TLS self-build session (needs a bootstrap) |
| `bin/compare.py` | `startup`, `peak`, `rules` and `predict` |
| `bin/selftest.py` | checks `startup.py` and `compare.py` on synthetic data |
| `bin/tree-hash.sh` | the source-tree hash recorded in each index |
| `bin/llvm-assertions.sh` | the LLVM assertion mode, `ON` or `OFF` |
| `bin/eco-run-wrap.sh`, `bin/aot-notls-wrap.sh` | `ECO` wrappers for `run.mjs` |
| `bin/peak-to-csv.py` | `results.json` into a peak session's CSV |
| `bin/jit-core.txt` | the 26-workload set and its categories |
```

### A.2 `startup/README.md`

```markdown
# Start-up history

One session = `bin/startup.py [--probes ...] <label>`: for each program (`hello`, `bench`, and
`compiler` when a bootstrap left `build/compiler/build-kernel/bin/eco`) and each mode (`dev`,
`optimized`), the program's MLIR is made once, then every engine runs that same file on each
probe of its classes.

Probes (plan D-2): short `hello/run`, `bench/list`, `compiler/version`, `compiler/help` (the
default); work-small `bench/ep1`, `compiler/make-hello`; work-large `bench/bt`, `bench/ep` (about
40 s each, sizes in `LONG_SIZES`), `compiler/self` (needs 12 GiB available). `--probes work` or
`all` adds them.

- `aot`: `eco-boot-native` (dev mode: `../../bench-dev-history/bin/dev-native-flags.sh`) with
  `ECO_LOWERING_STATS_CSV`, then the executable on every probe;
- `aot-serial`: the same with `--split-codegen=1`: the serial cost of lowering everything; short
  probes;
- `aot-profile`: the same build with `ECO_MLIR_SPLIT_OWNERS`, then each work probe once under
  `sudo -n perf record --all-user`: `program_share` and `sampled_ops_share`; timings perturbed;
- `eco-make`: the native `eco make` to an executable (bootstrap only); short probes;
- `ecoc-jit`: `ecoc -emit=jit`, the pre-series JIT, recorded once as history (`compile-only`);
- `eco-run`: `eco-run --report-lowering` (sub-plan 07 onward; `ECO_RUN`, `--eco-run`, or
  `build/runtime/src/codegen/eco-run`): the lazy engine. Cold: eco-run has no default cache. With
  `--eco-run-flags=--cache-dir=<fresh /tmp dir>` one untimed run fills the cache first (warm);
- `eco-run-eager`: the same with `--eager`;
- `eco-run-cli`: the native `eco run`, end to end, cold (sub-plan 09 onward, `--engines` only);
- `ecoc-lazy`, `ecoc-eager`: `ecoc -emit=jit -jit-arg=...` on sub-plan 05's engine, lazy and
  eager, columns from its unit log (`ECO_RUN_UNIT_LOG`); developer tools, `--engines` only.

First output is the moment the probe's stream first contains its expected text. Commands that take
under 2 s run 5 times (median). Each binary is exec'd once untimed first. The example projects are
copied to /tmp; the front end gets a fresh `--builddir` per run (project cold, packages warm); the
compiler's MLIR is the bootstrap's (optimized) or made untimed (dev). `--pause-timeline` records
every lazy pause (`raw/<tag>.pauses.csv`) and perturbs the timings: no rule reads such a session
(`bin/compare.py pauses` prints its profile). `--unit-max-ops N` sets `ECO_JIT_UNIT_MAX_OPS` for
the JIT engines; no rule reads such a session either.

**Columns** of `<run-id>.csv`: plan D-4; the eco-run columns come from the lowering report the
plan defines ("The lowering report"). An eco-run row whose report breaks that contract has status
`phase-contract:...`; a lazy row that ran eager has status `lazy-off`. Compare `fe_s` only within
one `fe_tool`.

**Compare** two sessions: `bin/compare.py startup <old-run-id> <new-run-id>`.
```

### A.3 `peak/README.md`

```markdown
# Peak history

One session = `bin/peak.sh [--set jit-core|all|FILE] [--engines E,...] [--cache] <label>`:
`run.mjs` of `examples/benchmarks`, copied to /tmp, run at the native sizes with `--skip-elm
--skip-js --warmup 1 --runs 5`, once per engine. Each workload runs in a fresh process; its
warm-up run takes the JIT's lazy pauses, so the timed runs measure the lowered code.

| engine | the program |
|---|---|
| `aot` | `local-dev/bench-eco-wrap.sh`: as the suite history |
| `aot-notls` | the same, lowered with `ECO_INLINE_BUMP_STATE=0 ECO_TLS_ROOT_STACK=0`: the JIT's code form until sub-plan 12; checked to contain >= 1,000 calls to `eco_bump_state` |
| `eco-run` | the same optimized MLIR through `eco-run` (`ECO_RUN`), eco-run's defaults (lazy) |
| `eco-run-eager` | the same with `--eager` |
| `eco-run-dev-O0`, `eco-run-dev-O2` | dev mode's MLIR through `eco-run -O0` / `-O2`, compared only with each other |

Every eco-run process runs the MLIR pipeline again, and `eco-run-eager` lowers everything, so use
`--set jit-core` (`bin/jit-core.txt`) with eco-run engines and `--set all` with AOT engines only,
unless `--cache` (sub-plan 13 on) gives each eco-run engine a cache directory.

Measure each engine once. A later session that changes only the JIT runs `--engines eco-run` and
compares with an earlier session's AOT rows: `bin/compare.py peak <new> eco-run aot
--base-run <old>` (it notes when the tree hashes differ). A comparison whose engines do not have
the same `ok` workloads FAILS. `peak_mib` of an eco-run row includes the JIT and the MLIR module.
```

### A.4 `tls-selfbuild/README.md`

```markdown
# TLS self-build history

`bin/tls-selfbuild.sh <label>` runs `../../bench-history/bin/selfbuild.sh --no-build` with
`ECO_INLINE_BUMP_STATE=0 ECO_TLS_ROOT_STACK=0` (the candidate compiler is lowered without the TLS
fast paths) and `SELFBUILD_OUT` pointing here. Columns as `../../bench-history/selfbuild/`. Its
baseline is the self-build history's session of the same tree, taken just before with
`selfbuild.sh --no-build`. Needs a bootstrap of the current tree. Used by rule R-12
(plans/eco-run-jit-01-baselines.md; master ruling M13).
```

## Appendix B: scripts

Each script is given whole. B.2, B.7, B.8 and B.11 are new or rewritten for the lazy engine and
were checked on 2026-12-15 (`python3 -m py_compile`, `bash -n`, and `selftest.py`, which passed);
B.1, B.3-B.6, B.9 and B.10 are unchanged from the plan's first version. B.2, B.8 and B.11 were
changed again in the reconciliation round (21 report rows; `unit_log` and the `ecoc-*` engines;
`--unit-max-ops`; `out_sha256`; `--lazy-engine`/`--eager-engine`; SP-1 to SP-3 as 06 Design 11
defines them for any program, and the SP-4 stub; `pauses` in place of R-14a) and checked again the
same day: `py_compile` and `selftest.py`, both parts ok,
with its temporary folder moved to a scratch folder for the run.

### B.1 `bin/tree-hash.sh`

```bash
#!/bin/bash
# tree-hash.sh: prints the sha256 (first 16 hex digits) of the source trees that decide what the
# eco-run history measures, since git does not run in the container: every file under the listed
# directories (build output, caches and dependencies pruned), hashed one by one in sorted path order,
# then the list of "<sha256>  <path>" lines hashed again. Two trees with the same hash have the same
# sources; the converse does not hold for files outside the list (the build configuration, LLVM).
set -euo pipefail
cd /work
find compiler/src compiler/scripts runtime/src elm-kernel eco-kernel system-kernel \
     experimental-kernel examples/benchmarks/src examples/system/src \
     \( -name eco-stuff -o -name elm-stuff -o -name node_modules -o -name build \) -prune \
     -o -type f -print0 \
  | sort -z | xargs -0 sha256sum | sha256sum | cut -c1-16
```

### B.2 `bin/startup.py`

```python
#!/usr/bin/env python3
"""startup.py: one start-up session of the eco-run history (startup/README.md).

usage: startup.py [--force] [--programs P,..] [--probes Q,..] [--modes M,..] [--engines E,..]
                  [--fe stage1|eco] [--eco-run PATH] [--eco-run-flags FLAGS] [--unit-max-ops N]
                  [--compiler-ecoc] [--pause-timeline] [--keep] [--hist DIR] <label>
Every option that takes a value accepts both `--name value` and `--name=value`.

For each program and mode it makes the program's MLIR once with the front end (timed), then runs
every engine on that same MLIR: it times the lowering where an engine has one, phase by phase
where the engine reports phases, and runs each probe, timing the process's start to its first
output and to its exit. It writes ONE CSV per session, startup/<machine>/<run-id>.csv (one row per
program, probe, mode and engine), appends one row to startup/<machine>/runs.csv, and archives
every command's output in startup/<machine>/raw/<run-id>.tar.gz.

  programs  hello, bench, compiler (compiler only when the bootstrap left bin/eco)
  probes    <program>/<probe> or a class: short (default), work-small, work-large, work, all
            short       hello/run, bench/list, compiler/version, compiler/help: print and exit
            work-small  bench/ep1 (one expr-parser run at its default size),
                        compiler/make-hello (the compiler makes Hello)
            work-large  bench/bt, bench/ep (one Bench workload for about 40 s each; sizes in
                        LONG_SIZES, calibrated once), compiler/self (the compiler makes itself;
                        needs 12 GiB available)
  modes     dev, optimized
  engines   aot          eco-boot-native lowers and links an executable (EcoSplit, as eco make);
                         the executable runs every probe
            aot-serial   the same with --split-codegen=1: the serial lowering cost of the whole
                         program; short probes only
            aot-profile  eco-boot-native with ECO_MLIR_SPLIT_OWNERS (untimed), then each work probe
                         once under `sudo -n perf record --all-user`: the share of user-space samples
                         in program code, and of program ops sampled. Its timings are perturbed and
                         read by no rule
            eco-make     native `eco make` to an executable (fused), then the short probes
            ecoc-jit     ecoc -emit=jit: history of the pre-series JIT only (baseline session); it
                         cannot resolve the eco/system kernels and stops (status compile-only)
            eco-run      eco-run --report-lowering <mlir> -- <probe>: the lazy engine (sub-plan 07
                         onward). Cold: eco-run has no default cache. With --cache-dir=<fresh dir
                         under /tmp> in --eco-run-flags (sub-plan 13 on) one untimed run fills the
                         cache first, so the row is a warm start
            eco-run-eager  the same with --eager: every unit lowered and linked before main
            eco-run-cli  native `eco run` end to end (sub-plan 09 onward); short probes; its build
                         dir, and the JIT cache under it, is wiped before each run: a cold start
            ecoc-lazy    developer tool (sub-plan 05 onward; master ruling M35i): ecoc <mlir>
                         -emit=jit [-opt] -jit-arg=<arg>... with ECO_RUNNER_FLAGS=<level> and
                         ECO_RUN_UNIT_LOG; its columns come from the unit log (plan 05 Design 18),
                         not from a lowering report
            ecoc-eager   the same with --eager in ECO_RUNNER_FLAGS
Default engines: aot and aot-serial, plus eco-make, eco-run and eco-run-eager when their binaries
exist. aot-profile, ecoc-jit, eco-run-cli, ecoc-lazy and ecoc-eager run only when named.
  --eco-run-flags   options for the eco-run engines; the ecoc engines get those of them that
                    ECO_RUNNER_FLAGS accepts (-O<n>, --jit-threads=<n>, --speculate=<p>)
  --unit-max-ops N  ECO_JIT_UNIT_MAX_OPS=N for the eco-run and ecoc engines (0: one function per
                    unit). Not the default, so no rule reads such a session
  --pause-timeline  eco-run engines run with ECO_LOWERING_TIMELINE=1: every lazy pause's begin and
                    end go to raw/<tag>.pauses.csv and give the columns pause_hist,
                    pauses_pre_output and pause_pre_output_s. The writes perturb the timings: no
                    rule reads such a session; `compare.py pauses <run-id>` prints its profile.
                    (The ecoc engines get the same columns from the unit log, unperturbed.)
"""
import collections, csv, datetime, fcntl, glob, hashlib, os, re, selectors, shutil, statistics
import subprocess, sys, tarfile, tempfile, time

ROOT = "/work"
HIST_DEFAULT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
BIN = os.path.dirname(os.path.abspath(__file__))
BACKEND = f"{ROOT}/build/runtime/src/codegen/eco-boot-native"
ECOC = f"{ROOT}/build/runtime/src/codegen/ecoc"
ECO_NATIVE = f"{ROOT}/build/compiler/build-kernel/bin/eco"
COMPILER_OPT_MLIR = f"{ROOT}/build/compiler/build-kernel/bin/eco-compiler-boot.mlir"
GUIDA = f"{ROOT}/build/compiler/build-xhr/bin/guida.js"
STAGE1 = ["node", f"{ROOT}/compiler/bin/index.js"]
DEV_FLAGS_FILE = f"{ROOT}/local-dev/bench-dev-history/bin/dev-native-flags.sh"
ECO_RUN_DEFAULT = f"{ROOT}/build/runtime/src/codegen/eco-run"   # sub-plan 07's build-tree path
LLVM_ASSERTIONS = os.path.join(BIN, "llvm-assertions.sh")        # D-9
SYS = f"eco/system={ROOT}/system-kernel"
EXP = f"eco/experimental={ROOT}/experimental-kernel"
PROGRAMS = {
    # name: project dir (copied to /tmp, except the compiler's), source, front-end extra flags
    "hello": (f"{ROOT}/examples/system", "src/Hello.elm", ["--local-package", SYS]),
    "bench": (f"{ROOT}/examples/benchmarks", "src/Bench.elm", ["--local-package", SYS, "--local-package", EXP]),
    "compiler": (f"{ROOT}/build/compiler/build-kernel", f"{ROOT}/compiler/src/Terminal/Main.elm",
                 ["--kernel-package", "eco/compiler", "--local-package", f"eco/kernel={ROOT}/eco-kernel"]),
}
# Bench sizes of the two long probes: about 40 s each on the aot executable of optimized mode.
# Set once by the plan's step 4 (calibration); 0 = not calibrated, and the probe refuses to run.
# Calibrated 2026-12-16 on devbox-i5-12600h (LLVM assertions ON): 39.69 s and 40.16 s.
LONG_SIZES = {"binary-trees": 375000, "expr-parser": 50000}
# A probe: its class; its arguments ("{tmp}" = the session folder, "{bd}" = a build-dir name wiped
# before every run); the bytes whose first appearance on `stream` (out or err) is the first output
# (None: the stream's first byte); where it runs (None = the session folder, "hello-project" = the
# session's copy of examples/system, "compiler-project" = build/compiler/build-kernel); a file it
# must create (deleted before every run; with a check the row is ok iff the probe exits 0 and the
# file exists); the MemAvailable (GiB) a run needs when it starts, else skipped-memory.
Probe = collections.namedtuple("Probe", "cls args expect stream where check min_gib")
PROBES = {
    ("hello", "run"): Probe("short", [], b"Hello World!", "out", None, None, 0),
    ("bench", "list"): Probe("short", ["--list"], b"fib", "out", None, None, 0),
    ("bench", "ep1"): Probe("work-small", ["expr-parser", "--warmup", "0", "--runs", "1"], b"expr-parser",
                            "out", None, None, 0),
    ("bench", "bt"): Probe("work-large", [f"binary-trees={LONG_SIZES['binary-trees']}", "--warmup", "0", "--runs", "1"],
                           b"binary-trees", "out", None, None, 0),
    ("bench", "ep"): Probe("work-large", [f"expr-parser={LONG_SIZES['expr-parser']}", "--warmup", "0", "--runs", "1"],
                           b"expr-parser", "out", None, None, 0),
    ("compiler", "version"): Probe("short", ["--version"], b".", "out", None, None, 0),
    ("compiler", "help"): Probe("short", ["--help"], b"Hi,", "err", None, None, 0),
    ("compiler", "make-hello"): Probe("work-small", ["make", "--optimize", "src/Hello.elm", "--builddir={bd}",
                                                     "--output={tmp}/cm.mlir", "--local-package", SYS],
                                      None, "out", "hello-project", "{tmp}/cm.mlir", 0),
    ("compiler", "self"): Probe("work-large", ["make", "--optimize", "--kernel-package", "eco/compiler",
                                               "--local-package", f"eco/kernel={ROOT}/eco-kernel",
                                               "--builddir={bd}", "--output={tmp}/self.mlir",
                                               f"{ROOT}/compiler/src/Terminal/Main.elm"],
                                None, "out", "compiler-project", "{tmp}/self.mlir", 12),
}
CLASSES = ("short", "work-small", "work-large")
ENGINES = ("aot", "aot-serial", "aot-profile", "eco-make", "ecoc-jit", "eco-run", "eco-run-eager", "eco-run-cli",
           "ecoc-lazy", "ecoc-eager")
ENGINE_CLASSES = {"aot": CLASSES, "aot-serial": ("short",), "aot-profile": ("work-small", "work-large"),
                  "eco-make": ("short",), "ecoc-jit": ("short",), "eco-run": CLASSES, "eco-run-eager": CLASSES,
                  "eco-run-cli": ("short",), "ecoc-lazy": CLASSES, "ecoc-eager": CLASSES}
ECOC_ENGINES = ("ecoc-lazy", "ecoc-eager")
SERIAL_MIN_GIB = {"compiler": 10}   # aot-serial lowers the whole program as one module
COLUMNS = ["run_id", "program", "probe", "class", "mode", "engine", "llvm_assertions", "fe_tool", "mlir",
           "mlir_bytes", "mlir_sha256", "fe_s",
           "parse_s", "mlir_pipeline_s", "plan_s", "llvm_backend_s", "emit_cpu_s", "part_cpu_s", "link_s",
           "start_s", "to_main_s", "report_exit_s", "backend_wall_s", "backend_rss_kb",
           "first_output_s", "exit_s", "run_rss_kb", "ttfo_s", "total_s",
           "lazy", "jit_threads", "plan_units", "plan_fns", "plan_ops", "units_main", "fns_main", "ops_main",
           "units_exit", "fns_exit", "ops_exit", "fns_share_exit", "ops_share_exit", "unit_cpu_s",
           "pauses", "pause_s", "pause_max_s", "pauses_main", "pause_main_s",
           "pause_hist", "pauses_pre_output", "pause_pre_output_s",
           "speculate", "spec_units", "spec_used", "spec_unused", "spec_cpu_s", "spec_unused_s", "exit_wait_s",
           "program_share", "sampled_ops_share", "samples",
           "out_sha256", "reps", "load_1m", "status"]
INDEX = ["run_id", "timestamp", "label", "machine", "tree_hash", "llvm_assertions", "cores", "binaries",
         "binary_bytes", "dev_native_flags", "fe_tool", "eco_run_flags", "unit_max_ops", "programs", "probes",
         "modes", "engines", "pause_timeline", "load_1m_start", "load_1m_end", "mem_avail_gib", "file"]
# ---- The lowering report (plans/eco-run-jit-01-baselines.md, "The lowering report") ----
# Reserved top-level phases whose seconds go to a column (summed if recorded more than once).
TIMES = {"MLIR parse + verify": "parse_s", "MLIR lowering pipeline": "mlir_pipeline_s",
         "JIT unit plan": "plan_s", "JIT link + load": "link_s", "Runtime start": "start_s"}
# eco-boot-native's link phases (aot engines only; eco-run's linking is JIT link + load).
AOT_LINK = {"Link (clang++ driver)", "Link (system ld)"}
# The `eco-run: ` rows: name -> (column of the seconds or None, column of the calls or None). Every
# one is required in an eco-run report; any other top-level name beginning `eco-run: ` is an error.
# 21 rows: sub-plan 07's ten (M12's first one among them), this plan's six, sub-plan 06's five (M35m).
ECO_RUN_ROWS = {
    "eco-run: process start to guest main": ("to_main_s", None),
    "eco-run: process start to exit report": ("report_exit_s", None),
    "eco-run: functions": (None, "plan_fns"),
    "eco-run: units": (None, "plan_units"),
    "eco-run: ops": (None, "plan_ops"),
    "eco-run: units lowered before main": ("unit_cpu_main", "units_main"),
    "eco-run: functions lowered before main": (None, "fns_main"),
    "eco-run: ops lowered before main": (None, "ops_main"),
    "eco-run: units lowered after main": ("unit_cpu_after", "units_after"),
    "eco-run: functions lowered after main": (None, "fns_after"),
    "eco-run: ops lowered after main": (None, "ops_after"),
    "eco-run: lazy pauses": ("pause_s", "pauses"),
    "eco-run: lazy pauses before main": ("pause_main_s", "pauses_main"),
    "eco-run: longest lazy pause": ("pause_max_s", None),
    "eco-run: compile threads": (None, "jit_threads"),
    "eco-run: lazy": (None, "lazy"),
    "eco-run: speculation": (None, "speculate"),
    "eco-run: speculative units lowered": ("spec_cpu_s", "spec_units"),
    "eco-run: speculative units used": (None, "spec_used"),
    "eco-run: speculative units unused": ("spec_unused_s", "spec_unused"),
    "eco-run: speculation exit wait": ("exit_wait_s", None),
}
# ECO_RUNNER_FLAGS tokens (plan 05 applyLoadFlags; --speculate from plan 06) the ecoc engines accept.
RUNNER_FLAG = re.compile(r"-O[0-3]|--jit-threads=\d+|--speculate=\w+")
SPECULATE = {"off": 0, "plan": 1, "refs": 2}   # the `speculate` column (plan 06 LazyTotals::policy)
SUBPHASES = {"  partition emit (sum over workers)": "emit_cpu_s"}
PARTITION_WORK = re.compile(r"^  partition .* \(sum over workers\)$")   # summed into part_cpu_s
# Pause-length buckets of pause_hist (from the timeline): upper bounds in seconds.
PAUSE_BUCKETS = (0.001, 0.010, 0.100, 1.0)
TIMELINE = re.compile(rb"^\[timeline\] ([0-9.]+) \d+ ([+-])lazy pause$", re.M)
REPEAT_UNDER_S = 2.0   # a timed command whose first run is shorter is run REPS times; the median is kept
REPS = 5
VALUE_OPTS = ("programs", "probes", "modes", "engines", "fe", "eco-run", "eco-run-flags", "unit-max-ops", "hist")
FLAG_OPTS = ("force", "compiler-ecoc", "pause-timeline", "keep")
# Settings that change what is compiled, how, the heap, or the JIT; the session measures defaults.
# ECO_RUN_* are eco-run's run settings, ECO_JIT_* change its objects or linking (master ruling M23;
# ECO_JIT_EAGER and ECO_JIT_UNIT_MAX_OPS included); ECO_RUNNER_FLAGS is EcoRunner's and ecoc's.
# ECO_RUN alone, the path of eco-run, is allowed.
LEAK = re.compile(r"ECO_(MONO|OPT|SPLIT|PARALLEL|INLINE|REPORT|VALIDATE|TLS|LOWERING|HEAP|GC|NURSERY|TENURE"
                  r"|REACH|ALLOC|GCFREE|CAP|RUN_|RUNNER|JIT_)")


def die(msg, code=2):
    print(f"startup.py: {msg}", file=sys.stderr)
    sys.exit(code)


def sha16(path):
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()[:16]


def load1():
    return open("/proc/loadavg").read().split()[0]


def mem_avail_gib():
    for line in open("/proc/meminfo"):
        if line.startswith("MemAvailable:"):
            return int(line.split()[1]) / (1 << 20)
    return 0.0


class Run:
    """One timed execution: wall to first output, wall to exit, peak RSS, rc, output, and the
    CLOCK_MONOTONIC nanoseconds just before the spawn (to place a unit log's times)."""
    def __init__(self, first, wall, rss, rc, out, err, t0_ns=0):
        self.first, self.wall, self.rss, self.rc, self.out, self.err = first, wall, rss, rc, out, err
        self.t0_ns = t0_ns


def timed(cmd, cwd, env, raw, tag, expect=None, stream="out"):
    """Runs `cmd` under /usr/bin/time (for peak RSS), reading stdout and stderr as they come.

    first: seconds from just before the spawn to the moment `stream` (out or err) read so far first
    contains `expect` (with `expect` None: its first byte); None if never. Bytes a driver prints
    before the program's own output therefore do not end the measurement. wall: seconds to the
    process's exit. /usr/bin/time adds well under a millisecond (it forks and waits). Streams go to
    raw/<tag>.{out,err}."""
    rssf = os.path.join(raw, tag + ".rss")
    full = ["/usr/bin/time", "-f", "%M", "-o", rssf] + cmd
    out, err = bytearray(), bytearray()
    watch = out if stream == "out" else err
    t0_ns = time.monotonic_ns()   # CLOCK_MONOTONIC on Linux, the unit log's clock
    t0 = time.perf_counter()
    p = subprocess.Popen(full, cwd=cwd, env=env, stdin=subprocess.DEVNULL,
                         stdout=subprocess.PIPE, stderr=subprocess.PIPE)
    sel = selectors.DefaultSelector()
    sel.register(p.stdout, selectors.EVENT_READ, out)
    sel.register(p.stderr, selectors.EVENT_READ, err)
    first = None
    while sel.get_map():
        for key, _ in sel.select():
            chunk = os.read(key.fileobj.fileno(), 1 << 16)
            if not chunk:
                sel.unregister(key.fileobj)
                continue
            key.data.extend(chunk)
            if key.data is watch and first is None and (expect is None or expect in watch):
                first = time.perf_counter() - t0
    rc = p.wait()
    wall = time.perf_counter() - t0
    with open(os.path.join(raw, tag + ".out"), "wb") as f:
        f.write(out)
    with open(os.path.join(raw, tag + ".err"), "wb") as f:
        f.write(err)
    try:
        rss = int(open(rssf).read().strip().splitlines()[-1])
    except (OSError, ValueError, IndexError):
        rss = None
    return Run(first, wall, rss, rc, bytes(out), bytes(err), t0_ns)


def timed_reps(cmd, cwd, env_for, raw, tag, expect=None, stream="out", before=None):
    """`timed`, repeated to REPS runs when the first run took under REPEAT_UNDER_S. `env_for(i)` gives
    run i's environment (so each run can write its own stats CSV); `before()` runs before each run.
    Returns the run with the median wall (its first-output time is the median of the runs'), the
    number of runs, and the median run's index, whose stats CSV is the one to read."""
    runs = []
    for i in range(REPS):
        if before:
            before()
        runs.append(timed(cmd, cwd, env_for(i), raw, f"{tag}.{i}", expect, stream))
        if runs[0].wall >= REPEAT_UNDER_S or runs[-1].rc != runs[0].rc:
            break
    order = sorted(range(len(runs)), key=lambda i: runs[i].wall)
    k = order[len(order) // 2]
    mid = runs[k]
    firsts = [r.first for r in runs if r.first is not None]
    first = statistics.median(firsts) if len(firsts) == len(runs) else None
    return Run(first, mid.wall, mid.rss, mid.rc, mid.out, mid.err, mid.t0_ns), len(runs), k


def report(stats_csv, engine=None):
    """Columns from a LoweringStats CSV (LoweringStats.h; `section,name,seconds,calls`). The reserved
    phases of TIMES and ECO_RUN_ROWS go to their columns; every other top-level phase (and for the
    aot engines not a link phase) is summed into llvm_backend_s; partition sub-phases into
    part_cpu_s and emit_cpu_s; other sub-phases are ignored (they stay in the raw tarball). For an
    eco-run engine ("eco-run" or "eco-run-eager") also returns the contract problems of the report
    (plan section "The lowering report"); for any other engine the problem list is empty."""
    cols, problems = {}, []
    strict = engine in ("eco-run", "eco-run-eager")
    if not os.path.exists(stats_csv):
        return cols, (["no-report"] if strict else [])
    backend, seen_backend, part, seen_part, seen = 0.0, False, 0.0, False, set()
    for r in csv.DictReader(open(stats_csv)):
        name, secs, calls = r["name"], float(r["seconds"] or 0), int(r["calls"] or 0)
        if r["section"] != "phase":
            continue
        if name in SUBPHASES:
            cols[SUBPHASES[name]] = secs
        if PARTITION_WORK.match(name):
            part += secs
            seen_part = True
        elif name.startswith(" "):
            continue
        elif name in TIMES:
            cols[TIMES[name]] = cols.get(TIMES[name], 0.0) + secs
        elif name in ECO_RUN_ROWS:
            seen.add(name)
            tcol, ccol = ECO_RUN_ROWS[name]
            if tcol:
                cols[tcol] = secs
            if ccol:
                cols[ccol] = calls
        elif name.startswith("eco-run: "):
            problems.append(f"unknown '{name}'")
        elif name in AOT_LINK and not strict:
            cols["link_s"] = cols.get("link_s", 0.0) + secs
        else:
            backend += secs
            seen_backend = True
    if seen_backend:
        cols["llvm_backend_s"] = backend
    if seen_part:
        cols["part_cpu_s"] = part
    if not strict:
        return cols, problems
    missing = [n for n in ECO_RUN_ROWS if n not in seen]
    if missing:
        problems.append("missing " + ", ".join(f"'{n}'" for n in missing))
        return cols, problems
    for what in ("units", "fns", "ops"):
        cols[f"{what}_exit"] = cols[f"{what}_main"] + cols.pop(f"{what}_after")
    cols["unit_cpu_s"] = cols.pop("unit_cpu_main") + cols.pop("unit_cpu_after")
    if cols["plan_fns"]:
        cols["fns_share_exit"] = cols["fns_exit"] / cols["plan_fns"]
    if cols["plan_ops"]:
        cols["ops_share_exit"] = cols["ops_exit"] / cols["plan_ops"]
    if engine == "eco-run-eager":
        if cols["lazy"] != 0:
            problems.append("eager run reports lazy 1")
        elif cols["units_main"] != cols["plan_units"] or cols["units_exit"] != cols["plan_units"] or cols["pauses"]:
            problems.append("eager run did not lower every unit before main")
        elif cols["speculate"] != 0:
            problems.append("eager run reports speculation")
    return cols, problems


def unit_log(prefix, t0_ns, first_output_s=None, engine="ecoc-lazy"):
    """The ecoc engines' columns, from the unit log ECO_RUN_UNIT_LOG=<prefix> (plan 05 Design 18,
    with plan 06 Design 12's additions) instead of a lowering report. Reads <prefix>.functions.csv
    (index,name,unit,ops), <prefix>.plan.csv (a `# ...` first line, then unit,ops,members,refs) and
    <prefix>.events.csv (a `# ...` first line with epoch_monotonic_ns, mode, threads and from plan 06
    speculate; then unit,trigger,requester_tid,request_s,start_s,lowered_s,published_s,released_s,
    thread,object_bytes,cache and from 06 spec). code.csv and objects.csv are not read. As Design 18
    allows, columns appended to a row, keys appended to a first line and unknown triggers are
    ignored. Log times are seconds since the log's epoch; `t0_ns` is CLOCK_MONOTONIC just before the
    spawn, so log time t is t + (epoch - t0_ns) / 1e9 seconds after the spawn, the harness's own
    origin. A pause is a `call:` row, released_s - request_s. Returns (cols, problems)."""
    def first_line_keys(line):
        return dict(kv.split("=", 1) for kv in line.split() if "=" in kv)

    def table(path):
        with open(path) as f:
            head = first_line_keys(f.readline())
            return head, list(csv.DictReader(f))
    ev = prefix + ".events.csv"
    if not os.path.exists(ev):
        return {}, ["no-unit-log"]
    head, rows = table(ev)
    plan_head, plan = table(prefix + ".plan.csv") if os.path.exists(prefix + ".plan.csv") else ({}, [])
    per_unit = {}   # unit -> [functions, ops]
    if os.path.exists(prefix + ".functions.csv"):
        for r in csv.DictReader(open(prefix + ".functions.csv")):
            u = per_unit.setdefault(int(r["unit"]), [0, 0])
            u[0] += 1
            u[1] += int(r.get("ops") or 0)
    off = (int(head.get("epoch_monotonic_ns", "0")) - t0_ns) / 1e9

    def at(r, *cs):   # the first non-empty of the columns, as seconds after the spawn
        for c in cs:
            if r.get(c) not in (None, ""):
                return float(r[c]) + off
        return None
    cols, problems = {}, []
    main = [r for r in rows if r["trigger"] == "main"]
    calls = [r for r in rows if r["trigger"].startswith("call:")]
    up_front = {int(r["unit"]) for r in rows if r["trigger"] in ("start", "eager") and int(r["unit"]) >= 0}
    demanded = {int(r["unit"]) for r in calls}
    lowered = up_front | demanded
    t_main = at(main[0], "released_s", "request_s") if main else None
    if t_main is None:
        problems.append("no main row")
    pauses = [(at(r, "request_s"), at(r, "released_s")) for r in calls]
    pauses = [(b, e) for b, e in pauses if b is not None and e is not None]
    cols.update(to_main_s=t_main, lazy=1 if head.get("mode") == "lazy" else 0,
                jit_threads=int(head["threads"]) if head.get("threads", "").isdigit() else None,
                plan_units=int(plan_head.get("units", len(plan))),
                plan_fns=int(plan_head.get("functions", sum(n for n, _ in per_unit.values()))),
                plan_ops=sum(int(r.get("ops") or 0) for r in plan) or sum(o for _, o in per_unit.values()),
                units_main=len(up_front), units_exit=len(lowered),
                fns_main=sum(per_unit.get(u, (0, 0))[0] for u in up_front),
                fns_exit=sum(per_unit.get(u, (0, 0))[0] for u in lowered),
                ops_main=sum(per_unit.get(u, (0, 0))[1] for u in up_front),
                ops_exit=sum(per_unit.get(u, (0, 0))[1] for u in lowered),
                unit_cpu_s=sum(at(r, "published_s", "lowered_s") - at(r, "start_s") for r in rows
                               if (r["trigger"] in ("start", "eager") or r["trigger"].startswith("call:"))
                               and at(r, "start_s") is not None and at(r, "published_s", "lowered_s") is not None),
                pauses=len(pauses), pause_s=sum(e - b for b, e in pauses),
                pause_max_s=max((e - b for b, e in pauses), default=0.0), pause_hist=pause_hist(pauses),
                pauses_main=sum(1 for b, _ in pauses if t_main is not None and b < t_main),
                pause_main_s=sum(e - b for b, e in pauses if t_main is not None and b < t_main))
    if cols["plan_fns"]:
        cols["fns_share_exit"] = cols["fns_exit"] / cols["plan_fns"]
    if cols["plan_ops"]:
        cols["ops_share_exit"] = cols["ops_exit"] / cols["plan_ops"]
    if first_output_s is not None:
        pre = [(b, e) for b, e in pauses if e <= first_output_s]
        cols.update(pauses_pre_output=len(pre), pause_pre_output_s=sum(e - b for b, e in pre))
    # Plan 06: `spec` rows (a speculative job ended), `exit` rows (finishForExit waited), `spec` column.
    spec = [r for r in rows if r["trigger"] == "spec" and r.get("spec") == "held"]   # jobs that produced a held unit
    used = {int(r["unit"]) for r in calls if r.get("spec") in ("held", "joined")}
    work = lambda r: at(r, "lowered_s") - at(r, "start_s")
    cols.update(speculate=SPECULATE.get(head.get("speculate", "off"), 0), spec_units=len(spec),
                spec_used=len(used), spec_unused=len(spec) - len(used),
                spec_cpu_s=sum(work(r) for r in spec),
                spec_unused_s=sum(work(r) for r in spec if int(r["unit"]) not in used),
                exit_wait_s=max((at(r, "released_s") - at(r, "request_s") for r in rows if r["trigger"] == "exit"),
                                default=0.0))
    if engine == "ecoc-eager":
        if cols["lazy"] != 0:
            problems.append("eager run reports lazy")
        elif calls:
            problems.append("eager run lowered after main")
        elif cols["speculate"] != 0:
            problems.append("eager run reports speculation")
    return cols, problems


def pause_timeline(err, first_output_s):
    """From stderr written with ECO_LOWERING_TIMELINE=1: the (begin, end) seconds of every lazy pause,
    measured from eco-run's process epoch, and the count and total of the pauses that ended before
    the first output (the epoch is a few milliseconds after the harness's spawn, so this is close)."""
    pauses, begin = [], None
    for m in TIMELINE.finditer(err):
        t = float(m.group(1))
        if m.group(2) == b"+":
            begin = t
        elif begin is not None:
            pauses.append((begin, t))
            begin = None
    if first_output_s is None:
        return pauses, None, None
    pre = [(b, e) for b, e in pauses if e <= first_output_s]
    return pauses, len(pre), sum(e - b for b, e in pre)


def pause_hist(pauses):
    """`a/b/c/d/e`: the pauses shorter than 1 ms, 1-10 ms, 10-100 ms, 0.1-1 s, and of 1 s or more."""
    n = [0] * (len(PAUSE_BUCKETS) + 1)
    for b, e in pauses:
        n[sum(1 for u in PAUSE_BUCKETS if e - b >= u)] += 1
    return "/".join(map(str, n))


def owners(path):
    """ECO_MLIR_SPLIT_OWNERS (EcoSplit.cpp): one line per defined function, `name owner ops leaf|gc
    copies`. Returns {name: ops}; empty when the module was not split (no file)."""
    out = {}
    if os.path.exists(path):
        for line in open(path):
            f = line.split()
            if len(f) >= 3:
                out[f[0]] = int(f[2])
    return out


def program_symbol(sym, names):
    """The program function a sampled symbol belongs to, or None (host code: runtime, kernels, libc).
    LLVM's clones keep the name before a `.` (`.cold`, `.llvm.<n>`, `.part.<n>`), so prefixes ending
    just before a `.` are tried too."""
    s = sym.strip()
    while s:
        if s in names:
            return s
        if "." not in s:
            return None
        s = s.rsplit(".", 1)[0]
    return None


def profile_shares(script_out, names):
    """From `perf script -F pid,ip,sym` lines: (samples, share of samples in program code, share of
    the program's ops in functions that were sampled at least once)."""
    total, prog, seen = 0, 0, set()
    for line in script_out.decode(errors="replace").splitlines():
        f = line.split(None, 2)
        if len(f) < 2:
            continue
        total += 1
        fn = program_symbol(f[2], names) if len(f) == 3 else None
        if fn is not None:
            prog += 1
            seen.add(fn)
    all_ops = sum(names.values())
    if not total:
        return 0, None, None
    return total, prog / total, (sum(names[n] for n in seen) / all_ops if all_ops else None)


def dev_native_flags():
    for line in open(DEV_FLAGS_FILE):
        m = re.match(r'^DEV_NATIVE_FLAGS="(.*)"\s*$', line)
        if m:
            return m.group(1).split()
    die(f"no DEV_NATIVE_FLAGS line in {DEV_FLAGS_FILE}")


def eco_run_flags(mode, devflags):
    """eco-run's flags for a mode: optimized is eco-run's defaults (-O2); dev is DEV_NATIVE_FLAGS'
    level. eco-boot-native's partition flags have no eco-run counterpart (eco-run lowers units,
    not partitions; --split and --parallel-opt are gone, contract 3.8) and are left out."""
    if mode == "optimized":
        return []
    out = []
    for f in devflags:
        if m := re.fullmatch(r"-O=?(\d)", f):
            out.append(f"-O{m.group(1)}")
        elif re.fullmatch(r"--(split-codegen|parallel-opt)=\S+", f):
            continue
        else:
            die(f"cannot translate the dev-mode flag {f} for eco-run; extend eco_run_flags")
    return out


# The runtime of a stats build (the `build` preset) prints its GC statistics on stdout at exit,
# after the program's own output; they hold CPU times, so they differ from run to run.
EXIT_STATS = b"\n=== GC Statistics ===\n"


def program_stdout(out):
    """The program's own stdout: `out` without the runtime's exit statistics (EXIT_STATS and all
    that follows), which out_sha256 must not hash (SP-1 (a) compares the digests of two runs)."""
    i = out.find(EXIT_STATS)
    return out if i < 0 else out[:i]


def num(x):
    return "" if x is None else (f"{x:.4f}" if isinstance(x, float) else str(x))


def select_probes(spec, programs):
    """The (program, probe) keys a --probes value names, in PROBES order, for the given programs."""
    want = set()
    for s in spec.split(","):
        if s == "all":
            want |= set(PROBES)
        elif s == "work":
            want |= {k for k, p in PROBES.items() if p.cls != "short"}
        elif s in CLASSES:
            want |= {k for k, p in PROBES.items() if p.cls == s}
        elif tuple(s.split("/", 1)) in PROBES:
            want.add(tuple(s.split("/", 1)))
        else:
            die(f"unknown probe or class {s}")
    return [k for k in PROBES if k in want and k[0] in programs]


def parse_args(argv):
    opt = {"force": False, "programs": None, "probes": "short", "modes": "dev,optimized", "engines": None,
           "fe": None, "eco-run": os.environ.get("ECO_RUN") or None, "eco-run-flags": "", "unit-max-ops": "",
           "compiler-ecoc": False, "pause-timeline": False, "keep": False, "hist": HIST_DEFAULT}
    label, args = None, list(argv)
    while args:
        a = args.pop(0)
        name, eq, value = a[2:].partition("=") if a.startswith("--") else ("", "", "")
        if name in FLAG_OPTS and not eq:
            opt[name] = True
        elif name in VALUE_OPTS:
            if not eq:
                if not args:
                    die(f"--{name} needs a value")
                value = args.pop(0)
            opt[name] = value
        elif a.startswith("-"):
            die(f"unknown option {a}")
        else:
            label = re.sub(r"[^A-Za-z0-9.-]", "-", a)
    if not label:
        die(__doc__.split("\n\n")[0])
    return opt, label


def main():
    opt, label = parse_args(sys.argv[1:])
    hist = os.path.abspath(opt["hist"])
    machine = os.environ.get("ECO_BENCH_MACHINE") or open(f"{hist}/machine-name").read().strip()
    out_dir = f"{hist}/startup/{machine}"
    index = f"{out_dir}/runs.csv"
    if not os.path.exists(index):
        die(f"{index} does not exist (see startup/README.md)")
    for b in (BACKEND, ECOC, GUIDA):
        if not os.path.exists(b):
            die(f"{b} is not built: cmake --build build")
    eco_native = os.access(ECO_NATIVE, os.X_OK)
    eco_run = opt["eco-run"] or (ECO_RUN_DEFAULT if os.access(ECO_RUN_DEFAULT, os.X_OK) else None)
    fe_tool = opt["fe"] or ("eco" if eco_native else "stage1")
    if fe_tool not in ("eco", "stage1"):
        die(f"unknown front end {fe_tool}")
    if fe_tool == "eco" and not eco_native:
        die(f"--fe eco needs {ECO_NATIVE} (cmake --build build --target bootstrap)")
    programs = (opt["programs"] or ("hello,bench,compiler" if eco_native else "hello,bench")).split(",")
    modes = opt["modes"].split(",")
    engines = (opt["engines"] or ",".join(["aot", "aot-serial"] + (["eco-make"] if eco_native else [])
                                          + (["eco-run", "eco-run-eager"] if eco_run else []))).split(",")
    for p in programs:
        if p not in PROGRAMS:
            die(f"unknown program {p}")
        if p == "compiler" and not (eco_native and os.path.exists(COMPILER_OPT_MLIR)):
            die("the compiler program needs the bootstrap's bin/eco and eco-compiler-boot.mlir")
    probes = select_probes(opt["probes"], programs)
    if not probes:
        die(f"no probe of --probes {opt['probes']} belongs to the programs {','.join(programs)}")
    for k in probes:
        if any(a.endswith("=0") for a in PROBES[k].args):
            die(f"probe {'/'.join(k)}: LONG_SIZES is not calibrated (plan step 4)")
    for m in modes:
        if m not in ("dev", "optimized"):
            die(f"unknown mode {m}")
    if opt["unit-max-ops"] and not opt["unit-max-ops"].isdigit():
        die(f"--unit-max-ops needs a number, not {opt['unit-max-ops']}")
    # ecoc -jit-arg (the guest's argv) exists from sub-plan 05 on; llvm::cl lists it in --help.
    ecoc_jit = b"jit-arg" in subprocess.run([ECOC, "--help"], capture_output=True).stdout
    for e in engines:
        if e not in ENGINES:
            die(f"unknown engine {e}")
        if e in ("eco-make", "eco-run-cli") and not eco_native:
            die(f"engine {e} needs {ECO_NATIVE}")
        if e in ("eco-run", "eco-run-eager") and not (eco_run and os.access(eco_run, os.X_OK)):
            die(f"engine {e}: no eco-run at {eco_run or ECO_RUN_DEFAULT}; pass --eco-run PATH or set ECO_RUN")
        if e in ECOC_ENGINES and not ecoc_jit:
            die(f"engine {e} needs ecoc -jit-arg (sub-plan 05): {ECOC} --help does not list it")
        if e == "aot-profile" and subprocess.run(["sudo", "-n", "true"], capture_output=True).returncode != 0:
            die("engine aot-profile needs passwordless sudo for perf")
    leak = [k for k in os.environ if LEAK.match(k)]
    if leak:
        die(f"unset these first, the session measures the defaults: {' '.join(sorted(leak))}")
    a = subprocess.run([LLVM_ASSERTIONS], capture_output=True, text=True)   # D-9, M31 U4
    llvm_assertions = a.stdout.strip()
    if a.returncode != 0 or llvm_assertions not in ("ON", "OFF"):
        die(a.stderr.strip() or "llvm-assertions.sh printed no mode")
    # One session at a time per history (peak.sh and tls-selfbuild.sh take the same lock).
    lock = open(os.path.join(hist, ".session.lock"), "w")
    try:
        fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
    except OSError:
        die("another session of this history is running (.session.lock)", 1)
    l0 = load1()
    if float(l0) > 1.0 and not opt["force"]:
        die(f"1-minute load is {l0}; wait for an idle machine, or pass --force", 1)

    devflags = dev_native_flags()
    run_id = datetime.datetime.now().strftime("%Y%m%d-%H%M%S") + "-" + label
    tmp = tempfile.mkdtemp(prefix="eco-startup.", dir="/tmp")
    raw = os.path.join(tmp, run_id)
    os.makedirs(raw)
    env = dict(os.environ, GUIDA_JS_PATH=GUIDA)
    plain = lambda i: os.environ.copy()
    rows, bad = [], []
    print(f"== session {run_id}: programs {programs}, probes {['/'.join(k) for k in probes]}, modes {modes},"
          f" engines {engines}, front end {fe_tool} (load {l0})")

    # Warm the page cache: each large binary is exec'd once, untimed, so no row pays its page-in.
    for e, b in (("aot", BACKEND), ("aot-serial", BACKEND), ("aot-profile", BACKEND), ("ecoc-jit", ECOC),
                 ("eco-run", eco_run), ("eco-run-eager", eco_run), ("eco-make", ECO_NATIVE),
                 ("eco-run-cli", ECO_NATIVE), ("ecoc-lazy", ECOC), ("ecoc-eager", ECOC)):
        if e in engines and b:
            subprocess.run([b, "--version"], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)

    # The example projects are copied to /tmp (elm.json and src/): their eco-stuff caches are made
    # there, never in the tree. examples/system is copied also when only compiler/make-hello needs
    # it. The compiler's project stays build/compiler/build-kernel, as in
    # bench-dev-history/bin/lowering.sh, with build dirs of its own that are deleted.
    projects = {"compiler": PROGRAMS["compiler"][0], "compiler-project": PROGRAMS["compiler"][0]}
    copies = set(p for p in programs if p != "compiler")
    if ("compiler", "make-hello") in probes:
        copies.add("hello")
    for prog in copies:
        dst = os.path.join(tmp, "proj-" + prog)
        os.makedirs(dst)
        shutil.copy(os.path.join(PROGRAMS[prog][0], "elm.json"), dst)
        shutil.copytree(os.path.join(PROGRAMS[prog][0], "src"), os.path.join(dst, "src"))
        projects[prog] = dst
    projects["hello-project"] = projects.get("hello")

    def fe_cmd(tool, prog, mode, output, builddir):
        _, src, extra = PROGRAMS[prog]
        base = STAGE1 if tool == "stage1" else [ECO_NATIVE]
        return base + ["make", src] + (["--optimize"] if mode == "optimized" else []) + \
            [f"--builddir={builddir}", f"--output={output}"] + extra

    def wipe_builddir(project, name):
        for d in glob.glob(f"{project}/eco-stuff/*/{name}"):
            shutil.rmtree(d, ignore_errors=True)

    for prog in programs:
        project = projects[prog]
        mine = [k for k in probes if k[0] == prog]
        if not mine:
            continue
        for mode in modes:
            key = f"{prog}-{mode}"
            mlir = os.path.join(tmp, key + ".mlir")
            fe_s, tool = None, fe_tool
            # ---- the MLIR: timed front end, or (compiler) the bootstrap's / an untimed native build ----
            if prog == "compiler" and mode == "optimized":
                shutil.copyfile(COMPILER_OPT_MLIR, mlir)
                tool = "bootstrap"
            elif prog == "compiler":
                bd = f"bench-run-{os.getpid()}-{key}"
                r = timed(fe_cmd("eco", prog, mode, mlir, bd), project, env, raw, f"{key}.fe")
                wipe_builddir(project, bd)
                if r.rc != 0:
                    die(f"{key}: the front end failed (rc {r.rc}); see {raw}/{key}.fe.err", 1)
                tool = "untimed"
            else:
                # Each timed run gets an empty build dir of its own: project modules cold, packages warm.
                # One untimed run first makes the packages warm: without it the first timed run also
                # pays the registry update and the package build of a cold ~/.eco (seen 2026-12-16:
                # Hello's first run 6.9 s, the others under 1 s).
                bd = f"fe-{key}-warm"
                r = timed(fe_cmd(fe_tool, prog, mode, mlir, bd), project, env, raw, f"{key}.fe.warm")
                wipe_builddir(project, bd)
                if r.rc != 0:
                    die(f"{key}: the front end failed (rc {r.rc}); see {raw}/{key}.fe.warm.err", 1)
                runs = []
                for i in range(REPS):
                    bd = f"fe-{key}-{i}"
                    r = timed(fe_cmd(fe_tool, prog, mode, mlir, bd), project, env, raw, f"{key}.fe.{i}")
                    wipe_builddir(project, bd)
                    if r.rc != 0:
                        die(f"{key}: the front end failed (rc {r.rc}); see {raw}/{key}.fe.{i}.err", 1)
                    runs.append(r)
                    if runs[0].wall >= REPEAT_UNDER_S:
                        break
                fe_s = statistics.median(r.wall for r in runs)
            info = {"mlir": os.path.basename(mlir), "mlir_bytes": os.path.getsize(mlir), "mlir_sha256": sha16(mlir),
                    "fe_tool": tool, "fe_s": fe_s}
            print(f"== {key}: MLIR {info['mlir_bytes']} bytes, front end {num(fe_s) or tool}")

            def row(engine, pkey, **kw):
                r = {"run_id": run_id, "program": prog, "probe": pkey[1], "class": PROBES[pkey].cls, "mode": mode,
                     "engine": engine, "llvm_assertions": llvm_assertions, **info, "load_1m": load1(), **kw}
                fe = r["fe_s"] or 0.0   # None for the fused engines (eco-make, eco-run-cli)
                if r.get("first_output_s") is not None:
                    r["ttfo_s"] = fe + (r.get("backend_wall_s") or 0.0) + r["first_output_s"]
                if r.get("exit_s") is not None:
                    r["total_s"] = fe + (r.get("backend_wall_s") or 0.0) + r["exit_s"]
                rows.append(r)
                if r.get("status") not in ("ok", "compile-only", "ran", "skipped-memory", "not-split"):
                    bad.append(r)
                print(f"   {engine:13s} {pkey[1]:10s} {r.get('status', '')}: first output {num(r.get('ttfo_s'))} s,"
                      f" total {num(r.get('total_s'))} s")

            def prepared(pkey, tag):
                """(argv, cwd, before, check path) of a probe run tagged `tag`: "{tmp}" becomes the
                session folder, "{bd}" a build-dir name of this run that `before` wipes."""
                p = PROBES[pkey]
                bd = "probe-" + re.sub(r"[^A-Za-z0-9-]", "-", f"{os.getpid()}-{tag}")
                subst = lambda s: s.replace("{tmp}", tmp).replace("{bd}", bd)
                args = [subst(a) for a in p.args]
                cwd = projects[p.where] if p.where else tmp
                check = subst(p.check) if p.check else None

                def before():
                    if p.where:
                        wipe_builddir(cwd, bd)
                    if check and os.path.exists(check):
                        os.remove(check)
                return args, cwd, before, check

            def probe_status(pkey, run, check):
                p = PROBES[pkey]
                if run.rc != 0:
                    return f"rc={run.rc}"
                if check:
                    return "ok" if os.path.exists(check) else "no-output-file"
                return "ok" if p.expect in (run.out if p.stream == "out" else run.err) else "unexpected-output"

            def run_probes(engine, exe_argv, extra_cols, env_for=plain, read=None, argf=lambda a: a):
                """Runs every probe of this program that `engine` runs; one row each. With `read`,
                env_for(tag) gives run i's environment and read(tag, i, run) the engine's columns and
                contract problems from the median run i; argf spells each probe argument."""
                for pkey in mine:
                    p = PROBES[pkey]
                    if p.cls not in ENGINE_CLASSES[engine]:
                        continue
                    if p.min_gib and mem_avail_gib() < p.min_gib:
                        row(engine, pkey, **extra_cols, status="skipped-memory")
                        continue
                    tag = f"{key}.{pkey[1]}.{engine}"
                    args, cwd, before, check = prepared(pkey, tag)
                    cmd = exe_argv + [argf(a) for a in args]
                    if engine in ("eco-run", "eco-run-eager") and "--cache-dir=" in opt["eco-run-flags"]:
                        before()   # a warm-start row (sub-plan 13): one untimed run fills the cache first
                        timed(cmd, cwd, os.environ.copy(), raw, tag + ".fill", p.expect, p.stream)
                    r, n, k = timed_reps(cmd, cwd, env_for(tag) if read else env_for, raw, tag,
                                         p.expect, p.stream, before)
                    cols, problems = read(tag, k, r) if read else ({}, [])
                    status = probe_status(pkey, r, check)
                    # The output digest: the program's stdout (without the runtime's exit statistics),
                    # and the file the probe must create (SP-1 (a) compares it).
                    h = hashlib.sha256(program_stdout(r.out))
                    if check and os.path.exists(check):
                        h.update(open(check, "rb").read())
                    cols["out_sha256"] = h.hexdigest()[:16]
                    if status == "ok" and problems:
                        status = "phase-contract:" + "|".join(problems)
                    if status == "ok" and engine in ("eco-run", "ecoc-lazy") and cols.get("lazy") == 0:
                        status = "lazy-off"
                    if opt["pause-timeline"] and engine in ("eco-run", "eco-run-eager"):
                        pauses, npre, spre = pause_timeline(r.err, r.first)
                        with open(os.path.join(raw, tag + ".pauses.csv"), "w") as f:
                            f.write("begin_s,end_s\n" + "".join(f"{b:.6f},{e:.6f}\n" for b, e in pauses))
                        cols.update(pauses_pre_output=npre, pause_pre_output_s=spre, pause_hist=pause_hist(pauses))
                    row(engine, pkey, **extra_cols, **cols, first_output_s=r.first, exit_s=r.wall,
                        run_rss_kb=r.rss, reps=n, status=status)
                    before()   # the probe's build dir and output file go

            for engine in engines:
                tag = f"{key}.{engine}"
                if not any(PROBES[k].cls in ENGINE_CLASSES[engine] for k in mine):
                    continue
                if engine in ("aot", "aot-serial", "eco-make"):
                    exe = os.path.join(tmp, f"{key}-{engine}.exe")
                    stats = lambda i: os.path.join(raw, f"{tag}.stats.{i}.csv")
                    if engine == "aot-serial" and mem_avail_gib() < SERIAL_MIN_GIB.get(prog, 0):
                        for pkey in mine:
                            if PROBES[pkey].cls == "short":
                                row(engine, pkey, status="skipped-memory")
                        continue
                    if engine == "eco-make":
                        bd = "make"
                        b, nb, k = timed_reps(fe_cmd("eco", prog, mode, exe, bd), project,
                                              lambda i: env, raw, tag + ".make",
                                              before=lambda: wipe_builddir(project, bd))
                        wipe_builddir(project, bd)
                        bcols = {"fe_s": None}
                    else:
                        flags = devflags if mode == "dev" else []
                        if engine == "aot-serial":   # the mode's flags with the split off, nothing else
                            flags = [f for f in flags if not f.startswith("--split-codegen")] + ["--split-codegen=1"]
                        cmd = [BACKEND] + flags + [mlir, "-o", exe]
                        b, nb, k = timed_reps(cmd, tmp, lambda i: dict(env, ECO_LOWERING_STATS_CSV=stats(i)),
                                              raw, tag + ".lower")
                        bcols, _ = report(stats(k))
                    if b.rc != 0 or not os.path.exists(exe):
                        for pkey in mine:
                            if PROBES[pkey].cls in ENGINE_CLASSES[engine]:
                                row(engine, pkey, backend_wall_s=b.wall, backend_rss_kb=b.rss, status=f"build-rc={b.rc}")
                        continue
                    run_probes(engine, [exe], dict(bcols, backend_wall_s=b.wall, backend_rss_kb=b.rss))
                    if not opt["keep"]:
                        os.remove(exe)
                elif engine == "aot-profile":
                    exe = os.path.join(tmp, f"{key}-profile.exe")
                    own = os.path.join(raw, f"{tag}.owners")
                    flags = devflags if mode == "dev" else []
                    b = timed([BACKEND] + flags + [mlir, "-o", exe], tmp, dict(env, ECO_MLIR_SPLIT_OWNERS=own),
                              raw, tag + ".lower")
                    names = owners(own)
                    for pkey in mine:
                        p = PROBES[pkey]
                        if p.cls not in ENGINE_CLASSES[engine]:
                            continue
                        if b.rc != 0 or not os.path.exists(exe):
                            row(engine, pkey, status=f"build-rc={b.rc}")
                            continue
                        if not names:
                            row(engine, pkey, status="not-split")
                            continue
                        if p.min_gib and mem_avail_gib() < p.min_gib:
                            row(engine, pkey, status="skipped-memory")
                            continue
                        ptag = f"{key}.{pkey[1]}.{engine}"
                        args, cwd, before, check = prepared(pkey, ptag)
                        pf = os.path.join(tmp, ptag + ".perf")
                        before()
                        # perf runs as root (sudo); the program runs as the user with the session's
                        # environment, passed explicitly because sudo resets it.
                        cmd = ["sudo", "-n", "perf", "record", "-q", "-F", "999", "--all-user", "-o", pf, "--",
                               "setpriv", f"--reuid={os.getuid()}", f"--regid={os.getgid()}", "--init-groups", "--",
                               "env", "-i"] + [f"{k}={v}" for k, v in os.environ.items()] + [exe] + args
                        r = timed(cmd, cwd, os.environ.copy(), raw, ptag, p.expect, p.stream)
                        s = subprocess.run(["sudo", "-n", "perf", "script", "-i", pf, "-F", "pid,ip,sym"],
                                           capture_output=True)
                        subprocess.run(["sudo", "-n", "rm", "-f", pf])
                        n, share, ops_share = profile_shares(s.stdout, names)
                        row(engine, pkey, first_output_s=r.first, exit_s=r.wall, run_rss_kb=r.rss, reps=1,
                            samples=n, program_share=share, sampled_ops_share=ops_share,
                            status=probe_status(pkey, r, check) if n else "no-samples")
                        before()
                    if os.path.exists(exe) and not opt["keep"]:
                        os.remove(exe)
                elif engine == "ecoc-jit":
                    first = next(k for k in mine if PROBES[k].cls == "short")
                    if prog == "compiler" and not opt["compiler-ecoc"]:
                        continue
                    if prog == "compiler" and mem_avail_gib() < 10:
                        row(engine, first, status="skipped-memory")
                        continue
                    cmd = [ECOC, mlir, "-emit=jit"] + (["-opt"] if mode == "optimized" else [])
                    r, n, _ = timed_reps(cmd, tmp, plain, raw, tag)
                    if r.rc == 0 and b"JIT execution completed" in r.out:
                        status = "ran"
                    elif b"Symbols not found" in r.err:
                        status = "compile-only"
                    else:
                        status = f"rc={r.rc}"
                    row(engine, first, exit_s=r.wall, run_rss_kb=r.rss, reps=n, status=status)
                elif engine in ("eco-run", "eco-run-eager"):
                    stats = lambda t, i: os.path.join(raw, f"{t}.stats.{i}.csv")
                    def env_for(t):
                        def f(i):
                            e = dict(os.environ, ECO_LOWERING_STATS_CSV=stats(t, i))
                            if opt["pause-timeline"]:
                                e["ECO_LOWERING_TIMELINE"] = "1"
                            if opt["unit-max-ops"]:
                                e["ECO_JIT_UNIT_MAX_OPS"] = opt["unit-max-ops"]
                            return e
                        return f
                    argv = [eco_run, "--report-lowering"] + eco_run_flags(mode, devflags) \
                        + opt["eco-run-flags"].split() + (["--eager"] if engine == "eco-run-eager" else []) \
                        + [mlir, "--"]
                    run_probes(engine, argv, {}, env_for, lambda t, i, r, e=engine: report(stats(t, i), e))
                elif engine in ECOC_ENGINES:
                    # Plan 05 Design 16: ecoc -emit=jit runs the lazy engine with ECO_RUNNER_FLAGS;
                    # -jit-arg gives the guest its argv. The level is given explicitly (-opt agrees).
                    log = lambda t, i: os.path.join(raw, f"{t}.{i}")
                    level = eco_run_flags(mode, devflags)
                    if not any(f.startswith("-O") for f in level):
                        level = level + ["-O2"]
                    runner = level + [f for f in opt["eco-run-flags"].split() if RUNNER_FLAG.fullmatch(f)] \
                        + (["--eager"] if engine == "ecoc-eager" else [])
                    def env_for(t):
                        def f(i):
                            e = dict(os.environ, ECO_RUNNER_FLAGS=" ".join(runner), ECO_RUN_UNIT_LOG=log(t, i))
                            if opt["unit-max-ops"]:
                                e["ECO_JIT_UNIT_MAX_OPS"] = opt["unit-max-ops"]
                            return e
                        return f
                    argv = [ECOC, mlir, "-emit=jit"] + (["-opt"] if mode == "optimized" else [])
                    run_probes(engine, argv, {}, env_for,
                               lambda t, i, r, e=engine: unit_log(log(t, i), r.t0_ns, r.first, e),
                               lambda a: "-jit-arg=" + a)
                elif engine == "eco-run-cli":
                    if prog == "compiler":
                        continue
                    _, src, extra = PROGRAMS[prog]
                    bd = "cli"
                    for pkey in mine:
                        p = PROBES[pkey]
                        if p.cls != "short":
                            continue
                        cmd = [ECO_NATIVE, "run", src] + (["--optimize"] if mode == "optimized" else []) + \
                            [f"--builddir={bd}"] + extra + ["--"] + p.args
                        r, n, _ = timed_reps(cmd, project, plain, raw, f"{key}.{pkey[1]}.{engine}", p.expect,
                                             p.stream, before=lambda: wipe_builddir(project, bd))
                        wipe_builddir(project, bd)
                        row(engine, pkey, fe_s=None, first_output_s=r.first, exit_s=r.wall, run_rss_kb=r.rss,
                            reps=n, status=probe_status(pkey, r, None))

    # ---- record ----
    os.makedirs(f"{out_dir}/raw", exist_ok=True)
    with open(f"{out_dir}/{run_id}.csv", "w", newline="") as f:
        w = csv.DictWriter(f, fieldnames=COLUMNS, lineterminator="\n")
        w.writeheader()
        for r in rows:
            w.writerow({c: num(r.get(c)) for c in COLUMNS})
    with tarfile.open(f"{out_dir}/raw/{run_id}.tar.gz", "w:gz") as t:
        t.add(raw, arcname=run_id)
    bins = [("eco-boot-native", BACKEND), ("ecoc", ECOC), ("eco-run", eco_run), ("eco", ECO_NATIVE),
            ("guida.js", GUIDA)]
    present = [(n, p) for n, p in bins if p and os.path.exists(p)]
    tree = subprocess.run([os.path.join(BIN, "tree-hash.sh")], capture_output=True, text=True).stdout.strip() or "unknown"
    with open(index, "a", newline="") as f:
        csv.DictWriter(f, fieldnames=INDEX, lineterminator="\n").writerow({
            "run_id": run_id, "timestamp": datetime.datetime.now().isoformat(timespec="seconds"), "label": label,
            "machine": machine, "tree_hash": tree, "llvm_assertions": llvm_assertions, "cores": os.cpu_count(),
            "binaries": " ".join(f"{n}:{sha16(p)}" for n, p in present),
            "binary_bytes": " ".join(f"{n}:{os.path.getsize(p)}" for n, p in present),
            "dev_native_flags": " ".join(devflags), "fe_tool": fe_tool, "eco_run_flags": opt["eco-run-flags"],
            "unit_max_ops": opt["unit-max-ops"],
            "programs": " ".join(programs), "probes": " ".join("/".join(k) for k in probes),
            "modes": " ".join(modes), "engines": " ".join(engines),
            "pause_timeline": 1 if opt["pause-timeline"] else 0,
            "load_1m_start": l0, "load_1m_end": load1(), "mem_avail_gib": f"{mem_avail_gib():.1f}",
            "file": run_id + ".csv"})
    shutil.rmtree(tmp, ignore_errors=True)
    print(f"== recorded {run_id}: {len(rows)} rows in {out_dir}/{run_id}.csv"
          + (f"; {len(bad)} rows did not finish cleanly (status column)" if bad else ""))
    sys.exit(1 if bad else 0)


if __name__ == "__main__":
    main()
```

### B.3 `bin/jit-core.txt`

```
# The jit-core workload set of the eco-run history (peak/README.md): <name> <category>.
# alloc    allocation-dominated: the nursery bump path (HEAP_034) and minor collections
# closure  closure calls through args arrays: the shadow root-stack registration (eco_gc_push_stack_range)
# numeric  Int and Float arithmetic, little allocation: code quality of the optimiser and target
# kernel   String, Json, Bytes and SeqDict kernels: calls into the C++ kernels
binary-trees alloc
list-map alloc
list-fold alloc
list-prepend-append alloc
dict alloc
set-algebra alloc
merkletrees alloc
ctor-tokens alloc
hashed-spine alloc
kernel-callbacks closure
hot-lambda closure
cb-list-filter-pap closure
array-map-captured closure
dc-list-mapn closure
fib numeric
nbody numeric
mandelbrot numeric
spectral-norm numeric
matmul numeric
string-append kernel
string-search-split-rope kernel
json kernel
base64 kernel
word-freq kernel
bytes-dynamic kernel
seqdict-int kernel
```

### B.4 `bin/eco-run-wrap.sh`

```bash
#!/bin/bash
# The ECO wrapper of peak.sh for examples/benchmarks/run.mjs that runs the programs through eco-run
# (plans/eco-run-jit-01-baselines.md). `make <src> --output=<path>` builds <path>.mlir with the Stage 1
# front end, as local-dev/bench-eco-wrap.sh does, and writes <path> as a two-line launcher that
# exec's eco-run on that MLIR, so run.mjs runs "the program" as usual and /usr/bin/time measures
# eco-run itself. Only `make` with native output is supported (run with --skip-js --skip-elm).
#
#   ECO_RUN        the eco-run binary (required)
#   RUN_WRAP_FLAGS eco-run options placed before the MLIR file (default: none, eco-run's defaults)
#   RUN_WRAP_MODE  `dev` drops run.mjs's --optimize, so the MLIR is dev mode's (default: optimized)
# (Not ECO_RUN_*: by master ruling M23 those are eco-run's own settings, and the sessions refuse them.)
set -euo pipefail
[ "$1" = make ] || { echo "eco-run-wrap: only 'make' supported" >&2; exit 2; }
shift
: "${ECO_RUN:?eco-run-wrap: set ECO_RUN to the eco-run binary}"
src=""; out=""; optimize=(); rest=()
for a in "$@"; do
  case "$a" in
    --output=*) out="${a#--output=}" ;;
    --optimize) [ "${RUN_WRAP_MODE:-optimized}" = dev ] || optimize=(--optimize) ;;
    -*) rest+=("$a") ;;
    *) src="$a" ;;
  esac
done
case "$out" in *.js) echo "eco-run-wrap: JS output not supported" >&2; exit 2 ;; esac
mlir="$out.mlir"
node /work/compiler/bin/index.js make "$src" ${optimize[@]+"${optimize[@]}"} --output="$mlir" \
  --local-package=eco/system=/work/system-kernel \
  --local-package=eco/experimental=/work/experimental-kernel ${rest[@]+"${rest[@]}"}
abs=$(cd "$(dirname "$mlir")" && pwd)/$(basename "$mlir")
printf '#!/bin/sh\nexec "%s" %s "%s" -- "$@"\n' "$ECO_RUN" "${RUN_WRAP_FLAGS:-}" "$abs" > "$out"
chmod +x "$out"
```

### B.5 `bin/aot-notls-wrap.sh`

```bash
#!/bin/bash
# The ECO wrapper of peak.sh for the `aot-notls` engine: local-dev/bench-eco-wrap.sh with the two
# TLS fast paths of AOT code switched off in the backend (ECO_INLINE_BUMP_STATE=0: the nursery
# bump state through eco_bump_state() calls, HEAP_034; ECO_TLS_ROOT_STACK=0: the shadow root-stack
# point/push/restore through calls). Within runEcoBackend these switches and `allowTls` gate the
# same code paths (EcoBackend.cpp:1554, :1680, :1795, :4802), so once sub-plan 05 has landed (JIT
# objects differ from AOT ones only in `inlineTls`) this is the JIT's code; before 05 the JIT also
# differs in world, optimiser and codegen level. It is a LOWER bound of what sub-plan 12 can win in
# the JIT: JIT calls to these functions may also go through stubs. The variables reach only this
# build: run.mjs runs the programs with its own environment. peak.sh checks that they took effect.
export ECO_INLINE_BUMP_STATE=0 ECO_TLS_ROOT_STACK=0
exec /work/local-dev/bench-eco-wrap.sh "$@"
```

### B.6 `bin/peak-to-csv.py`

```python
#!/usr/bin/env python3
"""peak-to-csv.py <results.json> <session.csv> <engine> <bench.mlir>

Appends run.mjs's results.json (examples/benchmarks/run.mjs, native sizes) to a peak session's CSV
(peak/README.md) as one row per workload, tagged with the engine, and creates the CSV with its header
if it does not exist. The eco native columns of results.json hold the engine's figures, whatever ran
the program. Prints the MLIR's SHA-256 (16 hex digits) for the session index.
"""
import csv, hashlib, json, os, sys

COLUMNS = ["engine", "name", "size", "ok", "median_ms", "mean_ms", "fastest_ms", "times_ms", "peak_mib",
           "llvm_assertions"]
KEYS = {"median_ms": "ecoNative", "mean_ms": "ecoNativeMean", "fastest_ms": "ecoNativeFastest",
        "times_ms": "ecoNativeTimes", "peak_mib": "ecoNativePeakMiB"}


def main():
    if len(sys.argv) != 6:
        sys.exit(__doc__)
    results, out, engine, mlir, llvm_assertions = sys.argv[1:]   # the last: ON or OFF (D-9)
    data = json.load(open(results))
    if data.get("sizes") != "native":
        sys.exit(f"peak-to-csv.py: {results} was not run at the native sizes")
    new = not os.path.exists(out)
    with open(out, "a", newline="") as f:
        w = csv.DictWriter(f, fieldnames=COLUMNS, lineterminator="\n")
        if new:
            w.writeheader()
        for r in data["workloads"]:
            rec = {"engine": engine, "name": r["name"], "size": r["size"], "ok": str(r["ok"]).lower(),
                   "llvm_assertions": llvm_assertions}
            for col, key in KEYS.items():
                v = r.get(key)
                rec[col] = "" if v is None else (" ".join(map(str, v)) if isinstance(v, list) else v)
            w.writerow(rec)
    h = hashlib.sha256(open(mlir, "rb").read()).hexdigest()[:16]
    print(h)


if __name__ == "__main__":
    main()
```

### B.7 `bin/peak.sh`

```bash
#!/bin/bash
# peak.sh [--force] [--cache] [--set jit-core|all|FILE] [--engines E,...] [--hist DIR] <label>
#
# One peak-performance session of the eco-run history (peak/README.md): the compute benchmarks of
# examples/benchmarks run by run.mjs at the native sizes (--skip-elm --skip-js --warmup 1 --runs 5),
# once per engine, in a private copy of examples/benchmarks under /tmp, so the tree's own build/ and
# eco-stuff/ are not touched. Each engine's results go into ONE CSV for the session,
# peak/<machine>/<run-id>.csv (one row per engine and workload); one row is appended to
# peak/<machine>/runs.csv.
#
#   engines   aot             local-dev/bench-eco-wrap.sh: Stage 1 + eco-boot-native, as the suite history
#             aot-notls       the same with the TLS fast paths off (bin/aot-notls-wrap.sh); checked:
#                             its bench must contain >= 1000 calls to eco_bump_state, or it is not recorded
#             eco-run         eco-run on the same optimized MLIR, eco-run's defaults: lazy (bin/eco-run-wrap.sh)
#             eco-run-eager   the same with --eager: every unit lowered before main (the control)
#             eco-run-dev-O0  eco-run -O0 on dev mode's MLIR       (information for rule R-14b)
#             eco-run-dev-O2  eco-run -O2 on dev mode's MLIR
#   default engines: aot, plus eco-run when ECO_RUN names an executable
#   --set     jit-core (default; bin/jit-core.txt), all (every workload), or a file of names in
#             jit-core.txt's format (for a quick check; not for the history)
#   --cache   give the eco-run engines --cache-dir=<session tmp>/jit-cache-<engine> (sub-plan 13 on;
#             before 13 eco-run accepts and ignores it, master ruling M9). Without it every eco-run
#             process runs the MLIR pipeline again and lowers what the workload calls (eco-run-eager:
#             everything), so `--set all` with an eco-run engine is slow.
#   --hist    the history folder (default: this script's parent); a scratch copy for checks
#   --force   run even if the machine is busy
# Value options take `--name value` or `--name=value`. The eco-run engines need ECO_RUN (the
# eco-run binary). Nothing is recorded for an engine whose run.mjs does not finish.
set -u
FORCE=0; CACHE=0; SET=jit-core; ENGINES=""; LABEL=""
HIST=$(cd "$(dirname "$0")/.." && pwd)
while [ $# -gt 0 ]; do
  case "$1" in
    --force) FORCE=1 ;;
    --cache) CACHE=1 ;;
    --set=*) SET=${1#--set=} ;;
    --engines=*) ENGINES=${1#--engines=} ;;
    --hist=*) HIST=${1#--hist=} ;;
    --set|--engines|--hist)
      [ $# -ge 2 ] || { echo "peak.sh: $1 needs a value" >&2; exit 2; }
      case "$1" in --set) SET=$2 ;; --engines) ENGINES=$2 ;; --hist) HIST=$2 ;; esac; shift ;;
    -*) echo "peak.sh: unknown option $1" >&2; exit 2 ;;
    *) LABEL=$1 ;;
  esac
  shift
done
[ -n "$LABEL" ] || { echo "usage: peak.sh [--force] [--cache] [--set S] [--engines E,...] [--hist DIR] <label>" >&2; exit 2; }
LABEL=$(echo "$LABEL" | tr -c 'A-Za-z0-9.\n-' '-')
[ -n "$ENGINES" ] || { ENGINES=aot; [ -x "${ECO_RUN:-}" ] && ENGINES=aot,eco-run; }
HIST=$(cd "$HIST" && pwd) || exit 2
BIN=$(cd "$(dirname "$0")" && pwd)
MACHINE=${ECO_BENCH_MACHINE:-$(cat "$HIST/machine-name" 2>/dev/null)}
OUT=$HIST/peak/$MACHINE
INDEX=$OUT/runs.csv
[ -f "$INDEX" ] || { echo "peak.sh: $INDEX does not exist (see peak/README.md)" >&2; exit 2; }
# Validate every engine before anything runs.
for E in ${ENGINES//,/ }; do
  case "$E" in
    aot|aot-notls) ;;
    eco-run|eco-run-eager|eco-run-dev-O0|eco-run-dev-O2)
      [ -x "${ECO_RUN:-}" ] || { echo "peak.sh: engine $E needs ECO_RUN (the eco-run binary)" >&2; exit 2; } ;;
    *) echo "peak.sh: unknown engine $E" >&2; exit 2 ;;
  esac
done
case "$SET" in
  jit-core) NAMES=$(grep -v '^#' "$BIN/jit-core.txt" | awk 'NF { print $1 }' | tr '\n' ' ') ;;
  all) NAMES="" ;;
  *) [ -f "$SET" ] || { echo "peak.sh: unknown set $SET" >&2; exit 2; }
     NAMES=$(grep -v '^#' "$SET" | awk 'NF { print $1 }' | tr '\n' ' ') ;;
esac
# Settings that change what is compiled, how, the heap, or the JIT cache; the session measures defaults.
leak=$(env | cut -d= -f1 | grep -E '^ECO_(MONO|OPT|SPLIT|PARALLEL|INLINE|REPORT|VALIDATE|TLS|LOWERING|HEAP|GC|NURSERY|TENURE|REACH|ALLOC|GCFREE|CAP|RUN_|RUNNER|JIT_)' | tr '\n' ' ')
[ -z "$leak" ] || { echo "peak.sh: unset these first, the session measures the defaults: $leak" >&2; exit 2; }
# The LLVM assertion mode of every row (D-9, master ruling M31 U4); exit 2 when unknown.
ASSERTIONS=$("$BIN/llvm-assertions.sh") || exit 2
# One session at a time per history (startup.py and tls-selfbuild.sh take the same lock).
exec 9>"$HIST/.session.lock"
flock -n 9 || { echo "peak.sh: another session of this history is running (.session.lock)" >&2; exit 1; }
load=$(cut -d' ' -f1 /proc/loadavg)
if awk -v l="$load" 'BEGIN { exit !(l > 1.0) }' && [ $FORCE = 0 ]; then
  echo "peak.sh: 1-minute load is $load; wait for an idle machine, or pass --force" >&2; exit 1
fi
RUN_ID=$(date +%Y%m%d-%H%M%S)-$LABEL
TMP=$(mktemp -d /tmp/eco-peak.XXXXXX)
trap 'rm -rf "$TMP"' EXIT
mkdir -p "$TMP/bench" && cp -R /work/examples/benchmarks/elm.json /work/examples/benchmarks/run.mjs \
  /work/examples/benchmarks/src "$TMP/bench/"
SHAS=""; DONE=""; FAILED=""; LOADS=""
for E in ${ENGINES//,/ }; do
  unset RUN_WRAP_FLAGS RUN_WRAP_MODE
  case "$E" in
    aot) WRAP=/work/local-dev/bench-eco-wrap.sh ;;
    aot-notls) WRAP=$BIN/aot-notls-wrap.sh ;;
    eco-run) WRAP=$BIN/eco-run-wrap.sh; export RUN_WRAP_FLAGS="" ;;
    eco-run-eager) WRAP=$BIN/eco-run-wrap.sh; export RUN_WRAP_FLAGS=--eager ;;
    eco-run-dev-O0) WRAP=$BIN/eco-run-wrap.sh; export RUN_WRAP_MODE=dev RUN_WRAP_FLAGS=-O0 ;;
    eco-run-dev-O2) WRAP=$BIN/eco-run-wrap.sh; export RUN_WRAP_MODE=dev RUN_WRAP_FLAGS=-O2 ;;
  esac
  if [ $CACHE = 1 ]; then
    case "$E" in eco-run*) export RUN_WRAP_FLAGS="$RUN_WRAP_FLAGS --cache-dir=$TMP/jit-cache-$E" ;; esac
  fi
  l=$(cut -d' ' -f1 /proc/loadavg); LOADS="$LOADS $E:$l"
  echo "== $RUN_ID: engine $E, set $SET (load $l)"
  rm -rf "$TMP/bench/build"
  # shellcheck disable=SC2086
  ( cd "$TMP/bench" && ulimit -c 0 && ECO=$WRAP node run.mjs --skip-elm --skip-js --warmup 1 --runs 5 $NAMES ) \
    > "$TMP/$E.txt" 2>&1
  rc=$?
  if [ ! -s "$TMP/bench/build/results.json" ] || ! grep -q '^sizes: native' "$TMP/$E.txt"; then
    echo "peak.sh: engine $E did not finish (rc $rc); NOT recorded:"; tail -5 "$TMP/$E.txt"
    FAILED="$FAILED $E"; continue
  fi
  case "$E" in
    aot|aot-notls)
      # The TLS switches must have reached the backend (a reused cache or a renamed variable would
      # make aot-notls silently equal to aot). On 2026-12-14 Bench had 0 such calls with the fast
      # paths on and 9,947 with them off.
      calls=$(objdump -d --no-show-raw-insn "$TMP/bench/build/bench" | grep -c 'call.*<eco_bump_state>')
      echo "$E: $calls calls to eco_bump_state" >> "$TMP/$E.txt"
      if [ "$E" = aot-notls ] && [ "$calls" -lt 1000 ]; then
        echo "peak.sh: aot-notls has only $calls calls to eco_bump_state: the switches did not reach the backend; NOT recorded"
        FAILED="$FAILED $E"; continue
      fi ;;
  esac
  sha=$(python3 -I "$BIN/peak-to-csv.py" "$TMP/bench/build/results.json" "$OUT/$RUN_ID.csv" "$E" \
        "$TMP/bench/build/bench.mlir" "$ASSERTIONS") || { FAILED="$FAILED $E"; continue; }
  [ $rc = 0 ] || echo "peak.sh: engine $E: a workload's check failed (rc $rc); recorded with ok=false"
  SHAS="$SHAS $E:$sha"; DONE="$DONE $E"
  mkdir -p "$OUT/raw" && gzip -c "$TMP/$E.txt" > "$OUT/raw/$RUN_ID-$E.txt.gz"
done
[ -n "$DONE" ] || { echo "peak.sh: nothing recorded"; exit 1; }
python3 -I - "$INDEX" "$RUN_ID" "$LABEL" "$MACHINE" "$("$BIN/tree-hash.sh")" "$DONE" "$SET" \
  "${ECO_RUN:-}" "$SHAS" "$load" "$LOADS" "$CACHE" "$ASSERTIONS" <<'PY'
import csv, datetime, hashlib, os, sys
index, run_id, label, machine, tree, engines, wset, eco_run, shas, load, loads, cache, assertions = sys.argv[1:]
def sha16(p):
    return hashlib.sha256(open(p, "rb").read()).hexdigest()[:16] if p and os.path.exists(p) else "-"
row = {"run_id": run_id, "timestamp": datetime.datetime.now().isoformat(timespec="seconds"), "label": label,
       "machine": machine, "tree_hash": tree, "llvm_assertions": assertions, "engines": engines.strip(), "set": wset,
       "warmup": 1, "runs": 5, "mlir_sha256": shas.strip(),
       "eco_boot_native": sha16("/work/build/runtime/src/codegen/eco-boot-native"), "eco_run": sha16(eco_run),
       "load_1m": load, "engine_loads": loads.strip(), "cache": cache, "file": run_id + ".csv"}
fields = next(csv.reader(open(index)))
with open(index, "a", newline="") as f:
    csv.DictWriter(f, fieldnames=fields, lineterminator="\n").writerow({k: row[k] for k in fields})
PY
echo "== recorded $RUN_ID:$DONE${FAILED:+ (not recorded:$FAILED)}"
# Optimized and dev-mode MLIR are different programs: their engines must not be compared.
first=$(echo $SHAS | tr ' ' '\n' | grep -v '^eco-run-dev' | cut -d: -f2 | sort -u | wc -l)
[ "$first" -le 1 ] || echo "peak.sh: WARNING: the optimized engines compiled different MLIR: $SHAS"
has() { case " $DONE " in *" $1 "*) return 0 ;; esac; return 1; }
cmp() { ECO_BENCH_HIST=$HIST ECO_BENCH_MACHINE=$MACHINE python3 -I "$BIN/compare.py" peak "$RUN_ID" "$@"; }
if has aot && has aot-notls; then cmp aot-notls aot; fi
if has eco-run; then
  for b in aot-notls aot; do if has $b; then cmp eco-run $b; fi; done
fi
if has eco-run-eager && has aot; then cmp eco-run-eager aot; fi
if has eco-run-dev-O0 && has eco-run-dev-O2; then cmp eco-run-dev-O0 eco-run-dev-O2; fi
[ -z "$FAILED" ]
```

### B.8 `bin/compare.py`

```python
#!/usr/bin/env python3
"""compare.py: reads the eco-run history (local-dev/bench-run-history/README.md).

  compare.py startup <old-run-id> <new-run-id>
      Two start-up sessions side by side, row by row (program, probe, mode, engine).
  compare.py peak <run-id> <engine> <base-engine> [--base-run <run-id>]
      Per-workload time ratios engine / base-engine (median ms), their geometric mean over all
      workloads and per jit-core category, the workloads beyond 1.15, and the workloads that are
      `ok` on one side only.
  compare.py rules [--startup <id>] [--startup-o2 <id>] [--peak <id>] [--peak-tls <id>]
                   [--peak-dev <id>] [--selfbuild-base <id>] [--selfbuild-tls <id>]
                   [--lazy-engine E] [--eager-engine E]
                   [--sp-off <id>] [--sp-plan <id>] [--sp-refs <id>] [--sp-threads <id>,<id>,..]
      Evaluates the decision rules of plans/eco-run-jit-01-baselines.md ("Decision rules") on the
      sessions given. Each rule prints its numbers and one verdict: GO / NO-GO, PASS / FAIL, a
      choice (SP-1, SP-2), or "not evaluated" when an input it needs is missing (a session, a row, a
      value). A missing input never decides a rule. Options take `--name value` or `--name=value`.
      --lazy-engine/--eager-engine (default eco-run, eco-run-eager) choose the pair LZ-S and LZ-L
      read (ecoc-lazy, ecoc-eager: sub-plan 05's measurement). --sp-*: sub-plan 06's rules SP-1 to
      SP-4 (06 Design 11) for any program in the sessions, from start-up sessions run with
      --eco-run-flags=--speculate=<p> (--sp-refs only while 06's refs exists; for SP-2 with
      --jit-threads=<T> and the default policy) through the --lazy-engine/--eager-engine pair;
      SP-4 is "not evaluated" until sub-plan 06 step 8 fills it.
  compare.py pauses <run-id>
      The lazy pause profile of every work probe's eco-run, ecoc-lazy row of a start-up session
      (count, total, before main, longest, buckets, before the first output): information, no
      verdict; reads a --pause-timeline session too.
  compare.py predict --startup <id> [--threads <n>]
      What the AOT rows of a session predict for the lazy engine on its work probes (D-8): not a
      rule, no verdict. Needs aot and aot-profile rows of the same work probe and mode (and uses
      aot-serial's short-probe row when there is one).

Rows measured on LLVMs of different assertion modes (column llvm_assertions, D-9, master ruling
M31 U4) are never compared: every command refuses such a set of sessions, exit 1.

The history is ECO_BENCH_HIST or this script's parent folder; the machine is ECO_BENCH_MACHINE or
<history>/machine-name, as in the other histories.
"""
import csv, math, os, statistics, sys

BIN = os.path.dirname(os.path.abspath(__file__))
HIST = os.environ.get("ECO_BENCH_HIST") or os.path.dirname(BIN)   # a scratch history for checks
MACHINE = os.environ.get("ECO_BENCH_MACHINE") or open(os.path.join(HIST, "machine-name")).read().strip()
SELFBUILD_BASE = os.path.join(HIST, "..", "bench-history", "selfbuild", MACHINE, "selfbuild.csv")
SELFBUILD_TLS = os.path.join(HIST, "tls-selfbuild", MACHINE, "selfbuild.csv")
SELFBUILD_ASSERTIONS = os.path.join(HIST, "tls-selfbuild", MACHINE, "assertions.csv")   # D-9, both arms
RULE_OPTS = ("startup", "startup-o2", "peak", "peak-tls", "peak-dev", "selfbuild-base", "selfbuild-tls",
             "lazy-engine", "eager-engine", "sp-off", "sp-plan", "sp-refs", "sp-threads")
# LZ-S bars: lazy exit / eager exit on the short probes, by program and mode (D-7).
LZS_BARS = {("compiler", "dev"): 0.60, ("compiler", "optimized"): 0.40,
            ("bench", "dev"): 0.80, ("bench", "optimized"): 0.80,
            ("hello", "dev"): 1.10, ("hello", "optimized"): 1.10}
LZL_RATIO, LZL_SLACK_S = 1.10, 0.25   # LZ-L: lazy exit <= 1.10 x eager exit + 0.25 s on every work probe
WORK = ("work-small", "work-large")
# Sub-plan 06's rules SP-1 to SP-4 (06 Design 11), for any program in the sessions (M35r; 07 applies
# them to the compiler, 06 step 9 to Bench and Hello through ecoc-lazy/ecoc-eager):
SP_SHORT = (("hello", "run"), ("bench", "list"), ("compiler", "version"), ("compiler", "help"))   # SP-1 (c)
SP_WORK = (("bench", "ep1"), ("bench", "bt"), ("bench", "ep"), ("compiler", "self"))   # SP-1 (b), SP-2's E(T)
SP_REPORTED = (("compiler", "make-hello"),)   # LZ-L printed, not used (M35r)
SP_Q = (("hello", "run"), ("bench", "list"), ("bench", "ep1"), ("compiler", "version"), ("compiler", "help"))
SP_EXIT, SP_EXIT_SLACK_S, SP_REFS_GAIN = 1.05, 0.05, 0.97
SP2_EXIT, SP2_RSS = 1.05, 1.5
SP3_WAIT_S = 0.5
SP_DEFAULT = "plan"   # 15's provisional kDefaultSpeculatePolicy (M35s), used by SP-3 until SP-1 decides

FAILED = []   # rules or comparisons that printed FAIL; the exit status is 1 when any did


class NotEvaluated(Exception):
    """An input a rule needs is missing; the rule prints `not evaluated (<reason>)`."""


class ModesDiffer(Exception):
    """Sessions measured on LLVMs of different assertion modes (D-9, M31 U4): never compared, never
    turned into `not evaluated`; main exits 1 with the message."""


def die(msg):
    sys.exit(f"compare.py: {msg}")


def fnum(s):
    try:
        return float(s) if s not in ("", None) else None
    except ValueError:
        return None


def assertion_mode(rows, what):
    """The one llvm_assertions value (ON or OFF) of a session's rows; NotEvaluated when a row has none
    or the rows disagree."""
    modes = {r.get("llvm_assertions") or "" for r in rows}
    if len(modes) != 1 or "" in modes:
        raise NotEvaluated(f"{what}: no single LLVM assertion mode in its rows ({' '.join(sorted(modes)) or 'no rows'})")
    return modes.pop()


def same_assertions(*sessions):
    """sessions: (what, mode) pairs. Raises ModesDiffer unless every mode is the same."""
    if len({m for _, m in sessions}) > 1:
        raise ModesDiffer("LLVM assertion modes differ: " + ", ".join(f"{w} {m}" for w, m in sessions)
                          + "; rows of different modes are never compared (D-9)")


def selfbuild_assertions(run_id):
    """The assertion mode tls-selfbuild.sh recorded for a self-build session (its own, or with
    --note-base the base session's); NotEvaluated when none is recorded."""
    if os.path.exists(SELFBUILD_ASSERTIONS):
        rows = [r for r in csv.DictReader(open(SELFBUILD_ASSERTIONS)) if r["run_id"] == run_id]
        if rows:
            return assertion_mode(rows, run_id)
    raise NotEvaluated(f"no LLVM assertion mode recorded for self-build {run_id} in {SELFBUILD_ASSERTIONS}")


def startup_rows(run_id):
    """{(program, probe, mode, engine): row} of a start-up session."""
    p = os.path.join(HIST, "startup", MACHINE, run_id + ".csv")
    if not os.path.exists(p):
        raise NotEvaluated(f"no start-up session {p}")
    return {(r["program"], r["probe"], r["mode"], r["engine"]): r for r in csv.DictReader(open(p))}


def index_row(kind, run_id):
    p = os.path.join(HIST, kind, MACHINE, "runs.csv")
    if os.path.exists(p):
        for r in csv.DictReader(open(p)):
            if r["run_id"] == run_id:
                return r
    return None


def peak_rows(run_id):
    p = os.path.join(HIST, "peak", MACHINE, run_id + ".csv")
    if not os.path.exists(p):
        raise NotEvaluated(f"no peak session {p}")
    out = {}
    for r in csv.DictReader(open(p)):
        out.setdefault(r["engine"], {})[r["name"]] = r
    return out


def categories():
    cats = {}
    for line in open(os.path.join(BIN, "jit-core.txt")):
        if line.strip() and not line.startswith("#"):
            name, cat = line.split()
            cats[name] = cat
    return cats


def geomean(xs):
    xs = list(xs)
    return math.exp(sum(math.log(x) for x in xs) / len(xs)) if xs else None


def f3(x):
    return "n/a" if x is None else f"{x:.3f}"


def ratios(run_id, engine, base, base_run=None):
    """(ratios, mismatch): ratios is {workload: engine_ms / base_ms} over workloads ok on both sides;
    mismatch lists the workloads present on both sides whose `ok` differs, or present on one side
    only. A rule that compares two engines FAILS (or is invalid) when mismatch is not empty: a
    workload that is wrong on one side must never drop silently out of a geometric mean."""
    rows = peak_rows(run_id)
    brows = peak_rows(base_run) if base_run else rows
    if engine not in rows:
        raise NotEvaluated(f"{run_id} has no engine {engine}")
    if base not in brows:
        raise NotEvaluated(f"{base_run or run_id} has no engine {base}")
    e, b = rows[engine], brows[base]
    same_assertions((f"{run_id}/{engine}", assertion_mode(e.values(), f"{run_id}/{engine}")),
                    (f"{base_run or run_id}/{base}", assertion_mode(b.values(), f"{base_run or run_id}/{base}")))
    out, mismatch = {}, []
    for name in sorted(set(e) | set(b)):
        r, s = e.get(name), b.get(name)
        if not (r and s) or r["ok"] != s["ok"]:
            mismatch.append(f"{name} ({engine} {r['ok'] if r else 'absent'}, {base} {s['ok'] if s else 'absent'})")
            continue
        rm, bm = fnum(r["median_ms"]), fnum(s["median_ms"])
        if r["ok"] == "true" and rm and bm:
            out[name] = rm / bm
    if not out:
        raise NotEvaluated(f"no workload ok on both {engine} and {base}")
    return out, mismatch


def summarize(rs, mismatch):
    cats = categories()
    lines = [f"  all workloads ({len(rs)}): geomean {f3(geomean(rs.values()))}"]
    for cat in sorted(set(cats.values())):
        xs = [v for k, v in rs.items() if cats.get(k) == cat]
        if xs:
            lines.append(f"  {cat} ({len(xs)}): geomean {f3(geomean(xs))}")
    far = sorted(((v, k) for k, v in rs.items() if v > 1.15), reverse=True)
    lines.append(f"  beyond 1.15: {len(far)}" + "".join(f"\n    {k} {v:.2f}" for v, k in far[:10]))
    lines.append(f"  ok on one side only: {len(mismatch)}" + "".join(f"\n    {m}" for m in mismatch))
    return "\n".join(lines)


def cmd_startup(old, new):
    a, b = startup_rows(old), startup_rows(new)
    same_assertions((old, assertion_mode(a.values(), old)), (new, assertion_mode(b.values(), new)))
    cols = ["ttfo_s", "total_s", "fe_s", "parse_s", "mlir_pipeline_s", "plan_s", "llvm_backend_s", "link_s",
            "start_s", "to_main_s", "backend_wall_s", "first_output_s", "exit_s", "run_rss_kb", "ops_share_exit",
            "pauses", "pause_s", "pause_max_s"]
    for key in sorted(set(a) | set(b)):
        ra, rb = a.get(key), b.get(key)
        print("/".join(key) + ("" if ra and rb else "  (in one session only)"))
        if ra and rb and ra["mlir_sha256"] != rb["mlir_sha256"]:
            print("  note: different MLIR (mlir_sha256); phase times measure different work")
        if ra and rb and ra["fe_tool"] != rb["fe_tool"]:
            print("  note: different front ends (fe_tool); fe_s and the totals do not compare")
        if ra and rb and ra["status"] != rb["status"]:
            print(f"  note: status {ra['status']} -> {rb['status']}")
        for c in cols:
            va, vb = fnum(ra and ra.get(c)), fnum(rb and rb.get(c))
            if va is None and vb is None:
                continue
            d = f"{vb - va:+.3f} ({100 * (vb - va) / va:+.1f} %)" if va and vb is not None else ""
            print(f"  {c:16s} {'' if va is None else f'{va:.3f}':>12s} {'' if vb is None else f'{vb:.3f}':>12s}  {d}")


def cmd_peak(run_id, engine, base, base_run):
    if base_run:
        ta, tb = index_row("peak", base_run), index_row("peak", run_id)
        if not (ta and tb) or ta["tree_hash"] != tb["tree_hash"]:
            print(f"note: {base_run} and {run_id} do not have the same tree hash")
    rs, mismatch = ratios(run_id, engine, base, base_run)
    print(f"{engine} / {base} in {run_id}" + (f" (base from {base_run})" if base_run else ""))
    print(summarize(rs, mismatch))
    if mismatch:
        print("FAIL: the two engines' ok sets differ; the geometric means above leave those workloads out")
        FAILED.append("peak")


def selfbuild_median(path, run_id):
    if not os.path.exists(path):
        raise NotEvaluated(f"no {path}")
    walls = [fnum(r["wall_s"]) for r in csv.DictReader(open(path)) if r["run_id"] == run_id]
    walls = [w for w in walls if w]
    if not walls:
        raise NotEvaluated(f"no self-build runs {run_id} in {path}")
    return statistics.median(walls)


def need(row, *cols):
    """The named float columns of a start-up row; NotEvaluated if the row or any value is missing or
    the row's status is not ok."""
    if row is None:
        raise NotEvaluated("row missing")
    what = "/".join((row["program"], row["probe"], row["mode"], row["engine"]))
    if row["status"] != "ok":
        raise NotEvaluated(f"{what} has status {row['status']}")
    vals = [fnum(row.get(c)) for c in cols]
    if any(v is None for v in vals):
        raise NotEvaluated(f"{what} lacks " + ", ".join(c for c, v in zip(cols, vals) if v is None))
    return vals


def rule(title, fn, o):
    print(title)
    try:
        fn(o)
    except NotEvaluated as e:
        print(f"  => not evaluated ({e})")


def speculate_flag(ix):
    """The policy a session's --eco-run-flags chose with --speculate=<p> (the last wins), or None."""
    ps = [f.split("=", 1)[1] for f in ix.get("eco_run_flags", "").split() if f.startswith("--speculate=")]
    return ps[-1] if ps else None


def session(o, k, policy=None):
    """A start-up session given as --<k>, checked: cache off (no --cache-dir in eco_run_flags), no
    pause timeline, the default unit cap (no --unit-max-ops), and the speculation policy: the
    default (no --speculate=) unless `policy` names the one the session must have chosen ("*": any,
    for SP-2, whose sessions may name the default policy explicitly). Returns (rows, index row)."""
    if not o.get(k):
        raise NotEvaluated(f"needs --{k}")
    ix = index_row("startup", o[k])
    if ix is None:
        raise NotEvaluated(f"{o[k]} not in startup runs.csv")
    if "--cache-dir" in ix.get("eco_run_flags", ""):
        raise NotEvaluated(f"{o[k]} ran eco-run with a cache directory ({ix['eco_run_flags']})")
    if ix.get("pause_timeline") == "1":
        raise NotEvaluated(f"{o[k]} ran with the pause timeline (timings perturbed)")
    if ix.get("unit_max_ops"):
        raise NotEvaluated(f"{o[k]} ran with ECO_JIT_UNIT_MAX_OPS={ix['unit_max_ops']}, not the default unit cap")
    if policy != "*" and speculate_flag(ix) != policy:
        raise NotEvaluated(f"{o[k]} ran with --speculate={speculate_flag(ix) or '<default>'}"
                           f", this rule needs {'--speculate=' + policy if policy else 'the default policy'}")
    return startup_rows(o[k]), ix


def pairs(rows, engine, base, classes):
    """[(key3, engine row, base row)] for every (program, probe, mode) of the given probe classes that
    has rows of both engines; key3 = (program, probe, mode)."""
    out = []
    for (p, q, m, e), r in sorted(rows.items()):
        if e == engine and r["class"] in classes and (p, q, m, base) in rows:
            out.append(((p, q, m), r, rows[(p, q, m, base)]))
    return out


def r10(o):
    if not o.get("peak-tls"):
        raise NotEvaluated("needs --peak-tls")
    rs, mismatch = ratios(o["peak-tls"], "aot-notls", "aot")
    print(summarize(rs, mismatch))
    if mismatch:
        print("  => FAIL: the ok sets differ (see above); no GO/NO-GO until a session has equal ok sets")
        FAILED.append("R-12")
        return
    g = geomean(rs.values())
    sb = None
    if o.get("selfbuild-base") and o.get("selfbuild-tls"):
        same_assertions(("--selfbuild-base", selfbuild_assertions(o["selfbuild-base"])),
                        ("--selfbuild-tls", selfbuild_assertions(o["selfbuild-tls"])),
                        ("--peak-tls", assertion_mode([r for e in peak_rows(o["peak-tls"]).values()
                                                       for r in e.values()], o["peak-tls"])))
        b = selfbuild_median(SELFBUILD_BASE, o["selfbuild-base"])
        t = selfbuild_median(SELFBUILD_TLS, o["selfbuild-tls"])
        sb = (t - b) / b
    print(f"  suite geomean {g:.4f}; self-build " + ("not measured" if sb is None else f"{100 * sb:+.1f} %"))
    if g >= 1.03 or (sb is not None and sb >= 0.03):
        print("  => GO")
    elif sb is None:
        raise NotEvaluated("the suite is under 1.03 and the self-build arm has no sessions")
    else:
        print("  => NO-GO")


def b03(o):
    rows, _ = session(o, "startup")
    results = []
    for (p, q, m), e, a in pairs(rows, "eco-run", "aot", ("short",)):
        try:
            t, first = need(e, "to_main_s", "first_output_s")
            mlir = sum(need(a, "parse_s", "mlir_pipeline_s"))
            build, afirst = need(a, "backend_wall_s", "first_output_s")
        except NotEvaluated as x:
            print(f"  {p}/{q}/{m}: not evaluated ({x})")
            continue
        bar1, bar2 = 1.5 * mlir + 0.25, build + afirst
        ok = t <= bar1 and first <= bar2
        results.append(ok)
        print(f"  {p}/{q}/{m}: to main {t:.3f} s (bar 1.5 x aot's parse + MLIR pipeline {mlir:.3f} s + 0.25 s ="
              f" {bar1:.3f} s); first output {first:.3f} s (bar aot's lowering + first output {bar2:.3f} s)"
              f" => {'PASS' if ok else 'FAIL'}")
    if not results:
        raise NotEvaluated("no short probe with ok eco-run and aot rows")
    print("  => " + ("PASS" if all(results) else "FAIL"))
    if not all(results):
        FAILED.append("B-07")


def t08(o):
    results, arms = [], set()   # arms: "run time", "lowering" (each evaluated arm adds itself)
    if o.get("peak"):
        for engine, base in (("eco-run", "aot"), ("eco-run", "aot-notls"), ("eco-run-eager", "aot")):
            try:
                rs, mismatch = ratios(o["peak"], engine, base)
            except NotEvaluated as e:
                print(f"  peak {engine} / {base}: not evaluated ({e})")
                continue
            print(f"  peak {engine} / {base}:")
            print(summarize(rs, mismatch))
            if (engine, base) == ("eco-run", "aot"):
                g = geomean(rs.values())
                ok = not mismatch and g <= 1.10
                results.append(ok)
                arms.add("run time")
                print(f"  run time: geomean {g:.3f} (bar 1.10), ok sets " + ("equal" if not mismatch else "DIFFER")
                      + f" => {'PASS' if ok else 'FAIL'}")
    if o.get("startup"):
        rows, ix = session(o, "startup")
        threads = f"--jit-threads={ix.get('cores')}"
        if threads not in ix.get("eco_run_flags", "").split():
            print(f"  lowering: not evaluated ({o['startup']} did not pass {threads}: eager and aot must use the"
                  " same number of threads)")
        else:
            seen = set()
            for (p, q, m), e, a in pairs(rows, "eco-run-eager", "aot", ("short",)):
                if (p, m) in seen:
                    continue
                try:
                    tm, st = need(e, "to_main_s", "start_s")
                    (ab,) = need(a, "backend_wall_s")
                except NotEvaluated as x:
                    print(f"  lowering {p}/{m}: not evaluated ({x})")
                    continue
                seen.add((p, m))
                ok = tm - st <= 1.10 * ab
                results.append(ok)
                arms.add("lowering")
                print(f"  lowering {p}/{m}: eco-run --eager ready to run after {tm - st:.2f} s (to main {tm:.2f} s minus"
                      f" runtime start {st:.2f} s), aot lowering and link {ab:.2f} s, ratio {(tm - st) / ab:.2f}"
                      f" (bar 1.10) => {'PASS' if ok else 'FAIL'}; information: JIT link + load"
                      f" {f3(fnum(e.get('link_s')))} s, aot link {f3(fnum(a.get('link_s')))} s, units"
                      f" {e.get('plan_units')}, unit work {f3(fnum(e.get('unit_cpu_s')))} s, aot partition work"
                      f" {f3(fnum(a.get('part_cpu_s')))} s")
        for (p, q, m), e, a in pairs(rows, "eco-run", "aot", ("short", "work-small", "work-large")):
            g = rows.get((p, q, m, "eco-run-eager"))
            kb = lambda r: f3(fnum(r.get("run_rss_kb")) and fnum(r.get("run_rss_kb")) / (1 << 20)) if r else "n/a"
            print(f"  memory {p}/{q}/{m} (information): peak RSS eco-run {kb(e)} GiB, --eager {kb(g)} GiB,"
                  f" aot lowering {f3(fnum(a.get('backend_rss_kb')) and fnum(a.get('backend_rss_kb')) / (1 << 20))} GiB,"
                  f" aot run {kb(a)} GiB")
    if not all(results):
        print("  => FAIL")
        FAILED.append("T-05")
    elif arms != {"run time", "lowering"}:
        raise NotEvaluated("needs both arms: --peak with eco-run and aot rows, and --startup with eco-run-eager"
                           " and aot rows run with --jit-threads=<cores>; evaluated: " + (", ".join(sorted(arms)) or "none"))
    else:
        print("  => PASS")


def lz_engines(o):
    return o.get("lazy-engine") or "eco-run", o.get("eager-engine") or "eco-run-eager"


def lzs(o):
    rows, _ = session(o, "startup")
    results, compiler = [], False
    le, ee = lz_engines(o)
    for (p, q, m), lazy, eager in pairs(rows, le, ee, ("short",)):
        try:
            (tl,) = need(lazy, "exit_s")
            (te,) = need(eager, "exit_s")
        except NotEvaluated as x:
            print(f"  {p}/{q}/{m}: not evaluated ({x})")
            continue
        if lazy["mlir_sha256"] != eager["mlir_sha256"]:
            print(f"  {p}/{q}/{m}: not evaluated (different MLIR)")
            continue
        bar = LZS_BARS[(p, m)]
        ok = tl <= bar * te
        results.append(ok)
        compiler |= p == "compiler"
        print(f"  {p}/{q}/{m}: lazy {tl:.3f} s, eager {te:.3f} s, ratio {tl / te:.2f} (bar {bar:.2f}); to main"
              f" {f3(fnum(lazy.get('to_main_s')))} / {f3(fnum(eager.get('to_main_s')))} s; lowered ops"
              f" {f3(fnum(lazy.get('ops_share_exit')))}; pauses {lazy.get('pauses')} ({f3(fnum(lazy.get('pause_s')))} s)"
              f" => {'PASS' if ok else 'FAIL'}")
    if not results:
        raise NotEvaluated(f"no short probe with ok {le} and {ee} rows")
    if not all(results):
        print("  => FAIL")
        FAILED.append("LZ-S")
    elif not compiler:
        raise NotEvaluated("the evaluated rows pass, but there are no compiler rows (needs a bootstrap)")
    else:
        print("  => PASS")


def lzl(o):
    rows, _ = session(o, "startup")
    results, self_seen = [], False
    le, ee = lz_engines(o)
    for (p, q, m), lazy, eager in pairs(rows, le, ee, WORK):
        try:
            (tl,) = need(lazy, "exit_s")
            (te,) = need(eager, "exit_s")
        except NotEvaluated as x:
            print(f"  {p}/{q}/{m}: not evaluated ({x})")
            continue
        bar = LZL_RATIO * te + LZL_SLACK_S
        ok = tl <= bar
        results.append(ok)
        self_seen |= (p, q) == ("compiler", "self")
        f = fnum(lazy.get("ops_share_exit"))
        a = rows.get((p, q, m, "aot"))   # its lowering columns are the same on every probe row
        s = rows.get((p, "version" if p == "compiler" else "list", m, "aot-serial"))   # short probes only
        pred = []
        if f is not None and a and fnum(a.get("part_cpu_s")):
            pred.append(f"{f * fnum(a['part_cpu_s']):.1f} s from aot's partition work")
        if f is not None and s and fnum(s.get("llvm_backend_s")):
            pred.append(f"{f * fnum(s['llvm_backend_s']):.1f} s from aot-serial's backend")
        print(f"  {p}/{q}/{m}: lazy {tl:.2f} s, eager {te:.2f} s, ratio {tl / te:.3f} (bar {LZL_RATIO} x eager +"
              f" {LZL_SLACK_S} s = {bar:.2f} s) => {'PASS' if ok else 'FAIL'}")
        print(f"    lazy: pauses {lazy.get('pauses')} ({f3(fnum(lazy.get('pause_s')))} s, max"
              f" {f3(fnum(lazy.get('pause_max_s')))} s), lowered ops {f3(f)}; serial model of the pauses: "
              + ("; ".join(pred) or "no aot rows"))
    if not results:
        raise NotEvaluated(f"no work probe with ok {le} and {ee} rows")
    if not all(results):
        print("  => FAIL")
        FAILED.append("LZ-L")
    elif not self_seen:
        raise NotEvaluated("the evaluated rows pass, but compiler/self was not evaluated (needs a bootstrap)")
    else:
        print("  => PASS")


def cmd_pauses(run_id):
    """The lazy pause profile of a start-up session's work probes (information; formerly printed by
    rule R-14a, which master ruling M35l replaced by sub-plan 06's SP rules). Reads any session, a
    --pause-timeline one included (its pause_hist and before-first-output columns)."""
    rows = startup_rows(run_id)
    seen = 0
    for (p, q, m, e), r in sorted(rows.items()):
        if e not in ("eco-run", "ecoc-lazy") or r["class"] not in WORK:
            continue
        t, ps = fnum(r.get("exit_s")), fnum(r.get("pause_s"))
        if r["status"] != "ok" or t is None or ps is None:
            print(f"{p}/{q}/{m}/{e}: status {r['status']}, no pause data")
            continue
        seen += 1
        g = rows.get((p, q, m, "eco-run-eager" if e == "eco-run" else "ecoc-eager"))
        pre = r.get("pauses_pre_output")
        print(f"{p}/{q}/{m}/{e}: exit {t:.2f} s, pauses {r.get('pauses')} ({ps:.2f} s = {100 * ps / t:.1f} %; before"
              f" main {r.get('pauses_main')}; max {f3(fnum(r.get('pause_max_s')))} s; buckets <1ms/1-10/10-100/"
              f"0.1-1s/>=1s {r.get('pause_hist') or 'n/a'}"
              + (f"; before first output {pre} ({f3(fnum(r.get('pause_pre_output_s')))} s)" if pre else "")
              + f"); exit without pauses {t - ps:.2f} s; eager {f3(fnum(g.get('exit_s')) if g else None)} s;"
              f" speculation {r.get('speculate') or 'n/a'}, units {r.get('spec_units') or 0} lowered ahead,"
              f" {r.get('spec_used') or 0} used")
    if not seen:
        die(f"pauses: {run_id} has no ok eco-run or ecoc-lazy row of a work probe")


def r12b_verdict(o, say=lambda line: None):
    """R-14b's verdict, "GO", "NO-GO" or "NO-GO (dev at -O2)"; raises NotEvaluated. Both sessions are
    dev mode; the second ran with --eco-run-flags=-O2 (the last -O wins). The guest's own work of a
    run is exit_s - to_main_s - pause_s: the time not spent before main or waiting for lowering."""
    s0, _ = session(o, "startup")
    s2, ix2 = session(o, "startup-o2")
    if "-O2" not in ix2.get("eco_run_flags", "").split():
        raise NotEvaluated(f"{o['startup-o2']} did not run eco-run with -O2")
    gains, worst, seen_long = [], 0.0, False
    for (p, q, m, e), r0 in sorted(s0.items()):
        r2 = s2.get((p, q, m, e))
        if e != "eco-run" or m != "dev" or r2 is None:
            continue
        try:
            t0, main0, ps0 = need(r0, "exit_s", "to_main_s", "pause_s")
            t2, main2, ps2 = need(r2, "exit_s", "to_main_s", "pause_s")
        except NotEvaluated as x:
            say(f"  {p}/{q}: {x}")
            continue
        if r0["mlir_sha256"] != r2["mlir_sha256"]:
            say(f"  {p}/{q}: different MLIR in the two sessions; left out")
            continue
        w0, w2 = t0 - main0 - ps0, t2 - main2 - ps2
        worst = max(worst, t2 / t0)
        prof = s0.get((p, q, m, "aot-profile"))
        share = f3(fnum(prof.get("program_share"))) if prof else "n/a"
        say(f"  {p}/{q} ({r0['class']}): exit -O0 {t0:.2f} s, -O2 {t2:.2f} s (-O2/-O0 {t2 / t0:.3f}); guest work"
            f" -O0 {w0:.2f} s, -O2 {w2:.2f} s; pauses -O0 {ps0:.2f} s, -O2 {ps2:.2f} s; time in program code"
            f" (aot -O0 profile) {share}")
        if r0["class"] == "work-large":
            seen_long = True
            gains.append(((w0 - w2), (w0 - w2) / t0, f"{p}/{q}"))
    if o.get("peak-dev"):
        try:
            rs, mismatch = ratios(o["peak-dev"], "eco-run-dev-O0", "eco-run-dev-O2")
            say(f"  jit-core peak -O0 / -O2 (information): geomean {f3(geomean(rs.values()))}"
                + (" (ok sets differ)" if mismatch else ""))
        except NotEvaluated as x:
            say(f"  jit-core peak: {x}")
    if not seen_long:
        raise NotEvaluated("needs dev eco-run rows of a work-large probe in both sessions")
    best = max(gains, key=lambda g: g[1])
    say(f"  best gain of -O2 code on a long run: {best[2]} {best[0]:.2f} s = {100 * best[1]:.1f} % of its -O0 exit"
        f" (bars 1.0 s and 10 %); worst -O2/-O0 exit over all dev probes {worst:.3f} (no worse: <= 1.05)")
    if best[0] < 1.0 or best[1] < 0.10:
        return "NO-GO"
    return "NO-GO (dev at -O2)" if worst <= 1.05 else "GO"


def r12b(o):
    print(f"  => {r12b_verdict(o, print)}")


def sp_rows(o, policy):
    rows, _ = session(o, f"sp-{policy}", policy)
    return rows


def sp1_verdict(o, say=lambda line: None):
    """SP-1 (sub-plan 06 Design 11): the default speculation policy, from sessions run with
    --speculate=off, plan and (only while 06's `refs` exists) refs, through the engine pair LZ-L
    reads (--lazy-engine/--eager-engine). Returns "plan" or "refs"; "plan (stop rule)" when no policy
    passes (b) but plan passes (a) and (c); "bug: <p> output differs from off's" when (a) fails;
    "none" otherwise."""
    le, ee = lz_engines(o)
    pols = ["plan"] + (["refs"] if o.get("sp-refs") else [])
    s = {p: sp_rows(o, p) for p in ["off"] + pols}
    res, q = {}, {}
    for p in pols:
        ok = {"a": True, "b": True, "c": True}
        seen_b = seen_c = False
        q[p] = 0.0
        for (prog, probe, m, e), off in sorted(s["off"].items()):
            if e not in (le, ee) or (prog, probe) not in SP_SHORT + SP_WORK + SP_REPORTED:
                continue
            what = f"{prog}/{probe}/{m}" + ("" if e == le else f" ({e})")
            r = s[p].get((prog, probe, m, e))
            if r is None:
                raise NotEvaluated(f"no {e} row {what} in --sp-{p}")
            if off["status"] != "ok" or not off.get("out_sha256"):
                raise NotEvaluated(f"--sp-off {what} has status {off['status']}")
            if r["status"] != off["status"] or r.get("out_sha256") != off["out_sha256"]:
                ok["a"] = False
                say(f"  {p} {what}: (a) FAIL: status {r['status']}, output {r.get('out_sha256')} against off's"
                    f" {off['out_sha256']}")
                continue
            if e != le:   # (b) and (c) read the lazy rows; the eager rows only (a)
                continue
            (t,) = need(r, "exit_s")
            if (prog, probe) in SP_Q:
                q[p] += t
            if (prog, probe) in SP_SHORT:
                (t0,) = need(off, "exit_s")
                hold = t <= SP_EXIT * t0 + SP_EXIT_SLACK_S
                seen_c, ok["c"] = True, ok["c"] and hold
                say(f"  {p} {what}: (c) exit {t:.3f} s against off's {t0:.3f} s (bar {SP_EXIT} x off +"
                    f" {SP_EXIT_SLACK_S} s) {'holds' if hold else 'FAILS'}")
            else:
                (te,) = need(s[p].get((prog, probe, m, ee)), "exit_s")
                hold = t <= LZL_RATIO * te + LZL_SLACK_S
                used = (prog, probe) in SP_WORK
                if used:
                    seen_b, ok["b"] = True, ok["b"] and hold
                say(f"  {p} {what}: (b) LZ-L lazy {t:.2f} s against eager {te:.2f} s (bar {LZL_RATIO} x eager +"
                    f" {LZL_SLACK_S} s) {'holds' if hold else 'FAILS'}{'' if used else ' (reported, not used)'}")
        if not seen_b or not seen_c:
            raise NotEvaluated(f"--sp-{p}: needs a work probe with {le} and {ee} rows and a short probe"
                               f" (sets of 06 Design 11)")
        res[p] = ok
        say(f"  {p}: (a) {'holds' if ok['a'] else 'FAILS'}, (b) {'holds' if ok['b'] else 'FAILS'},"
            f" (c) {'holds' if ok['c'] else 'FAILS'}; Q = {q[p]:.3f} s")
    bad = [p for p in pols if not res[p]["a"]]
    if bad:
        FAILED.append("SP-1")
        return f"bug: {', '.join(bad)} output differs from off's (stop and report)"
    passing = [p for p in pols if all(res[p].values())]
    if len(passing) == 1:
        return passing[0]
    if len(passing) == 2:
        say(f"  Q(refs) {q['refs']:.3f} s against {SP_REFS_GAIN} x Q(plan) = {SP_REFS_GAIN * q['plan']:.3f} s")
        return "refs" if q["refs"] <= SP_REFS_GAIN * q["plan"] else "plan"
    if not any(res[p]["b"] for p in pols) and res["plan"]["c"]:
        FAILED.append("SP-1")
        return "plan (stop rule: no policy passes LZ-L)"
    FAILED.append("SP-1")
    return "none (report to the master)"


def sp1(o):
    print(f"  => default: {sp1_verdict(o, print)}")


def sp2(o):
    """SP-2 (sub-plan 06): the compile-thread cap, from the optimized work probes (SP_WORK) of sessions
    run with --jit-threads=<T> and the default policy (absent, or named with --speculate=<default>)."""
    if not o.get("sp-threads"):
        raise NotEvaluated("needs --sp-threads <id>,<id>,.. (sessions with --eco-run-flags=--jit-threads=<T>)")
    le, _ = lz_engines(o)
    got, probes = {}, None
    for run in o["sp-threads"].split(","):
        rows, ix = session({"x": run}, "x", "*")
        ts = [f.split("=", 1)[1] for f in ix.get("eco_run_flags", "").split() if f.startswith("--jit-threads=")]
        if not ts or not ts[-1].isdigit():
            raise NotEvaluated(f"{run} did not pass --jit-threads=<T>")
        here = sorted(k for k in SP_WORK if (k[0], k[1], "optimized", le) in rows)
        if not here or (probes is not None and here != probes):
            raise NotEvaluated(f"{run}: needs the same optimized work probes with {le} rows in every session")
        probes = here
        vals = [need(rows[(p, q, "optimized", le)], "exit_s", "run_rss_kb") for p, q in here]
        t, rss = sum(v[0] for v in vals), max(v[1] for v in vals)
        got[int(ts[-1])] = (t, rss)
        print(f"  T = {ts[-1]}: E = {t:.2f} s over {', '.join(p + '/' + q for p, q in here)}, peak RSS"
              f" {rss / (1 << 20):.2f} GiB ({run}, policy {speculate_flag(ix) or 'default'})")
    if 8 not in got:
        raise NotEvaluated("needs a session with --jit-threads=8 (the RSS reference)")
    best = min(t for t, _ in got.values())
    cap = min(T for T, (t, rss) in got.items() if t <= SP2_EXIT * best and rss <= SP2_RSS * got[8][1])
    print(f"  best E {best:.2f} s; the smallest T within {SP2_EXIT} x of it and {SP2_RSS} x T = 8's peak RSS")
    print(f"  => cap: {cap}")


def sp3(o):
    """SP-3 (sub-plan 06): the longest exit wait over the rows of the chosen default policy (SP-1's
    verdict when it names one, else 06's provisional default) is at most 0.5 s."""
    try:
        v = sp1_verdict(o)
    except NotEvaluated:
        v = SP_DEFAULT
    policy = v if v in ("plan", "refs") else SP_DEFAULT
    rows, _ = session(o, f"sp-{policy}", policy)
    le, _ = lz_engines(o)
    waits = [(fnum(r.get("exit_wait_s")), f"{p}/{q}/{m}") for (p, q, m, e), r in sorted(rows.items())
             if e == le and r["status"] == "ok" and (fnum(r.get("speculate")) or 0) > 0
             and fnum(r.get("exit_wait_s")) is not None]
    if not waits:
        raise NotEvaluated(f"--sp-{policy} has no ok {le} rows that speculated")
    w, where = max(waits)
    ok = w <= SP3_WAIT_S
    print(f"  policy {policy}: longest exit wait {w:.3f} s at {where}, over {len(waits)} rows (bar {SP3_WAIT_S} s)")
    print("  => " + ("PASS" if ok else "FAIL"))
    if not ok:
        FAILED.append("SP-3")


def sp4(o):
    """SP-4 (sub-plan 06): the demand thread's slowdown, from the unit logs' `spec` column; sub-plan 06
    step 8 adds it (the unit log has no `spec` column before 06)."""
    raise NotEvaluated("needs the unit logs' spec column (sub-plan 06 step 8 adds SP-4)")


def session_modes(o):
    """(what, mode) for every start-up and peak session given to `rules` whose mode can be read; a
    session that cannot be read is left to the rule that needs it (`not evaluated`)."""
    out = []
    given = [(k, o[k]) for k in ("startup", "startup-o2", "peak", "peak-tls", "peak-dev", "sp-off", "sp-plan",
                                 "sp-refs") if o.get(k)]
    given += [("sp-threads", run) for run in (o.get("sp-threads") or "").split(",") if run]
    for k, run in given:
        try:
            rows = ([r for e in peak_rows(run).values() for r in e.values()] if k.startswith("peak")
                    else startup_rows(run).values())
            out.append((f"--{k} {run}", assertion_mode(rows, run)))
        except NotEvaluated:
            pass
    return out


def cmd_rules(o):
    same_assertions(*session_modes(o))   # before any rule: a mixed set of sessions is refused
    rule("R-12 TLS fast paths (sub-plan 12, master ruling M13): GO if aot-notls / aot all-workload geomean"
         " >= 1.03 (same ok set) or TLS-off self-build >= +3 %", r10, o)
    rule("B-07 start-up (sub-plan 07): every short probe, eco-run to guest main <= 1.5 x aot's parse + MLIR"
         " pipeline + 0.25 s, and first output no later than aot's lowering + first output", b03, o)
    rule("T-05 code and lowering against AOT (sub-plan 05): eco-run / aot run time geomean <= 1.10 with equal ok"
         " sets; eco-run --eager ready to run <= 1.10 x aot's lowering and link at the same thread count", t08, o)
    rule("LZ-S lazy wins short runs: lazy exit <= bar x eager exit (compiler 0.60 dev / 0.40 optimized,"
         " bench 0.80, hello 1.10)", lzs, o)
    rule("LZ-L lazy loses little on work: lazy exit <= 1.10 x eager exit + 0.25 s, every work probe", lzl, o)
    rule("R-14b re-lowering hot code (information for sub-plan 14, whose R-14A rules decide): GO if -O2 code"
         " saves >= 1.0 s and >= 10 % of a long dev run's -O0 exit, unless dev at -O2 is no worse (<= 1.05) on"
         " every dev probe", r12b, o)
    rule("SP-1 speculation policy (sub-plan 06): a policy passes if (a) outputs equal off's, (b) LZ-L holds on the"
         " work probes and (c) short exits <= 1.05 x off + 0.05 s, at -O0 and -O2; refs only if Q(refs) <= 0.97 x"
         " Q(plan)", sp1, o)
    rule("SP-2 compile-thread cap (sub-plan 06, work probes, optimized): the smallest T with E(T) <= 1.05 x the"
         " best and peak RSS <= 1.5 x T = 8's", sp2, o)
    rule("SP-3 exit wait (sub-plan 06): the longest exit wait of the chosen default policy <= 0.5 s", sp3, o)
    rule("SP-4 demand slowdown (sub-plan 06): mu(default) <= 1.25 x mu(off) from the unit logs", sp4, o)


def cmd_predict(o):
    """D-8's model on AOT rows: eager ~ MLIR stages + partition work / threads + link + run;
    lazy >= MLIR stages + (sampled ops share) x serial work + run. Information only."""
    rows, _ = session(o, "startup")
    same_assertions(*session_modes(o))
    t = int(o.get("threads") or 8)
    done = 0
    for (p, q, m, e), pr in sorted(rows.items()):
        if e != "aot-profile" or pr["class"] not in WORK or pr["status"] != "ok":
            continue
        short = "version" if p == "compiler" else "list"
        a, s = rows.get((p, q, m, "aot")), rows.get((p, short, m, "aot-serial"))
        try:
            parse, pipe, part, link, run = need(a, "parse_s", "mlir_pipeline_s", "part_cpu_s", "link_s", "exit_s")
            (f,) = need(pr, "sampled_ops_share")
        except NotEvaluated as x:
            print(f"{p}/{q}/{m}: {x}")
            continue
        serial = min(part, fnum(s.get("llvm_backend_s")) or part) if s and s["status"] == "ok" else part
        eager = parse + pipe + part / t + link + run
        lazy = parse + pipe + f * serial + run
        done += 1
        print(f"{p}/{q}/{m}: run {run:.2f} s; sampled ops share {f:.3f} (a lower bound of the lowered share);"
              f" serial work {serial:.1f} s; eager at {t} threads ~ {eager:.1f} s; lazy >= {lazy:.1f} s; lazy/eager"
              f" >= {lazy / eager:.2f} (LZ-L bar {LZL_RATIO} + {LZL_SLACK_S} s)")
    if not done:
        die("predict: no work probe with ok aot and aot-profile rows")


def main():
    a = sys.argv[1:]
    if not a:
        die(__doc__)
    try:
        if a[0] == "startup" and len(a) == 3:
            cmd_startup(a[1], a[2])
        elif a[0] == "peak" and len(a) in (4, 5, 6):
            base_run = None
            if len(a) == 5 and a[4].startswith("--base-run="):
                base_run = a[4].split("=", 1)[1]
            elif len(a) == 6 and a[4] == "--base-run":
                base_run = a[5]
            elif len(a) != 4:
                die(__doc__)
            cmd_peak(a[1], a[2], a[3], base_run)
        elif a[0] == "pauses" and len(a) == 2:
            cmd_pauses(a[1])
        elif a[0] in ("rules", "predict"):
            o, rest = {}, a[1:]
            allowed = RULE_OPTS if a[0] == "rules" else ("startup", "threads")
            while rest:
                k = rest.pop(0)
                name, eq, v = k[2:].partition("=") if k.startswith("--") else ("", "", "")
                if name not in allowed:
                    die(f"{a[0]}: unknown argument {k}")
                if not eq:
                    if not rest:
                        die(f"{a[0]}: {k} needs a value")
                    v = rest.pop(0)
                o[name] = v
            cmd_rules(o) if a[0] == "rules" else cmd_predict(o)
        else:
            die(__doc__)
    except NotEvaluated as e:
        die(str(e))
    except ModesDiffer as e:
        sys.exit(f"compare.py: {e}")
    sys.exit(1 if FAILED else 0)


if __name__ == "__main__":
    main()
```

### B.9 `bin/tls-selfbuild.sh`

```bash
#!/bin/bash
# tls-selfbuild.sh [--force] [--keep] <label>
# tls-selfbuild.sh --note-base <run-id>
#
# The self-build of the history's TLS probe (tls-selfbuild/README.md): the compiler's own build,
# lowered by eco-boot-native with the TLS fast paths off (ECO_INLINE_BUMP_STATE=0,
# ECO_TLS_ROOT_STACK=0: the code forms the JIT gets once sub-plan 05 has landed), compiles itself cold three times, exactly as
# local-dev/bench-history/bin/selfbuild.sh does; the session goes to tls-selfbuild/<machine>/ instead
# of the self-build history. Compare its median with the self-build history's session of the same
# tree (compare.py rules --selfbuild-base <id> --selfbuild-tls <id>). The two variables change only
# the lowering: nothing else reads them (EcoBackend.cpp bumpStateInlineEnabled, rootStackInlineEnabled).
# Needs a bootstrap of the current tree (build/compiler/build-kernel/bin/eco) and a current build;
# it never builds (--no-build), and selfbuild.sh's fixed-point check refuses a stale bootstrap.
# That the switches reach eco-boot-native is checked by peak.sh's aot-notls guard on the same tree
# (selfbuild.sh lowers the candidate with the same eco-boot-native, selfbuild.sh:61).
# Both sessions' LLVM assertion modes go to tls-selfbuild/<machine>/assertions.csv (D-9, master
# ruling M31 U4): this session's after it is recorded, and the base session's with
# `--note-base <run-id>`, run right after selfbuild.sh recorded it (same tree, same LLVM).
set -u
HIST=$(cd "$(dirname "$0")/.." && pwd)
MACHINE=${ECO_BENCH_MACHINE:-$(cat "$HIST/machine-name" 2>/dev/null)}
OUT=$HIST/tls-selfbuild/$MACHINE
MODE=$("$HIST/bin/llvm-assertions.sh") || exit 2
if [ "${1:-}" = --note-base ]; then
  [ $# = 2 ] || { echo "usage: tls-selfbuild.sh --note-base <self-build history run id>" >&2; exit 2; }
  echo "$2,$MODE" >> "$OUT/assertions.csv"; echo "== noted $2: LLVM assertions $MODE"; exit 0
fi
# One session at a time per history (startup.py and peak.sh take the same lock); fd 9 is
# inherited, so the lock is held until selfbuild.sh exits.
exec 9>"$HIST/.session.lock"
flock -n 9 || { echo "tls-selfbuild.sh: another session of this history is running (.session.lock)" >&2; exit 1; }
export ECO_INLINE_BUMP_STATE=0 ECO_TLS_ROOT_STACK=0
export SELFBUILD_OUT=$OUT
before=$(wc -l < "$OUT/selfbuild.csv")
/work/local-dev/bench-history/bin/selfbuild.sh --no-build "$@" || exit $?
if [ "$(wc -l < "$OUT/selfbuild.csv")" -gt "$before" ]; then
  echo "$(tail -1 "$OUT/selfbuild.csv" | cut -d, -f1),$MODE" >> "$OUT/assertions.csv"
fi
```

### B.10 `bin/llvm-assertions.sh`

```bash
#!/bin/bash
# llvm-assertions.sh [build-dir]: prints ON or OFF, the assertion mode of the LLVM that the build
# tree (default /work/build) was configured with: LLVM_DIR in its CMakeCache.txt, whose
# llvm-config is <LLVM_DIR>/../../../bin/llvm-config (plans/eco-run-jit-01-baselines.md D-9,
# master ruling M31 U4). Exits 2, printing nothing on stdout, when it cannot tell.
set -u
cache=${1:-/work/build}/CMakeCache.txt
dir=$(sed -n 's/^LLVM_DIR:PATH=//p' "$cache" 2>/dev/null)
mode=""
[ -n "$dir" ] && mode=$("$dir/../../../bin/llvm-config" --assertion-mode 2>/dev/null)
case "$mode" in
  ON|OFF) echo "$mode" ;;
  *) echo "llvm-assertions.sh: cannot read the LLVM assertion mode (LLVM_DIR '$dir' in $cache)" >&2; exit 2 ;;
esac
```

### B.11 `bin/selftest.py`

```python
#!/usr/bin/env python3
"""selftest.py: checks startup.py's report and probe functions and compare.py's rules on synthetic
data in a temporary folder (plans/eco-run-jit-01-baselines.md, steps 3 and 6). Needs no binary and
records nothing. Exit 0 when every check passes; else prints the failed checks and exits 1."""
import csv, importlib.util, os, shutil, subprocess, sys, tempfile

BIN = os.path.dirname(os.path.abspath(__file__))
FAILS = []


def check(what, ok):
    if not ok:
        FAILS.append(what)
        print(f"selftest: FAILED {what}")


def load(name):
    spec = importlib.util.spec_from_file_location(name, os.path.join(BIN, name + ".py"))
    m = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(m)
    return m


S = load("startup")
TMP = tempfile.mkdtemp(prefix="eco-run-selftest.", dir="/tmp")


def write(name, text):
    p = os.path.join(TMP, name)
    with open(p, "w") as f:
        f.write(text)
    return p


# ---- part 1: startup.py ----
LAZY = """section,name,seconds,calls
phase,MLIR parse + verify,0.72,2
phase,MLIR lowering pipeline,2.52,1
phase,JIT unit plan,0.05,1
phase,LLVM unit backend,1.9,40
phase,TargetMachine init,0.01,1
phase,JIT link + load,0.3,41
phase,Runtime start,0.02,1
phase,eco-run: process start to guest main,3.9,1
phase,eco-run: process start to exit report,4.4,1
phase,eco-run: functions,0,20000
phase,eco-run: units,0,8000
phase,eco-run: ops,0,1000000
phase,eco-run: units lowered before main,0.4,10
phase,eco-run: functions lowered before main,0,30
phase,eco-run: ops lowered before main,0,20000
phase,eco-run: units lowered after main,1.6,30
phase,eco-run: functions lowered after main,0,170
phase,eco-run: ops lowered after main,0,80000
phase,eco-run: lazy pauses,0.5,30
phase,eco-run: lazy pauses before main,0.01,2
phase,eco-run: longest lazy pause,0.09,1
phase,eco-run: compile threads,0,8
phase,eco-run: lazy,0,1
phase,eco-run: speculation,0,1
phase,eco-run: speculative units lowered,0.7,12
phase,eco-run: speculative units used,0,9
phase,eco-run: speculative units unused,0.2,3
phase,eco-run: speculation exit wait,0.04,1
phase,  JIT link (RuntimeDyld),0.25,41
phase,  some engine detail,9,9
pass,foo,1,1
"""
lazy = write("lazy.csv", LAZY)
cols, problems = S.report(lazy, "eco-run")
check("lazy report has no problems", problems == [])
want = {"parse_s": 0.72, "mlir_pipeline_s": 2.52, "plan_s": 0.05, "llvm_backend_s": 1.91, "link_s": 0.3,
        "start_s": 0.02, "to_main_s": 3.9, "report_exit_s": 4.4, "plan_fns": 20000, "plan_units": 8000,
        "plan_ops": 1000000, "units_main": 10, "fns_main": 30, "ops_main": 20000, "units_exit": 40,
        "fns_exit": 200, "ops_exit": 100000, "fns_share_exit": 0.01, "ops_share_exit": 0.1, "unit_cpu_s": 2.0,
        "pauses": 30, "pause_s": 0.5, "pauses_main": 2, "pause_main_s": 0.01, "pause_max_s": 0.09,
        "jit_threads": 8, "lazy": 1, "speculate": 1, "spec_units": 12, "spec_cpu_s": 0.7, "spec_used": 9,
        "spec_unused": 3, "spec_unused_s": 0.2, "exit_wait_s": 0.04}
check("lazy report columns", all(abs(cols.get(k, -1) - v) < 1e-9 for k, v in want.items()))
bad = write("bad.csv", "\n".join(l for l in LAZY.splitlines() if "ops lowered after" not in l)
            .replace("eco-run: units,0", "eco-run: unitz,0") + "\n")
p = S.report(bad, "eco-run")[1]
check("misspelt and missing rows flagged", p[:1] == ["unknown 'eco-run: unitz'"] and len(p) == 2
      and "'eco-run: units'" in p[1] and "'eco-run: ops lowered after main'" in p[1])
check("eager run reporting lazy 1 flagged", S.report(lazy, "eco-run-eager")[1] == ["eager run reports lazy 1"])
eager_bad = write("eager-bad.csv", LAZY.replace("eco-run: lazy,0,1", "eco-run: lazy,0,0"))
check("eager run lowering after main flagged",
      S.report(eager_bad, "eco-run-eager")[1] == ["eager run did not lower every unit before main"])
eager = write("eager.csv", LAZY.replace("eco-run: lazy,0,1", "eco-run: lazy,0,0")
              .replace("units lowered before main,0.4,10", "units lowered before main,2.0,8000")
              .replace("units lowered after main,1.6,30", "units lowered after main,0,0")
              .replace("eco-run: lazy pauses,0.5,30", "eco-run: lazy pauses,0,0"))
check("eager run reporting speculation flagged",
      S.report(eager, "eco-run-eager")[1] == ["eager run reports speculation"])
eager = write("eager.csv", open(eager).read().replace("eco-run: speculation,0,1", "eco-run: speculation,0,0"))
check("a correct eager report passes", S.report(eager, "eco-run-eager")[1] == [])
AOT = """section,name,seconds,calls
phase,MLIR parse + verify,0.72,1
phase,MLIR lowering pipeline,2.52,1
phase,LLVM backend (EcoSplit: translate + lower per partition),4.9,1
phase,  partition emit (sum over workers),57.98,96
phase,  partition translate (sum over workers),17.42,96
phase,  partition RS4GC (sum over workers),16.48,96
phase,Link (clang++ driver),0.49,1
"""
aot = write("aot.csv", AOT)
cols, problems = S.report(aot, "aot")
check("aot report", problems == [] and cols["link_s"] == 0.49 and cols["llvm_backend_s"] == 4.9
      and abs(cols["part_cpu_s"] - 91.88) < 1e-9 and cols["emit_cpu_s"] == 57.98)
check("aot report read as eco-run is a contract problem", len(S.report(aot, "eco-run")[1]) == 1)
check("no report", S.report(os.path.join(TMP, "none.csv"), "eco-run") == ({}, ["no-report"])
      and S.report(os.path.join(TMP, "none.csv"), "aot") == ({}, []))
err = (b"[timeline] 4.300 7 +lazy pause\n[timeline] 4.310 7 -lazy pause\nguest text\n"
       b"[timeline] 5.000 7 +lazy pause\n[timeline] 5.500 7 -lazy pause\n")
pauses, npre, spre = S.pause_timeline(err, 4.5)
check("pause timeline", pauses == [(4.3, 4.31), (5.0, 5.5)] and npre == 1 and abs(spre - 0.01) < 1e-9)
# The unit log of the ecoc engines (plan 05 Design 18 with plan 06's spec/exit rows and spec column).
write("u.functions.csv", "index,name,unit,ops\n0,eco_main,0,10\n1,f,0,5\n2,g,1,20\n3,h,2,40\n")
write("u.plan.csv", "# eco-run unit plan v1 plan_hash=abc units=3 functions=4 max_ops=4096\n"
      "unit,ops,members,refs\n0,15,0 1,1\n1,20,2,\n2,40,3,\n")
write("u.events.csv", "# eco-run unit events v1 epoch_monotonic_ns=1000000000 level=2 mode=lazy threads=8"
      " plan_hash=abc speculate=plan spec_threads=7\n"
      "unit,trigger,requester_tid,request_s,start_s,lowered_s,published_s,released_s,thread,object_bytes,cache,spec\n"
      "0,start,,0.100000,0.100000,0.150000,0.160000,,0,1000,none,none\n"
      "-1,main,77,0.200000,,,,0.200000,,,,none\n"
      "1,call:2,77,0.300000,0.300000,0.340000,0.350000,0.350000,1,2000,none,none\n"
      "2,spec,,0.250000,0.260000,0.400000,,,2,3000,none,held\n"
      "2,call:3,77,0.500000,0.260000,0.400000,0.515000,0.520000,2,3000,none,held\n"
      "9,somefuturetrigger,,0.6,,,,,,,,\n"
      "-4,exit,77,0.900000,,,,0.950000,3,0,,exit\n")
cols, problems = S.unit_log(os.path.join(TMP, "u"), 900_000_000, 0.55)
want = {"to_main_s": 0.3, "lazy": 1, "jit_threads": 8, "plan_units": 3, "plan_fns": 4, "plan_ops": 75,
        "units_main": 1, "units_exit": 3, "fns_main": 2, "fns_exit": 4, "ops_main": 15, "ops_exit": 75,
        "ops_share_exit": 1.0, "unit_cpu_s": 0.365, "pauses": 2, "pause_s": 0.07, "pause_max_s": 0.05,
        "pauses_main": 0, "pause_main_s": 0, "pauses_pre_output": 1, "pause_pre_output_s": 0.05,
        "speculate": 1, "spec_units": 1, "spec_used": 1, "spec_unused": 0, "spec_cpu_s": 0.14,
        "spec_unused_s": 0, "exit_wait_s": 0.05}
check("unit log columns", problems == [] and cols.get("pause_hist") == "0/0/2/0/0"
      and all(abs(cols.get(k, -1) - v) < 1e-6 for k, v in want.items()))
check("unit log of an eager run that lowered after main flagged",
      S.unit_log(os.path.join(TMP, "u"), 0, None, "ecoc-eager")[1] == ["eager run reports lazy"])
check("no unit log", S.unit_log(os.path.join(TMP, "none"), 0) == ({}, ["no-unit-log"]))
check("pause histogram", S.pause_hist([(0, 0.0005), (1, 1.002), (2, 2.05), (3, 3.5), (4, 5.5), (6, 6.0001)])
      == "2/1/1/1/1")
names = {"Main_main": 10, "List_map": 30, "Dict_get": 60}
script = b"1 a Main_main\n1 b List_map.cold\n1 c eco_alloc\n1 d List_map\n1 e [unknown]\n"
n, share, ops = S.profile_shares(script, names)
check("profile shares", n == 5 and abs(share - 0.6) < 1e-9 and abs(ops - 0.4) < 1e-9)
check("program symbol", S.program_symbol("List_map.llvm.12", names) == "List_map"
      and S.program_symbol("memcpy", names) is None)
check("select probes", S.select_probes("short", ["hello", "bench"]) == [("hello", "run"), ("bench", "list")]
      and ("compiler", "self") in S.select_probes("work", ["compiler"])
      and S.select_probes("bench/ep1", ["bench"]) == [("bench", "ep1")])
stats_out = (b"Hello World!\n\n=== GC Statistics ===\n\n  process cpu 0.007 s\n\n"
             b"[caf-permanent] promoted=1\n")
check("program stdout drops the runtime's exit statistics",
      S.program_stdout(stats_out) == b"Hello World!\n" and S.program_stdout(b"fib 1\n") == b"fib 1\n")
check("eco-run flags", S.eco_run_flags("dev", ["-O=0", "--split-codegen=8"]) == ["-O0"]
      and S.eco_run_flags("optimized", ["-O=0"]) == [])
print("selftest: startup.py " + ("ok" if not FAILS else "FAILED"))
part1 = len(FAILS)

# ---- part 2: compare.py on a synthetic history ----
H = os.path.join(TMP, "hist")
os.makedirs(os.path.join(H, "startup", "m"))
os.makedirs(os.path.join(H, "peak", "m"))
write("hist/machine-name", "m\n")


def session(run, rows, flags="", timeline=0, unit_max_ops=""):
    with open(f"{H}/startup/m/{run}.csv", "w", newline="") as f:
        w = csv.DictWriter(f, fieldnames=S.COLUMNS, lineterminator="\n")
        w.writeheader()
        for r in rows:
            w.writerow({c: r.get(c, "") for c in S.COLUMNS})
    ix = f"{H}/startup/m/runs.csv"
    new = not os.path.exists(ix)
    with open(ix, "a", newline="") as f:
        w = csv.DictWriter(f, fieldnames=S.INDEX, lineterminator="\n")
        if new:
            w.writeheader()
        w.writerow({"run_id": run, "tree_hash": "x", "cores": 24, "eco_run_flags": flags, "pause_timeline": timeline,
                    "unit_max_ops": unit_max_ops})


def row(run, prog, probe, cls, mode, engine, **kw):
    return dict({"run_id": run, "program": prog, "probe": probe, "class": cls, "mode": mode, "engine": engine,
                 "llvm_assertions": "ON", "mlir_sha256": "h", "fe_tool": "eco", "status": "ok"}, **kw)


def rows(run, self_o0=(190.0, 4.1, 50.0), version_o0=(4.2, 4.1, 0.3), mode="ON"):
    aotc = dict(parse_s=0.72, mlir_pipeline_s=2.52, llvm_backend_s=4.90, part_cpu_s=91.9, link_s=0.49,
                backend_wall_s=8.69, backend_rss_kb=3336844)
    out = [
        row(run, "compiler", "version", "short", "dev", "aot", **aotc, exit_s=0.012, first_output_s=0.011,
            run_rss_kb=34000),
        row(run, "compiler", "version", "short", "dev", "aot-serial", llvm_backend_s=60.0, exit_s=0.012),
        row(run, "compiler", "version", "short", "dev", "eco-run", exit_s=version_o0[0], to_main_s=version_o0[1],
            pause_s=version_o0[2], first_output_s=version_o0[0] - 0.05, pauses=12, ops_share_exit=0.02,
            run_rss_kb=3000000),
        row(run, "compiler", "version", "short", "dev", "eco-run-eager", exit_s=15.0, to_main_s=14.9, start_s=0.02,
            parse_s=0.72, mlir_pipeline_s=2.52, plan_s=0.05, llvm_backend_s=5.2, link_s=0.6, pause_s=0,
            run_rss_kb=5000000),
        row(run, "hello", "run", "short", "dev", "aot", parse_s=0.02, mlir_pipeline_s=0.05, llvm_backend_s=0.06,
            link_s=0.03, backend_wall_s=0.165, exit_s=0.009, first_output_s=0.008),
        row(run, "hello", "run", "short", "dev", "eco-run", exit_s=0.21, to_main_s=0.20, first_output_s=0.205,
            pause_s=0),
        row(run, "hello", "run", "short", "dev", "eco-run-eager", exit_s=0.20, to_main_s=0.19, pause_s=0),
        row(run, "compiler", "self", "work-large", "dev", "aot", **aotc, exit_s=136.0),
        row(run, "compiler", "self", "work-large", "dev", "aot-profile", exit_s=140.0, program_share=0.8,
            sampled_ops_share=0.35, samples=100000),
        row(run, "compiler", "self", "work-large", "dev", "eco-run", exit_s=self_o0[0], to_main_s=self_o0[1],
            pause_s=self_o0[2], pauses=9000, pauses_main=4, pause_max_s=0.4, pause_hist="1/2/3/4/0",
            ops_share_exit=0.55),
        row(run, "compiler", "self", "work-large", "dev", "eco-run-eager", exit_s=152.0),
        row(run, "compiler", "make-hello", "work-small", "dev", "eco-run", exit_s=30.0, to_main_s=4.1, pause_s=25.0,
            pauses=5000, ops_share_exit=0.4),
        row(run, "compiler", "make-hello", "work-small", "dev", "eco-run-eager", exit_s=17.0),
    ]
    for r in out:
        r["llvm_assertions"] = mode
    return out


session("s1", rows("s1"))
session("s2", rows("s2", self_o0=(120.0, 5.0, 60.0), version_o0=(5.0, 4.9, 0.3)), flags="-O2")
session("s3", rows("s3"), flags="--jit-threads=24")
session("s4", rows("s4", mode="OFF"))
session("s5", rows("s5"), timeline=1)
session("s6", rows("s6"), unit_max_ops="0")


def sp(run, policy, short, work, wait, outs=None, threads=None, self_rss=None, eager=(17.0, 150.0)):
    """A compiler session for sub-plan 06's rules: short = (version, help) exits; work = (make-hello, self)
    exits of eco-run, eager = theirs of eco-run-eager; the same at both levels."""
    out = []
    for m in ("dev", "optimized"):
        for (probe, cls), t in zip((("version", "short"), ("help", "short"), ("make-hello", "work-small"),
                                    ("self", "work-large")), short + work):
            out.append(row(run, "compiler", probe, cls, m, "eco-run", exit_s=t, pause_s=0.1,
                           out_sha256=(outs or {}).get(probe, probe), speculate={"off": 0, "plan": 1, "refs": 2}[policy],
                           exit_wait_s=wait, run_rss_kb=self_rss))
        for (probe, cls), t in zip((("make-hello", "work-small"), ("self", "work-large")), eager):
            out.append(row(run, "compiler", probe, cls, m, "eco-run-eager", exit_s=t, speculate=0,
                           out_sha256=probe, run_rss_kb=self_rss))
    flags = ("" if threads else f"--speculate={policy}") + (f" --jit-threads={threads}" if threads else "")
    session(run, out, flags=flags.strip())


sp("sp0", "off", (1.0, 1.0), (30.0, 190.0), 0)
sp("spp", "plan", (1.2, 1.0), (12.0, 150.0), 0.2)
sp("spp2", "plan", (1.0, 1.0), (12.0, 150.0), 0.7)
sp("spp3", "plan", (1.0, 1.0), (12.0, 200.0), 0.2)
sp("spr", "refs", (1.08, 1.0), (12.0, 150.0), 0.3)
sp("spr2", "refs", (1.08, 1.0), (12.0, 150.0), 0.3, outs={"make-hello": "other"})
sp("t8", "plan", (1.0, 1.0), (12.0, 150.0), 0.3, threads=8, self_rss=6 << 20)
sp("t16", "plan", (1.0, 1.0), (12.0, 120.0), 0.3, threads=16, self_rss=8 << 20)
sp("t24", "plan", (1.0, 1.0), (12.0, 118.0), 0.3, threads=24, self_rss=10 << 20)
write("hist/peak/m/p1.csv", """engine,name,size,ok,median_ms,mean_ms,fastest_ms,times_ms,peak_mib,llvm_assertions
aot,fib,1,true,100,,,,,ON
aot,binary-trees,1,true,100,,,,,ON
aot,nbody,1,true,100,,,,,ON
aot-notls,fib,1,true,104,,,,,ON
aot-notls,binary-trees,1,true,106,,,,,ON
aot-notls,nbody,1,true,99,,,,,ON
eco-run,fib,1,true,105,,,,,ON
eco-run,binary-trees,1,false,10,,,,,ON
eco-run,nbody,1,true,100,,,,,ON
""")


def compare(*args):
    p = subprocess.run([sys.executable, "-I", os.path.join(BIN, "compare.py")] + list(args),
                       env=dict(os.environ, ECO_BENCH_HIST=H), capture_output=True, text=True)
    return p.returncode, p.stdout + p.stderr


def verdicts(out):
    """{rule id: the text after '=> '} of a `rules` output."""
    v, rule_id = {}, None
    for line in out.splitlines():
        if line and not line.startswith(" "):
            rule_id = line.split()[0]
        elif line.strip().startswith("=> ") and rule_id:
            v[rule_id] = line.strip()[3:]
    return v


rc, out = compare("rules", "--startup=s1")
v = verdicts(out)
check("s1: B-07 FAIL on Hello", v.get("B-07") == "FAIL" and "to main 4.100 s" in out and "= 5.110 s" in out)
check("s1: LZ-S PASS", v.get("LZ-S") == "PASS" and "ratio 0.28" in out and "ratio 1.05" in out)
check("s1: LZ-L FAIL", v.get("LZ-L") == "FAIL" and "ratio 1.765" in out and "ratio 1.250" in out)
check("s1: no R-14a", "R-14a" not in out)
check("s1: not evaluated", all(v.get(k, "").startswith("not evaluated")
                               for k in ("R-12", "T-05", "R-14b", "SP-1", "SP-2", "SP-3", "SP-4")))
check("s1: exit 1", rc == 1)
rc, out = compare("rules", "--startup", "s3")
check("s3: T-05 lowering FAIL", verdicts(out).get("T-05") == "FAIL" and "ratio 1.71 (bar 1.10)" in out)
rc, out = compare("rules", "--startup=s1", "--startup-o2=s2")
check("s1+s2: R-14b GO", verdicts(out).get("R-14b") == "GO" and "compiler/self 80.90 s = 42.6 %" in out
      and "1.190" in out)
rc, out = compare("rules", "--peak=p1", "--peak-tls=p1")
v = verdicts(out)
check("p1: R-12 not evaluated", v.get("R-12", "").startswith("not evaluated") and "geomean 1.0296" in out)
check("p1: T-05 FAIL on ok sets", v.get("T-05") == "FAIL" and "binary-trees (eco-run false, aot true)" in out)
rc, out = compare("rules", "--startup=s1", "--startup-o2=s4")
check("s1+s4: mixed assertion modes refused", rc == 1 and "LLVM assertion modes differ: --startup s1 ON, "
      "--startup-o2 s4 OFF" in out and "B-07" not in out)
rc, out = compare("startup", "s1", "s4")
check("startup s1 s4 refused", rc == 1 and "assertion modes differ" in out)
rc, out = compare("rules", "--startup=s5")
v = verdicts(out)
check("s5: a timeline session feeds no rule", all(
    "pause timeline" in v.get(k, "") for k in ("B-07", "T-05", "LZ-S", "LZ-L", "R-14b")))
rc, out = compare("pauses", "s5")
check("pauses s5", rc == 0 and "compiler/self/dev/eco-run: exit 190.00 s, pauses 9000 (50.00 s = 26.3 %" in out
      and "buckets <1ms/1-10/10-100/0.1-1s/>=1s 1/2/3/4/0" in out and "eager 152.000 s" in out)
v = verdicts(compare("rules", "--startup=s6")[1])
check("s6: a session with a unit cap feeds no rule", all("ECO_JIT_UNIT_MAX_OPS=0" in v.get(k, "")
                                                          for k in ("B-07", "LZ-S", "LZ-L")))
v = verdicts(compare("rules", "--startup=sp0")[1])
check("sp0: a --speculate session is not the default policy", "--speculate=off" in v.get("LZ-S", ""))
rc, out = compare("rules", "--startup=s1", "--lazy-engine=eco-run-eager", "--eager-engine=eco-run")
check("--lazy-engine and --eager-engine", "lazy 15.000 s, eager 4.200 s" in out)
rc, out = compare("rules", "--sp-off=sp0", "--sp-plan=spp", "--sp-refs=spr", "--sp-threads=t8,t16,t24")
v = verdicts(out)
check("SP-1 default refs", v.get("SP-1") == "default: refs" and "plan compiler/version/dev: (c) exit 1.200 s" in out
      and "FAILS" in out and "(b) LZ-L lazy 12.00 s against eager 17.00 s" in out and "(reported, not used)" in out)
check("SP-2 cap 16", v.get("SP-2") == "cap: 16")
check("SP-3 PASS on the chosen policy", v.get("SP-3") == "PASS" and "policy refs: longest exit wait 0.300 s" in out)
check("SP-4 not evaluated before 06", v.get("SP-4", "").startswith("not evaluated"))
check("SP rules exit 0", rc == 0)
rc, out = compare("rules", "--sp-off=sp0", "--sp-plan=spp", "--sp-refs=spr2")
v = verdicts(out)
check("SP-1 output differs: a bug", v.get("SP-1", "").startswith("default: bug: refs") and "(a) FAIL" in out
      and rc == 1)
rc, out = compare("rules", "--sp-off=sp0", "--sp-plan=spp2")
v = verdicts(out)
check("SP-1 plan alone; SP-3 FAIL", v.get("SP-1") == "default: plan" and v.get("SP-3") == "FAIL" and rc == 1)
v = verdicts(compare("rules", "--sp-off=sp0", "--sp-plan=spp3")[1])
check("SP-1 no policy passes LZ-L: plan, stop rule", v.get("SP-1", "").startswith("default: plan (stop rule"))
rc, out = compare("rules", "--sp-off=spp", "--sp-plan=spp", "--sp-refs=spr")
check("SP-1 wrong policy session", verdicts(out).get("SP-1", "").startswith("not evaluated")
      and "--speculate=plan, this rule needs --speculate=off" in out)
rc, out = compare("predict", "--startup=s5")
check("predict refuses a timeline session", rc == 1)
rc, out = compare("predict", "--startup=s1")
check("predict s1", rc == 0 and "eager at 8 threads ~ 151.2 s; lazy >= 160.2 s" in out and ">= 1.06" in out)
rc, out = compare("startup", "s1", "s1")
check("startup s1 s1: zero deltas", rc == 0 and "+0.000 (+0.0 %)" in out and "-0.0" not in out.replace("+0.0", ""))
rc, out = compare("rules", "--nope=1")
check("unknown option", rc == 1 and "unknown argument" in out)
print("selftest: compare.py " + ("ok" if len(FAILS) == part1 else "FAILED"))

shutil.rmtree(TMP, ignore_errors=True)
sys.exit(1 if FAILS else 0)
```
