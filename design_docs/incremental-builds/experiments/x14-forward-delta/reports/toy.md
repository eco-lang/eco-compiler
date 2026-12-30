# A toy global phase for testing incremental algorithms

Track `toy`, 2026-12-27. Marks: MEASURED (I ran it), READ (source, file:line), ARGUED (reasoning, not run). All code is in `/tmp/ic/toy/`.

## 1. Answers

1. **Forward delta is correct in the toy, and its work follows the change.** At 1,021, 9,863 and 47,833 live specs a one-function edit
   touches a median of 117 to 139 facts and rebuilds 1 or 2 specs. Comparing a digest for every spec touches 29,868, 291,314 and
   1,421,471 facts for the same result. (MEASURED, section 6.)
2. **Continuing from the old solution is wrong for removals, and also for some edits that only add.** In the hand-made case of
   section 4.4 the live set grew, no old contribution was lost, and continuing still gives the wrong output.
   The rule "growth is safe" (H5) holds for one fixpoint at a time, with its inputs from earlier stages fixed. It does not hold for the pipeline.
3. **Continuing also gains little.** Putting back to the start only the cycles whose inputs changed costs a median of 0 equation
   evaluations per edit. I recommend never continuing, except for the live set when no edge was lost.
4. **What stays proportional to the program** is small and simple: one hash per module, joining the unit texts, the table of layouts when a layout comes
   or goes, and the full text of a library unit when it gains an instance. Marking and cycle search over the whole graph can be avoided, but are cheap.
5. **Eco's wrapper erasure is not a monotone fixpoint.** It must be solved from the start whenever its inputs differ. Section 5.6 gives
   the theorem in a form that covers it, and the toy has a mode with such a stage.

## 2. The toy compiler

| File | Content |
|---|---|
| `lang.py` | The language and all pure per-spec functions. Each asks for facts through `rd(kind, key)`, which records the dependency |
| `engine.py` | The clean compiler (a), digest comparison (b), forward delta (c) and the naive settings (d) |
| `gen.py` | Random typed programs, 19 kinds of edit, and a shrinker |
| `test.py`, `directed.py`, `mincex.py` | Random testing and planted faults; hand-made cases; search for small counterexamples |
| `scale.py`, `consistent.py`, `pathcheck.py` | Scaling; the model of Eco's erasure loop; check of the path-dependent stage |

It is about 2,900 lines in all, over the size asked for; the compiler and engines are a little over half.

The language has modules with acyclic imports, mutual recursion, generics, custom types, lambdas and higher-order functions. The stages are:

| Stage | What it decides | Kind |
|---|---|---|
| 0 `sig` | Which lambdas each definition can return | Least fixpoint over definitions |
| 1 `rec`, live set 1 | Translation of (definition, argument types with lambda sets), reached from `main` | Reachability (least fixpoint) |
| 2 `er` | Which wrapper types are erased: none that a kernel sees, only with its payload wrapper, and only together with every instance it flows into | Unions, then a greatest fixpoint. In path mode: rounds of removal, as in Eco |
| 3 `b1` | Representation of a spec under the erasure | Per spec |
| 4 `scc`, `cand`, `b2` | Recursion, which specs are small enough to inline, and the inlined body | Cycle test, then per spec with copies |
| 5 live set 2 | What is reachable after inlining | Reachability |
| 6 `rep`, `conv`, `ev` | One representative for equal specs; calling convention per lambda, "unknown" on disagreement; one evaluator per lambda | Elections and a union |
| 7 `sret` | Results returned in pieces along call chains | Greatest fixpoint |
| 8 `split` | Struct parameters passed in pieces, only for specs without `sret` | Least fixpoint, antitone in stage 7 |
| 9 `cg` | Code per spec, one text per unit, one output with a layout table | Per spec, union |

Stages 7 and 8 copy the real structure: `StructReturn.elm:413-434` is a greatest fixpoint, and `ParamSplit.elm:491` leaves out the specs that
stage 7 promoted before it iterates upwards (READ).

**Variants.** (a) Clean. (b) Digest comparison for every spec, as S15c did. (c) Forward delta: `c-local` finds dead specs and cycles only in the affected
region, `c-mark` marks and searches the whole graph, and `c-shuffled` processes work in random order. (d) Naive continuation: `d-reeval` evaluates
again from the old values, `d-join` never takes a value back, and `d-only-X` continues only decision X. `refcount` is one more wrong algorithm.

