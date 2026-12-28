---
status: partial
updated: 2026-12-28
remaining: "steps 0 to 9 and the light checks of step 10 are done; the bootstrap, full, the eco run E2E targets, full-jvm, the heap-validate build and a self-build session for the history await the user's go"
---

# Incremental build costs: the `incremental` setting

**Aim.** One setting, `incremental`, over all the front end's incremental work. Off, a build
compiles everything once and does nothing that only a later build would use. On, it writes and
reuses every cache, as builds do today. Off becomes the default with `--optimize`.

**Status.** This was built and measured on 2026-12-28, then taken out again, so that it can be
built on top of the spooky-relations work (`plans/spooky-relation-cures.md`) and not merged with
it. This file says how to build it again, keeping only what was shown to work. Before starting,
audit it against the code (section "Audit before building").

**What this file replaced.** Until 2026-12-28 this file was the master plan of the nine parts that
removed avoidable costs of an incremental build (`incremental-build-costs-01` to `-09`). All nine
are built. Section "The nine parts" below keeps their index and what they left open. The old text
is in `snapshots/incremental-build-costs-00-master-2026-12-27.md`.

## The problem, measured

The caches of the two series (`incremental-front-end-00-master.md` and the nine parts here) pay
off on the build after an edit. A build of everything pays for them and gets nothing back.

All figures: machine devbox-xeon6 (Intel Xeon 6521P, 24 CPUs, 15 GB RAM, container), the compiler
compiling its own source, optimized mode, `ECO_MONO_ENGINE=solver ECO_MONO_LSS=1`, `eco-stuff`
wiped first, one run each. Source: the tree as pulled on 2026-12-28.

| Phase | Every cache written | No cache (`--no-cache`) | Extra |
|---|---|---|---|
| Parse, check, build | 25.7 s | 22.7 s | 3.0 s: writing `.eci`, `.ecot`, `d.dat` |
| Typed graph load | 3.6 s | 3.5 s | |
| Monomorphization | 42.2 s | 31.2 s | 11.0 s |
| - signature inference | 7.5 s | none | the stage runs only with the state file |
| - work loop | 25.5 s | 27.1 s | infers signatures on need instead |
| - state file: write | 4.9 s | none | |
| Representation, inlining, global optimization | 5.8 s | 6.1 s | |
| MLIR code generation | 12.7 s | 8.8 s | 3.9 s |
| - slices | 2.3 s | none | |
| - cache write | 1.5 s | none | |
| **Wall** | **91.6 s** | **73.8 s** | **17.8 s** |

The output is the same bytes in both columns.

Three more facts decide the design.

- **The output format costs no time.** With the bundle, type descriptors and stable names all
  off as well, the build took 73.8 s against 75.7 s with them on (the tree of 2026-12-27), which
  is run-to-run noise. They add 6.1 MB to the 24.1 MB output, and the lowering takes at most
  1.7 s longer for it (24.1 s against 22.4 s). `eco run` needs the bundle and the descriptors
  (CGEN_117, CGEN_120, JITC_008). So the setting leaves the format alone.
- **Nothing structural was lost.** Today's compiler builds the source of 2026-12-16 in 56.5 s
  with no cache, against 58.3 s recorded on 2026-12-17 by the compiler of that day.
