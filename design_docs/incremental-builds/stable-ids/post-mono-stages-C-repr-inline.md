# Stage C: representation passes, post-mono inliner, post-inline prune: per-node forms

Scope: DynamicTypes, PortTypes, ValidateLimits, KernelVisible, RepresentationMeets,
EraseWrappers, NullableMaybe, Representation, TaggedUnions, MonoOpt/InlineSimplify,
Prune.pruneAfterInline. Default config throughout (Config.default, Config.elm:791-822;
defaultRepr, Config.elm:1031-1042). Paths are relative to /work/compiler/src/Compiler.
Each claim is tagged [verified] (read in the code at the cited lines) or [inferred].

## 0. Graph-level tables these passes touch (IR/Mono.elm:3374-3421)

- `ctorShapes : LayoutMap (List CtorShape)`. Its **domain** is every `MCustom` type that any
  node mentions (types, expressions, `printType`, captures, params, paths), plus port and
  flags types, closed transitively through constructor fields. It is computed in
  `Prune.pruneUnreachableSpecs` → `Analysis.computeCtorShapesForGraph` (Prune.elm:292-295,
  Analysis.elm:16-27, 626-634). The **value** for a key is a pure function of the type and
  the type env (`lookupUnion` + `buildCompleteCtorShapes`, Analysis.elm:636-641) [verified].
  Per-spec summary: the set of `MCustom` types the node mentions [verified that this is how
  the domain is built; inferred that a union of per-spec sets reproduces it exactly].
- `nextLambdaIndex`: "the number the next closure made will get" (Mono.elm:3359). EraseWrappers
  and the inliner both draw from it [verified, see below].
- `repr : ReprInfo {printShapes, erasedKeys, nullable, kernelVisible, tagCensus, tagged}`
  (Mono.elm:3414-3421).
- `callEdges`: rows of referenced SpecIds; "not every later pass keeps them up to date"
  (Mono.elm:3361-3364) [verified].

## 1. Order actually executed (default config)

Generate.elm:1033-1061 then 1066-1069: `validateStageArityLimit` → `checkDynamic` →
`checkPortTypes` → `checkLayout` (validate-only) → `runRepresentationPhase` (Steps.representation)
→ `runInlineSimplifyPhase` = `Steps.inline` (FloatMinMax.rewrite then MonoInlineSimplify.optimize,
Steps.elm:743-767) → `Steps.knownCtorCase` → `pruneAndReportInline` (Steps.prune → Prune.pruneAfterInline,
Steps.elm:794-800) → `validatePruned` (checkPruned, a no-op unless mono.validate) → global opt.
After that, `validateStageArityLimit` runs again on the result (Generate.elm:1072-1076) [verified].

Inside Steps.representation (Steps.elm:413-722), with default config `anyPass=True`,
`checks=False` (mono.validate=False, repr.validate=False), `tagNeeded=True` [verified]:

1. `kv = KernelVisible.compute typeEnv graph`, taken on the **pre-erasure** graph (492).
2. `meets = RepresentationMeets.collect graph`, also **pre-erasure** (499).
3. `plan = EraseWrappers.plan {allowUnboxed=True, meetsOk=consistentWith meets, meets} kv graph` (506-519).
4. `kvErased = translateKv plan.erasable kv`; `meetsErased = RepresentationMeets.translate (eraseType e) meets`
   (529-536). These are not collected again from the erased graph.
5. `choice = NullableMaybe.choose {userTypes=True} kvErased meetsErased plan.ctorShapes` (541-546).
6. `Representation.run plan choice graph`: one node rewrite for both passes (549).
7. `withCensusKv (KernelVisible.compute typeEnv nulled) meetsErased nulled` (703-712). **The kv is
   computed again here, on the erased graph** (when erasing), and is used only for TaggedUnions.
   `repr.tagged = TaggedUnions.taggedForms (TaggedUnions.choose kvFinal meetsFinal repr.nullable r.ctorShapes)`
   (444-450). Census is off by default, so `kernelVisible` and `tagCensus` stay empty (455-464).

