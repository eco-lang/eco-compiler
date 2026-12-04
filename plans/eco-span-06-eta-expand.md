---
status: not-started
updated: 2026-12-04
---

# eco.span 06: Every container callback gets a direct callee

**Outline.** Series: `plans/eco-span-*.md`. Follows plans 03 (JsArray), 04 (String), 05 (List) and the
Bytes fusion of plan 01. Rewritten twice on 2026-12-04: first from "eta-expand kernels" to "every callback
gets a callee", then after an adversarial review against the code (section *Review*), which moved the
kernel and accessor fixes to the resolver every call site shares, re-placed the eta expansion in the
existing pre-mono pass, and corrected the Bytes, sort and dead-closure designs.

Goals, as asked:

1. **List.** Every List callback accepts a stamp, and a kernel callback's intrinsic is inlined into the loop.
2. **Array, String, Bytes.** The same for every callback of those families.
3. **Eta expansion.** Kernels used as values or partially applied become lambdas where that lets more shapes
   be stamped.

## Background: how a callback is called today

A **template op** (`eco.list.*`, `eco.array.*`, `eco.string.*`, `eco.parser.is_sub_char`) has
an optional `callee` attribute. With it, `EcoSpanTemplate` calls that function directly in the loop and LLVM
inlines it when small: `List.foldl (+)` compiles to one machine `add` reading the chunk backing
(`add 0x10(%rax,%rbx,8),%rsi`; `ecoc --emit=llvm --opt` shows no call of `Basics_add_$_N`). Without it, the
loop applies the closure generically, a `__closure_sat_*` trampoline per element that cannot be inlined.

An **ordinary call** of a function value (`isOkay x` inside elm/core's `List.any`, `isGood x` inside the
lambda `Array.filter` gives `foldr`) is stamped by AbiCloning's `stampCall`: a lambda instance gets a
`fastEvaluator` stamp (`singleton_fast`), a global or constructor is rewritten to a direct `MonoCall` of its
specialization (`postSettleTarget` → `PsStamp`, LSS_025), a partial application of a global gets a fast pap
stamp (`PsStampPap`, LSS_040). Anything else is applied generically (`generic_apply`,
`segmentation_unknown`).

Callees come from **AbiCloning**, by the callback's type: the outer arrow's lambda-set annotation
`LSet [m]` names the one member `m` that can arrive, and the member's origin says what it is.

- `callbackStampFor index ctx callback appArity` (AbiCloning.elm) gives a template's callee: a lambda
  instance (`resolveRepresentative` → `CallbackLambda`), or through `postSettleTarget` a global or
  constructor (`PsStamp` → `CallbackSpec`, only when `specFunctionRow` shows the spec takes exactly
  `appArity` parameters).
- Call-site templates (JsArray `map`, `indexedMap`, `initialize`, `foldl`, `foldr`; String `foldl`, `foldr`,
  `any`, `all`, `map`, `filter`; Parser `isSubChar`; List `map2`-`map5`; see `templateKernel`) get it in
  `CallInfo.callbackStamp` through `stampCallbackArg` (SPAN_006).
- Spec-body templates (List `map`, `indexedMap`, `filter`, `filterMap`, `foldl`, `foldr`) get it in
  `MonoGraph.listCallbacks` through `listCallbackStamps` (SPAN_015), which also has a **kernel-forwarder
  fallback** (`kernelForwarders`): a kernel member resolves to the specialization whose closure only calls
  that kernel with its own parameters (what global optimization step 1 makes of `f = Elm.Kernel.M.f`).

### Coverage measured on 2026-12-04

Probes: `List.foldl (+)`, `List.map String.length`, `Array.foldl (+)`, `Array.toList`, `Array.map sqrt`,
`Array.filter isInfinite`, `List.any isNaN`, `List.map (modBy 3)`, `List.map .name`, `List.map (add3 1)`,
`List.filter (String.startsWith "1")`, `List.filter p` (`p` one of two globals), `List.map2 (+)`,
`List.sortBy .name`, and fused `Bytes.Decode.map` with a lambda, a pap, a kernel and a global.

