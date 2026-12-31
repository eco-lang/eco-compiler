# t3-fixpoint: do the iterations meet the chaotic iteration theorem?

**M** = measured (P machine, one run each), **R** = read in the source, **E** = estimated, **A** = proved by argument here.

## What was asked
Which whole-program computations from monomorphization to code generation are fixpoints; which may be started from an old answer; which can lose a result when something is added elsewhere; what the prototype's rounds converge to; how to settle `$sret` and `$psplit` again; where the present compiler wastes rounds.

## Answer in short
- `$sret`, `$psplit`, liveness, kernel-visible types and the work loop are true fixpoints of monotone functions: order is free, and they can be solved again from the start.
- Wrapper erasure and the inliner are not. Tagged unions are one step and no iteration. The settle passes are four single sweeps whose order counts.
- The rounds end, and at a solution of all equations; it is the clean one only if the cyclic decisions are solved outside, from their start.
- `$sret` and `$psplit` are so cheap (16 ms, about 133 KB of facts) that they should be solved anew in every build and not repaired.
- The present compiler wastes little on iteration: about 0.2 s of 20.

## Real programs built for this
Both in `ex/`, built with the instrumented compiler, warm and clean bundle equal (M).

- **`ex/sr`:** `Lib.f` and `Lib.g` return each other's result. The other leaf of `f` is a parameter: no `$sret` worker. Edit it to `( n, n + 1 )`: **both** get a worker. Continuing from the stored answers leaves both without, 2 of 2 wrong; both resets are right.
- **`ex/rec`:** `Mid.go` calls `Lib.small`, `small n = step (n + 1)`. `small` is copied into `Mid.go`, which then calls `step`. Edit only `step`, so that it calls `small`: a cycle closes, `small` is no longer copied, and `Mid.go` calls `small`. A call was *added*, a result *disappeared*, in a module that was not edited and whose own references did not change.

## The prototype's rounds
**What they compute (A).** Let D be the set of parts redone. A round computes facts for D with stored facts around it, and adds the parts that ask for something that changed. D only grows, so it ends. The test "did it change" is not monotone in D: a fact can differ in round 1 and agree again in round 2. That only makes D larger than needed.

**What they converge to (A).** At the stop, new facts inside D and stored facts outside fulfil *all* equations of the new program, provided every read is recorded. So the result is *a* fixpoint. It is the clean build's if the equations have only one, that is, where facts do not hang on themselves. For the cyclic decisions (`$sret`, `$psplit`, `$hashed`, liveness, call cycles, wrapper erasure) there can be several, and the loop may stop at the wrong one. They must be solved from their start, outside the loop.

**What it costs (M on the logs of the prototype; the model is a fit, E).** 33 rounds of the 27 edits fit `794 ms + 0.077 ms x own specs + 0.084 ms x specs worked on` (median error 89 ms, largest 258). A round over 6 specs takes 705 ms: rewrite 217, slices and offers 128, inline 122, liveness 74.

| Edit | Rounds | Specs worked on | Measured ms | Worklist, fixed part each round (E) | Worklist, fixed part once (E) |
|---|---|---|---|---|---|
| `nl-e1` | 2 | 1,996; 4,863 | 2,627 | 2,040 | 1,245 |
| `nl-e2` | 2 | 2,117; 4,595 | 2,582 | 2,007 | 1,213 |
| `x13-e9` | 2 | 82; 4,933 | 2,310 | 2,011 | 1,216 |
| `x13-e5` | 3 | 23,866; 26,257; 26,703 | 9,626 | 4,971 | 3,382 |
| `x12-e4` | 2 | 37,472; 38,037 | 11,488 | 6,563 | 5,768 |

- **For small edits the fixed part is the target, not the repeated specs.** For `nl-e1` a worklist alone saves 0.6 s, a worklist without the fixed part 1.4 s. Not needing the second round (plan rule 4) saves 1.5 s without any worklist.
- **What a worklist needs:** each pass must take a list of specs instead of mapping the whole array; keep the results of earlier rounds; go back to a spec only if a fact *it read* changed; and wait for liveness and call cycles, which are settled first on the graph of all specs.
- The estimate counts a spec as done once. A ring spec whose neighbour changes later is done twice, so it is a lower bound.


