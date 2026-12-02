---
status: not-started
updated: 2026-12-02
---

# eco.span 02: JsArray on spans, and the callback tiers

**Outline.** Series: `plans/eco-span-*.md`. Design: `design_docs/span-fusion.md` §3.3–§3.8.
Depends on plan 01, which provides the span core and lowering pass, and on plan 01b, which guarantees
unboxed Int, Float and Char elements and typed callbacks.

## Goal

Extend the span ops to 8-byte slots with a known element kind, and replace the JsArray higher-order
kernels with span templates. This plan also lands what plans 03 and 04 reuse:
- **boxed reads**, a span element that is a GC value;
- **the 64-bit builder**, an `ElmArray` filled across collections;
- **the shared callback description**, with its single-member and unknown-callback tiers.

JsArray is the first client because it has one layout (`ElmArray`, live range `[0, length)`) and an
element kind fixed by the Elm type (REP_HEAP_002). Only the callback varies.

## Scope

**In:**
- **Span ops:** `!eco.span.cursor<64, k>`, `eco.span.view {array}` and `eco.span.load` (random access).
- **Builder:** `eco.span.alloc {ElmArray}`, `write` and `finish` for slots of kind `k`.
- **Templates** for the JsArray kernels that call back into Elm: `map`, `indexedMap`, `initialize`,
  `initializeFromList`, `foldl`, `foldr`.
- **The callback description** (design §3.6) as a shared ODS attribute or interface, filled by the
  front end from the LSS facts, with these tiers:
  - one lambda: a direct call to its `$cap` clone;
  - one global function or constructor: a direct call, or the constructor op;
  - unknown (`LPartial`, `LTop`): read the closure's descriptor once at loop entry, then call its fast
    entry for each element, the compiled-code counterpart of `DirectCall`.

**Out:**
- multi-member entry dispatch and MLIR-level inlining: after plan 04, each measured first;
- `unsafeInsert` and `removeIndex`: copy-based ops (`eco.span.copy` into a builder), which can follow
  if a profile asks for them;
- re-expressing the existing `eco.array.*` ops (`get`, `set`, `push`, `slice`, `append_n`) on spans:
  optional, only if it removes code.

## Phases

### P1. 64-bit slot spans and boxed reads

- `eco.span.view {array}`: base, `[0, length)`, and the kind from `unboxed` bits 1:0. Verify the kind
  against the static kind under `ECO_HEAP_VALIDATE`.
- `eco.span.read`/`load` on kind boxed returns an `!eco.value`.
  - The address computation and the load must sit between the same pair of statepoints (design §7).
  - Add a liveness check modelled on `EcoGCLivenessAudit`.
  - Add fixtures with a minor GC between boxed reads.

### P2. The callback description and its tiers

- **Define the description:**
  - the closure value;
  - an optional direct callee and its captures;
  - an optional member list, reserved for entry dispatch;
  - the slot kinds of the arguments and the result.
- **Fill it in the front end.** Generalize `Compiler.MonoOpt.MapTemplate`'s `Callee` derivation from
  `List.map` specs to template sites that are kernel calls (`Elm.Kernel.JsArray.map f arr`). Inside an
  `Array.map` specialization the callback's lambda set is fixed by the specialization key.
- **No ordering licence for most templates.** `foldl`, `foldr` and `initialize` keep the kernel's
  order. For the JsArray `map` kernels the C++ order is already index order, so no `Debug`-freedom
  licence is needed either. Confirm against the Elm JS kernel order and record it.
- **The unknown-callback tier.** Lower it from what `elm-kernel-cpp/src/DirectCall.hpp` computes at run
  time: the arity and the fast-edge descriptor, read once. No slot kinds are read and nothing is boxed:
  by plan 01b, the closure's kinds are those of the callback's Elm type, and a validate build asserts
  them at loop entry (design §3.7). A fold carries its accumulator unboxed whenever its type is Int,
  Float or Char.

### P3. The JsArray templates

- **Recognize the calls.** In MLIR generation, the six JsArray kernel calls become span template ops
  carrying the callback description.
- **Expand the templates** in a pass. Either extend `EcoListTemplate`'s expansion phase or add a
  `EcoSpanTemplate` pass; decide in P3. The expansion is: view, then a cursor loop with the call form
  chosen by tier, then the builder.
