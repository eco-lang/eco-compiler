---
status: partial
updated: 2026-12-27
remaining: "Built; neither stop rule of SF5 fires; passes the plan's gates (elm-tests, the state-file target, incremental-build --edits all --state-file and --replay 20). Owed, on the user's go: full, the bootstrap, heap-validate."
---

# Part 04: the state file in sections

Part of `incremental-build-costs-00-master.md`.

## Aim

The solver's state file is one table of strings and types with 57,127 specs that point into it by
position. When one record changes, the whole file (19.5 MB) is numbered and encoded again, which
costs 2.2 to 2.6 s after nearly every edit. After this plan the file is still one file, but it has
a self-contained section for each home module. A section whose module has the same specs, all taken
from the file, is copied as bytes.

## What we know

Machine: Intel Xeon 6521P, 24 CPUs, 15 GB RAM, container. Single runs. Compiler self-build,
`--optimize`, with the 27 edits of `test/incremental/edits/MANIFEST.tsv`.
M = measured, R = read from code, E = estimated. Paths are under `compiler/src/` unless they have
another root. `SpecState.elm`, `SpecCodec.elm` and `Monomorphize.elm` are in
`Compiler/Monomorphize/Solver/`.

| Finding | |
|---|---|
| "state file: write" takes 2.2 to 2.6 s for nearly every edit that changes a record, 5 to 61 ms when none changed, 5.2 s with no file | M |
| "state file: load" takes 1.8 to 1.9 s in every build that has a file | M |
| The write, in a profile: heads 0.57 s, copying records 0.6 s, encoding 0.84 s; the rest is spread out | M |
| The load, in a profile: parsing about 0.7 s, rows 0.6 s, filing specs 0.7 s, checking records 0.2 s | M |
| The file: 19,462,157 bytes; 57,127 specs 12.68 MB (node blobs 7.25 MB of it), 422,193 rows 5.31 MB, 45,253 strings 1.48 MB | M |
| The same content in sections by home module: 411 sections, 23.35 MB (+20 %), 582,889 rows (+38 %), 40,757 references to a spec of another section; the largest section is `List`, 3.78 MB. This is a count over the parsed file, with 16 bytes for each such reference | M |
| Sections of at most 256 specs: 620 sections, 30.4 MB, 936,269 rows | M |
| nl-e1 changes 6 records in 3 sections, which hold 2.7 % of the bytes; nl-e5 changes 5 records in 2 sections, 0.4 % (both files compared) | M |
| Over the 27 edits the changed sections hold a median 0.2 %, a mean 5 % and at most 44 % of the bytes. A proxy that overstates: for nl-e5 it says 44 % where the files say 0.4 % | E |
| The blob of a record is independent of the tables: it points into the record's own lists (`copyBody`, `SpecState.elm:1118`, leaves it as it is) | R |
| The filing key of a spec is a hash of its global and its filing type, two numbers below 2^52 (`MonoKeys.specKey`, `MonoKeys.elm:622`) | R |

**What was not shown.** Nothing of this layout was built. The sizes come from a script that cut up
a real file. The times after the change are estimates: the write falls from 2.4 s to about 0.3 s,
and the load rises by about 0.4 s, in proportion to the rows. That leaves out two new costs of the
load: a `Dict` of 57,127 keys, and resolving 40,757 outside keys. So an edit like nl-e1 gains about
1.6 s net, and **a build with no changed record gets about 0.4 s slower**. Step SF5 measures both
and has a stop rule.

## Design

### Why not a shared table

A shared table of strings and rows is what the file has today, and it is what makes one change
touch everything. Rows are numbered in the order they are first met, so one new row moves the
numbers of all rows after it, and every record that points at them must be written again.

Numbers that do not move would have to depend on what earlier builds wrote: new rows at the end,
unused ones left in place. Then a warm build and a clean build of the same source would write
different files. MONO_043 (3) forbids that, and the check that rests on it (`same_file` in
`test/scripts/check-state-file.py:132`) is the strongest test the file has. Rows named by a hash
would keep the rule but cost 16 bytes for each of several references per record, and a lookup for
each. A section with its own table costs 20 % more bytes and keeps the rule.

### The layout, format version 2

    version (2), entry
    section count, then for each section: home, byte length
    the sections, one after the other

