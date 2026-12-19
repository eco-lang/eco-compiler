---
status: not-started
updated: 2026-12-18
---

# `eco run` tiering 09: tune and freeze the constants, then one evaluation

Step 09 of the series indexed in `plans/eco-run-tiering.md` (the index; its Part 3 is the contract
and wins over this file on every name and constant). Kind: **measurement, plus a constants-only
product change** in `runtime/src/jit/EcoTiering.h`.

"Verified" means read in the code on 2026-12-18. Steps 00-08 do not exist yet when this plan is
written; every fact about their code is taken from the index and marked **(index)**; facts about
today's tree carry file:line. Anything not checked is **UNVERIFIED**.

---

## Goal

1. Tune, on the **tuning half of the development set only** (Design 1), what Bench can move:
   `kTierSamplePeriod`, and, if 01 chose D2 (a'), `kTierPackWaitMs` and `kTierLinksPerPause`
   (06's, provisional; index 3.1). **Theta and k are not tuned here** (review ruling R-G): theta is
   00's proposal and k (`kTierThreadsMax`, with the index's effective-k CPU rule) is 01's measured
   choice; both are compiler evidence, and 01's k wins over 00's. `kTierMaxUnitOps` is 00's value
   by its maximum rule (index D7, ruling R-F); 09 only checks it (Design 2 item 4). A tuned
   constant keeps its provisional value unless a candidate beats it by more than the noise
   threshold (Design 2). Freeze all of them in `EcoTiering.h`.
2. Measure the frozen binary **once** on the **evaluation set** (the compiler: optimized and dev
   self-build, Hello build in both modes, `make --optimize` of Bench) against the six bars of the
   index's Part 5, with tiering on, on 12 CPUs and again under `taskset -c 0-3`.
3. Run the A-opt stack check (14 A.11): the deepest-recursion programs of the E2E corpus with
   optimized MLIR at base `-O0` with tiering on, on the 64 MiB program thread.
4. Record peak RSS and the background CPU of tier jobs.
5. Write the decision record: frozen constants (each with how it was chosen), every bar PASS / FAIL
   on 12 and 4 CPUs, and the A-opt and A-dev verdicts as evidence for the series' final decision
   record (index Part 5, "Final decision"). Neither gates step 10 (user ruling U3): step 10
   switches `--optimize` per D4 whatever they say and leaves dev mode off.

### Non-goals

- No change to any rule, state, thread rule or name of the contract; no new constant (a proposed one
  goes to "Open questions" and to step 10 or a later plan).
- No tuning of `kTierSlabReserve`, `kTierSampleRing`, `kTierMonitorPeriod`, `kTierJobBytes`,
  `kTierUpLevel` (reported, not tuned; D5 is the one exception, "Design 6").
- No default changes (step 10), no CLI change, no cache measurement (every row is `--no-cache`, as
  14 and the spec-predict loop; a warm-cache row is information only if the user asks).
- No `full`, Gate B2, bootstrap, Docker, Mac or Windows run (the user's go only; none is needed
  here).
- Never use an evaluation-set result to choose a constant (index Part 5, "Development and
  evaluation sets").

---

## Depends on / provides

### Depends on

| from | what this plan uses |
|---|---|
| index | Part 3.1 constants and their provisional values; Part 5 bars (as filled in by 00, D12) and measurement rules; D4, D5, D13 |
| 00 | its decision record: the bars' numbers (`P2`, `P0`, `Tpred`, `Tpred_dev` under the D13 option chosen), `kTierMaxUnitOps` (R-F's maximum rule) and theta (both kept, R-G), the D5 `-O1` information, the (a1) code-speed ratio (Design 7b); the fixed compiler inputs under `/home/dev/ecorun-keep/tier00/`: `compiler.mlir`, `compiler-dev.mlir` (sha256 pinned), `SOURCES.sha256` |
| 01 | D2, D3 and k (kept, R-G); P8's measured sampler cost (information; the bound TD4 is held to is the index's single sampler-cost bound, Part 5); P7's layout cost (Design 7b); the 4-CPU result |
| 05 | `ECO_RUN_TIER=on`, `--tier=on`, `ECO_RUN_TIER_HOT_MS=<n>` (run-only); `hot.csv`; the `tier samples` report row; the measured timer granularity (the scheduler tick) **(index)** |
| 06 | tiering end to end; `TierState`; unit-log `tier` rows (`unit,tier,,<hot_s>,<start_s>,<lowered_s>,<published_s>,,<thread>,<object_bytes>,<cache>,<outcome>`), `events.csv` header keys `tier= tier_level= tier_threads= tier_hot_ms=`; report rows `tiering`, `tier-up units`, `tier-up units abandoned`, `tier exit wait`; `--verbose` `eco-run: tier: on (to -O<l>, <k> threads, hot <theta> ms)` **(index)** |
| 07 | tier-1 cache entries (not measured; every row is `--no-cache`) |
| 08 | `__eco_hot.<n>` in perf maps (only if a row needs a profile; none is planned) |
| phase 6.5 | the counting detector, if its code is still in the tree (`ECO_RUN_TIER_TEST_DETECT=count` on `eco-run-tiertest`, `kTierHotCalls` frozen there and not tuned here): after the freeze, **detector rows** (EV1-EV3, TD1-H and json-long under `count`, interleaved with the tiered rows, test host built from the frozen tree) go into this plan's decision record; no tuning rule reads them or 6.5's rows (`plans/eco-run-tiering-06x5-counting-detector.md`, "Contract changes") |

### Provides

| to | what |
|---|---|
| 10 | frozen values of `kTierHotCpu`, `kTierSamplePeriod`, `kTierThreadsMax`, the effective-k rule and `kTierMaxUnitOps` in `EcoTiering.h`; the A-opt and A-dev verdicts as evidence for the final decision record (no gate, U3; `--optimize` tiers and dev mode stays off at step 10, D4); the stack-check result; any recommended minimum CPU count (as an open question, not a constant) |
| index | Part 3.1's "provisional" marks removed for the four constants (in the same change); Part 5 rows PASS/FAIL |

---

## Current state (verified 2026-12-18 unless marked)

### The harness this plan reuses (`benchmarks/spec-predict-*`)

