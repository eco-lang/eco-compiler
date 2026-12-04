---
status: done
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

## Phase 0 results (2026-12-04)

**Baseline.** Self-build `span06-baseline` 59.56 s (spread 0.47 s, deterministic, fixed point). Suite
`20261204-111443-span06-baseline` (188 workloads, all ok; geomean -0.2 % against the same tree's
`span05-callees`, single workloads within about 15 % of it, which is the 5-run noise floor). 15-run focus set
of 50 workloads in `/work/local-dev/span06-baseline.json`. New workloads (`CallbackShapes.elm`), one per
shape, 116-159 ms: `cb-list-accessor`, `cb-list-any-kernel`, `cb-list-filter-pap`, `cb-list-map2-kernel`,
`cb-array-filter-kernel`, `cb-string-map-kernel`, `cb-string-filter-char`, `cb-bytes-map-lambda`.

**Census.** `ECO_REPORT_LIST=1` now also prints `[template-callee]` (every template callback by template and
outcome) and `[callsite-decline]` (ordinary singleton sites `postSettleTarget` turned away, by reason), from
AbiCloning's always-on `templateCallbacks`/`siteDeclines` tallies. Code generation is unchanged (benchmark
MLIR byte-identical). Corpora: the benchmark program, the compiler's own source (Stage 1, the self-build's
flags), and 1,784 of the 1,862 E2E programs (the rest need flags the census does not pass). The MLIR-side
counts (`eco.*` template ops with and without `callee`) match the compiler's per template exactly.

Template callbacks without a callee, by what would name them:

| Class (plan item) | E2E corpus | Compiler | Benchmarks |
|---|---|---|---|
| all template callbacks / named today | 18,582 / 15,946 (85.8 %) | 6,339 / 5,464 (86.2 %) | 1,276 / 1,089 (85.3 %) |
| partial application, resolvable (D1.4) | **1,407** (53 % of unnamed) | **441** (50 %) | 37 (20 %) |
| kernel at a call-site template (D1.1) | 336 (13 %) | 22 (3 %) | 40 (21 %) |
| accessor (D1.2) | 32 | 21 | 6 |
| Char capture (D1.5) | 6 | 0 | 0 |
| pap declined by `papResolve` (D7 for kernels) | 92 | 63 | 7 |
| open set (not in plan) | 546 (21 %) | 180 (21 %) | 74 (40 %) |
| staged / over-applied lambda (not in plan) | 53 | 85 (10 %) | 3 |
| instance body or layout mismatch (not in plan) | 126 | 54 | 20 |
| several members (D8) | 13 | 2 | 0 |

Ordinary call sites turned away by `postSettleTarget` (review 1): kernel `g1kernel` **1,018** (corpus) /
**693** (compiler) / 53 (benchmarks); accessor 40 / 33 / 8; `papAmbiguous` 273 / 515 / 18; `papShapeMiss`
124 / 233 / 22; `papChar` 6 / 9 / 0. (`g2global`, 5,946 / 5,516 / 127, is a call whose callee is a global,
already a direct call.)

What the sites are (from the MLIR, call sites across corpus programs):
- **Partial applications** dominate: `List.foldr (Maybe.map2 (::))` (196) and `(Task.map2 (::))` (97), i.e.
  `Maybe`/`Task` sequencing; `List.map (f >> g)` / `(f << g)` (`composeR`/`composeL` paps, 150);
  `List.filter ((/=) x)` / `((==) x)` (102); `SeqDict` and Html helper paps; in the compiler, encoder and
  pretty-printer paps (`jsonPair`, `c1Encoder`, `toDoc`) and `flip`.
- **Kernels at call-site templates**: `String.toList` (`String.foldr (::) []`, 86 sites), `Array.toList`
  (`foldr (::)`, 156), `List.map2 (+)`/`compare`/`modBy`, `String.map Char.toUpper`/`toLower`.
- **Open sets**: elm/core Array's local recursive `helper` (`JsArray.foldl helper acc subTree`, one call per
  32-element tree node, not per element) and functions passed through a `let` alias (`hex = toHex` in
  `Socket.Address`, 333 call sites).
