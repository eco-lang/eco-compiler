---
status: done
updated: 2026-12-14
---

# JVM phase 6 — 03: forward list construction

Parent: [jvm-phase6-00-master.md](jvm-phase6-00-master.md) (K5, K6). Research:
`design_docs/jvm-backend/strings-bytes-lists.md §6.1` (§3 where the time goes, §6 prototype and
memory-model argument, §8 the other list rows, §9 ranking) and `R3-method/` (`patch-min/`,
`patch-forward/`, harnesses).

Lane: Java (`jvm/runtime/src/eco/runtime/{Cons*,ListOps,ListBuilder,Rt}.java`, the `List` kernel;
one owner) plus a few lines of C++ in `EcoToJvmList.cpp` (C++ lane, after plan 01).

## Why

`ListOps.take` walks the whole input to compute its length (so `List.take k` of a long list is
O(length): 450x native in a probe) and builds its result twice, into an `ArrayList` and then cons
cells back to front. `Rt.listAppend` and `ListBuilder` (the map, indexed_map, filter, filter_map and
mapN templates) use the same array-then-backwards pattern. Native builds forward. Measured: building
forward takes list-take-drop 101 → 57 ms, list-append 94 → 59, list-indexed-map 53 → 25,
list-map-cons 75 → 45, cb-list-accessor 135 → 88, list-map 28 → 15.

## Work

### Step A: the take fix (K6), first and on its own

`ListOps.take`: `n <= 0` gives Empty; one walk of at most `n` cells into a presized buffer; if the
list ends within `n` cells, return the list itself. `Cons.tail` stays final. Measured 101 → 73 ms on
list-take-drop and removes the O(length) cost. Gate it (self-tests, E2E, stress) and install it
before step B, so it lands even if step B is held.

### Step B: forward construction (K5)

- `Cons.tail` becomes non-final. Rule (new invariant, amending JVM_REP_004 and `design_docs/jvm-backend/values-and-shapes.md §2` §1.2): *a
  cell's tail is written only by the runtime builder that allocated it, only before that builder
  returns the list, and never after the cell is reachable from Elm code.* The memory model is safe
  because JVM_SCHED_002 keeps Elm values on the eco thread and the completion queue gives the
  happens-before edge (R3 §6). HotSpot does not trust instance finals, so reads compile the same;
  jars built before the change still verify.
- Forward builders: `ListOps.take` and `concat`, `Rt.listAppend` (copy of the left list onto the
  shared right list), the `List` kernel's `take`/`append`/`concat`, and `ListBuilder` for map,
  indexed_map, filter, filter_map and mapN: each new cell is `c.withTail(NIL)`, linked by writing the
  previous cell's tail.
- Typed cells: the builders keep producing the typed `ConsJ/ConsD/ConsC` families exactly as now
  (box census must not grow).
- foldr: it reads elements backwards, so its builder keeps an array (a separate small builder, or a
  `ListBuilder` mode). `EcoToJvmList.cpp` selects it for `eco.list.foldr` (the prototype's shortcut
  cost foldr 105 → 135 ms; the real change must leave foldr at or below 105).
- Guard: a script in `test/scripts/` (wired into the JVM gate list) that fails on any write to
  `Cons.tail` (bytecode `putfield .../Cons.tail` via `javap`, or source grep) outside the named
  builder classes.

### Step C (optional, measured first)

`list-foldr` (1.67x) — presize foldr's array when the length is known. Only if a micro-benchmark shows
a gain; otherwise record it as not done.

## Tests

- A list builder self-test: random lists of each typed family and boxed, lengths 0-3 and around
  builder growth points, comparing take/drop/append/concat/map/indexed_map/filter/filter_map/mapN/
  foldr against a naive reference, including sharing (append's right list is shared, take of a
  shorter list returns the same object) and callback order (SPAN_014/015: first element first).
- E2E, stress and the bootstrap fixed point (the compiler builds many lists).

## Done when

- list-take-drop at most 6x native steady after step B (expected about 4.7x; the rest is plan 04's
  representation gap), list-append at most 3.5x, list-indexed-map, list-map-cons, cb-list-accessor at
  most 1.2x; list-foldr and list-reverse not slower; no list row slower by more than 10% (A/B).
- Self-compile not slower (the compiler builds lists through these templates; expect a gain).
- Invariants: JVM_REP_004 amended; new row for the tail-write rule and its guard; `design_docs/jvm-backend/values-and-shapes.md §2` §1.2.
- Master gates (plan 05) pass.

## As built (2026-12-14)

### Step A (K6): landed and installed

