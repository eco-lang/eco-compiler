---
status: partial
updated: 2026-12-05
remaining: "N1-N6 (B and C) landed together; the full gate and heap-validate are owed (user's go). N6-D and the deferred items not started; parity on indexes-flat needs the one-byte form (out of scope)."
---

# Close the native-vs-JS gaps: the eight workloads where eco JS beats eco native

**Research-complete, implementation-ready (2026-12-04).** Source: the suite run on both eco backends at
equal (JavaScript) sizes on 2026-12-04 (native 3.76x faster geomean, slower on 23 workloads). This plan
covers the eight non-JSON workloads under 0.75x; JSON is a separate piece of work. Each issue was
researched by a separate agent (code reading, the existing perf profiles, small standalone
microbenchmarks; no builds, no benchmarks). Their reports corrected three of the first diagnoses, noted
under each workstream. Profiles: `/tmp/claude-1000/-work/8863ca4b-642c-4ce2-b09a-788b5d513cd4/scratchpad/js/prof/`
(per-workload `perf.data`, `bench` binary), agent scratch under `.../scratchpad/agents/<topic>/`.

## The gaps

| Workload | eco JS (ms) | eco native (ms) | Native speed-up | Cause (after research) | Workstream |
|---|---:|---:|---:|---|---|
| string-rope-thrash-parse | 5 | 135 | 0.04x | one-entry flat cache missed every call; each miss zeroes then copies 40 KB | N3 |
| string-search-indexes-flat | 257 | 865 | 0.30x | SSE2-only search loop with per-block stack reloads; V8 searches a one-byte copy | N4 |
| string-slice-walk | 233 | 534 | 0.44x | each `uncons` = two runtime calls, ~11 out-of-line calls, a C++-allocated slice | N5, N6 |
| string-search-indexes-rope | 245 | 530 | 0.46x | mostly the search kernel (the rope already beats eco's flat UTF-16); scalar leaf tails | N4 |
| list-walk-take | 206 | 377 | 0.55x | cursor markers expanded separately: 14 forwarding checks, branch weight causing spills | N2 |
| fannkuch-redux | 209 | 342 | 0.61x | `++` on lists never gets `kind`, so it always calls C++ `ListOps::append` | N1 |
| string-search-split-flat | 260 | 386 | 0.67x | the same search kernel as indexes-flat | N4 |
| ki-string-cons | 47 | 69 | 0.68x | each 1-4 byte String goes through ~12 out-of-line calls and the stats histogram | N6 |

The native benchmark binary links the dev `build` tree (`-O2 -g -UNDEBUG`, `ECO_GC_STATS=ON`).
`GCStats::recordAllocation` is 9-20 % of the allocating workloads (N6).

## Goal and order

Bring each of the eight to at least parity with eco JS where the representation allows, without slowing
any other workload by more than ~5 % (user rule) and without breaking the self-build fixed point. Order by
gain for effort, each workstream measured on its own:

1. **N1** `++` through the append template (small compiler change; fannkuch -33 %).
2. **N2** fused list-cursor expansion (backend only; list-walk-take ~2.4x, list-walk-map ~1.6x).
3. **N6-B** stats off the allocation fast path (runtime only; -10 to -22 % on every runtime-allocating
   workload and the self-compile).
4. **N3** multi-entry flat cache and blank large buffers (runtime only; thrash-parse ~20x).
5. **N4** dispatched SIMD search kernels (runtime only; String search ~1.5-2.5x).
6. **N5** inline fused `uncons` with an inline rest slice (backend; slice-walk ~3x).
7. **N6-C** inline short UTF-8 leaf allocation (backend; ki-string-cons ~2x).
8. **N6-D** (if slice-walk or csv-split still lag), then the deferred items.

## N1. `++` on lists through the append template (fannkuch-redux)

**Finding (corrects the first diagnosis).** `take`, `reverse` and `drop` are already templates here
(`List_take_$_2252` etc. hold one `eco.list.*` op with `kind = 1`). `++`, however, is the `AppendList`
intrinsic (`compiler/src/Compiler/IR/Kernel/Intrinsics.elm:633`), emitted as `eco.list.append` with no `kind`
(`compiler/src/Compiler/GenerateMlir/Intrinsics.elm:601`). `EcoSpanTemplate` expands only a kinded append
(`EcoSpanTemplate.cpp:1968`), so every `++` on lists in user code calls `eco_list_append` → `ListOps::append`.
Only the `List.append` function body gets `kind` (`Functions.elm:1012`). The benchmark program has 71
unkinded appends and 4 kinded ones. SPAN_015's "++ through eco.list.append with kind" is false. The C++
path is ~47 % of fannkuch's cycles:
- `probeShape` 14.6 %, a store-forwarding stall per element in the out-of-line `advanceSpine`
  (`HeapHelpers.hpp:813`);
- `chunkChainFits`, an integer `div` per call;
- `listChunkChain` walking the right-hand list;
- under 4 elements, a growing `std::vector`, `RootedElems` (three more vectors), malloc/free, and one C++
  allocation per cell.

**Steps.**
1. `AppendList { elemKind : Int } a b`, with the kind from the same `kindOf` the list templates use
   (`ListTemplate.elm:383`). Not `Types.slotKindOf`, which treats a `number` variable differently. Move
   `kindOf` to a module both IR and MonoOpt may import.
2. Emit `("kind", elemKind)` only when `list.chunks` is on (flag off changes nothing, plan 05 D8).
3. `EcoSpanTemplate::expandLists`: an append that is not the whole body of `List.append` becomes a call to a
   private `__eco_list_append_k<K>` holding that op, created once per kind and expanded in the same pass.
   One expansion is ~7 KB, so it is not inlined at every site.
4. Template trims (`EcoSpanTemplate.cpp`), each measured on its own:
   - `appendOf` computes the right-hand length (`:1744`) only in the chunk-link branch;
   - `buildLong` skips the temporary cons cell for a single-segment result (`:1239`);
   - `build`/`take` stop counting the input more than once;
   - `reverse` under 4 elements conses directly instead of filling a backing it throws away.
5. Gated, only if the C++ path still matters (`list.chunks` off, `Utils.append`, `Elm_Kernel_List_append`):
   - `ListOps::append`/`reverse` small-list fast path: one walk into a 16-slot stack buffer rooted with one
     `pushStackRootRange`, cells built back to front, no probe, vectors or chunk chain;
   - `advanceSpine` writes its three flags as one word.
6. Not done: raising the "under 4 → cons cells" threshold. The plan-05 `concat` regression (cons results
   falling off `==`'s fast path, tiny-leaves 125 → 441 ms) argues against it without data.

**Invariants.** SPAN_015 becomes true (amend the text to name the helper); CGEN_070, HEAP_037 unchanged.
The template now trusts the static kind where the C++ path checked shapes, as `List.append` already does
(MONO_028 rules out Ints behind erased type variables).

**Tests first.**
- Compiler unit test: `++` at `List Int`/`Float`/`Char`/`String`/`number` emits kind 1/2/3/0/1 with chunks
  on, no kind with chunks off. XFAIL until step 2.
- `ListTemplatesTest` (recorded from node), `++` cases:
  - left sides of 0-3, 4-9, 509-511 and 1021 elements;
  - left side as cells, a chunk, a `drop` view inside a run, or a mix;
  - a right side starting with cells (`List.length` checks HEAP_037's length bookkeeping);
  - boxed elements under forced minor GCs;
  - `==` against kernel-built lists.
- A span-codegen test that two `++` sites share one helper.

**Gate.**
- fannkuch-redux ≤ 240 ms (stretch ≤ 209) at its JS size.
- No regression beyond 5 % on: list-append, list-short, list-take-drop, list-reverse, list-walk-take,
  string-search-rope-tiny-leaves, sexpr, levenshtein, fasta, sha256, kv/seqdict ops, sort.
- Binary size and the self-build wall time recorded.

## N2. Fused list-cursor expansion (list-walk-take, list-walk-map)

**Finding (corrects the first diagnosis).**
- `plain ++ [0, 0]` gives one 386-element chunk, and `List.take 384` copies it into one 384-slot chunk.
  Only the map family turns its output back into cells (`consOut`, `EcoSpanTemplate.cpp:1977`), so `xs` is
  a chunk and `vector` is cells.
- `EcoListCursor` already rewrote `dot` to carry `(node, idx)` per list (`EcoListCursor.cpp:570`), so the
  walk does not allocate (636 objects, 0 minor GCs). The cost is how the cursor markers expand
  (`EcoBackend.cpp:2249-2401`):
  - each marker separately re-checks forwarding on the node and the backing and re-tests the tag;
  - the generic `get_tag` dispatch runs per element;
  - offset/len/backing reloads.
- That is 14 `eco_follow_forward` sites in `dot` and ~179 instructions per element on a chunk against ~98
  on cells; the ratio matches the measured 1.91x.
- The Float accumulator spills because `cellLikely` (2^20:1, `EcoBackend.cpp:2279/2299`) marks the chunk
  arm cold, and XMM registers are caller-saved around its cold call. Statepoints play no part.
- Plan 05's claim that `eco_list_tail_hybrid` was the cost of list walks is wrong for `dot`; it is never
  called.

**Forwarding fact relied on.** HEAP_006, HEAP_030 and FORBID_HEAP_004: a forwarding header is written only
during a collection, and the mutator can only see one during old-gen compaction. So one check per pointer
loaded from the heap, per stretch with no GC point, is enough.

**Steps (c1 + b1 + b2).**
1. `EcoBackend::expandListCursorMarkers`:
   - Group cursor markers by `(node, idx)` using the DominatorTree, and expand each group once at its
     dominating member: one forwarding check and one tag test on the node, one forwarding check on the
     backing, then the element and the next `(node, idx)` computed together. Hoisting is safe because the
     markers appear only where the node is non-Nil.
   - Drop `cellLikely`.
   - Keep the "still inside the run" step a `br` weighted about 509:1 toward staying. A `select` became a
     cmov and serialised the next node on the backing loads in the emulation.
2. `EcoListCursor::rewrite`: tag tests on walked lists become a new `__eco_list_cur_tag_inline(node)`,
   expanded as `select(word & 4, 0xFFFD, 1)` in the same block. Nil is always the embedded constant, so bit 2
   decides emptiness with no load (REP_LLVM_001(d)). The `__eco_list_cur` prefix rule in
   `EcoMarkerFacts.h` already makes it gc-leaf.
3. Later (b4): carry `(backing, pos, end)` so an element inside a run costs ~5 instructions; then move the
   emptiness test into `Patterns.elm` so code outside loops benefits too.

Attributes alone (`eco_follow_forward` as `memory(read) nounwind`) did not merge the diamonds in the
emulation. Not done: templates emitting cells below a size threshold. It fixes only template outputs,
triples the bytes, makes `length`/`drop` O(n), and risks the `==` fast path.

**Invariants.** Amend CGEN_070 (fused cursor expansion, the bit-2 emptiness test); a note in HEAP_030
recording the one-check-per-load rule. No allocator or TLA+ code is touched.

**Tests first.**
- `test/codegen/list_cursor_fused_walk.mlir`: `dot` as the front end emits it. Check for 4
  `eco_follow_forward` (today 14), no 1048576 branch weight, and no header load in the emptiness test.
  Fails today.
- Conformance (node), two-list walks over every pair of spine shapes:
  - cells, a take chunk, a drop view with non-zero offset;
  - `concat` chains across 509/510/511/1021;
  - cells then a chunk, and a short last chunk.
  Int/Float/Char/boxed kinds, `dropWhile`, and an allocating body under the gc-pressure heap config.

**Gate.**
- list-walk-take ≤ 1.1x list-walk-map; both under JS's 206 ms (expected ~155/125 with c1+b1, ~95/75 with
  b2).
- All `list-*` and `dc-list-*`, bytes-frame, word-freq, ctor-tokens, kernel-callbacks, self-build wall.

## N3. Multi-entry flat cache and blank large buffers (string-rope-thrash-parse)

**Finding (corrects the first diagnosis).** The parser sequences call `eco.string.flat` on every kernel call
(`ParserSpan.elm:34,70,124,496,626`; `is_sub_char`, `EcoSpanTemplate.cpp:445`), and `eco_string_flat`'s
cache keeps one rope per thread (`RuntimeExports.cpp:4768-4829`). Alternating sources miss all 40,000
times. Of the two libc hot spots:
- 36 % is `rep stosb`, a memset. `allocAsciiOut` → `allocByteBufferBlank` (`HeapHelpers.hpp:1537`) →
  `allocLargeByteBuffer(nullptr, …)` zeroes the body (`ThreadLocalHeap.cpp:585`) just before it is
  overwritten.
- 22 % is the copy.

The `memset` added to `eco_string_builder_alloc` on 2026-12-04 zeroes a large body a second time.

**Steps.**
1. A 4-entry LRU flat cache: entries `{rope, flat, bytes, stamp}`, the existing `"string-flat-cache"` root
   scanner evacuating every entry, and a byte budget (keep the newest entry; evict the oldest while the
   others exceed e.g. 16 MiB). Entry count and budget are `HeapConfig` fields
   (`string_flat_cache_entries`, `string_flat_cache_bytes`) so tests can force eviction. Keep the
   registration call's text unchanged: the TLA+ M1 audit (`test/tla/M1-snapshot-mark/AUDIT.md:881`) and the
   canary's `RuntimeExports.cpp` census pin it, and no atomics are added.
2. A blank variant of `allocLargeByteBuffer` that does not zero. Large bodies are pointer-free and never
   scanned (HEAP_081). Under `ECO_HEAP_VALIDATE` it fills with 0xD8, which `finishAsciiOut`'s ASCII check
   then catches if a caller leaves bytes unfilled. Audit the ~6 callers of `allocByteBufferBlank` for full
   fills.
3. `eco_string_builder_alloc` memsets only the nursery leaf case (the large body is zeroed or poisoned by
   step 2's rule as appropriate). Fix its comment.

Rejected:
- Storing the flat copy in the rope (V8-style). It breaks HEAP_005 (old rope → young copy, no write
  barrier), HEAP_SNAPSHOT_001 (the hash slot is the only write allowed after publication, HEAP_088) and the
  frozen-object premise of concurrent marking (HEAP_065: a rope already scanned would hide the copy, which
  would be swept while referenced). It would also change M1 and the canary-pinned files.
- Eager flattening: it only removes this benchmark's rope.
- Rope-aware parser sequences: O(height) per step and a flatten fallback anyway.

**Invariants.** None new for the cache: hits use positive identity (FORBID_HEAP_005), and the cache is an
off-heap store read at the t0 snapshot (HEAP_SNAPSHOT_002). HEAP_081 gains the blank-allocation note.

**Tests first.**
- Unit test beside `test/allocator/StringRopeSearchTest.cpp`:
  - alternating three ropes (ASCII and UTF-16) returns the same flat pointer on repeats; a copy counter
    shows ≤ 3 copies (fails today);
  - entries survive forced minor and major GCs;
  - eviction works for the oldest entry and for the byte budget; a heap reset empties the cache;
  - a negative control with the scanner off fails.
- `test/elm-parser` E2E: `Parser.run` interleaved over three ropes, with a nested run on a
  `getChompedString` slice that spans both children of a rope.
- Validate-build test: a partly filled blank large body trips the ASCII check.

**Gate.**
- thrash-parse 135 → ≤ 10 ms (expected 3-8).
- No regression on: thrash-any, parser-chomp, expr-parser, json-parser, csv-parser, `string-search-*`
  (including rope-tiny-leaves), string-fold-cons, the Bytes encoders (also helped by step 2).

## N4. Dispatched SIMD search kernels (string-search-indexes-flat/utf8/rope, split-flat)

**Finding (corrects the first diagnosis).**
- `unit_search::candidates` is SSE2 only (`StringOps.hpp:806-873`). In indexes-flat, 80 % is in the
  multi-unit block loop and 19 % in the one-unit loop: ~26 GB/s.
- Two corrections:
  - **V8 searches a one-byte string here** (`SEQ_ONE_BYTE_STRING_TYPE`: é is 0xE9), 1 MiB against eco's
    2 MiB of UTF-16. About 2x of the indexes-flat gap is that representation difference, which no SIMD
    change removes.
  - **The inlined `blocks` lambda reloads its broadcast constants and `h` from the stack every 64-unit
    block** (6 % + 3 % on two `movdqa` reloads), with per-block bookkeeping and unaligned loads. The loop's
    structure costs about as much as its width.
- New finding: the one-unit u8 path calls `std::memchr` (`StringOps.hpp:897-910`), which in the static-musl
  release is musl's scalar version, ~4.5x slower than glibc's. `eco_memfuncs.cpp` replaces only memcpy,
  memmove, memset, bcmp and memcmp.
- For indexes-rope, the rope already beats eco's own flat UTF-16 (183 against 320 µs a round). Its extra
  costs are the scalar tail loop every 4 Ki leaf pays (15 %, `StringOps.hpp:936`) and a non-inlined
  `std::vector` push in the rope walk (5.6 %, `:1003`).

Microbenchmark, µs per scan (best of 30; `scratchpad/agents/simd-search/mb2.cpp`):

| Case | Today | Kernel SSE2 | Kernel AVX2 | Kernel AVX-512 zmm |
|---|---:|---:|---:|---:|
| `\|` u16 (2 MiB) | 55-58 | 43-47 | 33-38 | 29-34 |
| multi-unit u16 | 67-72 | 55-59 | 42-45 | 33-35 |
| multi-unit u8 (1 MiB) | 38-41 | 25-28 | 18.5 | 12.7-14 |
| dense `,` u16/u8 | 234/209 | 233/186 | 229/179 | 223/177 |

**Steps.**
1. New `runtime/src/allocator/UnitSearch.{hpp,cpp}`:
   - Per-tier kernels (SSE2, AVX2, AVX-512BW with zmm; NEON on arm), each scanning 4 blocks per test from a
     64-byte-aligned position. The head block is unaligned and masked to the units before the boundary;
     single blocks follow the groups. Every read stays inside `h[0, hn)`.
   - Each kernel fills `struct Group { size_t base, n; u64 mask[4]; }`.
   - One shared `[[gnu::always_inline]] scanBody<Isa, One, H>`. Per-ISA `cand` carries the target
     attribute, not `always_inline` (which fails to compile); thin wrappers carry
     `__attribute__((target("avx2")))` / `target("avx512f,avx512bw")`. Clang 14 and GCC 12 inline the
     compares into the wrappers.
2. Dispatch once:
   - `<cpuid.h>` plus `xgetbv` (XCR0 & 6, & 0xE6 for AVX-512), as `Crc32c.cpp` does. Not `__cpu_model`,
     already special in the glibc bundle link (`EcoNativeDriver.cpp:1311`); not ifunc or `target_clones`,
     which musl, Mach-O and Windows lack.
   - The SSE2 tier is dropped where `__AVX2__` is defined.
   - `ECO_UNIT_SEARCH=sse2|avx2|avx512` overrides for A/B runs and as an escape hatch for zmm down-clocking.
   - `forceTierForTesting(Tier)` for tests.
3. `forEachUnitMatch` calls the kernel, walks `g.mask[0..3]` with the existing `next`/`middleMatches`/
   `onMatch` logic, and keeps the scalar tail. The u8 `memchr` special case goes, which also fixes the musl
   release. `contains`, `indexes`, `split` and `forEachUnitMatchSegmented` need no change.
4. Rope search:
   - each segment ends with one overlapping masked SIMD block instead of the scalar tail;
   - `forEachSegmentFrom` walks with a 64-entry stack array before falling back to a vector;
   - tiny leaves are copied together into a C++ stack buffer.
5. Follow-up: `Parser.findSubString` (`ParserExports.cpp:274`) is still a naive scan and can share the
   kernel.

Rejected: `memchr` on the first unit (50-120x slower when that unit is common, and musl);
`-march=x86-64-v3` for the inline loop alone (its structure caps it at 49-54 µs).

Out of scope, recorded: a one-byte (Latin-1) flat String form is the only route to parity on indexes-flat
and split-flat. It would be its own plan, touching HEAP_025/032 and every String path.

**Invariants.** None (no row covers String search; the kernels only read and never allocate). Add one row
for the dispatch rule and the override.

**Tests first.** Extend `test_run_search_differential` (`test/allocator/StringRopeSearchTest.cpp:291`) per
tier through `forceTierForTesting`:
- haystacks up to ~1,200 units starting 0-63 bytes off alignment;
- matches at the head block, group and alignment edges, and at `lastStart`;
- first and last units matching with a different middle;
- `aaa`-style overlapping needles, an early stop inside a group, a non-overlapping jump past
  `g.base + g.n`;
- u16 units whose low or high byte equals the needle (U+7C7C, U+017C, ≥ 0x8000).

Rope cases cover leaf lengths 60-200, needle lengths 1-9, and matches in each leaf's last 64 positions.

**Gate.**
- `ECO_UNIT_SEARCH=sse2` against auto in one session; then against the recorded baseline.
- Expected (AVX-512, AVX2 in brackets):
  - indexes-flat 865 → ~460 (560) ms;
  - indexes-utf8 331 → ~130 (180) ms, ahead of JS's 250;
  - split-flat 386 → ~265 (290) ms;
  - indexes-rope 530 → ~250-300 ms.
- Also contains-*, rope-tiny-leaves, html-scan, csv-split, a dense split; and on the release preset for the
  musl change.

## N5. Inline fused `uncons` for flat Strings (string-slice-walk)

**Finding (corrects the first diagnosis).**
- The `Maybe` and the tuple are already gone: `EcoUnconsFusion` (`EcoUnconsFusion.cpp:156-205`, from
  `plans/string-search-split-uncons.md` F3) leaves two calls per step, `eco_string_uncons_char` and
  `eco_string_uncons_rest`. Inside them are ~11 out-of-line calls:
  - `firstCodePoint` → `unitRun` twice; `unitRun` is declared inline but compiled out of line and returns
    through memory;
  - `makeSlice` (`StringOps.cpp:94`) → `eco_alloc_with_roots` → three allocator layers with the stats
    hook;
  - `initHeaderForTag` (zeroes the object, switches on the tag);
  - an out-of-line `Allocator::wrap`.
- Hot samples sit on push/pop and indirect jumps: call overhead, not memory. GC is under 2 %.
- HEAP_025 says compiled code allocates only String leaves, so an inline rest slice amends it;
  `design_docs/kernel-retirement-survey.md:44` already planned this.

**Steps.**
1. `EcoUnconsFusion::rewrite`, char part, becomes an `scf.if` on `eco.string.shape %s`:
   - Empty gives -1;
   - a rope calls `eco_string_uncons_char`;
   - flat forms take an `eco.span.cursor<string, u8|u16>` and one `eco.span.read_char` (the same
     surrogate-pair rule as `firstCodePoint`).
2. Rest part, in the `Just` branch:
   - `used = 1 + zext(c > 0xFFFF)`, `rl = len - used`;
   - Empty when `rl == 0`;
   - a rope calls `eco_string_uncons_rest`;
   - otherwise a new op `eco.string.rest_view %s, %used, %rl`. It reads and writes memory, is not Pure, and
     goes on SpanToLLVM's may-collect list (`SpanToLLVM.cpp:527`).
3. Lower `rest_view` straight-line in SpanToLLVM (like `ListMakeChunkOpLowering`, `:2290`, so
   `EcoCapHoistPlan` sees its `__eco_alloc_inline(24)`):
   - resolve `s`; `tag = hdr & 0x1f`; `isView` = Slice or Utf8View; `isU8` = Utf8Leaf or Utf8View;
   - read the old offset (0 for non-views) before the bump;
   - after the bump, read `w8` from the relocated `s+8` (every String form is at least 16 bytes) and set
     `base = isView ? w8 : slotword(s)`, collapsing onto the root base. A Large String's base stays its
     header;
   - store the header word `composeHeader(isU8 ? Utf8View : StringSlice, 0, rl)`, the base (tagged
     `eco.boxed_slot`), and `(off0 + used)` with a zero hash in one i64.
4. The C++ fallback (ropes, and every runtime path that makes slices: `slice`, `split` parts, `sliceShare`):
   - `eco_string_uncons_rest_after(s, c)` skips the second decode;
   - `makeSlice`/`makeUtf8View` get a fast path (inline bump, one header-word store, three fields);
   - `wrap` is inlined; `unitRun`/`firstCodePoint` are force-inlined.
5. Follow-up: the same lowering for `eco.span.view` on flat forms (`lowerStringSub` now calls
   `eco_string_view`), for `left`/`dropLeft`/`slice` over 128 units.

Deferred: carrying `(string, offset)` through the loop instead of a rest (only self-tail-recursive loops,
needs versioning and escape handling).

**Invariants.** Amend:
- HEAP_025 (compiled code may build slices and views, collapsed onto the root base);
- HEAP_034 (the new inline allocation site);
- SPAN_010 and `plans/eco-span-04-string.md` D6;
- the `EcoUnconsFusion` header comment and `design_docs/theory/runtime/data-structures.md:69`.

**Tests first.**
- Extend `test/elm-conformance/src/UnconsFusionTest.elm` (node) with walks over:
  - a UTF-8 leaf, a UTF-8 view (`Bytes.Decode.string` at or above `utf8_view_min_len`), a Large String;
  - a slice of a slice, and a rope;
  - one-unit Strings (rest Empty), an astral pair first and last;
  - a lone high surrogate at the end of a slice (`String.left 1 "😀"`) and a lone low surrogate.
  Check `String.length rest` and `rest == String.dropLeft used s`.
- The same walks under a 64 KB nursery with the base in the nursery.
- span-codegen tests:
  - the `rest_view` lowering (header word, stores, `boxed_slot`);
  - a minor GC forced at the bump (as `span_cursor_survives_minor_gc.mlir`);
  - a FileCheck that the flat path calls nothing.
- The `ECO_UNCONS_FUSION=1` census counts stay the same.

**Gate.**
- string-slice-walk ≤ 233 ms (expected ~150; A alone gives ~350-400).
- No regression beyond 5 % on thrash-parse, csv-split, callbacks, parsers.
- Self-build wall (the compiler's lexer uses `uncons`).

## N6. The allocation path (ki-string-cons; also string-slice-walk, csv-split)

**Finding.** Each 1-4 byte String goes through about 12 out-of-line calls:
- `eco_string_builder_alloc` → `allocAsciiOut` → `eco_alloc_with_roots` → `Allocator::allocateFast` →
  `ThreadLocalHeap::allocateFast` → `NurserySpace::allocate` → `recordAllocation`;
- plus `initHeaderForTag` (which calls `recordTLHAllocOnCurrentThread`, a TLS lookup and a second
  `GCStats`), `initStringHashSlot`, `wrap`, `memset@plt` and `finishAsciiOut`.

That is ~67 % of samples, ~48 cycles per String, 14 of them in `recordAllocation` (62 % of those on one
histogram add).

The per-allocation histograms already miss compiled code's inline allocations (HEAP_034: accurate counts
need `ECO_INLINE_ALLOC=0`), so they are census instruments paid for on every runtime allocation.
`clear_page_erms` is not nursery churn: 5.1 % is the old generation's 128 MiB commit-ahead
`MADV_POPULATE_WRITE` on the `eco-gc-0` helper, and 3.2 % is first-touch huge-page faults in the eden's
first fill, which the suite's warm-up hides.

**Steps.**
- **B, stats off the fast path (first).**
  1. Inline `NurserySpace::allocate`, `ThreadLocalHeap::allocateFast` and `Allocator::wrap` in their
     headers.
  2. `bytes_allocated` comes from the bump-pointer delta at each minor GC (`objectBytesAllocated()`), which
     also counts inline allocations, so it becomes more accurate.
  3. The nursery, per-tag and String histograms and `objects_allocated` record only under a plain
     `bool alloc_census_`, set by a new `ECO_ALLOC_CENSUS=1` or by `ECO_INLINE_ALLOC=0`.
  4. Update the consumers: `heap-profile.py:740,1449` (set the flag; accept "census off"),
     `tg6-compare.py`/`tg7-compare.py`, `StringFormsCompareTest.cpp:279/314`, `GCHelperTest.cpp:754`.
  5. No atomics or locks, so the TLA+ census pins (`GCStats.*` → M7, `NurserySpace.cpp` → M3/M6) do not
     change. Keep the bump-delta accounting out of `TLA-REGION(TLH.minorGC)` or the M1/M5 canary fires.
- **C, inline short UTF-8 leaf allocation.**
  1. `SpanAllocOpLowering`'s string branch emits a new marker `__eco_string_u8_alloc(n)` when the width is
     u8 and `inlineAllocEnabled()`.
  2. `EcoBackend` expands it before `expandInlineAllocsDyn`:
     - fast arm when `(n-1) <u 31` and an exported `eco_utf8_strings_enabled` is true:
       `__eco_alloc_inline_dyn((n+15)&~7)`, the full header word `composeHeader(TagStringUtf8Leaf, 0, n)`,
       and 0 into the last word (no hash slot under 32 units);
     - slow arm: `eco_string_builder_alloc(n, 1)`.
  3. The payload memset is not needed: SpanGCSafety rejects a String builder written across a GC point
     (`SpanToLLVM.cpp:815`).
  4. Export `eco_utf8_strings_enabled` (set in `Allocator::initialize`, listed in `RuntimeSymbols.cpp` for
     the JIT); add the marker to `EcoMarkerFacts.h` as a possible collection.
- **D (if slice-walk or csv-split still lag), an inline bump in the C++ runtime.** A header-inline
  `tryBumpSmall(size, headerWord)` (one TLS read, one bump) used by `eco_alloc_with_roots` for constant tags
  and by the hot String producers (`allocAsciiOut`, `makeUtf8LeafFromBytes`, `uncons`, slices).
- **A (optional), a `bench` preset.**
  - `build-bench`: `ECO_GC_STATS=OFF`, `ECO_ASSERTS_ON=OFF`, `-gline-tables-only`.
  - `bench-eco-wrap.sh` reads `ECO_BENCH_TREE`; never mix trees through `ECO_RUNTIME_DIR` (stale `GCStats`
    layout, rc 139).
  - A new history series bridged by one run of the same source on both trees.
  - Costs 2-4 GB of disk (/work is 97 % full).
- **Side bug (test first, then fix).** With `utf8_strings_enabled=false`, `eco_string_builder_alloc(n, 1)`
  hands a UTF-16 leaf to a u8 cursor (`RuntimeExports.cpp:4846-4855`). Return a UTF-16 builder only to
  UTF-16 cursors, or make the u8 template paths check the flag.

**Invariants (C).** Amend:
- HEAP_025 (compiled code may allocate UTF-8 leaves under 32 units);
- HEAP_032 (the new creation site);
- HEAP_034 (a second user of the dyn marker);
- HEAP_088(a) (no hash slot under 32 units);
- SPAN_009.

**Tests first.**
- B: the GC banner still prints totals; census mode fills the histograms; minor/major/promoted counters are
  unchanged on a fixed workload.
- C:
  - `test/span-codegen` checks both arms, the size arithmetic, the header constant and the last-word store;
  - conformance and E2E: `String.cons`/`fromChar` with tail lengths 0, 7-9, 15-17, 23-25, 30, 31, 32+,
    non-ASCII Chars, UTF-16 tails, and `==`/`compare`/`Set`/`Dict`/SeqDict membership against literals;
  - all under `heap-config-gc-pressure.json`, and in the validate build with `ECO_NURSERY_POISON=1`.
- Side bug: `ECO_HEAP_CONFIG={"utf8_strings_enabled":false}` with `cons 'a' ""`.
- D: unit tests of `eco_string_builder_alloc` for n = 0, 1-31, 32, large, and with UTF-8 off.

**Gate.**
- ki-string-cons ≤ 32 ms (expected 25-32).
- After B: string-slice-walk ~-17 %, csv-split ~-10 %; a self-build triple with GC counters identical.
- No workload worse than +5 %.

## Measure

Per the user's rule, record the baseline once and compare each result to it; no alternating A/B reruns.
- **Before N1:**
  - a 15-run native-size baseline of the gate workloads above;
  - the recorded suite;
  - the self-build;
  - the JS-vs-native run at JavaScript sizes (`ECO=local-dev/bench-eco-wrap.sh node run.mjs --skip-elm
    --warmup 1 --runs 5`; the wrapper now builds eco JS for `.js` outputs).
- **After each workstream:** build once and measure its gate workloads once (15 runs) against that
  baseline.
- **At the end:** the suite, the self-build and the JS-vs-native run again.
- The full gate (and heap-validate) runs only on the user's go.

## Expected outcome

| Workload | JS | Native now | Expected native | Workstream |
|---|---:|---:|---:|---|
| string-rope-thrash-parse | 5 | 135 | 3-8 | N3 |
| string-search-indexes-flat | 257 | 865 | ~460 (still 0.56x: one-byte vs UTF-16) | N4 |
| string-slice-walk | 233 | 534 | ~150 | N5 (+N6) |
| string-search-indexes-rope | 245 | 530 | ~250-300 | N4 |
| list-walk-take | 206 | 377 | ~95-155 | N2 |
| fannkuch-redux | 209 | 342 | ~200-230 | N1 |
| string-search-split-flat | 260 | 386 | ~265 | N4 |
| ki-string-cons | 47 | 69 | 25-32 | N6 |

These are the agents' estimates, from instruction counts and microbenchmarks. indexes-flat and split-flat
stay behind JS until a one-byte String form exists.

## Results (2026-12-05)

Each workstream measured alone on the baseline (15 runs at JavaScript sizes; elm-tests, full E2E and the
self-build fixed point green for each), then all six together (`combined`, same checks: elm-tests 22,302,
E2E 3,286, fixed point same). Milliseconds:

| Workload | JS | Baseline | Alone | Combined |
|---|---:|---:|---:|---:|
| string-rope-thrash-parse | 5 | 125 | 2 (N3) | 1 |
| string-search-indexes-flat | 257 | 757 | 451 (N4) | 455 |
| string-slice-walk | 233 | 531 | 217 (N5) | 217 |
| string-search-indexes-rope | 245 | 530 | 335 (N4) | 334 |
| list-walk-take | 206 | 378 | 87 (N2) | 87 |
| fannkuch-redux | 209 | 333 | 150 (N1) | 155 |
| string-search-split-flat | 260 | 389 | 234 (N4) | 205 |
| ki-string-cons | 47 | 68 | 23 (N6) | 19 |

Combined: the 43 related workloads -13.8 % geomean, the suite (193, 5 runs) -9.3 %, the self-build 62.17 s
(baseline 62.16 s). Six of the eight now beat eco JS; indexes-flat and indexes-rope remain 1.4-1.8x behind.
Suite workloads up more than 5 %: 11 (51 down). Six sit inside the spread the six solo runs showed for
them; five sit above it, traverse-plain clearly (139 -> 153, solo 138-145), the others by 1-5 ms
(cb-list-filter-pap 81, array-map-char 33, seqdict-longkey-reuse 344, hasheddict-structkeys 182). Unconfirmed
(one 5-run suite).

## Risks

- N1: every `++` in every program (the compiler included) moves from C++ to a template; big appends get
  510-element segments instead of ~1021-element backings.
- N2: the fused expansion relies on forwarding headers appearing only during collections; a future
  mutator-visible compaction would break it (HEAP_030 note).
- N3: up to four flat copies stay alive (byte budget); the blank large allocation must be fully filled by
  every caller.
- N4: zmm down-clocking on some CPUs (override); Windows/clang-cl unverified (low priority).
- N5, N6-C: compiled code allocating String slices and leaves changes HEAP_025; GC safety at the bump
  (base read after relocation) is the critical review point.
- N6-B: tools that read the per-allocation histograms must opt in to the census.

## Done when

- Each workstream's gate is met or its numbers are recorded here with the reason it was stopped.
- The eight workloads are re-measured in the JS-vs-native run at JavaScript sizes.
- No other workload regresses beyond 5 %; the self-build is deterministic at its fixed point.
- The invariants and docs listed under each workstream are amended.
- The full gate is green on the user's go.
