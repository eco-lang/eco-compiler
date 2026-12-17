---
status: done
updated: 2026-12-16
---

# eco 0.3.0 explorations 01: kernel folder and wiring

Part of the series indexed in `plans/eco-0.3.0-elm-explorations.md`.

This is the outline's Phase 0. It depends on nothing in the series. Every other sub-plan depends
on it: 02-05 (Tensor, linear-algebra, the Tensor API, the test kernels), 06 (benchmark),
07 (markdown), 08 (webgl) and the eco-test plans 09-12 all add kernel modules through the
mechanism made here, and use its test projects and its checklist. 13 does not.

> **JVM crashes (settled by master ruling M1).** Today every JVM crash path halts the process:
> `eco.runtime.Rt.crash`, `eco.kernel.elm.Debug.todo` and `eco.kernel.eco.Crash.crash*` end in
> `throw EcoMain.terminate(1)`, which calls `Runtime.getRuntime().halt(code)`. Plan 05 adds
> `eco.runtime.ElmCrash extends Error`, thrown instead of halting **only while a `runThunk` is
> active** (and `runThunk` also catches `StackOverflowError`). Outside a `runThunk` nothing
> changes. This plan does not touch crash handling; 06 (benchmark) needs no catching.

## Goal

When this plan is done:

- `elm-explorations-kernel/` exists, beside `elm-kernel/`, with its CMake file, README (holding
  the kernel-wiring checklist), dependency list, export header and empty module list.
- Every consumer of the kernel module lists (AOT link line, `EcoBootConfig.h`, eco-boot-native
  dependencies, the four bundle install blocks, the glibc output-runtime tree, the `eco` link,
  the JIT test hosts) also walks a new list, `ECO_EXPLORATIONS_KERNEL_MODS`. The list is empty
  here; each kernel sub-plan appends its modules.
- The JVM binds `Elm_Kernel_<Module>_*` of an explorations module to
  `eco.kernel.explorations.<pkg>.<Module>`, through rows each kernel sub-plan adds.
- Two new E2E projects, `test/elm-explorations` and `test/eco-elm-explorations`, run natively
  (JIT and AOT), on the JVM, on the JS target, and (the first) under stock Elm 0.19.1.
  `test/eco-divergence` can depend on eco/system and the explorations packages.
- `scripts/explorations-kernel-inventory.py` reports, per kernel function, its native and JVM
  status and its `design_docs/elm_kernel_functions.csv` visibility.
- The recipe that makes one kernel function callable natively and on the JVM is written down
  once (section "The kernel-wiring checklist"), and every later sub-plan follows it.

Non-goals: any kernel function (02-08 write them), any heap change (02), the eco-test tool
(09-12).

## Current state

Facts read from the tree on 2026-12-16.

### The kernel module lists and their consumers

- `runtime/src/codegen/CMakeLists.txt` defines four `CACHE INTERNAL` lists:
  `ECO_ELM_KERNEL_MODS` (22 modules, static libraries `ElmKernel_<mod>`), `ECO_KERNEL_MODS`
  (`EcoKernel_<mod>`), `ECO_SYSTEM_MODS` (`EcoSystem_<mod>`) and `ECO_EXPERIMENTAL_MODS`
  (`Dynamic JsonAuto`, `EcoExperimental_<mod>`). The comment on the last says "every consumer of
  ECO_SYSTEM_MODS treats this list the same way". `eco/experimental` (added 2026-12-09) is the
  newest precedent and the one this plan copies.
- Consumers of the lists, every one of which must also walk the new list:
  0. (Not a consumer of the lists, but the same folders.) Several `check` guards in the root
     `CMakeLists.txt` scan a **hard-coded** set of kernel folders or archives, not the lists:
     `test/scripts/check-kernel-abi-bool.sh` (export headers and `*Exports.cpp` of
     `elm-kernel/src`, `eco-kernel/src`, `system-kernel/src`), `check-root-bounded.py` and
     `check-scanner-names.py` (`DIRS`), `check-large-body-access.sh`,
     `check-resolve-null-guards.sh`, `check-static-tls.sh` and `check-kernel-c-symbols.sh`
     (archives `libElmKernel_*`, `libEcoKernel_*`, `libEcoSystem_*`), and
     `run-static-asserts.sh` (include path). None of them covers `experimental-kernel/` today
     either (04 step 9 adds it).
  1. `runtime/src/codegen/CMakeLists.txt`, the generated `EcoBootConfig.h`: functions
     `elmKernelLibs()`, `ecoKernelLibs()`, `ecoSystemLibs()`, `ecoExperimentalLibs()` (build-tree
     paths) and `glibcElmKernelLibs()` ... `glibcEcoExperimentalLibs()` (the glibc
     output-runtime tree).
  2. Same file, `ECO_BOOT_NATIVE_RUNTIME_DEPS` (the archives eco-boot-native depends on, listed
     per module because `ElmKernel` and friends are INTERFACE targets).
  3. `runtime/src/codegen/EcoNativeDriver.cpp`, the AOT link line: three loops over
     `eco::config::ecoExperimentalLibs()` (macOS link, Windows link, and the Linux/glibc link,
     which puts eco/kernel, eco/system and eco/experimental archives in one `ecoKernelFiles`
     list inside `--start-group` ... `--end-group`).
  4. Root `CMakeLists.txt`, four bundle install blocks, each with a `foreach(mod
     ${ECO_EXPERIMENTAL_MODS})` building `_eco_project_targets` (or `_eco_project_targets_win`,
     `_glibc_project_files`/`_glibc_tree_deps`): `if(ECO_STATIC_MUSL)` (the release build),
     `if(APPLE AND ECO_NATIVE_BACKEND AND NOT ECO_GLIBC_OUTPUT_RUNTIME)`,
     `if(WIN32 AND ECO_NATIVE_BACKEND)` and `if(ECO_GLIBC_OUTPUT_RUNTIME)` (target
     `eco-glibc-runtime-tree`).
  5. `compiler/CMakeLists.txt`, function `eco_apply_unified_link`: the `eco` binary's link
     line appends `EcoSystem_<mod>` and `EcoExperimental_<mod>` to `_eco_system_libs`.
  6. `test/CMakeLists.txt`, function `eco_test_link_eco_system`, deferred to the end of the
     top-level directory with `cmake_language(DEFER ...)` for `test` and `stress-test`: it
     whole-archives every `EcoSystem_<mod>` and `EcoExperimental_<mod>` (`-force_load` on
     Apple, `/WHOLEARCHIVE` on Windows) so the JIT finds their symbols.
  7. Root `CMakeLists.txt`: `add_subdirectory(experimental-kernel)` after `system-kernel`,
     before `runtime/jvm` and `compiler`.
- **How the JIT finds kernel symbols.** Elm kernels are registered one by one in
  `runtime/src/codegen/RuntimeSymbols.cpp` (`KERNEL_SYM(Elm_Kernel_Regex_contains)` etc., in
  `buildRuntimeSymbolMap`), from declarations in `elm-kernel/src/KernelExports.h`. eco/system
  and eco/experimental symbols have no `KERNEL_SYM` rows: the test binaries are linked with
  `ENABLE_EXPORTS ON` and whole-archive those libraries, and `EcoJIT`
  (`runtime/src/jit/EcoJIT.cpp`) falls back to
  `DynamicLibrarySearchGenerator::GetForCurrentProcess`. There is no per-module "JIT symbol
  registration" loop over `ECO_*_MODS`. (`ecoc` links only `ElmKernel`, so it cannot run
  eco/system programs either.)
- `plans/eco-run-jit-03-symbol-table.md` (not started) will replace `dlsym` with a table
  generated from "the runtime and kernel archives". When it lands it must read the
  `ElmExplorations_*` archives too.
- `experimental-kernel/CMakeLists.txt` is the model: `eco_jvm_add_sources(jvm/src)` under
  `ECO_JVM_BACKEND`, `return()` unless `ECO_NATIVE_BACKEND`, a function
  `eco_experimental_module(mod sources...)`, a `FATAL_ERROR` loop that every listed module has a
  target, and an INTERFACE library `EcoExperimental`.

### What makes a kernel function callable

Traced end to end for `Elm.Kernel.Regex.contains`:

| Step | Where | Required? |
|---|---|---|
| Elm wrapper references `Elm.Kernel.Regex.contains` | the package (`elm/regex`) | given |
| JS kernel file with the header of imports | the package (`src/Elm/Kernel/Regex.js`) | given; the native path reads its header |
| C declaration | `elm-kernel/src/KernelExports.h` | yes |
| C++ definition `Elm_Kernel_Regex_contains` | `elm-kernel/src/regex/RegexExports.cpp` | yes |
| static library in the module list | `ElmKernel_Regex`, `ECO_ELM_KERNEL_MODS` | yes (AOT, bundle) |
| JIT symbol | `KERNEL_SYM(...)` in `RuntimeSymbols.cpp` | yes for `ElmKernel` (eco/system uses whole-archive + dlsym instead) |
| Java method `eco.kernel.elm.Regex.contains` | `elm-kernel/jvm/src/eco/kernel/elm/Regex.java` | yes on the JVM |
| JVM binding | `kernelBindingRules()` in `runtime/src/codegen/jvm/JvmSymbols.cpp`: the row `{"Elm_Kernel_", "eco/kernel/elm/", "", "", {}}` binds every `Elm_Kernel_` module to `eco.kernel.elm.<Module>` | yes |
| `kernelUse` entry | `compiler/src/Compiler/IR/Kernel/Visibility.elm` (`inspectingKernels`: `Inspects [Maybe, Regex]`) | no: a kernel with no entry "is treated as building and reading every type in its signature" |
| `kernelOwned` / `opaqueTypes` | same file (`("elm/regex:Regex", "Regex")` in both) | yes for any type the C++ builds or reads by layout, or a dummy type |
| facts row | `compiler/src/Compiler/IR/Kernel/Facts.elm` | no: KERNEL_FACTS_001, a kernel with no row is treated conservatively |
| lambda-set license | `compiler/src/Compiler/Monomorphize/Solver/KernelSetFacts.elm` (`("Elm", "Regex", "contains")`, `TypeFaithful`) | no: no row means the call's function positions are poisoned (sound) |
| license audit | `kernel-license-audit.csv` and `kernel-license-files.csv` beside `KernelSetFacts.elm`, checked by `test/scripts/check-kernel-license-manifest.sh` | only if a license or a `KernelIntrinsics` row is added |
| types row | `compiler/src/Compiler/Type/KernelTypes.elm` | no |
| bookkeeping | `design_docs/elm_kernel_functions.csv` row (`Visibility` `Inspects`, `C++ Body`, `Evidence`) | documentation; no build reads it |

The compiler needs no change to call a new kernel: the symbol is
`<prefix>_Kernel_<home>_<name>` (`generateVarKernel`, `compiler/src/Compiler/GenerateMlir/Expr.elm`),
`Pkg.isKernel` accepts the author `elm-explorations` (`compiler/src/Compiler/Elm/Package.elm`),
and the call takes the arity of the kernel alias's annotation, or its reference's type when it
has no alias (MONO_037). A kernel that is missing natively fails the link (AOT) or the JIT symbol
check; on the JVM, `bindKernel` fails.

### The JVM side

- `cmake/EcoJvm.cmake` `eco_jvm_add_sources(root)` appends to the global property
  `ECO_JVM_SOURCE_ROOTS`; `runtime/jvm/CMakeLists.txt` globs every `*.java` of every root and
  compiles them in one `javac` (`--release 27 -encoding UTF-8 -Xlint:all -Werror`, no `-cp`) into
  `build/jvm/classes`, then `eco-runtime.jar` (STORED). `runtime/jvm` is added after the kernel
  folders.
- `JvmSymbols.cpp` `kernelBindingRules()`: rows `KernelBindingRule {prefix, package,
  fixed_class, method_prefix, modules}`. A row with an empty `modules` list matches every module
  of its prefix; `bindKernel` takes the first row that matches. Today the only `Elm_Kernel_` row
  is the empty-list one.
- Checks that copy or read that table: `test/scripts/jvm-check-kernel-abi.sh` (awk `bind()`
  hard-codes `Elm_Kernel_` to `eco.kernel.elm.`), `test/scripts/jvm-e2e/report.js`
  (`KERNEL_PREFIXES`, `ECO_MODULE_PACKAGE`), `test/scripts/jvm-check-kernel-table.py` (parses only
  `Eco_Kernel_` rows; `LIBS`; jar regex `eco/kernel/(eco|system|experimental)/`), and
  `test/jvm/lowering/kernel-binding.mlir` (`// MAP:` lines).
- Scripts that compile the JVM sources themselves glob `"$ROOT"/*-kernel/jvm/src`
  (`check-jvm-array-access.sh`, `check-jvm-chunk-views.sh`, `check-jvm-cons-tail-writes.sh`,
  `check-jvm-no-ffm.sh`, `check-jvm-shape-access.sh`), so `elm-explorations-kernel/jvm/src` is
  picked up by name with no change.
- `runtime/jvm/tools/KernelTwins.java` scans classes starting `eco/kernel/`, so
  `eco/kernel/explorations/` is covered.

### The E2E harnesses

- **Native JIT**: a project is in `set(ELM_TEST_PACKAGES ...)` in `test/CMakeLists.txt` (which
  shadows `elm.json` and links `src` into `build/test/<pkg>` at configure time), has a header
  `test/<pkg>/<Name>Test.hpp` calling `ElmE2EBase::buildTestSuite(dirName, suiteName,
  testPrefix, extraCompileFlags)` (`test/ElmE2ETestBase.hpp`), and three lines in
  `test/main.cpp` (include, build, `suite.add(...)` before `sliceCrashersTests`). Local packages
  go in `extraCompileFlags`, as `test/eco-system/EcoSystemTest.hpp` does for eco/system and
  eco/experimental.
- **Native AOT**: `test/aot_e2e_main.cpp` `aot_test_packages()` (a hard-coded list), and
  `compile_to_mlir`, which gives `--local-package=eco/system=` (+ eco/experimental) only when
  `tc.package_name == "eco-system"` and `--local-package=eco/kernel=` otherwise.
- **JVM**: `test/jvm/jvm_corpus.py` asserts `REGISTERED == REGISTERED_LEGACY` against
  `ELM_TEST_PACKAGES`; `python3 test/jvm/jvm_corpus.py manifest` rewrites `test/jvm/manifest.tsv`
  (tier `e2e` for registered suites). `test/scripts/run-jvm-e2e.js` `LOCAL_PACKAGES` and
  `test/scripts/jvm-compile-corpus.sh` `suite_flags` (copied in
  `test/scripts/jvm-bootstrap-smoke.sh`) give local packages per suite. Targets: `jvm-e2e`
  (gate G1), `jvm-e2e-full` (tier e2e), run by `full-jvm`.
