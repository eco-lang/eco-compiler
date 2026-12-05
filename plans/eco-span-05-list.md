---
status: done
updated: 2026-12-04
---

# eco.span 05: List on spans

**Implementation-ready (2026-12-03).** Series: `plans/eco-span-*.md`. Design: `design_docs/span-fusion.md`
§3.2, §3.4–§3.6. Depends on plans 01–03 (64-bit spans, boxed reads, callback tiers, index cursors with a
resolved base, kinds on every list node) and borrows plan 04's template shape (an outer loop over pieces
around an unchanged inner span loop) and its backend read reuse. An adversarial review (2026-12-03) found
five errors and twelve gaps in the intermediate version; each is fixed below and listed in §Review.

## Goal

Compile the List operations that matter to MLIR templates over chunked lists (HEAP_037–040), so that a
list walk or build is loads, stores, inline allocation and inlined callbacks, with no runtime call on the
hot path when the callback is known. `eco.list.map` loses its `Debug`-freedom licence and becomes a
forward template every `List.map` specialization uses.

## Decisions

- **D1. Order.** Callback order is not matched to elm/core except for folds (SPAN_014, user rule): `map`,
  `map2`–`map5`, `indexedMap`, `filter` and `filterMap` call forward for any callback, `Debug` or not.
  `foldl` goes forward and `foldr` backward because their results depend on it.
- **D2. No C++ in the templates.** A template's walk, reads, writes, allocation and linking are inline.
  What remains is (a) the allocation slow path when the nursery is full (`eco_alloc_inline_slow`, which may
  collect), and (b) the generic apply of a callback that no stamp names (`eco.papExtend`, SPAN_006): an
  unknown callback keeps its per-element call, as on every other template.
- **D3. Forward build in segments of at most K = 510 elements.** K makes a backing exactly 4096 bytes
  (16 + 8 × 510), the largest size inline allocation supports (HEAP_034(a)); it is a compile-time
  constant, unlike `listBackingMaxElems()` (about 1021, read from the heap config). Per segment:
  1. **Size** it by counting ahead up to K elements from the input position: per cons cell, or per chunk
     run using `min(run, K - counted)`. The segment is then in cache when it is filled.
  2. **Allocate** a `ListBacking` of exactly that size inline (D7) with the builder bit set, `hd = 0`, and
     its slots zeroed when the kind is boxed (the collector traces `[hd, cap)`, and inline allocation does
     not zero, HEAP_034(b)).
  3. **Fill it forward**, one callback per element (`eco.span.write`).
  4. **Finish it** (`eco.span.finish`: clear the builder bit) and push it onto a temporary list of cons
     cells, newest first.
  5. **Link at the end**, from the newest backing to the oldest: each `ConsChunk` header (32 bytes, inline)
     points at the one made before it, with `len` accumulated from the tail (`len = k + length(next)`),
     the first one made pointing at the template's tail (Nil, or `rhs` for `append`). A newer object
     points at an older one, so no write barrier is needed.

  A result of under four elements is plain cons cells, as `eco_scratch_finish_fwd` builds; a one-segment
  result needs no temporary list.
- **D4. Not backward.** P0 measured it (DONE): an extra whole-list walk before `List.map` over 20,000 Ints
  costs +26 % on both a chunked list (110 -> 139 ms) and a cons spine (111 -> 140 ms). A backward build
  needs that walk to find where its segments start.
- **D5. No `for_each` span op.** The spine walk is template structure (an outer loop over nodes, a cons
  cell being a run of one, around an inner span loop over a chunk run), as String's rope leaves are.
  `design_docs/span-fusion.md` §3.3a drops `for_each`.
