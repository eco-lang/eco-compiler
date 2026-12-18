# 00-baseline: the reference tree (refs, kSpeculationReach 3, quiet stop 100 ms / 10 %)

Binary: `eco-run` sha256 `a3a4092ea3988d8e` (the bound round's `eco-run-new`; kept as
`/home/dev/ecorun-keep/predloop-inputs/eco-run-ref`; byte-identical to
`build/runtime/src/codegen/eco-run` rebuilt from clean on 2026-12-17). Snapshot `ref`
(`/work/snapshots/spec-predict-loop/ref`). Every row `llvm_assertions=OFF`, 12 CPUs (i5-12600H).

The baseline was NOT re-measured: the user's ruling of 2026-12-17. Figures marked **existing** are
the bounded-speculation round's measurements of this binary
(`plans/eco-run-jit-06-speculative-lowering.md`, "Bounded speculation (2026-12-17)"); their raw
files are copied verbatim to `predloop-inputs/bound-round/raw/` and, renamed into the loop's
layout, to `predloop-inputs/baseline/`. Figures marked **setup** were measured once at loop setup
on 2026-12-17 with this loop's scripts and the reference binary, because the bound round did not
take them (commands below). `summary.md` beside this file is the summary script's rendering of
`predloop-inputs/baseline/` (`python3 -I benchmarks/spec-predict-summary.py 00-baseline all`).

## D1: jit-core short runs vs AOT (existing)

| row | overall | alloc | closure | numeric | kernel | > 1.10 | spread | source |
|---|---|---|---|---|---|---|---|---|
| 12 CPUs, -O2 (verdict) | **1.071** | 1.079 | 1.088 | 1.050 | 1.064 | 4 | 1.049-1.100 | existing: `bound-round/raw/peak-new-refs.json` / `peak-aot.json` (rows.log 20:55, AOT 19:46; max 1-min load in row 3.28) |
| 4 CPUs (`taskset -c 0-3`) | 1.024 | 1.041 | 0.990 | 1.036 | 1.020 | 2 | 1.006-1.044 | existing: `peak-new-refs-p4.json` / `peak-aot-p4.json` |
| -O0 vs AOT -O=0 | 1.045 | 1.054 | 1.038 | 1.030 | 1.051 | 0 | 1.028-1.071 | existing: `peak-new-refs-o0.json` / `peak-aot-o0.json` |

(For comparison, same session: `--speculate=off` 1.025, old unbounded refs 1.180.)

## D2: speculation accounting on Bench

json-long (`json=25000 --warmup 262 --runs 10`), existing: `bound-round/raw/probe.log` row
`new-refs-long` and `probe/new-refs-long.*` (unit log): wall 17.84 s, 478 speculative units lowered
(481 jobs, 3 cancelled at exit), 3.79 CPU-s, 51 used, 427 unused (2.99 CPU-s); lazy pauses 0.65 s
over 84 first calls (33 lowered on demand, 45 served held, 6 joined); speculation of the warm-up
ends 0.78 s after main (its last first call 0.64 s); the exit report re-arms it (last job 16.57 s
after main); exit wait 0.41 ms; median run 59.5 ms. Plan 6,652 units.

The ten D2 workloads at `--warmup 1 --runs 5` (setup):

| workload | row | plan units | first-called | run s | spec | used | unused | spec CPU-s | wasted CPU-s | pauses s (n) | spec end s | warm-up end s |
|---|---|---|---|---|---|---|---|---|---|---|---|---|
| json | baseline | 6652 | 84 | 2.25 | 341 | 52 | 289 | 1.94 | 1.13 | 0.64 (84) | 1.03 | 1.03 |
| expr-parser | baseline | 6652 | 139 | 2.93 | 569 | 70 | 499 | 2.94 | 1.98 | 0.91 (139) | 1.70 | 1.70 |
| word-freq | baseline | 6652 | 107 | 2.93 | 433 | 64 | 369 | 2.92 | 1.99 | 0.90 (107) | 1.69 | 1.69 |
| string-search-split-rope | baseline | 6652 | 87 | 2.61 | 381 | 52 | 329 | 2.71 | 1.73 | 0.82 (87) | 1.39 | 1.39 |
| bytes-dynamic | baseline | 6652 | 85 | 2.62 | 369 | 54 | 315 | 2.40 | 1.54 | 0.72 (85) | 1.38 | 1.38 |
| dict | baseline | 6652 | 77 | 2.89 | 346 | 45 | 301 | 2.34 | 1.58 | 0.70 (77) | 1.65 | 1.65 |
| hashed-spine | baseline | 6652 | 75 | 2.21 | 330 | 50 | 280 | 2.01 | 1.14 | 0.63 (75) | 0.96 | 0.96 |
| list-prepend-append | baseline | 6652 | 78 | 2.38 | 324 | 47 | 277 | 2.09 | 1.23 | 0.63 (78) | 1.11 | 1.11 |
| binary-trees | baseline | 6652 | 74 | 2.55 | 319 | 44 | 275 | 1.99 | 1.23 | 0.59 (74) | 1.32 | 1.32 |
| mandelbrot | baseline | 6652 | 76 | 3.09 | 330 | 46 | 284 | 2.00 | 1.19 | 0.62 (76) | 1.85 | 0.89 |
| **sum of the 10** | baseline | | | | 3742 | 524 | 3218 | 23.34 | 14.74 | 7.16 | | |

