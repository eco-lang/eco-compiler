# t9-reads: one logged interface for all reads of the late passes

**Question.** Can every read that the passes after monomorphization make outside the spec they rewrite go through one logged interface, and what is the complete list?

**Marks.** M measured, R read in code, E estimated. All runs: P machine (container, Xeon 6521P, 24 CPUs, 15 GB), tiny programs, one run each. No timing was taken.

**What I did.**
1. Read all passes and tables. Result: `READS.md` beside this file.
2. Wrote small two-build programs and compared the slice hash of every spec before and after an edit, built clean (`cases/gen.py`, `cases/gen2.py`). Compiler: `inv/t1-load/q/bin/today`, whose source equals `/work/compiler/src`.
3. Ran the same programs, and all of `test/relations` in both directions, through the stage-3 prototype: base, edit, skipping build, against a full build of the same source (`cases/pm.py`, `cases/pmrel.py`). Binary: `inv/t5-stage3/bin/proto`. The code quoted below is from `pm/src`; `Partial.elm` there and the copy t5 started from are equal, but I did not check that the binary has no other change.

## 1. Findings

### 1.1 The prototype keeps old code when a function that was inlined away is edited (M)
Program `inlined-alone`: `Lib.inc x = x * 3 + 1`, called in a loop of `Bas`. It is copied into `Bas.loop` and dropped. Edit `3` to `5`. The skipping build's output is **byte for byte the output before the edit**; the full build differs.

| Program | Edited function | Skip = full? |
|---|---|---|
| `inlined-alone` | the module's only function, inlined and dropped | no, = old output |
| `inlined-beside` | the same, the module keeps another function | no, = old output |
| `inlined-twice` | inlined through two modules | no, = old output |
| `cross-meet`, `cross-meet-alive` | an alias, inlined and dropped | no, = old output |
| `ctor-chain`, `erase-ambiguous` | `go`, inlined into `main`'s list and dropped | no |
| the last two with `go` kept alive (`-alive`) | | yes |
| `relations/hollow` forwards, `knownbytes` forwards | | no, = old output |
| `relations/hollow` backwards | | no |

*Cause (R):* offers are stored in the part, and a part lists only specs that have a slice. A dropped spec has none. `Partial.elm:1702` compares with `Maybe.withDefault o (Dict.get n stored)`: no stored offer counts as "unchanged". This is rule 3's fault, in the code that was to enforce the rule.
*For the two `relations` programs the cause is an inference* from the same pattern; I did not trace them.
*In the plan:* "Offers: for each spec" can be read as covering this, but only the Graph line says "also for specs that the second prune removed", and no test edits such a function. On the workload the index has 55,596 spec rows and the parts 44,646 specs (M, from the pm logs), so up to about 10,950 rows have no offer; how many of them were ever copied I did not count.
*Why 26 of 27 edits passed:* presumably none changes only such a function (E, not checked).

### 1.2 A read that no fact and no rule of the plan covers (M)
`Lib.sub : Int -> Int -> Int` becomes `Lib.sub : number -> Int -> Int`, body unchanged.
- `prefix-fixed`: `Bas` passes `Lib.sub n` to `Mid.run`. The slice of **`Mid_run`** changes (parts c1 and c4). The slices of `Lib_sub`, of `Bas_go` and of all others do not.
- `prefix-fixed-map`: the same given to `List.map`. The slice of **`List_map`** changes, in elm/core, and `Bas_go`'s c4.
- In both, the skipping build gives the old output, the full build another.

*Cause (R):* `prefixIsFixed` (`Solver/Monomorphize.elm:5814`) asks the declared type of the global behind a lambda-set member. The answer goes into `OriginPap`'s last field and decides in `AbiCloning.elm:3732` whether a call is direct.
*The existing check cannot see it either:* for `prefix-fixed` all rows of the stage dump (loopCheck bit 128) are equal before and after (M). `StageDump.elm:680` drops the field: `OriginPap home name n _`.
*Not checked:* whether the old code would also run wrongly, or is only different.

