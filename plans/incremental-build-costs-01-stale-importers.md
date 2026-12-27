---
status: partial
updated: 2026-12-27
remaining: "Built; passes the plan's gates (elm-tests, the JavaScript-host cases, incremental-build --edits all and --replay 20, with this part's successors and with the series as built); the timings are recorded. Owed, on the user's go: full, the bootstrap, heap-validate."
---

# Part 01: stale importers

Part of `incremental-build-costs-00-master.md`.

## Aim

Today a build can reuse a module that was compiled against an older interface of one of its
imports. The build then succeeds and the program prints garbage, where a clean build reports a type
error or prints the right value. After this part a module is reused only when every interface it
was compiled against is the interface its import has now, and a build that was killed leaves
nothing behind that a later build trusts.

## What we know

M = measured, R = read in the code, E = estimated. Machine: Intel Xeon 6521P, 24 CPUs, 15 GB RAM,
container; single runs.

### Bug A: an importer that failed is forgotten

Modules `Kk <- Util <- Mid <- Main`. `Kk.k = 1`; `Util.f n = n + Kk.k`, with no annotation;
`Mid.g : Int -> Int`, `g x = Util.f x`.

| Build | Edit before it | Result (M) | Clean build (M) |
|---|---|---|---|
| 1 | none | prints 2 | the same |
| 2 | `Util.f n = toFloat (n + Kk.k) + 0.5` | TYPE MISMATCH in `Mid` | the same |
| 3 | `Kk` also exposes `k2 : Int` | **succeeds, prints 4612811918334230528** | TYPE MISMATCH in `Mid` |

It was reproduced twice, independently.

The cause (R, `compiler/src/Builder/Build.elm`). An entry of `d.dat` has two build numbers:
`lastChange`, when the module's interface last changed, and `lastCompile`. An importer is reused
when no import was compiled with a new interface in this build and no import's `lastChange` is
above the importer's `lastCompile` (`checkDepsHelp`, `Build.elm:1537`, the test after the
`isBlocked` one).

- Build 2 records `Util.lastChange = 2`. `Mid` fails, so its entry still says `lastCompile = 1`.
- In build 3 `Util`'s source is unchanged but its import changed, so it goes through
  `recompileCachedModule` (`Build.elm:1353`), which makes the new entry with `lastChange = 0`.
  `Util`'s interface equals its `.eci`, so `buildRSame` (`Build.elm:2170`) keeps that 0.
- `Mid` compares 0 with 1 and is reused, with the `.ecot` of build 1.

The comment above `recompileCachedModule` describes the 0 as intended: "if the interface turns out
unchanged the module records a `lastChange` of 0 rather than the build at which its interface last
changed". That is wrong. "Unchanged" there means equal to the `.eci` on disk, which is the interface
of the last build that compiled the module. It does not mean unchanged since each importer was
compiled. An importer can be behind because it failed, was blocked, or was not part of the last
build (a project with several entry points). `lastChange` is the only record of that, and the 0
erases it. The comment on `LocalData` (`Builder/Deps/Details.elm:316`) names the case of several
entry points and also allows the 0.

Whether the stock Elm compiler does the same is **unchecked**: no copy of its `Build.hs` is in the
tree or on the machine.

### Bug B: a killed build

`Util.f : Int -> Int` was edited to `Int -> Float`, with callers that must be compiled again. The
build was killed with SIGKILL just after it wrote `Util.eci` and before it wrote `d.dat`. The next
build compiled one module, succeeded, and printed 4609434218613702656; a clean build prints 1.5. A
further build did not repair it (M).

The cause (R): `.eci` and `.ecot` are written module by module
(`writeObjectsAndFinalizeCompile`, `Build.elm:2103`), and `d.dat` once at the end of the check
phase (`writeDetails`, `Build.elm:2308`). After the kill, `Util.eci` is new and `d.dat` is old. The
next build finds `Util`'s new interface equal to its `.eci`, returns `RSame`, and no importer is
compiled.

The window is the parse, check and build phase: about 2 s after a small edit of the compiler, 17 s
after a wide one (M). Ctrl-C was not tried. A first build that is killed is safe, as there are no
entries.

### A third case: `--kernel-package` is not recorded

Found in review, on a project of two modules with no source edited between builds (M):

| Build | Result |
|---|---|
| `make --optimize --output=out.mlir src/Main.elm` | succeeds |
| the same with `--kernel-package foo/bar` | fails: "MONOMORPHIZATION ERROR: No main function found"; no `.ecot` rewritten |
| the same with `--kernel-package foo/bar`, without `eco-stuff` | succeeds |
| the first command again, after a good build with the option | fails with the same error |

