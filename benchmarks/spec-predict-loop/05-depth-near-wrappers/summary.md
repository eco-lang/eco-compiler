## 05-depth-near-wrappers: summary (all)

Raw folder: `/tmp/ecorun/predloop/05-depth-near-wrappers`

### D1: jit-core short runs against AOT (26 workloads x 3 processes, median of process medians)

| row | alloc | closure | numeric | kernel | **overall** | > 1.10 | spread (min-max proc gm) | ok |
|---|---|---|---|---|---|---|---|---|
| baseline o2 | 1.079 | 1.088 | 1.050 | 1.064 | **1.071** | 4 | 1.049-1.100 | True |
| baseline p4 | 1.041 | 0.990 | 1.036 | 1.020 | **1.024** | 2 | 1.006-1.044 | True |
| baseline o0 | 1.054 | 1.038 | 1.030 | 1.051 | **1.045** | 0 | 1.028-1.071 | True |
| 05-depth-near-wrappers o2 | 1.071 | 1.096 | 1.045 | 1.059 | **1.067** | 5 | 1.043-1.089 | True |

### D2: speculation accounting on Bench workloads (report counters; unit-log timing)

json-long = `json=25000 --warmup 262 --runs 10` (the bound round's probe); the others `--warmup 1 --runs 5` at D1 size. spec = speculative units lowered (report), used / unused (report), CPU-s = speculative CPU / unused CPU (report), pauses = lazy pauses (report), spec end = last speculative job lowered after main, warm-up end = the same before the first long gap in first calls (log).

| workload | row | plan units | first-called | run s | spec | used | unused | spec CPU-s | wasted CPU-s | pauses s (n) | spec end s | warm-up end s |
|---|---|---|---|---|---|---|---|---|---|---|---|---|
| json-long | baseline | 6652 | 84 | 17.82 | 478 | 51 | 427 | 3.79 | 2.99 | 0.65 (84) | 16.57 | 0.78 |
| json-long | 05-depth-near-wrappers | 6652 | 84 | 17.90 | 449 | 55 | 394 | 3.71 | 2.83 | 0.59 (84) | 16.68 | 0.73 |
| json | baseline | 6652 | 84 | 2.25 | 341 | 52 | 289 | 1.94 | 1.13 | 0.64 (84) | 1.03 | 1.03 |
| json | 05-depth-near-wrappers | 6652 | 84 | 2.25 | 283 | 55 | 228 | 1.86 | 0.96 | 0.61 (84) | 1.00 | 1.00 |
| expr-parser | baseline | 6652 | 139 | 2.93 | 569 | 70 | 499 | 2.94 | 1.98 | 0.91 (139) | 1.70 | 1.70 |
| expr-parser | 05-depth-near-wrappers | 6652 | 139 | 2.90 | 467 | 69 | 398 | 3.13 | 1.84 | 0.90 (139) | 1.68 | 1.68 |
| word-freq | baseline | 6652 | 107 | 2.93 | 433 | 64 | 369 | 2.92 | 1.99 | 0.90 (107) | 1.69 | 1.69 |
| word-freq | 05-depth-near-wrappers | 6652 | 107 | 2.77 | 394 | 69 | 325 | 2.76 | 1.71 | 0.80 (107) | 1.54 | 1.54 |
| string-search-split-rope | baseline | 6652 | 87 | 2.61 | 381 | 52 | 329 | 2.71 | 1.73 | 0.82 (87) | 1.39 | 1.39 |
| string-search-split-rope | 05-depth-near-wrappers | 6652 | 87 | 2.58 | 340 | 61 | 279 | 2.56 | 1.25 | 0.74 (87) | 1.32 | 1.32 |
| bytes-dynamic | baseline | 6652 | 85 | 2.62 | 369 | 54 | 315 | 2.40 | 1.54 | 0.72 (85) | 1.38 | 1.38 |
| bytes-dynamic | 05-depth-near-wrappers | 6652 | 85 | 2.55 | 349 | 53 | 296 | 2.32 | 1.44 | 0.62 (85) | 1.32 | 1.32 |
| dict | baseline | 6652 | 77 | 2.89 | 346 | 45 | 301 | 2.34 | 1.58 | 0.70 (77) | 1.65 | 1.65 |
| dict | 05-depth-near-wrappers | 6652 | 77 | 2.84 | 327 | 52 | 275 | 2.51 | 1.45 | 0.65 (77) | 1.59 | 1.59 |
| hashed-spine | baseline | 6652 | 75 | 2.21 | 330 | 50 | 280 | 2.01 | 1.14 | 0.63 (75) | 0.96 | 0.96 |
| hashed-spine | 05-depth-near-wrappers | 6652 | 75 | 2.15 | 307 | 49 | 258 | 1.90 | 1.02 | 0.60 (75) | 0.94 | 0.94 |
| list-prepend-append | baseline | 6652 | 78 | 2.38 | 324 | 47 | 277 | 2.09 | 1.23 | 0.63 (78) | 1.11 | 1.11 |
| list-prepend-append | 05-depth-near-wrappers | 6652 | 78 | 2.33 | 309 | 51 | 258 | 2.05 | 0.96 | 0.59 (78) | 1.09 | 1.09 |
| binary-trees | baseline | 6652 | 74 | 2.55 | 319 | 44 | 275 | 1.99 | 1.23 | 0.59 (74) | 1.32 | 1.32 |
| binary-trees | 05-depth-near-wrappers | 6652 | 74 | 2.51 | 301 | 47 | 254 | 1.95 | 1.17 | 0.57 (74) | 1.29 | 1.29 |
| mandelbrot | baseline | 6652 | 76 | 3.09 | 330 | 46 | 284 | 2.00 | 1.19 | 0.62 (76) | 1.85 | 0.89 |
| mandelbrot | 05-depth-near-wrappers | 6652 | 76 | 3.05 | 310 | 48 | 262 | 2.10 | 1.08 | 0.57 (76) | 1.80 | 0.88 |
| **sum of the 10** | baseline | | | | 3742 | 524 | 3218 | 23.34 | 14.74 | 7.16 | | |
| **sum of the 10** | 05-depth-near-wrappers | | | | 3387 | 554 | 2833 | 23.14 | 12.88 | 6.64 | | |

### D3: start-up probes (lazy, median of 5 when under 10 s)

| probe | row | to main s | first output s | exit s (median) | walls | RSS kB | spec units | unused | spec CPU-s | unused CPU-s | pauses s | exit wait s | first-called | out / file digest |
|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|
| hello/run:dev | baseline | 0.029 | 0.077 | 0.091 | 0.088 0.095 0.094 0.078 0.091 | 90092 | 56 | 29 | 0.085 | 0.027 | 0.050 | 0.0000 | - | 7f83b1657ff1fc53 / - |
| hello/run:dev | 05-depth-near-wrappers | 0.030 | 0.073 | 0.088 | 0.091 0.086 0.086 0.088 0.090 | 88180 | 59 | 36 | 0.086 | 0.031 | 0.044 | 0.0012 | - | 7f83b1657ff1fc53 / - |
| hello/run:opt | baseline | 0.035 | 0.172 | 0.183 | 0.176 0.184 0.183 0.186 0.178 | 96316 | 48 | 30 | 0.254 | 0.049 | 0.136 | 0.0001 | - | 7f83b1657ff1fc53 / - |
| hello/run:opt | 05-depth-near-wrappers | 0.032 | 0.178 | 0.188 | 0.188 0.183 0.188 0.192 0.198 | 96384 | 35 | 17 | 0.241 | 0.029 | 0.144 | 0.0001 | - | 7f83b1657ff1fc53 / - |
| bench/list:dev | baseline | 0.983 | 1.128 | 1.158 | 1.158 1.141 1.165 1.169 1.129 | 361172 | 217 | 186 | 0.404 | 0.180 | 0.142 | 0.0048 | - | e14cb19ded684318 / - |
| bench/list:dev | 05-depth-near-wrappers | 0.976 | 1.131 | 1.155 | 1.169 1.161 1.155 1.149 1.145 | 369488 | 129 | 94 | 0.278 | 0.138 | 0.153 | 0.0004 | - | e14cb19ded684318 / - |
| bench/list:opt | baseline | 1.229 | 1.689 | 1.713 | 1.711 1.766 1.711 1.721 1.713 | 429500 | 173 | 153 | 0.911 | 0.434 | 0.458 | 0.0006 | - | e14cb19ded684318 / - |
| bench/list:opt | 05-depth-near-wrappers | 1.206 | 1.628 | 1.654 | 1.649 1.688 1.654 1.644 1.673 | 422632 | 70 | 47 | 0.834 | 0.252 | 0.419 | 0.0008 | - | e14cb19ded684318 / - |
| bench/ep1:dev | baseline | 1.002 | 1.670 | 1.704 | 1.728 1.756 1.692 1.704 1.681 | 553100 | 961 | 789 | 1.108 | 0.722 | 0.268 | 0.0013 | - | f4c658940ffc3ef3 / - |
| bench/ep1:dev | 05-depth-near-wrappers | 0.971 | 1.651 | 1.678 | 1.700 1.698 1.651 1.662 1.678 | 571932 | 615 | 442 | 0.962 | 0.617 | 0.278 | 0.0012 | - | f4c658940ffc3ef3 / - |
| bench/ep1:opt | baseline | 1.243 | 2.356 | 2.396 | 2.366 2.396 2.406 2.367 2.421 | 647816 | 606 | 535 | 2.790 | 1.689 | 0.962 | 0.0025 | - | f4c658940ffc3ef3 / - |
| bench/ep1:opt | 05-depth-near-wrappers | 1.238 | 2.343 | 2.395 | 2.395 2.340 2.409 2.442 2.386 | 637824 | 485 | 419 | 2.891 | 1.804 | 0.975 | 0.0020 | - | f4c658940ffc3ef3 / - |

### E1 / E2: the compiler's self-build under eco-run (E1 -O2, E2 -O0)

| row | run | wall s | peak RSS kB | spec units | used | unused | spec CPU-s | unused CPU-s | lazy pauses s | to main s | exit wait s | output |
|---|---|---|---|---|---|---|---|---|---|---|---|---|
| baseline | o0-1 | 147.72 | 10577340 | 37440 | 12928 | 24512 | 57.1 | 29.6 | 17.7 | 16.90 | 0.0009 | 6df292a9630215d1 |
| baseline | o2-1 | 143.02 | 10460832 | 36904 | 9276 | 27628 | 215.3 | 116.5 | 64.3 | 17.11 | 0.0008 | 6df292a9630215d1 |
| baseline | o2-2 | 143.29 | 10509032 | 36940 | 9314 | 27626 | 215.2 | 116.5 | 64.3 | 17.09 | 0.0015 | 6df292a9630215d1 |
| 05-depth-near-wrappers | o0-1 | 146.08 | 10525616 | 35000 | 12751 | 22249 | 55.5 | 28.4 | 17.2 | 16.52 | 0.0006 | 6df292a9630215d1 |
| 05-depth-near-wrappers | o2-1 | 142.09 | 10519644 | 32074 | 8591 | 23483 | 204.3 | 109.5 | 64.0 | 17.24 | 0.0017 | 6df292a9630215d1 |
| 05-depth-near-wrappers | o2-2 | 140.52 | 10469572 | 32045 | 8598 | 23447 | 202.4 | 107.3 | 63.6 | 16.77 | 0.0010 | 6df292a9630215d1 |

### E3: the compiler under eco-run on other jobs (`make --optimize` of Bench and of Hello; unit log)

| probe | row | to main s | first output s | exit s (median) | walls | RSS kB | spec units | unused | spec CPU-s | unused CPU-s | pauses s | exit wait s | first-called | out / file digest |
|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|
| compiler/make-bench:opt | baseline | 17.150 | 26.054 | 89.011 | 89.011 | 3857056 | 35990 | 27447 | 208.350 | 118.272 | 67.920 | 0.0002 | 13867 | a0761f59bd1563d6 / 88aecd0ab76abc62 |
| compiler/make-bench:opt | 05-depth-near-wrappers | 17.154 | 26.299 | 90.043 | 90.043 | 3777088 | 31264 | 23290 | 202.893 | 112.804 | 69.074 | 0.0010 | 13867 | 9850f52598d35a14 / 88aecd0ab76abc62 |
| compiler/make-hello:opt | baseline | 16.900 | 25.804 | 67.252 | 67.252 | 3163032 | 26188 | 20818 | 147.919 | 87.890 | 49.881 | 0.0007 | 9036 | b987044d7c772f86 / 9a692642a8359eb4 |
| compiler/make-hello:opt | 05-depth-near-wrappers | 16.998 | 26.289 | 66.980 | 66.980 | 3170400 | 23490 | 18400 | 147.074 | 85.227 | 49.496 | 0.0007 | 9036 | 2ebbf414c8fc2c69 / 9a692642a8359eb4 |

### Verdict checks (spec-predict-loop.md section 5)

- E1 wall: mean 141.31 s over 2 runs; limit 144.59 s (baseline mean 143.16 s + max(1 %, 2 x 0.19 %)): **PASS**
- E1 wasted speculative CPU-s (ranking measure): 109.5, 107.3 (baseline 116.5, 116.5)
- E1/E2 outputs == compiler.mlir: PASS
- D1 overall 1.067 <= 1.1: **PASS**
- D3 no regression: **PASS**
- D3 outputs identical: PASS
- E3 outputs identical: PASS

