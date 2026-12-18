## 03-wrappers-applied-cold: summary (all)

Raw folder: `/tmp/ecorun/predloop/03-wrappers-applied-cold`

### D1: jit-core short runs against AOT (26 workloads x 3 processes, median of process medians)

| row | alloc | closure | numeric | kernel | **overall** | > 1.10 | spread (min-max proc gm) | ok |
|---|---|---|---|---|---|---|---|---|
| baseline o2 | 1.079 | 1.088 | 1.050 | 1.064 | **1.071** | 4 | 1.049-1.100 | True |
| baseline p4 | 1.041 | 0.990 | 1.036 | 1.020 | **1.024** | 2 | 1.006-1.044 | True |
| baseline o0 | 1.054 | 1.038 | 1.030 | 1.051 | **1.045** | 0 | 1.028-1.071 | True |
| 03-wrappers-applied-cold o2 | 1.054 | 1.040 | 1.041 | 1.043 | **1.046** | 4 | 1.029-1.069 | True |

### D2: speculation accounting on Bench workloads (report counters; unit-log timing)

json-long = `json=25000 --warmup 262 --runs 10` (the bound round's probe); the others `--warmup 1 --runs 5` at D1 size. spec = speculative units lowered (report), used / unused (report), CPU-s = speculative CPU / unused CPU (report), pauses = lazy pauses (report), spec end = last speculative job lowered after main, warm-up end = the same before the first long gap in first calls (log).

| workload | row | plan units | first-called | run s | spec | used | unused | spec CPU-s | wasted CPU-s | pauses s (n) | spec end s | warm-up end s |
|---|---|---|---|---|---|---|---|---|---|---|---|---|
| json-long | baseline | 6652 | 84 | 17.82 | 478 | 51 | 427 | 3.79 | 2.99 | 0.65 (84) | 16.57 | 0.78 |
| json-long | 03-wrappers-applied-cold | 6652 | 84 | 17.84 | 139 | 29 | 110 | 2.21 | 1.56 | 0.89 (84) | 16.64 | 0.89 |
| json | baseline | 6652 | 84 | 2.25 | 341 | 52 | 289 | 1.94 | 1.13 | 0.64 (84) | 1.03 | 1.03 |
| json | 03-wrappers-applied-cold | 6652 | 84 | 2.47 | 140 | 30 | 110 | 2.33 | 1.56 | 0.87 (84) | 1.28 | 1.28 |
| expr-parser | baseline | 6652 | 139 | 2.93 | 569 | 70 | 499 | 2.94 | 1.98 | 0.91 (139) | 1.70 | 1.70 |
| expr-parser | 03-wrappers-applied-cold | 6652 | 139 | 3.31 | 185 | 38 | 147 | 2.36 | 1.74 | 1.37 (139) | 2.09 | 2.09 |
| word-freq | baseline | 6652 | 107 | 2.93 | 433 | 64 | 369 | 2.92 | 1.99 | 0.90 (107) | 1.69 | 1.69 |
| word-freq | 03-wrappers-applied-cold | 6652 | 107 | 3.09 | 161 | 43 | 118 | 2.50 | 1.70 | 1.12 (107) | 1.86 | 1.86 |
| string-search-split-rope | baseline | 6652 | 87 | 2.61 | 381 | 52 | 329 | 2.71 | 1.73 | 0.82 (87) | 1.39 | 1.39 |
| string-search-split-rope | 03-wrappers-applied-cold | 6652 | 87 | 2.80 | 139 | 34 | 105 | 2.31 | 1.43 | 1.00 (87) | 1.55 | 1.55 |
| bytes-dynamic | baseline | 6652 | 85 | 2.62 | 369 | 54 | 315 | 2.40 | 1.54 | 0.72 (85) | 1.38 | 1.38 |
| bytes-dynamic | 03-wrappers-applied-cold | 6652 | 85 | 2.81 | 136 | 29 | 107 | 2.39 | 1.63 | 0.91 (85) | 1.55 | 1.55 |
| dict | baseline | 6652 | 77 | 2.89 | 346 | 45 | 301 | 2.34 | 1.58 | 0.70 (77) | 1.65 | 1.65 |
| dict | 03-wrappers-applied-cold | 6652 | 77 | 3.08 | 124 | 24 | 100 | 2.27 | 1.59 | 0.94 (77) | 1.87 | 1.87 |
| hashed-spine | baseline | 6652 | 75 | 2.21 | 330 | 50 | 280 | 2.01 | 1.14 | 0.63 (75) | 0.96 | 0.96 |
| hashed-spine | 03-wrappers-applied-cold | 6652 | 75 | 2.45 | 131 | 25 | 106 | 2.39 | 1.62 | 0.88 (75) | 1.21 | 1.21 |
| list-prepend-append | baseline | 6652 | 78 | 2.38 | 324 | 47 | 277 | 2.09 | 1.23 | 0.63 (78) | 1.11 | 1.11 |
| list-prepend-append | 03-wrappers-applied-cold | 6652 | 78 | 2.56 | 133 | 27 | 106 | 2.42 | 1.70 | 0.90 (78) | 1.34 | 1.34 |
| binary-trees | baseline | 6652 | 74 | 2.55 | 319 | 44 | 275 | 1.99 | 1.23 | 0.59 (74) | 1.32 | 1.32 |
| binary-trees | 03-wrappers-applied-cold | 6652 | 74 | 2.88 | 124 | 25 | 99 | 2.18 | 1.58 | 0.89 (74) | 1.62 | 1.62 |
| mandelbrot | baseline | 6652 | 76 | 3.09 | 330 | 46 | 284 | 2.00 | 1.19 | 0.62 (76) | 1.85 | 0.89 |
| mandelbrot | 03-wrappers-applied-cold | 6652 | 76 | 3.27 | 126 | 26 | 100 | 2.19 | 1.51 | 0.84 (76) | 2.05 | 0.96 |
| **sum of the 10** | baseline | | | | 3742 | 524 | 3218 | 23.34 | 14.74 | 7.16 | | |
| **sum of the 10** | 03-wrappers-applied-cold | | | | 1399 | 301 | 1098 | 23.34 | 16.06 | 9.72 | | |

### D3: start-up probes (lazy, median of 5 when under 10 s)

| probe | row | to main s | first output s | exit s (median) | walls | RSS kB | spec units | unused | spec CPU-s | unused CPU-s | pauses s | exit wait s | first-called | out / file digest |
|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|
| hello/run:dev | baseline | 0.029 | 0.077 | 0.091 | 0.088 0.095 0.094 0.078 0.091 | 90092 | 56 | 29 | 0.085 | 0.027 | 0.050 | 0.0000 | - | 7f83b1657ff1fc53 / - |
| hello/run:dev | 03-wrappers-applied-cold | 0.029 | 0.083 | 0.099 | 0.097 0.096 0.099 0.103 0.099 | 89404 | 25 | 8 | 0.075 | 0.016 | 0.059 | 0.0000 | - | 7f83b1657ff1fc53 / - |
| hello/run:opt | baseline | 0.035 | 0.172 | 0.183 | 0.176 0.184 0.183 0.186 0.178 | 96316 | 48 | 30 | 0.254 | 0.049 | 0.136 | 0.0001 | - | 7f83b1657ff1fc53 / - |
| hello/run:opt | 03-wrappers-applied-cold | 0.032 | 0.206 | 0.220 | 0.221 0.222 0.212 0.220 0.210 | 94668 | 17 | 4 | 0.260 | 0.008 | 0.175 | 0.0012 | - | 7f83b1657ff1fc53 / - |
| bench/list:dev | baseline | 0.983 | 1.128 | 1.158 | 1.158 1.141 1.165 1.169 1.129 | 361172 | 217 | 186 | 0.404 | 0.180 | 0.142 | 0.0048 | - | e14cb19ded684318 / - |
| bench/list:dev | 03-wrappers-applied-cold | 0.997 | 1.140 | 1.171 | 1.165 1.173 1.192 1.171 1.158 | 366648 | 64 | 47 | 0.354 | 0.121 | 0.144 | 0.0052 | - | e14cb19ded684318 / - |
| bench/list:opt | baseline | 1.229 | 1.689 | 1.713 | 1.711 1.766 1.711 1.721 1.713 | 429500 | 173 | 153 | 0.911 | 0.434 | 0.458 | 0.0006 | - | e14cb19ded684318 / - |
| bench/list:opt | 03-wrappers-applied-cold | 1.215 | 1.778 | 1.809 | 1.809 1.804 1.836 1.806 1.812 | 442296 | 48 | 30 | 1.099 | 0.494 | 0.563 | 0.0013 | - | e14cb19ded684318 / - |
| bench/ep1:dev | baseline | 1.002 | 1.670 | 1.704 | 1.728 1.756 1.692 1.704 1.681 | 553100 | 961 | 789 | 1.108 | 0.722 | 0.268 | 0.0013 | - | f4c658940ffc3ef3 / - |
| bench/ep1:dev | 03-wrappers-applied-cold | 0.997 | 1.731 | 1.775 | 1.749 1.749 1.795 1.803 1.775 | 567704 | 190 | 93 | 0.551 | 0.224 | 0.378 | 0.0000 | - | f4c658940ffc3ef3 / - |
| bench/ep1:opt | baseline | 1.243 | 2.356 | 2.396 | 2.366 2.396 2.406 2.367 2.421 | 647816 | 606 | 535 | 2.790 | 1.689 | 0.962 | 0.0025 | - | f4c658940ffc3ef3 / - |
| bench/ep1:opt | 03-wrappers-applied-cold | 1.221 | 2.651 | 2.752 | 2.748 2.727 2.752 2.758 2.792 | 643560 | 190 | 147 | 2.616 | 1.631 | 1.366 | 0.0002 | - | f4c658940ffc3ef3 / - |

### E1 / E2: the compiler's self-build under eco-run (E1 -O2, E2 -O0)

| row | run | wall s | peak RSS kB | spec units | used | unused | spec CPU-s | unused CPU-s | lazy pauses s | to main s | exit wait s | output |
|---|---|---|---|---|---|---|---|---|---|---|---|---|
| baseline | o0-1 | 147.72 | 10577340 | 37440 | 12928 | 24512 | 57.1 | 29.6 | 17.7 | 16.90 | 0.0009 | 6df292a9630215d1 |
| baseline | o2-1 | 143.02 | 10460832 | 36904 | 9276 | 27628 | 215.3 | 116.5 | 64.3 | 17.11 | 0.0008 | 6df292a9630215d1 |
| baseline | o2-2 | 143.29 | 10509032 | 36940 | 9314 | 27626 | 215.2 | 116.5 | 64.3 | 17.09 | 0.0015 | 6df292a9630215d1 |
| 03-wrappers-applied-cold | o0-1 | 148.32 | 10494592 | 15292 | 12089 | 3203 | 38.2 | 11.0 | 19.6 | 16.51 | 0.0009 | 6df292a9630215d1 |
| 03-wrappers-applied-cold | o2-1 | 143.67 | 10440484 | 14907 | 8219 | 6688 | 161.6 | 64.4 | 66.3 | 16.96 | 0.0010 | 6df292a9630215d1 |
| 03-wrappers-applied-cold | o2-2 | 142.69 | 10454188 | 14884 | 8139 | 6745 | 161.4 | 64.6 | 66.5 | 16.45 | 0.0003 | 6df292a9630215d1 |

### E3: the compiler under eco-run on other jobs (`make --optimize` of Bench and of Hello; unit log)

| probe | row | to main s | first output s | exit s (median) | walls | RSS kB | spec units | unused | spec CPU-s | unused CPU-s | pauses s | exit wait s | first-called | out / file digest |
|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|
| compiler/make-bench:opt | baseline | 17.150 | 26.054 | 89.011 | 89.011 | 3857056 | 35990 | 27447 | 208.350 | 118.272 | 67.920 | 0.0002 | 13867 | a0761f59bd1563d6 / 88aecd0ab76abc62 |
| compiler/make-bench:opt | 03-wrappers-applied-cold | 16.684 | 27.604 | 90.677 | 90.677 | 3718616 | 14633 | 6926 | 161.244 | 69.272 | 70.288 | 0.0003 | 13867 | 9850f52598d35a14 / 88aecd0ab76abc62 |
| compiler/make-hello:opt | baseline | 16.900 | 25.804 | 67.252 | 67.252 | 3163032 | 26188 | 20818 | 147.919 | 87.890 | 49.881 | 0.0007 | 9036 | b987044d7c772f86 / 9a692642a8359eb4 |
| compiler/make-hello:opt | 03-wrappers-applied-cold | 16.929 | 27.974 | 69.890 | 69.890 | 3504464 | 11169 | 6358 | 131.758 | 71.602 | 52.490 | 0.0004 | 9036 | 2ebbf414c8fc2c69 / 9a692642a8359eb4 |

### Verdict checks (spec-predict-loop.md section 5)

- E1 wall: mean 143.18 s over 2 runs; limit 144.59 s (baseline mean 143.16 s + max(1 %, 2 x 0.19 %)): **PASS**
- E1 wasted speculative CPU-s (ranking measure): 64.4, 64.6 (baseline 116.5, 116.5)
- E1/E2 outputs == compiler.mlir: PASS
- D1 overall 1.046 <= 1.1: **PASS**
- D3 no regression: **FAIL hello/run:dev (exit 0.099 > 0.096 or first 0.083 > 0.085); hello/run:opt (exit 0.220 > 0.192 or first 0.206 > 0.189); bench/list:opt (exit 1.809 > 1.798 or first 1.778 > 1.858); bench/ep1:opt (exit 2.752 > 2.516 or first 2.651 > 2.591)**
- D3 outputs identical: PASS
- E3 outputs identical: PASS