- **D6. Two interception mechanisms.**
  - *Spec-body replacement* (as `listChunksShunt` and `List.map` do today, CGEN_071(a), CGEN_078): the
    body of a `List` specialization recognized by `ListCombinators` becomes one `eco.list.*` op over its
    parameters. Used for every Elm-bodied function: `map`, `indexedMap`, `filter`, `filterMap`, `foldl`,
    `foldr`, `length`, `reverse`, `append`, `concat`, `take`, `drop`. Each name goes on `inline.blacklist`
    when `list.chunks` is on (`Builder.Generate.runInlineSimplifyPhase`), or threshold inlining pastes the
    elm/core body into callers first. The callback, a parameter of the spec, is named by the AbiCloning
    stamp on its application in the spec body (`MapTemplate`'s existing callee resolution, without the
    licence), or applied generically.
  - *Call-site intrinsic* (as plans 03 and 04): `map2`–`map5`, which are kernels, through
    `Intrinsics.listIntrinsic` and AbiCloning `templateKernel` extended to `List`.
- **D7. Variable-size inline allocation.** A new marker `__eco_alloc_inline_dyn(size)` expands like
  `__eco_alloc_inline` (bump, limit check, `eco_alloc_inline_slow` on overflow) with a run-time size,
  8-aligned and at most 4096 (asserted in validating builds). Capacity hoisting (CGEN_074) treats it as an
  unknown size: always checked, never part of a hoisted ensure.
- **D8. `list.chunks` gates everything.** With `list.chunks` off no template op is emitted and every
  function keeps its elm/core body, byte for byte as today (HEAP_039).
- **D9. EcoListCursor stays.** It runs after SpanToLLVM on LLVM-level markers (`EcoPipeline.cpp`), where
  no span op exists, and it serves compiled Elm walks the templates never see. It is not re-expressed; its
  markers and the `eco_list_*_hybrid` helpers stay (the helpers also implement ordinary `x :: xs` matching).

## Heap facts the templates rely on

From `runtime/src/allocator/Heap.hpp`:

- **`Cons`** (24 bytes): header; `head` (an `Unboxable` at 8, its kind in `header.unboxed` bits 1:0);
  `tail` at 16.
