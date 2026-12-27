---
status: partial
updated: 2026-12-27
remaining: "Built and passes the plan's gates (incremental-build --edits all and --replay 20 with the series as built, elm-tests, run-compiler-io-tests); the timings are recorded. Owed, on the user's go: full, the bootstrap, heap-validate."
---

# Part 07: content-hashed sources

Part of `incremental-build-costs-00-master.md`.

## Aim

Today the front end decides that a source file is unchanged from its modification time and its
absolute path. So some real changes are missed, and some builds compile every module although
nothing changed. After this part the decision is made from the contents of the files alone, for the
project's modules, for `elm.json` and for linked local packages. The one option that decides how a
module is compiled and was not recorded, `--kernel-package`, is part 01's (SI3).

The case is correctness, and avoided full recompiles. It is not the speed of an ordinary edit.

## What we know

M = measured, R = read in the code, E = estimated. Machine: Intel Xeon 6521P, 24 CPUs, 15 GB RAM,
container; single runs. The behaviour table is from small test projects.

### What is compared today (R)

| Input | Compared | Where |
|---|---|---|
| A module of the project | absolute path and modification time in ms | `crawlWithTime`, `Builder/Build.elm:958` |
| `elm.json` | modification time in ms | `handleCachedDetailsWithFingerprint`, `Builder/Deps/Details.elm:646` |
| A local package (`--local-package`, or bundled) | path, size and modification time of `elm.json` and each file under `src/`, hashed to 2 × 26 bits | `fingerprintPackageSource`, `Builder/File.elm:330` |

### What goes wrong

| Case | Result today (M) |
|---|---|
| A module gets other contents and the same modification time | **stale**, whether or not the size changed |
| A module is changed twice within one millisecond | **stale** |
| A local package's file gets other contents, the same size and time | **stale** |
| A module is touched, or edited and changed back before the next build | 1 module compiled, the same output |
| `elm.json` is touched | every module compiled |
| The project is copied or moved with its `eco-stuff` | every module compiled, the same output |

Equal times come from file systems with 1 s or 2 s resolution, from some network file systems, and
from tools that set fixed times, such as Nix and reproducible archives (E: none was tried).

Compiling every module costs 27.2 s for the compiler, against 2.3 s for the same phase after a small
edit (M).

The two 26-bit hashes of a fingerprint are worth one. `stringWithSeed` is linear modulo 2^26, so for
texts of equal length the second hash is the first plus a constant. Among 300,000 variants of one
list there were 669 colliding pairs; 26 bits predict 671 (M).

### What hashing costs (M, the C++ `bytes128` on the same files)

| Files | Read, in the page cache | Read, first time | Hash |
|---|---|---|---|
| 341 `.elm` files of the compiler, 10.5 MB | 4.6 ms | 253 ms | 5.6 to 6.6 ms |
| 2 local packages, 210 files, 3.0 MB | 1 ms | 92 ms | 1.0 to 1.3 ms |

Asking for the 341 times alone takes 0.7 ms.

The compiler reads through Elm tasks, one file operation after another, and that costs more than the
C++ figures (M, a native Elm program on the same files):

| Operation | Time |
|---|---|
| Read the 341 modules | 41 to 51 ms |
| Read the 212 files of the two local packages | 34 to 40 ms |
| One `metadata` call for each of the 212 | 16 to 20 ms |

So hashing the modules adds about 50 ms to a build (E). A fingerprint of the two local packages takes
about 70 ms today, with four calls a file, and about 75 ms after this part, with three (E). A warm
native build takes three: `localPackagesFingerprint`, `typedPackageArtifactsExist`
(`Details.elm:680`) and `loadTypedObjects` (:417).

PR #52 was measured on 2026-12-11. Among other things it compared contents. It saved about 0.1 s of
a 41 s self-build in which one module had been touched, with identical output, and was not applied.
That agrees with the tables: contents do not make an ordinary build faster.

## Design

**1. Always hash.** Each source is read and hashed with `Eco.Hash.bytes128` (128 bits). There is no
"same time and size, so skip the read". That would save about 50 ms (E) and keep every stale case in the
table. Stage 1 can use this: the function has a JavaScript twin that gives the same digits, and
`Builder/File.elm` already uses `Eco.Hash`.

