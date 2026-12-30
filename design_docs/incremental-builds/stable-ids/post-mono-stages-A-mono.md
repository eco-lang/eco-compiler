# A-mono: monomorphization tail stages and per-item translation state

Scope: `compiler/src/Compiler/Monomorphize/Solver/Monomorphize.elm` (abbrev. `MM`), with `Engine.elm` (`EN`),
`Translate.elm` (`TR`), `Store.elm` (`ST`), `LssInfer.elm` (`LI`), `MemberNames.elm` (`MN`),
`Monomorphize/Prune.elm` (`PR`), `Monomorphize/State.elm` (`SA`), `Monomorphize/Analysis.elm` (`AN`),
`IR/Mono.elm` (`MO`), `IR/Mono/Registry.elm` (`RG`), `IR/Mono/StableNames.elm` (`SN`).
Default config assumed: names.stable=True, names.monoKeys=False, lss.enabled=True, lss.report=False,
maxSetSize=0, maxSpecsPerGlobal=0, stamp.maxInstances=8, mono.validate=False (`Config.elm:511-517, 829`).

Tags: [verified] = read in code at the cited line; [inferred] = my reading, not checked end to end.

---------------------------------------------------------------------------------------------------

## Part 1. Stages from the drain to the returned MonoGraph

Driver: `monomorphizeWithKeys` `MM:135-245`. After `drain s2` returns `Ok sDrained` (`MM:187-191`) the
execution order is [verified, `MM:194-220`]:

```
S0  drain's final flush rounds (inside drain)
S1  settleVarCtorRows          MM:478
S2  settleCtorRows             MM:378
S3  settleVarSuccessors  (#1)  MM:1184
S4  settleVarLambda            MM:729
S5  settleVarSuccessors  (#2)  MM:1184
S6  mergeConvergedSpecs        MM:272
S7  assembleRawGraph           MM:4526
S8  pruneGraph -> Prune.pruneUnreachableSpecs (reachability, number close, ctorShapes)  MM:4718, PR:263
S9  MemberNames.nameSpecs -> StableNames.assignSpecSymbols   MM:208-217, MN:144, SN:488
```

The code nests them as `settleVarSuccessors (settleVarLambda (settleVarSuccessors (settleCtorRows (settleVarCtorRows sDrained))))`
(`MM:195-198`): five pass executions of four functions. The module docstring's "four settle
passes" counts functions (`MM:36-44`) [verified]. With report off, each `settleVarSuccessors` runs
`varSuccPass` exactly once; the verify pass runs only under `lss.report` (`MM:1190-1209`) [verified].

The `nameSpecs` call receives both `rawGraph` (pre-prune) and `pruneGraph sFinal rawGraph`
(`MM:208-217`), so S8 is evaluated as an argument of S9 [verified]. `MonoKeys.finish` (`MM:237-242`)
and `renderLssReport` (`MM:230-235`) do not run under default config [verified].

**No checks run inside `monomorphizeWithKeys` after the drain.** [verified] The three default
checks, `checkStageArity`, `checkDynamic` and `checkPortTypes`, are separate steps in
`Pipeline/Steps.elm:340-369`, applied to the returned graph. `checkLayout` sits behind
`mono.validate` (`Steps.elm:376-378`). The only failures in this module are the drain caps:
maxJoinRounds=100 (`MM:3772,3825`), maxSaturationPasses=5 (`MM:4105,4122`), the accessor
EngineBug (`MM:3919-3922`) and watchdog `pendingFailure` (`MM:3814-3816`).

Important global fact: **S1 to S5 write only registry types (`registry.reverseMapping`), never
nodes.** [verified: each returns `{ s | registry = registry1 }` plus census; `MM:432, 700-707, 898-901, 1421`].
Their output reaches the graph through `graph.registry.reverseMapping` (`MM:4575`), which S6 uses
for merging and S9 for naming. The nodes keep their translation-time types.

### S0. End of drain: flush rounds

- `drain` `MM:3763-3819`. When the worklist is empty and `dirtyList` is non-empty, it pushes every
  dirty spec (`List.map SpecializeGlobal dirty`, newest-dirtied first, because `markDirty` conses,
  `EN:3140`), increments `joinRounds`, and recurses (`MM:3797-3806`). It fails at round 100 [verified].
