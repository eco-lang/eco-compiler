---
status: partial
updated: 2026-12-16
remaining: "implemented and its own gates green (elm-tests, eco-test-unit 35/35); deferred: running tests needs 10's eco/test package and 11's supervisor (runSupervisor is SupervisorPending.cpp, which fails loudly); building a native/JVM runner needs a native eco with --exposed-types (the bootstrap, on the user's go); the end-to-end smoke test on eco-test/tests/passing is 12's; Stage 1 (guida.js) cannot hand over to eco-test (effect modules are stubs there; Stage 2 can); the release bundle/Docker build and Windows are unbuilt"
---

# eco 0.3.0 explorations 09: the `eco-test` tool, its CLI and its build of the tests

Part of the series indexed in `plans/eco-0.3.0-elm-explorations.md` (outline C0, C1; decisions
D9, D13).

**Depends on:**
- 05 (elm-explorations/test compiles natively; `testDefaults` restored);
- 10 for the Elm package `eco/test` that the generated `Runner.elm` imports. The two plans can be
  built in parallel against the contract in "Contracts" below.

**Depended on by:** 11 (the supervisor is the second half of the same `eco-test` program; 09 hands
it a built runner and a run configuration), and 12 (the compatibility corpus, scale runs and the
other targets drive the CLI defined here).

## Goal

A C++ program `eco-test` with these properties:
- it has elm-test-rs's command line;
- it builds a tests project the way elm-test-rs does;
- it finds the exposed `Test` and `IndexedSuite` values through a new compiler query;
- it generates `Runner.elm` and builds it with `eco make --optimize --debug` (native and JVM; the JS
  runner is a dev-mode build, Design 7);
- it hands the result to the supervisor (11).

`eco test …` runs `eco-test …`. Everything lives in `/work/eco-test/`.

## Current state (verified 2026-12-16)

**elm-test-rs** (`/work/elm-test-rs`, Cargo 3.2.0; the build fetches the v3.0.1 binary in
`compiler/cmake/toolchain.cmake`, not this source).
- Arguments are parsed by `usage-rs` (`src/cli.rs`): `default_subcommand = "run"`,
  `unknown_flags = "error"`.
- Subcommands:
  - `run` (the default);
  - `init`;
  - `install` (not implemented: `install.rs` says to use `elm-json install --test`);
  - `make`;
  - `completions <shell>` (source 3.2.0 only: the fetched 3.0.1 binary has no `completions` and has
    a `help` subcommand instead).
- Global options:
  - `--elm-home <path>` (env `ELM_HOME`, else `~/.elm`);
  - `--project <path>` (default `.`, walked up to the `elm.json`);
  - `--compiler <path>` (default `elm`; a bare name is looked up in `PATH`);
  - `--offline`;
  - `-v` (repeatable).
- Make options (`make` and `run`):
  - `--watch`;
  - `--dependencies newest|oldest`;
  - `--report console|consoleDebug|json|junit|exercism` (default console);
  - `--output` (its only accepted value is `/dev/null`; anything else is a usage error);
  - `[PATH or GLOB]...`.
