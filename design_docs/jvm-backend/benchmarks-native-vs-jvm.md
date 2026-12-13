# Compute benchmarks: eco native vs eco JVM

Date: 2026-12-13. The whole compute suite in `examples/benchmarks` — **229 workloads** (171
portable, 58 eco/system-only; the suite has 90 source modules, several of which define many
workloads) — on eco's native backend and on eco's JVM backend, each workload in a fresh process
per backend, both doing the same work at the same size. Raw data:
`design_docs/jvm-backend/benchmarks-native-vs-jvm/`.

**Headline.** At the native sizes the JVM backend's geometric-mean time is **1.10x native**
after a long warm-up (steady) and **1.20x** with the suite's default warm-up (3). 163 of the 226
reliably-timed workloads are at parity or faster on the JVM; the gap is concentrated in a few
kernels: substring search (5-34x), `Array.get` on elm/core's `Array` (4-9x), the elm/bytes
encoder without fusion (13-16x), long-String equality without a cached hash (25x) and some
List span kernels. The JVM uses about **3.4x the memory** (geomean peak RSS 985 MiB against 290
MiB) under G1's default heap sizing, and pays about **150 ms of start-up** per process (native:
about 10 ms). Every workload built, ran and passed its self-check on both backends; none crashed
or timed out.

## (a) Method

### Machine and binaries

- Machine: 12 vCPU VM, Intel Core i5-12600H, 29 GiB RAM, Linux 6.12 (Debian 13). Timed runs held
  `flock /tmp/jvm2/heavy.lock` (so no other heavy job ran), and each started only once the 1-minute
  load average was below 2 (load 1.2-1.6 at start and end of each run).
- **Native compiler**: `/tmp/jvm2/driver/bk/bin/eco` (copied to `/tmp/jvm5/bench/tools/eco-native`),
  md5 `f00e487c1f4bdb2310642d63cc14f5d2`: the unified native `eco` built 2026-12-12 17:23 from the
  JavaScript-emitted MLIR of that day's `compiler/src` (`build` preset; see
  `self-compile-performance.md`). No newer native `eco` exists: native `full` does not build Stage 9
  (`build/compiler/build-kernel/bin` is empty) and building `eco` was out of scope. Its front end is
  therefore older than today's sources: 9 files under `compiler/src/Compiler/` changed after it was
  built (`Config.elm` and eight `GenerateMlir/*.elm`: Types, Functions, CompareSpan, Patterns, Expr,
  Ops, Intrinsics, TailRec). It links the program against the build tree's runtime and kernel
  libraries, rebuilt today by native `full` (exit 0, 15:35): `build` preset (RelWithDebInfo, `-O2 -g
  -UNDEBUG`, `ECO_GC_STATS=ON`, so the program prints GC statistics at exit, which `run.mjs` ignores).
  It found eco/system and eco/experimental through `tools/../share/eco/{system,experimental}`
  symlinks to `/work/system-kernel-cpp` and `/work/experimental-kernel-cpp`. Native program
  `build/bench` md5 `c4300dc6409d94e0a4f3a88a8cb5dfc9`.
- **JVM compiler**: the JavaScript-hosted Stage 1 compiler from today's sources,
  `build/compiler/build-xhr/bin/guida.js` (rebuilt by `full` at 15:15; copy md5
  `10efe3834d2ace30f474f0a947c5a71b`) through `compiler/bin/index.js`, which compiles a `.jar` output
  under the embedded JVM profile (`test/jvm/eco-jvm-profile.json`) and lowers it with `eco-jvmc` md5
  `14779f0d92c203ec2b06f7b42157811a`, bundling `build/jvm/eco-runtime.jar` md5
  `7bcd05d99bf80d6ccddbe812bcd62c78` (rebuilt by the gates agent at 15:35 after `full`). Program
  `build/bench.jar` md5 `11fb7a94944197ac08ad0341768a5868`. Wrapper used as `ECO_JVM`
  (`/tmp/jvm5/bench/tools/eco-js.sh`): clears every `ECO_*` but `ECO_HOME`, sets `GUIDA_JS_PATH`,
  `ECO_JVMC`, `ECO_JVM_RUNTIME_JAR` to the copies, raises the stack limit and runs `node
  --stack-size=… compiler/bin/index.js "$@"` (the `jvm-compile-corpus.sh` recipe).
- Both compiles used a private `ECO_HOME` copied from `~/.eco/0.2.0`, in a shadow project
  `/tmp/jvm5/bench/suite/` (the suite's `elm.json`, `src` symlinked to `examples/benchmarks/src`,
  and the new `run.mjs`), so the shared tree's `eco-stuff` was untouched.
- **JVM**: `build/toolchain/jdk/bin/java`, Temurin 27.0.1.1+4. Flags:
  `--enable-native-access=ALL-UNNAMED -cp build/bench.jar eco.program.Main`, nothing else. That is
  the E2E runner's launch except that (1) the collector is the JVM's default, **G1**, with default
  heap sizing (ergonomics here: `-XX:+UseG1GC`, InitialHeapSize 8 MiB, MaxHeapSize 7.35 GiB,
  ParallelGCThreads 10, ConcGCThreads 3, CICompilerCount 4, tiered compilation, compressed oops),
  as the brief asked, instead of the runner's `-XX:+UseSerialGC`; and (2) `-Xverify:all`, a
  test-only check that costs only class-loading time, is left out (measured separately below: +65
  ms of start-up).

### Harness

`examples/benchmarks/run.mjs` gained an `eco-jvm` backend, off by default (without `--jvm` the
output and `build/results.json` are unchanged): `--jvm` builds `build/bench.jar` (with `ECO_JVM`,
default `ECO`) and runs each workload in its own `java` process with the same protocol as eco
native — same `--warmup`/`--runs`, in-program timing with `Time.now` (1 ms resolution), median of
the timed runs, the workload's own check inside the timed region, peak RSS of the whole process
via `/usr/bin/time -f %M`. `--jvm-steady W:R` runs each workload a second time on the JVM with W
warm-up and R timed runs; `--java-opt` adds JVM options; `--js-sizes` keeps the JavaScript sizes
when only the two compiled backends run; `--timeout SEC` bounds each JVM process; a JVM failure is
reported, not fatal. Every process's wall time is recorded too. README.md has a short section.

### Commands

```bash
cd /tmp/jvm5/bench/suite
env ECO_HOME=/tmp/jvm5/bench/eco-home /tmp/jvm5/bench/tools/eco-native make src/Bench.elm --output=build/bench
env ECO_HOME=/tmp/jvm5/bench/eco-home /tmp/jvm5/bench/tools/eco-js.sh make src/Bench.elm --output=build/bench.jar
# 1. native sizes: native and JVM with the default warm-up 3 / runs 11, then JVM steady: warm-up 20 / runs 15
flock /tmp/jvm2/heavy.lock env JAVA=/work/build/toolchain/jdk/bin/java \
  node run.mjs --no-build --skip-elm --skip-js --jvm --jvm-steady 20:15 --timeout 600      # 15:36-16:27
# start-up: one process per run, workload at size 1, warm-up 0, runs 1, 11 processes each
flock /tmp/jvm2/heavy.lock python3 /tmp/jvm5/bench/startup.py startup.json
# 2. JavaScript sizes: native and JVM, warm-up 3 / runs 11
flock /tmp/jvm2/heavy.lock env JAVA=/work/build/toolchain/jdk/bin/java \
  node run.mjs --no-build --skip-elm --skip-js --js-sizes --jvm --timeout 600              # 16:29-16:47
# profiles (JFR, settings=profile, dumped with jcmd JFR.dump after 12 s of a 400-run process)
java --enable-native-access=ALL-UNNAMED -XX:StartFlightRecording=settings=profile -cp build/bench.jar \
  eco.program.Main --json --warmup 0 --runs 400 <workload>=<native size>
```

