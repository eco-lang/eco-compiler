---
status: partial
updated: 2026-12-27
remaining: "FP1 to FP4 are built, measured and pass their gates (elm-tests, unit-cache, state-file, incremental-build --edits all and --replay 20). FP5 to FP9 (the pack) await the user's decision on the measured numbers; the coordinator's recommendation is not to build it. Owed, on the user's go: full, the bootstrap, heap-validate."
---

# Part 09: one pack for the fragments, and a cached descriptor pool

Part of `incremental-build-costs-00-master.md`.

## Aim

The fragment cache keeps two files for each output unit. A warm build of the compiler reads and
touches some 1,100 files, which costs 0.6 s, and it still encodes the 32 units of type descriptors
again although they hardly ever change, which costs up to 0.45 s. After this plan the units of an
entry point are in one file, and a descriptor unit is taken from the cache when its descriptors are
the same. The output does not change by a byte.

## What we know

Machine: Intel Xeon 6521P, 24 CPUs, 15 GB RAM, container. Single runs. Compiler self-build,
`--optimize`, with the 27 edits of `test/incremental/edits/MANIFEST.tsv`. M = measured, R = read
from code, E = estimated. Paths are under `compiler/src/Compiler/GenerateMlir/` unless they have
another root.

| Finding | |
|---|---|
| The MLIR phase takes about 4.3 s in a typical warm build; "cache lookup" is 0.60 s of it, for 554 units | M |
| Lookup was 1.6 to 1.8 s in nl-e1, nl-e2 and nl-e3. In a profile of nl-e1 the main thread was off the CPU for about 1.2 s of the unit loop. The cause is not known | M |
| Lookup grows with the number of units: 0.60, 1.9, 6.6 and 17.2 s at 554, 2,052, 7,687 and 31,690 units, about 0.84 ms for each unit found at first and 0.54 ms at the last | M |
| "cache write" with an empty cache is 1.3 s; about 1.65 ms for each unit, and more for its size | M |
| For each unit found: read the record, read the fragment, set two times (`lookupUnit`, `Backend.elm:989`) | R |
| A lookup that finds nothing costs 0.26 ms: 144 ms for 554 with an empty cache, one file operation each. Decoding the records was 0.04 s in a profile | M |
| At that rate the four operations of each found unit explain about 0.58 of the 0.60 s, and the two times half of it | E |
| Each read and each setting of a time is a round trip to an IO worker thread (`strace`, small project) | M |
| The sweep after an edit takes 0.13 to 0.42 s for 1,100 to 1,400 files (nl-e1: 421 ms for 1,115); it asks for each file's size and time (`StoreSweep.elm:517`) | M |
| The store of the base: 554 records 6.78 MB, 554 fragments 21.18 MB | M |
| "encoding" on a build with no edit is 0.458 s: the 32 descriptor units and the link unit | M |
| The descriptor units hold 12,024 descriptors, 2.45 MB | M |
| Under the 27 edits none of the 32 fragments changed in 24, one did in nl-e5 and in x13-e11, all 32 did in x12-e4. In nl-e5 a descriptor changed under an unchanged symbol | M |
| "trailer generation", which makes the descriptor ops, is 0.24 s | M |
| `Store.encodePack` and `decodePack` (`Store.elm:336`, `:358`) are used only by a round-trip test (`compiler/tests/Compiler/GenerateMlir/StoreTest.elm`) | R |

**What was not shown.** Neither half was built. The times after the change are estimates: 0.4 s less
lookup, up to 0.45 s less encoding, 0.1 to 0.4 s less sweep after an edit, and 0.5 to 0.6 s less on
a build with an empty cache.

## Design, part 1: a key for the descriptor pool

**What a descriptor unit is made from.** `descPoolUnits` (`Backend.elm:2009`) puts each
`eco.type_desc` op in one of 32 units by the hash of its symbol and sorts them by symbol.
`Bundle.encodeFragment` (`Bundle.elm:84`) makes the bytes from the ops alone. So the bytes are a
function of the unit's ops.