### 1.3 The other programs
Same output in both builds: `arity-set`, `arity-chain`, `member-arity`, `member-body`, `caf-gained`, `sret-chain`, `psplit-chain`, `known-ctor`, `inline-stops`, `hoist-user-goes`, `const-changes`, `fusion-body`, `list-callback`, `instance-dies`.
`relations`: 31 programs, both directions, 62 runs: 59 same, the 3 above different.
`erase-pass` differs for another reason (M): `Box` stops being erased, the wrapper `Elm_Kernel_List_cons_$_2613869031286127` is no longer used, and its unit `synthetic#0` is replayed with it. The redone specs are all right; the output has one dead function too many. This is rule 5, for a kind of spec the rule does not name (made after monomorphization, in a `synthetic` unit).

## 2. Reads the plan does not cover, or does not name

| # | Read | Can it change output after a small edit? | Smallest example |
|---|---|---|---|
| 1 | declared type behind a member (A5, D6) | **yes, M** | 1.2 |
| 2 | offer of a spec that is copied and then dropped (C1) | **yes, M in the prototype**; plan text ambiguous | 1.1 |
| 3 | dead kernel wrapper in a `synthetic` unit (A9, rule 5) | **yes, M**, dead code only | `Box String` gets a second field, `List.map` over it |
| 4 | callee of a list template through up to two more bodies (E11) | likely, R. All these specs are in elm/core `List`, so it matters where `List` has several units, as in the workload. A candidate for the unexplained `List.map` of `x12-e4`, not verified | none: `list-callback` came out right |
| 5 | all specs of a global, for arity (D4) | possible, R | none found |
| 6 | blocked member, `muTied` (A7) | possible, R. The prototype stores it; the plan must say so | `relations/tied` came out right |
| 7 | a meet made from two parts (B1) | possible, R: the callee's part changes, the caller's adds should too | none found |
| 8 | `calledHomes` edges, in no node (A9) | possible, R. The prototype handles it; Graph omits it | none |
| 9 | "first wins" by order: shape collision (B5), hashed template (E10) | possible, R | none |
| 10 | name clashes and the crashes that report them (A10, A11) | practically never | none |
| 11 | any singleton member at all (D12), main's package (C6) | practically never | none |

"None found" is not "cannot happen".

## 3. Is one interface feasible? Yes
**Why (R).** The late passes read other specs almost only through tables that are built once from per-node facts (`summaryOf`, `knownCtorOf`, `calleeOf`, `signatureOf`, `MemberArity.factsOfNode`, `SpecFacts.factsOfNode`, `RepresentationChoice.factsOfNode`). `READS.md` has 55 questions at about 120 sites, but they go through about 30 tables. `Layouts` with its guard already is such an interface for types: about 14 sites name their reader, and an uncovered read crashes.

**What is hard.** 27 of the 55 questions are about things S does not mention: members, all specs of a global, liveness, cycles, callers. A log of "which spec did I read" is not enough. The aggregate itself must be the key ("arities of m"), answered from the index.

**The work loop's mechanism** (`Engine.noteRead` 285, `ReadSet.guardFor` 159, `Engine.allowed` 269): notes in threaded state, filed per spec, a crash on an uncovered read under a check bit.
- It has only 3 to 4 explicit note sites, since most reads are derived from the definition.
- The idea and the guard carry over; the code does not, since its facts are about definitions and demands.
- Its files (ReadSet, SpecState, LoopCheck, StaleCheck, DefFacts) have 6,852 lines together, much of it checks and storage. I did not measure what it costs at run time.

**A trap for a threaded log (R).** Several inliner helpers return `Maybe ( expr, ctx )` (`tryLoopify`, the forwarding helpers). On `Nothing` the caller goes on with the old `ctx`, and the notes are lost: exactly the negative answers. The caller must note the question before the call.
Three passes thread state (inliner, ABI cloning, code generation). Annotation, `KnownCtorCase`, the erasure rewrite and the hoisting predicates do not; there the questions follow from S's visible references and can be collected by a walk before the pass.

## 4. Sketch

