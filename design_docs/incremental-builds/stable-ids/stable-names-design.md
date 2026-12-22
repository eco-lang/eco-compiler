# Stable emitted identities: implementation plan

Status: design, 2026-12-21. Read-only exploration of `/work` (no git). Paths are relative to
`compiler/src/Compiler/` unless they start with `compiler/`, `runtime/`, `test/` or `design_docs/`.
Line numbers were checked against the tree on 2026-12-21.

**Goal.** Every symbol name and attribute value that the front end emits for the five identity kinds
(SpecId, LambdaId, inlined-copy lambdas, `_tail_`, type ids), plus the side kinds they drag in
(`_lazy`, `hoist_N`, `_caf`, `_closure_kind`), depends only on the entity's own key and its owner.
It never depends on a whole-run counter. In-memory dense ids (SpecId as an array index, LambdaId
uid, member ids, SrcLambdaIds) **stay as they are**: names are computed on the side, once, and
cached.

---

## 0. Decisions at a glance

| Kind | Emitted today | Emitted after | Computed where | Cached in |
|---|---|---|---|---|
| Spec | `<Mod>_<name>_$_<specId>` | `<Mod>_<name>_$_<H>`, where `H` = decimal portable 52-bit hash of the counter-free canonical SpecKey | end of monomorphization (`assembleRawGraph`, and its Subst counterpart) | new `SpecializationRegistry.symbols : Array String` (by SpecId) |
| GO CAF spec | `<Mod>_<name>_caf_$_<cafId>` | `<Mod>_<name>_caf_$_<H(owner)>`: the owner's symbol with `_caf` inserted before `_$_` | `GlobalOptimize.callableDefine` (`MonoOpt/GlobalOptimize.elm:601-630`) | `registry.symbols` |
| CafHoist spec | `CafHoist_hoist_<N>_$_<sid>` | `<ownerSym>_hoist_<k>`. The owner is the referencing spec with the least symbol; `k` is the hoist's ordinal among that owner's hoists, in body-walk order | end of `CafHoist.run` (`MonoOpt/CafHoist.elm:296-330`) | `registry.symbols` |
| Lambda (kinds 2 and 3) | `<home>_lambda_<uid>` | `<ownerSym>_lambda_<k>`. The owner is the spec whose final body contains the closure; `k` is the closure's ordinal in that body's `foldExpr` order | codegen start (`GenerateMlir/Backend.elm`, next to `Ctx.initContext`) | new `Context.lambdaSymbols : Dict Int String` (uid to symbol) |
| `_tail_` | `_tail_<name>_<nextOpId>` | `_tail_<disp>$<k>$<enclosing>` | `Expr.elm:5701` | per-enclosing-function counter in `Context` |
| `_lazy` | `_lazy<n>_<enclosing>_<nextOpId>` | `_lazy<n>$<k>$<enclosing>` | `Expr.elm:5107` | same counter |
| Type id | dense first-use int | **in function bodies:** a stable key `2^32 + H(layout key)`. **In `eco.type_table`:** dense ranks in key order, plus a new `type_keys` array. A new C++ pass `EcoDensifyTypeIds`, the first pass of every backend pipeline, rewrites keys to dense indices | `Context.registerSingleType` (`GenerateMlir/Context.elm:723-744`) and `TypeTable.generateTypeTable` (`GenerateMlir/TypeTable.elm:216`) | `TypeRegistry.typeIds` (already a `LayoutMap`) |
| `_closure_kind` | dense first-stamp counter | `H(stable member key)` (recommended), or stop emitting it | `AbiCloning.kindIdFor` (`MonoOpt/AbiCloning.elm:3097-3110`) | new graph field `lssMemberHashes` |

