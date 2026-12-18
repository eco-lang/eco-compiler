---
status: partial
updated: 2026-12-18
remaining: "run-eco-run-cli-tests not evaluated (needs the bootstrapped native eco: the user's go for `cmake --build build --target bootstrap`); Stage 9b self-compile and `full` (incl. run-eco-run-front-tests inside it) on the user's go; macOS posix_spawn(SETEXEC) hand-over and the Windows launcher and refusal unverified (no Mac or Windows host)"
---

# `eco run` JIT 09: the `eco run` command

Part of the series indexed in `plans/eco-run-jit.md`. It applies the master rulings M1, M5, M6,
M7, M9, M10, M25 (Windows; replaces M11; reversed by M31 U2), M29 (order), M30 (the index is
authoritative), M31 U2 (`eco run` enabled on Windows), M33 (the lazy engine), M34 and M35. In the
order of M34 (01, 02, 03, 04, 05, 06, 07, 08, 09, 10, 11, 12, 13, 14, 15) it lands after 07 and
08, and before 10.

**Reconciliation (2026-12-15, after 05's revision and 06).** Nothing changes in what `eco run`
passes: only `-O<n>` about lowering, no `--jit-threads`, `--eager` or 06's `--speculate`; 06's
`ECO_RUN_SPECULATE`, 05's `ECO_JIT_EAGER` and `ECO_JIT_UNIT_MAX_OPS` reach `eco-run` through the
inherited environment (06: "09: none"). The names of 07 and 05 cited here are their final ones;
`runJit` and `eco_native_run_jit` are checked against 05's `EcoRunner::Options` (section "The
level and 05's options"). The NativeDriver `tuple3` mask finding stays a code bug for the user,
outside the series (M35q).

**Changes in the lazy rewrite (2026-12-15).** `eco-run` now runs on 05's lazy engine (M32, M33):
units are lowered on first call on `--jit-threads` compile threads, and `eco-run` has no
`--split` or `--parallel-opt` any more (contract 3.8). So `eco run` passes `-O<n>` and nothing
else about lowering: no `--split`, no `--parallel-opt`, no `--jit-threads` (`eco-run`'s automatic
count applies), no `--eager`. The settings `--split-codegen` and `--parallel-opt` (flags,
`ECO_SPLIT_CODEGEN`, `ECO_PARALLEL_OPT`, `eco-config.json`) are still accepted by `eco run`,
because they are shared with `eco make`, and are ignored: they describe the partitioning of
ahead-of-time code generation, which the lazy engine does not have. The `--split-codegen` upper
bound of the eager draft existed only to keep `eco-run --split` in range and is dropped, so `eco
make` is unchanged. The kernel and C ABI of `runJit` lose the two integers. Separately, the
JavaScript twin of `runSupported` now succeeds on every platform: since M31 U2 `eco run` is enabled
on Windows by default, and Stage 1's `runJit` twin is a failing stub anyway, so a refusal there
tested nothing (the conflict reported in the eager round).

## Goal

When this plan is done, the native `eco` has a `run` command:

```
eco run src/Main.elm [flags] [-- program-arg ...]
```

`eco` builds the program as `eco make` builds a native executable, in dev mode by default and in
optimized mode with `--optimize`. It writes the program's MLIR as bytecode to a per-run hand-off
file `<stuff>/build/eco-run-<Root>-<pid>.mlir` (M5), prints nothing on standard output, and then
replaces itself with `eco-run` (`execv` on Linux; `posix_spawn` with `POSIX_SPAWN_SETEXEC` on
macOS). From then on the process is the guest's: its standard streams, its signals and its exit
status. On Windows `eco run` is enabled by default (M31 U2): the CMake option `ECO_RUN_WINDOWS`,
which this plan defines, defaults to ON and compiles a spawn, wait and exit launcher that builds the
program and runs `eco-run.exe` (unverified, `windows-low-priority`). With the option OFF, `eco run`
prints `eco run is not supported on Windows yet` on stderr and exits 1 before building. Known
defect (M31 U2): the Windows JIT registers no unwind data for loaded code, so a GC stack walk sees
only the innermost JIT frame and can miss roots in deeper frames; a program run with `eco run` on
Windows can therefore corrupt its heap under collection until that is fixed.

The plan delivers:

- the Elm side: the argument split at the first `--`, the `run` command and its help, the output
  `Make.Run`, the quiet reporting style with its one download line (M10), two new `Exit.Make`
  errors;
- the kernel entries `Eco.NativeDriver.runJit`, `Eco.NativeDriver.processId` and
  `Eco.NativeDriver.runSupported` (Elm, JavaScript twins, C++ kernels);
- the CMake option `ECO_RUN_WINDOWS` (default ON, M31 U2) and the Windows refusal when it is OFF;
- the C ABI `eco_native_run_jit` and the header-only launcher it calls, which finds `eco-run`
  (index 3.4), builds its command line (index 3.2, M9), removes stale hand-off files (M5) and
  replaces the process;
- elm-tests, C++ unit tests (including an exec test in a spawned child of the `test` binary, so
  `full` covers the exec path), a Stage 1 command-line test that also runs `eco-run` on the
  written MLIR, and a native command-line test that runs the bootstrapped `eco`.

Non-goals: `eco-run` itself (07); the symbol table (03); the parity gate (10); what the object
cache does with `--cache-dir`/`--no-cache` (13); the bundle install rule for `eco-run`, the Windows
gap list and the user documentation (15); fixing the Windows GC walk over JIT frames (outside the
series, M31 U2). The Windows launcher is compiled only with `ECO_RUN_WINDOWS=ON` (the default) and
is not verified (`windows-low-priority`).

## Depends on / provides

**Uses, from sub-plan 07** (`plans/eco-run-jit-07-host-binary.md`, landed before this plan, on
05's lazy engine with 06's speculation; cited by section, as reconciled on 2026-12-15):

- The CMake target `eco-run`, in ALL, output `$<TARGET_FILE:eco-run>` =
  `build/runtime/src/codegen/eco-run` (07 "Provides to later sub-plans"), defined by
  `runtime/src/jit/EcoRun.cmake`, included at the end of the MLIR half of
  `runtime/src/codegen/CMakeLists.txt` (07 "CMake", step 3). That directory is added before
  `compiler/` (top-level `CMakeLists.txt:671`, `:691`), so `if(TARGET eco-run)` in
  `compiler/CMakeLists.txt` and later in the top-level file sees it. 07 builds `eco-run` in every
  configuration that builds the MLIR half, static musl included (07 "Goal"), and does not gate it
  on Windows (07 "Goal", non-goals; unverified there). The Windows switch is this plan's (M30).
- Its command-line rules (07 "Command line"): options only as `--name=value` or `-O0`..`-O3`;
  the first non-dash argument is the MLIR path; `--` ends options; every later argument is the
  guest's; the last occurrence of an option wins. `-O0`..`-O3` is the level of every unit
  (default 2; default 0 and `--optimize` since 2026-12-18, see "eco-run's default level" below). `--jit-threads=<n>` (0..256, 0 automatic), `--eager` and `--speculate=off|plan|refs`
  (06's, added by 07) exist and this plan passes none of them; `--split` and `--parallel-opt`
  are removed (3.8; unknown options, 125, 07 case `removed-options`) and this plan never passes
  them. `--program-name` non-empty. `--cache-dir=<dir>` and `--no-cache` are accepted and
  ignored until 13 (M9; 07 test `cache-switches-accepted`). `--delete-input` deletes the file
  right after it has been read into memory, before lowering (M5; 07 "The MLIR input and its
  lifetime", test `delete-input-after-read`). 07 states that these rules match the argv this
  plan builds (07 "Requirements this plan places on later sub-plans", row 09).
- The environment `eco-run` reads (07 "Command line"; 05; 06): `ECO_JIT_EAGER=1` (as `--eager`),
  `ECO_RUN_SPECULATE=off|plan|refs` (any other value: 125 before the guest starts),
  `ECO_JIT_UNIT_MAX_OPS` (05's unit cap), `ECO_RUN_REPORT_LOWERING=1`. `eco run` sets none of
  them and passes the environment through (below, "Environment").
- Exit status 125 and a message starting `eco-run: ` for its own failures, before or after the
  guest's `main` (index 3.3; 07 "Exit status", SYS_009). 125 can also be the guest's own status;
  `eco run` needs no ready file to tell them apart (it does not report the status, it is the
  guest's process).

**Uses, from sub-plan 02** (`plans/eco-run-jit-02-program-start.md`): the guest sees
`[program-name, guest-arg ...]` as its argv (`eco_set_guest_argv`, 02 'Goal' and 'Final API'), and
`eco::initProgramProcess()` ignores SIGPIPE again first thing in `eco-run`'s `main` (02 'Goal'; D3
item 2; M7). This plan resets SIGPIPE to the default before the exec, so the ignore the guest runs
with is the one 02 sets, exactly as in a native executable. After 02 the `eco` compiler itself
gets its SIGPIPE ignore and unbuffered stdio from `initProgramProcess()` (02 D3 items 1 and 2), not from the
`eco_entry.cpp` lines cited under "Current state", which 02 moves into `ProgramStart.cpp`.

**Uses, from sub-plan 03** (`plans/eco-run-jit-03-symbol-table.md`): every kernel a native
executable can link is in `eco-run`, through the generated table. 03 requires of this plan
(03 "Requirements this plan places on other sub-plans", item 09; and its weak-shadow rule 3):
because the table pulls `EcoKernel_NativeDriver` into `ecoc`, `test`
and `stress-test`, whose `eco_native_*` references are satisfied only by
`runtime/src/codegen/eco_native_stub.cpp`, that file gains a weak `eco_native_run_jit` returning
-1. Step 4.2 adds it, in the form of the two existing stand-ins (returns -1 without reading its
arguments), one step before step 5 makes the kernel call `eco_native_run_jit`, so no JIT host
fails to link at any point.

**Later sub-plans that change this plan's code** (M29: they are steps of those plans; nothing
here forbids them):

- **10** passes `--program-name` explicitly in its harness (M6) and does not use `eco run`.
- **13** (`plans/eco-run-jit-13-warm-start-cache.md`, step 8, "front-end name reservation and
  09's script"): adds `Make.jitCacheFolder = "jit-cache"`, refuses it as a `--builddir`, replaces this plan's literal
  `"/jit-cache"` in `handleRunOutput` with it, adds `export ECO_RUN_CACHE=0` after the
  `set -eu` line of `test/scripts/check-eco-run-cli.sh`, and adds a `cache-warm` case. It may
  change any cache-related expectation of the tests below. This plan already passes
  `--cache-dir=<stuffWithBuildDir root modeBuildDir>/jit-cache` or `--no-cache` (M9), so 13 adds no
  argument on the `eco` side. `ECO_RUN_CACHE=0` is read by `eco-run` only; `eco` passes the
  environment through.
- **15** installs `eco-run` beside `eco` in the bundles (`bin/eco-run`), the second place of index
  3.4; documents the Windows gap list; checks the `eco run --help` text against its user page. It
  uses this plan's `ECO_RUN_WINDOWS` option and refusal as defined here (M30) and adds no Windows
  gate of its own.

**Provides:**

| interface | where | signature / form |
|---|---|---|
| CLI command | `compiler/src/Terminal/Main.elm` | `eco run <elm-file> [flags] [-- program-arg ...]` |
| argument split | `compiler/src/Terminal/Terminal.elm` | `splitAtSeparator : List String -> ( List String, List String )`, `wantsHelp : List String -> Bool` |
| error with a note | `compiler/src/Terminal/Terminal/Error.elm` | `exitWithErrorNote : Error -> List String -> Task Never a` |
| run flags and parser | `compiler/src/Terminal/Run.elm` (new) | `flags : Internal.Flags`, `parse : List String -> Result Internal.Error ( FilePath, Make.Flags )`, `errorNote : Internal.Error -> List String` |
| output | `compiler/src/Terminal/Make.elm` | `Output` gains `Run (List String)`; `Output(..)` is exposed |
| reporting style | `compiler/src/Builder/Reporting.elm` | `quiet : Task Never Style` (constructor `Quiet (MVar Bool)`) |
| registry policy | `compiler/src/Builder/Deps/Registry.elm` | `RegistryPolicy` gains `NormalQuiet` |
| errors | `compiler/src/Builder/Reporting/Exit.elm` | `MakeRunNoMain ModuleName.Raw`, `MakeCannotRun FilePath String` |
| kernel entries | `eco-kernel/src/Eco/NativeDriver.elm` | `runJit : Settings -> Launch -> Task String Never`, `type alias Launch`, `type Cache = CacheIn String \| NoCache`, `processId : Task Never Int`, `runSupported : Task String ()` |
| kernel exports | `eco-kernel/src/eco-kernel/KernelExports.h` | `HPtr Eco_Kernel_NativeDriver_runJit(int64_t optLevel, HPtr mlirPath, HPtr programName, HPtr cacheDir, HPtr guestArgs)`, `HPtr Eco_Kernel_NativeDriver_processId()`, `HPtr Eco_Kernel_NativeDriver_runSupported()` |
| C ABI | `runtime/src/codegen/EcoNativeAPI.h` | `int eco_native_run_jit(const char *mlirPath, const char *programName, const char *cacheDir, int optLevel, const char *const *guestArgs, size_t guestArgCount, char *errBuf, size_t errBufLen)` |
| launcher library | `runtime/src/platform/EcoRunLaunch.hpp` (new, header-only) | `eco::platform::locateEcoRun`, `ecoRunArgv`, `staleHandOffFiles`, `replaceProcess`, `runUnsupportedReason`, `runUnsupportedHere`, `kRunUnsupportedOnWindows` |
| C ABI body | `runtime/src/codegen/EcoRunLaunch.cpp` (new, in `EcoNativeDriverStatic`) | defines `eco_native_run_jit` |
| weak stand-in | `runtime/src/codegen/eco_native_stub.cpp` | weak `eco_native_run_jit` returning -1 (03's requirement) |
| build-tree paths | generated `eco/EcoBootConfig.h` | `inline const char *ecoRunBuildPath`, `inline const char *ecoBuildTreeRoot` |
| environment variable | read by `eco` | `ECO_RUN`: the path of the `eco-run` to start |
| CMake option | top-level `CMakeLists.txt` | `ECO_RUN_WINDOWS` (default ON, M31 U2; compile definition `ECO_RUN_WINDOWS=1` when ON): enables `eco run` on Windows |
| refusal message | `EcoRunLaunch.hpp` | `eco run is not supported on Windows yet` (stderr, exit 1, before building; Windows with `ECO_RUN_WINDOWS=OFF` only) |
| CMake targets | top-level `CMakeLists.txt`; `compiler/CMakeLists.txt` | `run-eco-run-front-tests` (Stage 1 + `eco-run`, in `full`); `run-eco-run-cli-tests` (native `eco`, run by `bootstrap`) |
| invariant | `design_docs/invariants.csv` | `SYS_010;...;ExecHandOver` (M1) |

## Current state (verified 2026-12-14; citations re-checked 2026-12-15)

### The command line

- `Terminal.Main.app` registers the commands, with a disabled slot before `init` and after `diff`
  (`compiler/src/Terminal/Main.elm:67-79`). `make` is `Terminal.Uncommon` and parses its flags
  with a `Chomp` chain whose order must match the record constructor by hand
  (`Main.elm:298-336`, constructor at `:311`). The setting flags come from
  `Make.addSettingFlags` and `Make.settingsChomper` (`Main.elm:296`, `:327`).
- `Terminal.Terminal.app` finds the command and shows its help **if `--help` is anywhere among the
  remaining arguments** (`compiler/src/Terminal/Terminal.elm:97-112`, test at `:103`). So
  `eco run Main.elm -- --help` would show eco's help today.
- A literal `--` has no meaning to the chomper: `checkForUnknownFlags` reports every leftover chunk
  that starts with `-` as `FlagUnknown` (`compiler/src/Terminal/Terminal/Chomp.elm:713-737`).
  Flag chompers search the whole chunk list (`findFlag`, `Chomp.elm:645-647`), so a guest's
  `--optimize` would be taken as eco's unless the guest arguments are removed before chomping.
- `Chomp.expandShortFlags` rewrites `-O2`, `-O=2` and `-O 2` to `--opt-level=2`
  (`Chomp.elm:122-170`; aliases `Make.shortFlags`, `compiler/src/Terminal/Make.elm:1235-1237`).
- `FlagError` and `ArgError` have fixed renderings with no room for a command-specific hint
  (`Terminal/Terminal/Internal.elm:222-269`; `Error.exitWithError`, `Error.elm:415-436`; the module
  exposes `exitWithError, exitWithHelp, exitWithOverview, exitWithUnknown`, `Error.elm:1`).
- Only `init` is `Common`, so the overview lists only `init` with a summary
  (`Terminal/Terminal/Error.elm:279-345`).
- Elm sources of the compiler are globbed at configure time **without** `CONFIGURE_DEPENDS`
  (`compiler/CMakeLists.txt:151-153`), and guida depends on that list (`:209-212`). A new file under
  `compiler/src` is not a build input until `cmake --preset build` runs again. Test sources and
  package sources are globbed with `CONFIGURE_DEPENDS` (`:191-192`).

### `eco make`

- `Make.FlagsData` (`Make.elm:133-150`) and `Output = JS | Html | MLIR | ELF | DevNull`
  (`Make.elm:170-175`, exposed without constructors at `:3`).
- `Make.run` initialises front-end stats, picks the style, runs the build, then prints the stats
  to stderr (`Make.elm:196-205`; `FEStats.prettyPrint`, `compiler/src/Builder/Eco/FEStats.elm:473-481`).
- The build runs inside `BW.withScope` (`Make.elm:311`), which returns only after every
  background cache write has finished (`compiler/src/Builder/BackgroundWriter.elm:10-17`,
  `:56-58`). Replacing the process inside that scope would lose or truncate cache files.
- `Stuff.withRootLockBuildDir` takes no lock: `Utils.lockWithFileLock` runs its work directly
  (`compiler/src/Utils/Main.elm:928-941`). Two builds in one build dir are not excluded.
- Modes: `getMode` (`Make.elm:686-699`), `settingsMode` (`:732-743`), `modeDefaults`
  (`:749-756`), `modeBuildDir` (`:765-775`), `debugPolicy` (`:788-799`), `shouldUseTypedOpt` true
  for `MLIR` and `ELF` (`:370-380`), `optimizeAndDebugConflict` (`:719-726`).
- `loadDetailsAndBuild` loads the configuration first (`EcoConfigLoader.load`, `Make.elm:337`),
  so a bad setting fails before any module is built. The registry policy is chosen in `runHelp`
  (`Make.elm:294-300`) and threaded to `Details.load`.
- `handleElfOutput` (`Make.elm:560-649`): refuses roots without `main` with
  `MakeNonMainFilesIntoJavaScript`; writes `<stuff>/build/eco-<target file name>.mlir`
  (`:580-587`) with `Generate.writeMonoMlirStreamingBytecode` (`:605-615`); runs
  `GcPoints.preLink` (`:630`); calls `Eco.NativeDriver.lowerAndLink` (`:635`); removes the MLIR only
  on success; prints the generated-files diagram (`:645`).
- `nativeSettings` (`Make.elm:529-543`): `optLevel`, `splitCodegen`, `parallelOpt` as 0/1/2.
  `Config.defaultNative` is `-O2`, split 0, Cgu (`compiler/src/Compiler/Config.elm:633-638`);
  `Config.devDefaults` sets `optLevel = 0` (`Config.elm:799`). The file, the `ECO_*` variables and
  the flags override them (`compiler/src/Builder/Eco/Config.elm:163-193`).
- **`--split-codegen` has no upper bound**: the setting is `intSetting ... 0 Nothing`
  (`Builder/Eco/Config.elm:187`, `intSetting` at `:483-509`), and values from the file are only
  raised to 0 (`Config.clampNative`, `Compiler/Config.elm:1205-1225`; its warnings go to stderr,
  `Builder/Eco/Config.elm:591-602`).
- Output of `eco make` in the terminal style: progress on **stdout** ("Compiling ...",
  `Reporting.elm:696`; `putStrFlush` at `:919-923`), dependency progress on stdout (`:456-459`,
  "Starting downloads..." at `:526`, download lines via `Help.toStdout` at `:550-560`), the
  generated-files diagram on stdout (`reportGenerate`, `:810-834`). `Registry.post` prints
  `Registry: POST <url> completed in <n>ms` on stdout after every registry POST
  (`compiler/src/Builder/Deps/Registry.elm:419`, doc at `:384-387`). A POST happens when
  `registry.dat` is missing or older than 30 minutes (`Registry.elm:105-124`, `:256-260`).
- `Style = Silent | Json | Terminal (MVar ())` (`Reporting.elm:95-98`), made by `terminal`
  (`:118-120`). Its four `case` sites: `exitWithError` (`:185-195`), `trackDetails` (`:373-384`),
  `trackBuild` (`:658-669`), `reportGenerate` (`:810-821`). `reportErrorAndExit` writes a report
  to stderr in terminal layout and exits 1 (`:152-155`). `DMsg` (`:486-510`): the first
  `DRequested` is the first package download.
- Errors: `Exit.Make` (`compiler/src/Builder/Reporting/Exit.elm:2050-2065`), `makeToReport`
  (`:2069`). The "NO MAIN" reports talk about HTML and JavaScript (`:2219-2307`).
  `API/Main.elm:144-153` matches one constructor and has a catch-all.

### The kernel entry today

- `Eco.NativeDriver.lowerAndLink : Settings -> String -> String -> String -> Task String ()`
  calls `Eco.Kernel.NativeDriver.lowerAndLink` with the three Ints first
  (`eco-kernel/src/Eco/NativeDriver.elm:73-81`). Its JavaScript twin fails the Task
  (`eco-kernel/src/Eco/Kernel/NativeDriver.js:13-18`).
- The C++ kernel copies its arguments into a Task binding (`NativeDriver.cpp:105-122`: strings
  rooted with `Elm::StackRootGuard`, `alloc::tuple3(unboxedInt x3, 0x7)`, `alloc::tuple3(boxed x3,
  0)`, `alloc::tuple2`); the body converts them and calls `eco_native_lower_and_link` (`:35-69`).
  The export runs under `ECO_KERNEL_GUARD` (`NativeDriverExports.cpp:9-18`).
- **Finding (2026-12-15, not fixed by this plan):** `alloc::tuple3`'s mask holds 2-bit slot kinds
  per field (`runtime/src/allocator/HeapHelpers.hpp:1296-1310`; `tupleFieldKind`,
  `runtime/src/allocator/Heap.hpp:260-263`; kind 1 is an unboxed Int). `lowerAndLink`'s `0x7`
  (`NativeDriver.cpp:112-114`) therefore says field a kind 3, field b kind 1 and field c kind 0
  (boxed), so `parallelOpt`'s raw value is passed to the allocator as a root and recorded as a
  boxed slot. Three unboxed Ints are `0x15`. This plan's `runJit` does not copy the pattern
  (step 5 uses `0x10`). The `lowerAndLink` case is a code bug for the user, outside the series
  (M35q): no plan of the series fixes it, and by the project's rule it is exposed by a failing
  test before it is fixed.
- A zero-argument Task kernel: `Eco.Kernel.GC.minorGC` (`eco-kernel/src/Eco/GC.elm:79`;
  `GC.cpp:61-71` `makeBinding<minorBody>(Elm::alloc::unit())`; export `GCExports.cpp:9-10`; JS
  `Eco/Kernel/GC.js:46-48`). `succeedInt` exists (`TaskBinding.hpp:57`).
- `listToStringVector` reads an Elm `List String` without allocating (`KernelHelpers.hpp:243-253`).
- `EcoNativeAPI.h` declares the C ABI (`runtime/src/codegen/EcoNativeAPI.h:45-55`);
  `eco_native_stub.cpp` defines weak stand-ins returning -1 (`:20-33`), compiled into
  `EcoEntryStatic` and `EcoEmbedStatic` (`runtime/src/codegen/CMakeLists.txt:705-723`).
  `EcoNativeDriverStatic` holds the strong definitions (`:797-804`).
- Kernel tables: `Visibility.elm:320` `( "GC", [ "majorGC", "minorGC" ] )`, `:335-336`
  `( "NativeDriver", [ "lowerAndLink" ] )`; `design_docs/elm_kernel_functions.csv:12-13`;
  `compiler/src/Compiler/Monomorphize/Solver/KernelSetFacts.elm:1178-1187`. A kernel with no `KernelSetFacts` row is poisoned, which is
  always sound (`KernelSetFacts.elm:23-45`).

### Which binaries have a working driver

- `eco` (Stage 9) and `eco-quick` link `EcoNativeDriverStatic` whole (`compiler/CMakeLists.txt:1073-1075`
  Linux, `:949-951` macOS, `:1006-1009` Windows); targets at `:1093-1097` and `:1159-1163`,
  both `EXCLUDE_FROM_ALL`.
- Stage 1 `guida.js` and Stages 2-3 `eco-boot*.js` use the JavaScript twins; the Stage 6, 7b and
  8b ELFs and every program `eco` builds get the weak stubs (`compiler/CMakeLists.txt:1188-1196`).
  The first binary with a working `runJit` is Stage 9 `eco` (or `eco-quick`).
- Stage 1 stubs every kernel reference of the eco packages automatically
  (`compiler/scripts/make-stage1-kernels.js:1-28`), so a new kernel needs only its JavaScript twin,
  and guida stays buildable with stock `elm make`.

### Finding files next to `eco`

- `eco::platform::currentExecutablePath` / `currentExecutableDir`
  (`runtime/src/platform/PlatformPaths.hpp:54-105`, header-only; symlinks resolved).
- `eco::config::resolveFile` looks in `lib/eco-runtime`, not beside `eco`
  (`runtime/src/codegen/EcoBootConfig.cpp:70-94`). The generated `eco/EcoBootConfig.h`
  (`runtime/src/codegen/CMakeLists.txt:853`, `:1219-1260`, `:1549-1552`) bakes build-tree paths
  into every configuration, release ones included.

### Process state at the moment of the exec

- `eco_entry.cpp` makes stdout and stderr unbuffered (`:341-342`), ignores `SIGPIPE`
  (`:319-326`, `:344`), installs GC-statistics handlers for SIGABRT, SIGSEGV, SIGBUS, SIGFPE,
  SIGILL, SIGINT, SIGTERM, SIGQUIT when `ENABLE_GC_STATS` (`:284-312`; caught handlers are reset to
  default by exec), and runs the program on a 64 MiB thread (`:375-386`). On Windows it ends with
  `eco_terminate_process` because `ExitProcess` can hang on detached service threads (`:386-397`;
  `runtime/src/allocator/RuntimeExports.h:772`).
- `System.IO.write` completes when the bytes are on the descriptor (`compiler/src/System/IO.elm:250-253`);
  `IO.flush` does nothing (`:302-304`).
- Descriptors are close-on-exec: `FileSystemOps.cpp:16`, `Core/IoReactor.cpp:325` (epoll), `:327`
  (eventfd), `:411-414` (kqueue + `FD_CLOEXEC`), `Core/FdChannel.cpp:628` (pipes),
  `FileSystem/WatchService.cpp:167` (inotify), `Stream/Stream.cpp:1187` (`F_DUPFD_CLOEXEC`),
  `Core/SocketUtil.cpp:104-131`, `runtime/src/platform/Spawn.cpp:476` (all under
  `system-kernel/src/eco-system/` except the last). Two exceptions, both diagnostic logs of the
  runtime: `ECO_GC_EVENT_LOG` is opened with `fopen(path, "w")` (`runtime/src/allocator/GCStats.cpp:2487`)
  and `ECO_LARGE_PTR_TRACE` with `open` without `O_CLOEXEC`
  (`runtime/src/allocator/ThreadLocalHeap.cpp:221`). macOS: third-party fds are not reliably
  close-on-exec, which is why `spawnChild` sets `POSIX_SPAWN_CLOEXEC_DEFAULT` there
  (`Spawn.cpp:652-655`).
- Descriptors 0-2 are never made non-blocking (`Core/FdChannel.cpp:917-922`), and a stream reads only
  when a read is pending (`:817`), so `eco` does not consume the guest's stdin.
- No runtime or compiler code changes the environment, working directory or resource limits.
- Signals: besides SIGPIPE, `eco` changes no disposition to `SIG_IGN`; the only mask change is
  inside `SignalService`'s handler (`Core/SignalService.cpp:328-340`). `execv` keeps ignored
  dispositions and the calling thread's mask (spike below). A non-interactive shell starts `&`
  jobs with SIGINT and SIGQUIT ignored (POSIX; reproduced by the reviewer), and that, too, passes
  through `eco` to the guest, as it does to a native executable.
- `atexit` handlers (`eco_entry.cpp:228-290`, `NurserySpace.cpp:2328`, `P1Census.cpp:371`,
  `RuntimeExports.cpp:1434`, `:1552`, and the `ECO_GC_EVENT_LOG` flush at `GCStats.cpp:2488`) do
  not run on exec: `eco`'s own statistics, censuses and event-log tail are not written.
- On Windows the one way to start a process is `Elm::platform::spawnChild` (SYS_007;
  `Spawn.hpp:136-150`). `SpawnSpec::killTreeOnRelease` puts the child in a kill-on-close Job.
  `SetConsoleCtrlHandler(nullptr, TRUE)` is inherited by children; a handler routine is not.

### Tests today

- Terminal elm-tests in `compiler/tests/Terminal/`, run by `cmake --build build --target elm-tests`
  (`compiler/CMakeLists.txt:351-363`).
- `test/scripts/compiler-io.test.js` (target `run-compiler-io-tests`, `compiler/CMakeLists.txt:333-341`,
  in `full`).
- No test runs the native `eco` except Stage 9b (`compiler/CMakeLists.txt:1197-1214`).
- The `test` binary links `EcoRunner` and the weak stubs, not `EcoNativeDriverStatic`
  (`test/CMakeLists.txt:266-325`). It spawns copies of itself as `<self> --isolated-child <result>
  <kind> <args>`, dispatched by `runIsolatedChild` (`test/main.cpp:813-845`, `:873-879`), which
  ends with `std::_Exit`. Plain suites register at `test/main.cpp:1343-1344`, `:1590`.

### Spike: `execv` from a non-main thread (Linux, 2026-12-14; reproduced by the reviewer)

`/tmp/claude-1000/s/431616078055/scratchpad/jit-series/05/spike/exec_from_thread.cpp`: a process
with a helper thread and a 64 MiB thread, `SIGPIPE` ignored and `SIGUSR1` blocked on the big
thread, calls `execv("/usr/bin/grep", ... "/proc/self/status")` from the big thread.

| | without reset | with `pthread_sigmask(SIG_SETMASK, empty)` and `SIGPIPE` to `SIG_DFL` |
|---|---|---|
| pid after exec | same | same |
| threads after exec | 1 | 1 |
| `SigBlk` | `0x200` (SIGUSR1 kept) | `0` |
| `SigIgn` | `0x1000` (SIGPIPE kept) | `0` |

Output flushed before the exec arrived. On Linux the exec from the mutator thread works, keeps the
pid, ends the other threads, and needs the explicit reset.

## Design

### Process flow of `eco run`

1. `Terminal.Terminal.app` sees `run`. The `--help` test looks only before the first `--`.
2. `Terminal.Run.parse` splits the arguments at the first `--`. Everything after it is the guest's,
   untouched. The part before it is short-flag-expanded and chomped: exactly one `.elm` path and
   the run flags. A bad command line is reported with a hint about `--` where it helps.
3. `Eco.NativeDriver.runSupported` (M25, M31 U2): on Windows, if `eco` was built with
   `ECO_RUN_WINDOWS=OFF` (the default is ON), it fails with
   `eco run is not supported on Windows yet`, which `Main` writes to stderr before exiting 1. Nothing has been read or built at that point.
4. `Make.run [path] flags` with `output = Just (Run guestArgs)`: `eco make`'s build with the quiet
   style, the typed path, dev or optimized mode as for native output, and the registry policy
   `NormalQuiet`. A bad setting (for example `--opt-level=9`) fails at configuration load,
   before any module is built.
5. `handleRunOutput` checks that the root defines `main`, asks `Eco.NativeDriver.processId`,
   writes `<stuff>/build/eco-run-<Root>-<pid>.mlir` (bytecode), and returns a `Launch` record.
6. The `Launch` travels back out through `BW.withScope` (which waits for the cache writes) and
   `attemptWithStyle`. `Make.run` prints `--stats` to stderr, then calls `Eco.NativeDriver.runJit`.
7. The kernel body copies its arguments out of the heap and calls `eco_native_run_jit`, which finds
   `eco-run`, builds its argv, removes stale hand-off files of the same root, and calls
   `replaceProcess`. On success it never returns.
8. If it returns, the Task fails with a message; `Make.run` reports `CANNOT RUN` with the path of
   the kept MLIR file and exits 1.

Any failure before step 7 is an ordinary `eco` error with status 1, and no `eco-run` exists
(index 3.3).

### Why the exec happens at the end of `Make.run`

The exec must come after the background cache writes (`BW.withScope` waits for them,
`BackgroundWriter.elm:56-58`) and the `--stats` report. So the build returns `Maybe Launch` instead
of `()` through `runWithStyle`, `runWithRoot`, `runHelp`, `runHelpWithScope`,
`loadDetailsAndBuild`, `buildWithDetails` and `handleArtifacts`. Every wrapper is polymorphic in
the result and nothing outside `Make.elm` calls them (checked by the reviewer).

### Process model (decided by D1)

| option | why not |
|---|---|
| PR 33: `eco` re-executes itself with `--jit-exec`, waits, reads a status file | D1 chose a separate `eco-run`; a waiting parent doubles signal handling and needs the status file |
| spawn and wait on POSIX too | the parent stays alive: Ctrl-C reaches both, `$!` names the wrong process, a killed `eco` orphans the guest |
| exec in place (chosen, POSIX) | one process from the user's view; the exit status is the guest's; start-up failures of `eco-run` are its status 125 |

### The quiet style and the registry line (M10)

New constructor `Quiet (MVar Bool)` of `Builder.Reporting.Style`, made by `quiet : Task Never Style`
(the `MVar` holds "the download line was printed"):

| site | `Quiet` does |
|---|---|
| `exitWithError` | `reportErrorAndExit`: the report on stderr, terminal layout, exit 1 |
| `trackDetails` | a key that ignores every message except the first `DRequested`, on which it writes `eco: downloading packages...\n` to stderr once (guarded by the `MVar`) |
| `trackBuild` | discards every message |
| `reportGenerate` | nothing |

`Make.getStyle` gives `quiet` for `Run` output; `eco run` has no `--report` flag.

The `Registry:` timing line stays on stdout for every other command (`eco make` unchanged, M10).
Under `eco run` it is not printed: `RegistryPolicy` gains `NormalQuiet`, which behaves as `Normal`
and makes `post` skip the line. `Make.runHelp` chooses `NormalQuiet` for `Run` output (`eco run`
has no `--refresh-registry`). `Registry.fetch` gains the policy argument so that `post` can read
it; its one external caller, `Solver.fetchNewRegistry` (`Builder/Deps/Solver.elm:941-943`), gains
the policy that its caller `loadRegistry` already has (`:925`, `:931`). Other
callers of `Normal` (Install, Uninstall, Bump, Diff, API) are unchanged.

So `eco run` writes nothing of its own to stdout, and to stderr only compile errors, `CANNOT RUN`,
the one download line, `--stats` output, configuration warnings, and Elm `Debug.log` output of the
compiler (none).

### Arguments and flags

`eco run` takes exactly one `.elm` file (`Chomp.chompExactly` around one `Chomp.chompArg`).

| flag | meaning | as in `make` |
|---|---|---|
| `--debug` | with `--optimize`, allow `Debug` | yes |
| `--optimize` | optimized mode | yes |
| `--builddir=<name>` | build dir under `eco-stuff/<version>/` | yes |
| `--local-package=<pkg=path>` | repeatable | yes |
| `--config=<file>` | eco-config.json path | yes |
| `--stats` | front-end stats on stderr, before the program starts | yes |
| `--no-cache` | write no front-end caches; also pass `--no-cache` to `eco-run` instead of `--cache-dir` (M9) | extended |
| setting flags (`Make.addSettingFlags`), `-O` | `--opt-level`, `--split-codegen`, `--parallel-opt`, ...; under `eco run` only `--opt-level` reaches `eco-run`, `--split-codegen` and `--parallel-opt` are accepted and ignored (below) | yes |

Not accepted, so `checkForUnknownFlags` refuses them: `--output`, `--report`, `--docs`,
`--sourcemaps`, `--Xpackage-errors`, `--kernel-package`, `--text-mlir`, `--refresh-registry`.

A flag eco does not know, or a second positional argument, is most likely a program argument
given without `--`. `Run.errorNote` returns, for `BadFlag (FlagUnknown _ _)` and for a `BadArgs`
list containing `ArgExtras`, the note "Arguments for the program go after --, for example:
eco run src/Main.elm -- --verbose input.txt"; `Main.run` reports such errors with
`Error.exitWithErrorNote`.

### Modes and settings

`shouldUseTypedOpt` is true for `Run`, so the mode machinery treats `run` as native output.

| flags | mode | defaults | build dir | `Debug` | `-O` passed |
|---|---|---|---|---|---|
| none | dev | `Config.devDefaults` | `eco-stuff/<v>/dev` | allowed | 0 |
| `--debug` | dev | `Config.devDefaults` | `eco-stuff/<v>/dev` | allowed | 0 |
| `--optimize` | optimized | `Config.default` | `eco-stuff/<v>` | refused (`DEBUG REMNANTS`) | 2 |
| `--optimize --debug` | optimized | `Config.default` | `eco-stuff/<v>` | allowed | 2 |

`eco-config.json`, `ECO_OPT_LEVEL`/`ECO_SPLIT_CODEGEN`/`ECO_PARALLEL_OPT` and the setting flags
override either mode's defaults, as for `make`. `Make.nativeSettings` turns the result into a
`Settings` record (`optLevel`, `splitCodegen`, `parallelOpt`); `eco run` passes only
`-O<optLevel>`, always, so `eco-run`'s own default level never applies under `eco run` and a dev
build runs its units at -O0 as `eco make` would compile it.

**`--split-codegen` and `--parallel-opt` under `eco run`.** They set how `eco make` cuts a program
into partitions and optimises them (`Builder/Eco/Config.elm:187-194`). The lazy engine has no
partitions: it lowers a unit at a time on its own threads (contract 3.3, 3.5). `eco run` therefore
accepts them, from the flag, the variable or the file, with the same validation as `eco make`,
and does not pass them on. Refusing them was rejected: they are setting flags shared with `make`
through `Make.addSettingFlags`, an `eco-config.json` written for `eco make` sets them, and
`ECO_SPLIT_CODEGEN` in a user's environment would then break `eco run`. Mapping them to
`--jit-threads` was rejected too: a partition count is not a thread count, and the eager draft's
meaning of `--split-codegen=1` ("one partition") has no lazy counterpart. The `run` help text says
"`--split-codegen` and `--parallel-opt` apply to `eco make` only; `eco run` lowers each function on
first use". `--split-codegen` keeps its existing range (0 or more); the eager draft's upper bound
of 65536 is dropped with `eco-run --split`.

**Compile threads, eager mode and speculation.** `eco run` passes no `--jit-threads`:
`eco-run`'s automatic count (0: `min(hardware threads, kDefaultJitThreadsCap)`, 05's rule, the cap
set by 06, M35f) applies, and no eco setting describes it. It passes no `--eager` and no
`--speculate` either (06: "09: none"). Eager mode and the speculation policy can still be chosen
for one run through the environment, which reaches `eco-run` unchanged: `ECO_JIT_EAGER=1` (05,
contract 3.8) and `ECO_RUN_SPECULATE=off|plan|refs` (06, run-only); without it `eco run` gets
`eco-run`'s default policy (`refs` since 2026-12-17, U10; `plan` before). 05 defines no thread-count
variable (its variables are `ECO_JIT_UNIT_MAX_OPS`, `ECO_JIT_EAGER`, `ECO_RUN_CODE_SLAB_MB`,
`ECO_RUNNER_FLAGS`, `ECO_RUN_UNIT_LOG`), so the thread count stays `eco-run`'s default under
`eco run` (open question 1). `eco run` gains no flag of its own for any of them.

**The level and 05's options.** `runJit` and `eco_native_run_jit` carry exactly one lowering
setting, the level (`int64_t optLevel` in the kernel export, `int optLevel` in the C ABI, clamped
to 0-3 and sent as `-O<n>`). That agrees with 05's options for the in-process hosts:
`EcoRunner::Options` is `{optLevel, jitThreads, eager}` plus 02's `captureOutput` and
`programThread`, plus 06's `speculate` (05 Design 16, 06 step 5), and `eco::jit::LoadOptions`
has the same three plus `speculate`. `optLevel` means the same in all three places (the level of
every unit, 0-3); `jitThreads`, `eager` and `speculate` keep their defaults under `eco run` (0
automatic, false, the resolved default), as they do in `EcoRunner` when `ECO_RUNNER_FLAGS` is
empty. No field of `runJit` or `eco_native_run_jit` has to change for 05 or 06; a later flag would
add a field to `ecoRunArgv`'s input and to the C ABI together (open question 1, option c).

**Environment.** Every `ECO_*` variable reaches `eco-run` and the guest through the inherited
environment (index 3.2). The heap, GC and backend variables (for example `ECO_GC_THREADS`, nursery
sizes) **also configure `eco` itself**, which runs first: a guest-oriented setting can slow or break
the compile, and a value the runtime rejects stops `eco` before any `eco-run` exists, with the
runtime's own error and status, not 125. This is documented (help text and 15's user page); a
separate prefix for guest-only settings is a possible later change, not part of this plan.
With `ECO_GC_STATS`, the statistics printed are the guest's: `eco`'s `atexit` handlers never run.

### Mains

| root | `eco make --output=app` | `eco run` |
|---|---|---|
| no `main` | `MakeNonMainFilesIntoJavaScript` | new `MakeRunNoMain name`: "NO MAIN", worded for running |
| `main : Program flags model msg` | builds | runs |
| `main` that is a `VirtualDom` node | builds (`Mono.MainInfo` has the one constructor `StaticMain`, `compiler/src/Compiler/IR/Mono.elm:3601-3602`; `generateMainEntry`, `GenerateMlir/Functions.elm:143-150`) | runs; behaves as the executable does |

`eco run` adds no check of the main's type: the executable `eco make` builds is the reference (D3).

### The hand-off file (M5)

- Path: `Stuff.stuffWithBuildDir root maybeBuildDir ++ "/build/eco-run-" ++ rootModule ++ "-" ++
  String.fromInt pid ++ ".mlir"`, where `maybeBuildDir` is the mode's (`modeBuildDir`) and `pid` is
  `eco`'s process id from `Eco.NativeDriver.processId`. `execv` and `posix_spawn(SETEXEC)` keep the
  pid, so the running `eco-run` has the pid in its own input's name. Two concurrent runs never
  share a file.
- Always bytecode (`Generate.writeMonoMlirStreamingBytecode`).
- `eco` always passes `--delete-input`. Under M5 `eco-run` deletes the file right after reading it.
  If `eco-run` cannot be found or started, the file stays and `CANNOT RUN` prints its path, so the
  user can run `eco-run` on it by hand.
- **Stale files.** Before the exec, the launcher removes every `eco-run-<Root>-<digits>.mlir` in the
  same directory whose modification time is more than 24 hours old, except its own file. Errors
  (a file already gone, a permission problem) are ignored. Such files are left only by runs killed
  between the write and `eco-run`'s read, or by `CANNOT RUN`.
- A name `eco make` can produce: `handleElfOutput` writes `eco-<output file name>.mlir` in the same
  directory (`Make.elm:580-583`), so only `eco make --output=run-<Root>-<n>` could collide. That is
  not worth a separate directory; the risk table records it.

### The guest's argv[0] (M6)

`eco` passes `--program-name=<the .elm path as typed>`, so `eco run src/Main.elm a b` gives the
guest `["src/Main.elm", "a", "b"]`, as `python script.py` does. `System.applicationPath` is the
`eco-run` binary (M6; 02 changes nothing). Consequence, stated in the help text: **a program cannot
re-execute itself** under `eco run`: neither `argv[0]` (an `.elm` file) nor `applicationPath`
(`eco-run`, without the MLIR) starts it again. The parity harness (10) passes the native
executable's path as `--program-name` (M6).

### Cache switches (M9)

`Launch.cache` is `CacheIn (stuffWithBuildDir root maybeBuildDir ++ "/jit-cache")` normally and
`NoCache` under `eco run --no-cache`. The kernel carries it as one string (`""` for `NoCache`); the
C ABI turns a non-empty `cacheDir` into `--cache-dir=<dir>` and an empty one into `--no-cache`.
So `eco run` always passes exactly one of the two. `ECO_RUN_CACHE=0` is `eco-run`'s business (13).

### Finding `eco-run` (index 3.4)

Pure logic in the header `runtime/src/platform/EcoRunLaunch.hpp`:

1. `ECO_RUN` set and non-empty: that path, if it is an executable regular file, otherwise an error
   naming the value (no fall-through: a wrong explicit setting must not silently run another
   `eco-run`). Empty counts as unset.
2. `<currentExecutableDir()>/eco-run` (`eco-run.exe` on Windows), if executable.
3. `eco::config::ecoRunBuildPath`, **only when `eco` itself lies inside `eco::config::ecoBuildTreeRoot`**
   (the `CMAKE_BINARY_DIR` of the build that produced it, compared by path prefix after
   `weakly_canonical`), and the file is executable. A shipped `eco` installed anywhere else never
   execs a path baked in on the build machine, and its not-found message says "not used".

Not found:

```
cannot find eco-run, the program that runs a compiled Elm program. Looked for:
    $ECO_RUN  (not set)
    /opt/eco/bin/eco-run  (beside eco: not there)
    /work/build/runtime/src/codegen/eco-run  (the build tree: not there)
```

(the third line reads `(the build tree: not used, this eco is not in it)` for an installed `eco`).
"Executable" is a regular file with `access(X_OK) == 0` on POSIX, a regular file on Windows.

### The `eco-run` command line (index 3.2, M9)

```
<eco-run> -O<n> --program-name=<path> (--cache-dir=<dir> | --no-cache) --delete-input <abs mlir>
          -- <guest args>
```

`-O` is clamped to 0-3; a negative level is left out. No `--split`, `--parallel-opt`,
`--jit-threads`, `--eager` or `--speculate` (above). `--` is always sent, so a guest's `-O3` never reaches `eco-run`'s parser. The MLIR path is
absolute (the root comes from `dirGetCurrentDirectory`, `Builder/Stuff.elm:187-193`), so it never
starts with `-`.

### eco-run's default level (decided 2026-12-18)

`eco-run` run directly has `eco`'s defaults: `-O0` without a level, and `--optimize` for `-O2`
(it was `-O2` by default before). Of `--optimize` and `-O0`..`-O3` the later wins, as for
`--cache-dir` and `--no-cache` (07 "Command line", rule 4). `--optimize` sets only the level:
`eco-run`'s input MLIR is already built, so it cannot change the front-end mode, and it does not
refuse `Debug` as `eco make --optimize` does (it cannot see `Debug` uses in MLIR). No environment
variable sets the level (`ECO_RUNNER_FLAGS` is EcoRunner's and `ecoc`'s, not `eco-run`'s).

`eco run` is unaffected: `nativeSettings` (`Terminal/Make.elm`) always carries an Int level
(`Config.devDefaults` 0, `Config.default` 2, or `--opt-level`), the kernel passes it to
`eco_native_run_jit` as is, and `ecoRunArgv` sends `-O<n>` for every level >= 0; the
`argv-contract` and `dev-argv` cases of `check-eco-run-cli.sh` check `-O2` and `-O0`.

Every caller in the tree that ran `eco-run` without a level and meant `-O2` now names it:
`test/eco-run/run-eco-run-tests.sh` (each run of a program, `-O2`), `test/eco-run/run_cache_test.py`
(`-O2` first in every command), `docker/static-build.Dockerfile` (the smoke runs, `--optimize`) and
the spec-predict harness (`benchmarks/spec-predict-loop.md` section 9a). The parity engine
(`test/aot_e2e_main.cpp`), `check-eco-run-process.sh`, `eco-run-front.test.js`,
`eco-run-cache-measure.py` and `eco-run-r14.py` already passed a level. Tests:
`JitTooling/cliOptLevel` (the parser) and `opt-level` in `run-eco-run-tests.sh` (the
`--verbose` level line).

### Replacing the process: `replaceProcess`

Header-only in `EcoRunLaunch.hpp`, so the `test` binary can run it in a spawned child:

```cpp
// Replaces this process with argv[0] run with `argv`. Returns only on failure: -3 and the reason
// in `err`, with the signal mask and SIGPIPE disposition as they were before the call. On Windows
// with ECO_RUN_WINDOWS it never returns after a successful start: it waits for the child and ends
// this process with the child's code; on Windows without it, it returns -3 with
// kRunUnsupportedOnWindows at once.
int replaceProcess(const std::vector<std::string> &argv, std::string &err);
```

All platforms: first `std::cout.flush(); std::cerr.flush(); std::fflush(nullptr);` (Elm's writes
are already on the descriptors; this covers C++ diagnostics).

Linux (and any POSIX other than Apple):

1. Save the calling thread's mask and set it empty (`pthread_sigmask`); save `SIGPIPE`'s action and
   set `SIG_DFL` (`sigaction`). These are the two pieces of signal state `eco` itself changed;
   inherited dispositions (an ignored SIGINT from `nohup` or a background job) pass on, as to a
   native executable. 02's `initProgramProcess` ignores SIGPIPE again in `eco-run`.
2. `execv(argv[0], argv)`. Environment, working directory, descriptors 0-2 and pid carry over;
   threads, heap and every close-on-exec descriptor go; no `atexit` handler runs.
3. On return: restore `SIGPIPE`'s action and the mask, `err = "cannot start <path>: <strerror>"`,
   return -3.

macOS: `posix_spawn` with `POSIX_SPAWN_SETEXEC | POSIX_SPAWN_CLOEXEC_DEFAULT |
POSIX_SPAWN_SETSIGMASK | POSIX_SPAWN_SETSIGDEF`, an empty `sigmask`, `sigdefault = {SIGPIPE}`, and
`posix_spawn_file_actions_addinherit_np` for descriptors 0, 1 and 2. `SETEXEC` replaces the
calling process like `execve`; `CLOEXEC_DEFAULT` closes every other descriptor whatever its flag
(the reason `Spawn.cpp:652-655` uses it), and the mask and SIGPIPE are set for the new image only,
so nothing needs restoring on failure. `environ` is passed as the environment. On failure: `err`
from the returned code, return -3. **UNVERIFIED** on a macOS machine (no macOS host here); the
`launch-*` unit tests of step 3 are Linux-only, and the native script's `handover-state` case run on
macOS arm64 verifies it.

Windows, compiled only when `ECO_RUN_WINDOWS` is 1, the default (M31 U2; unverified,
`windows-low-priority`). With the option OFF the Windows branch is
`err = kRunUnsupportedOnWindows; return -3;`.

1. `SetConsoleCtrlHandler(ignoreCtrl, TRUE)`, where `ignoreCtrl` is a routine returning `TRUE` for
   Ctrl-C and Ctrl-Break. A handler routine is not inherited, so `eco-run.exe` and the guest start
   with default Ctrl handling; `eco` merely survives the event while the guest decides.
2. `Elm::platform::spawnChild(spec, StdioMode::Inherit, false)` with `shellKind = kShellNone`,
   parent cwd and environment, `killTreeOnRelease = true` (a killed `eco` takes `eco-run` with it).
3. Spawn failure: remove the handler, `err` from `child.err`, return -3.
4. `waitChild`, `releaseChild`, flush, then `eco_terminate_process(code)` (never `std::_Exit` or
   `exit`, whose `ExitProcess` can hang, `eco_entry.cpp:388-395`): `ChildExit::code` if `exited`,
   the NTSTATUS in `signal` if `signaled`, else 1.

Return codes of `eco_native_run_jit`: -1 the weak stub (no driver linked), -2 not found, -3 could
not start (on Windows with `ECO_RUN_WINDOWS=OFF`: refused, defence in depth behind
`runSupported`).

### Windows (M25, M31 U2)

Windows JIT code registers no unwind data, so a GC stack walk would miss roots in every JIT frame
but the innermost (index 3.1). M25 therefore refused `eco run` on Windows; M31 U2 reverses that:
`eco run` is enabled on Windows by default, with this known defect: a program run with `eco run` on
Windows can corrupt its heap under collection until the walk is fixed (outside the series unless
the user adds it). The refusal stays as the behaviour of a build with `ECO_RUN_WINDOWS=OFF`:

- The decision is one pure function in `EcoRunLaunch.hpp`,
  `runUnsupportedReason(bool windows, bool windowsEnabled)`, which returns
  `kRunUnsupportedOnWindows` (`"eco run is not supported on Windows yet"`) for `(true, false)` and
  null otherwise; `runUnsupportedHere()` applies it to this build (`_WIN32`, `ECO_RUN_WINDOWS`).
  The pure form is what the Linux unit tests can reach.
- `Eco.NativeDriver.runSupported : Task String ()` is a kernel whose C++ body fails with
  `runUnsupportedHere()`'s message when it is non-null and succeeds otherwise. Its JavaScript twin
  (Stage 1-3, under Node) **succeeds on every platform**. The JavaScript `eco` is built from the
  same sources whatever `ECO_RUN_WINDOWS` says, and on Windows that option is ON by default
  (M31 U2), so a twin that refused on `win32` would contradict the native `eco` of the default
  build. It would also guard nothing: the JavaScript `runJit` twin is a failing stub on every
  platform, so a Stage 1-3 `eco run` builds the program, writes the hand-off file and stops with
  `CANNOT RUN` whatever `runSupported` says. The refusal is a property of a native build with the
  option OFF only.
- `Terminal.Main`'s `run` command calls it right after the command line parsed, before
  `Make.run`: on failure it writes the message and a newline to stderr and exits 1. No project is
  read, nothing is built, no file is written, no `eco-run` exists.
- `eco_native_run_jit` and the Windows branch of `replaceProcess` refuse the same way (-3), so a
  caller that skipped `runSupported` still gets no unverified launch.
- The CMake option `ECO_RUN_WINDOWS` (default ON, M31 U2) is defined in the top-level
  `CMakeLists.txt` next to the other options and becomes `add_compile_definitions(ECO_RUN_WINDOWS=1)`
  when ON, so the kernel library and `EcoNativeDriverStatic` see the same value. It has no effect
  outside Windows. With it ON (the default), the spawn-wait-exit launcher above is compiled and
  `eco run` builds the program and launches `eco-run.exe`; it is not verified. With it OFF, the
  refusal above applies.
- Other plans do not gate on Windows (M25, M30, M31 U2): 07 builds `eco-run` there, 15 ships
  `eco-run.exe` in the Windows bundle and documents the gaps.

### The kernel entries

```elm
-- eco-kernel/src/Eco/NativeDriver.elm

{-| Where `eco-run` keeps compiled objects between runs, or no cache at all. -}
type Cache
    = CacheIn String
    | NoCache


{-| What `runJit` hands to eco-run: the MLIR file, the guest's argv[0], the cache, and the
guest's other arguments. -}
type alias Launch =
    { mlirPath : String
    , programName : String
    , cache : Cache
    , guestArgs : List String
    }


runJit : Settings -> Launch -> Task String Never
runJit settings launch =
    Eco.Kernel.NativeDriver.runJit
        settings.optLevel
        launch.mlirPath
        launch.programName
        (case launch.cache of
            CacheIn dir ->
                dir

            NoCache ->
                ""
        )
        launch.guestArgs
        |> Task.andThen (\() -> Task.fail "Eco.NativeDriver.runJit: eco-run returned control to eco")


processId : Task Never Int
processId =
    Eco.Kernel.NativeDriver.processId


runSupported : Task String ()
runSupported =
    Eco.Kernel.NativeDriver.runSupported
```

The `\() ->` pins the kernel's success type, so no type variable reaches the kernel ABI. Kernel ABI
of `runJit`: one `int64_t` (the level), four `HPtr` (three Strings, one `List String`).
`runJit` keeps the whole `Settings` record as its first argument (the type `lowerAndLink` takes),
and reads only `optLevel` from it; `splitCodegen` and `parallelOpt` are not used under the lazy
engine. Kernel ABI of
`processId` and `runSupported`: no arguments; a Task of `Int`, and a Task of Unit failing with a
String. All three `Transparent`; no `KernelSetFacts` row (no function-typed position, so the
default poisoning changes nothing).

JavaScript twins: `runJit` is a failing stub naming the MLIR path; `processId` succeeds with
`process.pid` (Stage 1 runs under Node), so the Stage 1 test sees the same file naming as `eco`;
`runSupported` succeeds on every platform (see "Windows"). Stage 1 stays buildable with stock
`elm make`: all three are ordinary kernel references.

### GC and threads

- The `runJit` body copies every argument into `std::string`s before calling the launcher; it holds
  no heap pointer across the call, and the launcher allocates nothing on the Elm heap.
- The body runs on the mutator thread. Other threads (GC helpers, background markers, eco/system
  services) may be mid-work; the exec ends them. Nothing they own must outlive the process: every
  Elm-level write and the background cache writes finished before step 6 of the flow.
- No `fork` (SYS_007, HEAP_075). On Windows the only process start is `spawnChild`.
- The two runtime diagnostic logs that are not close-on-exec are fixed by this plan (step 4):
  `ECO_GC_EVENT_LOG` opens with `"we"`, `ECO_LARGE_PTR_TRACE` with `O_CLOEXEC`. Their contents from
  `eco` itself are still lost at the exec (no `atexit` flush), which is documented.

### Platform summary

| | Linux glibc | Linux static musl | macOS arm64 | Windows |
|---|---|---|---|---|
| replace | `execv` | `execv` | `posix_spawn` + `SETEXEC` (UNVERIFIED) | with `ECO_RUN_WINDOWS=ON` (the default): spawn + wait + `eco_terminate_process` (unverified) |
| `eco-run` built (07) | yes | yes (07; Docker check is 07's) | yes | yes, unverified (07) |
| `eco run` | works | works | works (UNVERIFIED) | builds and launches `eco-run.exe` (unverified; known GC-walk defect, M31 U2); refused, exit 1, only with `ECO_RUN_WINDOWS=OFF` |
| verified by this plan | yes (unit + scripts) | build only (the user's Docker build) | script cases listed, not run here | refusal decision unit-tested on Linux; Windows build, launcher and message unverified |

## Implementation steps

Each step leaves the tree building and the existing tests passing. Targeted tests only; `full` and
`--target bootstrap` run on the user's explicit go. For every step that changes `compiler/src`, the
gate is `cmake --build build --target eco-boot` (Stage 2, which compiles the compiler with the
compiler) plus the elm-tests named in the step.

### Step 1. Split at `--`, the help check, the error note

Files: `compiler/src/Terminal/Terminal.elm`, `compiler/src/Terminal/Terminal/Error.elm`.

1. `Terminal.elm`: add and expose, with doc comments:

   ```elm
   {-| Splits a command's arguments at the first `--`: the arguments before it, and
   those after it, which belong to the program `eco run` starts. The `--` itself is
   in neither list. Without a `--`, the second list is empty. Later `--` and empty
   strings are kept.
   -}
   splitAtSeparator : List String -> ( List String, List String )
   splitAtSeparator args =
       splitAtSeparatorHelp [] args


   splitAtSeparatorHelp : List String -> List String -> ( List String, List String )
   splitAtSeparatorHelp revBefore args =
       case args of
           [] ->
               ( List.reverse revBefore, [] )

           "--" :: after ->
               ( List.reverse revBefore, after )

           arg :: rest ->
               splitAtSeparatorHelp (arg :: revBefore) rest


   {-| Whether the arguments ask for the command's help: `--help` among the
   arguments before the first `--`.
   -}
   wantsHelp : List String -> Bool
   wantsHelp chunks =
       List.member "--help" (Tuple.first (splitAtSeparator chunks))
   ```

   In `app` (`Terminal.elm:103`) replace `List.member "--help" chunks` with `wantsHelp chunks`. For
   other commands this changes only `eco make -- --help`, which now reports `--` as an unknown flag.
2. `Error.elm`: expose `exitWithErrorNote` (module line `:1`). The body of `exitWithError`
   (`:415-436`) moves into it unchanged except for its last line; `exitWithError` delegates:

   ```elm
   {-| Reports `err` as `exitWithError` does, then each of `notes` as a reflowed
   paragraph, and exits with code 1. `eco run` uses it to point at `--`.
   -}
   exitWithErrorNote : Error -> List String -> Task Never a
   exitWithErrorNote err notes =
       (case err of
           -- the four branches of today's exitWithError, unchanged
           ...
       )
           |> Task.andThen (\docs -> exitFailure (docs ++ List.map reflow notes))


   exitWithError : Error -> Task Never a
   exitWithError err =
       exitWithErrorNote err []
   ```

   (`exitFailure : List P.Doc -> Task Never a`, `:75-77`; `reflow : String -> P.Doc`, `:128`.)
   Update the module comment (a fifth function).
3. New `compiler/tests/Terminal/SplitAtSeparatorTest.elm` (module comment as in
   `MakeSettingFlagsTest.elm`): the `split:` and `help` rows of the `RunArgsTest` table under
   "Tests", against `Terminal.Terminal.splitAtSeparator` and `wantsHelp`.

Check: `cmake --build build --target eco-boot` succeeds; the single-file elm-test command of
"Tests" with `tests/Terminal/SplitAtSeparatorTest.elm` (output to `/tmp/split-args-test.txt`)
passes every test. (`compiler/tests` is globbed with `CONFIGURE_DEPENDS`,
`compiler/CMakeLists.txt:192`.)

### Step 2. The quiet style; the registry line under it

Files: `compiler/src/Builder/Reporting.elm`, `compiler/src/Builder/Deps/Registry.elm`,
`compiler/src/Builder/Deps/Solver.elm`.

1. `Reporting.elm`: `type Style = Silent | Json | Terminal (MVar ()) | Quiet (MVar Bool)`, with a
   doc paragraph for `Quiet`. Expose `quiet`:

   ```elm
   {-| The style of `eco run`: no progress and no generated-files diagram, so
   that stdout is the program's; failures are reported on stderr in the terminal
   layout; the first package download writes one line to stderr.
   -}
   quiet : Task Never Style
   quiet =
       Task.map Quiet (Utils.newMVar BE.bool False)
   ```

   Case sites: `exitWithError` gets `Quiet _ -> reportErrorAndExit helpReport`; `trackBuild` gets
   `Quiet _ -> callback (Key (\_ -> Task.succeed ()))`; `reportGenerate` gets
   `Quiet _ -> Task.succeed ()`; `trackDetails` gets:

   ```elm
   Quiet printed ->
       callback
           (Key
               (\msg ->
                   case msg of
                       DRequested ->
                           Utils.modifyMVar BD.bool BE.bool printed
                               (\done ->
                                   (if done then
                                       Task.succeed ()

                                    else
                                       IO.write IO.stderr "eco: downloading packages...\n"
                                   )
                                       |> Task.map (\_ -> ( True, () ))
                               )

                       _ ->
                           Task.succeed ()
               )
           )
   ```

   Update the module comment (four styles) and the `trackDetails` doc.
2. `Registry.elm`: `type RegistryPolicy = Normal | ForceRefresh | NormalQuiet`; doc: "`NormalQuiet`
   is `Normal` without the timing line `post` prints". In `update`'s `case policy of` (`:256-260`)
   the `Normal ->` branch becomes `_ ->` (Normal and NormalQuiet; Elm has no or-patterns), after
   `ForceRefresh ->`. `post` gains a first parameter `policy : RegistryPolicy` and
   prints its line only when `policy /= NormalQuiet`; its doc (`:384-387`) says so. `fetch` gains a
   `policy` parameter after `cache` and passes it to `post`; `update` passes its `policy`;
   `latest` passes its `policy` to `fetch` (`:348`).
3. `Solver.elm`: `fetchNewRegistry` (`:941-943`) gains a first parameter
   `policy : Registry.RegistryPolicy` and calls `Registry.fetch manager cache policy`; its one
   caller, `loadRegistry` (`:931`), which already has `policy` (`:925`), passes it:
   `fetchNewRegistry policy cache manager`. In `Registry.elm`, `fetch`'s call of `post` (`:154`)
   and `update`'s (`:232`) pass their `policy` first.

Check: `cmake --build build --target eco-boot`; `cmake --build build --target elm-tests 2>&1 | tee
/tmp/elm-tests-05.txt`: no failure (`grep -c -i 'fail' /tmp/elm-tests-05.txt` shows only the
summary's zero-failure line; compare the passed count with the last recorded baseline).

### Step 3. The launcher header with unit and exec tests

Files: new `runtime/src/platform/EcoRunLaunch.hpp`, new `test/platform/EcoRunLaunchTest.{hpp,cpp}`,
`test/main.cpp`, `test/CMakeLists.txt`.

`EcoRunLaunch.hpp`, complete (header-only; the Windows branch is compiled only with
`ECO_RUN_WINDOWS`, step 4 defines the option; until then the macro defaults to 0):

```cpp
// EcoRunLaunch.hpp - how `eco run` hands a program to eco-run (plans/eco-run-jit-09-cli.md;
// index plans/eco-run-jit.md 3.1, 3.2, 3.4; invariant ExecHandOver). Pure helpers plus the exec
// itself, header-only so that the unit-test binary can run them.
#pragma once

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <functional>
#include <iostream>
#include <string>
#include <system_error>
#include <vector>

#ifndef ECO_RUN_WINDOWS
#define ECO_RUN_WINDOWS 0   // CMake option ECO_RUN_WINDOWS (plans/eco-run-jit-09-cli.md, M25)
#endif

#if defined(_WIN32)
#if ECO_RUN_WINDOWS
#include "Spawn.hpp"
#include <windows.h>
extern "C" [[noreturn]] void eco_terminate_process(int code);   // RuntimeExports.cpp
#endif
#else
#include <csignal>
#include <pthread.h>
#include <unistd.h>
#if defined(__APPLE__)
#include <spawn.h>
extern char **environ;
#endif
#endif

namespace eco::platform {

// ---- Windows refusal (M25; only with ECO_RUN_WINDOWS=OFF since M31 U2) ----

inline constexpr const char *kRunUnsupportedOnWindows = "eco run is not supported on Windows yet";

// The reason `eco run` cannot start eco-run on a platform, or null when it can: refused on
// Windows unless the build enabled it with the CMake option ECO_RUN_WINDOWS (default ON).
constexpr const char *runUnsupportedReason(bool windows, bool windowsEnabled) {
    return (windows && !windowsEnabled) ? kRunUnsupportedOnWindows : nullptr;
}

// runUnsupportedReason for this build.
inline const char *runUnsupportedHere() {
#if defined(_WIN32)
    return runUnsupportedReason(true, ECO_RUN_WINDOWS != 0);
#else
    return runUnsupportedReason(false, ECO_RUN_WINDOWS != 0);
#endif
}

// ---- finding eco-run (index 3.4) ----

#if defined(_WIN32)
inline constexpr const char *kEcoRunFileName = "eco-run.exe";
#else
inline constexpr const char *kEcoRunFileName = "eco-run";
#endif

struct EcoRunPlaces {
    const char *ecoRunEnv;     // getenv("ECO_RUN"); null or "" when unset
    std::string ecoPath;       // currentExecutablePath(); "" when unknown
    std::string buildPath;     // eco::config::ecoRunBuildPath; "" when the build had no eco-run
    std::string buildRoot;     // eco::config::ecoBuildTreeRoot
};

struct EcoRunFound { std::string path; std::string error; };

// True when `path` lies under `root`: both made weakly canonical, then compared component by
// component, so /b2/x is not under /b. False when either cannot be made canonical.
inline bool isUnder(const std::string &path, const std::string &root) {
    namespace fs = std::filesystem;
    std::error_code ec;
    fs::path p = fs::weakly_canonical(fs::path(path), ec);
    if (ec) return false;
    fs::path r = fs::weakly_canonical(fs::path(root), ec);
    if (ec) return false;
    r = r.lexically_normal();
    if (!r.has_filename() && r.has_relative_path()) r = r.parent_path();   // drop a trailing '/'
    auto [ri, pi] = std::mismatch(r.begin(), r.end(), p.begin(), p.end());
    (void)pi;
    return ri == r.end();
}

inline EcoRunFound locateEcoRun(const EcoRunPlaces &p,
                                const std::function<bool(const std::string &)> &isExecutable) {
    if (p.ecoRunEnv && *p.ecoRunEnv) {
        std::string v = p.ecoRunEnv;
        if (isExecutable(v)) return {v, {}};
        return {{}, "ECO_RUN is set to '" + v + "', which is not an executable file"};
    }
    std::string dir = p.ecoPath.empty() ? std::string()
                    : std::filesystem::path(p.ecoPath).parent_path().generic_string();
    std::string beside = dir.empty() ? std::string() : dir + "/" + kEcoRunFileName;
    if (!beside.empty() && isExecutable(beside)) return {beside, {}};
    bool inTree = !p.ecoPath.empty() && !p.buildRoot.empty() && isUnder(p.ecoPath, p.buildRoot);
    if (inTree && !p.buildPath.empty() && isExecutable(p.buildPath)) return {p.buildPath, {}};
    std::string msg =
        "cannot find eco-run, the program that runs a compiled Elm program. Looked for:\n"
        "    $ECO_RUN  (not set)\n";
    msg += "    " + (beside.empty() ? std::string("<the directory of eco is unknown>") : beside)
         + "  (beside eco: not there)\n";
    if (p.buildPath.empty())
        msg += "    <none>  (the build tree: this eco was built without eco-run)";
    else if (!inTree)
        msg += "    " + p.buildPath + "  (the build tree: not used, this eco is not in it)";
    else
        msg += "    " + p.buildPath + "  (the build tree: not there)";
    return {{}, msg};
}

// ---- the eco-run command line (index 3.2, M9) ----

struct EcoRunRequest {
    std::string mlirPath;
    std::string programName;
    std::string cacheDir;            // "" -> --no-cache (M9)
    int optLevel = -1;               // the level of every lazy unit; negative: leave out
    bool deleteInput = true;
    std::vector<std::string> guestArgs;
};

// No --split, --parallel-opt, --jit-threads, --eager or --speculate: eco-run lowers lazily on its own
// automatic thread count (plans/eco-run-jit-09-cli.md, "Compile threads and eager mode").
inline std::vector<std::string> ecoRunArgv(const std::string &exe, const EcoRunRequest &r) {
    std::vector<std::string> a{exe};
    if (r.optLevel >= 0) a.push_back("-O" + std::to_string(std::min(r.optLevel, 3)));
    if (!r.programName.empty()) a.push_back("--program-name=" + r.programName);
    a.push_back(r.cacheDir.empty() ? std::string("--no-cache") : "--cache-dir=" + r.cacheDir);
    if (r.deleteInput) a.push_back("--delete-input");
    a.push_back(r.mlirPath);
    a.push_back("--");
    a.insert(a.end(), r.guestArgs.begin(), r.guestArgs.end());
    return a;
}

// ---- stale hand-off files (M5) ----

// The hand-off files of the same root as `mlirPath` in its directory, other than `mlirPath`
// itself, last modified more than `maxAge` before `now`. The prefix is the file name of
// `mlirPath` up to and including its last '-'; a candidate matches when its name is the prefix,
// one or more ASCII digits, then ".mlir", and it is a regular file. Every filesystem error is
// swallowed; the result is sorted.
inline std::vector<std::filesystem::path>
staleHandOffFiles(const std::filesystem::path &mlirPath, std::filesystem::file_time_type now,
                  std::chrono::seconds maxAge) {
    namespace fs = std::filesystem;
    std::vector<fs::path> out;
    const std::string own = mlirPath.filename().string();
    const auto dash = own.rfind('-');
    if (dash == std::string::npos) return out;
    const std::string prefix = own.substr(0, dash + 1);
    const std::string ext = ".mlir";
    std::error_code ec;
    fs::directory_iterator it(mlirPath.parent_path(), ec);
    for (; !ec && it != fs::directory_iterator(); it.increment(ec)) {
        const std::string name = it->path().filename().string();
        if (name == own || name.size() <= prefix.size() + ext.size()) continue;
        if (name.compare(0, prefix.size(), prefix) != 0) continue;
        if (name.compare(name.size() - ext.size(), ext.size(), ext) != 0) continue;
        const std::string digits =
            name.substr(prefix.size(), name.size() - prefix.size() - ext.size());
        if (!std::all_of(digits.begin(), digits.end(), [](char c) { return c >= '0' && c <= '9'; }))
            continue;
        std::error_code fe;
        if (!it->is_regular_file(fe) || fe) continue;
        const auto written = it->last_write_time(fe);
        if (fe) continue;
        if (now - written > maxAge) out.push_back(it->path());
    }
    std::sort(out.begin(), out.end());
    return out;
}

// ---- replacing the process ----

#if defined(_WIN32) && ECO_RUN_WINDOWS
namespace detail {
// Lets eco survive Ctrl-C and Ctrl-Break while the child decides; a handler routine, unlike
// SetConsoleCtrlHandler(nullptr, TRUE), is not inherited by the child.
inline BOOL WINAPI ignoreCtrl(DWORD type) {
    return type == CTRL_C_EVENT || type == CTRL_BREAK_EVENT;
}
} // namespace detail
#endif

// Replaces this process with argv[0] run with `argv` (see the Design section "Replacing the
// process"). Returns only on failure: -3 and the reason in `err`.
inline int replaceProcess(const std::vector<std::string> &argv, std::string &err) {
    std::cout.flush();
    std::cerr.flush();
    std::fflush(nullptr);
    if (argv.empty()) {
        err = "no program to start";
        return -3;
    }
#if defined(_WIN32)
#if ECO_RUN_WINDOWS
    namespace ep = Elm::platform;
    ep::SpawnSpec spec;
    spec.program = argv[0];
    spec.args.assign(argv.begin() + 1, argv.end());
    spec.shellKind = ep::kShellNone;
    spec.killTreeOnRelease = true;
    SetConsoleCtrlHandler(detail::ignoreCtrl, TRUE);
    ep::SpawnedChild child = ep::spawnChild(spec, ep::StdioMode::Inherit, false);
    if (child.err != 0) {
        SetConsoleCtrlHandler(detail::ignoreCtrl, FALSE);
        err = "cannot start " + argv[0] + ": " + std::strerror(child.err);
        return -3;
    }
    const ep::ChildExit end = ep::waitChild(child);
    ep::releaseChild(child);
    std::fflush(nullptr);
    eco_terminate_process(end.exited ? end.code : end.signaled ? end.signal : 1);
#else
    err = kRunUnsupportedOnWindows;
    return -3;
#endif
#else
    std::vector<char *> cargv;
    for (const auto &a : argv) cargv.push_back(const_cast<char *>(a.c_str()));
    cargv.push_back(nullptr);
#if defined(__APPLE__)
    // SETEXEC replaces this process like execve; CLOEXEC_DEFAULT closes every descriptor not
    // named below (as Spawn.cpp does on Apple); the mask and SIGPIPE apply to the new image only.
    posix_spawnattr_t attr;
    posix_spawn_file_actions_t fa;
    posix_spawnattr_init(&attr);
    posix_spawn_file_actions_init(&fa);
    sigset_t noMask, defaults;
    sigemptyset(&noMask);
    sigemptyset(&defaults);
    sigaddset(&defaults, SIGPIPE);
    posix_spawnattr_setsigmask(&attr, &noMask);
    posix_spawnattr_setsigdefault(&attr, &defaults);
    posix_spawnattr_setflags(&attr, POSIX_SPAWN_SETEXEC | POSIX_SPAWN_CLOEXEC_DEFAULT |
                                        POSIX_SPAWN_SETSIGMASK | POSIX_SPAWN_SETSIGDEF);
    for (int fd = 0; fd <= 2; ++fd) posix_spawn_file_actions_addinherit_np(&fa, fd);
    pid_t pid = 0;
    const int rc = posix_spawn(&pid, cargv[0], &fa, &attr, cargv.data(), environ);
    posix_spawn_file_actions_destroy(&fa);
    posix_spawnattr_destroy(&attr);
    err = "cannot start " + argv[0] + ": " + std::strerror(rc);
    return -3;
#else
    // The two pieces of signal state eco changed itself: the calling thread's mask (defensive;
    // eco blocks nothing on this thread today) and SIGPIPE, which eco ignores. Inherited
    // dispositions (an ignored SIGINT of a background job) pass on, as to a native executable.
    sigset_t noMask, oldMask;
    sigemptyset(&noMask);
    pthread_sigmask(SIG_SETMASK, &noMask, &oldMask);
    struct sigaction dfl {}, oldPipe {};
    dfl.sa_handler = SIG_DFL;
    sigemptyset(&dfl.sa_mask);
    sigaction(SIGPIPE, &dfl, &oldPipe);
    ::execv(cargv[0], cargv.data());
    const int e = errno;
    sigaction(SIGPIPE, &oldPipe, nullptr);
    pthread_sigmask(SIG_SETMASK, &oldMask, nullptr);
    err = "cannot start " + argv[0] + ": " + std::strerror(e);
    return -3;
#endif
#endif
}

} // namespace eco::platform
```

`Spawn.hpp` is `runtime/src/platform/Spawn.hpp` (same directory; namespace `Elm::platform`,
`kShellNone`, `StdioMode::Inherit`, `SpawnedChild::err`, `waitChild`, `releaseChild`, `ChildExit`
at `Spawn.hpp:58`, `:79-158`). `eco_terminate_process` is defined at
`runtime/src/allocator/RuntimeExports.cpp:3246` and declared `[[noreturn]]` at
`RuntimeExports.h:772`. Everything the header calls exists on Linux today; the Apple and Windows
branches are compiled only on those hosts.

Tests, new `test/platform/EcoRunLaunchTest.{hpp,cpp}`: `void registerEcoRunLaunchTests(
Testing::TestSuite &suite)` adds one `Testing::UnitTest("EcoRunLaunch: <name>", fn)` per row below
(pattern: `test/allocator/StackMapTest.cpp:518-526`; assertions with `TEST_ASSERT` from
`test/allocator/TestHelpers.hpp`). In `test/main.cpp` a plain `Testing::TestSuite
ecoRunLaunchTests("EcoRunLaunch")` is created next to `stackMapTests` (`:1343-1344`) and added to
the root next to it (`suite.add(std::move(ecoRunLaunchTests));`, `:1590`). In
`test/CMakeLists.txt` the source `platform/EcoRunLaunchTest.cpp` goes into the `test` sources next
to `platform/SpawnTest.cpp` (`:216`). The test includes
`"../../runtime/src/platform/EcoRunLaunch.hpp"` and `"../../runtime/src/platform/PlatformPaths.hpp"`.
`locateEcoRun` tests use a lambda over a `std::set<std::string>` of "executable" paths. The rows
with POSIX paths and the stale-file rows are compiled `#if !defined(_WIN32)` (Windows paths are
out of scope, M25); the refusal rows run everywhere. (The
header's code was compiled with `clang++ -std=c++20 -Wall -Wextra` and run against the rows
`build tree`, `prefix`, `argv clamps`, `stale files`, `stale files, missing dir`, the refusal rows
and both exec modes in the scratch spike `.../jit-series/final/05/t.cpp`; all passed.)

| test | input | expected |
|---|---|---|
| env wins | env `/x/eco-run` executable, beside too | `/x/eco-run` |
| env invalid is an error | env `/nope`, beside executable | error contains `ECO_RUN` and `/nope`; path empty |
| empty env is unset | env `""`, beside executable | beside |
| beside | `ecoPath=/opt/eco/bin/eco`, `/opt/eco/bin/eco-run` executable | that path |
| build tree, eco inside | `ecoPath=/b/compiler/build-kernel/bin/eco`, `buildRoot=/b`, `buildPath=/b/runtime/src/codegen/eco-run` executable | `buildPath` |
| build tree, eco outside | `ecoPath=/opt/eco/bin/eco`, same build path executable | error; message has `not used, this eco is not in it` |
| prefix is per component | `ecoPath=/b2/eco`, `buildRoot=/b` | not inside |
| none | nothing executable, eco inside | error lists `$ECO_RUN  (not set)`, the beside path, `the build tree: not there` |
| argv full | `-O0`, name `src/Main.elm`, cache `/c`, guest `{"--", "-O3", ""}` | exactly `{exe, "-O0", "--program-name=src/Main.elm", "--cache-dir=/c", "--delete-input", mlir, "--", "--", "-O3", ""}`; no element before `--` starts with `--split`, `--parallel-opt`, `--jit-threads`, `--eager` or `--speculate` |
| argv no cache | cache `""` | contains `--no-cache`, no `--cache-dir=` |
| argv defaults | settings -1, name `""`, `deleteInput=false`, cache `""` | `{exe, "--no-cache", mlir, "--"}` |
| argv clamps | opt 7 | `-O3` |
| stale files | temp dir under `/tmp` with `eco-run-Main-1.mlir` (mtime now-2d), `eco-run-Main-2.mlir` (now-1h), `eco-run-Main-3.mlir` (now-2d, the current file), `eco-run-MainX-4.mlir` (now-2d), `eco-run-Main-x.mlir` (now-2d), `eco-run-Main-5.mlirx` (now-2d) | exactly `{eco-run-Main-1.mlir}` |
| stale files, missing dir | `mlirPath` in a directory that does not exist | empty, no throw |
| refusal decision (M25; the OFF build of M31 U2) | `runUnsupportedReason(true, false)`; `(true, true)`; `(false, false)`; `(false, true)` | the string `eco run is not supported on Windows yet`; null; null; null |
| refusal here | `runUnsupportedHere()` on Linux | null (this build is not Windows) |

Exec tests (Linux only, `#if defined(__linux__)`; skipped with a message elsewhere). They need a
process whose state they may change, so each spawns a copy of the `test` binary:

1. `test/main.cpp` `runIsolatedChild` (`:813-845`; `args[0]` is the kind) gains, before the
   "unknown kind" line, `if (kind == "eco-run-exec" && args.size() == 2) return
   runEcoRunExecChild(args[1]);` (declared in `EcoRunLaunchTest.hpp`), and its comment lists the
   kind. The result-file argument is unused for this kind (the parent passes `-`).
2. `runEcoRunExecChild(mode)`: blocks `SIGUSR1` on the calling thread, sets `SIGPIPE` to `SIG_IGN`,
   then starts a 1 MiB `pthread` (the exec must work from a non-main thread, as in `eco`) which:
   - `ok`: calls `replaceProcess({"/bin/sh", "-c", "grep -E '^Sig(Blk|Ign):' /proc/$$/status"}, err)`;
     if it returns, prints `exec failed: <err>` and the child exits 3.
   - `fail`: calls `replaceProcess({"/nonexistent/eco-run-probe"}, err)`, then prints `rc=<rc>`,
     `err=<err>`, `mask-usr1=<0|1>` (`pthread_sigmask(SIG_BLOCK, nullptr, &cur)` has SIGUSR1),
     `sigpipe-ign=<0|1>` (`sigaction(SIGPIPE, nullptr, &cur)` is `SIG_IGN`); exits 0.
3. The two `UnitTest`s spawn `currentExecutablePath()` with args
   `{eco_test::kChildFlag, "-", "eco-run-exec", mode}`, `shellKind = kShellNone`,
   `StdioMode::ToFile` into a temp file under `/tmp` (`outputPath`), then poll with
   `Elm::platform::pollChild` every 10 ms for at most 30 s (`Spawn.hpp` has no timed wait); on
   timeout `killChild`, `waitChild` and fail the test. Then read the file:
   - `launch-exec-resets-signals` (`ok`): exit 0; the `SigBlk:` value parses to 0; the `SigIgn:`
     value has bit 12 (SIGPIPE, `1 << (13 - 1)`) clear.
   - `launch-exec-failure-restores` (`fail`): exit 0; `rc=-3`; `err` contains
     `/nonexistent/eco-run-probe` and `No such file`; `mask-usr1=1`; `sigpipe-ign=1`.

Check: `cmake --build build --target test`, then
`build/test/test --filter EcoRunLaunch 2>&1 | tee /tmp/eco-run-launch.txt`: every case `PASS`,
none `FAIL`.

### Step 4. The C ABI, stub, build-tree paths and close-on-exec fixes

Files: `runtime/src/codegen/EcoNativeAPI.h`, `runtime/src/codegen/eco_native_stub.cpp`, new
`runtime/src/codegen/EcoRunLaunch.cpp`, `runtime/src/codegen/CMakeLists.txt`, top-level
`CMakeLists.txt`, `runtime/src/allocator/GCStats.cpp`, `runtime/src/allocator/ThreadLocalHeap.cpp`.

Before editing the two allocator files, read `test/tla/README.md` (CLAUDE.md rule for
`runtime/src/allocator/`). The edits change one `fopen` mode and one `open` flag: neither line is
inside a `TLA-REGION` (`ThreadLocalHeap.cpp`'s first region starts at `:240`; `GCStats.cpp` has
none) nor matches the census's concurrency pattern, so `tla-canary` stays quiet. If it fires
anyway, follow the README's "The canary" rule; never just repair the hash.

1. `EcoNativeAPI.h`: update the file comment ("three functions") and declare:

   ```c
   // Replaces the process with eco-run running the program in the MLIR file at `mlirPath`
   // (plans/eco-run-jit-09-cli.md). eco-run is found as `ECO_RUN`, then beside this executable,
   // then at the build-tree path when this executable is inside that build tree. Its command line
   // is `-O<optLevel> --program-name=<programName>`, then `--cache-dir=<cacheDir>` when `cacheDir`
   // is non-empty and `--no-cache` otherwise, then `--delete-input <mlirPath> --` and the
   // `guestArgCount` strings of `guestArgs`; a negative level is left out. Nothing else about
   // lowering is passed: eco-run lowers each unit on first call, on its automatic thread count. Before that it removes hand-off files of the same
   // root older than a day. POSIX: the process is replaced in place (execv; posix_spawn with
   // POSIX_SPAWN_SETEXEC on macOS) after the streams are flushed, with an empty signal mask and
   // SIGPIPE at SIG_DFL. Windows: refused (-3, "eco run is not supported on Windows yet") when
   // built with ECO_RUN_WINDOWS=OFF; with it ON (the default), eco-run is spawned with the standard handles inherited,
   // waited for, and this process ends with its exit code.
   // Returns only on failure: -1 when no native driver is linked (the stub), -2 when eco-run is not
   // found, -3 when it cannot be started or is refused; a message without a trailing newline is written to
   // `errBuf` (truncated to `errBufLen - 1` bytes and NUL-terminated).
   int eco_native_run_jit(const char *mlirPath, const char *programName, const char *cacheDir,
                          int optLevel, const char *const *guestArgs, size_t guestArgCount,
                          char *errBuf, size_t errBufLen);
   ```

2. `eco_native_stub.cpp` (sub-plan 03's requirement, 03 "Requirements this plan places on other
   sub-plans"): inside the `extern "C"` block, after
   `eco_native_lower_and_link_bytes` (`:30-33`):

   ```cpp
   // Returns -1 without reading its arguments.
   __attribute__((weak)) int eco_native_run_jit(
       const char * /*mlirPath*/, const char * /*programName*/, const char * /*cacheDir*/,
       int /*optLevel*/, const char *const * /*guestArgs*/, size_t /*guestArgCount*/,
       char * /*errBuf*/, size_t /*errBufLen*/) {
       return -1;
   }
   ```

   and the file comment (`:3-11`) says "the three functions" instead of "the two functions" /
   "both functions". The stub writes nothing to `errBuf`; the kernel (step 5) turns -1 with an
   empty buffer into its own message. `EcoEntryStatic` and `EcoEmbedStatic` compile this file
   (`runtime/src/codegen/CMakeLists.txt:704-707`, `:720-723`), and `test` adds it directly
   (`test/CMakeLists.txt`, `target_sources(test PRIVATE .../eco_native_stub.cpp)`), so `ecoc`,
   `test` and `stress-test` keep linking once step 5 makes `EcoKernel_NativeDriver` reference
   `eco_native_run_jit`.
3. Top-level `CMakeLists.txt`, after the `ECO_HEAP_VALIDATE` option block (`:112-117`):

   ```cmake
   # `eco run` on Windows (plans/eco-run-jit-09-cli.md, master ruling M31 U2). On (default): the
   # unverified spawn-wait-exit launcher builds the program and runs eco-run.exe. Known defect:
   # JIT code registers no unwind data on Windows, so a GC stack walk can miss roots in deeper JIT
   # frames and a program run with `eco run` can corrupt its heap under collection. Off: `eco run`
   # prints "eco run is not supported on Windows yet" and exits 1 before building. No effect on
   # other platforms.
   option(ECO_RUN_WINDOWS "Enable `eco run` on Windows (unverified; see plans/eco-run-jit-09-cli.md)" ON)
   if(ECO_RUN_WINDOWS)
       add_compile_definitions(ECO_RUN_WINDOWS=1)
   endif()
   ```

   `add_compile_definitions` in the top-level file reaches every later directory, so
   `EcoKernel_NativeDriver` (step 5) and `EcoNativeDriverStatic` see the same value.
4. `runtime/src/codegen/CMakeLists.txt`: add `EcoRunLaunch.cpp` to `EcoNativeDriverStatic`
   (`:797-804`) and add `eco_native_run_jit (C ABI, plans/eco-run-jit-09-cli.md)` to the
   "Provides" list of the comment above it (`:779-796`). After the `string(APPEND ...)` of the
   generated header that ends with `bool hasGlibcOutputProfile();` (`:1232-1247`):

   ```cmake
   string(APPEND ECO_BOOT_CONFIG_CONTENT
       "// The eco-run of this build tree and the tree's root, for `eco run`\n"
       "// (plans/eco-run-jit-09-cli.md). The path is used only by an eco inside the root.\n"
       "inline const char *ecoRunBuildPath = \"$<$<TARGET_EXISTS:eco-run>:$<TARGET_FILE:eco-run>>\";\n"
       "inline const char *ecoBuildTreeRoot = \"${CMAKE_BINARY_DIR}\";\n\n")
   ```

   `TARGET_EXISTS` is evaluated at generate time, so the order of directories does not matter, and
   no build edge is added.
5. `EcoRunLaunch.cpp` (in `EcoNativeDriverStatic`; includes `EcoNativeAPI.h`,
   `eco/EcoBootConfig.h`, `../platform/EcoRunLaunch.hpp`, `../platform/PlatformPaths.hpp`,
   `<sys/stat.h>`, and `<unistd.h>` outside Windows):

   ```cpp
   namespace {
   int fail(int rc, const std::string &msg, char *buf, size_t len) {
       if (buf && len) {
           size_t n = std::min(msg.size(), len - 1);
           std::memcpy(buf, msg.data(), n);
           buf[n] = '\0';
       }
       return rc;
   }
   // A regular file that this process may execute (Windows: any regular file).
   bool isExecutableFile(const std::string &p) {
       std::error_code ec;
       if (!std::filesystem::is_regular_file(p, ec) || ec) return false;
   #if defined(_WIN32)
       return true;
   #else
       return ::access(p.c_str(), X_OK) == 0;
   #endif
   }
   } // namespace

   extern "C" int eco_native_run_jit(const char *mlirPath, const char *programName,
                                     const char *cacheDir, int optLevel,
                                     const char *const *guestArgs, size_t guestArgCount,
                                     char *errBuf, size_t errBufLen) {
       using namespace eco::platform;
       if (const char *why = runUnsupportedHere()) return fail(-3, why, errBuf, errBufLen);
       EcoRunFound found = locateEcoRun(
           {std::getenv("ECO_RUN"), currentExecutablePath(), eco::config::ecoRunBuildPath,
            eco::config::ecoBuildTreeRoot},
           isExecutableFile);
       if (found.path.empty()) return fail(-2, found.error, errBuf, errBufLen);

       EcoRunRequest req;
       req.mlirPath = mlirPath ? mlirPath : "";
       req.programName = programName ? programName : "";
       req.cacheDir = cacheDir ? cacheDir : "";
       req.optLevel = optLevel;
       for (size_t i = 0; i < guestArgCount; ++i) req.guestArgs.emplace_back(guestArgs[i]);

       std::error_code ec;
       for (const auto &stale : staleHandOffFiles(req.mlirPath,
                                                  std::filesystem::file_time_type::clock::now(),
                                                  std::chrono::hours(24)))
           std::filesystem::remove(stale, ec);

       std::string err;
       int rc = replaceProcess(ecoRunArgv(found.path, req), err);
       return fail(rc, err, errBuf, errBufLen);
   }
   ```

   The file comment states the contract and the reasons (exec after all Elm work; what carries
   over; why the mask and SIGPIPE are reset; why the build-tree path is gated on the tree root).
6. `GCStats.cpp:2487` (`file_ = std::fopen(path_, "w");`) becomes:

   ```cpp
   #if defined(__linux__)
           file_ = std::fopen(path_, "we");   // close-on-exec: `eco run` execs (ExecHandOver)
   #else
           file_ = std::fopen(path_, "w");
   #if defined(__APPLE__)
           if (file_) (void)::fcntl(fileno(file_), F_SETFD, FD_CLOEXEC);
   #endif
   #endif
   ```

   (glibc and musl accept `e`; macOS does not; on Windows a CRT handle is not inherited by
   `spawnChild` unless asked.) Add after the standard includes of `GCStats.cpp` (`:1-12`):
   `#if defined(__APPLE__)` / `#include <fcntl.h>` / `#endif` (the file does not include it
   today).
   `ThreadLocalHeap.cpp:221`: `::open(e, O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC, 0644)` (this
   code is inside `#if ECO_HEAP_VALIDATE` and already POSIX-only: it calls `backtrace`).

Check: `cmake --preset build` (the new option), then
`cmake --build build --target EcoNativeDriverStatic eco-boot-native test ecoc stress-test`
(the three JIT hosts of 03 still link);
`nm -C build/runtime/src/codegen/libEcoNativeDriverStatic.a | grep ' T eco_native_run_jit'` prints
one line; `nm -C build/runtime/src/codegen/libEcoEntryStatic.a | grep ' W eco_native_run_jit'`
prints one line; `sh test/scripts/check-kernel-c-symbols.sh /work` exits 0; `grep -n ecoBuildTreeRoot
build/runtime/src/codegen/include/eco/EcoBootConfig.h` shows the build root.

### Step 5. The kernel entries

Files: `eco-kernel/src/Eco/NativeDriver.elm`, `eco-kernel/src/Eco/Kernel/NativeDriver.js`,
`eco-kernel/src/eco-kernel/NativeDriver.{hpp,cpp}`, `NativeDriverExports.cpp`,
`KernelExports.h`, `compiler/src/Compiler/IR/Kernel/Visibility.elm`,
`design_docs/elm_kernel_functions.csv`.

1. Elm: add `Cache(..)`, `Launch`, `runJit`, `processId`, `runSupported` (code in Design) to the
   exposing list and `@docs` (a new section "# Running a program"). `runJit`'s doc: it never
   succeeds; where `eco-run` is looked for; what the cache value becomes; only Stage 9 `eco` has a
   working implementation. `processId`'s doc: the operating system's id of this process (under
   Stage 1, Node's). `runSupported`'s doc: fails with `eco run is not supported on Windows yet` on
   Windows when `eco` was built with the CMake option `ECO_RUN_WINDOWS=OFF` (the default is ON),
   succeeds otherwise, and always succeeds in the JavaScript `eco` (M25, M31 U2). Update the
   module comment.
2. JavaScript (`eco-kernel/src/Eco/Kernel/NativeDriver.js`, after `_NativeDriver_lowerAndLinkBytes`):

   ```js
   var _NativeDriver_runJit = F5(function (optLevel, mlirPath, programName, cacheDir, guestArgs) {
       return __Scheduler_binding(function (callback) {
           callback(__Scheduler_fail(
               'Eco.NativeDriver.runJit is not available in the JS bootstrap; the program\'s MLIR is at ' + mlirPath));
       });
   });

   var _NativeDriver_processId = __Scheduler_binding(function (callback) {
       callback(__Scheduler_succeed(process.pid));
   });

   // Succeeds on every platform: eco run is enabled on Windows by default (M31 U2), and the
   // runJit above is a stub everywhere, so there is nothing to refuse here.
   var _NativeDriver_runSupported = __Scheduler_binding(function (callback) {
       callback(__Scheduler_succeed(__Utils_Tuple0));
   });
   ```

   The header comment's import list already has `binding`, `succeed`, `fail` and `Tuple0`
   (`NativeDriver.js:1-4`); update the file comment (three new entries; what each does in JS).
   `F5` is the Elm runtime's arity helper, as `F6` for `lowerAndLink`'s twin (`NativeDriver.js:13`)
   and `F2` for `lowerAndLinkBytes`'s (`:20`); `system-kernel/src/Eco/Kernel/WebSocket.js` and
   `HttpServer.js` already use `F5`.
3. C++, `eco-kernel/src/eco-kernel/NativeDriver.cpp`. Add `#include
   "../../../runtime/src/platform/EcoRunLaunch.hpp"`, `<vector>`, and `<unistd.h>` (POSIX) or
   `<process.h>` (Windows). In the `extern "C"` block (`:22-28`) declare `eco_native_run_jit` with
   the signature of `EcoNativeAPI.h`. In the anonymous namespace:

   ```cpp
   // Runs eco_native_run_jit on `captured`, a tuple of the ( mlirPath, programName, cacheDir ) tuple
   // of Strings, the guest arguments (List String) and the optimisation level (an unboxed Int).
   // Returns only when eco-run could not be started: the Task fails.
   HPointer runJitBody(HPointer captured) {
       HPointer stringsHP, guestHP;
       int64_t optLevel;
       {
           Tuple3 *t = static_cast<Tuple3 *>(Elm::Allocator::resolveFast(captured));
           stringsHP = t->a.p;
           guestHP = t->b.p;
           optLevel = t->c.i;
       }
       std::string mp, pn, cd;
       {
           Tuple3 *strs = static_cast<Tuple3 *>(Elm::Allocator::resolveFast(stringsHP));
           HPointer a = strs->a.p, b = strs->b.p, c = strs->c.p;
           mp = toString(Export::encode(a));     // toString and listToStringVector do not
           pn = toString(Export::encode(b));     // allocate on the Elm heap (KernelHelpers.hpp)
           cd = toString(Export::encode(c));
       }
       std::vector<std::string> guest = listToStringVector(Export::encode(guestHP));
       std::vector<const char *> guestC;
       for (auto &g : guest) guestC.push_back(g.c_str());
       char err[4096] = {0};
       int rc = eco_native_run_jit(mp.c_str(), pn.c_str(), cd.c_str(), static_cast<int>(optLevel),
                                   guestC.data(), guestC.size(), err, sizeof err);
       if (err[0]) return failString(err);
       if (rc == -1)
           return failString("this program does not link the native driver "
                             "(EcoNativeDriverStatic), so it cannot start eco-run");
       return failString("eco-run could not be started (rc=" + std::to_string(rc) + ")");
   }

   HPointer processIdBody(HPointer /*unit*/) {
   #if defined(_WIN32)
       return succeedInt(static_cast<int64_t>(::_getpid()));
   #else
       return succeedInt(static_cast<int64_t>(::getpid()));
   #endif
   }

   // M25, M31 U2: fails where `eco run` is refused (Windows built with ECO_RUN_WINDOWS=OFF).
   HPointer runSupportedBody(HPointer /*unit*/) {
       if (const char *why = eco::platform::runUnsupportedHere()) return failString(why);
       return succeedUnit();
   }
   ```

   After `lowerAndLinkBytes`:

   ```cpp
   uint64_t runJit(int64_t optLevel, uint64_t mlirPath, uint64_t programName,
                   uint64_t cacheDir, uint64_t guestArgs) {
       HPointer mlirPathHP = Export::decode(mlirPath);
       HPointer programNameHP = Export::decode(programName);
       HPointer cacheDirHP = Export::decode(cacheDir);
       HPointer guestArgsHP = Export::decode(guestArgs);
       Elm::StackRootGuard g(&mlirPathHP, &programNameHP, &cacheDirHP, &guestArgsHP);
       HPointer strings = Elm::alloc::tuple3(
           Elm::alloc::boxed(mlirPathHP), Elm::alloc::boxed(programNameHP),
           Elm::alloc::boxed(cacheDirHP), 0);
       Elm::StackRootGuard gt(&strings);
       // Slot kinds, 2 bits per field from bit 0 (Heap.hpp tupleFieldKind): fields a and b boxed
       // (0), field c an unboxed Int (kind 1), so the mask is 1 << 4.
       HPointer payload = Elm::alloc::tuple3(
           Elm::alloc::boxed(strings), Elm::alloc::boxed(guestArgsHP),
           Elm::alloc::unboxedInt(optLevel), 0x10);
       return Export::encode(Eco::Kernel::makeBinding<runJitBody>(payload));
   }

   uint64_t processId() {
       return Export::encode(Eco::Kernel::makeBinding<processIdBody>(Elm::alloc::unit()));
   }

   uint64_t runSupported() {
       return Export::encode(Eco::Kernel::makeBinding<runSupportedBody>(Elm::alloc::unit()));
   }
   ```

   (Pattern: `lowerAndLink`, `NativeDriver.cpp:105-122`; `GC.cpp` `minorGC` for the zero-argument
   form. `StackRootGuard` takes the addresses of every value that must survive the next
   allocation, as `:111` and `:115` do. Do **not** copy `lowerAndLink`'s mask `0x7` for unboxed
   Ints: see "Current state", "The kernel entry today".) `NativeDriver.hpp`: declare the three with doc comments in
   the style of `lowerAndLink`'s (`:24-34`), and update the file comment.
4. `NativeDriverExports.cpp`, after `Eco_Kernel_NativeDriver_lowerAndLinkBytes`:

   ```cpp
   HPtr Eco_Kernel_NativeDriver_runJit(int64_t optLevel, HPtr mlirPath, HPtr programName,
                                       HPtr cacheDir, HPtr guestArgs) {
       ECO_KERNEL_GUARD(
           return HPtr::fromBits(NativeDriver::runJit(
               optLevel, mlirPath.toBits(), programName.toBits(), cacheDir.toBits(),
               guestArgs.toBits()));
       )
   }

   HPtr Eco_Kernel_NativeDriver_processId() {
       ECO_KERNEL_GUARD( return HPtr::fromBits(NativeDriver::processId()); )
   }

   HPtr Eco_Kernel_NativeDriver_runSupported() {
       ECO_KERNEL_GUARD( return HPtr::fromBits(NativeDriver::runSupported()); )
   }
   ```

   `KernelExports.h`: the three declarations with `///` doc comments after
   `Eco_Kernel_NativeDriver_lowerAndLinkBytes` (`:190`), and the section comment (`:173-181`)
   mentions `eco_native_run_jit` and its stand-in.
5. `Visibility.elm:336`: `( "NativeDriver", [ "lowerAndLink", "processId", "runJit", "runSupported" ] )`
   (the lists are in alphabetical order).
6. CSV rows after line 13 (`design_docs/elm_kernel_functions.csv`), same columns as rows 12-13;
   `<line>` is the line of each export in `NativeDriverExports.cpp` after the edit:
   `eco/kernel,Eco.Kernel.NativeDriver.processId,yes,eco/kernel,Transparent,,eco-kernel/src/eco-kernel/NativeDriverExports.cpp:<line>,"NativeDriver.cpp processIdBody: succeedInt of the process id; no arguments."`,
   `eco/kernel,Eco.Kernel.NativeDriver.runJit,yes,eco/kernel,Transparent,,eco-kernel/src/eco-kernel/NativeDriverExports.cpp:<line>,"NativeDriver.cpp: the level (an unboxed Int), three Strings and a List String copied out before eco_native_run_jit; replaces the process or fails with a String."` and
   `eco/kernel,Eco.Kernel.NativeDriver.runSupported,yes,eco/kernel,Transparent,,eco-kernel/src/eco-kernel/NativeDriverExports.cpp:<line>,"NativeDriver.cpp runSupportedBody: succeeds Unit, or fails with a String on Windows without ECO_RUN_WINDOWS (M25). The JS twin always succeeds."`.

Check: `cmake --build build --target guida` (Stage 1 links the twins, stock `elm make`);
`cmake --build build --target EcoKernel_NativeDriver ecoc test stress-test` (the table of 03 now
references the new exports, and the stub of step 4 satisfies `eco_native_run_jit` in the three
JIT hosts); `cmake --build build --target check-jit-symbols 2>&1 | tee /tmp/eco-run-05-s5.txt`
reports no failure; `sh test/scripts/check-eco-kernel-guard.sh /work`,
`sh test/scripts/check-kernel-abi-bool.sh /work`, `sh test/scripts/check-kernel-c-symbols.sh /work`
and `python3 test/scripts/check-kernel-alias-arity.py /work` all exit 0.

### Step 6. `Make`: the `Run` output, the hand-off file and the launch

Files: `compiler/src/Terminal/Make.elm`, `compiler/src/Builder/Reporting/Exit.elm`.
(`Builder/Eco/Config.elm` and `Compiler/Config.elm` are not touched: the eager draft's
`--split-codegen` bound is dropped, see "`--split-codegen` and `--parallel-opt` under `eco run`".)

1. `Exit.elm`: add `MakeRunNoMain ModuleName.Raw` and `MakeCannotRun FilePath String` to
   `type Make`, its doc comment and `makeToReport`:

   ```elm
   MakeRunNoMain name ->
       Help.report "NO MAIN"
           Nothing
           ("To run a program, I need the file I am given to define `main`, and module "
               ++ name ++ " does not."
           )
           [ "Add a `main`, for example `main = System.simpleProgram (\\env -> ...)` from eco/system, or a `Platform.worker`. To check only that this module compiles, use `eco make --output=/dev/null`." |> D.reflow ]

   MakeCannotRun mlirPath message ->
       Help.report "CANNOT RUN"
           Nothing
           "I compiled the program, but I could not start eco-run, the program that runs it:"
           [ D.fromChars message |> D.red |> D.indent 4
           , ("The compiled program is kept at " ++ mlirPath ++ ". eco-run is installed beside eco; to use another one, set the ECO_RUN environment variable to its path.") |> D.reflow
           ]
   ```

2. (Removed in the lazy rewrite: the `--split-codegen` bound.)
3. `Make.elm`:
   - Expose `Output(..)`; add `| Run (List String)` (doc: the guest's arguments).
   - `shouldUseTypedOpt`: `Just (Run _) -> True`.
   - `runHelp`: `registryPolicy` is `ForceRefresh` with `--refresh-registry`, else `NormalQuiet`
     when `flagsData.output` is `Just (Run _)`, else `Normal`.
   - Thread `Maybe Eco.NativeDriver.Launch` (import `Eco.NativeDriver exposing (Cache(..))`)
     through `runWithStyle`, `runWithRoot`, `runHelp`, `runHelpWithScope`, `loadDetailsAndBuild`,
     `buildWithDetails`, `handleArtifacts`: each `()` result becomes `Maybe Eco.NativeDriver.Launch`
     paired with the settings, i.e. the threaded type is
     `Maybe ( Eco.NativeDriver.Settings, Eco.NativeDriver.Launch )`. In `buildWithDetails` the `[]`
     branch ends `|> Task.map (\_ -> Nothing)`; in `handleArtifacts` every existing branch ends
     `|> Task.map (\() -> Nothing)` (`DevNull`: `Task.succeed Nothing`), and
     `Just (Run guestArgs) -> handleRunOutput ctx guestArgs artifacts`.
   - `BuildContext` (`Make.elm:271-285`) gains two last fields, `paths : List String` (the paths
     as typed, for the guest's argv[0]) and `noCache : Bool`. Its one construction, positional, at
     `Make.elm:355` appends `paths noCache`; both are already parameters of `buildWithDetails`
     (`:351`).
   - `handleRunOutput`:

     ```elm
     handleRunOutput : BuildContext -> List String -> Build.Artifacts -> Task Exit.Make (Maybe ( Eco.NativeDriver.Settings, Eco.NativeDriver.Launch ))
     handleRunOutput ctx guestArgs artifacts =
         case getNoMains artifacts of
             [] ->
                 let
                     (NE.Nonempty rootModuleName _) =
                         Build.getRootNames artifacts

                     stuff : FilePath
                     stuff =
                         Stuff.stuffWithBuildDir ctx.root ctx.maybeBuildDir
                 in
                 Task.io Eco.NativeDriver.processId
                     |> Task.andThen
                         (\pid ->
                             let
                                 mlirPath : FilePath
                                 mlirPath =
                                     stuff ++ "/build/eco-run-" ++ rootModuleName ++ "-" ++ String.fromInt pid ++ ".mlir"

                                 launch : Eco.NativeDriver.Launch
                                 launch =
                                     { mlirPath = mlirPath
                                     , programName = List.head ctx.paths |> Maybe.withDefault mlirPath
                                     , cache = if ctx.noCache then NoCache else CacheIn (stuff ++ "/jit-cache")
                                     , guestArgs = guestArgs
                                     }
                             in
                             Task.io (Utils.dirCreateDirectoryIfMissing True (stuff ++ "/build"))
                                 |> Task.andThen
                                     (\_ ->
                                         Generate.writeMonoMlirStreamingBytecode ctx.debugPolicy ctx.ecoConfig
                                             ctx.stats ctx.root ctx.maybeBuildDir ctx.localPackage ctx.details
                                             artifacts mlirPath
                                             |> Task.mapError Exit.MakeBadGenerate
                                     )
                                 |> Task.map (\_ -> Just ( nativeSettings ctx.ecoConfig.native, launch ))
                         )

             name :: _ ->
                 Task.throw (Exit.MakeRunNoMain name)
     ```

     (`Task` here is `Utils.Task.Extra`, as in `handleElfOutput`; use the same helpers it uses for
     `io`, `throw` and `mapError`.) Doc: no pre-link collection, because the process is replaced;
     the file name carries the pid (M5).
   - `getStyle : Maybe ReportType -> Maybe Output -> Task Never Reporting.Style`: `Json` for
     `Just Json`; `Reporting.quiet` for `Just (Run _)`; `Reporting.terminal` otherwise.
   - `run` and `startProgram`:

     ```elm
     run : List String -> Flags -> Task Never ()
     run paths ((Flags flagsData) as flags) =
         FEStats.init flagsData.stats
             |> Task.andThen
                 (\stats ->
                     getStyle flagsData.report flagsData.output
                         |> Task.andThen
                             (\style ->
                                 runWithStyle paths flags stats style
                                     |> Task.andThen
                                         (\maybeLaunch ->
                                             FEStats.finalize stats
                                                 |> Task.andThen (\_ -> FEStats.prettyPrint stats)
                                                 |> Task.andThen (\_ -> startProgram style maybeLaunch)
                                         )
                             )
                 )


     {-| Hands a built program to eco-run, which replaces this process; returns
     only to report that eco-run could not be started. Does nothing without one.
     -}
     startProgram : Reporting.Style -> Maybe ( Eco.NativeDriver.Settings, Eco.NativeDriver.Launch ) -> Task Never ()
     startProgram style maybeLaunch =
         case maybeLaunch of
             Just ( settings, launch ) ->
                 Reporting.attemptWithStyle style
                     Exit.makeToReport
                     (Eco.NativeDriver.runJit settings launch
                         |> Task.mapError (Exit.MakeCannotRun launch.mlirPath)
                         |> Task.map never
                         |> Task.run
                     )

             Nothing ->
                 Task.succeed ()
     ```

   - Update the module comment and the `Output`, `SettingsMode`, `shouldUseTypedOpt` docs.

Write the step's test row ("Tests": the `MakeModeTest` `run` output). Check: `cmake --build build --target
eco-boot`; `cmake --build build --target elm-tests 2>&1 | tee /tmp/elm-tests-05-s6.txt` has no
failure, the new rows included. (`MakeModeTest.elm` matches on `Make.Run`, which this step
exposes.)

### Step 7. `Terminal.Run` and the `run` command

Files: new `compiler/src/Terminal/Run.elm`, `compiler/src/Terminal/Main.elm`.

**Re-run `cmake --preset build` before the first build of this step**: `Run.elm` is a new file and
the compiler's Elm sources are globbed at configure time without `CONFIGURE_DEPENDS`
(`compiler/CMakeLists.txt:151-153`). Without the reconfigure the first build still happens (because
`Main.elm` changed), but later edits to `Run.elm` alone rebuild nothing.

1. `Terminal.Run` (module comment: what is accepted, the split at `--`, which `make` flags are not
   accepted, the `--no-cache` extension):

   ```elm
   module Terminal.Run exposing (errorNote, flags, parse)

   import System.IO exposing (FilePath)
   import Terminal.Make as Make
   import Terminal.Terminal as Terminal
   import Terminal.Terminal.Chomp as Chomp
   import Terminal.Terminal.Helpers as Terminal
   import Terminal.Terminal.Internal as Internal


   flags : Internal.Flags
   flags =
       Terminal.flags
           |> Terminal.more (Terminal.onOff "debug" "With --optimize, allow uses of `Debug` in the program.")
           |> Terminal.more (Terminal.onOff "optimize" "Build in optimized mode instead of dev mode: slower to compile, faster to run. Refuses uses of `Debug` unless --debug is also given.")
           |> Terminal.more (Terminal.flag "builddir" Make.buildDir "Specify a subdirectory under eco-stuff/<version>/ for build artifacts. Dev-mode builds keep theirs in its dev/ folder, so the name dev is reserved.")
           |> Terminal.more (Terminal.flag "local-package" Make.localPackage "Resolve a package dependency from a local filesystem path (e.g. eco/kernel=../eco-kernel). May be given more than once.")
           |> Terminal.more (Terminal.flag "config" Make.configFlag "Path to an eco-config.json with tunable compiler settings (default: eco-config.json beside elm.json).")
           |> Terminal.more (Terminal.onOff "stats" "Print front-end timing stats to stderr before the program starts.")
           |> Terminal.more (Terminal.onOff "no-cache" "Write no per-module caches (.eci/.eco/.ecot) or build state (d.dat), and keep no compiled-program cache for eco-run.")
           |> Make.addSettingFlags


   parse : List String -> Result Internal.Error ( FilePath, Make.Flags )
   parse chunks =
       let
           ( compilerArgs, guestArgs ) =
               Terminal.splitAtSeparator chunks
       in
       Chomp.chomp Nothing
           (Chomp.expandShortFlags Make.shortFlags compilerArgs)
           [ Chomp.chompExactly
               (Chomp.pure identity
                   |> Chomp.andThen
                       (\func ->
                           Chomp.chompArg (List.length compilerArgs) Terminal.elmFile Terminal.parseElmFile
                               |> Chomp.map func
                       )
               )
           ]
           (Chomp.pure
               (\debug_ optimize_ buildDir_ localPackage_ configPath_ stats_ noCache_ settings_ ->
                   Make.Flags
                       { debug = debug_, optimize = optimize_, withSourceMaps = False
                       , output = Just (Make.Run guestArgs), report = Nothing, docs = Nothing
                       , showPackageErrors = False, buildDir = buildDir_, kernelPackage = Nothing
                       , localPackage = localPackage_, textMlir = False, refreshRegistry = False
                       , configPath = configPath_, stats = stats_, noCache = noCache_
                       , settings = settings_
                       }
               )
               |> Chomp.apply (Chomp.chompOnOffFlag "debug")
               |> Chomp.apply (Chomp.chompOnOffFlag "optimize")
               |> Chomp.apply (Chomp.chompNormalFlag "builddir" Make.buildDir Make.parseBuildDir)
               |> Chomp.apply (Chomp.chompRepeatableFlag "local-package" Make.localPackage Make.parseLocalPackage)
               |> Chomp.apply (Chomp.chompNormalFlag "config" Make.configFlag Make.parseConfig)
               |> Chomp.apply (Chomp.chompOnOffFlag "stats")
               |> Chomp.apply (Chomp.chompOnOffFlag "no-cache")
               |> Chomp.apply Make.settingsChomper
               |> Chomp.andThen (\value -> Chomp.checkForUnknownFlags flags |> Chomp.map (\_ -> value))
           )
           |> Tuple.second


   {-| The note for an error that suggests a program argument given without `--`. -}
   errorNote : Internal.Error -> List String
   errorNote err =
       let
           note =
               [ "Arguments for the program go after --, for example: eco run src/Main.elm -- --verbose input.txt" ]
       in
       case err of
           Internal.BadFlag (Internal.FlagUnknown _ _) ->
               note

           Internal.BadArgs argErrors ->
               if List.any isExtras argErrors then note else []

           _ ->
               []
   ```

   with

   ```elm
   isExtras : Internal.ArgError -> Bool
   isExtras argError =
       case argError of
           Internal.ArgExtras _ ->
               True

           _ ->
               False
   ```

   (The aliases are `Main.elm`'s (`Main.elm:41-46`): `Terminal` names both `Terminal.Terminal`
   (`flags`, `more`, `flag`, `onOff`, `splitAtSeparator`) and `Terminal.Terminal.Helpers`
   (`elmFile`, `parseElmFile`); the names do not overlap, as `Main.elm` shows. `FilePath` is
   `System.IO`'s, as in `Make.elm:112`.)
2. `Main.elm`: add `Terminal.enabled run` after `Terminal.enabled make` (`:73`); update the module
   comment's command list (`:18-20`); add the command:

   ```elm
   run : Terminal.Command
   run =
       let
           summary =
               "Compile an Elm program and run it at once, without writing an executable. Arguments after -- go to the program."

           details =
               "The `run` command compiles an Elm program and runs it in memory:\n\n    eco run <elm-file> [flags] [-- <program arguments>]"

           example =
               stack
                   [ reflow "For example:"
                   , D.green (D.fromChars "eco run src/Main.elm") |> D.indent 4
                   , reflow "This compiles src/Main.elm in dev mode, which compiles fastest, and runs it. The program's output, input, exit status and signals are its own: eco prints nothing of its own unless compiling fails, apart from one line on stderr when packages have to be downloaded."
                   , D.green (D.fromChars "eco run src/Main.elm --optimize -- input.txt --verbose") |> D.indent 4
                   , reflow "This builds in optimized mode, which builds the fastest program and refuses uses of `Debug` (add --debug to allow them), and runs it with the arguments input.txt and --verbose. Everything after -- goes to the program, flags included. Settings in eco-config.json, ECO_* variables or flags override either mode's defaults, as for `eco make`; ECO_* runtime variables apply to the compiler too, which runs first."
                   , reflow "The program sees the .elm path as its first argument and eco-run as its applicationPath, so it cannot start itself again; build it with `eco make` for that."
                   , reflow "eco-run compiles each part of the program to machine code the first time it is called, at the level --opt-level gives. --split-codegen and --parallel-opt apply to `eco make` only; `eco run` accepts and ignores them."
                   ]
       in
       Terminal.Command
           { name = "run"
           , summary = Terminal.Common summary
           , details = details
           , example = example
           , args = Terminal.require1 Terminal.elmFile
           , flags = Run.flags
           , run =
               \chunks ->
                   case Run.parse chunks of
                       Ok ( path, flags ) ->
                           Ok (refuseOrRun path flags)

                       Err err ->
                           Ok (Error.exitWithErrorNote err (Run.errorNote err))
           }
   ```

   and, below it (M25: the refusal comes before anything is read or built):

   ```elm
   {-| Runs `eco run` on `path`, or, where `eco run` is not supported (Windows,
   when built with ECO_RUN_WINDOWS=OFF), writes the reason to stderr and exits 1.
   -}
   refuseOrRun : String -> Make.Flags -> Task Never ()
   refuseOrRun path flags =
       Eco.NativeDriver.runSupported
           |> Task.map (\() -> Nothing)
           |> Task.onError (\reason -> Task.succeed (Just reason))
           |> Task.andThen
               (\refusal ->
                   case refusal of
                       Nothing ->
                           Make.run [ path ] flags

                       Just reason ->
                           IO.writeLn IO.stderr reason
                               |> Task.andThen (\_ -> Exit.exitFailure)
               )
   ```

   Imports to add to `Main.elm`: `import Eco.NativeDriver`, `import Terminal.Run as Run`,
   `import Terminal.Terminal.Error as Error`. `Task` is elm/core's (`Main.elm:36`), `IO` is
   `System.IO` (`:35`, `IO.writeLn` as `Terminal/Terminal/Error.elm` uses it), `Exit` is
   `System.Exit` (`:34`, `exitFailure : Task Never a`, `System/Exit.elm:72`).

Write `compiler/tests/Terminal/RunArgsTest.elm` ("Tests"). Check: `cmake --preset build`, then
`cmake --build build --target eco-boot` and `cmake --build build --target guida`; the single-file
elm-test command of "Tests" on `tests/Terminal/RunArgsTest.elm` passes every row; by hand,
`node compiler/bin/index.js run --help 2>&1 | head -5` shows the `eco run <elm-file> [flags] [--
<program arguments>]` line. The Stage 1 test runs in step 8, which defines its target.

### Step 8. CMake: `eco` brings `eco-run` along; the test targets

Files: `compiler/CMakeLists.txt`, top-level `CMakeLists.txt`.

1. After `eco_apply_unified_link(eco-quick)` (`compiler/CMakeLists.txt:1163`):

   ```cmake
   # `eco run` starts eco-run (plans/eco-run-jit-09-cli.md); building eco builds it too, so the
   # build-tree path baked into EcoBootConfig.h exists.
   if(TARGET eco-run)
       add_dependencies(eco eco-run)
       add_dependencies(eco-quick eco-run)
   endif()
   ```

2. Top level, after 07's `run-eco-run-tests` block (which follows `run-driver-cli-tests`,
   `CMakeLists.txt:1777-1789` today):

   ```cmake
   # run-eco-run-front-tests: `eco run` through Stage 1 up to the hand-over, which the JS stub
   # refuses, then the written MLIR through eco-run itself (plans/eco-run-jit-09-cli.md).
   if(NOT WIN32 AND TARGET guida)
       if(TARGET eco-run)
           set(_eco_run_front_bin "ECO_RUN_BIN=$<TARGET_FILE:eco-run>")
           set(_eco_run_front_deps guida eco-run)
       else()
           set(_eco_run_front_bin "ECO_RUN_BIN=")
           set(_eco_run_front_deps guida)
       endif()
       add_custom_target(run-eco-run-front-tests
           COMMAND ${CMAKE_COMMAND} -E env
               GUIDA_JS_PATH=${CMAKE_BINARY_DIR}/compiler/build-xhr/bin/guida.js
               ECO_BUILD_DIR=${CMAKE_BINARY_DIR} ${_eco_run_front_bin}
               ${NODE_EXECUTABLE} --test ${CMAKE_SOURCE_DIR}/test/scripts/eco-run-front.test.js
           DEPENDS ${_eco_run_front_deps}
           COMMENT "Running the eco run front-end tests (Stage 1 + eco-run)"
           USES_TERMINAL)
   endif()
   ```

   Add `run-eco-run-front-tests` to `full` after `run-compiler-io-tests` (inside `_full_js_e2e`,
   top-level `CMakeLists.txt:1793-1795`), guarded by `if(TARGET run-eco-run-front-tests)`:
   define `_full_eco_run_front` as `COMMAND ${CMAKE_COMMAND} --build ${CMAKE_BINARY_DIR} --target
   run-eco-run-front-tests` when the target exists (empty otherwise) and append it to
   `_full_js_e2e`.
3. `compiler/CMakeLists.txt`, inside the `NOT ECO_FRONTEND_ONLY` block, directly before
   `add_custom_target(bootstrap` (`:1249`), where both `eco` (`:1093`) and `eco-run` (added
   earlier from `runtime/src/codegen`) are known:

   ```cmake
   # run-eco-run-cli-tests: `eco run` through the bootstrapped native eco (Stage 9) and eco-run
   # (test/scripts/check-eco-run-cli.sh, plans/eco-run-jit-09-cli.md). Not in `full`: building eco
   # runs the bootstrap chain, so this target does not depend on eco; `bootstrap` runs it as its
   # last step. ECO_RUN_CLI_ECO=<path> tests another eco (eco-quick).
   set(_bootstrap_eco_run_cli)
   if(NOT WIN32 AND TARGET eco-run)
       add_custom_target(run-eco-run-cli-tests
           COMMAND sh ${CMAKE_SOURCE_DIR}/test/scripts/check-eco-run-cli.sh
               ${CMAKE_SOURCE_DIR} ${CMAKE_BINARY_DIR} $<TARGET_FILE:eco-run> $<TARGET_FILE:eco>
           DEPENDS eco-run
           COMMENT "Running the eco run command-line checks (native eco)"
           USES_TERMINAL)
       set(_bootstrap_eco_run_cli
           COMMAND ${CMAKE_COMMAND} --build ${CMAKE_BINARY_DIR} --target run-eco-run-cli-tests)
   endif()
   ```

   and in `add_custom_target(bootstrap ...)` add `${_bootstrap_eco_run_cli}` after the
   `COMMAND ${PYTHON3_EXECUTABLE} ${MLIR_TIMING_SCRIPT} ${MLIR_TIMING_ARGS}` line. Extend the
   comment above `bootstrap` (`:1245-1248`): "then runs `run-eco-run-cli-tests` (the one test step
   of `bootstrap`; plans/eco-run-jit-09-cli.md)". `bootstrap` still runs only on the user's go.

Check: `cmake --preset build`; `cmake --build build --target help | grep -c -E
'run-eco-run-(front|cli)-tests'` prints 2; `cmake --build build --target run-eco-run-front-tests
2>&1 | tee /tmp/eco-run-front.txt` reports every test `ok` and `# fail 0`
(`grep -E '^# (pass|fail)' /tmp/eco-run-front.txt`).

### Step 9. Tests

Each test file is written in the step it checks: `SplitAtSeparatorTest.elm` in step 1; the
`MakeModeTest` row in step 6; `RunArgsTest.elm` in step 7
(it imports `Terminal.Run`); the C++ tests in step 3; `eco-run-front.test.js` in step 8 (its
target); `check-eco-run-cli.sh` last, here. The native script cannot run without a bootstrapped
`eco` (Stage 9); its check is `bootstrap`, on the user's go, or, with an `eco` from an earlier
bootstrap that already has this plan's changes, `ECO_RUN_CLI_ECO=<that eco> cmake --build build
--target run-eco-run-cli-tests 2>&1 | tee /tmp/eco-run-cli.txt` (every line `PASS`, `grep -c
'^FAIL'` 0). Without such an `eco`, record the script as `not evaluated` and say so in the commit
message.

### Step 10. Invariant and documents

As listed in "Invariants and documentation".

Check: `grep -c ';ExecHandOver;' design_docs/invariants.csv` is 1 (M1: grep the name, not the id);
`awk -F';' '/;ExecHandOver;/ {print NF}' design_docs/invariants.csv` prints 6. If `SYS_010` is
already taken when this plan lands, take the next free `SYS_` number and update this plan's text.

### Step 11. Plan status and the index row

When the work has landed: this file's front matter becomes `status: done` (or `partial` with
`remaining: "..."`, for example "run-eco-run-cli-tests not evaluated: no bootstrap") and
`updated: <date>`; in `plans/eco-run-jit.md` Part 4, row 09's scope cell gains "Landed <date>"
and, when partial, what remains.

### Step 12. Commit message

Write the message to `/work/commit.txt` following `GITSTYLE.md`: a subject such as
`eco run: compile a program and hand it to eco-run`, a body that lists the command, the quiet
style, the hand-off file, the launcher and exec hand-over (SYS_010 ExecHandOver), the Windows
launcher, `ECO_RUN_WINDOWS` (default ON) and the refusal when it is OFF, that only `-O` reaches
`eco-run` (it lowers lazily; `--split-codegen` and `--parallel-opt` are ignored by `eco run`), and
the tests, and which suites were
run. No `Co-Authored-By`, `Claude-Session` or "Generated with" line (CLAUDE.md). Do not commit
(git runs on the host).
## Tests

### elm-tests (target `elm-tests`)

All: `cmake --build build --target elm-tests 2>&1 | tee /tmp/elm-tests-05.txt`. One file:

```
cd /work/compiler && env PATH=/work/build/toolchain/bin:$PATH \
  /work/build/toolchain/bin/elm-test-rs --project /work/build/compiler/build-xhr \
  --compiler scripts/elm-stock-post-processed --fuzz 1 tests/Terminal/RunArgsTest.elm \
  2>&1 | tee /tmp/run-args-test.txt
```

New `compiler/tests/Terminal/RunArgsTest.elm` (picked up by the `CONFIGURE_DEPENDS` glob,
`compiler/CMakeLists.txt:192`; module comment as in `MakeSettingFlagsTest.elm`). `FlagsData` holds
functions, so tests compare fields, never whole records. The `split:` and `help` rows live in
`SplitAtSeparatorTest.elm` (step 1); the others in `RunArgsTest.elm` (step 7).

| test | input | expected |
|---|---|---|
| split: none | `[]` / `["a"]` | `([], [])` / `(["a"], [])` |
| split: at first `--` | `["a", "--", "b"]` | `(["a"], ["b"])` |
| split: later `--` and empty kept | `["a", "--", "--", "-x", ""]` | `(["a"], ["--", "-x", ""])` |
| split: bare `--` | `["--"]` | `([], [])` |
| help before `--` | `wantsHelp ["Main.elm", "--help"]` | `True` |
| help after `--` | `wantsHelp ["Main.elm", "--", "--help"]` | `False` |
| one file, dev | `["src/Main.elm"]` | `Ok`, path `src/Main.elm`, `debug False`, `optimize False`, output `Just (Make.Run [])` |
| guest flags untouched | `["src/Main.elm", "--optimize", "--", "--optimize", "-O3", "x"]` | `optimize True`; output `Run ["--optimize", "-O3", "x"]`; settings on `Config.default` keep `native.optLevel` 2 |
| `-O` before `--` | `["-O1", "src/Main.elm"]` | `native.optLevel` 1 |
| `--debug --optimize` | both | both `True` |
| `--no-cache` | `["src/Main.elm", "--no-cache"]` | `noCache True` |
| repeatable local package | two `--local-package` forms | two mappings in order |
| `--builddir=dev` refused | | `Err (BadFlag (FlagWithBadValue "builddir" "dev" _))` |
| `--output` refused | `["src/Main.elm", "--output=x"]` | `Err (BadFlag (FlagUnknown "--output=x" _))`; `errorNote` non-empty |
| `--report` refused | `["src/Main.elm", "--report=json"]` | `FlagUnknown` |
| split settings accepted | `["src/Main.elm", "--split-codegen=8", "--parallel-opt=dev"]` | `Ok`; the settings carry the values (`eco run` validates them as `make` does and ignores them later) |
| no file | `[]` | `Err (BadArgs _)`; `errorNote` empty |
| two files | `["a.elm", "b.elm"]` | `Err (BadArgs _)`; `errorNote` non-empty (`ArgExtras`) |
| only guest args | `["--", "x.elm"]` | `Err (BadArgs _)` |
| not an elm file | `["Main.js"]` | `Err (BadArgs _)` |

`compiler/tests/Terminal/MakeModeTest.elm`: add `( "run", Just (Make.Run []) )` to `outputs` and
make `isNative` true for `"run"`.

Existing suites that must stay green: all of `elm-tests`.

### C++ unit and exec tests (target `test`)

`test/platform/EcoRunLaunchTest.{hpp,cpp}`, the tables of step 3. Run:
`build/test/test --filter EcoRunLaunch 2>&1 | tee /tmp/eco-run-launch.txt`. `full` runs the `test`
binary, so the exec path (Linux) is covered by `full`.

### Stage 1 + `eco-run` test (target `run-eco-run-front-tests`, in `full`)

New `test/scripts/eco-run-front.test.js` (`node:test`, modelled on
`test/scripts/compiler-io.test.js`): projects in fresh `fs.mkdtempSync` directories under
`os.tmpdir()` (prefix `eco-run-front-`), run with
`spawnSync(process.execPath, [<repo>/compiler/bin/index.js, "run", ...])` (`compiler/bin/index.js`
reads `GUIDA_JS_PATH`). Every `run` passes
`--local-package=eco/system=<repo>/system-kernel`, as `compiler-io.test.js:51-56` does for
its probe. The `elm.json` the test writes:

```json
{
    "type": "application",
    "source-directories": [ "src" ],
    "elm-version": "0.19.1",
    "dependencies": {
        "direct": { "eco/system": "1.0.0", "elm/core": "1.0.5" },
        "indirect": {
            "elm/bytes": "1.0.8", "elm/file": "1.0.5", "elm/http": "2.0.0", "elm/json": "1.1.3",
            "elm/time": "1.0.0", "elm/url": "1.0.0", "elm/virtual-dom": "1.0.3"
        }
    },
    "test-dependencies": { "direct": {}, "indirect": {} }
}
```

(versions from `test/eco-system/elm.json`; the indirect set is `eco/system`'s dependencies,
`system-kernel/elm.json`, plus `elm/file`, which `elm/http` 2.0.0 needs). **Verify first**:
`ECO_HOME` stays the user's, so the package cache is shared with the other suites; if Stage 1
reports a missing or conflicting dependency for this `elm.json`, copy the exact `indirect` list
it asks for into the test and record it here. `ECO_RUN_BIN` names `eco-run` when the build has
it. `Hello.elm`, used by most cases:

```elm
module Hello exposing (main)

import Stream
import System


main : Platform.Program System.Environment () ()
main =
    System.simpleProgram (\env -> Stream.logLine "hello" env.stdout)
```

(the calls of `test/eco-system/src/ArgsTest.elm:25-37`, which prints with
`Stream.logLine <text> env.stdout`).

| case | program / command | asserts |
|---|---|---|
| hand-over reached, dev | `Hello.elm`; `run src/Hello.elm -- a` | status 1; stderr has `CANNOT RUN`, `not available in the JS bootstrap`, and the path of the kept file; **stdout empty**; exactly one file matching `eco-stuff/<v>/dev/build/eco-run-Hello-<digits>.mlir`, starting with `ML\xEFR`, and its path is the one in the report |
| optimized folder | same with `--optimize` | the file is under `eco-stuff/<v>/build/` |
| `Debug` refused | `DebugLog.elm`; `--optimize` | status 1; `DEBUG REMNANTS`; no hand-off file |
| `Debug` allowed | dev, and `--optimize --debug` | reaches `CANNOT RUN` |
| compile error | `Broken.elm` | status 1; `TYPE MISMATCH` on stderr; stdout empty; no hand-off file |
| no main | `NoMain.elm` | status 1; `NO MAIN` and `NoMain` on stderr |
| help | `run --help`; `run src/Hello.elm --help` | status 0; output has `eco run <elm-file> [flags] [-- <program arguments>]` and `--optimize` |
| guest `--help` | `run src/Hello.elm -- --help` | reaches `CANNOT RUN` |
| overview | `--help` | lists `run` with its summary |
| arguments | `run`; `run a.elm b.elm`; `run src/Hello.elm --verbose` | status 1; the last two print `Arguments for the program go after --` |
| eco-run end to end | when `ECO_RUN_BIN` is non-empty (always in `full`; `eco-run` is in ALL): run `$ECO_RUN_BIN -O0 --program-name=src/Hello.elm <kept file> -- x` | stdout `hello`, status 0. When `ECO_RUN_BIN` is empty the case fails with "ECO_RUN_BIN not set" unless `ECO_RUN_FRONT_SKIP_E2E=1` |

(The front test passes neither `--cache-dir` nor `--no-cache` to `eco-run`, so 13's cache
changes nothing in it. `ECO_RUN_FRONT_SKIP_E2E` is read by this test script only, never by
`eco` or `eco-run`.)

### Native command-line test (target `run-eco-run-cli-tests`, run by `bootstrap`)

New `test/scripts/check-eco-run-cli.sh <repo-root> <build-dir> <eco-run> <eco>`, in the style of
`check-driver-cli.sh`: `#!/bin/sh`, `set -eu` as its first command (13's step 8 inserts
`export ECO_RUN_CACHE=0` after it), `result <name> <xfail> <ok> <seen>` printing
`PASS`/`FAIL eco-run-cli/<name>`, `ulimit -c 0`, work dir `<build>/test/eco-run-cli`, wiped at
start, exit status 1 when any case failed. `ECO=${ECO_RUN_CLI_ECO:-<eco>}`; a missing `$ECO` fails
at once with a message naming it. Every `eco run` passes
`--local-package=eco/system=<repo-root>/system-kernel`. One project with the `elm.json` of the
Stage 1 test, sources written by the script:

- `Hello.elm`: logs `hello`.
- `Args.elm`: logs each element of `env.args` as `[<arg>]`, then `System.exitWithCode (List.length
  env.args)` (models: `test/eco-system/src/ArgsTest.elm`, `ExitWithCodeTest.elm`).
- `Cat.elm`: copies stdin lines to stdout with `Stream.readLine` (model: `StreamReadLineTest.elm`).
- `Sleep.elm`: `Process.sleep 60000`, then exit 0.
- `DebugLog.elm`, `Broken.elm`: as in the Stage 1 test.
- `spy.sh` (`#!/bin/sh`): writes `grep -E '^Sig(Blk|Ign):' /proc/$$/status` to `$SPY_OUT.sig`,
  then `exec python3 -I <dir>/spy.py "$@"`.
- `spy.py`: writes its argv (one per line) to `$SPY_OUT`, and to `$SPY_OUT.fd` every entry of
  `os.listdir('/proc/self/fd')` whose `os.readlink` succeeds (the listing's own descriptor is closed
  by then and drops out), then `os.execv(<eco-run>, [<eco-run>] + sys.argv[1:])`. The shell's own
  script descriptor is close-on-exec, so after `exec python3` the descriptors left are exactly what
  `eco` handed over.

Every `eco run` passes `--optimize` (plus `--debug` for `DebugLog.elm`), except the cases named
`dev-*` (CLAUDE.md "Build modes"; D2). The first case warms the package cache; its stderr may hold
the download line, so it asserts only stdout and status.

| case | command | asserts |
|---|---|---|
| warm | `eco run --optimize src/Hello.elm` | stdout exactly `hello\n`; status 0 |
| hello | same again | stdout `hello\n`; stderr empty (packages cached; no registry line under the quiet style); status 0 |
| dev-hello | `eco run src/Hello.elm` | stdout `hello\n`; `eco-stuff/<v>/dev/` exists |
| guest-args | `eco run --optimize src/Args.elm -- a --optimize -- "" -O3` | stdout `[src/Args.elm]`, `[a]`, `[--optimize]`, `[--]`, `[]`, `[-O3]`; status 6 |
| exit-status | `Args.elm`, no guest args | status 1 |
| stdin | `printf 'x\ny\n' \| eco run --optimize src/Cat.elm` | stdout `x\ny\n` |
| stdout-pipe | `eco run --optimize src/Hello.elm \| cat` | `hello`; output has no `Compiling`, `Success`, `Registry:` |
| compile-error | `ECO_RUN=spy.sh SPY_OUT=... eco run --optimize src/Broken.elm` | status 1; type error on stderr; `$SPY_OUT` absent |
| debug-refused | `ECO_RUN=spy.sh eco run --optimize src/DebugLog.elm` | status 1; `DEBUG REMNANTS`; `$SPY_OUT` absent |
| debug-allowed | `--optimize --debug`, and `dev-debug` with no flag | status 0; the `Debug.log` line on stderr |
| argv-contract | `ECO_RUN=spy.sh eco run --optimize src/Args.elm -- z` | `$SPY_OUT` lines: spy path, `-O2`, `--program-name=src/Args.elm`, `--cache-dir=<abs>/eco-stuff/<v>/jit-cache`, `--delete-input`, `<abs>/eco-stuff/<v>/build/eco-run-Args-<digits>.mlir`, `--`, `z` |
| no-cache-argv | same with `--no-cache` | `--no-cache` in place of `--cache-dir=...` |
| dev-argv | same without `--optimize` | `-O0`; cache dir `.../dev/jit-cache`; MLIR under `.../dev/build/` |
| settings-precedence | `ECO_OPT_LEVEL=1` → `-O1`; plus flag `-O3` → `-O3` | spy argv |
| split-ignored | `ECO_RUN=spy.sh ECO_SPLIT_CODEGEN=4 eco run --optimize --parallel-opt=dev --split-codegen=8 src/Args.elm` | status of the spy (0); `$SPY_OUT` has no line starting `--split`, `--parallel-opt`, `--jit-threads`, `--eager` or `--speculate` |
| handover-state | `ECO_RUN=spy.sh eco run --optimize src/Hello.elm` from the script, and a baseline `sh -c 'grep -E "^Sig(Blk|Ign):" /proc/$$/status'` run directly by the script | `$SPY_OUT.sig`'s `SigBlk` is 0 and its `SigIgn` equals the baseline's (eco's SIGPIPE ignore is undone, nothing else changed); `$SPY_OUT.fd` lists exactly `0 1 2` |
| delete-input | after `hello` | no `eco-run-Hello-*.mlir` left in `eco-stuff/<v>/build/` |
| stale-cleanup | create `eco-run-Hello-1.mlir` with `touch -d '2 days ago'` and `eco-run-Hello-2.mlir` now; run `hello` | `-1` removed, `-2` kept |
| not-found | `ECO_RUN=/nonexistent/eco-run eco run --optimize src/Hello.elm` | status 1; stderr has `CANNOT RUN`, `ECO_RUN`, `/nonexistent/eco-run` and the kept file's path, which exists |
| eco-run-failure | `ECO_RUN=<script: echo "eco-run: boom" >&2; exit 125>` | status 125; stderr exactly `eco-run: boom` (the process was replaced; no eco report) |
| eco-replaced | `eco run --optimize src/Sleep.elm & pid=$!`; poll up to 30 s until `readlink /proc/$pid/exe` ends with `/eco-run`; `ps -o pid= --ppid $pid` empty; `kill -TERM $pid; wait $pid` | the pid became `eco-run` with no child; status 143 (SIGTERM, default action re-raised by the stats handler where present) |

Note in the script: a background job of a non-interactive shell starts with SIGINT and SIGQUIT
ignored (POSIX), and `eco` passes that on, as a native executable would, so `eco-replaced` uses
SIGTERM; SIGINT cannot end such a job.

### Suites that must stay green

`elm-tests`; `test` (unit, incl. the new exec tests); `run-driver-cli-tests`;
`run-compiler-io-tests`; the `check-*` scripts of steps 4-5; on the user's go, `full` and
`bootstrap` (Stage 9b still self-compiles with the new `eco`).

## Acceptance criteria

- [ ] `eco --help` lists `run` under the common commands; `eco run --help` shows
      `eco run <elm-file> [flags] [-- <program arguments>]`, the examples and the flags above.
- [ ] `SplitAtSeparatorTest.elm`, `RunArgsTest.elm` and the new `MakeModeTest` row pass; no
      other elm-test changes result.
- [ ] `eco run` passes `eco-run` no `--split`, `--parallel-opt`, `--jit-threads`, `--eager` or `--speculate`
      (`argv full` unit row, `argv-contract` and `split-ignored` script cases).
- [ ] The JavaScript `runSupported` twin contains no `process.platform` test (it succeeds on
      every platform); the C++ one refuses only on Windows with `ECO_RUN_WINDOWS=OFF`.
- [ ] `build/test/test --filter EcoRunLaunch` passes, including `launch-exec-resets-signals`,
      `launch-exec-failure-restores` and the two refusal rows on Linux.
- [ ] `ecoc`, `test` and `stress-test` still link (03's weak stand-in), and `check-jit-symbols`
      passes.
- [ ] `run-eco-run-front-tests` passes in `full`, including the `eco-run` end-to-end case.
- [ ] With a bootstrapped `eco`, `run-eco-run-cli-tests` passes every case on Linux glibc
      (or is recorded `not evaluated` when no bootstrap was run).
- [ ] `eco run` writes nothing of its own to stdout; `eco make`'s stdout and stderr are unchanged.
- [ ] A compile error, a missing `main`, a refused `Debug` or an out-of-range setting exits 1 and
      starts no `eco-run`.
- [ ] `check-eco-kernel-guard.sh`, `check-kernel-abi-bool.sh`, `check-kernel-c-symbols.sh`,
      `check-kernel-alias-arity.py` are clean.
- [ ] Stage 9b (`eco` self-compiles to `eco-2`) still succeeds.
- [ ] `ECO_RUN_WINDOWS` appears in `cmake -LH build | grep -A1 ECO_RUN_WINDOWS` with default
      `ON`. Windows: with the default, `EcoRunLaunch.cpp` compiles and `eco run src/Hello.elm`
      builds the program and runs `eco-run.exe` through the spawn-wait-exit launcher, with the
      guest's exit code; with the option OFF, it prints exactly
      `eco run is not supported on Windows yet` and exits 1 before building. All are recorded as
      unverified when no Windows configuration is available (M31 U2, `windows-low-priority`).
- [ ] `grep -c ';ExecHandOver;' design_docs/invariants.csv` is 1; the documents below are updated.

## Invariants and documentation

Rows that constrain this work:

- SYS_007 (no `fork`; every child through `spawnChild`): the POSIX path execs in place and starts no
  child; the Windows path (with `ECO_RUN_WINDOWS=ON`, the default) uses `spawnChild`.
- SYS_008 (test children are spawned): the exec tests spawn the `test` binary.
- KERNEL_TASK_IO_001: `runJit`, `processId` and `runSupported` do their work inside their Task
  bindings.
- FORBID_IO_001: the three exports are single `ECO_KERNEL_GUARD` statements.
- REP_ABI_001 (via `check-kernel-abi-bool.sh`, `check-kernel-c-symbols.sh`): Ints as `int64_t`,
  values as `HPtr`, no C `bool`, C names with allowed prefixes.
- MONO_037: the kernels have no alias; they are called saturated at their reference's type.
- HEAP_007 (one mutator per process): the guest gets its own process image (D1).

Row to add (`design_docs/invariants.csv`, id from M1; six `;`-separated fields, no `;` or `|` in a
field):

```
SYS_010;Runtime;ExecHandOver;enforced;EXEC ONLY FOR eco run (plans/eco-run-jit-09-cli.md). The one production exec is eco::platform::replaceProcess (runtime/src/platform/EcoRunLaunch.hpp) called by eco_native_run_jit (runtime/src/codegen/EcoRunLaunch.cpp) from the kernel Eco.Kernel.NativeDriver.runJit, which Terminal.Make.run calls after every other step of the command: the background cache writes (Builder.BackgroundWriter.withScope) and the --stats report are finished first. The hand-off file is eco-run-<Root>-<pid>.mlir in the build dir, so concurrent runs never share one, and hand-off files of the same root older than a day are removed before the exec. Before the exec the C and C++ streams are flushed, the calling thread's signal mask is emptied and SIGPIPE is set to SIG_DFL (on macOS through posix_spawn with POSIX_SPAWN_SETEXEC and POSIX_SPAWN_CLOEXEC_DEFAULT). The environment, working directory, descriptors 0-2 and pid pass to eco-run, and every other descriptor the runtime and eco/system open is close-on-exec. On Windows, with the CMake option ECO_RUN_WINDOWS (default ON), an unverified launcher starts eco-run with spawnChild (SYS_007) in a kill-on-close Job, waits for it, and ends eco with eco_terminate_process and the child's code. With the option OFF eco run is refused before building (eco run is not supported on Windows yet, exit 1). Of the lowering options eco run passes eco-run only -O<n>: eco-run lowers each unit lazily on its own thread count (plans/eco-run-jit-05-lazy-engine.md), so --split-codegen and --parallel-opt are accepted by eco run and ignored. When the exec or spawn fails the mask and SIGPIPE are restored and eco reports CANNOT RUN with the kept file's path. Pinned by test/platform/EcoRunLaunchTest.cpp (launch-exec-resets-signals, launch-exec-failure-restores, the refusal rows) and test/scripts/check-eco-run-cli.sh (handover-state, argv-contract, eco-replaced).;runtime/src/platform/EcoRunLaunch.hpp
```

Documents and comments to update:

- `design_docs/theory/compiler/build-driver.md:116`: `Terminal/Main.elm`, `Terminal/Run.elm`,
  `Terminal/Make.elm` and the hand-over through `Eco.NativeDriver.runJit`.
- `eco-kernel/src/Eco/NativeDriver.elm` module comment; `NativeDriver.hpp` file comment;
  `KernelExports.h` NativeDriver section comment (`:173-181`); `Eco/Kernel/NativeDriver.js` file
  comment.
- `runtime/src/codegen/EcoNativeAPI.h` and `eco_native_stub.cpp` file comments (three functions).
- `compiler/src/Terminal/Main.elm`, `Terminal/Make.elm`, `Terminal/Terminal/Error.elm` module
  comments; `Builder/Reporting.elm` module comment (the fourth style, `Quiet`);
  `Builder/Deps/Registry.elm` `RegistryPolicy` and `post` docs (`:105-117`, `:384-387`).
- `runtime/src/codegen/CMakeLists.txt:779-796` (the `EcoNativeDriverStatic` comment).
- `runtime/src/allocator/GCStats.hpp:744-756` (`ECO_GC_EVENT_LOG`: close-on-exec; contents of a
  process replaced by `eco run` are lost).
- `docs/options.md`: a row for the CMake option `ECO_RUN_WINDOWS` (default ON; M31 U2) in the
  build-time table, next to `ECO_KERNEL_DEBUG` (`:448`).
- For 15's user page (not written here): Windows is enabled with the known GC-walk defect
  (M31 U2) and refused only by a build with `ECO_RUN_WINDOWS=OFF`; the `--` rule; dev/optimized; `ECO_RUN`; `ECO_*` runtime
  variables also apply to the compile; argv[0] and `applicationPath`; no self-re-execution.

## Risks and fallbacks

| risk | how it shows | what to do |
|---|---|---|
| `posix_spawn(SETEXEC)` misbehaves on macOS | `hello` or `handover-state` fails on macOS | fall back to `execv` with the Linux resets, plus an explicit close of descriptors 3 and up (`closefrom`-style loop) before it |
| a thread of `eco` writes to stdout during the exec | stray bytes before the guest's output | none known (Elm writes are synchronous; the quiet style starts no worker); `stdout-pipe` would show it |
| `eco` consumed stdin | `stdin` case loses lines | the compiler reads stdin only in `Reporting.ask`, which `run` never reaches |
| no progress while compiling a big project | users think `eco run` hangs | one download line covers the slowest first-run case (M10); full progress on stderr can be added later |
| two runs of one root in one build dir | both write caches at once | the hand-off files are per pid; the caches race as they do today for two `eco make`s (no build-dir lock) |
| a run killed between write and read | a hand-off file stays | removed by the next run of that root after a day |
| `eco make --output=run-<Root>-<n>` | its temp file is `eco-run-<Root>-<n>.mlir`, which a later `eco run` may delete as stale after a day | negligible; `handleElfOutput` deletes its file on success anyway |
| the baked build-tree path is stale (moved tree) | `not-found` names the old path | `ECO_RUN`, or install `eco-run` beside `eco` (15) |
| a kernel the guest needs is missing from `eco-run` | status 125, `eco-run: ` naming the symbol (03's pre-check) | a defect of 03's table; fix there; not expected (03 landed before this plan) |
| the Windows launcher is unverified (no Windows host here) | a Windows build with the default ON fails to compile, or `eco run` misbehaves on Windows | expected risk of an unverified path (M31 U2, `windows-low-priority`); `win-aot.yml` builds with the default ON, so a compile failure shows there; fix when reported |
| the known Windows GC-walk defect (M31 U2) | a program run with `eco run` on Windows corrupts its heap under collection | documented by 15 as the first item of the gap list; fixing it is outside the series unless the user adds it; a user can configure `ECO_RUN_WINDOWS=OFF` to refuse `eco run` |
| the JS twin of `runSupported` and a native `eco` built with `ECO_RUN_WINDOWS=OFF` differ on Windows | Stage 1 on Windows builds the program and stops with `CANNOT RUN` (its `runJit` is a stub), where such a native `eco` refuses before building | intended: the twin follows the default build (ON, M31 U2); the refusal is a property of an OFF native build only; Stage 1 is not an `eco run` host on any platform |
| a user's `eco-config.json` or environment sets `--split-codegen`/`--parallel-opt` expecting it to change `eco run` | no effect on `eco run` | stated in the `run` help text; `eco-run`'s own knobs are `--jit-threads`, `--eager`, `--speculate` and `ECO_JIT_EAGER`, `ECO_RUN_SPECULATE`, `ECO_JIT_UNIT_MAX_OPS` (07, 05, 06) |
| a user sets `ECO_RUN_SPECULATE` to a wrong value | `eco run` builds, then `eco-run` exits 125 with `eco-run: ECO_RUN_SPECULATE: expected off, plan or refs, got '<v>'` | intended: `eco-run` owns the variable (06, 07); `eco` does not read it |
| a guest-oriented `ECO_*` value breaks the compile | `eco` fails before any `eco-run` exists, not with 125 | documented; a guest-only prefix is a possible later change |

## Contract changes

Items 1-4 were contract changes of this plan's draft; the index rewritten on 2026-12-15 already
states them (3.1, 3.2, 3.4, 3.5), so they are listed only for the record.

1. **Index 3.4:** an empty `ECO_RUN` counts as unset; a non-empty `ECO_RUN` that is not an
   executable file is an error that names it, without trying the other places. The build-tree
   place is used only when `eco` itself lies inside that build tree. On Windows the file beside
   `eco` is `eco-run.exe`.
2. **Index 3.5** (owner 09): the C ABI `eco_native_run_jit` (with `cacheDir`, M9, and its weak
   stand-in); `ecoRunBuildPath` and `ecoBuildTreeRoot` in `EcoBootConfig.h`; `ECO_RUN`;
   `Eco.NativeDriver.processId`, `Launch`, `Cache`, `runJit`; `ECO_RUN_WINDOWS`.
3. **Index 3.1:** the per-pid hand-off file with stale-file removal (M5); the signal state at the
   hand-over; `posix_spawn(SETEXEC | CLOEXEC_DEFAULT)` on macOS; Windows refused (M25; reversed by
   M31 U2: enabled by default, refused only with `ECO_RUN_WINDOWS=OFF`).
4. **Index 3.2:** `eco run` always passes exactly one of `--cache-dir=<stuff>/jit-cache` and
   `--no-cache`, and always `--delete-input`.

New in this final pass (the index lacks them; reported to the master):

5. **Index 3.5, "kernel entries" row:** add `runSupported : Task String ()` (M25, kept for the
   `ECO_RUN_WINDOWS=OFF` build by M31 U2: the refusal
   before building needs a kernel, because nothing in the Elm compiler knows the platform;
   `Builder.Reporting.isWindows` is a constant `False`, `Reporting.elm:251-253`). **"C ABI and
   launcher" row:** add `runUnsupportedReason`, `runUnsupportedHere`, `kRunUnsupportedOnWindows`.
   **"CLI test targets" row:** `run-eco-run-cli-tests` is defined in `compiler/CMakeLists.txt`
   (beside `bootstrap`, which runs it), `run-eco-run-front-tests` in the top-level file.

New in the lazy rewrite (for the index rewrite):

6. **Index 3.2:** `eco run` passes `eco-run` exactly `-O<n>`, `--program-name`, one of
   `--cache-dir`/`--no-cache`, `--delete-input`, the MLIR path, `--` and the guest's arguments;
   never `--split`/`--parallel-opt` (removed from `eco-run`, contract 3.8), `--jit-threads`,
   `--eager` or 06's `--speculate`. The settings `--split-codegen`/`--parallel-opt` are accepted
   by `eco run` and ignored. The eager draft's `--split-codegen` upper bound is withdrawn.
7. **Index 3.5:** the kernel export and the C ABI of `runJit` lose `splitCodegen` and
   `parallelOpt` (signatures in "Provides"); 03's weak stand-in follows (it reads no argument).
8. **Index 3.1 / M31 U2:** the JavaScript twin of `runSupported` succeeds on every platform.

**`eco make` (user-visible, small):** `eco make -- --help` no longer shows help. Nothing else of
`eco make` changes (M10); with the split bound withdrawn, `--split-codegen` keeps its range.

Requirements this plan places on later sub-plans (M29): 10 passes `--program-name` explicitly
(M6); 15 installs `eco-run` beside `eco` (`eco-run.exe` in the Windows bundle, M31 U2), documents
the Windows gap list and uses this plan's `ECO_RUN_WINDOWS` and refusal without a gate of its own
(M25, M30, M31 U2). None on 01, 02, 07, 03, 05 or 06 (all land earlier, M29):
what 07 must accept (`--cache-dir`, `--no-cache`, `--delete-input` after the read) it already
does, and 03's weak stand-in is step 4.2 here. 06 places none on this plan.

## Open questions for the master

1. **A thread count for `eco run`.** *Answered by the user on 2026-12-15 (index M36 U14): (a),
   nothing for now.* `eco run` passes no `--jit-threads`, so `eco-run`'s
   automatic count applies (contract 3.5, `kDefaultJitThreadsCap`) and an `eco run` user cannot
   change it. 05's final text defines no thread-count variable, and 06 added only
   `ECO_RUN_SPECULATE`. Options: (a) nothing more (users who need it run `eco-run` by hand);
   (b) a later plan adds an environment variable, for example `ECO_RUN_JIT_THREADS` (run-only, so
   `ECO_RUN_*` by M23, not keyed by 13), read by `eco-run` with the meaning of `--jit-threads`,
   which reaches `eco-run` through `eco run`'s inherited environment with no change here; (c) an
   `eco run --jit-threads=<n>` flag passed through. Recommendation (b), owned by 07's driver as an
   edit of a later plan (15 documents `eco-run`'s knobs). This plan assumes (a) or (b); under (c)
   step 7 adds the flag to `Terminal.Run.flags` and `ecoRunArgv` and the C ABI gain a
   `jitThreads` field.

Otherwise none blocking. Settled by rulings: progress (M10), argv[0] (M6), the hand-off file (M5), cache
switches (M9), Windows (M25, M30, M31 U2), invariant id (M1). The JavaScript `runJit` stays a failing stub;
the Stage 1 test gets end-to-end coverage by running `eco-run` on the written MLIR instead. The
native command-line test runs as the last step of `bootstrap`. One choice made here for M25: the
refusal is decided by a new kernel `Eco.NativeDriver.runSupported` (above, item 5); the
alternative, refusing only inside `eco_native_run_jit`, would refuse after building, which M25
excludes.

## As built (2026-12-17)

Implemented on `devbox-i5-12600h`, `build` preset. Evidence in `/tmp/ecorun/09/`. Steps 1-8 and 10-12
are done; step 9's native script is written and its Elm programs were checked under eco-run, but the
script itself is `not evaluated`: no bootstrapped `eco` exists in this tree.

### Deviations from the text above

1. **The JVM host has a NativeDriver too.** `eco-kernel/jvm/src/eco/kernel/eco/NativeDriver.java`
   (the JVM-hosted compiler's kernel, added after this plan was written) gains `runJit` (fails at
   once naming the MLIR file, like the JavaScript twin), `processId` (`ProcessHandle`) and
   `runSupported` (succeeds); without them a JVM-hosted compiler could not bind the new kernels.
   Compiled by `jvm-runtime` (javap shows the three methods); the JVM self-tests were not run.
2. **Kernel licence pins.** `NativeDriver.cpp` and `NativeDriverExports.cpp` are pinned by the
   LSS_022 licence manifest for `lowerAndLink`, `lowerAndLinkBytes` and `lowerToJar`. With exactly
   this plan's additions removed, both files hash to their old pins (`676dc94b...`, `d0277cea...`),
   so those kernels are unchanged; a re-audit line per kernel was added to
   `kernel-license-audit.csv` and the pins updated with `check-kernel-license-manifest.sh --update`.
   The three new kernels have no `KernelSetFacts` row (poisoned by default, as the plan says).
3. **`Utils.modifyMVar` does not exist** in the compiler: the quiet style's download line takes and
   puts the `MVar Bool` (`Utils.takeMVar`, `Utils.putMVar`), which serialises concurrent
   `DRequested` messages the same way.
4. **Shadowing.** Elm refuses a parameter named like a top-level value: `splitAtSeparator`'s
   parameter is `chunks`, not `args` (`Terminal.Terminal` has a top-level `args`).
5. **The usage line.** A command's `details` string is reflowed, so the plan's
   `"...:\n\n    eco run <elm-file> [flags] [-- <program arguments>]"` came out broken across
   lines. The details are one sentence and the full usage line is the first green line of the
   example ("Arguments for the program go after --, so the whole command line is:").
6. **`Terminal.Run.parse`** uses `Chomp.chompExactly (Chomp.chompArg n elmFile parseElmFile)`
   directly (the plan's `pure identity |> andThen` wrapper is the same chomper), with `n` the length
   of the short-flag-expanded list.
7. **`CANNOT RUN`** prints the launcher's message one line per document line (the not-found
   message has four lines; one `D.fromChars` with newlines would lose the indentation).
8. **`Make.Output(..)` was already exposed** and has a `Jar` constructor since the plan was written;
   `Run` is added beside it and every existing branch of `handleArtifacts` maps to `Nothing`. The
   private alias `Make.RunLaunch = ( Settings, Launch )` names the threaded type.
9. **Help in the Stage 1 test.** The test helper adds `--local-package` unless `--help` comes before
   the first `--` (its first version also skipped it for a guest `--help`, which then failed on
   the bundled-package lookup; a test bug, fixed before the recorded run).
10. **The native script's `split-ignored` case** expects status 1, not 0: `Args.elm` exits with the
    number of its arguments, and that run has only `argv[0]`. `Cat.elm` carries no type
    annotation, because `elm/bytes` is only an indirect dependency of the test project (the plan's
    `elm.json`), so `Bytes` cannot be imported there. `spy.sh`'s first argv line is `spy.py`'s path
    (python's `sys.argv[0]`), and the script expects that.
11. **The plan's single-file elm-test command** (`cd compiler && ... tests/Terminal/RunArgsTest.elm`)
    fails ("matches no source directory"); it works from `build/compiler/build-xhr`, whose `tests`
    is a link to `compiler/tests`.
12. **Reconfigure.** `cmake -S /work -B /work/build` (the existing cache, preset `build`) instead of
    `cmake --preset build`, to change nothing but the new option and the new source.
13. **Global compile definition.** `add_compile_definitions(ECO_RUN_WINDOWS=1)` changes every
    target's command line, so the first build after it recompiles the whole C++ tree (3 min 15 s
    here); AOT objects do not depend on it (no runtime code reads the macro outside the launcher).

14. **`handover-state` changed (2026-12-17, by sub-plan 13, master's ruling).** Its first run, in the
    bootstrap of 2026-12-17 (`/tmp/ecorun/13/bootstrap.txt`), failed under ninja only: the spy saw
    descriptor 5 and a SigIgn without signal 33, both inherited from the build tool's environment (from
    an interactive shell the same check passes). The case now expects the descriptors a plain child of
    the script has (0-2 plus any the caller left open without close-on-exec, which a native executable
    would inherit too) and compares the ignore masks without glibc's internal signals 32 and 33 (glibc
    installs its own handler at start-up, which the exec resets). `run-eco-run-cli-tests` then 23/23
    (`/tmp/ecorun/13/cli-tests.txt`).

### Results

| check | result | evidence |
|---|---|---|
| `elm-tests` | 22,703 passed, 0 failed (compiler) and 918 passed (eco/system); the new files alone: RunArgsTest 14/14, SplitAtSeparatorTest 7/7, MakeModeTest 64/64 | `elm-tests.txt`, `single-*.txt` |
| `build/test/test --filter EcoRunLaunch` | 18/18 (incl. `launch-exec-resets-signals`, `launch-exec-failure-restores`, both refusal rows) | `eco-run-launch.txt` |
| `run-eco-run-front-tests` | 11/11 (incl. eco-run end to end on the kept file) | `eco-run-front2.txt` |
| `run-eco-run-tests` | 68 cases, 0 failed | `run-eco-run-tests.txt` |
| `check-jit-symbols` | 0 shadowed on ecoc, test, stress-test, eco-run; 16 intrinsic ops probed | `cjs.txt` |
| `check-eco-kernel-guard.sh`, `check-kernel-abi-bool.sh`, `check-kernel-c-symbols.sh`, `check-kernel-alias-arity.py` | all exit 0 | `check-*.txt`, `alias.txt` |
| kernel licence manifest | exit 0 after the re-audit | `license-after.txt` |
| `nm` checks | `T eco_native_run_jit` in `libEcoNativeDriverStatic.a`, `W` in `libEcoEntryStatic.a`; eco-run keeps the weak stand-in | |
| `EcoBootConfig.h` | `ecoRunBuildPath = "/work/build/runtime/src/codegen/eco-run"`, `ecoBuildTreeRoot = "/work/build"` | |
| `eco-boot` (Stage 2) | builds; `eco-boot-runner.js run --optimize ... src/Hello.elm` stops at CANNOT RUN with the kept file, and eco-run runs that file (`hello`) | `eco-boot.txt` |
| `cmake -LH build \| grep -A1 ECO_RUN_WINDOWS` | option present, `ON` | `CMakeCache.txt` |
| `run-eco-run-cli-tests` | **not evaluated**: needs the bootstrapped `eco`; its Elm programs (Args, Cat, Sleep, DebugLog) and `spy.sh`/`spy.py` were run by hand through Stage 1 and eco-run (exit 6 and the six argv lines; `x`,`y` through stdin; status 143 on SIGTERM; `debug-log: 1`; spy argv, `0 1 2` descriptors, empty masks) | `cli/` |
| C++ legs (after this plan and the 08 review fixes, one run each) | elm 1933, elm under `ECO_GC_WALK_CHECK=1` 1933, stress 115, stress tiny nursery 115, codegen 527, eco- 668, port 38, Jit 35, Unit 45, StackMap 49, StackUnwind 13 (then 14), StackWalkCheck 6, EcoRunLaunch 18: all 0 failures; `run-eco-run-tests` 68/68 again | `legs.log`, `run-eco-run-tests-2.txt` |
| TLA canary; `check-private-unwind`; licence check | exit 0; ok; exit 0 | `canary-direct.txt`, `final-checks.txt` |
| AOT objects (M33j) | the ten objects of `aot-hash.sh` hash-identical to 08's | `aot/hashes.txt` |
| Stage 9b, `full`, `bootstrap` | not run (the user's go) | |
| macOS, Windows | not verified (no host) | |

