# R3: list-take-drop (and the list workloads that share its cause)

Research agent R3, 2026-12-14. Research only: nothing in the product tree was changed. Harnesses,
patched runtime sources and raw results are in `research6/R3-method/` (listed at the end).

## Summary

- **The workload.** `list-take-drop` runs 1,500 rounds. Even rounds compute `List.sum (List.take
  10000 chunked)`; odd rounds compute `List.sum (List.drop 10000 cells)`. Both inputs are 20,000 Ints
  held in top-level constants. It uses no `++` and no `reverse`.
- **The ratio on the final tree.** Native takes 12 ms. The JVM takes 103 ms with the default warm-up
  and 129 ms steady, so the ratio is 10.75 steady and 8.6 default. In the earlier run it was 133 ms
  steady (11.08). The figure did not really move: both "steady" medians fell into an episodic slow mode
  of about 130 ms. The fast mode is about 101 ms. See §5: it is neither JIT nor GC.
- **What native does.** Natively **both inputs are dense chunks**. `chunked` comes from
  `List.range`. `cells` is built by a `List.foldl` cons loop, which `EcoListTemplate` Phase 1 rewrites
  into a scratch-stack build, so it ends up chunked too. The workload description ("a cons spine") is
  stale. Native's costs, per operation:
  - `take`: an O(1) length check (the chunk's `len`), then a copy of 10,000 unboxed `i64`s into 20
    bump-allocated 4 KB backings, about 80 KB.
  - `drop`: O(1), one 32-byte chunk view.
  - `List.sum`: a tight loop over contiguous `i64`s, at about 0.33 ns per element.
- **What the JVM does.** Every JVM list is a spine of 24-byte `ConsJ` cells. Walking one is a
  dependent pointer chase at about 1.5 ns per element, about 5x native's array loop. On top of that,
  `ListOps.take` adds about 60% avoidable cost:
  - it walks the **whole input** once to compare `n` with the length;
  - it walks `n` cells into a growing `ArrayList` (169 KB of garbage per call);
  - it rebuilds the cells back to front through `withTail`.

  That comes to 409 KB allocated per call against 240 KB of result. As a side effect, `List.take k`
  of a long list costs O(length), not O(k). A new probe, `r3-take-small` (20,000 rounds of two takes
  of 3-40 elements from 20,000-element lists), runs in **3 ms natively and 1,356 ms on the JVM (450x)**.
- **The prototype.** The best route is forward construction: copy each cell and link it by writing its
  predecessor's `tail` before the list is published. That requires `Cons.tail` to be non-final.
  Measured steady (10 warm-up, 11 runs, 3 processes each):

  | workload | before | after |
  |---|---:|---:|
  | list-take-drop | 101 ms | 57 ms |
  | list-append | 94 ms | 59 ms |
  | r3-take-small | 1,356 ms | 4 ms |

  Applied to the map family's `ListBuilder`, the same technique also gives:

  | workload | before | after |
  |---|---:|---:|
  | list-indexed-map | 53 ms | 25 ms |
  | list-map-cons | 75 ms | 45 ms |
  | list-filter-map | 46 ms | 29 ms |
  | list-short | 48 ms | 35 ms |
  | cb-list-accessor | 135 ms | 88 ms |
  | hot-lambda | 73 ms | 53 ms |
  | list-map | 28 ms | 15 ms |
  | dc-list-mapn | 32 ms | 19 ms |

  A variant that keeps `final` and only removes the length walk (`patch-min`) gives list-take-drop
  101 → 73 ms.
- **What remains.** list-take-drop stays about 4.7x native (57 against 12 ms) after the fix. The rest
  of the gap is native's chunked representation: an O(1) `drop` and length, and array-speed walks.
  The JVM has only cons cells, and closing that gap would need a chunk node in the JVM list
  representation (§7, not recommended now).
- **The coordinator's `Rt.getTag` lead is worth nothing here.** The only `getTag` in the hot path is
  the rounds loop's end-of-list test: one call per round, 1,500 per 100 ms run, so under 0.02%. The
  hot loops (`List_foldl_$_694`, `ListOps.take`/`drop`) already test `instanceof Cons`.

## 1. What the loop does

Source: `examples/benchmarks/src/ListSpans.elm`, `benchTakeDrop`, registered in `Bench.elm` as
`list-take-drop` with size 1500 at both sizes. The inputs:

- `m = 20000`, `h = m // 2 = 10000`.
- `chunked = List.range 1 m`.
- `cells = List.foldl (\x acc -> x :: acc) [] (List.range 1 m)`, which is `m .. 1`.

Each of `rounds size f` rounds `r` computes:

- `List.sum (List.take h chunked)` when `r` is even;
- `List.sum (List.drop h cells)` when `r` is odd.

Each round sums the Ints `1 .. 10000`. Only `List.take`, `List.drop` and `List.sum` (a `foldl` with
`(+)`) run. No `++` or `reverse` is involved, so the first-pass note's mention of `append`/`reverse`
does not apply to this workload. It does apply to `list-append` and `list-reverse` (§8).

**On the JVM** (`javap` of the final-tree `bench.jar`, md5 `c2421cb1…`):

- `Bench_lambda_2983$cap(JJ)J` calls `P4.List_take_$_2510` → `ListOps.take(J,Object)`, or
  `P0.List_drop_$_146` → `ListOps.drop`. It then calls `P1.List_foldl_$_694`.
- `List_foldl_$_694` is the inline typed fold: `instanceof Cons`, `checkcast ConsJ`, `getfield head:J`,
  `Basics_add(JJ)J`, `getfield Cons.tail`. It does not box and calls no closure.
- The rounds loop `_tail_mono_inline_4864_48549$cap` calls the lambda through its direct static
  method.

There are no megamorphic calls and no boxing of Int elements. Lists are `ConsJ` (typed `long` head).
The only virtual call in the hot path is `Cons.withTail` inside `ListOps.copyCells`, and it is
monomorphic here (always `ConsJ`). There is no recursion.

## 2. Native

**Inputs are chunked.** In the native MLIR (`eco make --text-mlir`), `R3Lists_cells` and
`ListSpans_cells` are a CAF calling a `_tail_mono_inline_*` tail loop that conses onto an accumulator.
That is exactly the `scf.while` cons-accumulator loop that `EcoListTemplate` Phase 1 rewrites into
`eco_scratch_push_scalar` / `eco_scratch_finish`, which builds a dense chunk
(`runtime/src/codegen/Passes/EcoListTemplate.cpp`, header comment). Measured evidence, native ms at
1,500 rounds:

| probe | native ms |
|---|---:|
| `List.sum chunked` | 9 |
| `List.sum cells` | 9 |
| drop on `cells` | 5 |
| drop on `chunked` | 5 |

`list-length` runs in 0 ms for both inputs, which is possible only if `length` is O(1), that is, if
both lists are chunks (`lengthOf`: leading cons cells plus the first chunk's `len`).

**The templates** (`runtime/src/codegen/Passes/EcoSpanTemplate.cpp`, `ListTemplateExpander`):

- **`take`** (line ~1839): `n <= 0` gives Nil. `n >= lengthOf(list)` gives the list itself, and on a
  chunk this is O(1). Otherwise `copyOnto` builds forward in segments of `kSegment = 510` elements.
  Each segment is an inline bump allocation of 16 + 8 × 510 = 4,096 bytes (`eco.span.alloc`), filled
  with unboxed `i64` loads and stores in a counted loop. The segments are then linked newest-to-oldest
  into chunk views (`link`). For 10,000 elements that is 20 backings, about 82 KB. The native GC
  statistics agree: 790 MB reclaimed over 14 runs × 750 takes is about 75 KB per take, against 409 KB
  on the JVM today.
- **`drop`** (line ~1851): walks leading cons cells. On reaching a chunk, it returns Nil if `n >= len`,
  else **one chunk view** at `offset + n` (32 bytes). Nothing is copied or walked.
- **`List.sum`** is `eco.list.foldl` with callee `(+)`, expanded inline. Over a chunk run it is a
  counted loop over contiguous `i64`s: 10,000 elements in about 3.3 µs, about 0.33 ns per element.

Native per round: about 12.7 µs for a take round (copy plus sum) and about 3.3 µs for a drop round
(sum only). That gives 750 × 12.7 + 750 × 3.3 = 12 ms, which matches.

Native has no destination-passing or tail-modulo-cons for cons cells in this path. Its technique is
**chunked list representation**: forward segment builds, O(1) views for `drop` and length, and array
loops for folds. Allocation is the bump nursery (inline 4 KB allocations). There is no fusion of
`take` with `sum` or with `++`.

## 3. JVM: where the time goes

New probe workloads in a copy of the suite (`R3-method/R3Lists.elm`, built with the same native `eco`
f00e487c and the same Stage-1 `guida.js`/`eco-jvmc` as the final tree). Median ms over 11 runs,
1,500 rounds, steady 20:15 unless noted:

| probe | native | JVM default | JVM steady | per element, JVM |
|---|---:|---:|---:|---:|
| list-take-drop | 12 | 103 | 101 | |
| take 10,000 of `chunked`, summed (every round) | 19 | 153 | 155 | |
| take 10,000 of `cells`, summed | 19 | 164 | 164 | |
| drop 10,000 of `cells`, summed | 5 | 51 | 51 | 1.7 ns (2 × 10,000 cells walked) |
| `List.sum` of 20,000 (either input) | 9 | 54 | 54 | 1.8 ns |
| r3-take-small (20,000 rounds, two takes of 3-40 from 20,000-element lists) | 3 | 1,356 (3/11) | | |

The JVM's cost per take round is therefore about 100 µs, against 13 µs natively. The current
`ListOps.take` (`jvm/runtime/src/eco/runtime/ListOps.java:869`) does three things:

1. It calls `length(list)`, which walks all 20,000 cells only to decide `n >= length`. That is 2x
   the necessary walking, and O(length) for any `n`, which is the 450x of r3-take-small. Native avoids
   it because a chunk's length is O(1); on a cons spine the walk can simply stop after `n` cells.
2. It walks `n` cells into an `ArrayList<Cons>` grown from 10 elements. JFR in the earlier run already
   showed `ArrayList.grow` as a top frame (143 of 1,125 samples).
3. It runs `copyCells`, which builds back to front through `withTail` (150 samples on
   `ConsJ.withTail`).

The `drop` cost is `ListOps.drop`'s walk of 10,000 cells. That is already minimal for a cons list;
the gap to native there is the representation (an O(1) view natively).

**Allocation volume.** Measured with `com.sun.management.ThreadMXBean.getCurrentThreadAllocatedBytes`
in the harness, which uses the real runtime classes:

| | per take | per 1,500-round run |
|---|---:|---:|
| current | 408,880 B (240,000 B of result cells plus 168,880 B of `ArrayList` arrays) | 307 MB |
| forward build | 240,000 B | 180 MB |
| native | about 80 KB | about 56 MB |

`take` does **not** build a reversed list and then reverse it. It does build an intermediate
`ArrayList` and then the cells, which is a double allocation.

**No boxing, no megamorphism, no recursion** (§1). Each `ConsJ` is 24 bytes (12-byte header, 4-byte
compressed tail, 8-byte `long`), the same as a native cons cell. Natively, though, the elements of a
chunk take 8 bytes each.

## 4. JVM micro-harness: the take variants

`R3-method/TakeBench.java` (package `r3`) runs the same loop over the real `eco.runtime` classes from
the final-tree `bench.jar`. It reproduces the alternation, the inputs and the `List_foldl` sum shape,
and checks every variant against `ListOps.take` at n ∈ {-1, 0, 1, 3, h, m-1, m, m+5}, including
returning the same object when `n >= length`. One JVM process runs per variant; the figures are the
median of 15 runs after 20 warm-up runs, in ms per 1,500 rounds.

| variant | both | take only | drop only | alloc per take |
|---|---:|---:|---:|---:|
| t0: `ListOps.take` as built | 90-96 | 139-147 | 44 | 409 KB |
| t1: no length walk (stop after n), `ArrayList` | 73 | 115 | 44 | 409 KB |
| t2: reach check, exact `Cons[n]`, `withTail` backwards | 76 | 106 | 44 | 280 KB |
| t3: reach check, `long[n]` heads, `new ConsJ` backwards | 79 | 115 | 44 | 320 KB |
| **t4: one pass, forward, writing the fresh cell's tail** | **54** | **64** | 44 | 240 KB |
| t5: reach check, then forward | 72 | 81 | 44 | 240 KB |

Findings:

- Every extra walk of the spine costs about 15 µs per 10,000 cells. Single-pass forward
  construction is the only variant that walks the input once and allocates only the result.
- The array-buffer variants (t2, t3) are no better than simply dropping the length walk (t1). The
  buffer costs as much as it saves. A typed `long[]` buffer is worse than a `Cons[]` one, because it
  is twice the bytes under compressed oops.
- When `n >= length`, t4 returns the list itself but leaves up to `length` copied cells as garbage,
  so its cost is O(min(n, length)), the same order as native's `lengthOf` on a cons spine. Avoiding
  that garbage by checking the reach first (t5) costs a second walk.

## 5. Warm-up, "steady slower than default", and GC

The final-tree table has default 103 ms and steady 129 ms. Its `results.json` shows steady
`fastestMs` 99, while the median was 129, so the steady samples were mostly slow.

With a copy of `Bench.elm` that also prints every sample (`samplesMs`, `R3-method/Bench.elm.diff`)
and 8 processes at steady 20:15, the JVM has **two discrete levels**: about 101 ms and about 133 ms.
Slow episodes start and end mid-process and last 1 to 15 timed runs. For example, run 4 had
`…,102,103,134,134,135,135,133,127`, and one process stayed at 133 for all 15 runs. A steady median
lands on the slow level whenever an episode covers the middle of the timed runs.

These causes are ruled out:

- **JIT.** `-XX:+PrintCompilation` shows `ListOps.take`/`drop` (C2) and the fold compiled by about
  0.16 s. After 2.5 s only `EventLoop`/`Task` level-3 compiles happen at exit; no deoptimisation and
  no recompilation coincide with the episodes.
- **GC count.** G1 made 31 pauses over 35 runs. `-Xms4g -Xmx4g` (6 pauses) and `-XX:+UseSerialGC
  -Xmn1g` (12 pauses) gave medians of 100-101, but single processes are not conclusive.
- **GC parallel copying scattering the CAF spines.** `-XX:ParallelGCThreads=1` still showed full slow
  episodes (one process at 133 throughout), and so did `-XX:MaxTenuringThreshold=0`.
- **vCPU speed.** Pinning the harness's drop loop to each of the 12 vCPUs in turn gave 44-47.6 ms on
  every vCPU. Pinning the benchmark to vCPUs 8-11 reduced the episodes but did not remove them.

Native, timed in the same windows, is a flat 11-13 ms. The JVM loop is a dependent-load pointer chase,
which is far more sensitive to cache and memory interference (from the host VM and from other agents'
untimed work, since load averages reached 1.9) than native's contiguous array loop. I think this
environmental sensitivity explains the episodes, but I could not prove it.

**Conclusion.** The default-versus-steady difference for this workload is noise from a two-level
effect, not warm-up. The honest steady figure is about 101 ms (ratio about 8.4), with about 30%
episodic excursions.

**GC options** (steady 20:15, one process each; median ms):

| options | median | GC pauses |
|---|---:|---:|
| default (G1) | 103 | 31 |
| `-XX:+UseSerialGC` (small young generation) | 119 | 4,707 |
| `-XX:+UseParallelGC` | 105 | 64 (bimodal) |
| `-XX:ParallelGCThreads=1` | 100 | 31 |
| `-Xmn1g` | 103 | 10 |
| `-Xms4g -Xmx4g` | 101 | 6 |
| `-XX:+UseSerialGC -Xmn1g` | 100 | 12 |

GC is therefore not this workload's problem under G1's default sizing, which is what `run.mjs` uses.
Only the E2E runner's `-XX:+UseSerialGC` with its default small young generation costs about 15%.
Cutting allocation (§6) helps that case most.

## 6. Prototype: forward construction (and the cheap fix)

**Patched runtime** (`R3-method/patch-forward/`, compiled against the final-tree jar and placed ahead
of `bench.jar` on the classpath; the program's bytecode is unchanged):

- **`Cons.tail`** is `public Object tail`, not `final`. Every read stays a `getfield`. HotSpot does not
  trust instance `final` fields (no `TrustFinalNonStaticFields` outside records and hidden classes),
  so reads compile the same.
- **`ListOps.take`**: Empty when `n <= 0`. Otherwise one forward pass: `head = first.withTail(NIL)`,
  then for each next cell `cell = c.withTail(NIL); last.tail = cell; last = cell`. When the walk ends
  within `n` cells it returns `list` itself.
- **`ListOps.copyOnto(a, b)`**: the same forward copy of `a` in front of `b`. `Rt.listAppend` uses it
  instead of `ArrayList` plus `copyCells`.
- **`ListBuilder`** (the inline map, `indexed_map`, filter, `filter_map`, `mapN` and foldr templates)
  makes each cell as elements are added and links it forward. `build*` returns the head. The `get*`
  methods, which foldr reads backwards, materialise an array from the cells; that is a prototype
  shortcut and explains the foldr regression below.

**Patched runtime, cheap variant** (`R3-method/patch-min/`): only `ListOps.take`. It does one walk of
at most `n` cells into an `ArrayList`, returns the list itself if the walk ends, and keeps `Cons.tail`
final.

**Results.** Median ms, steady (10 warm-up, 11 runs). Each JVM cell lists three separate processes.
Native is one process at the same size. The sizes are the suite's default (JavaScript) sizes, which
for the ListSpans workloads equal the native sizes.

| workload | native | JVM as built | `patch-min` (take only) | take + append forward, old `ListBuilder` | full forward prototype | ratio before → after |
|---|---:|---:|---:|---:|---:|---|
| list-take-drop | 12 | 102 / 101 / 100 | 76 / 72 / 73 | 57 / 57 / 56 | 58 / 56 / 57 | 8.4 → 4.7 |
| r3-take-chunked (take every round) | 19 | 164 / 155 / 165 | 100 / 105 / 105 | 72 / 72 / 72 | 79 / 73 / 80 | 8.5 → 3.8 |
| r3-take-small (3/11) | 3 | 1,356 | | | 4 | 450 → 1.3 |
| list-append | 17 | 94 / 95 / 94 | 93 / 94 / 94 | 59 / 59 / 59 | 61 / 60 / 59 | 5.5 → 3.5 |
| list-map-cons | 40 | 72 / 75 / 81 | 76 / 73 / 73 | 72 / 73 / 78 | 45 / 45 / 44 | 1.9 → 1.1 |
| list-indexed-map | 20-28 | 54 / 53 / 52 | 54 / 52 / 54 | 53 / 44 / 57 | 25 / 25 / 25 | 2.1 → 1.0 |
| list-filter-map | 39 | 55 / 45 / 46 | 48 / 36 / 52 | 48 / 52 / 48 | 28 / 29 / 29 | 1.2 → 0.74 |
| list-short | 51 | 49 / 47 / 49 | 49 / 48 / 45 | 43 / 48 / 48 | 35 / 38 / 35 | 0.96 → 0.69 |
| list-map (size 2,000,000) | 21 | 29 / 27 / 29 | | | 14 / 15 / 15 | 1.3 → 0.71 |
| list-filter | 20 | 22 / 13 / 19 | | | 17 / 18 / 15 | noisy, about 0.9 → 0.85 |
| dc-list-mapn | 20 | 33 / 30 / 32 | | | 19 / 19 / 23 | 1.6 → 0.95 |
| cb-list-accessor | 81 | 135 / 134 / 135 | | | 85 / 93 / 88 | 1.67 → 1.09 |
| cb-list-map2-kernel | 68 | 108 / 103 / 102 | | | 87 / 91 / 87 | 1.5 → 1.28 |
| hot-lambda | 59 | 74 / 71 / 73 | | | 50 / 53 / 55 | 1.24 → 0.90 |
| list-reverse | 24 | 72 / 92 / 72 | | | 72 / 75 / 73 | unchanged (bimodal) |
| list-foldr | 63 | 105 / 105 / 105 | | | 136 / 135 / 134 | prototype artifact, see below |

Observations:

- `reverse` already builds in one pass with one allocation per cell, so it does not change. Its
  77-versus-105 spread between processes (seen in an earlier run) is the same two-level effect as §5,
  and it appears with and without the patch.
- The foldr regression comes from the prototype's `ListBuilder.get*` materialising cells and then an
  array. A real change keeps foldr on an array builder (§9 R1), so foldr stays at 105.
- All patched programs pass their own checks (`ok: true`; the harness also compares against
  `ListOps.take` at the edge lengths). The JVM E2E tier was not run, since this is research.
- `javac -Xlint:all` on the prototype gives two redundant-cast warnings in `ListBuilder`, which are
  trivial to fix.

**Invariants and memory model.**

- JVM_REP_004 and `shapes.md` §1 item 2 state "`Cons.tail` a final Object field of the base". Both
  need an amendment, in the same way as JVM_CLOSURE_002 already allows "non-final sibling fields
  written after construction, before publication".
- The Java memory model's final-field guarantee matters only for publication through a data race.
  JVM_SCHED_002 confines every Elm value to the eco thread; service threads exchange plain data through
  the completion queue, which provides a happens-before edge. So a tail written before the list leaves
  the builder is safe.
- The rule to add is: *a cell's tail is written only by the runtime builder that allocated it, only
  before that builder returns the list, and never after the cell is reachable from Elm code*. A guard
  script could enforce it by grepping for `.tail =` outside `ListOps`, `ListBuilder` and `Rt`.
- Native neutrality is complete: nothing native, no compiler change.
- Generated bytecode is unaffected, because `getfield Cons.tail` resolves the same way. Jars built
  before the change still verify and run.
- On AArch64, dropping `final` also removes nothing from the constructors' release barrier, because
  `head` stays final. That is neutral.

## 7. Could native's technique itself be carried over?

The remaining 4.7x on list-take-drop comes from two things:

- **`drop`** walks 10,000 cells (about 15 µs per round) where native makes one view.
- **Every walk** costs 1.5-1.8 ns per element against about 0.33 ns natively.

Reaching native would need chunk nodes on the JVM: a `ConsChunkJ(long[] backing, int off, int len,
Object next)` beside the cells, with `take`, `append`, `concat` and `reverse` building chunks, `drop`
and `length` O(1), and the fold and map templates looping over the backing.

That is the native design, and native's own history shows its cost: every `x :: rest` pattern match in
generated code, and every kernel or walker that reads `Cons.tail` with `getfield` (JVM_SHAPE_004), must
then handle a chunk. That needs a view allocation per `uncons` of a chunk (the "eco-bugs #6" cost that
made native keep the map family on cons cells; `plans/eco-span-05-list.md`, Implementation). On the JVM
it would also break the "every list cell is a `Cons`" assumption that the strict typed sites rely on.

The effort is large (eco-jvmc projection lowering, `Rt`, `Structural`, `Printer`, every kernel that
walks lists, and the box census) and the risk is high. The win is limited to the synthetic span
workloads. I do not recommend it now. If it is ever done, the "chunk only for the results of `take`,
`append`, `concat` and `reverse` of Int/Float lists, with uncons of a chunk producing a cell" variant
would be the place to start.

A **`sum (take n xs)` fusion** (a fold over the first `n` elements with no allocation) would beat
native on this one workload. Native does not do it, and the pattern is rare in real code. Not
recommended.

## 8. Other list workloads over 1.3 on the final tree

Steady ratios from `benchmarks-native-vs-jvm.md`, final-tree lists table. The question for each is
whether it shares the cause and would move.

| workload | final steady | cause | moves with forward build? |
|---|---:|---|---|
| list-take-drop | 10.75 | length walk, `ArrayList` copy, then cons-versus-chunk walks | yes: 101 → 57 ms (about 4.7x); the rest is representation |
| list-append | 5.47 | `Rt.listAppend` copies through an `ArrayList`; walks 20,000 cells for the copy plus 40,000 for the sum | yes: 94 → 59 ms (5.5 → 3.5x); the rest is representation |
| list-reverse | 2.92 | `reverse` is already optimal on cons cells; pure cons-versus-chunk gap (native fills chunk backings backwards) | no |
| list-indexed-map | 1.86 | `ListBuilder` growth arrays, then cells back to front | yes: 53 → 25 ms (about 1.0x) |
| list-map-cons | 1.82 | same `ListBuilder` cause | yes: 75 → 45 ms (about 1.1x) |
| list-foldr | 1.67 | `ListBuilder` heads array, then a backwards fold; native records one entry per chunk | not by this change; a smaller win would be presizing the array when the length is known; I did not measure it |
| list-walk-map / list-walk-take | 1.92 / 1.57 | a hand-written recursive dot product over 384-element `List Float`s; native walks cons cells too, so the gap is the walk code shape, not take/append | no (unchanged in the A/B: 141/143 → 142/135) |
| list-length † | 182 | O(1) chunk length natively (0 ms) versus a walk | no (representation) |
| cb-list-accessor | 1.59 | the map template's `ListBuilder` | yes: 135 → 88 ms (about 1.1x) |
| cb-list-any-kernel | 2.14 | a walk with a callback per element | no (not measured) |
| cb-list-map2-kernel | 1.26 | `mapN` builder | partly: 103 → 88 ms (about 1.3x) |

The lists category geomean (2.14 steady) would fall noticeably. Five of its 15 rows move to about 1x,
and take-drop and append roughly halve. Outside the category, `list-map`, `dc-list-mapn`, `hot-lambda`,
`list-short` and `list-filter-map`, already at or below parity, gain a further 25-50%.

## 9. Recommendations (ranked)

1. **R1: forward construction for list results.** Make `Cons.tail` non-final; amend JVM_REP_004 and
   `shapes.md` §1.2 with a write-before-publication rule and add a grep guard. Rewrite:
   - `ListOps.take` (one pass, stop at `n`, the list itself when it ends);
   - `ListOps.concat`, `Rt.listAppend` and `eco.kernel.elm.List.take/append/concat`, as a forward
     copy onto the shared tail;
   - `ListBuilder` as a forward cell builder for map, `indexed_map`, filter, `filter_map` and `mapN`.

   In eco-jvmc's `EcoToJvmList.cpp`, foldr's builder must keep an array (a separate small class, or a
   `ListBuilder` constructor flag), because foldr reads the elements backwards.

   - Gain: list-take-drop 101 → 57 ms, list-append 94 → 59, list-indexed-map 53 → 25, list-map-cons
     75 → 45, cb-list-accessor 135 → 88, list-map 28 → 15, hot-lambda 73 → 53, `List.take k` of long
     lists O(k).
   - Effort: about 1-2 days, runtime plus a few lines in eco-jvmc.
   - Risk: low to medium. It touches an invariant; the E2E, stress and bootstrap gates must be run; it
     is native-neutral.
2. **R2 (if R1 is declined or delayed): the cheap take fix (`patch-min`).** Stop the length walk after
   `n` cells and presize the `ArrayList`, keeping `final`.
   - Gain: list-take-drop 101 → 73 ms, r3-take-small 450x → O(k), list-append unchanged.
   - Effort: an hour.
   - Risk: very low; no invariant changes.

   It also fixes the asymptotic bug, which I consider a correctness-of-performance issue for real
   programs: `List.take 10 bigList` is O(length) today.
3. **R3: benchmark hygiene.** Report JVM steady figures for latency-bound list workloads with their
   sample spread (`samplesMs`), or as the minimum of several processes. A two-level episodic effect of
   about 30% (§5) turned 101 ms into 129 ms in the final-tree table. Also correct the ListSpans
   description: `cells` is chunked natively, not a cons spine (the `EcoListTemplate` Phase 1 rewrite),
   so every ListSpans row compares native chunks with JVM cons cells.
   - Effort: trivial.
   - Risk: none.
4. **Not recommended now:**
   - JVM chunk nodes (§7): about 4.7x → about 1.5x on take-drop, large effort, high risk.
   - `Rt.getTag` → `== Empty.INSTANCE` for list-end tests: worthwhile elsewhere (per the bytes-frame
     agent), but **about 0% here**. The rounds loop is its only use in this workload (1,500 calls per
     run of about 100 ms); the hot loops already use `instanceof Cons`.
   - GC tuning: G1 defaults are already fine here.

## Method files (`research6/R3-method/`)

- `R3Lists.elm` holds the probe workloads (`r3-take-chunked`, `r3-take-cells`, `r3-drop-cells`,
  `r3-drop-chunked`, `r3-sum-chunked`, `r3-sum-cells`, `r3-take-small`). `Bench.elm.diff` registers
  them and adds `samplesMs` to the JSON. Built in `/tmp/jvm6/R3/proj` with
  `/tmp/jvm5/bench/tools/eco-native` (md5 f00e487c) and `eco-js.sh` (the final tree's Stage-1 compiler,
  `eco-jvmc` and runtime), with a private `ECO_HOME`.
- `TakeBench.java` is the micro-harness (§4); the `t4`/`t5`/`t6` variants need `patch-forward/Cons.java`
  on the classpath first.
- `patch-forward/` (`Cons.java`, `ListBuilder.java`, `ListOps.diff`, `Rt.diff`) is the full prototype;
  `patch-min/ListOps.diff` is the cheap fix.
- `runab.sh`, `runcp.sh` and `rungc.sh` are the A/B, multi-process and GC-option drivers. Every timed
  run held `flock /tmp/jvm2/heavy.lock`.
- `results/` holds the raw outputs:
  - `split1.txt` (§3), `harness1.txt` (§4);
  - `gc-sweep-orig.txt`, `gc-threads.txt`, `printcompilation-samples.txt`, `percpu.txt`, `pin.txt` (§5);
  - `ab-default-1.txt`, `ab-steady.txt`, `ab-steady2.txt`, `ab-reverse.txt` (§6).
- Machine: 12-vCPU VM, i5-12600H, JDK 27.0.1.1+4, G1 default unless stated, `bench.jar` runtime
  classes identical to the final tree (`ListOps`, `Cons`, `Rt` class files match the final-tree jar).
