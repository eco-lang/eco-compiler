# Stage B: FloatMinMax, KnownCtorCase, GlobalOptimize (wrap, regroup, LetGroup, AbiCloning, MemberArity, annotate), Cse HashOnly, CafHoist dataOnly

Under `Config.default`. Paths are relative to `/work/compiler/src/Compiler/`. Each claim is marked
[verified] (read in the code at the cited lines) or [inferred] (my reasoning from the code).

## 0. Order and the flags that gate each step

- `Pipeline/Steps.elm:743-767` `inline`: `FloatMinMax.rewrite` runs first and always, then
  `InlineSimplify.optimize` if `inline.postMono` is on. [verified]
- `Steps.elm:776-783` `knownCtorCase`: `KnownCtorCase.run {fold = repr.knownCtorCase}`. [verified]
- `Steps.elm:794-800` `prune`: `Prune.pruneAfterInline`. Pruned specs get `Nothing` in
  `reverseMapping` (`Monomorphize/Prune.elm:304`). [verified]
- `Steps.elm:907-914` `globalOptCore` passes `mono.lss.stamp.census` (False), `mono.lss.report`
  (False), `mono.stagingReport` (False) and `borrow` (enabled=False) (`Config.elm` default, lines
  ~814-855). [verified] So the GenCallCensus and Borrow steps are inert by default, and the census
  and report tallies in AbiCloning are off.
- `Steps.elm:926-963` `cse`: `cse.enabled` is False and `hashMerge` is True, so it runs
  `MonoCse.run {mode = HashOnly}`. [verified]
- `Steps.elm:974-994`: dedupe is off. [verified]
- `Steps.elm:1001-1019` `hoist`: `CafHoist.run {dataOnly = not hoist.enabled = True, minNodes=3,
  maxHoists=8192}`. [verified]
- `GlobalOptimize.globalOptimizeWithStats` (`MonoOpt/GlobalOptimize.elm:202-246`) runs these steps
  in order: `wrapTopLevelCallables`, then `Staging.regroup`, then `LetGroup.orderGroupCaptures`,
  then `AbiCloning.abiCloningPass`, then `MemberArity.memberArities` (read from the AbiCloning
  output), then `Mono.clearLssTables {keepOrigins = borrow.enabled = False}`, then
  `annotateCallStaging`, then Borrow (skipped). [verified]
- sret/psplit/sretFresh/sretTailFuncs are not referenced anywhere in MonoOpt. The only places are
  `Config.elm` and `GenerateMlir/Backend.elm`, so those decisions belong to codegen, not this
  stage. [verified by grep]
- ListTemplate is not called by GlobalOptimize. Only `ListTemplate.blacklist` is used, in
  `Steps.inline:747`, before inlining. AbiCloning imports `ListCombinators` (for `recognize`).
  [verified]

---

## 1. FloatMinMax.rewrite (`MonoOpt/FloatMinMax.elm:37-126`)

- **Reads:** the node itself, plus the registry key of *its own* SpecId
  (`Registry.lookupSpecKey specId`, l.53). It matches elm/core `Basics.max|min|clamp`, and the node
  must be `MonoDefine (MonoClosure …)` with no captures and all params `MFloat` (l.72-73).
  [verified]
- **Writes:** it replaces the closure body with a `MonoVarKernel "Elm" "Basics" max/min` call
  (`CallDirectFlat`, `topSynth` annotation; l.110-126). It touches only that node and leaves other
  nodes alone. [verified]
- **Per-node form:** exact. `f(node, own registry key)`. No counters, no whole-program facts.
  [verified]

## 2. KnownCtorCase.run (`MonoOpt/KnownCtorCase.elm:95-140`)

- **Reads:**
  - The whole-program table `ctors : SpecId -> {name, arity}` for every `MonoCtor`/`MonoEnum`
    node (l.98-114).
  - The node body.

  `knownOf` (l.212-240) looks up the SpecId of the callee or reference in `ctors`. [verified]
