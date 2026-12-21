---
status: not-started
updated: 2026-12-21
---

# Part 05: skipping the global phase for unchanged code

Part of `incremental-front-end-00-master.md`. Research:
`design_docs/incremental-builds/stable-ids/frontend-cache-research.md`, the second section 7
("Skipping the global phase"). Earlier design work this part builds on:
`design_docs/incremental-builds/` docs 04, 05, 10 (per-unit summaries and whole-program solves
on them) and 11, and experiments X6, X7, X7b, X7c and X8.

Requires part 04, and part 01 steps N6 and N7.

## Goal, and how far this plan gets

The aim: a cached MLIR fragment stands for the output of the whole global phase, so that for
code that did not change, monomorphization, the optimizer and code generation are all skipped.

**Preferred route: store no monomorphized nodes.** The only large artifact stays the MLIR
fragment of part 04. Beside it the cache holds small **records** per spec. An unchanged spec in
an unchanged unit is not translated, optimized or generated; its records are replayed and its
unit's fragment reused.

**State of this route.** Two adversarial reviews have been through it. Steps M0 and M1
(measurement and a replay prototype) are ready to build. Everything after them depends on a
design that does not exist yet (step M3), because the reviews found that the simple version of
this route is unsound in one place and incomplete in two. The fallback route (store the nodes)
avoids those problems at a higher cost per build, but it is not free either: it needs a node
codec that does not exist, and it needs the same stable forms for ids.

| After | For an unchanged spec in an unchanged unit, what is skipped | What still runs every build |
|---|---|---|
| Part 04 | code generation and encoding | everything before it |
| M6 (reuse) | its translation, the post-mono rewrites on it, table building and slicing over it | graph load, id assignment and the pre-mono passes; body hashing; loading and validating its records; replay; signatures; the whole-program steps after the loop (settles, merge, naming, prune, checks); the 13 whole-program decisions, on stored contributions; and, for every **dirty unit**, translation and optimization of all its specs |
| M7 (research) | replay | the rest of the list above |

So the aim is not fully reached by any step that has a design. What M6 removes is the per-spec
work for units that did not change.

## What is known about monomorphization

- **Measured:** 24.4 s of the cold self-compile, under one timer, which also contains the checks
  that walk every node (three run by default). The post-mono passes measure about 3.4 s (median;
  one run split as representation 1.6, inlining 0.64, optimizer 1.3). About 3.8 s of wall time
  has no timer: it includes graph load, id assignment and the pre-mono passes, and anything else
  untimed. Computing the monomorphization keys of part 01 costs +2.3 s per build, unoptimised.
- **By code reading, unmeasured:** most of the 24.4 s is the work loop that translates one spec
  at a time, each item starting from a fresh solver store.
- **A spec's node is final when its work item ends, except for:**
  1. pruning, which turns leftover number variables into `Int` using the taint table as it
     stands at the end of the loop, and recomputes constructor shapes from the closed nodes;
  2. a spec marked dirty by a later join, which is translated again at its joined type and its
     node overwritten;
  3. the Dynamic check, which rewrites print types in nodes.
  The merge of converged specs reads registry types only and remaps references between specs
  that share one symbol, so it does not change emitted text. One settle pass reads lambda homes
  from nodes.
- **The taint table** maps a type variable to its class. It starts with the type checker's
  classes; at the end of each item the compiler adds an entry for each variable that proved to
  be a number in that spec, so every other spec of the definition treats it as one. It is read
  during translation (it changes which callee instances a body demands), by the kernel-licence
  checks and by the final prune. Figures in older documents for taint crossing definitions
  (experiment X7) predate the fix of 2026-12-17.
- **Run-wide state crosses between items in many places.** Besides the number-taint table and
  joins of demands that share a key (rare: 0 to 1 flush rounds on the self-compile): the
  demand-qualified members used by the recursive lambda-set tie-break; the call memo, which
  skips the enqueue when a spec was already demanded; the record of lambda ids first minted per
  spec; lambda-set signatures, inferred lazily in demand order and checked against the taint
  table; flex marks read by a settle pass; widened keys fixed by the first creator; ports; the
  spec budget; and four id counters. Step M0 turns this list into a table.

## Design

### Records

| Record | Found by | Valid when | Holds |
|---|---|---|---|
| Signature, per definition or cycle | the definition's name | its body hash (after the pre-mono passes), the signatures it references and the taint entries its kernel-licence checks read are unchanged | the lambda-set signature in stable form |
| Translation record, per spec | the spec's filing key and stored type | every entry of its **read set** still has the recorded hash | the read set as (input, hash) pairs; the **effect log**; the record hash of its node (part 01 N6), for verification |
| Slice record, per spec | the spec | its **combined slice** is unchanged | its **contributions** to the whole-program decisions, and its part 04 slice hash |
| Read snapshot, per spec | the spec | with its translation record | the values the item read from shared state, in order, for rebuilding it alone |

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
  free-local tables; taint entries read; the spec budget; the widened key a spec was created
  under; config. M0 completes this list.