- Fixed inputs live in `KEEP=/home/dev/ecorun-keep/predloop-inputs` and raw output in
  `RAW_ROOT=/tmp/ecorun/predloop`, both hard-coded (`spec-predict-common.sh:11-13`;
  `spec-predict-startup.py:30-33`). `check_inputs` fails if any input or the compiler/package
  sources changed since the loop's setup (`spec-predict-common.sh:38-48`, `SOURCES.sha256`), and the
  sources will have moved by step 09. So 09 needs its own input set (Design 4).
- Start gate: 1-minute load below 1.5, printed every minute, fails after 30 min
  (`spec-predict-common.sh:18-19, 69-80`), exactly the index's rule.
- D1 (`spec-predict-peak.sh`): run.mjs on the 26 `jit-core` workloads, `--warmup 1 --runs 5
  --processes 3`; eco-run flags hard-coded `--no-cache -O2` (`-O0` for variant `o0`) at line 23;
  variant `p4` runs the whole run.mjs tree under `taskset -c 0-3`. The wrapper
  (`spec-predict-wrap.sh`) execs `$WRAP_ERUN $WRAP_FLAGS <mlir> -- ...` and inherits the
  environment (no `env -i`), so `ECO_RUN_TIER_HOT_MS` reaches eco-run.
- D2 (`spec-predict-probe.sh`): `json=25000 --warmup 262 --runs 10` and ten workloads, each with a
  unit log; the eco-run command hard-codes `-O2 --no-cache --report-lowering` (line 37); inherits the
  environment.
- D3 / E3 (`spec-predict-startup.py`): row-spec `<program>/<probe>:<mode>:lazy[:<extra flags,
  comma separated>]`; flags `--report-lowering --no-cache` then `-O0` (dev) or `-O2` (opt) then the
  extras (line 368), so an extra `-O0 --tier=on` wins; the environment is rebuilt from scratch
  (`base_env`, lines 254-255), so `ECO_RUN_TIER_HOT_MS` does **not** reach eco-run; its MLIR table
  knows `("compiler","opt")` only (lines 46-48), no dev compiler MLIR.
