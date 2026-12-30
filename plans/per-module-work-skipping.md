---
status: not-started
updated: 2026-12-28
---

# Skip unchanged work, with facts stored per module

**Goal:** after a small edit, the passes after monomorphization run only on what the edit can affect, and the bookkeeping costs less than it saves.
**Target:** the compiler's own build after a one-function edit goes from 19.2 s to about 12 s (stage 3), then about 9 s (stage 4). Output stays byte for byte that of a clean build.
**Status of this plan:** an outline, tested with a throwaway prototype of stage 3 on 2026-12-28 ("What the prototype showed"). None of its code is kept. Each stage gets its details when the one before it has passed its limit.
**Follows:** `incremental-front-end-05-skip-global-phase.md` (S15) and `design_docs/incremental-builds/13-forward-delta-global-phase.md`. The code of the first attempt (S15b, S15c) is not kept; what matters of it is written here.

M = measured, R = read in the code, E = estimated, P = measured with the prototype. A *spec* is one function at one set of types.
**Two machines:** M numbers are from an i5-12600H, P numbers from a container on a Xeon 6521P (24 CPUs, 15 GB). Do not compare the one with the other.

## Why the first attempt was slower
S15c chose well and its output was right: after `nl-e1` it built 1,027 of 56,094 specs and 4 of 554 units. But the build took 42.5 s, not 26.6 s (M).
- It could save at most 9.5 s, and its bookkeeping cost about 25 s.
- It read one file of 42.7 MB whole, made digests of every spec, compared all of them, put all facts together again and wrote them all, in each of two rounds.
- So **no single part was slow. Everything went over the whole program.** That is what this plan changes.
- A first build also got 14.4 s slower, for making the digests.

## Where the time goes today (M, 2026-12-28, i5-12600H, idle, one run each)
No edit 18.9 s, `nl-e1` 19.2 s. The edit itself costs almost nothing. Of the 19.2 s:
- **Late passes, 8.3 s:** representation 2.3, inlining 1.0, global optimization 2.5, slices 2.0, tables, unit plan and census 0.5.
- **Registry passes, 3.5 s:** contributions 1.0, settles 0.65, merge 0.3, assemble 0.2, prune 0.65, naming 0.55, checks 0.1.
- **State file and work loop, 4.4 s:** load 2.5, loop 1.4, the rest 0.5.
- **Not touched by this plan, 2.8 s:** before monomorphization 1.7, trailer, cache lookup and replay 1.0.

## Why it can work now
**1. The cures made many decisions local** (R; `spooky-relation-cures.md`). S15b had to store facts of the whole program for them.
- `$sret` and `$psplit` workers depend on a function's own body and what it calls, no longer on its callers. (`$hashed` workers still do: a function gets one only if a `Hash.hashed` call reaches it, CGEN_098, `HashedSpine.elm:566`.)
- Wrappers are erased per type instance, and the word for `Nothing` follows from the type alone.
- Hoisted constants belong to their module. Wrappers of kernel functions are named after the kernel.

**2. The state file already has a section per module** and copies unchanged ones as bytes (414 of 417 after `nl-e1`). So "which modules changed" is known for free.

**3. An edit spreads to few modules, if the question is asked precisely.** Measured on dumps of 15 edits from before the cures, for facts read through a call or reference:
- *One hash per module does not work.* After `nl-e1` 100 modules would have to be looked at, after `nl-e4` 274 of 407, since nearly all read something of `List` or `Basics`.
- *One hash per pair of modules, over only the names that one asks of the other, does.* `nl-e1`: 1 module. `nl-e4`: 1. `nl-e5`: 3. `x13-e5`: 27, and 27 really change.
- There are 4,703 such pairs with 33,548 names, so the lists are small.
- Module interfaces already work this way (CANON_007).

## What the prototype showed (P, 2026-12-28)
Stage 3 was built in a copy of the compiler: facts written per part, late passes run only on the changed parts and their ring, all else replayed. Workload: the frozen compiler source, optimized mode, one run each, all 27 edits of `test/incremental/edits` against a full build. No test suites were run.

**It works, on small edits.** 26 of 27 bundles are byte for byte those of the full build, after the rules below were added.

