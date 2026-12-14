---
status: partial
updated: 2026-12-14
remaining: "Checks owed: full gate and ECO_HEAP_VALIDATE run on the user's go (targeted elm-tests, codegen lit and E2E at close-out). User decision owed on P10.0 (shorter incremental mark cycles: old-gen peak vs time). Open: array-bsearch-1m +12 % since P6.3; prng +36 % since P6.3 (store-forwarding hazard, P6.3s rejected as a trade); follow-ups F1-F3 (benchmarks/native-perf-loop.md); P11 step 0 (plans/compact-custom-record-headers.md); type-specialised equality (plans/type-specialised-equality.md)."
---

# Native performance gaps found by the JVM comparison

## Purpose

`jvm-perf-diff.md` (repo root, 2026-12-13/14) explains why ten benchmarks ran about 3-7x faster on
the experimental JVM backend than on eco native. Its finding: apart from cross-kernel inlining, the
gaps come from eco native itself, and every fix it proposes can be done ahead of time.

This plan fixes those causes in eco native only. The JVM backend is not on this branch, so there is
no side-by-side comparison. The JVM figures and the native variants measured in the report serve as
targets.

Each cause cites the report: its summary (the first ~400 lines) or the appendix for that workload.
The appendices refer to files under a session scratch directory (`$W/...`) that may be gone; their
text, figures and assembly excerpts are in the report itself.

The plan was reviewed adversarially before work started (code facts, soundness, fidelity to the
report). Its corrections are folded in below and summarised in "Review log" at the end.

## Targets

Unless marked otherwise, figures are **medians** (ms) at the workload's native size. "Report native"
was measured on the eco-to-jvm branch's front end, on this machine, on 2026-12-13; P0 re-measures it
on this branch. "Measured variant" is what a hand-built native variant or heap setting reached in the
report. Targets for list-fold, dc-array-map-boxed and ctor-tokens are **means**, because collections
land in only some of their timed runs; P0.3 records their baseline means. The nursery ceiling stays as
it is in this plan (P10), so their big-nursery figures are listed for reference only.

| workload | report native | measured variant | JVM (for reference) | target | phases | P12 result |
|---|---:|---|---:|---:|---|---:|
| cb-string-map-kernel | 97 | 40 (Char gc-leaf) | 15 | ≤ 25 | P2, P4.2 | 19 |
| cb-bytes-map-lambda | 82 | 55 (no `Just`) | 14 | ≤ 30 | P5 | 9 |
| ja-roundtrip | 82 | — | 23 | ≤ 50 | P3.3, P4.1, P7, P9 | 51 (mean 50.6): 1 ms short |
| string-slice-large, size 26,000 | 249 | — | 97 | ≤ 160 | P3.3, P6, P8 | 153 |
| levenshtein | 163 | 68 (plain cons, recursive reverse) | 45 | ≤ 60 | P3, P7 | 33 |
| fasta | 249 | 176 (tail taken once); 93 (plain-cons table) | 94 | ≤ 100 | P3 | 85 |
| list-fold (mean) | 157 (median) | 123 (inline cons range, default heap); for reference: 45 (1,024-block nursery), 28 (both) | 24 | ≤ 125 | P4.1, P10.0, P10.2 | 32.2 |
| dc-array-map-boxed (mean) | 104 (median) | for reference: 47 (1,024-block nursery) | 47 | no regression; its gap is nursery size, left to the separate experiment | P10.0, P10.2 | 105.9 (base 105.5): no regression |
| ctor-tokens (mean) | 86.5 (mean) | for reference: 33.0 (512-block nursery, mean) | 35 median, 61-85 mean | ≤ 80 | P4.1, P6.4, P10.3 | 23.0 |
| string-search-affix-rope | 148 | — | 55 (15 without its build-time hash) | ≤ 50 | P1, P8.1 | 28 |

A target that a phase's work cannot reach is reported at P12 with its reason; it is not chased past
the phase.

