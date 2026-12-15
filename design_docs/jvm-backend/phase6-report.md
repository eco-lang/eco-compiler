# JVM phase 6 report: bytes fusion, string search, forward lists, chunked lists

The final measurements of phase 6 (`plans/jvm-phase6-00-master.md`, sub-plan 05), taken on 2026-12-15 by one
agent alone on the machine (12 CPUs). Every heavy job held `flock /tmp/jvm2/heavy.lock`; every timed run started
at 1-minute load below 1.5 and is quoted only if its foreign load (CPU outside its own process tree, sampled every
10 s) stayed below 0.5 cores. Raw data: `/tmp/jvm6/P6-05/` and, for the benchmarks,
`benchmarks-native-vs-jvm/phase6-final/`.

**Tools.** `eco-jvmc` `6f6af57099192fedd8bf88bcd8189f0b`, runtime jar `483e3e29a7e9d26bbceb3b292d22aa6a`
(2,736,475 bytes), both the installed builds of plan 04 S5 and unchanged through the run (md5 checked before and
after every gate script). Stage 1 `guida.js` `18bf29bc…` (current with `compiler/src`). Compiler jar of the
bootstrap `58c3c3e1fe0042172783f06cb9721c98` (34,790,128 bytes). JDK 27.0.1.1.

## 1. What was built (from the sub-plans' As built)

- **Bytes encoder fusion (plan 01, K1, K10).** `EcoToJvmSpan.cpp`, the first `eco.span.*` lowering, as a family
  layer: a cursor is an `int`, each cursor class has one root and a hidden `byte[]` local (JVM_SPAN_001); kernel
  helpers `SpanBytes`. The profile has `bytesFusion.enabled` on (profile.md §4h). **List tag peepholes (K2)**:
  `get_tag == 0xFFFD` is `x == Empty.INSTANCE`, a proven list's tag test `instanceof Cons` (JVM_CGEN_011).
- **String search (plan 02, K3, K4).** A cached `java.lang.String` view per long `EStr` (a field, made on the
  second whole search) searched by HotSpot's `indexOfChar` on the needle's rarest unit, and a first+last pair
  filter for dense needles (JVM_STR_010, strings.md §13).
- **Forward list construction (plan 03, K5, K6).** The `take` fix first; then `Cons.tail` non-final, written only
  before publication (JVM_REP_010, guard `check-jvm-cons-tail-writes.sh`); take/append/concat/filter and the map
  family's builders link cells forward; foldr keeps an array builder (`FoldrBuilder`).
- **Chunked lists (plan 04, K7; partial).** `Chunk<x> extends Cons<x>` views over typed runs (JVM_LIST_003/004);
  consumers in every runtime/kernel walker (S2); `scf.while` walks as `(node, idx)` cursors and chunk arms in the
  inline templates (S3, JVM_CGEN_012); `ChunkBuilder` producers (S4) and `List.range` as a runtime producer
  (S5, JVM_CGEN_013); generated list equality hands chunk pairs to `Structural`. Forced-chunk mode
  `-Deco.lists.forceChunks=true` and the view counter `-Deco.lists.viewCount=true`. The generic
  cons-accumulator rewrite (an EcoListTemplate Phase 1 analogue) was built, measured and rejected (§6).
- **Benchmark protocol (plan 05, K8).** `run.mjs --processes N`, per-run `samplesMs` kept in the results
  (Bench.elm now prints them), minimum and median of process medians.

## 2. Gates (final tree)