(`-XX:StartFlightRecording=filename=…` alone writes nothing: the program ends the JVM without the
shutdown hook that dumps the recording, hence `jcmd … JFR.dump`.)

### Reading the figures

- Ratio = JVM median / native median at the same size; below 1 the JVM is faster. Geometric means
  over a category. "steady" = warm-up 20, runs 15; "default" = warm-up 3, runs 11 (the suite's
  default, used for native too).
- `Time.now` has 1 ms resolution. Three native medians are under 10 ms at their native size
  (list-length 0 ms, string-rope-thrash-parse and string-rope-thrash-any 2 ms; marked †): their
  ratios are noise-dominated (a 0 ms median counts as 0.5 ms) and they are left out of the best/worst
  lists. They are in the geomeans; the summary also gives the geomean without them.
- Peak RSS covers the whole process (start-up, warm-up, timed runs). The JVM column is the steady
  process's. The JVM figure is mostly G1's heap sizing, not live data (see (d)).
- Native sizes target 100-200 ms of native time per run; the JavaScript sizes target 200 ms on the
  official compiler's JavaScript, so they are larger for most workloads but smaller for some (the
  string-search-* workloads, which are sized by eco native).

## (b) Results, side by side

Native sizes, 229 workloads. Medians in ms; ratio = JVM steady / native; MiB = peak RSS. The last two columns are the second run, at the JavaScript sizes (warm-up 3, runs 11 on both; ratio JVM / native). † = native median under 10 ms.

### Per-category geometric means

| category | n | steady / native | default / native | steady / native, native >= 10 ms | JS sizes: JVM default / native | native MiB | JVM MiB |
|---|---:|---:|---:|---:|---:|---:|---:|
| numeric & bitwise | 14 | 1.34 | 1.38 | 1.34 | 1.42 | 182 | 587 |
| classic programs | 14 | 1.00 | 1.03 | 1.00 | 1.02 | 268 | 852 |
| lists | 15 | 1.93 | 2.18 | 1.40 | 1.80 | 157 | 822 |
| dicts & sets (elm/core) | 13 | 0.94 | 1.02 | 0.94 | 1.00 | 346 | 1552 |
| strings | 20 | 0.88 | 0.96 | 0.97 | 0.80 | 226 | 588 |
| string-search forms | 13 | 5.39 | 5.37 | 5.39 | 12.00 | 182 | 233 |
| bytes | 11 | 1.14 | 1.40 | 1.14 | 1.14 | 597 | 2975 |
| json | 22 | 0.72 | 0.77 | 0.72 | 0.78 | 305 | 1662 |
| parsers | 5 | 0.51 | 0.59 | 0.51 | 0.57 | 231 | 1565 |
| arrays | 16 | 1.74 | 1.91 | 1.74 | 1.93 | 367 | 524 |
| flatarray (eco/system) | 14 | 0.76 | 0.88 | 0.76 | 0.87 | 308 | 431 |
| ctor-* | 6 | 0.82 | 0.88 | 0.82 | 0.91 | 126 | 871 |
| callbacks & kernel calls | 27 | 0.76 | 0.85 | 0.76 | 0.92 | 301 | 1091 |
| seqdict / seqset / kv (eco/system) | 32 | 1.06 | 1.11 | 1.06 | 1.14 | 530 | 2485 |
| hashing / hash-consing (eco/system) | 7 | 1.14 | 1.13 | 1.14 | 1.26 | 204 | 881 |
| **all** | 229 | **1.10** | **1.20** | **1.09** (226) | **1.18** (219) | 290 | 985 |

Of the 226 workloads with a native median of at least 10 ms: 85 are clearly faster on the JVM (< 0.8), 78 are at parity (0.8-1.25), 29 are 1.25-2x slower, 16 are 2-5x slower and 18 are 5x or more slower.

### All workloads, by category

#### numeric & bitwise (14)

| workload | size | native ms | JVM ms default | JVM ms steady | steady / native | native MiB | JVM MiB | JS size | JS-size JVM / native |
|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| fib | 39 | 123 | 220 | 222 | **1.80** | 21.8 | 63.1 | 38 | 1.83 |
| mandelbrot | 2200 | 200 | 229 | 224 | **1.12** | 22 | 63.9 | 2200 | 1.11 |
| float-sum | 1800000 | 58 | 39 | 30 | **0.52** | 377.5 | 2003.6 | 1000000 | 0.76 |
| nbody | 440000 | 141 | 101 | 87 | **0.62** | 234.6 | 2682.3 | 100000 | 0.66 |
| spectral-norm | 1400 | 97 | 201 | 199 | **2.05** | 46.3 | 85.6 | 1000 | 2.00 |
| fannkuch-redux | 9 | 158 | 165 | 163 | **1.03** | 228.2 | 939.3 | 9 | 1.05 |
| nsieve | 5 | 199 | 206 | 208 | **1.05** | 291.3 | 934.1 | 5 | 1.04 |
| nqueens | 12 | 398 | 182 | 174 | **0.44** | 230.4 | 925.1 | 12 | 0.44 |
| sha256 | 22000 | 132 | 207 | 207 | **1.57** | 233.7 | 936 | 5000 | 2.00 |
| matmul | 250 | 146 | 711 | 746 | **5.11** | 264.9 | 93 | 165 | 5.16 |
| nsieve-bits | 5 | 111 | 196 | 204 | **1.84** | 232.9 | 928.8 | 5 | 1.79 |
| crc32 | 2400000 | 64 | 95 | 87 | **1.36** | 831.9 | 2166.5 | 1000000 | 1.54 |
| prng | 30000000 | 157 | 283 | 293 | **1.87** | 228.1 | 926 | 2000000 | 2.00 |
| popcount | 2800000 | 72 | 186 | 181 | **2.51** | 526.8 | 2351.1 | 1200000 | 2.44 |
| *geomean* | | | | | *1.34* | *182* | *587* | | *1.42* |

#### classic programs (14)

| workload | size | native ms | JVM ms default | JVM ms steady | steady / native | native MiB | JVM MiB | JS size | JS-size JVM / native |
|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| binary-trees | 1100 | 117 | 126 | 123 | **1.05** | 228.1 | 938.7 | 1100 | 1.09 |
| merkletrees | 16 | 178 | 128 | 121 | **0.68** | 434.5 | 3547 | 16 | 0.69 |
| lru | 120000 | 145 | 174 | 167 | **1.15** | 228.9 | 927.3 | 120000 | 1.23 |
| fasta | 350000 | 279 | 107 | 91 | **0.33** | 272.1 | 970.3 | 350000 | 0.36 |
| k-nucleotide | 9000 | 125 | 119 | 117 | **0.94** | 266.1 | 380.1 | 9000 | 0.87 |
| life | 700 | 160 | 184 | 176 | **1.10** | 229.3 | 926.8 | 700 | 1.16 |
| brainfuck | 4 | 135 | 299 | 299 | **2.21** | 228.8 | 925.5 | 4 | 2.23 |
| revcomp | 130000 | 124 | 57 | 56 | **0.45** | 259.8 | 361.4 | 70000 | 0.49 |
| dijkstra | 240 | 85 | 92 | 93 | **1.09** | 284 | 461.1 | 240 | 1.10 |
| word-freq | 220000 | 120 | 106 | 95 | **0.79** | 348 | 2758 | 220000 | 0.95 |
| sudoku | 340 | 116 | 153 | 152 | **1.31** | 232.1 | 938.8 | 340 | 1.32 |
| flood-fill | 400 | 138 | 201 | 200 | **1.45** | 327.8 | 968.7 | 300 | 1.53 |
| floyd-warshall | 200 | 185 | 1678 | 1702 | **9.20** | 249.6 | 107.5 | 130 | 7.23 |
| levenshtein | 70 | 171 | 38 | 39 | **0.23** | 234.9 | 2403.9 | 70 | 0.22 |
| *geomean* | | | | | *1.00* | *268* | *852* | | *1.02* |