**The key needs no new hash of the ops.** `typeDescOp` (`TypeTable.elm:1016`) already gives each op
the attribute `shape`: a `StableHash` of the op's own printed text without `shape`. It is computed
on every build, inside the 0.24 s of "trailer generation", and the runtime relies on it (CGEN_114,
HEAP_109). It covers the symbol and every other attribute. So:

    descPoolKey : Stamp -> Units.UnitId -> List MlirOp -> Maybe String
        = hash of: stamp, unit label, number of ops, and for each op in order its symbol and shape
        = Nothing when an op has no integer `shape`; the unit is then made and not stored

It goes in `Slices.elm` beside `contentUnitKey` (`:166`), which hashes printed ops and stays for the
slice dump only.

**Why not `Slices.typeDigest`.** The digest of a type (`Slices.elm:771`) looks like the natural key,
since it covers a custom type's layout. It is not enough. The descriptor of a record lists fields
in heap order, and that order depends on the field types with **all** erased wrappers removed
(`heapRecordLayout`, `TypeTable.elm:517`, through `EraseWrappers.eraseType`). A digest covers the
layout of a field's type, but the constructor fields inside it only by name (`layoutHash`, `:879`,
uses `shapeDigest`). With `type W = W X` and `type X = X Int`, both erased, a build in which `X` is
no longer erased could change the record's field order and leave the digest of `W` as it was. The
nullable and tagged forms are looked up by the erased type too (`Ctx.nullableOfPrintType`,
`Context.elm:732`). The slices of ordinary units are not discussed here; part 05 of this series
works on them.

**Reuse.** `finishUnits` (`Backend.elm:1856`) sends each pool unit through the steps the other units
take: `cacheLookupStep` (`:1035`), then `reusable` (`:1327`) and `writer.reuse`, or `writer.emit`
and `cacheStoreStep` (`:1081`). It needs the whole `Writer`, where today `streamUnits` passes only
`writer.emit`. The record is a `UnitRecord` with the label, the fragment's hash, the number of ops,
and nothing else: the symbols of pool units are not part of the duplicate check today (in
`finishUnits`, `checkShared` is called for the link unit only), and no types or managers follow from
them. With `CacheVerify` every unit is still made and compared.

The ops are still generated, for the `shape`. Skipping that too would need a key that is known
before the ops are, and there is no safe one (see above). The link unit stays generated: it is one
small unit.

## Design, part 2: fewer file operations

### First: no time set for units the manifest names

Half of the lookup is setting the times of the two files of each unit. A sweep never removes a file
for its age while a manifest names it (`sweepAll`, `StoreSweep.elm:347`: only `Unnamed` files are
`dead`). So its time matters only for the order in which the size limit removes files.
- `openCache` gets the entry point's key and reads its manifest (`Store.readEntry` with
  `ManifestEntry` and `decodeManifest`). `CacheState` keeps the entries and the fragments that any of
  its generations names. `lookupUnit` sets the times of a unit only when it is not among them.
- The size limit then needs another time for named files: the later of the file's own time and that
  of the newest manifest that names it (`currentItems`, `:430`). For the files of another stamp it is
  the later of the file's time and `OldStamp.used`.
- A file that drops out of the last three builds can be old by then, so it goes at once, where
  today it stays for a day after its last use.

| | Times left out | The pack |
|---|---|---|
| Lookup, 0.60 s today (E) | about 0.3 s | about 0.2 s |
| Sweep after an edit, 0.13 to 0.42 s today (E) | the same | under 0.05 s |
| Writing with an empty cache, 1.3 s today (E) | the same | under 0.8 s |
| Entry points share units | yes | no |
| A killed build keeps the units it finished | yes | no |
| A damaged file costs | one unit | all units of the entry point |
| Size of the change | small | a new file format, two gates reworked |

**Recommendation:** leave the times out first (FP3). It loses almost nothing, and the pack needs the
entry's key in `openCache` as well. Then decide on the pack with the measured rest and FP4's answer
on sharing. The rest of this part is the pack.

### The pack

