---
status: partial
updated: 2026-12-04
remaining: "P2.4 (the unknown-callback guard hoisted to loop entry) not built, by the decision in §Implementation (full gate and heap-validate GREEN 2026-12-04, /tmp/gate-span05)."
---

# eco.span 03: JsArray on spans, and the callback tiers

**Outline.** Series: `plans/eco-span-*.md`. Design: `design_docs/span-fusion.md` §3.2–§3.8 and §7
(this plan amends §3.6, §3.8 option D and §7; see §Design amendments). Depends on plan 01 (span core,
`EcoSpanOps.td`, `SpanToLLVM`) and plan 02 (Int, Float and Char always unboxed in JsArray slots and
closures; closure-result conversion removed, P7). Reviewed adversarially against the code on 2026-12-03
(§Review log); file:line references were checked that day and may drift.

## Goal

Replace the five JsArray kernels that call back into Elm with span templates that compiled code
expands inline, and land the pieces plans 04 and 05 reuse:
- **spans over 8-byte `ElmArray` slots** of each element kind (`int`, `float`, `char`, `boxed`), including
  **boxed reads**: an element that is a GC pointer, read as `!eco.value`;
- **the array builder**: an `ElmArray` filled by compiled code, possibly across collections;
- **the callback description** and its tiers: one known lambda, one known global, unknown.

JsArray goes first because it has one layout (`ElmArray`, live range `[0, length)`) and an element kind
fixed by the Elm type (HEAP_046 JsArray clause, plan 02 G1).

**Expectations.** Every JsArray in `Array.elm` holds at most 32 elements (`branchFactor = 32`), so a
template loop runs at most 32 iterations and is entered once per tree node or leaf. The wins are the
per-element call cost (no `eco_apply_closure_eval`, no kernel boundary, no `DirectCall` setup per
node) and inlining of small callbacks; vectorization gains are capped by the trip count.

## Scope

**In — the five kernels** (`elm-kernel-cpp/src/core/JsArrayExports.cpp`), with their typed variants
(`KernelAbi.elm:345-360`):

| Kernel | C++ signature | Callback | Order |
|---|---|---|---|
| `map` (+ `map_{Int,Float,Char}`) | `(closure, array)` | `a -> b` | first to last |
| `indexedMap` (+ `_Int`, `_Int_{Int,Float,Char}`) | `(closure, offset, array)` | `Int -> a -> b` | first to last, index `offset + i` |
| `initialize` (+ `_Int`, `_Int_{Int,Float,Char}`) | `(size, offset, closure)` | `Int -> a` | first to last, argument `offset + i` |
| `foldl` | `(closure, acc, array)` | `a -> b -> b` | first to last |
| `foldr` | `(closure, acc, array)` | `a -> b -> b` | last to first |

The orders were checked against the C++ (`foldImpl`, `JsArrayExports.cpp:701`) and the Elm JS kernel
(`elm/core/1.0.5/src/Elm/Kernel/JsArray.js`), so no `Debug`-freedom licence is needed: each template
applies the callback in the kernel's order.

**Out:**
- `initializeFromList`: it takes no callback (`(max, list)`, `JsArrayExports.cpp:649`) and walks a list,
  returning `(array, rest)`; it needs the list/chunk family. Moved to plan 05.
- multi-member entry dispatch (a complete `LSet` of two or more members) and MLIR-level inlining: after
  plan 05, each measured first. Until then those sets, and `LVar`, take the unknown tier.
- a constructor callback as an inline `eco.construct.*` op: a constructor stays a call to its spec
  function (today's `CalleeSpec` emission). It allocates, so it is a GC point either way.
- `unsafeInsert`, `removeIndex`, and re-expressing `eco.array.*` (`get`, `set`, `push`, `slice`,
  `append_n`, `length`, `empty`, `singleton`) on spans.
- JsArray kernels used as function values: the C++ exports stay (`design_docs/kernel-retirement-survey.md`,
  "Function values").

## Decisions

- **D1. Array cursors are indices, not pointers.** A `!eco.span.cursor<int|float|char|boxed>` over the
  `array` family lowers to the LLVM struct `{i64 pos, i64 end}`. Every element access takes the array
  value as an operand and addresses `elements[pos]` through the existing forward-checked path
  (`emitInlineFieldPtr`: `__eco_resolve_fwd` marker + GEP in `ptr addrspace(1)`, as
  `ArrayGetOpLowering`, `EcoToLLVMHeap.cpp:1390`, does). Consequences:
  - HEAP_030 (forward check) and REP_LLVM_001 (no `ptr<1>`→integer crossings) hold with no amendment.
  - RS4GC relocates the array value at each statepoint; the cursor holds no pointer, so `SpanGCSafety`
    inserts no `cursor_offsets`/`cursor_rebase` for array cursors and there is nothing to fold away.
    This replaces design §3.8 option D's "plain-arithmetic rebuild" for arrays.
  - The u8 Bytes cursor (`{ptr, ptr}` raw) is unchanged.
  - Risk: the per-access resolve diamond. Forwards occur only during test-only old-gen compaction
    (HEAP_030 text), so the forward arm is never taken in production, but LLVM may not hoist the header
    load out of the loop. P3's fixture measures this; §P3.6 says what to do if it blocks vectorization.
- **D2. Boxed builders keep `length` current.** The collector traces a boxed array's `elements[0, length)`
  only (`HeapChildWalk.hpp:133-139`; slots past `length` are uninitialized). So `eco.span.write` into a
  `boxed` array cursor stores the element and then `length = pos + 1`, as the C++ `arrayPushKind` does
  (`HeapHelpers.hpp:1789-1803`). For `int`, `float` and `char` the collector reads no slot, and
  `eco.span.finish` sets `length` once.
- **D3. The callee comes from a new AbiCloning stamp on the callback argument.** `MapTemplate.derive`
  reads the `fastEvaluator` stamp AbiCloning leaves on the `f x` call inside a `List.map` body
  (`findCallbackStamp`, `MapTemplate.elm:798-850`). A callback passed to a kernel is never applied in
  Elm, so no such call exists. AbiCloning gains a second product: for a saturated call of one of the
  five kernels, the function-typed argument whose outer arrow is a singleton `LSet [m]` is resolved by
  the same layout-group and fingerprint rules as a singleton call site, with the kernel's application
  arity (1 for `map`/`initialize`, 2 for `indexedMap`/`foldl`/`foldr`), and recorded in a new
  `CallInfo.callbackStamp`. The rules that make the pass decline (blocked members, `Char` captures,
  fingerprint mismatch including `printType`) apply unchanged.
- **D4. The unknown tier starts as today's guarded call, then hoists the guard.** Compiled generic calls
  already emit a `__eco_sat_begin/_end` bracket per call, expanded into "if `sat[N]` applies, call it
  directly, else the argument-array path" (`EcoToLLVMClosures.cpp`, `emitSatBegin`,
  `expandSatMarkers`). The template's first unknown tier emits that call inside the loop (correct, no
  new runtime). §P2.4 then hoists the guard to loop entry (two loop copies). `sat[N]` entries exist only
  for signatures some site registers (`SatSiteSig`), so the template registers its own.