- **Writes:** only the node's own body (fold the case, `bindFields`, drop the dead binding). It also
  replaces `callEdges` with `Traverse.collectSpecEdges nodes1`, a graph-level derived table (l.137).
  [verified]
- **Counters:** none. `Stats` is threaded across nodes. The only decision that reads it is
  `st2.folded > st1.folded` (l.332), which is a delta inside one `let`, so it is node-local.
  `floatOut` reuses existing names and mints none. [verified]
- **Per-node form:** exact. `f(node, {isCtor/arity/name of each SpecId the node references}})`.
  Each fact is a property of the referenced spec's own node kind (not a fixpoint), and ctor nodes
  never change. [verified/inferred]

---

## 3. GlobalOptimize step 1: wrapTopLevelCallables (`GlobalOptimize.elm:445-642`)

**What it does:**
- An `Array.foldl` over nodes in SpecId order (l.452-470) threads a `GlobalCtx {registry,
  lambdaCounter, nextSpecId, cafs}` (l.89-94, init l.113-119: `lambdaCounter =
  graph.nextLambdaIndex`, `nextSpecId = registry.nextId`). [verified]
- `MonoDefine`: `callableDefine` (l.597-642).
  - If the type is a function and the expr "computes", meaning it is neither a closure nor a
    `MonoVarGlobal` nor a `MonoVarKernel` (l.606-618), it **mints a new spec**:
    - The SpecId is `cafId = ctx.nextSpecId` (shared counter).
    - The global is `<name>_caf` in the same home, or `caf_<specId>` if the spec has no registry
      entry (l.622-631).
    - It records a `MovedCaf`.
    - The node becomes an alias closure that calls `MonoVarGlobal cafId`. [verified]
  - Otherwise `ensureCallableForNode` (l.376-423) wraps the expr if the type is a function and the
    expr is not already a closure. A global ref becomes an alias closure over the first stage. A
    kernel ref becomes a closure over the kernel's flattened ABI type with a `topSynth`
    annotation. Anything else becomes a general closure. [verified]
- Ports always use `ensureCallableForNode` (never a CAF). TailFunc, Ctor, Enum, Extern and
  ManagerLeaf nodes are unchanged (l.550-586). [verified]

**Ids drawn:**
- Every wrapper closure takes `AnonymousLambda home ctx.lambdaCounter`, a **global counter**
  threaded in SpecId order (`freshLambdaId` l.125-129).
  - `home = specHome registry specId`: the global's module, or a fixed eco module for accessors or
    missing entries (l.257-269).
  - At most one wrapper lambda per node: `callableDefine` calls `ensureCallableForNode` exactly
    once. [verified]
- Params are `arg0..argN` (`Closure.freshParams`, `IR/Mono/Closure.elm:94-98`), which is
  deterministic with no counter. [verified]
- `srcLambda = Nothing` and `lssMember = Nothing` (l.308-316), so AbiCloning later indexes a wrapper
  by its type's singleton head member as an **adopted** identity, which *blocks* that member (see
  §6). [verified: closureInfo fields; inferred: consequence via `instanceMember` AbiCloning.elm:680-692]

**Whole-program writes (cross-node):**
- The CAFs are appended to `nodes` and to `registry.reverseMapping` (l.513-528).
  `registry.nextId` is advanced, `nextLambdaIndex` is advanced (l.536), and the stable symbols are
  `StableNames.cafSymbols`: the owner's symbol with `_caf` inserted (l.531-534,
  `IR/Mono/StableNames.elm:612-614`). The forward `mapping`, `countByGlobal` and `callEdges` are not
  extended (docstring l.437-440). [verified]
- **Redirect:** after the fold, *every* node, the new CAF nodes included (the redirect `Array.map` is
  applied after the CAFs are pushed, l.513-521), has every `MonoVarGlobal s` with `s ∈ cafOf`
  rewritten to `MonoVarGlobal cafOf[s]`, keeping the reference's type (`toCaf` l.479-487,
  `redirect` l.489-505). This rewrites **other specs' nodes**, in callee position as well as value
  position. A self-reference inside the CAF body is redirected too. [verified]