| Edits | Full | Skipping | Saved |
|---|---|---|---|
| 24 edits with 0 to 6 parts redone | 19.5 to 23.3 s | 13.2 to 17.3 s | 4.3 to 6.4 s, median 5.9 |
| of these, `nl-e1` | 20.2 s | 15.9 s, 2 rounds | 4.3 |
| `x13-e4`, 15 parts | 24.6 s | 19.5 s | 5.1 |
| `x13-e5`, 34 to 42 parts, 3 rounds | 21.5 s | 24.7 s | **-3.2** |
| `x12-e4`, 148 parts, 2 rounds, no giving up | 46.1 s | 52.3 s | **-6.2, and 7 specs wrong** |

- **Facts:** 550 parts, 6.6 MB, median 6 KB. Index 2.2 MB, read in 0.06 s. Making and writing all of it adds about 3.3 s to a first build.
- **What a build reads again:** the index, and 1 to 6 parts (7 to 110 KB). For `nl-e1` the passes run on about 2,000 of 55,600 specs in the first round.
- **A round costs** about 1 s for 2,000 specs, 3 s for 24,000, 5.6 s for 38,000. All late passes over everything cost about 8.7 s.
- **Before the first round** 2.0 s go by: choosing representations 1.2, comparing types 0.6, index 0.2. All of it goes over the whole program.
- **Not in these times:** writing the changed facts back.

**The limit of stage 3 is in danger.** `nl-e1` saves 4.3 s against today. Against stage 0 that is about 3 s (E), and the limit is 4. What can bring it back: representation choices from the store (1.2 s), no second round for `nl-e1` (1.5 s; rule 4), who asks for a lambda in the index and not by reading all parts (0.25 s a round).

**Seven edits were not enough to see the faults.** After the first seven were right, three small ones among the other 20 were still wrong.

## The design
**The part of a module.** Facts are kept per *part*. A part is a module, or one of its output units if it has several. Without that split, one new version of a `List` function would redo 11,143 of 46,429 specs. Median 20 specs a module.

**What is stored for each part,** all under names that hold in every build (symbols, stable hashes), never this build's numbers:
- **Offers:** for each spec, a hash of what others see of it: for the inliner, for global optimization, for code generation, and the body if it can be copied.
- **Asks:** for each other part, the names it reads there and *one* hash of their values. The same for types (three lists, rule 2) and lambda-set members (rule 4).
- **Decisions:** what was settled for each spec with the help of others: `$sret`, `$psplit`, constant thunk, and what is needed to settle it again (rule 1).
- **Users:** for each constant split off or hoisted, the specs that name it (rule 5).
- **Adds:** what it contributes to decisions made for the whole program, each entry once: types that kernels see, meets, constructors, closures by member. One hash for all of it.
- **Graph:** references before the prune, call edges, references after inlining. Also for specs that the second prune removed, since an edit can bring them back.
- **Results:** slice hashes and the unit's key.

**A small index, read in every build:** per part its hashes, and which parts ask it. Plus the whole-program decisions, each with the parts that contributed. Target: under 3 MB.

**A build after an edit:**
1. Changed parts are those whose state section was not copied, whose definition facts changed, or **that had a spec this build no longer has**. The second matters: an alias `B.f = C.g1` changed to `C.g2` alters callers, though `B.f` has no spec.
   Count them now, and give up here if they are too many (rule 6).
2. Make their adds again. If a part's adds are equal, no whole-program decision moves. If not, only the touched keys are decided again, from the contributors in the index.
3. Run the passes on the changed parts and one ring of neighbours. Stored facts stand in for the rest, **also for a ring spec whose node is present**: seen from a part of the program, its own callees are missing (rule 1).
4. Compare offers, decisions and lambda facts. If one changed, the parts that ask *that name* join. So do the parts of specs that were asked for and not known (rule 3). The passes run again on the larger set.
5. Live specs and call cycles are always found anew, on the graph of *all* specs as integers (0.08 s for liveness, P). Never on the nodes that happen to be present.
6. Write only the changed parts; copy the others as bytes.
7. Give up by rule 6.

**Rule:** no step may look at every spec, except step 5. A `--stats` line counts the parts and bytes read, so that a breach is seen.

## Six rules for running on a part of the program
Each comes from a wrong result of the prototype or from reading the passes for the same fault. Rule 1 is an instance of document 13, section 4.2: never continue an old fixpoint, solve its cycle again from the start.