- **D5. A new pass, `EcoSpanTemplate`, expands the templates.** `EcoListTemplate` is gated on
  `eco.list_chunks` (`EcoListTemplate.cpp:27-30, 405`); JsArray templates must not depend on that
  setting. The new pass runs immediately after `EcoListTemplate` in `buildEcoToOptPipeline`
  (`EcoPipeline.cpp:135`), so before `EcoMarkGCLeafCalls`, `EcoGCPrepare` and `SpanToLLVM`.

> **Since plans/eco-span-06 (2026-12-04)** the callback's callee is resolved by one resolver for every
> template family and for ordinary call sites: kernels (forwarders), accessors, partial applications and
> Char captures are named too. See that plan and design_docs/span-fusion.md §3.6a.

## Phases

### PB. Benchmark workloads (first, before any other change)

The existing suite measures the templates well only for `Array.initialize`/`map`/`indexedMap` over
capture-free lambdas (`dc-array-map-int`, `-float`, `-boxed`). `kernel-callbacks`, `matmul` and
`array-build` dilute them with other work, and `nsieve`/`floyd-warshall` reach a kernel only in setup.
Nothing measures `foldr`/`toList` or `foldl` as the main work, `Array Char`, boxed reads without
per-element allocation, a global function as the callback, the unknown tier, or `Kv.map`/`Kv.foldl`.
These workloads fill those gaps; they land and are baselined before P0 so the baseline is the kernels.

1. **`examples/benchmarks/src/ArrayCallbacks.elm`** (portable: `elm/core` only, so it also runs on the
   official compiler's JavaScript). One exposed `bench…: Int -> Bool` per workload; each builds its input
   once with `Array.initialize`/`Array.fromList` outside the measured passes only where unavoidable, does
   its passes, and checks its result exactly by a closed form or an independent `List` recount, as the
   README's "How results are checked" requires. Workloads (name: work → tier/kind exercised):
   - `array-foldr-int`: `Array.foldr (+)` and `List.sum (Array.toList arr)` over `size` Ints, several
     passes → `foldr`, int, direct lambda / direct spec (`(+)`).
   - `array-foldl-float`: `Array.foldl (\x acc -> acc + x * 0.5)` over `size` Floats, several passes →
     `foldl`, float accumulator.
   - `array-foldl-boxed-acc`: `Array.foldl (\x acc -> { acc | n = acc.n + x, m = max acc.m x })` over Ints
     → `foldl` with a boxed (record) accumulator, allocating per element.
   - `array-map-string`: `Array.map String.length` over `size` short strings (built once) and a sum →
     boxed reads with no allocation in the callback, the direct-spec tier (a global function).
   - `array-map-char`: an `Array Char` from `String.toList`, `Array.map Char.toUpper` then
     `Array.foldl` counting → char kind in and out.
   - `array-map-captured`: `Array.map (\x -> x * k + j)` and `Array.indexedMap (\i x -> x + i * k)` with
     `k`, `j` from the size → direct lambda with captures (`$cap` clone).
   - `array-map-unknown`: the callback is picked per pass from a list of three functions
     (`List.foldl (\f acc -> Array.map f acc) arr fs`, with `fs` built so LSS cannot name one member) →
     the generic tier, and later P2.4's hoisted check.
   Register them in `portableWorkloads` in `src/Bench.elm` (`Workload name about bench size nativeSize
   Nothing`) and import the module.
2. **`kv-map-fold`** (eco-only, `Kv` is in `eco/system`): in `examples/benchmarks/src/KvOps.elm` (or a new
   `KvCallbacks.elm`), build a `Kv Int Int` of `size` entries once, then several passes of `Kv.map` and
   `Kv.foldl` (HAMT branches of ≤ 32 slots → `JsArray.map`/`foldl` with a local closure); check the sum
   by closed form. Register in `ecoOnlyWorkloads`.
3. **Sizes.** Native size so each takes 100–200 ms on eco native (`./bench --native-sizes`, README); the
   JavaScript size so each takes ≥ 200 ms on the official compiler's JavaScript (portable ones only).
   Keep each native size well inside a GC step (README, "time in steps").
4. **Check** each against the official compiler on node at its JavaScript size (`node run.mjs <names>`
   without `--skip-elm`) and on eco native at its native size; all self-checks must pass on both.
5. **Baseline.** Before P0, record a suite run and a self-build per `local-dev/bench-history/` (label
   `span03-baseline`), and a 15-run focus run of the template workloads:
   `node run.mjs array-foldr-int array-foldl-float array-foldl-boxed-acc array-map-string array-map-char
   array-map-captured array-map-unknown kv-map-fold dc-array-map-int dc-array-map-float dc-array-map-boxed
   kernel-callbacks matmul array-build --skip-elm --skip-js --warmup 2 --runs 15`. Keep the output with
   the bench-history run.

**PB done (2026-12-03).** `examples/benchmarks/src/ArrayCallbacks.elm` (seven portable workloads, also in
`elm/ElmBench.elm`), `kv-map-fold` in `KvOps.elm` (eco-only), README updated. Every self-check passes on
eco native and on the official compiler's JavaScript. Sizes (JavaScript / native): array-foldr-int
400,000 / 800,000; array-foldl-float 3,500,000 / 2,200,000; array-foldl-boxed-acc 1,500,000 /
2,000,000; array-map-string 1,000,000 / 900,000; array-map-char 800,000 / 900,000; array-map-captured
800,000 / 600,000; array-map-unknown 1,000,000 / 700,000; kv-map-fold 170,000 (eco only).

**Baseline** (plan 02 + P7 in the tree, no plan-03 code):
- suite `20261203-120047-span03-baseline` (162 workloads; the 154 shared with
  `20261203-011945-span02-canonical-kinds2` are flat, median 0.0 %);
- self-build `span03-baseline`: median 61.09 s, fixed point;
- 15-run focus run, `suite/devbox-xeon6/20261203-120047-span03-baseline-focus15.txt` (eco native, ms):

  | Workload | ms | Workload | ms |
  |---|---|---|---|
  | array-foldr-int | 145 | dc-array-map-int | 95 |
  | array-foldl-float | 143 | dc-array-map-float | 170 |
  | array-foldl-boxed-acc | 143 | dc-array-map-boxed | 124 |
  | array-map-string | 156 | kernel-callbacks | 150 |
  | array-map-char | 144 | matmul | 148 |
  | array-map-captured | 149 | array-build | 172 |
  | array-map-unknown | 150 | | |
  | kv-map-fold | 143 | | |

### P0. Tests first

1. `test/elm-conformance/src/ArrayCallbackOrderTest.elm`: `Array.map`, `Array.indexedMap`,
   `Array.initialize`, `Array.foldl`, `Array.foldr` with a `Debug.log` callback over arrays of 3 and of
   40 elements (two leaves plus tail), and `Array.toList` (which is `foldr`). Record from node
   (`node test/scripts/run-js-e2e.js --project elm-conformance --record ArrayCallbackOrderTest`); use
   `CHECK:` in order where the native scheduler cannot reorder (pure code, so all are ordered).
2. `test/elm-conformance/src/ArrayTemplateKindsTest.elm`: each of the five over `Array Int`,
   `Array Float`, `Array Char`, `Array String` and `Array (Maybe Int)`, with results of each kind,
   including kind-changing maps (`Int -> Float`, `Int -> String`, `String -> Int`), sizes 0, 1, 32, 33
   and 1000. Record from node.
3. `test/eco-system/src/ArrayBoxedGcTest.elm` (stress-capable): `Array.map (\s -> s ++ "!")` and
   `Array.indexedMap (\i s -> String.fromInt i ++ s)` over 100k strings, with a checksum. It must
   allocate in every callback, so minor GCs fall between boxed writes (D2).
4. All pass before any change (they exercise the kernels). Keep them unchanged through the plan.

### P1. Array spans and the builder (runtime/src/codegen)

1. **ODS** (`EcoSpanOps.td`):
   - `eco.span.read`: result type follows the cursor element: `i64` (`int`, `u8`), `f64` (`float`),
     `i32` (`char`), `!eco.value` (`boxed`). For the `array` family it takes the array value:
     `eco.span.read array %arr, %c : (!eco.value, !eco.span.cursor<e>) -> (T, !eco.span.cursor<e>)`.
     The u8/bytes form keeps its current syntax.
   - New `eco.span.load array %arr, %c, %i : … -> T`: the element at `pos + %i` (`%i : i64`), no
     advance. Its only consumer in this plan is `foldr` (descending `%i`).
   - `eco.span.write array %buf, %c, %v`: `%v` of the type above; returns the advanced cursor.
   - `eco.span.alloc array %n` and `eco.span.finish %buf, %c` accept the `array` family and the four
     non-u8 element kinds.
   - `eco.span.cursor array %v` and `eco.span.length array %v` accept `array`.
   - No `eco.span.view` op: the kind is static (design §3.2), the range is `[0, length)`.
2. **Verifiers** (`EcoOps.cpp:1779-1858`): allow (`array`, `int|float|char|boxed`) besides (`bytes`,
   `u8`); reject every other pairing (`string`, `chunk`, `u16` stay rejected until plans 04/05). Check
   the value types against the element kind.
3. **Type conversion**: both converters, `SpanTypeConverter` (`SpanToLLVM.cpp:79-95`) and the one in
   `EcoToLLVMRuntime.cpp:90`, map an array-family cursor to `{i64, i64}`; drop the u8-only asserts.
4. **Lowering** (`SpanToLLVM.cpp`):
   - `cursor array %v` → `{0, length}` (length via the existing `eco.array.length` lowering path).
   - `read`/`load` → `emitInlineFieldPtr(%arr, ArrayElementsOffset + 8*idx)`; then a typed load:
     `i64`, `f64`, the low 32 bits for `char`, and for `boxed` the slot word through
     `heapLoadI64ToValue` (`EcoToLLVMInternal.h:215`).
   - `write` → the same address on `%buf`; store the raw value (a `char` zero-extended, a boxed value
     through the existing store helper); for `boxed` then store `length = pos + 1` (D2).
   - `alloc array %n` → the runtime allocator call `eco.array` uses for an array of capacity `%n` and kind
     `k` (`header.unboxed = k`, `length = 0`); a GC point. `%n = 0` returns the empty array and the loop
     does not run.
   - `finish` → for `int|float|char`, store `length = end`; for `boxed`, nothing (already current).
5. **Builder marking**: `SpanGCSafety` already finds allocs written across a GC point and sets
   `eco.builder` (SPAN_002). For array allocs that lowers to new runtime exports
   `eco_array_builder_begin(HPtr)` / `eco_array_builder_end(HPtr)` (`RuntimeExports.cpp`, declared in
   `RuntimeExports.h`, registered in `RuntimeSymbols.cpp`), wrapping `mark_as_builder`/`clear_builder`
   (`HeapHelpers.hpp:1636-1650`). `mark_as_builder` requires a young object; the array was just
   allocated, and a capacity above the nursery's large-object threshold cannot occur (≤ 32 elements in
   `Array.elm`; assert `%n <= 4096` in validate builds and fall back to the kernel call in expansion
   when `%n` is not statically ≤ 32 — `initialize` with a user size is the case; see P3.3).
