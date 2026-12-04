---
status: partial
updated: 2026-12-04
remaining: "P6.1 (perf share of the D7 kernels, and a recorded decision per kernel) not measured (full gate and heap-validate GREEN 2026-12-04, /tmp/gate-span05)."
---

> **Since plans/eco-span-06 (2026-12-04)** the callback's callee is resolved by one resolver for every
> template family and for ordinary call sites: kernels (forwarders), accessors, partial applications and
> Char captures are named too. See that plan and design_docs/span-fusion.md §3.6a.

# eco.span 04: String on spans

**Outline.** Series: `plans/eco-span-*.md`. Design: `design_docs/span-fusion.md` §3.2, §3.3a, §3.5.
Depends on plan 01 (span core, byte cursors and their GC safety, BFOPS_039), plan 03 and its two follow-ups
(callback ops one per kernel, `EcoSpanTemplate`, AbiCloning's `callbackStamp`, the unified vocabulary with
`!eco.span.cursor<family, elem>` and `%buf` on access ops, `GenerateMlir/ArraySpan.elm` as the model for
emitted sequences).

## Goal

Compile the String kernels that walk code units, above all those that call back into Elm per character,
into loops in the caller over the String's units, calling the callback directly when AbiCloning proves it
(plan 03's tiers). Fill the `string` cells of the span vocabulary those loops need, and nothing more.

## Adversarial review (2026-12-03): what the previous draft got wrong

1. **Index cursors cannot address the String forms.** A UTF-16 slice reads its base's units at an offset; a
   UTF-8 view's base is a UTF-8 leaf, a `ByteBuffer` or a `LargeByteHeader`; a large String's units sit in a
   pinned body that is not a heap object (`Heap.hpp`, HEAP_081). An index cursor would need a form switch per
   access, or a "resolved base" that is sometimes not a GC pointer at all. Fixed by D1: String cursors are
   pointer cursors, like `bytes`, rebuilt across GC points by the existing BFOPS_039 machinery.
2. **`uncons`'s rest is always a view**, never a copy (`StringOps::unconsRest`). The draft routed it through
   the copy-below-128 policy, which would make every `uncons` step on a short rest copy. Fixed: the fused
   `uncons` keeps its runtime calls, which already have span semantics (D6).
3. **The empty String is the Empty constant** (HEAP_071), an embedded value, not an object. Every String op
   tests for it before touching memory, as `__eco_string_len_inline` does today (D1).
4. **`isSubChar` takes a predicate**: a callback kernel, not a `read_char`. Fixed: a callback op (P5).
5. **`join` and `fromList` take a List**; their input walk is a `chunk`-family loop: both move to plan 05.
6. **`map` and `filter` cannot know their result's length** (a callback may return an astral Char; `filter`
   drops some), and a String leaf has no capacity separate from its length. Fixed by D3: a per-thread unit
   scratch outside the heap, then one exact allocation, as the kernels' `materializeString` does.
7. **`eco.char.case` does not exist**, and `toUpper` / `toLower` already run tight ASCII loops at both widths
   (`StringOps.hpp`); a template would only save the call. They stay kernels (D7).
8. **The search kernels gain only a call.** `contains`, `indexes`, `startsWith`, `endsWith` and parser
   `findSubString` already run the SIMD search over every form, ropes included, without copying. They stay
   kernels; `find`, `compare` and `for_each` are not built in this plan (no client).
9. **Ropes.** The callback kernels today copy every String into a `CharSnapshot` before the first callback, so
   flattening only ropes at template entry copies strictly less than today (D2).
10. **`fill` has no client:** `String.repeat` and `pad*` are Elm code over `++`. Not built.
11. **The baseline file** `local-dev/bench-round2-full-2026-12-01.json` no longer exists: a fresh baseline (P0).
12. **The slice threshold** is a heap-config value read at run time; emitted code needs a compile-time one (D4).
13. **Ops.td split misfiling:** `eco.string.cmp3` / `cmp_order` and the Int/Float `cmp_order` ops landed in
    `EcoCharOps.td` (P0).

## Decisions

- **D1. String cursors are pointer cursors.** `!eco.span.cursor<string, u8>` and `<string, u16>` lower to
  `{ptr, ptr}` (current, end) like `bytes`; `isIndexCursor` becomes "family is `array` or `chunk`"; both type
  converters map `bytes` and `string` to `{ptr, ptr}`. `SpanGCSafety` already rebuilds a pointer cursor across
  every GC point from its buffer (`cursor_offsets` / `cursor_rebase`); for a String the buffer is the String
  value, and its data pointer comes from one gc-leaf helper, `eco_string_data`, the single definition of the
  five flat forms' layouts.
  - Positions are UTF-16 code units (agreed): a u16 cursor moves 2 bytes per unit, a u8 cursor 1. On u8 a unit
    is a byte, sound only because a UTF-8 form holds nothing above 0x7F (HEAP_032).
  - The Empty constant has no data: `length` gives 0, and the templates and sequences test it first.
- **D2. Templates flatten ropes at entry** (`eco.string.flat`): a flat String is returned as it is, a rope as a
  flat copy. `for_each` over mixed-width segments is deferred until a benchmark asks for it.
