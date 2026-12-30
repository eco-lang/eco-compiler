# Whole-program steps of the global phase, and what each needs in order to run on a change

This report lists every step from loading the typed graphs to writing the bundle that looks at the whole program. For
each one it says what kind of computation the step is, and what the cheapest correct way is to repeat it after an edit.

It is a code-reading study. No compiler was run, no test was run and nothing was measured. Nothing outside
`/tmp/ic/passes/` was written.

## How to read it

**Marks.** READ means that I read the code at the place given. ARGUED means that I concluded it from code I read, without a
test. QUOTED means a number from `/tmp/ic/BRIEF.md`, `benchmarks/incremental-build-baseline.md` or the S15 section of
`plans/incremental-front-end-05-skip-global-phase.md`; I did not check those numbers. A table row without a mark is READ for
what the code does and ARGUED for the class, for what an edit changes, and for the incremental form.

**Paths** are relative to `/work/compiler/src/Compiler/` unless they start with `Builder/`, which is under
`/work/compiler/src/`. `MM` is `Monomorphize/Solver/Monomorphize.elm`. A line number with `~` is approximate.

**Terms.**

- A *spec* is one global at one type; a program has about 45,000 to 57,000 of them, depending on the stage (QUOTED).
- A *node* is a spec's translated body.
- An *aggregate* is a value joined from the contributions of all live specs, such as "all types a kernel sees".
- A *verdict* is a decision taken from an aggregate, such as "this wrapper type is erased".
- *Support count*: how many specs contribute an entry. It is needed to remove an entry from a set union.
- *Continue from the old solution*: start the solver from the last build's answer instead of from its usual start.
- *Path-dependent*: the answer depends on the order or rounds of the solver, so it is neither a least nor a greatest fixpoint.

**Settings.** Classes are for optimized mode with the defaults (`Config.elm` ~960 to 1031): post-mono inlining on,
general CSE off, CAF dedupe off, CAF hoisting for constant data only, struct returns, parameter splitting and all
representation choices on.

---

## 1. Main results

1. **Within one build the stages are one-directional, except the work loop.** Only the monomorphization loop creates work for
   itself. No later step puts a spec back on the worklist. Every spec a later step can ask for was already reachable in the loop, so
   it has a record in the state file. What S15 met as a growing needed set is a demand for the *data* of a skipped spec, not a
   changed earlier decision. (Section 5.)

2. **Aggregates and verdicts must be treated separately.** Nearly every aggregate is a commutative, idempotent union without
   an inverse, so it can be kept with support counts or as partial aggregates. Most verdicts taken from them are *not* monotone in
   the live specs. After any change in an aggregate, the verdict must be taken again for the keys touched; it may not be continued.

3. **Hypothesis H5 (growth is safe, shrinkage is not) holds for only some of the steps.** It is right for the least fixpoints. It is
   the wrong way round for `StructReturn`, which is a greatest fixpoint. For the three representation choices, the elections, the
   uniqueness tests and the consensus tests, neither direction is safe. (Section 4.)

4. **Three representation decisions are path-dependent**: wrapper erasure, null words and tagged unions. They must be solved from
   their start whenever an input changes. Their inputs are small (6,765 custom types, 12,031 meets, 1,512 kernel-seen types, QUOTED),
   and an ordinary body edit usually leaves them equal, so "hash the inputs, skip if equal, otherwise solve in full" fits.

5. **The bodies of unchanged modules need not be loaded** unless one of their specs is translated. What the rest of the pipeline reads
   of them is small and per module. One fact is not per module today: the table of kernel aliases. (Section 6.)

6. **I found cross-spec channels that the S15 section does not list.** The ones most likely to cause a silent miscompile are three run
   tables outside `Contribution.Part`, constructor cells keyed by a bare constructor name, and the "exactly one spec
   matches" tests in `AbiCloning`. (Section 3.)

---

## 2. Inventory

### 2.1 Front: typed graphs to monomorphization input