#### lists (15)

| workload | size | native ms | JVM ms default | JVM ms steady | steady / native | native MiB | JVM MiB | JS size | JS-size JVM / native |
|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| list-map | 2600000 | 61 | 46 | 29 | **0.48** | 458.1 | 2410 | 2000000 | 1.31 |
| list-filter | 2600000 | 25 | 19 | 18 | **0.72** | 401.3 | 1563.3 | 2000000 | 0.90 |
| list-fold | 4400000 | 143 | 30 | 22 | **0.15** | 1393.8 | 1546.7 | 3000000 | 0.68 |
| sort | 940000 | 123 | 144 | 146 | **1.19** | 309.3 | 2168.5 | 600000 | 1.39 |
| list-indexed-map | 250 | 28 | 38 | 37 | **1.32** | 228.8 | 2687.3 | 250 | 1.81 |
| list-filter-map | 500 | 40 | 46 | 36 | **0.90** | 228.9 | 927 | 500 | 0.95 |
| list-foldr | 800 | 63 | 119 | 105 | **1.67** | 30.7 | 926.4 | 800 | 1.71 |
| list-append | 500 | 18 | 103 | 97 | **5.39** | 228.8 | 932.5 | 500 | 5.83 |
| list-reverse | 900 | 25 | 100 | 74 | **2.96** | 228.7 | 2685.1 | 900 | 4.16 |
| list-take-drop | 1500 | 12 | 103 | 133 | **11.08** | 228.7 | 927 | 1500 | 8.42 |
| list-length † | 1400 | 0 | 131 | 91 | **182.00** | 22.5 | 71 | 1400 | 182.00 † |
| list-map-cons | 500 | 40 | 83 | 73 | **1.82** | 228.7 | 2683 | 500 | 1.85 |
| list-short | 160 | 51 | 48 | 48 | **0.94** | 230.5 | 927.1 | 160 | 0.96 |
| list-walk-map | 160000 | 75 | 141 | 135 | **1.80** | 22.2 | 67.2 | 160000 | 1.95 |
| list-walk-take | 160000 | 89 | 139 | 141 | **1.58** | 22.3 | 66.2 | 160000 | 1.59 |
| *geomean* | | | | | *1.93* | *157* | *822* | | *1.80* |

#### dicts & sets (elm/core) (13)

| workload | size | native ms | JVM ms default | JVM ms steady | steady / native | native MiB | JVM MiB | JS size | JS-size JVM / native |
|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| dict | 350000 | 160 | 171 | 160 | **1.00** | 375.9 | 2430.4 | 350000 | 0.99 |
| dict-algebra | 56000 | 125 | 141 | 132 | **1.06** | 373.8 | 1802 | 56000 | 1.05 |
| dict-int | 200000 | 94 | 94 | 75 | **0.80** | 326.2 | 1237.1 | 200000 | 0.92 |
| dict-string | 130000 | 119 | 123 | 123 | **1.03** | 283.7 | 957.5 | 130000 | 1.02 |
| dict-tuple | 150000 | 89 | 98 | 87 | **0.98** | 290.2 | 1244.8 | 150000 | 1.05 |
| set-algebra | 70000 | 133 | 141 | 139 | **1.05** | 383.4 | 955.3 | 70000 | 1.08 |
| set-distinct | 230000 | 114 | 127 | 101 | **0.89** | 308.2 | 2717.8 | 230000 | 1.06 |
| dict-char-pairs | 1000000 | 160 | 175 | 161 | **1.01** | 330.3 | 3042.9 | 1000000 | 1.06 |
| set-float-pairs | 600000 | 199 | 202 | 164 | **0.82** | 829.6 | 3844 | 600000 | 1.04 |
| dict-union-small | 200000 | 430 | 554 | 575 | **1.34** | 350.8 | 1247.4 | 200000 | 1.30 |
| dict-longkey | 40000 | 366 | 206 | 206 | **0.56** | 346.3 | 1339.2 | 40000 | 0.56 |
| intern-cached-hash | 40000 | 192 | 185 | 176 | **0.92** | 273.2 | 964.1 | 40000 | 0.97 |
| intern-rehash | 20000 | 108 | 112 | 109 | **1.01** | 255.2 | 960.9 | 9200 | 1.04 |
| *geomean* | | | | | *0.94* | *346* | *1552* | | *1.00* |

#### strings (20)

| workload | size | native ms | JVM ms default | JVM ms steady | steady / native | native MiB | JVM MiB | JS size | JS-size JVM / native |
|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| unicode-string | 85000 | 56 | 88 | 83 | **1.48** | 302.4 | 1986.4 | 52000 | 1.41 |
| csv-split | 800 | 263 | 134 | 130 | **0.49** | 240.5 | 939.1 | 800 | 0.50 |
| string-append | 300000 | 87 | 41 | 44 | **0.51** | 580.5 | 1988.1 | 300000 | 0.56 |
| string-join | 300000 | 66 | 51 | 45 | **0.68** | 277.8 | 1373.7 | 300000 | 0.82 |
| string-concat | 250000 | 60 | 46 | 36 | **0.60** | 259 | 1371 | 250000 | 0.77 |
| string-callbacks | 150 | 38 | 24 | 20 | **0.53** | 231.9 | 937.2 | 150 | 0.55 |
| string-eq-prefix | 5500 | 52 | 1308 | 1320 | **25.38** | 220 | 98.4 | 400 | 20.20 † |
| string-eq-same | 300 | 89 | 116 | 110 | **1.24** | 272.4 | 408.5 | 300 | 1.31 |
| string-compare-prefix | 45000 | 124 | 178 | 168 | **1.35** | 2247.6 | 2942.1 | 30000 | 1.51 |
| string-html-scan | 62 | 83 | 131 | 103 | **1.24** | 246.3 | 942.4 | 62 | 1.26 |
| string-slice-walk | 600 | 60 | 54 | 32 | **0.53** | 238.2 | 2685.5 | 1800 | 0.53 |
| string-fold-unicode | 2500 | 40 | 35 | 36 | **0.90** | 22.7 | 71.8 | 2500 | 0.88 |
| string-map-filter | 1000 | 52 | 50 | 43 | **0.83** | 228.9 | 931.6 | 1000 | 0.92 |
| string-slice-small | 2500 | 33 | 20 | 25 | **0.76** | 229.6 | 925.6 | 2500 | 0.61 |
| string-slice-large | 2600 | 29 | 10 | 10 | **0.34** | 229.4 | 149.5 | 2600 | 0.34 |
| string-reverse | 3500 | 68 | 43 | 39 | **0.57** | 229 | 343.5 | 3500 | 0.63 |
| string-fold-cons | 70 | 101 | 94 | 65 | **0.64** | 242.6 | 2693.9 | 70 | 0.77 |
| string-rope-thrash-parse † | 40000 | 2 | 1 | 1 | **0.50** | 226.1 | 116.3 | 40000 | 1.00 † |
| string-rope-thrash-any † | 50000 | 2 | 0 | 0 | **0.25** | 26 | 63.8 | 50000 | 0.25 † |
| string-eq-mixed | 110 | 50 | 173 | 182 | **3.64** | 239 | 198.9 | 10 | 1.64 |
| *geomean* | | | | | *0.88* | *226* | *588* | | *0.80* |

#### string-search forms (13)

