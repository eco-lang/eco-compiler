---
status: not-started
updated: 2026-12-18
---

# `eco run` tiering 00: re-measure plan 14's rules on today's engine, with the honest tier-1 code

Step 00 of the series indexed in `plans/eco-run-tiering.md` (the index). Kind: **measurement**.
No product code changes. Scripts change only under `benchmarks/`, and one scratch `eco-run` is
built from a patch that is never landed. Where this plan and the index disagree on a name, a
constant or a rule, the index wins (index header). "Index issues" at the end lists where the index
is silent or wrong.

"Verified" means read in the code on 2026-12-18. Facts that were not checked are marked
**UNVERIFIED**.

---

## Goal

Decide again whether tiering is worth building, on today's engine and with the tier-1 code the
series would really produce:

1. Re-run plan 14's measurement (`benchmarks/eco-run-r14.py collect` and `rules`) on today's
   engine: policy `refs`, reach 3, quiet stop, wrapper-transparent depth rule, default level
   `-O0`. Every run passes `-O<l>` explicitly.
2. Measure both answers to **D13**, the split facts a tier-1 unit is extracted with:
   - **(a)** facts built at `kTierUpLevel`. This is the code of today's lazy `-O2`.
   - **(b)** the engine's base-level (`-O0`) facts. This is lazy `-O2` lowering of units cloned
     with `-O0` facts, measured with a scratch binary.

   Evaluate Model A once with each option's costs and speeds. Measure what building the second
   fact set costs in time and RSS.
3. Extend the script (and its self-test) with the tables later steps need:
   - hot time by unit ops, and the relation between ops and `-O2` lowering time, from which this
     step proposes `kTierMaxUnitOps`;
   - hot time in the init unit and in pinned units;
   - Model A with k = 2 and with k = T-1-S, plus the held-back variant on the `-O0` timeline;
   - slab bytes of the switched units' `-O2` objects;
   - `-O1` as a candidate tier level (D5, for information only).
4. Fill in the bars of index Part 5 (D12) with this session's numbers, and propose theta, k and
   `kTierMaxUnitOps`.
5. Hand step 01 its inputs: the fixed hot lists, the pinned dev-mode MLIR and the bars.

**No verdict of this step stops the series** (user ruling U3, index Part 9): the R-14A-dev and
R-14A-opt verdicts are recorded and carried to the series' final decision record (index Part 5,
"Final decision"); step 01 follows whatever they say.

### Non-goals

- Any product change. Nothing under `runtime/`, `compiler/`, the kernel folders, `design_docs/`
  or `test/` is left changed. The scratch patch is applied, built and reverted within step 3.
- Tuning anything on the evaluation set. The constants proposed here are provisional: theta is the
  series' value from here on and k is decided by 01's measured rows (review ruling R-G, index
  Part 5, "Development and evaluation sets"); 09 tunes only what Bench can move.
- Real hot detection, thread competition, live tier-0 frames. Those belong to step 01.
- 4-CPU rows (step 01 and step 09), start-up probes D3 (step 09), macOS and Windows.
- Editing the index. The decision record goes into this file, and the master carries the
  verdicts and bars into the index.

---

## Depends on / provides

### Depends on

- A bootstrap of today's tree: `build/compiler/build-kernel/bin/eco` and
  `bin/eco-compiler-boot.mlir`. On 2026-12-18 the MLIR's sha256 starts `6df292a9630215d1`,
  which is also `predloop-inputs/compiler.mlir`. Do not start a bootstrap for this plan.
- `build/runtime/src/codegen/eco-run`, built from today's tree. Its sha256 on 2026-12-18 starts
  `e10777915eb66c12`. Step 0 records the value it finds.
- `sudo -n perf`, `/usr/bin/setpriv` and `/usr/bin/time`, as plan 14 used them.
- 14's peak harness at `/tmp/ecorun/14/meas/bin/`, for rule (a1). It is scratch: see Risks.
- The spec-predict loop's fixed inputs under `/home/dev/ecorun-keep/predloop-inputs/`
  (`bench-opt.mlir`, `jit-core.txt`, `baseline/peak-o2.json`, `benchmarks/`), for the bar-4
  baselines.

### Provides (exact names; step 01 and later steps read them)

| what | where | read by |
|---|---|---|
| decision record: the R-14A-dev and R-14A-opt verdicts under D13 (a) and (b), the extra tables, the proposals, the filled bars, D13 confirmed or changed | this file, section "Decision record" | master (index Part 1 evidence, Part 4 D13/D5, Part 5 bars), 01, 02, 06, 09 |
| `kTierMaxUnitOps` proposal, theta (`kTierHotCpu`) proposal, k (`kTierThreadsMax`) proposal | decision record, "Proposals" | 06, 09 |
| fixed hot lists | `/home/dev/ecorun-keep/tier00/hotlist-<mode>-<a\|b>.csv` (copy in the session folder) | 01 |
| the dev-mode MLIR of the compiler, pinned | `/home/dev/ecorun-keep/tier00/compiler-dev.mlir` (sha256 in the record; the name 09's input set uses too) | 01, 09 (bar 2) |
| the optimized MLIR of the compiler and its source fingerprint | `/home/dev/ecorun-keep/tier00/compiler.mlir` (a copy of `eco-compiler-boot.mlir`) and `tier00/SOURCES.sha256` (`src_fingerprint` of `spec-predict-common.sh:51-57`, plus r14's `tree_hash`) | 01, 09 (Design 4's reuse test) |
| the scratch binary (D13 (b) runs, facts probe) | `/home/dev/ecorun-keep/tier00/eco-run-nf` and `tier00/eco-run-nf.patch` | 01 (its D13 (b) arm does not use it; kept for repeating 00) |
| extended script and self-test | `benchmarks/eco-run-r14.py` (`collect --set=tier00`, subcommand `tier00`) and `benchmarks/eco-run-r14-selftest.py` | 09 (to re-run on the development set), 06 (the reader must skip `tier` rows) |
| the session's raw data | `/tmp/ecorun/tier/00/hist/r14/<machine>/<run id>/` | anyone repeating the analysis |

Hot-list format (CSV, header line, one row per unit that Model A switched under the given D13
option with the series parameters):

```
head,unit,ops,hot_s,l2_s,k2_s,t0_s
```

- `head`: the unit's head function's public name, which is the key 01 uses. Unit ids are
  stable only while `plan_hash` is unchanged.
- `hot_s`: Model A's virtual clock in seconds after `main` when the unit was queued. This is the
  predicted wall time at which a tiered run would find it hot.
- `l2_s`, `k2_s`: the lowering and link costs Model A used.
- `t0_s`: the unit's tier-0 mutator seconds in the `-O0` perf run.

Rows are ordered by `hot_s`.

---

## Current state (verified 2026-12-18)

### The script

`benchmarks/eco-run-r14.py` (1,030 lines) and `benchmarks/eco-run-r14-selftest.py` (117 lines)
are plan 14's as built:

- `collect` runs twelve runs (`run_tags`, `:79-85`). Mode is dev or opt, level 0 or 2, probe
  P_short or P_long, and P_long runs once plain and once under perf.
- Every run is `env -i HOME PATH LANG ECO_RUN_UNIT_LOG=... /usr/bin/time -v eco-run --no-cache
  -O<l> --program-name=eco <mlir> -- <probe>` (`run_one`, `:430-447`). So `-O<l>` is already
  explicit, and the new `-O0` default (`EcoRunDriver.cpp:497-503`) does not change what it
  measures.
- `parse_tag` (`:88-90`) reads the level as `int(lvl[1:])`, so it would fail on a variant tag
  such as `O2nf`.
- The load check happens once, at session start, and refuses above 1.0 (`:530-534`). There is no
  per-run gate.
- The dev MLIR is made into the session's tmp folder (`:571-585`), and that folder is removed at
  the end (`:644`). So the dev MLIR is not kept.

Readers:

- `read_unit_log` (`:137-173`) keeps the `main`, `start`, `eager` and `call:*` rows and counts the
  others. It never opens `objects.csv`.
- `unit_costs` (`:187-199`) reads `call:` rows only.
- `CodeTable` (`:202-223`).
- `tiering_inputs` (`:797-821`) excludes only `__eco_init_globals`'s unit (`init_globals_unit`,
  `:793-794`).

Model A:

- `simulate_tiering` (`:259-327`) decides eligibility by `L2[u] <= p.lmax` (`:276-277`). It has
  no ops cap and no record of when a unit was queued; it returns `switched_units` only.