- **D3. Two builders.** A result of known length and width (`reverse`): `alloc` + `write_char` + `finish`. A
  result of unknown length (`map`, `filter`): a per-thread **unit scratch** (`eco_string_scratch_*`) outside the
  heap, safe across callbacks, nested in stack order like the list scratch; its `finish` allocates the exact
  String: a UTF-8 leaf when every unit is below 0x80 and UTF-8 Strings are enabled, else a UTF-16 leaf, the
  Empty constant for none, the hash slot zeroed by the allocation (HEAP_088).
- **D4. `String.slice`'s policy is emitted.** `StringSpan.sub`: normalise as `StringOps::slice` does; the Empty
  constant for an empty range; `%s` for the whole; else `scf.if n <= tinyLimit { extract } else { view }`.
  `tinyLimit` is `Config.stringTinySliceLimit` (default 128); the heap-config `string_tiny_slice_limit` keeps
  the same default and then governs only the kernel.
- **D5. `extract` copies, `copy` copies into a builder, `view` shares** (agreed). `view` needs a published
  source: a view of an `alloc` result before its `finish` is rejected. Built for `string` only in this plan.
- **D6. Fused `uncons` is unchanged.** `eco_string_uncons_char` reads the first code point without allocating and
  `eco_string_uncons_rest` returns a view, ropes included: already the span semantics.
- **D7. Stays a kernel:** `contains`, `indexes`, `startsWith`, `endsWith`, parser `findSubString`, `toUpper`,
  `toLower`, `append`, `cons`, `split`, `lines`, `words`, `trim`, `trimLeft`, `trimRight`, `toInt`, `toFloat`,
  `fromNumber`, unfused `uncons`, and `join`, `fromList` (plan 05). P6 measures each one's share and records a
  decision.

## The answers in one place

**Existing ops removed:** `eco.string.length` only (onto `eco.span.length string`). `append`, `from_int`,
`from_float`, `string_literal`, `cmp3`, `cmp_order` and the `utf8_*` ops stay; so do the fused `uncons` calls.

**Kernels that get intrinsics (generated as eco ops, lowered through MLIR):**

