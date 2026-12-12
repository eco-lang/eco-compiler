# RD — Driver integration (`eco make --output=x.jar`) and a self-build bootstrap under the JVM

Research for the next JVM steps: plan 08 Part D (driver integration) and a JVM-hosted compiler
bootstrap. Read-only on `/work`. Scratch and experiment artefacts are in `/tmp/jvm2/rd/` (private
`ECO_HOME=/tmp/jvm2/rd/eco-home`). Line numbers are as of 2026-12-12. The companion table
`RD-compiler-kernels.tsv` lists every kernel the compiler's MLIR declares, its MLIR signature and
whether the Java kernel has it.

**Headline results**

- The JVM profile compiles the compiler itself without errors. It ran on the JS-hosted compiler
  (Stage 1 `guida.js`, solver + LSS), took 11:11 wall and 10.0 GiB peak RSS, and wrote 14.5 MB of
  MLIR bytecode (§6).
- `eco-jvmc` refuses the module only because of kernels (44 `Eco_Kernel_*` symbols) and five
  unsupported ops in 131 sites: `eco.int.bitmap_index` (128), `eco.span.cursor`/`require`/`extract`
  (5) and `eco.string.utf8_decode` (1). Two of these are profile gaps (§6.2).
- After a scratch-only rewrite, the module **lowers**. The result is 151 classes and 85,937 methods,
  an 18.4 MB jar, and a largest method of 23,715 bytes (36 % of the 64 KB limit). All classes
  load under `-Xverify:all` in 0.35 s. Run on the JVM, the program gets through `Platform.worker`
  start-up and stops at the first eco/system kernel with `NoClassDefFoundError:
  eco/kernel/elm/EcoSystem` (§6.4).
- Kernel gap for the compiler: 73 kernel functions in 15 modules are missing in Java, against 60
  elm/core functions that exist (§5).
- Micro-benchmark (Dict, closures, lists, recursion): **JVM 5.7 s, native 3.4 s, node 6.1 s**.
  So the JVM is about 1.7 times native and about as fast as node (§7).

---

# A. Driver integration

## 1. How `eco make` picks the output kind and hands off today

### 1.1 `Terminal/Make.elm` (compiler/src/Terminal/Make.elm)

| Piece | Lines | What it does |
|---|---|---|
| Module doc | 13-33 | The output kind comes from the file name alone: `.js`, `.html`, `.mlir` (bytecode unless `--text-mlir`), null device, and **every other name is a native executable**. |
| `type Output = JS \| Html \| MLIR \| ELF \| DevNull` | 164-169 | `ELF String` is "whatever `Eco.NativeDriver.lowerAndLink` makes of that path" (doc 155-162). |
| `FlagsData` | 120-137 | Includes `output : Maybe Output`, `textMlir`, `configPath`, `settings` (command-line settings), `buildDir`, `localPackage`. |
| `run` / `runWithStyle` / `runWithRoot` / `runHelp` | 190 / 204 / 213 / 256 | `runHelp` resolves bundled packages (`Stuff.resolveBundledPackages`) and opens a BackgroundWriter scope. It passes `{ configPath = flagsData.configPath, commandLine = flagsData.settings }` as the `EcoConfigLoader.Source` (line ~270). |
| `runHelpWithScope` | 277 | Takes the build-dir lock (`Stuff.withRootLockBuildDir`), then `checkDocsWithPaths`, then `getMode`. |
| **`loadDetailsAndBuild`** | 291-302 | **The config is loaded here**: `EcoConfigLoader.load configSource root` (293). **The settings hash is formed here**: `Details.load … (Just (Config.hash ecoConfig)) (shouldUseTypedOpt maybeOutput) …` (298). |
| `buildWithDetails` | 306-321 | Builds `BuildContext` (with `ecoConfig`) and calls `buildPaths … (shouldUseTypedOpt maybeOutput)`, then `handleArtifacts ctx`. |
| `shouldUseTypedOpt` | 326-336 | `MLIR` and `ELF` take the typed path. |
| `handleArtifacts` | 341-360 | Dispatches on the output kind; `ELF target` goes to `handleElfOutput`. |
| `handleMlirOutput` | 433-478 | `Generate.writeMonoMlirStreaming` (text) or `Generate.writeMonoMlirStreamingBytecode` to `target`, then `Reporting.reportGenerate`. Fails with `MakeNonMainFilesIntoJavaScript` when a root has no `main`. |
| `nativeSettings` | 483-497 | `Config.NativeConfig` → `Eco.NativeDriver.Settings {optLevel, splitCodegen, parallelOpt}`. |
| **`handleElfOutput`** | 514-600 | `tempMlirPath = <stuff>[/<builddir>]/build/eco-<basename target>.mlir` (534-541). Writes MLIR (bytecode unless `--text-mlir`), runs `GcPoints.preLink gcCfg` (582), then **`Eco.NativeDriver.lowerAndLink (nativeSettings ctx.ecoConfig.native) tempMlirPath target rootModuleName`** (587). The error is mapped by `Exit.MakeBadGenerate << Exit.GenerateNativeDriverError` (589). On success the temp file is removed (593) and `reportGenerate` runs. On failure the temp file is kept. |
| `output` parser, `parseOutput` | 906-946 | `isDevNull` → `DevNull`. A bare `.html`/`.js`/`.mlir` name is rejected (929). Otherwise `hasExt` picks `Html`/`JS`/`MLIR`, an empty name is rejected, and **every other name → `ELF`** (945). `hasExt` is at 1172 and `isDevNull` at 1179. |
| Flags in `Terminal/Main.elm` | 222-223, 265, 273, 304, 311, 313 | `--output` (`Chomp.chompNormalFlag "output" Make.output Make.parseOutput`), `--text-mlir`, `--config`. |

Errors: `Builder/Reporting/Exit.elm:2687` declares `GenerateNativeDriverError String`, and 2813-2829
renders it as "NATIVE LOWERING ERROR" with ELF/linker wording.

### 1.2 Config loading and the settings hash

- `Builder/Eco/Config.elm:57-61` `load`: `loadBase source.configPath root` (the `--config` file, or
  `root/eco-config.json`, or `Config.default` when that file is absent; a missing explicit file is
  `MakeConfigNotFound`, 68-98), then `applyEnvOverrides` (382), then the command-line settings in
  order. The environment carries only `subset` (179-237: opt-level, split-codegen, parallel-opt,
  mono-engine, mono-lss, inline-threshold, borrow) plus the `ECO_REPORT_*`/`ECO_VALIDATE_*`
  diagnostics (239). The codegen and representation switches are **file-only**; their old variables
  are `retired` and only warn (288-310).
- `Compiler/Config.elm:1282` `hash`: a `|`-joined token list over every artifact-affecting setting.
  Excluded: report settings, `gc`, `borrow`, **all `native` settings** and others (doc 1267-1280).
  Many switches add a token only when on, or only when non-default; `spanIntrinsics` adds `span=0`
  only when off (SPAN_020).
- `Builder/Deps/Details.elm:576-640`: **one stored `configHash` per build dir**. If it differs,
  `regenerate` runs, and fresh details have "no local modules", so every local module is rebuilt.
  Package artifacts are configuration-independent (profile.md §1).

### 1.3 The native `eco`

The unified `eco` (Stage 9b, `compiler/CMakeLists.txt:~1089` `add_executable(eco …)` +
`eco_apply_unified_link` at 830) links `EcoNativeDriverStatic`
(`runtime/src/codegen/CMakeLists.txt:802-844`) **whole-archive/force-load**. That makes the strong
`eco_native_lower_and_link` (`EcoNativeDriver.cpp:1486`, bytes form at 1502) replace the weak
stand-ins in `runtime/src/codegen/eco_native_stub.cpp:20,30`. Those stand-ins return -1 and live
in `EcoEntryStatic`/`EcoEmbedStatic`. The C contract is `runtime/src/codegen/EcoNativeAPI.h:25-56`.