- `TierParams` (`:250-256`): theta 0.010, k 2, lmax 0.25, min_samples 20, hold.

Rules:

- `rules` (`:966-993`) evaluates Design 6/7 of plan 14 and writes `models.csv`.
- `check_common` (`:715-752`) checks that all P_long outputs are equal, that the plan hash is
  equal per mode, that the speculation header is equal, and the perf sanity and perturbation
  limits.
- `peak_geomean` (`:760-780`) reads 14's peak CSV.

Self-test cases are A1-A3, R1, R2, V1 and V2, plus the code-table checks (`selftest:25-106`).

### The engine facts this step measures

**One fact set, at the base level.**

- `LazyEngine::create` builds one fact set: `splitFactsParamsForLevel(lowering.optLevel)`, then
  `buildSplitFacts` (`EcoLazyEngine.cpp:266-267`), kept as `facts_` (`:271`).
- Every unit module is cloned with it: `buildUnitModuleFor(*module_, *facts_, plan_, unit)`
  (`:393-394`).
- At level 0 the facts make no `$cap` import copies, no leaf import copies and no solo stamps
  (`EcoSplit.cpp:945-952`). The environment readers are `ECO_CAP_INLINE_MAX_INSTS` (`:75-80`),
  `ECO_SPLIT_IMPORT_LEAF_MAX_OPS` (`:86-93`) and `ECO_SPLIT_SOLO_INLINE_THRESHOLD`
  (`:98-105`).
- The graph inside the facts, `symgraph::build`, does not depend on the parameters
  (`EcoSplit.cpp:373-386`). So the speculation reference graphs (`buildSpeculationRefs` over
  `facts_`, `EcoLazyEngine.cpp:350-353`) and the unit log's `refs` (`:794`) are the same at every
  facts level. Forcing level-0 facts changes only import copies and solo stamps.

**Where the fact build sits.** `create` runs inside `loadProgram` (`EcoProgramLoader.cpp:254-255`)
outside any `scope(...)`. The only phase timed nearby is "JIT unit plan" (`:184-190`). So no row
of the lowering report holds `buildSplitFacts`, and its cost has to be timed in the scratch
binary (Design 4).

**The `$cap` prepass.** `runCapInlinePrepass` reads `ECO_CAP_INLINE_MAX_INSTS` itself
(`EcoBackend.cpp:5229-5232`). Setting that variable to 0 also turns off the in-unit prepass, which
is why the index labels the `O2env` fallback a lower bound.

**The unit log** (`EcoLazyEngine.cpp:785-815`):

- `functions.csv`: `index,name,unit,ops`.
- `plan.csv`: `unit,ops,members,refs`. It has no pinned flag.
- `events.csv`: first line `... level= mode= threads= plan_hash= speculate= spec_threads=`, then
  the columns `unit,trigger,...,object_bytes,cache,spec`.
- `code.csv`: `function,start,size`.
- `objects.csv`: `object,unit,code_start,code_size,data_start,data_size,link_s,sha256`.

**Start rows and pinned units.**

- Before `main` the engine links the data unit, the units of `__eco_init_globals` and `eco_main`,
  and every pinned unit (`EcoLazyEngine.cpp:887-901`). Each gets a `start` row (`:1042`).
- A unit is pinned when it holds a function that is not lazy-callable (`EcoUnitPlan.cpp:447`,
  `EcoUnitPlan.h:71`).
- So pinned units = units with a `start` row, minus the units of `__eco_init_globals` and
  `eco_main`, minus the data unit.

**Threads.**

- `effectiveJitThreads` gives T = min(cpus, cap 8) (`EcoUnitScheduler.cpp:59-65`).
- `speculativeThreadCount` gives S = max(1, (T-1)/2) (`EcoSpeculation.cpp:107-114`). That is 3 on
  this 12-CPU machine, so T-1-S = 4.
- The header's `threads=` and `spec_threads=` record both.

### The harnesses this step borrows

**14's peak harness** (`/tmp/ecorun/14/meas/bin/peak.sh`):

- Engines `eco-run-dev-O0` and `eco-run-dev-O2` pass `RUN_WRAP_FLAGS=-O0` or `-O2`
  (`peak.sh:96-97`), so the level is explicit.
- `--no-cache` is not passed. Whether `eco-run` caches without `--cache-dir` is **UNVERIFIED**
  (`EcoRunDriver.cpp:665-667` says the cache is null "with no --cache-dir", but
  `cache::resolveConfig` was not read). Design 6 adds `--no-cache` to the scratch copy.

**`spec-predict-peak.sh`:**

- It runs the 26 `jit-core` workloads with `--no-cache -O2` on `predloop-inputs/bench-opt.mlir`
  (`spec-predict-peak.sh:23`).
- It writes under `RAW_ROOT=/tmp/ecorun/predloop`, hard-coded in `spec-predict-common.sh:12`.
- The wrapper's launcher execs `$WRAP_ERUN $WRAP_FLAGS` (`spec-predict-wrap.sh:16-18`), so
  `WRAP_ERUN` can be a script.

**The json-long probe** is `eco-run -O2 --no-cache --report-lowering bench-opt.mlir -- --json
--warmup 262 --runs 10 json=25000` (`spec-predict-probe.sh:34-35, 61`). Its stdout is a JSON
document whose `workloads[0].medianMs` is the bar-4 quantity (seen in
`/tmp/ecorun/predloop/04-wrappers-depth/probe/json-long.out`).

### Today's figures the bars start from

| figure | value |
|---|---|
| optimized self-build at `-O2` (method `04-wrappers-depth`) | 138.63 / 137.33 s, mean **137.98 s** |
| the same at `-O0` | 145.72 s |
| `-O2` lazy pauses | 60.5 / 59.6 s |
| jit-core D1 against AOT | 1.052 |

All from `benchmarks/spec-predict-loop.md` section 10. These are not inputs to this step. The
session measures its own P2 and P0 with r14's command, and they are expected to be close to these
values.

---

## Design

### 1. Runs: the session matrix (`collect --set=tier00`)

Tags follow `<mode>-<variant>-<probe>[-perf]`, where the variant is one of `O0`, `O2`, `O2nf` and
`O1`. Every P_long and P_short command, environment, check and cleanup is 14's (`run_one`,
`long_args`, `SHORT_ARGS`). The new runs differ only in the binary, the level and one scratch
variable.

| # | tag (m = dev, opt) | binary | level | extra environment | used for |
|---|---|---|---|---|---|
| 1-4 | `m-O0-short`, `m-O2-short` | stock | 0 / 2 | none | rules (a2), (o1); bar 3 |
| 5-6 | `m-O0-long`, `-perf` | stock | 0 | none | Model A's base (both options), P0, RSS_0 |
| 7-8 | `m-O2-long`, `-perf` | stock | 2 | none | **D13 (a)**: r(u), L_2, K_2, P2, RSS_2, slab bytes |
| 9-10 | `m-O2nf-long`, `-perf` | scratch | 2 | `ECO_SCRATCH_FACTS_LEVEL=0` | **D13 (b)**: r(u), L_2, K_2 on base facts, RSS |
| 11 | `m-O1-long-perf` | stock | 1 | none | D5 (information; there is no plain twin, so it gets no perturbation check) |
| 12 | `m-facts-probe` | scratch | 0 | `ECO_SCRATCH_FACTS_PROBE=1` | cost of the second fact set (Design 4); P_short's command, and the program never starts |
| 13 | `m-facts-main` | scratch | 0 | `ECO_SCRATCH_FACTS_PROBE=main` | the tier facts build **after main, serial and niced** (review ruling R-C): P_long's command; at `markMainStarted` the scratch starts one thread that calls `setSpeculativePriority` and then builds the `kTierUpLevel` set serially beside the running program (today's `buildSplitFacts` is not serial: it fans out over the context's pool through `eco::forEachChunk`, `EcoSplit.cpp:395, 434, 462` and `EcoSymbolGraph.cpp:193`; the scratch patch forces one chunk there, as 06's `serial` flag will, Part 10 B2; the earlier before-main facts probe measured the parallel build and is no evidence for this row); it prints `ms`, `rss_kb` growth (06's `kTierFactsBytes`), and the longest time spent on one top-level function (06's cancellation interval, the facts part of its exit-wait bound); the run's wall time against row 5's is the build's cost to the mutator. Output must equal row 5's |
| 14 | `m-O2nf-long-r2`, `m-O2-long-r2` | scratch / stock | 2 | as rows 9 / 7 | the second plain run of each D13 arm, in the order `O2nf` then `O2`, so rows 7, 9, 14 form an interleaved A-B-B-A block per mode (review ruling R-H): D13 is decided on these measured walls (4.10), and the per-arm spread `|run1 - run2| / mean` is the noise the D13 threshold must exceed |

