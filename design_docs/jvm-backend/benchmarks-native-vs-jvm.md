# Compute benchmarks: eco native vs eco JVM

Date: 2026-12-13. The whole compute suite in `examples/benchmarks` — **229 workloads** (171
portable, 58 eco/system-only; the suite has 90 source modules, several of which define many
workloads) — on eco's native backend and on eco's JVM backend, each workload in a fresh process
per backend, both doing the same work at the same size. Raw data:
`design_docs/jvm-backend/benchmarks-native-vs-jvm/`.

This document holds three result sets. The **Phase 6** section just below is the re-run on the final phase-6 tree (2026-12-15); the **final tree** section after it is the re-run on the final phase-5 tree. The rest of the document, sections (a)-(d), is the **earlier run**, before the string-search, hash and typed-equality fixes; its method applies to both.

**Headline (earlier run, before string-search/hash/typed-eq fixes).** At the native sizes the JVM backend's geometric-mean time is **1.10x native**
after a long warm-up (steady) and **1.20x** with the suite's default warm-up (3). 163 of the 226
reliably-timed workloads are at parity or faster on the JVM; the gap is concentrated in a few
kernels: substring search (5-34x), `Array.get` on elm/core's `Array` (4-9x), the elm/bytes
encoder without fusion (13-16x), long-String equality without a cached hash (25x) and some
List span kernels. The JVM uses about **3.4x the memory** (geomean peak RSS 985 MiB against 290
MiB) under G1's default heap sizing, and pays about **150 ms of start-up** per process (native:
about 10 ms). Every workload built, ran and passed its self-check on both backends; none crashed
or timed out.

## Phase 6 (2026-12-15, after bytes fusion, string search, forward lists and chunked lists)

The same suite, sizes and harness, re-run on the final phase-6 tree by the plan-05 close-out agent
(`plans/jvm-phase6-05-gates-and-close-out.md`), with the K8 protocol. Raw data, scripts and the full
per-workload table: `benchmarks-native-vs-jvm/phase6-final/` (`results.json` the whole suite,
`results-rows-n3.json` / `results-rows-n5.json` this phase's rows, `ab-*.json` and `bisect-*.json` the A/B
checks, `tables.md`, `README.md`).

