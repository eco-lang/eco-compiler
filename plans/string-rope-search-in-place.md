---
status: not-started
updated: 2026-11-30
---

# Search ropes in place: `contains`, `startsWith`, `endsWith`, `indexes`, `split`

PR #22 (eco-lang/eco-compiler, "Search Strings without copying…") made the five String search
operations read their operands where they lie when each operand is **contiguous**: a UTF-16 leaf, a
large String, a slice, or a UTF-8 leaf or view (`UnitRun`, `runtime/src/allocator/StringOps.hpp`).
A **rope** (`Tag_StringRope`, HEAP_025) is not contiguous, so it still takes the old paths:

| Operation | Rope path today (`runtime/src/allocator/StringOps.cpp`) | Cost |
|---|---|---|
| `contains` | double loop of `charAt` (`:868`) | O(n·m·h): every unit read descends the rope (height h ≤ `kRopeHeightMax` = 63) |
| `startsWith`, `endsWith` | `charAt` per unit of the affix (`:896`, `:919`) | O(m·h) |
| `indexes` | `toStdU16String` of needle and haystack, then `forEachUnitMatch` (`:964`) | two C++ heap copies, UTF-8 widened |
| `split` | `toStdU16String` of both, search, then build parts (`:1035`) | two copies; pieces built from the copy, not shared with the source |

This plan makes all five search a rope segment by segment, without copying the haystack and without
`charAt`.

Depends on PR #22 being merged (it adds `UnitRun`, `withUnitRuns`, `forEachUnitMatch`,
`unitsEqual`, and the non-overlap fix in `indexes`).

## 1. Where things stand (verified 2026-11-30 against the PR #22 tree)

- **When ropes exist.** `append` and `concat`/`join` build a rope only when the result is longer
  than `string_flatten_limit` (`STRING_FLATTEN_LIMIT` = 128 Ki units,
  `runtime/src/allocator/AllocatorCommon.hpp:130`); shorter results are flattened. So a rope
  haystack is always over 128 Ki units. That is exactly where an O(n·m·h) `contains` or a 2×n
  copy hurts, but it also means ropes reach these functions only in programs that build large
  text by appending.
- **Segments.** `forEachSegmentEx` (`StringOps.hpp:267`) walks any form in order with an explicit
  C++ stack and calls a UTF-16 or a UTF-8 callback per contiguous segment, without allocating on the
  Elm heap. A rope's leaves can be any mix of UTF-16 leaves, large Strings, slices, UTF-8 leaves and
  UTF-8 views.
- **Search kernel.** `forEachUnitMatch(h, hn, nd, nn, overlapping, onMatch)` searches one
  contiguous run in another for all four width pairings (u8/u16 × u8/u16). It uses BMH for nn ≥ 4,
  and memchr or a first-unit scan otherwise.
- **Pieces.** `slice()` (`StringOps.cpp:388`) already handles a rope source. It recurses into the
  child that holds the range, or slices both children and joins them with `makeRope`, flattening
  short results.
- **GC.** The search phase of each operation must not allocate on the Elm heap: segment pointers
  are raw and valid only until the next allocation (header comment of `StringOps.hpp`). `split`'s
  flat path already does this as phase 1 (search, record positions) and phase 2 (allocate pieces).

## 2. Design

### 2.1 A needle is made contiguous; the haystack is not

Needles are short in practice: a delimiter, a tag, a word. A rope needle (over 128 Ki units, §1)
is rare enough to copy. `NeedleRun` gives a needle as a `UnitRun`: in place when it is contiguous,
otherwise copied into a `std::u16string` it owns. That keeps the 4-way width dispatch to the
haystack side only.

### 2.2 Segmented search with a carry window: `forEachUnitMatchSegmented`

A new template in `StringOps.hpp` searches a haystack of any form for a contiguous needle. It reports
the same matches, in the same order and with the same non-overlap rule, as `forEachUnitMatch` would
report on the flattened haystack.

```
pos      = 0            // global unit index of the current segment's start
next     = 0            // the earliest global index a match may start at (non-overlap: end of last match)
carry    = u16[nn-1]    // the last ≤ nn-1 units seen, as UTF-16; carryStart = its global index

for each segment S (u8 or u16, length k), in order:
    // (a) matches that start in carry and end in S
    window = carry ++ S[0 .. min(k, nn-1))           // ≤ 2(nn-1) units, on the stack for nn ≤ 128
    for each match i in window with carryStart+i ≥ next, i < len(carry), i+nn ≤ len(window):
        report carryStart+i; next = carryStart+i+nn
    // (b) matches wholly inside S
    forEachUnitMatch(S + max(0, next-pos), …) → report pos+j; next = pos+j+nn
    // (c) carry = last nn-1 units of (carry ++ S)
    pos += k
```