**Per-node form:**
- **Own node:** `f(node, own specId/registry entry)`. This holds apart from the lambda uid and the
  cafId, which come from shared counters.
- **References in other nodes:** `g(node, S)`, where `S = { s | node s is a MonoDefine of
  function type whose expr is not Closure/VarGlobal/VarKernel }` (post-inline/prune bodies). Each
  membership is a local predicate on spec `s`'s own node: one level, not a fixpoint. [verified]
- **Deterministic replacements:**
  - The wrapper lambda id can be `(owning spec stable symbol, ordinal 0)`. It is unique because each
    node has at most one wrapper.
  - The cafId can be keyed by the owner (for example `stableSymbol(owner) ++ "_caf"`, which already
    names it) instead of `registry.nextId + k`, where k is the rank among computed defines in
    SpecId order. [inferred]
  - Note that codegen already renames lambdas to `<owner>_lambda_<k>`, with `k` the ordinal in the
    owner's *final* body's `foldExpr` order (`StableNames.elm:36-40`). The raw uid matters only
    inside the compiler (AbiCloning fingerprints, stamps; see §6). [verified doc; inferred
    consequence]

## 4. Step 2: Staging.regroup (`MonoOpt/Staging.elm:46-125`)

- `Array.map` over the nodes. In defines and tail funcs, every `MonoClosure` with at least one
  param gets its type flattened to `[params] -> rest` (`flattenTypeToArity` l.172-204), and the
  tail func's own type is regrouped (l.58-59). [verified]
- A define's node type becomes `typeOf newExpr` (l.61-66). Ports and closures inside capture lists
  are untouched. [verified]