| workload | size | native ms | JVM ms default | JVM ms steady | steady / native | native MiB | JVM MiB | JS size | JS-size JVM / native |
|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| string-search-contains-flat | 620 | 72 | 1354 | 1285 | **17.85** | 73.9 | 95.4 | 170 | 33.57 |
| string-search-contains-utf8 | 1100 | 74 | 2481 | 2479 | **33.50** | 60.4 | 92 | 100 | 27.22 † |
| string-search-contains-rope | 970 | 122 | 2106 | 2350 | **19.26** | 44.4 | 90.9 | 170 | 18.27 |
| string-search-indexes-flat | 600 | 102 | 1200 | 1203 | **11.79** | 250.9 | 153.9 | 2700 | 12.30 |
| string-search-indexes-utf8 | 1100 | 108 | 2094 | 2688 | **24.89** | 233.4 | 92.8 | 2400 | 36.55 |
| string-search-indexes-rope | 600 | 59 | 1461 | 1512 | **25.63** | 236.6 | 92.5 | 2900 | 19.72 |
| string-search-split-flat | 1400 | 68 | 211 | 223 | **3.28** | 243.3 | 194.1 | 4900 | 3.18 |
| string-search-split-utf8 | 4600 | 128 | 674 | 674 | **5.27** | 245.5 | 164.5 | 2500 | 5.06 |
| string-search-split-rope | 2900 | 81 | 424 | 425 | **5.25** | 275.6 | 162.9 | 5400 | 5.32 |
| string-search-affix-flat | 55000 | 126 | 63 | 64 | **0.51** | 271.6 | 1240 | 180 | 1.33 † |
| string-search-affix-utf8 | 130000 | 101 | 55 | 46 | **0.46** | 266.7 | 2705.2 | 180 | 0.67 † |
| string-search-affix-rope | 38000 | 148 | 22 | 24 | **0.16** | 259.2 | 1895.8 | 200 | 1.00 † |
| string-search-rope-tiny-leaves | 150 | 50 | 720 | 553 | **11.06** | 292.2 | 173.4 | 150 | 11.12 |
| *geomean* | | | | | *5.39* | *182* | *233* | | *12.00* |

#### bytes (11)

| workload | size | native ms | JVM ms default | JVM ms steady | steady / native | native MiB | JVM MiB | JS size | JS-size JVM / native |
|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| bytes-static | 1100000 | 64 | 78 | 77 | **1.20** | 977.2 | 4342.6 | 500000 | 1.71 |
| bytes-dynamic | 840000 | 87 | 57 | 54 | **0.62** | 873.3 | 3677.5 | 500000 | 0.75 |
| base64 | 770000 | 122 | 157 | 115 | **0.94** | 669.7 | 5429.3 | 190000 | 1.34 |
| utf8-bytes | 1300000 | 84 | 84 | 66 | **0.79** | 349.6 | 2562.1 | 500000 | 0.90 |
| binary-format | 13000 | 95 | 78 | 79 | **0.83** | 347.2 | 2751.8 | 13000 | 0.82 |
| adler32 | 1800000 | 121 | 77 | 52 | **0.43** | 727.1 | 4069 | 1000000 | 0.66 |
| bytes-f32-rows | 3200 | 139 | 99 | 61 | **0.44** | 1397.5 | 5021.1 | 1000 | 0.93 |
| bytes-u8-rows | 3500 | 143 | 93 | 63 | **0.44** | 1259.7 | 5386.2 | 1200 | 0.76 |
| decoded-snapshot | 11000 | 106 | 87 | 60 | **0.57** | 731 | 2789.4 | 5500 | 0.56 |
| bytes-frame | 15000 | 106 | 1677 | 1658 | **15.64** | 230.7 | 927.4 | 1000 | 10.45 |
| bytes-frame-prefixed | 15000 | 136 | 1737 | 1733 | **12.74** | 230.8 | 927.1 | 830 | 12.12 † |
| *geomean* | | | | | *1.14* | *597* | *2975* | | *1.14* |

#### json (22)

| workload | size | native ms | JVM ms default | JVM ms steady | steady / native | native MiB | JVM MiB | JS size | JS-size JVM / native |
|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| json | 25000 | 66 | 67 | 70 | **1.06** | 281.3 | 2682.9 | 90000 | 0.91 |
| json-shapes | 6000 | 147 | 133 | 130 | **0.88** | 339.9 | 2812.1 | 6000 | 0.93 |
| json-decoders | 10000 | 81 | 65 | 49 | **0.60** | 240.5 | 1009.1 | 35000 | 0.67 |
| json-parser | 10000 | 155 | 95 | 79 | **0.51** | 306 | 1715 | 10000 | 0.63 |
| json-dict | 43000 | 149 | 129 | 116 | **0.78** | 386.8 | 2799 | 43000 | 0.86 |
| json-encode | 7000 | 233 | 109 | 106 | **0.45** | 402.5 | 2784.4 | 7000 | 0.46 |
| dc-json-list-map5 | 4 | 48 | 36 | 36 | **0.75** | 246.3 | 523.1 | 18 | 0.73 |
| dc-json-array-dict | 8 | 159 | 92 | 93 | **0.58** | 250.9 | 964.8 | 8 | 0.58 |
| jp-coord-build | 90000 | 74 | 47 | 45 | **0.61** | 432.5 | 2781.3 | 90000 | 0.66 |
| jp-coord-encode | 90000 | 144 | 147 | 117 | **0.81** | 488.8 | 4720.8 | 90000 | 1.07 |
| jp-coord-parse | 90000 | 208 | 194 | 183 | **0.88** | 372.6 | 2912.1 | 90000 | 1.07 |
| jp-coord-decode | 90000 | 218 | 238 | 201 | **0.92** | 368.5 | 2943.6 | 90000 | 1.05 |
| jp-coord-decode-value | 90000 | 139 | 75 | 60 | **0.43** | 525.9 | 2796.6 | 90000 | 0.55 |
| jr-rows-parse | 18 | 90 | 114 | 112 | **1.24** | 242.4 | 382.3 | 18 | 1.17 |
| jr-rows-decode | 18 | 215 | 159 | 158 | **0.73** | 248.4 | 951.7 | 18 | 0.71 |
| jr-rows-decode-value | 18 | 119 | 51 | 47 | **0.39** | 247.4 | 559.9 | 18 | 0.40 |
| jr-rows-field | 18 | 17 | 6 | 8 | **0.47** | 241.4 | 359.4 | 18 | 0.50 |
| ja-roundtrip | 1000000 | 92 | 38 | 25 | **0.27** | 315.1 | 3034.6 | 1000000 | 0.49 |
| ja-encode-text | 18 | 174 | 192 | 186 | **1.07** | 238.4 | 966.4 | 18 | 1.09 |
| ja-encode-handwritten | 18 | 225 | 183 | 177 | **0.79** | 250.2 | 2725 | 18 | 0.84 |
| ja-decode-text | 18 | 395 | 319 | 320 | **0.81** | 269.3 | 2784.5 | 18 | 0.79 |
| ja-decode-handwritten | 18 | 176 | 534 | 527 | **2.99** | 243.2 | 2697.9 | 18 | 3.11 |
| *geomean* | | | | | *0.72* | *305* | *1662* | | *0.78* |

#### parsers (5)

| workload | size | native ms | JVM ms default | JVM ms steady | steady / native | native MiB | JVM MiB | JS size | JS-size JVM / native |
|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| expr-parser | 160 | 132 | 70 | 69 | **0.52** | 229.6 | 941.9 | 160 | 0.54 |
| sexpr | 230 | 144 | 93 | 74 | **0.51** | 229.5 | 1323.4 | 230 | 0.57 |
| csv-parser | 340 | 142 | 70 | 68 | **0.48** | 237.5 | 1670.3 | 340 | 0.52 |
| lexer | 125 | 110 | 68 | 66 | **0.60** | 229.4 | 1671.8 | 125 | 0.83 |
| parser-chomp | 600 | 71 | 49 | 33 | **0.46** | 229.1 | 2697 | 600 | 0.47 |
| *geomean* | | | | | *0.51* | *231* | *1565* | | *0.57* |