- A match that straddles **more than two** segments (when segments are shorter than nn−1) is found
  by (a) when its last unit arrives, because (c) keeps the last nn−1 units across short segments. A
  match wholly inside carry was reported when its last segment was processed, and (a) requires the
  match to end in S, so nothing is reported twice.
- Matches come out in increasing order: every (a) match starts before `pos`, and every (b) match
  starts at or after it. Within (a) and within (b) the order is increasing.
- The carry holds UTF-16 units, so a u8 segment is widened into it, at most nn−1 units per
  segment. That is the only widening, and it is independent of the haystack's length.
- For nn > 128, the window goes to a `std::vector` allocated once per call. This is C++ heap memory,
  not the Elm heap, so it is GC-safe.
- Early stop (`onMatch` returning false) aborts the segment walk. `forEachSegmentEx` has no early
  exit today: add one (`F16`/`F8` callbacks may return `bool`; `void` keeps the current behaviour),
  or let `contains` set a flag and skip the remaining work. Prefer the former. `contains` on a long
  rope usually finds an early match.

Correctness is checked by a differential test against `forEachUnitMatch` on the flattened haystack
(§4). No argument here replaces that.

### 2.3 Prefix and suffix comparison: `unitsEqualAt`

`startsWith`/`endsWith` need "do units [off, off+m) of `str` equal `affix`". Add
`unitsEqualAt(void* str, u32 off, const UnitRun& affix)`:

- It seeks to `off` by descending the rope with child lengths, as `charAt` does: O(h), once.
- It then walks segments from there and compares each run with `unitsEqual` against the matching
  slice of the affix. It stops at the first difference or after m units.

The seek needs a walk that starts mid-rope. Add `forEachSegmentFrom(str, off, len, u16cb, u8cb)`, a
range-restricted variant of `forEachSegmentEx`: descend to `off`, push only the right siblings on
the path, and trim the first and last segment. The same helper serves `endsWith` (`off = n − m`) and
lets (2.2) start a search late if ever needed. A rope affix is made contiguous as in 2.1.

### 2.4 The five operations

| Operation | New rope path |
|---|---|
| `contains` | `NeedleRun` + `forEachUnitMatchSegmented`, stop at first match |
| `startsWith` | `unitsEqualAt(str, 0, prefix)` |
| `endsWith` | `unitsEqualAt(str, n − m, suffix)` |
| `indexes` | `forEachUnitMatchSegmented` collecting into the existing inline-16/vector buffer, then the existing list building |
| `split` | phase 1: `forEachUnitMatchSegmented` → positions (no Elm allocation); phase 2: unchanged, pieces via `slice()` on the re-resolved rope. Pieces then share the source (slices of its leaves, or ropes for pieces over the flatten limit), as the flat path already does, instead of being rebuilt from a copy. |

After this, `charAt` and `toStdU16String` no longer appear in these five functions. The contiguous
paths from PR #22 stay as they are: `forEachUnitMatchSegmented` on a single segment would also work,
but the direct call avoids the carry bookkeeping. The `GC_STATS_UTF8_WIDEN_SITE` counters for
`UTF8_WIDEN_INDEXES` and `UTF8_WIDEN_SPLIT_MIXED` stop counting rope copies; note this in the
commit, since stats reports compare against them.

### 2.5 Out of scope

Other operations still copy a rope whole with `toStdU16String`: `toList`, `map`, `filter`, `foldl`,
`foldr`, `trim*`, case mapping and `toStdString` (`StringOps.cpp:1067–1250`, `StringOps.hpp:852–1079`).
Most of them build a result proportional to the input anyway, so the copy is a constant factor, not
a complexity change. A follow-up can move them to `forEachSegment`, as `CharSnapshot` in
`elm-kernel-cpp/src/core/StringExports.cpp` already does; this plan does not.

## 3. Work packages

Each work package is its own commit (`GITSTYLE.md`, no attribution trailers).

### W0. Benchmarks for the in-place String operations (no runtime change)