- **Home.** `author/project/Module` for `Mono.Global`, and the empty string for `Mono.Accessor`.
  Sections are in ascending order of home. A section with no specs is not written.
- **A section**, in today's encodings (`stringE`, `Codec.listE`, `Codec.rowEncoder`, `hashE`):
  strings; rows; outside keys; spec count; specs.
- **Specs** of a section are in today's order: name of the global, then key. Heads are numbered
  before bodies, as in `write` (`SpecState.elm:893`). The names flag and the static-hash flag of
  `encode` (`:315`) start afresh in each section.
- **References.** `body.specs` keeps one numbering: an index below the section's spec count is a
  spec of the section, and `count + j` is entry `j` of the outside keys. An outside key is the
  filing key of a spec in another section (16 bytes). The keys are listed in the order the bodies
  first name them.
- **Tables.** Each section starts from `Codec.emptyTables` (`SpecCodec.elm:172`), so it repeats the
  six fixed rows, and the memos `typeOf`, `memberOf` and `familyOf` start empty. Only `keys` is
  passed on from one section to the next.

A section is then a function of its module's own specs, their records and the filing keys they
name. No position in another section occurs in it.

### The types in `SpecState.elm`

| Today | After |
|---|---|
| `File` = entry, strings, rows, specs (`:227`) | `File` = `{ entry : String, sections : List ( String, Bytes ) }`: cut, not decoded |
| | `Section` = `{ strings, rows, outside : List ( Int, Int ), specs : List Stored }`, with `encodeSection` and `parseSection` |
| `encode`, `parse` (`:315`, `:396`) | write and cut the outer layout only |
| `Warm` (`:512`): one `strings`, `rows`, `vals`, `specs`, `specOf` | one record of those for each section, with its home, its bytes, the ids of its body-less specs and its number of records. `filed` and `usable` lead to a pair (section, index). `specOf` of a section covers its own specs and then its outside keys |
| `Written` (`:843`): one `file`, `tables`, `specIds` | the same for each section that was made; a copied section is only its bytes |

`install` (`:747`), `checkRecord` (`:672`), `copyRows` and `copyStrings` keep their logic and get
the arrays of one section. `copyBody` (`:1118`) and `newBody` (`:1076`) change: today they find a
spec's index in the fixed `indexOf`, but an outside key gets its number when a body first names it.
So a spec of another section is looked up in, or added to, the section's outside list, with its key
from `MonoKeys.specKey`. `Filling` (`:857`) gets that list: `outsideOf : Dict Int Int`, the keys
newest first, and their count. `Written` keeps it for each made section, with `specIds` covering the
section's specs and then its outside specs. `Filling.table`, `encoded` and `taken` pass from one
section to the next; `t` (except `keys`), `rowMap`, `stringMap` and the outside list start afresh. A
record's home never changes, so a record is only ever copied from the old section of the same home,
and one `rowMap` and one `stringMap` per section are enough.

### Loading

1. Cut the file. Decode each section. If one cannot be decoded, the whole file counts as no file,
   as today.
2. For each section, import its rows (`importRows`, `:613`) and file its own specs (`fileSpec`,
   `:628`).
3. Build one `Dict` from filing key to `SpecId` over the specs of all sections. If two specs of the
   file have the same key, `load` returns `Nothing`: a reference by key would not say which is
   meant. The file is then no file, and since the build would write the same one again, every later
   build would be cold without a word. So `load` says why it refused, and the STATE line gets
   `duplicateKeys`, in `on` and `verify` mode. Then resolve the outside keys; one that is not there
   becomes -1, which is what an unreadable spec is today, so a record that names it does not hold
   (`badNames`).
4. Check the records as today.

**A lazy load is out of scope.** Representation, inlining and global optimization read every node,
so every blob is needed. Part 05 of `incremental-front-end` built the variant that leaves nodes out
(S15c); it was slower and is not merged. The byte lengths in the index allow a lazy load later
without another format.

### When a section is unchanged

