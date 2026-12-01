---
status: partial
updated: 2026-12-01
remaining: "full gate (runtime, backend pass and tests changed); only targeted tests run so far"
---

# String search, `split` over ropes, and `uncons`

Five String workloads are still well behind Elm JS natively after plans/string-native-slow-cases.md
(`local-dev/bench-native-now-2026-12-01.json`, `build` preset, native ms against Elm JS):

| Workload | Native | Elm JS | Cause |
|---|---|---|---|
| `string-search-indexes-flat` | 811 | 77 | the search loop (F1) |
| `string-search-indexes-rope` | 286 | 51 | the search loop (F1) |
| `string-search-split-flat` | 242 | 55 | the search loop (F1) |
| `string-search-split-rope` | 115 | 29 | parts spanning two leaves are copied, then hashed (F2) |
| `string-slice-walk` | 319 | 82 | three allocations per `String.uncons` (F3) |

## F1. One SIMD search for every needle

`forEachUnitMatch` (`StringOps.hpp`) finds a needle of 1-3 units in a UTF-16 haystack one unit at a
time (`memchr` only for UTF-8), and a longer needle with Boyer-Moore-Horspool, whose skip table is
defeated when the needle's units are common in the haystack (`</b>abcd` over `abcdefgh...`). `perf`:
66 % of `indexes-flat` in the scalar loop, 30 % in the skip loop. V8 scans for the first character
with `memchr` and keeps Latin-1 text at one byte per unit.

Replace both with one filter for any needle length and both haystack widths: compare a vector of
haystack units with the needle's first unit and, `nn - 1` units further on, with its last, and
verify only where both match (the "generic SIMD" substring search). 16 positions per step: SSE2 on
x86-64 (the baseline, no dispatch), NEON on arm64, a scalar loop elsewhere. Non-overlapping and
overlapping searches and early stop behave as before; `forEachUnitMatchSegmented` is unchanged (it
calls `forEachUnitMatch` within segments). A standalone timing of 600 scans of 1 Mi UTF-16 units:
scalar 180 ms, AVX2 26 ms.

A 1-unit needle in a byte haystack keeps `memchr`: the first build, without it, made
`string-search-split-utf8` 3x slower (88 -> 276 ms), as glibc's `memchr` is wider than the 16-position
SSE2 block. The block is 64 positions on SSE2 (four 16-byte compares, one branch), with a
first-unit-only variant for a 1-unit needle.

## F2. `split` builds a spanning part as a rope of slices

`split` over a rope builds a part spanning leaves by `append` of slices of them (S6 of the earlier
plan). Below `string_append_rope_min` that copies the part, and policy 4 of the build-hash
composition then hashes the long slice it copied: 32 % of `split-rope` in `crc32c`, 30 % in
`memcpy`. V8 flattens the rope once and slices it.

A spanning part longer than `kRopeLeafMergeMax` is now `makeRope` of the leaf slices: no copy, and
`makeRope` composes a hash only from known slots. A shorter one is still copied (a short part is
read more cheaply flat).

## F3. `uncons` without the `Maybe` and the tuple

`String.uncons` makes a slice, a tuple and a `Just`, each through `eco_alloc_with_roots` and
`Allocator::wrap`: about 32 ns per call, 8 ns in V8, whose optimized code bump-allocates inline.

- **F3a, runtime.** `uncons` makes room for all three objects at once (`ensureNursery`, HEAP_041,
  rooting the source across it) and then allocates them with `allocateFast`, which cannot collect,
  so there is one rooting and one capacity check instead of three. Objects at or above the
  large-object threshold do not occur (all three are fixed-size and small).
- **F3b, compiler.** `case String.uncons s of Just ( c, rest ) -> A; Nothing -> B` is compiled
  without building the `Maybe` or the tuple, as two runtime calls: the first code point (or a
  sentinel when `s` is empty), then, in the `Just` branch, the rest as a slice. Native only; the
  JavaScript output is unchanged. Only sites whose decision tree tests the scrutinee's constructor
  and destructures the tuple directly are fused; any other use of the `Maybe` keeps the kernel call.

