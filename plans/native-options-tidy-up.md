---
status: partial
updated: 2026-11-30
remaining: "step 7 gate (full, bootstrap, heap-validate) running; Darwin ld -r unverified (no Mac host)"
---

# Compiler options tidy-up: native settings in eco-config.json, a small CLI/env subset

## Background

PR 23 (eco-lang/eco-compiler) lets `eco make` take the native backend's settings (`ECO_OPT_LEVEL`,
`ECO_SPLIT_CODEGEN`, `ECO_PARALLEL_OPT`, `ECO_DEV_OPT_O1`) from the environment, so that a build loop can
pass them when it spawns `eco`. It also splits `.o` output and joins the partitions with `ld -r`, and takes
an explicit partition count as given. The aim is right; the review found these problems:

- The variables are read with `getenv` in `EcoNativeDriver.cpp` (`envNativeOptions`), bypassing
  `eco-config.json` and `Builder.Eco.Config`, where every other compiler setting lives, and a bad value
  is misread silently (`ECO_OPT_LEVEL=abc` is `-O0`, an unknown `ECO_PARALLEL_OPT` is the `None` tier).
- `.o` splitting is enabled on every non-Windows host, but on Darwin `eco::config::systemLinker` is empty,
  so the relocatable link runs an empty path. eco-boot's `kCanRelinkObjects` has the same latent fault.
- A third linker-choice rule (`ECO_LD`, then a hard-coded `runtimeDir()/ld.lld`, then `systemLinker`), next to
  `linkExecutable`'s profile rule and eco-boot's `systemLinker`.
- Stale comments, no tests, and a partly written output left behind when the relocatable link fails.

More widely, the compiler has about 90 front-end `ECO_*` overrides and no CLI flags for any tuning
setting, and `devOptO1` / `devEmitCodeGenLevel` are tier-specific switches that overlap `optLevel`.

## Decisions

- **eco-config.json holds every setting.** CLI flags and environment variables cover only a small subset
  of commonly used settings, the same subset in both (parity). Precedence: file, then environment, then
  CLI.
- **Native settings:** `native.optLevel` (0-3, default 2), `native.splitCodegen` (0 auto, 1 off, N),
  `native.parallelOpt` (`none` / `dev` / `cgu`, default `cgu`). Nothing else.
- **`devOptO1` and `devEmitCodeGenLevel` are deleted.** The `Dev` tier's per-function pipeline runs at the IR
  level `optLevel` gives. The M3 measurements (`benchmarks/backendstats.txt`) found `--dev-emit-cg=1` a no-op,
  so `--parallel-opt=dev -O1` should match today's `--dev-opt-o1`; the FastISel combination
  (`--dev-emit-cg=0`, opt-in, unused outside the benchmark logs) is given up.
- **`-O` for `eco make`:** the terminal parser gains one-letter aliases for value flags, used only by
  `-O` (alias of `--opt-level`). `--opt-level` stays the canonical name.
- **Darwin gets a working `ld -r`**, not an exclusion from object splitting.
- **Diagnostics stay environment variables, under two prefixes:** every report and census switch is
  `ECO_REPORT_<NAME>`, and every validator `ECO_VALIDATE_<NAME>` (table below). They change no generated
  code, so they sit outside the CLI/env parity rule: all of them are settable from the environment (and
  from `eco-config.json`), and only the two reports in the subset also get CLI flags. The old names are
  dropped, not kept as aliases; their users are migrated (step 4.3).

## CLI and environment subset

| Setting | CLI | Env |
|---|---|---|
| `native.optLevel` | `--opt-level=N`, `-ON` | `ECO_OPT_LEVEL` |
| `native.splitCodegen` | `--split-codegen=N` | `ECO_SPLIT_CODEGEN` |
| `native.parallelOpt` | `--parallel-opt=T` | `ECO_PARALLEL_OPT` |
| `mono.engine` | `--mono-engine=E` | `ECO_MONO_ENGINE` |
| `mono.lss.enabled` | `--mono-lss=on\|off` | `ECO_MONO_LSS` |
| `mono.lss.report` | `--mono-lss-report` | `ECO_REPORT_LSS` |
| `inline.{preMono,postMono,eta}Threshold` together | `--inline-threshold=N` | `ECO_INLINE_THRESHOLD` |
| `inline.report` | `--inline-report` | `ECO_REPORT_INLINE` |
| `borrow.enabled` (+ `reify`) | `--borrow=on\|off\|rc` | `ECO_BORROW` |

