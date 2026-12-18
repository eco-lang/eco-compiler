## 05b-depth-near-wrappers-narrow: summary (all)

Raw folder: `/tmp/ecorun/predloop/05b-depth-near-wrappers-narrow`

### D1: jit-core short runs against AOT (26 workloads x 3 processes, median of process medians)

| row | alloc | closure | numeric | kernel | **overall** | > 1.10 | spread (min-max proc gm) | ok |
|---|---|---|---|---|---|---|---|---|
| baseline o2 | 1.079 | 1.088 | 1.050 | 1.064 | **1.071** | 4 | 1.049-1.100 | True |
| baseline p4 | 1.041 | 0.990 | 1.036 | 1.020 | **1.024** | 2 | 1.006-1.044 | True |
| baseline o0 | 1.054 | 1.038 | 1.030 | 1.051 | **1.045** | 0 | 1.028-1.071 | True |
| 05b-depth-near-wrappers-narrow o2 | 1.060 | 1.092 | 1.045 | 1.054 | **1.061** | 5 | 1.041-1.095 | True |

### D2: speculation accounting on Bench workloads (report counters; unit-log timing)

json-long = `json=25000 --warmup 262 --runs 10` (the bound round's probe); the others `--warmup 1 --runs 5` at D1 size. spec = speculative units lowered (report), used / unused (report), CPU-s = speculative CPU / unused CPU (report), pauses = lazy pauses (report), spec end = last speculative job lowered after main, warm-up end = the same before the first long gap in first calls (log).

| workload | row | plan units | first-called | run s | spec | used | unused | spec CPU-s | wasted CPU-s | pauses s (n) | spec end s | warm-up end s |
|---|---|---|---|---|---|---|---|---|---|---|---|---|
| json-long | baseline | 6652 | 84 | 17.82 | 478 | 51 | 427 | 3.79 | 2.99 | 0.65 (84) | 16.57 | 0.78 |
| json-long | 05b-depth-near-wrappers-narrow | 6652 | 84 | 17.65 | 344 | 52 | 292 | 3.70 | 2.86 | 0.58 (84) | 16.45 | 0.74 |
| json | baseline | 6652 | 84 | 2.25 | 341 | 52 | 289 | 1.94 | 1.13 | 0.64 (84) | 1.03 | 1.03 |
| json | 05b-depth-near-wrappers-narrow | 6652 | 84 | 2.25 | 200 | 49 | 151 | 1.99 | 1.13 | 0.62 (84) | 1.04 | 1.04 |
| expr-parser | baseline | 6652 | 139 | 2.93 | 569 | 70 | 499 | 2.94 | 1.98 | 0.91 (139) | 1.70 | 1.70 |
| expr-parser | 05b-depth-near-wrappers-narrow | 6652 | 139 | 2.92 | 365 | 66 | 299 | 2.97 | 1.92 | 0.92 (139) | 1.69 | 1.69 |
| word-freq | baseline | 6652 | 107 | 2.93 | 433 | 64 | 369 | 2.92 | 1.99 | 0.90 (107) | 1.69 | 1.69 |
| word-freq | 05b-depth-near-wrappers-narrow | 6652 | 107 | 2.75 | 284 | 67 | 217 | 2.81 | 1.81 | 0.80 (107) | 1.54 | 1.54 |
| string-search-split-rope | baseline | 6652 | 87 | 2.61 | 381 | 52 | 329 | 2.71 | 1.73 | 0.82 (87) | 1.39 | 1.39 |
| string-search-split-rope | 05b-depth-near-wrappers-narrow | 6652 | 87 | 2.62 | 241 | 52 | 189 | 2.58 | 1.57 | 0.80 (87) | 1.35 | 1.35 |
| bytes-dynamic | baseline | 6652 | 85 | 2.62 | 369 | 54 | 315 | 2.40 | 1.54 | 0.72 (85) | 1.38 | 1.38 |
| bytes-dynamic | 05b-depth-near-wrappers-narrow | 6652 | 85 | 2.54 | 237 | 53 | 184 | 2.49 | 1.34 | 0.63 (85) | 1.31 | 1.31 |
| dict | baseline | 6652 | 77 | 2.89 | 346 | 45 | 301 | 2.34 | 1.58 | 0.70 (77) | 1.65 | 1.65 |
| dict | 05b-depth-near-wrappers-narrow | 6652 | 77 | 2.83 | 219 | 47 | 172 | 2.22 | 1.45 | 0.64 (77) | 1.59 | 1.59 |
| hashed-spine | baseline | 6652 | 75 | 2.21 | 330 | 50 | 280 | 2.01 | 1.14 | 0.63 (75) | 0.96 | 0.96 |
| hashed-spine | 05b-depth-near-wrappers-narrow | 6652 | 75 | 2.16 | 202 | 41 | 161 | 1.94 | 1.17 | 0.59 (75) | 0.94 | 0.94 |
| list-prepend-append | baseline | 6652 | 78 | 2.38 | 324 | 47 | 277 | 2.09 | 1.23 | 0.63 (78) | 1.11 | 1.11 |
| list-prepend-append | 05b-depth-near-wrappers-narrow | 6652 | 78 | 2.33 | 200 | 48 | 152 | 2.13 | 1.30 | 0.63 (78) | 1.10 | 1.10 |
| binary-trees | baseline | 6652 | 74 | 2.55 | 319 | 44 | 275 | 1.99 | 1.23 | 0.59 (74) | 1.32 | 1.32 |
| binary-trees | 05b-depth-near-wrappers-narrow | 6652 | 74 | 2.53 | 191 | 47 | 144 | 1.93 | 1.19 | 0.57 (74) | 1.30 | 1.30 |
| mandelbrot | baseline | 6652 | 76 | 3.09 | 330 | 46 | 284 | 2.00 | 1.19 | 0.62 (76) | 1.85 | 0.89 |
| mandelbrot | 05b-depth-near-wrappers-narrow | 6652 | 76 | 3.04 | 211 | 49 | 162 | 1.95 | 1.17 | 0.59 (76) | 1.82 | 0.88 |
| **sum of the 10** | baseline | | | | 3742 | 524 | 3218 | 23.34 | 14.74 | 7.16 | | |
| **sum of the 10** | 05b-depth-near-wrappers-narrow | | | | 2350 | 519 | 1831 | 23.01 | 14.05 | 6.80 | | |

### D3: start-up probes (lazy, median of 5 when under 10 s)

| probe | row | to main s | first output s | exit s (median) | walls | RSS kB | spec units | unused | spec CPU-s | unused CPU-s | pauses s | exit wait s | first-called | out / file digest |
|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|
| hello/run:dev | baseline | 0.029 | 0.077 | 0.091 | 0.088 0.095 0.094 0.078 0.091 | 90092 | 56 | 29 | 0.085 | 0.027 | 0.050 | 0.0000 | - | 7f83b1657ff1fc53 / - |
| hello/run:dev | 05b-depth-near-wrappers-narrow | 0.034 | 0.076 | 0.090 | 0.089 0.095 0.081 0.095 0.090 | 88964 | 59 | 35 | 0.087 | 0.026 | 0.040 | 0.0008 | - | 7f83b1657ff1fc53 / - |
| hello/run:opt | baseline | 0.035 | 0.172 | 0.183 | 0.176 0.184 0.183 0.186 0.178 | 96316 | 48 | 30 | 0.254 | 0.049 | 0.136 | 0.0001 | - | 7f83b1657ff1fc53 / - |
| hello/run:opt | 05b-depth-near-wrappers-narrow | 0.040 | 0.180 | 0.190 | 0.182 0.199 0.183 0.190 0.192 | 96760 | 35 | 17 | 0.249 | 0.031 | 0.139 | 0.0002 | - | 7f83b1657ff1fc53 / - |
| bench/list:dev | baseline | 0.983 | 1.128 | 1.158 | 1.158 1.141 1.165 1.169 1.129 | 361172 | 217 | 186 | 0.404 | 0.180 | 0.142 | 0.0048 | - | e14cb19ded684318 / - |
| bench/list:dev | 05b-depth-near-wrappers-narrow | 0.962 | 1.110 | 1.134 | 1.128 1.135 1.120 1.153 1.134 | 357404 | 111 | 78 | 0.293 | 0.147 | 0.148 | 0.0002 | - | e14cb19ded684318 / - |
| bench/list:opt | baseline | 1.229 | 1.689 | 1.713 | 1.711 1.766 1.711 1.721 1.713 | 429500 | 173 | 153 | 0.911 | 0.434 | 0.458 | 0.0006 | - | e14cb19ded684318 / - |
| bench/list:opt | 05b-depth-near-wrappers-narrow | 1.220 | 1.643 | 1.672 | 1.661 1.673 1.679 1.672 1.661 | 433120 | 47 | 26 | 0.833 | 0.253 | 0.425 | 0.0011 | - | e14cb19ded684318 / - |
| bench/ep1:dev | baseline | 1.002 | 1.670 | 1.704 | 1.728 1.756 1.692 1.704 1.681 | 553100 | 961 | 789 | 1.108 | 0.722 | 0.268 | 0.0013 | - | f4c658940ffc3ef3 / - |
| bench/ep1:dev | 05b-depth-near-wrappers-narrow | 0.957 | 1.634 | 1.662 | 1.643 1.662 1.658 1.676 1.666 | 575092 | 552 | 372 | 0.963 | 0.628 | 0.280 | 0.0005 | - | f4c658940ffc3ef3 / - |
| bench/ep1:opt | baseline | 1.243 | 2.356 | 2.396 | 2.366 2.396 2.406 2.367 2.421 | 647816 | 606 | 535 | 2.790 | 1.689 | 0.962 | 0.0025 | - | f4c658940ffc3ef3 / - |
| bench/ep1:opt | 05b-depth-near-wrappers-narrow | 1.213 | 2.316 | 2.364 | 2.352 2.359 2.364 2.388 2.408 | 649068 | 367 | 305 | 2.806 | 1.727 | 0.961 | 0.0107 | - | f4c658940ffc3ef3 / - |

### E1 / E2: the compiler's self-build under eco-run (E1 -O2, E2 -O0)

| row | run | wall s | peak RSS kB | spec units | used | unused | spec CPU-s | unused CPU-s | lazy pauses s | to main s | exit wait s | output |
|---|---|---|---|---|---|---|---|---|---|---|---|---|
| baseline | o0-1 | 147.72 | 10577340 | 37440 | 12928 | 24512 | 57.1 | 29.6 | 17.7 | 16.90 | 0.0009 | 6df292a9630215d1 |
| baseline | o2-1 | 143.02 | 10460832 | 36904 | 9276 | 27628 | 215.3 | 116.5 | 64.3 | 17.11 | 0.0008 | 6df292a9630215d1 |
| baseline | o2-2 | 143.29 | 10509032 | 36940 | 9314 | 27626 | 215.2 | 116.5 | 64.3 | 17.09 | 0.0015 | 6df292a9630215d1 |
| 05b-depth-near-wrappers-narrow | o0-1 | 146.48 | 10472720 | 32762 | 13062 | 19700 | 54.4 | 26.4 | 16.7 | 16.41 | 0.0007 | 6df292a9630215d1 |
| 05b-depth-near-wrappers-narrow | o2-1 | 139.55 | 10479452 | 29418 | 8538 | 20880 | 198.4 | 101.8 | 62.1 | 16.44 | 0.0035 | 6df292a9630215d1 |
| 05b-depth-near-wrappers-narrow | o2-2 | 139.31 | 10408328 | 29452 | 8589 | 20863 | 197.4 | 100.7 | 61.9 | 16.69 | 0.0014 | 6df292a9630215d1 |

### E3: the compiler under eco-run on other jobs (`make --optimize` of Bench and of Hello; unit log)

| probe | row | to main s | first output s | exit s (median) | walls | RSS kB | spec units | unused | spec CPU-s | unused CPU-s | pauses s | exit wait s | first-called | out / file digest |
|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|
| compiler/make-bench:opt | baseline | 17.150 | 26.054 | 89.011 | 89.011 | 3857056 | 35990 | 27447 | 208.350 | 118.272 | 67.920 | 0.0002 | 13867 | a0761f59bd1563d6 / 88aecd0ab76abc62 |
| compiler/make-bench:opt | 05b-depth-near-wrappers-narrow | 17.260 | 26.137 | 88.683 | 88.683 | 3717444 | 28701 | 20773 | 198.112 | 107.137 | 67.479 | 0.0009 | 13867 | 9850f52598d35a14 / 88aecd0ab76abc62 |
| compiler/make-hello:opt | baseline | 16.900 | 25.804 | 67.252 | 67.252 | 3163032 | 26188 | 20818 | 147.919 | 87.890 | 49.881 | 0.0007 | 9036 | b987044d7c772f86 / 9a692642a8359eb4 |
| compiler/make-hello:opt | 05b-depth-near-wrappers-narrow | 17.028 | 25.948 | 64.861 | 64.861 | 3145216 | 21069 | 15918 | 139.746 | 77.566 | 47.336 | 0.0038 | 9036 | 2ebbf414c8fc2c69 / 9a692642a8359eb4 |

### Verdict checks (spec-predict-loop.md section 5)

- E1 wall: mean 139.43 s over 2 runs; limit 144.59 s (baseline mean 143.16 s + max(1 %, 2 x 0.19 %)): **PASS**
- E1 wasted speculative CPU-s (ranking measure): 101.8, 100.7 (baseline 116.5, 116.5)
- E1/E2 outputs == compiler.mlir: PASS
- D1 overall 1.061 <= 1.1: **PASS**
- D3 no regression: **PASS**
- D3 outputs identical: PASS
- E3 outputs identical: PASS

