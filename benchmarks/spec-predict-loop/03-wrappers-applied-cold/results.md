# 03-wrappers-applied-cold: 01-wrappers + follow a closure creation only where the closure is applied + drop references in crash / error arms

Date 2026-12-18; eco-run sha256 `70cede8a72fdb1b8` (kept: `/home/dev/ecorun-keep/predloop-bin/03-wrappers-applied-cold/eco-run`).
Folder: `step.patch`, `NOTES.md`, `results.md`, `summary.md`, `summary-dev.md`, `summary-eval.md`, `raw/`
(plus `raw/dev-drops.txt`: the dev-set check of the drops; `raw/hello-diag.txt`: the Hello diagnosis;
`raw/closure-targets-e3.txt`: closure-target units on the E3 logs). Raw:
`/tmp/ecorun/predloop/03-wrappers-applied-cold/` (stage logs `/tmp/ecorun/predloop/03-wrappers-applied-cold-{dev,eval}.txt`).
Dev stage 00:05:19-00:12:20 (D1 start load 0.74, max 1-min load during D1 5.33 as D1 always drives it;
D2/D3 rows 1.20-1.45). Eval stage 00:12:25-00:24:40: E1 o2-1 load 1.38, o2-2 1.46, E2 1.33, E3
make-bench 1.31, make-hello 1.48.

Rule: see `NOTES.md`. 01's transparent wrapper-only units, and the `refs` graph does not follow (a)
a closure creation whose closure is never applied (stored, returned or captured only; "applied"
includes passing it to a parameter that its function applies, to a fixpoint) nor (b) references in
`eco.case`/`scf.if` arms that crash or build an `Err`/`*Error*` value. Facts computed on the eco dialect
in `prepareLoweringModule` before the pipeline (`computeSpeculationHints`, new
`runtime/src/codegen/EcoSpeculationHints.{h,cpp}`), carried by function name to `referencedUnits`.
No constants; no tuning rows; definition choices fixed on the dev set before any row (NOTES.md).

Analysis cost (LoweringStats scope `speculation hints`, from the rows' own reports): compiler
41.2 / 45.7 / 47.4 ms in the three self-builds, 48.6 / 42.6 ms in E3; Bench 4.3 ms; Hello 0.1 ms.
Process start to guest main: E1/E2 16.45-16.96 s (baseline 16.90-17.11 s); D3 to main within
-0.014..+0.014 s of the baseline. The cost is under 0.3 % of time to main and not visible in it.

## Verdict: FAIL (D3 no regression)

(verbatim from summary.md)

- E1 wall: mean 143.18 s over 2 runs; limit 144.59 s (baseline mean 143.16 s + max(1 %, 2 x 0.19 %)): **PASS**
- E1 wasted speculative CPU-s (ranking measure): 64.4, 64.6 (baseline 116.5, 116.5)
- E1/E2 outputs == compiler.mlir: PASS
- D1 overall 1.046 <= 1.1: **PASS**
- D3 no regression: **FAIL hello/run:dev (exit 0.099 > 0.096 or first 0.083 > 0.085); hello/run:opt (exit 0.220 > 0.192 or first 0.206 > 0.189); bench/list:opt (exit 1.809 > 1.798 or first 1.778 > 1.858); bench/ep1:opt (exit 2.752 > 2.516 or first 2.651 > 2.591)**
- D3 outputs identical: PASS
- E3 outputs identical: PASS

## Tables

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


## Reading

- It does what it claims on volume, less on wall time. E1: spec units 36.9 k -> 14.9 k (01 17.4 k, 02
  13.9 k), wasted 116.5 -> 64.5 CPU-s (01 77.75, 02 59.9), spec CPU 215 -> 161.5 s; but used units fall
  9,295 -> 8,179 (01 8,796) and lazy pauses rise 64.3 -> 66.4 s (01 56.3, 02 72.2), so wall stays at the
  baseline (143.18 s, within the limit) and gives back all of 01's gain (135.18 s).
- D2 (dev): spec units 3,742 -> 1,399, but used 524 -> 301 and pauses 7.16 -> 9.72 s; wasted CPU 14.74
  -> 16.06 s (worse than baseline): units still speculated are reached later or joined in flight. The
  dev-set check of the drops (raw/dev-drops.txt) said dropped targets were first-called 1.7 % of the
  time; the loss is not those targets but the time the speculative threads now spend.
- D3 regresses on the same 4 probes as 02: hello/run:opt exit 0.220 s (01 0.206, 02 0.217);
  bench/ep1:opt 2.752 s (pauses 0.962 -> 1.366 s). Hello diagnosis (raw/hello-diag.txt, one logged
  run): 23 first calls, 15 served by speculation but with 0.151 s of pauses (waiting on jobs in flight),
  8 demand-lowered (7 wrapper-only units as in 01, plus `Hello_lambda_33$cap` as in the baseline).
- Part (b) (cold arms) has no site on the dev set; on the compiler it acts but its share of the drop
  is not separated (no per-rule E1 breakdown taken).
- E3: make-bench 89.0 -> 90.7 s (wasted 118.3 -> 69.3), make-hello 67.3 -> 69.9 s (wasted 87.9 -> 71.6):
  both slower than 01 (82.1 / 63.3). E2 -O0 148.32 s (baseline 147.72). D1 1.046 (spread 1.029-1.069).
- Closure targets on E3 (raw/closure-targets-e3.txt; units a wrapper-only unit refers to, first-called
  5,072 in make-bench): by speculation base 2,911 / 01 4,012 / 02 3,192 / 03 3,590; on demand 2,161 /
  1,060 / 1,880 / 1,482 (pauses 20.6 / 12.2 / 16.8 / 14.1 s). make-hello: by speculation 1,651 / 2,361 /
  1,690 / 2,001; on demand 1,406 / 696 / 1,367 / 1,056. 03 sits between 01 and 02: the "applied" test
  keeps most of what 02 lost but still drops closures the compiler applies later (returned
  continuations, closures in records).
- Smoke anomaly: `run-eco-run-tests` 128/129, `cache-exit-not-delayed` failed its timing margin (with a
  fresh cache 325.7 ms vs 303.7 ms without, limit +20 ms). That case runs `--speculate=off`, where the
  method's code does not run (no hints, no graph); the with-cache median is within earlier iterations'
  (319-323 ms) and the without-cache one was unusually low (307-315 before). The suite was not re-run;
  one attempt to re-run that case alone (ref and 03, `smoke/exit-not-delayed-recheck.txt`) is void: run
  outside the suite its input files were missing and every run took ~7 ms.