- **Tools.** `eco-jvmc` `6f6af57099192fedd8bf88bcd8189f0b`, runtime jar `483e3e29a7e9d26bbceb3b292d22aa6a`,
  Stage 1 `guida.js` `18bf29bce4d5a8f9d0ca9ee7439bbf41` (profile with `bytesFusion.enabled`), `build/bench.jar`
  `87c0ea0577b614aa47b9bc231fdc20cf` (built from today's `src/`, which now prints `samplesMs`). Native program:
  the phase-5 one, `c4300dc6…` (native unchanged); native medians moved by a geomean factor of 1.002.
- **Runs**, all under `flock /tmp/jvm2/heavy.lock`, each started at 1-minute load below 1.5, foreign load
  (CPU outside the run's process tree, sampled every 10 s) at most 0.15 / 0.43 / 0.15 cores:
  1. the whole suite, **one process** per workload and mode (native 3/11, JVM default 3/11, JVM steady
     20:15), 01:13-01:50 UTC, compared with the phase-5 final tree (`final-tree/results-native-sizes.json`,
     also one process);
  2. this phase's 42 rows, **N = 3** processes, steady only, 01:50-01:59, compared with `phase6-baseline/`
     (the same protocol on the phase-5 tools);
  3. the rows whose N = 3 process medians spread by more than 10%, plus `list-short` and `cb-list-accessor`,
     **N = 5**, 02:08-02:10;
  4. A/B checks of every slower row: the phase-5 `bench.jar` (`4c8ab1bb…`, from `phase6-baseline`) against
     this one, alternating, three processes each; and a bisection over the `bench.jar`s the phase-6 agents
     built after each stage (one process each).

**Headline.** The JVM's geometric mean is **0.89x native steady** (phase 5 final: 1.02) and **0.96x with the
default warm-up** (1.08); over the 226 workloads with a native median of at least 10 ms, 0.88x (1.00). Lists
went from 2.14x to 1.18x, string search from 1.99x to 0.87x and bytes from 1.14x to 0.65x; peak RSS fell
(geomean 1,014 → 896 MiB). Every workload passed its self-check on both backends. **Not every workload is
faster: `sexpr` (6.3x slower than phase 5), `levenshtein` (2.1x) and `fannkuch-redux` (1.66x) regressed for
reasons found below, and `word-freq` by 17%.**

### Per-category geometric means (JVM / native, native sizes)

| category | n | steady: phase 5 final | **phase 6** | default: phase 5 final | **phase 6** | JVM MiB steady: phase 5 | **phase 6** |
|---|---:|---:|---:|---:|---:|---:|---:|
| numeric & bitwise | 14 | 1.33 | **1.28** | 1.39 | **1.36** | 578 | **547** |
| classic programs | 14 | 1.00 | **1.06** | 1.02 | **1.06** | 870 | **834** |
| lists | 15 | 2.14 | **1.18** | 2.17 | **1.30** | 848 | **536** |
| dicts & sets (elm/core) | 13 | 0.95 | **0.94** | 1.00 | **0.99** | 1584 | **1290** |
| strings | 20 | 0.69 | **0.69** | 0.75 | **0.74** | 593 | **586** |
| string-search forms | 13 | 1.99 | **0.87** | 2.03 | **0.90** | 271 | **297** |
| bytes | 11 | 1.14 | **0.65** | 1.40 | **0.79** | 3045 | **2449** |
| json | 22 | 0.74 | **0.71** | 0.79 | **0.76** | 1765 | **1654** |
| parsers | 5 | 0.52 | **0.72** | 0.60 | **0.76** | 1677 | **1277** |
| arrays | 16 | 1.76 | **1.70** | 1.92 | **1.84** | 508 | **506** |
| flatarray (eco/system) | 14 | 0.80 | **0.77** | 0.87 | **0.85** | 438 | **435** |
| ctor-* | 6 | 0.81 | **0.80** | 0.88 | **1.10** | 903 | **1026** |
| callbacks & kernel calls | 27 | 0.79 | **0.70** | 0.84 | **0.73** | 1089 | **960** |
| seqdict / seqset / kv (eco/system) | 32 | 0.90 | **0.88** | 0.95 | **0.95** | 2587 | **1926** |
| hashing / hash-consing (eco/system) | 7 | 1.15 | **1.06** | 1.14 | **1.06** | 958 | **834** |
| **all** | 229 | 1.02 | **0.89** | 1.08 | **0.96** | 1014 | **896** |
| native >= 10 ms | 226 | 1.00 | **0.88** | 1.07 | **0.94** | 1049 | **925** |

Of the 226 workloads with a native median of at least 10 ms: 94 faster on the JVM (< 0.8), 85 at parity (0.8-1.25), 32 1.25-2x slower, 11 2-5x slower and 4 5x or more slower.

### 10 best (steady, phase 6)

| ratio | workload | native → JVM ms | phase 5 final ratio |
|---:|---|---|---:|
| 0.12 | list-fold | 144 → 17 | 0.16 |
| 0.14 | cb-string-map-kernel | 97 → 14 | 0.16 |
| 0.16 | cb-bytes-map-lambda | 90 → 14 | 0.16 |
| 0.22 | list-map | 63 → 14 | 0.70 |
| 0.26 | float-sum | 57 → 15 | 0.53 |
| 0.30 | string-slice-large | 30 → 9 | 0.33 |
| 0.33 | fasta | 274 → 90 | 0.33 |
| 0.33 | list-filter | 24 → 8 | 1.08 |
| 0.34 | adler32 | 123 → 42 | 0.40 |
| 0.35 | jr-rows-decode-value | 124 → 44 | 0.40 |

### 10 worst (steady, phase 6)

| ratio | workload | native → JVM ms | phase 5 final ratio |
|---:|---|---|---:|
| 9.30 | floyd-warshall | 184 → 1711 | 9.46 |
| 8.84 | array-get-seq-1m | 157 → 1388 | 9.10 |
| 5.46 | array-get-1k | 89 → 486 | 5.43 |
| 5.22 | array-get-32 | 101 → 527 | 5.28 |
| 4.99 | matmul | 149 → 744 | 4.92 |
| 4.32 | array-get-1m-float | 76 → 328 | 3.98 |
| 4.08 | array-get-1m | 77 → 314 | 4.19 |
| 3.79 | array-bsearch-1m | 886 → 3355 | 3.93 |
| 3.41 | sexpr | 141 → 481 | 0.55 |
| 2.89 | ja-decode-handwritten | 177 → 512 | 3.20 |


### This phase's rows (N = 3 processes; rows marked N=5 from the five-process run)

Steady; ms; min and median of the process medians; native from `phase6-baseline`.

| row | native med (baseline) | JVM baseline min / med | **JVM phase 6 min / med** | process medians | med after/before | **ratio to native** | baseline ratio | peak MiB before → after |
|---|---:|---:|---:|---|---:|---:|---:|---|
| bytes-frame | 107 | 1670 / 1698 | **138 / 141** | 138 / 141 / 141 | 0.08 | **1.32x** | 15.87x | 943 → 930 |
| bytes-frame-prefixed | 138 | 1740 / 1743 | **183 / 184** | 184 / 186 / 183 | 0.11 | **1.33x** | 12.63x | 932 → 933 |
| string-search-contains-flat | 76 | 180 / 185 | **44 / 44** | 45 / 44 / 44 | 0.24 | **0.58x** | 2.43x | 96 → 149 |
| string-search-contains-utf8 | 76 | 290 / 310 | **73 / 75** | 75 / 75 / 73 | 0.24 | **0.99x** | 4.08x | 92 → 92 |
| string-search-contains-rope | 125 | 266 / 270 | **65 / 65** | 68 / 65 / 65 | 0.24 | **0.52x** | 2.16x | 89 → 90 |
| string-search-indexes-flat | 100 | 170 / 184 | **59 / 60** | 60 / 59 / 60 | 0.33 | **0.60x** | 1.84x | 155 → 214 |
| string-search-indexes-utf8 | 108 | 274 / 285 | **100 / 100** | 100 / 100 / 101 | 0.35 | **0.93x** | 2.64x | 94 → 164 |
| string-search-indexes-rope | 59 | 149 / 150 | **53 / 55** | 56 / 53 / 55 | 0.37 | **0.93x** | 2.54x | 95 → 161 |
| string-search-split-flat | 68 | 125 / 127 | **52 / 52** | 52 / 52 / 53 | 0.41 | **0.76x** | 1.87x | 194 → 503 |
| string-search-split-utf8 | 133 | 323 / 326 | **150 / 150** | 150 / 152 / 150 | 0.46 | **1.13x** | 2.45x | 366 → 973 |
| string-search-split-rope | 81 | 204 / 205 | **90 / 91** | 91 / 90 / 93 | 0.44 | **1.12x** | 2.53x | 361 → 377 |
| string-search-affix-flat | 122 | 120 / 121 | **123 / 127** | 128 / 127 / 123 | 1.05 | **1.04x** | 0.99x | 1249 → 807 |
| string-search-affix-utf8 | 104 | 181 / 182 | **188 / 191** | 196 / 191 / 188 | 1.05 | **1.84x** | 1.75x | 2701 → 724 |
| string-search-affix-rope | 147 | 53 / 54 | **57 / 57** | 57 / 57 / 58 | 1.06 | **0.39x** | 0.37x | 963 → 934 |
| string-search-rope-tiny-leaves | 51 | 199 / 205 | **85 / 85** | 85 / 86 / 85 | 0.41 | **1.67x** | 4.02x | 370 → 948 |
| string-html-scan | 86 | 95 / 108 | **80 / 80** | 81 / 80 / 80 | 0.74 | **0.93x** | 1.26x | 949 → 942 |
| list-take-drop (N=5) | 12 | 101 / 101 | **33 / 34** | 47 / 33 / 46 / 34 / 33 | 0.34 | **2.83x** | 8.42x | 931 → 928 |
| list-append (N=5) | 17 | 92 / 94 | **31 / 31** | 31 / 31 / 38 / 31 / 31 | 0.33 | **1.82x** | 5.53x | 934 → 929 |
| list-length | 0 | 91 / 91 | **46 / 46** | 46 / 46 / 46 | 0.51 | **-** | - | 70 → 71 |
| list-reverse (N=5) | 25 | 72 / 72 | **39 / 39** | 39 / 41 / 39 / 39 / 39 | 0.54 | **1.56x** | 2.88x | 2686 → 2685 |
| list-foldr | 63 | 105 / 105 | **101 / 105** | 101 / 105 / 109 | 1.00 | **1.67x** | 1.67x | 927 → 929 |
| list-indexed-map (N=5) | 21 | 36 / 36 | **22 / 24** | 26 / 26 / 22 / 22 / 24 | 0.67 | **1.14x** | 1.71x | 2685 → 1012 |
| list-map-cons (N=5) | 40 | 73 / 78 | **42 / 53** | 66 / 44 / 53 / 42 / 54 | 0.68 | **1.32x** | 1.95x | 2686 → 2677 |
| list-filter-map (N=5) | 40 | 35 / 37 | **30 / 30** | 30 / 30 / 31 / 31 / 30 | 0.81 | **0.75x** | 0.93x | 2684 → 928 |
| list-map (N=5) | 57 | 29 / 29 | **13 / 16** | 13 / 16 / 25 / 14 / 22 | 0.55 | **0.28x** | 0.51x | 2332 → 2182 |
| list-walk-map | 73 | 138 / 144 | **102 / 102** | 104 / 102 / 102 | 0.71 | **1.40x** | 1.97x | 66 → 64 |
| list-walk-take | 93 | 135 / 135 | **109 / 112** | 112 / 109 / 115 | 0.83 | **1.20x** | 1.45x | 66 → 64 |
| cb-list-accessor (N=5) | 83 | 133 / 134 | **89 / 89** | 89 / 89 / 90 / 89 / 91 | 0.66 | **1.07x** | 1.61x | 2692 → 2688 |
| cb-list-map2-kernel | 69 | 102 / 102 | **75 / 77** | 77 / 75 / 78 | 0.75 | **1.12x** | 1.48x | 2696 → 1217 |
| cb-list-any-kernel (N=5) | 21 | 53 / 64 | **26 / 28** | 28 / 35 / 26 / 35 / 26 | 0.44 | **1.33x** | 3.05x | 89 → 87 |
| dc-list-mapn | 61 | 43 / 47 | **38 / 38** | 39 / 38 / 38 | 0.81 | **0.62x** | 0.77x | 3623 → 2093 |
| hot-lambda | 123 | 151 / 154 | **91 / 91** | 91 / 91 / 98 | 0.59 | **0.74x** | 1.25x | 2683 → 2681 |
| list-short (N=5) | 51 | 46 / 46 | **29 / 30** | 30 / 29 / 30 / 30 / 31 | 0.65 | **0.59x** | 0.90x | 2683 → 927 |
| nqueens | 395 | 175 / 178 | **154 / 155** | 154 / 155 / 160 | 0.87 | **0.39x** | 0.45x | 925 → 927 |
| sudoku | 116 | 149 / 150 | **147 / 149** | 147 / 149 / 154 | 0.99 | **1.28x** | 1.29x | 944 → 945 |
| sort | 121 | 142 / 143 | **128 / 133** | 128 / 134 / 133 | 0.93 | **1.10x** | 1.18x | 2174 → 613 |
| base64 | 128 | 110 / 113 | **108 / 113** | 115 / 113 / 108 | 1.00 | **0.88x** | 0.88x | 5435 → 4724 |
| utf8-bytes (N=5) | 84 | 67 / 68 | **56 / 58** | 62 / 56 / 58 / 65 / 58 | 0.85 | **0.69x** | 0.81x | 3892 → 2993 |
| adler32 | 124 | 51 / 51 | **42 / 42** | 42 / 45 / 42 | 0.82 | **0.34x** | 0.41x | 4357 → 4474 |
| bytes-dynamic (N=5) | 92 | 58 / 58 | **32 / 34** | 33 / 39 / 32 / 34 / 50 | 0.59 | **0.37x** | 0.63x | 5336 → 3574 |
| bytes-static | 63 | 51 / 72 | **42 / 43** | 44 / 42 / 43 | 0.60 | **0.68x** | 1.14x | 4337 → 3430 |


### Rows slower than before, with A/B checks

Steady (JVM steady median; A/B = three alternating processes, phase-5 jar against this one):

| workload | single run before → after | A/B medians (p5 / phase 6) | verdict | stage (bisection) | cause |
|---|---|---|---|---|---|
| sexpr | 79 → 481 | 74 / 464 (6.3x) | **real** | plan 04 S1-S3 install (s1 jar 70 → s3 jar 466) | `SExpr_eval` grew from 7,167 to 15,818 bytecode bytes with the S3 chunk arms of the list templates inlined into it, over HotSpot's 8,000-byte huge-method limit: it is never JIT-compiled (0 compile events; 84% of samples are its own interpreted frames). No other method of the benchmark crossed the limit |
| levenshtein | 38 → 78 | 39 / 82 (2.1x) | **real** | plan 04 S4 (s3 38 → s4 79) | `List.drop` on producer chunks makes a view (`ListOps.drop` → `ChunkC.viewAt`), and the hand-written recursion over the result steps with `tail()`, one view per element: 1.65 views per chunk element (`-Deco.lists.viewCount`) |
| fannkuch-redux | 163 → 275 | 163 / 271 (1.66x) | **real** | plan 04 S4 (s3 99 → s4 266; plan 03 had made it 97) | `List.reverse (List.take k p) ++ List.drop k p` on 9-element lists: 3.8 M chunks of about 6 elements built by `ChunkBuilder` (producers chunk from 4 elements), then `drop`/`viewAt` views and pattern matching |
| word-freq | 90 → 122 | 94 / 110 (1.17x) | **real** | not bisected | not profiled; 0 views per chunk element |
| string-concat | 37 → 47 | 45 / 47 | noise | | |
| string-join | 43 → 54 | 54 / 51 | noise (faster) | | |
| hashcons-plain | 113 → 130 | 121 / 130 (1.07x) | within spread (p5 114-133) | | |
| binary-format | 74 → 84 | 77 / 80 (1.04x) | within 5% | | |

Default warm-up (3/11; same A/B with `--warmup 3 --runs 11`), rows more than 10% slower in the single run:

| workload | single run before → after | A/B medians | verdict |
|---|---|---|---|
| ctor-tokens | 40 → 197 | 41 / 181 (4.4x) | **real at warm-up 3, steady unchanged (31 → 30)**: a JIT-timing outcome; the stage jars give 42, 39, 40, 196, 109, 39, 35, 198, 185 in order, so no one stage causes it |
| dict-algebra | 124 → 151 | 132 / 157 (1.19x) | real at warm-up 3 (steady 133 → 121, faster) |
| dc-sortby-int | 109 → 124 | 104 / 121 (1.16x) | real at warm-up 3 (steady 115 → 106) |
| seqdict-tuple | 134 → 153 | 128 / 145 (1.13x) | real at warm-up 3 (steady equal) |
| kv-tuple | 112 → 124 | 113 / 125 (1.11x) | real at warm-up 3 (steady 111 → 108) |
| dc-sortby-float | 96 → 122 | 102 / 112 (1.10x) | borderline, warm-up only |
| seqdict-custom | 118 → 142 | 121 / 128 (1.06x) | within spread |
| binary-format | 74 → 99 | 77 / 83 (1.08x) | within spread |
| flatarray-foldl-boxed-acc | 43 → 68 | 65 / 62 | noise (bimodal in both) |
| json-parser | 107 → 118 | 109 / 109 | noise |

The warm-up-only costs are plausibly the larger generated code (chunk arms in templates, cursor walks) taking
longer to reach C2; they were not profiled. Of this phase's 42 rows none is more than 10% slower than
`phase6-baseline` (the worst, `string-search-affix-rope`, 1.06x median, 1.08x min).

### Peak RSS of the string-search and list rows

Above: the "peak MiB" column (largest steady process). The string-search rows that search the same long
haystack repeatedly grew, as plan 02 measured (`contains-flat` 96 → 149, `indexes-*` 94-155 → 161-214,
`split-flat` / `-utf8` 194 / 366 → 503 / 973, `rope-tiny-leaves` 370 → 948 MiB), while the affix rows fell
(1,249 / 2,701 → 807 / 724). The live heap is not larger: G1 grows the heap because the same allocation now
happens in a third to a quarter of the time (plan 02, As built; accepted as G1 heap sizing). The list rows are
unchanged or lower (`list-indexed-map`, `list-filter-map`, `list-short` 2.7 GB → 0.9-1.0 GB).

### P6-06 regression fixes (2026-12-15)

The `phase6-final` results above are kept; the regression fixes of P6-06 (plan 04 As built, phase6-report.md §9) were
measured against them with the same harness. Raw data: `benchmarks-native-vs-jvm/phase6-p606/` (`results.json` the
whole suite, N = 1; `results-rows-n5.json` / `results-rows-n5-A.json` the rows, N = 5, new and phase-6 tools; `ab-*.json`
the A/B checks; `selfcompile.tsv`). Tools: eco-jvmc `10ab650e…` (output identical to the gated private build
`4abdff74…`), runtime jar `9717ae0d…`, `build/bench.jar` built with them; native program unchanged. Every run under the
heavy lock, started at 1-minute load below 1.5, foreign load at most 0.17 cores.

| row (JVM steady, N=5, ms min/median) | phase-6 tools | P6-06 | native |
|---|---:|---:|---:|
| sexpr | 465/472 | **69/69** | 142 |
| unicode-string | 47/53 | **41/42** | 55 |
| levenshtein | 79/82 | **46/47** | 172 |
| fannkuch-redux | 271/273 | **104/106** | 155 |
| word-freq | 110/112 | 110/111 | 121 |
| list-take-drop | 33/33 | 33/34 | 12 |
| list-append | 30/31 | 30/31 | 17 |
| list-reverse | 39/40 | 41/42 | 26 |
| list-foldr | 101/101 | 102/102 | 63 |
| list-length | 46/46 | 46/46 | 0 |
| list-map-cons | 44/48 | 44/44 | 40 |
| list-indexed-map | 23/25 | 22/22 | 21 |
| cb-list-accessor | 90/91 | 89/91 | 83 |
| list-short | 29/30 | 30/30 | 52 |
| nqueens | 150/151 | 150/152 | 392 |
| list-map | 14/20 | 14/14 | 56 |
| sort | 131/136 | 130/134 | 120 |

Whole suite against `phase6-final`: geomean JVM/native 0.88 → 0.86 steady and 0.95 → 0.92 at the default warm-up
(227 workloads with a native time). The 29 rows more than 10% slower in the single run (12 steady, 17 default
warm-up) were A/B-checked with 3 alternating processes, and the 6 still apart with 5: none is slower beyond its
spread (dc-array-map-int, dc-list-mapn-float, lexer and cb-array-filter-kernel are bimodal in both trees).
list-reverse's median moved 40 → 42 with overlapping spreads (39-45 against 41-50).

## Final tree (re-run 2026-12-13, after the string-search, hash and typed-equality fixes)

The same suite, sizes, harness and protocol as sections (a)-(d) below, re-run on the final phase-5
tree by the final re-gate agent. Sections (a)-(d) keep the **earlier run** ("before
string-search/hash/typed-eq fixes"); its figures appear below as "before". Raw data:
`benchmarks-native-vs-jvm/final-tree/` (`results-native-sizes.json`, `results-js-sizes.json`,
`run-all.log`, plus the A/B and compare checks quoted below).

What changed since the earlier run:
- **Runtime jar** `8bb2582d0f5546b33f2dbf9ba6ec7917` (was `7bcd05d9…`). It adds the vectorisable `EStrs.indexOf`,
  composed and cached rope hashes, hash-based inequality for long strings, the append policy that
  hashes long unhashed parts (as native), and the short String compare fast path.
- **`eco-jvmc`** `00347f9bf2ce76509420b65e19add484`. It is the tree's build; it lowers all 5,577 corpus inputs
  byte-identically to the `438dc1a6…` the brief names. It generates `eco/program/Eq.eq$<id>` methods.
- **Stage 1 `guida.js`** `cf41e65e…`. The JVM profile now has `valueEqTypes: true`.
- **Programs.** `build/bench.jar` is md5 `c2421cb12390a030d888dee8b3e0ef2c`. The native program, rebuilt from the
  same native `eco` (`f00e487c…`), is byte-identical to the earlier one (`c4300dc6…`).
- **Runs.** Both ran under `flock /tmp/jvm2/heavy.lock`, each starting at load below 2. The native
  sizes (default 3/11 and steady 20:15) ran 20:55-21:35; the JavaScript sizes ran 21:35-21:49.
  Native medians moved by a geomean factor of 0.995 against the earlier run.
- **Start-up** was not re-measured (`startup.json` is the earlier run's).

**Headline (final tree).** At the native sizes the JVM's geometric-mean time is **1.02x native
steady** (before: 1.10) and **1.08x with the default warm-up** (before: 1.20). At the JavaScript
sizes it is 1.08x (before: 1.18). Over the 226 reliably-timed workloads the geomean is **1.00x**.
Every workload built, ran and passed its self-check on both backends.

The string-search category fell from 5.39x to 1.99x steady, because `EStrs.indexOf` is now
vectorisable: the contains/indexes rows are 7-10x faster than before, but still 1.7-4.2x native. String equality fell sharply:
`string-eq-prefix` went from 25x to 0.81x, because long unequal Strings now differ by hash. SeqDict/kv
went from 1.06 to 0.90, as the long-key rows improved 2.5-4x. The three `string-search-affix-*` rows
got 2-4x slower; see below.

### Per-category geometric means: before and final

| category | n | steady / native: before | **final** | default / native: before | **final** | JS sizes default / native: before | **final** | JVM MiB final |
|---|---:|---:|---:|---:|---:|---:|---:|---:|
| numeric & bitwise | 14 | 1.34 | **1.33** | 1.38 | **1.39** | 1.42 | **1.46** | 578 |
| classic programs | 14 | 1.00 | **1.00** | 1.03 | **1.02** | 1.02 | **1.01** | 870 |
| lists | 15 | 1.93 | **2.14** | 2.18 | **2.17** | 1.80 | **1.78** | 848 |
| dicts & sets (elm/core) | 13 | 0.94 | **0.95** | 1.02 | **1.00** | 1.00 | **0.99** | 1584 |
| strings | 20 | 0.88 | **0.69** | 0.96 | **0.75** | 0.80 | **0.80** | 593 |
| string-search forms | 13 | 5.39 | **1.99** | 5.37 | **2.03** | 12.00 | **2.50** | 271 |
| bytes | 11 | 1.14 | **1.14** | 1.40 | **1.40** | 1.14 | **0.90** | 3045 |
| json | 22 | 0.72 | **0.74** | 0.77 | **0.79** | 0.78 | **0.77** | 1765 |
| parsers | 5 | 0.51 | **0.52** | 0.59 | **0.60** | 0.57 | **0.56** | 1677 |
| arrays | 16 | 1.74 | **1.76** | 1.91 | **1.92** | 1.93 | **2.00** | 508 |
| flatarray (eco/system) | 14 | 0.76 | **0.80** | 0.88 | **0.87** | 0.87 | **0.94** | 438 |
| ctor-* | 6 | 0.82 | **0.81** | 0.88 | **0.88** | 0.91 | **0.93** | 903 |
| callbacks & kernel calls | 27 | 0.76 | **0.79** | 0.85 | **0.84** | 0.92 | **0.90** | 1089 |
| seqdict / seqset / kv (eco/system) | 32 | 1.06 | **0.90** | 1.11 | **0.95** | 1.14 | **1.01** | 2587 |
| hashing / hash-consing (eco/system) | 7 | 1.14 | **1.15** | 1.13 | **1.14** | 1.26 | **1.19** | 958 |
| **all** | 229 | 1.10 | **1.02** | 1.20 | **1.08** | 1.18 | **1.08** | 1014 |

Of the 226 workloads with a native median of at least 10 ms: 83 are clearly faster on the JVM (< 0.8), 80 at parity (0.8-1.25), 36 1.25-2x slower, 19 2-5x slower and 8 5x or more slower (geomean over them 1.00; before: 1.09).

### 10 best (final tree)

| ratio | workload | native → JVM ms (steady) | before |
|---:|---|---|---:|
| 0.16 | cb-string-map-kernel | 90 → 14 | 0.15 |
| 0.16 | list-fold | 136 → 22 | 0.15 |
| 0.16 | cb-bytes-map-lambda | 86 → 14 | 0.17 |
| 0.22 | levenshtein | 175 → 38 | 0.23 |
| 0.33 | string-slice-large | 30 → 10 | 0.34 |
| 0.33 | fasta | 272 → 91 | 0.33 |
| 0.36 | string-search-affix-rope | 146 → 53 | 0.16 |
| 0.37 | ctor-tokens | 83 → 31 | 0.37 |
| 0.40 | adler32 | 122 → 49 | 0.43 |
| 0.40 | jr-rows-decode-value | 126 → 51 | 0.39 |

### 10 worst (final tree)

| ratio | workload | native → JVM ms (steady) | before |
|---:|---|---|---:|
| 15.74 | bytes-frame | 107 → 1684 | 15.64 |
| 12.59 | bytes-frame-prefixed | 137 → 1725 | 12.74 |
| 10.75 | list-take-drop | 12 → 129 | 11.08 |
| 9.46 | floyd-warshall | 183 → 1731 | 9.20 |
| 9.10 | array-get-seq-1m | 154 → 1401 | 9.28 |
| 5.47 | list-append | 17 → 93 | 5.39 |
| 5.43 | array-get-1k | 92 → 500 | 5.44 |
| 5.28 | array-get-32 | 98 → 517 | 4.98 |
| 4.92 | matmul | 144 → 709 | 5.11 |
| 4.44 | string-search-rope-tiny-leaves | 50 → 222 | 11.06 |

The ten worst are now the gaps left by items 3-5 of (d): bytes encoder fusion, the elm/core
`Array` trie walk and List span kernels. The worst string-search row, `string-search-rope-tiny-leaves`,
is 4.4x, down from 11x.

### Workloads more than 15% slower (JVM steady, final against before)

| workload | JVM steady before → final ms | x | JVM default before → final ms | x | native before → final ms |
|---|---|---:|---|---:|---|
| string-search-affix-utf8 | 46 → 185 | 4.02 | 55 → 185 | 3.36 | 101 → 102 |
| string-search-affix-rope | 24 → 53 | 2.21 | 22 → 63 | 2.86 | 148 → 146 |
| string-search-affix-flat | 64 → 119 | 1.86 | 63 → 125 | 1.98 | 126 → 127 |
| ja-roundtrip | 25 → 41 | 1.64 | 38 → 37 | 0.97 | 92 → 91 |
| dc-array-map-boxed | 31 → 47 | 1.52 | 44 → 44 | 1.00 | 100 → 106 |
| list-filter | 18 → 26 | 1.44 | 19 → 17 | 0.89 | 25 → 24 |
| list-map | 29 → 40 | 1.38 | 46 → 47 | 1.02 | 61 → 57 |
| dc-sortby-int | 85 → 115 | 1.35 | 119 → 109 | 0.92 | 102 → 99 |
| dc-sortby-float | 81 → 102 | 1.26 | 96 → 96 | 1.00 | 98 → 95 |
| cb-array-filter-kernel | 27 → 34 | 1.26 | 29 → 30 | 1.03 | 38 → 39 |
| dc-sortby-string | 120 → 150 | 1.25 | 121 → 150 | 1.24 | 92 → 91 |
| list-filter-map | 36 → 44 | 1.22 | 46 → 43 | 0.93 | 40 → 40 |
| dc-list-mapn-float | 43 → 52 | 1.21 | 46 → 40 | 0.87 | 70 → 74 |
| bytes-dynamic | 54 → 64 | 1.19 | 57 → 56 | 0.98 | 87 → 92 |
| flatarray-map-string | 64 → 75 | 1.17 | 92 → 89 | 0.97 | 68 → 66 |
| array-build | 76 → 88 | 1.16 | 123 → 106 | 0.86 | 122 → 125 |

Each was re-run as an A/B check: the earlier `bench.jar` (`11fb7a94…`, its runtime bundled) against
the final one, steady 20:15, alternating, three times each
(`final-tree/ab-old-vs-new-jar.txt`). The ratios below are medians, final over before.

Real regressions:
- **`string-search-affix-utf8` / `-rope` / `-flat` (A/B 3.88x for utf8): the append hash policy.**
  JFR on the final jar puts 82% of the samples in `EStrs.crcBytes`, all of it under
  `EStrs.append` → `composeTwo`. Each round's `spoilLast p = String.dropRight 1 p ++ "Z"` and
  `spoilFirst` slice a 1,023-unit affix. A slice over 128 units shares its parent and is a fresh `EStr`
  with no cached hash. The new policy (native's: hash a long unhashed part) then CRCs those 1,023 units
  on every `++`, and the cache dies with the slice. That is about 2,000 units of table-driven CRC per
  round, against a round that otherwise costs a few hundred ns. Native pays the same policy with
  hardware CRC32C. On the JVM, `crcBytes` is scalar below `CRC_WIDE_BYTES_MIN` = 4,096 bytes.
  Before this change the JVM was 0.16-0.51x native on these rows; it is now 0.36-1.81x.
- **`dc-sortby-string` (A/B 1.21x, consistent): the short String compare fast path.** Its keys are
  `"n" ++ padLeft 7 '0' (fromInt k)`, eight units. `EStrs.compare` now runs a scalar loop for runs of
  up to `SHORT_RUN` = 12 units, instead of `Arrays.compare`. A direct measurement over random keys of
  that shape, against the earlier runtime jar (`final-tree/estrs-compare-old-vs-new-runtime.txt`), gives
  **9.5 ns per compare against 5.9 ns** (+60%). The per-unit loop mispredicts; `Arrays.compare` reads 8
  bytes at a time. For 20-unit keys the two are equal (6.7-6.9 ns).

JIT variance, not a code change:
- `ja-roundtrip`: A/B gave 1.44x, but bimodal. The final jar measured 25 / 39 / 40 ms; the earlier
  jar 24 / 28 / 27 ms. The default-warm-up figure is unchanged (0.97x) and the JFR profiles have the
  same shape.
- `list-filter-map`: A/B 1.22x, also bimodal (final 36 / 49 / 44, earlier 36 / 35 / 36). It does no
  String or equality work.
- No regression in the A/B (0.82-1.09x): `dc-array-map-boxed`, `list-filter`, `list-map`,
  `dc-sortby-int`, `dc-sortby-float`, `cb-array-filter-kernel`, `dc-list-mapn-float`, `bytes-dynamic`,
  `flatarray-map-string` and `array-build`.

### Workloads more than 1.5x faster (JVM steady, final against before)

| workload | JVM steady before → final ms | x |
|---|---|---:|
| string-eq-prefix | 1320 → 44 | 0.03 |
| string-search-indexes-rope | 1512 → 150 | 0.10 |
| string-search-indexes-utf8 | 2688 → 274 | 0.10 |
| string-search-contains-rope | 2350 → 258 | 0.11 |
| string-search-contains-utf8 | 2479 → 316 | 0.13 |
| string-search-indexes-flat | 1203 → 169 | 0.14 |
| string-search-contains-flat | 1285 → 185 | 0.14 |
| seqdict-prefixkey-fresh | 382 → 86 | 0.23 |
| seqdict-prefixkey | 192 → 61 | 0.32 |
| seqdict-collide | 164 → 57 | 0.35 |
| seqdict-built-keys | 398 → 157 | 0.39 |
| string-search-rope-tiny-leaves | 553 → 222 | 0.40 |
| string-eq-mixed | 182 → 80 | 0.44 |
| string-search-split-utf8 | 674 → 329 | 0.49 |
| string-search-split-rope | 425 → 210 | 0.49 |
| string-search-split-flat | 223 → 128 | 0.57 |

### All workloads, final tree

Native sizes, 229 workloads. Medians in ms. "before" is the earlier run's steady/native. "final /
before" compares the JVM steady medians directly. † marks a native median under 10 ms.
#### numeric & bitwise (14), final tree

| workload | size | native ms | JVM ms default | JVM ms steady | steady / native | before: steady / native | JVM steady final / before | native MiB | JVM MiB | JS-size JVM / native |
|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| fib | 39 | 131 | 220 | 213 | **1.63** | 1.80 | 0.96 | 21.9 | 62.9 | 1.77 |
| mandelbrot | 2200 | 200 | 222 | 222 | **1.11** | 1.12 | 0.99 | 21.7 | 63.1 | 1.11 |
| float-sum | 1800000 | 57 | 39 | 30 | **0.53** | 0.52 | 1.00 | 377 | 2085.1 | 0.79 |
| nbody | 440000 | 135 | 98 | 99 | **0.73** | 0.62 | 1.14 | 234.5 | 2680.2 | 0.87 |
| spectral-norm | 1400 | 99 | 195 | 195 | **1.97** | 2.05 | 0.98 | 46.3 | 84.2 | 2.12 |
| fannkuch-redux | 9 | 157 | 165 | 163 | **1.04** | 1.03 | 1.00 | 228.4 | 934.7 | 1.06 |
| nsieve | 5 | 198 | 203 | 202 | **1.02** | 1.05 | 0.97 | 291.6 | 934.5 | 1.05 |
| nqueens | 12 | 385 | 178 | 174 | **0.45** | 0.44 | 1.00 | 229.9 | 924 | 0.45 |
| sha256 | 22000 | 131 | 216 | 207 | **1.58** | 1.57 | 1.00 | 233.8 | 931.8 | 1.80 |
| matmul | 250 | 144 | 712 | 709 | **4.92** | 5.11 | 0.95 | 265 | 93 | 5.00 |
| nsieve-bits | 5 | 111 | 203 | 199 | **1.79** | 1.84 | 0.98 | 232.9 | 930.9 | 1.79 |
| crc32 | 2400000 | 63 | 97 | 87 | **1.38** | 1.36 | 1.00 | 833.2 | 1810.1 | 1.73 |
| prng | 30000000 | 158 | 281 | 282 | **1.78** | 1.87 | 0.96 | 228 | 924.4 | 2.00 |
| popcount | 2800000 | 72 | 199 | 182 | **2.53** | 2.51 | 1.01 | 527.6 | 2306.3 | 2.56 |

#### classic programs (14), final tree

| workload | size | native ms | JVM ms default | JVM ms steady | steady / native | before: steady / native | JVM steady final / before | native MiB | JVM MiB | JS-size JVM / native |
|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| binary-trees | 1100 | 113 | 124 | 125 | **1.11** | 1.05 | 1.02 | 228.4 | 927.9 | 1.05 |
| merkletrees | 16 | 172 | 128 | 122 | **0.71** | 0.68 | 1.01 | 434.4 | 3543.2 | 0.73 |
| lru | 120000 | 143 | 164 | 168 | **1.17** | 1.15 | 1.01 | 229 | 927.5 | 1.15 |
| fasta | 350000 | 272 | 104 | 91 | **0.33** | 0.33 | 1.00 | 272 | 978.1 | 0.36 |
| k-nucleotide | 9000 | 126 | 109 | 108 | **0.86** | 0.94 | 0.92 | 266.1 | 370.1 | 0.92 |
| life | 700 | 157 | 172 | 172 | **1.10** | 1.10 | 0.98 | 229.2 | 930 | 1.07 |
| brainfuck | 4 | 130 | 295 | 287 | **2.21** | 2.21 | 0.96 | 229 | 925.8 | 2.22 |
| revcomp | 130000 | 126 | 57 | 58 | **0.46** | 0.45 | 1.04 | 260.1 | 366.1 | 0.51 |
| dijkstra | 240 | 84 | 95 | 91 | **1.08** | 1.09 | 0.98 | 283.9 | 953.3 | 1.09 |
| word-freq | 220000 | 120 | 100 | 90 | **0.75** | 0.79 | 0.95 | 348.1 | 2758.3 | 0.88 |
| sudoku | 340 | 117 | 157 | 152 | **1.30** | 1.31 | 1.00 | 232.1 | 936.1 | 1.31 |
| flood-fill | 400 | 135 | 208 | 200 | **1.48** | 1.45 | 1.00 | 327.9 | 969.5 | 1.63 |
| floyd-warshall | 200 | 183 | 1706 | 1731 | **9.46** | 9.20 | 1.02 | 249.6 | 88.5 | 7.49 |
| levenshtein | 70 | 175 | 38 | 38 | **0.22** | 0.23 | 0.97 | 234.9 | 1942.6 | 0.22 |

#### lists (15), final tree

| workload | size | native ms | JVM ms default | JVM ms steady | steady / native | before: steady / native | JVM steady final / before | native MiB | JVM MiB | JS-size JVM / native |
|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| list-map | 2600000 | 57 | 47 | 40 | **0.70** | 0.48 | 1.38 | 458.1 | 3018 | 1.50 |
| list-filter | 2600000 | 24 | 17 | 26 | **1.08** | 0.72 | 1.44 | 401.2 | 1627 | 1.05 |
| list-fold | 4400000 | 136 | 31 | 22 | **0.16** | 0.15 | 1.00 | 1393.4 | 1579.3 | 0.70 |
| sort | 940000 | 124 | 160 | 164 | **1.32** | 1.19 | 1.12 | 309.4 | 1816.3 | 1.38 |
| list-indexed-map | 250 | 21 | 37 | 39 | **1.86** | 1.32 | 1.05 | 229.1 | 2685.5 | 1.68 |
| list-filter-map | 500 | 40 | 43 | 44 | **1.10** | 0.90 | 1.22 | 228.7 | 2683.6 | 0.97 |
| list-foldr | 800 | 63 | 109 | 105 | **1.67** | 1.67 | 1.00 | 30.8 | 926.9 | 1.68 |
| list-append | 500 | 17 | 93 | 93 | **5.47** | 5.39 | 0.96 | 228.6 | 934.4 | 5.29 |
| list-reverse | 900 | 25 | 91 | 73 | **2.92** | 2.96 | 0.99 | 228.7 | 1343.9 | 3.80 |
| list-take-drop | 1500 | 12 | 103 | 129 | **10.75** | 11.08 | 0.97 | 228.7 | 928.6 | 8.50 |
| list-length † | 1400 | 0 | 91 | 91 | **182.00** | 182.00 | 1.00 | 22.5 | 70.9 | 182.00 † |
| list-map-cons | 500 | 40 | 88 | 73 | **1.82** | 1.82 | 1.00 | 228.8 | 2685.5 | 1.51 |
| list-short | 160 | 50 | 49 | 48 | **0.96** | 0.94 | 1.00 | 230.2 | 926.3 | 0.98 |
| list-walk-map | 160000 | 72 | 138 | 138 | **1.92** | 1.80 | 1.02 | 22.1 | 66.2 | 1.86 |
| list-walk-take | 160000 | 88 | 138 | 138 | **1.57** | 1.58 | 0.98 | 22.1 | 66.2 | 1.57 |

#### dicts & sets (elm/core) (13), final tree

| workload | size | native ms | JVM ms default | JVM ms steady | steady / native | before: steady / native | JVM steady final / before | native MiB | JVM MiB | JS-size JVM / native |
|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| dict | 350000 | 163 | 154 | 158 | **0.97** | 1.00 | 0.99 | 375.8 | 1707.9 | 0.95 |
| dict-algebra | 56000 | 123 | 124 | 133 | **1.08** | 1.06 | 1.01 | 373.9 | 2683.2 | 1.12 |
| dict-int | 200000 | 91 | 89 | 75 | **0.82** | 0.80 | 1.00 | 326.3 | 1238 | 0.81 |
| dict-string | 130000 | 122 | 109 | 111 | **0.91** | 1.03 | 0.90 | 283.5 | 1255.4 | 0.96 |
| dict-tuple | 150000 | 88 | 90 | 89 | **1.01** | 0.98 | 1.02 | 290.4 | 1245.7 | 1.07 |
| set-algebra | 70000 | 130 | 147 | 143 | **1.10** | 1.05 | 1.03 | 383.7 | 956.6 | 1.03 |
| set-distinct | 230000 | 112 | 118 | 100 | **0.89** | 0.89 | 0.99 | 308.1 | 2720.2 | 1.04 |
| dict-char-pairs | 1000000 | 160 | 189 | 163 | **1.02** | 1.01 | 1.01 | 330.3 | 3056.8 | 1.12 |
| set-float-pairs | 600000 | 191 | 204 | 174 | **0.91** | 0.82 | 1.06 | 827.1 | 3845 | 1.04 |
| dict-union-small | 200000 | 418 | 533 | 542 | **1.30** | 1.34 | 0.94 | 350.8 | 1252.3 | 1.33 |
| dict-longkey | 40000 | 371 | 211 | 210 | **0.57** | 0.56 | 1.02 | 346.3 | 1237.6 | 0.57 |
| intern-cached-hash | 40000 | 190 | 183 | 176 | **0.93** | 0.92 | 1.00 | 273.2 | 971.4 | 0.96 |
| intern-rehash | 20000 | 103 | 109 | 109 | **1.06** | 1.01 | 1.00 | 255.2 | 964.3 | 1.09 |

#### strings (20), final tree

| workload | size | native ms | JVM ms default | JVM ms steady | steady / native | before: steady / native | JVM steady final / before | native MiB | JVM MiB | JS-size JVM / native |
|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| unicode-string | 85000 | 56 | 85 | 82 | **1.46** | 1.48 | 0.99 | 302.4 | 2544.1 | 1.40 |
| csv-split | 800 | 265 | 135 | 138 | **0.52** | 0.49 | 1.06 | 240.6 | 938.7 | 0.51 |
| string-append | 300000 | 80 | 43 | 45 | **0.56** | 0.51 | 1.02 | 581.6 | 1721.5 | 0.55 |
| string-join | 300000 | 63 | 51 | 43 | **0.68** | 0.68 | 0.96 | 277.5 | 1380.6 | 0.86 |
| string-concat | 250000 | 58 | 51 | 37 | **0.64** | 0.60 | 1.03 | 258.8 | 1379.9 | 0.81 |
| string-callbacks | 150 | 39 | 24 | 20 | **0.51** | 0.53 | 1.00 | 232 | 935.2 | 0.58 |
| string-eq-prefix | 5500 | 54 | 45 | 44 | **0.81** | 25.38 | 0.03 | 220.3 | 93.5 | 0.80 † |
| string-eq-same | 300 | 92 | 113 | 118 | **1.28** | 1.24 | 1.07 | 272.3 | 414.8 | 1.32 |
| string-compare-prefix | 45000 | 120 | 195 | 176 | **1.47** | 1.35 | 1.05 | 2249.8 | 2783.4 | 1.42 |
| string-html-scan | 62 | 86 | 114 | 109 | **1.27** | 1.24 | 1.06 | 246.4 | 944.6 | 1.35 |
| string-slice-walk | 600 | 61 | 55 | 31 | **0.51** | 0.53 | 0.97 | 238.2 | 2685.6 | 0.51 |
| string-fold-unicode | 2500 | 41 | 35 | 35 | **0.85** | 0.90 | 0.97 | 22.9 | 70.9 | 0.90 |
| string-map-filter | 1000 | 52 | 48 | 42 | **0.81** | 0.83 | 0.98 | 228.8 | 928.8 | 0.94 |
| string-slice-small | 2500 | 32 | 20 | 19 | **0.59** | 0.76 | 0.76 | 229.3 | 929.5 | 0.61 |
| string-slice-large | 2600 | 30 | 10 | 10 | **0.33** | 0.34 | 1.00 | 229.3 | 151.2 | 0.38 |
| string-reverse | 3500 | 69 | 43 | 39 | **0.57** | 0.57 | 1.00 | 228.8 | 345.2 | 0.63 |
| string-fold-cons | 70 | 109 | 80 | 67 | **0.61** | 0.64 | 1.03 | 242.6 | 2695 | 0.63 |
| string-rope-thrash-parse † | 40000 | 2 | 1 | 1 | **0.50** | 0.50 | 1.00 | 226.3 | 114.2 | 1.00 † |
| string-rope-thrash-any † | 50000 | 3 | 0 | 0 | **0.17** | 0.25 | 1.00 | 26 | 63.6 | 0.17 † |
| string-eq-mixed | 110 | 53 | 84 | 80 | **1.51** | 3.64 | 0.44 | 238.7 | 229.5 | 1.29 |

#### string-search forms (13), final tree

| workload | size | native ms | JVM ms default | JVM ms steady | steady / native | before: steady / native | JVM steady final / before | native MiB | JVM MiB | JS-size JVM / native |
|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| string-search-contains-flat | 620 | 75 | 187 | 185 | **2.47** | 17.85 | 0.14 | 74 | 95.3 | 2.36 |
| string-search-contains-utf8 | 1100 | 75 | 295 | 316 | **4.21** | 33.50 | 0.13 | 60.6 | 96.7 | 2.90 |
| string-search-contains-rope | 970 | 120 | 261 | 258 | **2.15** | 19.26 | 0.11 | 44.4 | 87 | 2.09 |
| string-search-indexes-flat | 600 | 100 | 177 | 169 | **1.69** | 11.79 | 0.14 | 249.9 | 152.6 | 1.91 |
| string-search-indexes-utf8 | 1100 | 108 | 272 | 274 | **2.54** | 24.89 | 0.10 | 233.4 | 90.6 | 2.64 |
| string-search-indexes-rope | 600 | 59 | 150 | 150 | **2.54** | 25.63 | 0.10 | 236.5 | 93.6 | 2.62 |
| string-search-split-flat | 1400 | 69 | 133 | 128 | **1.86** | 3.28 | 0.57 | 242.6 | 192.8 | 1.80 |
| string-search-split-utf8 | 4600 | 137 | 333 | 329 | **2.40** | 5.27 | 0.49 | 245.6 | 358.8 | 2.50 |
| string-search-split-rope | 2900 | 83 | 217 | 210 | **2.53** | 5.25 | 0.49 | 275.9 | 358.8 | 2.57 |
| string-search-affix-flat | 55000 | 127 | 125 | 119 | **0.94** | 0.51 | 1.86 | 272.5 | 1241.9 | 1.67 † |
| string-search-affix-utf8 | 130000 | 102 | 185 | 185 | **1.81** | 0.46 | 4.02 | 266.4 | 3843.5 | 0.67 † |
| string-search-affix-rope | 38000 | 146 | 63 | 53 | **0.36** | 0.16 | 2.21 | 259.3 | 945.6 | 2.00 † |
| string-search-rope-tiny-leaves | 150 | 50 | 221 | 222 | **4.44** | 11.06 | 0.40 | 292.6 | 365.9 | 4.34 |

#### bytes (11), final tree

| workload | size | native ms | JVM ms default | JVM ms steady | steady / native | before: steady / native | JVM steady final / before | native MiB | JVM MiB | JS-size JVM / native |
|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| bytes-static | 1100000 | 63 | 79 | 77 | **1.22** | 1.20 | 1.00 | 978.2 | 4334.7 | 1.65 |
| bytes-dynamic | 840000 | 92 | 56 | 64 | **0.70** | 0.62 | 1.19 | 876.6 | 4106 | 0.72 |
| base64 | 770000 | 123 | 162 | 109 | **0.89** | 0.94 | 0.95 | 667.3 | 5118.2 | 1.24 |
| utf8-bytes | 1300000 | 83 | 83 | 67 | **0.81** | 0.79 | 1.02 | 349.8 | 3209 | 0.90 |
| binary-format | 13000 | 93 | 74 | 74 | **0.80** | 0.83 | 0.94 | 347.2 | 2761.2 | 0.84 |
| adler32 | 1800000 | 122 | 82 | 49 | **0.40** | 0.43 | 0.94 | 724.9 | 4069.1 | 0.80 |
| bytes-f32-rows | 3200 | 135 | 95 | 58 | **0.43** | 0.44 | 0.95 | 1400.2 | 5131.4 | 0.93 |
| bytes-u8-rows | 3500 | 141 | 94 | 62 | **0.44** | 0.44 | 0.98 | 1292.7 | 5046.1 | 0.77 |
| decoded-snapshot | 11000 | 106 | 89 | 61 | **0.58** | 0.57 | 1.02 | 731.1 | 2793.2 | 0.61 |
| bytes-frame | 15000 | 107 | 1686 | 1684 | **15.74** | 15.64 | 1.02 | 231 | 946.5 | 16.29 † |
| bytes-frame-prefixed | 15000 | 137 | 1722 | 1725 | **12.59** | 12.74 | 1.00 | 230.9 | 927.4 | 12.12 † |

#### json (22), final tree

| workload | size | native ms | JVM ms default | JVM ms steady | steady / native | before: steady / native | JVM steady final / before | native MiB | JVM MiB | JS-size JVM / native |
|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| json | 25000 | 63 | 63 | 66 | **1.05** | 1.06 | 0.94 | 281.2 | 2589.4 | 0.96 |
| json-shapes | 6000 | 144 | 141 | 126 | **0.88** | 0.88 | 0.97 | 341.5 | 2747.1 | 0.90 |
| json-decoders | 10000 | 81 | 60 | 49 | **0.60** | 0.60 | 1.00 | 240.6 | 1010.5 | 0.68 |
| json-parser | 10000 | 156 | 107 | 75 | **0.48** | 0.51 | 0.95 | 305.8 | 2746.4 | 0.58 |
| json-dict | 43000 | 139 | 124 | 110 | **0.79** | 0.78 | 0.95 | 388.3 | 2786.4 | 0.90 |
| json-encode | 7000 | 221 | 109 | 100 | **0.45** | 0.45 | 0.94 | 404.1 | 2798 | 0.44 |
| dc-json-list-map5 | 4 | 47 | 36 | 41 | **0.87** | 0.75 | 1.14 | 246 | 914.6 | 0.71 |
| dc-json-array-dict | 8 | 164 | 98 | 89 | **0.54** | 0.58 | 0.96 | 250.7 | 967.5 | 0.59 |
| jp-coord-build | 90000 | 71 | 48 | 42 | **0.59** | 0.61 | 0.93 | 432.6 | 2782.6 | 0.59 |
| jp-coord-encode | 90000 | 142 | 142 | 117 | **0.82** | 0.81 | 1.00 | 488.6 | 2911.8 | 1.03 |
| jp-coord-parse | 90000 | 199 | 219 | 181 | **0.91** | 0.88 | 0.99 | 372 | 2873.6 | 0.98 |
| jp-coord-decode | 90000 | 216 | 233 | 200 | **0.93** | 0.92 | 1.00 | 368 | 2951.6 | 1.07 |
| jp-coord-decode-value | 90000 | 130 | 74 | 60 | **0.46** | 0.43 | 1.00 | 525.8 | 2797.9 | 0.55 |
| jr-rows-parse | 18 | 91 | 107 | 105 | **1.15** | 1.24 | 0.94 | 242.2 | 977.8 | 1.20 |
| jr-rows-decode | 18 | 211 | 150 | 150 | **0.71** | 0.73 | 0.95 | 248.5 | 475 | 0.72 |
| jr-rows-decode-value | 18 | 126 | 49 | 51 | **0.40** | 0.39 | 1.09 | 247.4 | 945.7 | 0.38 |
| jr-rows-field | 18 | 16 | 6 | 7 | **0.44** | 0.47 | 0.88 | 241.5 | 356.7 | 0.38 |
| ja-roundtrip | 1000000 | 91 | 37 | 41 | **0.45** | 0.27 | 1.64 | 314.9 | 3301.4 | 0.47 |
| ja-encode-text | 18 | 173 | 200 | 192 | **1.11** | 1.07 | 1.03 | 238.2 | 968.9 | 1.12 |
| ja-encode-handwritten | 18 | 218 | 183 | 172 | **0.79** | 0.79 | 0.97 | 250.2 | 2725 | 0.86 |
| ja-decode-text | 18 | 396 | 323 | 323 | **0.82** | 0.81 | 1.01 | 269.3 | 2783.4 | 0.80 |
| ja-decode-handwritten | 18 | 172 | 556 | 550 | **3.20** | 2.99 | 1.04 | 243.2 | 2699.4 | 3.28 |

#### parsers (5), final tree

| workload | size | native ms | JVM ms default | JVM ms steady | steady / native | before: steady / native | JVM steady final / before | native MiB | JVM MiB | JS-size JVM / native |
|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| expr-parser | 160 | 129 | 85 | 68 | **0.53** | 0.52 | 0.99 | 229.6 | 1381.7 | 0.52 |
| sexpr | 230 | 143 | 83 | 79 | **0.55** | 0.51 | 1.07 | 229.5 | 1355.6 | 0.56 |
| csv-parser | 340 | 140 | 76 | 70 | **0.50** | 0.48 | 1.03 | 237.2 | 973.4 | 0.50 |
| lexer | 125 | 108 | 62 | 60 | **0.56** | 0.60 | 0.91 | 229.5 | 2701.1 | 0.59 |
| parser-chomp | 600 | 70 | 46 | 32 | **0.46** | 0.46 | 0.97 | 229.1 | 2691.7 | 0.66 |

#### arrays (16), final tree

| workload | size | native ms | JVM ms default | JVM ms steady | steady / native | before: steady / native | JVM steady final / before | native MiB | JVM MiB | JS-size JVM / native |
|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| shuffle-sort | 210000 | 83 | 104 | 102 | **1.23** | 1.29 | 0.94 | 313.5 | 952.3 | 1.29 |
| array-build | 510000 | 125 | 106 | 88 | **0.70** | 0.62 | 1.16 | 379.7 | 4989.1 | 1.00 |
| array-foldr-int | 800000 | 65 | 49 | 64 | **0.98** | 0.98 | 1.00 | 526.2 | 3551.8 | 1.38 |
| array-foldl-float | 2200000 | 19 | 18 | 14 | **0.74** | 1.06 | 0.78 | 300.7 | 449.4 | 1.14 |
| array-foldl-boxed-acc | 2000000 | 71 | 94 | 52 | **0.73** | 0.65 | 1.00 | 685.5 | 3584.6 | 1.00 |
| array-map-string | 900000 | 71 | 81 | 68 | **0.96** | 0.92 | 0.99 | 447.6 | 2782.6 | 1.18 |
| array-map-char | 900000 | 26 | 21 | 20 | **0.77** | 0.74 | 1.00 | 338.7 | 1219.9 | 0.64 |
| array-map-captured | 600000 | 28 | 21 | 18 | **0.64** | 0.55 | 1.00 | 434.6 | 1253.6 | 0.95 |
| array-map-unknown | 700000 | 67 | 68 | 53 | **0.79** | 0.76 | 1.04 | 267 | 1262 | 0.95 |
| array-get-32 | 20000000 | 98 | 519 | 517 | **5.28** | 4.98 | 1.06 | 226.5 | 65.9 | 5.04 |
| array-get-1k | 20000000 | 92 | 514 | 500 | **5.43** | 5.44 | 1.03 | 226.6 | 74.2 | 5.66 |
| array-get-1m | 4000000 | 77 | 318 | 323 | **4.19** | 4.20 | 1.01 | 444.8 | 108.9 | 4.47 |
| array-get-1m-float | 4000000 | 81 | 326 | 322 | **3.98** | 4.20 | 1.02 | 444.8 | 107.6 | 4.21 |
| array-get-1m-boxed | 4000000 | 217 | 604 | 601 | **2.77** | 2.78 | 1.00 | 306.5 | 205.8 | 2.68 |
| array-get-seq-1m | 20000000 | 154 | 1386 | 1401 | **9.10** | 9.28 | 1.01 | 429 | 107.9 | 9.09 |
| array-bsearch-1m | 2000000 | 868 | 3433 | 3411 | **3.93** | 3.79 | 1.03 | 358.1 | 106.8 | 3.76 |

#### flatarray (eco/system) (14), final tree

| workload | size | native ms | JVM ms default | JVM ms steady | steady / native | before: steady / native | JVM steady final / before | native MiB | JVM MiB | JS-size JVM / native |
|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| flatarray-get-32 | 20000000 | 50 | 30 | 30 | **0.60** | 0.63 | 0.97 | 226 | 68.7 | 0.62 |
| flatarray-get-1k | 20000000 | 45 | 24 | 24 | **0.53** | 0.51 | 1.04 | 226 | 76.8 | 0.51 |
| flatarray-get-1m | 4000000 | 17 | 10 | 9 | **0.53** | 0.53 | 1.00 | 310.4 | 126.5 | 0.56 † |
| flatarray-get-1m-float | 4000000 | 16 | 9 | 8 | **0.50** | 0.47 | 1.00 | 310 | 126.2 | 0.67 † |
| flatarray-get-1m-boxed | 4000000 | 55 | 53 | 53 | **0.96** | 0.96 | 1.00 | 356.7 | 883.3 | 0.91 |
| flatarray-get-seq-1m | 20000000 | 47 | 19 | 20 | **0.43** | 0.40 | 1.05 | 308 | 126.3 | 0.43 |
| flatarray-bsearch-1m | 2000000 | 234 | 289 | 297 | **1.27** | 1.23 | 1.02 | 286 | 84.4 | 1.22 |
| flatarray-foldr-int | 800000 | 47 | 57 | 60 | **1.28** | 0.92 | 1.05 | 330.3 | 3427.1 | 0.90 |
| flatarray-foldl-float | 2200000 | 12 | 14 | 13 | **1.08** | 1.00 | 1.00 | 270 | 219.4 | 1.15 |
| flatarray-foldl-boxed-acc | 2000000 | 57 | 43 | 43 | **0.75** | 0.71 | 1.02 | 360.6 | 3002.3 | 1.17 |
| flatarray-map-string | 900000 | 66 | 89 | 75 | **1.14** | 0.94 | 1.17 | 502.2 | 3570.5 | 1.44 |
| flatarray-map-char | 900000 | 21 | 31 | 16 | **0.76** | 0.86 | 0.89 | 351.9 | 1060.6 | 1.26 |
| flatarray-map-captured | 600000 | 12 | 16 | 14 | **1.17** | 1.08 | 1.00 | 240.3 | 1222.1 | 1.44 |
| flatarray-map-unknown | 700000 | 55 | 58 | 54 | **0.98** | 0.91 | 1.04 | 334 | 1154.7 | 0.93 |

#### ctor-* (6), final tree

| workload | size | native ms | JVM ms default | JVM ms steady | steady / native | before: steady / native | JVM steady final / before | native MiB | JVM MiB | JS-size JVM / native |
|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| ctor-wrapper | 88000000 | 147 | 341 | 331 | **2.25** | 2.33 | 0.99 | 21.8 | 1126.6 | 2.29 |
| ctor-maybe | 35000000 | 158 | 109 | 105 | **0.66** | 0.64 | 0.97 | 22 | 923.5 | 0.67 |
| ctor-step | 41000000 | 165 | 199 | 199 | **1.21** | 1.23 | 0.99 | 228.1 | 2679.3 | 1.67 |
| ctor-tokens | 2000000 | 83 | 40 | 31 | **0.37** | 0.37 | 1.00 | 687.9 | 2550.9 | 0.49 |
| ctor-sret | 7300000 | 192 | 194 | 170 | **0.89** | 0.91 | 0.96 | 228.3 | 923.6 | 0.99 |
| ctor-known | 27000000 | 163 | 81 | 79 | **0.48** | 0.48 | 0.99 | 228.2 | 82.3 | 0.51 |

#### callbacks & kernel calls (27), final tree

| workload | size | native ms | JVM ms default | JVM ms steady | steady / native | before: steady / native | JVM steady final / before | native MiB | JVM MiB | JS-size JVM / native |
|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| kernel-callbacks | 820000 | 101 | 90 | 79 | **0.78** | 0.79 | 0.99 | 540 | 3754.2 | 1.00 |
| hot-lambda | 4100000 | 121 | 152 | 150 | **1.24** | 1.23 | 1.00 | 228.3 | 2678.2 | 1.32 |
| dc-string-map-filter | 7500 | 40 | 22 | 23 | **0.57** | 0.64 | 1.00 | 258.8 | 360.8 | 0.65 |
| dc-array-map-int | 1600000 | 51 | 45 | 35 | **0.69** | 0.70 | 1.00 | 1168.6 | 2815.5 | 0.93 |
| dc-array-map-float | 2300000 | 94 | 59 | 40 | **0.43** | 0.43 | 0.98 | 2001.7 | 2967.3 | 0.79 |
| dc-array-map-boxed | 1400000 | 106 | 44 | 47 | **0.44** | 0.31 | 1.52 | 2521.2 | 3596.6 | 0.56 |
| dc-sortwith | 200000 | 71 | 67 | 65 | **0.92** | 0.91 | 1.02 | 315.3 | 1263.4 | 0.92 |
| dc-sortby-int | 580000 | 99 | 109 | 115 | **1.16** | 0.83 | 1.35 | 517.9 | 4768.5 | 0.98 |
| dc-sortby-float | 560000 | 95 | 96 | 102 | **1.07** | 0.83 | 1.26 | 394.3 | 4214 | 1.15 |
| dc-sortby-string | 230000 | 95 | 133 | 121 | **1.27** | 1.30 | 1.01 | 333.5 | 1278.4 | 1.76 (not re-run) |
| dc-list-mapn | 1000000 | 61 | 57 | 42 | **0.69** | 0.78 | 0.82 | 357.5 | 1859.5 | 1.65 |
| dc-list-mapn-float | 1000000 | 74 | 40 | 52 | **0.70** | 0.61 | 1.21 | 408.1 | 2670.5 | 0.78 |
| dc-regex-replace | 9000 | 239 | 185 | 180 | **0.75** | 0.73 | 1.05 | 319.4 | 956.7 | 0.75 |
| cb-list-accessor | 900 | 82 | 145 | 130 | **1.59** | 1.64 | 0.98 | 247.4 | 2688.3 | 1.73 |
| cb-list-any-kernel | 1400 | 21 | 45 | 45 | **2.14** | 2.25 | 1.00 | 40.9 | 88.6 | 2.14 |
| cb-list-filter-pap | 450 | 80 | 60 | 54 | **0.68** | 0.68 | 1.00 | 233.8 | 940.4 | 0.75 |
| cb-list-map2-kernel | 700 | 82 | 103 | 103 | **1.26** | 1.49 | 1.02 | 237.9 | 2696 | 1.70 |
| cb-array-filter-kernel | 1800 | 39 | 30 | 34 | **0.87** | 0.71 | 1.26 | 228.8 | 926.4 | 0.79 |
| cb-string-map-kernel | 800 | 90 | 16 | 14 | **0.16** | 0.15 | 1.00 | 231.3 | 340.5 | 0.16 |
| cb-string-filter-char | 1000 | 41 | 19 | 18 | **0.44** | 0.44 | 1.00 | 230.6 | 341.8 | 0.46 |
| cb-bytes-map-lambda | 10000000 | 86 | 14 | 14 | **0.16** | 0.17 | 0.93 | 226.2 | 141.4 | 0.16 |
| ki-compare-list | 200000 | 71 | 83 | 83 | **1.17** | 1.14 | 1.01 | 236.3 | 1226.9 | 1.16 |
| ki-starts-with | 60 | 59 | 40 | 33 | **0.56** | 0.57 | 1.03 | 228.7 | 934.9 | 0.70 |
| ki-char-case | 1500 | 35 | 65 | 65 | **1.86** | 1.81 | 1.00 | 40.5 | 86.8 | 1.81 |
| ki-string-case | 120 | 66 | 54 | 47 | **0.71** | 0.73 | 1.02 | 235.3 | 944.8 | 0.75 |
| ki-string-to-int | 250 | 36 | 63 | 60 | **1.67** | 1.59 | 1.02 | 235.4 | 943.1 | 1.89 |
| ki-string-cons | 120 | 21 | 22 | 21 | **1.00** | 1.00 | 1.05 | 234 | 744.3 | 1.00 |

#### seqdict / seqset / kv (eco/system) (32), final tree

| workload | size | native ms | JVM ms default | JVM ms steady | steady / native | before: steady / native | JVM steady final / before | native MiB | JVM MiB | JS-size JVM / native |
|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| seqdict-int | 200000 | 86 | 73 | 95 | **1.10** | 1.12 | 1.00 | 479.5 | 3225.9 | 0.89 |
| seqdict-string | 250000 | 131 | 133 | 119 | **0.91** | 0.90 | 0.99 | 528.7 | 2796.6 | 1.10 |
| seqdict-tuple | 300000 | 140 | 134 | 120 | **0.86** | 0.86 | 0.98 | 569.4 | 3637.9 | 1.10 |
| seqdict-custom | 250000 | 130 | 118 | 120 | **0.92** | 0.92 | 0.99 | 529.8 | 3631.7 | 1.11 |
| seqdict-churn | 300000 | 142 | 131 | 116 | **0.82** | 0.85 | 0.98 | 278.6 | 3524.7 | 0.86 |
| seqdict-update | 300000 | 131 | 125 | 113 | **0.86** | 0.86 | 1.01 | 345 | 2717.6 | 0.88 |
| seqdict-iterate | 100000 | 273 | 441 | 467 | **1.71** | 1.66 | 1.01 | 470.8 | 3586.1 | 1.66 |
| seqdict-small | 300000 | 165 | 138 | 97 | **0.59** | 0.57 | 1.03 | 271.8 | 5193.3 | 0.87 |
| seqdict-equality | 100000 | 266 | 477 | 507 | **1.91** | 1.96 | 1.01 | 638.4 | 1318.8 | 1.85 |
| seqdict-algebra | 56000 | 128 | 156 | 120 | **0.94** | 0.91 | 1.02 | 481.4 | 2735.8 | 0.92 |
| seqset-distinct | 230000 | 122 | 119 | 107 | **0.88** | 0.88 | 1.03 | 368.1 | 2745.4 | 1.21 |
| seqset-algebra | 70000 | 111 | 121 | 121 | **1.09** | 1.10 | 1.01 | 424 | 2739.9 | 1.11 |
| seqdict-union-small | 200000 | 299 | 237 | 232 | **0.78** | 0.79 | 0.99 | 439.3 | 3598.1 | 0.79 |
| seqset-union-small | 200000 | 276 | 230 | 225 | **0.82** | 0.81 | 1.00 | 386.4 | 3586.8 | 0.81 |
| seqdict-longkey | 40000 | 340 | 196 | 194 | **0.57** | 0.56 | 1.02 | 369.5 | 2755.3 | 0.58 |
| seqdict-longkey-reuse | 40000 | 347 | 210 | 209 | **0.60** | 0.59 | 1.03 | 433.1 | 2766.2 | 0.60 |
| seqdict-intern | 40000 | 242 | 308 | 307 | **1.27** | 1.24 | 1.01 | 322.4 | 970.1 | 1.22 |
| seqdict-prefixkey | 65000 | 111 | 70 | 61 | **0.55** | 1.76 | 0.32 | 2949.9 | 997.2 | 0.55 |
| seqdict-prefixkey-fresh | 31000 | 104 | 95 | 86 | **0.83** | 3.78 | 0.23 | 1191.5 | 2839.2 | 1.25 |
| seqdict-collide | 19000 | 98 | 66 | 57 | **0.58** | 1.67 | 0.35 | 3785.5 | 4044.3 | 1.17 † |
| seqdict-multi-lookup | 40000 | 161 | 129 | 130 | **0.81** | 0.95 | 0.89 | 1868.6 | 2616.4 | 0.81 |
| seqdict-built-keys | 43000 | 131 | 180 | 157 | **1.20** | 3.02 | 0.39 | 1229.7 | 2889.6 | 1.31 |
| kv-int | 360000 | 137 | 112 | 110 | **0.80** | 0.80 | 1.00 | 489.2 | 3583.4 | 1.06 |
| kv-string | 270000 | 130 | 112 | 106 | **0.82** | 1.05 | 0.78 | 476.4 | 3595.3 | 0.94 |
| kv-tuple | 340000 | 145 | 112 | 111 | **0.77** | 0.77 | 1.00 | 561.8 | 3599.4 | 0.93 |
| kv-custom | 260000 | 123 | 107 | 102 | **0.83** | 0.86 | 0.99 | 481 | 3595.3 | 1.13 |
| kv-churn | 620000 | 134 | 120 | 107 | **0.80** | 0.79 | 0.99 | 324.6 | 3544.8 | 0.89 |
| kv-update | 460000 | 149 | 152 | 140 | **0.94** | 0.93 | 0.99 | 395.2 | 3552.2 | 1.26 |
| kv-intern | 40000 | 250 | 297 | 312 | **1.25** | 1.21 | 1.05 | 315.6 | 967.3 | 1.17 |
| kv-map-fold | 170000 | 83 | 107 | 107 | **1.29** | 1.31 | 0.98 | 505.2 | 1268.7 | 1.29 |
| seqdict-structkeys | 20000 | 100 | 108 | 108 | **1.08** | 1.08 | 0.99 | 274.8 | 1280.8 | 1.13 |
| seqset-prefixkey-rounds | 39000 | 145 | 153 | 143 | **0.99** | 1.15 | 0.86 | 345.3 | 1033.4 | 1.16 |

#### hashing / hash-consing (eco/system) (7), final tree

| workload | size | native ms | JVM ms default | JVM ms steady | steady / native | before: steady / native | JVM steady final / before | native MiB | JVM MiB | JS-size JVM / native |
|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| hashcons-plain | 100000 | 112 | 127 | 113 | **1.01** | 0.94 | 1.00 | 289 | 1251.2 | 1.15 |
| hashcons-hashed | 100000 | 118 | 98 | 109 | **0.92** | 0.95 | 0.98 | 294.7 | 3543.5 | 0.78 |
| hasheddict-structkeys | 75000 | 139 | 182 | 163 | **1.17** | 1.26 | 0.91 | 1132.6 | 3682.2 | 1.00 |
| traverse-plain | 2700 | 155 | 160 | 156 | **1.01** | 1.05 | 1.01 | 34 | 85.2 | 1.09 |
| traverse-hashed | 2100 | 144 | 259 | 266 | **1.85** | 1.69 | 1.02 | 38 | 88.6 | 1.86 |
| hashed-build | 2500 | 136 | 207 | 207 | **1.52** | 1.51 | 0.99 | 228.1 | 1550.1 | 2.27 |
| hashed-spine | 2600000 | 66 | 48 | 56 | **0.85** | 0.82 | 1.02 | 528.2 | 3872.1 | 0.81 |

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

## (b) Results, side by side (earlier run, before string-search/hash/typed-eq fixes)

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

## (c) Best and worst ratios (earlier run, before string-search/hash/typed-eq fixes)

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

## (d) Assessment (earlier run; items 1 and 2 of the fixes list have since landed, see the final-tree section)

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