| Callback shape (member origin) | Ordinary call site | List spec templates | Call-site templates | Fused Bytes `map` |
|---|---|---|---|---|
| Lambda (lambda instance) | stamped | callee | callee | **generic** |
| Global, constructor (`OriginGlobal`, `OriginCtor`) | direct | callee | callee | direct |
| Kernel (`OriginKernel`): `(+)`, `isNaN`, `sqrt` | **generic** (`g1kernel`) | callee (forwarder) | **generic** | direct |
| Partial application of a global (`OriginPap`): `add3 1`, `String.startsWith "1"` | stamped (LSS_040) | **generic** | **generic** | **generic** |
| ... with a `Char` bound argument: `(/=) ' '` | **generic** (`papChar`) | **generic** | **generic** | **generic** |
| Lambda capturing a `Char` | **generic** (`charFree`) | **generic** | **generic** | **generic** |
| Accessor (`OriginAccessor`): `.name` | **generic** (`g1accessor`) | **generic** | **generic** | n/a |
| Several members `LSet [m1, m2]` | generic | **generic** | **generic** | generic |
| Open set | generic by nature | generic | generic | generic |

Callbacks applied **from C++** (no template, so nothing to name): `Elm_Kernel_List_sortBy` (key function, once
per element, through `Elm::DirectCall`) and `sortWith` (comparator per comparison, through `DirectCall`);
`Elm_Kernel_Bytes_decode` (the top-level decoder, once per decode); `Regex.replace`; Json decoder and encoder
callbacks; VirtualDom `lazy`; effect-manager continuations. `dc-sortwith` spends 30.5 % in the comparator's
closure trampoline and 6.6 % in `RootSet::pushStackRootRange`; `dc-sortby-int` spends under 4 % in the sort.

## Review (2026-12-04): what the first version got wrong

1. **Ordinary call sites have the same gap.** Version 1 fixed only `callbackStampFor`. But a kernel or accessor
   callback called inside elm/core Elm code is an ordinary call and is applied generically: `List.any isNaN`
   (`_call_kind = "generic_apply"`), `Array.filter isInfinite` (`segmentation_unknown` in the `foldr` lambda),
   `List.partition`, unfused Bytes decoders. The fix belongs in `postSettleTarget`, which both `stampCall` and
   `callbackStampFor` use (D1).
2. **Wrong place for the eta expansion.** Version 1 put a new pass beside `ResolveAccessorValues`, during
   specialization. The rewrite already exists before monomorphization: `Compiler.PreMono.TypedKernelValues`
   turns a kernel value into `\_kv… -> K _kv…` and a partial application into a lambda with let-bound
   arguments, for polymorphic kernels only (`kernelRef`/`candidate`). D7 widens that pass. Its lambdas are
   ordinary lambda-set members with no new machinery.
3. **Eta wrappers are per use, not per kernel.** `TypedKernelValues` mints a lambda at each site, so "one
   synthesized global per kernel instance" was wrong; widening it to every whole kernel value would add a
   function per use. Whole kernel values are covered by forwarders (D1) at no code cost, so D7 is limited to
   what D1 cannot reach.
4. **The dead-closure bullet was wrong.** For a spec-body template the closure is built in the caller and
   passed as the specialization's parameter; the template cannot erase it, and it costs one interned-closure
   lookup per call of the List function, not per element. Dropped.
5. **A sort template cannot be C++-free.** String keys compare through `eco.string.cmp3` (the GC-leaf runtime
   call `eco_string_cmp3`) and tuple or list keys through `Utils::compare`; scratch buffers over 4096 bytes
   cannot use `__eco_alloc_inline_dyn` (`eco_alloc_inline_slow` asserts `size <= 4096`). The sort design
   now uses `eco_array_builder_alloc`, allows the compare primitives, keeps the C++ kernel for other key
   types, and is gated on measurement since the C++ already calls through `DirectCall`.
6. **Bytes was misdescribed.** The fused emitter (`BytesFusion.Emit.emitApplyNested`) calls a `MonoVarGlobal`
   or `MonoVarKernel` function directly and applies anything else generically: `D.map (\x -> x * k)` and
   `D.map (add3 1)` run `generic_apply` per read. Unfused decoders call their callbacks at ordinary,
   already-stamped sites. D6 is rewritten around those two facts.
7. **Array is not "D1 only".** `Array.filter` calls its callback inside a lambda (ordinary site, review 1).
8. **Char declines were not addressed.** Both `papResolve` (`papChar`) and the lambda path (`charFree`)
   decline Char captures, a caution about `emitFastClosureCall`'s Char capture load at ordinary sites
   (plans/lss-lambda-set-specialization.md). Template callees read captures with `eco.project.closure`
   instead, so the gate can be lifted for them alone (D1.5). Needed for `String.filter ((/=) sep)`.