`write` first finds the members of each home, from data it already has:
- the live specs, by home;
- the specs that are not live but are named by a write of a live spec (`named`, inside `write`).
  They have a head and no record. **The write can come from a spec of another module**, so looking
  at the section's own live specs is not enough. Such a spec is rare: it stays without a record only
   when the call that named it is not in the finished node, for example because it came from a
   discarded saturation pass (`specializeNodeSaturating`, `Monomorphize.elm:5503`). None was found in
   16 state files with 173,241 specs, the compiler's among them (M).

The old section of a home is copied when all of these hold:
1. every live spec of the home is taken (`isTaken`, `:733`);
2. their number is the number of records in the old section;
3. the set of named specs without a record is the set of the old section's body-less specs, and
   none of those is -1.

Otherwise the section is made: heads, then each body copied (`copyBody`) or new (`newBody`,
`:1076`), then encoded. Filing keys are computed only for the members of such sections and the
specs they name. A home with no member gets no section.

**Why this is sound.** (1) and (2) say that the set of records is the same, and (3) that the set of
heads is. A taken record has the hashes, lists and blob it had, so what `write` would make from it
is what it was made from. The order depends on names and keys, which are the same. The outside keys
are keys of specs that the records name, and a record that holds names the same specs. This is the
argument that already lets `unchanged` (`:833`) leave the whole file alone, applied to one section.
`unchanged` stays as the quick test for "write nothing".

### What `verify` checks

Today `verify` mode translates everything, writes from nothing, compares the old records that hold
with the new ones, and reads the new file back (`stageStateVerify`, `Monomorphize.elm:742`). It
never takes the copying path. With sections that would leave the new decision untested.

So `verify` gets a third check: it runs the test above against the old file, where "taken" means
"the record holds" and `named` comes from this run's own writes, and requires that **the bytes of
every old section that would be copied equal those of the section made from nothing**. The two
are compared by `Eco.Hash.bytes128`, as `differences` (`:1324`) does with blobs: `==` on `Bytes` is
always true on JavaScript, where the unit tests run. A difference fails the build and names the
home, as a wrong record does. The STATE line gets `staleSections`, and `sameSections`: the old
sections that would be copied and are equal. Without the second count a test that never copies
anything would pass.

The existing checks go by section: `verify` (`:1250`) renumbers an old record into the made section
of its home, starting from that section's tables and outside list, or equal records would compare as
different. `readBack` (`:1379`) reads each made section with its own tables, and turns `body.specs`
into `SpecId`s through the longer `specIds`. Its `List.filterMap` drops an index it does not find
without a word; such an index must count as `unread`.

### Invariants

- **MONO_043** is amended. Proposed text, after (3): "(3a) The file has one section for each home
  module. A section holds its own strings, rows and specs and names a spec of another section by
  its filing key, so its bytes are a function of the module's own specs, their records and those
  keys. A build copies a section's bytes when the module's live specs are those with a record in
  it, each taken from it, and the specs it lists without a record are those that a write of any
  live spec names. It must then be the section a build from nothing writes. verify compares the two
  (staleSections=0)."
- **MONO_040, MONO_042** are what (3a) rests on. They do not change.
- **MONO_044** (the definitions file) and **MONO_045** are not touched. The definitions file keeps
  its layout: it is 1.4 MB and is written only when a module's facts changed.

**Version.** `formatVersion` (`SpecState.elm:272`) goes from 1 to 2. `parse` refuses any other
number, so an old file counts as no file, the build translates everything once and writes a new
one. In practice an old file is not met at all, because the store's directory is named by a stamp
that holds the compiler's executable hash (`Slices.stamp`, `GenerateMlir/Slices.elm:123`). The
sweep removes the old stamp as it does today.

## Steps

Every build uses `--optimize`. "The new compiler" is the working tree compiled to an executable by
the bootstrapped `eco`.

- **SF1. A test that `verify` misses today.** In
  `compiler/tests/Compiler/Monomorphize/Solver/SpecStateTest.elm`, add "verify: a file that a clean
  build would not write". It takes the file of `before`, adds a string that nothing uses (`parse`,
  append to `strings`, `encode`), and runs `CacheVerify` on `before` again. Every record holds, so
  today the run succeeds, although an `on` build would leave that file in place. Expected: an `Err`
  that contains `MONO_043`. Run it to show that it fails, with the manual command for `elm-test-rs`
  in `CLAUDE.md` or the target `elm-tests`. Then make it pass: in `stageStateVerify`
  (`Monomorphize.elm:742`), when `SpecState.unchanged` says the old file would be kept, its bytes
  must be the new file's. Compare `Eco.Hash.bytes128` of the two; `==` on `Bytes` is always true in
  these tests.
  Check: the new test passes and the other tests of the file still do.

