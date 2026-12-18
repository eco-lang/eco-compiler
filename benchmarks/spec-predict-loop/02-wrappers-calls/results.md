# 02-wrappers-calls: 01-wrappers + the refs speculation graph follows direct calls only

Date 2026-12-17; eco-run sha256 `83c6fbcebf1445d4` (kept: `/home/dev/ecorun-keep/predloop-bin/02-wrappers-calls/eco-run`).
Folder: `step.patch`, `NOTES.md`, `results.md`, `summary.md`, `summary-dev.md`, `raw/` (plus
`raw/edge-kinds-dev.txt`, the dev-set edge-kind analysis, and `raw/hello-diag.txt`, the Hello
diagnosis). Raw: `/tmp/ecorun/predloop/02-wrappers-calls/` (stage logs
`/tmp/ecorun/predloop/02-wrappers-calls-{dev,eval}.txt`). Dev stage 23:26:58-23:35:01 (D1 start
load 1.46; D2/D3 rows 1.28-1.40). Eval stage 23:35:09-23:47:11: E1 o2-1 load 1.07, o2-2 1.31, E2
1.44, E3 make-bench 1.49, make-hello 1.47.

Rule: see `NOTES.md`. 01's transparent wrapper-only units, over a unit graph built from `Call` and
`CallMismatch` symbol-graph edges only (no `Address` edge: no closure creation, no other address
taken, no global initialiser). One decision (mismatched calls count as calls), made on Bench's
baseline unit logs before any measurement; no tuning rows. No harness change.

## Verdict: FAIL (E1 wall; D3 no regression)

(verbatim from summary.md)

- E1 wall: mean 149.91 s over 2 runs; limit 144.59 s (baseline mean 143.16 s + max(1 %, 2 x 0.19 %)): **FAIL**
- E1 wasted speculative CPU-s (ranking measure): 60.1, 59.7 (baseline 116.5, 116.5)
- E1/E2 outputs == compiler.mlir: PASS
- D1 overall 1.032 <= 1.1: **PASS**
- D3 no regression: **FAIL hello/run:dev (exit 0.102 > 0.096 or first 0.086 > 0.085); hello/run:opt (exit 0.217 > 0.192 or first 0.204 > 0.189); bench/list:opt (exit 1.815 > 1.798 or first 1.784 > 1.858); bench/ep1:opt (exit 2.648 > 2.516 or first 2.541 > 2.591)**
- D3 outputs identical: PASS
- E3 outputs identical: PASS

## Tables

### D1: jit-core short runs against AOT (26 workloads x 3 processes, median of process medians)

| row | alloc | closure | numeric | kernel | **overall** | > 1.10 | spread (min-max proc gm) | ok |
|---|---|---|---|---|---|---|---|---|
| baseline o2 | 1.079 | 1.088 | 1.050 | 1.064 | **1.071** | 4 | 1.049-1.100 | True |
| baseline p4 | 1.041 | 0.990 | 1.036 | 1.020 | **1.024** | 2 | 1.006-1.044 | True |
| baseline o0 | 1.054 | 1.038 | 1.030 | 1.051 | **1.045** | 0 | 1.028-1.071 | True |
| 02-wrappers-calls o2 | 1.038 | 1.017 | 1.037 | 1.030 | **1.032** | 4 | 1.015-1.066 | True |

### D2: speculation accounting on Bench workloads (report counters; unit-log timing)