The call chain is: Elm `Eco.NativeDriver.lowerAndLink`
(`eco-kernel-cpp/src/Eco/NativeDriver.elm`) → `Eco.Kernel.NativeDriver.lowerAndLink` →
`Eco_Kernel_NativeDriver_lowerAndLink` (`eco-kernel-cpp/src/eco-kernel/NativeDriverExports.cpp`,
under `ECO_KERNEL_GUARD`) → `NativeDriver.cpp:122-140`, which packs a Task binding. Its body
(`lowerAndLinkBody`, 33-80) decodes the strings and **runs the whole lowering and link
synchronously on the eco thread**. A non-zero rc becomes
`failString("Eco.NativeDriver.lowerAndLink: lowering/linking failed (rc=N)")`, which returns as the
Task's `String` error and then as `GenerateNativeDriverError`.

The kernel is also registered in these places:

- `compiler/src/Compiler/Monomorphize/Solver/KernelSetFacts.elm:1178-1187` (`TypeFaithful {scope = Inert}`);
- `compiler/src/Compiler/IR/Kernel/Visibility.elm:335-336` (`lowerAndLink`) and `440-441` (`lowerAndLinkBytes`, `Inspects Bytes`);
- `eco-kernel-cpp/elm.json` (exposes `Eco.NativeDriver`);
- `eco-kernel-cpp/CMakeLists.txt:161-197` (`EcoKernel_NativeDriver`);
- `runtime/src/codegen/CMakeLists.txt:871` (`ECO_KERNEL_MODS … NativeDriver …`);
- the per-platform kernel lists in `eco_apply_unified_link`.

### 1.4 The JS-hosted compiler (Stage 1 `guida.js`, Stages 2-5 `eco-boot*.js`)

- `--output=x.mlir` works with no C++. MLIR is generated in Elm and written through the
  eco/system file kernels (R4 §1.3, re-verified here: the compiler itself and a benchmark program).
- **Native output is not possible under node.** The JS kernel
  `eco-kernel-cpp/src/Eco/Kernel/NativeDriver.js:13-18` always fails. I reproduced this:
  `node compiler/bin/index.js make src/Bench.elm --output=bench.jar` builds the whole typed program,
  writes `eco-stuff/0.2.0/nat/build/eco-bench.jar.mlir`, then reports
  `NATIVE LOWERING ERROR … Eco.NativeDriver.lowerAndLink is not available in the JS bootstrap`.
  The `.mlir` is kept, as `handleElfOutput` documents.
- `compiler/bin/index.js` requires `GUIDA_JS_PATH` (default `../../build/compiler/build-xhr/bin/guida.js`).
  Under node, the compiler's `applicationPath` is the JS file's own path
  (`system-kernel-cpp/src/Eco/Kernel/System.js:44`, `module.filename`). That is what
  `Utils.nodeGetDirname` (`compiler/src/Utils/Main.elm:1688`) and
  `Stuff.resolveBundledPackages` (`Builder/Stuff.elm:358-405`, `<bin>/../share/eco/...`) see.
- Doc drift: `docs/bootstrap.md` ("CLI shape") says `--output=foo.mlir` gives "MLIR text". It gives
  **bytecode**; text needs `--text-mlir`.

## 2. Design for `.jar`

### 2.1 The Output variant (Make.elm)

1. `type Output = … | Jar String` (164). Document it in 155-162 and in the module doc 21-33.
2. `parseOutput` (924-946): add `".jar"` to the bare-name rejection list at 929, and put
   `else if hasExt ".jar" name then Just (Jar name)` before the `ELF` fallback. Update the doc at
   918-921 and add `"output.jar"` to `output.examples` (912). `.jar` stops meaning "native
   executable named x.jar".
3. `shouldUseTypedOpt` (326): `Just (Jar _) -> True`.
4. `handleArtifacts` (341): `Just (Jar target) -> handleJarOutput ctx target artifacts`.
5. `handleJarOutput`: a sibling of `handleElfOutput`. It uses the same `getNoMains` check and the
   same temp file (`<stuff>[/<builddir>]/build/eco-<name>.mlir`, always **bytecode**: ignore
   `--text-mlir`, or allow it for debugging since `eco-jvmc` reads both). It skips
   `GcPoints.preLink`; the JVM lowering peaks at 0.67 GB on the whole compiler, measured in §6.3,
   so the collection buys little. It then calls the new kernel
   `Eco.NativeDriver.lowerToJar mlirPath target rootModule` and maps the error to a new
   `Exit.GenerateJvmDriverError String` with its own report ("JVM LOWERING ERROR"; the existing
   text speaks of RS4GC and ld). It removes the temp file on success and calls `reportGenerate`.
6. Tests: extend `compiler/tests/Terminal/MakeTest.elm` (today: `.js`/`.html`/`.mlir` bare-name
   rejection) with `".jar"` → `Nothing` and `"x.jar"` → `Just (Jar "x.jar")`, plus a case showing
   that `x` is still `ELF`.

### 2.2 Configuration: the profile becomes the build's config

**Where to apply it.** In `loadDetailsAndBuild` (Make.elm:293):
`EcoConfigLoader.load configSource root |> Task.map (forJvm maybeOutput)`. When the output is
`Jar`, this forces the JVM keys **after** file, environment and command line, so nothing can
switch them back. The result feeds both `Config.hash` (298) and `BuildContext.ecoConfig`, so the
forced keys reach the hash and the cache is keyed correctly with no extra work.

**Forced keys** are those whose alternative the lowering cannot take or that change semantics.
They are listed in profile.md §2 and `JvmFunction.cpp:171-208` `profileHintFor`.

| Key | Forced to | Why |
|---|---|---|
| `repr.taggedUnions` | false | `eco.tag_word`/`untag`/`word_tag` unsupported |
| `repr.nullableMaybe` (and `nullableUser`) | false | `eco.is_word`, `eco.constant.spare` unsupported |
| `repr.eraseWrappers`, `repr.eraseUnboxed` | false | no op, but the printer and kernels must see declared constructors (profile.md §2). Force for one canonical hash |
| `repr.sretCtors`, `sretResults`, `sretFresh`, `sretTailFuncs`, `psplitParams` | false | multi-result `func.func`, `eco.to_heap`/`from_heap` |
| `aggPromote` | false | SSA aggregate types, `eco.make.tuple*` |
| `hashIntrinsic`, `hashedSpine` | false | `eco.hash*` |
| `bytesFusion.enabled` | false | `eco.bytes.*`. **Not enough on its own**: decode fusion is ungated, see §6.2 |
| `kernelGcLeaf` | false | attribute only, but force for hash stability |
| `arrayTemplates` | false | `eco.array.*` templates |
| `spanIntrinsics` | false | span ops |
| `list.chunks` | **true** | semantics: List.map callback order (profile.md §2.1, JVM_LIST_001) |
| `stringLengthOp` | **true** | turning it off still crashes the compiler (profile.md §2, CGEN_038 bug) |

**User-settable** (they do not change which ops appear, or the lowering handles both forms):

- every `inline.*`, `mono.*` (engine, LSS), `cse.*`, `constThunks`, `callPurityAttrs`,
  `ctorInline`, `valueEq`, `appendSplit`, `stringOrderIntrinsic`, `list.consIntrinsic`,
  `repr.knownCtorCase`;
- `cafMemo.*` (on by default; D7 wants the memo slots, and off just gives plain functions);
- `borrow.*` (analysis only, not in the hash), the diagnostics, `gc.*`;
- `native.*` (ignored for a jar; not in the hash).