## Settling `$sret` and `$psplit` again (the small prototype)
`settle.py` models both decisions on facts dumped by an instrumented copy of today's compiler, under stable symbols. The bundles of all nine builds have the md5 of the full builds in `pm/log/all2.txt` (M; base 25bdda214fc1).

**From scratch the model gives the compiler's answer for every candidate in all nine builds** (M): 4,266 `$sret` candidates (2,871 yes) and 3,915 `$psplit` parameters (2,130 yes) in the base. So the dumped facts are *all* that these decisions need.

**Shape of the graphs (M, base).**

| | Candidates | Edges to candidates | Cycles | Largest | In a cycle | Backward cone of one spec: median / p99 / max |
|---|---|---|---|---|---|---|
| `$sret` | 4,266 | 979 | 15 | 2 | 17 | 1 / 4 / 32 |
| `$psplit` | 3,915 | 1,537 | 297 | 12 | 329 | 1 / 11 / 42 |

**Edits against the base (M).** "New" names had no stored answer.

| Edit | `$sret`: new names; old name with other facts; to settle again | `$psplit`: same | Wrong after restart from stored / cone / cycles only |
|---|---|---|---|
| `nl-e1` | 0; 0; 0 | 2; 0; 2 | 0 / 0 / 0 |
| `x13-e5` | 0; 0; 0 | 1; 0; 1 | 0 / 0 / 0 |
| `x12-e4` | 389; 1; 390 | 184; 1; 185 | 0 / 0 / 0 |
| `x13-e4`, `nl-e4`, `x13-e10`, `x12-e10`, `x13-e6` | 0; 0; 0 | 0; 0; 0 | 0 / 0 / 0 |

All 72 ordered pairs of the nine builds: no wrong answer for any method. **This is weak evidence for restarting:** in these edits nearly every changed spec has a new name, and *no* spec that kept its name changed its answer. So the wrong workers the prototype saw (rule 1) did not come from decisions that moved. They came from callees that were not loaded.

**Random changes (M).** 5,000 small graphs (3 to 12 nodes) for each line; number of graphs with a wrong answer:

| | Facts change so that | Restart, only toward the solution | Restart, both ways | Cone or cycles reset |
|---|---|---|---|---|
| `$sret` | more fits | 2,688 | 380 | 0 |
| `$sret` | less fits | 0 | 0 | 0 |
| `$sret` | both | 1,555 | 188 | 0 |
| `$psplit` | more fits | 0 | 0 | 0 |
| `$psplit` | less fits | 2,162 | 878 | 0 |
| `$psplit` | both | 1,145 | 491 | 0 |

120 random changes of the real base graph: one-way restart wrong in 55, the other three never.

**When restarting is right (A, and the random runs agree):**
1. `$sret` is a greatest fixpoint: the stored answers may be used if no changed equation admits more than before. Then the old solution is still above the new one.
2. `$psplit` is a least fixpoint: the reverse, if no changed equation admits less.
3. In all other cases only if the backward cone of the change has no cycle, and answers may move both ways. The equations then have one solution. Wrong graphs with a cone without cycles: 0 of 19,667.
4. A new name starts at the start value ("in" for `$sret`, "out" for `$psplit`).

**Simplest: do not store answers at all.** All facts of both decisions are about 133 KB (E, with 8-byte names) for 7,681 specs, 5 % of the index target. Solving both from the start takes 4 + 12 ms in the compiler (M) and 8,712 evaluations. That needs no backward edges, no reset set, no stored answer that can be stale, and a callee can never be "not loaded". `$hashed` is already planned so; there are 6 seeds and 1 demanded spec in this program.

## Inventory
Workload: 55,596 rows, 45,051 inlined nodes (M). "Growth" = may add to the program and continue from the old answer.

