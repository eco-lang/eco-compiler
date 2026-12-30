# D: code-generation entry tables and the two identities (spec, lambda)

Scope: Elm front end at /work/compiler/src, default config (`Config.default`, Config.elm:791-865).
Every claim is marked [verified] (read in code at the cited line) or [inferred] (reasoned from
code or docstrings, not traced end to end). Paths are relative to /work/compiler/src unless absolute.

Default switches that matter here [verified, Config.elm:832-864, 509-518, 1032-1042]:
names.stable=True, names.typeDescs=False, names.monoKeys=False; constThunks=2; bytesFusion
{enabled, decode}=True; list.chunks=True; hashIntrinsic=True, hashedSpine=True; sretResults,
psplitParams, sretFresh, sretTailFuncs=True; repr.census=Nothing; cafMemo.enabled=True;
cafMemo.hoist.enabled=False **but hoist.constData=True**, so CafHoist runs in data-only mode
(Pipeline/Steps.elm:1007-1014) [verified]; mono.lss.enabled=True, lss.maxSpecsPerGlobal=0
(unlimited) [verified].

---------------------------------------------------------------------------------------------

## Part 1. Code-generation entry

### Entry point

- `Builder/Generate.elm:78` imports `Compiler.GenerateMlir.Backend as MLIR`; the calls are
  `MLIR.streamMlirToWriter` (Generate.elm:2214) and `MLIR.streamMlirBytecode` (Generate.elm:2251)
  [verified]. Before either, Generate runs `constThunkCensus` (report only, off by default)
  and computes `namesCensusLine` (stats) [verified, 2202-2208].
- Both entry points call `buildContext ecoConfig monoGraph0` once (Backend.elm:307, 396), then
  generate nodes in SpecId order (`Array.toIndexedList nodes`, 310/399), then the trailer
  (lifted lambdas, main, kernel decls, type table: `generateTrailer`, 248-285) [verified].
- No part-04 "slice" exists in code: plans/incremental-front-end-04-*.md is `status:
  not-started`; no slice code in Builder/Generate.elm or GenerateMlir (grep) [verified].

### Whole-program tables, in the order `buildContext` computes them (Backend.elm:101-181)

Elm is lazy-free but `let` order is not execution order; the list is in data-dependency order,
which is the order they are written in `buildContext`. All are computed before the first
`generateNodeOps` [verified: built in `buildContext`, which both entry points call first].

