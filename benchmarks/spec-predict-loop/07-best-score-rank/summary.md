## 07-best-score-rank: summary (all)

Raw folder: `/tmp/ecorun/predloop/07-best-score-rank`

### D1: jit-core short runs against AOT (26 workloads x 3 processes, median of process medians)

| row | alloc | closure | numeric | kernel | **overall** | > 1.10 | spread (min-max proc gm) | ok |
|---|---|---|---|---|---|---|---|---|
| baseline o2 | 1.079 | 1.088 | 1.050 | 1.064 | **1.071** | 4 | 1.049-1.100 | True |
| baseline p4 | 1.041 | 0.990 | 1.036 | 1.020 | **1.024** | 2 | 1.006-1.044 | True |
| baseline o0 | 1.054 | 1.038 | 1.030 | 1.051 | **1.045** | 0 | 1.028-1.071 | True |
| 07-best-score-rank o2 | 1.075 | 1.103 | 1.052 | 1.071 | **1.075** | 6 | 1.052-1.101 | True |

### D2: speculation accounting on Bench workloads (report counters; unit-log timing)

json-long = `json=25000 --warmup 262 --runs 10` (the bound round's probe); the others `--warmup 1 --runs 5` at D1 size. spec = speculative units lowered (report), used / unused (report), CPU-s = speculative CPU / unused CPU (report), pauses = lazy pauses (report), spec end = last speculative job lowered after main, warm-up end = the same before the first long gap in first calls (log).

| workload | row | plan units | first-called | run s | spec | used | unused | spec CPU-s | wasted CPU-s | pauses s (n) | spec end s | warm-up end s |
|---|---|---|---|---|---|---|---|---|---|---|---|---|
| json-long | baseline | 6652 | 84 | 17.82 | 478 | 51 | 427 | 3.79 | 2.99 | 0.65 (84) | 16.57 | 0.78 |
| json-long | 07-best-score-rank | 6652 | 84 | 17.98 | 339 | 49 | 290 | 3.87 | 3.05 | 0.61 (84) | 16.76 | 0.78 |
| json | baseline | 6652 | 84 | 2.25 | 341 | 52 | 289 | 1.94 | 1.13 | 0.64 (84) | 1.03 | 1.03 |
| json | 07-best-score-rank | 6652 | 84 | 2.25 | 204 | 49 | 155 | 1.97 | 1.14 | 0.62 (84) | 1.01 | 1.01 |
| expr-parser | baseline | 6652 | 139 | 2.93 | 569 | 70 | 499 | 2.94 | 1.98 | 0.91 (139) | 1.70 | 1.70 |
| expr-parser | 07-best-score-rank | 6652 | 139 | 2.99 | 350 | 66 | 284 | 3.15 | 2.11 | 0.97 (139) | 1.72 | 1.72 |
| word-freq | baseline | 6652 | 107 | 2.93 | 433 | 64 | 369 | 2.92 | 1.99 | 0.90 (107) | 1.69 | 1.69 |
| word-freq | 07-best-score-rank | 6652 | 107 | 2.94 | 269 | 64 | 205 | 2.80 | 1.80 | 0.84 (107) | 1.62 | 1.62 |
| string-search-split-rope | baseline | 6652 | 87 | 2.61 | 381 | 52 | 329 | 2.71 | 1.73 | 0.82 (87) | 1.39 | 1.39 |
| string-search-split-rope | 07-best-score-rank | 6652 | 87 | 2.66 | 218 | 54 | 164 | 2.71 | 1.64 | 0.82 (87) | 1.38 | 1.38 |
| bytes-dynamic | baseline | 6652 | 85 | 2.62 | 369 | 54 | 315 | 2.40 | 1.54 | 0.72 (85) | 1.38 | 1.38 |
| bytes-dynamic | 07-best-score-rank | 6652 | 85 | 2.59 | 227 | 52 | 175 | 2.33 | 1.43 | 0.64 (85) | 1.35 | 1.35 |
| dict | baseline | 6652 | 77 | 2.89 | 346 | 45 | 301 | 2.34 | 1.58 | 0.70 (77) | 1.65 | 1.65 |
| dict | 07-best-score-rank | 6652 | 77 | 2.90 | 197 | 47 | 150 | 2.33 | 1.55 | 0.67 (77) | 1.62 | 1.62 |
| hashed-spine | baseline | 6652 | 75 | 2.21 | 330 | 50 | 280 | 2.01 | 1.14 | 0.63 (75) | 0.96 | 0.96 |
| hashed-spine | 07-best-score-rank | 6652 | 75 | 2.21 | 170 | 41 | 129 | 1.96 | 1.02 | 0.61 (75) | 0.95 | 0.95 |
| list-prepend-append | baseline | 6652 | 78 | 2.38 | 324 | 47 | 277 | 2.09 | 1.23 | 0.63 (78) | 1.11 | 1.11 |
| list-prepend-append | 07-best-score-rank | 6652 | 78 | 2.36 | 182 | 43 | 139 | 2.12 | 1.21 | 0.65 (78) | 1.13 | 1.13 |
| binary-trees | baseline | 6652 | 74 | 2.55 | 319 | 44 | 275 | 1.99 | 1.23 | 0.59 (74) | 1.32 | 1.32 |
| binary-trees | 07-best-score-rank | 6652 | 74 | 2.62 | 167 | 46 | 121 | 2.13 | 1.01 | 0.60 (74) | 1.34 | 1.34 |
| mandelbrot | baseline | 6652 | 76 | 3.09 | 330 | 46 | 284 | 2.00 | 1.19 | 0.62 (76) | 1.85 | 0.89 |
| mandelbrot | 07-best-score-rank | 6652 | 76 | 3.05 | 188 | 47 | 141 | 1.98 | 1.17 | 0.59 (76) | 1.82 | 0.91 |
| **sum of the 10** | baseline | | | | 3742 | 524 | 3218 | 23.34 | 14.74 | 7.16 | | |
| **sum of the 10** | 07-best-score-rank | | | | 2172 | 509 | 1663 | 23.48 | 14.08 | 7.01 | | |

### D3: start-up probes (lazy, median of 5 when under 10 s)

| probe | row | to main s | first output s | exit s (median) | walls | RSS kB | spec units | unused | spec CPU-s | unused CPU-s | pauses s | exit wait s | first-called | out / file digest |
|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|
| hello/run:dev | baseline | 0.029 | 0.077 | 0.091 | 0.088 0.095 0.094 0.078 0.091 | 90092 | 56 | 29 | 0.085 | 0.027 | 0.050 | 0.0000 | - | 7f83b1657ff1fc53 / - |
| hello/run:dev | 07-best-score-rank | 0.029 | 0.071 | 0.086 | 0.091 0.084 0.086 0.083 0.092 | 87292 | 56 | 33 | 0.106 | 0.030 | 0.044 | 0.0010 | - | 7f83b1657ff1fc53 / - |
| hello/run:opt | baseline | 0.035 | 0.172 | 0.183 | 0.176 0.184 0.183 0.186 0.178 | 96316 | 48 | 30 | 0.254 | 0.049 | 0.136 | 0.0001 | - | 7f83b1657ff1fc53 / - |
| hello/run:opt | 07-best-score-rank | 0.034 | 0.182 | 0.192 | 0.189 0.197 0.192 0.187 0.196 | 96516 | 30 | 14 | 0.240 | 0.026 | 0.144 | 0.0005 | - | 7f83b1657ff1fc53 / - |
| bench/list:dev | baseline | 0.983 | 1.128 | 1.158 | 1.158 1.141 1.165 1.169 1.129 | 361172 | 217 | 186 | 0.404 | 0.180 | 0.142 | 0.0048 | - | e14cb19ded684318 / - |
| bench/list:dev | 07-best-score-rank | 1.015 | 1.169 | 1.196 | 1.198 1.196 1.187 1.234 1.182 | 366052 | 107 | 77 | 0.299 | 0.151 | 0.153 | 0.0003 | - | e14cb19ded684318 / - |
| bench/list:opt | baseline | 1.229 | 1.689 | 1.713 | 1.711 1.766 1.711 1.721 1.713 | 429500 | 173 | 153 | 0.911 | 0.434 | 0.458 | 0.0006 | - | e14cb19ded684318 / - |
| bench/list:opt | 07-best-score-rank | 1.246 | 1.670 | 1.707 | 1.707 1.687 1.711 1.684 1.727 | 427048 | 47 | 26 | 0.844 | 0.254 | 0.431 | 0.0008 | - | e14cb19ded684318 / - |
| bench/ep1:dev | baseline | 1.002 | 1.670 | 1.704 | 1.728 1.756 1.692 1.704 1.681 | 553100 | 961 | 789 | 1.108 | 0.722 | 0.268 | 0.0013 | - | f4c658940ffc3ef3 / - |
| bench/ep1:dev | 07-best-score-rank | 0.999 | 1.645 | 1.672 | 1.682 1.670 1.655 1.699 1.672 | 567476 | 524 | 348 | 1.022 | 0.613 | 0.257 | 0.0007 | - | f4c658940ffc3ef3 / - |
| bench/ep1:opt | baseline | 1.243 | 2.356 | 2.396 | 2.366 2.396 2.406 2.367 2.421 | 647816 | 606 | 535 | 2.790 | 1.689 | 0.962 | 0.0025 | - | f4c658940ffc3ef3 / - |
| bench/ep1:opt | 07-best-score-rank | 1.257 | 2.385 | 2.424 | 2.439 2.404 2.424 2.419 2.435 | 648924 | 354 | 294 | 2.827 | 1.805 | 0.992 | 0.0009 | - | f4c658940ffc3ef3 / - |

### E1 / E2: the compiler's self-build under eco-run (E1 -O2, E2 -O0)

| row | run | wall s | peak RSS kB | spec units | used | unused | spec CPU-s | unused CPU-s | lazy pauses s | to main s | exit wait s | output |
|---|---|---|---|---|---|---|---|---|---|---|---|---|
| baseline | o0-1 | 147.72 | 10577340 | 37440 | 12928 | 24512 | 57.1 | 29.6 | 17.7 | 16.90 | 0.0009 | 6df292a9630215d1 |
| baseline | o2-1 | 143.02 | 10460832 | 36904 | 9276 | 27628 | 215.3 | 116.5 | 64.3 | 17.11 | 0.0008 | 6df292a9630215d1 |
| baseline | o2-2 | 143.29 | 10509032 | 36940 | 9314 | 27626 | 215.2 | 116.5 | 64.3 | 17.09 | 0.0015 | 6df292a9630215d1 |
| 07-best-score-rank | o0-1 | 147.98 | 10566396 | 32622 | 12853 | 19769 | 55.0 | 26.8 | 16.7 | 17.05 | 0.0013 | 6df292a9630215d1 |
| 07-best-score-rank | o2-1 | 142.70 | 10404032 | 29345 | 8469 | 20876 | 201.3 | 103.3 | 62.7 | 17.72 | 0.0032 | 6df292a9630215d1 |
| 07-best-score-rank | o2-2 | 140.69 | 10405420 | 29424 | 8528 | 20896 | 202.6 | 104.2 | 62.6 | 17.10 | 0.0034 | 6df292a9630215d1 |

### E3: the compiler under eco-run on other jobs (`make --optimize` of Bench and of Hello; unit log)

| probe | row | to main s | first output s | exit s (median) | walls | RSS kB | spec units | unused | spec CPU-s | unused CPU-s | pauses s | exit wait s | first-called | out / file digest |
|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|
| compiler/make-bench:opt | baseline | 17.150 | 26.054 | 89.011 | 89.011 | 3857056 | 35990 | 27447 | 208.350 | 118.272 | 67.920 | 0.0002 | 13867 | a0761f59bd1563d6 / 88aecd0ab76abc62 |
| compiler/make-bench:opt | 07-best-score-rank | 17.347 | 26.450 | 89.746 | 89.746 | 3773232 | 28758 | 20808 | 200.364 | 107.896 | 68.546 | 0.0026 | 13867 | 9850f52598d35a14 / 88aecd0ab76abc62 |
| compiler/make-hello:opt | baseline | 16.900 | 25.804 | 67.252 | 67.252 | 3163032 | 26188 | 20818 | 147.919 | 87.890 | 49.881 | 0.0007 | 9036 | b987044d7c772f86 / 9a692642a8359eb4 |
| compiler/make-hello:opt | 07-best-score-rank | 17.377 | 26.374 | 65.850 | 65.850 | 3192544 | 21085 | 15956 | 141.408 | 79.756 | 47.956 | 0.0028 | 9036 | 2ebbf414c8fc2c69 / 9a692642a8359eb4 |

### Verdict checks (spec-predict-loop.md section 5)

- E1 wall: mean 141.69 s over 2 runs; limit 144.59 s (baseline mean 143.16 s + max(1 %, 2 x 0.19 %)): **PASS**
- E1 wasted speculative CPU-s (ranking measure): 103.3, 104.2 (baseline 116.5, 116.5)
- E1/E2 outputs == compiler.mlir: PASS
- D1 overall 1.075 <= 1.1: **PASS**
- D3 no regression: **FAIL hello/run:opt (exit 0.192 > 0.192 or first 0.182 > 0.189)**
- D3 outputs identical: PASS
- E3 outputs identical: PASS