| Step and entry point | Reads → writes | Class | Changed by a body edit? | Cheapest correct form |
|---|---|---|---|---|
| Load typed graphs. `Builder/Generate.elm:634`, `:832`; `Builder/GraphAssembly.elm:167`; packages `Builder/Deps/Details.elm:437` | Every module's `.ecot` and every package's typed artefact → one merged graph and type environment | Union of tables with disjoint keys (global names). Inverse: delete the module's keys. The record-field counts are a left-biased union, but only the JS path reads them | Only that module's part | Load by module on demand. Hash the bytes, or trust the build system's own record of what changed |
| Debug-use check. `Builder/Generate.elm:963` | "Uses Debug" of each module → pass or fail | Any() over per-module facts | Only that module's fact | Store the bit per module |
| Assign ids. `Builder/Generate.elm:996`, `PreMono/EntryPrep.elm:102`, `PreMono/AssignMVarIds.elm:257` | All annotations and nodes → same graph with numbered type variables, lambdas and arrows | Counter-based: three counters over the whole program in key order | Yes, for the ids of unrelated modules | Number within a module, with the module as part of the id or as a base |
| Pre-mono passes: `AliasForward`, `EtaExpand`, `TypedDebugValues`, `TypedKernelValues`. `Pipeline/Steps.elm:214` | Own definition, plus an alias chain or five integers of each global it names → new definition | Per-definition map. Alias chasing follows one path; it is not a program-wide fixpoint | That definition, and those that name it if its arity, cost class or alias target changes | Forward through "global → definitions that name it" |
| Definition facts and signatures. `Monomorphize/Solver/DefFacts.elm:212` | Artefact hash of a module and the interfaces of the foreign globals it names → stored facts | Per-module map along the import order. Modules in an import cycle are never reused | That module, and importers whose joint hash changes | Already incremental per module, except for its header (section 6) |
| Solver setup. MM ~4744 to 4828 | All global names, kernel aliases, unions, supertypes → dense arrays and tables | Union of per-module facts, plus dense numbering in sorted order | Only if a definition is added or removed | Per-module tables, loaded on demand |

### 2.2 The monomorphization loop and the state file

| Step and entry point | Reads → writes | Class | Changed by a body edit? | Cheapest correct form |
|---|---|---|---|---|
| Load the state file. `Monomorphize/Solver/SpecState.elm:641` | The whole old file → registry entries, imported rows, one check for each record | Whole-program by implementation. 2.3 s (QUOTED) | – | Sections with random access, checked per module |
| Install a record. `SpecState.elm:945` | One record → node, replayed table writes, scheduled references | Per-spec map, plus the lambda counter | – | Decode a node only when a later step asks for it |
| Work loop. MM:4941, `Solver/Engine.elm:3716` | The definition, and facts of the globals it names → node, references, table writes | Reachability from `main` and the flags decoder: a least fixpoint, monotone in the edges | The edited specs, and what they newly reach | Growth: continue. Removal: walk the stored references again, on integers only |
| Loop failure checks. `Engine.elm:2378`, `:2423` | Number of specs per global, type size, chain of first schedulers → failure or nothing | Count (has an inverse), per-spec test, and a *first-seen* chain | Rarely | See channel N5 |
| `reachableSpecs`, `dropUnreachable`. MM:1509, :1547 | References of all nodes → live set | Reachability, monotone | If references change | Recompute in full on stored integer edges |
| Contributions. `Monomorphize/Contribution.elm:65`, `:72` | One node → references, Debug effect, closures, custom types, printed types | Per-spec map. 1.0 s (QUOTED) | The edited specs | Store with the record |

A spec is scheduled only when a *finished* node refers to it (READ, `Engine.elm:3716`). With no spec limit set, every scheduled spec is
therefore reachable.

`SpecState.unchanged` (`SpecState.elm:1031`, used at MM:686) already recognises "every record was taken and nothing was
added". It is evaluated only after the whole load and loop, and it only avoids rewriting the file.

