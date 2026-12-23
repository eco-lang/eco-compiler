---
status: not-started
updated: 2026-12-22
---

# Part 05: skipping the global phase for unchanged code

Part of `incremental-front-end-00-master.md`. Research:
`design_docs/incremental-builds/stable-ids/frontend-cache-research.md`, the second section 7
("Skipping the global phase"). Earlier design work this part builds on:
`design_docs/incremental-builds/` docs 04, 05, 10 (per-unit summaries and whole-program solves
on them) and 11, and experiments X6, X7, X7b, X7c and X8.

Requires: part 03 (done); part 01 steps N6 and N7 with `names.monoKeys` on (built, off by
default); part 04 steps C0 to C3 (built) for steps M-1 to M3 and M5; part 04 steps C4 and C5
(the store and reuse, not built) before M4 and M6; and part 04 step C6's garbage collection
extended to mark spec records, or its sweep deletes them.

## Goal, and how far this plan gets

The aim: a cached MLIR fragment stands for the output of the whole global phase, so that for
code that did not change, monomorphization, the optimizer and code generation are all skipped.

**Preferred route: store no monomorphized nodes.** The only large artifact stays the MLIR
fragment of part 04. Beside it the cache holds small **records** per spec. An unchanged spec in
an unchanged unit is not translated, optimized or generated; its records are replayed and its
unit's fragment reused.

**State of this route.** Two adversarial reviews have been through it. Step M-1 (the order-free solver) comes first and is prototyped. Steps M0 and M1
(measurement and a replay prototype) follow it and are ready to build. Everything after them depends on a
design that does not exist yet (step M3), because the reviews found that the simple version of
this route is unsound in one place and incomplete in two. The fallback route (store the nodes)
avoids those problems at a higher cost per build, but it is not free either: it needs a node
codec that does not exist, and it needs the same stable forms for ids.

| After | For an unchanged spec in an unchanged unit, what is skipped | What still runs every build |
|---|---|---|
| Part 04 | code generation and encoding | everything before it |
| M6 (reuse) | its translation, the post-mono rewrites on it, table building and slicing over it | graph load, id assignment and the pre-mono passes; body hashing; loading and validating its records; replay; signatures; the whole-program steps after the loop (settles, merge, naming, prune, checks); the 13 whole-program decisions, on stored contributions; combined-slice hashing over every spec; the descriptor pool, the link fragment and writing the bundle (about 21 MB); and, for every **dirty unit**, translation and optimization of all its specs and of the specs whose bodies they copy |
| M7 (research) | replay | the rest of the list above |

So the aim is not fully reached by any step that has a design. What M6 removes is the per-spec
work for units that did not change.

## What is known about monomorphization

- **Measured:** 24.4 s of the cold self-compile, under one timer, which also contains the checks
  that walk every node (three run by default). The post-mono passes measure about 3.4 s (median;
  one run split as representation 1.6, inlining 0.64, optimizer 1.3). The 3.8 s of wall time that had no timer was timed by part 04 step C0: graph load 0.10 s, id
  assignment 3.3 s, the pre-mono passes 0.34 s. Computing the monomorphization keys of part 01 costs +2.3 s per build, unoptimised.
- **By code reading, unmeasured:** most of the 24.4 s is the work loop that translates one spec
  at a time, each item starting from a fresh solver store.
- **A spec's node is final when its work item ends, except for:**
  1. pruning, which turns leftover number variables into `Int` (after step M-1: from the checker's static classes only; before it, from the
     taint table as it stands at the end of the loop), and recomputes constructor shapes from the closed nodes;
  2. a spec marked dirty by a later join, which is translated again at its joined type and its
     node overwritten;
  3. the Dynamic check, which rewrites print types in nodes.
  The merge of converged specs reads registry types only and remaps references between specs
  that share one symbol. It can change emitted text: the kept body is a choice among bodies
  that can differ (13 of 918 merges on the self-compile, part 03 B6). Step M-1's bit 4 makes
  that choice order-free. One settle pass reads lambda homes
  from nodes.
- **Number taint.** Before step M-1 a run-wide table maps a type variable to its class: it starts
  with the type checker's classes, and at the end of each item the compiler added an entry for
  each variable that proved to be a number in that spec, which other specs of the definition
  then read. That sharing made the result depend on work order. Step M-1 removes it: a spec
  reads the checker's static classes and its own solver store, nothing else, in translation, in
  the kernel-licence checks and in the final prune. The harvest is no longer read (the prototype still runs it; step M-1 deletes it).
- **Run-wide state crosses between items in many places.** Besides
  joins of demands that share a key (rare: 0 to 1 flush rounds on the self-compile): the
  demand-qualified members used by the recursive lambda-set tie-break; the call memo, which
  skips the enqueue when a spec was already demanded; the record of lambda ids first minted per
  spec; lambda-set signatures, inferred lazily in demand order and checked against the taint
  table; flex marks read by a settle pass; widened keys fixed by the first creator; ports; the
  spec budget; and the id counters (SpecIds, member and family ids, type-variable ids, lambda
  ids). Step M0 turns this list into a table.

## Design

### Records

| Record | Found by | Valid when | Holds |
|---|---|---|---|
| Signature, per definition or cycle | the definition's name | its body hash (after the pre-mono passes), and the signatures it references are unchanged | the lambda-set signature in stable form |
| Translation record, per spec | the spec's filing key and stored type (see the note on hashing below) | every entry of its **read set** still has the recorded hash | the read set as (input, hash) pairs; the **effect log**; the record hash of its node (part 01 N6), for verification |
| Slice record, per spec | the spec | its **combined slice** is unchanged | its **contributions** to the whole-program decisions, and its part 04 slice hash |
| Read snapshot, per spec | the spec | with its translation record | the values the item read from shared state, in order, for rebuilding it alone |

**Hashing the stored type.** The filing key's type hash writes an open number as `Int`
(`MonoKeys.keyTypeHash`), which is exactly the difference step M-1's join re-translates on. A
record made at an open number must not validate for `Int`: the stored type in a record's key is
hashed in a form that keeps an open number apart from `Int`, with leftover variable ids
normalised. Records and slices use part 04's 128-bit hash; part 01 N6's record hashes are 104
bits and are widened for this use.

A record is found by name and then validated entry by entry, as rustc's incremental compilation
does. Its key cannot be a hash of the read set, because the read set is only known from the
record. Three rules make that validation sound:
- a read that found nothing is recorded too, so that the entry appearing later is a miss;
- entries are validated in the order they were read, because evaluating one can itself have
  effects (a signature is inferred on first use);
- the effect log records each demand with its type, since a second demand of a spec joins the
  types and can mark it dirty.

