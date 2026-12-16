# Build Targets

Every target below is invoked as `cmake --build build --target <name>`. For a
live listing, run `cmake --build build --target help`.

This reference was verified against the project's `CMakeLists.txt` files.

## Convenience targets

`check`, `run-tests`, `stress`, `full` and the bootstrap are the native backend's
(`ECO_NATIVE_BACKEND`, default ON); the JVM backend's counterparts are under "JVM
backend targets".

| Target | Purpose |
|---|---|
| `rebuild` | `ninja clean` + full rebuild |
| `check` | Build everything + run E2E tests (set `TEST_FILTER=` to filter) |
| `run-tests` | Run E2E tests without rebuilding |
| `stress` | Build + run the stress-elm suite |
| `full` | `clean` + rebuild + run E2E tests |
| `run-aot-e2e` | Build + run the AOT E2E suite (compile Elm → MLIR → native ELF → run) |
| `run-mlir-equivalence` | Build mlir-equivalence + run Stage 2 vs Stage 6 MLIR diff |
| `mlir-timing-report` | Emit an MLIR compile-timing report |
| `elm-tests` | Run the Elm-side compiler tests (front, middle and MLIR-generation stages) via `elm-test-rs` |
| `run-js-e2e` | Run the eco-system E2E suite on the JS target (Stage 1 `guida.js` + node; not on Windows) |
| `run-compiler-io-tests` | Run the compiler's IO wrapper tests (`test/scripts/compiler-io.test.js`, Stage 1 + node; not on Windows; `full` runs it) |
| `eco-system-elm-tests` | Run the pure-Elm `eco/system` tests (`system-kernel/tests`) via `elm-test-rs` |
| `eco-system-docs` | Build `system-kernel/docs.json` with stock elm (in ALL) |
| `eco-system-examples` | Compile (not run) the example programs and benchmarks against `eco/system` |
| `eco-glibc-runtime-tree` | Stage the glibc output-runtime archive tree for the bundle (only with `ECO_GLIBC_OUTPUT_RUNTIME`) |

## Verification targets

| Target | Purpose |
|---|---|
| `kernel-license-check` | Check the LSS_022 kernel license manifest (in ALL) |
| `tla-canary` | TLA+ model canary, rule in `test/tla/README.md` "The canary" (in ALL; warn mode unless `ECO_TLA_CANARY_STRICT=ON`) |
| `tla-check` / `tla-check-deep` | TLA+ models of the threaded GC, quick / deep tier (`test/tla/models.txt`; needs Java + tla2tools.jar) |
| `tla-trace` | TLA+ trace validation (`test/tla/traces.txt`) |
| `genmc-check` | Weak-memory drivers under GenMC (`test/genmc/`; needs the GenMC image) |
| `register-guards` / `register-guards-stress` | Code guards for the GC concurrency register |

## JVM backend targets

Defined when `ECO_JVM_BACKEND` is on (the default on Linux); none is in ALL. See
[jvm-backend.md](jvm-backend.md). A tree configured with `--preset jvm` (build
directory `build-jvm`, `ECO_NATIVE_BACKEND=OFF`) has only these and the front
end; `--preset native` (`build-native`) has none of them.

