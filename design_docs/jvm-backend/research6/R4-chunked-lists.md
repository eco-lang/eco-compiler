# R4: native's chunked lists, and carrying them to the JVM

Research agent R4, 2026-12-14. Research only: nothing in the product tree was changed. The prototype,
harnesses, drivers and raw results are in `research6/R4-method/` (listed at the end). Sibling report:
[R3-list-take-drop.md](R3-list-take-drop.md), whose §7 left "JVM chunk nodes" as the remaining 4.7x on
list-take-drop; this report is that study.

## Summary

- **Native, as built.** A native list spine mixes 24-byte `Cons` cells with 32-byte `ConsChunk` views
  `{backing, u32 offset, u32 len, next}` over immutable `ListBacking` arrays of one element kind (Int, Float
  and Char elements unboxed, 8 bytes each). `len` is the total length from the view to the end, so `length`
  is O(1) once the leading cells are counted. `::` and list literals always make cells. Chunks come from:
  - the compiled list templates `take`, `reverse`, `append`, `concat` and `sortWith` (segments of at most
    510 elements);
  - EcoListTemplate's scratch-stack rewrite of cons-accumulator loops, which is why `List.range` and
    `foldl (::)` results are chunks;
  - the runtime builders.

  All three apply only at 4 elements or more. The **map family deliberately returns cells**: a chunked map
  result made every later hand-written walk pay one view per element (list-walk-map 198 → 602 ms in
  plan eco-span-05).

  Every consumer is chunk-aware: C++ walkers through a shared cursor, compiled `x :: rest` through a
  cell-fast/chunk-slow diamond whose chunk arm allocates the successor view. EcoListCursor removes that
  allocation only from `while` loops. Nothing guarantees that a consumer never sees a chunk.
- **Native operation costs, measured** (20,000 Ints, chunk / cons spine, ms per run): sum 9 / 38, length
  0 / 34, drop 0 / 22, take 15 / 83, reverse 10 / 28, append 11 / 29, foldr 40 / 69, map 40 / 61.
  A tail-recursive hand walk costs the same on both (32 / 34, thanks to the cursor). A non-tail-recursive
  walk is **2.35x slower on a chunk** (176 / 75: one view per element).
- **The JVM today.** Lists are cells only. On the JVM, `list.chunks` means only "emit the `eco.list.*`
  templates" (for native callback order), and EcoListTemplate never runs. So `List.range` and `foldl (::)`
  give cells, and every ListSpans row compares native chunks with JVM cells.
- **The design that fits the JVM: a chunk view is a `Cons`.**
  - `ChunkJ extends ConsJ` (and `ChunkD/C/O`), with the head in the inherited typed field and `tail` left
    null until `Cons.tail()` computes it.
  - Because JVM_SHAPE_004 already routes every runtime and kernel walker through `Cons.head()/tail()`
    accessors, every walker, `Structural`, `Printer`, `ValueHash` and `Rt.getTag` stay correct unchanged.
  - eco-jvmc must turn four `getfield Cons.tail` sites into `invokevirtual Cons.tail()`.

  Prototyped by patching the runtime and rewriting the built program's class files:
  - all 236 benchmark workloads pass, with chunks produced by `List.range`, take, append and reverse;
  - a randomized cons/chunk equivalence harness passed 3 × 20,000 cases (eq, compare, print, hash, length,
    take, drop, reverse, append).
- **What the representation alone costs cons-only code: nothing measurable.** Five interleaved processes,
  median ms, original runtime versus the chunk-ready runtime that never makes a chunk: nqueens 178 / 172,
  sudoku 153 / 150, sort 89 / 89, lexer 63 / 65, list-walk-map 137 / 144, list-map-cons 74 / 80. All are
  within the process-to-process spread.
- **Producing chunks before the consumers can walk them is a net loss.** This is the JVM replay of
  native's eco-bugs #6. Stage 1 (producers only, every generated loop walking through `tail()`), ms:

  | workload | before | after |
  |---|---:|---:|
  | list-take-drop | 102 | **59** |
  | list-length | 91 | **48** |
  | list-walk-take | 141 | 288 |
  | list-foldr | 105 | 128 |
  | list-reverse | 94 | 112 |
  | list-short | 49 | 67 |
  | sum of a chunk | 55 | 104 |
  | nqueens | 178 | 194 |
  | sort | 89 | 100 |

  Escape analysis does not remove the per-step view: it is a loop-carried value.
- **With chunk-aware consumers (stage 2, measured in a harness of the generated loop shapes),** median ms:

  | case | before | stage 2 | native |
  |---|---:|---:|---:|
  | `List.sum` of a 20,000-Int chunk | 49 | **1** | |
  | take-drop loop | 90-101 (R3) | **31-42** | |
  | take-drop loop, `cells` also a chunk | | **11** | 12 |
  | reverse | | **52** | |
  | append | | **32** | |
  | foldr | | **77** | |
  | list-walk-take's dot product over a chunk, with a (node, idx) cursor | | **107** (cells: 103) | |

  The take-drop variant with `cells` also a chunk needs a JVM analogue of EcoListTemplate Phase 1. The
  real-program baselines for reverse, append and foldr are 94, 94 and 105 ms.
- **Recommendation.** Do not start with chunks. First land R3's forward construction, which also needs a
  non-final `Cons.tail` and gives most of the list-row gains for 1-2 days.

  If the ListSpans rows matter after that, carry chunks **consumers first**, in this order:
  1. the representation (D2) and eco-jvmc's `tail()`;
  2. chunk arms in `ListOps`, `Structural`, `Printer`, `ValueHash` and the kernels' hot walkers;
  3. chunk arms in eco-jvmc's inline templates and a cursor lowering for `while` list walks;
  4. only then the producers (take/reverse/append/concat/sortWith, kernels, and a cons-accumulator →
     buffer rewrite for `List.range`/`foldl (::)`). The map family keeps returning cells.

  Estimated effort is about 4-6 weeks of implementation and gates. The gain is concentrated in the
  synthetic list rows (take-drop 8.4x → about 1-3x, length 182x → about 1x, append/reverse/foldr about 2x
  faster). Real programs should expect parity, as native's self-compile did. Risk is medium.
## Part A. Native chunked lists, as built

Everything below was read from the code on 2026-12-14 (line numbers are of that tree). Where an invariant row
or a theory document disagrees with the code, the code is given and the disagreement listed in §A.6.

### A.1 Heap representation

**Node forms.** A native list spine mixes three node forms (`runtime/src/allocator/Heap.hpp`):

| form | tag | layout | size |
|---|---|---|---|
| Nil | (none) | the embedded constant word (`ptr_ind` set), no object | 0 |
| `Cons` (`Heap.hpp:709-714`) | `Tag_Cons` | `Header` (8) · `head` (8, an `Unboxable`) · `tail` (8, an `HPointer`) | 24 B |
| `ConsChunk` (`Heap.hpp:718-734`) | `Tag_ConsChunk` (`:121`) | `Header` · `backing` (`HPointer` to a `ListBacking`) · `u32 offset` · `u32 len` · `next` (`HPointer`) | 32 B |
| `ListBacking` (`Heap.hpp:736-748`) | `Tag_ListBacking` (`:122`) | `Header` (`size` = capacity in elements, `unboxed` bits 1:0 = element kind) · `u32 hd` · `u32 _pad` · `elems[capacity]` (8 B each) | 16 + 8·capacity |

