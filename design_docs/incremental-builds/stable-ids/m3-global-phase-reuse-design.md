# Reusing the global phase across builds: the M3 design, in the mark form

Step M3 of `plans/incremental-front-end-05-skip-global-phase.md`. Also contains the M4 decision and the
steps for M5 and M6. Written 2026-12-23 against the working tree of that day, which another agent was
changing (rulings R3 and R4: `groundCallTop` as the default, and the three bug patches). Nothing here is built.

Labels: **[M]** measured, in M0 or in the probes of section 1.6. **[C]** read in the code. **[E]** my estimate.

Terms:

- **Global phase:** everything between the typed graph and code generation: monomorphization, the
  representation passes, the inliner and global optimization.
- **Spec:** one specialization, a global at one type. **Filing key:** the global and canonical type a spec
  was created under. It holds no run-wide number.
- **Item end:** the moment a spec's translation is finished, before the settle passes.
- **State file:** what one build leaves for the next: one record per live spec, and the results of the
  whole-program decisions.
- **Dirty spec:** a spec whose emitted code may differ from the last build's.
- **Needed spec:** a spec whose node this build must have: every spec of every unit that holds a dirty
  spec, plus the specs whose bodies those copy.

## 0. Summary

1. A build keeps **one state file per entry point**. A warm build compares about 18,000 fact hashes, not
   56,599 records, marks from the roots over stored edges, and translates only what is new or invalid.
2. **M0's read set is incomplete in four places.** Two were reproduced on small programs: a spec had an
   unchanged key and an unchanged read set, and a different result. Section 1.2 fixes all four and
   replaces "list what translation reads" with "log what it reads" wherever the reads depend on the key.
3. **Route: rebuild only the needed specs, taking their item-end nodes from a node store.** Any spec
   missing from the store is translated again. The plan's two routes become two stages of one build-up.
   Decoding every node comes first and skips the loop early. Decoding only needed nodes comes after M5.
4. **There is no combined slice.** Each decision's results are stored and compared with the last build's.
   A changed result makes the specs that consulted it dirty. A unit with no dirty spec keeps its key.
5. **M4: keep the two identities.** No emitted name changes.
6. **The strongest gate:** a clean and an incremental build must write byte-identical state files.
7. The first step that skips any work is **step 4** (code generation). The first that skips part of the
   global phase is **step 7** (the work loop).

| One-function edit, sum of the measured parts | Seconds |
|---|---|
| Today | 48.8 |
| After step 4 | about 40 |
| After step 7 | about 24 |
| After step 15 | about 10 |

All figures are for optimized mode. The parts were measured in different runs and add up to about 4 s more
than the 44 to 45 s wall time. Compare the rows with each other, not with a stopwatch.

## 1. The record

### 1.1 Id forms

| Thing | Form inside the state file | Form when compared between builds |
|---|---|---|
| Spec | index into the file's spec table | filing key hash (`MonoKeys.specKey`, 104 bits) |
| Member | index into the member table | member key hash (`MonoKeys.memberKey`) |
| Member's content | its `MemberKey`, with nested specs, members, families and types as table indices | the same hash |
| Source lambda | (holder name, ordinal), from `FreeLocals.lambdaHolders` | the same |
| Closure in an item-end node | (filing key, pre-order ordinal in that node) | the same |
| Closure in a final node | (owning final spec, ordinal in `Traverse.foldExpr` order), the pair its emitted name is made of | the same |
| Type | index into a table of hash-consed types | `MonoKeys.keyTypeHash` for keys, `exactType` for contents |
| Type variable in a node | (item, ordinal of first occurrence), with its class `number` or none | the same |
| Type variable, arrow and lambda ids in a definition | never stored | ordinal of first occurrence in the definition's joint hash (1.2, F1) |
| Global, constructor, kernel, type name | string table index | the string |

104 bits are enough: a million ids give a collision chance near 10⁻²⁰. The writer still checks that no two
entries of one table share a hash, and abandons the state file if they do. Unit keys and fragments keep
part 04's 128-bit hash.

**Importing an id.** A type of the state file is brought into a run by looking each part up by its key.
Specs go through `registry.mapping`, members through `internMemberKey`, and lambdas through the inverse
of `lambdaHolders`. `LoopCheck.importType` already does this for check 2. Two rules follow:

- `registry.mapping` must not be emptied in `assembleRawGraph`, prune or `clearLssTables`.
- A member may name a lambda that no longer exists (`holder#3`, where the holder now has two lambdas).
  Its import fails, and every record that mentions the member is dropped as invalid. Such a record is
  unreachable. A live spec can only get that member from its own key, from its own body, or from a
  callee's signature. The last two change with the holder, and the first repeats the argument for the
  spec's demander. Verify mode checks that the mark never arrives at a dropped record.

### 1.2 The read set

The read set is split by what the reads depend on.

- **Static facts** depend only on the definition. They are hashed once per definition: 14,921 rows.
- **Logged facts** depend on the key too. The translation logs each one as it reads it, including reads
  that find nothing.

A log is sound because translation is deterministic. If every logged read returns what it returned
before, the same path is taken and the same reads are made. This needs every such read to go through a
logging accessor, and none to happen inside a computation memoized across items.