**The oracle is separate code.** The clean compiler uses round-robin fixpoints and another cycle algorithm (Kosaraju), and shares only the per-spec
functions with (c). A build passes if the output, every stored table and every reverse index are byte-identical to those of a clean build. Between
builds the state goes through serialization, so nothing survives by aliasing.

## 3. Tests

### 3.1 Cases run, and what was run after the last change

**Final code.** The last change to any engine, generator or test file was the one that added the cycle faults and the path-dependent mode. After it I recorded
checksums (`trash/final.sha`) and ran everything below. The checksums still match. (MEASURED, `campaign2.sh 6`.)

| Setting, on the final code | Edits per cache | Builds | Full sequences | Failures |
|---|---|---|---|---|
| `c-local` | 25 | 32,240 | 1,340 | 0 |
| `c-mark` | 25 | 50,412 | 2,092 | 0 |
| `c-shuffled`, random order of work | 60 | 57,273 | 991 | 0 |
| `c-local` with path-dependent erasure (`PATHER=1`) | 25 | 31,766 | 1,323 | 0 |
| **Total** | | **171,691** | **5,746** | **0** |

- The digest variant (b) ran beside the two `c-local` rows on every edit, 64,006 builds, and was equal to clean each time.
- A sequence is one cache taken through all its edits. An edit whose program does not compile is skipped; there were 6,644. So a sequence has at most the number of edits shown.
- `c-mark` was not run together with the path-dependent mode in the campaign.
- The fault table (3.3) and `directed.py` ran on the final code just before the checksums were taken. `directed.py` passed in both erasure modes.
- The scaling runs (section 6) used the final code: 4 runs of 107 edits, each equal to a clean build at the end.
- The table in 4.5 and the examples in 4.1 to 4.3 come from versions before the last change, which did not touch the naive settings outside path mode.

**Earlier runs on earlier versions of the code** (they support the same conclusion but are not evidence for the final files):

- 186,008 builds, no failure. One of its 36 processes produced no output. I reran it and found it stuck in the random program generator (nested struct
  literals), before any engine code.
- 21,936 builds in random order and 23,517 as a regression run, no failure.

### 3.2 Do the tests reach the hard situations?

My first 14,700 builds passed and proved little: programs averaged 9 specs, and some decisions almost never moved. I changed the generator three
times after measuring which decisions existed and moved.

In the 171,691 final builds, a decision about something that existed both before and after the edit changed this often:

| Decision | Builds | | Decision | Builds |
|---|---|---|---|---|
| Live set 1 | 47,094 | | Evaluator of a lambda | 5,144 |
| Live set 2 only | 9,795 | | Signature | 4,299 |
| May be inlined | 17,519 | | Split parameters | 1,435 |
| Erasure | 8,661 | | Representative | 1,198 |
| Calling convention | 5,943 | | Structured return | 625 |

An unchanged spec joined a call cycle in 1,290 builds and left one in 1,123. The verdict "may be inlined" flipped with it in 416 and 443 of these.

**Call cycles and unchanged specs.** The engine handles this. Cycle membership is a fact of its own. When edges change, the cycles through the
changed specs are searched again. A spec whose membership flips has its "may be inlined" verdict decided again, even if it was not translated
again, and the verdict is forwarded to its readers. Before this follow-up I had no test that separated the two directions. I added counters and two faults:

| Fault: forget unchanged specs that ... | Caught after |
|---|---|
| ... left a cycle (`scc:opened`) | 149 builds, in the output |
| ... joined a cycle (`scc:closed`) | 150 builds, in the output |

The smallest case has the shape the other track reported. `main` calls `f1`, and `f1` calls `f0`. The edit makes `f0` call `f1`. `f1` is not translated again, but it
is now recursive and may no longer be inlined into `main`.

### 3.3 Planted faults

Every kind of dependency edge was dropped, one at a time, and structural steps were broken. On the final code **all 33 faults were caught by the random tests**
(`trash/faults_final2.txt`), 32 of them also by the output alone. The remaining one (`read:fl:rep`) changes the output in a hand-made case (`directed.py`).

