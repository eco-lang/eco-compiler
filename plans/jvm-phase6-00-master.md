---
status: partial
updated: 2026-12-15
remaining: "Plans 01-03 and 05 done; plan 04 partial. After the P6-06 regression fixes (design_docs/jvm-backend/strings-bytes-lists.md §4): T-CHUNK misses accepted by the user (list-take-drop 2.83x, list-length 46 ms vs native 0); T-NOREG still missed for word-freq (+18%, appears only with --enable-native-access, cause a JIT outcome, see plans/jvm-pure-java-kernels.md) and levenshtein (47 ms vs baseline 39); rows slower only at default warm-up not investigated (user decision). sexpr, fannkuch-redux and the fixtures-manifest gate are fixed."
---

# JVM phase 6 — master plan: bytes fusion, string search, forward lists, chunked lists

Phase 5 brought the JVM backend to a geometric mean of 1.02x native over the 229-workload benchmark
suite (steady state), but ten workloads stayed far behind. Research 6
(`design_docs/jvm-backend/README.md §7`, README plus R1-R4) explained each one and measured a prototype
for its fix. This phase builds those fixes.

## What the user asked for

Plan the implementation of the three techniques the research found — bytes encoder fusion, string
search on the JDK's memchr, forward list construction — and, as a fourth, chunked lists as native has
them, after researching native's scheme (R4).

## Targets

Ratios are JVM steady / native, measured with plan 05's protocol (N = 3 processes, minimum and
median of process medians). Baselines are the final phase-5 tree.

| Id | Target | Baseline | Research estimate |
|---|---|---|---|
| T-BYTES | bytes-frame and bytes-frame-prefixed at most 2.0x | 15.7x / 12.6x | 1.3-1.6x / 1.4-1.5x (R2) |
| T-SEARCH | the six string-search-{contains,indexes}-* rows at most 1.2x; dense first/last needle at most 2x its normal rate | 1.6-4.2x; 17-20x | 0.56-1.03x (R1) |
| T-LIST | after plan 03: list-take-drop at most 6x, list-append 3.5x, list-indexed-map / list-map-cons / cb-list-accessor 1.2x; `List.take k` O(k) | 8.4x (honest), 5.5x, 1.9x / 1.8x / 1.6x; O(length) | 4.7x, 3.5x, about 1.0-1.1x (R3) |
| T-CHUNK | after plan 04: list-take-drop at most 1.5x, list-length 2x, list-append / list-reverse / list-foldr 2x | 4.7x (after 03), 182x, ... | about 1x (R4) |
| T-NOREG | no workload slower than before this phase beyond its spread (A/B-confirmed); cold self-compile not slower than 74.2 s median; peak RSS of the self-compile not above phase 5's range | phase 5 | |
| T-GATES | every phase-5 gate passes (plan 05 list) plus the new guards and the forced-chunk E2E mode | phase 5 report | |
| T-NATIVE | native-neutral: no native compiler output changes, native `elm-tests` and `full` pass | | |

## Decisions

Phase 1-5 decisions (D, E, F, G, H) hold unless changed here.

- **K1 — Bytes encoder fusion on the JVM (plan 01).** eco-jvmc lowers the encoder-side span, string
  UTF-8 and `eco.bytes.*` ops the fusion emitter produces; the profile flips `bytesFusion.enabled` to
  true. `bytesFusion.decode` stays false (unfused decoding is already 0.4-0.6x native). No compiler
  code changes, so native output cannot change; `bf=1` is already a settings-hash token.
- **K2 — List tag peepholes in eco-jvmc (plan 01).** `get_tag x == 0xFFFD` → `x == Empty.INSTANCE`;
  a list-case `get_tag` on a value proven to be a list → `instanceof Cons`.
- **K3 — String search through a cached `java.lang.String` view (plan 02).** HotSpot's `indexOfChar`
  intrinsic on the needle's rarest unit, verified by `regionEq`; the view is a cache with a bounded
  lifetime and size, never an Elm value. Runtime only.
- **K4 — First+last pair filter (plan 02)** for dense needles and as the view path's fallback.
- **K5 — Forward list construction (plan 03).** `Cons.tail` becomes non-final under a
  write-before-publication rule enforced by a guard; take/append/concat and the map-family builders
  link cells forward; foldr keeps an array builder.
- **K6 — The take fix lands first (plan 03 step A)**, on its own, `Cons.tail` still final.
- **K7 — Chunked lists: a chunk view is a `Cons` (plan 04).** `Chunk<x> extends Cons<x>` with a lazily
  computed tail; consumers before producers; staged S1-S5; the map family keeps returning cells.
- **K8 — Benchmark protocol (plan 05)** fixed before any before/after claim: per-run samples, N
  processes, minimum and median.
- **K9 — Profile flips** (`bytesFusion.enabled`) are made by the one owner of `compiler/src/**` and the
  profile files, atomically in the JSON file and the embedded `Config.jvmProfile`, at the request of
  the lane whose lowering is gated.