| Kernel | Becomes | Phase |
|---|---|---|
| `String.length` | `eco.span.length string` | P3 |
| `String.slice` (and Elm's `left`, `right`, `dropLeft`, `dropRight`, which call it) | `StringSpan.sub` sequence | P3 |
| `String.reverse` | sequence: `flat`, `width`, `alloc`, `read_char_back`, `write_char`, `finish` | P3 |
| `String.foldl`, `foldr`, `any`, `all`, `map`, `filter` | callback ops `eco.string.foldl` … `filter` | P4 |
| `Parser.isSubChar` | callback op `eco.parser.is_sub_char` | P5 |
| `Parser.isAsciiCode`, `isSubString`, `chompBase10`, `consumeBase`, `consumeBase16` | sequences (`ParserSpan`) | P5 |

**Changes to `eco.span.*`:**

| Change | Ops |
|---|---|
| legality table | `(string, u8)`, `(string, u16)` |
| representation | `string` cursors are pointer cursors (D1); `cursor_offsets` / `cursor_rebase` accept them |
| `string` cells of existing ops | `cursor`, `length` (Empty → 0), `alloc`, `read` / `write` (one unit), `advance`, `require`, `finish`, `extract` (a copy, narrowed to UTF-8 when ASCII) |
| new, string only | `width`, `flat`, `read_char`, `read_char_back`, `write_char` |
| new | `view` (string only in this plan) |
| not built | `fill`, `find`, `compare`, `for_each`, `index`, `remaining`; `load` / `store` on strings |

**String kernels that remain in use:** everything in D7; the fused-`uncons` runtime calls; and each kernel in
the table above wherever its call is not saturated (a kernel passed as a function value, a partial
application), as for the JsArray templates. Lifting that limitation for every span family is plan 06
(`plans/eco-span-06-eta-expand.md`), which eta-expands such kernels into lambdas whose saturated calls get
the ops.

## Design

### Ops (`EcoSpanOps.td`, `EcoOps.cpp`)

- `spanPairLegal`: `String` → `u8`, `u16`. `verifySpanOp` families gain `kString` for `cursor`, `length`,
  `alloc`, `read`, `write`, `advance`, `require`, `finish`, `extract`, `cursor_offsets`, `cursor_rebase`.
  `verifySpanValue`: a `u16` element is carried as `i64` (one unit), like `u8`.
- `%isU16 = eco.string.width %s : !eco.value -> i1` (string only, `MemRead`): true for a UTF-16 form; false for a
  UTF-8 form and for Empty. Defined on flat Strings.
- `%f = eco.string.flat %s : !eco.value -> !eco.value` (string only; may collect).
- `%cp, %c2 = eco.span.read_char %buf, %c`: the code point at the cursor and the cursor past it. On u8 one byte.
  On u16 a high surrogate followed by a low one before the end is one code point (two units); any other unit,
  a lone surrogate included, is a code point of its own value (`StringOps::nextCodePoint`).
- `%cp, %pos2 = eco.span.read_char_back %buf, %c, %pos`: `%c` a cursor over the whole String (not advanced),
  `%pos : i64` the unit position just past a code point; returns that code point and the position of its first
  unit. A low surrogate combines only with a high one before it (`StringOps::prevCodePoint`). A backward loop
  runs `while pos > 0`; the cursor stays at the start, so its rebase across GC points is the usual one.
- `%c2 = eco.span.write_char %buf, %c, %cp : i32`: one byte on u8 (a validating build asserts `cp < 0x80`), one
  unit or a surrogate pair on u16.
- `%v, %c2 = eco.span.view %buf, %c, %n`: D5.

### Runtime helpers (`RuntimeExports.cpp/.h`, `RuntimeSymbols.cpp`)

- `void* eco_string_data(HPtr s)` (gc-leaf): the first unit of a flat String: a leaf's inline units, a slice's
  base units + offset, a large String's body, a UTF-8 leaf's inline bytes, a UTF-8 view's base payload +
  offset (base a UTF-8 leaf, `ByteBuffer` or `LargeByteHeader`). Null for Empty.
- `int32_t eco_string_width(HPtr s)` (gc-leaf): 2, 1, or 0 for Empty.
- `HPtr eco_string_flat(HPtr s)`: `s`, or a flat copy of a rope (`flattenToLeaf` without its length limit).
- `HPtr eco_string_extract(HPtr s, i64 off, i64 n)`, `HPtr eco_string_view(HPtr s, i64 off, i64 n)`: the copy
  branch and the view branch of `StringOps::slice` for a normalised, non-empty, not-whole range, factored out;
  `slice` then calls them, so the kernel and compiled code share one implementation.
- `HPtr eco_string_builder_alloc(i64 n, i32 width)`: a blank UTF-8 leaf (width 1) or UTF-16 leaf (width 2) of
  `n` units, hash slot zeroed; Empty for `n = 0`.
- Unit scratch: `i64 eco_string_scratch_mark()`, `void eco_string_scratch_push_cp(i64 cp)`,
  `void eco_string_scratch_push_unit(i64 u)` (gc-leaf), `HPtr eco_string_scratch_finish(i64 mark)` (may
  collect). A per-thread `std::vector<u16>`: `mark` returns its size; `finish` builds the String from
  `[mark, size)` by `materializeString`'s rule and truncates back to `mark`. It holds no pointers, so it needs
  no root scanner; it is emptied when the heap generation changes, like the list scratch.

### Lowerings (`SpanToLLVM.cpp`)

- Representation: `isIndexCursor` = `array` or `chunk`; `SpanTypeConverter` and the `EcoToLLVMRuntime` entry map
  `bytes` and `string` to `{ptr, ptr}`.
- `cursor` (string): `{d, d + len * w}` with `d = eco_string_data(s)`, `len` the header size, `w` the cursor
  type's width; a validating build asserts `eco_string_width(s) == w`.
- `length` (string): as `__eco_string_len_inline` (an embedded constant gives 0, else the header size).
- `width`: `eco_string_width(s) == 2`. `flat`: the helper.
- `read` / `write` / `advance` / `require` on u16: as bytes with 2-byte units (`require`'s available count is
  `(end - ptr) / 2`; `advance` multiplies by 2).
- `read_char`, `read_char_back`, `write_char`: inline loads and stores with the surrogate tests.
- `alloc` (string): `eco_string_builder_alloc(n, w)` then `eco_string_data`; `finish`: nothing. The sequences of
  this plan have no GC point between them.
- `extract` / `view` (string): unit offset `(ptr - eco_string_data(s)) / w`, then the helper; the cursor
  advances by `n` units.
- `cursor_offsets` / `cursor_rebase` (string): `eco_string_data` in place of `elm_bytebuffer_data`.
- `SpanGCSafety::verify`: reject a `view` whose buffer's class roots at an `alloc` with no `finish` dominating
  the `view`.

### Emitters (`compiler/src/Compiler/GenerateMlir/`)

- `StringSpan.elm` (new, the `ArraySpan` pattern): `length`, `sub` (D4), `reverse`. `IR/Kernel/Intrinsics.elm`
  gains `StringSlice` and `StringReverse` (`StringLength` exists); `GenerateMlir/Intrinsics.elm` routes them.
  `Config.stringSpanOps` (default on) gates them until P3's benchmarks accept them; then the flag and the old
  path go, as `arraySpanOps` did. `Config.stringTinySliceLimit` (default 128).
- `ParserSpan.elm` (new): `isAsciiCode`, `isSubString`, `chompBase10`, `consumeBase`, `consumeBase16`,
  reproducing `ParserExports.cpp` exactly: a newline resets the column; after a surrogate the next unit passes
  without a column; the lone-surrogate cases; the -1 / -2 results; tuple results built as
  `eco.construct.tuple3` of unboxed Ints (`intIntIntTuple`). Rope input goes through `flat`.
- `Expr.generateStringTemplateOp` (new, beside `generateArrayTemplateOp`): a saturated call of
  `Elm.Kernel.String.foldl|foldr|any|all|map|filter` or `Elm.Kernel.Parser.isSubChar` becomes its op, with
  `callee` and `captures` from `callbackStamp`. `Config.stringTemplates` (default on).
- `MonoOpt/AbiCloning.templateKernel` learns the `String` and `Parser` kernels: `map`, `filter`, `any`, `all`
  (callback 0, app arity 1, kernel arity 2); `foldl`, `foldr` (callback 0, app arity 2, kernel arity 3);
  `isSubChar` (callback 0, app arity 1, kernel arity 3). Update the `KernelSetFacts` note and the
  `Mono.CallbackStamp` docs.

### Callback ops (`EcoStringOps.td`, `EcoSpanTemplate.cpp`)

- `class Eco_StringCallbackOp`, as `Eco_ArrayCallbackOp`: `$callback`, the kernel's operands, `$captures`,
  `result_kind`, optional `callee`; no `elem_kind` (the element is always a Char, kind 3). Ops: `string.foldl`,
  `string.foldr` (`$acc`, `$string`), `string.any`, `string.all`, `string.map`, `string.filter` (`$string`),
  `parser.is_sub_char` (`$offset`, `$string`). Verifiers as `verifyArrayCallback`.
- `StringTemplateExpander` (reusing `call()` and the tiers): `f = flat s`; Empty gives the identity result
  (`acc`, False, True, Empty); else `scf.if (width f)` with a u16 body and a u8 body, each a `scf.while` over a
  cursor of its width:
  - `foldl`, `any`, `all`, `map`, `filter`: `require c, 1` → `read_char` → callback. `foldl` carries the
    accumulator; `any` exits on True, `all` on False; `map` pushes the result with `_push_cp`; `filter`
    pushes the units the read consumed (`_push_unit` once or twice) when the result is True, so a lone
    surrogate stays as it was. `map` / `filter` bracket the loop with `_mark` / `_finish`.
  - `foldr`: `pos = length`, `while pos > 0`: `read_char_back` → callback.
  - `is_sub_char`: one read at `offset`, with the kernel's contract (out of range → -1; predicate False → -1; a
    newline accepted → -2; else `offset + (isSurrogate(c0) ? 2 : 1)`).