- **Read set:** everything the translation of the item consulted. At least: the body, following
  links and taking the whole cycle for a cycle member; the demanded and stored type with its
  lambda sets and the demand-qualified members; the first-minted lambda ids when the item is a
  re-translation; callee annotations, declared arities, kernel-alias status and alias chains;
  signatures; type declarations (unions, constructor tags); kernel facts and licences;
  free-local tables; config. (The spec budget and widened keys are not entries: caching is off
  when a budget is set.) M0 completes this list. Config coverage is checked by
  `check-config-hash-coverage.py`, which today scans only `Compiler/GenerateMlir`; step M6
  extends it.
- **Type-variable ids** are numbered by one pass over the whole merged program, so an edit
  shifts later ids. After step M-1 no record names one across specs. Ids left inside a node are
  normalised by order of first appearance, as the body hash of part 01 N6 does.
- **Effect log:** every write the item made to run-wide state, in order. In particular every
  spec the node *references*, not only the demands it enqueued: the first caller of a spec
  enqueues it and later callers do not, so a log of enqueues would lose a callee when its first
  caller is edited away. The log is what lets the compiler discover the live spec set without
  translating.
- **Stored form of ids.** Part 01's names cannot be used inside records: spec hashes use the
  final type, lambda names are assigned at code generation, and member tokens are one-way
  hashes. Records use the filing key for specs, item-relative ordinals for lambdas and type
  variables, and full member key trees (part 01 N6). Replay maps them to this run's ids.

### One combined slice per spec

Part 04 validates a fragment by a slice computed from each spec's **optimized node**. With no
node for an unchanged spec, the tempting shortcut is to keep its old slice hash and check that
"the facts it used are unchanged". That is unsound: a fact the old output no longer mentions is
invisible. Example: a wrapper type `W` was erased last build, so spec A's optimized node does not
mention `W`. A new use elsewhere makes `W` non-erasable. Nothing in A's old slice changed, so A
would be reused with `W` still erased.

An earlier draft answered this with a chain: a summary and an input slice per spec per pass.
Research (`post-mono-stages-groundwork.md`) showed the chain buys nothing. With no stored
nodes, a spec that is invalid at any pass cannot resume there; it is rebuilt from translation.
So the design is:

- **One combined slice per spec, taken when its translation ends.** It hashes the translation
  record together with the whole-program verdict on everything the item-end node mentions: every
  type (these are the types before erasure, which closes the example above), every member,
  every callee, closed over the bodies the spec copies and the specs those verdicts name. If it
  is unchanged, every later pass's result for the spec is unchanged and its part 04 slice hash
  stands. If it changed, the spec is rebuilt and every pass reruns for it.
- **Three things exist only after the item ends**: hoist content hashes, the struct-return,
  parameter-split and hashed-worker call sites, and the names of lambdas owned by other specs.
  For these the spec's stored contribution list doubles as its key list.
- **Contributions.** Between the end of the loop and code generation there are 38 steps, of
  which 13 make whole-program decisions. Per spec, the cache stores its contribution to each of
  the 13 and the keys it consults there. No step reads another spec's node as that same step
  has rewritten it (the inliner copies from a snapshot; AbiCloning and call staging read an
  unmodified graph), so contributions are well defined.
- **Size is the open question.** Contributions are close to the node's skeleton for the
  representation passes (every type at every value-flow point) and for AbiCloning (every
  closure), and small after that. If they are not much smaller than nodes, this route is the
  fallback under another name. Nothing here is measured; M0 counts it.
- **Order-dependent choices.** All order dependence between specs in these steps comes from id
  counters and "first in SpecId order" picks. Nine such choices are sound under replay but would
  cause needless rebuilds. All nine are settled by part 03 (B3 to B6) and step M-1 (bits 2, 4,
  256 and the widened constructor shapes); only the three latent ties of M-1 step (c) remain.

`design_docs/incremental-builds/10-thin-link-design.md` covers 6 of the 13 decisions and is out
of date in two places: settled rows also decide merge classes and every spec symbol under
stable names (an earlier experiment missed this because it ignored digits in symbols), and its
two proposed settle fixes were never implemented.

### Dirty units need all their nodes

Part 04 regenerates a dirty unit whole. With no stored nodes, every spec of a dirty unit must be
rebuilt, not only the spec that changed. Measured on the self-compile dump
(`unit-sizes-and-dirty-units.md`), under part 04's original rule of buckets by source
definitions: 542 units, median 26 specs, but 61.6 % of all specs sit in units larger than 500 and
the largest holds 5,525 (`List`). A new instance of `List.map` would rebuild about 11,000
specs, roughly 5 s of translation at the average cost per spec, which is most of this part's
saving.

The remedy is in part 04's unit rule, now changed: bucket counts come from the module's spec
count in size classes of 256. That gave 594 units with at most 289 specs each in simulation (as built in part 04: 533 units, at most 262 specs on the measurement snapshot; 539 on the current source, 574 fragments with the descriptor pool and the link fragment), and the same
edit rebuilds about 830 specs. A module crossing a size-class boundary is rebuilt once; adding
up to 5 specs to any module crossed none in simulation. Units are buckets by symbol hash, so a
new instance of a generic can land new specs in several buckets: part 04 C1 measured that edit
(fixture e4) at 5 dirty units and 624 specs, not one bucket. As built, the count uses specs with
a node in the **final** graph (after prune, merge and inlining), so an unchanged spec's unit is
known only after the liveness decision; and the descriptor pool is regenerated from the type
registry on every build. M3's design must cover both.

Beyond that, the real fix for this route is reuse of individual functions inside a dirty unit.
The bytecode writer already encodes each function on its own, and its bytes depend on the
module only through table indices, so splicing a cached function needs a walker that remaps
those indices and re-adds the function's table entries (part 04 calls this an op codec). That is a later step if M0 shows dirty units still dominate.

Other units' nodes are also needed where a step copies bodies: inlining, constant thunks and
bytes fusion. That set is a transitive closure. Its size is unknown: no existing output records
inlining edges.

### Rebuilding a node

A node cannot be rebuilt after the loop by simply translating again: translation would then see
the registry's final joined types and recomputed demand-qualified members. An earlier draft ran the replay walk twice. Research found a cheaper way:

- **Store the values an item read from shared state, in read order**: memo hits,
  demand-qualified and first-mint entries. Probably dozens to a few hundred entries per item,
  most of them one bit.
- **A frozen translation mode**: reads are served from that snapshot and from the end-of-walk
  key-to-id tables, writes are checked against the effect log, and fresh ids are local to the
  item. Any spec whose record hit can then be rebuilt alone, at any time, so nothing has to be
  predicted in advance.