**1. Decisions that hang on a chain of callees are stored, and settled again only where an edit reaches.**
- *Seen:* 5 of the 7 wrong specs of `x12-e4`, and 6 of 3,861 in a sample. In each a callee in the ring lost its `$sret` or `$psplit` worker, because *its* callees were not loaded. An absent callee always counts as a "no" (`StructReturn.elm:405`, `Expr.elm:7621`), so a partial build only misses workers. That still changes output, and a replayed unit may call a worker that is no longer made (E).
- *Store* for each spec: has it a `$sret` worker, which parameters are split, is it a constant thunk. And what settles it: the calls at the leaves of its result, the parameters it passes on whole. Both are in `SpecFacts.Facts`. Not type variable numbers or SpecIds.
- *Settle again:* take the specs whose own facts changed, and all that reach them over these edges backwards. Forget their stored answers. Solve them together from the start: `$sret` from "all in" (greatest fixpoint), `$psplit` from "none" (least). All others keep the stored answer. Then the parts that ask for a changed answer join.
- *Why not start from the stored answers:* `f` and `g` return each other's result, `f` did not fit, so both are out. An edit makes `f` fit. Checked against the stored "g is out", both stay out; a clean build has both in.
- The backward edges go into the index. "Asks" do not do: they name parts and leave out edges inside one.
- **`$hashed` is different:** callers decide (CGEN_098). Store each spec's `Hash.hashed` calls and leaves, and search anew in every build. **Bodies that bytes fusion copies** are the one table that can wrongly say "yes": it asks whether a spec is recursive (rule 3).
- *Open:* how large the set to settle again gets. Count it in stage 2.

**2. A type is asked for in three ways, each with its own list.**
- *Seen:* `nl-e5` adds a constructor to a type deep inside the configuration record. 93 parts *mention* that type, 6 really change. Taking all 93 cost 24.7 s and gave a wrong bundle. With the lists below: 5 parts, 14.6 s, right.
- **Layout:** the types whose layout went into the part's slices (`Slices.typesWithLayout`). A type inside a record, list or argument is not among them. Compare the layout.
- **Erasure:** all types its nodes mention, at any depth (`Contribution.Part.customs`). Compare only what the type is erased to. A `List Box` passed on changes when `Box` stops being erased, and nothing in the final node shows it.
- **Null word:** the types on the paths of its `case` trees before the rewrite. Compare only that. It changes the cost of a body, so whether it is inlined, even if the `case` is folded away later. (R; not in the prototype.)
- Store what was *decided* for a type, not a hash of its declaration: kernels and meets decide too (R29).
- Close number variables before making a key, or one type gets two hashes (8 did). Do not use `toComparableLayoutType` as the key on disk: `{ a : Int, b : Int }` and `{ bIa : Int }` both give `R(bIaI)`.
- `typesWithLayout` as it is makes all slices a second time (0.7 s of the first build). Collect the types while slicing.

**3. "Not loaded" is never the same as "not there".**
- *Seen:* a crash in code generation (`Context.signatureOf`), when an edit made specs live again. And without an error: `typeEncoder` was inlined because `internalTypeEncoder`, which calls it back, was not loaded, so the cycle was not seen.
- Each spec is *loaded*, *known by stored facts*, or *unknown*. A pass that asks for an unknown one writes its name down, and it is loaded for the next round.
- **Checking the references of the result is not enough.** An inlined alias of a kernel function, a missed cycle, a false "exactly one match" leave no reference to an unknown spec.
- **Ask before the pass** where the input's references say all: known constructors, wrapping, annotation, hoisting. **Ask after it** in the inliner: references of the node, of every copied body, and what aliases stand for.
- **Look in the index, never in the nodes,** for what no reference shows: call cycles, liveness, all specs of a global (`papResolve`, `matchSpec`), all closures of a lambda-set member, the number of specs in a module.
- `Slices.signatureE` writes a plain `0` for a missing signature. It must report it.
- Every round must load something new. If one does not, do the full build.

**4. Facts about a lambda belong to the spec that holds it.**
- *Seen:* `nl-e2` and `nl-e6`. In `x12-e4` the wrong specs fell from 60 to 7 with this rule and the users of rule 5. A new lambda beside an old one shifts the numbers, and the stored answer went to the wrong lambda.
- Never use a stored answer for a lambda whose spec is redone. Load all copies of that lambda, decide anew, compare, and let the parts join that ask for a changed one.
- The prototype compared owner, number and flags, so a mere shift of numbers looks like a change: `nl-e1` got a second round and 3 more parts for nothing. Compare only what the asking spec uses.

