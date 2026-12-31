# JVM backend

Eco compiles an Elm program to a runnable jar. The compiler writes eco-dialect MLIR under a JVM
configuration profile. A C++ lowering, `eco-jvmc`, turns that MLIR into class files through an
MLIR dialect of JVM instructions. The program then runs on the JDK with Eco's Java runtime and Java
ports of every kernel. The compiler itself also builds and runs on the JVM, and reaches a
byte-identical fixed point there.

This file is the overview and index of the JVM design notes. Related documents:

- The user guide, [docs/jvm-backend.md](../../docs/jvm-backend.md), covers usage: building,
  running by hand, the runner's options, skips and differences from native.
- [design_docs/theory/backend/jvm-backend.md](../theory/backend/jvm-backend.md) holds the theory
  and the table of documented differences.
- The `JVM_*` rows of [design_docs/invariants.csv](../invariants.csv) are the rules.

## 1. What the JVM backend is

### 1.1 The pipeline

```
Elm source
  │  front end: the same compiler (node-hosted Stage 1 guida.js, native `eco`,
  │  or the compiler's own jar), configuration forced to the JVM profile (§2)
  ▼
eco-dialect MLIR bytecode
  │  eco-jvmc / EcoJvmDriverStatic (runtime/src/codegen/jvm/)
  │    convert-eco-to-jvm ─► jvm dialect, SSA form
  │    per class: jvm-peephole ─► jvm-stackify ─► verify ─► emit
  ▼
class files ─JarWriter─► program jar (eco/program/…) + bundled eco-runtime.jar
  ▼
java -jar app.jar        (Java 27 or later; Main-Class eco.program.Main)
```

The backend shares the eco dialect, its verifiers and MLIR's bytecode reader with the native
backend. It has no second intermediate language (D1). The compiler decides what the program is,
and the backend transcribes it. An op the backend does not implement is an error. The error names
the op and the profile switch that removes it, and the op is never skipped (JVM_CGEN_003).

**Front end.** The front end is the native one, with no JVM-specific variant. Three hosts run it:

- the JavaScript-hosted Stage 1 (`guida.js`), which the test corpus and the self-build's first
  stage use;
- the native `eco`;
- the compiler's own jar (§4).

MLIR output is a function of the source and the configuration only, never of the host; the
self-build checks this (JVM_BOOT_001).

**Hand-off format.** The hand-off is MLIR bytecode. Text (`--text-mlir`) is lossy: it drops
locations and does not round-trip every Float. The module carries:

- region-only control flow;
- kernel declarations (`is_kernel`), whose signatures fix the calling convention;
- CAF memo slots;
- one serialised type table for the typed debug printer.

The op set, the kernel binding table and the type-table format are in [lowering.md](lowering.md).

### 1.2 `eco-jvmc`, the `jvm` dialect and the class-file writer

`eco-jvmc` is a thin `main` over `EcoJvmDriverStatic`. It parses and verifies an eco module, then
converts it to `jvm.class` ops in SSA form. The conversion streams each finished class to a thread
pool, which runs four steps (JVM_DIALECT_001):

1. `jvm-peephole`: kernel twins, unbox-of-box pairs, redundant casts, dead pure ops.
2. `jvm-stackify`: SSA form to stack form (operand-stack scheduling, rematerialisation, locals).
3. Verification of the stack form.
4. The emitter: one `CodeBuilder` call per op.

`JarWriter` writes a STORED jar with sorted entries and fixed timestamps, so the output does not
depend on the thread count (JVM_CGEN_007).

Like `ecogen`, the library links only the eco dialect and MLIR's IR and parser libraries; it does
not link the LLVM lowering. It runs none of the native eco-to-eco passes. Its JVM-specific rewrites
live inside the conversion: uncons fusion, tuple scrutinee forwarding and list-template outlining.
`EcoJvmClassFile` is plain C++20 and writes class-file major version 71 (Java SE 27).

Details are in the other design files: [lowering.md](lowering.md),
[values-and-shapes.md](values-and-shapes.md) and [closures-and-calls.md](closures-and-calls.md).

### 1.3 The Java runtime and kernels

The Java side is plain Java 27, built by the pinned JDK's `javac` from CMake. It uses no build tool
and no third-party library (D10). It makes no native calls (no FFM, no JNI, no restricted
methods), so a jar needs no launch grant (JVM_IO_003, JVM_IO_004).

The code lives in two trees:

- `runtime/jvm/src/eco/runtime/`: values, shapes, closures, arrays, strings, equality, hashing,
  the printer and `EcoMain`; `platform/` (`eco.runtime.platform`): event loop, managers and ports.