Counted from the table (review A11): rows 1-4 are 4 runs in all (2 per mode); per mode rows 5-6,
7-8, 9-10 and 14 are 2 runs each and rows 11, 12 and 13 one each, 11 per mode. **That is 26
runs: 4 + 2 x 11.** Of them **20 are P_long-scale** (per mode rows 5-11, 13 and 14: 10); rows 12
never start the program. The order is the four short runs, then for each mode rows 5-13 in table
order and row 14 last, so each perf run directly follows its plain twin.

`--set=r14` (the default) keeps 14's twelve runs and 14's order. `rules` reads only those twelve
tags, so it works unchanged on a tier00 session; that gives the 14 replication.

**The fallback (index Part 5):** if the scratch build is refused (step 3 fails), rows 9-10 become
`m-O2env-long-perf` only. That is the stock binary at `-O2` with `ECO_SPLIT_IMPORT_LEAF_MAX_OPS=0
ECO_SPLIT_SOLO_INLINE_THRESHOLD=0 ECO_CAP_INLINE_MAX_INSTS=0`. It is labelled "lower bound on (b)"
everywhere, and the facts probe is dropped: the facts cost then comes from the start-up
difference of rows 5 and 7, labelled UNVERIFIED.

### 2. Gate, records, outputs

- **Gate per run** (index Part 5): before each run, wait until the 1-minute load is below `--gate`
  (default 1.5 for tier00). Print the load every 60 s, and fail the session after 30 minutes. The
  session-start refusal stays as it is: 1.0 unless `--force`.
- **Records per run** (appended columns of `runs.csv`, so old readers by header name still work):
  - `variant`;
  - `eco_run_sha256`, per run: two binaries are used;
  - `env_extra`;
  - `affinity` (`os.sched_getaffinity(0)` as a CPU list);
  - `threads` and `spec_threads` (from the events header);
  - `facts_level`, `facts_ms`, `facts_rss_kb`, `facts_hwm_kb` (from the scratch binary's stderr
    line, empty for the stock binary).
- **`session.json`** gains:
  - `eco_run_nf` and `eco_run_nf_sha256`;
  - `eco_run_nf_patch_sha256`;
  - `set`;
  - `gate`;
  - `eco_dev_mlir_kept`.
- **Kept dev MLIR:** `--keep-dev-mlir=PATH` copies the dev MLIR there before the tmp folder is
  removed. Its sha256 is already in `session.json` (`eco_dev_mlir_sha256`).

### 3. The scratch binary (`eco-run-nf`), never landed

The index first asked for "a one-line patch" forcing `splitFactsParamsForLevel(0)` (now aligned with this design, 2026-12-18). This plan makes the
override and a timing line switchable by environment instead, for three reasons:

- **One binary serves three uses**: the (b) runs, the facts probe, and the bar-4 (b) baselines.
- **Without the variables it behaves as stock.** This is checked once in step 3.
- **The facts cost is measured directly** and not inferred from a start-up difference that also
  contains `-O2` start-up lowering.

The patch touches `runtime/src/jit/EcoLazyEngine.cpp` only, in `LazyEngine::create`. The two
fact-building lines become:

```cpp
    // SCRATCH, plans/eco-run-tiering-00-remeasure.md; never landed.
    auto statusKb = [](const char *key) -> long {
        long kb = -1;
        if (FILE *f = std::fopen("/proc/self/status", "r")) {
            char line[256];
            const size_t n = std::strlen(key);
            while (std::fgets(line, sizeof line, f))
                if (std::strncmp(line, key, n) == 0) { kb = std::atol(line + n); break; }
            std::fclose(f);
        }
        return kb;
    };
    auto timedFacts = [&](unsigned level) {
        SplitFactsParams p = splitFactsParamsForLevel(level);
        const long r0 = statusKb("VmRSS:");
        const auto t0 = std::chrono::steady_clock::now();
        auto f = buildSplitFacts(*e->module_, p.imports, p.leafMaxOps, p.soloThreshold);
        const double ms = std::chrono::duration<double, std::milli>(
                              std::chrono::steady_clock::now() - t0).count();
        std::fprintf(stderr, "eco-run-scratch: facts level=%u ms=%.1f rss_kb=%ld hwm_kb=%ld\n",
                     level, ms, statusKb("VmRSS:") - r0, statusKb("VmHWM:"));
        return f;
    };
    unsigned factsLevel = lowering.optLevel;
    if (const char *s = std::getenv("ECO_SCRATCH_FACTS_LEVEL"); s && *s)
        factsLevel = (unsigned)std::strtoul(s, nullptr, 10);
    auto facts = timedFacts(factsLevel);
    if (facts && std::getenv("ECO_SCRATCH_FACTS_PROBE")) {
        auto tier = timedFacts(2);   // the D13 (a) second set, with the first alive
        std::fflush(nullptr);
        std::_Exit(tier ? 0 : 1);
    }
```

The rest of `create` is unchanged; `if (!facts)` follows as today.

- **The probe** builds the engine's base set, then the `kTierUpLevel` set with the first still
  alive. That is exactly the memory situation of D13 (a). It then exits. With the value `main`
  (row 13) `create` builds only the base set and does not exit; the scratch's `markMainStarted`
  starts the niced build thread instead, and the probe line is printed when it finishes.
- **Probe output:**
  - the second line's `ms` is the build time of the tier facts;
  - its `rss_kb` is the resident growth they cause;
  - its `hwm_kb` is the process peak, transient included.
- **The (b) runs** print one line per run (`level=0`). The stock `-O2` runs print nothing, since
  they use the stock binary. Stderr is not part of any check.
- **`eco-run-nf.sh`**, beside the binary, is
  `#!/bin/sh\nECO_SCRATCH_FACTS_LEVEL=0 exec /home/dev/ecorun-keep/tier00/eco-run-nf "$@"`. It is
  the `WRAP_ERUN` of the bar-4 (b) rows (Design 6).

### 4. Analysis (`eco-run-r14.py tier00`)

```
eco-run-r14.py tier00 --hist=DIR --run=<id> --peak-dev=<id> --peak-o2=<json>,<json>
                      --peak-o2nf=<json>,<json> --json-o2=<file>,... --json-o2nf=<file>,... --keep=DIR
```

It prints every table below to stdout and writes three things:

- `<run dir>/tier00.json`: every number of the decision record, machine-readable;
- `<run dir>/tier00-models.csv`: one row per Model A evaluation, with the columns of
  `models.csv` plus `option`, `max_ops`, `excluded`;
- `<keep>/hotlist-<mode>-<a|b>.csv`, also copied into the run dir.

It exits 1 if a verdict is `not evaluated` because a run failed, as `rules` does.

**4.1 Series parameters (Model A as the series designs it).** These replace 14's choices where the
index changed them:

| parameter | 14 | series (this step) | source |
|---|---|---|---|
| theta | 10 ms | 10 ms (`kTierHotCpu`, provisional) | index 3.1 |
| k | 2 | 2 (`kTierThreadsMax`, provisional); variants k = 1 and k = T-1-S | index 3.1 |
| exclusion | the init unit; L_2 > Lmax 0.25 s | pinned units and the data unit; ops > `max_ops` (the proposed `kTierMaxUnitOps`, 4.4); `lmax` = infinity | index 3.2, D7 |
| init and main units | the init unit excluded | eligible; their L_2, K_2 come from `start` rows | index 3.2 |
| costs | `call:` rows | `call:` rows, plus `start` rows for start-up units | this plan |
| tier facts build | none | under (a) only: no tier job starts before the second fact set exists. `TierParams.facts_s` = row 13's measured `ms` of the mode (after main, serial, niced), seeds every tier thread's free time (`free = [max(p.hold, p.facts_s)] * p.k`) and is added once to `bg_cpu`; under (b) `facts_s` = 0 | review A6; index 3.3 rule 12 |