All ten rows: setup (2026-12-17 22:34-22:35, `NO_JSON_LONG=1 spec-predict-probe.sh 00-setup eco-run-ref`), one process each, every self-check ok; raw in `predloop-inputs/baseline/probe/<w>.*` (report in `.err`, unit log `.ulog.*`). Single runs: their run-to-run noise is not known. A 2.2-3.1 s process never goes quiet: speculation runs until the exit (spec end = the last first call), so these rows measure what a method speculates while the program is still reaching new code.

## D3: start-up probes (existing: `bound-round/raw/startup-new.csv`, medians of 5)

| probe | to main s | first output s | exit s | walls | spec units / unused | spec CPU-s / unused | pauses s | exit wait ms |
|---|---|---|---|---|---|---|---|---|
| hello/run dev | 0.029 | 0.077 | 0.091 | 0.078-0.095 | 56 / 29 | 0.085 / 0.027 | 0.050 | 0.02 |
| hello/run opt | 0.035 | 0.172 | 0.183 | 0.176-0.186 | 48 / 30 | 0.254 / 0.049 | 0.136 | 0.09 |
| bench/list dev | 0.983 | 1.128 | 1.158 | 1.129-1.169 | 217 / 186 | 0.404 / 0.180 | 0.142 | 4.8 |
| bench/list opt | 1.229 | 1.689 | 1.713 | 1.711-1.766 | 173 / 153 | 0.911 / 0.434 | 0.458 | 0.6 |
| bench/ep1 dev | 1.002 | 1.670 | 1.704 | 1.681-1.756 | 961 / 789 | 1.108 / 0.722 | 0.268 | 1.3 |
| bench/ep1 opt | 1.243 | 2.356 | 2.396 | 2.366-2.421 | 606 / 535 | 2.790 / 1.689 | 0.962 | 2.5 |

Output digests (stdout without the GC block): hello `7f83b1657ff1fc53`, list `e14cb19ded684318`,
ep1 `f4c658940ffc3ef3` (now `predloop-inputs/expected-digests.txt`).

How much the D3 programs run (setup, one unit-logged run each, information):

| program (D3 probe) | plan units | first-called | run s | main s | spec jobs / used / unused | source |
|---|---|---|---|---|---|---|
| Hello (`hello-opt.mlir`) | 65 | 23 | 0.165 | 0.037 | 51 / 19 / 30 | setup: `baseline/d3log/hello__.err` (report); unit log in /tmp/ecorun/predloop/00-setup/d3log/ |
| Bench `--list` | 6,652 | 34 | 1.70 | 1.23 | 182 / 21 / 158 | setup: `baseline/d3log/bench___list.err` |
| Bench `expr-parser --warmup 0 --runs 1` | 6,652 | 139 | 2.37 | 1.24 | 629 / 79 / 547 | setup: `baseline/d3log/bench_expr_parser___warmup_0__.err` |