#### arrays (16)

| workload | size | native ms | JVM ms default | JVM ms steady | steady / native | native MiB | JVM MiB | JS size | JS-size JVM / native |
|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| shuffle-sort | 210000 | 84 | 104 | 108 | **1.29** | 313.7 | 950.1 | 210000 | 1.33 |
| array-build | 510000 | 122 | 123 | 76 | **0.62** | 379.3 | 3391.8 | 140000 | 1.00 |
| array-foldr-int | 800000 | 65 | 64 | 64 | **0.98** | 525.4 | 2991.7 | 400000 | 0.93 |
| array-foldl-float | 2200000 | 17 | 16 | 18 | **1.06** | 300.5 | 426.2 | 3500000 | 1.03 |
| array-foldl-boxed-acc | 2000000 | 80 | 93 | 52 | **0.65** | 686 | 3583.9 | 1500000 | 0.76 |
| array-map-string | 900000 | 75 | 88 | 69 | **0.92** | 447.3 | 3568.9 | 1000000 | 1.20 |
| array-map-char | 900000 | 27 | 20 | 20 | **0.74** | 338.5 | 1249.2 | 800000 | 0.71 |
| array-map-captured | 600000 | 33 | 22 | 18 | **0.55** | 434.7 | 1253.9 | 800000 | 0.90 |
| array-map-unknown | 700000 | 67 | 55 | 51 | **0.76** | 266.9 | 1252.3 | 1000000 | 0.96 |
| array-get-32 | 20000000 | 98 | 503 | 488 | **4.98** | 226.7 | 66 | 20000000 | 5.03 |
| array-get-1k | 20000000 | 89 | 495 | 484 | **5.44** | 226.5 | 71.9 | 20000000 | 5.69 |
| array-get-1m | 4000000 | 76 | 326 | 319 | **4.20** | 445.1 | 158.4 | 2000000 | 4.21 |
| array-get-1m-float | 4000000 | 75 | 315 | 315 | **4.20** | 444.8 | 171.9 | 2000000 | 4.50 |
| array-get-1m-boxed | 4000000 | 216 | 594 | 601 | **2.78** | 306.5 | 205.5 | 2000000 | 2.74 |
| array-get-seq-1m | 20000000 | 149 | 1387 | 1382 | **9.28** | 429.2 | 108.6 | 10000000 | 9.26 |
| array-bsearch-1m | 2000000 | 875 | 3344 | 3318 | **3.79** | 358.1 | 109.1 | 2000000 | 3.87 |
| *geomean* | | | | | *1.74* | *367* | *524* | | *1.93* |

#### flatarray (eco/system) (14)

| workload | size | native ms | JVM ms default | JVM ms steady | steady / native | native MiB | JVM MiB | JS size | JS-size JVM / native |
|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| flatarray-get-32 | 20000000 | 49 | 32 | 31 | **0.63** | 226 | 70.3 | 20000000 | 0.62 |
| flatarray-get-1k | 20000000 | 45 | 23 | 23 | **0.51** | 226.2 | 76.1 | 20000000 | 0.53 |
| flatarray-get-1m | 4000000 | 17 | 8 | 9 | **0.53** | 310.1 | 126.1 | 2000000 | 0.60 |
| flatarray-get-1m-float | 4000000 | 17 | 10 | 8 | **0.47** | 310.2 | 126.2 | 2000000 | 0.60 |
| flatarray-get-1m-boxed | 4000000 | 55 | 53 | 53 | **0.96** | 356.5 | 865.7 | 2000000 | 0.88 |
| flatarray-get-seq-1m | 20000000 | 47 | 20 | 19 | **0.40** | 308 | 121.5 | 10000000 | 0.42 |
| flatarray-bsearch-1m | 2000000 | 235 | 296 | 290 | **1.23** | 285.9 | 85.4 | 2000000 | 1.24 |
| flatarray-foldr-int | 800000 | 62 | 57 | 57 | **0.92** | 330.3 | 3359.2 | 400000 | 0.97 |
| flatarray-foldl-float | 2200000 | 13 | 15 | 13 | **1.00** | 269.9 | 218.9 | 3500000 | 1.05 |
| flatarray-foldl-boxed-acc | 2000000 | 59 | 63 | 42 | **0.71** | 360.6 | 3001.1 | 1500000 | 1.36 |
| flatarray-map-string | 900000 | 68 | 92 | 64 | **0.94** | 501.2 | 3130.8 | 1000000 | 1.49 |
| flatarray-map-char | 900000 | 21 | 31 | 18 | **0.86** | 350.8 | 945.1 | 800000 | 1.00 |
| flatarray-map-captured | 600000 | 13 | 19 | 14 | **1.08** | 240 | 1224.8 | 800000 | 1.38 |
| flatarray-map-unknown | 700000 | 57 | 63 | 52 | **0.91** | 334 | 1235.5 | 1000000 | 0.94 |
| *geomean* | | | | | *0.76* | *308* | *431* | | *0.87* |

#### ctor-* (6)

| workload | size | native ms | JVM ms default | JVM ms steady | steady / native | native MiB | JVM MiB | JS size | JS-size JVM / native |
|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| ctor-wrapper | 88000000 | 144 | 336 | 335 | **2.33** | 22 | 924.7 | 10000000 | 2.29 |
| ctor-maybe | 35000000 | 169 | 109 | 108 | **0.64** | 22 | 925 | 10000000 | 0.64 |
| ctor-step | 41000000 | 163 | 200 | 201 | **1.23** | 228 | 2679.8 | 10000000 | 1.64 |
| ctor-tokens | 2000000 | 84 | 42 | 31 | **0.37** | 688.7 | 2475.8 | 2000000 | 0.49 |
| ctor-sret | 7300000 | 195 | 198 | 178 | **0.91** | 228.5 | 923 | 3000000 | 0.99 |
| ctor-known | 27000000 | 165 | 80 | 80 | **0.48** | 228.1 | 83.5 | 10000000 | 0.49 |
| *geomean* | | | | | *0.82* | *126* | *871* | | *0.91* |

#### callbacks & kernel calls (27)