| Fact | Content | Kind | In M0's inventory? |
|---|---|---|---|
| **F1** `body g` | One hash over the node, `g`'s own annotation, and the annotation of every global the body references. All use **one numbering** of variable, arrow and lambda ids. A variable's static class is written at its first occurrence. | static | partly: gaps 2 and 4 |
| **F2** `iface h` | For each referenced global `h`: node kind, declared arity, kernel-alias target, and whether it has a constructor or a body, following links to the end. Also "no such node". | static | yes; the own global is included |
| **F3** `sig h` | The lambda-set signature of `g` and of each `h`, with members by key | static | yes |
| **F4** `karity k` | For each kernel the body references: the arity its aliases declare, or "no alias", or "aliases disagree" | static | **no: gap 1** |
| **F5** `union T` | The declaration of each custom type looked up through `Analysis.lookupUnion`, including "not found" | logged | yes, but far too coarse |
| **F6** `target h` | For each global that a *member* named and `devirtDirectTarget` consulted: its annotation, F2 and F3 | logged | **no: gap 3** |
| **F7** `karity k` by member | F4 for a kernel reached through `DevirtKernel` | logged | **no: gap 1 again** |
| **F8** entry module | `env.currentModule`, the home of every anonymous lambda | per state file | implied |
| **F9** compiler and configuration | static kernel tables, limits, LSS settings | stamp | yes |

An accessor spec reads only its key. A global with no node gives `MonoExtern`, covered by F2's "no such node".

**The gaps**

1. **`Env.kernelAliasArities`.** `kernelCallAtDeclaredArity` (Translate, about line 3087) asks how many
   arguments a kernel takes. The answer comes from alias definitions anywhere in the program, which the
   body does not name. [C] Not reproduced, because it needs an edited kernel package.
2. **`Env.superStatic`.** The body hash writes a type variable as an ordinal and leaves out whether it is
   a `number`. An edit of a local annotation from `List b` to `List number` changes the translation and no
   hash. [M]
3. **A member's global.** In `apply f n = let h = f n in h 3`, the key says that `f` is `foo`. Translation
   then reads `foo`'s annotation to decide whether to call it directly, but nothing in `apply` or its
   recorded read set names `foo`. [M] In the probe the new translation demands a spec the old one did not.
   Reuse would therefore have dropped a live edge, not just kept slower code.
4. **Ids shared between a body and an annotation.** Within a module, variables and arrows that the type
   checker unified share one id across definitions (`AssignMVarIds`). `demandUnifyVar` loads the own
   annotation through the item's shared memo, and `applyCalleeAt` does the same for the annotations of a
   recursive group. Hashing the body and the annotations separately loses which ids they share. [C] Not
   reproduced. The joint numbering in F1 covers it.

**Logging F5 needs a signature change.** `lookupUnion` has six call sites in Translate. Four are in pure
helpers (`replaceCustomSlot`, `replaceUnboxSlot`, `customSlot`, `unboxSlot`) that have no state to log into.
They, `navigateType`, `refineRootInstance` and `refinedSlotRoot` must also return the type names they looked
up, on the failing paths too, and their callers log them.

To keep F1 cheap, an annotation's own hash and id set are computed once. A reference re-walks the
annotation only when its id set meets the body's.

**F5 is logged for precision as well.** M0's declaration hash made 1,554 of e5's 1,557 invalid records
invalid for nothing [M]. Logging only the types actually looked up should remove most of them.

**One consequence for locality.** An unquantified annotation is not copied per use, so a use can merge two
of its arrows. In a probe, changing `foo`'s annotation changed the body hash of `apply` in the same module,
because `main` passes `foo` to `apply` [M]. This is sound, since the hash sees the merge. It means a
definition can be invalid because of a caller in its own module.

### 1.3 Demand edges

One edge per spec that the finished node still references, taken from the demand log (`enqueueSpec`,
`seedSpec`, `callMemo` hits), before merging. One kind is enough (R1). An edge carries one bit: the caller
marked the callee as a flexible constructor spec (`markFlexCtorSpec`).

**Discarded demands are not stored, and stop being translated.** Today a demand made by a discarded
translation still gets its spec translated, and the spec is dropped later: 12 such specs on the
self-compile [M]. Step 2 schedules a spec only when a *finished* node references it. Clean and incremental
builds then translate the same set, and a dead spec can no longer add a port or trip a limit.

### 1.4 Contributions

From the item-end node and the registry row, for the tables R3 covers: **419,756 facts [M]**.

| Fact | Content | Table it feeds |
|---|---|---|
| members, member facts | member keys in the row and node; kind and origin | member kinds, origins, blocked members |
| lambda homes | member, parameter count, cells of the body type by path | settle 4 |
| constructor row and cells | only for a `Ctor` or `Box` spec | settles 1 and 2 |
| flexible-constructor marks | on the edge | settle 2 |
| tied members | member | `muTied` |
| port | key, direction, payload type | ports |

From later stages. R3 does not cover these, and their number is unknown:

| Stage | Facts |
|---|---|
| Item end, before erasure | every `MCustom` layout mentioned; kernel-visible roots; "is an alias of kernel k"; representation meets as (type, type, root or interior); the types of `Dynamic` witnesses |
| After representation | call edges; candidate facts (inlinable, cost, exact-only, arity, alias target, loopifiable); body hash |
| Final node | references; one instance row per closure (member, layout key, capture layout, parameter count, fingerprint in stable form, top-level or not); forwarder row; list-callback row; shape facts (kind, root arity, stage arities, computed-constant or not) |
| Code-generation rows | constant-data candidates (content hash, size, type); struct-return tail summary; parameter-split candidates and sites; hashed-spine seeds; thunk admission and alias target; list-template row; types registered |

`AbiCloning.instanceFingerprint` writes SpecIds and closure numbers today. In the stored form it must write
symbols and the closure form of 1.1.

### 1.5 What else a record holds

- Filing type, completed type, settled type, symbol, merge representative, unit.
- F1 to F4 through its definition's index, plus its logged facts as indices into the fact table.
- **Consulted keys** per decision (section 2.3).
- The offset of its item-end node in the node file (section 3).