**Rejected alternatives** (reasons in §9):
- threading per-spec counters through Translate/GO/EraseWrappers/InlineSimplify;
- persistent append-only ids;
- renumbering SrcLambdaIds in place (03 §5's pass);
- runtime hash-keyed type table.

**One A/B switch for measurement.** Add `names.stable` (EcoConfig, hash token `nst=0` when off,
default **on**). Off reproduces today's names byte for byte, because every legacy formatter stays as
the fallback. With it, the compile-time cost can be measured on one binary, cold self-compile, flag
on against flag off (§7). Everything below is "when `names.stable` is on".

---

## 1. Shared infrastructure (step S0)

### 1.1 `Compiler.Core.StableHash` (new, pure Elm, portable)

The JS and native backends must give identical numbers.
- `FNV.hash` differs between them: `system-kernel/src/Eco/Kernel/FNV.js:5-8` says "The native
  kernel gives other numbers".
- eco's `Bitwise` is 64-bit while JS is 32-bit (CGEN_085).

So use only `*`, `+` and `modBy` on values below 2^53:

```elm
p1 = 67108859      -- 2^26 - 5, prime
p2 = 67108837      -- 2^26 - 27, prime (implementer: verify both with a tiny check)
m1 = 16777619      -- < 2^26
m2 = 40503         -- any odd < 2^26, different from m1
type State = State Int Int
init = State 1 7
char c (State a b) = State (modBy p1 (a * m1 + Char.toCode c)) (modBy p2 (b * m2 + Char.toCode c))
string s st = String.foldl char st s |> char '\u{0001}'   -- separator, so ["ab","c"] /= ["a","bc"]
finish (State a b) = a * 67108864 + b                       -- in [0, 2^52)
```
- `a * m1 < 2^52` and `Char.toCode < 2^21`, so every intermediate is exact in JS doubles and in i64.
- Expose `init`, `string`, `strings : List String -> State -> State`, `int`, `finish`, and
  `typeKeyBase = 4294967296`.
- Add an elm-test that pins 5 vectors (`compiler/tests/Compiler/Core/StableHashTest.elm`). The
  native side is covered by the bootstrap fixed point: Stage 5 (JS) and Stage 7a (native) emit the
  same symbols.

### 1.2 `Compiler.IR.Mono.StableNames` (new)

It holds every naming rule, so the formats live in one place:
- `specSymbol : Global -> Int -> String`, which builds `<Mod>_<name>_$_<H>` and
  `accessor_<field>_$_<H>` (moved from the two copies at `GenerateMlir/Functions.elm:642-649` and
  `GenerateMlir/Expr.elm:361-368`);
- `legacySpecSymbol`;
- `insertCafTag : String -> String` (`X_$_H` becomes `X_caf_$_H`);
- `lambdaSymbol owner k`;
- `tailSymbol`, `lazySymbol`;
- `displayName : Name -> String`, which drops trailing digits and then a trailing `_`, then applies
  `Names.sanitizeName`.

`IR` must not import `GenerateMlir`, so move `Names.canonicalToMLIRName` and `sanitizeName` here
and re-export them from `GenerateMlir/Names.elm`.

### 1.3 Registry field

`IR/Mono.elm:3315-3320` `SpecializationRegistry` gains `symbols : Array String` ("" = not named).
- **Literal sites.** Each must become a record update or set the field:
  - `IR/Mono/Registry.elm:96` (`Registry.empty`: `Array.empty`);
  - `:145`, `:205`: use `{ registry | nextId = …, mapping = …, reverseMapping = …, countByGlobal = … }`;
  - `Monomorphize/Solver/Monomorphize.elm:4516`;
  - `Monomorphize/Subst/Monomorphize.elm:282`;
  - `Monomorphize/Prune.elm:375-379` (keep `oldReg.symbols`);
  - `MonoOpt/CafHoist.elm:319-323`;
  - `MonoOpt/GlobalOptimize.elm:520-525`.
- `IR/Mono.elm:3503` (`clearLssTables`) and `MonoOpt/EraseWrappers.elm:1179` are record updates
  already. Leave them.
- **Lookup.** `StableNames.symbolOf registry specId` returns `Array.get specId registry.symbols`
  when it is non-empty. Otherwise it returns `legacySpecSymbol` and counts a `legacySymbols` census
  (in `--stats`). Hand-built test graphs keep working through the fallback; the self-compile gate
  asserts 0 (§8).
- `Monomorphize/Diff.elm` (EngineDiff) must ignore `symbols`. It serializes only `reverseMapping`
  (`:180`), so no change is expected; verify.

### 1.4 Names dump (optional, measurement and R4 gate)

`names.dump=<file>` (debug-only config) writes the row `kind \t key \t owner \t name` for every
spec, lambda, tail, lazy and type key at the point each is minted. Off by default, so it costs
nothing.

---

## 2. Kind 1: spec symbols (steps S2a to S2d)

### 2.1 What in a SpecKey is counter-derived today

The registry key is `SpecKey Global MonoType` (`IR/Mono.elm:3285`).

**Unique after the solver.** `mergeConvergedSpecs` (`Monomorphize/Solver/Monomorphize.elm:218-305`,
MONO_005) leaves every live `reverseMapping` entry with a distinct `(global, specKeyOf storedType)`.
So the **stored type at `assembleRawGraph`** (`:4467`) is the canonical key. Use it, not the
creation key; `mapping` is dropped at `:4516`.

| Component | Counter? | Stable rendering |
|---|---|---|
| `Global home name`, `Accessor f` | no | package/module + name |
| `MInt…MUnit`, `MList`, `MTuple`, `MRecord` (Dict, name order), `MCustom` | no | as `toComparableFragments` (`IR/Mono.elm:4205`), **with a separator between a record field name and its type** (the existing string is ambiguous, `:4036-4038`) |
| `MVar _ CEcoValue` / `CNumber` | id is a counter | spec key normalizes it already: write `V` / `I` |
| `LTop code` | provenance only | `A` (all ⊤ alike, as the spec key) |
| `LVar n` | **per-zonk walk order** (`Monomorphize/Solver/Store.elm:2691-2707`), local to the type | keep `n` |
| `LSet ms` / `LPartial ms` (spec key: same) | **member ids: run-wide intern counter** (`Monomorphize/Solver/Engine.elm:2525-2535`, seeded at `nextLam`, `Solver/Monomorphize.elm:3544`) | `[` stable member strings, **re-sorted by string**, `,`-joined `]`. The int order is counter order. |

**Member key forms** (`Engine.elm:452-460`, `memberKeyToString` `:490-520`) and their stable
rendering `M(m)`:

| Key | Counter parts | `M(m)` |
|---|---|---|
| `KeyGlobal g`, `KeyCtor g`, `KeyKernel`, `KeyAccessor`, `KeyPap g n` | none | as `memberKeyToString` |
| `KeyGround g q` | `q`: `QualType t` is a widened type (every arrow ⊤, `Mono.widenSets`), so no members; `QualSpecId n` is a SpecId | `g\|<global>\|<Q(q)>` |
| `KeyLambda (FamilyKey raw q tag) sig` | `raw` = SrcLambdaId (run-wide supply, `PreMono/AssignMVarIds.elm:128-154`); `tag` = `mixTag` of **per-spec** let-instance ordinals (`Engine.elm:722-780`), so local; `sig` = string embedding member ids and family ids (`renderCaptureSig` `:1165`, `memberTokens` `:1215`) | `l\|<S(raw)>\|<Q(q)>[\|#tag][\|c:<sig'>]` |
| raw id below the seed (un-interned SrcLambdaId in sets, `Engine.elm:83-87`) | `raw` | `L<S(raw)>` |

- **`Q(QualType t)`** renders the type `t`. It has no members, so it does not recurse.
- **`Q(QualSpecId n)`** (the loop SpecId → member → SpecKey): render it as `s<global(n)>@<render
  (Mono.widenSets storedType(n))>`. That does not recurse, so no cycle can form.
  - This is not injective across same-global specs.
  - Under LSS every spec has a recorded widened key (`Engine.elm:3062`,
    `Solver/Monomorphize.elm:3654`), so this arm should never fire.
  - Count it as `qualSpecIdRendered` and gate it at 0 (§8).
- **`sig'`** parses the stored `sig` string. Grammar: `name=tok(,tok)*(;…)*`, where `tok` is
  `[ms]`, `~[ms]` or `?`, and `ms` is `f<fam>` or `<memberId>` joined by `,`.
  - Re-render each `f<fam>` as `F(fam)` = `l|<S(raw)>|<Q>|#tag` from the inverted
    `LssMemberTable.families` (`Engine.elm:580`).
  - Re-render each `<id>` as `M(id)`, recursively.
  - Re-sort each `ms` by string.
  - Recursion is bounded: a captured lambda is always named by its family, never by its signature
    (`Engine.elm:1207-1212`). Still memoize, and guard cycles with a visiting set (render `^` on a
    back edge, count it, expect 0).
  - Put `parseCaptureSig` **in `Engine.elm` next to `renderCaptureSig`**, with a round-trip elm-test.
  - *Alternative, not recommended:* change `KeyLambda`'s `String` to a structured type. That touches
    the solver's hot intern path and key hashing.
- **`S(raw)`**, the structured source-lambda id, is `<pkg>/<Module>.<global>#<ordinal>`.
  - The holder is the `TOpt` global whose post-PreMono node contains the lambda.
  - The ordinal is its position in `FreeLocals.tableExpr`'s pre-order walk of that node
    (`IR/Typed/FreeLocals.elm:49-90`; `Cycle` nodes are walked as there, and the holder is the
    `Dict` key the Cycle is stored under).
  - Build it in `Solver/Monomorphize.elm` `initState` next to `lambdaFreeLocals` (`:3571-3578`):
    `FreeLocals.lambdaHolders nodes : Array (Maybe String)`, indexed by raw id. Store it in
    `Engine.Env`.
  - This is 03 §5's `(holder, ordinal)` without the Origin split (§9 R6), computed on the side, so
    the PreMono supplies and member ints are unchanged.
  - **Superseded by step N9 (2026-12-21):** the ordinal among all the holder's lambdas shifted
    every later sibling, and every spec that takes one, when a lambda was added. `S(raw)` is now
    `<pkg>/<Module>.<global>#<path>:<k>`: `<path>` is the names of the `let` definitions enclosing
    the lambda (compiler-generated names skipped), `<k>` its position among the holder's lambdas
    with that path. See plans/incremental-front-end-01-stable-names.md, step N9, for the options
    weighed (a body-shape hash was built, measured and rejected).

**Members are stable.** Every part of `M(m)` is a global name, a type structure, a holder ordinal,
a per-spec instance ordinal or a captured local's name. None depends on discovery order or on
unrelated entities.

**Injective.** Member keys are interned injectively (`Engine.elm:568`), and `S` is injective
because `Fresh` asserts unique SrcLambdaIds. Only the `QualSpecId` arm loses injectivity, and it is
gated to 0.

### 2.2 Algorithm and placement

`StableNames.assignSpecSymbols : (Int -> String) -> SpecializationRegistry -> SpecializationRegistry`

1. **Hash each live spec.** For each live `reverseMapping[i] = Just (g, t)`, compute
   `H = finish (strings (globalFrags g ++ "\u{0}" :: typeFrags M t) init)`.
   - Stream the fragments into the hash; build no big string.
   - `typeFrags` is `toComparableFragments True` generalized with a member renderer (a copy with
     `M` and sorting).
2. **Resolve collisions.** Use `Dict symbol (List i)`. A symbol held by more than one spec happens
   with probability about n²/2^53, about 10^-8 at n = 10^4.
   - Render the full key strings of the colliders only, and sort the group by them.
   - The first keeps `_$_H`; the j-th gets `_$_H_<j>`.
   - This is deterministic, and depends only on the colliding keys.
   - It also catches the non-injectivity of `canonicalToMLIRName`/`sanitizeName` (the package is
     dropped; `a+b` and `a_plus_b` give the same string), which today's `_$_<specId>` hides.
3. **Store** the result in `registry.symbols`.

**The member renderer for the Solver.** `Array String`, by member id. Build it once in
`assembleRawGraph` from:
- the inverted `byKey` (`Kv.foldUnordered` is fine: the map goes by id);
- the inverted `families`;
- the `S` table;
- memoized recursion.

Also keep `lssMemberHashes : Dict Int Int` (`H(M(m))`) in the graph for §6, cleared by
`clearLssTables`. **The member renderer for Subst** (`Subst/Monomorphize.elm:282`): no member table,
so `\m -> "?" ++ String.fromInt m` plus a census. Subst graphs carry no members. Gate it at 0.

**Call sites:**
- `Solver/Monomorphize.elm:4516`: registry = `assignSpecSymbols render { … }` before `pruneGraph`
  (`:174`). Specs that pruning will drop are also named; this is a cost centre, see §7 and §9 R7.
- `Subst/Monomorphize.elm:282`: the same.

### 2.3 Specs born after monomorphization (step S2d)

| Site | Today | Change |
|---|---|---|
| `GlobalOptimize.callableDefine` (`MonoOpt/GlobalOptimize.elm:601-630`); registry written at `:510-525` | `Global home (name ++ "_caf")`, or `caf_<specId>` for an accessor (`:622`) | record `symbols[cafId] = insertCafTag (symbolOf owner)`. The global name is now reports-only; replace `caf_<specId>` with `caf_` ++ field so no SpecId remains in it. Thread `symbols` through `ctx.cafs` into the registry write at `:522`. |
| `CafHoist.run` (`MonoOpt/CafHoist.elm:249-330`; mint `:747-795`) | `Global eco/hoisted.CafHoist ("hoist_" ++ ordinal)` (`:296-312`), an ordinal over the whole graph | after `nodesWithHoists`, fold every node once (`Traverse.foldExpr`, in order). For each `MonoVarGlobal h` with `h >= g.registry.nextId` (a hoist), record the referencing spec. `owner(h)` is the referencer with the least `symbolOf`, which is order-free. Hoists cannot nest, since maximal candidates swallow nested ones (CGEN_069). If one is referenced only by hoists, process those first; otherwise crash `"CafHoist: orphan hoist"`. Then walk each owner's body and number its own hoists by first reference: `symbols[h] = ownerSym ++ "_hoist_" ++ k`. Data-only mode is on by default (CGEN_069), so this runs on every optimized build. |
| `MonoInlineSimplify`, `AbiCloning`, `EraseWrappers`, `ListTemplate`, `Staging` | mint no specs (no `reverseMapping` push; grep `reverseMapping =`) | none |

**Uniqueness check.** At codegen start (`Backend.elm` before `initContext`, around `:150`), check
`Set.size == count` over the live symbols. On a clash, crash with
`"stable spec symbol clash: <sym>"`. A clash is only possible if a user defines `x_caf` and its
spec's hash collides; probability about 2^-52.

### 2.4 Consumers to switch to `symbolOf`

`specIdToFuncName` is defined twice: `GenerateMlir/Expr.elm:361-368` and
`GenerateMlir/Functions.elm:642-649`. Make both `StableNames.symbolOf`. Callers, unchanged in
signature:
- `Expr.elm`: 350, 805, 3845, 4147 (`$hashed`), 4332, 7262, 9020, 9023;
- `Functions.elm`: 175, 475, 986, 989.

Derived names inherit stability unchanged: `$cap`, `$sret` (`Functions.elm:1352, 1662`), `$psplit`
(`:1504`), `$hashed` (`:533`), `__eco_caf$`/`__eco_cafs$` (`:680-683`).

**Name matchers outside Elm** (none needs a change if the suffix stays decimal):
- `runtime/src/codegen/jvm/EcoToJvmList.cpp:889` (`monoSymbol`: prefix, then digits only;
  `List_range_$_`, `List_rangeHelp_$_`): still matches `_$_<H>`. A collision suffix `_$_H_j` would
  fail the digit test and only lose the JVM `List.range` fast path; that is acceptable.
- `runtime/src/codegen/Passes/EcoListTemplate.cpp:451` `contains("List_foldrHelper_$_")`: debug
  counters only. Lambdas named `List_foldrHelper_$_H_lambda_k` will also count; that is harmless.
- `scripts/box-census.py:89-97`: regex `_\$_\d+`. Still strips the suffix; for lambda names it
  leaves `_lambda_k`. Reports only.

---

## 3. Kinds 2 and 3: lambdas (step S3)

**Mint sites stay as they are** and keep supplying unique uids in memory:
- `Monomorphize/Solver/Translate.elm:1560`;
- `MonoOpt/GlobalOptimize.elm:126` (`wrapTopLevelCallables`, `makeAliasClosureGO`);
- `MonoOpt/EraseWrappers.elm:1245`;
- `MonoOpt/InlineSimplify.elm:2891-2895` (`freshLambdaId`), `:2900-2917`, `:2922-2940`
  (`remapClosureLambdaId`: every closure in an inlined copy);
- `Monomorphize/ResolveAccessorValues.elm:285-291` (Subst only);
- `Monomorphize/Subst/Specialize.elm:1477`, `:1772`;
- sentinels: `GenerateMlir/BytesFusion/Reify.elm:2537` (uid -1) and `MonoOpt/AbiCloning.elm:3326`
  (`-specId-1`, `PapTarget.sentinel`, never emitted because `fastEvaluatorSpec` wins).

**Ownership.** Movement and duplication are settled by naming from the **final** graph:
- GO's CAF move (`callableDefine`): the closure is owned by the CAF spec.
- CafHoist moves closure-containing subtrees one site at a time (CGEN_069), so they are owned by the
  hoist spec, whose symbol in turn derives from its own owner.
- InlineSimplify re-mints every copied closure (`:2922-2940`), so each copy is owned by the spec it
  landed in.
- The LambdaId uniqueness checker (`compiler/tests/TestLogic/GlobalOpt/LambdaIdUniqueness.elm`)
  already asserts one occurrence per uid.
- Codegen-time re-emission (bytes fusion over `inlineBodies`, `queueSkippedLambdas`
  `Expr.elm:3536-3550`) reuses the uid. It therefore reuses the owner-derived name, and the existing
  "same name, same content: generated once" rule (`Lambdas.elm:46-60`) still applies.

**Algorithm.** `StableNames.lambdaSymbols : SpecializationRegistry -> Array (Maybe MonoNode) -> Dict Int String`
- For each node, in SpecId order (any order works; the result does not depend on it), and for each
  expression of the node (`MonoDefine`, `MonoTailFunc`, `MonoPortIncoming/Outgoing`):
  `Traverse.foldExprAccFirst` (`IR/Mono/Traverse.elm:800`, children before the node, fixed child
  order).
- On each `MonoClosure info`: `k` = the owner's running count. Candidate
  `lambdaSymbol (symbolOf owner) k`.
- **Dedup rule (defensive):** if the uid already has a name, keep the lexicographically smaller one
  and count `lambdaDupOwners` (expected 0).
- This includes the node's root closure, whose name is never emitted (LSS_036). Counting it keeps
  the rule simple.

**Wiring:**
- New `Context.lambdaSymbols` (`GenerateMlir/Context.elm:309-339`) and `Ctx.withLambdaSymbols`.
  Install it in `Backend.elm` at `:150-161`.
- `lambdaIdToString` (`Expr.elm:1309-1313`) becomes `lambdaSymbolOf : Ctx.Context -> LambdaId -> String`.
  - Lookup by uid.
  - Fallback: the legacy `<home>_lambda_<uid>`, plus a census `legacyLambdaSymbols` (Reify's -1
    closure; hand-built graphs).
- Callers: `Expr.elm` 353 (`fastRefBaseName`), 1193, 1213, 1227, 3545-3546, 5943, 6016. Indirect
  through `fastRefBaseName`: `Expr.elm` 2523, 2526, 9009, 9012; `Functions.elm` 975, 978.
- `compiler/src/Builder/Generate.elm:1915` (the ABI census report) may keep the uid.

**Format.** `<ownerSym>_lambda_<k>`, for example `Parser_run_$_4815162342_lambda_3`. It keeps the
`_lambda_` substring that `runtime/src/codegen/Passes/CheckEcoClosureCaptures.cpp:151` filters on.
`$cap` is appended as today.

**Tests to update** (FileCheck patterns `@<Mod>_lambda_{{[0-9]+}}`). Rewrite them as
`@<Mod>_{{[A-Za-z0-9_]+}}_$_{{[0-9]+}}_lambda_{{[0-9]+}}`:
- `test/eco-mlir/src/DebugValueKindTest.elm:25-29`
- `test/eco-mlir/src/CallbackPapTest.elm:33`
- `test/eco-mlir/src/StringTemplateTiersTest.elm:19`
- `test/eco-mlir/src/ArrayTemplateTiersTest.elm:19`

*Rejected alternative* that would need no test edits: `<home>_lambda_<H(owner,k)>`. It loses
readability and needs a second collision check.

---

## 4. Kind 4: `_tail_` and `_lazy` (step S1, codegen only, independent)

Today both use `ctx.nextOpId`:
- `_tail_` at `Expr.elm:5700-5701`;
- `_lazy` at `Expr.elm:5106-5107`.

`nextOpId` counts every op built since the start of codegen (`Context.elm:825-829`, via
`Ops.mlirOp` `Ops.elm:129-131`) and is never reset. Op ids are never printed: `Mlir.id` is unused by
`Mlir.Pretty`.

**Change:**
- Add `Context.localFnOrdinal : Int`. Reset it to 0 wherever `currentFuncName` is set:
  `Functions.elm:478` (`generateNode`) and `Lambdas.elm:166`.
- Mint with `ord = ctx.localFnOrdinal`, then increment.
- `tailFuncName = "_tail_" ++ displayName name ++ "$" ++ String.fromInt ord ++ "$" ++ ctx.currentFuncName`.
- `thunkName = "_lazy" ++ String.fromInt (List.length args - 1) ++ "$" ++ String.fromInt ord ++ "$" ++ ctx.currentFuncName`.
- Crash if `currentFuncName == ""` (every Elm body is generated under a node or a lambda; the
  preamble generates none).

**Why the format is unique.** `displayName` contains no `$` (it is sanitized), so the first `$`
ends it. `ord` is per enclosing symbol. Enclosing symbols are unique.
- A body generated twice under one name (a `$sret`/`$psplit` worker and its shim, `Functions.elm:1352`,
  `1504`, `1662`) keeps counting, so the names stay distinct.
- The existing crash on "same name, different contents" (`Lambdas.elm:46-60`) is the backstop.

**`mono_inline_N` and `_piN` in the name.** Both are covered by `displayName`, which drops trailing
digits:
- `mono_inline_57` → `mono_inline` (minted by `MonoOpt/InlineSimplify.elm:2878-2885`, run-wide
  `varCounter`, init `:2850`);
- `go_pi3` → `go_pi` (minted by `PreMono/InlineSimplify.elm:1848`, run-wide `fresh`, init `:248`).

The digits are not needed for uniqueness. So the symbol is local without touching either inliner.
`test/eco-mlir/src/HofFoldlLoopifyTest.elm:26` (`CHECK-MLIR: _tail_mono_inline`) still matches.

**C++ impact:** none. No C++ matches `_tail_` or `_lazy` (only `$cap`: `EcoSplit.cpp:355`,
`EcoBackend.cpp:270/4140/4412/5321/5369/5707`, `jvm/EcoToJvmClosures.cpp:1005`, all suffix tests).

---

## 5. Kind 5: type ids (steps S4a, C++, then S4b, Elm)

### 5.1 How ids are consumed today

The runtime and backends assume **dense 0..N-1 ids, `types[i].type_id == i`, below 2^30**:
- `runtime/src/allocator/TypeGraph.hpp:39, 60-63` (`valid(id)` is `id < type_count`; `info(id)` is
  `types[id]`), and `TypeInfo.hpp:12, 155-158`;
- `allocator/RuntimeExports.cpp:4029-4032, 4055, 4077, 4151, 4222-4226` (`eco_dbg_print_typed`);
- `Passes/EcoToLLVMErrorDebug.cpp:56, 81-128` (packs `(slotKind<<30)|(id&0x3FFFFFFF)`);
- JVM: `jvm/EcoToJvmEquality.cpp:80, 87, 142, 192, 642-708` (`eq$<id>` method names),
  `jvm/EcoToJvmHeap.cpp:383-420, 563-575, 610`, `jvm/EcoToJvmShapes.cpp:219-290`,
  `jvm/JvmTypeTable.cpp`, `jvm/EcoToJvmModule.cpp:200-220`;
- the table lowering, `Passes/EcoToLLVMGlobals.cpp:157-470` (`TypeTableOpLowering`), and
  `eco_register_type_graph` (`allocator/TypeGraph.cpp:568`).

**Ids in emitted text, outside the table:**

| Where | Front end |
|---|---|
| `eco.dbg` `arg_type_ids` (DenseI64) | `GenerateMlir/Expr.elm:4512-4517` |
| `Elm_Kernel_Debug_toString_typed*` i64 operand | `Expr.elm:4648-4651` |
| `Eco_Kernel_Dynamic_from_typed*` / `witnessFor_typed` i64 operand | `Expr.elm:8097, 8121-8124` |
| `eco.value.eq` `type_id` (discardable, JVM only) | `GenerateMlir/Intrinsics.elm:745-758` |
| port/flags registration i64 operands | `Functions.elm:370-381` (`registerTypeIdCall`) |
| `@main` `eco.flags_type` (sentinel `noFlagsType = 0xFFFFFFFF`, `Functions.elm:125`) | `Functions.elm:197-204`; read by `Passes/EcoToLLVM.cpp:337-345` and `jvm/EcoToJvmModule.cpp:34` |
| inside `eco.type_table` | `GenerateMlir/TypeTable.elm` (`types[i][0]`, list elem, function result, `fields[*][1]`, `func_args`, nullable field, `type_meta` items of custom types) |

**No backend merging.** The backend gets one whole-program module. The table is a single
`__eco_type_graph` before any split (`EcoSplit`, `EcoUnitPlan`), so no remap across units is needed.

### 5.2 Options

| Option | Runtime cost | Backend work | Verdict |
|---|---|---|---|
| (a) content-hash ids, hash-keyed runtime table (binary search) | a lookup on every `Debug.*`, Dynamic, port and JVM `eq` use, and a changed kernel ABI (`elm-kernel/src/core/DebugExports.cpp:64-82`, `PlatformExports.cpp:155-167`, `DynamicExports.cpp:246-256`, `SnapshotStore.cpp:413-417`) | every reader changes, native and JVM | no |
| (b) stable keys in function bodies; the backend makes them dense before lowering | 0 | one new pass and one attribute | **chosen** |
| (b′) the C++ pass also rewrites the table's internal id slots | 0 | kind-specific parsing of `types` and `type_meta` | not needed, see below |

**The trick that makes (b) small.** The table is emitted last, in `Backend.generateTrailer`
(`Backend.elm:194-230`), when every type is known. So the front end can write the **table's own
references as dense ranks**, and add one `type_keys` array, rank → key. Only the out-of-table
references carry keys, and the pass rewrites only those. The table text still changes when a type is
added (the ranks shift); that is inherent to one table per program.

### 5.3 Front end (step S4b)

- **`Context.registerSingleType`** (`Context.elm:723-744`):
  - `typeId = typeKeyOf mt`, where `typeKeyOf mt = StableHash.typeKeyBase + finish (render
    (Mono.layoutKeyOf mt))`. Use an injective layout renderer, built like §2.1 but over the layout
    key: arrows have no annotations, `MVar` is normalized. Do not reuse `toComparableLayoutType`
    unless its record ambiguity is fixed.
  - Probe on collision: `+1` until the key is unused in `reg.typeInfos`, with a census. The ids are
    in `[2^32, 2^52 + 2^32)`, never equal to `0xFFFFFFFF`, and never mistaken for a dense id.
  - Keep `nextTypeId` as a count.
- **`Context.elm:782`** (`finalCtx.typeRegistry.nextTypeId - 1`) becomes a `layoutMapGet` of
  `monoType` in the new `typeIds`.
- **`TypeTable.generateTypeTable`** (`TypeTable.elm:216-280`):
  - `sortedTypes` is already sorted by id, which is now key order, so stable.
  - Build `rank : Dict Int Int`, key → position.
  - `lookupTypeId` (`:412`) returns `rank[key]`.
  - Descriptor heads (`processType`/`addTypeDescriptor` `:306-365`) write the rank.
  - Add the attr `"type_keys" = ArrayAttr (Just I64) (List.map IntAttr keys)`, the same form as
    `arg_type_ids`.
- **Constants that carry a key** get a marker. New `Ops.arithConstantTypeKey ctx var key` =
  `arithConstantInt` (`Ops.elm:877-882`) plus the attribute `"eco.type_key" = UnitAttr`. Use it at
  `Expr.elm:4651`, `Expr.elm:8124` and `Functions.elm:377`.
- `eco.dbg` `arg_type_ids`, `eco.value.eq` `type_id` and `eco.flags_type` carry keys unchanged.
  `noFlagsType` stays the sentinel.

### 5.4 Backend (step S4a, lands first: it is a no-op on modules without `type_keys`)

- **`runtime/src/codegen/dialect/Ops.td:529-563`** (`Eco_TypeTableOp`): add
  `OptionalAttr<DenseI64ArrayAttr>:$type_keys`.
  - Watch the stale `Eco*.inc` gotcha (memory: env gotchas). Rebuild the tablegen outputs cleanly.
- **New `runtime/src/codegen/Passes/EcoDensifyTypeIds.cpp`**: `createEcoDensifyTypeIdsPass()` and
  `LogicalResult eco::densifyTypeIds(ModuleOp)`.
  1. Find the module's `eco.type_table`. If it is missing, or has no `type_keys`, return success:
     the pass is idempotent, and hand-written fixtures pass through.
  2. Build `DenseMap<int64_t, int64_t> keyToIdx`. Error on a duplicate key.
  3. Walk the module once and rewrite:
     - `eco.dbg` `arg_type_ids`;
     - any op's `type_id` attribute (`eco.value.eq`; `eco.hash` too, though no front end emits it);
     - `arith.constant` carrying `eco.type_key`: set `value`, then drop the marker;
     - `func.func @main` `eco.flags_type`, unless it is `0xFFFFFFFF`.
  4. An unknown key, or a value below 2^32 on a marked site, is `emitError` plus a failure.
  5. Remove `type_keys`.
- **Declare** it in `Passes.h` next to `createRCEliminationPass` (`:53`). Add it to both source lists
  in `runtime/src/codegen/CMakeLists.txt` (next to `Passes/RCElimination.cpp`, `:197` and `:242`).
- **Run it first:**
  - In `EcoPipeline.cpp:81` `buildEcoToEcoPipeline`, as the first `addPass`, **before**
    `RCElimination` and before any canonicalize or CSE that could fold a marked constant together
    with an unmarked one. This covers `ecoc.cpp:289`, `eco-boot.cpp:440`, `EcoNativeDriver.cpp:118`,
    `jit/EcoProgramLoader.cpp:179` and `runEcoToLLVMPipeline` (`EcoPipeline.cpp:215`).
  - In `jvm/EcoJvmDriver.cpp`: call `eco::densifyTypeIds(*module)` before `fuseUncons` (`:233-235`).
    That runs before every JVM reader, and the `JvmTypeTable` payload is byte-identical to today's,
    since `type_keys` is gone (JVM_DBG_001).
- **New lit test**: `test/codegen/densify_type_ids.mlir`, covering keys in the table, `eco.dbg`,
  `eco.value.eq`, a marked constant, `eco.flags_type`, the sentinel, and an unknown key (error).
- **Cost:** one walk of every op, plus a hash lookup per id site. It is timed automatically as a
  pass in `LoweringStats`.

---

## 6. `_closure_kind` (step S5, optional)

**Mint.** `MonoOpt/AbiCloning.elm:3097-3110` (`kindIdFor`) gives each member the next `nextKind` in
stamp order, over the whole pass.

**Emit.** `GenerateMlir/Expr.elm:1251-1256` writes `_closure_kind = <int>` on `eco.papCreate`.

**Consumers:** none in C++, the runtime, the JVM, kernels, tests or scripts. It is declared only as
`OptionalAttr<AnyAttr>` (`Ops.td:1174-1202`). In Elm it is used only for equality, in AbiCloning
and in GO's `CallInfo` copy (`GlobalOptimize.elm:737`, CGEN_CLOSURE_006).

So program-wide uniqueness is not required by any consumer. Only "different member → different
kind" matters, for the heterogeneous-merge rule.

**Recommendation:** `kindIdFor m = lssMemberHashes[m]` (§2.2). Then equality semantics hold up to a
collision probability of 2^-52, the value is stable, and the change is 5 lines. Rejected:
- stop emitting the attribute: valid, but it needs wording changes in CGEN_CLOSURE_004/006 and
  ZERO_CAPTURE_001;
- leave it as is: residual churn inside function bodies.

---

## 7. Step list (dependency order, each step builds and is checked on its own)

**Checks for every step:**
- `cmake --build build --target elm-tests`;
- `cmake --build build --target full` (E2E);
- `cmake --build build --target bootstrap`. The Stage 8c native fixed point is MLIR or binary
  equality of compiler A's output against B's (`compiler/CMakeLists.txt:753-790`). The JS fixed point
  is Stage 4b (`:558-566`). For JVM-touching steps, also `full-jvm` and `bootstrap-jvm`
  (`compiler/cmake/JvmBootstrap.cmake:100`).

Run each test once, as CLAUDE.md requires. Clear the E2E cache between flag flips; it is
config-blind (memory: env gotchas).

| Step | Content | Extra check | Expected churn |
|---|---|---|---|
| **S0** | `StableHash`, `StableNames` (formats only), `names.stable` flag, `registry.symbols` (filled with `""`, so the legacy fallback emits today's names), census counters | output byte-identical to before with the flag on and off (diff the self-compile `.mlir`) | none |
| **S1** | `_tail_` / `_lazy` per-function ordinals (§4) | `HofFoldlLoopifyTest` passes; new elm-test `StableNamesTest` "adding an unrelated function before f leaves f's tail symbols unchanged" | tail and lazy symbols |
| **S2a** | `FreeLocals.lambdaHolders` → `Engine.Env.srcLambdaNames` | unit test: ids unique; same program twice gives the same table | none emitted |
| **S2b** | member renderer `M` + `parseCaptureSig` + `lssMemberHashes` | round-trip test of `renderCaptureSig` / `parseCaptureSig`; census `qualSpecIdRendered = 0`, `memberCycle = 0`, `unknownMember = 0` on the self-compile | none emitted |
| **S2c** | `assignSpecSymbols` in both engines; `specIdToFuncName` → `symbolOf`; uniqueness check | `legacySymbols = 0` on the self-compile | every spec symbol |
| **S2d** | GO `_caf` and CafHoist hoist symbols | `legacySymbols = 0` | CAF and hoist symbols |
| **S3** | lambda symbols (§3) | `legacyLambdaSymbols` = 0 on the self-compile (Reify -1 excepted, if emitted at all); `lambdaDupOwners = 0`; 4 E2E pattern updates | every lambda symbol |
| **S4a** | C++ `EcoDensifyTypeIds` + `type_keys` in `Ops.td` (inert) | lit test; `check` and `check-jvm` green | none |
| **S4b** | front-end type keys (§5.3) | elm-test updates (§8); E2E Debug.log/toString/Dynamic/port tests; `full-jvm` (`eq$<id>` and the printer) | ids in bodies; table |
| **S5** | `_closure_kind` hashes | `full` | attribute values |
| **S6** (optional) | names dump; R4 locality check script (in `/tmp`): build the X1/X12 edit set before and after and diff the dump rows whose owner's input did not change | 0 moved names except where documented (§9 R6) | none |
| **S7** (optional, not naming) | emit nodes in `symbolOf` order instead of SpecId order (`Backend` node fold); only needed if a text-diff cache is measured | bootstrap | function order in the text |

**Fixed point.** Every new name is a pure function of the compiler's in-memory state, through
portable arithmetic. No `Kv.foldUnordered` result reaches a name except through a sort or a keyed
lookup. So compiler A (built from the new source) emits B, and the binary built from B emits B
again. Native, JS and JVM hosts compute the same strings.

---

## 8. Tests that need expectation updates

**E2E `CHECK-MLIR`:**
- the four lambda files in §3;
- `HofFoldlLoopifyTest` is unchanged (verify).

**`_$_{{[0-9]+}}` patterns** (about 30 lines in `test/eco-mlir`, `test/eco-system`, `test/elm`,
for example `HashedWorkerTest.elm:22-26`) keep matching, because the suffix stays decimal.

**elm-test** (`compiler/tests`):

| File | Why | Change |
|---|---|---|
| `TestLogic/Generate/CodeGen/CallTargetValidity.elm:181-240` (and `CallTargetValidityTest.elm:16`) | parses the SpecId after the last `_$_` and looks it up in the registry | build a `symbol → SpecId` map from `registry.symbols`; a symbol whose tail after `_$_` contains `_lambda_` is a lambda |
| `TestLogic/Generate/CodeGen/JoinpointUniqueId.elm:142-150` | the same parse | the same |
| `TestLogic/Generate/CodeGen/CEcoValueLowering.elm:80` (+ Test `:27`) | the same parse | the same |
| `Compiler/GenerateMlir/EcoSystemManagerRegistrationTest.elm:80, 88, 98` | literal `System_command_$_0`, `Main_main_$_1` | prefix match `…_$_` |
| `Compiler/GenerateMlir/FunctionsScalarCafTest.elm:130-145`, `Compiler/PackageCompilationTest.elm:350, 397` | prefix-based | none expected, but verify |
| `TestLogic/Generate/CodeGen/DbgTypeIds.elm:60-110` (+ `DbgTypeIdsTest.elm`) | requires `id < length types` | require each id to be in `type_keys`, and `type_keys` length = `types` length |
| `Compiler/GenerateMlir/PortRegistrationTest.elm:69-100, 207-340` | keys calls and `eco.flags_type` against `types[i][0]` | map through `type_keys` |
| `TestLogic/Generate/CodeGen/TypeTableMeta.elm` (+ Test) | reads the table and may cross-reference ids | check: internal refs are ranks, which is unchanged |
| `Compiler/GenerateMlir/StringSwitchesTest.elm:71-80` | only checks that `type_id` is present | none |
| 11 files building `SpecializationRegistry` literals: `Compiler/MonoOpt/{CafDedupe,AbiCloningCallback,PostSettleDevirt,BorrowFence,AbiCloningFlatPeelPass,CafHoist,AbiCloningFence,AbiCloningPapFastPass,InlineSimplifyWhitelist,Cse}Test.elm`, `TestLogic/GlobalOpt/LambdaIdUniquenessCheckerTest.elm` | new field | add `symbols = Array.empty` (legacy fallback) |
| 15 files building `MonoGraph` literals (grep `lssBlockedMembers =` in `compiler/tests`) | only if S2b adds `lssMemberHashes` | add `lssMemberHashes = Dict.empty` |
| `Compiler/MonoOpt/CafHoistTest.elm` | may assert `hoist_<N>` globals | the global name is unchanged; assert `registry.symbols` if the test checks names |

**New tests:**
- `Compiler/Core/StableHashTest.elm`;
- `Compiler/IR/Mono/StableNamesTest.elm`: format, `displayName`, `insertCafTag`, collision
  disambiguation;
- `Compiler/GenerateMlir/StableNamesLocalityTest.elm`: two `runToMlir` variants of one module, the
  second adding an unrelated function, lambda and type first. Assert that the other functions'
  symbols, lambda symbols, tail symbols and `eco.dbg` keys are identical;
- `Engine` `parseCaptureSig` round-trip;
- `test/codegen/densify_type_ids.mlir`.

**C++ and hand-written MLIR fixtures:** none need a change.
- `test/codegen/*.mlir` and `test/jvm/{dialect,lowering}/*.mlir` have no `type_keys`, so densify is
  a no-op.
- `List_range_$_<digits>` fixtures keep matching `monoSymbol`.

---

## 9. Invariants and docs to amend (proposed wording)

| Id | New wording (diff in **bold**) |
|---|---|
| **new NAME_001** (MLIR_Codegen; StableNames; enforced) | **EMITTED NAMES ARE LOCAL. With `names.stable` on (default), every front-end-minted symbol and id attribute is a pure function of the entity's key and its owner. Spec: `<Mod>_<name>_$_<H>`, where `H` = `StableHash` (portable, 52-bit, decimal) of the spec's Global and its stored MonoType at the end of monomorphization, with lambda-set members rendered by their stable member keys (source lambdas as `<holder>#<ordinal>`). On a hash clash, `_<j>` is added in key order. GO CAF: the owner's symbol with `_caf` before `_$_`. CafHoist: `<ownerSym>_hoist_<k>`, where the owner is the referencing spec with the least symbol. Lambda: `<ownerSym>_lambda_<k>`, where the owner is the spec whose final body holds the closure and `k` is the `foldExpr` ordinal. Local tail/lazy functions: `_tail_<disp>$<k>$<enclosing>` and `_lazy<n>$<k>$<enclosing>`, `k` per enclosing function. Type ids in function bodies: `2^32 + H(layout key)`. No whole-run counter (SpecId, LambdaId uid, member id, SrcLambdaId, op id, type-registration order) may reach a symbol or a cross-function attribute. Symbols are unique (checked at codegen start). Checked by StableNamesLocalityTest and the self-compile censuses (`legacySymbols`, `legacyLambdaSymbols`, `qualSpecIdRendered` = 0).** |
| CGEN_099 | "every type id code generation emits … **is a stable type key (`2^32 + H(layout key)`) listed in the table's `type_keys`; inside `eco.type_table` every id is the dense rank of its key in ascending key order. `EcoDensifyTypeIds`, the first pass of every native pipeline and the first step of eco-jvmc, rewrites every key outside the table (`eco.dbg` `arg_type_ids`, `type_id`, `arith.constant {eco.type_key}`, `eco.flags_type`) to its rank and removes `type_keys`. After that pass, each id** is less than the length of its types array and names the entry registered for that type …" (keep the rest) |
| CGEN_036 | "When eco.dbg carries arg_type_ids each referenced type id must **be a key in the module's `type_keys` (front-end output) or, after EcoDensifyTypeIds,** refer to a valid entry in the module eco.type_table" |
| CGEN_101 | "Every id is an i64 constant **marked `eco.type_key`** from Functions.registerRuntimeTypes …; **`eco.flags_type` holds the flags type's key, or `0xFFFFFFFF`**" |
| JVM_EQ_002 | "every eco.value.eq carries type_id, the type-table id **(after EcoDensifyTypeIds, which eco-jvmc runs first)** of the Mono type …" |
| JVM_DBG_001 | "arg_type_ids are passed through unchanged as plain type ids **(dense after EcoDensifyTypeIds)** …" |
| FORBID_OPT_003 | "A CAF memoization slot is keyed to exactly one emitted thunk symbol (one **spec: the funcName embeds its stable spec suffix, NAME_001**)" |
| LSS_036 | "Only Lambdas.elm … names anything **`<owner>_lambda_<k>`**" (was `lambda_NNN`) |
| CGEN_069 | append: "**Minted hoists are named `<ownerSym>_hoist_<k>` (NAME_001); the `eco/hoisted` global `hoist_<N>` names a hoist in reports only.** Deterministic: …" |
| MONO_005 / MONO_017 | append: "**`registry.symbols[i]` is the stable symbol of spec i (NAME_001); every pass that pushes onto `reverseMapping` pushes a symbol too.**" |
| CGEN_CLOSURE_006 | (if S5) "**`_closure_kind` values are stable member-key hashes; equal kinds mean equal members up to a 2^-52 collision.**" |

**Docs:**
- `design_docs/theory/compiler/mlir-generation.md:55` (names end in the specialization id → in a
  key hash), `:159` (registry dense, first use → keys plus densify), `:161` ("ids are integer
  constants" → marked constants);
- `design_docs/theory/backend/jvm-backend.md:148` ("as the compiler wrote them" → after
  densification);
- `design_docs/incremental-builds/exp-x13-fact-db.md` §5.3 and 03 §5: note that P2 is realized as a
  side table, not a renumbering pass.

---

## 10. Compile-time cost centres (for reading the measurement)

The A/B setup is one binary, `names.stable=1` against `0`, cold self-compile on an unloaded machine
(memory), front-end `--stats` phases plus backend `LoweringStats`. Approximate counts are from the
X13 model: 10.5k specs, 6.5k lambdas, 1.1k types.

| Cost | Phase | Size | Notes |
|---|---|---|---|
| `lambdaHolders` walk of the TOpt graph | Mono (init) | 1 walk, like `FreeLocals.lambdaTable` | cheap |
| member renderings `M(m)` + sig parsing | Mono (assemble) | every interned member, including pruned ones | string building; likely the largest Elm-side term |
| spec hashing | Mono (assemble) | all live specs **before prune**; a type walk per spec, hashed per character | the walk is a tree walk of hash-consed DAGs, as `toComparableMonoType` is today |
| hoist owner walk | GlobalOpt (CafHoist) | 1 fold of the graph | cheap |
| lambda table | Mlir | 1 `foldExpr` per node + 6.5k concatenations | cheap |
| tail/lazy | Mlir | O(1) each | negligible |
| type keys | Mlir | 1.1k type renders + a sort | negligible |
| `symbolOf` | Mlir | `Array.get` in place of 3 concatenations per reference | **saves** time |
| longer names | Mlir write, backend parse, symbol table | spec suffix about +11 bytes per reference; lambda names longer by the owner symbol length (about 30-50 bytes) per reference | measure `.mlir` bytes and the backend parse pass |
| `EcoDensifyTypeIds` | backend | 1 walk of every op | separate line in LoweringStats |

**Cheaper variant if the Mono-phase cost shows up** (R7): keep the member render table in the graph
and name only the specs that survive pruning, lazily, at codegen.

---

## 11. Risks and open questions (with recommended answers)

| # | Risk / question | Recommendation |
|---|---|---|
| R1 | **Cross-host hash equality.** JS and native must give the same names (Stage 5 vs 7a, JVM). | Portable `modBy` hash only (§1.1). Never use `FNV.hash`, `Bitwise` or `Hash.hashed` for names. Pin test vectors. |
| R2 | **Injectivity of the key rendering.** If two live specs render alike, the collision path fires often, and colliders get order-dependent suffixes. | Separator in record fields; members re-sorted by string; gate `qualSpecIdRendered`, `memberCycle`, `unknownMember` = 0; count collision groups (expect 0). |
| R3 | **Coupling to `renderCaptureSig`'s string format** (sig parsing). | Parser next to the renderer in `Engine.elm`, plus a round-trip test. If it proves brittle, switch `KeyLambda`'s `String` to a structured sig. |
| R4 | **Densify ordering.** A canonicalizer or CSE before the pass could merge a marked constant with an unmarked one of the same value, or drop the marker. | The pass goes first in `buildEcoToEcoPipeline`, and before `fuseUncons` on the JVM. Error on a marked site below 2^32. The lit test pins it. |
| R5 | **Hidden name parsers.** | Found: CallTargetValidity, JoinpointUniqueId and CEcoValueLowering (elm-test); JVM `monoSymbol`; `EcoListTemplate` debug; `box-census.py`; `CheckEcoClosureCaptures` (`_lambda_`). All handled above. Grep again for `"_$_"` and `_lambda_` before landing S2c and S3. |
| R6 | **Residual locality gaps by design:** (i) a holder edit shifts its own unchanged escaping lambdas' ordinals, and through them importers' keys (03 §5); (ii) CafHoist's owner changes when a new sharer with a smaller symbol appears; (iii) Cycle holder choice; (iv) inlining changes a caller's lambda ordinals (the caller changed anyway). | Accept them. Measure (i) with the S6 dump. The Origin split (`CopyOf` callee) is a later refinement. |
| R7 | **Naming pruned specs wastes time** (about 6.6k code-bearing specs are pruned after inline, MONO_022). | Measure first. If it matters, use the lazy variant (§10). |
| R8 | **Test churn from new record fields** (11 + 15 test files). | Mechanical edits. The legacy fallback keeps hand-built graphs working. |
| R9 | **Text order is still SpecId order.** A text-level cache still sees moves. | Out of scope; optional S7. |
| R10 | **Class B local names still churn in text.** They reach SSA names via `"%" ++ name` (`Functions.elm:850-868, 951, 1284-1292, 1455`; `Lambdas.elm:196-215, 335`), not symbols or bytecode (X1). | Leave them (§12). A later per-spec alpha-renaming pass would fix all of them at once. |
| Q1 | Must `_closure_kind` be unique program-wide? | No. Nothing reads it. Use hashes (S5). |
| Q2 | Keep the `names.stable` flag after measuring? | Keep it one release as an escape hatch (hash token `nst`), then delete the legacy path. |
| Q3 | Drop the hash suffix for a global with one spec (`M_f`, as in the X13 model)? | No. A second spec would rename the first, which is not local. |

---

## 12. Residual counter-derived strings after S1 to S5

**In symbols and cross-function attributes:** none of the kinds above remain. What is left:
- **`eco.type_table` contents.** Ranks and `fields`/`ctors` positions shift when any type is added;
  this is inherent to one table per program.
- **Function emission order** (SpecId order; see S7).
- **The `_h62ar<specId>_<i>` parameter names.** `MonoOpt/InlineSimplify.elm:841` embeds a SpecId in
  a local name. It reaches SSA text through `"%" ++ name` when that parameter is emitted. It is
  function-local, but it is the one local name carrying a whole-program counter. Rename it to
  `_h62ar_<i>` if the S6 dump shows it.

**Class B, function-local text only:**

| Name | Minted | Counter scope today | Resets per function? |
|---|---|---|---|
| `mono_inline_N` | `MonoOpt/InlineSimplify.elm:2878-2885` (init `:2850`) | whole post-mono inline pass | no |
| `mono_cse_N` | `MonoOpt/Cse.elm:476` ("numbered across the whole graph", `:42`) | whole graph | no |
| `$ka<N>` | `Monomorphize/Solver/Translate.elm:3168-3172` (`S.kernelArgCounter`, `Engine.elm:2051`, run-global) | whole solver run | no |
| `_kv<N>` | `PreMono/TypedKernelValues.elm:739, 866` (init `:154`, threaded across nodes) | whole pass | no |
| `_eta<N>` | `PreMono/EtaExpand.elm:1998-2017` (init `:245`) | whole pass | no |
| `_pi<N>` | `PreMono/InlineSimplify.elm:1848` (init `:248`) | whole PreMono inline run | no |
| `_h62ar<specId>_<i>` | `MonoOpt/InlineSimplify.elm:841` | per spec, but embeds the SpecId | n/a |
| BytesFusion `<prefix>_<n>` | `GenerateMlir/BytesFusion/Reify.elm:3320-3323` (init `:2949`) | per decoder compile | yes (local) |
| SSA `%N` | `Context.freshVar` (`Context.elm:812-820`) | reset at every function start (`Functions.elm:153, 236, 778, 872, 963, 1309, …`; `Lambdas.elm:266`) | yes |
| `nextOpId` (op ids) | `Context.elm:825-829` | whole codegen | no, but never printed. After S1 its only symbol uses are gone. |
