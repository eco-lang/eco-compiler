# jit-runtime-opt 01: results

Plan: `plans/jit-runtime-opt-01-branch-hints-and-guarded-inlining.md`. **Development benchmark: the
JIT self-compile** (the compiler run under `eco-run` compiling its own sources; coordinator change of
2026-12-20, replacing U18's Hello build). The Hello build stays as the **start-up baseline**
(`--workload hello`). Both base-0 rows below are also the baseline for plan 02. P0 results:
`p0.md`.

**Machine (every row in this file):** Intel Xeon 6521P, 24 CPUs, 15 GiB RAM, Docker container
(`/.dockerenv` present), Linux 6.12. LLVM assertions off.

**Not comparable with earlier plans.** JIT figures in other plans (tiering steps 10-12, the tiering
decision record, the spec-predict loop, e.g. "18.24 s to main", "31.60 s wall", "a quiet 12-CPU
machine") may come from another machine and are never compared with the figures here, nor used as a
baseline or as a noise spread. Every comparison in this series is against a baseline recorded in this
file, on this machine.

## Harness

`/tmp/ecorun/jit-opt/bin/hello.py` (scratch):

```
hello.py --label <name> [--workload self|hello] [--arms cold,warm] [--out /tmp/ecorun/jit-opt/meas/<label>/]
         [--env K=V ...] [--eco-run <path>] [--level="--optimize"] [--keep-output] [--no-gate]
```

It writes `<out>/rec.json` (every row: wall, user+sys CPU and peak RSS from `/usr/bin/time -v`; the
`--report-lowering` rows, among them process start to guest main and the lazy pauses; the
`--verbose` cache lines; output hashes; load at start; the machine) and a one-line `summary.txt`.
Common to both workloads: `env -i HOME=$HOME PATH=/usr/bin:/bin LANG=C.UTF-8`, core dumps off,
`~/.eco/<ver>/packages/registry.dat` touched before each row (else the guest refreshes it over the
network after 30 min), `eco-run --verbose --report-lowering --optimize --program-name=eco
/tmp/ecorun/jit-opt/keep/compiler.mlir`. Arms: `cold` = `--no-cache`; `warm` = a fresh `--cache-dir`
filled by exactly one `fill` row (itself recorded), then the measured `warm` row on it. Quiet gate
before each row: 1-minute load below 1.5, polled every 30 s, at most 15 min (the reading is
recorded). One run per arm: measure once against the recorded baseline, no reruns.

Input: `compiler.mlir` = `build/compiler/build-kernel/bin/eco-compiler-boot.mlir` of 2026-12-19
(15,652,177 bytes, sha256 `78a2e6c2c2b738fe...`), copied to `/tmp/ecorun/jit-opt/keep/`.

## Development benchmark: the JIT self-compile

`hello.py --workload self` (the default) runs, in the fixed cwd `build/compiler/build-kernel`, the
guest arguments

```
make --optimize --kernel-package eco/compiler --local-package eco/kernel=/work/eco-kernel
     --local-package eco/system=/work/system-kernel --builddir=jitopt-self
     --output=<row>/self.mlir /work/compiler/src/Terminal/Main.elm
```

with the guest builddir (`eco-stuff/*/jitopt-self`) removed before and after each row.

**Output check.** The self-compile is **not** a fixed point in this tree: `compiler/src/Terminal/Main.elm`,
`Terminal/Make.elm` and `eco-kernel/src/Eco/NativeDriver.elm` changed on 2026-12-20 15:09, after
`compiler.mlir` was built (2026-12-19 19:01), so the output differs from the input. The check is
therefore: the output MLIR is the same in every row and equals the session reference (sha256
`c0cdf4d5e4bade12...`, recorded by the first good row; the AOT native `eco` built from the same
sources produces the same bytes, see `p0.md`). `fixed_point` is still recorded (false). Rebuild
`compiler.mlir` (bootstrap) if a fixed-point check is wanted; this changes the input, so it needs a
new base-0.

### base-0 (2026-12-20; also the baseline for plan 02)

`eco-run` sha256 `c5e377b199d47daa...` (the tree of 2026-12-20, tiering step 12 built in; rebuilt
after the P0 scratch patches were reverted, byte-identical to the build used for base-0-hello).
Default settings: tiering on (to `-O2`, 2 threads, count-loops, hot 102,400 calls, swap lazy).
Raw: `/tmp/ecorun/jit-opt/meas/base-0/`.

| row | load at start | process start to guest main | lazy pauses (total / count / longest) | wall | user+sys CPU | peak RSS |
|---|---|---|---|---|---|---|
| cold (`--no-cache`) | 1.08 | 8.65 s | 19.99 s / 18,004 / 0.230 s | 100.28 s | 288.03 s | 10.08 GiB |
| fill (fresh cache dir) | 0.98 | 8.78 s | 21.23 s / 18,004 / 0.227 s | 103.42 s | 306.77 s | 10.37 GiB |
| warm (same dir) | 1.38 | 0.719 s | 3.59 s / 18,003 / 0.025 s | 74.67 s | 136.94 s | 9.18 GiB |

Outputs: exit status 0 in all three rows; the output MLIR identical in all three (sha256
`c0cdf4d5e4bade12...`); the guest's stdout identical once the row directory and GC timing lines are
left out.

Caches the warm row hit (its `--verbose` lines): the program cache (`program 4342336b1680: hit (module
plan facts externs), manifest of 24547 entries, module loaded in the background (4.008 s)`; 4 waits,
12.88 s waiting summed over threads); unit objects `20431 hits (7298 speculative, 2395 tier), 4306
misses, 38 stored`; manifest `20335 hits, 4402 misses (4032 keys reused)`. The fill row: program
miss (stored after start), 24,672 unit misses, 20,442 stored; the cache dir holds 272.0 MB after it.

Other report rows (cold / warm): units lowered after main 48.55 s summed over threads / 2.67 s;
speculative units lowered 17,393 (51.62 s) / 11,563 (25.38 s); speculative units unused 4,245 /
4,266; JIT link + load 3.51 s / 2.95 s; MLIR parse + verify 1.21 s / 7 ms; MLIR lowering pipeline
5.69 s / (cached). Tiering (cold): 2,406 units tiered up (34.27 s lowering and linking summed over
the 2 tier threads), 5 loop entries armed, "0 first calls into tier-1 code".

## Start-up baseline: the Hello build

`hello.py --workload hello` runs, in a fixed project dir `/tmp/ecorun/jit-opt/meas/P` recreated from
`examples/system/{elm.json,src}` before each row,

```
env -i HOME=$HOME PATH=/usr/bin:/bin LANG=C.UTF-8 /usr/bin/time -v \
  build/runtime/src/codegen/eco-run <CACHE> --verbose --report-lowering --optimize \
    --program-name=eco /tmp/ecorun/jit-opt/keep/compiler.mlir -- \
    make src/Hello.elm --optimize --local-package eco/system=/work/system-kernel \
    --local-package eco/experimental=/work/experimental-kernel --output=<row>/hello.mlir
```

Output check: `hello.mlir` equal across rows and to the recorded reference.

### base-0-hello (2026-12-20)

`eco-run` built from the tree of 2026-12-20 (tiering step 12 built in; sha256 `c5e377b199d47daa...`),
default settings (tiering on, count-loops, swap lazy, 8 compile threads). Raw: `/tmp/ecorun/jit-opt/meas/base-0-hello/`.

| row | load at start | process start to guest main | lazy pauses (total / count / longest) | wall | user+sys CPU | peak RSS |
|---|---|---|---|---|---|---|
| cold (`--no-cache`) | 1.45 | 8.68 s | 14.48 s / 11,170 / 0.223 s | 23.94 s | 129.86 s | 3.38 GiB |
| fill (fresh cache dir) | 1.23 | 8.79 s | 15.08 s / 11,170 / 0.223 s | 24.73 s | 140.99 s | 3.72 GiB |
| warm (same dir) | 1.23 | 0.735 s | 3.03 s / 11,170 / 0.866 s | 4.45 s | 8.75 s | 2.46 GiB |

Outputs: exit status 0 in all three rows; `hello.mlir` identical (sha256 `d71ec2143a8ef29d...`); the
guest's stdout identical once the row directory and the GC timing lines are left out.

Caches the warm row hit (its `--verbose` lines): the program cache (`program 4342336b1680: hit
(module plan facts externs), manifest of 16342 entries, module loaded in the background`; 5 waits for
the background module load, 13.47 s waiting summed over threads), unit objects `11236 hits (225
speculative, 34 tier), 170 misses`, manifest `11005 hits, 401 misses`. The fill row stored 11,236
unit entries; the cache dir holds 215.6 MB after the fill. Tiering: 34 units tiered up in every row,
"0 first calls into tier-1 code" (the Hello build ends before any tier-1 code runs).

Other report rows (cold / warm): units lowered after main 31.66 s summed over threads / 2.35 s;
speculative units lowered 13,243 / 392; JIT link + load 2.40 s / 1.82 s; MLIR parse + verify 1.21 s /
0.007 s; MLIR lowering pipeline 5.74 s / (cached).

## P2 (2026-12-20): the shared profile infrastructure with the spanning-tree counters (L5)

Machine: the same as every row in this file. Intel Xeon 6521P, 24 CPUs, 15 GiB RAM, Docker
container, Linux 6.12, LLVM assertions off. Each row was measured once against the baseline recorded
here, with the quiet gate on and no build running.

### p2-off: the JIT self-compile with every profile switch off (regression check against base-0)

`eco-run` sha256 `1f8ba05e92f11afb...` (the P2 tree), default settings as base-0, with no profile
variable set. Command: `hello.py --label p2-off --workload self --arms cold,warm`. Raw data:
`/tmp/ecorun/jit-opt/01/p2/meas/self/`.

| row | load at start | process start to guest main | lazy pauses (total / count / longest) | wall | user+sys CPU | peak RSS | base-0 wall |
|---|---|---|---|---|---|---|---|
| cold (`--no-cache`) | 0.8 | 8.54 s | 19.74 s / 18,004 | 102.68 s | 293.04 s | 10.13 GiB | 100.28 s (+2.4 %) |
| fill (fresh cache dir) | 1.2 | 8.68 s | 21.03 s / 18,004 | 104.46 s | 308.42 s | 10.47 GiB | 103.42 s (+1.0 %) |
| warm (same dir) | 1.24 | 0.78 s | 3.71 s / 18,003 | 74.96 s | 135.79 s | 9.20 GiB | 74.67 s (+0.4 %) |

Outputs: exit status 0 in every row; the output MLIR is identical in all three rows and equals the
reference (sha256 `c0cdf4d5e4bade12...`); the guest's stdout is identical across rows.

Verdict: **matches base-0 within what one run can show.** No spread is recorded for the self-compile
(base-0 has one run per arm), so the +2.4 % on the cold row cannot be called a regression or noise
from these rows alone. With the switch off, the code paths added by P2 are a field test per request
and a prefix test per external name at link. Tier-0 objects, tier-1 objects and AOT objects are
byte-identical to before (plan 01, As built P2), so the lowered code is the same.

### H3' : spanning-tree counter cost, untiered `-O0`, jit-core

Same binary (`eco-run-tiertest`, sha256 `f73554405f4cd100...`). Each arm ran 26 workloads x 3
processes with `--warmup 1 --runs 5`; the figure is the median of the process medians, and the
geomean is taken over the workloads. Command: `eco-run-tiertest --no-cache --optimize bench.mlir`
(base `-O0`, tiering on, count-loops detector), with `ECO_RUN_TIER_TEST_HOT_CALLS=2^62` so that no
unit ever tiers. The on arm adds `ECO_RUN_TIER_TEST_PROFILE=branches`. The off pass ran first, then
the on pass, once each. Script: `/tmp/ecorun/jit-opt/01/p2/p2-h3-pass.py` (P0.2's `p02-pass.py` with
those changes). Raw data: `/tmp/ecorun/jit-opt/01/p2/meas/h3-{off,on}/pass.json`. Loads at workload
start were 0.9 to 1.49.

**Setup differs from P0.2.** P0.2 ran `eco-run --no-cache -O0 --tier=off` with a scratch patch
active. Profiling records only with tiering on at base level 0 (Design 2), so this pair runs tiering
on with a threshold nothing reaches. Both arms therefore also carry the count-loops unit counters
(CGEN_108), which is a slightly larger denominator than P0.2's. The figures are not comparable
across the two setups beyond the bar itself.

| metric | off | on (branches, Design 2a) | change | recorded spread (this pair) | verdict |
|---|---|---|---|---|---|
| jit-core geomean | 195.54 ms | 199.77 ms | **+2.2 %** | 0.49 % (off pass) / 0.06 % (on pass), per-process geomeans | **H3' passes** (at most 5 %; 2 x spread = 1.0 %, so the result is decided) |

Per workload (on/off), sorted:

| workload | off (ms) | on (ms) | change |
|---|---|---|---|
| spectral-norm | 623 | 619 | -0.6 % |
| base64 | 261 | 260 | -0.4 % |
| mandelbrot | 1353 | 1350 | -0.2 % |
| json | 76 | 76 | 0.0 % |
| set-algebra | 200 | 201 | +0.5 % |
| kernel-callbacks | 178 | 179 | +0.6 % |
| hot-lambda | 485 | 488 | +0.6 % |
| word-freq | 188 | 190 | +1.1 % |
| array-map-captured | 92 | 93 | +1.1 % |
| merkletrees | 266 | 269 | +1.1 % |
| string-search-split-rope | 87 | 88 | +1.1 % |
| list-fold | 74 | 75 | +1.4 % |
| seqdict-int | 126 | 128 | +1.6 % |
| nbody | 187 | 190 | +1.6 % |
| string-append | 123 | 125 | +1.6 % |
| dc-list-mapn | 183 | 186 | +1.6 % |
| matmul | 944 | 960 | +1.7 % |
| cb-list-filter-pap | 226 | 230 | +1.8 % |
| dict | 287 | 294 | +2.4 % |
| list-map | 112 | 116 | +3.6 % |
| hashed-spine | 104 | 108 | +3.8 % |
| bytes-dynamic | 156 | 162 | +3.8 % |
| list-prepend-append | 139 | 145 | +4.3 % |
| fib | 314 | 333 | +6.1 % |
| ctor-tokens | 75 | 80 | +6.7 % |
| binary-trees | 226 | 249 | +10.2 % |

Outputs: every Bench process was `ok`, exit status 0. For reference only, since the setups differ:
P0.2's direct counting measured +11.5 %, with fib at +26 % and hot-lambda at +31 %. The gain over
P0.2 cannot be split between the spanning tree and the PC-relative arena addressing (P0's scratch
patch used absolute 64-bit addresses).

## P3 (2026-12-20): branch hints (profile `branches`), default off

Machine: Intel Xeon 6521P, 24 CPUs, 15 GiB RAM, Docker container, Linux 6.12, LLVM assertions off
(the same as every row in this file). Each label ran once, with the quiet gate on (load < 1.5 before
each row) and no build running.

**Baseline.** With profiling off, P3's objects are byte-identical to P2's: AOT `-O0`/`-O2`, 6,656
eager tier-0 rows and 154 sync tiered rows (plan 01, As built P3). So **p2-off (above) stays the
product baseline**, and no product `p3-off` row was recorded. The profile switch
(`ECO_RUN_TIER_TEST_PROFILE`) reaches only the test host. Both P3 labels therefore ran the same
`eco-run-tiertest` binary (sha256 `01626d9b339c95f3...`; product `eco-run` of this tree:
`e78d231eb45d76d3...`). The off arm is `p3-off-tiertest`.

Commands:

- `hello.py --label p3-off-tiertest --workload self --arms cold,warm --eco-run <tiertest>`
- `hello.py --label p3-branches --workload self --arms cold,warm --eco-run <tiertest> --env ECO_RUN_TIER_TEST_PROFILE=branches`

Raw data: `/tmp/ecorun/jit-opt/01/p3/meas/{p3-off-tiertest,p3-branches}/`.

| row | label | load | to guest main | lazy pauses (total / count / longest) | wall | user+sys CPU | peak RSS | tier-ups | tier-1 lowering+link |
|---|---|---|---|---|---|---|---|---|---|
| cold | off-tiertest | 1.02 | 8.50 s | 20.22 s / 18,004 / 0.25 s | 102.49 s | 292.0 s | 10.17 GiB | 2,406 | 34.37 s |
| cold | branches | 1.16 | 8.62 s | 20.20 s / 18,005 / 0.23 s | 102.15 s (-0.3 %) | 293.0 s | 10.20 GiB | 2,408 | 34.39 s |
| fill | off-tiertest | 1.02 | 8.69 s | 21.25 s / 18,004 / 0.22 s | 106.47 s | 315.3 s | 10.47 GiB | 2,406 | 36.54 s |
| fill | branches | 1.15 | 8.79 s | 21.61 s / 18,005 / 0.24 s | 104.35 s (-2.0 %) | 312.5 s | 10.50 GiB | 2,409 | 35.60 s |
| warm | off-tiertest | 0.92 | 0.81 s | 3.71 s / 18,003 / 0.022 s | 74.98 s | 135.2 s | 9.23 GiB | 2,434 | 0.76 s |
| warm | branches | 1.40 | 0.80 s | 3.81 s / 18,004 / 0.024 s | 76.28 s (+1.7 %) | 142.8 s (+5.7 %) | 9.32 GiB | 2,441 | 5.49 s |

Profile, from the test host's verbose line, `branches` arm:

| row | units profiled (void) | read at tier-up | branch points / classed | lost functions | inconsistent | units with feedback (tier-1 cache hits) | functions matched / mismatched | terminators weighted (units) |
|---|---|---|---|---|---|---|---|---|
| cold | 8,892 (0) | 1,728 | 19,391 / 9,115 | 7 | 13 | 1,429 (0) | 1,912 / 0 | 9,115 (1,429) |
| fill | 8,892 (0) | 1,729 | 19,394 / 9,077 | 7 | 15 | 1,428 (0) | 1,913 / 0 | 9,077 (1,428) |
| warm | 8,892 (0) | 1,724 | 19,374 / 9,136 | 7 | 10 | 1,426 (1,294) | 199 / 0 | 1,516 (132) |

On the warm row, matched and weighted count only the 132 units lowered again; cache hits report none.

**K1 (`tier-warm-rate`, warm row: tier-1 cache hits / tier-ups):**

| arm | K1 |
|---|---|
| off-tiertest | 98.4 % (2,396 / 2,434) |
| branches | 92.9 % (2,267 / 2,441) |

With `branches`, 132 of the 1,426 units with feedback (9.3 %) got a different quantised key
between the fill and warm runs and were lowered again. That is the +4.7 s of warm tier-1 lowering.

Outputs: exit status 0 in all six rows. The output MLIR is identical in every row and equals the
reference (`c0cdf4d5e4bade12...`).

**Verdict: none yet.** The keep/drop judgement against H1/H2/K1 is for plan 01's evaluation round.
On the self-compile, `branches` against off is -0.3 % cold, -2.0 % fill and +1.7 % warm in wall. No
spread is recorded for the self-compile, so these differences are undecided (R-H). The warm row is
the one above H2's 1 %, and its CPU (+5.7 %) and K1 drop point the same way.

For information only (not a spread, not a rerun by design): an earlier `p3-off-tiertest` row ran on
the pre-fix test host, whose off-path objects are identical. It measured 102.89 / 104.71 / 74.83 s
(cold / fill / warm). Its `branches` row stopped in the cold arm with exit 125 on the all-lost bug
(plan 01, As built P3), and that row was discarded
(`/tmp/ecorun/jit-opt/01/p3/meas/p3-{off-tiertest-discarded-binary1,branches-failed-1}/`).

## P3.5 (2026-12-20): feedback key stability

Machine: Intel Xeon 6521P, 24 CPUs, 15 GiB RAM, Docker container, Linux 6.12, LLVM assertions off
(the same as every row in this file). Plan 01 Design 5a and "As built: P3.5".

### Diagnosis (two diagnostic runs, not timed rows)

`hello.py --label p35-diag --workload self --arms warm --eco-run <tiertest> --env
ECO_RUN_TIER_TEST_PROFILE=branches --env ECO_RUN_UNIT_LOG=.../log/{row}` on a test host with P3's
quantisation plus the new `feedback.txt` dump (per unit read: the counter word at the snapshot, the
verdict and snapshot times, the layout, the raw words, the text, the digest). Raw data:
`/tmp/ecorun/jit-opt/01/p35/diag/`. The offline replay (`/tmp/ecorun/jit-opt/01/p35/replay.py`)
reproduces the recorded texts exactly (0 differences over 3,448 snapshots).

1,724 units were read for tier-up in both runs; 1,430 had feedback in either; **128 (9.0 %) changed
text** (P3's measured row: 132 of 1,426).

Cause of each changed text (P3's rule; a unit may have several causes; primary = first of layout,
toggle, minimum, never/cold, 2 %, 90 %):

| cause | units (any) | share | units (primary) | share |
|---|---|---|---|---|
| 2 % edge (cold/even) | 59 | 46.1 % | 46 | 35.9 % |
| 90 % edge (even/likely; all but one turn a point weighted/unweighted) | 39 | 30.5 % | 23 | 18.0 % |
| never/cold (count 0 against at least 1) | 29 | 22.7 % | 22 | 17.2 % |
| 64-sample minimum crossed | 21 | 16.4 % | 20 | 15.6 % |
| function inconsistent in one run only | 17 | 13.3 % | 17 | 13.3 % |
| layout or hash change | 0 | 0 | 0 | 0 |
| other (a larger shift) | 1 | 0.8 % | 0 | 0 |

The inconsistent functions had deficits of 1 to 8 counts (frames in flight, a snapshot not atomic
across words) against edges of 10^3 to 3 x 10^5.

Timing. Counter word at the snapshot over the threshold (102,400): median 1.03 (fill) and 1.02
(warm), p90 1.64 / 1.63. Verdict to snapshot: median 0.4 / 0.3 ms, p90 **44.4 ms (fill) / 0.6 ms
(warm)**, max 2.1 / 2.5 s. Changed share by the ratio of a unit's counter words (larger / smaller,
fill against warm): below 1.05, 25 of 985 units (2.5 %); 1.05 to 1.25, 31 of 215 (14.4 %); 1.25 to
2, 43 of 157 (27.4 %); 2 and above, 29 of 73 (39.7 %). Units read within 2 ms of their verdict in
both runs: 45 of 835 changed (5.4 %); the others 83 of 595 (14.0 %). So timing drives most of it,
and the quantisation's two edges per two-way branch (90 % and 98 %) double the exposure.

### Candidates (replayed offline over the recorded words)

"Changed" counts units whose text differs fill against warm (those miss the cache); "small-lag" is
the subset read within 2 ms of the verdict in both runs, the estimate for (e). Points and units are
the fill run's weighted terminators and units with feedback, against P3's rule.

| candidate | changed, all (of ~1,430) | with slack | small-lag (of 835), with slack | points vs P3 | units vs P3 |
|---|---|---|---|---|---|
| P3: never 0, cold < 2 %, likely > 90 %, min 64 | 128 | 117 | 40 | 0 | 0 |
| (a) never merged into cold | 111 | 100 | 34 | 0 | 0 |
| (a') never = count <= 2 | 120 | 109 | 37 | 0 | 0 |
| (b) min 16 / 256 / 1,024 / 4,096 | 124 / 125 / 122 / 134 | 112 / 114 / 111 / 122 | 37 / 38 / 40 / 46 | +4.0 / -6.1 / -14.8 / -31.1 % | +0.1 / -0.1 / -0.2 / -0.7 % |
| (c) 4 classes, cold < 5 %, likely > 95 % | 96 | 87 | 29 | -7.3 % | -2.1 % |
| (c) 3 classes, rare < 1 %, likely > 99 % | 79 | 65 | 29 | -20.2 % | -12.3 % |
| (c) likely only (> 90 %; the rest cold) | 70 | 59 | 16 | -2.9 % | -3.6 % |
| (c) one edge, rare < 5 %, likely > 95 % | 79 | 70 | 23 | -7.1 % | -2.0 % |
| **(a+c) one edge, rare < 10 %, likely > 90 % (built)** | - | **72** | **23** | **+1.0 %** | **+0.4 %** |
| (a+b+c) 3 classes, rare < 5 %, likely > 95 %, min 1,024 | 80 | 69 | 23 | -21.7 % | -2.5 % |

"With slack": a flow deficit of at most 16 + (largest counted word) / 1,024 is clamped and the
function stays usable (removes every toggle in this pair). (d) normalisation: nothing to normalise
once the snapshot is at the verdict; the residual jitter is the counter's overshoot within one
monitor period. (e) predicted from the small-lag subset: about 2.8 % of units with feedback change
(23 of 835), against 9.0 % with P3.

What the built rule blurs against P3 (fill run, 9,283 points weighted by P3 with slack): 1,626 keep
their classes; 5,932 only turn a never-taken successor from weight 1 into 2^10; **1,504 two-way
branches at 90-98 % go from (likely, even) 2^20 : 2^16 to (likely, cold) 2^20 : 2^10 (skew
overstated)**; 221 other switch points change classes; 69 points gain a weight (a 2-10 % case among
even ones); none loses its weight.

(f) cache-assisted hysteresis, estimated on the same pair with the built rule but without (e): of
the 72 changed units, 26 (band 25 %) or 30 (band 50 %) would have fitted the other run's classes.
Not built (As built: P3.5).

### Measured: `p35-branches` (one run per arm, quiet gate on, no build running)

Binary: `eco-run-tiertest` sha256 `a0d6bf5ae1056913...`. Command: `hello.py --label p35-branches
--workload self --arms warm --eco-run <tiertest> --env ECO_RUN_TIER_TEST_PROFILE=branches` (fill,
then warm on that cache). Raw data: `/tmp/ecorun/jit-opt/01/p35/meas/p35-branches/`. Compared with
P3's rows above (same machine).

| row | label | load | to guest main | lazy pauses (total / count / longest) | wall | user+sys CPU | peak RSS | tier-ups | tier-1 lowering+link |
|---|---|---|---|---|---|---|---|---|---|
| fill | p3 off-tiertest | 1.02 | 8.69 s | 21.25 s / 18,004 / 0.22 s | 106.47 s | 315.3 s | 10.47 GiB | 2,406 | 36.54 s |
| fill | p3 branches | 1.15 | 8.79 s | 21.61 s / 18,005 / 0.24 s | 104.35 s | 312.5 s | 10.50 GiB | 2,409 | 35.60 s |
| fill | **p35 branches** | 0.82 | 8.67 s | 21.96 s / 18,004 / 0.22 s | 105.09 s | 315.1 s | 10.48 GiB | 2,413 | 36.91 s |
| warm | p3 off-tiertest | 0.92 | 0.81 s | 3.71 s / 18,003 / 0.022 s | 74.98 s | 135.2 s | 9.23 GiB | 2,434 | 0.76 s |
| warm | p3 branches | 1.40 | 0.80 s | 3.81 s / 18,004 / 0.024 s | 76.28 s | 142.8 s | 9.32 GiB | 2,441 | 5.49 s |
| warm | **p35 branches** | 1.00 | 0.82 s | 3.87 s / 18,003 / 0.023 s | **74.70 s** | **137.2 s** | 9.27 GiB | 2,444 | **1.97 s** |

Warm p35 against p3 branches: wall -2.1 %, CPU -3.9 %, tier-1 lowering -3.52 s. Against p3
off-tiertest: wall -0.4 %, CPU +1.5 %, tier-1 lowering +1.21 s. One run per arm and no recorded
spread for the self-compile: none of the wall differences is decided (R-H).

Profile (verbose line):

| row | units profiled (void) | read at tier-up | branch points / classed | lost | inconsistent | units with feedback (tier-1 hits) | matched / mismatched | terminators weighted (units) |
|---|---|---|---|---|---|---|---|---|
| fill | 8,891 (0) | 1,733 | 19,402 / 9,317 | 7 | 0 | 1,446 (0) | 1,947 / 0 | 9,317 (1,446) |
| warm | 8,891 (0) | 1,727 | 19,380 / 9,307 | 7 | 0 | 1,443 (1,412) | 51 / 0 | 332 (31) |

P3's fill row had 9,077 terminators weighted in 1,428 units and 15 inconsistent functions.

**K1 (`tier-warm-rate`, warm row):**

| arm | K1 |
|---|---|
| p3 off-tiertest | 98.4 % (2,396 / 2,434) |
| p3 branches | 92.9 % (2,267 / 2,441) |
| **p35 branches** | **97.2 % (2,375 / 2,444)** |

31 of 1,443 units with feedback (2.1 %) were lowered again on the warm row, against 132 of 1,426
(9.3 %) with P3. The replay predicted about 2.8 %.

Outputs: exit status 0 in both rows; the output MLIR is identical in both and equals the reference
(`c0cdf4d5e4bade12...`).

## P4 (2026-12-21): target feedback and guarded inlining (profile `all`), default off

Machine: Intel Xeon 6521P, 24 CPUs, 15 GiB RAM, Docker container, Linux 6.12, LLVM assertions off.
One label, run once, with the quiet gate on and no build running.

**Baseline.** With P4 off, the objects are byte-identical to P3.5's:
- AOT `-O0`/`-O2`;
- 6,657 eager tier-0 rows;
- 157 sync tiered rows.

(Plan 01, As built P4.) So `p35-branches` above stays the baseline. For the cold row, which
p35 did not run, the baseline is P3's `branches` row.

Binary: `eco-run-tiertest` sha256 `782a09e1c3a43ed5...`. Command: `hello.py --label p4-all --workload
self --arms cold,warm --eco-run <tiertest> --env ECO_RUN_TIER_TEST_PROFILE=all`. Raw data:
`/tmp/ecorun/jit-opt/01/p4/meas/`.

| row | label | load | to guest main | lazy pauses (total / count / longest) | wall | user+sys CPU | peak RSS | tier-ups | tier-1 lowering+link |
|---|---|---|---|---|---|---|---|---|---|
| cold | p3 branches | 1.16 | 8.62 s | 20.20 s / 18,005 / 0.23 s | 102.15 s | 293.0 s | 10.20 GiB | 2,408 | 34.39 s |
| cold | **p4 all** | 0.49 | 8.62 s | 20.33 s / 18,004 / 0.23 s | 101.29 s (-0.8 %) | 292.8 s | 10.25 GiB | 2,329 | 34.67 s |
| fill | p35 branches | 0.82 | 8.67 s | 21.96 s / 18,004 / 0.22 s | 105.09 s | 315.1 s | 10.48 GiB | 2,413 | 36.91 s |
| fill | **p4 all** | 1.44 | 8.69 s | 22.08 s / 18,004 / 0.24 s | 104.61 s (-0.5 %) | 313.5 s | 10.33 GiB | 2,329 | 35.46 s |
| warm | p35 branches | 1.00 | 0.82 s | 3.87 s / 18,003 / 0.023 s | 74.70 s | 137.2 s | 9.27 GiB | 2,444 | 1.97 s |
| warm | **p4 all** | 1.49 | 0.73 s | 3.72 s / 18,003 / 0.024 s | 75.36 s (+0.9 %) | 138.5 s (+0.9 %) | 9.33 GiB | 2,372 | 2.56 s |

There is one run per arm and no recorded spread for the self-compile, so none of the wall
differences is decided (R-H). The fill and warm rows started at loads of 1.44 and 1.49, just under
the gate.

Profile, from the verbose line:

| row | units profiled | read at tier-up | terminators weighted (units) | sites (with samples) | sites with arms | arms | emitted | inlined | units with feedback (tier-1 hits) |
|---|---|---|---|---|---|---|---|---|---|
| cold | 9,669 | 1,839 | 9,302 (1,446) | 554 (449) | 449 | 519 | 508 | 503 | 1,572 (0) |
| fill | 9,669 | 1,838 | 9,307 (1,445) | 554 (449) | 449 | 518 | 507 | 502 | 1,570 (0) |
| warm | 9,669 | 1,834 | 646 (49) | 555 (449) | 449 | 519 | 7 | 7 | 1,569 (1,518) |

On the warm row, emitted and inlined count only the units that were lowered again. "Units profiled"
grows from p35's 8,891, because `all` also profiles units that have sites but no branch.

**G3 (tier-1 object bytes).** Tier-1 (`HotUnit`) objects in the cache after the fill and warm
rows, summed with `eco-run-cache-tool info` (`/tmp/ecorun/jit-opt/01/p4/hotbytes.sh`):

| label | objects | bytes | per object |
|---|---|---|---|
| p35 branches | 2,482 | 13,877,752 | 5,591 |
| p4 all | 2,433 | 14,157,992 | 5,819 |
| change | | **+2.0 %** | +4.1 % |

This is within G3's 10 %. Tier-0 objects (test host only, with the site probes) grew from
129,191,640 to 134,167,576 bytes (+3.9 %).

**K1 (`tier-warm-rate`, warm row):**

| arm | K1 |
|---|---|
| p3 off-tiertest | 98.4 % (2,396 / 2,434) |
| p35 branches | 97.2 % (2,375 / 2,444) |
| **p4 all** | **95.6 % (2,268 / 2,372)** |

On the warm row, 51 of 1,569 units with feedback were lowered again, against 31 of 1,443 for p35.
The site lines add about 20 changed keys. Which texts changed was not recorded: the row had no unit
log.

Outputs: exit status 0 in all three rows. The output MLIR is identical in all three and equals the
reference (`c0cdf4d5e4bade12...`).

**Verdict: none yet.** The G1-G3/K1 keep or drop judgement is for plan 01's evaluation round. G1
(jit-core held-out) was not measured, and `p4-targets` was not run.


## Evaluation round (2026-12-21): the comprehensive run at the end of plan 01 (U18)

**Machine (every row):** Intel Xeon 6521P, 24 CPUs, 15 GiB RAM, Docker container, Linux 6.12, LLVM
assertions off. **One binary for every timed row:** `eco-run-tiertest` sha256 `782a09e1c3a43ed5...`
(the P4 binary; checked equal before and after the round). One run per arm, quiet gate (1-minute
load < 1.5) before each row and each jit-core workload, no build and no other job during the rows
(09:45 to 11:31 UTC). Every output checked: all self-compile rows equal the reference
`c0cdf4d5e4bade12...`; every Hello row equals `d71ec2143a8ef29d...`; every Bench process `ok`.
Driver `/tmp/ecorun/jit-opt/01/eval-bin/run-all.sh`; raw data `/tmp/ecorun/jit-opt/01/eval-meas/`.
Arms are the test-host switch `ECO_RUN_TIER_TEST_PROFILE` (`off` = unset).

### Noise record (the R-H spread used below)

No spread was recorded for the self-compile on this machine, so the round ran **one extra `off`
self-compile (`eval-self-off-noise`), as a spread record only** (not a rerun of an `on` arm, and not
used as a baseline). The spread is |off1 - off2| / mean:

| row | off1 | off2 (noise) | spread | 2 x spread |
|---|---|---|---|---|
| cold wall | 102.43 s | 101.20 s | 1.2 % | 2.4 % |
| fill wall | 103.01 s | 103.96 s | 0.9 % | 1.8 % |
| warm wall | 74.50 s | 73.83 s | 0.9 % | 1.8 % |
| warm CPU | 135.36 s | 135.39 s | 0.0 % | |
| fill CPU | 306.06 s | 312.63 s | 2.1 % | |
| K1 | 98.4 % (2,397 / 2,435) | 98.4 % (2,397 / 2,435) | 0 | |

The Hello build has no recorded spread (one off row). For Bench jit-core the spread is the
within-pass spread of the baseline pass, as the plan says: the per-process geomean spread
(max - min over the three processes' geomeans, over the mean) of the held-out half.

### JIT self-compile, cold and warm (with a fill)

`hello.py --workload self --arms cold,warm --eco-run <tiertest> [--env ECO_RUN_TIER_TEST_PROFILE=<arm>]`.

| row | arm | load | to guest main | lazy pauses (total / count) | wall | vs off | user+sys CPU | peak RSS | tier-ups | tier-1 lowering+link |
|---|---|---|---|---|---|---|---|---|---|---|
| cold | off | 1.09 | 8.70 s | 19.70 s / 18,004 | 102.43 s | | 291.7 s | 10.24 GiB | 2,405 | 35.94 s |
| cold | off (noise) | 1.22 | 8.74 s | 19.55 s / 18,004 | 101.20 s | -1.2 % | 289.8 s | 10.18 GiB | 2,406 | 33.92 s |
| cold | branches | 1.43 | 8.76 s | 20.56 s / 18,004 | 102.41 s | -0.0 % | 290.7 s | 10.17 GiB | 2,413 | 34.20 s |
| cold | all | 1.03 | 8.71 s | 20.16 s / 18,004 | 103.32 s | +0.9 % | 293.1 s | 10.21 GiB | 2,329 | 34.07 s |
| cold | targets | 0.95 | 8.69 s | 20.13 s / 18,004 | 100.43 s | -2.0 % | 288.4 s | 10.25 GiB | 2,322 | 34.30 s |
| fill | off | 1.34 | 8.82 s | 21.22 s / 18,004 | 103.01 s | | 306.1 s | 10.46 GiB | 2,406 | 35.02 s |
| fill | off (noise) | 1.15 | 8.83 s | 21.33 s / 18,004 | 103.96 s | +0.9 % | 312.6 s | 10.42 GiB | 2,406 | 35.40 s |
| fill | branches | 1.28 | 8.69 s | 21.93 s / 18,004 | 104.60 s | +1.5 % | 312.4 s | 10.48 GiB | 2,413 | 35.36 s |
| fill | all | 1.06 | 8.73 s | 21.96 s / 18,004 | 102.10 s | -0.9 % | 308.2 s | 10.50 GiB | 2,329 | 35.24 s |
| fill | targets | 0.92 | 8.72 s | 21.55 s / 18,004 | 102.72 s | -0.3 % | 309.5 s | 10.51 GiB | 2,321 | 36.77 s |
| warm | off | 0.99 | 0.82 s | 3.54 s / 18,003 | 74.50 s | | 135.4 s | 9.22 GiB | 2,435 | 0.74 s |
| warm | off (noise) | 1.22 | 0.72 s | 3.55 s / 18,003 | 73.83 s | -0.9 % | 135.4 s | 9.17 GiB | 2,435 | 0.78 s |
| warm | branches | 1.37 | 0.76 s | 3.70 s / 18,003 | 75.89 s | +1.9 % | 139.4 s | 9.19 GiB | 2,443 | 1.94 s |
| warm | all | 0.93 | 0.74 s | 3.77 s / 18,003 | 76.28 s | +2.4 % | 140.3 s | 9.23 GiB | 2,372 | 2.67 s |
| warm | targets | 0.98 | 0.73 s | 3.58 s / 18,003 | 74.52 s | +0.0 % | 135.5 s | 9.12 GiB | 2,360 | 0.82 s |

`all` against `branches` (G2's baseline): cold +0.9 %, fill -2.4 %, warm +0.5 %.

**K1** (warm row: tier-1 cache hits / tier-ups): off 98.4 % (2,397 / 2,435), branches **96.9 %**
(2,368 / 2,443), all **95.7 %** (2,270 / 2,372), targets **97.7 %** (2,305 / 2,360).

Profile (verbose line, fill rows): branches 9,311 terminators weighted in 1,447 units, 0 mismatched,
0 inconsistent; all 9,317 weighted, 554 sites (449 with samples and arms), 518 arms; targets 312
units with feedback, the same 554 / 449 / 518 sites and arms.

**G3** (tier-1 `HotUnit` object bytes in the cache after fill and warm, `p4/hotbytes.sh`): off
13,383,952 (2,444 objects); branches 13,856,568 (2,488); all 14,262,408 (2,431); targets
13,496,128 (2,376). **all / branches +2.9 %**; targets / off +0.8 %.
The noise `off` row's cache holds the same 2,444 tier-1 objects and 13,383,952 bytes as off1, so the
spread of this metric is 0.

### Hello build (start-up row), cold and warm

| row | arm | load | to guest main | lazy pauses | wall | change | CPU | peak RSS |
|---|---|---|---|---|---|---|---|---|
| cold | off | 1.41 | 8.65 s | 14.14 s / 11,170 | 23.69 s | | 128.0 s | 3.42 GiB |
| cold | all | 1.17 | 8.71 s | 14.60 s / 11,170 | 24.18 s | +2.1 % | 131.5 s | 3.43 GiB |
| fill | off | 1.01 | 8.75 s | 15.41 s / 11,170 | 25.00 s | | 141.7 s | 3.69 GiB |
| fill | all | 1.20 | 8.70 s | 15.42 s / 11,170 | 24.98 s | -0.1 % | 142.4 s | 3.77 GiB |
| warm | off | 1.09 | 0.72 s | 2.94 s / 11,170 | 4.39 s | | 8.18 s | 2.47 GiB |
| warm | all | 1.12 | 0.72 s | 2.77 s / 11,170 | 4.27 s | -2.7 % | 8.25 s | 2.50 GiB |

34 units tier on the cold and fill rows of both arms. No Hello spread is recorded (R-H).

### Bench jit-core, steady state, tiered

`/tmp/ecorun/jit-opt/01/eval-bin/jitcore-pass.py <out> tiered [ECO_RUN_TIER_TEST_PROFILE=<arm>]`:
the tiering series' W4 shape (26 workloads x 3 processes, `--warmup 1 --runs 5`), as P2's H3' pass,
on `eco-run-tiertest --no-cache --optimize bench.mlir` with default tiering (count-loops, hot
102,400 calls). Figure: median of the process medians; geomean over the held-out half (H, the 11
workloads of tiering 09 Design 1's split) and over all 26. Loads at workload start 0.91 to 1.49.

| pass | geomean H | change | geomean all 26 | per-process geomeans, H | spread H |
|---|---|---|---|---|---|
| off | 73.61 ms | | 87.96 ms | 73.69 / 73.59 / 72.90 | 1.08 % |
| branches | 72.57 ms | **-1.41 %** vs off | 85.44 ms (-2.87 %) | 74.48 / 72.73 / 72.29 | 2.99 % |
| all | 72.21 ms | **-0.50 %** vs branches (-1.90 % vs off) | 86.35 ms (+1.07 % vs branches) | 73.76 / 71.62 / 72.54 | 2.96 % |
| targets | 73.62 ms | +0.01 % vs off | 87.75 ms (-0.24 %) | 71.46 / 75.05 / 73.89 | 4.89 % |

G1's generic-share workloads (P0.6), `all` against `branches`: bytes-dynamic -0.9 %,
array-map-captured 0.0 %, kernel-callbacks -2.8 %; geomean -1.2 %. Worst H workload: branches/off
base64 +2.7 %; all/branches ctor-tokens +4.0 %. The baseline pass's per-workload spread on H has a
median of 6.5 % (max 17.1 %, nbody): Bench processes at this size are noisy one by one.

| workload | half | off | branches | all | targets | branches/off | all/branches | targets/off | off spread |
|---|---|---|---|---|---|---|---|---|---|
| binary-trees | T | 108 | 107 | 108 | 109 | -0.9 % | +0.9 % | +0.9 % | 3.7 % |
| list-map | H | 62 | 62 | 62 | 64 | +0.0 % | +0.0 % | +3.2 % | 6.5 % |
| list-fold | T | 59 | 44 | 54 | 58 | -25.4 % | +22.7 % | -1.7 % | 12.2 % |
| list-prepend-append | H | 66 | 63 | 63 | 63 | -4.5 % | +0.0 % | -4.5 % | 9.3 % |
| dict | T | 148 | 148 | 146 | 147 | +0.0 % | -1.4 % | -0.7 % | 1.4 % |
| set-algebra | H | 115 | 118 | 115 | 112 | +2.6 % | -2.5 % | -2.6 % | 8.0 % |
| merkletrees | T | 185 | 176 | 189 | 190 | -4.9 % | +7.4 % | +2.7 % | 8.6 % |
| ctor-tokens | H | 26 | 25 | 26 | 28 | -3.8 % | +4.0 % | +7.7 % | 3.8 % |
| hashed-spine | T | 44 | 44 | 46 | 46 | +0.0 % | +4.5 % | +4.5 % | 2.3 % |
| kernel-callbacks | T | 105 | 108 | 105 | 106 | +2.9 % | -2.8 % | +1.0 % | 9.8 % |
| hot-lambda | H | 103 | 99 | 98 | 102 | -3.9 % | -1.0 % | -1.0 % | 2.9 % |
| cb-list-filter-pap | T | 68 | 59 | 58 | 69 | -13.2 % | -1.7 % | +1.5 % | 2.9 % |
| array-map-captured | H | 28 | 28 | 28 | 29 | +0.0 % | +0.0 % | +3.6 % | 3.5 % |
| dc-list-mapn | T | 69 | 68 | 63 | 67 | -1.4 % | -7.4 % | -2.9 % | 91.3 % |
| fib | T | 142 | 141 | 142 | 141 | -0.7 % | +0.7 % | -0.7 % | 0.7 % |
| nbody | H | 110 | 103 | 106 | 103 | -6.4 % | +2.9 % | -6.4 % | 17.1 % |
| mandelbrot | T | 201 | 201 | 201 | 201 | +0.0 % | +0.0 % | +0.0 % | 0.0 % |
| spectral-norm | H | 98 | 98 | 98 | 98 | +0.0 % | +0.0 % | +0.0 % | 0.0 % |
| matmul | T | 124 | 119 | 127 | 111 | -4.0 % | +6.7 % | -10.5 % | 1.6 % |
| string-append | T | 87 | 88 | 85 | 86 | +1.1 % | -3.4 % | -1.1 % | 5.7 % |
| string-search-split-rope | H | 74 | 74 | 73 | 74 | +0.0 % | -1.4 % | +0.0 % | 2.7 % |
| json | T | 73 | 74 | 75 | 74 | +1.4 % | +1.4 % | +1.4 % | 1.4 % |
| base64 | H | 110 | 113 | 106 | 111 | +2.7 % | -6.2 % | +0.9 % | 10.1 % |
| word-freq | T | 116 | 119 | 116 | 116 | +2.6 % | -2.5 % | +0.0 % | 1.7 % |
| bytes-dynamic | H | 111 | 109 | 108 | 111 | -1.8 % | -0.9 % | +0.0 % | 10.9 % |
| seqdict-int | T | 105 | 93 | 104 | 105 | -11.4 % | +11.8 % | +0.0 % | 29.4 % |

(ms; "off spread" = (max - min) / mean of the off pass's three process medians.)

**K1 on 3 jit-core workloads** (count only, not timed; `eval-bin/k1-jitcore.py`: a warm pair per
workload and arm on a fresh `--cache-dir`): bytes-dynamic 12/12 tier-ups hit in every arm;
array-map-captured 9/9 (targets 8/9); kernel-callbacks 18/18 (off, branches), 15/15 (all, targets).
Every arm >= 88.9 %.

### Bench jit-core untiered `-O0` (H3, on the final binary)

`jitcore-pass.py <out> untiered [ECO_RUN_TIER_TEST_PROFILE=branches]` (P2's H3' setup:
`ECO_RUN_TIER_TEST_HOT_CALLS=2^62`, nothing tiers). Geomean over all 26 workloads (H3' is read on
the whole list, as in P2): off 195.53 ms, branches 199.63 ms, **+2.09 %**; spread of the off pass
(per-process geomeans) 0.81 %. Held-out half: +1.54 %. P2 measured +2.2 % before P3.5.

| workload | off (ms) | branches (ms) | change |
|---|---|---|---|
| list-map | 116 | 114 | -1.7 % |
| spectral-norm | 623 | 619 | -0.6 % |
| mandelbrot | 1352 | 1349 | -0.2 % |
| list-fold | 74 | 74 | +0.0 % |
| set-algebra | 201 | 201 | +0.0 % |
| json | 75 | 75 | +0.0 % |
| base64 | 261 | 261 | +0.0 % |
| seqdict-int | 127 | 127 | +0.0 % |
| hot-lambda | 486 | 488 | +0.4 % |
| string-append | 123 | 124 | +0.8 % |
| hashed-spine | 106 | 107 | +0.9 % |
| dict | 289 | 292 | +1.0 % |
| array-map-captured | 93 | 94 | +1.1 % |
| string-search-split-rope | 87 | 88 | +1.1 % |
| matmul | 944 | 958 | +1.5 % |
| word-freq | 187 | 190 | +1.6 % |
| cb-list-filter-pap | 226 | 230 | +1.8 % |
| nbody | 188 | 192 | +2.1 % |
| kernel-callbacks | 176 | 180 | +2.3 % |
| dc-list-mapn | 182 | 187 | +2.7 % |
| bytes-dynamic | 157 | 163 | +3.8 % |
| merkletrees | 265 | 276 | +4.2 % |
| list-prepend-append | 139 | 145 | +4.3 % |
| fib | 314 | 333 | +6.1 % |
| ctor-tokens | 75 | 80 | +6.7 % |
| binary-trees | 213 | 247 | +16.0 % |

### AOT: byte identity instead of timing rows

Plan 01 changes no AOT output: P1 (the only part that would) was not built, and every other part
lives in the JIT's tier-0 / tier-1 lowering behind the test-host switch. On the final tree
(`eco-boot-native` sha256 `420f704e9afbb6d5...`) the AOT objects (`--emit=obj`) were compared with
the pre-plan binary (`/tmp/ecorun/jit-opt/01/p2/bin-base/eco-boot-native`, sha256
`ee4ce6a056e4258d...`) and P2's recorded pre-plan Bench hashes:

| input | level | sha256 (final = pre-plan) |
|---|---|---|
| Bench `bench.mlir` | `-O0` | `18dc6b91606ee5a1ab8ccb4f39d4f67036009b070b7d724fbf5d65f95c3c6a33` (= P2 `hash-base/aot-O0.o`) |
| Bench `bench.mlir` | `-O2` | `b8d502be4af437b0d540124f15c402e63b0adfc5bfbef08dbfa3c3463f2aa591` (= P2 `hash-base/aot-O2.o`) |
| compiler `compiler.mlir` | `-O0` | `184bab4774637ebb9c2186bdb9262396b5ea432f7e8b47cb49a42b4772211358` (= pre-plan binary's) |
| compiler `compiler.mlir` | `-O2` | `819f981d2de9476f8fc0945d6afc28f3e872f42e3fd48a94caf5b6f4e754e430` (= pre-plan binary's) |

With identical objects an AOT Bench or AOT self-build timing row could only measure noise, so none
was run. (No compiler source changed, so the compiler MLIR is unchanged too.) Hashes:
`/tmp/ecorun/jit-opt/01/eval-aot/sha256.txt`.

### Two P4 loose ends (not timed)

- **pick5's tier-1 refusal predates plan 01.** A standalone copy of the fixture's `pick5`
  (`/tmp/ecorun/jit-opt/01/eval-taskA/pick5.mlir`) lowered by `eco-native-lower-check -O0
  --unit-max-ops=1 --hot-all`, **with no profiling and no feedback**: `tier-1 object refused
  (CGEN_107): writable data section .data.rel.ro..Lswitch.table.pick5`. LLVM's `-O2` turns the
  if-chain over five globals into a lookup table of relocated pointers, which CGEN_107's hot-object
  check refuses. A tiering limitation (CGEN_107 / tiering step 02), not plan 01's.
- **Fewer tier-ups under `all` (2,413 -> 2,329): confirmed, inlined arms take the targets' entries.**
  One diagnostic `all` cold run with a unit log (`/tmp/ecorun/jit-opt/01/eval-diag/all/`, not
  timed; output equal to the reference) against P3.5's diagnostic `branches` log (same plan hash
  `9d342357ad7f58ca`): 86 units tier under `branches` and not under `all`, 5 the other way. **84
  of the 86 are arm entries (`__closure_sat_*`, 67) or their targets** named by the run's feedback
  sites; their counter values at exit fell to a median 0.41 x. The 5 that tier only under `all` are
  not arm targets and their counts rose (median 2.1 x). Script: `eval-diag/tierdiff.py`.

### Verdicts (keep rules applied as written; details in plan 01, "Evaluation round")

| bar | threshold | measured | 2 x recorded spread | verdict |
|---|---|---|---|---|
| H1 (branches vs off, jit-core H geomean) | >= 2 % better, none worse > 3 % | -1.41 %; worst base64 +2.7 % | 2.16 % (geomean), ~13 % (per workload, median) | **inconclusive** (R-H); the point estimate is short of 2 % |
| H2 (self-compile, branches vs off) | not worse > 1 % | cold -0.0 %, fill +1.5 %, warm +1.9 % | 2.4 / 1.8 / 1.8 % | **inconclusive**; Hello not run with branches this round (no Hello spread either) |
| H3 (untiered -O0, branches vs off) | <= 5 % slower | +2.09 % | 1.62 % | **pass** |
| K1 (branches) | >= 80 % | self 96.9 %; jit-core 100 / 100 / 100 % | 0 | **pass** |
| G1 (all vs branches) | >= 2 % (H) or >= 5 % (generic three), none worse > 3 % | H -0.50 %; generic three -1.2 %; worst ctor-tokens +4.0 % | 5.98 % (geomean of the branches pass) | **inconclusive**; the point estimates are short of both thresholds |
| G2 (all vs branches self-compile; all vs off Hello) | not worse > 1 % | self +0.9 / -2.4 / +0.5 %; Hello +2.1 / -0.1 / -2.7 % | self 2.4 / 1.8 / 1.8 %; Hello none | **inconclusive** |
| G3 (tier-1 bytes, all vs branches) | <= +10 % | +2.9 % | 0 | **pass** |
| K1 (all) | >= 80 % | self 95.7 %; jit-core 100 / 100 / 100 % | 0 | **pass** |

Keep rules: P3 (H) and P4 (G) each have an inconclusive bar, so each is "record, user decides".
Neither part is dropped; both stay default off (U18, OQ6).

## U20: P3 removed, P4 default on (2026-12-21)

User ruling U20 (`plans/jit-runtime-opt.md`): P3's code removed, P4 on by default in `eco-run`
(`ECO_RUN_TIER_PROFILE=off|on`, default `on`). Plan 01, As built "U20", has the change.

**Machine (every row of this section):** Intel Xeon 6521P, 24 CPUs, 15 GiB RAM, Docker container,
Linux 6.12. Every row ran once, under `/tmp/ecorun/jit-opt/measure.lock` with the quiet gate
(1-min load < 1.5).

**Arms:**
- **before:** the pre-change binaries, profiling off, which was their default:
  `/tmp/ecorun/jit-opt/u20/bin-before/`, `eco-run` sha256 `330e57a4...` and
  `eco-run-tiertest` `a1012044...`.
- **new:** the new binaries at their default, profile on: `eco-run` `e5ef8af5...` and
  `eco-run-tiertest` `faf04086...`.

Scratch: `/tmp/ecorun/jit-opt/u20/meas/`.

### Identity checks (instead of timing where the code cannot differ)

- **AOT:** `eco-boot-native --emit=obj -O 0|2` of Bench `bench.mlir` and the compiler
  `compiler.mlir`, before against new: all four pairs sha256-equal, and equal to plan 01's
  recorded hashes (`18dc6b91...`, `b8d502be...`, `184bab47...`, `819f981d...`).
- **Profiling off (`ECO_RUN_TIER_PROFILE=off`) against the before binary.** Each object was
  compared by the sha256 in its unit log, `objects.csv`.
  - Bench, all 26 jit-core workloads in one process (`--optimize --no-cache`): 570 objects in
    both runs (1 data, 412 tier-0, 142 tier-1, 15 loop entries), 0 differ.
  - JIT self-compile, cold: 20,416 objects in both (1 data, 18,006 tier-0, 2,406 tier-1, 3 loop
    entries), 0 differ.
- **The new default against the before binary with `ECO_RUN_TIER_TEST_PROFILE=targets`.**
  - Every tier-0 object is identical: 412 on Bench, 18,006 on the self-compile.
  - Tier-1 objects: Bench 1 of 141 differs, plus that unit's one loop entry; the self-compile 2
    of 2,322 differ. Each differing unit has a different feedback digest in the two runs.
  - Cause: the snapshot taken at the hot verdict read different counts. On Bench, unit 46 was
    read at 1,832,801 counts in one run and 472,561 in the other, so a second member had samples
    in one run only. That is timing; the code is the same.
- **Outputs:** Bench workloads all `ok` with equal results in all four runs. The self-compile
  output equals the reference `c0cdf4d5e4bade12...` in every run.
- **Correctness leg:** plan 01's P4 leg, run on the new tiertest under `ECO_GC_WALK_CHECK=1` with
  the tiny nursery (`test/eco-run/small-nursery.json`) and real thresholds: `--optimize
  --speculate=off`, 8 jit-core workloads, `--runs 2`. Three runs: `ECO_RUN_TIER_PROFILE=off`,
  the default, and the default with `ECO_RUN_TIER_TEST_PROFILE_MIN=0`.
  - Every workload was `ok`, with the same size in all three runs.
  - 37 units tiered in each run.
  - The default emitted 1 arm and inlined it; MIN=0 emitted 2 and inlined 2.
- **JIT E2E corpus** (`aot-e2e-runner --engine=eco-run --mlir-from=jit`, new tiertest
  `--optimize --tier=on`), run with the default and with `ECO_RUN_TIER_PROFILE=off`. Each pass:
  1,702 run, 1,693 passed and 9 failed. The 9 are the same in both passes and are plan 02's 9
  environmental failures ("no current JIT-suite MLIR").

### JIT self-compile, cold and warm (product `eco-run`, `hello.py --workload self`)

| row | arm | load | to guest main | lazy pauses | wall | vs before | CPU | peak RSS | tier-ups | tier-1 cache hits | profile |
|---|---|---|---|---|---|---|---|---|---|---|---|
| cold | before | 0.91 | 8.78 s | 18004 | 101.10 s |  | 293.2 s | 10.11 GiB | 2406 | - | - |
| cold | new | 1.39 | 8.62 s | 18004 | 102.12 s | +1.0 % | 290.9 s | 10.09 GiB | 2322 | - | 312 units with feedback (0 tier-1 hits), 507 arms emitted, 502 inlined |
| fill | before | 1.48 | 8.67 s | 18004 | 104.06 s |  | 309.4 s | 10.40 GiB | 2406 | 0 | - |
| fill | new | 1.49 | 8.97 s | 18004 | 104.66 s | +0.6 % | 316.5 s | 10.48 GiB | 2323 | 0 | 312 units with feedback (0 tier-1 hits), 508 arms emitted, 503 inlined |
| warm | before | 0.96 | 0.75 s | 18003 | 75.46 s |  | 138.4 s | 9.28 GiB | 2432 | 2394 (98.4 %) | - |
| warm | new | 1.47 | 0.77 s | 18003 | 74.00 s | -1.9 % | 134.8 s | 9.19 GiB | 2361 | 2308 (97.8 %) | 312 units with feedback (312 tier-1 hits), 0 arms emitted, 0 inlined |

The recorded noise on this machine (this file, "Noise record") puts 2 x spread at 2.4 % (cold),
1.8 % (fill) and 1.8 % (warm). Every change is inside it:
- cold +1.0 %
- fill +0.6 %
- warm -1.9 %

Outputs are identical. Profiling on gives 2,322 tier-ups instead of 2,406, which is plan 01's
finding: inlined arms take their targets' entries. Every one of the 312 units with feedback hit
its tier-1 entry in the warm row, so the feedback keys were stable from fill to warm.

### Hello build (start-up row, `--workload hello`)

| row | arm | load | to guest main | lazy pauses | wall | vs before | CPU | peak RSS | tier-ups | tier-1 cache hits | profile |
|---|---|---|---|---|---|---|---|---|---|---|---|
| cold | before | 1.19 | 8.63 s | 11170 | 23.59 s |  | 126.8 s | 3.40 GiB | 34 | - | - |
| cold | new | 1.39 | 8.66 s | 11170 | 23.97 s | +1.6 % | 130.2 s | 3.39 GiB | 32 | - | 2 units with feedback (0 tier-1 hits), 2 arms emitted, 2 inlined |
| fill | before | 1.14 | 8.76 s | 11170 | 24.89 s |  | 143.2 s | 3.70 GiB | 34 | 0 | - |
| fill | new | 1.08 | 8.80 s | 11170 | 25.11 s | +0.9 % | 144.1 s | 3.74 GiB | 32 | 0 | 2 units with feedback (0 tier-1 hits), 2 arms emitted, 2 inlined |
| warm | before | 1.33 | 0.77 s | 11170 | 4.44 s |  | 8.9 s | 2.49 GiB | 34 | 34 (100.0 %) | - |
| warm | new | 0.92 | 0.73 s | 11170 | 4.18 s | -5.9 % | 8.0 s | 2.48 GiB | 0 | 0 | 2 units with feedback (0 tier-1 hits), 0 arms emitted, 0 inlined |

No Hello spread is recorded; cold and fill are +1.6 % and +0.9 %.

**The warm row's -5.9 % is not a speed-up: no unit tiered in it.** Plan 01's `all` Hello warm row
(`/tmp/ecorun/jit-opt/01/eval-meas/eval-hello-all/warm/err`) did the same, so U20 did not cause
it. The chain:
1. 34 units are queued.
2. The 2 units with feedback get a different feedback digest from the fill run's (the snapshot
   counts differ), so the manifest lookup misses.
3. Their tier jobs then wait for the program module, which loads in the background in about
   3.9 s.
4. The two jobs hold both tier threads (`kTierThreadsMax` = 2) for that wait, so the other 32
   units, whose keys would hit, never start before the program exits at about 4.2 s.

This is head-of-line blocking of the tier queue by profiled units whose feedback key changed. It
matters only for runs shorter than the module load. Recorded, not fixed.

### Untiered `-O0` counter cost (jit-core, `jitcore-pass.py untiered`, 26 workloads x 3 processes)

`ECO_RUN_TIER_TEST_HOT_CALLS=2^62`, so nothing tiers and the run measures the probes alone.

| | before | new | change |
|---|---|---|---|
| geomean, all 26 | 195.54 ms | 196.85 ms | **+0.67 %** |
| geomean, held-out half (H) | 173.84 ms | 174.80 ms | +0.55 % |
| per-process geomean spread (all) | 0.09 % | 0.25 % | |

Per workload, the largest changes are fib +6.7 %, binary-trees +5.9 %, list-map +4.5 % and json
+2.7 %, against word-freq -6.3 % and seqdict-int -2.3 %. For comparison, plan 01's branch profile
measured +2.09 % here (H3).

### Long runs (plan 03's driver `proc.py`: plan 03's W and R, 3 processes per arm, `eco-run-tiertest --optimize --no-cache`)

| workload | before (ms, 3 processes) | median | spread | new (ms, 3 processes) | median | spread | change | outputs ok | arms (new: emitted / inlined) |
|---|---|---|---|---|---|---|---|---|---|
| json-parser | 136, 138, 137 | 137 | 1.5 % | 117, 115, 120 | 117 | 4.3 % | -14.6 % | True | 93/93, 93/93, 93/93 |
| sexpr | 149, 146, 146 | 146 | 2.0 % | 142, 142, 142 | 142 | 0.0 % | -2.7 % | True | 28/28, 28/28, 28/28 |
| cps-mono | 1743, 1747, 1741 | 1743 | 0.3 % | 1417, 1415, 1412 | 1415 | 0.4 % | -18.8 % | True | 4/4, 4/4, 4/4 |
| cps-unify | 1166, 1170.5, 1171 | 1170.5 | 0.4 % | 1128.5, 1115.5, 1117 | 1117 | 1.2 % | -4.6 % | True | 20/20, 25/25, 25/25 |
| cps-solve | 1393, 1398, 1386 | 1393 | 0.9 % | 1339, 1351, 1347 | 1347 | 0.9 % | -3.3 % | True | 26/19, 26/19, 26/19 |
| cps-poly | 1600, 1601.5, 1589.5 | 1600 | 0.8 % | 1361.5, 1360.5, 1359 | 1360.5 | 0.2 % | -15.0 % | True | 8/8, 8/8, 8/8 |
| brainfuck | 102, 105, 104 | 104 | 2.9 % | 100, 106, 99 | 100 | 6.9 % | -3.8 % | True | 0/0, 0/0, 0/0 |
| matmul | 113, 123.5, 123 | 123 | 8.8 % | 123, 122, 122 | 122 | 0.8 % | -0.8 % | True | 0/0, 0/0, 0/0 |
| merkletrees | 173, 180, 188 | 180 | 8.3 % | 176, 180, 176 | 176 | 2.3 % | -2.2 % | True | 0/0, 0/0, 0/0 |

geomean of new/before medians over 9 workloads: -7.55 %

No workload is worse. The workloads with generic call sites gain:
- the cps set: -3.3 % to -18.8 %
- json-parser -14.6 %
- sexpr -2.7 %

The three without arms (brainfuck, matmul, merkletrees) change by less than their spread. This
agrees with plan 03's `targets`/`all` reading.

## U21: warm-run tier stall (2026-12-21)

User ruling U21 (`plans/jit-runtime-opt.md`) fixes the U20 Hello warm row, which tiered up 0 of
34 units. Plan 01, step P6 and As built "P6", describes the change. The diagnosis corrected U20's
explanation:
- On a warm start the module loads in the background (about 3.9 s for Hello).
- The tier facts build waited on the module's latch on a tier thread (`2.659 s facts (loaded in
  0.087 s)` below).
- No tier job could start before the facts were prepared, cache hits included, and Hello exits
  at about 4.3 s.

**Machine (every row of this section):** Intel Xeon 6521P, 24 CPUs, 15 GiB RAM, Docker container,
Linux 6.12. Every row ran once, under `/tmp/ecorun/jit-opt/measure.lock` with the quiet gate
(1-min load < 1.5). Harness: `hello.py` (a copy with a second warm row, `warm2`), default
configuration.

**Arms:**
- **before:** the pre-U21 binaries, `/tmp/ecorun/jit-opt/u21/bin-before/`: `eco-run` `e5ef8af5...`
  (U20's "new").
- **new:** `eco-run` `50dc8b24...`.
- **fboff:** the new `eco-run-tiertest` `e24b125e...` with `ECO_RUN_TIER_TEST_FALLBACK=off`. This
  is the test host, not the product binary.

Scratch: `/tmp/ecorun/jit-opt/u21/meas/`.

### Hello build (`--workload hello`)

Outputs are identical across all arms and rows and match the reference.

| row | arm | load | to guest main | wall | vs before | CPU | peak RSS | tier-ups / queued | tier-1 cache hits | fallback hits / lookups | before the facts: lookups, found, parked (longest, all) |
|---|---|---|---|---|---|---|---|---|---|---|---|
| cold | before | 1.05 | 8.68 s | 24.06 s |  | 130.6 s | 3.39 GiB | 32 / 32 | - | - | - |
| cold | new | 0.95 | 8.70 s | 24.04 s | -0.1 % | 130.1 s | 3.41 GiB | 34 / 34 | - | 0 / 0 | - |
| cold | fboff | 0.93 | 8.60 s | 23.55 s | -2.1 % | 128.3 s | 3.42 GiB | 34 / 34 | - | 0 / 0 | - |
| fill | before | 1.02 | 8.69 s | 25.21 s |  | 143.7 s | 3.72 GiB | 34 / 34 | 0 | - | - |
| fill | new | 0.94 | 8.79 s | 25.17 s | -0.2 % | 142.3 s | 3.73 GiB | 34 / 34 | 0 | 0 / 0 | 6, 0, 6 (2.009 s, 11.606 s) |
| fill | fboff | 1.27 | 8.75 s | 24.94 s | -1.1 % | 142.0 s | 3.78 GiB | 32 / 32 | 0 | 0 / 0 | 6, 0, 6 (2.069 s, 12.003 s) |
| warm | before | 1.09 | 0.74 s | 4.30 s |  | 8.2 s | 2.48 GiB | **0 / 34** | 0 | - | - |
| warm | new | 1.18 | 0.75 s | 4.28 s | -0.5 % | 8.4 s | 2.49 GiB | **32 / 32** | 32 | 0 / 0 | 32, 32, 0 |
| warm | fboff | 1.16 | 0.81 s | 4.50 s | +4.7 % | 9.0 s | 2.50 GiB | 31 / 32 | 31 | 0 / 0 (off) | 32, 31, 1 (0.077 s) |
| warm2 | before | 1.16 | 0.77 s | 4.36 s |  | 8.1 s | 2.49 GiB | **0 / 34** | 0 | - | - |
| warm2 | new | 1.40 | 0.71 s | 4.30 s | -1.4 % | 8.1 s | 2.51 GiB | **32 / 32** | 32 | 0 / 0 | 32, 32, 0 |
| warm2 | fboff | 1.14 | 0.72 s | 4.37 s | +0.2 % | 8.8 s | 2.51 GiB | 31 / 32 | 31 | 0 / 0 (off) | 32, 31, 1 (0.081 s) |

- **Warm rows.**
  - Before: `0 units tiered up of 34 queued ... 2.659 s facts (loaded in 0.087 s)`. The module
    loaded at 3.955 s, and the run exited before any tier job ran.
  - New: every queued unit is published from the cache before the facts, and the facts are
    never built (`0.000 s facts (none ...)`).
  - Fboff: one unit's lookup missed and was parked; the run ended before the facts were ready.
  - Wall is flat: Hello's tier-1 units are not where its 4.3 s goes.
- **Fill rows.** The new binary parks the misses taken while the facts are being built (on a
  fill the module is in memory, so only the facts build is waited for). Wall is flat.
- **Fallback.** No fallback lookups in these Hello rows: both feedback units kept their digests,
  and their tier-1 hits came from the exact key.
  - An extra demonstration warm row (tiertest, a copy of fboff's cache,
    `ECO_RUN_TIER_TEST_PROFILE_MIN=0`) did not change the digests either: 32 hits, 0 fallback
    lookups.
  - The self-compile warm row below does use the fallback.

### JIT self-compile (`--workload self`)

Outputs are identical and match the reference.

| row | arm | load | to guest main | wall | vs before | CPU | peak RSS | tier-ups / queued | tier-1 cache hits | fallback hits / lookups | before the facts: lookups, found, parked (longest, all) |
|---|---|---|---|---|---|---|---|---|---|---|---|
| cold | before | 1.37 | 8.72 s | 101.84 s |  | 294.0 s | 10.13 GiB | 2322 / 2322 | - | - | - |
| cold | new | 1.27 | 8.75 s | 102.92 s | +1.1 % | 297.1 s | 10.32 GiB | 2322 / 2322 | - | 0 / 0 | - |
| fill | before | 1.34 | 8.76 s | 104.52 s |  | 309.8 s | 10.60 GiB | 2321 / 2321 | 0 | - | - |
| fill | new | 1.24 | 8.83 s | 104.53 s | +0.0 % | 312.3 s | 10.49 GiB | 2321 / 2321 | 0 | 0 / 0 | 22, 0, 22 (2.235 s, 46.454 s) |
| warm | before | 1.47 | 0.75 s | 74.49 s |  | 137.4 s | 9.28 GiB | 2363 / 2363 | 2308 | - | - |
| warm | new | 1.10 | 0.77 s | 74.77 s | +0.4 % | 138.4 s | 9.21 GiB | 2307 / 2307 | 2306 | **2 / 2** | 229, 228, 1 (0.986 s) |

- **Warm.** The before binary's facts took `2.655 s (loaded in 0.091 s)`, the rest being the wait
  for the module; the new binary's took `0.115 s`.
  - 228 units were published from the cache before the facts.
  - Two units whose feedback changed since the fill took their fill-run objects through the
    fallback (`feedback fallback on: 2 hits of 2 lookups`).
  - Before, those two units were lowered again at `-O2`; the run is long enough that this cost
    is lost in the wall time (+0.4 %, one run per arm, within run-to-run spread).
  - The queued count differs, 2363 vs 2307, as hotness does between runs.
- **Cold and fill.** Flat, within one run's spread.

### Identity

- **AOT:** `eco-boot-native --emit=obj` of Bench and the compiler MLIR at `-O0` and `-O2`,
  before vs new. All 4 pairs are byte-identical, with the same hashes as U20's rows.
- **JIT, cold (`--no-cache`: no manifest, nothing parked), per-object sha256 of the unit log's
  `objects.csv`:**
  - Pair A: before tiertest (default) vs new tiertest with `ECO_RUN_TIER_TEST_FALLBACK=off`.
  - Pair B: both with `ECO_RUN_TIER_PROFILE=off`.

  | pair | workload | common objects | differ |
  |---|---|---|---|
  | A | Bench jit-core | 569 | 0 |
  | B | Bench jit-core | 572 | 0 |
  | A | self-compile | 20,331 | 2 |
  | B | self-compile | 20,416 | 0 |

  The 2 differences in self pair A are not code changes:
  - `hot:17071`: the unit's feedback differs between the two runs (snapshot timing: a different
    second target at one site, so a different digest), as in U20's pair B.
  - `loop:14992`: the old run built 4 loop entries for that unit and the new one 2. The two built
    by both runs are byte-identical.

  Every hot or loop object whose feedback digest is equal in both runs is byte-identical.

### Correctness leg

`ECO_GC_WALK_CHECK=1` with the tiny nursery (`test/eco-run/small-nursery.json`), on the 8
jit-core workloads of U20's leg.
- `--no-cache` arms: off, default and fallback-off.
- New warm-cache arms on one fresh cache directory: fill, warm and warm2. These exercise the
  lookups before the facts; warm and warm2 found every queued unit (37 of 37) before the facts.

Every arm exits 0, every workload checks, and there are no walk-check reports.