Merging picks the representative whose filing type renders least as text. The rule stays, so no output
changes. The text is computed only for classes of two or more specs that hold a changed row; there are 942
merged specs in all [M].

### 1.6 The probes

Sources, scripts and dumps are in `/tmp/stable-ids/m3-design/probe/`. They were run with
`p05-m0/bin/eco-r3h`, `test.loopCheck` 15 and `groundCallTop` on. `cmp.py A B` lists the specs whose key
and read set are equal in both programs while the record hash differs.

| Pair | Edit | Result |
|---|---|---|
| `na`, `nb` | local annotation `List number` to `List b` | `Main.f`: same key, same read set, different record (gap 2) |
| `la`, `lb` | `foo : Int -> Int -> Int` to `foo : Int -> c` | `Lib.apply`: same key, same read set, different record and one more reference (gap 3) |
| `ga`, `gb` | `foo : (Int -> Int) -> Int -> Int` to `foo : a -> a` | the body hash of the untouched `apply` changes (the locality note above) |

M0 found no wrong hits because none of its six edits has either shape.

### 1.7 On disk

```
eco-stuff/<ver>[/<builddir>]/mlir-cache/<stamp>/
  key/  frag/  man/            part 04, unchanged
  state/<entryHash>.ecus       the state file
  state/<entryHash>.<h>.ecun   the node file; h is its content hash
```

**State records do not go into part 04's per-entry store.** The mark needs every edge and the index needs
every fact, so a build reads all of it anyway. One file means one read, one checksum and one atomic
replace, and no garbage collection of records. Only the previous build's state is kept, so switching
branches costs one larger rebuild. Unchanged fragments are still found by key in part 04's store.

The state file, in order:

1. **Header:** magic, format version, stamp, entry point, roots, the node file's hash, section lengths.
2. **Tables:** strings, types, members, families.
3. **Facts:** (kind, name, value hash), sorted by kind and name.
4. **Definitions:** (name, F1 to F4 as fact indices, range of specs). Specs are sorted by (global, filing
   key hash), so each definition's specs are contiguous.
5. **Specs:** the record of 1.5, fixed-width columns first.
6. **Edges**, then **contributions**, as flat integer arrays with one offset per spec.
7. **Reverse index** for logged facts and consulted keys: key to specs.
8. **Decision results:** one sorted table per decision (section 2.3).
9. **Units:** (unit id, unit key, fragment hash, members, registered type keys, kernel declarations).
10. **Trailer:** 128-bit hash of everything before it.

Every section is sorted by content, and no count, time or run-wide number is written. The file is
therefore a function of the program, the compiler and the configuration. Size: 8 to 12 MB [E], from
5.5 million characters of facts as text, 113,912 edges and 79,663 members [M].

**Validation.** Header, stamp, entry point, lengths, trailer hash and the node file's hash are checked
before use. The decoder is total and range-checks every index.

**Poisoning.** Any failure means "no state": the build runs clean, says so under `--stats`, and replaces
the file. A damaged state is never repaired or partly used. A missing or damaged node file alone is not a
failure, because nodes can be translated again.

**Writing.** Only after the whole build succeeded, including the bundle. The node file first, then the
state file, each to a temporary name and renamed. If two builds race, the last one wins and its two files
agree, since the state names its node file by hash. A node file no state names is removed by C6's sweep
after its grace period.

**Garbage collection.** C6 deletes `<stamp>` directories by age. Fragments named by a live state file are
marked, as those named by manifests are.

## 2. The warm build

### 2.1 Steps

1. **Front end as today:** load the graph, assign ids, run the pre-mono passes. 4.6 s [M]; part 05 does not reduce it.
2. **Decide whether the state may be used** (section 6). Load and check it: about 0.5 s [E], from the typed
   graph's 10.2 MB in 0.55 s [M].
3. **Compute this build's facts.** F1, F2 and F4 for every definition; F5 for every union in the fact table
   and every logged F6 and F7 name. About 1.0 s [E], of which the body walk is 0.6 s [M].
4. **Signatures (F3).** Until step 9 every signature is inferred: 2.1 s [M]. After it, only definitions whose
   F1, F2 or F4 changed, then callers for as long as a signature changes.
5. **Compare facts, not records.** Walk the sorted fact table against the new values. A changed static fact
   invalidates its definition's range of specs. A changed logged fact invalidates its list in the reverse
   index. About 18,000 comparisons, a few milliseconds [E]. No record is visited.
6. **File the stored specs.** Give every stored spec a SpecId and fill `registry.mapping`. About 0.2 s [E].
   Output does not depend on SpecIds (MONO_039).
7. **Mark and translate in one walk.** Start from the roots. At a valid spec, follow its stored edges. At an
   invalid or new one, translate it, record it, and follow its new edges. An invalid record that nothing
   reaches is never translated. The mark takes about 0.05 s [E]; M0's whole edge check took 0.17 s [M].
8. **Drop unmarked records.** This needs no reference counts, so dead cycles go too.
9. **Update the item-end tables.** Subtract the contributions of dropped and replaced records, and add those
   of new ones. A table that cannot subtract (a union of sets) is refolded for the touched keys.
10. **Run the decisions in the five groups of 2.3.** After each group, compare results with the stored ones,
    mark consulting specs dirty, and rebuild those up to that group.
11. **Plan units.** A unit is dirty if its member list changed or it holds a dirty spec. Rebuild the
    remaining needed specs.
12. **Generate the dirty units.** Compute part 04's slice from the real nodes and look the unit key up. A hit
    is still a reuse. Clean units keep their key and fragment hash.