- **Taint keys.** The taint table is keyed by type-variable ids, which one pass numbers over
  the whole merged program (annotations first, then nodes, in global key order), so any edit
  earlier in that order shifts every later id. Research (`mono-type-variable-ids-and-taint.md`)
  found a stable form. Since a fix of 2026-12-17, an item adds taint entries only for the
  non-annotation variables of the definition it is translating, so taint crosses between specs
  of one definition, not between definitions. A key is therefore named by (owning definition,
  the variable's order of first appearance in that definition's body), which the body-hash walk
  of part 01 N6 already computes. The name is valid exactly when the definition's body hash
  matches, and the read set holds that hash. Records store (name, value read); the effect log
  stores names written. Type-variable ids left inside nodes get the same form. A counted check,
  expected to read zero, guards the claim that no other variable ever gains an entry.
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
  cause needless rebuilds; part 03 removes several, and M3 lists the rest.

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
count in size classes of 256. That gives 594 units with at most 289 specs each, and the same
edit rebuilds about 830 specs. A module crossing a size-class boundary is rebuilt once; adding
up to 5 specs to any module crossed none in simulation.

Beyond that, the real fix for this route is reuse of individual functions inside a dirty unit.
The bytecode writer already encodes each function on its own, and its bytes depend on the
module only through table indices, so splicing a cached function needs a walker that remaps
those indices. That is a later step if M0 shows dirty units still dominate.

Other units' nodes are also needed where a step copies bodies: inlining, constant thunks and
bytes fusion. That set is a transitive closure. Its size is unknown: no existing output records
inlining edges.

### Rebuilding a node

A node cannot be rebuilt after the loop by simply translating again: translation would then see
the registry's final joined types, the end-of-loop taint table and recomputed demand-qualified
members. An earlier draft ran the replay walk twice. Research found a cheaper way:

- **Store the values an item read from shared state, in read order**: taint bits, memo hits,
  demand-qualified and first-mint entries. Probably dozens to a few hundred entries per item,
  most of them one bit.
- **A frozen translation mode**: reads are served from that snapshot and from the end-of-walk
  key-to-id tables, writes are checked against the effect log, and fresh ids are local to the
  item. Any spec whose record hit can then be rebuilt alone, at any time, so nothing has to be
  predicted in advance.
- **Preconditions:** the six counters that reach output (SpecIds, member ids, family numbers,
  type-variable ids, lambda ids, `$ka` names) must become local to the item or be looked up by
  key; and the registry's key mapping must stop being emptied when the graph is assembled.

### Replay

