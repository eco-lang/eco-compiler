# 01-wrappers: closure-wrapper-only units are transparent in the speculation reference graph

Date 2026-12-17; eco-run sha256 `9d6a390c1be0f27f` (kept: `/home/dev/ecorun-keep/predloop-bin/01-wrappers/eco-run`).
Folder: `step.patch`, `NOTES.md`, `results.md`, `summary.md`, `summary-dev.md`, `raw/`. Raw:
`/tmp/ecorun/predloop/01-wrappers/` (stage logs `/tmp/ecorun/predloop/01-wrappers-{dev,eval,e3rerun}.txt`).
Dev stage 22:50:43-22:59:42 (D1 start load 1.36; D2/D3 rows 1.28-1.45). Eval stage from 22:59:52:
E1 o2-1 load 1.30, o2-2 1.36, E2 1.26; E3 first run 23:08-23:11 (loads 1.37, 1.28) failed its digest
check by a harness fault, re-run after the fix 23:12:32 (load 1.29) and 23:14:44 (1.34); the rows
here are the re-run's.

Rule: see `NOTES.md`. A unit whose members are all `__closure_wrapper_*` / `__closure_sat_*` is in no
unit's speculation reference list; a reference to it counts as references to what it refers to
(`buildSpeculationRefs`, `runtime/src/codegen/EcoUnitPlan.cpp`). No constants; no development-set
tuning rows (nothing to tune).

Harness fix (protocol section 9a): E3's stdout digest included the id-dependent `--output` path;
`spec-predict-startup.py` now digests it as `{tmp}` and the two E3 expected digests were recomputed
from the setup's raw stdout. Only E3 was re-run; E1/E2 (other script) were unaffected.

## Verdict: FAIL (D3 no regression: hello/run:opt)

(verbatim from summary.md)

- E1 wall: mean 135.18 s over 2 runs; limit 144.59 s (baseline mean 143.16 s + max(1 %, 2 x 0.19 %)): **PASS**
- E1 wasted speculative CPU-s (ranking measure): 78.3, 77.2 (baseline 116.5, 116.5)
- E1/E2 outputs == compiler.mlir: PASS
- D1 overall 1.071 <= 1.1: **PASS**
- D3 no regression: **FAIL hello/run:opt (exit 0.206 > 0.192 or first 0.194 > 0.189)**
- D3 outputs identical: PASS
- E3 outputs identical: PASS

## Tables

### D1: jit-core short runs against AOT (26 workloads x 3 processes, median of process medians)

| row | alloc | closure | numeric | kernel | **overall** | > 1.10 | spread (min-max proc gm) | ok |
|---|---|---|---|---|---|---|---|---|
| baseline o2 | 1.079 | 1.088 | 1.050 | 1.064 | **1.071** | 4 | 1.049-1.100 | True |
| baseline p4 | 1.041 | 0.990 | 1.036 | 1.020 | **1.024** | 2 | 1.006-1.044 | True |
| baseline o0 | 1.054 | 1.038 | 1.030 | 1.051 | **1.045** | 0 | 1.028-1.071 | True |
| 01-wrappers o2 | 1.080 | 1.089 | 1.034 | 1.074 | **1.071** | 8 | 1.048-1.097 | True |

### D2: speculation accounting on Bench workloads (report counters; unit-log timing)