13. **Regenerate the descriptor pool and the link unit** from the units' registered type keys and kernel lists.
14. **Write** the bundle, then the node file, then the state file.

A record that was translated again and came out equal does not make its spec dirty.

### 2.2 Why the groups finish in one pass

A decision in group *k* reads contributions made at stages before *k*, and those depend only on results of
earlier groups. The dirty set only grows as the groups run. A spec that becomes dirty in group *k* had equal
inputs before *k*, so its earlier contributions stand. It is rebuilt from item end through every stage up to
*k*, and only its later contributions are replaced. Nothing goes backwards.

### 2.3 The decisions

After M-1 the old "taint close" is local to a node, and liveness runs before the settles, as the mark of
2.1. Three whole-program results were missing from the plan's list of 13: the **unit plan**, the
**descriptor pool**, and a **second set of recursion groups**, which code generation computes on the final
graph to decide which bodies bytes fusion may copy (`buildBodyLookup`). They are 14 to 16 below.

"Whole" means recomputed from all contributions. That is the first version for every decision except where
"per key" is stated. Times are for the self-compile.

| # | Decision | Contributions | Results, and who consults them | Redo | Cost |
|---|---|---|---|---|---|
| **Group 1** | | | | | |
| 1 | Settles, five passes | rows, constructor cells and marks, lambda homes; F2 of each global named by a member in a row | settled row per spec; consulted by the spec and, through 3, its referrers | per constructor and per row naming a changed member; first version whole | 1.12 s whole [M]; under 0.1 s per key [E] |
| 2 | Merge | (global, settled type) per spec | representative per class; consulted by the class and its referrers | per class | 0.42 s whole [M]; about 0 per key [E] |
| 3 | Symbols, clash ranks | settled type | symbol per spec; consulted by the spec and its referrers | per changed row and its clash group | 1.0 s whole [M]; about 0 per key [E] |
| **Group 2** | | | | | |
| 4 | Constructor shapes | custom layouts mentioned, ports, flags | shape list per layout; consulted by every spec that mentions it | per layout first or last mentioned, or with a changed declaration | 0.1 s [E] |
| 5 | Representation: kernel visibility, meets, erasure, nullable, tagged, visibility after erasure | kernel roots, meets, layouts, kernel-alias status | per layout **as mentioned before erasure**: its erased form, and that form's nullable word, tagged form and visibility; per constructor spec: erased | whole over **distinct** facts: the erasure fixpoint is not local | 0.3 to 1.0 s [E]; today 2.2 s with the rewrite [M] |
| **Group 3** | | | | | |
| 6 | Inliner recursion groups | call edges after representation | recursive or not per spec; consulted with the candidate facts and body hash of each callee looked at | whole (SCC over about 114,000 edges) | 0.15 s [E] |
| 7 | Liveness after inlining | references of the final node | live or not | whole mark | 0.05 s [E] |
| **Group 4** | | | | | |
| 8 | AbiCloning | instance row per closure, forwarders, list callbacks, specs by global | per member: representative closure, layouts, agreement, fingerprint verdict; per kernel layout: forwarder; per origin global: matching spec | per member touched | 0.1 s [E] |
| 9 | Member arities | parameter count per instance | arity per member | per member | with 8 |
| **Group 5** | | | | | |
| 10 | Constant-data sharing | candidates | per content hash: hoisted or not, symbol (least referring symbol, then ordinal) | whole; 256 results [M] | under 0.05 s [E] |
| 11 | Struct return | tail summary, let-sites | promoted layout per spec; consulted by the spec and its callers | whole fixpoint | with 12: 0.2 s [E] |
| 12 | Parameter split | candidates and sites: callee, position, argument shape | promoted plan per spec; consulted likewise | whole, the same 5-pass cap | |
| 13 | Constant thunks; hashed spines | admission, alias target; seeds, template | row per spec; consulted by referrers | whole over candidates | under 0.05 s [E] |
| 14 | Unit plan | home and symbol of each final spec | unit per spec, buckets per module | whole; a changed bucket count makes that module's units new | 0.05 s [E] |
| 15 | Descriptor pool | type keys each unit registers | descriptors | whole, as today | 0.1 s [E] |
| 16 | Recursion groups of the final graph | references of the final node, whether the body is copyable | per spec: body available to fusion or not; consulted by log | whole (SCC) | 0.15 s [E] |

**Constructor-row fold.** Settle 2 folds a constructor's rows in the order of their rendered text, and the
fold is not commutative. A touched constructor is therefore always refolded whole, never adjusted.

**Parameter split.** `psplitSiteHit` tests a site against the current promotions, so a site fact must be
symbolic: "argument *i* is constructor *C*", "is parameter *j* of the caller", or "is the result of callee
*D*". The solver evaluates it each pass. If M5 finds a site this cannot describe, the caller is recorded as
opaque for that callee, and it is always needed and rebuilt.

**Consulted keys.** They are recorded in two ways:

- **By mention** for layout-keyed results: a spec consults every layout its item-end node mentions, and
  every layout mentioned by the specs it inlines. The list is taken **before erasure**. Otherwise a wrapper
  that stops being erasable would be invisible in the erased node. The result stored for such a layout
  must cover its erased form as well: a spec that mentions only `Maybe W` reads the nullable choice made
  for `Maybe Rec`, a layout that appears in no pre-erasure list.
- **By log** for spec-keyed, member-keyed and hash-keyed results. The rewriting pass reads through a
  `Facts` accessor that logs the key, including reads that find nothing. The inliner logs each callee it
  looks at, with "facts" or "body" for how much it read.