Pop an item; find its translation record by filing key and stored type; validate its read set;
on a hit apply the effect log; on a miss translate as today and record. Replay equals a full
translation only if the read set and the effect log are complete. That is a claim to be tested,
not a property of the construction.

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
| Local-name counters (`_pi`, `_eta`, `_kv`) | run-wide | per definition (part 03 step B2) |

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
| **M0** | Measurement only. (a) Sub-timers: the work loop, each settle pass, merge, naming, prune, each check, signature inference, and separately graph load, id assignment and the pre-mono passes. (b) Time per item. (c) The table of run-wide state: who writes each piece, who reads it, whether order matters; with counts of type-variable ids, taint entries, and reads of an entry another spec wrote (about 30 to 40 lines of instrumentation), and the zero-expected check on taint ownership. (d) Read-set hashing without reuse, and predicted translation-record hits per edit over the edit corpus. (e) Per edit: the dirty units, the specs in them, and the closure of specs whose bodies they copy. This needs the monomorphization-keys dump to write reference lists instead of counts, and logging of inlining, constant-thunk and bytes-fusion copies. (f) Contribution size against node size, per decision. (g) The typed-IR decoder timed on data the size of the mono output. | **Go/no-go:** on a one-function edit and on a new instance of a library generic, the work loop, minus an assumed 25 % of it for replay, minus the measured cost of the keys and read-set hashing, minus the measured translation time of the specs counted in (e), saves at least 8 s. |
| **M1** | Replay prototype in one process: translate and record with ids in stable form (including the taint-key form above), then (i) replay the same program from the records and compare, which tests the effect log; (ii) apply an edit in memory and replay the edited program from the first program's records, which tests the read set. Includes a record form for a re-translated spec, and an assertion that signature inference never mints a qualified member. | Replay cost against the loop (stop if over 25 %). **State equality:** after the loop, the run-wide state from replay equals the state from translation, field by field. Output identical. The order-shuffle switch of part 03. For (ii), perturbation edits, one per read-set component (a taint flip, a new lambda in a recursive set, a new constructor, a kernel-alias change); a program that forces a join; a config change that must miss. |
| **M2** | The signature cache. Optional, and last: after M6 every consulted signature is still inferred on every build, and M6's timers say whether that matters. | Verify mode: re-infer every hit and compare the stable forms. |
| **M3** | **Design, written and reviewed, before any further code.** Start from the research reports under `design_docs/incremental-builds/stable-ids/` (`post-mono-stages-groundwork.md` and its four supporting files, `mono-type-variable-ids-and-taint.md`, `unit-sizes-and-dirty-units.md`) and doc 10 §3 and §4 where still valid. Contents: the combined slice, exactly; the contribution and consulted keys for each of the 13 decisions; the frozen translation mode and its two preconditions; the remaining order-dependent choices; the 16 open items the groundwork report lists; the cost model, time per edit with dirty units included, against the fallback. | An adversarial review against the code. **Route decision:** take the preferred route only if the design is sound for every default-on step, contributions are well under node size, and its modelled time per edit beats the fallback's; otherwise take the fallback. |
| **M4** | **Required: revisit the two identities** (see above), with M3's design in hand. If unifying: change the emitted names once, here. Part 04's cache already exists by then; it is invalidated once through the stamp, and its locality baseline (gate G4) is recorded again. | A written decision in this plan. If names change: part 01's locality counts re-measured, the bootstrap fixed point re-baselined, the order-shuffle switch green. |
| **M5** | Contributions and the combined slice with no reuse: each of the 13 decisions also computed from stored contributions, beside the existing whole-graph step; the frozen translation mode, checked by rebuilding every spec alone. | Every decision from contributions equals the existing step's; every node rebuilt alone equals the node from the walk; on the self-compile, the end-to-end suite and the edit corpus. Contribution size and build cost. |
| **M6** | Reuse: the record store (part 04's store, packed entries), the replay walk, slice records, rebuilding of needed nodes in frozen mode, a verify mode that translates and optimizes everything and compares each record hash, effect log, contribution list, combined slice and fragment. | Part 04's G1 over the edit corpus; verify 0 mismatches; state equality; the order-shuffle switch; poisoning of the record store (truncate, garble, swap). |
| **M7** | **Research stage, design first.** Skip replay for unchanged items by keeping the previous build's state and re-translating only what changed. Open problems: every run-wide table only grows, and all of them would need retraction (doc 04 §3: a warm build without retraction is sound but more widened than a cold one, so not byte-equal); scoping taint changes clean-build output (X7, X7b, doc 10 §3.5); the solver's tie-break on the smallest member id needs stable member keys during the solve (part 03 step B4 leaves this as a design); and one place still lets SpecId order reach output (the constructor-row settle folds in SpecId order with a non-commutative join). | A written design with an argument that the loop's result is a function of the demand set alone, reviewed, before any code. |
| **M8** | **Deferred.** Caching id assignment and the pre-mono passes. Those passes read facts about callees (alias status, declared arity), so a per-module cache is not sound as it stands; it needs the same read-set treatment. | — |

The order is M0, M1, M3 and M4 together (the design fixes the id forms, and the identity
decision is part of it), M5, M6, then M2 if M6's measurements show signature inference matters.

## Fallback route: store the nodes

Taken if M3's route decision goes against the preferred route. It replaces M5 and M6:

- An on-disk codec for mono nodes and types, roughly the size of the typed-IR codec (nothing
  after type checking can be stored today). A translation record holds the node as well; replay
  installs it; every later pass runs unchanged on real nodes, and part 04's slice is computed
  from the real optimized node. None of the input-slice, per-stage or rebuilding problems arise,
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
| New instance of a generic | every spec of the requester's unit and of one bucket of the generic's home | those units |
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
- The order-shuffle switch, from M1 on.
- Perturbation edits, the forced-join program and the config-change test of M1, kept.
- Poisoning of the signature and record stores.
- A per-edit report: items replayed, items rebuilt (with the reason), units regenerated, each
  with the component that changed.

## Risks

| # | Risk | How it is settled |
|---|---|---|
| 1 | The split of the 24.4 s is unknown | M0 |
| 2 | Replay cost. It must re-intern about 76,000 member keys and re-file about 53,000 specs. The 25 % figure has no measurement behind it. | M1 |
| 3 | A read set, effect log, contribution list or combined slice is incomplete: a wrong hit is a silent miscompile | the M0 state table; M1's perturbation tests; twin equality; verify mode; opt-in until green for a release |
| 4 | M3 finds no sound design, or one that costs more per edit than the fallback | the route decision in M3 |
| 5 | Dirty units dominate even at 289 specs per unit, or the body-copy closure is large | M0(e) measures both; the remedy is reuse of individual functions inside a dirty unit |
| 6 | Which specs a body requests is the result of translating it, so no summary can replace the loop's demand discovery | accepted: the effect log records it |
| 7 | M7 may have no sound design that keeps clean equal to incremental | gated on a written design |
