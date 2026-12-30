# M7: keep the work loop's result and redo only what an edit touches

Design research, 2026-12-22. Nothing under `/work` was changed.

**Paths.** Line numbers are in the research tree, `R = /tmp/stable-ids/m1-research/stale/rb/proj/src/Compiler`.
EN = `Monomorphize/Solver/Engine.elm`, MM = `Monomorphize/Solver/Monomorphize.elm`,
TR = `.../Translate.elm`, ST = `.../Store.elm`, LI = `.../LssInfer.elm`, MN = `.../MemberNames.elm`,
RG = `IR/Mono/Registry.elm`, MO = `IR/Mono.elm`, AC = `MonoOpt/AbiCloning.elm`.
T1..T37 are the stages of `post-mono-stages-groundwork.md` section 1.

**Setting assumed throughout.** The order-free solver of step M-1, all fixes on (`orderFree` 1376734), and no spec
budget (`maxSpecsPerGlobal = 0`, the default).

**Terms.** A *spec* is a definition at one demanded type. Its *key* is the definition plus the demanded type in
filing form (`specKeyType`, MO:4178). A *record* is what we store for one key. A *contribution* is what one spec
adds to a run-wide table. The *live set* is the set of keys reachable from the roots.

## 0. Verdict

- **Tractable.** With M-1 a translation behaves as a function of its key and the program, so the loop is graph
  reachability. An edit re-translates the records whose read set changed, translates new keys, and recomputes the
  live set by a full mark over stored edges.
- **The mark is not the expensive part.** On a 41,213-node, 80,630-edge graph taken from the self-compile it took
  6 ms in Python (section 7, test 8). Reference counts and delete-and-rederive are not needed.
- **Do not build it after M6. Build it as M6's walk.** The records M6 needs anyway already hold the edges. Replaying
  effects in order was needed only because results depended on order. M7 as a separate later step would save only the
  replay, which nobody has measured (assumed at most about 6 s cold).
- **It does not reach the aim alone.** After it, id assignment (3.3 s), keys and hashes, the 13 whole-program
  decisions, slicing and the dirty units remain.
- **Two things are not yet true and must be made true:** persisted state must not contain run-wide input ids, and
  compile failures must not depend on which caller came first.

## 1. The state

`S` is declared at EN:2376-2425. Class says what the content is a function of:
**K** the live or demanded key set and the program; **P** the program only; **I** reset per item, or used only within
one item; **C** a cache whose content does not affect results; **N** a numbering, equal only up to renaming;
**O** encounter order.

### 1.1 Written by the loop

