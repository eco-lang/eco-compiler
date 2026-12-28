---
status: not-started
updated: 2026-12-28
---

# Skip unchanged work, with facts stored per module

**Goal:** after a small edit, the passes after monomorphization run only on what the edit can affect, and the bookkeeping costs less than it saves.
**Target:** the compiler's own build after a one-function edit goes from 19.2 s to about 12 s (stage 3), then about 9 s (stage 4). Output stays byte for byte that of a clean build.
**Status of this plan:** an outline. Each stage gets its details when the one before it has passed its limit.
**Follows:** `incremental-front-end-05-skip-global-phase.md` (S15) and `design_docs/incremental-builds/13-forward-delta-global-phase.md`. The code of the first attempt (S15b, S15c) is not kept; what matters of it is written here.

M = measured, R = read in the code, E = estimated. A *spec* is one function at one set of types.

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
- `$sret`, `$psplit` and `$hashed` workers depend on a function's own body and what it calls, no longer on its callers.
- Wrappers are erased per type instance, and the word for `Nothing` follows from the type alone.
- Hoisted constants belong to their module. Wrappers of kernel functions are named after the kernel.

**2. The state file already has a section per module** and copies unchanged ones as bytes (414 of 417 after `nl-e1`). So "which modules changed" is known for free.

**3. An edit spreads to few modules, if the question is asked precisely.** Measured on dumps of 15 edits from before the cures, for facts read through a call or reference:
- *One hash per module does not work.* After `nl-e1` 100 modules would have to be looked at, after `nl-e4` 274 of 407, since nearly all read something of `List` or `Basics`.
- *One hash per pair of modules, over only the names that one asks of the other, does.* `nl-e1`: 1 module. `nl-e4`: 1. `nl-e5`: 3. `x13-e5`: 27, and 27 really change.
- There are 4,703 such pairs with 33,548 names, so the lists are small.
- Module interfaces already work this way (CANON_007).

## The design
**The part of a module.** Facts are kept per *part*. A part is a module, or one of its output units if it has several. Without that split, one new version of a `List` function would redo 11,143 of 46,429 specs. Median 20 specs a module.

**What is stored for each part,** all under names that hold in every build (symbols, stable hashes), never this build's numbers:
- **Offers:** for each spec, a hash of what others see of it: for the inliner, for global optimization, for code generation, and the body if it can be copied.
- **Asks:** for each other part, the names it reads there and *one* hash of their values. The same for types (declaration, layout, form) and lambda-set members.
- **Adds:** what it contributes to decisions made for the whole program, each entry once: types that kernels see, meets, constructors, closures by member. One hash for all of it.
- **Graph:** references before the prune, call edges, references after inlining.
- **Results:** slice hashes and the unit's key.

**A small index, read in every build:** per part its hashes, and which parts ask it. Plus the whole-program decisions, each with the parts that contributed. Target: under 3 MB.

**A build after an edit:**
1. Changed parts are those whose state section was not copied, or whose definition facts changed. The second matters: an alias `B.f = C.g1` changed to `C.g2` alters callers, though `B.f` has no spec.
2. Make their adds again. If a part's adds are equal, no whole-program decision moves. If not, only the touched keys are decided again, from the contributors in the index.
3. Run the passes on the changed parts and one ring of neighbours. Stored facts stand in for the rest.
4. Compare offers. If a name's offer changed, the parts that ask *that name* join, and the passes run again on the larger set.
5. Live specs and call cycles are always found anew, on the graph as integers (about 0.06 s, E).
6. Write only the changed parts; copy the others as bytes.
7. If more than about a third of the specs are needed, or after four rounds, do the full build.

**Rule:** no step may look at every spec, except step 5. A `--stats` line counts the parts and bytes read, so that a breach is seen.