- **`ConsChunk`** (32 bytes): header (kind in `unboxed` bits 1:0, equal to its backing's); `backing` at 8;
  `offset` (u32) at 16; `len` (u32, the length of the whole list from here) at 20; `next` at 24. Its run is
  `elems[offset, offset + min(len, cap - offset))`, so only a list's last chunk may end before its backing
  does, and `len == run + length(next)`. A run is never empty.
- **`ListBacking`** (16 + 8 × cap bytes): header (`size` = cap, kind in `unboxed`); `hd` (u32) at 8;
  `elems` at 16. Live slots are `[hd, cap)`, traced when boxed (`HeapChildWalk.hpp`, the nursery scans).
- **Builders.** A builder-bit object is never promoted, and a minor copies it to the builder area
  (`NurserySpace.cpp`, `NurseryRegion.cpp`), so an inline-allocated eden backing with the bit set is safe
  to fill across collections. The bit must be clear before Elm code can reach the backing
  (HEAP_BUILDER_003).

Every field offset is a `static_assert` on `offsetof` next to its lowering.

## Ops

### `eco.list.*` (EcoListOps.td, new file; `list.append` and `list.map` move there from Ops.td)

| Op | Operands -> result | Change |
|---|---|---|
| `eco.list.map` | `%callback, %list, captures` -> list | **Modified.** Licence removed; forward (D1); `in_kind`, `out_kind`; optional `callee` |
| `eco.list.map2` … `map5` | `%callback, %list × N, captures` -> list | **Added**; `in_kinds` (array), `out_kind`, `callee`; stops at the shortest input |
| `eco.list.indexed_map` | `%callback, %list, captures` -> list | **Added**; the callback takes `(i64, elem)` |
| `eco.list.filter` | `%callback, %list, captures` -> list | **Added**; `kind`; callback returns Bool |
| `eco.list.filter_map` | `%callback, %list, captures` -> list | **Added**; `in_kind`, `out_kind`; callback returns `Maybe` |
| `eco.list.foldl`, `foldr` | `%callback, %acc, %list, captures` -> acc | **Added**; `in_kind`, `result_kind` |
| `eco.list.length` | `%list` -> i64 | **Added** |
| `eco.list.reverse` | `%list` -> list | **Added** (replaces `Elm_Kernel_List_reverse` and the shunt) |
| `eco.list.append` | `%lhs, %rhs` -> list | **Modified.** Template instead of one C++ call |
| `eco.list.concat` | `%lists` -> list | **Added** (replaces the shunt) |
| `eco.list.take`, `drop` | `i64 %n, %list` -> list | **Added** (replace the shunts) |
| `eco.array.initialize_from_list` | `i64 %n, %list` -> `(array, rest)` | **Added** (P3; replaces the `JsArray.initializeFromList` kernel walk) |
| `eco.project.chunk_backing`, `chunk_offset`, `chunk_len`, `chunk_next` | `%node` -> field | **Added**: pure loads off a `ConsChunk` |
| `construct.list`, `project.list_head`, `project.list_tail` | | Unchanged |

None is removed. Every template op is not `Pure` (it allocates), as `eco.list.map` already says.

### `eco.span.*`: the `chunk` family cells

No op is added or removed; the generic ops gain `chunk` cells (`design_docs/span-fusion.md` §3.3a):

| Op | Chunk cell |
|---|---|
| `cursor` | `%backing, %offset, %count` -> index cursor `{offset, offset + count}` (SPAN_004), with the backing resolved once per GC-free stretch (SPAN_007) |
| `length` | the backing's capacity (`header.size`) |
| `alloc` | `%count` -> a builder `ListBacking` via `__eco_alloc_inline_dyn(16 + 8 × count)`: header (tag, size, kind, builder bit), `hd = 0`, `llvm.memset` of the slots when boxed |
| `read` / `write` | `elems[i]` through the slot barriers for a boxed kind (REP_LLVM_002) |
| `load` / `store` | as for arrays |
| `finish` | clears the builder bit (an inline store); `hd` stays 0 |
| `copy` | runs between backings, or a backing and an `ElmArray`, of one kind (`append`, `take`) |

## Templates (EcoSpanTemplate, a `ListTemplateExpander` beside the String one)

**Walk.** Loop-carried `(node, cursor)`. At a node: Nil ends the walk; a `Cons` yields its head (a run
of one); a `ConsChunk` yields a cursor over `[offset, offset + min(len, cap - offset))` and steps to
`chunk_next` at its end. The inner loop runs to the end of the current run. A GC-free callback leaves no
re-resolve in the loop (SPAN_007 elision in the backend).

**Build** (D3), shared by every op that builds forward. When N inputs are walked at once (`map2`–`map5`)
or an input's runs and the output segment do not line up (every op), the inner loop runs
`min(output segment remaining, each input's run remaining)` iterations and the outer loop steps whichever
ran out: the next input node, or the next output segment.

Per op:

- **`map`, `indexed_map`**: walk + build; `indexed_map` carries an i64 index.
- **`map2`–`map5`**: one walk per input; segment size = the minimum count-ahead over the inputs; ends at
  the first input to end.
- **`filter`**: per segment of up to K input elements, call the predicate forward and record the results in
  a bitmask of K bits (eight i64 loop values; no GC pointer); count the kept; allocate an exact backing;
  copy the kept elements in a second pass over the same input segment (cache-warm). No backing is
  oversized, and a segment that kept nothing allocates nothing.
- **`filter_map`**: the callback's `Just` payloads are new values that must be kept rooted, so per segment
  they are written into a K-sized builder, then copied into an exact-size backing (or cons cells under
  four) and the K-sized one is dropped. At most one K-sized backing is live.
- **`foldl`**: walk, forward.
- **`foldr`**: one walk forward that records each spine node in a builder backing of up to K pointers per
  segment (a new segment pushed onto a temporary list when full); then the fold runs over the recorded
  nodes from the last, each chunk run read backwards. 8 bytes per node; on a chunked list, one entry per
  chunk. Measured against elm/core's `foldrHelper`, which allocates nothing below 2,000 elements (risk R3).
- **`length`**: walk cons cells until the first chunk, then add its `len` (the rest of the list's length);
  no walk of chunk runs.
- **`reverse`**: segments counted ahead as in D3, each backing filled back to front (`write` at
  `k - 1 - i`); the chunk for the first input segment is the result's tail and each later one points at
  the one before, so no temporary list. A result under four elements is cons cells.
- **`append`**: `xs ++ [] = xs` and `[] ++ ys = ys` first; otherwise `lhs` is copied by the build (chunk
  runs with `eco.span.copy`), and `rhs` is the tail, its length taken from its leading cons cells and then
  its first chunk's `len`.
- **`concat`**: one build across the inner lists in order, the last non-empty inner list shared as the tail;
  empty inner lists skipped.
- **`take n`**: `n <= 0` gives Nil; `n >= length` gives the list itself; otherwise the build copies the
  first `n`, except that a prefix ending inside a chunk run that starts the remainder is shared as a
  `ConsChunk` view with a smaller `len` and Nil `next` (the `Heap.hpp` rule).
- **`drop n`**: `n <= 0` gives the list; walk cons cells; on reaching a chunk, `n >= len` gives Nil at once,
  otherwise one `ConsChunk` view at `offset + n` (32 bytes, inline). Shares the input, copies nothing.

## Compiler

- **`Compiler.MonoOpt.MapTemplate` -> `ListTemplate`**: drop the licence, `CsePurity` use, the
  poison walk and argument taint; keep and generalize callee naming to every callback combinator above,
  from the AbiCloning stamp on the callback's application in the spec body. Output: per spec, the op and
  its callee (or none).
- **`GenerateMlir/Functions.elm`**: `listChunksShunt` and the `List.map` body replacement become one
  `listTemplateBody`, emitting the op for each recognized spec when `list.chunks` is on; the shunt to
  `Elm_Kernel_List_*` is removed. `ListSpan.elm` (new, beside `StringSpan.elm`) builds the ops.
- **Blacklist**: `runInlineSimplifyPhase` appends all twelve names when `list.chunks` is on.
- **`Intrinsics`**: `listIntrinsic` maps `List.map2`–`map5` to the ops; AbiCloning `templateKernel` gains
  `listTemplate` for them (callback index 0).
- **Config**: `list.mapTemplate` and its hash token `lmapt` go; nothing replaces them (`list.chunks` gates).

## Runtime and backend

- `__eco_alloc_inline_dyn` (D7): EcoBackend `expandInlineAllocs` gains the dynamic form; `EcoMarkerFacts`
  lists it; CGEN_074's planner treats it as unknown.
- `Elm_Kernel_List_map2`–`map5`, `Elm_Kernel_List_reverse`, `_append`, `_concat`, `_take`, `_drop` stay in
  `elm-kernel-cpp` while anything calls them (BytesFusion calls `reverse`; switch it to the op), then are
  removed in P5 if unused.
- `EcoListTemplate` Phase 3 (the `eco.list.map` expansion) and `ECO_LIST_MAP_EXPAND` are removed. Phases 1
  and 2 (scratch-stack capture of Elm cons loops) stay: they rewrite user code, not elm/core, and still call
  the C++ scratch; moving them is a separate plan.

## Phases

### P0. Backward penalty (DONE 2026-12-03)

See D4. Workloads `ListSpans` and a 15-run baseline (`/work/local-dev/span05-list-baseline.json`) recorded.

### P1. Chunk spans and the dynamic allocation

1. `__eco_alloc_inline_dyn` in EcoBackend and the marker facts; a span-codegen fixture allocating sizes
   16..4096 across a nursery refill.
2. `eco.project.chunk_*` ops and their lowering (static_asserted offsets).
3. `chunk` cells of `cursor`, `length`, `alloc`, `read`, `write`, `load`, `store`, `finish`, `copy` in
   EcoSpanOps verifiers and SpanToLLVM; the cursor type `!eco.span.cursor<chunk, int|float|char|boxed>`.
4. Fixtures: a walk over mixed spines (cells, chunks, chunks sharing a backing), a walk across a minor GC,
   a boxed backing filled across a minor GC (zeroed slots traced), a backing filled across several minors
   (it stays a builder and is never promoted).

### P2. The build and `map`

1. `ListTemplateExpander`: walk, build (D3), link; `eco.list.map`.
2. Compiler: `ListTemplate`, `listTemplateBody` for `map`, the blacklist entry.
3. GC-pressure fixtures: a minor mid-segment, a segment surviving several minors, a callback that throws
   `Debug.todo` mid-segment (the abandoned builder is garbage).
4. Lengths 0, 1, 3, 4, K - 1, K, K + 1, 3K + 7 over cons spines, chunked lists and mixed spines, compared
   with elm/core's result.
5. Remove `MapTemplate`'s licence and `list.mapTemplate`; amend CGEN_078.
6. Measure: `list-map`, `list-map-cons`, `list-short`, `float-sum`, `hot-lambda`, `bytes-frame`, and the
   self-build.

### P3. The other builders

`indexed_map`, `filter`, `filter_map`, `map2`–`map5` (with the intrinsic and `templateKernel`), `reverse`,
`append`, `concat`, `take`, `drop`; each with fixtures at the P2.4 lengths and edge cases (negative and
over-length `n`, empty operands, unequal `map2` lengths).

`JsArray.initializeFromList` (moved from plan 03; how `Array.fromList` fills each leaf): a call-site
intrinsic to a new `eco.array.initialize_from_list` template that walks up to `n` list elements into plan
03's array builder and returns `(array, rest)`, `rest` being the input itself, Nil, or a `ConsChunk` view
where the walk stopped inside a run (as `drop`).

### P4. Folds and length

`foldl`, `foldr`, `length`; `foldr` measured against elm/core's on short and long lists before it is the
default (R3).

### P5. Clean-up, invariants and docs

- Remove the shunt, Phase 3, and the C++ kernels nothing calls.
- Invariants: amend HEAP_034 (the dynamic marker), HEAP_037 (`hd` stays 0 for forward builds; a backing may
  be filled across collections while a builder), HEAP_038 (fills may allocate and call Elm between
  allocations when the backing is a builder), HEAP_BUILDER_003 (list backings filled by compiled code),
  CGEN_071, CGEN_078 (licence gone), CGEN_074 (dynamic marker), and new `SPAN_*` rows for the chunk family,
  the build, and D6.
- Docs: `design_docs/span-fusion.md` §3.3a (`chunk` cells, no `for_each`),
  `design_docs/theory/runtime/data-structures.md`, `theory/compiler/mlir-generation.md`;
  `plans/list-map-mlir-template.md` superseded.

## Tests and measurement

- **span-codegen fixtures** per P1–P4.
- **E2E**: the List and `ListMapTemplate*` tests; new conformance tests recorded from node for every op
  (results only, except fold order); `CHECK-MLIR` that each recognized spec emits its op and no
  `Elm_Kernel_List_*` call; `list.chunks=0` corpus identical to today.
- **Benchmarks** (`ListSpans` and the existing list workloads, 15 runs against the baseline file), the suite
  recorded in `local-dev/bench-history`, and the self-build.
- **Gates** on the user's go: full gate, `bootstrap`, heap-validate at the end.

## Risks

- **R1. GC safety of compiled-code list builders** (P1.4, P2.3): the main correctness risk; P1 and P2 land
  and are tested before P3.
- **R2. Short lists.** Most lists are short; the one-segment path (count, allocate, fill, one header) must
  beat cons cells for 4-32 elements (`list-short`).
- **R3. `foldr` allocation** on short lists versus `foldrHelper`'s none.
- **R4. Wall time may stay flat** for the compiler, as the August `List.map` template's did; judge also on
  allocation and GC counters.
- **R5. K = 510** gives twice as many chunks as the C++ builders' 1021 for long lists: one more header
  and node step per 510 elements; measured in `list-walk-map`.

## Review (2026-12-03): findings and fixes

1. Inline allocation needs a constant size of at most 4096 bytes -> K = 510 and `__eco_alloc_inline_dyn` (D3, D7).
2. A forward-filled boxed backing exposed unwritten slots -> zeroed at allocation; `hd` stays 0 (D3).
3. A run may not end before its backing except on a list's last chunk -> `filter` sizes exactly with a
   bitmask; `filter_map` copies to an exact backing.
4. "No runtime call" overstated -> D2 names the slow path and the generic apply.
5. EcoListCursor cannot see span ops -> kept as it is (D9).
6. `append` must take `rhs`'s length and has two shortcuts -> in the template.
7. `reverse` without counting oversizes -> counted per segment, filled back to front.
8. HEAP_034/037/038 and the P2 wording -> P5 amendments; compiled-code builders already exist for arrays.
9. The interception mechanism and the blacklist -> D6.
10. `list.chunks` -> D8.
11. `foldr`'s temporary list cost a cell per element -> pointer backings; R3.
12. The multi-input loop shape and `map2` kinds -> §Templates, the op attributes.
13. `from_array` / `to_array` are used only by `String.split` / `join`, and `Array.toList` is an RRB fold ->
    dropped from this plan.
14-17. `take` shares and short-cuts; `length` and `drop` use `len`; `concat` is one build; span-fusion.md
    drops `for_each` -> all in §Templates and P5.

## Done when

- Every op above is emitted for its recognized specs (and call sites, for `map2`–`map5`) with
  `list.chunks` on, and with a stamped callback the templates call no runtime function but the
  allocation slow path.
- The licence, `list.mapTemplate`, the shunt and Phase 3 are removed.
- The benchmarks and the self-build are recorded against the baseline; the gates are green.

## Implementation (2026-12-03)

Built as specified, with these changes found while building and measuring:

- **The map family emits cons cells, not chunks.** Measured with chunked output, `List.map` itself got
  65-68 % faster but every later `x :: rest` walk of its result in compiled Elm paid a chunk view per
  element (`eco_list_tail_hybrid`, the eco-bugs #6 cost): list-walk-map 198 -> 602 ms, bytes-frame
  150 -> 269 ms. `map`, `map2`-`map5`, `indexedMap`, `filter` and `filterMap` therefore build each
  segment in a backing and cons its elements from the end (the backing is then garbage), so their results
  walk as fast as elm/core's did; `reverse`, `append`, `concat` and `take` keep chunked results, as the C++
  kernels they replace produced. `ECO_LIST_TEMPLATE_CHUNKS=1` keeps chunks for the map family, for
  measurement. With cons cells, `filter`/`filterMap` need no exact sizing: their builder is sized by the
  input left and its kept prefix is consed.
- **A tiny path.** A result of under four elements (every input ends within three) is made straight into
  SSA values (the callback called up to three times, unrolled) and consed, with no backing: hot-lambda
  (three-element lists) was +25 % without it, -19 % with it.
- **Ops.** The node reads are `eco.list.node_kind`, `cons_head`, `cons_tail`, `chunk` (one op giving the
  four `ConsChunk` fields) and `make_chunk`, in EcoListOps.td beside the template ops; `filter_map` has two
  regions (`is_just`, `payload`, ended by `eco.list.unwrap_yield`), because projecting `Just`'s field of a
  `Nothing` would read through a constant; `append` keeps its C++ lowering when it has no `kind`.
- **Callee naming** (`Compiler.MonoOpt.ListTemplate`, replacing MapTemplate): first what AbiCloning
  proves from the callback parameter's own type (`MonoGraph.listCallbacks`, `callbackStampFor` as for
  JsArray callbacks, and for a kernel member such as `(+)` or `(::)` the specialization that only forwards
  to that kernel); then the stamp on the callback's application in the spec body, on a kernel template call
  that receives it (`indexedMap`'s `map2`), or one helper down (`foldrHelper`, `maybeCons`). Reading the
  body alone missed most callees: lambda-set specialization makes the body's call direct and the inliner
  pastes the callee in, leaving no call (2026-12-04: `List.foldl (+)` and `(::)` went through the generic
  apply, array-foldr-int 95 -> 112 ms; with the parameter stamps 343 of 358 `foldl` specs in the benchmark
  program name their callee, was 259, and array-foldr-int is 93 ms). The replaced spec's original body is
  still generated and its ops dropped, so the lambdas nested in it are emitted (dead specs it alone called
  may name them).
- **Copies** (`append`, `take`) use the element loop of the build, not `eco.span.copy`; `take` does not
  share a prefix inside a chunk run (it returns the list itself at or past its length, else copies).
- **Callback order.** Six E2E tests that pinned elm/core's backward `List.map` order through `Debug.log`
  now expect forward order (SPAN_014).

> **Since plans/eco-span-06 (2026-12-04)** the callback's callee is resolved by one resolver for every
> template family and for ordinary call sites: kernels (forwarders), accessors, partial applications and
> Char captures are named too. See that plan and design_docs/span-fusion.md §3.6a.

Tests: `test/span-codegen/list_templates_{basic,segments,kinds_gc}.mlir` (every op; segment boundaries at
509-511 and 1021; boxed results across forced minor GCs; generic apply; map3 to the shortest; Float;
filter_map; concat; lengths 0-4), `test/elm-conformance/src/ListTemplatesTest.elm` (recorded from node),
`test/eco-mlir/src/ListTemplateCalleeTest.elm` (`(+)`, `(::)` and `Set.insert` callees named),
the List E2E tests (178, including the updated six).

Benchmarks, 15 runs, eco native ms (baseline `/work/local-dev/span05-list-baseline.json` -> now):
list-indexed-map 160 -> 32, list-filter-map 111 -> 45, list-foldr 131 -> 69, list-append 108 -> 79,
list-reverse 116 -> 65, list-take-drop 128 -> 45, list-map-cons 112 -> 64, list-short 136 -> 70, list-map
87 -> 71, list-filter 45 -> 27, float-sum 97 -> 64, dc-list-mapn 155 -> 77, dc-list-mapn-float 135 -> 87,
kernel-callbacks 138 -> 109, hot-lambda 149 -> 120; list-walk-map, list-walk-take, bytes-frame, word-freq,
list-fold and ctor-tokens flat.

**Found by the suite (2026-12-04): `concat` must be one chunked build.** The first `concat` appended the
inner lists from the right one at a time; 16,384 two-element inner lists then each took the tiny path, so
`List.concatMap` gave 32,768 cons cells where the C++ `concat` had given a chunk chain, and comparing it
with a kernel-built chunked list fell off `==`'s fast path (string-search-rope-tiny-leaves 125 -> 441 ms).
`concat` now finds the last non-empty inner list and the count before it (a walk by position), then fills
segments across the inner lists in order with that list shared as the tail: 117 ms.

The `tla-canary` fired on `F.externalRoots` (M1) for plan 04's two new external root scanners (the rope
flatten cache and the leaf stack); audited in test/tla/M1-snapshot-mark/AUDIT.md (no model change).
