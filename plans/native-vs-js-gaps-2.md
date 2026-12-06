---
status: partial
updated: 2026-12-06
remaining: "M2 not applied, the user's call (snapshots/native-gaps/r2-m2 + .patch, which carries the test/tla AUDIT entry and manifest pin)."
---

# Native-vs-JS gaps, round 2: the nine String workloads still slower than eco JS

After plans/native-vs-js-gaps.md (N1-N6, combined), nine non-JSON workloads remain slower on eco native
than on eco JS at JavaScript sizes. Profiles of the combined tree's `bench` (perf, JS sizes):
`/tmp/claude-1000/-work/8863ca4b-642c-4ce2-b09a-788b5d513cd4/scratchpad/gaps2/prof/<workload>.top`.

| Workload | JS (ms) | Native (ms) | Speed-up | Where native spends it | Proposal |
|---|---:|---:|---:|---|---|
| string-search-indexes-flat | 257 | 455 | 0.56x | 90 % in the UTF-16 scan kernels: twice V8's bytes (V8 keeps `é` text one-byte) | M2 |
| string-search-indexes-rope | 245 | 334 | 0.73x | scan per leaf (512 leaves): 27 % in the segment walk, per-call kernel setup | M1 |
| csv-split | 232 | 299 | 0.78x | the runtime allocation path (`eco_alloc_with_roots` ... `wrap`), `++` in C++ | M3, M7 |
| string-slice-small | 67 | 80 | 0.84x | `eco_string_extract` out of line: alloc path, `sliceMode`, leaf build | M5, M7 |
| ki-string-case | 70 | 80 | 0.88x | ~40 % in `==`: `Elm_Kernel_Utils_equal` -> generic `Utils::equal` -> `StringOps::equal` | M4 |
| string-search-split-rope | 256 | 279 | 0.92x | per-leaf scan, parts across leaves built as ropes | M1 |
| dc-regex-replace | 381 | 412 | 0.92x | per-match C++ temporaries (malloc/free 10 %), `++` in the replacer, `record(vector)` | M6, M3 |
| ki-starts-with | 88 | 93 | 0.95x | `"item-" ++ String.fromInt n` per call: `StringOps::append` and the alloc path | M3 |
| string-slice-large | 72 | 74 | 0.97x | `eco_string_view` out of line, `sliceMode` | M5 |

The same search on the UTF-8 form already beats JS (indexes-utf8 1.43x, split-utf8 2.58x), which bounds what
M1 and M2 can reach.

## M1. Search a rope through its flat copy once it is searched again (indexes-rope, split-rope)

`contains`, `indexes` and `split` search a rope leaf by leaf (plans/string-rope-search-in-place.md): no copy,
but a segment walk and a kernel call per leaf, and `split` builds parts that cross leaves as ropes. V8
flattens a cons string on its first search. Here: a rope at least 4 Ki units long that was also the
previous search's haystack (one thread-local word, not a root: a stale word only makes the next search
flatten or not, never wrong) is searched through `eco_string_flat`'s cache (N3: four entries, 16 MiB
budget); a one-off search stays in place. An all-ASCII rope flattens to UTF-8, so the search runs the byte
kernels on one contiguous run, and `split`'s parts are slices or views of the copy.
Expected: indexes-rope ~210 ms, split-rope ~140 ms. Risk: the copy is kept alive by parts that view it.

## M2. A one-byte search copy of a large UTF-16 String whose units are all below 0x100 (indexes-flat)

Eco's UTF-8 forms are all-ASCII (HEAP_032), so `forceUtf16`'s text (ASCII + `é`) is UTF-16 and every scan
reads 2 bytes a unit; V8 keeps it one-byte. A search of a flat UTF-16 String of at least 64 Ki units, again
searched (as M1), narrows it once into an off-heap byte copy when every unit is below 0x100, cached by the
String's word (rooted, like the flat cache) under a byte budget; the scan runs on the bytes and every
position maps 1:1, parts and slices still come from the String. A needle with a unit >= 0x100 cannot match.
Expected: indexes-flat ~200-250 ms. Representation unchanged; a cache shaped like this benchmark (repeated
searches of one large Latin-1 text), so it is flagged for the user's call.

## M3. Inline `++` of two short UTF-8 leaves (ki-starts-with, csv-split, dc-regex-replace's replacer)

`eco.string.append` is always a call: `eco_string_append` -> `StringOps::append` -> `allocAsciiOut` ->
`eco_alloc_with_roots` -> ... -> `giveBuiltHash`. Lower it with an inline arm, as N6-C did for `String.cons`:
both operands UTF-8 leaves (or one the Empty constant) and a total of 1-31 bytes: one inline nursery
allocation (HEAP_034 dyn marker), the header word, two copies, the last word zeroed (no hash slot under 32,
HEAP_088). Everything else calls `eco_string_append` as now. Amend HEAP_025/HEAP_032 (a new creation site).

