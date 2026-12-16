---
status: partial
updated: 2026-12-16
remaining: "Steps 1-9 implemented (commit.txt); owed: the dev image rebuild and step 8's in-image checks (java -version 27, tla-check, tla-check-deep, jvm-jdk without a download); the final gates full, bootstrap, full-jvm, bootstrap-jvm, tla-check, plus jvm-e2e-forbid and the installed-tree check of step 1"
---

# JVM source layout, kernel folder names, independent builds and one JDK

The JVM backend landed (rebased onto master on 2026-12-15) with its Java code in one top-level folder,
`jvm/`, while the native backend keeps its kernels in `elm-kernel-cpp/`, `eco-kernel-cpp/`,
`system-kernel-cpp/` and `experimental-kernel-cpp/` and its runtime in `runtime/`. This plan:

1. renames the four kernel folders to drop `-cpp` (they hold C++, JavaScript and Elm, and will hold Java);
2. moves the JVM's Java runtime under `runtime/` and each Java kernel into the kernel folder of the
   package it implements, so that every kernel's native, JS and JVM implementations sit together;
3. renames the Java packages to match the new locations (`eco.runtime.*` for the runtime,
   `eco.kernel.<elm|eco|system|experimental>.*` for the kernels), with the lowering bound to them;
4. restructures the CMake build so that the native and the JVM backends can each be configured and
   built without the other;
5. defines the build and gate targets of each backend;
6. reduces the project to one JDK (the pinned Temurin 27), used by the JVM backend and the TLA+ tools.

Native generated code, kernel symbols and output paths inside `build/` do not change. JVM generated code
changes only in the names of the kernel and runtime classes it references (step 5). Every step is
checked by identity where it can be (same native MLIR, same `eco-runtime.jar` entries for the pure move,
the same bytecode modulo the package map for the repackaging), and by the gates otherwise.

## Decisions (user, 2026-12-15)

- **D1. Rename all four kernel folders:** `elm-kernel-cpp/` -> `elm-kernel/`, `eco-kernel-cpp/` ->
  `eco-kernel/`, `system-kernel-cpp/` -> `system-kernel/`, `experimental-kernel-cpp/` ->
  `experimental-kernel/`.
- **D2. References:** rewrite every reference in code, build files, scripts, CI, docs, everything under
  `design_docs/` (including `invariants.csv` and `design_docs/jvm-backend/`), and every plan whose status
  is `not-started` or `partial`. Plans whose status is `done`, `superseded` or `abandoned` stay as
  written: they record what was true when they were finished.
- **D3. Repackage the Java code to reflect its new location** (package scheme below). The kernel
  binding in `JvmSymbols.cpp`, the class names the lowering emits, the twin table, the box-census rules
  and allow-list, and every test that names a class follow.
- **D4. The native `eco` keeps `.jar` output** when both backends are configured (it force-links the
  JVM driver). The `release` preset turns the JVM backend off until a release ships it.
- **D5. One JDK, Temurin 27** (the `deps/versions.env` pin) for the JVM backend and the TLA+ tools: the
  TLA+ check below (TLC quick tier and every Apalache row on 27) holds.

## Current state (measured 2026-12-15)

**Java side, `jvm/`** (built by `jvm/CMakeLists.txt` into `build/jvm/eco-runtime.jar`, one jar for the
runtime and every kernel):

