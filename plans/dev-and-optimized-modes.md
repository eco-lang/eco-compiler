---
status: partial
updated: 2026-12-12
remaining: "Phases 1 and 2 done 2026-12-12 (committed). Phase 3 (dev-mode coverage, then PRs one at a time): PR 43 cherry-picked, PR 44 and PR 55 done as devDefaults (optLevel 0; eight front-end passes off), PR 47 reverted, all 2026-12-12; full gate and bootstrap GREEN on them 2026-12-12; PR 45 swept 2026-12-13, then applied as kMinFnsToSplit 256 / divisor 128; dev-mode E2E coverage: ECO_E2E_DEV_MODE switch added to the E2E/AOT/stress harnesses (2026-12-13, uncommitted), 17 tests marked `-- CHECK-MODE: optimized` (their CHECK-MLIR lines skipped in dev mode); dev run JIT 3440/0, AOT 1643/0, stress 115/0; open: a dev-mode gate step; full gate + bootstrap GREEN 2026-12-13."
---

# Dev mode and optimized mode for native builds

This plan fixes what `--optimize` and `--debug` mean when `eco make` builds a native binary (or its
MLIR), and lists the open pull requests that may supply the dev-mode speed-ups. It has three phases:

1. **Establish the two modes** and the `--debug` override in optimized mode. The plumbing goes in, but
   dev mode's defaults still equal optimized mode's, so no build changes what it compiles.
2. **Put the standard development builds in optimized mode** (`full`, the bootstrap, the test
   harnesses, the benchmarks), so that later dev-mode changes cannot change what they measure or test.
3. **Fill in dev mode, one PR at a time,** worked through interactively. Each PR is a candidate, not a
   given: each is reviewed on its merits and against the flag scheme below.

## Background

Today the build mode does nothing for native output. `Terminal.Make` turns `--debug`/`--optimize` into
`DesiredMode` (`Debug | Dev | Prod`), but only the JavaScript generator (`toBuilder`) reads it.
`handleElfOutput` and `handleMlirOutput` use `ecoConfig` alone, `eco-config.json` or `Config.default`
plus `ECO_*` and CLI overrides. So:

- every native build runs every front-end optimisation (LSS, eta-expansion, bytes fusion, aggregate
  promotion, constructor inlining, sret/psplit), every optional MLIR pass, and LLVM at `-O2`, whether or
  not `--optimize` is given;
- `checkForDebugUses`, which makes `--optimize` reject `Debug.*`, runs only in the JS `prod` path, so a
  native `--optimize` build accepts `Debug.log`;
- `--optimize` with `--debug` is rejected for every output (`MakeCannotOptimizeAndDebug`), because for JS
  `--debug` means the time-travelling debugger.

Outside contributors building large apps have measured dev-loop compile time and sent five PRs that
each trim one part of it. They overlap, and together they decide what "dev mode" means, so they are
considered here as one design rather than merged one by one.

## The flag scheme (native output, including `--output x.mlir`)

| Flags | Mode | Aim | `Debug.*` |
|---|---|---|---|
| none | dev | fastest compile | allowed |
| `--debug` | dev | fastest compile (same as none) | allowed |
| `--optimize` | optimized | fastest binary | compile error, naming the modules |
| `--optimize --debug` | optimized | fastest binary | allowed |

- **Dev mode** chooses, for every setting it touches, the value that compiles fastest while keeping the
  program correct. It must never change what a program does, only how fast it runs.
- **Optimized mode** is today's full pipeline (the current defaults), plus the `Debug.*` check.
- **`--debug` in optimized mode is the override** that allows `Debug.*` in an optimized build. It
  changes nothing else: the settings are optimized mode's.
- **JavaScript output keeps Elm's meaning**: `--debug` is the debugger, `--optimize` is prod mode, and
  the two together stay an error. So the `--optimize --debug` check moves from `getMode` (before the
  output kind is known) to the point where the output kind is known.