The environment variables that remain (`ECO_MONO_ENGINE` etc.) are therefore harmless. The
"strip every `ECO_*`" rule (profile.md §1) is only needed today because the standalone path does
not force.

When a user's `eco-config.json` (or `--config`) sets a forced key to the other value, warn on
stderr through the existing `warn` (`Builder/Eco/Config.elm:438`), for example
`eco: repr.taggedUnions=true is ignored for .jar output (the JVM backend needs false)`. Do not
fail: a project-wide `eco-config.json` tuned for native should still build a jar.

**Where the profile lives.** It should be an embedded constant in the compiler:
`Compiler.Config.jvmProfile : EcoConfig -> EcoConfig` (the forcing function) beside `default`
(694). A file would have to be found at run time on all three hosts, and the profile is part of the
compiler's contract with its own lowering, not user data. `test/jvm/eco-jvm-profile.json` becomes
a fixture checked against the constant. Add an elm-test asserting
`D.fromByteString Config.decoder profileJson == jvmProfile Config.default`, plus a hash-equality
assertion, so the standalone path (`run-jvm-e2e.js`, `jvm-compile-corpus.sh`) and `--output=x.jar`
cannot drift. Alternatively, have the runner stop passing `--config` once `.jar` exists.

**Cache consequence.** The settings hash differs between native and jar builds, and there is one
stored hash per build dir (§1.2). So `eco make --output=app` followed by `--output=app.jar` in the
same project and build dir **re-solves the details and recompiles every local module each time**.
The fix is to put jar builds in their own build dir by default: when `Jar` and no `--builddir` is
given, use `jvm` (or `<builddir>-jvm` when one is given). The hook is `runHelpWithScope` (277),
which is called with `maybeBuildDir`, so the change belongs in `runHelp` where `flagsData.buildDir`
is read. Package artifacts are shared (configuration-independent).

### 2.3 Invoking the lowering from each host

There is one Elm entry and three kernel implementations, which follows the "each kernel exists in
JS and C++ with the same behaviour" contract (bootstrap.md "Outside inputs"). Add it to the
existing module, without a new one:

```elm
-- eco-kernel-cpp/src/Eco/NativeDriver.elm
lowerToJar : String -> String -> String -> Task String ()
lowerToJar mlirPath jarPath rootModule =
    Eco.Kernel.NativeDriver.lowerToJar mlirPath jarPath rootModule
```

Extending `Eco.NativeDriver` reuses the library `EcoKernel_NativeDriver`, its CMake wiring, the
elm.json exposure and the Stage-1 generated copy. A new module `Eco.JvmDriver` would need all of
those added too (eco-kernel-cpp/elm.json, CMakeLists 161-197, `ECO_KERNEL_MODS` at
runtime/src/codegen/CMakeLists.txt:871, the three link lists in `eco_apply_unified_link`, and
Stage-1 kernel generation).

**(a) Native `eco`: in process.**