9. **`List.all` is `not (any (not << isOkay) list)`.** An `any` template alone would get a composition closure;
   `all` needs its own op on its own body (D3).
10. **Census.** AbiCloning already counts `callbackStamped`/`callbackSpec`/`callbackDeclined` but never prints
   them, and ordinary-site declines are already keyed (`g1kernel`, `g1accessor`, `papChar`, …) in the
   `ECO_REPORT_ABI_CLONE` census. Phase 0 prints and extends those instead of inventing a new report.
11. **Switch dispatch details.** A closure's `evaluator` field points to a static `EvaluatorDesc`, one per
    function; a lambda member with several instances has several. The switch lists instances and needs a new
    op to compare the pointer (D8).

## Design

### D1. Name every nameable member, at every call site

One resolver change, in `postSettleTarget`, so ordinary calls (`stampCall`), call-site templates
(`stampCallbackArg`) and spec-body templates (`listCallbackStamps`) all gain it.

**D1.1 Kernel members.** `postSettleTarget`'s `OriginKernel prefix home name` branch (today
`PsNotCandidate "g1kernel"`) resolves to a forwarder:

```elm
Just (Mono.OriginKernel prefix home name) ->
    postSettleKernel ( prefix, home, name ) func argCount ctx

postSettleKernel key func argCount ctx =
    case func of
        Mono.MonoVarLocal _ calleeType ->
            case peelStages argCount calleeType of
                Just ( fargs, fret ) ->
                    case Dict.get key ctx.forwarders |> Maybe.withDefault []
                            |> List.filter (\( _, params, ret ) -> eqLayoutLists params fargs && Mono.eqLayout ret fret)
                            |> List.sortBy (\( specId, _, _ ) -> specId)
                    of
                        ( specId, _, _ ) :: _ -> PsStamp specId False
                        [] -> PsNotCandidate "g1kernelNoFwd"
                Nothing -> PsNotCandidate "g1kernelUnpeelable"
        _ -> PsNotCandidate ("g2" ++ calleeShape func)
```

`ctx.forwarders` is a new `StampCtx` field built once in `abiCloningPass` with the existing
`kernelForwarders record.nodes` (moved from `listCallbackStamps`). Any forwarder of the kernel at the layout
computes the same function, so the smallest SpecId is taken for determinism. `peelStages argCount` both
checks the arity and flattens curried stages (`MFunction [Int] (MFunction [Int] Int)` against a flat
`[Int, Int] -> Int` forwarder).

**D1.2 Accessor members.** The `OriginAccessor field` branch (today `"g1accessor"`) becomes
`postSettleLocal (Mono.Accessor field) False func firstStage argCount ctx`: `matchSpec` finds the
accessor's specialization (`accessor_name_$_8 : record -> field`) in `specsByGlobal` like any global. If
`specFunctionRow` returns `Nothing` for accessor nodes, extend it to the accessor node's shape; the phase-1
test shows which.

**D1.3 Consequences.** `stampCall`'s existing `PsStamp` arm rewrites the call to a direct `MonoCall` of the
forwarder or accessor spec. `callbackStampFor`'s existing `PsStamp` arm gives `CallbackSpec` after its
`specFunctionRow` arity check. `listCallbackStamps` drops its private `kernelStamp`/`firstJust` and calls
`callbackStampFor` alone. LSS_025's conditions (plain `MonoVarLocal` callee, exact argument count) are kept.

**D1.4 Partial applications as template callees.** New stamp variant in `Mono.elm`:

```elm
type CallbackStamp
    = CallbackLambda LambdaId (Maybe SpecId) (List MonoType)
    | CallbackSpec SpecId
    | CallbackPap SpecId (List MonoType) -- the global's spec and the types of the bound arguments
```

In `callbackStampFor`'s `postSettleTarget` arm, `PsStampPap target` gives
`CallbackPap target.specId target.captureTypes`, when `specFunctionRow target.specId` has exactly
`target.k + appArity` parameters. A global captures nothing, so a pap closure holds exactly its `k` bound
arguments in `values[0..k-1]`, in order, with the kinds `papExtend`'s `slot_kinds` gave them. Code
generation treats the bound arguments as captures. Both `calleeAttrs` cases (`Functions.elm`
`generateListTemplateBody`, `Expr.elm` call-site template) add:

```elm
Just (Mono.CallbackPap specId bound) ->
    ( [ ( "callee", SymbolRefAttr (specIdToFuncName ctx.registry specId) ) ], List.map Types.monoTypeToAbi bound )
```

