---
status: not-started
updated: 2026-12-15
---

# JVM source layout, kernel folder names, independent builds and one JDK

The JVM backend landed (rebased onto master on 2026-12-15) with its Java code in one top-level folder,
`jvm/`, while the native backend keeps its kernels in `elm-kernel-cpp/`, `eco-kernel-cpp/`,
`system-kernel-cpp/` and `experimental-kernel-cpp/` and its runtime in `runtime/`. This plan:

1. renames the kernel folders to drop `-cpp` (they hold C++, JavaScript and Elm, and will hold Java);
2. moves the JVM's Java runtime under `runtime/` and each Java kernel into the kernel folder of the
   package it implements, so that every kernel's native, JS and JVM implementations sit together;
3. restructures the CMake build so that the native and the JVM backends can each be configured and
   built without the other;
4. defines the build and gate targets of each backend;
5. reduces the project to one JDK (the pinned Temurin 27), used by the JVM backend and the TLA+ tools.

Nothing here changes generated code, a Java package name, a class name, a kernel symbol or an output
path inside `build/`. Every step is a move or a build change and is checked by identity where it can be
(same `eco-runtime.jar` entries, same MLIR, same jars), and by the gates otherwise.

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

## Decisions to confirm

- **D1. Kernel folder names:** `elm-kernel/`, `eco-kernel/`, `system-kernel/` and, for consistency,
  `experimental-kernel/` (the user named the first three; the fourth has the same mix of Elm, JS and
  C++). *Recommended: all four.*
- **D2. Plans and history:** rewrite every reference in code, build files, scripts, CI, docs,
  `design_docs/` and plans whose status is not `done`/`superseded`/`abandoned`; leave finished plans as
  written (they record what was true then). *Recommended.*
- **D3. Java package names stay** (`eco.runtime.*`, `eco.kernel.elm.*`, `eco.kernel.eco.*`,
  `eco.kernel.platform.*`, `eco.kernel.io.*`), even where a file moves to a folder whose name suggests
  another package (for example `eco.kernel.platform` under `runtime/`). Renaming packages changes
  `JvmSymbols.cpp`, the twin table and every generated jar; it can be a follow-up. *Recommended.*
- **D4. The native `eco` keeps `.jar` output** when both backends are configured (it force-links the JVM
  driver), and the `release` preset turns the JVM backend off until a release ships it. *Recommended;
  the alternative is a separate `eco` without the JVM driver, at the cost of a second link line.*
- **D5. One JDK, Temurin 27** (the `deps/versions.env` pin) for the JVM backend and the TLA+ tools: the
  TLA+ check below (TLC quick tier and every Apalache row on 27) holds.

## Target layout

