---
status: not-started
updated: 2026-12-21
---

# Part 04: the MLIR fragment cache

Part of `incremental-front-end-00-master.md`. Research:
`design_docs/incremental-builds/stable-ids/frontend-cache-research.md` §0 to §8 (unit, slice,
layout, assembly, reproducibility, gates; file and line references are there).

Requires: part 01 including its names dump (N8, for gate G4), with `names.stable` on; part 02
with `names.typeDescs` on by default (T11); part 03 steps B1 to B6 (B1 is the order-shuffle switch; B4's solver tie-break is not needed here);
part 03 steps B8a to B8c before step C1 here.

## Goal

The front end stops writing one whole-program `.mlir` file. It writes per-unit MLIR fragments
into a cache and assembles the output from them. A unit whose inputs did not change is not
regenerated. A clean build and an incremental build produce byte-identical output.

This part places the reuse check just before code generation, so the global phase
(monomorphization and the optimizer) still runs on every build. It delivers the fragment store,
the bundle, the loader, the reproducibility rules and the gates. Part 05 then moves the check
earlier, so the same fragments stand for the whole global phase.

## What is written to the cache

| Thing | What it is | Addressed by |
|---|---|---|
| Fragment | one eco bytecode module for one unit, with its own string, type and attribute tables. It parses on its own but does not verify on its own: calls into other fragments have no local declaration. Verification happens once, after the merge. | hash of its bytes |
| Key record | small: the fragment hash, the symbols the unit defines and references, the type keys it registers, the kernel declarations and effect managers it uses, and each spec's slice hash | the unit key |
| Manifest | per entry point: the stamp and the sorted list of (unit id, unit key, fragment hash) of the last few builds | entry-point hash |

```
eco-stuff/<ver>[/<builddir>]/mlir-cache/
  FORMAT                               cache format version
  <stamp>/                             one directory per compiler build and config
    key/<xx>/<unitKey>.ecuk
    frag/<xx>/<fragHash>.mlirbc
    man/<entryHash>.ecum
```

This is the action cache and content store of the master plan's design: a key record is an
action-cache entry (unit key to fragment hash), `frag/` is the content store. Part 05's spec
records go in the same store as further entry kinds; there are about 53,000 of them, so step C4
gives the store packed entries (many records per file) as well as one-file entries. Only the
front end reads this store; the back end reads the bundle.

A hit needs only the key record to decide; the fragment's bytes are still copied into the bundle,
so every build reads and writes about 18 MB whatever the hit rate.

Every cache file identifies itself: a key record stores its own unit key and stamp, a fragment's
name is the hash of its bytes, and both are checked on read. A record that fails the check, or a
fragment missing when the bundle is written, makes its unit a miss and it is regenerated.

## The unit

A unit is decided by a pure function of stable symbols and the program, never of cache history.

| Entity | Unit |
|---|---|
| Spec of a project module | its home module, split into `k` hash buckets by symbol, `k = nextPow2(ceil(specs in the module / 256))`. Measured on the self-compile (`unit-sizes-and-dirty-units.md`): 594 units, at most 289 specs each. A rule based on source definitions was tried first and gave units of up to 5,525 specs (`List`), with 61.6 % of all specs in units over 500. The cost of the spec-count rule: a module that crosses a power of two is regenerated once. In simulation, adding up to 5 specs to any module crossed no boundary; adding 10 crossed 3 modules. |
| Spec of a package module | a hash bucket of its home module, by the same rule |
| Accessors, and specs whose home is a synthetic module (step C1 lists them from the code; hoists have their own row) | one pool of `p` units, unit = `StableHash(symbol) mod p`, `p` a constant of the cache format |
| Lambdas, tail and lazy functions, `_caf` specs, struct-return and parameter-split workers, the CAF slot | the unit of the owning spec (the stable names already encode it) |
| Hoisted constants | one hashed pool of hoist units, by symbol. Their home today is the synthetic module `eco/hoisted`, and after part 03 step B5 they have no single owner. |
| A lambda queued by another spec's code generation (bytes fusion) | every unit that queues it; deduplicated at merge. The copies are generated under different contexts, so their equality must be shown, not assumed: step C2 compares them on the whole self-compile, and if they can differ the lambda gets a pool unit of its own instead. |
| Type descriptor, kernel declaration | every unit that uses it; deduplicated at merge |
| The entry function `@main`, the port registration function and the descriptors they register | the **link unit**, regenerated every build. Port, effect-manager and entry-spec nodes are ordinary specs and go to their home units. |

- **Size:** 594 units on the self-compile (measured from a dump), about 30 KB each (estimate). Per-unit
  tables add an unknown amount to the 17.9 MB; step C2 measures it.
- **Rejected:** one fragment per function (about 70,000 files, roughly twice the bytes, slow to
  merge); units aligned with JIT units (those are cut after the back end's whole-program passes);
  rebuilding today's single file from a per-function store (needs an op codec and re-encodes
  everything every build).
- **Kernel declarations need care.** They are private stubs with bodies, one per kernel function
  used. Today a stub's `gc_leaf` fact is the OR of all its registrations in the program, and a
  program-wide check rejects conflicting kernel ABIs over the single accumulator. With per-unit
  accumulators, copies can disagree. So the front end keeps a program-wide kernel table, built
  before code generation from the nodes, runs the ABI check on it, and every unit emits its
  stubs from that table. Each unit's slice includes the table rows it uses.
- **The duplicate-lambda check (MONO_019)** also runs over one program-wide accumulator today:
  two different lambdas must not get one name. With per-unit accumulators it moves to the
  front end's duplicate check in step C2: each key record lists a hash per emitted top-level op,
  and before the bundle is written every symbol emitted by more than one unit must have equal
  hashes. This is also the check for re-queued lambdas and descriptors.

## The output: a bundle

One output file, so `--output=<file>` and the test harnesses keep working:

```
"ECOB" version nUnits
per unit: id, offset, length, fragment hash        (sorted by unit id; link unit last)
the fragments' bytes, back to back
```

Every reader of front-end output takes exactly one module today, and nothing merges modules.
The readers are more than the main tools: `ecoc`, `eco-boot` (which also checks the file
extension), the native driver including its in-memory path used by `eco make`, the JIT loader
behind `eco run`, `eco-jvmc`, and the test and checking tools (`EcoRunner`, `ecogen`,
`eco-native-lower-check`, `MaxVerify`, `mlir-equivalence`). Step C2 lists and converts each.

Add one shared C++ helper, `eco::loadProgramModule` (the name `eco::jit::loadProgram` is taken):
1. A plain `.mlir` or bytecode file goes through today's path unchanged.
2. For a bundle: parse each fragment with verification off, and splice the top-level ops into
   one module in bundle order.
3. A duplicate symbol is allowed only for descriptors, kernel declarations and re-queued lambdas
   whose copies are equal; keep the first, otherwise fail. The front end has already checked this
   before writing the bundle, so a failure here means a corrupt or mixed bundle.
4. Verify the merged module once. Everything after the loader is unchanged.

`--text-mlir` stays one text file, written from the same canonical order, with no cache. When
compilation fails, no bundle and no key records are written; fragments already stored are
harmless, since they are addressed by content.

## The reuse check: slices

The check sits in `GenerateMlir/Backend` right after the whole-program code-generation tables
are built. For each spec, a **slice hash** over everything its code generation can read:

| # | Component |
|---|---|
| 1 | A fingerprint of the spec's optimized node: every field code generation reads, with SpecIds and lambda ids written as stable symbols, and without source positions except those that reach generated code (part 01 step N7). The optimizer's whole-program decisions (clone stamps, inlined copies, hoists) are already written into the node, so this covers them. |
| 2 | Its own identity: symbol, unit, whether it is the entry `main` |
| 3 | Its own rows in the code-generation tables: struct-return, parameter-split, hashed worker, the nullary-spec table (which variant: constant thunk, null word, null cons, constant constructor, and its payload), constructor, list template |
| 4 | The same rows, and the symbol and signature, for every spec it references |
| 5 | A fingerprint of every body that code generation copies into it, transitively: bytes-fusion bodies, and the bodies of constant thunks, which are emitted at each reference to a nullary spec, through alias chains |
| 5b | The kernel-table rows it uses; the names of its lambdas (a lambda's name depends on its owner's final body) |
| 6 | For every type layout it touches: constructor shapes, erasure, nullable, tagged, and the descriptor content |
| 7 | The stamp: compiler build id, `Config.hash`, mode, target, cache format |

- **The stamp must be completed first.** `Config.hash` does not cover every setting that code
  generation reads: the staging report setting adds attributes to output and has no token. Step
  C3 adds the missing tokens and a test that fails when a config field read under `GenerateMlir`
  is absent from the hash. The compiler has no build id of its own today (only the JIT cache in
  C++ has one). Step C3 adds one: a hash of the compiler executable that is running, computed
  once per process. A hash of the compiler's sources would be unsound: a fix in the runtime or
  in the bytecode encoder changes the binary without changing those sources, and old fragments
  would be reused. The JS host has no executable to hash, so the cache is off there.
- **The cache is off** when stable names or descriptors are off, and when the constructor census
  is on: the census numbers every constructor in the program by position and writes those ids
  into the output, so one new constructor anywhere would make every unit stale.

- **Unit key** = hash of (stamp, unit id, the sorted list of (symbol, slice hash)).
- **The slice hash is an action key, not a content hash.** It is a hash of the inputs to one
  spec's code generation. Two different slices that generate the same code only cost a missed
  reuse. The content hash in this part is the **fragment hash**, a hash of generated bytes. It
  is in the bundle index for the front end's use; the back end recomputes it from the bytes
  and keys on that (part 06). Slice hashes
  are not written into the bundle: they carry the stamp, so they would change the output with
  every compiler build, and they do not exist when the cache is off.
- **Static, not recorded.** About 180 sites in code generation read the context through pure
  functions, so recording actual reads would mean threading state through all of them. The slice
  is computed by one fold per node. The verify mode finds gaps on the inputs it is run on; it
  does not prove the slice complete.
- **Hash:** a new kernel function over bytes with a 128-bit hash, fed by a one-way encoder of the
  node. The existing `FNV.hash` and `Hash.hashed` stop after 256 items and 16 levels, so they
  would collide on large nodes and cause stale reuse. `StableHash` is complete but works one
  character at a time and is likely too slow to run on every node of every build.
- **Granularity:** a dirty unit is regenerated whole (about 27 ms on average, if the phase's time were spread evenly). Reusing individual
  functions inside a unit would need an op codec.

## Reproducibility: clean equals incremental

A fragment must be a pure function of its unit's slices, and the bundle a pure function of the
fragments. What is positional or stateful today, and the fix:

| # | Today | Fix |
|---|---|---|
| P1 | Nodes are emitted in SpecId order | group by unit, sort units by id, sort within a unit by symbol |
| P2 | Lifted lambdas and tail functions are emitted in the trailer, after all nodes, in queue order | emit them with their owner's unit, sorted by symbol |
| P3 | Accumulators carry across all nodes: kernel declarations, registered types, effect managers, pending lambdas, op and SSA counters | reset per unit (in step C2, with fragments: resetting inside one module would emit duplicate symbols) |
| P4 | A lambda's SSA numbering continues from the previous function | drop the carry-over (part 03 step B2). This affects text output only; bytecode does not carry SSA names. |
| P5 | One positional type table | descriptors only (`names.typeDescs` required) |
| P6 | Ports in discovery order; effect managers in set order | sort; both live in the link unit |
| P7 | Bucket counts and unit ids | pure functions of the program |
| P8 | Duplicate resolution at merge | order-free: duplicates must be equal |
| P9 | Bundle header | sorted, no timestamps or paths |

The cache is off on the JS host. The bundle contains no cache key or stamp, so cache-on,
cache-off and JS-hosted builds of the same program produce the same bundle.

## Steps

Each step builds and is testable on its own.

| Step | Content | Checked by |
|---|---|---|
| **C0** | Sub-timers in the MLIR phase: table building (struct-return, parameter-split, constant thunks, lambda naming separately), node generation, lambda processing, trailer, encoding, module assembly, write. One `--stats` line each. | One cold and one warm self-compile on an unloaded machine (the master plan's timing rule). Tells how much of the 9.3 s is per-node work that a cache can skip. **Go/no-go for the rest.** |
| **C1** | The unit function (buckets by `StableHash` of the symbol; the 128-bit hash only arrives in C3), and canonical order, still one module: P1, P2, P4, P6, and the program-wide kernel table. A lambda found under two owners (the `lambdaDupOwners` census count) becomes a hard error: its name would come from a second spec's body, which no slice covers. Requires part 02 step T11 and part 03 steps B8a to B8c. | Shuffle test (G3); bootstrap fixed point, re-baselined once; `full`, `full-jvm` |
| **C2** | Fragments and the bundle: per-unit accumulators (P3), fresh encoder tables per unit, one module per unit, the link unit, the front end's duplicate check, the bundle writer, the loader in every reader listed above (and `eco-jit-link-bench`). Register the loader's file read in the JIT cache's list of read sites (`test/scripts/check-run-cache-env.py`, invariant JITC_002), or that lint fails. The merged module must not contain `eco.type_table`. | Loader equivalence (G7); bootstrap; `full`, `full-jvm`. Measure: bundle bytes against single-file bytes; the duplication factor of descriptors and declarations; whether re-queued lambda copies are equal; back-end parse and merge time. |
| **C3** | Fingerprints and slices, **no reuse yet**: the stamp completion and build id, the hash kernel with its JS twin, the node encoder, the static slice, unit keys, a `slices.dump`. Copy the X1, X12 and X13 edits into `test/incremental/edits/` as patches against the current tree, refreshed when they stop applying: this is the **edit corpus** that G1, G2 and G4 use. | Cost against node generation (go/no-go: at most 15 %). Slice perturbation (G8). The dump over the edit corpus gives regenerated units per edit and the reason for each. |
| **C4** | The store: one content store and one action cache under `mlir-cache/`, with a written format: an entry header with kind, key, sizes and checksums; self-identifying entries; one-file entries for fragments and packed entries for small records; its own atomic writer (write beside the target, then rename). Entry kinds are open-ended: unit key records and fragments now, spec records in part 05. No reuse yet: this step writes and reads back. | Round-trip tests; G5 poisoning on the store alone; cold-build write cost (the existing atomic writer syncs every file, and a cold build writes about 1,000: batch or skip the sync for cache files if it shows) |
| **C5** | Reuse: lookup, skip generation on a hit, the verify mode, the cache setting (opt-in) | G1, G2, G5, G9. Warm one-edit MLIR-phase time against C0. |
| **C6** | Manifests, garbage collection (mark and sweep from the last three manifests, with an age grace period), a size cap, stamp cleanup, cache counters in `--stats`. A hit refreshes its fragment's modification time, so the sweep cannot delete a fragment a build has just decided to use. Builds into one directory are already serialised by the build-directory lock. | A sweep test over several builds |
| **C7** | The existing fixed-point stages run with the fragment cache off (with it on, a later stage could reuse an earlier stage's fragments and the fixed point would compare a bundle with itself). The bootstrap gains a separate incremental step: build, apply a fixed source edit, rebuild warm, and compare with a cold build of the edited tree. A fuzzed edit replay as a local gate. | G6 |
| **C8** | Hand-off to the back end: moved to part 06. Keying JIT units from front-end hashes was planned here, but a review showed it cannot stand alone: unit modules are cut after the back end's whole lowering, which stamps facts and creates functions the front end has no hash for; the JIT cache's invariants define a unit's key as a digest of the module actually lowered; and the digest work it would save is small where it has been measured (0.19 s summed over threads of a 2.62 s warm run of the JIT plan's benchmark program). | — |

**Garbage collection and deletes.** The sweep deletes cache files by exact path from a computed
list, one at a time. It never deletes directories recursively.

## Gates

| Gate | Procedure | Passes when |
|---|---|---|
| G1 warm equals cold | For each edit of the X1, X12 and X13 edit sets, and for chains of edits: build the base with a warm cache, apply the edit, build again; separately build the edited tree with an empty cache | Bundles are byte-identical, and so are the executables lowered from them |
| G2 verify mode | Inside the G1 edit replays (on a cold build or an unchanged rebuild it cannot fail): regenerate every unit including hits and compare with the cached fragment | 0 mismatches. A mismatch names the unit, the spec and the first differing op: a missing slice component. |
| G3 shuffle | A test-build switch permutes SpecId assignment and the lambda queue order | The bundle is identical |
| G4 locality | `slices.dump` rows (unit, symbol, slice hash, unit key, hit or miss), diffed across an edit | Every regenerated unit is explained by a changed component. The count per edit is recorded as a baseline at C3 and may not grow; the X13 model's 0 to 14 used different units and is only a reference. |
| G5 poisoning | Truncate or garble random cache files, and swap well-formed files for each other | Treated as misses; G1 still holds |
| G6 bootstrap | The native fixed point compares bundles; the incremental step of C7 | Equal |
| G7 loader equivalence | With the cache off, lower the bundle and a single-file build of the same program in the same canonical order | The merged module prints the same text after sorting top-level ops by symbol, and the executables behave the same on the end-to-end suite |
| G8 slice perturbation | For sampled units, change inputs that are outside the unit's slice (other nodes, other table rows, node order) and regenerate | The fragment's bytes are identical. This tests purity directly, where G2 only tests the edits in the corpus. |
| G9 one key, one fragment | Whenever a unit is generated and its key is already in the store | The fragment hash matches the stored one; otherwise fail the build |

G1 runs its two builds with different shuffle seeds, so nondeterminism that happens to be equal
in two same-order builds still shows.

A slice gap can only be found on an input that exercises it. G8 and G2 lower that risk; they do
not remove it. That is why the cache stays opt-in for a release (D8).

## Expected result

- A no-change rebuild's MLIR phase falls to table building plus slicing plus the bundle write.
- A one-function edit regenerates 1 to a handful of units.
- Estimated one-edit time to the bundle: about 33 to 35 s, against about 41 s. This assumes most
  of the MLIR phase is per-node work; it is a guess until C0 measures the split, and the real
  saving can only be smaller. The large remaining cost, monomorphization, is part 05.

## Risks and open decisions

| # | Decision or risk | Recommendation |
|---|---|---|
| D1 | Output format | Bundle plus shared loader |
| D2 | Unit placement | Home module plus hash buckets. Requester ownership would need specs duplicated per requester (+19.5 % code in X2); grouping does not change code, so it can be revisited without renaming anything. |
| D3 | Slice exactness | Static over-approximation plus verify mode; record reads only if verify keeps finding gaps |
| D4 | Hash | New 128-bit kernel hash with a JS twin |
| D5 | Fingerprinting eats the saving | Measure at C0 and C3; stop if over 15 % of node generation |
| D6 | Descriptor duplication across units | Measure at C2; if large, move descriptors to hashed pool units, which needs a type codec |
| D7 | Bucket size | 256 specs per bucket (see the unit table). 128 halves dirty-unit size again at 845 units, but back-end cost per unit is unmeasured beyond about 330 units; revisit at C2. |
| D8 | Default | Opt-in until G1 to G9 have been green for a release; off for `--no-cache`, `--text-mlir` and the JS host |
| R1 | The canonical order changes back-end partitioning and JIT unit digests once | Expected; one re-baseline. Do part 03 step B8 first so the back end no longer depends on module order. |
| R2 | A stale cache across compiler rebuilds that do not bump the version | The stamp uses a build id embedded at build time, not the executable's path or mtime |
| R3 | The loader's structural-equality check on duplicate function definitions is slow or too strict | Compare fragment-level hashes of the duplicated op recorded in the key record instead; measure at C2 |