- **JS (eco's Stage-1 compiler)**: `test/scripts/run-js-e2e.js` `projectSpecs` has two
  projects, `eco-system` and `elm-conformance`; target `run-js-e2e` (`compiler/CMakeLists.txt`),
  run inside `full`.
- **Stock Elm 0.19.1**: `test/scripts/run-elm-e2e.js` `projectSpecs` (`plain` list +
  `elm-conformance`); run by hand only (no CMake target). `--record <Test>` prints a test's
  output as `-- CHECK:` lines.
- **Directives** (`test/CheckPatterns.hpp`, plus `FLAGS:` in `ElmE2ETestBase.hpp`, `SKIP-AOT:`
  in `aot_e2e_main.cpp`, `SKIP-JS:` in `run-js-e2e.js`): the CHECK family, `COMPILE-ERROR:`,
  `EXIT:`, `STDIN:`, `ENV:`, `LINUX-ONLY:`, `JS-ONLY:` (native skips), `XFAIL-NATIVE:`,
  `SKIP-JVM:`, `BOXES:`, `DIVERGENCE:` (documentation only).
- `test/eco-divergence` runs natively (JIT and AOT) and on the JVM, not on JS or stock Elm
  (`design_docs/elm-divergence.md`). Its `elm.json` has only `elm/*` packages.

### Package caches

- eco's package cache is `<eco home>/<Compiler.Elm.Version.compiler>/packages`, today
  `~/.eco/0.2.0/packages` (`V.compiler` is `Version 0 2 0` although `version.txt` says
  `0.3.0`). A missing package is downloaded from `GUIDA_REGISTRY`, else
  `https://package.elm-lang.org` (`Builder.Deps.Website.domain`). No E2E runner seeds it; every
  `elm/*` package the tests use arrived this way.
- `~/.eco/0.2.0/packages/elm-explorations/` holds `linear-algebra/1.0.3` and `webgl/1.1.3`,
  downloaded on 2026-12-12 by an `eco make` (most likely `test/scripts/cli-errors.test.js`, whose
  shader test "Needs elm-explorations/webgl 1.1.3 and linear-algebra 1.0.3 in the package
  cache"). `~/.elm/0.19.1/packages/elm-explorations/` holds `benchmark/1.0.2` and `test/1.2.2`,
  `2.2.0`, `2.2.1`. `markdown` is in neither (its source was fetched for 07 from GitHub, tag
  `1.0.0`).
- The JVM runner makes a private home once (`step_setup` in `jvm-compile-corpus.sh`:
  `cp -a "$HOME/.eco/0.2.0"` into `build/test-jvm/eco-home`) and downloads into it afterwards.
- The stock-Elm runner uses its own `ELM_HOME` (`build/test/elm-e2e/<elm version>/elm-home`),
  empty at first, filled by `elm make` downloads.

### Bookkeeping files

- `design_docs/elm_kernel_functions.csv` (header `Package,Kernel Function,C++ Export,Referenced
  From,Visibility,Inspected Types,C++ Body,Evidence`): 86 `Elm.Kernel.MJS.*` rows, 17 `WebGL` and
  2 `Texture` rows (visibility `deny-all (not listed)`), and `Test` (1), `HtmlAsJson` (4),
  `Markdown` (1), `Benchmark` (2) rows marked `deny-all (not listed; package not installed)`.
- `Visibility.elm` already lists `Mat4`, `Vec2`, `Vec3`, `Vec4`, `Entity`, `Shader`, and the
  `WebGL.Texture` types `Bigger`, `Resize`, `Smaller`, `Texture`, `Wrap` in `kernelOwned`; `Mat4`,
  `Vec2-4`, `Entity`, `Texture` in `opaqueTypes`; `Shader` in `functionBearingTypes`.
- `scripts/check-kernel-opaque.py` (default roots `~/.eco/*/packages` and
  `compiler/kernel-overrides`) fails when a single-constructor type of a module importing a
  kernel is not listed. No gate runs it.
- Guards run by `full`: `test/scripts/check-kernel-homes.sh` (home collisions; it reads the
  `ECO_(ELM_)?KERNEL_MODS` lists), `test/scripts/check-kernel-c-symbols.sh` (unmangled C
  names in `libElmKernel_*.a`, `libEcoKernel_*.a`, `libEcoSystem_*.a`; vendored `*.c.o` members
  are exempt), and the license manifest check.

## Corrections to the outline

1. **No JIT symbol registration loop exists** (outline Phase 0.2, D1). Elm kernels are listed by
   hand in `RuntimeSymbols.cpp`; eco/system and eco/experimental are whole-archived into the
   test hosts and found by `dlsym`. This plan takes the second route for explorations kernels
   (decision W3).
2. **The JVM binding does not follow the folder.** The `Elm_Kernel_` prefix binds every module
   to `eco.kernel.elm.<Module>`. To use `eco.kernel.explorations.<pkg>` (D1), `JvmSymbols.cpp`
   needs a row per package before the catch-all, and the four checks that copy the table need
   the same rows (decision W4). Java packages cannot contain `-`: the package folders are
   `linearalgebra`, `webgl`, `test`, `markdown`, `benchmark` (as outline B2 already writes for
   `linearalgebra`).
3. **"The release (musl) preset"** needs no change of its own: the musl wiring is the
   `if(ECO_STATIC_MUSL)` install block of the root `CMakeLists.txt`, consumer 4 above.
4. **"`runtime/jvm` jar assembly"** needs no change: a new source root joins the jar through
   `eco_jvm_add_sources`. (07 adds a third-party mechanism; see there.)
5. **`kernel-license-audit.csv` has no row per kernel** (outline Phase 0.5). It records audits of
   lambda-set licenses (`TypeFaithful` rows of `KernelSetFacts.elm`) and `KernelIntrinsics` rows
   only. A new kernel needs a line there only if a sub-plan gives it a license; then it also
   needs `kernel-license-files.csv` lines, and `check-kernel-license-manifest.sh` enforces both.
6. **No package cache is seeded or populated by any harness** (outline Phase 0.4, "Populate the
   elm-explorations package cache for the stock-Elm runner too"). Every compiler downloads
   missing packages on first use; this plan relies on that, as the `elm/*` suites do, and
   documents the network requirement.
7. **`run-elm-e2e.js` is not run by any CMake target**; it is a by-hand check.
8. **The inventory comes from the Elm sources, not the JS** (outline Phase 0.3). The JS kernel
   files also define private helpers (`_WebGL_listEach`, `_WebGL_drawGL`,
   `_Benchmark_getTimestamp`, `_Markdown_marked`); the kernel functions are the
   `Elm.Kernel.<Module>.<name>` references in `.elm` files, which is also how the CSV counts them
   (17 + 2 for webgl, 2 for benchmark).
9. **md4c is not the only new dependency** (outline Phase 0.1): the JVM markdown kernel uses
   commonmark-java (D3). `LIBRARY_DEPENDENCIES.md` lists both; 07 vendors them.
10. **No crash exception exists on the JVM today** (D8); master ruling M1 settles it: plan 05
    adds `eco.runtime.ElmCrash`, thrown only while a `runThunk` is active (see the note at the
    top).
11. **The theory doc's library table is already short by one.** `design_docs/theory/kernels/kernels.md`
    ("## Three libraries under two prefixes") has three rows and omits eco/experimental
    (`experimental-kernel/`, `Eco_Kernel_`). With the explorations kernels there are five
    libraries, not four (step 13).

## Design

- **W1. Folder layout** (D1):

  ```
  elm-explorations-kernel/
    CMakeLists.txt
    README.md                     what the folder is, and the kernel-wiring checklist
    LIBRARY_DEPENDENCIES.md       third-party code: md4c (C), commonmark-java (Java), from 07
    src/
      ExplorationsKernelExports.h one C-linkage export header for every module
      linear-algebra/  webgl/  test/  markdown/  benchmark/
    jvm/src/eco/kernel/explorations/
      linearalgebra/  webgl/  test/  markdown/  benchmark/
    vendor/                       third-party sources (07)
  ```

  It is not an Elm package (the Elm sources come from the registry), so it has no `elm.json`
  and the bundle installs no Elm files from it, only the archives.

- **W2. One static library per kernel module, `ElmExplorations_<Module>`,** made by
  `elm_explorations_module(<Module> <sources...>)`. Include directories: the folder's `src`,
  `elm-kernel/src` (for `ExportHelpers.hpp`, `KernelExports.h`, `virtual-dom/VirtualDomLayout.hpp`,
  `NotSupportedNatively.hpp`), `runtime/src`, `runtime/src/platform`. Each links `PRIVATE` only
  the `ElmKernel_<X>` archives whose symbols it calls (for example `ElmKernel_Scheduler`,
  `ElmKernel_VirtualDom`), as `system-kernel/CMakeLists.txt` does for `EcoSystem_Dom`
  (`target_link_libraries(EcoSystem_Dom PRIVATE ElmKernel_VirtualDom)`). It must **not** link
  `PUBLIC ElmKernel` (the INTERFACE library of every Elm kernel archive): `eco_test_link_eco_system`
  whole-archives these targets, and a public INTERFACE dependency would drag every Elm kernel
  archive into the link a second time, around the whole-archive bracket. The test hosts and every
  install already link the Elm archives they need. The module list
  `ECO_EXPLORATIONS_KERNEL_MODS` is defined in `runtime/src/codegen/CMakeLists.txt` beside the
  other four, **empty in this plan**; each kernel sub-plan appends its modules and defines their
  targets. The `FATAL_ERROR` loop of `experimental-kernel/CMakeLists.txt` is copied, so a listed
  module without a target fails at configure time. The INTERFACE library is `ElmExplorations`.

- **W3. The JIT finds explorations symbols as it finds eco/system's**: the libraries are
  whole-archived into `test` and `stress-test` by `eco_test_link_eco_system`; no `KERNEL_SYM`
  rows. Declarations still go in one header, `src/ExplorationsKernelExports.h`
  (kernels.md: "each library declares its symbols with C linkage in one export header").

- **W4. JVM binding rows per package.** Each kernel sub-plan adds, in `kernelBindingRules()`,
  **before** the catch-all `{"Elm_Kernel_", "eco/kernel/elm/", "", "", {}}`, a row
  `{"Elm_Kernel_", "eco/kernel/explorations/<pkg>/", "", "", {"<Module>", ...}}`. A row must never
  have an empty module list (that would be a second catch-all and capture every Elm kernel). This
  plan generalises the four checks so that they read `Elm_Kernel_` rows with module lists from
  `JvmSymbols.cpp` instead of hard-coding `eco.kernel.elm.`, and adds a `kernel-binding.mlir`
  case. Package names: `linearalgebra` (MJS), `webgl` (WebGL, Texture), `test` (Test,
  HtmlAsJson), `markdown` (Markdown), `benchmark` (Benchmark).

- **W5. Three test locations.**
  - `test/elm-explorations`: plain programs that behave the same under eco and Elm 0.19.1; run by
    all five runners (JIT, AOT, JVM, JS, stock Elm). Expected output is recorded from stock Elm
    with `run-elm-e2e.js --record`.
  - `test/eco-elm-explorations`: eco-specific programs (Tensor, `Html.Dom` serialisation of
    explorations nodes, eco-test fixtures), with local packages eco/system and eco/experimental;
    run natively, on the JVM and on JS (not stock Elm).
  - `test/eco-divergence`: the existing suite; its `elm.json` gains eco/system (local package,
    for `Html.Dom.htmlToString`) and the five explorations packages, so a divergence of an
    explorations kernel lives there, as `design_docs/elm-divergence.md` requires.

- **W6. Package versions.** `elm-explorations/linear-algebra 1.0.3`, `webgl 1.1.3`,
  `test 2.2.1`, `markdown 1.0.0`, `benchmark 1.0.2`, and their dependencies
  (`BrianHicks/elm-trend 2.1.3`, `mdgriffith/style-elements 5.0.2`, `robinheghan/murmur3 1.0.0`,
  `elm/random 1.0.0`, `elm/bytes 1.0.8`, `elm/browser 1.0.2`, `elm/regex 1.0.0` and their own).
  Every compiler downloads them on first use (correction 6).

- **W7. The inventory script reads the Elm sources and the kernel trees,** never a build. It
  takes its package root from `--packages` (default `~/.eco/0.2.0/packages`, the value of
  `Compiler.Elm.Version.compiler`, which the script reads from
  `compiler/src/Compiler/Elm/Version.elm` so it follows a version bump).

## Steps

1. **Create the folder.**
   - `elm-explorations-kernel/CMakeLists.txt`, copying `experimental-kernel/CMakeLists.txt`:
     `project(elm-explorations LANGUAGES C CXX)` (07 compiles C); `eco_jvm_add_sources(
     ${CMAKE_CURRENT_SOURCE_DIR}/jvm/src)` under `ECO_JVM_BACKEND`; `return()` unless
     `ECO_NATIVE_BACKEND`; `function(elm_explorations_module mod)` per W2 (with
     `-UNDEBUG` under `ECO_ASSERTS_ON`, as the model does); the `FATAL_ERROR` loop over
     `ECO_EXPLORATIONS_KERNEL_MODS`; `add_library(ElmExplorations INTERFACE)` linking each.
   - `elm-explorations-kernel/src/ExplorationsKernelExports.h`: include guard, `#include
     "KernelExports.h"` (for `HPtr`), an empty `extern "C" { }` block with a comment that each
     module adds its declarations in a section headed by its module name.
   - `elm-explorations-kernel/jvm/src/eco/kernel/explorations/package-info.java` (so the root is
     not empty and `javac` has a file; a `package-info.java` with a doc comment only).
   - `elm-explorations-kernel/README.md`: what the folder is (W1), the module and package table
     (W4), and the checklist below, verbatim.
   - `elm-explorations-kernel/LIBRARY_DEPENDENCIES.md`, in the shape of
     `elm-kernel/LIBRARY_DEPENDENCIES.md`, with an empty "Chosen Libraries" table that 07 fills
     (md4c, commonmark-java).
2. **Root `CMakeLists.txt`.** `add_subdirectory(elm-explorations-kernel)` right after
   `add_subdirectory(experimental-kernel)` (same `if`), so it is before `runtime/jvm` and
   `compiler`. In each of the four install blocks, after the `ECO_EXPERIMENTAL_MODS` loop, add
   the same loop over `ECO_EXPLORATIONS_KERNEL_MODS` with `ElmExplorations_${mod}` (the glibc
   block appends to both `_glibc_project_files` and `_glibc_tree_deps`). Add no `install(DIRECTORY
   ...)`: there are no Elm files to ship.
3. **`runtime/src/codegen/CMakeLists.txt`.**
   - After `ECO_EXPERIMENTAL_MODS`: `set(ECO_EXPLORATIONS_KERNEL_MODS "" CACHE INTERNAL
     "elm-explorations kernel module names — drives static lib targets and bundle install")`
     (an explicit empty value, so the intent is visible and the `foreach` loops run zero times), with a comment pointing at `elm-explorations-kernel/README.md`.
   - In the `EcoBootConfig.h` generation, after `ecoExperimentalLibs()`, emit
     `elmExplorationsLibs()` with entries `{"libElmExplorations_${mod}.a", "project",
     "$<TARGET_FILE:ElmExplorations_${mod}>"}`; after `glibcEcoExperimentalLibs()`, emit
     `glibcElmExplorationsLibs()` with `{"libElmExplorations_${mod}.a", "glibc/project", ""}`.
     With an empty list both return `{}`.
   - In `ECO_BOOT_NATIVE_RUNTIME_DEPS`, append `ElmExplorations_${mod}`; extend the comment that
     lists the four lists.
4. **`runtime/src/codegen/EcoNativeDriver.cpp`.** After each of the three
   `ecoExperimentalLibs()` uses, add the same for `elmExplorationsLibs()` (and in the Linux link,
   append `glibcTree ? glibcElmExplorationsLibs() : elmExplorationsLibs()` to `ecoKernelFiles`, so
   the archives sit inside `--start-group`). On macOS and Windows, place them after the
   experimental archives; both linkers rescan archives, so their references to `ElmKernel_*`
   resolve.
5. **`compiler/CMakeLists.txt`.** In `eco_apply_unified_link`, after the `ECO_EXPERIMENTAL_MODS`
   loop, append `ElmExplorations_${mod}` to `_eco_system_libs` under `if(TARGET ...)`, with the
   same comment ("eco passes them to the AOT link of user programs").
6. **`test/CMakeLists.txt`.** In `eco_test_link_eco_system`, after the experimental loop, append
   `ElmExplorations_${mod}` (same `if(TARGET ...)`), so `test` and `stress-test` whole-archive
   them.
7. **Guards.** Every guard that hard-codes the kernel folders or archives (consumer 0 above)
   gains `elm-explorations-kernel` (`src/` or the `libElmExplorations_*.a` archives):
   - `test/scripts/check-kernel-c-symbols.sh`: add
     `"$build"/elm-explorations-kernel/libElmExplorations_*.a` to `archives` and to the header
     comment. (Vendored C, `*.c.o`, stays exempt.) The experimental archives are missing there
     too; that is 04's step 9.
   - `test/scripts/check-kernel-homes.sh`: its awk reads only lines matching
     `/^set\(ECO_(ELM_)?KERNEL_MODS/`, which does not match `ECO_EXPLORATIONS_KERNEL_MODS`; widen
     the pattern (or add a second read). Add the explorations homes to block A ("every other
     kernel home"), so an eco/system home can never collide with `Test`, `Markdown`, `MJS` and the
     rest; and add a new block "explorations homes vs Elm homes": the explorations kernels share
     the `Elm_Kernel_` prefix, so a home equal to an `ECO_ELM_KERNEL_MODS` home would give two
     definitions of one C symbol and one JVM class name.
   - `test/scripts/check-kernel-abi-bool.sh` (its list of export headers and `*Exports.cpp`),
     `check-root-bounded.py` and `check-scanner-names.py` (`DIRS`),
     `check-large-body-access.sh`, `check-resolve-null-guards.sh`, `check-static-tls.sh`
     (archives) and `run-static-asserts.sh` (include path): add the new folder or archives.
     `check-kernel-alias-arity.py` already scans the `~/.eco` packages and needs nothing.
8. **JVM binding checks (W4).** No row is added here (no module exists yet).
   Today only `jvm-check-kernel-table.py` reads `JvmSymbols.cpp`; `jvm-check-kernel-abi.sh` (its
   `BEGIN` tables and awk `bind()`) and `jvm-e2e/report.js` (`KERNEL_PREFIXES`,
   `ECO_MODULE_PACKAGE`) carry hard-coded copies, which the `.py` compares with the cpp.
   Keep that shape:
   - `test/scripts/jvm-check-kernel-abi.sh`: in awk `bind()`, look the module up in a new
     hard-coded table of explorations modules (`BEGIN`, initially empty) before falling back to
     `Elm_Kernel_` → `eco.kernel.elm.`.
   - `test/scripts/jvm-e2e/report.js`: the same table beside `ECO_MODULE_PACKAGE`.
   - `test/scripts/jvm-check-kernel-table.py`: parse `{"Elm_Kernel_", "eco/kernel/explorations/(\w+)/",
     ..., {...}}` rows too; check that each listed module has an `Elm.Kernel.<M>` reference in
     the explorations packages (from the package cache, skipped with a note if a package is
     absent) and that `eco/kernel/explorations/<pkg>/<M>.class` is in the jar; extend the jar
     regex to `eco/kernel/(eco|system|experimental|explorations/\w+)/`; check that every
     `Elm_Kernel_` row other than the catch-all has a non-empty module list and comes before it;
     and compare the explorations tables of the `.sh` and the `.js` with these rows, as it already
     does for the `Eco_Kernel_` tables.
   - `runtime/src/codegen/jvm/JvmSymbols.h`, `runtime/src/codegen/jvm/README.md`,
     `runtime/jvm/README.md`: document the explorations rows and packages.
   - `test/jvm/lowering/kernel-binding.mlir`: a comment stating the rule; the first sub-plan that
     adds a row adds a `// MAP:` case for it.
9. **Test projects** (W5). Write each `elm.json` by running the toolchain's stock compiler in a
   scratch copy (`build/toolchain/bin/elm install <pkg>` for each W6 package into a fresh
   application), so the indirect dependencies are the exact solution; then copy the file in.
   - `test/elm-explorations/elm.json`: `elm/core`, `elm/html`, `elm/json`, `elm/browser` and the
     five explorations packages direct. `src/ExplorationsPackagesSmokeTest.elm`: imports one pure
     value from four packages and prints them with `Debug.log` (`Markdown.defaultOptions`,
     `WebGL.Settings.DepthTest.default`, `Benchmark.Status.numBuckets`, `Expect.equal 1 1 |>
     Test.Runner.getFailureReason`), so the packages download, compile and link on every runner
     without reaching any kernel of theirs. Its `main` is a `Platform.worker` that logs and stops.
     Record its CHECK lines from stock Elm (step 12).
   - `test/elm-explorations/ElmExplorationsTest.hpp`: `namespace ElmExplorationsTest`,
     `buildElmExplorationsTestSuite()` returning `ElmE2EBase::buildTestSuite("elm-explorations",
     "Elm Explorations E2E", "elm-explorations/")`.
   - `test/eco-elm-explorations/elm.json`: as above plus `eco/system` and `eco/experimental`
     (version `1.0.0`, as `test/eco-system/elm.json`). `src/EcoExplorationsSmokeTest.elm`: a
     `System.simpleProgram` that writes one line with `Stream.logLine` (as
     `test/eco-system/src/DomGoldenTest.elm` does) and serialises
     `Html.Dom.htmlToString (Html.div [] [ Html.text "ok" ])`, proving the project's wiring.
   - `test/eco-elm-explorations/EcoElmExplorationsTest.hpp`: `buildTestSuite("eco-elm-explorations",
     "Eco Elm Explorations E2E", "eco-elm-explorations/", " --local-package eco/system=" +
     std::string(REPO_ROOT) + "/system-kernel --local-package eco/experimental=" + REPO_ROOT +
     "/experimental-kernel", std::nullopt, true)` (process-output checking, as `EcoSystemTest.hpp`).
   - `test/eco-divergence/elm.json`: add `eco/system 1.0.0` and the five explorations packages
     (with their indirect dependencies); `test/eco-divergence/EcoDivergenceTest.hpp`: pass
     `--local-package eco/system=<repo>/system-kernel`. No test changes here.
10. **Register the projects.**
    - `test/CMakeLists.txt` `ELM_TEST_PACKAGES`: add `elm-explorations eco-elm-explorations`.
    - `test/main.cpp`: include both headers, build both suites, `suite.add` both before
      `sliceCrashersTests`.
    - `test/aot_e2e_main.cpp`: add both to `aot_test_packages()`; in `compile_to_mlir` replace
      `const bool ecoSystem = tc.package_name == "eco-system"` by a set of packages that get
      eco/system (+ eco/experimental): `eco-system`, `eco-elm-explorations`; and give
      `eco-divergence` `--local-package=eco/system=` in addition to its eco/kernel one. Update the
      comment.
    - `test/jvm/jvm_corpus.py` `REGISTERED_LEGACY`: add both names; then run `python3
      test/jvm/jvm_corpus.py manifest` and commit the new `test/jvm/manifest.tsv` rows.
    - `test/scripts/run-jvm-e2e.js` `LOCAL_PACKAGES`: `'eco-elm-explorations': ['system-kernel',
      'experimental-kernel']`, `'eco-divergence': ['system-kernel']`.
    - `test/scripts/jvm-compile-corpus.sh` `suite_flags` and its copy in
      `test/scripts/jvm-bootstrap-smoke.sh`: the same two cases.
    - `test/scripts/run-js-e2e.js` `projectSpecs`: `{ name: 'elm-explorations', dir: ...,
      localPackages: [], sharedInputs: [], modeGuard: false, allowSkipJs: false }` and
      `{ name: 'eco-elm-explorations', ..., localPackages: ['eco/system=' + pkgDir,
      'eco/experimental=' + expDir], sharedInputs: [the same four as eco-system], modeGuard:
      false, allowSkipJs: true }`; update the header comment's project list.
    - `test/scripts/run-elm-e2e.js` `projectSpecs`: add `'elm-explorations'` to `plain`; update the
      header comment.
    - `test/mlir_equivalence_main.cpp` `test_package_dirs()`: add `elm-explorations` (optional,
      keeps the MLIR-equivalence corpus complete).
    - Re-run `cmake --preset build` afterwards: `ELM_TEST_PACKAGES` and the source globs are read
      at configure time.
11. **Inventory script** `scripts/explorations-kernel-inventory.py` (W7). Python 3, standard
    library only.
    - Packages: the five of W6 under `--packages`; a missing package is an error naming the
      directory and saying to build `test/elm-explorations` once (which downloads them).
    - Kernel functions: every `Elm.Kernel.<Module>.<name>` in the package's `src/**/*.elm`
      (dedupe) whose `<Module>` has a `src/Elm/Kernel/<Module>.js` **in the same package**. This
      skips references to core kernels, such as `Elm.Kernel.Debug.toString` in test's
      `src/Test/Internal.elm`, which would otherwise count as a missing explorations kernel. For each, check that `src/Elm/Kernel/<Module>.js` defines `_<Module>_<name>`
      (`var` or `function`), and report a mismatch.
    - Native status: `elm-explorations-kernel/src/**/*.cpp` defines `Elm_Kernel_<Module>_<name>(`
      (and, if `--build <dir>` is given, `nm` finds it as `T` in
      `<dir>/elm-explorations-kernel/libElmExplorations_<Module>.a`).
    - JVM status: the binding row for `<Module>` in `JvmSymbols.cpp` (W4) and a `public static`
      method `<name>` (or `<name>_` for a Java reserved word, `kernelMethodName`) in
      `elm-explorations-kernel/jvm/src/eco/kernel/explorations/<pkg>/<Module>.java`.
    - CSV status: the row's `Visibility` in `design_docs/elm_kernel_functions.csv` (a row still
      `deny-all` for a function that exists natively is reported).
    - Output: one line per function (`package  Module.name  native  jvm  csv`), then per-package
      totals; exit 1 if any function is missing natively or on the JVM, or any CSV row disagrees.
      `--allow-missing` reports without failing (for use while the series is in progress).
12. **Record and check the smoke tests.**
    `node test/scripts/run-elm-e2e.js --project elm-explorations --record
    ExplorationsPackagesSmokeTest`; paste the CHECK lines. For the eco project,
    `node test/scripts/run-js-e2e.js --project eco-elm-explorations --record
    EcoExplorationsSmokeTest`.
13. **Docs.**
    - `docs/build-targets.md`: an `ElmExplorations_<Module>` row in the library table (one line
      for the family), and the new projects where the E2E projects are listed.
    - `docs/testing.md` (if it lists E2E projects): the two new projects and their runners.
    - `design_docs/theory/kernels/kernels.md`: the library table has three rows today and already
      omits eco/experimental (correction 11). Add both rows ("eco/experimental kernels
      (`experimental-kernel/`) | `Eco_Kernel_` | Dynamic, Json.Auto" and "elm-explorations kernels
      (`elm-explorations-kernel/`) | `Elm_Kernel_` | the elm-explorations packages:
      linear-algebra, webgl, test, markdown, benchmark"); the section title "Three libraries under
      two prefixes" becomes "Five libraries under two prefixes"; and
      the JVM paragraph names the `eco.kernel.explorations.<pkg>` binding. Keep the theory text in
      the doc's style (no plan references in prose beyond its References list).
    - `design_docs/elm-divergence.md`: one line that explorations divergences live in
      `test/eco-divergence` too, which now has eco/system for HTML serialisation.
14. **Invariants.** Read `design_docs/invariants.csv` first (CLAUDE.md). Update the rows that
    name the binding or the kernel folders:
    - `JVM_KERN_001` / `JVM_KERN_002` state that `Elm_Kernel_` binds to
      `eco.kernel.elm.<Module>`; add that a module listed in an explorations row binds to
      `eco.kernel.explorations.<pkg>.<Module>`.
    - `KERNEL_TASK_IO_001` lists `eco-kernel/`, `elm-kernel/` and `system-kernel/`; add
      `elm-explorations-kernel/` (and `experimental-kernel/` if still missing).
    Re-grep the CSV for `elm-kernel/` and `eco.kernel.elm` before editing; the list may have grown.

## The kernel-wiring checklist

Every sub-plan that adds a kernel function follows these steps; the README of the folder holds
the same list. `<pkg>` is the folder (`webgl`), `<jpkg>` the Java package (`webgl`), `<Module>`
the kernel home (`WebGL`), `<name>` the function.

**Once per module:**

1. Append `<Module>` to `ECO_EXPLORATIONS_KERNEL_MODS` (`runtime/src/codegen/CMakeLists.txt`).
2. Add `elm_explorations_module(<Module> src/<pkg>/<Module>Exports.cpp [more .cpp])` to
   `elm-explorations-kernel/CMakeLists.txt`.
3. Add or extend the JVM row `{"Elm_Kernel_", "eco/kernel/explorations/<jpkg>/", "", "",
   {"<Module>", ...}}` in `kernelBindingRules()` (`runtime/src/codegen/jvm/JvmSymbols.cpp`),
   before the `Elm_Kernel_` catch-all; mirror it in the tables of
   `test/scripts/jvm-check-kernel-abi.sh` and `test/scripts/jvm-e2e/report.js` (step 8 makes
   this a data change); add a `// MAP:` line to `test/jvm/lowering/kernel-binding.mlir`.
4. Create `elm-explorations-kernel/jvm/src/eco/kernel/explorations/<jpkg>/<Module>.java`
   (`public final class <Module>`, private constructor, a header comment naming the C++ file it
   ports, as `elm-kernel/jvm/src/eco/kernel/elm/Regex.java` does).

**Per function:**

5. Declare `Elm_Kernel_<Module>_<name>(...)` in `src/ExplorationsKernelExports.h`, under the
   module's section. Parameters and result follow the compiler's ABI: `int64_t` for Int,
   `double` for Float, a Char received as `uint64_t` (low 32 bits used) and returned as
   `uint32_t` (`elm-kernel/src/KernelExports.h`), `HPtr` for everything else, Bool included
   (REP_ABI_001, KERN_006). The parameter count is the arity of the kernel's alias annotation in
   the package, or of its reference's type when it has no alias (MONO_037).
6. Define it in `src/<pkg>/<Module>Exports.cpp` inside `extern "C"`; helpers stay in an anonymous
   namespace (only `Elm_Kernel_*` may be an unmangled C name: `check-kernel-c-symbols.sh`). Follow
   kernels.md: root heap values across every allocation and every call into Elm
   (`Elm::StackRootGuard`; one `RootedSlots` record for a buffer), no C++ pointer in a heap
   object, IO only inside a Task binding (`Elm::Platform::makeBinding`,
   `runtime/src/platform/TaskBinding.hpp`; KERNEL_TASK_IO_001), closures applied through
   `eco_apply_closure`.
7. Write the Java twin as a `public static` method of the same name (`name_` for a Java reserved
   word), with the descriptor the ABI gives (`long`, `double`, `int`, else `Object`). It ports the
   C++, not the JS, and its output equals the C++ byte for byte (JVM_KERN_001, JVM_KERN_002).
8. A browser-only function that has no counterpart follows D9 of
   `plans/kernel-lib-bug-fixes.md` (`elm-kernel/src/NotSupportedNatively.hpp`): a Task that can
   fail fails, anything else calls `unsupportedNatively("<Elm function>")`; D2 of the outline
   overrides this for webgl (08).

**Compiler tables** (`compiler/src/Compiler/IR/Kernel/Visibility.elm`):

9. Every type the C++ builds or reads by layout, and every dummy single-constructor type of a
   module that imports a kernel, goes in `kernelOwned`, with a comment citing the C++ file. A
   dummy type also goes in `opaqueTypes`, and in `functionBearingTypes` if its values hold
   closures. Run `python3 scripts/check-kernel-opaque.py` (it scans `~/.eco/*/packages`) and make
   it pass.
10. Add a `kernelUse` entry: in `transparentKernels` if the C++ never builds or looks inside a
    custom value, else in `inspectingKernels` with the types it builds or reads (records it reads
    by field index count: their field order is alphabetical; a `Maybe` it reads is
    `( "elm/core:Maybe", "Maybe" )`). Building a kernel-owned dummy type, a `Task` or a
    virtual-dom node counts as building it: the precedents are `Scheduler.succeed`
    (`Inspects [Task]`), the Json decoder builders (`Inspects [Decoder]`) and `VirtualDom.node`
    (`Inspects` eco/system `Html.Dom` `Node`, `Maybe`, `VirtualDom` `Node`). Cite the C++ file in
    the comment.
11. Facts (`Facts.elm`), lambda-set licenses (`KernelSetFacts.elm`) and types (`KernelTypes.elm`)
    are optional; a kernel without a row is treated conservatively. Add one only with the audit
    the module requires; a license needs lines in `kernel-license-files.csv` and
    `kernel-license-audit.csv`, which `check-kernel-license-manifest.sh` checks.

**Bookkeeping and tests:**

12. Update the function's row in `design_docs/elm_kernel_functions.csv`: `C++ Export` `yes`,
    `Referenced From` without "(not installed)", `Visibility` the `kernelUse` verdict
    (`Transparent` or `Inspects`), `Inspected Types`, `C++ Body` (`path:line`), `Evidence` (one
    sentence on what the body reads and builds).
13. Add E2E tests (W5): a behaviour Elm shares goes in `test/elm-explorations` with CHECK lines
    recorded from stock Elm (`node test/scripts/run-elm-e2e.js --project elm-explorations --record
    <Test>`); an eco-specific one in `test/eco-elm-explorations` (record from the JS target with
    `run-js-e2e.js --record` where the JS target is the reference); a difference from Elm in
    `test/eco-divergence` with a `-- DIVERGENCE:` line. Use `-- SKIP-JS:` only where the behaviour
    exists natively only, with the reason; use `-- JS-ONLY:` for a test of the JS target's own
    behaviour. Native JIT and AOT skip it, and so does the JVM runner
    (`test/scripts/jvm-e2e/directives.js` applies `JS-ONLY` as a skip, "as native"), so no
    `-- SKIP-JVM:` is needed; `run-elm-e2e.js` (stock Elm) ignores it, so such a test lives in
    `test/eco-elm-explorations`, which stock Elm does not run.
14. Run `python3 scripts/explorations-kernel-inventory.py --allow-missing` and check the new rows.

## Tests

- `test/elm-explorations/src/ExplorationsPackagesSmokeTest.elm`: all five runners. CHECK lines
  from stock Elm.
- `test/eco-elm-explorations/src/EcoExplorationsSmokeTest.elm`: JIT, AOT, JVM, JS. CHECK lines
  from the JS target.
- The existing `test/eco-divergence` suite must still pass with eco/system added (JIT, AOT, JVM).
- Unit-level: `python3 scripts/explorations-kernel-inventory.py --allow-missing` runs and lists
  the 113 functions (86 + 17 + 2 + 1 + 4 + 1 + 2) with every one missing; the JVM table checks of
  step 8 pass with no explorations row.

## Gates

Targeted only (the full gate runs once at the end of the series, on the user's go). Run each
test command once, with output to a file (CLAUDE.md).

1. `cmake --preset build`, then `cmake --build build --target test stress-test eco-boot-native`.
2. `TEST_FILTER=explorations cmake --build build --target check 2>&1 | tee /tmp/test_output.txt`
   (the JIT suites; the smoke programs are recompiled by the harness), then
   `TEST_FILTER=eco-divergence` the same way.
3. `ECO_AOT_PACKAGES="elm-explorations eco-elm-explorations eco-divergence" cmake --build build
   --target run-aot-e2e 2>&1 | tee /tmp/aot_output.txt` (`aot_test_packages()` reads a
   space-separated list).
4. `cmake --build build --target eco-jvm`, then `TEST_FILTER=explorations cmake --build build
   --target jvm-e2e-full 2>&1 | tee /tmp/jvm_output.txt`, and `check-jvm` (the binding-table
   checks).
5. `TEST_FILTER=explorations cmake --build build --target run-js-e2e 2>&1 | tee
   /tmp/js_output.txt`; read the totals and grep `FAIL` (the runner's exit code was unreliable
   until Dec 9).
6. `node test/scripts/run-elm-e2e.js --project elm-explorations 2>&1 | tee /tmp/elm_output.txt`.
7. `sh test/scripts/check-kernel-homes.sh .`, `sh test/scripts/check-kernel-c-symbols.sh .` and
   the other guards step 7 touches (each once, output to a file).
8. If the release image is at hand, configure `cmake --preset release` once to check the musl
   install block configures with the empty list (no build needed).

## Unverified / risks

- **Network.** The new projects make every runner download the explorations packages and their
  dependencies on first use (eco's `~/.eco`, the JVM's private home, the stock runner's
  `ELM_HOME`). A host without network fails these suites at the first compile. This matches how
  the `elm/*` packages arrive today; a seeded registry (`GUIDA_REGISTRY`) is out of scope.
- **Benchmark's dependencies.** `mdgriffith/style-elements 5.0.2` and `BrianHicks/elm-trend 2.1.3`
  must compile under eco's front end (they have no kernels). Not yet tried.
- **Kernel-header imports natively.** `Markdown.js` imports `Elm.Kernel.VirtualDom exposing
  (custom, doc)` and `WebGL.js` imports `custom, doc` too; the native VirtualDom has neither
  symbol. The smoke test does not reach these kernels; 07 and 08 must confirm that header imports
  of kernel functions never become link-time references natively.
- **Empty `CACHE INTERNAL` list.** Step 3 sets it to `""` explicitly; a `foreach` over an empty
  list runs zero times, so the loops need no guard. Not yet configured.
- **`Debug.log` of Floats in the smoke test.** `WebGL.Settings.DepthTest.default` is
  `I.DepthTest 513 True 0 1` with Float `near`/`far`; the JS target prints `0` and `1`. If a
  backend prints Floats differently, the CHECK lines expose a divergence unrelated to this plan;
  then drop that value from the smoke test rather than add a DIVERGENCE.
- **Windows whole-archive.** `eco_test_link_eco_system` uses `/WHOLEARCHIVE` on Windows, and
  `eco_order_weak_stub_win32.cpp` notes that the JIT test binary deliberately omits `ElmKernel`.
  The private `ElmKernel_<X>` links of W2 on Windows are unverified (low priority).
- **Third-party license notices are not shipped.** Neither the bundle nor a program jar carries
  license texts for vendored code today (SRELL in `elm-kernel` is the existing case). 07 adds
  md4c (MIT, every native program that uses Markdown) and commonmark-java (BSD-2, in the runtime
  jar, hence every program jar); both licenses require the notice in binary distributions. Master
  ruling M12 (index): 07 adds `THIRD_PARTY_NOTICES.md` to the bundle and the runtime jar.
- **eco/system in `eco-divergence`.** Adding eco/system to that project's `elm.json` makes every
  divergence test build with it as a dependency; none uses it today, so outputs should not change,
  but the JVM manifest's `noncore_kernels` column may change on the next `analyse`.

## Review (2026-12-16)

Adversarial review against the tree; no code built or run.

Changed:
- The D8 "PROBLEM FOR THE MASTER" note and correction 10 now follow master ruling M1 (05 adds
  `eco.runtime.ElmCrash`, thrown only inside `runThunk`).
- W2: `PRIVATE ElmKernel_<X>` per module instead of `PUBLIC ElmKernel`, after
  `system-kernel/CMakeLists.txt` (`EcoSystem_Dom PRIVATE ElmKernel_VirtualDom`).
- Step 3: the list is set to `""` explicitly.
- Step 7: all the guards that hard-code kernel folders are listed (consumer 0: abi-bool,
  root-bounded, scanner-names, large-body-access, resolve-null-guards, static-tls,
  static-asserts). `check-kernel-homes.sh`'s awk pattern `/^set\(ECO_(ELM_)?KERNEL_MODS/` does not
  match the new list, and a new "explorations homes vs Elm homes" block is needed, because both
  use `Elm_Kernel_`.
- Step 8 / W4: only `jvm-check-kernel-table.py` reads `JvmSymbols.cpp`. The `.sh` and `.js` hold
  hard-coded tables; the step now adds hard-coded explorations tables, which the `.py` compares.
- New step 14: `design_docs/invariants.csv` (`JVM_KERN_001`, `JVM_KERN_002`,
  `KERNEL_TASK_IO_001`).
- Checklist 10: building a Task, a dummy type or a node counts as `Inspects` (precedents
  `Scheduler.succeed`, the Json decoders, `VirtualDom.node`).
- Checklist 13: `JS-ONLY` already skips on the JVM (`jvm-e2e/directives.js`), so `SKIP-JVM` is
  dropped.
- Step 11: the inventory counts only modules with a `.js` file in the same package. Without that,
  test's `Elm.Kernel.Debug.toString` would be counted; with it the total is 113.
- Step 13 and correction 11: kernels.md already lacks eco/experimental, so the table needs five
  libraries, not four.
- Risks: Float printing in the smoke test, Windows whole-archive, license notices.

Verified against code: the four lists and their consumers (line ranges in Current state), the
`EcoNativeDriver.cpp` uses, the four install blocks, `eco_apply_unified_link`,
`eco_test_link_eco_system` (deferred; whole-archive or its equivalents), `RuntimeSymbols.cpp`, the
`kernelBindingRules()` order and its first-match rule, the three JVM check scripts, the harness
registration points (`aot_test_packages`, `ecoSystem`, `LOCAL_PACKAGES`, `suite_flags` and the copy
in `jvm-bootstrap-smoke.sh`, `REGISTERED_LEGACY`, the two `projectSpecs`), `Pkg.isKernel`, the CSV
counts (86/17/2/1/4/1/2), and the package caches.

Unverified: the empty-list configure; Windows linking; whether benchmark's dependencies compile
under eco; Float printing on every backend; `V.compiler` is `0 2 0` while `version.txt` says
0.3.0, so the default `--packages` root may move during the series (the script reads
`Version.elm`, so it follows).

## Implementation notes (2026-12-16)

### What was built

- **Folder** `elm-explorations-kernel/`: `CMakeLists.txt` (`project(elm-explorations LANGUAGES C
  CXX)`, `eco_jvm_add_sources(jvm/src)`, `elm_explorations_module(<Mod> <srcs>)` with include dirs
  `src`, `elm-kernel/src`, `runtime/src`, `runtime/src/platform`, `-UNDEBUG` under `ECO_ASSERTS_ON`,
  the `FATAL_ERROR` loop, INTERFACE `ElmExplorations`), `README.md` (layout, package table, how the
  kernels are found, the test projects, the checklist), `LIBRARY_DEPENDENCIES.md` (empty "Chosen
  Libraries" table, module summary), `src/ExplorationsKernelExports.h` (empty `extern "C"` block),
  `jvm/src/eco/kernel/explorations/package-info.java`.
- **List and consumers**: `ECO_EXPLORATIONS_KERNEL_MODS ""` (runtime/src/codegen/CMakeLists.txt);
  `elmExplorationsLibs()` / `glibcElmExplorationsLibs()` in `EcoBootConfig.h`; the eco-boot-native
  deps; `EcoNativeDriver.cpp` (macOS and Windows loops after the experimental archives; Linux appends
  to `ecoKernelFiles`, inside `--start-group`); the four install blocks of the root `CMakeLists.txt`;
  `add_subdirectory(elm-explorations-kernel)` after `experimental-kernel`; `eco_apply_unified_link`;
  `eco_test_link_eco_system`.
- **Guards**: `check-kernel-c-symbols.sh`, `check-static-tls.sh` (archives),
  `check-kernel-abi-bool.sh` (header + `*Exports.cpp`), `check-root-bounded.py`,
  `check-scanner-names.py`, `check-large-body-access.sh`, `check-resolve-null-guards.sh`,
  `run-static-asserts.sh` (include path). `check-kernel-homes.sh`: a new set E of explorations homes
  (the list, the C prefixes of `elm-explorations-kernel/src`, and the JS kernel files of the
  elm-explorations packages in `~/.eco/*/packages` when downloaded), added to block A, and a new
  "explorations homes vs Elm homes" check.
- **JVM binding (W4)**: comment and place for the rows in `JvmSymbols.cpp` (no row);
  `jvm-check-kernel-abi.sh` awk `bind()` looks up `explPkg` (empty table in `BEGIN`, one `split`
  line per package) before `eco.kernel.elm.`; `jvm-e2e/report.js` `EXPLORATIONS_MODULE_PACKAGE`
  (empty Map) consulted for `Elm_Kernel_`; `jvm-check-kernel-table.py` checks 4-7 (one catch-all,
  explorations rows non-empty and before it, known `jpkg`, no module in two rows; each listed module
  referenced by its Elm package in the eco cache, skipped with a note when absent; the `.sh`/`.js`
  explorations tables equal the cpp's; the jar has `eco/kernel/explorations/<jpkg>/<M>`, and no class
  there is named like another package's module). Negative-tested in a scratch copy of the tree (rows
  after the catch-all, an unknown module, copies out of sync, missing classes all reported; the awk
  binds `Elm_Kernel_MJS_*` to `eco.kernel.explorations.linearalgebra.MJS`). Docs: `JvmSymbols.h`,
  `runtime/src/codegen/jvm/README.md`, `runtime/jvm/README.md`, `kernel-binding.mlir` comment.
- **Test projects**: `test/elm-explorations` (`ExplorationsPackagesSmokeTest`, CHECK lines recorded
  from stock Elm 0.19.1 with `--record`), `test/eco-elm-explorations` (`EcoExplorationsSmokeTest`,
  recorded from the JS target: identical lines), their `*.hpp`; `test/eco-divergence/elm.json` gains
  eco/system and the five packages, `EcoDivergenceTest.hpp` passes `--local-package eco/system`.
  Registered in `ELM_TEST_PACKAGES`, `main.cpp`, `aot_e2e_main.cpp` (set `kEcoSystemPackages`;
  eco-divergence also gets eco/system), `jvm_corpus.py` `REGISTERED_LEGACY` + regenerated
  `test/jvm/manifest.tsv`, `run-jvm-e2e.js` `LOCAL_PACKAGES`, `jvm-compile-corpus.sh` and
  `jvm-bootstrap-smoke.sh` `suite_flags`, `run-js-e2e.js` and `run-elm-e2e.js` `projectSpecs`,
  `mlir_equivalence_main.cpp`.
- **Inventory** `scripts/explorations-kernel-inventory.py` (`--packages`, `--build`,
  `--allow-missing`). Reports 113 functions (86/19/5/1/2), all missing natively and on the JVM, all
  113 CSV rows agreeing.
- **Docs**: `docs/build-targets.md`, `docs/testing.md`, `design_docs/theory/kernels/kernels.md`
  (five libraries; explorations binding; references), `design_docs/elm-divergence.md`.
- **Invariants**: `KERNEL_TASK_IO_001` (adds `experimental-kernel/` and `elm-explorations-kernel/`),
  `JVM_KERN_001` (explorations rows, the checks, a code path), `JVM_KERN_002` (class
  `eco.kernel.explorations.<pkg>.<Module>`, a code path).

### Deviations

- **elm.json versions.** `elm install` into a fresh application solves to elm/html 1.0.1, elm/json
  1.1.4, elm/virtual-dom 1.0.6. The projects pin elm/html 1.0.0, elm/json 1.1.3 and
  elm/virtual-dom 1.0.3 instead, the versions every other E2E project uses (and that the native
  VirtualDom kernel is tested against); the rest is the solver's exact solution (BrianHicks/elm-trend
  2.1.3, elm/bytes 1.0.8, elm/random 1.0.0, elm/regex 1.0.0, elm/time 1.0.0, elm/url 1.0.0,
  mdgriffith/style-elements 5.0.2, robinheghan/murmur3 1.0.0). Stock Elm accepts the files.
  `test/eco-elm-explorations` and `test/eco-divergence` also list elm/http 2.0.0 and elm/file 1.0.5
  (indirect), which eco/system needs.
- **Checklist step 5:** a Char is received as `uint64_t` (low 32 bits) and returned as `uint32_t`,
  as `elm-kernel/src/KernelExports.h` says, not `uint32_t` both ways; corrected here and in the
  README. Checklist step 2 in the README also spells out the `target_link_libraries(... PRIVATE
  ElmKernel_<X>)` line and the reconfigure.
- `run-elm-e2e.js`'s list of eco's own suites in its header comment was stale; it now names them.
- `python3 test/jvm/jvm_corpus.py manifest` also added 11 rows for tests that already existed but
  were missing from `test/jvm/manifest.tsv` (eco-divergence/BrowserEventsWorkerSubscriptionCrashTest,
  eco-elm-bytes/BytesFormsInlineTest, eco-mlir/CharCaseGcLeafTest and eight `elm` suite tests), as
  the command does by design.

### Gate results (2026-12-16, this container)

1. `cmake --preset build` OK; `cmake --build build --target test stress-test eco-boot-native` OK.
2. JIT: `TEST_FILTER=explorations` `check`: 2/2 passed. `TEST_FILTER=eco-divergence`: 50/50; that
   run reused 39 cached `.mlir` files compiled before the elm.json change, so it was run again
   (`run-tests`) after `rm -rf build/test/eco-divergence/eco-stuff`: 44 compiled, 0 cached, 50/50.
3. AOT (`ECO_AOT_PACKAGES="elm-explorations eco-elm-explorations eco-divergence"`): 44/44 passed,
   7 skipped (SKIP-AOT, LINUX-ONLY, COMPILE-ERROR), both smoke tests among the passes.
4. `eco-jvm` OK (the source list includes the package-info.java; it produces no class).
   `jvm-e2e-full` with `TEST_FILTER=explorations,eco-divergence`: 49/49 passed, 3 skipped (the
   existing SKIP-JVM tests of eco-divergence), kernel census 84 declarations, 0 unresolved.
   `check-jvm`: OK (`jvm-check-kernel-table`: 21 modules in 3 rows, 0 explorations rows;
   kernel-abi 77/77; fixtures 243/243).
5. `run-js-e2e` (`TEST_FILTER=explorations`): Tests run: 2, passed: 2, failed: 0.
6. `run-elm-e2e.js --project elm-explorations`: 1/1 passed.
7. Guards: `check-kernel-homes.sh` OK (7 explorations homes vs 23 Elm homes),
   `check-kernel-c-symbols.sh`, `check-kernel-abi-bool.sh`, `check-root-bounded.py`,
   `check-scanner-names.py`, `check-large-body-access.sh`, `check-resolve-null-guards.sh`,
   `check-static-tls.sh` (796 of 1024 B), `run-static-asserts.sh` (1 compile-ok): all exit 0.
   Inventory `--allow-missing` (and with `--build build`): exit 0, 113 functions; without the flag:
   exit 1, as intended.
8. Not run: no musl/release toolchain in this container.

Risks the runs settled: the empty `CACHE INTERNAL` list configures and generates `return { };`;
benchmark's dependencies (style-elements, elm-trend) compile under eco's front end; natively and on
the JVM `Debug.toString` prints the Floats of `DepthTest 513 True 0 1` as JS does; header imports of
`VirtualDom.custom`/`doc` in `Markdown.js` and `WebGL.js` did not become link references (those
kernels are not reached, so 07 and 08 must still confirm it for programs that reach them).

### Unverified / for later sub-plans

- Windows and macOS links (whole-archive with private `ElmKernel_<X>` links), the release (musl)
  configure and the glibc output-runtime tree: not built here (the lists are empty, so they only
  add zero-iteration loops).
- `python3 scripts/check-kernel-opaque.py` fails now that test, markdown and benchmark are in
  `~/.eco` (it already failed for webgl's `Bigger`/`Smaller`): `Benchmark.LowLevel.Operation`,
  `Test.Html.Internal.Inert.Node`, `Test.Runner.Runnable`/`Simplifiable` are missing from
  `Visibility.elm`. Checklist step 9 makes it pass; it is for 05, 06 and 08 (no gate runs it).
- `design_docs/elm_kernel_functions.csv` still says "(not installed)" for test, markdown and
  benchmark; checklist step 12 updates each row as its kernel lands.

