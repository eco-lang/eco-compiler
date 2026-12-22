# jit-runtime-opt 02 (run profiles kept between runs): measurements

Machine for every number here: Intel Xeon 6521P, 24 CPUs, 15 GiB, Docker container (the dev
container). Numbers from other machines or other plans are not compared with these.

Harness: `/tmp/ecorun/jit-opt/bin/hello.py` (arms cold, fill, warm; quiet gate load < 1.5; output
checked against the reference). Workloads: `self` = the JIT self-compile of the compiler
(`/tmp/ecorun/jit-opt/keep/compiler.mlir`), `hello` = start-up row only.

## Baseline (2026-12-21, before any plan-02 change)

Binary: `build/runtime/src/codegen/eco-run-tiertest`, sha256 prefix `782a09e1c3a43ed5` (plan 01's
final test host, everything default off; plan 02 not built). Copies in
`/tmp/ecorun/jit-opt/02/base-bin/`.

| label | arm | main (s) | pauses (s / count) | wall (s) | cpu (s) | rss (GiB) |
|---|---|---|---|---|---|---|
| p02-base-self | cold | 8.61 | 19.63 / 18004 | 101.72 | 289.54 | 10.15 |
| p02-base-self | fill | 8.85 | 21.44 / 18004 | 103.97 | 312.86 | 10.62 |
| p02-base-self | warm | 0.83 | 3.58 / 18003 | 75.85 | 138.06 | 9.21 |
| p02-base-hello | cold | 8.59 | 14.09 / 11170 | 23.54 | 128.89 | 3.43 |
| p02-base-hello | fill | 8.83 | 15.36 / 11170 | 24.99 | 143.00 | 3.74 |
| p02-base-hello | warm | 0.72 | 3.00 / 11170 | 4.42 | 8.62 | 2.49 |

Outputs identical to the reference in every arm.

## Evaluation round (2026-12-21, plan 02 built, frozen binary)

Binary: `eco-run-tiertest` sha256 prefix `ed6822a500ee8090`, copied to
`/tmp/ecorun/jit-opt/02/eval-bin/` before the round. Harness `hello.py` (round 2: the plan-02 copy
`/tmp/ecorun/jit-opt/02/bin/hello02.py`, which adds a `--before-warm` hook used by the `contra` rows).
Each warm row is a fresh cache directory, one `fill` run then the measured `warm` run, both with the
row's settings (so a profile has one earlier run, two for `contra`'s donor). Switches on the test host:
`ECO_RUN_KEEP_PROFILE` and `ECO_RUN_TIER_TEST_RUNPROF`.

**Taken without the measurement lock.** Rounds 1 and 2 (12:14 to 12:55) ran before the coordinator's
rule of a shared lock `/tmp/ecorun/jit-opt/measure.lock`; a second agent (plan 03) may have shared the
machine for part of that time. Each row passed the quiet gate (1-minute load < 1.5 at its start; the
reading is in the table). A Bench jit-core pass started at 12:55 saw loads of 1.5 to 1.9 and was
discarded (`/tmp/ecorun/jit-opt/02/meas/jc-discarded-unlocked*`).

Thresholds: self warm spread = plan 01's recorded 0.9 %, here confirmed by the three off rows (75.85
baseline, 75.42, 75.35 s: 0.66 %), so T(self) = max(1 %, 1.8 %) = **1.8 %**. Hello warm: off rows 4.42
(baseline) and 4.31 s, 2.5 %, so T(hello) = **5.0 %**. Deltas are against the round's `off` row.

### Self-compile, warm

