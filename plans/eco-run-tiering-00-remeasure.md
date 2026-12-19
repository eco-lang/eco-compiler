---
status: done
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

## Decision record (2026-12-18)

**First line (4.12):** all four series verdicts are GO: `R-14A-dev [D13 a]`, `R-14A-opt [D13 a]`,
`R-14A-dev [D13 b]` and `R-14A-opt [D13 b]`, and 14's two rules replicate as GO. A GO is necessary,
not sufficient (4.1); nothing here stops or skips a step (U3). D13 stays (a). Proposed:
`kTierMaxUnitOps` = 2048, k = 2, theta = 1 ms by 4.11's rule (see the caution under Proposals).

### What was not as planned

1. **The builds this plan named were stale, and were rebuilt.** The plan's "Depends on" gave
   `eco-run` `e10777915eb66c12` and `eco-compiler-boot.mlir` `6df292a9630215d1` as "a bootstrap of
   today's tree". They were not: the tree was changed at 10:56 on 2026-12-18 (shadow commit
   `13b6c9a`, 767 files, 91 of them under `compiler/src`, `runtime/src`, `elm-kernel/src` and the
   CMake files), after that `eco-run` (08:02) and that bootstrap (2026-12-17 22:25) were built.
   `cmake --build build --target eco-run` recompiled 281 steps and gave `2f82eb2c69084b99`;
   `cmake --build build --target eco` (the native compiler the harness needs, which runs Stages 1-9a
   with both fixed-point checks; not the `bootstrap` aggregate: no Stage 9b, no
   `run-eco-run-cli-tests`) gave `eco` `d49780956508866e` and `eco-compiler-boot.mlir`
   `78a2e6c2c2b738fe`. The plan said "do not start a bootstrap"; without one the session could not
   have measured today's tree, and P_long's output (new sources compiled by an old compiler) could
   not have equalled the compiler MLIR. `predloop-inputs/compiler.mlir` (`6df292a9…`) is therefore
   no longer the tree's compiler MLIR; the spec-predict loop's `check_inputs` will refuse the tree's
   sources until its fixed inputs are renewed.
2. **Scratch and keep locations** (coordinator's brief): `/tmp/ecorun/tier/00/` became
   `/tmp/ecorun/tier-build/step00/`, and `/home/dev/ecorun-keep/tier00/` became
   `/tmp/ecorun/tier-build/keep/tier00/`. The latter is in `/tmp`: it does not survive a container
   restart.
3. **The scratch patch touches three files, not one.** Design 3 says `EcoLazyEngine.cpp` only, while
   row 13 needs a serial build and the longest single function, which live in `EcoSplit.cpp` (three
   `forEachChunk` sites of `computeSplitFacts`) and `EcoSymbolGraph.cpp` (one). The patch adds a
   thread-local switch read at those four sites; on a thread that does not set it the code path is
   the stock one. All three files were restored and the rebuilt stock `eco-run` has the recorded
   sha256 again.
4. **`parse_tag` returns six elements** `(mode, level, variant, probe, perf, repeat)`, always (T1
   wrote five for most tags and six for a repeat).
5. **`propose_max_ops` and empty buckets.** As written, a lone slow row far above (T6c's 35,000-op
   row with nothing between 2,048 and 16,384) would give a cap of 16,384 over buckets that hold no
   row at all. The cap now also stops at the last bucket below B that has rows. On this session
   it makes no difference (B is (2048, 4096]).
6. **The tier facts' RSS could not be measured exactly.** The before-main probe (row 12) shows 0 MiB
   growth for the second set: the build reuses memory the loader had freed, which is already
   resident, so that figure is a lower bound, not "the facts' own size". Row 13's growth (128-158
   MiB) is the whole process's while the compiler runs, an upper bound. The upper bound is used
   for Mpred, D13 and `kTierFactsBytes`.
