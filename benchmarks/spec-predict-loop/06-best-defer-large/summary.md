## 06-best-defer-large: summary (all)

Raw folder: `/tmp/ecorun/predloop/06-best-defer-large`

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

### Verdict checks (spec-predict-loop.md section 5)

- E1 wall: mean 141.62 s over 2 runs; limit 144.59 s (baseline mean 143.16 s + max(1 %, 2 x 0.19 %)): **PASS**
- E1 wasted speculative CPU-s (ranking measure): 102.0, 102.5 (baseline 116.5, 116.5)
- E1/E2 outputs == compiler.mlir: PASS
- D1 overall 1.057 <= 1.1: **PASS**
- D3 no regression: **PASS**
- D3 outputs identical: PASS
- E3 outputs identical: PASS