- Each flush item is an ordinary `processItem` (Part 2). A dirty spec that has a node is
  re-translated at its stored (joined) type, and its node is overwritten (`MM:3854, 3869-3870, 4414`).
  The exception is a bodiless node (ctor/enum/box/kernel/manager, `nodeSupportsRetranslation`
  `MM:4324-4346`), which keeps its node and only consumes the dirty mark (`MM:3934-3945`) [verified].
- Reads: `worklist`, `dirtyList`, `lssStats.joinRounds`. Writes: `worklist`, `dirtyList=[]`,
  `joinRounds+1` [verified].
- Per-node form: none. It is the loop itself. Counters: everything Part 2 lists.

### S1. settleVarCtorRows (`MM:478-707`)

- **Reads (whole program):** every live registry row whose global's TOpt node is `Ctor` or `Box`
  (`ctorRowGlobal` `MM:438-453`, via `Engine.nodeOfMono` on env), and `lssStats.flexCtorSpecs`
  (`MM:550`). It builds `cells : Dict (ctorName ++ "|" ++ path) {top, flexVar, sets}` over **all**
  constructor rows (`MM:545-556`). The key is the constructor's *bare name without module*
  (`MM:471-472, 549`), so same-named constructors in different modules share cells [verified].
  Cell merge: `top` OR, `flexVar` OR, `sets` sorted union. It is commutative and associative,
  and fold order does not matter [verified `MM:488-505`].
- **Writes:** registry type of each ctor row, where an `LVar` sits under a cell with no ⊤, no
  flex and some set: `LVar -> LSet union` (`MM:579-597, 685-686`). Plus `argFlowCensus` bumps
  (`MM:700-707`). It does not touch nodes, mint specs or redirect anything [verified].
- **Per-node form:** per *registry row*: `row' = f(row, cells[ctorName|path] for paths in row)`.
  The facts are the cell aggregate for that ctor name, which is a commutative join over all ctor
  rows of that name plus the flex marks of those rows' SpecIds [verified].
- **Counters:** none (census only) [verified].

### S2. settleCtorRows (`MM:378-432`)

- **Reads:** all live ctor rows grouped by `Mono.toComparableGlobal` (home+name), **in ascending
  SpecId order** (`MM:385-401`: consed, then `List.reverse`; `Registry.foldlLive` is ascending,
  `RG:319-336`). Input is S1's output [verified].
- **Union:** `List.foldl (\(_, t) u -> Mono.enrichAnnotations u t) first rest` (`MM:410-411`). The
  structure comes from the lowest-SpecId row, and later rows only feed annotations.
  `enrichAnnotations` is **non-commutative** [verified `MO:1944-2060`]:
  - Where the shapes differ, the left (`structural`) side is kept whole (`MO:1990-2023`).
  - `(LTop, LPartial) -> LTop` but `(LPartial, LTop) -> LPartial` (`MO:2042-2049`).
  - `(LVar a, LVar b) -> LVar a`, and two ⊤ kinds give the left ⊤ (`MO:2057-2058`).

  So the union depends on which spec of the constructor got the smallest SpecId. SpecIds come
  from the registry counter in LIFO discovery order.
- **Writes:** for each row with `Mono.hasTopAnno`, `Registry.updateRegistryType idx
  (enrichAnnotationsTopOnly row union)` when it changes (`MM:413-427`). This writes registry
  only [verified].
- **Per-node form:** per row: `row' = g(row, U_ctor)`, where the fact `U_ctor` is an
  *order-dependent* fold over all rows of that constructor (keyed by SpecId order). A
  deterministic replacement must order rows by a stable key (for example the filing key or
  the stable symbol hash) instead of SpecId, or use a commutative enrich [inferred].
- **Counters:** none [verified].

### S3 and S5. settleVarSuccessors (`MM:1184-1433`)

- **Reads:** every live registry row in SpecId order (`MM:1414-1431`).
  `midKeys = invert lssMemberTable.byKey` (`MM:1218-1219`). `Engine.nodeOf` for the env node of
  each member's global (`MM:1222-1228`). `LssInfer.declaredArityOf` (`MM:1267`) [verified].
- **Rule:** where an arrow has `LSet ms` and its result arrow has an `LVar`, and every member of
  `ms` is pap-able (`KeyPap/KeyGlobal/KeyGround/KeyCtor` with a node) and `d + j < declared
  arity`, the result gets `LSet {papId(g, d+j)}` (`MM:1284-1305`) [verified].