**Soundness note for the "erased-W" trap** [verified at the lines above; consequence inferred]:
every representation decision except TaggedUnions' kv reads **pre-erasure** inputs: `g.ctorShapes`
as it stands when the phase starts (EraseWrappers.elm:947), `kv` (492), and `meets` (499). So a
per-spec summary for these decisions must be extracted from the node **after DynamicTypes and
before Representation.run**, which still mentions W whatever was erased last build. A summary taken
from the post-representation node (or from any post-inline/cached output) has already lost W: W is
replaced by its field type in every type (EraseWrappers.finish/eraseTypes), constructor calls are
removed, and the ctor spec is replaced by an identity function. TaggedUnions' kv (step 7) is the one
input computed from post-erasure nodes. Its per-spec roots depend on the erasable set, so they must
be recomputed whenever the erasable set changes, or derived as `eraseType e` of pre-erasure roots.
The code itself says the two can differ (Steps.elm:425-430: "the carried one can miss an instance
the erasure exposes"; and 581-586: a second collection over-approximates).

## 2. ValidateLimits.check (Monomorphize/ValidateLimits.elm)

- Reads: each node's expression; every `MonoClosure`'s `params` and `captures` counts (99-114); the
  registry, only to name the spec in a message (83-93) [verified].
- Writes: nothing. It returns messages, and the caller turns any message into a build error
  (Generate.elm:1140-1147) [verified].
- Per-node: yes. The result is a pure function of the node; the registry is only used for the error
  text [verified]. Summary: none needed beyond "pass/fail plus messages".
- Counters: none [verified].

## 3. DynamicTypes.run (Monomorphize/DynamicTypes.elm)

- Reads: each node's expression, looking for calls of `Eco.Dynamic.from`/`witnessFor` (113-133); the
  graph's `ctorShapes` for the witness check (`findFunction`, 209-246; `rejection`, 190-201); the
  registry and all nodes' `MonoVarGlobal` refs, **on the error path only**, to locate user call
  sites (`locate`, 318-399) [verified].
- Writes: in each node, `CallInfo.printType` of those calls: the argument type for `from`, the
  witnessed type for `witnessFor` (113-133). Nodes are mapped one by one (57). No graph tables are
  changed and no other spec is touched. It crashes if a typed Dynamic kernel is used other than as a
  call (100-104) [verified].
- Per-node: the rewrite is a pure function of the node [verified]. The accept/reject decision is a
  function of the node plus `ctorShapes` restricted to the types reachable from the witnessed type.
  The values in `ctorShapes` are type-env-determined (§0), so the decision is per-node given the
  type env [inferred]. The error message's call-site list is whole-graph (`spread` fixpoint over
  eco/system callers, 345-372), but only on failure [verified].
- Counters: none [verified].

## 4. PortTypes.check (Monomorphize/PortTypes.elm)

- Reads: graph-level `ports` (each `payloadType`), `flagsType`, `ctorShapes`, and the registry (for
  the port name) (54-81, 94-111). It does not read node bodies [verified].
- Writes: nothing (`Ok graph` unchanged, or `Err`) [verified].
- Per-node: it is not about nodes. The per-spec summary is the port registration (key, name,
  payload type) contributed by the port's spec; the check is then a pure function of the payload
  type plus type-env shapes [inferred].
- Counters: none [verified].

## 5. KernelVisible.compute (MonoOpt/KernelVisible.elm)

- Reads:
  - (a) `aliases`: for **every** node, whether it is `MonoDefine (MonoVarKernel _ _ home name _)`
    (156-172).
  - (b) per node, `nodeRoots`: kernel calls' arg/result types, with the mode chosen from the static
    table `Visibility.kernelUse`; kernels used as values; `MonoVarGlobal specId t` **when `specId`
    is an alias in (a)** (330-338); port node types; `MonoManagerLeaf` types (272-356).
  - (c) `flagsRoots`: `g.flagsType` plus the node type of the `flagsDecoder` spec (250-269).
  - (d) `ownedRoots`: every kernel-owned key in `g.ctorShapes` (189-205).
  - The closure (`denyAll`/`declared`/`fieldClosure`) reads `ctorShapes`, falling back to
    `Analysis.ctorShapesOf typeEnv` (236-243), and declared field types from the type env
    (504-526) [verified].