### 2.3 The settle steps, the merge, the prune and the names

The order is fixed in MM:1159: VarCtorRows, CtorRows, VarSuccessors, VarLambda, VarSuccessors.

| Step and entry point | Aggregate | Verdict | Monotone in live specs? | Reverse index for a delta | Cheapest correct form |
|---|---|---|---|---|---|
| `settleVarCtorRows` MM:1972, cells in `Solver/SettleInputs.elm:286` | Per *bare constructor name* and position: two ORs and a set union. Commutative, idempotent, no inverse | Whether the row's open sets close, and to what | Aggregate yes, verdict no | Cell key → registry rows with that constructor | Keep cells with support counts; decide touched cells again |
| `settleCtorRows` MM:1884 | Per constructor group: elects the row with the least canonical type, then an ordered fold of annotations, which is not commutative | The common annotation | No | Constructor group → its rows | Solve the touched group again from its stored rows |
| `settleVarSuccessors` MM:2351, twice | None: one row, plus arity facts of the member's global | New partial-application members | Per-spec map, but it numbers new members with a counter | Global → rows that name its member | Run on changed rows, once members have stable keys |
| `settleVarLambda` MM:2155 | Per member: parameter count consensus and a join of its closures. Commutative, idempotent, no inverse | Whether the member's open set closes | No. No closure closes it, a first closure can open it, a disagreement disables it | Member → registry rows | Support counts per member; decide touched members again |
| Merge. MM:1410, :1589 | Classes of (global, settled type) | Representative is the least filing key, ties by SpecId | Election: a new spec can take over, a removed one can hand over | Class → members; member → callers, whose references are rewritten | Elect again in touched classes; forward to callers |
| Assemble the graph. MM:5917, origins MM:5999 | Call edges, effects, ports, blocked members | – | Unions and per-spec maps | – | Per-spec parts, stored |
| `pruneUnreachableSpecs`. `Monomorphize/Prune.elm:267` | Live set | Reachability from the roots after the merge | Yes | – | In full on integers |
| Constructor shapes. `Monomorphize/Analysis.elm:635`, `:675` | Custom types of live nodes, printed types, port and flags types | Closure over the fields of the types: a least fixpoint, monotone | Yes, in types and for fixed declarations | Type declaration → types that contain it | Hash of the inputs, else full. Growth may continue |
| Names. `Solver/MemberNames.elm:166`, `IR/Mono/StableNames.elm:496`, `:630` | – | Symbol is a hash of the global and its settled type | Per-spec map, plus uniqueness tests that crash | Settled type → spec | Name changed specs only; keep a symbol → spec index for the uniqueness test |

An ordinary body edit usually leaves all of these verdicts as they were. In the S15 measurement, of 15 edits 6 changed no union, 7 added
only one to five closures, one added four closures and removed one, and one changed decisions only through a type declaration (QUOTED).

The contribution of a spec to these steps is small, but the settles read more than contributions. They also read registry types, the
interned member table, and three run tables (channel N1).

### 2.4 Checks after monomorphization

`Builder/Generate.elm:1392` runs four checks. The stage arity check (`Pipeline/Steps.elm:413`) and the Dynamic check (`:435`)
are per-spec maps followed by any(). The port check (`:445`) looks at each port type and the shapes under it. The layout check only validates.
The stage arity check is repeated at the end (`Builder/Generate.elm:1640`).

The Dynamic check also *writes* the type that `Debug.toString` prints into the call. Its error message walks callers upwards, but only
on failure. The cheapest form is to store "passed" with the record, and to check only new or changed nodes and changed port types.

### 2.5 Representation

The facts are per node (`MonoOpt/RepresentationChoice.elm:50`), and the decisions are in `choose` (`:168`). Two facts of a node are
completed with something of a callee: its type, and whether it is an alias of a kernel function (`MonoOpt/KernelVisible.elm:265`).
So the unit of contribution is the edge from a caller to a callee, not the caller alone.