The cause (R): `Compile.compile` and `Compile.compileTyped` take the package the module belongs to
(`pkg`, `Compiler/Compile.elm:141`, `:197`), and for an application that is what
`--kernel-package` says (`projectTypeToPkg`). `Details.load` is not given the option
(`Terminal/Make.elm:450`) and `DetailsData` does not record it, so the entries survive a change of
it. What was seen is a false error, not wrong output; a wrong-output case was not looked for.

### The gate does not see this kind of bug

`test/scripts/check-incremental-build.py` compares a warm build with a "clean" one. The clean build
passes `compiler/cmake/bootstrap/caches-off.json`, which turns off the fragment cache and the state
file only. It uses the same `eco-stuff`, so it reuses the same `.ecot` files and `d.dat` entries
(R). `--no-cache` is no better: it writes no module files, but still reads the entries that are
there (`OneShot`, `Build.elm:194`). A stale module is stale in both builds and the comparison
passes. **A clean build must start without `eco-stuff`.**

### Costs

| Fact | Value | |
|---|---|---|
| All `.eci` of the compiler | 325 files, 26.7 MB | M |
| Hashing all of them (`bytes128`) | 12 to 14 ms | M |
| A full recompile of the compiler's modules | 27.2 s | M |

Neither fix below has been built.

## Design

**1. Entries record hashes, not build numbers.** `LocalData` loses `lastChange` and `lastCompile`
and gains:

| Field | Meaning |
|---|---|
| `interface : String` | `Eco.Hash.bytes128` of the module's `.eci` bytes |
| `imports : Dict ModuleName.Raw String` | for each import that is a module of the project, the `interface` it had when this module was compiled |

A module whose source is unchanged is reused when `imports` equals the hashes its imports have in
this build. Why this is sound: a compilation reads its source, the interfaces of its direct imports
(`ifaces`), the package its module belongs to (`pkg`, and the project type the parser is given),
and the dependencies. `Details.load` drops all entries when `elm.json`, the settings, the path
(typed or erased) or a local package changes. It does not when `--kernel-package` changes (the
third case above), so `DetailsData` gains `kernelPackage : Maybe Pkg.Name`, `load` takes the
option, and `handleCachedDetailsWithFingerprint` makes the details again when the two differ, as it
does for `hasTypedOpt`. With that, the comparison of hashes asks the question directly, and it does
not matter how many builds, failures or entry points lie between.

Imports that are foreign modules or kernel files are not in `imports`; as today, they never make a
change (`checkDepsHelp`, `RForeign` and `RKernelLocal`).

An import that was compiled with a new interface no longer forces its importers to be compiled. If
its interface went back to what an importer was compiled against, the importer is reused.

**2. A marker says that module files may be ahead of `d.dat`.** The hashes alone are not enough,
and with the rule just given they would open a new hole: edit `Util`, kill the build after
`Mid.ecot` was written, take the edit back, build. `Util`'s interface is the old one again, `Mid`'s
old entry agrees with it, and `Mid.ecot` is from the killed build. So:

- before the check phase starts, a build that writes caches creates the empty file `d.building`
  beside `d.dat`;
- `writeDetails` removes it after `d.dat` is in place;
- `Details.load`, when it reuses `d.dat` and finds `d.building`, returns the details with no
  entries. Every module is compiled again, once.

A build that ends with type errors still writes `d.dat`, so the marker stays only after a kill or a
crash.

**Format.** `detailsFormatVersion` (`Details.elm:2716`) goes from 1 to 2. An old
`d.dat` fails to decode, the details are made again and every module is compiled once. The reader
also prints its "Corrupt File" box (`readBytesWith`, `Builder/File.elm`). Released compilers have a
folder per version, so only developers see that.

**Other parts.** This part owns `interface` and `imports`. Part 06 narrows `imports` from whole
interfaces to the names used. Part 07 replaces `path` and `time` with a hash of the source. Part 02
makes `.eci` bytes independent of solver indices; until it lands, an interface can get another hash
without a real change, which costs a recompile and is never unsound (today's comparison has the same
weakness).

**Invariant to add** to `design_docs/invariants.csv`:

> `BUILD_001;Builder;ModuleReuse;tested;A MODULE IS REUSED ONLY AGAINST THE INTERFACES IT WAS COMPILED AGAINST. An entry of d.dat holds the hash of the module's own .eci and of the .eci of each import from the project that its compilation read. The module is reused only when those are the hashes the imports have in this build. No build counter takes part. Entries are used only by a build with the same --kernel-package. An entry is a claim about files that are written before it, so a build that writes caches leaves d.building beside d.dat from before its first module file until d.dat is written, and a build that finds it uses no entry.;Builder/Build.elm|Builder/Deps/Details.elm`