- Writes: nothing. It returns `KvSet {ctors, instances, roots}` [verified].
- Per-node: the per-spec contribution is `nodeRoots aliases node`, a list of `(Mode, MonoType)`. It
  is a function of the node **plus one cross-spec fact**: which referenced SpecIds are kernel-alias
  nodes, and their `(home, name)` [verified, 330-338]. The final set is the closure, over the union
  of all roots, of a type-env-determined relation, so it is order-insensitive (`Set`/`LayoutSet`
  accumulators) [inferred]. Summary per spec: roots; whether "I am a kernel alias of home.name"
  (from my own node); and, for flags, my node type when I am the flagsDecoder.
- Counters: none [verified].
- It is called twice: on the pre-erasure graph (Steps 492) and on the post-representation graph
  for TaggedUnions (Steps 706) [verified].

## 6. RepresentationMeets.collect (Monomorphize/RepresentationMeets.elm)

- Reads: each node's expression and types. For `MonoVarGlobal specId t` it reads **the callee
  node's type** (`nodeTypeOf specId`, 368-376), plus whether the callee is a kernel alias (`Via`,
  162-179). Ctor nodes give `fieldTypes -> t` (165-170) [verified].
- Writes: nothing. It returns `List Meet {a, b, root, spec, site, via}`. Move-only meets are dropped
  unless `keepMoveOnly` (186-193, `movesOnly`, 86-93) [verified].
- Per-node: `nodeMeets nodeTypeOf node` is a function of the node plus, for each referenced spec,
  `(callee node type, Via)` [verified, 206-222, 350-376]. Meets are prepended in node-index order
  (194). The consumers (EraseWrappers.consistentWith/choose, NullableMaybe.choose, TaggedUnions)
  fold into LayoutSets/filters, so they are order-insensitive [inferred: checked consistentWith
  498-559, choose 798-813, NullableMaybe 470-492, TaggedUnions 95-106; none depends on list order
  beyond set membership]. `spec`/`site` are printed only (Meet doc, 45-49).
- Summary per spec: its meet list, with the callee type resolved. Alternatively, store
  (callee SpecId, use type) and resolve against the callee's type at link time. That type is the
  callee node's `Mono.nodeType`, not the registry key.
- `translate f meets` (236-256): a pure per-meet map. It splits `(f a, f b)` again and drops pairs
  that became layout-equal or move-only [verified].
- Counters: none.

## 7. EraseWrappers (MonoOpt/EraseWrappers.elm): `plan` / `rewriteNodes` / `finish`

**Decision (`choose`, 785-876)** [verified]. Inputs: `ctorShapes` (the wrapper groups: every
instantiation in the table has one constructor with one field, 660-686); the `kv` ctors set
(819); `meetsVar` (types under any meet with an `MVar` side, 798-813); a cycle check among wrapper
instantiations (696-771); and, since `allowUnboxed=True`, `consistentWith meets` (498-559). That
function un-erases until no meet is "mixed" (an erased and a non-erased instantiation of one
wrapper) or no interior meet's slot kind changes. It iterates to a fixpoint. The result is
`Erasable` = a set of instantiations (layout keys) with field types.

- It is a whole-program decision over: dom(ctorShapes) (= ∪ per-spec mentioned customs), the kv
  ctors set (= closure of ∪ per-spec roots), and ∪ per-spec meets [verified for inputs]. The
  decision is per type constructor for kv/meetsVar/cycle (all instantiations of a ctor key are
  dropped together, 815-832), and per instantiation for consistentWith (551-557) [verified].