| Target | Purpose |
|---|---|
| `eco-jvm` | Everything a jar build needs from the JavaScript-hosted front end: `guida`, `eco-jvmc`, `jvm-runtime` |
| `check-jvm` | The fast JVM tests: the kernel binding table and ABI checks, `jvm-classfile-test`, `jvm-dialect-test`, `jvm-lowering-test`, `jvm-selftest`, `jvm-fixtures` |
| `full-jvm` | Rebuild Stage 1, then `check-jvm`, `jvm-e2e-full`, `jvm-e2e-stress`, `run-jar-output-tests` |
| `bootstrap-jvm` | Alias of `jvm-bootstrap`: the compiler's self-build on the JVM |
| `jvm-jdk` | Fetch the pinned JDK 27 (`deps/versions.env` `JDK_*`) into `build/toolchain/jdk/`, or use `ECO_JDK_HOME` |
| `jvm-runtime` | Build `build/jvm/eco-runtime.jar` (Java runtime and every kernel; stored, uncompressed; the kernel twin table inside as `META-INF/eco/kernel-twins.tsv`) |
| `jvm-kernel-twins` | Alias of `jvm-runtime` that also leaves the twin table in `build/jvm/kernel-twins.tsv` |
| `jvm-box-census` | The JVM box census agent, `build/jvm/eco-box-census.jar` (`test/jvm/tools/boxcensus/README.md`) |
| `jvm-selftest` | Compile and run the Java self-tests in `test/jvm/selftest/` |
| `eco-jvmc` | The eco-dialect to JVM lowering tool (eco → `jvm` dialect → class files; `--emit=jar\|classes\|jvm-mlir\|jvm-stack-mlir`, `--kernel-twins`) |
| `jvm-classfile-test` | C++ class-file and jar writer tests, run against the JDK |
| `jvm-lowering-test` | Lower and run the fixtures in `test/jvm/lowering/` |
| `jvm-dialect-tool` | The `jvm` dialect's test driver (parse, verify, print, `--peephole`, `--stackify`, emit) |
| `jvm-dialect-test` | Run the `jvm` dialect fixtures in `test/jvm/dialect/` (verifier, emitter, `jvm-stackify`, `jvm-peephole`, the conversion's SSA form) |
| `jvm-e2e` | JVM E2E gate G1 of `test/jvm/manifest.tsv`, 961 tests (`TEST_FILTER=` to filter; not on Windows) |
| `jvm-e2e-full` | JVM E2E tier `e2e`, 1,919 tests (`TEST_FILTER=`; not on Windows) |
| `jvm-e2e-stress` | JVM E2E tier `stress`, `stress-elm` with `-n 10 -m 50`, seed 1 |
| `jvm-e2e-compile` | Compile tiers `e2e` and `stress` for the JVM, only what is stale |
| `jvm-e2e-forbid` | Tiers `e2e` and `stress` under the box census in forbid mode: a box outside `test/jvm/box-allowlist.md` fails its test |
| `jvm-fixtures` | The `run` rows of `test/jvm/fixtures-manifest.tsv` (`.mlir` fixtures on the JVM) |
| `run-jar-output-tests` | `eco make --output=x.jar` tests with the JavaScript-hosted compiler (`test/scripts/jar-output.test.js`) |
| `run-eco-jar-output-tests` / `run-eco-quick-jar-output-tests` | The same with the native `eco` / `eco-quick` (`test/scripts/check-eco-jar-output.sh`) |
| `eco-compiler-jvm-mlir` | JVM bootstrap J1a: the JS-hosted compiler compiles the compiler under the JVM profile (M1) |
| `eco-jar` | JVM bootstrap J1b: `eco-jvmc` lowers M1 to the compiler's jar, `build/compiler/build-jvm/bin/eco-compiler.jar` |
| `jvm-bootstrap-smoke` | The jar and the JS-hosted compiler compile `test/jvm/bootstrap-smoke.tsv`; outputs must be byte-identical |
| `eco-compiler-jvm-stage2` | JVM bootstrap J2: the jar compiles the compiler (M2) and it is lowered again |
| `jvm-bootstrap` | M1 == M2 and the jars are identical (`bootstrap-jvm` is its alias) |

`full` runs `run-jar-output-tests` and `jvm-e2e-full` only when configured
with `-DECO_FULL_JVM=ON` (default OFF).

## Bootstrap chain

The 9-stage self-compilation pipeline. See [bootstrap.md](bootstrap.md) for the
full description of each stage and its gates.

| Target | Stage | Output |
|---|---|---|
| `guida` | 1 | `build/compiler/build-xhr/bin/guida.js` |
| `eco-boot` | 2 | `build/compiler/build-kernel/bin/eco-boot.js` |
| `eco-boot-2` | 3 | `build/compiler/build-kernel/bin/eco-boot-2.js` |
| `eco-boot-3` | 4a | `build/compiler/build-kernel/bin/eco-boot-3.js` |
| `eco-boot-verify` | 4b | JS fixed-point check stamp |
| `eco-compiler-mlir` | 5 | `build/compiler/build-kernel/bin/eco-compiler.mlir` |
| `eco-compiler` | 6 | Native ELF compiler |
| `eco-compiler-boot` | 7 | Native self-compiled compiler |
| `eco` | 9 | Unified single-binary compiler — `build/compiler/build-kernel/bin/eco` |
| `eco-bootstrap` | 9 | Alias of `eco`; gates on the entire bootstrap chain |
| `eco-verify` | 9b | `eco` self-compile sanity-check (produces `eco-2`) |
| `bootstrap` | aggregate | Full chain through the Stage 8 + 9b fixed-point checks |

`eco` and `eco-quick` are `add_executable` targets; the rest of the chain are
custom targets. `eco-2` is the output of `eco-verify`, not a target itself.

### Dev iteration: `eco-quick`

`eco-quick` is the fast-iteration sibling of the Stage 9 unified `eco` binary.
The two share an identical link line (kernel libraries, runtime,
`EcoNativeDriverStatic`, `-fuse-ld=bfd`), but `eco-quick`'s MLIR-lowering
custom-command depends only on `eco-compiler.mlir` and `eco-boot-native`,
deliberately dropping the gate on the full bootstrap chain that the production
`eco` target enforces.

`eco-compiler.mlir` is a Stage-5 product of Elm sources only and is invariant
under C++/kernel edits, so once a prior `--target bootstrap` has populated it,
`--target eco-quick` rebuilds only the changed kernel/runtime libraries and
relinks the unified binary — no Stage 6–8 self-compile cycles. Use `--target
eco` for the production binary that enforces the full bootstrap; use `--target
eco-quick` while iterating on code under `runtime/` or `*-kernel/`.

| Target | Purpose | Output |
|---|---|---|
| `eco-quick` | Re-link the unified `eco` against current C++ libs; skips the bootstrap gate. Requires a prior successful `--target bootstrap`. | `build/compiler/build-kernel/bin/eco-quick` |

## Test executables

| Target | Purpose |
|---|---|
| `test` | Main test binary (`build/test/test`) — unit + E2E + allocator |
| `stress-test` | Stress-elm runner (`build/test/stress-test`) |
| `mlir-equivalence` | MLIR-diff binary (`build/test/mlir-equivalence`) |
| `aot-e2e-runner` | AOT E2E runner used by `run-aot-e2e` |

## Runtime executables

| Target | Purpose |
|---|---|
| `eco-boot-native` | Native MLIR-lowering tool used by Stages 6–9 |
| `ecoc` | Standalone Eco compiler driver |
| `ecogen` | Code-generation driver |

## Runtime libraries

| Target | Purpose |
|---|---|
| `EcoRunner` | JIT runner library |
| `EcoPasses` | MLIR passes |
| `EcoDialect` | Eco MLIR dialect |
| `BFDialect` | Bytes-fusion MLIR dialect |
| `EcoEntryStatic` | Entry-point glue |
| `EcoRuntimeStatic` | Runtime archive |
| `EcoNativeDriverStatic` | In-process MLIR → ELF lowering bridge (linked only into the unified `eco`) |

## Elm kernel libraries

| Target | Purpose |
|---|---|
| `ElmKernel_Basics` | `Basics` kernel |
| `ElmKernel_Bitwise` | `Bitwise` kernel |
| `ElmKernel_Browser` | `Browser` kernel |
| `ElmKernel_Bytes` | `Bytes` kernel |
| `ElmKernel_Char` | `Char` kernel |
| `ElmKernel_Debug` | `Debug` kernel |
| `ElmKernel_EffectRegistry` | Effect manager registry |
| `ElmKernel_File` | `File` kernel |
| `ElmKernel_Http` | `Http` kernel |
| `ElmKernel_JsArray` | `JsArray` kernel |
| `ElmKernel_Json` | `Json` kernel |
| `ElmKernel_List` | `List` kernel |
| `ElmKernel_Parser` | `Parser` kernel |
| `ElmKernel_Platform` | `Platform` kernel |
| `ElmKernel_Process` | `Process` kernel |
| `ElmKernel_Regex` | `Regex` kernel |
| `ElmKernel_Scheduler` | `Scheduler` kernel |
| `ElmKernel_String` | `String` kernel |
| `ElmKernel_Time` | `Time` kernel |
| `ElmKernel_Url` | `Url` kernel |
| `ElmKernel_Utils` | `Utils` kernel |
| `ElmKernel_VirtualDom` | `VirtualDom` kernel |

(`ElmKernel` is an `INTERFACE` umbrella aggregating the above.)

## Eco kernel libraries

| Target | Purpose |
|---|---|
| `EcoKernel_Crash` | `Eco.Crash` (Stage 2+ replacement for `Debug.todo`) |
| `EcoKernel_GC` | Explicit collections (HEAP_076) |
| `EcoKernel_Hash` | Allocation-free native string hashing |
| `EcoKernel_MVar` | `Eco.MVar` synchronization, and the eco/kernel GC root hooks |
| `EcoKernel_NativeDriver` | In-process MLIR → ELF lowering intrinsic for the unified `eco` |

(`EcoKernel` is an `INTERFACE` umbrella aggregating the above.) The compiler's file, console,
environment, exit and HTTP IO is eco/system's (`EcoSystem_*` below); the eco/kernel modules that
did it were removed (plans/compiler-io-on-eco-system.md).

## Eco system libraries

The kernels of the public `eco/system` package (`system-kernel/`), one
static library per module, named `EcoSystem_<Module>`. The module list is
`ECO_SYSTEM_MODS` in `runtime/src/codegen/CMakeLists.txt`.

| Target | Purpose |
|---|---|
| `EcoSystem_Core` | Services shared by every module |
| `EcoSystem_System` | `System` programs and their effect manager |
| `EcoSystem_Stream` | Streams |
| `EcoSystem_FileSystem` | Files and directories |
| `EcoSystem_ChildProcess` | Child processes |
| `EcoSystem_Terminal` | Terminal |
| `EcoSystem_HttpServer` | HTTP server |
| `EcoSystem_HttpStream` | Streaming HTTP bodies |
| `EcoSystem_Socket` | Sockets |
| `EcoSystem_Tls` | TLS |
| `EcoSystem_WebSocket` | WebSockets |
| `EcoSystem_Dom` | `Http.Dom` kernels (VirtualDom side door) |

(`EcoSystem` is an `INTERFACE` umbrella aggregating the above.)

## Tablegen / generated headers

| Target | Purpose |
|---|---|
| `EcoOpsIncGen` | Generate Eco dialect Op `.inc` files |
| `BFOpsIncGen` | Generate BF dialect Op `.inc` files |

> LLVM/MLIR pull in additional transitive tablegen targets (`acc_gen`,
> `omp_gen`, `target_parser_gen`, `vt_gen`, …) during configuration. These are
> not declared by this project and are not intended to be built directly.

## CMake built-ins

| Target | Purpose |
|---|---|
| `clean` | Remove ninja-tracked outputs |
| `help` | List all available targets |
| `install` | Install built artifacts |
| `edit_cache` | Open CMake cache for editing |
| `rebuild_cache` | Reconfigure CMake cache |
| `list_install_components` | List installable components |