- **The rest is the size of the compiler.** 73.8 s against 56.5 s is the compiler's own source
  having grown: 15 % more code lines, 34 % more time. No setting recovers that (section "Not in
  this plan").

## Design

**Meaning.**

| | `incremental` off | `incremental` on |
|---|---|---|
| Module files `.eci`, `.ecot` and the local entries of `d.dat` | not written | written, reused |
| The marker `d.building` | not made | made |
| Solver state file (`names.specState`) | off, whatever it is set to | as set (default on) |
| MLIR fragment cache (`names.unitCache`) | off, whatever it is set to | as set (default on) |
| Cache directory given to `eco-run` | none (`--no-cache`) | `eco-stuff/.../jit-cache` |

**Names.** Flag `--incremental=on|off`, variable `ECO_INCREMENTAL`, key `incremental` at the top
level of `eco-config.json`. A flag with a value, because the default differs by mode and a switch
can only turn something on.

**Default.** Off with `--optimize`. On without it, and on for `eco run` with or without it, since
a program is run again and again. A jar follows `--optimize` too, although its settings are
always the optimized ones.

**`--no-cache`.** Stays, forces the setting off, and wins over `--incremental=on`. For JavaScript
and HTML output it means what it meant; those builds ignore `incremental` and keep their module
caches as `elm make` does.

**No token in `Config.hash`.** The output does not depend on the setting, so the cache directory
key must not either. With a token, a build with the setting off would regenerate `d.dat` with no
module entries and throw away the module index of the build before it.

**It still reads.** A build with the setting off reads module files that an earlier build left,
as `--no-cache` does today, and changes none of them. This keeps what `--no-cache` means in the
scripts that use it. Whether off should also ignore them is a decision for the user (below).

**Package artifacts stay.** What `Details.load` writes (`o.dat`, `i.dat`, `d.dat` when the
details are made, and the package artifacts under `ECO_HOME`) is dependency data and is written
in either case.

## Audit before building

Line numbers are left out: find each place by the function name. The names are of the tree pulled
on 2026-12-28. Check these first:

1. `Terminal/Make.elm` still has `withoutCaches`, `buildPaths`, `modeDefaults`, `settingsMode`,
   and passes `noCache` from `runHelp` down to `BuildContext`.
2. `SpecState.modeFor` and `Backend.unitCacheMode` are still the only readers of
   `names.specState` and `names.unitCache` (`grep -rn "\.unitCache\|\.specState" compiler/src`).
3. `AbiCloning.Instance.print` is still read only in `joinGroup` and in
   `Compiler/Pipeline/StageDump.elm`. The spooky-relations work changed `AbiCloning`
   (`calledHomes`, capture order), so read `joinGroup` and `collectClosure` again before step 6.
4. The invariants that pin the two caches and the format: CGEN_114, 115, 117, 118, 120, NAME_001,
   MONO_039 to MONO_048 and whatever the spooky-relations work added (MONO_049 to MONO_052 were
   new on 2026-12-28), JITC_008.
5. The scripts of step 8 still build the way that step says.

A unified diff of the 12 source files as built is in
`local-dev/incremental-flag/compiler-src-2026-12-28.patch` (not in git). It is a reference for
reading, not something to apply: it also holds the two changes of "Tried and not kept".

## Steps

Build in this order. Steps 1 to 5 are the setting. Step 6 is independent of it and can go first
or alone.

### Step 0: baseline

Build the compiler from the tree at its fixed point and take two cold runs: defaults, and
`--no-cache`. Record wall, the `--stats` phase rows and the output's size and hash. The two
outputs must be the same bytes. These are the numbers the setting is judged against; the table
above is for another tree.

The method is that of `local-dev/bench-history/selfbuild/README.md`: wipe
`build/compiler/build-kernel/eco-stuff`, touch the registry file, then

```sh
cd build/compiler/build-kernel
env ECO_MONO_ENGINE=solver ECO_MONO_LSS=1 /usr/bin/time -v <compiler> make --stats --optimize \
    --kernel-package eco/compiler --local-package eco/kernel=/work/eco-kernel \
    --output=<out>.mlir /work/compiler/src/Terminal/Main.elm
```

A compiler lowered to a folder other than `build/compiler/build-kernel/bin` needs a `share`
folder beside its own, or `--local-package eco/system=/work/system-kernel`.

Do not edit `compiler/src` while a run is reading it.

### Step 1: the setting in `Compiler.Config`

In `compiler/src/Compiler/Config.elm`:

- `EcoConfig` gets a last field `incremental : Bool`. The decoder is positional
  (`D.pure EcoConfig |> D.apply ...`), so the field and its decoder line both go last.
- `default`: `incremental = False`. `devDefaults`: `incremental = True`.
- `decoderWith`: `|> D.apply (D.optionalField "incremental" D.bool base.incremental)` after the
  `test` line.
- `hash`: no token. Add `incremental` to the list in its docstring of settings without one.
- Docstrings: a paragraph on `EcoConfig` saying what the setting does, and a sentence on
  `devDefaults`.

### Step 2: flag and variable

In `compiler/src/Builder/Eco/Config.elm`, add to `subset` (and to the list in its docstring):

```elm
boolSetting
    (valueFlag "incremental" "on-or-off" "Keep caches that make the next build faster, on or off (default off with --optimize, on in dev mode and for eco run). Off compiles everything once, fastest; the output is the same either way.")
    "ECO_INCREMENTAL"
    "incremental"
    (\b cfg -> { cfg | incremental = b })
```

`subset` gives `eco make` and `eco run` the flag, the variable and the help line.

### Step 3: the two caches read the setting

Each cache has one function that says whether it is on. Put the setting first in both, then the
cache's own switch, so that nothing after them is evaluated in a build that keeps no caches.
`Eco.Hash.executableHash` comes later in both conditions, and a compiler without a build id
hashes its own file to make it (`incremental-build-costs-08-build-id-stamp.md`).

`compiler/src/Compiler/Monomorphize/Solver/SpecState.elm`, `modeFor`:

```elm
    if
        ecoConfig.incremental
            && (ecoConfig.names.specState /= Config.CacheOff)
            && (ecoConfig.mono.engine == Config.EngineSolver)
            && ecoConfig.names.stable
            && ...
```

`compiler/src/Compiler/GenerateMlir/Backend.elm`, `unitCacheMode`:

```elm
    if
        ecoConfig.incremental
            && (ecoConfig.names.unitCache /= Config.CacheOff)
            && Config.bundleOn ecoConfig.names
            && ...
```

Add a line to each docstring's list of cases. `Backend` now reads `ecoConfig.incremental`, so
`test/scripts/check-config-hash-coverage.py` needs an entry in `NOT_OUTPUT`:

```python
"incremental": "whether the fragment cache is used at all (Backend.unitCacheMode); a unit from it is the unit code generation makes",
```

Check: `python3 test/scripts/check-config-hash-coverage.py /work` prints OK.

### Step 4: default and one-shot build in `Terminal.Make`

In `compiler/src/Terminal/Make.elm`.

**The default.** Two new exposed functions, next to `modeDefaults`:

```elm
startSettings : Maybe Output -> DesiredMode -> SettingsMode -> Config.EcoConfig
startSettings maybeOutput desiredMode mode =
    let
        defaults : Config.EcoConfig
        defaults =
            modeDefaults mode
    in
    { defaults | incremental = incrementalByDefault maybeOutput desiredMode }


incrementalByDefault : Maybe Output -> DesiredMode -> Bool
incrementalByDefault maybeOutput desiredMode =
    case ( maybeOutput, desiredMode ) of
        ( Just (Run _), _ ) ->
            True

        ( _, Prod _ ) ->
            False

        _ ->
            True
```

It follows `--optimize` (`DesiredMode`) and not `SettingsMode`, because a jar is in
`OptimizedSettings` with or without the flag.

**One-shot.** In `loadDetailsAndBuild`, load with `startSettings maybeOutput desiredMode mode` in
place of `modeDefaults mode` (both branches, `loadForJar` and `load`). Once the configuration is
loaded:

```elm
oneShot : Bool
oneShot =
    noCache || (shouldUseTypedOpt maybeOutput && not ecoConfig.incremental)
```

and pass `oneShot` to `buildWithDetails` where `noCache` was passed. Nothing else in the chain
changes: `buildPaths` picks `Build.OneShot`, and `BuildContext.noCache` makes `eco run` pass
`NoCache` to the launch.

**`withoutCaches`** no longer sets the two `names` switches. It sets the setting:

```elm
withoutCaches noCache ecoConfig =
    if noCache then
        { ecoConfig | incremental = False }

    else
        ecoConfig
```

Update the docstrings of `loadDetailsAndBuild`, `withoutCaches` and `BuildContext`.

### Step 5: help, `eco-run`'s keys

- `compiler/src/Terminal/Main.elm`, the `--no-cache` help: add that for native, MLIR and jar
  output it is `--incremental=off` and wins over it.
- `compiler/src/Terminal/Run.elm`: the same in its `--no-cache` help and module docstring.
- `runtime/src/jit/EcoRunCacheEnv.def`: `ECO_RUN_CACHE_ENV_RUN_ONLY("ECO_INCREMENTAL")`.
  Without it the variable is one of the `ECO_*` variables that key `eco-run`'s objects.

### Step 6: closure fingerprints on need (global optimization, 2.8 to 1.6 s)

This is not behind the setting. It is work that every build did and almost never used, noted as
open in `incremental-front-end-05-skip-global-phase.md` ("S13 and S14 as built").

`AbiCloning.collectClosure` renders a fingerprint, a text of the closure's whole body, for every
closure that has a member. `joinGroup` compares it only when a second instance joins a layout
group whose flags `unanimous` and `fpUnanimous` both still hold. Most closures are alone in their
group.

In `compiler/src/Compiler/MonoOpt/AbiCloning.elm`:

- `Instance.print : () -> Fingerprint`, and in `collectClosure`
  `print = \() -> fingerprintWith acc.names closureInfo body`.
- `LayoutGroup` gets `repPrint : Maybe Fingerprint`, `Nothing` in a new group. It holds the
  representative's fingerprint once one has been rendered.
- `joinGroup`, in place of
  `fpUnanimous = g.fpUnanimous && (not uni1 || inst.print == g.rep.print)`:

```elm
( fpUni1, repPrint1 ) =
    if g.fpUnanimous && uni1 then
        let
            repPrint : Fingerprint
            repPrint =
                case g.repPrint of
                    Just made ->
                        made

                    Nothing ->
                        g.rep.print ()
        in
        ( inst.print () == repPrint, Just repPrint )

    else
        ( g.fpUnanimous, g.repPrint )

joined =
    { g | unanimous = uni1, multi = True, fpUnanimous = fpUni1, repPrint = repPrint1, count = g.count + 1 }
```

  This gives `fpUnanimous` the value it had before in every case. The kept fingerprint stays
  right when a joining instance becomes `rep`: while `fpUnanimous` holds, every instance has that
  fingerprint, and once it does not hold, nothing is compared again.
- `compiler/src/Compiler/Pipeline/StageDump.elm` reads `r.instance.print.types` and
  `.print.text`: call `r.instance.print ()` once and use the result.

`Instance` now holds a function, so no `Instance`, `Row` or `LayoutGroup` may be compared with
`==`. None was on 2026-12-28; check again.

Check: the output of the self-compile is the same bytes as before the change, and the
`global optimization` row of `--stats` falls by about a second.

### Step 7: unit tests

- `compiler/tests/Compiler/ConfigModeDefaultsTest.elm`: "dev mode differs from optimized mode
  only in these settings" must also set `incremental` back. New tests: `devDefaults.incremental`
  is `True` and `default.incremental` is `False`; `Config.hash` is the same with it on and off; a
  file's `{ "incremental": true }` is read; `ECO_INCREMENTAL` sets it both ways.
- `compiler/tests/Terminal/MakeModeTest.elm`: for each of the four flag rows,
  `incrementalByDefault` of ELF, MLIR and jar output is `not optimize`, and of `Run` is `True`;
  `startSettings` is the mode's defaults with that value.
- `compiler/tests/Builder/Eco/ConfigTest.elm` needs no change (it checks that every `subset`
  setting has a flag and no variable is read twice).

### Step 8: tests and scripts that check the caches under `--optimize`

They relied on the old default and must now ask for the caches.

| File | Change |
|---|---|
| `test/scripts/incremental-check.test.js` | `--incremental=on` in `MAKE` |
| `test/scripts/build-modes.test.js` | `--incremental=on` in the two optimized runs of the cache-folder test |
| `test/scripts/jar-output.test.js` | `--incremental=on` in the two `.mlir` builds of "a jar build has its own build dir" |
| `test/scripts/check-incremental-build.py`, `check-unit-cache.py`, `check-state-file.py`, `check-definitions.py`, `check-store-sweep.py` | `os.environ["ECO_INCREMENTAL"] = "1"` after the imports |
| `benchmarks/incremental-cache-check.sh` | `export ECO_INCREMENTAL=1` after `set -u` |

The variable and not the flag in the Python gates, because `check-incremental-build.py` can give
the same command to a reference compiler from before the setting, which would refuse the flag.
With the variable set, a build with `caches-off.json` behaves exactly as it did: module files
written, the two caches off.

Not changed, because they turn the caches off themselves and build each variant in its own build
dir: `check-loop.sh`, `check-order-shuffle.sh`, `check-read-set.py`. Not changed either:
`check-eco-run-cli.sh` (`eco run` is incremental by default), the E2E harnesses (they compile on
Node, where the two caches are off already).

**A new test** in `test/scripts/build-modes.test.js`, "an optimized build keeps module caches
only with incremental on, a dev build unless it is off". A copy as written is in
`local-dev/incremental-flag/build-modes.test.js`. With the `.ecot` files of a build dir as the
module caches it wrote, it checks:

1. `--optimize --debug` writes none.
2. Adding `--incremental=on` writes them, and the output is the same bytes.
3. `--optimize --debug` again, over those caches: same bytes, and no `.ecot` file changed.
4. `ECO_INCREMENTAL=1` with `--optimize` writes them.
5. `--incremental=on --no-cache` writes none.
6. A dev build writes them in the `dev` folder; a dev build with `--incremental=off` writes none.

### Step 9: documents and comments

- `docs/options.md`: a `--incremental` row among the `make` flags, the `--no-cache` row
  reworded, the `run` flags sentence, an `ECO_INCREMENTAL` row in 2a, an `incremental` row among
  the keys, and "only in an incremental build" on `names.unitCache` and `names.specState`.
- `docs/eco-run.md`: `--incremental` in the flag list; `--incremental=off` beside
  `eco run --no-cache`.
- `compiler/CMakeLists.txt`, the comment above `ECO_CACHES_OFF_CONFIG`: the native stages write
  no module files now either. Keep the file, so the stages do not depend on the default.
- `benchmarks/fe-loop-run.sh`, the header: the timed runs are builds that keep no caches;
  `EXTRA_FLAGS="--incremental=on"` times a cold build that writes them all.
- `local-dev/bench-history/selfbuild/README.md`: a note that sessions of 2026-12-26 and
  2026-12-27 wrote every cache and later ones write none (see "Decisions").
- `plans/incremental-front-end-05-skip-global-phase.md`: step 6 closes the item it lists as open.

### Step 10: measure and gate

1. Build the compiler with the change and take four runs by the method of step 0: default cold;
   `--incremental=on` cold; `--incremental=on` again without wiping; default once more over those
   caches. Expected, from 2026-12-28: 74.1 s, 92.0 s, 18.5 s and 47.6 s, all four the same bytes,
   the warm run with `CACHE hits=<all units> misses=0` and `STATE taken=<all>`.
2. Compare the list of files under `eco-stuff` (name, size, time) before and after the fourth
   run. It must not differ.
3. The output of the compiler without the change and with it, for the same source, must be the
   same bytes. (On 2026-12-28 the compiler that built the changed source and the compiler built
   from it gave the same bundle.)
4. Light checks: `elm-tests`; `run-compiler-io-tests`;
   `node --test test/scripts/build-modes.test.js`; `check-config-hash-coverage.py`; the cache
   gates with the native compiler, optimized: `check-unit-cache.py --mode verify`,
   `check-unit-cache.py --mode on --edits`, `check-state-file.py --edits`,
   `check-definitions.py`, `check-store-sweep.py`. All of these passed on 2026-12-28 (elm-tests
   23,949 passed; IO tests 63 passed, 5 skipped for the JVM tools; build-modes 8 of 8).
5. On the user's go, and not run on 2026-12-28: the bootstrap (with `check-incremental-build.py`
   and `run-eco-run-cli-tests` in it), `full`, the `eco run` E2E targets, `full-jvm`, and the
   heap-validate build. Expect stages 8a and 9b of the bootstrap to take about 20 s longer each:
   they used to take the module files stage 7a wrote, and now compile every module, which makes
   the fixed point a stronger check. (That they reused stage 7a's files was read from the CMake
   file, not observed.)
