# Is bookkeeping proportional to the change achievable for the compiler's own source?

Track "scale", 2026-12-27. Everything is in `/tmp/ic/scale`. Nothing in `/work` or `/tmp/ic/tree` was changed.

Each claim is marked **MEASURED** (a command produced the number), **READ** (from a source file or plan) or **ESTIMATE** (calculated from measured rates, not observed).

## 1. The answer

**Yes for most edits, with a small program-wide remainder. No for an edit that changes a widely used type.**

- I replayed 21 edits forward and backward (42 replays) against clean builds of the compiler. The final engine missed no unit, no spec and no fact, and the records it would leave in the store equal those of a clean build (MEASURED). An earlier version of the engine did miss units; see section 5.
- For 13 of the 21 edits the engine opens 0 to 5 of 565 unit shards and reads about 3 MB of a 72 MB store. For nl-e4 it opens 33 and for nl-e5 10 (MEASURED).
- The work that stays proportional to the program is: reading a 2.7 MB integer graph, indexing its names, two liveness marks and one search for call cycles. In Elm compiled by Eco this takes about **0.14 s** (MEASURED on an idle machine).
- With that, the bookkeeping would cost about 0.14 to 0.42 s for 20 of the 21 edits, and about 1.7 s for x12-e4 (ESTIMATE). The previous attempt spent about 25 s (READ, plan part 05, line 1846).
- **x12-e4** adds a field to a widely used record. It really changes 138 of 557 units, and half of all nodes are needed to rebuild them. No bookkeeping can avoid that.

This does not show that the feature works. The engine decides *what* must be solved again, but takes the *new values* from the dump of the edited build. Section 7 lists what this leaves open.

## 2. The data

### Builds

I built the unedited source, 18 of the 27 edits in `/work/test/incremental/edits`, and three edits of my own (`edits/r1.patch`, `r2.patch`, `r3.patch`). All were clean builds with the caches off, about 90 to 102 s each, under the lock. All eight edits the task named are included. Not replayed: nl-e2, x12-e2, x12-e3, x12-e9, x13-e1, x13-e2, x13-e7, x13-e8, x13-e9.

My three edits were made to attack the engine:

- r1 adds a third constructor to a type that was Maybe-shaped. I meant it to change the type's representation, but only the layout fact changed.
- r2 adds a constructor to two small types used in several modules. It changes three type representations.
- r3 makes two functions call each other that did not before.

### What the existing dumps lacked, and what I added

The compiler already dumps references, mentions, digests, copied bodies and slices (`test.loopCheck` = 136, `names.slicesDump`, `names.unitsDump`). I added the following to a copy of the source (`cc/`), active only under those switches:

- per spec, the keys of its contributions to the whole-program unions;
- per spec, the member and origin decisions it feeds;
- a digest of a type's representation separate from its constructor layout, and results digested with it (`.results2`);
- the custom types a spec mentions itself, apart from those only nested in others;
- per spec, the callees that matter for the choice of workers;
- per unit, the type descriptors it uses.

The first version of the changed compiler wrote the same bundle, byte for byte, as `eco-cur`; the final version writes the same bundle as the first (MEASURED, `cmp`).

### Size of the problem (MEASURED)

| | |
|---|---|
| Specs after monomorphization / after pruning | 57,332 / 46,429 |
| Names, with split-off and hoisted constants | 57,803 |
| Output units of specs / with descriptor and link units | 557 / 590 |
| Contributions to unions / distinct entries | about 520,000 / 77,249 |
| Facts: types, members, origins, program facts | 6,970 / 84,807 / 81,890 / 38,930 |
| Pairs of a fact and a unit that reads it | 752,194 |

### The store (MEASURED, `logs/precise/build-base.log`)

One packed file of 72.0 MB: fact index 33.6, unit shards 32.0 (median 29 KB, p90 136 KB, largest 675 KB), graph 2.7, support lists 2.2, reader lists 1.5. The encoding is plain 8-byte words; I did not try to make it smaller.

## 3. The engine

`engine/engine.cpp`. The input is the set of program facts that differ: body, interface, signature, and so on of a definition. It then works forward only:

1. Units that read a changed program fact are opened, and the specs in them that read it are translated again. A spec whose record comes out equal is dropped.
2. A full mark over the integer graph gives the dead specs.
3. Changes to the union counts show which entries appear or vanish. Only then is the type decision solved again.
4. Changed types, summaries, call-cycle membership, signatures, members, origins and table rows are followed in turn to the specs that read them, and to every spec that copied a reader's body.
5. The units of the resulting specs are dirty.