**Plan extras (`plan`, 939-997)** [verified]:
- `ctorSpecs`: the SpecIds whose node is `MonoCtor home shape t` with `t` erasable (958-974).
- `ctorShapes'`: erasable keys removed, every other key and field type passed through `eraseType`.
  When two keys collapse to one layout key, the first one wins (975-995). (Iteration order is the
  layout-map fold; the values are equal up to layout, so this is benign [inferred].)

**Node rewrite (`rewriteNodes`, 1044-1117), driven by Representation.run** [verified]:
- An erased ctor spec (i ∈ ctorSpecs) becomes `identityNode home payload l`: a `MonoDefine` of a
  `MonoClosure` with `lambdaId = AnonymousLambda home l` (1234-1256). `payload` is read from
  `registry.reverseMapping[i]`'s parameter type (1076-1082). **`l` is a counter threaded across
  the whole node fold, starting at `g.nextLambdaIndex` (1114) and incremented once per erased ctor
  spec, in SpecId order (1088).**
- Another node, if it mentions an erased type (`Traverse.anyNodeType (mentions e)`, 1060-1061):
  - `setPrintType`: a `Debug.log`/`toString` arg type that mentions an erased type is recorded in
    `printType` (1358-1401);
  - `rewriteExpr`: a saturated call `MonoCall (MonoVarGlobal specId) [arg]` with `specId ∈ ctorSpecs`
    becomes `arg` (1407-1412). `MonoUnbox`/`DtUnbox` steps out of erasable types are dropped
    (1414-1434, 1440-1497);
  - then all node types go through `eraseTypeMemo` (1053-1058). The memo is shared across nodes,
    but it is a cache of a pure function [inferred from name/use; not read in full].
- A node that mentions no erased type but has a nullable test (`extraTouches`) gets only the
  NullableMaybe step (1101-1106). Every other node is kept as the same value (1108-1109).

**Graph-level writes (`finish`, 1123-1228)** [verified]: `nodes`; `nextLambdaIndex = l` (1164);
`ctorShapes = plan.ctorShapes` (1165); `callEdges` recomputed only for visited nodes (1167-1176);
`registry.reverseMapping`, where **every spec's key type is erased** (1177-1195);
`lssMemberOrigins` (`OriginCtor` of an erased ctor becomes `OriginGlobal`, 1196-1210);
`repr.printShapes` (pre-erasure ctorShapes, the first time) and `repr.erasedKeys` (1211-1220).

**Per-node form** [verified inputs; per-node claim inferred]: the result for node N is
f(N, `erasable`, `ctorSpecs` ∩ refs(N)), plus, if N is itself an erased ctor, its own registry key
type and a lambda id. `ctorSpecs` membership of a callee is a property of the callee's own node
(MonoCtor + erasable type). The rewrite never touches another spec's node and mints no SpecIds.
It does redirect nothing: it **removes** references, by unwrapping ctor calls.

**Ids**: lambda ids come from the graph-wide `nextLambdaIndex` counter, in SpecId order, one per
erased constructor spec (1063-1114). A deterministic replacement: derive the id from the spec
itself, e.g. a lambda id keyed by the ctor spec's stable key or SpecId in a reserved namespace
[inferred]. MONO_019 requires graph-wide lambdaId uniqueness (design_docs/invariants.csv:186), so a
per-node scheme needs a namespace disjoint from the inliner's.

## 8. NullableMaybe.choose + rewrite (MonoOpt/NullableMaybe.elm)

- **Decision (`choose`, 408-523)** [verified]. Candidates are keys of the (erased) `plan.ctorShapes`
  that are Maybe-shaped (`maybeShape`, 309-324), with an admissible payload (121-140), and that are
  `Maybe` or (userTypes) not kernel-owned (419-445). A candidate is dropped if it is a kernel-visible
  **instance** (`isVisibleInstance kvErased`, 456-457), or if **any meet** has the candidate on one
  side and a layout-different type on the other (`excluded`, 470-495). Null words are then assigned
  by a fixpoint that drops recursive or over-limit candidates (`assignNullWords`, 154-210).