6. A self-build session for the history (`selfbuild.sh`), after the bootstrap.

## As built (2026-12-28)

Built on top of the spooky-relations work, from this text: the reference diff was not on the machine.
Differences from the steps:

- `Compiler/MonoOpt/LambdaHome.elm`, `check`, reads `Instance.print` too (step 6). It runs only
  under `mono.validate`.
- In step 6 `print` closes over the names and not over the collector, which holds every row.
- `test/scripts/check-relations.py` sets `ECO_INCREMENTAL` too (step 8). It is newer than this
  plan and builds with `--optimize` and the unit cache on.

Self-compile of one frozen source, one run each, by the method of step 0 in a project folder of its
own. All outputs are the same bytes (24,607,656), before and after.

| Build | Before | After |
|---|---|---|
| Default, cold | 91.0 s | 75.9 s |
| `--no-cache`, cold | 76.1 s | |
| `--incremental=on`, cold | | 90.9 s |
| `--incremental=on`, warm | | 18.0 s, 546 units and 57,359 specs taken |
| Default, over those caches | | 49.0 s, none of 1,765 files changed |

Global optimization: 2.3 to 1.2 s. The compiler built from the changed source compiles that source to
the bytes that the compiler before it made.

## Tried and not kept

Both were built on 2026-12-28 and are in the reference diff. Neither showed a gain above
run-to-run noise (about 1 s between identical runs), so they are left out.