## M4. `==` on Strings as a String operation (ki-string-case)

`String == String` becomes `eco.value.eq`: word equality, then a gc-leaf call of `Elm_Kernel_Utils_equal`,
which re-tests constants and views, dispatches on the tag in `Utils::equal`, and reaches `StringOps::equal`
and `memcmp`. Add a `StringEq` intrinsic for two `MString` operands (and `notEqual`) lowered to
`eco.string.eq` (Pure): word equality -> true; the Empty constant against a heap String -> its length is 0;
two UTF-8 leaves -> sizes, then the bytes inline; otherwise a gc-leaf `eco_string_equal` straight into
`StringOps::equal`. FORBID_HEAP_005 holds (only `a == b => equal`).

## M5. Inline String slices of flat Strings (string-slice-small, string-slice-large)

String slices reach `eco_string_extract` (copy, up to 128 units) or `eco_string_view` (above) through
`lowerStringSub`. Inline, from a u8 cursor: a copy of 1-31 bytes as an inline UTF-8 leaf (with the
kHashSlotFlag slot `tinyFromFlat` gives slices, HEAP_088); a view as the 24-byte slice/view N5's
`eco.string.rest_view` builds, collapsed onto the root base. UTF-16 and large cases keep the calls.

## M6. `Regex.replace` without per-match C++ temporaries (dc-regex-replace)

Per match `replaceAtMost` builds a `std::u16string` of the match, a `std::vector<Unboxable>` for the record
(`record(vector)` -> `allocWideContainer`), converts the replacement to a `std::u16string`, and the result
grows as UTF-16 then is converted at the end. Build the Match record with a fixed 4-slot allocation, the
match String straight from the subject's units (ASCII -> UTF-8 leaf), append the replacement's units or
bytes straight from the heap, and keep the result as bytes while it is all ASCII.

## M7. An inline nursery bump for the runtime's String producers (csv-split, slices, starts-with)

plans/native-vs-js-gaps.md N6-D: `eco_alloc_with_roots` -> `Allocator::allocateFast` ->
`ThreadLocalHeap::allocateFast` -> `NurserySpace::allocate` -> `initHeaderForTag` -> `wrap` are separate
calls (~25 % of csv-split). A header-inline `tryBumpSmall(size, headerWord)` (one TLS read, one bump, the
header word) used by `allocAsciiOut`, `makeUtf8LeafFromBytes` and `eco_alloc_with_roots` for constant
tags, falling back to today's path. TLA+ pins on NurserySpace.cpp: a canary failure is investigated
(test/tla/README.md), never re-hashed.

## Order and measurement

M1, M4, M3, M5, M6, M2, M7. As round 1: a baseline of the combined tree (`local-dev/gap2-measure.sh
baseline`: the nine at JS sizes and 46 related workloads at native sizes, 15 runs; the suite, 5 runs; the
self-build), then each proposal alone on the baseline: elm-tests, full E2E, one measurement
(`gaps2/run-ws2.sh <label>`), saved as `snapshots/native-gaps/r2-<label>` plus a patch, tree restored to
`combined`. The full gate runs only on the user's go.

## Results (2026-12-06)

Each proposal alone on `r2-base` (the combined tree plus the flat-cache fix below): elm-tests 22,302/0, full E2E
3,287-3,289/0, the self-build deterministic at its fixed point, every benchmark self-check ok. Milliseconds at
JavaScript sizes, 15 runs; the proposal aimed at a row in bold:

| Workload | JS | Baseline | M1 | M2 | M3 | M4 | M5 | M6 | M7 |
|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| string-search-indexes-flat | 257 | 446 | 487 | **229** | 487 | 447 | 464 | 467 | 428 |
| string-search-indexes-rope | 245 | 335 | **204** | 325 | 335 | 337 | 335 | 335 | 326 |
| csv-split | 232 | 299 | 297 | 300 | **256** | 297 | 298 | 301 | **289** |
| string-slice-small | 67 | 79 | 79 | 78 | 82 | 78 | **28** | 81 | **77** |
| ki-string-case | 70 | 85 | 87 | 80 | 78 | **69** | 76 | 89 | 76 |
| string-search-split-rope | 256 | 275 | **133** | 280 | 280 | 276 | 282 | 281 | 279 |
| dc-regex-replace | 381 | 412 | 407 | 408 | **360** | 394 | 404 | **316** | 396 |
| ki-starts-with | 88 | 93 | 86 | 90 | **56** | 87 | 88 | 92 | 84 |
| string-slice-large | 72 | 74 | 74 | 74 | 74 | 74 | **26** | 74 | 74 |
| 44 related (geomean) | | | -1.8 % | -1.5 % | -2.1 % | -1.3 % | -0.6 % | +0.3 % | +0.3 % |
| Suite, 193 (geomean) | | | -1.8 % | -0.9 % | -1.9 % | -0.7 % | -1.7 % | -0.3 % | -0.6 % |
| Self-build (62.22 s) | | | 61.79 s | 61.32 s | 60.42 s | 60.90 s | 62.42 s | 62.01 s | 61.16 s |