- The decision is a whole-program function of: dom(erased ctorShapes) (from pre-erasure dom + erasable),
  `kvErased.instances` (= eraseType of the pre-erasure kv instances), and `meetsErased`.
  Per-spec contributions are the same summaries as §5-§7: types mentioned, kv roots, meets [verified inputs].
- **Writes**: `repr.nullable` (layout key → `{nullCtor, valueCtor, nullWord}`) via `recordNullable`
  (396-402; called in Representation.run, 63). Nodes are rewritten only in their decision trees: a
  test of the field constructor on a nullable value becomes the negated null test
  (`rewriteCase`/`rewriteDecider`, 629-886). The lookup goes through `eraseType` when it runs inside
  EraseWrappers' traversal (556-562; Representation.elm:39) [verified]. Types in nodes are not changed;
  the doc says the nullable rewrite "changes no type" (Steps.elm:427) [verified comment].
- **Per-node**: f(N after erasure, `nullable` map) [verified: rewriteStep closes over `nullable` and `norm` only].
- **Ids**: `prepareChains` adds new **jump indices**, numbered from `1 + max existing jump index`
  of that `case` (635; doc 650-658). These are case-local, deterministic, and need no shared counter
  [verified]. No lambda ids, SpecIds or local names are minted [verified for rewriteCase path; the
  hoisted closures keep their own lambda ids, moved into a jump rather than copied (doc 653-656)].
  The `Int` threaded through `rewriteNode`/`traverseExpr` is only the count of rewritten tests (stats).

## 9. Representation.run (MonoOpt/Representation.elm)

Glue code [verified, 25-66]. It calls `EraseWrappers.rewriteNodes plan (NullableMaybe.touchesNode nullable)
(NullableMaybe.rewriteStep (eraseType e) nullable) 0 graph`, then `finish`, then `recordNullable`.
There are no decisions of its own. The per-node form is the composition of §7 and §8. (When both
the erasable set and the nullable map are empty, `finish` returns early with the nodes unchanged, 129-130.)

## 10. TaggedUnions.choose / taggedForms (MonoOpt/TaggedUnions.elm)

- Reads: `kvFinal`, which is **recomputed on the post-representation graph** (Steps 704-710);
  `meetsErased` (the carried pre-erasure meets); `repr.nullable`; the post-erasure `ctorShapes`
  [verified, Steps.elm:446, TaggedUnions.elm:63-257].
- Decision: multi-ctor keys, excluding kernel-owned, `Maybe`, kv instance, more than 1,023 ctors,
  nullable, nullable payload, and anything on either side of a non-layout-equal meet (95-137).
  Then a fixpoint keeps only types with at least one `Bare` ctor (218-234). Whole-program [verified].
- Writes: only `repr.tagged` (Steps.elm:450; `taggedForms`, 301-330). **No node is rewritten** [verified].
- Per-node: there is no node effect. The codegen reads `repr.tagged` [inferred from ReprInfo doc,
  Mono.elm:3409-3410]. Per-spec summary inputs: post-erasure kv roots (see §1 caveat), meets, and
  types mentioned.
- Counters: none.

## 11. FloatMinMax.rewrite (in Steps.inline, before the inliner; out of scope but on the path)

Per-node, keyed by registry key (elm/core `Basics.max/min/clamp` at Float) (FloatMinMax.elm:37-66)
[verified]. It does not update `callEdges` [verified: only `nodes` changes, 40-46].

## 12. MonoOpt/InlineSimplify.optimize (6410 lines)

**Setup, done once from a snapshot** (909-946, 2718-2878) [verified]:
- `arityRaise=False` by default (Config.elm:804), so `rNodes = nodes`. No `widenSets`
  (915-940); `fnResultSiteCensus` is not used.
