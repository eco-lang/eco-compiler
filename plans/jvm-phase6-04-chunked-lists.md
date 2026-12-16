---
status: partial
updated: 2026-12-15
remaining: "Done-when misses after S5 (List.range producer): list-take-drop 2.83x native (target 1.5x) and list-length 46 ms against native 0 ms (target 2x); the ListSpans `cells` input (foldl (::) in a template callback) stays cells; the rejected generic cons-accumulator rewrite reached 10 ms / 0 ms, it also chunked other accumulators such as List.takeReverse, at the costs listed in As built. Docs: design_docs/jvm-backend/strings-bytes-lists.md §4 unchanged by S5. (R4 §A.6 native doc corrections: done at plan 05.)"
---

# JVM phase 6 — 04: chunked lists on the JVM

Parent: [jvm-phase6-00-master.md](jvm-phase6-00-master.md) (K7). Research:
`design_docs/jvm-backend/strings-bytes-lists.md §6.2` (Part A native as built, B.2 designs, B.3
prototype and measurements, B.4 staged route, risks, invariants, tests) and `R4-method/` (prototype
runtime, `Rewrite.java` class-file rewrite, `harness/Equiv.java` equivalence harness, drivers, raw
results). Starts after plan 03 step B (it needs the non-final `Cons.tail`).

Lanes: Java (runtime and kernels; the plan-03 owner continues) and C++ (`EcoToJvmList.cpp`, a new
`EcoToJvmListCursor.cpp`, a new build pass; the C++ lane after plan 01).

## Why

After forward construction, list-take-drop stays about 4.7x native and list-length 182x, because
native lists built in bulk are chunks: 32-byte `ConsChunk` views (`backing`, `offset`, `len`, `next`,
`Heap.hpp:709-748`) over immutable unboxed backings, mixed freely with ordinary 24-byte cells. On
chunks native's `drop` and `length` are O(1) and folds run at array speed (sum of 20,000 Ints: 9 ms
on a chunk, 38 ms on cells). The JVM has cells only: `list.chunks` there just means "emit the
`eco.list.*` templates" (JVM_LIST_001), and EcoListTemplate never runs, so `List.range` and
`foldl (::)` give cells. Every ListSpans row compares native chunks with JVM cells.

## Design (K7)

**A chunk view is a `Cons`** (R4 design D2). `ChunkJ extends ConsJ` (and `ChunkD/C/O`), with
`final long[] a` (`double[]`, `int[]`, `Object[]`), `final int off, end` (the run is `a[off, end)`),
`final Object next`. The head is the inherited typed field, set eagerly from `a[off]`; the inherited
`tail` field is null while the run continues, and `Cons.tail()` (final, non-virtual) computes the next
view on demand. Consequences:

- Every walker that uses the accessor API (JVM_SHAPE_004: `Structural`, `Printer`, `ValueHash`,
  `Rt.getTag`, the kernels) stays **correct with no change**; chunk boundaries are invisible
  (HEAP_039's JVM twin for free). A missed consumer is slow (one view per element), never wrong.
- Generated `checkcast ConsJ; getfield head` works unchanged. Generated code must stop reading the
  `tail` field directly: four sites (`EcoToJvmHeap.cpp:369`, `EcoToJvmList.cpp:253`,
  `EcoToJvmEquality.cpp:489, 492`) become `invokevirtual Cons.tail()`.
- `::` always makes a cell; `withTail` on a view makes a cell; the map family keeps returning cells
  (native learned this: chunked map output made list-walk-map 3x slower).
- `length` stays O(cells + chunks): a view keeps only its run, not native's telescoping total length,
  so building `xs ++ cells` needs no length walk; for chunk-only lists it is O(number of chunks).
- No backing is written after publication. Backings stay under G1's humongous threshold (chain at
  32K-64K elements; decide by measurement). None of native's nursery/scratch rules (HEAP_038/040) apply.