**The file.** A new kind of entry, `UnitsEntry`, tag 4 in `Store.kindTag` (`Store.elm:136`), under
the key `keyFor "units" entryHome` (`compiler/src/Builder/Generate.elm:1204`), in the folder `key/`
beside the state file. A new module `UnitPack.elm` makes and reads its payload with
`Store.encodePack`, which gets its first user:

    encodePack
        [ ( "generations", StoreSweep.encodeManifest gens )
        , ( "records",     encodePack [ ( unit key, record bytes ), ... ] )
        , ( "fragments",   encodePack [ ( fragment hash, fragment bytes ), ... ] )
        ]

Records and fragments are in ascending order of name. Fragments are found by content, so two unit
keys with one fragment store it once: nl-e5 makes 118 units again and only 2 fragments differ.

**Generations.** Today the manifest keeps what the last three different builds used, so that taking
an edit back finds every unit. The pack must keep that. `gens` is a list of
`StoreSweep.Generation`, made with `StoreSweep.push` (`StoreSweep.elm:152`), and the pack holds
exactly the records and fragments that some generation names. No unit has to be decoded to decide
what stays.

**A build.**
1. `openCache` (`Backend.elm:946`) reads the pack and sets its time at once, as `openStateFile` does
   (`Generate.elm:1277`), so that a sweep by another entry point's build does not take it for the
   oldest one. It keeps the two dictionaries in `CacheState`.
2. `lookupUnit` looks in the dictionaries. It still decodes the record, checks its label, and
   checks that the fragment hashes to its name (8 ms for 23 MB in the back end; more here because
   of the calls). There is no file access and no time to set.
3. `cacheStoreStep` adds a new unit to a list in `CacheState`. Its comparison with a stored record
   is unchanged (one key, one fragment).
4. After the last unit, a new step at the end of `finishUnits` writes the pack if a unit was made or
   the generations changed, and otherwise does nothing. It then settles `written` and `unwritten`.
   With `CacheVerify` it reads the pack back and counts what differs as `unread`.

**A rewrite is whole.** An edit writes the whole pack, 28 MB and a little, by temporary file and
rename (`Utils.writeBytesAtomicUnsynced`). About 0.1 s (E). Appending, or loose files beside the
pack, would save part of that and bring back either a file that is changed in place or many small
files.

**What the key records mean does not change.** A unit is reused when its key has a record and its
fragment is there. The pack only holds them.

### The back end does not see the pack

Part 06 of the front-end series (`plans/incremental-front-end-06-back-end-chain.md`) is built and
on by default since 2026-12-26 (CGEN_120, JITC_008), and this section was checked against it.
`eco run` reads the bundle and never the front end's store. It hashes the bytes of each fragment
itself and keys what the fragment lowered to on the engine key, those bytes and the fragment's
interface. The bundle's index hash, the fragment's name and position, and the front end's unit keys
are not in its keys. The bundle is still assembled from the same fragments in the same order
(CGEN_117), so its bytes stay as they are, and the back end needs nothing from this plan. Three
consequences:
- The pool fragments are byte-identical whether taken or made, so the back end finds its entries
  for them either way.
- A unit that the front end generates again with the same bytes costs the back end nothing. What
  this plan saves is front-end time only.
- The lowered fragments have a store of their own: up to three entries for each fragment in
  `eco-run`'s cache directory, under `<build id>/parts/`, with their own limit of 512 MB, least
  recently used first. They do not go in this pack: they are written by another process, at
  another time, and this pack is rewritten whole by the front end. That store has one file per
  entry, as the front end's has today. Whether its file operations cost what FP3 and the pack remove
  here was not measured, and is not this plan's.

### The sweep

`StoreSweep` finds entries by name in `key/`, so the pack needs no new folder, extension or path
rule: `filesOf` (`StoreSweep.elm:567`) and `removeStampDirectory` (`:614`) already cover it.
- `cacheUseOf` (`Backend.elm:976`) names one entry, the pack's key, and no fragments. `wrote` is
  whether the pack was written.
- `sweepStore` (`Generate.elm:1214`) is unchanged. The manifest then names the state file, the
  definitions file and the pack, the same names in every build, so it has one generation.
- The files in `frag/` that old stamps still have go with their stamp, as today, so `filesOf` keeps
  that folder.
- What one build no longer needs now leaves with the rewrite, at once. Today it stays for the grace
  period, a day. So a program that goes back to the state of four or more builds ago makes its
  changed units again.