| Decision | Class | Growth may continue? | Removal may continue? | Readers |
|---|---|---|---|---|
| Kernel-visible types. `KernelVisible.elm:307` | Least fixpoint over type structure, monotone in the roots | Yes | No | The three choices below |
| Wrapper erasure. `MonoOpt/EraseWrappers.elm:808`, `:518`, `:718`, `:990` | Exclusion per type *constructor*: one bad instance excludes all. Then deletion rounds that are path-dependent | No | No | Every node that mentions such a type; member origins; constructor shapes |
| Null words. `MonoOpt/NullableMaybe.elm:464`, `:176` | Greedy assignment in a fixed order of types, which starts again after the first rejection. Path-dependent | No | No | Nodes and tables that mention the type |
| Tagged unions. `MonoOpt/TaggedUnions.elm:99`, `:254` | Rounds of simultaneous removal with an operator that is antitone in the candidates. Path-dependent | No | No | Same |

*Why erasure is path-dependent.* A round drops a type when a meet has one side erased and the other not, or when the erasure gives two
sides different slot kinds (READ, `EraseWrappers.elm:518` and following). The second conflict can disappear when both sides stop being
erased. Which types are dropped therefore depends on which conflicts were present in the same round (ARGUED).

*Why tagged unions are.* While a type is a candidate, a field of that type counts as boxed. When it is dropped, that field can count as
bare, and this could have kept another type which has already been dropped and does not come back (READ and ARGUED, `TaggedUnions.elm:254`).

The three are also chained: null words read the erasure, and tagged unions read both. The cheapest correct form is one hash over roots,
meets, constructor shapes and declarations. If it is equal, reuse all decisions. If not, solve all three from the start, compare the
decisions by type, and forward each changed one through "type → nodes that mention it", using the types *before* erasure.

### 2.6 Inliner and simplifier

| Step and entry point | Class | Reads outside the node | Form |
|---|---|---|---|
| Float min/max. `MonoOpt/FloatMinMax.elm:37` | Per-spec map | Nothing | Run on changed nodes |
| Inline and simplify. `MonoOpt/InlineSimplify.elm:970`, `:3371` | Per-spec map over summaries (`:3056`) | Summaries of callees; bodies of those copied; whether a callee is recursive; the package of `main` | Forward from a changed summary or copied body to the callers that read it |
| Recursion. `InlineSimplify.elm:1606` | Strongly connected components of the call graph | All call edges | In full on integers. Compare the "recursive" bit per spec |
| Known constructor cases. `MonoOpt/KnownCtorCase.elm:104` | Per-spec map | Constructor name and arity of callees | Run on changed nodes |
| Second prune. `Monomorphize/Prune.elm:148`, `:173` | Reachability and components | Edges of the final bodies | In full on integers |

An edit can add or remove a call and so change whether an *unchanged* spec is recursive. That spec then becomes or stops being a candidate
for inlining in all its callers. The recursion bit is not monotone for this purpose: more edges mean more recursion and fewer candidates.

### 2.7 Global optimization