- Run options:
  - `--seed <u32>` (default: the current time's nanoseconds as u32);
  - `--fuzz <N>` (default 100, `NonZeroU32`: 0 is a usage error);
  - `--workers <N>` (default `available_parallelism`, else 1; `NonZeroU32`);
  - `--filter <string>`;
  - `--deno`.
- `console` becomes colour or no colour through `console_color_mode` (`main.rs`): `CLICOLOR_FORCE`,
  then `NO_COLOR`, then tty, then `CLICOLOR`.
- Exit codes:
  - usage error: `min(code, 1)` ("Exit code 2 is reserved for failing tests"); `--offline` with
    `--dependencies` is an error ("--offline is incompatible with --dependencies");
  - no test file: "No file was found in your tests/ directory. You can create one with:
    elm-test-rs init" (or "No file was found matching your pattern: …"), exit 1;
  - compile failure: 1;
  - otherwise the supervisor's code: 0, or 2 (a failure, a todo, only/skip, invalid, or no tests).

**elm-test-rs's tests project** (`make.rs`, `project.rs`, `deps.rs`, `init.rs`, `parser.rs`):
- The generated root is `<root>/elm-stuff/tests-<elmVersion>/`, holding `elm.json`,
  `src/Runner.elm`, `src/Reporter.elm` and `js/…`.
- Its `elm.json` is always an application:
  - `source-directories`: the project's source directories plus `tests/`, made relative to the
    generated root, plus `"src"`;
  - direct dependencies: for an app, `dependencies.direct ∪ test-dependencies.direct` (exact); for a
    package, the dependency and test-dependency ranges;
  - plus `mpizenberg/elm-test-runner` (exact 6.0.1 in source 3.2.0; 6.0.0 is what `~/.elm` holds)
    and `elm/json`;
  - solved with pubgrub, `Progressive` (offline first, then online newest).
- It checks that `elm-explorations/test` is present and in `2.0.0 <= v < 3.0.0`.
- Test files: with no arguments, every `.elm` under `<root>/tests` (a directory walk); otherwise each
  argument is a path or a glob. The module name comes from the path relative to the one source
  directory that contains it.
- Exposed values come from a `nom` parser (`parser.rs` `potential_tests`): the lowercase names in
  `exposing (…)`, or every top-level definition for `exposing (..)`.
- `templates/Runner.elm`: `tests = [ {{ potential_tests }} ] |> List.filterMap identity`, with each
  entry `check M.name`, sorted. `check` is patched in the compiled JS to recognise `Test` values
  (`run.rs` `kernel_patch_tests`).
- The root test is `Test.concat tests`.
- It compiles with `<compiler> make --output=<js> src/Runner.elm`, in dev mode, adding
  `--report json` when the run's report is `json`.
- Only values that *are* a `Test` are kept (the JS patch marks `Test.Internal` variants): a
  `List Test`, `() -> Test` or a record holding tests is silently skipped.

**The eco compiler.**
- `compiler/src/Terminal/Main.elm` registers `init`, `make`, `install`, `uninstall`, `bump`, `diff`
  (two `Terminal.disabled` slots). **There is no `test` command.**
- `Terminal/Terminal.elm` `app` intercepts `--help` anywhere in a command's arguments, then calls
  `cmdData.run chunks` (`List String -> Result Error (Task Never ())`).
- `make`'s flags are parsed in `Terminal/Main.elm` with `Chomp`. They include `--debug`,
  `--optimize`, `--output`, `--report`, `--docs`, `--builddir`, `--kernel-package`,
  `--local-package` (repeatable, `author/project=path`), `--refresh-registry`, `--config`,
  `--stats`, `--no-cache` and the settings flags. Each flag is declared twice: in `makeFlags` for
  help, and in the chomper.
- The backend is chosen by the output name (`Make.parseOutput`): `.js` JS, `.html` HTML, `.mlir`,
  `.jar` the JVM, `/dev/null` nothing, anything else native. There is no target flag.
- **Test dependencies.**
  - `Builder/Deps/Details.elm` `verifyApp` solves all four dependency sets of an application, but
    only `depsDirect` are foreign modules: "test dependencies' modules are not foreign modules of
    the project".
  - So `eco make` cannot build a module that imports `Test`, and `tests/` is not a source directory.
  - A generated project, as elm-test-rs makes, is still needed.
- `eco install [--test] [--yes] <pkg>` (`Terminal/Install.elm`, `Solver.addToApp … forTest`) adds a
  test dependency. The solver (`Builder/Deps/Solver.elm`) is a backtracking search over the registry,
  with `Online`/`Offline` connections; no CLI flag selects offline.
- **Interfaces.**
  - `Compiler/IR/Canonical/Interface.elm`: `InterfaceData.values : Dict Name (Can.Annotation Name)`,
    the inferred annotations of the exposed values (`fromModule` restricts to the exports).
  - Interfaces are stored per module as `.eci` (`Stuff.eciWithBuildDir`).
  - After a build, `Build.Artifacts` has `roots` and `modules`. A `Fresh` module carries its
    `I.Interface`. A `Cached` one has an `MVar CachedInterface`; when `Unneeded`, read the `.eci`
    with `I.interfaceDecoder`, as `Build.loadInterface` does.
- `--docs` is not a usable base: packages only, it needs annotations, and it skips cached modules.
- `Compiler/Docs/Type/Extract.elm` `fromType : Can.Type Name -> T.Type` and
  `Compiler/Docs/Type.elm` `encode` print a type in Elm syntax.
- The default `Reporting.terminal` style writes progress to stdout.
- **Bundled packages.** `Builder/Stuff.elm` `bundledPackages` lists `eco/kernel`, `eco/system` and
  `eco/experimental` at `../share/eco/<short>/<dir>` relative to the executable's directory
  (`Utils.nodeGetDirname`). `resolveBundledPackages` adds each one that is not given by
  `--local-package`, if installed.
- **The compiler never starts another program today.** eco/system's `ChildProcess.spawn` is a `Cmd`
  (`Connection = Integrated …` gives the child the parent's stdio; `onExit : Int -> msg`).
  `System.IO.run` (`compiler/src/System/IO.elm`) is a `Platform.worker` whose messages are tasks and
  which issues no other `Cmd`. Its callers are `Terminal/Main.elm` and `API/Main.elm`.
- **Stage 1.** `compiler/scripts/make-stage1-kernels.js` stubs every eco/system module that
  `compiler/src` imports, effect modules included. Importing `ChildProcess` adds it to Stage 1
  automatically.

**CMake and the bundle.**
- `eco` is `add_executable(eco EXCLUDE_FROM_ALL …)` in `compiler/CMakeLists.txt`, installed
  `RUNTIME DESTINATION bin COMPONENT Bundle` under `ECO_STATIC_MUSL` (plus `BundleDarwin` and
  `BundleWindows` variants).
- The bundle install rules are in the root `CMakeLists.txt` (`if(ECO_STATIC_MUSL)`). They copy each
  Elm package to `share/eco/<short>/<dir>` with `FILES_MATCHING` `elm.json`, `*.elm`, `*.js`,
  `artifacts.dat`, `typed-artifacts.dat`, `docs.json`, excluding `jvm`, `elm-stuff`, `node_modules`,
  `scripts` and the C++ folder.
- The `release` preset (`CMakePresets.json`) sets the static musl link flags as `_INIT` flags, so a
  plain `add_executable` is static too.
- `docker/static-build.Dockerfile` builds `--target eco` explicitly and checks `readelf` NEEDED on
  `eco` only.
- `runtime/src/platform/Spawn.{hpp,cpp}` (`spawnChild`, `pollChild`, `waitChild`, `killChild`,
  `releaseChild`) depend only on system headers. `test/CMakeLists.txt` already compiles
  `Spawn.cpp` straight into `mlir-equivalence` and `aot-e2e-runner`, with the
  `ECO_SPAWN_HAVE_ADDCHDIR_NP` check.
- `runtime/src/platform/PlatformPaths.hpp` (`currentExecutablePath`, `currentExecutableDir`) is
  header-only.
- `elm-kernel/src/json/JsonTape.hpp` (`Elm::JsonTape::Document::parse`, `member`, `element`) is a
  header-only JSON reader with no runtime dependency; `HeapConfigJson.cpp` uses it off-heap.
- There is no standalone JSON writer.

`projects/eco-test/` is an unrelated demo application (an image-frame program), not a test runner.

## Design

### 1. Layout of `/work/eco-test/`

```
eco-test/
  CMakeLists.txt          the eco-test executable (this plan) + the eco/test kernel library (10)
  README.md               user documentation (options, exit codes, IndexedSuite, targets)
  src/                    the C++ tool
    main.cpp              subcommand dispatch
    Cli.{hpp,cpp}         option parsing (this plan)
    Project.{hpp,cpp}     elm.json reading, the generated project (this plan)
    Discover.{hpp,cpp}    test files, module names, the --exposed-types query (this plan)
    Generate.{hpp,cpp}    Runner.elm from the template (this plan)
    Compile.{hpp,cpp}     running eco (this plan)
    JsonWrite.hpp         a small streaming JSON writer (this plan; 11 uses it too)
    Supervisor.*, Results.*, Report*.*   (11)
  package/                the Elm package eco/test (10)
  templates/Runner.elm    (this plan)
  tests/                  test projects (12)
```

### 2. The CLI: elm-test-rs's, plus eco's own options

Parsing is hand-written in `Cli.cpp`: no new dependency.

**elm-test-rs's options, same names and defaults:**

| Option | eco-test meaning |
|---|---|
| `run` (default subcommand), `init`, `make`, `install` | as elm-test-rs; `install` prints "use `eco install --test <package>`" and exits 1 |
| `completions <shell>` | not provided: prints "not supported" and exits 1 (documented; the fetched 3.0.1 has none either) |
| `help` | as `--help` (3.0.1 has the subcommand) |
| `--project <path>` | same: walk up to `elm.json` |
| `--compiler <path>` | the `eco` executable (see "Finding eco") |
| `--elm-home <path>` | sets `ECO_HOME` for the compiler runs (eco's package cache, `Builder/Stuff.elm` `getElmHome`) |
| `--offline` | accepted. eco-test itself makes no network call. It is passed on as nothing, because eco has no offline flag; documented as "eco's solver uses its registry cache, refreshed every 30 minutes". With `--dependencies` it is elm-test-rs's usage error |
| `-v` (repeatable) | the verbosity, given to the reporters (11) |
| `--watch` | rerun on changes, by polling modification times every 500 ms (no `notify` dependency) over `elm.json`, the source directories and `tests/` |
| `--dependencies newest\|oldest` | for packages only (Design 4). `oldest` is rejected with "not supported by eco" |
| `--report console\|consoleDebug\|json\|junit\|exercism` | same; `console` is colour or not by elm-test-rs's `console_color_mode` rules |
| `--output /dev/null` | accepted and ignored; any other value is a usage error, as in elm-test-rs |
| `--seed <u32>` | same default (time nanoseconds as u32) |
| `--fuzz <N>` | same, default 100, must be at least 1 |
| `--workers <N>` | same default (`std::thread::hardware_concurrency()`, else 1); must be at least 1 |
| `--filter <string>` | same |
| `--deno` | rejected: "use --target js" |
| `[PATH or GLOB]...` | same rules as elm-test-rs |

**eco-test's own options:**

| Option | Meaning |
|---|---|
| `--target native\|jvm\|js` | backend of the workers; default `native` (12 does `jvm` and `js`) |
| `--record-all` | a full record for every test (11) |
| `--only-id <ids>` | run only these test ids (comma-separated; `a-b` ranges allowed) |
| `--timeout <seconds>` | per-test timeout; 0 (default) means none, as elm-test-rs has none |
| `--results-dir <dir>` | where the run's files go (default `<generated root>/results/<timestamp>`) |
| `--local-package <author/project=path>` | repeatable; passed to every `eco make` (needed in the dev tree, as the E2E suites pass `eco/system`) |
| `--keep-results` | do not delete the results directory after a run with no failures (default: deleted) |

Exit codes are D13's and elm-test-rs's:
- 0: every test passes;
- 2: a failure, a todo, `only`/`skip`, invalid tests, or no tests;
- 1: a usage error, a compile error, no test file (elm-test-rs's message, with `eco-test init`), or a
  tool error.

### 3. Finding `eco` and the package

- **`eco`.** `--compiler`, else `$ECO`, else `<eco-test's dir>/eco[.exe]` (the bundle has both in
  `bin/`), else the build-tree path compiled in as `ECO_TEST_DEV_ECO` (the `eco` target's output),
  else `eco` on `PATH`.
- **The `eco/test` package.** `$ECO_TEST_PACKAGE`, else `<exe dir>/../share/eco/test/package`,
  else the source path compiled in as `ECO_TEST_DEV_PACKAGE` (`/work/eco-test/package`).
- This follows `EcoBootConfig.cpp`'s order (env, install tree, build path).

### 4. The generated project

**Location.** The generated root is `<root>/elm-stuff/eco-test/`, as the outline chose. It holds:
- `elm.json`;
- `src/Runner.elm`;
- `exposed.json` (the query's output);
- the eco build directory that `eco make` creates under it (`eco-stuff/…`);
- `bin/` for the built runner (`runner`, `runner.jar` or `runner.js`).

**Its `elm.json` is an application:**
- `source-directories`: the project's directories plus `tests` (if it exists), made relative to the
  generated root, plus `"src"`. A package's source directory is `src`.
- **Application project:**
  - `dependencies.direct` = the project's `dependencies.direct` ∪ `test-dependencies.direct`;
  - `dependencies.indirect` = the two indirect sets, minus anything now direct;
  - plus `"eco/test": "1.0.0"` in `direct`;
  - every version is the pinned one, so no solving is needed.
  - eco/test's own dependencies (10: `elm/core`, `elm/json`, `elm/random`,
    `elm-explorations/test`) are always already in the solution, because elm-explorations/test
    depends on the other three. eco-test checks this and names any missing one.
- **Package project.** There are no pins, so versions must be chosen. eco-test does not solve:
  1. it writes a scratch application in `<gen>/solve/` (`elm.json` with `elm/core` only);
  2. it runs `eco install --yes <pkg>` for each dependency and test dependency, through `eco`, as
     `--dependencies newest` does;
  3. it reads the resulting pins, and checks that each one is inside the package's range. Any that is
     not is reported with the range, and eco-test exits 1.
  4. The pins are cached in `<gen>/solve/` and redone only when the package's `elm.json` changes.
- **Checks, as elm-test-rs makes them:** `elm-explorations/test` is present ("Try running
  `eco-test init` first"), and its version is in `2.0.0 <= v < 3.0.0`.
- `elm.json` is rewritten only when its text changes, so the compiler cache stays warm.
- **`eco/test` itself** is passed as `--local-package eco/test=<package dir>` on every compiler call,
  together with the user's `--local-package` options.

### 5. Finding the tests: `eco make --exposed-types`

**The flag.** `--exposed-types=<file.json>` on `eco make`. The modules are the `.elm` files given to
`make`, as for any app build. The JSON goes to the file, not stdout, because the default reporting
style prints progress on stdout (`--docs` does the same).

eco-test runs, in the generated root:
```
eco make --output=/dev/null --builddir=eco-test-query --exposed-types=exposed.json \
    --local-package eco/test=<dir> [user --local-package...] <test files...>
```
- **No mode flags.** `--optimize --debug` is rejected for `/dev/null` (and for `.js`/`.html`):
  `Make.optimizeAndDebugConflict` refuses `Prod {debugAllowed}` unless `shouldUseTypedOpt`, which
  is true only for MLIR, native and `.jar` outputs (`MakeCannotOptimizeAndDebug`). A test module may
  use `Debug`, so `--optimize` alone is not possible either.
- **Its own build directory.** The query is an untyped build, the runner a typed one. In one build
  directory they would fight: `Details.handleCachedDetailsWithFingerprint` regenerates the details
  whenever `needsTypedOpt` differs from the cached `hasTypedOpt`, so alternating them regenerates
  each time. `--builddir=eco-test-query` keeps the query's cache warm on its own; the cost is a
  second front-end pass over the test modules on a cold build (12 measures it). (Letting `DevNull`
  take the typed path when `--exposed-types` is given would share one cache; that is a larger
  compiler change, left as a later optimisation.)

**The JSON, version 1:**
```json
{ "version": 1,
  "modules": [
    { "name": "Tests", "path": "/abs/tests/Tests.elm",
      "values": [
        { "name": "suite", "type": "Test",
          "head": [ { "package": "elm-explorations/test", "module": "Test", "name": "Test" },
                    { "package": "elm-explorations/test", "module": "Test.Internal", "name": "Test" } ] },
        { "name": "helper", "type": "Int -> Test", "head": [] } ] } ] }
```
- `type` is `Compiler.Docs.Type.encode (Extract.fromType t)` of the annotation's type.
- `head` is the chain of type constructors the value's type *is*:
  - empty if the annotation has free variables, or if the type is a function, record, tuple or unit;
  - otherwise, starting from the type, each `TAlias` adds its `(package, module, name)` and
    continues into its `Holey`/`Filled` body;
  - a `TType` with no arguments adds its entry and stops;
  - a `TType` with arguments gives `[]` for its entry's purpose.
- `module` and `package` come from the `ModuleName.Canonical`.

eco-test keeps a value when its `head` contains one of:
- `elm-explorations/test:Test.Test` (the alias, for an annotated `suite : Test`);
- `elm-explorations/test:Test.Internal.Test` (an unannotated value has the inferred type without the
  alias);
- `eco/test:Test.Indexed.IndexedSuite`.

**Where it lives in the compiler:**
- `Terminal/Make.elm`: `FlagsData.exposedTypes : Maybe String`, `exposedTypesFile` (the help
  `Terminal.Parser`) and `parseExposedTypesFile` (must end in `.json`, as `parseDocsFile`).
- `Terminal/Main.elm`: the flag in `makeFlags` and `Chomp.chompNormalFlag "exposed-types" …` in
  the chomper, after `docs`; the constructor lambda gains the field.
- A new module `Builder/ExposedTypes.elm`:
  `write : FilePath -> FilePath -> Maybe String -> Build.Artifacts -> Task Never ()` (root, build
  directory, output file). It walks `Artifacts.roots`. For each `Inside name` root it finds the
  module in `Artifacts.modules`: `Fresh` gives the interface directly; `Cached` reads its `.eci`
  (`Stuff.eciWithBuildDir`, `I.interfaceDecoder`). An `Outside name iface …` root (a file outside
  the source directories) carries its interface in the root itself. It encodes with
  `Compiler.Json.Encode` and writes with `E.write`.
- `Make.handleArtifacts` calls it when the flag is set, for every output kind, `DevNull` included.
- It uses only existing Elm modules and file IO, so stock `elm make` (Stage 1) still builds the
  compiler.

### 6. `Runner.elm`

`eco-test/templates/Runner.elm`:
```elm
module Runner exposing (main)

{{ imports }}
import Eco.Test.Worker
import Test exposing (Test)
import Test.Indexed exposing (IndexedSuite)


plainTests : List Test
plainTests =
    [ {{ plain_tests }} ]


indexedSuites : List IndexedSuite
indexedSuites =
    [ {{ indexed_suites }} ]


main : Eco.Test.Worker.Program
main =
    Eco.Test.Worker.worker { plain = plainTests, indexed = indexedSuites }
```
- `imports` are the sorted `import M` lines.
- Each list is the sorted `M.name` entries, joined by `"\n    , "`, as elm-test-rs does.
- An empty list renders as `[]`.
- No port and no `check` patch: discovery is static.
- `Eco.Test.Worker.worker` and `Program` are 10's contract.

### 7. Building the runner

```
eco make --optimize --debug --output=bin/<runner|runner.jar|runner.js> \
    --local-package eco/test=<dir> [user --local-package...] src/Runner.elm
```
- This runs in the generated root, with the stdio inherited, so compile errors show as they are.
- A non-zero exit means eco-test exits 1, as elm-test-rs does on a compile error.
- With `--report json`, `--report=json` is added, as elm-test-rs does, so compile errors come out as
  JSON; otherwise the user sees eco's own error output.
- **Native and JVM:** optimized mode with `Debug` allowed (CLAUDE.md "Build modes"), as every
  test-like build must be. `.jar` outputs use their own build directory (`jvm`, `Make.buildDirFor`)
  and config (`EcoConfigLoader.loadForJar`), which is fine.
- **JS (`--target js`) is a dev-mode build (no mode flags).** `--optimize --debug` is rejected for
  `.js`, and `--optimize` alone refuses `Debug`, which the vendored ConsoleDebug reporter and users'
  tests use. elm-test-rs also builds in dev mode, and elm-explorations/test's `HtmlAsJson.js` only
  works there (05). This is a stated exception to CLAUDE.md's "every test build is optimized":
  the JS target exists to match elm-test-rs. For the same reason the JS query and runner can share
  the default dev build directory.

### 8. `eco test` forwards to `eco-test`

`Terminal/Main.elm`'s `main` is `IO.run app`: a `Platform.worker` that only performs Tasks, so it
cannot issue `ChildProcess.spawn` (a `Cmd`). The forwarding is therefore decided **before**
`Terminal.app`, which stays as it is:

- **`System.IO` gets a second entry point,**
  `runOrHandOver : Task Never (Maybe ( String, List String )) -> Task Never () -> Program`.
  `init` performs the first Task (the dispatch). `Nothing` → it performs the second Task exactly as
  `run` does. `Just ( path, args )` → it returns
  ```elm
  ChildProcess.spawn path args
      (let o = ChildProcess.defaultSpawnOptions (ChildProcess.Integrated (\_ -> Started)) Exited
       in { o | shell = ChildProcess.NoShell })
  ```
  (`defaultSpawnOptions : Connection msg -> (Int -> msg) -> SpawnOptions msg` is a function, not a
  record; its default `shell` is `DefaultShell`, which joins the arguments unquoted for `/bin/sh`,
  so `NoShell` is required). On `Exited code` it performs `Exit.exitWith code` (the child's code;
  `onExit` gives `128 + n` for a signal). Its `subscriptions` include `System.onSignalInterrupt`
  and `System.onSignalTerminate` mapped to a no-op while the child runs: Ctrl-C reaches both
  processes, and eco must outlive eco-test to pass on eco-test's code (else the shell sees eco's
  death by SIGINT instead of eco-test's exit 1).
- **The dispatch** (`Terminal/Test.elm`, `forward : Task Never (Maybe ( String, List String ))`):
  reads the arguments (`Utils.envGetArgs`); if the first is `test`, finds `eco-test`
  (`$ECO_TEST_BIN`, else `<Utils.nodeGetDirname>/eco-test[.exe]`) and returns the rest of the
  arguments unchanged. A missing binary prints "eco-test is not installed next to eco (looked in …)"
  and exits 1. Because this runs before `Terminal.app`, `eco test --help` reaches eco-test's help,
  and no new command kind or change to `app`'s type is needed.
- `Terminal/Main.elm`: `main = IO.runOrHandOver Test.forward (app |> Task.andThen …)`, and `test`
  takes the first `Terminal.disabled` slot only as a help entry (`eco --help` lists it; its `run`
  is never reached). `API/Main.elm` keeps `run`.
- **Stage 1.** `ChildProcess` becomes a Stage 1 stub module automatically
  (`make-stage1-kernels.js`). On node, `Eco/Kernel/ChildProcess.js` does the spawn, so
  `node compiler/bin/index.js test` works too.

### 9. `eco-test init`

As elm-test-rs:
- run `eco install --test --yes elm-explorations/test` through `eco`;
- write `tests/Tests.elm` from `eco-test/templates/Tests.elm` (a copy of elm-test-rs's, under its
  BSD-3 licence, with attribution) if it is missing.

It does not add `eco/test`: the generated project always has it. Users who import `Test.Indexed`
may list it in `test-dependencies` once `bundledPackages` knows it (step 9).

## Contracts with the other plans

- **With 10:** the package `eco/test` exposes `Eco.Test.Worker` with
  `type alias Program = Platform.Program () Model Msg` and
  `worker : { plain : List Test, indexed : List IndexedSuite } -> Program`, and `Test.Indexed` with
  the type `IndexedSuite`. Its `elm.json` dependencies are a subset of `elm/core`, `elm/json`,
  `elm/random`, `elm-explorations/test`.
- **With 11:** `Cli.hpp` produces a `RunConfig`:
  ```cpp
  struct RunConfig {
      std::filesystem::path generatedRoot, runner, resultsDir;
      enum class Target { Native, Jvm, Js } target;
      uint32_t seed; uint32_t fuzz; unsigned workers; std::optional<std::string> filter;
      enum class Report { ConsoleColor, ConsoleNoColor, ConsoleDebug, Json, Junit, Exercism } report;
      int verbosity; bool recordAll; bool keepResults; double timeoutSeconds;
      std::vector<std::pair<uint64_t, uint64_t>> onlyIds;   // half-open ranges
      std::vector<std::string> globs, paths;                // for the json reporter's runStart
  };
  int runSupervisor(const RunConfig&);                      // returns the exit code
  ```
- **With 12:** the option names above, and `--target`.

## Steps

1. **`eco make --exposed-types`** (compiler).
   - Write `Builder/ExposedTypes.elm` and the flag, per Design 5.
   - Add a front-end test `compiler/tests/Terminal/ExposedTypesTest.elm`. It encodes the head chain
     of: an annotated `Test`, an unannotated `Test`, `Int -> Test`, `List Test`, an `IndexedSuite`,
     and a type with a free variable. It drives the pure encoder, not the CLI.
   - Add the flag to `docs/options.md` §1.
2. **The folder and CMake.**
   - Create `eco-test/` with `CMakeLists.txt`, `README.md` and `src/main.cpp`.
   - `add_executable(eco-test <explicit list of sources> ${CMAKE_SOURCE_DIR}/runtime/src/platform/Spawn.cpp)`
     (an explicit list, not a glob: CMake globs at configure time, so a new file would not be built
     until a reconfigure), with include directories `runtime/src` (for `platform/Spawn.hpp` and
     `PlatformPaths.hpp`) and `elm-kernel/src/json` (for `JsonTape.hpp`).
   - Copy the `ECO_SPAWN_HAVE_ADDCHDIR_NP` check from `test/CMakeLists.txt`.
   - `target_compile_definitions` for `ECO_TEST_DEV_ECO` and `ECO_TEST_DEV_PACKAGE`. `eco` is defined
     in `compiler/CMakeLists.txt` (`EXCLUDE_FROM_ALL`), so `add_subdirectory(eco-test)` comes after
     `add_subdirectory(compiler)` and the definition is `$<TARGET_FILE:eco>` only under
     `if(TARGET eco)` (the `jvm`/`native` presets still have it; a front-end-only preset may not).
   - Root `CMakeLists.txt`: `add_subdirectory(eco-test)`. The target is in ALL; it needs neither
     LLVM nor the JVM.
3. **Bundle and release.** In the root `CMakeLists.txt`'s bundle section:
   - `install(TARGETS eco-test RUNTIME DESTINATION bin COMPONENT Bundle)`, and the
     `BundleDarwin`/`BundleWindows` twins next to `eco`'s;
   - `install(DIRECTORY eco-test/package/ DESTINATION share/eco/test/package …)` with the same
     `FILES_MATCHING` and exclusions as `experimental-kernel`, also excluding `cpp/` and `tests/`
     (the package's own test project).

   `docker/static-build.Dockerfile`: build `--target eco eco-test` and add `eco-test` to the
   `readelf` NEEDED check.
4. **`Cli.cpp`, `main.cpp`.** Implement Design 2. Add a unit test `eco-test/tests/unit/CliTest.cpp`,
   built as `eco-test-unit` (not in ALL), which checks every option, its default, and the error
   paths.
5. **`Project.cpp`.** Implement Design 4:
   - read `elm.json` with `JsonTape`;
   - write it with `JsonWrite.hpp` (key order as written, four-space indent as `elm` and `eco`
     write `elm.json`);
   - the package path runs `eco install` through `spawnChild` with `StdioMode::Pipes` and
     `shellKind = kShellNone` (`SpawnSpec`'s default is the shell), draining both pipes while it
     waits (a child that fills a pipe buffer would otherwise block forever), and shows the output
     only on failure.

   Unit tests cover an application, a package, a missing elm-explorations/test, and a too-new one.
6. **`Discover.cpp`.** Implement Design 5's caller: collect the files, run the query, read
   `exposed.json`, and classify the values.
   - Two files claiming the same module are an error, as in elm-test-rs.
   - An unknown `version` in `exposed.json` is an error naming both versions.
7. **`Generate.cpp` and `templates/Runner.elm`.** Implement Design 6. Rewrite only on change.
8. **`Compile.cpp`.** Implement Design 7, with `--target` mapping to the output name.
9. **`Builder/Stuff.elm`.** Add `( Pkg.ecoTest, "../share/eco/test/package" )` to `bundledPackages`
   and `ecoTest : Name` to `Compiler/Elm/Package.elm`. Then an application that lists `eco/test` in
   its test dependencies still builds with plain `eco make`; `verifyApp` solves all four sets. This
   is the second compiler change (see Corrections).
10. **`eco test`.** Implement Design 8: `System/IO.elm` `runOrHandOver`, `Terminal/Test.elm`
    `forward`, and `main` and the help entry in `Terminal/Main.elm`. Add a front-end test of the pure
    part of the dispatch (argument list → `Maybe (path, args)` given a lookup result), that
    `test --help` is passed through unchanged.
11. **`init`, `--watch`.** Implement Design 9 and the polling watcher.
12. **Docs.**
    - `docs/build-targets.md`: `eco-test` under "Runtime executables" or a new "Tools" table, and
      `eco-test-unit` under "Test executables".
    - `eco-test/README.md`: the CLI and exit codes.
    - `docs/testing.md`: the user-facing section is 12's.

## Tests

- `compiler/tests/Terminal/ExposedTypesTest.elm` (step 1) and the dispatch test (step 10), run by
  `elm-tests`.
- `eco-test-unit` (steps 4–7): CLI, `elm.json` generation for an application and a package,
  `exposed.json` classification, template rendering. It is pure C++, with no compiler call.
- An end-to-end smoke test, in 12's corpus: `eco-test` on `eco-test/tests/passing` builds the
  runner. Running it needs 10 and 11.

## Gates

- `cmake --build build --target elm-tests` (output to `/tmp/test_output.txt`, once), for the
  compiler changes.
- `cmake --build build --target eco-test eco-test-unit`, then run `build/eco-test/eco-test-unit`
  once.
- The bootstrap is part of the series' end gate, because the compiler gains a flag, a command and a
  bundled package. It runs on the user's go.

## Corrections to the outline

- **D9 says `--exposed-types` "is the only change to the compiler".** Three more are needed:
  - the `eco test` forwarding and `System.IO.runOrHandOver` (the compiler cannot start a process
    today);
  - `Pkg.ecoTest` in `bundledPackages`;
  - 05's `testDefaults`.
- **The flag's argument.** The outline writes `--exposed-types <modules>`. The modules are `make`'s
  ordinary file arguments, and the flag names the JSON output file, as `--docs` does, because
  progress output owns stdout.
- **C1.1 lists `--report console|json|junit|exercism`.** elm-test-rs also has `consoleDebug`, and the
  global options `--project`, `--compiler`, `--elm-home`, `--offline`, `-v`, `--watch` and
  `--dependencies`. All are mirrored here.
- **D12/C0 place the C++ kernel in `package/cpp/` "laid out as `experimental-kernel/` is".**
  `experimental-kernel/` keeps its C++ in `src/eco-experimental/<Mod>/`. This series keeps the
  user's `package/cpp/`, which also keeps C++ out of the installed package's `src/`.

## Unverified / risks

- **The package path runs `eco install --yes` per dependency.** This picks the newest compatible
  version given the earlier picks, not a joint solution of the package's ranges. A range conflict is
  reported, not solved around. Packages with tight ranges may need a manual pin; documented.
- **The query's separate build directory** costs a second front-end pass over the test modules
  and their dependencies on a cold run (the runner build cannot reuse it). Measure it once in 12;
  if it matters, make `DevNull` typed under `--exposed-types` (Design 5).
- **`ChildProcess` in Stage 1.** The stub generator rewrites effect modules, but the compiler has
  never imported one with a live `Cmd`. Step 10's Stage 1 check is `node compiler/bin/index.js test
  --help` printing eco-test's help.
- **Signals while forwarding.** eco ignores SIGINT/SIGTERM while eco-test runs, through the
  eco/system subscriptions; whether those subscriptions install a handler that also works on the
  JS (Stage 1) and JVM-built compiler is unverified.
- **Windows.** The forwarding uses `CreateProcessW` through `spawnChild` (unverified on Windows,
  low priority). `eco-test.exe` lookup adds `.exe`.
- **`--watch` by polling** is a simplification of elm-test-rs's `notify`-based watcher. Its
  behaviour on very large trees is unmeasured.

## Review (2026-12-16)

Adversarial review against elm-test-rs (source 3.2.0 and the fetched 3.0.1 binary's `--help`),
`compiler/src/Terminal/*.elm`, `Builder/Deps/Details.elm`, `Builder/Build.elm`,
`system-kernel/src/ChildProcess.elm` and `runtime/src/platform/Spawn.hpp`.

**Changed:**
- **The query command could not run** (Design 5): `eco make --optimize --debug --output=/dev/null`
  is refused (`Make.optimizeAndDebugConflict`: only MLIR, native and `.jar` outputs may combine
  them). And an untyped `/dev/null` build next to the typed runner build in one build directory
  regenerates the details every time (`needsTypedOpt /= hasTypedOpt`). The query now has no mode
  flags and its own `--builddir`. `Outside` roots handled.
- **The JS runner** (Design 7) cannot be `--optimize --debug` either; it is a dev-mode build, as
  elm-test-rs's, and as `HtmlAsJson.js` requires. Written as an exception to CLAUDE.md's build-mode
  rule (decision for the user, see below).
- **CLI** (Design 2): `--output` accepts only `/dev/null`; `--workers` and `--fuzz` reject 0;
  `--offline` with `--dependencies` is an error; the fetched 3.0.1 binary has `help` and no
  `completions`; the no-test-file message and exit 1; `--report json` passes `--report=json` to the
  compiler as elm-test-rs does; only values that are a `Test` are discovered (stated).
- **`eco test` forwarding** (Design 8) was wrong in three places: `defaultSpawnOptions` is a
  function, not a record; its default shell would re-split the arguments (`NoShell` needed); and
  `IO.run` cannot issue a `Cmd`. Redesigned: a dispatch Task before `Terminal.app` (so no change to
  `app`'s type and no new command kind), `System.IO.runOrHandOver`, and SIGINT/SIGTERM ignored by eco
  while eco-test runs, so eco-test's exit code reaches the shell.
- **CMake** (step 2): no source glob (configure-time glob trap); `$<TARGET_FILE:eco>` only under
  `if(TARGET eco)` after the compiler subdirectory. Bundle excludes the package's `tests/`.
- **Spawning `eco install`** (step 5): `kShellNone`, and the pipes drained while waiting.
  `elm.json` is written with four-space indent (it said two).

**Checked and found correct:** elm-test-rs's generated project, `console_color_mode`, exit codes,
`Interface.values`, `.eci` loading, `bundledPackages`, the `Spawn.cpp` compile flags, the static
link of a plain `add_executable` under the release preset.

**Still unverified:** the query's second front-end pass cost; `eco install`'s non-joint solve for
packages; signal subscriptions in the Stage 1/JVM compiler; Windows.

## Implementation notes (2026-12-16)

### What was built

**Compiler (Elm; Stage 1 still builds with stock `elm make`):**
- `compiler/src/Builder/ExposedTypes.elm` (new): the `--exposed-types` JSON (Design 5), from the
  build's `Artifacts` (fresh interfaces, or the cached `.eci` of a `Cached` module), modules and
  values sorted. `head` opens aliases (Holey and Filled) and stops at the first `TType` without
  arguments; a function, a type with arguments or a type with any variable gets `[]`.
- `compiler/src/Terminal/Make.elm`: the flag (`exposedTypesFile`, `parseExposedTypesFile`, which
  requires `.json`), threaded to `BuildContext`; `handleArtifacts` writes the file before any output,
  so it works with every output kind, `/dev/null` included. `Terminal/Main.elm`: the flag in
  `makeFlags`.
- `compiler/src/Terminal/Test.elm` (new): `forward` (Design 8) with its pure part (`decide`,
  `binaryName`) separated for tests. `compiler/src/System/IO.elm`: `runOrHandOver`, with the signal
  subscriptions only while the child runs. `Terminal/Main.elm`: `main = IO.runOrHandOver Test.forward
  ...`, and `test` as a help-only command in the first disabled slot.
- `Compiler/Elm/Package.elm` `ecoTest`; `Builder/Stuff.elm` `bundledPackages` gains
  `( Pkg.ecoTest, "../share/eco/test/package" )`.
- Tests: `compiler/tests/Terminal/ExposedTypesTest.elm` (head of annotated/inferred `Test`,
  functions, `List Test`, `IndexedSuite`, aliases, variables, records; the JSON encoding) and
  `compiler/tests/Terminal/TestDispatchTest.elm` (`test --help` passed through unchanged, argument
  order, non-`test` commands, missing binary, `.exe`).

**`/work/eco-test/` (C++20, about 4,000 lines with the tests):** `CMakeLists.txt` (explicit source
lists; `eco-test` in ALL, `eco-test-unit` not; the `ECO_SPAWN_HAVE_ADDCHDIR_NP` check;
`ECO_TEST_DEV_ECO` under `if(TARGET eco)`; `eco_test_install_bundle`), `cmake/EmbedText.cmake`,
`templates/Runner.elm`, `templates/Tests.elm`, `README.md`, and in `src/`: `Cli` (Design 2),
`Project` (Design 4), `Discover` (Design 5's caller), `Generate` (Design 6), `Compile` (Design 7's
command lines, `runCaptured`/`runInherited` over `spawnChild` with `kShellNone`), `FrontEnd` (Design
3 and the whole build: project, generated `elm.json`, package solve, query, classification,
`Runner.elm`, runner build; `init`), `Watch` (polling), `JsonWrite.hpp`, `main.cpp`,
`Supervisor.hpp` (the seam) and `SupervisorPending.cpp`. Unit tests in `tests/unit/`
(`UnitTest.hpp` is a small registry harness 11 can reuse).

Root `CMakeLists.txt`: `add_subdirectory(eco-test)` after the compiler, and
`eco_test_install_bundle(Bundle|BundleDarwin|BundleWindows)` in the three bundle sections.
`docker/static-build.Dockerfile`: builds `eco eco-test` and checks NEEDED on both. Docs:
`docs/options.md` (`--exposed-types`, the `test` command), `docs/build-targets.md` (Tools:
`eco-test`; Test executables: `eco-test-unit`).

### The seam with 11

`main.cpp` calls `runSupervisor(makeRunConfig(...))` (`Supervisor.hpp`, the contract's signature)
for `run`; `make` stops after the runner build. `SupervisorPending.cpp` defines `runSupervisor` to
print that the runner is built (with its path) and that running is plan 11's, and return 1. 11
replaces that file with its `Supervisor.cpp` in `ECO_TEST_CORE_SOURCES`. `RunConfig` is exactly the
contract's; `paths` holds the absolute test files, `globs` the command-line arguments, `resultsDir`
is absolute (`--results-dir`, else `<gen>/results/<YYYYmmdd-HHMMSS>-<pid>`, not created by 09).

### Deviations

- **No `path` field in `exposed.json`.** The artifacts do not carry a module's file; eco-test
  knows the files and their module names itself. The format is otherwise Design 5's, version 1.
- **Stage 1 cannot hand over to eco-test.** `stock-elm-rewrite.js` turns eco/system effect modules
  into plain modules whose `command` is a stub, so `ChildProcess.spawn` crashes in `guida.js`
  ("TODO in module `ChildProcess` ... effect"); Design 8's "on node ... works too" is wrong for
  Stage 1. Stage 2 (`eco-boot.js`, built by guida, with live effects) works: see the results.
  The missing-binary path works in Stage 1 too. Making Stage 1 spawn would need an effect-manager
  override in the Stage 1 link pass; not done (Stage 1 is not shipped).
- **eco's output is captured, not inherited** (Design 7 said inherited): both pipes are drained and
  replayed on stderr when a step fails (or always with `-v`), so stdout carries only the report
  (`--report json/junit`) and eco's stdout progress never mixes into it. eco's colours are lost.
- **The package scratch application starts with `elm/core` 1.0.5 and `elm/json` 1.1.3** (Design 4
  said `elm/core` only): eco refuses an application without `elm/json` ("MISSING DEPENDENCY ... It
  helps me handle flags and ports"), found by the package smoke test. `checkPins` still checks
  elm/json against the package's range.
- **The generated `src/` is created before the query**: eco checks every source directory exists.
- **elm-test-rs's source is not in the tree** (`/work/elm-test-rs` does not exist); the reference
  was the fetched 3.0.1 binary's help and behaviour. Consequently `templates/Tests.elm` is an
  original module, not a copy of elm-test-rs's, and needs no attribution.
- **Include directory `elm-kernel/src`** (JsonTape as `json/JsonTape.hpp`) instead of
  `elm-kernel/src/json`, because that directory has its own `JsonWrite.hpp`.
- **CLI:** `--fuzz 0` is rejected (as the plan says; 3.0.1 accepts it). `--deno` is rejected with
  a pointer to `--target js`; `--dependencies oldest` is rejected as unsupported. `--compiler` and
  `--local-package` also apply to `init`. An option not valid for the subcommand is a usage error
  naming it, as clap does.
- **`ExposedTypes.write`** fails as `Exit.Make` (`MakeBadGenerate GenerateCannotLoadArtifacts`)
  when a cached interface cannot be loaded.

### Results (2026-12-16, this container)

- `cmake --build build --target guida`: Stage 1 builds with stock elm.
- `cmake --build build --target elm-tests`: 918 passed, 0 failed; 22,668 passed, 0 failed (baseline
  22,647: +21, the two new test modules).
- `cmake --build build --target eco-test eco-test-unit`: clean (also no warnings from eco-test's own
  files under `-Wall -Wextra`); `build/eco-test/eco-test-unit`: 35 passed, 0 failed.
- `cmake --build build --target eco-boot` (Stage 2): built, so no `Debug` remnant in the compiler.
  With it: `eco test --version` prints eco-test's version (rc 0); `eco test --seed 1 --seed 2`
  gives eco-test's usage error (rc 1); arguments with spaces and an empty argument reach the child
  unchanged, and its exit code 7 is eco's; a missing `$ECO_TEST_BIN` prints the "not installed"
  message (rc 1); SIGINT and SIGTERM sent to eco while the child runs are ignored, and eco exits
  with the child's code (5).
- Smoke tests of `eco-test` against Stage 1 (`--compiler` a wrapper of `node compiler/bin/index.js`,
  `ECO_TEST_PACKAGE` a stub eco/test with the contract's `Eco.Test.Worker` and `Test.Indexed`):
  - an application: query, `exposed.json`, `Runner.elm` (an inferred `Test` value and an
    `IndexedSuite` found; a function `Int -> Test` skipped), `--target js` runner built
    (`bin/runner.js`); `run` reaches `SupervisorPending` (rc 1); the native runner build fails at
    `lowerAndLink`, which Stage 1 lacks (rc 1);
  - Stage 2 compiles the generated `Runner.elm` with `--optimize --debug` to `.mlir`;
  - a package: scratch solve, pins checked, generated `elm.json`, JS runner built; a second run uses
    the cached solve (0.8 s in all);
  - `init` adds elm-explorations/test and writes `tests/Tests.elm`, which then builds;
  - a type error in a test: rc 1, eco's error on stderr, stdout empty; a glob matching nothing:
    elm-test-rs's message, rc 1; `--watch` rebuilds after a file is touched.

### Unverified

- Running any test (10 and 11); a native or JVM runner build (needs a native eco with
  `--exposed-types`, i.e. the bootstrap; and a JVM compiler); the JVM compiler's hand-over and signal
  handling.
- The release bundle (`eco_test_install_bundle`, the static link, the Docker NEEDED check): not
  built here. Until 10 creates `eco-test/package/elm.json`, the bundle configure warns and installs
  eco-test without the package.
- Windows (`eco-test.exe`, `CreateProcessW` forwarding).
- The query's second front-end pass cost (12 measures it); the non-joint package solve on real
  packages with tight ranges.

### For later sub-plans

- **10:** the package goes in `eco-test/package/` (`elm.json` there is what `findTestPackage` and
  the bundle rule look for; `cpp/` and `tests/` are left out of the bundle). Its `elm.json`
  `version` is what the generated `elm.json` pins `eco/test` to, and its dependencies are checked
  against the project's solution. The kernel library's CMake goes into `eco-test/CMakeLists.txt`.
- **11:** replace `src/SupervisorPending.cpp` by `Supervisor.cpp` in `ECO_TEST_CORE_SOURCES`;
  reuse `JsonWrite.hpp`, `Compile.hpp`'s `runCaptured`, and `tests/unit/UnitTest.hpp` (add sources
  to `eco-test-unit`). `--watch` calls `buildAndRun` repeatedly, so the supervisor must be
  re-entrant. `RunConfig::report` already resolves `console` to colour or not.
- **12:** the end-to-end smoke test on `eco-test/tests/passing`; `eco test` through Stage 1 does
  not work (use Stage 2 or native).