- `MonoVarGlobal` reference types in other nodes are **not** updated. [verified: `regroupExpr`'s `_ -> expr`, l.124]
- The registry `reverseMapping` types are not updated either. [verified: only `nodes` changes, l.48]
- **Per-node form:** exact. A pure function of the node: no reads of other nodes, no counters. It
  can crash on an inconsistent graph (l.197-204). [verified]

## 5. Step 3a: LetGroup.orderGroupCaptures (`MonoOpt/LetGroup.elm:401-468`)

- `Array.map` over the nodes. In every `let`, `detectMutualRecGroup` finds the SCC of closure
  bindings at the head of the chain (l.182-265). Each member's sibling captures are moved last,
  stably (l.447-468). [verified]
- **Per-node form:** exact. A pure function of the node: no ids, no other nodes. [verified]

## 6. Step 3b: AbiCloning.abiCloningPass (`MonoOpt/AbiCloning.elm:743-869`)

**This pass does not clone anything.** It mints no specs and no closures, and creates no lambda ids.
It (a) **stamps** fields of `CallInfo` on calls, (b) in one case **rewrites a call's callee** to
`MonoVarGlobal` of an existing spec, and (c) fills the graph-level table `listCallbacks`.
[verified: no `nextId`/`lambdaCounter` access; writes at l.867, 2050-2060, 2209-2215, 1740]

### 6.1 Phase A: the instance index, a whole-program aggregate that is not a fixpoint

- `collectInstances` (l.314-328) walks every node in **SpecId order**, and each expression in
  traversal order: root closure first, then captures, then body (l.478-516). Every `MonoClosure`
  becomes an *instance* of member `m`. [verified]
  - `m` is the closure's `lssMember`, else its `srcLambda` id, else its type's singleton head member
    with `adopted = True` (`instanceMember` l.680-692). [verified]
  - An adopted closure overwrites `m`'s entry with `blocked = True` (l.491-492).
  - Members in `graph.lssBlockedMembers` are forced blocked afterwards (l.747-751). [verified]
- An instance records (l.553-574):
  - `lambdaId`
  - `captureTypes`, in capture order, so it depends on LetGroup (step 3a)
  - `paramTypes` and `returnType = typeOf body`, which depend on Staging (step 2)
  - the `ClosureInfo` and body, for fingerprinting
  - `topLevelSpec = Just specId`, only for the capture-free root closure of a define or port
    (l.368-372, 481-486)

  [verified]
- Instances are filed in buckets by `siteFingerprint`, a shallow layout key at depth 4 (l.303-307).
  Inside a bucket they go into **layout groups** by `sameSignatureLayout` (eqLayout of params and
  return, l.640-642). [verified]
  - The *first* instance in walk order becomes the group's `rep`.
  - `unanimous` means every capture layout equals rep's.
  - `fpUnanimous` means every joiner's `instanceFingerprint` equals rep's (l.587-634).
  - `charFree` means rep has no `MChar` capture (l.594).

  [verified]
- **The fingerprint** (`instanceFingerprint` l.604-610) renames local names and nested lambda ids
  by first appearance. It still renders:
  - **raw SpecIds** of referenced globals: `"VG(" ++ specId ++ ")"`, l.3910;
  - **raw uids** of `CallInfo.fastEvaluator` lambdas not numbered inside the closure:
    `"x" ++ uid`, `fpLamRef` l.3685-3692;
  - `srcLambda` and `lssMember` ints (l.3703-3712).

  [verified] So fingerprint equality relies on SpecIds being globally consistent. With stable ids,
  stable SpecIds/symbols must replace these. [inferred]
- **Order dependence of the index:**
  - Group *membership* and the stamp/decline *verdict* do not depend on order. eqLayout and `==`
    on fingerprints are equivalences, so "all instances agree with rep" is the same as "all agree
    pairwise", whatever the rep. charFree(rep) under unanimity is likewise rep-independent.
    [inferred]
  - **Which lambda the stamp names** (rep = the first instance in SpecId order, then traversal
    order) depends on order.
  - Rep's exact types *with arrow annotations* go into `captureAbi`. Instances only agree "apart
    from arrow annotations", so annotations can differ by rep. [inferred]
  - Ordering among several groups that `papScan` matches (bucket-key order, then creation order)
    can also pick a different `k` or group. [inferred]

### 6.2 Other whole-program tables built before the walk (all from the pre-stamp graph3)

- **`specsByGlobal`:** each global key maps to its list of `(SpecId, type)`, from
  `registry.reverseMapping` (l.790-807). That includes the `_caf` entries from step 1 and excludes
  pruned specs (`Nothing`). [verified]
- **`specNodes = record.nodes`**, the input nodes, not the accumulating ones (l.845). [verified]
- **`forwarders = kernelForwarders nodes`** (l.993-1013): specs whose node is `MonoDefine
  (MonoClosure {no captures} (call kernel on exactly its params))`, keyed by kernel. Step 1's
  kernel wrappers produce exactly this shape. [verified shape; inferred that wrappers are the main source]
- **`origins = lssMemberOrigins`, `memberKinds`, `kindIds = lssMemberHashes`** (l.836-847).
  [verified]

### 6.3 Phase B: the stamping walk (`Array.foldl` in SpecId order, l.809-858)

- A node is walked only if `scanExpr` finds a singleton-head call or argument (l.1097-1114). This is
  an optimisation, and the semantics are the same. [verified]
- **The threaded state** is `StampCtx` (l.712-728). Its only *decision-relevant* mutable fields
  are `kindIds` and `nextKind`. Everything else is stats. Every read of other specs goes through
  `specNodes`, which is graph3, so **no spec's output depends on another spec's stamped output**.
  [verified l.845, 3357-3371]
- **Per call `f args`, with `typeOf f = MFunction (LSet [m]) fargs fret`** (`stampCall` l.1553-1560).
  The default case is to stamp nothing.
  - **`m` is in the index** (`stampSingletonCall` l.2041-2185). `resolveRepresentative`
    (l.2852-2886) decides:
    - **Decline:** blocked, or argCount < |fargs|.
    - **Stamp:** argCount = |fargs| and a group matches the layout exactly.
    - **StampFlat:** argCount > |fargs|, and `peelStages` to argCount matches.
    - **StampStaged:** argCount > |fargs| and only the first stage matches.
    - **StampPap k:** no exact match, but the suffix of some group's params matches.

    A stamp writes `closureKind = Known (ClosureKindId kid)`, `captureAbi = rep's
    capture/param/return types`, `fastEvaluator = rep.lambdaId`, `fastEvaluatorSpec =
    rep.topLevelSpec` and, for a Pap, `fastPapPrefix = k` (l.2050-2060, 2090-2100, 2116-2128).
    [verified]
  - **`m` is not in the index** (no closure carries it, e.g. a global, kernel or pap member):
    `postSettleTarget` (l.3187-3211) reads `origins[m]`.
    - **OriginGlobal/Ctor/Accessor with a local-variable callee:** `matchSpec` (l.3418-3452). Among
      `specsByGlobal[target]`, it takes the unique spec whose type `==` the callee type, else the
      unique one with equal layout.
      - **`PsStamp specId`: the callee expression is rewritten** to `MonoVarGlobal specId
        (typeOf func)` (l.2209-2215). This creates **a new spec edge** from this node to an
        *existing* spec, chosen by the whole-program set of live specs of that global.
        Ambiguity declines. [verified]
    - **OriginKernel:** `PsStamp` of `forwarderAt`/`postSettleKernel`, the **minimum SpecId**
      among the forwarders with that layout (l.3223-3243). This is another callee rewrite to an
      existing spec, chosen by SpecId order. [verified]
    - **OriginPap:** `papResolve` (l.3281-3349) needs exactly one matching spec of the global.
      - It stamps `fastEvaluator = sentinel AnonymousLambda home (−specId−1)` and
        `fastEvaluatorSpec = specId` (l.3332, 2259-2270). [verified]
      - The sentinel is **derived from the SpecId**. A deterministic replacement is a sentinel
        derived from the target's stable symbol hash. [inferred]
- **Template-kernel callbacks** (`stampCallbackArg` l.1704-1751): for JsArray map/foldl/…,
  String.*, Parser.isSubChar and List.map2..5/sortWith, it sets
  `callInfo.callbackStamp`. The options are:
  - `CallbackSpec specId` for a global of the right arity, or a kernel forwarder (min SpecId);
  - `CallbackPap`;
  - `CallbackLambda rep.lambdaId rep.topLevelSpec captureTypes`.

  [verified l.1757-1890]
- **`kindIdFor`** (l.3103-3116) reads the member's stable hash from `kindIds`, which is seeded with
  `lssMemberHashes` (non-empty because `names.stable = True`, set in
  `Monomorphize/Solver/MemberNames.elm:193-210`). Otherwise it takes `nextKind`, **a counter
  shared across the SpecId walk** (first-stamp order). [verified]
  - Deterministic replacement: always use the member's stable hash. Members without one come from
    the solver's `tables.keyOf` exclusion (l.200-201 of MemberNames). Any member minted after
    naming (e.g. by InlineSimplify, which carries `lssMemberHashes` through,
    `InlineSimplify.elm:1024`) would fall back to the counter. [inferred]

### 6.4 After the walk

- `listCallbackStamps` (l.881-986) runs for each SpecId that `ListCombinators.recognize` identifies
  as an elm/core `List.map|indexedMap|filter|filterMap|foldl|foldr|any|all` spec, keyed by the
  registry entry (`ListCombinators.elm:223-250`). [verified]
  - It applies `callbackStampFor` to the node's **first parameter** (`MonoVarLocal fName fType`,
    so the decision comes from the parameter's type's lambda set).
  - It writes the graph-level `listCallbacks : Dict SpecId CallbackStamp` (l.867), not a node.
    [verified]