- **Each mode is a set of defaults; explicit settings win.** Dev mode has one default value for every
  setting it touches, optimized mode has another (today's defaults). A setting given explicitly
  overrides the mode's default for that setting only, and the other settings keep the mode's defaults.
  The order, lowest first, is: the mode's defaults, then `eco-config.json`, then `ECO_*` variables,
  then CLI flags (`-O`, `--split-codegen`, …). The last three keep the order `Builder.Eco.Config.load`
  applies today. A setting is explicit only when the file, the environment or the command line names
  it; one that is absent from all three takes the mode's default. This must hold whether or not an
  `eco-config.json` exists (PR 55 applies its dev defaults only when none does).

## Phase 1: establish dev mode and optimized mode

**Goal:** the two modes exist end to end, with the `--debug` override, but dev mode's defaults are
still `Config.default`. Apart from the `Debug.*` check and the newly accepted `--optimize --debug`, no
build behaves differently, and every program compiles to the same MLIR as before.

1. **One resolved mode.** `Terminal.Make` resolves a build profile (`Dev | Optimized`) plus "Debug
   allowed" once. The front end and the native driver read that profile, and nothing else derives its
   own notion of dev or optimized.

   Today `getMode` (`Terminal/Make.elm`) turns the flags into `DesiredMode = Debug | Dev | Prod` and
   throws `MakeCannotOptimizeAndDebug` for `--optimize --debug` before the output kind is known, so
   that combination fails for native and `.mlir` output too, and the type has no value for it.
   `Prod` gains a field:

   ```elm
   type DesiredMode
       = Debug                          -- --debug
       | Dev                            -- neither
       | Prod { debugAllowed : Bool }   -- --optimize, with or without --debug
   ```

   - `getMode` no longer throws: `--optimize --debug` is `Prod { debugAllowed = True }`.
   - JS and HTML output: before `toBuilder`, `Prod { debugAllowed = True }` throws
     `MakeCannotOptimizeAndDebug`, as now, so Elm's meaning is kept.
   - Native and `.mlir` output: `Debug` and `Dev` are dev mode; `Prod` is optimized mode, and
     `debugAllowed` decides whether the `Debug.*` check (item 3) runs.
   - Every existing match on `Prod` (`toBuilder`, and `desiredMode == Prod` in PRs 55 and 44) becomes
     `Prod _`, so the compiler finds each place to update. A fourth constructor (`ProdDebug`) would
     also work, but every such match would then have to handle it explicitly.
   - The native driver receives the profile. The MLIR pipeline must not infer dev mode from
     `optLevel == 0` (as PR 47 does), because `-O0` can be asked for in optimized mode and `-O2` in dev
     mode. Either the profile is passed to the driver, or "dev mode" is defined as "optLevel 0" and
     documented as such; decide which in this phase, since PRs 47 and 43 depend on it.

2. **Mode defaults as a layer.** `Config.default` stays the optimized defaults. Dev mode's defaults are
   `Config.default` with the optimisation-only settings changed (a `devDefaults : EcoConfig`, or a
   function from config to config that makes it). In this phase `devDefaults` equals `Config.default`;
   phase 3 changes it one setting at a time. The mode's defaults are the base the other layers apply
   to, so the file, environment and CLI still win, setting by setting.

   The file layer needs a change for this. `Compiler.Config.decoder` fills every key the file leaves
   out from `default` (`D.optionalField "…" … default.…`), so after decoding, a key the file omits
   cannot be told from one it sets to the optimized value. Applying dev mode after decoding would then
   override the file's own settings, and applying it before would be lost. So the decoder takes the
   base it fills omitted keys from (`decoderWith : EcoConfig -> Decoder EcoConfig`, nested decoders
   alike), and `loadBase` passes the mode's defaults, both when it decodes a file and when no file
   exists. The environment and CLI layers already change only the settings they name.

3. **`Debug.*` check for native optimized builds.** Run `checkForDebugUses` (or its equivalent over the
   objects the native path builds) in optimized mode unless `debugAllowed`, with the same error as JS,
   naming the modules.

4. **Caches: one cache folder per mode.** Each mode keeps its own build state, so switching between
   `eco make` and `eco make --optimize` in one project never throws the other mode's cache away.

   - **Why.** `Config.hash` (`Compiler/Config.elm`) is stored in `d.dat` as `configHash`. When a build's
     hash differs from the stored one, `Details` regenerates `d.dat` with no local module records, so
     every module of the project is recompiled. If dev mode changes any hashed setting (PR 55 switches
     off LSS, eta-expansion and bytes fusion, which are hashed), one shared folder would make every
     switch between the modes a full local recompile.
   - **Layout.** Optimized mode keeps today's folder, `eco-stuff/<version>[/<builddir>]/`, so the
     standard builds of phase 2 and the scripts that read or wipe `eco-stuff` see no change. Dev mode
     uses a `dev/` folder inside it, `eco-stuff/<version>[/<builddir>]/dev/`, for everything the
     project's build writes there: `d.dat`, `i.dat`, `o.dat` and the per-module `.eci`, `.eco` and
     `.ecot` files. The split goes into `Stuff.stuffWithBuildDir` (or a sibling that also takes the
     mode), so every path derived from it follows. `--builddir` still works in both modes.
   - **Package artifacts are not split.** Packages in the package cache (`~/.eco/…`, including
     `typed-artifacts.dat`) are built without the project's `EcoConfig`, so they are the same in both
     modes. Check this still holds for every setting phase 3 adds; a dev-mode setting that would change
     how packages compile needs its own decision.
   - **`Config.hash` still guards each folder** against a change of explicit settings (the file, `ECO_*`
     or flags) between two builds in the same mode, as today. The rule for what it must cover: every
     setting that changes a per-module cached artifact (`.eci`, `.eco`, `.ecot`). Monomorphization, the
     whole-program passes, MLIR generation and lowering run again on every build, which is why the
     `native` and `borrow` settings are out of the hash. Repeat this check for each setting phase 3
     adds.
   - Nothing differs between the modes in this phase, so the dev folder holds the same artifacts as the
     optimized one until phase 3 changes `devDefaults`.

5. **Help and docs.** `eco make --help`, the settings' help strings and `docs/options.md` describe the
   two modes, the `--debug` override and that explicit settings override the mode's defaults. Fix the
   stale help text at the same time: `make` still says it "compiles Elm code into JS or HTML", and
   `diff`'s example says `elm diff`.

**Tests for phase 1:**
- Flag resolution: each row of the flag scheme, for native, `.mlir`, JS and HTML output, including
  `--optimize --debug` accepted for native and `.mlir` and rejected for JS and HTML.
- The settings layers: a setting from each of the file, the environment and the CLI overrides the
  mode's default, and settings that are not named keep it, with and without an `eco-config.json`.
  Until phase 3 changes `devDefaults`, test the layering with a test-only dev default.
- The cache folders: a dev build and an optimized build of one project write to their own folders, and
  alternating them recompiles nothing that is up to date in the folder of the mode being built, with
  and without `--builddir`.
- The `Debug.*` check: rejected under `--optimize`, accepted under `--optimize --debug` and in dev
  mode, with the error naming the modules.
- The standard builds are left for phase 2, but this phase must not change their MLIR. Any build that
  passes `--optimize` and uses `Debug.*` fails the new check, so it gets `--debug` in this phase (see
  "Phase 1 as implemented").

### Phase 1 as implemented (2026-12-12)

- **Mode plumbing** (`Terminal/Make.elm`): `DesiredMode` has `Prod { debugAllowed : Bool }`;
  `getMode` is pure and never fails. `checkOptimizeAndDebug` (via `optimizeAndDebugConflict`) refuses
  `--optimize --debug` for every output that is not native or MLIR: JS, HTML, the default output,
  `/dev/null` and `--docs` builds. `settingsMode` gives `DevSettings` for native or MLIR output without
  `--optimize`, and `OptimizedSettings` otherwise: JavaScript output keeps `Config.default` and the
  project's own cache folder whatever the flags, so JS builds see no change.
- **Decision on item 1's open question:** the native driver is not told the mode. Dev mode exists
  only as `Config.devDefaults`; the driver and the MLIR pipeline keep reading settings
  (`native.optLevel` and the rest). So a pass PR 47 wants to skip in dev mode becomes a setting that
  `devDefaults` switches off, not a test of `optLevel == 0`.
- **Defaults layer:** `Config.decoderWith base` fills omitted keys from `base` at every depth (also
  an unrecognized or missing `mono.engine` and `borrow.reify`); `Config.decoder = decoderWith
  default`. `Builder.Eco.Config.load` takes the mode's defaults and passes them to the decoder and,
  without a file, uses them as they are. `Config.devDefaults = default` for now.
- **`Debug.*` check:** `Compiler.Nitpick.Debug.typedDebugModules` searches the typed global graph for
  `VarDebug` in nodes of the project's own package (the native path's erased graphs are stubs, so
  `hasDebugUses` cannot be used). `Builder.Generate.DebugPolicy` (`ForbidDebug` for `--optimize`
  without `--debug`) is passed to `writeMonoMlirStreaming[Bytecode]`; the check runs in
  `buildMonoGraphFromMerged`, after the outside roots are added and before monomorphization. Its
  error is a new `Exit.GenerateNativeOptimizeDebugValues` ("DEBUG REMNANTS", with a hint naming
  `--optimize --debug`); the JS error text is unchanged.
