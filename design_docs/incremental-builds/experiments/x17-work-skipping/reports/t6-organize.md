# t6-organize: which organization of "what must be redone" leaves the least work?

All numbers are from the P machine, optimized mode, the workload of 2026-12-26, one build each. M = measured on dumps, R = read in the
code, E = estimated. Per-edit tables: `out/tables.md`. Dumps: `DATA.md`. Scripts: `load.py`, `sim.py`, `phases.py`, `sizes.py`, `cycles.py`.

## Answer

**Yes. Decide per spec and per pass, not per part and in rounds.** A spec goes through a pass again only if its input to that pass changed,
or a fact it read there changed (S2). Then, once the final keys are known, build whole units only where a unit's key really changed.

| Specs worked on, over the 27 edits (M) | median | p75 | p90 | max | misses |
|---|---|---|---|---|---|
| S0 truth: final slice differs | 2 | 4 | 11 | 1,391 | |
| **S2, per spec** | **4** | **10** | **60** | **2,892** | **0** |
| S3, deep hash over mentions | 74 | 186 | 417 | 1,654 | in 4 edits: 1, 1, 4 and 63 |
| S3 plus types and one step over lambda members | 102 | 186 | 528 | 3,953 | 15, all in `x12-e4` |
| S1, the plan (parts, rounds), without its ring | 174 | 770 | 2,959 | 28,885 | 0 |
| its ring, on top | 207 | 507 | 2,291 | 5,367 | |
| S4, S2's keys, but whole modules redone | 370 | 1,536 | 13,670 | 29,721 | 0 |
| S4, one hash for all that a part offers | 693 | 11,492 | 31,374 | 52,260 | not checked |
| S3 at the grain of parts | 52,835 | 52,837 | 53,286 | 53,784 | not checked |

Total: 54,252 specs after monomorphization, 44,646 final, 550 units.

## What was done

- A private copy of today's compiler with more dumps: each node's digest after monomorphization, representation, inlining and at the end; what each
  spec mentions; every copied body; what the inliner, global optimization and code generation read of a spec; type, member and origin decisions; slices.
- One base build and one warm full build for each of the 27 edits, plus one without an edit. **The bundle md5 equals the prototype's full-build
  md5 for all 27 edits (M)**, so the dumps do not change the output. The build without an edit gives the same nodes and slices as the base (M).
- The read sets used are those of the *base* build, as a store would have them.
- The same simulation ran on 24 small program pairs of `test/relations`, made to provoke far effects. S2 and S1 missed nothing there (M).