| File | Change | Analogue |
|---|---|---|
| `runtime/src/codegen/EcoNativeAPI.h` | `int eco_jvm_lower_to_jar(const char *mlirPath, const char *jarPath, const char *mainClass, const char *runtimeJar);` with 0 = ok, -1 = unavailable, 1 = lowering error. Add a way to return the message, e.g. `const char *eco_jvm_last_error(void)` or an `char **errOut` out-parameter, because `eco-jvmc`'s errors are text lists (`eco-jvmc.cpp:88-99`) and the kernel should show them, not `rc=1` | `eco_native_lower_and_link` (45) |
| `runtime/src/codegen/eco_native_stub.cpp` | weak stand-in returning -1 | lines 20, 30 |
| new `runtime/src/codegen/jvm/EcoJvmDriver.cpp` | strong definition: parse (`mlir::parseSourceFile`, as `eco-jvmc.cpp:59-77`), `eco::jvm::lowerModule`, `JarWriter`, plus runtime bundling (§2.4). Factor the body of `eco-jvmc.cpp:main` into `int eco::jvm::lowerFileToJar(opts, errors)` so the tool and the library share it | `EcoNativeDriver.cpp:1486` |
| `runtime/src/codegen/jvm/CMakeLists.txt` | new `add_library(EcoJvmDriverStatic STATIC JvmLowering.cpp JvmSymbols.cpp JvmTypes.cpp JvmTypeTable.cpp JvmFunction.cpp JvmOps*.cpp EcoJvmDriver.cpp)` linking `EcoJvmClassFile EcoDialect MLIRIR MLIRParser MLIRFuncDialect MLIRArithDialect MLIRSCFDialect` (exactly `eco-jvmc`'s list, lines 46-66). Build it under `ECO_JVM_BACKEND`, but not `EXCLUDE_FROM_ALL` once `eco` needs it. No LLVM codegen libraries: `eco` already links MLIR through `EcoNativeDriverStatic` (834), so the added size is the lowering itself (`libEcoJvmClassFile.a` is 2.9 MB unstripped) | `EcoNativeDriverStatic` (802-844) |
| `compiler/CMakeLists.txt` `eco_apply_unified_link` (830-…) | whole-archive/force-load `EcoJvmDriverStatic` beside `EcoNativeDriverStatic` in the Apple, Windows and ELF branches; also `eco-quick` | the `EcoNativeDriverStatic` entries |
| `eco-kernel-cpp/src/eco-kernel/NativeDriver.{hpp,cpp}`, `NativeDriverExports.cpp`, `KernelExports.h` | `lowerToJar(uint64_t mlirPath, uint64_t jarPath, uint64_t root)`, a binding body calling `eco_jvm_lower_to_jar`, and `HPtr Eco_Kernel_NativeDriver_lowerToJar(HPtr, HPtr, HPtr)` under `ECO_KERNEL_GUARD` (checked by `check-eco-kernel-guard.sh` in `full`) | `lowerAndLink` (NativeDriver.cpp:122-140, Exports 8-17) |
| `eco-kernel-cpp/src/Eco/Kernel/NativeDriver.js` | the JS implementation (b) | lines 13-18 |
| `compiler/src/Compiler/Monomorphize/Solver/KernelSetFacts.elm` | `( ( "Eco", "NativeDriver", "lowerToJar" ), TypeFaithful { scope = Inert } )` | 1178-1187 |
| `compiler/src/Compiler/IR/Kernel/Visibility.elm` | add `"lowerToJar"` to `( "NativeDriver", [ "lowerAndLink" ] )` | 335-336 |
| `compiler/src/Builder/Reporting/Exit.elm` | `GenerateJvmDriverError String` and its report | 2687, 2813 |
| `design_docs/invariants.csv` | a JVM_* row for the driver contract (profile forced by the driver, temp-file policy) | JVM_PROFILE_001 |
| `docs/jvm-backend.md`, `docs/bootstrap.md` "CLI shape", `design_docs/theory/backend/jvm-backend.md` | drop "not an output kind" | — |

The call is synchronous on the eco thread, like `lowerAndLink`. The lowering of the 14.5 MB
compiler module took 5 s and 0.67 GB, so that is acceptable.

**(b) JS-hosted compiler: spawn `eco-jvmc`.** `NativeDriver.js` `_NativeDriver_lowerToJar` uses
`require('child_process').spawnSync(jvmc, [mlirPath, '-o', jarPath, '--bundle-runtime', runtimeJar])`
(eco/system's `ChildProcess.js` already uses child_process under node). On a non-zero status it
fails with stderr's text. Lookup order:

1. `ECO_JVMC` (absolute path to `eco-jvmc`); `ECO_JVM_RUNTIME_JAR` for the runtime jar.
2. Build-tree sibling: both `guida.js` (`build/compiler/build-xhr/bin/`) and `eco-boot*.js`
   (`build/compiler/build-kernel/bin/`) sit at `build/compiler/<x>/bin`, so `<dirname of the JS
   file>/../../../runtime/src/codegen/jvm/eco-jvmc` and `…/../../../jvm/eco-runtime.jar` reach the
   CMake outputs (`build/runtime/src/codegen/jvm/eco-jvmc`, `build/jvm/eco-runtime.jar`). Use
   `module.filename` / `GUIDA_JS_PATH`, as `System.js:44` does.
3. `eco-jvmc` on `PATH`.

If none is found: `"Eco.NativeDriver.lowerToJar: eco-jvmc not found (set ECO_JVMC)"`.

Option: the same could be written in Elm with `ChildProcess.run`
(`system-kernel-cpp/src/ChildProcess.elm:300`, `Task FailedRun SuccessfulRun`, `NoShell`), in
`handleJarOutput` on hosts without the in-process driver. That would need a host test in Elm, and
the kernel form keeps Make.elm host-agnostic. Recommend the kernel form.

**(c) JVM-hosted compiler.** The Java kernel `eco.kernel.eco.NativeDriver.lowerToJar` should spawn
`eco-jvmc` with `ProcessBuilder`. Find it through `ECO_JVMC`, then `eco.home`-relative or
jar-relative (`Main.class.getProtectionDomain().getCodeSource()`), then `PATH`. Run it on a
service thread and resume the Task from the completion queue (§5.3). The FFM API (final since
JDK 22, so available in the pinned JDK 27) could load a `libEcoJvmDriver.so`. That would need a
second shared build of MLIR+dialect (about 35 MB) per platform, which buys nothing for a
once-per-build call. **Subprocess.** `lowerAndLink` in the Java kernel fails with "not available
on the JVM", as the JS stub does.

### 2.4 The runtime in the output jar, Main-Class, what `eco make` prints

- **Bundle, preferred.** One runnable jar, `java -jar app.jar`. `eco-runtime.jar` is 109 KB
  (`build/jvm/eco-runtime.jar`) against 18 KB for a small program and 18.4 MB for the compiler, so
  copying it is cheap. `JarWriter` writes STORED entries only, with no inflater (README: std C++
  only). The cheapest correct route is to build `eco-runtime.jar` **uncompressed**
  (`jar --create --no-compress`, at `jvm/CMakeLists.txt:63`). The bundler then copies entries
  verbatim from the central directory, reusing their CRCs, with a small STORED-only reader in
  `EcoJvmClassFile`. Merge rules:
  - the program's classes live under `eco/program/`, the runtime's under `eco/runtime/` and
    `eco/kernel/`;
  - a name collision is an error;
  - the runtime jar's manifest is dropped;
  - entries are sorted as `JarWriter` already does (JVM_CGEN_007 determinism holds).

  Add `--bundle-runtime <jar>` to `eco-jvmc`. Keep `--class-path` (eco-jvmc.cpp:44) for the
  unbundled development form.
- **Main-Class**: `eco.program.Main` (eco-jvmc default `--main-class`, eco-jvmc.cpp:41). The
  driver could pass the root module, e.g. `--main-class eco.program.Main` unchanged, keeping
  `rootModule` only for messages. The native `__eco_root_module` symbol is for the N-API addon and
  has no JVM use.
- **Where `eco-runtime.jar` lives when shipped.** Use the existing bundle resolver
  `eco::config::resolveFile` (`runtime/src/codegen/EcoBootConfig.cpp:60-91`): `ECO_RUNTIME_DIR`,
  then `<exe>/../lib/eco-runtime/<subdir>/<basename>`, then the configure-time `buildPath`. Add a
  `RuntimeFile {"eco-runtime.jar", "jvm", "${ECO_JVM_RUNTIME_JAR}"}` row to the generated
  boot-config header (`runtime/src/codegen/CMakeLists.txt:1210-1250`). Install it as
  `<prefix>/lib/eco-runtime/jvm/eco-runtime.jar`, beside the layout listed at
  `CMakeLists.txt:714-771`.
- **Prints.** The same as every other output: `Reporting.reportGenerate`
  (`Builder/Reporting.elm:810-834`), "Success! Compiled N modules." then `Main ───> app.jar`.
  Optionally add one hint line, such as `Run it with: java -jar app.jar (JDK 27+)`, which the JS
  and HTML outputs do not have. Keep it out of `--report=json`. Lowering warnings
  (`prog.warnings`) go to stderr.
- **Packaging (out of scope candidates).** CPack (`cmake/CPackProjectConfig.cmake`) and the
  install rules (`CMakeLists.txt:714-771`) need the runtime jar. The static-musl `eco` must also
  build `EcoJvmDriverStatic` under musl; it is std C++20, but MLIR is already in that link. There
  is no JDK in the bundle: running a jar is the user's JDK 27, and `eco make` does not need a JDK.
  On macOS and Windows the JVM path is untested (docs/jvm-backend.md "Limitations").

## 3. Tests for the driver

- **What exists.** `run-driver-cli-tests` (`CMakeLists.txt:1792-1804`,
  `test/scripts/check-driver-cli.sh`) checks `eco-boot-native`'s command line only, with no
  `eco make`. `run-compiler-io-tests` (`compiler/CMakeLists.txt:324-333`,
  `test/scripts/compiler-io.test.js`) builds `test/compiler-io/IoProbe.elm` with Stage 1 and tests
  the compiler's IO wrappers (canonicalize, rmdir, local-package cache, `eco install` at EOF).
  `test/scripts/cli-errors.test.js` drives `index.js make` for error reports. Elm unit tests are
  in `compiler/tests/Terminal/{MakeTest,MakeSettingFlagsTest,LocalPackageFlagTest}.elm`.
- **To add:**
  1. `MakeTest.elm`: `.jar` parsing (§2.1) and `jvmProfile` = fixture (§2.2).
  2. A node test (`test/scripts/jar-output.test.js`, in `run-compiler-io-tests` or a new target
     depending on `guida eco-jvmc jvm-runtime jvm-jdk`). It builds `test/elm/src/AddTest.elm`
     with `--output=x.jar` through Stage 1 using `ECO_JVMC`, runs `java -jar x.jar`, and checks
     stdout and stderr. It should also check:
     - a `-- EXIT:`-style status;
     - that the project's `eco-config.json` with `repr.taggedUnions: true` gives the warning and a
       working jar;
     - that native then jar then native in one project does not rebuild local modules (builddir
       separation, §2.2);
     - that a missing `eco-jvmc` gives the new error report;
     - that the jar's bytes equal `eco-jvmc` run by hand on the same MLIR (driver ≡ tool).
  3. In `check-driver-cli.sh`-style shell (after Stage 9): `eco make --output=x.jar` with the
     in-process driver, comparing the jar byte for byte with (2)'s.
  4. `jvm-e2e` in `full` through the `_full_*` optional-suite pattern (plan 08 Part D).
     Optionally a `--via-driver` mode in `run-jvm-e2e.js` that uses `--output=x.jar` instead of
     `.mlir` + `eco-jvmc`.

---

# B. Bootstrap under the JVM

## 4. The existing chain

Recipes are in `compiler/CMakeLists.txt`; docs in `docs/bootstrap.md` and
`design_docs/theory/workflow/bootstrap.md:16-34`.

| Stage | CMake target | Host | Input → output | Check |
|---|---|---|---|---|
| 1 | `guida` (217, in ALL) | stock elm 0.19.1, unoptimized | compiler src → `build/compiler/build-xhr/bin/guida.js` (post-processed, JS kernels linked) | — |
| Gate A | `full` | node (JIT runner through Stage 1) | E2E suite | JIT E2E |
| 2 | `eco-boot` (466) | node: guida.js | → `build-kernel/bin/eco-boot.js` | — |
| 3 | `eco-boot-2` (491) | node: eco-boot.js | → `eco-boot-2.js` | — |
| 4a/4b | `eco-boot-3` (521) / `eco-boot-verify` (524-534) | node: eco-boot-2.js | → `eco-boot-3.js`; stamp | **JS fixed point** `eco-boot-2.js == eco-boot-3.js` |
| Gate B | `run-aot-e2e` (test/CMakeLists.txt) | eco-boot-2.js + eco-boot-native | AOT E2E | AOT E2E |
| 5 | `eco-compiler-mlir` (605; recipe 545-603, waits for 4b at 599) | node: `eco-boot-2-runner.js`, `ECO_MONO_ENGINE=subst`, `--stack-size=65536 --max-old-space-size=16384 --expose-gc` | → `eco-compiler.mlir` | timed (`timing-stage5.txt`) |
| 6 | `eco-compiler` (629) | eco-boot-native | → `eco-compiler` (ELF) | — |
| 7a/7b | `eco-compiler-boot` (686) | native eco-compiler (solver+LSS) / eco-boot-native | → `eco-compiler-boot.mlir` → `eco-compiler-boot` | timed |
| 8a/8b/8c | `bootstrap` (stamp 736-754) | native | → `eco-compiler-boot-2.mlir` → `eco-compiler-boot-2` | **native fixed point**: ELF bytes on Linux, MLIR bytes on macOS/Windows |
| 9a/9b | `eco` (9a at 801 waits for 8c), `eco-quick`, `eco-verify` (1213) | native | → `eco-stage9.o` → `eco`; `eco` builds `eco-2` | 9b only "it works" (no byte compare) |

The common compile line for the compiler is:

```
make --optimize --kernel-package eco/compiler
     --local-package eco/kernel=<repo>/eco-kernel-cpp
     --local-package eco/system=<repo>/system-kernel-cpp
     --output=bin/<x>.mlir <repo>/compiler/src/Terminal/Main.elm
```

It runs in the shadow root `build/compiler/build-kernel` (its `elm.json` comes from
`compiler/cmake/bootstrap/build-kernel/elm.json`; `src`, `version` and `src-kernel` are links).

**Host independence is already tested.** `run-mlir-equivalence` (`test/mlir_equivalence_main.cpp:1-14,
254-326`) compiles every E2E test with Stage 2 (`eco-boot.js` on node) and Stage 6 (native
`eco-compiler`) and requires **byte-identical MLIR bytecode**. The native fixed point on
macOS/Windows also compares MLIR. So MLIR output is defined to be a function of source and
configuration, not of the host.

**Recorded wall times** (Dec 6 bootstrap, `/tmp/x7k/repo/build/compiler/build-kernel/timing-stage*.txt`;
the current `/work/build` has no bootstrap outputs):

| Stage | Wall | Peak RSS |
|---|---|---|
| 5 (node, subst) | 6:41 | 9.7 GiB |
| 7a (native, solver+LSS, cold) | 1:10.6 | 7.0 GiB |
| 7b (lowering + link) | 1:24 | 8.7 GiB |
| **This research:** Stage-1 guida.js, solver+LSS, JVM profile (§6) | 11:11 | 10.0 GiB |

Each `eco-boot*.js` is 9.2 MB, `eco-compiler-boot.mlir` 14.1 MB. Earlier profile (Aug,
`design_docs/kernel-boundary/kernel-census-time-stage7a-2026-08-13.txt`): Stage 7a subst at
3:28 wall, 41.5 % of its CPU in GC, 32.8 % Elm, 3.3 % kernels, and **3.68 billion kernel calls**
(`kernel-census-dynamic-stage7a.txt`; Utils.compare 1.95 G, equal 0.28 G, List.cons 0.19 G). Many
of those are intrinsics today.

## 5. What the compiler needs from its host

Source: the kernel declarations in the self-compile MLIR made under the profile
(`/tmp/jvm2/rd/self/bin/compiler-jvm.mlir`). The full list with signatures is in
`RD-compiler-kernels.tsv`. There are 133 kernel functions in 22 modules: **60 exist in Java, 73
do not.** "In Java" means a method of that name exists in `jvm/kernel/src/eco/kernel/elm/`; the
descriptors are not checked here (run `test/scripts/jvm-check-kernel-abi.sh` against the self
census).

| Kernel module (package) | Functions the compiler references | In Java |
|---|---|---|
| Elm.String (elm/core) | all, cons, contains, endsWith, filter, foldl, foldr, fromList, indexes, join, lines, map, reverse, slice, split, startsWith, toFloat, toInt, toLower, toUpper, trim, trimLeft, uncons, words (24) | **yes, all 24** |
| Elm.JsArray (elm/core) | appendN_Int, empty, foldl, foldr, indexedMap_Int, initializeFromList_Int{,_Char,_Int}, initialize_Int{,_Int}, length, map, push, push_Int, removeIndex, singleton, slice_Int, unsafeGet_Int, unsafeInsert, unsafeSet{,_Int} (21) | **yes, all** |
| Elm.Scheduler (elm/core) | andThen, fail, onError, spawn, succeed, succeed_Int | **yes** |
| Elm.Platform (elm/core) | batch, leaf, registerFlagsType, worker | **yes** (no ports in the compiler: `__eco_register_ports` only registers flags type 1) |
| Elm.List / Char / Utils (elm/core) | List.fromArray, sortBy, toArray; Char.toLower; Utils.append | **yes** |
| Elm.Bytes (elm/bytes) | decode, decodeFailure, encode, getStringWidth, read_bytes, read_f64, read_i32, read_string, read_u16, read_u32, read_u8, width (12) | **no** |
| Elm.Json (elm/json) | addEntry, addField, decodeField, decodeInt, decodeString, emptyArray, emptyObject, encode, encodeNull, map2, runOnString, succeed, wrap, wrap_Int (14) | **no** |
| Elm.Regex (elm/regex) | findAtMost, fromStringWith, never | **no** |
| Elm.Time (elm/time) | now | **no** |
| Eco.MVar (eco/kernel) | new, put, read, take, drop | **no** |
| Eco.Crash (eco/kernel) | crash, crash_Char, crash_Int | **no** |
| Eco.GC (eco/kernel) | majorGC | **no** (can be `System.gc()` or a no-op; output must not depend on it, build-driver.md:107) |
| Eco.Hash (eco/kernel) | stringWithSeed | **no** (hash over UTF-16 code units mod 2^26, `eco-kernel-cpp/src/eco-kernel/Hash.cpp`; Java `charAt` matches) |
| Eco.NativeDriver (eco/kernel) | lowerAndLink | **no** (stub that fails; plus `lowerToJar` spawning eco-jvmc, §2.3c) |
| Eco.FileSystem (eco/system) | appendFile, close, currentWorkingDirectory, fsync, homeDirectory, listDirectory, makeDirectory, open, readFile, realpath, remove, rename, stat, utimes, writeFile, writeFromOffset (16) | **no** |
| Eco.Stream (eco/system) | cancelReadable, carryAppend, carryLine, read, readChunk, stringToUtf8, utf8ToString, write (8) | **no** |
| Eco.System (eco/system) | environment, exitWithCode, getEnvironmentVariables | **no** |
| Eco.Terminal (eco/system) | isTerminal | **no** |
| Eco.FNV (eco/system) | hash, hashed, value | **no** |
| Eco.HttpStream (eco/system) | send | **no** |

Two intrinsic ops stand in for kernels:

- `Bitmap.index`/`popCount32` (eco/system, used by `Kv`) compile to `eco.int.bitmap_index` and
  `eco.int.popcount32` (`compiler/src/Compiler/IR/Kernel/Intrinsics.elm:483-497`). There is no
  config switch for these; see §6.2.
- `Utils.compare`/`equal` etc. are intrinsics (`eco.value.eq`, `*.cmp_order`, `string.cmp3`) on
  the JVM path.

### 5.1 The lowering side

`eco-jvmc` binds only `Elm_Kernel_*` → `eco/kernel/elm/<Module>` (`JvmSymbols.cpp:16, 131-142`)
and rejects every `Eco_Kernel_*` (134). The bootstrap needs a second binding rule, for example
`Eco_Kernel_<M>_<f>` → `eco/kernel/eco/<M>.<f>`, with the same descriptor derivation (JVM_KERN_001
extended, `jvm-check-kernel-abi.sh` extended).

### 5.2 Hard parts

- **The scheduler and asynchronous IO.** eco/system bindings park a Task and resume it from a
  service's completion (`design_docs/theory/kernels/system-libraries.md:41-89`: worker pool,
  stream poller, reactor). The JVM scheduler has a run queue and a timer queue only
  (`jvm-backend.md` "The scheduler"; `jvm/kernel/src/eco/kernel/platform/EventLoop.java`). It
  needs a thread-safe completion queue drained on the eco thread, plus "holds" so the loop does
  not exit while IO is pending. The simplest correct first cut is synchronous IO inside the
  binding body (as the native NativeDriver binding does), which gives up overlap but not
  correctness.
- **MVars and "parallel" builds.** The build driver's parallelism is cooperative task
  concurrency on one eco thread over MVars (build-driver.md:37; system-libraries.md:25). The MVar
  stores the Elm value itself. A Java port is a table `long id → (value | waiters queue)`. It needs
  no Java threads, but must reproduce the wake-up order (FIFO, as native) so scheduling is
  deterministic.
- **Binary file IO at scale.** `.ecot`/`.dat` caches and the 14.5 MB MLIR output go through
  `Bytes.encode`/`decode`, `read_*`, `writeFile`/`writeFromOffset`. Bytes kernels are hot
  (Aug census: `getStringWidth` 1.67 M calls, `read_u8` 0.86 M, and these are static counts
  of 697/411/152 call sites). A Java `byte[]`-backed Bytes with `ByteBuffer` little/big-endian
  reads is straightforward. `read_f64` and `f64` encoding must use
  `Double.doubleToRawLongBits` (not `doubleToLongBits`, which canonicalizes NaN) to keep bytecode
  float constants bit-exact.
- **elm/json.** It is used for `elm.json`, `docs.json`, registry and config. This is a whole
  kernel (decoder interpreter + encoder). It is also the biggest single elm/core-adjacent port, and
  G1 programs never needed it (docs/jvm-backend.md "Out of scope").
- **Regex.** `fromStringWith`, `findAtMost`, `never` can map onto `java.util.regex`, but the JS
  regex dialect differs in corner cases. Only a few compiler uses (one `import Regex`).
- **Process spawning.** The compiler itself spawns nothing (no `ChildProcess` import; only
  `Process.spawn` of Elm processes, `Utils/Main.elm:1402-1406`). The one exception would be the
  new `lowerToJar` (§2.3c).
- **HTTP.** `Eco.HttpStream.send` is only for package downloads. A bootstrap with a populated
  `ECO_HOME` and only local packages never calls it, so a first cut can fail with a clear error.
  Note that `eco install`, `--refresh-registry` and solving new dependencies need it.
- **stdin/TTY.** `Terminal.isTerminal(fd)` has no pure-Java answer per file descriptor
  (`System.console()` only says stdin *and* stdout). Use FFM `isatty` (final API, JDK 27) or
  treat "not a TTY" as the default, which only affects progress output.
- **Exit codes, environment, crash.** `System.exitWithCode` maps onto EcoMain's exit status
  mechanism (EcoMain.java, 0/1/2/3). `System.environment` must return args, cwd, platform and the
  `applicationPath`. Under the JVM it should be the jar's path, so
  `Stuff.resolveBundledPackages` finds `<jar dir>/../share/eco/...`; the bootstrap passes
  `--local-package` anyway. `Eco.Crash.crash` = message to stderr + exit 1, like `Debug.todo`.
- **Time.** `Time.now` is used for timings and the details' modification times, never for output
  bytes.
- **The NativeDriver hand-off itself.** In the JVM-hosted compiler, `--output=x` (native) cannot
  work. `--output=x.mlir` is the bootstrap's path, and `--output=x.jar` spawns eco-jvmc.

## 6. Experiment: the compiler compiled under the JVM profile

### 6.1 Command and cost

Script: `/tmp/jvm2/rd/run-self.sh`; run dir `/tmp/jvm2/rd/self` laid out like `build-kernel`
(`elm.json` from `compiler/cmake/bootstrap/build-kernel/elm.json`, links `src`, `version`,
`src-kernel`). Every `ECO_*` except `ECO_HOME` was unset.

```
GUIDA_JS_PATH=/work/build/compiler/build-xhr/bin/guida.js ECO_HOME=/tmp/jvm2/rd/eco-home \
node --stack-size=65536 --max-old-space-size=16384 --expose-gc /work/compiler/bin/index.js make \
  --optimize --kernel-package eco/compiler \
  --local-package eco/kernel=/work/eco-kernel-cpp --local-package eco/system=/work/system-kernel-cpp \
  --config=/work/test/jvm/eco-jvm-profile.json \
  --output=bin/compiler-jvm.mlir src/Terminal/Main.elm
```

The result was exit 0 and "Compiled 295 modules". Cost: **11:10.7 wall, 738.7 s user, 10,502,028 KB
(10.0 GiB) peak RSS**. Output: **14,543,308 bytes** of MLIR bytecode (md5
`23b072b6f71f4bdfdd6f511910630380`). For comparison, the native default-config Stage-7a MLIR of Dec 6
is 14,100,385 bytes. The engine was the default solver + LSS; Stage 5 uses subst. **The profile
does not break the compiler's own compile.** The known `stringLengthOp=false` crash does not
arise, because the profile keeps it on.

### 6.2 What `eco-jvmc` does with it

`eco-jvmc compiler-jvm.mlir -o compiler.jar` exits 1 after 1.1 s (0.3 GB). The symbol-map pass
rejects **44 kernels** (all `Eco_Kernel_*`, listed in §5 / tsv) before any body is lowered, so op
errors are not reached.

All ops were counted on a generic-form text dump (`ecoc --emit=mlir --mlir-print-op-generic`,
122 MB, 25 s), classified against the lowering's dispatch (`JvmFunction.cpp:547-580` → `JvmOps{Scalar,Heap,Call,List}.cpp`).
There are 963,490 ops of 114 distinct names. The unsupported ones:

| Op | Count | Where | Cause |
|---|---|---|---|
| `eco.int.bitmap_index` | 128 | `Kv_insertHelp`/`getHelp`/`removeHelp` instances (eco/system `Kv`, HAMT) | **ungated intrinsic** for `Bitmap.index` (`Intrinsics.elm:483-497`). Either lower it (it is `popcount(bitmap & ((1 << i) - 1))`-style arithmetic; check the C++ definition) or gate it, e.g. under `spanIntrinsics` or a new switch. `eco.int.popcount32` is already supported |
| `eco.span.cursor` | 2 | `Codec_Utf8_decode_$_1523`, `Terminal_Main_lambda_2163$cap` | **bytes decode fusion is not gated by `bytesFusion.enabled`**. Only the encoder path checks it (`GenerateMlir/Expr.elm:3396`); the three decode-fusion sites (`tryDecodeFusionWithBindings` ~4140, ~4170; ~4590-4611; ~3160-3190) call `BFEmit.emitFusedDecoder` unconditionally |
| `eco.span.require` | 2 | same | same |
| `eco.span.extract` | 1 | `Terminal_Main_lambda_2163$cap` | same |
| `eco.string.utf8_decode` | 1 | `Codec_Utf8_decode_$_1523` | same (`BytesFusion/Emit.elm:1598, 1822`) |

The JVM-supported ops that remain are all within today's set. Most frequent: `eco.yield` 97k,
`eco.project.custom` 89k, `arith.constant` 80k, `eco.call` 78k, `eco.construct.custom` 61k,
`eco.case` 42.5k, `eco.papExtend` 42k, `eco.papCreate` 26k, `eco.list.*` templates 6.8k, `scf.while` 4k,
`eco.global` 1,266.

**Profile fixes needed:** gate decode fusion on `bytesFusion.enabled`, with no hash change at the
default (bytesFusion is already in the hash as `bf=`). For `eco.int.bitmap_index`, add a lowering
or a gate. Both are invisible to the G1/G2 corpus, which uses no elm/bytes decoding and no eco/system.

### 6.3 Module statistics and JVM limits

The limit numbers were measured by actually lowering a scratch copy. Its kernels were renamed
`Eco_Kernel_X_f` → `Elm_Kernel_EcoX_f`, `bitmap_index` was replaced by `eco.int.and`, and the two
span-using functions were given a constant body. The copy is for size only and is not runnable as
a compiler (`/tmp/jvm2/rd/jvm-self-scratch.mlir`).

| Statistic | Value |
|---|---|
| `func.func` (incl. 133 kernel declarations) | 59,299 |
| ops total | 963,490 |
| largest function (ops) | `Mlir_Bytecode_AttrType_encodeEntry` 3,808; next `Lexer_Unicode_{lower,upper,alpha}Ranges` ~2,600, `Canonicalize_Error_toReport` 2,509; 20 functions > 1,000 ops, 0 > 5,000 |
| max parameters | 31 (`Compiler_Config_EcoConfig` constructor), 5 functions > 20; none near the 255-slot wide path |
| closure targets (distinct `eco.papCreate function=`) | 8,100; 6 `papCreateGroup` |
| CAFs (`eco.global` + `eco.caf_memo`) | 1,266 / 1,268 |
| string literals | 16,951, 269.6 KB in total, longest 2,727 bytes (none near 65,535) |
| type table | one `eco.type_table` op, 1.03 MB in text form, so about 16 or fewer 64 KB `ldc` chunks in `<clinit>` (`JvmLowering.cpp:172-181`) |
| **eco-jvmc on the scratch copy** | **5.05 s, 0.67 GB RSS** |
| classes | **151** (`P0`…), max 1,400 methods in a class, max constant pool **5,463** entries (of 65,535) |
| methods | 85,937 (functions + closure entries), 7.84 MB of bytecode |
| largest methods | `AttrType_encodeEntry` **23,715 B**, `Kernel_Facts_rows` 18,375, `Canonicalize_Error_toReport` 15,689, `Subst_Specialize_specializeExpr` 14,542, `Lexer_Unicode_lowerRanges` 14,133. **0 methods > 32 KB**; the 64 KB code limit is not a risk |
| methods > 8,000 B | **20**. See §7: HotSpot will not JIT-compile them by default |
| jar | **18.4 MB** (STORED, uncompressed) |
| load + verify | all 151 classes `Class.forName(…, initialize=true)` under `-Xverify:all`: **0 failures, 346 ms** |

### 6.4 It runs until the first eco/system kernel

`java -cp eco-runtime.jar:compiler-scratch.jar eco.program.Main --help` → exit 3:

```
Elm runtime error: internal error in the JVM runtime: java.lang.NoClassDefFoundError: eco/kernel/elm/EcoSystem
  at eco.program.P0.System_kEnvironment_$_301 … Utils_Main_envGetArgs … Terminal_Main_main_$_0
  at eco.program.P148.main  at eco.runtime.EcoMain.lambda$run$0(EcoMain.java:99)
```

So static init, the type-table registration, `Platform.worker` with flags type 1 and the first
CAF chain all work. The next blocker is purely the kernel gap of §5.

## 7. Feasibility and performance of a JVM-hosted compiler

**Measured micro-benchmark.** `/tmp/jvm2/rd/bench/src/Bench.elm` does a Dict-environment AST
evaluator, `Dict.insert`/`foldl` of 2,000 string keys, `Set.fromList` and `List.sortBy` of 3,000
Ints, and closures through `List.foldl`/`map`, all looped 3,000 times. The same program ran in
three forms, each result `9485348840`:

| Target | Wall | Peak RSS |
|---|---|---|
| native (default config, `eco-boot-native`) | 3.39 s | 220 MB |
| **JVM** (profile, `eco-jvmc`, JDK 27, default G1) | **5.73 s** | 1.2 GB (77 MB with `-XX:+UseSerialGC`, same time) |
| node (Stage-1 JS backend, dev mode) | 6.11 s | 85 MB |

JVM start-up is 0.01 s for `-version` and about 0.25 s for a small jar.

**Expectation for a self-build.** Native Stage 7a is 70 s; node with solver + profile is 670 s
(§6.1). With JVM ≈ 1.7× native and ≈ node or better on this workload, a JVM-hosted self-compile
should land at **about 2-10 minutes** once it runs. The upper end comes from:

- closure density: 42k `papExtend` and 26k `papCreate` sites, against a benchmark that is
  mostly direct calls;
- Bytes encode/decode of the caches;
- the MVar/IO scheduler overhead.

That is within the existing chain's node stages (6:41-11:11). **So no optimisation is required to
make a self-build finish; they are optional.**

**Required, as run-time settings rather than compiler work:**

- **Heap.** `-Xmx12g` to `-Xmx16g`, matching the node stages' 16 GiB cap. Uniform boxing (every
  Int field a `java.lang.Long`, JVM_REP_004) makes the JVM heap per value larger than native's
  unboxed slots. Node needed 10 GiB and native 7 GiB. Measure early; use `-XX:+UseParallelGC` or
  G1 for throughput.