## 4. Results per edit

All numbers are for the forward direction and MEASURED (`logs/table-precise.txt`), except the last two columns, which are ESTIMATES. The backward direction is similar.

- **Dirty specs**: specs the engine rebuilds.
- **Opened**: unit shards read to decide, of 565.
- **Dirty**: units the engine reports.
- **Key**: units whose cache key really changed.
- **Over**: dirty minus key.
- **Facts**: index lookups.
- **Nodes**: specs whose node must be in memory for the rebuild, of 57,803.
- **Book**: bookkeeping in Elm.
- **Rebuild**: rebuilding in Elm.

| Edit | Modules with a changed record | Dirty specs | Opened | Dirty | Key | Over | MB read | Facts | Nodes | Book, s | Rebuild, s |
|---|---|---|---|---|---|---|---|---|---|---|---|
| x12-e6 | 0 | 0 | 0 | 0 | 0 | 0 | 2.7 | 0 | 0 | 0.14 | 0.00 |
| x12-e1 | 1 | 1 | 1 | 1 | 1 | 0 | 2.8 | 2 | 225 | 0.14 | 0.04 |
| x12-e5 | 1 | 1 | 1 | 1 | 1 | 0 | 2.8 | 8 | 216 | 0.14 | 0.08 |
| x12-e10 | 1 | 1 | 1 | 1 | 1 | 0 | 2.8 | 5 | 174 | 0.14 | 0.04 |
| x13-e3 | 2 | 2 | 1 | 1 | 1 | 0 | 2.8 | 10 | 95 | 0.14 | 0.02 |
| x13-e6 | 3 | 1 | 3 | 2 | 2 | 0 | 2.9 | 23 | 164 | 0.14 | 0.04 |
| x13-e11 | 1 | 4 | 1 | 1 | 1 | 0 | 2.9 | 25 | 228 | 0.14 | 0.04 |
| x13-e10 | 3 | 4 | 1 | 3 | 3 | 0 | 2.9 | 21 | 343 | 0.14 | 0.09 |
| nl-e3 | 1 | 5 | 4 | 4 | 1 | 3 | 3.1 | 19 | 95 | 0.14 | 0.02 |
| x12-e7 | 1 | 10 | 5 | 5 | 1 | 4 | 3.1 | 25 | 70 | 0.14 | 0.02 |
| x12-e8 | 1 | 23 | 4 | 4 | 1 | 3 | 3.2 | 17 | 178 | 0.15 | 0.04 |
| nl-e1 | 3 | 10 | 4 | 5 | 2 | 3 | 3.2 | 68 | 536 | 0.15 | 0.13 |
| nl-e6 | 3 | 12 | 3 | 4 | 3 | 1 | 3.3 | 97 | 804 | 0.15 | 0.21 |
| nl-e5 | 2 | 25 | 10 | 10 | 6 | 4 | 4.1 | 65 | 1,645 | 0.17 | 0.48 |
| nl-e4 | 2 | 55 | 33 | 34 | 5 | 29 | 5.7 | 39 | 1,498 | 0.21 | 0.42 |
| r1 | 1 | 86 | 11 | 11 | 11 | 0 | 7.5 | 1,268 | 3,828 | 0.22 | 0.97 |
| r3 | 1 | 127 | 32 | 30 | 14 | 16 | 8.9 | 580 | 4,179 | 0.27 | 1.10 |
| x13-e4 | 15 | 244 | 27 | 27 | 14 | 13 | 10.0 | 1,395 | 1,698 | 0.30 | 0.44 |
| x13-e5 | 27 | 273 | 66 | 70 | 34 | 36 | 11.7 | 1,322 | 6,768 | 0.34 | 1.90 |
| r2 | 2 | 384 | 83 | 83 | 12 | 71 | 14.3 | 1,004 | 3,807 | 0.42 | 1.15 |
| **x12-e4** | 39 | 3,986 | 145 | 145 | 138 | 7 | 48.2 | 30,329 | 28,621 | 1.73 | 10.13 |

Notes:

- The minimum of 2.7 MB is the graph, which every build reads.
- "Dirty" can exceed "Opened": a unit that only gains or loses a spec need not be read to decide that.
- x12-e4 also changes all 32 descriptor units (113 entries appear and 113 vanish). x13-e11, nl-e5, r1 and r2 change 1 to 3 of them. The other edits change none (MEASURED, `engine/utypes.py`). In the unedited build, the only one I checked for this, the descriptors used by units are a subset of the pool, so per-unit lists are enough to maintain the used part.
- Changed facts by kind are in `logs/precise/replay-*-fwd.log` (line `FACTS`) and `truth-*.log`. Examples: nl-e1 changes 1 program fact, 2 members and 2 origins. x13-e5 changes 175 program facts, 170 members, 21 origins, 4 signatures, 4 summaries and 4 rows. x12-e4 changes 530 program facts, 1,468 members, 3,004 origins, 1,333 signatures, 1,634 summaries, 2,380 rows and 2 type layouts.

### Growth and removal

A replay counts as "removes" if a spec or union entry goes. Figures are median / p90 / maximum (MEASURED).

| | Replays | Dirty specs | Units opened | Units with changed key | MB read | Nodes |
|---|---|---|---|---|---|---|
| Growth only | 27 | 5 / 244 / 384 | 4 / 33 / 83 | 1 / 14 / 14 | 3.0 / 10.0 / 14.3 | 225 / 3,828 / 4,179 |
| Removes | 15 | 22 / 3,986 / 3,986 | 6 / 145 / 146 | 3 / 138 / 138 | 3.5 / 48.2 / 48.2 | 804 / 28,621 / 28,621 |

Removal is not harder for finding what is dirty: the mark is always complete and the unions are counted. The large "removes" figures are x12-e4 in both directions; it replaces 1,632 specs by 1,632 others. Whether a *solver* may continue from its old solution after a removal was not tested.

### Time of the C++ engine (MEASURED, under the lock)

I did not record the busy-CPU reading for this last run, so these times do not meet the brief's rule for timings. The quiet run in `logs/quiet2.log` (busy CPUs 0.01 and 0.00) covers 13 of the edits: 13.5 to 22 ms for the 11 smaller ones, 73 ms for r3 and 121 ms for x13-e5 (warm).

11 to 28 ms for the 15 smallest edits, warm, and 13 to 33 ms with the store dropped from the page cache. x12-e4 took 99 ms in one direction and 625 ms in the other for the same number of facts and bytes. Other larger edits show the same gap between directions. I did not find the cause, so C++ times above about 30 ms are uncertain by a factor of up to six. The estimates for Elm do not use them.

## 5. What the attempts to break it showed

These are requirements on a real design. Each was found by a wrong or poor result.

1. **Call-cycle membership is a whole-program fact.** The inliner never copies a function that is in a call cycle (READ, `InlineSimplify.elm:203-211`). r3 closes such a cycle, and the engine then missed 12 of 14 units (13 of 14 backward). Searching the integer graph for cycles on every build fixed it: 2 flips found, nothing missed. **None of the 18 repository edits triggers this, so passing that corpus is weak evidence of completeness.** There may be other such facts.
2. **The last stage must run to a fixpoint.** With one round, r2 left one stale record in the store although no unit was missed. The error would have surfaced in a later build. A check must compare the store, not only the output.
3. **A type fact must be split in two.** The constructor layout matters only where a type is mentioned directly; the representation matters to every mention. With one combined digest, nl-e5 makes 1,617 specs and 137 units dirty, although 6 keys change; with the split it is 25 and 10. r1 goes from 17 to 11 units and r2 from 113 to 83. The other 18 edits are unchanged.
4. **"The declaration of type T" must be a fact.** nl-e5 changes a declaration, and no fact in the dump says so. I told the engine by hand (`DECL=1`, set from the patch).
5. **Merging must choose its representative independently of order.** Today the lowest `SpecId` wins, so in x12-e4 six specs change their name with the same contents. The least filing key would be stable.
6. **Decisions on origins must be keyed by the flat type as well as the name.** Keyed by name alone, nl-e4 touched 10,791 of them and read 30 MB; keyed by both, 10 and 5.7 MB.
7. **The rebuild needs two phases.** First rebuild the dirty specs with one ring of neighbours; then open all specs of only those units whose key really changed. This is what makes the over-approximation cheap. For nl-e4, 29 of 34 dirty units stop after the first phase.

The over-approximation is a real weakness for r2 (71 of 83 units) and nl-e4 (29 of 34): a fact changes, its readers are rebuilt, and most come out the same.

## 6. How far facts reach

Number of units that must be opened if one fact changes, over all facts of the unedited program (MEASURED, `logs/precise/reach-base.log`).