**2. The entry holds the hash and no path.** In `LocalData`, `source : String` replaces `time` and
`path`. The path is not made relative but dropped. The crawl finds the file on every build before it
looks at the entry (`findModulePaths`, `Build.elm:912`), so the entry's path is only compared, and
printed in messages. Neither the interface nor the typed graph depends on it: a copied project
compiled every module and gave the same output (M). A module that moves to another source directory
with the same contents is rightly reused. Relative paths would need care that this avoids:
`Utils.fpMakeRelative` compares text prefixes only, and a source directory may lie outside the
project.

The path and time of this build are still needed for error messages, which are sorted by time. They
travel in the crawl's `Status`, not in the entry.

**3. The hash is of the bytes that are compiled.** The crawl reads the file once, hashes the bytes,
and parses those same bytes. A module that is compiled because an import changed is read again
later (`handleCachedDepsStatus`, `Build.elm:1248`, and `recompileIfInterfacesLoaded`, :1325).

If the hash of that second read is not the one the crawl found, the file changed during the build.
The module is compiled from what was read, as today, but its entry gets `source = ""`, which equals no
hash. So the next build reads and parses the file again. Recording either hash would be wrong. The
crawl's does not describe the artifact: changing the file back would reuse the wrong one. The second
read's does not describe `deps`, which are the imports the crawl followed (`recompileCachedModule`,
:1353, copies them from the old entry): if one of them is deleted later, the crawl still looks for it,
and `toImportErrors` crashes because the text has no such import.

**4. `elm.json`.** `DetailsData.time` becomes `outlineHash : String`, of the file's bytes. `load` reads
`elm.json` once. It hashes those bytes and passes the text on to `generate`, which parses that text and
does not read the file again. With a second read, a file that changed in between and was then changed
back would match a `d.dat` that holds the dependencies of the text in the middle. Times hid this, as
going back gives a new time.

**5. Local packages.** The fingerprint becomes `v2:<files>:<32 hex digits>`, the `bytes128` of the
sorted lines `path TAB bytes128-of-contents`. Copies in the package cache are in folders named by
the fingerprint (`Stuff.package`, `Builder/Stuff.elm:331`), so `v2` folders are made beside the
`v1` ones, and `removeOldLocalCopies` removes those after 30 days.

The same care is needed when the source of a package (its _seed_) changes while it is copied, and is
then changed back:

- `fillLocalPackageIfMissing` (`Details.elm:1311`) copies the seed and then fingerprints the seed again.
  With contents, a change undone during the copy would leave no trace, and a wrong copy would count as
  fresh for every project that uses this `ECO_HOME`. It must fingerprint the **copy**. That says
  directly whether the copy is what its folder's name says.
- `d.dat` records the fingerprint that `load` took before the copying, and a build that reuses `d.dat`
  does not look at the copies. So the details record it only if the copies they were built from have
  it. If one has not, they record `"changed"`, which equals no fingerprint, and the next build makes
  the details again.

**This needs the marker of part 01.** With contents compared, taking an edit back makes the module
unchanged again. If the build of the edit was killed, the module's old entry then matches and its
`.ecot` is that of the killed build. With times this was rare, because taking an edit back gives a
new time. The marker `d.building` (part 01, SI4) drops the entries in that case. **Part 01 must land
first.**

**Format.** `detailsFormatVersion` goes from 2 (part 01) to 3. An old `d.dat` fails to decode, and
every module is compiled once. Part 01 owns `interface` and `imports`; part 06 later narrows
`imports` to the names used. Part 01 also owns `kernelPackage` in `DetailsData`, which stays as it is.
This part owns `source` and `outlineHash`.

**Invariant to add** to `design_docs/invariants.csv`:

> `BUILD_002;Builder;ModuleReuse;tested;WHETHER A SOURCE CHANGED IS DECIDED BY ITS CONTENTS. A module's entry in d.dat holds the Eco.Hash.bytes128 of the bytes that were compiled, or the empty string when the file changed between the crawl and the compilation. The details hold that of the elm.json text they were made from. A local package's fingerprint is made from the relative path and content hash of each file, and the details hold it only when the package copies they were made from have it. Modification times, sizes and absolute paths take no part and are not stored. A time is read only to order error messages.;Builder/Build.elm|Builder/Deps/Details.elm|Builder/File.elm`

## Steps

### CH1. Tests that show the stale cases