| State | Written by | Read by | Class and how known |
|---|---|---|---|
| `worklist`, `scheduled` | `enqueueSpecCommit` EN:3256, `seedSpec` MM:5829 | `drain` MM:5893 | O as a sequence, K as a set. Argument, and tests 1-2 |
| `dirtySpecs`, `dirtyList` | `markDirty` EN:3335 | `drain` flush rounds, cap `maxJoinRounds` MM:6102 | Empty: 0 re-translations on the self-compile (bit 1048576). With a spec budget it is live again |
| `registry.mapping`, `reverseMapping`, `nextId` | `enqueueSpecKeyed` EN:3368, RG 170-225 | everything | Key set K. SpecIds N. **The stored type is the first demand's**, which can differ from the key's canonical form in boxed-variable ids and sharing, ⊤ kind, and in principle `LPartial` against `LSet`. See 2.3 |
| stored type after the item (completion join) | `processItem` MM:6129, writes near 6319-6322 | settles, merge, naming, callers' settled rows | K: function of the record. 846 joins changed a type on the self-compile; tests 1-3 |
| `registry.countByGlobal`, `specCountByGlobal` | enqueue | budget, breadth limit, census | K |
| `specParent` | EN:2047 | `polymorphicRecursionFailure` EN:2084, `checkSpecWatchdogs` EN:2280 | **O**: first creator. Affects only whether and how a build fails |
| `nodes` | `processItem` | after-loop steps | K up to numbering. Tests 1-3 |
| `lssMemberTable.keys/ids`, `nextMemberId` | `internMemberKey` EN:2866 | all set operations, naming | As a set K; ids N. Test 3b: same member set in 610 programs × 2 orders |
| `lambdaQualified` | `mintLayoutQualified` EN:1637-1702 | `demandQualifiedFor` MM:6370 only | For `KeyLambda` a function of the key. The spec's own ground member is handled by bit 262144. Foreign ground members enter under a raw id this item never mints. Argument from reading |
| `rootLamOf` | TR:1510-1527 | EN:966 `instanceQualTagFor`, EN:1103, EN:1165, LI:264 | Overwritten before each use, so effectively I. **Run-wide by accident**: make it item-local |
| `firstMint` | EN:1637ff | same | Keyed by (spec, key); one translation per spec makes it I |
| `specWidenedKeys` | EN:1716 | `mintLayoutQualified` | Function of the key |
| `families`, `familyOf`, `familyCount` | EN:1195-1230 | capture signatures | Content K, numbers N |
| `sources`, `provisionalStandalone` | member minting | `buildMemberOrigins` MM:7029 | Function of the member key |
| `muTied` | `recordMuTied` EN:1722 | `lssBlockedMembers`, then AC | K: commutative union |
| `lssSignatures`, `lssInProgress` | `signatureForRef` LI:144, `inferUnit` LI:427, `preResolveCallees` LI:572 | call translation | P: reads bodies, annotations, arities, callee signatures, static taint. Which entries exist depends on demand; their content does not |
| `lssStats.flexCtorSpecs` | `markFlexCtorSpec` EN:1878, called at TR:2810 | `settleVarCtorRows` | K, but written by a **caller about a callee**, so it is a contribution on the edge |
| other `lssStats`, `ctorFieldUnion` | throughout | reports only | Not output |
| `ports` | `recordPort` TR:1222 | `assembleRawGraph` MM:6946, sorted by key | First writer wins per port. Every writer is a spec of the same port, so equal in practice. Assert it |
| `superTable` | `harvestSuperTableExcept` EN:3740 | nothing: with bit 8, `taintView` EN:3892 returns the static classes | Dead; M-1 deletes it |
| `lambdaCounter`, `nextMVarId` | TR:1560; TR:3108, 4410, 7601 | node content | N. Never reaches output under stable names |
| `monoMemo` (`callMemo` TR:2705-2770, `schemeMono` TR:2590-2625, `aliasMemo` ST:3336-3355), `nodeResolution` MM:6630, `intern`, `globalIds` | as cited | as cited | C. **A `callMemo` hit skips the enqueue**, so edges must be read from the finished node, not from enqueue calls |
| `store`, `memo`, `revMemo`, `varEnv`, `numberMulti`, `localMulti`, `derivedDestructors`, `localCanTypes`, `itemAux`, `kernelArgCounter`, `currentGlobal` | `resetItem` EN:3514 | the item | I |

### 1.2 Fixed inputs (`Env`, EN:2332)

| Input | Note |
|---|---|
| nodes, annotations, type environment | P, but **numbered over the merged program** by `AssignMVarIds`: MVarId, SrcLambdaId and ArrowId all shift with any earlier edit |
| `kernelAliasArities` EN:2349, built LI:2218, read LI:2249 | **An index over every definition.** A new alias anywhere can change it. Must be a read-set fact |
| `superStatic` | static number classes, keyed by MVarId |
| `tieHolders`, `lambdaFreeLocals` | per definition |
| limits, config | global stamp |

### 1.3 Written after the loop (`monomorphizeShuffled`, MM:152-325)