| Fact | p50 | p90 | p99 | Max |
|---|---|---|---|---|
| Body of a definition | 1 | 1 | 14 | 234 |
| Interface or signature | 1 | 4 | 30 | 323 |
| Member decision | 1 | 3 | 7 | 239 |
| Origin decision | 1 | 2 | 7 | 64 |
| A spec's summary, signature or row | 2 | 2 | 9 | 234 |
| Type: constructor layout | 5 | 13 | 47 | 247 |
| Type: representation | 5 | 21 | 130 | 324 |
| Declared union | 1 | 9 | 59 | 360 |

If *every* fact of one kind in a module changed:

| Module | p50 | p90 | p99 | Max |
|---|---|---|---|---|
| Compiler module, all bodies | 1 | 7 | 35 | 65 |
| Compiler module, all interfaces and signatures | 4 | 18 | 77 | 96 |
| Compiler module, all declared types | 2 | 11 | 75 | 101 |
| Package module, all bodies | 2 | 66 | 313 | 313 |
| Package module, all interfaces and signatures | 4 | 80 | 404 | 404 |

The distribution is favourable but has a long tail. A few core types and package functions reach more than half the program.

## 7. What it would cost in the compiler

### Measured rates in Elm compiled by Eco

`cal/src/Cal.elm` runs on the same store file. Medians of five runs under the lock; busy CPUs 0.01 before and 0.00 after (`logs/quiet2.log`).

| Operation | ms |
|---|---|
| Read the graph, 2.7 MB | 4 |
| Decode it, 334,377 edges | 51 |
| Index 57,803 names in a `Dict` | 18 |
| Two liveness marks | 15 |
| Call cycles, with the compiler's own `Data.Graph` | 48 |
| **Total that is always O(program)** | **136** |
| 1,000 index pages of 4 KB, read and decoded | 43 |
| 100 unit shards, 6.4 MB | 63 |
| All 565 shards, 32 MB | 318 |
| Encode 1 MB of integers | 5 |

The first run after a pause was up to twice as slow.

### How the estimates were made

- **Book** = 136 ms + pages × 0.043 ms + shards × 10 ms/MB + shards written × 10 ms/MB + dirty specs × 0.25 ms for digests. The digest rate is the old attempt's 14.4 s for the whole program (READ, plan part 05, line 1857).
- **Rebuild** = nodes × (0.043 ms to load + 0.133 ms for the passes) + slices + generation of the specs in units with a changed key. The rates come from the phase times of existing builds.

Not in these estimates:

- translating new specs in the work loop, which matters for x12-e4;
- solving the type decision again, which 6 of the 21 edits trigger. All settling steps together take about 0.9 s today;
- merging (0.3 s today) and choosing workers;
- computing the program facts of the edited modules.

### Compared with today's build

A warm build after nl-e1 takes 18.7 s (`/tmp/ic/base/nl-e1.log`, busy CPUs 0.12). About 2.7 s of it is outside the engine's scope: dependency check, parsing and checking, typed graph load (0.69), id assignment (0.39), pre-mono passes (0.35), setup and signature inference, cache lookup and replay (0.56), trailer (0.23). These remain O(program) unless they are changed too.

| Class | Estimated total | Today |
|---|---|---|
| Small edits, such as nl-e1 | about 3 s, up to 1.5 s more if types, merging or workers are solved in full | 18.7 s |
| x13-e5 | about 5 s, plus the same | not measured here |
| x12-e4 | at least 14.5 s, plus the same and the translation of 1,632 new specs | not measured here |

So after this change **the engine's own O(program) part would be small, and the fixed 2.7 s and any decision still solved in full would dominate.**

A clean build pays for it. Making all digests cost 14.4 s in the old attempt (67.6 to 82.0 s, READ). Unless digests become much cheaper, that is the price of the first build.

## 8. Which edits do not benefit

- **A change to a widely used record or type (x12-e4).** 138 units really change, 28,621 nodes are needed, and the estimated saving is small or none. Such a build should recognise the case early and take the ordinary route. The number of units reached is known after a few index lookups.
- **A change to the interface of a core package module.** The reach table shows up to 404 units. I replayed no such edit.
- **An edit with no semantic change (x12-e6)** needs none of this: no program fact differs, so comparing the facts ends the work. This supports hypothesis H1.

## 9. The hypotheses