- Add to `test/scripts/incremental-check.test.js` (made and wired by part 01, SI1), setting times
  with `fs.utimesSync`:
  - (a) other contents, same size and time;
  - (b) the same for a file of a `--local-package`;
  - (c) a touched module, an edit made and taken back with no build in between, and a touched
    `elm.json` compile nothing. An edit that was built and then taken back compiles exactly that one
    module, and the output is that of the first build;
  - (d) a copy of the project folder, with its times, compiles nothing in another place;
  - (e) a module moved to another source directory with the same contents compiles nothing.
- The letters are this part's; part 01 has its own cases (a) to (e) in the same file.
- (a) compares the output with a build that starts without `eco-stuff`. (b) compares it with a build
  that starts without `eco-stuff` **and without the package's folder in the test's `ECO_HOME`**
  (`<ECO_HOME>/<version>/packages/<author>/<name>`): the stale copy is there, and a build that lacks
  only `eco-stuff` reuses it (M). (b) also asserts that the outputs before and after the edit differ.
  (c) to (e) compare the modification times of the `.ecot` files.
- (b) runs with `ECO_HOME` set to a copy, as `test/scripts/cli-errors.test.js:230` does, so that no
  test package stays in the user's cache.
- **Check:** run the file once. (a) to (e) fail, except the built edit of (c), which passes today and
  must go on passing: make it a test of its own. Mark the others `todo` with the step that mends them.

### CH2. Reading with a hash

- `Builder/File.elm`: `readHashed : FilePath -> Task Never ( String, Bytes )`, giving the hash of the
  bytes and the bytes. The caller decodes them with `Utf8.decode`, as `readUtf8OrError` (:225) does,
  only when the hash differs from the entry's or the module is compiled.
- **Check:** no test of its own; CH1 (a) covers it at CH3.

### CH3. Module entries

- `Builder/Deps/Details.elm`: `LocalData` (:332), `localEncoder` and `localDecoder` (:3050),
  `detailsFormatVersion` to 3.
- `Builder/Build.elm`:
  - `SCached` and `SChanged` (:842) also carry the path and time of this build.
  - `crawlSinglePath` (:943) reads and hashes the file, then its time. `crawlWithTime` (:958)
    becomes a comparison of `source`. `crawlFile` (:1050) takes the bytes and decodes them, in place
    of reading the file.
  - `checkModule` (:1171) and the functions under it take path and time from the status.
    `handleCachedDepsStatus` and `recompileIfInterfacesLoaded` use `readHashed`.
    `recompileCachedModule` (:1353) takes the crawl's hash and that of this read, and records
    `source = ""` when they differ.
  - Outside roots keep their path and time too: `SOutsideOk`, `crawlRoot` (:2798), `checkRoot`
    (:2878), `compileOutside`. So do the messages about duplicate roots (:1918, :1943).
  - `CompileResultContext` (:1994), `buildRSame` and `buildRNew` carry `source`.
  - The codecs of `Status` (:3296, :3348) follow the types. The module comment (:33 to :57) loses
    path and time.
- **Check:** `elm-tests`; (a), (d), (e) and the first two parts of (c) pass and lose their `todo`.
  The changed file of Design 3 has no test, as it needs an edit in the middle of a build: read the code
  for it in review.

### CH4. `elm.json`

- `Builder/Deps/Details.elm`: `load` (:603), `loadWithTime`, `handleCachedDetails` and
  `handleCachedDetailsWithFingerprint` (:630), `verifyInstall` and `runVerifyInstall` (:558), and
  the chain that passes `File.Time` to the new details: `generate` (:727), `verifyOutline`,
  `verifyPkg`, `verifyApp`, `verifyDependencies`, `finalizeDependencies`,
  `writeVerifiedArtifacts` (:1112). `initEnv` (:788) and `initEnvWithMVar` (:797) take the text.
  `detailsEncoder` and `detailsDecoder` (:2638) change under the
  same format version as CH3, so CH3 and CH4 land together.
- `Builder/Elm/Outline.elm` exposes `parseAndValidateOutline` (:334, the root, then the text), and
  `initEnvWithMVar` calls it in place of `Outline.read`.
- `verifyInstall` (:546) hashes the file: its callers have just written the outline they pass.
- A missing `elm.json` must fail as it does now. `getTime` and `readUtf8` both crash the program on
  a missing file.
- `File.Time` and its codecs stay: `ModuleError` and the codecs of `Status` use them.
- **Check:** the last part of (c) passes. A changed dependency in `elm.json` still makes new
  details.