(Unit-logged runs, one each, information only; D3's timed rows are the existing ones above.)

## E1 / E2: the compiler's self-build (existing: `bound-round/raw/self.log`, `self/self-new-refs-*`)

| row | wall s | peak RSS kB | spec units lowered / used / unused | spec CPU-s / unused CPU-s | lazy pauses s (n) | to main s | exit wait | output |
|---|---|---|---|---|---|---|---|---|
| E1 -O2 run 1 (`self-new-refs-1`, 21:02) | **143.02** | 10,460,832 | 36,904 / 9,276 / 27,628 | 215.32 / 116.46 | 64.29 (14,340) | 17.11 | 0.76 ms | `6df292a9630215d1` |
| E1 -O2 run 2 (`self-new-refs-2`, 21:05) | **143.29** | 10,509,032 | 36,940 / 9,314 / 27,626 | 215.16 / 116.46 | 64.27 (14,340) | 17.09 | 1.46 ms | `6df292a9630215d1` |
| E2 -O0 (`self-new-refs-o0`, 21:29) | 147.72 | 10,577,340 | 37,440 / 12,928 / 24,512 | 57.11 / 29.60 | 17.69 (17,845) | 16.90 | 0.90 ms | `6df292a9630215d1` |

Plan 74,265 units; 14,420 units first-called (the study's unit log of this job,
`/tmp/ecorun/pred/DATA.md` section 1; first calls do not depend on the policy). The runs took
143-148 s from process start; 17 s of it is parse + pipeline + plan before `main`.

**Noise (for the verdict):** repeated self-builds of one binary in the bound round: new refs
143.02 / 143.29 (spread 0.27 s = 0.19 %), old refs 139.28 / 139.25 (0.02 %), off 207.38 / 207.40
(0.01 %). Largest relative spread 0.19 %; 2 x 0.19 % < 1 %, so the E1 limit is baseline mean
143.155 s + 1 % = **144.59 s**.

## E3: the compiler under eco-run on other jobs (setup)

| probe | row | to main s | first output s | exit s (median) | walls | RSS kB | spec units | unused | spec CPU-s | unused CPU-s | pauses s | exit wait s | first-called | out / file digest |
|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|
| compiler/make-bench:opt | baseline | 17.150 | 26.054 | 89.011 | 89.011 | 3857056 | 35990 | 27447 | 208.350 | 118.272 | 67.920 | 0.0002 | 13867 | a0761f59bd1563d6 / 88aecd0ab76abc62 |
| compiler/make-hello:opt | baseline | 16.900 | 25.804 | 67.252 | 67.252 | 3163032 | 26188 | 20818 | 147.919 | 87.890 | 49.881 | 0.0007 | 9036 | b987044d7c772f86 / 9a692642a8359eb4 |

Both: setup (2026-12-17 22:35 and 22:38), one run each (over 10 s, so startup.py's rule gives
one), `--report-lowering --no-cache --program-name=eco compiler.mlir -- make --optimize <src>
--builddir=<fresh> --output=<file> --local-package eco/system=/work/system-kernel --local-package
eco/experimental=/work/experimental-kernel`, in a fresh copy of the fixed project, unit log on.
Plan 74,265 units. `make-bench` is a large second job of the big guest: 13,867 units
first-called (the self-build: 14,420), 89 s, 36.0 k speculative units of which 27.4 k unused
(118 of 208 CPU-s wasted), the same waste ratio as the self-build. Its output equals the fixed
`bench-opt.mlir` (`88aecd0ab76abc62`) and `make-hello`'s equals `hello-opt.mlir`
(`9a692642a8359eb4`): the bootstrapped compiler under eco-run reproduces the Stage 1 front end's
MLIR. Run-to-run noise of E3 is not known (single runs).

## Setup commands (2026-12-17)

```
# reference binary = predloop-inputs/eco-run-ref (a3a4092ea3988d8e)
NO_JSON_LONG=1 benchmarks/spec-predict-probe.sh 00-setup $K/eco-run-ref
SPEC_RECORD_EXPECTED=1 python3 -I benchmarks/spec-predict-startup.py 00-setup $K/eco-run-ref \
  compiler/make-bench:opt:lazy compiler/make-hello:opt:lazy
# D3 programs' unit logs: eco-run --no-cache --report-lowering --program-name=<p> <mlir> -- <args>
#   with ECO_RUN_UNIT_LOG (script /tmp/ecorun/predloop/setup/setup-measure.sh)
```
Raw: `/tmp/ecorun/predloop/00-setup/` (scratch); the figures were copied into
`predloop-inputs/baseline/` (`probe/<w>.*`, `startup.csv` rows `compiler/*`).

## Against the bound round

The baseline IS the bound round's rows for this binary (sha256 `a3a4092ea3988d8e` = its
`eco-run-new`), so there is nothing to reconcile for D1, json-long, D3, E1 and E2. Checks made at
setup that the conditions still hold:

- The bootstrap redone on 2026-12-17 (`cmake --build build --target bootstrap`, rc 0, 14.4 min)
  produced `eco-compiler-boot.mlir` byte-identical to the fixed `compiler.mlir` (`6df292a9630215d1`).
- `build/runtime/src/codegen/eco-run` rebuilt from clean has the reference sha256.
- The compiler under eco-run reproduces `bench-opt.mlir` and `hello-opt.mlir` byte for byte (E3).
- A smoke row of D1's script (`ONLY="fib json"`, 22:34, not a result): fib 144 ms, json 65 ms
  against the baseline's 147 and 67 ms: same machine state within 3 %.
- The setup-measured json row (`--warmup 1 --runs 5`, 341 speculative units, 1.94 CPU-s) is a
  different command from json-long (478, 3.79 CPU-s); the two are not comparable with each other.

## Smoke legs on the reference (2026-12-17, the bars for step 5)

`build/test/test --filter Unit`: 51 run, 51 passed. `build/test/test --filter Jit`: 83 run, 83
passed. `cmake --build build --target run-eco-run-tests`: 129 cases, 0 failed (1 min).