A layout's result hash is the same digest as `Slices.layoutHash`, so this part is never finer than part 04.
`Dynamic` witness checks look deeper than one layout, so they are re-run for every witness type on each build.

**Facts about callees that are not decisions.** `KnownCtorCase`, call staging, the `_caf` split, list
templates, bytes fusion and every call's code read a callee's kind, constructor name, arities, signature
or body. They use the same accessor and log.
A copied body is consulted by its hash. The specs it comes from are added to the needed set only when the
copier is needed.

### 2.4 How passes run on part of a graph

A graph holds nodes for needed specs and `Nothing` for the rest. Each pass is split in two:

- `decide : Contributions -> Results`, which never sees a node;
- `rewrite : Facts -> Node -> ( Node, Log )`, which sees one node, and reads others only through `Facts`.

`Facts` answers from this build's nodes or from stored rows, and the pass cannot tell which. A clean build
uses the same two functions. There is no second implementation to drift, and only M5's twins compare old
with new.

## 3. Route decision

**Decision: build only the needed nodes, and take them from a store of item-end nodes, decoding only those.
A spec without a stored node is translated again.** This is the preferred route's shape with the
fallback's store as the source of nodes.

### 3.1 The two preconditions of rebuilding

After M-1 and R1 to R3 there is no special frozen mode to build. Translating a valid spec again is an
ordinary translation whose demands are all already filed. Check 2 did this for every spec under five work
orders, 286,035 times, with no difference [M]. The preconditions:

- **Counters.** `rootLamOf`, `firstMint` and `$ka` names are per item, and inliner variables are per node [C].
  Fresh type variables and closure numbers are run-wide but reach nothing emitted. Item-end nodes store
  them as ordinals.
- **Registry.** `registry.mapping` must be kept (1.1).

### 3.2 Cost model

Sums of parts, seconds. The common part is the front end (4.6), fact hashing (1.0), state load, filing and
mark (0.8), dirty code generation and the bundle (0.5), and writing the state (0.4): 7.3. Signatures are
cached in all columns.

| | Decode all nodes, passes as today | Rebuild by translation | Decode needed nodes |
|---|---|---|---|
| **One-function body edit** (e1: 2 records invalid, 4 new, 245 specs in dirty units, 399 with copies [M]) | | | |
| nodes | 3 (2 to 5) [E] | 0.2 | under 0.05 |
| settles to checks, representation, inliner, global optimization | 9.2 [M] | 0 | 0 |
| tables and slices | 2.5 [M] | 0 | 0 |
| decisions, and passes over the needed nodes | 0 | 2.5 | 2.5 |
| **total** | **about 22** | **about 10** | **about 10** |
| **New instance of a library generic** (e4: 1 invalid, 5 new, 645 specs, 683 with copies [M]) | | | |
| **total** | **about 22** | **about 10.3** | **about 10** |
| **New constructor on a widely used type** (at least 5,040 records and 137 units; 10,000 to 20,000 needed specs [E]) | | | |
| translating invalid records | 2.3 | 2.3 | 2.3 |
| nodes of the other needed specs | 3 | 2 to 6 | 0.3 to 1 |
| passes, decisions | 11.7 | 3.5 | 3.5 |
| extra code generation | 2 | 2 | 2 |
| **total** | **about 26** | **about 17 to 21** | **about 15 to 16** |

How the figures were made:

- Translation is 0.42 ms per spec [M]. The post-mono passes are 0.06 ms per spec (groundwork, section 5).
- Decoding is estimated from the typed graph's 10.2 MB in 0.55 s [M] and 25 to 40 bytes for each of
  1,145,430 expressions: 30 to 45 MB. **It has not been measured, and step 6 measures it first.**
- 2.5 s for the decisions is the sum of section 2.3's table with the group-1 decisions per key, about 1 s of
  refolding, and a margin. It is the least certain number here. Rebuilding would lose to decoding everything
  only if this part took over 14 s.

### 3.3 Why this and not the others

- **Decoding everything** keeps 12 s of passes over nodes that did not change, on every edit.
- **Translation alone** costs little for small edits but several seconds for wide ones. It also gives no
  earlier milestone: nothing is skipped until all 16 decisions work from contributions.
- **The store** costs a codec (one to two sessions), 30 to 45 MB of disk, and an estimated 2 s on a clean
  build. In return, the loop can be skipped at step 7 with every later pass unchanged. That gain stands even
  if M5 stalls.

If the coordinator prefers not to build a codec, drop steps 6 and 7. Nothing else changes, but the first
skip in the global phase then moves to step 15.

### 3.4 Giving part 04 all the nodes of a dirty unit

Part 04 regenerates whole units, so a dirty unit needs every one of its specs' final nodes.

- The unit's members come from decision 14.
- The merge representative's node is used for a merge class. The other members still contribute to the
  settles, which run before the merge. A `_caf` spec comes from its owner, and a
  hoisted constant from any spec that holds its content hash.
- Specs whose bodies are copied (inlined callees, thunks, fused `Bytes` functions, template helpers) are
  needed only to the stage they are copied at.
- `needed` is closed under these rules, following the logs. Rebuilding a spec that is not dirty must
  reproduce its stored contributions; verify mode checks this.

M0's largest unit has 262 specs. Its ordinary edits need 24 to 734 nodes [M].

## 4. M4: the two identities

**Decision: keep two, for specs and for lambdas. No emitted name changes.**

- **Specs:** the filing key is the identity inside the state file. The emitted symbol stays the hash of the
  settled type. Decision 3 maps one to the other, per changed row.
- **Lambdas:** item-end closures are (filing key, item-end ordinal). Emitted names stay (owner's symbol,
  ordinal in the final body). A record names a closure of another spec only in AbiCloning's results, whose
  rows are taken from final nodes.