`simulate_tiering` gains a keyword `ops=None` (unit to plan ops), `TierParams.max_ops: int = 0`
(0 means no cap) and `TierParams.facts_s: float = 0.0`. `eligible(u)` adds `(p.max_ops == 0 or
ops[u] <= p.max_ops)`. The return value gains:

- `queued_at`: unit to the virtual clock when it was queued;
- `published_at`: unit to the virtual clock when its tier-1 code is published (the existing `up`).

With 14's parameters (`facts_s` = 0) the outputs are unchanged, so cases A1-A3 still pass.

**What Model A leaves out (review A6; printed under every verdict).** Every omission favours GO:
thread competition between tier jobs, the mutator, thread 0, speculation and the GC markers; the
publication cost on the mutator (`membarrier`); the sampler's cost and detection lag; and **no OSR**:
the model switches every later sample of u to tier-1 speed once `up[u] <= v`
(`eco-run-r14.py:315-317`), while frames already running in u, and calls inside u, stay in tier 0
until they return (index 3.2). The facts build is the one cost it now carries. So **a GO at 00 is
necessary, not sufficient**: a verdict here is evidence, and 01's measured rows are the stronger
evidence (index Part 2 row 01); neither stops the series (U3). The record prints this sentence beside the verdicts.

**Inlining bias (review A5, printed with the verdicts).** Units called at `-O0` but never at `-O2`
(14: 6,826 dev / 3,508 opt, holding 10.3 % / 3.9 % of tier-0 unit time) have their work inlined
into callers through import copies; perf charges it to the callers (whose r(u) rises), and the
units themselves have no L_2, so Model A keeps their time at `-O0` speed: the same work is counted
twice, against (a) only. The script prints, per option and mode, the tier-0 seconds in units
called in `O0` but not in `x`, and their hot count. This is why D13 is not decided on Model A
(4.10).

**4.2 Verdicts under D13 (a) and (b).** For option x in {a: `O2`, b: `O2nf`} and each mode, the
Model A inputs are:

- samples, pauses and residual from the mode's `O0` perf run (as 14);
- `counts2`, `time2` from the `x` perf run;
- `L2`, `K2` from the `x` perf log (`call:` plus start-up `start` rows);
- `ops` from `plan.csv`;
- `excluded` = pinned units.

The verdict functions are 14's `verdict_a_dev` and `verdict_a_opt`, unchanged. Their inputs:

- (a1): `peak_geomean`, as in 14. It reads the dev engines and does not depend on x.
- (a2), (o1): the P_short runs, independent of x.
- (a3): P_{dev,0} is the `dev-O0` perf exit.
- (o2): P_{opt,2} is the **stock** `opt-O2` perf exit under both options. A-opt must beat what
  `--optimize` gives today.
- (a4), (o3): Mpred_x = RSS_0 + max(0, RSS_x - RSS_0) + sum of the switched units' `object_bytes`
  in the `x` log + (under (a) only) row 13's tier-facts `rss_kb` for the mode. Besides 14's
  `<= 12 GiB`, the series verdicts also apply bar 5's second clause (review A6): **Mpred_x <=
  RSS_0 + 1 GiB**, else NO-GO for that use (printed as `(a4')` / `(o3')`; recorded, U3).

Six verdict lines are printed:

- `R-14A-dev` and `R-14A-opt` with 14's parameters on (a). This is the replication, identical to
  `rules`' output.
- `R-14A-dev [D13 a]`, `R-14A-opt [D13 a]`, `R-14A-dev [D13 b]` and `R-14A-opt [D13 b]` with the
  series parameters.

The series' decision uses the four `[D13 x]` lines. Index Part 5 bar 1 adds a condition: **if
Model A predicts a gain under 5 % against P2 for A-opt, A-opt's verdict is NO-GO** (recorded and
carried forward, U3). The printout says so next to the (o2) line.

**4.3 Variants (information, `tier00-models.csv`).** Under each option, with series parameters
unless stated:

- k in {1, 2, T-1-S};
- the held-back variants: `hold` = the `O0` log's last `spec` lowering (the tiered run's own
  speculation) and, as 14 printed it, the `x` log's;
- theta in {1, 3, 10, 30, 100} ms at k = 2;
- 14's sweep grid, for continuity.

**4.4 Hot time by unit ops, the ops-to-L_2 relation, `kTierMaxUnitOps`.**

- **Buckets** of plan ops: (0, 64], (64, 128], (128, 256], (256, 512], (512, 1024],
  (1024, 2048], (2048, 4096], (4096, 8192], (8192, 16384], above 16384. The plan's cap is
  `kDefaultUnitMaxOps` = 1024 (`EcoUnitPlan.h:85`), so units above it are single large functions.
- **Columns per bucket and option:**
  - units in the plan;
  - units called at `-O0`;
  - units hot (tier-0 time >= theta);
  - tier-0 hot seconds and their share of unit time;
  - rows and p50, p95 and max of L_2 over **every `-O2` lowering row** of the `x` log: `call:` rows
    of any `spec` value, `spec` rows that lowered, and `start` rows (review ruling R-F). Speculation
    lowers the largest units, so demand rows alone miss them: in 14's session the 35,515-op unit
    took 18.0 s (dev: 35,618 ops, 16.4 s) in a `spec` row, while every bucket above 1,024 ops had
    fewer than 20 demand rows;
  - the same p50 / p95 / max over demand rows only (`call:` with `spec` = `none`), for the
    relation;
  - the sum of L_2 over hot units.
- **Relation:** a least-squares line L_2 = a + b x ops over the demand rows, with r², printed per
  option. It is for information; the cap does not use the fit.