- **Stack.** The native Elm thread has 64 MiB (`runtime/src/codegen/eco_entry.cpp:53-57`). Node
  runs with `--stack-size=65536` (64 MB, in KB) under an 8 MB `ulimit -s` here. The JVM runs Elm
  on a dedicated thread with `eco.stack.mb` = 1024 MiB by default (EcoMain.java:28-75), which is
  ample even for interpreted frames. Keep the default; overflow is exit 2 with a message.
- **`-XX:-DontCompileHugeMethods`.** HotSpot does not JIT methods over 8,000 bytecode bytes
  (`HugeMethodLimit`). Twenty compiler methods exceed it (§6.3). Several are cold (error reports,
  Unicode tables, `Facts.rows` CAFs), but `Mlir_Bytecode_AttrType_encodeEntry` (MLIR writer),
  `Intrinsics_utilsIntrinsic`, `GenerateMlir_Expr_generateSaturatedCallPlain`,
  `AbiCloning_stampSingletonCall` and `KernelAbi_kernelInstanceSymbol` are on the codegen path
  and would stay **interpreted**. Pass the flag in the launcher (or `-XX:HugeMethodLimit=32000`),
  or add method splitting later.

**Optional:**

1. Direct calls for closures whose target is statically known: the compiler stamps call sites, and
   the JVM ignores the hints (jvm-backend.md "Closures and calls"). Today every application goes
   through `Closure.apply`, which allocates an `Object[]` and calls a non-constant
   `MethodHandle.invokeExact` (`jvm/runtime/src/eco/runtime/Closure.java:73-141`); C2 cannot
   inline through that.