| Gate | Result | Phase 5 |
|---|---|---|
| E2E tier `--strings-check --box-census` (BOXES enforced) | **1,913 pass, 6 skip, 0 fail**. Strings check: 1,684 runs, 0 literal records, 0 missed producers. BOXES 33/33 within the limit (1 only by the allow-list). Kernel census 354 declarations, 0 unresolved | 1,913 / 6 / 0 |
| stress tier (`n=10,m=50,seed=1`, strings check, census) | **115/115** | 115/115 |
| `jvm-e2e-forbid` command (e2e + stress, `--box-forbid`) | **2,028 pass, 6 skip, 0 fail** | 2,028 / 6 / 0 |
| E2E tier, forced-chunk mode (`--java-opt -Deco.lists.forceChunks=true`) | **1,913 pass, 6 skip, 0 fail**, 0 string records, box census 8,232. Program output against the normal run (`--keep`, `run.log` per test): **1,670 of 1,684 byte-identical**; the 14 others are `eco-system` tests whose output holds a temp-directory name, a port, a millisecond time or an RSS figure, which their CHECK patterns match by pattern (`/tmp/jvm6/P6-05/forced-diff-e2e.txt`) | (new) |
| stress tier, forced-chunk mode | **115/115** | (new) |
| `jvm-fixtures` | **243/243** run rows | 243/243 |
| `run-jvm-fixtures.js --self-test` | **FAIL: 4,230/4,232 checks** (P6-06: 4,260/4,260 with the rows added, §9). The two failures: `jvm/lowering/list-range.mlir` and `jvm/dialect/list-range.mlir` (plan 04 S5's fixtures) have no row in `test/jvm/fixtures-manifest.tsv` ("classify the new fixture"). With the two rows copied from `list-chunks.mlir`'s (kind D, own runner) in a scratch manifest: **4,240/4,240** (`/tmp/jvm6/P6-05/fixtures-manifest-proposed.tsv`). Not added: it is a test file (decision for the user, §8) | 4,185/4,185 |
| `run-jvm-e2e.js --self-test` | 203/203 unit cases; parser identical to `CheckPatterns.hpp` on 2,176 sources | same |
| `jvm-selftest` | **67 programs, exit 0** | 62 |
| `jvm-classfile-test` / `jvm-dialect-test` / `jvm-lowering-test` | **82 / 33 / 42** passed, 0 failed | 82 / 29 / 35 |
| `run-jar-output-tests` | **9/9** | 9/9 |
| kernel ABI | G1 **77/77**, G2 **83/83**, workers **88/88**, compiler census **122/122**, 21 twin rows, 0 missing. The final M1's `is_kernel` declarations are exactly the census's 122 | same |
| guards | `check-jvm-shape-access.sh` OK (1,146 classes); `check-jvm-array-access.sh` OK (840 classes, 125 casts in 51 methods); `check-jvm-cons-tail-writes.sh` OK; `check-jvm-chunk-views.sh` OK, and with `--no-tail-getfield` on the benchmark jar OK (2,983 program classes) | 2 guards |
| `check-jvm-kernel-boxing.sh` (report) | 823 sites, 9 allow-listed | 818 / 9 |
| box census | E2E **8,232** (Int 2,971 / Float 2,632 / Char 2,629; = phase 5), stress 150, compiler compiling HashTypedTest **418** (U1, output identical with and without the agent), BenchRecordFold / ListInt / DictInt **0 / 0 / 0** | 8,232 / 150 / 418 / 0 |
| determinism | M1 lowered on 1, 4 and 12 CPUs: **three byte-identical jars, equal to jar1** (`58c3c3e1…`); 10.24 s / 704 MiB, 4.73 s / 478 MiB, 4.85 s / 482 MiB | identical |
| `jvm-bootstrap-smoke` | **114 same, 0 different** | 114 / 0 |
| `jvm-bootstrap all` | **fixed point: M1 == M2** (14,627,678 bytes, `7f6fb179…`), **jar1 == jar2 == jar3** (34,790,128 bytes, `58c3c3e1…`), and the JVM-hosted `make --output=.jar` equals jar1 | M1 14,617,144; jar 33,832,287 |
| native `elm-tests` (`ECO_HOME` unset) | **passed** (§7) | passed |
| native `full` (`ECO_HOME` unset) | **passed** (§7) | passed |

The first compiler box-census attempt crashed (`NullPointerException` reading `Cons.tail`): the script's default
`ECO_COMPILER_JAR` was the stale phase-5 bootstrap jar (2026-12-13, generated code with `getfield tail`) run with
today's runtime, which makes chunk views. With the fresh bootstrap jar it passes; this is an input mismatch of the
script's default, not a defect.

## 3. Self-compile

Method of phase 5 §3, the J2 command line (`-Xmx14g -Xss16m -XX:-DontCompileHugeMethods`, G1), the bootstrap's
jar1, a fresh project and a fresh `ECO_HOME` per cold run (`/tmp/jvm6/P6-05/sc/sc.sh`, `series.sh`). J2 and J2jar
alternated. Every J2 output equals M2, every J2jar output equals jar1.

| run | **J2 (front end)** wall | user / sys | peak RSS | **J2jar (full)** wall | peak RSS | start load / foreign max |
|---|---:|---:|---:|---:|---:|---|
| 1 | 72.92 s | 169.0 / 3.6 s | 8,529 MiB | 78.16 s | 10,280 MiB | 1.28-1.33 / 0.16-0.18 cores |
| 2 | 72.71 s | 160.0 / 3.6 s | 10,728 MiB | 75.63 s | 7,942 MiB | 1.34-1.44 / 0.14-0.17 |
| 3 | 71.52 s | 159.4 / 2.5 s | 8,214 MiB | 76.93 s | 10,109 MiB | 1.34-1.36 / 0.13-0.16 |
| **median** | **72.71 s** (71.5-72.9) | 160.0 / 3.6 s | **8,529 MiB** (8.2-10.7 GB) | **76.93 s** (75.6-78.2) | 10,109 MiB | |

| | phase 5 | before plan 04 S4 (P6-04S4 "A") | **phase 6 final** |
|---|---:|---:|---:|
| J2 (front end), cold median | **74.2 s** | 69.39 s | **72.71 s** (-2.0% against phase 5; +4.8% against pre-S4) |
| J2jar (full), cold median | (not measured this way) | 75.48 s | **76.93 s** (+1.9% against pre-S4) |
| peak RSS, J2 | 10.3 GB (range 10.0-12.1) | | 8.5 GB (range 8.2-10.7) |
| warm J2 (artifacts present) with JFR | 43.7 s | | **43.65 s** (plain: 43.17 s) |
| JFR run (J2) | 74.0 s | | 73.63 s |
| GC pauses (JFR run) | 2.31 s | | 2.07 s |

**JFR split** (`eco-main` samples of the JFR run, phase rules of `timeline.py`): MLIR 14.0%, monomorphise 39.7%,
type check 34.4%, lexer/parse 2.3%, other 9.6%; phase 5's `jvm3`: 14.5 / 39.7 / 34.3 / 2.3 / 9.2%. Inclusive
shares: `Array_getHelp/setHelp` 19.7% (phase 5 20.8%), String library 12.9% (13.0%), of which
`Rt.stringCompare` 7.8% (8.4%), `JsArrays` 7.9% (8.5%), `Structural` 4.4% (5.4%), generated `Eq.eq$` 2.2%
(2.2%), `ListOps` 2.9%, `ChunkBuilder` 1.3%, generated chunk views 0.06%, `ListCursor` 0.8%. Top leaves:
`Array_getHelp` 7.5%, `EStrs.compare` 6.7%, `JsArrays.length` 6.7%, `Pap.call1` 2.4%. The +4.8% over the pre-S4
tools came with S4 (P6-04S4: 19.4 M views, 58% from generated equality); S5's equality chunk arm did not change the
wall (P6-04S5: 72.36 → 72.32 s), and here chunk views are 0.06% of samples, so the cost is in the producers
(`ChunkBuilder` 1.3%) and the non-loop walks rather than in views. Not split further.

## 4. Compute benchmark suite (229 workloads)

Written up in `benchmarks-native-vs-jvm.md`, section "Phase 6"; raw data in `benchmarks-native-vs-jvm/phase6-final/`.

| geomean JVM / native | phase 5 final | **phase 6** |
|---|---:|---:|
| steady (20:15) | 1.02 | **0.89** |
| default warm-up (3/11) | 1.08 | **0.96** |
| 226 workloads with native ≥ 10 ms, steady | 1.00 | **0.88** |
| lists (15) | 2.14 | **1.18** |
| string-search forms (13) | 1.99 | **0.87** |
| bytes (11) | 1.14 | **0.65** |
| callbacks & kernel calls (27) | 0.79 | 0.70 |
| parsers (5) | 0.52 | **0.72** (sexpr) |
| classic programs (14) | 1.00 | 1.06 (levenshtein, fannkuch-redux) |
| JVM peak RSS (steady, geomean) | 1,014 MiB | 896 MiB |

Of this phase's 42 rows none is more than 10% slower than `phase6-baseline`. Rows outside them that are slower,
each A/B-confirmed (benchmarks document, "Rows slower than before"; sexpr, levenshtein and fannkuch-redux fixed and
word-freq diagnosed by P6-06, §9):

- **sexpr 6.3x** (74 → 464 ms): `SExpr_eval` crossed HotSpot's 8,000-byte huge-method limit (7,167 → 15,818
  bytes) with the S3 chunk arms of its inlined list templates, so it runs interpreted. The benchmark harness, like
  any `java -jar`, does not pass `-XX:-DontCompileHugeMethods` (the self-compile command does).
