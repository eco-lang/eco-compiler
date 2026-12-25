---
status: partial
updated: 2026-12-24
remaining: "C7 (bootstrap integration, and the decision to turn the cache on by default). C0 to C6 are done (2026-12-24, uncommitted, snapshots p04-c1 to p04-c5 and p05-s8); the cache is off by default (names.unitCache); G8 slice perturbation is not run"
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
| **C0** (**done 2026-12-22**, see "C0 and C1 as built") | Sub-timers in the MLIR phase: table building (struct-return, parameter-split, constant thunks, lambda naming separately), node generation, lambda processing, trailer, encoding, module assembly, write. One `--stats` line each. | One cold and one warm self-compile on an unloaded machine (the master plan's timing rule). Tells how much of the 9.3 s is per-node work that a cache can skip. **Go/no-go for the rest.** |
| **C1** (**done 2026-12-22** except the kernel table, deferred to C2; see "C0 and C1 as built") | The unit function (buckets by `StableHash` of the symbol; the 128-bit hash only arrives in C3), and canonical order, still one module: P1, P2, P4, P6, and the program-wide kernel table. A lambda found under two owners (the `lambdaDupOwners` census count) becomes a hard error: its name would come from a second spec's body, which no slice covers. Requires part 02 step T11 and part 03 steps B8a to B8c. | Shuffle test (G3); bootstrap fixed point, re-baselined once; `full`, `full-jvm` |
| **C2** (**done 2026-12-22**, see "C2 and C3 as built"; descriptors in a pool, not per unit) | Fragments and the bundle: per-unit accumulators (P3), fresh encoder tables per unit, one module per unit, the link unit, the front end's duplicate check, the bundle writer, the loader in every reader listed above (and `eco-jit-link-bench`). Register the loader's file read in the JIT cache's list of read sites (`test/scripts/check-run-cache-env.py`, invariant JITC_002), or that lint fails. The merged module must not contain `eco.type_table`. | Loader equivalence (G7); bootstrap; `full`, `full-jvm`. Measure: bundle bytes against single-file bytes; the duplication factor of descriptors and declarations; whether re-queued lambda copies are equal; back-end parse and merge time. |
| **C3** (**done 2026-12-22** except G8, see "C2 and C3 as built"; slice cost over the 15 % threshold) | Fingerprints and slices, **no reuse yet**: the stamp completion and build id, the hash kernel with its JS twin, the node encoder, the static slice, unit keys, a `slices.dump`. Copy the X1, X12 and X13 edits into `test/incremental/edits/` as patches against the current tree, refreshed when they stop applying: this is the **edit corpus** that G1, G2 and G4 use. | Cost against node generation (go/no-go: at most 15 %). Slice perturbation (G8). The dump over the edit corpus gives regenerated units per edit and the reason for each. |
| **C4** (**done 2026-12-23**, see "C4 and C5 as built") | The store: one content store and one action cache under `mlir-cache/`, with a written format: an entry header with kind, key, sizes and checksums; self-identifying entries; one-file entries for fragments and packed entries for small records; its own atomic writer (write beside the target, then rename). Entry kinds are open-ended: unit key records and fragments now, spec records in part 05. No reuse yet: this step writes and reads back. | Round-trip tests; G5 poisoning on the store alone; cold-build write cost (the existing atomic writer syncs every file, and a cold build writes about 1,000: batch or skip the sync for cache files if it shows) |
| **C5** (**done 2026-12-23**, off by default, see "C4 and C5 as built") | Reuse: lookup, skip generation on a hit, the verify mode, the cache setting (opt-in) | G1, G2, G5, G9. Warm one-edit MLIR-phase time against C0. |
| **C6** (**done 2026-12-24** as step S8 of part 05, see "C6 as built") | Manifests, garbage collection (mark and sweep from the last three manifests, with an age grace period), a size cap, stamp cleanup, cache counters in `--stats`. A hit refreshes its fragment's modification time, so the sweep cannot delete a fragment a build has just decided to use. Builds into one directory are already serialised by the build-directory lock. | A sweep test over several builds |
| **C7** | The existing fixed-point stages run with the fragment cache off (with it on, a later stage could reuse an earlier stage's fragments and the fixed point would compare a bundle with itself). The bootstrap gains a separate incremental step: build, apply a fixed source edit, rebuild warm, and compare with a cold build of the edited tree. A fuzzed edit replay as a local gate. | G6 |
| **C8** | Hand-off to the back end: moved to part 06. Keying JIT units from front-end hashes was planned here, but a review showed it cannot stand alone: unit modules are cut after the back end's whole lowering, which stamps facts and creates functions the front end has no hash for; the JIT cache's invariants define a unit's key as a digest of the module actually lowered; and the digest work it would save is small where it has been measured (0.19 s summed over threads of a 2.62 s warm run of the JIT plan's benchmark program). | — |

### C0 and C1 as built (2026-12-22)

**C0, timers.** `FEStats` gained phases for the formerly untimed 3.8 s (`typed graph load`,
`id assignment`, `pre-mono passes`, `post-opt census`), detail lines under a phase
(`recordDetails`), and a `not in a phase` line. The MLIR phase reports one line per table
(symbol checks, signatures, constructors, struct-return, parameter-split, constant thunks, hashed
workers, inline bodies, lambda naming, list templates and census), the unit plan, node generation,
lambda processing, unit sorting, trailer generation, encoding, module assembly and write
(`Backend.buildContextTimed`, `streamUnits`, `finishBytecode`). Self-compile of proj-base, single
runs, machine load 2.3 (cold) and 1.6 (warm):

| Step | cold | warm |
|---|---|---|
| typed graph load / id assignment / pre-mono passes / post-opt census | 0.10 / 3.3 / 0.34 / 0.08 s | 0.53 / 3.3 / 0.31 / 0.08 s |
| not in a phase | 40 ms | 32 ms |
| MLIR codegen, of which | 9.1 s | 8.9 s |
| . all tables plus unit plan and context | 0.59 s (parameter-split 0.23) | 0.58 s |
| . node generation | 1.3 s | 1.3 s |
| . lambda processing | 0.36 s | 0.35 s |
| . unit sorting / trailer generation | 0.02 / 0.16 s | 0.01 / 0.16 s |
| . **encoding** (bytecode, per unit) | **6.0 s** | **5.9 s** |
| . module assembly / write | 0.60 / 0.02 s | 0.57 / 0.01 s |

So the 3.8 s is almost all id assignment (`Steps.prepareRoot`, 3.3 s). Of the MLIR phase, the
work a fragment cache can skip per unit (node and lambda generation and their encoding) is about
7.6 s of 9.1 s; tables are 0.6 s and module assembly 0.6 s. **Go.** The estimate in "Expected
result" assumed most of the phase was node generation; it is in fact the bytecode encoding
(two thirds of the phase), which a stored fragment skips as well. Whether per-unit encoder tables
(C2) make encoding cheaper or dearer is C2's measurement.

**C1, units and canonical order.** `Compiler.GenerateMlir.Units` is the unit function and the
plan: a spec goes to bucket `StableHash(symbol) mod k` of its home module (`<author>/<project>:
<Module>`), `k = bucketCount n` (least power of two with `k * 256 >= n`, `n` the module's specs
with a node, GO CAFs not counted); record accessors and kernel-package homes to the synthetic pool
(`syntheticPoolUnits = 2`), `eco/hoisted` to the hoist pool (`hoistPoolUnits = 4`); a GO CAF
`X_caf_$_H` to its owner `X_$_H`'s unit. `Backend.streamUnits` generates and emits unit by unit in
`UnitId` order: each unit's specs in symbol order, then the lambdas they queued
(`Lambdas.processLambdasAfter`, which carries the program-wide set of generated lambdas so a lambda
another unit queues again is checked equal and not emitted twice), the unit's ops sorted by
`sym_name`; then a `shared` unit (kernel declarations by symbol, then the type descriptors in key
order), and the `link` unit (`@main` and the port registration) last. The function-local context
fields are reset between units. Text and bytecode share the one generator. `names.unitsDump`
(file-only, no hash token) writes `module <home> <k>` rows and one `unit symbol source owner` row
per top-level op. `--stats` prints a `UNITS` line. A closure under two different owners now
crashes code generation (`Backend.lambdaNamingOf`, `StableNames.LambdaNaming.crossOwners`, census
`lambdaCrossOwners`; NAME_001 amended); a closure found twice in one owner is still only counted.
`UnitsTest` covers the rule. The order-shuffle comparison gained a `C1:order` class: the ops two
seeds share must now be in the same order (G3).

Measured on the self-compile of proj-base: **533 units** (plan: 594), **42,137 specs** with a node,
specs per unit median 37, p90 197, p99 246, **max 262** (plan: 289); top-level ops per unit median
75, p90 256, max 611; `foreignLambdas=0` (no lambda generated outside its owner's unit),
`requeuedLambdas=0`. The plan's 594 and 289 came from the monomorphization dump (54,206 specs,
before pruning, merging and inlining); the final graph has fewer specs, hence fewer units. 22 home
modules have more than one bucket (List 64, Dict and Bytes.Decode 16, Lexer.Primitives, Kv, Maybe
and Result 8). On the current compiler source (snapshot `p04-base`) it is 539 units.

Output change: the text output of the self-compile has the same 71,134 top-level ops with the same
text as before C1 (eco-b6, `order-shuffle-compare.py`: 0 differences but `C1:order`), so only the
order changed. The bytecode shrank from 17,855,947 to 17,780,386 bytes (the encoder's tables are
filled in another order). New reference: `/tmp/stable-ids/impl/c0-c1/ref/sid-c1.mlir` (text
`sid-c1-text.mlir`, unit dump `sid-c1-units.txt`).

Predicted dirty units (units holding an added, removed or changed op) under the names-locality
fixtures, `p04-base` source, 539 units; no module crossed a bucket boundary:

| Fixture | changed ops | dirty units | specs / ops in them |
|---|---|---|---|
| e1 new function with lambda | 2 changed, 4 added | 2 (Prune#0, Array#1) | 258 / 362 |
| e2 sibling lambda | 6 changed, 4 added | 2 (Prune#0, Array#2) | 226 / 313 |
| e3 body edit | 1 changed | 1 (Prune#0) | 10 / 34 |
| e4 new generic instance | 1 changed, 5 added | 5 (Prune#0, List#1, #3, #41, #50) | 624 / 741 |
| e5 new constructor | 5 changed, 1 added | 3 (Config#0, Terminal.Make#0, shared) | 139 / 11,074 |
| e6 lambda before sibling | 3 changed, 9 added, 6 removed | 3 (Prune#0, Array#1, Array#2) | 472 / 636 |

This is a lower bound for C3's slices (it sees changed output, not changed inputs). e5's `shared`
unit is the new type descriptor, which C2 moves into the units that use it. Script:
`/tmp/stable-ids/impl/c0-c1/scripts/dirty_units.py`, log `/tmp/stable-ids/logs/c0-c1-dirty-units.txt`.

Timing (proj-base, `--stats`, single runs): before (eco-b6) 1:09.58 cold at load 4.6, 0:43.54 warm
at load 4.1; after (eco-c1) 1:00.44 cold at load 2.3, 0:40.30 warm at load 1.6. The before runs were
under more load, so the difference is not a saving. Peak RSS 6.97 / 5.77 GB before, 7.55 / 5.69 GB
after (cold / warm).

**Deviations and plan corrections.**
- **The program-wide kernel table is not built before code generation (deferred to C2).** In C1
  there is still one module and one accumulator, which already is program-wide, so nothing
  changes. Building the table from the nodes would mean predicting every kernel registration code
  generation makes (11 sites in `Ops`, `Functions` and `Expr`, many of them synthesised calls that
  are not in the nodes). Suggested for C2 instead: make a stub's `gc_leaf` a function of its symbol
  (`KernelFacts`) so per-unit copies agree, and let C2's duplicate check (equal hashes for every
  symbol emitted by more than one unit) be the program-wide ABI check.
- The hard error is on closures under two **different** owners (`crossOwners`), not on every
  `lambdaDupOwners` count: a closure twice in one owner is named from that owner's own body, which
  its slice covers.
- Kernel declarations and type descriptors sit in one `shared` unit before the link unit until C2
  gives each using unit its copy.
- Pool sizes: 61 accessors in the synthetic pool (29 + 32 ops), 256 hoists in the hoist pool (512
  ops with their CAF globals, 112 to 142 per unit).
- The plan's "594 units, at most 289" are mono-level counts; the final graph gives 533 and 262.
- Not run: `full-jvm` and the bootstrap re-baseline the C1 row lists (the brief excluded them).

**Gates (snapshot `p04-c1`; `p04-c0` is the same tree, C0 and C1 were not split), 2026-12-22:**
- `elm-tests`: 23,320 + 918 passed, 0 failed (`UnitsTest` new).
- `full`: 3,974 run, 3,972 passed, 2 failed: `JitHot/TierFactsImportCopies`
  (`test/codegen/fast_dispatch_pap_prefix.mlir: unit 0: an owned definition differs between the
  tiers beyond the solo stamp`) and `JitLink/lazyDataSlices` (`1 slices`, expects at least 3). Both
  are C++ JIT tests on a checked-in or hand-built module that no front-end change reaches; they test
  what part 03 B8 changed (name-ordered unit modules, hash-bucket data slices), whose own `full` run
  was stopped before reaching them. Left for part 03's owner; not investigated here.
- `order-shuffle` (native `eco-c1`, seeds 1, 2 and 3, self-compile included, nothing tolerated,
  with the new `C1:order` check): PASS, 0 differences over 1,935 programs (148 skipped); the
  self-compile's 72,930 ops are byte-identical across the four seeds (G3 holds for one module).

### C2 and C3 as built (2026-12-22)

C2 and C3 were built in one pass (snapshot `p04-c2` has C2 and the first cut of C3; `p04-c3` is
the finished state; base `p04-c2-base` = `p04-b8fix`). Numbers are from the self-compile of the
current compiler source, optimized mode, single runs.

**C2, fragments and the bundle. The bundle is the default output now** (not deferred to C5):
`names.bundle`, on in `Config.default`, token `bndl=1`, in effect only with descriptors
(`Config.bundleOn`); `{ "names": { "bundle": false } }` writes the single module as at C1. The
reasons: every reader takes bundles, the merged module equals the single one (G7), and loading
costs the same. So the bootstrap stages now compare bundles.
- **Writer** `Compiler.GenerateMlir.Bundle`: `"ECOB"`, u32 version 1, u32 unit count, per unit
  (kind, bucket, name, u64 offset, u64 length, 16-byte `bytes128` of the fragment), fragments
  8-aligned, all little-endian, in unit order, link unit last, no paths or times (P9). Each
  fragment is its own `StreamEncode` module with fresh tables (`encodeFragment`). `--text-mlir`
  stays one text file in the same order, each shared op once.
- **Per-unit accumulators (P3).** `Backend.nextUnitContext` also clears the kernel declarations;
  each unit emits the declarations its own code registered. C1's deferred **program-wide kernel
  table is not built**: a stub's `gc_leaf` is now a function of its symbol
  (`Context.kernelGcLeafOfSymbol`, from `KernelFacts`), so every unit's copy of a declaration is
  the same op, and the front end's duplicate check is the program-wide ABI check. Lambdas are
  processed per unit (`Lambdas.processLambdasUnit`), MONO_019 checked program-wide by comparing a
  re-queued lambda with its first copy.
- **Front-end duplicate check** (`Backend.checkShared`): every symbol emitted by a second unit must
  be a kernel declaration, a descriptor or a generated lambda, `==` to the first copy, or code
  generation crashes; the copy is dropped from text output and kept in its fragment. Self-compile:
  kernel declarations 121 distinct, 663 copies (5.5 per symbol); re-queued lambda copies **0**.
- **Deviation: descriptors are not copied into each using unit (D6 taken).** Measured with copies:
  10,788 distinct descriptors as 114,281 copies, bundle 39.7 MB, MLIR codegen 17.0 s, encoding
  11.8 s, back-end load 1.08 s. So descriptors go to a **descriptor pool** of 32 units
  (`Units.typeDescUnit`, `typedesc#<b>`, bucket = symbol hash mod 32, emitted before the link
  unit) filled from the program-wide type registry, each descriptor once. **Consequence for C5:**
  the pool is regenerated every build from the registry, so a reused unit's key record must list
  the type keys its code registered (or carry them in a type codec) to repopulate the registry.
- **Loader** `eco::loadProgramModule` (`runtime/src/codegen/EcoProgramModule.h`, header-only):
  a non-bundle goes through the old path; a bundle's fragments are parsed with verification off,
  spliced into the first fragment's module in bundle order, a repeated symbol must be
  `OperationEquivalence`-equal to the first (dropped) or loading fails, then the config's verify
  runs once. Converted: `EcoNativeDriver` (so `eco make` AOT and its in-memory path), the JIT's
  `prepareLoweringModule` (`eco run`, and `eco-jit-link-bench`, which goes through it), `eco-boot`,
  `ecoc` (new `-load-stats`), `ecogen`, `eco-native-lower-check`, `MaxVerify`, `EcoJvmDriver`.
  Not converted: `jvm-dialect-tool` (JVM-dialect test inputs), the JIT unit tests (checked-in
  text), `mlir-equivalence` (compares bytes). The loader reads no file itself (it takes the
  driver's buffer), so no JITC_002 read site was added. The merged module has no `eco.type_table`.
- **Measured.** 539 units + 32 pool + link = **574 fragments**; bundle **21,671,368** bytes against
  the single module's 18,370,986 (**1.18x**). MLIR codegen 8.3 s, of which encoding 5.6 s (per
  unit median 5 ms, p90 25, max 96) and bundle assembly 8 ms; module assembly (0.6 s at C0) is
  gone. Back-end load (`ecoc -load-stats`): bundle parse 0.60 to 0.62 s + merge 0.011 s (536
  duplicates) + verify 0.195 s = 0.80 to 0.83 s, single module 0.81 to 0.84 s: the same. R3 is not a
  risk. D7: bucket size unchanged (the merge is 11 ms; per-unit back-end cost is not affected,
  JIT units are cut after lowering).
- **G7, loader equivalence** (`ecoc -emit=mlir` of the bundle and of the `bundle: false` build of
  the same source by the same compiler): 73,222 top-level ops each, **identical after sorting**
  (the order differs only in the descriptor pool). The `bundle: false` print is also identical to
  that of the C1 compiler's output for the same source, so the `gc_leaf` rule changed nothing.
  The E2E half of G7 is the `full` gate below, which now runs every program from a bundle.

**C3, fingerprints and slices (no reuse).**
- **Hash kernel** `Eco.Hash.bytes128 : Bytes -> String`, MurmurHash3_x86_128, seed 0, 32 hex
  digits, in C++ (`Hash.cpp bytes128Hex`), JS and Java, checked against a reference
  (`BundleTest`). **Build id** `Eco.Hash.executableHash`: the running executable's bytes hashed
  once per process (`/proc/self/exe`, `_NSGetExecutablePath`, `GetModuleFileNameA`); `""` on JS
  and the JVM, where the cache will be off.
- **Stamp** (`Slices.stamp`): hash of the cache format version (1), the build id and
  `Config.hash`. **Stamp completion:** `mono.stagingReport` gained the token `stgRep=1`;
  `test/scripts/check-config-hash-coverage.py` (in `check` and `full`) fails when a config field
  read under `Compiler/GenerateMlir` is neither covered by `Config.hash` nor listed as report-only
  (`names.dump`, `unitsDump`, `slicesDump`); 36 paths today.
- **Slices** `Compiler.GenerateMlir.Slices`, computed only when `names.slicesDump` is set (report
  file, no token, bundle on): per spec the components 1, 2, 3, 4, 5, 5b and the slice hash; per
  unit the key = hash(stamp, label, sorted (symbol, slice)); the descriptor pool and link units
  keyed by content. A component is a `Bytes.Encode` stream (tags, length-prefixed strings) hashed
  with `bytes128`. Dump rows: `spec`, `unit <label> <key> <ops>`, `op <label> <symbol> <hash>`
  (hash of the printed op, for the key record's duplicate check), `frag <label> <hash>`.
- **Where the plan's component list was refined** (each found by the corpus check below or by
  reading what code generation reads):
  - Component 6 is folded into the types: a type is written as a digest (memoized per distinct
    type) that includes, for a custom type, its layout (constructor shapes, shapes before erasure,
    erasure, nullable, tagged); constructor fields enter the layout by a layout-free digest, since
    a recursive type's fields hold itself. Descriptor content needs no slice: the pool is
    content-keyed.
  - Component 4 is a "shallow" entry per referenced spec (symbol, signature, rows), memoized;
    component 5 follows the references inside rows (a constant thunk's body is in its arity-0
    row), and with a `Bytes.encode` call (the exact test `tryBytesEncodeFusion` uses) the
    inlinable bodies too, transitively.
  - 5b's kernel-table rows: none needed now that `gc_leaf` is a function of the symbol.
  - Not read by code generation, so left out: a call's `closureKind` (only a closure's is
    emitted), the lambda id of a fast reference that names a spec (`fastRefBaseName` uses the
    spec), lambda sets, type variable ids. Local names made by program-wide counters (`$ka<n>`,
    `mono_cse_<n>`) are written as ordinals within the spec. Before the fast-reference fix one
    edit (`nl-e1`) invalidated 112 units for 2 changed fragments.
- **Cost (D5): over the 15 % threshold as written; accepted by the user on 2026-12-22.** Self-compile: slices **1.8 to 1.9 s**
  against node generation 1.5 s; of it 0.85 s is the node walk and hashing, the rest first-time
  type digests and shallow entries. Against all the work a hit skips (node generation, lambdas,
  encoding: 7.5 s) it is 25 %. The plan's threshold assumed node generation was most of the phase;
  C0 showed encoding is. A first version took 32 s (no memo, per-occurrence type walks); getting
  under 1 s would need hashing that avoids building an encoder per field. The op hashes
  (printed-op text) cost another 2.7 s and are dump-only: C5 should hash only shared symbols'
  ops. **Decision needed before C5:** accept about 1.9 s per build, or set a target.
- **Edit corpus** `test/incremental/edits/`: 27 patches against `compiler/src` (`patch -p1`),
  `MANIFEST.tsv`, generator `test/incremental/make-edit-corpus.py` (rerun to refresh; it fails on
  an edit whose text has gone). nl-e1 to e6 are the names-locality fixtures; x12-e1 to e10 the
  X12 (X1 census) edits, **ported**: the code they touched has moved, so each is the same kind of
  edit at today's equivalent place; x13-e1 to e11 the X13 edits, with e4 using `identity` instead
  of `Debug.log` (optimized builds refuse `Debug`).
- **C3 check over the corpus** (base and each edit built warm by the same compiler with the slice
  dump; script `/tmp/stable-ids/impl/c2-c3/scripts/corpus-check.py`, log
  `/tmp/stable-ids/logs/c2-c3-corpus-check.txt`): soundness = every unit whose fragment hash
  differs has a different key; over-invalidation = units whose key differs but fragment does not.

| Edit | fragments changed | keys changed | unsound | over-invalidated (key changed, fragment not) |
|---|---|---|---|---|
| nl-e1 / e2 / e3 / e4 / e6 | 2 / 2 / 1 / 5 / 3 | 2 / 2 / 1 / 5 / 3 | 0 | 0 |
| nl-e5 new constructor of a `Config` type | 3 | 107 | 0 | **104** (the type's layout is in the digest of every type that contains it, so 1,265 specs' nodes change) |
| x12-e1, e2, e3, e7, e8, e10 | 1 each | 1 each | 0 | 0 |
| x12-e4 field added to `FuncSignature` (record type of 1,276 specs) | 166 | 166 | 0 | 0 |
| x12-e5 parameter rename | 0 | 1 | 0 | 1 (local names are in the node) |
| x12-e6 unused function, x12-e9 comment, x13-e1 comment, x13-e7 annotation | 0 | 0 | 0 | 0 |
| x13-e2 / e6 / e9 / e10 / e11 | 1 / 2 / 2 / 3 / 2 | the same | 0 | 0 |
| x13-e3 new function, inlined | 0 | 1 | 0 | 1 (local names) |
| x13-e4 body of the widely inlined `Types.ecoValue` | 14 | 14 | 0 | 0 |
| x13-e5 `Doc.fromChars` gains helpers | 34 | 34 | 0 | 0 |
| x13-e8 parameter rename in `Mono.typeOf` | 0 | 1 | 0 | 1 |

**Soundness holds on all 27 edits** (0 units with a changed fragment and an unchanged key). Over
all edits, 107 keys change needlessly, 104 of them in nl-e5. That case is the one place the
static slice is coarse: folding layouts into every type mention invalidates code that only
passes a value of the changed type along. Narrowing it means attaching layouts only where code
generation reads them (construction, case, destructuring, equality and printing sites); left for
C5, where G2 can check it.

- **Not done:** G8 (slice perturbation) was not run; the dump gives the component per changed spec
  but not a per-unit "reason" line (G4's format is for C5, which has hits and misses).

**Gates and timing (snapshot `p04-c3`):**
- `elm-tests`: 23,323 + 918 passed, 0 failed (`BundleTest` new: hash vectors, bundle header and
  index).
- `full`: the first run stopped at a compile error (`MaxVerify.cpp` include path); the second
  failed 5 of 11 in `eco-run-front.test.js`, which asserted that the `eco run` hand-off file is
  bytecode (`ML\xEFR`); it now accepts a bundle (`ECOB`), and `MaxVerify` treats a bundle as
  bytecode. Its JIT E2E 3,974 of 3,974 passed (C1's two JIT failures are gone), eco-run quick
  leg 158 of 158, JS E2E 399 of 399. The steps after the failure were then run individually
  (`run-eco-run-front-tests` 11 of 11, node-addon, driver-cli, eco-run, max-smoke): all passed.
  The TLA+ canary warns exactly as it did before this step (not touched).
- `full-jvm`: JVM E2E 2,002 + 115 stress passed, eco-test compat 18 passed, classfile, dialect
  and lowering tests passed.
- `order-shuffle` (native `eco-c3`, seeds 1 to 3, self-compile included, nothing tolerated): PASS,
  0 differences over 1,935 programs; the self-compile's 73,557 ops equal across the seeds.
- `type-descs-oracle`: 0 failing lines (jit 97, aot 97, host 19, jvm 62 equal).
- `bootstrap`: passed (JS and native fixed points, now over bundles).
- Timing (proj-base, `--stats`, single runs): before (eco-c1) 1:01.19 cold at load 1.7, 0:41.04
  warm at load 1.5; after (eco-c3) 0:59.39 cold at load 1.6, 0:39.97 warm at load 1.4; MLIR phase
  9.1 s before, 7.9 to 8.0 s after (module assembly gone); output 17,780,386 bytes (module) and
  20,987,840 bytes (bundle). Peak RSS 7.71 / 5.66 GB before, 7.45 / 5.45 GB after.

**Garbage collection and deletes.** The sweep deletes cache files by exact path from a computed
list, one at a time. It never deletes directories recursively.

### C4 and C5 as built (2026-12-23)

**A warm build now takes unchanged units from disk and generates only the others, and its output is
byte-identical to a build without the cache.** It is **off by default** until C7:
`{ "names": { "unitCache": "on" } }` turns it on, `"verify"` generates everything and compares it
with the cache, `--no-cache` turns it off. The setting has no token in `Config.hash`, since it
changes no output. Rule: **CGEN_118**. Snapshots: `p04-c4` (the store, `off` and `verify` only) and
`p04-c5` (reuse).

**C4, the store** (`Compiler.GenerateMlir.Store`, records in `Compiler.GenerateMlir.UnitRecord`).

    eco-stuff/<ver>[/<builddir>][/dev]/mlir-cache/
      FORMAT                              the layout's version, for people
      <stamp>/key/<xx>/<unit key>.ecuk    an entry
      <stamp>/frag/<xx>/<hash>.mlirbc     a fragment, its bytes and nothing else

Since 2026-12-24 the store also keeps the solver's state file (part 05, S5 to S7), as an entry of
a second kind (`Store.StateEntry`), one per entry module; the garbage collection of C6 must keep the
one its build used.

- **An entry** is `"ECUK"`, the layout version, its kind, the payload's length, the stamp, its own
  key, the payload's 128-bit hash, and the payload. All of it is checked on read. A fragment is
  named by the hash of its bytes, which is computed again on read. The hash is the checksum, so
  there is no separate one.
- **Nothing in the store can fail a build.** A file that is cut short, changed, or moved to
  another's name is removed and counts as missing; a write that fails is ignored; if the directory
  cannot be made, the build runs without a cache.
- **Writing** is beside the target and then a rename, under a name no other process has, without a
  flush to disk (`Utils.writeBytesAtomicUnsynced`). After a power failure the check on read finds
  what is broken.
- **Packed entries** (`Store.encodePack`): many small records in one entry, checked as a whole. For
  part 05's records; nothing uses them yet, and only a round-trip test covers them.
- **The key record** holds what generating the unit leaves behind for the rest of the build: the
  symbols and lambda names, the kernel declarations with their hashes, the effect managers, and
  the types its code names (layouts only). The record is a function of the unit alone, so two
  builds write the same bytes. To make that so, code generation now empties the effect managers
  between units as it did the kernel declarations.
- **One key, one fragment (G9):** a unit generated although its key has a record must match the
  record, or the compile stops and names both fragments.

**C5, reuse** (`Backend.reuseUnit`). For every unit the loop computes the unit key, looks it up, and
on a hit adds the stored fragment to the bundle and replays the record: the duplicate check, the
types (so that the descriptor pool has their descriptors), the effect managers and the census. The
descriptor pool (32 units) and the link unit are generated by every build and never stored.

**When it stays off** (`Backend.unitCacheMode`): without a bundle; on JavaScript and the JVM, which
have no executable to hash; with the constructor census, `test.inject`, `names.dump` or
`names.unitsDump`; and for `--text-mlir`.

**Decisions and deviations**
- The order-shuffle seeds are left out of the stamp (`Slices.stamp`), so a build under one seed
  can take units stored under another. That makes the shuffle gate test the cache.
- A lambda that one unit takes from the cache and another generates is not compared by the front
  end (MONO_019); the loader compares the two functions. It has not occurred in the self-compile,
  where no lambda is in two units.
- G4 has no component-level reason line. The slice dump has a new row, `cache <unit> <hit, miss,
  damaged or no-fragment>`, next to the component hashes of every spec.
- G8 (slice perturbation) is still not run. **The slices are as complete as the edits tried show;
  they are not proven complete.** That is why the default is off.
- Old stamps are never removed yet. Each new compiler build or configuration leaves about
  32 MB behind for the compiler's own source. (Done: "C6 as built".)

**Gates.** Logs are `/tmp/stable-ids/logs/p04-c5-<name>.txt` and `p04-c4-<name>.txt`.

The short tier (ruling R10) and the feature gates, on the final source of each step:

| Gate | C4 | C5 |
|---|---|---|
| elm-tests | 23,526 passed | 23,526 passed |
| loop-check, self-compile, 5 orders | PASS | PASS |
| order-shuffle, self-compile, seeds 51 and 1001 | PASS | PASS |
| the same with reuse on, from units an unshuffled build stored | — | PASS, 540 of 540 units reused |
| read-set | PASS | PASS |
| `unit-cache` (G5: cut short, garbled, swapped, removed; and verify), optimized and dev | PASS | PASS, and with reuse on after each read-set edit |
| bootstrap with reuse on: three generations, the third taking all 540 units from the cache | — | equal bundles, equal executables |

Run on a build whose source differs from the final one only in the formatting of `Store.elm` and
`UnitRecord.elm`:

| Gate | Result |
|---|---|
| G1 and G2, self-compile: the base and 27 edits, each built with reuse and then in verify mode | 28 of 28 equal, optimized and dev; no mismatch |
| Every E2E program: off, on, on under seed 51 | equal in 1,960 programs optimized and 1,961 dev; the last build reused every unit |

**Not run on C4 or C5** (R10): `full`, `full-jvm`, the ordinary bootstrap target, the corpus
loop-check and the corpus order-shuffle. They last ran on the parameter-set fix.
Of the 146 programs skipped in the optimized corpus run, 12 make the compiler abort (10) or
segfault (2) with the cache off. All are ill-typed programs of `elm-bugs`, and all 12 crash in the
same way with the p05-s2 compiler.

G2's report names the unit and the two fragments, not the spec or the first differing op.

**Time**, self-compile to MLIR, quiet machine, two rounds. Each warm build starts from a copy of the
same warm project.

| Build | Cache off (major GCs) | Cache on (major GCs) | Mean change | Units generated | MLIR phase, off to on |
|---|---|---|---|---|---|
| cold | 74.2 s (10) and 73.6 s (9) | 77.7 s (10) and 78.0 s (10) | +3.9 s | 540 of 540 | 8.8 to 12.3 s |
| warm, no edit | 50.7 s (5) and 49.9 s (5) | 46.2 s (5) and 46.1 s (5) | -4.1 s | 0 of 540 | 8.7 to 4.2 s |
| warm, after e1 | 52.5 s (7) and 52.6 s (7) | 49.0 s (7) and 48.0 s (7) | -4.1 s | 2 of 540 | 8.8 to 4.2 s |
| warm, after e2 | 52.8 s (8) and 52.5 s (7) | 48.0 s (7) and 48.1 s (7) | -4.6 s | 2 of 540 | 8.9 to 4.3 s |
| warm, after e3 | 52.6 s (7) and 52.6 s (8) | 48.5 s (7) and 48.3 s (8) | -4.2 s | 1 of 540 | 8.8 to 4.3 s |
| warm, after e4 | 52.8 s (7) and 52.2 s (8) | 47.7 s (7) and 48.0 s (7) | -4.6 s | 5 of 540 | 8.8 to 4.3 s |
| warm, after e5 | 57.7 s (9) and 58.2 s (9) | 56.1 s (8) and 55.8 s (10) | -2.0 s | 109 of 540 | 8.6 to 6.3 s |
| warm, after e6 | 52.5 s (7) and 52.5 s (8) | 47.7 s (7) and 48.6 s (8) | -4.3 s | 3 of 540 | 8.8 to 4.4 s |

Where the MLIR phase's time goes, in ms (mean of both rounds):

| Part | off, after e1 | on, after e1 | on, cold |
|---|---|---|---|
| tables | 512 | 501 | 538 |
| unit plan, context | 160 | 158 | 184 |
| node generation | 1500 | 7 | 1450 |
| lambda processing | 420 | 1 | 412 |
| unit sorting | 74 | 1 | 72 |
| trailer generation | 184 | 197 | 189 |
| encoding | 5700 | 474 | 5850 |
| slices | 0 | 2250 | 2400 |
| cache lookup | 0 | 270 | 88 |
| cache replay | 0 | 276 | 0 |
| cache write | 0 | 3 | 855 |
| bundle assembly | 3 | 2 | 2 |
| write | 46 | 18 | 18 |

**The saving is half of what was expected** (about 4.3 s on a warm build with a small edit, where
the design expected 8.8 s), for two reasons. Computing the slices costs 2.3 s and is paid on every
build, all units reused or not; it is now the largest part of the phase. And 1.6 s of the phase (tables,
unit plan, trailer, the descriptor pool and link unit) is not per unit. The store's own cost on a
warm build is about 0.55 s: 0.27 s to find, read and check, 0.28 s to put the records back. On a
cold build it is 3.5 s in the phase, of which 2.4 s are slices and 0.9 s the write.

**What it takes to get the rest:** part 05 names the changed specs, so slices need computing for
those only (S10 on). An edit like e5, which regenerates 109 units, saves 2 s.

All eight outputs, cache on, were byte-identical to those with it off.

### C6 as built (2026-12-24)

`Compiler.GenerateMlir.StoreSweep`, called by `Builder.Generate.sweepStore` once the output is
written, whenever the fragment cache or the state file is on.

- **Manifests.** One file per entry point, `man/<hash of the entry module's name>.ecum`, a third
  kind of entry of the store. It names the entries and fragments of the last three *different*
  builds of that entry point (a build that used what the one before it used is not a new one).
- **Mark and sweep.** Within the stamp in use, a file no manifest names is removed once it is older
  than the grace period (`names.cacheGraceMinutes`, a day). Of the other stamps, the last three used
  stay for up to 30 days; the rest go after the grace period.
- **Size cap.** `names.cacheMaxKB`, 512 MB; 0 means nothing is ever removed. Above it the oldest go
  first: files no manifest names, then other stamps and earlier builds. What the build itself used is
  never removed, even when that alone is over the cap.
- **A hit sets the modification time** of the entry and the fragment, and reading the state file sets
  its. So the grace period counts from the last use, also for a build that is still running. A build
  that loses a file to another's sweep all the same finds a missing entry, which is a miss.
- **The state file** is named by the manifest like any entry, so another entry point's build keeps it.
- **When nothing was written** and the manifest would not change, there is no sweep.
- **Only files the store named** are removed, each by its exact path, and a directory only when it
  was just listed as empty (eco/system can only remove a directory recursively; the listing guards it).
- **Neither limit is in `Config.hash`**: they change no output and must not make a new stamp.
- **Counters:** the `SWEEP` line of `--stats` (files kept and removed, their bytes, stamps removed,
  time). On the self-compile a sweep takes about 40 ms and a build that changes nothing 1 ms.

The gate is `test/scripts/check-store-sweep.py`, in both modes, part of the targets `unit-cache` and
`state-file`: nine cases (history, dead, grace, refresh, entries, stamps, limit, strangers, damage),
each build compared with a build that has no cache, and the hits compared with those of a store that
is never swept.

### After the rebase onto master (2026-12-22/23)

The branch was rebased onto master, which had gained the JIT tiering, program cache, unit manifest
and parallel data slices work. Repairs (snapshot `rebase-base` before, `rebase-done` after):
- **Data slices: one design.** Master's slicer cut by position; B8a's by name hash. B8a's assignment
  now lives in master's planner (`EcoSplit.h`: `dataSliceCount`, `dataSliceOf`, `DataSlicePlan`,
  `cloneDataSliceModule`, `dataSliceExportedNames`); the duplicate count function is gone. Details in
  part 03, "After the rebase onto master".
- **Readers of a program accept bundles.** Audited every reader of front-end output: ecoc, eco-boot,
  EcoNativeDriver, the JVM driver, ecogen, MaxVerify and EcoProgramLoader (`parseAndPrepareSource`,
  used by eco-run, EcoRunner, `eco-jit-link-bench` and the program cache's fallback path) already
  went through `eco::loadProgramModule`. One more was found and switched:
  `eco-native-lower-check --program-items-check --twice` re-read its input with `parseSourceFile`.
  Master's program cache keys a program by the BLAKE3 of the input file's bytes (`EcoRunDriver`),
  so a bundle keys correctly, and it stores the module after the whole-program pipeline as plain
  bytecode, which `readProgramModule` reads. No code sniffs the bytecode magic except MaxVerify
  (accepts `ECOB`) and `eco-run-front.test.js` (accepts both); test hosts and scripts parse only
  their own text fixtures.
- **Merge review.** A line check of every file the branch changed against snapshot `p04-c3` found
  nothing lost except the moved slice functions; the three B8 test fixes (JitLinkTest's slice names
  by `dataSliceOf`, JitHotUnitsTest's per-function printing, `check-eco-run-cli.sh`'s builtin
  status read) are in. `docs/build-targets.md` gained the missing `jit-locality` row.
- **Invariant ids.** Master kept its ids; the branch's rows moved to CGEN_114 (TypeDescriptors),
  CGEN_115 (TypeDescriptorLowering), CGEN_116 (StringGlobals), CGEN_117 (ModuleStructure: the
  bundle) and HEAP_109 (TypeDescriptorRegistration). 150 references in 61 files were renumbered;
  each was decided by whether its line came from the branch (snapshot `p04-c3` or a branch-only
  file) or from master's tree. The 365 remaining mentions of the old numbers are all master's rows.

**Gates after the rebase (logs `/tmp/stable-ids/logs/rebase-*.txt`, each run once):**
- `full`: passed. Unit tests and JIT E2E 4,067 of 4,067, eco-run quick leg 158 of 158, JS E2E 399
  of 399, eco-test compat 18 + 18. The TLA+ canary warns on `runtime/src/allocator/TypeGraph.cpp`
  (M1, part 02's registry, hash `e53e1dcc4bff`), as before the rebase; `test/tla/manifest.txt` is master's, unchanged. The
  branch did add an entry for that change to `test/tla/M1-snapshot-mark/AUDIT.md` (2026-12-21,
  verdict "no model change needed"); it was left in place for the user to decide.
- `full-jvm`: passed. JVM E2E 2,002 (13 skipped) + 115 stress, classfile 82, dialect 37, lowering
  48, eco-test compat 18, `.jar` output 9 of 9.
- `jit-locality`: PASS, the same misses as before the rebase (types 1/167 and 1/167, many 2/169
  with 2/2 data slices, abi 9/69 and 1/63).
- `type-descs-oracle`: 0 failing lines (jit 97, aot 97, host 19, jvm 62).
- `bootstrap`: passed (JS and native fixed points, Stage 9b; eco run CLI 25 of 25).
- `order-shuffle` (native `eco` of the bootstrap, seeds 1 to 3, self-compile included): PASS,
  0 differences over 1,968 programs (115 skipped); self-compile 73,558 ops equal.
- Master's separate gates: `run-eco-run-tests-tiered` 163 of 163; the tier legs in their quick form (`run-eco-run-tier-legs.sh ... quick`;
  the whole-corpus target takes longer): tier-all, tier-half, tier-drain, tier-default and
  tier-rtdyld 158 of 158; tier-gc and tier-gc-caf0 156 of 158, failing `FlateNativeTest` and
  `WebSocketHttp2ManyTest`, master's known tiny-nursery failures (also with tiering off,
  plans/eco-run-tiering-10-switch-on.md "Parity legs"; R-B6/R-B15/R-B23/R-B25). Not run:
  `run-jit-run-e2e-tier` and `run-jit-run-e2e` over the whole corpus, `run-signal-storm`.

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
| D5 | Fingerprinting eats the saving | Measured at C3: slices cost 1.8 to 1.9 s per build, over the original threshold of 15 % of node generation. That threshold used the wrong baseline (encoding, not node generation, is what a hit saves). **Accepted by the user on 2026-12-22**; proceed to C5. |
| D6 | Descriptor duplication across units | Measure at C2; if large, move descriptors to hashed pool units, which needs a type codec |
| D7 | Bucket size | 256 specs per bucket (see the unit table). 128 halves dirty-unit size again at 845 units, but back-end cost per unit is unmeasured beyond about 330 units; revisit at C2. |
| D8 | Default | Opt-in until G1 to G9 have been green for a release; off for `--no-cache`, `--text-mlir` and the JS host |
| R1 | The canonical order changes back-end partitioning and JIT unit digests once | Expected; one re-baseline. Do part 03 step B8 first so the back end no longer depends on module order. |
| R2 | A stale cache across compiler rebuilds that do not bump the version | The stamp uses a build id embedded at build time, not the executable's path or mtime |
| R3 | The loader's structural-equality check on duplicate function definitions is slow or too strict | Compare fragment-level hashes of the duplicated op recorded in the key record instead; measure at C2 |