**For unifying** (the groundwork recommended it):

- Settling could no longer change a symbol, so it could not reach a referrer's text.
- A lambda's name would not move when an earlier closure is added to its owner's final body.
- Summaries were thought to need a third id for inlined copies anyway, so unifying would cost only the
  rename.

**Against, and why it wins:**

- **The gain has not shown up.** Ordinary edits changed 0 settled rows (X7c), and M0's dirty units, 1 to 5
  per edit [M], already include every effect of today's names.
- **The third id is not needed here.** AbiCloning runs after inlining and after the `_caf` split. Two
  default-on passes after it move expressions: hash-only CSE and constant-data hoisting. Neither ever takes
  an expression that holds a closure [C]. So an instance row can use the final owner and ordinal, the same
  pair the emitted name uses. Step 13 checks that the ordinals at AbiCloning equal the emitted ones.
- **Unifying needs new machinery:** a copy path for each inlined closure, tags for closures that passes add,
  and longer symbols.
- **It would rename everything once:** all 55,645 named specs and 40,592 lambda symbols. That means new
  locality counts for part 01, a new bootstrap baseline, a new G4 baseline, and changes to NAME_001.
- **Neither choice fixes the sibling shift** (N9): adding a lambda early in a definition still renumbers
  later ones, in member keys as well.

**Cost of keeping two:** when a row settles differently, its referrers are dirty (4 to 129 rows on the
stress edits), and a changed closure ordinal dirties the callers that name the closure. Both are found as
changed results, so they cost time and never correctness. **Reopen the decision** if step 15's per-edit
report shows more than 10 % of dirty units caused only by a changed symbol or closure ordinal.

There is no one-off invalidation from names. The new state format changes no fragment key.

## 5. Clean equals incremental

### 5.1 The argument

1. A spec's item-end result is a function of its filing key and the facts it reads.
2. Facts are complete and compared by value. So a valid record equals what translation would give now.
3. The live set is what the roots reach over edges, and edges are part of the result. So both builds have
   the same live set, whatever order they worked in.
4. Every table after the loop is a function of the live records' contributions, so both have equal tables.
5. Each decision is a function of its table. Each rewrite is a function of a node and the results it reads.
6. By induction over the groups, a spec that is not dirty has the final node it had before.
7. A unit with equal members, none dirty, has equal inputs to code generation, hence an equal fragment.

### 5.2 Assumptions

| | Assumption | Standing |
|---|---|---|
| A1 | Translation depends only on key and program | gate: loop-check 2; order-shuffle. Needs `groundCallTop` on (R3) |
| A2 | The read set is complete | **open.** Four gaps found so far. Gate from step 1: the trace check and the perturbation edits |
| A3 | Marking over stored edges gives the live set | gate: loop-check 1 |
| A4 | Tables are unions of contributions and can be taken back | gate: loop-check 4 for R3's tables; **open** for the rest until steps 10 to 14 |
| A5 | Output does not depend on SpecIds, member ids or closure numbers | gate: order-shuffle, all seeds |
| A6 | No rewrite reads another spec's node except through `Facts` | by construction after 2.4: `rewrite` is not given the graph |
| A7 | Ids name the same thing in both builds, or a change shows | argument (1.1), gate: verify. A lambda's name can come to mean another lambda. Its member key is then unchanged, but its arity, layouts and fingerprint are results and are compared |
| A8 | Memos across items hide no logged read | gate: the accessor crashes under `loopCheck` if called inside one |
| A9 | Fixpoints with caps give the same result from contributions | gate: twins of steps 11 and 14 |
| A10 | Hashes do not collide | argument, plus the writer's check |

### 5.3 Verify mode

The configuration field `state.verify`, one of the fields section 6 exempts. The incremental build and a
clean build run as two processes, one after the other, because a self-compile already needs about 8 GB. The
clean one writes its state, nodes and fragments to a separate directory. Then these are compared:

- the live set, and every record: key, facts, edges, contributions, node;
- every decision's results;
- the final node of every needed spec, and the stored final-stage contributions of every other one;
- unit keys and fragments;
- **the state file's bytes.**

The last contains nearly all the others and is the check to trust. It fails on drift that no output shows
yet. The other comparisons exist to say where.

An **in-memory edit test** covers M1's part (ii): load program A's state, compile A's edited twin against it,
and verify.

### 5.4 When a build fails

- **Whether a build fails can depend on order today.** `polymorphicRecursionFailure` follows each spec's
  first creator (`specParent`) and looks for three specs of one global whose types strictly grow. Another
  creator gives another chain.
- **An incremental build that fails** for any reason after step 2 of 2.1 discards the state and compiles
  clean. Only the clean build's result is reported. The old state file stays, since it still describes the
  last success.
- **Could an incremental build succeed where a clean one fails?** Yes, in three ways, each excluded:
  - *Recursion chain:* the creators differ. For each global with a new spec, if its live specs include a
    growing chain of three types ending at or passing through the new one, walk stored edges backwards. If
    the chain's specs also reach one another in that order, compile clean. This is independent of order. It
    covers every chain a clean build could follow, because after step 2 a spec's creator always has an edge
    to it. Before step 2 a discarded demand could be a creator, so step 2 is required for this.
  - *Breadth and type size:* breadth is counted over all live specs, stored and new, when the mark reaches
    them. Type size depends only on the key. Any excess compiles clean.
  - *Checks on nodes* (`DynamicTypes`, port types, stage arity, layout): a stored record passed them. They
    read layouts, so a changed layout makes the spec dirty and it is checked again. Port, flags and witness
    checks are re-run every time.