- **One loop shape: GC-safe, with a rebuild that folds away** (design §3.8, option D).
  - **Every call to a generated callback is a GC point for `SpanGCSafety`.** `mayCollect` honours only
    `eco.callee_gc_leaf`, which `EcoMarkGCLeafCalls` puts on kernel calls. No early verdict is
    computed for generated functions.
  - **Rebuilds are plain arithmetic for array spans.** `cursor_offsets` lowers to `ptr − payload(base)`
    and `cursor_rebase` to `payload(base) + offset`, with `payload` an inline GEP (`base + 16` for
    `ElmArray`), not a runtime call. When `EcoGcFreePropagation` stamps the callee gc-leaf (CGEN_072),
    RS4GC adds no statepoint, `base` is not relocated, and -O2 folds the rebuild back to `ptr`.
  - **An LLVM-IR fixture pins the fold.** For `Array.map (\x -> x * 2 + 1)` over `Array Int`, after
    RS4GC, the inlining CGEN_072(d) allows, and -O2, the loop body has no `cursor_offsets`/`rebase`
    arithmetic and no statepoint. A release build's vectorizer remarks report it vectorized. A second
    fixture, with an allocating callback, keeps the statepoint and the rebuild.
  - **Record what does not fold:** a gc-leaf callee that is not inlined, and builder begin/end around
    a builder written across the call. Count these sites in the P4 census.
- **Function values.** Where a JsArray kernel is used as a function value rather than called, the
  C++ export stays. Retiring it needs MLIR wrapper functions (survey, "Function values"), which is
  outside this plan.

### P4. GC-freedom census (measurement only)

Design §3.8, decisions 2 and 3:
- **Implement the early analysis (option A) in census mode.** Share the per-op classification and the
  callee-to-caller fixpoint with `EcoGcFreePropagation` rather than writing a second copy. Run it before
  template expansion. In census mode it stamps nothing and only reports.
- **Measure the gap.** On the self-compile and the E2E corpus, compare the functions it marks GC-free
  with the late `gc-leaf-function` stamps. Report:
  - how many it misses, broken down by cause: capacity-covered, indirect call, or other;
  - how many it claims that the late pass does not. Any such function is a soundness bug in the early
    classification.
- **Use the census to decide whether to build A.** The decision is recorded here. Build it only if a
  template decision needs an expansion-time verdict: the `memref`/`vector` bodies (design §5.1),
  template-level capacity reservation (§3.8, option E), or leaving out builder begin/end. If it is
  built, the front end supplies member sets for unknown-tier callbacks (option C), and a
  validation-build check asserts that every early stamp is confirmed by the late one.
- **Retire `MapTemplate.allocationFree`** and its `allocFreeCallbacks` count. If A is built, the count
  can be rebuilt from A's verdicts instead.

### P5. Licences, invariants and docs

- **Kernel facts and LSS licences.** A template call site no longer crosses the kernel boundary, so
  its arrows need no kernel licence. Check that `Compiler.IR.Kernel.Facts` rows and the LSS kernel
  licence table still describe the remaining function-value uses, and that the licence manifest canary
  passes without re-pinning anything this plan did not change.
- **Invariants.** Add `SPAN_*` rows for boxed reads, the callback description, and the tier selection.
- **Docs.** Update `design_docs/theory/compiler/lambda-set-specialization.md` to describe the new
  consumer of single-member sets.

## Tests and measurement

- **Span fixtures:** each kind, a GC between boxed reads, a builder filled across minor GCs.
- **E2E:**
  - the existing Array tests;
  - new `test/eco-mlir` cases with `CHECK-MLIR` lines pinning each tier: a direct callee, a
    constructor, an unknown closure;
  - a `Debug.log` callback, checking the call order is unchanged against stock Elm.
- **Benchmarks:** `ArrayBuild`, `KernelCallbacks`, `DirectCallKernels`, `HotLambda`, `MatMul`,
  `FloydWarshall`, `Life`, `NSieve`, against a pre-plan baseline. Also record how many template sites
  get a vectorized loop body: the LLVM vectorizer remarks on a release build.
- **Gate:** the full gate and the heap-validate gate at the end.

## Risks

- **The fold may not happen.** If LLVM keeps the rebuild in loops whose callback is gc-leaf and inlined,
  those loops neither vectorize nor match the kernel's speed. The P3 fixture is the guard. If the
  fixture fails, the census in P4 and option A become the route, rather than accepting a scalar loop.
- **Boxed reads across statepoints** are the correctness risk. P1's liveness check and the GC-pressure
  fixtures are its guard.
- **Tier coverage.** If most JsArray callbacks come out unknown, this plan's gain is the descriptor
  read once rather than inlining. Record the per-tier counts in P3 (in the style of `MapTemplate`'s
  census) before judging the wall time.

## Done when

- The six JsArray higher-order kernels are no longer called at any template site.
- The single-member and unknown-callback tiers are pinned by E2E tests.
- The fold-away fixture passes, and the census in P4 is recorded with its decision on option A.
- The gates are green.
- The benchmarks are recorded against the baseline.