```elm
type Answer a = Known a | Absent | NotLoaded

type Question
    = OfSpec Symbol SpecView      -- Body, Arity, Ctor, Staging, Split, Signature, Params, Forwards,
                                  -- Thunk, Sret, Psplit, Template
    | OfType TypeKey TypeView     -- Layout, Erased, NullWord
    | OfMember MemberKey MemberView -- SoleHome, Arities, Groups, Origin (with held count and fixed), Blocked
    | SpecsOf GlobalKey Purpose   -- the one that fits a layout, arities
    | InGraph Symbol GraphView    -- OnCycle, Live, HashedWanted, UsersOf
    | OfModule ModuleKey          -- number of specs
```
- **In a skipping build:** loaded: computed from the node. Known from stored facts: the stored answer. Otherwise `NotLoaded`, and the name goes on the list for the next round. `Absent` only if the index of ALL specs says so. No function takes a default; that is what failed in 1.1.
- **The log is the stored asks:** per part, the set of (question, hash of the answer), `Absent` included. Hashing the *answer* and not the source gives early cut-off.
- **Offers go away as a separate thing to get right:** whatever was asked has an answer to compare, also for a dropped spec.
- **Making a missed read impossible:** a pass gets S's node and an opaque `Facts` value, not the `MonoGraph`. About 39 functions of the pass modules take a graph today. The array is then not in scope, so the Elm type checker does the proof. What it cannot prove is that a fact *inside* `Facts` was built from one node only; for that, builders take one node, and aggregates list their contributors.
- **Dry run:** under a check bit, `Facts` holds only what the part's stored asks name. Any other question stops the compiler, as the `Layouts` guard does. Compare slices as well: this check finds missing questions, not a stored answer that leaves something out, such as the `fixed` field.

## 5. Size (all E)

| Step | Files | Sites | Lines |
|---|---|---|---|
| the interface, answers, log, hashes | 1-2 new | - | 800-1,200 |
| inliner, known constructors, homes | 3 | ~12 | 300-500 |
| global optimization, member arity, ABI cloning, hoisting | 5 | ~25 | 500-800 |
| code generation tables behind the interface | ~10 | ~75 | 400-700 |
| representation (uses stored, not finished meets) | 4 | ~8 | 200-400 |
| check mode, fault planting, small programs | 3 | - | 400-600 |

Together about 25 files and 2,600 to 4,200 lines. Part of it replaces work the plan needs anyway (asks, offers, their comparison). The cost at run time is unknown: see section 7.

## 6. Changes proposed to the plan
1. **Facts:** store asks as (question, hash of answer) written by the reading function. Say that every spec of the index has its answers, **also one that was inlined and dropped**.
2. **Rule 3:** add "a missing stored answer is a change, never 'unchanged'".
3. **Rule 4:** the facts of a member are closures, arities, homes, blocked, and its origin *with held count and the fixed flag*. Also add the flag to `StageDump.elm:680`.
4. **Rule 1:** add the callee of a list template to the chained decisions.
5. **Rule 3, index list:** add `MemberArity.globalArity`.
6. **Adds:** store uses and node types, not finished meets, or redo the callers' adds when a callee's node type changes.
7. **Graph:** add the `calledHomes` edges.
8. **Rule 5:** add wrappers in `synthetic` units.
9. **Stage 2:** the check mode of section 4 before the 27 edits. Those edits passed over 1.1 and 1.2.
10. **Test programs to add:** `inlined-alone`, `inlined-beside`, `inlined-twice`, `prefix-fixed`, `prefix-fixed-map`, `erase-pass`, and all `relations` programs in both directions. They take seconds and need no build lock.

## 7. Not done, not verified
- **The optional logging prototype was written but never compiled.** It waited behind about 17 jobs for the build lock and I stopped it. So there are no counts of questions on the workload and no cost of logging. Sources: `P/src` (`noteOn` in `InlineSimplify.elm`, `hintCounts` in `ListTemplate.elm`); switched on with `{"inline":{"raiseAppliedShareMin":-7}}`.
- The list comes from reading. Nothing proves it complete; only the type change of section 4 would.
- The faults of 1.1 and 1.2 were not tried on the compiler's own source.
- **For the other tracks:** `/work/build/compiler/build-kernel/bin/eco` is older than the source (built Dec 27 18:50; 55 source files are newer). My first runs with it gave a wrong answer for `prefix-fixed`. As a compiler to build with it is fine; as "today's behaviour" it is not.

## Files
`cases/gen.py`, `cases/gen2.py` (programs), `cases/pm.py`, `cases/pmrel.py` (through the prototype), `cases/out*/` (sources, slices, logs), `P/src` (prototype, not compiled). They read binaries of t1-load and t5-stage3, and `home/`.
