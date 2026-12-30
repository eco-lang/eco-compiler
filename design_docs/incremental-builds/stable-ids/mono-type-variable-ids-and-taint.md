# Type-variable ids and number taint: where they come from, and a stable form for records

Research for `plans/incremental-front-end-05-skip-global-phase.md` ("An open id problem: taint
keys"). Date 2026-12-21. Code read: `/work/compiler/src` (live tree). Nothing under `/work` was
changed. Scratch: `/tmp/stable-ids/research2/tvars/`.

Labels: **[code]** verified in code (file:line given); **[measured]** from a run; **[inferred]**
reasoning from code, not checked by a run or an exhaustive search; **[doc]** a design document's
claim, with my check of it.

## 0. Headline

1. **Raw MVarIds are minted once for the whole merged program** in `AssignMVarIds.assignIds`: all
   annotations first, then all nodes, each in global key order. Any added or removed type variable
   earlier in that order shifts every later id. The per-module `.ecot` artifacts hold names and
   module-local solver-root indices, never MVarIds. **[code]**
2. **The taint table is now effectively per definition.** Since the F4 fix of 2026-12-17
   (`plans/eco-0.3.0-elm-exp-issue-fixes.md` L686-705), `harvestSuperTableExcept` skips Points
   minted by isolated loads (every callee-scheme instantiation) as well as the item's own
   annotation variables. The only keys that can be harvested are **the non-annotation type
   variables of the node the item walks** (its own body, a Link target's body, or the whole Cycle).
   Fresh ids minted during monomorphization are never keys. **[code]** for the harvest and the
   load sites listed in §2.3. That no shared load of another definition's types exists is
   **[inferred]**; I did not check every `loadTypeS` call exhaustively.
3. **The cross-definition taint evidence in the design docs is stale.** X7 (run 2026-10-06) found
   "`List.reverse`'s variable tainted by `Borrow.buildSCC`" and "204 of 258 `hasNumberVar` answers
   cross-owner". That was before F4, and that flow is exactly what F4 removed. X7's "owner" also
   means a requester module, not a definition: two specs of one definition can have different
   owners. Doc 10 §3.5's "cleaner fix: stop harvesting callee annotation variables (X7 option 3)"
   **is already implemented**. **[code + doc]**
4. **Recommended stable form:** name a taint key by **(the owner node's global name, the ordinal of
   the variable's first occurrence in that node's `BodyHash` numbering)**. Record each read as
   (name, value read), and each harvest write as a name in the effect log. That is option (a),
   applied to the only class that can be tainted, plus option (b)'s "store the value". The name is
   valid exactly when the owner's body hash is unchanged, and the read set already holds that hash.
   Clean-build output is unchanged, because this is bookkeeping only. Add a checked invariant: every
   harvested key belongs to the walked node.

## 1. Where the ids come from (question 1)

### 1.1 Type checker

- `Compile.typeCheckTyped` (`Compiler/Compile.elm:360-470`) runs the solver per module and copies
  out of the union-find store, before dropping it **[code]**:
  - node types as `Can.Type Name`;
  - `nodeVars`, normalised to roots;
  - annotation variables, normalised to roots;
  - **scheme roots** per definition: a map from each type-variable *name* of the definition's
    annotation to `RootedVar {var = Pt rootIdx, super}`. For annotated definitions they come from
    the binder variables (`normalizeAllSchemeRoots`, `:409`). For unannotated ones they come from a
    lockstep walk of the inferred annotation (`extractBinderRootsFromInferred`, `:420`).
  - arrow stamps: `SolverRoot idx` in every `TLambda` slot the lockstep walk reaches
    (`stampAndInternNodes`, `:448`).
- Node-type variable names are generated **in one naming scope per module**, so one generated name
  is never reused for another variable (`Type/Type.elm:662-683`, `toCanTypeBatch`). Annotation
  names are reserved. **[code]**
- A root index is a Point of that module's solver store. It means nothing outside the module
  (`SolverRoots.elm:8-20`; `IR/Typed/Optimized.elm:143-151`). It is not stable under edits to the
  module: point numbering follows solver allocation order. **[inferred]**

### 1.2 What the cached artifact holds

- The `.ecot` typed object (`Builder/Stuff.elm:171-176`) stores `LocalGraph Name`
  (`Optimized.elm:643-675`) with the scheme roots (`globalSchemeRootsEncoderS`, `:2232`).
  Variables are **names**; arrows carry module-local `SolverRoot` indices. **No MVarId exists in any
  artifact.** **[code]**
- The `tvar` solver points in `Meta` are absent from a decoded graph (`BodyHash.elm` header,
  "absent from a decoded graph"). **[code, from the comment]**

### 1.3 AssignMVarIds

`Compiler/PreMono/AssignMVarIds.elm`, called once per build from `EntryPrep.assignIn`
(`PreMono/EntryPrep.elm:99-106`) on the merged `GlobalGraph Name`. **[code]**

- **Three independent supplies** in `GlobalMVarState` (`:81-95`), each starting at `Id.first`
  (`Core/TypeIds.elm:61-126`):
  - `nextId` for MVarIds;
  - `nextLam` for SrcLambdaIds;
  - `nextArrow` for ArrowIds.

  They are separate counters in one record. They do not share one integer space, with one
  exception: monomorphization's member ids continue from `nextLam` (`Solver/Monomorphize.elm:3596`,
  `nextMemberId = Id.toComparable mvarState.nextLam`), so **source-lambda ids and member ids share
  one space**.
- **Order:** `rewriteAnnotationsByGlobal` over every annotation, then `rewriteNodes` over every
  node, each in `DMap` key order of the merged program (`:237-262`, `:396-420`, `:467-496`). A
  definition's ids are therefore in two non-contiguous ranges (annotation, node), and their values
  depend on everything that sorts before it.
- **Scopes:** each annotation, each global's node, each local `Def`/`TailDef` and each Cycle value
  is a scope (`withFreshBinding`, `:212-221`; `rewriteDef`, `:1059-1090`; `rewriteValueDefs`,
  `:1022-1034`). Within a scope, one name means one id (`ensureMVarId`, `:301-315`).
- **Solver roots:** `ensureBinder` (`:377-385`) sends a name to `ensureMVarIdForRoot` (`:346-370`)
  when the *global's* scheme roots list it. The id is then keyed by `(home module, rootIdx)` in
  `rootEnv`, which persists across the whole walk. So every occurrence of that root, in the global's
  annotation, in its node, and in its local scopes, gets **one** MVarId. Arrows work the same way
  through `arrowRootEnv` (`ensureArrowIdForRoot`, `:179-205`).
- **Why roots are shared:** the item's store must load an annotation variable and its occurrences
  in the body to the same Point, and an annotation arrow and the matching body arrow to the same
  set slot. Otherwise a lambda-set fact written through one is invisible through the other
  (`design_docs/theory/compiler/lambda-set-specialization.md:38`; `AssignMVarIds.elm:28-35`).
  **[code + doc]**
- **Do roots cross definitions?** Only names in a definition's *annotation* go through roots (the
  scheme roots are built from annotation names only: `Compile.elm:409-431`). Two globals share an
  MVarId only if the solver put their annotation variables in one class. Elm generalises each
  top-level definition, so that happens only inside an unannotated mutually recursive group, which
  becomes one `Cycle` node. **[inferred]**: there is no census of roots used by more than one
  global. The plan's phrase "shared across a module's definitions through solver roots" is true
  mainly *between a global's annotation and its own node*. A side effect, also [inferred]: a
  `Cycle` node is walked with the roots of its key global only (`rewriteNodes`, `:478-481`), so
  other members' annotation ids may not match their bodies' ids.