- **Kernel forwarders still calling C++** (no intrinsic, so D2 inlines only the call): `String.trim`, `toInt`,
  `toLower`, which are heavy anyway, and `Char.toUpper`/`toLower`, which cost a C++ call per character.
- **Sort**: `sortBy` 74 and `sortWith` 32 call sites in the corpus, 14 and 4 in the compiler.
- **Fused Bytes** generic applies: 6 in the corpus, 0 in the compiler, 1 in the benchmarks (the new workload).

Consequences for the phases:
- Phase 1 (D1.1-D1.3) and phase 2 (D1.4) are the bulk: together they name about two thirds of the unnamed
  template callbacks and the 1,000-plus kernel call sites at ordinary sites.
- **D8 is dropped**: 13 multi-member template sites in the corpus and 2 in the compiler, below the 20-site bar.
- D1.5 (Char) and phase 4 (fused Bytes) are small; they stay because they are cheap, after phases 1-3.
- D7 should first split the `papResolve` declines into kernel and global paps (only kernel ones are its job).
- Three classes outside the plan are worth a follow-up plan: open sets (the Array `helper` recursion and
  `let` aliases), staged or over-applied lambda callbacks (`StampStaged` is declined for templates), and a
  `Char.toUpper`/`toLower` intrinsic.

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
   `AliasForward.ToKernel`, applied to fewer arguments than its arity, whatever its ABI or type variables.
   **As built, only kernels of `Basics`, `Bitwise`, `Char`, `String` and `Utils`** (`etaHomes`): rewriting
   every kernel broke Bytes fusion and eco/system's HTTP tests (see Implementation). That covers `papResolve`'s declines for kernels (`papAmbiguous`, `papNonFn`, `papShapeMiss` are 99 % of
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

### D8. Several known members: a switch (gated) — DROPPED by the phase-0 census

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

## Implementation (2026-12-04)

Built as designed, with these changes found while building and testing:

- **D1 (phases 1-2).** `postSettleTarget` resolves kernel members to their forwarder (`postSettleKernel`,
  `StampCtx.forwarders`) and accessor members to their spec, so ordinary call sites and every template get them
  (`List.any isNaN` now compiles `isNaN`'s intrinsic in place). `callbackStampFor` first tries the callback's
  own shape (`directCallbackStamp`: a global, a kernel, or a partial application of either written at the
  call, such as `String.foldr (::)` in `String.toList` and `List.map2 (+)`), then the type. `CallbackPap`
  names a partial application of a global (bound arguments projected from the pap closure, passed first).
  Char captures and Char bound arguments are allowed for template callees only (`allowCharCaptures`,
  `StampCtx.charOk`); `eco.project.closure` truncates a Char slot to `i32`.
- **D2 (phase 3).** No code: `test/codegen/template_callee_inlined.mlir` pins that a named callee is inlined
  (no `call` of it in optimized IR; 7 calls without `-opt`).
- **D6 (phase 4).** The fused decoder applies a lambda literal in place. Two bugs found by the tests: a capture
  of the variable of the same name must not be let-bound (`let k = k` bound `k` to itself, an undefined SSA
  value), and a Bool body result must be boxed as a call's result would be (`DecodeStringStrictFusedTest`).
- **D3 (phases 5, 7).** `eco.list.any`/`all` as designed. `eco.list.sort_with` as designed, gate met
  (`dc-sortwith` 124 -> 76 ms, -39 %; `sort`, `shuffle-sort`, `kernel-callbacks`, `dc-sortby-*` flat).
  **`sort_by` not built:** `sort` spends 60 % in `std::stable_sort` with an inline key compare and 5 % in the
  list conversions, `dc-sortby-float` 6 % in the sort, so a template cannot meet the 10 % gate.
- **A latent template bug found by `sort_with`.** A call-site template emitted inside a polymorphic kernel's own
  forwarder (`List.map (List.sortWith compare) lists`) read a `List a` at a static boxed kind while its cells
  held unboxed Int heads (SIGSEGV). Call-site templates are now not emitted when a container operand's type has
  a type variable (SPAN_006); this also covers plan 03's JsArray and plan 05's `map2`-`map5` templates.
- **D7 (phase 6), narrowed.** Widening `TypedKernelValues` to every kernel broke Bytes fusion (the reifier
  recognises `Decoder (Elm.Kernel.Bytes.read_u16 le)` by shape), crashed eco/system's HTTP tests, and wrapped
  saturated kernel calls whose head the pass visited as a value. Now: only kernels of `Basics`, `Bitwise`,
  `Char`, `String` and `Utils` (`etaHomes`), and a kernel reference at a call's head is never rewritten as a
  value (SPAN_018). **Off by default** (`inline.etaKernels = false`): `CallbackPap` already names the kernel
  partial applications it would rewrite (`String.startsWith p`, `modBy n`, `(/=) c`), the declined partial
  applications left in the census are of ordinary globals, and with it on `parser-chomp` was 75-80 ms against
  72-73 off (A/B, 11 runs each); the code stays behind the flag, covered by `TypedKernelValuesTest`.
- **D8 dropped** by the phase-0 census (13 multi-member template sites in the corpus, 2 in the compiler).

Tests: `test/eco-mlir/src/{CallbackKernelAccessorTest,CallbackPapTest,BytesFusedCalleeTest,KernelPapCalleeTest}.elm`,
`test/elm-conformance/src/{TemplatePapOrderTest,SortTemplatesTest}.elm` and `ListTemplatesTest`'s any/all line
(recorded from node), `test/span-codegen/list_templates_anyall.mlir`, `test/codegen/template_callee_inlined.mlir`,
`PostSettleDevirtTest` (kernel, no forwarder, under-applied, accessor), `AbiCloningCallbackTest` (Char capture
now stamped), `TypedKernelValuesTest` (etaKernels cases).

### Results (2026-12-04, final tree: `inline.etaKernels` off)

Tests: JIT E2E 3,270 passed, 0 failed; elm-tests 22,283 passed, 0 failed; bootstrap ok. The full gate
(AOT, JS, stress, heap-validate) has not run.

Census, baseline -> after (`[template-callee]`/`[callsite-decline]` plus the MLIR's template ops; the E2E
corpus restricted to the 1,785 programs compiled in both runs):

| | E2E corpus | Compiler | Benchmarks |
|---|---|---|---|
| template callback ops | 18,229 -> 18,570 | 6,291 -> 6,492 | 1,283 -> 1,341 |
| with a direct callee | 85.6 % -> 95.3 % | 86.1 % -> 93.7 % | 85.4 % -> 91.6 % |
| no callee (closure applied generically) | 2,634 -> 876 | 874 -> 407 | 187 -> 112 |
| kernel callee, intrinsic inlined | 4,443 -> 4,860 | 884 -> 944 | 114 -> 153 |
| kernel callee, C++ body (direct call) | 82 -> 211 | 1 -> 3 | 1 -> 3 |
| Elm function callee (CallbackPap included) | 1,341 -> 2,767 | 307 -> 805 | 65 -> 118 |
| accessor callee | 0 -> 32 | 0 -> 22 | 0 -> 6 |
| new ops (any / all / sort_with) | 152 / 155 / 32 | 95 / 81 / 11 | 14 / 40 / 4 |
| ordinary kernel call sites turned away (`g1kernel`) | 1,018 -> 0 (86 left without a forwarder) | 693 -> 0 (13) | 53 -> 0 (33) |
| ordinary accessor call sites turned away | 40 -> 0 | 33 -> 0 | 8 -> 0 |
| generic applies in the whole program | 3,825 -> 3,334 | 11,179 -> 11,135 | 434 -> 411 |
| `Elm_Kernel_List_sortWith` calls | 32 -> 0 | 11 -> 0 | 4 -> 0 |

What is left without a callee is what the plan leaves out: open sets (Array's recursive `helper`, `let`
aliases), instance body or layout mismatches, ambiguous partial applications of ordinary globals, staged lambdas.
(Phase 0 reported 14 `sortBy` and 4 `sortWith` calls for the compiler from a file still being written; the
full file has 93 and 11.)

Performance against the baseline (`/work/local-dev/span06-baseline.json`, suite `span06-baseline`):
- 15-run focus set, 49 workloads: geomean -15.8 %. cb-list-any-kernel 160 -> 22, cb-array-filter-kernel
  117 -> 38, cb-string-filter-char 130 -> 51, cb-list-map2-kernel 135 -> 61, cb-list-accessor 128 -> 71,
  array-map-captured 44 -> 25, string-fold-cons 156 -> 98, dc-sortwith 124 -> 78, cb-bytes-map-lambda 118 -> 79,
  array-map-string 98 -> 70, array-foldr-int 92 -> 69, cb-string-map-kernel 123 -> 108 (`Char.toUpper` is
  still a C++ call per Char), cb-list-filter-pap 123 -> 109.
- Recorded suite `20261204-142948-span06-final`, 187 workloads: geomean -4.2 %; the worst movers (fib,
  seqdict-*, traverse-plain) use no callbacks and sit in the 5-run noise floor; an alternating A/B of the sort
  workloads and parser-chomp against the baseline binary shows them flat, `sort` +2-4 %.
- Self-build `span06-final`: 59.60 s (baseline 59.56 s), deterministic, fixed point.

Follow-ups: the 86/13/33 kernel call sites whose kernel has no forwarder at the call's layout; open-set
callbacks (Array's `helper` recursion, `let` aliases); staged and over-applied lambda callbacks; a
`Char.toUpper`/`toLower` intrinsic.

## Extension (2026-12-04): kernel bodies into MLIR

Phases 1-9 name the callee of almost every callback, but the after-census shows that a named kernel callee
still ends in a C++ call when the kernel has no intrinsic at the call's types. Counting every static call of
those kernels (template callees and ordinary call sites, E2E corpus / compiler / benchmark program):

| C++ kernel | E2E | compiler | bench | here |
|---|---|---|---|---|
| `Utils.compare`, `lt`, `le`, `gt`, `ge` on tuples and lists | 172 | 81 | 9 | E1 |
| `String.startsWith` / `endsWith` | 1,643 / 79 | 64 / 8 | 11 / 1 | E2 |
| `Char.toUpper` / `toLower` | 96 / 25 | 0 / 2 | 2 / 1 | E3 |
| `String.toLower` / `toUpper` | 1,376 / 24 | 16 / 8 | 3 / 4 | E4 (gated) |
| `String.toInt` | 434 | 10 | 3 | E5 (gated) |
| `String.cons` (and `fromChar`, which is `cons c ""`) | 224 | 53 | 3 | E6 (gated) |

Ruled out: `String.contains` (the C++ search is the right algorithm; an inline naive search would lose), and
`trim`, `split`, `words`, `fromList`, `uncons`, `toFloat`, whose own work far exceeds the call.

Every item is a new `Operation` in `Compiler.IR.Kernel.Intrinsics` (the table decides which calls qualify)
emitted by `Compiler.GenerateMlir.Intrinsics.generateOperationOps` as a sequence of existing ops, so it applies
at ordinary call sites, in kernel forwarders (which then count as "kernel, inlined intrinsic" in the census),
and therefore to template callees. Each sequence must give exactly the result the C++ kernel gives for every
input, and falls back to calling that kernel (`Ops.ecoCallNamed`) for the inputs it does not handle (ropes,
non-ASCII, long inputs). No runtime change is needed.

A **gated** item is kept only if its workload runs at least 10 % faster with no regression elsewhere; one that
misses is removed and its numbers recorded here.

### E1. Composite compare

> **As built (2026-12-04): tuples and lists, as below (user's decision).** The list loop measured
> `ki-compare-list` +3 % against the kernel (each tail read may allocate, a chunk view's successor, so every
> element is a GC point the kernel's cell walk does not have); kept anyway, with the tuple wins.

- **Which calls.** `utilsIntrinsic` (`Basics.compare`, `<`, `<=`, `>`, `>=` are the `Utils` kernels): a new
  `CompositeCompare { op : String, ty : Mono.MonoType } a b` when both argument types are the same
  *composite comparable* type: `MTuple` of 2 or 3, or `MList`, whose leaves are Int, Float, Char or String,
  nested arbitrarily, with at most 8 leaves and lists nested at most 2 deep (bigger types stay C++). A type
  with an `MVar` anywhere is never composite (the plan-06 hazard: a polymorphic kernel forwarder's `List a`
  may hold unboxed elements). `op` is `"compare"`, `"lt"`, `"le"`, `"gt"` or `"ge"`.
- **Gate.** `Expr.gateIntrinsic` admits it only when both operands are already `!eco.value`, as for
  `ValueEq` (the intrinsic path can unbox but not box, and an operand may be a value aggregate).
- **Emission** (new `Compiler.GenerateMlir.CompareSpan`): `sign ty a b`, an i64 whose sign is the order,
  matching `Utils.cpp`'s `cmp` slot by slot:
  - Int: `zext(a > b) - zext(a < b)` (signed).
  - Float: Float's total order (CGEN_086, `compareFloat`, as `eco.float.cmp_order` lowers):
    `lt = olt(a, b) or (uno(b, b) and ord(a, a))`, `gt = ogt(a, b) or (uno(a, a) and ord(b, b))`,
    `zext(gt) - zext(lt)`.
  - Char: unsigned `zext(a > b) - zext(a < b)` on the i32 code points.
  - String: `eco.string.cmp3` (unclamped sign; the Empty constant is handled by it).
  - Tuple: project field `i` of each side at `Types.monoTypeToAbi` of its type (REP_BOUNDARY_003), then
    `scf.if (s_i != 0) s_i else <the rest>`.
  - List: `scf.while (x, y, s = 0)` continuing while `s == 0` and both are cons cells (`eco.get_tag == 1`,
    as `Patterns` tests `IsCons`); the body reads both heads at the element's ABI type and both tails
    (a tail of a chunk view allocates, HEAP_037: a GC point inside the loop, as in any Elm list walk).
    After the loop, `s` if non-zero, else `isCons(x) - isCons(y)` (a proper prefix is below).
  - Result: `compare` is `eco.int.cmp_order sign, 0`, an `Order` that `EcoCompareCaseRewrite` turns back
    into two sign tests when a `case` consumes it; `lt`/`le`/`gt`/`ge` are `eco.int.lt/le/gt/ge sign, 0`.
- **Tests.** `test/elm-conformance/src/CompositeCompareTest.elm` (recorded from node): tuples of every leaf
  kind, nested tuples, `""` against non-empty, lists (empty, prefix, equal, chunked through
  `List.reverse (List.reverse _)`), lists of tuples, `List (List Int)`, each of the five operations, and
  `Dict`/`Set` with tuple and list keys. NaN and `-0` go in `test/eco-mlir/src/KernelSequenceTest.elm`,
  recorded from the C++ path before the change (eco's Float order, CGEN_086, differs from JavaScript's), with
  `CHECK-MLIR-NOT` on `Elm_Kernel_Utils_compare` and `Elm_Kernel_Utils_cmp3`. Codegen fixture not needed:
  the ops are existing ones. Unit tests: `compiler/tests/Compiler/IR/Kernel/IntrinsicsSequencesTest.elm`.
- **Measure.** `dict-tuple`, `dict-char-pairs`, `set-float-pairs`, `kv-tuple`, new `ki-compare-list`.

### E2. `String.startsWith` / `endsWith`

> **As built (2026-12-04): affixes up to 32 units** (`affixInlineLimit`). With no limit the unit loop lost
> to the kernel's `memcmp` on 1,024-unit affixes (`string-search-affix-utf8` 156 -> 310 ms,
> `string-search-affix-flat` 135 -> 159 ms); a longer affix now calls the kernel.

- **Which calls.** `stringIntrinsic`: `StringAffix { suffix : Bool } p s` for `startsWith p s` /
  `endsWith p s` on two Strings; result `i1` (boxed by the caller where a Bool value is needed).
- **Emission** (`StringSpan.affix`): `n = length p`, `m = length s` (`eco.span.length`, every form). Result
  `n <= m && (n == 0 || units equal)`. The unit test needs flat Strings: when either is a rope
  (`eco.string.shape` says so) the sequence calls `Elm_Kernel_String_startsWith`/`endsWith` and unboxes its
  Bool. Otherwise both get a cursor of their width (four width pairs, as `ParserSpan.isSubString`) and a
  `scf.while` compares unit `i` of `p` with unit `off + i` of `s`, `off` 0 or `m - n`, stopping at the first
  difference. Matches `StringOps::startsWith`/`endsWith` (UTF-16 units; `""` is a prefix and a suffix of
  everything).
- **Tests.** `test/elm-conformance/src/StringAffixTest.elm` (node): ASCII and non-ASCII (UTF-16) on either
  side in all four width pairs, `""` on either side, prefix longer than the string, equal strings, a split
  surrogate pair, ropes (`String.repeat`/`++` of long parts) on either side, and `List.filter
  (String.startsWith p)`. The fallback keeps a kernel call in the MLIR, so `KernelSequenceTest` checks for
  the sequences' `eco.string.shape` and `String.cons`'s `eco.span.copy` instead.
- **Measure.** `cb-list-filter-pap`, new `ki-starts-with`.

### E3. `Char.toUpper` / `toLower`

- **Which calls.** `charIntrinsic`: `CharCase { upper : Bool } c` for `toUpper`/`toLower` on a Char.
- **Emission.** `scf.if (c <u 0x80)` then the ASCII map (`c - 'a' <u 26` selects `c - 32` for upper,
  `c - 'A' <u 26` selects `c + 32` for lower), else the call `Elm_Kernel_Char_toUpper`/`toLower` (i32 in,
  i32 out, as the forwarder calls it today). `Char::toUpper` maps ASCII exactly so.
- **Tests.** `test/elm-conformance/src/CharCaseTest.elm` (node): all 128 ASCII code points both ways, and
  non-ASCII letters whose simple and full mappings agree (`é`, `σ`, `Ж`); `String.map Char.toUpper`.
- **Measure.** `cb-string-map-kernel`, new `ki-char-case`.

### E4. `String.toLower` / `toUpper` (gated)

> **Kept (2026-12-04, user's decision)** although it measured `ki-string-case` -3 % (85.5 -> 83 ms best of
> two), under the 10 % gate: the kernel's UTF-8 branch is the same loop, so the inline copy saves only the
> call.

- A UTF-8 form is all-ASCII (HEAP_032), so its case map is the ASCII map, which `StringOps::toLower` applies
  in its UTF-8 branch. **Emission:** when `eco.string.width` is u8 and the length is non-zero: `eco.span.alloc`
  a u8 String of the same length, a loop reading each byte, mapping it and writing it, `eco.span.finish`; every
  other String (UTF-16, rope, Empty) calls the kernel.
- **Gate:** new `ki-string-case` (short ASCII words).

### E5. `String.toInt` (gated)

- **Emission:** for a flat String of 1 to 18 units (at most 18 digits, so the value cannot overflow 64 bits;
  19 unsigned digits could): a loop over the units accepting an optional leading `+`/`-` followed by at least one ASCII digit
  and nothing else, giving `Just n` (`eco.construct.custom` of `Just` with the Int unboxed, as
  `alloc::just(unboxedInt)`) or the `Nothing` constant; longer Strings and ropes call the kernel. Matches
  `StringOps::toInt` (`"+5"` is `Just 5`; `"+"`, `"-"`, `"+-5"`, `" 5"` are `Nothing`).
- **Tests:** `test/elm-conformance/src/StringToIntTest.elm` (node; up to 15 digits, since JavaScript's own
  result is inexact near 2^53) with non-ASCII digits; 17- to 20-character values, `-9223372036854775808` and
  overflow in `KernelSequenceTest`.
- **Gate:** new `ki-string-to-int`.

### E6. `String.cons` / `fromChar` (gated)

- **Emission:** when `c < 0x80`, `s` is Empty or a UTF-8 form, and the result is shorter than
  `kStringHashSlotMinUnits` (32, so `StringOps::cons` composes no hash): `eco.span.alloc` a u8 String of
  `1 + length s`, write `c`, copy `s`'s bytes, `eco.span.finish`; otherwise call the kernel.
- **Tests:** `test/elm-conformance/src/StringConsTest.elm` (node): ASCII and non-ASCII Chars on ASCII,
  UTF-16, empty and long Strings; `String.fromChar`.
- **Gate:** new `ki-string-cons`.

### E0 and E7

- **E0.** New workloads in `examples/benchmarks/src/KernelInline.elm` (`ki-compare-list`, `ki-starts-with`,
  `ki-char-case`, `ki-string-case`, `ki-string-to-int`, `ki-string-cons`); build the benchmark with the
  current compiler and record a 15-run baseline of them and the E1-E3 workloads above.
- **Phases.** E1 to E6 in order, each tests first; one `full` run and `elm-tests` after all six.
- **E7.** Re-run the benchmarks: the recorded suite and the self-build (local-dev/bench-history), and a
  15-run A/B of the E0 set against the baseline binary; apply the gates; record the results here and rerun
  the census's C++-callee listing.

### Extension results (2026-12-04)

All six built (E1 with lists and E4 kept by the user's decision, below the gate); E2 inlines affixes of at most
32 units, after the first build without a limit lost to the kernel's `memcmp` on 1,024-unit affixes.

Against the 15-run baseline recorded before the change (`bench-ext-base`, same workloads, 15 runs each):

| Workload | Kernel | Before | After | Change |
|---|---|---|---|---|
| ki-string-to-int | `String.toInt` (E5) | 101 | 40 | -60.4 % |
| dict-char-pairs | `compare` on `( Char, Char )` (E1) | 261 | 150 | -42.5 % |
| ki-char-case | `Char.toUpper`/`toLower` (E3) | 89 | 56 | -37.1 % |
| cb-list-filter-pap | `String.startsWith p` (E2) | 116 | 75 | -35.3 % |
| ki-string-cons | `String.cons`/`fromChar` (E6) | 93 | 64 | -31.2 % |
| dict-tuple | `compare` on `( Int, Int )` (E1) | 133 | 107 | -19.5 % |
| ki-starts-with | `startsWith`/`endsWith` (E2) | 104 | 91 | -12.5 % |
| set-float-pairs | `compare` on `( Float, Float )` (E1; bimodal workload) | 264 | 242 | -8.3 % |
| ki-string-case | `String.toLower` (E4) | 86 | 80 | -7.0 % |
| cb-string-map-kernel | `Char.toUpper` in `String.map` (E3) | 98 | 93 | -5.1 % |
| kv-tuple / seqdict-tuple | (hashed keys, no compare) | 176 / 155 | 172 / 159 | -2.3 / +2.6 % |
| ki-compare-list | `compare` on `List Int` (E1) | 84 | 86 | +2.4 % |

Geomean of the 13: -22.4 %. The list compare is the one loss: each tail read may allocate (a chunk view's
successor, HEAP_037), so every element is a GC point that the kernel's cell walk does not have.

- Recorded suite `20261204-165027-span06-ext-final` against `span06-final`: geomean -1.4 % over 187 workloads;
  best dict-char-pairs 254 -> 152, dijkstra 125 -> 79, cb-list-filter-pap 115 -> 74, life 215 -> 151,
  flood-fill 158 -> 127, dict-tuple 129 -> 113 (tuple-keyed `Dict`/`Set`). The worst movers (seqdict-update,
  dict-int, seqdict-equality, seqdict-iterate, list-fold) use none of the sequences and sit inside their range
  over the last ten suite runs. string-search-affix-flat/utf8/rope 134/158/152 (were 135/156/152).
- Self-build `span06-ext-final`: 60.97 s, spread 2.64 s (span06-final 59.60 s), deterministic, fixed point.
- Full gate + heap-validate (2026-12-04, `/tmp/gate-span06`): full E2E, elm-tests 22,298, bootstrap, AOT
  1,576, JS, kernel overrides, stress 115 and validate check 3,277 green; validate stress 113/115, the two
  eco/system HTTP and WebSocket tests asserting in `finishAsciiOut` on non-ASCII bytes. Cause, from before
  this plan: `eco_string_builder_alloc` (`eco.span.alloc` of a u8 String, plan 04) finishes the UTF-8 String
  before the template fills it and assumed its bytes were 0, but the nursery is not zeroed and is
  0xD8-poisoned under ECO_HEAP_VALIDATE; E4's `String.toLower` on HTTP headers was the first heavy user.
  Test first (`Utf8StringTest` "builder alloc blank bytes are ASCII (0)", failing in both trees), then the
  helper zeroes the bytes. After the fix: validate stress 115/115, stress 115/115, String E2E 229/229, both
  unit trees green.