| # | Table | Code | Reads | Produces | Does node N's MLIR depend on it? Function of N + which whole-program facts? | Walk-wide counter? |
|---|---|---|---|---|---|---|
| 1 | `signatures` | `Ctx.buildSignatures nodes` (Backend.elm:107-108; Context.elm:1297-1299) | each node's type/closure shape | `Array (Maybe FuncSignature)` by SpecId | Yes: every call/reference in N reads the **callee's** signature (`Ctx.signatureOf`, Expr.elm:803-809). Per-entry it is a function of that one node only (`Array.map extractNodeSignature`) [verified]. So N depends on callees' signatures. | No [verified] |
| 2 | `ctorBySpec` | `buildCtorBySpec` (1491-1505) | every `MonoCtor` node | SpecId -> CtorShape | Yes, read in many places (Expr.elm:3780, 4004, 4054, 5383, 7056, 7268; TailRec.elm:541) to recognise ctor calls in N. Entry is a function of the ctor node alone [verified]. | No |
| 3 | `nullConsBySpec` | `buildNullConsBySpec` (1601-1624) | nullary ctor / enum nodes + `CtorTag.embedsAsNullCons home name` | SpecId -> tag | Yes via `arity0BySpec` (row 7). Per entry: function of the referenced node [verified]. | No |
| 4 | `constCtorBySpec` | `buildConstCtorBySpec` (1532-1552) | nullary ctor nodes named `Maybe.Nothing` | SpecId -> "Nothing" | Yes via `arity0BySpec`. Per-node [verified]. | No |
| 5 | `sretPromoted` ($sret workers) | `buildSretPromoted` (643-...; doc 618-641) | all define/tailfunc nodes, `ctorShapes`, `ctorBySpec`; **call sites in every other node** (`calledInLetPosition`, 693-) and with `sretFresh` a greatest/least fixpoint over members (783-863) | SpecId -> SretInfo | Yes: N gets a worker+shim (Functions.elm:597-613) and **callers** of N emit multi-result calls (Expr.elm:7224, 7350-7356). Not a function of N: requires "somewhere in the graph a `let` binds the result of a direct call to it" (doc 629-630) and, with sretFresh, membership of N's callees (fixpoint) [verified doc; fixpoint code partly read]. | No counter; fixpoint iteration capped [inferred from doc 636-640] |
| 6 | `psplitPromoted` ($psplit workers) | `buildPsplitPromoted` -> `psplitFixpoint` (1081-1111), up to 5 passes (`iter >= 4`, 1107) | all nodes, ctorShapes, ctorBySpec, sretPromoted; call sites in other nodes (`psplitScanExpr`, `psplitSiteHit`, 1258-1453) | SpecId -> PsplitInfo | Yes: N's worker (Functions.elm:597-600), callers' split calls (Expr.elm:3701-3707), tail loops (TailRec.elm:465), let promotion (Expr.elm:5569, 7061). Not a function of N: "lets a call made inside a member's body ... justify its callee" (1093-1097); capped fixpoint (5 passes) means the result is not even guaranteed to be the fixpoint [verified]. | No counter; pass cap |
| 7 | `arity0BySpec` = ConstThunks + constCtor + nullCons + nullWord | Backend.elm:130-151; `ConstThunks.build` (ConstThunks.elm:97-127); `buildNullWordBySpec` (1558-1579) | ConstThunks: `registry` (for `lookupSpecKey` of a callee's global, ConstThunks.elm:405), `signatures`, `nodes`, `main`, nullCons, constCtor; nullWord: `repr.nullable` | SpecId -> Arity0Ref (`NullWordRef` > `NullConsRef` > `ConstCtorRef` > `ConstThunkRef body`; later folds overwrite earlier, 126-129) | **Yes, and it copies bodies.** A reference in N to an arity-0 spec B with `ConstThunkRef body` emits **B's body inline in N** (`generateConstThunkRef`, Expr.elm:739-777, dispatched 846-847); the graph is not changed and B's own function is still emitted (ConstThunks.elm:10-13) [verified]. It does not redirect references to a different spec; it replaces the call by B's body. B's admission depends on B's body and, through alias chains and `closed`, on other nullary specs' verdicts (`phase1Class` -> `verdictOf env inProgress target`, 295-308; `closed` -> `phase1Class`, 374-380) [verified]. Admitted bodies may reference other admitted thunks; those references are expanded again when B's body is generated in N (generateVarGlobal is re-entered) [inferred]. So N's MLIR = f(N, final bodies of every transitively referenced admitted nullary spec, their signatures, registry globals of core callees, repr.nullable). Closed bodies contain no closures (only literals, locals, lets, pure calls; 333-380) so no lambdas are copied [verified]. Also gates scalar CAF memo of B itself (Functions.elm:738) [verified]. | No counter; memo keyed by SpecId, result order-free (`Dict.foldl` over verdicts) [verified] |
| 8 | spec symbols check | `StableNames.checkUnique nodes registry` (Backend.elm:154-160; StableNames.elm:624-653) | `registry.symbols` for every live node | crash on duplicate, else the registry unchanged | Indirect: symbols come from the registry (Part 2). | No |
| 9 | `inlineBodies` | `MonoInlineSimplify.buildBodyLookup monoGraph0` (Backend.elm:163; InlineSimplify.elm:182-213) | every non-recursive `MonoDefine` whose body is not a case; recursion from `callEdges` ("A graph whose `callEdges` is empty, as `optimize` returns it, has no recursive specialization", 176-179) | SpecId -> (params, body) | Yes, through **bytes fusion encoder reify**: `BFReify.reifyEncoderWith ctx.inlineBodies ...` (Expr.elm:3478) looks up the body of a named function mapped over a length-prefixed list (`Dict.get specId bodyLookup`, Reify.elm:913) and compiles it into N's fused loop [verified]. So N's MLIR depends on **another spec's final body**. Closures in those bodies are re-queued under their uid, hence their owner's stable name (`queueSkippedLambdas`, Expr.elm:3527-3539; NAME_001 clause 3) [verified]. Decoder fusion reads only `registry` (global names) and N's own let-bound exprs (`BFReify.reifyDecoder registry decoderExprs`, Expr.elm:3300, 3339) [verified]. | No |
| 10 | `lambdaSymbols` | `(StableNames.lambdaSymbols registry nodes).symbols` (Backend.elm:164-171; StableNames.elm:736-788) | every node's final expression and owner `registry.symbols` | uid -> `<ownerSym>_lambda_<k>` | Yes: every closure creation, fast-evaluator stamp, callback stamp and template callee in N is spelled through it (`lambdaSymbolOf`, Expr.elm:1308-1315; `fastRefBaseName`, 345-351). For lambdas N owns, the name is f(N's symbol, N's final body). For **stamped references to lambdas of other owners** (AbiCloning `fastEvaluator` with no spec, `CallbackLambda`), N's MLIR depends on the other owner's symbol and final body [verified mechanism; that cross-owner stamps occur: inferred from AbiCloning representative rule, see Part 2(c)]. | k is a per-owner ordinal; the fold over nodes is global but the counter restarts at 0 per owner (`Traverse.foldExprAccFirst (nameIn owner) ( 0, naming )`, 772) [verified] |
| 11 | `hashedPromoted` ($hashed workers) | `hashedPromotion` -> `HashedSpine.promote` (Backend.elm:177, 1640-1645; HashedSpine.elm:449-540) | every node's `Hash.hashed` call sites (`hashedCalls nodes`), spine leaves, eligibility, excluded = sret/psplit members | SpecId -> Template | Yes: N gets a `$hashed` worker (Functions.elm:499) and callers call `g$hashed` (Expr.elm:4104-4109). Demand-driven **from callers** (seeds are other nodes' `Hash.hashed` args, 457-467) then a "useful" fixpoint (500-526). Not a function of N. The template stored for N is the **first** demanding template reached (`if Kv.member specId acc then demand rest acc`, 476-477), retargeted to N's type (`retarget`, 99-115, which keeps `template.region` and `callInfo` from the first caller) [verified]. Whether the region reaches output: emitted locations are unknown (plans/incremental-front-end-01 N7 note) [inferred]. | No counter, but first-wins over a list built in node order [verified] |
| 12 | `listTemplates` | `ListTemplate.derive ecoConfig monoGraph0` (Backend.elm:178; ListTemplate.elm:116-159) | `ListCombinators.recognize` (registry globals = elm/core List.*; ListCombinators.elm:223-), the spec's node, `g.listCallbacks` (AbiCloning stamps, AbiCloning.elm:867), else `findStamp nodes 2 ...` which looks **one level down into the helper spec the callback is passed to** (ListTemplate.elm:401-437) | SpecId -> Info{op, callee : Maybe CallbackStamp, elemKind, resultKind} | Yes: a template spec is emitted as one `eco.list.*` op (Functions.elm:938-940). `callee` is a `CallbackLambda LambdaId ...` / `CallbackSpec SpecId` / `CallbackPap SpecId` (IR/Mono.elm:4525-4528) naming a lambda or spec of **another node**; its symbol is emitted. Function of N + registry global + AbiCloning's stamp + up to 2 levels of helper bodies [verified]. | No |
| 13 | `ctorCensus` | `CtorCensus.build (ecoConfig.repr.census /= Nothing) ...` (Backend.elm:187-189; CtorCensus.elm:150-153) | ctorShapes, kernelVisible, tagCensus | empty table by default | Default: no (`build` returns `empty` when off). When on, ids are dense over a sorted class list (whole-program) [verified off-path; on-path inferred]. | Dense ids when on |
| 14 | `reprInfo` (nullable, tagged) | `Ctx.withReprInfo repr` (Backend.elm:181) | graph `repr` tables from the representation passes | layout maps | Yes, N's layout/constant choices read whole-program representation verdicts (computed before codegen) [inferred]. | No |