2. `apply1`..`apply4` without the array.
3. Unboxed specialised heap classes.
4. Class Data Sharing / AppCDS for the 18 MB jar, to cut start-up from about 1-2 s of class
   loading.

Expect the most from (1) on this code, since the compiler is Task/decoder/continuation heavy.

**Startup and warm-up.** Loading and verifying all classes took 0.35 s. C2 warm-up of 86k methods
happens on background compiler threads in the first tens of seconds, which is negligible against
minutes.

## 8. A proposed JVM bootstrap chain

Mirror the existing names. Outputs go in `build/compiler/build-kernel/bin/`.

| Stage | Target (proposed) | Host | Action | Output |
|---|---|---|---|---|
| J1a | `eco-compiler-jvm-mlir` | node: `eco-boot-2-runner.js` (after Stage 4b, like Stage 5) or Stage-1 guida.js | Stage-5 command line + `--output=bin/eco-compiler-jvm.mlir` under the JVM profile (via `--output=*.jar` forcing once Part D lands, or `--config`), default engine (solver+LSS: fits, measured 10 GiB), timed (`timing-stagej1.txt`) | M1 = `eco-compiler-jvm.mlir` |
| J1b | `eco-compiler-jar` | `eco-jvmc` | `eco-jvmc M1 -o bin/eco-compiler.jar --bundle-runtime eco-runtime.jar` | jar1 |
| J2a | `eco-compiler-jvm-boot-mlir` | **JVM**: `java -Xmx16g -XX:-DontCompileHugeMethods -jar eco-compiler.jar make …` | same compile line, same profile | M2 = `eco-compiler-jvm-boot.mlir` |
| J2b | (part of J2a's target) | `eco-jvmc` | M2 → jar2 | `eco-compiler-jvm-boot.jar` |
| J2c | `jvm-bootstrap` (stamp) | cmake `-E compare_files` | **require M1 == M2 and jar1 == jar2, byte for byte** | `jvm-bootstrap.stamp` |
| (J3, optional) | `jvm-bootstrap-3` | JVM: jar2 compiles the compiler → M3 | require M2 == M3 | — |

**Fixed-point criterion.** The output depends only on source and configuration
(run-mlir-equivalence already demands JS ≡ native byte for byte). So the JVM-hosted compiler
compiling the same source under the same profile must reproduce **M1 exactly**: M2 == M1.

- That single comparison is stronger than the native chain's N vs N+1. It checks the JVM host
  against the JS host, which is a cross-host equivalence plus a fixed point.
- jar2 == jar1 then follows from `eco-jvmc`'s determinism (JVM_CGEN_007; the fixture tests lower
  twice and compare). Checking it costs one `compare_files`.