| row | settings | main (s) | pauses (s / count) | wall (s) | delta | cpu (s) | rss (GiB) | load |
|---|---|---|---|---|---|---|---|---|
| p02-off-self (cold) | off | 8.69 | 19.72 / 18004 | 102.79 | (base 101.72: +1.1 %) | 293.78 | 10.29 | 0.66 |
| p02-off-self | off | 0.73 | 3.76 / 18003 | **75.42** | - | 136.97 | 9.35 | 1.42 |
| p02-noise-off-self | off (noise run) | 0.73 | 3.62 / 18003 | 75.35 | -0.1 % | 137.96 | 9.24 | 0.98 |
| p02-rec-self | record | 0.76 | 3.64 / 18003 | 75.38 | -0.1 % | 135.92 | 9.24 | 1.28 |
| p02-lb-self | on, lb | 0.73 | 3.75 / 17985 | 73.26 | **-2.9 %** | 134.41 | 9.22 | 1.13 |
| p02-sd-self | on, sd | 0.76 | 3.06 / 18003 | 72.96 | **-3.3 %** | 136.63 | 9.30 | 1.02 |
| p02-lbsd-self | on, lb,sd | 0.73 | 3.08 / 17988 | 74.39 | -1.4 % | 140.49 | 9.36 | 1.27 |
| p02-contra-self | on, lb, Hello's profile | 0.77 | 3.65 / 18003 | 75.86 | +0.6 % | 139.48 | 9.19 | 1.33 |

