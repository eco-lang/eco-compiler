---
status: partial
updated: 2026-12-01
remaining: "full gate (runtime and parser kernel changed); only targeted tests run so far"
---

# Native String slow cases: append, rope walks, mixed-form equality, `uncons`

The JS-vs-native benchmark run of 2026-12-01 (`local-dev/bench-js-vs-native-2026-12-01.json`)
left four String workloads slower natively than on V8. A `perf` profile of each found a different
cause:

| Workload | Elm JS | eco native | Cause |
|---|---|---|---|
| `string-html-scan` | 8 ms | 27 ms | `++` copies its whole result below `string_flatten_limit` (128 Ki units), so building a page by 8,000 appends copies about 236 M bytes |
| `string-search-rope-tiny-leaves` | 103 ms | 230 ms | a rope of 16,384 64-unit leaves, about 16,000 deep, walked per search with a growing `std::vector` stack and one callback per leaf |
| `string-slice-walk` | 82 ms | 549 ms | `String.uncons` makes a slice, a tuple and a `Just`; the `Just` goes through two `std::vector`s (two `malloc`/`free` pairs) |
| `string-eq-mixed` | 195 ms | 273 ms | `equalSlow`/`compareSlow` compare two Strings of different forms one unit at a time, branching on each segment's width per unit |

V8 flattens a cons string in place the first time it is searched; eco's heap is immutable and its
collector has no write barrier, so a rope cannot be replaced by its flat copy. The fixes below keep
ropes immutable and instead keep them shallow and their leaves large, and read them without
copying.

## S1. `Just`, `Ok` and `Err` without `std::vector`

`alloc::justKind`, `ok` and `err` (`HeapHelpers.hpp`) build a one-element `std::vector` and call
`custom`, whose `allocWideContainer` builds a second one for the roots. Add `alloc::custom1(ctor,
value, kind)`, a one-field Custom allocated as `tuple2` is (`eco_alloc_with_roots` with a stack
root), and route the three through it. Every kernel that returns a `Maybe` or `Result` gains.

## S2. Run-by-run equality and ordering of mixed forms

`equalSlow` and `compareSlow` (`StringOps.cpp`) keep their segment collection but compare the
overlap of the current two segments as one run: `memcmp` when both are the same width, and a
branch-free widening loop in blocks for UTF-8 against UTF-16. A difference found in a block is then
located unit by unit for `compareSlow`'s sign. HEAP_025's "never flatten, segment by segment,
width-aware" is kept.

## S3. `++` builds a rope once one side is long, merging short leaves

`StringOps::append` copies when the total is at most `string_flatten_limit`. Change it to copy only
when the total is at most that limit **and** both operands are shorter than the new
`string_append_rope_min` (16 Ki units, a heap-config field like `string_flatten_limit`), and
otherwise build a rope. A long accumulator is then never copied again.

Repeated short appends would then make ropes of tiny leaves (the `rope-tiny-leaves` shape), so the
rope path merges: when `a` is a rope whose right child is not a rope and that child plus `b` is at
most `kRopeLeafMergeMax` (1 Ki units), the result is `rope(a.left, a.right ++ b)`, and
symmetrically for a short `a` prepended to a rope whose left child is a leaf. Leaves of a String
built one short piece at a time are then about 1 Ki units, so a 1 Mi-unit String has about 1,000 of
them, not 16,384.

`concat` and `join` keep their rule (their pieces are known up front and the result is balanced).

## S4. The parser reads slices and ropes in place

`elm/parser`'s primitives (`ParserExports.cpp`) copy any slice or rope into a leaf at **every** call
(`parserFlatten`), and `Parser.run` passes the same source String to every call. S3 makes more
Strings between 16 Ki and 128 Ki units ropes, so this cost would reach ordinary parses. `ParserStr`
gains a view of a slice (a pointer into its base, as `singleSegmentView` gives) and a view of a
rope that reads one leaf at a time: `at` keeps the leaf it last read and, for a unit outside it,
walks down from the root to the leaf holding the unit (one step per level, by the left children's
lengths). No primitive then copies or allocates to read its source.

The first version collected every segment of the rope at each call. The parameter-sweep test cells
(`benchmarks/string-param-sweep.md`) showed the cost: at `string_flatten_limit=8K`, `csv-parser`'s
document (a `String.join` of 400 rows, about 12 Ki units) became a rope of about 800 leaves and the
parse took 30.4 s instead of 0.22 s, one collection of 800 segments per character; at
`string_append_rope_min=1K`, `sexpr` and `csv-parser` were 1.8x and 2.2x slower. The walk replaced
it.

## S5. Rope walks reserve their stack