## What the first attempt taught
Keep these; each was found by a wrong result.
- **One ring is enough if stored facts stand in:** 199 of 199 specs right with 2,768 nodes. Without them three rings still gave 29 wrong.
- **The ring** is what a spec refers to, what was copied into it and what its table rows name. Follow further where a spec only names another. Every spec of a unit that is generated must be built.
- **Closures of absent specs need numbers of their own**, given to all in the file, or numbers shift between two uses and a call reaches the wrong function.
- **Recursion and the second prune** must use the edges of all specs, not only of those present.
- **A digest must not hold** type variable ids, SpecIds or lambda numbers. A closure is named by its owner and place.
- **A member's digest** must cover how its types are stored, and count only the function type of the call. Store the *decision* about a member, not a digest of its closures' code: with the code in it, nearly every edit looks like a change.
- **`List` functions** need the first parameter's exact type, lambda sets included.
- **A type's declaration is an input of its own.** A new constructor leaves references and adds equal and still changes the layout.
- **Copied bodies** must be recorded in every build, not only when a report asks.
- **A body matters to another spec** only if that one calls `Bytes.encode`.
- **Constants split off by global optimization** (`_caf_`) are unknown to monomorphization. Keep them with their owner.
- **A spec can die** when an edit removes its last use, though it did not change.
- **Merging picks a winner by SpecId on a tie.** That must become a stable name first.
- **Off when** a setting needs all nodes: general CSE, full hoisting, reports, dumps, validation.

## Stages
**Stage 0: a cheaper starting point.** Land `x14-forward-delta/lazy-fingerprint.patch` (closure prints and layout keys only when needed), after the test suites it never had. Saves about 1.5 s of every build (M on the older compiler). Later stages must beat *this*.

**Stage 1: only write the facts.** Nothing is skipped. The fact types, their codec per part and the index, from an ordinary build.
- Use what is computed anyway: slice hashes, contributions, `SpecFacts.Facts`.
- **Limit:** a first build gets at most 5 s slower, and rewriting the parts after `nl-e1` takes at most 0.3 s. Today's way of making them costs 13 to 14 s, so this is the real test. If it fails, stop here.

**Stage 2: a dry run.** Each warm build predicts which parts change, then builds everything and compares.
- **Limit:** no part wrongly called unchanged over all 27 edits, both modes, and random chains of edits; the prediction takes at most 0.4 s after `nl-e1`.
- The prediction may use only the edited modules and the store, never the finished build.
- Plant faults: drop one kind of ask or add at a time; each must be caught.

**Stage 3: skip the late passes** (representation to slices, 8.3 s). Expected: about 12 s (E).
- **Limit:** at least 4 s faster than stage 0 after `nl-e1`; a build that gives up at most 1.5 s slower. Otherwise it is not turned on.

**Stage 4: skip the registry passes** (settles, merge, prune, naming, 3.5 s). Expected: about 9 s (E). They go over the registry and not the nodes, so S15c could not skip them.

**Stage 5, optional: read the state file by section.** 4.4 s today. Expected: 5 to 6 s in all (E). Decide after stage 4.

## Tests
- The edits gate (`check-incremental-build.py`), warm against clean, for the bundle, the state file and every part of the store.
- One small program for each lesson above, and for each route in section 4.3 of document 13.
- The `relations` gate must stay green. A new spooky relation would now cost time as well.
- Damaged, shortened and missing store files; a build that was killed. Write to a new file, then rename.
- New invariants: what a part's facts depend on, and that skipping never changes output (beside MONO_043 and MONO_047).

## Risks
- **An unrecorded read** gives wrong code without an error. Hence the dry run before anything is skipped, and a verify mode that stays.
- **No whole-program input of these kinds is left** since 2026-12-28: types that a C++ kernel sees (R29) and closures of lambdas whose home takes functions (R42) no longer depend on the rest of the program (`spooky-relation-cures-followup.md`).
- **Large edits gain nothing.** `x12-e4`, a new field in a widely used record, really changes 138 of 557 units.
- **Small projects gain nothing.** The store stays off below some size.

## Open questions
1. Should development mode be the first target? It is what people edit in and it has no lambda sets, so less must be stored. But there is less to gain (13.7 s after `nl-e1`, M on the older compiler).
2. Is a first build up to 5 s slower acceptable? It is paid again after each new compiler version or change of settings.
3. Settled: R29 and R42 were done first (2026-12-28).
