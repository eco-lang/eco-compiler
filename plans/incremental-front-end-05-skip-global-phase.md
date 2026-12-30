---
status: partial
updated: 2026-12-26
remaining: "Every step is done or stopped: M-1 to S14, S15a and S16 are done (the fragment cache, the state file and the definitions file are on by default); S15b and S15c were built and stopped, since a build was slower with them (26.6 to 42.5 s), and are not merged. Left: the 11 s that every edit pays (section 'After S16: the 11 seconds outside S15'), not designed; older faults on record, with expected-failure tests: generic local functions given a boxed Int (two tests), a wrong lambda set and an unbound variable in mutually recursive local functions; the subst engine still skips a variable whose outer type is open. Report: design_docs/incremental-builds/part-05-report.md"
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
**1376734** (478 plus the new bits 65536, 262144 and 1048576; see also "Stale demands, part
two" and "Proof obligations").

The probe is valid: it picks among pending specs and permutes the dirty lists, both free choices
of a correct solver. It was strengthened to draw from the whole work list (seeds above 50).

### Causes and fixes

| Cause | Reaches | Fix (flag bit) |
|---|---|---|
| **Number taint shared between specs of one definition**: a spec's translation read taint that another spec of the same definition had harvested, or not yet. Root cause of 4 of the 5 programs. | which specs are demanded; representations | **A spec reads only its own solver store and the checker's static classes (8).** No harvested entry is read, its own from an earlier translation included, and the harvest is deleted. Soundness was reviewed: every reader goes through one view; signatures, translation and prune now agree; licences only get more conservative; a leftover number variable stays boxed, which MONO_021 allows. Two hand-written test programs give byte-identical MLIR with and without it. A fixpoint variant (bit 1) is equally deterministic but generates more code and more work, so it is not used. |
| **Stored type of a spec**: a key treats an open number and `Int` as equal, and the first demand's type was kept. | one call decision in 1 program | **The stored type is the join over all demands, with open number joined with `Int` giving `Int` (64).** The join is monotone and of finite height; a late `Int` demand marks the spec dirty and it is translated again by the existing path for grown stored types. `Float` is always a separate key, and member keys already map an open number to `Int`. Members can still go stale when a key moves on re-translation (see "Follow-up research", stale demands and dead members); they do not reach output. |
| **Stale `Int` demands**: a superseded translation's demand at `Int` stays joined into its callee, so the callee's stored type, and through it its lambda set and symbol, depends on which translations happened to be superseded. Built as programs Cx14, Cx16 and Cx17; names only, no wrong result. | symbol names in 3 hand-written programs; nothing on the corpus or the self-compile | **An open number is closed to `Int` when a spec is enqueued, before keying and storing (65536).** The key already treats the two as equal and prune closes them anyway, so the ABI is unchanged; a number join can then never mark a spec dirty. Prototype only. |
| **Recursion tie of a root lambda's member**: `demandQualifiedFor` recognises the member only after some spec has minted it, so the tie depends on order even with no re-translation. Latent at 478; exposed by bit 65536. | 6 end-to-end programs with bit 65536 alone | **The spec's own ground members are recognised directly (262144).** Prototype only; its effect on LSS_018's termination rests on test runs. |
| **Re-translation from a completed type**: completion rewrites a spec's stored type (`stampSelfSpine` drops foreign members from its own arrows; the body can add top), so a later demand at the same key looks like growth and the spec is translated again from a type that depends on order. Built as programs Ls15, Ls20, Ls21 and Ls22: direct calls become unknown calls by seed; printed results equal. | code in 4 hand-written programs; one harmless re-translation (`List.cons`) on the self-compile; nothing on the corpus | **A demand that hits an existing key is neither joined nor marked dirty (1048576), with no spec budget.** With bit 65536, equal keys mean equal demanded types, so each spec is translated exactly once, from its key. Prototype only. |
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

Scratch: `/tmp/stable-ids/m1-research/{rebase,stale,picks}/` (patches, scripts, logs). It
landed as step M-1.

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

**Stale demands, part two: lambda sets (2026-12-22, late).** With both fixes on, four more
hand-written programs (`cx/src/Ls15`, `Ls20`, `Ls21`, `Ls22`) still give two outputs by seed.
The cause is not a stale demand: a re-translation starts from the spec's own *completed* type.

- **Mechanism.** With bit 65536, equal keys mean equal lambda sets, so a demand adds nothing
  beyond the key. Completion then rewrites the stored type (`stampSelfSpine` drops foreign
  members from the spec's own arrows; the body can add top). A later demand at the same key
  looks like growth, and the spec is translated again from (completed type joined with the key).
  In Ls15 a parameter's set goes from `{inc}` to top and direct calls to `g` become
  `segmentation_unknown`.
- **The `List.cons` re-translation** on the self-compile is this, harmlessly: completion dropped
  member 56377 from `List.cons#28741`, a demand at the same key from `Utils.Main.filterM#53307`
  put it back, both translations had the same input and result, and a kernel alias demands
  nothing. Member 56377 is `Basics.identity` (settled in step M-1 from the demand and the source):
  `filterM` returns `(::) x` or `identity` from an `if`, so the second arrow of its `List.cons`
  carries {`List.cons` applied to one argument, `identity`}, and `stampSelfSpine` keeps only the
  spec's own partial application there.
- **Fix 3 (bit 1048576, in `enqueueSpecKeyed`):** with no spec budget, a hit at an existing key is
  never joined or marked dirty. Each spec is translated once, from its key. At 478 + 65536 +
  262144 + 1048576 (+ 4096 for the checker = 1380830): the four programs give one output each
  (Ls15 over 14 seeds, the others over 34); the corpus has 0 programs with more than one output
  under seeds 0, 1, 7, 1001 and 1003, and seed 0 is byte-identical to the two-fix output; the
  self-compile is unchanged (seeds 0, 1001, 1003) with 0 re-translations.
- **Other attempts, one output each** (seeds 0 to 30 and 1001 to 1003): Ls1 to Ls14, Ls16 to
  Ls19, Lv1, Lv2 (constructor data, partial application, recursion, mutual recursion). Endless
  mutual dirtying looks possible from the code before fix 3; it could not be triggered.
- **Checker.** `sdSccCand` compared numbers only. Added: `sdSetCand` (a stale set member in a
  reachable stored type) and five more counters; positive control bit 524288 (253 injected, 211
  counted; Ls15 fires it without injection). Corpus at the two-fix value, seven seeds: 0
  re-translations, 0 `sdSetCand`, 0 programs with more than one output. **The corpus lacks this
  shape**, so Ls15 and Ls20 to Ls22 join it.
- **With a spec budget** (`maxSpecsPerGlobal` above 0) demands with different sets share a key and
  real set joins return; fix 3 does not cover that. Caching stays off with a budget.
- Patch: `stale/lambda-set-check.patch` (on `fixpoint-check.patch`); compiler `rb/eco-fp6`; logs
  `logs/{f5,f6}-{e2e,self}.txt`, `logs/f6-V-e2e.txt`.

**Six programs whose text MLIR does not parse** ("redefinition of SSA value"):
`SeqDictCollisionTest`, `KernelBuiltFieldsTest`, `TestFuzzSmokeTest`,
`TestHtmlEventMapPrimitiveHandlerTest`, `TestHtmlEventMixedMsgTest`,
`TestHtmlEventPrimitiveMsgTest`. The current compiler fails the same way with the flag off;
bytecode lowers for all six and five run (the sixth is a documented XFAIL). Likely cause, from
reading only: `filterMapRegions` in `GenerateMlir/Functions.elm` discards its final context, so
the `eco.list.filter_map` result reuses `%4` from its own region. Fixed
2026-12-23 ("Correctness fixes as landed"); the cause was as written here.

### Proof obligations

Order independence follows from the chaotic-iteration theorem if (i) the values form a lattice
of finite height, (ii) translation is monotone, (iii) every pending item is processed, and in
addition (iv) the result is the least fixpoint and (v) the steps after the loop are functions of
sets. State of the landed code (re-checked row by row after the correctness fixes of 2026-12-23), with no spec budget. **Any change to the solver is checked
against this table.**

| Condition | Finding | Status |
|---|---|---|
| (i) Lattice | With fix 3 the state is the set of filed keys, ordered by inclusion. (Unchanged by LSS_045 and LSS_046: ⊤ is an element of the lattice already, and writing more of it adds no key kind.) (Before it, stored types were not a clean semilattice: completion lowers them, and top codes and boxed-variable ids are first-seen.) **Finite height:** a key is a global and a type with its lambda sets, without top codes or variable ids. If the layouts demanded per global are finite, so are the keys: a member is named by a global, constructor, kernel, accessor or partial application (`KeyGlobal`, `KeyCtor`, `KeyKernel`, `KeyAccessor`, `KeyPap`: finite), by a global or source lambda with an annotation-**widened** type and an instance tag capped by `maxInstances` (`KeyGround`, `FamilyKey`: finite), and a lambda also by its capture signature, whose lambda members are written by family and never by their own signature (`memberTokens`), so signatures do not nest; `QualSpecId` qualifies only specs filed with no widened key, the seeds. Sets are subsets of a finite set, and set variables are at most the arrows of the type. Layouts are infinite only under polymorphic recursion, which the watchdogs turn into an error. | By argument, given finite layouts; a program without them is an error in every order (below) |
| (ii) Number joins | Non-monotone (a key can move); gone: `enqueueSpec` closes a demand's numbers before keying | By argument |
| (ii) Lambda-set joins | Non-monotone through completion (Ls15); fix 3 stratifies: one translation per key. **Widening to ⊤ (LSS_045) cannot move a filed key:** every ⊤ is written into the item's store, or by `widenConsumed` and the ground-call memo into a type, before that type is read back and filed (`enqueueSpecStamped`); a later hit on the key never changes the stored type, and nothing widens the key of a spec already filed. So one translation per key stands, and `retranslations` is 0 in the order-shuffle gate. LSS_046 widens a type after it is read back and before it is filed or bound (`recordLocalInstance`, `widenLate`), so it cannot move a filed key either; no item is translated again for it | By argument, and the gate's counter |
| (ii) Top codes | Not in keys or names | Tests only |
| (ii) Boxed-variable ids and sharing | First-seen; differ in 40 corpus specs and 6 self-compile specs. Since S7 a type variable of a stored item gets a fresh id in each item installed, and `Analysis` gives a union's parameters ids that no type variable has (before, an argument could be replaced inside itself) | Tests only: fresh ids per demand (`test.freshVars`, part of the gate's `probes` variant) change no output |
| (ii) Translation depends only on the key | **A gate since step R2** (`loop-check`, check 2): every live spec translated alone in a fresh state from its key's canonical type gives the same node, demands and writes, on the self-compile and the end-to-end corpus. The one exception, the callee type `callMemo` keeps for a ground call whose result has an arrow, is gone: that type is widened to ⊤ before it is kept, in every build (2026-12-23). `rootLamOf` and `firstMint` are per item since R2. The argument for the other tables: it also reads tables that grow during the run, each read where the answer cannot differ. `lambdaQualified`: `mintLayoutQualified` writes a lambda member's entry with its id, so a member met in a demand has its entry already; a **ground** member can be interned first and get an entry when its global's root lambda is minted, which is why the current global's own are read from the demand and their source (`rootTieKey`), while an entry for another global's root lambda is never looked up, since only that global's items mint it. `rootLamOf`: written by the item that mints the root lambda, before the mint, with a value fixed by the lambda. `firstMint`: keyed by spec, and a spec has one item. Signatures (`lssSignatures`): inferred per definition cycle in a scratch store from the bodies and the callees' signatures only, whoever asks first. The hash-consing and read-back memos return what they would compute. LSS_046 reads nothing new: its widening is a function of the type read back, so it adds no table, edge or read-set entry. | **Gate, default build** |
| **Each record's read set is complete** (not a condition of order independence, but of reuse: a wrong hit is a silent miscompile) | Every read of the program goes through an accessor of `Engine`, and under the guard a read that the spec's record does not name stops the compiler (`loop-check`, `test.loopCheck` bit 16). What run-wide mutable state is read is covered by the row above: the alone translation starts from a state that has translated nothing. The gate `read-set` changes one fact of each kind and requires exactly its readers' hashes to change, and refuses a new raw read of the tables. Since S7 verify mode checks the same from the other side: after every edit of the corpus no record that holds may differ from its translation (`wrong=0`, MONO_043). **What neither sees:** that a hash leaves out part of what it stands for, except where an edit was written for it (class, shared ids, arity, declaration, annotation, body). | **Gate, default build and development mode** (MONO_042), step S1; the hashes' contents by reading and one edit per kind |
| (iii) Fairness | The worklist and the dirty list are drained. The 5-pass and 100-round limits fail the compile; they never return a non-fixpoint. | By argument |
| (iii) The same failure in every order | *Whether* it fails: `specBreadth` counts the specs scheduled for a global and `specTypeNodes` reads one key, both functions of the closure; since step S2 a demand that no finished node keeps is not counted (MONO_041), and a spec's first creator (`specParent`) always references it. `polymorphicRecursionFailure` follows first creators (`specParent`), so *when* it fires depends on order, but it fires only on a chain of calls that made the type strictly larger twice, which by its own argument (its doc comment) never closes: another order that misses that chain ends at another chain or at the breadth limit. *Which* message: a program with two such faults reports the first met. | Failing at all: by argument, as strong as the check's own. The text of the message: **open**, and accepted: a failed compile stores nothing |
| (iv) Least | **Least is relative to the inclusions generated, so it does not imply sound: see the next row.** This is reachability from the roots (since step R1 a gate: `loop-check`, check 1, marks along the edges and compares; since step S2 a spec is translated only when a finished node references it, so the translated specs are the reached ones and nothing is filtered, MONO_041). A spec taken from the state file has its references scheduled in the same way (S7), so the warm loop marks from the roots too. `dropUnreachable` has only registry entries left to drop. The recursion tie reads only the demand. | By argument, given "translation depends only on the key" |
| (iv) Sound: every needed inclusion is generated | The least fixpoint of too few inclusions is a false complete set, and the program calls the wrong function. That was the fault behind the wrong direct call: a producer wrote nothing, and its slot was joined with a known member. LSS_045 is now the rule, with a list of the producers and where each writes its member or ⊤. The list was made by reading every case of `Translate` and `LssInfer`; nothing in the compiler checks it. **Consumed slots: by rule since LSS_046.** Inside an item they are ⊤; at a global's root they come from the key, which the caller filed after its arguments were translated. The generated programs compare the result with stock Elm. | **Produced slots: by reading, and tests** (about 1,900 generated programs against stock Elm). **Consumed slots: by argument, and tests** (5,214 generated lines against stock Elm; the three faults left there are older and of other causes, "Parameter-set fix as landed") |
| (v) Settles, prune | Functions of sets, or sorted by `MemberNames.canonType`; they run after `dropUnreachable`. Source positions are part of no set and of no hash, and a spec from the state file has none, so no later pass may let one decide output; `CafHoist` did, fixed in S7 | Tests only |
| (v) Merge, naming | `canonicalMergeRemap` keeps the least canonical type. Two specs of one class have different keys, and `canonType` writes everything a key distinguishes, so equal renders need two members with one token: counted (`mergeTies`, and `tieEqual` for the recursion tie), 0 required by the gate. Naming: two specs with one symbol fail the compile (NAME_001). The 13 merged bodies that differ stay a choice, now an order-free one. The three latent ties of the picks end at a layout key (c). | By argument, with the counters as the check on the token's uniqueness |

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
| **Stale demands.** A translation that is superseded has already joined its demands into its callees' stored types and may have created specs and lambda members only it wanted. Which translations get superseded varies with order (14 to 23 re-translations on the self-compile and 107 to 333 over the corpus, by seed and tree). | every build | **The stored type is defined as the join of the demands of the final translations of reachable specs.** Two end-of-run gates, required in M-1 (step f): no stale contribution to any reachable spec's stored type, and no reachable spec demanded only by superseded translations. At 478 this fails on three hand-written programs (a stale `Int` changes a lambda set and so a symbol; see "Stale demands: the counterexample and two fixes"), though not on the corpus or the self-compile. **Fixed in the prototype by bits 65536, 262144 and 1048576**: with all three, and no spec budget, no spec is ever translated twice, so nothing is superseded and there are no stale demands. What is left is listed under "Proof obligations". The gates of step f stay: byte equality across work orders including the adversarial ones, the re-translation count, (which must be 0), and the candidate counts. The stricter per-re-translation coverage check does not hold and is not a gate. With a spec budget the gates would fail, and caching is off then. Dead lambda members do not reach output (see "Follow-up research"). |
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

| # | Work | Check | State |
|---|---|---|---|
| a | Start from `order-free-3.patch` (already rebased; no conflicts) plus `picks-rebased.patch`, plus the two fixes of `fixpoint-check.patch` (`stale/`), and make the behaviour the default: bits 2, 4, 8, 16, 64, 128, 256, 65536, 262144, 1048576 (value 1376734; the last three are in `fixpoint-check.patch` and `lambda-set-check.patch`). With 65536 and 1048576 on and no budget, bit 64's join and the grown-stored-type re-translation path are unreachable: keep them only for the spec-budget case, and say so in the code. Delete what it makes dead: the harvest functions and the harvested table, the taint-sharer and dirty-reader tables of bit 1, the prototype's logging and dump bits (1024, 2048), and the annotation-id exclusion if nothing else uses it. The member tie-break uses one order whether or not `names.monoKeys` is on, so turning that on later renames nothing. Clean output changes, so bump the cache stamp token.  The test bits (4096 stale counters, 8192 dead-member pruning, 16384, 131072 and 524288 fault injection, 2097152 fresh boxed-variable ids, the pick probes; the rejected reset fix 32768 is dropped) move to `test.*` flags and stay out of the cache stamp. `check-config-hash-coverage.py` does not see flags read in Monomorphize, MonoOpt or the pipeline (bit 256 is read there), so coverage of these flags is checked by hand until step M6 extends the script. | Self-compile and end-to-end output equal the prototype's. | **Done 2026-12-23** |
| b | Invariants: amend LSS_010 (the stored type is the join over demands, open number joined with `Int` is `Int`), LSS_018 (the canonical member is the least stable token), MONO_028 (in the solver engine taint is per spec and nothing reads harvested taint; the substitution engine is unchanged), MONO_021 (a variable that only another spec's harvest would have marked as a number stays a boxed variable; this must be worded so it does not contradict MONO_002's ban on leftover number variables in output); add one for "the global phase's output does not depend on work order". Update the theory documents that describe taint harvest (`monomorphization.md`), part 03's header and the master plan, which still hand this to M7. | Review against the code. | **Done 2026-12-23** |
| c | The three representative picks are settled by research (two by argument, one by bit 256). Remaining: give the three latent ties a stable fallback (`ownerSymbol` without symbol or mapping, equal owner symbols, equal group sort keys), check the picks on the JVM back end, and write the two arguments into the code as comments at the pick sites. | The permutation probes kept as test bits; end-to-end corpus and self-compile identical with each. | **Done 2026-12-23** |
| d | Gate: `order-shuffle` shuffles the solver by default, seeds 1, 2 and 51, nothing tolerated, byte equality including operation order (part 04 C1 has landed), self-compile included (about 8 GB per seed, one at a time). The gate gives each run its own `ECO_HOME`, or the package-cache race is fixed first (see "Follow-up research"). The unit test `MonoJoinNumbersTest` joins the Elm tests. The seeds gain the adversarial orders 1001, 1002 and 1003. | The gate passes at 1376734 (prototype evidence: 1,938 programs under seeds 0, 1, 7, 1001 and 1003, and the self-compile under 0, 1001 and 1003). | **Done 2026-12-23** |
| e | Gates: Elm tests, full end-to-end, JVM, descriptor equality, names locality, bootstrap. One cold and one warm self-compile on a quiet machine. | All pass; time within noise of before. | **Done 2026-12-23**: all pass, table below. Cold time unchanged; warm is about 1.6 s (4 %) slower, outside the noise |
| f | The stale-demand gates (see "What stays order-dependent"): two end-of-run counters from `stale-check.patch`, reported in the stats: stale contribution to reachable stored types, and reachable specs demanded only by superseded translations. The check is fixed in research (`fixpoint-check.patch`): discarded saturation passes count as superseded, a cycle-excluding candidate count is added, and positive controls fire each counter. The counterexample was built, so the two solver fixes of step a are required, not only a gate. Then: counters and candidates zero on the self-compile and every end-to-end program, unshuffled and under every shuffle seed, at value 1376734, and **the re-translation count is 0** with no spec budget (a new stats row and a gate); Cx6, Cx14 to Cx17, Ls15, Ls20 to Ls22 and the six Combinator programs kept as tests, each with one output across seeds. Still to do here: the open rows of "Proof obligations" (finite height, the same failure in every order, merge and naming ties); re-check LSS_018's termination argument with bit 262144; find what member 56377 is. The gates also run in replay builds from M1 on, because replay's hits and misses supersede a different set of translations. If either is not zero, stop and design retraction before M0. Keep the dead-member pruning bit (8192) as a test probe in the gate: output with and without pruning must be identical. | The counters; pruning on equals pruning off. | **Done 2026-12-23** |
| g | Fix the package-cache race in `refreshLocalPackageIfStale` (fingerprint-keyed directory, or stage and rename). Independent of the solver; can land separately. | The alternating-copies reproduction: 0 crashes. | **Done 2026-12-23** |

**M-1 as built (2026-12-23).** The code is the prototype at 1376734 with the switch gone; its
output is byte-identical to `rb/eco-fp6` at 1376734 on every end-to-end program that compiles
(1,947) and on the self-compile. Deviations from the rows, and decisions:

- **a.** There is no `orderFree` value. The checks and probes are fields of `Config.TestConfig`
  (`staleCheck`, `pruneDead`, `inject`, `freshVars`, `permutePicks`), none in `Config.hash`, whose
  version token went from `v1` to `v2`. Consequence for part 04 C4 and this part: **a build with
  `test.inject` set must bypass the cache** (the other four must give the output of a build
  without them, and the gate checks that).
- The checker is a module of its own, `Solver/StaleCheck.elm`.
- With no budget a demand is filed by `Registry.getOrCreateSpecIdExact`, which never touches the
  stored type; the join (`getOrCreateSpecIdKeyed`) is reached only under `maxSpecsPerGlobal`. So
  `joinNoop` in the lambda-set report is now 0 with no budget; those hits count as identical.
- The prototype's injected fault "widen a demanded `Int`" is dropped: demands are closed, so it
  could not fire. `inject` keeps two faults: every translation logged as superseded, and widened
  lambda sets.
- The reserved root key of the recursion tie applies to the root lambda of the item's **own**
  global only (`isOwnRootLambda`); the prototype used it for any root lambda.
- `ownerSymbol` gives no name to a spec without one, instead of its padded SpecId, and layouts
  break the tie.
- Seeds 1001 and 1002 were re-defined (`StaleCheck.mentionsOpen`): they chose items by "the stored
  type holds an open number", which no longer happens, so they had become the default order.
- `NAMES` gains `retranslations`, `joinRounds`, `mergeTies`, `tieChoice` and `tieEqual`.
- **c.** The arguments are comments at `HashedSpine.promote`,
  `Context.getOrCreateTypeIdForMonoType` and `AbiCloning.sortGroups`. JVM back end: the picks are
  made in the front end before the profile splits, the JVM profile compiles from the same MLIR
  text and has no pick of its own on SpecIds that was found by reading; its gates pass on the new
  output. The gate itself was not run under the JVM profile.
- **d.** The gate compares bytes first and only classifies a difference with the compare script. Every
  variant also runs the checker, and `order-shuffle-counters.py` requires its counters to be 0, so
  row f is part of the same gate. A `probes` variant sets `pruneDead`, `freshVars` and every bit of
  `permutePicks`. Programs added: `test/eco-elm/src/OrderFree*Test.elm` (Cx6, Cx14 to Cx17, Ls15,
  Ls20 to Ls22), expected output recorded with stock Elm 0.19.1.
- **f.** LSS_018's termination: the tie never mints an id; it replaces a mint by an id the demand
  already carries. The ground-member tie fires where the old one did (some spec had minted the
  member) and also where none had yet, so it mints no more than before, and the closing argument of
  LSS_018 and LSS_042 stands. Member 56377 is `Basics.identity` (see "Follow-up research").
- **g.** The race was worse than described. `lockWithFileLock` takes no lock, so two builds that fill
  the cache at once also removed each other's copy, and one could leave a copy without `elm.json`
  marked fresh, after which **every** later build with that `ECO_HOME` failed (75 of 75 in one run
  of the old compiler). Now the directory is named `<version>-<fingerprint>`, filled in a private
  directory beside it and renamed into place (`Utils.dirPublishDirectory`); copies older than 30
  days are removed when a new one is made. Reproduction with alternating copies: 0 of 160 builds
  failed (old compiler: 2 of 160); 120 builds in 12 rounds of 10 starting on an empty cache: 0.
  Known limit: a build whose linked package is edited while it runs can report a missing artifact;
  the next build succeeds.

Output change against the compiler before this step: 78 end-to-end programs (43 in names only)
besides the new ones, from the bits that were in the prototype before the last three fixes (11
programs) and the two fixes counted earlier (72), which overlap; the self-compile keeps its 74,405
operations and changes the `List.foldl` and `List.indexedMap` specs, their two callers, and the
names of two `Maybe.Nothing` specs and five constructor rows. No expectation file had to be regenerated (none under `test/` holds a generated name, and `full` passes).

**The first bootstrap crashed, and why.** Stage 7a's compiler, which Stage 5 builds with the
`subst` engine, died with a segmentation fault in a minor collection on every cold self-compile.
The new local `canonSort` in `settleCtorRows` had no type annotation, so its row id generalized to
`comparable`. For such a local the `subst` engine makes one generic copy that takes the id as a
pointer, while the rows it is given hold unboxed Ints; a collection during the call then followed
an id as an address. The fault in the `subst` engine is older than this step: the compiler from
before it miscompiles a 40-line program of the same shape, and compiles it correctly once the
local is annotated; the solver engine is right in both cases. `canonSort` is now annotated, and so
are two other new locals that could generalize over an id (`least`, `StaleCheck.get`). The `subst`
engine itself was left alone. Of the gates here, only the bootstrap builds the compiler with `subst`.

**Found on the way, not caused by this step: a wrong direct call.** (Fixed 2026-12-23, "Correctness fixes as landed".) A recursive
top-level function value with no parameters of its own (`f = let … in \k x -> … f k …`), applied
partially inside its own body beside another function (`if c then f k else dec`), is given the
lambda set {`dec`}, so a call of the chosen function always calls `dec`. The compiler before this
step does the same; with lambda sets off, and on JavaScript, the result is right. Cause: inside
the group `f` is a `TOpt.VarCycle`, which `Translate.translateCall` sends to
`translateIndirectCall`; that writes `f`'s member on its first arrow only and does not apply
`f`'s signature (whose result arrow is unknown), and an open set joined with {`dec`} is {`dec`}.
The likely fix is to treat a `VarCycle` callee as `VarGlobal` is, or to apply the signature in
`classifyRef`; either can change code everywhere, so it needs its own step and gates. The
three `Ls20` to `Ls22` programs print wrong values for the same reason ("printed results equal"
in the research was across seeds, never against Elm), so their inputs were made small enough not to
run that branch, and `test/eco-elm/src/RecursiveFunctionValuePartialTest.elm` records the fault as
an expected failure.

**Gates (2026-12-23).** Logs are `/tmp/stable-ids/logs/p05-m1-<name>.txt`.

| Gate | Result | Log name |
|---|---|---|
| Elm tests | 23,340 and 918 passed, 0 failed, on the final source | `elm-tests-final` |
| `full` | Every part passed, over two runs. The first had 4,077 of 4,077 programs (the wrong direct call as an expected failure) and 399 of 399 on JavaScript, then stopped at a compiler IO test that expected a linked package's old cache path; the test was corrected and the rest run with the same commands. The source was annotated afterwards; the rebuilt Stage 1 compiler is byte-identical to the one tested. | `full`, `full-tail` |
| Bootstrap | Passed, JavaScript and native fixed points included. The first run crashed (above). | `bootstrap`, `bootstrap-run1-stage7a-segv` |
| JVM (`full-jvm`) | 2,002 of 2,002 (13 skipped); stress 115 of 115. Corrected later: the new tests of this step were not in the JVM manifest and did not run ("Correctness fixes as landed") | `full-jvm` |
| Descriptor equality | 97 of 97, 97 of 97, 19 of 19 and 62 of 62 equal. Two earlier runs failed on programs that must be rejected: varying progress lines, and GC statistics when run with a native `eco`. The gate now leaves out the "Verifying dependencies (n/m)" counter. | `type-descs-oracle-final`, `-stage1`, `type-descs-oracle` |
| JIT locality, names locality | Passed; 6 of 6 fixtures | `jit-locality`, `names-locality` |
| Order-shuffle | 1,948 programs and the self-compile under seeds 1, 2, 51, 1001, 1002, 1003 and the probes: 0 differences, every counter 0. 145 programs that do not compile in the gate's setup are not covered. | `order-shuffle` |

**Time.** Self-compile to MLIR of the same source, both compilers bootstrapped, two rounds in the
order old, new, new, old, started at load below 1:

| | Before | After |
|---|---|---|
| Cold, wall | 67.1 s, 64.5 s | 65.5 s, 65.6 s |
| Warm, wall | 44.2 s, 43.2 s | 45.2 s, 45.4 s |
| Warm, CPU | 65.4 s, 64.4 s | 75.5 s, 74.0 s |

The warm builds do 6 major collections instead of 4, with 2.6 to 2.8 times the background marking
work, while allocating 1 % less; monomorphization takes 27.6 s and 27.9 s against 27.1 s and
26.4 s. What keeps more data live, or moves the collection trigger, was not looked into.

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
| **M0** (done 2026-12-23, except (g); see "M0 as measured") | Measurement only. (a) Sub-timers: the work loop, each settle pass, merge, naming, prune, each check, signature inference. (Graph load, id assignment and the pre-mono passes are already timed: part 04 C0.) (b) Time per item. (c) The table of run-wide state: who writes each piece, who reads it, whether order matters; as it stands after step M-1. (d) Read-set hashing without reuse, and predicted translation-record hits per edit over the edit corpus. (e) Per edit: the dirty units, the specs in them, and the closure of specs whose bodies they copy. This needs the monomorphization-keys dump to write reference lists instead of counts, and logging of inlining, constant-thunk and bytes-fusion copies. (f) Contribution size against node size, per decision. (g) The typed-IR decoder timed on data the size of the mono output. | **Go/no-go:** on a one-function edit and on a new instance of a library generic, the work loop, minus an assumed 25 % of it for replay, minus the measured cost of the keys and read-set hashing, minus the measured translation time and post-mono pass time of the specs counted in (e) and of the body-copy closure, minus modelled costs for the decisions on contributions, combined-slice hashing over every spec (part 04's slices alone cost 1.9 s) and record input and output, saves at least 8 s. The 8 s is a chosen bar (about a third of the 24.4 s), not a derived figure. |
| **M1** | Replay prototype in one process: translate and record with ids in stable form , then (i) replay the same program from the records and compare, which tests the effect log; (ii) apply an edit in memory and replay the edited program from the first program's records, which tests the read set. Includes a record form for a re-translated spec, and an assertion that signature inference never mints a qualified member. | Replay cost against the loop (stop if over 25 %). **State equality:** after the loop, the run-wide state from replay equals the state from translation on reachable specs and live members, in stable form, after dropping unreachable nodes and pruning dead members (superseded translations and dead members vary with order and are not replayed). The stale-demand counters of step M-1 run under replay too. Output identical. The order-shuffle switch of part 03. For (ii), perturbation edits, one per read-set component (a new `Int` demand on a spec demanded at an open number, a new lambda in a recursive set, a new constructor, a kernel-alias change); the three non-monotone cases of "Follow-up research" (the `c|Box` program, a number-multi let instance, a kernel devirtualization that leaves a callee dead); a program that forces a join; a config change that must miss. A first prototype of the frozen translation mode belongs here too, so that M3 designs against something measured. |
| **M2** | The signature cache. Optional, and last: after M6 every consulted signature is still inferred on every build, and M6's timers say whether that matters. | Verify mode: re-infer every hit and compare the stable forms. |
| **M3** | **Design, written and reviewed, before any further code.** Start from the research reports under `design_docs/incremental-builds/stable-ids/` (`post-mono-stages-groundwork.md` and its four supporting files, `mono-type-variable-ids-and-taint.md`, `unit-sizes-and-dirty-units.md`) and doc 10 §3 and §4 where still valid. Contents: the combined slice, exactly; the contribution and consulted keys for each of the 13 decisions; the frozen translation mode and its two preconditions; the three latent ties left by M-1; the groundwork report's open items still open (2, 3, 5, 6, 9 to 14, 16; items 1, 4, 7, 8 and 15 are closed by part 03 and M-1); the 13 decisions recounted after M-1 (liveness now runs before the settles, and taint close is no longer whole-program); unit membership from the final graph and the descriptor pool (see "Dirty units"); the cost model, time per edit with dirty units included, against the fallback. | An adversarial review against the code. **Route decision:** take the preferred route only if the design is sound for every default-on step, contributions are well under node size, and its modelled time per edit beats the fallback's; otherwise take the fallback. |
| **M4** | **Required: revisit the two identities** (see above), with M3's design in hand. If unifying: change the emitted names once, here. Part 04's cache already exists by then; it is invalidated once through the stamp, and its locality baseline (gate G4) is recorded again. | A written decision in this plan. If names change: part 01's locality counts re-measured, the bootstrap fixed point re-baselined, the order-shuffle switch green. |
| **M5** | Contributions and the combined slice with no reuse: each of the 13 decisions also computed from stored contributions, beside the existing whole-graph step; the frozen translation mode, checked by rebuilding every spec alone. | Every decision from contributions equals the existing step's; every node rebuilt alone equals the node from the walk; on the self-compile, the end-to-end suite and the edit corpus. Contribution size and build cost. |
| **M6** | Reuse: the record store (part 04's store, packed entries), the replay walk, slice records, rebuilding of needed nodes in frozen mode, a verify mode that translates and optimizes everything and compares each record hash, effect log, contribution list, combined slice and fragment. | Part 04's G1 over the edit corpus; verify 0 mismatches; state equality; the order-shuffle switch; poisoning of the record store (truncate, garble, swap). `check-config-hash-coverage.py` extended to Monomorphize, MonoOpt, PreMono and the pipeline; every test and probe bit either carries a config token or switches the cache off; the cache is off when a pass that is off by default is switched on. |
| **M7** | **Research stage, design first.** Skip replay for unchanged items by keeping the previous build's state and re-translating only what changed. Open problems: every run-wide table only grows, and all of them would need retraction (doc 04 §3: a warm build without retraction is sound but more widened than a cold one, so not byte-equal); and a seeded fixpoint must reset every fact derived from a changed fact before iterating, or it lands above the least fixpoint (see "Clean equals incremental"). Taint sharing, the member tie-break and the constructor-row fold are settled by step M-1. | A written design with an argument that the loop's result is a function of the demand set alone, reviewed, before any code. |
| **M8** | **Deferred.** Caching id assignment and the pre-mono passes. Those passes read facts about callees (alias status, declared arity), so a per-module cache is not sound as it stands; it needs the same read-set treatment. | — |

### M0 as measured (2026-12-23)

Self-compile, warm, one run each, some with other load on the machine: read the times as sizes,
not as benchmarks. The switches are `test.itemTimes` and `test.loopCheck` bit 8.

**(a) Split.** Monomorphization takes 27.9 s:

| Part | Time |
|---|---|
| set-up | 0.10 s |
| **work loop** | **23.6 s** (56,599 specs, about 0.42 ms each) |
| reachable set | 0.04 s |
| five settle passes | 0.28, 0.29, 0.11, 0.33, 0.11 s |
| merge | 0.42 s |
| assemble | 0.15 s |
| prune | 1.4 s |
| naming | 1.0 s |
| checks | 0.12 s |

Around it: graph load 0.55 s, id assignment 3.7 s, pre-mono 0.35 s, representation 2.2 s, inlining
and simplification 0.95 s, global optimization 1.8 s, code generation 11.3 s. Inferring every
signature from nothing takes 2.1 s (it is inside the loop's time).

**(b) Per item.** Time is spread out: 40,789 of 56,599 items take under 1 ms. The two slowest are
`Terminal.Main.run` (1.6 s) and `Terminal.Main.diff` (0.8 s), 22 items take 64 ms or more.

**(c) Run-wide state.** The table in section 1 of the M7 design was checked against the code. It
holds as written with these corrections:

| State | Correction |
|---|---|
| `superTable` | deleted by M-1 |
| registry's stored type | was the first demand's; since R2 the key's canonical type (function of the key) |
| `rootLamOf`, `firstMint` | were run-wide; since R2 emptied per item (`firstMint` only without a spec budget) |
| `callMemo` | listed as a cache that returns what it would compute. **Wrong** for a call whose result type has an arrow: the entry depends on which caller came first (R2) |
| `callMemo` hits | skip the enqueue; the demand log records them, so logged demands are complete edges |
| member table after a completion join | the ids minted while stamping the completed type were thrown away, which could leave a type naming a member that does not exist; fixed in R2 (no output changed) |
| members of dead specs | stay in the table; no step after the loop lets them reach output (`test.pruneDead`) |

**(d) and (e) Per edit.** Base: 56,599 specs, 575 units, 43,997 specs after merging and inlining,
20,878 body copies. A record is keyed by the spec and hits when the hashes of everything it reads
are unchanged. No predicted hit had a different result (0 wrong hits in every edit).

| Edit | Hits | New keys | Read set changed | Dirty units | Specs in them | With bodies they copy |
|---|---|---|---|---|---|---|
| e1 | 56,597 | 4 | 2 | 2 | 245 | 399 |
| e2 | 56,597 | 3 | 2 | 2 | 234 | 382 |
| e3 | 56,598 | 0 | 1 | 1 | 10 | 24 |
| e4 | 56,598 | 5 | 1 | 5 | 645 | 683 |
| e5 | 55,042 (97.3 %) | 1 | 1,557 | 3 | 141 | 227 |
| e6 | 56,596 | 5 | 1 | 3 | 467 | 734 |

e5 changes a type declaration; 1,554 of its 1,557 misses translate to the same result, so the
declaration hash is coarser than it need be. The edits are the fixtures of
`design_docs/incremental-builds/experiments/names-locality/fixtures`.

**(f) Contributions against nodes.** 419,756 facts for the tables R3 covers (170,620 distinct),
5.5 million characters as text, against 1,145,430 expressions in the nodes: about one fact for
every 2.7 expressions. The decisions R3 does not cover are not measured.

**(g) Typed-IR decoder.** (Settled in S6: "S5 to S7 as built".) Not timed on the mono output. The only figure is the typed graph load,
10.2 MB in about 0.55 s.

**The slower warm build of M-1** is garbage-collector pacing, not front-end work. The same binary
does 4 major collections (44.0 s, about 67 s CPU) or 6 (45.2 to 45.4 s, 76 to 78 s CPU) depending
on small changes of `major_gc_live_budget` (4.5, 4.8 and 5.2 give 4; 4.2 and 6.0 give 6). M-1
allocates 1 % less and lands on the other side. No local fix in the front end exists; none was made.

**Go or no-go: go, by the mark.** An edit retranslates 1 to 6 specs (about 1,560 for the
declaration edit), so nearly all of the loop's 23.6 s is avoidable. The edge check, which includes
a mark from the roots, takes 0.17 s, where a replay must visit all 56,599 records. The numbers
therefore favour M7's route over M6's replay. What is not measured: reading and validating the
records, and hashing read sets inside a real incremental build. After the loop, what an edit
still pays is dominated by id assignment (3.7 s), the whole-program steps and the dirty units.

### R1 to R3 as built (2026-12-23)

`Solver/LoopCheck.elm` under `test.loopCheck` (1 edges, 2 alone, 4 contributions, 8 read sets), all
off by default. Gate: `test/scripts/check-loop.sh` (target `loop-check`, local only) over the
end-to-end corpus and the self-compile. `LoopCheckTest.elm` runs checks 1, 2 and 4 on the standard
catalogue in the Elm tests. The three steps were developed as one change.

**R1, edges.** One kind of edge is enough: a demand logged when a spec is asked for (`enqueueSpec`,
`seedSpec`, and a `callMemo` hit) that the finished node still refers to. Marking from the roots
along these gives the loop's live set. Demands of discarded passes are not edges: following every
logged demand reaches 12 more specs on the self-compile, all dead.

**R2, a spec depends only on its key.** Changed:
- the registry stores the key's canonical type (`Mono.specKeyType`);
- `rootLamOf` and `firstMint` are emptied per item;
- the completion join keeps the members it mints. Three corpus specs differed alone before this.

The first two and the third leave the self-compile's output byte-identical.

**One dependence was left in the default build** (fixed 2026-12-23, "Correctness fixes as landed"; the flag named below no longer exists). `translateGlobalCallGroundMemo` keeps a call's
callee type for later callers. When the result type has an arrow, that arrow's lambda set was read
from the first caller's store. In the self-compile one spec of 57,207 is affected
(`Compiler.Type.Type.termToCanType`, through `System.Crash.crash`). A small program shows that the
live specs then differ between work orders, so MONO_039 is broken for it; no corpus program shows it.
The program is `/tmp/stable-ids/impl/p05-r2/extra/repro/OrderFreeGroundCallResultTest.elm`, kept out
of `test/eco-elm` because the order-shuffle gate would fail on it.
Widening those arrows to ⊤ before the type is kept removes the dependence. No fix can keep the old
bytes, since the old bytes depend on the order; this one changes a few names in the
self-compile's bytecode, whose size stays the same. R2's rule is that default output does not change, so the fix sits
behind **`test.groundCallTop`, default off**, and `loop-check` turns it on
(`LOOP_GROUND_TOP=false` shows the fault). **To decide:** make it the default, then add the program
to `test/eco-elm`. Reuse (M6 or M7) needs it on.

**R3, contributions.** Recomputed from the live specs' facts and equal to the run's tables: members,
lambda homes, constructor rows and cells, flex marks, `muTied`, ports, member facts (origins,
blocked members), signatures, and the merge's partition and representatives. Taking specs out and
putting them back restores every table.
- Covered of the 13 decisions: the settles' inputs, merging, and the reachability half of liveness.
- **Not covered** (step M5): the constructor shapes and number closing of prune, clash ranks, the
  representation family, the inliner's recursion groups, liveness after inlining, AbiCloning's votes
  and arities, hoist sharing, sret, psplit, thunks, hashed spines.
- A flex mark is written by a caller about its callee, so it is stored on the edge.
- The merge picks its representative by the text of the filing type; a record must hold that text,
  or the rule must change to the least hash.

**A compiler fault met on the way.** A local function passed partially applied to itself gets the
wrong lambda set and calls the wrong function, silently. It is older than M-1.
`/tmp/stable-ids/impl/p05-m0/extra/repro/LocalPapSelf.elm` prints 1099511629906 for 64. The
new code avoids the pattern. (Fixed 2026-12-23, "Correctness fixes as landed".)

**Gates (2026-12-23).** Logs are `/tmp/stable-ids/logs/p05-r3-<name>.txt`. All ran with
`test.groundCallTop` off, except `loop-check` and `LoopCheckTest`, which turn it on.

| Gate | Result | Log name |
|---|---|---|
| Elm tests | 23,512 and 918 passed, 0 failed | `elm-tests` |
| `full` | Passed: 4,077 of 4,077, and 399 of 399 on JavaScript. The TLA+ canary warning in the log was there at M-1; no allocator file changed. | `full` |
| `loop-check`, corpus | 1,948 programs under seeds 0, 1, 51, 1001, 1003: 0 differences; 145 that do not compile are not covered | `loop-check` |
| `loop-check`, self-compile | the same seeds, every spec alone (286,035 translations): 0 differences | `loop-check-self` |
| Order-shuffle, corpus and self-compile | 0 differences, every counter 0 | `order-shuffle` |
| Default output against the M-1 compiler | 1,948 of 1,948 programs and the self-compile byte-identical | `corpus-identity` |
| Bootstrap | Passed, both fixed points included | `bootstrap` |

### Correctness fixes as landed (2026-12-23)

Four fixes under the user's rulings R3 and R4: three older faults, and the order dependence R2
found. All are on by default and none has a flag. New rule: **LSS_045**.

**1. Text MLIR that does not parse.** `filterMapRegions` (`GenerateMlir/Functions.elm`) dropped its
final context, so the result of `eco.list.filter_map` reused an SSA name from its own region. Of 95
programs with the shape, 54 did not parse before and all parse now. Their bytecode is unchanged.

**2. A miscompile in the `subst` engine.** A type variable of an enclosing local function has
another id inside an inner definition, so the inner one read unboxed Ints as pointers.
`bindEnclosingVars` binds those variables from the types of the locals in scope. Test:
`SubstInnerLetUnboxedTest`, built with `subst` through the new directive `-- CONFIG: <json>`; it
crashed before. **Known gap:** a variable whose type in the enclosing scope is itself still open is
skipped, and so is a local still being copied per use.

**3. The wrong function called (default engine).** Cause: the lambda set of a function value is
trusted as complete, but some producers wrote nothing for an arrow they knew nothing about. Joined
with a slot that held one known function, the set then named that function alone, and the call
became a direct call of it. Now every producer writes its member or ⊤. The researcher's patch fixed
the shape reported; generated programs compared with stock Elm found more, so three things
were added to it:
- ⊤ is written even when the slot already holds another value's member (`topProduced`);
- a value's own type is sealed before it is joined with the type of its use;
- a kernel call's result is joined with the call's type (`joinKernelResult`).

About 1,900 generated programs (each producer of a function value beside each way of joining two)
then agree with stock Elm. The recursive function value and the local function passed partially
applied to itself (`LocalPapSelf`) are both cured by this one fix. Tests:
`FunctionValueBesideParameterTest`, `LocalFunctionPartialSelfTest`; the expected-failure marks on
`RecursiveFunctionValuePartialTest` are gone; the three `OrderFreeCompletedTypeCycle*` tests have
their larger inputs back.

Two Elm tests changed what they expect, because sets are read differently now, and were checked
against the rule rather than only re-recorded:
- `LssHonestSourcesPipelineTest` 3: one signature fact is now widened in each fixture (1/0, was 0/0).
  Its tests 1 and 2, the soundness property, are unchanged.
- `LssVarLambdaTest` 1b: a reference to a function that returns a lambda now takes that lambda's
  member from the signature, as a call does. It is the raw member, not the one the closure carries,
  so a call through it stays generic where it could be direct. **A small loss of precision, not
  recovered here.**

**4. The ground-call dependence.** `test.groundCallTop` is gone and its behaviour is
unconditional: the callee type kept for a call with ground arguments is widened to ⊤ where the
result has an arrow. The cache stamp moved from `v2` to `v3`. `OrderFreeGroundCallResultTest` is in
`test/eco-elm`. It does not overlap with fix 3: the memo widens a type kept for later callers, fix 3
writes slots of the item in hand, and `loop-check` and order-shuffle pass with both.

**Found on the way, older than this step, not fixed: a parameter's set read too early.** Two
shapes still call the wrong function, silently, before and after this step. In both, code reads
the set of functions a *parameter* can hold before everything that adds to it has been translated:
- a lambda in a tuple, record or list, or inside a `case` or `let`, between the functions it is
  called with (`FunctionParameterSetReadEarlyTest`: prints 11 for 9). LSS_043 orders only lambdas
  that are call arguments themselves.
- a local function that calls itself, not in tail position, with another function
  (`LocalRecursionFunctionArgumentTest`: prints 3 for 1). LSS_044 covers only tail calls.

**Fixed since: "Parameter-set fix as landed" below.** Both were expected failures in `test/eco-elm`, skipped on the JVM. The likely fix is to record each
parameter slot read as complete and translate the item again when one has grown. The second pass
must then not mint members again (MONO_040), so it needs its own step.

**The JVM gate was not running new tests.** `full-jvm` takes its programs from
`test/jvm/manifest.tsv`, which nobody had regenerated since before M-1. So M-1's nine
`OrderFree*` tests, `RecursiveFunctionValuePartialTest` and this step's six never ran there, and
M-1's "one skipped for the wrong direct call" was not so. The manifest is regenerated
(`python3 test/jvm/jvm_corpus.py manifest`; 21 rows added, none changed) and the 18 new end-to-end
rows were run on their own. A new program needs this command; no gate checks it.

**Gates (2026-12-23).** Logs are `/tmp/stable-ids/logs/p05-fix-<name>.txt`.

| Gate | Result | Log name |
|---|---|---|
| Elm tests | 918 and 23,512 passed, 0 failed. This is the second run: the first (`elm-tests-run1-2-expectations`) had the two changed expectations above as its only failures; only those test files changed between the runs. | `elm-tests` |
| `full` | Passed: 4,083 of 4,083 native (4,077 and the six new programs), 158 of 158 `eco run`, 399 of 399 on JavaScript. The TLA+ canary warning was there before. | `full` |
| `full-jvm` | 2,002 of 2,002 (13 skipped), stress 115 of 115; the rows missing from the manifest, run separately: 16 of 16, 2 skipped (the two known faults) | `full-jvm`, `full-jvm-newrows` |
| Bootstrap | Passed, both fixed points included | `bootstrap` |
| Descriptor equality, Stage 1 compiler | JIT 97 of 97, native 97 of 97, host 19 of 19, JVM 62 of 62 | `type-descs-oracle` |
| JIT locality, names locality | Passed; 6 of 6 fixtures | `jit-locality`, `names-locality` |
| `loop-check`, corpus | 1,954 programs under five seeds, 881,500 specs alone: 0 differences; 145 do not compile and are not covered | `loop-check` |
| `loop-check`, self-compile | the same seeds, 268,095 specs alone: 0 differences | `loop-check-self` |
| Order-shuffle, corpus and self-compile | 0 differences, every counter 0 | `order-shuffle` |

**Output change against the p05-r3 compiler.** Of the 1,948 programs both compile, 1,448 are
byte-identical, 316 differ only in names and id numbers, and 184 differ in code (three of those
because this step changed their input). Self-compile, both compilers on the same source:

| | p05-r3 | now |
|---|---|---|
| Specs named | 56,312 | 52,676 |
| Functions | 62,849 | 61,222 |
| Operations (`eco`, `scf`, `arith`, `func`, `cf`) | 1,210,103 | 1,203,472 |

**Time**, self-compile to MLIR, quiet machine, two rounds each, both compilers bootstrapped:

| | p05-r3 | now | Change | Major GCs |
|---|---|---|---|---|
| Cold | 67.4, 67.3 s | 71.7, 72.5 s | +7 % | 8, now 9 |
| Warm | 45.8, 44.8 s | 49.3, 50.1 s | +10 % (9.8) | 5, now 5 |

**That is at the limit of about 10 % set for this step, and is accepted, not explained away.** It is work in
the front end, not slower code in the compiler: two compilers built by the same older compiler,
with and without fixes 2 to 4, differ by the same 5 s. The work loop takes about 3 s more and the merge
1.5 s more (0.4 to 1.9 s).
- About 2 s of the loop is `LssInfer.arrowPolarities` (6 of 90 stack samples), mostly from
  `connectRefSignature`: it walks the whole type of every function reference, including large
  records of parameters. Not descending into parts that hold no arrow would remove most of it
  without changing output. **Worth doing next.**
- The merge's cause is not established. One sample was in the rendering of filing keys
  (`MemberNames.canonType`).

Bootstrap Stage 5 (the `subst` engine on JavaScript) took 10:07 in the gate against 8:37 before. Repeated alone it took 8:47, so that was the run and not fix 2; natively, `subst` takes 49.0 s with fix 2 and 49.4 s without.

### Parameter-set fix as landed (2026-12-23)

**Rule (LSS_046): inside an item, a function body reads its parameters' lambda sets as ⊤; only the
root of a global's definition reads them from its filing key.** Each key is still translated once
(MONO_040): nothing is recorded, compared or translated again. The two known faults are fixed and
their expected-failure and JVM skip marks are gone. The snapshot is `p05-slots` (before:
`p05-slots-pre`, equal to `p05-s2`).

A parameter's set is written by the function's callers, and an item is translated in one pass. So
at the moment a lambda or local function is translated, the callers in the same item may still be
to come, and the set read then looks complete and is not. Three mechanisms do this:

| | What is read too early | Where it is widened now |
|---|---|---|
| 1 | The parameters of a lambda that is not the root, before a later sibling calls it; a use inside a scratch store is never seen at all | `Translate.classifyLambdaHead` |
| 2 | The parameters of a local function, before a later call or its own non-tail call | `Translate.tailDefBindingTypes`, `Engine.recordLocalInstance` |
| 3 | What a global call is filed with: functions it returns may be called later in the item, and what the callee passes on is known only from its signature, which leaves out an argument given to a callee that is not a plain name | `Translate.widenLate` (constructors are exempt: they call nothing) |

LSS_043 and LSS_044 are now precision and not soundness for these reads.

**What it costs in precision.** A call through a parameter inside an item is generic where it was
direct. A local function is no longer split into instances by the functions passed to it, only by
those it returns. Two Elm test files expected the old sets and were rewritten against the rule:
`LssInstanceQualTest` 1 to 3 (their functions now return what they are given; new test 5 says that
functions passed do not split instances) and `LssLetOverlayTest` 2.

**The flow check is a test setting, not a gate.** `test.loopCheck` bit 32 (`Solver.FlowCheck`)
compares the lambda sets of the finished specs with the flows between them. On the generated
programs it missed 8 wrong modules and flagged 11 correct ones, so passing it proves little and
failing it needs reading. The gate for soundness is the generator against stock Elm.

**Generated programs against stock Elm**, with the bootstrapped compiler:

| Family | Wrong before | Wrong now |
|---|---|---|
| 2,400 combinations of delivery and use | 506 | 0 |
| 216 combinations around global calls | 100 | 0 |
| Random programs, 5,214 lines | 57 | 34, all from the older faults below |

They are in seven modules. `R1x0`, `R4x16` and `R4x19` abort on a boxed Int; `R1x8`, `R4x1` and `R4x17` do not compile (unbound variable); `R4x5` gets a wrong lambda set. Those are the four faults below. In an eighth, `R2x29`, no line is wrong: stock Elm itself stopped after 30 lines.

**Tests.** `FunctionParameterSetShapesTest` (24 of the 506 combinations),
`FunctionParameterUnnamedCalleeTest` (mechanism 3), and the two that were expected failures. Four
older faults the generator met are on record and **not fixed**:

| Test | What happens | Cause as far as known |
|---|---|---|
| `PolymorphicLocalBoxedIntTest` (XFAIL) | aborts, "a boxed Int was created" | How a generic local function is specialized; the same with lambda sets off |
| `PolymorphicLocalBoxedIntChoiceTest` (XFAIL) | the same | the same |
| `LocalMutualRecursionWrongFunctionTest` (XFAIL) | prints 0 for 70 | A false lambda set in mutually recursive locals; right with lambda sets off |
| `LocalMutualRecursionUnboundTest` (`COMPILE-ERROR`) | the compiler stops: "lookupVar: unbound variable pg" | A captured variable is missing from a lifted loop; right with lambda sets off |

**Gates.** Logs are `/tmp/stable-ids/logs/p05-slots-<name>.txt`.

| Gate | Result |
|---|---|
| elm-tests | 23,518 passed |
| `full` | native 4,090 of 4,090; `eco run` 158 of 158. Its first run failed on two of the new test files, not on the compiler: one had lost parentheses to elm-format, one needed `COMPILE-ERROR` in place of a skip |
| `full-jvm` | E2E 2,024 passed, 16 skipped; stress 115 of 115 |
| bootstrap | all fixed points |
| read-set | PASS, trace check and perturbations |
| loop-check | PASS: 1,960 programs optimized, 1,961 dev, and the self-compile, 5 orders each |
| order-shuffle | PASS: no difference in 1,960 programs optimized (and the self-compile) and 1,961 dev |

146 programs of the corpus do not compile (145 in dev mode), by design or because they are helper modules. In 12 of them, all ill-typed programs of `elm-bugs`, the type checker overflows its stack and the compiler aborts; it does so with p05-s2 as well.

**Output change against p05-s2.** 88 of 1,962 E2E programs give other text and 19 of them other code: 10 of 26,714 direct calls (`eco.call`) are lost, in two programs, and there are 54 more `eco.papExtend`. In the self-compile named specs go from 52,820 to 52,732 and functions from 61,377 to 61,288; `eco.call` from 78,824 to 78,674 (there are fewer functions to hold them); closure calls to one known target from 27,861 to 27,744, and closure calls to an unknown one from 11,177 to 11,278.

**Time**, self-compile to MLIR, quiet machine, two rounds:

| | p05-s2 (major GCs) | This fix (major GCs) | Mean change |
|---|---|---|---|
| cold | 71.4 s (9) and 70.9 s (9) | 73.5 s (9) and 73.3 s (10) | +2.2 s |
| warm | 47.6 s (5) and 47.8 s (5) | 50.4 s (5) and 50.6 s (5) | +2.8 s |

The added time is in the work loop (26.1 to 27.3 s warm), the prune (1.5 to 2.0 s) and the
representation pass (2.0 to 2.5 s). A compiler with this fix but built by p05-s2 took 50.9 and
49.3 s warm, so most of the increase is work the fix makes the compiler do and little of it is the
compiler's own code getting slower. Why the prune and the representation pass take longer was not
traced.

### Divergence from stock Elm on random programs (noted 2026-12-23, user ruling)

After the parameter-set fix, the random generated set (about 110 programs, 5,214 output lines)
still differs from stock Elm: five programs print different lines or abort (`R1x0` 10 of 48,
`R4x19` 14 of 48, `R4x16` 8 of 48, `R4x5` 2 of 48, `R2x29` flagged) and three do not compile
(`R1x8`, `R4x1`, `R4x17`). Before the fix the same set had 57 wrong lines.

- **Ruling:** treated as divergence between eco and Elm, which is known to exist and may not be
  a fault; noted, not pursued, and the plan carries on.
- **Not established:** the cause of each difference, whether Z1 to Z4 (kept as expected-failure
  tests) explain them, and whether any predates this plan's work.
- **Direction:** stock Elm runs these programs to the end; eco is the side that aborts or refuses.
- **Not the cache:** output with fragment reuse or the state file on is byte-identical to off.
- **Where:** programs and scripts in `/tmp/stable-ids/slots/`, results in
  `/tmp/stable-ids/impl/p05-slots/allgen-final.txt` (scratch; not kept in the repository).

### M7 design and route decision (2026-12-23, coordinator, under the user's ruling to push on)

Design: `design_docs/incremental-builds/stable-ids/m7-incremental-reachability-design.md`
(research, nothing built). With step M-1's three fixes each spec is translated once from its
key, so the loop's result is reachability from the roots over "translating key K demands keys
D(K)". An edit then means: re-translate the records whose read set changed, translate new keys,
and re-mark from the roots over stored edges (6 ms in Python on a 41,213-node proxy graph; no
reference counts, which miss cycles). M7 so becomes tractable, and it replaces M6's replay walk
instead of following it.

- **Decision: exact, not relaxed.** A relaxed mode (accept a fixpoint above the least one) was
  evaluated at the user's suggestion. After M-1 a stale demand can no longer widen a live spec;
  it only leaves a dead spec, which the mark finds. Stale entries in signatures, the call, scheme
  and alias memos, constructor shapes, ports and merge can give wrong code; a stale cloning
  representative a link failure; the breadth and recursion limits a false compile failure.
  Relaxing saves little (read sets, stable-form records and signatures are needed anyway) and
  loses the byte-equality gate, the only one that sees an incomplete read set. Relaxed handling
  stays a fallback for constructor rows, lambda homes, `muTied`, cloning votes and
  representation meets, in development builds only, if exact updates prove slow.
- **Decision: three no-reuse steps come first, after M-1 and M0, and serve M1, M6 and M7
  alike.** None reuses anything, so none can miscompile. **R1 edges:** dump each spec's
  references before merging, mark from the roots, compare with the loop's live set on the corpus
  and the self-compile under every seed. **R2 key-only translation:** store the key's canonical
  type, assert no demand contains `LPartial`, make `rootLamOf` and `firstMint` item-local, then
  translate each spec alone in a fresh engine and compare nodes. **R3 contributions:** recompute
  every run-wide table from the live specs' stored contributions and compare; remove one spec's
  contributions, re-add them, compare. R2 is the proof-obligation row "translation depends only
  on the key" turned into a gate; R3 is step M5's check.
- **The three facts it rests on:** a translation depends only on its key and the program (tests
  only: 212,382 item comparisons across orders, small programs); each record's read set is
  complete (unproven, the largest risk; `kernelAliasArities` was found only by reading); records
  compare across builds (false today: ids are numbered over the whole program; needs the stable
  forms of "Identifiers").
- **Also false today:** whether a build fails can depend on which caller came first
  (`specParent`). Until fixed, an incremental failure triggers a clean build.
- **Route after R1 to R3:** M0's numbers decide between replay (M6 as written) and the mark
  (M7's route) for the reuse step; the records, read sets and contributions are common to both.

### M3 design and M4 decision (2026-12-23, coordinator, under the user's ruling to push on)

Design: `design_docs/incremental-builds/stable-ids/m3-global-phase-reuse-design.md` (written and
re-read against the code by its author; nothing in it is built). It replaces M5 and M6 as written
with the steps below; M1's replay prototype is replaced by R1 to R3.

- **M0's read set is incomplete in four places**, two reproduced as a wrong hit (same key, same
  read set, different result): the body hash omits whether a type variable is a `number`; and
  direct-call rewriting reads the annotation of a global named only by a lambda-set member. Two
  from reading: `kernelAliasArities` is not hashed; ids shared between a body and its annotations
  are lost. Step S1 fixes these and adds a trace check (actual reads against recorded facts).
- **The record.** Per live spec: filing key; static facts hashed once per definition; logged
  facts for reads that depend on the key; demand edges; contributions; the keys whose decision
  results it consulted; the offset of its item-end node. One canonical state file per entry
  point, separate from part 04's store; clean and incremental builds write byte-identical state
  files. A warm build compares about 18,000 fact hashes (estimate), not 56,599 records.
- **Route: store nodes, decode only the needed ones**; a missing node is translated again.
  Estimated warm build against 48.8 s today (sums of parts, optimized mode; decode speed and
  decision cost are estimates): one-function body edit 10 s; new library instance 10 s; new
  constructor on a widely used type 15 to 16 s. Decoding every node would give 22 to 26 s.
- **M4 decision: keep both identities; no emitted name changes.** Ordinary edits changed no
  settled rows; unifying would rename 55,645 specs and 40,592 lambdas for no measured gain.
- **The plan's 13 decisions missed three:** the unit plan, the descriptor pool, the final
  graph's recursion groups.
- **Development mode has no gate coverage** (same solver, lambda sets off; every gate so far ran
  with `--optimize`). Development-mode gates are added from step S1.

| Step | Work | Expected warm build |
|---|---|---|
| S1 | **Done 2026-12-23** ("S0 to S2 as built"). Complete the read set; the trace check; development-mode gates | — |
| S2 | **Done 2026-12-23.** Schedule specs only from finished nodes | — |
| S3 | **Done 2026-12-23** (part 04, "C4 and C5 as built"). Part 04 C4: the store | — |
| S4 | **Done 2026-12-23, off by default** (part 04, "C4 and C5 as built"). Part 04 C5: fragment reuse. **First skipped work** (code generation) | 48.8 to about 40 s expected; measured 52.6 to 48.5 s after e1 |
| S5 | **Done 2026-12-24, off by default** ("S5 to S7 as built"). The state file, written and compared, no reuse; counts the representation and cloning facts. The design set a threshold here (over 3 million facts or 25 MB: stop after S9); **the user ruled on 2026-12-23 that it is not a hard limit**: S10 to S16 go ahead whatever the count, which informs how they are built, not whether | — |
| S6 | **Done 2026-12-24.** The node codec | — |
| S7 | **Done 2026-12-24, off by default.** The warm loop. **First skip in the global phase** | about 24 s expected; measured 51.9 to 35.0 s after e1, 30.0 s with S4 too |
| S8 | **Done 2026-12-24.** Part 04 C6: garbage collection | — |
| S9 | **Done 2026-12-25, off by default** ("S8 and S9 as built"). The signature cache | about 22 s expected; measured 52.1 to 24.0 s after e1, with S4 |
| S10 to S14 | **Done 2026-12-25** ("S10 to S12 as built", "S13 and S14 as built"). The passes split to run from contributions: settles, merge, names, constructor shapes; representation; inliner; global optimization; code-generation tables | — |
| S15 | S15a **done**. S15b and S15c (build the needed nodes only) **built, stopped 2026-12-25, not merged**: slower | about 10 s expected; measured 26.6 to 42.5 s after e1 |
| S16 | **Done 2026-12-26** ("S16 as built"). Part 04 C7; on by default | 56.3 to 29.0 s, median of 27 edits |

**Weakest points:** a fifth unrecorded read (the trace check cannot see id sharing; perturbation
edits and verify mode can); decisions too costly from contributions (S5 counts; not a stopping rule, by the user's ruling); passes reading
other nodes unlogged (from S10 each split pass also runs on a graph with the unneeded nodes
removed).

### S0 to S2 as built (2026-12-23)

Snapshots `p05-s0`, `p05-s1`, `p05-s2`; copies of files they do not cover in
`/tmp/stable-ids/impl/<step>/extra/`. No step changes output (1,954 of 1,954 programs and the self-compile byte-identical after each of the three, against the compiler of the correctness fixes).

**S0, compile time.**
- `LssInfer.arrowPolarities` no longer walks a part of a type that holds no arrow, and remembers
  the expansion of an alias. Same results.
- The merge was slow because its keys were hashed on the global alone, so all specs of one global
  landed in one bucket. `Mono.SpecKeyMap` is now keyed by the hashes of the argument and result
  types too: 1.9 s to 0.3 s.
- Self-compile to MLIR of one frozen source, both compilers bootstrapped, quiet machine, two rounds
  (the new compiler has S1 and S2 too):

| | Correctness fixes | Now | Change | Before the fixes (p05-r3, measured earlier) |
|---|---|---|---|---|
| Cold | 72.9, 72.0 s | 70.4, 70.2 s | -3 % | 67.4, 67.3 s |
| Warm | 50.5, 49.4 s | 46.7, 47.1 s | -6 % | 45.8, 44.8 s |
| Major GCs, cold | 9, 8 | 9, 9 | | 8 |
| Major GCs, warm | 5, 5 | 5, 5 | | 5 |

  So about 3 s of the warm 4.6 s that the fixes cost is back, and 2 to 3 s cold of 5. The rest is
  the fixes' own work in the loop.

**S1, the read set.** `Solver/ReadSet.elm` computes it; `test.loopCheck` bit 8 dumps it. A record
names these facts. The first four follow from the definition and are hashed once for it; the next
three depend on the key, so the translation logs each as it reads it (`Engine.noteRead`).

| Fact | Content | Against M0 |
|---|---|---|
| `body g` | node, own annotation and the annotations of the globals the body names, in one numbering of ids; the class of each type variable at its first occurrence | **changed**: class added (gap 1 of the task, 2 of the design); one numbering, so a shared id shows (gap 4) |
| `iface h` | for `g` and each global the body names: node kind, declared arity, kernel alias, constructor or body; "no node" | as M0 |
| `sig h` | for the same: the lambda-set signature | as M0 |
| `karity k` | for each kernel the body names: the arity its aliases declare | **added** |
| `union T` | the declaration of a type, or that there is none | was: every type of the program that the definition could mention |
| `target h` | a global that a lambda-set member named and a call was made direct to: annotation in the numbering of `body g`, interface, signature | **added** |
| `karity k`, by member | the same as `karity k`, for a kernel a lambda-set member named | **added** |
| `entry` | the entry module; one for the program | **added** |

The compiler and its configuration are the store's stamp (step S3 on), not a fact.

- **Listed again from the code:** every table of `Env` is read through an accessor of `Engine`;
  the two reads that are not are the read-back in `Store` (its variables were checked when their
  types were loaded). Changing the readers of `lookupUnion` made eight helpers of `Translate`
  into steps.
- **Trace check** (`test.loopCheck` bit 16): each spec is translated alone with a guard built from
  its record, and a read that the record does not name stops the compiler. The alone translation
  starts with empty memos, so a read hidden by a memo in the loop is made again and seen.
- **It found two faults in the record**, both fixed: (1) the memo of alias expansions in
  `BodyHash` took an expansion to be closed when it met no *new* variable, so a definition that
  met an open variable first inside a memoized alias did not have it numbered (self-compile,
  `Terminal.Main.intro`); (2) a lambda-set member can name a global that has no node, and the
  record dropped that fact (only the test catalogue's incomplete programs do this).
- **Perturbation gate** (`test/scripts/check-read-set.py`, target `read-set`; edits in
  `test/read-set/edits.json`): nine edits, at least one for each kind of fact, in both modes,
  about 20 s. An edit must change the listed facts, change the read-set hash of exactly the specs
  whose record names one of them, and leave the result of every spec with an unchanged read set
  as it was. A control run with the log off must fail.
- **Limits.** The guard sees which fact is read, not what its hash covers. Sharing of ids between
  a body and an annotation has a unit test (`BodyHashTest`) and no edit.

**Development mode** (the same solver, lambda sets off; `LOOP_MODE=dev`, `SHUFFLE_MODE=dev`,
`check-read-set.py --mode dev`).
- One fault found, in the check and not in the compiler: `enqueueSpec` did not log its demands
  with lambda sets off, only `callMemo` hits did, so edges were reported missing (436,888 over
  the corpus). It logs them now.
- No unrecorded read (330,578 translations alone, seeds 0 and 1001), and no spec that translated
  differently alone.
- It has no `target`, `sig`-by-member or by-member `karity` facts: no lambda sets, no such reads.

**S2, schedule from finished nodes** (MONO_041). `enqueueSpec` only files a spec;
`finishNode` schedules what the finished node references (`Engine.scheduleReferenced`). Limits and
the recursion check count there. Edges are now those references as they stand; `loop-check`
check 1 also requires that every translated spec is live (`lcEdgeDead`).

| Self-compile | S1 | S2 |
|---|---|---|
| Specs translated | 53,619 | 53,609 |
| of which no finished node references (dead) | 10 | 0 |
| Registry entries never translated | — | 2 |
| Extra specs that a mark along every logged demand would reach | — | 0 |
| Output | | byte-identical |

Two demands of a discarded pass led to all ten. (R1 counted 12, before the correctness fixes.)
On the corpus, optimized, seeds 0 and 1001, 6 of 352,600 translated specs were dead before.

**S2 broke one kind of program at first; fixed the same day.** A generated program made the
compiler stop with "1 specs with a node have no stable symbol" (NAME_001). No edge was missing. The
spec filed last in the whole program had only a discarded demand, so it never got a node and the node
array was one shorter than the registry; `CafHoist` numbers the constants it hoists from `nextId`
but appends their nodes, so each landed one place too low. `dropUnreachable` now gives the
array one entry for each registry entry, and `CafHoist.run` checks the lengths, as its comment
always claimed.
- **Why no gate saw it:** it takes a discarded demand that is the last one filed, and a hoisted
  constant. The corpus had never-translated specs too (3 per seed) and no program that met both
  conditions. `loop-check` compares specs and edges, which were right. The new length check does not
  need the constant.
- Test: `test/eco-elm/src/LastDemandDiscardedTest.elm` (crashes the first S2 build).
- 231 generated programs of the same research: 226 give the bytes of the compiler of the
  correctness fixes, and 5 crash both; `loop-check` on the 226 has 0 differences over 30,374
  specs and 666 never-translated ones, so the edges hold on programs rich in discarded demands.

**A test program in no JVM manifest row** now fails `check`, `full` and `check-jvm`
(`jvm_corpus.py check-manifest`). It fired on the program just named before its row was added.

**Gates.** Logs `/tmp/stable-ids/logs/p05-s2-<name>.txt`, and `p05-s2b-<name>.txt` for the runs on
the final source, after the hoisting fault was fixed.

| Gate | Result | Log name |
|---|---|---|
| Elm tests | 23,517 and 918 passed, 0 failed | `p05-s2b-elm-tests` |
| `full` | Passed: 4,084 of 4,084 native, 158 of 158 `eco run`, 399 of 399 on JavaScript. The TLA+ canary warning was there before | `p05-s2b-full` |
| Bootstrap | Passed, both fixed points included | `p05-s2b-bootstrap` |
| JVM, the new row | 1 of 1. `full-jvm` was not run | `p05-s2b-full-jvm-newrows` |
| `read-set`, both modes | 9 of 9 edits and the control, 0 wrong hits | `p05-s2b-read-set` |
| `loop-check` with the trace check, corpus, five seeds | 1,954 programs, 881,485 specs alone: 0 differences, 0 unrecorded reads; 145 do not compile and are not covered | `p05-s2-loop-check` |
| The same, development mode | 826,435 specs alone: 0 and 0 | `p05-s2-loop-check-dev` |
| The same, self-compile | five seeds, 268,750 specs: 0 and 0; on the final source seeds 0 and 1001 | `p05-s2-loop-check-self`, `p05-s2b-loop-check-self` |
| Order-shuffle, corpus and self-compile | 0 differences, every counter 0 | `p05-s2-order-shuffle` |
| Order-shuffle, development mode, corpus | 0 differences, every counter 0 | `p05-s2-order-shuffle-dev` |
| Output against the compiler of the correctness fixes | 1,954 of 1,954 programs identical on the final source; the self-compile (bytecode) too | — |

The corpus runs of `loop-check` and order-shuffle were made before the hoisting fix. On the final
source they ran on the new program only.

Step M-1 (under "Order dependence of the global phase") comes first. After it, the order is M0, M1, M3 and M4 together (the design fixes the id forms, and the identity
decision is part of it), M5, M6, then M2 if M6's measurements show signature inference matters.

### S5 to S7 as built (2026-12-24)

**A warm build now takes unchanged specs from disk instead of translating them, and its output is
byte-identical to a build that translates everything.** It is **off by default**:
`{ "names": { "specState": "on" } }` turns it on, `"verify"` translates everything and compares it
with the file, `--no-cache` turns it off. The setting has no token in `Config.hash`, since it
changes no output. Rule: **MONO_043**. Gate: `state-file` (`test/scripts/check-state-file.py`).

The three steps landed as one: the codec's rows are what the state file is made of, and one file
cannot be torn from another. So there is no tree with S5 and S6 only; the snapshot is `p05-s7`.

**S5, the state file** (`Compiler.Monomorphize.Solver.SpecState`). One file per entry module, an
entry of the fragment store (`Store.StateEntry`), under a stamp of the compiler, the configuration
and the format. One record per live spec: its global and filing type; the hash of its read set
(MONO_042) in two parts, what follows from the definition and what it logged; its node, completed
type and writes to the run's tables; the specs it references. Types, lambda-set members and names
are rows of a table, so no id of the run is in it. **A clean and an incremental build write the
same bytes**, which is the strongest check the step has. On the self-compile: 55,283 records,
408,797 rows, 44,418 strings, 18.9 MB (7.0 MB of it nodes).

Counts for S10 to S16, on the self-compile's graph before the representation passes:

| Facts | Count |
|---|---|
| Distinct types an expression of a spec has, summed over the specs | 394,095 (111,597 distinct in all) |
| Representation meets: found / distinct per spec / distinct in all | 55,041 / 29,641 / 13,622 |
| Closures (rows of the cloning index) | 48,022 |
| Calls: in all / of a global / of a kernel / of a value (candidate callees) | 206,381 / 137,017 / 26,902 / 42,462 |

About 0.7 million facts, under a quarter of the 3 million the design feared. Distinct meets are few, so
the representation decisions can be taken over the whole set of facts in every build; what S10 to
S14 must avoid is the walk over the nodes, not the decision.

**S6, the codec** (`Compiler.Monomorphize.Solver.SpecCodec`). About 127 bytes per node. Verify mode
reads every node back: on the self-compile 50,229 of 55,283 are equal as they stand, the other
5,054 hold type variables and are equal up to their numbers, none differs. Source positions are
not stored: they are in no hash either. **M0(g) is settled**: decoding is not a cost. Taking all
55,283 records, decoding their nodes and scheduling their references is a work loop of 1.1 s
(24.9 s when it translates).

**S7, the warm loop** (`Monomorphize.stageWarmLoop`). The same worklist from the same roots; only
the treatment of an item differs: a record that holds is installed, otherwise the spec is
translated. So the mark of R5 is the loop itself. After e1 to e6, 5 to 10 specs of about 55,285 are
translated.

**Faults it found, all fixed:**

- `Analysis` numbered a union's type parameters from the id of the first type variable, so an
  argument that held that variable was replaced inside itself. A warm build ran out of memory; a
  build from nothing escaped by luck of the order, except that the type descriptor of
  `Bytes.Decode.Step`'s `Done` was wrong in one program of the corpus. **This is the only change of
  default output**: 1 program of 1,960, in each mode. The parameters now have ids of their own
  (`TypeIds.paramMVarId`).
- `CafHoist` replaced an argument it had declined to hoist (an `elm/bytes` call reads it as
  written) when it equalled a constant hoisted elsewhere, and the comparison sees source positions.
  Nodes from the file have none, so one more argument matched. The second walk now skips what the
  first skips.
- `BodyHash` covered a dependency set and a home that the module cache does not keep, so a
  definition hashed differently fresh and from the cache.
- Two stored items shared a type variable; each item now gets its own.

**Timings.** Self-compile to MLIR, the bootstrapped compiler of this step, quiet machine, strictly
serial, two rounds; every warm build starts from the caches of the unedited program.

| Seconds | Off | State file | State file and fragment cache |
|---|---|---|---|
| Cold | 77.3, 75.3 | 83.6, 86.0 | 85.4, 86.8 |
| Warm, no edit | 51.0, 50.3 | 31.2, 31.3 | 25.5, 25.9 |
| After e1 | 52.5, 51.3 | 35.1, 34.9 | 30.0, 30.0 |
| After e2 | 53.1, 51.7 | 35.0, 35.0 | 29.9, 30.3 |
| After e3 | 52.3, 51.7 | 34.9, 35.1 | 30.0, 30.0 |
| After e4 | 52.4, 52.0 | 35.0, 35.1 | 30.0, 30.3 |
| After e5 (a constructor added) | 57.7, 58.0 | 40.5, 40.6 | 38.1, 38.1 |
| After e6 | 53.0, 52.1 | 34.8, 35.1 | 30.0, 30.3 |
| Major GCs: cold / no edit / e1 | 9 / 5 / 6 | 9, 10 / 5 / 7 | 9 / 5 / 7 |
| Peak memory, cold / e1 | 9.3 / 6.9 GB | 10.7 / 7.8 GB | 10.8 / 7.8 GB |

A cold build that writes the file costs 6 to 11 s and up to 1.5 GB more. Where e1's time is:

| Phase of e1, seconds | Off | State file | Both |
|---|---|---|---|
| Id assignment | 4.0 | 4.0 | 3.9 |
| Monomorphization | 32.2 | 15.4 | 15.6 |
| - signature inference | in the loop | 2.3 | 2.3 |
| - load the file | | 5.4 | 5.6 |
| - work loop | 28.0 | 1.2 | 1.2 |
| - write the file | | 2.1 | 2.0 |
| - prune | 1.4 | 1.4 | 1.4 |
| Representation | 2.0 | 2.0 | 2.0 |
| Global optimization | 1.4 | 1.3 | 1.3 |
| Code generation | 8.8 | 8.7 | 3.6 |

The design's 24 s is not reached: the load is dearer than it assumed.

**Known limits.**

- A build that used the file and fails in monomorphization is run again without it, for its
  positions. The stage-arity check after global optimization is not: its message would name
  position 0.
- The file is off with a spec budget, a check or probe of `test` (the shuffle may be on), the
  substitution engine, `names.monoKeys`, `names.dump`, and on a host without a hash of the compiler.
- Loading costs 5.4 s of a warm self-compile, nearly all of it hashing the definitions to see
  which records hold. S9 (the signature cache) reads the same definitions; keeping each module's
  definition hashes beside its signatures would remove both.

### S8 and S9 as built (2026-12-24)

**S8** is part 04's C6, garbage collection of the store both caches are kept in: see "C6 as built" there.

**S9, the definitions file: a warm build infers signatures and hashes definitions only for the
modules an edit reached.** It is kept beside the state file and has no setting of its own: it is on
when `names.specState` is. Rule: **MONO_044**. Gate: `test/scripts/check-definitions.py`, part of the
target `state-file`.

- **What is kept** (`Compiler.Monomorphize.Solver.DefFacts`): for each module, each definition's
  interface hash, lambda-set signature and static-facts hash. On the self-compile 1.4 MB for 467
  modules.
- **When an entry holds:** the hash of the module's `.ecot` file is the same, and so is the joint
  hash of the interface and signature of every global of another module that its bodies name, before
  or after the pre-mono passes. Modules are settled imports first, so what an entry is checked
  against is already this build's. An edit that changes no interface stops at its own module.
- **What an interface covers** is everything a pass before the loop reads of another definition: its
  annotation and which ids that shares with the others of its module, what the η-expansion reads
  (`EtaExpand.runWithFacts`), the chain of references from an alias to a global or kernel with the
  same facts for each link, and `ReadSet.interfaceHash`. The one read of the whole program is the set of kernels that
  have an alias; it is hashed into the file's header. The list was checked by reading the four
  passes, and nothing in the compiler checks it for them; signature inference is checked
  (`test.loopCheck` bit 16).
- **Not used** with `inline.preMono`, which copies bodies from one module to another.
- **`verify`** settles the program twice, with the file and without, and fails on a difference. It
  also hashes for the state file without the definitions file, which is what found the second fault
  below.

**Faults found, both older than S9 and both fixed.** Neither could change the output; each broke
"a clean and a warm build write the same bytes" (MONO_043).

- In development mode a spec was filed with the ⊤ codes of whichever demand came first, so a warm
  build could file another code than a clean one. It is now filed with every arrow at the plain ⊤.
- A definition's hash depended on what was hashed before it: `BodyHash` kept hashes of alias
  expansions from one definition to the next, by the alias and its arguments, but the same alias can hold its expansion
  written in two ways. 120 of 46,881 records of a development-mode self-compile changed with the
  order. The memo now serves one definition at a time (a test in `BodyHashTest`).

**Measured** (2026-12-25; self-compile, optimized mode, idle machine, one build at a time, mean of two
rounds that differ by at most 0.9 s; every bundle equal to the one built with both caches off):

| Build | Both caches off | `specState` and `unitCache` on |
|---|---|---|
| Cold | 76.2 s | 91.1 s |
| Warm, nothing edited | 51.0 s | 19.8 s |
| Warm after e1 | 52.1 s | 24.0 s |
| Warm after e3 | 52.1 s | 24.0 s |
| Warm after e5 | 59.0 s | 33.1 s |

- After e1 signature inference takes 0.12 s (2.3 s before S9) and the typed graph loads in 0.87 s
  (5.4 to 5.6 s before, when loading hashed every definition).
- **The first build costs 15 s more.** In round 1: signatures and definition hashes 7.5 s, writing the
  state file 4.2 s, loading the graph 2.6 s, slices 1.9 s, writing fragments 1.0 s; the work loop's time is 2.6 s less, since inference moved out of it.
- What is left after e1: identifiers 4.1 s; code generation 3.6 s, of it slices 1.7 s; the state file 3.8 s, read and
  written; representation 2.0 s; parse, check and build 2.0 s; prune 1.4 s; global optimization 1.2 s;
  settles 1.1 s; work loop 1.1 s; naming 0.7 s; inlining 0.7 s. S10 to S15 aim at the passes after the loop, and
  neither identifiers nor the state file's own cost is in any step.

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

### S10 to S12 as built (2026-12-25)

Three passes now decide from facts that are functions of one node, and are checked to do so. Nothing is
stored yet: S15 adds the facts to the state file, when the shapes of all of them are known. None has a
setting, and none changes the output.

**S10, the steps after the loop** (`Compiler.Monomorphize.Contribution`). The part of a spec is its
references, whether it uses a `Debug` kernel, its closures with a member, its custom types, and the types its
calls keep for printing. The last are apart from the custom types because pruning closes the leftover number
variables of a node but not those. Rule: **MONO_045**. Check: `test.loopCheck` bit 64 runs the steps again
with two thirds of the nodes hidden. The settle of closure results writes nothing on the self-compile or in
70 test programs, so a mistake there shows only in what the pass counts; the check compares those counts too.

**S11, representation** (`Compiler.MonoOpt.RepresentationChoice`). `choose` gets facts and no node, so the
types rule out a read. The second kernel-visibility pass, over the rewritten graph, is gone: the roots are
erased and closed again. Rule: **MONO_046**. Check: under `repr.validate` the choices are taken again from
the erased nodes. All E2E programs were compiled with that on: 1,958 equal. Two fail the older comparison
of the meets, and did with S9's compiler: `UnboxAndThenNothingTest` and `MVarSharedNewTaskTest`. A meet of an
expression that the erasure removed stays in the carried list, which `RepresentationMeets.translate` allows
and the comparison does not. It can only leave a type boxed. Open: relax the comparison to "carried includes
recollected".

**S12, the inliner.** Tables of candidates, arities and loopifiable specs are made from a summary of each
spec. What a caller read needs no log: every name it meets is in its own node or in a body it copied, and
the copies are recorded. Rule: **MONO_047**. Check: bit 64 again, with each spec rewritten while all else is
hidden. It found two reads that the copies missed, on 59 of 55,128 specs: a value that is a bare kernel
reference, and a body read and then declined by the stage-arity cap.

Full build of the compiler, quiet machine, mean of two rounds, all bundles equal: S9 50.9 s, S10 50.8, S11
51.2, S12 51.7. Collecting S10's parts costs 1.0 s and saves 0.8 s in the prune; S11's facts cost 0.6 s and
170 MB.

`check-loop.sh` and `check-order-shuffle.sh` now put the run in the name of their build folders. Two runs at
once used to move each other's away.

### S13 and S14 as built (2026-12-25)

**S13, global optimization.** `AbiCloning` makes its index from rows, one for each closure with a member,
that are facts of one node. The fingerprints in them name specs and members by their stable names, so that rows of two
builds can be compared. Member arities, signatures, kernel forwarders and what a node shows its callers are facts
too. `CafHoist` hoists each node alone and then gives equal bodies one spec. Rule: **MONO_048**.

**S14, the tables of code generation** (`Compiler.GenerateMlir.SpecFacts`). Each table is made from the facts of the
specs, and none of the deciding functions is given a node. What depends on another spec is left open in a fact and settled from
all of them: a result that is another function's (`StructReturn`), a parameter passed on whole (`ParamSplit`), a callback
passed on (`ListTemplate`). Rule: **CGEN_119**. `repr.validate` now lets the meets carried over the erasure be more
than those collected again, which closes the open point of S11.

Output against the step before, for each of the two: 1,958 programs and the self-compile equal.
Full build of the compiler, caches off, idle machine, two rounds: S12 52.1 and 51.4 s, S13 52.5 and 52.4, S14 52.4 and
52.5; peak memory 7.04, 7.22 and 7.24 GB. S13's fingerprints of all closures cost 1.0 s of global optimization. Closed
2026-12-28: they are computed on need in every build (`incremental-build-costs-00-master.md`, step 6).

### S16 as built (2026-12-26)

**`names.unitCache` and `names.specState` are `"on"` by default, in both modes.** They stay off on Node, with `--no-cache`, and with
the test settings that would make them wrong.

Whatever compares two builds must turn them off, or it compares a build with itself. A unit's key leaves out `test.shuffle`, so the
order-shuffle gate would have passed without testing anything. The native bootstrap stages (7a, 8a, 9b) use
`compiler/cmake/bootstrap/caches-off.json`; the gate scripts set both settings themselves.

**The `incremental-build` gate** (`test/scripts/check-incremental-build.py`) edits the compiler, builds it with the caches of the build
before, and compares the bundle with that of a build with them off. `bootstrap` runs it with one edit; `--edits all` makes each of the
27 alone, `--replay N` makes and takes back edits at random.

Results: all 27 edits equal; median 29.0 s against 56.3 s, 25.2 to 51.9 s. A replay of random edits on top of each other, 12 steps
optimized (up to 11 edits in place) and 6 in development mode, equal at every step. In development mode nl-e1 takes 21.2 s against
31.1, but x12-e4 and x12-e6 are about 5 s slower than without the caches (35.9 against 31.4, and 38 against 33).

**Open:** a build in development mode after such an edit should not lose. Not looked into.

G8, the perturbation of each slice, was not run. The caches are on because of the edits that were tried, not because the keys are
proven complete.

### After S16: the 11 seconds outside S15 (user ruling 2026-12-25: S15 first, then come back to these)

**At the end of S16 (user request 2026-12-25):** write a report on what part 05 achieved, bring `commit.txt` up to date, and go on to part 06.
The 11 seconds below stay open and this plan stays `partial`; they are taken up later.

A build after a one-function edit takes 24.0 s with S4 and S9 (e1). S15 does not touch 11.1 s of it, which every edit pays:

| Part | Time |
|---|---|
| Id assignment | 4.0 s |
| State file: load and write | 1.8 + 2.0 s |
| Parse, check and build | 2.0 s |
| Typed graph load | 0.9 s |
| Pre-mono passes | 0.3 s |

The digests of S15b, about 3 s after e1 as `StageDump` makes them, are to be made cheaper in the same pass (user ruling 2026-12-25).

**Status: open, not designed.** This plan stays `partial` until they are done or the user drops them. Measure again first, since
S15's second file changes the picture. The settle passes, the merge and the naming (2.0 s), which go over the registry, are not in the 11 s and
are not saved by S15 either.

**Measured again after S16 (2026-12-26, from the log of nl-e1, 27.5 s):** the parts above came to 12.4 s: id assignment 4.2, state
file 2.0 + 2.3, parse, check and build 2.3, typed graph 1.2, pre-mono passes 0.4. Only 6 of 57,131 specs were translated and 2 of
554 units generated.

**Also fixed costs, for the same pass:** code generation takes 3.8 s, of which the two units are about 0.05 s. The unit keys (the
slices of all 45,581 specs) take 1.9 s; the 33 fragments that belong to no unit about 0.7 s, generated and encoded anew in every
build; cache lookup and replay 0.7 s; tables and the unit plan 0.4 s. Keeping the 33 fragments when their inputs are unchanged
looks the easier of the two large ones (not tried). Skipping keys needs to know which specs are unchanged, as S15c did.

### S15, how it will be built (2026-12-25)

**What it can save.** After e1, with S4 and S9, a build takes 24.0 s: 7.3 s before monomorphization
and 3.8 s to read and write the state file, neither of which S15 touches, and about 10.5 s in what
S15 can skip (install 1.1, settles 1.0, merge 0.3, prune 1.4, naming 0.7, representation 2.0,
inliner 0.7, global optimization 1.3, tables 0.5, slices 1.7). The decisions and the facts' own reading and
writing take some of that back. Expected: 16 to 18 s, not the 10 s of the step table, which was
estimated before the parts were measured.

**A spec's result at each stage** is a function of its node at the stage before, and of what it consults: the
decisions on the types, members and specs it mentions, and the bodies it copies. A spec can
consult another one only by a reference in its own node or in a body it copied (MONO_047,
CGEN_119). So no read log is needed beyond the copies, which is simpler than the design's "by log":

- **Digests.** For each spec and stage, a hash of what others can see of it at that stage: its symbol;
  its summary for the inliner; its facts for global optimization; its rows in the tables.
  For each type and member, a hash of what was decided on it.
- **Mentions.** For each spec, the specs, types and members in its item-end node, and the specs
  whose bodies it copied, with those bodies' mentions. Types are taken before the erasure.
- **A spec is dirty at a stage** if its record did not hold, it was dirty at the stage before, or a
  digest of something it mentions is not the one stored. A spec that is dirty at no stage has the
  final node it had.

They are kept in a second file beside the state file and written after code generation, tied to the
state file by its hash. The state file keeps its layout and MONO_043 its check.

| Part | Builds | Check |
|---|---|---|
| S15a | Digests and mentions, written and read. **A dry run:** a warm build says which specs are clean, and builds everything all the same | Every spec called clean has the slice, the facts and the final node hash that the file has, for each edit of the corpora. Counts how many nodes each edit needs, and what the file costs |
| S15b | The facts of S10 to S14 in the file. The decisions are made from the stored facts of clean specs | The decisions equal those made from the nodes |
| S15c | Clean specs get no node | The bundle and both files equal a clean build's |

The dry run comes first because its mistakes are visible: a digest or a mention that is missing shows as a
clean spec whose result changed, while every node is still there to compare. If S15a shows that ordinary
edits need most of the nodes, S15b and S15c are not worth building; that is then reported before going on.

**What the dry run has found.** It is made with two clean builds, one of them edited, that dump their digests
(`Compiler.Pipeline.StageDump`, bit 128 of `test.loopCheck`), and a script that applies the rule to them. So it
needs neither the second file nor a warm build. Three digests were wrong at first:

- A type a call is stamped with need not be mentioned by the caller: it is that of the target's captures. The digest of
  a member must cover how the types in it are represented. Without that, e5 gave 56 specs wrongly called clean.
- The specs that a member can stand for count only at the function type of the call. Taken all together, one new
  instance of a `List` function made 5,030 specs dirty (e4); now 46.
- A closure has no stable name before global optimization, and its number is of the run. In a digest it must be
  written by its owner and its place in it.

With these mended, the 26 edits of `test/incremental/edits` tried on the self-compile (all but nl-e2, which was tried before the last
changes to the digests) give no spec wrongly called clean. Nodes needed, of about 45,000: none for 3 edits, 27 to 558 for 11, 872 to
2,638 for 6, 3,395 to 11,844 for 4, and 20,306 and 25,213 for a new constructor and a new record field of a
widely used type.

**Which specs are kept** is not a fact of one spec: a clean spec is pruned when an edit removes the last reference to it.
Development mode showed this (two small programs; the content was right, the spec was gone). It is decided by a
walk from `main`, by the stored references of clean specs and the new ones of the others. These must be the references at the
prune, not those of the final nodes: global optimization, which is next, removes some, and in the compiler 170 kept specs
are named by no final node. The checker does this walk and compares it with the build's specs both ways. A clean spec that was not kept before and now is needs its node.

19 edits that change how a type, a pair, a constant, an encoder or a closure is represented, on a small program, in both modes:
none wrong. The edits of `test/read-set` in both modes: none wrong. The 27 edits of the self-compile in development mode: no
clean spec has another result.

**S15b, what has to be settled first.** The table above says that the facts of S10 to S14 go into the file. As types they are many
(`InlineSimplify.View`, `AbiCloning.Row`, `MemberArity.Facts`, `GlobalOptimize.Callee`, `SpecFacts.Facts` with five kinds of its own, the
entries of `Slices`), some hold expressions and types, and each would need a codec. Two ways:

1. *A codec for each fact.* No clean node is ever built. The most code, and a new fact needs a new codec.
2. *The digests, the mentions, the references at the prune and the decisions* are stored, and the facts are computed from the nodes
   of the specs that the needed ones mention. Little to store, but each stage needs the ring of specs around the last one, so more nodes.

**Way 2 is chosen (2026-12-25).** Nodes needed on the self-compile, of about 45,000, with one, two and three rings (a ring adds the specs
that a node names, and those whose closures are in its lambda sets):

| Edit | Needed | 1 ring | 2 rings | 3 rings |
|---|---|---|---|---|
| x13-e3, x12-e1 | 27, 38 | 93, 223 | 152, 520 | 206, 861 |
| x12-e8 | 873 | 1,450 | 2,669 | 4,233 |
| x12-e5, nl-e3, nl-e1, nl-e2 | 1,381 to 1,709 | 2,713 to 3,409 | 4,674 to 6,101 | 7,156 to 9,474 |
| nl-e4 (a new instance of a generic function) | 5,899 | 11,553 | 17,377 | 22,206 |
| nl-e5, x12-e4 (a widely used type) | 20,273, 25,844 | 26,731, 28,982 | 32,014, 32,943 | 35,568, 35,627 |

**Correction, the same day: the rings are not enough.** They give what a needed spec consults, but some decisions are taken from the
facts of all specs, however far away: the settle passes, the merge and the constructor shapes (`Contribution.Part`), the erased, nullable
and tagged types (`RepresentationChoice.Facts`: every meet of two views of a type), and the workers and thunks (`SpecFacts.Facts`). Most
are decided from a union over the specs. So either these facts are stored after all, for all specs, or a build takes the stored
decisions as they are when the edit leaves the union as it was, and builds all nodes when it does not. To be measured before either is built: for
each edit, whether the union of each kind changes. The table above holds for the consulted facts (S12, S13) only.

**Measured (15 edits of the self-compile, optimized mode).** The unions are small: 44,734 closures (member, parameters, result), 6,765
custom types, 1,512 types that a kernel sees, 12,031 meets of two different types.

| What the edit does to the union | Edits |
|---|---|
| Nothing at all | 6: x12-e1, x12-e2, x12-e5, x12-e7, x12-e10, nl-e3 |
| 1 to 5 new closures, nothing else | 7: nl-e1, nl-e2, nl-e4, x12-e8, x13-e3, x13-e5, x13-e10 |
| 4 new closures, 1 gone, 4 new meets | 1: nl-e6 |
| Nothing, but 187 decisions on types change, by the declaration alone | 1: nl-e5 |

Custom types and kernel types changed in none, and the decisions on types only in nl-e5. So the declarations are an input beside the
union. The constructors that are specs are part of it too; they were not in this count.

**So the unions are stored, each entry with the number of specs that add it,** and not the facts of each spec. A build adds the entries
of the specs it translated and takes away those of the records that it did not use; the facts of an old record are found from its node, which the
state file still has. If no entry comes or goes, and no declaration differs, the stored decisions on types stand. If one does, the decisions are
taken again from the union, which needs no node, and are compared by the digests as before. This rests on one property: a spec whose
record holds adds what it added before. `StageDump` has a row for what each spec adds, and the checker compares them. The small programs
hold in both modes (52 builds), and so do 7 edits of the self-compile in each mode, among them x12-e4, which
adds and removes some 1,770 entries. The worker choices of S14
(`SpecFacts`) follow chains of calls and are not a union; see below.

**The facts for the workers** (self-compile, 45,504 specs with a node):

| Fact | Specs that have it |
|---|---|
| Could return its result in pieces (`structReturn.candidate`) | 4,399 |
| Calls made in a `let` (`letCalls`) | 5,972, with 11,877 calls |
| Parameters that could be split | 3,502 |
| Calls that could use a split parameter | 3,621, with 8,483 calls |
| Constant bodies (`thunk`) | 467 |
| Asks for a `$hashed` worker, could get one | 6, 11,384 |
| Could be a list op (`listTemplate`) | 33,340 |

So the first five can be stored for the specs that have them. The last two are had by many specs and asked of few: only of those that the 6 calls
and the `List` functions lead to. Those facts are to be found from nodes, for the specs that are asked. The number asked is not measured yet.

**The first piece: decisions from lists** (`RepresentationChoice.Inputs`). `choose` is given the types the kernels see and the meets, as two lists, and
no facts by spec. A stored list has neither the order nor the repeats of the program's, so under `repr.validate` the decisions are taken again from
the lists with one of each and in reverse, and must be the same. All programs of the test suites (1,960 that compile) and the self-compile were built with
that on: equal to S15a's. A compiler made to drop three entries of each reduced list fails it on 3 of 40 programs.

**Storage, simpler than counts.** The kernel types and the meets go into one table in the file, each once, and a spec has the list of its
indexes in it. The lists of a build are then those of the specs whose records hold, and the facts of the specs it translated. Nothing is
taken away, and no old node is decoded. This replaces "each entry with the number of specs that add it" above.

**Size and cost (estimates from a dump of the self-compile).** Digests, mentions, references and copies are 2.3 million numbers, about 7.2 MB;
the state file is 19.2 MB and takes 1.8 s to load. Making the digests as `StageDump` does adds some 15 s to a full build, with another
build running. A warm build needs them for the specs in the rings too, a fifth of all after e1, so about 3 s. **User ruling
(2026-12-25): that is fine for now;** no effort goes into making them cheaper in this part. It belongs to the later pass over the 11 seconds.

**The second file, first part (2026-12-25; in the working copy, not merged).** `Compiler.Pipeline.StageFacts` has the digests, mentions, copies and
references, tied to the state file by its hash, and says which specs an edit leaves as they were (`changed`, `kept`). Every node is still built, and each
build that has the last one's file compares what the file says with what it made (`check`). Under `names.specState` `verify` a mistake fails the build.

| Checked | Result |
|---|---|
| 26 edits of the small programs and 2 builds without an edit, both modes, `on` and `verify` | 112 checks, none wrong; warm and clean builds write the same bundle and the same file (compared by name) |
| nl-e1, nl-e5, x12-e4 on the self-compile, both modes, `on` and `verify` | 12 checks, none wrong; each warm bundle equal to the one made anew |
| A compiler that ignores changed types, 19 edits of representation | fails 4 builds in optimized and 5 in development mode |

Specs of the self-compile that may come out otherwise, in optimized mode: 52 of 45,117 after nl-e1, 1,386 after nl-e5, 2,694 after x12-e4. These are fewer than the
"needed" of the ring tables above, which also count what code generation needs of the units' other specs.

Two faults found on the way. A clean build knew of more specs a member could stand for than a warm one; only the mentioned ones are kept now. And the
state file has records of about 1,000 specs that the steps after the loop drop or merge; asking for their names crashed. No small program
has such specs: one is to be added to the gate.

**S15b is complete in the working copy (2026-12-25), and merged together with S15c:** alone it makes a warm build slower (nl-e1 43 s, not 24), since the
facts are made and compared while every node is still built. `Compiler.Pipeline.StageInputs` keeps what each spec adds to the inputs of
`RepresentationChoice` (kernel types, meets, constructors, custom types), in one table of types without lambda sets. The check has a third part: a
spec whose record holds adds what it added.

The short set found two more faults, both mended:

- **The inliner's copies were missing.** `Metrics.copies` is filled only when a report or a check asks for it. The dry runs asked; an ordinary build did not, so the
  file had none, and a spec with a changed body copied into it was called unchanged (`definitions` in development mode, edit `cost`). The
  self-compile edits had passed without them. The inliner now lists them whenever the file is kept, and the gate wants some in the file.
- **The file's order was that of the solver's work** (`shuffle-both`). Everything in it is now ordered by what names it in every build, so a clean, a warm and a
  shuffled build write the same bytes, as MONO_043 has it for the state file.

`check-state-file.py` and `check-definitions.py` know the third file, compare it byte for byte and damage it in six ways. Short set: 23,562 unit tests, 1,960
programs and the self-compile equal, all gates passed; those that failed first were run again after the changes, and the others were not (R10).
Not checked yet: that the decisions made from the stored inputs are those made from the nodes. That comes with S15c, which is the first to make them so.

**S15c, first experiment (2026-12-25): does a partial program give the full build's results?** Self-compile, optimized; the 199 specs of three modules
that reach code generation, with the nodes of 1, 2 and 3 rings of neighbours; the representation pass still saw every node. Compared by the entries'
hashes (signature and rows, inline body, node) with a full build. Control with every node: 45,578 of 45,579 the same.

| Rings | Nodes | Same of 199 | Inline and simplify | Global optimization | Code generation |
|---|---|---|---|---|---|
| all | 56,090 | - | 1.3 s | 6.5 s | 16.0 s |
| 1 | 2,312 | crash: `signatureOf`, no node | - | - | - |
| 2 | 15,530 | 167 | 0.3 s | 1.0 s | 0.2 s |
| 3 | 25,400 | 170 | 0.4 s | 1.5 s | 0.3 s |

(Times are of single runs, for scale only.) Of the 29 that differ with 3 rings:

- 27 count as copyable only in the partial build. `copyableBodies` leaves out recursive specs by `callEdges`, which this experiment, with `inline.pruneDead` off, had
  only when `KnownCtorCase` folded something. To do: make the cycles from the refs after inlining, which the stage file has for every spec.
- 1 differs in its rows (`run`). Its struct return depends on its callers (`StructReturn.promoted`, `letCalls`), some outside the rings; not traced to the
  caller. To do: store the `StructReturn` and `ParamSplit` facts of each spec that has any.
- 1 differs in its node (`plainWords`). What it reads of its neighbours is the same; the decisions about the closures it mentions are not, as they join every spec a
  closure flows through. The file has their digests only. To do: store the decisions.

**S15c, the closures.** Both decisions about closures, which one a call reaches (`AbiCloning`) and how many arguments a member takes at once
(`MemberArity`), are made from facts that belong to one spec. `AbiCloning.abiCloningPassWith` now takes these facts, and
`Compiler.Pipeline.StageClosures` keeps them. Counted on the self-compile, before top-level functions are wrapped: 42,907 closures with a member, with 119,000
types and the result types; no blocked member, no forwarder, and no print that names a closure outside it by its number.

- A closure's print is kept as a digest (they are 47 MB). The types in a print are compared with their lambda sets, so the digest writes a set's members by
  their stable hashes (`StableNames.typeToken`).
- A closure is named by its symbol at the end of code generation, since later passes can move or drop it.
- The first parameter of a function keeps its exact type, with its lambda sets. For a `List` function the pass reads there which closure it is given
  (`listCallbackStamps`), and picks among several specs of one global by exact type (`matchSpec`). No other lambda set matters outside a print.

**Proved on the self-compile (2026-12-25):** a scratch compiler wrote these facts of every spec to bytes, read them back, and made all decisions about closures
from what it read. Its output is that of the normal compiler, byte for byte, in both modes. Development mode is weak evidence, as it has no lambda sets.
Without the exact types, 19 `List` specs came out otherwise.

**S15c, the choices of code generation.** `Compiler.Pipeline.StageWorkers` keeps `SpecFacts.Facts` of each spec: signature, constructor, what struct return,
parameter split, `$hashed` workers and list templates read. Layouts are made again from types. Two facts hold an expression (a constant's body, a
`$hashed` seed): 473 of 45,579 specs in optimized mode, 510 of 38,122 in development mode. Such a body is needed only where the spec is referred to, so there is a flag, and
the spec is to be built then.

**Proved in the same way (2026-12-25):** with these facts and those of the closures read back from bytes for every spec, the output of the self-compile is
the same, byte for byte, in both modes. The expressions and the closures' numbers were put back from the build itself.

**S15c, in the file (2026-12-25).** The stage file (`stages 2`) has both groups of facts, for each spec that gets code, and `StageFacts.check` compares them
in the last build and this one: a spec called unchanged must contribute what it did. Two things came up:

- *Hoisted constants with equal content* were numbered by their owners (`CafHoist_hoist_$_<H>_0`, `_1`), so an edit elsewhere could rename a constant in an
  unchanged spec. `CafHoist` now makes one spec for each content. Self-compile, optimized: 291 constants become 288, every other symbol
  is the same; development mode is the same byte for byte.
- *A closure whose member no type mentions* has no name for its member. Development mode has many, as it has no lambda sets. No call finds
  such a closure, so its facts are left out. `--stats` now says so when the file is not written.

**What else reads the whole program**, looked up in the code: `CsePurity.analyze` matters only for general CSE and for hoisting of computations, both off; it now works
from facts by spec (`ofFacts`). `EraseWrappers.planFrom`, `KnownCtorCase` and `CafHoist` ask which specs are constructors, which does not need a
node. `cafMemo.dedupe` merges specs across the program and is off. A build with one of these on builds all nodes.

**How a build will skip specs.** The needed specs are the changed ones and all in their output units. They and their neighbours keep their nodes;
of the others the stored facts are used (`Compiler.Pipeline.StageReuse`), their closures under numbers of their own. A unit is reused by its stored key when none of its specs
changed and nothing that they read of others did. If a unit turns out to need code though it was not expected to, its specs are added and the passes run again.

**One ring of neighbours is enough (2026-12-25).** The first experiment again, now with the stored facts: 199 specs of three modules, self-compile, optimized,
compared by their slices with a build that has all nodes.

| Nodes kept | Nodes | Specs with the full build's result |
|---|---|---|
| all | 56,090 | 45,576 of 45,576 (control) |
| 1 ring | 2,768 | 199 of 199 |

A ring is what a spec refers to or copied, followed further where a spec only names another. Without stored facts, two rings gave 167 and three 170.
Four things were needed:

- The prune after the inliner uses the stored references of the specs without a node (`Prune.pruneAfterInlineWith`), and takes dead specs out of the registry
  too, since `AbiCloning` looks there for a spec that matches.
- Recursion is decided on the call edges of all specs, not only of those with a node (`InlineSimplify.buildCallGraph`).
- What a spec shows its callers for the staging of calls (`GlobalOptimize.Callee`) is a third kind of stored fact, in `StageClosures`.
- `StageReuse` numbers every closure of the file, whatever the registry has. It first numbered those of the specs present; hoisting adds specs between two uses,
  the numbers moved, and one call named the wrong function. Nothing but the comparison showed it.

**S15c works, and is slower than not skipping: stopped, not merged (2026-12-25).** A build after an edit made only the specs it had to, and wrote its own
stage file. Checked with clean builds: 74 edit builds of three small programs in both modes had the same bundle and the same stage file as a clean
build, and a self-compile after nl-e1 and after nl-e5 (optimized mode) the same bundle. Self-compile after nl-e1, optimized, idle machine, one build of each:

| Phase | Caches on, before S15b (S14) | With S15c |
|---|---|---|
| Representation, with the digests of S15b | 2.8 s | 8.1 s |
| Inline and simplify; with S15c the stage file is read here and all rounds run | 0.7 s | 14.0 s |
| Global optimization | 2.3 s | not run |
| MLIR codegen | 3.6 s | 1.1 s |
| Not in a phase (the stage file is written) | 0.1 s | 2.2 s |
| Whole build | 26.6 s | 42.5 s |

The build took two rounds, 1,027 nodes of 56,094 and 4 units of 554. So the choice of what to make is good, and the bookkeeping is the cost: stack samples
of these phases lie evenly over reading the file (42.7 MB), the digests, `StageReuse.of_`, `StageFacts.changed` and `assemble`, `StageDump.results` and the plan of the
units. Each goes over the whole program, in every round. All that skipping can avoid is the 9.5 s of these phases, so the bookkeeping, about 25 s now,
would have to fall well below that before anything is gained. After nl-e5, which changes 1,400 specs, more than half of the nodes were needed and the build fell back to a full one,
79 s in all.

To take it up again, make the facts and their digests per module, so that those of an unchanged module are neither read nor made. The code is on
the shadow branch `s15b-wip`, with S15b, which nothing uses without it. Found on the way, and to keep in mind:

- Global optimization splits constants off point-free definitions (`…_caf_$_…`) before it chooses closures. They are entries that monomorphization never saw.
- The ids of type variables differ between builds, so no digest may have them.
- The body of a spec matters to another only when that one calls `Bytes.encode`.

**For the later pass:** the file is 32 MB, not 7.2, since a hash is written as 32 characters. As 16 bytes it would be about half. Making the digests costs 14.4 s of
a full build (67.6 to 82.0 s, idle machine).

**The second piece, the closures, needs no code.** `SettleInputs.ofParts` joins the closures of a member with a merge that is the same in any order
and for repeated entries, and check 4 of `test.loopCheck` already takes specs out and puts them back.

**What S15c can save, looked at again.** The settle passes (1.0 s), the merge (0.3) and the naming (0.7) go over the registry, not the nodes, and
the registry has an entry for every spec whether it has a node or not. So a build without the clean nodes still does them. What goes with the
nodes is install 1.1, prune 1.4, representation 2.0, inliner 0.7, global optimization 1.3, tables 0.5 and slices 1.7: 8.7 s of the 24.0.

| Edit | Share of the nodes needed (3 rings) | Saved of the 8.7 s | Build, with 0.5 to 1 s for the second file |
|---|---|---|---|
| x12-e1, x13-e3 | under 2 % | 8.5 | about 16 to 16.5 s |
| nl-e1, nl-e2, nl-e3 | 20 % | 7.0 | about 17.5 to 18 s |
| nl-e4 | 49 % | 4.4 | about 20 to 20.5 s |

These are estimates: they take the cost to follow the number of nodes, and leave out a stage that has to be repeated. The steps before
monomorphization (7.3 s) and the state file (3.8 s) are larger than what is left, and are not part of S15.

Way 1 stays open for a fact whose ring turns out to be the costly one. A build whose needed set passes half of
the specs builds all nodes, as now.

**Open, to be settled in S15b:** a digest of a changed spec is known only once the spec is built, and can make others dirty. So
the needed set grows as stages are done, and the build must either repeat a stage for the specs added or start over with all nodes.

**S15a is done.** The checker, with the walk for the kept specs: 9 edits of the self-compile in each mode, and the 26 small ones in both, none
wrong. The other edits were checked for their results only, before the walk was mended.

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
| 8 | A stale-demand gate fails on some program. It did, at 478, on three hand-written programs, and a second cause showed on four more; since step M-1 every known case gives one output and the counters are 0. What still rests on tests alone is marked in "Proof obligations". | The order-shuffle gate, which runs the counters under every seed |
| 9 | Per-build cost of the new hashing: the monomorphization keys (+2.3 s, unoptimised, and no step yet turns them on by default), combined slices and contributions (part 04's slices cost 1.9 s) | M0 measures; M3's cost model |
| 10 | The merged body is a choice among differing bodies (13 of 918) | order-free after M-1 bit 4; the choice is part of the merge decision's contribution |
| 11 | The JVM path and the representative picks | Settled in step M-1 (c) |
| 12 | Concurrent builds corrupted each other through the package-cache race | Fixed in step M-1 (g) |
| 13 | A stale `Int` justified itself around a cycle of specs (Cx6, Cx14, Cx16, Cx17) | Fixed in step M-1; the programs are in the corpus |
| 14 | Recursion ties are recognised in another way than before, and clean output changed in 78 end-to-end programs | LSS_018's termination argument re-checked and the full gates run on the new output (M-1 e, f) |