- **Element kind.** `header.unboxed` bits 1:0 hold one kind for every element: boxed (0), Int (1), Float (2)
  or Char (3) (`Heap.hpp:139`). A view's kind equals its backing's (`ListKindCheck.hpp:141-160` checks this
  under `ECO_HEAP_VALIDATE`). A cell carries its own head kind in the same bits. Unboxed Int/Float/Char
  elements take 8 bytes each in a backing, against 24 bytes per cons cell.
- **A view is a list value.** A `ConsChunk` *is* a non-empty list: its first elements are the run
  `backing.elems[offset, offset + k)` with `k = min(len, capacity - offset)`, followed by `next`
  (`Heap.hpp:719-727`). `len` is the **total logical length** of the list from this node to the end:
  `len == k + length(next)` (HEAP_037 "telescoping"). `next` is Nil, a `Cons` or another `ConsChunk`.
  Nothing in the type enforces the rule; producers keep it.
- **Mixed spines.** Cells and chunks mix freely in either order: a chunk's `next` may be a cell spine
  (`xs ++ cells` makes exactly that), and `x :: chunk` makes an ordinary cell whose tail is a view. `::`
  always allocates a cell (HEAP_037); there is no "cons onto a chunk's slack" (§10 slack fill was NO-GO,
  `plans/chunked-list-representation.md` 634-649).
- **Views and slices.** Many views can share one backing at different offsets. `drop` inside a run makes one
  32-byte view at `offset + n`, `len - n` (`EcoSpanTemplate.cpp:1851-1889`; kernel `ListOps.cpp:323-358`).
  The tail of a chunk (`alloc::listTailOf`, `HeapHelpers.hpp:668-686`) returns `next` when the run has one
  element left, else allocates a new view at `offset + 1`, `len - 1`. A prefix is never a view in practice:
  every producer copies (take copies, §A.3); a run that ends before its backing's end exists only as the
  last chunk of a template-built list (HEAP_037, and §A.6 item 4).