| workload | size | native ms | JVM ms default | JVM ms steady | steady / native | native MiB | JVM MiB | JS size | JS-size JVM / native |
|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| kernel-callbacks | 820000 | 101 | 96 | 80 | **0.79** | 532.3 | 3627.2 | 300000 | 0.97 |
| hot-lambda | 4100000 | 122 | 150 | 150 | **1.23** | 228.4 | 2682.4 | 2000000 | 1.32 |
| dc-string-map-filter | 7500 | 36 | 23 | 23 | **0.64** | 259.2 | 361.9 | 3400 | 0.65 |
| dc-array-map-int | 1600000 | 50 | 40 | 35 | **0.70** | 1171.7 | 2805.7 | 1000000 | 1.00 |
| dc-array-map-float | 2300000 | 96 | 59 | 41 | **0.43** | 2008.3 | 2962.9 | 1000000 | 0.83 |
| dc-array-map-boxed | 1400000 | 100 | 44 | 31 | **0.31** | 2521 | 2929.4 | 1000000 | 0.54 |
| dc-sortwith | 200000 | 70 | 65 | 64 | **0.91** | 315.4 | 1282 | 200000 | 1.03 |
| dc-sortby-int | 580000 | 102 | 119 | 85 | **0.83** | 521.4 | 4414.4 | 280000 | 1.04 |
| dc-sortby-float | 560000 | 98 | 96 | 81 | **0.83** | 397 | 4582 | 280000 | 1.19 |
| dc-sortby-string | 230000 | 92 | 121 | 120 | **1.30** | 333.3 | 1287.9 | 230000 | 1.34 |
| dc-list-mapn | 1000000 | 65 | 62 | 51 | **0.78** | 358 | 3535.8 | 550000 | 2.00 |
| dc-list-mapn-float | 1000000 | 70 | 46 | 43 | **0.61** | 407.8 | 2859.6 | 600000 | 0.88 |
| dc-regex-replace | 9000 | 236 | 180 | 172 | **0.73** | 319 | 1644.4 | 9000 | 0.76 |
| cb-list-accessor | 900 | 81 | 138 | 133 | **1.64** | 246.7 | 2696.8 | 900 | 1.69 |
| cb-list-any-kernel | 1400 | 20 | 53 | 45 | **2.25** | 40.7 | 90 | 1400 | 2.14 |
| cb-list-filter-pap | 450 | 80 | 56 | 54 | **0.68** | 233.9 | 933.4 | 450 | 0.77 |
| cb-list-map2-kernel | 700 | 68 | 103 | 101 | **1.49** | 237.9 | 2695.8 | 700 | 1.80 |
| cb-array-filter-kernel | 1800 | 38 | 29 | 27 | **0.71** | 228.7 | 346 | 1800 | 0.86 |
| cb-string-map-kernel | 800 | 92 | 15 | 14 | **0.15** | 231.4 | 340.5 | 800 | 0.16 |
| cb-string-filter-char | 1000 | 41 | 20 | 18 | **0.44** | 230.5 | 342.1 | 1000 | 0.50 |
| cb-bytes-map-lambda | 10000000 | 86 | 14 | 15 | **0.17** | 226.3 | 129.3 | 10000000 | 0.16 |
| ki-compare-list | 200000 | 72 | 87 | 82 | **1.14** | 236.4 | 1229.7 | 200000 | 1.26 |
| ki-starts-with | 60 | 56 | 37 | 32 | **0.57** | 228.9 | 937.8 | 60 | 0.68 |
| ki-char-case | 1500 | 36 | 70 | 65 | **1.81** | 40.4 | 90.7 | 1500 | 1.78 |
| ki-string-case | 120 | 63 | 53 | 46 | **0.73** | 235.4 | 942.9 | 120 | 0.78 |
| ki-string-to-int | 250 | 37 | 67 | 59 | **1.59** | 235.5 | 942.8 | 250 | 1.91 |
| ki-string-cons | 120 | 20 | 20 | 20 | **1.00** | 234.1 | 742.8 | 120 | 0.95 |
| *geomean* | | | | | *0.76* | *301* | *1091* | | *0.92* |

#### seqdict / seqset / kv (eco/system) (32)

| workload | size | native ms | JVM ms default | JVM ms steady | steady / native | native MiB | JVM MiB | JS size | JS-size JVM / native |
|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| seqdict-int | 200000 | 85 | 79 | 95 | **1.12** | 479.3 | 3563.9 | 200000 | 0.96 |
| seqdict-string | 250000 | 134 | 135 | 120 | **0.90** | 529.2 | 2802.8 | 130000 | 0.98 |
| seqdict-tuple | 300000 | 142 | 134 | 122 | **0.86** | 583.3 | 3619.8 | 150000 | 1.11 |
| seqdict-custom | 250000 | 132 | 123 | 121 | **0.92** | 529.9 | 3607.8 | 150000 | 1.11 |
| seqdict-churn | 300000 | 139 | 135 | 118 | **0.85** | 278.5 | 3524.3 | 300000 | 0.94 |
| seqdict-update | 300000 | 130 | 122 | 112 | **0.86** | 345.1 | 2719.1 | 300000 | 0.90 |
| seqdict-iterate | 100000 | 279 | 440 | 464 | **1.66** | 470.6 | 3603.4 | 100000 | 1.57 |
| seqdict-small | 300000 | 164 | 135 | 94 | **0.57** | 271.3 | 5287.6 | 300000 | 0.90 |
| seqdict-equality | 100000 | 255 | 498 | 500 | **1.96** | 634.3 | 1316.1 | 100000 | 1.98 |
| seqdict-algebra | 56000 | 130 | 157 | 118 | **0.91** | 481.5 | 2735.2 | 56000 | 1.21 |
| seqset-distinct | 230000 | 118 | 140 | 104 | **0.88** | 368.4 | 2742.8 | 230000 | 1.21 |
| seqset-algebra | 70000 | 109 | 120 | 120 | **1.10** | 424.2 | 2739.7 | 70000 | 1.08 |
| seqdict-union-small | 200000 | 299 | 232 | 235 | **0.79** | 435.7 | 3598.8 | 200000 | 0.78 |
| seqset-union-small | 200000 | 279 | 236 | 226 | **0.81** | 385.4 | 3586.8 | 200000 | 0.84 |
| seqdict-longkey | 40000 | 342 | 196 | 190 | **0.56** | 369.8 | 2757.2 | 40000 | 0.56 |
| seqdict-longkey-reuse | 40000 | 345 | 203 | 203 | **0.59** | 433.2 | 2768.3 | 40000 | 0.60 |
| seqdict-intern | 40000 | 246 | 305 | 304 | **1.24** | 322.4 | 971.4 | 40000 | 1.18 |
| seqdict-prefixkey | 65000 | 109 | 204 | 192 | **1.76** | 2937.7 | 991.3 | 20000 | 1.90 |
| seqdict-prefixkey-fresh | 31000 | 101 | 394 | 382 | **3.78** | 1191 | 1038.5 | 20000 | 3.68 |
| seqdict-collide | 19000 | 98 | 178 | 164 | **1.67** | 3785.4 | 3158 | 1500 | 2.67 † |
| seqdict-multi-lookup | 40000 | 153 | 137 | 146 | **0.95** | 1868.6 | 2438.4 | 40000 | 0.87 |
| seqdict-built-keys | 43000 | 132 | 427 | 398 | **3.02** | 1219.8 | 2867 | 20000 | 2.95 |
| kv-int | 360000 | 137 | 112 | 110 | **0.80** | 489.4 | 3586.8 | 200000 | 1.11 |
| kv-string | 270000 | 129 | 118 | 136 | **1.05** | 476.1 | 3590.7 | 130000 | 1.00 |
| kv-tuple | 340000 | 145 | 112 | 111 | **0.77** | 563.3 | 3595.4 | 150000 | 0.96 |
| kv-custom | 260000 | 120 | 105 | 103 | **0.86** | 481 | 3596.8 | 150000 | 1.16 |
| kv-churn | 620000 | 136 | 125 | 108 | **0.79** | 324.6 | 3545 | 300000 | 0.80 |
| kv-update | 460000 | 152 | 148 | 141 | **0.93** | 395.6 | 3548.6 | 300000 | 1.36 |
| kv-intern | 40000 | 246 | 303 | 298 | **1.21** | 315.7 | 960 | 40000 | 1.19 |
| kv-map-fold | 170000 | 83 | 109 | 109 | **1.31** | 505.8 | 1269.5 | 170000 | 1.30 |
| seqdict-structkeys | 20000 | 101 | 108 | 109 | **1.08** | 274.9 | 1273.7 | 20000 | 1.18 |
| seqset-prefixkey-rounds | 39000 | 145 | 176 | 167 | **1.15** | 345.1 | 986 | 15000 | 1.29 |
| *geomean* | | | | | *1.06* | *530* | *2485* | | *1.14* |

#### hashing / hash-consing (eco/system) (7)