- **No interface hash and no part hashes in a one-shot build with no recorded modules**
  (`Builder/Build.elm`: a `Keeping` record through `compile`, `compileAgainstAsked` and
  `writeObjectsAndFinalizeCompile`). `writeInterface` encodes and hashes every module's interface
  even when it writes nothing, and `compileAgainstAsked` hashes the asked part of every import.
  Nothing reads those hashes when the details record no module. Parse, check, build read 23.6 s
  with the change against 22.7 s without. To judge it properly, profile first:
  `sudo -n perf record -g` on a `--no-cache` build, inclusive time of `Interface.interfaceEncoder`,
  `Build.hashInterface`, `Interface.askedPart` and `ImportUse.asked`.
- **Fact names built only when facts are kept** (`Engine.noteReadOf` for `unionFact`,
  `kernelFact`, `targetFact`). Elm builds the string before `noteRead` tests whether facts are
  kept. Estimated under 0.1 s; not visible.

Also considered and left alone:

- **Turning the output format off with the setting.** No time to gain, two formats to keep
  working, and `eco run` needs the current one.
- **Skipping the encode and decode of each fresh module in "typed graph load"** (3.5 s). It is
  what lets id assignment share types (part 03: id assignment 3.7 to 0.39 s, peak memory 10.5 to
  6.1 GB), and ECOT_001 and ECOT_004 require every graph that reaches id assignment to be a
  decoded one.