| from | to | why there |
|---|---|---|
| `jvm/runtime/src/eco/runtime/**` | `runtime/jvm/src/eco/runtime/**` | the runtime; `runtime/src/` stays the native C++ runtime |
| `jvm/runtime/tools/gen_shapes.py` | `runtime/jvm/tools/` | |
| `jvm/kernel/src/eco/kernel/platform/**` | `runtime/jvm/src/eco/kernel/platform/**` | natively the scheduler, ports, timers and managers' machinery are `runtime/src/platform/` |
| `jvm/kernel/src/eco/kernel/eco/{ValueHash,HashOps}.java` | `runtime/jvm/src/eco/kernel/eco/` | generated code calls them; natively `runtime/src/allocator/ValueHash.cpp` |
| `jvm/kernel/tools/KernelTwins.java` | `runtime/jvm/tools/` | builds the twin table of the whole jar |
| `jvm/kernel/src/eco/kernel/elm/**` | `elm-kernel/jvm/src/eco/kernel/elm/**` | elm/* kernels (`elm-kernel-cpp/src/{core,bytes,json,regex,time,http,...}`) |
| `jvm/kernel/tools/{gen_case_tables.py,gen_regex_tables.py,regex_tables_dump.cpp}` | `elm-kernel/jvm/tools/` | they generate elm/core and elm/regex data |
| `jvm/kernel/src/eco/kernel/eco/{Crash,GC,Hash,MVar,NativeDriver}.java` | `eco-kernel/jvm/src/eco/kernel/eco/` | declared by eco/kernel (`Eco.Kernel.*` in `eco-kernel-cpp/src`) |
| `jvm/kernel/src/eco/kernel/eco/{Bitmap,ChildProcess,Dom,FileSystem,FNV,HttpServer,HttpStream,SeqDictTrie,Socket,Stream,System,Terminal,Tls,WebSocket}.java` | `system-kernel/jvm/src/eco/kernel/eco/` | declared by eco/system |
| `jvm/kernel/src/eco/kernel/eco/{Hashed,Managers}.java` | `system-kernel/jvm/src/eco/kernel/eco/` | eco/system's `Hash.Hashed`; its effect managers (natively `system-kernel-cpp/src/eco-system/*Manager.cpp`) |
| `jvm/kernel/src/eco/kernel/io/**` | `system-kernel/jvm/src/eco/kernel/io/**` | natively `system-kernel-cpp/src/eco-system/Core` and the service folders |
| `jvm/kernel/src/eco/kernel/eco/{Dynamic,JsonAuto}.java`, `eco/dynamic/**` | `experimental-kernel/jvm/src/eco/kernel/eco/**` | eco/experimental |
| `jvm/test/**` | `test/jvm/selftest/**` (`hosts/` -> `test/jvm/hosts/`) | beside `test/jvm/{lowering,dialect,classfile}`, as native kernel tests sit in `test/` |
| `jvm/tools/boxcensus/` | `test/jvm/tools/boxcensus/` | a test agent |
| `jvm/bootstrap/CMakeLists.txt` | `compiler/cmake/JvmBootstrap.cmake` | beside the native `bootstrap` target in `compiler/CMakeLists.txt` |
| `jvm/CMakeLists.txt` | `cmake/EcoJvm.cmake` + `runtime/jvm/CMakeLists.txt` + `test/jvm/CMakeLists.txt` | see Build |
| `jvm/README.md`, `jvm/kernel/README.md` | `runtime/jvm/README.md`, `docs/jvm-backend.md` | |
| `runtime/src/codegen/jvm/**` (C++) | stays | JVM code generation, the sibling of the native code generation in `runtime/src/codegen/` |
| eco dialect: `runtime/src/codegen/{Ops.td,Eco*Ops.td,EcoDialect.*,EcoOps.*}` | `runtime/src/codegen/dialect/` (own `CMakeLists.txt`) | shared by both backends; lets a JVM-only build configure the dialect without the native passes |

`jvm/` is then gone. Each kernel folder has the same shape: `elm.json` + `src/` (Elm, JS, C++), and
`jvm/src/` (Java source root, package folders inside) + `jvm/tools/` where needed. Java sources stay out
of `src/` so that the Elm package source directory (which is copied into `~/.eco` as a local package)
does not carry them.

**Unmapped today:** every `eco.kernel.eco` class was assigned by the package whose Elm or JS declares its
`Eco.Kernel.<Name>` module (checked 2026-12-15); the four without one (`Hashed`, `HashOps`, `ValueHash`,
`Managers`) are assigned in the table by their native counterpart.

## Build

**Options.**
- `ECO_NATIVE_BACKEND` (new, default ON): the native runtime, native kernels' C++ libraries, the
  native passes and drivers, `eco`, `eco-quick`, `ecoc`, the native gates.
- `ECO_JVM_BACKEND` (exists, default ON on Linux): the JDK, the Java jar, the C++ JVM lowering,
  `eco-jvmc`, the JVM gates.
- Both need the eco dialect (MLIR install) and, for a front end, Stage 1 (`node` + stock `elm`), which
  stays unconditional unless `ECO_FRONTEND_ONLY`.
- Presets: `build` (both, as today), new `jvm` (native OFF, JVM ON), new `native` (JVM OFF);
  `release` gets `ECO_JVM_BACKEND=OFF` (D4).

**CMake is the right tool for the Java side too.** The jar is a handful of custom commands (`javac` with
an `@argfile`, `jar`, the twin-table step) over the pinned JDK, with no third-party library; Gradle or
Maven would add a second build system, a network dependency and a second idea of "up to date" for
targets that C++ targets and gates depend on (`eco` links a driver that embeds the jar's path; the E2E
targets need the jar, `eco-jvmc` and Stage 1 together). Keep the existing approach and only make it
span the new folders:

- `cmake/EcoJvm.cmake`: `eco_jvm_add_sources(<root>)` appends a Java source root to a global property
  (`ECO_JVM_SOURCE_ROOTS`); the `_eco_jvm_argfile` helper and the `javac` flags move here.
- Each kernel folder's `CMakeLists.txt` calls `eco_jvm_add_sources(${CMAKE_CURRENT_SOURCE_DIR}/jvm/src)`
  under `ECO_JVM_BACKEND`, and keeps its C++ libraries under `ECO_NATIVE_BACKEND`.
- `runtime/jvm/CMakeLists.txt`, added after the kernel folders, adds its own root, globs every root
  (`CONFIGURE_DEPENDS`, sorted) and defines `jvm-runtime`/`jvm-kernel-twins` exactly as
  `jvm/CMakeLists.txt` does today; the jar stays `build/jvm/eco-runtime.jar` (`ECO_JVM_RUNTIME_JAR`).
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
| `eco` | native | the unified native compiler (with `.jar` output when the JVM backend is configured, D4) |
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

**Evidence (2026-12-15):** see "TLA+ on Java 27" below. If Apalache 0.62.2 could not run on 27, the
fallback is to keep one JDK *pin* per purpose but install only the newer one and leave Apalache's deep
rows on a documented `APALACHE_JAVA`; the plan would say so rather than pin two JDKs silently.

## Steps

Each step builds, passes its checks and is committed on its own (message in `commit.txt`, GITSTYLE.md).

1. **Kernel folder rename** (D1, D2). `git mv` the four folders; a script rewrites the paths in every
   file of D2's set (CMake, scripts, CI path filters, `Builder.Stuff`'s bundled-package probe and the
   install rules, `benchmarks/lss-loop-snap.sh`, docs). Check: configure from scratch, `full`,
   `elm-tests`, `bootstrap`, the JS E2E runner; an installed tree (`--target package`) still finds its
   bundled packages; `grep -r -- '-kernel-cpp'` finds only finished plans.
2. **Eco dialect into `runtime/src/codegen/dialect/`.** Move the `.td` files and `EcoDialect`/`EcoOps`
   sources, give them their own `CMakeLists.txt`; no content change. Check: `ecoc` and `eco-jvmc` build;
   MLIR of a fixed program byte-identical.
3. **`ECO_NATIVE_BACKEND` and the presets.** Gate the native parts; add `jvm` and `native` presets and
   `release`'s `ECO_JVM_BACKEND=OFF`. Check: fresh `--preset jvm` configure and `eco-jvm` build compile no
   `runtime/src/allocator` or kernel C++; fresh `--preset native` builds `eco` without `EcoJvmDriverStatic`
   and `eco make --output=x.jar` reports that the JVM backend is not built; `--preset build` unchanged.
4. **Java moves** (D3). `git mv` per the layout table; `cmake/EcoJvm.cmake`, the kernel folders'
   `eco_jvm_add_sources`, `runtime/jvm/CMakeLists.txt`. Check: `eco-runtime.jar` has the same entries with
   the same bytes as before the move (compare sorted `unzip -Z1` lists and each entry's SHA-256; the jar
   already fixes entry dates), `kernel-twins.tsv` identical, `jvm-selftest`.
5. **Tests, tools and bootstrap moves.** `jvm/test` -> `test/jvm/selftest`, hosts, box census, the
   bootstrap targets; delete `jvm/`. Check: `check-jvm`, `jvm-e2e-full`, `jvm-box-census`.
6. **Targets.** `eco-jvm`, `eco-jar`, `check-jvm`, `full-jvm`, `bootstrap-jvm`; docs. Check: each target
   from a fresh `jvm` preset tree; `full-jvm` green.
7. **One JDK.** Dockerfile as above; rebuild the dev image. Check in the new image: `java -version` is
   27; `tla-check` (quick tier) and `tla-check-deep` (deep tier, TLC and Apalache) green; `jvm-jdk`
   resolves `ECO_JDK_HOME` without a download.
8. **Rewrite remaining references.** `design_docs/jvm-backend/*`, `design_docs/theory/*`,
   `invariants.csv` rows that cite `jvm/...` paths, comments in `runtime/src/codegen/jvm/*.cpp` (262 files
   cite `jvm/runtime/...` or `jvm/kernel/...`). Check: `grep -rE 'jvm/(runtime|kernel|test|tools|bootstrap)/'`
   finds only finished plans; TLA canary unaffected (no allocator file changes).

Final gates (on the user's go): `full`, `bootstrap`, `full-jvm`, `bootstrap-jvm`, `tla-check`.

## TLA+ on Java 27

Run on 2026-12-15 in the current dev image with the pinned JDK (`build/toolchain/jdk`, Temurin
27.0.1.1+4) first on `PATH`, against TLC 1.8.0 and Apalache 0.62.2:

- quick tier (`run_models.py --tier quick --jobs 4 --workers 2 --java-opts=-Xmx2g`, 297 TLC rows,
  every module parsed by SANY and every PlusCal translation checked fresh): **297/297 as expected**, 528 s.
- Apalache (`run_models.py --tier deep --tool apalache --jobs 3 --java-opts=-Xmx3g`, every Apalache row
  the project has): **18/18 as expected** (17 `pass`, `neg5_P1Write` `violates:LemmaCoreStep` as
  registered), 2,639 s; no JVM warning in the logs (the launcher's `--sun-misc-unsafe-memory-access=allow`
  covers Java 24+).

So the TLA+ tools need nothing but `java` 27 on `PATH`, and D5 holds. The deep tier's 61 TLC rows were not
run here (TLC passed every quick row on 27); step 7 runs `tla-check-deep` in the rebuilt image.

## Risks

- **Stale local-package copies.** `~/.eco/<ver>/packages/eco/{kernel,system,experimental}` are copies
  taken once; after the rename, remove them (and the `*artifacts.dat` files) before the first gate.
- **CMake globs at configure time:** a moved Java file is seen only after a reconfigure
  (`CONFIGURE_DEPENDS` covers the build; a fresh tree is used for each step's check anyway).
- **Install layout change** (`share/eco/kernel/eco-kernel-cpp` -> `.../eco-kernel`): a released `eco`
  must find its bundled packages under the new name; step 1 checks an installed tree.
- **Windows/macOS** builds are low priority (they build no JVM backend today); the presets keep their
  current options.