| workload | size | native ms | JVM ms default | JVM ms steady | steady / native | native MiB | JVM MiB | JS size | JS-size JVM / native |
|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| hashcons-plain | 100000 | 120 | 117 | 113 | **0.94** | 289.7 | 1250.9 | 100000 | 1.13 |
| hashcons-hashed | 100000 | 117 | 99 | 111 | **0.95** | 293.3 | 3542.4 | 100000 | 0.76 |
| hasheddict-structkeys | 75000 | 143 | 183 | 180 | **1.26** | 1131.1 | 3488.3 | 20000 | 0.97 |
| traverse-plain | 2700 | 148 | 156 | 155 | **1.05** | 33.8 | 83.7 | 200 | 1.18 |
| traverse-hashed | 2100 | 154 | 265 | 261 | **1.69** | 38.1 | 88.7 | 200 | 1.93 |
| hashed-build | 2500 | 138 | 207 | 209 | **1.51** | 228.1 | 928.7 | 200 | 2.27 |
| hashed-spine | 2600000 | 67 | 54 | 55 | **0.82** | 527.9 | 3856.3 | 1000000 | 1.16 |
| *geomean* | | | | | *1.14* | *204* | *881* | | *1.26* |


### Start-up overhead

A whole process running one workload at size 1, once (warm-up 0, runs 1), so its wall time is
start-up plus exit; median of 11 processes (`startup.json`):

| workload=1 | native | JVM (G1, as measured) | JVM `-XX:+UseSerialGC` | JVM `-Xverify:all` (E2E runner) |
|---|---:|---:|---:|---:|
| fib | 10.3 ms | 156.0 ms | 150.8 ms | 222.5 ms |
| json | 9.4 ms | 167.4 ms | 159.8 ms | 237.5 ms |
| seqdict-int | 9.6 ms | 161.9 ms | 157.6 ms | 230.8 ms |

At the native sizes, whole-process wall time minus 14 x the median (an estimate: warm-up runs are
slower than the median, so it overstates the overhead) is 20-60 ms natively and 170-470 ms on the
JVM (fib 174, binary-trees 218, seqdict-int 317, array-get-seq-1m 332, string-append 459, json
465 ms), the extra being class loading and early interpreted/C1 runs of the warm-up. None of it is
in the timed medians.

## (c) Best and worst ratios

Ranked by JVM-steady / native over the 226 workloads whose native median is at least 10 ms. The
five worst were profiled with JFR (`jfr-top-frames.txt`: top frames with their callers).

### 10 best (JVM fastest relative to native)

| ratio | workload | native → JVM ms | likely cause (from what the workload exercises; not profiled) |
|---:|---|---|---|
| 0.15 | cb-string-map-kernel | 92 → 14 | `String.map Char.toUpper`: the JVM kernel loop has the closure call and the case mapping inlined by C2; natively it is a generic closure call and a case lookup per character |
| 0.15 | list-fold | 143 → 22 | `List.range` + fold of 4.4 M Ints: natively a GC step inside the timed run (1,394 MiB peak; the README notes this workload times in steps); G1's large young generation absorbs it, and C2 scalar-replaces the fold's boxes |
| 0.16 | string-search-affix-rope | 148 → 24 | `startsWith`/`endsWith` on a rope: the JVM flattens the rope once and caches the flat copy (`EStrs.flat`), then compares with vectorised `Arrays.equals`; natively each call reads the affix out of the chunks |
| 0.17 | cb-bytes-map-lambda | 86 → 15 | two fused one-byte decodes with capturing `map` lambdas: C2 inlines the lambdas and eliminates their allocation; natively a closure is built and applied per decode |
| 0.23 | levenshtein | 171 → 39 | per-cell minimum carried along `List`s of short-lived cons cells and tuples: TLAB bump allocation plus escape analysis beat the native allocator/minor GC |
| 0.27 | ja-roundtrip | 92 → 25 | `Json.Auto` encode+decode of the same rows: monomorphic call sites that C2 inlines across the generic codec; natively indirect calls per field |
| 0.31 | dc-array-map-boxed | 100 → 31 | `Array.initialize/map/indexedMap` over records: allocation-bound, cheap on the JVM's TLABs; the native run peaks at 2.5 GiB |
| 0.33 | fasta | 279 → 91 | building 3.5 M characters of text: `String` building is in-place growth of byte arrays on the JVM; natively more copying through the String builders |
| 0.34 | string-slice-large | 29 → 10 | 600-unit slices of a 64 Ki-unit String: a sub-range view/`Arrays.copyOfRange` on the JVM |
| 0.37 | ctor-tokens | 84 → 31 | a list of four-constructor tokens built and scored: allocation and `instanceof`-dispatch on classes per constructor, which C2 profiles well |

### 10 worst

| ratio | workload | native → JVM ms | cause (JFR for the first five) |
|---:|---|---|---|
| 33.5 | string-search-contains-utf8 | 74 → 2,479 | 100 % of samples in `EStrs.indexOf` (`String.contains`): a scalar byte-at-a-time scan for the first unit with `regionEq` on each hit. Native (`StringOps.hpp:819-954`) filters 64 units per step with SSE2 first-and-last-unit compares, or `memchr` for one unit |
| 25.6 | string-search-indexes-rope | 59 → 1,512 | 100 % in `String.indexes` → `EStrs.indexOf`, the same scalar scan, over the cached flat copy of the rope |
| 25.4 | string-eq-prefix | 52 → 1,320 | 88 % in the Elm comparison loop with `Rt.stringEq` → `EStrs.equal` inlined, 11 % in `EStrs.flat` (the keys are ropes, built by `++`): every `==` of two 4,000-unit keys that differ at the end reads all 4,000 units (`equalSlow` → `Arrays.equals`). Natively most of these answer from the two keys' cached hash slots without reading a unit (`StringOps.hpp:2145`, HEAP_088) — the module documents exactly that case. On the JVM those hashes are not there to use |
| 24.9 | string-search-indexes-utf8 | 108 → 2,688 | as indexes-rope: scalar `EStrs.indexOf` |
| 19.3 | string-search-contains-rope | 122 → 2,350 | as contains-utf8: scalar `EStrs.indexOf` (the rope is flattened once and cached) |
| 17.9 | string-search-contains-flat | 72 → 1,285 | the same scan on a UTF-16 (char[]) haystack |
| 15.6 | bytes-frame | 106 → 1,658 | profiled: 49 % in the kernel's generic `Encoder.write` walk, 20 % in Elm `Bytes.Encode.getWidths`, 15 % in `Bytes.width`. The JVM profile has `bytesFusion` off, so each frame builds a `List` of encoder trees, sums their widths in Elm, then interprets them; native fuses the encoder into direct writes |
| 12.7 | bytes-frame-prefixed | 136 → 1,733 | same: no encoder fusion on the JVM |
| 11.8 | string-search-indexes-flat | 102 → 1,203 | scalar `EStrs.indexOf` |
| 11.1 | list-take-drop | 12 → 133 | profiled: `ListOps.take` copies the cells through a growing `ArrayList` (`ArrayList.grow`, `ConsJ.withTail`), `ListOps.drop` walks; natively take/drop on chunked spines share or bulk-copy chunks (native is only 12 ms here) |

Also profiled, as the largest gaps outside strings: **floyd-warshall** (9.2x) and
**array-get-seq-1m** (9.3x) spend 98 % of their samples in elm/core's `Array.getHelp` (the
Elm-compiled trie descent: a `case` on `Node`/`Leaf` per level and a `JsArray.unsafeGet` of a
boxed value); **matmul** (5.1x) is half `JsArrays.getDouble` (unboxing a `Double` from the
`Object[]` leaf) and half its dot-product loop. The `flatarray-get-*` twins, which read a flat
array directly, are 0.4-0.65x native on the JVM (boxed 0.96x, binary search 1.23x), so array access itself is not slow on the JVM:
the elm/core `Array` trie walk is.