| Step | Reads | Result | Class |
|---|---|---|---|
| `dropUnreachable` MM:2050 | node references | live set | K |
| `settleVarCtorRows` MM:2506 | live constructor rows, flex marks | rows; one cell set per constructor **bare name** | K, commutative |
| `settleCtorRows` MM:2378 | live constructor rows, sorted by type | rows | K; ties by SpecId only between equal types |
| `settleVarSuccessors` MM:3212 (twice) | rows, member table, arities | rows; mints `KeyPap` members | row-local plus callee facts |
| `settleVarLambda` MM:2757, `lambdaHomesOf` MM:2942 | every live closure | per member `{arity, cells}`, then rows | K; arity becomes `Nothing` on disagreement |
| `mergeConvergedSpecs` MM:361, `canonicalMergeRemap` MM:2112 | settled types | representative = least canonical filing key | K |
| `pruneGraph` MM:7140 | live nodes | number closing, `ctorShapes` | K up to first-seen order per layout key |
| `MemberNames.nameSpecs` MN:157 | settled types, member table | symbols | K; crashes on a member cycle, an unknown member or a hash clash group |
| the other whole-program decisions: T13-T18 representation, T20 and T22 inlining and liveness, T23 CAF split, T26 AbiCloning, T27 arities, T30 CafHoist, T33 sret, T34 psplit, T35 thunks | per-node contributions | verdict tables | K in content. The first-twin order cases listed in the groundwork (its row 13) must be settled by part 03 |

## 2. The dependency structure

### 2.1 One record

| Field | Content |
|---|---|
| key | definition name, filing type in stable form |
| read set | hashes of: own body; callee annotations and node shapes; callee signatures; `kernelAliasArities` entries consulted; constructor and alias declarations; static number classes; plus the global stamp (config, limits, compiler) |
| `R(K)` | keys referenced by the final node, **before merge** |
| `D(K)` | every key demanded, including by discarded passes of `specializeNodeSaturating` (MM:6501). `D ⊇ R` |
| contributions | members minted; `muTied` ids; flex marks on target keys; port; lambda homes; own constructor row; completed type; contributions to T13-T35 |
| node | in stable form: no SpecId, member id, MVarId, SrcLambdaId or ArrowId |

`R` decides output. `D` is needed only to reproduce failures and limits: on the self-compile 7,304 demands came from
discarded passes and 12 filed specs were dead.

**Edges must be pre-merge.** Merging depends on the rest of the program. Test 5 shows both halves of this: pre-merge
callee keys in a library spec were the same in every program, post-merge ones were not.

### 2.2 The claim

> For a fixed program and config, the live set is the least set containing the roots and closed under `R`, and every
> run-wide table that reaches output is the union, over the live set, of contributions that depend only on the key.

It rests on these facts.

| # | Fact | Status |
|---|---|---|
| F1 | A translation depends only on (key, program), up to renaming ids | **Holds on tests only.** 0 differences in 212,382 item comparisons across orders; 0 in 5,202 library keys used in several programs. The argument has the gap of 2.3 |
| F2 | Each key is translated once; no demand changes a stored type | Holds by argument (bit 1048576), confirmed by 0 re-translations |
| F3 | Number classes are static | Holds by argument (bit 8) |
| F4 | Signatures are functions of the program | Holds by argument, given F3 |
| F5 | `lambdaQualified`, `rootLamOf`, `firstMint` carry nothing between items | Holds by argument from reading. Nothing in the code enforces it |
| F6 | No demanded type contains `LPartial` | Holds on tests only: 47 completed types have one, 0 demanded types. The self-compile was not checked |
| F7 | All tables that reach output are commutative unions | Holds by argument, except ports (first writer; needs an assertion) and the first-twin order cases |
| F8 | Whether the build fails depends only on the key set | **False today.** `specParent` is the first creator. See 4.5 |
| F9 | Records can be compared across builds | **False today.** Input ids are run-wide. The `monoKeys` body hash already normalises them; nodes do not |
| F10 | The key set is finite | Open. Same exposure as a clean build |
| F11 | The read set is complete | Unproven. The largest risk; see section 8 |

### 2.3 Closing the gap in F1

The translation starts from the **stored** type, not the key. `monoTypeToVarC` (ST:780-890) reads it as follows:

- a boxed variable becomes a fresh variable whatever its id, so ids and sharing are not read;
- ⊤ keeps its kind code, which is propagated but which the canonical form omits;
- `LPartial xs` leaves the slot unwritten, while `LSet xs` writes it, and both have the same key.