| Step and entry point | Class | Reads outside the node | Form |
|---|---|---|---|
| Wrap top-level functions. `MonoOpt/GlobalOptimize.elm:450`, `:601` | Per-spec map that can create a `_caf` spec | Nothing; but callers' references are redirected | Changed nodes, then callers of a spec whose `_caf` appears or goes |
| `Staging.regroup` (`MonoOpt/Staging.elm:46`), `LetGroup` (`MonoOpt/LetGroup.elm:407`) | Per-spec maps | Nothing | Changed nodes |
| Member arity. `MonoOpt/MemberArity.elm:74`, `:192` | Per member: set union of parameter counts. If no closure has the member, consensus over all specs of a global | All closures; all specs of a global | Support counts per member and per global. The verdict is not monotone |
| Which closure a call reaches. `MonoOpt/AbiCloning.elm:888`, `:393`, `:732`, `:3058` | Per member: layout groups, an election by (owner symbol, ordinal), consensus on capture types and body print | All closures of the member | Decide touched members again, then forward to calls whose type names the member |
| Calls to a member without a closure. `AbiCloning.elm:3426`, `:3526`, `:3676`, `:1161` | Uniqueness over the specs of a global; for kernels an election by least symbol | All specs of that global, by exact type | Index global → specs and global → calls that asked |
| Call staging. `GlobalOptimize.elm:664`, `:1266` | Per-spec map | Three facts of each callee: its model, root arity, body arities | Forward from a changed callee fact |
| CSE. `MonoOpt/Cse.elm:264` | Per-spec map in the default mode; its names restart for each node | Nothing | Changed nodes |
| Purity. `MonoOpt/CsePurity.elm` | Greatest fixpoint over references | A spec's forward closure only | Can be left out by default, see below |
| Hoist constant data. `MonoOpt/CafHoist.elm:304`, `:421`, `:894` | Union by content; numbering and choice by first SpecId; a rank when two contents share a hash | All hoists | Index content → sites with support counts |

*The verdict of `AbiCloning` is not monotone.* Without a closure for a member there is no stamp. The first closure gives one. A second one
that differs removes it. So growth can both create and destroy a stamp.

*Purity has no effect with the default settings* (ARGUED). In data-only hoisting a candidate consists of literals and constructors
(`CafHoist.elm:1632`), and constructor specs are always pure. The analysis is nevertheless computed in every build.

### 2.8 Code generation, units and bundle

| Step and entry point | Class | Monotone? | Form |
|---|---|---|---|
| Facts per spec. `GenerateMlir/SpecFacts.elm:76`, `:106` | Per-spec map, with the shapes of the types mentioned | – | Changed specs, and those that mention a changed type |
| Registry checks and closure names. `GenerateMlir/Backend.elm:217`, `:235` | Uniqueness tests; ordinals per owner | – | Per owner; keep a symbol index |
| Struct returns. `GenerateMlir/StructReturn.elm:331`, `:433` | Candidates are those bound by some `let` in the program (a union). Then a *greatest* fixpoint | Yes | Shrinking inputs: continue by deletion. Growth: solve again |
| Split parameters. `GenerateMlir/ParamSplit.elm:462`, `:514`, `:541` | *Least* fixpoint from the empty table, but it leaves out every spec with a struct return | Only while the struct returns are fixed | Pure growth: continue. Otherwise solve again |
| Hashed workers. `GenerateMlir/HashedSpine.elm:557` | Reachability from the asking calls, then a least fixpoint. The template comes from the first asker | Not as a whole, since it leaves out specs of the two tables above | Solve again; there are 6 askers (QUOTED) |
| Constant thunks. `GenerateMlir/ConstThunks.elm:151` | Memoised walk over a spec's forward closure | Unrelated specs have no effect | Forward from a changed constant body (467 of them, QUOTED) |
| Copyable bodies. `InlineSimplify.elm:200` | Per-spec test and the recursion bit | No | Only callers that use `Bytes.encode` read it |
| List templates. `MonoOpt/ListTemplate.elm:203` | Per-spec map that follows hints through up to two other specs | – | Forward, depth at most two |
| Unit plan. `GenerateMlir/Units.elm:260`, `:153` | Hash bucket of the symbol. The number of buckets is the least power of two that holds the module's specs at 256 a bucket | Threshold | Keep counts per module; only a module that crosses a power of two is divided anew |
| Slices and unit keys. `GenerateMlir/Slices.elm:355` | Per-spec hash of the node, its direct references' rows and some forward closures | – | Forward through "reference → readers" and "type → readers". 45,580 are hashed and a median of 2 change (QUOTED) |
| Emit or reuse units. `Backend.elm:1283`, `:1337`, `:1372`, `:1396`, `:1453` | Idempotent unions over units: types, declarations, managers, symbols | Yes, no inverse | Rebuild from the small unit records, or keep support counts by unit |
| Pool and tail units. `Backend.elm:2164`, `:576`; `GenerateMlir/TypeTable.elm:987`; `GenerateMlir/Functions.elm:100`, `:150` | Sorted union of type descriptors, ports, managers and `main` | Yes | Skip when the hash of the inputs is equal |
| Write the bundle. `GenerateMlir/Bundle.elm:96` | Concatenation with an index | – | Skip when no fragment changed. Otherwise rewrite, or change the format so that it can be patched |
| Sweep the store. `GenerateMlir/StoreSweep.elm:329` | History of the last builds | – | No effect on the output; can run later or rarely |