### 6.5 What one decision affects, and the per-node form

- A stamp writes only into the **calling** node's `CallInfo` (and the callee expr for `PsStamp`).
  It **names a lambda that lives in another spec's body** (the rep, possibly in another node) and
  possibly that spec's SpecId (`fastEvaluatorSpec`). [verified]
  - `Traverse.collectSpecEdges` does not read `fastEvaluatorSpec` (`IR/Mono/Traverse.elm:2167`),
    so this is a *hidden* cross-spec dependency. Codegen consumes it at `GenerateMlir/Expr.elm:2224,
    2464`. [verified]
  - The emitted symbol for the rep lambda is `<owner>_lambda_<k>` from the owner's **final** body.
    So spec A's emitted call depends on B's post-CafHoist body ordinal for that lambda. [inferred
    from StableNames.elm:36-40]
- **Per-node form:** `stamp(node, F)`, where F is:
  1. for each member m appearing as a singleton head in the node: `blocked(m)`, the layout groups
     of m (layout, paramCount, unanimous, fpUnanimous, charFree) and each group's rep identity
     (lambda id, topLevelSpec, exact annotated types);
  2. `origins[m]`;
  3. for globals named by origins: the list of live specs `(id, exact type, node function row)`;
  4. the kernel forwarder table;
  5. `kindId(m)`.

  F is a **whole-program aggregate over all closures in all nodes** (union per member). It is
  **not a fixpoint**: one pass over graph3, independent of stamping results. [verified/inferred]