6. **GC safety**: `SpanGCSafety` skips array cursors (they hold no pointer). It must still treat a
   callback call as a GC point for builder marking. Its `verify` keeps checking u8 cursors.
7. **Validate-build kind check**: at `cursor array %v`, when `length > 0`, call the existing
   `eco_array_check_kind(%v, k)` (`RuntimeExports.h:937`) under `ECO_HEAP_VALIDATE` (an empty array is
   kind 0 whatever its type, HEAP_046).
8. **Fixtures** (`test/span-codegen/`, `// RUN: %ecoc %s -emit=… | %FileCheck`): cursor/read/write/
   finish for each kind; `load` descending; a boxed builder with an allocating call between writes,
   run under `ECO_HEAP_VALIDATE` with a forced minor GC (`eco_gc_request_minor` or the test hook the
   P1 census used), checking every element survives; verifier rejections.

### P2. The callback description and its tiers

1. **ODS: one template op.** `eco.array.template` in `Ops.td` beside `eco.list.map` (`Ops.td:795`):
   - `kind`: enum `map | indexed_map | initialize | foldl | foldr`;
   - operands: `closure : !eco.value`; then by kind `array`, `offset : i64`, `size : i64`, `acc`;
     `captures : Variadic<AnyType>` (projected at emission, as `eco.list.map` does,
     `Functions.elm:902-1030`);
   - attributes: `elem_kind`, `result_kind` (the element kinds in and out, 0–3), `acc_kind` for folds,
     optional `callee : FlatSymbolRefAttr`, optional `callee_is_spec : UnitAttr`;
   - result: the new array, or the accumulator.
   - Verifier: operand set matches `kind`; `acc` type matches `acc_kind`; `captures` empty unless `callee`.