- **Super table seed:** `freshMVarId` (`:275-292`) records a super-type per id. For a rooted id it
  comes from the root (`rooted.super`); otherwise it comes from the name prefix (`superOfName`,
  `:320-334`). This becomes `superStatic`, and `superTable`'s starting value.

### 1.4 Later minting of MVarIds

| Where | What | Enters superTable? |
|---|---|---|
| Pre-mono passes via `AssignMVarIds.freshMVarId` from `Fresh.freshenCopy`/`freshenType` (`PreMono/Fresh.elm:220, 347`) | re-minted variables of copied subtrees (InlineSimplify, off by default: `Config.elm:809`) | yes, as static entries, copying the original's super |
| `Fresh.freshenArrows` (TypedKernelValues, TypedDebugValues) | new arrow slots, **same** variables (`Fresh.elm:33-35`, `TypedKernelValues.elm:58-63`) | no new ids |
| `Fresh.mintNewNode` (EtaExpand, etc.) | mints lambda and arrow ids only; "Type variables are never minted" (`Fresh.elm:882-888`) | no |
| `Fresh.freshenCopy`'s record-extension exception: keeps the *original* id when the substitution is not a variable (`Fresh.elm:29-33`) | the only way a callee's id can enter a caller body (InlineSimplify only) | — |
| Monomorphization: `S.nextMVarId` continues from `mvarState.nextId` (`Monomorphize.elm:3593`) | zonk residuals for Points no load named (`Store.residualIdC`, `Store.elm:2600-2610`); `Translate.elm:3100` (`cutAfter`); `KernelAbi.remapEcoVarsFresh` (`Translate.elm:4402-4414`); `Translate.elm:7593` | **never**: harvest walks `revMemo` only, and these ids are not in it |
| `State.initMVarEnv` / `freshMVar` (subst engine, and `Translate.elm:4635` with `superStatic`) | a local copy of the env | not the run's table |

