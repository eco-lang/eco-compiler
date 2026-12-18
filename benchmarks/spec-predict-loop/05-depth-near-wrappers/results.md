# 05-depth-near-wrappers: 04 + the wrapper-only units a published unit refers to directly, offered at depth 1, wrappers first

Date 2026-12-18; eco-run sha256 `3ffeab1b2340aee0` (kept: `/home/dev/ecorun-keep/predloop-bin/05-depth-near-wrappers/eco-run`).
Folder: `step.patch` (whole change against `ref`, base 04), `NOTES.md`, `results.md`, `summary.md`, `summary-dev.md`,
`summary-eval.md`, `raw/` (plus `raw/hello-diag.txt`, `raw/closure-targets-e3.txt`, `raw/wrapper-jobs-e3.txt`: diagnoses).
Raw: `/tmp/ecorun/predloop/05-depth-near-wrappers/` (stage logs `/tmp/ecorun/predloop/05-depth-near-wrappers-{dev,eval}.txt`).
Dev stage 01:18:07-01:24:11 (D1 start load 1.29). Eval stage 01:24:19-01:36:41: E1 o2-1 load 1.45, o2-2 1.39, E2 1.37,
E3 make-bench 1.38, make-hello 1.43.

Rule (see `NOTES.md`): 04 unchanged, plus a published unit (first call, start-up unit) or a seed also offers, at depth 1,
the wrapper-only units it refers to directly (unit-log graph, one reference, through a closure's evaluator-descriptor
global); wrapper-only units that only held units refer to stay transparent. Within an anchor and depth the queue takes
rank 2 (wrapper-only with a generic entry), then rank 1 (saturated-call entries only), then the rest, each in id order.
Development-set tuning: `05-depth-near-wrappers-tune1` (A: id order), `-tune2` (B: wrapper-only first), `-tune3`
(C: generic wrappers, then sat wrappers, then rest); D3 and D2 legs plus one logged Hello run each; C chosen (fewest
on-demand first calls and lowest pauses on D2, 2 instead of 4 demand-lowered Hello wrappers). No harness change.
Smoke: Unit 53/53, Jit 89/89, run-eco-run-tests 129 cases 0 failed; new or changed tests seen failing first
(`/tmp/ecorun/predloop/05-depth-near-wrappers/failfirst-{jit,unit}.txt`).

## Verdict: PASS

(verbatim from summary.md)

- E1 wall: mean 141.31 s over 2 runs; limit 144.59 s (baseline mean 143.16 s + max(1 %, 2 x 0.19 %)): **PASS**
- E1 wasted speculative CPU-s (ranking measure): 109.5, 107.3 (baseline 116.5, 116.5)
- E1/E2 outputs == compiler.mlir: PASS
- D1 overall 1.067 <= 1.1: **PASS**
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


## Against 01-04 (information; the verdict is against the baseline)

| measure | baseline | 01-wrappers | 02-wrappers-calls | 03-wrappers-applied-cold | 04-wrappers-depth | 05-depth-near-wrappers |
|---|---|---|---|---|---|---|
| E1 wall mean s | 143.16 | 135.18 | 149.91 | 143.18 | 137.98 | 141.31 |
| E1 spec units / unused | 36.9 k / 27.6 k | 17.4 k / 8.6 k | 13.9 k / 5.9 k | 14.9 k / 6.7 k | 16.1 k / 7.6 k | 32.1 k / 23.5 k |
| E1 spec CPU-s / wasted | 215.3 / 116.5 | 184.5 / 77.75 | 156.3 / 59.9 | 161.5 / 64.5 | 174.9 / 70.5 | 203.4 / 108.4 |
| E1 lazy pauses s | 64.3 | 56.3 | 72.2 | 66.4 | 60.1 | 63.8 |
| E2 -O0 wall s | 147.72 | 144.59 | 150.85 | 148.32 | 145.72 | 146.08 |
| E3 make-bench wall s / wasted | 89.0 / 118.3 | 82.1 / 81.6 | 95.8 / 63.9 | 90.7 / 69.3 | 85.7 / 74.6 | 90.0 / 112.8 |
| E3 make-hello wall s / wasted | 67.3 / 87.9 | 63.3 / 70.4 | 72.8 / 67.9 | 69.9 / 71.6 | 62.9 / 64.1 | 67.0 / 85.2 |
| D1 overall | 1.071 | 1.071 | 1.032 | 1.046 | 1.052 | 1.067 |
| D2 sum of 10: spec / unused / wasted / pauses | 3,742 / 3,218 / 14.74 / 7.16 | 1,542 / 1,152 / 14.00 / 6.81 | 1,006 / 635 / 6.75 / 9.04 | 1,399 / 1,098 / 16.06 / 9.72 | 1,421 / 1,049 / 13.60 / 6.79 | 3,387 / 2,833 / 12.88 / 6.64 |
| D3 hello/run:opt exit / first s | 0.183 / 0.172 | 0.206 / 0.194 | 0.217 / 0.204 | 0.220 / 0.206 | 0.195 / 0.183 | 0.188 / 0.178 |
| D3 bench/ep1:opt exit s | 2.396 | 2.382 | 2.648 | 2.752 | 2.363 | 2.395 |
| D3 probes failing | - | 1 | 4 | 4 | 1 | 0 |