Not in `buildContext`:
- **TypeTable / type ids.** Built in the trailer from `ctx.typeRegistry` as it stands after nodes and lambdas (Backend.elm:251-280). Types are registered during per-node generation, in walk order. With names.stable the id written in N is `StableNames.typeKey` (2^32 + hash of layout key; StableNames.elm:890-898), **probed upward past a key already held** (`probeTypeKey reg.typeKeysUsed`, Context.elm:822, 951-954). So N's type ids are a function of the type alone **unless** a hash collision occurs, in which case they depend on registration (walk) order (census `typeKeyCollisions`, expected 0) [verified]. The table itself (ranks) is whole-program (NAME_001 clause 5) [verified]. With typeDescs (off by default) no probing; a pair clash crashes [verified doc, StableNames.elm:901-907].
- **KernelAbi.** Per call site: symbol and ABI types from (kernel key, arg types, result type) only (KernelAbi.elm:1-40 docstring) [inferred from docstring]. Kernel declarations accumulate walk-wide in `ctx.kernelDecls` keyed by symbol and are emitted in the trailer (Backend.elm:260-270; Context.elm:1132-1139). A decl's `gcLeaf` is OR-ed across registrations (Context.elm:1138) [verified]. N's own ops do not depend on it.
- **gc-leaf / reach / cap tables**: not computed in Elm codegen; those are back-end (C++) whole-program facts (memory note "GlobalOpt decides, codegen writes") [inferred; not found in GenerateMlir].
- **Ctor layouts**: `ctorShapes` passed to `initContext` (Backend.elm:162) and layouts computed per use (`Types.computeTupleLayout`, `computeCtorLayout`) [verified for sret; inferred elsewhere].
- **CAF memo decision** for N: `cafMemoQualifies` reads `arity0BySpec` membership of N (Functions.elm:713-738) [verified].