**5. What disappears is a change too.**
- *Seen:* in `x13-e5` one instance of `Basics.composeL` lost its last use. Nothing in its part had changed, so the part was replayed with the dead spec in it.
- *Seen:* in `x13-e8` a part was redone, and a hoisted constant in it was lost, because only specs of *other* parts use it. So the index holds the users of each split-off or hoisted constant. If its part is redone, the users are loaded; if it has none left, it goes.
- If the number of buckets of a module changes, all its parts are redone. The count is made over all specs, not the loaded ones. (R; no edit does this.)

**6. Give up early, from counts, before any pass has run.**
- *Seen:* giving up on `x12-e4` cost 2.4 to 3.5 s, since it came after the type choices and the comparison of types.
- **First check,** right after the work loop: parts with new, changed or vanished specs. It needs the index only, 0.2 s, and finds 138 parts for `x12-e4`.
- **Second check,** when the ring is known: more than about 20,000 specs to work on. `x13-e4` (13,700) gains, `x13-e5` (23,900) loses. About 0.5 s by then.
- **A second round** only if its expected cost still leaves a gain. A build that gives up *after* a round of more than about 10,000 specs breaks the limit of 1.5 s.
- The representation choices already made are handed to the full build, not made twice.
- The numbers come from a few edits on one machine. Set them in stage 2.

**Not explained:** two wrong specs of `x12-e4`: an instance of `Dict.foldl` whose own node differs, and one of `List.map` where a callee's entry does. By rule 6 that edit gives up, but the cause may also hit a small edit. Find it in stage 2.

## What the first attempt taught
Keep these; each was found by a wrong result.
- **One ring is enough if stored facts stand in** (all of rules 1 to 5)**:** 199 of 199 specs right with 2,768 nodes. Without them three rings still gave 29 wrong.
- **The ring** is what a spec refers to, what was copied into it and what its table rows name. Follow further where a spec only names another. Every spec of a unit that is generated must be built.
- **Closures of absent specs need numbers of their own**, given to all in the file, or numbers shift between two uses and a call reaches the wrong function.
- **Recursion and the second prune** must use the edges of all specs, not only of those present.
- **A digest must not hold** type variable ids, SpecIds or lambda numbers. A closure is named by its owner and place.
- **A member's digest** must cover how its types are stored, and count only the function type of the call. Store the *decision* about a member, not a digest of its closures' code: with the code in it, nearly every edit looks like a change.
- **`List` functions** need the first parameter's exact type, lambda sets included.
- **A type's declaration is an input of its own.** A new constructor leaves references and adds equal and still changes the layout.
- **Copied bodies** must be recorded in every build, not only when a report asks. There are two places, `recordCopy` and `recordInline` (`InlineSimplify.elm`). Missing the second gave 1 to 2 % wrong slices (P).
- **A body matters to another spec** only if that one calls `Bytes.encode`.
- **Constants split off by global optimization** (`_caf_`) are unknown to monomorphization. Keep them with their owner.
- **A spec can die** when an edit removes its last use, though it did not change.
- **Merging picks a winner by SpecId on a tie.** That must become a stable name first.
- **Off when** a setting needs all nodes: general CSE, full hoisting, reports, dumps, validation.

## Stages
**Stage 0: a cheaper starting point.** Land `x14-forward-delta/lazy-fingerprint.patch` (closure prints and layout keys only when needed), after the test suites it never had. Saves about 1.5 s of every build (M on the older compiler). Later stages must beat *this*.

**Stage 1: only write the facts.** Nothing is skipped. The fact types, their codec per part and the index, from an ordinary build.
- Use what is computed anyway: slice hashes, contributions, `SpecFacts.Facts`.
- **Limit:** a first build gets at most 5 s slower, and rewriting the parts after `nl-e1` takes at most 0.3 s. If it fails, stop here.
- **The prototype** passes the first (about 3.3 s, P) and nearly the second: the 2 changed parts take 6 ms, making the whole index anew 0.36 s or more. So the index must be changed in place.

**Stage 2: a dry run.** Each warm build predicts which parts change, then builds everything and compares.
- **Limit:** no part wrongly called unchanged over all 27 edits, both modes, and random chains of edits; the prediction takes at most 0.4 s after `nl-e1`. The prototype needs 2.0 s, 1.8 of them for representation choices and types.
- **All 27, always.** The prototype was right on 7 hand-picked edits and still wrong on 3 small ones among the other 20. Compare slices and not only bundles: a wrong slice names the function.
- The prediction may use only the edited modules and the store, never the finished build.
- Plant faults: drop one kind of ask or add at a time; each must be caught.

