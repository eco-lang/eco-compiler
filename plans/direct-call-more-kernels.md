---
status: not-started
updated: 2026-11-30
---

# Use `DirectCall` in more callback kernels

PR #22 (eco-lang/eco-compiler, commit "Call fold steps through DirectCall in String and Array
folds") added `Elm::DirectCall` (`elm-kernel-cpp/src/DirectCall.hpp`) and used it in
`String.foldl`/`foldr` and `JsArray.foldl`/`foldr`. It measured 31 → 4 ms for `String.foldl` and
35 → 6 ms for `Array.foldl` over 1M elements with an Int accumulator. This plan applies it to the
other kernels that call **one closure many times within a single kernel call**.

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

**Not candidates** (one call per kernel invocation, or a different closure each call):
`Parser.isSubChar` (`parser/ParserExports.cpp:162`; elm/parser loops in Elm), `Json.addEntry`
(`json/JsonExports.cpp:2556`; called per element from an Elm fold), `Bytes.decode`,
`TaskEffectManager`, `Scheduler`, `VirtualDom` `applyNow`, the HTTP and Time effect managers.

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

## 4. Shared groundwork (W0)

- Fix `DirectCall.hpp`'s header comment (it names `List.map`/`List.foldl`).
- Add, if two or more packages need them, small helpers to `DirectCall.hpp`:
  `bool argsFit(std::initializer_list<uint32_t> kinds)`, and a `convertArg(word, haveKind,
  wantKind)` that boxes or unboxes. These only refactor what B and E would otherwise duplicate.
- A benchmark program, `test/stress-elm` style, or a standalone Elm `main` under the scratch
  area (whichever the earlier PR's numbers came from; ask the PR author if unknown). One case
  per candidate, 1M elements, with closures of each kind (Int, Float, Char, boxed accumulator/
  result), run natively in the `build` preset (asserts on, no validation) and recorded before
  any package lands.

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

Every test runs under both the native and the JS runner (`-- CHECK:` lines), so native results are
compared with elm/core's.

## 7. Out of scope / follow-ups

- A native `chompWhile`/`chompUntil` kernel for elm/parser (the one-closure-per-kernel-call case
  of §2). This is a bigger change, since it adds a kernel to elm/parser's surface, so it gets its
  own plan if the parser benchmark shows `isSubChar` call overhead is significant.
- Teaching `DirectCall` to handle unsaturated multi-stage closures by pre-applying the earlier stages
  once. Do it only if the tests in §6 show partially applied comparators are common in real code.
- Float arguments on the `sat` path (needs the FP-register calling convention; `DirectCall` uses
  only integer registers today).

## 8. Results

(Baseline from W0 and after-numbers per package, filled in as they land.)