**Instantiation, let-polymorphism, kernel values in the solver engine.** **[code]**
- A callee's scheme is instantiated by `Store.loadTypeIsolated` (`Translate.instantiate`,
  `Translate.elm:4510-4512`; `instantiateLss`, `:4519-4525`). This mints **no new MVarIds**: the
  Points are new, and the reverse memo maps them back to the *callee's own* annotation ids
  (`recordVarC`, `Store.elm:595-606`). A residual read back from such a Point is written as
  `MVar <callee's annotation id>`.
- Local let-bound definitions are loaded through the shared memo (`Store.loadTypeS defCanType`,
  `Translate.elm:4977, 5075`), so their generalised variables are ordinary body ids of the
  enclosing node.

### 1.5 SrcLambdaId and ArrowId (brief)

- **SrcLambdaId:** stamped by AssignMVarIds on every `Function`/`TrackedFunction`, then by
  `Fresh.mintLamId` for pre-mono nodes. They are LSS member ids in mono (`Engine.srcLambdaKey`; a
  dense `Array` index in `env.lambdaFreeLocals`). Run-wide, unstable.
  - **[measured]** 15,777 source-lambda ids on the self-compile, including pre-mono mints
    (LSS report `members: 92136 total (15777 source lambdas, 76359 interned)`; `lambdaTotal` =
    `nextLam - first`, `Monomorphize.elm:3612-3614`).
  - Stable form today: holder plus pre-order ordinal (`FreeLocals.lambdaHolders`, used by K4).
- **ArrowId:** used only as a key of the per-item `arrowMemo` (`Engine.elm:2312`, reset in
  `clearedAux`, `:2340`) and for censuses and `stripArrowIds` equality (`Translate.elm:2506-2537`).
  No run-wide table is keyed by ArrowId, so it needs normalising only in hashes, which BodyHash
  does. **[code]**

## 2. The number-taint table (question 2)

### 2.1 Data

- `S.superTable : Dict Int Vars.SuperType`, keyed by `mvarIdKey = Id.toComparable`
  (`Engine.elm:2218, 3649-3651`). It starts as `mvarState.superVars` (`Monomorphize.elm:3592`).
- `Env.superStatic`: the same seed, never changed (`Engine.elm:2153-2170`; `Monomorphize.elm:3609`).
- Values: `Number`, `Comparable`, `Appendable`, `CompAppend`. Only `Number` is ever added during the
  run. **[code]**