The existing capture projection (`eco.project.closure` index *i*, `is_unboxed`) then reads them once before
the loop and the expander passes them first, as for a `$cap` lambda. `EcoSpanTemplate` needs no change. Other
consumers of `CallbackStamp`: the stats in `stampCallbackArg` (count it as `callbackPap`) and the fingerprint
(`fpStr ("|cbp=" ++ String.fromInt specId)` plus `fpTy` per bound type).

**D1.5 Char captures for template callees.** `resolveRepresentative` declines a group with a Char capture
(`Decline "char"`) and `papResolve` a pap with a Char bound argument (`"papChar"`), because ordinary fast
calls load captures in `emitFastClosureCall`. Template callees load them with `eco.project.closure`. Add a
`charOk : Bool` argument to both checks (threaded through `resolveInGroups` and `papResolve`), `True` only
when called from `callbackStampFor`. Ordinary sites keep the gate.

**D1.6 Resolution order** in `callbackStampFor`, for the record: lambda instance → global or constructor →
kernel forwarder → accessor → partial application → (D8) several members → none.

### D2. Kernel intrinsics inline into the loop

No new mechanism: a forwarder's body is the kernel's intrinsic where `Intrinsics` has one (`eco.int.add`,
`eco.span.length`, `eco.int.negate`), the template calls it directly, and LLVM inlines it. D2 is pinned by
tests that would catch a callee that stops being inlined (a `noinline` attribute, a GC-leaf mismatch, a
wrapper in the way). Native code is optimized; JIT E2E runs at O0 (memory: JIT codegen O0), so these tests
read optimized IR, not E2E output.

### D3. List: every callback function

| Function | Today | Work |
|---|---|---|
| `map`, `indexedMap`, `filter`, `filterMap`, `foldl`, `foldr`; through them `sum`, `product`, `maximum`, `minimum`, `concatMap`, `partition` | spec template | D1 (kernel, accessor, pap, Char). `partition`'s `pred x` is an ordinary call: D1.1/D1.2 |
| `map2`-`map5` | call-site template | D1 |
| `any`, `all` | compiled Elm loops: callback at an ordinary site; a chunked input pays a chunk view per `x :: rest` step (plan 05) | New `eco.list.any`, `eco.list.all` templates |
| `sortWith` | C++, comparator per comparison | New `eco.list.sort_with` template, gated |
| `sortBy` (and `sort` = `sortBy identity`) | C++, key once per element | New `eco.list.sort_by` template, gated after `sort_with` |

**`any`/`all`.** Ops in `EcoListOps.td`: `Eco_ListAnyOp`, `Eco_ListAllOp` as `Eco_ListCallbackOp<"list.any",
(ins Eco_Value:$list), …>` with the result type of `Eco_StringAnyOp` (copy it). Compiler: `ListTemplate.Op`
gains `TAny`, `TAll`; `opOf` maps `ListCombinators.Any`/`All`; `infoOf` uses `callbackInfo 1 xs 0` for both;
`opName` "any"/"all"; `blacklist` gains the two names. `all` is intercepted on its own spec body, so `any`
never sees `not << isOkay`. Expander (`ListTemplateExpander`): walk positions as `filter` does, calling the
callback per element, with an `scf.while` whose condition also stops at the first `True` (`any`) or first
`False` (`all`); Bool results are `!eco.value` and compared as the String `any`/`all` expansion compares them
(reuse its helper). Order and early exit are exactly Elm's.

**`sort_with` / `sort_by`** (call-site templates on the kernels, like `map2`):

- Recognition: `Intrinsics.listIntrinsic` gains `"sortWith"` and `"sortBy"`; `AbiCloning.listTemplate` gains
  `"sortWith" -> { callbackIndex = 0, appArity = 2, kernelArity = 2 }` and
  `"sortBy" -> { callbackIndex = 0, appArity = 1, kernelArity = 2 }`; `Expr.generateArrayTemplate`'s
  `"List"` branch emits the op with `callee` and captures exactly as for `map2`. `sort_by` is emitted only
  when the key type is `Int`, `Float`, `Char` or `String` (attribute `key_kind` 1/2/3/4); any other key type
  keeps the C++ kernel.