- The size limit removes whole packs, those of other entry points and stamps first, and never the
  one in use. Neither setting applies to single units any more: `cacheMaxKB` 0 does not keep them
  for ever, and `cacheGraceMinutes` does not hold them back.

### Builds at the same time

- **Two builds of one entry point.** Each reads a whole pack and renames a whole pack into place.
  The last one wins, and the units only the other made are made again later. No reader sees a mix.
- **Two entry points.** Each has its own pack and its own keys, so they do not affect each other.
  They no longer share units: a library unit that both need with one key is stored twice, and the
  first build of a second entry point finds nothing. How much two entry points share today was not
  measured (step FP4).
- **A sweep during another build.** It can remove a pack only when that is past the grace period or
  the store is over its limit. A build sets the time of its pack when it opens it and has read it
  whole. If the pack is removed all the same, the next build makes the units again, unless this one
  writes a new pack.

### A damaged pack

The entry's hash covers the payload, and `Store.readEntry` removes a file that fails. Then every
unit of that entry point is made again. Today one damaged file costs one unit. The state file
already works this way, and the case is a power failure or a disk fault. Each unit looked up after
a damaged pack counts as `damaged`, so the equations in `check-unit-cache.py` stay true.

### Invariants and versions

- **CGEN_118**, three changes. (3) becomes: "FILES: the records and fragments of an entry point are
  in one pack, an entry that names its own kind, stamp and key and carries a hash of its payload. A
  fragment in it is named by the hash of its bytes. All are checked on read, and a pack that fails
  is removed and counts as missing, with every unit in it. The pack is replaced as a whole, holds
  what the last three different builds used, and a write that fails is ignored: the cache never
  fails a build and never changes output." In (4), "The type descriptor pool and the link unit are
  generated by every build and never stored" becomes: "The key of a type descriptor pool unit is
  Slices.descPoolKey, the symbol and shape of each of its descriptors in order, which covers their
  whole text (CGEN_114). The descriptor ops are generated by every build, and the link unit is never
  stored." The list of files gets `UnitPack.elm`. (The catalogue is separated by `;`, so the new
  text has none.)
- **CGEN_114**, one sentence: "shape is also what the fragment cache knows a descriptor by
  (CGEN_118), so it must cover every attribute."
- **CGEN_117** applies and does not change.
- **Versions.** `Store.layoutVersion` stays 1: the header and the directories do not change, and a
  new kind has a tag of its own. The payload starts with no version. `cacheFormatVersion`
  (`Slices.elm:101`), which is in the stamp, is raised by one from its value at landing (1 to 2 if
  this part lands before part 05, which raises it too). Caches of the old
  compiler are under another stamp and are not read. The sweep removes them by its rule for old
  stamps.

## Steps

Every build uses `--optimize`. "The new compiler" is the working tree compiled to an executable by
the bootstrapped `eco`. The pool comes first because it is small and stands without the pack.

**Clean build** below means part 01's clean build (step SI2): without `eco-stuff`, and with
`caches-off.json`. The steps that run `check-incremental-build.py` require SI2. Run before it, the
clean build takes module artifacts from the incremental one: the comparison still covers units and
descriptors, but does not show that the modules they were made from were compiled rightly.

- **FP1. The pool key.** `descPoolKey` in `Slices.elm`. Tests in a new file
  `compiler/tests/Compiler/GenerateMlir/DescPoolKeyTest.elm`, on the `eco.type_desc` ops of small
  programs compiled with `TestPipeline.runToMlir`:
  - a constructor added to a custom type changes the key of the unit with that type's descriptor,
    and its symbol stays;
  - a definition that uses no new type changes no key;
  - for every `eco.type_desc` op of the programs, `shape` equals `StableHash.finish
    (StableHash.string (Pretty.ppTopLevelOp opWithoutShape) StableHash.init)`, where `opWithoutShape`
    is the emitted op with only `shape` removed. This fails if an attribute is ever added after
    `shape` is computed (`typeDescOp`, `TypeTable.elm:1016`). The programs must have a descriptor of
    every kind: primitive, list, tuple, record, custom, nullable, tagged, wrapper, function,
    polymorphic;
  - changing the `shape` or the symbol of one op, or the order or number of the ops, changes the key;
    an op without `shape` gives `Nothing`.

  `compiler/tests/TestLogic/Generate/CodeGen/TypeDescs.elm:46` lists `shape` as not tested: correct
  it.
  Check: `elm-tests` (target `elm-tests`).