## Steps

### SI1. Tests that show both bugs

- New file `test/scripts/incremental-check.test.js`, with the helpers of
  `test/scripts/build-modes.test.js` (a project under `/tmp`, `compiler/bin/index.js make`, the
  modification times of the `.ecot` files as the list of modules compiled). Builds are
  `make src/Main.elm --optimize --output=out.mlir`. "Clean" means: move `eco-stuff` away, build,
  compare status and `out.mlir`.
- Cases:
  - (a) bug A, asserting that build 3 fails with TYPE MISMATCH;
  - (b) bug A with two entry points: build `Main`; make `Util.f` a `Float` and build `Other`, which
    imports only `Util`; expose `Kk.k2` and build `Main`, which must fail. It succeeds today (M);
  - (c) bug B;
  - (d) the killed build whose edit is then taken back;
  - (e) a build without `--kernel-package`, one with it, one without: each has the status and
    output of a clean build. Fails today (M).
- For (c) and (d) the test starts the build with `spawn`, polls `Util.eci`, and sends SIGKILL when
  it changes (`Mid.ecot` for (d)). It then checks that `d.dat` did not change, and otherwise tries
  again, up to 10 times. Some thirty generated modules that import `Util` widen the window. If no
  try hits it, the test fails and says so.
- Wire it into `run-compiler-io-tests` (`compiler/CMakeLists.txt:307`), beside
  `compiler-io.test.js`; `full` runs that target. `build-modes.test.js` is run by hand only, so it
  is not a home for this.
- **Check:** run `node --test test/scripts/incremental-check.test.js`. (a), (b), (c) and (e) fail;
  mark them `{ todo: "SI3" }` or `{ todo: "SI4" }`, which `node:test` reports without failing the
  run. (d) passes today, and guards SI3 and SI4.
- A `todo` hides the reason for a failure. Before marking (c), read its message and record it: it
  must be the comparison with the clean build, not "no try hit the window". (On the JavaScript host
  with 30 extra importers the first try hit, for (c) and for (d); M.)

### SI2. A clean build that is clean

- `test/scripts/check-incremental-build.py`, `Gate.compare`: before the clean build move
  `eco-stuff` out of the project, and afterwards remove what the clean build made and move the
  first back, also when the clean build fails: `alone` and `replay` go on after a failure, and
  `--replay` builds each step on the last.
- `Gate.alone` takes an edit back with `patch -R`, which gives the file a new modification time.
  Until part 07 a new time means a changed source, so every later edit of an `--edits all` run
  compiles the files of all earlier edits again, and its module counts mean nothing. Save the
  times of the files a patch names before applying it, and put them back after taking it back.
- The script prints, for each warm build, how many `.ecot` files it rewrote (their modification
  times before and after the build).
- Update what describes the old clean build: the script's docstring, the comment at
  `compiler/CMakeLists.txt:1348`, and `docs/build-targets.md:50`. `bootstrap` runs this gate with
  one edit (`compiler/CMakeLists.txt:1361`) and gets longer by one clean build.
- **Check:** run the script with the `eco` from before SI3 and `--edits all`, and keep the counts
  of rewritten `.ecot` files: they are the "before" of SI5. Each edit takes about 27 s longer than
  it did (E). An edit that fails is a bug this gate was hiding: record it before going on, so that
  it is not taken for a fault of SI3.

### SI3. Hashes in the entries

SI3 and SI4 land together, because of the hole described under Design 2.

- `Builder/Deps/Details.elm`: `LocalData` (:332), `localEncoder` and `localDecoder` (:3050),
  `detailsFormatVersion` to 2, and the comments on `LocalData` and `BuildID` (:298).
- `kernelPackage`: `DetailsData`, `detailsEncoder` and `detailsDecoder` (:2638, :2659), `load`
  (:603) and the chain to `writeVerifiedArtifacts` (:1112) carry it.
  `handleCachedDetailsWithFingerprint` (:630) makes the details again when it differs.
  `Terminal/Make.elm:450` passes the option; `API/Make.elm:97`, `Terminal/Bump.elm:347` and
  `Terminal/Diff.elm:373` pass `Nothing`, which is also what they build with.