- The callback may collect: `SpanGCSafety` rebases the cursor after each call from `f`, which RS4GC relocates.
- A Bool result: the direct callee returns the SSA Bool; the unknown tier's `papExtend` returns the boxed Bool,
  compared with the True constant (extend `kindOfType` / `typeOfKind` to Bool if needed).

## Phases

Each phase ends with its fixtures and targeted E2E green, and benchmarks where it changes generated code.

### P0. Housekeeping, workloads, baseline

1. Move `eco.string.cmp3` / `cmp_order` to `EcoStringOps.td` and the Int/Float `cmp_order` ops to
   `EcoArithOps.td`; no behaviour change.
2. New self-checking workloads (`examples/benchmarks/src/`): `string-fold-unicode` (`foldl`/`foldr` on
   non-ASCII), `string-map-filter` (ASCII and non-ASCII), `string-slice-small` / `-large` (below and above 128),
   `string-reverse`, `parser-chomp` (`chompWhile`-heavy).
3. Baseline: the String workloads (`string-callbacks`, `string-slice-walk`, `unicode-string`, `string-search-*`,
   `string-eq-*`, `string-compare-prefix`, `word-freq`, `csv-parser`, `csv-split`, `lexer`, `expr-parser`,
   `json-parser`, `sexpr`) and the new ones at 15 runs, plus the full suite once, recorded in
   `local-dev/bench-history/suite/` as `…-span04-baseline`.

### P1. String cursors

1. Ops: `width`, `flat`, `read_char`, `read_char_back`, `write_char`, `view` (definition only); the legality pairs.
2. Helpers `eco_string_data`, `eco_string_width`, `eco_string_flat`.
3. Lowerings: representation, `cursor`, `length`, `width`, `flat`, `read`, `advance`, `require`, `read_char`,
   `read_char_back`, `cursor_offsets`, `cursor_rebase`.
4. Fixtures `test/span-codegen/span_string_*.mlir`: each op over each flat form (UTF-16 leaf, large String,
   slice at a non-zero offset, UTF-8 leaf, UTF-8 views over a leaf, a `ByteBuffer` and a large byte body);
   surrogate pairs and lone surrogates both ways; a rope through `flat`; Empty; a cursor live across a minor GC,
   rebased from the String (with a negative control); a u16 cursor over a u8 String asserting in a validating
   build.

### P2. Builders, `extract`, `view`

1. Factor `eco_string_extract` / `eco_string_view` out of `StringOps::slice` (the String unit tests check it);
   `eco_string_builder_alloc`; the unit scratch.
2. Lowerings: `alloc`, `write`, `write_char`, `finish`, `extract`, `view`; the `view` check in
   `SpanGCSafety::verify`.
3. Fixtures: `extract` below and above 128 on each form (ASCII narrowing from u16; a hash slot from 32 units);
   `view` collapsing onto the root base, a large String through its header, a view of a view; a view of a
   builder rejected; the scratch nested two deep with a GC between pushes.

### P3. `length`, `slice`, `reverse`

1. `StringSpan.elm`, the `Intrinsics` routing, `Config.stringSpanOps`, `Config.stringTinySliceLimit`.
2. Retire `eco.string.length` (op, `EcoToLLVMHeap` pattern, emitter); `__eco_string_len_inline` stays as the
   `span.length` marker.