- **FP2. Reuse of the pool.** `streamUnits` (`Backend.elm:1239`) passes `writer` to `finishUnits`
  (`:1856`), which handles pool units as designed. `cacheUseOf` and `renderCache` must read the
  cache state after the pool. The time of "encoding" must leave out lookup and write, which have
  rows of their own. Add `pool` to the CACHE line: how many pool units were found. In
  `finishUnits`, the slice dump's key column for pool units becomes `descPoolKey`.
  In `test/scripts/check-incremental-build.py`, `compare` (`:85`) requires `hits` above 0 as proof
  that a unit was reused; that must become `hits - pool`, or a pool hit would satisfy it. The same in
  `test/scripts/check-unit-cache.py:238`: "some unit found" becomes `c["hits"] - c["pool"] > 0`.
  `fragments=` on the UNITS line counts the units encoded in this build (`fragmentsInfo` in
  `finishUnits`), so it must count only the pool units that were made.
  Checks:
  1. *That the gate can see a wrong key.* Before the real key, build once with a key of symbols
     only and run `check-incremental-build.py --eco <that compiler> --out <dir> --edits nl-e5`. It
     must FAIL, because nl-e5 changes a descriptor under its symbol. Note the result here and
     discard that key.
  2. `CACHE_ECO=<new compiler> cmake --build build --target unit-cache` (`test/CMakeLists.txt:780`),
     which has `verify` mode, damaged files and the read-set edits.
  3. `check-incremental-build.py --edits all`: for each of the 27 edits the output with the caches
     of the base equals that of a clean build. x12-e4, nl-e5 and x13-e11 are those
     that change the pool.
  4. Measure once: no edit, nl-e5, x12-e4. "encoding" with no edit falls from 0.458 s to under
     0.1 s (E).

- **FP3. No time set for named units.** `openCache` and `lookupUnit` (`Backend.elm:946`, `:989`),
  `currentItems` and `sweepAll` (`StoreSweep.elm:430`, `:347`) as designed. `streamMlirBytecode`
  (`:698`) gets the entry point's key as an argument; its one caller is `Generate.elm:2803`, where
  `entryHome` is in scope. In `check-store-sweep.py`, two parts state today's rule and change:
  `refresh` requires that a unit some manifest generation names keeps its time and that a unit found
  outside them gets a new one; `grace` counts only files written or touched within the grace period.
  In `limit`, add a second entry point whose files are old but whose manifest is new: under a limit,
  files that no manifest names, and those of older stamps, go before its files.
  Checks: `unit-cache`; `check-incremental-build.py --edits all`. Measure once, no edit: "cache
  lookup" from 0.60 s to about 0.3 s (E).
  **Then decide on the pack** (FP5 to FP7), after FP4.

- **FP4. What sharing is worth.** Before the pack is built: compile two entry points that share most
  of their modules into one store and read `hits - pool` of the second build. Candidates are two
  programs of `test/elm`, which have one `elm.json`. Record the share here. This informs decision 1
  below.

- **FP5. The pack in memory.** `UnitPack.elm`: the type, `empty`, `encode`, `decode`, and `next`,
  which takes the old pack, what this build used and what it made, and gives the new pack. Tests in
  a new file `compiler/tests/Compiler/GenerateMlir/UnitPackTest.elm`: round trip; no proper prefix
  decodes; three generations stay and the fourth goes with what only it named; a fragment under two
  keys is stored once; the same input in another order gives the same bytes; a build that used what
  the newest one did gives an equal pack. `StoreTest.elm` says in its docstring that a pack cut
  short is not tested; the new test covers it.
  Check: `elm-tests`.