- `Builder/Build.elm`:
  - `writeObjectsAndFinalizeCompile` (:2103) reads the old `.eci` with `File.readBinaryHashed`. If
    the interface is the same, `interface` is that file's hash. If not, encode the interface once,
    hash those bytes and write them. In `OneShot` mode hash and do not write: importers in the same
    build need the value.
  - `CompileResultContext` (:1994) carries `imports` in place of `lastChange`; `buildRSame` (:2170)
    and `buildRNew` (:2189) fill both fields. `compile` (:1972), `compileWithTypedOpt`,
    `compileWithoutTypedOpt` and the two result handlers pass it on.
  - `RCached` (:1140) carries `interface` in place of its `BuildID`.
  - `checkDeps` (:1502) takes `Maybe` the recorded `imports` in place of `lastCompile`, and
    `checkDepsHelp` (:1537) collects each project import's current hash. It returns `DepsSame` when
    the two are equal and `DepsChange` otherwise. `Nothing` is for callers that compile in any case:
    `checkChangedModule` (:1391) and `checkRoot` (:2878). Both kinds of result carry the hashes, for
    the new entry. In `DepsSame` the interfaces of `new` join `same`, as the module may still be
    compiled when its artifact is missing.
  - `recompileCachedModule` (:1353) loses the 0s and its wrong comment.
  - **Entries made before compilation.** The crawl makes a module's entry before its hashes are
    known: `crawlFile` (:1050, fields at :1077) and, for outside roots, `crawlRoot` (:2798, fields
    at :2837). They set `interface = ""` and `imports = Dict.empty`. The check phase puts the
    current hashes into `imports` before it calls `compile`, and `buildRSame` and `buildRNew` set
    `interface`. An entry with `""` never reaches `d.dat`: only `RNew` and `RSame` are stored
    (`addNewLocal`, :2315).
  - `crawlModule`, `crawlFoundPaths`, `crawlSinglePath` and `crawlWithTime` (:958) lose `buildID`
    and `lastChange`. `checkModule`, `checkCachedModule`, `handleCachedDepsStatus`,
    `handleCachedWithArtifactCheck`, `recompileIfInterfacesLoaded`, `handleChangedDepsStatus` and
    `compileIfInterfacesLoaded` pass the recorded `imports` or the current hashes instead. The
    comments on `Status`, `BResult`, `RootStatus` and `DepsStatus` follow.
  - For the two callers that give `Nothing`, `checkDeps` still returns `DepsSame` when no import
    is new, as now, so that their `DepsSame` branches stay reachable.
  - The codecs of `BResult` (:3169) follow the types. The module comment (:33 to :57) states the
    new rule.
- Remove `buildID` from `DetailsData` and `Env` if nothing reads it any more. Today only these two
  modules mention it.
- **Check:** `elm-tests`; build the `guida` target, since the test runs the built `guida.js`; cases
  (a), (b) and (e) pass, and lose their `todo`.

### SI4. The marker

- `Builder/Stuff.elm`: `buildingWithBuildDir`, next to `detailsWithBuildDir` (:116).
- `Builder/Build.elm`: create it in `compileAndFinalize` (:450) and `compilePathModules` (:686),
  before the first check is forked, when the build is `WriteCaches`. Remove it in `writeDetails`
  (:2308) after the write, with `Utils.dirRemoveFileIfPossible`.
- `Builder/Deps/Details.elm`: `handleCachedDetailsWithFingerprint` (:630) empties `locals` in both
  branches that reuse the details when the marker exists.
- **Check:** cases (c) and (d) pass, and (c) loses its `todo`. A case is added that a build with a
  type error leaves no marker.

### SI5. Corpus, invariant, comments

- Add `BUILD_001`.
- **Check:** `check-incremental-build.py --edits all`, then `--replay 20`, with a native `eco` built
  from this tree and the clean build of SI2. Record the number of `.ecot` files each edit rewrites
  before (the counts kept in SI2) and after this part: no edit may compile more modules than
  before.

## Gates

- All cases of `incremental-check.test.js` pass with no `todo` left.
- All 27 corpus edits and a 20-step replay give the bytes of a build without `eco-stuff`.
- Speed: no saving is expected. The parse, check and build phase after `nl-e1` (about 2.3 s, M) must
  not be measurably slower: build, measure once, compare with the recorded baseline, and name the
  machine.
- Owed at the end, once, on the user's go: `cmake --build build --target full`, `bootstrap`, and
  the heap-validate run.

## Risks and open decisions