- **Cache folders:** `modeBuildDir` turns the build dir into `dev` / `<builddir>/dev` for dev mode
  before the lock is taken, so the lock, `d.dat`, `i.dat`, `o.dat`, the per-module artifacts and the
  temporary MLIR all follow. `parseBuildDir` refuses `dev` so no optimized build can share dev
  mode's folder.
- **Builds that would have broken:** the compiler itself has no `Debug` uses (every hit is in a
  comment), so the bootstrap stages keep plain `--optimize`. The E2E programs print through
  `Debug.log`, so `test/aot_e2e_main.cpp` and `test/mlir_equivalence_main.cpp` now pass
  `--optimize --debug`. The JIT E2E harness (`test/ElmE2ETestBase.hpp`) builds without `--optimize`,
  so it is in dev mode (same settings for now, cache now under `<builddir>/dev`); phase 2 moves it.
- **Help and docs:** `eco make --help` (`--debug`, `--optimize`, `--builddir`, the description and a
  native example), `eco diff`'s example, and `docs/options.md` (precedence, gotchas, the flag rows).
- **Tests:** `compiler/tests/Terminal/MakeModeTest.elm` (flag table by output kind, mode defaults,
  build dirs), `compiler/tests/Compiler/ConfigModeDefaultsTest.elm` (layering with a test-only base),
  `test/scripts/build-modes.test.js` (the `Debug.*` check through the CLI, JS refusal, cache folders
  with and without `--builddir`). Not yet wired into a CMake target: run with
  `node --test test/scripts/build-modes.test.js`.