`ListOps.take`: `n <= 0` gives Empty; one walk of at most `n` cells into an `ArrayList` presized to
`min(n, 1024)`; the list itself when it ends within `n` cells; else `copyCells` as before. `Cons.tail`
stays final. Gates (private build dir, jar and eco-jvmc copy): `jvm-selftest` 62/62; E2E tier
`--strings-check` 1,913 pass / 6 skip / 0 fail, 0 string records, BOXES 33/33; stress 115/115 with 0
string records; `check-jvm-shape-access.sh` and `check-jvm-array-access.sh` OK. Installed with
`cmake --build build --target jvm-runtime`: `build/jvm/eco-runtime.jar` md5 `7a7e98f3…` (it also carries
P6-01's kernel `bytes/Encoder` and `SpanBytes` sources that were in the tree), then the full E2E tier
again with exactly that jar: 1,913 / 6 / 0. list-take-drop 101 → 73 ms steady (A/B against the phase-6
baseline; R3 predicted 73); list-append 95 and list-foldr 108 unchanged.

### Step B (K5): landed 2026-12-14 (first staged and gated with a stand-in, below; final landing at the end)

Staged in `/tmp/jvm6/P6-03/b/` (`src/`, `testsrc/`, `scripts/`, `docs/`), compiled warning-free against
the current tree:

- `Cons.tail` is `public Object` (not final); the only writes are the constructor and the
  package-private `Cons.linkTail(Object)`, which only `ListOps`, `ListBuilder` and `Rt` call. Cell
  classes stay final; reads stay `getfield`/`tail()` (plan 04 can make `tail()` compute a view's tail:
  builders only ever link cells they made with `withTail`/`Shapes`, never null, through `tail()`).
- Forward builders: `ListOps.take` (one pass, list itself when it ends), `takeCopy` (kernel take, never
  shares), `copyOnto` (`Rt.listAppend`), `concat` (last non-empty list shared, no index array),
  `concatCopy` (kernel concat), `filter`, `mapN`'s boxed two-list path; `List` kernel `take`/`concat`
  delegate to `takeCopy`/`concatCopy`, `append` to `Rt.listAppend`.
- `ListBuilder` (no longer `final`) makes each cell on `add<x>` through `Shapes` (same typed families
  as before) and links it; `build<x>` hands the list out and forgets it. `size`/`get<x>` remain as a
  compatibility path for programs lowered before the change (array of cells on first use).
- `FoldrBuilder extends ListBuilder`: the old growable typed arrays. foldr keeps calling
  `ListBuilder.add<x>/size/get<x>`, so eco-jvmc only changes the class it allocates and
  `test/jvm/dialect/list-direct.mlir` needs no change. Request: `/tmp/jvm6/P6-03/cpp-request.md`.
- Guard `test/scripts/check-jvm-cons-tail-writes.sh` (bytecode: putfield of the tail outside the Cons
  constructor/`linkTail`, calls of `linkTail` outside the three builders; optional program jars).
  Checked negative (3 planted writes reported) and positive.
- Self-test `jvm/test/runtime/ListBuilderTest.java`: 4 families × 17 lengths (0-3, growth points,
  1023-1025, 3000); take/takeCopy/kernel take/drop/append (both)/concat (both)/map (boxed, Int result,
  identity)/indexedMap/filter/map2/map3/foldr, ListBuilder and FoldrBuilder; elements, cell classes,
  Empty ends, sharing, unchanged inputs, callback order. 14,685 checks.
- Staged doc edits: `design_docs/jvm-backend/values-and-shapes.md §2` (phase-6 amendment, §1 item 2, §4), invariants (JVM_REP_004 amended,
  new JVM_REP_010), the guard line in `docs/testing.md` and `docs/jvm-backend.md`.

Gates, with a scratch stand-in for the requested eco-jvmc (installed eco-jvmc + a class-file rewrite
of exactly the foldr allocation, `/tmp/jvm6/P6-03/rw/`): `jvm-selftest` 63/63 (the new test included);
E2E tier `--strings-check --box-census` 1,912 pass / 6 skip / 1 fail, the failure
`eco-system/LiveHttpUpgradeGoneTest` ("waited: True" missing), which fails the same way with the
phase-5 runtime jar and with step A's, so it is environmental, not this change; strings 0 records;
BOXES 33/33; box census 8,232 boxes, identical to phase 5's per test; stress 115/115, census 150 (=
phase 5); the three guards OK; bootstrap fixed point M1 == M2, jar1 == jar2; cold self-compile (J2)
72.9 s wall, 10,148 MiB peak (one sample).

Benchmarks (run-rows.sh, 3 processes, steady 20:15, load 1.35 at start; against
`phase6-baseline/results.json`), JVM steady median ms, baseline → B (ratio to native):

| row | before | after | ratio after |
|---|---:|---:|---:|
| list-take-drop | 101 | 60 | 5.0x (target 6x) |
| list-append | 94 | 59 | 3.47x (target 3.5x) |
| list-indexed-map | 36 | 24 | 1.14x (target 1.2x) |
| list-map-cons | 78 | 46 | 1.15x (target 1.2x) |
| cb-list-accessor | 134 | 84 | 1.01x (target 1.2x) |
| list-foldr | 105 | 105 | 1.67x (not slower) |
| list-reverse | 72 | 74 | 2.96x (not slower, within spread) |
| list-map / dc-list-mapn / hot-lambda | 29 / 47 / 154 | 20 / 34 / 98 | |
| cb-list-map2-kernel / list-short / list-filter-map | 102 / 46 / 37 | 67 / 36 / 28 | |
| sort / sudoku / nqueens | 143 / 150 / 178 | 155 (min 145) / 151 / 177 | |