## Diagnostic variables

| Setting | New variable | Old variable |
|---|---|---|
| `inline.report` | `ECO_REPORT_INLINE` | `ECO_INLINE_REPORT` |
| `cse.report` | `ECO_REPORT_CSE` | `ECO_CSE_REPORT` |
| `list.report` | `ECO_REPORT_LIST` | `ECO_LIST_REPORT` |
| `gc.report` | `ECO_REPORT_GC` | `ECO_GC_REPORT` |
| `borrow.report` | `ECO_REPORT_BORROW` | `ECO_BORROW_REPORT` |
| `cafMemo.census` | `ECO_REPORT_CAF` | `ECO_CAF_CENSUS` |
| `hashedCensus` | `ECO_REPORT_HASHED` | `ECO_HASHED_CENSUS` |
| `constThunksReport` | `ECO_REPORT_CONST_THUNKS` | `ECO_CONST_THUNK_REPORT` |
| `mono.lss.report` | `ECO_REPORT_LSS` | `ECO_MONO_LSS_REPORT` |
| `mono.lss.arrowCensus` | `ECO_REPORT_LSS_ARROW` | `ECO_MONO_LSS_ARROW_CENSUS` |
| `mono.lss.qCensus` | `ECO_REPORT_LSS_CONSTRAINTS` | `ECO_MONO_LSS_QCENSUS` |
| `mono.lss.stamp.census` | `ECO_REPORT_ABI_CLONE` | `ECO_MONO_LSS_CENSUS` |
| `mono.stagingReport` | `ECO_REPORT_STAGING` | `ECO_STAGING_REPORT` |
| `mono.diffDump` | `ECO_REPORT_MONO_DIFF` | `ECO_MONO_DIFF_DUMP` |
| `repr.census` (a path) | `ECO_REPORT_CTOR=<path>` | `ECO_CTOR_CENSUS` |
| `mono.validate` | `ECO_VALIDATE_MONO` | `ECO_MONO_VALIDATE` |
| `repr.validate` | `ECO_VALIDATE_REPR` | `ECO_REPR_VALIDATE` |
| `borrow.validate` | `ECO_VALIDATE_BORROW` | (none) |

`qCensus` also checks the constraints it records; it is a report because its product is the census. The
runtime already reads `ECO_VALIDATE_FREELIST_DUP_SCAN`; no new name collides with it or with any other
variable read in C++.

Every other front-end `ECO_*` override in `Builder.Eco.Config` is retired. Out of scope: the variables read
in C++ (lowering knobs such as `ECO_SPLIT_MIN_FUNCS`, and the runtime's `ECO_GC_*` / `ECO_HEAP_CONFIG`, which
tune every eco-compiled program), and `ECO_HOME`.

## Steps

Each step lands with its tests; per the repo rules, a defect gets a failing (or XFAIL) test first, and the
full gate runs once at the end (step 7).

### 1. Backend fixes (C++ only)

1.1. One relocatable-link helper in the driver library, used by `EcoNativeDriver.cpp` and `eco-boot.cpp`:
     on Linux the linker `linkExecutable`'s profile picks (`resolveFile(bundledLinker)` for the bundle
     profiles, `systemLinker` for the host ones) with `-r -o`; on Darwin `darwinToolchain().clang` with
     `-r -arch <darwinArch> -o`, which the clang driver passes to ld64; none on Windows (COFF has no `-r`).
     No `ECO_LD`.
1.2. Object output is split-eligible wherever that helper exists (everywhere but Windows), in both the
     driver and eco-boot (`kCanRelinkObjects`).