Fill rows (the profile's writer running, no profile read): 103.36 to 105.59 s against the off fill
103.81 s and the baseline fill 103.97 s. Outputs identical to the reference in every row.

Profile facts (warm rows, `--verbose`): the self profile holds 2,369 to 2,380 records (392 KB; the
cache directory is 297 MB without and 298 MB with it), joined 10 ms after `main`, 33 to 37 snapshots
a run. `lb`: 2,368 predicted units published, 2,278 low-bar verdicts; tier-ups 2,439 (off 2,432),
tier lowering and linking 0.59 s (off 0.80 s), facts built from the join 3.58 s (off 2.82 s). `sd`:
17,874 units seeded from the last-run record; lazy pauses 3.06 s (off 3.76 s). `contra`: 33 records
(Hello's), 31 low-bar verdicts.

### Hello, warm (start-up row)

| row | settings | main (s) | pauses (s / count) | wall (s) | delta | cpu (s) | rss (GiB) | load |
|---|---|---|---|---|---|---|---|---|
| p02-off-hello | off | 0.76 | 2.85 / 11170 | **4.31** | - | 8.39 | 2.47 | 1.10 |
| p02-rec-hello | record | 0.77 | 2.91 / 11170 | 4.41 | +2.3 % | 8.72 | 2.49 | 1.27 |
| p02-lb-hello | on, lb | 0.77 | 2.91 / 11170 | 4.38 | +1.6 % | 8.51 | 2.49 | 1.20 |
| p02-sd-hello | on, sd | 0.74 | 2.90 / 11170 | 4.31 | 0.0 % | 8.75 | 2.56 | 1.25 |
| p02-lbsd-hello | on, lb,sd | 0.77 | 3.00 / 11170 | 4.45 | +3.2 % | 8.97 | 2.56 | 1.28 |
| p02-contra-hello | on, lb, the self-compile's profile | 0.78 | 2.79 / 11170 | 4.21 | -2.3 % | 8.18 | 2.49 | 1.13 |

The Hello profile holds 33 records (5.5 KB); Hello tiers 34 units. Every Hello row is inside T.

### Bench jit-core, warm (under the measurement lock)

Same frozen binary (`ed6822a500ee8090`), run under `flock /tmp/ecorun/jit-opt/measure.lock`
(694 s). Script `/tmp/ecorun/jit-opt/02/bin/jitcore-runprof.py`: per workload a fresh cache directory
filled by two `record` runs with `ECO_RUN_TIER_TEST_RUNPROF_FLUSH=1` (so short workloads also write a
profile), `v1/last` saved; then per arm 3 processes, each after restoring the saved `v1/last`
(every arm sees the same profile and record); `--warmup 1 --runs 5`, median of process medians,
geomean over the 26 workloads. Every workload had a profile. Quiet gate per workload (loads 0.92 to
1.45 at the start of each).

| arm | geomean (ms) | per-process geomean spread | delta |
|---|---|---|---|
| base (off) | 88.058 | 0.11 % | - |
| lb (on, lb) | 87.638 | 0.50 % | -0.48 % |
| sd (on, sd) | 88.065 | 1.49 % | +0.01 % |

T(Bench) = max(1 %, 2 x 0.11 %) = 1 %: both arms are inside T. Profiles are small (1 to 25 records;
0 to 20 low-bar verdicts per workload). Largest single-workload moves (medians are whole ms):
`lb` matmul -4.8 %, bytes-dynamic -4.5 %; `sd` matmul -12.1 %, dc-list-mapn -6.0 %, list-map
+16.7 %, nbody +8.3 %. Per-workload rows: `/tmp/ecorun/jit-opt/02/meas/jc/pass.json`.

### Verdicts (decision bars of the plan; nothing switched on)

| bar | verdict |
|---|---|
| 1 LB | **met on the self-compile only** (-2.9 % against T 1.8 %; contra +0.6 % self, -2.3 % Hello; RSS 9.22 against 9.35 GiB); **not met** on Hello (+1.6 %, inside T) or Bench (-0.48 %, inside T), which the plan's own text names. One run, taken without the lock |
| 2 SD | **met on the self-compile only** (-3.3 %; not worse on Hello 0.0 % or Bench +0.01 %); **not met** on Hello or Bench. One run, taken without the lock |
| lb,sd | -1.4 % on the self-compile, inside T and worse than either alone; +3.2 % on Hello, inside T |
| 3 no regression | holds: no row worse than its `off` row by more than T |
| 4 recording cost | holds: `rec` -0.1 % self, +2.3 % Hello (T 5 %); fill rows with the writer on 103.36 to 105.59 s against 103.81 s |
| 5 PT | not built (OD4) |
| 6 default | the plan's rule would make `on` the default (bars 1 and 2 met on the self-compile, 3 and 4 hold); **not applied**: every switch-on needs the user's ruling |

## Verification round (2026-12-21, under the measurement lock; no timings)

### Acceptance 2: byte identity of objects across off, record and on

Frozen binary `ed6822a500ee8090` (test host). Modes: `off`; `ECO_RUN_KEEP_PROFILE=record`; `on` with
`ECO_RUN_TIER_TEST_RUNPROF=lb,sd`. Every run with `ECO_RUN_UNIT_LOG` (objects.csv: one sha256 per
linked object) and `ECO_RUN_TIER_TEST_CACHE_SETTLE=1`; per mode a fresh cache directory. Scripts
`/tmp/ecorun/jit-opt/02/bin/identity.py`, `identity-pairs.py`, `identity-self-pairs.py`,
`loop-entries.py`; data in `/tmp/ecorun/jit-opt/02/meas/identity-{self,bench}/`.

- **Self-compile** (fill + warm per mode): tier-0 unit objects compared across the modes at the same
  run 18,006 (fill) and 18,005 (warm), tier-1 (`hot`) objects 2,406 and 2,434, the data unit's slices
  once each: **0 differ**. Cache entries present in two or more modes' directories: 20,480 (18,006
  tier-0, 2,444 tier-1, 30 data): **0 differ** (whole files).
- **Bench jit-core** (26 workloads, two runs per mode): tier-0 objects 5,582, tier-1 388, data 52
  compared at the same run index: **0 differ**; cache entries 3,063 in two or more modes: **0 differ**.
- **No object made under record or on has bytes that off never made for the same object** (any run),
  for tier-0, tier-1 and data objects in both workloads.
- **Loop entry objects** (never cached; several per unit, one per loop) differ only in *which* loops
  get an entry, which depends on timing (off itself made different entries in its two runs: 3 units
  on Bench, 1 on the self-compile). Keyed by (unit, loop) from `events.csv`'s `tier-loop` rows: 22
  (self) and 55 (Bench) entries were made by off and by record or on: **0 differ**. Entries made only
  under record or on (self 9, Bench 11) and one Bench tier-1 object made only under record have no
  off counterpart and are not compared.

### TSan

`jit-scheduler-tsan` and `jit-tier-tsan` built from the final sources, each run once: both `ok`, no
ThreadSanitizer report. New cases added for this plan (before the run): the scheduler's run-profile
tier rounds (`profileJoined(true)` on a joiner thread while the monitor requests half its units at the
low bar; 3 thread counts x S 0/1 x drained/early exit), and `count-lowbar` in `tier_race.cpp`
(`setLowBar` from a third thread while the monitor polls; each low-bar unit over exactly once and at
the low bar: 683 verdicts).

### Suites on the final binary

`run-eco-run-cache-test` 66 passed, 0 failed; `test --filter Jit` 261 of 261 (includes JitRunProf 6,
JitTier, JitCount, JitProfile, JitSwap, JitSpec, JitTierCache, JitTiering, ...); `UnitScheduler` 51 of 51.

### JIT E2E corpus with the run profile

`/tmp/ecorun/jit-opt/02/bin/e2e-runprof.sh` (under the lock; output `/tmp/ecorun/jit-opt/02/e2e-runprof.txt`):
`aot-e2e-runner --engine=eco-run --mlir-from=jit` on the test host with `--optimize --tier=on`, once
off (the reference), then cold and warm on one cache directory with `ECO_RUN_KEEP_PROFILE=on
ECO_RUN_TIER_TEST_RUNPROF=lb,sd`. 1,702 tests ran per pass (47 skipped by the runner): **1,693 passed,
9 failed in each pass, the same 9**, all "no current JIT-suite MLIR" (the program's
`build/test/<pkg>/eco-stuff/mlir/<stem>.mlir` missing or older than its source:
DeepRecursion64MiBStackTest, ExitCode125Test, LargeBytesChurnTest, LargeBytesHoldChurnTest,
LiveHttpUpgradeGoneTest, ProcessRunDurationTest, WebSocketDeflateBombTest, WebSocketHeartbeatTest,
WebSocketStreamedMemoryTest). Limitation: all programs share the cache directory, and profile
clean-up keeps the 32 newest, so the warm pass read a profile for at most 32 programs.

## OD11 measurements (2026-12-21)

User ruling (2026-12-21, plan 02 Open decision 11): "Keep the rule for now, and re-measure LB on/off
with P4 to base the decision on measurements." Measurement only: no default changed, no code removed.

**Machine (every row):** Intel Xeon 6521P, 24 CPUs, 15 GiB RAM, Docker container (the dev container).
Every row once, under `flock /tmp/ecorun/jit-opt/measure.lock` and `hello.py`'s quiet gate (1-min
load < 1.5; the reading is in the table). Binary: `eco-run-tiertest` sha256 prefix `e39534eee27ce359`
(U20 tree plus the new test-host variable below), frozen copy `/tmp/ecorun/jit-opt/lb/bin/`.
Script `/tmp/ecorun/jit-opt/lb/bin/run.sh`, rows `/tmp/ecorun/jit-opt/lb/meas/`, table extractor
`/tmp/ecorun/jit-opt/lb/bin/rows.py`.