| path | files | what |
|---|---|---|
| `jvm/runtime/src/eco/runtime/**` | 307 `.java` | the runtime: shapes, closures, strings, lists, equality, printing, `Main` |
| `jvm/runtime/tools/gen_shapes.py` | 1 | generates the fixed shape classes |
| `jvm/kernel/src/eco/kernel/elm/**` | 64 `.java` | elm/* kernels (`Elm_Kernel_*` -> `eco.kernel.elm.*`), helpers `bytes`, `json`, `regex`, `time`, `http`, `html` |
| `jvm/kernel/src/eco/kernel/eco/**` | 29 `.java` | eco/kernel, eco/system and eco/experimental kernels (`Eco_Kernel_*` -> `eco.kernel.eco.*`) |
| `jvm/kernel/src/eco/kernel/platform/**` | 18 `.java` | scheduler, managers, ports, flags, event loop |
| `jvm/kernel/src/eco/kernel/io/**` | 92 `.java` | errno, handle tables, signals, streams, files, processes, sockets, TLS, HTTP, WebSocket |
| `jvm/kernel/tools/` | 4 | `KernelTwins.java` (builds the twin table into the jar), `gen_case_tables.py`, `gen_regex_tables.py`, `regex_tables_dump.cpp` |
| `jvm/test/**` | 126 | Java self-tests (`jvm-selftest`) and `hosts/TestHosts.java` (the E2E runner's port hosts) |
| `jvm/tools/boxcensus/` | 6 | the box-census agent (`jvm-box-census`), a test tool |
| `jvm/bootstrap/CMakeLists.txt` | 1 | the JVM self-build targets (`eco-compiler-jvm-mlir` ... `jvm-bootstrap`) |
| `jvm/CMakeLists.txt`, `jvm/README.md`, `jvm/kernel/README.md` | 3 | build and docs |

**C++ side, `runtime/src/codegen/jvm/`** (41 files + `dialect/` 14 files, ~21k lines): the class-file
writer (`EcoJvmClassFile`), the `jvm` dialect, emitter and passes (`EcoJvmDialect`, `EcoJvmEmitter`,
`EcoJvmTransforms`), the eco -> JVM lowering and driver (`EcoJvmDriverStatic`) and `eco-jvmc`. It links the
eco dialect (`EcoDialect`) and MLIR's IR, parser and pass libraries, **not** LLVM code generation and not
the native runtime or kernels. It is added from `runtime/src/codegen/CMakeLists.txt` under
`ECO_JVM_BACKEND`, and the eco dialect is defined in that same file, next to all of the native
backend's passes and drivers.

**How the lowering names Java classes today.**
- `JvmSymbols.cpp` `kernelBindingRules()`: `Elm_Kernel_<M>_<f>` -> `eco/kernel/elm/<M>.<f>`;
  `Eco_Kernel_<M>_<f>` -> `eco/kernel/eco/<M>.<f>` for all three eco packages ("their module names are
  disjoint, so one package serves them all"); `Eco_System_registerManager_<Home>` ->
  `eco/kernel/eco/Managers.registerManager_<Home>`. `test/scripts/jvm-check-kernel-abi.sh` carries the
  same table.
- Fixed class names in the lowering: `EcoToJvmHash.cpp` (`eco/kernel/eco/{HashOps,ValueHash,FNV}`),
  `EcoToJvmArray.cpp`, `EcoToJvmSpan.cpp`, `EcoToJvmString.cpp` (`eco/kernel/elm/...`) and 41 references to
  `eco/runtime/...`.
- Other names held as strings: `eco/kernel/eco/System.java` (`Class.forName("eco.kernel.io.stream.Streams")`),
  the box census (`jvm/tools/boxcensus/.../Rules.java`, `Scan.java`: the `eco/kernel/` prefix marks a
  kernel class "KJ", everything else "RJ"; `eco/kernel/eco/ValueHash` special-cased),
  `KernelTwins.java` (scans classes under `eco/kernel/` only), `test/jvm/box-allowlist.md`,
  `test/scripts/{jvm-check-kernel-abi.sh,check-jvm-array-access.sh,jvm-box-census-static.py,jvm-e2e/*.js}`,
  `test/jvm/dialect/kernel-twins*.{tsv,mlir}`, `test/jvm/dialect/hash-ops.mlir`,
  `test/jvm/lowering/{kernel-binding,hash}.mlir`.

**Coupling today.**
- `ECO_JVM_BACKEND` (default ON on Linux) adds the JVM targets, and `eco` and `eco-quick` then
  force-link `EcoJvmDriverStatic` (so `eco make --output=x.jar` lowers in process). A native build on
  Linux therefore compiles the JVM lowering.
- There is no switch for the native backend: a JVM-only configure still configures, and `eco-jvmc`
  still needs, `runtime/src/codegen/CMakeLists.txt` with all native passes. `ECO_FRONTEND_ONLY` turns
  off both backends.
- The front end of a jar build is the JS-hosted compiler (`guida`, Stage 1), or the native `eco`.

**Kernel folders.** Each holds an Elm package (`elm.json`, `src/*.elm`), its JS kernels
(`src/Eco/Kernel/*.js`) and its C++ kernels (`src/<pkg>/...`); `elm-kernel-cpp/` holds only C++ (elm/*
JS kernels come from the stock packages and `compiler/kernel-overrides`). About 500 files outside
`build/` name a `*-kernel-cpp` path, among them CMake, scripts, CI workflows, `Builder.Stuff`'s bundled
package probe (`share/eco/kernel/eco-kernel-cpp`, so the install layout), docs and plans.

**Java installs** (`docker/eco-dev.Dockerfile`):
- Temurin **21** JRE at `/opt/java`, `java` on `PATH`, `JAVA_HOME=/opt/java`: TLC (`tla2tools.jar`
  1.8.0) and Apalache 0.62.2 (which needs Java 21+), the TLA+ layer, `INSTALL_TLA=1`;
- Temurin **27** JDK at `/opt/jdk-27`, `ECO_JDK_HOME`, not on `PATH`: the JVM backend
  (`deps/versions.env` `JDK_*`, `cmake/EcoJdk.cmake`, which otherwise fetches the same pin into
  `build/toolchain/jdk/`), `INSTALL_JDK=1`.

No other image (`static-*`, `llvm-*`, `genmc`) and no CI workflow installs Java.

## Package scheme (D3)

The rule: a class's package is named after the folder it lives in. The runtime is `eco.runtime.*`;
a kernel folder `<name>-kernel/` holds `eco.kernel.<name>.*`.

| Java source root | package(s) | classes |
|---|---|---|
| `runtime/jvm/src/` | `eco.runtime`, `eco.runtime.shape` (unchanged) | the runtime (307) |
| | `eco.runtime` (was `eco.kernel.eco`) | `ValueHash`, `HashOps` (no name clash: the runtime has only `HashSlot`) |
| | `eco.runtime.platform` (was `eco.kernel.platform`) | scheduler, managers' machinery, ports, flags, event loop (18) |
| `elm-kernel/jvm/src/` | `eco.kernel.elm`, `eco.kernel.elm.{bytes,json,regex,time,http,html}` (unchanged) | elm/* kernels (64) |
| `eco-kernel/jvm/src/` | `eco.kernel.eco` (unchanged) | `Crash`, `GC`, `Hash`, `MVar`, `NativeDriver` |
| `system-kernel/jvm/src/` | `eco.kernel.system` (was `eco.kernel.eco`) | `Bitmap`, `ChildProcess`, `Dom`, `FileSystem`, `FNV`, `HttpServer`, `HttpStream`, `SeqDictTrie`, `Socket`, `Stream`, `System`, `Terminal`, `Tls`, `WebSocket`, `Hashed`, `Managers` |
| | `eco.kernel.system.io`, `eco.kernel.system.io.*` (was `eco.kernel.io.*`) | the service layer (92) |
| `experimental-kernel/jvm/src/` | `eco.kernel.experimental`, `eco.kernel.experimental.dynamic` (was `eco.kernel.eco`, `eco.kernel.eco.dynamic`) | `Dynamic`, `JsonAuto`, the `dynamic` helpers |

Every `eco.kernel.eco` class was assigned by the package whose Elm or JS declares its
`Eco.Kernel.<Name>` module (checked 2026-12-15). The four without one are assigned by their native
counterpart: `ValueHash`/`HashOps` serve generated code and port `runtime/src/allocator/ValueHash.cpp`;
`Hashed` is eco/system's `Hash.Hashed`; `Managers` are eco/system's effect managers
(natively `system-kernel-cpp/src/eco-system/*Manager.cpp`).

`Shapes.java` builds `"eco.runtime.shape." + name` and `Ports.java` loads port-host classes by the
name the host gives; neither prefix changes. The test sources follow the classes they test:
`HashOpsTest` -> `eco.runtime`, `ManagersTest` -> `eco.kernel.system`, `eco.kernel.io.stream` tests ->
`eco.kernel.system.io.stream`, `NativeHashOrderTest` -> `eco.runtime.platform`. The test-only packages
(`kernel`, `runtime`, `eco.program.*`, `hosts`) keep their names.

**Binding.** `Eco_Kernel_<M>` no longer maps to one package. `kernelBindingRules()` gets a module table:
`{Crash, GC, Hash, MVar, NativeDriver}` -> `eco/kernel/eco/`, `{Dynamic, JsonAuto}` ->
`eco/kernel/experimental/`, every eco/system module -> `eco/kernel/system/`, listed explicitly. A module in
no row is a lowering error, as an unmatched prefix is today, so a new kernel module cannot silently land
in the wrong package. `Eco_System_registerManager_` binds `eco/kernel/system/Managers`.
`jvm-check-kernel-abi.sh` carries the same table, and a new check compares the table with the jar: every
kernel class under `eco/kernel/{eco,system,experimental}/` that has a static method named by an
`Eco_Kernel_` symbol is in the row of its own package, and every row names a class that exists.

**What else follows the scheme.**
- `EcoToJvmHash.cpp`: `eco/runtime/HashOps`, `eco/runtime/ValueHash`, `eco/kernel/system/FNV`.
- `System.java`: `Class.forName("eco.kernel.system.io.stream.Streams")`.
- `KernelTwins.java`: unchanged prefix (`eco/kernel/`), so the twin rows of moved kernel classes keep
  being generated; the platform classes and `ValueHash`/`HashOps` had no twin rows and have none now.
- Box census: `Rules.java` classifies by prefix (`eco/kernel/` "KJ", else "RJ"), so `eco.runtime.platform`,
  `ValueHash` and `HashOps` become "RJ" (runtime Java), which they are. The `ValueHash` special case and
  the allow-list rows that name these classes (`test/jvm/box-allowlist.md`) are updated in
  the same change, and `jvm-e2e-forbid` shows whether any allowed box moved category.
- Fixtures and scripts: the files listed under "How the lowering names Java classes today".

## Target layout

| from | to |
|---|---|
| `jvm/runtime/src/eco/runtime/**` | `runtime/jvm/src/eco/runtime/**` |
| `jvm/runtime/tools/gen_shapes.py` | `runtime/jvm/tools/` |
| `jvm/kernel/src/eco/kernel/platform/**` | `runtime/jvm/src/eco/runtime/platform/**` |
| `jvm/kernel/src/eco/kernel/eco/{ValueHash,HashOps}.java` | `runtime/jvm/src/eco/runtime/` |
| `jvm/kernel/tools/KernelTwins.java` | `runtime/jvm/tools/` (builds the twin table of the whole jar) |
| `jvm/kernel/src/eco/kernel/elm/**` | `elm-kernel/jvm/src/eco/kernel/elm/**` |
| `jvm/kernel/tools/{gen_case_tables.py,gen_regex_tables.py,regex_tables_dump.cpp}` | `elm-kernel/jvm/tools/` |
| `jvm/kernel/src/eco/kernel/eco/{Crash,GC,Hash,MVar,NativeDriver}.java` | `eco-kernel/jvm/src/eco/kernel/eco/` |
| `jvm/kernel/src/eco/kernel/eco/{Bitmap,...,WebSocket,Hashed,Managers}.java` | `system-kernel/jvm/src/eco/kernel/system/` |
| `jvm/kernel/src/eco/kernel/io/**` | `system-kernel/jvm/src/eco/kernel/system/io/**` |
| `jvm/kernel/src/eco/kernel/eco/{Dynamic,JsonAuto}.java`, `eco/dynamic/**` | `experimental-kernel/jvm/src/eco/kernel/experimental/**` |
| `jvm/test/**` | `test/jvm/selftest/**` (package folders per the scheme); `hosts/` -> `test/jvm/hosts/` |
| `jvm/tools/boxcensus/` | `test/jvm/tools/boxcensus/` (a test agent) |
| `jvm/bootstrap/CMakeLists.txt` | `compiler/cmake/JvmBootstrap.cmake` (beside the native `bootstrap` target) |
| `jvm/CMakeLists.txt` | `cmake/EcoJvm.cmake` + `runtime/jvm/CMakeLists.txt` + `test/jvm/CMakeLists.txt` (see Build) |
| `jvm/README.md`, `jvm/kernel/README.md` | `runtime/jvm/README.md`, `docs/jvm-backend.md` |
| `runtime/src/codegen/jvm/**` (C++) | stays: JVM code generation, the sibling of the native code generation |
| eco dialect: `runtime/src/codegen/{Ops.td,Eco*Ops.td,EcoDialect.*,EcoOps.*}` | `runtime/src/codegen/dialect/` (own `CMakeLists.txt`): shared by both backends |

`jvm/` is then gone. Each kernel folder has the same shape: `elm.json` + `src/` (Elm, JS, C++), and
`jvm/src/` (Java source root, package folders inside) + `jvm/tools/` where needed. Java sources stay out
of `src/` so that the Elm package source directory (copied into `~/.eco` as a local package) does not
carry them.

## Build

**Options.**
- `ECO_NATIVE_BACKEND` (new, default ON): the native runtime, native kernels' C++ libraries, the
  native passes and drivers, `eco`, `eco-quick`, `ecoc`, the native gates.
- `ECO_JVM_BACKEND` (exists, default ON on Linux): the JDK, the Java jar, the C++ JVM lowering,
  `eco-jvmc`, the JVM gates; with `ECO_NATIVE_BACKEND` also on, `eco` links the JVM driver (D4).
- Both need the eco dialect (MLIR install) and, for a front end, Stage 1 (`node` + stock `elm`), which
  stays unconditional unless `ECO_FRONTEND_ONLY`.
- Presets: `build` (both, as today), new `jvm` (native OFF, JVM ON), new `native` (JVM OFF);
  `release` gets `ECO_JVM_BACKEND=OFF` (D4).

**CMake is the right tool for the Java side too.** The jar is a handful of custom commands (`javac` with
an `@argfile`, `jar`, the twin-table step) over the pinned JDK, with no third-party library. Gradle or
Maven would add a second build system, a network dependency and a second idea of "up to date" for
targets that C++ targets and gates depend on (`eco` links a driver that embeds the jar's path; the E2E
targets need the jar, `eco-jvmc` and Stage 1 together). Keep the existing approach and make it span the
new folders:

- `cmake/EcoJvm.cmake`: `eco_jvm_add_sources(<root>)` appends a Java source root to a global property
  (`ECO_JVM_SOURCE_ROOTS`); the `_eco_jvm_argfile` helper and the `javac` flags move here.
- Each kernel folder's `CMakeLists.txt` calls `eco_jvm_add_sources(${CMAKE_CURRENT_SOURCE_DIR}/jvm/src)`
  under `ECO_JVM_BACKEND`, and keeps its C++ libraries under `ECO_NATIVE_BACKEND`.
- `runtime/jvm/CMakeLists.txt`, added after the kernel folders, adds its own root, globs every root
  (`CONFIGURE_DEPENDS`, sorted) and defines `jvm-runtime`/`jvm-kernel-twins` as `jvm/CMakeLists.txt`
  does today; the jar stays `build/jvm/eco-runtime.jar` (`ECO_JVM_RUNTIME_JAR`).
- `test/jvm/CMakeLists.txt`: `jvm-selftest`, `jvm-box-census`.
- `runtime/src/codegen/CMakeLists.txt`: `add_subdirectory(dialect)` always; the native part under
  `ECO_NATIVE_BACKEND`; `add_subdirectory(jvm)` under `ECO_JVM_BACKEND`.
- `compiler/CMakeLists.txt`: `eco`, `eco-quick` and the native bootstrap under `ECO_NATIVE_BACKEND`;
  `include(cmake/JvmBootstrap.cmake)` under `ECO_JVM_BACKEND`.

A JVM-only build then needs MLIR (for the eco dialect and `eco-jvmc`), node, the stock `elm`, and the
JDK (fetched or `ECO_JDK_HOME`); it compiles no native runtime, kernel or LLVM code generation.

## Targets

| target | backend | what |
|---|---|---|
| `eco` | native | the unified native compiler, with `.jar` output when the JVM backend is configured (D4) |
| `eco-jvm` (new umbrella) | JVM | everything a jar build needs from the JS-hosted front end: `guida`, `eco-jvmc`, `jvm-runtime` |
| `eco-jar` (rename of `eco-compiler-jar`) | JVM | the compiler itself as a jar (bootstrap J1b) |
| `check` / `full` / `bootstrap` | native | unchanged; `full`'s `ECO_FULL_JVM` stays available |
| `check-jvm` (new) | JVM | the fast JVM tests: `jvm-classfile-test`, `jvm-dialect-test`, `jvm-lowering-test`, `jvm-selftest`, `jvm-fixtures` |
| `full-jvm` (new) | JVM | rebuild the front end, `check-jvm`, `jvm-e2e-full`, `jvm-e2e-stress`, `run-jar-output-tests` |
| `bootstrap-jvm` (new alias of `jvm-bootstrap`) | JVM | the JVM self-build, M1 == M2, jar1 == jar2 == jar3 |
| existing `jvm-*` targets | JVM | kept under their names (`jvm-e2e`, `jvm-e2e-compile`, `jvm-e2e-forbid`, `jvm-box-census`, ...) |

`docs/build-targets.md`, `docs/testing.md`, `docs/jvm-backend.md` and `CLAUDE.md` ("Build Commands",
"Running Tests") list them.

## One JDK

**Today:** two (Temurin 21 JRE for TLA+, Temurin 27 JDK for eco). **Plan:** keep only the pinned JDK
(`deps/versions.env` `JDK_FEATURE=27`, `JDK_VERSION`, per-platform SHA-256), installed once in the image
at `/opt/jdk-<JDK_FEATURE>`:

- `docker/eco-dev.Dockerfile`: drop the Temurin 21 JRE layer and its `TEMURIN_*` build arguments; the JDK
  layer moves before the TLA+ layer, sets `JAVA_HOME=/opt/jdk-27`, links `java` onto `PATH` (the
  `tlc`/`sany`/`pcal`/`tlatex` wrappers and `apalache-mc` call `java`) and keeps `ECO_JDK_HOME`.
  `INSTALL_JDK` and `INSTALL_TLA` stay independent; `INSTALL_TLA=1` now requires `INSTALL_JDK=1` (fail
  the build with a message otherwise).
- `cmake/EcoJdk.cmake` unchanged; `test/tla` keeps `java` on `PATH` (TLA+ runs need no CMake JDK), and
  its README names the JDK pin as the Java it is checked with.
- Hosts outside the image (macOS, Windows): the JVM backend fetches the pin as today; the TLA+ tools
  take any Java 21+ on `PATH` (documented, not enforced).

### TLA+ on Java 27

Run on 2026-12-15 in the current dev image with the pinned JDK (`build/toolchain/jdk`, Temurin
27.0.1.1+4) first on `PATH`, against TLC 1.8.0 and Apalache 0.62.2:

- quick tier (`run_models.py --tier quick --jobs 4 --workers 2 --java-opts=-Xmx2g`, 297 TLC rows,
  every module parsed by SANY and every PlusCal translation checked fresh): **297/297 as expected**, 528 s.
- Apalache (`run_models.py --tier deep --tool apalache --jobs 3 --java-opts=-Xmx3g`, every Apalache row
  the project has): **18/18 as expected** (17 `pass`, `neg5_P1Write` `violates:LemmaCoreStep` as
  registered), 2,639 s; no JVM warning in the logs (the launcher's `--sun-misc-unsafe-memory-access=allow`
  covers Java 24+).

So the TLA+ tools need nothing but `java` 27 on `PATH`, and D5 holds. The deep tier's 61 TLC rows were not
run here (TLC passed every quick row on 27); step 8 runs `tla-check-deep` in the rebuilt image.

## Steps

Each step builds, passes its checks and is committed on its own (message in `commit.txt`, GITSTYLE.md).

1. **Kernel folder rename** (D1, D2). `git mv` the four folders; a script rewrites the paths in every
   file of D2's set (CMake, scripts, CI path filters, `Builder.Stuff`'s bundled-package probe and the
   install rules, `benchmarks/lss-loop-snap.sh`, docs, `design_docs/`, open plans). Check: configure from
   scratch, `full`, `elm-tests`, `bootstrap`, the JS E2E runner; an installed tree (`--target package`)
   still finds its bundled packages; `grep -r -- '-kernel-cpp'` finds only finished plans.
2. **Eco dialect into `runtime/src/codegen/dialect/`.** Move the `.td` files and `EcoDialect`/`EcoOps`
   sources, give them their own `CMakeLists.txt`; no content change. Check: `ecoc` and `eco-jvmc` build;
   MLIR of a fixed program byte-identical.
3. **`ECO_NATIVE_BACKEND` and the presets.** Gate the native parts; add `jvm` and `native` presets and
   `release`'s `ECO_JVM_BACKEND=OFF`. Check: fresh `--preset jvm` configure and `eco-jvm` build compile no
   `runtime/src/allocator` or kernel C++; fresh `--preset native` builds `eco` without `EcoJvmDriverStatic`
   and `eco make --output=x.jar` reports that the JVM backend is not built; `--preset build` unchanged.
4. **Java moves, packages unchanged.** `git mv` the Java sources into the new source roots, keeping each
   file's package for now (so the package folders under each root are the old ones); `cmake/EcoJvm.cmake`,
   the kernel folders' `eco_jvm_add_sources`, `runtime/jvm/CMakeLists.txt`. Check: `eco-runtime.jar` has
   the same entries with the same bytes as before (sorted `unzip -Z1` lists and each entry's SHA-256; the
   jar already fixes entry dates), `kernel-twins.tsv` identical, `jvm-selftest`.
5. **Repackage** (D3). Move each file into its package folder of the scheme, rewrite `package` and
   `import` lines and the string references (`System.java`, box census, `KernelTwins.java` if needed);
   the module table in `JvmSymbols.cpp` and `jvm-check-kernel-abi.sh`; the fixed names in
   `EcoToJvmHash.cpp`; fixtures, scripts, the twin-table fixtures and the box allow-list; the new
   table-against-jar check. Check, by identity modulo the package map: `javap -c -p -constants` of every
   class of the old and the new `eco-runtime.jar`, with the old listing passed through the map
   (`eco/kernel/io/` -> `eco/kernel/system/io/`, ...), are identical; a program corpus lowered by the old and
   the new `eco-jvmc` gives jars whose `javap` listings are identical through the same map. Then
   `jvm-selftest`, `jvm-lowering-test`, `jvm-dialect-test`, `jvm-e2e-full`, `jvm-e2e-forbid`.
6. **Tests, tools and bootstrap moves.** `jvm/test` -> `test/jvm/selftest`, hosts, box census, the
   bootstrap targets; delete `jvm/`. Check: `check-jvm`, `jvm-e2e-full`, `jvm-box-census`.
7. **Targets.** `eco-jvm`, `eco-jar`, `check-jvm`, `full-jvm`, `bootstrap-jvm`; docs. Check: each target
   from a fresh `jvm` preset tree; `full-jvm` green.
8. **One JDK.** Dockerfile as above; rebuild the dev image. Check in the new image: `java -version` is
   27; `tla-check` (quick tier) and `tla-check-deep` (deep tier, TLC and Apalache) green; `jvm-jdk`
   resolves `ECO_JDK_HOME` without a download.
9. **Rewrite remaining references** (D2). `design_docs/jvm-backend/*`, `design_docs/theory/*`,
   `invariants.csv` rows that cite `jvm/...` paths or Java packages, comments in
   `runtime/src/codegen/jvm/*.cpp` (262 files cite `jvm/runtime/...` or `jvm/kernel/...`), open plans.
   Check: `grep -rE 'jvm/(runtime|kernel|test|tools|bootstrap)/'` and
   `grep -rE 'eco[./]kernel[./](io|platform)|kernel/eco/(ValueHash|HashOps|Managers|Hashed|Dynamic|JsonAuto)'`
   find only finished plans; TLA canary unaffected (no allocator file changes).

Final gates (on the user's go): `full`, `bootstrap`, `full-jvm`, `bootstrap-jvm`, `tla-check`.

## Risks

- **Stale local-package copies.** `~/.eco/<ver>/packages/eco/{kernel,system,experimental}` are copies
  taken once; after the rename, remove them (and the `*artifacts.dat` files) before the first gate.
- **Stale JVM test outputs.** The JVM E2E runner keeps compiled `.mlir` and lowered jars under
  `build/test-jvm/`; the jars are re-lowered when `eco-jvmc` changes (its key holds `eco-jvmc`'s path and
  mtime), but run the step-5 gates from a wiped `build/test-jvm/jars/` anyway, since an old jar would
  reference the old packages.
- **Port hosts named by class.** `Ports.java` loads a host class by name; test and user hosts that
  implement a moved interface (`eco.kernel.platform.PortHost` -> `eco.runtime.platform.PortHost`) must be
  recompiled; `test/jvm/hosts/TestHosts.java` and `test/scripts/jvm-e2e/hosts.js` change in step 5.
- **CMake globs at configure time:** a moved Java file is seen only after a reconfigure
  (`CONFIGURE_DEPENDS` covers the build; a fresh tree is used for each step's check anyway).
- **Install layout change** (`share/eco/kernel/eco-kernel-cpp` -> `.../eco-kernel`): a released `eco`
  must find its bundled packages under the new name; step 1 checks an installed tree.
- **Windows/macOS** builds are low priority (they build no JVM backend today); the presets keep their
  current options.

## Implementation notes (2026-12-16)

- Steps 1-9 are in the tree, one commit message per step in `commit.txt`.
- Step 5: four helpers called across the new package lines became `public` (`ValueHash.slotHash`,
  `ValueHash.seqDictEntryNodes`, `FNV.seqDictEqual`, `Hashed.ofBoxed`); they are the only difference in
  the `javap` identity check (runtime jar, and 153 corpus programs lowered by the old and new `eco-jvmc`,
  11,537 classes). The table-against-jar check is `test/scripts/jvm-check-kernel-table.py`: the module
  rows against each library's `import Eco.Kernel.<M>` lines (not its JS files: `Liveness.js` is imported
  by no Elm module), the two script copies (`jvm-check-kernel-abi.sh`, `jvm-e2e/report.js`) and the jar.
  The census TSVs hold no `Eco_Kernel_` symbol, so the ABI check was also run on a census of the JVM
  corpus's 158 `Eco_Kernel_` declarations: all resolve.
- Step 7: `check-jvm` also runs the two kernel checks; `full-jvm`'s "rebuild the front end" deletes
  `guida.js` (Stage 1 rebuilds, the native outputs of a dual tree are kept). `jvm-compile-corpus.sh`
  verifies with `eco-jvmc --emit=eco-mlir` when there is no `ecoc` (a `jvm` preset tree): same dialect,
  byte-identical text, so the JVM E2E targets run there too.
- Found on the way: the JVM E2E self-test expected the box allow-list under `design_docs/jvm-backend/`
  (fixed); a cold `build/test-jvm/eco-home` (after the step-1 cache wipe) can fail the first parallel
  compiles of a run while it seeds packages (two compile-fails, both passing when rerun alone).