`examples/benchmarks` has String workloads for building (`string-append`, `string-join`,
`string-concat`, `StringBuild.elm`) and for equality and ordering on flat keys (`string-eq-prefix`,
`string-eq-same`, `string-compare-prefix`, `StringCompare.elm`). Nothing there searches a String,
walks one by slices, or uses a UTF-8 or rope operand. So neither this plan nor the in-place work
already shipped can be measured: PR #22's contiguous search, the slice-based `uncons`/`slice`/
`dropLeft` (plans/string-perf-16-optimizations.md items 7, 12, 14; plans/string-rope-slice-
representation.md), the lockstep cursors of `==`/`compare` on mixed forms (item 5), and the
UTF-8 zero-copy reads (plans/utf8-string-pipeline-wiring.md). Add workloads for them first, so
that W5 has a before and after, and so that the shipped work gets a baseline that later changes can
be held to.

New modules `src/StringSearch.elm` and `src/StringInPlace.elm`, registered in `src/Bench.elm` as
the other workloads are, each `bench : Int -> Bool` using only elm/core and elm/bytes, so that the
same source builds with the official compiler:

| Workload | What it stresses | Form the runtime should take |
|---|---|---|
| `string-search-contains-flat`, `-utf8`, `-rope` | `String.contains` of a few needles (found early, found late, absent) in a 1 Mi-unit haystack, size rounds | flat UTF-16 leaf; UTF-8 leaf (from `Bytes.Decode.string`, ASCII); rope (`++` of 4 Ki-unit chunks) |
| `string-search-indexes-flat`, `-utf8`, `-rope` | `String.indexes` of a 1-, 3- and 8-unit needle, including a self-overlapping one | as above |
| `string-search-split-flat`, `-utf8`, `-rope` | `String.split` on a delimiter, then the parts' lengths | as above |
| `string-search-affix-flat`, `-utf8`, `-rope` | `startsWith`/`endsWith` with 16- and 1 Ki-unit affixes, matching and not | as above |
| `string-search-rope-tiny-leaves` | `indexes` and `contains` on a 1 Mi-unit rope of 16 Ki leaves (64 units each), with matches across leaf boundaries | rope, degenerate (W5's worst case) |
| `string-html-scan` | builds a > 128 Ki-unit HTML-like page from chunks by `++` and `String.concat`, then finds tags with `indexes`, splits on `"<"` and tests attributes with `contains`/`startsWith`, as a parser does | rope haystack, short flat needles |
| `string-slice-walk` | consumes a 1 Mi-unit text with `uncons`, `left`/`dropLeft` and `slice`, as a hand-written parser does | slices of one leaf (no copies) |
| `string-eq-mixed` | `==` and `compare` between equal and nearly equal Strings of different forms: rope against leaf, slice against leaf, UTF-8 leaf against UTF-16 leaf | lockstep cursors over mixed forms |

- **Self-checks.** Every workload checks its result against the generator, as the others do
  (`examples/benchmarks/README.md`, "How results are checked"): the generator places the needles and
  delimiters, so match counts, positions, part lengths and comparison results are known in closed
  form, independently of the operation under test. Add each one to the README's list.
- **Forms.** A workload is only useful if the runtime really sees the form in the table. Rope
  haystacks must be built above `string_flatten_limit` (128 Ki units, §1), and the UTF-8 ones from
  ASCII bytes. Check each with the census counters of W1 once they exist, and before then with the
  `UTF-8 -> UTF-16 widen events` lines of the GC statistics (a `-utf8` workload must widen nothing).
  Record which form each one was seen in.
- **Sizes.** Choose sizes that make each workload take at least 200 ms, as the README asks. With no
  official `elm` on the host, `run.mjs --skip-elm`'s eco JavaScript time stands in for it.
- **Baseline.** Run `run.mjs --skip-elm` on the new workloads (and the six String workloads already
  there) on the current tree, and record the native and JS medians and peak memory in §6. These are
  the "before" numbers of W5.

**Exit:** the workloads pass their checks on the native and the JS build, each is seen in its
intended form, and the baseline is in §6.

### W1. Census: do ropes reach the search functions? (measurement only, no behaviour change)

Add a stats counter (`GC_STATS`-gated, as the existing UTF-8 widen counters are) for each of the five
functions, counting calls where an operand is a rope, by operand role. Run:

- the compiler self-compile (Stage 7a), and
- W0's `string-html-scan` workload, which builds a > 128 Ki-unit page by appending and searches it as
  Elm OS's parser does, and W0's `string-search-*-rope` workloads, as a control (they must show
  rope operands; if they do not, the census or the workloads are wrong).

**Exit:** a short table of rope-operand call counts in this plan (§6). If self-compile and
`string-html-scan` show ~zero rope operands, stop here and set this plan to `abandoned` with the
numbers as the reason. The remaining packages only pay off if ropes actually reach these calls.

### W2. Segment walk primitives

- Early exit for `forEachSegmentEx` (callback may return `bool`).
- `forEachSegmentFrom(str, off, len, …)`.
- `NeedleRun` (contiguous or owned copy).

Tests (`test/allocator/StringOpsTest.cpp`): walking from every offset of ropes built from mixed
segment forms gives exactly the flattened units in that range; early exit stops after the first
segment.

### W3. `forEachUnitMatchSegmented` + the differential test

The template of §2.2, plus a C++ differential test in `test/allocator/StringOpsTest.cpp`:

- random rope trees (depth up to 63, i.e. degenerate left/right spines, plus balanced trees) over
  random leaves of all five non-rope forms, including segments of length 1 and segments shorter than
  nn−1;
- needles of length 1–8 and 200 (crossing the 128 stack-window bound), drawn from the haystack, so
  matches exist and straddle 2, 3 and more segments, plus self-overlapping needles (`"aa"`,
  `"aba"`) placed across boundaries;
- UTF-16 haystacks with surrogate pairs split across a segment boundary (units compare by value, so
  a needle containing a pair must match across the boundary);
- oracle: `forEachUnitMatch` on `toStdU16String(haystack)`, overlapping and non-overlapping, and
  early stop after k matches.

**Exit:** a fixed-seed run of ≥ 10⁵ cases passes, and the seed is printed on failure.

### W4. Switch the five operations

The paths of §2.4. Delete the `charAt` loops and the two rope `toStdU16String` copies.

Tests:
- the W3 harness extended to call `contains`/`startsWith`/`endsWith`/`indexes`/`split` on rope
  haystacks against the same operations on the flattened String;
- an Elm E2E test (`test/elm-core/src/StringRopeSearchTest.elm`) that builds a > 128 Ki-unit
  String by `++` and `String.concat`, so it is really a rope at run time, then checks
  `indexes`, `split`, `contains`, `startsWith` and `endsWith` with `-- CHECK:` lines, including a
  needle that straddles the join point and a self-overlapping one. Run it under both the native
  and the JS runner, so the result is compared with elm/core's.

### W5. Benchmark and record

Re-run W0's workloads after W4 on a release-config build (`build` preset, no validation), and set
them against W0's baseline: the `-rope` and `string-search-rope-tiny-leaves` workloads should
improve, and the `-flat` and `-utf8` ones (paths this plan does not touch) must not regress. Also
run a microbenchmark over a 1 Mi-unit rope of 64, 1 024 and 16 384 leaves for each operation, before
and after, and re-run the W1 census on `string-html-scan`. Record the numbers in §6, and set the plan
to `done`.

## 4. Invariants to re-read before W2

`design_docs/invariants.csv`: HEAP_025 (the six forms; `header.size` is the UTF-16 length),
HEAP_032 (UTF-8 forms are all ASCII, so a byte is one unit), KERN_008 (Chars are code points; this
plan works on units and does not change that). No invariant changes are expected. If W4's `split`
pieces change form (slice/rope instead of fresh leaf), check that no invariant or test pins the
form of `split`'s result.

## 5. Risks

- **Boundary bugs** in the carry window. They are why W3 lands, with its differential test, before
  any operation uses the template.
- **Performance regressions on small ropes.** A rope is always > 128 Ki units (§1), so the carry
  overhead per segment is amortized over large segments, except in degenerate trees of many tiny
  leaves. W5 covers 16 Ki leaves.
- **GC safety.** No Elm allocation may happen between a segment pointer being handed out and its
  last use. W4's `split` keeps the two-phase structure, and `contains`/`startsWith`/`endsWith`/
  `indexes` allocate only after the search (`indexes` builds its list afterwards).

## 6. Results

### W0 baseline (2026-11-30)

`examples/benchmarks/run.mjs`, 3 warm-up and 11 timed runs, each workload and backend in a process of
its own; medians in ms, peak RSS in MiB. The tree is the rebased branch with PR #22 (runtime libraries
rebuilt from it). `eco` was the Stage 1 compiler (`compiler/bin/index.js`) for JS and Stage 1 to MLIR,
then `eco-boot-native`, for native, since no Stage 9 `eco` was built; the official `elm` is
`build/toolchain/bin/elm`. All 22 workloads passed their checks on all three backends.