## Diagnostics

Hello (`raw/hello-diag.txt`, one logged hello/run:opt run each; ref and 04 rows from 04's diagnosis, load 1.09; 05 at load 1.29):

| row | exit / first s | first calls served by speculation (pauses s) | demand-lowered: wrapper-only (pauses s) / other (pauses s) | all pauses s | speculative jobs / wrapper-only / never called |
|---|---|---|---|---|---|
| ref | 0.182 / 0.176 | 18 (0.066) | 1 (0.002) / 4 (0.060) | 0.129 | 50 / 33 / 32 |
| 04 | 0.192 / 0.180 | 14 (0.073) | 7 (0.015) / 2 (0.052) | 0.141 | 26 / 0 / 12 |
| 05 | 0.179 / 0.167 | 18 (0.077) | 2 (0.005) / 3 (0.051) | 0.132 | 38 / 22 / 20 |

05's two demand-lowered wrappers: `__closure_wrapper_typed_Hello_main_dollar_flagsDecoder_$_1` (called 0.1 ms after
main, before the graph exists; ref lowers it on demand too) and `__closure_wrapper_typed_Hello_lambda_35$cap`, created by
`Hello_lambda_16`, which was held (so its wrappers stayed transparent) and first called at ~0.172 s, one ms before the
wrapper's call.

E3 closure targets (`raw/closure-targets-e3.txt`; first-called closure targets by speculation / on demand, pauses):

| job | base | 01 | 02 | 03 | 04 | 05 |
|---|---|---|---|---|---|---|
| make-bench by speculation / on demand | 2,911 / 2,161 | 4,012 / 1,060 | 3,192 / 1,880 | 3,590 / 1,482 | 3,787 / 1,285 | 3,039 / 2,033 |
| make-bench on-demand pauses s | 20.60 | 12.21 | 16.84 | 14.06 | 13.03 | 19.63 |
| make-bench speculated never called | 3,636 | 4,639 | 2,237 | 3,022 | 3,642 | 3,619 |
| make-hello by speculation / on demand | 1,651 / 1,406 | 2,361 / 696 | 1,690 / 1,367 | 2,001 / 1,056 | 2,139 / 918 | 1,717 / 1,340 |
| make-hello on-demand pauses s | 13.31 | 7.47 | 13.05 | 10.72 | 9.62 | 13.39 |

Wrapper-only jobs on E3 (`raw/wrapper-jobs-e3.txt`, unit-log lowering time):

| job | row | wrapper-only spec held (CPU s) / never called (CPU s) | wrapper-only first calls on demand (pauses s) | other spec held (CPU s) / never called (CPU s) | other first calls on demand (pauses s) |
|---|---|---|---|---|---|
| make-bench | 04 | 0 / 0 | 3,127 (7.42) | 15,771 (173.4) / 7,817 (74.4) | 2,786 (36.16) |
| make-bench | 05 | 16,615 (38.7) / 15,501 (36.4) | 2,013 (4.68) | 14,649 (163.3) / 7,789 (75.8) | 3,880 (49.22) |
| make-hello | 04 | 0 / 0 | 1,806 (4.32) | 12,410 (128.9) / 7,346 (63.9) | 2,166 (30.02) |
| make-hello | 05 | 12,501 (28.3) / 11,769 (26.7) | 1,074 (2.53) | 10,989 (118.3) / 6,631 (58.1) | 2,872 (35.62) |

## Reading

- It does what it claims on the development set: D3 now passes on all 6 probes (hello/run:opt exit 0.188 <= 0.192,
  first 0.178 <= 0.189); Hello's demand-lowered wrappers fall from 7 (04) to 2; D2 sum: wasted 12.88 CPU-s (lowest
  after 02), pauses 6.64 s (lowest so far), used 554 (> baseline 524).
- On the compiler the extra set is large: called code refers directly to ~16.6 k (make-bench) wrapper-only units, 93 %
  never called. E1 spec units 16.1 k (04) -> 32.1 k, wasted 70.5 -> 108.4 CPU-s (baseline 116.5: still -7 %); E3 the same
  (+36 CPU-s of wrapper jobs per make-bench, almost all wasted).
- Ranking wrappers first costs real code: on make-bench, on-demand first calls of non-wrapper units 2,786 -> 3,880 and
  their pauses 36.2 -> 49.2 s, against 2.7 s saved on wrappers; closure targets served by speculation fall back to near
  the baseline (3,039 vs 04's 3,787). E1 pauses 60.1 -> 63.8 s, wall 137.98 -> 141.31 s (within the limit, -1.3 % vs
  baseline). E3 make-bench 90.0 s is +1.2 % over the baseline and +5 % over 04; make-hello 67.0 s.
- The rank order (C) was chosen on Bench/Hello, where near wrappers are few per first call; on the compiler a single
  first call can offer hundreds of them ahead of its targets. That is the method's evaluation-set weakness; a change of
  order or a cap would be a new method.
- Unverified: per-depth/per-rank breakdown of E1's speculative units (the unit log records neither).
