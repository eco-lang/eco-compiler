---
status: not-started
updated: 2026-12-02
---

# eco.span 04: String on spans

**Outline.** Series: `plans/eco-span-*.md`. Design: `design_docs/span-fusion.md` §3.2, §3.5.
Depends on plan 01 (span core, `eco.string.utf8_*`), plan 02 (canonical kinds) and plan 03 (the callback
description and tiers).

## Goal

Extend spans to u16 and to the six String forms (HEAP_025), and replace the String kernels that walk
code units with span templates. A String template has two bodies, one for u8 (the all-ASCII UTF-8 forms,
HEAP_032) and one for u16, selected once at entry. It never has one body per form.

## Scope

**In:**
- **Span ops:**
  - the u16 width;
  - `eco.span.view {string}`, returning the width as well as the span;
  - `eco.span.for_each` over ropes (the `forEachSegmentEx` walk);
  - `eco.span.find` (the SIMD search, `forEachUnitMatch`) and `eco.span.compare` (`memcmp`).
- **A code-point read** over a u8 or u16 span, handling surrogate pairs in u16. This is either a
  `read` mode or an `eco.string.code_point` op; decide in P1.
- **The String builder:** `eco.span.alloc {ElmString | StringUtf8Leaf}`. It starts as ASCII, widens to
  u16 on the first non-ASCII code point, and writes the hash slot state at `finish` (HEAP_088).
- **Templates:**
  - folds: `foldl`, `foldr`, `any`, `all`;
  - maps: `map`, `filter`;
  - search: `contains`, `indexes`, `startsWith`, `endsWith`;
  - builders: `fromList`, `reverse`, `join`, `toUpper`, `toLower`.
- **elm/parser's kernels:** `isSubString`, `isSubChar`, `isAsciiCode`, `findSubString`, `chompBase10`,
  `consumeBase`, `consumeBase16`. These are short loops over one String.
- **Gathering the String ops.** The existing `eco.string.*` ops (`length`, `append`, `from_int`,
  `from_float`, `cmp_order`, `cmp3`) and `uncons_*`, which `EcoUnconsFusion` emits today as runtime
  calls, move into `EcoStringOps.td` beside the UTF-8 ops of plan 01.

**Out:**
- `trim`, `lines`, `words`, `split`, `toInt`, `toFloat`: these stay C++ (the survey's bitcode route),
  unless P5 shows a template is simple;
- a Latin-1 or other new String form (design §6);
- the rope-building policy and the thresholds in `AllocatorCommon.hpp`.

## Phases

### P1. u16 spans and the String view

- **`eco.span.view {string}`** over the six forms:
  - leaf, large header and slice give u16;
  - UTF-8 leaf and UTF-8 view give u8;
  - for a rope the view reports "not one span", and the template uses `for_each` or flattens.
- **Fixtures** over every form, including slices at non-zero offsets and UTF-8 views over each kind
  of base.
- **The code-point read.** Decide its shape. Add fixtures for surrogate pairs and for a lone surrogate
  (Elm `String` may hold one in UTF-16).

### P2. Search and compare

- `eco.span.find` and `compare`, lowered to the existing SIMD search and `memcmp`.
- `contains`, `indexes`, `startsWith` and `endsWith` as templates. Mixed widths (u8 needle in a u16
  haystack and the reverse) go through the paths `forEachUnitMatch` already has.
- Check with the 200,000-case search differential in `test/allocator/StringRopeSearchTest.cpp`,
  re-pointed at the template path through an E2E harness, or with an equivalent new differential.

### P3. Folds and maps with callbacks

- `foldl`, `foldr`, `any`, `all`, `map` and `filter` with the callback tiers of plan 03.
- `foldr` walks each span backwards and the spans of a rope in reverse, so it needs no scratch.
- The `Debug.log` order matches stock Elm for every template. Check this with `elm-conformance` cases,
  recorded from node as the repo's rule requires.

### P4. Builders

- `fromList`, `reverse`, `join` (sum the lengths, then one allocation), `toUpper` and `toLower` (with
  `eco.char.case` from the survey, or the existing case tables).
- The builder's widening from ASCII to UTF-16 must keep HEAP_032: a UTF-8 form only ever holds bytes
  below 0x80.

### P5. Parser kernels, and the leftover kernels

- elm/parser's seven kernels as span loops with row and column counting.
- **The leftover String kernels** (`trim`, `lines`, `words`, `split`, `toInt`, `toFloat`). Measure
  their share on the benchmarks, then decide per kernel: template, bitcode, or leave as is. Record the
  decisions in the plan.

### P6. Invariants and docs

- `SPAN_*` rows for String width selection and the builder's ASCII rule.
- Update `design_docs/theory/runtime/data-structures.md`, which describes the String operations, and
  `theory/compiler/mlir-generation.md`.

## Tests and measurement

- **Fixtures:** every String form through every new op.
- **E2E:** the existing String, Parser and `elm-conformance` suites; new `CHECK-MLIR` cases per
  template; GC-pressure cases for builders filled across collections.
- **Unit:** the 218 String unit tests stay green; they cover the runtime paths the templates call.
- **Benchmarks:** the String workloads (`StringSearch`, `StringCallbacks`, `StringBuild`,
  `StringCompare`, `StringInPlace`, `UnicodeString`, `WordFreq`, `CsvParser`, `CsvSplit`, `Lexer`,
  `ExprParser`, `JsonParser`), against the round-2 String results
  (`local-dev/bench-round2-full-2026-12-01.json`) and Elm JS.
- **Gate:** the full gate and the heap-validate gate at the end.

## Risks

- **Six forms in the entry switch.** It must agree exactly with the runtime's own readers. A shared
  table, or one generated from `Heap.hpp`, avoids two definitions drifting apart.
- **Code size.** Two bodies per template, times the callback specializations. Measure binary size
  alongside wall time.
- **The search templates mostly gain a removed call boundary.** The search itself already runs the
  same SIMD code in C++. Expect the larger gains on the callback templates.

## Done when

- The listed kernels are no longer called at template sites.
- Every String form is covered by fixtures.
- The gates are green.
- The String benchmarks are recorded against the round-2 baseline and Elm JS.