### Walk-wide state threaded through per-node generation (`Ctx.Context`)

- `nextVar`: reset per function (Functions.elm:251, 789, 883, ...; Lambdas.elm:267) [verified]; SSA names local.
- `nextOpId`: **never reset** (only initContext, Context.elm:425; incremented by every `Ops.mlirOp`, Ops.elm:131 / Context.elm:1000-1004). It is a walk-wide counter, but op ids are not printed (no `.id` use in the-sett/elm-mlir Pretty.elm; `id` field only in Mlir.elm:260, 420-426) [verified by grep of the package at /home/dev/.eco/0.3.0/packages/the-sett/elm-mlir/6.0.0]. With names.stable off it reaches `_tail_`/`_lazy` legacy names (Expr.elm:5165, 5761) [verified].
- `localFnOrdinal` + `currentFuncName`: reset per node/lambda (Functions.elm:493; Lambdas.elm:167); `_tail_<disp>$<k>$<enclosing>` / `_lazy<n>$<k>$<enclosing>` (Expr.elm:5062-5076; StableNames.elm:971-982). Local to the enclosing function [verified]. Same sibling-shift property as lambdas, within one function.
- `pendingLambdas`, `pendingFuncOps`: walk-wide queues; lifted lambdas and local tail functions are emitted in the trailer, after all nodes, not adjacent to their owner (Backend.elm:38-43, 251-252; Lambdas.elm:66-100). Duplicates by name dedup'd if equal, crash if different (Lambdas.elm:85-110) [verified]. Emission order is therefore walk order, not per owner.
- `typeRegistry`, `kernelDecls`, `ecoSystemManagers`: walk-wide accumulators feeding the trailer [verified].
- Cleared between nodes: only `decoderExprs`, `localEvaluatorParams` (Backend.elm:197-208) [verified].

