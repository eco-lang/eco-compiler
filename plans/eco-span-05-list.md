---
status: not-started
updated: 2026-12-02
---

# eco.span 05: List on spans

**Outline.** Series: `plans/eco-span-*.md`. Design: `design_docs/span-fusion.md` §3.2,
§3.4–§3.6. Depends on plans 01 and 03 (64-bit spans, boxed reads, the callback tiers), and on plan 02 (every
list node of a primitive element type has that kind, so chunk spans need no mixed-kind handling). It does not
depend on plan 04.

## Goal

Treat a chunked list (HEAP_037–040) as a chain of spans, and move the list templates onto the span
ops. In particular, replace `eco.list.map`'s forward template with the segmented, foldr-order
`List.map`. That template needs no `Debug`-freedom licence, so every `List.map` specialization can use
it, with LSS choosing only the call form.

## Scope

**In:**
- **`JsArray.initializeFromList`** (moved from plan 03, 2026-12-03): it takes no callback, walks a list
  (`RootedListCursor`, `elm-kernel-cpp/src/core/JsArray.cpp:6-65`) and returns `(array, rest)`, where the
  rest may be a fresh chunk view; a template needs this plan's chunk spans and plan 03's array builder.
- **The `chunk` family of the unified span vocabulary** (`design_docs/span-fusion.md` §3.3a; see
  §Span vocabulary below): a cursor over one `ConsChunk` run, and `eco.span.for_each` over a spine, chunk
  runs in order, with a lone `Cons` cell as a span of length 1.
- **The segmented `List.map`:**
  1. a checkpoint walk records one position every `listBackingMaxElems()` elements, in about n / C
     scratch entries;
  2. segments are processed from last to first, each a `ListBacking` builder filled back to front;
  3. each segment is finished and linked into a `ConsChunk` whose `next` is the segment after it.

  Callbacks therefore run in elm/core's `foldr` order, last element first. Lists below four elements
  use plain cons cells, as `eco_scratch_finish_fwd` does.
- **`List.map2`–`map5`** as N-input variants of the same template.
- **`List.fromArray` and `List.toArray`** as span copies between `ElmArray` and list backings.
- **Re-expressing the list passes** on spans:
  - `EcoListCursor`'s `(node, idx)` walks become cursors over chunk spans;
  - `EcoListTemplate` Phase 3 (the `eco.list.map` expansion) is replaced;
  - Phases 1 and 2 (scratch-stack capture of Elm-source cons loops) move to the span builder where
    that is a simplification. Otherwise they are left alone and the plan says why.

**Out:**
- `sortBy`/`sortWith`: the survey's generated merge sort, a separate plan;
- multi-member entry dispatch and MLIR-level callback inlining: measured follow-ups after this plan;
- narrow-element list chunks and no-op String → `List Char` conversion (design §6).

## Span vocabulary (2026-12-03)

This plan fills the `chunk` cells of the op × family matrix in `design_docs/span-fusion.md` §3.3a; it needs
plan 03's follow-up step A (the cursor type carries the family, access ops take `%buf`) and reuses the array
family's `copy`, `extract` and `fill` from plan 03's step B.

- **Cursor:** `!eco.span.cursor<chunk, int|float|char|boxed>` over one run `[offset, offset + k)` of a
  `ListBacking`, the index representation with a resolved base (SPAN_004, SPAN_007). It replaces the
  `eco.span.view {chunk}` of the original sketch.
- **Generic ops, chunk cells:** `cursor`, `length`, `alloc` (a `ListBacking`), `finish` (`ListBacking.hd`),
  `read` / `write`, `load` / `store` (`published` for a published backing; the back-to-front fill is `store`
  at `n - 1 - i`), `copy` (`take` / `drop` runs, `append`, `List.fromArray` / `toArray` between the `array` and
  `chunk` families of one element kind), `extract`, `fill` (`List.repeat`), `for_each` over chains (`reverse`
  for `foldr` order).