| Computation | Kind | Order matters? | Work on the workload | Start from the old answer? |
|---|---|---|---|---|
| Work loop (`Monomorphize.elm:4735`) | least; a set of keys that only grows | no: keys hold all lambda sets; `test.shuffleSolver` compares output, `retranslations` 0 | worklist, each spec once; at most 5 passes in a spec, 11 extra passes | growth yes; after a deletion prune |
| Lambda sets in a unit (`LssInfer.signatureFor`) | least, unions only | no | once a unit, callees first | reset the unit and its users |
| Settles (`:1158`): constructor rows, successors, closure results, successors | four single sweeps, *not* a fixpoint | **yes, between sweeps**; within one, each row by itself | 55,596 rows x 4; changed rows 8,742, 0, 0, 0 | per row, from the *unsettled* row, never from a settled one |
| Merge (`:1402`) | one sweep, picks a winner | winner by key; by SpecId on a tie (`mergeTies` 0) | one sweep, 1,344 merged | only per touched key, with all rows of that key |
| Prune, liveness (`Prune.elm:50`) | least, reachability | no | each edge once, two times | growth yes, deletion no (dead cycles hold each other) |
| Naming (`MemberNames.elm`) | one solution, no cycles allowed | no | each member once, join rounds 0 | yes, what depends on a change |
| Kernel-visible types (`KernelVisible.elm:311`) | least, reachability | no | each type once per mode | growth only |
| Wrapper erasure (`EraseWrappers.elm:515`) | **neither**: only shrinks, but the test is not monotone | **yes in principle**; made fixed by simultaneous rounds | 64,258 meets, one round, nothing dropped | **no** |
| Null words (`NullableMaybe.elm:118`) | restarts after each drop | fixed by key order | 737 types, one attempt | per type and the types below it |
| Tagged unions (`TaggedUnions.elm:99`) | **not a fixpoint: one step** (A) | no | 1,723, then 906; second round only confirms | store "is a candidate", not the answer |
| Inliner (`InlineSimplify.elm`) | **neither**: at most 4 rounds in each node | no between nodes: candidates come from bodies *before* inlining | 57,082 rounds for 45,051 nodes; **34 nodes stop at the cap** | per node, always from the original body |
| `Debug` check for hoisting (`CsePurity.elm:155`) | least, "unsafe" goes to callers | no | **11 sweeps over 35,112 specs** | growth only |
| Stamps (`AbiCloning.elm:3816`, `:3998`) | one step on an index, "exactly one matches" | no | one sweep | per site, with *all* candidates |
| `$sret` (`StructReturn.elm:382`) | greatest | no (`test.shuffle`) | worklist, 3,815 visits for 3,570 | see above |
| `$psplit` (`ParamSplit.elm:207`) | least | no | 6 sweeps over 3,415 = 20,490 visits; a worklist needs about 4,300 | see above |
| `$hashed` (`HashedSpine.elm:558`) | two least ones, demand then keep | no (`permutePicks`) | 1 demanded | search anew |
| Constant thunks (`ConstThunks.elm`) | one solution, no cycles | no | each once | yes |
| Copied bodies for bytes fusion | one step, asks "is it recursive" | no | one sweep | with cycles from the full graph |

General CSE, borrow inference, arity raising and the inliner before monomorphization are off.

## What can be *lost* when something is added elsewhere
A fresh solve of the touched part is right in all of them, *if* it sees the whole input named here. Continuing from the old answer is not.

| Added elsewhere | Lost | Needed in full | Evidence |
|---|---|---|---|
| a call that closes a cycle | a copied body | all call edges | `ex/rec` (M) |
| a second specialization that matches | a stamp (`papResolve`, `matchSpec`) | all specs of that global | R; `test/relations/papres`, `pap4` |
| a member with another arity or layout | agreement in a group | all members of the group | R; `tied`, `cycle-elect` |
| a type a kernel sees, or a meet | an erased wrapper, a null word | all roots and meets | R; `rec-unerases-*`, `port-unnulls` |
| a type stops being a candidate | none lost; others *gain* a tag | the candidate status of direct contents | random models: gains in 5,187 of 20,000, losses 0 (M) |