- **H1, cutoff at program level:** supported by x12-e6. Only one edit tested it.
- **H2, forward through a reverse index:** supported. 2 to 1,395 lookups for the 19 edits other than x12-e6 and x12-e4.
- **H3, sharded facts with random access:** supported. Page and shard reads are cheap in Elm too.
- **H4, unions from small contributions, liveness in full on integers:** supported for finding what changed, with call cycles added to the full part. Not shown for the solving itself.
- **H5, growth is safe to continue from and removal is not:** not tested.

## 10. Limits

- **The new values come from the edited build's dump.** This covers type decisions, joined member and origin decisions, the choice of workers and all rebuilt records. The engine is charged for reading what feeds a decision, but not for solving it. Whether an incremental solver reaches the same answer is open.
- One check, whether the arities known for an origin changed, looks at the dump without being charged.
- The comparison covers dirty units, specs, facts and stored records. The replays in section 4 each start from a freshly built store. Chains on one store that is updated in place are in section 12 B.
- The type decision changes for only a few types in this corpus. Edits that flip many representations are not represented.
- r1 to r3 were written after the engine existed, by the same author. An independent attack would be worth more.
- The Elm figures time single operations, not an integrated implementation. The previous attempt also looked cheap in parts.

## 11. How to repeat it

- `extract.sh TAG...` and `bash extract-r.sh TAG` make the dumps (about 100 s each, under the lock).
- `PRECISE=1 engine/all.sh [TAG...]` builds the stores, replays and compares. Without `PRECISE=1` it uses the combined type digest.
- `engine/table.py precise` prints the table and the estimates.
- `PRECISE=1 engine/reach base` prints the reach distributions.
- `cal/quiet.sh` repeats the timings in Elm.

## 12. Two follow-up questions

No new self-compile was made. Everything here is MEASURED from the existing dumps and stores unless marked otherwise.

### A. The middle cutoff

Tool: `engine/cutoff.cpp`, run by `engine/cutoff.sh`; output in `logs/cutoff-sorted.tsv`. Each of the 21 edits was tested forward and backward.

**What was fixed in advance and what was not.** A1 and A2 were coded before the first run. After seeing that A2 almost never held, I looked for the reason and added two looser readings. They are marked "afterwards" and are weaker evidence, since they were fitted to these edits.

| Test | Holds forward, of 21 | Holds backward, of 21 | Times it held and was wrong |
|---|---|---|---|
| A1, strict | 8 | 8 | **4** |
| A2, refined | 3 | 3 | 0 |
| A2 without code text (afterwards) | 9 | 8 | 0 |
| The same, and only where an unchanged spec reads the key (afterwards) | 10 | 10 | 0 |
| For comparison: every changed slice really belongs to a re-translated spec | 14 | 14 | |

"Wrong" means that a spec outside the re-translated ones, and outside the constants split from them, got another slice.

**A1 alone is unsafe.** It holds for r1 and r2, in both directions, while 61 and 23 slices change in specs that were not re-translated. Both edits add a constructor to a type. References and contributions stay equal, but the type's layout changes. Any version of the test needs the clause on type declarations.

**A2 has no counterexample, but it held for only 3 of 21 edits:** x12-e1, x12-e5 and x12-e6. The other report expected at least 11 of 27. The sets differ: I did not replay 9 of its edits, and 3 of mine are my own.

**Why it fails so often.** My digest of a lambda-set member contains the text of each closure's code. The compiler only compares those texts with each other (READ, `AbiCloning.elm:276, 756`). For a member with one closure the text decides nothing, but every edit of such a function changes the digest. Leaving those members out gives the third row. A real implementation must therefore store the *decision* about a member, not a digest of what it was made from. I could not separate the text from the closure's captures and parameters in the dumps, so the third and fourth rows are optimistic. The check against the truth found no error in them.

First kind of fact that breaks the test, in the order the pipeline decides them (forward):

| Edit | A2 | A2 without code text | Slices changed elsewhere |
|---|---|---|---|
| x12-e1, x12-e5, x12-e6 | holds | holds | 0 |
| nl-e3, x12-e7, x12-e8, x12-e10, x13-e3, x13-e10 | member | holds | 0 |
| x13-e6 | member | member gone | 0 |
| nl-e1 | member | member | 0 |
| nl-e4 | member | origin | 0 |
| nl-e6 | union entry between old types | the same | 1 |
| x13-e4 | summary | summary | 2 |
| x13-e5 | member | member | 1 |
| x13-e11 | declaration | declaration | 0 |
| nl-e5 | declaration | declaration | 8 |
| r1, r2 | declaration | declaration | 61, 23 |
| x12-e4 | declaration | declaration | 55 |
| r3 | call-cycle flip | call-cycle flip | 0 |