- The only order-dependent parts are (a) the rep choice, (b) the min-SpecId forwarder choice,
  (c) the kind counter for unhashed members, and (d) SpecId-derived sentinels.
- Each instance's contribution is a function of its own node, so a per-spec summary can export
  `(member, layoutKey, captureLayout, fingerprintHash, localLambdaOrdinal, topLevel?)` for every
  closure. The index is then a merge of the summaries, with rep = min by a stable key (e.g. owner
  stable symbol plus local ordinal). [inferred]
- **Invalidation hazard:** adding or removing *any* instance of m anywhere can flip `unanimous` or
  `fpUnanimous` (stamp → decline) or change the rep, for **every** site of m in every spec.
  Similarly, adding a spec of global G can turn a unique `matchSpec`/`papResolve` into an
  ambiguous one. [inferred]

## 7. Step 4: MemberArity.memberArities, then clearLssTables

- `memberArities` (`MonoOpt/MemberArity.elm:51-247`) reads graph4Full, the post-AbiCloning graph
  (`GlobalOptimize.elm:218-219`). [verified]
  - It takes, per member, the **union over all closures in all nodes** of the param count. Member
    resolution is `lssMember`, else `srcLambda`, else the singleton head (l.62-103).
  - Members with an origin and no closure get the arity of the target global's specs: the set over
    all live specs of that global's node arity, an Unknown if any spec's node shows none, and
    `−k` for a Pap (l.122-247).
  - It is a whole-program aggregate, **not a fixpoint**, with no ids. [verified]
- `Mono.clearLssTables` (`IR/Mono.elm:3498-3518`) empties these graph tables:
  - `lssMemberKinds`, `lssBlockedMembers`, `lssMemberHashes`
  - `lssMemberOrigins`, since keepOrigins is False
  - **`registry.mapping` and `registry.countByGlobal`**
  - `specHasEffects` and `specValueUsed`

  [verified]

## 8. Step 5: annotateCallStaging (`GlobalOptimize.elm:658-1653`)

- `Array.map (annotateNodeCalls graph env)` over graph4. Each node is annotated against the
  **unchanged input graph** (l.658-670), so there is **no inter-spec order dependence**. [verified]
- **Per call, `computeCallInfo`** (l.1506-1653) reads the following.
  - **The callee model** (`callModelForExpr` l.985-1015): `FlattenedExternal` if the callee is a
    kernel, or a global whose **node kind** is Extern, ManagerLeaf, Ctor or Enum; otherwise
    `StageCurried`. [verified]
  - **Source arity** (`sourceArityForExpr` l.1063-1152). For a global, it reads the callee's node:
    - the param count of a define's or port's root closure;
    - a tail func's param count;
    - the flat arity of an extern or leaf;
    - a ctor's field count;
    - 0 for an enum.

    For locals it reads the `let` and capture env. [verified]
  - **Remaining stages** (`closureBodyStageArities` l.1241-1364). It reads the callee node's body
    *shape*: closure → case/if whose branches are all closures with agreeing segmentation, or a
    tail-func returned value. [verified]
  - `dynamicParams` (the function-typed params of the enclosing TailFunc) and
    `varPolymorphicReturn`. [verified]
  - `setArity = MemberArity.setArity arities funcType`, only for `CallSegmentationUnknown` and
    `CallGenericApply` (l.1622-1632). [verified]