2. **Mono: `CallInfo.callbackStamp`** (`IR/Mono.elm`, `CallInfo`): `Maybe { lambdaId : LambdaId,
   captureAbi : CaptureABI, spec : Maybe SpecId }`; default `Nothing`; ignored by every existing reader.
   Add it to AbiCloning's `fpCallInfo` (it changes code) and to `Mono.defaultCallInfo`.
3. **AbiCloning: stamp kernel callback arguments** (D3). In the second half (the site walk), for a
   `MonoCall` whose callee is one of the five kernels — a `MonoVarGlobal` of home `Elm.JsArray`
   (aliases) or a `MonoVarKernel` of home `JsArray`, saturated — take the closure argument:
   - its type's outer arrow is `LSet [m]` with an instance group matched at the kernel's application
     arity → `callbackStamp = Just { lambdaId = rep, captureAbi, spec = Nothing }`;
   - no instance, but `lssMemberOrigins` names a global whose one specialization matches → `spec =
     Just specId` (as the existing origin path stamps a partial application of a global);
   - otherwise `Nothing`.
   Count the outcomes in `AbiCloningStats` (`callbackStamped`, `callbackSpec`, `callbackDeclined`).
   Unit tests in `compiler/tests/Compiler/MonoOpt/AbiCloningCallbackTest.elm` mirroring
   `AbiCloningFenceTest`: stamped, declined on fingerprint mismatch, declined on `Char` capture.
4. **The unknown tier, hoisted** (D4). After P3 works with the per-call guarded form, add to the
   expansion: at loop entry read `closure->evaluator` once and test what `DirectCall`'s constructor tests
   (`DirectCall.hpp:41-74`): `max_values - n_values == N`, `max_values <= SAT_MAX_ARITY`,
   `stage_arity == max_values`, `sat[N] != null`. If it holds, run a loop copy that calls `sat[N]`
   directly with `(closure, args…)` in the callback's Elm kinds, passing the current closure value each
   iteration (RS4GC relocates it; `EvaluatorDesc` is a constant global, never moved). Otherwise run the
   per-call generic copy. Register the `(N, arg kinds, result kind)` signature with `SatSiteSig` so the
   entries exist. No kind is read and nothing is boxed (REP_CLOSURE_003); a validate build asserts the
   closure's slot kinds and result kind once at entry and aborts via `canonicalKindDefect` otherwise.
   Arity is not fixed by the type (a PAP or a curried lambda is legal), which is why the generic copy
   stays.

### P3. The JsArray templates

1. **Recognize the calls** (`GenerateMlir/Expr.elm`): at `admittedIntrinsic` / 
   `generateSaturatedCallPlain`, a saturated call of one of the five kernels in either form (the
   `Elm.JsArray` alias via `coreIntrinsicHome`, `Expr.elm:1415, 3877`, or `MonoVarKernel`,
   `Expr.elm:4018`) becomes `eco.array.template`. Element and result kinds come from the call's mono
   types, as `KernelAbi.callInstanceResultType` (`KernelAbi.elm:461`) derives them today. The callee
   comes from `callbackStamp`: `lambdaId` → its symbol (the `$cap` clone when it has captures, else the
   plain name, `Lambdas.elm:14-18`) with captures projected from the closure once; `spec` → the spec
   function symbol with `callee_is_spec`; `Nothing` → no `callee`. Behind `Config.list`-independent
   flag `arrayTemplates` (default on after P3.7), read via `eco-config.json`.
2. **`EcoSpanTemplate` pass** (`runtime/src/codegen/Passes/EcoSpanTemplate.cpp`, registered in
   `EcoPipeline.cpp` after `EcoListTemplate`, D5). Expansion per kind, with `scf.for`:
   - `map`: `n = length`; `(out, w) = alloc array n`; loop `i`: `x = read`; `y = call(x)`; `w = write`;
     `finish out, w`.
   - `indexed_map`: as `map`, calling with `(offset + i, x)`.
   - `initialize`: `alloc array size`; loop `i < size`: `y = call(offset + i)`; write; finish.
   - `foldl`: loop forward, `acc = call(x, acc)`; result `acc`.
   - `foldr`: loop `i` from `n-1` down to 0 with `x = load i`; `acc = call(x, acc)`.
   - **Call form by tier:** `callee` set → `eco.call @callee(captures…, args…)` direct; else the generic
     `eco.call` on `closure` (P2.4 later hoists it).
3. **Sizes.** `map`, `indexedMap`, the folds: `length` of the input (≤ 32 from `Array.elm`, but any size
   is correct; D2 holds at any size). `initialize`: `size` is a run-time value (`Array.initialize n f`
   builds leaves of ≤ 32, but direct `Elm.JsArray.initialize` calls with large sizes are possible);
   allocation of a large array as a builder is fine only if the allocator returns a young object, so
   for `size > 4096` the expansion emits a fallback branch to the kernel call. Pin with a fixture.
4. **Folds' accumulator** is carried in its own kind (`acc_kind`): raw for Int, Float, Char.
5. **Census.** `EcoSpanTemplate` reports per kind and tier (`ECO_SPAN_TEMPLATE_REPORT=1` to stderr):
   direct lambda, direct spec, generic; fallbacks taken.
6. **Fold and vectorization fixture.** Add an `ecoc` option to dump LLVM IR after the -O2 pipeline
   (`-emit=llvm-opt`, `ecoc.cpp:7-25` today dumps right after RS4GC) and to pass
   `-pass-remarks=loop-vectorize`. Fixture `test/span-codegen/array_map_int_fold.mlir`:
   `Array.map (\x -> x * 2 + 1)` over `Array Int` (a capture-free lambda: no `$cap` clone, so it is
   inlined only after RS4GC under CGEN_072(d)); after -O2 the loop has no statepoint and no call. A
   second fixture with an allocating callback keeps the statepoint. Record whether the resolve diamond
   stayed in the loop (D1 risk) and whether the vectorizer fired.
7. **If the resolve diamond blocks the fold**: resolve once at loop entry and after each statepoint
   instead of per access. That needs an `eco.span.resolve` internal op the expansion emits, `read`/
   `load`/`write` variants that take the resolved base, and a HEAP_030 amendment (forwards only arise
   inside a collection, so a value resolved after the last statepoint stays resolved). Do it only on
   the fixture's evidence; record the decision here.
8. **Turn on** `arrayTemplates` by default once P0's tests pass with it on.

### P4. GC-freedom census (measurement only)

Design §3.8 decisions 2–3.
1. A module pass `EcoEarlyGcFreeCensus` (`ECO_GCFREE_CENSUS=1`), run immediately before `EcoSpanTemplate`,
   classifying each `func.func` as GC-free from eco ops: allocating ops (`eco.construct.*`, `eco.box`,
   `eco.papCreate`, `eco.papExtend`, `eco.span.alloc`, string/list ops that allocate) and calls to
   anything not proven GC-free are GC points; kernel calls use the `eco.gc_leaf` kernel facts. Share only
   the callee-to-caller fixpoint with `EcoGcFreePropagation` (factor it into a helper); the per-op table
   is new.