- **[measured]** none on this tree; no existing flag prints its size.
  - `plans/kv-stores-and-interning.md:2552` quotes a census of 1,085 entries (static plus
    harvested, older tree).
  - X7 counted 50 tainted keys pre-F4.

### 2.2 Writer: `harvestSuperTableExcept` (`Engine.elm:3499-3555`)

- **When:** once per item, right after translation (`processItem`, `Monomorphize.elm:3953-3956`),
  before `finishNode`.
- **What:** every Point of the item's store that the reverse memo names (the first MVarId to mint
  it) and whose content is `FlexSuper Number` or `RigidSuper Number` is inserted as `Number`.
  Two exclusions:
  - the item global's annotation ids, `resolution.annIds`: the ids in the node's own types,
    following Links up to depth 8 and taking every Cycle member (`nodeAnnotationIds`,
    `Monomorphize.elm:4246-4300`);
  - Points minted by isolated loads (`ItemAux.isolatedVarPoints`, F4, 2026-12-17).
- **Which ids can be named by the reverse memo of a shared load?** Shared loads take Can types
  from the walked node:
  - the definition type `meta.tipe` (`defineFrom`, `Monomorphize.elm:4143-4146, 4305`);
  - expression metas and local-def types (`Translate.elm:1146, 1331, 1352, 1538, 1596, 1768-1801,
    3779, 4592, 4977, 5075`).

  Callee annotations are instantiated isolated (`Translate.elm:1647-1700, 2732, 2777, 4510-4525`).
  Signature inference runs in `withScratchStore` (`Engine.elm:2949-2993`), which restores `store`,
  `memo` and `revMemo`, so it never harvests. **Hence the harvested keys are the non-annotation
  ids of the walked node.** **[code for the cited sites; exhaustiveness inferred]**
- Mono-minted ids are never harvested (§1.4). **[code]**

### 2.3 Readers

| Reader | Site | Ids it looks up | Effect |
|---|---|---|---|
| Zonk of an unresolved `FlexVar`/non-number `FlexSuper` Point | `Store.residualWithTaintC`, `Store.elm:2577-2592` (called from `zonkToMonoC`, `:2529-2563`) | the reverse-memo id: an own body id, **or a callee's annotation id from an isolated load** | `MVar id CNumber` vs `MVar id CEcoValue`. **This changes spec keys** (CNumber keys as `Int`, CEcoValue as boxed: `theory/compiler/monomorphization.md` `leafKeyTag`), so it changes which callee spec is demanded |
| `residualForVar` | `Store.elm:3605-3614` (used at `:3269`) | an own body id | same |
| `FlexSuper Number` Points | `zonkToMonoC`, `Store.elm:2545-2550` | — | `CNumber` **without** reading the table |
| Number-multi eligibility | `Translate.hasNumberVar`, `Translate.elm:5322-5327`, via `isNumberMultiEligible` (`:5307`) | free ids of a let-def's Can type (body ids) | chooses the per-use-type let path |
| Kernel licences | `Engine.isScalarVar` (`Engine.elm:3654-3672`) from `Translate.elm:2183` (report only), `:4451` (poisons sets when the licence fails), `LssInfer.elm:1940` (signature inference), `Monomorphize.elm:4365` (`licensedKernelAliasNode`) | ids in the kernel reference's Can type in a body | lambda-set precision |
| Prune's close | `Monomorphize.elm:4718-4723` → `Prune.pruneUnreachableSpecs` (`Prune.elm:263-290`), `State.isNumberVar` (`State.elm:158-166`) | every residual `MVar` id in every live node and `reverseMapping` type, with the **end-of-loop** table | `MVar id CEcoValue` → `MInt` when the id is now `Number` |

### 2.4 Semantics in plain terms