**Wrapper erasure can also gain when something is added:** meet of `P F` with `P (Q B)`; if `P F` becomes kernel-visible, `Q B` may be erased, though before it was not. In 40,000 random models, continuing from the stored set was wrong in 1,337 (a new meet) and 3,351 (a new kernel type). On the workload not one of 64,258 meets drops anything, so this has not happened yet.

**Tagged unions are simpler than document 13 says.** The set only shrinks, and a smaller set makes *more* fields bare, so what stays after round 1 stays for good.

The merge winner on a tie by SpecId remains the one place where a build's own numbers can decide.

## Waste in a normal full build
Two changes tried together (`wins.py`), one run each against the unchanged compiler (M). Bundles equal: base 25bdda214fc1, `nl-e1` 0a748e24dc28.

| `nl-e1` | Unchanged | Changed |
|---|---|---|
| Wall | 20.18 s | 19.91 s |
| Global optimization | 2.7 s | 2.6 s |
| Settle, second successors | 135 ms | gone (its work is now in "closure results") |
| Settle, closure results | 339 ms | 380 ms |

**So about 0.2 s by the phase times; the wall difference of 0.27 s is within the noise.**

1. **`CafHoist.elm:323` runs the `Debug` check for nothing** in the default mode. There a candidate holds no global but constructors, and those are always safe (R). It is 11 sweeps, 4 of them for a set (`mergeableSpecs`) that this caller never reads. I had expected more than 0.1 s from it.
2. **The second successor sweep needs only the rows the sweep before it wrote** (A: each row is settled by itself, and once is enough). In all nine builds it wrote none.
3. **The first successor sweep and the closure sweep changed no row either**, 145 and 317 ms in the base (M). They are needed in other programs. A mark on rows that still hold a set variable would skip the rest; not tried.
4. **Not worth touching:** `$sret` 4 ms, `$psplit` 12 ms (a worklist would do a fifth of the visits), tagged unions' second round, inliner rounds (1.27 for each node).

## What to change in the plan
1. **Rule 1:** keep the facts of `$sret` and `$psplit` of all specs in the index (about 133 KB, E) and solve both from the start in every build. Drop "settle again backwards", its backward edges and the stored answers as an input. Keep the last answers only to see which changed. Add this to the exceptions of "no step may look at every spec", beside step 5. If the plan keeps the reset, its backward cone is right; resetting only cycles gives the same answers and saves nothing here.
2. **Same treatment** for liveness and call cycles (already so), `$hashed` (already so) and **wrapper erasure**, which must be decided from all meets and never from the stored set.
3. **Tagged unions:** store for each type whether it is a *candidate*. Storing the answer is wrong (4,878 of 20,000 random models).
4. **Inliner:** always start from the body before inlining. Going on from the stored result can give other code for the 34 nodes at the cap (A).
5. **Settles:** a stored settled row is no input for a new settle.
6. **Rounds:** first avoid the needless second round of `nl-e1` (rule 4, 1.5 s) and the fixed 0.7 to 0.8 s of each round. A worklist comes after that.
7. **Tests:** add `ex/sr` and `ex/rec`.
8. **Document 13:** tagged unions are not path-dependent.

## Not verified
- The two changes were checked by bundle on one program and two builds. No test suite was run.
- The gain of a worklist is a model, not a prototype.
- The random models of erasure and tagged unions are my reading of the code, not the code.
- No real program was built in which wrapper erasure *gains* from an addition.
- The size of 133 KB is counted, not written to a file.
- Completeness of the "asks" is an assumption of the convergence argument; I did not check it.
- The order proofs of the shuffle tests were read, not run.
- `/work/build/compiler/build-kernel/bin/eco` is older than the source tree: 55 source files are newer, and on `ex/sr` it makes no `$sret` worker where the current source does. Compare only with compilers built from the current source.

## Files
`instr.py`, `settle.py`, `pairs.py`, `names.py`, `antitone.py`, `rounds.py`, `wins.py`, `ex/`, logs in `p/log` and `q/log`.