**Stage 3: skip the late passes** (representation to slices, 8.3 s). Expected: about 12 s (E).
- **Limit:** at least 4 s faster than stage 0 after `nl-e1`; a build that gives up at most 1.5 s slower. Otherwise it is not turned on.
- **The prototype** saves 4.3 s after `nl-e1` against today, about 3 s against stage 0 (E). So as built it would *not* pass. The three savings named under "What the prototype showed" belong to this stage, not to a later one.
- **Store the representation choices** (roots and meets per part, R29). Making them goes over the whole program and takes 1.2 s of every build (P). It is the largest step left that breaks the rule above.

**Stage 4: skip the registry passes** (settles, merge, prune, naming, 3.5 s). Expected: about 9 s (E). They go over the registry and not the nodes, so S15c could not skip them.

**Stage 5, optional: read the state file by section.** 4.4 s today. Expected: 5 to 6 s in all (E). Decide after stage 4.

## Tests
- The edits gate (`check-incremental-build.py`), warm against clean, for the bundle, the state file and every part of the store.
- One small program for each lesson above, and for each route in section 4.3 of document 13.
- The programs of the next section, one or more for each rule.
- The `relations` gate must stay green. A new spooky relation would now cost time as well.
- Damaged, shortened and missing store files; a build that was killed. Write to a new file, then rename.
- New invariants: what a part's facts depend on, and that skipping never changes output (beside MONO_043 and MONO_047).

**Small programs for the six rules.** Two builds each, the second after an edit, compared with a clean build.

| Rule | Program | Edit |
|---|---|---|
| 1 | `f` and `g` return each other's result | `f`'s other leaf from a variable to a tuple, and back |
| 1 | `A.h` calls `B.g` calls `C.f` | only `C.f`, two modules away |
| 1 | `g` passes its pair on to `f` | `f` passes it back, and the reverse |
| 1 | a function that returns `G.g x` | add, then remove, the only `Hash.hashed` of it |
| 2 | an enumeration in a record; A passes the record on, B has a `case` on it | add a constructor: A must stay untouched |
| 2 | A only passes on a `List Box` | `Box` gets a second field: A must be redone |
| 2 | a small function builds `Just s` and has a `case` on it | elsewhere, a kernel starts to see `Maybe String` |
| 3 | `B.f` is a kernel function, `H.h x = B.f x` | A starts to call `H.h`; then `B.f` becomes another one |
| 3 | an unchanged small function | an edit elsewhere closes a call cycle through it, and opens it |
| 3 | three functions, each used only inlined in the next | use the first as a value, then stop |
| 3 | a partial application that one spec matches | add a second that matches |
| 4 | a lambda given to `List.map` | add another before it and after it |
| 5 | a generic function with two instances | remove the last use of one |
| 5 | one constant list used from two parts | edit the part that holds it; remove one user, then both |
| 5 | a module with 256 specs | add one, remove one |

`test/relations` has cases that may cover some (`psplit-lost2`, `psplit-gained`, `hashed-lost`, `papres`, `rs-hoist`). Look there first.

## Risks
- **An unrecorded read** gives wrong code without an error. Hence the dry run before anything is skipped, and a verify mode that stays.
- **No whole-program input of these kinds is left** since 2026-12-28: types that a C++ kernel sees (R29) and closures of lambdas whose home takes functions (R42) no longer depend on the rest of the program (`spooky-relation-cures-followup.md`).
- **Large edits gain nothing.** `x12-e4`, a new field in a widely used record, really changes 138 of 557 units. `x13-e5`, a changed helper of the error reports, changes 34 and saves under 1 s (P).
- **Changes of a module's bucket count were never tried.** No edit of the 27 causes one.
- **Chains of edits were never tried** with the prototype, since it does not write its facts back.
- **Small projects gain nothing.** The store stays off below some size.

## Open questions
1. Should development mode be the first target? It is what people edit in and it has no lambda sets, so less must be stored. But there is less to gain (13.7 s after `nl-e1`, M on the older compiler).
2. Is a first build up to 5 s slower acceptable? It is paid again after each new compiler version or change of settings.
3. Settled: R29 and R42 were done first (2026-12-28).