- **Writes:** the node's own `CallInfo`s. It copies the AbiCloning stamp fields, `printType` and
  `callbackStamp` (l.744-753). [verified]
- **Per-node form:** `f(node, calleeFacts(s) for each referenced global s, memberArities)`.
  - `calleeFacts(s)` is a function of s's own post-step-1/2 node: kind, root-closure param count,
    tail param count, and body-branch stage arities. That is one level, not a fixpoint. [verified]
  - Because step 1 turns computed defines into a closure plus a `_caf`, and redirects references,
    a node's annotation depends on whether each referenced define *became* a CAF. That is the set S
    from §3. [inferred]
  - No counters. [verified]

## 9. GenCallCensus and Borrow

- GenCallCensus runs only when `stagingCensus` is set (l.237-242). It is stats only and writes
  nothing. [verified]
- Borrow is skipped because `borrow.enabled` is False (l.229-234). [verified]

---

## 10. Cse.run in HashOnly mode (`MonoOpt/Cse.elm:262-292`)

- **Oracle:** empty in HashOnly; `CsePurity.analyze` is not run (l.266-272). [verified]
- **Admission:** only `Eco.FNV.hash` calls whose argument is a local after alias resolution
  (`admit` l.850-852, `isHashCall` l.890-897). Bodies with fewer than 2 hash calls are skipped
  (l.329). `KernelFacts.hoistableFor` is a static table. [verified]
- **Writes:** only the node's own body. It inserts `let mono_cse_N = FNV.hash root in <LCA>` and
  replaces occurrences. It adds and removes no nodes (docstring l.257-259). [verified]
- **Counter:** `mono_cse_N` is **one counter shared across the whole graph** in SpecId order
  (l.274-290). It is incremented in `formGroups` (l.476, 499) *before* `dropOverlapping`, so the
  numbers have gaps. [verified]
- **Per-node form:** exact. `f(node)`, with no whole-program facts. [verified]
  - Deterministic replacement: a per-body counter starting at 0. The names are body-local `let`
    binders, and `mono_cse_` is produced nowhere else. Closures inside a body share the counter
    with it, which keeps them unique. [inferred]

## 11. CafHoist.run in data-only mode (`MonoOpt/CafHoist.elm:250-341`)

- **Whole-program inputs** (ctx0 l.253-274):
  - `nextId = registry.nextId`. The code requires it to equal the node count (doc l.243-247).
  - `ctorSpecs`: the bitset of `MonoCtor`/`MonoEnum` SpecIds (l.1227-1243).
  - `bytesSpecs`: specs whose global is in elm/bytes, from `reverseMapping` (l.1401-1422).
  - `debugFree = CsePurity.analyze(graph).safeSpecs` (l.260). This **is a fixpoint** over all
    nodes (`CsePurity.elm:107-175`, `settle`). In data-only mode it is **effectively irrelevant**:
    a data-only candidate references only ctor specs (`isConstData` l.1276-1301), which are seeded
    safe and never removed (`CsePurity.elm:121-126`). So `hasDebug` is always False for a
    candidate. [verified code; inferred irrelevance]
- **Which nodes:** only `MonoDefine (MonoClosure …)` (body and capture exprs) and `MonoTailFunc`
  bodies (l.483-520). Ports and non-closure defines are skipped. [verified]
- **Candidate test** (`candidateIn` l.1215-1221, `isConstDataCandidate` l.1250-1270): the root is
  a non-empty list, tuple, record, or ctor call. It must be all const data, hold at least one
  container, and be closed. It also needs size ≥ minNodes, a value ABI (non-scalar), a non-function
  type, no bytes type, and must not sit inside an elm/bytes call's args (l.562-589, 666-675).
  [verified]
