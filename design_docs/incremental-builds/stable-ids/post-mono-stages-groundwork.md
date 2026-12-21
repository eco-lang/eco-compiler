# Groundwork for part 05 step M3: stages, summaries, rebuilding, identities

Read-only research, 2026-12-21. Paths are relative to `/work/compiler/src/Compiler/` unless they
start with `/` or `Builder/`. Tags: **[V]** means verified in the code at the cited lines (by me or
by one of four read-only sub-investigations whose notes are in
`/tmp/stable-ids/research2/stages/{A-mono,B-globalopt,C-repr-inline,D-codegen-ids}.md`; I
spot-checked their load-bearing claims: inliner snapshot, AbiCloning representative, the settle
nesting, ctor-shape first-seen collection, `buildContext`, constant-thunk emission). **[I]** means
inferred. "Plan" is `plans/incremental-front-end-05-skip-global-phase.md`. "Doc 10" is
`design_docs/incremental-builds/10-thin-link-design.md`. Review findings are written R3-F1
(review 3 F1), R2-R5 (review 2 R5), R1-C1 (review 1 C1), etc.

Abbreviations: MM = `Monomorphize/Solver/Monomorphize.elm`, EN = `Solver/Engine.elm`,
TR = `Solver/Translate.elm`, PR = `Monomorphize/Prune.elm`, GO = `MonoOpt/GlobalOptimize.elm`,
AC = `MonoOpt/AbiCloning.elm`, IS = `MonoOpt/InlineSimplify.elm`, EW = `MonoOpt/EraseWrappers.elm`,
BE = `GenerateMlir/Backend.elm`, SN = `IR/Mono/StableNames.elm`.

---

## 0. Summary of recommendations

1. **Stage list (Q1).** 38 steps run between the end of the work loop and the first node's MLIR,
   with default config. 13 of them are whole-program *decisions*; the rest are per-node rewrites
   or checks. No step reads another spec's node *as rewritten by the same step*. Every cross-spec
   order dependence is an id drawn from a counter or a "first in SpecId order" choice. Doc 10
   covers 6 of the 13 decisions. Its §3.1 premise, that settled rows reach output only through
   AbiCloning's `matchSpec`, is out of date: under `names.stable`, settled rows decide merge
   classes and spec symbols.
2. **Summaries (Q2).** Per-stage summaries that carry "every key the next stage reads" amount
   to the node's skeleton, as R3-F1 says. They are also unnecessary. With no stored nodes a spec
   can never resume at stage k anyway: any change rebuilds it from translation. So per stage, only
   two things need storing, and only at the **13 whole-program decision points**:
   - the spec's **contribution** to that decision;
   - the keys whose verdicts it **consults**. For most decisions this is the same list as the
     contribution.

   Dirtiness is **one bit per spec**, from one combined input-slice hash, folded stage by stage.
   The key set for most decisions can be taken **at item end**, closed over (i) the item-end key
   sets of the bodies the spec copies and (ii) specs named by verdicts. The exceptions take their
   keys from their own contribution lists:
   - CafHoist content hashes;
   - post-inline call sites for sret, psplit and hashed workers;
   - foreign lambda final ordinals.

   Summaries are large up to and including AbiCloning (types, meets, closures). After it they are
   small (code-generation table rows). Recommendation: **"one combined slice per spec, rerun all
   stages on change", with per-decision contribution records**. Not per-stage key summaries.
3. **Rebuilding (Q3).** Store, per item, the **values** of the mutable run-wide state it read, in
   read order: taint bits, its own stored type and widened key, `lambdaQualified` and `firstMint`
   entries, call-memo hits. This is not the program inputs, which the graph holds. Add a
   **frozen translation mode**: reads are served from the snapshot and from the end-of-walk tables
   (key → id), writes are checked against the effect log instead of applied, and fresh ids are
   item-local. Then any record-hit item can be re-translated alone, after the solves, with no
   second walk and no prediction of the needed set (R3-F5). Precondition: the six output-visible
   counters stop leaking into nodes, or are remapped by key.