| Workload | Size | elm JS | eco JS | eco native | Peak elm / native |
|---|---|---|---|---|---|
| `string-search-contains-flat` | 4 | 31 | 32 | 20 | 160.9 / 103.5 |
| `string-search-contains-utf8` | 4 | 58 | 49 | 9 | 214.7 / 87.3 |
| `string-search-contains-rope` | 4 | 6 | 6 | 6026 | 65.9 / 71.4 |
| `string-search-indexes-flat` | 100 | 34 | 35 | 143 | 167.5 / 114 |
| `string-search-indexes-utf8` | 100 | 59 | 52 | 51 | 209.5 / 98.1 |
| `string-search-indexes-rope` | 100 | 11 | 10 | 257 | 89.3 / 83.6 |
| `string-search-split-flat` | 100 | 31 | 31 | 52 | 169.5 / 272.6 |
| `string-search-split-utf8` | 100 | 55 | 50 | 8 | 212.7 / 258.5 |
| `string-search-split-rope` | 100 | 9 | 6 | 79 | 90 / 265.3 |
| `string-search-affix-flat` | 200 | 308 | 307 | 15 | 160.9 / 115.9 |
| `string-search-affix-utf8` | 200 | 334 | 325 | 5 | 209 / 95.7 |
| `string-search-affix-rope` | 200 | 282 | 282 | 209 | 68.3 / 79.5 |
| `string-search-rope-tiny-leaves` | 60 | 105 | 112 | 648 | 116.8 / 258 |
| `string-html-scan` | 2 | 8 | 8 | 9034 | 98.9 / 247.2 |
| `string-slice-walk` | 600 | 82 | 82 | 558 | 102.4 / 239.8 |
| `string-eq-mixed` | 10 | 198 | 147 | 280 | 355.7 / 237 |
| `string-append` | 300000 | 235 | 250 | 207 | 327.6 / 599 |
| `string-join` | 300000 | 232 | 229 | 129 | 235.7 / 358.5 |
| `string-concat` | 250000 | 242 | 244 | 115 | 303.2 / 343.1 |
| `string-eq-prefix` | 400 | 164 | 173 | 10 | 154.8 / 219.4 |
| `string-eq-same` | 300 | 184 | 183 | 169 | 201.9 / 267.5 |
| `string-compare-prefix` | 30000 | 142 | 139 | 89 | 499.5 / 1454 |