**Fix:** store and translate the canonical representative of the key, not the first demand. F1 then holds by
construction with respect to the demand, and F6 becomes an assertion at enqueue instead of an assumption.

## 3. The incremental algorithm

Inputs: the previous build's records and aggregates; the new program (loaded, ids assigned, pre-mono run).

1. **Stamp.** If the compiler, config, limits or naming mode differ, do a clean build.
2. **Facts.** Hash every definition body, annotation and declaration; rebuild the `kernelAliasArities` index. Compare
   with the stored hashes to get the changed facts.
3. **Signatures.** Recompute signatures of changed definitions, whole cycles at a time, and go up the reverse call
   graph only while a signature actually changes.
4. **Invalid records.** Look the changed facts up in an index *fact → records*. No walk is needed. An invalid record
   is not deleted: it may be unreachable now.
5. **Discover.** Start from the roots with an empty mark. For each key reached:
   - valid record: mark it and follow `R`;
   - invalid or missing: translate it in a fresh item, store the new record, follow its `R`. Follow `D \ R` too, so
     that a failure in a discarded pass is reproduced, but keep that mark separate (*filed*, not *live*).
6. **Live set.** The keys reached over `R` alone are the live set. The filed set is used only for limits. Records not reached contribute nothing. They may stay on disk
   for a later undo, but their read sets are checked before any use.
7. **Aggregates.** For each record that is new, changed, or whose liveness changed, subtract the old contribution and
   add the new one, keyed by constructor name, member or key. Counted unions (value → number of contributors) make
   subtraction exact.
8. **After-loop steps**, per affected key (3.2).
9. **Ids.** SpecIds, member ids and families are assigned afresh in this process from stable keys. Under stable names
   none reaches output.

### 3.1 Finding unreachable specs

| Method | Cost at 55,000 specs | Problem |
|---|---|---|
| **Mark from roots over `R`** (recommended) | About 108,000 node references (up to 172,000 demands). Proxy measurement: 41,213 nodes and 80,630 edges in 6 ms in Python | Touches every spec's edge list, so those must be loaded |
| Reference counts plus cycle collection | Proportional to the edit | Counts miss cycles. On the self-compile 1,794 specs are demanded only from inside their own cycle. In the proxy graph 63 of 3,000 single-edge cuts left 11,920 dead specs uncollected |
| Delete and re-derive | Proportional to over-deletion | One cut in a central function over-deletes much of the graph |

The mark is exact, handles cycles with no special case, and is smaller than the noise of any other step.

### 3.2 After-loop steps

| Step | Redone for |
|---|---|
| constructor cells and rows | constructor names whose counted union changed, then the rows of those constructors |
| `settleVarSuccessors` | rows changed above, and rows naming a member whose callee arity changed |
| lambda homes and `settleVarLambda` | members whose homes changed, then the rows that contain them (index member → rows) |
| merge | (definition, settled type) classes that gained or lost a member; the representative is recomputed and redirects apply to the callers of the class |
| naming | specs whose settled type changed, plus their clash groups |
| prune | per node; `ctorShapes` by counted union with a canonical representative per layout key |
| T13-T35 | from stored contributions: fixpoints re-solved whole over the contributions, verdicts diffed, nodes redone only where a verdict they read changed |

The order of the settles matters and must be kept: each step takes the *final* rows of the previous one.

**First version:** recompute every after-loop aggregate from all live contributions, without subtraction. That is
linear in the number of specs, avoids all retraction bugs, and today's versions over full nodes total only 3.4 s
together with the other post-mono work. Subtract only where measurement shows a need.

### 3.3 Why clean equals incremental

By induction over discovery. The roots are the same. If a key is reached in both builds, then either its record was
translated now, or its read set matches; by F1, F3-F6 and F11 the record equals what a clean build would compute, so
its `R` is the same. Hence the live sets are equal. By F7 the tables are equal, and the after-loop steps are functions
of live records and tables with ties broken by canonical key. By F9 (once true) and stable names, no numbering reaches
output. This assumes F1, F5, F6, F7, F9 and F11. F8 is covered by falling back to a clean build on any failure.