- Polymorphic code may hand a producer `ConsO` cells holding boxed numbers: producers classify
  elements (R4's `kindOf`) and never put a non-Int in a `long[]`.

Not chosen: a separate chunk node class (D1; a missed site would truncate a list — wrong, not slow)
and memoising computed tails in views (keeps one 40-byte view per walked element alive).

## Stages

Rule: **no producer is switched on before the consumers exist.** R4 measured producers alone as a net
loss (nqueens +9%, sort +12%, list-walk-take 2x, list-foldr +20%): escape analysis does not remove the
per-uncons view because it is loop-carried. Each stage is gated and measured on its own (plan 05's
protocol, N = 3 processes) and the self-compile is timed after every stage.

### S1 — representation (Java + C++)

`ConsJ/D/C/O` non-final (records stay final; update `ShapeClassesTest`'s contract only with the
user's approval, as in phase 5); `Cons.tail()` with the null test; `ChunkJ/D/C/O` and a `ListChunk`
interface, constructed only through `Shapes` factories (JVM_SHAPE_001); `gen_shapes.py` if the cell
classes are generated; eco-jvmc's four `getfield Cons.tail` → `invokevirtual Cons.tail()`.
Expected effect: none (no chunk exists). Gate: no measurable cost on cons-only code (R4: nqueens,
sudoku, sort, list-walk-map, list-map-cons within run-to-run spread).

### S2 — runtime and kernel consumers (Java)

A `(node, idx)` cursor helper; chunk arms (a counted loop over the run) in every `ListOps` walker,
`Structural.equal/cmp` (run against run), `Printer`, `ValueHash`, `DebugRender`, and the kernel walkers
that see big lists (`elm.List` sort and conversions, `String.join/fromList`, `JsArray.fromList`,
`Bytes`/`Encoder`, `PortJson`, `Decoders`, the JSON `Walker`). Other kernel sites stay on the
accessor (correct, and they do not see big lists).

### S3 — generated-code consumers (C++)

- Chunk arms in the inline list templates (`lowerListDirect`, `lowerFilterMap`,
  `pushHead`/`advanceCell`): an inner counted loop per kind over `a[off, end)` calling the callee,
  then `cur = next`. (HotSpot vectorises the `sum` arm: 1 ms against native's 9 in the harness.)
- A cursor lowering for `scf.while` list walks (`EcoToJvmListCursor.cpp`, the analogue of native's
  EcoListCursor, 696 lines): a loop-carried list used only by `get_tag`, `list_head`, `list_tail` and
  step trees becomes a `(node, idx)` pair; only a position that escapes the loop becomes a view
  (`viewAt(idx)`). Non-loop sites (non-tail recursion) keep the allocating `tail()`.
- The list-case `get_tag` → `instanceof Cons` peephole is done earlier, in plan 01 (K2); verify here that
  it is correct for views (a view is a `Cons`).

### S4 — runtime producers (Java)

`ListOps.take/reverse/append/concat/sortWith` and `Rt.listAppend` build chunks from 4 elements, typed
kinds only, copying rather than sharing; kernels that build big lists (`List.fromArray`/`Array.toList`,
`String.split/indexes`, decoders); the map family stays cells. Expected (R4 harness): list-take-drop
101 → 31-42 ms, list-length 91 → about 48, list-append 94 → about 32, list-reverse 94 → about 52,
list-foldr 105 → about 77.

### S5 — scratch-build producer (C++)

Planned as an eco-jvmc analogue of EcoListTemplate Phase 1 (a cons-accumulator `scf.while` pushes onto a
growable primitive buffer and finishes as a chunk). **As built it is a `List.range` producer** (deviation,
decided by the master 2026-12-14 after measurement, see As built below): eco-jvmc lowers elm/core's
`List.range` (exact symbol, signature and body match) to `eco.runtime.ChunkBuilder.range`, which makes cells
up to 32 elements and filled `long[]` chunk runs above (JVM_CGEN_013). The generated list equality's chunk
arm (the S4 request) landed with it.

## Tests

- R4's equivalence harness (`R4-method/harness/Equiv.java`) as a `test/jvm/selftest` self-test, extended to Char
  and boxed kinds, foldl/foldr/map/filter/any/all, Json encode, ports and sortWith: chunked and
  cell lists with the same elements must agree on eq, compare, print, hash, length, take, drop,
  reverse, append.
- A forced-chunk mode (system property `-Deco.lists.forceChunks=true`): every producer chunks from one
  element and randomly splits runs. Run the full E2E tier and stress in it: output byte-identical
  (HEAP_039).
- A views-allocated-per-element counter (debug property), asserted near zero on the template and
  cursor benchmarks: finds missed consumers.
- A guard: no exact-class test of a cell (`getClass() == ConsJ.class` or equivalent) in runtime,
  kernels or generated code; views built only through `Shapes`.
- Lowering fixtures for the chunk arms, the cursor lowering (escaping position, nested loops,
  non-loop fallback) and the S5 pass (callback order preserved, SPAN_014/015).

## Done when

- list-take-drop at most 1.5x native and list-length at most 2x after S5 (expected about 1x);
  list-append, list-reverse, list-foldr at most 2x; no workload in the suite slower than before
  plan 04 beyond its spread (A/B); self-compile not slower.
- Forced-chunk E2E and stress byte-identical; box census unchanged.
- Invariants: JVM_REP_004 (views, the null-tail rule), JVM_LIST_001 (the JVM chunk rule),
  JVM_SHAPE_004 and its guard, new JVM twins of HEAP_037 (immutable views over typed backings, `::`
  makes a cell, map family returns cells) and HEAP_039 (boundaries are not identity); `design_docs/jvm-backend/values-and-shapes.md §2` §1,
  §3, §4; `design_docs/jvm-backend/strings-bytes-lists.md §4` §2.1 (`list.chunks` now also means chunks on the JVM). Native files: none.
- Correct the six doc/code disagreements R4 §A.6 lists (native docs), with the native owner's review.

## As built (2026-12-14): S1, S2 and S3 landed together

S1 (Java) and S2 by P6-04J, S1 (C++) and S3 by P6-04C; landed and installed in one step, because S3-lowered
code names the view classes (`instanceof Chunk<x>`), and S1-lowered walks over the null-testing `tail()`
alone cost list-walk-map/take about 25% (cause below). No producer exists yet: no program makes a chunk.

- **Representation (S1).** `gen_shapes.py` makes `Cons<x>` non-final and generates `Chunk<x> extends Cons<x>
  implements ListChunk` (final; public final `a`, `off`, `end`, `next`; eager head; tail field null while
  the run continues; `restOfRun`, `run`, `next`, `viewAt`, `backing`, `offset`, `end`, `headAt`,
  `longAt/doubleAt/charAt`, `cellAt`; `withTail` makes a cell) and `shape.Chunks`, the views' only
  constructor calls, reached through `Shapes.chunkJ/chunkD/chunkC/chunkO` (which check the run, `next`,
  and for `chunkO` no box or null). `Cons.tail()` is `t != null ? t : restOfRun()`; `Cons.chunk()` returns
  the node as a `ListChunk` while its run continues; `linkTail` asserts a cell. New `ListChunk` and
  `ListCursor` (a `(node, idx)` position with typed reads, `skip`, `rest`, `restAfter`, `cellOnto`,
  `headCell`, `sameAs`). eco-jvmc reads tails with `invokevirtual Cons.tail()`.
- **Consumers (S2).** Chunk arms (cell path unchanged plus one null test) in every `ListOps` walker (map,
  indexedMap, filter, folds, foldr's node walk, any/all, length, reverse, concat/concatCopy by position,
  take/takeCopy via `takeRuns`, copyOnto, drop, sortWith; mapN switches to cursors at the first run),
  `Structural.equal/cmp` (cursor walk from the first run), both `Printer` list loops, `ValueHash`, the List
  kernel (reverse, drop, the sorts' elements), `String.join/fromList`, `EStrs.join`,
  `JsArray.initializeFromList`, the Bytes sequence encoder, `PortJson`, `Decoders` oneOf, Dynamic's
  `Walker`. A scratch view counter showed 0 views per element on a 1,000-element chunk for every one (one
  view at most for a suffix inside a run).
- **Generated consumers (S3).** `EcoToJvmListCursor.cpp` (scf.while walks as `(node, idx)` cursors,
  JVM_CGEN_012) and chunk arms in the inline templates (JVM_LIST_002); fixtures
  `test/jvm/{lowering,dialect}/list-chunks.mlir`.
- **Tests and guards.** `test/jvm/selftest/runtime/ChunkEquivTest.java` (R4's harness extended: J/D/C/boxed and
  String lists as cells and as random mixes of runs, viewAt and suffix views; every walker above, callback
  order, sharing rules; 124,381 checks). `test/scripts/check-jvm-chunk-views.sh`: no class literal of a
  cell or view class, views constructed only in the shape classes and Shapes, and with
  `--no-tail-getfield` no tail getfield in program jars except the null-tested cursor step (corpus: 1,799
  jars OK; a jar from the pre-S1 eco-jvmc gives 1,627 offenders).
- **Cause of the S1-only regression.** With S1-lowered code, list-walk-map/take went 106 → 130 ms. Bisected
  with class-path overlays: a plain field-read `tail()` gave 105, so the cost is the null test in the
  inlined `tail()` inside these two-list walks (not the non-final cells, not class loading, not the
  walkers). S3's cursor lowering removes those calls: 105 / 104 ms with S3.

Gates (installed tools: eco-runtime.jar `2c649bad11719009e7ebdeb2afbaae8f`, eco-jvmc
`30c97492d3d3b2481c5cd837dee1878d`, the same sources as the gated private build `0ff6239b…`, linked
again): lowering 41/41, dialect 32/32, MLIR fixtures 243/243, manifest self-test 4,230/4,230;
jvm-selftest 66/66; the four guards OK; E2E tier (strings-check, box census) 1,913 / 6 / 0, 0 string
records, census 8,232; stress 115/115, census 150; the same E2E and stress results again with exactly the
installed tools; `jvm-bootstrap all` with them: fixed point M1 == M2, jar1 == jar2, and the JVM-hosted
`make --output=.jar` == jar1 (its wall times were not taken under the unloaded rule and are not quoted).

Self-compile (unloaded rule with foreign load below 0.5 cores; P6-SC's sampler; 3 alternating runs; A =
the previous installed tools, C = these): **J2 (front end)** median A 70.0 s (69.16-71.07), C 69.72 s
(68.9-69.75); **J2jar (full)** A 74.6 s (74.07-75.81), C 74.59 s (73.19-75.58).

Benchmarks (run-rows N = 5, unloaded, A against C, JVM steady min / median ratio): list-walk-map 0.99 /
1.00, list-walk-take 0.99 / 0.98, nqueens 0.97, sort 1.01, sudoku 0.98, list-map-cons 0.96, hot-lambda
1.02 / 0.99, list-reverse and list-filter-map within their bimodal spread. **Open costs of the S3
template arms:** list-short +6% min / +9% median (process medians 32-33 → 34-36 ms) and cb-list-accessor
+2% / +5% (83-85 → 85-94 ms). They are re-measured after S4, when chunk gains can be weighed; option (b),
the cell fast path first or no arm on short lists, stays a candidate fix if they are still outside spread
at plan 05.

## As built (2026-12-14): S4 installed (P6-04S4)

S4 is installed: eco-runtime.jar `5745e560bf3d4e451d5f38bfd00c7235` (identical to the gated scratch jar r3), with the
installed eco-jvmc `30c97492d3d3b2481c5cd837dee1878d`. The user approved the two test-contract changes
(ListBuilderTest `classes()` checks `isInstance`, since a producer's copy is a chunk view of the cell's kind;
ChunkEquivTest expects typed chunk views from producers and cells from the map family) and chose to install now,
accepting the costs below. Landed with it: JVM_LIST_001 (invariants-S4.txt), JVM_LIST_003/004 producer and
forced-mode text, design_docs/jvm-backend/strings-bytes-lists.md §4, design_docs/jvm-backend/values-and-shapes.md §2. After landing: jvm-selftest (tree tests) passed, ChunkEquivTest
355,607 checks and ListBuilderTest 14,685 checks with no failures; the four guards are OK.

- **Producers.** `eco.runtime.ChunkBuilder` (forward and reverse writers; elements classified by value, an Int only in
  a `long[]`, a change of kind ends a run; runs of at most 32,768 elements; producers that do not count their input
  first grow runs by doubling from 64 in one walk and trim the last). Users: `ListOps` take/takeCopy/reverse/concat/
  concatCopy/sortWith, `Rt.listAppend` (`copyOnto`), the List kernel's reverse/take/concat/sortBy/sortWith (sorts gather
  into one typed array, `eco.runtime.ListElems`), `String.split/lines/words/indexes`, the JSON list and keyValuePairs
  decoders, `List.fromArray` of a JsArray. From 4 elements; sharing rules unchanged. `Array.toList` is Elm
  (`foldr (::)`), not a kernel: S5's job. Map family and `::` stay cells.
- **Run size.** 16K/32K/64K tied on a 1M-element reverse/take/append/sum probe (75.6-77.4 ms min), 256K (humongous
  with 4 MiB regions) 5% slower; 32K kept (under the threshold for 1 MiB regions too).
- **Forced-chunk mode** `-Deco.lists.forceChunks=true` (seed `eco.lists.forceChunks.seed`): every producer from one
  element, random runs 1-40 inside larger backings, one run in five as cells, map-family results rebuilt as chunks.
  Passed through the runner with `--java-opt` (no runner change).
- **View counter** `-Deco.lists.viewCount=true` (+ `-Deco.lists.viewStacks=N` caller tally), counted in the generated
  views' `restOfRun`/`viewAt` (gen_shapes.py). Benchmarks: 0.0000-0.005 views per chunk element on the template and
  cursor rows (list-walk-take 0.0002); 0.99 on string-search-split-* and 0.21 on sudoku, all from the generated list
  equality `Eq.eq$N` (EcoToJvmEquality.cpp K::List steps with `tail()`); self-compile 0.37 (19.4 M views), 58% from that
  equality, the rest from non-loop walks (StringLiteral.combineSurrogates, Prune.markReachable). Runtime/kernel
  missed consumer fixed: HtmlWriter's child iterator (ListCursor). Other `tail()` walkers (Effects, Http/Ws headers,
  SpawnSpec, StreamTable, SocketKernels, SeqDictTrie) see small lists and stay.
- **Gates with r3** (the approved tests): jvm-selftest 66/66 (ChunkEquivTest extended to producer outputs, mixed kinds
  and chained runs: 355,607 checks); four guards OK; E2E `--strings-check --box-census` 1,913/6/0, census 8,232, and
  stress 115/115 (census 150) in normal AND forced-chunk mode; `jvm-bootstrap all`: M1 == M2, jar1 == jar2 == j2jar.
  With the pre-S4 tests, ListBuilderTest failed 722 checks, all `cells are Cons<x>`, and ChunkEquivTest failed
  10,217, all `<producer> is cells`; those are the two contracts the user changed.
- **Benchmarks** (run-rows N=5, unloaded, A = the S3 tools, B = S4, min / median ratio): list-take-drop 0.82/0.81,
  list-append 0.80/0.80, list-reverse 0.76/0.74, sort 0.94/0.92; list-length, list-foldr, list-short, list-filter-map,
  list-map, list-walk-map, nqueens, hot-lambda unchanged; regressions: list-walk-take 1.07/1.09 (cursor over a take
  chunk), string-search-split-* 1.05-1.07 (generated equality), cb-list-accessor 1.03/1.05 (template O-arm over a
  real chunk), sudoku 1.01/1.02. The expected list-length/foldr/take-drop numbers assumed `List.range` chunks (R4's
  stage-1 rewrite): with a class-file stand-in for S5 (`List_range_$` -> a ChunkBuilder range) the S4 jar gives
  list-take-drop 36 ms, list-length 46, list-append 31, list-reverse 49 (R4: 31-42, 48, 32, 52), list-foldr 102 (R4 77),
  nqueens 175 (A 152).

A/B (run-rows N=5, unloaded; A = the S3 tools, B = S4; ms, native from phase6-baseline):

| row | native | A min/med | B min/med | B/A min/med | B/native |
|---|---:|---:|---:|---:|---:|
| list-take-drop | 12 | 56/57 | 46/46 | 0.82/0.81 | 3.83x |
| list-length | 0 | 89/89 | 89/89 | 1.00/1.00 | - |
| list-append | 17 | 55/56 | 44/45 | 0.80/0.80 | 2.65x |
| list-reverse | 25 | 71/73 | 54/54 | 0.76/0.74 | 2.16x |
| list-foldr | 63 | 105/107 | 105/106 | 1.00/0.99 | 1.68x |
| list-short | 51 | 34/35 | 34/35 | 1.00/1.00 | 0.69x |
| cb-list-accessor | 83 | 86/87 | 89/91 | 1.03/1.05 | 1.10x |
| list-filter-map | 40 | 28/29 | 29/29 | 1.04/1.00 | 0.72x |
| list-map | 57 | 18/18 | 18/19 | 1.00/1.06 | 0.33x |
| list-map-cons | 40 | 43/44 | 43/48 | 1.00/1.09 (spreads overlap) | 1.20x |
| list-walk-map | 73 | 103/105 | 102/105 | 0.99/1.00 | 1.44x |
| list-walk-take | 93 | 101/103 | 108/112 | 1.07/1.09 | 1.20x |
| nqueens | 395 | 148/152 | 148/151 | 1.00/0.99 | 0.38x |
| sort | 121 | 141/145 | 132/134 | 0.94/0.92 | 1.11x |
| sudoku | 116 | 143/147 | 145/150 | 1.01/1.02 | 1.29x |
| hot-lambda | 123 | 90/94 | 93/94 | 1.03/1.00 | 0.76x |
| string-search-split-flat | 68 | 47/48 | 50/51 | 1.06/1.06 | 0.75x |
| string-search-split-utf8 | 133 | 134/137 | 144/144 | 1.07/1.05 | 1.08x |
| string-search-split-rope | 81 | 84/87 | 89/90 | 1.06/1.03 | 1.11x |

**Accepted costs and their causes.** list-walk-take (+7%/+9%) is S3's cursor walking a chunk made by take.
string-search-split-* (+3-7%), sudoku (+1-2%) and most of the self-compile cost come from the generated list
equality `Eq.eq$N`, which steps with `tail()` and so makes one view per element of a chunk. The rest of the
self-compile cost comes from non-loop (non-scf.while) walks, which keep `tail()` by design (JVM_CGEN_012).
cb-list-accessor (+3%/+5%) is the template's O-kind arm over a real chunk (not profiled further). Fixes: the
equality chunk arm (cpp-request.md) and S5.

- **Self-compile** (3 alternating runs, foreign load < 0.5 cores): **J2 (front end)** A 69.39 s median (68.97-71.25),
  B 72.56 s (71.83-72.69), +4.6%; **J2jar (full)** A 75.48 s (74.92-78.45), B 78.28 s (77.49-79.41), +3.7%.

## As built (2026-12-15): S5 as a List.range producer, and the equality chunk arm (P6-04S5)

Installed: eco-jvmc `6f6af57099192fedd8bf88bcd8189f0b` (lowers the benchmark and compiler modules to jars identical to
the gated private build `b1aa98a3…`), eco-runtime.jar `483e3e29a7e9d26bbceb3b292d22aa6a` (identical to the gated
scratch jar). Files: `EcoToJvmEquality.cpp`, `EcoToJvmHeap.cpp`, `EcoToJvmList.cpp` (lowerListRangeBody),
`EcoToJvmFunction.{h,cpp}`, `ChunkBuilder.java` (`range`, `RANGE_CELLS`), new `test/jvm/selftest/runtime/ChunkBuilderRangeTest.java`,
fixtures `test/jvm/{lowering,dialect}/list-range.mlir`; invariants JVM_CGEN_013 (new), JVM_EQ_002, JVM_REP_004,
JVM_LIST_001, JVM_LIST_003; design_docs/jvm-backend/values-and-shapes.md §2; codegen README.

- **Equality chunk arm (S4's request).** The generated `Eq.eq$N` list loop null-tests both tail fields after the head
  compare and hands a pair in which either node is a chunk view whose run continues to `Structural.equal` (run against
  run by index); cells still step with `Cons.tail()` (the form `test/jvm/dialect/value-eq-types.mlir` pins). A
  `list_tail` with no uses (List.head's `x :: _`) is no longer emitted. View counter: string-search-split-* 0.99 → 0.0000
  views per chunk element, sudoku 0.21 → 0.0000. Measured alone (N=5) every touched row was within spread
  (split rows 1.00-1.05 median, sudoku 0.99).
- **S5 deviation.** The generic Phase 1 analogue was built (every `scf.while` cons accumulator of Int/Float/Char elements:
  32 cells, then `ChunkBuilder` pushes, `finish` after the loop; 13 loops in the benchmark module, 5 in the compiler) and
  passed every gate, but measured against the installed tools: nqueens +8% (149-156 → 162-169 ms), list-map +26% median,
  dc-list-mapn +10%, list-short +6%, sort bimodal +12% median, while take-drop 49 → 10, append 45 → 22, reverse 55 → 22,
  length 89 → 0. Slimming it to one inline budget test plus one helper call (List_rangeHelp 126 → 229 bytecode bytes,
  C2 inlining unchanged) left nqueens +7% with no chunk ever made (the budget counter and branch in a 12-element hot
  loop), and element-wise building through the builder was slower than TLAB-allocated cells (list-map 18 → 23 ms). The
  master chose a `List.range` producer instead: a counted fill of `long[]` runs, no loop overhead.
- **List.range.** `ChunkBuilder.range(lo, hi, tail)`: inclusive, `tail` itself for lo > hi, cells up to 32 elements,
  chunk views over filled runs of at most 32,768 (first run the remainder), unsigned count so ranges at Long.MAX_VALUE /
  Long.MIN_VALUE are exact (the compiled rangeHelp wraps `hi - 1` below Long.MIN_VALUE and never ends; range gives elm/core's
  list), forced-chunk mode through a forward builder. `ChunkBuilderRangeTest`: 640 checks normal, 482 forced.
- **Gates** (r1 + jar `483e3e29`): lowering 42/42, dialect 33/33, MLIR fixtures 243/243, jvm-selftest 67/67, four guards OK
  (chunk-views `--no-tail-getfield` on the benchmark jar); E2E `--strings-check --box-census` 1,913/6/0 (census 8,232,
  0 string records) and stress 115/115 (census 150) in normal AND forced-chunk mode; `jvm-bootstrap all`: M1 == M2,
  jar1 == jar2, the JVM-hosted `make --output=.jar` == jar1. Re-checked after install: lowering, dialect, MLIR fixtures, guards.
- **Self-compile** (3 alternating runs, heavy lock, start load < 1.5, foreign < 0.2 cores; A = installed S4 tools,
  R = these): **J2 (front end)** A 72.36 s median (71.61-72.55), R 72.32 s (72.04-73.71); **J2jar (full)** A 77.52 s
  (76.94-78.09), R 77.11 s (76.75-78.07). Not slower than A; still about 4% / 2% above the pre-S4 69.4 s / 75.5 s.

Benchmarks (run-rows N=5, unloaded, start load 1.35 / 1.23, foreign ≤ 0.12 cores; ms, JVM median of process medians;
native from phase6-baseline):

| row | native | A min/med | R min/med | R/A min/med | R/native |
|---|---:|---:|---:|---:|---:|
| list-take-drop | 12 | 46/50 | 32/34 | 0.70/0.68 | 2.83x |
| list-length | 0 | 89/89 | 46/46 | 0.52/0.52 | - |
| list-append | 17 | 44/45 | 31/31 | 0.70/0.69 | 1.82x |
| list-reverse | 25 | 53/55 | 39/39 | 0.74/0.71 | 1.56x |
| list-foldr | 63 | 105/105 | 102/102 | 0.97/0.97 | 1.62x |
| list-short | 51 | 34/36 | 29/32 | 0.85/0.89 | 0.63x |
| list-indexed-map | 21 | 22/24 | 22/22 | 1.00/0.92 | 1.05x |
| list-map-cons | 41 | 44/53 | 43/45 | 0.98/0.85 | 1.10x |
| list-filter-map | 39 | 29/30 | 30/30 | 1.03/1.00 | 0.77x |
| list-map | 57 | 18/19 | 16/20 | 0.89/1.05 | 0.35x |
| list-walk-map | 72 | 103/105 | 102/105 | 0.99/1.00 | 1.46x |
| list-walk-take | 88 | 108/110 | 109/109 | 1.01/0.99 | 1.24x |
| cb-list-accessor | 81 | 87/90 | 88/90 | 1.01/1.00 | 1.11x |
| cb-list-map2-kernel | 68 | 74/77 | 75/79 | 1.01/1.03 | 1.16x |
| cb-list-any-kernel | 21 | 26/26 | 26/26 | 1.00/1.00 | 1.24x |
| dc-list-mapn | 60 | 34/35 | 35/37 | 1.03/1.06 | 0.62x |
| nqueens | 395 | 154/156 | 150/155 | 0.97/0.99 | 0.39x |
| sort | 121 | 129/131 | 128/134 | 0.99/1.02 | 1.11x |
| sudoku | 117 | 145/146 | 143/148 | 0.99/1.01 | 1.26x |
| hot-lambda | 122 | 90/91 | 89/91 | 0.99/1.00 | 0.75x |
| string-search-split-flat | 68 | 50/52 | 51/51 | 1.02/0.98 | 0.75x |
| string-search-split-utf8 | 133 | 143/144 | 145/148 | 1.01/1.03 | 1.11x |
| string-search-split-rope | 83 | 89/90 | 91/92 | 1.02/1.02 | 1.11x |

No row is slower than A beyond its process-median spread (dc-list-mapn 35-39 vs 34-38, split-utf8 143-148 vs 143-146,
list-short and list-map bimodal in both). **Done when:** list-append 1.82x, list-reverse 1.56x, list-foldr 1.62x meet
their 2x; **list-take-drop 2.83x misses 1.5x and list-length 46 ms misses ~native**: half of each row's rounds walk the
`cells` input (`List.foldl (\x acc -> x :: acc)` in a template callback), which stays cells on the JVM (natively it is a
chunk, EcoListTemplate Phase 1: R3, R4 §A.6; corrected at plan 05), and the
`chunked` half now costs about 0 (the rejected generic rewrite reached 10 ms and 0 ms, also chunking other accumulators such as
List.takeReverse). So plan 04 stays partial.

## As built (2026-12-15): regression fixes (P6-06)

The phase 6 final run (design_docs/jvm-backend/strings-bytes-lists.md §4) found sexpr, levenshtein, fannkuch-redux and word-freq slower than the
phase 6 baseline. The user decided: very short lists as cells; keep chunk arms from taking a method over the
8,000-byte JIT limit (after a first strip-the-arms version, by outlining the templates); investigate word-freq;
keep S5 as built. Installed: eco-jvmc `10ab650e5506af05363524b5e4fa7d70`, eco-runtime.jar `9717ae0d336532a3794fd896fb2eaa7c` (gated private builds `4abdff74…` and
`9717ae0d…`, the same sources).

- **Short lists are cells (decision 1).** `ChunkBuilder.MIN` 4 → **16**: a producer's result of fewer elements is
  cells (forced-chunk mode keeps 1; debug knob `-Deco.lists.chunkMin`). `ListOps.reverse/take/copyOnto` (and so
  `Rt.listAppend`) copy a list of cells in one walk and switch to the builder at the 16th element or the first run
  (S4's `longerThan` pre-walk, `ListCursor` copy and append's `length` walk cost fannkuch-redux 138 → 106 ms on their
  own; pre-S4 `ListOps` gave 99). `drop`, the List kernel's `drop` and `JsArray.initializeFromList` copy a suffix
  of fewer than **8** elements of a run to cells (`ChunkBuilder.suffix`, knob `-Deco.lists.suffixCells`, 0 in
  forced mode). Threshold, measured (3-4 alternating processes, unloaded, ms median): MIN 8 makes fannkuch 154
  (9-element lists chunked); 16 and 32 tie on fannkuch, the list rows and sort; 64 costs levenshtein 58 against 48
  and sort 141 against 137; **unicode-string decides 16 over 32**: its 35-element `pool` is built by `++` from a
  26-element list and dropped into for every character, 39.5 ms at 16/0, 42.5 at 16/8, 64-65 at 32 (phase 6 final:
  59.5). Suffix copying: levenshtein 47 at 16/8 against 50.5 at 16/0, unicode-string 42.5 against 39.5, a bound of
  16 or 32 copies too much there (59-69). 16/8 kept. The user's starting value 32 was beaten by unicode-string.
- **The 8,000-byte method (decision 2, JVM_CGEN_014).** Cause: SExpr_eval holds 15 copies of one `List.map2`
  template (the decision tree duplicates the `Items (f :: args)` fallback), and each grew 90 → 360 bytes with S3:
  its two ListReaders' run state (index, end, backing per list) is carried through every join of the loop as block
  arguments, so jvm-stackify's parallel copies grow at every edge (`astore`s 405 → 1,914, locals about 11 → 190).
  Removing only the `instanceof Chunk` tests left 13,818 bytes. A first version stripped the arms of an over-budget
  method (with a constant propagation for the reader state: 7,455 bytes, sexpr 73 ms); the user chose to keep the
  arms and outline instead: the conversion measures a function's method (stackified copy, emitter) when its size
  bound passes the budget, and converts it again with its mapN/filter_map instances, then all outlinable instances,
  as private static synthetic helpers `<method>~lt<n>` of its class; identical direct instances share one helper;
  if nothing fits it is left as it is. SExpr_eval: **5,998 bytes**, one shared map2 helper of **395 bytes** for its
  15 instances (pre-S1: 7,167). Methods over 8,000 bytes: benchmark jar 0 (pre-S1) / 1 (phase 6) / **0**;
  self-compile jar 18 / 18 / **18** (two have arms and are left: Compiler_Type_ErrorType_toDiff 12,898 → 11,722
  outlined, generateSaturatedCallPlain 11,269 → 10,513; no helper is made in the compiler).
- **levenshtein's other cause (JVM_CGEN_015).** Its lists are about 300 characters, so short-list cells do not help
  it (76-80 ms): its row loop `case (bs, prev) of (cb :: restB, up :: restPrev)` is a tuple of the two lists, which
  hid the walk from the S3 cursor lowering, so each step made a view (1.6 per chunk element). eco-jvmc now forwards a
  boxed tuple built in an `scf.while` and only projected: a cursor walk, 0.003 views per element.
- **word-freq (decision 3).** Bisected over the stage jars (4 alternating processes): p5 91.5, plan 01 99, plan 02
  91, plan 03 90.5, S3 92.5, **S4 112**, final 111.5 ms. With no chunks at all (`-Deco.lists.chunkMin=10^9`) 89.5.
  Both big chunked lists must be cells to recover it (the `String.words` result, 220,000 Strings, and `indices`, a
  `List.reverse` of 220,000 Ints): either alone as cells gives 106-112, bimodal per process; the template chunk arms
  are not the cause (a jar built without arms: 113). The cost appears only with `--enable-native-access=ALL-UNNAMED`
  (run.mjs passes it): without it the same jar runs 90-93 ms, and under JFR both profiles look alike (EStrs.compare,
  Dict_balance, EStrs.concatArray on top), so it is a JIT outcome the chunked inputs make likely, not a walker's
  cost. Not fixed (no small fix in this lane).
- **Tests.** New fixtures `test/jvm/dialect/list-outline.mlir`, `test/jvm/lowering/list-chunks-budget.mlir`
  (outlining), `test/jvm/{lowering,dialect}/tuple-forward.mlir` (forwarding), four manifest rows. No existing test
  changed. Coverage note: `list-chunks.mlir`'s 6-element input is cells in normal mode now (its 25- and 40-element
  inputs are chunks); every list is chunks in forced-chunk mode.
- **Gates** (installed tools): jvm-classfile-test 82/0, jvm-dialect-test 35/0, jvm-lowering-test 44/0, jvm-selftest 67
  programs exit 0, jvm-fixtures 243/243, `run-jvm-fixtures.js --self-test` **4,260/4,260** (S5's two rows and these
  four are in the manifest), `run-jvm-e2e.js --self-test`, run-jar-output-tests 9/9, kernel ABI, the four guards OK
  (and `--no-tail-getfield` on the benchmark jar); E2E `--strings-check --box-census` 1,913/6/0 (census 8,232, 0 string
  records) and stress 115/115 (census 150) in normal and forced-chunk mode, `jvm-e2e-forbid` 2,028/6/0;
  `jvm-bootstrap all`: M1 == M2 (`7f6fb179…`, unchanged), jar1 == jar2 == jar3 (`53fdf6f1…`, 34,789,047 bytes), the
  JVM-hosted `make --output=.jar` == jar1; smoke 114 same / 0 different; determinism at 1/4/12 CPUs: three jars equal
  to jar1; compiler box census 418. The same E2E/stress results with the private builds before landing.
- **Benchmarks** (run-rows N=5, unloaded, foreign ≤ 0.12 cores; A = the phase-6 tools, B = these; ms, JVM steady
  min / median of process medians): sexpr 465/472 → 69/69, unicode-string 47/53 → 41/42, levenshtein 79/82 → 46/47,
  fannkuch-redux 271/273 → 104/106, word-freq 110/112 → 110/111, list-take-drop 33/33 → 33/34, list-append 30/31 →
  30/31, list-reverse 39/40 → 41/42 (A/B 5 rounds: A 39-45, B 41-50, bimodal in both; not the reverse code: the old
  reverse on the new runtime gives the same 42), list-foldr 101 → 102, list-length 46 → 46, list-map-cons 44/48 →
  44/44, list-indexed-map 23/25 → 22/22, cb-list-accessor 90/91 → 89/91, list-short 29/30 → 30/30, nqueens 150/151 →
  150/152, list-map 14/20 → 14/14, sort 131/136 → 130/134. sexpr 5 rounds: outlining 70, the stripped variant 71,
  the pre-S1 jar 65 (phase 6 baseline 74). Whole suite (N=1, the native-vs-JVM benchmark results (removed from design_docs/ on 2026-12-15; in git history)) against
  phase6-final: every row more than 10% slower A/B-checked (3 then 5 alternating processes), none beyond its spread.
- **Self-compile** (3 alternating runs each, heavy lock, start load < 1.5, foreign ≤ 0.23 cores): **J2 (front end)**
  71.81 s median (70.86-72.17; phase 6 final 72.71), **J2jar (full)** 76.69 s (76.21-77.26; phase 6 final 76.93).
  Outputs equal M1 and jar1.