- `callGraph = buildCallGraph rNodes callEdges` (943; 1307-1435). It uses the **graph's `callEdges`
  table** as it stands (mono-time edges, pruned, updated for nodes EraseWrappers visited). It does
  not re-collect from the bodies. `isRecursive` = the SpecIds in a cyclic SCC, self-loops included.
  A whole-program fact. [verified; staleness: callEdges may still hold edges a pass removed, e.g.
  FloatMinMax, which can only over-mark recursion: inferred.]
- `inlineCandidates[specId]` (2738-2803): `Nothing` if recursive, or if the node is not a
  `MonoDefine` (`getInlinableBody`, 5353-5370; `MonoTailFunc` is never a candidate). Otherwise
  `cost = computeCost body` (1462ff; with `kernelCostClasses=True` kernel calls are costed from the
  static `KernelFacts`/`KernelIntrinsics` tables, 1577-1619).
  - The name comes from `registry.reverseMapping[specId]`.
  - whitelisted = in (`defaultWhitelist` ++ cfg.whitelist) minus cfg.blacklist, resolved against
    the package of `main` (`rootPackageOf`, 1215-1222, 2724-2728).
  - blacklisted = in cfg.blacklist, which with `list.chunks` gets the 14 elm/core List functions
    (ListTemplate.elm:92-99; Steps.elm:744-757).
  - hofAdmitted = 10 < cost ≤ max(10,25) **and** the body calls one of its function parameters
    (`hasCalledFunctionParam`).
  - The spec is a candidate iff not blacklisted and (cost ≤ 10 or hofAdmitted or whitelisted).
  - `exactOnly` = cost > 10 && not whitelisted && not (partialHof && hofAdmitted) (2792-2796).
  - The snapshot stores the candidate's **original** params and body (2802).
- `specArities` (2806-2837): param count of a closure/tail func; kernel flat arity; or
  `aliasArity`, which follows `MonoDefine (MonoVarGlobal target)` up to 4 links (703-731). These
  are cross-spec facts.
- `loopifiables` (`buildLoopifiables`, 2062-2116): a `MonoTailFunc` with cost ≤ 2·max(10,25)=50,
  that does not reference its own SpecId, and has ≥1 function param that the body calls once with
  full flat arity and otherwise passes unchanged (`paramLoopifiable`). Snapshot of params and body.
- **No call counts are used.** Candidacy has no "only call site" or use-count term (2738-2803).
  The only usage counts are of **local** names inside one let chain, for let-callee forwarding and
  dead-let dropping (`countUsages`, 4151-4155, 5489, 5554) [verified]. `specValueUsed`/`callEdges`
  are not used beyond the recursion SCC [verified by grep: callEdges appears only at 183-186, 912,
  943, 1015].

**Processing order** [verified]: `optimizeNodes` folds `Array.toList rNodes` in SpecId order (984-1001).
Each node goes through `optimizeNode` (2979-3016): `fixpoint` = up to `maxIterations`
(postMonoFixpointIterations=4) rounds of `rewriteExpr` then `simplifyLets`, stopping when a round
leaves the expression structurally equal (`==`) (3029-3061). `MonoCtor`/`MonoEnum`/`MonoExtern`/
`MonoManagerLeaf` pass through.

**Order dependence on callee bodies: none** [verified]. Inlining and loopification copy the body
stored in the snapshot (`tryInlineCall` reads `ctx.inlineCandidates`, 5184; `tryLoopify` reads
`ctx.loopifiables`, 2301). The module doc states it: "the body copied into a caller is the callee's
body before any round of rewriting" (51-54). The rewritten nodes are pushed only to the output list
(995-998), never back into the context. **Transitivity:** after an inline, `rewriteExpr ctx1 inlinedExpr`
runs on the copy (3147-3148). So callees of the inlined callee are inlined within the same round,
again from their snapshot bodies. Spec A's result therefore depends on the snapshot bodies of every
candidate reachable from A through candidate calls. Recursion is excluded, so this terminates; it is
also capped by `maxPerFunction=1000` per node (5180, 2297, reset per node at 2983).