- **SF2. The layout, with every section made anew.** `File`, `Section`, `encode`, `parse`,
  `encodeSection`, `parseSection`, `Warm`, `load`, `install`, `write`, `Written`, `Filling`,
  `copyBody`, `newBody`, `verify` and `readBack` in `SpecState.elm`; `formatVersion` 2; the callers
  `stageLoad` (`Monomorphize.elm:456`), `stageState` (`:614`), `fileCounts` (`:723`, sums over the
  sections) and `stageStateVerify` (`:742`). No section is copied yet.
  SF1's test changes with `File`: it cuts the file, takes one section through `parseSection`,
  appends the unused string, and puts it back with `encodeSection` and `encode`. `Section`,
  `encodeSection` and `parseSection` are exposed for it.
  Tests in `SpecStateTest.elm`: "file: round trip" also requires `encodeSection` of `parseSection`
  to give each section back; "file: cut short" stays as it is. Add a record accessor used as a
  function to `before` and `after`, so that the file has two sections and a reference from one to
  the other, and a test that says so. Add "two specs under one key": a file made with a section
  twice is not used, and `duplicateKeys` is above 0.
  Check: `elm-tests`; `STATE_ECO=<new compiler> cmake --build build --target state-file`
  (`test/CMakeLists.txt:801`), which compares output and file bytes cold, warm, shuffled, damaged
  and after each edit of `test/read-set/edits.json`. Measure the load once on the base. If it is
  more than 0.6 s slower than today, stop here: the load does not get faster later.

- **SF3. Copying unchanged sections, and the check in `verify`.** The test of "When a section is
  unchanged" in `write`; the comparison in `stageStateVerify`; the counts `sections`, `copied`,
  `staleSections` and `sameSections` on the STATE line (`sections` and `copied` from `fileCounts`,
  the other two from `verify`). Add these tests to `SpecStateTest.elm`:
  - "a section is copied": after an edit that leaves one section alone, `copied` is above 0 and the
    file is that of a run from nothing;
  - "verify: a section that would be copied and is not the one made": an unused string in one
    section, with the program edited in the other, so that the whole-file test of SF1 does not see
    it;
  - "a section with a spec that no write names": the case of condition 3, with a forged file, since
    no state file seen so far has a spec without a record. Take the file of `before` and add to one
    section a spec with `body = Nothing`: a new name in that home, the filing row of a spec of that
    section, a key of its own. Run `CacheOn` with the program edited in the other section. The
    forged section must not be copied, and the file must be that of a run from nothing. Leave
    condition 3 out once to see this test fail.

  In `test/scripts/check-state-file.py`, `VERIFIED` (`:138`) also requires `staleSections` to be 0.
  `edits` (`:204`) requires `sameSections` above 0 in at least one `verify` build and `copied` above
  0 in at least one `on` build. `copied` is absent when no file was written, so read it with
  `c.get`.
  Check: `elm-tests`, `state-file`.

- **SF4. Clean equals incremental on the 27 edits.** Requires part 01's SI2, whose `Gate.compare`
  this step extends, and comes after SI3 and SI4. Before them an incremental build can use a stale
  module artifact, and the two state files can differ for a reason that is not this plan's.
  `python3 test/scripts/check-incremental-build.py --eco <new compiler> --out <dir> --edits all`
  compares each edit's build on the caches of the base with part 01's clean build (step SI2): without
  `eco-stuff`, and with `caches-off.json`. Run before SI2, the clean build would take module
  artifacts from the incremental one, and equal output would not show that those are right.
  That covers the output, not the state file. So add an option `--state-file`:
  - after the incremental build, keep the state file's payload;
  - after the clean build, while `eco-stuff` is still out of the way, remove what the clean build
    made and build once more from nothing with `{"names":{"specState":"on","unitCache":"off"}}`.
    Keep that payload, clean up as SI2 does, and compare the two.

  The state file is the `.ecuk` entry of kind 2 (the third field of the header, `Store.encodeEntry`,
  `Compiler/GenerateMlir/Store.elm:271`) whose payload does not start with the string `definitions 1`
  (the test in `check-state-file.py:127`). The definitions file has kind 2 as well.
  Then build nl-e1, nl-e5 and x12-e4 by hand on the base's caches, once each, with `--config` and
  `{"names":{"specState":"verify"}}`. The script has no option for that. The setting has no token in
  `Config.hash`, so the build finds the same store.
  Check: 27 of 27 equal in both; `wrong`, `staleSections`, `differ` and `unread` 0; `sameSections`
  above 0; `duplicateKeys` absent or 0 in every build.