- **Immutability.** A backing's live slots are `[hd, capacity)` with `hd` always 0 (`HeapHelpers.hpp:635`);
  a backing is never written once Elm code can reach it (`Heap.hpp:741`, HEAP_037 "v1 chunks are
  IMMUTABLE"). During construction the backing and the views carry the `builder` header bit
  (HEAP_BUILDER_001-003: young, never promoted), cleared by `finishChunkChain`
  (`HeapHelpers.hpp:953-965`) or `eco.span.finish`.
- **Size limits.** A backing stays below the large-object threshold (8 KiB, `AllocatorCommon.hpp:117`), so
  it is always nursery-born (HEAP_038: eco has no write barrier, and an old backing filled with young
  pointers would make unrecorded old-to-young edges). That gives `listBackingMaxElems() = (8192 - 1 - 16) / 8
  = 1021` elements for runtime builders (`HeapHelpers.hpp:896-900`) and `kSegment = 510` elements (4,096
  bytes, the largest inline allocation) for compiled templates (`EcoSpanTemplate.cpp:885-887`). Longer
  lists are **chains** of chunks, each view's `len` counting the rest of the chain. A runtime batch is built
  as chunks only when the whole chain fits in a quarter of the nursery (`chunkChainFits`,
  `HeapHelpers.hpp:907-912`); otherwise it falls back to cells (`plans/chunked-list-spine-data-split.md`,
  not started, would lift that).
- **Empty list.** Nil is the embedded constant; there is no empty chunk (a view has `len >= 1`; `ListCursor`
  nevertheless skips a zero run, `HeapHelpers.hpp:850-854`).
- **GC.** Every collector scans both forms (minor serial `NurserySpace.cpp:1671-1686`, parallel
  `NurseryParallel.cpp:541-559`, region via `forEachChildSlot`, old-gen mark `OldGenSpace.cpp:3204-3230`,
  compaction `OldGenSpace.cpp:6687-6700`, snapshot/permanent through `HeapChildWalk.hpp:73-87`). A view has
  two pointer fields (`backing`, `next`). A boxed-kind backing is scanned over `[hd, size)` (large ones in
  1,024-element grey chunks); **Int/Float/Char backings are never scanned**. The cons-spine DFS fast paths
  stop at the first non-`Cons` node (`NurserySpace.cpp:1853-1860`). Promotion-time chunking (turning promoted
  cell runs into chunks) was built, measured (+5.7% wall) and reverted (`plans/promotion-time-list-chunking.md`,
  abandoned); no GC code converts between the forms.

**Invariants.** HEAP_037 (hybrid spines, layout, immutability, len rule, template builders), HEAP_038
(nursery-born backings, fill discipline), HEAP_039 (chunk boundaries are not list identity: eq, compare,
toString, pattern matching, ports, JSON see only the element sequence; production gated by
`eco_g_list_chunks`), HEAP_040 (the scratch stack and its GC roots), CGEN_070 (chunk-aware lowering gated
on the `eco.list_chunks` attribute; tail of a chunk is an allocation site), CGEN_071 (Tier-B: spec-body
replacement of the elm/core List functions by `eco.list.*` ops, the inline blacklist, EcoListTemplate
Phases 1-2), CGEN_078 (superseded map licence), SPAN_015 (list templates), SPAN_016 (chunk spans are index
cursors over a backing), SPAN_017 (any/all/sortWith templates).

### A.2 Who makes chunks, who must accept them

**The switch.** `list.chunks` (`compiler/src/Compiler/Config.elm:281-301`, default **on** at `:773`, hash
token `lchunks=1` at `:1677`). In the front end it (a) stamps `eco.list_chunks` on `@main`
(`GenerateMlir/Functions.elm:189-194`), (b) makes `Compiler.MonoOpt.ListTemplate.derive` (116-140) replace
the bodies of the elm/core specs of map, indexedMap, filter, filterMap, foldl, foldr, any, all, length,
reverse, append, concat, take, drop with one `eco.list.*` op each (`Functions.elm:572-597`, 867-1057) and
blacklist them from inlining (`ListTemplate.elm:92-100`, `Pipeline/Steps.elm:714-737`), and (c) turns
`List.map2-5`/`sortWith` call sites into `eco.list.map2-5`/`sort_with` (`GenerateMlir/Expr.elm:8803-8830`)
and gives `++` a kind (`Intrinsics.elm:617-637`). In the back end the attribute makes EcoToLLVM inject
`eco_enable_list_chunks()` at `@main` entry (`EcoToLLVM.cpp:298-333`), which sets the runtime flag
`eco_g_list_chunks` (`RuntimeExports.cpp:389-396`); every runtime producer tests that flag. The JVM profile
forces `list.chunks` on (`Config.elm:861`) for a different reason (§B.1).

**Producers** (nothing else makes a chunk; literals and `::` always make cells,
`GenerateMlir/Expr.elm:1020-1110`, `EcoToLLVMHeap.cpp:401-473`):

1. **Compiled list templates** (`EcoSpanTemplate.cpp`, `ListTemplateExpander`, 889-1904). A result is built
   forward: count ahead per node (`countAhead` 1037-1055), allocate a builder backing of at most 510
   elements inline, fill it, finish, and link views newest-to-oldest (`build` 1145-1194, `buildLong`
   1196-1249, `link` 1081-1115). **Under 4 elements the result is cells** made from SSA values (the "tiny
   path"). `reverse` (1680-1724), `append` (`appendOf` 1741-1749, `copyOnto` 1729-1738, the right operand
   shared as `next`), `concat` (1753-1836), `take` (1839-1848: Nil for n <= 0, the list itself when
   n >= `lengthOf`, else a forward copy) and `sort_with` (1439-1565) emit **chunks**. The **map family**
   (map, map2-5, indexedMap, filter, filterMap) fills backings and then **conses each backing's elements
   from its end** (`linkCons` 1119-1137, `consOut` 2030-2037), so it returns cells:
   `plans/eco-span-05-list.md` (Implementation) measured chunked map results costing every later
   `x :: rest` walk one view per element (list-walk-map 198 → 602 ms, bytes-frame 150 → 269 ms).
   `ECO_LIST_TEMPLATE_CHUNKS=1` restores chunked map output for measurement.
2. **EcoListTemplate** (`runtime/src/codegen/Passes/EcoListTemplate.cpp`, after ControlFlowToSCF, attribute
   gated, 393-401). **Phase 1** (492-750) rewrites an `scf.while` whose `!eco.value` iteration argument is
   only ever prepended to (`eco.construct.list` or a kernel cons, all of one element kind, through
   `scf.if`/`index_switch`/`eco.case`) into `eco_scratch_mark` before the loop, `eco_scratch_push_*` at each
   prepend, and `eco_scratch_finish(mark, init, kind)` after it. **Phase 2** (757-1000) does the same for
   "unwind-cons" non-tail recursion (`f x = h :: f x'`), finishing with `eco_scratch_finish_fwd`. The finish
   builds one chunk chain when `eco_g_list_chunks && n >= 4 && chunkChainFits(n)`, else cells
   (`RuntimeExports.cpp:5398-5480`). This is why `List.range` (elm/core's `rangeHelp`, a cons accumulator)
   and the benchmarks' `List.foldl (\x acc -> x :: acc) []` both yield chunks: the "scratch-stack chunk
   build" R3 found.
3. **Runtime builders** (`HeapHelpers.hpp`): `listFromPointers` (1131-1157), `listFromInts` (1170-1190),
   `listFromUnboxables` (1220-1260, uniform kinds only), `listChunkChain` (930-948) with
   `ListChainWriter`/`ListChainReverseWriter`; all gated on the flag, n >= 4 and `chunkChainFits`. Kernel
   users: List `reverse/append/concat/take/sortBy/sortWith/intersperse/unzip/...` (`ListOps.cpp`,
   `ListExports.cpp:694-827`), `String.split/lines/words/indexes`, Regex, the JSON list decoder (scratch
   stack, `JsonExports.cpp:2215-2235`), `DynamicBuilder`, platform lists. **Always cells:** the kernel
   `ListOps::range/repeat/singleton` (`ListOps.hpp:48-79`), `map2/map3` kernels, `listFromFloats`,
   `BytesOps::toList`, `SnapshotStore::list`, `List.cons*`.
4. **Views of an existing chunk:** `listTailOf`, `drop`, `eco_list_pos_view` (`RuntimeExports.cpp:5290-5301`)
   and the `Array.fromList` remainder (`JsArray.cpp:41-59`).

**Consumers.** HEAP_039 requires every observer to see only the element sequence, and the census found no
C++ walker that assumes an all-cell spine except the scheduler mailbox, which only ever holds cells it built
itself (`Scheduler.cpp:380-425`):

- **Shared walkers** (`HeapHelpers.hpp`): `ListCursor` (772-863, raw pointers, allocation-free),
  `RootedListCursor` (705-765, GC-safe), `ListBackwardCursor` (1015-1084, records nodes for foldr),
  `listLogicalLen` (869-887: cells counted, then the first view's `len`).
- **Equality and compare** (`elm-kernel-cpp/src/core/Utils.cpp`): the `Tag_Cons` arms walk cells and hand
  off to `eqListHybrid`/`cmpListHybrid` (579-592, 346-359, `ListCursor`) at the first non-cell node; a
  `Tag_ConsChunk` arm at 492/728. Value hash walks with `ListCursor` (`ValueHash.cpp:547-555`), so hashes
  ignore chunk boundaries. Both printers have an explicit chunk arm (`RuntimeExports.cpp:3501-3521`,
  4246-4277). JSON encode (`TypeGraph.hpp:182-198` via JsonMapping), ports (`PortRuntime.cpp:70-90`),
  String/Bytes/Html/Http kernels use the cursors.
- **Compiled `case xs of x :: rest`.** The front end tests `eco.get_tag xs == 1` and reads
  `eco.project.list_head/list_tail` (`Patterns.elm:129-131, 403-410`). With chunks on:
  - `get_tag` adds `tag == Tag_ConsChunk` to the cons test (`EcoBackend.cpp:3436-3456`), so a chunk
    reports constructor 1;
  - head/tail become the `__eco_list_head_inline`/`__eco_list_tail_inline` markers
    (`EcoToLLVMHeap.cpp:488-591`), expanded into a **cell-fast/chunk-slow diamond**
    (`EcoBackend.cpp:2138-2234`, branch weights 2^20 : 1): a cell is one load; a chunk calls
    `eco_list_head_hybrid` (gc-leaf, reads `elems[offset]`) or **`eco_list_tail_hybrid`, which allocates
    the successor view** (`RuntimeExports.cpp:4915-4929`) and is therefore a statepoint;
  - **EcoListCursor** (`runtime/src/codegen/Passes/EcoListCursor.cpp`, header 1-56) removes that
    allocation from `scf.while` walks: the loop carries `(node, idx)`, head reads become
    `backing[offset + idx]` loads, steps become `idx + 1 < run ? (node, idx + 1) : (next, 0)`, tag tests
    become a constant-bit test, and only a position that escapes the loop gets one `eco_list_pos_view`.
    Non-loop sites (non-tail recursion, one-off destructures) still pay one 32-byte view per element.
  - **Nothing guarantees** that compiled code never meets a chunk: any list may be one. The only
    "guarantee" is the design choice that the map family returns cells, because those lists are the ones
    most often walked by hand afterwards.

### A.3 Operation costs, chunk versus cons (native)

Per-operation behaviour (templates, `EcoSpanTemplate.cpp`; kernels behave the same):

| operation | on a chunk run | on cells |
|---|---|---|
| uncons in a `while` loop (cursor) | one load from the backing, index step, no allocation | two loads |
| uncons elsewhere | a 32-byte view per tail | two loads |
| `length` (`lengthOf` 1058-1073) | O(1): the first view's `len` after any leading cells | O(n) |
| `drop n` | O(cells + chunks skipped) + one view | O(n) |
| `take n` | Nil / itself when n >= length (O(1) on a chunk) / forward copy into 510-element segments | same copy, O(n) |
| `xs ++ ys` | copy of xs (segments), ys shared | same |
| `reverse` | segments filled back to front | same |
| `foldl`/`sum`/`any`/`all` | `scf.while` over a position; inside a run only the index moves (`advance` 1025-1031) | cell walk |
| `foldr` | records nodes; a chunk node folds its run backwards with an `scf.for` (1615-1674) | one entry per cell |
| map family | reads runs, writes cells | same |
| `==`, compare, hash, print | `ListCursor` over the run | cell walk |

**Measured** (new probe workloads `R4-method/R4Lists.elm`, registered in a copy of the suite's `Bench.elm`
and built with the final-tree native `eco` (`/tmp/jvm5/bench/tools/eco-native`) and the Stage-1 JVM
compiler `eco-js.sh`. Each probe is one operation on `chunk = List.range 1 20000`, a dense chunk natively,
and on `spine = List.map (\x -> x + 1) (List.range 0 19999)`, which native's map template returns as
cells. Median ms of 11 runs after 10 warm-up runs, one process, under `flock /tmp/jvm2/heavy.lock`; raw
`R4-method/results/probesA.txt`.)

| probe (rounds) | operation per round | native chunk | native spine | JVM today chunk / spine (both are cells) |
|---|---|---:|---:|---:|
| sum (1500) | `List.sum xs` | 9 | 38 | 54 / 54 |
| len (1500) | `List.length xs` | 0 | 34 | 48 / 50 |
| drop (1500) | `headOr (List.drop 10000 xs)` | 0 | 22 | 23 / 24 |
| take (1500) | `List.length (List.take 10000 xs)` | 15 | 83 | 162 / 155 |
| rev (500) | `headOr (List.reverse xs)` | 10 | 28 | 43 / 44 |
| app (500) | `List.length (xs ++ [r])` | 11 | 29 | 71 / 72 |
| foldr (500) | `List.foldr step 7 xs` | 40 | 69 | 68 / 80 |
| walk (1500) | tail-recursive `walk (x :: r) acc = walk r (acc + x)` | 32 | 34 | 70 / 59 |
| depth (500) | non-tail `depth (_ :: r) = 1 + depth r` | **176** | 75 | 49 / 48 |
| map (500) | `List.sum (List.map (\x -> x * 2) xs)` | 40 | 61 | 74 / 74 |

Per element, natively:

- A chunk's sum is about 0.3 ns per element against 1.3 ns on cells.
- A cursor walk costs the same on both.
- Destructuring a chunk outside a `while` loop (`depth`) costs about 17 ns per element against 7 ns on
  cells: a 32-byte view allocation and a statepoint per element. This is the cost that made the map family
  return cells.
- `take` on a spine walks the whole input once (`lengthOf`, to decide `n >= length`) before copying.

### A.4 Where chunks are switched off or degraded

- **`list.chunks = false`** (JSON config, or the `ECO_LIST_CHUNKS` env mapping): the pre-chunk pipeline,
  byte-identical (CGEN_070's flag-off inertness gate).
- **Fewer than 4 elements:** cells (templates' tiny path, `eco_scratch_finish*`, runtime builders).
- **Mixed element kinds:** cells (`listFromUnboxables` requires `uniform()`; the scratch finish uses the
  single loop kind).
- **Too large for the nursery:** a chain over a quarter of the nursery (`chunkChainFits`) falls back to
  cells, 24 instead of 8 bytes per element (`plans/chunked-list-spine-data-split.md`, not started, would fix
  it).
- **Backing caps:** 510 elements (templates) and 1,021 (runtime). Longer lists are chains, one view per
  backing.
- **Map family:** cells by design (`consOut`; `ECO_LIST_TEMPLATE_CHUNKS=1` for measurement).
- **Always cells:**
  - the kernel `List.range/repeat/singleton`, but elm/core's Elm `List.range` is chunked by Phase 1;
  - the C++ `map2`/`map3` kernels;
  - `listFromFloats`, so Float lists built by the runtime are cells;
  - `Bytes.toList` and `SnapshotStore`.
- **List literals:** always cells. The literal and static-global producers of the chunk plan (§6 L2) were
  not built.
- **Uncons outside `while` loops:** one view per element (EcoListCursor matches only `scf.while` walks
  whose list argument is used by element reads, tag tests and step trees; `ECO_LIST_CURSOR_DEBUG` counts
  rejections). `ECO_MLIR_FOLD_LIST` is off so as not to break those loop shapes.
- **Phase 1 and Phase 2:** one accumulator per loop, uniform kind, at least one prepend; Phase 2 only for
  single-block functions whose every use is a direct call.
- **Not built, or abandoned:** promotion-time chunking (abandoned: +5.7% wall); slack fill and chunk
  chaining (NO-GO); Tier-C fusion (NO-GO); packed positions (designed only).

### A.5 History worth carrying over

- The L0 census of `plans/chunked-list-representation.md` (969-1147) found chunks **alone** a NO-GO: +373M
  objects (+7.6%) on the self-compile, because of the per-uncons views. With cursors they were still +1.8%.
  Only **chunks + cursors + scratch-stack templates** gave -7.2% objects. The L1 self-compile result was
  -4.28% objects and -24% list bytes at **wall parity**.
- eco-span-05 (Implementation): chunked map output cost list-walk-map 198 → 602 ms and bytes-frame
  150 → 269 ms, hence cells for the map family. The tiny path (results under 4 elements as SSA plus cells)
  was worth -19% on hot-lambda. A backward build was rejected: an extra walk costs +26%.
- In other words, **native's win came from the consumers (cursor, template runs) and the scratch-stack
  producers together, never from the representation alone.** §B.3 measures the same on the JVM.

### A.6 Discrepancies between docs and code

1. `plans/chunked-list-representation.md` says "PROPOSED" in its body and "list.chunks stays
   DEFAULT-OFF" at 563. The front matter says done, and `Config.elm:773` defaults the switch on.
2. HEAP_037 says boxed backings are scanned over `[0, size)`; the code scans `[hd, size)`. These are equal
   because `hd` is always 0.
3. HEAP_038's producer list omits `listFromPointers`, `listFromInts`, `eco_scratch_finish_fwd` and the JSON
   list decoder, and does not mention the `chunkChainFits` fallback. Its rationale ("an over-LOT backing
   lands directly in pinned old gen") predates HEAP_062.
4. `Heap.hpp:724` ("Taking a prefix therefore makes a new ConsChunk with a smaller len and Nil next")
   describes a prefix view that no producer makes: take always copies. A run ending before its backing's
   end comes only from template-built last chunks.
5. `RuntimeExports.cpp:4911-4925` says `eco_list_head/tail_hybrid` are "not declared in a header";
   `RuntimeExports.h:366-368` declares them.
6. `examples/benchmarks/src/ListSpans.elm`'s module comment says `cells` "eco leaves as a spine of cons
   cells". Natively it is a chunk (EcoListTemplate Phase 1, as R3 found); only the JVM has cells there.

All six were corrected at the phase-6 close-out (2026-12-15, plans/jvm-phase6-05-gates-and-close-out.md): the
plan's status lines, HEAP_037, HEAP_038, the `Heap.hpp` and `RuntimeExports.cpp` comments (same line counts),
and the ListSpans/CallbackShapes comments and workload descriptions.
## Part B. Carrying chunks to the JVM

### B.1 The JVM list today, and what `list.chunks` means there

- **Representation** (JVM_REP_004, `design_docs/jvm-backend/shapes.md` §1, §3): a list is `Cons` cells ending
  in `eco.runtime.Empty.INSTANCE` (JVM_REP_002). `Cons` (`jvm/runtime/src/eco/runtime/Cons.java`) is an
  abstract base with `public final Object tail`. Its four final subclasses (`eco.runtime.shape.ConsO/ConsJ/
  ConsD/ConsC`, generated by `jvm/runtime/tools/gen_shapes.py`) add a typed `head` (`Object`, `long`,
  `double`, `int` code point). A `ConsJ` is 24 bytes (12-byte header, 4-byte compressed `tail`, 8-byte
  `long`), the same as a native cell; an Int element in a native chunk takes 8.
- **Who builds lists:** generated `eco.construct.list` (`new Cons<x>`), `Shapes.cons*`, the inline
  templates' `eco.runtime.ListBuilder`, `ListOps` (reverse/take/concat/sortWith…) and the kernels. Kinds
  mix within one list: polymorphic code builds `ConsO` cells holding `Long`s, so a walker must decide the
  kind per cell (`headKind()`), never per list.
- **Who reads them:**
  - generated code: `eco.get_tag` is `Rt.getTag(Object)` (`EcoToJvmHeap.cpp:538-542`; `Rt.java:81-104`, a
    chain of `instanceof GenericCustom`, `Custom`, `NullCons`, `== Empty`, `Boolean`, `Cons`);
    `eco.project.list_head` is `checkcast Cons<x>; getfield head` (`EcoToJvmHeap.cpp:359-365`);
    `eco.project.list_tail` is `checkcast Cons; getfield tail` (`:366-370`). The inline templates use
    `instanceof Cons` as their loop test and the same reads (`EcoToJvmList.cpp:238-255`, 312, 368, 516),
    and the specialised list equality walks with `getfield tail` (`EcoToJvmEquality.cpp:478-497`);
  - runtime and kernels: about 60 loops of the form `for (p = l; p instanceof Cons c; p = c.tail())` in 25
    files (`ListOps` 47 matches, `Structural` 11, `eco.kernel.elm.List` 9, `Effects` 5, `Printer` 4, …).
    **None reads the `tail` field directly** (the only Fieldref is in `Cons`'s constructor), and none tests
    for a concrete cell class: JVM_SHAPE_004 already forces every walker through the accessor API
    (`head()/tail()/headKind()/headLong()…/withTail()`) and `test/scripts/check-jvm-shape-access.sh` guards
    it. This is the property the design below leans on.
- **`list.chunks` on the JVM** (`test/jvm/eco-jvm-profile.json:18`, `Config.elm:861`, JVM_LIST_001,
  `design_docs/jvm-backend/profile.md` §2.1): the profile keeps the switch on **only** so that the front end
  emits the `eco.list.*` template ops, whose callback order (first element first) is eco's, observable
  through `Debug.log`. eco-jvmc ignores the `eco.list_chunks` attribute (`EcoToJvmModule.cpp:26`), no
  chunk-node op ever reaches it, and EcoListTemplate (a native MLIR pass) never runs, so on the JVM:
  - `List.range` is elm/core's `rangeHelp` cons loop: **cells** (natively: a chunk via Phase 1);
  - `List.foldl (\x acc -> x :: acc) []` is **cells** (natively a chunk);
  - every template result is cells (`ListOps`, `ListBuilder`).

  So every ListSpans and R3 row compares native chunks with JVM cells, for both of its inputs.

### B.2 Candidate designs

**D1. A separate chunk node class** (`ListChunkJ/D/C/O`, not a `Cons`: `long[] a`, `int off`, `int len`,
`Object next`), the literal translation of the native layout. Every reader must learn a second node form:
all ~60 runtime/kernel loops (`instanceof Cons` would end the walk at the first chunk, silently truncating
the list), `Rt.getTag`, and in generated code `checkcast Cons<x>` would throw on a chunk, so eco-jvmc must
emit the native cell-fast/chunk-slow diamond at every `list_head`/`list_tail` and every template loop. The
blast radius equals native's (which needed CGEN_070's diamond, the get_tag arm, every C++ walker on a
cursor), and a missed site is a wrong answer, not a slow one.

**D2. A chunk view *is* a `Cons`** (prototyped). `ChunkJ extends ConsJ` (and `ChunkD/C/O` alike):

```java
public final class ChunkJ extends ConsJ implements ListChunk {
    public final long[] a; public final int off, end; public final Object next;   // run a[off, end), then next
    public ChunkJ(long[] a, int off, int end, Object next) {
        super(a[off], off + 1 == end ? next : null);   // head eager; tail computed unless the run ends here
        ...
    }
    protected Object rest() { return new ChunkJ(a, off + 1, end, next); }        // the view one element on
    public Cons withTail(Object t) { return new ConsJ(head, t); }
}
// Cons: public Object tail;  public final Object tail() { Object t = tail; return t != null ? t : rest(); }
```

- The head is the inherited typed field, so generated `checkcast ConsJ; getfield head` works unchanged.
- The tail field is null in a view whose run continues; `Cons.tail()` (still a final, non-virtual method)
  computes it. Every accessor walker therefore stays **correct with no change**, and so does
  `Rt.getTag` (a chunk is a `Cons`, tag 1), `Structural`, `Printer`, `ValueHash` (HEAP_039 for free).
- eco-jvmc must stop reading the field directly: four `getField(rt::Cons, "tail")` sites
  (`EcoToJvmHeap.cpp:369`, `EcoToJvmList.cpp:253`, `EcoToJvmEquality.cpp:489, 492`) become
  `invokevirtual Cons.tail()` (same stack effect, three bytes each). The prototype does exactly this with a
  class-file rewrite of the built program (`R4-method/Rewrite.java`, 2,787 sites in bench.jar).
- Cost: `ConsJ/D/C/O` lose `final`, `Cons.tail` loses `final` (as R3's forward construction also
  requires), and a cell's tail read gains a null test. Measured in §B.3.

  A variant **memoises** the computed tail into the view's `tail` field (a "cache that takes one value",
  as JVM_REP_004 already allows for hashes): a list walked twice is walked as cells the second time, at the
  price of keeping one 40-byte view per walked element alive with the list.

**D3. Consumers that never materialise views.** On top of D2 (or D1), the places that walk lists in bulk
walk runs directly:

- runtime: `length`, `drop`, `take`, `reverse`, `append`, `foldl*`, `foldr*`, `any/all`, the closure
  `map`s, `Structural`, `Printer`, `ValueHash` test `c instanceof ChunkJ` (one klass compare: the class is
  final) and loop over the array;
- eco-jvmc's inline templates (`lowerListDirect`, `lowerFilterMap`) get a chunk arm: an inner counted loop
  over `ch.a[ch.off, ch.end)` calling the callee, then `cur = ch.next`. HotSpot compiles the `sum` arm as a
  vectorised array loop;
- hand-written `x :: rest` loops (an `scf.while` whose list iteration argument is used only by `get_tag`,
  `list_head`, `list_tail`) are lowered with an EcoListCursor-style `(node, idx)` pair: the head is
  `ch.a[ch.off + idx]` or the cell's field, the step is `idx + 1 < run ? idx + 1 : (next, 0)`, and only an
  escaping position becomes a view (`viewAt(idx)`). Non-loop sites (non-tail recursion) keep the
  allocating `tail()`.

**HotSpot interaction** (measured or checked):

- `checkcast ConsJ` against a non-final class compiles to a klass load and compare, with a supertype-display
  check only on a miss. Before any `ChunkJ` is loaded, class hierarchy analysis still treats `ConsJ` as a
  leaf. Neither showed up as a measurable cost (§B.3).
- Type profiles at generated sites that see both cells and views become bimorphic. That is still inlined
  and cheap; the class hierarchy keeps `instanceof Cons` a single display check.
- **Escape analysis does not remove the per-uncons view.** The view is a loop-carried value, so C2 cannot
  scalar-replace it. Walking a chunk through `tail()` costs 2.5 to 3.5 times a cell walk (§B.3), the JVM
  twin of native's eco-bugs #6.
- A view is 40 bytes (header 12, `tail` 4, `head` 8, `a` 4, `off` 4, `end` 4, `next` 4); a `long[]` backing
  is 16 + 8n. Primitive arrays are never scanned by the GC, and G1 has card marking, so the JVM needs none
  of native's backing-size rules (HEAP_038). The one limit worth keeping is staying under G1's humongous
  threshold (half a region; at the default heap about 512 KB, so 65,536 longs). Chain larger lists, or
  accept humongous allocation for very long ones.
- `len` (total logical length): native keeps `len == run + length(next)` so that `length` is O(1). The
  prototype keeps only the run (`end`) and computes `length` as O(cells + chunks), so `xs ++ cells` does
  not need a length walk of `cells` to construct. For a single-chunk or all-chunk list both are O(1).

### B.3 Prototype and measurements

**What was built** (all in scratch, then copied to `R4-method/`):

- **Runtime patch** (`R4-method/proto/`), compiled warning-free against the final-tree runtime and placed
  ahead of the program jar on the classpath:
  - `Cons.tail` is non-final, and `tail()` does a null test then calls `rest()`;
  - `ConsJ/D/C/O` are non-final;
  - new `ListChunk` (interface: `run()`, `next()`, `viewAt(k)`), `shape/ChunkJ` and `shape/ChunkD`
    (Int and Float; Char and boxed lists keep cells in the prototype);
  - `Chunks`: `range`, an O(cells + chunks) `length`, a run-skipping `drop`, and gathering `take`, `append`
    and `reverse` that build a single-array chunk from 4 elements up and fall back to cells for other
    kinds;
  - `ListOps.length/take/drop/reverse` and `Rt.listAppend` call `Chunks`.

  Flags: `-Dr4.off=true` makes no chunk (the "chunk-ready runtime" alone); `-Dr4.memo=true` makes views
  cache their tail; `-Dr4.share=true` makes `take` of a prefix of one run share the backing (O(1)).
- **Program rewrite** (`R4-method/Rewrite.java`, JDK `java.lang.classfile`): every
  `getfield eco/runtime/Cons.tail` in `eco/program/**` becomes `invokevirtual Cons.tail()`. That is 2,787
  sites in the benchmark jar, 2,819 in the probe jar, and it is exactly the eco-jvmc change D2 needs. With
  the `range` argument, the 293 calls of elm/core's `List_range_$_*(JJ)` are redirected to `Chunks.range`.
  This stands in for a JVM analogue of EcoListTemplate Phase 1, since elm/core's `rangeHelp` is a
  cons-accumulator loop. Everything else in the generated code is unchanged, so this measures **stage 1:
  producers make chunks, and every generated loop walks them through `tail()`**.
- **Correctness:**
  - all 236 workloads of the suite return `ok` with `-Xverify:all`, in chunk, memo and share modes
    (`R4-method/okcheck.py`);
  - all 20 probes match their closed forms, native and JVM;
  - `R4-method/harness/Equiv.java`, the randomized equivalence harness, passed 20,000 cases × 13 checks
    in each of the three modes. Each case is a random Int or Float sequence of 0-3,000 elements, built
    once as cells and once as a random mix of chunk views (offsets into larger backings, random splits),
    boxed `ConsO` cells, partly-walked or memoised views and suffix views. It checks `Structural.equal`
    both ways, `Structural.cmp` (including a strictly smaller list), `Printer.toStringUntyped`,
    `ValueHash.hash`, `length`, `take`, `drop`, `reverse`, `append` against a reference, and `take`'s
    identity sharing.
- **Harness** (`R4-method/harness/Walk.java`, `ChunkWalk.java`): the generated loop shapes written by
  hand, as R3's `TakeBench` did, to measure what needs eco-jvmc work (stage 2): template loops with a
  chunk arm, and the cursor lowering.

**Real programs, stage 1** (median ms, 10 warm-up, 11 runs, one process per cell, two passes A/B;
`results/passA.txt`, `passB.txt`). "orig" is the final-tree `bench.jar`; "tax" is the rewritten program on
the chunk-ready runtime with `r4.off`, so no chunk ever exists; "chunk" adds the producers.

| workload | native | orig | tax | chunk | memo | share | comment |
|---|---:|---:|---:|---:|---:|---:|---|
| list-take-drop | 12 | 101 / 102 | 100 / 100 | **59 / 59** | 60 / 60 | 61 / 78 | take of a chunk copies 10,000 longs; drop of `cells` still walks; the `sum` walks views |
| list-length | 0 | 91 / 91 | 89 / 89 | **47 / 48** | 47 | 47 | the chunked input is O(1); `cells` (still cells on the JVM) is walked |
| list-reverse | 24 | 92 / 94 | 69 / 91 | 110 / 112 | 116 / 119 | 110 | reverse gives a chunk, which the `sum` then walks view by view |
| list-append | 17 | 91 / 94 | 91 / 90 | 89 / 89 | 106 | 89-91 | copy into an array, then a view walk |
| list-foldr | 63 | 109 / 105 | 120 / 106 | 127 / 128 | 106 / 125 | 127 | the foldr template collects heads through views |
| list-walk-map | 73 | 143 / 144 | 147 / 144 | 156 / 152 | 152 | 148 | `plain` is a map result (cells); the range under it is a chunk |
| list-walk-take | 92 | 141 / 141 | 143 / 143 | **286 / 288** | 170 / 174 | 286 | the hand-written dot walks a chunk: a view per element |
| list-map-cons | 40 | 73 / 73 | 71 / 73 | 76 / 90 | 76 | 75 | |
| list-short | 51 | 48 / 49 | 47 / 50 | 63 / 67 | 52 / 51 | 63 / 58 | 4-32-element ranges become chunks, then walked by templates through views |
| r3-sum-chunked | 9 | 55 / 55 | 48 / 48 | 107 / 104 | 49 / 49 | 107 | `List.sum` of a chunk through the generated fold: a view per element |
| r3-sum-cells | 9 | 55 / 55 | 51 / 48 | 94 / 49 | 97 / 49 | 99 / 49 | |
| list-map, list-fold, list-filter, list-indexed-map, cb-list-accessor, hot-lambda | | | | within ±15% of orig, both directions | | | |

**What the representation costs cons-only code** (`results/tax5.txt`: five interleaved rounds of
orig / tax / chunk, one process each, median of the five medians, range in brackets):

| workload | orig | tax (chunk-ready, no chunk made) | chunk (stage 1) |
|---|---:|---:|---:|
| nqueens | 178 (172-182) | 172 (172-174), -3% | 194 (189-199), **+9%** |
| sudoku | 153 (151-157) | 150 (148-155), -2% | 151 (150-155), -1% |
| sort | 89 (87-106) | 89 (87-99), 0% | 100 (92-102), **+12%** |
| lexer | 63 (61-63) | 65 (62-67), +3% | 65 (64-68), +3% |
| list-walk-map | 137 (135-144) | 144 (143-145), +5% | 152 (149-158), +11% |
| list-map-cons | 74 (73-83) | 80 (71-83), +8% | 89 (75-91), +20% |
| r4-walk-spine (hand walk over cells) | 59 (58-60) | 55 (55-77), -7% | 55 (55-55), -7% |
| r4-sum-spine | 54 (54-55) | 48 (48-57), -11% | 49 (49-49), -9% |

These results say three things:

- Non-final cell classes, the null test in `tail()`, and `invokevirtual tail()` instead of `getfield`
  together cost **between -11% and +8%**, inside the process-to-process spread of these workloads. There is
  no systematic tax.
- What does cost is **producing chunks that generated loops and kernels then walk view by view**:
  - nqueens and sort walk `List.range` results by hand and through `List.sort`'s `toCells`;
  - list-short's tiny ranges feed the templates;
  - list-walk-take pays 2x.

  This is native's eco-bugs #6, exactly.
- **Memoising views** halves the per-view loss when a chunk is walked repeatedly (list-walk-take 286 → 172,
  r3-sum-chunked 107 → 49). It does nothing for fresh chunks (list-reverse, list-append, list-take-drop's
  takes), and it keeps a 40-byte view per walked element alive, which is more than the cells it replaced.
  **Not recommended.**

**Stage 2: consumers that walk runs** (harness, median ms over 15 runs after 20 warm-up, two passes
`results/harnessA.txt`, `harnessB.txt`; harnessA's first "orig" rows ran in a slow episode, so harnessB
and `dot-rerun.txt` are quoted):

| case | as built (cells) | stage 1 (view per step) | stage 2 | native |
|---|---:|---:|---:|---:|
| `List.sum` of 20,000 Ints × 1500 (the inline foldl shape) | 49 (cells) | 110 (chunk) | **1** (chunk arm: a vectorised array loop); 54 on cells (the extra `instanceof ChunkJ` per cell) | 9 |
| list-take-drop loop (take h of `chunked`, drop h of `cells`, summed) | 90-96 (R3 t0), 54 (R3 forward) | | **31-42**; share 25; with `cells` a chunk too **11** | 12 |
| list-reverse loop (reverse, then `x + sum rest`) | 94 (real) | 112 (real) | **52** | 24 |
| list-append loop (`sum (a ++ b)`) | 94 (real), 59 (R3 forward) | 89 (real) | **32** | 17 |
| list-foldr loop | 105 (real) | 125 (harness), 128 (real) | **77** | 63 |
| list-walk-take's dot (384 Floats, `xs` a chunk) × 160,000 | 117-122 (`Rt.getTag`), 103 (`instanceof Cons`) | 261 (memo 153) | **107** with a (node, idx) cursor; 103 for the same cursor code on cells | 92 |

- **The template chunk arm** (`if (c instanceof ChunkJ ch) { counted loop over ch.a } else { cell }`) is
  where chunks pay: a sum of a chunk is 40-50x faster than a cell walk and faster than native (C2
  vectorises it). On cells the arm costs about 10% (54 against 49 ms: one klass compare per cell).
- **The cursor lowering** makes a hand-written walk over a chunk as fast as over cells (107 against
  103 ms) and removes stage 1's 2.5x.
- **What reaches native:**
  - take-drop reaches native (11 against 12 ms) only when `cells` is a chunk too. That needs a JVM
    Phase-1 analogue: eco-jvmc rewriting a cons-accumulator `scf.while` into a growable primitive buffer
    and a chunk.
  - With `cells` left as cells, the `drop` walk of 10,000 cells remains: 31-42 ms, against 54-57 for R3's
    forward construction alone.
  - `take` sharing a prefix of the backing (O(1)) is worth 25 against 31-42 ms, but it retains the whole
    backing. Native copies; keep copying (or share only when the prefix is most of the run).
- **A side finding.** In the dot loop, the list-case `get_tag` as `Rt.getTag` costs about 15% over
  `instanceof Cons` (117-122 against 103 ms, three processes). Testing `Cons` first inside `Rt.getTag`
  (`-Dr4.tagfirst`, `proto/Rt-tagfirst.diff`) did not move the real `r4-walk-*` probes (55 against 55). The
  gain needs the lowering itself: `get_tag` whose operand is projected with `list_head`/`list_tail` in
  the matching region becomes `instanceof Cons`. That is a small eco-jvmc peephole, independent of chunks
  (R3 found the same call worth about 0% in list-take-drop, whose hot loops are templates).

**Stage-1 probe table on the JVM** (`results/probesA.txt`, the same probes as §A.3; chunk = stage 1):

| probe | JVM orig chunk / spine | JVM stage 1 chunk / spine | native chunk / spine |
|---|---:|---:|---:|
| sum | 54 / 54 | 106 / 49 | 9 / 38 |
| len | 48 / 50 | **0** / 48 | 0 / 34 |
| drop | 23 / 24 | **0** / 24 | 0 / 22 |
| take | 162 / 155 | **13 / 62** | 15 / 83 |
| rev | 43 / 44 | **16** / 59 | 10 / 28 |
| app | 71 / 72 | **12** / 61 | 11 / 29 |
| foldr | 68 / 80 | 85 / 85 | 40 / 69 |
| walk (tail-recursive) | 70 / 59 | 110 / 55 | 32 / 34 |
| depth (non-tail) | 49 / 48 | 84 / 49 | 176 / 75 |
| map | 74 / 74 | 95 / 76 | 40 / 61 |

The stage-1 runtime operations themselves (length, drop, take, reverse of a chunk, append of a chunk) are
already at or better than native. What loses is the generated code walking their results one view at a
time, which is what stage 2 fixes. `reverse` and `append` of a cell spine get slower (59 / 61 against
43 / 71). The prototype gathers into a growing `long[]` with a per-cell kind test, and the result is then
summed through views; R3's forward cell build is the better choice for those inputs. The JVM's
non-tail-recursive `depth` is already 1.5x faster than native's on cells, and stays 2x faster on a chunk.

### B.4 Recommendation

**Whether to do it.** Chunks can close the remaining ListSpans gaps on the JVM, and on several rows beat
native (an array sum vectorises). The design that fits (D2, a view is a `Cons`) costs cons-only code
nothing measurable. But:

- the gain is confined to programs that build large Int/Float lists in bulk and fold them, which is the
  synthetic list rows;
- native's own self-compile result was wall parity;
- getting there needs the consumer half (template chunk arms, a cursor lowering, runtime walkers) before
  any producer is switched on. Producers alone are a measured net loss (nqueens +9%, sort +12%,
  list-walk-take 2x, list-foldr +20%).

The recommendation is therefore:

1. **First do R3's forward construction (R3 §9 R1).** It is independent, 1-2 days, and makes `Cons.tail`
   non-final, which D2 needs anyway.
2. **Then decide on chunks with the ListSpans rows as the only motive.** If they matter, take the staged
   route below. Every stage is shippable and measurable on its own, and stages 1-3 change no observable
   behaviour.

**Staged route** (each stage gated by the JVM E2E tier, `jvm/test` self-tests, the benchmark suite with a
"no workload slower than its spread" rule, and the bootstrap self-compile):

| stage | content | files | effort | expected effect |
|---|---|---|---|---|
| S1 representation | `Cons.tail` non-final with a null-testing `tail()`; `ConsJ/D/C/O` non-final; `ChunkJ/D/C/O extends Cons<x>` with `ListChunk`; chunk construction through `Shapes` (JVM_SHAPE_001); eco-jvmc's four `getfield Cons.tail` → `invokevirtual Cons.tail()` | `Cons.java`, `gen_shapes.py`, `Shapes.java`; `EcoToJvmHeap.cpp:369`, `EcoToJvmList.cpp:253`, `EcoToJvmEquality.cpp:489, 492` | 2-3 days with docs and guards | none (no chunk exists yet); verify no tax (§B.3) |
| S2 runtime consumers | a `ListCursor`-style helper (node, idx) and chunk arms in `ListOps` (every walker), `Structural.equal/cmp` (run-against-run compares), `Printer`, `ValueHash` and `DebugRender`, and the kernel walkers that see big lists (`eco.kernel.elm.List` sort/toCells, `String.join/fromList`, `JsArray.fromList`, `Bytes`/`Encoder`, `PortJson`, `Decoders`, `Walker`) | ~10 runtime and kernel classes; the other ~15 kernel sites stay on the accessor | 3-4 days | none until S4 |
| S3 eco-jvmc consumers | (a) chunk arms in the inline templates (`lowerListDirect`, `lowerFilterMap`, `pushHead`/`advanceCell`: an inner counted loop per kind J/D/C/O); (b) a cursor lowering of `scf.while` list walks (the EcoListCursor analysis: iteration arguments used only by `get_tag`, `list_head`, `list_tail` and step trees, plus escape slots, materialised with `viewAt(idx)`); (c) list-typed `get_tag` → `instanceof Cons` | `EcoToJvmList.cpp`, a new `EcoToJvmListCursor.cpp` (native: 696 lines) | 5-8 days | none until S4; (c) about 15% on hand-written walks now |
| S4 producers | `ListOps.take/reverse/append/concat/sortWith` and `Rt.listAppend` build chunks (from 4 elements, typed kinds only, copy rather than share); kernels that build big lists (`fromArray`, `String.split/indexes`, decoders); the map family stays cells | `ListOps`, `Rt`, kernels | 2-3 days | list-take-drop 101 → about 31-42, list-length 91 → about 48, list-append 94 → about 32, list-reverse 94 → about 52, list-foldr 105 → about 77 (harness) |
| S5 scratch-build producer | an eco-jvmc analogue of EcoListTemplate Phase 1 (and possibly Phase 2): a cons-accumulator `scf.while` pushes onto a growable primitive buffer and finishes as a chunk (reversed), so `List.range` and `foldl (::)` give chunks | a new eco-jvmc pass (native: 1,119 lines) | 4-6 days | list-take-drop → about 11 (native 12), list-length → about 0 |

The total is about 4-6 weeks, including the invariant and doc work and the gates.

**Risk list.**

- **A missed consumer is slow, not wrong, under D2.** A walker that only uses `tail()` allocates a view
  per element. This is the main performance risk: measure each stage with chunks forced on. A test mode
  that makes every producer chunk from 1 element, and a census of `ChunkJ` view allocations
  (`-Dr4.count`-style), would find such sites.
- **Code that tests a concrete cell class breaks.** Anything that tests `getClass() == ConsJ.class` would
  misclassify a view. eco-jvmc has no `getClass` test. The generated list equality's `guardCast`
  (`EcoToJvmEquality.cpp:416-431`) uses `instanceof Cons<x>`, so a view passes it and is then walked through
  the rewritten `tail()`. Runtime and kernels have no exact-class test of a cell (JVM_SHAPE_004). New code
  must keep it that way, and a grep guard can enforce it.
- **`withTail` on a view must make a cell** (it does). `copyCells`/`ListBuilder` paths that collect `Cons`
  nodes through `tail()` stay correct but allocate views.
- **Memory retention:** a view keeps its whole backing alive (`drop` of all but one element of a 1M list
  keeps 8 MB), as natively. Sharing prefixes in `take` makes it worse.
- **G1 humongous arrays** over about 512 KB: chain backings at about 32K-64K elements, or accept humongous
  allocation for huge lists.
- **Mixed kinds:** polymorphic code builds `ConsO` cells holding `Long`s, so producers must accept boxed
  numbers when gathering an Int list (the prototype's `kindOf`) and must never put a non-Int value in a
  `long[]`.
- **Debug.log/callback order:** producers must keep the templates' callback order (JVM_LIST_001). Chunks
  change only representation, so the risk is limited to S3's re-lowered loops.
- **Write-before-publication:** `Cons.tail` writes are confined to builders before publication (R3's rule).
  Memoised tails, if ever used, are a racy benign cache that relies on JVM_SCHED_002 thread confinement.

**Invariant and doc changes.**

- JVM_REP_004: `Cons.tail` is no longer final; add the view classes and the "tail null only in a view whose
  run continues" rule.
- JVM_LIST_001: "Lists stay plain cells … no chunk-node op" becomes the JVM chunk rule.
- shapes.md: §1 item 2, the §3 rows for `list_tail`/`list_head`, the emptiness test, and §4 (the
  `ListChunk` accessors).
- JVM_SHAPE_004 and its guard `check-jvm-shape-access.sh`: views are built only through `Shapes`; walkers
  use `tail()` or the new cursor.
- New rows, the JVM twins of HEAP_037 and HEAP_039:
  - chunks are immutable `ListChunk` views over primitive or `Object[]` backings;
  - `::` always makes a cell;
  - chunk boundaries are not list identity (eq, compare, hash, print, ports and JSON see only the
    element sequence);
  - the map family returns cells.
- `profile.md` §2.1: `list.chunks` would then also mean chunks on the JVM.
- Native-neutral throughout: no native file changes.

**Test strategy.**

- The existing JVM E2E tier and `jvm/test/runtime/ListOpsTest.java`.
- The equivalence harness (`R4-method/harness/Equiv.java`) as a `jvm/test` self-test, extended to Char and
  boxed kinds, `foldl/foldr/map/filter/any/all`, `Json` encode, ports and `sortWith`.
- An E2E mode (a system property) that forces chunk production at every producer from one element and
  randomly splits runs, run over the whole corpus. Outputs must be byte-identical (HEAP_039). This catches
  any code that confuses a view with a cell.
- The ListSpans, ListOrigin and R3/R4 probe workloads with chunked and cell inputs. These are list-heavy
  self-tests in which each benchmark checks its closed form.
- A "views allocated per element" counter in the debug runtime, asserted near zero on the template and
  cursor benchmarks.
- The bootstrap self-compile timed before and after every stage.

## Method files (`research6/R4-method/`)

- `R4Lists.elm` holds the probe workloads `r4-{sum,len,drop,take,rev,app,foldr,walk,depth,map}-{chunk,spine}`;
  `Bench.elm.diff` registers them in a copy of R3's suite copy. They were built in `/tmp/jvm6/R4/proj` with
  the final-tree `eco-native` and `eco-js.sh` and a private `ECO_HOME`.
- `Rewrite.java`: the class-file rewrite (`getfield Cons.tail` → `invokevirtual Cons.tail()`, and optionally
  `List_range_$_*` → `Chunks.range`). Usage: `java Rewrite IN.jar OUT.jar [range]`.
- `proto/` holds the runtime prototype:
  - new classes: `Chunks.java`, `ListChunk.java`, `ChunkJ.java`, `ChunkD.java`;
  - diffs against the final tree: `Cons.diff`, `ConsJDCO.diff` (the same one-word change in all four
    classes), `ListOps.diff`, `Rt.diff`, and `Rt-tagfirst.diff` (the `getTag` probe).

  It compiles with `javac --release 27 -Xlint:all -Werror` against `/work/build/jvm/eco-runtime.jar`.
- `harness/`:
  - `Equiv.java`: the randomized equivalence harness (`r4.Equiv SEED CASES`);
  - `Walk.java` and `ChunkWalk.java`: the loop-shape micro-harness (`r4.Walk VARIANT WARM RUNS`; the
    variants are documented in each class).
- Drivers:
  - `runall.sh`: real programs in six configurations;
  - `runtax.sh`: interleaved orig / tax / chunk rounds;
  - `runp.sh`: the probes;
  - `runh.sh`: the harness;
  - `okcheck.py`: checks the all-workload correctness run.

  Every timed run held `flock /tmp/jvm2/heavy.lock`.
- `results/`:
  - `passA.txt`, `passA2.txt`, `passB.txt`: real programs. `passA2`'s cons-heavy rows ran in a noisy window
    (native nqueens 629 against 411 in `passB`); use `passB` and `tax5`;
  - `tax5.txt`;
  - `probesA.txt`, plus `probe-check-*.json` (cold single runs, correctness);
  - `harnessA.txt`, `harnessB.txt`, `dot-rerun.txt`;
  - `smoke.txt` (2 warm-up runs: too short for C2, discard).
- Machine: the same 12-vCPU VM, JDK 27.0.1.1+4, G1 defaults, as R3. The final-tree runtime classes in both
  program jars are identical to `/work/build/jvm/eco-runtime.jar`: `Cons`, `ListOps`, `Rt`, `ListBuilder`,
  `Shapes`, `Structural` and `ConsJ` were checked by md5.
- Part A's code census was cross-checked by two read-only sub-agents (producers and codegen; consumers,
  kernels and GC) and spot-checked against the code: `listTailOf`, `chunkChainFits`, `kSegment`,
  `consOut`, the `get_tag` chunk arm, `eco_list_pos_view`, `eco_scratch_finish` and the EcoListCursor
  header.