**Decision at a call site** (`rewriteExpr`, 3094-3326) [verified]:
- `MonoCall (MonoVarGlobal specId) args`: first `tryLoopify` (the callee is loopifiable, the arg
  count equals the param count, and some eliminable position holds a closure literal of matching
  arity that captures only locals; 2295-2336). Otherwise `tryInlineCall` (5178-5345):
  - A 0-param candidate called with args: inline the value and call it, unless it is a bare kernel
    ref with a function result, or it over-applies a kernel (5200-5247).
  - fewer args than params: **declined under `preserveSets=True`** (the default) (5249-5254). So by
    default no residual closure (and no `freshLambdaIdForSpec`) is built.
  - more args than params: the body under argument lets, applied to the extra args (5304-5326).
  - exact: the body under lets (5328-5345).
- Closure-literal callee: beta reduction (`betaReduce`, 3555-3628). A partial beta is declined under
  `preserveSets` (3098-3110) or when it would exceed the stage-arity cap (3112-3127).
- Application merging, using `calleeArity` (`specArities` or kernel flat arity) (3159-3181, 4419-4430).
  Let-callee hoisting (3188-3199). `if True/False` folding (3236-3241). Let chains go through
  `rewriteLetChain`/`forwardInChain` (4005, 4114).
- `simplifyLets` drops dead pure, closure or (kernelFactsDce) droppable-kernel lets (5594ff).

**Minted ids** [verified]:
- Local names: `freshVar` → `"mono_inline_" ++ varCounter` (2884-2888). `varCounter` starts at 0 in
  `initRewriteCtx` (2853) and **is never reset during the run** (doc 1641-1642; only
  `inlineCountThisFunction` is reset per node, 2983). It is threaded across all nodes in SpecId
  order. Used by `createBindings` (3635-3657), `freshenLetBoundNames`/`freshenLetChain` (4723, 4852),
  and `loopifyCall` (2398, 2407, 2443).
- Lambda ids: `freshLambdaId` → `AnonymousLambda home lambdaCounter` (2894-2898). `lambdaCounter`
  starts at the graph's `nextLambdaIndex` (2854). That value is **after** EraseWrappers' identity
  nodes took theirs (EraseWrappers.elm:1164). The counter is threaded across all nodes, and the
  output graph's `nextLambdaIndex = finalCtx.lambdaCounter` (1014). Every copied body gets every
  closure re-id'd (`remapLambdaIds`, 2950-2954; uses 5240, 5259, 5307, 5332, 2503). `home` is kept
  from the old id (2930-2933). Partial beta keeps the old `info.lambdaId` (3597-3605; declined by
  default anyway).
- SpecIds: none minted. The node order and every SpecId are kept (967, 1003-1004) [verified].
- Other specs' nodes are never written. Only the current node's body changes [verified, 984-1004].

**Graph-level writes** [verified, 1009-1028]: `callEdges = Array.empty`, `specHasEffects = BitSet.empty`,
`specValueUsed = BitSet.empty`, `listCallbacks = Dict.empty`, and `nextLambdaIndex` advanced. Everything
else, including `ctorShapes` and `repr`, is passed through.

**Per-node form** [inferred from the above]: out(A) = F(A's post-representation body; the snapshot
bodies of A's transitive candidate callees, each post-representation; for every referenced spec:
candidacy (isRecursive, cost, whitelist/blacklist by registry name + root package), exactOnly,
lssMember, specArity, loopifiability + loopify snapshot; config), **except for the two counters**.
With per-node counters, A's result would be a pure function of A plus those callee facts. Note: the
callee bodies used are post-representation, so A's inlined output depends on the erasable set, the
nullable map and the erased-ctor identity nodes. Those are whole-program facts again.

**Deterministic per-node replacement for the counters** [inferred]:
- `varCounter`: reset to 0 per node. Collision-safe within a node, because snapshot bodies come from
  before the inliner and contain no `mono_inline_` names. The only producer of that prefix is
  InlineSimplify.elm:2886 (grep over src). The pre-mono inliner, off by default, is a different
  module. Whether any later pass assumes cross-node uniqueness of local names was not checked.