| Group | Faults | Builds until caught |
|---|---|---|
| Translation reads: body, annotation, signature, type | 4 | 2 to 423 |
| Own previous stage changed (`b1`, `b2`, `fl`, `cg`) | 4 | 2 to 3 |
| Erasure, inline verdict, representative, `sret`, `split`, convention, evaluator not forwarded | 8 | 2 to 2,418 |
| Signature callers, annotation read by the signature stage | 2 | 271 and 1,261 |
| Fixpoint inputs or propagation dropped (`er`, `sret`, `split`) | 5 | 23 to 2,953 |
| **Later stage not told that an earlier decision changed (`split:sret`)** | 1 | **5,334** |
| Old contribution not taken away (erasure, convention, layouts) | 3 | 2 to 6 |
| Cycle step off, or one direction forgotten | 3 | 0 to 150 |
| Election keeps its old winner | 2 | 267 and 354 |
| Changed unit not assembled again | 1 | 0 |

**The rare one is a warning.** `split:sret` was missed in two other runs, of 10,035 and 6,941 builds. A gate of 26 or 74 edits, as in part 05, would very probably not see such a
fault. Eco needs hand-made cases for each edge between stages, besides random edits.

### 3.4 Errors the tests found in my own engine

- **A dying record can demand impossible keys.** I translated old records again before knowing whether they were still live. One of them called a definition whose
  signature had changed, and asked for a key that does not compile. Such a failure may count only if the spec turns out to be live. The simpler cure is to
  discover from `main` and translate only what is reached.
- **A stale key can have the wrong number of arguments**, with no error unless it is checked.

## 4. Counterexamples for the naive variants

`mincex.py` and `directed.py` print these in full.

### 4.1 Removal: a function that keeps itself alive

```elm
f x  = f 0          -- the edit changes only main
main = f 1     -->     main = 0
```

Reference counting keeps `f`, because `f` still refers to itself. A clean build has only `main`.

### 4.2 Removal: a group of types that block each other

Two boxes with different lambdas flow together, and a kernel sees the result. So none of the three instances of the wrapper may be erased. The edit removes
the kernel call. Each instance is now blocked only by the others. Continuing leaves all three boxed, and a clean build erases all three.

**The old solution passes a consistency check in both cases: it is still a fixpoint of the new equations, but not the right one.** So "check that the old answer still fits" is
not a valid test for reuse.

### 4.3 Additions in the source that are not growth in the equations

- *Renumbered lambdas.* Adding `let x1 = \g -> 0 in` in front of an existing lambda makes the name `f0/0` mean the new lambda. The old set `{f0/0}`, joined with the new
  `{f0/1}`, gives two members, and a direct call becomes an unknown one. Any added lambda does this to those after it in the same definition.
- *Lost evidence.* Wrapping a struct argument in a `let` hides the constructor from the call site, and the parameter may no longer be split.

### 4.4 True growth, and still wrong

```elm
f p n = case p of S a b -> if n then f p a else ...    -- splits p, and calls itself with p
h x   = S (case B x of B y -> y; _ -> <long>) 1        -- small only while the wrapper B is erased
g x   = KERNEL (B x) + ...
main  = f (h 3) 1            -->            main = f (h 3) 1 + g 5
```

Adding the call of `g` keeps every old spec, and adds to `main` without taking anything away. The chain is: a kernel now sees `B Int`, so `B` is not erased, `h` becomes too large to inline, `main` no
longer shows a struct at the call of `f`, and the only outside reason to split `p` is gone. But `f` calls itself with `p`, so the old answer supports itself. A clean build has no split.

Each fixpoint is monotone in its own unknowns. The pipeline is not monotone in the live set.

### 4.5 Which decision fails when it alone is continued

| Continued | Removals | Any edit |
|---|---|---|
| Live set 1, live set 2 | Fails | Fails |
| Erasure | Fails | Fails |
| Split parameters | Fails | Fails, also on true growth (4.4) |
| Signatures | Not seen in 3,200 builds | Fails |
| Structured returns | Not seen in 1,900 builds | Fails |

"Not seen" is not "safe": the last two also fail in principle, by the same argument. `d-reeval` failed only where the unknowns form a cycle; `d-join` fails without one.