- Expansion: (1) walk the list once into a boxed scratch array `E` of length `n` (`eco.span.alloc` of the
  array family, which lowers to `eco_array_builder_alloc` and has no size cap), and for `sort_by` a key array
  `K` of the key kind, calling the key callee once per element, first to last; return the list unchanged
  when `n < 2`. (2) Sort an `i64` index array `I` (with a second buffer `J`, both array-family raw Int) by a
  stable bottom-up merge sort: insertion-sort runs of 16, then merge runs pairwise, ping-ponging `I`/`J`.
  The merge takes the left element unless the right one compares strictly less (`GT` from `cmp(left,right)`
  for `sort_with`), which keeps equal elements in input order. (3) Build the result from `E[I[i]]` with
  plan 05's chunk builder (`reverse`'s linking path), the same chunked form the C++ kernel returns.
- Key comparison for `sort_by`: Int `arith.cmpi slt`; Float `eco.float.cmp_order` (NaN above everything,
  -0.0 equal to 0.0, which is what `Utils::compareFloat` does: pinned by a test); Char unsigned code-point
  compare; String `eco.string.cmp3` (a GC-leaf runtime call, allowed: a compare primitive, not a callback).
- GC: the comparator and key function may allocate. `E`, `K`, `I`, `J` and the input are SSA `!eco.value`s
  relocated at each call's statepoint; element access goes through index cursors re-derived from them after
  each call (SPAN_016's pattern), never through a pointer held across a call.
- Gate: keep `sort_with` only if `dc-sortwith` improves by at least 10 % and `sort`, `shuffle-sort`,
  `kernel-callbacks` do not regress; then `sort_by` under the same rule against `dc-sortby-int`,
  `dc-sortby-float`, `sort`, `string-compare-prefix`. A failed gate removes the op and records the numbers
  here.

### D4. Array: every callback function

| Public function | Where the user's callback is called | Covered by |
|---|---|---|
| `map`, `indexedMap`, `foldl`, `foldr`, `initialize` | JsArray template callback (`func` passed on) | D1 via `callbackStampFor` |
| `filter` | ordinary call `isGood x` inside the lambda passed to `foldr` | D1.1/D1.2 via `stampCall` |
| `repeat`, `toList`, `toIndexedList` | no user callback (`\_ -> e`, `(::)`, a local `helper`) | `toList`'s `(::)` by D1.1 |

### D5. String and Parser: every callback function

`String.map`, `filter`, `foldl`, `foldr`, `any`, `all` and the parser's `isSubChar` (`chompIf`,
`chompWhile`, `variable`'s `start`/`inner`) are call-site templates: D1 covers them. The everyday shapes are a
kernel (`String.map Char.toUpper`: `Char.toUpper` is a kernel), an Elm `Char` function (`Char.isDigit`,
already a global), and a partial application with a Char bound argument (`String.filter ((/=) sep)`), which
needs D1.4 and D1.5 together.

### D6. Bytes: every callback

- **Unfused decoders** (`Elm_Kernel_Bytes_decode` applying the decoder closure): the `map`/`andThen`/`loop`
  callbacks are ordinary call sites inside elm/bytes' Elm closures, stamped today for lambdas, globals and
  paps; kernel and accessor callbacks gain D1.1/D1.2. The application of the inner decoders themselves is
  generic (a decoder value unknown at the site): a different problem, out of scope.
- **Fused decoders**: `BytesFusion.Emit.emitApplyNested` applies `fnExpr` (the function of a `DMap`..`DMap5`)
  directly only for `MonoVarGlobal`/`MonoVarKernel`. Extend its `callInfo` choice:
  - `MonoClosure info _ _` (a lambda literal): `fnExpr` is still compiled to a closure value once, outside the
    loop, as now; the per-read call becomes a direct `eco.call` of the lambda's function, `fastRefBaseName
    ctx ( info.lambdaId, Nothing )` (with `$cap` and the captures projected from the closure value when
    `info.captures` is not empty), the same callee naming as `CallbackLambda`.
  - `MonoCall _ (MonoVarGlobal _ specId _) bound _ _` with fewer arguments than `specFunctionRow`-style
    parameters (a pap of a global): compile it once to the pap closure as now, project the bound arguments
    and call the spec directly, as D1.4.
  - `MonoVarLocal`: left generic. Count these in phase 0; if they matter, a later step stamps
    `Bytes.Decode.map`..`map5` calls in `templateKernel` and carries the stamp through `Reify` into `DMap`.
- The top-level apply in `Elm_Kernel_Bytes_decode` is once per decode: left alone.

### D7. Eta expansion of kernels: widen `TypedKernelValues`

`Compiler.PreMono.TypedKernelValues` already rewrites, bottom-up in every expression:

- a kernel reference not in call position into `\_kv1 … -> K _kv1 …` (`valueLambda`);
- an under-applied one into `\_kv… -> K a1 … _kv…`, each non-trivial supplied argument let-bound first, so it
  is evaluated once, where it is today (`partialLambda`);

but only for references `kernelRef` accepts: an alias whose ABI is not fixed, or such a direct `VarKernel`,
whose declared type has a bare type variable (`candidate`). After D1, whole kernel values need no wrapper
(forwarders), and partial applications of globals are `CallbackPap`. D7 widens the pass for the two cases D1
cannot reach, behind a new flag `inline.etaKernels` (default on once phase 6 passes):

1. **Under-applied kernel references whose pap D1 cannot stamp**: any `VarKernel`, or alias `VarGlobal` with
   `AliasForward.ToKernel`, applied to fewer arguments than its arity, home not `Debug`, whatever its ABI or
   type variables. That covers `papResolve`'s declines for kernels (`papAmbiguous`, `papNonFn`, `papShapeMiss` are 99 % of
   the 387 pap sites that still decline in plans/lss-pap-fast-stamp.md §11, kernels and globals together)
   and Char-bound kernel paps at ordinary sites. Paps of ordinary globals that decline stay declined here;
   §11 of that plan has their fixes. The
   result is a lambda member, stamped by the lambda path (`CallbackLambda` with captures at templates,
   `singleton_fast` at ordinary sites); its body is a saturated kernel call, so the intrinsic applies inside it.
2. **Whole kernel values with no alias**: a `VarKernel` not in call position whose `(home, name)` no
   `AliasForward` alias targets (only kernel-package Elm code writes these), so no forwarder can exist.

Implementation: in `kernelRef`, a second acceptance path `kernelRefEta` used only by `rewriteCall` for
under-application (case 1) and by `valueOrSelf` for case 2 (precomputing the set of alias targets from
`ctx.aliases`); `valueLambda`/`partialLambda` are reused unchanged. Alias nodes themselves stay untouched (later
passes recognise them by shape, as `EtaExpand` notes). New `Metrics` counters `etaKernelPap`,
`etaKernelValue`.

### D8. Several known members: a switch (gated)

Only if the phase-0 and phase-6 census shows enough sites (proposed: 20 template sites in the self-build or
benchmark program). Stamp `CallbackSwitch (List CallbackStamp)`, one arm per **instance** (a lambda member
with several instances, one per specialization, has several functions), at most 4 arms; any arm that does not
resolve by D1 drops the switch. A new op `eco.closure.evaluator_is %closure {callee = @f} : i1`, lowered in
EcoToLLVM to a load of `Closure::evaluator` (offset 16) compared with the address of the `EvaluatorDesc`
global the closure lowering emits for `@f`'s wrapper (factor out the symbol-name function it uses). The
expander emits an `scf.if` chain over the arms, each projecting its own captures and calling its callee, with
the generic apply last. Two paps of one global share an evaluator, which is right: the arm projects each
closure's own bound arguments.

## Phases

Each phase: write its tests first and see them fail (or, for a pure-measurement phase, record the baseline),
make the change, run the targeted tests, then `cmake --build build --target full` once (tee'd) after wiping
`build/test/*/eco-stuff` and `~/.eco/0.2.0` `*artifacts.dat`, and `elm-tests` when compiler code changed. The
full gate (bootstrap, AOT, JS, stress, heap-validate) runs once at the end, on the user's go.

**Phase 0: census and baseline.**
- Print AbiCloning's `callbackStamped`/`callbackSpec`/`callbackDeclined` and a new
  `callbackDeclineReasons : Dict String Int` (the `postSettleTarget` key, or `char`, `multi:<n>`, `open`)
  filled in `stampCallbackArg` and `listCallbackStamps`, as one `[template-callee]` line under
  `ECO_REPORT_LIST`, printed where `ListTemplate.report` is (`Builder/Generate.elm`). Ordinary-site declines
  are already in the `ECO_REPORT_ABI_CLONE` census (`g1kernel`, `g1accessor`, `papChar`, …): record them.
- Run over the benchmark program (`examples/benchmarks`), the compiler's own source (Stage 1 compile of the
  compiler project with the report on) and the E2E corpus (sum over `test/*` projects). Save the lines in
  this plan, ordered by count.
- Benchmark baseline, 15 runs, idle machine: the workloads under *Measure*, to
  `/work/local-dev/span06-baseline.json`.

**Phase 1: D1.1-D1.3 (kernel and accessor members, every site).**
- Tests first: `test/eco-mlir/src/CallbackKernelAccessorTest.elm` with `List.any isNaN`, `Array.filter
  isInfinite`, `Array.map sqrt`, `Array.foldl (+)`, `Array.toList`, `String.map Char.toUpper`,
  `List.map2 (+)`, `List.map .name`, `Array.map .name`, results `CHECK`ed; `CHECK-MLIR` on each callee
  (`"eco.array.map"({{[^)]*}}) <{callee = @Basics_sqrt_$_{{[0-9]+}}`), and for the ordinary sites a direct
  `"eco.call"({{[^)]*}}) <{callee = @Basics_isNaN_$_{{[0-9]+}}}`. Parser: `test/elm-parser` gets
  `chompWhile Char.isAlpha`-style coverage only if `Char.isAlpha` is a kernel (it is Elm: then it is already a
  global and needs nothing). Compiler unit tests in `compiler/tests/Compiler/MonoOpt/PostSettleDevirtTest.elm`:
  a kernel member with a forwarder stamps; without one declines `g1kernelNoFwd`; an accessor stamps.
- Change: `postSettleKernel`, `StampCtx.forwarders`, accessor branch, `listCallbackStamps` simplification.
  Update any test asserting `g1kernel`/`g1accessor` counts.
- Docs: LSS_025 (kernel and accessor members), SPAN_006 and SPAN_015 (resolution order, D1.6).

**Phase 2: D1.4-D1.5 (pap callees, Char captures for templates).**
- Tests first: `test/eco-mlir/src/CallbackPapTest.elm`: `List.map (add3 1)`, `List.filter (String.startsWith
  "1")`, `Array.map (modBy 3)`, `List.foldl (scaled 10) 0`, `String.filter ((/=) sep)` with `sep : Char` a
  variable, `List.map (\c -> c == sep)`; `CHECK-MLIR` callee names (`@{{.*}}add3_$_{{[0-9]+}}` …);
  results. `test/elm-conformance/src/TemplatePapOrderTest.elm`: a pap whose bound argument is
  `Debug.log "bound" 5`, passed to `List.map`, logs once and before any element (recorded from node with
  `run-js-e2e.js --record`, CHECK lines added by hand). A span-codegen fixture
  `test/span-codegen/list_templates_pap_gc.mlir`: a `list.map` with a callee taking a boxed (String) bound
  argument and an Int one, under forced minor GCs, like `list_templates_kinds_gc.mlir`.
- Change: `CallbackPap`, `callbackStampFor`, both `calleeAttrs`, stats, fingerprint; `charOk`.
- Docs: SPAN_006 (pap and Char clauses), LSS_040 (template use), REP_CLOSURE_001 cross-reference.

**Phase 3: D2 tests.** `test/codegen/template_callee_inlined.mlir` with
`// RUN: %ecoc %s -emit=llvm -opt 2>&1 | %FileCheck %s`: an `eco.list.foldl` with `callee = @add` (body
`eco.int.add`), an `eco.array.map` with a kernel-forwarder-shaped callee, an `eco.string.map` with a Char
callee; `CHECK-NOT: call {{.*}}@add`. If a callee is not inlined, find why before going on.

**Phase 4: D6 fused Bytes.**
- Tests first: `test/eco-mlir/src/BytesFusedCalleeTest.elm` with only fusable decoders:
  `D.decode (D.map (\x -> x * k) D.unsignedInt8) bs`, `D.map (add3 1)`, `D.map2 (\a b -> a + b + k)`;
  `CHECK-MLIR-NOT: @Elm_Kernel_Bytes_decode` (stays fused), `CHECK-MLIR` direct calls of the lambda and of
  `add3`; results.
- Change: `emitApplyNested`'s `callInfo`/callee choice for `MonoClosure` and pap-of-global `fnExpr`.

**Phase 5: D3 `any`/`all`.**
- Tests first: `test/span-codegen/list_templates_anyall.mlir` (cons cells, chunk runs, mixed, empty,
  match at first, middle, last, none; early exit checked by a callee that would trap past the match);
  `ListTemplatesTest.elm` gains `any`/`all` lines recorded from node; `CHECK-MLIR` that `List_any`/`List_all`
  specs are one `eco.list.any`/`eco.list.all` op with a callee.
- Change: ops, verifier (`verifyListCallback`), `ListTemplate`, `blacklist`, expander.
- Benchmark: new `list-any` workload in `ListSpans.elm` over a chunked list (result of `List.reverse`) and a
  cons list.

**Phase 6: D7 eta widening.**
- Tests first: `test/eco-mlir/src/EtaKernelTest.elm`: a kernel pap that `papResolve` declines (pick one from
  the phase-0 `papNonFn`/`papShapeMiss` list), a Char-bound kernel pap at an ordinary site, `CHECK-MLIR` that
  each becomes a lambda callee (`@{{.*}}_lambda_{{[0-9]+}}$cap`); `TemplatePapOrderTest` extended with a
  kernel pap whose bound argument holds `Debug.log`. Existing `KernelValueCanonicalTest` stays green.
- Change: `kernelRefEta`, alias-target set, flag `inline.etaKernels` (Config, `Builder/Eco/Config.elm`
  env `ECO_INLINE_ETA_KERNELS`, hash token), metrics.
- Measure binary size of the benchmark program and the self-build output before and after.
- Docs: a new invariant row for the widened rewrite (what is wrapped, evaluation order, flag).

**Phase 7: D3 `sort_with`, then `sort_by` (gated).**
- Tests first: `test/elm-conformance/src/SortTemplatesTest.elm` recorded from node: stability with equal keys,
  `n` = 0, 1, 2, 16, 17, 509, 510, 511, 1021, 5000, Float keys with NaN and -0.0, Char keys, String keys with
  long common prefixes, `sortWith` with `compare`, with a reversing comparator and with a lambda capturing an
  Int; `test/span-codegen/list_templates_sort_gc.mlir`: an allocating comparator under forced minor GCs.
- Change and gate as in D3. Benchmarks: `dc-sortwith`, `dc-sortby-int`, `dc-sortby-float`, `sort`,
  `shuffle-sort`, `kernel-callbacks`, `string-compare-prefix`.

**Phase 8: D8 switch**, only if the census meets the bar; tests: two-member and four-member sets, a
five-member set falling back, a pap arm, an unknown closure reaching the generic arm.

**Phase 9: measure and docs.** Re-run the census (the remaining declines should be open sets and, without
phase 8, multi-member sets); the benchmark set against the phase-0 baseline; self-build wall time; binary
size. `design_docs/span-fusion.md` gets a callbacks section; plans 03-05 point here for callbacks; this plan's
status and an Implementation section with the numbers.

## Measure

Eco native, 15 runs, idle machine, against `/work/local-dev/span06-baseline.json`: `array-foldr-int`,
`array-map-unknown`, `kernel-callbacks`, `hot-lambda`, the `list-*` and `dc-list-*` workloads, the String
callback workloads, `bytes-*`, the sort workloads above, plus new workloads added in phase 0 for the shapes this
plan targets: `List.map .field`, `List.any isNaN`, `List.filter (String.startsWith p)`, `List.map2 (+)`,
`Array.map sqrt`, `String.map Char.toUpper`, `String.filter ((/=) sep)`, fused `Bytes.Decode.map` with a
capturing lambda. A change is kept per family only without regression elsewhere (flag about 5 %, user rule).

## Out of scope

- Regex `replace`, Json decoder and encoder callbacks, VirtualDom `lazy`, effect-manager continuations: applied
  from C++ with no template; each needs a template plan first.
- Bytes: generic application of inner decoders in unfused decoders, and the top-level decoder apply.
- Open lambda sets.

## Risks

- **Ordinary-site behaviour change (D1.1-D1.2)** reaches every program, including the compiler itself: a
  kernel or accessor call through a local becomes a direct call. Semantics are the same (the forwarder only
  calls the kernel), but census counts and some AbiCloning unit tests change; the self-build fixed point and
  the full gate cover it.
- **Pap layout (D1.4)**: bound arguments must be read with the kinds they were stored with; the GC fixture
  and Int/Float/String bound arguments test it, and Char is enabled only with D1.5's test.
- **Code size (D7)**: one lambda per rewritten site; measured in phase 6.
- **Sort (D3)**: stability, Float NaN order and String order must match the C++ kernel exactly; the
  comparator's call count and order change (free outside folds, SPAN_014).
- **Switch (D8)**: evaluator identity must be per function; members with too many instances fall back.

## Done when

- The phase-9 census shows no callback without a callee except open sets (and multi-member sets if phase 8
  was skipped), at ordinary sites and in all four families.
- Kernel callbacks with an intrinsic run inline in the loop (phase-3 test).
- `sortWith`/`sortBy` either run as templates with the gate met, or the gate's numbers are recorded here.
- Benchmarks show no regression; the gates are green.