json-long = `json=25000 --warmup 262 --runs 10` (the bound round's probe); the others `--warmup 1 --runs 5` at D1 size. spec = speculative units lowered (report), used / unused (report), CPU-s = speculative CPU / unused CPU (report), pauses = lazy pauses (report), spec end = last speculative job lowered after main, warm-up end = the same before the first long gap in first calls (log).

| workload | row | plan units | first-called | run s | spec | used | unused | spec CPU-s | wasted CPU-s | pauses s (n) | spec end s | warm-up end s |
|---|---|---|---|---|---|---|---|---|---|---|---|---|
| json-long | baseline | 6652 | 84 | 17.82 | 478 | 51 | 427 | 3.79 | 2.99 | 0.65 (84) | 16.57 | 0.78 |
| json-long | 02-wrappers-calls | 6652 | 84 | 18.12 | 96 | 34 | 62 | 1.46 | 0.65 | 0.84 (84) | 16.89 | 0.68 |
| json | baseline | 6652 | 84 | 2.25 | 341 | 52 | 289 | 1.94 | 1.13 | 0.64 (84) | 1.03 | 1.03 |
| json | 02-wrappers-calls | 6652 | 84 | 2.48 | 101 | 39 | 62 | 1.60 | 0.64 | 0.88 (84) | 1.26 | 1.26 |
| expr-parser | baseline | 6652 | 139 | 2.93 | 569 | 70 | 499 | 2.94 | 1.98 | 0.91 (139) | 1.70 | 1.70 |
| expr-parser | 02-wrappers-calls | 6652 | 139 | 3.17 | 148 | 49 | 99 | 1.82 | 0.78 | 1.20 (139) | 1.94 | 1.94 |
| word-freq | baseline | 6652 | 107 | 2.93 | 433 | 64 | 369 | 2.92 | 1.99 | 0.90 (107) | 1.69 | 1.69 |
| word-freq | 02-wrappers-calls | 6652 | 107 | 3.04 | 131 | 59 | 72 | 2.03 | 0.79 | 1.08 (107) | 1.81 | 1.81 |
| string-search-split-rope | baseline | 6652 | 87 | 2.61 | 381 | 52 | 329 | 2.71 | 1.73 | 0.82 (87) | 1.39 | 1.39 |
| string-search-split-rope | 02-wrappers-calls | 6652 | 87 | 2.66 | 95 | 34 | 61 | 1.64 | 0.70 | 0.96 (87) | 1.46 | 1.46 |
| bytes-dynamic | baseline | 6652 | 85 | 2.62 | 369 | 54 | 315 | 2.40 | 1.54 | 0.72 (85) | 1.38 | 1.38 |
| bytes-dynamic | 02-wrappers-calls | 6652 | 85 | 2.77 | 97 | 36 | 61 | 1.61 | 0.62 | 0.90 (85) | 1.52 | 1.52 |
| dict | baseline | 6652 | 77 | 2.89 | 346 | 45 | 301 | 2.34 | 1.58 | 0.70 (77) | 1.65 | 1.65 |
| dict | 02-wrappers-calls | 6652 | 77 | 2.97 | 88 | 33 | 55 | 1.45 | 0.65 | 0.83 (77) | 1.75 | 1.75 |
| hashed-spine | baseline | 6652 | 75 | 2.21 | 330 | 50 | 280 | 2.01 | 1.14 | 0.63 (75) | 0.96 | 0.96 |
| hashed-spine | 02-wrappers-calls | 6652 | 75 | 2.33 | 87 | 29 | 58 | 1.41 | 0.66 | 0.80 (75) | 1.11 | 1.11 |
| list-prepend-append | baseline | 6652 | 78 | 2.38 | 324 | 47 | 277 | 2.09 | 1.23 | 0.63 (78) | 1.11 | 1.11 |
| list-prepend-append | 02-wrappers-calls | 6652 | 78 | 2.46 | 92 | 34 | 58 | 1.45 | 0.64 | 0.81 (78) | 1.21 | 1.21 |
| binary-trees | baseline | 6652 | 74 | 2.55 | 319 | 44 | 275 | 1.99 | 1.23 | 0.59 (74) | 1.32 | 1.32 |
| binary-trees | 02-wrappers-calls | 6652 | 74 | 2.79 | 85 | 31 | 54 | 1.48 | 0.63 | 0.83 (74) | 1.52 | 1.52 |
| mandelbrot | baseline | 6652 | 76 | 3.09 | 330 | 46 | 284 | 2.00 | 1.19 | 0.62 (76) | 1.85 | 0.89 |
| mandelbrot | 02-wrappers-calls | 6652 | 76 | 3.21 | 82 | 27 | 55 | 1.33 | 0.63 | 0.76 (76) | 1.95 | 0.77 |
| **sum of the 10** | baseline | | | | 3742 | 524 | 3218 | 23.34 | 14.74 | 7.16 | | |
| **sum of the 10** | 02-wrappers-calls | | | | 1006 | 371 | 635 | 15.82 | 6.75 | 9.04 | | |

### D3: start-up probes (lazy, median of 5 when under 10 s)

| probe | row | to main s | first output s | exit s (median) | walls | RSS kB | spec units | unused | spec CPU-s | unused CPU-s | pauses s | exit wait s | first-called | out / file digest |
|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|
| hello/run:dev | baseline | 0.029 | 0.077 | 0.091 | 0.088 0.095 0.094 0.078 0.091 | 90092 | 56 | 29 | 0.085 | 0.027 | 0.050 | 0.0000 | - | 7f83b1657ff1fc53 / - |
| hello/run:dev | 02-wrappers-calls | 0.028 | 0.086 | 0.102 | 0.104 0.098 0.097 0.102 0.104 | 87880 | 22 | 2 | 0.070 | 0.002 | 0.064 | 0.0000 | - | 7f83b1657ff1fc53 / - |
| hello/run:opt | baseline | 0.035 | 0.172 | 0.183 | 0.176 0.184 0.183 0.186 0.178 | 96316 | 48 | 30 | 0.254 | 0.049 | 0.136 | 0.0001 | - | 7f83b1657ff1fc53 / - |
| hello/run:opt | 02-wrappers-calls | 0.038 | 0.204 | 0.217 | 0.205 0.235 0.217 0.216 0.241 | 94112 | 16 | 2 | 0.246 | 0.003 | 0.167 | 0.0007 | - | 7f83b1657ff1fc53 / - |
| bench/list:dev | baseline | 0.983 | 1.128 | 1.158 | 1.158 1.141 1.165 1.169 1.129 | 361172 | 217 | 186 | 0.404 | 0.180 | 0.142 | 0.0048 | - | e14cb19ded684318 / - |
| bench/list:dev | 02-wrappers-calls | 0.960 | 1.118 | 1.147 | 1.178 1.186 1.147 1.147 1.135 | 363016 | 45 | 23 | 0.264 | 0.067 | 0.158 | 0.0000 | - | e14cb19ded684318 / - |
| bench/list:opt | baseline | 1.229 | 1.689 | 1.713 | 1.711 1.766 1.711 1.721 1.713 | 429500 | 173 | 153 | 0.911 | 0.434 | 0.458 | 0.0006 | - | e14cb19ded684318 / - |
| bench/list:opt | 02-wrappers-calls | 1.245 | 1.784 | 1.815 | 1.779 1.815 1.842 1.818 1.801 | 438768 | 45 | 26 | 1.077 | 0.426 | 0.537 | 0.0006 | - | e14cb19ded684318 / - |
| bench/ep1:dev | baseline | 1.002 | 1.670 | 1.704 | 1.728 1.756 1.692 1.704 1.681 | 553100 | 961 | 789 | 1.108 | 0.722 | 0.268 | 0.0013 | - | f4c658940ffc3ef3 / - |
| bench/ep1:dev | 02-wrappers-calls | 0.992 | 1.731 | 1.776 | 1.816 1.782 1.771 1.767 1.776 | 565892 | 152 | 42 | 0.417 | 0.081 | 0.377 | 0.0000 | - | f4c658940ffc3ef3 / - |
| bench/ep1:opt | baseline | 1.243 | 2.356 | 2.396 | 2.366 2.396 2.406 2.367 2.421 | 647816 | 606 | 535 | 2.790 | 1.689 | 0.962 | 0.0025 | - | f4c658940ffc3ef3 / - |
| bench/ep1:opt | 02-wrappers-calls | 1.201 | 2.541 | 2.648 | 2.688 2.641 2.648 2.710 2.632 | 627688 | 143 | 108 | 1.621 | 0.680 | 1.282 | 0.0002 | - | f4c658940ffc3ef3 / - |

### E1 / E2: the compiler's self-build under eco-run (E1 -O2, E2 -O0)

| row | run | wall s | peak RSS kB | spec units | used | unused | spec CPU-s | unused CPU-s | lazy pauses s | to main s | exit wait s | output |
|---|---|---|---|---|---|---|---|---|---|---|---|---|
| baseline | o0-1 | 147.72 | 10577340 | 37440 | 12928 | 24512 | 57.1 | 29.6 | 17.7 | 16.90 | 0.0009 | 6df292a9630215d1 |
| baseline | o2-1 | 143.02 | 10460832 | 36904 | 9276 | 27628 | 215.3 | 116.5 | 64.3 | 17.11 | 0.0008 | 6df292a9630215d1 |
| baseline | o2-2 | 143.29 | 10509032 | 36940 | 9314 | 27626 | 215.2 | 116.5 | 64.3 | 17.09 | 0.0015 | 6df292a9630215d1 |
| 02-wrappers-calls | o0-1 | 150.85 | 10376056 | 14215 | 11866 | 2349 | 36.3 | 9.5 | 21.9 | 16.98 | 0.0100 | 6df292a9630215d1 |
| 02-wrappers-calls | o2-1 | 150.48 | 10544892 | 13889 | 7968 | 5921 | 156.4 | 60.1 | 72.4 | 17.26 | 0.0053 | 6df292a9630215d1 |
| 02-wrappers-calls | o2-2 | 149.33 | 10427740 | 13939 | 8048 | 5891 | 156.2 | 59.7 | 71.9 | 16.99 | 0.0046 | 6df292a9630215d1 |

### E3: the compiler under eco-run on other jobs (`make --optimize` of Bench and of Hello; unit log)

| probe | row | to main s | first output s | exit s (median) | walls | RSS kB | spec units | unused | spec CPU-s | unused CPU-s | pauses s | exit wait s | first-called | out / file digest |
|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|
| compiler/make-bench:opt | baseline | 17.150 | 26.054 | 89.011 | 89.011 | 3857056 | 35990 | 27447 | 208.350 | 118.272 | 67.920 | 0.0002 | 13867 | a0761f59bd1563d6 / 88aecd0ab76abc62 |
| compiler/make-bench:opt | 02-wrappers-calls | 17.091 | 28.830 | 95.784 | 95.784 | 3711884 | 13373 | 5976 | 154.009 | 63.934 | 74.964 | 0.0043 | 13867 | 9850f52598d35a14 / 88aecd0ab76abc62 |
| compiler/make-hello:opt | baseline | 16.900 | 25.804 | 67.252 | 67.252 | 3163032 | 26188 | 20818 | 147.919 | 87.890 | 49.881 | 0.0007 | 9036 | b987044d7c772f86 / 9a692642a8359eb4 |
| compiler/make-hello:opt | 02-wrappers-calls | 17.144 | 28.823 | 72.841 | 72.841 | 3495800 | 10030 | 5424 | 125.483 | 67.931 | 55.212 | 0.0106 | 9036 | 2ebbf414c8fc2c69 / 9a692642a8359eb4 |


## Against 01-wrappers (information; the verdict is against the baseline)

| measure | baseline | 01-wrappers | 02-wrappers-calls |
|---|---|---|---|
| E1 wall mean s | 143.16 | 135.18 | 149.91 |
| E1 spec units / unused | 36.9 k / 27.6 k | 17.4 k / 8.6 k | 13.9 k / 5.9 k |
| E1 spec CPU-s / wasted | 215.3 / 116.5 | 184.5 / 77.75 | 156.3 / 59.9 |
| E1 used (spec served first calls) | 9,295 | 8,796 | 8,008 |
| E1 lazy pauses s | 64.3 | 56.3 | 72.2 |
| E2 -O0 wall s | 147.72 | 144.59 | 150.85 |
| E3 make-bench wall s / wasted | 89.0 / 118.3 | 82.1 / 81.6 | 95.8 / 63.9 |
| E3 make-hello wall s / wasted | 67.3 / 87.9 | 63.3 / 70.4 | 72.8 / 67.9 |
| D1 overall | 1.071 | 1.071 | 1.032 |
| D2 sum of 10: spec / unused / wasted CPU-s / pauses s | 3,742 / 3,218 / 14.74 / 7.16 | 1,542 / 1,152 / 14.00 / 6.81 | 1,006 / 635 / 6.75 / 9.04 |
| D3 hello/run:opt exit / first s | 0.183 / 0.172 | 0.206 / 0.194 | 0.217 / 0.204 |
| D3 bench/ep1:opt exit s | 2.396 | 2.382 | 2.648 |

## Reading

- It does what it claims on speculation volume: E1 spec units 36.9 k -> 13.9 k (01: 17.4 k), wasted
  CPU 116.5 -> 59.9 s (-49 %; 01: 77.75), the lowest so far. D2: wasted 14.74 -> 6.75 CPU-s, json-long
  478 -> 96 units, 3.79 -> 1.46 CPU-s.
- But it also loses useful speculation: units served by speculation fall 9,295 -> 8,008 on E1 (01:
  8,796), lazy pauses rise 64.3 -> 72.2 s (01: 56.3) and wall rises 143.16 -> 149.91 s (+4.7 %, over the
  144.59 limit). Closure targets are now reached only after one of their wrappers is called on
  demand, i.e. at the moment the target is needed, so their lowering is a pause; on Bench 300 of
  the 6,555 address-only targets of called units were first-called (5 %, `raw/edge-kinds-dev.txt`),
  and on the compiler, a heavy user of closures (decoders, continuations), that share is evidently
  larger. E2 (+2.1 %) and E3 (make-bench +7.6 %, make-hello +8.3 % wall; spec CPU down 26 % / 15 %)
  show the same trade on the held-out jobs.
- D3 regresses on 4 of 6 probes (hello dev and opt, bench/list:opt, bench/ep1:opt; ep1:opt exit
  2.396 -> 2.648 s, pauses 0.962 -> 1.282 s): the start-up paths call closures early and their
  targets are no longer held.
- D1 improves (1.071 -> 1.032; spread 1.015-1.066 vs 1.049-1.100): with less background compilation
  the short timed runs compete less for CPU. D1 is information only beyond the 1.10 gate.
- Unverified: the share of E1's extra pauses due to closure targets (no E1 per-unit analysis taken;
  the E3 unit logs in the raw folder would allow it).

