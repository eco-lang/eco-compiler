# 04-wrappers-depth: 01-wrappers + every reference one step from called code, direct calls only beyond

Date 2026-12-18; eco-run sha256 `d34b968d0b9c7124` (kept: `/home/dev/ecorun-keep/predloop-bin/04-wrappers-depth/eco-run`).
Folder: `step.patch`, `NOTES.md`, `results.md`, `summary.md`, `summary-dev.md`, `raw/` (plus
`raw/hello-diag.txt`: the Hello diagnosis; `raw/closure-targets-e3.txt`: closure-target units on the E3 logs).
Raw: `/tmp/ecorun/predloop/04-wrappers-depth/` (stage logs `/tmp/ecorun/predloop/04-wrappers-depth-{dev,eval}.txt`).
Dev stage 00:34:34-00:42:57 (D1 start load 0.86; D3 rows 1.33-1.40). Eval stage 00:43:04-00:55:07: E1 o2-1
load 1.41, o2-2 1.45, E2 1.35, E3 make-bench 1.48, make-hello 1.35.

Rule: see `NOTES.md`. 01's transparent wrapper-only units; a published unit (or a seed) offers what it
refers to by any reference at depth 1 (01's graph); a unit held at depth 1 or 2 offers only the units it
calls directly (`Call`/`CallMismatch`, 02's graph, wrappers contracted) one depth further, within reach 3.
A wrapper hop adds no step. No new constant; `CallMismatch` = call is 02's dev-set decision; no tuning
rows. No harness change. Smoke: Unit 52/52, Jit 88/88, run-eco-run-tests 129 cases 0 failed; the 4 new
tests seen failing first (`/tmp/ecorun/predloop/04-wrappers-depth/failfirst-{jit,unit}.txt`).

## Verdict: FAIL (D3 no regression: hello/run:opt)

(verbatim from summary.md)

- E1 wall: mean 137.98 s over 2 runs; limit 144.59 s (baseline mean 143.16 s + max(1 %, 2 x 0.19 %)): **PASS**
- E1 wasted speculative CPU-s (ranking measure): 71.1, 69.9 (baseline 116.5, 116.5)
- E1/E2 outputs == compiler.mlir: PASS
- D1 overall 1.052 <= 1.1: **PASS**
- D3 no regression: **FAIL hello/run:opt (exit 0.195 > 0.192 or first 0.183 > 0.189)**
- D3 outputs identical: PASS
- E3 outputs identical: PASS

## Tables

### D1: jit-core short runs against AOT (26 workloads x 3 processes, median of process medians)

| row | alloc | closure | numeric | kernel | **overall** | > 1.10 | spread (min-max proc gm) | ok |
|---|---|---|---|---|---|---|---|---|
| baseline o2 | 1.079 | 1.088 | 1.050 | 1.064 | **1.071** | 4 | 1.049-1.100 | True |
| baseline p4 | 1.041 | 0.990 | 1.036 | 1.020 | **1.024** | 2 | 1.006-1.044 | True |
| baseline o0 | 1.054 | 1.038 | 1.030 | 1.051 | **1.045** | 0 | 1.028-1.071 | True |
| 04-wrappers-depth o2 | 1.054 | 1.059 | 1.034 | 1.060 | **1.052** | 7 | 1.036-1.071 | True |

### D2: speculation accounting on Bench workloads (report counters; unit-log timing)

json-long = `json=25000 --warmup 262 --runs 10` (the bound round's probe); the others `--warmup 1 --runs 5` at D1 size. spec = speculative units lowered (report), used / unused (report), CPU-s = speculative CPU / unused CPU (report), pauses = lazy pauses (report), spec end = last speculative job lowered after main, warm-up end = the same before the first long gap in first calls (log).

| workload | row | plan units | first-called | run s | spec | used | unused | spec CPU-s | wasted CPU-s | pauses s (n) | spec end s | warm-up end s |
|---|---|---|---|---|---|---|---|---|---|---|---|---|
| json-long | baseline | 6652 | 84 | 17.82 | 478 | 51 | 427 | 3.79 | 2.99 | 0.65 (84) | 16.57 | 0.78 |
| json-long | 04-wrappers-depth | 6652 | 84 | 17.70 | 279 | 37 | 242 | 3.82 | 2.91 | 0.63 (84) | 16.49 | 0.76 |
| json | baseline | 6652 | 84 | 2.25 | 341 | 52 | 289 | 1.94 | 1.13 | 0.64 (84) | 1.03 | 1.03 |
| json | 04-wrappers-depth | 6652 | 84 | 2.27 | 124 | 34 | 90 | 1.96 | 1.08 | 0.64 (84) | 1.04 | 1.04 |
| expr-parser | baseline | 6652 | 139 | 2.93 | 569 | 70 | 499 | 2.94 | 1.98 | 0.91 (139) | 1.70 | 1.70 |
| expr-parser | 04-wrappers-depth | 6652 | 139 | 2.86 | 212 | 47 | 165 | 3.07 | 1.82 | 0.91 (139) | 1.65 | 1.65 |
| word-freq | baseline | 6652 | 107 | 2.93 | 433 | 64 | 369 | 2.92 | 1.99 | 0.90 (107) | 1.69 | 1.69 |
| word-freq | 04-wrappers-depth | 6652 | 107 | 2.72 | 179 | 51 | 128 | 2.68 | 1.68 | 0.81 (107) | 1.53 | 1.53 |
| string-search-split-rope | baseline | 6652 | 87 | 2.61 | 381 | 52 | 329 | 2.71 | 1.73 | 0.82 (87) | 1.39 | 1.39 |
| string-search-split-rope | 04-wrappers-depth | 6652 | 87 | 2.53 | 147 | 39 | 108 | 2.46 | 1.46 | 0.77 (87) | 1.31 | 1.31 |
| bytes-dynamic | baseline | 6652 | 85 | 2.62 | 369 | 54 | 315 | 2.40 | 1.54 | 0.72 (85) | 1.38 | 1.38 |
| bytes-dynamic | 04-wrappers-depth | 6652 | 85 | 2.60 | 143 | 38 | 105 | 2.46 | 1.50 | 0.66 (85) | 1.34 | 1.34 |
| dict | baseline | 6652 | 77 | 2.89 | 346 | 45 | 301 | 2.34 | 1.58 | 0.70 (77) | 1.65 | 1.65 |
| dict | 04-wrappers-depth | 6652 | 77 | 2.77 | 130 | 33 | 97 | 2.17 | 1.38 | 0.62 (77) | 1.54 | 1.54 |
| hashed-spine | baseline | 6652 | 75 | 2.21 | 330 | 50 | 280 | 2.01 | 1.14 | 0.63 (75) | 0.96 | 0.96 |
| hashed-spine | 04-wrappers-depth | 6652 | 75 | 2.11 | 115 | 32 | 83 | 1.91 | 1.04 | 0.58 (75) | 0.92 | 0.92 |
| list-prepend-append | baseline | 6652 | 78 | 2.38 | 324 | 47 | 277 | 2.09 | 1.23 | 0.63 (78) | 1.11 | 1.11 |
| list-prepend-append | 04-wrappers-depth | 6652 | 78 | 2.34 | 128 | 33 | 95 | 2.09 | 1.26 | 0.61 (78) | 1.14 | 1.14 |
| binary-trees | baseline | 6652 | 74 | 2.55 | 319 | 44 | 275 | 1.99 | 1.23 | 0.59 (74) | 1.32 | 1.32 |
| binary-trees | 04-wrappers-depth | 6652 | 74 | 2.54 | 119 | 32 | 87 | 1.93 | 1.17 | 0.60 (74) | 1.31 | 1.31 |
| mandelbrot | baseline | 6652 | 76 | 3.09 | 330 | 46 | 284 | 2.00 | 1.19 | 0.62 (76) | 1.85 | 0.89 |
| mandelbrot | 04-wrappers-depth | 6652 | 76 | 3.05 | 124 | 33 | 91 | 2.03 | 1.21 | 0.61 (76) | 1.83 | 0.91 |
| **sum of the 10** | baseline | | | | 3742 | 524 | 3218 | 23.34 | 14.74 | 7.16 | | |
| **sum of the 10** | 04-wrappers-depth | | | | 1421 | 372 | 1049 | 22.76 | 13.60 | 6.79 | | |

### D3: start-up probes (lazy, median of 5 when under 10 s)

| probe | row | to main s | first output s | exit s (median) | walls | RSS kB | spec units | unused | spec CPU-s | unused CPU-s | pauses s | exit wait s | first-called | out / file digest |
|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|
| hello/run:dev | baseline | 0.029 | 0.077 | 0.091 | 0.088 0.095 0.094 0.078 0.091 | 90092 | 56 | 29 | 0.085 | 0.027 | 0.050 | 0.0000 | - | 7f83b1657ff1fc53 / - |
| hello/run:dev | 04-wrappers-depth | 0.029 | 0.074 | 0.090 | 0.097 0.090 0.086 0.095 0.087 | 88732 | 30 | 11 | 0.072 | 0.011 | 0.045 | 0.0064 | - | 7f83b1657ff1fc53 / - |
| hello/run:opt | baseline | 0.035 | 0.172 | 0.183 | 0.176 0.184 0.183 0.186 0.178 | 96316 | 48 | 30 | 0.254 | 0.049 | 0.136 | 0.0001 | - | 7f83b1657ff1fc53 / - |
| hello/run:opt | 04-wrappers-depth | 0.040 | 0.183 | 0.195 | 0.184 0.195 0.197 0.197 0.183 | 95900 | 25 | 11 | 0.236 | 0.021 | 0.140 | 0.0013 | - | 7f83b1657ff1fc53 / - |
| bench/list:dev | baseline | 0.983 | 1.128 | 1.158 | 1.158 1.141 1.165 1.169 1.129 | 361172 | 217 | 186 | 0.404 | 0.180 | 0.142 | 0.0048 | - | e14cb19ded684318 / - |
| bench/list:dev | 04-wrappers-depth | 0.961 | 1.115 | 1.144 | 1.142 1.173 1.165 1.113 1.144 | 360896 | 80 | 53 | 0.286 | 0.126 | 0.153 | 0.0030 | - | e14cb19ded684318 / - |
| bench/list:opt | baseline | 1.229 | 1.689 | 1.713 | 1.711 1.766 1.711 1.721 1.713 | 429500 | 173 | 153 | 0.911 | 0.434 | 0.458 | 0.0006 | - | e14cb19ded684318 / - |
| bench/list:opt | 04-wrappers-depth | 1.208 | 1.644 | 1.678 | 1.667 1.728 1.681 1.678 1.677 | 422376 | 35 | 17 | 0.927 | 0.290 | 0.432 | 0.0123 | - | e14cb19ded684318 / - |
| bench/ep1:dev | baseline | 1.002 | 1.670 | 1.704 | 1.728 1.756 1.692 1.704 1.681 | 553100 | 961 | 789 | 1.108 | 0.722 | 0.268 | 0.0013 | - | f4c658940ffc3ef3 / - |
| bench/ep1:dev | 04-wrappers-depth | 0.962 | 1.622 | 1.658 | 1.613 1.634 1.696 1.658 1.695 | 560660 | 446 | 317 | 1.078 | 0.665 | 0.282 | 0.0058 | - | f4c658940ffc3ef3 / - |
| bench/ep1:opt | baseline | 1.243 | 2.356 | 2.396 | 2.366 2.396 2.406 2.367 2.421 | 647816 | 606 | 535 | 2.790 | 1.689 | 0.962 | 0.0025 | - | f4c658940ffc3ef3 / - |
| bench/ep1:opt | 04-wrappers-depth | 1.199 | 2.306 | 2.363 | 2.341 2.362 2.382 2.445 2.363 | 627068 | 213 | 168 | 2.865 | 1.754 | 0.974 | 0.0071 | - | f4c658940ffc3ef3 / - |

### E1 / E2: the compiler's self-build under eco-run (E1 -O2, E2 -O0)

| row | run | wall s | peak RSS kB | spec units | used | unused | spec CPU-s | unused CPU-s | lazy pauses s | to main s | exit wait s | output |
|---|---|---|---|---|---|---|---|---|---|---|---|---|
| baseline | o0-1 | 147.72 | 10577340 | 37440 | 12928 | 24512 | 57.1 | 29.6 | 17.7 | 16.90 | 0.0009 | 6df292a9630215d1 |
| baseline | o2-1 | 143.02 | 10460832 | 36904 | 9276 | 27628 | 215.3 | 116.5 | 64.3 | 17.11 | 0.0008 | 6df292a9630215d1 |
| baseline | o2-2 | 143.29 | 10509032 | 36940 | 9314 | 27626 | 215.2 | 116.5 | 64.3 | 17.09 | 0.0015 | 6df292a9630215d1 |
| 04-wrappers-depth | o0-1 | 145.72 | 10392400 | 16955 | 12774 | 4181 | 42.5 | 13.0 | 15.4 | 17.07 | 0.0011 | 6df292a9630215d1 |
| 04-wrappers-depth | o2-1 | 138.63 | 10452556 | 16070 | 8474 | 7596 | 175.9 | 71.1 | 60.5 | 16.95 | 0.0019 | 6df292a9630215d1 |
| 04-wrappers-depth | o2-2 | 137.33 | 10502652 | 16117 | 8494 | 7623 | 173.9 | 69.9 | 59.6 | 17.29 | 0.0009 | 6df292a9630215d1 |

### E3: the compiler under eco-run on other jobs (`make --optimize` of Bench and of Hello; unit log)

| probe | row | to main s | first output s | exit s (median) | walls | RSS kB | spec units | unused | spec CPU-s | unused CPU-s | pauses s | exit wait s | first-called | out / file digest |
|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|
| compiler/make-bench:opt | baseline | 17.150 | 26.054 | 89.011 | 89.011 | 3857056 | 35990 | 27447 | 208.350 | 118.272 | 67.920 | 0.0002 | 13867 | a0761f59bd1563d6 / 88aecd0ab76abc62 |
| compiler/make-bench:opt | 04-wrappers-depth | 17.585 | 26.665 | 85.733 | 85.733 | 3720828 | 15771 | 7817 | 173.945 | 74.577 | 64.415 | 0.0006 | 13867 | 9850f52598d35a14 / 88aecd0ab76abc62 |
| compiler/make-hello:opt | baseline | 16.900 | 25.804 | 67.252 | 67.252 | 3163032 | 26188 | 20818 | 147.919 | 87.890 | 49.881 | 0.0007 | 9036 | b987044d7c772f86 / 9a692642a8359eb4 |
| compiler/make-hello:opt | 04-wrappers-depth | 17.245 | 26.154 | 62.935 | 62.935 | 3127508 | 12410 | 7346 | 129.372 | 64.124 | 45.199 | 0.0043 | 9036 | 2ebbf414c8fc2c69 / 9a692642a8359eb4 |


## Against 01-03 (information; the verdict is against the baseline)

| measure | baseline | 01-wrappers | 02-wrappers-calls | 03-wrappers-applied-cold | 04-wrappers-depth |
|---|---|---|---|---|---|
| E1 wall mean s | 143.16 | 135.18 | 149.91 | 143.18 | 137.98 |
| E1 spec units / unused | 36.9 k / 27.6 k | 17.4 k / 8.6 k | 13.9 k / 5.9 k | 14.9 k / 6.7 k | 16.1 k / 7.6 k |
| E1 spec CPU-s / wasted | 215.3 / 116.5 | 184.5 / 77.75 | 156.3 / 59.9 | 161.5 / 64.5 | 174.9 / 70.5 |
| E1 used | 9,295 | 8,796 | 8,008 | 8,179 | 8,484 |
| E1 lazy pauses s | 64.3 | 56.3 | 72.2 | 66.4 | 60.1 |
| E2 -O0 wall s | 147.72 | 144.59 | 150.85 | 148.32 | 145.72 |
| E3 make-bench wall s / wasted | 89.0 / 118.3 | 82.1 / 81.6 | 95.8 / 63.9 | 90.7 / 69.3 | 85.7 / 74.6 |
| E3 make-hello wall s / wasted | 67.3 / 87.9 | 63.3 / 70.4 | 72.8 / 67.9 | 69.9 / 71.6 | 62.9 / 64.1 |
| D1 overall | 1.071 | 1.071 | 1.032 | 1.046 | 1.052 |
| D2 sum of 10: spec / unused / wasted / pauses | 3,742 / 3,218 / 14.74 / 7.16 | 1,542 / 1,152 / 14.00 / 6.81 | 1,006 / 635 / 6.75 / 9.04 | 1,399 / 1,098 / 16.06 / 9.72 | 1,421 / 1,049 / 13.60 / 6.79 |
| D3 hello/run:opt exit / first s | 0.183 / 0.172 | 0.206 / 0.194 | 0.217 / 0.204 | 0.220 / 0.206 | 0.195 / 0.183 |
| D3 bench/ep1:opt exit s | 2.396 | 2.382 | 2.648 | 2.752 | 2.363 |
| D3 probes failing | - | 1 | 4 | 4 | 1 (exit only) |

## Reading

- It does what it claims: E1 wasted CPU 116.5 -> 70.5 s (-39 %; 01 77.75), spec units 36.9 k -> 16.1 k,
  spec CPU 215 -> 174.9 s; used units 8,484 (01 8,796), lazy pauses 60.1 s (01 56.3), wall 137.98 s
  (-3.6 %, within the limit; 01 135.18). Dropping closures created by speculated (not called) code costs
  ~3.8 s of pauses and 2.8 s of wall against 01 for 7.25 CPU-s less waste.
- E3: make-bench 85.7 s (01 82.1, wasted 74.6 vs 81.6), make-hello 62.9 s (fastest so far; wasted 64.1).
  E2 -O0 145.72 s. D1 1.052 (spread 1.036-1.071). D2 sum: wasted 13.60 CPU-s, pauses 6.79 s (both best of
  01-04 bar 02's waste), json-long 279 units / 3.82 CPU-s.
- D3: 5 of 6 probes pass, unlike 02/03 (4 fail); bench/ep1:opt 2.363 s, bench/list:opt 1.678 s, both
  under the baseline. The FAIL is hello/run:opt exit median 0.195 s against limit 0.192 (first output
  0.183 <= 0.189 passes); runs 0.184 0.195 0.197 0.197 0.183. Hello diagnosis (raw/hello-diag.txt, one
  logged run each, load 1.09): 04's demand set equals 01's exactly (7 wrapper-only units, 15 ms of
  pauses vs 2 ms in ref; 26 speculative jobs, 12 never called) - on Hello no depth >= 2 decision
  matters; the gap is 01's (called wrappers now lowered on demand). Single logged runs: ref exit 0.182,
  04 0.192 s.
- Closure targets on E3 (raw/closure-targets-e3.txt; first-called 5,072 in make-bench): by speculation
  base 2,911 / 01 4,012 / 02 3,192 / 03 3,590 / 04 3,787; on demand 2,161 / 1,060 / 1,880 / 1,482 /
  1,285 (pauses 20.6 / 12.2 / 16.8 / 14.1 / 13.0 s). make-hello: by speculation 1,651 / 2,361 / 1,690 /
  2,001 / 2,139; on demand 1,406 / 696 / 1,367 / 1,056 / 918. 04 keeps more closure targets than 02/03
  but ~200 fewer than 01: closures created by held (not yet called) code and applied later.
- Unverified: per-depth breakdown of E1's speculated / used units (the unit log records no depth).