The 33 fragments without a unit cache are, as far as I can tell from the code, the 32 type descriptor pools and the one link unit
(READ; that these are the same 33 the plan counts is ARGUED).

---

## 3. Hidden channels between specs

### 3.1 Channels the S15 section lists

I found the code behind these and agree with the plan's description of them:

- The recursion bit comes from the call edges of all specs (`InlineSimplify.elm:1606`).
- `StructReturn` depends on callers, through `letCalls` (`StructReturn.elm:331`).
- The exact type of a function's first parameter matters to `matchSpec` (`AbiCloning.elm:3676`).
- Call staging reads `Callee` facts (`GlobalOptimize.elm:1266`).
- `_caf` specs are created that monomorphization never saw (`GlobalOptimize.elm:601`).
- Hoists with equal content were numbered by owner. This is now by content, but not entirely: see N9.
- A body matters to another spec's code only through `Bytes.encode`.

The S15b and S15c modules (`StageFacts`, `StageInputs`, `StageClosures`, `StageWorkers`, `StageReuse`) are not in the current source. So I could
not check the statements that concern only them, such as the closure numbering of `StageReuse`.

### 3.2 Channels it does not list

**N1. Three run tables are written during translation and are not in `Contribution.Part`.** They are "this member is tied to an open
set" (`Engine.elm:2050`), "this constructor spec was used flexibly" (`Engine.elm:2212`) and the port registrations
(`Translate.elm:1226`). The first becomes `lssBlockedMembers`, which stops `AbiCloning` for that member. The second is written by a *caller*
about a *callee*. For ports, the first writer of a key wins. They are kept only in the record's list of writes. A design that
stores `Contribution.Part` and nothing else would lose them without any error. They need support counts for removal.

**N2. Constructor cells are keyed by the bare constructor name and position** (`SettleInputs.elm:286` and following). Two
constructors called `Node` in unrelated modules share a cell. A dependency index built on qualified names would miss that link.

**N3. "Exactly one spec matches" tests** (`AbiCloning.elm:3676`, `:3526`). A call is directed to a spec only if one spec of the
global fits. Adding an unrelated instance of the global can make the choice ambiguous, and removing one can make it unique. In both cases the
code of a caller changes although neither it nor its target did.

**N4. Ties are broken by SpecId** in the merge and in the constructor election (MM:1589, MM:1884). SpecIds depend on whether a
state file was loaded. The code counts such ties (`mergeTies`; `mergeBodiesDiffer` counts merged specs whose bodies differ, where the choice shows in the output). If a tie is ever between two rows that differ, a warm and a clean build can
disagree. I did not establish whether this can happen.

**N5. The polymorphic recursion check follows the first scheduler of each spec** (`Engine.elm:2378` to 2423). That chain
depends on the order of work and on how a warm build starts. A warm failure falls back to a cold build. The opposite case, where a warm build
succeeds and a clean one reports an error, is not excluded by the code I read. It affects errors, not generated code.

**N6. Kernel aliases are one program-wide fact** (`Solver/LssInfer.elm:2846`). A new alias of a kernel function anywhere, even an unused
one, changes the header of the definitions file (`DefFacts.elm:308`) and discards all of it. Aliases that disagree on arity
crash the build, whether or not they are used.