- each kernel folder's `jvm/src/eco/kernel/`, one package per library:
  - `elm-kernel`: `elm/`, the elm/* packages;
  - `eco-kernel`: `eco/`, eco/kernel;
  - `system-kernel`: `system/`, eco/system, and `system/io/`: service threads behind files,
    processes, sockets, TLS, HTTP and WebSocket;
  - `experimental-kernel`: `experimental/`, eco/experimental.

Each kernel is a port of its C++ file. It is not a port of the JavaScript original, and not a
wrapper around the nearest JDK call (E6). Both trees build into one stored
`build/jvm/eco-runtime.jar`, which also carries the kernel twin table in
`META-INF/eco/kernel-twins.tsv`. See [kernels-and-platform.md](kernels-and-platform.md).

### 1.4 `eco make --output=x.jar`

An output name ending in `.jar` selects the `Jar` output of `Terminal.Make` (JVM_DRIVER_001). The
extension chooses the output kind, as it does for every other kind. There is no `--target` flag.

Steps:

1. The build writes the MLIR to `<build dir>/build/eco-<target file name>-<pid>.mlir`.
2. It passes that file to `Eco.NativeDriver.lowerToJar`. There is no pre-link collection.
3. The MLIR file is deleted, on success and on failure. On failure the build prints a
   `JVM LOWERING ERROR` report with `eco-jvmc`'s messages.

`lowerToJar` has one implementation per host:

| Host | How it lowers |
|---|---|
| native `eco` | In process. `EcoJvmDriverStatic` is linked whole-archive into `eco` and `eco-quick`, and its strong `eco_jvm_lower_to_jar` (`EcoJvmNativeAPI.cpp`) replaces the weak stub in `eco_native_stub.cpp`. Without the backend, `eco` reports that JVM output is unavailable. |
| node (`guida.js`) | Runs `eco-jvmc` as a subprocess, found through `ECO_JVMC`, else the build tree, else `PATH`. |
| the compiler on the JVM | Runs `eco-jvmc` through `ProcessBuilder` (E9). This host has no native outputs. |

A jar build always uses optimized settings (`Config.default`) forced to the profile (§2.3),
whether or not `--optimize` is given. Its default build dir is `jvm`. The forced settings give the
build its own hash, and each build dir stores a single hash, so a native build and a jar build that
shared one dir would keep invalidating each other's caches. Making a jar needs no JDK.

**The runtime inside the jar (E10).** `eco-jvmc --bundle-runtime` copies every entry of the runtime
jar into the program jar, leaving out the runtime jar's manifest and directory entries. The runtime
jar is built uncompressed (`jar --no-compress`, fixed dates) so that its entries copy verbatim with
their CRCs and the writer needs no inflater. A compressed entry or a name collision is an error.
The program jar's manifest has no `Enable-Native-Access` entry.

Every host finds the runtime jar the same way. It tries, in order:

1. `ECO_JVM_RUNTIME_JAR`;
2. `$ECO_RUNTIME_DIR/jvm/eco-runtime.jar`;
3. `<tool dir>/../lib/eco-runtime/jvm/eco-runtime.jar`;
4. the build tree.

No install or CPack rule ships the runtime jar yet.

## 2. The compiler-configuration profile

### 2.1 Why a profile

The compiler takes its settings from three layers, each changing only what it names:

1. a JSON file (`eco-config.json` or `--config`), which can set every setting;
2. the environment (`ECO_*`), for common settings only;
3. the command line, for the same common settings.

Every setting that affects artifacts adds a token to `Config.hash`.

The default configuration emits ops that only make sense on the native machine:

- tag bits in value words;
- multi-result `$sret` functions;
- SSA aggregates;
- span cursors over native memory.

A JVM reference cannot carry tag bits, and a JVM method returns one value. So the JVM compiles
under a profile of existing switches, not a second dialect (D3). The switches already key the
hash.

### 2.2 What `Compiler.Config.jvmProfile` forces

| Setting | Forced | Why |
|---|---|---|
| `repr.taggedUnions` | off | produces `eco.tag_word`/`untag`/`word_tag` |
| `repr.nullableMaybe`, `repr.nullableUser` | off | produce `eco.is_word`, `eco.constant.spare` |
| `repr.eraseWrappers`, `repr.eraseUnboxed` | off | emit no op of their own; forcing them keeps declared constructors visible to the printer and kernels, and gives one canonical hash |
| `repr.sretCtors`, `sretResults`, `sretFresh`, `sretTailFuncs`, `psplitParams` | off | produce multi-result functions and `eco.to_heap`/`from_heap` |
| `aggPromote` | off | produces SSA aggregates; on the JVM the aggregate is the heap object |
| `kernelGcLeaf` | off | an attribute only; forced for hash stability |
| `spanIntrinsics` | off | produces span sequences in the Array, String and parser intrinsics |
| `bytesFusion.decode` | off | produces decoder span cursors |
| `list.chunks` | on | semantics: only its `eco.list.*` templates give `List.map` eco's callback order (SPAN_014, SPAN_015), which `Debug.log` shows (JVM_LIST_001) |
| `projectionLayouts` | on | names the layout a projection reads, which is the key of the per-layout classes (JVM_CGEN_009) |
| `hashIntrinsic`, `hashedSpine`, `arrayTemplates` | on | hash ops and JsArray callback ops, lowered since phase 5 |
| `stringTemplates` | on | String and parser callback ops without span sequences |
| `valueEqTypes` | on | puts the operand type on `eco.value.eq`, for per-type equality |
| `bytesFusion.enabled` | on | encoder fusion, lowered since phase 6 (JVM_SPAN_001) |

Several "on" rows started as "off" and were flipped as the lowering learned the ops (§6). A flip is
one atomic change (H16, K9). It updates the embedded profile, the file copy, the invariant row and
the corpus tooling's list of flipped keys, and it changes the settings hash.

All other settings stay the user's. These include inlining, monomorphisation, `constThunks`,
`ctorInline`, `cafMemo` (CAFs are lazily initialised static fields), `callPurityAttrs`,
`repr.knownCtorCase`, `valueEq`, `appendSplit`, `stringOrderIntrinsic`, `list.consIntrinsic` and
`stringLengthOp`. Each one either removes no op the JVM lacks, or produces ops the lowering handles
in both forms. `stringLengthOp` is on by default. Its String `eco.span.length` is a plain length
read on the JVM. Turning it off crashed the compiler (CGEN_038), so the profile does not force it.

### 2.3 How it is applied

`Builder.Eco.Config.loadForJar` runs the three layers, then `Config.forJvm`. `forJvm` forces the
profile before `Config.hash` reads the settings (JVM_DRIVER_001, E11). If a config file sets a
forced key to the other value, the build prints a warning and goes on, so a project config tuned
for native output still builds a jar:

```
eco: ignoring repr.taggedUnions=true from … for .jar output (the JVM backend needs false).
```

The environment and the command line set none of the profile's keys.

The profile is a constant in the compiler, not a file found at run time. `test/jvm/eco-jvm-profile.json`
is the same profile as a file. It serves the paths that compile MLIR rather than a jar: the E2E
runner, the corpus scripts and bootstrap stage 1. `ConfigJvmProfileTest` and `jar-output.test.js`
check that the file and the constant agree. Nothing forces the profile on those paths, so they
pass `--config` themselves and remove every `ECO_*` variable except `ECO_HOME` (JVM_PROFILE_001).

### 2.4 Compiler switches added for the JVM

Each switch is native-neutral. Its default reproduces the old output, and it adds a hash token
only when it is set to a non-default value. Each was proven by a byte-for-byte comparison of
compiled programs under the default configuration (H15).

| Switch | Default | JVM setting | Invariant |
|---|---|---|---|
| `spanIntrinsics` | on | off: intrinsic operations become kernel calls | SPAN_020 |
| `bytesFusion.decode` | on | off: decoder fusion is not attempted (it used to ignore `bytesFusion.enabled`) | SPAN_021 |
| `projectionLayouts` | off | on: a verified `layout` attribute on `eco.project.record/custom/tuple2/tuple3` | JVM_CGEN_009 |
| `stringTemplates` | follows `spanIntrinsics` | on: String `foldl/foldr/any/all/map/filter`, parser `isSubChar` as template ops | JVM_PROFILE_002 |
| String `++` | (none) | with spans off, one op `eco.string.append` | JVM_PROFILE_002 |
| `valueEqTypes` | off | on: `eco.value.eq` carries the type-table id | JVM_PROFILE_002 |

Phases 4 and 6 changed no compiler source (G13, K9).

The profile's MLIR has no value-word op, no multi-result function, no SSA aggregate and no
chunk-node op. The only span ops left are String `eco.span.length` and the bytes encoder family.
The op set is listed in [lowering.md](lowering.md).

## 3. Code, JDK and build targets

### 3.1 Where the code lives

| Path | Contents |
|---|---|
| `compiler/src/Compiler/Config.elm` | `jvmProfile`, `forJvm`, the §2.4 switches |
| `compiler/src/Builder/Eco/Config.elm`, `compiler/src/Terminal/Make.elm` | `loadForJar`, the `Jar` output |
| `eco-kernel/src/Eco/NativeDriver.elm` (+ JS/C++ kernels) | `lowerToJar` per host |
| `runtime/src/codegen/jvm/` | class-file and jar writer, conversion, `eco-jvmc`, `EcoJvmDriverStatic`; `dialect/`: the `jvm` dialect, passes, emitter |
| `runtime/jvm/src/`, `<lib>-kernel/jvm/src/` | Java runtime and kernels (`runtime/jvm/README.md`) |
| `runtime/jvm/tools/`, `elm-kernel/jvm/tools/`, `test/jvm/tools/boxcensus/` | shape-family and twin-table generators; Unicode/regex table generators; the box census agent |
| `test/jvm/selftest/`, `test/jvm/hosts/`, `compiler/cmake/JvmBootstrap.cmake` | Java self-tests; runner port hosts; self-build targets |
| `test/jvm/` | E2E manifest, profile file, fixtures manifest, `jvm_corpus.py`, `census/`, `box-allowlist.md`, fixtures, bootstrap smoke list |
| `test/scripts/` | `run-jvm-e2e.js`, `run-jvm-fixtures.js`, `jvm-compile-corpus.sh`, `jvm-bootstrap.sh`, `jvm-check-kernel-abi.sh`, box census scripts, source guards |

### 3.2 The JDK

The backend targets Java 27, the newest release when the work began. `ECO_JVM_JAVA_RELEASE` in
`cmake/EcoJvm.cmake` sets `javac --release`. The JDK is an Eclipse Temurin build, pinned in
`deps/versions.env` (`JDK_FEATURE`, `JDK_VERSION`, one SHA-256 per platform); `scripts/deps.sh jdk`
repins it.

`cmake/EcoJdk.cmake` defines the `jvm-jdk` target. The first time a `jvm-*` target builds, it
downloads the JDK into `build/toolchain/cache/`, checks the hash and unpacks it to
`build/toolchain/jdk/`. It never downloads at configure time.

`ECO_JDK_HOME`, given as a CMake option or set in the environment as the dev image does, selects an
installed JDK instead. That JDK is used only if its feature release matches the pin. A `java` on
`PATH` is never used.

### 3.3 Build targets

The targets exist when `ECO_JVM_BACKEND` is on, which is the default on Linux. None of them is in
`ALL`, `check`, `full` or CI. `-DECO_FULL_JVM=ON` adds `run-jar-output-tests` and `jvm-e2e-full`
to `full`.

| Defined in | Targets |
|---|---|
| `cmake/EcoJdk.cmake`, `runtime/jvm/CMakeLists.txt` | `jvm-jdk`; `jvm-runtime`, `jvm-kernel-twins` |
| `test/jvm/CMakeLists.txt` | `jvm-selftest`, `jvm-box-census` |
| `runtime/src/codegen/jvm/` | `EcoJvmClassFile`, `EcoJvmDriverStatic`, `eco-jvmc`, `jvm-classfile-test`, `jvm-lowering-test`, `jvm-dialect-tool`, `jvm-dialect-test` |
| `test/CMakeLists.txt` | `jvm-e2e` (gate G1), `jvm-e2e-full`, `jvm-e2e-stress`, `jvm-e2e-forbid`, `jvm-e2e-compile`, `jvm-fixtures` |
| `compiler/CMakeLists.txt` | `run-jar-output-tests`, `run-eco-jar-output-tests`, `run-eco-quick-jar-output-tests` |
| `compiler/cmake/JvmBootstrap.cmake` | `eco-compiler-jvm-mlir`, `eco-jar`, `jvm-bootstrap-smoke`, `eco-compiler-jvm-stage2`, `jvm-bootstrap`, `bootstrap-jvm` |
| `CMakeLists.txt` | `eco-jvm`, `check-jvm`, `full-jvm` |

## 4. The self-build on the JVM

`test/scripts/jvm-bootstrap.sh` runs the steps below, one per `compiler/cmake/JvmBootstrap.cmake` target
(JVM_BOOT_001). Each compile uses the native bootstrap's command line.

| Step | Target | What it does |
|---|---|---|
| J1a | `eco-compiler-jvm-mlir` | Stage 1 (JS) compiles the compiler under `--config` profile: M1 |
| J1b | `eco-jar` | `eco-jvmc --bundle-runtime` lowers M1: jar1 |
| smoke | `jvm-bootstrap-smoke` | jar1 and Stage 1 compile `test/jvm/bootstrap-smoke.tsv` under default, profile and `.jar`; the outputs must be identical |
| J2 | `eco-compiler-jvm-stage2` | jar1 compiles the compiler: M2, then jar2 |
| J2j | (same) | jar1 runs `make --output=eco-compiler-3.jar`, with the embedded profile and a subprocess `eco-jvmc`: jar3 |
| verify | `jvm-bootstrap` | M1 == M2 and jar1 == jar2 == jar3, byte for byte |

**The criterion.** MLIR output depends only on source and configuration, so the JVM-hosted
compiler must reproduce M1 exactly. This is stronger than the native chain's N vs N+1 check: it is
a cross-host equivalence and a fixed point at once. jar1 == jar2 follows from the lowering's
determinism, so a third compile stage would add nothing. jar3 instead checks the driver's JVM host.
Native MLIR is not comparable byte for byte, because the native stages use the default
configuration.

**Determinism.** The fixed point needs bit-exact kernels wherever output depends on them:

- string and value hashes (JVM_KERN_004);
- directory listings in byte order (JVM_IO_002);
- JavaScript Float text (JVM_DBG_001);
- Dict order;
- Float constants written through `doubleToRawLongBits`.

Each compile is isolated:

- it starts cold, in its own project dir;
- it has its own `ECO_HOME`, seeded without compiled artifacts;
- it runs under `env -i`, keeping only `HOME`, `PATH` and `ECO_HOME`;
- `registry.dat` is touched first, so the compile never contacts the package server.

**Running the compiler.** The command is `java -Xmx14g -Xss16m -XX:-DontCompileHugeMethods`:

- **Elm thread.** Elm code runs on one eco thread whose stack is set by `eco.stack.mb` (1024 MiB by
  default), so deep recursion never hits the JVM default (JVM_SCHED_001).
- **Huge methods.** HotSpot does not JIT methods over 8,000 bytes, and some compiler methods are
  larger. The flag keeps them from staying interpreted.
- **Method splitting.** The lowering never splits methods (JVM_CGEN_005). It does outline list
  templates that would push a method over that limit (JVM_CGEN_014).

## 5. Testing

### 5.1 The E2E runner and the manifest tiers

`test/scripts/run-jvm-e2e.js` is modelled on `run-js-e2e.js`. For each test it:

1. compiles under the profile (`--optimize --debug`) in a shadow tree, `build/test-jvm/`, with a
   private `ECO_HOME`;
2. lowers with `eco-jvmc`;
3. runs `java -Xverify:all -XX:+UseSerialGC` in a fresh directory;
4. matches the exit code and output.

Of the JVM flags, `-Xverify:all` turns bad stack maps into failures, and the serial collector keeps
the heap close to the live data, as native does (JVM_TEST_003).

The runner's directive reader is a second reader of `test/CheckPatterns.hpp`; an unknown directive
is an error (JVM_TEST_001). `-- SKIP-JVM: <reason>` needs a reason and approval, and only covers
behaviour the JVM cannot have (JVM_TEST_002).

The runner provides what the native harness does:

- stdout and stderr on one descriptor;
- `ECO_TEST_PORT` for every test;
- an in-process HTTP/HTTPS/proxy server, whose URLs never reach the compile environment;
- Java port hosts;
- `-Deco.flags.file`;
- process-group kill on timeout.

Every test is its own JVM. Process tests need exit codes, stdin and signals, so in-process batching
was rejected.

`test/jvm/manifest.tsv`, written by `jvm_corpus.py manifest`, gives each test a tier and a kind
(`run` or `compile-error`):

| Tier | Suites | Why |
|---|---|---|
| `e2e` | the 22 suites the native `test` binary registers, COMPILE-ERROR tests included | the native gate |
| `stress` | `stress-elm` at `-n 10 -m 50`, seed 1 | a separate binary natively |
| `out` | `elm-bugs`, `elm-bug-fixes`, `conformance` | no native runner runs them |

Phase 1's gates G1 (elm/core `Html.text` programs) and G2 (port-free workers) are kept as a column.

Two extra modes check representation choices:

- `-Deco.lists.forceChunks=true` makes the list kernels build chunks wherever they can.
- `--strings-check` fails a program that uses a `java.lang.String` as an Elm value.

Compiles are cached under a compile key (the profile hash and the compiler's mtimes). A failure
outside that key stays cached until its `.status` file is deleted.

### 5.2 The `.mlir` fixtures

Every `.mlir` file under `test/codegen`, `test/span-codegen`, `test/jvm/lowering`,
`test/jvm/dialect` and `test/max` has a row in `test/jvm/fixtures-manifest.tsv`. A row either runs
the fixture against native `ecoc -emit=jit`, or keeps it out with a listed reason. A file with no
row fails the check (JVM_TEST_004). Details are in [lowering.md](lowering.md).

### 5.3 Self-tests and source guards

`jvm-selftest` runs the Java self-tests in `test/jvm/selftest/`. These are plain `main` programs, many of
them oracle tests that compare a fast path with the plain implementation it replaced, over random
values. `jvm-classfile-test`, `jvm-lowering-test` and `jvm-dialect-test` cover the C++ side.

Shell guards enforce rules that types cannot:

- only shape classes touch shape fields;
- only `JsArrays` casts arrays;
- only the list builders write a cell's tail;
- only `Shapes` makes chunk views;
- nothing makes native calls (`check-jvm-no-ffm.sh`);
- the generated shapes are current;
- every projection carries `layout`.

### 5.4 The box census and forbid mode

Natively, no program boxes an Int, Float or Char (REP_BOX_002). On the JVM the box census measures
boxing (JVM_TEST_005):

- **Agent.** `build/jvm/eco-box-census.jar` (`test/jvm/tools/boxcensus/README.md`) rewrites each `eco/`
  class at load and counts box operations by site and cause.
- **Static census.** `jvm-box-census-static.py` covers generated code.
- **Kernel report.** `check-jvm-kernel-boxing.sh` reports on the runtime jar.
- **`-- BOXES: n`.** The runner fails a test that boxes more than `n` outside the allow-list.
- **Forbid mode.** `--box-forbid` (target `jvm-e2e-forbid`) fails a program at its first box that
  the allow-list does not cover.

The allow-list, `test/jvm/box-allowlist.md`, names the causes that have no typed form, with
evidence and a removal route for each:

| Cause | What has no typed form |
|---|---|
| W1 | layouts over 125 slots, functions over 255 parameter slots |
| W3 | closure stages over eight parameters |
| U1 | raw arguments held by a partial application through a typed entry |
| K3 | kernels applying callbacks of three or more arguments |

See [closures-and-calls.md](closures-and-calls.md) and [values-and-shapes.md](values-and-shapes.md).

### 5.5 The kernel ABI check

The lowering derives each kernel method's class, name and descriptor from the method's MLIR
declaration, using one binding table (JVM_KERN_001). A Java kernel that does not match fails with
`NoSuchMethodError` at its first call.

`test/scripts/jvm-check-kernel-abi.sh` catches this before run time. It applies the same binding
rules to every symbol and signature in a census TSV, then checks with `javap` that the runtime jar
has each method. It also checks every kernel twin row. Its inputs are:

- the census TSVs in `test/jvm/census/`;
- the compiler's kernel census;
- the per-run kernel census that the E2E runner writes.

### 5.6 The corpus census

The backend's scope was set by measurement, before any lowering existed, using
`test/scripts/jvm-compile-corpus.sh` and `test/jvm/jvm_corpus.py`. Results are in
`test/jvm/census/`.

Every test that used only elm/core kernels was compiled three ways:

1. under the profile;
2. under the default configuration, to see what the profile removes;
3. as a fixed 30-program sample, once per one-switch variant of the default and of the profile
   (`v-d-X`, `v-p-X`), to attribute each op to a switch.

From each program's generic text, the census recorded, per gate:

- every op, with its attribute names, operand and result shapes, and multi-result counts;
- the function attributes;
- every kernel symbol, with each declared signature;
- statistics that bound the JVM limits: function size, nesting depth, literal length, and the
  largest functions.

Every program had to verify with the current `ecoc`.

It gave the supported-op set, the manifest classification, and the finding that each kernel
symbol has exactly one signature, so binding can be mechanical.

The list of flipped keys keeps one-switch runs meaningful after profile flips.

### 5.7 Driver tests

`run-jar-output-tests` (`jar-output.test.js`) drives `eco make --output=x.jar` through Stage 1:
the jar runs, the profile file equals the embedded one, a forced key in a config file warns, a
missing `eco-jvmc` is reported, and the driver's jar equals `eco-jvmc` run by hand.

`run-eco-jar-output-tests` and `run-eco-quick-jar-output-tests` do the same with native `eco`;
the self-build's jar3 covers the JVM host.

**Unit tests.** `ConfigJvmProfileTest`, `ConfigCompilerSwitchesTest` and `MakeTest` cover the
profile, the hash tokens and `.jar` parsing.

## 6. Design history

There were six phases, each with a master plan: `plans/jvm-backend-00-master.md`, then
`plans/jvm-phase2-00-master.md` through `plans/jvm-phase6-00-master.md`. Their decisions are
numbered D1-D11, E1-E12, F1-F12, G1-G14, H1-H16 and K1-K10. A later decision replaces an earlier
one only where it says so.

### 6.1 Phase 1: a first JVM target

Phase 1 set out to run the elm/core E2E tests on a JVM. It fixed the architecture:

- a C++ lowering that shares the bytecode reader, rather than a Java lowering with a second MLIR
  reader that would drift (D1);
- a standalone tool first (D2);
- a profile rather than a second dialect (D3);
- one frame shape per method (D6);
- a deterministic class partition with mechanical kernel binding (D7);
- the typed printer driven by the type table (D8);
- exactness (D9);
- plain Java (D10).

Phases 3 and 4 replaced its `MethodHandle` closures (D5) and its boxed fields (D4).

### 6.2 Phase 2: a complete target

Phase 2 set out to support every kernel, the full suite, `--output=x.jar` and the self-build. It
decided:

- one binding table for every kernel prefix (E1);
- the compiler decides: ops on native memory get a native-neutral switch, and ops on plain values
  are lowered (E2, which added `bytesFusion.decode`);
- the native lowering is the reference for op semantics (E3);
- Elm runs on one eco thread, and service threads post plain Java values back to it (E4);
- managers and ports are runtime services, dispatched in native order (E5);
- kernels are ports of their C++ files (E6);
- Java uses the JDK only (E7, later amended to forbid native calls);
- differences from native are written down (E8, JVM_E8_001);
- the JVM host lowers through a subprocess (E9);
- jars are self-contained (E10);
- the profile is built into the compiler (E11).

The design is in [kernels-and-platform.md](kernels-and-platform.md), [lowering.md](lowering.md),
and §1.4, §2 and §4 of this file.

### 6.3 Phase 3: the `jvm` dialect and per-layout classes

Phase 3 set out to make JVM bytecode an MLIR dialect reached by conversion, and to give heap
objects classes with primitive fields. It decided:

- one op set in two forms, SSA and stack (F1-F3);
- proof by byte identity through a bridge, then by behaviour (F4);
- one class per layout (F5), with the compiler naming the layout at projections (F6);
- strict typed sites (F7);
- accessors for generic code (F8);
- registered shapes with a fallback (F9).

Closures and JsArray waited for phase 4 (F10). See [lowering.md](lowering.md) and
[values-and-shapes.md](values-and-shapes.md).

### 6.4 Phase 4: typed closures and no primitive boxes

Phase 4 set out to match native, where no program boxes a primitive. It decided:

- a class per closure target, with typed virtual entries (G1, G2);
- a bounded entry set (G3);
- direct calls of named callees (G4);
- raw primitives in PAPs and typed captures, accepting the extra class count (G5-G7);
- kernels calling typed entries (G8);
- typed factories for kernel-built values (G9);
- arrays by kind (G10);
- kernel twins (G11);
- state holders (G12);
- no compiler change (G13);
- the box census as acceptance (G14).

The only boxes left are the four allow-listed causes (§5.4). See
[closures-and-calls.md](closures-and-calls.md) and [values-and-shapes.md](values-and-shapes.md).

### 6.5 Phase 5: strings, hashing, templates, equality

Phase 5 set out to remove what dominated the JVM-hosted compiler's own compile:

- string copying;
- generic hashing;
- structural equality;
- closure calls in kernel loops.

It decided:

- Eco's own string classes, with native semantics and hash, slices, ropes and literal fields, and
  no `java.lang.String` as an Elm value (H1-H8);
- uncons fusion (H9);
- hash, array and string templates, flipped on and lowered as typed loops (H10-H12);
- `++` as one op (H13);
- per-type equality (H14);
- native neutrality (H15);
- atomic flips (H16).

See [strings-bytes-lists.md](strings-bytes-lists.md).

### 6.6 Phase 6: bytes fusion, string search, forward and chunked lists

Phase 6 set out to close the remaining gaps on a few workloads. It decided:

- bytes encoder fusion, with a cursor as an `int` over a hidden array (K1, K10, JVM_SPAN_001);
- list tag peepholes (K2);
- string search through a cached JDK view plus a first-and-last filter (K3, K4);
- forward list construction, where a cell's tail is written only before publication (K5, K6);
- chunked lists as `Cons` views (K7);
- a benchmark protocol (K8);
- the `bytesFusion.enabled` flip (K9).

A generic cons-accumulator rewrite was rejected for its cost on build-heavy code, in favour of a
`List.range` producer. Follow-ups:

- short lists as cells;
- list templates outlined from huge methods (JVM_CGEN_014);
- forwarded tuple scrutinees (JVM_CGEN_015).

See [strings-bytes-lists.md](strings-bytes-lists.md).

## 7. Research summary

Before each phase, research reports studied what the phase would need (named R1-R4 in phase 1,
RA-RD in phases 2 to 5, R1-R4 again in phase 6). The design files keep their findings, and the
choices made on them; the reports themselves, with their measurements, method scripts and raw data,
were removed from this folder on 2026-12-15 and are in git history.

### 7.1 R2: how E2E tests work, and which a JVM can run

**Found.**

- A test is one module, and its expectations are comments in its source.
- There is one directive grammar, and matching is unordered.
- `Html.text` programs never render, so `VirtualDom.text` can be a stub.
- Basics and Bitwise are eco ops.

R2 also listed the behaviour a JVM must reproduce exactly rather than take from Java:

- 64-bit Int, with division by zero giving 0;
- JavaScript Float text;
- the typed printer's format;
- UTF-16 positions, with Chars as code points;
- Unicode 17 case tables (the JDK's tables lag);
- the `toInt`/`toFloat` grammar;
- IEEE compare;
- stable sort;
- eco's crash texts.

**Chosen.** Phase 1's scope, a Node runner modelled on the JS one, `-- SKIP-JVM:` added to
`CheckPatterns.hpp` rather than a second directive dialect, a large-stack Elm thread, and
exactness as the rule (D9).

### 7.2 R4: hand-off, tools, build and JDK

**Found.**

- The JS-hosted compiler already writes MLIR bytecode, with no C++ needed.
- Bytecode, not the lossy text form, is the right hand-off.
- The eco dialect links without LLVM lowering, so a tool modelled on `ecogen` stays small.

**Chosen.** A new output kind in `Terminal.Make`; the JDK pin as built (§3.2); the newest Java
release; a STORED-only jar writer.

**Rejected.**

- A `.jar` case inside the native driver: the front end would still treat the name as a native
  executable, and LLVM-shaped settings would run for nothing.
- A `--target jvm` flag: output kinds follow the extension.

**Not followed.** Reusing native eco-to-eco passes was suggested; the lowering runs none.

**Risk noted.** `StackMapTable` was the hard part of the class writer. D6's single frame shape made
it simple.

### 7.3 RB: what stands between the runner and the full suite

**Target.** The 22 registered suites, COMPILE-ERROR tests included (they also show the profile
changes no diagnostic), plus `stress-elm` as its own tier; suites no native runner runs are out.

**Found.**

- Only a handful of tests are native-only by nature: port hosts that pin native heap and unwind
  behaviour.
- The rest need faithful ports or emulation.
- No expected output depends on the profile except the `List.map` callback-order group. Turning
  `list.chunks` on settles that group, provided the Java kernels call callbacks in native order.

**Specified for the runner.** The tiers, shadow trees, ports, HTTP server and port hosts of §5.1,
and one output descriptor for stdout and stderr, which is enough because no test chains
`CHECK-NEXT` across `Debug.log` and raw output.

**Rejected.** In-process batching.

### 7.4 RD: the driver and a self-build on the JVM

**Chosen.** The driver exactly as built (§1.4, §2.3): a `Jar` output, an embedded profile forced
with warnings, build dir `jvm`, `lowerToJar` in the existing `Eco.NativeDriver` module, a bundled
stored runtime, and `eco.program.Main`.

**Rejected.** Loading the lowering into the JVM through FFM. That would need a second shared MLIR
build per platform, for a call made once per build.

**Self-compile experiment.** Compiling the compiler under the profile showed:

- the profile does not break the compiler;
- `eco-jvmc` refused the compiler only for missing kernels and two gaps:
  - decoder fusion ignored `bytesFusion.enabled`; this was fixed by `bytesFusion.decode`;
  - `eco.int.bitmap_index` was not gated; it is now lowered;
- class-file limits are no risk;
- some methods exceed HotSpot's huge-method limit, which is why the bootstrap passes a launch flag.

**Proposed bootstrap.** The chain of §4, with M2 == M1 as the criterion, and the determinism
hazards that §4 now guards against (hash order, float bits, string and directory order, stale
caches, the environment).

### 7.5 The other research

- R1 (eco ops, types and control flow) and RC (the `.mlir` fixtures): see
  [lowering.md](lowering.md).
- R3 and RA (the kernel surface and its exact semantics): see
  [kernels-and-platform.md](kernels-and-platform.md).
- Each later study is summarised in the topic file that holds its design.

## 8. The other design files

| File | Covers |
|---|---|
| [lowering.md](lowering.md) | eco to `jvm` dialect to class files; kernel binding; the type table; the `.mlir` fixtures |
| [values-and-shapes.md](values-and-shapes.md) | heap representation: shape classes, state holders, JsArray by kind; the boxing policy |
| [closures-and-calls.md](closures-and-calls.md) | closures, call sites, kernel twins |
| [strings-bytes-lists.md](strings-bytes-lists.md) | String representation, hashing, spans, templates, equality, string search, bytes fusion, forward and chunked lists |
| [kernels-and-platform.md](kernels-and-platform.md) | writing kernels; the platform (scheduler, managers, ports); socket and WebSocket contracts; kernel inventory |