- **FP6. The pack on disk.**
  - `Store.elm`: the kind `UnitsEntry`; `readFragment`, `touchFragment` go. So does `UnitEntry`,
    which then has no user: `StoreTest.elm` makes its fixture with `UnitsEntry`, and tag 1 is not
    used again. `writeFragment` and `fragmentPath` stay for the message of `cacheMismatch`
    (`Backend.elm:1151`), which names two files in `frag/`: before the crash both fragments are
    written there, today's stored one no longer being a file.
  - `Backend.elm`: `CacheState` (`:885`), `openCache`, `lookupUnit`, `cacheStoreStep`, `cacheUseOf`,
    and the new last step of `finishUnits`. The pack's key is passed in beside the key of FP3, whose
    reading of the manifest goes again.
  - `Generate.elm`: `unitsKey = keyFor "units"`, beside `definitionsKey` (`:1199`).
  - `Slices.cacheFormatVersion`, raised by one as under "Invariants and versions".
  - `test/scripts/check-unit-cache.py`: `files` (`:107`) finds one `.ecuk` and no fragment. `poison`
    (`:120`) samples from an empty list and would stop, and its kinds `swap` and `cross` need two
    files: swap with another program's pack instead, as `check-state-file.py` does. After damage
    every unit is made again.
  - `test/scripts/check-store-sweep.py`: what a build needs is no longer a set of files. `history`
    compares with a store that is never swept, but the pack trims itself in both, so the comparison
    no longer shows anything about generations. State the expectation outright: in the sequence
    base, body, base, union, body, base, union, base, the third build and every build from the fifth
    on have `misses` 0. `dead`: after body, union, signature and interface, the programs union,
    signature and interface find every unit, and base, built after them, does not. `grace` goes,
    since units have no grace period. Show once that the gate can fail: with a pack of two
    generations the fifth build of `history` must fail. `entries` stays for each entry point's own
    pack. `refresh` looks at the pack's time. `limit` expects the packs of earlier configurations to
    go and the used one to stay. `strangers` takes a file from `frag/` to find a folder and must
    make one.

  Checks: `elm-tests`; `unit-cache`; `STATE_ECO=<new compiler> cmake --build build --target
  state-file`, which runs the sweep gate too; `check-incremental-build.py --edits all`, 27 of 27
  equal to clean builds; and `--replay 12` for edits made and taken back in a row.

- **FP7. Two builds at once.** Add to `check-store-sweep.py`: two builds of one entry point after
  different edits, in two copies of the program with one store (a symbolic link for `mlir-cache`),
  started together, three times. Both outputs must equal their references, and a build after them
  must succeed and find at least the units of one of the two. The same with two entry points,
  where each must then find all its units.

- **FP8. Measure, once.** No edit, nl-e1, nl-e5, x12-e4 and an empty cache, against "What we know".
  Record lookup, write, encoding, the `ms` of the SWEEP line, the pack's size after each, and peak
  memory.

- **FP9. Records.** The invariants above; `docs/options.md:257` and the docstring of
  `Config.CacheLimits` (`compiler/src/Compiler/Config.elm:373`), for both settings; the docstrings
  of `Store.elm`, `StoreSweep.elm`, `Slices.elm` and `Backend.elm`; the status of this plan. If the
  pack is not built, only what belongs to FP1 to FP3 applies: change (4) of CGEN_118, the sentence
  in CGEN_114, and what the docs say of a file's last use.

## Gates

| Gate | Condition |
|---|---|
| 27 edits | output equal to a clean build (SI2), after FP2, FP3 and FP6 |
| `unit-cache`, `state-file` | PASS, optimized and dev |
| Saving of the pool | "encoding" with no edit from 0.458 s to under 0.1 s (E) |
| Saving of FP3 | "cache lookup" with no edit from 0.60 s to about 0.3 s (E) |
| Saving of the pack | "cache lookup" with no edit to about 0.2 s (E). On nl-e1, lookup and write together at most 0.35 s (E), pack write included. The recorded 1.6 s of nl-e1 is not the baseline, because its cause is unknown |
| Sweep | nl-e1: from 421 ms to under 50 ms (E), with the pack |
| Empty cache | "cache write" from 1.3 s to under 0.8 s (E) |

Owed at the end, on the user's go: `cmake --build build --target full`, `bootstrap`, and the
`build-validate` run.