- **Gating the order-free work of MONO_039 to MONO_041 and the parts of MONO_045.** They are how
  the passes work now; there is no old path to switch to, and the output would differ between the
  two values of the setting.

## Not in this plan

Found on the way, each its own piece of work:

- **The compiler's own size.** Of the 22,700 code lines added since 2026-12-16 about 22,000 are
  the incremental work, 3,300 of them in modules used only by checks and dumps (`LoopCheck`,
  `StaleCheck`, `StageDump`, `FlowCheck`, `NamesDump`, `Shuffle`). The solver's state record
  `Engine.S` grew from 834 to 1,145 type nodes and is written out in full in about 980
  signatures. Making its sub-records (`MonoKeys`, `StaleLog`, `LssStats`, `Env`) single-constructor
  types, at about 150 edit sites, would bring it under its old size. That this is why time grew
  twice as fast as lines is an inference from counts, not a measurement. Test: add one padding
  record field of about 310 nodes to `S` in the tree of 2026-12-16 and time it.
- **A cold build with the setting on encodes every typed module twice**, once for the `.ecot`
  file (`Build.writeTypedObjectsIfNeeded`) and once for the load
  (`Generate.streamLoadAndMerge`). Handing the bytes from the first to the second would save an
  estimated 2.5 to 3 s of the 92 s.