2. Report, for the self-compile and the E2E corpus, against the late `gc-leaf-function` stamps: functions
   both mark; early-only (each is a soundness bug in the early table — fix the table); late-only, split
   by cause (capacity-covered, indirect call, other).
3. Record the numbers and the decision on building option A here. Build A only if a template decision
   needs an expansion-time verdict (design §5.1 bodies, §3.8 option E, dropping builder begin/end).
4. Retire `MapTemplate.allocationFree` and its `allocFreeCallbacks` count (`MapTemplate.elm:103-140,
   1447`) and their tests/report lines.

### P5. Licences, invariants and docs

1. **Keep** the kernel facts (`Compiler.IR.Kernel.Facts`: `callsBack`, borrowed params,
   `resultAliases`) and the `TypeFaithful` LSS rows (`KernelSetFacts.elm:874-949`, LSS_022): LSS runs
   before code generation, and without them LSS_004 poisons the callback arrow to `LTop` and every
   template takes the generic tier. Note in the licence table's docs that the audit (apply once per
   element in order, no retention) now binds the template expansion too. Refresh the stale evidence line
   numbers (`map` cites `:463`, the code is at `:655`). The licence-manifest canary hashes C++ only and is
   unaffected unless the C++ kernels change.
2. **Invariants** (`design_docs/invariants.csv`): amend SPAN_001 (verifier: `array` × four kinds),
   SPAN_002 (array builder helpers), SPAN_003 (`finish` for arrays and the D2 length rule), BFOPS_025
   (second converter), BFOPS_039 (builder wording), HEAP_046 (JsArray clause: templates as well as typed
   variants), HEAP_BUILDER_003 (compiled code clears the bit). Add SPAN_0xx rows for D1 (index cursors,
   forward-checked access), D2, D3 (`callbackStamp` trust and its decline rules) and the tier selection.
   Amend HEAP_030 only if P3.7 was done.
3. **Docs**: `design_docs/theory/compiler/lambda-set-specialization.md` (the new `callbackStamp` consumer
   of singleton sets).

## Design amendments (`design_docs/span-fusion.md`)

- §3.6: a capture-free lambda has no `$cap` clone and is inlined only after RS4GC (CGEN_072(d)), not by
  the pre-RS4GC `$cap` prepass (`EcoBackend.cpp:4057-4100`); the constructor tier is a call to the
  constructor's spec; complete multi-member sets and `LVar` take the unknown tier until dispatch lands.
- §3.8 option D: for arrays the cursor is an index (D1); there is no rebuild to fold.
- §7: `EcoGCLivenessAudit` checks no liveness (it reports surviving `eco.cse_safe` under
  `ECO_LOWERING_VALIDATION`); the guards are `SpanGCSafety::verify` and EcoPtrIntVerify.
- §3.4: `finish` sets `ElmArray.length` only for unboxed kinds (D2).

## Tests and measurement

- P0's three tests, unchanged, plus the existing Array E2E tests.
- `test/eco-mlir/src/ArrayTemplateTiersTest.elm`: `CHECK-MLIR` pins `eco.array.template` with a
  `callee` for a known lambda (`Array.map (\x -> x + k)`), `callee_is_spec` for a global
  (`Array.map String.length`), none for an unknown closure (a function from a record field), and
  `CHECK-MLIR-NOT: Elm_Kernel_JsArray_map` in that module.
- span-codegen fixtures (P1.8, P3.3, P3.6); AbiCloning unit tests (P2.3).
- **Benchmarks** (`examples/benchmarks`, workload names), baselined in PB before any change:
  - the PB workloads: `array-foldr-int`, `array-foldl-float`, `array-foldl-boxed-acc`,
    `array-map-string`, `array-map-char`, `array-map-captured`, `array-map-unknown`, `kv-map-fold`;
  - existing, direct: `dc-array-map-int`, `dc-array-map-float`, `dc-array-map-boxed`;
  - existing, diluted: `kernel-callbacks`, `matmul` (captured lambdas; `dot`'s `Array.get` dominates),
    `array-build` (`toList` = `foldr`; push/slice/append dominate);
  - controls, kernel only in setup: `nsieve` (`Array.repeat`), `floyd-warshall`.
  Re-run PB's 15-run focus command after P3 and after P2.4, and a suite run and a self-build per
  `local-dev/bench-history/` at the end. Report per tier with P3.5's census counts.
- **Gates**: the full gate and the heap-validate gate at the end, when the user says to run them.

## Risks

- **The resolve diamond stays in the loop** and blocks vectorization (D1). P3.6 measures; P3.7 is the
  fix.
- **Boxed writes across GC** (D2): the P0 GC test and the P1.8 fixture are the guards; the validate gate
  traces every array.
- **A wrong callback stamp is a silent miscompile** (D3): the stamp reuses AbiCloning's decline rules,
  and plan 02 P7's `printType` fix is in the fingerprint.
- **Tier coverage.** `Array.elm`'s callbacks are mostly local closures (`helper` in `map`/`foldl`, which
  allocates a `SubTree`), so many sites may come out generic. P3.5's census decides how much P2.4 is
  worth.

## Done when

- Every saturated call of the five kernels is an `eco.array.template` (census: zero kernel calls at those
  sites); remaining references to them are function values only, counted.
- P0's tests pass with `arrayTemplates` on; the tiers are pinned by `ArrayTemplateTiersTest`.
- The P3.6 fixture result and the P4 census are recorded here with their decisions.
- The PB workloads exist and were baselined before P0; the benchmarks are recorded against that
  baseline; the gates are green when run.

## Implementation (2026-12-03)

**P0.** `test/elm-conformance/src/ArrayCallbackOrderTest.elm` (callback order, with `CHECK-NEXT` runs so the
native harness checks the order too), `ArrayTemplateKindsTest.elm` and `ArrayBoxedGcTest.elm`, all recorded from
node. The GC test went to elm-conformance, not eco-system: it is pure Elm. All passed on the kernels first.

**P1** (deviations marked).
- `eco.span.cursor`, `length`, `alloc` and `finish` accept the `array` family; the cursor is `{i64, i64}` (D1).
- **Deviation:** element access is two new indexed ops, `eco.span.load array %arr, %c, %i` and
  `eco.span.store array %buf, %c, %i, %v`, instead of an advancing `read`/`write` plus `load`: every template
  loop is an indexed `scf.for`, and foldr's descending index needs random access anyway.
- **Deviation:** no size fallback. The C++ kernels allocate their result with `allocArrayBuilder` at any size, so
  `eco_array_builder_alloc` does too; an array alloc is always a builder (`eco_array_builder_finish` clears it), so
  SpanGCSafety's builder analysis is not used for arrays.