**Override.** No test-host variable let LB run while the tier-0 profile is `Targets`, so one was
added: `ECO_RUN_TIER_TEST_RUNPROF_LB_WITH_PROFILE=1` (`EcoTierTesting.h`; plain field
`LoadOptions::runProfileLbWithTierProfile`, which no shipped host sets) bypasses
`kTierProfileTurnsLowBarOff` for the run. Test `JitRunProf/lbWithTierProfileOverride` (with it, 25 of 25
predicted units get low-bar verdicts and tier under `Targets`; without it the rule drops LB; a bad
value is refused). JITC_007 amended. `test --filter Jit`: 250 passed, 1 failed (the new case: its
recording run lacked `Targets`, and `profiling=targets` is part of the tier-0 entry key that records
are keyed by); fixed, then `--filter JitRunProf` 7/7. `check-run-cache-env.py` green.

**Method (plan 02's).** Cold = `--no-cache`; with no cache the run profile is off ("no cache"), so
cold rows cannot differ between arms with the same P4 setting: cold was taken once for P4 on (A) and
once for P4 off (C). Warm = a fresh cache directory, one `fill` run with the row's settings (cold object
cache; records the profile, reads none), then the measured `warm` run on that directory (warm object
cache; reads the fill run's profile). "on" arms use `ECO_RUN_TIER_TEST_RUNPROF` to choose the
techniques (the product's `kRunProfileKeptUse` is empty).

| arm | settings | techniques in effect in warm |
|---|---|---|
| A | P4 on (default), `KEEP_PROFILE=on`, `RUNPROF=lb,sd` | SD only ("lb off: tier profile on") |
| B | A + `RUNPROF_LB_WITH_PROFILE=1` | LB + SD, with P4 |
| B-lb | P4 on, `on`, `RUNPROF=lb`, override | LB only, with P4 |
| E | P4 on, `KEEP_PROFILE=off` (the product default) | none |
| C | `ECO_RUN_TIER_PROFILE=off`, `KEEP_PROFILE=off` | none, no P4 |
| D | P4 off, `on`, `lb,sd` | LB + SD |
| D-lb / D-sd | P4 off, `on`, `lb` / `sd` | LB only / SD only |
| A-noise | A again | spread record |

### Self-compile

| row | arm | load | main (s) | pauses (s / n) | wall (s) | vs A | vs mean(A, A-noise) | cpu (s) | rss (GiB) |
|---|---|---|---|---|---|---|---|---|---|
| cold | A (P4 on) | 0.93 | 8.65 | 20.06 / 18004 | 102.77 | - | | 293.1 | 10.20 |
| cold | C (P4 off) | 1.23 | 8.58 | 19.88 / 18004 | 101.65 | -1.1 % | | 291.9 | 10.14 |
| fill | A | 1.07 | 8.64 | 21.96 / 18004 | 105.91 | | | 314.0 | 10.48 |
| fill | others | 0.91-1.41 | 8.64-9.80 | | 103.45 to 105.97 | | | | |
| warm | **A** | 1.16 | 0.73 | 3.22 / 18003 | **76.06** | - | +1.7 % | 141.9 | 9.13 |
| warm | **A-noise** | 1.00 | 0.79 | 3.27 / 18003 | **73.52** | -3.3 % | -1.7 % | 139.8 | 9.35 |
| warm | **B** (LB+SD, P4) | 1.48 | 0.78 | 3.23 / 17982 | **71.35** | -6.2 % | **-4.6 %** | 136.4 | 9.34 |
| warm | B-lb (LB, P4) | 1.40 | 0.79 | 3.84 / 17983 | 73.76 | -3.0 % | -1.4 % | 137.5 | 9.25 |
| warm | E (none, P4) | 0.92 | 0.80 | 3.76 / 18003 | 74.61 | -1.9 % | -0.2 % | 136.6 | 9.15 |
| warm | C (none, no P4) | 1.02 | 0.77 | 3.67 / 18003 | 75.65 | -0.5 % | +1.1 % | 137.2 | 9.27 |
| warm | D (LB+SD, no P4) | 1.32 | 0.74 | 3.20 / 17986 | 73.58 | -3.3 % | -1.6 % | 138.8 | 9.29 |
| warm | D-lb (LB, no P4) | 1.44 | 0.75 | 3.54 / 17983 | 72.82 | -4.3 % | -2.6 % | 134.7 | 9.25 |
| warm | D-sd (SD, no P4) | 1.29 | 0.74 | 3.26 / 18003 | 75.08 | -1.3 % | +0.4 % | 141.9 | 9.36 |

Outputs equal the session reference in every row (rc 0 everywhere).

**Spread.** A and A-noise, same settings, differ by 2.54 s: **3.4 %** of their mean, against plan 02's
recorded 0.66 to 0.9 %. With this session's spread T(self) = max(1 %, 2 x 3.4 %) = **6.8 %**; with the
recorded spread T = 1.8 %. By R-H, a delta below this session's 2 x spread is inconclusive.

**Pairs that isolate LB** (delta, against T 6.8 % / recorded 1.8 %):
- with P4: B vs A (LB added to SD) **-6.2 % vs A, -3.0 % vs A-noise, -4.6 % vs their mean**; B-lb vs E
  (LB alone) -1.1 %.
- without P4: D vs D-sd -2.0 %; D-lb vs C -3.7 %.
- SD: A vs E (SD with P4) +0.2 % (mean of A rows); D-sd vs C -0.8 %.

Every LB pair points the same way (faster), from -1.1 % to -4.6 %; none is outside this session's
2 x spread. P4 on vs off with nothing else: E vs C -1.4 % warm, cold +1.1 % (U20's rows: -1.9 % / +1.0 %).

**B against A in detail** (warm; A and A-noise given as A / A-noise):

| | A / A-noise | B | B-lb | E |
|---|---|---|---|---|
| tier-ups | 2359 / 2360 | 2376 | 2376 | 2359 |
| low-bar verdicts (queued at the low bar) | 0 / 0 | 2204 | 2193 | - |
| units with feedback (tier-1 cache hits among them) | 312 (311) / 312 (309) | **303 (282)** | 302 (277) | 312 (311) |
| arms emitted / inlined in this run (fresh tier-1 lowering only) | 2 / 2, 7 / 7 | **59 / 56** | 66 / 66 | 1 / 1 |
| tier-1 (`-O2`) cache hits | 2305 / 2303 | **2286** | 2281 | 2306 |
| tier lowering and linking | 0.764 / 0.836 s | **1.366 s** | 1.454 s | 0.785 s |
| tier facts | 2.88 / 3.00 s | 3.75 s | 3.59 s | 2.59 s |
| program module waits (background load) | 4 waits, 12.2 / 12.5 s | 4 waits, 13.6 s | 4 waits, 13.7 s | 4 waits, 12.5 s |
| peak RSS | 9.13 / 9.35 GiB | 9.34 GiB | 9.25 GiB | 9.15 GiB |

What LB does to P4 here: a low-bar unit's feedback is read at a sixteenth of the counts, so (1) 9 fewer
units have enough samples for feedback (303 against 312) and (2) about 21 feedback units get a
different feedback digest from the fill run's (where they tiered at the full bar), miss the cache and
are lowered again at `-O2` (59 arms emitted, against 2 to 7): tier-1 cache hits drop by about 19 and
tier lowering time nearly doubles (+0.6 s on the tier threads, off the mutator). This is the key
divergence Design 13 predicted; correctness is unaffected (outputs identical, every object keyed).
In repeated LB runs the fill-to-warm mismatch would not recur only if low-bar feedback is itself
stable between runs; not measured.

**Known issue (module-load wait).** Every warm self row shows 4 waits for the background program
module (about 4.0 to 4.3 s), 12.2 to 14.1 s of tier-thread waiting in all, P4 on or off. LB rows wait
about 1 s more (13.6 to 14.1 s against 12.2 to 12.9 s), consistent with LB queuing tier jobs earlier,
before the module is in. On the 73 s self-compile this does not stop tier-up.

### Hello (start-up row)

| row | arm | load | main (s) | pauses (s / n) | wall (s) | delta | cpu (s) | rss (GiB) | tier-ups | tier-1 hits | feedback units (hits) | low-bar verdicts | module waits |
|---|---|---|---|---|---|---|---|---|---|---|---|---|---|
| fill | A | 1.37 | 8.75 | 14.78 / 11170 | 24.41 | | 139.6 | 3.75 | 32 | 0 | 2 (0) | 0 | - |
| fill | B | 0.91 | 8.72 | 15.47 / 11170 | 25.13 | +2.9 % | 142.4 | 3.72 | 34 | 0 | 2 (0) | 0 | - |
| warm | A | 1.13 | 0.74 | 2.83 / 11170 | **4.34** | - | 8.4 | 2.58 | **0** | 0 | 2 (0) | 0 | 5 waits, 13.5 s |
| warm | B | 1.25 | 0.74 | 3.00 / 11170 | **4.42** | +1.8 % | 8.8 | 2.53 | **34** | 33 | 2 (1) | 31 | 4 waits, 13.1 s |

T(hello) = 5.0 % (plan 02's recorded): B is inside it. The A warm row reproduces plan 01's "U20" finding:
no unit tiers before exit (the 2 feedback units miss, their jobs wait about 4 s for the module and hold
both tier threads). In B, 34 units tier and 33 hit the cache; one of the two feedback units hit. With
LB the low-bar units are queued sooner (class B), and in this one run tier-up was not blocked; one row
cannot say whether LB reliably avoids the head-of-line block. The wall time is the same either way
(the run ends at about 4.4 s, tier-1 code arrives too late to matter).

### Verdicts (plan 02's bars; nothing switched on)

| bar | verdict |
|---|---|
| 1 LB, with P4 | **not met / inconclusive.** Hello B vs A +1.8 % (inside T 5 %); self-compile B vs A -4.6 % against the mean of the two A rows (-6.2 % against the first A, -3.0 % against the second), inside this session's T 6.8 % (R-H: inconclusive). Against the recorded T 1.8 % it would pass, but this session's own noise run contradicts that spread. RSS within +256 MiB. Bench jit-core not run (plan 02 had LB -0.48 % there without P4) |
| 1 LB, without P4 (re-check of plan 02's -2.9 %) | D-lb vs C -3.7 %, D vs D-sd -2.0 %: same direction as plan 02, inside this session's T |
| 2 SD | A vs E +0.2 %, D-sd vs C -0.8 %: no effect visible (plan 02: -3.3 %, one run) |
| 3 no regression | holds: no arm is slower than its baseline by more than T |
| cost of LB with P4 | about 21 tier-1 cache misses from changed feedback digests, 9 fewer units with feedback, +0.6 s tier lowering on the tier threads, +1 s module-load waiting |

## OD11 follow-up: 3 x A, 3 x B on a quiet machine (2026-12-21)

User: "do the 3 A B runs. Before each run start ensure the machine is quiet - that is it has low overall
CPU untilization for a few seconds."

- **Machine:** Intel Xeon 6521P, 24 CPUs, 15 GiB, Docker.
- **Binary:** `eco-run-tiertest` sha256 `e24b125eaae18796...`, the tree after U21 (P4 default on, the stall
  fix and the feedback fallback).
- **Driver:** `/tmp/ecorun/jit-opt/ab/bin/run.sh`. Each run takes a fresh cache dir, one fill run, then the
  measured warm self-compile.
- **Quiet gate (`cpuquiet.py`):** before every process, 3 consecutive one-second samples of
  `/proc/stat` below 5 % busy. Every gate passed at once, with samples at most 0.08 %.
- **Exclusivity and order:** one job at a time, under the measurement lock. Order A A A B B B. All
  outputs matched the reference.
- **Arms:**
  - A: P4 on, `ECO_RUN_KEEP_PROFILE=on`, `ECO_RUN_TIER_TEST_RUNPROF=lb,sd`; LB off by the Design 13 rule,
    so SD only.
  - B: the same plus `ECO_RUN_TIER_TEST_RUNPROF_LB_WITH_PROFILE=1`, so LB + SD.

| arm | warm wall (s) | mean | spread (max-min)/mean | CPU s (mean) | tier-1 lowering s | feedback units (hits) | fallback hits/lookups | low-bar verdicts |
|---|---|---|---|---|---|---|---|---|
| A | 72.91 / 72.53 / 73.59 | 73.01 | 1.45 % | 137.9 | 0.63 / 0.62 / 0.67 | 312 (312, 312, 311) | 0/0, 0/0, 1/1 | 0 |
| B | 70.78 / 70.29 / 70.95 | 70.67 | 0.93 % | 135.2 | 0.47 / 0.47 / 0.46 | 303 / 302 / 304 (276-280) | 36/36, 33/33, 32/32 | 2,184-2,209 |

- **B against A:** −3.2 % (−2.34 s).
- **Threshold:** 2 × the larger spread is 2.9 %, so the result is **decided**. The ranges do not overlap:
  B's slowest run is 1.58 s faster than A's fastest. Welch t ≈ 6.4.
- **Plan 02's bar 1 for the self-compile warm (T 1.8 %): met.**
- **The U21 feedback fallback absorbs LB's feedback-key changes.**
  - Before U21, about 21 units missed the cache and were lowered again.
  - Now every fallback lookup hits: 32-36 per run.
  - Tier-1 lowering in B is lower than in A.
- **Earlier session:** the single-run rows above (A 76.06 / 73.52 s) were taken while another agent was
  active. Their 3.4 % spread is not representative of this machine when it is quiet.

## OD2 and SD: E, L, LS on a quiet machine (2026-12-21)

- **Machine:** Intel Xeon 6521P, 24 CPUs, 15 GiB, Docker.
- **Binary:** `eco-run-tiertest` sha256 `c3749b2621febe19...`, the tree after OD11's retirement of the
  Design 13 rule.
- **Method:** the OD11 follow-up's driver and CPU quiet gate (3 s below 5 % busy). Each run takes a fresh
  cache dir, a fill run, then the measured warm self-compile. One job at a time. Order E E E L L L LS LS LS.
  All outputs matched the reference.
- **Arms:**
  - E: the product default, P4 on, no run profile.
  - L: `ECO_RUN_KEEP_PROFILE=on` with LB only.
  - LS: `on` with LB + SD.

| arm | warm wall (s) | mean | spread | warm CPU s | lazy pauses s | fill wall (s) |
|---|---|---|---|---|---|---|
| E | 74.58 / 75.29 / 74.23 | 74.70 | 1.42 % | 137.4 | 3.64 | 104.4 / 102.8 / 105.1 |
| L | 72.85 / 74.42 / 71.25 | 72.84 | 4.35 % | 135.1 | 3.64 | 102.5 / 102.6 / 104.6 |
| LS | 72.29 / 70.52 / 71.12 | 71.31 | 2.48 % | 136.2 | 3.29 | 104.8 / 105.0 / 103.4 |
| (OD11 set) A: SD only | 72.91 / 72.53 / 73.59 | 73.01 | 1.45 % | 137.9 | 3.10 | 104.0 / 103.9 / 104.9 |
| (OD11 set) B: LB + SD | 70.78 / 70.29 / 70.95 | 70.67 | 0.93 % | 135.2 | 3.14 | 103.0 / 103.8 / 103.0 |

**Comparisons:**

| comparison | change | threshold (2 × the larger spread) | verdict |
|---|---|---|---|
| LS vs E | −4.54 % | 4.96 % | just inconclusive by R-H (ranges below) |
| L vs E | −2.49 % | 8.7 % | inconclusive |
| LS vs L | −2.10 % | 8.7 % | inconclusive |

- **LS against E:** the ranges do not overlap. LS's slowest run is 1.94 s faster than E's fastest.
- **Across both quiet sets:** LB + SD has 6 runs with a mean of 70.99 s, −5.0 % against E.
- **SD's lazy pauses:** −0.35 to −0.5 s in every set.
- **Cost of recording:** none visible. Fill rows with recording (L, LS, A, B) span 102.5-105.0 s, against
  E's 102.8-105.1 s. CPU is flat.