json-long = `json=25000 --warmup 262 --runs 10` (the bound round's probe); the others `--warmup 1 --runs 5` at D1 size. spec = speculative units lowered (report), used / unused (report), CPU-s = speculative CPU / unused CPU (report), pauses = lazy pauses (report), spec end = last speculative job lowered after main, warm-up end = the same before the first long gap in first calls (log).

| workload | row | plan units | first-called | run s | spec | used | unused | spec CPU-s | wasted CPU-s | pauses s (n) | spec end s | warm-up end s |
|---|---|---|---|---|---|---|---|---|---|---|---|---|
| json-long | baseline | 6652 | 84 | 17.82 | 478 | 51 | 427 | 3.79 | 2.99 | 0.65 (84) | 16.57 | 0.78 |
| json-long | 01-wrappers | 6652 | 84 | 17.62 | 311 | 37 | 274 | 3.70 | 2.86 | 0.62 (84) | 16.39 | 0.75 |
| json | baseline | 6652 | 84 | 2.25 | 341 | 52 | 289 | 1.94 | 1.13 | 0.64 (84) | 1.03 | 1.03 |
| json | 01-wrappers | 6652 | 84 | 2.25 | 147 | 36 | 111 | 2.07 | 1.22 | 0.62 (84) | 1.03 | 1.03 |
| expr-parser | baseline | 6652 | 139 | 2.93 | 569 | 70 | 499 | 2.94 | 1.98 | 0.91 (139) | 1.70 | 1.70 |
| expr-parser | 01-wrappers | 6652 | 139 | 2.86 | 232 | 52 | 180 | 2.79 | 1.70 | 0.85 (139) | 1.60 | 1.60 |
| word-freq | baseline | 6652 | 107 | 2.93 | 433 | 64 | 369 | 2.92 | 1.99 | 0.90 (107) | 1.69 | 1.69 |
| word-freq | 01-wrappers | 6652 | 107 | 2.89 | 192 | 55 | 137 | 2.90 | 1.79 | 0.85 (107) | 1.62 | 1.62 |
| string-search-split-rope | baseline | 6652 | 87 | 2.61 | 381 | 52 | 329 | 2.71 | 1.73 | 0.82 (87) | 1.39 | 1.39 |
| string-search-split-rope | 01-wrappers | 6652 | 87 | 2.62 | 158 | 40 | 118 | 2.58 | 1.53 | 0.76 (87) | 1.36 | 1.36 |
| bytes-dynamic | baseline | 6652 | 85 | 2.62 | 369 | 54 | 315 | 2.40 | 1.54 | 0.72 (85) | 1.38 | 1.38 |
| bytes-dynamic | 01-wrappers | 6652 | 85 | 2.50 | 150 | 39 | 111 | 2.34 | 1.45 | 0.63 (85) | 1.27 | 1.27 |
| dict | baseline | 6652 | 77 | 2.89 | 346 | 45 | 301 | 2.34 | 1.58 | 0.70 (77) | 1.65 | 1.65 |
| dict | 01-wrappers | 6652 | 77 | 2.88 | 145 | 33 | 112 | 2.42 | 1.53 | 0.68 (77) | 1.63 | 1.63 |
| hashed-spine | baseline | 6652 | 75 | 2.21 | 330 | 50 | 280 | 2.01 | 1.14 | 0.63 (75) | 0.96 | 0.96 |
| hashed-spine | 01-wrappers | 6652 | 75 | 2.22 | 137 | 33 | 104 | 1.98 | 1.21 | 0.62 (75) | 0.96 | 0.96 |
| list-prepend-append | baseline | 6652 | 78 | 2.38 | 324 | 47 | 277 | 2.09 | 1.23 | 0.63 (78) | 1.11 | 1.11 |
| list-prepend-append | 01-wrappers | 6652 | 78 | 2.34 | 127 | 35 | 92 | 2.08 | 1.20 | 0.61 (78) | 1.09 | 1.09 |
| binary-trees | baseline | 6652 | 74 | 2.55 | 319 | 44 | 275 | 1.99 | 1.23 | 0.59 (74) | 1.32 | 1.32 |
| binary-trees | 01-wrappers | 6652 | 74 | 2.58 | 126 | 32 | 94 | 2.00 | 1.23 | 0.60 (74) | 1.34 | 1.34 |
| mandelbrot | baseline | 6652 | 76 | 3.09 | 330 | 46 | 284 | 2.00 | 1.19 | 0.62 (76) | 1.85 | 0.89 |
| mandelbrot | 01-wrappers | 6652 | 76 | 3.06 | 128 | 35 | 93 | 2.00 | 1.14 | 0.59 (76) | 1.81 | 0.89 |
| **sum of the 10** | baseline | | | | 3742 | 524 | 3218 | 23.34 | 14.74 | 7.16 | | |
| **sum of the 10** | 01-wrappers | | | | 1542 | 390 | 1152 | 23.16 | 14.00 | 6.81 | | |

### D3: start-up probes (lazy, median of 5 when under 10 s)

| probe | row | to main s | first output s | exit s (median) | walls | RSS kB | spec units | unused | spec CPU-s | unused CPU-s | pauses s | exit wait s | first-called | out / file digest |
|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|
| hello/run:dev | baseline | 0.029 | 0.077 | 0.091 | 0.088 0.095 0.094 0.078 0.091 | 90092 | 56 | 29 | 0.085 | 0.027 | 0.050 | 0.0000 | - | 7f83b1657ff1fc53 / - |
| hello/run:dev | 01-wrappers | 0.031 | 0.076 | 0.086 | 0.085 0.089 0.086 0.090 0.084 | 89164 | 31 | 12 | 0.077 | 0.021 | 0.045 | 0.0000 | - | 7f83b1657ff1fc53 / - |
| hello/run:opt | baseline | 0.035 | 0.172 | 0.183 | 0.176 0.184 0.183 0.186 0.178 | 96316 | 48 | 30 | 0.254 | 0.049 | 0.136 | 0.0001 | - | 7f83b1657ff1fc53 / - |
| hello/run:opt | 01-wrappers | 0.034 | 0.194 | 0.206 | 0.210 0.200 0.206 0.216 0.206 | 98036 | 26 | 12 | 0.281 | 0.070 | 0.157 | 0.0000 | - | 7f83b1657ff1fc53 / - |
| bench/list:dev | baseline | 0.983 | 1.128 | 1.158 | 1.158 1.141 1.165 1.169 1.129 | 361172 | 217 | 186 | 0.404 | 0.180 | 0.142 | 0.0048 | - | e14cb19ded684318 / - |
| bench/list:dev | 01-wrappers | 1.021 | 1.153 | 1.180 | 1.217 1.180 1.168 1.184 1.134 | 355284 | 82 | 51 | 0.376 | 0.130 | 0.131 | 0.0054 | - | e14cb19ded684318 / - |
| bench/list:opt | baseline | 1.229 | 1.689 | 1.713 | 1.711 1.766 1.711 1.721 1.713 | 429500 | 173 | 153 | 0.911 | 0.434 | 0.458 | 0.0006 | - | e14cb19ded684318 / - |
| bench/list:opt | 01-wrappers | 1.267 | 1.738 | 1.773 | 1.773 1.784 1.719 1.790 1.726 | 441520 | 43 | 24 | 0.977 | 0.414 | 0.471 | 0.0050 | - | e14cb19ded684318 / - |
| bench/ep1:dev | baseline | 1.002 | 1.670 | 1.704 | 1.728 1.756 1.692 1.704 1.681 | 553100 | 961 | 789 | 1.108 | 0.722 | 0.268 | 0.0013 | - | f4c658940ffc3ef3 / - |
| bench/ep1:dev | 01-wrappers | 0.990 | 1.683 | 1.714 | 1.714 1.717 1.675 1.714 1.736 | 573400 | 417 | 285 | 1.195 | 0.784 | 0.290 | 0.0028 | - | f4c658940ffc3ef3 / - |
| bench/ep1:opt | baseline | 1.243 | 2.356 | 2.396 | 2.366 2.396 2.406 2.367 2.421 | 647816 | 606 | 535 | 2.790 | 1.689 | 0.962 | 0.0025 | - | f4c658940ffc3ef3 / - |
| bench/ep1:opt | 01-wrappers | 1.259 | 2.340 | 2.382 | 2.377 2.350 2.392 2.382 2.383 | 643656 | 228 | 176 | 2.686 | 1.552 | 0.935 | 0.0026 | - | f4c658940ffc3ef3 / - |

### E1 / E2: the compiler's self-build under eco-run (E1 -O2, E2 -O0)

| row | run | wall s | peak RSS kB | spec units | used | unused | spec CPU-s | unused CPU-s | lazy pauses s | to main s | exit wait s | output |
|---|---|---|---|---|---|---|---|---|---|---|---|---|
| baseline | o0-1 | 147.72 | 10577340 | 37440 | 12928 | 24512 | 57.1 | 29.6 | 17.7 | 16.90 | 0.0009 | 6df292a9630215d1 |
| baseline | o2-1 | 143.02 | 10460832 | 36904 | 9276 | 27628 | 215.3 | 116.5 | 64.3 | 17.11 | 0.0008 | 6df292a9630215d1 |
| baseline | o2-2 | 143.29 | 10509032 | 36940 | 9314 | 27626 | 215.2 | 116.5 | 64.3 | 17.09 | 0.0015 | 6df292a9630215d1 |
| 01-wrappers | o0-1 | 144.59 | 10356096 | 17989 | 12759 | 5230 | 44.2 | 14.6 | 15.1 | 16.98 | 0.0026 | 6df292a9630215d1 |
| 01-wrappers | o2-1 | 136.19 | 10628312 | 17409 | 8792 | 8617 | 186.1 | 78.3 | 56.4 | 17.33 | 0.0006 | 6df292a9630215d1 |
| 01-wrappers | o2-2 | 134.16 | 10442036 | 17412 | 8800 | 8612 | 182.9 | 77.2 | 56.2 | 17.31 | 0.0004 | 6df292a9630215d1 |

### E3: the compiler under eco-run on other jobs (`make --optimize` of Bench and of Hello; unit log)

| probe | row | to main s | first output s | exit s (median) | walls | RSS kB | spec units | unused | spec CPU-s | unused CPU-s | pauses s | exit wait s | first-called | out / file digest |
|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|
| compiler/make-bench:opt | baseline | 17.150 | 26.054 | 89.011 | 89.011 | 3857056 | 35990 | 27447 | 208.350 | 118.272 | 67.920 | 0.0002 | 13867 | a0761f59bd1563d6 / 88aecd0ab76abc62 |
| compiler/make-bench:opt | 01-wrappers | 17.267 | 24.969 | 82.129 | 82.129 | 3731936 | 16944 | 8847 | 180.459 | 81.642 | 60.909 | 0.0320 | 13867 | 9850f52598d35a14 / 88aecd0ab76abc62 |
| compiler/make-hello:opt | baseline | 16.900 | 25.804 | 67.252 | 67.252 | 3163032 | 26188 | 20818 | 147.919 | 87.890 | 49.881 | 0.0007 | 9036 | b987044d7c772f86 / 9a692642a8359eb4 |
| compiler/make-hello:opt | 01-wrappers | 17.589 | 25.111 | 63.277 | 63.277 | 3139224 | 13816 | 8621 | 135.209 | 70.384 | 45.191 | 0.0056 | 9036 | 2ebbf414c8fc2c69 / 9a692642a8359eb4 |


## Reading

- It does what it claims. D2: speculated units fall 59 % (sum of 10: 3,742 -> 1,542; unused 3,218 ->
  1,152), but speculative CPU barely moves (23.34 -> 23.16 s, wasted 14.74 -> 14.00 s): wrapper units
  are tiny, so on Bench they were cheap to waste. json-long: 478 -> 311 units, 3.79 -> 3.70 CPU-s.
- E1 (held out): spec units 36.9 k -> 17.4 k, unused 27.6 k -> 8.6 k, spec CPU 215 -> 184.5 s, wasted
  116.5 -> 77.75 s (-33 %), lazy pauses 64.3 -> 56.3 s, wall 143.16 -> 135.18 s (-5.6 %): the CPU freed
  from wrappers reaches real targets sooner (targets now sit at depth 1 instead of 2 within reach 3).
  "Used" falls 9,276 -> 8,796 because called wrappers are now lowered on demand instead of held.
- E2 -O0 147.72 -> 144.59 s; E3 make-bench 89.0 -> 82.1 s (wasted 118.3 -> 81.6 CPU-s), make-hello
  67.3 -> 63.3 s. D1 overall unchanged at 1.071 (8 workloads > 1.10 against 4; spread 1.048-1.097
  against 1.049-1.100, so within the spread).
- The FAIL: hello/run:opt exit median 0.206 s (all 5 runs 0.200-0.216) against baseline 0.183 (slowest
  0.186; limit 0.192), first output 0.194 against limit 0.189. Lazy pauses 0.136 -> 0.157 s. Most
  likely cause (NOT verified: D3 rows keep no unit log): Hello calls closures within its first
  ~23 units; the baseline held their wrapper units speculatively, now each called wrapper is a
  demand pause of its own. Other D3 probes are within limits (bench/list:opt 1.773 <= 1.799).
- Under the protocol a variant that speculates called-wrapper units differently is a new method.