- **Minting** (`mintOrDedupe` l.847-885, `mintOrBudget` l.894-940):
  - A candidate's `zeroRegions` body is looked up in a **graph-global dedupe table**, keyed by
    `kindTagOf` and type. That table is filled by earlier nodes in SpecId order.
    - **On a hit** the site becomes `MonoVarGlobal A.zero sid`, where sid was minted while
      processing an *earlier spec*.
    - **On a miss** it **mints a new spec**: `sid = ctx.nextId` (a shared counter) and the body is
      the candidate verbatim.
  - A global budget `maxHoists = 8192` applies, counted across the walk. Data-only candidates never
    contain closures, so all of them go through dedupe. [verified]
- **Appended specs:** they are added to `nodes` and `reverseMapping` as `eco/hoisted CafHoist.hoist_<ordinal>`,
  with ordinal = mint order (l.296-318).
  - The stable symbol is `<owner>_hoist_<k>` (`hoistSymbols` l.358-455).
  - The **owner is the referrer with the least stable symbol** among *all* specs that reference
    the hoist, and `k` is the owner's first-reference order. [verified]
  - So a hoist's symbol depends on the set of all specs containing equal data: a new referrer with
    a smaller symbol renames it. [inferred]
- **Per-node form:** which subtrees are replaced is `f(node, ctorSpecs ∩ refs, bytesSpecs ∩ refs)`.
  Those facts are local properties of the referenced specs, with no fixpoint. [verified/inferred]
  - **The identity of the replacement** (SpecId and symbol) is order-dependent and cross-spec.
  - Deterministic replacement: a content-addressed id, `hash(kindTag, type, zeroed expr)`. It gives
    the same sharing as `==`-dedupe with no order dependence; the symbol could be derived from the
    content hash instead of the owner.
  - The budget would have to become per-node or be dropped. [inferred]

---

## 12. Summary of cross-spec and order dependences in stage B

| Step | Reads other specs | Writes other specs / mints | Shared counters | Fixpoint? |
|---|---|---|---|---|
| FloatMinMax | no (own registry key) | no | none | no |
| KnownCtorCase | ctor table (kind, arity, name) | no (re-derives callEdges) | none | no |
| wrap (step 1) | no for own node; set S of "computed fn defines" for redirect | **mints `_caf` specs; redirects refs in all nodes** | lambda uid, cafId (nextId) | no |
| Staging.regroup | no | no | none | no |
| LetGroup order | no | no | none | no |
| AbiCloning | instance index over all closures (rep, unanimity, fingerprints with raw SpecIds), origins, specsByGlobal, forwarders, specNodes (graph3) | no specs minted; stamps name other specs' lambdas and SpecIds; `PsStamp` rewrites callee to an existing spec; `listCallbacks` table | `nextKind` (only for unhashed members) | no (single aggregate) |
| MemberArity | all closures, all specs of origin globals | no | none | no |
| annotate (step 5) | callee node kind, root arity, body stage shape (graph4, not mutated during the walk); memberArities | no | none | no |
| Cse HashOnly | none | no | `mono_cse_N` global | no |
| CafHoist dataOnly | ctorSpecs, bytesSpecs (debugFree fixpoint computed but moot) | **mints `hoist_*` specs; reuses specs minted for earlier nodes** | SpecId (nextId), hoist ordinal, budget | debugFree only (moot) |

None of these steps reads another spec's body *as rewritten by the same step* in a SpecId-ordered fold.
- AbiCloning reads `specNodes` = its input (l.845).
- Step 5 reads its input graph (l.664-668).
- Step 1's fold reads only the registry, and its redirect runs after the fold.

[verified] The order dependence is entirely in the **id and rep choices**:
- lambda uid, cafId and CafHoist SpecId/ordinal;
- the CafHoist dedupe "first minter";
- the AbiCloning rep and min-SpecId forwarder;
- the `mono_cse_N` numbers;
- the `nextKind` fallback.