F3a allocates the region with `allocateFast`, falling back to `allocateRegionSlow` (the closure-group
path) with the base rooted. F3b is an MLIR pass, `EcoUnconsFusion` (Stage 1, after
EcoCompareCaseRewrite): the site is an `eco.call @Elm_Kernel_String_uncons` whose result is used only
by `eco.get_tag` compared with 0 and by `eco.project.custom[0]` read by `eco.project.tuple2`; it becomes
`eco_string_uncons_char` (gc-leaf, -1 for empty) and, in the `Just` branch, `eco_string_uncons_rest`
(`RuntimeExports.cpp`, so no licence-pinned kernel file changes). `ECO_UNCONS_FUSION=0` disables it.
Both read the first code point from the String's unit run in place, not through `charAt`.

## Out of scope

- A Latin-1 one-byte String form (half the memory traffic of UTF-16 for `é`-style text): an
  invariant change (HEAP_032) touching every reader of UTF-8 bytes.
- Measuring a release build (`ECO_GC_STATS` off): about a third of `slice-walk`'s samples are
  allocation counting that the `build` preset keeps.

## Tests

- F1: `test/allocator/` cases for `indexes`, `contains` and `split` with needles of 1, 2, 3, 4 and
  17+ units, matches at the start, at the end, at every position of a 16-unit block and across
  block boundaries, overlapping and non-overlapping (`indexes "aa" "aaaa"`), mixed widths, and a
  needle unit at or above 0x80 against a UTF-8 haystack.
- F2: `split` over a rope whose parts span two and three leaves, checked part by part.
- F3: `uncons` on every form, empty and one-unit Strings, a surrogate pair; for F3b, an
  `elm-conformance` case with the fused shape and with uses that must not be fused.

## Measurement

After each of F1, F2 and F3, a quick native pass (1 warm-up, 5 runs) of the String workloads,
compared with `local-dev/bench-native-now-2026-12-01.json` and Elm JS.

### Result (2026-12-01, native ms, `build` preset)

`local-dev/bench-{f1,f2,f3a,f3b}-2026-12-01.json`, the 43 String workloads:

| Workload | Before | F1 | F2 | F3a | F3b | Elm JS |
|---|---|---|---|---|---|---|
| `string-search-indexes-flat` | 811 | 176 | 195 | 187 | 177 | 77 |
| `string-search-indexes-utf8` | 284 | 83 | 83 | 83 | 84 | 103 |
| `string-search-indexes-rope` | 286 | 108 | 110 | 110 | 107 | 51 |
| `string-search-split-flat` | 242 | 59 | 66 | 64 | 60 | 55 |
| `string-search-split-rope` | 115 | 122 | 33 | 34 | 34 | 29 |
| `string-search-contains-flat` | 63 | 19 | 20 | 19 | 18 | 81 |
| `string-search-contains-utf8` | 120 | 14 | 14 | 14 | 14 | 187 |
| `string-search-rope-tiny-leaves` | 101 | 65 | 63 | 62 | 58 | 103 |
| `string-slice-walk` | 319 | 346 | 342 | 234 | 187 | 82 |

The other String workloads stayed within layout noise (about ±8 % between builds). What is left:
`indexes-flat` reads two bytes per unit where V8 reads one (Latin-1, out of scope) and has no AVX2
path; `slice-walk` still allocates one slice per `uncons`, and about 16 % of its samples are the
`build` preset's allocation counting.

Tests: `forEachUnitMatch` against a naive search in every pairing of widths (200,000 cases, new), the
segmented-search differential (100,000), `split` of a rope with short and long spanning parts,
`uncons` walks over every form with collections (64 KB nursery), the 218 String unit tests, the
`String` E2E subset natively, and `UnconsFusionTest` (elm-conformance) on both backends.