## 5. The correctness argument

### 5.1 One fixpoint

Let the unknowns `x_1 .. x_n` take values in lattices of finite height, and let `F` be monotone. *Chaotic iteration* replaces one or more `x_i` by `F_i(x)`, in any order that is *fair*, meaning that no
unknown whose equation is violated is left out for ever.

**Lemma 1 (order does not matter).** From the bottom, every fair order ends at the least fixpoint `lfp F`.
*Proof.* Every iterate stays below `lfp F`: if `x <= lfp F` then `F_i(x) <= F_i(lfp F) = (lfp F)_i`. From the bottom the iterates only rise. Finite height and fairness make them stop at a fixpoint, which is at least
`lfp F`, so it is `lfp F`. For greatest fixpoints, turn the order round. Integers, sets and "known, else unknown" all have finite height here.

**Lemma 2 (legal starting points).** Every fair order from `s` ends at `lfp F` if `s <= lfp F`.
*Proof.* The iterates stay below `lfp F` as before. Run the same order from the bottom: it stays below the run from `s` and reaches `lfp F`, so the run from `s` is squeezed onto it.

- The condition for reuse is therefore **`x_old <= lfp F_new`**. Continuing with a join needs exactly this. Continuing by evaluating again also succeeds from any start where the unknowns do
  not depend on each other in a cycle.
- `x_old <= F_new(x_old)`, or even `x_old = F_new(x_old)`, is **not** enough (4.1, 4.2).
- `F_old <= F_new` at every point is enough, since then `lfp F_old <= lfp F_new`. For reachability it means that no old live spec lost an edge. This is what "growth" has to mean.
- A worklist must begin with every unknown whose equation changed.

**Lemma 3 (repair by cycles).** Take the strongly connected components (SCCs) of the unknowns in dependency order. If an SCC has a changed equation or a changed input, put it back to the bottom and solve it. Otherwise keep it. The result is `lfp F_new`.
*Proof.* By induction over the order. The inputs of an SCC are final, so its values are the least fixpoint of a system that depends only on its equations and those inputs. If neither changed, the old values are that fixpoint. This also
allows stopping early, when an SCC that was solved again comes out as before.

### 5.2 Which phases are monotone in the live set

| Quantity | When the live set grows |
|---|---|
| Live set, for fixed records | Monotone in itself |
| Types seen by kernels, flows between types, layouts, lambda homes | Grow |
| Convention per lambda | Rises: none, known, unknown |
| Erasure of a given type | Falls (path mode: either way) |
| Cycle membership of a spec | Unchanged by other live specs. It depends on the spec's own forward closure, so it flips when an edge anywhere in that closure changes |
| "May be inlined" | Falls with erasure and with new cycles |
| Edges after inlining, live set 2 | Either way |
| Elected representative, evaluator | Moves to a smaller name |
| Structured returns | Either way, through inlining |
| Split parameters | Rise with call sites, fall with structured returns |

### 5.3 Deletion

- **Live set.** Let `T` be the targets that lost an edge, `S` the old live set plus everything newly reached, and `C` the part of `S` reachable from `T`. Everything in `S` outside `C` is live: take an old path to it from `main`. If an edge of the
  path was lost, the part after the last lost edge puts it in `C`. Inside `C`, exactly those reachable from `main` or from outside `C` are live. This is the local method of `c-local`. A full mark needs no argument.
- **Unions.** Each entry has a count of the live specs that add it. Counts can be subtracted exactly, and the union is the set of entries with a count above zero. A bare union cannot be reduced.
- **Elections.** Keep all candidates, not only the winner.
- **Fixpoints.** Lemma 3. Counting is not enough here, for the reason in 4.1.

### 5.4 Composing stages

Let stage `i` compute `x_i` from the program and from `x_1 .. x_(i-1)`, and let it be a fixpoint in its **own** unknowns only. It need not be monotone in the earlier results. By induction every `x_i` has one meaning. The condition is that no stage reads the
result of a later one. In an incremental build this gives one rule: **the change set of stage `i` must be complete before stage `i+1` starts.** One worklist over several stages breaks it, because split parameters may act on a structured return that is later withdrawn.

### 5.5 Theorem: incremental equals clean