3. A differential E2E: `slice`, `left`, `right`, `dropLeft`, `dropRight`, `reverse` over random Strings of every
   form and random indices, printed, run with `stringSpanOps` on and off, outputs identical; elm-conformance
   cases recorded from node for negative and out-of-range indices.
4. Benchmark against P0 (±8 % band, a 15-run recheck of any outlier); keep only without regression, then delete
   the flag and the old path.

### P4. Callback templates

1. Ops, verifiers, `StringTemplateExpander`; `AbiCloning.templateKernel`; `Expr.generateStringTemplateOp`;
   `Config.stringTemplates`.
2. Tests: elm-conformance cases recorded from node per kernel, with `Debug.log` in the callback to pin the call
   order (`foldr` last to first), non-ASCII and astral input, lone surrogates, Empty; a GC-pressure E2E (a `map`
   whose callback allocates, over 100 k units); `CHECK-MLIR` cases for the three tiers, as
   `ArrayTemplateTiersTest`; AbiCloning unit tests for String stamps.
3. Benchmark; keep per kernel only without regression.

### P5. Parser kernels

1. `parser.is_sub_char` and its expansion; `ParserSpan.elm`; `Intrinsics` routing for the Parser kernels.
2. Tests: a differential over random Strings and offsets (offset, row and column identical to the kernel); the
   surrogate and newline cases as elm-conformance cases recorded from node; the Parser E2E suite.
3. Benchmark: `parser-chomp`, `lexer`, `csv-parser`, `expr-parser`, `json-parser`, `sexpr`.

### P6. Leftovers, invariants, docs

1. Measure the D7 kernels' share on the String workloads (`sudo -n perf record`); record per kernel: leave,
   sequence, or a later plan.
2. Invariants: amend SPAN_001 (string pairs), SPAN_004 (string cursors are pointer cursors), BFOPS_025 (the
   converter keyed on family), BFOPS_039 (string buffers rebased through `eco_string_data`), SPAN_006 (String
   and Parser callback stamps); new rows for UTF-16 positions and the u8-is-ASCII rule (D1), `view` and its
   builder rule (D5), the emitted slice policy and its constant (D4), the unit scratch (D3).
3. Docs: `design_docs/span-fusion.md` §3.3a (string cells, `view`, the pointer representation for strings, the
   deferred `for_each` / `find` / `compare`); `design_docs/theory/runtime/data-structures.md`;
   `theory/compiler/mlir-generation.md`.

## Tests and measurement

- Fixtures for every new op and form (P1, P2); differentials against the kernels (P3, P5); elm-conformance
  cases recorded from node for semantics and call order (P4, P5); GC pressure for rebased cursors and the
  scratch.
- The String C++ unit tests (`test/allocator/String*Test.cpp`, `test/kernel/`) stay green; they cover `slice`
  after the factoring.
- Benchmarks per phase against P0, binary size beside wall time.
- The full gate and the heap-validate gate at the end, on the user's go.

## Risks

- **A rebase per callback.** A pointer cursor is rebuilt after every call that may collect. If P4 measures it,
  extend plan 03's re-resolve elision (`__eco_reresolve_fwd`) to `cursor_rebase`, so a GC-free callee keeps
  the old pointer.