## 4. Where it can fail

1. **Self-supporting cycles.** Two mutually recursive specs keep each other referenced after their only outside caller
   goes. The mark drops them. Test 6 (`cutcycle`) has exactly this shape: a clean build drops both `even` and `odd`.
2. **A new translation changes another spec's translation through a table.** Under M-1 the loop reads no table that
   other items write, except those of F5. So a newly minted member cannot change another spec's *translation*. It can
   change its *settled row, symbol and call form*, all after the loop. The read set therefore needs no run-wide loop
   table; the aggregates cover the rest. If F5 is wrong, this is where it fails, silently.
3. **Spec budget.** With `maxSpecsPerGlobal > 0`, which demands are widened depends on arrival order and stored types
   grow again. Handling: disable reuse when a budget is set.
4. **Signature inference.** Changing one body can change its signature and every signature above it. Early cutoff
   bounds this. A cycle must be redone as a unit. A record stores the hash of each signature it read. My edit probe did
   not exercise a signature change that reaches a caller (test 6), so this path is untested.
5. **Failures.** `polymorphicRecursionFailure` walks first-creator parents, so the message, and possibly the failure,
   depends on order. Handling now: any failure in an incremental build triggers a clean build, whose result is
   reported. Proper fix: define the check on the edge graph. The converse is worse: an incremental build could
   *succeed* where a clean build fails. The breadth and size limits are functions of `D`-reachable keys and must be
   re-checked on them; the recursion check needs the proper fix.
6. **Whole-program indices.** Adding a kernel alias changes `kernelAliasArities`, and disagreement is a compile crash.
   Rebuilt every build, read per entry.
7. **Constructor edits.** Adding a constructor can change tags and layouts, so every record that mentions the type is
   invalid. For central types this is thousands of specs (5.2). Correct, but not fast.
8. **Lambda ordinals.** A lambda added before others in a definition renumbers those after it. In test 6 (`newlam`)
   one added lambda gave 5 new and 4 vanished keys, although only one body changed. Correct, but needless churn.
9. **Bare constructor names.** The constructor cells are keyed by bare name, so two unrelated types sharing a
   constructor name affect each other. An index keyed by (type, constructor) would miss that. Use the same key as the
   code, or fix the code first.
10. **Hash clashes.** Keys and facts are 2-lane hashes. The `monoKeys` runs reported 0 collisions in all 609 programs.
11. **Crash or partial write.** Write records under a new generation and switch atomically at the end.

## 5. Cost

### 5.1 What each design leaves

Cold self-compile figures from the plan and earlier research. "Assumed" means nobody has measured it.

| Part | Today | M6 with replay | M7 (mark) |
|---|---|---|---|
| load graph, assign ids, pre-mono | 0.1 + 3.3 + 0.3 s | same | same |
| body hashes and keys | – | about 0.6 to 2.3 s | same; record forms only for re-translated specs |
| load records | – | typed state of 105 MB reloads in 0.55 s | same or less: edges and contributions first, nodes only for dirty units |
| the loop | 24.4 s mono, mostly this | replay, assumed at most 25 %, about 6 s | mark: tens of ms, plus about 0.45 ms per re-translated spec |
| after-loop and post-mono decisions | 3.4 s | same or less, on contributions | same |
| slices | 1.9 s | same | same |
| encode | 8.8 s | dirty units | same |

So M7 against M6 saves the replay and nothing else. The saving is bounded by about 6 s, and is probably smaller.

### 5.2 Three edits

| Edit | Specs re-translated | Loop time with M7 | What dominates |
|---|---|---|---|
| Body edit of one function | 1-3 changed, 0-5 added, 0-2 removed (e1-e6); 258 to 624 specs lie in the dirty units | about 1-5 ms, plus the mark | id assignment, hashing, dirty-unit codegen |
| New instance of an existing function | the new specs and their new callees, usually under ten | the same | the same; new members can move settled rows (0 rows on ordinary edits, 4-129 on edits built to do so) |
| New constructor in a widely used type | e5: 1,265 specs. A type in `IR.Mono`: at least 5,040 specs in at least 137 units | about 0.6 s and 2.3 s | codegen of the dirty units |

