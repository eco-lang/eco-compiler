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

### W0. Census: do ropes reach the search functions? (measurement only, no behaviour change)

Add a stats counter (`GC_STATS`-gated, as the existing UTF-8 widen counters are) for each of the five
functions, counting calls where an operand is a rope, by operand role. Run:

- the compiler self-compile (Stage 7a), and
- an HTML-parsing benchmark that builds its input by appending (a synthetic Elm program that
  concatenates a > 128 Ki-unit page from chunks, then runs `String.indexes`/`split`/`contains` over
  it, as Elm OS's parser does).

**Exit:** a short table of rope-operand call counts in this plan (§6). If self-compile and the
benchmark show ~zero rope operands, stop here and set this plan to `abandoned` with the numbers as
the reason. The remaining packages only pay off if ropes actually reach these calls.

### W1. Segment walk primitives

- Early exit for `forEachSegmentEx` (callback may return `bool`).
- `forEachSegmentFrom(str, off, len, …)`.
- `NeedleRun` (contiguous or owned copy).

Tests (`test/allocator/StringOpsTest.cpp`): walking from every offset of ropes built from mixed
segment forms gives exactly the flattened units in that range; early exit stops after the first
segment.

### W2. `forEachUnitMatchSegmented` + the differential test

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

### W3. Switch the five operations

The paths of §2.4. Delete the `charAt` loops and the two rope `toStdU16String` copies.

Tests:
- the W2 harness extended to call `contains`/`startsWith`/`endsWith`/`indexes`/`split` on rope
  haystacks against the same operations on the flattened String;
- an Elm E2E test (`test/elm-core/src/StringRopeSearchTest.elm`) that builds a > 128 Ki-unit
  String by `++` and `String.concat`, so it is really a rope at run time, then checks
  `indexes`, `split`, `contains`, `startsWith` and `endsWith` with `-- CHECK:` lines, including a
  needle that straddles the join point and a self-overlapping one. Run it under both the native
  and the JS runner, so the result is compared with elm/core's.

### W4. Benchmark and record

Use a release-config (`build` preset, no validation) microbenchmark over a 1 Mi-unit rope of 64,
1 024 and 16 384 leaves, before and after each operation. Re-run the W0 HTML benchmark. Record the
numbers in §6, and set the plan to `done`.

## 4. Invariants to re-read before W1

`design_docs/invariants.csv`: HEAP_025 (the six forms; `header.size` is the UTF-16 length),
HEAP_032 (UTF-8 forms are all ASCII, so a byte is one unit), KERN_008 (Chars are code points; this
plan works on units and does not change that). No invariant changes are expected. If W3's `split`
pieces change form (slice/rope instead of fresh leaf), check that no invariant or test pins the
form of `split`'s result.

## 5. Risks

- **Boundary bugs** in the carry window. They are why W2 lands, with its differential test, before
  any operation uses the template.
- **Performance regressions on small ropes.** A rope is always > 128 Ki units (§1), so the carry
  overhead per segment is amortized over large segments, except in degenerate trees of many tiny
  leaves. W4 covers 16 Ki leaves.
- **GC safety.** No Elm allocation may happen between a segment pointer being handed out and its
  last use. W3's `split` keeps the two-phase structure, and `contains`/`startsWith`/`endsWith`/
  `indexes` allocate only after the search (`indexes` builds its list afterwards).

## 6. Results

(Filled in by W0 and W4.)