- **Preconditions:** the six counters that reach output (SpecIds, member ids, family numbers,
  type-variable ids, lambda ids, `$ka` names) must be local to the item or looked up by key.
  `$ka` names already are (part 03 B2), and SpecIds and member ids no longer reach output under
  stable names; what remains is the ids that land inside nodes. And the registry's key mapping
  must stop being emptied (today at assembly, in prune and in `clearLssTables`).

### Replay

Pop an item; find its translation record by filing key and stored type; validate its read set;
on a hit apply the effect log; on a miss translate as today and record. Replay equals a full
translation only if the read set and the effect log are complete. That is a claim to be tested,
not a property of the construction.

## Order dependence of the global phase

Replay is sound only if the same work in a different order gives the same result. Part 03's
solver probe (`test.shuffleSolver`) showed it did not: 5 of 1,935 end-to-end programs differed
in meaning-bearing output, and the self-compile in 6 operations (names only). The five programs
pass their checks in the default order under the baseline and the fix; the shuffled outputs
were compared as MLIR text and not run, so "no order produces wrong code" is inferred. This section records the research (2026-12-22) and the solution, which step M-1
lands. The prototype is out of tree: `/tmp/stable-ids/order/order-free-2.patch` (9 files) and
`order-free-2-tests.patch`, flag `mono.lss.orderFree`, recommended value 222. Rebased on the
current tree (after part 04 C3 and the rebase onto master) as
`/tmp/stable-ids/m1-research/rebase/order-free-3.patch`; follow-up research of 2026-12-22 is under
"Follow-up research" below and raises the recommended value to 478 (222 plus the new bit 256), and
then, after a counterexample was built ("Stale demands: the counterexample and two fixes"), to
**328158** (478 plus the new bits 65536 and 262144).

The probe is valid: it picks among pending specs and permutes the dirty lists, both free choices
of a correct solver. It was strengthened to draw from the whole work list (seeds above 50).

### Causes and fixes

| Cause | Reaches | Fix (flag bit) |
|---|---|---|
| **Number taint shared between specs of one definition**: a spec's translation read taint that another spec of the same definition had harvested, or not yet. Root cause of 4 of the 5 programs. | which specs are demanded; representations | **A spec reads only its own solver store and the checker's static classes (8).** No harvested entry is read, its own from an earlier translation included, and the harvest is deleted. Soundness was reviewed: every reader goes through one view; signatures, translation and prune now agree; licences only get more conservative; a leftover number variable stays boxed, which MONO_021 allows. Two hand-written test programs give byte-identical MLIR with and without it. A fixpoint variant (bit 1) is equally deterministic but generates more code and more work, so it is not used. |
| **Stored type of a spec**: a key treats an open number and `Int` as equal, and the first demand's type was kept. | one call decision in 1 program | **The stored type is the join over all demands, with open number joined with `Int` giving `Int` (64).** The join is monotone and of finite height; a late `Int` demand marks the spec dirty and it is translated again by the existing path for grown stored types. `Float` is always a separate key, and member keys already map an open number to `Int`. Members can still go stale when a key moves on re-translation (see "Follow-up research", stale demands and dead members); they do not reach output. |
| **Stale `Int` demands**: a superseded translation's demand at `Int` stays joined into its callee, so the callee's stored type, and through it its lambda set and symbol, depends on which translations happened to be superseded. Built as programs Cx14, Cx16 and Cx17; names only, no wrong result. | symbol names in 3 hand-written programs; nothing on the corpus or the self-compile | **An open number is closed to `Int` when a spec is enqueued, before keying and storing (65536).** The key already treats the two as equal and prune closes them anyway, so the ABI is unchanged; a number join can then never mark a spec dirty. Prototype only. |
| **Recursion tie of a root lambda's member**: `demandQualifiedFor` recognises the member only after some spec has minted it, so the tie depends on order even with no re-translation. Latent at 478; exposed by bit 65536. | 6 end-to-end programs with bit 65536 alone | **The spec's own ground members are recognised directly (262144).** Prototype only; its effect on LSS_018's termination rests on test runs. |
| **Constructor-row settle**: a fold in SpecId order that is not commutative. | names of 3 specs on the self-compile | Sort the rows canonically (2). |
| **Merge of converged specs** kept the smallest SpecId. | names | Keep the least canonical type (4). |
| **Stale specs** left by superseded translations entered the settles and the merge. | nothing measured | Drop unreachable nodes before the settles (16). |
| **Member tie-break** picked the smallest member id. | nothing: it never fires on any program tried | Least stable member token (128). |
| **Constructor-shape representative** | nothing measured | widened unconditionally; output with flags off is byte-identical |

### Evidence (prototype, value 222)

- End-to-end programs: seeds 1 to 20 and 51 to 55 on 1,932 programs: the same set of
  operations in every seed. At the time the comparison ignored the order of top-level
  operations (93 stress programs differed in that order only, because emission followed
  SpecIds). Part 04 step C1's canonical emission order has since landed and removed that: see
  "Follow-up research".
  Three programs failed to compile under one seed each (`HttpMultipartTest` seed 14,
  `ModifyMVarCounterStress` seed 6, `MixedAlloc` seed 16). Explained: a package-cache race in
  the builder, not the solver (see "Follow-up research").
- Self-compile: seeds 1 to 5, 51 and 52 each equal the unshuffled build (72,339 operations then; 73,558 on the current tree).
- Flags off: byte-identical to the baseline.
- Clean-build output against the baseline: 7 operations renamed on the self-compile (5
  constructor-row symbols, 2 `Maybe.Nothing` specs; the comparison lists 14 one-sided keys, an
  old and a new name for each); 11 end-to-end programs change, and all pass
  when run. Code size on the end-to-end suite falls by 1,824 operations.
- Cost: 22 extra translations on the self-compile (23 against 1; 24 under one seed); no measurable time (timings were taken on a
  loaded machine and are not evidence).
- The new unit test and the edited gate script were not run at the time; both have now run and
  pass (see below).

### Follow-up research (2026-12-22, on the rebased prototype)

Scratch: `/tmp/stable-ids/m1-research/{rebase,stale,picks}/` (patches, scripts, logs). Nothing
is in the tree yet.

**Rebase and gates.** `order-free-2.patch` applied to the current tree without conflicts
(`order-free-3.patch`).
- Flag off: self-compile byte-identical to the current compiler's output.
- Flag 222, unshuffled, two runs: byte-identical. Against the current output 7 operations
  are renamed (14 one-sided keys in the comparison), as before. The self-compile is 73,558
  operations for the current source and 73,969 for the patched source the gate compiles.
