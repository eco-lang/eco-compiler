# Options and Flags Reference

This page lists every flag, option and switch that changes how Eco builds, compiles or runs. It covers:

- the Elm front-end (`eco make` and the other commands, `ECO_*` environment variables, `eco-config.json`),
- the C++ backend tools (`eco-boot-native`, `ecoc`, `ecogen`, the test runners) and the lowering environment variables,
- the runtime heap and garbage collector (`ECO_HEAP_CONFIG` JSON keys and `ECO_GC_*` environment variables),
- build-time configuration (CMake options, cache variables, presets, preprocessor switches).

Every default was read from the source; `Source` columns give `path:line`, checked on 2026-09-28. Line numbers drift, so treat them as a starting point.

## Where settings come from

| Stage | How you set it | Read by | Section |
|---|---|---|---|
| Configure / build | `cmake --preset …`, `-DECO_…=ON` | CMake, the C++ preprocessor | [Build-time configuration](#build-time-configuration) |
| Front-end compile | `eco make` flags, `eco-config.json` (`--config`), `ECO_*` env | the Elm front-end, once per `make` | [Elm front-end](#elm-front-end) |
| Lowering (MLIR → LLVM → object) | tool flags, `ECO_*` env | `eco-boot-native`, `ecoc`, the JIT test runner, and `eco` in-process | [C++ backend tools](#c-backend-tools-and-native-driver) |
| Program run time | `ECO_HEAP_CONFIG` (a JSON file path), `ECO_GC_*` / `ECO_NURSERY_*` / `ECO_TENURE_*` env | the runtime, on the first heap initialization | [Runtime: heap and GC](#runtime-heap-and-gc) |

Precedence in each stage: the front-end applies `eco make` flags **over** env **over** `eco-config.json` **over** the build mode's defaults (dev or optimized; see `--optimize` in §1), each layer changing only the settings it names; the runtime applies env **over** the `ECO_HEAP_CONFIG` file **over** the struct defaults. Environment variables set on `eco` itself affect both its own compile and, through lowering, the code it generates; heap variables affect only the process whose heap they configure (the compiler, or the compiled program when you run it).

## Gotchas

These are the places where a setting does not do what its name suggests. Each is described in more detail in its section.

- **Most compiler settings are set only in `eco-config.json`.** The front end reads a small set of `ECO_*` variables (§2): the common settings, which `eco make` flags set too, and the `ECO_REPORT_*` / `ECO_VALIDATE_*` diagnostics. A variable it no longer reads prints a warning naming its replacement (plans/native-options-tidy-up.md).
- **Backend boolean env values are not parsed uniformly.** The front end's switches all take `1|true|yes|on` and `0|false|no|off` and warn on anything else; backend switches use five rules (`presence`, `0 = off`, `1 = on`, …). For example `ECO_FCA_SCAN=0` turns the scan **on** (any value enables it). Check the Values column.
- **`--debug` means different things for JS and native output.** For JS/HTML it is Elm's time-travelling debugger, and `--optimize --debug` is an error. For MLIR and native output, `--optimize` selects optimized mode, which refuses `Debug.*`, and `--debug` next to it allows them. `--sourcemaps` affects only JS.
- **A dev-mode native build has its own cache folder** (`eco-stuff/<ver>/dev`, or `eco-stuff/<ver>/<builddir>/dev`), so `--builddir dev` is refused and wiping only `eco-stuff/<ver>/*.dat` leaves the dev state behind.
- **The unified `eco` binary reaches only three backend options**: the optimization level, the partition count and the parallel-optimization tier (`native.*` in `eco-config.json`, `--opt-level`/`-O`, `--split-codegen`, `--parallel-opt`). `--gc-sections` and the IR dumps exist only in `eco-boot-native`.
- **`ECO_HEAP_CONFIG` is a file path, not inline JSON.** An unknown key or an out-of-range value aborts heap initialization.
- **Only 10 of the 88 heap keys have an env override** (`ECO_GC_*`, `ECO_NURSERY_*`, `ECO_TENURE_*`); the rest need a JSON file.
- **No heap config JSON is compiled in.** `build/compiler/build-kernel/heap-config.json` is used only when a harness points `ECO_HEAP_CONFIG` at it.
- **Unit tests ignore `ECO_HEAP_CONFIG` and `ECO_GC_*`** apart from the first-init heap split: each test resets the allocator with its own config. Use the `ECO_TEST_*` variables instead.
- **"Auto" GC thread counts depend on the CPU count** (affinity mask and cgroup quota), so results from different machines or `taskset` settings are not comparable unless the counts are pinned.
- **`ECO_HEAP_VALIDATE` builds change heap defaults** (eden flip on, one extra nursery extent, P1 census aborts), so their GC counters differ from a normal build.
- **Build-type-dependent CMake defaults stick.** `ECO_GC_DEBUG`, `ECO_GC_STATS` and `ECO_ASSERTS_ON` are chosen on the first configure only.
- **`ECO_P1_CENSUS` and `ECO_HEAP_TRACE` are both a CMake option and a runtime env var.** The option compiles the feature in; the variable switches it on.
- **`AOT_E2E_JOBS` and `MLIR_EQUIV_JOBS` override an explicit `--jobs`.**
- **E2E binary caches do not track the environment.** To A/B a lowering variable, delete the outputs first.

## Contents

- [Elm front-end](#elm-front-end)
- [C++ backend tools and native driver](#c-backend-tools-and-native-driver)
- [Runtime: heap and GC](#runtime-heap-and-gc)
- [Build-time configuration](#build-time-configuration)

## Elm front-end

Scope: `compiler/src/**`, and the shipped JS glue `compiler/bin/*.js` and the stock-Elm build scripts `compiler/scripts/*.js` (`compiler/src-xhr/` and `compiler/lib/` have since been removed). All paths are repo-relative. Line numbers were checked against the tree on 2026-09-28.

### 1. CLI commands and flags (`eco <command>`)

Flag syntax, from `compiler/src/Terminal/Terminal/Chomp.elm:404-442`: a value flag takes `--flag=value` or `--flag value`. In the second form the value must not start with `-`. An on/off flag is a bare `--flag`. An unknown flag is a hard error that suggests the closest match.

**Top level** (`compiler/src/Terminal/Terminal.elm:64-93`)

| Name | Values / default | Effect | Source |
|---|---|---|---|
| (no args) / `--help` | none | Prints the overview of enabled commands | compiler/src/Terminal/Terminal.elm:68 |
| `--version` | none | Prints `Version_Build.userFacing` (currently `0.1.1`; CMake generates it) and exits 0 | compiler/src/Terminal/Terminal.elm:74 |
| `<cmd> ... --help` | anywhere in the args | Prints help for that command | compiler/src/Terminal/Terminal.elm:84 |

**Registered commands** (`compiler/src/Terminal/Main.elm:46-55`)

| Name | Values / default | Effect | Source |
|---|---|---|---|
| `init` | enabled; no args | Creates elm.json, `src/` and a starter `src/Main.elm` | compiler/src/Terminal/Main.elm:119 |
| `make` | enabled; `[FILE.elm ...]` (zero or more) | Compiles to JS, HTML, MLIR or native. With no files it builds the package's exposed modules (docs) | compiler/src/Terminal/Main.elm:314 |
| `run` | enabled; `FILE.elm [-- ARGS]` | Compiles one program and runs it in memory with `eco-run`, which lowers each function on its first call; everything after the first `--` goes to the program. [eco-run.md](eco-run.md) | compiler/src/Terminal/Main.elm (`run`), compiler/src/Terminal/Run.elm |
| `install` | enabled; `[author/project]` (0 or 1) | Adds a package dependency | compiler/src/Terminal/Main.elm:395 |
| `uninstall` | enabled; `[author/project]` (0 or 1) | Removes a package dependency | compiler/src/Terminal/Main.elm:467 |
| `bump` | enabled; no args, no flags | Computes the next package version from API changes | compiler/src/Terminal/Main.elm:520 |
| `diff` | enabled; no args, `VER`, `VER VER`, or `author/project VER VER`; no flags | Detects API changes | compiler/src/Terminal/Main.elm:575 |
| `repl` | **DISABLED** (`Terminal.disabled`, so an "unknown command") | Interactive REPL | compiler/src/Terminal/Main.elm:49,180 |
| `test` | enabled; any arguments | Hands the whole command line over to `eco-test` (`$ECO_TEST_BIN`, else `eco-test` next to the eco executable) and exits with its code; eco ignores SIGINT/SIGTERM while it runs. The dispatch runs before `Terminal.app`, so `eco test --help` is eco-test's help; the `test` entry in `eco --help` is help only. Needs a compiler whose eco/system effects are live (native, Stage 2 and later JS, JVM): Stage 1 `guida.js` stubs effect modules | compiler/src/Terminal/Test.elm (`forward`); compiler/src/System/IO.elm (`runOrHandOver`) |

**`make` flags**

| Name | Values / default | Effect | Source |
|---|---|---|---|
| `--output` | path; no default (without it: `index.html` for 1 main, `elm.js` for several, nothing for 0) | Format comes from the extension (`Make.parseOutput`). `.html` gives Html, `.js` gives JS, `.mlir` gives MLIR, `<name>.jar` gives a runnable jar for the JVM (compiled under the embedded JVM profile, forced after every other setting with a warning for a conflicting file key, default build dir `jvm`, lowered through `Eco.NativeDriver.lowerToJar`; a bare `.jar` is rejected; [jvm-backend.md](jvm-backend.md)). `/dev/null`, `NUL` or `<\|null` typecheck only. Any other non-empty name (including `.o`, `.so`, `.node`) gives a native target through `Eco.NativeDriver.lowerAndLink` | compiler/src/Terminal/Main.elm:253; compiler/src/Terminal/Make.elm:707 |
| `--debug` | on/off; off | JS/HTML: time-travel debugger mode, an error with `--optimize`. MLIR and native: with `--optimize`, allows `Debug.*` in an optimized build; alone, the same as no flag (dev mode) | compiler/src/Terminal/Main.elm; compiler/src/Terminal/Make.elm (`getMode`, `checkOptimizeAndDebug`) |
| `--optimize` | on/off; off | JS/HTML: Prod mode. MLIR and native: optimized mode (settings start from `Config.default`, cache in the build dir itself), and the project's `Debug.*` uses are an error (DEBUG REMNANTS) unless `--debug` is given too. Without it, MLIR and native builds are in dev mode (settings start from `Config.devDefaults`, cache in the `dev` folder). `.jar` output is always in optimized mode (`Config.default` forced to the JVM profile, cache in `jvm`), with or without it | compiler/src/Terminal/Main.elm; compiler/src/Terminal/Make.elm (`settingsMode`, `modeDefaults`, `modeBuildDir`) |
| `--sourcemaps` | on/off; off | JS/HTML only: source maps. It reaches the MLIR writers but they ignore it (`_`) | compiler/src/Terminal/Main.elm:251; compiler/src/Builder/Generate.elm:2213 |
| `--report` | only `json` | Emits diagnostics as JSON | compiler/src/Terminal/Main.elm:261; compiler/src/Terminal/Make.elm:678 |
| `--docs` | path ending `.json` | Writes the package docs JSON | compiler/src/Terminal/Main.elm:268; compiler/src/Terminal/Make.elm:742 |
| `--exposed-types` | path ending `.json` | Writes the top-level values of the project modules built (the `make` file arguments and what they import), each with its type and its head (the type constructors it names once aliases are opened; empty for a function or a type with a variable) as JSON (`{"version":1,"modules":[{"name","values":[{"name","type","head":[{"package","module","name"}]}]}]}`). Works with every output, `/dev/null` included. eco-test runs it, without mode flags and with its own `--builddir`, to find the tests (plans/eco-0.3.0-elm-explorations-09-eco-test-front-end.md, Design 5) | compiler/src/Terminal/Main.elm (`makeFlags`); compiler/src/Terminal/Make.elm (`handleArtifacts`); compiler/src/Builder/ExposedTypes.elm |
| `--Xpackage-errors` | on/off; off | Shows full errors when a dependency package fails to compile (experimental) | compiler/src/Terminal/Main.elm:275 |
| `--builddir` | a plain dir name (no `/` or `\`), not `dev` | Puts artifacts under `eco-stuff/<ver>/<builddir>/` so builds can run in parallel (a dev-mode native build uses `<builddir>/dev/`) | compiler/src/Terminal/Main.elm:279; compiler/src/Terminal/Make.elm:766 |
| `--kernel-package` | `author/project` | Gives the application kernel-code privileges under that package name (e.g. `eco/compiler`) | compiler/src/Terminal/Main.elm:286; compiler/src/Terminal/Make.elm:816 |
| `--local-package` | `author/project=path` | Resolves that dependency from a local directory. Without it, `eco/kernel` falls back to `dirname(exe)/../share/eco/kernel/eco-kernel` if that exists | compiler/src/Terminal/Main.elm:291; compiler/src/Builder/Stuff.elm:346 |
| `--text-mlir` | on/off; off (binary bytecode) | Writes MLIR as text instead of bytecode, for both `.mlir` and the temporary native `.mlir` | compiler/src/Terminal/Main.elm:296; compiler/src/Terminal/Make.elm:334 |
| `--refresh-registry` | on/off; off | Ignores the 30-minute registry TTL (`Registry.ForceRefresh`) | compiler/src/Terminal/Main.elm:300; compiler/src/Builder/Deps/Registry.elm:94 |
| `--config` | any non-empty path; default `<root>/eco-config.json` | Path to the tunable `eco-config.json` (see §3). A missing explicit path is a hard error; a missing default file is silently ignored | compiler/src/Terminal/Main.elm:304; compiler/src/Builder/Eco/Config.elm:36-72 |
| `--stats` | on/off; off | Collects front-end per-phase and per-module timing stats and prints them to stderr, with a line `INCREMENTAL-STATS` on what an MLIR or native build reused (see `endEarly` in §3; `descriptorPool` is `hit` when the type descriptors were found under one key and not made, `miss` when they were made, `none` when they were not looked up; `rowsSettled`, `namesMade` and `nodesClosed` are the specializations whose types were settled, whose names were made and whose nodes were searched for open number types after the solver's work loop, where a clean build counts all of them under the last two) | compiler/src/Terminal/Main.elm:309 |
| `--no-cache` | on/off; off | Writes no per-module caches and no local build state. For native, MLIR and jar output it is `--incremental=off`, and wins over `--incremental=on` | compiler/src/Terminal/Main.elm |
| `--incremental` | on/off value; off with `--optimize`, on without it and for `eco run` | `incremental`: whether a native, MLIR or jar build keeps caches for the next build. Off compiles everything once and is the fastest build from nothing; the output is the same either way. JavaScript and HTML output ignore it | compiler/src/Builder/Eco/Config.elm (`subset`), compiler/src/Terminal/Make.elm (`incrementalByDefault`) |
| `--opt-level`, `-O` | `0`..`3`; 0 in dev mode, 2 with `--optimize` | `native.optLevel`: the LLVM optimization level of native output. `-O2`, `-O=2` and `-O 2` are `--opt-level=2` (`Chomp.expandShortFlags`) | compiler/src/Builder/Eco/Config.elm (`subset`) |
| `--split-codegen` | int >= 0; 0 | `native.splitCodegen`: partitions native output is lowered in, in parallel. `0` chooses, `1` splits nothing | compiler/src/Builder/Eco/Config.elm |
| `--parallel-opt` | `none\|dev\|cgu`; cgu | `native.parallelOpt`: how a split program is optimized | compiler/src/Builder/Eco/Config.elm |
| `--mono-engine` | `subst\|solver\|diff`; solver | `mono.engine` | compiler/src/Builder/Eco/Config.elm |
| `--mono-lss` | on/off value; off in dev mode, on with `--optimize` | `mono.lss.enabled` | compiler/src/Builder/Eco/Config.elm |
| `--mono-lss-report` | switch | `mono.lss.report`: the LSS census on stderr | compiler/src/Builder/Eco/Config.elm |
| `--inline-threshold` | int >= 0; 10 | The three inliner budgets `inline.{preMono,postMono,eta}Threshold` together | compiler/src/Builder/Eco/Config.elm |
| `--inline-report` | switch | `inline.report`: the inliner census on stderr | compiler/src/Builder/Eco/Config.elm |
| `--borrow` | `on\|off\|rc`; off | `borrow.enabled` (and `borrow.reify` for `rc`) | compiler/src/Builder/Eco/Config.elm |

**`run` flags**: those of `make` that choose how the program is built, with the same meaning:
`--debug`, `--optimize`, `--builddir`, `--local-package`, `--config`, `--stats`, `--no-cache` and
`--incremental=off` (also no object cache for `eco-run`; `eco run` is incremental by default, with
`--optimize` too), `--opt-level`/`-O` (the level every unit is lowered at),
`--mono-engine`, `--mono-lss`, `--mono-lss-report`, `--inline-threshold`, `--inline-report`,
`--borrow`. `--split-codegen` and `--parallel-opt` are accepted and ignored. The output-only flags
(`--output`, `--report`, `--docs`, `--sourcemaps`, ...) are refused. For `eco run`, `--optimize`
chooses the front-end mode only (dev or optimized, as for `eco make`); in both modes the program
starts at `-O0` and its hot units are lowered again at `-O2` while it runs (tiering). `eco run`
passes its mode to `eco-run`: no level option in dev mode at the mode's default level,
`--optimize` in optimized mode at the mode's default level, and `-O<n>` for any other level
(`--opt-level`'s), which does not tier. `eco run -O0` and `eco run --optimize -O2` cannot be told
from `eco run` and `eco run --optimize` and tier too. `ECO_RUN_TIER=off` turns tiering off: every
unit is then at `-O0` in dev mode and at `-O2` in optimized mode. See [eco-run.md](eco-run.md).

**`eco-run` run directly** (`eco-run --help`): the same defaults as `eco`. With no level option
(dev mode) and with `--optimize` it starts every unit at `-O0` and lowers hot units again at `-O2`
(tiering); when tiering is off (`--tier=off`, `ECO_RUN_TIER=off`, or any reason tiering cannot
run) it lowers every unit at `-O0` with no level option and at `-O2` with `--optimize`. An
explicit `-O0`..`-O3` is that level for every unit and does not tier unless `--tier=on` is given;
of `--optimize` and `-O0`..`-O3` the later wins. It sets the level only: the MLIR is
already built in the front-end mode it was built in, and `eco-run --optimize` does not refuse
`Debug` uses as `eco make --optimize` does (they cannot be seen in MLIR). `ECO_RUNNER_FLAGS` is not
read by `eco-run`; no environment variable sets its level directly; `ECO_RUN_TIER=off` chooses
one level for every unit, `-O0` in dev mode and `-O2` under `--optimize`.

**Other command flags**

| Name | Values / default | Effect | Source |
|---|---|---|---|
| `init --package` | on/off | Creates a package elm.json instead of an application one | compiler/src/Terminal/Main.elm:115 |
| `init --yes` | on/off | Answers yes to every prompt | compiler/src/Terminal/Main.elm:116 |
| `install --test` | on/off | Installs as a test dependency | compiler/src/Terminal/Main.elm:390 |
| `install --yes` | on/off | Answers yes to every prompt | compiler/src/Terminal/Main.elm:391 |
| `install --refresh-registry` | on/off | Ignores the 30-minute registry TTL | compiler/src/Terminal/Main.elm:392 |
| `uninstall --yes` | on/off | Answers yes to every prompt | compiler/src/Terminal/Main.elm:464 |
| `repl --interpreter` (disabled) | path, e.g. `node` | Chooses the JS interpreter | compiler/src/Terminal/Main.elm:170 |
| `repl --no-colors` (disabled) | on/off | Turns off REPL colors | compiler/src/Terminal/Main.elm:172 |
| `test --seed` (disabled) | int; default random | Fuzzer seed. **Its help text is swapped with `--fuzz`'s** | compiler/src/Terminal/Main.elm:667,702; compiler/src/Terminal/Test.elm:726 |
| `test --fuzz` (disabled) | int; default 100 | Runs per fuzz test (parsed into `maybeRuns`) | compiler/src/Terminal/Main.elm:666,703 |
| `test --report` (disabled) | `json` \| `junit` \| `console`; default console | Test report format | compiler/src/Terminal/Main.elm:668; compiler/src/Terminal/Test.elm:1307 |

**Library API** (`API.Main`, which reads a JSON argument through `Utils.envGetArgs`, eco/system's `System.environment`; its JS driver `compiler/lib/index.js` has since been removed, so nothing in the tree ships a driver for it)

| Name | Values / default | Effect | Source |
|---|---|---|---|
| `{"command":"make", path, debug, optimize, sourcemaps}` | all fields required | Compiles one file to JS | compiler/src/API/Main.elm:194 |
| `{"command":"format", content}` | string | Formats Elm source | compiler/src/API/Main.elm:201 |
| `{"command":"install"\|"uninstall", pkg}` | `author/project` | Changes dependencies | compiler/src/API/Main.elm:205,209 |
| `{"command":"diagnostics", content \| path}` | one of the two | Syntax-checks a module | compiler/src/API/Main.elm:213 |
| (bad or missing JSON) | none | Falls back to `MakeArgs "" False False False` | compiler/src/API/Main.elm:147,150 |

### 2. Environment variables read by the front-end

`Builder.Eco.Config` (`compiler/src/Builder/Eco/Config.elm`) reads two lists of variables once per `make`, after `eco-config.json` and before the `eco make` flags (plans/native-options-tidy-up.md):

- `subset`: the commonly used settings, each with an `eco make` flag of the same meaning (§1).
- `diagnostics`: every report and census under `ECO_REPORT_<NAME>` and every validator under `ECO_VALIDATE_<NAME>`, with no flag.

Every other setting is set in `eco-config.json` (§3). Values are trimmed and matched without regard to case. A switch takes `1|true|yes|on` and `0|false|no|off`; a blank value is ignored; any other value is ignored with a warning on stderr naming what the variable accepts. A variable the front end no longer reads (`Builder.Eco.Config.retired`) prints a warning naming the variable or `eco-config.json` key that replaced it. The values feed `Config.hash` as file values do; rows tagged **(no-hash)** add no cache token.

All reads go through `Utils.envLookupEnv`, which reads eco/system's `System.environmentVariables` (natively the process environment, on JS `process.env`; Stage 1 runs eco/system's JS kernels).

#### 2a. Settings (environment and `eco make` flags)

| Name | Flag | Values / default | Setting |
|---|---|---|---|
| `ECO_OPT_LEVEL` | `--opt-level`, `-O` | `0`..`3`; 0 in dev mode, 2 with `--optimize` | `native.optLevel` (no-hash) |
| `ECO_SPLIT_CODEGEN` | `--split-codegen` | int >= 0; 0 | `native.splitCodegen` (no-hash) |
| `ECO_PARALLEL_OPT` | `--parallel-opt` | `none\|dev\|cgu`; cgu | `native.parallelOpt` (no-hash) |
| `ECO_MONO_ENGINE` | `--mono-engine` | `subst\|solver\|diff`; solver | `mono.engine`; `diff` runs both engines and asserts they match. The program of `subst` and of `diff` runs on the JVM only (see `repr.nullableMaybe` in §3) |
| `ECO_MONO_LSS` | `--mono-lss` | switch; off in dev mode, on with `--optimize` | `mono.lss.enabled` |
| `ECO_REPORT_LSS` | `--mono-lss-report` | switch; off | `mono.lss.report` (no-hash) |
| `ECO_INLINE_THRESHOLD` | `--inline-threshold` | int >= 0; 10 | `inline.preMonoThreshold`, `inline.postMonoThreshold` and `inline.etaThreshold` together; `0` means no inlining |
| `ECO_REPORT_INLINE` | `--inline-report` | switch; off | `inline.report` (no-hash) |
| `ECO_BORROW` | `--borrow` | switch, or `rc`; off | `borrow.enabled`; `rc` also sets `borrow.reify` to `rc` (no-hash) |
| `ECO_INCREMENTAL` | `--incremental` | switch; off with `--optimize`, on without it and for `eco run` | `incremental` (no-hash) |

#### 2b. Diagnostics (environment only)

| Name | Values / default | Setting |
|---|---|---|
| `ECO_REPORT_CSE` | switch; off | `cse.report`: the CSE census and the `mono-cse:` stats line (no-hash) |
| `ECO_REPORT_LIST` | switch; off | `list.report`: the list-combinator census (no-hash) |
| `ECO_REPORT_GC` | switch; off | `gc.report`: a line about the pre-link collection (no-hash) |
| `ECO_REPORT_BORROW` | switch; off | `borrow.report`; switching it on also switches borrow inference on (no-hash) |
| `ECO_REPORT_CAF` | switch; off | `cafMemo.census` (no-hash) |
| `ECO_REPORT_HASHED` | switch; off | `hashedCensus`: the `Hash.hashed` call-site census (no-hash) |
| `ECO_REPORT_CONST_THUNKS` | switch; off | `constThunksReport` (no-hash) |
| `ECO_REPORT_LSS_ARROW` | switch; off | `mono.lss.arrowCensus`; needs `ECO_REPORT_LSS` too (hash `lssAC=`) |
| `ECO_REPORT_LSS_CONSTRAINTS` | switch; off | `mono.lss.qCensus`: records, solves and scores the shadow inclusion constraints (hash `lssQC=`) |
| `ECO_REPORT_ABI_CLONE` | switch; off | `mono.lss.census`: ABI cloning's per-site census (hash `lssCen=`) |
| `ECO_REPORT_STAGING` | switch; off | `mono.stagingReport` (no-hash) |
| `ECO_REPORT_MONO_DIFF` | switch; off | `mono.diffDump`: the first differing node in an `EngineDiff` error (no-hash) |
| `ECO_REPORT_CTOR` | path, or `0` to unset; unset | `repr.census`: the constructor census table; join with the runtime's `ECO_CTOR_CENSUS_OUT` by `scripts/ctor-census.py` (hash `ctorc=`) |
| `ECO_VALIDATE_MONO` | switch; off | `mono.validate` (no-hash) |
| `ECO_VALIDATE_REPR` | switch; off | `repr.validate` (no-hash) |
| `ECO_VALIDATE_BORROW` | switch; off | `borrow.validate`; switching it on also switches borrow inference on (no-hash) |
| `ECO_STAMP_GUARD_CENSUS` | exact `1\|true\|yes`, **case-sensitive, not trimmed**; off | Census: per-module `[stampguard]` line on stderr, read in the type-check phase. Not part of EcoConfig (compiler/src/Compiler/Compile.elm) |

#### 2d. Paths, registry, JS glue

| Name | Values / default | Effect | Source |
|---|---|---|---|
| `ECO_HOME` | path; default is the app-data dir for `eco` (`~/.eco` on Linux, `Utils.Main.appDataDirFor`) | Package cache and home directory | compiler/src/Builder/Stuff.elm:483 |
| `GUIDA_REGISTRY` | URL; `https://package.elm-lang.org` | Package registry base URL (inherited from Guida) | compiler/src/Builder/Deps/Website.elm:25 |
| `GUIDA_JS_PATH` | path; `../../build/compiler/build-xhr/bin/guida.js` | `bin/index.js` (the npm `guida` bin) loads the compiled compiler JS from here | compiler/bin/index.js:7 |
| `APPDATA` | Windows only | Base for the app-data dir (`<APPDATA>/eco`; the home directory when unset or empty) | compiler/src/Utils/Main.elm:1071 |
| `ECO_STOCK_ELM` | path; `build/toolchain/bin/elm` (`elm.exe` on Windows) | The real stock `elm` that `compiler/scripts/elm-stock-post-processed` runs before post-processing (the `elm-tests` target and `cov.py` set it); never looked up on `PATH` | compiler/scripts/elm-stock-post-processed.js |
| `ECO_STAGE1_GENERATED` | path; `build/compiler/build-xhr/src-stage1` | The generated stub directory whose `kernels.json` `post-process-stock-elm.js` links against | compiler/scripts/post-process-stock-elm.js |

**Mentioned in front-end comments but NOT read by the front-end:** `ECO_KERNEL_GCLEAF` and `ECO_STRING_LEN_INLINE` (backend knobs), `ECO_DISPATCH_STATS` (runtime), `ECO_VERSION_OVERRIDE` (a CMake `-D` define that feeds the generated `Version_Build.elm`), and `ECO_MONO_DIFF` (a stderr message prefix, not a variable).

### 3. `eco-config.json` keys and compile-time defaults

`Compiler.Config.default` and `Compiler.Config.decoder` are in `compiler/src/Compiler/Config.elm`. Every JSON field is optional and merges over the default; unknown keys, including `version`, are ignored. Numbers cannot be negative. The env vars in §2, then the `eco make` flags, override these values.

| Name | Values / default | Effect | Source |
|---|---|---|---|
| `inline.{preMonoThreshold,postMonoThreshold,etaThreshold}` | int; 10 / 10 / 10 | Per-pass size budgets | compiler/src/Compiler/Config.elm:790-792 |
| `inline.whitelist` / `inline.blacklist` | string list; [] / [] | Whitelist is added to the built-in `defaultWhitelist` (`Compiler/MonoOpt/InlineSimplify.elm`: elm/bytes primitives, the eco/system SeqDict/SeqSet wrappers and similar); blacklist is subtracted. An entry is `package:Module.name` (`elm/core:List.map`) or a bare `Module.name`, which names a definition of the program being compiled only; a malformed entry is dropped with a warning, and `inline.report` warns about a bare name that matches only another package | compiler/src/Compiler/Config.elm (`parseInlineName`) |
| `inline.maxPerFunction` | int; 1000 | Maximum inlines per function | compiler/src/Compiler/Config.elm:795 |
| `inline.{pre,post}MonoFixpointIterations` | int; 4 / 4 | Round counts | compiler/src/Compiler/Config.elm:796-797 |
| `inline.hofThreshold` | int; 25 | HOF budget | compiler/src/Compiler/Config.elm:798 |
| `inline.loopify` / `arityRaise` / `raiseAppliedShareMin` | true / false / 0 | Recursive-HOF loopification; staged-spec arity raising; the % of applied results needed to raise (0..100) | compiler/src/Compiler/Config.elm |
| `inline.partialHof` / `preserveSets` / `pruneDead` | false / true / true | HOF-budget inlines at partial call sites; decline the partial inline that clears an LSS member (wins over `partialHof`); prune dead specs after the post-mono inliner | compiler/src/Compiler/Config.elm |
| `inline.preMono` / `postMono` / `etaExpand` / `aliasForward` | false / true / true (false in dev mode) / true | Pass switches | compiler/src/Compiler/Config.elm:805-807,816 |
| `inline.etaOnly` / `inline.report` | [] / false | Debug | compiler/src/Compiler/Config.elm:808-809 |
| `inline.kernelFactsDce` / `kernelCostClasses` | true / true | Kernel-opt-11 | compiler/src/Compiler/Config.elm:810-811 |
| `inline.kernelCost{Inline,GcLeaf,Alloc,Hof}` | 1 / 4 / 8 / 20 | Kernel call cost vector | compiler/src/Compiler/Config.elm:812-815 |
| `bytesFusion.enabled` | bool; true (false in dev mode) | **JSON-only (no env var).** Bytes encoder/decoder fusion in MLIR codegen | compiler/src/Compiler/Config.elm:822; compiler/src/Compiler/GenerateMlir/Expr.elm:3279 |
| `logicalTypes.customMaxFields` | int; 8, clamped to [1,24] with a stderr warning | **JSON-only.** Maximum fields for unboxed-aggregate single-ctor custom types | compiler/src/Compiler/Config.elm:845,963 |
| `cafMemo.{enabled,census,dedupe}` | true / false / false | CAF memoization | compiler/src/Compiler/Config.elm (`CafMemoConfig`) |
| `cafMemo.scalars` | true | CAF memoization of `Int`, `Float` and `Char` values whose body makes a call (CGEN_068 scalar slots); no effect without `cafMemo.enabled` | compiler/src/Compiler/Config.elm (`CafMemoConfig`), compiler/src/Compiler/GenerateMlir/Functions.elm (`cafMemoQualifies`) |
| `cafMemo.hoist.{enabled,minNodes,maxHoists}` | false / 3 / 8192 | CAF hoisting. `maxHoists` does not apply to `constData` | compiler/src/Compiler/Config.elm (`CafHoistConfig`) |
| `cafMemo.hoist.constData` | true (false in dev mode) | CAF hoisting of closed constant data only (lists, tuples, records and constructors of literals, holding a list, tuple or record) while `enabled` is off; moves no computation | compiler/src/Compiler/Config.elm (`CafHoistConfig`), compiler/src/Compiler/MonoOpt/CafHoist.elm |
| `mono.engine` | `subst\|solver\|diff`; `solver` | Engine. A missing or unknown string gives the default | compiler/src/Compiler/Config.elm |
| `mono.diffDump` / `mono.validate` / `mono.stagingReport` | false / false / false | Diagnostics; also `ECO_REPORT_MONO_DIFF`, `ECO_VALIDATE_MONO`, `ECO_REPORT_STAGING` | compiler/src/Compiler/Config.elm |
| `mono.lss.{enabled,maxSetSize,maxSpecsPerGlobal,report,qCensus,arrowCensus}` | true (false in dev mode) / 1 / 0 / false / false / false | LSS knobs. `maxSetSize` is the largest lambda set kept; 0 means no limit | compiler/src/Compiler/Config.elm:919-927 |
| `mono.lss.instanceQualMaxInstances` / `mono.lss.census` | 8 / false | Stamp config | compiler/src/Compiler/Config.elm:936-937 |
| `mono.limits.{specTypeNodes,specBreadth}` | 400000 / 50000 | Watchdogs | compiler/src/Compiler/Config.elm:909-910 |
| `borrow.{enabled,reify,report,validate}` | false / `"off"` (`off\|rc`) / false / false | Borrow inference | compiler/src/Compiler/Config.elm |
| `list.{chunks,consIntrinsic,mapTemplate,report}` | true / true / false / false | Chunked lists, `eco.construct.list` for `::`, the `eco.list.map` template (inert unless `chunks`), the combinator census | compiler/src/Compiler/Config.elm |
| `cse.{enabled,report,minCost,maxPerDef,hashMerge}` | false / false / 5 / 64 / true | Mono-level CSE; `hashMerge` is the hash-only mode | compiler/src/Compiler/Config.elm |
| `aggPromote`, `ctorInline`, `sretResults`, `psplitParams`, `sretFresh`, `sretTailFuncs`, `stringLengthOp`, `appendSplit`, `stringOrderIntrinsic`, `valueEq`, `hashIntrinsic`, `hashedSpine`, `kernelGcLeaf`, `callPurityAttrs` | bool; all true (in dev mode `aggPromote`, `ctorInline`, `sretResults`, `psplitParams` and `sretFresh` are false) | Top-level code-generator rewrites (`Compiler.Config.EcoConfig` documents each) | compiler/src/Compiler/Config.elm |
| `projectionLayouts` | bool; false | **JSON-only (no env var); on in the JVM profile.** Gives every `eco.project.record/custom/tuple2/tuple3` a `layout` attribute (the slot kinds of the object read), which the JVM backend keys its per-layout classes by and the native lowering ignores; hash token `playout=1` only when on, so default MLIR and the default settings hash are unchanged (JVM_CGEN_009) | compiler/src/Compiler/Config.elm; compiler/src/Compiler/GenerateMlir/Ops.elm (`withLayout`) |
| `hashedCensus`, `constThunksReport` | false / false | Censuses on stderr | compiler/src/Compiler/Config.elm |
| `incremental` | bool; false with `--optimize`, true without it and for `eco run` | Whether a native, MLIR or jar build writes its module files (`.eci`, `.ecot`, `.ecom`, and their list in `d.dat`) and uses `names.unitCache` and `names.specState`. Off, it still reads the module files that an earlier build left, and changes none of them | compiler/src/Compiler/Config.elm (`EcoConfig`), compiler/src/Terminal/Make.elm |
| `endEarly` | bool; true | Only in an incremental build with `names.unitCache` and `names.specState` on. A build keeps its MLIR bytecode in `mlir-cache` (one copy for each entry point), and the next one writes it and stops when nothing has changed: before the program is loaded, or after the solver's work loop, for example when only an unused function was added. An edit of comments or blank lines counts as no change. Off for text MLIR, and in a build that shuffles, verifies, reports, dumps or validates something. With `--stats` the line `INCREMENTAL-STATS` says where the build ended (`endedAt`) and, in one word, why it did not end early or use the caches (`fallback`, where `growing-types` means that the program recurses at ever larger types, which the full build that follows reports) | compiler/src/Compiler/Pipeline/KeptOutput.elm, compiler/src/Builder/Eco/IncrementalStats.elm |
| `names.unitCache` | `"on"` / `"off"` / `"verify"`; `"on"` | Only in an incremental build (`incremental`). Whether a native or MLIR build takes the MLIR of unchanged output units from the last builds' (`eco-stuff/…/mlir-cache`). `"verify"` makes every unit and fails if the cache holds another under its key. Off on a host without an executable (Node), and with `--no-cache` | compiler/src/Compiler/Config.elm (`NamesConfig`) |
| `names.specState` | `"on"` / `"off"` / `"verify"`; `"on"` | Only in an incremental build. The same for the specializations of the monomorphizer, from the state file of the last build (`mlir-cache` too), which also has their names | compiler/src/Compiler/Config.elm (`NamesConfig`) |
| `names.facts` | `"off"` / `"skip"` / `"on"` / `"predict"` / `"verify"` / `"partial"`; `"off"` | Only in an incremental build. What a build does with the files that say what it found out about each specialization (`mlir-cache` too; design_docs/theory/compiler/stored-facts.md). `"off"`, the default, writes none and makes everything in every build. `"skip"` is there to be tried and is not the default yet, because a build with it is still slower after most edits of a large program than one with `"off"`: after the monomorphizer, the build works out from the facts of the last build which parts of the program the edit concerns, runs the later passes and code generation on those parts only, takes the output of all other parts from the unit cache, and writes the facts of the parts it made beside those of the others, which stay as they are. Where it cannot do that it makes everything and writes all facts, and `FACTS skipped=0 reason=...` of `--stats` says why in one word (the design doc has the list). The output and the facts are those of a clean build either way. It needs a build that keeps its output (`endEarly`, bytecode); one that does not makes everything and writes no facts (`FACTS written=0 reason=output-not-kept`). `"on"` makes everything in every build and writes all facts. The other three are for tests, make everything too, and cost more: `"predict"` also says which parts of the program an edit changes and fails if another one changed. `"verify"` also reads the facts back, generates the program a second time from them, and fails if that is not the same. `"partial"` does what `"predict"` does, and before the full build it does what `"skip"` would do, and fails if a part, the output, the readers file or the index that it made that way is not that of the full build, or if the full build changed a part that it left out; it writes what it read to `<output>.partial`. The lines `FACTS` of `--stats` have the counts (rounds, parts and specializations made, parts and rows read, units generated and replayed), or in one word why a build keeps no facts (`written=0 reason=`): the build checks, reports or shuffles something, has no lambda sets (as in dev mode), or uses `arityRaise`, `cafMemo.hoist`, `cafMemo.dedupe` or `cse`. Any other word for this setting is an error | compiler/src/Compiler/Config.elm (`NamesConfig`), compiler/src/Compiler/Facts/Mode.elm, compiler/src/Compiler/Facts/PartialRun.elm |
| `names.factsMost` | integer; `50` | How much of the program, in percent of its specializations, a build of `names.facts` may look at when it makes only the parts that an edit concerns, before it gives up (`gaveUp=too-many` on the `FACTS` lines) and makes everything. `0` takes the limit away, for tests on small programs, where an edit soon reaches half of the program. It changes nothing that is stored | compiler/src/Compiler/Config.elm (`NamesConfig`), compiler/src/Compiler/Facts/Predict.elm (`step`) |
| `names.bodiesOnDemand` | true / false; not set | **JSON-only.** Whether an incremental build leaves the function bodies of a module undecoded in its typed file (`.ecot`) until a step asks for them. Not set, it does so when it makes only parts of the program, that is with `names.facts` at `"skip"` or `"partial"` and nothing that turns those off. `true` is for every build in which it is possible: one with the state file (`names.specState` on), the definitions file of the last build, and no check or report that reads every body. No build without `inline.etaExpand` does it, so none in dev mode. `false` decodes every body. The output and the stored files are the same either way. `BODIES` of `--stats` says what the build did: `modules= decoded= runs=`, or `all reason=` with `settings`, `no-definitions` or what the passes before the monomorphizer could not do without all bodies | compiler/src/Compiler/Config.elm (`NamesConfig`), compiler/src/Builder/Generate.elm (`leavesBodies`) |
| `names.cacheMaxKB`, `names.cacheGraceMinutes` | 524288 / 1440 | The most that a build leaves in `mlir-cache`, in kilobytes (0: nothing is ever removed), and how long a file that none of the last three builds of an entry point used is kept after it was written. A build that finds a file which its last three builds did not use starts that time again | compiler/src/Compiler/Config.elm (`CacheLimits`) |
| `test.loopCheck` | int, a bit mask; 0 | **JSON-only.** Checks of the compiler itself, which change no output and make a build slower. 512: the code of each output unit is generated from tables with only what the slice of the unit asks for, and any other read stops the compiler (`slice guard: …`, CGEN_124); the counts are on the line `READS` of `--stats`. 256: the same for the layouts of types (`LAYOUTS`, CGEN_118). Both need a build without `names.unitCache`, as a unit from the cache is not generated. 4096: the check for polymorphic recursion is answered a second time with every specialization of the state file filed, and the compiler stops when the two answers differ (MONO_072); the build uses the stored files as ever. 8192, 16384 and 24576: a third of the types that are filed is left out of the graph, so that the later steps have to take them from the state file; with the first two each ends its round. The other values, and the other `test` settings, are described in the source | compiler/src/Compiler/Config.elm (`TestConfig`), test/scripts/check-loop.sh |
| `test.stubCheck` | true / false; false | **JSON-only.** A check of the compiler itself, which changes no output and makes a build slower. Every fact at the front of each of the project's `.ecot` files is compared with what the module's bodies give, for a module compiled in the same build also with what the file was made from; the first module that differs stops the compiler (`test.stubCheck: …`, ECOT_005). The line `STUBS` on stderr says how many modules were checked and how many of them were compiled. Such a build reads the definitions file that the build before left, decodes every body all the same, and compares what the file says of each module with them: the lambdas, the numbers of parameters that the eta expansion predicts and those after the passes, and the annotations of `target` facts. It also runs the passes ahead of the monomorphizer twice more with half of the bodies each, and then makes each module that was left out by itself, as a build does that decodes it in the solver, and compares its nodes and the classes of its type variables with those of the whole program. It reads and writes the state file as any build, and never ends early | compiler/src/Compiler/Config.elm (`TestConfig`), compiler/src/Builder/Generate.elm, compiler/src/Compiler/Monomorphize/Solver/DefFacts.elm |
| `test.closureRoom` | int; 1048576 | **JSON-only.** For tests of the compiler itself: how many numbers a round of the run on parts (`names.facts`) leaves free for the closures of stored rows that are read while its steps run. A round that would read more ends and is made once more, so the value changes no output. Unlike most `test` settings it leaves the state file, the stored facts and the kept output on | compiler/src/Compiler/Config.elm (`TestConfig`), compiler/src/Compiler/Facts/PartialRun.elm (`firstLambda`, `hasRoom`) |
| `constThunks` | 0..2; 2 | Constant-thunk folding level | compiler/src/Compiler/Config.elm |
| `gc.{preLink,report}` | true / false | The pre-link collection and its report line | compiler/src/Compiler/Config.elm |
| `repr.eraseWrappers`, `repr.eraseUnboxed`, `repr.nullableMaybe`, `repr.nullableUser`, `repr.knownCtorCase`, `repr.sretCtors`, `repr.taggedUnions`, `repr.validate` | bool; all true but `validate` | The representation switches of plans/constructor-representation-levels.md. `repr.validate` checks that each type is stored in one form everywhere (invariant MONO_052), and stops the build where it is not. With `repr.nullableMaybe` off, or with another `mono.engine` than `solver`, every `Maybe` has the ordinary form. The JVM's kernels take that form, but the native ones do not, so `eco-run`, `eco-boot-native` and a native `eco make` refuse the program and name the setting (`Config.ordinaryMaybes`) | compiler/src/Compiler/Config.elm (`defaultRepr`) |
| `repr.census` | string; unset | The constructor census table path (also `ECO_REPORT_CTOR`) | compiler/src/Compiler/Config.elm |
| `native.{optLevel,splitCodegen,parallelOpt}` | 2 (0 in dev mode) / 0 / `"cgu"` (`none\|dev\|cgu`) | The native backend's settings, passed to `Eco.NativeDriver.lowerAndLink`; `optLevel` is clamped to 0..3. No cache token | compiler/src/Compiler/Config.elm (`NativeConfig`) |

Hard-coded source constants that behave like tuning knobs but have no switch:

| Name | Values / default | Effect | Source |
|---|---|---|---|
| Registry TTL | 30 min | How long before registry.dat is re-fetched; `--refresh-registry` bypasses it | compiler/src/Builder/Deps/Registry.elm:94 |
| `maxJoinRounds` | 100 | LSS_010 flush-round cap; the compile fails loudly beyond it | compiler/src/Compiler/Monomorphize/Solver/Monomorphize.elm:4108 |
| `maxSaturationPasses` | 5 | Stale-read re-translation cap | compiler/src/Compiler/Monomorphize/Solver/Monomorphize.elm:4510 |
| `maxIterConst` | 20 | Borrow fixpoint iteration cap | compiler/src/Compiler/MonoOpt/Borrow.elm:126 |
| `maxTypedSlots` | 26 | MLIR typed-slot cap (containers: 32 Record / 24 Custom) | compiler/src/Compiler/GenerateMlir/Types.elm:488 |
| `ctorTypedSlotCap` | 24 | AbiCloning copy of the constructor typed-slot bound | compiler/src/Compiler/MonoOpt/AbiCloning.elm:3002 |
| `fingerprintDepth` | 4 | AbiCloning layout-fingerprint depth | compiler/src/Compiler/MonoOpt/Instances.elm:152 |
| `nullConsCapacity` | 1023 | Maximum constructor index for embedded null-constructor constants | compiler/src/Compiler/IR/Runtime/CtorTag.elm:89 |
| `topSlowCap` | 5 | `--stats`: number of slowest modules listed | compiler/src/Builder/Eco/FEStats.elm:155 |

## C++ backend tools and native driver

Scope: command-line tools built from `runtime/src/` and `test/`, the in-process native driver used by the unified `eco` binary, backend (MLIR/LLVM lowering) environment variables, and kernel C++ environment variables and debug toggles. Heap/GC/allocator settings (`ECO_HEAP_CONFIG`, `ECO_GC_*`, nursery/tenure/P1-census env, heap JSON keys) are in [Runtime: heap and GC](#runtime-heap-and-gc). The one exception is `ECO_GC_EXIT_MAJOR`, which is listed below because it is read in the program entry code.

How environment values are read. Most backend switches use one of five patterns. The Values column says which one applies:

- **default-on, `0` = off**: the switch is on when the variable is unset, empty, or any value other than the exact string `0`.
- **default-off, `1` = on**: the switch is on only when the value is exactly `1` (or starts with `1` where noted).
- **presence**: the switch is on if the variable is set at all. Even `=0` turns it on.
- **non-empty, not `0`**: the switch is on for any non-empty value except `0`.
- **named**: the switch is on when the variable is set to any non-empty value. This is used to print one-line summaries for default-on transforms. A plain default build stays quiet, while any A/B run that sets the variable explicitly gets the summary.

Almost all backend switches are cached in a function-local `static` and read once per process. They take effect at **lowering time** (MLIR -> LLVM -> object) in every process that lowers:

- `eco-boot-native`
- `ecoc`
- the JIT E2E runner (`test`, through `EcoRunner`)
- the unified `eco` binary (its native driver runs in-process)

They do not affect the produced executable at run time. The E2E binary caches do not track the environment: to A/B a lowering switch you must delete the outputs.

### `eco-boot-native` (AOT native compiler CLI)

Source: `runtime/src/codegen/eco-boot.cpp`, target at `runtime/src/codegen/CMakeLists.txt:1585`. Usage: `eco-boot-native <input.elm|input.mlir|input.o> [options]`. What the input type does:

- `.elm`: runs the Node frontend, then lowers.
- `.mlir`: lowers directly.
- `.o`: re-link only, with no MLIR/LLVM work. It requires `--emit=exe`.

The CLI uses LLVM `cl::opt`, so options accept either `-opt` or `--opt`, and booleans accept `=true/false/0/1`.

| Name | Values / default | Effect | Source |
|---|---|---|---|
| `<input>` (positional) | required; `.elm`, `.mlir` or `.o` | File to compile; the extension selects the pipeline entry point | `runtime/src/codegen/eco-boot.cpp:111` |
| `-o <file>` | default depends on `--emit`: `a.out` (exe), `<input>.o` (obj), `<input>.ll` (llvm), stdout (mlir) | Output path. With the default `--emit=exe`, a `-o foo.o` gives object-only output, and a `.so`/`.node` output links a shared library | `runtime/src/codegen/eco-boot.cpp:116`, `:472`, `:767`, `:439` |
| `--emit=` | `exe` (default) \| `obj` \| `llvm` \| `mlir` | Output kind: linked executable, object file, post-RS4GC (+opt) LLVM IR, or MLIR (frontend only, `.elm` input only) | `runtime/src/codegen/eco-boot.cpp:131` |
| `-O <n>` / `-O=<n>` | unsigned, default `2` (values above 3 are clamped to 3) | LLVM optimisation level for the TargetMachine, the opt pipeline and codegen; `0` skips the LLVM opt pipeline | `runtime/src/codegen/eco-boot.cpp:141` |
| `--frontend=<path>` | default empty; required for `.elm` input | Path to the Node frontend runner (`eco-boot-2-runner.js`); invoked as `node <path> make --output=<abs> <abs.elm>` | `runtime/src/codegen/eco-boot.cpp:147`, `:275` |
| `--workdir=<path>` | default: auto (walks up from the input to the nearest `elm.json`) | Elm project root the frontend runs in (cwd) | `runtime/src/codegen/eco-boot.cpp:153` |
| `--verbose` | bool, default `false` | Echo frontend/link subcommands and the emitted object file(s) to stderr | `runtime/src/codegen/eco-boot.cpp:159` |
| `--gc-sections` | bool, default `false` | Link with `--gc-sections` (plus a `.llvm_stackmaps` KEEP script) to strip dead sections; binary size only; Linux executables only | `runtime/src/codegen/eco-boot.cpp:164` |
| `--split-codegen=<N>` | unsigned, default `0` (auto: 4 × cores, at most one partition per 128 functions); `1` = off | Split the module into N partitions lowered in parallel, for executable output and (outside Windows) object output, whose partitions are joined by a relocatable link (`eco::relocatableLink`). A module under 256 functions (`ECO_SPLIT_MIN_FUNCS`) is never split; an explicit N is used as given, up to one partition per function | `runtime/src/codegen/eco-boot.cpp` |
| `--parallel-opt=` | `none` \| `dev` \| `cgu` (default) | Parallelise LLVM opt across partitions: `none` = whole-module -O then a codegen-only split; `dev` = cheap IPO + no-inline per-partition pipeline at the `-O` level (fastest, lower quality); `cgu` = cheap IPO + full -O per partition | `runtime/src/codegen/eco-boot.cpp` |
| `--rs4gc-after-opt` | bool, default `false` | EXPERIMENTAL: run RewriteStatepointsForGC after the O2 pipeline instead of before (risks REP_LLVM_001(a)) | `runtime/src/codegen/eco-boot.cpp:214` |
| `--dump-rs4gc-ir=<file>` | default empty | Write the LLVM IR after RS4GC to a file | `runtime/src/codegen/eco-boot.cpp:221` |
| `--dump-pre-rs4gc-ir=<file>` | default empty | Write the LLVM IR before RS4GC to a file | `runtime/src/codegen/eco-boot.cpp:227` |
| `--lowering-stats` | bool, **default `true`** | Print the per-phase/per-pass lowering timing breakdown to stderr at exit; `--lowering-stats=false` silences it | `runtime/src/codegen/eco-boot.cpp:233` |
| Standard MLIR options | see "Inherited LLVM/MLIR options" below | `registerAsmPrinterCLOptions` + `registerMLIRContextCLOptions` + `registerPassManagerCLOptions`; pass-manager options are applied to the lowering PassManager | `runtime/src/codegen/eco-boot.cpp:527-529`, `:362` |

Behaviour notes:

- **Target:** the target is always the native host. There is no `--target`/triple flag.
- **Verifier:** in release builds the per-pass MLIR verifier and the LLVM module verifier are off. Building with `-DECO_LOWERING_VALIDATION` turns them back on and adds extra audit passes.
- **Windows:** the MLIRContext is forced single-threaded (`:636`).

### `ecoc` (Eco dialect compiler / JIT test tool)

Source: `runtime/src/codegen/ecoc.cpp`, target at `runtime/src/codegen/CMakeLists.txt:461`. Usage: `ecoc <input.mlir> [options]`.

| Name | Values / default | Effect | Source |
|---|---|---|---|
| `<input.mlir>` (positional) | required | Eco-dialect MLIR input | `runtime/src/codegen/ecoc.cpp:112` |
| `-o <file>` | default `-` | **DEAD**: declared but never read. MLIR dumps go to stderr (`module->dump()`), and LLVM IR and JIT output go to stdout | `runtime/src/codegen/ecoc.cpp:117` |
| `-emit=` | `mlir` \| `mlir-eco` \| `mlir-opt` \| `mlir-llvm` (default) \| `llvm` \| `jit` \| `unit-plan` | Stage to stop at: input MLIR; after the eco-to-eco passes; after the M4 slot (fold-project + CSE, before GC prep); after full LLVM-dialect lowering; LLVM IR after RS4GC (+opt); load the program into the lazy JIT (`eco::jit::loadProgram`, closed world) and run `main`; print the lazy JIT's unit plan (closed world; `ECO_JIT_UNIT_MAX_OPS` sets the cap) | `runtime/src/codegen/ecoc.cpp` (`emitAction`) |
| `-opt` | bool, default `false` | `llvm`: `CodeGenOptLevel::Aggressive` and the O3 transformer before printing; `jit`: every unit at -O2 instead of -O0 (`ECO_RUNNER_FLAGS` applies on top) | `runtime/src/codegen/ecoc.cpp` (`enableOpt`) |
| `-jit-arg=<arg>` | repeatable | The guest's argv after the program name (`eco_set_guest_argv`), for `-emit=jit` | `runtime/src/codegen/ecoc.cpp` (`jitArgs`) |
| `-jit-load-only` | bool, default `false` | With `-emit=jit`: load the program and stop, printing `units: <total> lowered: <k> slab: <bytes>` | `runtime/src/codegen/ecoc.cpp` (`jitLoadOnly`) |
| `-exe-reachability` | bool, default `false` | Closed-world reachability for the MLIR dumps; `jit` and `unit-plan` are closed world anyway | `runtime/src/codegen/ecoc.cpp` (`exeReachability`) |
| `-verify-diagnostics` | bool, default `false` | **DEAD**: declared but never read | `runtime/src/codegen/ecoc.cpp:153` |
| `-dump-rs4gc-ir=<file>` | default empty | Write the post-RS4GC LLVM IR to a file (`-emit=llvm` path) | `runtime/src/codegen/ecoc.cpp:158` |
| `-no-verify-parse` | bool, default `false` | Parse without running the verifier, so invalid IR can be dumped (for example with `-emit=mlir`). The module is still verified right after parsing (`:451`), so this helps only if that verify passes | `runtime/src/codegen/ecoc.cpp:168` |
| `-forbid-primitive-boxes` | bool, default `false` | ecoc permits boxes (its hand-written MLIR boxes Ints on purpose); this withdraws the permission, so a box aborts as in a program (REP_BOX_002). Effective only with `ECO_FORBID_PRIMITIVE_BOXES` at 1 | `runtime/src/codegen/ecoc.cpp` (`forbidPrimitiveBoxes`) |
| Standard MLIR options | see below | Same three registrations as `eco-boot-native` | `runtime/src/codegen/ecoc.cpp:414-416` |

### `ecogen` (legacy parse/verify/print tool)

Source: `runtime/src/ecogen.cpp`, target at `runtime/src/codegen/CMakeLists.txt:433` ("legacy, for parsing only"). It registers only the Eco and func dialects and allows unregistered dialects. It does not register the standard MLIR option groups.

| Name | Values / default | Effect | Source |
|---|---|---|---|
| `<input .mlir>` (positional) | required | File to parse and verify | `runtime/src/ecogen.cpp:31` |
| `-o <file>` | default `-` (stdout) | Where the re-printed module goes | `runtime/src/ecogen.cpp:36` |
| `-verify-only` | bool, default `false` | Stop after verification (always prints "Verification successful!" to stdout) | `runtime/src/ecogen.cpp:42` |
| `-mlir-print-debuginfo` | bool, default `false` | Print location debug info in the output | `runtime/src/ecogen.cpp:47` |

### Unified `eco` binary: in-process native driver

The unified `eco` binary (`compiler/CMakeLists.txt`, plus `eco-quick`) gets its CLI from the Elm compiler, which another section covers. For `--output` to a native target, `Terminal/Make.elm` calls the kernel intrinsic `Eco.NativeDriver.lowerAndLink settings mlirPath outputPath rootModule` (`eco-kernel/src/Eco/NativeDriver.elm`), with `settings` from the configuration's `native` settings (§3, and `--opt-level`/`-O`, `--split-codegen`, `--parallel-opt` or their env variables, §2). That goes through `Eco::Kernel::NativeDriver` (`eco-kernel/src/eco-kernel/NativeDriver.cpp`) to the C ABI `eco_native_lower_and_link` (`runtime/src/codegen/EcoNativeAPI.h`), which sets those three fields of `EcoNativeOptions` and leaves the rest at their defaults. `eco_native_lower_and_link_bytes` takes no settings. Binaries linked without `EcoNativeDriverStatic` get weak stubs that return -1 (`runtime/src/codegen/eco_native_stub.cpp`).

`EcoNativeOptions` (`runtime/src/codegen/EcoNativeDriver.h:24`):

| Field | Default | `eco-boot-native` equivalent | Effect |
|---|---|---|---|
| `optLevel` | `2`; set by `native.optLevel` (0 in dev mode) | `-O` | LLVM opt level |
| `splitCodegen` | `0` (auto); set by `native.splitCodegen` | `--split-codegen` | Parallel lowering |
| `parallelOpt` | `2` = cgu (`0` = none, `1` = dev); set by `native.parallelOpt` | `--parallel-opt` | Parallel opt tier |
| `verbose` | `false` | `--verbose` | Echo link command |
| `preRS4GCDumpPath` / `postRS4GCDumpPath` | empty | `--dump-pre-rs4gc-ir` / `--dump-rs4gc-ir` | IR dumps |
| `rootModule` | from caller (empty = omit) | none | Baked in as the `__eco_root_module` symbol, which names the `Elm.<Root>` N-API export |
| `stats` | `nullptr` | `--lowering-stats` | Timing collector (the `eco` path prints nothing) |
| `gcSections` | `false` | `--gc-sections` | `--gc-sections` link |

The native driver has no `rs4gcAfterOpt` field, so that option exists only in `eco-boot-native`. All backend environment variables listed below still apply to `eco`, because lowering runs in the same process.

Linker/runtime lookup environment used by the native driver (`eco-boot-native` and `eco`):

| Name | Values / default | Effect | Source |
|---|---|---|---|
| `ECO_RUNTIME_DIR` | path; unset = auto | Where the runtime/kernel static libraries used at link time are found. If set, it is trusted unconditionally (`dir/[subdir/]basename`, even if the file is missing). Otherwise the driver uses `<exe dir>/../lib/eco-runtime` if the file exists there, then falls back to the build-tree path. Also sets the glibc output-profile probe (`$ECO_RUNTIME_DIR/glibc`) that enables `.so`/`.node` outputs | `runtime/src/codegen/EcoBootConfig.cpp:45`, `:75`, `:98` |

### Embedding and Node addon entry points (API, not CLI)

These are not command-line flags, but they are how startup options reach a compiled program:

| Name | Values / default | Effect | Source |
|---|---|---|---|
| `eco_app_start(argc, argv, flags_json)` | `flags_json` may be NULL (no flags) | Host C API. `argv` backs `Eco.Kernel.Env.rawArgs`; `flags_json` is decoded by the program's flags decoder, and a mismatch crashes at startup. One app per process | `runtime/include/eco/eco_embed.h:90`, `runtime/src/embed/eco_embed.cpp:268`. Embedding guide: [embedding.md](embedding.md) |
| Node addon `Elm.<Root>.init({flags})` | `flags` optional; undefined decodes as `null` | `JSON.stringify(opts.flags)` is passed to the embed API; `init` may be called only once per process | `runtime/src/embed/eco_node_addon.cpp:350` |
| Generated program `argv` | none | `System`'s `args` is the process's command line as the operating system holds it, argv[0] included, or the guest argv a host set with `eco_set_guest_argv` (`eco-run`). Compiled executables parse **no runtime flags of their own**. They run `eco_main` through `eco::runProgram` on a 64 MiB-stack thread | `system-kernel/src/eco-system/System/System.cpp` (`processArgs`), `runtime/src/platform/ProgramStart.cpp` |

### Backend lowering environment variables: MLIR pipeline (eco dialect)

| Name | Values / default | Effect | Source |
|---|---|---|---|
| `ECO_MLIR_FOLD` | default-on, `0` = off; `census` = on + print running totals | Runs the `EcoFoldProject` pass in the M4 slot (folds projections of constructs) | `runtime/src/codegen/EcoPipeline.cpp:97`, `runtime/src/codegen/Passes/EcoFoldProject.cpp:40`, `:49` |
| `ECO_MLIR_FOLD_BLOCK_LOCAL` | non-empty, not `0`; default off | Restricts fold-project to producers in the same block (bisection aid) | `runtime/src/codegen/Passes/EcoFoldProject.cpp:54` |
| `ECO_MLIR_FOLD_LIST` | non-empty, not `0`; default off | Also folds `eco.list.head`/`tail` of constructed lists (experimental; it has crashed EcoListCursor) | `runtime/src/codegen/dialect/EcoOps.cpp:1229` |
| `ECO_MLIR_CSE` | non-empty, not `0`; **default off** | Adds a func-level CSE pass in the M4 slot. It is kept off because merging NaN-containing constructs gives wrong equality results | `runtime/src/codegen/EcoPipeline.cpp:96` |
| `ECO_CMPCASE` | default-on, `0` = off; named = print `[cmpcase]` counts | `EcoCompareCaseRewrite`: `compare` + case-on-Order is lowered to direct comparisons | `runtime/src/codegen/Passes/EcoCompareCaseRewrite.cpp:76`, `:83` |
| `ECO_VALUE_EQ_STRCASE` | default-on, `0` = off | String `case` if-chains are lowered through `eco.value.eq`. It is read in two files that must agree | `runtime/src/codegen/Passes/EcoControlFlowToSCF.cpp:720`, `runtime/src/codegen/Passes/EcoToLLVMControlFlow.cpp:38` |
| `ECO_LIST_MAP_EXPAND` | default-on, `0` = off | `eco.list.map` expands to the forward scratch-stack template; `0` emits the order-preserving collapse instead | `runtime/src/codegen/Passes/EcoListTemplate.cpp:705` |
| `ECO_LIST_TEMPLATE_DEBUG` | presence | Debug trace from EcoListTemplate | `runtime/src/codegen/Passes/EcoListTemplate.cpp:348` |
| `ECO_LIST_CURSOR_DEBUG` | presence | Debug trace from EcoListCursor | `runtime/src/codegen/Passes/EcoListCursor.cpp:118` |
| `ECO_GCLEAF_MARK` | default-on, `0` = off | `EcoMarkGCLeafCalls` stamps `eco.callee_gc_leaf` on calls to `eco.gc_leaf` kernels | `runtime/src/codegen/Passes/EcoMarkGCLeafCalls.cpp:65` |
| `ECO_GCLEAF_MARK_REPORT` | presence | Prints the `[gcleaf-mark]` decl/site counts | `runtime/src/codegen/Passes/EcoMarkGCLeafCalls.cpp:95` |
| `ECO_GCPREPARE_CENSUS` | presence | Prints the `[gcprepare-census]` allocation-group opportunity census (no IR change) | `runtime/src/codegen/Passes/EcoGCPrepare.cpp:118` |
| `ECO_GCPREPARE_SPLIT_INLINE_GROUPS` | default-on, `0` = off | Splits allocation groups whose members all have inline lowerings (`0` restores grouping) | `runtime/src/codegen/Passes/EcoGCPrepare.cpp:136` |
| `ECO_LAX_CASE_VERIFY` | presence (even `0` enables it) | Turns `eco.case`/`eco.yield` type-mismatch verifier errors into warnings, for dumping invalid IR. Never set it in real builds | `runtime/src/codegen/dialect/EcoOps.cpp:273`, `:314` |

### Backend lowering environment variables: Eco -> LLVM dialect

| Name | Values / default | Effect | Source |
|---|---|---|---|
| `ECO_ECO2LLVM_PARALLEL` | default-on, `0` = serial | Per-function body conversion in EcoToLLVM runs in parallel; `0` forces serial (determinism bisection) | `runtime/src/codegen/Passes/EcoToLLVM.cpp:469` |
| `ECO_ECO2LLVM_STATS` | presence | Prints wall-time for EcoToLLVM's serial sub-stages | `runtime/src/codegen/Passes/EcoToLLVM.cpp:160` |
| `ECO_INLINE_ALLOC` | default-on, `0` = off | Inline nursery bump allocation (HEAP_034); `0` emits `eco_alloc_*` calls instead (needed for `ECO_CLOSURE_STATS` and the GC-stats census; a box of an Int, Float or Char is never inline, REP_BOX_002) | `runtime/src/codegen/Passes/EcoToLLVMInternal.h:812` |
| `ECO_HASH_INLINE` | default-on, `0` = off | `eco.hash` of an Int, Float, Char or Bool is computed inline; `0` calls the runtime walker (`eco_hash_i64` etc.) instead, which gives the same numbers (the identity switch of `test/eco-system/src/HashIdentityGenericTest.elm`, plans/seq-data-structures-performance.md D1) | `runtime/src/codegen/Passes/EcoToLLVMArith.cpp` (`valuehash::inlineEnabled`) |
| `ECO_INLINE_DEREF_EXT` | default-on, `0` = off | Extended inline HPointer deref classes; `0` restores out-of-line `eco_resolve_hptr`/`eco_get_tag` | `runtime/src/codegen/Passes/EcoToLLVMInternal.h:794` |
| `ECO_INLINE_ZERO` | default-off; value starting with `1` = on | Forces payload zeroing on every inline allocation (bisection only; changes code) | `runtime/src/codegen/Passes/EcoToLLVMInternal.h:959` |
| `ECO_KERNEL_GCLEAF` | default-on, `0` = off | Honours the `eco.gc_leaf` attribute on kernel declarations; `0` ignores it everywhere, which also disables `ECO_GCLEAF_MARK` | `runtime/src/codegen/Passes/EcoToLLVMInternal.h:832` |
| `ECO_STRING_LEN_INLINE` | default-on, `0` = off | `eco.string.length` becomes an inline header load; `0` calls `Elm_Kernel_String_length` | `runtime/src/codegen/Passes/EcoToLLVMInternal.h:859` |
| `ECO_CAF_CALLER_FAST` | default-on, `0` = off | Caller-side CAF slot fast path (load/test diamond) | `runtime/src/codegen/Passes/EcoToLLVMInternal.h:1283` |
| `ECO_STRLIT_CACHE` | default-on, `0` = off | String-literal slot cache at call sites; `0` restores the bare alloc call | `runtime/src/codegen/Passes/EcoToLLVMGlobals.cpp:780` |
| `ECO_ORDER_FROM_SIGN` | default-on, `0` = off | Order result is built with one gc-leaf call from the sign; `0` restores the three-getter shape | `runtime/src/codegen/Passes/EcoToLLVMArith.cpp:1016` |
| `ECO_SLOT_CAST_BARRIERS` | default-on, `0` = off | Emits `__eco_slot_to_hptr`/`__eco_hptr_to_slot` barriers (REP_LLVM_002). `0` also forces the `$cap` inliner into GC-call-free-only mode | `runtime/src/codegen/Passes/EcoSlotCastBarriers.h:41` |
| `ECO_SAT_FAST` | default-on, `0` = off | Saturated-call fast edge: MLIR-side sat markers/descriptors (Closures) and backend diamond expansion. Both read the same variable | `runtime/src/codegen/Passes/EcoToLLVMClosures.cpp:1522`, `runtime/src/codegen/EcoBackend.cpp:1657` |
| `ECO_PAP_HISTO` | presence | Prints PAP/dispatch lowering histograms and `[sat-expand]` counts at backend exit (no behaviour change) | `runtime/src/codegen/Passes/EcoToLLVMClosures.cpp:1537`, `runtime/src/codegen/EcoBackend.cpp:1808` |
| `ECO_LSS_DISPATCH_SITE_COUNTERS` | presence | Emits per-site fast-dispatch counters, which the runtime reports under `ECO_DISPATCH_STATS`. Census builds only; the binary differs | `runtime/src/codegen/Passes/EcoToLLVMClosures.cpp:1279` |

### Backend lowering environment variables: LLVM IR backend (`EcoBackend.cpp`, RS4GC/opt/emit)

| Name | Values / default | Effect | Source |
|---|---|---|---|
| `ECO_GCFREE_LEAF` | default-on (stamp); `0` = off; `c` = census only; named = print `[gcfree]` summary | Propagates GC-free functions and stamps `gc-leaf-function`, so RS4GC skips statepoints on calls to them | `runtime/src/codegen/EcoBackend.cpp:114`, `:2642` |
| `ECO_GCFREE_LEAF_DUMP` | path | Writes the names of GC-free functions to a file | `runtime/src/codegen/EcoBackend.cpp:2630` |
| `ECO_FP_LEAF` | default-on, `0` = off; named = print `[gcfree-fp]` line | Adds `frame-pointer=all` only to functions with statepoints or root-stack registration; `0` adds it to every function | `runtime/src/codegen/EcoBackend.cpp:1049`, `:1084` |
| `ECO_ALLOC_HOIST` | default-on; `0` = off; `c` = census; named = print summary | Capacity-check hoisting (needs `ECO_GCFREE_LEAF` in stamp mode) | `runtime/src/codegen/EcoBackend.cpp:138`, `:3373` |
| `ECO_ALLOC_HOIST_MAX_BYTES` | integer, default `512`; clamped to [8, 4096] and rounded down to a multiple of 8 | Per-run byte budget cap for hoisting | `runtime/src/codegen/EcoBackend.cpp:157` |
| `ECO_ALLOC_HOIST_M2` | default-on, `0` = off | M2: folds a root function's own markers into the hoisted run | `runtime/src/codegen/EcoBackend.cpp:174` |
| `ECO_ALLOC_HOIST_DUMP` | path | Writes coverable functions (`name;budget;sites;…`) to a file | `runtime/src/codegen/EcoBackend.cpp:3335` |
| `ECO_CAP_INLINE_MAX_INSTS` | integer, default `64`; `0` disables | Size threshold for the pre-RS4GC `$cap` AlwaysInline prepass | `runtime/src/codegen/EcoBackend.cpp:3379` |
| `ECO_CAP_INLINE_LIST` | path to a file with one symbol per line | Marks exactly the listed `$cap` functions and ignores the threshold (delta-debug). Turns `eco-run`'s object cache off for the run (the file is read at every unit's lowering) | `runtime/src/codegen/EcoBackend.cpp:3387` |
| `ECO_CAP_INLINE_GCFREE_ONLY` | presence | Restricts `$cap` inlining to GC-call-free bodies (forced automatically when slot-cast barriers are off) | `runtime/src/codegen/EcoBackend.cpp:3412` |
| `ECO_CAP_INLINE_DEBUG` | presence | Prints a `[cap-inline]` line per marked function | `runtime/src/codegen/EcoBackend.cpp:3420` |
| `ECO_CAP_GCLEAF_REPORT` | named | Prints the count of `$cap` clones that ended up gc-leaf | `runtime/src/codegen/EcoBackend.cpp:2668` |
| `ECO_INLINE_BUMP_STATE` | default-on, `0` = off | Replaces `eco_bump_state()` calls with an initial-exec TLS load (AOT only; the JIT keeps the call) | `runtime/src/codegen/EcoBackend.cpp:1239` |
| `ECO_TLS_ROOT_STACK` | default-on, `0` = off | Inlines constant-count root-stack range registration through the TLS root stack pointer | `runtime/src/codegen/EcoBackend.cpp:1507` |
| `ECO_VALUE_EQ_INLINE` | default-on, `0` = off | Expands `__eco_value_eq` markers into a word-equality diamond; `0` makes a bare call | `runtime/src/codegen/EcoBackend.cpp:2149` |
| `ECO_VALUE_EQ_GCLEAF` | no effect by default; exactly `1` = on | Treats the value-eq slow call as gc-leaf. It is that already unless `ECO_KERNEL_GCLEAF=0` is set, and this keeps it so | `runtime/src/codegen/Passes/EcoCapHoistCore.cpp` |
| `ECO_CALL_CENSUS` | non-empty, not `0`; `1`/`all` = every bucket, or a comma list of `elm,kernel,cap,helper,runtime,extern,indirect` | Instruments surviving call instructions per bucket. The runtime dumps the counts under `ECO_DISPATCH_STATS`. Census only; changes the binary | `runtime/src/codegen/EcoBackend.cpp:245`, `:257` |
| `ECO_FCA_SCAN` | presence | Scans for aggregate-with-GC-pointer instructions after the pre-RS4GC fold: prints `FCA-SCAN: clean`, or `report_fatal_error` listing the sites | `runtime/src/codegen/Passes/EcoPtrIntVerify.cpp:501` |

### The lazy JIT's environment (`eco-run`, EcoRunner, `ecoc -emit=jit`; plans/eco-run-jit-05-lazy-engine.md)

The user page is [eco-run.md](eco-run.md); `eco-run --help` lists the options and these variables. `eco-run` (plans/eco-run-jit-07-host-binary.md) reads `ECO_JIT_EAGER` and `ECO_RUN_SPECULATE` itself as well, so a bad value is a usage error (status 125) before any work, and it takes the same settings as options: `eco-run --help`.

| Name | Values / default | Effect | Source |
|---|---|---|---|
| `ECO_RUNNER_FLAGS` | blank-separated `-O0`..`-O3`, `--eager`, `--jit-threads=<n>` (0..256), `--speculate=off\|plan\|refs`, `--tier=off\|on`; the last occurrence wins | Engine flags for every `EcoRunner` run and `ecoc -emit=jit` (not read by `eco-run`). Anything else fails every run with `ECO_RUNNER_FLAGS: <error>` | `runtime/src/jit/EcoProgramLoader.cpp` (`applyLoadFlags`) |
| `ECO_JIT_EAGER` | exactly `1` | Lowers and links every unit before `main` (as `--eager`); the objects are the same as in lazy mode | `runtime/src/jit/EcoProgramLoader.cpp` |
| `ECO_RUN_SPECULATE` | `off`, `plan` or `refs` (default `refs`) | Speculative lowering when no `--speculate` is given: after `main` starts, idle compile threads lower units nobody has called yet and keep the objects until a first call links them (plans/eco-run-jit-06-speculative-lowering.md); `plan` takes units in unit plan order, `refs` first the units that the units called so far refer to (any reference one step from called code, direct calls only beyond; closure wrappers only on demand). Off in eager mode and with one compile thread. It changes no object, link or output. Anything else fails the load with `ECO_RUN_SPECULATE: expected off, plan or refs, got '<v>'` | `runtime/src/jit/EcoSpeculation.cpp` (`resolveSpeculatePolicy`) |
| `ECO_RUN_TIER` | `off` or `on` (default: `on` for an `eco-run` with no level option, which is what `eco run` passes in dev mode, and under `eco-run --optimize`, which is what `eco run --optimize` passes; `off` at an explicit `-O<n>`) | Tiering when no `--tier` is given (`off` makes every unit `-O0` in dev mode and `-O2` under `--optimize`): with `on` the units the program spends its time in are lowered again at `-O2` on idle compile threads and switched to while the program runs (plans/eco-run-tiering-06-tier-scheduler.md, HEAP_106). Hot units are found by counting (CGEN_108): the tier-0 code of every unit that may tier counts its calls and loop iterations, and a unit is hot at 102,400; no signal and no timer is used. The counted tier-0 objects differ from those of a run with tiering off and have cache entries of their own; the program's output is unchanged. Off at an explicit `-O2` and above, in eager mode, with one compile thread, under `ECO_CALL_CENSUS`, where the kernel refuses `membarrier`, and off Linux x86-64; each of these gives one level for every unit: `-O0` in dev mode, and `-O2` under `--optimize`, never untiered `-O0`. A dev-mode run's counted tier-0 objects are new to a cache filled before dev mode tiered, so the first such run lowers its units once more. Sampling the program thread (SYS_014) is an alternative detector of the test host only (`eco-run-tiertest`, `ECO_RUN_TIER_TEST_DETECT=sample`). Anything else fails the load with `ECO_RUN_TIER: expected off or on, got '<v>'` | `runtime/src/jit/EcoTiering.cpp` (`resolveTierPolicy`, `tierProbesFor`) |
| `ECO_RUN_TIER_HOT_MS` | whole milliseconds, 0..3600000 | `0` is forced mode: every eligible unit is hot from its publication, whatever the detector (for tests). Any other value has no effect on counting, the detector of every tiering `eco-run` (`--verbose` prints that it is ignored; there is no threshold option: a unit is hot at 102,400 calls and loop iterations); in the test host's sampler it is the sampled CPU time at which a unit counts as hot (default 10). Anything else fails the load with `ECO_RUN_TIER_HOT_MS: expected a whole number of milliseconds, got '<v>'` | `runtime/src/jit/EcoTiering.cpp` (`resolveTierHotNs`) |
| `ECO_RUN_TIER_SWAP` | `off` or `lazy` (default `lazy`) | Loop swapping in a tiered run (user ruling U13, CGEN_110, HEAP_108): with `lazy` the `-O0` code of each unit that may tier carries a swap site on the back edges of its admitted loops; once the unit is at `-O2`, a loop that runs 4096 more iterations asks for an `-O2` entry of its own, which is lowered, linked and armed on the compile threads, and the loop moves into it at its next back edge. `off` is for diagnosis. It changes the `-O0` objects, so it is keyed in the object cache although its name starts with `ECO_RUN_` (`EcoRunCacheEnv.def`); no output changes. Nothing happens when the run does not tier. In the test host `ECO_RUN_TIER_TEST_SWAP` overrides it. `eco-run --verbose` names the mode in its tier line (`swap lazy`). Anything else fails before any work with `ECO_RUN_TIER_SWAP: expected off or lazy, got '<v>'` (status 125) | `runtime/src/jit/EcoTiering.cpp` (`resolveProductTierSwap`), `runtime/src/jit/EcoRunDriver.cpp` |
| `ECO_RUN_TIER_PROFILE` | `off` or `on` (default `on`) | The tier-0 target profile and the guarded direct calls it feeds (user ruling U20, CGEN_112, CGEN_113): with `on` the `-O0` code of each unit that may tier, in a run that starts at `-O0`, records which closure descriptors reach each generic call site, and the unit's `-O2` code calls up to two common targets directly after a compare of the descriptor (`ECO_SAT_ARMS=0` drops these calls and keeps the recording). `off` records nothing and adds no call. Run-only: the two values give the objects different request key lines (`profiling=targets` at `-O0`, `feedback=<digest>` at `-O2`). No output changes. In the test host `ECO_RUN_TIER_TEST_PROFILE` (`off` or `targets`) overrides it. `eco-run --verbose` prints `eco-run: tier: profile targets: ...` at exit when it is on. Anything else fails before any work with `ECO_RUN_TIER_PROFILE: expected off or on, got '<v>'` (status 125) | `runtime/src/jit/EcoTiering.cpp` (`resolveProductTierProfile`), `runtime/src/jit/EcoRunDriver.cpp` |
| `ECO_JIT_UNIT_MAX_OPS` | decimal 0..4294967295; default 0 | The unit plan's cap in MLIR ops; `0` (or `1`) puts every function in a unit of its own, and more puts functions together that are certain to run together and that nothing else calls. Anything else is a load error naming the variable. Changes the objects | `runtime/src/codegen/EcoUnitPlan.cpp` (`unitMaxOpsFromEnvironment`) |
| `ECO_JIT_LINKER` | `rtdyld` or `jitlink`; empty = unset; default `jitlink` on Linux x86-64, `rtdyld` elsewhere | The linker the JIT links its objects with (plans/eco-run-jit-11-jitlink.md). Under `jitlink` the data unit is linked as slices of at most 2,000 globals, which changes the data objects. `jitlink` on Windows, or on macOS before that plan's Mac step, and any other value fail the load (status 125 under `eco-run`): `ECO_JIT_LINKER is '<v>'; expected 'rtdyld' or 'jitlink'`. `eco-run --verbose` prints `eco-run: JIT linker: <rtdyld\|jitlink>` | `runtime/src/jit/EcoJITLink.cpp` (`selectJITLinker`) |
| `ECO_JIT_TLS` | exactly `0` turns it off; anything else (`off`, `false`, `1`, empty, or unset) leaves the default; read once per process | Inline TLS in JIT units (plans/eco-run-jit-12-tls-fast-paths.md, CGEN_104): on Linux x86-64 under `jitlink` the units read the nursery bump state and the root-stack cursor through the host's thread-pointer offsets, as AOT code does; `0`, `rtdyld`, macOS, Windows and static musl (unless built with `ECO_JIT_TLS_MUSL=ON`) keep the call form (`eco_bump_state()` and the root-stack calls). Changes every unit object. `eco-run --verbose` prints `eco-run: TLS fast paths: on` or `off (<reason>)` | `runtime/src/jit/EcoJitTls.cpp` (`decideHostTls`) |
| `ECO_RUN_CODE_SLAB_MB` | 1..2048; default 1536 | Size of the code slab all JIT memory comes from; a full slab fails the unit that does not fit, naming the variable | `runtime/src/jit/CodeSlab.cpp` (`codeSlabBytesFromEnvironment`) |
| `ECO_RUN_REPORT_LOWERING` | exactly `1` | `eco-run` only, as `--report-lowering`: prints the lowering report `=== eco-run lowering stats ===` on stderr when the guest exits (with `ECO_LOWERING_STATS_CSV`, also as CSV), with the run's lazy and speculation totals as `eco-run: ` rows. None after a failure (status 125) | `runtime/src/jit/EcoRunDriver.cpp` (`parseCommandLine`, `finishRun`) |
| `ECO_RUN_UNIT_LOG` | path prefix; unset = off | Writes `<prefix>.{functions,plan,events,code,objects}.csv`: the program index, the unit plan, one event per unit made (and the `main` row), the bodies' code ranges and one row per linked object. With tiering on: `<prefix>.hot.csv`, a `tier` row in `events.csv` per unit lowered again and a `tier-check` row, `tier` 1 rows in `code.csv` and `hot` rows in `objects.csv` (docs/eco-run.md, "Tiering") | `runtime/src/jit/EcoLazyEngine.cpp` (`UnitLog`) |
| `ECO_RUN_CACHE` | exactly `0` | `eco-run` only, as `--no-cache`: no object cache even with `--cache-dir`. Without `--cache-dir` `eco-run` has no cache at all (it never picks a directory itself); `eco run` passes `--cache-dir=<eco-stuff>/<version>[/<builddir>][/dev]/jit-cache` (plans/eco-run-jit-13-warm-start-cache.md). The cache keeps one verified file per linked unit, keyed by the unit's content and every setting that changes objects (the build IDs of `eco-run`, the level, `ECO_JIT_*` but `ECO_JIT_EAGER`, every `ECO_*` variable not run-only); a warm run lowers only the units that changed. Any cache problem is a miss; it never changes the program's output or status. Off on Windows and on network file systems, and while a lowering diagnostic variable (`ECO_*_DUMP`, `_STATS`, `_CENSUS`, ...) or `ECO_CAP_INLINE_LIST` is set. Nothing more is stored in a run once its keyed `ECO_*` variables differ from those at its start. `eco-run --verbose` prints `eco-run: cache: ...` lines | `runtime/src/jit/EcoRunCache.cpp` (`resolveConfig`) |
| `ECO_RUN_CACHE_MAX_SIZE` | `<n>`, `<n>K`, `<n>M` or `<n>G` (binary), at least `1M`; default `1G` | The cap of one cache directory's disk use, the entries of every `eco-run` build in it counted; above it the least recently used entries go (down to 90 %; never one the run used), in the background after a run stored something. Every run also removes stale temporary files and the trees of other `eco-run` builds unused for 10 minutes, whether it stored or not. An invalid value keeps the default (a `--verbose` warning) | `runtime/src/jit/EcoRunCache.cpp` (`parseMaxSize`, `cleanup`, `evictToCap`) |
| `ECO_RUN_CACHE_PROGRAM` | exactly `0` | `eco-run` only: turns off the program level of the cache alone (the prepared module, unit plan, split facts, external names and manifest of an input, stored per program key under `<cache dir>/v1/<build>/prog/`), the unit objects staying cached. For diagnosis, and to measure the warm unit cache alone. Run-only (never part of a key) (plans/eco-run-tiering-12-lazy-cached-startup.md) | `runtime/src/jit/EcoRunCache.cpp` (`resolveConfig`) |
| `ECO_RUN_LINK` | `parts` (default), `whole` or `verify`; anything else is an error | `eco-run` only: how a program that the program cache does not have is lowered. `parts`: fragment by fragment, with the results for unchanged fragments from the cache, or at once if the input is no bundle or is not accepted. `whole`: at once. `verify`: both, and the run fails if any unit differs. Run-only (never part of a key, because the units are the same) (CGEN_120, JITC_008, plans/incremental-front-end-06-back-end-chain.md) | `runtime/src/jit/EcoProgramLoader.cpp` |
| `ECO_RUN_KEEP_PROFILE` | `off`, `record` or `on` (default `on`) | Run profiles kept between runs (JITC_007, plans/jit-runtime-opt-02-cached-profiles.md): with a cache directory, `record` keeps `<D>/v1/last/<id>.prof` (which units were hot in the program's last 8 runs, keyed by their tier-0 cache keys) and uses nothing; `on` also reads it and uses it: predicted hot units tier up at a sixteenth of the call count (LB), and speculation starts in the last run's order (SD) (the test host chooses with `ECO_RUN_TIER_TEST_RUNPROF=<lb,sd>`). Run-only (the `ECO_RUN_` prefix): it changes no object. `--verbose` prints `eco-run: run profile: ...`. Anything else fails before any work with `ECO_RUN_KEEP_PROFILE: expected off, record or on, got '<v>'` (status 125) | `runtime/src/jit/EcoRunDriver.cpp`, `runtime/src/jit/EcoRunCache.cpp`, `runtime/src/jit/EcoRunProfile.cpp` |
| `ECO_RUN_CACHE_REPORT` | a file path | Appends one tab-separated line per cache decision: `<event> <kind> <key> <head> <why> <reason> <ms>`, events `off`, `hit`, `miss`, `linked`, `load-failed`, `store`, `store-failed`, `store-skipped`, `evict`, `prefetch`, `exit`, and with a run profile `runprof-read`, `runprof-ignored`, `runprof-write`, `runprof-write-failed`, `runprof-dropped` | `runtime/src/jit/EcoRunCache.cpp` (`reportLine`) |
| `ECO_RUN_PERF_MAP` | exactly `1` | `eco-run` only (plans/eco-run-jit-15-tooling-and-release.md): writes `/tmp/perf-<pid>.map` (`<start hex> <size hex> <name>`), one line per JIT symbol as each object is linked or announced, before its code can run; stubs are `<f>`, bodies `__eco_body.<f>`, and `__eco_hot.<f>` for code tiering compiled again (written when it is linked, before any slot is redirected to it). A failure to open the file is a warning | `runtime/src/jit/JitTooling.cpp` (`ToolingOptions::fromEnvironment`, `CodeMapListener`) |
| `ECO_RUN_JITDUMP` | exactly `1` | `eco-run` only: a jitdump for `perf inject --jit`, under `$JITDUMPDIR/.debug/jit` (else `$HOME/.debug/jit`); a directory that cannot be written is a start-up error (status 125). Needs the JITLink linker on Linux; otherwise one warning and ignored | `runtime/src/jit/JitTooling.cpp` (`toolingLinkPlugins`) |
| `ECO_RUN_DEBUGGER` | `1` on, `0` off; default: on when `eco-run` starts under a debugger (`TracerPid` on Linux) | `eco-run` only: registers each linked object with the GDB JIT interface (heap copies; the code slab is unchanged), so gdb names JIT frames. JITLink on Linux only; an explicit `1` elsewhere is a warning | `runtime/src/jit/JitTooling.cpp`, `runtime/src/jit/JitDebugRegistration.cpp` |
| `ECO_RUN_CRASH_REPORT` | exactly `0` turns it off; default on | `eco-run` only: the crash report on stderr after a fatal signal, which then still ends the process by that signal (SYS_011). The eco-run test harnesses set `0` | `runtime/src/jit/JitCrashReport.cpp`, `runtime/src/jit/EcoRunDriver.cpp` |
| `ECO_RUN` | path of an executable file; empty = unset | Read by `eco` for `eco run` (plans/eco-run-jit-09-cli.md): the `eco-run` to start. When set, it is used or it is an error naming the value (`CANNOT RUN`); otherwise `eco-run` beside `eco`, then the build tree's `eco-run` only when `eco` lies inside that build tree. `eco run` passes `eco-run` only `-O<n>`, `--program-name`, `--cache-dir` or `--no-cache`, `--delete-input`, the MLIR and the program's arguments; every other `ECO_*` variable reaches `eco-run` and the program through the environment, and the heap, GC and backend ones also configure `eco` itself, which compiles first | `runtime/src/platform/EcoRunLaunch.hpp` (`locateEcoRun`), `runtime/src/codegen/EcoRunLaunch.cpp` |

### Program-run-time instrumentation environment (runtime, non-GC)

These are read by the runtime (`runtime/src/allocator/RuntimeExports.cpp`) when a compiled program runs, not at lowering time. They are listed here because they pair with the backend census switches above. The GC section may also list them.

| Name | Values / default | Effect | Source |
|---|---|---|---|
| `ECO_DISPATCH_STATS` | non-empty, not `0` | At exit, dumps the per-closure-evaluator sat/gen/fast dispatch table, plus the `ECO_CALL_CENSUS` tables if they were compiled in | `runtime/src/allocator/RuntimeExports.cpp:1043`, `:1141` |
| `ECO_CTOR_CENSUS_OUT` | path | Writes the constructor census counts (`id alloc ssa promoted` per census id) at exit, for a program compiled with `ECO_REPORT_CTOR`. Promotions are counted only in builds with GC stats (`ECO_GC_STATS`) | `runtime/src/allocator/RuntimeExports.cpp` (`ctorCensusDump`) |
| `ECO_BOX_CENSUS_OUT` | path | The box census (plans/primitive-boxing-elimination.md): counts every boxed Int, Float and Char the runtime allocates, with the stack that made it, and writes `int float char stack` rows at exit (frames of an executable as `module+0xoffset`). Compiled code's boxes always reach it: a primitive box is never allocated inline or in a group (plans/primitive-boxing-zero.md §5). Report with `scripts/box-census.py`; the self-build census is `scripts/box-census-selfbuild.sh`; E2E tests check it with `-- BOXES: n` | `runtime/src/allocator/RuntimeExports.cpp` (`eco_box_census_note`) |
| `ECO_CLOSURE_STATS` | non-empty, not `0` | At exit, dumps per-evaluator closure creates/extends (blind at inline-alloc sites; build with `ECO_INLINE_ALLOC=0`) | `runtime/src/allocator/RuntimeExports.cpp:877` |
| `ECO_HASH_CENSUS` | `1` | At exit, prints the value hash's String census to stderr: String hashes and units read by form, length, where the String lived at hash time (nursery age 0, survived, old generation, PermanentSpace) and nesting, and repeated hashes of the same object within a minor epoch (plans/seq-data-structures-performance.md D4) | `runtime/src/allocator/ValueHash.cpp` (`census`) |
| `ECO_CONS_SITES` | presence | Tallies cons allocations per site and dumps them at exit | `runtime/src/allocator/RuntimeExports.cpp:368` |
| `ECO_GC_EXIT_MAJOR` | exactly-`1` prefix (`[0]=='1'`) | Forces one major GC after `eco_main` returns, so the exit stats show the live retained set (GC section cross-reference) | `runtime/src/platform/ProgramStart.cpp` (`runOnThisThread`, `atexitPrintStats`) |

### Kernel C++ environment variables and debug toggles

| Name | Values / default | Effect | Source |
|---|---|---|---|
| `ECO_SEQDICT_VALIDATE` | `1` | Before comparing two SeqDicts with `==`, checks both for the layout invariants of plans/seq-data-structures-performance.md §4.2 (order array, trie reachability, bitmaps, canonical form) and aborts with the broken one; the eco-system SeqDict tests set it | `elm-kernel/src/core/Utils.cpp` (`seqDictEq`), `elm-kernel/src/core/SeqDict.hpp` (`validateSeqDict`) |
| `TZ` | IANA name, optional leading `:` | `Time.here`/zone name: used before `/etc/localtime` on Linux, macOS and Windows | `elm-kernel/src/time/TimeExports.cpp:92`, `:130`, `:151` |
| `CURL_CA_BUNDLE` | path | CA bundle for HTTPS when the request has no explicit `caInfo` (libcurl does not read this itself). The AOT E2E runner sets it to its test server's cert | `runtime/src/platform/HttpService.cpp:229`, `test/aot_e2e_main.cpp:127` |
| `HOME`; Windows `APPDATA`, then the home directory (`HOME`, `USERPROFILE`) | standard | The compiler's application data directory (`~/.name`, `~/Library/Application Support/name` on macOS, `%APPDATA%/name` on Windows); an unset or empty `HOME` falls back to the user database | `compiler/src/Utils/Main.elm` (`appDataDirFor`), `system-kernel/src/eco-system/FileSystem/FileSystem.cpp` (`homeDirectoryString`) |
| any name (`System.environmentVariables`) | arbitrary | Elm programs read any variable through eco/system's `System.environmentVariables` (read when the task runs) | `system-kernel/src/eco-system/System/System.cpp` |
| `ECO_KERNEL_DEBUG` (compile-time macro / CMake option) | CMake option default **OFF**; the `dev` preset turns it ON | Enables `ECO_KLOG` `[eco-kernel:<tag>]` stderr traces in the ElmKernel_Http target | `CMakeLists.txt`, `elm-kernel/src/KernelDebug.hpp:15`, `elm-kernel/CMakeLists.txt:343` |
| `ECO_RUN_WINDOWS` (CMake option) | **ON** | `eco run` on Windows (master ruling M31 U2): ON compiles the unverified spawn-wait-exit launcher that runs `eco-run.exe`, with the known defect that JIT code registers no unwind data on Windows, so a GC walk can miss roots in deeper JIT frames; OFF makes `eco run` print `eco run is not supported on Windows yet` and exit 1 before building. No effect elsewhere | `CMakeLists.txt`, `runtime/src/platform/EcoRunLaunch.hpp`, `plans/eco-run-jit-09-cli.md` |

### Test runners (`test/`)

`TEST_FILTER` is not read by any C++ code. It is a CMake-target convention: the targets `check`, `run-tests`, `full`, `stress`, `run-mlir-equivalence` and `run-aot-e2e` wrap the runner in `sh -c '<runner> ${TEST_FILTER:+--filter "$TEST_FILTER"}'` (`CMakeLists.txt:1184`, `:1192`, `:1202`, `:1219`, `test/CMakeLists.txt:309`, `:377`). All `--filter` options below match by **substring** of the test name (`test/TestSuite.hpp:289`).

#### `test` (unit + JIT E2E suite): `test/main.cpp`

| Name | Values / default | Effect | Source |
|---|---|---|---|
| `-n, --num-test-loops <N>` (alias `--num-tests`) | > 0, default `5` | RapidCheck `max_success` per property | `test/main.cpp:294`, `:89` |
| `-s, --seed <SEED>` | uint64; default time-based | RapidCheck seed, printed for reproduction | `test/main.cpp:296` |
| `-m, --max-size <N>` | > 0, default `50` | RapidCheck `max_size` | `test/main.cpp:297`, `:90` |
| `--max-discard-ratio <N>` | > 0, default `10` | RapidCheck `max_discard_ratio` | `test/main.cpp:298`, `:91` |
| `-v, --verbose` | off | Verbose output and statistics | `test/main.cpp:299` |
| `--list` | off | List tests without running them | `test/main.cpp:300` |
| `-f, --filter <PAT>` | empty = all | Run only tests whose name contains PAT | `test/main.cpp:301` |
| `-r, --repeat <N>` | > 0, default `1` | Run the suite N times (cannot be combined with `--duration`) | `test/main.cpp:302` |
| `-t, --duration <TIME>` | `<n>s\|m\|h\|d` | Loop the suite until TIME expires, then exit 0 | `test/main.cpp:303` |
| `--timeout <TIME>` | same units | Fail if the run exceeds TIME | `test/main.cpp:304` |
| `--no-shrink` | off | **DEAD**: parsed into `config.no_shrink`, never used | `test/main.cpp:305`, `:375` |
| `--reproduce <STRING>` | empty | **DEAD**: parsed into `config.reproduce`, never used | `test/main.cpp:306`, `:378` |
| `--no-show-seed` | seed shown | Hide the seed banner | `test/main.cpp:307` |
| `-i, --interactive` | off | Interactive test/suite selection loop | `test/main.cpp:308`, `:1172` |
| `-h, --help` | | Help | `test/main.cpp:309` |
| env `RC_PARAMS` (written, not read) | | The runner overwrites RapidCheck's `RC_PARAMS` from the flags above, so a user-set `RC_PARAMS` is ignored | `test/main.cpp:237` |
| env `ECO_TEXT_MLIR` | set and not `0` | JIT E2E: passes `--text-mlir` to the frontend (text MLIR instead of bytecode) | `test/TestSuite.hpp:24`, `test/ElmE2ETestBase.hpp:480` |

The unit tests ignore `ECO_HEAP_CONFIG` for the old generation; see the GC section.

#### `stress-test` (Elm stress programs): `test/stress-elm/main.cpp` (POSIX only)

| Name | Values / default | Effect | Source |
|---|---|---|---|
| `-f, --filter <PAT>` | all | Substring filter | `test/stress-elm/main.cpp:88` |
| `-r, --repeat <N>` | default `1` | Repeat the suite (cannot be combined with `--duration`) | `test/stress-elm/main.cpp:89` |
| `-t, --duration <TIME>` | `s\|m\|h\|d` | Loop until TIME, then exit 0 (cannot be combined with `--timeout`) | `test/stress-elm/main.cpp:90` |
| `--timeout <TIME>` | | Fail when exceeded; also passed to Elm as `StressFlags.timeoutMs` | `test/stress-elm/main.cpp:91` |
| `-n, --num-test-loops <N>` | default `100` | Passed to Elm as `StressFlags.numLoops` | `test/stress-elm/main.cpp:92`, `:25` |
| `-m, --max-size <M>` | default `100` | Passed to Elm as `StressFlags.maxSize` | `test/stress-elm/main.cpp:93`, `:27` |
| `-s, --seed <SEED>` | default `0` (= time-based per help) | Passed to Elm as `StressFlags.seed` | `test/stress-elm/main.cpp:94` |
| `--list` | | List tests | `test/stress-elm/main.cpp:95` |
| `-v, --verbose` | | Verbose; also `StressFlags.verbose` | `test/stress-elm/main.cpp:96` |
| `-h, --help` | | Help | `test/stress-elm/main.cpp:97` |

#### `aot-e2e-runner` (Elm -> MLIR via the Stage 3 JS runner -> `eco-boot-native` -> run ELF): `test/aot_e2e_main.cpp`

| Name | Values / default | Effect | Source |
|---|---|---|---|
| `--filter <pat>` / `--filter=<pat>` | all | Substring filter on the display name | `test/aot_e2e_main.cpp:526` |
| `--jobs <N>` / `--jobs=<N>` | default = hardware cores (fallback 4); clamped to [1, 16] | Concurrent tests | `test/aot_e2e_main.cpp:530`, `:513` |
| `--list`, `-h/--help` | | List / help. An unknown argument prints help | `test/aot_e2e_main.cpp:522-524` |
| env `AOT_E2E_JOBS` | integer > 0 | Overrides `--jobs` (the environment wins over the flag) | `test/aot_e2e_main.cpp:539` |
| env `ECO_AOT_EXTRA_FLAGS` | whitespace-split string | Extra arguments added to every `eco-boot-native` call, for example `--parallel-opt=dev` | `test/aot_e2e_main.cpp:392` |

The runner runs the frontend as `node --stack-size=65536 … make --optimize --debug` (optimized mode; the test programs print through `Debug.log`) with `NODE_OPTIONS=--max-old-space-size=12000` (`test/aot_e2e_main.cpp:364-377`).

#### `mlir-equivalence` (Stage 2 JS vs Stage 6 native compiler byte-identical MLIR): `test/mlir_equivalence_main.cpp`

| Name | Values / default | Effect | Source |
|---|---|---|---|
| `--filter <pat>` / `--filter=<pat>` | all | Substring filter | `test/mlir_equivalence_main.cpp:401` |
| `--jobs <N>` / `--jobs=<N>` | default `4`; clamped to [1, 16] | Concurrency | `test/mlir_equivalence_main.cpp:405`, `:388` |
| `--list`, `-h/--help` | | List / help | `test/mlir_equivalence_main.cpp:397-399` |
| env `MLIR_EQUIV_JOBS` | integer > 0 | Overrides `--jobs` | `test/mlir_equivalence_main.cpp:414` |

### Inherited LLVM/MLIR options (`eco-boot-native`, `ecoc`)

Both tools call `registerAsmPrinterCLOptions()`, `registerMLIRContextCLOptions()` and `registerPassManagerCLOptions()`, and apply them to the lowering PassManager (`applyPassManagerCLOptions`). Every upstream option is therefore accepted. The most useful ones:

- `--mlir-print-ir-before=<pass>` / `--mlir-print-ir-after=<pass>` / `--mlir-print-ir-before-all` / `--mlir-print-ir-after-all` / `--mlir-print-ir-after-change` / `--mlir-print-ir-after-failure` / `--mlir-print-ir-module-scope`
- `--mlir-timing` / `--mlir-timing-display=list|tree` (per-pass timing; `eco-boot-native` also prints its own `--lowering-stats`)
- `--mlir-pass-statistics`, `--mlir-pass-pipeline-crash-reproducer=<file>`
- `--mlir-disable-threading` (also turns off `ECO_ECO2LLVM_PARALLEL`'s parallel path), `--mlir-print-op-on-diagnostic`, `--mlir-print-stacktrace-on-diagnostic`
- `--mlir-print-debuginfo`, `--mlir-print-op-generic`, `--mlir-elide-elementsattrs-if-larger=<n>`
- Every LLVM `cl::opt` linked into the binary is also accepted (for example `--time-passes`, `--print-after-all`, and `-debug-only=` when LLVM is built with assertions).

There is no flag for the target triple or CPU: both tools use `JITTargetMachineBuilder::detectHost()` or `createEcoTargetMachine`.

### Compile-time switches that change tool behaviour

The CMake options themselves are covered in another section.

- `ECO_LOWERING_VALIDATION`: turns on the MLIR per-pass verifier and the LLVM module verifier in `eco-boot-native`/`ecoc`/`eco`. Adds the `CheckEcoClosureCaptures`, `EcoGCLivenessAudit` (now only checks that no `eco.cse_safe` survives EcoGCPrepare) and `EcoBoxedStoreVerify` passes (`runtime/src/codegen/EcoPipeline.cpp:61`, `:158`, `:176`; `runtime/src/codegen/eco-boot.cpp:365`).
- `ECO_KERNEL_DEBUG`: kernel stderr tracing (table above).
- `ECO_FORBID_PRIMITIVE_BOXES` (`runtime/src/allocator/BoxPolicy.hpp`, default 1 since 2026-12-08): the box assert, REP_BOX_002. Every place that makes a boxed Int, Float or Char aborts with `[eco] FATAL: a boxed Int was created` and the stack, unless `eco_primitive_boxes_permitted` is set (only the unit-test binary and `ecoc` set it). At 0 the check is compiled out entirely; independent of `NDEBUG`. Set it in the header, or with `-DECO_FORBID_PRIMITIVE_BOXES=0` for one build dir (plans/primitive-boxing-zero.md §7).
- `ENABLE_GC_STATS` / `ECO_GC_DEBUG` / `P1_CENSUS_COMPILED` / `ECO_HEAP_VALIDATE`: change what generated programs and the test binaries print at exit, and add GC checks (GC section).
- `_WIN32`: `eco-boot-native` runs the MLIRContext single-threaded and exits through `TerminateProcess`.

### Dead or inconsistent items

- **Dead flags:**
  - `ecoc -o` and `ecoc -verify-diagnostics` are declared but never read.
  - `test --no-shrink` and `test --reproduce` are parsed but never used.
  - `ecoc -no-verify-parse` is close to dead: `main()` runs `verify(*module)` right after parsing (`runtime/src/codegen/ecoc.cpp:451`), so invalid IR still fails before `-emit=mlir` can dump it.
- **Stale comment:** `KernelDebug.hpp` says `ECO_KERNEL_DEBUG` "defaults ON"; the CMake default is OFF.
- **Presence-type variables where `=0` still enables the switch:** `ECO_LAX_CASE_VERIFY`, `ECO_FCA_SCAN`, `ECO_PAP_HISTO`, `ECO_GCPREPARE_CENSUS`, `ECO_GCLEAF_MARK_REPORT`, `ECO_ECO2LLVM_STATS`, `ECO_LIST_TEMPLATE_DEBUG`, `ECO_LIST_CURSOR_DEBUG`, `ECO_LSS_DISPATCH_SITE_COUNTERS`, `ECO_CAP_INLINE_GCFREE_ONLY`, `ECO_CAP_INLINE_DEBUG`, `ECO_CONS_SITES`.
- **Precedence:** `AOT_E2E_JOBS` and `MLIR_EQUIV_JOBS` override an explicit `--jobs`. The environment beats the flag, which is the reverse of the usual convention.
- **Unified `eco`:** backend options (opt level, split/parallel-opt, gc-sections, IR dumps) cannot be reached from `eco`. It always uses `EcoNativeOptions{}` defaults, and only the environment variables above can change its lowering.

## Runtime: heap and GC

All runtime heap/GC tuning lives in one struct, `Elm::HeapConfig` (`runtime/src/allocator/AllocatorCommon.hpp:600`). Each field's default comes from a `constexpr` constant earlier in that file (`AllocatorCommon.hpp:51-382`). The table defaults below are read from that code.

### How configuration is resolved

| Step | What happens | Source |
|---|---|---|
| 1. Struct defaults | `Allocator::initialize(const HeapConfig& = HeapConfig())` starts from the in-class initializers. The generated-program entry calls `initialize()` with no arguments, so it gets pure struct defaults. | `runtime/src/allocator/Allocator.hpp:84`, `runtime/src/platform/ProgramStart.cpp` (`runOnThisThread`) |
| 2. `ECO_HEAP_CONFIG` | If set and non-empty, it must be a **file path** to a JSON object. Inline JSON is not accepted: the value goes to `std::ifstream`. Keys are applied on top of step 1. An **unknown key throws** (`std::invalid_argument`), so the program fails at heap init. | `runtime/src/allocator/HeapConfigJson.cpp:485-489`, `:154-275` |
| 3. `ECO_GC_*` / region env vars | Applied after the JSON file, so **env beats JSON** (see the env table). | `HeapConfigJson.cpp:591-612`, `Allocator.cpp:246` |
| 4. `resolveNurseryRegions()` | `nursery_regions = 2` (auto) becomes 1; an incompatible config throws (see `nursery_regions` below). | `AllocatorCommon.hpp:949-951`, `Allocator.cpp:247` |
| 5. `validate()` | Range and cross-field checks. On failure it throws `std::invalid_argument`. | `AllocatorCommon.hpp:953-1386` |
| First-init-only geometry | The reservation and the nursery/old-gen split (`nursery_offset`) are computed once, on the first `initialize()`. `reset()` re-derives slice geometry but never the region. | `Allocator.cpp:282-286` |

**Byte-size values** can be a JSON integer (raw bytes) or a string with a power-of-two suffix: `K`/`M`/`G`, optionally followed by `B` or `iB`, e.g. `"16M"` or `"512KiB"` (`HeapConfigJson.cpp:33-93`). The same parser also reads several *count* keys: `nursery_block_count`, `nursery_max_block_count`, `string_tiny_slice_limit`, `utf8_view_min_len`, `minor_sweep_divisor`, `incremental_mark_min_slice_units` and `heal_parallel_min`. So `"1K"` is accepted there and means 1024. (The former `mark_work_ratio` key has been removed: a file that still sets it is rejected as an unknown key.)

**Fraction** keys must be JSON numbers in [0, 1]; values outside that are rejected at parse time (`HeapConfigJson.cpp:95-106`). **Double** keys only need to be numbers; `validate()` checks their range. **u32/i32** keys must be JSON integers.

**No compiled-in JSON exists.** `compiler/cmake/bootstrap/build-kernel/heap-config.json` is copied to `build/compiler/build-kernel/heap-config.json` at configure time (`compiler/CMakeLists.txt:193-200`). The runtime never reads it on its own. It takes effect only when a harness sets `ECO_HEAP_CONFIG` to it, e.g. `heap-profile.py:60,1085`.

That file lists all **88** keys at their current struct defaults, and so does `heap-profile.py` `BASELINE_HEAP`. Both are generated from a default-constructed `HeapConfig` and checked to round-trip through `applyHeapConfigJsonFile`, so a harness baseline is exactly the shipped configuration. "Auto" values are written as their sentinels (thread counts `0`, `nursery_regions` `2`, `nursery_region_eden_flip` `-1`). Regenerate both files when a default in `AllocatorCommon.hpp` changes.

**Unit-test caveat (verified).** `TestHelpers::initAllocatorWith` (`test/allocator/TestHelpers.cpp:39-50`) calls `initialize(config)` and then `AllocatorTestAccess::reset(alloc, &config)`. `Allocator::reset` (`Allocator.cpp:1023-1047`) re-applies only `resolveNurseryRegions()` and `validate()`; it never re-reads `ECO_HEAP_CONFIG` or `ECO_GC_*`. As a result:

- Env and JSON affect only the *first* `initialize()` of a test binary.
- Even that config is immediately overwritten by the test's own programmatic config.
- The one lasting effect is the first-init region split and the helper jitter.

The test binaries (`test`, `stress-test`) run every isolated test and every E2E program in a spawned child, `<self> --isolated-child <result> <kind> <args…>` (kinds `case`, `codegen`, `span-codegen`, `elm`; `test/SpawnedChildren.hpp`, SYS_008). That mode is internal: the harness passes a zero-filled result file the child maps, and captures the child's stdout and stderr in a per-test file. `initAllocator` takes the config as given, so unit tests run the region nursery by default. `initLegacyAllocator` is the only route to the legacy nursery, for the tests whose subject it is (plans/region-nursery-everywhere.md). E2E children re-install the production config at every `EcoRunner::reset()` (`Allocator::environmentConfig()`), and `test/RegionNurseryGuard.hpp` fails any E2E program that is not on the region nursery unless the environment asks for legacy. To change minor threads across the whole suite, use `ECO_TEST_MINOR_THREADS`, which is applied into each test config (`TestHelpers.cpp:17-31`).

"Auto" thread counts are resolved in `OldGenSpace.cpp:2922-2968`. `gc::availableCpus()` returns the affinity mask, capped by the cgroup v2 quota (`GCHelperPool.hpp:308-311`). Every "auto" below uses it. On this 24-CPU host the defaults resolve to 16 markers, 8 minor workers and 4 background markers.

### Heap config JSON keys — heap-wide and placement

| Name | Type / units | Default | Effect | Source |
|---|---|---|---|---|
| `max_heap_size` | bytes | 24 GiB | Virtual reservation for the whole heap; the old-gen cap is this minus the nursery region. Must be > 0 and ≤ 8 TB (the HPointer limit). | `AllocatorCommon.hpp:75,604`; `Allocator.cpp:258` |
| `nursery_region_bytes` | bytes | 0 = policy `min(4 GiB, max_heap_size/2)` → 4 GiB | Address space for the nursery region; the old gen gets the rest (HEAP_043). If nonzero it must be a multiple of `2*alloc_buffer_size`, ≥ `nursery_max_block_count*alloc_buffer_size`, and ≤ `max_heap_size/2`. | `AllocatorCommon.hpp:88,618,840-848,1119-1138` |
| `alloc_buffer_size` | bytes | 512 KiB | Size of one nursery block and one old-gen BBoP page. Must be ≥ the OS page, ≤ the old-gen cap, and must divide `initial_old_gen_size`. | `AllocatorCommon.hpp:91,621` |
| `large_object_threshold` | bytes | 8 KiB | At or above this, an allocation bypasses the nursery (split header for strings/bytes). Must be ≤ `alloc_buffer_size`. For the region nursery it must also be ≤ the largest old-gen size class + 8; otherwise `nursery_regions` auto throws (set 0 for the legacy nursery). | `AllocatorCommon.hpp:94,624,925-935` |
| `large_ptr_nursery_divisor` | u32 | 8 | A large pointer-bearing object goes to the nursery if its size ≤ min(nursery capacity / divisor, max size); otherwise it goes to the young LOS (YLOS). 0 = always YLOS. | `AllocatorCommon.hpp:100,629` |
| `large_ptr_nursery_max_size` | bytes (multiple of 8) | 128 KiB | Fixed upper bound for the placement rule above. 0 = no fixed bound. | `AllocatorCommon.hpp:103,630` |

### Heap config JSON keys — strings / ropes (not GC, but same file)

| Name | Type / units | Default | Effect | Source |
|---|---|---|---|---|
| `string_flatten_limit` | UTF-16 units (byte-size parser) | **128K** (131072; 32K until 2026-09-29) | Concat results at or below this flatten to a leaf; larger ones build a rope. | `AllocatorCommon.hpp:110,655` |
| `string_append_rope_min` | UTF-16 units (byte-size parser) | 16K (16384) | `++` builds a rope, whatever the total, once either operand is at least this long, so a String grown by appends is not copied at each one (plans/string-native-slow-cases.md). | `AllocatorCommon.hpp` (`STRING_APPEND_ROPE_MIN`) |
| `string_tiny_slice_limit` | UTF-16 units | 128 | Slices at or below this are copied instead of allocating a `StringSlice`. | `:111,638` |
| `utf8_view_min_len` | bytes | 32 | Minimum ASCII payload for a zero-copy `StringUtf8View`. | `:116,642` |
| `utf8_strings_enabled` | bool | true | Master switch for UTF-8 string forms. | `:120,645` |
| `rope_max_height` | u32 | 32 | **No effect**: read by nothing (rope rebalancing is unimplemented). Still accepted so old files parse. | `AllocatorCommon.hpp:746`; `HeapConfigJson.cpp:451` |
| `rope_leaf_count_limit` | u32 | 64 | **No effect**: read by nothing. Still accepted so old files parse. | `AllocatorCommon.hpp:749`; `HeapConfigJson.cpp:453` |
| `rope_min_leaf_size` | u32 | 128 | **No effect**: read by nothing. Still accepted so old files parse. | `AllocatorCommon.hpp:752`; `HeapConfigJson.cpp:455` |

### Heap config JSON keys — nursery and minor GC

| Name | Type / units | Default | Effect | Source |
|---|---|---|---|---|
| `nursery_block_count` | count (even, ≥ 2) | 256 (= 64 MiB per side) | Initial nursery size in blocks. Must be ≤ `nursery_max_block_count`, and the initial per-side size must fit one slice. | `AllocatorCommon.hpp:134,659` |
| `nursery_max_block_count` | count (even) | **384** (192 MiB total; 1024 → 512 on 2026-09-22, 512 → 384 on 2026-09-29) | Adaptive growth ceiling; sets minor pause length (p99 8 ms at 128 blocks … 65 ms at 1024). It also sets the region-nursery extent stride: the next power of two ≥ `(nmbc/2)*abuf`, i.e. 128 MiB. Regions per slot = region bytes / (extents × stride). | `:148,682` |
| `nursery_gc_threshold` | fraction (0, 1] | 0.95 | Nursery occupancy that triggers a minor GC. | `:143,665`; `NurserySpace.cpp:126,340` |
| `nursery_growth_threshold` | fraction (0, 1) | 0.20 | Post-minor survivor occupancy above which the nursery grows. Used by both the legacy and region nursery. | `:146,668`; `NurserySpace.cpp:410`, `NurseryRegion.cpp:193` |
| `promotion_age` | u32, 1..3 | **1** (tuned from 2 on 2026-09-22) | Legacy nursery: survivals before promotion. **Region nursery: tenure age k** (TG7b). It also sets geometry: survivor extents = k + 2. The region nursery requires k ∈ 1..3. | `:152,671,884-888` |
| `use_hybrid_dfs` | bool | true | DFS spine copying for Cons lists in minor GC. Honoured by the serial, parallel and region engines. | `:155,674`; `NurserySpace.cpp:1984`, `NurseryParallel.cpp:511`, `NurseryRegion.cpp:608` |
| `gc_minor_threads` | u32, 0..64 | 0 = auto: `min(cap, availableCpus)` | Parallel minor copy workers (TG6, HEAP_067). 1 = serial Cheney reference. Forced to 1 if `old_gen_bitmap_alloc` is off. | `:238,716`; `OldGenSpace.cpp:2946-2953` |
| `gc_minor_threads_cap` | u32, 1..64 | 8 | Cap for auto minor workers. | `:239,717` |
| `minor_lab_bytes` | bytes, multiple of 8, 4 KiB..1 MiB | 8 KiB | Per-worker to-space LAB size. | `:240,718` |
| `minor_parallel_min_bytes` | bytes | 4 MiB | A minor with less from-space object data than this runs serially. Also gates the parallel tenure engine. | `:241,719`; `NurseryParallel.cpp:598`, `NurseryTenure.cpp:535` |
| `minor_prefetch_children` | bool | true | Child prefetch in the parallel minor. | `:242,720` |
| `minor_fifo_order` | bool | false (LIFO, depth-first) | Grey order of the parallel minor. This is a retention input: promotion order changes the old-gen peak. | `:246,721`; `NurseryParallel.cpp:646` |
| `nursery_regions` | u32: 0 / 1 / 2 | **2 = auto** | 0 = legacy semi-space nursery. 1 = region nursery (eden + survivor extents, HEAP_069); throws if incompatible. 2 = region nursery; an incompatible config throws (never a silent fallback to legacy; legacy must be 0, explicitly). Compatible means: `promotion_age` 1..3, `old_gen_bitmap_alloc`, LOT ≤ largest class + 8, and ≥ 1 heap slot. **At defaults this resolves to 1.** | `:263,724,912-951` |
| `nursery_region_eden_flip` | i32: −1 / 0 / 1 | −1 = on only in `ECO_HEAP_VALIDATE` builds | Double-buffered (quarantined) eden in the region nursery. Adds one extent per slot. | `:264,725,880-883` |
| `tenure_mode` | u32: 1 / 2 | **2 = concurrent** | Region-nursery tenure job. 1 = runs in the hand-over pause (exact reference). 2 = runs on the heap's tenure collector during the next epoch (TG7d default). | `:265,726` |
| `tenure_sync_threads` | u32, 0..64 | 1 | Threads for a synchronous tenure job. 1 = exact engine; 0 = the minor's worker count. | `:266,727`; `NurseryTenure.cpp:520` |
| `tenure_help` | u32: 0 / 1 | 1 | A late concurrent job at the next pause: 0 = wait, 1 = stop it and finish it in the pause. | `:267,728`; `NurseryTenure.cpp:587,616` |
| `tenure_help_threads` | u32, 0..64 | 0 = the minor's worker count | Threads used when helping a late job. 1 = exact. | `:268,729` |
| `tenure_priority` | i32, 0..20 | 0 = inherit | Nice value of the tenure collector thread; 20 = SCHED_IDLE. Never lowered by default: that was the 5c trap. | `:269,730` |
| `heal_parallel_min` | count (heal slots) | 65536 | Above this many heal slots, the heal runs on the gang. | `:270,731` |
| `shadow_granule_log2` | u32: 3 or 4 | 4 (16-byte granule) | Granule of the region nursery's shadow map. 4 halves the shadow versus 3 and **requires every survivor ≥ 16 B**: a smaller one aborts in every build. HEAP_071 guarantees it, because an empty String or Bytes is the Empty constant, never a heap object. 3 (8-byte granule) has no limit. | `:286,754`; `NurseryRegion.cpp:134,404` |
| `tenure_collector_threads` | u32, 1..32 | 1 | Tenure collector threads per heap in mode 2. 1 = exact engine; > 1 = concurrent parallel engine. | `:275,733` |
| `tenure_fifo_order` | bool | false (LIFO) | Promotion order of the exact tenure engine. This is a retention input. | `:278,734` |

### Heap config JSON keys — old generation, major-GC triggers, marking

| Name | Type / units | Default | Effect | Source |
|---|---|---|---|---|
| `initial_old_gen_size` | bytes | 16 MiB | Old-gen commit at startup. Must be > 0, a multiple of `alloc_buffer_size`, and < the old-gen cap. | `AllocatorCommon.hpp:160,679` |
| `major_gc_initiating_occupancy` | fraction (0, 1) | **0.95** (tuned from 0.85 on 2026-09-22) | Occupancy trigger: committed/cap above this schedules a major. Must be > `major_gc_target_utilization`. | `:166,682` |
| `major_gc_global_pressure_fraction` | fraction (0, 1] | 0.85 | GlobalPressure trigger (anti-ballooning backstop) as a fraction of the old-gen cap. | `:177,685` |
| `major_gc_target_utilization` | fraction (0, 1) | 0.50 | Post-major live/committed target that drives cap growth. | `:180,688` |
| `major_gc_garbage_fraction` | fraction [0, 1) | 0.70 | Garbage-fraction trigger: bytes allocated since the last major, as a fraction of committed. 0 disables it. The major trigger is **chaotic** (small gf changes move major count and old-gen peak non-monotonically, see `plans/threaded-gc-07b-tenure-ageing.md` §7): judge it on a sweep, never one point. | `:183,691` |
| `major_gc_live_budget` | double ≥ 0 | 3.0 | LiveBudget trigger: a major fires when bytes allocated since the last major reach k × live_ref. 0 = off. The one deterministic RSS lever (lower k = more majors, lower peak). 3.0 since 2026-09-29, when the validate failures it exposed (HEAP_072, HEAP_051) were fixed; 4.5 before. | `:362,788` |
| `live_growth_bound` | double, 0 or ≥ 1 | 1.5 | live_ref = min(L_i, r × L_{i−1}). 0 = off. | `:339,765` |
| `major_gc_live_budget_paced` | bool | true | Measure LiveBudget at the hand-off instead of t0 (5c Part B). | `:307,745` |
| `major_gc_headroom_margin` | double, 0..8 | 1.5 | Enables the Headroom trigger (> 0). It starts the cycle earlier when near the cap. | `:306,744` |
| `major_gc_garbage_backstop` | fraction; 0 or in (`major_gc_garbage_fraction`, 1) | 0.0 (off) | While LiveBudget is on, raises the garbage-fraction threshold to this value. | `:308,746` |
| `garbage_denom_cap` | double, 0 or ≥ 1 | 0 (uncapped) | Bitmap mode only: garbage-trigger denominator = min(committed, cap × committed at the last major). | `:331,762` |
| `demote_live_fraction` | double [0, 1] | 0.3 | At the end of mark, a uniform block becomes mixed if live ≤ this × block size. 0 = never. | `:325,758` |
| `decommit_on_oldgen_release` | bool | true | `madvise(DONTNEED)` released old-gen blocks. This now goes through the deferred PageWork path. | `:186,695`; `Allocator.cpp:811`, `PageWork.hpp:51` |
| `old_gen_bitmap_alloc` | bool | true | Bitmap allocation for uniform size-class blocks plus gap sweep (HEAP_054). **Required by** incremental and concurrent mark, parallel minor/mark and the region nursery. Turning it off also requires `incremental_mark=false`, otherwise `validate()` throws. | `:214,710` |
| `incremental_mark` | bool | true | Spreads the major mark over the following minors (TG5a, HEAP_063). | `:315,749` |
| `incremental_mark_slices` | u32, ≤ 4096 | 32 | T = slices per cycle. 0 = the whole cycle in the t0 pause. | `:316,750` |
| `incremental_mark_min_slice_units` | count ≥ 1 | 16384 | Minimum mark work per slice (about 0.7 ms). | `:317,751` |
| `incremental_mark_predict_growth` | double, 1..4 | 1.25 | Growth factor in the slice-pacing prediction. | `:318,752`; `OldGenSpace.cpp:4153` |
| `incremental_mark_finish_fraction` | double in (`global_pressure_fraction`, 1] | 0.95 | Cap fraction at which a running cycle is forced to finish. | `:319,753` |
| `incremental_mark_deferred_finish` | double, 0 or [0.25, 64] | 1.0 | F of the deferred-bytes finish (HEAP_084): a running cycle finishes early, by the pressure path, once the dead young large bodies it has deferred to its handoff reach max(F × live_ref, floor). live_ref is the cycle's t0 estimate, the bytes the last mark traced (raw bodies excluded, HEAP_057). 0 = off: a cycle then holds every dead young large body until its scheduled handoff. | `AllocatorCommon.hpp:351,800` |
| `incremental_mark_deferred_floor` | double, [1, 1024] | 1.0 | That finish's least threshold, in direct-allocation budgets (`direct_alloc_minor_budget`, HEAP_079), or in minor thresholds when the budget is 0. | `:354,801` |
| `gc_mark_threads` | u32, 0..64 | 0 = auto: `min(cap, availableCpus)` | Parallel foreground markers (TG5b, HEAP_064). 1 = serial reference. Forced to 1 without bitmap alloc. | `:222,713`; `OldGenSpace.cpp:2922-2930` |
| `gc_mark_threads_cap` | u32, 1..64 | 16 | Cap for auto markers. | `:223,714` |
| `conc_mark` | u32: 0 / 1 / 2 | **2 = concurrent** | 0 = in-pause slices (05b). 1 = whole mark in the t0 pause (determinism reference). 2 = background markers, with the mutator assisting when late (TG5c, HEAP_065). Mode 2 needs `incremental_mark` and bitmap alloc. | `:290,737`; `OldGenSpace.cpp:2955-2968` |
| `conc_mark_threads` | u32, 0..63 | 0 = auto: `min(cap, CPUs−1)` | Background markers. Clamped to 64 − foreground markers. | `:291,738` |
| `conc_mark_threads_cap` | u32, 1..63 | 4 | Cap for auto background markers. | `:292,739` |
| `conc_mark_priority` | i32, 0..20 | 0 = inherit | Background marker nice value; 20 = SCHED_IDLE. A low priority caused pauses of up to 9.5 s, so keep 0. | `:293,740` |
| `conc_mark_assist_lag` | u32, ≤ 4096 (cycle steps) | 8 | Grace period before the mutator assists a lagging concurrent mark. | `:294,741` |
| `small_class_heap_budget_bytes` | bytes | 1 GiB | Cap on bytes committed to uniform small-class pages before larger free cells are split. 0 disables. | `:342,768` |
| `small_class_cell_max_bytes` | bytes (0 or ≥ 16) | 8 KiB (= `LARGE_OBJECT_THRESHOLD`) | Cell-size cap that defines "small" for the budget above. | `:771` |

### Heap config JSON keys — helper threads, decommit, commit-ahead (TG3)

| Name | Type / units | Default | Effect | Source |
|---|---|---|---|---|
| `gc_thread_mode` | u32: 0 / 1 / 2 | **2 = concurrent** | GC helper pool. 0 = off (inline, no pool). 1 = jobs run inline at the post point (reference). 2 = jobs run on `GCHelperPool`. | `AllocatorCommon.hpp:192,699`; `Allocator.cpp:1212` |
| `gc_helper_threads` | u32, 1..64 | 1 | Helper pool size. | `:193,700`; `Allocator.cpp:1226` |
| `gc_helper_cpu` | i32 ≥ −1 | −1 = no pinning | Pins the helper thread to a CPU. | `:194,701` |
| `decommit_delay_syncs` | u32 (pause ends) | UINT32_MAX = never | A released extent is discarded after this many unused pause ends. | `:200,702` |
| `decommit_pending_max_bytes` | bytes | 0 = no cap | Cap on released-but-not-yet-decommitted bytes. | `:201,703` |
| `decommit_delay_majors` | u32 (majors) | 1 | A released extent is discarded after this many unused major GCs. 0 = off. | `:205,704` |
| `commit_ahead_bytes` | bytes (multiple of the OS page) | 128 MiB | Commits and populates this much above the old-gen bump. 0 = off. | `:209,705` |

### Heap config JSON keys — old-gen sweep pacing

| Name | Type / units | Default | Effect | Source |
|---|---|---|---|---|
| `sweep_work_budget` | bytes > 0 | 4 KiB | Lazy-sweep work per slow-path slice. | `AllocatorCommon.hpp:347,777` |
| `minor_sweep_divisor` | count | 1 (no throttle) | Divides `sweep_work_budget` for promotion allocations inside a minor. 0 = no sweep during promotion. Added in W7. | `:786` |
| `initial_sweep_budget` | bytes ≥ `sweep_work_budget` | 64 KiB | Synchronous sweep done at the end of `finishMarkAndSweep`. | `:350,789` |
| `sweep_bytes_per_alloc_byte` | double > 0 | 2.0 | Base per-allocation sweep budget, as bytes swept per byte requested. | `:356,799`; `OldGenSpace.cpp:2075-2084` |
| `max_sweep_bytes_per_alloc` | bytes ≥ `sweep_work_budget` | 1 MiB | Soft cap applied before pressure scaling. | `:359,802` |
| `max_sweep_bytes_hard` | bytes ≥ soft cap | 4 MiB | Hard cap applied after scaling and the boost. | `:362,805` |
| `sweep_cap_ratio_low` / `_medium` / `_high` | doubles, 0 < low < med < high < 1 | 0.50 / 0.75 / 0.90 | Committed/cap pressure steps. | `:365-367,808-810` |
| `sweep_scale_low` / `_medium` / `_high` / `_crit` | doubles ≥ 1, non-decreasing | 1 / 2 / 4 / 8 | Sweep budget multiplier for each pressure step. | `:370-373,813-816` |
| `sweep_unswept_ratio_boost` | double (0, 1) | 0.50 | Unswept-block fraction that triggers the boost. | `:376,819` |
| `sweep_unswept_scale` | double ≥ 1 | 2.0 | Boost multiplier. | `:379,822` |
| `panic_sweep_slice_bytes` | bytes ≥ `sweep_work_budget` | 1 MiB | Slice size of the panic sweep before OOM. | `:382,825` |

The following are **compile-time only** and cannot be changed from JSON:

- `MARK_CHUNK_ELEMS` 1024, `MINOR_CHUNK_ELEMS` 1024, `MINOR_SPINE_RUN` 512 (`AllocatorCommon.hpp:224,247,248`)
- Size-class layout: `NUM_SMALL_CLASSES` 32, `MAX_SMALL_SIZE` 256, `MEDIUM_CLASS_BASE` 512, `NUM_MEDIUM_CLASSES_MAX` 8 (`:391-403`)
- `OS_PAGE_SIZE` (`:68-70`)

### Runtime environment variables — heap/GC configuration (override JSON)

All of these are read only in `Allocator::initialize()` (`Allocator.cpp:244-246`), so they apply on first init only. An invalid value throws.

| Name | Type / units | Default (unset) | Effect | Source |
|---|---|---|---|---|
| `ECO_HEAP_CONFIG` | file path | unset | JSON heap config file (see above). Must be a path, not inline JSON. | `HeapConfigJson.cpp:486` |
| `ECO_GC_THREAD` | `0` / `1` / `2` | — (keeps `gc_thread_mode` = 2) | Sets `gc_thread_mode`. | `HeapConfigJson.cpp:494-497,592` |
| `ECO_GC_HELPER_JITTER_US` | decimal µs ≤ 100000 | 0 | Injected jitter for the helper pool and mark gang, for determinism and race tests. Not a HeapConfig field. | `HeapConfigJson.cpp:499-514`; `OldGenSpace.cpp:2936` |
| `ECO_GC_MARK_THREADS` | decimal 0..64 | — (auto) | Sets `gc_mark_threads`. | `HeapConfigJson.cpp:518-529` |
| `ECO_GC_MINOR_THREADS` | decimal 0..64 | — (auto) | Sets `gc_minor_threads`. | `HeapConfigJson.cpp:532-543` |
| `ECO_GC_CONC_MARK` | `0` / `1` / `2` | — (2) | Sets `conc_mark`. | `HeapConfigJson.cpp:548-553` |
| `ECO_GC_CONC_MARK_THREADS` | decimal 0..63 | — (auto) | Sets `conc_mark_threads`. | `HeapConfigJson.cpp:554-565` |
| `ECO_NURSERY_REGIONS` | `0` / `1` / `2` | — (2 = auto) | Sets `nursery_regions`. | `HeapConfigJson.cpp:572-576` |
| `ECO_TENURE_MODE` | `1` / `2` | — (2) | Sets `tenure_mode`. | `HeapConfigJson.cpp:577-581` |
| `ECO_NURSERY_EDEN_FLIP` | `-1` / `0` / `1` | — (−1) | Sets `nursery_region_eden_flip`. | `HeapConfigJson.cpp:582-588` |
| `ECO_TENURE_COLLECTORS` | decimal 1..32 | — (1) | Sets `tenure_collector_threads`. | `HeapConfigJson.cpp:600-606` |
| `ECO_TENURE_FIFO` | `0` / `1` | — (0) | Sets `tenure_fifo_order`. | `HeapConfigJson.cpp:607-611` |

There is **no env override** for the other 78 keys (10 keys have one). They can only be changed through `ECO_HEAP_CONFIG`.

### Runtime environment variables — behaviour switches, stats, logs, validation

| Name | Type | Default | Effect | Build requirement | Source |
|---|---|---|---|---|---|
| `ECO_GC_EVENT_LOG` | file path | unset | Per-collection TSV log. | Minor, major, pause and cycle rows need `ECO_GC_PHASE_TIMERS`. Helper-job and stall rows need `ECO_GC_STATS`. | `GCStats.cpp:2611`; `ThreadLocalHeap.cpp:634-682,915`; `Allocator.cpp:1189` |
| `ECO_GC_PHASE_PROFILE` | any value except `0` | off | Prints `[gc-profile]` lines to stderr for majors and cycle hand-offs. | none | `ThreadLocalHeap.cpp:44-51,799,1224` |
| `ECO_GC_WALK_CHECK` | any value except `0` | off (always on in `ECO_HEAP_VALIDATE` builds) | Differential stack walk (HEAP_101): every collection walks the stack in frame-record mode and with the unwinder alone and aborts on a difference; in `eco-run` and the JIT hosts, also at every entry to the lazy resolver. A diagnostic: slow on large lazy runs. | none | `ThreadLocalHeap.cpp` (`walkCheckEnabled`) |
| `ECO_GC_EXIT_MAJOR` | `1` | off | Forces one major GC at exit so the exit stats report the live retained set. | none (the report itself needs stats) | `runtime/src/platform/ProgramStart.cpp` (`runOnThisThread`, `atexitPrintStats`) |
| `ECO_HEAP_TRACE` | any value except `0` | off | Prints `[heap-trace]` growth and GC dumps. | `-DECO_HEAP_TRACE=ON` | `Allocator.cpp:78-93` |
| `ECO_OLDGEN_DEBUG` | set / unset | off | Old-gen block and free-list debug prints. | none | `OldGenSpace.cpp:34,4897,5097` |
| `ECO_NURSERY_BULK_CLEAR` | `1` | off | Restores bulk to-space / eden zeroing, which per-site zeroing replaced. This is the bisection switch. | none | `NurserySpace.cpp:2368`; `NurseryRegion.cpp:1042` |
| `ECO_CAF_PERMANENT` | `0` disables | on | Puts CAF values and interned objects in PermanentSpace. `0` reverts to rooted old-gen allocation. | none | `PermanentSpace.cpp:98`; `RuntimeExports.cpp:666` |
| `ECO_P1_CENSUS` | `0` / `1` / `2` | 2 in validate builds, 1 in census builds | P1 survivor-write census: off, count, or abort on the first violation. | `-DECO_P1_CENSUS=ON` or `ECO_HEAP_VALIDATE` | `P1Census.cpp:88-101`; `P1Census.hpp:21-38` |
| `ECO_SURVIVOR_WRITE_CENSUS` | `1` | — | Alias for `ECO_P1_CENSUS=1`. | same as above | `P1Census.cpp:96` |
| `ECO_P1_CENSUS_SAMPLE` | power of two, 1..65536 | 16 | Sampling rate of the old-gen promoted-object table. | same as above | `P1Census.cpp:66,103-110` |
| `ECO_P1_CENSUS_EVERY` | ≥ 1 | 64 | Verify the O table every N minors. | same as above | `P1Census.cpp:68,111-118` |
| `ECO_NURSERY_POISON` | `1` | off | Fills free nursery space with 0xD8 as a zeroing tripwire. | `ECO_HEAP_VALIDATE` | `NurserySpace.cpp:89-94,2371` |
| `ECO_POISON_NONFATAL` | `1` | off | Poison census mode: reports each poison hit and nulls the slot instead of aborting. | `ECO_HEAP_VALIDATE` | `NurserySpace.cpp:1307` |
| `ECO_PERSITE_ZERO` | `1` | off | Zeroes the full object at allocation. | `ECO_HEAP_VALIDATE` | `ThreadLocalHeap.hpp:48-53` |
| `ECO_LARGE_PTR_TRACE` | `1` (stderr) or a file path | off | Traces large-object placement. | `ECO_HEAP_VALIDATE` | `ThreadLocalHeap.cpp:216` |
| `ECO_VALIDATE_FREELIST_DUP_SCAN` | `0` disables | on | O(n) duplicate-cell scan in free-list validation. | `ECO_HEAP_VALIDATE` | `OldGenSpace.cpp:4952` |
| `ECO_TEST_CHECK_AGE_SWEEP` | `1` | on in validate builds, else off | Checks the region age-extent sweep. | none | `NurseryTenure.cpp:332` |
| `ECO_TEST_TENURE_STOP_AFTER` | N | 0 | Test probe: every tenure job stops after N items. | `ECO_GC_STATS` | `NurseryRegion.cpp:172` |
| `ECO_TEST_PROMO_VIA_CTX` / `ECO_TEST_MINOR_ENGINE=P` | flags | off | Test probes: context-based serial promotion, or forcing the parallel minor engine. | `ECO_GC_STATS` | `NurserySpace.cpp:165,170` |
| `ECO_CONS_SITES` / `ECO_CLOSURE_STATS` / `ECO_DISPATCH_STATS` | set / non-`0` | off | Allocation-site and dispatch profiling tables, printed at exit. These are not GC settings. | none | `RuntimeExports.cpp:368,877,1043` |

The following are **test-harness only** and are read by `test/allocator/*`, not by the runtime:

- `ECO_TEST_MINOR_THREADS` (`TestHelpers.cpp:20`)
- `ECO_TEST_MARK_THREADS` (`IncrementalMarkTest.cpp:67`)
- `ECO_TEST_CONC_MARK` (`ParallelMarkTest.cpp:72`, `IncrementalMarkTest.cpp:73`, `ParallelMinorTest.cpp:131`)
- `ECO_CONC_SCALE_BENCH` / `ECO_CONC_SCALE_GB` / `ECO_CONC_SCALE_SLEEP_MS` (`ConcurrentMarkTest.cpp:959-962`)

These are out of scope here, but related: lowering-time env vars in `runtime/src/codegen` that shape allocation code, e.g. `ECO_INLINE_ALLOC`, `ECO_INLINE_ZERO`, `ECO_INLINE_BUMP_STATE`, `ECO_ALLOC_HOIST*`, `ECO_TLS_ROOT_STACK`, `ECO_GCFREE_LEAF`, `ECO_KERNEL_GCLEAF`.

### Compile-time switches affecting the runtime GC (runtime behaviour only)

| Macro (CMake option) | Default | Runtime effect | Env/JSON knobs it enables |
|---|---|---|---|
| `ENABLE_GC_STATS` (`ECO_GC_STATS`) | ON for non-Release builds, OFF for Release (`CMakeLists.txt:119-128`) | GC counters and timers; the exit `=== GC Statistics ===` banner (also printed on fatal signals). | Helper and stall rows of `ECO_GC_EVENT_LOG`; `ECO_TEST_*` probes |
| `ENABLE_GC_PHASE_TIMERS` (`ECO_GC_PHASE_TIMERS`, requires stats) | OFF (`CMakeLists.txt:135-146`) | Minor phase timers, promotion sampling, pause log (percentiles, MMU), event-log rows. Costs about +2.3 % GC time. | Minor, major, pause and cycle rows of `ECO_GC_EVENT_LOG` |
| `ECO_HEAP_VALIDATE` | OFF (`CMakeLists.txt:84-89`) | Stale-pointer hooks, poisoning, bitmap tripwires, post-GC heap walker, BBoP audits. **It also changes defaults:** eden flip on (`AllocatorCommon.hpp:880-883`), P1 census mode 2 (abort), age-sweep check on. This changes the region geometry: one extra extent. | `ECO_NURSERY_POISON`, `ECO_POISON_NONFATAL`, `ECO_PERSITE_ZERO`, `ECO_LARGE_PTR_TRACE`, `ECO_VALIDATE_FREELIST_DUP_SCAN`, `ECO_P1_CENSUS*` |
| `ENABLE_P1_CENSUS` (`ECO_P1_CENSUS`) | OFF (`CMakeLists.txt:95-103`) | Cheap P1 survivor-write census without the validator. Default mode 1 (count). | `ECO_P1_CENSUS`, `_SAMPLE`, `_EVERY`, `ECO_SURVIVOR_WRITE_CENSUS` |
| `ECO_HEAP_TRACE` | OFF (`CMakeLists.txt:109-115`) | Compiles in the `[heap-trace]` dumps. | `ECO_HEAP_TRACE` |
| `ECO_GC_DEBUG` | ON for Debug builds, else OFF (`CMakeLists.txt:56-63`) | Extra GC assertions and nursery stale-pointer checks. Adds a struct member, so every target must agree on it (ODR). | none |
| `ECO_LOWERING_VALIDATION` | OFF | Verifier passes plus runtime copy-loop barriers. | none |


## Build-time configuration

Everything here is fixed when you configure (`cmake --preset …` / `-D…`) or build. Runtime environment variables read by `eco` and the runtime (for example `ECO_GC_*` and `ECO_HEAP_TRACE`) are in [Runtime: heap and GC](#runtime-heap-and-gc) and [C++ backend tools](#c-backend-tools-and-native-driver). Targets are documented in [docs/build-targets.md](build-targets.md). The preset workflow is in [docs/building.md § Presets](building.md#presets), and the test targets are in [docs/testing.md](testing.md).

**Build-type-dependent defaults are evaluated only once.** `ECO_GC_DEBUG`, `ECO_GC_STATS` and `ECO_ASSERTS_ON` choose their default from `CMAKE_BUILD_TYPE` the first time a build tree is configured. After that, the value stays in `CMakeCache.txt`. If you later change `CMAKE_BUILD_TYPE` in the same tree, these options keep their old values. To pick up new defaults, delete the cache or pass the options explicitly.

### CMake options (`option(...)`)

| Name | Default | Effect | Source |
|---|---|---|---|
| `ECO_FRONTEND_ONLY` | OFF (`mac-frontend`, `win-frontend`: ON) | Configure only `compiler/` (bootstrap stages 1–5, pure Node/Elm). Skips LLVM/MLIR, libunwind, runtime, kernels and tests. No define. | `CMakeLists.txt:15` |
| `ECO_GC_DEBUG` | ON if `CMAKE_BUILD_TYPE=Debug`, else OFF | Runtime GC debug checks (nursery stale-pointer detection, extra GC asserts). Adds the global define `ECO_GC_DEBUG=1`. It changes class layout (`in_minor_gc_`), so every target must agree. | `CMakeLists.txt:56-63` (also re-declared at `runtime/src/codegen/CMakeLists.txt:16-20`; per-target copies at `:650,742,785,824`) |
| `ECO_LOWERING_VALIDATION` | OFF | Validation-only MLIR verifier passes (EcoBoxedStoreVerify, EcoPtrIntVerify, EcoGCLivenessAudit's `eco.cse_safe` check, closure-capture check). Also turns on the after-each-pass module verifier and runtime copy-loop barriers. Slow. Global define `ECO_LOWERING_VALIDATION=1`. | `CMakeLists.txt:70-75` (re-declared at `runtime/src/codegen/CMakeLists.txt:22`; per-target copies at `:425,560,653,895,1624`) |
| `ECO_HEAP_VALIDATE` | OFF | Heap-corruption detectors at every read/write/GC-walk site: stale-HPointer hooks, free-region poisoning, post-GC integrity walker, old-gen/BBoP audits. Also compiles in the P1 census in abort mode. Slow. `ECO_HEAP_VALIDATE=1` | `CMakeLists.txt:84-89` |
| `ECO_P1_CENSUS` | OFF | Compiles in the P1 survivor-write census (threaded-gc-04) without the full heap validator. The runtime mode comes from the environment variable of the same name (`0`/`1`/`2`). Always defines `ENABLE_P1_CENSUS=1` or `=0`. | `CMakeLists.txt:96-103` |
| `ECO_HEAP_TRACE` | OFF | Compiles in the per-GC `[heap-trace]` diagnostics. Output still requires the runtime environment variable `ECO_HEAP_TRACE=1`. `ECO_HEAP_TRACE=1` | `CMakeLists.txt:109-114` |
| `ECO_GC_STATS` | OFF if `CMAKE_BUILD_TYPE=Release`, else ON | GC allocation/timing counters and the exit-time `=== GC Statistics ===` banner. Always defines `ENABLE_GC_STATS=1` or `=0`. | `CMakeLists.txt:121-130` |
| `ECO_GC_PHASE_TIMERS` | OFF | threaded-gc-00 minor-GC phase timers, pause log (percentiles/MMU) and `ECO_GC_EVENT_LOG` TSV. Measured cost is about +2.3 % GC time. Configure fails with FATAL_ERROR unless `ECO_GC_STATS` is ON. Always defines `ENABLE_GC_PHASE_TIMERS=1` or `=0`. | `CMakeLists.txt:137-147` |
| `ECO_ASSERTS_ON` | OFF if `CMAKE_BUILD_TYPE=Release`, else ON | Keeps `assert()` live by adding `-UNDEBUG` per target (runtime static libs, all kernel libs). No define. | `CMakeLists.txt:181-186`; applied at `CMakeLists.txt:440`, `elm-kernel/CMakeLists.txt:328`, `eco-kernel/CMakeLists.txt:287`, `runtime/src/codegen/CMakeLists.txt:723,782,821` |
| `ECO_USE_CCACHE` | OFF | Wraps C/C++ compiles with ccache (force-sets `CMAKE_{C,CXX}_COMPILER_LAUNCHER`). | `CMakeLists.txt:164-169` |
| `ECO_FRAME_POINTERS` | OFF | Adds `-fno-omit-frame-pointer -mno-omit-leaf-frame-pointer` globally, for perf/flamegraphs. | `CMakeLists.txt:171-174` |
| `ECO_STATIC` | OFF (`release`: ON, forced by `ECO_STATIC_MUSL`) | Statically links curl/openssl/libzip/libunwind/libstdc++ into `eco`, prefers `.a` libraries, and vendors libcurl (and zlib on Windows) via FetchContent. Emits `ecoStatic=true` in the generated `EcoBootConfig.h`. | `CMakeLists.txt:182`; `runtime/src/codegen/CMakeLists.txt:1401-1416` |
| `ECO_STATIC_MUSL` | OFF (`release`: ON) | Stage B: fully static musl build (libc++/compiler-rt/LLVM libunwind, `-static` non-PIE). Force-sets `ECO_STATIC=ON` and enables the Stage C bundle install rules and CPack. | `CMakeLists.txt:192-197` |
| `ECO_JIT_TLS_MUSL` | OFF | Lets a static musl JIT host (`eco-run`) use inline TLS in JIT units (CGEN_104); off, musl keeps the call form until plans/eco-run-jit-12-tls-fast-paths.md step 7's Docker check has passed. | `CMakeLists.txt` (after `ECO_STATIC_MUSL`); `runtime/src/codegen/CMakeLists.txt` (`ECO_JIT_TLS_UNVERIFIED_HOST`) |
| `ECO_GLIBC_OUTPUT_RUNTIME` | OFF | Stage D archive-only mode: builds only the glibc-ABI PIC output-runtime archive set, with no compiler or tests. Requires `ECO_STATIC`. Incompatible with `ECO_STATIC_MUSL`. Adds `-stdlib=libc++`. | `CMakeLists.txt:207-228` |
| `ECO_LINK_WITH_BFD` | ON (`release`: OFF) | Links `eco` with `-fuse-ld=bfd`, because lld rejects `.llvm_stackmaps` relocations in PIE builds. | `CMakeLists.txt:237`; used at `compiler/CMakeLists.txt:824` |
| `ECO_KERNEL_DEBUG` | OFF (`dev`: ON) | Stderr tracing (`ECO_KLOG`) in the HTTP/File/zip kernels and the HttpService runtime. Per-target define `ECO_KERNEL_DEBUG` on ElmKernel_Http, EcoKernel_Http, EcoKernel_File and EcoRuntimeStatic. | `CMakeLists.txt:247`; `elm-kernel/CMakeLists.txt:343`, `eco-kernel/CMakeLists.txt:300`, `runtime/src/codegen/CMakeLists.txt:748` |
| `ECO_BUNDLE_STRIP` | ON | `strip --strip-debug` on every bundled `.a`/`.o` at install/CPack time. Only takes effect under `ECO_STATIC_MUSL`. | `CMakeLists.txt:529`, `:649` |
| `ECO_ALLOW_NONPORTABLE_LD` | OFF | Musl only: if no static `ld.lld` is found in `/opt/llvm-mlir/libexec/eco-bundle`, bundles the dynamic build-host `ld.lld` instead of failing. The resulting bundle is not portable. | `runtime/src/codegen/CMakeLists.txt:1088` |

### Cache variables (`set(... CACHE ...)`) and `-D` inputs

| Name | Default | Effect | Source |
|---|---|---|---|
| `ECO_FETCH_RETRIES` | `3` | Download attempts for the fetched Elm toolchain (elm, elm-format, elm-test-rs) before configure fails. | `compiler/cmake/toolchain.cmake:39` |
| `ECO_FETCH_TIMEOUT` | `600` | Total timeout per download attempt, in seconds. | `compiler/cmake/toolchain.cmake:40` |
| `ECO_FETCH_INACTIVITY_TIMEOUT` | `60` | No-data timeout per download attempt, in seconds. | `compiler/cmake/toolchain.cmake:41` |
| `ELM_EXECUTABLE` | fetched `build/toolchain/bin/elm` | Path to elm 0.19.1. | `compiler/cmake/toolchain.cmake:197` |
| `ELM_FORMAT_EXECUTABLE` | fetched elm-format 0.8.7 | Path to elm-format. | `compiler/cmake/toolchain.cmake:198` |
| `ELM_TEST_RS_EXECUTABLE` | fetched elm-test-rs 3.0.1 | Path to elm-test-rs (used by `elm-tests`). | `compiler/cmake/toolchain.cmake:199` |
| `ECO_GLIBC_RUNTIME_TREE_OUT` | `${CMAKE_BINARY_DIR}/glibc-runtime-tree` | Staging directory for the Stage D glibc output-runtime tree. Only used with `ECO_GLIBC_OUTPUT_RUNTIME`. | `CMakeLists.txt:828` |
| `ECO_GLIBC_LLVM_RUNTIMES_DIR` | `""` (auto-discover) | Overrides the directory holding glibc-PIC `libc++.a`/`libc++abi.a`/`libunwind.a`/`libclang_rt.builtins-x86_64.a`. Stage D only. | `CMakeLists.txt:845` |
| `ECO_VERSION_OVERRIDE` (plain `-D`, not declared) | unset | Replaces the `version.txt` + `-dev-<git describe>` string in `eco --version` and in the CPack package names. Docker equivalent: `--build-arg ECO_VERSION`. | `compiler/CMakeLists.txt:82`; `CMakeLists.txt:968,1024,1061` |
| `ECO_GLIBC_RUNTIME_TREE` (plain `-D`, not declared) | unset | Musl bundle: merges a Stage D glibc tree into `lib/eco-runtime/glibc`. If unset, the bundle refuses `.so`/`.node` outputs. | `CMakeLists.txt:622` |
| `LLVM_INSTALL_PREFIX` (plain `-D` or env; `release` sets it) | unset | Search prefix for LLVM libunwind. Linux only; macOS and Windows use the system unwinder or none. | `cmake/LLVMLibunwind.cmake:48-53` |
| Tool/path discovery entries (`find_*`, overridable with `-D`) | auto | `CCACHE_EXECUTABLE`, `NODE_EXECUTABLE`, `PNPM_EXECUTABLE`, `PYTHON3_EXECUTABLE`, `GNU_TIME_EXECUTABLE` (GNU `time`, or `gtime` on macOS), `ECO_NODE_API_INCLUDE_DIR` (vendored node-api headers; if absent, no EcoNodeGlue and no `.node` outputs), `ECO_SYSTEM_LD` (AOT linker baked into EcoBootConfig), `ECO_BUILD_LD_LLD` / `ECO_BUNDLED_LD_LLD` (musl), `ECO_DARWIN_LIBSSL_A` / `ECO_DARWIN_LIBCRYPTO_A` (brew openssl@3), `ECO_LIBZ_A` (`ECO_STATIC`). | `CMakeLists.txt:166`; `compiler/CMakeLists.txt:23-39`; `runtime/src/codegen/CMakeLists.txt:801,953,1073,1079,1231,1234,1404` |
| Internal (`CACHE INTERNAL`, not user knobs) | computed | `ECO_ALLOCATOR_PLATFORM_SRCS[_RELATIVE]` (posix vs win32 VM source), `ECO_ELM_KERNEL_MODS`, `ECO_KERNEL_MODS`, crt/libgcc placeholders on Windows, the compiler-rt builtins path, and the re-published Darwin openssl paths. | `CMakeLists.txt:37-48`; `runtime/src/codegen/CMakeLists.txt:920,924,978,992-998,1030,1157,1246-1248` |
| Third-party forced cache (FORCE) | n/a | Vendored curl (static, OpenSSL on POSIX / schannel on Windows, every protocol except HTTP(S) disabled) applies under `ECO_STATIC OR WIN32`. Vendored libzip (no crypto/bzip2/lzma/zstd) applies under `ECO_STATIC OR APPLE OR WIN32`. Both force `BUILD_SHARED_LIBS=OFF` for the whole tree. | `CMakeLists.txt:323-369`; `eco-kernel/CMakeLists.txt:61-74` |

The standalone TSan harness projects have no options:

- `test/gc-helper-tsan` always builds with `-fsanitize=thread -UNDEBUG`.
- `test/gc-heap-tsan` hard-codes `ECO_HEAP_VALIDATE=1 ENABLE_GC_STATS=1` (`test/gc-heap-tsan/CMakeLists.txt:22`).

Both are configured separately into `build-tsan` / `build-heap-tsan` with `g++`.

### CMake presets

These come from `CMakePresets.json`. Every configure preset uses the Ninja generator, and each has a matching build preset with `jobs: 0`. Options a preset does not set take the defaults listed above.

| Preset | Host | Binary dir | Build type | Compiler / linker | Options set |
|---|---|---|---|---|---|
| `dev` | Linux | `debug/` | Debug | clang/clang++, `-fuse-ld=lld` | `ECO_KERNEL_DEBUG=ON`. Debug also enables `ECO_GC_DEBUG`, `ECO_GC_STATS` and `ECO_ASSERTS_ON` by default. |
| `build` | Linux | `build/` | RelWithDebInfo (`-O2 -g -UNDEBUG`) | clang/clang++, `-fuse-ld=lld` | none. Defaults give asserts ON, GC stats ON, GC debug OFF. |
| `mac-build` | Darwin | `build/` | RelWithDebInfo (`-O2 -g -UNDEBUG`) | AppleClang + ld64 | `CMAKE_PREFIX_PATH=/opt/homebrew/opt/llvm@21` |
| `mac-frontend` | Darwin | `build/` | RelWithDebInfo | default | `ECO_FRONTEND_ONLY=ON` |
| `win-frontend` | Windows | `build/` | RelWithDebInfo | clang-cl | `ECO_FRONTEND_ONLY=ON` |
| `win-build` | Windows | `build/` | RelWithDebInfo (`/O2 /Zi /UNDEBUG`) | clang-cl + lld-link, `/MT` static CRT, `/EHsc`, `/INCREMENTAL:NO` | `CMAKE_PREFIX_PATH=$env{LLVM_DIR}`, `ECO_LLVM_FUNCTION_SECTIONS=ON` (no CMake file reads this variable) |
| `release` | any (no condition) | `build-static/` | Release (`-O2 -DNDEBUG -march=x86-64-v3`) | clang, `-stdlib=libc++`, `-static … -rtlib=compiler-rt -unwindlib=libunwind -fuse-ld=lld` | `ECO_STATIC=ON`, `ECO_STATIC_MUSL=ON`, `ECO_LINK_WITH_BFD=OFF`, `CMAKE_PREFIX_PATH` / `LLVM_INSTALL_PREFIX=/opt/llvm-mlir`. Release also turns GC stats and asserts OFF, and adds `--strip-all` (`compiler/CMakeLists.txt:872`). |

### Environment variables used at configure/build/test time

| Name | Default | Effect | Source |
|---|---|---|---|
| `TEST_FILTER` | unset (run all) | Passed as `--filter` to the test runner by the `check`, `full`, `run-tests`, `stress`, `run-mlir-equivalence` and `run-aot-e2e` targets. | `CMakeLists.txt:1184,1192,1202,1219`; `test/CMakeLists.txt:309,377` |
| `LLVM_INSTALL_PREFIX` | unset | Configure-time search prefix for LLVM libunwind. | `cmake/LLVMLibunwind.cmake:51` |
| `CMAKE_PREFIX_PATH` | unset | Also searched (colon-split) for libunwind. | `cmake/LLVMLibunwind.cmake:64` |
| `LLVM_DIR` | unset (required) | `win-build` expands it into `CMAKE_PREFIX_PATH`. | `CMakePresets.json:96` |
| `DESTDIR` | unset | Honoured by the bundle strip `install(CODE)` step under CPack. | `CMakeLists.txt:651` |
| `PATH` | inherited | `elm-tests` puts `build/toolchain/bin` first so elm-test-rs can find `elm`. elm-test-rs runs with a fixed `--fuzz 1` and reads no env knobs. | `compiler/CMakeLists.txt:179-180` |
| `GUIDA_JS_PATH` (set by the build) | build-tree `guida.js` | Stage 2: tells `bin/index.js` where the Stage 1 compiler is. | `compiler/CMakeLists.txt:294` |
| `NODE_OPTIONS` (set by the build) | `--max-old-space-size=16384` | Set on the Stage 9b `eco → eco-2` command. That command runs a native binary, so the setting has no effect. | `compiler/CMakeLists.txt:984` |
| `ECO_MONO_ENGINE`, `ECO_MONO_LSS` (set by the build) | `solver`, `0` | Set on the Stage 5 command, which runs the compiler on Node: without lambda sets it needs less memory. Other stages use the compiler's defaults. | `compiler/CMakeLists.txt:627` |
| `ECO_TEXT_MLIR` | unset (bytecode) | When set and not `0`, the E2E harness passes `--text-mlir` to the compiler. | `test/TestSuite.hpp:24` |
| `AOT_E2E_JOBS` | runner default | Parallel job count for `aot-e2e-runner`. | `test/aot_e2e_main.cpp:539` |
| `ECO_AOT_EXTRA_FLAGS` | unset | Extra `eco-boot-native` flags injected into every AOT E2E compile. | `test/aot_e2e_main.cpp:392` |
| `MLIR_EQUIV_JOBS` | runner default | Parallel job count for `mlir-equivalence`. | `test/mlir_equivalence_main.cpp:414` |
| `W0_CAPTURE_GOLDENS` | unset | Makes KernelExportsTest print goldens instead of checking them. | `test/kernel/KernelExportsTest.cpp:338` |
| `ECO_TEST_BOX_CENSUS_DIR` | unset | Runs every JIT E2E child with the box census (`ECO_INLINE_ALLOC=0`, `ECO_BOX_CENSUS_OUT=<dir>/<test>.tsv`) and no check: the corpus census (plans/primitive-boxing-elimination.md step 0.7); report with `scripts/box-census.py --by file`. | `test/ElmE2ETestBase.hpp` (`runMlirTestsParallel`) |
| `ECO_TEST_MINOR_THREADS` | unset (-1) | Overrides the minor-GC thread count in allocator unit-test heaps. | `test/allocator/TestHelpers.cpp:20` |
| `ECO_TEST_MARK_THREADS` | unset (1) | Re-runs the incremental-mark tests with N markers. | `test/allocator/IncrementalMarkTest.cpp:67` |
| `ECO_TEST_CONC_MARK` | unset (0) | Overrides `conc_mark` in the parallel-mark tests. | `test/allocator/ParallelMarkTest.cpp:72` |
| `ECO_TEST_CHILD_STDERR` | unset | Keeps stderr from forked test children (by default it goes to /dev/null). | `test/allocator/ParallelMarkTest.cpp:198` |
| `ECO_CONC_SCALE_BENCH` / `_GB` / `_SLEEP_MS` | unset / 1.0 / — | Opt-in concurrent-mark scale benchmark and its parameters. | `test/allocator/ConcurrentMarkTest.cpp:959-962` |
| `ECO_E1_BENCH` | unset | Opt-in large-array placement benchmark (`=1`). Requires `ENABLE_GC_STATS`. | `test/allocator/LargePtrPlacementTest.cpp:600` |
| `PB_DEBUG` | unset | Debug prints in PromoBufferTest. | `test/allocator/PromoBufferTest.cpp:82` |
| `TMPDIR` | `/tmp` | Scratch directory for the `kernel-license-check` script (an ALL target). | `test/scripts/check-kernel-license-manifest.sh:72` |

The allocator tests also save, clear and restore the runtime variables `ECO_GC_CONC_MARK`, `ECO_GC_CONC_MARK_THREADS` and `ECO_GC_HELPER_JITTER_US` (`test/allocator/ConcurrentMarkTest.cpp:83`, `TriggerPacingTest.cpp:282`). Unit-test heaps apply `ECO_GC_*` only at the first `Allocator::initialize`.

### Preprocessor switches in C++

The only `ECO_*` / `ENABLE_*` feature macros in `runtime/`, `elm-kernel/` and `eco-kernel/` are the CMake-driven ones above. Their fallback defaults, used when a file is compiled outside CMake, are:

| Name | Default | Effect | Source |
|---|---|---|---|
| `ECO_GC_DEBUG` | `0` | See the option above (24 conditionals, 8 files). | `runtime/src/allocator/AllocatorCommon.hpp:23` |
| `ECO_HEAP_VALIDATE` | `0` | See the option above (221 conditionals, 43 files). | `runtime/src/allocator/AllocatorCommon.hpp:34`, `P1Census.hpp:33` |
| `ENABLE_GC_STATS` | `0` | See `ECO_GC_STATS` (169 conditionals). The header default is OFF even though the CMake default is ON outside Release. | `runtime/src/allocator/GCStats.hpp:32` |
| `ENABLE_GC_PHASE_TIMERS` | `0` | See `ECO_GC_PHASE_TIMERS`. `#error` if enabled without GC stats. | `runtime/src/allocator/GCStats.hpp:56-60` |
| `ENABLE_P1_CENSUS` | `0` | See `ECO_P1_CENSUS`. | `runtime/src/allocator/P1Census.hpp:30` |
| `P1_CENSUS_COMPILED` | derived | `ENABLE_P1_CENSUS \|\| ECO_HEAP_VALIDATE`. Gates the census code (30 sites). | `runtime/src/allocator/P1Census.hpp:36` |
| `ECO_LOWERING_VALIDATION` | undefined | `#ifndef` ⇒ disables the after-each-pass MLIR verifier; `#if` ⇒ enables the verifier passes. | `runtime/src/codegen/eco-boot.cpp:365`, `EcoNativeDriver.cpp:97`, `Passes/EcoBoxedStoreVerify.cpp:53` |
| `ECO_HEAP_TRACE` | undefined | Compiles `Allocator::heapTraceEnabled()` to read the environment. | `runtime/src/allocator/Allocator.cpp:79` |
| `ECO_KERNEL_DEBUG` | undefined | Defines `ECO_KLOG` as an `fprintf` to stderr (a no-op otherwise). | `elm-kernel/src/KernelDebug.hpp:14`, `runtime/src/platform/HttpService.cpp:9` |
| `NDEBUG` | set by build type / flags | Besides `assert`, root-stack overflow checks run when `!NDEBUG \|\| ECO_HEAP_VALIDATE`. | `runtime/src/allocator/RootSet.hpp:145,166` |
| `RUSAGE_THREAD` | platform (Linux) | Per-thread fault and context-switch counters in the GC phase profile. They read 0 on Darwin. | `runtime/src/allocator/ThreadLocalHeap.cpp:823`, `NurserySpace.cpp:555` |
| `__SANITIZE_THREAD__` | compiler (TSan) | Reserves the heap in TSan's low application range. | `runtime/src/allocator/PlatformVirtualMemory_posix.cpp:39` |
| `MAP_NORESERVE` / `MAP_FIXED_NOREPLACE` / `MADV_POPULATE_WRITE` | platform (fallbacks `0` / skip / `23`) | VM reservation and pre-fault portability shims. | `runtime/src/allocator/PlatformVirtualMemory_posix.cpp:11,32,100` |
| `NOMINMAX`, `WIN32_LEAN_AND_MEAN` | defined on Win32 | Global Windows header hygiene. | `CMakeLists.txt:36` |
| `NAPI_VERSION` | `8` | N-API level for the `.node` addon glue. | `runtime/src/embed/eco_node_addon.cpp:28` |