Found on the way:
- **Flat-cache GC bug, fixed in `r2-base` (`r2-flatfix.patch`).** `eco_string_flat` keyed a new entry by the
  rope's word from before the copy's allocation; when that allocation collected and moved a young rope, the entry
  was never hit again and the cache's root scanner evacuated a word that no longer named the rope. Exposed first by
  `eco_string_flat keys a flat copy by the rope's word after the copy's allocation moved it` (`requestMinor`).
- **`forEachUnitMatch` assumed every byte haystack is ASCII** (a needle unit >= 0x80 returned at once); M2 makes
  the bound a parameter (0x80 for UTF-8 forms, 0x100 for a one-byte copy).
- **The flat search kernels are layout-sensitive:** indexes-flat moved +4 to +9 %, contains-flat up to +23 % and
  split-flat +11 % in runs (M1, M3, M5, M6) that do not touch search. A follow-up could pin the scan loops'
  alignment, as for the GC mark loop.
- Recurring single-run movers not touched by the change: ki-compare-list (+8 to +12 % in M3, M4, M5, M7),
  ki-string-to-int (+12 to +15 % in M2, M7), seqdict-update and fib in the suite. Unconfirmed.

Combining: M1 and M2 both edit `contains`/`indexes`/`split` in StringOps.cpp and add tests to
StringRopeSearchTest.cpp; M3 and M5 both edit StringSpan.elm and the same HEAP_025/HEAP_032 sentences; M1, M4 and
M7 edit RuntimeExports.cpp in different functions. Amendments carried: M3 HEAP_025/032; M5 HEAP_025/032/088; M2 a
TLA+ M1 AUDIT.md entry and the `F.externalRoots` manifest pin (not covered by gap-snap; in `r2-m2.patch` and the
`r2-m2` snapshot); M6 seven Elm.Regex license re-audit lines and the regenerated pins.

## Combined (2026-12-06)

M1, M3, M4, M5, M6 and M7 on `r2-base`, M2 left out: `snapshots/native-gaps/r2-combined` (+ `r2-combined.patch`),
merged with `diff3`; `RuntimeExports.h/.cpp` keep both M1's and M4's new functions, HEAP_025/HEAP_032 carry both M3's and
M5's amendments. Full E2E 3,294/0, elm-tests 22,302/0, the String unit tests 230/231 (the one failure,
`eco-mlir/StringEqOpTest.elm`, ran with the compiler from before the merge, which the `test` target does not rebuild; it
passes in the full E2E), the self-build deterministic at its fixed point, every self-check ok.

| Workload | JS | Baseline | Combined | vs baseline | vs JS |
|---|---:|---:|---:|---:|---:|
| string-search-indexes-flat | 257 | 446 | 452 | +1.3 % | 0.57x |
| string-search-indexes-rope | 245 | 335 | 205 | -38.8 % | 1.20x |
| csv-split | 232 | 299 | 246 | -17.7 % | 0.94x |
| string-slice-small | 67 | 79 | 29 | -63.3 % | 2.31x |
| ki-string-case | 70 | 85 | 63 | -25.9 % | 1.11x |
| string-search-split-rope | 256 | 275 | 131 | -52.4 % | 1.95x |
| dc-regex-replace | 381 | 412 | 209 | -49.3 % | 1.82x |
| ki-starts-with | 88 | 93 | 50 | -46.2 % | 1.76x |
| string-slice-large | 72 | 74 | 26 | -64.9 % | 2.77x |
| 44 related (geomean) | | | | -7.0 % | |
| Suite, 193 (geomean) | | | | -5.4 % | |
| Self-build | | 62.22 s | 61.03 s | -1.9 % | |

dc-regex-replace gains more together than M3 (-13 %) and M6 (-23 %) apart: M6 makes the match Strings UTF-8, so M3's
inline `++` takes the replacer's joins. Rising: ki-string-to-int 33->37 ms and ctor-maybe 149->162 ms, both also up in M7
alone (38, 164) and in no other single run but M2's ki-string-to-int; fib (121->141) is bimodal across the single runs
(119-122 or 137-141); seqdict-custom 150->160 in this run only. Unconfirmed (one measurement).

Full gate + heap-validate on `r2-combined` (2026-12-06, the user's go): full 3,294/0, elm-tests 22,302/0, bootstrap
fixed point, AOT 1,587/0, JS E2E (eco-system 271, elm-conformance 67, 0 failed), kernel overrides 31/0, stress 115/0,
validate check 3,295/0, validate stress 115/0.