- `lambdaCounter`: MONO_019 requires graph-wide uniqueness of `lambdaId`, and `lambdaUid`
  (1754) keys reports and cleared-member maps. A per-node scheme needs ids namespaced by the
  owning spec, e.g. derived from (owner SpecId or stable spec key, per-node ordinal). The id would
  then not depend on how many lambdas earlier specs, or EraseWrappers, minted. With `names.stable`,
  nested lambdas are already emitted as `<owner>_lambda_<k>` (NAME_001 per invariants.csv:717), so
  only the uid needs fixing.

## 13. Prune.pruneAfterInline (Monomorphize/Prune.elm:149-162)

- Reads: all nodes' current bodies, via `Traverse.collectSpecEdges record.nodes` (153). These are
  post-inline, post-KnownCtorCase. The roots are `main` and `flagsDecoder` (50-68) [verified].
- Liveness = DFS reachability from the roots (84-107). Whole-program. Per-spec summary: the
  spec's out-edges from its final body [verified].
- Writes (`rebuild`, 309-407) [verified]:
  - Dead slots of `nodes`, `callEdges` and `registry.reverseMapping` become `Nothing`.
  - **SpecIds are not renumbered** (doc 14-17, 124-126; `Array.indexedMap` keeps indices).
  - `registry.mapping` and `countByGlobal` are emptied, not filtered (372-380).
  - `nextId`, `nextLambdaIndex`, `repr`, the LSS tables, `specHasEffects` and `specValueUsed` are
    carried unchanged (386-406). The inliner had already emptied the last two.
  - `ctorShapes` is **kept as is**, not recomputed (157; doc 144-146), so it still has entries for
    types that only pruned specs mention.
  - `callEdges` is set to `restrictToSccEdges` of the fresh edges, which keeps only intra-SCC edges
    (162, 174-250).
- No closing, no type rewrite, no counters [verified].
- `checkPruned` is a no-op unless `mono.validate` (Steps.elm:814-818) [verified].

## 14. Summary table: per-node form and per-spec summaries

| Step | Node effect = f(node, ...) | Whole-program facts read | Per-spec summary | Shared counters |
|---|---|---|---|---|
| ValidateLimits | none (check) | registry (messages only) | none | none |
| DynamicTypes | sets printType; f(node) | ctorShapes values for witnessed types (type-env-determined) | none (errors: refs) | none |
| PortTypes | none | ports, flagsType, ctorShapes | port registration | none |
| KernelVisible | none | kernel-alias SpecIds, flags spec type, ctorShapes domain (kernel-owned keys), type env | roots list; "I am kernel alias h.n"; types mentioned | none |
| RepresentationMeets | none | callee node types + Via | meets (with callee types) | none |
| EraseWrappers | erase types, drop ctor calls/unbox steps, Debug printType; ctor spec → identity | erasable set, ctorSpecs (callee is erased MonoCtor) | types mentioned, kv roots, meets | **nextLambdaIndex** (one per erased ctor, SpecId order) |
| NullableMaybe | rewrite decision-tree tests; f(node, nullable) | nullable map (from kvErased, meetsErased, erased ctorShapes) | same as above | none (jump ids case-local) |
| TaggedUnions | none (repr.tagged only) | kv recomputed **post-erasure**, meetsErased, nullable | post-erasure kv roots (depends on erasable) | none |
| InlineSimplify | inline/beta/loopify/merge/DCE | snapshot callee bodies (transitive), isRecursive (SCC of callEdges), cost/white/blacklist, specArities, loopifiables | its own body (as callee), cost, arity, edges | **varCounter (global, never reset), lambdaCounter (global, from nextLambdaIndex)** |
| Prune.pruneAfterInline | drop node (slot → Nothing) | reachability from main/flagsDecoder | out-edges of final body | none; no renumbering |