Forms seen: the `-utf8` workloads widen no unit (`Widened code units: 0` in the GC statistics), so
they run on PR #22's UTF-8 paths. The `-rope` workloads, `string-search-rope-tiny-leaves` and
`string-html-scan` show the rope paths' costs (below); W1's census will confirm the forms directly.

What the baseline shows, natively:

- **Rope `contains` is the outlier:** 1.5 s per round of four calls on a 1 Mi-unit rope, against
  5 ms flat and 2 ms UTF-8, and `string-html-scan` takes 4.5 s per round against 4 ms in the official
  compiler's JavaScript. The `charAt` loop of §2.4 is the whole cost.
- **Rope `indexes`, `split` and affixes** cost 1.5-40x their flat or UTF-8 twins (the copies and `charAt` loops of §1),
  and the tiny-leaves rope 11 ms per round.
- **A UTF-16 haystack searches slower than UTF-8:** `indexes` 1.4 ms per round flat against
  0.5 ms UTF-8, `split` 0.5 ms against 0.08 ms. Not this plan's subject; noted for later.
- **Outside search:** `string-slice-walk` (558 ms native against 82 ms JS) and `string-eq-mixed`
  (280 against 198) are slower natively than in JavaScript; also not this plan's subject.
- Several workloads take less than 200 ms on the official compiler's JavaScript at these sizes,
  because V8's search is fast once warm: the `contains` ones and `string-html-scan` by design
  (README), and `-indexes`/`-split` flat and UTF-8 too. Their sizes stay as they are, so later runs
  compare with this baseline.

(W1 and W5 fill in the rest.)