- **Writes:** registry rows (`MM:1421`), and **mints member ids** through `Engine.papMemberIdFor`
  (`MM:1272`). That call interns `KeyPap g k` in `lssMemberTable.byKey` from the shared
  `nextMemberId` counter and records `sources` (`EN:2735-2747, 2691-2715`). New ids are added to
  the local key map, so walking deeper in the same pass sees them (`MM:1275`). No nodes are
  touched [verified].
- **Per-node form:** per row, given the member table: `row' = h(row, keyOf(m) and node-kind and
  declared arity for m in row's sets)`. Facts: the member key of each member in the row,
  `nodeOf(global)` and `declaredArityOf(global)` [verified].
- **Counters:** the member-id counter. The ids minted depend on SpecId order and on how many
  members exist. Deterministic replacement: the member is the key `p|<global>|<k>` itself (part
  01 N6 "full member key trees"), so the id is a pure function of the key; only the integer
  needs replacing [inferred].

### S4. settleVarLambda (`MM:729-901`)

- **Reads:** `lambdaHomesOf s.nodes` (`MM:737, 914-935`). This is a walk over **every translated
  node, dead ones included** (it runs before prune and before merge). For each closure with
  `info.lssMember = Just mid` it records arity and `varCellWalk "/r" bodyType`
  (`MM:1019-1054`). Closures inside captures are skipped (`MM:938-992`). Merge per mid:
  arity equal-or-`Nothing`, cells OR/union. Commutative [verified `MM:1033-1050, 1074-1099`].
  It also reads every live registry row [verified `MM:874-893`].
- **Rule:** an arrow `LSet ms` opens a context if every `m` has a home with arity = #args
  (`MM:740-760`). Below it (result, list, tuple, record, custom; not args) an `LVar` becomes
  `LSet cell.sets` if the cell has no ⊤ and no var (`MM:762-872`) [verified].
- **Writes:** registry rows only (`MM:887, 898`), plus census [verified].
- **Per-node form:** per row: `row' = k(row, homes[m] for m in the row's LSets)`. Facts: the
  per-member closure summary `{arity, cells}`, a commutative join over every node containing a
  closure of member `m`. A per-node summary is therefore `{mid -> (arity, cells)}` for the
  closures in that node. Reading lambda homes from nodes is the plan's "settle pass that reads
  lambda homes" [verified]. Note: because dead nodes contribute, a dead spec can change a live
  registry row, and through S9 its name [inferred from the read order; not tested].
- **Counters:** none [verified].

### S6. mergeConvergedSpecs (`MM:272-360`)

- **Reads:** every live registry row in SpecId order, keyed by `Mono.SpecKey global type` in a
  `specKeyMap` (the `eqKeySpec` equality, `MO:515`). The first (smallest) SpecId per key is kept
  (`MM:275-291`). It reads post-settle types [verified].
- **Writes:**
  - Every merged-away spec: node := `Nothing`, `reverseMapping` := `Nothing` (`MM:330-353`).
  - **Rewrites other specs' nodes:** every `MonoVarGlobal _ specId _` naming a merged id in any
    node is redirected to the kept id (`MM:301-328`, via `Traverse.mapExpr`). Types are not
    touched.
  - main/flags ids are remapped (`MM:355`).
  - It does not renumber or mint anything, and does not touch `registry.mapping` [verified].
- **Per-node form:** `node' = node[ref r -> rep(r)]`. Facts: for each referenced SpecId, its
  class representative, where `rep(r) = min SpecId among live rows with the same (global,
  settled type)` [verified]. "Smallest SpecId" is counter-dependent. A stable replacement is
  "smallest by filing key or stable hash", or simply naming specs by their settled key [inferred].
- **Counters:** none [verified].

### S7. assembleRawGraph (`MM:4526-4597`)

- **Reads:** `s.nodes` (all, including dead), `registry.reverseMapping`, `registry.nextId`,
  `registry.symbols`, `lambdaCounter`, `ports`, `lssMemberTable` (`byKey`, `sources`, `muTied`),
  `env` [verified].
- **Writes (new graph):**
  - `callEdges[i]` = SpecIds referenced by node i, with repeats.
  - `specHasEffects` = node references a `Debug` kernel.
  - `specValueUsed` = the union of all references plus main (`MM:4538-4571`, `4734-4767`).
  - `ctorShapes` empty.
  - `nextLambdaIndex = lambdaCounter`.
  - `ports = s.ports` (list order = first-reach order, `TR:1221-1227`).
  - `lssMemberOrigins = buildMemberOrigins` (per member, from key + source, `MM:4607-4651`).
  - `lssBlockedMembers = muTied`.
  - `lssMemberKinds` empty (report off) [verified].