### 5.3 Is it worth building?

**As a separate step after M6: no**, unless the replay is measured above about 1 s. **Instead of the replay part of
M6: yes.** It needs the same records, less machinery (no ordered effect log, no id replay, no stored-type
validation), and its main failure modes are ones M6 has too (F9, F11). The one property given up: a replay reproduces
the exact engine state, so an unnoticed order dependence would be replayed too, whereas a mark relies on F1 to F7.
M-1's gates are what test those facts.

## 6. Staged plan

| Step | Work | Check |
|---|---|---|
| **1. Edges** | Emit pre-merge `R(K)` and `D(K)` per spec under the checker flag. Mark from the roots | Mark equals `dropUnreachable`'s set, and the `D` closure equals the filed set, on the corpus and self-compile, all seeds |
| **2. Key-only translation** | Store the canonical filing type; assert no `LPartial` in a demand; make `rootLamOf` and `firstMint` item-local; delete `superTable` | Output byte-identical. Checker mode translates each spec **alone in a fresh engine** from its key and compares nodes |
| **3. Contributions** | Per-spec contributions for every table of section 1; recompute each table from the live ones | Recomputed tables equal the engine's. Then remove one random spec's contributions and re-add them: tables unchanged |
| *Stop here and keep:* | *the loop's result is a checked pure function of live records. M6 can use it, and it is a permanent gate against new order dependence* | |
| 4. Read sets | Record the facts read; route `Env` access through recording accessors | Perturb one fact at a time: every record whose translation changes must be flagged |
| 5. Edit simulation | In one process: build A, then B from A's records | Equal to clean B on e1-e6, on random pairs, and on edit sequences |
| 6. Failures | Define the recursion check on the edge graph | Same verdict in all orders |
| 7. Disk | Stable-form node and record codec; atomic generations | Round trip; the step 5 checks across processes |
| 8. Reuse | Turn on, with a verify mode that re-translates hits | Bundles byte-identical to clean |

Step 1 needs only new dump output. Steps 1 to 3 reuse nothing, so they cannot miscompile.

## 7. Tests run

Existing binary `/tmp/stable-ids/m1-research/stale/rb/eco-fp6`, small programs, no self-compile, no new compiler.
Scripts and output are in `/tmp/stable-ids/m7-design/`. "Corpus" is a filtered subset of the end-to-end tests: 609 to
610 programs. Some tests matching the filter fail to compile in every order; I did not look into why.

| # | Test | Result |
|---|---|---|
| 1 | 5 counterexample programs × 3 orders | Same keys, nodes, final types, symbols |
| 2 | Corpus × 4 orders: 1,827 comparisons, 212,382 items | 0 differences, except 135 in a diagnostic field that prints store variable numbers |
| 3 | Same library key in different programs: 5,202 shared keys, 50,898 uses | 0 with a second node, input type or completed type. After the settles, 12 of 4,942 have a second final type |
| 3b | Tests 2 and 3 repeated with the full `monoKeys` record hashes: 610 programs × 2 orders, 70,801 records | 0 key sets, records or member sets differ across orders; 0 of 5,202 shared keys have a second record |
| 4 | Reachability over stored references | Reaches 68,408 of 68,408 live specs. **Weak:** roots were taken as specs nobody references, so it cannot show a surplus cycle except by leaving it unreached |
| 5 | Pair simulation: library edges from program A, the rest from B, using **post-merge** symbols | 18,871 of 19,305 pairs exact, 434 wrong. All 18 library specs whose callees differ are explained by a settled row, so settled names must not be stored as edges |
| 6 | Six edits of one small program (`edroot/`) | Changed records are the edited definitions and users of the changed type. `cutcycle` removes both specs of the cycle. The node hash missed a tag change in `area` that the `monoKeys` record caught, so **the node dump alone is not a sufficient oracle** |
| 7 | Cut each edge out of a user spec, corpus graphs: 16,636 cuts | Reference counts alone leave garbage in 2,134 cuts (33,472 specs) |
| 8 | Mark on a self-compile-sized graph, from the symbol references of `f6J0.mlir` reachable from `main` | 6 ms in Python. A **proxy**: it is the graph after inlining, not the loop's graph |