**N7. Erasure is decided per type constructor, not per instance** (`EraseWrappers.elm:808`). One new instance that a kernel sees turns
the erasure off for all instances in the program. Member origins are then rewritten by constructor name.

**N8. Elections that a new spec can win:** kernel forwarders by least symbol (`AbiCloning.elm:1161`), the representative closure of a
member (`:3058`), and the template of a hashed worker by first asker (`HashedSpine.elm:557`).

**N9. Hoisted constants.** If two hoists have the same content key but unequal bodies, both get a rank in their name, so the presence of
one renames the other (`CafHoist.elm:621`). Equality compares raw SpecIds and type variable numbers (`:421`). There is also a limit of
8,192 hoists, beyond which the build crashes (`Pipeline/Steps.elm:1086`).

**N10. The number of buckets of a module** (`Units.elm:153`). One spec more than a multiple `256 × 2^n` moves many of the
module's specs to other units (ARGUED). The output stays correct, but the cost of that edit is high.

**N11. A `_caf` spec joins the unit of its owner only while the owner exists** (`Units.elm:260`). If the owner is pruned, it moves.

**N12. Uniqueness tests look at everything:** symbols (`StableNames.elm:630`), closure kinds (`AbiCloning.elm:3316`), type
descriptor hashes, and interned members including unused ones (`MemberNames.elm:166`). A build that looks only at changed specs
must test new names against a stored index, or it would miss a clash that a clean build reports.

**N13. Numbers that differ between builds:** SpecIds, lambda uids, member ids, and the ids of type variables, lambdas and arrows. They
reach a decision wherever types or expressions are compared with `==`, as in N3 and N9. No stored fact may contain them.

---

## 4. What may be continued from the old solution

| Class | After growth | After removal | Steps |
|---|---|---|---|
| Least fixpoint or reachability, monotone | Continue | Recompute, or delete and derive again | Work loop, live set, prune, constructor shapes, kernel-visible types; split parameters if struct returns are unchanged; the last part of hashed workers |
| Greatest fixpoint, monotone | Solve again: a member dropped earlier may qualify now | Continue by deletion | Struct returns; purity |
| Union without inverse | Add | Support counts or partial aggregates | Settle cells, closures per member, meets, roots, `letCalled`, muTied, ports, managers, type descriptors |
| Election | Compare with the winner | If the winner goes, elect again from stored members | Merge, constructor rows, representatives, forwarders |
| Uniqueness and consensus | Decide the key again | Decide the key again | `matchSpec`, `papResolve`, member arity, `settleVarLambda`, fingerprints |
| Path-dependent | Solve from the start | Solve from the start | Erasure, null words, tagged unions |
| Components | Recompute | Recompute | Recursion bit |
| Threshold, counter | Recompute per module | Recompute per module | Buckets; id assignment |

"Growth" here means that the new equations admit at least what the old ones did. A spec whose own facts change is a removal of the old facts
and an addition of the new ones, so an ordinary edit is seldom pure growth.

`StructReturn` followed by `ParamSplit` shows why each stage's class is not enough. Both are monotone on their own, but the second leaves
out what the first admits. One more live spec can therefore add a struct return and so *remove* a split parameter.

---

## 5. Which steps are cyclic

**One step is cyclic: the work loop.** A finished node schedules the specs it refers to.

**All others go in one direction** (READ for each step in section 2; ARGUED as a whole). The settles change registry types and member
tables but schedule nothing. The merge and the prune only remove. Wrapping and hoisting create specs, but only for later steps. The fixpoints in
sections 2.5 and 2.8 are internal to their pass.

**In an incremental build, data can still be demanded backwards.** A changed late decision can require code for a spec that
was going to be skipped, and that needs its node from an earlier stage. The sources of such demands are:

- a changed representation of a type → nodes that mention it;
- a changed stamp or member arity → calls whose type names the member;
- a changed struct return, split parameter, thunk or template → callers;
- a changed recursion bit or summary → callers that inline;
- a changed bucket count, or one changed spec in a unit → all other specs of that unit;
- a merge class with a new representative → a spec that was dropped before.

All of these run forward along the stages. A worklist ordered by stage would therefore handle each spec at most once per stage, provided that a
skipped spec's node can be fetched and brought up to date at that stage. This is the point where S15c repeated whole rounds instead.

---

## 6. The front: what is whole-program only by implementation

**Everything in section 2.1 is.** The merged graph is a disjoint union, the pre-mono passes are per definition, and the id counters could be
per module.

**Bodies of unchanged modules need not be loaded when none of their specs is translated.** The best evidence is `DefFacts.elm`: it
already accepts a module's stored facts when the artefact hash and one joint hash of the foreign interfaces are equal (READ, `:212`,
`:623`). So those facts are a function of the module and of small interfaces.

After the loop, these reads of typed definitions remain (READ):

- the declared arity of a member's global (MM ~2390, `LssInfer.elm:2665`);
- whether a global stands for a constructor, through at most 8 aliases (MM ~6087);
- type declarations, for constructor shapes, kernel-visible types and translation;
- reports, which are off by default.

All are of interface size. Four things stand in the way today:

1. The state file and the definitions file are read and imported whole.
2. Dense ids for globals come from the sorted list of all names.
3. The kernel alias table covers the whole program (N6). It should become a per-kernel fact, stored per module.
4. The tables from lambda ids to their holders are built by walking all nodes when something is translated.

---

## 7. The brief's hypotheses

**H1 (cut off an unchanged build before any whole-program pass): supported, with conditions.** All inputs I found come from the artefact
bytes, the packages, the settings, the compiler and the entry point. Failure checks are functions of the same inputs, so an
earlier success carries over, apart from N5. The conditions are:

- The output file must still exist and be intact.
- Builds that ask for reports or statistics cannot be cut off.
- A comment or a moved line changes source positions. I infer that it changes the artefact bytes; I did not test this. `BodyHash.elm` leaves
  positions out of a definition's hash, and `Slices.elm` leaves them out of a spec's. So a second cut-off on definition hashes should catch such edits.

**H2 (go forward through a reverse index): supported.** Every decision here has a natural key: type, member, global, constructor
name or callee. Section 2 names it. The index must follow those keys exactly, including the bare constructor names of N2.

**H3 (shards with random access): supported in need, blocked by numbering.** As long as stored facts contain SpecIds or member ids that
belong to one run, a shard cannot be used without translating it. Stable keys in the files come first.

**H4 (fixpoints or unions over small contributions): right about size, incomplete about kind.** Elections, uniqueness and consensus tests,
thresholds and three path-dependent solvers do not fit. Each can still be decided again from small stored inputs.

**H5 (growth safe, shrinkage not): true only for the least fixpoints.** See section 4.

---

## 8. Where the groundwork document is out of date

- Dead nodes no longer supply closures to the settles.
- The merge representative is the least filing key, not the least SpecId.
- `AbiCloning` elects by symbol and ordinal, not by SpecId.
- Names created by the inliner and by CSE restart in each node.
- The pass limit of `ParamSplit` is gone; it now crashes if it does not settle.
- Hoists are named by content, not by owner.
- Symbol clashes crash; they are no longer ranked. Clashing hoists still are (N9).

---

## 9. What I could not settle

1. Whether a SpecId tie (N4) can occur between rows that differ. The existing `mergeTies` count on real programs would tell.
2. Whether a warm build can succeed where a clean build reports polymorphic recursion (N5).
3. How often the path-dependent solvers would really give another answer if continued. I showed that the code allows it, and built no example.
4. How large the reverse indexes would be, and what they cost to maintain. Nothing was measured.
5. I did not read the companion documents A to D of the groundwork, and I did not read the settings of development mode pass by pass.