- **Per-node form:** edges/effects are per node [verified]. `specValueUsed` is a commutative
  union [verified]. Member origins are per member, a function of key + recorded source + env
  [verified].
- **Counters:** none drawn. It copies `lambdaCounter` [verified].

### S8. Prune.pruneUnreachableSpecs (`PR:263-297`, `rebuild` `PR:309-407`)

- **Inputs:** `State.initMVarEnv s.nextMVarId s.superTable` (`MM:4719-4723`). This is the
  end-of-drain **taint table** (`S.superTable`, a `Dict Int SuperType` keyed by
  `Id.toComparable MVarId`, `SA:112-115`); the settle passes do not change it.
  `globalTypeEnv`; the raw graph [verified].
- **Reachability:** a DFS from main + flags init over `callEdges` (`PR:50-107`).
  Whole-program [verified].
- **Close:** for each live node, if `Traverse.anyNodeType hasResidual` then
  `Traverse.mapNodeTypes (Mono.resolveNumberType isNum)`, where
  `isNum mid = superTable[mid] == Number` (`PR:266-286`, `SA:159-166`). The same applies to live
  `reverseMapping` types (`PR:348-370`). Dead slots become `Nothing`; no renumbering (`PR:14-17`)
  [verified]. Per `PR:256-258`, closing turns `MVar _ CNumber` *and* any MVar that the table
  marks number into `MInt` [verified docstring; `resolveNumberType` body not re-read].
- **ctorShapes:** `Analysis.computeCtorShapesForGraph globalTypeEnv (port payload types ++
  flags type) closedLiveNodes` (`PR:292-295`, `AN:626-670`):
  1. collect every distinct `MCustom` over all live nodes (types, exprs, printTypes, captures,
     params, paths);
  2. instantiate each union's constructors;
  3. close transitively over field types.

  **The collection keeps the first-seen representative per layout key** (`AN:78-88`
  `layoutMapMember` skip; nodes folded in SpecId order `AN:327-358`). Two `MCustom`s with the
  same layout key but different lambda sets yield the representative of the lowest-SpecId node
  that mentions it, so the shape field types carry that one's annotations [verified collection
  order; whether any consumer reads lambda sets inside shape field types: not checked].
- **Writes:** new `nodes`, `callEdges`, `reverseMapping`, `ctorShapes`. `mapping`/`countByGlobal`
  emptied. Everything else is copied (`PR:372-407`). It rewrites only each node's own types
  [verified].
- **Per-node form:**
  - close: `node' = close(node, {superTable[v] | v an MVar id occurring in node})`. Bounded by
    the node's variables [verified].
  - liveness: whole-program reachability (a fact per spec: live or not).
  - ctorShapes: per node, the set of `MCustom` types it mentions. The table is a union *except*
    for the per-layout representative choice, which is first-in-SpecId-order. Deterministic
    replacement: choose the representative by a stable order, or key shapes by layout only
    [inferred].
- **Counters:** none (`nextMVarId` only seeds an env that closing does not draw from)
  [inferred; `resolveNumberType` takes only `isNum`, `PR:271-272`].

### S9. MemberNames.nameSpecs (`MN:144-212`) -> StableNames.assignSpecSymbols (`SN:488-567`)

- **Reads:**
  - `holders = FreeLocals.lambdaHolders nodesWithIds` (TOpt graph, `MM:213`).
  - `sFinal.lssMemberTable` (`byKey`, `families` inverted, `MN:149-155`).
  - **raw** (pre-prune, post-settle, post-merge) `reverseMapping` as the keys (`MN:154, 178`).
  - pruned `reverseMapping` for liveness only (`MN:164-170`). So names come from *unclosed*
    types (`MN:38-40`) [verified].
- **Per spec:** `symbol = specSymbol global (hashSpecKey(global, settledType))`. Member ids
  inside types are written as tokens `M<hash of member key tree>`, recursively through
  capture signatures, families (`F<hash>`), and `QualSpecId` qualifiers (which read
  `entries[specId]`, the raw registry type, `MN:376-399`) [verified].