- J3 adds nothing if M2 == M1, since jar2 == jar1 and so M3 == M2. Keep it only as an optional
  target mirroring Stage 8.
- The comparison with the **native** chain is not byte equality. Stage 7a's MLIR uses the default
  config, not the profile, and Stage 5 uses subst. A native-hosted compile under the profile
  (`eco-compiler-boot make … --config=profile`) would be a third witness that should also equal M1.

**Where determinism could break across hosts, and how the existing chain handles each:**

- **Hash-map iteration.** The compiler's hashed containers (eco/system `Kv` HAMT,
  `Data.HashMap`, `HashedDict`) iterate in hash order. Hashes come from `Eco.Hash.stringWithSeed`
  (UTF-16 code units, mod 2^26), `Eco.FNV.*` and `Bitmap` popcounts. JS and C++ agree today
  (run-mlir-equivalence); the Java port must reproduce them bit for bit, including 64-bit
  wrap-around in FNV. Test this with kernel self-tests against C++ vectors.
- **Float formatting and float bits.** Constants travel as f64 in bytecode
  (`Bytes.Encode.float64`): use `doubleToRawLongBits`. `String.fromFloat` follows JS
  `Number.prototype.toString` on all hosts (the JVM runtime already has a port, `JsNumber`).
- **String ordering and collation.** Dict/Set order uses Elm `compare` on Strings (code units in
  JS). The Java `Utils.compare` is already a port of the C++ (G1 passes). Avoid
  `String.compareTo` assumptions for astral characters unless C++ does the same, and do not use
  locale collation anywhere.