- **No chunk-specific ops.** `ConsChunk` linking stays in the builder protocol of §3.4.
- Tests: the span-codegen matrix fixtures gain a `chunk` row (mixed spines, shared backings, a walk across a
  minor GC).

## Phases

### P1. Chunk spans

- `eco.span.cursor` over a chunk run (§Span vocabulary): the backing, `[offset, offset + k)`, the kind from the
  cursor type.
- `eco.span.for_each` over a spine, stepping `next`.
- Fixtures over:
  - mixed spines of cells and chunks;
  - chunks that share a backing;
  - a walk across a minor GC.

### P2. Builders written by compiled code across collections

- `eco.span.alloc {ListBacking}` with back-to-front `write` and `finish` setting `hd`.
- This is the first `ListBacking` builder written by compiled code while allocation goes on. Today
  every list chain is filled with no allocation in between (`listChunkChain` with
  `ListChainWriter`). Add:
  - a `SPAN_*` invariant row amending HEAP_BUILDER_003's scope to compiled code;
  - GC-pressure fixtures: a minor GC in the middle of a segment, a segment surviving several minors, a
    callback that throws `Debug.todo` partway through.
- Region mode copies builders at every minor. Bound the cost with one live backing of at most
  `listBackingMaxElems()` elements at a time.

### P3. The segmented `List.map`

- **Replace the licensed forward `eco.list.map`.** Keep the op name, and give it the segmented
  expansion and the callback description of plan 03.
- **Remove what the licence needed:**
  - `MapTemplate`'s `Debug`-freedom licence and the D-4a dependency (`design_docs/debug-log-ordering-policy.md`);
  - the `list.mapTemplate` and `ECO_LIST_MAP_EXPAND` switches;
  - the CGEN_078 licence clause.

  Retire or amend each with its invariant row.
- **Measure before defaulting it on**, against the default `foldr` lowering:
  - the per-tier site counts (in August, 72 % of specs were declined for their lambda set; now they
    take the unknown-callback tier);
  - wall time, and the GC counters for retention.
- `map2`–`map5` follow once `map` is in.

### P4. Conversions and the cursor pass

- `List.fromArray`/`toArray` as span copies.
- `EcoListCursor` re-expressed on chunk spans. Its markers and their pre-RS4GC expansion become the
  span lowering's boxed-read path from plan 03.

### P5. Invariants and docs

- Update CGEN_078, HEAP_037–040 where they describe how list chunks are walked, and the `SPAN_*` rows.
- Update `plans/list-map-mlir-template.md` with a note that this plan supersedes its licence.
- Update `design_docs/theory/runtime/data-structures.md` and `theory/compiler/mlir-generation.md`.

## Tests and measurement

- **Fixtures:** chunk spans, builders across GCs, `Debug.todo` mid-segment.
- **E2E:**
  - the existing List and `ListMapTemplate*` tests;
  - `Debug.log` order under `List.map` against stock Elm, now for every callback, not only licensed
    ones;
  - `CHECK-MLIR` cases per tier.
- **Benchmarks:** `ListMap`, `ListFold`, `ListFilter`, `ListOrigin`, `KernelCallbacks`, `HotLambda`,
  `Sort`, `ShuffleSort`, `WordFreq`.
- **The compiler's own wall time** (`benchmarks/fe-opt-loop.md` self-compile). The compiler is
  map-heavy, so this is the largest single workload for the template.
- **Gate:** the full gate, `bootstrap` with the template on, and the heap-validate gate at the end.

## Risks

- **GC safety of compiled-code builders (P2).** This is the main correctness risk of the series, so P2
  lands and is gated before P3 uses it.
- **Wall time may stay flat.** The August template moved neither retention nor wall time. The new
  reach comes from the licence-free order and the unknown-callback tier, so judge the plan on per-tier
  counts and GC counters as well as wall time, as kernel-opt 14 and the `List.map` template were.

## Done when

- Every `List.map` specialization lowers through the segmented template.
- `MapTemplate`'s licence and the related switches are removed.
- `EcoListCursor` works on spans.
- The gates are green.
- The benchmarks and the self-compile time are recorded against the default lowering.
