# 06-best-defer-large: 05b + offers of units above 1,024 ops that the offering unit does not call on every path are taken only after its first call's other offers

Date 2026-12-18; eco-run sha256 `b99127af2daa4c22` (kept: `/home/dev/ecorun-keep/predloop-bin/06-best-defer-large/eco-run`).
Folder: `step.patch` (whole change against `ref`, base 05b), `NOTES.md`, `results.md`, `summary.md`, `summary-dev.md`,
`summary-eval.md`, `raw/` (plus `raw/large-units-diag.txt` and the scripts `sizes.py`, `largediag.py`, `tune.sh`).
Raw: `/tmp/ecorun/predloop/06-best-defer-large/` (stage logs `/tmp/ecorun/predloop/06-best-defer-large-{dev,eval}.txt`).
Dev stage 02:36:06-02:43:07 (D1 start load 1.36; D2 rows 1.30-1.43; D3 hello/run:opt 1.39). Eval stage 02:43:07-02:55:30:
E1 o2-1 load 1.47 -> 2.36, o2-2 1.43 -> 2.52 (05b: 1.30 -> 2.56, 1.39 -> 2.88), E2 1.29 -> 1.54, E3 make-bench 1.30, make-hello 1.49.

Rule (see `NOTES.md`): 05b unchanged, plus a unit's offer of a unit of more than `kSpeculationDeferOps` = 1,024 ops
(`Unit::ops`) that it does not call on every path (`certainCallees` of its members on the frozen LLVM-dialect module;
`largeUnitCalls`) is deferred: heap order anchor, not-deferred first, depth, rank, id; so a deferred unit waits for every
other offer of its first call at any depth, never for an older first call's. Threshold, the per-anchor scope and the
certain-call exemption chosen on the development set (plan size distribution plus baseline and 05b dev unit logs; the
dev set has 28 large units in Bench, none in Hello, so the threshold is justified, not tuned). One dev tuning row
`06-best-defer-large-tune1` (D3 + D2 legs, regression check of the rule as built; nothing changed after it). No harness
change. Smoke: Unit 56/56, Jit 93/93, run-eco-run-tests 129 cases 0 failed; the 4 new tests seen failing first against
stubs (`/tmp/ecorun/predloop/06-best-defer-large/failfirst-{defer,defer2,large}.txt`).

## Verdict: PASS

(verbatim from summary.md)

- E1 wall: mean 141.62 s over 2 runs; limit 144.59 s (baseline mean 143.16 s + max(1 %, 2 x 0.19 %)): **PASS**
- E1 wasted speculative CPU-s (ranking measure): 102.0, 102.5 (baseline 116.5, 116.5)
- E1/E2 outputs == compiler.mlir: PASS
- D1 overall 1.057 <= 1.1: **PASS**
- D3 no regression: **PASS**
- D3 outputs identical: PASS
- E3 outputs identical: PASS

## Tables

### D1: jit-core short runs against AOT (26 workloads x 3 processes, median of process medians)

| row | alloc | closure | numeric | kernel | **overall** | > 1.10 | spread (min-max proc gm) | ok |
|---|---|---|---|---|---|---|---|---|
| baseline o2 | 1.079 | 1.088 | 1.050 | 1.064 | **1.071** | 4 | 1.049-1.100 | True |
| baseline p4 | 1.041 | 0.990 | 1.036 | 1.020 | **1.024** | 2 | 1.006-1.044 | True |
| baseline o0 | 1.054 | 1.038 | 1.030 | 1.051 | **1.045** | 0 | 1.028-1.071 | True |
| 06-best-defer-large o2 | 1.061 | 1.058 | 1.041 | 1.062 | **1.057** | 5 | 1.040-1.091 | True |

### D2: speculation accounting on Bench workloads (report counters; unit-log timing)

