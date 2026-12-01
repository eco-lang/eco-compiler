---
status: done
updated: 2026-12-01
---

# Use `DirectCall` in more callback kernels

PR #22 (eco-lang/eco-compiler, commit "Call fold steps through DirectCall in String and Array
folds") added `Elm::DirectCall` (`elm-kernel-cpp/src/DirectCall.hpp`) and used it in
`String.foldl`/`foldr` and `JsArray.foldl`/`foldr`. It measured 31 → 4 ms for `String.foldl` and 35
→ 6 ms for `Array.foldl` over 1M elements with an Int accumulator. This plan applies it to the other
kernels that call **one closure many times within a single kernel call**: String
`map`/`filter`/`any`/`all`, the JsArray builders (which eco/system's SeqDict and Kv also use),
`List.sortWith`/`sortBy`, `List.map2`–`map5`, `Regex.replace`, and Json decoder callbacks under a
collection decoder.

Depends on PR #22 being merged.

## 1. What `DirectCall` does, and where it applies

`eco_apply_closure_eval` re-derives several facts on every call: saturation, every slot's kind, the
result kind, the pointer mask and the root range for the argument array. `DirectCall` derives them
once in its constructor, roots its argument array once (RAII), and then on each `call()`:

- calls the descriptor's `sat[nargs]` entry with arguments in registers, when the compiler emitted
  one, `nargs` is 1–3 and no argument is a Float; or
- otherwise copies captures and arguments into its array and calls the generic entry.

`argKind(i)`/`resultKind()` let the kernel pass and receive values in the closure's own kinds
(0 boxed, 1 Int, 2 Float, 3 Char), so no boxing is needed per element.

`ok()` is false, and the kernel must keep its old path, in four cases: in validating builds
(`ECO_HEAP_VALIDATE`), when the closure has more than 16 slots, when it is not exactly saturated by
`nargs` (a curried closure or a partial application with a different stage split), or when the
kernel's own fit check rejects it.

**The criterion:** a kernel benefits only when one invocation calls the same closure in a loop, so
the setup is amortized. A kernel that calls its closure once, even if Elm code calls the kernel in
a loop, gains nothing from `DirectCall` alone.

## 2. Candidates (surveyed 2026-11-30)

| # | Kernel(s) | File:line | Calls per invocation | Current call path | Expected gain |
|---|---|---|---|---|---|
| A | `String.map`, `filter`, `any`, `all` | `core/StringExports.cpp:295–372` | one per Char | `callCharToCharClosure` / `callCharToBoolClosure` → `eco_apply_closure_eval` / `_typed` | High; same shape as `String.foldl` |
| B | `JsArray.map`, `indexedMap`, `initialize` (+ `_Int`/`_Float`/`_Char` variants) | `core/JsArrayExports.cpp:207–280` (`initializeImpl`, `mapImpl`) | one per element | `callUnaryMapClosureTyped` etc. → `eco_apply_closure_eval` | High; same file as the folds |
| C | `List.sortWith` | `core/ListExports.cpp:801` | n log n (inside `std::stable_sort`) | `callBinaryClosure` → `eco_apply_closure` | Highest per element: comparators are cheap |
| D | `List.sortBy` | `core/ListExports.cpp:741` | n (key extraction) | `callUnaryClosure` → `eco_apply_closure` | High, plus an unboxed-key bonus (§3 D) |
| E | `List.map2`–`map5` (+ kind variants) | `core/ListExports.cpp:~380–410` (`listMap2`…) | one per element | builds a layout per element, `eco_apply_closure_eval` | Medium; 2–5 args, often the array path, not `sat` |
| F | `Regex.replace` | `regex/RegexExports.cpp:427` | one per match | `eco_apply_closure` | Low; each call builds a Match record and a String. Measure first. |
| G | `Json.Decode` `map`–`map8` and `andThen` callbacks under `list`, `array`, `dict`/`keyValuePairs` (run by `Json.run` / `runOnString`) | `json/JsonExports.cpp:1237–1465` (loops), `:1475–1620` (callback calls) | one per element, for the element decoder's callback | `eco_apply_closure`, boxed args | Medium–high: `list (map3 Record ...)` is the commonest decoder shape; hoisting saves the per-call derivation |

**Not candidates** (one call per kernel invocation, or a different closure each call):
`Parser.isSubChar` (`parser/ParserExports.cpp:162`; elm/parser loops in Elm), `Json.addEntry`
(`json/JsonExports.cpp:2556`; called per element from an Elm fold), `Bytes.decode` (one
decoder call per kernel call; its loops, `Decode.loop` and `andThen` chains, run in compiled Elm),
`VirtualDom` `applyNow` (one view call), a `Json.Decode.map`/`andThen` that is not under a
`list`/`array`/`keyValuePairs` decoder (one call per decode), and everything event-driven:
`TaskEffectManager`, `Scheduler` (`update`, `Task.andThen`), port and `Cmd`/`Sub.map` taggers, the
HTTP and Time effect managers, the eco/system managers' taggers, `Stream.custom`'s step action and
WebSocket's `fromWire`/`toWire`. Those run once per event, from a different kernel call each time,
so there is no loop to amortize over.

Getting the parser case would need a new kernel that runs the whole `chompWhile` loop natively,
which changes elm/parser's kernel surface. That is a separate plan, not this one (§7).

`List.map`/`foldl`/`foldr`/`filter` are compiled Elm, not kernels, so they are not in scope.
`DirectCall.hpp`'s header comment names them as examples; W0 fixes the comment.

## 3. Design notes per candidate

**A. String map/filter/any/all.** The arg is a Char. Fit: `dc.ok() && dc.argKind(0) == 3`.
`map`'s result is a Char (kind 3, or 0 boxed: unbox with `DirectCall::unbox`).
`filter`/`any`/`all` return a Bool, which is never unboxed (CLAUDE.md, REP rules), so the result
is the True/False constant word, decoded with `Export::decodeBoxedBool`. If the closure takes a
boxed Char (kind 0), fall back rather than box per element; measure whether that case occurs
(it should not after monomorphization). `CharSnapshot` is already in place, so a callback may
allocate.

**B. JsArray map/indexedMap/initialize.** Arguments: an element in the source array's kind
(`srcKind`), plus, for `indexedMap`/`initialize`, an Int index. Fit: each `argKind` equals the
kind the kernel has (Int index → 1; element → `srcKind`). If they differ, box or unbox the
element with `DirectCall::box`/`unbox` rather than fall back, since that is still one conversion
instead of the general path. The result goes through `pushTypedResult(arrObj, slot, rk)` with
`rk = dc.resultKind()`. Before writing it, verify how `ResultSlot` and `wantedKind` interact in
`callResultKind`/`pushTypedResult` (`JsArrayExports.cpp:84–160`), and keep the builder-array GC
rule (`allocArrayBuilder` + `BuilderGuard`) unchanged.

**C. List.sortWith.** Two boxed args, a boxed `Order` result: an embedded constant, read with
`eco_get_tag`. Construct the `DirectCall` **after** pushing the `elements`/`closureHP` roots and
**before** `std::stable_sort`, and destroy it after the sort. The comparator's inner
`aRoot`/`bRoot` pushes/pops are nested inside its range, which satisfies DirectCall's LIFO rule.
`DirectCall` roots the arguments it is passed, so the inner `aRoot`/`bRoot` ranges may become
redundant on the fast path. Keep them anyway; removing them is a separate micro-optimization and
must be argued against the sat path, where arguments are in registers. Two args, both integer
registers, so the `sat[2]` path applies when compiled.

**D. List.sortBy.** One boxed arg; the key's kind is `dc.resultKind()`.

- **D1:** use `DirectCall` for the key loop. That loop also re-pushes all three root ranges after
  every call (`ListExports.cpp:768–775`), which is O(1) per call but noisy; reserve `keys` up front
  (`keys.reserve` is already there) and root it once with an all-ones mask over its final size,
  Empty-filled, as `split` does.
- **D2 (bonus):** when `resultKind()` is 1, 2 or 3, keep the keys raw in a `std::vector<uint64_t>`
  and sort by raw comparison (Int: signed; Float: Elm `compare` semantics for NaN, which must match
  `Utils::compare` exactly; check `Utils::cmp3` before writing; Char: unsigned code point). That
  removes a `Utils::compare` call with two `resolve`s per comparison. The NaN behaviour is the risk:
  if raw comparison cannot match `Utils::compare` bit for bit, keep `Utils::compare` for Float keys.

**E. List.map2–map5.** Mixed element kinds (`deliveryKinds`) and 2–5 args. The layout built per
element (`EvalParamLayoutN`) goes away. Fit: each `argKind(i)` equals the delivery kind, or is
converted as in B. The result is appended with the same `appendClosureResult` logic, keyed by
`dc.resultKind()`. Most closures here have 2–3 args, so `sat` applies for map2/map3 without Floats.

**F. Regex.replace.** Only if W-bench shows the call overhead is ≥ 10 % of a replace-heavy
benchmark. Otherwise drop it and record the number.

**G. Json decoder callbacks under a collection.** `runDecoder` is a recursive interpreter, and the
callback lives in the element decoder (`DEC_MAP1`…`DEC_MAP8`: `values[0]`; `DEC_ANDTHEN`: its
callback slot), so the same closure is applied once per element of the enclosing `DEC_LIST`,
`DEC_ARRAY` or `DEC_KEYVALUE` loop. Hoist it:

- In each of those three loops (both `DEC_LIST` paths, chunked and cons), when the element decoder's
  ctor is `DEC_MAP1`…`DEC_MAP8` or `DEC_ANDTHEN`, root its callback in a local `HPointer` and
  construct a `DirectCall` on it (nargs = the map's arity, 1 for `andThen`) before the loop.
- Pass it down with a new `runDecoder(decoderHP, jval, DirectCall* hoisted)` overload (default
  null), used only for the element decoder itself; nested decoders get null, and an inner
  collection hoists its own. The `MAPn`/`ANDTHEN` cases call `hoisted->call` when `hoisted &&
  hoisted->ok()`, else `eco_apply_closure` as now.
- Arguments are decoded values, always boxed. Fit: for each `argKind(i)` ≠ 0, `DirectCall::unbox`
  the boxed value (a record constructor with Int/Float fields wants them raw). The result must be
  boxed for `makeOk`: `DirectCall::box` it when `resultKind()` ≠ 0. For `andThen` the result is a
  decoder (kind 0).
- Root rule: the `DirectCall` is constructed after the loop's own `StackRootGuard`s/ranges and is
  destroyed before they pop (LIFO). The `DEC_ARRAY` and `DEC_KEYVALUE` loops restore with
  `rs.restoreStackRangePoint(saved)`, including on early `return`s: the `DirectCall` must be
  destroyed **before** those restores (scope it in a block that ends before them, or restore after
  its destructor), otherwise the restore pops its range and its destructor releases a stale mark.
- The `MAPn` case's per-sub-decoder re-push of `results` stays; `DirectCall` roots only what it is
  passed at call time.
- `map4`…`map8` exceed `sat`'s 3-argument limit and take the array path, which still drops the
  per-call layout derivation. `Json.Decode.Pipeline`-style decoders (`andThen`/`map2` chains) mostly
  hit `map2`, which is `sat`-eligible.

Gain is bounded by the JSON tree walk itself; measure on W0's JSON case and keep G only if the
decode of a 100k-element `list (map5 ...)` improves by ≥ 5 %.

## 4. Shared groundwork (W0)

- Fix `DirectCall.hpp`'s header comment (it names `List.map`/`List.foldl`).
- Add, if two or more packages need them, small helpers to `DirectCall.hpp`:
  `bool argsFit(std::initializer_list<uint32_t> kinds)`, and a `convertArg(word, haveKind,
  wantKind)` that boxes or unboxes. These only refactor what B and E would otherwise duplicate.
- A benchmark program, `test/stress-elm` style, or a standalone Elm `main` under the scratch area
  (whichever the earlier PR's numbers came from; ask the PR author if unknown). One case per
  candidate, 1M elements, with closures of each kind (Int, Float, Char, boxed accumulator/result),
  plus a JSON case (a 100k-element array of 5-field objects decoded with `list (map5 Record ...)`,
  and `array`/`dict` of `map2`), run natively in the `build` preset (asserts on, no validation) and
  recorded before any package lands.

## 5. Work packages

One commit per package (`GITSTYLE.md`, no attribution trailers). Each package that touches a
kernel file:

1. Re-audit every licensed kernel in that file: one line per kernel in
   `compiler/src/Compiler/Monomorphize/Solver/kernel-license-audit.csv`, and
   `test/scripts/check-kernel-license-manifest.sh --update` to re-pin the hashes in
   `kernel-license-files.csv`, as PR #22's commit 4 did. The audit note states that the callback
   is still only applied, results flow as before, and nothing new is stored. Re-pin in the same
   commit, so `check-kernel-license-manifest.sh` passes at every commit.
2. Runs `cmake --build build --target full` and `elm-tests`.

| WP | Content | Depends on |
|---|---|---|
| W0 | §4 groundwork + baseline numbers | PR #22 |
| W1 | A: String map/filter/any/all | W0 |
| W2 | B: JsArray map/indexedMap/initialize | W0 |
| W3 | C: List.sortWith | W0 |
| W4 | D1: List.sortBy key loop | W0 |
| W5 | D2: raw-key sort for unboxed keys | W4 |
| W6 | E: List.map2–map5 | W0 (+ W2's conversion helper) |
| W7 | F: Regex.replace, only if the measurement justifies it | W0 |
| W8 | G: hoisted `DirectCall` for Json decoder callbacks under `list`/`array`/`keyValuePairs` | W0 |

W1–W4 are independent and can land in any order. W1 and W2 are the lowest risk, since they use the
same files and pattern as PR #22; do them first.

## 6. Tests

For every converted kernel, an Elm test in `test/elm-core/src/` (some may already exist; see
`ArrayCallbackKindsTest.elm`, `ArrayIndexedMapFloatAddIndexTest.elm`,
`SortWithCompareEmptyListTest.elm`) that covers:

- closures taking/returning each kind: Int, Float, Char, a boxed value, a record;
- a closure with captures (a lambda closing over a local), so `n_values > 0`;
- a **partially applied** multi-stage closure (e.g. `List.sortWith (compareOn .x)` where
  `compareOn` takes three args), which must take the fallback path and give the same result;
- a closure with more than 16 slots (many captures), so the fallback is exercised;
- a callback that **allocates enough to collect** mid-loop (builds a list per element), checked
  under the GC-stress configuration used by `test/stress-elm`, so a missed root shows up;
- for sort: stability (equal keys keep order), and for D2 Float keys including `NaN`, `-0.0` and
  `0.0`, compared against the JS runner's output.
- for G: `list`, `array` and `dict` of `map`…`map8` with a record constructor taking Int, Float and
  String fields; `andThen` under a `list`; a list whose element decoder fails part way (the
  `firstFailingElement` / `wrapIndex` paths must still report the same error); nested collections
  (`list (field "xs" (list (map2 ...)))`), so an inner hoist nests inside an outer one; and both
  `DEC_LIST` paths, chunked (`eco_g_list_chunks`) and cons.

Every test runs under both the native and the JS runner (`-- CHECK:` lines), so native results are
compared with elm/core's.

## 7. Out of scope / follow-ups

- A native `chompWhile`/`chompUntil` kernel for elm/parser (the one-closure-per-kernel-call case
  of §2). This is a bigger change, since it adds a kernel to elm/parser's surface, so it gets its
  own plan if the parser benchmark shows `isSubChar` call overhead is significant.
- Teaching `DirectCall` to handle unsaturated multi-stage closures by pre-applying the earlier
  stages once. Do it only if the tests in §6 show partially applied comparators are common in real
  code.
- Float arguments on the `sat` path (needs the FP-register calling convention; `DirectCall` uses
  only integer registers today).

## 8. Results

### Implementation notes (2026-11-30)

- **W0:**
  - Benchmarks: `examples/benchmarks/src/DirectCallKernels.elm` adds 13 workloads, `dc-*`, one per
    candidate (and per key kind for sortBy, per element kind for Array, Int/Float for mapN). They are
    sized to about 200 ms or more on the official compiler's JavaScript, and registered in both
    `Bench.elm` and `ElmBench.elm`.
  - `elm/regex` is added to both benchmark projects.
  - The `DirectCall.hpp` header comment is fixed. No shared helpers were added: each package's fit
    check is a few lines and differs per kernel.
- **W1 (A):** `charCallFits` covers all four kernels: the Char goes raw, and the result is a Char
  (raw, or a boxed `ElmChar` unboxed) or a Bool constant word.
- **W2 (B):**
  - `directResultFits`, `directResultToSlot` and `directElementArg` serve `initializeImpl` and
    `mapImpl`.
  - The builder array and `pushTypedResult` are unchanged.
  - A primitive element going to a boxed slot is boxed per element, rather than falling back.
- **W3 (C):** the comparator's `aRoot`/`bRoot` ranges are kept, as §3 says.
- **W4+W5 (D1, D2):**
  - `keys` is sized up front, Nil-filled, and rooted once; the per-call re-push is gone.
  - Raw keys use `Utils::compareFloat` for Floats, so NaN and `-0.0` order as `Utils::compare` does.
- **W6 (E):**
  - Done as `listMapNDirect`, tried first by `kernelListMapN` for a saturating closure.
  - It counts the shortest list first, so the results vector never reallocates and is rooted
    once. That avoids the general path's per-element restore-and-re-push, which would pop the
    `DirectCall`'s range.
  - Boxings go into a rooted `prebox` array before the other elements are read.
- **W7 (F): dropped.**
  - The baseline profile of `dc-regex-replace` (`perf`, native) shows `eco_apply_closure_eval` +
    `eco_apply_closure` at 3.8 % of samples, under the 10 % bar.
  - The time is in String appends, allocation and the regex engine.
- **W8 (G): built, measured, dropped.**
  - Implemented as `HoistedCallback`, an RAII object that roots the element decoder's callback and
    holds its `DirectCall`.
  - Interleaved re-runs (3 × 21 samples, old and new binaries) gave `dc-json-list-map5` −1.0 % and
    `dc-json-array-dict` −1.6 %. That is under §3's 5 % keep rule: the JSON tree walk dominates.
  - `JsonExports.cpp` is restored byte for byte (its sha256 is the pre-plan pin again) and
    re-audited as a revert. The JSON test cases stay, as checks of the general path. The notes below
    describe the dropped design, for the record:
  - The key-value and array loops restore their root stacks to a saved point on every iteration and
    early return. The object is therefore made **before** that saved point, so its range lies below
    every restore.
  - `applyCallback` replaces the four `eco_apply_closure` sites.
- **Licences:** the four kernel files are re-audited, with 89 lines: 15 describe the new application
  paths, the rest are "lines move".
- **Tests:** where they live differs from §6.
  - The JS-vs-native cases are `test/elm-conformance/src/DirectCallKernelsTest.elm`. That suite's
    CHECK lines are recorded from the JavaScript backend, and it runs on both the native and the JS
    runner. It covers every kind, captures, partial application and curried stages (the fallback),
    17 captures (the fallback), stability, `-0.0`/`0.0`, a NaN agreement check, and the JSON
    list/array/dict/andThen/map5/failure/nested cases.
  - The GC case is `test/stress-elm/src/DirectCallKernels.elm`: every converted kernel with a
    callback that allocates per call, run by the stress gate under
    `heap-config-gc-pressure.json` (466 minors in a targeted run).
  - `test/elm-core` cannot set a heap config, so it is not used.
  - The `DirectCall` paths are off in `ECO_HEAP_VALIDATE` builds (`ok()` is false), so the
    heap-validate gate checks only the fallbacks.

### Measurements (2026-11-30/12-01)

- **Protocol:**
  - Full `examples/benchmarks` run (`run.mjs`, 3 warm-up + 11 timed runs per process) before and
    after: `local-dev/pre-direct-call-bench.json` and `local-dev/post-direct-call-bench.json`. The
    post file is the final code, with E reworked and G reverted; the first after-run is kept in
    `local-dev/direct-call/post-first-run-withG.json`.
  - One cold self-compile per arm (`benchmarks/fe-opt-loop.md` Phase 2, C++-only step): one compiler
    MLIR, `ecoDC.mlir`, lowered against the old runtime (`eco-optDCB`) and the new one
    (`eco-optDCA`). Logs are in `local-dev/direct-call/runs/`.

Native medians, ms (eco-native column):

| Workload | Before | After | Change |
|---|---|---|---|
| `sort` (`List.sort` = `sortBy identity`) | 290 | 92 | −68 % |
| `shuffle-sort` | 159 | 96 | −40 % |
| `kernel-callbacks` | 122 | 55 | −55 % |
| `string-callbacks` | 162 | 136 | −16 % |
| `dc-string-map-filter` (A) | 143 | 68 | −52 % |
| `dc-array-map-int` / `-float` / `-boxed` (B) | 78 / 80 / 112 | 64 / 69 / 83 | −18 / −14 / −26 % |
| `dc-sortwith` (C) | 169 | 123 | −27 % |
| `dc-sortby-int` / `-float` (D1+D2) | 141 / 137 | 76 / 79 | −46 / −42 % |
| `dc-sortby-string` (D1; boxed keys) | 146 | 144 | −1 % |
| `dc-list-mapn` / `-float` (E) | 124 / 108 | 104 / 89 | −16 / −18 % |
| `dc-regex-replace` (F, not built) | 414 | 415 | 0 % |
| `dc-json-list-map5` / `-array-dict` (G, reverted) | 786 / 305 | 767 / 310 | noise |

- **The other 126 workloads:** median change 0.0 %, 116 of them within ±5 %. The outliers are
  `nbody` +18 % (33 → 39 ms), `sudoku` −18 %, `string-search-contains-flat` −8 % and
  `string-html-scan` +7 %. Interleaved re-runs of the before and after binaries show the same kind
  of shift on workloads that call none of these kernels (`fib` −14 %), so these are code layout, not
  the change.
- **JS:** unchanged, since the change is C++ only.
- **Self-compile (cold, wall):** before 62.35 s; after 62.40 s with the first build and 63.14 s with
  the final one; same-session controls of the before compiler 62.08 s and 62.82 s. Flat, and the
  output MLIR is byte-identical. The compiler's own kernel use (sortBy and the like on small
  collections) does not show at this scale.


Full gate, 2026-12-01, green: `full` (conformance 37/37), elm-tests 22,249/0, bootstrap, AOT 280/0,
kernel overrides 31/0, GC-pressure stress 115/0; heap-validate unit 3,207/0, E2E 3,207/0, stress
115/0 (the six `[heap-validate]` lines are the negative-control unit tests, as in earlier gates).