- `SpanGCSafety` skips index cursors; both cursor type converters know `{i64, i64}`; the validate kind check is
  `eco_array_check_kind` at `eco.span.cursor`.
- Fixtures: `test/span-codegen/span_array_kinds.mlir`, `span_array_boxed_gc.mlir` (fails with the boxed length
  store removed, checked), `span_array_store_type_rejected.mlir`, `span_array_family_rejected.mlir`.

**P2.**
- One op, `eco.array.template` (`Ops.td`), `kind` 0–4, `num_args`, `elem_kind`, `result_kind`, optional `callee`;
  kernel operands then captures in one variadic `inputs`.
- `CallInfo.callbackStamp : Maybe CallbackStamp`, `CallbackLambda LambdaId (Maybe SpecId) (List MonoType)` |
  `CallbackSpec SpecId`. **Found while testing:** a global function passed as a value is a specialization's
  top-level closure, named by the spec (`fastRefBaseName`), so the lambda stamp carries the instance's spec.
- `AbiCloning.stampCallbackArg` (`templateKernel`, `callbackStampFor`), counted in `callbackStamped`,
  `callbackSpec`, `callbackDeclined`; the stamp is in the fingerprint. Tests:
  `compiler/tests/Compiler/MonoOpt/AbiCloningCallbackTest.elm`.
- **Deviation:** the unknown tier is a `segmentation_unknown` `eco.papExtend` (through `eco_apply_closure_eval`,
  with the per-call `sat` fast edge `ECO_SAT_FAST` already adds), not a saturating `eco.call`: a callback of
  `a -> b -> b` may be a curried closure, which an `eco.call` must saturate exactly.