- `MonoJoinNumbersTest`: 4 of 4 pass.
- Shuffle gate, solver seeds 1, 2 and 51: 1,934 end-to-end programs and the self-compile are
  **byte-identical** to the unshuffled build, top-level operation order included.

**The three compile failures.** Not reproducible: each program compiles under seeds 0 to 30
with one output, on the rebased and the old prototype compiler. Cause: for a `--local-package`
the builder keeps one shared copy under `~/.eco`, and `refreshLocalPackageIfStale`
(`Builder/Deps/Details.elm`) deletes and recopies it in place when a build arrives from a
different source copy, while other processes read it without the lock ("IO error: file not
found"). Reproduced in an isolated `ECO_HOME`: 2 of 75 compiles crash with two kernel copies
alternating, 0 of 75 with one. This is a builder bug in its own right (concurrent builds from
different copies of a local package); proposed fix, untried: key the cached directory by
fingerprint, or copy to a staging directory and rename into place. Until fixed, parallel gate
runs each use their own `ECO_HOME`.

**Stale demands.** The check first planned (every demand of a superseded translation is
covered, under the same key, by a demand of its replacement) **fails**: 4 violations in 3
end-to-end programs (`BytesLoopNearMissFusionTest`, `BytesLoopFusionShapesTest`,
`TestFuzzSmokeTest`). Translation is not monotone in "open number becomes `Int`": a key can change, not only grow.
Three mechanisms, all of the same kind: a provisional constructor member (`c|Box`) is not
grounded while its arrow type still holds an open number and grounds to a new id once it is
`Int`, which moves the constructor's spec to another key; a number-multi let instance puts its
instance tag in the family key, so the two translations mint different lambda members; and
kernel devirtualization can leave the callee spec dead. Minimal program for the first:
`wrap x = Box (\o -> ( o, x ))` demanded at an open number first and at `Int` later. The spec
left behind is demanded only by the superseded translation, is unreachable, and is dropped (bit
16). What matters for "clean equals incremental" held on every run:

| Run | Re-translations | Literal-check violations | Superseded-only specs still reachable | Stale part in a reachable stored type |
|---|---|---|---|---|
| End-to-end corpus, unshuffled (1,937 programs) | 333 | 4 | 0 | 0 |
| End-to-end corpus, seeds 1 / 2 | 314 / 322 | 4 / 4 | 0 | 0 |
| End-to-end corpus, seed 51 | 107 | 0 | 0 | 0 |
| Self-compile, unshuffled / seeds 1 / 6 | 21 / 21 / 23 | 0 | 0 | 0 |

A control with a spec budget of 1 triggers only the per-re-translation check; its target is
dead, so the end-of-run counters stay at zero. **No run has ever made an end-of-run counter fire,
so the gates have no positive control yet.**

**A blind spot in the check as implemented (found in review, argued from the code, not
demonstrated).** The check compares stale demands against the join of the final, reachable
translations' demands. But those translations were themselves made at the stored types in
question. A recursive spec demands itself at its stored type, so a stale `Int` in it is covered
by its own final demand and counts as zero; the same holds around any cycle of specs, and for
specs only the `Int` body demands. Sketch: a superseded translation demands `f` at `Int` and
its replacement moves to another key (the pattern of all four recorded violations); another
caller demands `f` at an open number; `f` recurses. The fix is to compute the reference join as
a least fixpoint from the root demands (or leave out demands made from inside the target's own
cycle), and to compare it with the stored type. Until then a zero is evidence for acyclic demand
paths only. A second gap: a spec can be translated up to 5 times inside one work item
(`specializeNodeSaturating`), and demands from the discarded passes are counted as final.

This is evidence, not a proof: within one key two demands differ only in number against `Int`, top
provenance and boxed-variable ids, so a stale demand can only add `Int` where every final demand
has an open number; no case of that was found, and none is excluded by argument. The corpus was run
on the old prototype tree and again on the rebased tree (1,938 programs, 4 seeds) with the same
counts. Check patch: `stale/stale-check.patch`.

**Stale demands: the counterexample and two fixes (2026-12-22, later the same day).** The blind
spot is real. Scratch: `/tmp/stable-ids/m1-research/stale/` (`fixpoint-check.patch` on `fp-base/`,
programs in `cx/src/`, rows in `runs/{fp-e2e,f3-D-e2e,f4-e2e}/rows.tsv`, self-compiles in
`logs/{fp-self,f3-self,f4-self}.txt`). The checker bit adds 4096 to each value below.

- **The check was fixed and extended.** Discarded saturation passes count as superseded
  (7,304 on the self-compile). A variant leaves out of the reference join every demand made from
  inside the target's own cycle and counts the reachable specs whose stored type is above it
  (`sdSccCand`). New work orders: 1001 (most superseded translations), 1002 (fewest), 1003
  (oldest first). Limit: a spec demanded only from inside its own cycle has no reference and is
  only counted (446 on the corpus, 1,794 on the self-compile).
- **Positive controls exist.** `sdEndUncSup` fires on Cx5 and others, `sdEndUncDead` on Cx15;
  `sdEndNoFinal` and `sdSupOnlyLive` fire only under an injected fault (bits 16384, 131072). Cx6
  shows the blind spot itself: the old counter is 0 and `sdSccCand` is 1.
- **Counterexamples.** Cx14, Cx16 and Cx17 each give two outputs at 478, by seed. In Cx14 the
  stored lambda set of `f` is `{408 410}` or `{408}`, so its symbol differs; the ABI and the
  operations are the same and every seed run printed the same values. In Cx5, Cx8 to Cx11 and
  Cx15 the stored type is stale but the bytes are equal, because an open number becomes `Int` at
  prune anyway: only the lambda set leaks out.
- **The corpus does not show it at 478**, and a first fix alone makes it worse:

| Value | Seeds | Programs with more than one output (of 1,938) | `sdSccCand` | Re-translations over the corpus |
|---|---|---|---|---|
| 478 | 0, 1, 2, 51, 1001, 1002 | 0 | 0 | 0 (seed 1002) to 473 (seed 1001) |
| 478 + 65536 | 0, 1, 2, 51, 1001, 1003 | **6** (the Combinator programs: CCons, CFlip, ListString, TPipe, TThrush, `CombinatorTest`) | 0 | 0 |
| 478 + 65536 + 262144 | 0, 1, 2, 51, 1003 | 0 | 0 | 0 |

- **Self-compile:** byte-identical across seeds 0, 1001 and 1002 at 478, and across 0, 1 and
  1003 with both fixes; no candidates. Re-translations fall from 21 to 25 (1 under seed 1002)
  to 1 (`List.cons`, by a lambda-set join; not traced).
- **Rejected:** "reset and re-translate" (bit 32768) gives one output on these programs but
  leaves a candidate on Cx14 (seeds 1 and 5), and by reading cannot reset a spec demanded only
  inside a cycle.
- **Effect of both fixes on clean output:** 72 end-to-end programs change, 41 in names only and
  31 in code, total size about the same; 66 pass their CHECK lines before and after. The other 6
  were not run: their text MLIR does not parse with or without the fixes ("redefinition of SSA
  value"), which is a separate fault to look at. The self-compile changes in two list-function
  specs.
- **Not a proof.** Bit 65536 removes the number cause by argument; lambda-set joins can still
  re-translate. Stored types were compared across seeds only through output bytes and
  candidates. With bit 65536 on, `sdSccCand` is zero almost by construction, so the gates that
  carry weight are byte equality across seeds (1001 to 1003 included) and the re-translation
  count. Not run: the Elm tests, the JVM path, bootstrap, timing.

**Representative picks.** None of the three changes output.

| Pick | Where | Result |
|---|---|---|
| Hashed-spine first template | `HashedSpine.promote` | Cannot reach output: `retarget` rewrites the template to the spec's own type, and every reader (`generateHashedWorker`, `push`, the kernel signature, the constant `CallInfo`) ignores the rest. No spec was reached by two differing templates anywhere on the corpus, so the permutation probe never fired; this rests on the argument. |
| Type-table representative | `Context.getOrCreateTypeIdForMonoType` | Cannot reach output: readers hash the layout key or read only shape, field names and ABI. A "last seen wins" probe swapped the representative 1,441 times over 142 programs (old tree; 779 times on its self-compile) and 974 times on the rebased self-compile; output identical. |
| Closure-kind and cloning representatives | `AbiCloning` | Kind ids are stable hashes and never reach MLIR. One first-seen pick remained: `papScan` takes the first matching group in a bucket. **Fixed under new bit 256** (value 478): a bucket's groups are sorted by their representative's owner. Clean output unchanged on 1,937 programs and the self-compile. |

All probes, separately and together, gave byte-identical output on the end-to-end corpus and
the self-compile (old and rebased trees). Patches: `picks/picks.patch`, `picks/picks-rebased.patch`.
A sweep for other encounter-order picks found nothing live, and three latent ties never
observed: `ownerSymbol` falls back to a SpecId for a spec with neither symbol nor mapping;
owners with equal symbols fall back to walk order; groups with equal sort keys keep insertion
order. Not checked: the JVM back end; the end-to-end corpus on the rebased tree with the picks
patch; the sweep was by search and reading and may not be exhaustive.

**Dead members.** A superseded or unreachable translation also leaves entries in the lambda
member table; nothing removes them. They do not reach output. Readers of the table after the
loop: `MemberNames` and `canonMember` (merge remap, constructor-row settle, the bit-128
tie-break) use content tokens, not numbering; `AbiCloning.kindIdFor` sees stamped (reachable)
members only; member origins, arity, borrow and wrapper erasure look up by id; the blocked-member
list (all recursion-tied members, dead ones included) is put in the cloning index, with 0 dead
ones measured; family numbers
appear only inside capture signatures, which the tokens re-hash; code generation uses the stable
kind hash. Counts: 15,725 dead of 79,235 members on the self-compile (mostly provisional ids
that grounding replaced, not superseded translations). A test bit (8192) that prunes the table
to live members before the settles gives byte-identical output: 16 of 16 pairs on the
counterexample and the 3 violating programs, 7,752 of 7,752 on the corpus (seeds 0, 1, 2, 51),
2 of 2 self-compiles (seeds 0 and 6). Patch: `stale/dead-members.patch`. Caveats: this holds
because names come from tokens (`names.stable`, on by default but switchable; with it off
`varSuccPass` could reuse a dead member's id visibly, so **caching is off when `names.stable` is
off**); the live-member closure is the researcher's own traversal; adversarial
injection of extra dead members was not tried; the JVM path was assumed to read the same output.

### What stays order-dependent

| Item | When | Handling |
|---|---|---|
| **Stale demands.** A translation that is superseded has already joined its demands into its callees' stored types and may have created specs and lambda members only it wanted. Which translations get superseded varies with order (14 to 23 re-translations on the self-compile and 107 to 333 over the corpus, by seed and tree). | every build | **The stored type is defined as the join of the demands of the final translations of reachable specs.** Two end-of-run gates, required in M-1 (step f): no stale contribution to any reachable spec's stored type, and no reachable spec demanded only by superseded translations. At 478 this fails on three hand-written programs (a stale `Int` changes a lambda set and so a symbol; see "Stale demands: the counterexample and two fixes"), though not on the corpus or the self-compile. **Fixed in the prototype by bits 65536 and 262144**, which remove number-driven re-translation altogether; lambda-set joins can still re-translate (once on the self-compile), and no proof covers those. The gates of step f stay: byte equality across work orders including the adversarial ones, the re-translation count, and the cycle-excluding candidate count. The stricter per-re-translation coverage check does not hold and is not a gate. With a spec budget the gates would fail, and caching is off then. Dead lambda members do not reach output (see "Follow-up research"). |
| Widened keys past the spec budget | only when a budget is set; the default is unlimited | caching is off when a budget is set |
| Representative picks: the hashed-spine first template, and the type-table and closure-kind representatives | settled: two cannot reach output, the third is fixed by bit 256 | see "Follow-up research"; three latent ties remain, to be given a stable fallback in M-1 (step c) |

### What an edit forces (measured on the six edit fixtures, 55,085 specs)

| Fixture | Edited definition's specs changed | New specs | Removed | Other unchanged items whose result changed |
|---|---|---|---|---|
| e1, new function with a lambda | 2 | 4 | 0 | 0 |
| e2, lambda inside a function | 2 | 3 | 0 | 0 |
| e3, body edit | 1 | 0 | 0 | 0 |
| e4, new generic instance | 1 | 5 | 0 | 0 |
| e5, new constructor | 3 | 1 | 0 | 0 |
| e6, lambda before a sibling | 1 | 3 | 2 | 2, re-keyed (the part 01 N9 gap) |

On these six fixtures no unchanged item kept its key and changed its translation. The fixtures
are edits in two modules, measured with the two earlier flag values (199 and 206), not 222.
Other edits do force an unchanged spec to be translated again under the same key: a new `Int`
demand on a spec demanded only at an open number, and a new lambda joined into the lambda set
of an existing higher-order spec. Its body is at hand, because the graph load runs on every
build.

### Facts to cache, and the rule

Per spec, keyed by filing key: the whole **read set** of "Records" above, which includes its
definition's body hash, the callee facts it read (signature, annotations, alias verdicts),
type declarations and constructor tags, kernel facts, arities, free-local tables and config;
its stored type; and its members, which are keyed by content. After the loop: the constructor
rows per constructor, and the merge class per final key.

**Rule.** A spec is translated again when any entry of its read set, or its stored type, differs
from the record. Then the rows and merge classes of the affected constructors and keys are
recomputed.

### Clean equals incremental

Joins only grow. A fixpoint started from a previous build's stored types would therefore settle
at or above the clean build's result, not at it: a demand whose demander was edited away would
survive. So:

- **The rule is evaluated only inside the replay walk**, which starts from the roots with an
  empty registry. Stored types are rebuilt from the demands of the items replayed or translated
  in this build. A cached stored type is a key to validate a record against, never a seed.
- A record whose stored type differs from the one rebuilt so far is a miss, and the spec is
  translated; if the type grows later, it is translated again, as in a clean build.
- This is why the stale-demand gates of step M-1 matter: a stale contribution to a reachable
  stored type would be an order-dependent part that replay cannot reproduce. Replay needs
  nothing from superseded translations as long as both gates are zero.
- Step M7 (no replay walk) would need the seeded form, and with it delete-and-rederive: reset to
  bottom every fact derived from a changed fact before iterating.

### What this changes in this part

- Taint is a fact of one spec's own store. No record names a taint entry.
- The settles and the merge are functions of sets, so replay order does not matter for them.
- Translation records with read sets, the effect log, the combined slice and the replay walk are
  still needed. The stored type is a validation key, as above.
- Part 04 is unaffected: it reruns the whole global phase in a fixed order.

### Step M-1: land the order-free solver (before M0)

| # | Work | Check |
|---|---|---|
| a | Start from `order-free-3.patch` (already rebased; no conflicts) plus `picks-rebased.patch`, plus the two fixes of `fixpoint-check.patch` (`stale/`), and make the behaviour the default: bits 2, 4, 8, 16, 64, 128, 256, 65536, 262144 (value 328158). With 65536 on, check whether bit 64's join of numbers is still reachable and delete it if not. Delete what it makes dead: the harvest functions and the harvested table, the taint-sharer and dirty-reader tables of bit 1, the prototype's logging and dump bits (1024, 2048), and the annotation-id exclusion if nothing else uses it. The member tie-break uses one order whether or not `names.monoKeys` is on, so turning that on later renames nothing. Clean output changes, so bump the cache stamp token.  The test bits (4096 stale counters, 8192 dead-member pruning, 16384 and 131072 fault injection, the pick probes; the rejected reset fix 32768 is dropped) move to `test.*` flags and stay out of the cache stamp. `check-config-hash-coverage.py` does not see flags read in Monomorphize, MonoOpt or the pipeline (bit 256 is read there), so coverage of these flags is checked by hand until step M6 extends the script. | Self-compile and end-to-end output equal the prototype's. |
| b | Invariants: amend LSS_010 (the stored type is the join over demands, open number joined with `Int` is `Int`), LSS_018 (the canonical member is the least stable token), MONO_028 (in the solver engine taint is per spec and nothing reads harvested taint; the substitution engine is unchanged), MONO_021 (a variable that only another spec's harvest would have marked as a number stays a boxed variable; this must be worded so it does not contradict MONO_002's ban on leftover number variables in output); add one for "the global phase's output does not depend on work order". Update the theory documents that describe taint harvest (`monomorphization.md`), part 03's header and the master plan, which still hand this to M7. | Review against the code. |
| c | The three representative picks are settled by research (two by argument, one by bit 256). Remaining: give the three latent ties a stable fallback (`ownerSymbol` without symbol or mapping, equal owner symbols, equal group sort keys), check the picks on the JVM back end, and write the two arguments into the code as comments at the pick sites. | The permutation probes kept as test bits; end-to-end corpus and self-compile identical with each. |
| d | Gate: `order-shuffle` shuffles the solver by default, seeds 1, 2 and 51, nothing tolerated, byte equality including operation order (part 04 C1 has landed), self-compile included (about 8 GB per seed, one at a time). The gate gives each run its own `ECO_HOME`, or the package-cache race is fixed first (see "Follow-up research"). The unit test `MonoJoinNumbersTest` joins the Elm tests. The seeds gain the adversarial orders 1001, 1002 and 1003. | The gate passes at 328158 (prototype evidence: 1,938 programs under seeds 0, 1, 2, 51 and 1003, and the self-compile under 0, 1 and 1003). |
| e | Gates: Elm tests, full end-to-end, JVM, descriptor equality, names locality, bootstrap. One cold and one warm self-compile on a quiet machine. | All pass; time within noise of before. |
| f | The stale-demand gates (see "What stays order-dependent"): two end-of-run counters from `stale-check.patch`, reported in the stats: stale contribution to reachable stored types, and reachable specs demanded only by superseded translations. The check is fixed in research (`fixpoint-check.patch`): discarded saturation passes count as superseded, a cycle-excluding candidate count is added, and positive controls fire each counter. The counterexample was built, so the two solver fixes of step a are required, not only a gate. Then: counters and candidates zero on the self-compile and every end-to-end program, unshuffled and under every shuffle seed, at value 328158; Cx6, Cx14 to Cx17 and the six Combinator programs kept as tests, each with one output across seeds. Still to do here: trace the one remaining re-translation (`List.cons`, a lambda-set join) and decide whether lambda-set joins can leave a stale part; re-check LSS_018's termination argument with bit 262144; give specs demanded only inside their own cycle a reference, or argue they need none; look at the 6 programs whose text MLIR does not parse. The gates also run in replay builds from M1 on, because replay's hits and misses supersede a different set of translations. If either is not zero, stop and design retraction before M0. Keep the dead-member pruning bit (8192) as a test probe in the gate: output with and without pruning must be identical. | The counters; pruning on equals pruning off. |
| g | Fix the package-cache race in `refreshLocalPackageIfStale` (fingerprint-keyed directory, or stage and rename). Independent of the solver; can land separately. | The alternating-copies reproduction: 0 crashes. |

## Identifiers

Part 01 made emitted names stable. This part needs stable ids inside monomorphization as well.
They are built in part 01 step N6; the table records what each one is and why the obvious form
does not work:

| Id | Today | Needed |
|---|---|---|
| Type-variable ids, source-lambda ids, arrow ids | one supply over the merged program | **normalised when hashing** a body (numbered by first occurrence within the definition). Do not renumber the graph itself: a definition's annotation variables and their occurrences in its body share one id through the module's solver roots, and source-lambda ids share one integer space with lambda-set member ids. |
| SpecIds inside records | run-order integers | the registry's filing key (global plus demanded type) |
| Lambda ids inside records | run-order integers | (owning item, ordinal within the item) |
| Member and family ids inside records and signatures | run-order integers | full member key trees |
| Local-name counters (`_pi`, `_eta`, `_kv`) | per definition under `names.stable` | done (part 03 step B2) |

**MUST be revisited in this part: two identities for one thing.** After part 01 the code has
two identities for a spec and two for a lambda:

| Entity | Identity in emitted names (part 01 N2, N4) | Identity inside monomorphization (part 01 N6) |
|---|---|---|
| Spec | a hash of the global and its **final** type, known after the loop | the filing key: the global and its **demanded** type, known when the spec is created. Constant specs made by the optimizer and merged specs have no single filing key. |
| Lambda | (owner symbol, ordinal) over the **final** body, which includes inlined copies and closures the optimizer adds | (owning item, ordinal) over the item-end node, a different set of closures |

These are not two spellings of one thing: they number different sets. Research recommends one
structural identity for both uses:
- **Spec:** the filing key, which is order-free and known when the spec is created. A merge
  class takes its least filing key; hoists are named by content.
- **Lambda:** (originating item, ordinal at item end) plus a copy path for inlined copies.

Keeping two would still need this form inside the records, and leaves a needless rebuild
whenever the owner of a clone representative changes its earlier closures. Unifying changes
emitted names once. Neither option removes the sibling-lambda ordinal shift (part 01 step N9).
Step M4 is the decision and must not be skipped.

## Steps

| Step | Adds | Checked by |
|---|---|---|
| **M0** | Measurement only. (a) Sub-timers: the work loop, each settle pass, merge, naming, prune, each check, signature inference. (Graph load, id assignment and the pre-mono passes are already timed: part 04 C0.) (b) Time per item. (c) The table of run-wide state: who writes each piece, who reads it, whether order matters; as it stands after step M-1. (d) Read-set hashing without reuse, and predicted translation-record hits per edit over the edit corpus. (e) Per edit: the dirty units, the specs in them, and the closure of specs whose bodies they copy. This needs the monomorphization-keys dump to write reference lists instead of counts, and logging of inlining, constant-thunk and bytes-fusion copies. (f) Contribution size against node size, per decision. (g) The typed-IR decoder timed on data the size of the mono output. | **Go/no-go:** on a one-function edit and on a new instance of a library generic, the work loop, minus an assumed 25 % of it for replay, minus the measured cost of the keys and read-set hashing, minus the measured translation time and post-mono pass time of the specs counted in (e) and of the body-copy closure, minus modelled costs for the decisions on contributions, combined-slice hashing over every spec (part 04's slices alone cost 1.9 s) and record input and output, saves at least 8 s. The 8 s is a chosen bar (about a third of the 24.4 s), not a derived figure. |
| **M1** | Replay prototype in one process: translate and record with ids in stable form , then (i) replay the same program from the records and compare, which tests the effect log; (ii) apply an edit in memory and replay the edited program from the first program's records, which tests the read set. Includes a record form for a re-translated spec, and an assertion that signature inference never mints a qualified member. | Replay cost against the loop (stop if over 25 %). **State equality:** after the loop, the run-wide state from replay equals the state from translation on reachable specs and live members, in stable form, after dropping unreachable nodes and pruning dead members (superseded translations and dead members vary with order and are not replayed). The stale-demand counters of step M-1 run under replay too. Output identical. The order-shuffle switch of part 03. For (ii), perturbation edits, one per read-set component (a new `Int` demand on a spec demanded at an open number, a new lambda in a recursive set, a new constructor, a kernel-alias change); the three non-monotone cases of "Follow-up research" (the `c|Box` program, a number-multi let instance, a kernel devirtualization that leaves a callee dead); a program that forces a join; a config change that must miss. A first prototype of the frozen translation mode belongs here too, so that M3 designs against something measured. |
| **M2** | The signature cache. Optional, and last: after M6 every consulted signature is still inferred on every build, and M6's timers say whether that matters. | Verify mode: re-infer every hit and compare the stable forms. |
| **M3** | **Design, written and reviewed, before any further code.** Start from the research reports under `design_docs/incremental-builds/stable-ids/` (`post-mono-stages-groundwork.md` and its four supporting files, `mono-type-variable-ids-and-taint.md`, `unit-sizes-and-dirty-units.md`) and doc 10 §3 and §4 where still valid. Contents: the combined slice, exactly; the contribution and consulted keys for each of the 13 decisions; the frozen translation mode and its two preconditions; the three latent ties left by M-1; the groundwork report's open items still open (2, 3, 5, 6, 9 to 14, 16; items 1, 4, 7, 8 and 15 are closed by part 03 and M-1); the 13 decisions recounted after M-1 (liveness now runs before the settles, and taint close is no longer whole-program); unit membership from the final graph and the descriptor pool (see "Dirty units"); the cost model, time per edit with dirty units included, against the fallback. | An adversarial review against the code. **Route decision:** take the preferred route only if the design is sound for every default-on step, contributions are well under node size, and its modelled time per edit beats the fallback's; otherwise take the fallback. |
| **M4** | **Required: revisit the two identities** (see above), with M3's design in hand. If unifying: change the emitted names once, here. Part 04's cache already exists by then; it is invalidated once through the stamp, and its locality baseline (gate G4) is recorded again. | A written decision in this plan. If names change: part 01's locality counts re-measured, the bootstrap fixed point re-baselined, the order-shuffle switch green. |
| **M5** | Contributions and the combined slice with no reuse: each of the 13 decisions also computed from stored contributions, beside the existing whole-graph step; the frozen translation mode, checked by rebuilding every spec alone. | Every decision from contributions equals the existing step's; every node rebuilt alone equals the node from the walk; on the self-compile, the end-to-end suite and the edit corpus. Contribution size and build cost. |
| **M6** | Reuse: the record store (part 04's store, packed entries), the replay walk, slice records, rebuilding of needed nodes in frozen mode, a verify mode that translates and optimizes everything and compares each record hash, effect log, contribution list, combined slice and fragment. | Part 04's G1 over the edit corpus; verify 0 mismatches; state equality; the order-shuffle switch; poisoning of the record store (truncate, garble, swap). `check-config-hash-coverage.py` extended to Monomorphize, MonoOpt, PreMono and the pipeline; every test and probe bit either carries a config token or switches the cache off; the cache is off when a pass that is off by default is switched on. |
| **M7** | **Research stage, design first.** Skip replay for unchanged items by keeping the previous build's state and re-translating only what changed. Open problems: every run-wide table only grows, and all of them would need retraction (doc 04 §3: a warm build without retraction is sound but more widened than a cold one, so not byte-equal); and a seeded fixpoint must reset every fact derived from a changed fact before iterating, or it lands above the least fixpoint (see "Clean equals incremental"). Taint sharing, the member tie-break and the constructor-row fold are settled by step M-1. | A written design with an argument that the loop's result is a function of the demand set alone, reviewed, before any code. |
| **M8** | **Deferred.** Caching id assignment and the pre-mono passes. Those passes read facts about callees (alias status, declared arity), so a per-module cache is not sound as it stands; it needs the same read-set treatment. | — |

Step M-1 (under "Order dependence of the global phase") comes first. After it, the order is M0, M1, M3 and M4 together (the design fixes the id forms, and the identity
decision is part of it), M5, M6, then M2 if M6's measurements show signature inference matters.

## Fallback route: store the nodes

Taken if M3's route decision goes against the preferred route. It replaces M5 and M6:

- An on-disk codec for mono nodes and types, roughly the size of the typed-IR codec (nothing
  after type checking can be stored today). A translation record holds the node as well; replay
  installs it; every later pass runs unchanged on real nodes, and part 04's slice is computed
  from the real optimized node. The input-slice and per-stage problems do not arise; id remapping when a node is installed, and replay soundness (complete read sets and effect logs, the stale-demand gates), remain,
  provided the stored node is the item-end node and the after-the-loop rewrites run as today.
- Cost: every node is decoded on every build. Decode time is unmeasured; the nearest datum is
  experiment X8, which reloaded 105 MB of typed state in 0.55 s. Live mono output is estimated
  at 150 to 200 MB.
- It skips translation only. The post-mono passes, table building and slicing still run over
  every node.

A long-running compiler process that keeps state between builds would avoid storage on either
route. It is untested for mono state (X8 tested reloading typed state only), and the runtime
lacks IPC and file watching. Not planned here.

## Estimates

All unmeasured unless marked.

| | One-function edit, to the bundle |
|---|---|
| Today | about 41 s (from records: cold wall minus cold parse, check and build) |
| After part 04 | about 33 to 35 s |
| Fallback route | about 18 to 25 s: part 04's figure minus 10 to 15 s of the work loop, where the 10 to 15 s is meant net of replay. Add the keys' cost (+2.3 s measured, unoptimised) and node decoding, which M0 should estimate by timing the existing typed-IR decoder on data of similar size. |
| Preferred route, after M6 | unknown. It drops node decoding and most per-node work after the loop, and adds the decisions on contributions, slice hashing and full rebuilding of dirty units (about 0.4 s of translation per 830 specs at the average cost). M3's cost model is the first real estimate. |

## What changes on typical edits (expected after M6)

"Rebuilt" means translated again and taken through every post-mono stage.

| Edit | Specs rebuilt | Units regenerated |
|---|---|---|
| Body edit of a non-generic function, same type | every spec of its unit, of units whose specs copy its body, and of units whose specs' combined slices cover a fact about it that changed | those units |
| New function plus a call | every spec of the caller's unit and the new spec's unit | 1 or 2 |
| New instance of a generic | every spec of the requester's unit and of every bucket of the generic's home that receives a new spec (measured on fixture e4: 4 `List` buckets and one more unit, 624 specs) | those units |
| New lambda passed to a higher-order function | every spec of the requester's unit, of the new specs' buckets, and of any unit whose clone group reads the changed rows | those units |
| New constructor on a type | every spec of every unit that holds a spec whose read set touched the type's declaration or whose combined slices cover its layout | those units |
| A type's representation flips | every spec of every unit that has the type in a combined slice | those units |

## Gates

- Part 04's gates, unchanged: this part must not change the bundle.
- Twin equality for every pass (M5), kept as a test-build mode afterwards.
- A verify mode comparing record hash, effect log, contributions, combined slice and fragment.
- State equality after the loop (replay against translation).
- Rebuilt-node equality: a node rebuilt alone in frozen mode equals the node a full build
  produces.
- The order-shuffle switch, from M-1 on.
- Perturbation edits, the forced-join program and the config-change test of M1, kept.
- Poisoning of the signature and record stores.
- A per-edit report: items replayed, items rebuilt (with the reason), units regenerated, each
  with the component that changed.

## Risks

| # | Risk | How it is settled |
|---|---|---|
| 1 | The split of the 24.4 s is unknown | M0 |
| 2 | Replay cost. It must re-intern about 76,000 member keys and re-file about 54,000 specs. The 25 % figure has no measurement behind it. | M1 |
| 3 | A read set, effect log, contribution list or combined slice is incomplete: a wrong hit is a silent miscompile | the M0 state table; M1's perturbation tests; twin equality; verify mode; opt-in until green for a release |
| 4 | M3 finds no sound design, or one that costs more per edit than the fallback | the route decision in M3 |
| 5 | Dirty units dominate even at 262 specs per unit, or the body-copy closure is large | M0(e) measures both; the remedy is reuse of individual functions inside a dirty unit |
| 6 | Which specs a body requests is the result of translating it, so no summary can replace the loop's demand discovery | accepted: the effect log records it |
| 7 | M7 may have no sound design that keeps clean equal to incremental | gated on a written design |
| 8 | A stale-demand gate fails on some program. It did, at 478, on three hand-written programs (names only). With the two fixes every order tried gives one output, but this rests on evidence over a corpus, not on a proof: lambda-set joins can still re-translate. | Step M-1 (a, f): the two fixes, the adversarial seeds in the gate, and the lambda-set question traced before M0 |
| 9 | Per-build cost of the new hashing: the monomorphization keys (+2.3 s, unoptimised, and no step yet turns them on by default), combined slices and contributions (part 04's slices cost 1.9 s) | M0 measures; M3's cost model |
| 10 | The merged body is a choice among differing bodies (13 of 918) | order-free after M-1 bit 4; the choice is part of the merge decision's contribution |
| 11 | The JVM path was not checked for the representative picks or dead members | M-1 step (c) |
| 12 | Concurrent builds corrupt each other through the package-cache race | M-1 step (g) |
| 13 | A stale `Int` justifies itself around a cycle of specs: the clean build's stored type then depends on work order and replay cannot reproduce it. Demonstrated on 2026-12-22 (Cx6 for the blind spot, Cx14, Cx16 and Cx17 for differing output). | Fixed in the prototype by bits 65536 and 262144; M-1 (a, f) |
| 14 | Bit 262144 changes how recursion ties are recognised; LSS_018's termination has only test runs behind it. The two fixes change clean output in 72 end-to-end programs (31 in code). | M-1 (b, e, f): the argument re-checked, and the full gates run on the changed output |