1.3. On a failed relocatable link, remove the partial output as well as the partition objects.
1.4. Explicit `splitCodegen`: taken as given (PR 23), but never more partitions than defined functions;
     check that EcoSplit copes with the bound, and test it.
1.5. Delete `devOptO1` and `devEmitCodeGenLevel`: eco-boot's `--dev-opt-o1` and `--dev-emit-cg`,
     `EcoBackendJob`, `EcoNativeOptions`, `runNoInlineFunctionPipeline`'s parameter, the use in
     `EcoSplit.cpp`.
1.6. Comments: `EcoBackend.h` (`splitCodegen` field, `choosePartitionCountForCount`), `EcoNativeDriver.h`
     ("executable output only" on `splitCodegen` and `parallelOpt`), eco-boot's `--split-codegen` help.
1.7. Tests: a program lowered to `.o` with `ECO_SPLIT_MIN_FUNCS` set low and `--split-codegen=4`, linked
     and run (Linux; Darwin unverified without a Mac host); `choosePartitionCountForCount` for auto,
     explicit and the function-count bound.
1.8. Time `--parallel-opt=dev -O1` against the old `--dev-opt-o1` on the self-compile once, before 1.5
     lands, to confirm the decision.

### 2. Native settings through the driver boundary

2.1. `Compiler.Config`: a `NativeConfig` (`optLevel`, `splitCodegen`, `parallelOpt`) in `EcoConfig`, its
     decoder (`native` object), defaults, `clamp` (optLevel 0-3, parallelOpt one of the three words). Not
     in `Config.hash`: these settings change only lowering, not the front-end caches.
2.2. `Eco.NativeDriver.lowerAndLink` takes the settings (a record, or three arguments); its JS stub
     keeps the same arity; the kernel `NativeDriver.cpp` / `NativeDriverExports.cpp`,
     `eco_native_lower_and_link` and its weak stub in `eco_native_stub.cpp` take them too.
     `lowerAndLinkBytes` keeps its signature and the defaults (only `NativeDriverEmptyBytesTest` calls it).
2.3. `Terminal/Make.elm` `handleElfOutput` passes the configuration's `native` settings.
2.4. Delete PR 23's `envNativeOptions`.
2.5. Re-audit the kernel license manifest rows for `NativeDriver.cpp` and `NativeDriverExports.cpp`
     (`check-kernel-license-manifest.sh --update` after the audit lines).

### 3. eco-config.json completeness

3.1. Decode `list.report`, `cse.report`, `mono.diffDump`, `mono.validate` and `mono.stagingReport`, which
     the decoder ignores today, and drop that exception from `Compiler.Config`'s documentation.

### 4. Environment variables

4.1. `Builder.Eco.Config` keeps only the subset's variables and the diagnostic variables, under their
     new names; the rest of `applyEnvOverrides` goes.
4.2. An unrecognized value prints a warning on stderr naming the variable and the accepted values, and
     numbers are clamped as file values are (today only `ECO_MONO_ENGINE` warns).
4.3. Migrate every script and test that sets a renamed or retired variable (benchmark write-ups mention
     more, but do not run):
     - renamed: the seven `test/eco-elm/src/LssGap*.elm` tests (`ECO_MONO_LSS_ARROW_CENSUS` and
       `ECO_MONO_LSS_REPORT` in their `ENV:` directives), `benchmarks/multiset-census.py`,
       `benchmarks/flag-off-lss-solo.sh` and `benchmarks/mlir-workload-rail.sh` (`ECO_MONO_LSS_REPORT`),
       `test/eco-elm/src/MergeProbe.elm` (`ECO_INLINE_REPORT`), `benchmarks/ctor-census-bench.sh`,
       `scripts/ctor-census-selfcompile.sh` and `scripts/ctor-census.py` (`ECO_CTOR_CENSUS`),
       `benchmarks/fhr-matrix.sh` and `benchmarks/fhr-gc-points-runs.sh` (`ECO_GC_REPORT`),
       `test/scripts/staging-census.sh` (`ECO_STAGING_REPORT`);
     - retired: `test/eco-elm/src/AggPromoteTupleTest.elm`, whose `ECO_AGG_PROMOTE=1` is the default and
       can simply go.