- **levenshtein 2.1x** (39 → 82) and **fannkuch-redux 1.66x** (163 → 271, though plan 03 had made it 97): S4's
  producers chunk short lists (from 4 elements); `drop` of a chunk makes a view, and hand-written recursion over
  it makes one view per element (1.65 per chunk element in levenshtein); fannkuch builds 3.8 M chunks of about
  6 elements.
- **word-freq 1.17x** (94 → 110): real, cause not found (no views).
- **Default warm-up only**: ctor-tokens 4.4x (41 → 181; steady unchanged at 30, a JIT-timing outcome that moves
  between stage jars without a pattern), dict-algebra 1.19x, dc-sortby-int 1.16x, seqdict-tuple 1.13x, kv-tuple
  1.11x, dc-sortby-float 1.10x; their steady figures are equal or faster.

## 5. Targets

| Id | Target | Result | Met |
|---|---|---|---|
| T-BYTES | bytes-frame and bytes-frame-prefixed ≤ 2.0x | **1.32x / 1.33x** (141 / 184 ms against native 107 / 138; baseline 15.9x / 12.6x) | **met** |
| T-SEARCH | six contains/indexes rows ≤ 1.2x; dense first/last needle ≤ 2x its normal rate | contains-flat/-utf8/-rope **0.58 / 0.99 / 0.52x**, indexes-flat/-utf8/-rope **0.60 / 0.93 / 0.93x**; `|zzz|` **1.9x / 1.8x** of clean text (plan 02's measurement) | **met** |
| T-LIST | after plan 03: take-drop ≤ 6x, append 3.5x, indexed-map / map-cons / cb-list-accessor 1.2x; `List.take k` O(k) | at plan 03 (its As built): 5.1x, 3.53x (3.5x on 5 processes), 1.05x / 1.40x (N=3; 1.1x on N=5) / 1.02x; take O(k). **Final tree:** take-drop 2.83x, append 1.82x, indexed-map 1.14x, cb-list-accessor 1.07x, **list-map-cons 1.32x on the N=5 median** (process medians 42-66, bimodal; minimum 1.05x) | **met at plan 03; on the final tree met except list-map-cons's median** |
| T-CHUNK | after plan 04: take-drop ≤ 1.5x, list-length 2x, append / reverse / foldr 2x | take-drop **2.83x** (34 ms against 12), list-length **46 ms against native 0 ms**, append **1.82x**, reverse **1.56x**, foldr **1.67x** | **not met** for take-drop and list-length (plan 04 As built: half of each row's rounds walk the `cells` input, which only an EcoListTemplate Phase 1 analogue would chunk); met for the other three |
| T-NOREG | no workload slower beyond its spread (A/B-confirmed); cold self-compile ≤ 74.2 s median; self-compile peak RSS within phase 5's range | At the close-out: **sexpr 6.3x, levenshtein 2.1x, fannkuch-redux 1.66x, word-freq 1.17x slower (steady, A/B)**, and six rows at the default warm-up only. **After P6-06 (§9):** sexpr 69 ms (baseline 74), levenshtein 47 (39), fannkuch-redux 106 (163), word-freq 111 (94, cause found, not fixed); no other row slower than phase6-final beyond its spread. J2 **71.81 s** ≤ 74.2 s. Peak RSS 7.4-10.0 GB, at or below phase 5's 10.0-12.1 | **not met** for word-freq (+18%) and levenshtein (+20% over the phase-6 baseline, 1.75x faster than the close-out); met for sexpr and fannkuch-redux and the self-compile |
| T-GATES | every phase-5 gate plus the new guards and the forced-chunk E2E mode | all pass except the fixtures-manifest self-test (2 unclassified S5 fixtures, §2) at the close-out; **after P6-06 every gate passes**, the manifest self-test 4,260/4,260 (§9) | **met** (P6-06) |
| T-NATIVE | native-neutral; native `elm-tests` and `full` pass | no compiler source changed; `elm-tests` 918 + 22,593, `full` passed (3,448; 351 / 16 skipped) | **met** |

## 6. Plan 04 S5: the open decision

S5 built two producers. The **generic cons-accumulator rewrite** (every `scf.while` cons accumulator of Int,
Float or Char elements: 32 cells, then `ChunkBuilder` pushes; the JVM analogue of EcoListTemplate Phase 1) passed
every gate and met T-CHUNK (take-drop 49 → 10 ms, list-length 89 → 0, append 45 → 22, reverse 55 → 22), but it
regresses build-heavy rows: nqueens +8%, list-map +26% (median), dc-list-mapn +10%, list-short +6%, sort +12%
(bimodal), and a slimmed form still cost nqueens 7% with no chunk ever made. The master chose the **`List.range`
producer** instead, which is installed. Plan 04 therefore stays partial: meeting take-drop and list-length needs
the generic rewrite at those costs, or a cheaper form of it.

## 7. Native regression and tool rebuild

Run last, alone on the machine, each once with `ECO_HOME` unset (`env -u ECO_HOME`), under both locks
(`/tmp/jvm6/P6-05/native-{elm-tests,full}.txt`).

| Gate | Result | Phase 5 |
|---|---|---|
| `elm-tests` | **passed**: eco/system 918/918, compiler front end **22,593/22,593** (2:54) | 918 / 22,593 |
| `full` | **passed** (17:31 wall). Native test binary **3,448/3,448**; JS-target E2E **351 passed / 16 skipped** (eco-system 282, elm-conformance 69); the remaining checks end `OK: 0 failure(s)` | passed, 3,448, 351 / 16 |

Phase 6 changed no compiler source (the `bytesFusion.enabled` flip is a JVM-profile setting, plan 01) and, at
this close-out, only comments in `runtime/src/allocator/Heap.hpp` and `RuntimeExports.cpp` (same line counts).
`full` deleted `eco-jvmc` and the runtime jar, as before; `cmake --build build --target eco-jvmc jvm-runtime
jvm-box-census` rebuilt them to **`6f6af570…`** and **`483e3e29…`**, identical to the tools of every gate above.

## 8. Open items and decisions for the user

1. **Approve two manifest rows** for plan 04 S5's fixtures (`test/jvm/fixtures-manifest.tsv`, copies of the
   `list-chunks.mlir` rows with the file name changed; checked to give 4,240/4,240). Until then the fixtures
   self-test fails.
2. **sexpr (6.3x).** Fix options for the owner of eco-jvmc: keep chunk arms out of inline template expansions
   inside a function that would exceed 8,000 bytes (fall back to the runtime loop call), or emit the chunk arm
   out of line (one helper per template kind). eco-jvmc does not split methods.
3. **Short-list producers (levenshtein, fannkuch-redux).** Raise the producers' minimum above native's 4 elements, or
   make `drop` of a chunk return cells when what remains is short; non-loop recursion over a chunk makes one view
   per element on the JVM as natively.
4. **Plan 04 S5:** the generic accumulator rewrite (meets take-drop and list-length; costs nqueens, list-map
   and other build-heavy rows) or accept the misses.
5. **word-freq (+17%) and the default-warm-up rows:** not diagnosed.

P6-06 (§9) answered items 1-3 and word-freq: the manifest rows are in; sexpr is fixed by outlining list templates
from a method they would take over 8,000 bytes (JVM_CGEN_014); short lists are cells from 16 elements down and
`case (xs, ys)` walks are cursor walks (JVM_CGEN_015), which fixes fannkuch-redux and most of levenshtein; word-freq's
cause is S4's chunking of its two big lists combined with `--enable-native-access` (a JIT outcome), not fixed.

## 9. P6-06: the regression fixes (2026-12-15)

Done after this report by P6-06 (plan 04, As built "regression fixes (P6-06)", has the detail and the measurements;
raw data `benchmarks-native-vs-jvm/phase6-p606/`). Installed: eco-jvmc `10ab650e5506af05363524b5e4fa7d70`, runtime jar
`9717ae0d336532a3794fd896fb2eaa7c`; compiler jar of the bootstrap `53fdf6f1cb3f15c979eb065056e22e1d` (M1 unchanged,
`7f6fb179…`).

- **Short lists are cells** (user decision 1): `ChunkBuilder.MIN` 4 → 16 (measured: 8 makes fannkuch-redux 154 ms, 32
  costs unicode-string 15%); one-walk cell copies in reverse/take/append; a drop into a run with fewer than 8 elements
  left copies them to cells.
- **No method crosses 8,000 bytes because of chunk arms** (decision 2, JVM_CGEN_014): a function whose method would
  be over the budget with its list templates inline gets them as private static helpers of its class (mapN and
  filter_map first, identical instances shared). SExpr_eval 15,821 → 5,998 bytes plus one 395-byte helper; methods
  over 8,000 bytes: benchmark jar 0 / 1 / 0 (pre-S1 / phase 6 / now), self-compile jar 18 / 18 / 18 (two with arms are
  left as they are: outlining does not bring them under the limit).
- **Tuple scrutinee forwarding** (JVM_CGEN_015): levenshtein's `case (bs, prev)` walk is a cursor walk (1.6 → 0.003
  views per chunk element).
- **word-freq** (decision 3): S4 (bisected: S3 92.5, S4 112 ms); both big lists as cells recover it; the cost appears
  only under `--enable-native-access=ALL-UNNAMED`, which run.mjs passes; a JIT outcome; not fixed.

| row (steady, N=5 median) | phase6-baseline | close-out | P6-06 |
|---|---:|---:|---:|
| sexpr | 74 | 472 | **69** |
| levenshtein | 39 | 82 | **47** |
| fannkuch-redux | 163 | 273 | **106** |
| word-freq | 94 | 112 | 111 |
| unicode-string | | 53 | 42 |

Whole suite (N=1) against `phase6-final`: geomean JVM/native 0.88 → 0.86 steady, 0.95 → 0.92 default warm-up (227
workloads with a native time); every row more than 10% slower was A/B-checked and is within its spread. Gates: all,
as listed in plan 04's As built. Self-compile: **J2 (front end)** 71.81 s median, **J2jar (full)** 76.69 s.