- **SF5. Measure, once.** Base, no edit, nl-e1, nl-e5, x12-e4 and x13-e7, each once with `--stats`,
  against the numbers in "What we know". Record in this plan: load, write, `copied`, file size,
  peak memory, and the write with no file (5.2 s today; 38 % more rows are made then).
  **Stop rule:** if nl-e1 gains less than 1.0 s over load and write together, or a build with no
  edit loses more than 0.6 s, stop and report before going on.

- **SF6. Records.** MONO_043 in `design_docs/invariants.csv` as above; the module docstrings
  of `SpecState.elm` and of `SpecCodec.elm`, which speaks of one table for the whole file (`:21`) and
  of the file's tables (`:31`); the status of this plan.

## Gates

| Gate | Condition |
|---|---|
| SF4 | 27 of 27 edits: output and state file equal those of a clean build (SI2) |
| `state-file`, optimized and dev | PASS, with `staleSections` 0 and `sameSections` above 0 |
| Saving | nl-e1: load and write together 1.6 s less than the 4.2 s of today (E), at least 1.0 s |
| Cost | a build with no edit: at most 0.6 s more (0.4 s expected) |

Owed at the end, on the user's go: `cmake --build build --target full`, `bootstrap`, and the
`build-validate` run.

## Risks and open decisions

| Risk | What catches it |
|---|---|
| A section is copied although it is stale: its records are right, but its set of specs is not | For condition 3, the forged file of SF3 and nothing else: no real file seen has such a spec. For the rest, `staleSections` in `verify`, `same_file` after every edit in `state-file`, and SF4's comparison of state files |
| A reference by key leads to another spec with the same key | A key has 104 bits. `load` refuses a file with two specs under one key, and `duplicateKeys` shows it. Two specs that share a key and are not both in the file would not be seen; today's file has that exposure too, in its sort order and in the stored `specKeys` |
| Specs get their `SpecId`s in another order than today | MONO_043 (3): neither file nor output may depend on it. The shuffled runs of `state-file` check it |
| The bytes of the old file stay in memory through the work loop, at most 23 MB | SF5 records the peak. A long `BD.bytes` is a slice of the whole file and a short one a copy (`Elm_Kernel_Bytes_read_bytes`, `elm-kernel/src/bytes/BytesExports.cpp:588`), so today's blobs may hold it already; not checked |
| The load costs more than 0.4 s | SF5's stop rule |

**Decision for the user: is a build with no changed record allowed to be 0.4 s slower?** I recommend
yes, since a build after an edit is the common case and gains about 1.6 s. If the answer is no, the
plan should wait until something makes the load cheaper.

**Decided (user, 2026-12-26):** yes, it is allowed.

## As built (2026-12-26)

SF1 to SF4 and SF6 are in the tree. SF5 has indicative figures only, below.

**Indicative figures** (Intel Xeon 6521P, 24 CPUs, 15 GB RAM, container, one run each, started with
the one-minute load below 1.0). "Before" is `eco-p09`, the compiler without this part, measured by
the coordinator. No memory figure of that compiler was compared.