- **Proposed `kTierMaxUnitOps` (R-F):** 0.25 s is 14's Lmax, the exit-wait bound of D7 (one
  emission cannot be cancelled, HEAP_103), so the rule is on the **maximum**, not on p95. Let B be
  the smallest bucket that holds **any** `-O2` lowering row of (a) with L_2 > 0.25 s; X is B's lower
  bound (the largest upper bound below B). A bucket with few rows, or none, **never inherits a
  pass**: it is judged by the rows it has, and every bucket above B is excluded whatever its rows.
  If X would fall below 1,024 (a multi-function unit above Lmax), X = 1,024 and the record lists
  the units of 1,024 ops or fewer above Lmax with their L_2 (they are D7's accepted exit wait). On
  14's data (all `-O2` lowering rows) the rule gives **X = 2,048**: the maximum is 0.217 / 0.227 s
(dev / opt) in (1024, 2048], 0.63 / 0.59 s in (2048, 4096], and 16.4 / 18.0 s above 16,384.
- **Printed beside the proposal:**
  - the hot share above X;
  - the number of hot units above X;
  - the largest single L_2 among hot units at or below X, which is the exit wait D7 accepts.
- **D7 table:** the hot time above each candidate cap in {1024, 2048, 4096, 8192, 16384}.

**4.5 Init, main and pinned units.**

- **The unit of `__eco_init_globals` and the unit of `eco_main`:** tier-0 hot seconds, share of
  unit time, L_2 (from their `-O2` `start` row), and whether Model A switched them.
- **Pinned units:** count, hot seconds, share, the five hottest by name.

This gives index 3.2's "00 reports the hot time in both".

**4.6 Slab bytes of the switched units.** `read_objects(prefix)` is a new reader of
`objects.csv`, opened only by `tier00`, so `read_unit_log` still never opens it. It returns code
and data sizes of `unit` rows. For each option's switched set it prints:

- packed bytes: the sum of code_size + data_size;
- fresh-page bytes, an upper bound: the sum of code_size + data_size + (4096 - 1) per object.
  `FreshPages` moves the code end to a page boundary before each tier link (`low_ = roundUp(low_,
  page)`) and keeps data packed at the slab's top, under both linkers (index 3.1, Rulings R3), so
  the extra is at most one page minus one byte of padding per tier link, not roundUp(code_size)
  (review A16; `code_size` is decimal, `EcoLazyEngine.cpp:1222`);
- the tier-0 slab in use at exit: the sum over all `O0` `unit`, `data` and `stub` rows;
- the default slab, 1536 MiB (`CodeSlab.h:46-47`).

This informs `kTierSlabReserve` (03).

**4.7 `-O1` (D5, information).** Over the top 1,000 units by tier-0 time that have demand rows in
both the `O1` and `O2` logs:

- speed: sum of T_1 over sum of T_2;
- cost: sum of L_1 over sum of L_2.

D5's test is speed ratio <= 1.05 **and** cost ratio < 0.5. The script also runs Model A with `O1`
costs and speeds, with k = 2 and series parameters, for information.

**4.8 Bar-4 baselines.**

- `peak_ratio(a_json, b_json)`: the geomean over the 26 workloads (ok in both) of
  `ecoNative(b) / ecoNative(a)`, read from two `spec-predict-peak.sh` `peak-o2.json` files. In those
  files a workload's median is run.mjs's `ecoNative` (beside the per-process
  `ecoNativeProcs[i].medianMs`); there is no top-level `medianMs` (review A16). It gives O2nf over O2. Each arm is run
  **twice, interleaved** (`o2`, `o2nf`, `o2nf`, `o2`; step 4.4); the script reports each ratio of
  the two `O2` rows and of the two `O2nf` rows (the spread) and the ratio of the means.
- json-long's median for each binary: `json_median(path)` slices the JSON object out of stdout as
  `spec-predict-probe.sh:44-48` does (the run's stdout carries the GC statistics after it). Each
  binary runs **five times, interleaved** (A B A B ...); the script pools the 50 timed iterations
  per binary, reports the pooled median, and the spread as the largest relative difference between
  one run's median and the pooled median. Recorded spread across near-identical binaries is large:
  json-long medians of the spec-predict methods range 58-65.5 ms and one run's ten iterations
  50-89 ms (`/tmp/ecorun/predloop/*/probe/json-long.out`); jit-core D1 ranges 1.032-1.075
  (`spec-predict-loop.md` section 10).

Both feed bar 4: under (a) the baseline is lazy `-O2`; under (b) it is lazy `-O2` on base facts,
whose loss against (a) is reported (index bar 4).

**4.9 Plain-run predictions and the filled bars.**

- Model A replays a perf run, but the bars compare plain walls. So for each option and mode:
  Tpred_plain = (M_0 + t_pred) x exit(`m-O0-long`) / exit(`m-O0-long-perf`). The ratio is at most
  1.10 by the perturbation check.
- The bars of index Part 5, filled for the D13 option this step recommends (4.10), with the other
  option's numbers beside them:

| bar | formula | filled from |
|---|---|---|
| 1 A-opt long | T_opt <= min(P2 - 0.5 x (P2 - Tpred_plain,opt), 0.95 x P2); verdict NO-GO (recorded, U3) if Tpred_plain,opt > 0.95 x P2 | P2 = exit(`opt-O2-long`) |
| 2 A-dev long | T_dev <= min(P0 - 0.5 x (P0 - Tpred_plain,dev), 0.90 x P0) | P0 = exit(`dev-O0-long`) |
| 3 short | P_short tiered <= 1.05 x exit(`m-O0-short`), per mode; the D3 start-up probes' baselines are 09's | the short runs |
| 4 steady | jit-core geomean (tiered / lazy `-O2`) <= 1.10; json-long median <= 1.05 x the lazy `-O2` median; under (b) against `O2nf` | 4.8 |
| 5 memory | peak RSS <= 12 GiB and <= RSS_{m,0} + 1 GiB, per mode | `m-O0-long` RSS; the facts probe says how much of the 1 GiB the tier facts take |
| 6 correctness | outputs identical to `eco-compiler-boot.mlir` | every P_long run of the session |

**4.10 D13: confirmed or changed (the rule).** D13 is decided on **measured whole-run figures**,
not on two Model A predictions (review ruling R-H; the inlining bias of 4.1 differs between the
options). Per mode, W_x = the mean of the two plain walls of arm x (rows 7 and 14, rows 9 and 14),
and s = the larger of the two arms' spreads `|run1 - run2| / mean` (rows 7, 9, 14 are one
interleaved A-B-B-A block). Each threshold below is **max(the stated value, 2 x the measured spread
of the quantity)**. Recommend (a), as the index does, unless all of these hold:

- (b) costs the long runs nothing that can be seen: W_O2nf / W_O2 <= 1 + max(1 %, 2 x s) in both
  modes;
- (b)'s bar-4 losses are small: jit-core geomean O2nf / O2 (means of the interleaved pairs) <=
  1 + max(2 %, 2 x the pairs' spread), and the pooled json-long ratio <= 1 + max(2 %, 2 x its
  spread);
- the tier facts (row 13: after main, serial, niced) cost more than 0.5 GiB RSS or more than 5 s to
  build (opt mode).

If a threshold comes out above 5 % (the noise is too large to tell the options apart), the record
says "D13 not decidable on this session" and keeps (a). Model A's (b) verdicts are printed for
information only.

Then recommend (b); the series proceeds with the recommended option (U3), and the user may change
it. Separately, if Mpred under (a) exceeds 12 GiB while (b)'s does not, record it (index Part 6,
"tier split facts cost"); the series proceeds with 4.10's option and the final decision record
lists it.

**4.11 Proposals (provisional; theta kept by 09, k decided by 01, R-G).**

- **theta:** the largest theta in {1, 3, 10, 30, 100} ms whose predicted exit (k = 2, recommended
  option) is within 1 % of the best of the five, in both modes.
- **k:** 2, unless k = T-1-S predicts an exit more than 1 % lower in either mode. Then the larger,
  with the note that 01 measures it.
- **`kTierMaxUnitOps`:** 4.4.

These are model-based (no run-to-run noise); the theta proposal is the series' value from here on
(09 does not re-tune theta, review ruling R-G), and k is set by 01's measured rows (01's k wins).

**4.12 Verdict handling (was "Stop rule"; superseded by U3).** If `R-14A-dev [D13 a]` and
`R-14A-opt [D13 a]` are both NO-GO (or NO-GO and `not evaluated` for a reason other than a missing
run), the record's first line says so with the numbers; the series continues to 01 with every
input handed over, and both uses stay in the series. Further cases, fixed before any run (review
A6):

- **Both `not evaluated`** (for example a perturbed perf run or a plan-hash difference in both
  modes): no verdict exists. The session is recorded as void, the cause is fixed (`-F 499`, a new
  build) and **a new session** is taken; 01 never starts on a void session.
- **(a1) `not evaluated`** (no peak session): R-14A-dev is `not evaluated` too; it is not decided
  from 14's 2.07. A-dev's verdict waits for a peak session (no step waits for it); A-opt is
  decided alone.
- A GO is necessary, not sufficient (4.1): the record never calls a GO a prediction of success.

### 5. Why these choices (alternatives rejected)