7. **Row 13 prints more than Design 3 lists**: `max_fn_ms`, `chunk_ms` (the per-function loops'
   total), `cpu_ms` (the thread's CPU) and `where=main`. The base set's line precedes it, so the
   row has two facts lines.
8. **The cap's rows.** The bucket tables use the option's perf log (the log Model A's costs come
   from); the cap is decided over all six option-(a) logs (plain, perf, repeat, both modes), which
   is stricter than one log.
9. **(a1)'s peak harness copy got a start gate per engine** (load below 1.5): 14's `peak.sh` checks
   the load only once, and 14's second engine had started at 3.12. The first attempt was refused
   by `peak.sh`'s own session check (load 1.32 > 1.0) and was run again after the load fell; no
   figure was taken in the refused attempt.
10. **json-long runs are wrapped in `/usr/bin/time -v`** (outside `env -i`), to have RSS and CPU.
11. **No pinned units exist in the compiler** (both modes), and the units of `__eco_init_globals`
    and `eco_main` have no mutator time after main, so 4.5's table is empty of hot time.
12. **Speculation now covers far fewer units than in 14's session** (about 18,000 `spec` rows per
    run against 61,000-67,000): the `refs` policy with reach 3. The largest units are still mostly
    lowered speculatively (4.4's table), but the buckets above 8,192 ops hold 3-5 rows.
13. **The -O0 run's speculation lasts almost the whole run** (last `spec` lowering 132 s (opt) and
    163 s (dev) after main, against 35 s in 14's session), so 4.3's "held back to the -O0 log's last
    spec lowering" variant switches nothing. It is printed as designed and means only that tiering
    cannot wait for speculation to end.

### Inputs

- Session `20261218-164440-tier00`, 26 runs, all `ok`; (a1) peak session
  `20261218-181711-tier00-peak-dev`. Raw data: `/tmp/ecorun/tier-build/step00/hist/`.
- Machine `devbox-i5-12600h`, `nproc` 12, affinity 0-11, MemTotal 30,807,176 kB; `llvm_assertions`
  OFF; JIT linker `jitlink`; `eco-run 0.3.0; LLVM 24.0.0git`.
- Tree hash `0f769db85cb798ce` (r14's `tree_hash`); `src_fingerprint`
  `ced2315726048776334c5f7f65e87a2e23a07edc30c0edd69f6bf070a0f00f3c`.
- Stock `eco-run` sha256 `2f82eb2c69084b99fbabe5637df32f929af05bcd440fdcae729251353f8bc641`
  (equal before the scratch build and after the restore). Scratch `eco-run-nf`
  `85fe2d2bcdc8a2cc0b0c5b4ec32d44ad3816d60c2a1ac6ce6edc210789b1fc1d`; its patch
  `0b086bb7b401c672b9875ad7298bca100b0162fd290722d022432afd0cef5372`.
- Compiler MLIR (optimized) `78a2e6c2c2b738fe7f66dcbc3591ba6029bfcc39d3a87c17aaee74cf9725d3d3`;
  dev-mode MLIR, pinned for 01 and 09,
  `2f13471e4fd5bfac215d81f331cc9d1a8dbee5e2bc19e3272d7c11df1309e95b`.
- Speculation: `kDefaultSpeculatePolicy = Refs`, `kSpeculationReach = 3`; every run's header says
  `threads=8`, `spec_threads=3`. Plan hashes: dev `c95fe05563edc055`, opt `9d342357ad7f58ca`.
- Load: 0.79 at the session's start; every run started below 1.5 (the largest 1.49); the load at
  each run's start is in the run table. The jit-core rows started at 1.32-1.42 and the json-long
  runs at 1.18-1.49; the peak session's engines at 0.84 and 1.40.
- Not strictly comparable with 14's session: 14's runs started at loads of 1.3-4.5, on another
  tree and another speculation policy (`plan`).

### Tables

Pasted from `tier00-tables.md` of the session (`eco-run-r14.py tier00`).

### tier00 analysis of session 20261218-164440-tier00

tree 0f769db85cb798ce, eco-run 2f82eb2c69084b99, scratch eco-run-nf 85fe2d2bcdc8a2cc (patch 0b086bb7b401c672), llvm_assertions=OFF, jitlink, nproc 12, MemTotal 30807176 kB, --no-cache, gate 1.5, compiler MLIR 78a2e6c2c2b738fe, dev MLIR 2f13471e4fd5bfac

#### Runs (each once, one at a time; every run passes --no-cache and -O<level>)

| run | binary | level | extra environment | wall s | user+sys s | user s | sys s | peak RSS GiB | load at start | main at s | units called | threads/spec | check, output |
|---|---|---|---|---|---|---|---|---|---|---|---|---|---|
| dev-O0-short | 2f82eb2c | -O0 | - | 30.16 | 97.16 | 91.83 | 5.33 | 2.97 | 1.31 | 15.54 | 15221 | 8/3 | ok d71ec214 |
| dev-O2-short | 2f82eb2c | -O2 | - | 71.27 | 244.54 | 239.12 | 5.42 | 3.00 | 1.33 | 15.59 | 11079 | 8/3 | ok d71ec214 |
| opt-O0-short | 2f82eb2c | -O0 | - | 29.21 | 102.04 | 96.54 | 5.50 | 3.24 | 1.45 | 16.58 | 11170 | 8/3 | ok d71ec214 |
| opt-O2-short | 2f82eb2c | -O2 | - | 65.12 | 230.13 | 224.42 | 5.71 | 3.07 | 1.42 | 17.23 | 9165 | 8/3 | ok d71ec214 |
| dev-O0-long | 2f82eb2c | -O0 | - | 178.33 | 294.32 | 284.58 | 9.74 | 9.97 | 1.28 | 15.38 | 23467 | 8/3 | ok 78a2e6c2 |
| dev-O0-long-perf | 2f82eb2c | -O0 | - | 178.51 | 296.06 | 286.25 | 9.81 | 9.92 | 1.43 | 15.74 | 23467 | 8/3 | ok 78a2e6c2 |
| dev-O2-long | 2f82eb2c | -O2 | - | 170.57 | 401.31 | 392.30 | 9.01 | 10.03 | 1.48 | 15.90 | 16617 | 8/3 | ok 78a2e6c2 |
| dev-O2-long-perf | 2f82eb2c | -O2 | - | 170.81 | 406.26 | 395.99 | 10.27 | 9.84 | 1.42 | 15.94 | 16617 | 8/3 | ok 78a2e6c2 |
| dev-O2nf-long | 85fe2d2b | -O2 | ECO_SCRATCH_FACTS_LEVEL=0 | 160.68 | 388.17 | 378.67 | 9.50 | 10.02 | 1.35 | 15.87 | 23467 | 8/3 | ok 78a2e6c2 |
| dev-O2nf-long-perf | 85fe2d2b | -O2 | ECO_SCRATCH_FACTS_LEVEL=0 | 163.22 | 393.24 | 382.80 | 10.44 | 9.68 | 1.47 | 16.22 | 23467 | 8/3 | ok 78a2e6c2 |
| dev-O1-long-perf | 2f82eb2c | -O1 | - | 167.82 | 389.60 | 379.82 | 9.78 | 9.93 | 1.33 | 16.12 | 16626 | 8/3 | ok 78a2e6c2 |
| dev-facts-probe | 85fe2d2b | -O0 | ECO_SCRATCH_FACTS_PROBE=1 | 8.37 | 43.27 | 40.28 | 2.99 | 1.97 | 1.37 | - |  | / | ok  |
| dev-facts-main | 85fe2d2b | -O0 | ECO_SCRATCH_FACTS_PROBE=main | 178.40 | 294.25 | 285.66 | 8.59 | 9.95 | 1.37 | 15.83 | 23467 | 8/3 | ok 78a2e6c2 |
| dev-O2nf-long-r2 | 85fe2d2b | -O2 | ECO_SCRATCH_FACTS_LEVEL=0 | 164.04 | 388.60 | 379.24 | 9.36 | 9.83 | 1.49 | 16.10 | 23467 | 8/3 | ok 78a2e6c2 |
| dev-O2-long-r2 | 2f82eb2c | -O2 | - | 168.28 | 401.05 | 392.23 | 8.82 | 9.83 | 1.39 | 16.08 | 16617 | 8/3 | ok 78a2e6c2 |
| opt-O0-long | 2f82eb2c | -O0 | - | 148.58 | 267.58 | 259.13 | 8.45 | 10.07 | 1.43 | 17.10 | 18011 | 8/3 | ok 78a2e6c2 |
| opt-O0-long-perf | 2f82eb2c | -O0 | - | 149.55 | 270.10 | 260.48 | 9.62 | 9.96 | 1.41 | 17.24 | 18011 | 8/3 | ok 78a2e6c2 |
| opt-O2-long | 2f82eb2c | -O2 | - | 141.41 | 383.80 | 374.77 | 9.03 | 10.11 | 1.45 | 17.37 | 14485 | 8/3 | ok 78a2e6c2 |
| opt-O2-long-perf | 2f82eb2c | -O2 | - | 142.84 | 388.63 | 378.75 | 9.88 | 10.19 | 1.33 | 17.52 | 14485 | 8/3 | ok 78a2e6c2 |
| opt-O2nf-long | 85fe2d2b | -O2 | ECO_SCRATCH_FACTS_LEVEL=0 | 136.36 | 373.87 | 364.73 | 9.14 | 9.96 | 1.28 | 17.92 | 18011 | 8/3 | ok 78a2e6c2 |
| opt-O2nf-long-perf | 85fe2d2b | -O2 | ECO_SCRATCH_FACTS_LEVEL=0 | 136.78 | 377.07 | 366.88 | 10.19 | 10.02 | 1.31 | 17.58 | 18011 | 8/3 | ok 78a2e6c2 |
| opt-O1-long-perf | 2f82eb2c | -O1 | - | 139.88 | 372.99 | 363.51 | 9.48 | 10.05 | 1.27 | 17.66 | 14495 | 8/3 | ok 78a2e6c2 |
| opt-facts-probe | 85fe2d2b | -O0 | ECO_SCRATCH_FACTS_PROBE=1 | 10.02 | 51.51 | 48.22 | 3.29 | 2.30 | 1.33 | - |  | / | ok  |
| opt-facts-main | 85fe2d2b | -O0 | ECO_SCRATCH_FACTS_PROBE=main | 149.79 | 269.44 | 261.29 | 8.15 | 9.95 | 1.31 | 17.34 | 18011 | 8/3 | ok 78a2e6c2 |
| opt-O2nf-long-r2 | 85fe2d2b | -O2 | ECO_SCRATCH_FACTS_LEVEL=0 | 136.05 | 374.83 | 365.62 | 9.21 | 10.15 | 1.24 | 17.60 | 18011 | 8/3 | ok 78a2e6c2 |
| opt-O2-long-r2 | 2f82eb2c | -O2 | - | 141.87 | 385.39 | 376.28 | 9.11 | 10.11 | 1.36 | 17.67 | 14485 | 8/3 | ok 78a2e6c2 |


#### Lazy pauses (plain runs) and mutator samples (perf runs)

| run | pauses | pause s | max ms | pauses by spec | spec rows | spec rows by outcome | mutator samples | unit share | unit time in top 10/100/1000 | perf / plain wall |
|---|---|---|---|---|---|---|---|---|---|---|
| dev-O0-long | 23467 | 18.81 | 154 | held 12270 / 2.03 s; joined 2194 / 4.57 s; none 9003 / 12.22 s | 18990 | cancelled 3, held 18987 |  |  |  |  |
| dev-O0-long-perf | 23467 | 18.83 | 211 | held 12351 / 2.03 s; joined 2157 / 4.30 s; none 8959 / 12.51 s | 18995 | cancelled 3, held 18992 | 142191 | 0.660 | 0.216/0.535/0.902 | 1.001 |
| dev-O2-long | 16617 | 69.50 | 1023 | held 5523 / 1.17 s; joined 1414 / 16.97 s; none 9680 / 51.35 s | 18095 | cancelled 3, held 18092 |  |  |  |  |
| dev-O2-long-perf | 16617 | 69.95 | 1012 | held 5523 / 1.17 s; joined 1347 / 16.36 s; none 9747 / 52.42 s | 18027 | cancelled 3, held 18024 | 83004 | 0.472 | 0.184/0.505/0.902 | 1.001 |
| dev-O2nf-long | 23467 | 58.21 | 983 | held 11580 / 1.95 s; joined 2204 / 19.87 s; none 9683 / 36.39 s | 18287 | cancelled 3, held 18284 |  |  |  |  |
| dev-O2nf-long-perf | 23467 | 59.16 | 1056 | held 11570 / 2.00 s; joined 2265 / 19.17 s; none 9632 / 37.98 s | 18344 | cancelled 3, held 18341 | 85980 | 0.487 | 0.170/0.473/0.882 | 1.016 |
| dev-O1-long-perf | 16626 | 64.30 | 707 | held 5502 / 1.20 s; joined 1427 / 17.33 s; none 9697 / 45.78 s | 18072 | cancelled 3, held 18069 | 85325 | 0.487 | 0.187/0.512/0.901 | - |
| dev-facts-main | 23467 | 18.63 | 145 | held 12302 / 1.98 s; joined 2205 / 4.52 s; none 8960 / 12.12 s | 19043 | cancelled 3, held 19040 |  |  |  |  |
| dev-O2nf-long-r2 | 23467 | 60.58 | 1008 | held 11413 / 1.93 s; joined 2124 / 17.93 s; none 9930 / 40.72 s | 18052 | cancelled 3, held 18049 |  |  |  |  |
| dev-O2-long-r2 | 16617 | 67.44 | 1008 | held 5542 / 1.12 s; joined 1361 / 16.62 s; none 9714 / 49.70 s | 18147 | cancelled 3, held 18144 |  |  |  |  |
| opt-O0-long | 18011 | 15.64 | 220 | held 10818 / 1.91 s; joined 2194 / 4.93 s; none 4999 / 8.80 s | 17242 | cancelled 2, held 17240 |  |  |  |  |
| opt-O0-long-perf | 18011 | 15.79 | 196 | held 10841 / 2.02 s; joined 2147 / 4.80 s; none 5023 / 8.98 s | 17210 | cancelled 3, held 17207 | 115083 | 0.724 | 0.218/0.580/0.919 | 1.007 |
| opt-O2-long | 14485 | 61.00 | 981 | held 7072 / 1.40 s; joined 1536 / 18.99 s; none 5877 / 40.61 s | 16326 | cancelled 3, held 16323 |  |  |  |  |
| opt-O2-long-perf | 14485 | 61.09 | 1025 | held 7116 / 1.48 s; joined 1469 / 18.07 s; none 5900 / 41.54 s | 16300 | cancelled 3, held 16297 | 62599 | 0.536 | 0.186/0.546/0.917 | 1.010 |
| opt-O2nf-long | 18011 | 54.91 | 1005 | held 10263 / 1.85 s; joined 2061 / 20.09 s; none 5687 / 32.97 s | 16561 | cancelled 3, held 16558 |  |  |  |  |
| opt-O2nf-long-perf | 18011 | 55.36 | 1010 | held 10204 / 1.86 s; joined 2090 / 20.04 s; none 5717 / 33.46 s | 16532 | cancelled 3, held 16529 | 62144 | 0.543 | 0.174/0.531/0.900 | 1.003 |
| opt-O1-long-perf | 14495 | 56.49 | 913 | held 7146 / 1.48 s; joined 1557 / 17.94 s; none 5792 / 37.06 s | 16410 | cancelled 3, held 16407 | 64043 | 0.553 | 0.180/0.546/0.914 | - |
| opt-facts-main | 18011 | 15.93 | 258 | held 10832 / 1.93 s; joined 2164 / 4.99 s; none 5015 / 9.01 s | 17216 | cancelled 3, held 17213 |  |  |  |  |
| opt-O2nf-long-r2 | 18011 | 54.88 | 986 | held 10207 / 1.81 s; joined 2089 / 20.08 s; none 5715 / 32.98 s | 16554 | cancelled 3, held 16551 |  |  |  |  |
| opt-O2-long-r2 | 14485 | 60.82 | 1015 | held 7061 / 1.44 s; joined 1533 / 18.17 s; none 5891 / 41.21 s | 16324 | cancelled 3, held 16321 |  |  |  |  |

Checks: dev ok; opt ok. P_long outputs: 20 runs, 1 distinct sha256 (78a2e6c2c2b738fe); equal to eco-compiler-boot.mlir (78a2e6c2c2b738fe): yes.

#### The second (tier, -O2) split facts set: scratch binary's probes

| mode | probe | base set ms | base set RSS MiB | tier set ms | tier set RSS growth MiB | process HWM GiB | longest single function ms | run wall against m-O0-long |
|---|---|---|---|---|---|---|---|---|
| dev | before main, parallel (base set alive) | 196.8 | 0.0 | 219.3 | 0.0 | 1.97 | - | - |
| dev | after main, serial, niced (row 13) | 197.6 | 0.0 | 1292.8 | 158.4 | 2.35 | 3.46 | 178.40 s against 178.33 s (+0.07 s) |
| opt | before main, parallel (base set alive) | 219.8 | 0.0 | 246.1 | 0.0 | 2.30 | - | - |
| opt | after main, serial, niced (row 13) | 215.1 | 0.0 | 1520.1 | 127.6 | 2.65 | 3.29 | 149.79 s against 148.58 s (+1.21 s) |

RSS growth brackets the facts' own size: the before-main probe's growth is a lower bound (the build can reuse memory the loader freed, which is already resident), and the after-main row's is an upper bound (it is the whole process's growth while the compiler runs beside the build). The larger of the two is the figure used for kTierFactsBytes, Mpred and D13.

#### 4.4 Hot time by unit ops, -O2 lowering time by ops, kTierMaxUnitOps

Option (a), dev: tier-0 from dev-O0-long-perf, -O2 lowerings from dev-O2-long-perf (27773 lowering rows: 9747 demand, 18024 speculative, 2 start); unit time 94.12 s; hot units (>= 10 ms) 1013

| plan ops | units | called at -O0 | hot | hot s | share of unit time | L2 rows | L2 p50 s | L2 p95 s | L2 max s | demand rows | demand p50 s | demand p95 s | demand max s | sum L2 of hot s | hot without an L2 |
|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|
| (0, 64] | 63220 | 16426 | 257 | 13.31 | 0.141 | 19238 | 0.0021 | 0.0052 | 0.017 | 7908 | 0.0022 | 0.0045 | 0.012 | 0.82 | 0 |
| (64, 128] | 6563 | 2944 | 219 | 16.79 | 0.178 | 3594 | 0.0064 | 0.0110 | 0.034 | 858 | 0.0070 | 0.0108 | 0.034 | 1.48 | 0 |
| (128, 256] | 3652 | 1929 | 165 | 18.16 | 0.193 | 2224 | 0.0110 | 0.0184 | 0.038 | 564 | 0.0109 | 0.0174 | 0.027 | 1.89 | 0 |
| (256, 512] | 1961 | 1038 | 136 | 16.20 | 0.172 | 1255 | 0.0203 | 0.0346 | 0.055 | 180 | 0.0203 | 0.0379 | 0.051 | 2.73 | 0 |
| (512, 1024] | 1694 | 930 | 173 | 16.41 | 0.174 | 1206 | 0.0376 | 0.0642 | 0.124 | 174 | 0.0368 | 0.0597 | 0.124 | 7.37 | 0 |
| (1024, 2048] | 237 | 131 | 38 | 1.75 | 0.019 | 157 | 0.0595 | 0.1379 | 0.220 | 41 | 0.0595 | 0.0980 | 0.166 | 2.36 | 0 |
| (2048, 4096] | 102 | 50 | 19 | 1.25 | 0.013 | 63 | 0.1483 | 0.4445 | 0.527 | 14 | 0.1244 | 0.2983 | 0.298 | 2.64 | 0 |
| (4096, 8192] | 46 | 15 | 5 | 1.09 | 0.012 | 28 | 0.3368 | 1.0612 | 1.064 | 6 | 0.2365 | 1.0101 | 1.010 | 1.40 | 0 |
| (8192, 16384] | 11 | 2 | 1 | 0.01 | 0.000 | 5 | 0.2197 | 0.4931 | 0.493 | 0 | - | - | - | 0.49 | 0 |
| > 16384 | 4 | 2 | 0 | 0.00 | 0.000 | 3 | 0.6247 | 14.6916 | 14.692 | 2 | 0.5002 | 0.6247 | 0.625 | 0.00 | 0 |

Relation over the 9747 demand rows: L2 = 2.616 ms + 36.265 us x ops (r2 0.693); for information, the cap does not use the fit.

| candidate cap (ops) | hot units above | hot s above | share of unit time |
|---|---|---|---|
| 1024 | 63 | 4.11 | 0.0437 |
| 2048 | 25 | 2.36 | 0.0251 |
| 4096 | 6 | 1.11 | 0.0117 |
| 8192 | 1 | 0.01 | 0.0001 |
| 16384 | 0 | 0.00 | 0.0000 |

Option (a), opt: tier-0 from opt-O0-long-perf, -O2 lowerings from opt-O2-long-perf (22199 lowering rows: 5900 demand, 16297 speculative, 2 start); unit time 83.61 s; hot units (>= 10 ms) 862

| plan ops | units | called at -O0 | hot | hot s | share of unit time | L2 rows | L2 p50 s | L2 p95 s | L2 max s | demand rows | demand p50 s | demand p95 s | demand max s | sum L2 of hot s | hot without an L2 |
|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|
| (0, 64] | 59358 | 10301 | 171 | 7.00 | 0.084 | 12708 | 0.0023 | 0.0053 | 0.016 | 3932 | 0.0020 | 0.0043 | 0.014 | 0.63 | 0 |
| (64, 128] | 6063 | 2719 | 160 | 12.19 | 0.146 | 3324 | 0.0056 | 0.0106 | 0.022 | 719 | 0.0062 | 0.0107 | 0.018 | 1.02 | 0 |
| (128, 256] | 3762 | 1835 | 138 | 20.27 | 0.242 | 2150 | 0.0084 | 0.0188 | 0.032 | 490 | 0.0077 | 0.0163 | 0.032 | 1.37 | 0 |
| (256, 512] | 2350 | 1438 | 115 | 14.42 | 0.172 | 1707 | 0.0141 | 0.0315 | 0.051 | 441 | 0.0115 | 0.0277 | 0.045 | 2.18 | 0 |
| (512, 1024] | 2840 | 1504 | 212 | 17.58 | 0.210 | 2030 | 0.0297 | 0.0548 | 0.096 | 258 | 0.0294 | 0.0478 | 0.090 | 7.44 | 0 |
| (1024, 2048] | 262 | 141 | 40 | 1.55 | 0.018 | 176 | 0.0527 | 0.1363 | 0.215 | 37 | 0.0458 | 0.0911 | 0.096 | 1.96 | 0 |
| (2048, 4096] | 111 | 50 | 21 | 1.71 | 0.020 | 64 | 0.1363 | 0.4226 | 0.543 | 16 | 0.1363 | 0.3604 | 0.360 | 2.65 | 0 |
| (4096, 8192] | 56 | 18 | 4 | 0.98 | 0.012 | 31 | 0.2873 | 1.0734 | 1.083 | 4 | 0.2343 | 1.0230 | 1.023 | 1.11 | 0 |
| (8192, 16384] | 12 | 3 | 1 | 0.02 | 0.000 | 6 | 0.2019 | 0.4168 | 0.417 | 2 | 0.2032 | 0.4168 | 0.417 | 0.42 | 0 |
| > 16384 | 4 | 2 | 0 | 0.00 | 0.000 | 3 | 0.6392 | 14.2493 | 14.249 | 1 | 0.6392 | 0.6392 | 0.639 | 0.00 | 0 |

Relation over the 5900 demand rows: L2 = 2.256 ms + 36.570 us x ops (r2 0.662); for information, the cap does not use the fit.

| candidate cap (ops) | hot units above | hot s above | share of unit time |
|---|---|---|---|
| 1024 | 66 | 4.24 | 0.0508 |
| 2048 | 26 | 2.70 | 0.0323 |
| 4096 | 5 | 0.99 | 0.0119 |
| 8192 | 1 | 0.02 | 0.0002 |
| 16384 | 0 | 0.00 | 0.0000 |

Option (b), dev: tier-0 from dev-O0-long-perf, -O2 lowerings from dev-O2nf-long-perf (27975 lowering rows: 9632 demand, 18341 speculative, 2 start); unit time 94.12 s; hot units (>= 10 ms) 1013

| plan ops | units | called at -O0 | hot | hot s | share of unit time | L2 rows | L2 p50 s | L2 p95 s | L2 max s | demand rows | demand p50 s | demand p95 s | demand max s | sum L2 of hot s | hot without an L2 |
|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|
| (0, 64] | 63220 | 16426 | 257 | 13.31 | 0.141 | 19373 | 0.0019 | 0.0043 | 0.013 | 8533 | 0.0019 | 0.0031 | 0.013 | 0.74 | 0 |
| (64, 128] | 6563 | 2944 | 219 | 16.79 | 0.178 | 3618 | 0.0059 | 0.0099 | 0.021 | 518 | 0.0060 | 0.0108 | 0.014 | 1.42 | 0 |
| (128, 256] | 3652 | 1929 | 165 | 18.16 | 0.193 | 2241 | 0.0103 | 0.0165 | 0.025 | 308 | 0.0098 | 0.0176 | 0.025 | 1.70 | 0 |
| (256, 512] | 1961 | 1038 | 136 | 16.20 | 0.172 | 1268 | 0.0175 | 0.0321 | 0.075 | 125 | 0.0174 | 0.0309 | 0.047 | 2.42 | 0 |
| (512, 1024] | 1694 | 930 | 173 | 16.41 | 0.174 | 1218 | 0.0373 | 0.0607 | 0.098 | 103 | 0.0363 | 0.0625 | 0.088 | 6.80 | 0 |
| (1024, 2048] | 237 | 131 | 38 | 1.75 | 0.019 | 159 | 0.0561 | 0.1320 | 0.210 | 28 | 0.0456 | 0.0978 | 0.163 | 2.08 | 0 |
| (2048, 4096] | 102 | 50 | 19 | 1.25 | 0.013 | 62 | 0.1278 | 0.3902 | 0.532 | 11 | 0.1110 | 0.1933 | 0.193 | 2.40 | 0 |
| (4096, 8192] | 46 | 15 | 5 | 1.09 | 0.012 | 28 | 0.3230 | 1.0501 | 1.054 | 4 | 0.2355 | 1.0538 | 1.054 | 1.30 | 0 |
| (8192, 16384] | 11 | 2 | 1 | 0.01 | 0.000 | 5 | 0.2014 | 0.4817 | 0.482 | 0 | - | - | - | 0.48 | 0 |
| > 16384 | 4 | 2 | 0 | 0.00 | 0.000 | 3 | 0.5816 | 14.0439 | 14.044 | 2 | 0.4786 | 0.5816 | 0.582 | 0.00 | 0 |

Relation over the 9632 demand rows: L2 = 1.978 ms + 33.319 us x ops (r2 0.643); for information, the cap does not use the fit.

| candidate cap (ops) | hot units above | hot s above | share of unit time |
|---|---|---|---|
| 1024 | 63 | 4.11 | 0.0437 |
| 2048 | 25 | 2.36 | 0.0251 |
| 4096 | 6 | 1.11 | 0.0117 |
| 8192 | 1 | 0.01 | 0.0001 |
| 16384 | 0 | 0.00 | 0.0000 |

Option (b), opt: tier-0 from opt-O0-long-perf, -O2 lowerings from opt-O2nf-long-perf (22248 lowering rows: 5717 demand, 16529 speculative, 2 start); unit time 83.61 s; hot units (>= 10 ms) 862

| plan ops | units | called at -O0 | hot | hot s | share of unit time | L2 rows | L2 p50 s | L2 p95 s | L2 max s | demand rows | demand p50 s | demand p95 s | demand max s | sum L2 of hot s | hot without an L2 |
|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|
| (0, 64] | 59358 | 10301 | 171 | 7.00 | 0.084 | 12727 | 0.0021 | 0.0048 | 0.010 | 4388 | 0.0019 | 0.0037 | 0.009 | 0.62 | 0 |
| (64, 128] | 6063 | 2719 | 160 | 12.19 | 0.146 | 3315 | 0.0053 | 0.0098 | 0.020 | 535 | 0.0056 | 0.0108 | 0.017 | 0.98 | 0 |
| (128, 256] | 3762 | 1835 | 138 | 20.27 | 0.242 | 2174 | 0.0081 | 0.0182 | 0.031 | 300 | 0.0080 | 0.0157 | 0.022 | 1.31 | 0 |
| (256, 512] | 2350 | 1438 | 115 | 14.42 | 0.172 | 1723 | 0.0132 | 0.0296 | 0.046 | 194 | 0.0130 | 0.0293 | 0.036 | 2.03 | 0 |
| (512, 1024] | 2840 | 1504 | 212 | 17.58 | 0.210 | 2028 | 0.0291 | 0.0520 | 0.091 | 247 | 0.0282 | 0.0443 | 0.070 | 6.88 | 0 |
| (1024, 2048] | 262 | 141 | 40 | 1.55 | 0.018 | 177 | 0.0482 | 0.1314 | 0.208 | 33 | 0.0432 | 0.1162 | 0.145 | 1.75 | 0 |
| (2048, 4096] | 111 | 50 | 21 | 1.71 | 0.020 | 64 | 0.1144 | 0.3829 | 0.566 | 15 | 0.1214 | 0.3614 | 0.361 | 2.39 | 0 |
| (4096, 8192] | 56 | 18 | 4 | 0.98 | 0.012 | 31 | 0.2721 | 1.0078 | 1.114 | 3 | 0.4678 | 1.0078 | 1.008 | 1.05 | 0 |
| (8192, 16384] | 12 | 3 | 1 | 0.02 | 0.000 | 6 | 0.1961 | 0.4061 | 0.406 | 1 | 0.1675 | 0.1675 | 0.168 | 0.41 | 0 |
| > 16384 | 4 | 2 | 0 | 0.00 | 0.000 | 3 | 0.6366 | 13.2753 | 13.275 | 1 | 0.6366 | 0.6366 | 0.637 | 0.00 | 0 |

Relation over the 5717 demand rows: L2 = 2.009 ms + 35.436 us x ops (r2 0.629); for information, the cap does not use the fit.

| candidate cap (ops) | hot units above | hot s above | share of unit time |
|---|---|---|---|
| 1024 | 66 | 4.24 | 0.0508 |
| 2048 | 26 | 2.70 | 0.0323 |
| 4096 | 5 | 0.99 | 0.0119 |
| 8192 | 1 | 0.02 | 0.0002 |
| 16384 | 0 | 0.00 | 0.0000 |

**Proposed kTierMaxUnitOps = 2048** (D7's maximum rule, Lmax 0.25 s, over the 150022 -O2 lowering rows of the 6 option-(a) logs of both modes: plain, perf and repeat). Smallest bucket holding a lowering above 0.25 s: (2048, 4096].
| run | unit | head | plan ops | kind | L2 s |
|---|---|---|---|---|---|
| dev-O2-long | 3580 | Builder_Generate_renderPreLiftReport_$_26212 | 2541 | spec | 0.321 |
| dev-O2-long-perf | 3580 | Builder_Generate_renderPreLiftReport_$_26212 | 2541 | spec | 0.308 |
| dev-O2-long-r2 | 3580 | Builder_Generate_renderPreLiftReport_$_26212 | 2541 | spec | 0.302 |
| opt-O2-long | 5596 | Builder_Generate_renderPreLiftReport_$_37110 | 2541 | spec | 0.377 |
| opt-O2-long-perf | 5596 | Builder_Generate_renderPreLiftReport_$_37110 | 2541 | spec | 0.314 |
| opt-O2-long-r2 | 5596 | Builder_Generate_renderPreLiftReport_$_37110 | 2541 | spec | 0.318 |
| dev-O2-long | 14354 | Compiler_Monomorphize_Solver_Store_foldZonkStats_$_28589 | 2553 | demand | 0.293 |
| dev-O2-long-perf | 14354 | Compiler_Monomorphize_Solver_Store_foldZonkStats_$_28589 | 2553 | demand | 0.298 |
| dev-O2-long-r2 | 14354 | Compiler_Monomorphize_Solver_Store_foldZonkStats_$_28589 | 2553 | spec | 0.304 |
| opt-O2-long | 11172 | Compiler_Monomorphize_Solver_Store_foldZonkStats_$_39505 | 2553 | spec | 0.293 |
| opt-O2-long-perf | 11172 | Compiler_Monomorphize_Solver_Store_foldZonkStats_$_39505 | 2553 | spec | 0.296 |
| opt-O2-long-r2 | 11172 | Compiler_Monomorphize_Solver_Store_foldZonkStats_$_39505 | 2553 | spec | 0.288 |
| dev-O2-long | 15108 | Compiler_Monomorphize_Solver_Translate_censusOneArg_$_30101 | 2780 | spec | 0.328 |
| dev-O2-long-perf | 15108 | Compiler_Monomorphize_Solver_Translate_censusOneArg_$_30101 | 2780 | spec | 0.339 |
| opt-O2-long | 11595 | Compiler_Monomorphize_Solver_Translate_censusOneArg_$_41144 | 2785 | spec | 0.336 |
| opt-O2-long-perf | 11595 | Compiler_Monomorphize_Solver_Translate_censusOneArg_$_41144 | 2785 | spec | 0.333 |
| opt-O2-long-r2 | 11595 | Compiler_Monomorphize_Solver_Translate_censusOneArg_$_41144 | 2785 | spec | 0.331 |
| dev-O2-long | 3576 | Builder_Generate_renderPreAliasForwardReport_$_26209 | 2870 | spec | 0.350 |
| dev-O2-long-perf | 3576 | Builder_Generate_renderPreAliasForwardReport_$_26209 | 2870 | spec | 0.352 |
| dev-O2-long-r2 | 3576 | Builder_Generate_renderPreAliasForwardReport_$_26209 | 2870 | spec | 0.330 |
| opt-O2-long | 5581 | Builder_Generate_renderPreAliasForwardReport_$_37097 | 2870 | spec | 0.343 |
| opt-O2-long-perf | 5581 | Builder_Generate_renderPreAliasForwardReport_$_37097 | 2870 | spec | 0.345 |
| opt-O2-long-r2 | 5581 | Builder_Generate_renderPreAliasForwardReport_$_37097 | 2870 | spec | 0.347 |
| opt-O2-long | 5136 | Compiler_GenerateMlir_ConstThunks_report_$_36900 | 3127 | spec | 0.432 |
| opt-O2-long-perf | 5136 | Compiler_GenerateMlir_ConstThunks_report_$_36900 | 3127 | spec | 0.432 |
| opt-O2-long-r2 | 5136 | Compiler_GenerateMlir_ConstThunks_report_$_36900 | 3127 | spec | 0.437 |
| dev-O2-long | 3319 | Compiler_GenerateMlir_ConstThunks_report_$_37086 | 3239 | spec | 0.469 |
| dev-O2-long-perf | 3319 | Compiler_GenerateMlir_ConstThunks_report_$_37086 | 3239 | spec | 0.444 |
| dev-O2-long-r2 | 3319 | Compiler_GenerateMlir_ConstThunks_report_$_37086 | 3239 | spec | 0.439 |
| opt-O2-long | 1700 | Compiler_MonoOpt_AbiCloning_bumpAbsentL_$_47289 | 3265 | spec | 0.285 |
| opt-O2-long-perf | 1700 | Compiler_MonoOpt_AbiCloning_bumpAbsentL_$_47289 | 3265 | demand | 0.289 |
| opt-O2-long-r2 | 1700 | Compiler_MonoOpt_AbiCloning_bumpAbsentL_$_47289 | 3265 | demand | 0.285 |
| dev-O2-long | 12799 | Compiler_MonoOpt_AbiCloning_bumpAbsentL_$_34964 | 3404 | spec | 0.339 |
| dev-O2-long-perf | 12799 | Compiler_MonoOpt_AbiCloning_bumpAbsentL_$_34964 | 3404 | spec | 0.331 |
| dev-O2-long-r2 | 12799 | Compiler_MonoOpt_AbiCloning_bumpAbsentL_$_34964 | 3404 | spec | 0.332 |
| dev-O2-long | 7627 | Compiler_GenerateMlir_KernelAbi_kernelInstanceSymbol_$_39054 | 3426 | spec | 0.340 |
| dev-O2-long-perf | 7627 | Compiler_GenerateMlir_KernelAbi_kernelInstanceSymbol_$_39054 | 3426 | spec | 0.344 |
| dev-O2-long-r2 | 7627 | Compiler_GenerateMlir_KernelAbi_kernelInstanceSymbol_$_39054 | 3426 | spec | 0.343 |
| opt-O2-long | 8708 | Compiler_GenerateMlir_KernelAbi_kernelInstanceSymbol_$_34334 | 3426 | spec | 0.343 |
| opt-O2-long-perf | 8708 | Compiler_GenerateMlir_KernelAbi_kernelInstanceSymbol_$_34334 | 3426 | spec | 0.345 |

Lowerings above 0.25 s at or below the cap (the exit wait D7 accepts): 0.
  dev: hot units above the cap 25, their tier-0 time 2.36 s (0.0251 of unit time); largest single L2 among hot units at or below the cap 0.143 s.
  opt: hot units above the cap 26, their tier-0 time 2.70 s (0.0323 of unit time); largest single L2 among hot units at or below the cap 0.147 s.

#### 4.5 The init unit, the main unit and pinned units (tier-0 time after main)

| mode | unit | id | plan ops | tier-0 s | share of unit time | L2 s (start row) | in Model A |
|---|---|---|---|---|---|---|---|
| dev | __eco_init_globals | 0 | 5 | 0.000 | 0.0000 | 0.002 | eligible |
| dev | eco_main | 1 | 96 | 0.000 | 0.0000 | 0.006 | eligible |
| dev | 0 pinned units |  |  | 0.000 | 0.0000 |  | excluded; hottest:  |
| opt | __eco_init_globals | 0 | 5 | 0.000 | 0.0000 | 0.003 | eligible |
| opt | eco_main | 1 | 96 | 0.000 | 0.0000 | 0.006 | eligible |
| opt | 0 pinned units |  |  | 0.000 | 0.0000 |  | excluded; hottest:  |


#### 4.2 Model A with the series parameters, per D13 option

Series parameters: theta 10 ms, k 2, pinned units excluded, units above 2048 plan ops excluded, no Lmax, the init and main units eligible; under (a) no tier job starts before the tier facts are built (row 13's time), under (b) the facts cost is 0.

| option, mode | samples | pause s | residual s | units with -O2 costs | facts s | t_pred s | switched | bg CPU s | late share | predicted exit s (perf timeline) | Tpred_plain s | Mpred GiB | inlining bias: called at -O0, not at the tier level |
|---|---|---|---|---|---|---|---|---|---|---|---|---|---|
| (a) dev | 142191 | 18.83 | 1.32 | 16619 | 1.293 | 124.78 | 864 | 17.81 | 0.697 | 140.52 | 140.38 | 10.19 | 6850 units, 9.31 s (0.099), 124 hot |
| (a) opt | 115083 | 15.79 | 1.09 | 14487 | 1.520 | 94.70 | 781 | 16.08 | 0.743 | 111.93 | 111.21 | 10.24 | 3526 units, 3.13 s (0.037), 55 hot |
| (b) dev | 142191 | 18.83 | 1.32 | 23469 | 0.000 | 120.76 | 988 | 15.45 | 0.767 | 136.50 | 136.36 | 10.02 | 0 units, 0.00 s (0.000), 0 hot |
| (b) opt | 115083 | 15.79 | 1.09 | 18013 | 0.000 | 92.72 | 836 | 13.79 | 0.766 | 109.96 | 109.25 | 10.08 | 0 units, 0.00 s (0.000), 0 hot |

Inlining bias: units called at -O0 but never in the tier-level run have their work inlined into callers there; perf charges it to the callers, and the units themselves have no L2, so Model A keeps their time at -O0 speed. The same work is counted twice, against (a) more than (b) (fewer import copies under (b)). This is why D13 is not decided on Model A.

Model A leaves out, each in favour of GO: thread competition between tier jobs, the mutator, thread 0, speculation and the GC markers; the publication cost on the mutator; the sampler's cost and detection lag; and on-stack replacement (frames already running in a unit, and calls inside it, stay in tier 0 until they return, while the model speeds up every later sample). The tier facts build is the one cost it carries. A GO here is necessary, not sufficient; step 01's measured rows are the stronger evidence, and no verdict stops the series (U3).

R-14A-dev hot re-lowering in dev mode: (a1) geomean 2.09 >= 1.5 (26 workloads); (a2) +41.11 s >= 2.0 s; (a3) 139.7 s <= 0.85 x 178.5 s (151.7 s), saving 38.9 s >= 5.0 s; (a4) 10.0 GiB <= 12 GiB
  => GO   [14's parameters, replication]
R-14A-opt hot re-lowering from -O0 in --optimize: (o1) 29.21 s <= 0.7 x 65.12 s (45.58 s), gain 35.91 s >= 1.0 s; (o2) 110.8 s <= 142.8 s; (o3) 10.1 GiB <= 12 GiB
  => GO   [14's parameters, replication]
R-14A-dev [D13 a] hot re-lowering in dev mode: (a1) geomean 2.09 >= 1.5 (26 workloads); (a2) +41.11 s >= 2.0 s; (a3) 140.5 s <= 0.85 x 178.5 s (151.7 s), saving 38.0 s >= 5.0 s; (a4) 10.2 GiB <= 12 GiB; (a4') 10.19 GiB <= RSS_0 + 1 GiB (10.97 GiB)
  => GO
R-14A-opt [D13 a] hot re-lowering from -O0 in --optimize: (o1) 29.21 s <= 0.7 x 65.12 s (45.58 s), gain 35.91 s >= 1.0 s; (o2) 111.9 s <= 142.8 s (stock -O2, perf run); bar 1's floor: Tpred_plain 111.2 s is 21.4 % below P2 141.4 s (>= 5 % needed); (o3) 10.2 GiB <= 12 GiB; (o3') 10.24 GiB <= RSS_0 + 1 GiB (11.07 GiB)
  => GO
R-14A-dev [D13 b] hot re-lowering in dev mode: (a1) geomean 2.09 >= 1.5 (26 workloads); (a2) +41.11 s >= 2.0 s; (a3) 136.5 s <= 0.85 x 178.5 s (151.7 s), saving 42.0 s >= 5.0 s; (a4) 10.0 GiB <= 12 GiB; (a4') 10.02 GiB <= RSS_0 + 1 GiB (10.97 GiB)
  => GO
R-14A-opt [D13 b] hot re-lowering from -O0 in --optimize: (o1) 29.21 s <= 0.7 x 65.12 s (45.58 s), gain 35.91 s >= 1.0 s; (o2) 110.0 s <= 142.8 s (stock -O2, perf run); bar 1's floor: Tpred_plain 109.2 s is 22.7 % below P2 141.4 s (>= 5 % needed); (o3) 10.1 GiB <= 12 GiB; (o3') 10.08 GiB <= RSS_0 + 1 GiB (11.07 GiB)
  => GO

A GO is necessary, not sufficient (see what Model A leaves out); no verdict stops the series (U3).

#### 4.3 Model A variants (information)

Compile threads T = 8, speculative threads S = 3, so T-1-S = 4.

| option, mode | variant | predicted exit s (perf timeline) | Tpred_plain s | switched | bg CPU s | late share |
|---|---|---|---|---|---|---|
| (a) dev | k = 1 | 140.59 | 140.45 | 864 | 17.81 | 0.696 |
| (a) dev | k = 2 | 140.52 | 140.38 | 864 | 17.81 | 0.697 |
| (a) dev | k = 4 | 140.52 | 140.38 | 864 | 17.81 | 0.698 |
| (a) dev | held back to the -O0 log's last spec lowering (162.6 s after main) | 178.51 | 178.33 | 0 | 1.29 | 0.000 |
| (a) dev | held back to the tier-level log's last spec lowering (154.7 s after main) | 177.50 | 177.33 | 683 | 12.86 | 0.014 |
| (a) dev | theta = 1 ms | 134.31 | 134.18 | 3810 | 54.15 | 0.817 |
| (a) dev | theta = 3 ms | 136.29 | 136.15 | 1883 | 33.29 | 0.780 |
| (a) dev | theta = 10 ms | 140.52 | 140.38 | 864 | 17.81 | 0.697 |
| (a) dev | theta = 30 ms | 145.97 | 145.83 | 385 | 8.84 | 0.584 |
| (a) dev | theta = 100 ms | 154.60 | 154.44 | 155 | 4.43 | 0.407 |
| (a) opt | k = 1 | 112.01 | 111.28 | 781 | 16.08 | 0.742 |
| (a) opt | k = 2 | 111.93 | 111.21 | 781 | 16.08 | 0.743 |
| (a) opt | k = 4 | 111.93 | 111.20 | 781 | 16.08 | 0.743 |
| (a) opt | held back to the -O0 log's last spec lowering (132.1 s after main) | 149.55 | 148.58 | 0 | 1.52 | 0.000 |
| (a) opt | held back to the tier-level log's last spec lowering (125.1 s after main) | 148.63 | 147.67 | 621 | 11.95 | 0.014 |
| (a) opt | theta = 1 ms | 106.35 | 105.66 | 3590 | 53.91 | 0.861 |
| (a) opt | theta = 3 ms | 107.93 | 107.23 | 1730 | 31.07 | 0.828 |
| (a) opt | theta = 10 ms | 111.93 | 111.21 | 781 | 16.08 | 0.743 |
| (a) opt | theta = 30 ms | 117.18 | 116.42 | 359 | 8.51 | 0.626 |
| (a) opt | theta = 100 ms | 125.39 | 124.58 | 138 | 4.19 | 0.450 |
| (b) dev | k = 1 | 136.56 | 136.42 | 988 | 15.45 | 0.766 |
| (b) dev | k = 2 | 136.50 | 136.36 | 988 | 15.45 | 0.767 |
| (b) dev | k = 4 | 136.50 | 136.36 | 988 | 15.45 | 0.767 |
| (b) dev | held back to the -O0 log's last spec lowering (162.6 s after main) | 178.51 | 178.33 | 0 | 0.00 | 0.000 |
| (b) dev | held back to the tier-level log's last spec lowering (146.8 s after main) | 174.89 | 174.72 | 988 | 15.45 | 0.055 |
| (b) dev | theta = 1 ms | 129.50 | 129.37 | 4711 | 50.65 | 0.907 |
| (b) dev | theta = 3 ms | 131.82 | 131.68 | 2176 | 29.88 | 0.862 |
| (b) dev | theta = 10 ms | 136.50 | 136.36 | 988 | 15.45 | 0.767 |
| (b) dev | theta = 30 ms | 142.59 | 142.45 | 440 | 7.03 | 0.636 |
| (b) dev | theta = 100 ms | 152.33 | 152.17 | 172 | 2.97 | 0.440 |
| (b) opt | k = 1 | 110.03 | 109.32 | 836 | 13.79 | 0.765 |
| (b) opt | k = 2 | 109.96 | 109.25 | 836 | 13.79 | 0.766 |
| (b) opt | k = 4 | 109.96 | 109.25 | 836 | 13.79 | 0.766 |
| (b) opt | held back to the -O0 log's last spec lowering (132.1 s after main) | 149.55 | 148.58 | 0 | 0.00 | 0.000 |
| (b) opt | held back to the tier-level log's last spec lowering (119.0 s after main) | 146.77 | 145.82 | 836 | 13.79 | 0.048 |
| (b) opt | theta = 1 ms | 103.80 | 103.13 | 3993 | 50.59 | 0.894 |
| (b) opt | theta = 3 ms | 105.61 | 104.92 | 1861 | 28.13 | 0.857 |
| (b) opt | theta = 10 ms | 109.96 | 109.25 | 836 | 13.79 | 0.766 |
| (b) opt | theta = 30 ms | 115.72 | 114.97 | 377 | 6.61 | 0.642 |
| (b) opt | theta = 100 ms | 124.62 | 123.81 | 142 | 2.59 | 0.457 |

14's sweep grid (theta x k x Lmax, no ops cap) is in tier00-models.csv as `sweep14`.

#### 4.6 Slab bytes of the switched units' tier-level objects

| option, mode | switched units | with an object row | packed MiB | fresh-page upper bound MiB | tier-0 slab in use at exit MiB (-O0 run, all objects) | the tier-level run's slab in use MiB | default slab MiB |
|---|---|---|---|---|---|---|---|
| (a) dev | 864 | 864 | 3.28 | 6.65 | 59.25 | 33.95 | 1536 |
| (a) opt | 781 | 781 | 2.97 | 6.02 | 62.36 | 34.75 | 1536 |
| (b) dev | 988 | 988 | 3.20 | 7.06 | 59.25 | 33.87 | 1536 |
| (b) opt | 836 | 836 | 2.92 | 6.18 | 62.36 | 34.68 | 1536 |


#### 4.7 -O1 as the tier level (D5, information)

dev: over the top 1000 units by tier-0 time with demand rows at both levels: speed T1/T2 = 1.069 (D5 needs <= 1.05), cost L1/L2 = 0.916 (D5 needs < 0.5): D5's test does not hold; whole-run wall -O1 perf 167.82 s against -O2 perf 170.81 s; Model A with -O1 costs and speeds (k = 2, series parameters): predicted exit 142.21 s, switched 867 (with -O2: 140.52 s)

opt: over the top 960 units by tier-0 time with demand rows at both levels: speed T1/T2 = 1.060 (D5 needs <= 1.05), cost L1/L2 = 0.928 (D5 needs < 0.5): D5's test does not hold; whole-run wall -O1 perf 139.88 s against -O2 perf 142.84 s; Model A with -O1 costs and speeds (k = 2, series parameters): predicted exit 113.14 s, switched 784 (with -O2: 111.93 s)


#### 4.8 Bar-4 baselines: lazy -O2 (a) against lazy -O2 on base facts (b)

jit-core (26 workloads, each arm twice, order o2, o2nf, o2nf, o2): geomean O2nf / O2 of the per-workload means = **1.0312**; the four cross ratios 1.0306, 1.0352, 1.0273, 1.0318; spread: O2 second / first 1.0032, O2nf second / first 1.0044, so the pairs' spread is 0.44 %.

| workload | O2 #1 ms | O2nf #1 ms | O2nf #2 ms | O2 #2 ms | O2nf / O2 (means) |
|---|---|---|---|---|---|
| array-map-captured | 31 | 40 | 40 | 31 | 1.290 |
| base64 | 121 | 124 | 127 | 122 | 1.033 |
| binary-trees | 114 | 115 | 117 | 114 | 1.018 |
| bytes-dynamic | 107 | 110 | 106 | 110 | 0.995 |
| cb-list-filter-pap | 72 | 73 | 70 | 71 | 1.000 |
| ctor-tokens | 29 | 28 | 28 | 28 | 0.982 |
| dc-list-mapn | 60 | 67 | 66 | 59 | 1.118 |
| dict | 151 | 151 | 153 | 150 | 1.010 |
| fib | 146 | 131 | 130 | 149 | 0.885 |
| hashed-spine | 53 | 54 | 56 | 53 | 1.038 |
| hot-lambda | 118 | 154 | 156 | 119 | 1.308 |
| json | 68 | 69 | 70 | 67 | 1.030 |
| kernel-callbacks | 99 | 98 | 97 | 92 | 1.021 |
| list-fold | 41 | 41 | 41 | 41 | 1.000 |
| list-map | 53 | 57 | 60 | 55 | 1.083 |
| list-prepend-append | 66 | 68 | 67 | 69 | 1.000 |
| mandelbrot | 200 | 200 | 200 | 200 | 1.000 |
| matmul | 109 | 129 | 127 | 112 | 1.158 |
| merkletrees | 192 | 191 | 192 | 192 | 0.997 |
| nbody | 122 | 126 | 129 | 122 | 1.045 |
| seqdict-int | 85 | 86 | 85 | 86 | 1.000 |
| set-algebra | 132 | 127 | 132 | 132 | 0.981 |
| spectral-norm | 105 | 101 | 104 | 108 | 0.962 |
| string-append | 85 | 86 | 86 | 87 | 1.000 |
| string-search-split-rope | 89 | 87 | 88 | 87 | 0.994 |
| word-freq | 127 | 124 | 123 | 131 | 0.957 |

json-long (json=25000, --warmup 262 --runs 10; 5 runs per binary, alternating): pooled median O2 **62.0 ms** over 50 iterations (run medians 63.5, 63, 61, 64.5, 58; range 51-81 ms; spread 6.5 %), O2nf **63.5 ms** over 50 (run medians 65.5, 63.5, 61, 60.5, 66.5; range 52-81 ms; spread 4.7 %); ratio O2nf / O2 = **1.0242**.

#### 4.10 D13: the split facts of tier-1 units

| mode | O2 #1 s | O2nf #1 s | O2nf #2 s | O2 #2 s | W_O2 s | W_O2nf s | spread O2 / O2nf | W_O2nf / W_O2 | (b) costs the long run nothing: 1 + max(1 %, 2 x spread) |
|---|---|---|---|---|---|---|---|---|---|
| dev | 170.57 | 160.68 | 164.04 | 168.28 | 169.43 | 162.36 | 1.35 % / 2.07 % | 0.9583 | <= 1.0414: yes |
| opt | 141.41 | 136.36 | 136.05 | 141.87 | 141.64 | 136.21 | 0.32 % / 0.23 % | 0.9616 | <= 1.0100: yes |

(b)'s bar-4 losses: jit-core O2nf / O2 1.0312 <= 1.0200 (1 + max(2 %, 2 x 0.44 %)): no; json-long 1.0242 <= 1.1290 (1 + max(2 %, 2 x 6.5 %)): yes.
The tier facts are costly (opt mode): RSS at most 128 MiB > 512 MiB, or build 1.52 s > 5 s (after main, serial, niced): no.
**D13 not decidable on this session** (a threshold came out at 12.9 %, above 5 %: the noise is too large to tell the options apart); (a) is kept.

#### 4.11 Proposals (provisional: theta is the series' value from here on; k is decided by step 01)

theta: predicted exits at k = 2 under option (a): 1 ms: dev 134.31 s, opt 106.35 s; 3 ms: dev 136.29 s, opt 107.93 s; 10 ms: dev 140.52 s, opt 111.93 s; 30 ms: dev 145.97 s, opt 117.18 s; 100 ms: dev 154.60 s, opt 125.39 s. The largest theta within 1 % of the best in both modes: **theta = 1 ms**.
k: dev: k = 2 140.52 s, k = 4 140.52 s (+0.00 %); opt: k = 2 111.93 s, k = 4 111.93 s (+0.01 %). **k = 2**.
kTierMaxUnitOps: **2048** (4.4).
kTierFactsBytes (06): the tier facts' RSS is at most 158 MiB (the larger mode, the after-main upper bound); the longest single function of the serial build took 3.46 ms (06's cancellation interval).

#### 4.9 The bars of index Part 5, filled (proposed, D12; the series proceeds with them, the user may change them)

| bar | formula and inputs | under option (a), recommended | under option (b) |
|---|---|---|---|
| 1 A-opt long | T_opt <= min(P2 - 0.5 x (P2 - Tpred_plain), 0.95 x P2); P2 = 141.41 s, Tpred_plain = 111.21 s (21.4 % below P2) | **126.31 s** | 125.33 s |
| 2 A-dev long | T_dev <= min(P0 - 0.5 x (P0 - Tpred_plain), 0.90 x P0); P0 = 178.33 s, Tpred_plain = 140.38 s (21.3 % below P0) | **159.35 s** | 157.35 s |
| 3 short | P_short tiered <= 1.05 x the untiered -O0 run: dev 30.16 s, opt 29.21 s | **dev 31.67 s, opt 30.67 s** | the same |
| 4 steady | jit-core geomean tiered / lazy -O2 <= 1.10; json-long median <= 1.05 x the lazy -O2 median (62.0 ms) of the option's baseline | **1.10; 65.1 ms** | 1.10; 66.7 ms |
| 5 memory | peak RSS <= 12 GiB and <= RSS_0 + 1 GiB: RSS_0 dev 9.97 GiB, opt 10.07 GiB | **dev 10.97 GiB, opt 11.07 GiB** | the same |
| 6 correctness | outputs identical to eco-compiler-boot.mlir (78a2e6c2c2b738fe) in every row | every P_long run of this session: yes | the same |

P2 is the first plain opt-O2-long run; with its repeat the mean is 141.64 s.

#### Hot lists for step 01

hotlist-dev-a.csv: 864 units, plan_hash c95fe05563edc055, sha256 eca1e2eb2f51631d, copied to /tmp/ecorun/tier-build/keep/tier00
hotlist-opt-a.csv: 781 units, plan_hash 9d342357ad7f58ca, sha256 fd3a369df77676b6, copied to /tmp/ecorun/tier-build/keep/tier00
hotlist-dev-b.csv: 988 units, plan_hash c95fe05563edc055, sha256 05e39439f718125c, copied to /tmp/ecorun/tier-build/keep/tier00
hotlist-opt-b.csv: 836 units, plan_hash 9d342357ad7f58ca, sha256 e33621cbd7c5e01d, copied to /tmp/ecorun/tier-build/keep/tier00

#### Verdicts

R-14A-dev hot re-lowering in dev mode: (a1) geomean 2.09 >= 1.5 (26 workloads); (a2) +41.11 s >= 2.0 s; (a3) 139.7 s <= 0.85 x 178.5 s (151.7 s), saving 38.9 s >= 5.0 s; (a4) 10.0 GiB <= 12 GiB
  => GO   [14's parameters, replication]
R-14A-opt hot re-lowering from -O0 in --optimize: (o1) 29.21 s <= 0.7 x 65.12 s (45.58 s), gain 35.91 s >= 1.0 s; (o2) 110.8 s <= 142.8 s; (o3) 10.1 GiB <= 12 GiB
  => GO   [14's parameters, replication]
R-14A-dev [D13 a] hot re-lowering in dev mode: (a1) geomean 2.09 >= 1.5 (26 workloads); (a2) +41.11 s >= 2.0 s; (a3) 140.5 s <= 0.85 x 178.5 s (151.7 s), saving 38.0 s >= 5.0 s; (a4) 10.2 GiB <= 12 GiB; (a4') 10.19 GiB <= RSS_0 + 1 GiB (10.97 GiB)
  => GO
R-14A-opt [D13 a] hot re-lowering from -O0 in --optimize: (o1) 29.21 s <= 0.7 x 65.12 s (45.58 s), gain 35.91 s >= 1.0 s; (o2) 111.9 s <= 142.8 s (stock -O2, perf run); bar 1's floor: Tpred_plain 111.2 s is 21.4 % below P2 141.4 s (>= 5 % needed); (o3) 10.2 GiB <= 12 GiB; (o3') 10.24 GiB <= RSS_0 + 1 GiB (11.07 GiB)
  => GO
R-14A-dev [D13 b] hot re-lowering in dev mode: (a1) geomean 2.09 >= 1.5 (26 workloads); (a2) +41.11 s >= 2.0 s; (a3) 136.5 s <= 0.85 x 178.5 s (151.7 s), saving 42.0 s >= 5.0 s; (a4) 10.0 GiB <= 12 GiB; (a4') 10.02 GiB <= RSS_0 + 1 GiB (10.97 GiB)
  => GO
R-14A-opt [D13 b] hot re-lowering from -O0 in --optimize: (o1) 29.21 s <= 0.7 x 65.12 s (45.58 s), gain 35.91 s >= 1.0 s; (o2) 110.0 s <= 142.8 s (stock -O2, perf run); bar 1's floor: Tpred_plain 109.2 s is 22.7 % below P2 141.4 s (>= 5 % needed); (o3) 10.1 GiB <= 12 GiB; (o3') 10.08 GiB <= RSS_0 + 1 GiB (11.07 GiB)
  => GO

### Verdicts

`rules` on this session (14's parameters; `rules.txt`):

```
R-14A-dev hot re-lowering in dev mode: (a1) geomean 2.09 >= 1.5 (26 workloads); (a2) +41.11 s >= 2.0 s; (a3) 139.7 s <= 0.85 x 178.5 s (151.7 s), saving 38.9 s >= 5.0 s; (a4) 10.0 GiB <= 12 GiB
  => GO
R-14A-opt hot re-lowering from -O0 in --optimize: (o1) 29.21 s <= 0.7 x 65.12 s (45.58 s), gain 35.91 s >= 1.0 s; (o2) 110.8 s <= 142.8 s; (o3) 10.1 GiB <= 12 GiB
  => GO
```

The six lines of `tier00` are the last block of the tables above ("Verdicts"). All are GO.

### D13

**(a) is kept: tier-1 units are extracted with facts built at `kTierUpLevel`.** By 4.10's rule the
session is "not decidable", because one threshold, json-long's, came out at 12.9 % (2 x its 6.5 %
spread), above the 5 % limit. That label understates what was measured, so the parts are given
separately:

- The tier facts are cheap, which alone rules (b) out under 4.10 (all three conditions are
  needed): built after main, serially, on one niced thread, they took 1.29 s (dev) and 1.52 s
  (opt), against the 5 s limit; RSS growth at most 158 / 128 MiB, against 512 MiB; the longest
  single function 3.46 / 3.29 ms; the run beside it took +0.07 s (dev) and +1.21 s (opt) against
  the plain `-O0` run (one run each, inside the walls' spread).
- (b)'s steady-state loss is measurable: jit-core O2nf / O2 = 1.0312 with a pairs' spread of
  0.44 %, above the 2 % threshold. Four workloads carry it: hot-lambda 1.31, array-map-captured
  1.29, matmul 1.16, dc-list-mapn 1.12 (fib goes the other way, 0.89).
- **On the long runs (b) is faster, not slower:** W_O2nf / W_O2 = 0.958 (dev; spreads 1.35 % /
  2.07 %) and 0.962 (opt; spreads 0.32 % / 0.23 %). Lazy `-O2` on base facts builds the compiler
  5.4 s (opt) and 7.1 s (dev) sooner than today's lazy `-O2`, because its lazy pauses are shorter
  (opt 54.9 s against 61.0 s). The opt difference is 12 times the larger spread. This is a
  finding about today's untiered `--optimize` runs, outside this step's question; it is not a
  reason to pick (b) for tier-1 code, where only hot units are lowered and the steady-state loss
  is what remains.
- json-long alone cannot tell the options apart (1.024, spread 6.5 %).

Model A's (b) lines are information only (inlining bias, 4.1).

### Proposals

- **`kTierMaxUnitOps` = 2048** (D7's maximum rule): the smallest bucket with an `-O2` lowering
  above 0.25 s is (2048, 4096] (the shortest such row: 2,541 ops, 0.30-0.38 s); no lowering of a
  unit of at most 2,048 ops exceeded 0.25 s in six logs (maximum 0.220 s in the perf logs'
  tables). Hot units above the cap: 25 (dev) and 26 (opt), holding 2.5 % and 3.2 % of unit time,
  left at `-O0`. The largest L_2 of a hot unit at or below the cap is 0.143 / 0.147 s.
- **k (`kTierThreadsMax`) = 2**: k = 4 (T-1-S) predicts the same exit to 0.01 %. Even k = 1 is
  within 0.1 %. Step 01's measured rows decide.
- **theta (`kTierHotCpu`): 4.11's rule gives 1 ms.** Caution, for the master and the user: the rule
  picks the smallest candidate because Model A charges nothing for what a low theta costs.
  Against 10 ms, 1 ms switches 4.4 times as many units (3,810 against 864 in dev under (a); see
  4.3), spends about three times the background CPU (54 s against 18 s in dev), and predicts an
  exit only 4.4 % (dev) and 5.0 % (opt) lower. 1 ms is also one sampling period at the planned
  1 ms sampler, so "hot" would mean "seen once". The rule's result is recorded as it came out;
  the index's provisional 10 ms is the value every verdict, bar and hot list of this record was
  computed with. Which of the two is "the series' value from here on" (R-G) is for the master to
  rule; this record does not change the index.
- **`kTierFactsBytes`** (06): at most 158 MiB measured (upper bound, deviation 6).
- **`-O1` (D5):** D5's test does not hold in either mode (speed 1.069 / 1.060 against 1.05; cost
  0.916 / 0.928 against 0.5). `-O2` stays the tier level.

### The bars (proposed, D12; the series proceeds with them, the user may change them)

The table "4.9" above, under option (a): bar 1 **126.31 s** (P2 141.41 s, Tpred_plain 111.21 s);
bar 2 **159.35 s** (P0 178.33 s, Tpred_plain 140.38 s); bar 3 **31.67 s** (dev) and **30.67 s**
(opt); bar 4 jit-core tiered / lazy `-O2` at most 1.10 and json-long at most **65.1 ms** (1.05 x
62.0 ms); bar 5 **10.97 GiB** (dev) and **11.07 GiB** (opt); bar 6 held by every P_long run of the
session (20 outputs, one sha256, equal to the compiler MLIR). Bars 1-3 and 5 are this binary's
figures on this machine; 09 re-takes P2 with its own binary at `--tier=off`.

### Consequences

- Both uses stay in the series; step 01 tests both (U3). The verdicts go to the final decision
  record as: A-dev GO, A-opt GO, under (a) and under (b), on Model A.
- Against 14: the gap between `-O2` and `-O0` on the optimized self-build is 4.8 % (141.41 s
  against 148.58 s), as the index expected; Model A still predicts 21 % below P2 for A-opt
  (111.2 s) because it replaces most of lazy `-O2`'s 61 s of pauses by background work. That
  prediction rests on everything 4.1 lists as left out.
- Short runs: `-O2` costs 35.9 s (opt) and 41.1 s (dev) more than `-O0` on the compiler building
  Hello, so a tiered run that starts at `-O0` has that much room on bar 3.

### For 01

Under `/tmp/ecorun/tier-build/keep/tier00/` (with `SHA256SUMS`; `/tmp`, not durable):

| file | sha256 (first 16) | note |
|---|---|---|
| `hotlist-dev-a.csv` | `eca1e2eb2f51631d` | 864 units, plan_hash `c95fe05563edc055` |
| `hotlist-opt-a.csv` | `fd3a369df77676b6` | 781 units, plan_hash `9d342357ad7f58ca` |
| `hotlist-dev-b.csv` | `05e39439f718125c` | 988 units |
| `hotlist-opt-b.csv` | `e33621cbd7c5e01d` | 836 units |
| `compiler-dev.mlir` | `2f13471e4fd5bfac` | dev-mode MLIR of the compiler |
| `compiler.mlir` | `78a2e6c2c2b738fe` | copy of `eco-compiler-boot.mlir` |
| `SOURCES.sha256` | `1a894bde03427ef2` | `src_fingerprint`, then `tree_hash=0f769db85cb798ce` |
| `eco-run-nf`, `eco-run-nf.sh`, `eco-run-nf.patch` | `85fe2d2bcdc8a2cc`, `f6a42a87d8373efc`, `0b086bb7b401c672` | the scratch binary, its wrapper, its patch |

The hot lists were made with theta 10 ms, k 2 and the 2,048-op cap. The bars are in the section
above. The stock `eco-run` 01 starts from is `2f82eb2c69084b99`.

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
