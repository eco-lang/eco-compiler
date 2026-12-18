# 05b-depth-near-wrappers-narrow: 05 with near wrappers only from units referring to at most 32 wrapper-only units, generic first and sat entries last

Date 2026-12-18; eco-run sha256 `5c309102603bc817` (kept: `/home/dev/ecorun-keep/predloop-bin/05b-depth-near-wrappers-narrow/eco-run`).
Folder: `step.patch` (whole change against `ref`, base 05), `NOTES.md`, `results.md`, `summary.md`, `summary-dev.md`,
`summary-eval.md`, `raw/` (plus `raw/hello-diag.txt`, `raw/closure-targets-e3.txt`, `raw/wrapper-jobs-e3.txt`,
`raw/near-wrapper-fanout-e3-info.txt`: diagnoses).
Raw: `/tmp/ecorun/predloop/05b-depth-near-wrappers-narrow/` (stage logs `/tmp/ecorun/predloop/05b-depth-near-wrappers-narrow-{dev,eval}.txt`).
Dev stage 01:58:19-02:04:42 (D1 start load 1.35; D3 hello/run:opt start load 1.31). Eval stage 02:04:43-02:17:41:
E1 o2-1 load 1.30, o2-2 1.39, E2 1.40, E3 make-bench 1.40, make-hello 1.37.