- **K10 — Span lowering as a family layer.** Plan 01 is eco-jvmc's first real `eco.span.*` lowering.
  Build it as a layer, not bytes-only code: a cursor is an `int` index (no rebase on the JVM); each
  cursor class resolves to its root object and a hidden typed-array local; reads, writes and copies
  are array accesses and `System.arraycopy`. This phase uses it for the bytes family only. The array
  family (`Array.get`/`set` span sequences, 20.8% of the self-compile in the elm/core tree walk) and
  the bytes decode side are recorded follow-ons, not in scope. Strings stay on the high-level
  `eco.string.*` ops (native's String span sequences assume native string forms; RD §0, phase 5).

## Sub-plans

| # | Plan | Lane |
|---|---|---|
| 01 | [Bytes encoder fusion + list tag peepholes](jvm-phase6-01-bytes-fusion.md) | C++ + Java kernel |
| 02 | [String search](jvm-phase6-02-string-search.md) | Java runtime (`EStrs`) |
| 03 | [Forward list construction](jvm-phase6-03-forward-lists.md) | Java runtime + a little C++ |
| 04 | [Chunked lists](jvm-phase6-04-chunked-lists.md) | Java runtime/kernels + C++ |
| 05 | [Gates, measurement and close-out](jvm-phase6-05-gates-and-close-out.md) | one agent |

## Order

- **Wave 0:** plan 05's benchmark protocol (K8) and a baseline run of every row this phase claims,
  with the final phase-5 tools.
- **Wave 1 (parallel):** 01 (C++ lane, then the K9 flip); 02 (Java, `EStrs`); 03 step A (Java, lists).
- **Wave 2:** 03 step B (Java lists owner), with its foldr builder selection in `EcoToJvmList.cpp`
  after 01 in the C++ lane.
- **Wave 3:** 04 S1 (Java + C++ lane), S2 (Java) and S3 (C++) in parallel, then S4 (Java), then S5
  (C++). Measure after each stage; stop and report to the user if a stage misses its expected effect
  by a wide margin.
- **Wave 4:** 05 gates, full-suite measurement, report, close-out.

## Orchestration

Fable plans, reviews and decides; Opus agents implement. Shared rules: a new `/tmp/jvm6/COMMON.md`
for implementation agents (the research version is research-only), carrying over phase 5's rules:

- One owner per file. `runtime/src/codegen/jvm/**` and the tools built from it have one owner at a
  time (the C++ lane is sequential: 01 → 03's foldr bit → 04 S1 → S3 → S5).
- The Java lists owner holds `Cons*`, `ListOps`, `ListBuilder`, `Rt` list helpers and the `List`
  kernel through plans 03 and 04; the `EStrs` owner holds plan 02; the profile owner holds K9.
- cmake under `flock /tmp/jvm/cmake.lock`; timed runs under `flock /tmp/jvm2/heavy.lock`, never beside
  native `full`; private `--build-dir` and `--runtime-jar` for concurrent E2E runs.
- No shared binary or jar is installed before the full E2E tier passes with it; verify installed
  tools by md5 and behaviour.
- Tests are never edited to pass. A contract change in a test (for example `ShapeClassesTest`'s
  finality line when `Cons<x>` classes lose `final`) is proposed to the user first.
- Never poll with `until ! pgrep -f '<pattern>'` (it matches itself).

## Not in scope

The array span family and an `Array.get` intrinsic, bytes decode fusion, scalar-loop boxing,
memory footprint and start-up (CDS/AOT), the Vector API, the append hash rule and the `Kv_getHelp`
typed-equality fallback from phase 5.

## As built (2026-12-15, plan 05)

All five sub-plans ran in the planned order. Final tools: eco-jvmc `6f6af570…`, runtime jar `483e3e29…`; the
bootstrap reaches its fixed point with them (M1 == M2, jar1 == jar2 == jar3, 34,790,128 bytes). Full record:
`design_docs/jvm-backend/README.md §6.6`; benchmarks: the native-vs-JVM benchmark results (removed from design_docs/ on 2026-12-15; in git history), section "Phase 6".

| Id | Result |
|---|---|
| T-BYTES | **met**: 1.32x / 1.33x (from 15.9x / 12.6x) |
| T-SEARCH | **met**: the six rows 0.52-0.99x; dense needle 1.9x / 1.8x of clean text |
| T-LIST | **met at plan 03**; on the final tree all but list-map-cons's N=5 median (1.32x, bimodal, minimum 1.05x) |
| T-CHUNK | **not met** for list-take-drop (2.83x) and list-length (46 ms against 0); met for append 1.82x, reverse 1.56x, foldr 1.67x |
| T-NOREG | **not met** for sexpr 6.3x, levenshtein 2.1x, fannkuch-redux 1.66x, word-freq 1.17x (A/B-confirmed), and six default-warm-up-only rows; self-compile J2 72.71 s ≤ 74.2 s (+4.8% over the pre-S4 tools, accepted), peak RSS 8.2-10.7 GB |
| T-GATES | every gate passes, including forced-chunk E2E (1,913/6/0) and stress, except the fixtures-manifest self-test (4,230/4,232: two unclassified S5 fixtures; 4,240/4,240 with the proposed rows) |
| T-NATIVE | **met**: no compiler source changed; native `elm-tests` (918 + 22,593) and `full` (3,448; JS E2E 351 / 16 skipped) pass |

Geomean over the 229 workloads: 0.89x native steady (phase 5: 1.02), 0.96x at the default warm-up (1.08).