- **Flattening a large rope** copies it once per template call (today's kernels copy every String). A
  rope-heavy workload that regresses is the signal to build `for_each`.
- **Code size:** two bodies per template.
- **The tiny-limit split** (D4): a test that sets `string_tiny_slice_limit` in the heap config changes only the
  kernel.

## Done when

- The kernels in "Kernels that get intrinsics" are not called at the sites this plan covers; `eco.string.length`
  is gone.
- Every new op is covered on every flat form; the differentials and conformance cases pass.
- Each kept change is benchmarked against P0 without regression; the D7 decisions are recorded.
- The gates are green.

## Implementation (2026-12-03)

Phases P0 to P5 and P6.2/P6.3 are done; P6.1 is not (see `remaining`).

- **P0.** `eco.string.cmp3` / `cmp_order` moved to `EcoStringOps.td`, the Int/Float `cmp_order` ops to
  `EcoArithOps.td`, `eco.value.eq` back to `Ops.td`. Workloads in `examples/benchmarks/src/StringSpans.elm`:
  `string-fold-unicode`, `string-map-filter`, `string-slice-small`, `string-slice-large`, `string-reverse`,
  `parser-chomp`. Baseline `20261203-172447-span04-baseline` (focus 24 at 15 runs, suite at 5).
- **P1/P2.** As designed (D1-D5): `eco_string_data`, `eco_string_width`, `eco_string_flat`,
  `eco_string_extract` / `eco_string_view` (`StringOps::sliceCopy` / `sliceShare`, `slice` now a mode of one body),
  `eco_string_builder_alloc`, the unit scratch, `eco_string_check_width` (validating builds). Fixtures
  `span_string_cursor.mlir`, `span_string_view_builder_rejected.mlir`, `span_string_builder_gc_rejected.mlir`.
- **P3.** `Compiler.GenerateMlir.StringSpan` (length, sub, reverse) and the shared emitter `SpanEmit` (factored out
  of `ArraySpan`); `eco.string.length` deleted with its lowering and `ECO_STRING_LEN_INLINE`. Conformance
  `StringSliceReverseSpanTest` (recorded from node; lone surrogates left out: node's `toList`/`foldl`/`reverse`
  pair a lone high surrogate with the next unit, a known divergence of eco's kernels); the span path's output was
  identical to the kernel path's on every case.
- **P4.** `eco.string.foldl/foldr/any/all/map/filter`, `StringTemplateExpander`, `AbiCloning.templateKernel` for
  String and Parser, `Expr.generateArrayTemplate` generalised. elm/core walks `String.any` and `String.all`
  from the end; the templates walk them forward, the cheaper direction, by the user's rule (SPAN_014): callback
  order is kept only where the result depends on it (the folds), not for `Debug.log`.
  Conformance `StringCallbackTemplatesTest` (call order with `Debug.log`), `StringTemplateTiersTest` (three
  tiers), `StringTemplateGcTest` (33 minor GCs inside the loops, results equal to a `List Char` reference).
- **P5.** `eco.parser.is_sub_char`; `Compiler.GenerateMlir.ParserSpan` for `isAsciiCode`, `isSubString`,
  `chompBase10`, `consumeBase`, `consumeBase16`. Conformance `ParserSpanKernelsTest`, `CHECK-MLIR`
  `test/elm-parser/src/ParserSpanSequencesTest.elm`.
- **Found on the way:**
  - `EcoToLLVM` left an `scf.yield` whose only non-legal operand was a span cursor unconverted (a loop carrying a
    cursor yielded by a span op alone; BytesFusion's loops always yield an `!eco.value` beside it). Fixed in the
    `scf.yield` legality; pinned by `span_cursor_while_yield.mlir`.
  - A template's `eco.string.flat` on a rope copies it; elm/parser passes the same source at every step, which would
    have made parsing a rope source quadratic. `eco_string_flat` caches the thread's last rope and its copy as GC
    roots (one entry), so a parser copies a rope source once.
- **Flags.** `stringSpanOps` and `stringTemplates` gated the A/B and were removed once accepted;
  `Config.stringTinySliceLimit` stays.
- **Results** (15 runs, same session, plan on vs off): string-callbacks −39 %, string-map-filter −35 %,
  string-fold-unicode −30 %, parser-chomp −27 %, csv-parser −22 %, string-slice-small −19 %, string-reverse −18 %,
  string-slice-large −17 %, lexer −17 %, expr-parser −16 %, json-parser −12 %, sexpr −11 %; the others within
  noise (string-search-contains-flat swings 131-153 ms both ways between builds, a layout effect; its kernel is
  unchanged). Full suite `20261203-180049-span04-done` against the baseline: geomean −1.4 % over 168 workloads;
  its 5-run outliers (string-join +26 %, seqdict-equality +18 %, sha256, string-search-indexes-flat) are flat at 15
  runs on vs off.
- Tests: the String, Parser, elm-parser, elm-core, elm-conformance, eco-mlir, Bytes, Array, codegen and
  span-codegen subsets pass (1,181 tests).
- **Follow-up checks (same day).** `String.any` / `all` walk forward (SPAN_014); suite `span04-anyall-fwd`: geomean
  −1.7 % against the baseline, −0.3 % against `span04-done`. `dc-string-map-filter` was +13 % at 15 runs: its input
  is a 3.4 M-unit all-ASCII rope, which `eco_string_flat` widened to a UTF-16 heap copy; it now flattens an
  all-ASCII rope to a UTF-8 form (half the bytes, the u8 body): 159 → 145 ms (baseline 141). Self-build
  `20261203-185346-span04-done`: median 62.30 s against 60.85 s for `span03-done` (+2.4 %, within the ~5 % bar;
  promoted bytes +5 %, peak RSS +4 %), bootstrap fixed points 4b, 8c and 9b reached.

## Follow-up: loop over rope leaves without flattening (agreed 2026-12-03)

The templates flatten a rope at entry (D2), which copies it on every call; the one-entry cache added to
`eco_string_flat` hides that only while a single rope is in use (`string-rope-thrash-any`,
`string-rope-thrash-parse` show it). A String loop instead walks the rope's leaves in place: the `eco.span.*` ops
stay as they are and only ever see one contiguous leaf; the expansion of each `eco.string.*` op adds an outer loop
over the leaves.

- **Leaves.** A rope's leaves (each a flat String: a UTF-16 leaf, a large String, a slice, a UTF-8 leaf or view)
  are pushed in order onto a per-thread stack outside the heap whose entries are GC roots (a root scanner, as the
  list scratch's): `eco_string_leaves_mark`, `eco_string_leaves_push(s) -> n`, `eco_string_leaf_at(mark, i)`,
  `eco_string_leaves_pop(mark)`, none of which allocates on the heap. Nested loops push above each other. A flat
  String is the one-leaf case, tested inline (`n = 1`, leaf `s`), with no runtime call.
- **Outer loop** over the leaf index, forward or (foldr) backward; per leaf, `eco.string.width` picks the u8 or u16
  inner loop, today's span loop over that leaf. `any` / `all` stop both loops once decided; `map` / `filter` push
  to the unit scratch as before. A callback may collect: the inner cursor is rebuilt from the leaf (an SSA value
  RS4GC relocates), the remaining leaves stay current on the rooted stack.
- **A surrogate pair split across leaves** must reach the callback once, as Elm sees it. Forward: the inner loop
  runs while at least two units remain (`require c, 2`), so a pair inside the leaf decodes as today; a leftover
  last unit that is a high surrogate in a leaf that is not the last is returned as `pending` without a call; any
  other leftover unit is called as itself. Entering a leaf with `pending`: a first unit that is a low surrogate is
  combined with it (one call, start one unit in); otherwise `pending` is called alone first. Backward: the mirror,
  with a pending low surrogate. Only leaf boundaries pay; a u8 leaf never leaves a pending unit.
- **`String.reverse`** becomes the op `eco.string.reverse`, expanded with the same walker: a flat String as now
  (`alloc`, `read_char_back`, `write_char`); a rope backward over its leaves into the unit scratch, whose finish
  picks the width.
- **Names.** `eco.span.flat` and `eco.span.width` took a String, which may be a rope, so they are String ops:
  `eco.string.flat`, `eco.string.width`. A span is always contiguous.
- **The parser** is left for later: its sequences and `is_sub_char` still flatten (and keep the cache for now, so a
  parser over one rope source copies it once).
- **Tests first:** a rope joining the two halves of an astral Char (each from `String.slice`) through every
  template; a lone surrogate at the end of the last leaf and at the start of the first; a split pair next to a u8
  leaf; checked against `String.toList`, which reads ropes through the kernel.
- **Measure:** the thrash workloads, the suite and a self-build.

### Rope follow-up: results (2026-12-03)

Implemented as above, with one change: a single `eco_string_shape` call (0 Empty, 1 UTF-8, 2 UTF-16,
3 rope) replaces the rope test and the width read, so a flat String costs two runtime calls before its
loop (shape, data) instead of three under flattening; the leaf stack is touched only for a rope. A first
version made five (rope test, leaf mark and pop unconditionally, width, data) and cost the short-String
workloads 5-13 %. `StringRopeLeavesTest` fails with the hand-over disabled.

15 runs, eco native ms (flatten = `span04-anyall-fwd`): string-callbacks 78 -> 76, string-map-filter
103 -> 97, string-fold-unicode 91 -> 88, string-reverse 108 -> 104, dc-string-map-filter 162 -> 144,
string-rope-thrash-any ~148 -> 2, string-rope-thrash-parse ~132 -> 122 (still flattens; noise).
Self-build 63.33 s (`span04-rope-shape`) vs 62.30 s (`span04-done`), +1.7 %, about twice the run spread.


## Follow-up: inline String shape and data (agreed 2026-12-03)

After the rope follow-up a flat String still pays two C++ calls before a template's loop:
`eco_string_shape` (rope test and width) and `eco_string_data` (the cursor's data pointer), and a
template whose callback may collect calls `eco_string_data` again after every callback, to rebuild
its cursor (BFOPS_039). Each call is a gc-leaf call that does a constant test, a forwarding check, a
tag load and a compare or an add: LLVM cannot inline, hoist or CSE it.

- **`__eco_string_shape_inline(s) -> i32`**, a marker that EcoBackend expands like
  `__eco_string_len_inline`: an embedded constant gives 0; otherwise `__eco_resolve_fwd`, the tag, and
  3 for `Tag_StringRope`, 1 for `Tag_StringUtf8Leaf`/`Tag_StringUtf8View`, 2 for any other (flat UTF-16)
  form. The templates' shape and rope tests and `eco.string.width` (now `shape == 2`, everywhere,
  elm/parser included) use it. `eco_string_shape`, `eco_string_is_rope` and `eco_string_width` go.
- **`__eco_string_data_inline(s) -> ptr`**, a marker whose expansion handles the two leaf forms
  inline (`ElmString::chars`, `ElmStringUtf8Leaf::bytes`, a fixed offset from the resolved object) and
  calls `eco_string_data` on a cold edge for the rest (slice, large String, UTF-8 view, constant), which
  stays the one definition of those layouts (SPAN_009).
- **The raw pointer stays opaque until RS4GC.** The leaf path computes the field address as a
  `ptr addrspace(1)` GEP and converts it with a new barrier `__eco_hptr_to_raw` (gc-leaf, declaration
  only), which `StripEcoCastBarriers` turns into an `addrspacecast` after RS4GC, like the slot-cast
  barriers (REP_LLVM_002). A bare `addrspacecast` before RS4GC would let LLVM reuse a raw pointer
  computed before a collection for one computed after it (the GC pointer is the same SSA value before
  RS4GC), which is stale once the String moves.
- The leaf-stack calls (mark, push, `leaf_at`, pop) stay in C++: they run only for ropes.

Tests: span-codegen fixture over both inline forms and the cold forms (slice, UTF-8 view) with a
cursor rebuilt across minor GCs, and an `-emit=llvm` check that no shape, width or data call remains on
the leaf path; the String subsets; then a re-measure of the short-String workloads.

### Inline shape and data: what was built (2026-12-03)

As above, with two changes found while measuring:

- **An op, not a call, for the shape.** The templates run before SpanToLLVM, so they emit
  `eco.string.shape` (EcoStringOps.td, i32) and only SpanToLLVM names the marker; both declaring
  `__eco_string_shape_inline` would have clashed.
- **Reusing data reads (`expandStringDataMarkers`).** SpanGCSafety runs before GC-freedom is known, so
  it rebuilds a String cursor around every callback: `cursor_offsets` (a data read) before, and
  `cursor_rebase` (another) after. Inlining the marker made that cost more on the cold forms
  (dc-string-map-filter, a 7.5 M-character UTF-8 view, 144 -> 175 ms). As SPAN_007 does for array bases,
  the backend now reuses an earlier read of the same String when no call that may collect lies between,
  folds `gep data, (ptrtoint p - ptrtoint data)` back to `p` (LLVM no longer does, for provenance), and
  deletes the dead offsets and read. A GC-free callback's loop then has no data read and no forwarding
  check per code point, and the u8 loop vectorizes. `__eco_hptr_to_raw` and `eco_string_data` are
  declared read-only, so a dead read is deletable; a call that may collect writes memory to LLVM, so no
  read is reused or moved across one.

Fixtures: `span_string_inline_shape_data.mlir` (every form's shape, inline and cold reads, a cursor
rebuilt across minor GCs) and `span_string_data_reuse.mlir` (a fold over a UTF-8 view with a GC-free
callback vectorizes; it does not with the reuse disabled).

## Follow-up: inline the slice, large String and UTF-8 view forms (agreed 2026-12-03)

After the inline follow-up, `__eco_string_data_inline` handles the two leaf forms and Empty inline and
calls `eco_string_data` for the rest. Each remaining form is a bounded decode (two tag checks at most, no
loop), so the slice and large String forms move inline too. That matters where a cursor is still
rebuilt per code point, a template whose callback may collect (`String.foldl (::) []`), over a large
String or a slice:

- **Large String** (`Tag_LargeStringHeader`): its units are in a pinned body with no header, at
  `hpToAddr(body)`: the `body` word (offset 8) masked to its low `POINTER_BITS + 3` bits. The body is
  never a GC pointer: the masked word becomes a raw `ptr` with `inttoptr` straight to address space 0
  (REP_LLVM_001 governs `ptr addrspace(1)` only), so RS4GC never sees it, and it needs no barrier
  because a body never moves.
- **Slice** (`Tag_StringSlice`): the `base` word (offset 8) and `offset` (u32 at 16, in UTF-16 units). A
  null base word goes to the cold call (as `singleSegmentView` returns null for it). Otherwise the base
  word becomes a GC pointer through the `__eco_slot_to_hptr` barrier (REP_LLVM_002), is resolved
  (`__eco_resolve_fwd`), and its tag picks the units: a UTF-16 leaf's `chars` through `__eco_hptr_to_raw`,
  or a large String's body as above; then `+ 2 * offset`.
- **UTF-8 view** (`Tag_StringUtf8View`, added on 2026-12-03): the `base` word (offset 8) and `offset`
  (u32 at 16, in bytes). A null base word gives null (as `utf8Bytes` does). Otherwise the base, through
  `__eco_slot_to_hptr` and `__eco_resolve_fwd`, is a UTF-8 leaf or a `ByteBuffer` (bytes at 8 in both,
  through `__eco_hptr_to_raw`) or a `LargeByteHeader` (its pinned body, as for a large String); then
  `+ offset`.
- **Any other tag** keeps the cold `eco_string_data` call: no String form reaches it now, but it is the
  fallback for a form added later, and `eco_string_data` stays the C++ definition of the layouts.
- Every offset used is a `static_assert` on `offsetof` in EcoBackend, beside the leaf ones.

Tests: `span_string_inline_shape_data.mlir` gains a large String, a slice of a UTF-16 leaf, a slice of
a large String, and UTF-8 views over a UTF-8 leaf and over large Bytes, each read through a fresh cursor and through one rebuilt across minor GCs; a negative
control (a wrong body mask) must fail it. Benchmark: a `String.foldl (::) []` workload over a large String,
a slice of it and a large all-ASCII String (a UTF-8 view over large Bytes), which rebuild their cursor per
code point, measured before and after.

### Slice, large String and UTF-8 view inline: results (2026-12-03)

Built as above: `expandStringDataMarkers` switches on the tag and decodes all five flat forms inline;
only an unknown tag calls `eco_string_data`. The fixture reads every form (including a large String, a
slice of it, a large all-ASCII String and a view of it, after two minor GCs); a wrong body mask and a
wrong slice scale each fail it. New workload `string-fold-cons` (`String.foldl (::) []` over a 90 Ki-unit
large String, a slice of it and a large ASCII String; the callback allocates, so the cursor is rebuilt
per code point): 207 -> 158 ms (15 runs), and `eco_string_data` no longer appears in its profile (it was
about a fifth of the samples). The other String workloads are unchanged; string-rope-thrash-parse read
136 ms, against 122-144 over the follow-ups, so its earlier drift looks like run-to-run spread.