- **Clash groups:** specs sharing a symbol are sorted by `renderSpecKey` and get `_j`
  suffixes (`SN:511-557`). This is whole-program: it depends on the set of other live specs
  with the same hash [verified].
- **Writes:** `registry.symbols`, `lssMemberHashes`, `nameCensus` (`MN:192-212`). It does not
  rewrite nodes [verified].
- **Per-node form:** `symbol(spec) = F(global, settled type, member key trees of members
  reachable from the type, holders) + rank within clash group`. Facts: settled registry type
  (from S1 to S6), member key table restricted to the members reachable, liveness of
  same-hash specs [verified].
- **Counters:** none. The token memo is a cache. Caveat: a member cycle is written `^`
  (`MN:239-240`), and which member is entered first depends on the memo fold (members in id
  order, `MN:158-162`). So with a cycle, tokens could depend on id order. The expected count
  is 0 (`MN:32-34`) [verified code; impact inferred].

### Summary table

| Step | Reads nodes? | Writes nodes? | Writes registry/tables | Per-node/row form | Whole-program facts | Counter |
|---|---|---|---|---|---|---|
| S0 flush | via processItem | overwrite own | everything in Part 2 | no | n/a | all |
| S1 settleVarCtorRows | no | no | ctor rows `LVar->LSet` | per row | cell aggregate per ctor *name*, flex marks (commutative) | none |
| S2 settleCtorRows | no | no | ctor rows with ⊤ | per row | union per ctor, **SpecId-ordered non-commutative fold** | none |
| S3/S5 varSuccessors | no | no | rows; member table | per row | member keys, node kind, declared arity | **member ids** |
| S4 settleVarLambda | **all nodes (dead too)** | no | rows | per row | per-member closure summary (commutative) | none |
| S6 merge | all nodes | **redirect refs in all nodes**; drop merged | reverseMapping | per node | class rep = min SpecId per settled key | none |
| S7 assemble | all nodes | no | builds graph tables | per node | none beyond member table | none |
| S8 prune | live nodes | close types of each live node | reverseMapping, ctorShapes | per node | reachability; taint entries of node's vars; ctor-shape representative (first in SpecId order) | none |
| S9 names | no | no | symbols, member hashes | per spec | settled type, member key trees, clash group | none |

---------------------------------------------------------------------------------------------------

## Part 2. Run-wide state that translating one item touches

`processItem` (`MM:3852-4043`) pops a SpecId:

1. Skip if it has a node and is not dirty (`MM:3854`).
2. Look up `(global, storedType)` (`MM:3859`).
3. `resetItem`: fresh store and empty per-item fields (`EN:3294-3296`).
4. Set `currentSpecId`, and `demandQualified = demandQualifiedFor storedType` (`MM:3889-3896`).
5. Accessor, or `resolveGlobalNode`, then `specializeNodeSaturating`. The latter runs up to 5
   passes against the same store, with *no rollback of run-wide state* (`MM:4098-4117`).
6. `harvestSuperTableExcept` (`MM:3956`).
7. `ResolveAccessorValues.rewriteNode home lambdaCounter` (`MM:3958-3959`).
8. Completion join (`MM:3964-4016`).
9. `finishNode` (census replay, store node, `MM:4397-4419`).

Per-item fields (`store`, `memo`, `revMemo`, `varEnv`, `numberMulti`, `localMulti`,
`derivedDestructors`, `localCanTypes`, `itemAux`) are reset (`EN:2232-2241, 3294-3296`)
[verified]. Everything else in `S` (`EN:2204-2230`) is run-wide.

### Run-wide state, field by field