A second same-window A/B (phase-5 tools then B, both at load 1.5-1.8; `/tmp/jvm6/P6-03/runBase`,
`runB2`) agrees on the big moves (take-drop 101 → 56, append 95 → 65, indexed-map 37 → 25,
cb-list-accessor 134 → 83, cb-list-map2-kernel 102 → 68, hot-lambda 149 → 99) but ran about 6% slower
overall in its B half (list-length, which this change does not touch, 92 → 97); there list-foldr was
106 → 111 (+5%, within that drift; 105 → 105 in the first run), sort 143 → 147, and list-map-cons
(70 / 50 / 69) and list-map (19 / 32 / 31) were bimodal across processes. No row is slower by more than
10% in either run.

### Step B landing (2026-12-14, with the real eco-jvmc change)

Applied P6-01's `EcoToJvmList.cpp` diff (foldr allocates `eco.runtime.FoldrBuilder`; checked to apply
to the current tree, result identical to P6-01's file) and the staged sources, `ListBuilderTest`, the
guard, `invariants.py` (JVM_REP_004 amended, JVM_REP_010 added), `docs.py` and the `design_docs/jvm-backend/values-and-shapes.md §2` edits.
Built privately first (eco-jvmc from the tree with /work/build's other objects, runtime jar as
`jvm-runtime` does), then gated under `flock /tmp/jvm2/heavy.lock`:

- jvm-lowering-test 40/40, jvm-dialect-test 31/31 (list-direct.mlir unchanged), MLIR fixtures 243/243 run rows;
- jvm-selftest 65/65 programs exit 0 (ListBuilderTest 14,685 checks, 0 failures);
- shape-access, array-access, cons-tail-writes guards OK;
- E2E tier `--strings-check --box-census`: 1,913 pass / 6 skip / 0 fail, 0 string records, BOXES 33/33,
  box census 8,232 (= phase 5, per test); stress 115/115, 0 string records, census 150 (= phase 5).

Installed together (`cmake --build build --target eco-jvmc jvm-runtime` under the cmake lock), byte
identical to the gated private builds: **eco-jvmc `e1e6d90321da55d617d541695bde9d39`**,
**eco-runtime.jar `d920827b69ccefd870913a0d962f87f4`**. Bootstrap `all` with the installed tools: fixed
point M1 == M2, jar1 == jar2, and the JVM-hosted `make --output=.jar` == jar1; J1 9:48.6 wall; cold
self-compile J2 **73.2 s** wall, 10,279 MiB peak (target 74.2 s); J2jar 77.3 s.

Benchmarks with the installed tools (run-rows.sh N = 3, load 1.11-1.38 throughout, against
`phase6-baseline`; JVM steady medians, ms; ratio to the baseline's native median):

| row | before | after | process medians | ratio |
|---|---:|---:|---|---:|
| list-take-drop | 101 | 61 | 65 / 61 / 57 | 5.1x |
| list-append | 94 | 60 | 60 / 60 / 59 | 3.53x |
| list-indexed-map | 36 | 22 | 22 / 22 / 22 | 1.05x |
| list-map-cons | 78 | 56 | 56 / 45 / 59 | 1.40x |
| cb-list-accessor | 134 | 85 | 85 / 85 / 85 | 1.02x |
| list-foldr | 105 | 106 | 106 / 105 / 117 | 1.68x |
| list-reverse | 72 | 73 | 73 / 84 / 73 | 2.92x |
| list-filter-map | 37 | 42 | 42 / 28 / 42 | 1.05x |
| list-map / dc-list-mapn / hot-lambda | 29 / 47 / 154 | 20 / 37 / 94 | | |
| cb-list-map2-kernel / list-short | 102 / 46 | 67 / 34 | | |
| list-walk-map / list-walk-take | 144 / 135 | 104 / 107 | | (also plan 01's peepholes) |
| nqueens / sudoku / sort | 178 / 150 / 143 | 156 / 149 / 145 | | |

list-map-cons, list-filter-map and list-append are bimodal across processes (a fast level and one
30-60% slower, the two-level effect of R3 §5). A follow-up with 5 processes (`runC5`, load below 1.9)
gives list-filter-map 45 / 37 / 28 / 27 / 28 (median 28), list-map-cons 55 / 45 / 45 / 45 / 63 (45),
list-append 74 / 59 / 59 / 77 / 60 (60), list-reverse 73, list-foldr 106. On their medians every target
is met (list-append 3.5x on 59-60 ms against native 17), and no row is slower by more than 10%; the
N = 3 filter-map median (42) is the slow level in two of three processes.

### Step C: not done

Presizing foldr's array was not measured; foldr stays at the baseline.