- **P2.4 not built (decision).** The compiler's template census: foldl 379 direct / 161 generic, foldr 26/28,
  indexed_map 18/4, initialize 78/4, map 21/24, so about 30 % of sites are generic. The generic tier is already
  2.4× the kernel (`array-map-unknown` 150 → 62 ms); hoisting the `sat` guard needs two new ops (read a closure's
  `sat[N]` under `DirectCall`'s conditions, call through it) and `SatSiteSig` registration. Build it if a profile
  of a real workload shows a generic template loop hot.

**P3.**
- Recognition: `generateArrayTemplate` in `GenerateMlir/Expr.elm`, from both the `Elm.JsArray` alias path of
  `generateSaturatedCallPlain` and the `MonoVarKernel` path; `arrayTemplates` in `Config` (default on, cache
  token `arrtmpl=1`).
- `EcoSpanTemplate` (`Passes/EcoSpanTemplate.cpp`), right after `EcoListTemplate`; `ECO_SPAN_TEMPLATE_REPORT=1`
  prints the per-kind tier counts. Fixture: `test/span-codegen/span_array_template.mlir`.
- E2E: `test/eco-mlir/src/ArrayTemplateTiersTest.elm` pins the three tiers; every saturated call of the five
  kernels in it is a template.
- **P3.6.** `ecoc -emit=llvm -opt` already dumped post-optimization IR, but optimized without a target machine,
  so the vectorizer saw no vector registers; it now passes the host's. First result: the callback was inlined and
  the loop had no statepoint, but a forwarding check stayed on every access and the loop did not vectorize.
- **P3.7 built** on that evidence: `eco.span.resolve` once before the loop, resolved bases as `scf.for`
  iteration arguments, loads and stores marked `resolved`; SpanGCSafety re-resolves after each op that may
  collect, naming the base it replaces, and the backend's `expandReresolveMarkers` keeps that base when no call
  that may collect lies between (the callee turned out gc-leaf). Each array-builder allocation opens an alias
  scope (`llvm.experimental.noalias.scope.decl`); loads from arrays that predate it are `noalias`. RS4GC drops
  `!noalias`, so `runRS4GCAndMaybeFramePointers` restores the `eco.span.array` lists. Result: the GC-free map
  loop vectorizes (width 4, interleave 4). Fixtures: `array_map_int_fold.mlir`,
  `array_map_alloc_keeps_statepoint.mlir`. HEAP_030 amended, SPAN_007.

**P4.**
- `EcoEarlyGcFreeCensus` and its report pass (`ECO_GCFREE_CENSUS=1`), sharing `gcfree::propagatePoison`
  (`Passes/EcoGcFreeFixpoint.h`) with `EcoGcFreePropagation`. The census found four unsound rules in the
  first early table, each fixed: `eco.papCreate` allocates, `eco.project.list_tail` may allocate a chunk view,
  a kernel with a body here is external later, and `eco.string_literal` may allocate. The table is now an
  allow-list of reads and arithmetic.
- Self-compile: 37,002 functions compared, both 1,143, early-only 0; late-only: capacity-covered 6,506,
  indirect 0, other 972 (list tail 247, callee 263, `eco.box` 160, `eco.hashed.value` 99, `eco.string.cmp3` 97,
  …). E2E sample (250 programs): 19,719 compared, both 1,693, early-only 0; late-only covered 1, indirect 13,
  other 2,720.
- **Decision: option A is not built.** It would find about 13 % of what the late pass stamps, and no template
  decision needs an expansion-time verdict now: D with P3.7 gets the GC-free loop's fold and vectorization from
  the late verdict.
- `MapTemplate.allocationFree`, `noAllocIn` and `allocFreeCallbacks` are gone.

**P5.** SPAN_001–003, BFOPS_025, BFOPS_039, HEAP_030, HEAP_046 and HEAP_BUILDER_003 amended; SPAN_004 (index
cursors), SPAN_005 (boxed length), SPAN_006 (callback stamp), SPAN_007 (resolved bases, scopes), SPAN_008 (the
template op) added. `KernelSetFacts` docs note that the licenses bind the templates; the JsArray evidence lines
in `Compiler.IR.Kernel.Facts` refreshed. `lambda-set-specialization.md` and `span-fusion.md` (§3.4, §3.6, §3.8 D,
§7) updated.

**Results** (`local-dev/bench-history/`, against the PB baseline; all self-checks pass):
- 15-run focus run (`suite/devbox-xeon6/20261203-133844-span03-done-focus15.txt`, ms): array-foldl-float
  143 → 20 (−86 %), array-map-char 144 → 33 (−77 %), array-map-captured 149 → 51 (−66 %), array-map-unknown
  150 → 63 (−58 %), array-foldl-boxed-acc 143 → 65 (−55 %), array-foldr-int 145 → 84 (−42 %),
  array-map-string 156 → 97 (−38 %), dc-array-map-int 95 → 64 (−33 %), kv-map-fold 143 → 98 (−32 %),
  dc-array-map-float 170 → 119 (−30 %), dc-array-map-boxed 124 → 105 (−15 %), kernel-callbacks 150 → 135
  (−10 %), array-build 172 → 160 (−7 %), matmul 148 → 147 (flat).
- Suite `20261203-133844-span03-done`: geometric mean −5.4 % over 162 workloads, median −0.6 %. Slower than
  8 %: fib +16 % (it moves between 122, 137 and 142 ms across the last seven runs with no change on its path,
  a layout effect), string-search-contains-flat and merkletrees (re-timed at 15 runs: 143 and 162 ms, noise).
- Self-build `span03-done`: median 60.85 s vs 61.09 s, flat; fixed point.

**Plan 02 P7 bug found here.** The compiler unit tests ("the rewritten graph has fresh ids") showed that P7's
typed Debug and kernel value lambdas reused the reference type's arrow ids. They now copy it with
`Fresh.freshenArrows` (new arrows, same variables).

## Review log (2026-12-03)

Adversarial review against the code. Corrected:
- `initializeFromList` takes no callback; moved to plan 05 (five kernels, not six).
- `foldr` needs a descending access: `eco.span.load`, its only consumer; `view` dropped (kind is static).
- `!eco.span.cursor<64, k>` is not the syntax: `!eco.span.cursor<int|float|char|boxed>`; families are
  the positional `array` enum, not `{ElmArray}`; `read`/`write` are `i64`/u8-only today and every
  verifier rejects non-bytes families (SPAN_001): P1 lifts them.
- `payload(base) = base + 16` as an inline GEP on a raw cursor broke HEAP_030 and REP_LLVM_001 and could
  not be relocated (a `{ptr<1>, ptr<1>}` struct is invisible to RS4GC): replaced by index cursors (D1).
- `finish` setting `length` loses boxed elements written before a GC (the collector traces
  `[0, length)`): D2.
- `MapTemplate`'s `Callee` derivation reads a call-site stamp that does not exist for a kernel argument:
  D3's new AbiCloning product.
- Sites appear mostly as `Elm.JsArray` aliases, not `Elm.Kernel.JsArray.*`: P3.1 matches both.
- The unknown tier already exists per call (`__eco_sat_begin/_end`); `sat[N]` needs `SatSiteSig`
  registration; `DirectCall`'s preconditions and the generic fallback are now explicit (D4, P2.4).
- A capture-free lambda has no `$cap` clone; the constructor tier is a spec call, not a construct op.
- `mayCollect` also exempts scratch helpers and passthrough leaf declarations; description fixed.
- `EcoGCLivenessAudit` checks no liveness; the guards are named instead.
- P4 cannot share `EcoGcFreePropagation`'s per-op classification (LLVM-level, final module); only the
  fixpoint.
- P5's licence reasoning was backwards: the facts and `TypeFaithful` rows must stay.
- Benchmark names were module names, and `hot-lambda`/`life` use no Array: replaced by workload names.
- Benchmark coverage gaps (foldr/foldl as main work, Char, boxed reads without allocation, global and
  unknown callbacks, `Kv`): new workloads in PB, implemented and baselined first.
- Arrays hold at most 32 elements: expectations stated.
- No post-O2 dump or vectorizer remarks exist in `ecoc`: P3.6 adds them; plan 01's fixtures live in
  `test/span-codegen/`.
- Kind check: reuse `eco_array_check_kind`, exempt length 0; the Goal now cites HEAP_046, not REP_HEAP_002.
- `EcoListTemplate` is gated on list chunks: new pass (D5).
- Invariant amendments listed; "Done when" restated so it is not true by construction.

## Follow-up: one template op per kernel (agreed 2026-12-03)

Replace `eco.array.template` and its `kind` / `num_args` attributes with one op per kernel, following
`eco.list.map`: `eco.array.map`, `eco.array.indexed_map`, `eco.array.initialize`, `eco.array.foldl` and
`eco.array.foldr`. Each has named operands (`map`: array; `indexed_map`: offset, array; `initialize`: size,
offset; `foldl`/`foldr`: accumulator, array), then the callee's captures, and the same `elem_kind`,
`result_kind` and optional `callee`, so each verifier checks only its own operands.

1. `Ops.td`: the five ops, sharing the description; delete `Eco_ArrayTemplateOp`.
2. `EcoOps.cpp`: one verifier per op (operand types, the fold's accumulator against `result_kind`, no captures
   without `callee`).
3. `Passes/EcoSpanTemplate.cpp`: walk the five ops and dispatch by op type instead of `kind`; the census line
   keeps its per-kernel names.
4. `GenerateMlir/Expr.elm` (`generateArrayTemplateOp`): emit the op for the kernel by name; drop `kind` and
   `num_args`.
5. Fixtures and tests: `test/span-codegen/span_array_template.mlir`, `array_map_int_fold.mlir`,
   `array_map_alloc_keeps_statepoint.mlir`, and the `CHECK-MLIR` lines of
   `test/eco-mlir/src/ArrayTemplateTiersTest.elm`.
6. Docs: SPAN_006 and SPAN_008 in `design_docs/invariants.csv`, this plan's §Implementation, the
   `KernelSetFacts` note.

No behaviour changes: the expansion, the tiers and the benchmarks stay as they are.

**Done (2026-12-03).** `Ops.td` has the class `Eco_ArrayCallbackOp` and the five ops; `EcoOps.cpp` one
`verifyArrayCallback` shared by five verifiers; `EcoSpanTemplate.cpp` a `TemplateExpander` templated on the op
type; `Expr.generateArrayTemplateOp` names the op by kernel. Fixtures, `ArrayTemplateTiersTest` and SPAN_006 /
SPAN_008 / HEAP_046 updated; the span-codegen set and the Array E2E subset pass.

## Follow-up: move the eco.array ops onto the unified span ops (agreed 2026-12-03)

The span ops converge on one vocabulary over every family (`design_docs/span-fusion.md` §3.3a); the eco.array
element ops move onto it rather than onto array-only span ops. The eco.array ops (`Ops.td`) each implement one
`JsArray` kernel on one `ElmArray` object, and plan 03 already made two of them duplicates (`get` =
`eco.span.load`, `length` = `eco.span.length`). Do this after the per-kernel template follow-up above. Each
step keeps the existing E2E tests green plus a span-codegen fixture, and each retirement of an eco.array op is
kept only if the PB workloads and the suite do not regress (inline code replaces a runtime call).

**Step A, the shared prerequisite (§3.3a, migration step 1).** The cursor type becomes
`!eco.span.cursor<family, elem>` with the verifier's family × elem table; every access op (`read`, `write`,
`load`, `store`, `require`, `copy`, `extract`, the scalar ops) takes `%buf, %c`; the family attribute leaves the
access ops. Mechanical: `EcoSpanOps.td`, `EcoOps.cpp`, `SpanToLLVM.cpp` (both cursor type converters keyed on
the family's representation, §3.3a), `EcoSpanTemplate.cpp`, BytesFusion's emitter
(`compiler/src/Compiler/GenerateMlir/BytesFusion/`), and the fixtures in `test/span-codegen/`. No behaviour
change; the full span-codegen set and the Bytes E2E tests are the check.

**Step B, the cells the array family needs** (§3.3a's matrix):
- `eco.span.length` returns `i64` for every family.
- `eco.span.load … published`: the op reports no memory effect (`getEffects`) when `published` is set, so it
  folds and CSEs as `get` (`Pure`) does; the `get` folder (through a dominating construct) moves with it. A load
  from a builder never carries it.
- `eco.span.read` / `write` on array cursors (`load` / `store` at the position, then advance).
- `eco.span.copy %dst, %dc, %src, %sc, %n` for the array family: one `llvm.memcpy` of 8-byte slots through
  resolved bases (no GC point inside), then `length = position + n` on a boxed builder (SPAN_005). Safe because
  the destination is a young builder (HEAP_BUILDER_001, HEAP_SNAPSHOT_001: no write barrier), the source keeps
  every copied pointer reachable during concurrent marking, and the result has the source's kind (HEAP_046).
  The bytes whole-span copy becomes the `n = length` case.
- `eco.span.extract` for the array family: a new array of the next `n` elements (allocate, copy, finish).
- `eco.span.fill` for the array family (`Array.repeat`, today `initialize` with a constant callback).

**Step C, retire the eco.array element ops onto them:**

| eco.array op | becomes |
|---|---|
| `get` | `eco.span.cursor` + `eco.span.load … published` |
| `length` | `eco.span.length` |
| `empty` | a shared empty-array constant: `elm_array_empty` allocates a new array per call (`JsArrayExports.cpp:786`); add one permanent empty `ElmArray` (kind 0, HEAP_046 exempts empty arrays) and an `eco.constant` kind for it |
| `singleton` | `alloc 1`, `write`, `finish` (retires `elm_array_singleton_*` from codegen) |
| `set` | `alloc n`, `copy` all, `store` at `i`, `finish` (retires `eco_clone_array` from codegen) |
| `push` | `alloc n+1`, `copy` all, `write`, `finish` (retires `elm_array_push_*`) |
| `slice` | normalise `start`/`end` as the kernel does (JavaScript semantics: negative from the end, clamped), `advance` to `start`, `extract end - start` (retires `elm_array_slice` from codegen) |
| `append_n` | `alloc`, `copy` `dest`, `copy` the first `min(n, length src)` of `src`, `finish` (retires `elm_array_append_n` from codegen) |

The intrinsic emission in `GenerateMlir/Intrinsics.elm` (or an expansion in `EcoSpanTemplate`'s style) emits the
span sequences; each `eco.array.*` element op and its pattern in `EcoToLLVMHeap.cpp` is deleted once nothing
emits it, leaving eco.array as the five callback ops of the follow-up above. The C++ exports stay for JsArray
kernels used as function values. Invariants: HEAP_046's `eco.array.set` clause, SPAN_001 (the family × elem
table), SPAN_004 (cursor type), SPAN_005 (`write` and `copy` keep the live range), the REP_HEAP_* rows naming
the deleted ops. Plans 04 and 05 reuse `copy`, `extract`, `fill`, `read`/`write` for their families.


**Done (2026-12-03): Steps A, B and C.**

- *Step A.* `EcoSpanOps.td`: `!eco.span.cursor<family, elem>`; `%buf` on `read`, `write`, `read_scalar`,
  `write_scalar`, `extract` (as well as `load`/`store`); `copy %dst, %dc, %src, %sc, %n -> (dc', sc')`; the
  family attribute only on `length` and `resolve`. `EcoOps.cpp`: one table, `spanPairLegal`, plus the families
  each op is lowered for. `SpanToLLVM.cpp`: the representation is keyed on the family; `SpanGCSafety` unites
  only cursors (the buffer operand and an extracted object had joined the cursor classes and made them
  ambiguous) and pairs `copy`'s two cursors; `extract` takes its buffer from its operand. BytesFusion's emitter
  and all 108 span-codegen fixtures moved (a script, four by hand); a whole-Bytes write is now `cursor` +
  `length` + `copy`.
- *Step B.* `length` returns `i32` or `i64`; `published` on `cursor`, `length` and `load` (`getEffects`: none);
  array `read`, `write`, `copy` (inline memcpy, boxed length raised), `extract`, `fill` (`eco_array_fill`, a
  gc-leaf export), and `advance` (bytes and array). Pinned by `test/span-codegen/span_array_bulk_ops.mlir`, whose
  boxed half fails with the copy's length update removed. No `get` folder existed to move.
- *Step C.* `Compiler.GenerateMlir.ArraySpan` emits `get`, `set`, `length`, `singleton`, `push`, `slice` and
  `appendN` as span sequences; `IR.Kernel.Intrinsics` gives `ArraySlice` / `ArrayAppendN` an element type and
  declines `singleton`/`push`/`slice`/`appendN` to the kernel when the element is a type variable (the kernel
  binds the kind at run time; a span sequence takes it from the static type). `empty` needed nothing: no code
  emitted `eco.array.empty` (`JsArray.empty` is a kernel value), so the shared empty constant is not built.
  Deleted: the eight `eco.array` element ops (`Ops.td`), their `EcoToLLVMHeap` patterns, their runtime
  declarations (`eco_clone_array`, `elm_array_singleton_*`, `push_*`, `slice`, `append_n`, `empty` in codegen;
  the C++ exports stay for the kernels), `Ops.ecoArrayGet/Set/Length`, `ecoTernaryOp`. `test/codegen/
  cse_pure_dedup.mlir` and `array_kind_set.mlir` were rewritten in the span form.
- *Two lowering fixes the benchmark forced.* The first A/B (20 workloads, 15 runs, on/off/on) had matmul
  +13 %, floyd-warshall +11 %, seqdict-iterate +8 %: a `get`'s cursor read the length through a forwarding check
  LLVM cannot delete (the `eco_follow_forward` call), and `set` checked a builder allocated a moment before.
  SpanToLLVM now marks an array cursor whose end nothing reads (`eco.end_unused`: no length read) and an access
  to a builder allocated earlier in the block with no GC point between (`eco.fresh_builder`: addressed
  directly). Round 2 (8 workloads, on vs off): matmul +2.0 %, floyd-warshall −1.1 %, seqdict-iterate −2.1 %,
  shuffle-sort −1.1 %, array-build −1.9 %, seqdict-update −8.5 %, brainfuck −7.0 %, nsieve-bits −11.1 %;
  round 1's others were within ±5 %.
- Not done: `eco.span.finish` on an array is still a runtime call (`eco_array_builder_finish`); inlining it is
  the next small win for `set`/`push`. The memcpy is emitted `align 1`.