| State | Key | Written by (item-time) | Read by (item-time) | Order matters? |
|---|---|---|---|---|
| `registry.reverseMapping` (stored types) | SpecId | callee probe: create or **join** (`RG:171-214`, via `EN:3188-3195`); own completion join `MM:3964-4016`; settle passes S1 to S5 | own `lookupSpecKey` at start (`MM:3859`) and in completion join (`MM:3966`); callee stored type in the probe | **Yes.** `joinAnnotationsChanged a b` is left-biased: a's ⊤ is kept over b's lower-code ⊤ (`MO:2604-2606`), and shape mismatches widen `a` (`MO:2676-2683`). The underlying `unionAnno` is **not associative**: `(LVar i ⊔ LSet ys) ⊔ LVar j = LPartial ys`, but `(LVar i ⊔ LVar j) ⊔ LSet ys = ⊤` (`MO:3041-3082`). `LVar n` is numbered per read-back type (`ST:2258, 2283, 2705`), so `LVar 0` from two unrelated demands joins as equal [verified]. |
| `registry.mapping` / `nextId` (SpecIds) | `SpecKey global keyType` | `getOrCreateSpecIdKeyed` (`RG:201-214`), seeds `MM:3705` | every enqueue | **Counter.** A new spec gets `nextId`. Node references hold SpecIds (`TR:2685-2686`) [verified]. |
| `scheduled`, `worklist`, `dirtySpecs`/`dirtyList` | SpecId | `enqueueSpecCommit` (`EN:3052-3068`), `markDirty` (`EN:3131-3141`); `processItem` clears own dirty bit (`MM:3882`) | `enqueueSpecCommit` (push vs mark dirty) | Yes. The dirty decision depends on whether the join changed the stored type *at that moment* [verified]. |
| `superTable` (**taint table**) | `Id.toComparable MVarId` (program-wide MVar ids from AssignMVarIds; fresh ids possible) (`EN:2218`, `SA:112-115`) | `harvestSuperTableExcept` after each item: inserts `Number` for every `revMemo` MVarId whose Point ended `FlexSuper/RigidSuper Number`, except the own global's annotation vars and isolated-load Points (`EN:3520-3555`, `MM:3956`) | (1) residual read-back: `MVar id CNumber` vs `CEcoValue` (`ST:2577-2595`); (2) `hasNumberVar` decides let-bound number-multi eligibility (`TR:5323-5327`, used `TR:5308-5317`); (3) `isScalarVar` in kernel licence checks, both in signature inference (`LI:1940`) and in `licensedKernelAliasNode` during the completion join (`MM:4365`); (4) prune (S8) | Writes are monotone inserts of `Number`: commutative as a set. **Reads see the table as of this item**, so a node depends on which items ran earlier [verified]. Loads use the static `env.superStatic`, not this table (`ST:250-305`) [verified]. |
| `nextMVarId` (type-var ids) | counter | `allocFreshId` (`TR:7593`), `cutKernelType` (`TR:3101`), `remapEcoVarsFresh` (`TR:4404, 4414`), zonk residual ids for Points no MVarId minted (`ST:2601-2608, 2289`) | the same | **Counter.** Fresh MVar ids end up in node types [verified]. |
| `lambdaCounter` (LambdaIds) | counter | `allocLambdaId` -> `AnonymousLambda env.currentModule n` (`TR:1557-1560`); `ResolveAccessorValues.rewriteNode` (`MM:3958-3959, 4021`) | the same | **Counter.** Advanced by discarded saturation passes and by re-translations too [inferred from `MM:4117` passing the advanced state]. |
| `kernelArgCounter` | counter | `bindKernelArgs`: local names `"$ka<n>"` (`TR:3158-3176`) | the same | **Counter.** Local names in nodes [verified]. |
| `nextMemberId` + `lssMemberTable.byKey` (member ids) | `MemberKey` -> Int | `internMemberKey`/`memberIdFor` (`EN:2691-2715`); zonk grounding (`ST:3058-3067`); `TR:4105-4108`; signature inference (`LI:1282-1312, 1728, 2032, 2417`); stampSelfSpine | every member mint/lookup | **Counter** (get-or-create). Member ids appear in node types and `ClosureInfo.lssMember` [verified]. |
| `lssMemberTable.families`/`familyCount`/`familyOf` | `FamilyKey` -> Int | `recordFirstMint` (`EN:1032-1061`) | capture signatures name a captured lambda by **family number** (`EN:564-568`) | **Counter**, so member *keys* contain run-order numbers [verified docstring; `captureSigFor` body not re-read]. |
| `lssMemberTable.firstMint` | `(specId, qrk)` | `recordFirstMint` (`EN:1039`) | `lambdaMemberLayoutQualified` (`EN:941`): every later mint in the same spec (saturation passes, re-translations) returns the recorded id | First-writer-wins. A re-translation is pinned to its first translation's ids [verified]. |
| `lssMemberTable.lambdaQualified` | member id -> (qrk, first spec) | mint (`EN:1530-1534`, only if absent) | `demandQualifiedFor` (`MM:4052-4072`) | First-writer for the spec part; the qrk part is a function of the key [inferred]. |
| `itemAux.demandQualified` (derived) | qrk -> min mid | `processItem` (`MM:3894`) | μ-tie in `lambdaMemberLayoutQualified` (`EN:943-963`) | A function of the stored type plus `lambdaQualified` [verified]. |
| `lssMemberTable.muTied` | mid set | `recordMuTied` (`EN:1553-1563`) | only S7 (`lssBlockedMembers`) | Commutative union [verified]. |
| `lssMemberTable.specWidenedKeys` | SpecId | `recordSpecWidenedKey`: once at creation, from the *creating* demand (`EN:3226-3239`), seeds (`MM:3709`) | `layoutQualKey` qualifies every lambda mint in that spec (`EN:995`) | First-writer (creator). Under maxSpecsPerGlobal=0 the creation key equals the registry key, so all demands filed under it have the same widened key [inferred]. |
| `lssMemberTable.rootLamOf` | raw lambda -> global | `TR:1510-1527`, when a definition's root lambda is translated | `instanceQualTagFor` (`EN:812`), `mintKeyFor` (`EN:997`), `LI:264` | First set when the root lambda is first translated. Signature inference uses raw ids for lambdas (`LI:232, 711`), so it does not hit this [verified]. |
| `lssMemberTable.sources`, `provisionalStandalone` | mid | `papMemberIdFor`, `standaloneMemberIdFor` (only if absent, `EN:2735-2766`) | grounding, origins (S7) | First-writer per id; content is a function of the key [inferred]. |
| `lssSignatures` (+ `lssInProgress`) | global id | `inferUnit`, **lazily on first demand**, memoised forever (`LI:128-172, 426-462`). Inference first pre-resolves every referenced global's signature (`LI:571-613`): a transitive closure | every call site's `instantiateLss` | **First-writer-wins.** Content depends on `superTable` at inference time (licence check `LI:1940`) and on member ids minted then [verified]. |
| `monoMemo.callMemo` | `SpecKey global (ground fn type, ⊤ arrows)` | `TR:2754` | `TR:2718`: a hit **skips instantiate, unify and enqueue** and reuses the SpecId (`TR:2719-2729`) | First-writer. Later callers record no enqueue, so no join and no dirty mark [verified]. |
| `monoMemo.schemeMono`, `aliasMemo`, `intern`, `nodeResolution` | global id / AliasKey / type | caches (`EN:3573-3579`, `ST:3336-3355`, `EN:3614-3640`, `MM:4212-4239`) | lookups | Pure caches of functions of the program [inferred for schemeMono and aliasMemo; verified for nodeResolution]. |
| `globalIds` | global -> id | `mintGlobalId` (`EN:2457-2465`) for globals not in env | indexing | Counter, but internal only (never in output, `MM:3657-3658`) [verified]. |
| `specCountByGlobal` (spec budget) | gid | `enqueueSpecKeyed` on creation (`EN:3209-3217`) | `underBudget` (`EN:3176-3177`) | No effect at maxSpecsPerGlobal=0 (always under budget) [verified]. |
| `specParent` | SpecId | `checkCreatedSpec` (`EN:1876-1879`) | `polymorphicRecursionFailure`, which walks the ancestor chain up to 100000 (`EN:1915-1934`) | Affects failure only [verified]. |
| `ports` | list; dedupe by key | `recordPort` (`TR:1221-1227`) | dedupe | First-reach list order reaches `graph.ports` [verified]. |
| `lssStats.flexCtorSpecs` (**flex marks**) | ctor SpecId | `markFlexCtorSpec`, written by the *caller* item (`TR:2796-2802`, `EN:1713-1715`) | S1 | Commutative union [verified]. |
| `lssStats` census, `joinRounds`, `retranslations` | | many | `joinRounds` by drain | Census only, except `joinRounds` [verified `EN:202-208`]. |
| `itemAux.pendingFailure` | | watchdog | drain | [verified] |