**Limits.** Test 3 varies the *rest of the program* around unchanged library code. It is good evidence for F1, but it
is not an edit test: library bodies, signatures and declarations never changed. The `calleesig` edit changed no
caller's record, so signature propagation is untested. The self-compile was used only through existing dumps.

## 8. Why this might be wrong

1. **The read set may be incomplete (F11).** Nothing here tests it. A missed fact means a stale node is reused with no
   crash: a silent miscompile. The translator is 7,700 lines and reads `Env` freely. `kernelAliasArities` was a
   whole-program fact found only by reading; there may be another. Only recording accessors plus perturbation (step 4)
   address this, and perturbation finds only what it perturbs.
2. **"A function of the key" rests on small programs.** The largest test is far smaller than the compiler, which has
   things the corpus lacks: 6 specs with differing variable sharing, member families in the thousands. F5 is my reading
   of the code. One table read I misjudged breaks the induction of 3.3. The step 2 check (each spec alone, on the
   self-compile) would settle it, and has not been run.
3. **The after-loop work may not shrink.** I assume contributions are small and that recomputing 13 decisions from
   them is cheap. No contribution has been sized. The representation passes and AbiCloning read nearly every node, so
   their contributions may approach the node itself. If so, M7 still loads most of the program each build, and the
   total saving over M6 is lost in that cost.

A fourth, on value: if replay turns out to cost 1 s, the argument for M7 is simplicity, not speed.

## 9. Relaxed mode: a fixpoint, not the least one

The proposal: do not remove what an edit made stale. Extra demands and wider sets are still a valid solution, just not
the smallest.

**The main finding changes the premise.** Before M-1 a stale demand could widen a live spec's stored type. After M-1
it cannot: a different demand is a different key. So in the loop, staleness leaves only dead specs, and the mark
finds those almost for free. Widening survives only in the after-loop tables.

### 9.1 Soundness, table by table

"Stale" means the entry was right for an earlier build and has no live contributor now.

| Table | Stale entry | Why |
|---|---|---|
| spec keys and dead specs | Harmless **if** the spec is still valid for the new program | Unused code. An *invalid* dead record is dangerous: see merge |
| stored types | No staleness possible | Function of the key |
| member table, families | Harmless | A member in no live set is never called |
| `muTied` | Harmless | Only blocks a fast call |
| constructor cells and rows | Harmless | A larger set or ⊤ gives a more general call. Names change |
| lambda homes | Harmless if extra | Disagreement gives "unknown arity", the generic path. **A missing home is not harmless** |
| kernel-visible types, representation meets | Harmless | They only block an optimisation, **provided all code is compiled with the same verdict** |
| AbiCloning votes | Harmless as votes | Disagreement blocks the fast call |
| **AbiCloning representative** | **Link failure** | The stamp names the evaluator of a specific lambda. If its spec is dead and not emitted, the symbol is undefined |
| **merge classes** | **Wrong code** | Edit `f`, leaving a dead spec with the *old* body. If its settled type equals a live `f` spec's and its key is smaller, it becomes the representative and the old body runs |
| **signatures, and the call, scheme and alias memos** | **Wrong code** | If the edit makes `f` return a second lambda, the old signature lists one. The caller sees a single member and calls it directly. This is a *missing* entry, not an extra one |
| **constructor shapes** | **Wrong code** | An old tag or field layout. Not ordered: old and new are simply different |
| **ports** | **Wrong decoder** | `recordPort` keeps the first entry, so an old payload type wins |
| **raw lambda and variable ids** | **Wrong code** | After renumbering, an old id names another lambda. Must be stable form in any mode |
| **breadth limit, recursion ancestors** | **False compile failure** | Dead specs count towards the limit; stale ancestors look like recursion |
| CafHoist budget | Harmless | Fewer constants are shared |

