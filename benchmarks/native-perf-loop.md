# Native performance loop (2026-12-14)

This loop works through `plans/native-perf-gaps-from-jvm-study.md` one item at a time:
implement the item, build, measure the tree once, compare with the reference, keep the win or
revert. The plan's targets come from `jvm-perf-diff.md`. The loop is eco native only.

## 1. What is measured

Every step runs `benchmarks/native-perf-loop.sh step <id> "<label>"`, which does:

1. **Build:** `cmake --build build` (front end guida.js, runtime, kernels, `eco-boot-native`), then
   wipe `examples/benchmarks/eco-stuff`. With `--wipe-pkg` it also wipes the package artifacts in
   `~/.eco` (use it when the front end changed in a way the package caches could hold).
2. **Bench binary:** `run.mjs`'s build step with `ECO=local-dev/bench-eco-wrap.sh` (Stage 1 front
   end, `--optimize`, the tree's `eco-boot-native`). The MLIR and the binary's hash are kept. The
   script warns if `eco.string.map` has no `callee` (not an optimized build).
3. **Suite**, at the history's fixed settings: `node run.mjs --skip-elm --skip-js --no-build
   --warmup 1 --runs 5`, every workload at its native size. Recorded in
   `local-dev/bench-history/suite/devbox-xeon6/` as run `<date>-npl-<id>` and kept as
   `stats-native-perf/<id>/suite.json`. Medians; noise about ±8 % per workload.
4. **Target set:** the plan's P0.3 list (in the script), one process per workload, warm-up 5,
   runs 25, the bench binary run directly under `/usr/bin/time`. Each workload's stdout keeps the
   JSON (median, mean, fastest, the runs in order) and the GC exit statistics (minors, minor time,
   majors, mark-sweeps, allocated bytes, old-generation peak). Summary in
   `stats-native-perf/<id>/targets.tsv`. Means; noise band ±5 %.

`native-perf-loop.sh compare <ref> <id>` prints the target table (mean, median, minors, RSS, flags)
and the suite summary (geometric mean, the workloads outside ±8 %, failures).

Both measurements need an idle machine: the script waits for a 1-minute load below 2.0. Nothing
else runs during a step: no build, test, `perf` or agent.

The self-build (`local-dev/bench-history/bin/selfbuild.sh`) runs at the end of each phase, and after
any step that changes the compiler's own hot paths (P3.6, P8.1 B).

## 2. The loop

The reference is the best tree so far: `base`, or the last kept step. A rejected step never becomes
the reference, and the reference is never re-measured (no A/B reruns).

1. `benchmarks/lss-loop-snap.sh verify np-<ref>`: the live tree matches the reference snapshot
   (`np-base` or `np-keep-<id>`).
2. Implement the item. Snapshot it: `lss-loop-snap.sh snap np-try-<id> "<name>"`, and save the
   patch: `lss-loop-snap.sh diff np-<ref> np-try-<id> > stats-native-perf/<id>/step.patch`.
3. Run the item's own new tests (the plan asks for tests first on bugs, and lit tests for new
   passes). Other correctness gates are owed, not run per step (§4).
4. `native-perf-loop.sh step <id> "<label>"`, then `compare <ref> <id>`.
5. Verdict (§3); write the entry (§5).
   - **Keep:** `lss-loop-snap.sh snap np-keep-<id> "<name>"`; it is the new reference.
   - **Reject:** `lss-loop-snap.sh restore np-<ref>`, `verify np-<ref>`, rebuild.

A step id is the plan item (`P2.1`, `P8.1-A`, ...). An item that needs a diagnosis first (P3.1,
P10.0) records it as an entry without a measurement.

## 3. The keep rule

- **Keep** when the item's target workloads improve by more than the band (target set: mean, 5 %),
  every workload's self-check passes, and no target workload gets worse by more than 5 % and no
  suite workload by more than 8 % for a reason the step explains. A single suite workload outside the
  band with no plausible link to the change is noise: note it, re-check it in the next step's run.
- **Keep, neutral:** a correctness fix (P1, P10.0) or an enabling step that the plan orders before a
  measured one (P3.3 before P3.4) is kept when it is neutral.
- **Reject** otherwise. The entry says why, and whether the item could come back in another form.
- A self-build wall change of 5 % or more stops the loop and is reported.

## 4. Correctness gates owed

Per the user's rules, the full gate runs only on the user's go, and `ECO_HEAP_VALIDATE` once at the
end (P6.3 asks for its validate run early). The checks owed by kept steps are listed here as the
loop goes:

| step | owed |
|---|---|
| P1 | StringOps unit tests ran (36/36, Rope 8/8, Hash 42/42); E2E string tests and the full gate owed |
| P3.3 | new lit test `test/codegen/fold_project_dead_construct_erased.mlir` (checked by hand: `ret i64 %0`; with `ECO_MLIR_DCE=0` a bump allocation; not yet run under lit); codegen lit suite and E2E owed |
| P3.4 | new E2E `test/elm/src/ListCursorLookaheadTest.elm` (run by hand: output matches, both walks accepted); E2E list tests and gate owed |
| P2.2 | FactsTest 8/8, CseTest 17/17, E92ConsDevirtTest 1/1, LayoutQualTest 16/16 ran; full elm-tests and the gate owed |
| P3.6a | new E2E `test/elm/src/ListAppendConsTailTest.elm` (run by hand: output matches Python); E2E list tests and gate owed |
| P4.1a | new E2E `test/elm/src/ListScratchSegmentsTest.elm` (12 M-element range; run by hand: output right, the segment builder ran 8 times under gdb); allocator unit tests (ChunkedListTest) and gate owed |
| P4.1b | new E2E `test/elm/src/ListScratchNestedTest.elm` (boxed pushes across 22 minors, nested accumulation that grows the stack; run by hand: right); EcoListTemplate codegen tests, allocator unit tests and gate owed |
| P4.2 | new E2E `test/elm/src/StringScratchInlineTest.elm` (ASCII/non-ASCII/astral, widening callbacks, nested String.map, long result; run by hand: right); String E2E tests and gate owed |
| P5.0 | no new test (attributes only); first run failed the bench build (cap hoisting rejects an untrusted gc-leaf declaration: the two names added to `isTrustedLeafDecl`); bytes E2E and gate owed |
| P5.1 | new E2E `test/eco-elm-bytes/src/BytesFormsInlineTest.elm` (empty, small, large, slice of each, slice of a slice; run by hand: right); `test/eco-elm-bytes/src` added to the snapshot DIRS; bytes E2E suite and gate owed |
| P5.2 | new lit `test/codegen/fold_project_thread_join.mlir` (on and `ECO_MLIR_THREAD_JOINS=0`; passed by hand); new E2E `test/elm/src/JoinThreadTest.elm` (Maybe Int threaded; three-constructor and Result cases compile and run right; run by hand); codegen suite, E2E and gate owed |
| P5.3 | new lit `test/codegen/fold_project_dead_caf_call.mlir` (pure CAF call dropped, logging CAF kept and printed under JIT, `ECO_MLIR_DROP_CAF_CALLS=0`; passed by hand); codegen suite and gate owed |
| P6.2 | no new test; StringScratchInlineTest run by hand under AOT and JIT, each also with `ECO_HEAP_CONFIG` `utf8_strings_enabled: false`: output identical to before; allocator unit tests (Utf8StringTest, KernelExportsTest reset the config) and gate owed |
| P6.3 | lits `list_cursor_fused_walk.mlir` and `test/span-codegen/array_map_alloc_keeps_statepoint.mlir` updated, both pass by hand; E2E programs of this loop re-run (ListScratchSegments, ListScratchNested under ECO_GC_THREAD=0/1/2, StringScratchInline, BytesFormsInline, JoinThread): identical; **validate run (`ECO_HEAP_VALIDATE`, the forward trap) owed and to be asked of the user**; gate owed |
| P7 | no new test; this loop's E2E programs re-run by hand: identical; allocator unit tests (wide objects, hash-slot Customs go to the slow path) and gate owed |
| P8.1A | E2E `test/elm/src/RopeAffixDescentTest.elm` (new: affixes on left- and right-deep ropes vs flat copies) passes by hand; unit tests 488/492 (forEachSegmentFrom, rope searches) pass; gate owed |
| P8.1 | kept A + C1 + C2: unit test "startsWith and endsWith on a long rope tested again go through its flat copy" (new: cache empty, filled, after a minor GC, evicted, heap reset each round) and the rope search/cache tests pass; RopeAffixDescentTest E2E passes; **FactsTest (startsWith/endsWith left the gc-leaf list) and elm-tests owed; BOOTSTRAP owed: the bootstrapped `eco` still marks the affix kernels gc-leaf, so a program it compiles must not run on this runtime until the bootstrap is redone**; gate owed |
| P6.4b | elm-tests (CafHoist 10/10 run), E2E under the new default, codegen lit; bootstrap DONE (also P8.1C2's) |
| P9.3 | Json.Auto E2E (lists, tuples, records, the empty record, encode of a malformed value never reaches it) owed |
| P9.4 | E2E equality programs and the Utils unit tests owed (equality's code paths moved); kernel license manifest updated |
| P9.2 | Json.Auto / Dynamic E2E and unit tests owed; TLA canary passes (M1 audit entry, TypeGraph.hpp pinned) |
| P8.2 | unit tests "one ASCII byte gives the shared one-unit String, across a reset" (new), HEAP_088 (two route tests now expect the shared leaf for one byte: `checkSharedUnit`), StringOps, literal, slice, CAF, permanent filters pass; E2E `test/elm/src/OneUnitStringTest.elm` (new) passes through the harness's JIT, standalone, with ECO_CAF_PERMANENT=0 and with ECO_INLINE_ASCII_UNIT=0; gate owed |
| P2.1 | FactsTest ran (8/8, row count 100 → 106); new E2E `test/eco-mlir/src/CharCaseGcLeafTest.elm` (CHECK-MLIR gc_leaf; pattern checked against the bench MLIR) not yet run; elm-tests and E2E owed |

## 5. Entries

| id | change | target mean (ref → new) | suite gm / outside band | verdict |
|---|---|---|---|---|
| base | tree at loop start, P0.1/P0.2 harness | — | — | reference |
| P1 | `buildBalancedRope` merges on part count (binary counter); test first (64 equal parts: height 63, bound 7) | none of the ten moves; string-concat 53.8 → 56.0, string-join 60.8 → 62.8 (in band) | −0.40 %; 6 better, 5 worse (none related) | **kept** (correctness, neutral); bench MLIR identical |
| P2.1 | Char facts rows (six kernels, `GcNone`); `registerKernelCall` takes gc-leaf from `KernelFacts.lookupSymbol` (also makes `String.startsWith`/`endsWith` declarations gc-leaf) | **cb-string-map-kernel 93.9 → 40.2 (−57 %)**; ja-roundtrip 82.6 → 77.3; cb-list-accessor 72.2 → 80.9 (code unchanged, suite 71 → 74: noise) | −0.80 %; cb-string-map-kernel −53.5 % | **kept** |
| P3.3 (+ P3.1 tooling) | `EcoFoldProject` erases trivially dead ops after folding (`ECO_MLIR_DCE=0` to keep them); `ECO_LIST_CURSOR_TRACE` diagnostic in EcoListCursor | **levenshtein 161.9 → 44.4 (−72.6 %)**; string-slice-large@26000 251.2 → 220.3 (−12.3 %, the dead `eco_intern_closure0`, P6.1); string-callbacks 36.8 → 32.1; list-short 49.4 → 54.0 (LLVM IR of its functions differs only in value names: noise) | −0.64 %; levenshtein −72.2 %; ki-string-to-int +18.8 % (LLVM IR unchanged: noise) | **kept** |
| P3.4 | EcoListCursor: a tail call may also be tag-tested / head-read and be a leaf more than once; a tail call used only so (lookahead) is stepped too; one step pair per tail call | **fasta 249.6 → 86.4 (−65.4 %)**, minors 296 → 49; list-short 54.0 → 50.9; cb-list-accessor 71.2 → 79.5 (flips between ~71 and ~80 from step to step) | −0.65 %; fasta −65 %, revcomp −57 %; nsieve +19 %, fib +12 % (no list walks: noise) | **kept** |
| P3.2 | EcoFoldProject merges a list projection into a dominating one of the same list (`ECO_MLIR_MERGE_LIST_PROJ`); 129 merges in the bench, 1,797 in the self-build MLIR, cursor rewrites unchanged (304 / 2,051) | fasta 86.4 → 85.6, levenshtein 44.5 → 44.9: flat | −0.37 %, flags both ways on workloads that flip from run to run | **rejected**: neutral, and P3.4 no longer needs it (each tail call is stepped on its own). Code and lit test kept in `stats-native-perf/pending/P3.2/` |
| P3.5 | the backend expands the `eco_cons_head_{i64,f64,char}` calls left after EcoListCursor into a cons-cell fast path (raw word at +8) with the call as the chunk path (`ECO_INLINE_PRIM_HEAD=0` keeps the calls); done without new markers, the calls keep their names until the LLVM backend | levenshtein 44.5 → 44.6, fasta 86.4 → 85.4, list-* flat | −0.39 % | **rejected**: neutral. After P3.3 levenshtein's walk is a cursor loop, so its head reads were already cursor markers. Code and lit test in `stats-native-perf/pending/P3.5/` |
| P2.2 | census (`local-dev/native-perf/kernel-gcleaf-census.py`, results in `stats-native-perf/P2.2/census*.txt`): in the bench every kernel declaration that is not gc-leaf returns a heap value; in the self-build `Eco.Hash.stringWithSeed` had no row. Rows added for `Eco.Hash.stringWithSeed`/`string64`; `modBy`/`idiv`/`remainderBy` rows rewritten as audited pure (they return 0 on a 0 divisor now, the old text said they throw) | bench MLIR and binary identical (sha 77007931a5686917) | −0.18 % | **kept** (neutral facts correction). This run is an A/A measurement: see the notes |
| P3.6 (minimum 16, first try) | named minimum `LIST_CHUNK_MIN_ELEMS`, 16 | **hung**: unicode-string ran 10+ min in `__eco_list_append_k1`. `appendOf` counted ys's cons prefix (`lengthOf`) before deciding the result's form, so with acc a cons spine every `word ++ acc` walked all of acc | — | stopped; exposed the bug fixed in P3.6a |
| P3.6a | `appendOf` passes no tail length; `link` counts the tail only on its chunk branch. New workload list-prepend-append (`[i] ++ acc`, `[i, i] ++ acc` onto a cons spine): before the fix 6 / 23 / 89 / 353 / 1,563 ms at n = 2k / 4k / 8k / 16k / 32k (quadratic), after 2 ms at 32k and 65 ms (median) at its suite size 2M | levenshtein 44.8 → 40.3 (−10 %); cb-list-map2-kernel +9.4 % (flip-flop) | −0.47 % | **kept** (complexity bug) |
| P3.6 (minimum 16, on P3.6a) | `LIST_CHUNK_MIN_ELEMS` = 16 for the runtime builders and the reverse/link templates (the map family already emits cons cells, SPAN_015) | list-short 51.4 → 56.4 (+9.9 %, minors 91 → 94); fasta, levenshtein, list-map flat | +0.51 %, 11 worse (fannkuch-redux +32.9 %, nqueens +11.5 %) | **rejected**: no short-list gain; 32 not tried (same direction). Kept the named constant at 4 (identical code) and amended HEAP_039 ("solely by the flag" → the list.chunks attribute and the flag together) and data-structures.md |
| P4.1a | a scratch accumulation too long for one chunk chain (`chunkChainFits`, a quarter of the nursery) is built as several chains of a fitting size, from the tail end, instead of one out-of-line `alloc::cons` per element (both finish functions) | **list-fold 169.3 → 47.7 (−71.8 %)**, minors 63 → 15, RSS 2,293 → 382 MiB; ctor-tokens, dc-array-map-boxed flat; ja-roundtrip +5.1 % (its lists fit one chain: noise) | +0.08 %; list-fold −67 %; the WORSE flags are flip-flop workloads | **kept** |
| P4.1b | the list scratch stack is a POD record {bits, kinds, len, cap}; the backend expands `eco_scratch_push_{scalar,boxed}` into an inline store with the call as the full-stack path (`ECO_INLINE_LIST_PUSH=0` keeps the calls); boxed words through `__eco_hptr_to_slot` | **list-fold 47.7 → 33.7 (−29 %)**, list-filter −34 %, list-short −17 %, list-map −16 %, ctor-tokens 87.2 → 81.2 (−7 %), ja-roundtrip 83.0 → 77.7 (−6 %) | **−1.43 %**, 20 better; seqdict-update +26 % (flip-flop: 138 → 115 at P3.5) | **kept** |
| P4.2 | the String unit scratch is a POD record {data, len, cap}; the backend expands `eco_string_scratch_push_cp` into an inline BMP store with the call for a surrogate pair or a full buffer (`ECO_INLINE_STRING_PUSH=0`); `finish` reads raw pointers (no per-element vector checks) | **cb-string-map-kernel 40.1 → 18.7 (−53 %)**, cb-string-filter-char −47 %, string-callbacks −18 %; cb-bytes-map-lambda +9.6 % (no String scratch; +12 % at P3.6-16 too: layout) | −1.07 %; dc-string-map-filter −35 % | **kept** |
| P5.0 | `elm_bytebuffer_len`/`_data` declared gc-leaf (SpanToLLVM) and trusted (`EcoMarkerFacts.h isTrustedLeafDecl`): they read through resolveFast and never allocate | cb-bytes-map-lambda 93.3 → 86.4 (−7.4 %, undoing its P4.2 layout swing: 85.1 before) | −0.06 % | **kept** (enabling P5.1) |
| P5.1 | the backend expands `elm_bytebuffer_len` (header.size, any form) and `elm_bytebuffer_data` (in-object bytes for a plain buffer through `__eco_hptr_to_raw`, the call for large and slice forms) inline (`ECO_INLINE_BYTES_ACCESS=0`) | **cb-bytes-map-lambda 86.4 → 42.3 (−51 %)**; other bytes workloads flat | +0.28 %; string-join 65 → 79 (runs 66-85), nbody 111 → 133 (its two-level flip-flop), parser-chomp 60 → 67: no Bytes code, layout | **kept** |
| P5.2 | EcoFoldProject threads joins: an `scf.if`/`scf.index_switch` result used only by `get_tag`/`project.custom`, every branch yielding a construct or constant, is replaced by extra join results (tag constant, field operand, or a zero/Empty placeholder where the branch has no such field); the construct dies (`ECO_MLIR_THREAD_JOINS=0`) | **cb-bytes-map-lambda 42.3 → 19.6 (−54 %)**, minors 225 → 0, RSS 231 → 25 MiB (85 → 20 over P5.0-P5.2) | −0.98 %; cb-list-filter-pap 64 → 77 and fib 122 → 137 are their two-level layout flip-flops | **kept** |

| P5.3 | EcoFoldProject's dead-op erasure also drops an unused `eco.call` of an `eco.caf_memo` thunk whose body has no regions and only ops `wouldOpBeTriviallyDead` accepts (no call, log or crash; the slot is read only through the guarded call sites) | **cb-bytes-map-lambda 19.6 → 16.0 (−18 %)**; Phase 5 total 85 → 16 | +0.28 %; the WORSE rows are flip-flop and array-get workloads (no CAF change) | **kept** |
| P6.1 | checked, no change: after P3.3 no StringSpans slice function calls `eco_intern_closure0` (bench LLVM IR at P5.3: 1,108 calls, none in a slice path; ja-roundtrip's `roundTrip` interns one closure at entry and uses it; the rest are workload tables, parser CAFs and used closures) | - | - | **done by P3.3** |
| P6.2 | the backend replaces each `eco_utf8_strings_enabled()` call with a load of the exported byte `eco_g_utf8_strings_enabled`, which `Allocator` writes at initialize and at reset with a new config (`ECO_INLINE_UTF8_FLAG=0`); JIT symbol mapped | **string-slice-large −6.9 % (and −7.0 % at 26000)**, string-slice-small −7.1 % | −0.33 %; cb-string-filter-char back from its P5.3 dip | **kept** |
| P6.3 | compiled code reads objects with no forwarding check: `expandInlineDerefs` replaces each `__eco_resolve_fwd` marker with its operand; a validate build tests the header and traps on a forward; `ECO_INLINE_FWD_CHECK=1` restores the check until P12. HEAP_030/006, FORBID_HEAP_002, SPAN_004 and garbage-collector.md amended; `scheduleCompaction` documented as test-only | **suite −6.83 % (76 better)**: array-get-1k −49 %, array-get-1m −40 %, floyd-warshall −37 %, ctor-known −33 %, string-slice-large −19 %, levenshtein −17 %, cb-bytes-map-lambda 15 → 9, list-reverse −27 % | prng 135 → 170 (+26 %, real: see notes), array-bsearch-1m 1347 → 1538 (+14 %, open) | **kept** |
| P6.3s | SelectionDAG store merging off (`-combiner-store-merging=false`, set once in `runEcoBackend`; `ECO_DAG_STORE_MERGING=1` keeps it) | prng 170 → 128 (−25 %), traverse-hashed −12 %, seqdict-equality −13 % | −0.34 %; but brainfuck 102 → 114, bytes-u8-rows 123 → 136, string-compare-prefix 124 → 136, cb-array-filter-kernel 35 → 41 (target set +15 %): merged stores help those | **rejected** (a trade; code in pending/P6.3s) |
| P7 | `initHeaderForTag` writes inline every header whose `size` is the byte size (cons, chunk, view, tuples, boxes, arrays, Json views ...) and a Custom/Record no wider than its header's kind slots; `Allocator::wrap` inline, its checks (`wrapCheck`) only in a validate build | **ja-roundtrip 81.4 → 67.4 (−17 %)**; list-fold, fasta, levenshtein flat | **−1.81 %**, 18 better (parser-chomp −21 %); cb-array-filter-kernel 35 → 41 (36-41 before P6.3) | **kept** |
| P3.7 | measured, no change: uprobes on the P7 bench, one run each: fasta (350000) 9 `eco_list_tail_hybrid` calls, 23 `consChunkView`; levenshtein (70) 21,024 and 21,096 (about 0.2 ms of 34 ms) | - | - | **nothing left** |
| P8.1A | `forEachSegmentFrom` descends straight to the leaf holding `off`, resolving the left child for its length and the right one only when taken or reached; the stack holds only right children the range reaches | **string-search-affix-rope 145 → 95 (−34 %)**; affix-flat/-utf8 flat | −0.02 %; the "worse" list is P7's flip-flop set (parser-chomp, seqdict-equality, sha256 back to their P6.3 values) | **kept** |
| P8.1B | (A + B) `appendRope` concatenates AVL-style (`concatBalanced`, `balanceRope`), and a short piece joins the last (first) leaf through a copied spine path (`mergeAtEnd`) | string-search-affix-rope 95 → 35 (−63 %) | **string-append 75 → 185 (+146 %)**: about 15 rope nodes, each with a hash compose, per short append | **rejected** (code in pending/P8.1B; B2 replaces it) |
| P8.1C1 | (A + C1) `startsWith`/`endsWith` read a rope through the flat-copy cache when it holds one (`cachedFlatHaystack`, no allocation) | affix-rope 95 → 96: nothing fills the cache there, as the plan said | −0.29 %, the flip-flop set both ways | neutral; held as C2's base |
| P8.1B2 | (A + B2) as B, but the top node may keep a tail (head) leaf that short appends grow in O(1); a short piece that does not fit joins the old tail into the body (AVL) and becomes the tail | affix-rope 95 → 34.5 (−64 %); string-append 75 → 76.5, concat/join flat | −0.29 %, the C1 noise set; self-build median 57.87 s vs A's 57.03 (+0.8 % by mean, inside the spread) | not kept: C2 is lower (code in pending/P8.1B2) |
| P8.1C2 | (A + C1 + C2) `startsWith`/`endsWith` go through `searchHaystack`, so the second consecutive test of a long rope copies it flat into the cache; GC points now: Facts rows `GcUnbounded`, FactsTest's gc-leaf list without them | **affix-rope 95 → 28.6 (−70 %)**; RSS 287 → 327 MiB | −0.10 %; string-eq-mixed 92 → 115 is noise (no affix calls; 91 at the next step); self-build 56.93 s (−0.2 %) | **kept** (lowest affix-rope; table in the plan) |
| P8.1BC | A + B2 + C1 + C2 | affix-rope 29.4 (C2 alone 28.6): B2 adds nothing once C2 is in | +0.53 %, noise both ways | not kept |
| P8.2 | 128 shared one-unit ASCII Strings (UTF-8 leaves in PermanentSpace, slots filled as literals', `eco_g_ascii_unit_strings`, built once at the first `initialize`); `makeUtf8LeafFromBytes` returns one for one ASCII byte; compiled `String.slice`/`left`/`right` of one UTF-8 unit and `String.cons c ""` load it (new op `eco.string.ascii_unit`, lowered to a gc-leaf call EcoBackend turns into a typed table load; `ECO_INLINE_ASCII_UNIT=0` keeps the call); HEAP_088 amended. UTF-8 only: UTF-16 mode allocates as before | **string-slice-large 17.4 → 15.9 (−8.9 %, minors 34 → 20)**, the ×10 size the same; ki-starts-with 43.9 → 34.8 (−21 %) | −0.71 %; dict-int 97 → 113 and ctor-maybe 152 → 168 use no Strings (ranges 96-110, 149-159 before) | **kept** |
| P8.3 | investigated, not implemented: string-slice-large's hot function is `firstCode t` (`String.foldl` over `String.left 1 t`, `t` a parameter); the fold's operand is the merge of Empty, `t` itself (the whole range), the shared/copied UTF-8 unit, a runtime extract and a rest view, two of them of unknown tags, so no producer attribute narrows the consumer's kind switch; inlining `firstCode` does not help (the caller's `t` is such a merge too). Narrowing would need the consumer duplicated into the producer's branches (tail duplication), a different item. The jump-table dispatches are a few % of the lambda in the P8.2 profile | - | - | **not done** (no target) |
| P8.4 | profile only (P8.2 bench, affix-utf8 130000 rounds, ~0.69 µs a round). Self time: CRC of the spoiled affixes at `++` (hash-reuse policy 4, `hashUnknown`: `String.dropRight 1 s ++ "Z"` hashes the 1,023-unit part every round) **~22 %**; list building, `List.map` and `==` of the 8 Bools ~25 %; kernel-call overhead around the compare (searchHaystack, unitRun, search_census::note, startsWith/endsWith) ~9 %; drop/append/UTF-8 width and copy ~8 %; nursery page clearing (`clear_page_erms` from `madvise`) ~4 %; the compare itself is not in the list. No plan item covers the first two: follow-ups F1, F2 in the notes | - | - | **reported** |
| P9.1 | not needed: `Elm_Kernel_Json_run` already skips `DecodeCtx` for an Auto decoder and `decodeAuto` already answers a view of its own type before any other work; hoisting the check would save one call. In the P8.2 profile decode (`runDecoder` + `decodeAuto` + `Json_run`) is ~6 % of ja-roundtrip | - | - | **no change** |
| P9.2 | type-graph accessors inline (`graph`, `meta`, `builtinOf`'s metadata path, `isOpaque`, `isFunctionBearing`, `ctorAt`, `ctorName`, `fieldType`, `ctorFieldType`, `string`; `g_graph` in `tg::detail`); `tg::view` fills one `View` on every path (`viewCustom` writes the caller's), so it is built in place. P8.2 profile: 32 % of `view` and 40 % of `nodeOfSlot` on one 16-byte reload of fields just written piecewise (a failed store forward). Canary: M1 AUDIT.md entry, new census pin TypeGraph.hpp | **ja-roundtrip 70.0 → 62.3 (−10.9 %)**, ja-decode-text 396 → 366 (−7.5 %) | +0.01 %; compiled program byte-identical, so the array group's rises (array-get-1k 45 → 50, flatarray-get-1m 18 → 20; inline code that never reads the graph) are noise | **kept** |
| P9.2b | `nodeOfSlot` takes its own `s` unless `view` peeled a Hashed wrapper (the type then differs), so it no longer reloads `v.slot`, which `view` has just stored in two halves (44 % of `nodeOfSlot` after P9.2) | ja-roundtrip 62.3 → 64.6 (+3.6 %): `nodeOfSlot` 13.4 → 9.1 % of the run, the time reappears in `runDecoder`, `materialize` and the lambda | +0.67 %, noise (fib, list-prepend-append) | rejected (code in pending/P9.2b) |
| P9.4 | (b) `eqHelp` is a small front for two Customs of one ordinary constructor (not a Dict node, SeqDict or Json.Value), field by field; everything else goes to the former body, now `eqHelpGeneral` (noinline). (a) a boxed field whose two words are identical is equal without being resolved (`eqHelp(p, p)` and the compiled first arm, CGEN_076, already say so). Kernel license: re-audit rows for the 9 licensed kernels in Utils.cpp, manifest updated | **ja-roundtrip 62.3 → 56.8 (−8.9 %)**; equality 15.8 → 9.7 % of the run (~5.5 ns an iteration) | +0.27 %; seqdict-equality 246 → 284 (range 228-284; its compare is on unboxed Int entries, which never reach `eqHelp`), fib / ki-string-to-int on their usual flip | **kept**; still ~5.5 ns, so the design note `plans/type-specialised-equality.md` (not-started). Open point: ja-roundtrip is linear here (59.0 ns an iteration at 1 M, 59.8 at 4 M) |
| P9.3 | runtime form, no compiler change: `json::fromTyped` answers a List, tuple or record type (no builtin kind, not opaque, the tuple/record passing `tg::view`'s shape test) with its view at once (`viewsAtOnce`), the answer `nodeOfSlot` + `materialize` give, without building a Node and a tg::View. Due because encode was still ~16 ns an iteration after P9.2/P9.4 (28 % of the run). The front-end fusion (no Dynamic allocated) is not done | **ja-roundtrip 56.8 → 51.3 (−9.6 %)** | −0.13 %; cb-list-filter-pap 59 → 77 (flip-flop list; never calls `fromTyped`) | **kept** |
| P10.0 | diagnosed, no change. list-fold no longer shows it (after P4/P5: 7 minors in 14 runs, 138 objects promoted, old gen 30.5 MB). dc-array-map-boxed (14 runs): the garbage-fraction trigger fires at the first chance, before any major (t = 0.12 s); its incremental cycle spans 36 minors, and the 23.5 M objects promoted meanwhile (about 900 MB) survive it as allocate-black bytes; the trigger baseline already excludes them (HEAP_057), so the second trigger fires soon after, but its cycle has not ended when the 63rd and last minor runs: old gen peak 1,899 MB, 1 mark-sweep. A finish only comes early on pressure against the 20 GB cap or on deferred large bodies (HEAP_084). Shorter cycles (`incremental_mark_slices`): 32 → 8 → 2 slices give mean 121.8 → 129.2 → 141.3 ms and old-gen peak 1,914 → 696 → 367 MB: memory for time, so a user decision (an early finish on in-cycle promoted bytes against the t0 live estimate, shaped like HEAP_084, would be the mechanism), not a loop item | - | - | **no change** (decision for the user) |
| P10.2a | promotion age 2 (config experiment, `ECO_HEAP_CONFIG` `promotion_age`; no code). Three GC workloads, 10 runs: list-fold 35.5 → 35.0, dc-array-map-boxed 118.7 → 125.2 (promoted 33.1 M → 9.9 M objects, old-gen peak 1,479 → 541 MB), ctor-tokens 82.6 → 79.9 (promoted 3.3 M → 125, peak 155 → 92 MB) | **self-build 56.91 → 58.56 s (+2.9 %, outside age 1's spread 56.80-58.05)**, promoted 8,300 → 8,000 MiB, peak RSS 7.27 → 6.59-7.12 GB | - | rejected (the default stays 1) |
| P10.2b | not done: pretenuring is limited to pointer-free backings (HEAP_005/038/062), and none of the three GC workloads promotes one now (list-fold no longer promotes; dc-array-map-boxed and ctor-tokens promote pointer-bearing backings) | - | - | **no target** |
| P10.3 | measured with `ECO_GC_MINOR_THREADS` (10 runs): ctor-tokens 8 / 4 / 2 / 1 workers = 83.7 / 82.9 / 78.7 / 92.6 ms; dc-array-map-boxed 116.1 / 145.2 / 184.4 / 252.7. A cap could win at most ~5 ms (6 %, inside the noise band) on ctor-tokens, and dc-array-map-boxed needs all 8, so a deterministic cap (GC_DET_001, M6) is not worth its design | - | - | **no change** |
| self-build at P9.3 | phases 8-9 runtime changes: 56.91 s (P8.1C2 56.93) | - | - | record |
| P6.4a (void) | first try ran with `ECO_CAF_HOIST=1`, which the compiler no longer reads (it warns: set `cafMemo.hoist.enabled` in eco-config.json); no hoisting happened, so its numbers measured nothing and the step's directory was removed | - | - | void |
| P6.4a | full CAF hoisting (`cafMemo.hoist.enabled` in a temporary examples/benchmarks/eco-config.json; the existing pass, default-off since Run V) | ctor-tokens 79.8 → 23.6 (the constant `Group [ Word "a", Gap ]` in `tokenFor`), but the pass also hoists the closed per-iteration bodies of benchmark loops (`\_ -> ...`): ja-decode-text 369 → 0, dc-json-array-dict 140 → 1, ja-roundtrip 51 → 5, binary-trees 107 → 44, so the suite stops measuring them; Run V found the self-build 1.5 % slower | geomean −6.62 % (not comparable) | not kept as such; led to P6.4b |
| P6.4b | CafHoist **data-only mode**, default-on in optimized mode (`cafMemo.hoist.constData`, off in dev mode): candidates are closed constant data only (a non-empty list, tuple, record or constructor application of literals, unit, constructors and such data, holding a list, tuple or record), so no computation moves; hash token `cafhD=1`; CGEN_069 amended; 5 new CafHoistTest tests (10/10 pass). 24 constants hoisted in the bench program | **ctor-tokens 79.8 → 23.4 (−70.6 %)**, minors 59 → 30, RSS 940 → 428 MiB | −0.62 %; the other hoisting sites are setup code and one-off accumulators (SeqDict `rebuildWith`, once per rebuild); seqdict-collide 114 → 129 (hashing 4,200-unit keys) and matmul 109 → 123 in their noise ranges. Self-build with the bootstrapped (pre-change) eco: 57.43 s (P9.3 56.91, spread 56.80-58.05), the pass's compile cost | **kept**; bootstrapped (fixed point reached), self-build with the compiler itself built this way 57.35 s (57.03-57.70; P9.3 56.91), flat |
| P6.4 rest | not done. ctor-tokens after P6.4b (23 ms): page clearing 18 %, minor-GC copying of the live token list ~20 %, the map loop 16 %, the fold 12 %, `tokenFor` 3.5 %. The map loop's hottest instruction (16 % of it) is the allocation pointer's TLS load after the call of `tokenFor`, which may allocate (it calls the hoisted constant's thunk, a GC point), so the reload is required; where no call intervenes, `expandInlineAllocs` already leaves the per-bump load for LLVM to forward. Inlining `tokenFor` would keep the thunk call. list-fold's fold loop: the plan rates it at parity; dc-array-map-boxed's builder: no visible cost (plan) | - | - | **no change** |
| P6.5 | not done: string-callbacks' hot function (45 %) has its samples spread over the per-element work (no instruction above 6 %), none on a cursor re-derivation; the plan's condition (a measurable cost) does not hold | - | - | **no change** |
| P11 | design note `plans/compact-custom-record-headers.md`: ctor and small-object kinds move into the header's 32-bit `size` (field count needs 11 bits); Customs of 1-5 fields and Records of 1-13 fields lose their second word. Self-build: every promoted Custom but 15 K has 1-5 fields; promoted bytes −15.7 % (−1,304 of 8,311 MiB), nursery copying −1.43 GiB, about 1 % of the wall from GC volume plus an unmeasured mutator share; dc-array-map-boxed −19.9 % promoted. Step 0 before any plan: pad Customs/Records by 8 B and measure the inverse | - | - | **design only** |
| P12 | close-out: the `ECO_INLINE_FWD_CHECK` switch removed (HEAP_030 amended); bench program byte-identical to P6.4b. Measured against `base`: **suite −15.67 % (125 better, 6 worse)**; targets met but ja-roundtrip (51 vs ≤ 50); see the plan's P12 table. Self-build 57.35 s (Dec 12 pre-loop 62.74 s) | cb-bytes-map-lambda 83 → 9, affix-rope 148 → 28, cb-string-map-kernel 94 → 19, list-fold 162 → 32, levenshtein 163 → 33, ctor-tokens 88 → 23, fasta 253 → 85 | prng 137 → 186 and array-bsearch-1m 1,352 → 1,512 (both since P6.3; notes) | **done** |
| P12b | close-out checks (elm-tests 22,609/3 failed; codegen lit 509/3 failed; unit groups wide, HashSlot, getObjectSize, Minor GC, threaded-gc, SD-26 all pass) found: (1) **a P6.4b regression**: data-only hoisting moved `Bytes.Decode.loop ( 3, [] ) step`'s closed initial state into a CAF, so bytes fusion no longer recognised the count loop (ReifyLoopTest, 2 tests). Fix: data-only mode hoists nothing inside the arguments of an `elm/bytes` function call (CafHoist `bytesSpecs`; module doc, CGEN_069). (2) ConfigModeDefaultsTest: `hoist.constData` added as the ninth front-end switch dev mode turns off. (3) Three lits: `fold_project_dead_caf_call` and `fold_project_thread_join` (written in this loop) used CHECK-NOT patterns that the harness reads over the whole output and that matched the module's own `@pure_val` / `declare @eco_bump_state`: now they name the calls; `inline_alloc_tuple` runs with `ECO_MLIR_DCE=0` (its tuples are only projected, so the P5 folds erase them) and expects the current capacity-hoisting grouping (the first tuple2's own diamond, then one 56-byte ensure after the box call). All re-run: pass. Bench: 23 hoisted constants (24 at P6.4b: the one dropped is a `Bytes.Decode.loop` initial state); bytes-* flat. Bootstrap re-run after the fix: OK | suite +0.32 % vs P12 (noise; the flags are flip-flop workloads within their ranges) | - | **kept** |
### Notes

- Follow-ups found by the loop (not plan items):
  - **F1** hash-reuse policy 4 hashes a long part with an empty slot at every `++` (`BuildHashConfig::hashUnknown`,
    StringOps.cpp `partRaw`): 22 % of string-search-affix-utf8, whose Strings are never hashed. Candidates: compose
    only from parts whose slots are already filled (hashUnknown off for appends), or a per-build unit budget for
    long parts. Weigh against hashing-heavy workloads and the self-build.
  - **F2** nursery pages cleared by the kernel after `madvise` (`clear_page_erms`): 14 % of string-slice-large,
    4 % of affix-utf8. Nursery geometry / decommit policy, which the user put outside this plan (P10 decision).
  - **F3** `ecoc -emit=jit` cannot run programs that use the list scratch (eco_scratch_* and eco_list_scratch_state
    are not in RuntimeSymbols; pre-existing at np-base); the E2E harness's JIT finds them.

- P6.3's prng regression: with the per-field forwarding branches gone, SelectionDAG merges `xor128`'s copied field
  pair into a 16-byte load at offset 24 of the record the previous iteration wrote as a 16-byte store at 16 and an
  8-byte store at 32: the load spans two stores, so store-to-load forwarding fails every iteration. Relinked with
  `--combiner-store-merging=false`: prng 181 → 128 ms (array-bsearch-1m unchanged: another cause). Tried as P6.3s: rejected, a trade (merged stores help brainfuck, bytes-u8-rows, string-compare-prefix). Open
  follow-up: avoid only the hazard (a merged field-pair *load*), which LLVM has no switch for.

- P5.2 follow-up (not done): a join whose branches nest another join (`if .. else if ..`), or whose constructors hold
  fields of different types at one index (`Circle Float | Rect Int Int`), is not threaded: that needs the tag that
  guards each projection. `Maybe String` (nullable) and `Result` (tagged word) build no construct at this point.

- **Trap:** never pipe `lss-loop-snap.sh restore` into `head`: the script dies of SIGPIPE after the first
  line and leaves the tree half restored (it happened at P3.6; `verify` after every restore).

- **A/A noise (P2.2, identical binary):** the target set's means moved up to ±9 % (list-map-cons +8.9 %,
  bytes-f32-rows +5.1 %) and suite medians up to ±18 % (flatarray-get-1m-boxed +17.8 %, nbody +16.7 %,
  string-search-split-flat +16.2 %, nsieve −16.8 %, cb-list-accessor −12.3 %). These workloads flip between
  two levels from process to process; a flag on one of them needs a code reason before it counts.

- **Layout noise.** P1 changed only the runtime, and the bench MLIR is byte-identical, yet
  cb-array-filter-kernel moved −10.5 % (target mean) and −12 % (suite), and array-get-1m +12.5 %
  (suite): relinking shifts code layout. A move of about 10 % in one workload unrelated to a step's
  change is therefore within noise, even in the target set.