### (a) Re-translating item i alone

To reproduce i's node bit-for-bit, the environment snapshot must supply the following.

- **Own key and type:** `(global, storedType)` as read at `MM:3859`; its `specWidenedKeys[i]`;
  `lambdaQualified` for each member in `storedType` (to recompute `demandQualified`). Size:
  bounded by the members in the type [verified].
- **Re-translation pins:** `firstMint[(i, *)]` when the item is a re-translation [verified].
- **Signatures:** for every global it calls. If any is not yet memoised, inference runs inside
  the item and pre-resolves the *transitive* referenced set (`LI:571-613`). That read is
  unbounded (up to program size), and its results depend on the taint table at that moment
  [verified].
- **Taint entries:** for every MVarId it reads back as a residual, every let it tests with
  `hasNumberVar`, and every kernel licence check. These are point reads, bounded by the item's
  variables [verified]. Plan problem: the keys are program-wide MVar ids.
- **Interning and SpecIds:** member-table entries (key -> id) for every key it interns or
  grounds, `families` numbers for every captured family, `rootLamOf` for lambdas it mints, and
  the registry `mapping` for every callee key (to return the right SpecId).
- **Call memo:** entries for its ground calls. A hit changes nothing in the node but suppresses
  the enqueue and join effect.
- **Counters:** the current values of `nextMVarId`, `lambdaCounter`, `kernelArgCounter`,
  `nextMemberId`, `familyCount` and `registry.nextId`. Every *new* key, spec, lambda, `$ka`
  local and fresh type variable is numbered from them, so **the minted ids depend on every
  prior item**. This dependency is unbounded in the sense the question means [verified].