- The state is written only after a complete success, so it never describes a program that failed.

## 6. When the state is not used

**Off unless known to be safe.** The state is used only when every configuration field has the value it has
in the build mode's defaults (`Config.default` or `Config.devDefaults`), apart from a list of fields known
not to affect the global phase (output paths, `--stats`).
A new field therefore turns reuse off until someone adds it to that list.

`check-config-hash-coverage.py` is extended to `Compiler/Monomorphize`, `Compiler/MonoOpt`,
`Compiler/PreMono` and `Compiler/Pipeline`. It fails if any field read there is neither in `Config.hash` nor
on the list with a reason.

| Reuse is off when | Why |
|---|---|
| the host is JavaScript or the JVM | `executableHash` is empty, so no stamp |
| `names.stable`, `names.typeDescs` or `names.bundle` is off | part 04 is off |
| `lss.maxSpecsPerGlobal > 0` | past the budget, specs join and are translated again (MONO_040) |
| any `test` field is set (shuffle, inject, loopCheck, permutePicks and the rest) | each changes order, state or output |
| `lss.report`, `lss.arrowCensus`, `lss.qCensus`, `inline.report`, any census | they read run-wide counts; `ctorFieldUnion` reads every constructor row |
| `mono.validate`, `repr.validate` | they check whole graphs |
| a pass that is off by default is on: general CSE, `CafDedupe`, full hoisting, borrow, arity raising, the pre-mono inliner | no contributions are designed for it |
| any dump is requested | it needs every node |
| monomorphization uses the `subst` engine | it has no records |
| LSS differs from the mode's default | a combination no gate runs |

**Development mode is the mode users edit in, and it is a different case.** `devDefaults` uses the same
solver with LSS off, and turns off fusion, struct return, parameter splitting and constant hoisting [C].

- The record is simpler: no members, signatures, lambda homes, constructor cells or cloning rows. F3, F6 and
  F7 are empty. Decisions 1 and 10 to 12 have nothing to decide, and 8 has little.
- **No gate has covered it.** loop-check and order-shuffle compile with `--optimize`, and all of M0's
  times and counts are for optimized mode. Assumptions A1, A3 and A4 are therefore open for it.
- So steps 1, 5, 7, 10 and 15 run their gates in both modes, starting with loop-check in development mode in
  step 1. Step 5 also measures a development-mode self-compile, because the savings there are unknown.
- The two modes have different stamps, so they never share a state. Reuse is switched on per mode.

## 7. Steps

Each is sized for one agent session, except where noted. Every step also passes the Elm tests, `full`,
order-shuffle and loop-check, and leaves the default output byte-identical unless it says otherwise.

**Prerequisites:** ruling R3 (`groundCallTop` the default) and R4 (the bug patches) have landed. Bug 1's
`connectRefSignature` reads the signature and arity of a referenced global; F2 and F3 cover both.

| Step | Builds | Check |
|---|---|---|
| **1. Read set** | Facts F1 to F7. Joint body hash with classes. Logging accessors for unions, member targets and member kernels. `loopCheck` 16: every environment read is logged with its name and must be in the record. | The probes of 1.6 become tests and must show a changed read set. One perturbation edit per fact, including an edited kernel alias. The six M0 edits: 0 wrong hits, and e5's misses counted again. loop-check in development mode for the first time. |
| **2. Schedule from finished nodes** | A spec is translated only when a finished node references it. Limits counted at that point. | loop-check: following all scheduled demands reaches exactly the live set. Output identical, or each difference explained by a dead port. |
| **3. C4, the store** | Directories, atomic writer, checksums, `FORMAT`. Off-unless-safe switch and coverage script (section 6). | Poisoning: truncate, garble, swap, wrong stamp. Two concurrent builds. |
| **4. C5, fragment reuse** | Part 04's reuse with verify. Key records list registered types and kernel declarations. | Part 04's G1 over the edit corpus; verify 0 mismatches. **First skipped work: code generation, about 48.8 to 40 s.** |
| **5. State file** | Writer, total reader, canonical order, reverse index. No reuse: it is read back and compared. A dry run predicts invalid and new specs for each edit. | Same bytes under every shuffle seed. Round trip equal. Predictions equal what a clean build shows. Load, write and size measured, in both modes. |
| **6. Node codec** (up to two sessions) | Item-end nodes to bytes and back, with import. **Measure first** on a tenth of the nodes: stop and skip to step 8 if all nodes would take over 8 s. | Every node of the corpus and the self-compile equal after a round trip through another run's ids. |
| **7. Warm loop** | Steps 2 to 9 of section 2.1, every node decoded, later passes unchanged. Fallback to clean. Verify mode. | Verify on the edit corpus and the in-memory edits: 0 mismatches, equal state bytes. Failure tests: polymorphic recursion introduced by an edit, breadth limit. **First skip in the global phase: about 40 to 24 s.** |
| **8. C6, manifests and collection** | Manifests, sweep, state and node files marked. | Build three programs in turn, sweep, rebuild: nothing live is lost. |
| **9. Signature cache** (M2, moved up) | Signatures and their facts in the state. Per recursive group. | Verify infers all and compares. About 24 to 22 s. |
| **10. Split passes, group 1 and constructor shapes** | `Facts`, `decide` and `rewrite` for decisions 1 to 4. | Twins: results from contributions equal today's, on the corpus, the self-compile and every edit. Taking records out and back restores the tables. |
| **11. Representation** | Decision 5. | The same twins. Also: a wrapper that stops being erasable, a type first seen by a kernel. Fact counts and solve time measured. |
| **12. Inliner** | Decisions 6 and 7, candidate facts, read log. | Twins; a callee crossing the cost limit; a cycle created and broken. |
| **13. Global optimization** | Decisions 8 to 10, stable fingerprints, staging facts. | Twins; closure ordinals at AbiCloning equal the emitted ones; a second instance that breaks agreement. |
| **14. Code-generation rows** (possibly two sessions) | Decisions 11 to 16, symbolic split sites, copied-body log. | Twins, with the caps; every unit's members and types equal. |
| **15. Needed nodes only** | Section 2.1 in full; per-edit report naming the cause of each dirty unit. | Verify on all edits; every rebuilt node equals the clean build's. **About 22 to 10 s.** |
| **16. C7 and default on** | Bootstrap integration; reuse on by default, per mode, once that mode's gates have passed. | Bootstrap fixed points with a cold and a warm state. All of the plan's gates. |