## As built: FP1 to FP4 (2026-12-26)

Times below are indicative: single runs on the machine named above, with other small builds running
during some of them. The timings for the record are still to be taken.

**FP1.** `Slices.descPoolKey` as designed. The tests are in `DescPoolKeyTest.elm`, 6 of 6 pass. The
fixture is one program with all ten kinds of descriptor. It is parsed as a module of elm/core,
because an erased wrapper has a descriptor only where something prints it, and the test interfaces
have no `Debug`.

**FP2.** `finishUnits` takes the whole `Writer` and hands the pool to a new function,
`Backend.emitPoolUnits`. The time of making the keys counts as "slices".
- *Check 1.* With a key of symbols only, `check-incremental-build.py --edits nl-e5` **failed** as it
  must: "units taken 469 and made 118; the output is not that of a clean build". That key is gone.
- With the real key the self-build is byte-identical to the reference for the base, no edit, nl-e1,
  nl-e5, x12-e4 and x13-e11. Pool units found: 32, 32, 31, 0 and 31 for the last five.
- The CACHE line is now `hits= misses= pool= damaged= noFragment= written= unwritten= unread=`.
  `pool` is a part of `hits`, and is counted under `verify` too. Hits and misses include the 32 pool
  units, so the compiler has 586 units there and 554 on the UNITS line.
- "encoding" on nl-e1: 465 ms before, 25 ms after. With no edit: 1 ms.

**FP3.** As designed. `openCache` reads the manifest through a new `StoreSweep.readNamed`, and its
time counts as "cache lookup". Each of a unit's two files is judged on its own: a fragment that the
manifest names keeps its time even if the unit's key is new.
- "cache lookup" on nl-e1: 613 ms for 554 units before, 384 ms for 586 after. With no edit: 345 ms.
- `check-store-sweep.py` passes, optimized and dev. The changed parts were seen to fail: `refresh` on
  the compiler of before this part, and `limit` on one built with the manifest's time left out of
  `StoreSweep`.
- If a manifest is lost, the files it named have only their own time, and those that are old go with
  the next sweep. The design did not mention this. It costs a slower build and nothing else.

**FP4. Entry points share little.** The second build of each pair, into the store of the first:

| First, then second | Units of specs found | Pool units found |
|---|---|---|
| The compiler: `Terminal/Main`, then `API/Main` (its other program, 23,834 of 45,579 specs) | 65 of 336 (19 %) | 0 of 32 |
| `test/elm`: eleven programs, one after the other | 0 in each of the ten later builds | 0 to 4 |

A unit holds the specs of one module that the program needs, so two programs share a unit only when
they need the same ones. For decision 1 this means that a pack for each entry point would lose little.

**Deviations.**
- `cacheFormatVersion` stays 1. The step that raises it is FP6. What a slice covers did not change,
  and the stamp tells the new compiler from the old one in any case.
- In `check-store-sweep.py`, `grace` builds one more edit (`union`), because `target` and
  `annotation` give the same program in development mode.
- Of FP9, what belongs to FP1 to FP3 is done: CGEN_114, CGEN_118 (4), `docs/options.md`,
  `Config.CacheLimits` and the docstrings.

**Measured for the record (2026-12-26).** One run each on an idle machine (Intel Xeon 6521P, 24 CPUs,
15 GB RAM, container), against a compiler of the tree before this part; the table is in
`benchmarks/incremental-build-baseline.md`. `elm-tests` passes, 23,747 of 23,747.

| | Before | After FP1 to FP4 | The gate's estimate |
|---|---|---|---|
| "encoding", nothing changed | 0.46 s | 0.00 s | under 0.1 s |
| "cache lookup", nothing changed | 0.59 s | 0.39 s | about 0.3 s |
| "cache lookup", nl-e1 | 0.53 s | 0.37 s | |
| Store sweep, nl-e1 | 0.11 s | 0.13 s | |
| Wall, nothing changed | 19.4 s | 18.4 s | |
| Wall, nl-e1 | 21.9 s | 21.0 s | |