## Hello diagnosis (information for the master; not part of the verdict)

One `hello/run:opt` process per binary, D3's command plus `ECO_RUN_UNIT_LOG` (script
`/tmp/ecorun/predloop/02-wrappers-calls/scripts/hello-diag.py`, output `raw/hello-diag.txt`; load
1.34 at each start; one run each, so walls are single samples: first output ref 0.191, 01 0.192, 02
0.199 s). Hello has 65 units, 23 first-called, all before the first output but one (02).

| binary | first calls served by spec (pauses s) | demand-lowered before first output: wrapper-only (pauses s) | other (pauses s) | all pauses s | spec jobs (wrapper-only, never called) |
|---|---|---|---|---|---|
| ref | 18 (0.074) | 1 (0.003) | 4 (0.072) | 0.149 | 50 (33, 32) |
| 01 | 14 (0.079) | 7 (0.015) | 2 (0.057) | 0.151 | 26 (0, 12) |
| 02 | 13 (0.135) | 6 (0.012) | 3 (0.016) | 0.163 | 17 (0, 4) |

- The suspicion about 01 holds in kind: the reference held 6 of the 7 wrapper units Hello calls
  (`__closure_wrapper_typed_Hello_lambda_{18,21,24,30,35}`, `__closure_sat_Hello_lambda_16_n1`);
  under 01 each is a demand lowering of 1.6-3.8 ms (15 ms in all vs 3 ms). The wrapper itself is
  cheap; the rest of the gap is in which code units are held or joined (single run, noisy).
- The largest pauses are not wrappers: `Hello_main_dollar_flagsDecoder_$_1` (+6 members, unit 22)
  costs ~50-57 ms at its first call in every binary (demand in ref and 01, a joined speculative job
  in 02: it is called 2 ms after main, before speculation can finish it), and joined jobs of units
  4, 26, 27 (and 8 in 02) cost 6-35 ms each. Under 02 two code units Hello calls through closures
  (`Hello_lambda_14$cap`, `Hello_lambda_18$cap`) are demand-lowered (8.3, 6.6 ms) that ref held.
