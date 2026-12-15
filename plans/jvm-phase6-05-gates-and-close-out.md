---
status: done
updated: 2026-12-15
---

# JVM phase 6 — 05: gates, measurement and close-out

Parent: [jvm-phase6-00-master.md](jvm-phase6-00-master.md). One agent, after plans 01-04 (or after
each, for its own rows).

## Benchmark hygiene first (K8)

R3 found a two-level episodic effect of about 30% on latency-bound list workloads (101 vs 133 ms in
one process), which turned list-take-drop's 101 ms into the table's 129 ms. Before the before/after
runs:

- `examples/benchmarks/run.mjs`: keep the per-run samples of JVM steady runs in the results JSON and
  show their spread, and add an option to run a workload in N processes and report the minimum and
  median of the process medians. Use it (N = 3) for every row this phase claims.
- Correct the ListSpans workload descriptions in `examples/benchmarks/src/Bench.elm` ("a chunked list
  and a cons spine alternately": natively `cells` is chunked too, by the `EcoListTemplate` Phase 1
  rewrite of its foldl cons loop). Confirm with plan 04's research before editing.

## Gates (each run once, results recorded)

As phase 5 (`design_docs/jvm-backend/strings-bytes-lists.md §4` §"Gates"): JVM E2E full tier with `--strings-check --box-census`
(1,913 / 6 skip / 0 fail), stress 115, forbid tier, fixtures and their self-tests, runner self-test,
Java self-tests (62 + the new ones), classfile/dialect/lowering suites, jar driver, kernel ABI
(G1/G2/workers/compiler census), both access guards plus the new tail-write guard (plan 03) and any
plan-04 guard, the E2E full tier and stress once more with `-Deco.lists.forceChunks=true` (output
byte-identical), box census (E2E 8,232 or fewer, inside the allow-list), determinism (1/4/12 CPUs),
bootstrap smoke, `jvm-bootstrap` fixed point, native `elm-tests` and `full` with `ECO_HOME` unset.

## Measurement

- The whole suite (229 workloads) native vs JVM, steady and default warm-up, on the final tree; the
  rows of this phase with N = 3 processes. Update the native-vs-JVM benchmark results (removed from design_docs/ on 2026-12-15; in git history)
  with a "Phase 6" section (before → after per row, category geomeans, the >10% slower list with A/B
  checks, peak RSS of the string-search and list rows).
- Cold self-compile three times (median), JFR split, warm compile; compare with phase 5's 74.2 s.
- Report: `design_docs/jvm-backend/README.md §6.6` with every target from the master plan, met or
  not, and the numbers.

## Close-out

Invariants (rows named in each sub-plan, plus corrections found), docs (`design_docs/jvm-backend/strings-bytes-lists.md §1`, `design_docs/jvm-backend/values-and-shapes.md §2`,
`docs/jvm-backend.md`, theory page, `design_docs/jvm-backend/strings-bytes-lists.md §4` §3 for the bytes fusion flip, a `lists.md` or
`design_docs/jvm-backend/values-and-shapes.md §2` section for plan 04's chunks), plan front matter and "As built" on every
`jvm-phase6-*` plan, and a list for the user: differences from native, not done, open decisions.

## As built (2026-12-15, agent P6-05)

Scratch and raw data: `/tmp/jvm6/P6-05/`. Report: `design_docs/jvm-backend/README.md §6.6`. Benchmarks:
the native-vs-JVM benchmark results (removed from design_docs/ on 2026-12-15; in git history).

**K8 (benchmark hygiene).** `run.mjs --processes N` (wave 0) is used throughout. `Bench.elm` now prints each
run's samples (`samplesMs`, in run order, outside the timed region), which `run.mjs` keeps per process. The
ListSpans and cb-list-accessor descriptions and the `ListSpans.elm` / `CallbackShapes.elm` comments now say what
R3/R4 found: natively both inputs are chunked (EcoListTemplate Phase 1 rewrites the foldl cons loop); on the JVM
`List.range` and `List.reverse` give chunks and the foldl-consed list gives cells. (Plan 04's As built said the
`cells` input "stays cells (natively too)"; corrected there.)

**Gates** (report §2): all pass except `run-jvm-fixtures.js --self-test`, 4,230/4,232, because plan 04 S5's
`test/jvm/{lowering,dialect}/list-range.mlir` have no manifest row. The two rows (copies of `list-chunks.mlir`'s)
give 4,240/4,240 in a scratch manifest; they were not added, since the manifest is a test file. Forced-chunk E2E
1,913/6/0 with 1,670 of 1,684 outputs byte-identical to the normal run, the other 14 differing only in temp
names, ports, times and RSS figures. The compiler box census failed once on the stale phase-5 bootstrap jar
(script default) and passed (418) on the fresh one.

**Measurement.** Whole suite N = 1 (steady and default), this phase's 42 rows N = 3, bimodal rows and
list-short / cb-list-accessor N = 5, A/B of every row more than 10% slower, and a bisection over the stage jars.
Geomean 0.89x steady (1.02), 0.96x default (1.08). Regressions: sexpr 6.3x (`SExpr_eval` over HotSpot's
8,000-byte limit after S3's template chunk arms), levenshtein 2.1x and fannkuch-redux 1.66x (S4 short-list
producers), word-freq 1.17x; ctor-tokens 4.4x and five more rows at the default warm-up only. Self-compile:
**J2 (front end)** 72.71 s median (71.52-72.92), **J2jar (full)** 76.93 s (75.63-78.16), peak RSS 8.2-10.7 GB,
warm 43.65 s with JFR; JFR split as phase 5's within 0.5 points per phase.

**Re-measured** (open items of plan 04): list-short 30 ms (0.59x native, process medians 29-31) and
cb-list-accessor 89 ms (1.07x, 89-91) on N = 5: S3's template-arm costs are no longer visible against the
baseline (46 → 30, 134 → 89).

**Close-out.**
- `test/jvm/jvm_corpus.py` `PROFILE_FLIP` gains `bytesFusion: {enabled: false}`, as every earlier flip added its
  key (design_docs/jvm-backend/strings-bytes-lists.md §4 notes it).
- P6-02's peak-RSS increase on the repeated-search rows (split-utf8 366 → 973 MiB, rope-tiny-leaves 370 → 948)
  recorded as G1 heap sizing (live heap unchanged) in the benchmarks document.
- R4 §A.6's corrections: `plans/chunked-list-representation.md` status lines, HEAP_037 (scan range `[hd, size)`),
  HEAP_038 (producer list, `chunkChainFits`, rationale dated before HEAP_062), the `Heap.hpp` prefix-view
  comment and the `RuntimeExports.cpp` header comments (comments only, same line counts), ListSpans.
- Docs: `docs/jvm-backend.md` (lists bullet, String search, `-Deco.lists.*` properties, new self-tests,
  forced-chunk tiers), the theory page (profile paragraph, span family layer, lists and chunk views, String
  search, the `List.range` difference row), `design_docs/jvm-backend/strings-bytes-lists.md §4` §4h. `design_docs/jvm-backend/strings-bytes-lists.md §1` §13 and `design_docs/jvm-backend/values-and-shapes.md §2` were already
  written by plans 02-04 and checked.
- Plan 04 stays partial (its `remaining` updated for the R4 corrections).