Size: excluding counters and lazy inference, the snapshot is proportional to the item. That is
dozens to a few hundred entries, mostly member-key -> id and callee-key -> SpecId [inferred].
With counters it cannot be bounded unless every counter-drawn id becomes a function of the item
(item-relative ordinal or full key) [inferred].

There are 6 output-visible counters: SpecIds, member ids, family numbers, MVar ids, LambdaIds,
`$ka` names. `globalIds` is a 7th, internal only [verified].

### (b) Can the end-of-loop state be rebuilt from per-item effect logs without translating?

Only by replaying the logs in the original order. It is not order-free:

- **Counters:** all six output-visible counters are order-dependent. Replay must re-intern by
  key in the original order [verified].
- **Non-commutative joins:**
  - Registry joins are left-biased and non-associative (`MO:2604-2606, 3041-3082`).
  - The completion join is `join(actualType, stored)` with recover and re-stamp (`MM:3970-3993`).
    It interleaves with later demands' joins, and whether a demand marks a spec dirty depends on
    the join outcome at that time (`EN:3197-3198, 3052-3058`) [verified].
- **First-writer-wins:** `lssSignatures` (content depends on taint and counters at inference),
  `firstMint`, `lambdaQualified`, `families`, `specWidenedKeys`, `rootLamOf`, `callMemo`,
  `sources`, `ports` order [verified].
- **Commutative / monotone:** `superTable` (Number inserts), `flexCtorSpecs`, `muTied`,
  `scheduled`, `specValueUsed`. The nodes array is last-write-per-SpecId, where a re-translation
  overwrites [verified].

So the logs must record keys, not ids, and replay must be sequential. The planned "effect
log in order" is required, not optional [inferred].

### (c) Translating a node after the loop, with end-of-loop state

Doing this does **not** reproduce the loop's node. Differences:

1. **Stored type.** `processItem` reads the registry type, which after the loop is the final
   join and, if done after S1 to S6, also the settled and merged type. So the demand differs,
   and so does `demandQualified`, which feeds the μ-tie (`EN:943-963`) [verified].
2. **Taint.**
   - Residual reads mark `CNumber` where the loop had `CEcoValue`. Prune would close both to
     `MInt`, so these converge after S8 [inferred].
   - `hasNumberVar` can flip let-number-multi eligibility, which changes node *structure*
     (per-use let copies, `TR:5308-5317`) [verified read site; flip not observed].
   - Licence checks at `MM:4365` can flip the completion join's ⊤ recovery [verified read site].
3. **Ids.**
   - `firstMint` pins lambda member ids, which is good (`EN:914-920`).
   - New keys get end-of-counter member ids and family numbers.
   - Every closure gets fresh LambdaIds, fresh MVar ids and new `$ka` names.
   - SpecIds of existing callees are found again only if the probe keys equal the loop's.
4. **Signatures.** Already memoised, so they are equal to the loop's [verified memo]. A callee
   first demanded only by this re-translation would be inferred under the end-of-loop taint.
5. **Call memo.** Hits suppress enqueues. Probes of existing specs would join again and could
   mark them dirty or change their stored type (side effects on others) [verified].

Hence the plan's rule (`plans/incremental-front-end-05-skip-global-phase.md:160-171`) holds:
re-translate at the item's replay position with its recorded stored type. Ids must also be made
item-relative, or re-mapped through keys, for the node to be byte-equal [inferred].