- Backward, x12-e8 and x13-e10 also fail the third row, because a member disappears; x13-e6 passes it.
- x13-e11 only *adds* a type. If a new declaration counts as a new key, it passes A2 forward.
- nl-e4 fails because its new spec of `List.foldl` joins an origin that old specs already use. No other slice changes in the end, but that is known only after the decision is made again.

**A3, the test fails but the edit is small** (under 5 % of nodes, that is 2,890):

- A2: 13 edits in each direction.
- Without code text: 7 forward (nl-e1, nl-e4, nl-e5, nl-e6, x13-e4, x13-e6, x13-e11) and 8 backward (the same without x13-e6, with x12-e8 and x13-e10).
- With the fourth row: 6 in each direction (nl-e1, nl-e4, nl-e5, nl-e6, x13-e4, x13-e11).

These are the edits for which only the forward engine helps.

**Limits.**

- The values of decisions come from the edited build. A compiler would have to compute them for the touched keys first.
- The dump hashes a union entry's key together with its value. I could judge closures by their member and kernel entries by their type. A new meet or constructor entry fails the test only if the edit brings no new type; this concerned nl-e6 alone among the edits not failing earlier.
- A test that holds this rarely is checked by few cases: 6 replays for A2, 17 and 20 for the looser readings.

### B. Chains on one store

The engine could not update its index in place. I added that (`COMMIT=1` in `engine.cpp`, `engine/chain.sh`), and a comparison of two stores as content (`engine same`): all records and definitions by unit, all facts with value, reading units and supporting specs, and the graph with its flags, by name.

I ran two chains and compared the store with a clean one after **every** step, not only at the end.

| Chain | Steps | Equal to the clean store | At the end, back at base |
|---|---|---|---|
| base -> edit -> base, with 12 edits, 3 of them twice | 30 | 28 | **equal** |
| base -> x13-e5 -> x13-e4 -> nl-e5 -> x12-e4 -> r2 -> r3 -> nl-e6 -> base | 8 | 7 | **equal** |

- In the three unequal steps, each at x12-e4, exactly six records differ, only in their filing key and the hash belonging to it. These are the merge classes of section 5, point 5. The next step to another build repairs them.
- No step missed a unit or left a stale record.

**Bytes written per step:**

| Edit | Index pages | Readers and support | Shards | Graph |
|---|---|---|---|---|
| nl-e5 | 0.10 MB (25 pages) | 0.00 MB | 1.04 MB | 2.9 MB |
| nl-e1 | 0.25 MB (62) | 0.13 MB | 0.45 MB | 2.9 MB |
| x13-e4 | 1.67 MB (408) | 0.00 MB | 2.58 MB | 2.9 MB |
| x13-e5 | 1.95 MB (476) | 0.25 MB | 4.73 MB | 2.9 MB |
| r2 | 1.20 MB (293) | 0.00 MB | 7.24 MB | 2.9 MB |
| x12-e4 | 31.8 MB (7,761 of 8,192) | 0.53 MB | 14.0 MB | 2.9 MB |

- The index costs about one 4 KB page per changed fact, because facts are placed by hash. For x12-e4 that rewrites nearly the whole index.
- For small edits the graph, always written whole, is the largest part.

**Does the file grow?** Yes, but it levels off. The first step adds 3.2 MB, since the graph moves to a new place. After 30 steps the file is 77.3 MB against 72.0 MB, with 4.4 MB free inside. In my first version it reached 105.5 MB after the same 30 steps, because the graph moved whenever it grew by a few bytes. Rounding its size up to 256 KB and joining neighbouring free areas solved that.

**What the chains showed that single replays did not:**

1. A new member can be mentioned by a rebuilt spec though no rebuilt spec makes it. The update must take new and vanished members from the solver's member table. This concerned 0 to 6 members per step, and 240 for x12-e4.
2. A definition's own list of facts can change while all its specs in some unit come out the same. That unit's shard must be rewritten too.

Both left wrong content in the store without any missed unit in that step.

**Not done.** The update is not safe against a crash: pages and shards are overwritten in place. A real store needs a journal or copy-on-write with a switch of the header. The list of free areas is in a small file beside the store. New output units were not tested, since no edit creates one; the engine stops if the unit numbering differs.