| alternative | why not |
|---|---|
| infer the facts cost from start-up differences of the stock `-O0` and `-O2` runs (the index's first wording) | at `-O2` the start-up units also lower at `-O2`, so the difference mixes lowering and facts; the scratch probe times the build itself, with the base set alive as in D13 (a) |
| use the `ECO_SPLIT_*=0` environment for (b) | it also turns off the in-unit `$cap` prepass (`EcoBackend.cpp:5229-5232`), so it understates (b); kept only as the fallback, labelled |
| a second scratch build for the probe | one binary with switches suffices and halves the builds; behaviour without the switches is stock (checked in step 3) |
| re-evaluate 14's exact parameters only | the series changed eligibility (init eligible, pinned excluded, ops cap instead of Lmax: index 3.2, D7); the verdicts must be on the design being built; 14's are printed for continuity |
| take the k = T-1-S verdict | k is provisional (index 3.1) and 01 measures real thread competition; the model cannot see it |
| perf for the `-O1` plain twin | information only (D5); one run per mode keeps the session within about 75 minutes |
| measure bar 4 with run.mjs at another size | bar 4 is defined on the D1 harness and json-long (index Part 5); the same harness keeps the 1.052 x AOT reference comparable |

### 6. Bar-4 and (a1) harness copies (scratch, `/tmp/ecorun/tier/00/bin/`)

- **`spec-predict-{common,peak,wrap}.sh`** are copied, with two `sed` edits:
  - `RAW_ROOT=/tmp/ecorun/tier/00/raw`;
  - the `. /work/benchmarks/spec-predict-common.sh` line points at the copy.

  Nothing in `benchmarks/` changes for this, so the spec-predict loop's harness and its change log
  stay untouched.
- **14's `peak.sh` and `eco-run-wrap.sh`** are copied to `/tmp/ecorun/tier/00/bin/peak14/` with one
  edit: `RUN_WRAP_FLAGS=-O0 --no-cache` and `RUN_WRAP_FLAGS=-O2 --no-cache` (Current state, the
  cache default is UNVERIFIED). Their history folder is `/tmp/ecorun/tier/00/hist`, whose
  `machine-name` and `peak/<machine>/runs.csv` header are copied from `/tmp/ecorun/14/meas/hist/`.

---

## Implementation steps

All commands run from `/work`. Rules that apply to every step:

- `ulimit -c 0`.
- Every command runs once, with output to a file under `/tmp/ecorun/tier/00/`, and the file is
  read afterwards (CLAUDE.md "Running Tests").
- Never two heavy jobs at once.
- `git` does not work in `/work`.
- `rm -rf` only on absolute paths.
- Nothing is written under `/work/local-dev/`.
- Commit messages only when the user asks (`GITSTYLE.md`, no attribution trailers).

### Step 0: preconditions

1. `nproc` (12), `/opt/llvm-mlir/bin/llvm-config --assertion-mode` (OFF), `sudo -n perf --version`,
   and `ls /usr/bin/setpriv /usr/bin/time`.
2. `sha256sum build/runtime/src/codegen/eco-run build/compiler/build-kernel/bin/eco-compiler-boot.mlir`,
   written to `/tmp/ecorun/tier/00/start.sha`. This is the stock binary the session measures.
3. `grep -n 'kDefaultSpeculatePolicy =\|kSpeculationReach =' runtime/src/jit/EcoSpeculation.h`
   must show `Refs` and `3`.
4. The fixed inputs: `cd /home/dev/ecorun-keep/predloop-inputs && sha256sum --quiet -c SHA256SUMS`.
5. 14's peak harness exists (`/tmp/ecorun/14/meas/bin/peak.sh`). If not, restore it from
   `/tmp/ecorun/01/ext/` as 14's As built item 2 did. If that is also gone, R-14A-dev's (a1) is
   `not evaluated (no peak session)`; say so in the record and continue (a1 does not depend on
   D13).

**Check:** each item prints the expected value. `start.sha` exists.

### Step 1: self-test cases first (they must fail)

Add these cases to `benchmarks/eco-run-r14-selftest.py` before any script change:

| case | input | expected |
|---|---|---|
| T1 | `parse_tag("dev-O2nf-long-perf")`, `parse_tag("opt-O1-long-perf")`, `parse_tag("dev-facts-probe")`, `parse_tag("opt-O2-long-r2")` | `("dev", 2, "O2nf", "long", True)`, `("opt", 1, "O1", "long", True)`, `("dev", 0, "facts", "probe", False)`, `("opt", 2, "O2", "long", False)` with repeat 2 (a sixth element `rep`, 1 by default) |
| T2 | A1's input with `ops={0: 2000}`, `TierParams(max_ops=1024, lmax=inf)` | `switched` 0, `t_pred` 10.0 |
| T3 | the same with `max_ops=4096` | `t_pred` 5.06, `queued_at[0]` 0.010, `published_at[0]` 0.120 |
| T4 | a unit log whose events hold `start` rows for units 0 (`__eco_init_globals`), 1 (`eco_main`), 2, 5 and the data unit, and a `call:` row for 3 | `pinned_units(log)` = {2, 5} |
| T5 | `unit_costs(events, include_start=True)` on T4's log with times on the start rows | L and K for units 0, 1, 2, 5 and 3 |
| T6 | `ops_buckets` and `propose_max_ops` on synthetic rows: 30 rows per bucket up to 2048 with L_2 0.05 s, 30 rows in (2048, 4096] with max 0.4 s | proposal 2048 |
| T6b | (R-F, sparse bucket) as T6 but (1024, 2048] has only 3 rows, one with L_2 0.30 s, and (2048, 4096] has none | proposal 1024; the sparse bucket does not inherit (512, 1024]'s pass |
| T6c | (R-F, outlier from speculation) as T6, plus one `spec` row of 18.0 s at 35,000 ops and no demand row above 4096 | proposal 2048, not "no cap"; with the `spec` row dropped from the input it is still 2048 because (2048, 4096] fails |
| T6d | (R-F, maximum not p95) 100 rows in (512, 1024], 99 at 0.05 s and one at 0.30 s | proposal 1024 (the floor: the plan's own unit cap), and the 0.30 s unit is listed as accepted exit wait; with p95 it would have passed unnoticed |
| T7 | `read_objects` on `unit,7,1000,5000,f000,100,0.1,ab` and a `stub` row | {7: (5000, 100)}; `slab_bytes({7})` = packed 5100, fresh (upper bound) 9195 = 5000 + 100 + 4095 |
| T8 | `peak_ratio` on two small JSONs in the `peak-o2.json` layout (`ecoNative` per workload; a: 100/110 ms, b: 200/180 ms, one not ok) | geomean of 1.1 and 0.9 over the two ok workloads; a file with only `medianMs` fails loudly |
| T8b | `json_median` on a stdout file holding the JSON object followed by `=== GC Statistics ===` lines; and pooling of two such files | the JSON's `medianMs`; the pooled median of their `timesMs` |
| T8c | `simulate_tiering` with A1's input and `facts_s=0.5` | `published_at[0]` 0.61, `bg_cpu` 0.61 (0.5 + 0.11) |
| T9 | `parse_facts_line("eco-run-scratch: facts level=2 ms=812.5 rss_kb=301234 hwm_kb=9123456")` | (2, 812.5, 301234, 9123456) |
| T10 | `fill_bars(P2=100, Tpred_opt=80, P0=150, Tpred_dev=120, S0={"dev":30,"opt":33})` | bar 1 90.0, bar 2 135.0, bar 3 31.5 / 34.65 |
| T11 | `gate_wait` with a fake load source returning 2.0, 1.4 and a fake clock | waits once, prints one load line, returns |

**Check:** `python3 -I benchmarks/eco-run-r14-selftest.py > /tmp/ecorun/tier/00/selftest-red.txt
2>&1` fails at T1 (the function or the tag form is missing), with the actual value printed.

### Step 2: extend `benchmarks/eco-run-r14.py`

In this order, so each self-test case turns green as its part lands:

1. **Tags.** `VARIANTS = {"O0": 0, "O1": 1, "O2": 2, "O2nf": 2, "O2env": 2}`.
   - `parse_tag` returns `(mode, level, variant, probe, perf)` and handles `<mode>-facts-probe`.
   - `run_tags(set_="r14")` returns 14's twelve in 14's order; `run_tags("tier00")` returns
     Design 1's 26.
   - Every existing caller unpacks the new tuple. `check_common` gains a `tags` parameter
     (default `run_tags()`, r14): `evaluate_mode` and `rules` pass nothing, so `rules` is unchanged
     on any session; `tier00` passes the tier00 tags (item 5). Its perturbation loop takes the
     perf/plain pairs from the tags (`O0`, `O2`, `O2nf`; `O1` has no twin and is skipped).
2. **Model.** `TierParams.max_ops`, `TierParams.facts_s`, the `ops` keyword, `queued_at`,
   `published_at` (Design 4.1).
3. **Readers.**
   - `start_rows(log)`, `pinned_units(log)`.
   - `unit_costs(events, include_start=False)`.
   - `read_objects(prefix)`, `slab_bytes(units, objects)`.
   - `parse_facts_line(text)`, `peak_ratio(a, b)`, `json_median(path)`.
4. **Collect.**
   - Options `--set=r14|tier00`, `--eco-run-nf=PATH` (required for tier00, which refuses without
     it unless `--fallback-env` is given, which then uses rows `m-O2env-long-perf`),
     `--keep-dev-mlir=PATH` and `--gate=X`.
   - Per-run extra environment: Design 1's table. The `LEAK` refusal of the parent environment
     stays. The new variables are only ever put into the child's `env -i` list.
   - The per-run gate (`gate_wait`).
   - The new `runs.csv` columns and `session.json` keys (Design 2).
   - The facts probe row:
     - check `rc == 0` and two `eco-run-scratch: facts` lines in its `.err`;
     - no output file is expected;
     - no unit log is read (the engine stopped inside `create`, before the log's header was
       written; a log file may exist with a partial header and is ignored).
5. **`tier00` subcommand.** Design 4.2-4.12.
   - It reuses `Session`, `check_common(sess, mode, tags=run_tags("tier00"))` (once per mode;
     the perturbation check covers `O2nf` against its plain twin and skips `O1`) and
     `peak_geomean`.
   - It writes `tier00.json`, `tier00-models.csv`, the hot lists, and a Markdown file
     `tier00-tables.md` holding every table in the record's layout, so the record can be pasted.
6. Update the module docstring and usage text.

**Check:**

- `python3 -I benchmarks/eco-run-r14-selftest.py > /tmp/ecorun/tier/00/selftest.txt 2>&1` prints
  `ALL OK`.
- Changing T2's expected `t_pred` to 9.0 makes it fail with `t_pred = 10.0...`. Revert.
- `python3 -I benchmarks/eco-run-r14.py rules --hist=/tmp/ecorun/14/meas/hist
  --run=20261217-112802-r14-lazy --peak-dev=20261217-111240-r14-peak-dev` (14's session) prints
  the same two verdict lines as `/tmp/ecorun/14/meas/rules.txt`. That shows the refactor kept
  `rules`. If 14's session is gone, say so, and rely on A1-A3, V1 and V2.

### Step 3: the scratch binary

1. `B=/tmp/ecorun/tier/00; mkdir -p $B/orig /home/dev/ecorun-keep/tier00`, then
   `cp runtime/src/jit/EcoLazyEngine.cpp $B/orig/`.
2. Apply Design 3's change by hand to `runtime/src/jit/EcoLazyEngine.cpp`. Add `<cstring>` and
   `<chrono>` includes if they are missing. Write the diff with
   `diff -u $B/orig/EcoLazyEngine.cpp runtime/src/jit/EcoLazyEngine.cpp >
   /home/dev/ecorun-keep/tier00/eco-run-nf.patch`.
3. `cmake --build build --target eco-run > $B/build-nf.txt 2>&1`, then
   `cp build/runtime/src/codegen/eco-run /home/dev/ecorun-keep/tier00/eco-run-nf`. Write
   `eco-run-nf.sh` (Design 3) and `chmod +x` it.
4. **Restore:** `cp $B/orig/EcoLazyEngine.cpp runtime/src/jit/EcoLazyEngine.cpp`, then
   `cmake --build build --target eco-run > $B/build-restore.txt 2>&1`. Then
   `sha256sum build/runtime/src/codegen/eco-run` must equal `start.sha`'s line. The build is
   reproducible (`spec-predict-loop.md` step 10). If it differs, stop and investigate before any
   measurement: the stock rows would not measure the recorded binary.
5. **Smoke checks** (untimed):
   - `env -i HOME=$HOME PATH=/usr/bin:/bin ECO_SCRATCH_FACTS_LEVEL=0 /home/dev/ecorun-keep/tier00/eco-run-nf
     -O2 --no-cache /home/dev/ecorun-keep/predloop-inputs/hello-opt.mlir > $B/smoke-nf.txt 2>&1`:
     status 0, one `facts level=0` line.
   - The same without the variable: one `facts level=2` line.
   - The same with `ECO_SCRATCH_FACTS_PROBE=1` at `-O0`: two lines, status 0.
   - The same with `ECO_SCRATCH_FACTS_PROBE=main` at `-O0` on P_short: the program's output, one
     facts line with a `max_fn_ms` field, status 0.
   - The stock binary on the same MLIR with `-O2` gives the same stdout as the scratch binary
     without variables. This is the "behaves as stock" check.

**Check:** the patch file exists, the restored sha matches, and the four smoke results hold. If
the scratch build fails or is refused, switch to the fallback (Design 1) and record why.

### Step 4: the session

1. Machine name: `mkdir -p $B/hist && cp /tmp/ecorun/14/meas/hist/machine-name $B/hist/`.
2. Run:

   ```sh
   python3 -I benchmarks/eco-run-r14.py collect --set=tier00 --hist=$B/hist --tmp-root=$B/tmp \
       --eco-run-nf=/home/dev/ecorun-keep/tier00/eco-run-nf \
       --keep-dev-mlir=/home/dev/ecorun-keep/tier00/compiler-dev.mlir --gate=1.5 tier00 \
       > $B/collect.txt 2>&1
   ```

   Expected: about 80-100 minutes. There are 20 P_long-scale runs of 2.5-3 minutes each, plus the
   gate waits while the load falls after each run.
3. **(a1)'s peak session:**

   ```sh
   ECO_RUN=$PWD/build/runtime/src/codegen/eco-run $B/bin/peak14/peak.sh --hist=$B/hist \
       --engines=eco-run-dev-O0,eco-run-dev-O2 tier00-peak-dev > $B/peak-dev.txt 2>&1
   ```

   It takes about 4 minutes and starts only below load 1.5.
4. **Bar-4 baselines** with the copies of Design 6, as an interleaved A-B-B-A block (R-H):

   ```sh
   $B/bin/spec-predict-peak.sh 00t-o2 eco-run o2 $PWD/build/runtime/src/codegen/eco-run > $B/peak-o2.txt 2>&1
   $B/bin/spec-predict-peak.sh 00t-o2nf eco-run o2 /home/dev/ecorun-keep/tier00/eco-run-nf.sh > $B/peak-o2nf.txt 2>&1
   $B/bin/spec-predict-peak.sh 00t-o2nf-r2 eco-run o2 /home/dev/ecorun-keep/tier00/eco-run-nf.sh > $B/peak-o2nf-r2.txt 2>&1
   $B/bin/spec-predict-peak.sh 00t-o2-r2 eco-run o2 $PWD/build/runtime/src/codegen/eco-run > $B/peak-o2-r2.txt 2>&1
   ```

   Then json-long, five times per binary, alternating stock and `O2nf` (`i` = 1..5), each after the
   gate:

   ```sh
   env -i HOME=$HOME PATH=/usr/bin:/bin LANG=C.UTF-8 build/runtime/src/codegen/eco-run -O2 --no-cache \
       --report-lowering /home/dev/ecorun-keep/predloop-inputs/bench-opt.mlir -- --json --warmup 262 \
       --runs 10 json=25000 > $B/json-o2-$i.out 2> $B/json-o2-$i.err
   ```

   The `O2nf` runs use `eco-run-nf.sh` in place of the stock binary (`json-o2nf-$i.out`).
5. Confirm that every run's `ok` is `true` in `runs.csv`, and that `collect.txt` shows no `FAIL`.

**Check:** `runs.csv` has 26 rows, `ok=true`. The four `peak-o2.json` files (`00t-o2`, `00t-o2nf`,
`00t-o2nf-r2`, `00t-o2-r2`), the ten json-long outputs and the peak-dev CSV exist. The kept dev
MLIR's sha256 equals `session.json`'s.

6. **Inputs for 09** (review A13): `cp build/compiler/build-kernel/bin/eco-compiler-boot.mlir
   /home/dev/ecorun-keep/tier00/compiler.mlir`, and write `tier00/SOURCES.sha256` with the value of
   `src_fingerprint` (`spec-predict-common.sh:51-57`, sourced from the scratch copy) and a second
   line `tree_hash=<r14's tree_hash>`.

### Step 5: analysis

```sh
python3 -I benchmarks/eco-run-r14.py rules --hist=$B/hist --run=<run id> --peak-dev=<peak id> > $B/rules.txt 2>&1
python3 -I benchmarks/eco-run-r14.py tier00 --hist=$B/hist --run=<run id> --peak-dev=<peak id> \
    --peak-o2=$B/raw/00t-o2/peak-o2.json,$B/raw/00t-o2-r2/peak-o2.json \
    --peak-o2nf=$B/raw/00t-o2nf/peak-o2.json,$B/raw/00t-o2nf-r2/peak-o2.json \
    --json-o2="$(ls $B/json-o2-[1-5].out | paste -sd,)" --json-o2nf="$(ls $B/json-o2nf-[1-5].out | paste -sd,)" \
    --keep=/home/dev/ecorun-keep/tier00 > $B/tier00.txt 2>&1
(cd /home/dev/ecorun-keep/tier00 && sha256sum compiler-dev.mlir compiler.mlir SOURCES.sha256 eco-run-nf eco-run-nf.patch hotlist-*.csv > SHA256SUMS)
```

**Check:**

- both outputs end with verdict lines;
- the four hot lists exist with a header and rows sorted by `hot_s`;
- every `head` in them is a function name present in the session's `functions.csv`.

### Step 6: the decision record

Add a section `## Decision record (<date>)` to this file, above "Index issues", with:

- **Inputs:**
  - run ids;
  - machine, `nproc`, MemTotal;
  - tree hash;
  - both binaries' sha256 and the patch's;
  - `llvm_assertions`, linker;
  - speculation header, `threads`, `spec_threads`;
  - the MLIRs' sha256 (the dev one pinned for 01 and 09);
  - the load at each run's start (from `runs.csv`).
- **Tables:** `tier00-tables.md` pasted:
  - 14's run table and perf table (all variants);
  - Model A under (a) and (b) with the variants;
  - 4.4 (ops buckets, relation, cap, D7 table);
  - 4.5 (init, main, pinned);
  - 4.6 (slab);
  - 4.7 (`-O1`);
  - 4.8 (bar-4 baselines);
  - the facts probe.
- **Verdicts:** the six lines, pasted from `tier00.txt`, and `rules.txt`'s two lines.
- **D13:** confirmed or changed, by 4.10's rule, with the numbers.
- **Proposals:** theta, k and `kTierMaxUnitOps`, by 4.11.
- **The bars**, filled (4.9), marked "proposed (D12); the series proceeds with them, the user may
  change them".
- **Consequences:**
  - the verdicts per use, carried to the final decision record; step 01 tests both uses (U3);
  - what changed against 14 (the moved bar: today's `-O2` is about 5 % faster than `-O0`).
- **For 01:** the paths and sha256 of the hot lists, `compiler-dev.mlir` and the bars.

Front matter: `status: done`, `updated: <date>`.

**Check:** the section exists with these parts, and `head -4` shows `status: done`.

---

## Tests

| test | asserts | run |
|---|---|---|
| `benchmarks/eco-run-r14-selftest.py` | 14's cases (A1-A3, R1, R2, V1, V2, code table) unchanged, and T1-T11 with T6b-T6d, T8b, T8c (step 1) | `python3 -I benchmarks/eco-run-r14-selftest.py` |
| `rules` on 14's recorded session | the refactor kept 14's verdicts | step 2 check |
| scratch smoke (step 3.5) | override, probe and stock behaviour | by hand, once |
| `collect` refusals | `--set=tier00` without `--eco-run-nf` (and without `--fallback-env`) exits 1 naming the option; an `ECO_RUN_UNIT_LOG` in the parent environment is still refused | by hand, once |

The scripts belong to no CMake target. No product code changes, so no suite is affected.

---

## Acceptance criteria

- [ ] The self-test prints `ALL OK`, and the deliberately broken T2 fails with its value printed.
- [ ] `rules` on 14's recorded session reproduces 14's verdict lines (or the record says the
      session is gone).
- [ ] The scratch patch is kept. The tree is restored: the stock `eco-run`'s sha256 after the
      rebuild equals `start.sha`. No file under `runtime/`, `compiler/`, the kernel folders,
      `design_docs/` or `test/` differs from step 0.
- [ ] The tier00 session has 26 runs, all `ok`. Every P_long output's sha256 equals
      `eco-compiler-boot.mlir`'s. Plan hashes agree per mode and speculation headers agree
      everywhere (or the affected verdict is `not evaluated` with its reason).
- [ ] Every run started at a 1-minute load below 1.5, as recorded in `runs.csv`.
- [ ] The decision record holds the six verdict lines, the D13 conclusion, the three proposals,
      the filled bars and the 4.4-4.8 tables.
- [ ] The self-test includes T6b-T6d (sparse buckets, a speculative outlier, the maximum rule),
      T8b and T8c; the proposed `kTierMaxUnitOps` follows 4.4's maximum rule over all `-O2`
      lowering rows.
- [ ] D13 is decided by 4.10 on the measured walls and bar-4 ratios of the interleaved repeats,
      with every threshold at least 2 x its measured spread.
- [ ] The hot lists, `compiler-dev.mlir`, `compiler.mlir`, `SOURCES.sha256`, `eco-run-nf` and its patch are under
      `/home/dev/ecorun-keep/tier00/` with `SHA256SUMS`. Nothing is written under
      `/work/local-dev/`.
- [ ] Front matter `status: done`.

---

## Invariants and documentation

- **No invariant row is added or changed.** The step adds no product code. The scratch patch
  breaks no invariant while it is applied. `facts_` is still built once and read-only (CGEN_106),
  and the override changes only which import copies are made. It is reverted in step 3.
- **Rows read and respected:**
  - CGEN_106: the plan and unit ids do not depend on the level, which is what lets runs at
    `-O0`, `-O1`, `-O2` and `O2nf` be joined by unit id; `check_common`'s plan-hash check
    enforces it;
  - CGEN_083;
  - HEAP_103: speculation, recorded per run.
- **Documentation:** the docstring of `eco-run-r14.py` gains the tier00 set and subcommand. The
  index is not edited by this step: the master copies the verdicts into Part 1, D13 and D5 into
  Part 4, and the bars into Part 5.

---

## Gates

- Run once each, output to a file under `/tmp/ecorun/tier/00/` and read there: the self-test; the
  `rules` replay on 14's session; the scratch build, restore and sha check; the session; the
  analysis.
- **Not run:** no `full`, `check`, E2E, TSan, bootstrap or `ECO_HEAP_VALIDATE`. No product code
  changed, and the stock binary is shown unchanged by its sha256.

---

## Risks and fallbacks

| risk | how it shows | what to do |
|---|---|---|
| the gain is gone on today's engine (`-O2` 5 % faster than `-O0`) | both `[D13 a]` verdicts NO-GO | recorded (4.12); the series continues (U3); the final decision record carries it |
| (b) is much worse and (a)'s facts are costly | 4.10's numbers | the series proceeds with 4.10's option; listed for the user in the final decision record (index Part 6) |
| the scratch build is refused or fails | step 3 | fallback `O2env` rows, labelled lower bound; facts cost UNVERIFIED |
| 14's peak harness in `/tmp` is gone (scratch, lost on restart) | step 0.5 | restore from `/tmp/ecorun/01/ext/`; else (a1) `not evaluated (no peak session)`; the D13 verdict lines still print their (a2)-(a4)/(o1)-(o3) parts, but A-dev stays `not evaluated` until a peak session exists (4.12; it is not decided from 14's 2.07) |
| a perf run is perturbed (> 1.10 x plain) or loses events | `check_common` | as plan 14: record again with `-F 499` once (a new session, not a re-run of one row); else `not evaluated` |
| the dev MLIR differs from 14's (the front end changed since) | `eco_dev_mlir_sha256` differs from `5688a6dc…` | expected and harmless; it is pinned for 01 and 09 from this session |
| memory: 20 compiler-sized runs one at a time; the `O2` runs peak at about 10 GiB | `/usr/bin/time` RSS | one run at a time (the scripts are sequential); the machine has about 29 GiB |
| a stale tree build makes the restored sha differ | step 3.4 | stop; investigate (stale object, changed setting) before measuring |
| the hot list's unit ids drift if the plan changes before 01 | 01's step 0 plan-hash check (its events header's `plan_hash` against 00's) and the proto log's `list_missing` | the lists are keyed by head name; 01 maps names to ids and reports names it cannot find |
| `/tmp/ecorun/tier/00` is lost before 01 | 01's inputs missing | the durable copies under `/home/dev/ecorun-keep/tier00/`; the hot lists can be regenerated by `tier00` only while the session folder exists, so 01 should follow soon |

---

## Contract changes

None. This is a measurement step and defines no contract name: the values it proposes
(`kTierMaxUnitOps` by D7's maximum rule, theta, `kTierFactsBytes`, Part 5's bars) belong to names
the index owns (3.1, Part 5), and its scratch binary's `ECO_SCRATCH_FACTS_*` variables never land
(D11).

## Open questions for the master

Ruled in the index, 2026-12-18 (Part 9):

1. **Which parameters decide:** the series parameters; 14's printed as a replication.
2. **(a1) in a tier00 session:** keeps 14's `eco-run-dev-O0` / `eco-run-dev-O2` peak engines.
3. **Bar 1's 5 % floor:** applied to Tpred_plain at this step.

---

## Index issues

1. Where the facts cost is: resolved in the index, 2026-12-18.
2. The scratch patch is "one line": resolved in the index, 2026-12-18.
3. The bars compare plain walls with a perf-run prediction: resolved in the index, 2026-12-18.
4. 00's deliverables omit 01's inputs: resolved in the index, 2026-12-18.
5. Measurement gate against r14's session-start check: resolved in the index, 2026-12-18.
6. Durable scratch: resolved in the index, 2026-12-18.

UNVERIFIED in this plan:

- whether `eco-run` uses a cache without `--cache-dir` (handled by passing `--no-cache`);
- the alignment padding inside one object's code span (4.6 counts whole objects).