**What the simulation does not show.** The *new values* of facts come from the full build. So it shows that the list of reads is complete on this
data. It does not show that a partial build would compute the facts right (the plan's rules 1 and 3 are about that). No time was measured.

## 1. How local is an edit? (M)

- Truly changed specs: median 2, p90 11. Units with another key: median 1, p90 5, max 141 (`x12-e4`). Share of all code, by node size: under 0.05 % for
  24 of 27 edits; `x13-e4` 1.7 %, `x13-e5` 2.7 %, `x12-e4` 6.0 %.
- 4 edits change nothing after monomorphization (`x12-e6`, `x12-e9`, `x13-e1`, `x13-e7`).
- **A changed spec nearly always has a changed monomorphized node itself.** The exceptions:

| Edit | Specs changed though their own node did not | Because of |
|---|---|---|
| `nl-e5` | 7 | layout of a type: 4 have no path of mentions to the edit, 3 are one mention step away |
| `nl-e2`, `nl-e6` | 1 each | lambda numbers shifted |
| `x13-e4` | 3 | one mention step: a callee's summary for the inliner |
| `x13-e9` | 1 | one mention step: the same |
| `x12-e4` | 64 | members 48, origins 15, one hoisted constant |

  So along mentions no change travelled further than one step; the others came through a type, a member or an origin. The spreading happens before and in monomorphization (in `x13-e5` it makes 184 nodes differ).
- **Facts of the whole program that moved:** how a type is represented: never. The layout of a type: one type in each of `nl-e5` and `x12-e4`. Members of old lambda sets: in 18
  edits, but nearly always only the code text of the closure. Origins of old functions: 6 edits. Specs died in 4 edits (`x13-e5` 4, `x13-e6` 2, `x13-e9` 1, `x12-e4` 1,611).

## 2. Strategies

### S2: per spec, shallow keys, cutoff. Best.
- **Per pass.** What pass P reads of other specs is made from the *output of the pass before*. So the passes can go in order over the dirty specs and
  **no rounds are needed**, apart from the small settling of `$sret`/`$psplit` (rule 1) and liveness. The plan needs rounds only because it runs all passes on a set and compares afterwards.
- Dirty specs summed over the four passes: median 10, p90 77.
- With *one* key for all passes the same specs are redone, but 1 to 3 rounds are needed (3 for `x13-e4`), and each runs all passes.
- **Waste** (redone, came out equal): median 2, p75 6, p90 55, max 1,502. Representation and inlining waste almost nothing. Global optimization causes most of it, through two facts that are too coarse:
  - *Origin:* `nl-e4` redoes 52 specs because a new version of `List.foldl`/`List.reverse` joined others of the same flat type. The decision for them did not move.
  - *Member:* the fact holds the closure's code. "Ignore it if there is one closure, in the same spec" gives 1 instead of 5 specs for `nl-e3` and 228 instead of 284 for `x13-e4`,
    **but misses 1 spec in `nl-e6` and 2 in `x12-e4`**: there the lambda's *number* moved. The fact must hold owner and place too (rule 4 confirmed).
- **The check has teeth in part.** Leaving out one kind of read gives misses for types (4), summaries (4), members (36), origins (13), rows (14).
  **Leaving out "callee" gives none: these edits do not test it.**
- **One read was not on the plan's list:** the choice of `List` ops (row `c3`) reads lambda-set members directly (4 `List.foldr` specs in `x12-e4`).
- **Second phase.** Code generation emits whole units, so every spec of a unit whose key changed must be built:

| | Units | Specs in them | Bodies they copy | Share of node size |
|---|---|---|---|---|
| median | 1 | 71 | 23 | 0.25 % |
| p90 | 5 | 658 | 148 | 1.1 % |
| `x13-e5` | 34 | 2,931 | 1,217 | 7.9 % |
| `x12-e4` | 141 | 23,242 | 2,452 | 44 % |

  This phase is now the larger one. It is done once. For `x13-e5` the prototype worked on 26,703 specs in 3 rounds and lost 3.2 s; here it is about 4,500 (M for the count, no time measured).
- **Store:** 7.3 MB in a plain packing (names 0.4, reads 2.35, fact values 2.5, a hash per spec and pass 1.8, members fed 0.15). The prototype keeps 6.6 + 2.2 MB.
  Reverse lists are needed to go from a fact to its readers (about the size of the reads, E). One fact has few readers: summary p50 2, p99 19, max 1,377 specs.

### S1: the plan. Sound here, but about 45 times the specs of S2 (median 174 against 4, p90 2,959 against 60; `x12-e4` 10 times).
Median 3 parts, 174 specs and 207 in the ring; p90 26 parts. 78 to 99.9 % of the redone specs come out equal (over 93 % in all but one edit). 12 edits need a second round. The waste is the *part* as unit of
rework in the first phase: `nl-e4` redoes 7,503 specs to find 5. As unit of *storage* the part is fine.
My count of parts is higher than the prototype's (`nl-e4` 40 against 6), because my member and origin facts are coarser than its lambda facts. The specs worked on agree better: 10,356 with the ring here, 12,010 in the prototype (M, `pm/log/all2.txt`).
S2 above uses the same coarse facts, so the comparison between S1 and S2 is a fair one.

### S3: a deep hash per spec. Surprisingly small, not sound alone.
- 74 specs in the median, 10 units. One leaf reaches few specs: half of all specs have at most 87 transitive users.
- **Known before any pass runs, no rounds,** 1.2 MB of store (names, node hashes, mentions). But every build walks the whole graph (115,497 mentions).
- **Misses (M):** `nl-e2` 1, `nl-e6` 1, `nl-e5` 4, `x12-e4` 63, `hollow` (a small program) 1.
- **Not covered by it, must be added:** type decisions (closes `nl-e5` and `hollow`), lambda-set members (closes `nl-e2`, `nl-e6`), origins (the last 15 of `x12-e4`: a *new* spec now matches), callers for
  `$hashed` and liveness (no edit needed either here; R).
- **Members as edges of the hash kill it:** 12,864 specs in the median. One step over members only, then up the mentions, stays at 102.
- **At the grain of parts or modules it is dead:** 509 of 558 parts are one cycle, so nearly any edit reaches 97 % of the program.

### S5: combinations
- **Deep hash as a first filter for S2: no gain in work.** S2 goes forward from the changed specs and never looks at a clean one. And the filter is wrong where S3 is wrong.
  It is useful as an *audit*: specs that the deep hash calls dirty and S2 calls clean are the few (about 70) that a verify mode should rebuild.
- **Bounded depth k** (mentions, types and one member step), specs in the median and misses:

| k | specs, median | misses |
|---|---|---|
| 0 | 4 | `x13-e4` 3, `x13-e9` 1, `x12-e4` 15 |
| 1 | 7 | `x12-e4` 15 |
| 2 | 10 | `x12-e4` 15 |

  k = 1 is about as small as S2 (p90 135 against 60) and right on 26 of 27. **It is still not a rule to build on:** worker chains and call cycles go further (plan, rule 1), and these edits do not have them.
- **Plain depth k without types and members** misses the same specs as S3 for k = 1, 2 and 3. More depth does not help; the missing kinds of read do.

## 3. Cycles (question of the owner)

**(1) Edges.** An edge is any mention of a spec by a node (`MonoVarGlobal`): called, passed or stored. The compiler's own `callEdges` are the same edges (R, `Traverse.collectSpecEdges`). Kernel functions are not specs, so there are no edges through
them. A mention of itself is not counted: 4,658 specs have one.

| Edges (M, base build) | Edges | Cycles | Specs | Largest | More than one module | More than one unit |
|---|---|---|---|---|---|---|
| all mentions, after monomorphization | 115,497 | 446 | 2,419 | 67, 45, 41, 39 | 96 (429 specs) | 270 (1,463 specs) |
| after representation | 112,008 | 446 | 2,419 | same | 96 | 270 |
| after inlining | 102,353 | 446 | 2,419 | same | 96 | 270 |
| final | 97,547 | 471 | 2,601 | 67, 45, 42, 39 | 160 (797) | 335 (1,834) |
| direct calls only | **not measured** | | | | | |

The build that marks which mentions are calls was ready (`w2/src`, `calls.sh`), but waited 73 minutes for the build lock and was cancelled. Its cycles can only be the same or fewer and smaller, since its edges are a subset.
To get the row: run `calls.sh` under the lock, put `w2/dump/cur*` as `.gz` into `dump/calls-base/`, then `python3 cycles.py base`.

**(2) What spans modules.** 86 of the 96 hold own code and 79 of those also a package function. The usual form is a recursive function that recurses through `List.map`, `List.foldl`, `List.any` or `Maybe.map`:
`mlirTypeToString` calls `List.map`, and the `List.map` spec made for that lambda set calls `mlirTypeToString` directly. So **monomorphization with lambda sets makes these cycles**; the source has none between modules, as Elm forbids import cycles.
7 are own code only, through helpers such as `traverseMaybe`. None goes through a kernel, as far as this graph can show.
174 more cycles are inside one module, but in several of its hash buckets.

**(3) Do the edits change the set of cycles?** No, in 26 of 27 edits: no cycle appears, vanishes, gains or loses a member. In `x12-e4` 13 cycles (144 specs) get new names, since a type in their signatures changed. Each has the same functions as before. All are outside the edited module.
**So these 27 edits do not test a change of a cycle at all.** Only the small program `cycle-elect` is near it.
A changed spec lies in a cycle in 3 edits: `x12-e4` 13 cycles, `x13-e4` 6 (56 unchanged mates), `x13-e5` 7 (8 mates).

**(4) With cycles collapsed:** 52,279 groups, depth 74, median height 2. 22,392 groups are leaves, seven levels hold 90 %, and 41 levels have under 10 groups. A bottom-up pass in one go is possible.
Transitive users of a spec (all specs, exact): p10 25, p25 37, p50 87, p75 146, p90 202, p99 517, max 6,008, mean 110.

**(5) S3 per edit with cycles collapsed** is the column S3 of `out/tables.md`; a deep hash is not defined otherwise. The mates add 56 and 8 specs in `x13-e4` and `x13-e5`, and none in the other small edits.

**Is a `Cycle` group worth it?** As a *side table* (spec to group, order of groups), yes: it is small, the inliner's cycle test, rule 1 and rule 3 all need it, and it gives the order for one bottom-up pass.
As a *node of the graph*, I see no gain here (E): 270 of 446 groups would hold specs of several units, so a group has no unit, and codegen, naming and the cache keys go by spec. It would not make the graph of parts free of cycles either:
that cycle of 509 parts comes from ordinary mentions in both directions, not from recursion.

## 4. Ranking

| | Organization | Verdict |
|---|---|---|
| 1 | S2 per spec and per pass, facts *stored* per part, then whole units for changed keys | **Prototype it** |
| 2 | S3 plus types, origins and one member step, as audit for 1 | Cheap, worth having in verify mode |
| 3 | The same as main scheme: one set, known before any pass, no rounds | Fallback, if per-pass facts prove too hard. About 25 times S2's specs, still under S1 |
| 4 | S1, the plan | Works; dominated by 1 |
| 5 | Bounded depth | Dead end as a rule: right by luck of the edits |
| 6 | Whole modules; one hash per part of all it offers; deep hash over parts or modules; members as hash edges | Dead ends: thousands of specs to all of them |

## 5. Proposed changes to the plan

1. Step 3 and 4 of "A build after an edit": go **pass by pass over the dirty specs**, compare each fact as soon as the pass that makes it is done. Drop rounds and the ring as things to rebuild. The ring stays as facts to look up.
2. Then a **second phase**: all specs of the units whose key changed.
3. A dirty spec needs its monomorphized node and the bodies it copies (median 2, p90 83, max 264 bodies an edit for phase one), and else facts. The state file has the nodes.
4. Split facts about members and origins into decisions: owner and place, arity, blocked, one or several. For origins: which spec matches, or "more than one".
5. Add to the reads: the `List` op row reads members.
6. Rule 6: give up by the size of phase two, known from the keys. `x13-e5` need not give up; `x12-e4` should (44 %).
7. Tests: the 27 edits do not test the `callee` fact, `$hashed`, or a change of a call cycle or of a type's representation. Add edits for these.

## 6. Not verified

- Cycles with direct calls only (section 3).
- No time was measured. That S2 is faster is E, from counts. Looking up scattered facts has a cost that is not in these numbers.
- Values of facts were taken from full builds. Sound means "every spec that changed was on the list".
- Finding the dirty set in the late passes does not touch the time before them (state file, registry passes, representation choice).
- Only from the base to one edit; no chains, no edit backwards, no development mode.
- An earlier study (`x14-forward-delta/reports/scale.md`) found about the same dirty sets before the cures; it is not a second proof, since its dumps are the model for mine.