**Which plan step each belongs to:** M5 is steps 1, 2, 5 and 10 to 14. M6 is 3, 4, 6 to 9, 15 and 16.

**Decision points.** After step 5, load plus write must stay under 1.5 s. After step 11, the measured fact
count and solve time replace the estimates in 3.2; if all decisions together would exceed 8 s, stop at step 9's state
and report. After step 15, revisit M4 if its condition is met.

**Speed-ups to expect at step 7**, as sums of parts: e1 to e4 and e6 about 24 s, e5 about 24 to 25 s. If
F5's logging does not reduce e5's 1,557 invalid records, that adds 0.7 s.

## 8. Why this might be wrong

1. **The read set may still be incomplete.** M0's inventory was made carefully and gated, and still missed
   four reads. All four are reads through something other than the body's own names: a table indexed by
   kernel, a side table indexed by variable, a member, and sharing of ids. A fifth would be a silent
   miscompile.
   *Exposed early by* step 1. Its trace check compares actual environment reads with recorded facts for
   every spec of the self-compile. It cannot see a dependence that is not an environment read, such as
   gap 4. For those there are only the perturbation edits and verify mode.

2. **The decisions may not be cheap, or not expressible, from contributions.** R3 counted 419,756 facts for
   the easy tables. Representation meets exist at every value-flow boundary and closure fingerprints at
   every closure, and neither has been counted. Parameter-split sites depend on the solution being computed.
   If the facts approach the nodes in size, steps 10 to 15 gain little over step 9.
   *Exposed early by* a count, taken in step 5 and before any pass is split: distinct meets, layouts per
   spec, instance rows, and call sites with candidate callees, on the self-compile. Over 3 million facts, or
   over 25 MB, means stopping after step 9.

3. **Consulted keys may be under-recorded after the loop.** The induction in 5.1 rests on every rewrite
   reading other specs only through `Facts`. The passes were written with the whole graph in hand. A helper
   that keeps a table built from all nodes would escape the log and leave a stale unit.
   *Exposed early by* running each split pass, from step 10 on, on a graph where every node outside the
   needed set is `Nothing`, for 200 random needed sets, and comparing the needed nodes with the full run. A
   hidden read then gives a different node or a crash at once, long before reuse is switched on.

Lesser doubts: decoding speed (step 6 measures it first), state files on slow disks, and an
arrow-sharing effect (1.2) that could make edits in a large module invalidate more siblings than M0's six
edits suggest.

## 9. What the second pass changed

The first draft was checked again against the code, looking for a read outside the read set, a decision
with an input that is not a contribution, and an id that is not stable.

**Read set**

- **F5 named four readers, and there are more.** `lookupUnion` has six call sites in Translate, four of
  them in pure helpers that cannot log. F5 is now defined at `lookupUnion`, and the needed signature change
  is stated.
- **F6 holds the target's signature as well as its annotation.** The bug 1 patch, being applied while this
  was written, makes a reference read the signature of its global, and a devirtualized call becomes such a
  reference.
- Every read of an `Env` field in the solver was listed again. The remaining ones are static (limits, test
  fields), report-only (the stamp counts, `ctorFieldUnion`), or functions of the body (`lambdaFreeLocals`,
  `lambdaHolders`).
- The three memos shared between items (`schemeMono`, `callMemo`, `aliasMemo`) contain no logged read today.

**Decisions**

- **Layouts that exist only after erasure were consulted by nobody.** Decision 5's result is now stored per
  layout as mentioned, and covers the erased form. The first draft would have reused a stale unit when
  `Maybe Rec` changed its nullable form under a spec that mentions `Maybe W`.
- **The final graph's recursion groups** were missing. They are decision 16.
- **Callee signatures and constructor names** were added to the facts read about callees.
- `CsePurity.analyze` looks like another whole-program input. Hash-only CSE does not use it. Data-only
  hoisting asks it only about constructors, which are always safe. So neither needs a contribution, but both
  need one if general CSE or full hoisting is switched on; section 6 turns reuse off then.

**Ids and failures**

- **The M4 argument overlooked hash-only CSE**, which is on by default and moves expressions. It takes no
  closure, so the decision stands, now for the right reason.
- **The recursion check's fallback was only valid after step 2.** Before it, a discarded demand can be a
  spec's creator without leaving an edge. The dependency is now stated.
- **Development mode was wrongly excluded.** The first draft turned reuse off whenever LSS was off, which is
  how development mode runs. Section 6 now treats it as a second mode with its own gates.
- The kernel-forwarder choice, which older notes call a least-SpecId pick, is already by least symbol, and
  the constructor-shape representative is widened. Neither depends on order.

**Not checked:** development mode beyond its defaults; the parameter-split and hashed-spine passes beyond
their entry points; and whether every inliner decision about a callee goes through one lookup. Steps 12 and 14 start with that.