### CH5. Local packages

- `Builder/File.elm`: `fingerprintPackageSource` (:330) and `fingerprintPath` (:360). Read raw bytes
  and not text: a package's `src/` can hold files that are not UTF-8.
- `Builder/Deps/Details.elm:1327` fingerprints the copy, not the seed. For that `copyPath`
  (`File.elm:401`) must copy raw bytes and not UTF-8 text. Otherwise a file that is not UTF-8 would
  never match, and the package would be copied on every build that makes new details. Read and write the
  bytes; `FileSystem.copyFile` would also copy the source's mode.
- `verifyDependencies` (`Details.elm:1041`), after `verifyAllDeps`: for each local package in the
  solution, compare the `eco-local-fingerprint` of its copy with the fingerprint that
  `localPackagesFingerprint` (:695) put into `localFingerprint`. If one differs, pass `"changed"` on to
  `finalizeDependencies`.
- The docstrings of `copyPackageSource`, `copyPath`, `seedLocalPackage`, `removeStaleLocalCopy` and
  `DetailsData` change with it. `localPackagesFingerprint`, `Stuff.getPackageCache` (:306) and
  `Stuff.package` (:331) need no change.
- A warm native build fingerprints the packages three times, at about 70 ms each for the compiler's
  two, today and after this part (E). Taking it once and passing the `PackageCache` on would save about
  0.15 s; that is not done here.
- **Check:** (b) passes. Touching a file of a local package makes no new folder in the package
  cache. A seed that changes during the copy has no test; read the code for it in review.

### CH6. Corpus, invariant, comments

- Add `BUILD_002`. Correct the comments that speak of modification times: `Builder/File.elm:21` and `:315`;
  `Details.elm:257`, `:320`, `:536`, `:555`, `:586` and `:609`; `Build.elm:816`, `:940` and `:953`.
- `design_docs/theory/compiler/build-driver.md:43` ("path, mtime or docs need differ") and `:57`
  ("restoring an older file still forces a parse") become false: correct them.
- `test/scripts/check-incremental-build.py`: remove the code of part 01's SI2 that puts file times back
  when `Gate.alone` takes an edit back. It is not needed once contents are compared, and without it
  the run also checks this part: if times still counted, each edit would compile the files of all
  earlier edits again, and the module counts would show it.
- **Check:** `test/scripts/check-incremental-build.py --edits all` and `--replay 20`, whose clean
  build starts without `eco-stuff` (part 01, SI2). A replay takes edits back, which is where this
  part differs most from today. No edit may rewrite more `.ecot` files than in part 01's counts (SI5). Measure a touched `elm.json` and a copied project once each on the
  compiler.

## Gates

- No `todo` is left in `incremental-check.test.js`.
- All 27 corpus edits and a 20-step replay give the bytes of a build without `eco-stuff`.
- Expected saving:

| Build of the compiler | Before | After |
|---|---|---|
| nothing changed, `elm.json` touched, or the project copied | + 27.2 s (M) | none of it (E) |
| `nl-e1`, or any ordinary edit | | about 50 ms more (E) |

- If `nl-e1` gets slower by more than 100 ms, find out why before going on. Build, measure once,
  compare with the recorded baseline, name the machine.
- Owed at the end, once, on the user's go: `cmake --build build --target full`, `bootstrap`, and
  the heap-validate run.

## Risks and open decisions

| Risk | What catches it |
|---|---|
| Something still depends on a path or time that is no longer stored. | The compiler's types: the fields are gone. Case (d). |
| Reading every source is slow on a cold disk: 253 ms for the compiler. | Accepted. Such a build also reads its `.ecot` files from the cold disk. |
| Two contents share a hash. | Not caught. At 128 bits this is not a practical risk. `bytes128` is not cryptographic, so someone could construct such a pair; a project's own sources are trusted. |
| Reading on the JavaScript host costs more than natively. | Not measured. The run time of `elm-tests` and the CLI tests would show a large effect. |

**Decision for the user: drop the path, or store it relative.** The series was planned with relative
paths. Recommendation: drop it, for the reasons in Design 2. Both make a moved project cheap.

**Decided (user, 2026-12-26):** drop the path.

## Not in this plan