**What is left for the pack (FP5 to FP9).** By the gates' own estimates the pack would take "cache
lookup" from 0.39 s to about 0.2 s and the sweep after nl-e1 from 0.13 s to under 0.05 s: about
0.25 s of a 21 s build. The sweep was already 0.11 s before this part, not the 421 ms the gate table
has.

**Checks at the plan's end (2026-12-26).**
- `CACHE_ECO=<compiler of this tree> cmake --build build --target unit-cache`: PASS in all six parts (verify
  and on, optimized and dev, and the sweep in both).
- The frozen source of the compiler after each of the 27 edits: all bundles equal those of clean builds by
  the compiler of before the series (`local-dev/incremental-dev/logs/tier2-p09.txt`).
- `state-file` was not run for this part: part 04 had already changed `check-state-file.py` to read counts
  that only its compiler prints. It is run with part 04.

**Owed.** The gates in `remaining` above. Of `unit-cache`, these parts were run by hand and pass:
`--mode on --edits` optimized (2 programs) and dev (1), `--mode verify` optimized (1), and the sweep in both
modes.

**The corpus gate (2026-12-27, the coordinator).** With a native compiler of the tree as it was after parts 01,
02, 03, 08, 09 (FP1 to FP4) and 04: `check-incremental-build.py --edits all --state-file` passes for all 27
edits (bundle and state file equal those of a clean build), and `--replay 20` passes all 20 steps
(`local-dev/incremental-dev/logs/gate-incr-edits-p04.txt`, `gate-incr-replay-p04.txt`).

## Risks and open decisions

| Risk | What catches it |
|---|---|
| A descriptor changes and its `shape` does not | `shape` has 52 bits, so about one chance in 2^52 for each changed descriptor. A new attribute added after `shape` is computed would be missed: FP1's check that `shape` is the hash of the whole emitted op, and `verify` mode after an edit |
| The pack grows: three builds that share nothing are up to 84 MB, all read on every build | FP8 records the size after x12-e4, which changes the most. The limit is 512 MB |
| Memory at the write is several packs: the old payload, which its slices keep alive, the inner pack of fragments, the outer pack and the entry. About 110 MB at 28 MB a pack, three times that at 84 MB (E) | FP8 records the peak. It is small beside the build's |
| A build that dies in the middle stores none of its units; today it stores those it finished | Accepted: the next build makes them |
| Many entry points in one project, such as test programs, fill the store with copies | FP4 measures the sharing. The limit removes the packs used longest ago |
| The slow lookups of nl-e1 to nl-e3 are not from file access, and stay | FP8 measures nl-e1. The estimate of 0.4 s does not count on them |

**Decisions for the user.**
1. **Entry points no longer share units.** I recommend accepting it, unless FP4 finds that a second
   entry point takes most of its units from the first. Then stop at FP3, or let a build
   with no pack of its own start from the newest other pack of its stamp. That is not small: a pack's
   name is a hash and its folder also has the state files, so packs would need a folder or extension
   of their own, which `filesOf` and `removeStampDirectory` must then list.
2. **Three generations in the pack, and no grace period for units.** I recommend three, as the
   manifest has today.
3. **Whether to build the pack at all.** The pool (FP1, FP2) and FP3 are small, touch no file format
   and lose almost nothing. The pack then adds about 0.1 s of lookup, 0.1 to 0.4 s of sweep after an
   edit and at least 0.5 s with an empty cache (E). I recommend doing FP1 to FP4 first and building
   the pack only if those numbers hold and FP4 finds little sharing.

**Decided (user, 2026-12-26):** decision 3 as recommended. FP1 to FP4 are done first, and whether
to build the pack (FP5 to FP7) is decided after they are measured. Decisions 1 and 2 apply only if
the pack is built, and stay open until then.

## Not in this plan

- Smaller output units. With a pack they stop costing file time, but they gain only on two of the
  27 edits, and each unit also costs the back end up to three entries (JITC_008).
- Skipping the generation of descriptor ops, or of the link unit.
- The slices, 2.2 s and the largest part of the MLIR phase (part 05 changes what they cover, not
  their cost).
- The state file (part 04), the stamp's executable hash (part 08), and the back end's store of
  lowered fragments (JITC_008, `incremental-front-end-06-back-end-chain.md`).
