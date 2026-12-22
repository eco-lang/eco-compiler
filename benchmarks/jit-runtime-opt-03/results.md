# jit-runtime-opt 03: long-run assessment of branch hints (P3) and guarded inlining (P4)

Plan: `plans/jit-runtime-opt-03-long-run-hint-assessment.md` (ruling U19). Measurement only: no
product code, default or switch changed.

**Machine (every row in this file):** Intel Xeon 6521P, 24 CPUs, 15 GiB RAM, Docker container
(`/.dockerenv` present), Linux 6.12, LLVM assertions off. Nothing here is compared with another
machine's figures. Plan 01's figures (`benchmarks/jit-runtime-opt-01/results.md`) are context only,
not one series with these.

## Method

**Binary.** `eco-run-tiertest` sha256 `782a09e1c3a43ed593c52bdb3b7e7979bbf2fc099473703d120f00197e722441`:
plan 01's evaluation-round binary (plan 01 complete, P4 binary), kept by plan 02 at
`/tmp/ecorun/jit-opt/02/base-bin/` and copied to `/tmp/ecorun/jit-opt/03/bin/` at 03.0. The tree's
binary at 03.0 (sha256 `ed6822a500ee8090...`, plan 01 plus plan 02's work so far) was copied
beside it for the record and not used. The same binary ran every row, the self-compile rows
included. Self-contained apart from system libraries and `/opt/llvm-mlir/.../libunwind.so.1` (ldd).

**Programs.** Bench: `/tmp/ecorun/jit-opt/01/bench.mlir` (sha256 `0884ae28605dec4b...`, plan 01's
copy; `examples/benchmarks` unchanged since it was built, so not rebuilt). C-set:
`/tmp/ecorun/jit-opt/03/cps-bench/` (Bench's harness copied as `CpsBench.elm`, workloads
`CpsSolve`, `CpsUnify`, `CpsMono`, `CpsPoly`, `BranchSkew` over shared `Ty`, `Rng`), built with the
tree's `build/compiler/build-kernel/bin/eco make --optimize`: `cps.mlir` sha256
`41ac09b872b3a26c...`, AOT native `cps-aot` sha256 `615b5448c5021537...`. Outputs (`--print`) of
AOT and of eco-run under `off`, `all` and `branches` are identical for all six C-set workloads, and
every run of every measured process reported `ok`.

**Arms** (`ECO_RUN_TIER_TEST_PROFILE`; `off` = unset): `off`, `branches`, `all`, `targets` (only on
the 8 workloads whose census shows generic calls: sexpr, json-parser, sudoku, seqdict-int and the
four cps-*), `off-late` (`ECO_RUN_TIER_TEST_HOT_CALLS=1638400`, 16 x the default 102,400) and
`branches-late` (both). Default tiering otherwise (count-loops, to `-O2`, 2 tier threads).

**Processes.** `env -i ... eco-run-tiertest --no-cache --verbose --optimize <mlir> -- --json --warmup W
--runs R <name>=<size>`, with `ECO_RUN_UNIT_LOG` set (for the tier-1 bytes and profile counts; the
log is written at exit). 3 processes per (workload, arm), arms in the fixed order off, branches,
all, targets, off-late, branches-late, workload by workload. Every process ran under
`flock /tmp/ecorun/jit-opt/measure.lock` (shared with plan 02, which ran its builds and suites in
between) and then the quiet gate (1-minute load < 1.5; readings 0.86 to 1.48). Process wall times
24.4 to 38.6 s (all >= 20 s). Round 14:12 to 17:02 UTC, 294 processes, no failure.
Drivers: `/tmp/ecorun/jit-opt/03/bin/{proc.py,batch.py,analyse.py,settle.py}`; raw data
`/tmp/ecorun/jit-opt/03/meas/round/<workload>/<arm>-<k>.{json,log.*}`.

**Statistic.** Per process: the median of its R timed runs. Per (workload, arm): the median of
the 3 process medians; spread = (max - min) / mean of the 3 process medians. Set geomean over the
per-workload medians; its spread from the 3 per-process geomeans. R-H: a comparison whose
threshold is below 2 x the base arm's spread is inconclusive.

**W and R** (03.2): from one untimed transient process per workload with `off`, `all` and
`branches-late` (`--warmup 0`, about 30 s of runs). Settle index = the first run index whose
3-run window median is within 2 % of the final median (median of the series' last half).
W = max(settle over the three arms) + 3, at least 5; list-fold W = 10 by hand (see the transient
section). R = 25 s / the off final median.

| workload | settle off / all / branches-late | final median ms off / all / branches-late | W | R |
|---|---|---|---|---|
| merkletrees | 3 / 3 / 0 | 176 / 174 / 178 | 6 | 143 |
| seqdict-int | 6 / 6 / 33 | 82 / 83 / 82 | 36 | 305 |
| word-freq | 3 / 3 / 8 | 111 / 111 / 111 | 11 | 226 |
| matmul | 1 / 0 / 15 | 112 / 123 / 117 | 18 | 224 |
| list-fold | never (bimodal 31 / 36 ms) | 33 / 33 / 33 | 10 | 758 |
| cb-list-filter-pap | 4 / 4 / 27 | 65 / 55 / 55 | 30 | 385 |
| brainfuck | 10 / 26 / 0 | 102 / 102 / 106 | 29 | 246 |
| sudoku | 3 / 3 / 27 | 104 / 104 / 104 | 30 | 241 |
| sexpr | 5 / 7 / 18 | 146 / 144 / 150 | 21 | 172 |
| json-parser | 3 / 5 / 28 | 142 / 116 / 132 | 31 | 177 |
| mandelbrot | 0 / 0 / 0 | 201 / 201 / 201 | 5 | 125 |
| spectral-norm | 0 / 0 / 0 | 97 / 97 / 97 | 5 | 258 |
| cps-solve (size 15,000) | 0 / 0 / 0 | 1383 / 1372 / 1413 | 5 | 19 |
| cps-unify (8,000) | 1 / 0 / 0 | 1171 / 1085 / 1150 | 5 | 22 |
| cps-mono (1,500) | 4 / 0 / 0 | 1732 / 1403 / 1736 | 7 | 15 |
| cps-poly (1,200) | 0 / 0 / 0 | 1577 / 1376 / 1594 | 5 | 16 |
| branch-skew (100,000) | 0 / 0 / 0 | 1200 / 1268 / 1270 | 5 | 21 |
| branch-phase (100,000) | 0 / 3 / 0 | 1202 / 1016 / 1022 | 6 | 21 |

Bench sizes are the jit-core native sizes (plan 01), and for the four censused workloads Bench's
native sizes (brainfuck 4, sudoku 340, sexpr 230, json-parser 10,000).

## 03.1 Census (substitute for P0.1 / P0.6)

**Substitution.** P0.1's census (`ECO_P0_BRANCH=census`, with LLVM's `BranchProbabilityInfo` as the
static guess) and P0.3's generic-call probe were scratch patches, restored after P0; the tree no
longer has them and no census binary was kept. Rebuilding one would have meant patching and
building the tree that plan 02 was changing. The nearest substitute is the product's own profile:
`ECO_RUN_TIER_TEST_PROFILE=all`, `ECO_RUN_TIER_TEST_DETECT=count`,
`ECO_RUN_TIER_TEST_HOT_CALLS=2^62` (tiering on, nothing tiers, so every unit's block is read at
exit with its whole run's counts), and the unit log's `feedback.txt`. The branch counts are the
spanning-tree words solved by P3.5's port of `solveProfileFlow` (`p35/replay.py`); the site counts
are P4's value-profile words. Tool: `/tmp/ecorun/jit-opt/03/bin/census-analyse.py`, data
`/tmp/ecorun/jit-opt/03/census/`. What it cannot give:
- **the share against LLVM's static guess** (strict or not): the product computes no BPI. Only the
  p >= 0.9 half of P3's bar is checked;
- **Elm-level calls** as P0.3 defined them: the denominator here is unit entries (the tier
  counters' entry counts), so "per entry" is not P0.3's "per Elm-level call";
- a site's executions are `reached + generic` (fast-edge closures plus the generic sequence).

Check of the substitute: on plan 01's diagnostic `all` self-compile log the tool gives 74.5 % of
site executions at sites with top target >= 90 %, against P0.4's 74.4 % (AOT probe).

Runs `-O0`, untiered, Bench at its native size with `--warmup 1 --runs 5`, C-set smaller sizes with
`--runs 2`.

| workload | size | branch executions | share at p >= 0.9 | share at p >= 0.66 | site executions | per unit entry | at sites with top target >= 90 % | unit entries |
|---|---|---|---|---|---|---|---|---|
| brainfuck | 4 | 434.3 M | 73.3 % | 73.3 % | 0 | 0 | - | 120.6 M |
| sudoku | 340 | 420.4 M | 32.4 % | 55.6 % | 0.33 M | 0.3 % | 100 % | 113.0 M |
| sexpr | 230 | 326.7 M | 45.5 % | 73.9 % | 33.23 M | 41.1 % | 68.3 % | 80.8 M |
| json-parser | 10000 | 165.9 M | 59.0 % | 78.1 % | 34.65 M | 50.3 % | 53.2 % | 68.9 M |
| merkletrees | 16 | 456.5 M | 40.4 % | 40.4 % | 0 | 0 | - | 272.1 M |
| seqdict-int | 200000 | 58.1 M | 56.6 % | 93.1 % | 0.04 M | 0.3 % | 100 % | 14.7 M |
| word-freq | 220000 | 192.7 M | 69.6 % | 81.3 % | 0 | 0 | - | 42.7 M |
| matmul | 250 | 1452.1 M | 63.9 % | 76.8 % | 0 | 0 | - | 358.1 M |
| list-fold | 4400000 | 105.6 M | 100 % | 100 % | 0 | 0 | - | (one loop) |
| cb-list-filter-pap | 450 | 630.1 M | 74.2 % | 82.8 % | ~0 (harness) | 0 | - | 54.0 M |
| mandelbrot | 2200 | 1998.0 M | 100 % | 100 % | 0 | 0 | - | 29.1 M |
| spectral-norm | 1400 | 1414.0 M | 66.7 % | 66.7 % | 0 | 0 | - | 471.1 M |
| cps-solve | 2000 | 173.5 M | 23.9 % | 37.6 % | 4.51 M | 7.3 % | 0 % (4-5 targets per site) | 61.5 M |
| cps-unify | 1000 | 270.2 M | 42.6 % | 46.5 % | 6.63 M | 9.5 % | 0 % (3 targets) | 69.5 M |
| cps-mono | 300 | 38.8 M | 100 % | 100 % | 76.81 M | 99.8 % | 100 % | 77.0 M |
| cps-poly | 300 | 230.6 M | 100 % | 100 % | 76.81 M | 50.0 % | 50.0 % (the step site: 4 + other) | 153.7 M |
| branch-skew | 20000 | 1050.9 M | 84.4 % | 100 % | 0 | 0 | - | 115.9 M |
| branch-phase | 20000 | 803.6 M | 79.6 % | 79.6 % | 0 | 0 | - | 64.7 M |

**The four predictions.** All four pass the p >= 0.9 half of P3's bar (>= 30 %): brainfuck 73.3 %,
json-parser 59.0 %, sexpr 45.5 %, sudoku 32.4 % (barely). The other half (against LLVM's guess)
cannot be checked with the substitute, so none is failed on it; all four stay in the B-set. As
predicted, sexpr and json-parser run many generic calls (elm/parser's parsers are closures):
about 41 and 50 site executions per 100 unit entries, 68 % and 53 % of them at sites with a
>= 90 % top target. Brainfuck has none; sudoku and seqdict-int a trace (0.3 %).

**The C-set.** The first builds of cps-mono and cps-poly had **no generic call at all**: the
compiler called the step functions and the continuations directly (cps-poly's `stepOf` was inlined
into a `case` of direct calls). Fixed before measuring, as 03.1 asks: both now take their step
functions out of an `Array` (a function the compiler can follow is called directly), and cps-mono
uses a second step (`stepAlt`) on every 100th fold. Re-censused: cps-mono's sites are 100 % at
top target >= 90 % (monomorphic); cps-poly's step site has 6 near-uniform targets (4 table
entries plus `other`), its continuation sites one target. cps-solve's continuation sites carry 4-5
targets each and cps-unify's 3: no site at >= 90 %, i.e. both are megamorphic, not monomorphic.

## 03.2 The transient observation

From the transient processes (`--warmup 0`): first run / median of runs 2-6 (the run indices
plan 01's jit-core shape, `--warmup 1 --runs 5`, timed) / final median, and how far plan 01's
window sits from the settled figure.

| workload | off | all | branches-late |
|---|---|---|---|
| merkletrees | 307 / 186 / 176 (+6 %) | 308 / 183 / 174 (+5 %) | 315 / 181 / 178 (+2 %) |
| seqdict-int | 221 / 104 / 82 (+27 %) | 232 / 102 / 83 (+23 %) | 232 / 119 / 82 (+45 %) |
| word-freq | 293 / 117 / 111 (+5 %) | 293 / 116 / 111 (+5 %) | 288 / 133 / 111 (+20 %) |
| matmul | 426 / 111 / 112 (-1 %) | 437 / 113 / 123 (-8 %) | 470 / 124 / 117 (+6 %) |
| list-fold | 94 / 55 / 33 (+67 %) | 97 / 48 / 33 (+45 %) | 99 / 60 / 33 (+82 %) |
| cb-list-filter-pap | 274 / 67 / 65 (+3 %) | 285 / 59 / 55 (+7 %) | 274 / 61 / 55 (+11 %) |
| brainfuck | 356 / 108 / 102 (+6 %) | 340 / 105 / 102 (+3 %) | 415 / 102 / 106 (-4 %) |
| sudoku | 408 / 108 / 104 (+4 %) | 401 / 109 / 104 (+5 %) | 411 / 130 / 104 (+25 %) |
| sexpr | 585 / 150 / 146 (+3 %) | 606 / 148 / 144 (+3 %) | 627 / 203 / 150 (+35 %) |
| json-parser | 495 / 149 / 142 (+5 %) | 482 / 134 / 116 (+16 %) | 538 / 195 / 132 (+48 %) |
| mandelbrot | 427 / 201 / 201 (+0 %) | 390 / 201 / 201 (+0 %) | 435 / 202 / 201 (+0 %) |
| spectral-norm | 324 / 97 / 97 (+0 %) | 348 / 98 / 97 (+1 %) | 305 / 98 / 97 (+1 %) |
| cps-solve | 1563 / 1389 / 1383 (+0 %) | 1563 / 1373 / 1372 (+0 %) | 1779 / 1412 / 1413 (-0 %) |
| cps-unify | 1314 / 1178 / 1171 (+1 %) | 1249 / 1087 / 1085 (+0 %) | 1372 / 1147 / 1150 (-0 %) |
| cps-mono | 1877 / 1790 / 1732 (+3 %) | 1475 / 1405 / 1403 (+0 %) | 1827 / 1736 / 1736 (+0 %) |
| cps-poly | 1652 / 1580 / 1577 (+0 %) | 1460 / 1378 / 1376 (+0 %) | 1703 / 1596 / 1594 (+0 %) |
| branch-skew | 1268 / 1202 / 1200 (+0 %) | 1321 / 1268 / 1268 (+0 %) | 1336 / 1273 / 1270 (+0 %) |
| branch-phase | 1264 / 1207 / 1202 (+0 %) | 1036 / 990 / 1016 (-3 %) | 1098 / 1023 / 1022 (+0 %) |

- **Tier-up settles fast.** With default tiering, the Bench workloads are within 2 % of their final
  median after 0-10 runs (at most about 1 s of a process); the C-set's 1-2 s runs after 0-4.
  The late arm (16 x threshold) settles later: up to 33 runs (seqdict-int, about 3 s).
- **Plan 01's short processes were biased, by up to +67 %.** Its jit-core shape times runs 2-6;
  on list-fold those are still tier-0 or queued (+67 % off, +45 % all), on seqdict-int +27 % / +23 %.
  Plan 01's list-fold -25.4 % and seqdict-int -11.4 % for branches were this transient, not hints:
  settled, list-fold is -1.5 % and seqdict-int -2.4 % (both inside their spread). The bias differs
  by arm, which is what made the short-process comparisons noisy.
- **After settling, series still move between levels.** list-fold alternates 31 / 36 ms run by run,
  matmul switches between about 112 and 125 ms levels (its off spread across processes is 12.9 %),
  merkletrees drifts by several %. These are heap/GC phases, not tiering, so the settle rule takes
  the first entry into the 2 % band, not "stays within 2 %" as the plan wrote (that never held on
  60-200 ms runs).

## 03.3 The round: per workload and arm

"change vs base": branches, all, targets and off-late against off; all also against branches (G1's
baseline in plan 01); branches-late against off-late. Spread = (max - min) / mean of the 3 process
medians. Tier-ups, weighted terminators (units), arms emitted / inlined and tier-1 lowering+link
seconds from the `--verbose` tier lines; tier-1 bytes = code + data of the `hot` and `loop` objects
in the unit log. Each cell's figures are the median over its 3 processes.
#### B-set

| workload | arm | median ms | change vs base | spread | process medians | tier-ups | weighted (units) | arms / inlined | tier-1 bytes | tier-1 lowering s |
|---|---|---|---|---|---|---|---|---|---|---|
| merkletrees | off | 176 |  | 2.3 % | 176 / 173 / 177 | 2 |  () |  /  | 2981 | 0.021 |
| merkletrees | branches | 181 | +2.8 % vs off | 2.2 % | 181 / 178 / 182 | 2 | 7 (2) |  /  | 2994 | 0.022 |
| merkletrees | all | 172 | -2.3 % vs off; -5.0 % vs branches | 1.2 % | 172 / 174 / 172 | 2 | 7 (2) | 0 / 0 | 2994 | 0.021 |
| merkletrees | off-late | 175 | -0.6 % vs off | 7.9 % | 170 / 184 / 175 | 2 |  () |  /  | 2981 | 0.023 |
| merkletrees | branches-late | 174 | -0.6 % vs off-late | 2.9 % | 176 / 174 / 171 | 2 | 9 (2) |  /  | 2994 | 0.023 |
| seqdict-int | off | 84 |  | 2.4 % | 84 / 82 / 84 | 16 |  () |  /  | 39716 | 0.198 |
| seqdict-int | branches | 82 | -2.4 % vs off | 3.6 % | 85 / 82 / 82 | 16 | 21 (11) |  /  | 39059 | 0.208 |
| seqdict-int | all | 83 | -1.2 % vs off; +1.2 % vs branches | 3.7 % | 80 / 83 / 83 | 15 | 21 (11) | 1 / 1 | 39013 | 0.202 |
| seqdict-int | targets | 82 | -2.4 % vs off | 2.4 % | 83 / 81 / 82 | 15 | 0 (0) | 1 / 1 | 38960 | 0.204 |
| seqdict-int | off-late | 83 | -1.2 % vs off | 6.1 % | 78 / 83 / 83 | 16 |  () |  /  | 39716 | 0.212 |
| seqdict-int | branches-late | 83 | +0.0 % vs off-late | 4.8 % | 81 / 85 / 83 | 16 | 26 (12) |  /  | 39726 | 0.219 |
| word-freq | off | 111 |  | 1.8 % | 111 / 109 / 111 | 24 |  () |  /  | 75006 | 0.426 |
| word-freq | branches | 110 | -0.9 % vs off | 2.7 % | 110 / 110 / 113 | 24 | 132 (21) |  /  | 76452 | 0.432 |
| word-freq | all | 110 | -0.9 % vs off; +0.0 % vs branches | 0.0 % | 110 / 110 / 110 | 24 | 132 (21) | 0 / 0 | 76452 | 0.426 |
| word-freq | off-late | 110 | -0.9 % vs off | 0.9 % | 110 / 110 / 109 | 16 |  () |  /  | 57506 | 0.316 |
| word-freq | branches-late | 111 | +0.9 % vs off-late | 0.9 % | 110 / 111 / 111 | 15 | 112 (15) |  /  | 61308 | 0.313 |
| matmul | off | 113 |  | 12.9 % | 111 / 113 / 126 | 17 |  () |  /  | 59326 | 0.286 |
| matmul | branches | 120 | +6.2 % vs off | 12.9 % | 122 / 107 / 120 | 17 | 62 (13) |  /  | 59914 | 0.29 |
| matmul | all | 108 | -4.4 % vs off; -10.0 % vs branches | 8.6 % | 106 / 108 / 115.5 | 17 | 62 (13) | 0 / 0 | 59914 | 0.286 |
| matmul | off-late | 120.5 | +6.6 % vs off | 10.7 % | 128 / 120.5 / 115 | 13 |  () |  /  | 37037 | 0.201 |
| matmul | branches-late | 116 | -3.7 % vs off-late | 13.4 % | 116 / 118 / 103 | 13 | 43 (9) |  /  | 37315 | 0.198 |
| list-fold | off | 33.5 |  | 1.5 % | 33 / 33.5 / 33.5 | 2 |  () |  /  | 9287 | 0.058 |
| list-fold | branches | 33 | -1.5 % vs off | 1.5 % | 32.5 / 33 / 33 | 2 | 4 (2) |  /  | 9307 | 0.058 |
| list-fold | all | 33.5 | +0.0 % vs off; +1.5 % vs branches | 3.0 % | 33.5 / 33 / 34 | 2 | 4 (2) | 0 / 0 | 9307 | 0.056 |
| list-fold | off-late | 33.5 | +0.0 % vs off | 1.5 % | 33 / 33.5 / 33.5 | 2 |  () |  /  | 9287 | 0.057 |
| list-fold | branches-late | 33 | -1.5 % vs off-late | 3.0 % | 33.5 / 33 / 32.5 | 2 | 4 (2) |  /  | 9307 | 0.056 |
| cb-list-filter-pap | off | 65 |  | 1.5 % | 66 / 65 / 65 | 8 |  () |  /  | 29277 | 0.168 |
| cb-list-filter-pap | branches | 55 | -15.4 % vs off | 0.0 % | 55 / 55 / 55 | 8 | 36 (5) |  /  | 29383 | 0.174 |
| cb-list-filter-pap | all | 55 | -15.4 % vs off; +0.0 % vs branches | 3.6 % | 55 / 55 / 57 | 8 | 36 (5) | 0 / 0 | 29383 | 0.183 |
| cb-list-filter-pap | off-late | 66 | +1.5 % vs off | 3.0 % | 65 / 67 / 66 | 6 |  () |  /  | 29190 | 0.16 |
| cb-list-filter-pap | branches-late | 55 | -16.7 % vs off-late | 1.8 % | 56 / 55 / 55 | 6 | 37 (5) |  /  | 29366 | 0.164 |
| brainfuck | off | 105 |  | 2.9 % | 105 / 103 / 106 | 9 |  () |  /  | 22985 | 0.138 |
| brainfuck | branches | 100 | -4.8 % vs off | 2.0 % | 99 / 101 / 100 | 9 | 42 (9) |  /  | 23018 | 0.14 |
| brainfuck | all | 105 | +0.0 % vs off; +5.0 % vs branches | 7.8 % | 105 / 98 / 106 | 9 | 42 (9) | 0 / 0 | 23018 | 0.139 |
| brainfuck | off-late | 104 | -1.0 % vs off | 2.9 % | 104 / 102 / 105 | 7 |  () |  /  | 11836 | 0.086 |
| brainfuck | branches-late | 104 | +0.0 % vs off-late | 4.9 % | 100 / 104 / 105 | 7 | 18 (7) |  /  | 11823 | 0.087 |
| sudoku | off | 104 |  | 1.9 % | 105 / 104 / 103 | 50 |  () |  /  | 94276 | 0.586 |
| sudoku | branches | 104 | +0.0 % vs off | 1.0 % | 104 / 103 / 104 | 50 | 129 (36) |  /  | 95581 | 0.583 |
| sudoku | all | 103 | -1.0 % vs off; -1.0 % vs branches | 0.0 % | 103 / 103 / 103 | 50 | 129 (36) | 2 / 2 | 95841 | 0.597 |
| sudoku | targets | 104 | +0.0 % vs off | 0.0 % | 104 / 104 / 104 | 50 | 0 (0) | 2 / 2 | 94536 | 0.582 |
| sudoku | off-late | 104 | +0.0 % vs off | 0.0 % | 104 / 104 / 104 | 42 |  () |  /  | 88439 | 0.541 |
| sudoku | branches-late | 104 | +0.0 % vs off-late | 0.0 % | 104 / 104 / 104 | 43 | 125 (31) |  /  | 89211 | 0.532 |
| sexpr | off | 148 |  | 0.0 % | 148 / 148 / 148 | 78 |  () |  /  | 135698 | 0.766 |
| sexpr | branches | 149 | +0.7 % vs off | 0.7 % | 150 / 149 / 149 | 78 | 161 (36) |  /  | 136220 | 0.765 |
| sexpr | all | 145 | -2.0 % vs off; -2.7 % vs branches | 0.0 % | 145 / 145 / 145 | 74 | 161 (36) | 28 / 28 | 135479 | 0.745 |
| sexpr | targets | 141 | -4.7 % vs off | 1.4 % | 140 / 141 / 142 | 74 | 0 (0) | 28 / 28 | 134888 | 0.75 |
| sexpr | off-late | 148 | +0.0 % vs off | 2.0 % | 147 / 150 / 148 | 74 |  () |  /  | 129028 | 0.691 |
| sexpr | branches-late | 153 | +3.4 % vs off-late | 2.0 % | 153 / 154 / 151 | 74 | 154 (33) |  /  | 129263 | 0.699 |
| json-parser | off | 140 |  | 3.5 % | 140 / 139 / 144 | 187 |  () |  /  | 201467 | 1.193 |
| json-parser | branches | 137 | -2.1 % vs off | 5.1 % | 133 / 140 / 137 | 187 | 201 (70) |  /  | 203234 | 1.208 |
| json-parser | all | 115 | -17.9 % vs off; -16.1 % vs branches | 0.9 % | 115 / 116 / 115 | 148 | 201 (70) | 93 / 93 | 208557 | 1.182 |
| json-parser | targets | 116 | -17.1 % vs off | 0.9 % | 116 / 116 / 115 | 148 | 0 (0) | 93 / 93 | 208173 | 1.171 |
| json-parser | off-late | 137 | -2.1 % vs off | 1.5 % | 137 / 138 / 136 | 185 |  () |  /  | 201402 | 1.128 |
| json-parser | branches-late | 136 | -0.7 % vs off-late | 0.0 % | 136 / 136 / 136 | 185 | 201 (69) |  /  | 203190 | 1.13 |

#### K-set

| workload | arm | median ms | change vs base | spread | process medians | tier-ups | weighted (units) | arms / inlined | tier-1 bytes | tier-1 lowering s |
|---|---|---|---|---|---|---|---|---|---|---|
| mandelbrot | off | 201 |  | 0.0 % | 201 / 201 / 201 | 1 |  () |  /  | 2511 | 0.019 |
| mandelbrot | branches | 201 | +0.0 % vs off | 0.0 % | 201 / 201 / 201 | 1 | 5 (1) |  /  | 2519 | 0.019 |
| mandelbrot | all | 201 | +0.0 % vs off; +0.0 % vs branches | 0.5 % | 202 / 201 / 201 | 1 | 5 (1) | 0 / 0 | 2519 | 0.019 |
| mandelbrot | off-late | 201 | +0.0 % vs off | 0.0 % | 201 / 201 / 201 | 1 |  () |  /  | 2511 | 0.019 |
| mandelbrot | branches-late | 201 | +0.0 % vs off-late | 0.0 % | 201 / 201 / 201 | 1 | 5 (1) |  /  | 2519 | 0.019 |
| spectral-norm | off | 97 |  | 0.0 % | 97 / 97 / 97 | 7 |  () |  /  | 31513 | 0.192 |
| spectral-norm | branches | 97 | +0.0 % vs off | 0.0 % | 97 / 97 / 97 | 7 | 50 (6) |  /  | 31573 | 0.191 |
| spectral-norm | all | 97 | +0.0 % vs off; +0.0 % vs branches | 0.0 % | 97 / 97 / 97 | 7 | 50 (6) | 0 / 0 | 31573 | 0.192 |
| spectral-norm | off-late | 97 | +0.0 % vs off | 0.0 % | 97 / 97 / 97 | 3 |  () |  /  | 18980 | 0.117 |
| spectral-norm | branches-late | 97 | +0.0 % vs off-late | 0.0 % | 97 / 97 / 97 | 3 | 62 (3) |  /  | 18362 | 0.113 |

#### C-set

| workload | arm | median ms | change vs base | spread | process medians | tier-ups | weighted (units) | arms / inlined | tier-1 bytes | tier-1 lowering s |
|---|---|---|---|---|---|---|---|---|---|---|
| cps-solve | off | 1386 |  | 0.6 % | 1386 / 1386 / 1394 | 34 |  () |  /  | 52210 | 0.332 |
| cps-solve | branches | 1413 | +1.9 % vs off | 3.1 % | 1413 / 1412 / 1456 | 34 | 36 (13) |  /  | 52260 | 0.323 |
| cps-solve | all | 1380 | -0.4 % vs off; -2.3 % vs branches | 7.7 % | 1380 / 1380 / 1489 | 34 | 36 (13) | 26 / 19 | 54823 | 0.35 |
| cps-solve | targets | 1448 | +4.5 % vs off | 7.6 % | 1448 / 1450 / 1342 | 34 | 0 (0) | 26 / 19 | 54856 | 0.351 |
| cps-solve | off-late | 1386 | +0.0 % vs off | 0.1 % | 1386 / 1386 / 1388 | 27 |  () |  /  | 42711 | 0.231 |
| cps-solve | branches-late | 1411 | +1.8 % vs off-late | 0.6 % | 1408 / 1416 / 1411 | 27 | 23 (9) |  /  | 42780 | 0.232 |
| cps-unify | off | 1170 |  | 0.3 % | 1170 / 1171 / 1168 | 24 |  () |  /  | 30969 | 0.247 |
| cps-unify | branches | 1156.5 | -1.2 % vs off | 1.6 % | 1156.5 / 1151.5 / 1170 | 24 | 42 (10) |  /  | 30600 | 0.247 |
| cps-unify | all | 1083 | -7.4 % vs off; -6.4 % vs branches | 0.3 % | 1083 / 1082 / 1085.5 | 24 | 42 (10) | 20 / 20 | 34234 | 0.256 |
| cps-unify | targets | 1118 | -4.4 % vs off | 1.6 % | 1118 / 1131 / 1113 | 24 | 0 (0) | 25 / 25 | 34552 | 0.274 |
| cps-unify | off-late | 1169.5 | -0.0 % vs off | 0.6 % | 1172.5 / 1166 / 1169.5 | 18 |  () |  /  | 21599 | 0.175 |
| cps-unify | branches-late | 1154 | -1.3 % vs off-late | 0.8 % | 1154 / 1155.5 / 1146.5 | 18 | 24 (6) |  /  | 21960 | 0.177 |
| cps-mono | off | 1739 |  | 0.2 % | 1739 / 1737 / 1741 | 14 |  () |  /  | 8109 | 0.063 |
| cps-mono | branches | 1739 | +0.0 % vs off | 0.3 % | 1736 / 1741 / 1739 | 14 | 15 (6) |  /  | 8166 | 0.065 |
| cps-mono | all | 1407 | -19.1 % vs off; -19.1 % vs branches | 0.4 % | 1408 / 1403 / 1407 | 14 | 15 (6) | 4 / 4 | 9002 | 0.068 |
| cps-mono | targets | 1415 | -18.6 % vs off | 0.4 % | 1415 / 1413 / 1419 | 14 | 0 (0) | 4 / 4 | 8939 | 0.067 |
| cps-mono | off-late | 1736 | -0.2 % vs off | 0.5 % | 1736 / 1733 / 1741 | 14 |  () |  /  | 8109 | 0.067 |
| cps-mono | branches-late | 1734 | -0.1 % vs off-late | 0.6 % | 1731 / 1742 / 1734 | 14 | 15 (6) |  /  | 8166 | 0.069 |
| cps-poly | off | 1579 |  | 0.8 % | 1579 / 1570 / 1582 | 18 |  () |  /  | 9076 | 0.112 |
| cps-poly | branches | 1592.5 | +0.9 % vs off | 0.4 % | 1595 / 1592.5 / 1588.5 | 18 | 9 (4) |  /  | 9068 | 0.094 |
| cps-poly | all | 1376.5 | -12.8 % vs off; -13.6 % vs branches | 0.8 % | 1380 / 1368.5 / 1376.5 | 18 | 9 (4) | 8 / 8 | 10049 | 0.12 |
| cps-poly | targets | 1365 | -13.6 % vs off | 0.3 % | 1365 / 1366 / 1362 | 18 | 0 (0) | 8 / 8 | 10057 | 0.12 |
| cps-poly | off-late | 1582 | +0.2 % vs off | 0.3 % | 1582 / 1586 / 1580.5 | 17 |  () |  /  | 8018 | 0.07 |
| cps-poly | branches-late | 1593.5 | +0.7 % vs off-late | 0.4 % | 1590.5 / 1593.5 / 1596.5 | 17 | 7 (3) |  /  | 8025 | 0.071 |
| branch-skew | off | 1203 |  | 0.3 % | 1199 / 1203 / 1203 | 3 |  () |  /  | 6546 | 0.034 |
| branch-skew | branches | 1271 | +5.7 % vs off | 0.2 % | 1272 / 1271 / 1270 | 3 | 14 (3) |  /  | 6562 | 0.035 |
| branch-skew | all | 1268 | +5.4 % vs off; -0.2 % vs branches | 0.1 % | 1268 / 1268 / 1269 | 3 | 14 (3) | 0 / 0 | 6562 | 0.034 |
| branch-skew | off-late | 1201 | -0.2 % vs off | 0.2 % | 1203 / 1201 / 1200 | 3 |  () |  /  | 6546 | 0.049 |
| branch-skew | branches-late | 1271 | +5.8 % vs off-late | 0.1 % | 1270 / 1271 / 1271 | 3 | 14 (3) |  /  | 6562 | 0.048 |
| branch-phase | off | 1207 |  | 0.2 % | 1207 / 1204 / 1207 | 3 |  () |  /  | 6546 | 0.034 |
| branch-phase | branches | 1020 | -15.5 % vs off | 0.2 % | 1021 / 1019 / 1020 | 3 | 14 (3) |  /  | 6339 | 0.034 |
| branch-phase | all | 1013 | -16.1 % vs off; -0.7 % vs branches | 4.5 % | 1013 / 1014 / 969 | 3 | 14 (3) | 0 / 0 | 6339 | 0.034 |
| branch-phase | off-late | 1207 | +0.0 % vs off | 0.1 % | 1207 / 1207 / 1208 | 2 |  () |  /  | 6480 | 0.047 |
| branch-phase | branches-late | 1023 | -15.2 % vs off-late | 0.1 % | 1023 / 1023 / 1024 | 2 | 9 (2) |  /  | 6277 | 0.044 |


### Set geomeans

| set | arm | geomean ms | per-process geomeans | spread |
|---|---|---|---|---|
| B (10) | off | 99.10 | 99.02 / 98.25 / 100.52 | 2.29 % |
| B | branches | 97.23 | 97.27 / 96.17 / 97.54 | 1.42 % |
| B | all | 94.43 | 93.90 / 93.83 / 95.63 | 1.92 % |
| B | off-late | 99.31 | 98.64 / 99.98 / 98.78 | 1.35 % |
| B | branches-late | 97.29 | 97.01 / 97.75 / 95.79 | 2.02 % |
| controls | every arm | 139.63 | | 0.00-0.25 % |
| P3-targeted C (branch-skew, cps-solve, cps-unify) | off / branches / all / off-late / branches-late | 1249.51 / 1275.88 / 1237.49 / 1248.63 / 1274.36 | | 0.25 / 1.53 / 2.68 / 0.24 / 0.38 % |
| P4-targeted C (cps-solve, cps-unify, cps-mono) | off / branches / all / off-late / branches-late | 1412.81 / 1416.43 / 1281.15 / 1411.79 / 1413.39 | | 0.18 / 1.52 / 2.75 / 0.30 / 0.53 % |
| C (all 6) | off / branches / all / off-late / branches-late | 1364.90 / 1342.98 / 1244.66 / 1364.46 / 1342.33 | | 0.26 / 0.72 / 0.72 / 0.11 / 0.27 % |

Changes:

| comparison | B-set | B-set without matmul (sensitivity only) | P3-targeted C | P4-targeted C | all of C |
|---|---|---|---|---|---|
| branches / off (P3) | **-1.89 %** | -2.75 % | **+2.11 %** | +0.26 % | -1.61 % |
| all / branches (P4, plan 01's G1 baseline) | **-2.88 %** | -2.06 % | -3.01 % | **-9.55 %** | -7.32 % |
| all / off | -4.72 % | -4.75 % | -0.96 % | -9.32 % | -8.81 % |
| targets / off (P4 alone) | -6.31 % on the 4 B workloads with generic calls (off spread 1.24 %) | | | -6.69 % (off spread 0.18 %, targets 2.96 %) | |
| branches-late / off-late (late arm) | **-2.04 %** | -1.85 % | +2.06 % | +0.11 % | -1.62 % |

The controls (mandelbrot, spectral-norm) are identical in every arm (0.0 % change, 0.0 % spread):
on these Float loops the setup adds no noise and the parts change nothing.

## 03.4 Self-compile, late arms (one cold run each)

`hello.py --workload self --arms cold --eco-run <the 782a09e1 binary>`, under the lock. Output MLIR
equal to the session reference `c0cdf4d5e4bade12...` in both rows (fixed point false, as in plan 01:
the input `compiler.mlir` predates source changes).

| row | load | to guest main | lazy pauses | wall | user+sys CPU | peak RSS | tier-ups | tier-1 lowering+link | profile |
|---|---|---|---|---|---|---|---|---|---|
| cold off-late | 1.10 | 8.70 s | 19.48 s / 18,012 | 111.01 s | 275.85 s | 10.14 GiB | 553 | 8.59 s | |
| cold branches-late | 1.28 | 8.74 s | 20.09 s / 18,012 | 111.91 s | 277.65 s | 10.06 GiB | 553 | 8.64 s | 2,512 terminators weighted in 351 units, 0 mismatched |

branches-late against off-late: **+0.8 %** wall. Plan 01's cold self-compile spread on this machine
and binary is 1.2 % (2 x = 2.4 %): inconclusive, and no gain. For context (same machine and binary,
plan 01's evaluation round): cold off 102.43 s with 2,405 tier-ups; the 16 x threshold tiers only
553 units and costs about 8 % wall on the self-compile.

## Verdicts (bars as written in the plan; R-H)

**P3, branch hints (branches against off):**

| bar | measured | 2 x spread | verdict |
|---|---|---|---|
| B-set geomean >= 2 % better | -1.89 % | 4.58 % (off 2.29 %) | short of 2 %, and inconclusive |
| targeted C (branch-skew, cps-solve, cps-unify) >= 3 % better | **+2.11 % (worse)** | 0.50 % | fail, decided |
| no workload worse > 3 % (branch-phase exempt) | branch-skew **+5.7 %** (off spread 0.3 %, decided); matmul +6.2 % (off spread 12.9 %, inconclusive); merkletrees +2.8 % | | fail |
| self-compile not worse than 1 % warm (plan 01) | +1.9 % warm, inconclusive (counts as not worse) | 1.8 % | - |

Decided gains exist but do not track the targeted shapes: cb-list-filter-pap -15.4 % (spread 1.5 %)
and branch-phase -15.5 % (0.2 %), while branch-skew, the workload built for hints, is +5.7 %
slower. branch-phase gains although its profile is stale for half of every run; branch-skew (the
same loop, profile always right) loses. So the weights change LLVM's code a lot on some loops, in
either direction, without the direction following the profile's accuracy.

**Rule outcome: recommend drop.** Neither the B-set (-1.89 %, below 2 % and inside 2 x spread) nor
the targeted C-set (+2.11 %, worse) gains >= 2 % with the threshold at least 2 x spread.

**P4, guarded inlining (all against branches; targets against off as P4 alone):**

| bar | measured | 2 x spread | verdict |
|---|---|---|---|
| B-set geomean >= 2 % better | -2.88 % (all/branches); all/off -4.72 %; targets/off on its 4 workloads -6.31 % | 2.84 % (branches 1.42 %) / 4.58 % (off) / 2.48 % | point estimate passes, **inconclusive by R-H** (threshold 2 % < 2 x spread) |
| targeted C (cps-solve, cps-unify, cps-mono) >= 3 % better | **-9.55 %** (targets/off -6.69 %) | 3.04 % (branches 1.52 %) | pass |
| no workload worse > 3 % | brainfuck +5.0 % all/branches (its all spread 7.8 %: inconclusive; all/off 0.0 %); cps-solve targets/off +4.5 % (targets spread 7.6 %: inconclusive; all/off -0.4 %) | | none decided worse |
| self-compile not worse than 1 % warm (plan 01) | all/branches +0.5 % warm, inconclusive (counts as not worse) | 1.8 % | - |

Decided P4 gains: json-parser -16.1 % all/branches (-17.1 % targets/off; spreads 0.9-5.1 %), sexpr
-2.7 % (targets/off -4.7 %), cps-mono -19.1 %, cps-poly -13.6 %, cps-unify -6.4 %. cps-poly, the
designed worst case, gains too: as built, a target above 5 % of a site's table is an arm (at most
2), so its 6-target site gets 2 arms covering about a third of the calls; the plan's "no arm
qualifies" was wrong. Tier-1 bytes rise with arms: json-parser +2.6 %, cps-unify +11.9 %,
cps-mono +10.2 %, cps-poly +10.8 % against branches.

**Rule outcome: keep off (keep the code, switched off).** The targeted C-set gains >= 3 %; the
B-set's gain (-2.9 %) is above 2 % as a point estimate but not decided under R-H, so the keep bar
is not met as written. The B-set's P4 gain comes from the two elm/parser workloads, whose decided
gains (-16 %, -3 to -5 %) are well past their spreads; no workload is decidedly worse. A switch-on
would rest on those, and on plan 01's self-compile rows, which show no wall gain from P4's 518
arms.

**Late arm (branches-late against off-late).** B-set -2.04 % (2 x spread 2.70 %: inconclusive)
against -1.89 % at the default threshold; targeted C +2.06 % against +2.11 %; self-compile +0.8 %
(no gain). No workload gains in the late arm where the default arm did not (the only late-only
movement beyond 3 %, matmul -3.7 %, is inside its 10.7 % spread; sexpr is +3.4 % worse late). **No
late-arm finding:** 16 x richer profiles give the same result, so the snapshot point is not what
limits P3; a later snapshot or a re-tier is not indicated.

## Follow-up: branch-weight direction check (2026-12-21)

Prompted by the skew/phase asymmetry (branch-skew +5.7 % with a correct profile, branch-phase -15.5 % with
a half-stale one), a diagnostic checked where the weights land. Machine: Intel Xeon 6521P, 24 CPUs,
15 GiB, Docker. Scratch: `/tmp/ecorun/jit-opt/03diag/`.

- **The weights are correct** on branch-skew, branch-phase and cb-list-filter-pap. The successor order
  (default first, `distinctSuccessors`) matches between numbering and `applyUnitFeedback`. An
  independent flow solver over `feedback.txt` agrees with every class. No bug, no test added.
- **branch-skew +5.7 %: a layout and front-end effect of a correct hint.**
  - The hot token T23 is the switch default, which `-O2` already tests before the jump table, so
    the weights have nothing to pull out.
  - The only change is block placement: the loop is rotated, and its hot top is no longer the
    aligned header.
  - Instructions and branch-misses are equal. IDQ_UOPS_NOT_DELIVERED rises 54 %.
  - The quantiser also maps 70 % to "even", and gives the 8 % tokens the same class as the 0.25 % ones.
- **branch-phase -15.5 % is a real gain, but the setup differs from this plan's description.**
  - The profile was taken on the T0-hot half, which runs first.
  - The weights make LLVM peel T0 out of the jump table.
  - Branch-misses fall 494 M -> 95 M, all in the half the profile matches. The stale half costs
    the same as without weights.
- **cb-list-filter-pap -15.4 % is a real gain.**
  - The weights put the loop latch next to the predicate call, removing one taken branch per element.
  - Mispredicts are unchanged.
- **Reading.** Hints pay when they let `-O2` take a hot case out of a jump table or tighten a loop,
  and can cost about 6 % through placement alone when there is nothing to take out. The P3 rule
  outcome (drop) is not changed by this check: it showed the measurements are of working hints,
  not of a bug.