## (d) Assessment

**Where the JVM is at parity or ahead.** 85 of 226 reliably-timed workloads are clearly faster on
the JVM (< 0.8x) and 78 are at parity (0.8-1.25x). Ahead: parsers (0.51), JSON (0.72), callbacks
and kernel calls (0.76), FlatArray (0.76), ctor-* (0.82), Strings other than search (0.88), and
dicts/sets (0.94); the classic programs are at parity (1.00) and SeqDict/SeqSet/kv nearly so
(1.06). The pattern: allocation-heavy code with short-lived values (lists of tuples, decoders,
parsers, records), and code that calls closures or kernels at monomorphic sites, where C2's
inlining, escape analysis and TLAB allocation beat native's out-of-line closure calls and
allocator. The default warm-up (3 runs) already gets most of the way: 1.20x overall against 1.10x
steady; 17 workloads improve
by more than 30 % with the longer warm-up (among them the bytes rows decoders, array-build,
`*-foldl-boxed-acc`, seqdict-small, ja-roundtrip, list-map), which is where JIT warm-up matters.

**Where it is behind, and why** (1.25-2x: 29 workloads, 2-5x: 16, 5x and more: 18):

1. **String search kernels (the biggest gaps, 5-34x).** `EStrs.indexOf` is a scalar per-unit
   first-character scan for every form; native filters 64 units per step with SSE2 (first and
   last unit of the needle) or `memchr`. This one method explains every string-search-contains-*,
   -indexes-* and -split-* row and string-search-rope-tiny-leaves (11x), and the string-search
   category's 5.4x geomean (12x at the JavaScript sizes, where the haystack scans dominate more).
2. **Long-String equality without a cached hash (string-eq-prefix 25x, string-eq-mixed 3.6x,
   seqdict-prefixkey-fresh 3.8x, seqdict-built-keys 3.0x, seqdict-prefixkey 1.8x,
   seqdict-collide 1.7x).** Native answers unequal long keys from their hash slots and composes a
   `++` result's hash from its hashed parts; on the JVM ropes built by `++` carry no hash, so each
   comparison flattens (once) and reads the whole common prefix.
3. **elm/core `Array` reads (array-get-* 2.8-5x, array-bsearch-1m 3.8x, floyd-warshall 9.2x,
   array-get-seq-1m 9.3x, matmul 5.1x, brainfuck 2.2x).** `Array.get` runs as compiled Elm
   (`getHelp`: a `case` per trie level, a boxed leaf element) and is not inlined to a tight
   index-and-mask walk; `Float` elements come back as boxed `Double`s. FlatArray's direct reads
   are faster than native, so this is the code shape, not the memory. (The JVM profile has
   `spanIntrinsics` off.) Arrays geomean 1.74x.
4. **elm/bytes encoding without fusion (bytes-frame 15.6x, bytes-frame-prefixed 12.7x).** The JVM
   profile turns `bytesFusion` off, so `Encode.sequence (List.map …)` builds the encoder tree,
   computes widths in Elm and interprets it in `Encoder.write`. The other bytes workloads are at
   parity or faster (decoding is fine: bytes-f32-rows 0.44x, decoded-snapshot 0.57x).
5. **List span kernels (lists 1.93x; list-take-drop 11x, list-append 5.4x, list-reverse 3.0x,
   list-foldr 1.7x, list-map-cons 1.8x, list-walk-* 1.8x).** `ListOps.take/append` copy cells one
   by one through a growing `ArrayList`; native shares or bulk-copies chunks. Several of these
   native times are small (12-40 ms), so they are also start-of-run sensitive.
6. **Boxing and wrappers in tight scalar loops (numeric & bitwise 1.34x: fib 1.8x, spectral-norm
   2.05x, popcount 2.5x, prng 1.9x, nsieve-bits 1.8x, sha256 1.6x; ctor-wrapper 2.3x).** The JVM
   profile keeps `eraseWrappers`, `eraseUnboxed`, `nullableMaybe`, `taggedUnions` and the sret
   options off, so single-constructor wrappers are allocated (ctor-wrapper) and values crossing
   generic (`Object`) boundaries are boxed — the boxing allow-list. Float-heavy loops that stay in
   one function are fine (nbody 0.62x, float-sum 0.52x, mandelbrot 1.12x).
7. **Generic structural equality / iteration over SeqDict (seqdict-equality 1.96x,
   seqdict-iterate 1.66x, traverse-hashed 1.69x)**: `Structural.notSame` walks and
   per-element closure calls in kernel loops.
8. **GC and memory.** With G1's defaults the JVM's peak RSS is 3.4x native by geomean (985 MiB
   against 290 MiB), up to 5.4 GiB (bytes-u8-rows, seqdict-small 5.3 GiB): G1 sizes the young
   generation to the 7.35 GiB maximum heap rather than to the live data. Workloads that allocate
   little (the string-search and array-get ones, matmul, floyd-warshall) stay at 65-200 MiB, below
   native's floor of about 228 MiB.
   Time spent in GC is not a visible cost in these figures — G1's big young generation is part of
   why allocation-heavy workloads win — but the memory is. `docs/jvm-backend.md` recommends
   `-XX:+UseSerialGC`, which keeps the heap near the live data; it was not used here, by design.
9. **Start-up**: about 150 ms per process (155-170 ms with G1, 150-160 ms with SerialGC; +65-70 ms
   more with the E2E runner's `-Xverify:all`) against about 10 ms natively, plus 150-450 ms of
   class loading and interpretation spread over the first runs. Irrelevant for these timed medians,
   decisive for short command-line runs.

**What would close the largest gaps**, in order of payoff:

1. A vectorised `EStrs.indexOf`: a SWAR scan (8 bytes per `long` read through a `ByteBuffer`
   view, no `VarHandle` per D10) or a block filter on the needle's first and last unit, plus a
   `String.indexOf`-style intrinsic path where the haystack is byte-form; and for one-unit needles a
   fast single-byte search. Closes the 13 string-search rows (category 5.4x → near parity).
2. Hash caching for ropes: compose the raw CRC32C hash of `a ++ b` from cached parts (as native
   does) and fill it when a String is hashed, so `EStrs.equal`/`equalSlow` can reject on differing
   hashes before flattening; cheap first/last-unit checks for the rope path as `equal` has for flat
   byte strings. Closes string-eq-prefix and the long-key SeqDict rows.
3. Turn on bytes encoder fusion for the JVM profile (or give `Encoder` a width-precomputed fast
   path for `sequence` of fixed-width records): the two bytes-frame rows (13-16x).
4. An `Array.get`/`Array.set` intrinsic (or `spanIntrinsics`/`arrayTemplates` coverage of
   `getHelp`) that descends the trie with shifts and masks over typed leaves (`long[]`/`double[]`
   for Int/Float arrays) without boxing: the arrays category and floyd-warshall/matmul/brainfuck.
5. Chunk-aware `ListOps.take/drop/append/reverse` (bulk copies into presized cells, shared
   tails), instead of per-cell `ArrayList` growth.
6. Narrowing the boxing allow-list for hot scalar paths (wrapper erasure, unboxed fields) once the
   JVM profile can carry `eraseWrappers`/`eraseUnboxed`.
7. For memory, recommend (as the docs do) `-XX:+UseSerialGC` or a `-Xmx` for jar launches, and
   for start-up, AppCDS/AOT cache (JDK 27's `-XX:AOTCache`) for the runtime and program classes.

Items 1-4 alone address every workload worse than 5x except list-take-drop/list-append; with them
the overall geomean would be expected to drop from 1.10x to roughly parity.