- **File enumeration order.** `Utils.dirListDirectory` promises "sorted"
  (`compiler/src/Utils/Main.elm:1346-1353`). The sorting is in the eco/system `listDirectory`
  kernel, so the Java kernel must sort identically: by bytes, or by UTF-16, which is the same for
  ASCII.
- **Timestamps and paths in output.** The MLIR bytecode contains no absolute paths: grep for
  `/work/` and `/tmp/jvm2` in M1 finds 0 hits; only `//guide.elm`-style locations. It contains no
  times. Times live only in `eco-stuff` caches (`d.dat` mtime checks), which are not compared.
  Jars use a fixed timestamp (JVM_CGEN_007).
- **Parallel builds.** This is cooperative concurrency on one eco thread. Completion order of IO
  could reorder task interleavings, but results are keyed by module name in Dicts, and JS ≡ native
  shows the output does not depend on interleaving. The Java scheduler should still resume IO
  completions in FIFO order, as the native drain does.
- **Stale caches.** Stage 5 wipes `*.ecot` first (`compiler/CMakeLists.txt:560-566`), because the
  JS stages do not invalidate typed caches. J1a and J2a should each use a **separate `--builddir`**
  or wipe `.ecot` the same way, so J2 cannot reuse J1's typed artifacts. They must also be
  produced by the JVM kernels to test the Bytes port.
- **`ECO_*` environment.** Unset everything except `ECO_HOME` in the recipes, as `cmake -E env`
  does for `ECO_MONO_ENGINE`. Use a private `ECO_HOME` per chain (memory note: the default `~/.eco`
  is shared).

**Smoke level short of a self-build.** Target `jvm-compiler-smoke`:

1. jar1 compiles a fixed handful of E2E tests to MLIR, e.g. 10-20 G1 tests plus 2-3 elm/bytes and
   elm/json tests from `test/elm-bytes` / `test/elm` that exercise the newly ported kernels, plus
   one eco/system program.
2. It requires byte equality with Stage-1 guida.js under the same profile. That is the
   `mlir-equivalence` pattern: add a `Side::Jvm` to `test/mlir_equivalence_main.cpp`, or a
   `--compiler java -jar …` mode in `run-jvm-e2e.js`.
3. Then it runs `jvm-e2e` G1 with **jar1 as the compiler**, which closes the loop "the JVM-hosted
   compiler builds programs that run on the JVM".

Before that, an even smaller gate: `java -jar eco-compiler.jar --help` and `make` on `AddTest.elm`.

**Order of work implied by the findings:**

1. Close the two profile gaps (§6.2).
2. Add the `Eco_Kernel_*` binding rule in `JvmSymbols`.
3. Port the Java kernels, in dependency order of the start-up path. The trace shows `System`
   first, then `FileSystem`/`Stream`/`Terminal`, then `MVar`/`Crash`/`Hash`/`FNV`, then
   `Bytes`/`Json`, then `Regex`/`Time`/`GC`, then the stubs `HttpStream` and `NativeDriver`.
4. Add the async completion queue to the scheduler.
5. Smoke, then J1-J2.

## Scratch artefacts (`/tmp/jvm2/rd/`)

| Path | What |
|---|---|
| `run-self.sh`, `self/{bin/compiler-jvm.mlir,log.txt,time.txt}` | the self-compile under the profile |
| `jvm-self.mlir`, `jvm-self.json` | generic text dump, op/function statistics |
| `jvmc.err` | the 44 kernel rejections |
| `kernels.tsv` | = `RD-compiler-kernels.tsv` |
| `jvm-self-scratch.mlir`, `compiler-scratch.jar`, `scratch.map` | size-only lowering |
| `loadall/LoadAll.java` | the verifier load test |
| `bench/` | the three-way benchmark |
| `native-default.mlir`, `.json` | Dec-6 Stage-7a MLIR (default config) dumped for comparison: 954,964 ops, 57,137 functions |
| `scripts/opcount.py`, `scripts/classify.py` | counting and classification |