### Summary for Part 1

N's emitted MLIR is a function of: N's final body; N's symbol; callees' signatures and symbols;
**other specs' final bodies** (constant-thunk bodies inlined at reference, bytes-fusion map
bodies, list-template helper bodies to depth 2); **other owners' final bodies** (lambda ordinals
of stamped foreign lambdas); and whole-program fixpoints decided from **callers** (sret, psplit,
hashed). None of the Backend tables uses a walk-wide counter for an emitted id under the default
config; the only order-dependences that reach emitted text are type-key probing on collision,
HashedSpine's first-template-wins, and (from earlier passes, Part 2c) AbiCloning's
"first instance in node order" / "smallest SpecId" choices.

---------------------------------------------------------------------------------------------

## Part 2. Identities

### (a) Emitted spec symbol

- Format `<Mod>_<name>_$_<H>` / `accessor_<field>_$_<H>` (`specSymbol`, StableNames.elm:85-92).
  `<Mod>` drops the package (`canonicalToMLIRName`, 1055-1058), but H hashes the package [verified].
- H = `StableHash` of (global fragments, "|", type token) (`hashSpecKey`, 448-459). The type token
  hashes the spec-key form: MVar CNumber as Int, every MVar CEcoValue alike, every LTop alike,
  `LVar n` kept, LSet and LPartial alike, members by **member tokens sorted** (172-323, 351-442)
  [verified]. Member tokens are hashes of the interned `Engine.MemberKey` with source lambdas
  written by holder name `<pkg>/<Module>.<holder>#<pre-order ordinal>` (MemberNames.elm:11-36,
  232-265, 359-373) [verified].
- Input: `raw.registry.reverseMapping`, i.e. each spec's **stored type at the end of the work loop,
  after the settle passes and `mergeConvergedSpecs`, before prune** (Solver/Monomorphize.elm:194-217;
  MemberNames.elm:137-180, `entries = raw.registry.reverseMapping`) for specs live after prune
  (`isLive`, MemberNames.elm:164-170) [verified]. The stored type moves during the loop: joined on
  every keyed hit (`getOrCreateSpecIdKeyed`, Registry.elm:171-199), and rewritten by
  `updateRegistryType` (Solver/Monomorphize.elm:424, 686, 887, 1421, 4010-4013) [verified]. So H is
  known only after the loop.
- Collisions: equal H within one global -> clash group sorted by `renderSpecKey` (full rendering,
  members by `fullMemberString` to depth 8), j-th after the first gets `_<j>` (StableNames.elm:511-557;
  MemberNames.elm:175) [verified]. Codegen crashes if two live specs still share a symbol
  (`checkUnique`, 624-653) [verified].