`forEachSegmentEx` and `forEachSegmentFrom` start their explicit stacks at 32 entries. Reserve the
rope's leaf count instead (capped), so a deep rope does not regrow the vector on every walk. With S3
the ropes built by appends are much shallower, so this matters mostly for older shapes (`concat` of
many tiny pieces).

## S7. `==` and `compare` stop at the first difference

`equalSlow` and `compareSlow` (S2) first collected every segment of both Strings, so two ropes that
differ in their first unit still cost a walk over all their leaves: at
`string_append_rope_min=1K`, `string-eq-prefix` went from 10 to 121 ms. A segment cursor
(`SegCursor` in `StringOps.cpp`) now yields one segment at a time from an in-order walk, and the
comparison stops at the first difference.

## S6. `split` builds a part spanning rope leaves from those leaves

Found by the first measurement of S1-S5: `string-search-split-rope` went from 161 to 211 ms. `split`
already cut a part lying inside one rope leaf from that leaf, but a part spanning two leaves was
sliced from the rope's root, one recursion level (and root guard) per level of a left-leaning rope.
With S3 the rope starts at 16 Ki units instead of 128 Ki, so more parts span leaves and the walk is
deeper. A spanning part is now appended from the pieces of the leaves it covers (`split` in
`StringOps.cpp`), so no part walks the rope.

## Out of scope

- Rebalancing ropes on construction (S3's leaf merging keeps append-built ropes shallow enough; a
  rope built by appending long pieces one by one is still left-leaning, one level per piece).
- Fusing `case String.uncons s of Just ( c, rest )` in the compiler, so no `Maybe` or tuple is built.
- `ECO_GC_STATS`: the `build` preset counts every allocation (16 % of `string-slice-walk`); a
  Release build does not. The benchmark numbers below are from the `build` preset, as before.

## Tests

- `test/allocator/StringFormsCompareTest.cpp`: `==` and `compare` across all form pairs with the
  first difference at a segment boundary, inside a block, in a UTF-8 run against a UTF-16 run, and
  with a surrogate unit (ordering by unit, not code point).
- `test/allocator/StringOpsTest.cpp`: append above and below `string_append_rope_min` gives the
  right units, the rope shape (leaf count) of 10,000 short appends, and prepends.
- The parser: `elm-conformance` cases parsing a source built by `++` (a rope) and a `String.slice`,
  recorded from elm/parser's JS output.

## Measurement

Re-run the whole benchmark suite and compare with `local-dev/bench-js-vs-native-2026-12-01.json`:
the four workloads above, the other String workloads, and the parser workloads (S4).

### Result (2026-12-01, native ms, `build` preset)

Quick native-only run of the 43 String-related workloads
(`local-dev/bench-string-fixes-quick-2026-12-01.json`) against the baseline:

| Workload | Before | After | Elm JS |
|---|---|---|---|
| `string-eq-mixed` | 273 | 35 | 195 |
| `string-html-scan` | 27 | 10 | 8 |
| `string-search-rope-tiny-leaves` | 230 | 104 | 103 |
| `string-slice-walk` | 549 | 347 | 82 |
| `string-append` | 212 | 126 | 232 |
| `string-search-split-rope` | 161 | 115 | 29 |

The other 37 moved within -7 % to +7 %, the band of layout noise on this machine. Tests run: the
runtime unit and E2E `check` target (3,211 passed), the new append and HEAP_025 cases, and
`ParserRopeSourceTest` on both backends.

### Parameter sweeps (2026-12-01)

`benchmarks/string-param-sweep.py`, quick passes (1 warm-up, 5 runs, no controls) against a
default-config reference from the same binary (`local-dev/string-sweep-reference-2026-12-01.json`),
results under `heap-profiles/ws-dev-01/*__sweep-*` and `*__combine-top1`.

- `string_flatten_limit` 16K-1M, `string_tiny_slice_limit` 0-1024 and `utf8_view_min_len` 0-1024:
  flat, every cell within 1 % of the reference over the pass. `string_flatten_limit=8K` alone is
  bad: `csv-parser` 20x (its `String.join` document becomes a rope the parser walks per character).
- `string_append_rope_min`: the one setting with a signal. 1K-2K: the direct workloads 19 % faster
  (`split-rope` 3.4x, `html-scan` -17 %) but `string-eq-prefix` 10-13x (keys become ropes and lose
  the hash-slot short-cut) and `csv-parser` +19 %. 4K-8K: direct 2 % faster, `csv-parser` +17 %
  (its 12 Ki-unit document becomes a rope). 32K and up: slower (`html-scan` +25-33 %, `string-append`
  up to +28 %); 1G (off) `html-scan` 2.2x.
- Combinations of the per-setting best values (`--top 1`, 11 cells): all within 0.6 % of the
  reference overall. No combination beats the defaults beyond noise.

The defaults stay as they are.