- **Checked:** `elm-tests` (22,594 + 918 passed), `build-modes`, `cli-errors`, `cli-builder` and
  `builder-cli` (54 passed), and the two C++ harnesses build. The gate and bootstrap ran with phase 2
  (see "Phase 2 as implemented").

## Phase 2: standard development builds use optimized mode

**Goal:** every build that tests, bootstraps or benchmarks the compiler asks for optimized mode
explicitly. Then, when phase 3 changes dev mode's defaults, none of them changes what it compiles,
tests or measures, and the history in `local-dev/bench-history/` stays comparable.

1. **Inventory every `eco make` that builds native output or MLIR** in CMake, the test harnesses and the
   scripts, and record which pass `--optimize` today. Found so far (2026-12-12):
   - **Already `--optimize`:** the bootstrap stages in `compiler/CMakeLists.txt` (Stages 2–5 through
     the JS compilers, 7a, 8a, and the Stage 9 verify build), `test/aot_e2e_main.cpp`,
     `test/mlir_equivalence_main.cpp`, and `benchmarks/fe-loop-*.sh` (which the self-build history
     uses).
   - **Not `--optimize`:** the example programs in `compiler/CMakeLists.txt` (`examples/system`,
     `examples/benchmarks`' `Bench.elm`, `examples/cpp-ports`' `Upcase.elm`; their build log says
     "Compiled in DEV mode").
   - **Drops it:** `local-dev/bench-eco-wrap.sh`, the suite history's wrapper, swallows the
     `--optimize` that `examples/benchmarks/run.mjs` passes. It must pass it through.
   - **Not `--optimize`, found in phase 1:** the JIT E2E suite (`full`'s 3,440 tests) compiles through
     `compileElmToMlir` and `runCompileErrorTest` in `test/ElmE2ETestBase.hpp`, with no mode flag.
     Its programs use `Debug.log`, so it needs `--optimize --debug`.
   - **Still to find:** the stress tests, and every other script under `benchmarks/`, `scripts/` and
     `test/scripts/` (`dc-corpus.py` and the census scripts build the compiler, which has no `Debug`
     uses, so plain `--optimize` is enough there).
2. **Add `--optimize` where it is missing,** and `--debug` beside it where the program uses `Debug.*`.
   The compiler has no `Debug` uses (phase 1 found every hit in a comment), so its builds need
   plain `--optimize`. Nearly every E2E test program prints through `Debug.log`, so the test
   harnesses need `--optimize --debug`.
3. **Check that nothing changed:** after phases 1 and 2, `full` and the bootstrap pass, the bootstrap
   reaches its fixed point, and the E2E and example MLIR are byte-identical to the MLIR from before
   phase 1. The self-build MLIR cannot be compared that way, since phase 1 changes the compiler's
   own source; instead, the pre-phase-1 native compiler and the new one must produce identical MLIR
   from the new source.
4. **Document the rule** in `CLAUDE.md` or the build docs: development, test and benchmark builds use
   optimized mode; dev mode is for users' edit-compile loops and is tested by its own coverage (phase 3).

### Phase 2 as implemented (2026-12-12)

- **JIT E2E suites** (`full`: elm, elm-core, eco-kernel, eco-system, elm-http, stress, …): one constant,
  `kE2EModeFlags = " --optimize --debug"` in `test/ElmE2ETestBase.hpp`, added to `compileElmToMlir` and
  `runCompileErrorTest`.
- **AOT E2E and MLIR-equivalence runners:** `--optimize --debug` (phase 1).
- **Bootstrap stages:** already plain `--optimize`; the compiler has no `Debug` uses.
- **Example programs** (`eco-system-examples` in `compiler/CMakeLists.txt`): `--optimize` (none of the
  three projects' built programs uses `Debug`).
- **Node addon tests** (`test/embed/run-node-addon-tests.sh`): `NATIVE_MODE="--optimize --debug"` on
  every MLIR compile (Orders uses `Debug.log`); the parity loop's JS builds keep no flag, since
  `--optimize --debug` is refused for JavaScript.
- **Benchmarks:** `examples/benchmarks/run.mjs` now passes `--optimize` to the native build too, and
  `local-dev/bench-eco-wrap.sh` / `bench-eco-wrap-js.sh` pass it through instead of dropping it, so the
  suite history is optimized mode. The self-build and lowering histories already were.
- **Analysis scripts:** `benchmarks/incremental-cache-check.sh`, `mlir-workload-rail.sh`,
  `ports/run.sh`, `ports/run_node.sh`, `string-param-sweep.py` and `test/scripts/staging-census.sh`:
  `--optimize --debug` for E2E programs and `--optimize` for benchmark programs. Records under
  `benchmarks/*.md` and logs are left as they are.
- **Left in dev mode on purpose:** the CLI tests (`test/scripts/cli-*.test.js`, `build-modes.test.js`),
  which test `eco make` as users call it, and the JS-output suites, which have no native mode.
- **Verified 2026-12-12 (phases 1 and 2 together):** `--target full` green (JIT E2E 3,440/3,440, JS
  eco-system 282 + conformance 69, node addon 29/29, kernel core 2,735 + 19 checks, MAX smoke 0
  failures). All 1,689 JIT E2E `.mlir` files and the 13 example `.mlir` files are byte-identical to the
  ones built before phase 1 (regenerated after the change, and no `dev/` folder was created). The
  bootstrap passed with both fixed points (Stages 4b and 8c). The pre-phase-1
  `eco-compiler-boot-2` compiling the new source gives MLIR byte-identical to Stage 8a's
  (`eco-compiler-boot-2.mlir`, sha256 `c5cbeb0c6dc54db6…`).
- **Bench history 2026-12-12 (label `dev-opt-modes`, vs `lld24-link`):** self-build median 62.74 s vs
  62.05 s (+1.1 %, deterministic, fixed point same); lowering wall 32.23 s vs 31.93 s (+0.9 %, MLIR
  differs only because the compiler's source changed); suite geomean 1.0016 over 226 workloads, 14
  outside ±8 % in both directions, all ok. All flat: the suite's `Bench.mlir` is byte-identical.
- **Docs:** `CLAUDE.md` has a "Build modes" section with the rule; `TestPipeline.elm`'s comments now
  call `Config.default` optimized mode's defaults.

## Phase 3: fill in dev mode, one PR at a time

Worked through interactively: each PR is reviewed, measured and taken (or not) on its own, in a
session per PR. For each PR taken:

- its setting changes go into `devDefaults` (phase 1, item 2), not into `Config.default` and not keyed
  on whether an `eco-config.json` exists;
- each setting it switches off is checked to be correct when off (a supported, tested configuration),
  against `design_docs/invariants.csv` where it touches codegen, the runtime or GC;
- `Config.hash` covers each setting that changes a per-module cached artifact, and the setting does not
  change how packages compile (phase 1, item 4);
- compile time is measured before and after on the same programs (a medium app, the compiler's own
  build), and in dev mode only, since phase 2 keeps the standard builds in optimized mode.

**Dev-mode test coverage** comes first in this phase, so each PR is tested in both modes: at least one
E2E pass in dev mode (`-O0`, the dev front-end settings, split codegen). Whether it runs on every push
or nightly is decided with the cost measured; changes to `.github/workflows` are agreed first.

Suggested order: PRs 44 and 43 (LLVM level and `-O0` splitting), then 55 (front end), then 47 (MLIR
passes). PR 45 is decided separately after its binary-speed measurement.

### PR 55: skip optimisation-only front-end passes in dev mode (done ourselves, not by applying the PR)

Turns off LSS, eta-expansion, bytes fusion, aggregate promotion, constructor inlining and the
sret/psplit/sretFresh ABI rewrites when not `--optimize`. Reported: warm dev rebuild 58 s → 34 s.

**Decision (2026-12-12): do not apply it; make the equivalent change in `Config.devDefaults`.** It
does not apply (3 of its 5 hunks fail on phase 1's `load modeDefaults`), its `desiredMode == Prod` no
longer compiles, and its `loadForMode` applies the dev settings only when no `eco-config.json`
exists, so a project with a file would silently build dev mode with optimized settings. Phase 1's
mode-defaults layer already does the job. The equivalent:

1. `Config.devDefaults` also sets `mono.lss.enabled`, `inline.etaExpand`, `bytesFusion.enabled`,
   `aggPromote`, `ctorInline`, `sretResults`, `psplitParams` and `sretFresh` to `False`.
   `inline.postMono` stays on (see below). A value from `eco-config.json`, or for LSS from
   `ECO_MONO_LSS` / `--mono-lss`, still wins in either mode; the other seven are file-only settings.
2. Checks made before the change:
   - **Cache key.** `lss`, `eta` and `bf` are in `Config.hash`, so the two modes' keys now differ;
     each mode has its own cache folder (phase 1, item 4), so switching modes recompiles nothing. The
     other five gate MLIR generation, which reruns on every build, and need no token.
   - **Packages.** None of the eight runs while a module or a package is compiled: eta-expansion
     runs in the whole-program `Steps.preMono`, LSS in monomorphization, the rest in MLIR generation.
     Package artifacts stay the same in both modes.
   - **Invariants.** LSS_005: LSS off changes only specialization, never behaviour. BFOPS_018: fusion
     is purely an optimisation. No invariant requires aggregate promotion, constructor inlining or the
     ABI rewrites; whether the code is right with them off is a test question (item 4).
3. Tests in `ConfigModeDefaultsTest` (the switches' dev and optimized values; dev differs from
   optimized only in these settings; the hashes differ; a file's value wins in either mode); the
   `--mono-lss` help string, `docs/options.md` and `Config.devDefaults`' doc comment name the dev
   default.
4. Measured outside the gate with a candidate `eco`: `examples/benchmarks` in dev mode passes every
   workload (none of these switches had been tested off before), a dev self-build compiles itself to
   the same MLIR, and the timings go into `local-dev/bench-dev-history/` with a row in its change
   table.
5. The commit credits the PR's author; the PR is closed with a pointer to it.

Results (2026-12-12). Full gate and bootstrap GREEN on PR 43 + 44 + 55 (PR 47 reverted): JIT E2E 3440/0, JS 351/0, AOT 1643/0, elm-tests 22607 + 918, overrides 33, stress 115, fixed points 4b and 8c. Outside the gate:
- Unit tests: 108/108 in the five config and mode test files.
- `examples/benchmarks` in dev mode passes all 229 workloads, unsplit and split 8; its dev MLIR has
  3 `sret` mentions against 69 optimized, and no `psplit` against 2.
- The compiler built in dev mode (all eight passes off, `-O0`) compiles itself with `--optimize` to
  MLIR identical to the optimized compiler's.
- The optimized compiler building the compiler in dev mode (`eco make`, front end and in-process
  lowering, one run each): 74.8 s with PR 44 alone, 57.8 s with this change.
- Dev history (`local-dev/bench-dev-history/`), `o0-pr44` → `pr55-fe-off`: dev self-build median
  136.1 → 118.7 s (−12.8 %: monomorphization 53.9 → 28.5 s, but parse/check/build 45 → 57.5 s, since
  the dev-built compiler itself now runs without these optimizations); the compiler's dev MLIR
  15.4 → 13.4 MB, its lowering 9.54 → 8.69 s; the suite runs 17.7 % slower (geomean), worst
  `bytes-frame` ×17 and `bytes-frame-prefixed` ×12 (bytes fusion off), then string and array callback
  workloads ×2.7–3.5.

Separately: the author found that turning off `inline.postMono` broke `Regex.replace` callbacks. That
is a latent correctness bug that `postMono` hides; reproduce and fix it whatever dev mode does.

### PR 44: dev mode runs the backend at `-O0` (done ourselves, not by applying the PR)

The PR makes `native.optLevel` a `Maybe Int` (`auto` in the CLI and environment, `Nothing` resolved
by `resolveOptLevel` to `0` in dev mode and `2` with `--optimize`). Reported: cold dev build of a
20-module app 4.04 s → 1.12 s, together with PR 43.

**Decision (2026-12-12): do not apply it; make the equivalent change on the current code.** Its
`Maybe Int`, the `auto` spelling and `resolveOptLevel` exist only to tell "unset" from "set to 2",
which phase 1's mode-defaults layer already does (`Config.decoderWith`, `devDefaults`), and its
`desiredMode == Prod` no longer compiles. The equivalent:

1. `Config.devDefaults` sets `native.optLevel = 0`; `Config.default` keeps `2`. An explicit level in
   `eco-config.json`, `ECO_OPT_LEVEL` or `-O`/`--opt-level` still wins in either mode.
2. The `--opt-level` help string and `docs/options.md` say "0 in dev mode, 2 with `--optimize`".
3. Tests: dev mode resolves to 0, optimized mode to 2, and each explicit layer wins in both modes.
4. `local-dev/bench-dev-history/bin/dev-native-flags.sh` becomes `-O=0`, with a row in that README's
   change table.
5. The commit credits the PR's author; the PR is closed with a pointer to it.

No `auto`: its only use is to undo a level pinned in `eco-config.json`; if wanted, it belongs to
`plans/native-options-tidy-up.md`.

- **Land it with PR 43, or after it.** At `-O0` today EcoSplit is off, so the MLIR→LLVM translation,
  RS4GC and the `SplitModule` bitcode split run serially; the PR 43 author measured the compiler's
  `-O0` lowering at ~63 s, against ~33 s at `-O2` today. `-O0` alone would slow dev builds of large
  programs.
- `-O0` must be a tested configuration (the dev-mode E2E pass that opens this phase).
- Native settings stay out of `Config.hash`, so caches are unaffected.

**Done 2026-12-12, with PR 43 cherry-picked first** (commit message in `commit.txt`). Checked
outside the gate, with a candidate `eco` built from the tree:
- `examples/benchmarks` in dev mode is byte-identical to explicit `-O0` builds (dev and optimized
  mode), `--optimize` to `-O2`; dev and optimized binaries pass all 229 workloads, and so does a
  dev build forced into 8 partitions.
- Lowering the compiler's MLIR: `-O0` with EcoSplit 9.4 s, `-O0` without it (`ECO_MLIR_SPLIT=0`,
  the pre-PR-43 path) 126.4 s, `-O2` 32.0 s.
- The compiler built in dev mode (`-O0`, split; 74.8 s for the whole `eco make`) compiles itself to
  MLIR identical to the `-O2` compiler's, in 136 s against about 62 s: `-O0` code runs about 2.2x
  slower.
- Not yet run: the dev-mode E2E pass (nothing in the gate builds at `-O0`).

### PR 47: skip optimisation-only MLIR and LLVM passes at `-O0`

**Cherry-picked, measured and reverted 2026-12-12: little gain on our tree.** The PR's backend hunks keyed
off `job.optLevel == None`, which the JIT (all E2E tests) and `eco-boot --emit=llvm` also use after
the full MLIR pipeline; the fix (uncommitted) carries `EcoBackendJob::fastLower`, set from the same
`optLevel == 0` as `EcoPipelineOptions::fastLower`. With it: test binary 3440/3440; Bench at `-O0`
229/229 unsplit and split 8; the `-O0` compiler self-compiles to identical MLIR. Lowering the
compiler at `-O0`: 9.27 s against 9.40 s with PR 43 alone (MLIR pipeline 2.41 s against 2.94 s;
translate, RS4GC and emit unchanged), while the `-O0` compiler's self-compile went 136 s → 142 s
(no capacity hoisting or GC-free stamps). The PR's reported 8.25 → 2.80 s translation saving does
not reproduce: those passes cost about 0.5 s here. Reverted: about 0.1 s of lowering wall is not worth `-O0` code about 5 % slower plus a pipeline mode only `-O0` AOT builds use; revisit only if the skipped passes become expensive. (If it is ever re-applied, carry the `EcoBackendJob::fastLower` fix with it.)

Adds `EcoPipelineOptions::fastLower` (set when `optLevel == 0`) and skips compare-case rewrite, uncons
fusion, list template, the early GC-free census, fold-project and MLIR CSE, list cursor, capacity-hoist
planning and GC-free propagation; `EcoBackend` also skips capacity hoisting and GC-free leaf
propagation. Reported: MLIR→LLVM translation 8.25 s → 2.80 s, `-O0` partition emit 60.6 s → 33.1 s.

- Keys off `optLevel == 0`; follow the decision made in phase 1, item 1.
- Each skipped pass needs an explicit check against `design_docs/invariants.csv` (CGEN_*, HEAP_*) that
  it is optional, that nothing later in the pipeline expects ops or attributes only it produces, and
  that skipping it cannot change GC behaviour (GC-free stamps, capacity hoisting).
- The diff rewrites the comment by the span template passes; confirm those passes still run.

### PR 43: parallel MLIR splitting (EcoSplit) at `-O0`

**Cherry-picked 2026-12-12** (results under PR 44). Of its three hunks, the `EcoBackend.cpp` one
changes only which stats row a worker's RS4GC is reported under: a worker at `-O0` already ran RS4GC
on its own partition.

Removes the `-O0` bail-out in `mlirSplitPartitionCount`, and runs RS4GC in each partition worker at
`-O0` as at `-O2`. Reported: `-O0` backend lowering of the compiler ~63 s → ~25 s.

- A dev-mode speed-up; it also makes PR 44's `-O0` default much better.
- Check RS4GC in workers at `-O0` against the GC invariants, and that a partitioned `-O0` binary is
  correct (needs `-O0` tests, as for PR 44).

### PR 45: lower the EcoSplit threshold so medium apps lower in parallel

Lowers `kMinFnsToSplit` 4000 → 256 and the auto partition size 2000 → 128 functions. Reported: a
medium app's `-O2` backend 2.63 s → 0.61 s.

- Not a mode change as written: it applies in both modes, and the measurement is at `-O2`.
- More partitions mean less cross-partition inlining, so in optimized mode it may trade binary speed for
  compile speed, which the scheme says optimized mode must not do. Measure the binaries' speed
  (benchmarks) before taking it for optimized mode; it may belong only to dev mode, as a mode default.

**Swept 2026-12-13 instead of applied** (`local-dev/split-sweep-pr45/README.md`). The sweep set
`kMinFnsToSplit = T` with divisor T/2, for T from 4096 to 64, plus today's 4000/800. At every point,
binary speed was within noise: suite geomean 1.000–1.006, and the compiler's self-compile was flat at
about 62 s. So the trade the bullet above feared did not show up. Bench (about 8,000 functions)
lowers in 3.26 s at divisor 128 (64 partitions), against 7.05 s today (10 partitions). The compiler is
already at the 96-partition cap. Not yet measured: a medium program below today's 4,000-function
threshold, which is PR 45's actual target.