- After mono, `registry.symbols` is written only by `cafSymbols` (GlobalOptimize) and
  `hoistSymbols` (CafHoist); Prune and the subst engine copy it (grep for `symbols =`:
  Prune.elm:379, Subst/Monomorphize.elm:293, Solver/Monomorphize.elm:4575, StableNames.elm:567)
  [verified]. Later post-mono type changes (erasure, prune's `closeType`, Prune.elm:~355-379) do not
  re-hash [verified for prune; inferred for the rest].

### (b) Filing key

- A spec is created under `Mono.SpecKey global keyType` in `registry.mapping`
  (Registry.elm:130-152, 171-214). With LSS on (default), `enqueueSpecKeyed` uses
  `keyType = monoType` (the demanded type, lambda sets included) while the global is under
  `lss.maxSpecsPerGlobal` (0 = unlimited, the default), and the widened type past the budget
  (Engine.elm:3155-3195) [verified]. storeType = the demand; on a later hit the stored type becomes
  the annotation join (Registry.elm:163-196) [verified].
- Known at creation time [verified]. But it is **not retained**: `assembleRawGraph` builds the
  registry with `mapping = Mono.specKeyMapEmpty` (Solver/Monomorphize.elm:4575), and Prune does the
  same ("The forward mapping is not rebuilt", Prune.elm:372-379) [verified]. `recordFilingType`
  keeps a SpecId -> filing type array only when `names.monoKeys` is on (Engine.elm:3801-3818; called
  3026, 3231) [verified]. **So under the default config no structure reaching codegen holds the
  filing key.**
- MonoKeys K2 writes a filing key as (global name, `keyTypeHash` of the filing type in spec-key
  form, members by K4 keys) (MonoKeys.elm:19-29) [verified docstring].

### (c) Where symbol and filing key are not in bijection

1. **Converged specs merged** (`mergeConvergedSpecs`, Solver/Monomorphize.elm:248-360): two filing
   keys (differing only in lambda sets) whose stored types converge to one `eqKeySpec` class are
   merged into the smallest SpecId; the other's node and reverseMapping become `Nothing`, references
   are rewritten. Many filing keys -> one symbol; the kept representative is chosen by SpecId
   [verified]. `mapping` is not updated (only `reverseMapping`, 344-358) [verified].
2. **Hit-joins**: several demands filed under one key share one spec whose stored type is their
   join (Registry.elm:155-199); one filing key, but the symbol hashes the joined type, which depends
   on which demands occurred [verified].
3. **Widened keys past the budget**: off by default (maxSpecsPerGlobal=0) [verified]; when on, a
   widened key and an earlier unwidened one can coexist for one global (Engine.elm:3165-3170).
4. **Prune merges**: MemberNames names from pre-prune keys because prune's number-closing "could
   merge two of them" (MemberNames.elm:38-40); prune rewrites reverseMapping types with `closeType`
   (Prune.elm:~355-370) [verified], so post-prune stored type != hashed type.
5. **GlobalOptimize `_caf` specs** (`wrapTopLevelCallables`, GlobalOptimize.elm:426-537): a define
   whose expression computes its function value is moved into a new spec numbered from `nextId`,
   global `name ++ "_caf"` (628), symbol = owner symbol with `_caf` before `_$_`
   (`cafSymbols`/`insertCafTag`, StableNames.elm:121-132, 612-614). **Every reference to the
   original in any node is redirected to the CAF** (`redirect`/`toCaf`, 479-521). No filing key:
   `mapping`, `countByGlobal`, `callEdges` not extended (438-440) [verified]. Wrapper closures take
   lambda ids from a walk-wide counter `lambdaCounter` starting at `nextLambdaIndex` (89-129) [verified];
   uids do not reach stable names.
6. **CafHoist specs** (runs by default in data-only mode): global `eco/hoisted CafHoist.hoist_<ordinal>`
   with a whole-graph ordinal in SpecId order (CafHoist.elm:296-318); symbol
   `<ownerSym>_hoist_<k>`, owner = the referencing spec with the least symbol, k = order of first
   reference in the owner's body (`hoistSymbols`, 343-456). One hoist can be shared by many specs
   (deduped), so its symbol depends on the set of referencers [verified]. No filing key (246-247).
7. **AbiCloning**: creates no specs (no registry writes; reads `reverseMapping` only,
   AbiCloning.elm:721, 806, 820, 846) [verified]. But its stamps pick targets by run order:
   the representative of a layout group is "the first instance of a group in node order"
   (AbiCloning.elm:35-37) and a kernel site is stamped with the forwarder spec of **smallest SpecId**
   (`postSettleKernel`, 3214-3238; `kernelForwarders`, 989-994) [verified]. These SpecIds/LambdaIds
   are emitted as symbols in callers (`fastRefBaseName`, Expr.elm:345-351). Equivalent targets with
   different symbols -> the caller's text depends on SpecId order [inferred: equivalence is by
   construction, but the chosen symbol differs].
8. **Kernel forwarders** themselves are ordinary specs (a define whose closure only calls a kernel,
   "what global optimization makes of a definition that is a kernel function", AbiCloning.elm:989-991)
   [verified docstring]; several may exist per kernel at one layout.