Rule (see `NOTES.md`): 05, but a published unit (or seed) offers its near wrappers only if it refers directly to at most
`kSpeculationNearWrapperLimit` = 32 wrapper-only units (a unit with more is a table of closures: its wrappers stay
transparent); within an anchor and depth the queue takes generic-entry wrapper-only units first (rank 2), then every unit
that is not wrapper-only (1), then saturated-call-entry wrapper-only units (0). Chosen on the development set
only: rows `05b-depth-near-wrappers-narrow-tune1` (K 32, 05's order), `-tune2` (K 32, sat last: chosen), `-tune3`
(K 32, generic only); D3 and D2 legs plus one logged Hello run each (table in NOTES.md). Harness: `check_id` refused
the `05b-` id; fixed in `spec-predict-common.sh` before any row (9a). Smoke: Unit 53/53, Jit 91/91, run-eco-run-tests
129 cases 0 failed; new and changed tests seen failing first (`/tmp/ecorun/predloop/05b-depth-near-wrappers-narrow/failfirst-{jit,rank}.txt`).

## Verdict: PASS

(verbatim from summary.md)

- E1 wall: mean 139.43 s over 2 runs; limit 144.59 s (baseline mean 143.16 s + max(1 %, 2 x 0.19 %)): **PASS**
- E1 wasted speculative CPU-s (ranking measure): 101.8, 100.7 (baseline 116.5, 116.5)
- E1/E2 outputs == compiler.mlir: PASS
- D1 overall 1.061 <= 1.1: **PASS**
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


## Against 01-05 (information; the verdict is against the baseline)

| measure | baseline | 01 | 02 | 03 | 04-wrappers-depth | 05-depth-near-wrappers | 05b-depth-near-wrappers-narrow |
|---|---|---|---|---|---|---|---|
| E1 wall mean s | 143.16 | 135.18 | 149.91 | 143.18 | 137.98 | 141.31 | 139.43 |
| E1 spec units / unused | 36.9 k / 27.6 k | 17.4 k / 8.6 k | 13.9 k / 5.9 k | 14.9 k / 6.7 k | 16.1 k / 7.6 k | 32.1 k / 23.5 k | 29.4 k / 20.9 k |
| E1 spec CPU-s / wasted | 215.3 / 116.5 | 184.5 / 77.75 | 156.3 / 59.9 | 161.5 / 64.5 | 174.9 / 70.5 | 203.4 / 108.4 | 197.9 / 101.3 |
| E1 lazy pauses s | 64.3 | 56.3 | 72.2 | 66.4 | 60.1 | 63.8 | 62.0 |
| E2 -O0 wall s | 147.72 | 144.59 | 150.85 | 148.32 | 145.72 | 146.08 | 146.48 |
| E3 make-bench wall s / wasted | 89.0 / 118.3 | 82.1 / 81.6 | 95.8 / 63.9 | 90.7 / 69.3 | 85.7 / 74.6 | 90.0 / 112.8 | 88.7 / 107.1 |
| E3 make-hello wall s / wasted | 67.3 / 87.9 | 63.3 / 70.4 | 72.8 / 67.9 | 69.9 / 71.6 | 62.9 / 64.1 | 67.0 / 85.2 | 64.9 / 77.6 |
| D1 overall | 1.071 | 1.071 | 1.032 | 1.046 | 1.052 | 1.067 | 1.061 |
| D2 sum of 10: spec / unused / wasted / pauses | 3,742 / 3,218 / 14.74 / 7.16 | 1,542 / 1,152 / 14.00 / 6.81 | 1,006 / 635 / 6.75 / 9.04 | 1,399 / 1,098 / 16.06 / 9.72 | 1,421 / 1,049 / 13.60 / 6.79 | 3,387 / 2,833 / 12.88 / 6.64 | 2,350 / 1,831 / 14.05 / 6.80 |
| D3 hello/run:opt exit / first s (limit 0.192 / 0.189) | 0.183 / 0.172 | 0.206 / 0.194 | 0.217 / 0.204 | 0.220 / 0.206 | 0.195 / 0.183 | 0.188 / 0.178 | 0.190 / 0.180 |
| D3 bench/ep1:opt exit s | 2.396 | 2.382 | 2.648 | 2.752 | 2.363 | 2.395 | 2.364 |
| D3 probes failing | - | 1 | 4 | 4 | 1 | 0 | 0 |

## Diagnostics

Hello (`raw/hello-diag.txt`, one logged hello/run:opt run each; ref and 04 at load 1.09, 05 1.29, 05b 1.43):

| row | exit / first s | first calls served by speculation (pauses s) | demand-lowered: wrapper-only (pauses s) / other (pauses s) | all pauses s | speculative jobs / wrapper-only / never called |
|---|---|---|---|---|---|
| ref | 0.182 / 0.176 | 18 (0.066) | 1 (0.002) / 4 (0.060) | 0.129 | 50 / 33 / 32 |
| 04 | 0.192 / 0.180 | 14 (0.073) | 7 (0.015) / 2 (0.052) | 0.141 | 26 / 0 / 12 |
| 05 | 0.179 / 0.167 | 18 (0.077) | 2 (0.005) / 3 (0.051) | 0.132 | 38 / 22 / 20 |
| 05b | 0.180 / 0.170 | 18 (0.075) | 2 (0.006) / 3 (0.055) | 0.135 | 37 / 21 / 19 |

05b's two demand-lowered wrappers are 05's (`__closure_wrapper_typed_Hello_main_dollar_flagsDecoder_$_1`, called before
the graph exists, and `__closure_wrapper_typed_Hello_lambda_35$cap`, created by held `Hello_lambda_16`). Hello's largest
creator refers to 16 wrapper-only units, so the limit changes nothing for it.

E3 closure targets (`raw/closure-targets-e3.txt`; first-called closure targets by speculation / on demand, pauses):

| job | base | 01 | 02 | 03 | 04 | 05 | 05b |
|---|---|---|---|---|---|---|---|
| make-bench by speculation / on demand | 2,911 / 2,161 | 4,012 / 1,060 | 3,192 / 1,880 | 3,590 / 1,482 | 3,787 / 1,285 | 3,039 / 2,033 | 3,252 / 1,820 |
| make-bench on-demand pauses s | 20.60 | 12.21 | 16.84 | 14.06 | 13.03 | 19.63 | 18.37 |
| make-bench speculated never called | 3,636 | 4,639 | 2,237 | 3,022 | 3,642 | 3,619 | 3,623 |
| make-hello by speculation / on demand | 1,651 / 1,406 | 2,361 / 696 | 1,690 / 1,367 | 2,001 / 1,056 | 2,139 / 918 | 1,717 / 1,340 | 1,880 / 1,177 |
| make-hello on-demand pauses s | 13.31 | 7.47 | 13.05 | 10.72 | 9.62 | 13.39 | 12.21 |

Wrapper-only jobs on E3 (`raw/wrapper-jobs-e3.txt`, unit-log lowering time):

| job | row | wrapper-only spec held (CPU s) / never called (CPU s) | wrapper-only first calls on demand (pauses s) | other spec held (CPU s) / never called (CPU s) | other first calls on demand (pauses s) |
|---|---|---|---|---|---|
| make-bench | 04 | 0 / 0 | 3,127 (7.42) | 15,771 (173.4) / 7,817 (74.4) | 2,786 (36.16) |
| make-bench | 05 | 16,615 (38.7) / 15,501 (36.4) | 2,013 (4.68) | 14,649 (163.3) / 7,789 (75.8) | 3,880 (49.22) |
| make-bench | 05b | 13,752 (32.3) / 12,976 (30.6) | 2,351 (5.38) | 14,949 (165.1) / 7,797 (76.0) | 3,588 (47.44) |
| make-hello | 04 | 0 / 0 | 1,806 (4.32) | 12,410 (128.9) / 7,346 (63.9) | 2,166 (30.02) |
| make-hello | 05 | 12,501 (28.3) / 11,769 (26.7) | 1,074 (2.53) | 10,989 (118.3) / 6,631 (58.1) | 2,872 (35.62) |
| make-hello | 05b | 9,759 (21.8) / 9,227 (20.7) | 1,274 (2.96) | 11,310 (117.5) / 6,691 (56.5) | 2,611 (34.14) |

Why the limit removed so little on the compiler (`raw/near-wrapper-fanout-e3-info.txt`, make-bench unit log,
information only, read after the method was frozen and not used to choose anything): the compiler has no few large
tables of closures as Bench does. Its 17,390 near wrappers (7,034 generic, 10,356 sat) come from 13,869 creators, with
only 1,925 from creators above 32 (max 209); generic ones are called 8 % (dev 25 %), sat ones 13 % (dev 8 %): the
dev-set ratio that put sat entries last is reversed on the compiler.

## Reading

- PASSES every check: E1 139.43 s (-2.6 % vs baseline; 05 141.31, 04 137.98), D1 1.061, D3 all 6 probes, outputs
  identical. Hello opt exit 0.190 against a limit of 0.192 (first 0.180 vs 0.189): it passed, but with less margin than
  the tuning rows (0.178-0.179) or 05 (0.188). The 5 walls 0.182-0.199 are within the run-to-run spread of earlier rows.
  The logged Hello run shows the same speculation as 05 (2 demand-lowered wrappers).
- It did only part of what it was meant to do on large programs. E1 wasted 101.3 CPU-s (05 108.4, 04 70.5, baseline
  116.5): -7 CPU-s vs 05, still 31 above 04. On make-bench wrapper jobs fall from 16.6 k to 13.8 k (-17 %), not near 0.
  The limit was set from Bench's two workload tables (116, 350); the compiler's near wrappers come from many small
  creators (fan-out <= 32), which the limit keeps.
- The order change did what it claims: sat entries behind real code. Make-bench non-wrapper first calls on demand
  3,880 -> 3,588 (pauses 49.2 -> 47.4 s; 04 2,786 / 36.2), closure targets served by speculation 3,039 -> 3,252.
  E1 pauses 63.8 -> 62.0 s, wall -1.9 s vs 05. Make-hello 64.9 s (05 67.0, 04 62.9), make-bench 88.7 s.
- D2: spec 2,350 (05 3,387), used 519, wasted 14.05 CPU-s, pauses 6.80 s: between 04 and 05, as in the tuning rows.
- What would close the gap to 04 is a cut of the small creators' wrappers on the compiler (e.g. offering sat entries
  not at all, or a budget in time); the dev set cannot justify either (tune3: sat dropped costs Hello 10 ms of margin),
  and choosing one from this evaluation would make it a new method.
- Unverified: per-rank breakdown of E1's speculative units (the unit log records no rank or depth).