| Risk | What catches it |
|---|---|
| A compilation reads something of an import that is not in its `.eci`. | The corpus and replay against a truly clean build (SI2). |
| The same interface encodes to different bytes in two builds. | Costs recompiles only. The module counts of SI5 show it. |
| Another process builds in the same folder at the same time. `lockWithFileLock` takes no lock. | Not caught. Wrong results are no more likely than today. But a build started during another's check phase finds its marker and compiles everything, and a build that finishes removes the other's marker. |
| A power failure keeps `d.dat` but loses module files, or the marker. | Not caught. The marker is for killed processes. |

**Decision for the user: what a killed build costs.** The marker makes the next build compile
everything: 27 s for the compiler, far less for a small project. The alternative is to store the
hash of each `.ecot` in its entry too and, only when the marker is there, check the files against
the entries and compile just those that differ. Recommendation: start with the simple form, and add
the other if killed builds turn out to be common.

**Decided (user, 2026-12-26):** the simple form is accepted.

## Not in this plan

- Hashes of sources and paths (part 07), and dependencies on single names (part 06).
- Reuse of dependency packages, which `Details.load` decides.
- A lock between two builds of one project.

## As built (2026-12-26)

SI1 to SI4 are in the tree. SI5 is in but for the corpus and the replay, of which two edits were run.
Machine of every number here: Intel Xeon 6521P, 24 CPUs, 15 GB RAM, container.

**An entry (`Details.LocalData`)** holds `path`, `time`, `deps`, `hasMain`, `interface : String` and
`imports : Dict ModuleName.Raw String`. `DetailsData` gained `kernelPackage` and lost `buildID`; the
type `BuildID` is gone. `detailsFormatVersion` is 2.

**What was run.**
- `incremental-check.test.js` against the compiler of before: (a), (b), (c) and (e) fail, (d) passes.
  (c) fails with "succeeds, but not with the output of a clean build". Against the new one all 8 cases
  pass, on Stage 1 and, through a copy of the file that starts a native `eco`, natively.
- (d) guards the marker: with the marker check taken out of `guida.js` by hand, (d) fails.
- `check-incremental-build.py --edits nl-e1` with the compiler of before: OK, 5 `.ecot` files written.
  The restored modification times were checked over all 27 edits with the builds stubbed out.
- The compiler's source, clean and after `nl-e1` and `x12-e6`, with the new compiler: the bundles are
  those of clean builds by the compiler of before; 325, 5 and 152 modules compiled, as in the recorded
  baseline.

**Deviations.**
- The cases never carried a `todo`: SI3 and SI4 were made in one go, and the failures were seen first.
- (c) kills when `Util.ecot` has contents, not when `Util.eci` changes. A kill at the first change can
  catch the `.eci` emptied and not yet written, and then the next build cannot read it, compiles all
  importers, and is right by luck.
- In (c) and (d) the importers' own `g` takes the type of `Util.f`. With importers that only passed the
  result to another function of `Util`, stale `.ecot` files gave the bytes of a clean build.
- Two cases more than planned: a build with no edit compiles nothing, and an importer is reused when an
  interface is again the one it was compiled against. The marker case also puts a marker there by hand
  and checks that every module is compiled and the marker removed.
- `compare` still passes `caches-off.json` to the clean build, now also without `eco-stuff`.
- The counts "before" of SI2 were taken for `nl-e1` only. For the rest, the master's table has the
  modules compiled, which is the same count.
- `design_docs/theory/compiler/build-driver.md` described the build numbers and now describes the hashes
  and the marker.

**Checks at the plan's end (2026-12-26).**
- `elm-tests`: 23,549 passed, 0 failed.
- `run-compiler-io-tests`: passed, the 8 cases of `incremental-check.test.js` among them.
- The frozen source of the compiler, clean and after each of the 27 edits from the clean build's
  caches, with a native compiler of this tree: all 28 bundles equal those of clean builds by the
  compiler of before the series, and the modules compiled are those of the recorded baseline
  (`local-dev/incremental-dev/logs/tier2-p01.txt`).

**Owed.** One run of `check-incremental-build.py --edits all` and `--replay 20` itself with a native
`eco` of this tree; the recorded phase timing after `nl-e1`; and on the user's go `full`, `bootstrap`
and the heap-validate run.

**The corpus gate (2026-12-27, the coordinator).** With a native compiler of the tree as it was after parts 01,
02, 03, 08, 09 (FP1 to FP4) and 04: `check-incremental-build.py --edits all --state-file` passes for all 27
edits (bundle and state file equal those of a clean build), and `--replay 20` passes all 20 steps
(`local-dev/incremental-dev/logs/gate-incr-edits-p04.txt`, `gate-incr-replay-p04.txt`).