9. **Dead mapping entries**: merged-away SpecIds still appear in `mapping` until it is emptied at
   raw-graph assembly [verified from 1 + 4575].
10. Arity raising (`InlineSimplify.elm:753`) and CSE append nodes but are off by default
    (inline.arityRaise=False, cse.enabled=False) [verified config; node minting inferred].

### (d) Lambdas

- Emitted symbol: `<ownerSym>_lambda_<k>` (`lambdaSymbol`, StableNames.elm:691-693). Owner = the spec
  whose **final** node (after all post-mono passes, at codegen) holds the closure; k = ordinal among
  the owner's `MonoClosure`s in `Traverse.foldExprAccFirst` order, which is **post-order**
  (`f (foldChildren f acc expr) expr`, Traverse.elm:800-802), so a define's own top-level closure is
  last and counted (StableNames.elm:716-733, 736-788) [verified]. Built once at codegen start
  (Backend.elm:164-171) [verified].
- Inlined copies: the inliner re-mints uids, and the copy is owned by the spec it lands in
  (NAME_001 clause 3, invariants.csv:969; StableNames.elm:718-720) [verified docs]. GO wrapper
  closures and CAF-moved closures are owned by their final holder (CAF spec) [verified docs].
  A uid found under two owners keeps the min symbol, counted in `dupOwners` (750-758) [verified].
  A closure whose owner has no stable symbol keeps `<home>_lambda_<uid>` (700-702, 1308-1315).
- **Sibling ordinal shift: yes.** k is positional over the whole final body, so adding, removing or
  inlining a closure earlier in post-order shifts every later closure's k in that owner, including
  the top-level closure's ordinal (which is not emitted, LSS_036) [verified from the fold]. Stamps
  in **other** nodes that name a shifted lambda (fast evaluator without spec, `CallbackLambda` in
  list templates) change text even though those nodes did not change [inferred].
- Where documented:
  - design_docs/incremental-builds/stable-ids/stable-names-design.md:618, R6 "(iv) inlining changes a
    caller's lambda ordinals (the caller changed anyway)" and "(i) a holder edit shifts its own
    unchanged escaping lambdas' ordinals, and through them importers' keys" [verified].
  - design_docs/incremental-builds/03-identity-and-stability.md:233-236 (residual cost; per-binding
    path or content hash as alternatives) [verified].
  - plans/incremental-front-end-01-stable-names.md:98 and step **N9** (line 123): the source-lambda
    holder ordinal (pre-order, `FreeLocals.lambdaHolders`) shifts when a lambda is added, which
    renames instances via member tokens in spec hashes ("adds 6 specs and removes 3") [verified].
    Note N9 is about the *source-lambda* ordinal inside spec-symbol hashes; R6(iv) is about the
    *emitted* `_lambda_<k>` ordinal. Two different shifts [verified].
- **MonoKeys (names.monoKeys, off by default)** is an experiment that changes nothing emitted
  (MonoKeys.elm:8-14) [verified]. K2 = filing key (above). **K3 = item-relative lambda ordinals**:
  a LambdaId is written as the ordinal of its first mention in a **pre-order** walk of the item's
  node at item end, qualified by the item's filing key; a re-translated spec is re-walked
  (MonoKeys.elm:31-35; `rlambda`, 1048-1061). A call site naming a lambda not defined in this item
  is a fallback (`rlambdaRef`, 1064-1074) [verified]. K4 = member keys. The record hash (part 4)
  writes SpecIds by filing key, type-variable ids and `$ka<n>` by first-occurrence ordinal
  (MonoKeys.elm:49-59) [verified].
- So the two lambda identities differ in **three** ways [verified each]: (1) node: item-end node
  vs final post-optimizer node (adds inlined copies, GO wrappers, CAF moves, removes beta-reduced
  closures); (2) owner: filing-key item vs final owner symbol (CAF/hoist specs own moved closures);
  (3) traversal: K3 pre-order first mention vs codegen post-order `foldExprAccFirst`.
  K3 also has no form for cross-item lambda references (fallback), which codegen needs for stamps.