The rule: **stale extras in a grow-only table are safe; stale facts about the source are not; and anything that picks
one representative must pick from live, valid specs.** Contributions of a re-translated spec must always be *added*.

### 9.2 What it saves

| Part of the exact design | In relaxed mode |
|---|---|
| read sets, changed-fact index, signatures | Must stay |
| stable-form records | Must stay |
| mark from roots | Could be dropped, but costs almost nothing and is what keeps merge, ports and representatives sound. **Keep it** |
| subtracting contributions | Dropped |
| re-running settles for rows that would only shrink | Dropped |
| renaming after a row shrinks | Dropped: this is the real gain, because callers keep their fragments |

Emitting dead specs is then unnecessary. If the mark were dropped, a session's dead specs would be emitted: 0-2 per
ordinary edit, but over a thousand after an edit like e5.

The saving is small in work and occasional in churn. Ordinary edits changed 0 settled rows in the earlier experiment
(X7c), so on them relaxed and exact do the same thing.

### 9.3 What it costs

**(a) The byte-equality gate.** Relaxed output is not comparable with a clean build, so a new oracle is needed.

| Oracle | Cost | Catches | Misses |
|---|---|---|---|
| Fixpoint check, every build: each live record's demands are filed, its contributions are contained in the tables, every symbol named is emitted | One pass over records; estimated well under a second, unmeasured | Lost additions, undefined symbols, a skipped spec | A wrong record: it trusts what it checks. So: incomplete read sets, stale signatures, wrong hits |
| The same with every live spec **re-translated** | About a clean mono, 24 s | The above plus stale records | Errors in after-loop decisions |
| Relaxed is at or above clean, table by table | A clean build plus a comparison | Any missing entry | Tables without an order (shapes, representatives, ports), which need equality; code-generation bugs that only the wider form triggers |

Byte equality catches all of these at once. Losing it is the largest cost, because the likeliest bug (F11) is the one
the cheap oracle cannot see.

**(b) Churn.** A widened row changes the symbol of its spec, so the spec's own fragment and every direct caller's
fragment change, and so do their back-end units. It stops there unless the callers' own types contain the set. In the
counterexamples Cx14, Cx16 and Cx17 only names changed; in Ls15 and Ls20-22 direct calls became unknown calls. Edits
built to stress the settles moved 4 to 129 rows. Relaxed mode avoids the rename when a row would shrink, and pays it
like exact mode when a row grows.

**(c) Drift.** Not measured; it needs steps 1 to 5. Measure after each edit, against a clean build: surplus members
per set, rows at ⊤ that clean has precise, direct calls lost, bundle size. Run the six fixtures one by one, then in
sequence with undo, then a synthetic sequence of about 200 edits (add and remove a lambda, instance or constructor).
An edit followed by its undo is the sharpest case: exact mode returns to the start, relaxed does not.

Policy: always clean for `--optimize` release, bootstrap, tests and benchmarks. In development, go clean in the
background or on the next build when surplus members pass about 1 % or after about 50 builds. Both numbers are
placeholders until drift is measured.

### 9.4 Recommendation

**Exact as the design, with relaxed as a development-only fallback for named tables.**

| Tables | Mode |
|---|---|
| live set, records, signatures, memos, constructor shapes, ports, merge, representatives, naming, limits | **Exact always.** A stale entry is wrong code or a failed build, or exactness is nearly free |
| constructor cells and rows, lambda homes, `muTied`, AbiCloning votes, representation meets | **Exact first**, by recomputing from live contributions. Relax one only if measurement shows its exact update is slow or its renames cost real rebuilds |

If a table is relaxed, use the narrow form: *keep the old value when it still covers the new one*. It is sound for the
tables in the second row and bounded by a clean build.

Do not start with relaxed mode. It removes none of the hard parts (read sets, stable-form records, signatures), and it
gives up the one gate that would find mistakes in them.