**P12 result** (2026-12-14, `stats-native-perf/P12` against `base`, the loop's P0.3 run): nine of the
ten targets are met. ja-roundtrip ends at 51 ms median (mean 50.6) against ≤ 50. Phase 9 took it from
70 to 51 (81 at the start of the loop), and the rest of its time is in the generic equality walk and
the encoder's views; the type-specialised equality of `plans/type-specialised-equality.md` would save
an estimated 3-4 ns per iteration more.

## Rules for this plan

- **Invariants.** Read `design_docs/invariants.csv` before each phase. Each item lists the
  invariants it touches. A change that contradicts one amends the invariant in the same unit, with
  its reason, or does not land.
- **TLA+ models.** Any change under `runtime/src/allocator/` reads `test/tla/README.md` first and
  checks which canary regions it touches. That covers P4.1 (the scratch scanner, minor-GC phase 1d),
  P6.3, P7 (`NurserySpace.hpp` and `ThreadLocalHeap.cpp` have canary regions) and P10. A
  `tla-canary` failure means investigating the named models, never repairing the hash.
- **Bugs.** Every bug fixed here is first exposed by a failing test (or XFAIL with a reason), then
  fixed.
- **Correctness first.** For GC changes, correctness comes before performance. A GC item that
  cannot be shown safe stops.
- **Stage 1.** Compiler Elm changes must still build with stock `elm make`.
- **Measuring.**
  - Record the baseline once, in P0. After each unit, build and measure the current tree once
    against it. No A/B reruns of the baseline binary.
  - Benchmarks run on an idle machine, one kind of run at a time (suite, target set or self-build,
    never two together).
  - The suite's per-workload noise band is about ±8 % (`local-dev/bench-history/suite/README.md`).
    For an expected effect below that, the acceptance metric is user-space instructions per element
    (`sudo -n perf stat -e instructions:u`, difference between two sizes) together with the mean
    time.
  - `sudo` strips the environment: runs with `ECO_HEAP_CONFIG` use `sudo -n env ECO_HEAP_CONFIG=...`.
  - All timings use the `build` preset, as the report did. Its runtime has `_GLIBCXX_ASSERTIONS`
    (about 4 % of the string-builder paths): a known confound, not something this plan changes.
- **Per-unit acceptance.** A unit is kept when its target metric moves past the noise band (or its
  instruction count drops by the expected amount) and no workload in the target set or suite
  regresses past the noise band. Otherwise it is reverted, or kept with the reason recorded here.
  A self-build wall change of about 5 % or more stops the phase and is reported; smaller changes are
  recorded and revisited in P12.
- **Gates.**
  - Units run their targeted tests: codegen lit tests for a pass, runtime unit tests for an
    allocator change, `elm-tests` for compiler Elm changes, and the E2E subset that covers the
    feature.
  - New CHECK-MLIR expectations for optimized-only shapes (templates with `callee`, bytes fusion)
    carry `-- CHECK-MODE: optimized`; dev mode turns those features off.
  - The full gate runs only on the user's explicit go, normally at the end of a phase group or of
    the plan.
  - `ECO_HEAP_VALIDATE` (build-validate) runs once, at the end of the plan. P6.3 is the one item
    that asks the user for an earlier validate run.

## Phase 0: baseline and harness

### P0.1 Report the mean and the run order

The benchmark program reports the median and fastest run only (`examples/benchmarks/src/Bench.elm`
around lines 537-633, JSON `medianMs`/`fastestMs`). When a collection lands in only some runs, the
median can leave it out entirely; that hid most of the JVM's GC cost in the report, and it will
equally hide native's whenever a change makes collections less frequent. The mean misses GC too when the whole timed
window fits in eden.

Change:
- Add `meanMs` and `timesMs` (the times **in run order**, so periodic collections are visible) to the
  JSON output, and a mean column to the text table.
- Carry `meanMs` through `run.mjs` into `results.json`, and add a `mean_ms` column in
  `local-dev/bench-history/bin/suite-to-csv.py`.
- For the GC-bound workloads, also record from the GC exit statistics the number of minor
  collections and their total pause, divided by warm-up plus timed runs. A mean is only trusted when
  at least a few minors fall inside the timed window; otherwise use more runs.

### P0.2 Fix the ja-roundtrip description

Each ja-roundtrip iteration does constant work: the encoded value is a Json.Auto view, and decoding
it at the same type returns its payload (report "ja-roundtrip" §1; `JsonAutoBench.elm:3-6`). Correct
the description at `Bench.elm:376`, which says "Json.Auto.encode the 20,000 rows ... size times". The
codec itself is already measured by `ja-encode-text` and `ja-decode-text` (`Bench.elm:377-379`).

### P0.3 Record the baseline

Build `examples/benchmarks` from this branch the way the suite history does (`run.mjs` builds with
`--optimize`; `ECO=/work/local-dev/bench-eco-wrap.sh`). Record once:

- **Suite, history settings:** `node run.mjs --skip-elm --skip-js --warmup 1 --runs 5`, into
  `local-dev/bench-history/suite/` as its README describes, so the run is comparable with the
  history.
- **Target set, its own settings:** warm-up 5, runs 25, one process per workload, mean and median:
  - the ten workloads above (string-slice-large also at size 26,000, given explicitly);
  - siblings: string-search-affix-flat, string-search-affix-utf8;
  - list workloads the list changes reach: list-short (the one with 4-32-element lists), list-map,
    list-filter, list-take-drop, list-append, list-reverse, list-foldr, list-map-cons,
    list-walk-map, list-walk-take;
  - string-callbacks, the other cb-* workloads, bytes-*, and ja-encode-text / ja-decode-text.
- **Fixed big-nursery baselines:** list-fold, dc-array-map-boxed and ctor-tokens again under
  `ECO_HEAP_CONFIG` with `nursery_block_count` = `nursery_max_block_count` = 1,024, so code changes
  (P4.1) can be judged apart from GC cost, and as the starting point of the separate nursery
  experiment (P10.1).
- **Process figures** for list-fold, dc-array-map-boxed and ctor-tokens (the GC-bound ones): peak
  RSS and CPU time (`/usr/bin/time`), and the GC exit statistics (minors, pause total, promoted
  bytes, majors).
- **Allocation volumes** per run for the ten workloads (GC statistics), for P11.
- **Self-build:** wall and peak RSS with `local-dev/bench-history/bin/selfbuild.sh`. The minor-pause
  p99 is not in `selfbuild.csv`: record it once from a separate `ECO_GC_PHASE_TIMERS=ON` build
  (CMakeLists.txt around line 166; it adds about 2 % GC time), untimed.

### P0.4 Re-confirm each cause on this branch

The report's causes were found on another branch's front end. Confirm each is still present here
before its phase starts. A cause that is gone is marked "not present" and its items are dropped.

| cause | how to confirm |
|---|---|
| bench MLIR is optimized mode | `eco.string.map` in cb-string-map-kernel's function carries `callee = @Char_toUpper_$_N`. The `examples/benchmarks/build/bench.mlir` from 2026-12-12 has no template `callee` at all and looks like a dev-mode build: do not use it. |
| Char kernels are not gc-leaf | the `Elm_Kernel_Char_toUpper` declaration in the optimized MLIR has no `eco.gc_leaf` |
| fasta's `pick` and levenshtein's `go` are rejected by EcoListCursor | P3.1 |
| chunk-view tails allocate | perf shows `eco_list_tail_hybrid`, `eco_alloc_with_roots`, `initHeaderForTagSlow` (`listTailOf`/`consChunkView` are inline and show under their callers); a uprobe count on `eco_list_tail_hybrid` gives views per run |
| List.range goes through the scratch stack | perf: `eco_scratch_push_scalar`, `eco_scratch_finish` |
| String.map pushes per character | perf: `eco_string_scratch_push_cp`, `eco_string_scratch_finish` |
| Bytes decode: helper calls and a `Just` per decode | perf, and the lowered MLIR of `CallbackShapes.benchBytesMapLambda` |
| dead `eco_intern_closure0` per `firstCode` call | uprobe count |
| rope affix walk is O(depth) | perf: time in `unitsEqualAt`'s callers (`forEachSegmentFrom` is inline) |
| what is left of the kernel allocation path | `perf annotate` of `eco_alloc_with_roots` in ja-roundtrip and fasta: it already inlines `allocateFast` (`RuntimeExports.cpp:255-290`); find what remains (`initHeaderForTagSlow`, `Allocator::wrap`) |
| no major GC in list-fold | GC exit statistics after 14 runs at 4.4 M; see P10.0 |

## Phase 1: correctness bug — `buildBalancedRope` builds a chain

`buildBalancedRope` (`runtime/src/allocator/StringOps.cpp`, around lines 585-624) merges the top two
stack entries while `rawSize(top) <= rawSize(next)`: it breaks when `top > next` (line 602). Equal
parts therefore merge as `((a b) c) d ...`, a left-deep chain. It is used by `StringOps::concat`
(around line 651) and `join` (around line 754) for results above `string_flatten_limit` (128 Ki
units, `AllocatorCommon.hpp` around line 130); shorter results are flattened.

Simply inverting the comparison is not enough. Ranking by size cannot guarantee balance: with
"merge while top ≥ next", strictly decreasing part sizes never merge, and the final loop then builds
a chain of height n − 1.

- **P1.1 Test first.** In `test/allocator/StringOpsTest.cpp`:
  - concatenate n parts (n = 64 and 1,000) whose total exceeds `string_flatten_limit` (or lower the
    limit in the test's heap config), with equal, increasing, decreasing, and alternating
    separator/item sizes;
  - assert that the result's height is at most ⌈log2 n⌉ + 1 plus the parts' own height, and that
    the content is unchanged.

  The equal-size case must fail today.
- **P1.2 Fix.** Merge on part count, not size: a binary counter on `leafCount` (merge while
  `leafCount(top) >= leafCount(next)`), or a recursive midpoint split. Either gives height ⌈log2 n⌉
  for every size distribution and keeps left-to-right order. Check the final merge loop (lines
  613-624) under the new rule.
- **Invariants:** HEAP_025 (rope form), HEAP_088 (a rope's hash composes from its children's;
  merging in a different shape composes the same value).
- **Payoff:** none on the ten workloads. It fixes depth for every large `concat`/`join`. P8.1's
  rebalancing uses the same balanced builder.

## Phase 2: GC-leaf facts for pure kernels

### P2.1 Make the Char case kernels gc-leaf

`Char.toUpper`/`toLower` on a Char compile to the `CharCase` intrinsic
(`compiler/src/Compiler/IR/Kernel/Intrinsics.elm` around lines 659-678). `StringSpan.charCase`
(`compiler/src/Compiler/GenerateMlir/StringSpan.elm` around lines 915-938) emits an inline ASCII
case and, for other code points, a call through `kernelCall` → `Ops.ecoCallNamed` →
`Context.registerKernelCall`. That function (`Context.elm` around lines 907-915) records the
declaration with `gcLeaf = False` without reading the facts table. Only `registerKernelInstance`
(around line 926) reads it. Facts.elm also has no Char rows.

So the wrapper `Char_toUpper_$_N` contains a call that is a GC statepoint, which LLVM cannot inline.
Three roots are spilled around the call, and SpanGCSafety re-derives the string cursor from the
leaf twice per character. Report: marking the declaration `eco.gc_leaf` by hand took
cb-string-map-kernel from 97 to 40 ms, and from 159 to 64 instructions per character ("
cb-string-map-kernel" §4.1).

Change:
1. **Rows.** Add a Char section to `compiler/src/Compiler/IR/Kernel/Facts.elm` for `fromCode`,
   `toCode`, `toLower`, `toUpper`, `toLocaleLower`, `toLocaleUpper`. Each row is
   `{ auditedPure | params = [ PBorrowed ], gcAlloc = GcNone, evidence = "..." }`, as the Bitmap
   rows are. `auditedPure` alone keeps `gcAlloc = GcUnbounded`, which is not gc-leaf. The evidence
   cites `elm-kernel-cpp/src/core/CharExports.cpp`, `Char.cpp` and
   `runtime/src/allocator/CaseMap.hpp`. The review confirmed all six take and return scalars, look
   up static tables, never allocate, never call back, and are total (`fromCode` maps invalid code
   points to U+FFFD). No `_Char` suffix rule applies: these names have no ABI suffix.
2. **Lookup at the call.** Make `registerKernelCall` (or `StringSpan.kernelCall` for `Elm_Kernel_*`
   and `Eco_Kernel_*` symbols) take `gcLeaf` from `KernelFacts.lookupSymbol ... |>
   gcLeafEligible`. That also covers every other kernel registered this way that has a gc-leaf row.

`toCode` and `fromCode` are intrinsics too (`CharToInt`/`CharFromInt`); their rows matter only where
they are used as function values.

Tests:
- In `compiler/tests/Compiler/IR/Kernel/FactsTest.elm`: `gcLeafEligible` holds for the six names.
  `FactsValidation.elm` must still pass.
- A codegen test (optimized mode) that a program using `Char.toUpper` on a non-literal declares
  `Elm_Kernel_Char_toUpper` with `eco.gc_leaf`.

Invariants: CGEN_072 (the wrapper becomes gc-leaf only through GC-free propagation), the facts
module's audit rules (evidence with a `.cpp:`/`.hpp:` anchor).

Payoff: cb-string-map-kernel 97 → about 40 ms, and any `String.map`/`filter`/`any`/`all` whose
callback uses a Char kernel.

### P2.2 Census of kernels that should be gc-leaf

Change:
- Script a list of every `Elm_Kernel_*`/`Eco_Kernel_*` declaration in the optimized bench and
  self-build MLIR without `eco.gc_leaf`, with its signature, and whether it has a facts row. Two
  groups matter:
  - declarations that have a gc-leaf row but were registered through `registerKernelCall` (fixed by
    P2.1 step 2);
  - kernels with no row whose C++ takes and returns only scalars or borrowed values.

  Most scalar Basics and Bitwise operations are intrinsics and appear as declarations only where
  used as function values.
- Audit each candidate's C++ body and add or edit its row:
  - A row is keyed without the `_Int`/`_Float`/`_Char` suffix, so a scalar variant shares its boxed
    root's row (this is why `Basics.add` is `GcFixed 1`). Audit every variant under a key.
  - Existing unaudited rows (for example `modBy`/`idiv`/`remainderBy`) are edited, not duplicated:
    the table check rejects duplicate keys. The `modBy` row's text says the kernel throws on 0; it
    now returns 0, so correct it.
  - A kernel that can crash is `Throws`, not `auditedPure`.
- Record the census in this plan.

Facts drive gc-leaf marking, `droppable`/`hoistable` and the inliner's cost class, so this is a
codegen change: gate it like one (codegen tests, E2E, suite).

## Phase 3: list traversal without allocation (fasta, levenshtein)

Chunked lists are the default (HEAP_037). A user-written walk (`x :: rest -> ... go rest`) over a
chunk chain calls `eco_list_tail_hybrid` (`RuntimeExports.cpp:4926`) → `listTailOf`
(`HeapHelpers.hpp` around lines 668-686) → `consChunkView` (around lines 646-660) for each tail. That
allocates a 32-byte view through the out-of-line allocation path; CGEN_070 records "tail on a chunk
view is an allocation site".

`EcoListCursor` (`runtime/src/codegen/Passes/EcoListCursor.cpp`) turns such walks into
allocation-free `(node, idx)` cursors. It already supports several walked arguments per loop, and it
already rewrites primitive head reads of walked lists (`eco_cons_head_*`) into inline markers. It
rejects:

- **fasta:** `Fasta.pick` (`Fasta.elm` around lines 97-109) uses the tail twice, once in the
  `[ (c, _) ]` lookahead and once in the recursion. `walkStep` (around lines 242-282) requires one
  use (the check at line 254). The tail is also projected twice and the two projections are not
  merged, so each node allocates two views. Report: 16.36 M views per run, 98.9 % of runtime
  allocations.
- **levenshtein:** the `go` loop builds `eco.construct.tuple2 %bs, %prev` for its `case (bs, prev)`.
  `EcoFoldProject` forwards the projections, but the construct stays because nothing erases dead
  ops before lowering (report line 2482), and its stores of the two lists are uses the cursor pass
  cannot accept. P3.1 confirms this.

Report evidence:
- fasta: 249 → 176 ms with the tail taken once (source-level), and 93 ms with a plain-cons table.
  The 93 ms needed both a table built by `::` and chunks off at run time.
- levenshtein: 163 → 112 ms with plain-cons `prev`, and 68 ms with plain-cons `b` too.

Invariants for the whole phase:
- HEAP_037 (hybrid chunk spines);
- HEAP_039 (chunk boundaries are not list identity);
- CGEN_021 (list destructuring ops), CGEN_070 (chunk-aware lowering);
- SPAN_015 (list templates);
- REP_AGG_001/002 and CGEN_025 (P3.3).

No invariant describes EcoListCursor's cursors. Add one at the end of the phase: what a cursor is,
its normalisation (an index above 0 only inside a chunk, below the run length), and its GC safety
(the node is a relocated SSA value, the index an integer).

### P3.1 Diagnose

`ECO_LIST_CURSOR_DEBUG` prints module-wide counters and a histogram of rejected-use operations; it
does not name functions (`EcoListCursor.cpp` around lines 214-227). Either lower a small module
containing only `Fasta.pick` and Levenshtein's `go`, or extend the debug print to name the enclosing
function. Record, for each loop, the rejected uses and their owning operations, here, before P3.2-P3.4
are implemented. Also confirm that levenshtein's tuple is defined directly in the loop body, not
reached through an `eco.case`/`scf` result or a block argument.

### P3.2 Merge duplicate list projections

Two `eco.project.list_tail` (or `list_head`) ops on one SSA value, the first dominating the second,
are merged into the first.

- **Why it is not done today.** The ops are `[Pure]` (`Ops.td` around lines 742 and 765), but MLIR
  CSE is off: it is unsound here because Elm observes object identity through NaN
  (`EcoPipeline.cpp` around lines 110-122).
- **Why this merge is sound.** For a Cons cell, two tail projections already return the same stored
  word. Merging makes chunk views behave the way cells already do, which is what HEAP_039 requires.
  It is not true that a view's identity is unobservable: `==` takes word equality as True
  (CGEN_076 arm 1), so two separately projected views of a NaN-holding list compare differently
  from one. Merging removes that difference rather than creating one.
- **Where.** In the M4 slot, next to `EcoFoldProject` (`EcoPipeline.cpp` around line 150), on
  `eco.project.list_tail`/`list_head`. Check after lowering that EcoListCursor sees one tail marker.
- **Gate.** `EcoFoldProject`'s list folds are off by default because they change the loop shapes
  EcoListCursor matches (`EcoOps.cpp` around line 1283). The `ECO_LIST_CURSOR_DEBUG` count of
  rewritten loops for the bench and the self-build must not drop.
- **Test:** a codegen lit test with two tail projections of one value: one after the pass.
- **Payoff:** fasta 249 → about 176 ms.

### P3.3 Erase dead pure ops after the fold

Add an erase of trivially dead `Pure` ops (no uses, no side effects) after `EcoFoldProject` and
after `EcoSpanTemplate`, before `EcoToLLVM`. Nothing does this today (`EcoPipeline.cpp`), so:
- levenshtein's folded `eco.construct.tuple2` stays and is lowered to a 24 B bump plus stores per
  iteration (report estimate 7-9 ms), and is a use the cursor pass rejects;
- the zero-capture `eco.papCreate` that string templates keep as their `$callback` operand stays
  after the template expands (`EcoStringOps.td` around lines 272-281; `EcoSpanTemplate.cpp` around
  lines 118-122 erases only the template op). It then lowers to a call of `eco_intern_closure0`, a
  statepoint (P6.1).

Erasing a dead Pure op is not CSE and is not affected by the NaN identity problem.

Test: codegen lit tests for a dead folded tuple and for a dead pap after a `String.foldl` template
with a static callee.

Payoff: levenshtein 7-9 ms plus whatever it unblocks in P3.4; string-slice-large and ja-roundtrip
via P6.1.

### P3.4 EcoListCursor accepts a lookahead

Extend `walkStep` so a stepped tail may have extra uses that are tag tests (nil/cons) or head reads
of that tail, and, if P3.1 shows it is needed, a second step for a two-element lookahead.

Express each lookahead as a cursor operation on the current position: `cur_tag`/`cur*` applied to
`(step_node, step_idx)` of the current `(node, idx)`, applied twice for a two-step lookahead. Do not
form `(node, idx + 1)` directly: a cursor's index must stay normalised (above 0 only inside a chunk,
below its run; `EcoBackend.cpp` around lines 2256-2257), and `cur_tag` tests only the
embedded-constant bit.

Tests: codegen lit tests for `[ x ] -> ...; x :: rest -> ...` over a chunked list, including a
lookahead that crosses a chunk boundary and one that reaches the end of a chain; the list E2E tests.

Payoff: fasta toward the 93 ms of the plain-cons proxy (no view allocation). Levenshtein most of the
way to 68 ms, if P3.1 shows its loop is rejected only for the reasons P3.3 and P3.4 remove.

### P3.5 Inline primitive head reads outside cursor loops

Outside loops that EcoListCursor rewrites, `ListHeadOpLowering` (`EcoToLLVMHeap.cpp` around lines
488-529) lowers a primitive-element head read to a call (`eco_cons_head_i64` and similar). Report:
about 2 calls and 45 instructions per levenshtein cell, 10-14 ms (estimate).

Do not emit inline IR in `ListHeadOpLowering` directly: EcoListCursor recognises primitive head
reads by those callee names (`curMarkerFor`, `EcoListCursor.cpp` around lines 94-101, 397). Instead,
add `__eco_list_head_{i64,f64,char}_inline` markers. Teach `curMarkerFor` and `EcoMarkerFacts.h`
about them, and expand them in EcoBackend with the Cons fast path (`load [p + 8]`; primitive heads
are stored unboxed, HEAP_046) and the call on other shapes. The fast path keeps the HEAP_030
forwarding check on the header. HEAP_046's G1 validate abort stays on the slow path only.

Also remove the tag re-tests the report found inside the head and tail helpers after a `case` has
already established that the value is a list node (report "levenshtein" §6 item 4), where the
markers make that visible.

Test: a codegen lit test that the Cons path has no call, and that EcoListCursor still rewrites a
walked primitive list.

### P3.6 Chunking policy for short lists

The minimum chunk size is 4, written in many places:
- runtime: `ListOps.cpp:39`, `HeapHelpers.hpp` around lines 1139, 1172 and 1234,
  `RuntimeExports.cpp` around lines 5410 and 5451;
- compiled templates: `EcoSpanTemplate.cpp` around lines 1087, 1143-1150, 1260-1261 and 1707 (the
  inline `List.reverse` template's own `c < 4`, which builds fasta's table and levenshtein's
  `prev`).

A 4- or 15-element lookup table gains nothing from being a chunk, and every walk that P3.4 does not
cover pays for one view per step.

Change, after P3.4, on what remains:
- Make the minimum one named constant shared by the runtime and the templates (a header both
  include, or one constant per side with a check that they agree).
- Measure thresholds 4, 16 and 32, and the report's alternative of building primitive-element short
  lists as cons cells. Decide on list-short and list-map, and on the self-build's minor-GC time and
  RSS, which were the basis of HEAP_037's default-on verdict. Keep the smallest change that removes
  the short-list cost without losing on those.

The report's claim that the reverse template chunks even with `eco_g_list_chunks` off is not a
production bug. The template is emitted only with `list.chunks` on (SPAN_015), and such programs
always enable the flag at `@main` (CGEN_070). The report reached that state by byte-patching the
binary. If HEAP_039 says chunk production is controlled "solely" by the flag, amend it to say the
compile-time attribute and the flag together.

### P3.7 Remaining views after P7

After P7, count `consChunkView` allocations left in fasta and levenshtein. The allocation census
counts only out-of-line allocations, and P7 makes them inline, so count with a uprobe on
`eco_list_tail_hybrid` (or a census hook kept in the fast path).

## Phase 4: inline builders

### P4.1 The list scratch stack

`EcoListTemplate` Phase 1 rewrites cons-accumulator loops, including `List.range`'s, to push each
element onto the list scratch stack and build the list in `eco_scratch_finish`. The scratch is two
parallel vectors, `bits` (u64) and `kinds` (u8) (`RuntimeExports.cpp` around lines 5315-5348);
`eco_scratch_mark` returns an index (5373-5375), and `eco_scratch_push_scalar` does two `push_back`s
(5383-5387). `eco_scratch_finish` then calls `ListChainWriter::put` per element, or, when the list is
too big for a chain, `alloc::cons` → `eco_alloc_with_roots` per cell.

Report ("list-fold" §2-§4): about 100+ instructions and 3-6 calls per element, against 15
instructions and no call for eco's own inline cons loop; the scratch root scanner also runs over all
pending entries at every minor GC. Measured with the template bypassed (the prepend hidden in a
one-op function): list-fold 157 → 123 ms on the default heap, and 45 → 28 ms with a 1,024-block
nursery. ctor-tokens spends about 7.5 ms in `List.range`; ja-roundtrip about 5 ns per iteration.

Options, measured in this order:
1. **Bypass.** Do not rewrite a cons loop when the template gains nothing. The clear case is
   `List.range`-style loops whose result is too large for `chunkChainFits` (which compares with a
   quarter of `nurseryCapacityBytes()`, `HeapHelpers.hpp` around lines 907-912): those fall back to
   cons cells anyway, through the slower path. Since the length is often known only at run time,
   this may need a run-time choice in the generated code.
2. **Inline push.** Replace the vectors with a thread-local record `{bits, kinds, top, limit}`.
   `eco_scratch_mark` returns it; the loop keeps the pointers in SSA values, stores both arrays
   inline and checks the capacity, with a slow-path call that grows the buffer.
   - Publish `top` before, and reload the base, top and limit after, every call in the loop body
     that is not gc-leaf. A callback can contain a nested accumulation (HEAP_040), which may grow
     and reallocate the buffer, so pointers held across it would dangle. A gc-leaf callee never
     contains one (CGEN_072(a) treats a finish as poison).
   - The root scanner reads the published `top`.
   - Boxed stores go through the slot-cast barrier (REP_LLVM_001).
3. **Inline finish.** Inline `put` into the finish loop: one element kind per loop, which the pass
   knows. Build the cons fallback in batches of at most 4 KiB per nursery reservation (HEAP_041
   allows at most 4,096 bytes; HEAP_087), re-reading the entries after each batch, because a single
   reservation cannot cover a list larger than eden.
4. **Direct chunk fill for `List.range`.** Its length is known before the loop; allocate the chain
   once and fill it. Only if 1-3 leave a measurable gap.

Decide on list-fold (default heap and the fixed 1,024-block baseline), ctor-tokens, list-map and
list-short.

Tests:
- the EcoListTemplate codegen tests, with CHECK lines updated;
- a codegen test that the fast-path push has no call;
- a GC stress test that pushes boxed entries across several minors, with a nested accumulation in a
  callback that grows the buffer.

Invariants:
- HEAP_040: amend it if the entry format or the push changes; its reference to CGEN_078 is stale;
- HEAP_038 (nursery-born backings);
- CGEN_071(b), CGEN_072, SPAN_015 (CGEN_078 is superseded by SPAN_015);
- REP_LLVM_001.

Payoff: list-fold about 157 → 123 ms on the default heap (45 → 28 ms on the big-nursery baseline);
ctor-tokens about −7 ms; ja-roundtrip about −5 ns per iteration.

### P4.2 The String builder

`EcoSpanTemplate` (around lines 326-385) builds `String.map`/`filter` results by calling
`eco_string_scratch_push_cp` (`RuntimeExports.cpp:5250`) per character: a thread-local
`std::vector<u16>::push_back` of about 36 instructions. `eco_string_scratch_finish` (line 5266) ORs
the units together to choose the form, then narrows into the result with a loop that reloads the
vector's begin and end per byte (`u8*` stores alias them) and asserts per element. Report: 2.0
ns/char against 0.37 for direct byte stores.

Change:
1. **Inline push**, under the same publish-and-reload rule as P4.1 (string accumulations nest too,
   SPAN_012).
2. **Pre-size from the input.** For `map` over an input of n units, reserve n units; the check then
   fires only if a callback returns a surrogate pair. For `filter`, n is an upper bound.
3. **Byte output when the input is all-ASCII UTF-8 (SPAN_009).** Push bytes while every code point
   is below 0x80, and widen to units on the first one that is not. `finish` then copies the bytes
   once into a `Tag_StringUtf8Leaf` (or the large form), with no OR pass or narrowing.
4. **Fix `finish`'s narrowing loop** regardless: hoist `data()` and `size()`, keep one bounds
   assertion before the loop instead of one per element, and let it vectorise.

Tests: String E2E tests for map/filter over ASCII, non-ASCII and astral input, a callback that
widens mid-string, and a callback that runs a nested `String.map`; a codegen check that the fast
path has no call.

Invariants: SPAN_009, SPAN_012 (amend it if step 3 adds a byte scratch), HEAP_025, HEAP_088 (the
result's hash slot).

Payoff: cb-string-map-kernel 40 → about 15-20 ms after P2 (report estimate).

## Phase 5: Bytes decoding (cb-bytes-map-lambda)

The fused decoder is already inline: no closures, no indirect calls. Per round, what remains is:
- four calls to `elm_bytebuffer_data`/`elm_bytebuffer_len`, two per decode (declared at
  `SpanToLLVM.cpp:235-236` without gc-leaf, so they are statepoints, report "cb-bytes-map-lambda"
  §2.3);
- a heap `Just` per decode (`emitJustResultWithVar`, `BytesFusion/Emit.elm` around lines 2203-2232),
  tag-tested by `withDefault` right after the `scf.if` join.

Report: 188 instructions and 34.6 cycles per round.

### P5.0 Declare the Bytes helpers gc-leaf

Check that `elm_bytebuffer_data`/`_len` never allocate (`ElmBytesRuntime.cpp` around lines 37-69)
and declare them gc-leaf, like `eco_utf8_strings_enabled` (`SpanToLLVM.cpp:286`). That removes the
spills around them and lets the surrounding code be gc-leaf. Measure before P5.1.

### P5.1 Inline ByteBuffer cursor fast path

Lower the data and length of a plain `Tag_ByteBuffer` inline: the data pointer is at `+8` and the
size is in the header (`Heap.hpp` around lines 1132-1135). Keep the call for the slice and large
forms.

- The empty Bytes is an embedded constant (HEAP_071): test the constant bit first.
- Derive the data pointer through a marker and the `__eco_hptr_to_raw` barrier, expanded after
  RS4GC, as `__eco_string_data_inline` is for strings (SPAN_009). Without that, LLVM can move or
  merge the raw pointer across statepoints before RS4GC runs.
- The header test keeps the HEAP_030 forwarding check.

Invariants: BFOPS_004/025/028/039, SPAN_009, REP_LLVM_001, HEAP_030, HEAP_071.

Tests: a codegen lit test; bytes E2E tests over all buffer forms, including the empty Bytes.

Payoff (with P5.2): report estimate 55 → 15-20 ms. The helper calls are 70 % of cycles once the
`Just` is gone.

### P5.2 Case of a known constructor through `scf.if` joins

Extend `EcoFoldProject` so that, when every branch of an `scf.if`/`scf.index_switch` yields an
`eco.construct.custom` or an `eco.constant`, and the joined value's only uses are `eco.get_tag`,
`eco.project.custom` or `eco.case`, those uses are sunk into the branches and their results yielded.
The construct then dies (P3.3 erases it).

- Each sunk use is folded against its own branch's constructor. Never emit `project.custom` on a
  branch whose constructor does not have that field (such as `Nothing`). For a value that a branch
  never uses, yield an embedded constant, never `undef` of `!eco.value`, which the GC would trace.
- Do not sink a region that contains a GC point into an open span-builder stretch (HEAP_034 N6).
- `nullableMaybe` is on by default (MONO_033), and `taggedUnions` may give other types a tagged
  word. Match what the IR has at that point: for an unboxed payload the fused decoder emits
  `eco.construct.custom "Just"` (`Emit.elm` around lines 2213-2221).
- Runs in the M4 slot, after EcoControlFlowToSCF.

Invariants: CGEN_029, MONO_033, HEAP_034.

Tests: codegen lit tests (both constructors, a dead arm, a sunk `eco.case`); bytes-decode E2E tests.

Payoff: measured 82 → 55 ms. General: any `Maybe` or result built in a branch and matched right
after the join.

### P5.3 Drop the dead CAF call between the two decodes

After DCE the decoder CAF (`Bytes_Decode_unsignedInt8`) is still called, with its result unused. As a
statepoint it separates the round's two decodes, so their cursor derivations cannot be merged.
Remove a call to a CAF whose value is unused when the CAF body cannot log or crash (no `Debug`
calls); otherwise dropping it would move `Debug.log` output or a crash. Confirm that nothing reads
`__eco_caf$` directly. The cursor ops are emitted around `Emit.elm` lines 280-290, 375 and 788-809.

Then check that the second decode reuses the first's data pointer. Payoff: a few ms. The report's
variant B, which merged the cursors without removing the call, was slower; this comes after P5.1.

## Phase 6: codegen leftovers

### P6.1 Dead zero-capture closure interning

`firstCode` (string-slice-large) and the ja-roundtrip loop call `eco_intern_closure0` on every call,
for a pap whose result is never used. Report: 11 % of string-slice-large's samples, about 3 ns per
ja-roundtrip iteration.

`eco.papCreate` is already `[Pure]` (`Ops.td` around lines 1091-1093). The pap survives because the
string templates keep it as an operand until they expand, and no dead-op erasure runs afterwards.
P3.3's erasure fixes it. If a pap is still left after P3.3, find what uses it.

Emitting capture-free closures as static constant objects is not an option: an HPointer must be an
address below 2^43 (HEAP_008), and `.data` or JIT memory is not.

Test: covered by P3.3's lit test; a uprobe count of `eco_intern_closure0` in string-slice-large
drops to zero per slice.

### P6.2 Inline `eco_utf8_strings_enabled`

`eco.string.utf8_enabled` lowers to a gc-leaf call of a getter (`SpanToLLVM.cpp:286, 2407`) that
returns `Allocator::instance().getConfig().utf8_strings_enabled` (`RuntimeExports.cpp` around lines
5125-5127). It is called twice per slice in string-slice-large.

Add an exported byte, written at every config adoption (initialisation, reset, and wherever tests
change the config: `Utf8StringTest.cpp`, `KernelExportsTest.cpp`), and lower the op to a plain load
of it. No `!invariant.load`: the value can change within one process under the in-process test
harnesses.

Payoff: about 3-4 % of string-slice-large.

### P6.3 Remove forwarding checks from compiled code

Decided 2026-12-14: compiled code no longer checks for forwarded objects.

Generated code checks the header for `Tag_Forward` (`0x1b`) on every inline heap read: string data
derivation, `get_tag`, projections, span template entry. string-slice-large runs 15 such checks per
slice (about 65 instructions); cb-string-map-kernel runs 4 per character (two derivations, each
checking the leaf and its backing).

HEAP_030 (enforced) requires the check because mutator-visible forwards occur during old-generation
incremental compaction (`garbage-collector.md` around line 52). That compaction is test-only today
(HEAP_040's caveat: it has no production caller). The emitters are the `__eco_resolve_fwd` markers
in `EcoToLLVMHeap.cpp` and `SpanToLLVM.cpp`, expanded by `expandInlineDerefs` and
`expandGetTagMarkers` in `EcoBackend.cpp`.

Change:
1. **Expansion.** Expand the markers to a plain use of the HPointer word as the object address
   (HEAP_028), with no header test, in every expansion: inline derefs, `get_tag`, string and span
   data derivation, closure base. Keep a temporary switch that restores the check, like the existing
   `ECO_INLINE_DEREF_EXT` escape, for bisecting a failure during this plan; remove it at P12.
2. **Validate build.** The validate build keeps a check at the same sites that traps if it ever sees
   a forward, so a violation is caught there rather than read as garbage.
3. **Compaction.** Old-generation compaction while mutator code can run becomes illegal: make any
   production path into it a hard abort, and keep the existing compaction tests (which drive it
   without compiled code) as they are.
4. **Runtime C++.** Runtime functions the GC itself calls keep their checks (`resolveFast`); this
   item changes compiled code only.
5. **Invariants and docs.** Amend HEAP_030 (compiled code no longer handles `Tag_Forward`, and
   why), HEAP_006 (drop "HEAP_030 remains an exception") and `garbage-collector.md` (around lines 52
   and 116); update the codegen tests that pin the forward arm.
6. **Validate run.** Ask the user for a validate run at the end of this item, rather than at P12,
   since the validate build is the only detector of a missed case.

Invariants: HEAP_006, HEAP_028, HEAP_030, HEAP_040, HEAP_067, HEAP_069/070, FORBID_HEAP_004. Read
`test/tla/README.md` first.

Payoff: string-slice-large about 10-15 % (estimate), cb-string-map-kernel a part of the per-character
derivation cost, and smaller gains wherever strings and lists are read.

### P6.4 Builder and map-loop polish (ctor-tokens, list-fold, dc-array-map-boxed)

These are AOT cleanups the reports saw:
- **ctor-tokens map loop (report §6 item 4, about 1-3 ms):**
  - `tokenFor` is called, not inlined, with about 20 spill moves around it; `score` is not inlined
    either;
  - the allocation pointer is re-read and stored back through thread-local storage per cell: keep
    it in a register between GC points;
  - the forwarding checks of the input chunk and the output backing run per element: once per chunk
    is enough (removed by P6.3).
- **ctor-tokens constant list:** `[Word "a", Gap]` in the `Group` case is a compile-time constant but
  is built anew on every call (report line 4341). Check why constant hoisting (`constThunks`,
  CGEN_082) does not cover it, and hoist it if it can be.
- **list-fold fold loop:** the chunk view's backing, offset and length loads could be hoisted out of
  the per-element path (report "list-fold" §6 item 5; the fold is already at parity, small payoff).
- **dc-array-map-boxed:** a builder-length store per element and `eco_array_builder_alloc` not
  inlined. The report measured no visible cost (the loop is memory-bound); do it only if it is
  measurable after P10.

Do this after P10, on what remains. Invariants: HEAP_034, HEAP_041, SPAN_002/003.

### P6.5 Cursor re-derivation into large-object bodies (low priority)

`SpanGCSafety` re-derives a string or bytes cursor after every GC point. Large-object bodies are
never copied (HEAP_026), so for them the re-derivation is not needed. But the buffer's header must
stay live across every GC point the cursor crosses, or HEAP_026 frees a nursery-owned body at that
minor and the cursor dangles. Whether an object is large is known only at run time, so the saving
would need a run-time branch.

After P2 this no longer affects cb-string-map-kernel. Do it only if string-callbacks (a callback that
really collects) shows a measurable cost. Invariants: BFOPS_039, HEAP_026, SPAN_002.

## Phase 7: allocation inside the C++ runtime and kernels

Compiled Elm allocates with an inline bump (HEAP_034). The C++ runtime and kernels go through
`eco_alloc_with_roots`. That already inlines `allocateFast` and roots only on its slow path
(`RuntimeExports.cpp` around lines 255-290), but then:
- `initHeaderForTag` has one inline case, `Tag_StringUtf8Leaf` (`ThreadLocalHeap.hpp` around lines
  133-140); every other tag goes to `initHeaderForTagSlow` (`ThreadLocalHeap.cpp:112`);
- `Allocator::wrap` is out of line, with assertions (`Allocator.cpp` around line 1187).

The hot users are `consChunkView`, `makeOk` (`elm-kernel-cpp/src/json/JsonExports.cpp` around line
113), `makeView` (`runtime/src/allocator/JsonMapping.cpp` around lines 83-88), the Dynamic objects
(`experimental-kernel-cpp/src/eco-experimental/Dynamic/DynamicExports.cpp`), and the cons fallback
of `eco_scratch_finish`.

Change (after the P0.4 row on what is left):
- Add inline `initHeaderForTag` fast cases for ConsChunk, Custom, Tuple2/3 and Record, plus the
  Json.Auto view and Dynamic tags.
- Inline `wrap` (keep its assertions in the validate build).
- Give C++ callers that know the tag and size at compile time a header-inline entry that uses
  them.

Keep everything the slow path maintains:
- the per-kind `GC_STATS_TLH_RECORD_ALLOC` counters;
- the extension words of wide Customs and Records (HEAP_019/077, `initWideHeader`);
- builder bits;
- sizes at or above the large-object threshold, and old-generation allocations, go to the slow
  path (HEAP_062, HEAP_079).

Tests: runtime allocation unit tests; the GC stress tier.

Invariants: HEAP_011, HEAP_019/077, HEAP_034, HEAP_041, HEAP_062, HEAP_079, HEAP_087.

Payoff: ja-roundtrip about 5-8 ns per kernel allocation (the report measured about 300 instructions,
16.5 % of the iteration, for its three allocations); every remaining chunk view.

## Phase 8: strings

### P8.1 Rope affix tests independent of depth

In string-search-affix-rope, `acc ++ chunk` builds a left-deep rope about 252 nodes deep. Nothing
limits rope height: `ROPE_MAX_HEIGHT` is documented as having no effect (`AllocatorCommon.hpp`
around line 148), and the stored height saturates at `kRopeHeightMax` = 63 (`Heap.hpp` around line
1188), which HEAP_088 and `Heap.hpp` (around lines 554-556) say nothing decides on.

Each `startsWith`/`endsWith` walks the rope through `unitsEqualAt` → `forEachSegmentFrom`
(`StringOps.hpp` around lines 1006-1093 and 1214). It descends only into children that overlap the
range, but with an explicit stack, and it resolves both children and reads both headers at every
level (around lines 1083-1089). Report: 1,020 steps per round, 72 % of samples.

Decided 2026-12-14: try the cached flat copy as well as the in-place options, benchmark them, and
compare. Three variants:

- **A. Cheaper descent (in place).** A stack-free descent to the starting offset (`node = off <
  left.len ? left : right`), resolving only the child taken. It cuts the constant per level; it stays
  O(depth). Report estimate: the walk falls to about 20 ms; with the roughly 41 ms of other
  per-round work, the workload goes to about 61 ms.
- **B. Bounded height (in place).** Make `makeRope` height-balanced: when the two sides' heights
  differ by more than one, join down the taller side's spine to the other's height and rotate on the
  way back (AVL-style concatenation). That costs O(|h(a) − h(b)|) new nodes per concatenation, so
  appending one leaf at a time stays O(log n) per append. Rebuilding the whole rope whenever a height
  bound is crossed would not work: on an append chain the bound is crossed again after about log n
  appends, which makes repeated appends quadratic.
  - `buildBalancedRope` keeps a non-rebalancing internal constructor (it calls `makeRope` today).
  - `makeRope` allocates, so rotations add GC points inside it: callers must hold no raw pointers
    across it, and its own intermediate nodes must be rooted.
  - Each new node's hash slot is composed from its children's hashes or left empty, as HEAP_088
    requires.
  - The stored height must be exact where the balance decision reads it (AVL ropes stay far below 63
    levels in practice; the saturation must not break the rule).
  - Amend HEAP_025, HEAP_088 and the `Heap.hpp` comment: height now decides something.

  The affix seek is then about 20 levels: report estimate about 41 ms for the workload, with A.
- **C. Cached flat copy (not in place).** Use the M1 flat-haystack cache (`StringOps.cpp` around
  lines 957-1001) for affix tests on a rope, as `indexes`/`split` already do and the JVM backend did.
  - Today `contains` only reads the cache (`cachedFlatHaystack`, allocation-free), and
    `indexes`/`split` fill it on the second consecutive search of the same rope (`searchHaystack`).
    The cache is a thread-local side table with a byte budget (`kFlatCacheBudget`,
    `RuntimeExports.cpp` around lines 4984-5100, 16 MiB) for ropes of 4 Ki to 8 Mi units; nothing is written
    into the rope, so Elm values stay immutable.
  - **C1 (read only):** affix tests use the cached copy when one exists, as `contains` does. They
    allocate nothing and stay gc-leaf, but nothing fills the cache in this workload, so on its own
    C1 changes nothing here. Measure it anyway: it is free where another search has filled the
    cache.
  - **C2 (fill):** affix tests fill the cache on the second consecutive test of the same rope, as
    `searchHaystack` does. `startsWith`/`endsWith` then allocate, so they are GC points. Their facts
    rows (`Facts.elm` around lines 816-829) are `gcAlloc = GcNone` today and must become allocating,
    which removes gc-leaf from every call site of `String.startsWith`/`endsWith`, including those on
    flat strings. The kernel must root its arguments across the copy, as `searchHaystack` does.
  - Memory: a flat copy is the rope's full length (2 MiB for this workload's 1 Mi-unit haystack in
    UTF-16), bounded by the cache budget.
  - Report estimate for C2: about 41 ms (the compare becomes O(1); the per-round work remains).

Benchmark and compare, each variant built and measured once against the P0.3 baseline: A, B, A + B,
C1, C2, and A + C2.

Workloads:
- string-search-affix-rope, -flat and -utf8;
- the other string-search-* workloads, string-html-scan, string-slice-walk and
  string-rope-thrash-* (rope reads and the cache's eviction);
- string-append, string-concat and string-join (B's cost on concatenation);
- the workloads that call `startsWith`/`endsWith` on flat strings (lexer, csv-*, word-freq; find
  them by grep), for C2's loss of gc-leaf;
- the self-build wall: the compiler builds many strings with `++`, so B's rotations are on its path.

Record time (mean), peak RSS and, for C2, the instructions per call on flat strings.

Decision rule: keep the variant with the lowest affix-rope mean whose cost elsewhere stays inside the
noise band and whose self-build wall change is under 1 %. If two are within noise of each other on
affix-rope, prefer the in-place one (A or A + B). Record the comparison table in this plan.

Tests (runtime unit tests and E2E), for whichever variants are kept:
- affix tests on deep left- and right-leaning ropes built by repeated `++`;
- for B: the height after n appends is O(log n), the number of nodes allocated for n appends is
  O(n log n) at most, and content, hash and equality are unchanged;
- for C: results with the cache full, empty, evicted between calls, and across a heap reset.

Invariants: HEAP_025, HEAP_088; for C2 also the facts audit rules (rows must match the kernel body).

Payoff: string-search-affix-rope 148 → about 61 ms (A), about 41 ms (A + B or C2). The ≤ 50 target
needs B or C2.

**Measured 2026-12-14** (benchmarks/native-perf-loop.md, stats-native-perf/P8.1*; one run each, target means in ms,
band ±5 %; each B/C variant on top of the kept A, so against A's tree):

| variant | affix-rope | affix-rope RSS MiB | string-append | other | self-build median (mean), s |
|---|---|---|---|---|---|
| none (P7) | 145 | 287 | 75 | | |
| A | 95 | 287 | 75 | flat | 57.03 (57.31) |
| A + B (copied spine path for short appends) | 35 | 288 | **185** | | not run |
| A + B2 (B with an O(1) tail leaf, below) | 34.5 | 288 | 76.5 | concat/join flat | 57.87 (57.76) |
| A + C1 | 96 | 287 | | flat | |
| **A + C1 + C2** | **28.6** | 327 | | ki-starts-with flat | 56.93 (57.46) |
| A + B2 + C1 + C2 | 29.4 | 327 | 77.6 | | |

B as written above made string-append 2.5 times slower: with balanced ropes the last leaf is no longer the top
node's right child, so short appends either made one tiny leaf each or (as measured) copied the spine down to it,
about 15 rope nodes with a hash compose each. B2 keeps every node balanced except the top one, whose child may be a
tail (or head) leaf that short appends grow in place in O(1); a short piece that does not fit joins the old tail
into the body (AVL) and becomes the tail. B2's self-build is +0.8 % by mean, inside the runs' spread (1.2-1.8 s).

Kept: **A + C1 + C2** (lowest affix-rope, self-build −0.2 %). The C2 self-build candidate was compiled by the
bootstrapped `eco`, whose own Facts still mark the affix kernels gc-leaf, so the bootstrap owes the full check.
Costs: affix-rope peak RSS +40 MiB (flat copies, the cache's 16 MiB budget plus evicted copies not yet
collected); the affix kernels are no longer gc-leaf. B2 is in stats-native-perf/pending/P8.1B2 should deep `++` ropes
matter elsewhere (it gives every rope operation O(log n) depth).

### P8.2 Shared one-unit strings

`String.left 1`, a one-unit `slice` and `fromChar` on an ASCII char allocate a new 16 B string and
copy one byte. The compiled path is `eco.span.alloc small_u8` (EcoSpanTemplate/SpanToLLVM); the
kernels have their own.

Add a table of 128 one-unit strings, returned when the result is one ASCII unit:
- in `PermanentSpace`, not as static objects (HPointers must be below 2^43, HEAP_008), with the
  fallback used when `ECO_CAF_PERMANENT=0` (`RuntimeExports.cpp` around lines 782-797);
- rebuilt per heap generation, like the intern table's `syncEpoch` (around lines 741-751), following
  HEAP_033's per-thread discipline;
- one UTF-8 and one UTF-16 table, chosen by `utf8_strings_enabled`;
- entries built without `kHashSlotFlag` (no slot) or with a slot precomputed by
  `fillLiteralHashSlot`. An empty slot would be filled by the hasher later, which writes to the
  object (HEAP_088(b)).

The compiled `small_u8` path needs its own branch to the table, and the kernel paths theirs.

Tests: E2E for one-unit results of left/right/slice/fromChar, and equality, hashing and
concatenation of them; a runtime test across a heap reset.

Payoff: string-slice-large 10-20 % (report estimate).

### P8.3 Narrow the string shape between operations

Where an `eco.string.*` template consumes a value produced in the same function by an op whose
possible tags are known, narrow the 20-way kind switch to those tags. A `rest_view` is a Slice over
UTF-16 and a `Utf8View` over UTF-8 (HEAP_025), so the switch can be narrowed, not removed. Implement
as an attribute set by the producer and read by the consumer's expansion. Single-call-site helpers
such as `firstCode` must be inlined first so producer and consumer meet: check what inline hints the
backend already uses for single-call-site functions, and add one if none applies.

Payoff: string-slice-large, part of what remains after P6 and P8.2 (estimate); measure before and
after. Last in the phase.

### P8.4 Per-round work on the affix workloads

After P8.1, profile affix-utf8 and report how much of its time per round is outside the string
compare (report: native 0.75 µs/round, JVM 0.40). Fix the causes here only if an existing item
covers them; otherwise record them as follow-ups.

**Measured 2026-12-14** (after P8.2; benchmarks/native-perf-loop.md P8.4): about 0.69 µs a round. CRC hashing of the
spoiled affixes at `++` (hash-reuse policy 4, `hashUnknown`) is about 22 %, list building and comparison about 25 %,
the kernel calls around the compare about 9 %, nursery page clearing about 4 %; the compare itself is negligible. No
item here covers the first two; recorded as follow-ups F1 (policy 4 at `++`) and F2 (nursery page clearing).

## Phase 9: Json.Auto and equality (ja-roundtrip)

Native runs 1,795 instructions per ja-roundtrip iteration, about 90 % in C++ (report "ja-roundtrip"
§4):

| part | ns |
|---|---:|
| encode: `Dynamic.from` + `nodeOfSlot` + `tg::view` + view object | 39.1 |
| decode to `Ok` | 12.7 |
| `==` | 11.8 |
| `List.range` | 6.9 |
| rest (dead closure call, `List.head` calls) | 11.5 |

`List.range` is covered by P4.1, the dead closure call by P3.3/P6.1, and the kernel allocation path
by P7.

### P9.1 Own-type view fast path

`decodeAuto` already returns a view decoded at its own type directly (`JsonExports.cpp` around lines
1650-1652), and `Elm_Kernel_Json_run` already skips `DecodeCtx` for Auto decoders (around lines
2672-2675). Hoist `decodeAuto`'s view check into `Elm_Kernel_Json_run` (around line 2670), ahead of
`runDecoder` (around line 2105, with its root guard at 2109).

The result must be built exactly as now: `Ok` with the payload's kind (`makeOkKinded`, HEAP_046 G3;
Dynamic payloads per HEAP_092), and still passed through `rewrapEscapingResult`.

Tests: Json.Auto E2E tests, including a view decoded at another type and a view inside a larger
value.

### P9.2 TypeGraph accessors and `tg::View`

`valid` and `info` are already inline (`runtime/src/allocator/TypeGraph.hpp` around lines 50, 56).
`graph()` (`TypeGraph.cpp` around line 144, an acquire load), `ctorAt` (62), `meta` (92),
`builtinOf` (95) and `isOpaque` (98) are out of line, and `nodeOfSlot` calls `graph()` three times.
Move them into the header, or build the runtime and kernels with ThinLTO if that is wanted more
widely. Stop default-constructing and copying the 96-byte `tg::View`: construct it in place or
return a smaller struct.

Payoff: about 10 ns per iteration (report estimate).

### P9.3 Skip `nodeOfSlot` when the type id is static (optional)

When `Json.Auto.encode` is applied to a value whose type id is a compile-time constant, the compiler
could emit the view construction directly, fusing `Dynamic.from` and the view. This is a front-end
change in the Json.Auto/Dynamic lowering. Do it only if encode is still above about 15 ns per
iteration after P7, P9.1 and P9.2.

### P9.4 Equality

`==` on the decoded result calls `Elm_Kernel_Utils_equal` through `eco.value.eq` (CGEN_076, whose
first arm already answers word-equal operands without a call). Here the outer `Ok`/`Just` differ and
the inner payload is the same object, yet the call costs about 290 instructions. The JVM branch's
per-type equality (`valueEqTypes`) does not exist on this branch.

Change:
1. Profile `Elm_Kernel_Utils_equal` on this case and remove overhead that is not needed. The depth
   guards (deferral past depth 100, `elm-kernel-cpp/src/core/Utils.cpp` around line 627; bug UTILS-05
   in `eco-lib-bugs.md`) are stack safety: keep them, or replace them with an
   explicit stack, never drop them.
2. If equality still costs more than about 5 ns per iteration, write a design note for
   type-specialised equality (`eco.value.eq` carrying a type, a per-type comparison in the
   lowering). It needs a new invariant and an amendment of CGEN_076's three-arm contract, so it
   would be its own plan.

Open point from the report: native ja-roundtrip at size 4 M grows faster than linearly (report lines
1372, 1891). Check whether it reproduces on this branch at P0, and if so, find out why in this
phase.

**Measured 2026-12-14** (benchmarks/native-perf-loop.md): P9.1 needed no change (the view check already comes
first). P9.2 kept: ja-roundtrip 70.0 → 62.3; the gain came from building `tg::View` in place, which removed a
16-byte reload of fields just stored piecewise (32 % of `view`). P9.3 was due (encode still about 16 ns): done in the runtime, `fromTyped` answers a List, tuple or record with its view at once, 56.8 → 51.3; the front-end fusion that would also drop the Dynamic is not done. P9.4 kept: a small `eqHelp`
front for Customs plus the identical-word test, 62.3 → 56.8; `==` is still about 5.5 ns, hence the design note
`plans/type-specialised-equality.md`. The 4 M open point does not reproduce: 59.0 ns an iteration at 1 M, 59.8 at
4 M.

## Phase 10: GC policy within the current nursery ceiling (list-fold, dc-array-map-boxed, ctor-tokens)

A nursery block is 512 KiB. The nursery starts at 256 blocks across both semi-spaces (64 MiB per
side) and may grow to 384 (96 MiB per side) (`AllocatorCommon.hpp` around lines 112 and 161-176). It
grows by half when survivors fill more than 20 % of to-space. The promotion age is 1. The ceiling was
lowered deliberately for pause length: 1,024 → 512 on 2026-09-22 and 512 → 384 on 2026-09-29
(`docs/options.md` around line 609: minor p99 8 ms at 128 blocks, 65 ms at 1,024). It also sets the
region nursery's slice and extent geometry (`AllocatorCommon.hpp` around lines 163-165, 892,
940-959). HEAP_043's "512 MiB at defaults" is stale against 384.

When a run's live data exceeds eden (a 4.4 M-element list, 1.4 M records, 2 M tokens), it is copied
by 2-4 minor GCs per run, and about half is copied again into the old generation.

Decided 2026-12-14: **the nursery ceiling stays as it is** (384 blocks). Raising it, or changing how
the nursery grows toward it, is a separate experiment outside this plan. This phase keeps only the
GC items that do not change the nursery's size: the missing major collection (P10.0), tenuring
(P10.2) and the minor workers (P10.3). The report's figures with a larger nursery are kept below as
the evidence for that separate experiment, not as targets here.

Report evidence (`ECO_HEAP_CONFIG`, for the separate nursery experiment):

| workload | default | larger nursery | other figures |
|---|---:|---:|---|
| list-fold | 157 median | 45 (1,024 blocks) | |
| dc-array-map-boxed | 104 median | 47 (1,024 blocks) | CPU 6.7x less; RSS 2.5 → 0.45 GB |
| ctor-tokens | 86.5 mean | 33.0 mean (512 blocks) | CPU 7x less |

Before this phase:
- Read `test/tla/README.md` and `design_docs/theory/runtime/garbage-collector.md`, and HEAP_005,
  HEAP_037/038, HEAP_041-043, HEAP_062, HEAP_069/070, HEAP_079, HEAP_087 and GC_DET_001.
- Canary models this phase touches: `TLH.minorGC`/`majorGC` (M1, M4, M5, M8) and
  `NR.minorGCRegion` (M1-M3, M5); the worker pool, M2 (`runMarkerLoop`) and M6 (gangs).
- Measure with the mean and the per-run GC counts (P0.1). Each unit records the three GC-bound
  workloads, the self-build (wall, peak RSS, minor p99 from the phase-timers build) and the suite.
- Guardrails: none of these items is meant to trade pause time or memory for speed, so the
  self-build's minor p99 and peak RSS (about 7.2 GB today on a 15 GiB machine) must not get worse
  beyond noise.

### P10.0 Why no major GC runs (possible bug)

In list-fold the old generation grows by about 50 MB per run with no major GC: after 14 runs the
exit statistics show one garbage-fraction trigger, zero concurrent marks completed and zero
mark-sweeps (report lines 3389, 3676). `evaluateMajorGCTrigger` (`OldGenSpace.cpp` around lines
5594-5690) has five triggers:
- occupancy, against committed bytes;
- global pressure, against the cap;
- headroom pacing, against the cap;
- garbage fraction since the last sweep;
- live budget, which is inactive until a first major has set `major_live_`.

So the old generation can grow without bound until the cap is near. Diagnose first: why the
garbage-fraction trigger's concurrent mark never completes, and whether no trigger can act before
the first major. If it is a bug, expose it with a failing test first (list-fold at 4.4 M over 14
runs is the reproducer), then fix. Only if the triggers work as designed, add a promoted-bytes
trigger that also works before the first major.

This item is for RSS and old-generation growth: list-fold peaks at 1.4 GiB RSS, with about 724 MB of
dead tenured lists; dc-array-map-boxed reaches 1.9 GB of tenured garbage.

**Diagnosed 2026-12-14** (benchmarks/native-perf-loop.md P10.0): no bug. list-fold no longer promotes (old gen
30.5 MB over 14 runs). In dc-array-map-boxed the garbage-fraction trigger fires before any major; the incremental
cycle then spans about 36 minors, and the ~900 MB promoted during it survive it as allocate-black bytes. The next
trigger comes soon after (HEAP_057 already excludes those bytes from the baseline), but its cycle is still running
at the benchmark's last minor: one mark-sweep, old gen 1.9 GB. Shorter cycles trade time for memory (32 → 8 → 2
slices: mean 121.8 → 129.2 → 141.3 ms, old-gen peak 1,914 → 696 → 367 MB). Whether to bound a cycle's in-cycle
promotion (an early finish shaped like HEAP_084's, on promoted bytes against the t0 live estimate) is a decision
for the user, outside this plan's keep-the-wins rule.

### P10.1 Nursery growth (moved out of this plan)

Raising the nursery ceiling, or growing eden with the copy volume per minor, is left to a separate
experiment (decided 2026-12-14). Notes for it, from the review: the ceiling also sets the region
nursery's reserved slice and extent geometry, so a higher growth limit must be decoupled from it
(at 2,048 blocks the stride would be 512 MiB and `regionIncompatibility` would reject small
`max_heap_size` test configurations, HEAP_042/043/069), and any growth decision in region mode may
use only deterministic values (GC_DET_001). P0.3's fixed 1,024-block baselines are its starting
point.

### P10.2 Avoid copying long-lived survivors twice

- **(a) Promotion age.** In region mode the number of survivor extents (k + 2) and the tenure
  protocol (HEAP_069/070) are fixed by `promotion_age` at configuration time, so switching k at run
  time would need extents for the largest k and changes to the TLA+ models. Treat (a) as a change of
  the static default, measured on the self-build and the three workloads by the mean. Report
  evidence is weak: with age 2, dc-array-map-boxed was 122 median / 95 fastest against 103-107
  median by default, so it may lose by the mean.
- **(b) Pretenuring.** Allocating a builder's output in the old generation would create old-to-young
  pointers, and the heap has no write barrier or remembered set (HEAP_005); HEAP_038 records the
  crash that once caused, and HEAP_062 says a pointer-bearing object is never born old. So (b) is
  limited to pointer-free (scalar-kind) backings whose tail is Nil or already old. Boxed backings
  could go to the young large-object space instead. It would also remove the chunk/cons cliff for
  scalar lists (`chunkChainFits` switches to cons cells above a quarter of the nursery's capacity).
  Decide on the default nursery. Invariants: HEAP_005, HEAP_038,
  HEAP_062, HEAP_079, HEAP_BUILDER_001.

**Measured 2026-12-14** (benchmarks/native-perf-loop.md): (a) promotion age 2 halves promotion on
dc-array-map-boxed and nearly removes it on ctor-tokens, but the self-build is 2.9 % slower (56.91 → 58.56 s):
rejected, the default stays 1. (b) has no target left: none of the three workloads promotes a pointer-free backing
now.

### P10.3 Minor workers on a single list spine

In ctor-tokens, 8 minor workers shorten the pause only 1.2x for 3.3x the CPU (527 K steal aborts,
265 K idle spins in 27 minors); the scattered copy may also slow the next fold by about 4.5 ms
(inferred). Capping workers on steal failures would make the worker count depend on thread timing,
which feeds nursery growth through HEAP_067's parallel/serial test and the filler accounting, and so
breaks GC_DET_001. Derive any cap from deterministic state instead, such as survivor counts or the
spine counts known after the serial root phase. `USE_HYBRID_DFS` (`AllocatorCommon.hpp` around line
180) already copies a spine depth-first per worker.

Guardrail: one worker costs ctor-tokens +9 ms and dc-array-map-boxed 245 ms against 104, so no
workload in the target set may get slower.

**Measured 2026-12-14** (`ECO_GC_MINOR_THREADS`, 10 runs): ctor-tokens 83.7 / 82.9 / 78.7 / 92.6 ms at 8 / 4 / 2 / 1
workers, dc-array-map-boxed 116.1 / 145.2 / 184.4 / 252.7. The best cap would win about 5 ms on ctor-tokens, inside
its noise, and dc-array-map-boxed needs all eight: not done.

## Phase 11: object size (design only)

On the JVM a two-field record is 24 B against eco's 32. eco's Records and Customs carry an 8-byte
kind word even when the field kinds are static; `ElmArray` has a length and padding word. A Cons is
24 B whatever happens to kind words (its kinds are in the header); the JVM's 16 B cons comes from
compressed references, which this item does not propose. The report's 9 ms on dc-array-map-boxed was
measured on the JVM (`-XX:-UseCompactObjectHeaders`), not natively.

This is a representation change across REP_* and HEAP_* invariants, codegen and the GC scanner. In
this plan:
- write a design note: which objects, what the scanner then needs, the invariants affected;
- estimate the payoff from the allocation volumes recorded in P0.3.

Implementation, if the note says it pays, is a separate plan.

**Done 2026-12-14:** the note is `plans/compact-custom-record-headers.md`. The constructor index and,
for Customs of 1-5 fields and Records of 1-13, the field kinds move into the header's 32-bit `size`
(the field count needs 11 bits), so those objects lose their second word. From the self-build's GC
statistics: every promoted Custom but 15 K has 1-5 fields; promoted bytes −15.7 %, nursery copying
−1.43 GiB, an estimated 1 % of the wall from GC volume plus an unmeasured mutator share;
dc-array-map-boxed −19.9 % of promoted bytes. The note's step 0 bounds the payoff first (pad by
8 B, measure the slowdown) before any implementation plan.

## Phase 12: close-out

- Measure the target set and the suite once, against P0.3, and fill in the targets table with the
  results.
- Self-build wall pass: record the cumulative change; report anything near 5 %.
- Run the `ECO_HEAP_VALIDATE` unit tests once.
- The full gate, on the user's go.
- Add a short "done since" note to `jvm-perf-diff.md`'s list of native fixes, and set this plan's
  status and `updated`.

**Done 2026-12-14** (`benchmarks/native-perf-loop.md`, step P12):
- The `ECO_INLINE_FWD_CHECK` switch is removed from `expandInlineDerefs` (HEAP_030 amended). The
  bench program is byte-identical to P6.4b's.
- **Target set and suite against P0.3:** the suite's geometric mean of medians is **−15.67 %**, with 125
  workloads better and 6 worse. Among the targets:

  | workload | before | after | change |
  |---|---:|---:|---:|
  | cb-bytes-map-lambda | 83 | 9 | −89 % |
  | string-search-affix-rope | 148 | 28 | −81 % |
  | cb-string-map-kernel | 94 | 19 | −80 % |
  | list-fold (mean) | 162 | 32 | −80 % |
  | levenshtein | 163 | 33 | −80 % |
  | ctor-tokens (mean) | 88 | 23 | −74 % |
  | fasta | 253 | 85 | −67 % |
  | string-slice-large at 26,000 | 256 | 153 | −40 % |
  | ja-roundtrip | 81 | 51 | −38 % |
  | dc-array-map-boxed | 104 | 103 | flat |
- **Worse:**
  - prng 137 → 186 (+36 %) since P6.3. With the forwarding branches gone, SelectionDAG merges
    `xor128`'s field pair into a load that spans two stores, so store-to-load forwarding fails.
    Turning store merging off (P6.3s) fixed prng but cost brainfuck, bytes-u8-rows and
    string-compare-prefix, so it was rejected.
  - array-bsearch-1m 1,352 → 1,512 (+12 %) since P6.3, cause open.
  - list-indexed-map, seqdict-update, ctor-maybe and list-map-cons are within their recorded noise
    ranges.
- **Self-build:**
  - 57.35 s (np-P6.4b-boot, compiler bootstrapped with this plan's changes). The last self-build
    before the loop, on Dec 12 (dev-opt-modes), was 62.74 s: −8.6 %. No self-build was recorded at
    the start of the loop itself.
  - Within the loop: P8.1C2 56.93 s, P9.3 56.91 s, P6.4b 57.35 s. Nothing near +5 %.
- **Checks at close-out (P12b):**
  - **Run:** elm-tests (all), the codegen lit suite, and the unit groups for wide objects, hash-slot
    views, `getObjectSize`, minor GC, threaded GC and the equality kernels (SD-26).
  - **A P6.4b regression they found:** data-only hoisting moved `Bytes.Decode.loop`'s literal
    initial state into a CAF, so bytes fusion no longer fused the loop.
    - Fix: nothing inside the arguments of an `elm/bytes` function call is hoisted (CGEN_069).
    - Also fixed: ConfigModeDefaultsTest, and three lits, two of them written in this loop with
      CHECK-NOT patterns too broad for the harness.
  - **After the fixes:** all of these pass, and the bootstrap reaches its fixed point.
- **Not done here:**
  - the full gate and the `ECO_HEAP_VALIDATE` run, on the user's go;
  - the full E2E suite under the new hoisting default, which is part of that gate.

## Out of scope

- JVM-only items from the report: the Java runtime's table-driven CRC32C at string build, G1
  ergonomics and first-touch page faults.
- Type-specialised structural equality as a compiler feature (P9.4 step 2): its own plan if wanted.
- Removing the record/Custom kind word (P11): design only here.
- Raising the nursery ceiling or changing nursery growth (P10.1): a separate experiment.

## Decisions taken (2026-12-14)

- P6.3: forwarding checks are removed from compiled code.
- P8.1: try the cached flat copy (C1, C2) alongside the in-place variants, benchmark and compare.
- P10: the nursery ceiling stays as it is; nursery sizing is experimented with separately.

## Order and dependencies

| order | phase | depends on | notes |
|---|---|---|---|
| 1 | P0 | — | harness, baseline, re-confirmation |
| 2 | P1 | — | bug, test first |
| 3 | P2 | — | small; large payoff |
| 4 | P3 | P3.1 first | P3.3 also serves P6.1 |
| 5 | P4 | — | P4.1 judged on the default heap and on the fixed big-nursery baseline |
| 6 | P5 | P3.3 for P5.2 | P5.0 before P5.1; P5.3 after P5.1 |
| 7 | P6 | P3.3 for P6.1 | P6.3 ends with a validate run; P6.4 after P10 |
| 8 | P7 | — | P3.7 after P7 |
| 9 | P8 | P1 for P8.1 | |
| 10 | P9 | P7 helps | |
| 11 | P10 | P0.1 | changes GC behaviour for every workload, so last of the code phases; P10.0 is a possible bug and may be pulled forward; P10.1 is outside the plan |
| 12 | P11, P12 | all | |

## Review log

An adversarial review on 2026-12-14 (code facts, soundness, fidelity to the report) corrected the
first draft. The main corrections:

- **P1:** inverting the merge comparison alone does not balance decreasing sizes; the fix merges on
  leaf count. The test must exceed `string_flatten_limit`, or it passes today.
- **P2.1:** facts rows alone would change nothing: the Char case call is registered without reading
  the facts table, and `auditedPure` is not gc-leaf without `gcAlloc = GcNone`.
- **P3:**
  - CSE is not used because it is unsound for NaN identity; the merge's soundness argument is that
    chunk views then behave like cells.
  - The tuple fold already exists; what is missing is dead-op erasure (also the cause of P6.1).
  - Lookahead cursors stay normalised; multiple walked lists are already supported.
  - Inline head reads go through markers, so EcoListCursor still recognises them.
  - The reverse-template "bug" is not reachable in production.
- **P4.1:**
  - Nested accumulations can reallocate the scratch buffer, so pointers are reloaded after calls.
  - A single bulk reservation is impossible past 4 KiB.
  - The measured bypass option was added.
- **P5:** the Bytes helpers are statepoints (P5.0); the inline path needs the raw-pointer barrier and
  the empty-Bytes constant; the case-sinking rules were stated; dropping a CAF call is restricted to
  Debug-free bodies.
- **P6:**
  - P6.1's original options were wrong: the op is already Pure, and static closures cannot be
    HPointers.
  - P6.3's reason is HEAP_030 (test-only compaction), which makes it a decision.
- **P7:** the cost estimate was corrected; the slow path's duties were listed.
- **P8:**
  - Rebuilding a rope when a height bound is crossed is quadratic on append chains; replaced by
    AVL-style concatenation.
  - The P8.1 payoff was corrected (about 61 ms, then 41).
  - The shared-string table follows the permanent-space and hash-slot rules.
- **P10:**
  - The major-GC premise was wrong; P10.0 now diagnoses a possible bug.
  - A higher nursery limit would have to be decoupled from the reserved geometry (now a note for the
    separate nursery experiment, P10.1).
  - Adaptive tenure is limited by region geometry.
  - Pretenuring is limited to pointer-free backings.
  - The worker cap must be deterministic.
- **Measurement:** the suite keeps the history's settings; means and per-run GC counts are recorded
  everywhere; the minor p99 needs a phase-timers build; instruction counts resolve effects below the
  noise band; the on-disk `bench.mlir` is not optimized mode.

The user's decisions on 2026-12-14 were then applied: P6.3 removes the forwarding checks; P8.1
benchmarks the cached flat copy (C1, C2) against the in-place variants (A, B); P10 leaves the
nursery ceiling as it is and moves nursery growth to a separate experiment, so the list-fold,
dc-array-map-boxed and ctor-tokens targets were reduced to what the remaining phases can reach.