- Compiling less when a source did change (parts 02 and 06).
- Kernel `.js` files, which are read on every build and have no entry.
- Naming the compiler's own build in `d.dat`. The folder is per compiler version, so a compiler
  developer who rebuilds without a new version can reuse modules that the old compiler made. The
  series leaves this undone. After part 08, `d.dat` could hold `executableHash` at no cost.
- Loading dependency details lazily, the other half of PR #52.

## As built (2026-12-26)

CH1 to CH6 are in the tree. Machine of every number here: Intel Xeon 6521P, 24 CPUs, 15 GB RAM,
container. Single runs with other builds on the machine, so the times are indicative.

**An entry (`Details.LocalData`)** holds `source`, `deps`, `hasMain`, `interface` and `imports`.
`DetailsData.outlineHash` replaces `time`. `detailsFormatVersion` is 3.

**What was run.**
- `incremental-check.test.js` before the change: 10 of the 11 new cases fail, each for the reason it was
  written for, and (s4), the built edit, passes. They were marked `todo` for that run. After it all 24
  cases pass, on Stage 1 and, through a copy of the file that starts a native `eco`, natively. No `todo`
  is left.
- The compiler's frozen source with the new compiler, clean, with no edit, and after `nl-e1`, `x12-e6`
  and `x13-e3`: the bundles are those of the references, with 325, 0, 1, 1 and 152 modules compiled.
- `check-incremental-build.py --edits nl-e1` and `--replay 4 --seed 7`: OK, 1 `.ecot` file in each step.
- The compiler with one module touched (18.7 s), with `elm.json` touched (18.7 s), and as a copy of the
  project folder in another place (18.9 s): no module compiled, no new details, the bundle of the
  reference. A build with no edit took 19.0 s, against 18.8 s with the compiler of before.
- That build's phase timers, before and after: dependency check 179 and 168 ms, parse / check / build
  96 and 101 ms.
- Both edits in the middle of a build (Design 3 and 5) were made once by a script outside the tree, on
  Stage 1. A module changed between the crawl and its compile, then changed back, was compiled again by
  the next build. A package's source changed during its copy, then changed back, gave details that record
  `"changed"`, and the next build replaced the copy. Both next builds gave the output of a clean build.

**Deviations.**
- The cases are named (s1) to (s7) in the file, as part 01 has (a) to (e) there. (s1) is this plan's (a),
  (s2) its (b), (s3) and (s4) its (c), (s5) its (d), (s6) its (e).
- Cases more than planned: `elm.json` with another dependency and the same time, a touched file of a
  local package, and (s7), a local package with a file that is not UTF-8.
- CH3 to CH5 were made in one go, so the `todo` marks were lifted together and not step by step.
- `copiedFingerprint` (`Details.elm`) also gives `"changed"` when the fingerprint that names the copy is
  not in the one `load` took: the source was edited between the two.
- `Utils.Main.dirGetFileSize` had no caller left and is removed.
- An outside root's entry has an empty `source`: it is never stored.

**Left as it is.** When an import cannot be found, `handleCachedDepsStatus` reads the module again to
place the error. If the file lost that import since the crawl, `toImportErrors` still crashes, as before.

**Checks at the plan's end (2026-12-26, the coordinator).**
- `elm-tests`: 23,754 passed, 0 failed.
- `run-compiler-io-tests`: 39 passed, 0 failed, 5 skipped (the JVM cases, no JVM in this build), with all
  24 cases of `incremental-check.test.js` among those that pass.

**The corpus gate with the series as built (2026-12-27, the coordinator).** With the compiler of the
finished tree (all nine parts): `check-incremental-build.py --edits all --state-file` passes for all
27 edits (wall 5,151 s), `--replay 20` passes all 20 steps (wall 2,054 s), and `--edits all
--unit-cache verify` passes for all 27 edits (wall 2,969 s). Every build printed `ASKED fallback=0`.
The targets `unit-cache` and `state-file` pass in all their parts with the same compiler, and
`elm-tests` on the finished tree is 23,881 passed, 0 failed. The timings are in
`benchmarks/incremental-build-baseline.md`, "2026-12-27: parts 07, 06 and 05".

**Measured for the record (2026-12-27).** One run on an idle machine with the compiler of this part
(parts 01 to 04, 08, 09 and 07): nothing changed 18.7 s and 19.3 s (18.7 s and 18.8 s before this
part), `nl-e1` 19.2 s (19.4 s), `x13-e3` 38.5 s. Reading and hashing the 387 sources in place of
asking for their times costs nothing that a single run can show.