json-long = `json=25000 --warmup 262 --runs 10` (the bound round's probe); the others `--warmup 1 --runs 5` at D1 size. spec = speculative units lowered (report), used / unused (report), CPU-s = speculative CPU / unused CPU (report), pauses = lazy pauses (report), spec end = last speculative job lowered after main, warm-up end = the same before the first long gap in first calls (log).

| workload | row | plan units | first-called | run s | spec | used | unused | spec CPU-s | wasted CPU-s | pauses s (n) | spec end s | warm-up end s |
|---|---|---|---|---|---|---|---|---|---|---|---|---|
| json-long | baseline | 6652 | 84 | 17.82 | 478 | 51 | 427 | 3.79 | 2.99 | 0.65 (84) | 16.57 | 0.78 |
| json-long | 06-best-defer-large | 6652 | 84 | 17.80 | 368 | 53 | 315 | 3.76 | 2.94 | 0.60 (84) | 16.57 | 0.78 |
| json | baseline | 6652 | 84 | 2.25 | 341 | 52 | 289 | 1.94 | 1.13 | 0.64 (84) | 1.03 | 1.03 |
| json | 06-best-defer-large | 6652 | 84 | 2.26 | 198 | 48 | 150 | 2.02 | 1.12 | 0.63 (84) | 1.03 | 1.03 |
| expr-parser | baseline | 6652 | 139 | 2.93 | 569 | 70 | 499 | 2.94 | 1.98 | 0.91 (139) | 1.70 | 1.70 |
| expr-parser | 06-best-defer-large | 6652 | 139 | 2.91 | 360 | 60 | 300 | 2.94 | 1.97 | 0.92 (139) | 1.69 | 1.69 |
| word-freq | baseline | 6652 | 107 | 2.93 | 433 | 64 | 369 | 2.92 | 1.99 | 0.90 (107) | 1.69 | 1.69 |
| word-freq | 06-best-defer-large | 6652 | 107 | 2.88 | 290 | 66 | 224 | 2.87 | 1.88 | 0.86 (107) | 1.61 | 1.61 |
| string-search-split-rope | baseline | 6652 | 87 | 2.61 | 381 | 52 | 329 | 2.71 | 1.73 | 0.82 (87) | 1.39 | 1.39 |
| string-search-split-rope | 06-best-defer-large | 6652 | 87 | 2.61 | 251 | 52 | 199 | 2.65 | 1.66 | 0.79 (87) | 1.38 | 1.38 |
| bytes-dynamic | baseline | 6652 | 85 | 2.62 | 369 | 54 | 315 | 2.40 | 1.54 | 0.72 (85) | 1.38 | 1.38 |
| bytes-dynamic | 06-best-defer-large | 6652 | 85 | 2.50 | 242 | 58 | 184 | 2.26 | 1.37 | 0.61 (85) | 1.28 | 1.28 |
| dict | baseline | 6652 | 77 | 2.89 | 346 | 45 | 301 | 2.34 | 1.58 | 0.70 (77) | 1.65 | 1.65 |
| dict | 06-best-defer-large | 6652 | 77 | 2.80 | 213 | 45 | 168 | 2.23 | 1.49 | 0.64 (77) | 1.57 | 1.57 |
| hashed-spine | baseline | 6652 | 75 | 2.21 | 330 | 50 | 280 | 2.01 | 1.14 | 0.63 (75) | 0.96 | 0.96 |
| hashed-spine | 06-best-defer-large | 6652 | 75 | 2.16 | 201 | 45 | 156 | 1.98 | 1.13 | 0.60 (75) | 0.94 | 0.94 |
| list-prepend-append | baseline | 6652 | 78 | 2.38 | 324 | 47 | 277 | 2.09 | 1.23 | 0.63 (78) | 1.11 | 1.11 |
| list-prepend-append | 06-best-defer-large | 6652 | 78 | 2.35 | 208 | 44 | 164 | 2.07 | 1.25 | 0.63 (78) | 1.13 | 1.13 |
| binary-trees | baseline | 6652 | 74 | 2.55 | 319 | 44 | 275 | 1.99 | 1.23 | 0.59 (74) | 1.32 | 1.32 |
| binary-trees | 06-best-defer-large | 6652 | 74 | 2.55 | 203 | 44 | 159 | 1.98 | 1.24 | 0.58 (74) | 1.32 | 1.32 |
| mandelbrot | baseline | 6652 | 76 | 3.09 | 330 | 46 | 284 | 2.00 | 1.19 | 0.62 (76) | 1.85 | 0.89 |
| mandelbrot | 06-best-defer-large | 6652 | 76 | 3.03 | 192 | 46 | 146 | 1.88 | 1.14 | 0.57 (76) | 1.80 | 0.87 |
| **sum of the 10** | baseline | | | | 3742 | 524 | 3218 | 23.34 | 14.74 | 7.16 | | |
| **sum of the 10** | 06-best-defer-large | | | | 2358 | 508 | 1850 | 22.88 | 14.25 | 6.83 | | |

### D3: start-up probes (lazy, median of 5 when under 10 s)

| probe | row | to main s | first output s | exit s (median) | walls | RSS kB | spec units | unused | spec CPU-s | unused CPU-s | pauses s | exit wait s | first-called | out / file digest |
|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|
| hello/run:dev | baseline | 0.029 | 0.077 | 0.091 | 0.088 0.095 0.094 0.078 0.091 | 90092 | 56 | 29 | 0.085 | 0.027 | 0.050 | 0.0000 | - | 7f83b1657ff1fc53 / - |
| hello/run:dev | 06-best-defer-large | 0.034 | 0.074 | 0.088 | 0.088 0.086 0.099 0.081 0.088 | 88772 | 57 | 35 | 0.083 | 0.028 | 0.042 | 0.0012 | - | 7f83b1657ff1fc53 / - |
| hello/run:opt | baseline | 0.035 | 0.172 | 0.183 | 0.176 0.184 0.183 0.186 0.178 | 96316 | 48 | 30 | 0.254 | 0.049 | 0.136 | 0.0001 | - | 7f83b1657ff1fc53 / - |
| hello/run:opt | 06-best-defer-large | 0.034 | 0.176 | 0.186 | 0.186 0.188 0.179 0.185 0.193 | 96560 | 34 | 16 | 0.250 | 0.030 | 0.140 | 0.0002 | - | 7f83b1657ff1fc53 / - |
| bench/list:dev | baseline | 0.983 | 1.128 | 1.158 | 1.158 1.141 1.165 1.169 1.129 | 361172 | 217 | 186 | 0.404 | 0.180 | 0.142 | 0.0048 | - | e14cb19ded684318 / - |
| bench/list:dev | 06-best-defer-large | 0.996 | 1.127 | 1.149 | 1.146 1.149 1.169 1.140 1.157 | 367916 | 112 | 80 | 0.337 | 0.142 | 0.127 | 0.0005 | - | e14cb19ded684318 / - |
| bench/list:opt | baseline | 1.229 | 1.689 | 1.713 | 1.711 1.766 1.711 1.721 1.713 | 429500 | 173 | 153 | 0.911 | 0.434 | 0.458 | 0.0006 | - | e14cb19ded684318 / - |
| bench/list:opt | 06-best-defer-large | 1.225 | 1.649 | 1.676 | 1.676 1.739 1.676 1.675 1.678 | 431528 | 52 | 30 | 0.823 | 0.255 | 0.421 | 0.0010 | - | e14cb19ded684318 / - |
| bench/ep1:dev | baseline | 1.002 | 1.670 | 1.704 | 1.728 1.756 1.692 1.704 1.681 | 553100 | 961 | 789 | 1.108 | 0.722 | 0.268 | 0.0013 | - | f4c658940ffc3ef3 / - |
| bench/ep1:dev | 06-best-defer-large | 0.992 | 1.656 | 1.686 | 1.662 1.686 1.673 1.697 1.696 | 556096 | 526 | 348 | 1.065 | 0.627 | 0.269 | 0.0012 | - | f4c658940ffc3ef3 / - |
| bench/ep1:opt | baseline | 1.243 | 2.356 | 2.396 | 2.366 2.396 2.406 2.367 2.421 | 647816 | 606 | 535 | 2.790 | 1.689 | 0.962 | 0.0025 | - | f4c658940ffc3ef3 / - |
| bench/ep1:opt | 06-best-defer-large | 1.235 | 2.355 | 2.406 | 2.348 2.386 2.406 2.417 2.411 | 623788 | 365 | 304 | 2.849 | 1.756 | 0.983 | 0.0087 | - | f4c658940ffc3ef3 / - |

### E1 / E2: the compiler's self-build under eco-run (E1 -O2, E2 -O0)

| row | run | wall s | peak RSS kB | spec units | used | unused | spec CPU-s | unused CPU-s | lazy pauses s | to main s | exit wait s | output |
|---|---|---|---|---|---|---|---|---|---|---|---|---|
| baseline | o0-1 | 147.72 | 10577340 | 37440 | 12928 | 24512 | 57.1 | 29.6 | 17.7 | 16.90 | 0.0009 | 6df292a9630215d1 |
| baseline | o2-1 | 143.02 | 10460832 | 36904 | 9276 | 27628 | 215.3 | 116.5 | 64.3 | 17.11 | 0.0008 | 6df292a9630215d1 |
| baseline | o2-2 | 143.29 | 10509032 | 36940 | 9314 | 27626 | 215.2 | 116.5 | 64.3 | 17.09 | 0.0015 | 6df292a9630215d1 |
| 06-best-defer-large | o0-1 | 147.42 | 10569408 | 33054 | 13304 | 19750 | 55.0 | 26.5 | 16.5 | 17.24 | 0.0019 | 6df292a9630215d1 |
| 06-best-defer-large | o2-1 | 141.97 | 10537104 | 29478 | 8644 | 20834 | 199.2 | 102.0 | 62.5 | 17.41 | 0.0003 | 6df292a9630215d1 |
| 06-best-defer-large | o2-2 | 141.26 | 10427460 | 29459 | 8637 | 20822 | 200.3 | 102.5 | 63.0 | 17.01 | 0.0030 | 6df292a9630215d1 |

### E3: the compiler under eco-run on other jobs (`make --optimize` of Bench and of Hello; unit log)

| probe | row | to main s | first output s | exit s (median) | walls | RSS kB | spec units | unused | spec CPU-s | unused CPU-s | pauses s | exit wait s | first-called | out / file digest |
|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|
| compiler/make-bench:opt | baseline | 17.150 | 26.054 | 89.011 | 89.011 | 3857056 | 35990 | 27447 | 208.350 | 118.272 | 67.920 | 0.0002 | 13867 | a0761f59bd1563d6 / 88aecd0ab76abc62 |
| compiler/make-bench:opt | 06-best-defer-large | 17.303 | 26.348 | 89.052 | 89.052 | 3767456 | 28724 | 20745 | 197.143 | 105.817 | 67.903 | 0.0003 | 13867 | 9850f52598d35a14 / 88aecd0ab76abc62 |
| compiler/make-hello:opt | baseline | 16.900 | 25.804 | 67.252 | 67.252 | 3163032 | 26188 | 20818 | 147.919 | 87.890 | 49.881 | 0.0007 | 9036 | b987044d7c772f86 / 9a692642a8359eb4 |
| compiler/make-hello:opt | 06-best-defer-large | 17.182 | 26.143 | 65.676 | 65.676 | 3148092 | 21170 | 15948 | 141.588 | 80.132 | 48.008 | 0.0052 | 9036 | 2ebbf414c8fc2c69 / 9a692642a8359eb4 |


## Against the earlier methods (information; the verdict is against the baseline)

| measure | baseline | 01 | 02 | 03 | 04 | 05 | 05b | 06-best-defer-large |
|---|---|---|---|---|---|---|---|---|
| E1 wall mean s | 143.16 | 135.18 | 149.91 | 143.18 | 137.98 | 141.31 | 139.43 | 141.62 |
| E1 spec units / unused | 36.9 k / 27.6 k | 17.4 k / 8.6 k | 13.9 k / 5.9 k | 14.9 k / 6.7 k | 16.1 k / 7.6 k | 32.1 k / 23.5 k | 29.4 k / 20.9 k | 29.5 k / 20.8 k |
| E1 spec CPU-s / wasted | 215.3 / 116.5 | 184.5 / 77.75 | 156.3 / 59.9 | 161.5 / 64.5 | 174.9 / 70.5 | 203.4 / 108.4 | 197.9 / 101.3 | 199.8 / 102.3 |
| E1 used | 9,295 | 8,796 | 8,008 | 8,179 | 8,484 | 8,595 | 8,564 | 8,641 |
| E1 lazy pauses s | 64.3 | 56.3 | 72.2 | 66.4 | 60.1 | 63.8 | 62.0 | 62.8 |
| E2 -O0 wall s | 147.72 | 144.59 | 150.85 | 148.32 | 145.72 | 146.08 | 146.48 | 147.42 |
| E3 make-bench wall s / wasted | 89.0 / 118.3 | 82.1 / 81.6 | 95.8 / 63.9 | 90.7 / 69.3 | 85.7 / 74.6 | 90.0 / 112.8 | 88.7 / 107.1 | 89.1 / 105.8 |
| E3 make-hello wall s / wasted | 67.3 / 87.9 | 63.3 / 70.4 | 72.8 / 67.9 | 69.9 / 71.6 | 62.9 / 64.1 | 67.0 / 85.2 | 64.9 / 77.6 | 65.7 / 80.1 |
| D1 overall | 1.071 | 1.071 | 1.032 | 1.046 | 1.052 | 1.067 | 1.061 | 1.057 |
| D2 sum of 10: spec / unused / wasted / pauses | 3,742 / 3,218 / 14.74 / 7.16 | 1,542 / 1,152 / 14.00 / 6.81 | 1,006 / 635 / 6.75 / 9.04 | 1,399 / 1,098 / 16.06 / 9.72 | 1,421 / 1,049 / 13.60 / 6.79 | 3,387 / 2,833 / 12.88 / 6.64 | 2,350 / 1,831 / 14.05 / 6.80 | 2,358 / 1,850 / 14.25 / 6.83 |
| D3 hello/run:opt exit / first s (limit 0.192 / 0.189) | 0.183 / 0.172 | 0.206 / 0.194 | 0.217 / 0.204 | 0.220 / 0.206 | 0.195 / 0.183 | 0.188 / 0.178 | 0.190 / 0.180 | 0.186 / 0.176 |
| D3 bench/ep1:opt exit s (limit 2.516) | 2.396 | 2.382 | 2.648 | 2.752 | 2.363 | 2.395 | 2.364 | 2.406 |
| D3 probes failing | - | 1 | 4 | 4 | 1 | 0 | 0 | 0 |

## Diagnostics (information only)

Units above 1,024 ops (`raw/large-units-diag.txt`, `largediag.py`; unit-log times: CPU = start -> lowered, pause =
request -> released). **E1 has no unit log** (the self-build rows record report counters only), so this uses E3 and D2.
The log records no offers, so "deferred then taken" cannot be told apart from "taken": a large unit's spec job in 06 may
or may not have been deferred first. "Pauses for large units first-called while deferred" are approximated by the large
units first-called on demand or joined to a running speculative job.

| job | row | plan > 1,024 | speculated (CPU s) | of them called / never (wasted CPU s) | first calls: from held / joined (pause s) / on demand (pause s) |
|---|---|---|---|---|---|
| make-bench | base | 447 | 189 (42.0) | 129 / 60 (27.8) | 102 / 27 (3.02) / 83 (10.95) |
| make-bench | 04 | 447 | 219 (45.0) | 157 / 62 (27.9) | 118 / 39 (4.72) / 55 (7.40) |
| make-bench | 05b | 447 | 214 (44.6) | 145 / 69 (29.7) | 114 / 31 (2.99) / 67 (10.12) |
| make-bench | 06 | 447 | 193 (42.4) | 132 / 61 (28.3) | 98 / 34 (2.86) / 80 (10.94) |
| make-hello | base | 447 | 165 (22.1) | 92 / 73 (12.1) | 60 / 32 (3.15) / 66 (8.74) |
| make-hello | 04 | 447 | 186 (23.8) | 107 / 79 (13.1) | 79 / 28 (2.42) / 51 (7.82) |
| make-hello | 05b | 447 | 170 (22.2) | 101 / 69 (11.4) | 74 / 27 (2.74) / 57 (7.80) |
| make-hello | 06 | 447 | 152 (21.8) | 81 / 71 (12.9) | 58 / 23 (1.84) / 77 (9.89) |
| D2 sum of 10 | 05b | 28 | 31 (2.86) | 21 / 10 (0.49) | 10 / 11 (0.37) / 10 |
| D2 sum of 10 | 06 | 28 | 20 (2.14) | 20 / 0 (0.00) | 11 / 9 (0.12) / 11 |
| json-long | 05b / 06 | 28 | 5 (0.37) / 2 (0.21) | 2 / 3 (0.16) / 2 / 0 (0.00) | 1 / 1 / 1 both |

(The E3 table for base/04/05b was first computed after the rule was fixed and before the snapshot; nothing changed after it.)

## Reading

- PASSES every check: E1 141.62 s (limit 144.59; -1.1 % vs baseline but +2.2 s vs 05b), D1 1.057, D3 all 6 (hello/run:opt
  0.186 / 0.176), outputs identical. Ranking measure: E1 wasted 102.3 CPU-s, worse than 05b (101.3, the base) by 1 %, within
  the 5 % tie band; the tie-break (E1 wall) favours 05b (139.43 s) and so does simplicity.
- On the development set it did exactly what it claims: the large units Bench lowered and never called (HashCons x2,
  SeqLargeKeys, reached through a workload table's closures) are no longer lowered (D2 large wasted 0.49 -> 0.00 CPU-s;
  json-long 0.16 -> 0); the large units Bench calls are lowered as before (parseArgs is certain-called and not deferred;
  ecoOnlyWorkloads is deferred but still starts within ms of its referrer). The total D2 waste (14.25 vs 14.05) moved by
  less than the run-to-run spread of earlier tune rows.
- On the compiler it changes little and not in the intended direction. Large-unit wasted CPU on make-bench 29.7 -> 28.3 s
  (-1.4), but make-hello 11.4 -> 12.9 s; large units served from a held object fall (114 -> 98, 74 -> 58) and on-demand
  first calls of large units rise (67 -> 80, 57 -> 77; pauses +0.8 s and +2.1 s). Deferral delays large units the compiler
  then calls, while the never-called ones are mostly still taken before the quiet stop. Likely explanation (not measured:
  the log has no queue length): the queue of each first call usually drains, so a deferred unit is reached anyway, only later. Whole-run E3 waste
  107.1 -> 105.8 (make-bench), 77.6 -> 80.1 (make-hello); walls 88.7 -> 89.1, 64.9 -> 65.7 s; E1 pauses 62.0 -> 62.8 s.
- So ordering alone cannot remove the large-unit waste (about 28 CPU-s of make-bench's 106) while the queue drains between
  first calls: the study's caveat (order changes only matter while the queue is non-empty at the quiet stop) holds on the
  compiler. Dropping or budgeting large conditional units would be a different method (and the dev set has 3 such units).
- E2 -O0 147.42 s (05b 146.48, baseline 147.72). D1 1.057 (spread 1.040-1.091).
- Unverified: which E1/E3 speculative jobs were deferred (no offer log); the builder's cost on the compiler (1.95 ms on
  Bench's plan, measured once with a temporary print, removed before the snapshot).