4.4. A test that each old diagnostic name now does nothing and each new one sets its setting.

### 5. CLI flags and `-O`

5.1. `Terminal/Main.elm` `makeFlags` and `Terminal/Make.elm`: the subset's flags, parsed into overrides
     applied after the environment.
5.2. `Terminal/Terminal.elm`, `Chomp.elm`, `Error.elm`: an optional one-letter alias for a value flag,
     accepted as `-O2` and `-O 2`; shown beside the long name in `--help` and in unknown-flag
     suggestions. Only `--opt-level` gets one.
5.3. Tests: `-O2`, `-O 2`, `--opt-level=2`, a bad value (`-Ox`), an unknown short flag still refused,
     precedence (file < env < CLI).

### 6. Documentation

6.1. `docs/options.md`: the `native` settings, the CLI/env subset, the retired variables, the deleted
     eco-boot flags.
6.2. `Compiler.Config` and `Builder.Eco.Config` module documentation.

### 7. Gate

7.1. `--target full`, then `--target bootstrap` (stages 2-9; Stage 9b is the in-process `eco make` path
     these settings reach), then the heap-validate gate.

## Settled questions

- The census and report switches stay environment variables, renamed under `ECO_REPORT_` and
  `ECO_VALIDATE_` (2026-11-30), rather than one `--diagnostics=...` list or config files only.
- `aggPromote` (on by default; its one live user sets it to the default) and the other code-generator
rewrite switches stay in `eco-config.json` only.


## Implementation notes (2026-11-30)

Steps 1-6 are implemented. Where the code differs from the text above:

- **1.4:** `choosePartitionCountForCount` takes an explicit count as given but at most the number of defined
  functions, and at least 1.
- **1.7:** the tests are two `check-driver-cli.sh` checks (`split-object-split`, `split-object-many`): the
  fixture `test/codegen/order_from_sign.mlir` lowered to an object with `--split-codegen=3` and with
  `1000000` must link and print what the unsplit build prints. No unit test of
  `choosePartitionCountForCount`; `split-object-many` covers the bound end to end.
- **1.8:** measured before the deletion: `--parallel-opt=dev -O 1` 17.70 / 17.59 s, `--parallel-opt=dev
  --dev-opt-o1` 17.50 / 17.51 s on the self-compile (`eco-compiler-boot.mlir` to an object), objects
  132,848,752 and 132,849,136 bytes.
- **2.2:** the kernel takes the three settings as Ints before the Strings
  (`Int -> Int -> Int -> String -> String -> String -> Task String ()`); `Eco.NativeDriver.lowerAndLink`
  wraps them in a `Settings` record, and a negative one keeps the driver's default.
- **3.1:** a file cannot hold a negative number (`Compiler.Json.Decode`), so `clamp`'s negative
  `splitCodegen` case is reachable only from code.
- **4:** `Builder.Eco.Config` is now table-driven: `subset`, `diagnostics` and `retired`. A retired
  variable that is set prints a warning naming its replacement, so 4.4 is a unit test that no retired
  variable is read and that each renamed one's replacement is (`compiler/tests/Builder/Eco/ConfigTest.elm`);
  reading the environment itself is not unit-tested. No test sets a retired variable through `ENV:`; the
  `LssGap*` tests only name them in prose, which was updated.
- **5.2:** the alias is a rewrite of the command line before the flags are chomped
  (`Chomp.expandShortFlags` with `Terminal.Make.shortFlags`), not a change to the `Flag` type; `--help`
  names `-O` in `--opt-level`'s sentence. The setting flags are declared and chomped from the one list
  `subset` (`Terminal.Make.addSettingFlags`, `settingsChomper`).
- **Not in the plan:** `ECO_STAMP_GUARD_CENSUS` (read in `Compiler.Compile`, outside `Builder.Eco.Config`)
  keeps its name; the removed `--lazy-split` rows of `docs/options.md` went too.