4. **Identities (Q4).**
   - **Specs: unify on the filing key.** It is order-free and fixed at creation; today's symbol
     is not, because it moves with joins, settles and merges. Emitted names change once. Merge
     classes elect their least filing key. `_caf` keeps owner + `_caf`. Hoists should be named by
     content hash, not by their least-symbol referrer.
   - **Lambdas: one structural identity**: (origin item's filing key, item-end ordinal) plus a
     **copy path** for inliner copies, plus a fixed tag for the closures passes add. Emit it.
     Option 1 (keep two and map) needs the same structural identity internally anyway (summaries
     must name another spec's lambda), so it saves nothing but the rename.
   - Neither option removes the **sibling shift**. That needs part 01 N9's finer source-lambda
     ordinal, and the same treatment for item-end ordinals.
5. **Open (Q5).** 16 items, listed in §5, each with a proposal or an experiment that decides it.
   The ones that decide the route:
   - the stable taint key (R3-F2);
   - generic-bucket dirty units (R3-F3);
   - summary size against node size (R3-F1);
   - nine order-dependent elections, which are sound under replay but destroy locality when
     SpecId order shifts.

---

## 1. Q1: the stages, in execution order (default `Config.default`, `Config.elm:791-857`)

Call chain [V]: `Builder/Generate.elm:1005-1072` (`monoPipelineFrom`) → `MonoSolver.monomorphizeWithKeys`
(MM:135-245) → `validateStageArityLimit` → `checkDynamic`, `checkPortTypes` → `checkLayout`
(`mono.validate`, off) → `runRepresentationPhase` (`Steps.representation`, Steps.elm:413-722) →
`runInlineSimplifyPhase` (Generate.elm:1119-1142: `Steps.inline`, `Steps.knownCtorCase`,
`Steps.prune`) → `runGlobalOptPhase` (Generate.elm:1668-1689: `globalOptCore`, `cse`, `dedupe`,
`hoist`) → `validateStageArityLimit` again, `checkClosureStaging` (validate only) →
`writeMonoMlirStreaming*` (Generate.elm:2187-2256) → `BE.buildContext` (BE:101-181) → per-node
generation in SpecId order, then the trailer (type table) (BE:248-310) [V].

**Off by default** [V, Config.elm:804-830, 1031-1042]:
- the pre-mono inliner;
- `arityRaise`;
- CSE `General` (`cse.enabled`), CafDedupe, full CafHoist (`hoist.enabled`);
- borrow inference;
- `mono.validate`, `repr.validate` (so `checkLayout`, `checkPruned` and `checkClosureStaging` are
  no-ops);
- the ctor census, `names.monoKeys`, `typeDescs`;
- the spec budget (`maxSpecsPerGlobal = 0`), so widened keys never arise.

**On**: every representation pass, the post-mono inliner, KnownCtorCase, `pruneDead`, CSE
`HashOnly` (`hashMerge`), CafHoist **data-only** (`hoist.constData`), bytes fusion, constant
thunks level 2, sret, psplit, hashed workers, list templates and stable names.

Columns: **Reads** (node / tables); **Writes** (nodes, others' nodes, mints, tables); **Per-node
form** (node + which whole-program facts; "D" marks a whole-program *decision*); **Ids** (shared
counters and a deterministic replacement); **Doc 10** (covered? still matches?).

### 1.1 Monomorphization tail (inside `monomorphizeWithKeys`, MM:187-220)

| # | Stage | Reads | Writes | Per-node form | Ids | Doc 10 |
|---|---|---|---|---|---|---|
| T0 | drain's final flush rounds (MM:3763-3819) | worklist, dirty list | re-translates dirty specs, overwrites their node (MM:3854, 4414); bodiless nodes keep theirs (MM:3934-3945) | — (it is the loop) | all six counters (§3) | 04 §1 |
| T1 | `settleVarCtorRows` (MM:478-707) | every live ctor/box **registry row**, `flexCtorSpecs` | registry rows only (`LVar → LSet`) | **D** per row: cell aggregate per ctor **bare name** (MM:471-472, 549), commutative | none | §3.3: covered. Its fix "key by global, not name" is **not implemented** [V] |
| T2 | `settleCtorRows` (MM:378-432) | all live ctor rows, **ascending SpecId** | registry rows with ⊤ | **D** per row, from a **non-commutative fold in SpecId order** (`enrichAnnotations`, Mono.elm:1944-2060) | none | §3.3: covered; "order-free heal" **not implemented** [V] |
| T3, T5 | `settleVarSuccessors` ×2 (MM:1184-1433) | live rows in SpecId order, member table, `nodeOf`, declared arity | registry rows; **mints `KeyPap` member ids** (`papMemberIdFor`, EN:2735-2747) | **D**-free: per row, given member keys and callee kind/arity | **member-id counter**. Replacement: the member is its key (N6 K4) | §3.3 "row-local": matches, but it mints members |
| T4 | `settleVarLambda` (MM:729-901) | `lambdaHomesOf s.nodes`: **every translated node, dead ones included** (runs before merge and prune) | registry rows | **D**: per member `{arity, cells}`, commutative over all closures | none | §3.2 `homes`: matches. Not noted there: dead nodes contribute |
| T6 | `mergeConvergedSpecs` (MM:272-360) | post-settle registry rows, `eqKeySpec` | other specs' nodes: refs redirected to the kept id; merged node/row := `Nothing` | per node: `ref r ↦ rep(r)`, rep = **min SpecId** of its (global, settled type) class | none | not covered |
| T7 | `assembleRawGraph` (MM:4526-4597) | all nodes, registry, member table | `callEdges`, `specHasEffects`, `specValueUsed`, `lssMemberOrigins`, `lssBlockedMembers = muTied`; empties `registry.mapping` (filing keys lost) (MM:4575) | per node (edges) or commutative | none | — |
| T8 | `Prune.pruneUnreachableSpecs` (PR:263-407, called from MM:4718) | callEdges; end-of-loop **taint** `superTable` keyed by **MVarId** (MM:4719-4723); live nodes | closes number vars to `MInt` in nodes and rows; dead slots `Nothing` (no renumbering); **`ctorShapes`** from every `MCustom` in live nodes, **first-seen per layout key, nodes in SpecId order** (Analysis.elm:70-88, 327-358) | close: per node + taint of its vars. Liveness: **D**. ctorShapes: **D** (union, with an order-dependent representative) | none | §3.5: "Prune close linkable exactly": matches |
| T9 | `MemberNames.nameSpecs` → `SN.assignSpecSymbols` (MM:204-217) | **raw (pre-prune) post-settle, post-merge** rows; member table; `lambdaHolders` | `registry.symbols`, `lssMemberHashes` | per spec: hash(global, settled type) + **rank in clash group** (**D**: set of same-hash live specs) (SN:511-557) | none (a member cycle is written `^`, entered in id order: MemberNames.elm:239-240) | not covered (predates stable names) |

### 1.2 Checks and representation

| # | Stage | Reads | Writes | Per-node form | Ids | Doc 10 |
|---|---|---|---|---|---|---|
| T10 | `ValidateLimits.check` (always) | each closure's params+captures | nothing (error) | node only | none | — |
| T11 | `DynamicTypes.run` (always) | `Dynamic.from/witnessFor` calls; `ctorShapes` values (type-env functions) | **rewrites `printType` in nodes** (DynamicTypes.elm:57, 113-133) | node (+ type env) | none | — |
| T12 | `PortTypes.check` (always) | `graph.ports`, flags type, ctorShapes; no bodies | nothing | graph-level | none | — |
| T13 | `KernelVisible.compute` on the **pre-erasure** graph (Steps.elm:492) | per node: kernel-call arg/result types, kernel values, refs to **kernel-alias specs** (KernelVisible.elm:330-338); flags spec type; kernel-owned ctorShapes keys | nothing (set) | **D**: closure over ∪ per-spec roots; per spec: roots + "am I alias of h.n" | none | not covered |
| T14 | `RepresentationMeets.collect`, pre-erasure (Steps.elm:499) | per node: value-flow sites; **callee node types** (RepresentationMeets.elm:368-376) | nothing (meet list) | contribution per spec = its meets (callee types resolved) | none | not covered |
| T15 | `EraseWrappers.plan` (EW:785-997) | dom(ctorShapes), kv ctors, meets (`consistentWith` fixpoint, EW:498-559), cycle check | the erasable set; erased `ctorShapes` | **D** (fixpoint over meets) | none | not covered |
| T16 | `NullableMaybe.choose` (NullableMaybe.elm:408-523) | erased ctorShapes, `kvErased` (carried), `meetsErased` (carried) | `repr.nullable` | **D** | none | not covered |
| T17 | `Representation.run` (Representation.elm:25-66) | node; erasable; `ctorSpecs` (callee is an erased MonoCtor) | node types erased, ctor calls unwrapped, unbox steps dropped, Debug `printType`; **an erased ctor spec becomes an identity closure**; nullable decision-tree rewrite; **every registry key type erased** (EW:1177-1195) | per node: f(node, erasable, ctorSpecs ∩ refs, nullable) | **`nextLambdaIndex`**, one per erased ctor spec in SpecId order (EW:1063-1114). Replacement: (ctor spec identity, tag `id`) | — |
| T18 | `KernelVisible.compute` again on the **erased** graph, then `TaggedUnions.choose` (Steps.elm:703-712, 444-450) | post-erasure kv roots, carried meets, nullable, erased ctorShapes | `repr.tagged` only; no node | **D**; per-spec post-erasure roots depend on the erasable set | none | not covered |

### 1.3 Inlining

| # | Stage | Reads | Writes | Per-node form | Ids | Doc 10 |
|---|---|---|---|---|---|---|
| T19 | `FloatMinMax.rewrite` (FloatMinMax.elm:37-126) | node, own registry key | own body | node | none | — |
| T20 | `InlineSimplify.optimize` (IS:909-1028) | **snapshot taken before any round** (IS:51-54, 2718-2878): candidates (`MonoDefine`, not in a cyclic SCC of the **`callEdges` table**, cost ≤ 10, or whitelisted, or HOF ≤ 25; not blacklisted), `specArities` (alias chains ≤ 4), loopifiables; callee **post-representation** bodies | own body only (inline, beta, loopify, merge, DCE), up to 4 rounds, transitive within a round from snapshot bodies (IS:3147-3148); graph: `callEdges`, `specHasEffects`, `specValueUsed`, `listCallbacks` emptied | per node: f(node, snapshot bodies of the transitive candidate callees, candidacy/arity/loopify facts of referenced specs). **No dependence on callees already simplified in this walk** [V]. **No call counts** [V] | **`varCounter`** (`mono_inline_N`, never reset, IS:2853, 2884-2888); **`lambdaCounter`** (re-mints every closure in a copy, IS:2894-2898, 2950-2954). Replacement: per-node `varCounter`; lambda = (landing spec, copy path) | §4.1 does not cover the inliner (the "Interface" row is for thunks) |
| T21 | `KnownCtorCase.run` (KnownCtorCase.elm:95-140) | node; table SpecId → {ctor name, arity} | own body; re-derives `callEdges` | node + ctor facts of refs | none | — |
| T22 | `Prune.pruneAfterInline` (PR:149-162) | edges of final bodies (`collectSpecEdges`) from main + flags | dead slots `Nothing`; `callEdges` := intra-SCC only; **ctorShapes kept**, not recomputed | **D** liveness | none | §4.1 "post-inline liveness: contract" (not adoptable: output must not change) |

### 1.4 GlobalOptimize (GO:202-246) and the rest of global optimization

| # | Stage | Reads | Writes | Per-node form | Ids | Doc 10 |
|---|---|---|---|---|---|---|
| T23 | `wrapTopLevelCallables` (GO:445-642) | node; own registry entry | own node wrapped (≤ 1 wrapper closure); a **computed function define X is split: new spec `X_caf` minted**; **every ref to X in every node redirected to `X_caf`** (GO:479-521); `cafSymbols` | per node: f(node, S), S = {specs whose own node is a computed function define}: a one-level own-node fact, not a fixpoint | **`lambdaCounter`**, **`registry.nextId`** (cafId), both in SpecId order. Replacement: wrapper = (spec, tag `w`); CAF id keyed by its owner | not covered |
| T24 | `Staging.regroup` (Staging.elm:46-125) | node | own types | node | none | §4.1 staging: contract (not needed: per node) |
| T25 | `LetGroup.orderGroupCaptures` | node | own captures order | node | none | — |
| T26 | `AbiCloning.abiCloningPass` (AC:743-869) | **graph3 for all reads** (`specNodes`, AC:845): instance index of every closure by member, layout groups, `unanimous`, `fpUnanimous`, `charFree`; `specsByGlobal` from post-erasure `reverseMapping`; kernel forwarders; member origins; kind ids from `lssMemberHashes` | **no cloning, no new specs or lambdas** [V]; stamps `CallInfo` (`fastEvaluator` = rep lambda uid, `fastEvaluatorSpec`, `captureAbi`, kind); **`PsStamp` rewrites a callee to an existing spec** (AC:2209-2215); `listCallbacks` | **D** (one aggregate, not a fixpoint). Per node: stamp(node, verdicts of the members at its singleton sites, `matchSpec` targets, forwarder table) | `nextKind` only for members without a stable hash. Order-dependent: **rep = first instance in SpecId order** (AC:35-37); **min-SpecId forwarder** (AC:3223-3243); Pap sentinel `-specId-1`; fingerprints render **raw SpecIds and uids** (AC:3685-3712, 3910) | §4.2 TL2a: shape matches (graph3, one-shot join); "local-first representative" and E-only summaries are **not** today's code |
| T27 | `MemberArity.memberArities` + `clearLssTables` (MemberArity.elm:51-247; Mono.elm:3498-3518) | all closures' param counts per member; origin globals' specs | arity table; empties LSS tables, `registry.mapping`, `countByGlobal` | **D** (union, not a fixpoint) | none | not covered |
| T28 | `annotateCallStaging` (GO:658-1653) | node; per referenced global its **own node's** kind, root arity, body stage shape (graph4, not mutated during the walk); member arities | own `CallInfo`s | node + callee shape facts (one level) + arities | none | §4.1 "CallInfo inputs: published": matches |
| T29 | `Cse.run` HashOnly (Cse.elm:262-292) | node | own body (`let mono_cse_N`) | node | **`mono_cse_N`, one counter for the whole graph**. Replacement: per body | — |
| T30 | `CafHoist.run` data-only (CafHoist.elm:250-455) | node; ctorSpecs, bytesSpecs; global dedupe table | **mints `hoist_*` specs**; later equal data reuses the first minter's spec; symbol `<least-symbol referrer>_hoist_<k>` | **D** (sharing and naming over all referrers); per node the replaced subtrees are node + ref facts | **`registry.nextId`**, mint order, **global budget 8192**. Replacement: content-hash id, content-derived symbol | not covered (data-only mode postdates doc 10) |
| T31 | `checkStageArity` again (Generate.elm:1059-1063) | final nodes | nothing | node | none | — |

### 1.5 Code-generation entry (`BE.buildContext`, BE:101-181) [V]

| # | Table | Reads | Effect on node N's MLIR | Per-node form | Ids | Doc 10 |
|---|---|---|---|---|---|---|
| T32 | `signatures`, `ctorBySpec`, `nullConsBySpec`, `constCtorBySpec` | each node alone | callers read the callee's rows | own-node facts | none | §4.1: interface, matches |
| T33 | `sretPromoted` (BE:618-863) | define/tail nodes, ctorShapes; **let-sites of direct calls in every node**; with `sretFresh`, a capped fixpoint over leaf callees | N's worker and shim; callers' multi-result calls | **D** (fixpoint, from callers) | none | §4.3 TL2b: matches in substance; per spec there are no "imported/exported" units, so the OR is over all specs |
| T34 | `psplitPromoted` (BE:1081-1111, ≤ 5 passes) | all nodes, sret table; call sites | N's worker; callers' split calls; tail loops | **D** (capped fixpoint, both directions) | none | §4.4 TL2c: matches (cap 4 = 5 passes) |
| T35 | `arity0BySpec`: ConstThunks + constCtor + nullCons + nullWord (BE:126-151) | nullary nodes, alias chains, other nullary verdicts; `repr.nullable` | **a reference to an admitted thunk B emits B's final body in N** (Expr.elm:739-777, 846), transitively | N + final bodies of the transitively referenced admitted thunks | none | §4.1 "interface, cut off by hash": matches |
| T36 | `StableNames.checkUnique` | symbols | crash on a clash | — | — | — |
| T37 | `inlineBodies` = `IS.buildBodyLookup` of the **final** graph (BE:163) | non-recursive non-case defines | **bytes-fusion encoder compiles another spec's final body into N** (Reify.elm:913; Expr.elm:3478) | N + final bodies of mapped functions | none | §4.1 "down-body": matches |
| T38 | `lambdaSymbols` (SN:736-788) | every final node, owner symbols | every closure, stamp and callback in N is spelled `<ownerSym>_lambda_<k>`, k post-order in the owner's **final** body | own closures: N's final body. **Foreign** (AbiCloning rep in another spec, `CallbackLambda`, re-emitted fusion closures): the other owner's final body | ordinal per owner | not covered |
| T39 | `hashedPromoted` (`HashedSpine.promote`) | `Hash.hashed` call sites in every node; spine leaves; sret/psplit members excluded | N's `$hashed` worker; callers' calls | **D** demand from callers; **first template reached wins** (HashedSpine.elm:476-477) | none | not covered |
| T40 | `listTemplates` (`ListTemplate.derive`) | registry global (elm/core `List.*`), `listCallbacks`, helper bodies **2 levels down** (ListTemplate.elm:401-437) | the template spec is one `eco.list.*` op naming a callback lambda or spec of **another node** | N + AbiCloning verdict + helper bodies | none | §5.5 "list-template phase 2: contract" (the C++ part); the Elm part is not covered |
| T41 | `reprInfo` (nullable, tagged); ctor census (off) | graph tables | layouts and null forms | verdicts per type | none | — |
| (trailer) | type table, kernel declarations | registration order | type keys = hash of layout key; walk order matters **only on a hash collision** (probe) | — | — | — |

**Counting.** The 13 whole-program decisions are:
- T1-T4: settles;
- T6: merge rep;
- T8: liveness, taint close and ctor shapes;
- T9: clash ranks;
- T13-T18: kernel visibility, meets, erasure, nullable, tagged (one family);
- T22: post-inline liveness;
- T26-T27: AbiCloning and member arities;
- T30: hoist sharing;
- T33-T35: sret, psplit, thunks;
- T39: hashed;
- the inliner's recursion SCC over `callEdges` (inside T20).

Doc 10 treats the settles, the taint close, AbiCloning, sret and psplit (and, as interface
facts, thunks, fusion and staging). It does not treat the representation family, merge, naming,
the inliner, CAF wrap, CafHoist, hashed or list templates.

**Where doc 10 disagrees with today's code** [V, unless marked]:
1. §3.1 "settled rows reach generated code at exactly one place (`matchSpec`)". Under
   `names.stable`, T9 hashes the **settled** raw rows into every spec symbol, and T6 merges by
   settled type. Settled rows therefore reach every emitted reference to a settled spec. X7c's "0
   functions differ" compared text with digit runs in symbols normalized (exp-x7c:80-86), so it
   predates and masks this.
2. §3.3's two "deliberate changes" (cells by global; order-free heal) are not in the code.
3. §3.5's line refs moved. The taint is now read at `Store.elm:2577-2595`, `TR:5323-5327`,
   `LssInfer.elm:1940` (signature inference) and `MM:4365` (completion-join licence). The
   inference read is new and makes signature content taint-dependent.
4. §4.2 assumes per-unit indexes for escaping members E and a local-first representative. Today
   the rep is the first instance in SpecId order over the whole program, and fingerprints contain
   raw SpecIds and uids. Part 05 has no ownership, so E does not apply: contributions are needed
   from **every** closure.
5. Doc 10's contract alternatives (`letPos(exposed) = true`, post-inline liveness by contract,
   staging contract) all change output. Part 05's gate is "must not change the bundle", so only
   doc 10's exact solves are usable.

---

## 2. Q2: does the chain close without the node?

### 2.1 What actually has to be stored

Two observations from the code reshape R3-F1's question.

- **No stage reads another spec's node as rewritten by the same stage** [V: AC:845, GO:664-668,
  IS snapshot, EW per-node]. Every per-node rewrite T10-T41 is a deterministic function of (the
  node as the previous stage left it, the verdicts of earlier decisions on the keys the node
  touches, and down facts of referenced specs) [I from §1, modulo the counters]. So **if a
  spec's inputs to every decision up to stage k are unchanged, its node at stage k is unchanged**,
  and so are its contributions to decision k. No intermediate node or key list is needed to
  *know* that.
- **With no stored nodes, a stage-k-dirty spec cannot resume at stage k.** It has no stage-(k−1)
  node, so it is rebuilt from translation through all stages, whatever k is. Per-stage summaries
  therefore buy nothing for the *rebuild*. They are needed only for two things:
  - (a) to feed the whole-program decisions with the contributions of unchanged specs;
  - (b) to hash the inputs the decisions give back.

So per spec, per decision point d, store **Contrib_d(A)** and **Consult_d(A)**, the keys whose
d-verdicts A reads. Between decision points nothing is stored.

### 2.2 What each decision point needs (closure table)

"Item-end OK" means the keys can be over-approximated from A's item-end key set
**K₀(A)**, closed as in §2.3, so they need not be stored per stage.

| Decision | Contrib_d(A): what A gives to the solve | Consult_d(A): keys whose verdicts A reads | Item-end OK? |
|---|---|---|---|
| Settles T1-T5 | flex marks (already in the effect log); **lambda homes** `{member: arity, cells}` of A's closures (T4, dead specs too); the registry rows come from replay, not from the node | members in A's stored row; the settled row of every referenced spec (it feeds that spec's symbol) | yes |
| Merge T6, naming T9 | nothing node-derived; rows only | class rep and symbol of A and of every referenced spec | yes |
| Prune T8 | refs (edges), residual vars, every `MCustom` mentioned (with annotations, because the first-seen representative carries them), `specHasEffects`, ports | taint verdict per residual var (**stable key needed**, R3-F2); liveness of A; ctor shape per layout key | yes |
| Representation T13-T18 | kv roots (pre-erasure), "am I a kernel alias of h.n", meets (callee types resolved), post-erasure kv roots (for T18) | erasable, nullable, tagged, kv membership for every layout key A mentions **pre-erasure**; "is ctor spec erased" for referenced ctor specs | yes: **this is the W counterexample, closed**, because K₀ is pre-erasure |
| Inliner T20 | as a callee: candidate status, cost, `exactOnly`, arity, loopifiability, **post-representation body hash**; refs (for the recursion SCC) | the same facts for every spec in A's transitive candidate closure C(A); the SCC verdict | yes (C(A) from stored candidate bits and item-end refs) |
| Post-inline liveness T22 | refs of A's final body | liveness | approx: ⊆ refs(A) ∪ refs(C(A)) ∪ CAF/PsStamp targets |
| CAF wrap T23 | own fact: "computed function define" | that fact for referenced specs | yes |
| AbiCloning, MemberArity T26-T27 | **one instance per closure in A's graph3 body**: (member, layout key, capture layout, param count, fingerprint hash *in stable form*, top-level?, stable closure identity); forwarder status; `listCallbacks` row | verdicts for members at singleton-head sites; `matchSpec` targets for origin globals; forwarder per kernel layout; member arities | yes for members (⊆ members in types of A ∪ C(A)); targets are *verdict-named specs*, closed in §2.3 |
| Call staging T28 | own shape facts (kind, root arity, body stage arities) | same for referenced specs | yes |
| CafHoist T30 | **content hashes** of A's const-data candidates | hoist identity per hash | **no**: the hashes exist only post-GlobalOpt. Use Contrib as Consult |
| sret, psplit, hashed T33-T35, T39 | let-sites of direct calls to eligible callees; psplit clauses and justifications (doc 10 §4.4); `Hash.hashed` seeds | rows of A and of every direct callee | callee set approx yes; the sites are contributions |
| Thunks, fusion, list templates T35, T37, T40 | own: admitted? + final body; final body as a map function; template info | the **full slice** of each body-copied spec B (final body) | yes (edges are item-end refs closed over aliases) |
| Lambda names T38 | **map: stable closure id → final emitted name**, at least for closures that are AbiCloning reps or callbacks | that entry for each foreign lambda A's stamps name | **no**: the rep is a verdict, so its entry is read via Consult_T26 |

### 2.3 The combined input slice, and whether it is finite

Define:
- **K₀(A)**: from A's translation record (part 01 N6 already lists references at item end). It
  contains:
  - layout keys of every type mentioned, pre-erasure, with residual vars in stable form;
  - members in types and on closures;
  - referenced specs by filing key.
- **C(A)**: the inline closure. Start from refs(A). Add each candidate callee B (bit stored in
  B's T20 record), then refs(B), and repeat. The inliner bounds the depth by rounds (4) and
  `maxPerFunction` (1000) [V, IS:3029-3061, 5180]. As an over-approximation, take the closure
  over candidate edges to a fixpoint. Recursion is excluded, so it terminates.
- **N(A)**: specs named by verdicts on keys in K₀(A) ∪ K₀(C(A)), closed under the same rule:
  `matchSpec` and `PsStamp` targets, forwarders, AbiCloning reps' owners, `_caf` of a referenced
  split define.
- **Copy(A)**: specs whose *final* body is copied into A: admitted thunks (transitively),
  bytes-fusion map bodies, list-template helpers (depth 2).

Then:

> **Slice(A)** = H( stamp, record(A) [the kept member's record for a merge class];
>   for d in decision order: H(verdict_d(k) for k in Consult_d(A));
>   for B in C(A): H(record(B), representation verdicts on K₀(B));
>   for B in Copy(A): Slice(B) )

Consult_d(A) is K₀(A) ∪ K₀(C(A)) ∪ N(A) restricted to d's key kinds, except where Contrib_d(A) is
the key list (T30, T33-T35, T38).

- **Finite:** yes [I]. Every set is a closure over finite stored edges. `Copy` edges between
  fusion bodies can form cycles, so hash their SCC as one unit.
- **Computable without A's node:** yes, given (i) A's translation record, (ii) A's stored
  Contrib_d for every d, (iii) the stored candidate bits and body hashes of C(A), and (iv) the
  solves recomputed every build from all specs' contributions.
- **Order of computation:** verdict d depends only on contributions to d, and Contrib_d(A)
  depends only on verdicts < d. So the slices and solves are computed in stage order. A spec
  whose partial slice changed at d is marked for rebuild. Its Contrib_{>d} must then come from
  its **rebuilt** node, so rebuilding is interleaved with the solves (§3 makes that possible).
- **Soundness of each awkward case:**
  - **Wrapper erasure:** W ∈ K₀(A), so A's slice reads `erasable(W)`.
  - **Inlining:** the copied body is the callee's post-representation snapshot, not its
    optimized body [V]. So record(B) plus B's representation verdicts suffice, with no
    dependency on B's own inlining.
  - **AbiCloning groups:** a member's verdict includes rep identity, unanimity and fingerprint
    agreement over all instances. A new instance anywhere changes the verdict, and every
    consulting spec sees it.
  - **sret and psplit fixpoints:** the verdict per spec is part of Consult for A and its callees.
  - **Constant thunks:** via Copy.
  - **Lambda naming over final bodies:** own names come with A's rebuild. Foreign names come
    via the rep owner's name map entry, consulted.
  - **Merge:** the kept member is chosen by min SpecId, which replay reproduces.
  - **Dead specs** contribute lambda homes to T4: they have records and are in the walk.

### 2.4 Size, honestly

What the union of Contrib_d holds per spec [I from §2.2; no measurement exists]:
- **types**: each distinct `MCustom` once; each meet once per distinct pair; kv roots;
- **closures**: two records each (home, AbiCloning instance) plus a name-map entry;
- **direct call sites**: refs, sret let-sites, psplit justifications, `Hash.hashed` seeds;
- **interface facts**: about 10 small fields (candidate, cost, arity, kind, shape, CAF, thunk,
  sret/psplit/hashed rows, symbol, body hash).

It **excludes**:
- literals, local variables and let structure;
- patterns, decision trees and paths;
- the expression tree itself, apart from closures and call sites.

Known magnitudes:
- 54,206 specs; 76,405 members (part 01 N6);
- homes: 31,751 members, about 0.5 MB (doc 10 §3.2);
- ctor rows: about 11k;
- psplit candidates: about 950.

Unknown: the number of closures, meets and direct call sites. M5 (or an M0 census) must count
them.

The stages where Contrib is **essentially the skeleton** are T13-T18 (every type at every
value-flow boundary) and T26 (every closure, with its layout and fingerprint). From T28 on,
contributions are small:
- shape facts;
- CafHoist hashes (only for candidates ≥ 3 nodes);
- sret/psplit/hashed sites (only direct calls to eligible callees);
- name-map entries (only for reps and callbacks if restricted).

So **yes, summaries become small after AbiCloning and MemberArity**. The plan's "small records"
premise is false for the representation and AbiCloning decisions, and plausible for the rest.

### 2.5 Recommendation

Adopt the per-decision contribution records of §2.2 and the single combined slice of §2.3. The
rule: **rerun every post-mono stage for A iff Slice(A) changed**, plus the dirty-unit and
body-copy rules. Do not store per-stage key summaries. The hybrid exists because two
alternatives fail:
- the pure "item-end slice" cannot see contributions that exist only post-inline (CafHoist
  hashes, sret/psplit sites, foreign lambda names);
- pure per-stage summaries duplicate the skeleton for nothing, since no stage can resume.

The first twin (M5) should be the T1-T9 contributions (homes, refs, residual vars, customs),
then T26-T27, then the representation family, then the codegen rows. That is close to R2-R10's
order.

---

## 3. Q3: rebuilding nodes

### 3.1 What translating one item reads and writes

From `processItem` (MM:3852-4043) [V; full table in A-mono.md Part 2]. Per-item state (store,
memo, varEnv, multis, itemAux) is reset (EN:3294-3296). Run-wide state read or written:

- **registry**: stored type at pop (MM:3859); callee probes create or **join**;
- **taint** `superTable`, keyed by MVarId: read in residual read-back, `hasNumberVar`, kernel
  licences (also inside lazy signature inference, LssInfer.elm:1940), the completion-join
  licence (MM:4365); written by `harvestSuperTableExcept` (MM:3956);
- `lambdaQualified` → `demandQualified` (MM:3894, 4052-4072);
- `firstMint` (pins a re-translation's lambda members);
- `specWidenedKeys` (first creator);
- `families` and `familyCount`;
- `rootLamOf`;
- `lssSignatures`: lazy, first-writer, content depends on the taint at inference time;
- **call memo**: a hit skips the enqueue and join (TR:2718-2729);
- ports (list order), flex marks, `muTied`, `sources`;
- **six output-visible counters**: SpecIds, member ids, family numbers, MVarIds, LambdaIds,
  `$ka` names. `globalIds` is internal.

**End-of-loop state is not reconstructible without the original order** [V]:
- the counters;
- the left-biased, non-associative `unionAnno` joins (Mono.elm:2604-2606, 3041-3082);
- first-writer tables.

Effect-log replay must be sequential and keyed (the plan already says so).

### 3.2 Second walk vs per-item snapshot

**The plan's second walk** (re-replay and translate the needed items in place):
- costs a second replay, up to 25 % of the loop again (R3-F5.4);
- needs the needed set before it starts, which is known only after the solves and rebuilds of
  this build. That is circular whenever a rebuilt node's contributions change a verdict that
  makes another node needed. Then a third walk is needed, or a fixed-point loop of walks.

**Per-item environment snapshot (recommended).** What an isolated re-translation of item i
needs [V for the list, A-mono Part 2(a)]:

| Read | Value to store | Size |
|---|---|---|
| own stored type at pop, widened key | already the record's lookup key | 0 extra |
| `lambdaQualified` for members in the stored type | ids → (qrk, first spec) as keys | ∝ members in the type |
| `firstMint[(i, *)]` | only for a re-translated spec | small, rare (1 on the self-compile) |
| taint reads | **one bit per read, in read order** | ∝ the item's variables |
| call-memo probes | hit / miss per probe, in order | ∝ calls |
| registry probes | resolved by key in the end-of-walk mapping (**keep `registry.mapping`**, which T7 empties today) | 0 extra |
| members, families | resolved by key in the end-of-walk member table | 0 extra |
| signatures | memoised by walk 1 or replay (replay validation infers them in recorded order, plan "three rules") | 0 extra |

Total estimate [I]: dozens to a few hundred small entries per item, most of them one bit. Tens of
MB over 54k items at worst. It is mostly what the read set already lists, stored as values
instead of hashes. Program inputs (bodies, annotations, declarations) are not snapshotted: they
are in this build's graph, and a record hit says they are unchanged.

**A frozen translation mode is required.** `S` is threaded explicitly through the engine
accessors (frontend-cache-research §7.4 item 4), so this is feasible [I], but it touches every
writer:
- reads come from the snapshot (positional for taint and memo) and from the end-of-walk key → id
  tables;
- every write (enqueue, join, intern, harvest, mark flex, record port) is checked against the
  effect log instead of applied;
- fresh entities take **item-local** ids:
  - MVarIds as (item, ordinal), with prune's close fed from the snapshot's per-residual taint
    bit;
  - LambdaIds as (item, ordinal);
  - `$ka` per item.

**What this buys:**
- any record-hit item can be rebuilt alone, at any time after walk 1, including in the middle of
  the solves (§2.3);
- the needed set is discovered lazily, with no prediction (R3-F5.1);
- no second walk;
- no "walk 2 state equals walk 1" gate.

That gate is replaced by **isolated-rebuild equality**: in verify mode, rebuild every item alone
and compare its record hash with walk 1's.

**Precondition: the counters.** Node-visible ids minted by the item (fresh MVars, LambdaIds,
`$ka`) must be item-local or remapped. Ids of shared entities (SpecIds, members, families) must
be looked up by key. Part 01 N6 already writes all of them in stable form in record hashes, so
the hash side exists. The node side does not.

**Fallback:** if the frozen mode is too invasive (M1 decides it, by prototyping it on
`processItem` for leaf items first), use the second walk, with a check that no newly needed item
appears after it, and otherwise a further walk.

---

## 4. Q4: the two identities

### 4.1 Facts

**(a) Emitted spec symbol** [V, SN:85-92, 448-459, 488-567; MemberNames.elm:137-212]:
- the form is `<Mod>_<name>_$_<H>`;
- H = StableHash(global, spec-key form of the **settled, merged, pre-prune** raw stored type);
  in that form members are tokens of their key trees, with source lambdas by
  `holder#pre-order-ordinal`;
- a clash group gets `_<j>` by full key rendering;
- the inputs are known only after T1-T6, after the loop.

**(b) Filing key** [V, EN:3155-3195; Registry.elm:130-214; MonoKeys.elm:19-29]:
- (global, demanded type in spec-key form), or the widened type past the budget (off);
- known **at creation**;
- **not retained** by default: `registry.mapping` is emptied at T7 (MM:4575) and again in prune
  (PR:372-379). `recordFilingType` keeps it only under `names.monoKeys`.

**(c) Not in bijection** [V unless marked]:
1. **merged specs**: many filing keys, one symbol, kept body = min SpecId;
2. **joined specs**: one filing key, symbol of the joined type, which depends on the set of
   demands;
3. **settled rows**: the symbol moves (LVar → LSet) with no filing-key change;
4. **dead specs**: a filing key with no symbol;
5. **`_caf`**: no filing key; symbol = owner + `_caf`;
6. **hoists**: no filing key; symbol = least-symbol referrer + `_hoist_k`, so it changes with
   the referrer set;
7. **widened keys**: off by default;
8. **kernel forwarders**: ordinary specs, but AbiCloning names the min-SpecId one, so callers'
   text names a run-order choice;
9. **identity closures** of erased ctor specs: the spec keeps its key, but its node is replaced.

**(d) Lambdas** [V, SN:691-788; MonoKeys.elm:31-35, 1048-1074; NAME_001 clause 3]:
- emitted = (final owner symbol, **post-order** ordinal over the owner's **final** body);
- K3 = (item filing key, **pre-order first-mention** ordinal over the **item-end** node).

They differ in node, owner and traversal [V]:
- inliner copies are re-minted and owned by the landing spec;
- GO wrappers (≤ 1 per node), EW identity closures and closures moved into `_caf` exist only in
  the final graph;
- K3 has no form for a reference to another item's lambda (`rlambdaRef` fallback), which stamps
  need.

**Two different sibling shifts** [V, D-codegen-ids (d)]:
- **N9**: the source-lambda `holder#ordinal` inside member keys, and hence inside spec hashes
  and filing keys;
- **R6 (iv)/(i)** of stable-names-design: the emitted `_lambda_<k>`.

### 4.2 Options

**Option 1: keep two, with a mapping each build.**
- Specs:
  - keep filing key → SpecId (stop emptying `mapping`, or keep `recordFilingType` always on);
  - SpecId → symbol after T9;
  - merge remap;
  - `_caf` and hoist entries keyed by owner;
  - cost: one pass over 54k entries, computed at T9 and extended at T23 and T30 [I: tens of
    ms].
- Lambdas:
  - (item, K3) → item-end uid → (through T17, T20, T23) → final name via `lambdaSymbols`;
  - copies have no item-end identity, so summaries naming a copy (an AbiCloning rep can be an
    inlined copy: LSS_008 says copies keep `srcLambda`) need a **third** form, (landing spec,
    copy path);
  - so option 1 needs the structural identity internally anyway, plus a per-build table from it
    to final names (computed in `buildContext` beside `lambdaSymbols`).
- Emitted names: unchanged.
- Sibling shift: unchanged.
- Cost: a rep in B is consulted by A as B's name-map entry, so **A becomes dirty whenever a
  closure earlier in B's final post-order changes**. That includes inlining into B of a callee
  that changed. This is cross-spec churn that exists only because of final-body ordinals [I].

**Option 2: one structural identity.**
- Specs = filing key:
  - symbol = `<Mod>_<name>_$_<H(filing key)>`;
  - a merge class takes its **least filing key** (order-free; a new member with a smaller key
    renames the class: sound, churny, rare);
  - `_caf` = owner + `_caf`;
  - hoist = content hash.
- Lambdas = (origin item filing key, item-end ordinal):
  - plus a copy path `(site ordinal in the landing body, round)` per inlining;
  - plus fixed tags for closures a pass adds (wrapper `w`, EW identity `id`);
  - emitted `<itemSym>_lambda_<k>[_c<H(path)>]`;
  - closures moved to `_caf` keep their origin name.
- Emitted names change once. Re-baseline:
  - the bootstrap fixed point;
  - part 01 locality counts;
  - part 04 G4.
- Settles and joins stop moving spec symbols. That removes T1-T6 from the slice of every
  referrer, which is a large locality win if merges are rare [I]. Measure merge counts.
- Foreign lambda names become independent of the owner's later stages. That removes option 1's
  churn.
- **The sibling shift is not removed:**
  - item-end ordinals still shift when a closure is added before another in the same item;
  - N9's holder ordinals still shift member keys, and therefore filing keys.

  Both need N9's remedy (ordinal within enclosing binding or argument position, or a body hash
  with a tie-break). It applies to both ordinal kinds.
- **What breaks:**
  - NAME_001 clauses 2-3;
  - `StableNamesLocalityTest`;
  - the `lambdaDupOwners` census meaning;
  - MONO_019 still needs unique in-memory uids (derive them from the structural id);
  - longer symbols (hash the copy path);
  - the merge election must be the same in clean and incremental builds (least filing key
    is).

**Recommendation: option 2 for specs and lambdas, decided in M4 with M3.** The filing key is
already order-free and known first. The final-type symbol is what makes settles, joins and
merges reach referrers' text, and doc 10 did not account for that. For lambdas, option 1 still
needs the structural identity inside summaries, so unifying costs only the one-time rename.

Experiment before committing:
- count merged specs (T6);
- count specs whose settled key form differs from their filing key;
- count AbiCloning stamps and `CallbackLambda`s that name a lambda owned by another final
  owner;
- replay the X1/X12/X13 edits under both naming schemes with the N8 names dump.

---

## 5. Q5: what M3 must still decide

| # | Item (review ids) | Proposal / deciding experiment |
|---|---|---|
| 1 | **Stable taint key** (R3-F2, R1-D1) | Annotation vars: (owning definition's canonical name, first-occurrence ordinal in its N6 body-hash numbering). Solver-root vars shared across a module: (module, owning definition of the root, ordinal); doc 10 §3.2 uses (home, root index), but a root index shifts when a definition is added. Fresh vars: (item, ordinal). Experiment: dump `superTable` keys at loop end with their owner kind; count keys read across definitions (X7: 204 of 258 number-multi reads cross owner). |
| 2 | **Generic-bucket dirty units** (R3-F3, plan risk 5) | A second bucket level for package and generic home modules: sub-bucket = H(instantiating type args) mod 2^m, with m fixed per package version (independent of spec counts, so part 04's rule holds). Experiment: M0(e) as a distribution per edit. Decide m by the spec count per bucket on the self-compile. |
| 3 | **Summary size** (R3-F1, plan premise) | Census at M0: closures, distinct meets, direct call sites, distinct customs per spec, against node size by an encoder count. Route rule: the preferred route needs Σ Contrib ≪ node bytes **before** T26. |
| 4 | **Order-dependent elections** (R3-F11, R3-F17, new) | Nine places pick by SpecId order or first-seen: T2 fold, T6 merge rep, T8 ctor-shape representative, T26 AbiCloning rep and min-SpecId forwarder, T30 first minter and 8192 budget, T39 first template, the type-key probe, member-cycle `^`. Sound under replay, but a new spec created early shifts later SpecIds and flips these, so **locality** suffers. Replace each by min of a stable key (part 03 B-steps); measure flips per edit with N8. |
| 5 | **Counters inside passes** (R3-F8, R2-I3) | EW `nextLambdaIndex` → (ctor spec, `id`); IS `lambdaCounter` → copy path, `varCounter` → per node; GO wrapper → (spec, `w`), cafId → owner-keyed; Cse `mono_cse_N` → per body; CafHoist id → content hash; AbiCloning Pap sentinel → target's stable hash; `$ka`, MVar and lambda in translation → item-local (§3). Twin equality modulo ids until done. |
| 6 | **Fingerprints with raw ids** (new) | `instanceFingerprint` renders SpecIds and uids (AC:3685-3712, 3910). The stored AbiCloning contribution needs the fingerprint in stable form (symbols, structural lambda ids), or stored fingerprints cannot be compared across builds. |
| 7 | **Merge body choice** (R3-F11) | Part 03 B6's body-equality assertion, and elect by least filing key (§4). Until then the plan's "does not change emitted text" (Plan:L56-57) stays unsupported. |
| 8 | **Dead specs feed T4** (new) | `lambdaHomesOf` walks dead nodes (MM:737). Either keep that (dead items have records, so it is fine) or restrict it to live nodes, which changes output: measure with X7c's ablation. |
| 9 | **Filing keys discarded** (new) | `registry.mapping` is emptied at T7 and T27. Both the snapshot (§3) and option 2 (§4) need it kept. Cost: memory only. |
| 10 | **Settled rows reach names** (new, contradicts doc 10 §3.1) | Under option 1, every settle change dirties all referrers. Under option 2 it reaches only AbiCloning `matchSpec`. Decide with the §4 experiment. |
| 11 | **Hash width** (R2-I4) | State that records and slices use part 04's 128-bit hash, and that N6's `StableHash.Wide` (104-bit) keys are rehashed. |
| 12 | **Rebuild mechanism** (R3-F5) | §3: frozen mode with snapshots. M1 prototypes it on leaf items. Fallback: the second walk with a post-check. |
| 13 | **First-twin order** (R2-R10) | §2.5: T1-T9, then T26-T27, then representation, then codegen rows. |
| 14 | **When off-by-default passes are on** (R3-F7) | Turn the cache off (a stamp token) when CSE General, CafDedupe, full CafHoist, borrow, `arityRaise`, the pre-mono inliner or the ctor census is on. None has a contribution design. |
| 15 | **psplit and sret caps** (doc 10 §8.4) | The solves must reproduce the caps exactly: psplit ≤ 5 passes (BE:1107); sret's rounds partly unverified. Jacobi with the same cap is order-free; check that sret's in-place SpecId-order iteration is too, or replace it. |
| 16 | **Cost model** (plan M3) | Per edit: replay + solves over all contributions + slice hashing for 54k specs + rebuild of (changed-slice specs ∪ their units ∪ C/Copy closures) × (translation ≈ 0.45 ms mean + per-node passes ≈ 0.06 ms mean, from 24.4 s and 3.4 s over 54k) + regeneration. Unknown inputs: the solve cost on per-spec contributions (doc 10's "ms" was for per-unit E-only summaries) and the slice-hash cost. |

**Still unknown, needing measurement:**
- closure, meet and call-site counts (summary size);
- solve times on per-spec contributions;
- how often the nine elections flip per edit;
- merge and settle counts against filing keys;
- the frozen-mode engineering size;
- per-item snapshot size;
- the dirty-bucket distribution.