- E1/E2 (`spec-predict-selfbuild.sh`): `env -i ... "$ERUN" -O2 --report-lowering --no-cache "$@"
  --program-name=eco $KEEP/compiler.mlir -- make --optimize ...` (line 34): extra flags come after
  `-O2`, so `-O0 --tier=on` wins; the input is always `$KEEP/compiler.mlir`; the output's sha256 must
  equal it (the fixed point; 14's dev P_long runs wrote the same bytes, 14 decision record "Tables").
- `spec-predict-ulog.py` counts by `trigger` value (`call*`, `spec`, `main`, `exit`), so 06's new
  `tier` rows are ignored, not mis-read (lines 36-63); it reports nothing about them.
- The D3 no-regression rule (`spec-predict-loop.md` section 5, rule 3): on each probe, median exit
  <= max(baseline's slowest run, 1.05 x baseline median) and median first output <= 1.10 x baseline
  median. Bar 3 of the index uses it.

### What the constants act on

- Compile threads: `effectiveJitThreads(requested, cpus)` = `max(1, min(cpus, kDefaultJitThreadsCap
  = 8))` (`EcoUnitScheduler.cpp:59-64`, `EcoUnitScheduler.h:46`); `cpus` is
  `Elm::gc::availableCpus()`, the affinity mask (`EcoSpeculation.cpp:116`), so `taskset -c 0-3`
  gives T = 4 and, per the index, S = 1; 12 CPUs give T = 8, S = 3 (index Part 1, verified there).
  The index's effective k: `min(kTierThreadsMax, T-1-S, max(1, cpus-2-S))` = `min(kmax, 4, 7)` on 12
  CPUs and `min(kmax, 2, 1)` = 1 on 4 CPUs **(index)**.
- Unit sizes: the plan caps a unit at `kDefaultUnitMaxOps = 1024` ops (`EcoUnitPlan.h:85`), so the
  units `kTierMaxUnitOps` can exclude are those whose single head function alone exceeds the cap
  (UNVERIFIED: the exact rule for an over-cap head is in `EcoUnitPlan.cpp`, not read here).
  `Unit::ops` is the members' op count summed (`EcoUnitPlan.h:68-72`). The unit log's `events.csv`
  rows carry **no** `ops` column (header `unit,trigger,requester_tid,request_s,start_s,lowered_s,
  published_s,released_s,thread,object_bytes,cache,spec`); a unit's ops come from the log's
  `plan.csv`, joined by unit id, as `eco-run-r14.py`'s readers do (review A16).
- `EcoTiering.h` does not exist today (created by 02; 05 and 06 add the constants) **(index)**.

### The deepest-recursion programs (A-opt stack check)

| program | what | frames (from its header) |
|---|---|---|
| `test/eco-divergence/src/DeepRecursion64MiBStackTest.elm` | non-tail recursion 120,000 deep with a GC burst at the bottom | 96 B at `-O2`, 272 B at `-O0`: 11.0 MiB vs 31.1 MiB of the 64 MiB program thread |
| `test/elm-bugs/src/CoreIssue1123NestedCmdBatchStackOverflowTest.elm` | `Cmd.batch` nested 100,000 deep | not stated |
| `test/eco-elm-explorations/src/TestRunThunkStackOverflowTest.elm` | elm-explorations/test thunk recursion | not stated |
| `test/elm/src/LocalMultiNonTailRecTest.elm` | local non-tail recursion | not stated |
| `test/eco-run/src/DeepRecursionRun.elm` | depth from argv; `run-eco-run-tests.sh:501-530` bisects the native overflow depth D and runs eco-run at D/2 and 2D, **always at `-O2`** | per run |

At `-O0` a frame of `deep` is 2.8 x its `-O2` size (272 / 96), so a program that uses more than
about 22 MiB of stack natively at `-O2` can overflow under A-opt while it stays in tier 0 (calls
inside a unit go to tier-0 bodies until they return, index 3.2).

---

## Design

### 1. Sets, rows and ids

**Development set**: Bench (`bench-opt.mlir`, `bench-dev.mlir`) and Hello (`hello-opt.mlir`,
`hello-dev.mlir`) as guests. It is split **before any row runs** (review ruling R-G), so that bars
3b and 4 are not judged on the rows that chose the constants:

- **jit-core split rule (fixed here):** take `jit-core.txt` in file order; within each category
  (`alloc`, `closure`, `numeric`, `kernel`), the 1st, 3rd, 5th, ... workload is **tuning (T)** and
  the 2nd, 4th, ... is **held out (H)**. On today's list that gives T = binary-trees, list-fold,
  dict, merkletrees, hashed-spine, kernel-callbacks, cb-list-filter-pap, dc-list-mapn, fib,
  mandelbrot, matmul, string-append, json, word-freq, seqdict-int (15); H = list-map,
  list-prepend-append, set-algebra, ctor-tokens, hot-lambda, array-map-captured, nbody,
  spectral-norm, string-search-split-rope, base64, bytes-dynamic (11). `setup` writes both lists
  into `jit-core-T.txt` / `jit-core-H.txt` with their sha256; if the list has changed since, the
  same rule is applied to it and the record shows both.
- **Tuning rows** read only T workloads, json-long and the ten D2 workloads (TD1-T, TD2, TD4).
- **Held-out rows** (TD1-H for bar 4's geomean, TD3 for bar 3b) are read **only** by the freeze
  stage (Design 2 item 5); no tuning rule names them. json-long is in-sample (the period rule reads
  its hot set), so bar 4's json-long criterion is labelled "in-sample" in the record.

| id | measure | command (Design 3's harness) | serves |
|---|---|---|---|
| TD1-T | jit-core peak, the 15 tuning workloads | `spec-predict-peak.sh` with `PEAK_FLAGS` and the T list | tuning (period, pack wait) |
| TD1-H | jit-core peak, the 11 held-out workloads | the same with the H list | bar 4 (geomean vs lazy `-O2`), freeze stage only |
| TD1p4 | TD1-H under `taskset -c 0-3` (variant `p4`) | | 4-CPU row |
| TD2 | json-long (`json=25000 --warmup 262 --runs 10`) and the ten D2 workloads, unit logs | `spec-predict-probe.sh` with `PROBE_FLAGS` | bar 4 (json-long median); hot sets; queue waits; ops vs `-O2` lowering time |
| TD3 | start-up: hello/run, bench/list, bench/ep1, dev and opt | `spec-predict-startup.py` rows with extras | bar 3b (held out: freeze stage only) |
| TD4 | sampler cost: TD1-T and json-long with `--tier=on ECO_RUN_TIER_HOT_MS=3600000` (05's largest accepted theta, one hour of sampled CPU in one unit: samples, never hot) against the same at `-O0 --tier=off`, interleaved pairs | | period choice, held to the index's sampler-cost bound (Part 5) |

**Noise (review ruling R-H).** Every tuning comparison is between interleaved pairs (candidate,
reference, reference, candidate); a candidate's value is the mean of its two rows and its spread
`|run1 - run2| / mean`. The threshold of a comparison is **n = max(1 %, 2 x the larger spread)**;
"better" means better by more than n.

**Evaluation set** (once, frozen binary only): the compiler under eco-run. Every job's tiered and
baseline runs are interleaved (B T T B for EV1 and EV2, with the information row last), so each arm
has two runs and a spread (R-H; Design 5's "inconclusive" rule).

| id | job | runs | serves |
|---|---|---|---|
| EV1 | optimized self-build (`compiler.mlir`, `make --optimize ... Main.elm`) | tiered x 2; `-O2 --tier=off` x 2 (`P2`); `-O0 --tier=off` x 1 | bars 1, 5, 6 |
| EV2 | dev self-build (`compiler-dev.mlir`, the same job; the index's dev-mode exception) | tiered x 2; `-O0 --tier=off` x 2 (`P0`); `-O2 --tier=off` x 1 (information) | bars 2, 5, 6 |
| EV3 | Hello build (P_short): `compiler/make-hello`, opt and dev compiler MLIR | tiered x 2; `-O0 --tier=off` x 2, interleaved (B T T B, R-H); each mode | bar 3 (first half) |
| EV4 | `compiler/make-bench` (opt) | tiered, `-O0 --tier=off`, `-O2 --tier=off`, x 1 each | information |
| EV-p4 | EV1 to EV3 again under `taskset -c 0-3` (whole process tree): tiered and each bar's deciding baseline x 2, interleaved (R-H: D15 may rule on these rows), information baselines x 1 | | bars on 4 CPUs (reported, not a veto unless the user rules otherwise) |

"Tiered" means **`-O0 --tier=on`** in every row. Before step 10 that is exactly what `--optimize`
will mean under D4 (a) when tiering is on (index 3.1, `--optimize` row), and what dev mode gets with
`--tier=on` (its default stays off, D4 as ruled); the opt rows read the optimized MLIR, the dev rows the dev MLIR. Baselines
are taken with the **same frozen binary** and `--tier=off`, in the same session (Design 5).

Row ids: tuning rows `09-t<k>-<what>` (e.g. `09-t3-theta20`); the freeze row `09-freeze`; the
evaluation `09-eval`. Ids follow `check_id`'s pattern (`spec-predict-common.sh:27`).

### 2. What is tuned, in what order, by what rule

Coordinate descent in a fixed order, **at most two passes**; a pass that changes nothing ends it.
Each candidate is one interleaved pair of tuning rows against the current value, on the tuning
rows only (Design 1). Every rule names its inputs; none reads a compiler row or a held-out row.
**A candidate replaces the current value only if it is better by more than the threshold n**
(Design 1, "Noise"); within noise the provisional value stays, and the record says "kept: within
noise" (R-G).

1. **`kTierSamplePeriod`.** Candidates: 1 ms (provisional), 2 ms, 4 ms of mutator CPU requested.
   Each is a scratch binary (the constant has no run-time override, M8). Inputs: TD4 (sampler
   overhead on TD1-T and json-long), the `tier samples` row (samples and sampled CPU) on
   json-long, and json-long's `hot.csv`. Rule: the **largest** period whose (i) TD4 overhead meets
   the index's sampler-cost bound (Part 5, "Sampler cost"; an "undecided" TD4 does not meet it) and
   (ii) json-long hot set, ranked by `cpu_s`, has Spearman rank correlation >= 0.9 with the 1 ms
   binary's over the units with at least theta of sampled CPU. Reason: 05 measured that a
   per-thread CPU timer fires on the scheduler tick (index risk row; UNVERIFIED `CONFIG_HZ`); a
   requested period below the tick buys no resolution, only signals and overruns. If 1 ms already
   gives the tick's granularity and 4 ms does not lose rank, 4 ms costs fewer signals. If no
   candidate meets the bound, the record says so, the provisional 1 ms period is frozen as the
   series' value, and the sampler-cost bar is reported FAIL in the final decision record (U3: step
   10 proceeds).
2. **`kTierHotCpu` (theta): not tuned (R-G).** 00's proposal is frozen as it is. The development
   set cannot show the compiler's thread competition (14's sweep: theta 1 ms switched about 3,900
   units for 56-65 CPU-s; going from 10 to 100 ms cost the self-build 12.7-13.6 s), so a Bench
   choice would not transfer. TD1-T and TD2 report the tier accounting at 00's theta for
   information only.
3. **`kTierThreadsMax` and the effective-k rule: not tuned (R-G).** 01's measured k is frozen with
   the index's rule `min(kTierThreadsMax, T-1-S, max(1, cpus-2-S))`. The 4-CPU rows report what the
   rule gives (k = 1); a different 4-CPU term is a new method, not a 09 choice.
4. **`kTierMaxUnitOps`: checked, not re-derived.** 00 set it by the maximum rule (index D7, ruling
   R-F): over **every** `-O2` lowering row (`call:` of any `spec` value, `spec`, `start`), the cap
   is the lower bound of the smallest ops bucket holding any row above `Lmax` = 0.25 s, and sparse
   buckets never inherit a pass. 09 applies the same rule to TD2's `-O2 --tier=off` unit logs (ops
   from `plan.csv`, joined by unit id; Current state): if a Bench unit at or below 00's cap took
   more than 0.25 s, the record lists it and the master decides whether the cap drops (it is not
   lowered here, which would tune on a different machine state); otherwise "not re-derived:
   consistent with 00" (Index issues 3).
5. **Pack wait** (only under D2 (a')): `kTierPackWaitMs` candidates 50, 100 (01's N), 200 ms and
   `kTierLinksPerPause` 4, 8 (01's), 16, as scratch binaries. Inputs: TD2's demand pause p99 and
   the share of tier links that went packed (06's report rows), TD1-T. Rule: keep the provisional
   pair unless a candidate lowers the pause p99 by more than n without raising TD1-T's geomean by
   more than n.
6. **Freeze row.** One full development stage (TD1-T, **TD1-H**, TD1p4, TD2, TD3, TD4) with the
   chosen values compiled in (no `ECO_RUN_TIER_HOT_MS`). The held-out rows are read here for the
   first time: bar 4 (TD1-H geomean <= 1.10 x lazy `-O2`'s on the same H list, json-long <= 1.05,
   labelled in-sample) and bar 3b (TD3 by the D3 rule against untiered `-O0`) are judged on them,
   with Design 5's "inconclusive" rule. A held-out failure is **not** tuned away: the record states
   it, and changing a constant after it is a new method (a new loop dir), as for the evaluation
   set.

Each scratch binary changes **only** the constant under test in `EcoTiering.h`; it is built with
`cmake --build build --target eco-run`, copied to
`/home/dev/ecorun-keep/tier09-bin/<row-id>/eco-run`, its sha256 recorded, and the header restored
afterwards. The provisional values are the starting point of every coordinate not yet tuned.

### 3. Harness: environment overrides, not copies

The spec-predict scripts already measure exactly the rows needed; they need the overrides below
(the environment variables `SPEC_KEEP`, `SPEC_RAW_ROOT`, `SPEC_LOOP_DIR`, `PEAK_FLAGS`, `PROBE_FLAGS`,
`SELF_MLIR`, `SELF_LIMIT_S`, `STARTUP_LIMIT_SCALE`, `SPEC_PASS_ENV`), each defaulting to today's value so the recorded loop's commands are unchanged (logged in
`spec-predict-loop.md` section 9a as the 2026-12-18 entries were):

| file | change |
|---|---|
| `spec-predict-common.sh` | `KEEP=${SPEC_KEEP:-/home/dev/ecorun-keep/predloop-inputs}`, `RAW_ROOT=${SPEC_RAW_ROOT:-/tmp/ecorun/predloop}`, `LOOP_DIR=${SPEC_LOOP_DIR:-...}`; `row_facts` also prints `taskset=$(taskset -pc $$ \| cut -d: -f2)` |
| `spec-predict-peak.sh` | `FLAGS=${PEAK_FLAGS:-<today's per-variant value>}` |
| `spec-predict-probe.sh` | `${PROBE_FLAGS:--O2}` in place of the literal `-O2` (line 37) |
| `spec-predict-selfbuild.sh` | `SELF_MLIR=${SELF_MLIR:-$KEEP/compiler.mlir}` as the input (the expected output stays `$KEEP/compiler.mlir`); the row limit `${SELF_LIMIT_S:-600}` in place of the literal 600 (`:31, :34`) |
| `spec-predict-startup.py` | `KEEP` and the raw root from `SPEC_KEEP` / `SPEC_RAW_ROOT`; `MLIR[("compiler","dev")] = f"{FM}/compiler-dev.mlir"` when that file exists; `SPEC_PASS_ENV` (blank-separated names) copied from the caller's environment into `base_env()`; `LIMIT_S` (`:37`) multiplied by `STARTUP_LIMIT_SCALE` (default 1) |
| `spec-predict-ulog.py` | appended keys: `tier_rows`, `tier_hot`, `tier_abandoned`, `tier_cancelled`, `tier_cpu_s` (sum of `lowered_s - start_s` over `tier` rows that lowered), `tier_wait_p50_s`, `tier_wait_p95_s`, `tier_wait_max_s` (`start_s - hot_s`), `first_hot_s` (first `hot_s` after main) |

A new driver `benchmarks/eco-run-tier09.sh` with sub-commands `setup`, `tune <row-id> <binary>
[TD...]`, `freeze <binary>`, `eval <binary>` and `stack <binary>` sets `SPEC_KEEP=/home/dev/
ecorun-keep/tier09-inputs`, `SPEC_RAW_ROOT=/tmp/ecorun/tier/09`, `SPEC_LOOP_DIR=/work/benchmarks/
eco-run-tiering-tuning`, and calls the scripts above. It enforces the set split:

- `tune` refuses any row of the evaluation set;
- `freeze` writes `$SPEC_LOOP_DIR/FROZEN` (binary sha256, the five constants, the date);
- `eval` refuses to start unless `FROZEN` exists and names the given binary's sha256, and refuses a
  second run when `$SPEC_LOOP_DIR/EVALUATED` exists (one shot: "any constant changed after seeing the
  evaluation set is a new method, measured again from the start", index Part 2 row 09). A new
  method uses a new loop dir (`eco-run-tiering-tuning-b`) and starts at Design 2 item 1.

If step 00 already added equivalent overrides to these scripts, use those and skip this table.

### 4. Inputs (`setup`)

`/home/dev/ecorun-keep/tier09-inputs/` (durable, not in the repo), checked by `check_inputs` through
`SHA256SUMS` and `SOURCES.sha256`:

- **Reuse 00's set** if `src_fingerprint` (`spec-predict-common.sh:51-57`) still equals the first
  line of `/home/dev/ecorun-keep/tier00/SOURCES.sha256`, with `tier00/compiler.mlir` (the bootstrap
  output) and `tier00/compiler-dev.mlir` (dev-mode MLIR, sha256 pinned in 00's record), all three
  checked against `tier00/SHA256SUMS` (00 step 4.6 writes them; review A13). **Expect a
  rebuild:** the fingerprint covers `system-kernel/src`, and step 04 edits it
  (`SignalService::subscribe` refuses a reserved signal, SYS_013), so the fingerprint will very likely differ. Then re-make both:
  `compiler.mlir` needs a bootstrap (`cmake --build build --target bootstrap`, about 20 min, **on
  the user's go**, asked for when 09 starts so it does not block step 11); `compiler-dev.mlir` is
  made with the bootstrapped `eco make` without `--optimize` as 14 made it. 00's figures stay a
  drift check only (Design 5); the record names which set was used.
- `bench-opt.mlir`, `bench-dev.mlir`, `hello-opt.mlir`, `hello-dev.mlir` made by the Stage 1 front
  end (`--optimize` for opt), `bench-aot` and `bench-aot-o0` lowered with `eco-boot-native`,
  `benchmarks/`, `system-example/`, `jit-core.txt`, `expr-parser.size`, `eco-home.tar` exactly as
  the loop's setup made them (`spec-predict-loop.md` section 2).
- `expected-digests.txt` recorded once with `SPEC_RECORD_EXPECTED=1` from an **untiered** run of the
  same binary (`--tier=off`), so tiering is held to the untiered outputs.

### 5. Baselines: the same binary, interleaved; the "inconclusive" rule

The bars name `P2`, `P0` (today's walls) and `Tpred` (00's model). The tree has moved since 00 (steps
02-08 landed), so the frozen binary's own untiered rows (`--tier=off`, same session, same inputs)
are the **primary baselines**; each is measured twice, interleaved with the tiered rows of its job
(B T T B, R-H). 00's figures are a **drift check**: if this session's `P2` or `P0` differs from
00's by more than 3 %, the record says so, every bar is also evaluated with `Tpred` scaled by
`P_09 / P_00` of its mode, and a bar whose verdict differs between the two is reported both ways in
the final decision record (no wait, U3).

**The "inconclusive" rule** (written before any row; index Part 9, 09 Q2; review A14). For each bar
with a ratio criterion (bars 1-4), let m be the measured ratio (tiered mean over baseline mean),
b the bar, and s the larger relative spread of the two arms (`|run1 - run2| / mean`; for a pooled
median, as 00's `json_median`). Then:

- **PASS** if m <= b - 2s; **FAIL** if m > b + 2s;
- otherwise **inconclusive**. One more interleaved pair (T B) is taken for that job only, after the
  rest of the session, and the rule is applied once more on the three runs per arm. If it is
  still inconclusive, the bar is reported "inconclusive (m, b, s)", counts as **not passed** in
  Design 8's verdicts, and goes into the final decision record with the numbers. No further repeats: a bar is never passed
  on noise.

Bar 1's "at least 5 % below `P2`" and bar 2's "at least 10 % below `P0`" are bars of the same form
(b = 0.95, 0.90). Bars 5 and 6 are not noisy in this sense and are PASS / FAIL directly.

### 6. D5 (only if 00's record triggers it)

If 00's information-only `-O1` runs showed `-O1` within 5 % of `-O2`'s per-unit speed at under half
its lowering cost (D5's condition), the development stage gets one more arm, a scratch binary with
`kTierUpLevel = 1`, measured on the dev-mode rows (TD1 at dev MLIR is not part of D1; use TD2 with
`bench-dev.mlir` and TD3 dev rows). This is **not** constants-only for the product: a per-mode
level needs `LoadOptions::tierLevel` (D5's "if the user picks otherwise" column), so 09 only
**measures** it and hands the result to the user; adopting it is step 10's, after the user's ruling (10 Design 1, "If the user rules D5"; Index issues 4).

### 7. A-opt stack check (A.11)

Optimized MLIR of each program in the table of "Current state" (the AOT corpus builds them with
`--optimize`, plus `--debug` where they use `Debug.*`), run through the parity runner's `eco-run`
engine on the frozen binary with `ECO_RUN_EXTRA_FLAGS="-O0 --tier=on"` and a `TEST_FILTER` naming
exactly those programs, plus a scratch run of `DeepRecursionRun` that bisects eco-run's own overflow
depth at `-O0 --tier=on` and at `-O2 --tier=off` (the same bisection as
`run-eco-run-tests.sh:503-513`, applied to eco-run). Result: pass/fail per program, and the ratio
of the two overflow depths (expected near 96 / 272 = 0.35 for `deep`-like frames). A corpus program
that fails at `-O0 --tier=on` and passes at `-O2` is an A-opt FAIL, reported (index risk row; D18 (c)
is the follow-up).

**The depth threshold (review A15; index D18, the user's).** The ratio alone decides nothing until
D18 is ruled. Fixed before the row: `run-eco-run-tests.sh:501-530` holds eco-run to surviving D/2,
where D is the native `-O2` overflow depth; under A-opt the same program at `-O0 --tier=on` is
expected to reach only about 0.35 x its `-O2` depth, so it is expected to fail that contract. D18's
recommendation (b): the corpus programs decide (PASS / FAIL as above), and the D/2 check is
reported. Under D18 (a) A-opt is a FAIL if eco-run's `-O0 --tier=on` overflow depth is below D/2;
under (c) step 10 raises the program thread's stack under `--optimize` by the measured ratio and
the check is (a) on that binary.

### 7b. A-opt gauge: hot time tier-1 never serves (D17 (a))

Under `--optimize` with tiering on, three kinds of hot code stay at `-O0` for the run (index D17):
units above `kTierMaxUnitOps` (never eligible), units whose tier-up was abandoned, and every unit
after a tier split facts failure. From the frozen binary's EV3 opt and TD3 opt probe runs (unit
logs with `hot.csv`), per program: `cold_hot_share` = sampled CPU seconds in units whose
`hot.csv` row has `over_s` set (crossed theta) and state `ineligible` or `abandoned`, or state
`cold` in a run whose tiering stopped (a `tier: stopped` line), divided by the run's sampled CPU
seconds (the whole run's samples, so time before the crossing counts too: an upper bound). Reported per program beside bar 4,
with the units named. **Gauge (D17 (a)):** A-opt's verdict requires `cold_hot_share` <=
x_max on every bar program on 12 CPUs; above it, A-opt is a FAIL in Design 8's verdicts (reported,
U3), and D17 (b) is the follow-up plan the user may order.

**x_max is derived from bar 4, before any row** (replacing D17's 5 % placeholder; review A16). Bar
4 lets steady-state code be 10 % slower than lazy `-O2`. Of that, 01's measured layout cost
(D2, P7) and the sampler-cost bound (index Part 5) are spent already; the rest, g = 1.10 / ((1 +
layout) x (1 + sampler bound)) - 1, is what hot code left at `-O0` may cost. Time x spent in such
code at the `-O0` / `-O2` code-speed ratio r (00's (a1); 14: 2.07) would take x / r at `-O2`, so the
slowdown is 1 / (1 - x (1 - 1/r)), and **x_max = (1 - 1/(1 + g)) / (1 - 1/r)**. On 14's figures
and a 2 % layout cost with a 1 % sampler bound, g = 6.8 % and x_max = 12.3 %. The record computes
x_max from 00's and 01's recorded figures before step 11, prints it beside D17's 5 %, and the user
may confirm it (index D17); the series does not wait (U3): until confirmed, the gauge is reported
against both and judged by the stricter. A facts failure in
any measured run is itself a defect to fix before freezing (it should not happen outside memory
pressure).

### 8. Mapping the bars to D4

| use | bars that decide it | where |
|---|---|---|
| A-opt (`--optimize` = start `-O0`, tier to `-O2`) | 1, 3 (opt rows: EV3 opt and TD3 opt probes), 4, 5 (EV1), 6, stack check, the D17 gauge (7b) | 12 CPUs; 4-CPU rows reported |
| A-dev (dev-mode tiering; information only since D4's ruling) | 2, 3 (dev rows), 5 (EV2), 6 | 12 CPUs; 4-CPU rows reported |

Verdict rule: A-opt **passes** iff every A-opt bar passes on 12 CPUs; A-dev likewise on its bars.
Both verdicts are evidence for the final decision record and gate nothing (U3): step 10 switches
`--optimize` either way (D4), and the A-dev verdict also informs a later decision on dev mode's
default. A 4-CPU failure does not veto (index Part 5) but triggers the
"minimum CPU count" open question with the measured numbers. Under D13 (b), bar 4's reference is
lazy `-O2` on base facts (00's scratch binary, re-run here with `PEAK_FLAGS`), the loss against
today's lazy `-O2` is reported beside it in the final decision record (index Part 5 bar 4).

### Alternatives rejected

- **Tuning theta and k on Bench:** Bench cannot show the compiler's thread competition, and the
  spec-predict loop showed that rules fitted on Bench carry over only partly
  (`spec-predict-loop.md` section 11). 00 and 01 decide them on compiler evidence instead, and the
  compiler evaluation stays held out of every 09 choice (R-G).
- **A run-time override for every constant** (`ECO_RUN_TIER_PERIOD_US`, ...): new shipped
  variables used only for tuning (M8 forbids test hooks in shipped code); scratch binaries cost a
  few rebuilds.
- **Theta by rebuilds too:** `ECO_RUN_TIER_HOT_MS` is a shipped, run-only setting (index 3.1), so
  using it for the theta grid is legitimate and saves five builds.
- **Re-using 00's baselines without re-measuring:** the binary and tree differ (02-08); a bar
  measured across binaries would mix two engines.
- **Repeating evaluation rows until stable:** a bar would then be passed on noise. Each arm runs
  twice, interleaved (R-H), with at most one extra pair under the "inconclusive" rule (Design 5);
  bars 1-2 are differences of about 5-20 % and E1's observed noise was 0.2-1.5 %
  (`spec-predict-loop.md` sections 5, 10).

---

## Implementation steps

Every step logs to `/tmp/ecorun/tier/09/<step>.log`; `ulimit -c 0`; never two heavy jobs at once.

1. **Preconditions.** Steps 00-08 landed (statuses checked in their front matter; 06's forced legs
   green). 00's record gives the bars (Part 5 of the index filled in), theta and the cap (its verdicts do not gate this step, U3);
   01's record gives D2, D3, k, P7's layout cost and P8's measured cost. Compute x_max (Design 7b)
   and offer it to the user for D17's confirmation (not awaited, U3) and ask, if Design 4 needs it, for the bootstrap. `eco-run --verbose -O0 --tier=on <hello-opt.mlir>` prints the tier line;
   `ECO_RUN_UNIT_LOG` writes `tier` rows and `hot.csv`. `llvm-config --assertion-mode` = OFF. Stop
   and report if any fails.
2. **Harness overrides (Design 3).** First the self-tests: extend `spec-predict-ulog.py` with a
   `--self-test` on a hand-made five-file log holding two `tier` rows (one `hot`, one `abandoned`)
   and check the new keys; run it before the change (fails: no keys) and after (passes). Then the
   environment overrides; check each by running the script with the variable unset and diffing the
   command it logs against a 2026-12-18 row of `/tmp/ecorun/predloop/` if still present (else by
   reading). Add the 9a change-log entry to `spec-predict-loop.md`. Write
   `benchmarks/eco-run-tier09.sh` with the refusals of Design 3; test them: `tune` with EV1 ->
   refused; `eval` without `FROZEN` -> refused; `eval` with a different binary sha -> refused; a
   second `eval` -> refused (use a throw-away `SPEC_LOOP_DIR` under `/tmp/ecorun/tier/09/selftest`).
3. **Inputs (Design 4).** `eco-run-tier09.sh setup`; record every sha256 in
   `benchmarks/eco-run-tiering-tuning/NOTES.md`.
4. **Development baselines** (row `09-t0-base`, provisional constants): TD1-T at `PEAK_FLAGS="--no-cache
   -O2 --tier=off"` and at `"--no-cache -O0 --tier=off"`; TD2 at `-O2 --tier=off` and `-O0
   --tier=off`. The held-out baselines (TD1-H, TD1p4, TD3 untiered) are taken in the freeze stage,
   interleaved with its tiered rows. AOT rows as the loop's D1 (`AOT_RETIME` style) once.
5. **Coordinate 1: period** (Design 2 item 1), three scratch binaries, TD4 and TD2 json-long each,
   as interleaved pairs against the 1 ms binary.
6. **Coordinate 2: pack wait** (item 5), only under D2 (a').
7. **Cap check** (item 4) from step 4's `-O2` TD2 unit logs: the per-bucket maxima over all `-O2`
   lowering rows, and any Bench unit at or below 00's cap above 0.25 s.
8. *(removed: theta and k are not tuned, R-G.)*
9. **Second pass** of 5-6 only if the pack wait changed (it changes the pauses the period rule's
   hot set sees).
10. **Freeze.** Write the five values into `EcoTiering.h` with a comment per constant: value, the
    rule and its source (e.g. `// 00: theta, Model A proposal; kept by 09 (R-G)`, `// 09: period,
    largest within the sampler bound; rows 09-t1-period*`).
    Build `eco-run` (and the test build of 06); run the step's gates (Gates, "Targeted"). Copy the
    binary to `/home/dev/ecorun-keep/tier09-bin/frozen/eco-run`. Run `eco-run-tier09.sh freeze`
    (row `09-freeze`, the full development stage including the held-out rows TD1-H and TD3, judged
    by Design 2 item 6 and Design 5). From here nothing changes.
11. **Evaluation** (`eco-run-tier09.sh eval`, about 2 h on 12 CPUs plus about 2-3 h for the
    4-CPU repeat, UNVERIFIED; plus at most one extra pair per inconclusive bar): EV1, EV2, EV3, EV4
    on 12 CPUs in that order, each job's runs interleaved (Design 1); then EV-p4. Each row checks its output (EV1/EV2: the fixed point; EV3/EV4: the
    expected digests). A failed output stops the session (index measurement rules).
12. **Stack check** (Design 7), after the evaluation (it is not a timing row).
13. **Record.** `benchmarks/eco-run-tiering-tuning/results.md` (tables of Design 1 with every row
    next to its baseline; bars PASS/FAIL per CPU count; the drift check of Design 5), `tuning.csv`,
    `eval.csv`, `raw/` (small files only: the `.err` report tails, `hot.csv`, the ulog key lines).
    Write this plan's "Decision record" section and update the index: Part 3.1's four rows lose
    "provisional" and carry the values; Part 5's rows get PASS/FAIL; Part 2 row 09's status. Front
    matter `status: done` (or `partial` with `remaining` if the bootstrap for inputs is owed).

---

## Tests

| test | asserts | when |
|---|---|---|
| `spec-predict-ulog.py --self-test` (new) | the `tier_*` keys on a hand-made log with `hot` and `abandoned` rows; old keys unchanged on a log without `tier` rows | step 2, failing first |
| `eco-run-tier09.sh` refusals | `tune` refuses evaluation rows; `eval` refuses without `FROZEN`, with a different sha, and a second time | step 2, by hand on a throw-away loop dir |
| `benchmarks/eco-run-r14-selftest.py` | still `ALL OK` (14's reader skips `tier` rows, index 3.5; 06 added the case) | step 2 |
| every row's output check | fixed point / expected digests | every row |
| targeted product gates | the constants change breaks nothing | step 10 |

No new product test: the change is four values. 06's forced legs exercise the code paths those
values steer (k, admission) with `ECO_RUN_TIER_HOT_MS=0`.

---

## Acceptance criteria

1. The five values (theta, period, kmax, the effective-k rule, ops cap) are in `EcoTiering.h`, each
   with its rule and source in its comment: theta and the cap from 00, k from 01, the period (and
   pack wait) from 09's tuning rows. None was chosen from an evaluation row or a held-out row (the
   tuning log shows every candidate row's id, set and half); a candidate within noise left the
   provisional value in place.
1b. `jit-core-T.txt` and `jit-core-H.txt` were written by `setup` before the first row, by Design
   1's rule; bars 3b and 4 are judged on the held-out rows of the freeze stage.
2. `FROZEN` and `EVALUATED` exist with the same binary sha256; the evaluation ran once.
3. Every row of Design 1 is recorded with `llvm_assertions`, eco-run sha256, flags and environment,
   load at start, CPU count and affinity, compile threads and `spec_threads` (index measurement
   rules), or as `not evaluated (<reason>)`.
4. Every bar of the index's Part 5 has PASS / FAIL / inconclusive (Design 5) on 12 CPUs and on 4
   CPUs, with m, b and s; bar 5 has peak RSS of every self-build row and the tier background CPU
   (`tier-up units` time).
5. The stack check lists each program PASS / FAIL, the two overflow depths of `DeepRecursionRun`
   and the D/2 check, judged by D18 as ruled; the D17 gauge is reported against both D17's 5 % and the derived x_max,
   and judged by the stricter until the user confirms x_max (Design 7b).
6. The decision record gives the A-opt and A-dev verdicts by Design 8's rule, as evidence for the
   final decision record (no gate, U3).
7. Every output identical (EV1/EV2 the fixed point; EV3/EV4 and TD rows their expected digests).
8. Targeted gates green; AOT objects hash-identical to the step's start (no codegen change).

---

## Invariants and documentation

- **No invariant row changes** unless a row written by 05 or 06 quotes a provisional value
  (`SYS_014` might quote the period, `HEAP_106` theta or k: UNVERIFIED, those rows do not exist
  yet). Then the number in the text is replaced by the frozen value, same field count, no `;`.
- `docs/eco-run.md`: if 05/06 documented `ECO_RUN_TIER_HOT_MS`'s default ("unset = `kTierHotCpu`,
  10 ms"), the number becomes the frozen theta.
- `benchmarks/spec-predict-loop.md` section 9a: the harness change-log entry (Design 3).
- The index: Part 3.1 constants, Part 5 PASS/FAIL, Part 2 status of row 09 (same change).

---

## Gates

Targeted, each once, output to `/tmp/ecorun/tier/09/gates/<leg>.txt`, read with grep/tail:

```
ulimit -c 0
build/test/test --filter Jit   > /tmp/ecorun/tier/09/gates/jit.txt 2>&1
build/test/test                > /tmp/ecorun/tier/09/gates/e2e.txt 2>&1     # JIT E2E
build/test/stress-test         > /tmp/ecorun/tier/09/gates/stress.txt 2>&1
ECO_HEAP_CONFIG=test/support/heap-tiny-nursery.json build/test/stress-test > .../stress-tiny.txt 2>&1
cmake --build build --target run-eco-run-tests > .../eco-run-tests.txt 2>&1
```

plus 06's forced legs (index Part 5, "Forced legs") once, and the AOT object hash check of the
earlier steps. Tiering is still off by default, so every untiered leg is unchanged by construction.
Measurements follow the index's rules (load < 1.5, scratch under `/tmp/ecorun/tier/09/`, nothing
under `local-dev/`). No `full`, B2 or bootstrap is needed; the bootstrap for new inputs (Design 4)
only on the user's go.

---

## Risks and fallbacks

| risk | how it shows | what to do |
|---|---|---|
| the dev set is too small to move the period or pack wait (Bench tiers about 50-140 units, index evidence; Hello under 0.2 s) | candidates within noise | keep the provisional value, record "kept: within noise" (R-G) |
| 00's theta misses bar 4 on the held-out half (2-3 s workloads tier too late) | freeze stage, TD1-H | record it; theta is not re-tuned here (R-G); bar 4 is evaluated anyway; A-opt FAIL (reported) if bar 4 fails, and a theta change is a new method decided on compiler evidence |
| the evaluation disappoints after a good dev stage | EV1/EV2 below 00/01 | the result stands (index risk "tuning on the compiler overstates the gain"); a new method needs a new loop dir and starts over |
| machine load or thermal drift between baseline and tiered rows | drift check (Design 5), load at start of each row | start gate per row; baselines right before their tiered rows |
| `taskset` rows take much longer (2-3 x) | EV-p4 wall | the 900 s row limit of startup.py and 600 s of selfbuild may be too short on 4 CPUs: raise them by variable for EV-p4 only (`SELF_LIMIT_S`, `STARTUP_LIMIT_SCALE`, Design 3), logged in 9a |
| a deep-recursion program overflows at `-O0` | stack check | A-opt FAIL, reported (index risk row); step 10 proceeds (U3); D18 (c) is the follow-up |
| memory above 12 GiB with k tier jobs plus the tier split facts | EV1/EV2 RSS | bar 5 FAIL, reported; recommend a lower kmax only through a new method (a new tuning loop) |
| bootstrap needed for inputs and not given | Design 4 | status `partial`, `remaining: "evaluation (needs bootstrap for the compiler inputs)"` |

---

## Contract changes

None to the contract: the step changes only the values of constants in `EcoTiering.h` (the period
and, under D2 (a'), the pack-wait pair; R-G). Its harness variables are listed in index Part 2 row
09.

## Open questions for the master

Ruled in the index, 2026-12-18 (Part 9):

1. **Minimum CPU count:** a user decision, index **D15** (recommendation: the 4-CPU rows stay
   reported, not a veto; if tiered runs on 4 CPUs are clearly slower than untiered on bars 1-3,
   step 10 adds `kTierMinCpus`, `TierOff::Cpus` and the reason `cpus`). This step reports the rows
   and the smallest CPU count whose rows pass.
2. **Two tiered runs, one baseline run:** accepted, with this plan's "inconclusive" rule (Design
   5, written 2026-12-18 by review A14). Ruling R-H supersedes "one baseline" (confirmed by the
   master, 2026-12-18): baselines also run twice, interleaved (B T T B).
3. **Warm cache:** out of scope for D4; an information row only on request.
4. **D4:** ruled by the user, 2026-12-18 (index Part 9 U1, amended by U3): step 10 switches
   `--optimize` whatever this step's bars say; every bar is evidence for the final decision record;
   dev mode stays off by default.

---

## Index issues

1. Same-binary baselines: resolved in the index, 2026-12-18.
2. The harness overrides: resolved in the index, 2026-12-18.
3. `kTierMaxUnitOps` on the development set ("not re-derived"): resolved in the index, 2026-12-18;
   since R-F/R-G 09 only checks 00's cap (Design 2 item 4).
4. D5 is not constants-only: resolved in the index, 2026-12-18 (scratch binary here; adoption in
   10 after the user's ruling).
5. Bar 3's "Hello build" is evaluation-set work: resolved in the index, 2026-12-18.

## UNVERIFIED

- Everything about steps 00-08's code (names from the index).
- The tick granularity (`CONFIG_HZ`) of per-thread CPU timers (05 measures).
- The plan's rule for heads over the 1,024-op cap (`EcoUnitPlan.cpp`).
- Durations of the evaluation on 12 and on 4 CPUs.
- Whether `SYS_014` / `HEAP_106` quote provisional values.

## Decision record

(Filled in by this step.)