| Build | Load | Write | Copied of 411 | File | Peak memory |
|---|---|---|---|---|---|
| before: no edit | 1.9 s | 0.00 s | | | |
| before: nl-e1 | 1.9 s | 2.2 s | | | |
| before: no file | | 5.4 s | | | |
| SF2, no section copied: no edit | 2.4 s | 4 ms | | | 2.39 GB |
| SF2, no section copied: nl-e1 | 2.4 s | 1.9 s | 0 | 21.43 MB | 3.21 GB |
| no file | | 4.8 s | 0 | 21.43 MB | 7.48 GB |
| no edit | 2.7 s | 5 ms | | | 2.40 GB |
| nl-e1 | 2.3 s | 126 ms | 408 | 21.43 MB | 2.34 GB |
| nl-e5 | 2.3 s | 85 ms | 409 | 21.43 MB | 3.02 GB |
| x12-e4 | 2.2 s | 1.5 s | 372 | 21.43 MB | 3.19 GB |
| x13-e7 | 2.4 s | 86 ms | 409 | 21.43 MB | 5.05 GB |

- SF2's rule (at most 0.6 s more load): met, 0.5 s.
- SF5's first rule (nl-e1 gains at least 1.0 s): met, 4.1 s to 2.4 s, 1.7 s.
- SF5's second rule (no edit loses at most 0.6 s): **the one run is over it, 0.8 s.** That run was
  slower than SF2's in almost every phase, also those that this part does not touch (representation
  2.0 to 2.2 s, MLIR codegen 3.5 to 4.0 s), and the four builds after an edit loaded in 2.2 to
  2.4 s. The run was not repeated and nothing was tuned. The measurement for the record decides.

**Deviations.**
- `load` returns a `Result` with the reason of a refusal (`Refusal`), from which `duplicateKeys`
  comes. On the STATE line it is there when no file was used, and absent when one was.
- `Filling` has one `indexOf` for the section's specs and the outside specs named so far, in place
  of an `outsideOf` beside a fixed `indexOf`. The numbering is the one of the design.
- Accessors, and the specs of the core packages, are in the file of the unit tests' small program
  already without an added record accessor; `vs` was added so that `TestMod` surely names a spec of
  the accessors' section.
- `verify` takes the state that the old file was loaded into, for the filing keys of old specs.
- SF2 was checked with the copying switched off in the finished code, not as a separate change.

**Checked.** The light tier only: `SpecStateTest` (16 tests), `check-state-file.py --edits`
(optimized after SF2, optimized and dev after SF3), the bundles of the four edits above, and
`verify` builds of nl-e1, nl-e5 and x12-e4 (`wrong`, `staleSections`, `differ` and `unread` 0,
`sameSections` 408, 409 and 372). The state file against that of a clean build: equal for nl-e1
(`check-incremental-build.py --edits nl-e1 --state-file`), and `check-definitions.py --build
optimized` passes. In MONO_043 a `;` inside the text, which added a column, became a dash.

**Measured for the record (2026-12-26, the coordinator).** One run each on an idle machine (the same
machine), against the compiler without this part; the table is in
`benchmarks/incremental-build-baseline.md`. `elm-tests` passes, 23,754 of 23,754.

| Build | Load, before | Load, now | Write, before | Write, now | Wall, before | Wall, now |
|---|---|---|---|---|---|---|
| No edit (two runs each) | 1.9 s | 2.3 s | 0.00 s | 0.00 s | 18.4, 18.4 s | 18.7, 18.8 s |
| nl-e1 | 1.9 s | 2.4 s | 2.2 s | 0.14 s | 21.0 s | 19.4 s |

**The stop rules do not fire.** nl-e1 gains 1.6 s over load and write together (at least 1.0 s was
required), and a build with no edit loses 0.4 s (at most 0.6 s). The 0.8 s of the implementer's one
run was a slow run: it did not repeat in two runs on an idle machine.

**The corpus gate (2026-12-27, the coordinator).** With a native compiler of the tree as it was after parts 01,
02, 03, 08, 09 (FP1 to FP4) and 04: `check-incremental-build.py --edits all --state-file` passes for all 27
edits (bundle and state file equal those of a clean build), and `--replay 20` passes all 20 steps
(`local-dev/incremental-dev/logs/gate-incr-edits-p04.txt`, `gate-incr-replay-p04.txt`).

## Not in this plan

- A lazy load, or leaving nodes out.
- Finer sections. At 256 specs a section the rows double, which every load pays, to save part of a
  write that is already small.
- One file per section: 411 small files cost more to open than one file of 23 MB costs to write.
- The definitions file.
- The store's other files and the sweep (part 09). The state file stays one entry of kind
  `StateEntry` under the same key, so neither plan waits for the other.