- A *number variable* is Elm's `number`-constrained type variable: Int or Float, and **Int when
  nothing decides it**. Prune closes it at the end (`monomorphization.md`, "`number` stays open
  until the prune"; MONO_028; MONO_002).
- The static entries say what the type checker knew (`number`, `comparable`, ...).
- A harvested `Number` entry says that **this variable turned out to be a number in some item's
  store, and the rule (MONO_028, as amended by F4) is that it then holds in every spec**.
- Later items read the variable back as an open number rather than a boxed value. Prune closes
  residual boxed occurrences of it in *earlier* items' nodes to `Int`.

Example **[inferred; illustrates the mechanism, not checked on a build]**:

```elm
total : List number -> number
total xs =
    let
        pick a b = a        -- local, generalised in the type checker: pick : p -> q -> p
    in
    List.foldl (\n acc -> pick (acc + n) n) 0 xs
```

- The type checker generalises `pick`, so `p` and `q` are *body* variables of `total`: not in its
  annotation and not `number`-named.
- Monomorphization loads `pick`'s type once per item through the shared memo, so `p` and `q`
  unify with `total`'s `number` in that item's store.
- In the spec of `total` at an open number (a demand like `total []` that nothing fixes), `p`'s
  Point is `FlexSuper Number` at item end, so `p` is harvested as `Number`. `total`'s own `number`
  is excluded as an annotation variable.
- A spec of `total` at `Float` translated *earlier* never read `p` as a residual.
- A spec translated *later* answers `hasNumberVar(pick's type) = True`. Here that changes nothing,
  because `isNumericFixableShape && containsCNumber` is false at `Float`.

In general the answer depends on which specs of the same definition ran first. That is the order
dependence.

### 2.5 Why the content depends on processing order

- The table only grows, and each item reads it as it stands when the item runs. Whether an earlier
  spec of the same definition harvested a key decides:
  - CNumber vs CEcoValue at zonk (and so the demanded callee keys);
  - number-multi eligibility;
  - licence outcomes;
  - inside signature inference, which is lazy, at first demand (`LssInfer.elm:40-47, 420-460`;
    review 1, A3).
- Prune's close is order-free: it uses the final table.
- **[measured, X7, pre-F4]** 582 licence checks, 0 flips. **[measured, this run]**
  `kernelLicensed=41876`, `widenedByKernel=587` (LSS report), so licence checks are frequent.
  Whether any of them reads a harvested key is unmeasured.

## 3. Which variables can carry taint across definitions (question 3)

| Class | Harvested (a key)? | Read where | Natural stable name | Stable under unrelated edits? | Under edits in the same module? |
|---|---|---|---|---|---|
| (a) a definition's own scheme (annotation) variable | **Never**: excluded in its own items (`annIds`), isolated everywhere else (F4) **[code]** | everywhere it appears: own items, and other items' residuals from instantiation; always the static value | (definition, ordinal in the node's numbering); `meta.tipe` is in the node | yes | yes if the definition is unchanged; the value is static (`superStatic`, from the root or the name) and so a function of the defining module's typed artifact |
| (b) module solver root shared by several globals | only as (a): those are annotation variables of a Cycle, all in `annIds` (Cycle case, `Monomorphize.elm:4267-4268`) **[code for annIds; sharing pattern inferred]** | as (a) | (Cycle node's key global, ordinal) | yes | yes while the cycle is unchanged |
| (c) fresh ids minted during monomorphization | **never** **[code]** | Prune (always "not number"); record hashes | (item filing key, ordinal): K3-like, already used for record hashes | n/a: the value is constant | n/a |
| (d) non-annotation variables of a node: local let-scheme variables, inner expression variables, pre-mono re-minted ids (none by default) | **the only harvested class** **[code + inferred exhaustiveness]** | specs of the same definition; specs of globals that **Link** to it; members of the same **Cycle**; signature inference of that definition (`LssInfer.elm:1940`); Prune (residuals in those same nodes) | **(owner node's global name, BodyHash ordinal)**: the owner is the node walked, following Links; the whole Cycle for a cycle | **yes**: BodyHash numbers per node and ignores ids from elsewhere | the ordinal can shift only when *this* node changes, and then its body hash changes and invalidates every record that read it |

**Does taint cross definitions?** Only through **Links** (alias `g = f`: `g`'s items translate
`f`'s node and harvest `f`'s ids) and **Cycles** (one node shared by several globals). Both are
"same node", so a node-keyed name covers them. With InlineSimplify on, `freshenCopy`'s
record-extension exception can put a callee's id in a caller body, which would be a real
cross-definition key. It is off by default. **[code + inferred]**

**Does taint cross specs?** Yes, and that is the real order dependence: spec A of `f` harvests,
spec B of `f` reads.

**Residual MVar ids inside nodes** (needed by the fallback route and by Prune's close):
- a class (d) id names a node variable: use (node, ordinal);
- a class (a) id from an isolated callee load: (callee node, ordinal), with a static value;
- a class (c) id: (item, ordinal), constant "not number".

## 4. Measurements (question 4)

**[measured]** One cold self-compile on 2026-12-21:
- compiler `/tmp/stable-ids/monokeys/bin/eco-m1e`, source snapshot `sid-m0-base`;
- config `{"mono":{"lss":{"report":true}}}`, `--optimize --stats`, solver engine, LSS on;
- output under `/tmp/stable-ids/research2/tvars/out/rep.*`; wall 1:30, monomorphization 51.6 s
  (inflated by the report).

| Quantity | Value | Source |
|---|---|---|
| source-lambda ids (AssignMVarIds + pre-mono) | 15,777 | LSS report `members:` |
| interned members | 76,359 | same |
| join flush rounds / re-translations | 1 / 1 | `join flush:` |
| μ-ties | 1 | `muTie: tied=1` |
| licence passes in translation / arrows widened by kernel | 41,876 / 587 | `sigflow:`, `widened:` |
| definitions / specs keyed (earlier N6 dump) | 14,504 / 54,206 | `/tmp/stable-ids/monokeys/out/dump-m1e-base.txt` |

**Not available from any existing flag:**
- the MVarId count;
- the ArrowId count (`arrowTotal` is printed only with `lss.arrowCensus`, `Monomorphize.elm:3415`);
- taint entries;
- reads by items other than the writer.

`FEStats` has no such counter, and `Config.elm` has no such dump.

**Instrumentation needed** (about 30-40 lines; not built):
1. `Monomorphize.initState` (`:3579`): record `assigned = nextId - firstMVarId` and
   `static = Dict.size superVars`. In `Pipeline/Steps.elm:205-243`, record the state before and
   after the pre-mono passes to split AssignMVarIds from pre-mono mints.
2. End of drain (`Monomorphize.elm:4718`):
   - `monoMinted = s.nextMVarId - mvarState.nextId`;
   - `harvested = #keys with superTable = Number and superStatic ≠ Number`.
3. Writer and reader attribution:
   - add `taintWriter : Dict Int (globalId, specId)` to `S`. Fill it in `harvestSuperTableExcept`
     when a key first becomes `Number` (`Engine.elm:3540-3546`).
   - In `isScalarVar` (`Engine.elm:3663`), `hasNumberVar` (`Translate.elm:5325`) and
     `residualForVar` (`Store.elm:3606`), count a hit on a harvested key as same-spec,
     same-global or other-global, using `s.currentGlobal` and `itemAux.currentSpecId`.
   - `residualWithTaintC` (`Store.elm:2577`) is pure in `ZonkCtx`: add a counter field there, the
     way `ecoReads` is carried.
   - In Prune, pass the writer map and count closes per writer, by the global of the node being
     closed (`Prune.elm:264-272`).
4. To test claim §3 directly: invert BodyHash's per-node `Ids.mvars` numbering into
   `MVarId → (owner, ordinal)`, and count harvested keys whose owner is not the walked node
   (expected 0, apart from Link and Cycle).

Print all of this on an `NAMES`-style stderr line.

## 5. Options for a stable taint key (question 5)

What exists today. **[code]**
- `BodyHash.hashNodeWith` (`IR/Typed/BodyHash.elm:327-336`) numbers MVarIds per node by first
  occurrence (`ordinal`/`mvar`, `:238-254`). The numbering is internal (`Ids.mvars`); only the hash
  is returned.
- A `Link` is hashed as its target's hash (`:116-152`); a `Cycle` is hashed whole (`:358-364`).
- `MonoKeys` record hashes number every type-variable id **per item node** by first occurrence
  (`MonoKeys.elm` header: "every type variable id by the ordinal of its first occurrence in the
  node"). Filing keys treat every `MVar _ CEcoValue` alike and `MVar _ CNumber` as `Int`.
- Neither keeps a variable's identity *across* nodes, which Prune's close and any taint read need.

### (a) Name each taint-carrying variable by (owner, ordinal)

- **Form:** `(globalName of the node walked, ordinal in that node's BodyHash numbering)`.
  - The owner follows Links (the target's node) and takes the Cycle's key global for a cycle.
  - Annotation ids that occur only in the annotation, not in the node, would need an
    `("ann", ordinal)` sub-space. They are never harvested and their value is static, so they do
    not need recording at all; the read set's body hash plus annotation hash covers them.
- **Code:**
  - expose `Ids.mvars` from `BodyHash.hashNodeWith` and build one inverse
    `Dict Int (owner, ordinal)` in `MonoKeys.init`, using the same walk (about 0.6 s today for the
    hash; memory is one entry per id);
  - in `harvestSuperTableExcept`, log the names of newly written keys;
  - at the five reader sites, log (raw key, value) and convert to names at item end;
  - the record gets `taintReads : List (name, Bool)` and `taintWrites : List name`.
- **Cost:** small next to the 2.3 s of N6. **[inferred]**
- **Clean build:** unchanged (bookkeeping only).
- **Stable:** under every edit outside the owner node.
- **Still order dependent:** the *values* read (which earlier specs of the same definition
  harvested). Replay must validate reads in read order (the plan's rule 2), and a changed spec of
  `f` can flip taint seen by other specs of `f` only.
- **Fits on MonoKeys:** yes; it reuses K1's walk.

### (b) Record the value read through a stable path

- Needed in any case for *validation*: an entry "taint of (f, 7) was Number" is the read set's
  hash input.
- On its own it does not cover **writes**: the effect log must say *which* variable became
  `Number`, so that later misses and Prune see it. A positional path ("position p of the demanded
  type of spec K") names a Point in one store, not the variable the table is keyed by.
- So (b) is the *value* half of (a), not an alternative.
- Reads of class (a) or (c) ids need no entry: the value is a function of inputs already in the
  read set (static) or constant.

### (c) Restructure taint so it is not a run-wide table

- **What the docs found:**
  - X7: scope per owner; "never output-identical"; 24 keys harvested in more than one owner;
    3 residuals tainted cross-owner; 0 licence flips. Option 3, "stop harvesting callee annotation
    variables", is **now done** (F4).
  - X7b: 23 multi-owner keys, 5 specs with cross-owner taint, 0 flips.
  - Doc 10 §3.5: replace translation-time reads by "static ∪ import closure's harvests ∪ own", in
    canonical order (changes output); Prune's close can be linked exactly; it "matters for 2-3
    residual vars".
  - All of that predates F4, and "owner" there is a requester module, not a definition.
- **Post-F4 reading:** a table keyed **per owner node** (`Dict owner (Dict ordinal Super)`) is the
  *same table* re-indexed, if §3 holds, so **clean-build output is unchanged**. That is (a) as a
  data structure.
- **Making it order-free** needs a per-definition fixpoint: re-translate a definition's earlier
  specs when its taint grows, as dirty rounds do, or pre-compute taint per definition. That
  changes output (more CNumber at zonk, so different callee keys) and costs re-translations. Not
  needed for replay.

### (d) Per-module numbering in AssignMVarIds plus a module prefix

- **Feasible mechanically:**
  - MVarIds are used as `Dict Int` keys (`superTable`, `superStatic`, `memo`, `annIds`) and as
    reverse-memo *values*;
  - I found no dense `Array` index by MVarId and no ordering comparison (grep of
    `Monomorphize`, `PreMono`, `IR`); **[code, grep-level]**
  - so a packed `(moduleHash, local)` integer would work as a key.
- **Weaker than (a):**
  - the walk is "annotations, then nodes" in key order, so any edit in a module renumbers its later
    definitions;
  - module-local root indices also change on any edit to the module;
  - pre-mono and mono mints need their own spaces;
  - it changes the graph's numbering, so an output-identity gate is required (review 1, D1/D3).
- **Gains nothing** for records, which are validated per definition anyway. **Not recommended.**

### Recommendation

Use (a) with (b)'s values:
- taint keys are named `(owner node, BodyHash ordinal)`;
- reads are stored as (name, value) and writes as names;
- residual `MVar`s in stored nodes are named by owner and ordinal for reverse-memo ids, and as
  item ordinals for mono-minted ids.

Add a check, counted and expected 0: **every harvested key's owner is the walked node**. That
turns §3 from an inference into an invariant, and flags InlineSimplify's retained-id case.

Fix the plan's text:
- "taint flows across definitions" should read "across specs of one definition (and Link/Cycle
  sharers)";
- the X7 figures should be marked pre-F4.

## 6. Other read-set and effect-log entries (question 6)

| Entry | Raw form today | Stable form available in MonoKeys? | Same problem? |
|---|---|---|---|
| Demand-qualified members (`ItemAux.demandQualified : Dict raw minMemberId`, `Engine.elm:2309`; built by `demandQualifiedFor`, `Monomorphize.elm:4052-4072`, from the demanded type's members via `lambdaQualified`) | raw SrcLambdaId → smallest member id | Yes: K4 member keys; raw → holder name (K4 already does this) | **Value** order-dependent: `min` over interning order. 1 tie on this run (`muTie: tied=1`). Needs a content-order tie-break (part 03 B4), not a naming fix |
| First-minted lambda ids (`firstMint : Kv (specId, raw) (memberId, MemberKey)`, `Engine.elm:585`) | SpecId, raw id, member id | Pieces exist: filing key (K2), holder ordinal, K4 key; not assembled as an entry | No new problem; 1 re-translation on this run |
| Flex marks (`lssStats.flexCtorSpecs : Dict SpecId ()`, `Engine.elm:213`) | SpecIds of *other* specs | Yes: filing key (K2) | No; a set union, order-free |
| Widened keys (`specWidenedKeys : Array (Maybe (Hashed MonoType))`, `Engine.elm:583`) | per SpecId, a MonoType holding member ids and MVar ids | Yes: `keyTypeHash` (CEcoValue alike, CNumber as Int, members by K4) | Only "first creator wins", inert at budget 0 (`byBudget=0` this run) |
| Call memo (`callMemo : SpecKeyMap (type, type, SpecId)`, `Engine.elm:607`) | key holds member ids; value a SpecId | Yes: global + `keyTypeHash`; SpecId → filing key | No naming gap; the effect-log gap (a hit does not enqueue; review 1 B3) is separate |
| **Residual MVar ids in stored nodes and registry types** | raw MVarIds | **No**: record hashes number them per node, losing cross-node identity | **Yes**: the same problem as taint keys; same fix (§3 last paragraph) |

## 7. Still unknown

- Exhaustiveness of "only the walked node's ids are harvested": needs the §4.4 check on a build.
- Count of MVarIds, harvested keys and cross-spec or cross-global reads on today's tree (§4
  instrumentation).
- Whether any root is shared by two globals outside a Cycle, and whether a Cycle member's
  annotation ids match its body ids (AssignMVarIds uses the key global's roots for the whole Cycle
  node).
- Whether a body variable unified in the mono store with an annotation variable can be harvested
  in an open-number spec and then mis-close a boxed residual in another spec of the same
  definition. That would be F4's bug class one level down. MONO_028 says the table keeps "only
  numbers that hold in every spec", but nothing enforces it for body variables. Worth a targeted
  test.
- BodyHash includes source positions (N7). The ordinals do not depend on positions, but the
  validity hash does, so a position-only edit invalidates taint names needlessly until N7 lands.