*If assumptions A1 to A11 hold, then after any sequence of edits the output and the stored state equal those of a clean build.*

*Proof.* By induction over the builds and, within one build, over the stages. Assume all earlier stages are equal to clean. A per-spec result that is not rebuilt read only facts whose values are the same, so by A1 to A4 it equals what a clean build computes. The live set is right by 5.3, so by A5 and A9 the inputs of
every decision are equal to clean. The decision is right by Lemma 3 for a monotone stage (A6), by A8 for an election, and by 5.6 for any other deterministic stage. Its changed values are forwarded to all their readers. By A7 nothing earlier depends on them. By A10 the next build starts from a state equal to clean.

| Assumption | How to check it in Eco |
|---|---|
| A1. A per-spec result is a function of its key and of the facts it reads | Translate each spec alone in a fresh engine and compare. Shuffle the work order |
| A2. Every fact read is recorded, including "absent" and defaults | Read only through recording accessors. Then change one fact at a time and see that every changed record was flagged. Drop each edge kind as in 3.3 |
| A3. A fact's name has no run-wide number in it, and all use of the named thing goes through facts | Scan stored state for ids. Build with shuffled numbering and compare bytes |
| A4. Values that compare equal are equal | Hashes wide enough; a mode that compares full values |
| A5. A decision sees specs only through stored contributions, in any order | Decide from the stored lists reversed and without repeats (`repr.validate` does this for representation), and compare with the decision from the nodes |
| A6. A fixpoint stage is monotone in its own unknowns | Test on random pairs of tables that a smaller table admits no more. Solve in several random orders. **Fails for erasure, null words and tagged unions: use 5.6** |
| A7. No stage reads a later one's result | Give each stage only the tables of earlier stages, by type |
| A8. Elections use a total order on stable names over all live candidates | Remove the winner and compare with clean. SpecId ties are a risk (passes report, N4) |
| A9. What is taken away is exactly what was added | Store the contribution, do not compute it again. Compare the counts with a recount in a verify mode |
| A10. The old state is that of a clean build with the same compiler and settings, and is written atomically | A stamp, a new generation per build, and a verify mode over long edit chains |
| A11. The build ends, and fails only for reasons that depend on the live set | On any failure run a clean build and report its result. Check limits on the live set too, or an incremental build could succeed where a clean one fails |

### 5.6 Stages that are deterministic but not monotone

**Lemma 4.** Let a stage be any deterministic function `x = f(I)` of an input value `I`, in a form that does not depend on order. If `I_new = I_old`, keeping `x_old` is correct. Otherwise running `f(I_new)` from its own start is correct. In both cases forward the values that differ.
*Proof.* It is a function.

With this lemma in place of Lemma 3 the theorem holds for such a stage. Three things are **not** allowed: continuing from the old answer in either direction, solving only the affected region, and changing the solver's order or rounds. The work is one comparison of `I` per build,
which the support counts give without reading the whole input: `I` differs exactly if some count went from or to zero, or a declaration changed. A changed `I` costs one solve over the types, not over the specs.

**Eco's erasure is such a stage.** `consistentWith` (`EraseWrappers.elm:518-576`) removes, in rounds, the types that take part in a conflict (`mixed` at 545, `kindClash` at 552). It is on by default (`Config.elm:1196`) (READ). I modelled its rule in `consistent.py` (MEASURED on the model, 20,000 random instances):

| Property | Instances where it fails |
|---|---|
| A round is monotone | 7,934 |
| The result does not depend on the schedule | 6,185 |
| Continuing after one more meet gives the same result | 3,512 |

The smallest case has `W1 Float` and `W2 (W1 Float)`, each also seen as a type variable. In rounds both are dropped. If `W1 Float` is dropped first, `W2` survives. The passes report argued this from the code and had no example. This is an example for the
model; I did not find out how often real programs contain it. Null words and tagged unions I did not model.

**Tested in the toy.** With `PATHER=1` the toy's erasure uses a rule of this kind. Among 1,500 random programs its answer differs from the greatest fixpoint in 444, and in 386 a smaller start gives an answer that is not contained in the full one. "Compare the inputs, else solve from the start" passed every
build (3.1). Continuing it fails (`trash/cxp_grow.txt`), though the small case found there is again a renumbered lambda.

## 6. Scaling