- **Stable naming is 0.9 to 1.2 s** of monomorphization in every build and cannot be turned off
  without changing the output.

## Decisions that are the user's

| Decision | Recommended |
|---|---|
| The default with `--optimize`: off, or on with `--incremental=off` where wanted | off: every test, bootstrap and benchmark build uses `--optimize`, and none of them wants caches unless it tests them |
| Whether off should also ignore module files an earlier build left, so that it is always a clean build | no for now: it changes what `--no-cache` does in a warm directory, which scripts use. Reading them is sound (they are checked by content) and only makes the build faster |
| `CLAUDE.md`, "Build modes": add that an optimized build keeps no caches | yes, one sentence |
| The self-build history: how to mark the change of method | a note in the README and a label on the first session after it; the step from about 92 s to about 74 s is the method, not the compiler |

## The nine parts (2026-12-26 and 2026-12-27)

All built. Each part's file has its steps, its checks and an "As built" section.

| Part | File | What |
|---|---|---|
| 01 | `incremental-build-costs-01-stale-importers.md` | A module is reused only against the interfaces it was compiled against; a killed build leaves nothing a later build trusts |
| 02 | `incremental-build-costs-02-interface-without-solver-indices.md` | The interface is built from the annotations before stamping |
| 03 | `incremental-build-costs-03-shared-types-in-id-assignment.md` | Id assignment rewrites a type without variables once per module |
| 04 | `incremental-build-costs-04-state-file-sections.md` | The state file has a section per home module; an unchanged section is copied as bytes |
| 05 | `incremental-build-costs-05-layout-in-slices.md` | A guard on the layouts code generation reads (LS1, LS2) |
| 06 | `incremental-build-costs-06-per-name-dependencies.md` | An importer depends on only the names it asks an import for |
| 07 | `incremental-build-costs-07-content-hashed-sources.md` | Sources, `elm.json` and local packages are checked by content |
| 08 | `incremental-build-costs-08-build-id-stamp.md` | The stamp uses the linker's build id |
| 09 | `incremental-build-costs-09-fragment-pack-and-pool-cache.md` | Descriptor pool units are cached, and no file time is set for units the manifest names (FP1 to FP4) |

Their result on devbox-xeon6, with every cache on: a clean build 99.4 to 94.9 s and 10.5 to
6.2 GB; a build with no edit 23.1 to 18.8 s; 23 of the 27 corpus edits in 19.1 to 20.4 s; the
modules compiled over those edits 790 to 51. The tables are in
`benchmarks/incremental-build-baseline.md`.

Still owed from them: the user's decision on the pack (part 09, FP5 to FP9), and part 08's static
musl build.

About 19 s of a build with the caches on stay whatever the edit: the whole-program passes after
monomorphization (about 10 s), loading the state file (about 1.8 s), the slices of every spec
(2.2 s), and loading every typed graph and assigning ids (about 2 s). Those need passes that run
on changed units only, which is a change of design and is not planned here.