Programs of 76, 751 and 3,601 modules. 100 edits of one function each, one after the other on one cache; entries are median / maximum. (MEASURED, `scale.py`; (b) was measured on one edit per size.)

| Live specs | 1,021 | 9,863 | 47,833 |
|---|---|---|---|
| **Facts touched**: (a) clean | 36,009 | 351,461 | 1,711,479 |
| (b) digest for every spec | 29,868 | 291,314 | 1,421,471 |
| **(c) forward delta** | **116.5 / 546** | **139 / 751** | **120.5 / 1,007** |
| **Units read**: (a) and (b) | 76 | 751 | 3,601 |
| (c) | 1 / 4 | 1 / 3 | 1 / 5 |
| **Specs translated**: (a) | 1,021 | 9,863 | 47,833 |
| (b) | 1 | 1 | 3 |
| (c) | 1 / 12 | 1 / 7 | 1 / 8 |
| **Code generated for**: (a) | 625 | 5,969 | 29,381 |
| (b) | 1 | 2 | 4 |
| (c) | 2 / 15 | 2 / 8 | 2 / 14 |
| **Fixpoint equations evaluated**: (a) and (b) | 3,371 | 40,542 | about 244,100 |
| (c) | 0 / 13 | 0 / 10 | 0 / 247 |
| **Integer graph steps**: (a) and (b) | about 5,260 | about 50,770 | about 246,980 |
| (c), local search | 8 / 546 | 14.5 / 1,582 | 7 / 494 |
| (c), whole graph (`c-mark`) | not run | not run | 91,480 / 247,525 |
| **Specs in the units assembled again** (c) | 7 / 133 | 8 / 1,034 | 7 / 4,886 |

Other edits in (c) at 47,833 specs: a library function (4 edits) touched 6,402.5 / 28,211 facts and generated code for 288.5 / 643 specs in up to 503 units. A field added to or removed from a type (3 edits) touched 212 / 217.

**Reading it.**

- Work follows the change in (c) and the program in (b). Both rebuild the same few specs, so S15c's result is reproduced: a good choice of specs, and bookkeeping over everything.
- The numbers are counts. They do not include the cost of loading an index from disk. The claim for Eco holds only if facts and reverse indexes sit in a store with random access (H3).
- **Library functions are different.** An edit there reaches every instance, so work follows the affected part, which is large. This is not overhead.

**What is still proportional to the program**

| Part | At 47,833 specs | Remedy |
|---|---|---|
| Module hashes | 3,601 | The build system already knows which modules changed |
| Joining unit texts into one output | 3,601 units, not counted in the tables | Keep the output as one file per unit, or patch in place |
| Layout table, only if a layout comes or goes | about 4,300 entries | One part per unit |
| A library unit that gains or loses an instance | up to 4,886 specs assembled | Split the units of widely used generics, or place instances with their users |
| Full mark and cycle search, only in `c-mark` | up to 247,525 integer steps | Not needed: small beside everything else, and simpler to trust than the local form |

## 7. The hypotheses

| | Verdict from the toy |
|---|---|
| H1 cut-off when nothing changed | Holds trivially: no changed module hash, no further work |
| H2 forward through a reverse index | Supported (section 6) |
| H3 facts sharded per unit | Supported by counts: median 1 unit opened. Disk cost not tested |
| H4 fixpoints or unions over contributions | Mostly. Elections and path-dependent stages are neither, and need A8 and 5.6 |
| H5 growth may continue, removal may not | True for one monotone stage with fixed inputs. **False for the pipeline** (4.4), and "growth" in the source is not growth in the equations (4.3) |

## 8. Limits

- The toy's per-spec functions are small and record their reads by construction. In Eco, complete read sets (A2) are the largest risk, and the toy says nothing about whether they are complete.
- It has no spec budget, no ports, no constructor cells keyed by bare name, and no "exactly one spec matches" test (passes report, N2 and N3).
- Random programs are small. The scaling programs are regular: about 9 functions per module, each calling nearby modules and two library modules.
- The clean and delta engines share the per-spec functions. A fault there makes both wrong in the same way. That does not matter for "incremental equals clean", but the toy's output is not checked for meaning.
- The largest programs were compared with a clean build only at the end of their edit sequence.
