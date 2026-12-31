# The JVM Backend

Eco can run a program on a Java virtual machine. The compiler writes the
program's eco-dialect MLIR under a JVM configuration profile, the lowering
(`eco-jvmc`) turns that MLIR into Java class files in a jar, and the program
runs on JDK 27 with Eco's Java runtime and kernels.

`eco make src/Main.elm --output=app.jar` does all of it and writes a jar that
`java -jar app.jar` runs on its own (see below). The lowering is also a
standalone tool. The design is in
[design_docs/theory/backend/jvm-backend.md](../design_docs/theory/backend/jvm-backend.md).

## What it runs

Any Eco program. Every kernel package Eco ships has a Java port, so a
program may use:

- the elm packages: `elm/core`, `elm/json`, `elm/bytes`, `elm/regex`,
  `elm/time`, `elm/url`, `elm/parser`, `elm/http`, `elm/virtual-dom` and
  `elm/html` (rendered to text as on the native targets), and `elm/file`,
  `elm/browser` and the debugger as far as the native kernels support them
  (most of their functions stop the program with "not supported natively", as
  natively);
- `eco/kernel` (the compiler's IO: files, console, environment, processes,
  shared variables, hashing, the native driver);
- `eco/system`: the system core (environment, arguments, exit, clocks,
  signals), the terminal, files and file watching, child processes, streams
  and compression, TCP, Unix and UDP sockets, TLS, the HTTP/1.1 and HTTP/2
  server, streaming HTTP requests, WebSocket client and server, value hashes
  and the `Seq`/`Hashed` collections;
- `eco/experimental` (`Dynamic`, `Json.Auto`, `Tensor`, `Tensor.Math`);
- `Platform.worker` programs with flags, commands, subscriptions, tasks,
  processes, ports and every effect manager.

The Java kernels are ports of the C++ kernels and print the same text. Where
the JVM cannot do what native does, the behaviour is documented (see
"Differences from native" below). A program that reaches something the Java
side does not have fails visibly: `eco-jvmc` rejects a kernel whose prefix it
cannot bind, and a missing kernel function is a `NoSuchMethodError` when the
call first runs.

Not supported: native output kinds from a compiler running on the JVM
(`eco make --output=app` there reports `native output is not available on
the JVM host`), and Windows and macOS packaging. Linux is the tested platform.

## Building

The JVM targets exist when `ECO_JVM_BACKEND` is on, the default on Linux.
Configure with the standard preset:

```bash
cmake --preset build
```

`cmake --preset jvm` configures a tree with the JVM backend only
(`build-jvm`, `ECO_NATIVE_BACKEND=OFF`): it builds the front end, `eco-jvmc` and
the jar, and compiles none of the native runtime, kernels or LLVM code
generation. `cmake --preset native` (`build-native`) is the opposite, and the
`release` preset has no JVM backend (`release-jvm`, the experimental bundle
with JVM output, does: see "The static bundle with JVM output" below).

None of the JVM targets is in `ALL`, and the JDK is downloaded only when one
of them is built. The pinned JDK is Eclipse Temurin `27.0.1.1+4`
(`deps/versions.env`, `JDK_*`). It is fetched and checked against its SHA-256
into `build/toolchain/jdk/`. To use an installed Java 27 JDK instead, configure
with `-DECO_JDK_HOME=<dir>` (or set `ECO_JDK_HOME`; the dev Docker image does).

| Target | What it does |
|---|---|
| `eco-jvm` | Builds what a jar build needs from the JavaScript-hosted front end: `guida`, `eco-jvmc`, `jvm-runtime` |
| `check-jvm` | The fast JVM gate: the kernel binding table and ABI checks, `jvm-classfile-test`, `jvm-dialect-test`, `jvm-lowering-test`, `jvm-selftest`, `jvm-fixtures` |
| `full-jvm` | The JVM gate: rebuilds Stage 1, then `check-jvm`, `jvm-e2e-full`, `jvm-e2e-stress`, `run-jar-output-tests` |
| `bootstrap-jvm` | Alias of `jvm-bootstrap` (see "The compiler on the JVM") |
| `jvm-jdk` | Fetches the pinned JDK into `build/toolchain/jdk/` |
| `jvm-runtime` | Compiles `runtime/jvm/src` and each kernel folder's `jvm/src` into `build/jvm/eco-runtime.jar` (stored, uncompressed, so its entries can be copied into program jars), with the kernel twin table inside as `META-INF/eco/kernel-twins.tsv` |
| `jvm-kernel-twins` | The same as `jvm-runtime`; also leaves a copy of the twin table in `build/jvm/kernel-twins.tsv` |
| `jvm-box-census` | Builds the box census agent, `build/jvm/eco-box-census.jar` (see "Counting boxes") |
| `jvm-selftest` | Compiles and runs the Java self-tests in `test/jvm/selftest/` |
| `eco-jvmc` | Builds the lowering tool, `build/runtime/src/codegen/jvm/eco-jvmc` |
| `jvm-classfile-test` | Tests the C++ class-file and jar writer against the JDK |
| `jvm-lowering-test` | Lowers and runs the MLIR fixtures in `test/jvm/lowering/` |
| `jvm-dialect-tool` | Builds the `jvm` dialect's test driver (parse, verify, print, stackify, emit) |
| `jvm-dialect-test` | Runs the `jvm` dialect fixtures in `test/jvm/dialect/` (round trips, verifier, emitter, `jvm-stackify`, `jvm-peephole`, the conversion's SSA form) |
| `jvm-e2e` | Runs phase 1's E2E gate G1 (see below) |
| `jvm-e2e-full` | Runs E2E tier `e2e`, 1,921 tests (see below) |
| `jvm-e2e-stress` | Runs E2E tier `stress`, 115 tests at reduced size |
| `jvm-e2e-compile` | Compiles tiers `e2e` and `stress` only, what is stale |
| `jvm-e2e-forbid` | Runs tiers `e2e` and `stress` with the box census in forbid mode (see "Counting boxes") |
| `jvm-fixtures` | Runs the `.mlir` fixtures that can run on the JVM (see below) |
| `run-jar-output-tests` | Tests `eco make --output=x.jar` with the JavaScript-hosted compiler |
| `run-eco-jar-output-tests`, `run-eco-quick-jar-output-tests` | The same with the native `eco` / `eco-quick` |
| `eco-compiler-jvm-mlir`, `eco-jar`, `jvm-bootstrap-smoke`, `eco-compiler-jvm-stage2`, `jvm-bootstrap` | The compiler's self-build on the JVM (see "The compiler on the JVM") |

```bash
cmake --build build --target jvm-runtime eco-jvmc guida
```

`guida` is the JavaScript build of the compiler (`compiler/bin/index.js`
runs it), which is what compiles a program for the JVM.

The Java sources sit beside their native counterparts: the runtime and the
platform in `runtime/jvm/src` (packages `eco.runtime`, `eco.runtime.platform`),
each library's kernels in its kernel folder's `jvm/src` (`elm-kernel`:
`eco.kernel.elm`; `eco-kernel`: `eco.kernel.eco`; `system-kernel`:
`eco.kernel.system`; `experimental-kernel`: `eco.kernel.experimental`), and the
self-tests, port hosts and box census agent under `test/jvm/`.
`runtime/jvm/README.md` describes the layout and the classes.

## `eco make --output=x.jar`

An output name ending in `.jar` makes a runnable jar (any other unknown name
is still a native executable):

```bash
node /path/to/eco/compiler/bin/index.js make src/Main.elm --output=app.jar
java -XX:+UseSerialGC -jar app.jar
```

On success it prints the usual report, `Main ───> app.jar`, then
`Run it with: java -jar app.jar   (Java 27 or later)`. The jar holds the
program's classes and the whole Java runtime (`eco-runtime.jar`'s entries are
copied in), and its manifest names `eco.program.Main` as `Main-Class`. It needs
no `--enable-native-access` grant: the kernels are plain Java and make no
native calls, so the jar runs on any Java 27 JVM.
The same program gives the same jar bytes.

- **Configuration.** A jar build is compiled under the JVM profile, which the
  compiler embeds (`Compiler.Config.jvmProfile`, equal to
  `test/jvm/eco-jvm-profile.json`): it is applied after `eco-config.json` (or
  `--config`), the environment and the command line. A configuration file that
  sets one of the profile's keys the other way gets a warning, for example
  `eco: ignoring repr.taggedUnions=true from /p/eco-config.json for .jar output
  (the JVM backend needs false).`, and the build goes on. Every other setting
  is yours.
- **Build dir.** Without `--builddir` a jar build keeps its caches in
  `eco-stuff/<version>/jvm`, so native and jar builds of one project do not
  invalidate each other. An explicit `--builddir` is used as given.
- **Temporary MLIR.** The MLIR goes to `<build dir>/build/eco-<name>.jar-<pid>.mlir`
  (bytecode, or text with `--text-mlir`), where `<pid>` is the process id of
  `eco`; it is removed on success and on failure. A build that was killed leaves
  it, and a later one removes it after a day. To reproduce a lowering error with
  `eco-jvmc`, write the MLIR with `--output=main.mlir` and the profile, as below.
- **Errors.** A lowering failure is a `JVM LOWERING ERROR` report with
  `eco-jvmc`'s messages.

Where the pieces are found:

| Host | Lowering | Runtime jar |
|---|---|---|
| `compiler/bin/index.js` (node) | runs `eco-jvmc`: `ECO_JVMC`, else the build tree's (`build/runtime/src/codegen/jvm/eco-jvmc`, found from the compiler bundle's location), else `eco-jvmc` on `PATH` | `ECO_JVM_RUNTIME_JAR`, else `$ECO_RUNTIME_DIR/jvm/eco-runtime.jar`, else `<eco-jvmc dir>/../lib/eco-runtime/jvm/eco-runtime.jar`, else the build tree's `build/jvm/eco-runtime.jar` |
| native `eco` | in process (`EcoJvmDriverStatic`, the same code as `eco-jvmc`) | `ECO_JVM_RUNTIME_JAR`, else `$ECO_RUNTIME_DIR/jvm/eco-runtime.jar`, else `<eco dir>/../lib/eco-runtime/jvm/eco-runtime.jar`, else the build tree's |
| the compiler running on the JVM | runs `eco-jvmc` as the node host does (`ECO_JVMC`, beside the compiler's jar, `PATH`) | as the node host |

A native `eco` built without the JVM backend (`ECO_JVM_BACKEND` off, the
default on macOS and Windows) reports `JVM output is not available in this eco
(rc=-1)`.

Running a jar needs JDK 27 or later; making one needs no JDK.

### The static bundle with JVM output (experimental)

The release bundle's `eco` is built without the JVM backend. A separate bundle,
`eco-jvm`, has the same fully static musl `eco` with the JVM lowering linked
in, installed as `bin/eco-jvm`, plus the runtime jar at
`lib/eco-runtime/jvm/eco-runtime.jar`, so `eco-jvm make --output=app.jar`
works from an installed bundle. It writes jars only: it carries no native
link inputs, so `eco-jvm make` refuses a native executable, `.so` or `.node`
output, and it has no `eco-run` or `eco-test`, so `eco-jvm run` and
`eco-jvm test` are not available. It is built by hand, never by CI:

```bash
docker/build-jvm-dist.sh
# → dist/eco-jvm-<version>-x86_64-linux-musl.{tar.gz,zip}, dist/eco-jvm_<version>_amd64.deb
```

The `.deb` package is named `eco-jvm`. Both packages install
`/usr/local/lib/eco-runtime` and `/usr/local/share/eco`, so `eco-jvm`
conflicts with and replaces `eco`. To go back to the standard package, remove it first
(`dpkg -r eco-jvm`). `docker/jvm-build.Dockerfile` builds with
the preset `release-jvm` (`release` with `ECO_JVM_BACKEND=ON` and
`ECO_BUNDLE_NAME`/`ECO_BUNDLE_EXE_NAME=eco-jvm`, `ECO_BUNDLE_TOOLS=OFF`,
`ECO_BUNDLE_NATIVE_OUTPUT=OFF`) on Alpine. There `javac` is Temurin's musl JDK,
pinned as `JDK_SHA256_ALPINE_X64` in `deps/versions.env` (which
`cmake/EcoJdk.cmake` also fetches on any musl host). A plain `docker build -f
docker/jvm-build.Dockerfile --build-arg LLVM_IMAGE=... .` also runs the smoke
tests: jars made on Alpine and on a glibc host, run there by the JVM, and
`run-eco-jar-output-tests`. The plan is `plans/jvm-static-bundle.md`.

## Running one program by hand

Make a project with an `elm.json` that depends on `elm/core` (and `elm/html`
for `Html.text`), for example `src/Main.elm`:

```elm
module Main exposing (main)

import Html


main =
    let
        _ =
            Debug.log "squares" (List.map (\x -> x * x) [ 1, 2, 3 ])
    in
    Html.text "done"
```

Compile it to MLIR bytecode under the JVM profile, from the project
directory. The profile decides every setting that matters, so clear any
`ECO_*` variables from the environment except `ECO_HOME`: the environment
overrides the configuration file.

```bash
node /path/to/eco/compiler/bin/index.js make src/Main.elm \
    --output=main.mlir --config=/path/to/eco/test/jvm/eco-jvm-profile.json
```

Lower it to a jar and run it:

```bash
/path/to/eco/build/runtime/src/codegen/jvm/eco-jvmc main.mlir -o main.jar
/path/to/eco/build/toolchain/jdk/bin/java \
    -cp /path/to/eco/build/jvm/eco-runtime.jar:main.jar eco.program.Main
```

The program prints `squares: [1,4,9]` and exits with status 0.
`Debug.log` output goes to standard error, as on the native targets.

`eco-jvmc` options:

| Option | Meaning |
|---|---|
| `-o <file.jar>` | The jar to write (its manifest has the program's main class as `Main-Class`) |
| `--classes-dir <dir>` | Also write the classes under this directory |
| `--main-class <name>` | The main class (default `eco.program.Main`) |
| `--class-path <cp>` | A `Class-Path` attribute for the jar's manifest, so that `java -jar` finds the runtime jar |
| `--bundle-runtime <eco-runtime.jar>` | Copy the runtime jar's classes into the jar, so that `java -jar` runs it alone (the runtime jar must be stored, uncompressed, as the `jvm-runtime` target builds it) |
| `--emit=<stage>` | What to write: `jar` (default), `classes` (class files under the `-o` directory), `jvm-mlir` (the `jvm` dialect in SSA form) or `jvm-stack-mlir` (stack form); see "Looking at the stages" below |
| `--emit-map <file>` | Write the symbol map: each MLIR function and the class and method it became |
| `--kernel-twins <F>` | The kernel twin table: a `.tsv`, a jar holding `META-INF/eco/kernel-twins.tsv`, or `none`. Without it the `--bundle-runtime` jar's table is used, else none (see "Heap objects and calls on the JVM") |
| `--method-stats` | Print the class and method counts, the time per pipeline stage and the five largest methods |

### Looking at the stages

`eco-jvmc` is a pipeline of MLIR passes. It converts the eco dialect into
`jvm`, a dialect with one operation per JVM instruction, in SSA form; then, for
each class, it simplifies it (`jvm-peephole`), puts it in operand-stack order
(`jvm-stackify`), verifies it and writes the class file one instruction per
operation. `--emit=jvm-mlir` prints the SSA form and `--emit=jvm-stack-mlir`
the stack form, to `-o` or standard output. The design is in
[design_docs/theory/backend/jvm-backend.md](../design_docs/theory/backend/jvm-backend.md)
and `runtime/src/codegen/jvm/dialect/README.md`.

For this program, compiled to `main.mlir` as above:

```elm
type alias Point =
    { x : Int, y : Float }


norm1 : Point -> Float
norm1 p =
    toFloat p.x + p.y


main =
    let
        _ =
            Debug.log "n" (norm1 { x = 3, y = 0.5 })
    in
    Html.text "done"
```

the compiler inlines `norm1`, and the eco dialect (`ecoc --emit=mlir main.mlir`
prints it on standard error) builds the record and reads its two fields, each
projection naming the record's layout, an Int then a Float slot:

```mlir
%1 = eco.construct.record(%c3_i64, %cst) <field_count = 2, slot_kinds = [1, 2]> : (i64, f64) -> !eco.value
%2 = eco.project.record %1[0] <layout = [1, 2]> : !eco.value -> i64
%3 = eco.int.toFloat %2 : i64 -> f64
%4 = eco.project.record %1[1] <layout = [1, 2]> : !eco.value -> f64
%5 = eco.float.add %3, %4 : f64
```

`eco-jvmc main.mlir --emit=jvm-mlir -o ssa.mlir` (SSA form, trimmed). The
record is an instance of the runtime's fixed class for that two-slot layout,
`eco/runtime/shape/RecordJD`, with a `long` and a `double` field (a layout of
four or more slots would get a class of the program's own, registered by the
main class). Nothing is boxed, not even for `Debug.log`, which takes the
`double` through `Rt.dbg2D`:

```mlir
jvm.method @Main_main_$_0 "()Ljava/lang/Object;" access public|static {
  %0 = jvm.ldc_string "n" {jvm.remat}
  %1 = jvm.lconst 3 {jvm.remat}
  %2 = jvm.dconst 5.000000e-01 {jvm.remat}
  %3 = jvm.new : !jvm.uninit<"eco/runtime/shape/RecordJD">
  %4 = jvm.invokespecial_init %3(%1, %2) @"eco/runtime/shape/RecordJD"::@"<init>" "(JD)V" : ...
  %5 = jvm.getfield %4, @"eco/runtime/shape/RecordJD"::@f0 "J" {jvm.sink} : ... -> i64
  %6 = jvm.l2d %5
  %7 = jvm.getfield %4, @"eco/runtime/shape/RecordJD"::@f1 "D" {jvm.sink} : ... -> f64
  %8 = jvm.dadd %6, %7
  %9 = jvm.lconst 0
  %10 = jvm.lconst 3
  jvm.invokestatic @"eco/runtime/Rt"::@dbg2D(%8, %9, %0, %10) "(DJLjava/lang/Object;J)V" : ...
  ...
}
```

The module also has the program's closure base class `eco/program/Fn` (empty
here) and the main class, whose static initialiser registers the type table.

`--emit=jvm-stack-mlir` shows the same method in stack form: a locals table,
explicit `dup`, `store` and `load`, each value used once from the top of the
stack, the constants (`jvm.remat`) emitted where they are used and the field
reads (`jvm.sink`) at their uses. Each operation is now one instruction:

```mlir
jvm.method @Main_main_$_0 "()Ljava/lang/Object;" access public|static stack locals [!jvm.ref<"eco/runtime/shape/RecordJD">] {
  %0 = jvm.new : !jvm.uninit<"eco/runtime/shape/RecordJD">
  %a, %b = jvm.dup %0 : !jvm.uninit<"eco/runtime/shape/RecordJD">
  %1 = jvm.lconst 3
  %2 = jvm.dconst 5.000000e-01
  %3 = jvm.invokespecial_init keep %a, %b(%1, %2) @"eco/runtime/shape/RecordJD"::@"<init>" "(JD)V" : ...
  jvm.store %3, 0 : !jvm.ref<"eco/runtime/shape/RecordJD">
  %4 = jvm.load 0 : !jvm.ref<"eco/runtime/shape/RecordJD">
  %5 = jvm.getfield %4, @"eco/runtime/shape/RecordJD"::@f0 "J" : ... -> i64
  %6 = jvm.l2d %5
  %7 = jvm.load 0 : !jvm.ref<"eco/runtime/shape/RecordJD">
  %8 = jvm.getfield %7, @"eco/runtime/shape/RecordJD"::@f1 "D" : ... -> f64
  %9 = jvm.dadd %6, %8
  %10 = jvm.lconst 0
  %11 = jvm.ldc_string "n"
  %12 = jvm.lconst 3
  jvm.invokestatic @"eco/runtime/Rt"::@dbg2D(%9, %10, %11, %12) "(DJLjava/lang/Object;J)V" : ...
  ...
```

`eco-jvmc` also takes a `jvm`-dialect file in either form as input and
continues from `jvm-peephole`, so `eco-jvmc stack.mlir -o main.jar` writes the
same jar.

### Heap objects and calls on the JVM

Int, Float and Char values are kept unboxed (`long`, `double`, `int`) wherever
the native targets keep them unboxed:

- **Records and custom values.** A layout of 1 to 3 slots uses a fixed class
  of the runtime, `eco.runtime.shape.Record…` or `Custom…`, shared by every
  program and the kernels; a layout of 4 to 125 slots gets a class of the
  program, `eco.program.shapes.Record…` or `Custom…`. Classes are named after
  the slot kinds (`O` boxed, `J` Int, `D` Float, `C` Char, run-length encoded:
  `RecordJ2DO` is two Ints, a Float and a boxed field), and their Int, Float
  and Char fields are `long`, `double` and `int`. Classes are per layout, not
  per type: `Just 5` and `Ok 5` are one class. Tuples and list cells use fixed
  classes in the runtime (`eco.runtime.shape.Tuple2JO`, `ConsJ`, ...). Only a
  layout over 125 slots is a generic object with boxed fields.
- **Functions.** A closure is an instance of a class generated for its target,
  with its captures in typed fields. A call through a function value calls a
  typed method of that class for the arguments' kinds; a call whose function
  the compiler can see is a direct call. The contract is
  `design_docs/jvm-backend/closures-and-calls.md`.
- **Arrays.** A `JsArray` (the leaves of elm/core's `Array`) is a `long[]`,
  `double[]` or `int[]` when its elements are Ints, Floats or Chars, otherwise
  an `Object[]`. `Array.map`, `foldl` and the other callback functions with a
  callee the compiler names run as a loop at the call site that calls it
  directly.
- **Lists.** A list is cons cells (`ConsJ`, `ConsD`, `ConsC` for Int, Float
  and Char heads, `ConsO` otherwise) ending in `Empty`, mixed with *chunk
  views* (`ChunkJ`, ...): a view is a cell whose elements continue in a typed
  array, as native's `ConsChunk`. `::`, list literals and the map family make
  cells; `reverse`, `take`, `++`, `concat`, the sorts, `String.split` and the
  other bulk producers make views from 4 elements on, and `List.range` above
  32 elements. The runtime builds results first to last. Walking loops step
  through a view by index, and `List.length` counts a view's run without
  walking it. Only the element sequence is observable: equality, ordering,
  hashing and Debug output never see where a run ends. The contract is
  `design_docs/jvm-backend/values-and-shapes.md §2` §1.
- **Strings.** A String is never a `java.lang.String`. The empty String is
  the runtime's `Empty`; any other is an `eco.runtime.EStr` (UTF-16 units held
  in a `byte[]` when they are all ASCII, else in a `char[]`, possibly sharing a
  larger array) or an `eco.runtime.ERope` (a concatenation). Positions,
  ordering, hashing and Debug output are exactly native's. A slice of more
  than 128 units shares its source's array, `++` of more than 1,024 units makes
  a rope, and `String.uncons (String.dropLeft i s)` takes constant time and
  allocates nothing when its result is only taken apart. A String searched
  twice from its start (`contains`, `indexes`, `split`) and of at least 4,096
  units gets a cached `java.lang.String` copy that the search runs on (never
  an Elm value). The contract is `design_docs/jvm-backend/strings-bytes-lists.md §1`.
- **Equality and hashing.** `==` on a type the compiler can describe calls a
  method generated for that type (`eco.program.Eq.eq$<id>`); other types use
  the runtime's structural equality. `Hash.hashed` of a constructor keeps the
  hash in the object (a generated subclass `…$H` of its class).
- **Kernels and runtime state.** Kernels call callbacks with raw values, build
  records and tuples through typed factories, and keep Task results,
  messages, the model, port values, flags, `MVar` contents and stream queues
  as a raw value plus its kind. Where compiled code would box a value only to
  pass it to a kernel, a kernel may have a *twin* with that parameter
  primitive (`String.foldl$OJO_J`); `eco-jvmc` selects it from the twin table
  in the runtime jar (`--kernel-twins`; contract
  `design_docs/jvm-backend/closures-and-calls.md §14`).

The heap contract is `design_docs/jvm-backend/values-and-shapes.md §2`.
`-Deco.shapes.stats=true` makes a program print, on standard error at exit,
how many generic records and constructors it built while its own classes were
registered.

Run-time settings are Java system properties, given before the main class:

| Property | Meaning |
|---|---|
| `-Deco.stack.mb=<MiB>` | Stack of the thread that runs Elm (default 1024). A deep non-tail recursion that overflows it ends the program with exit status 2 and a message naming this property |
| `-Deco.flags=<json>` | A worker's flags, as JSON |
| `-Deco.flags.file=<path>` | A worker's flags, as JSON in a UTF-8 file |
| `-Deco.strings.check=true\|log` | Fail (`true`) at the first `java.lang.String` used as an Elm value, or record each such use once and go on (`log`); a check for kernel authors |
| `-Deco.strings.check.file=<path>` | Append the String check's records to this file instead of standard error |
| `-Deco.arrays.check=true` | Check that every array a kernel returns has the canonical class for its elements |
| `-Deco.lists.forceChunks=true` | Forced-chunk mode, for tests: every list producer makes chunk views from one element, in random runs (seed `-Deco.lists.forceChunks.seed=<n>`, default 604), and map-family results are rebuilt as views. Output must not change |
| `-Deco.lists.viewCount=true` | Print, on standard error at exit, how many chunk views were made per chunk element (`-Deco.lists.viewStacks=<N>` also tallies the callers of every Nth view); a check for missed chunk consumers |

Run programs with the serial collector, `java -XX:+UseSerialGC ...` (also
`java -XX:+UseSerialGC -jar app.jar`). Elm runs on one thread, and the serial
collector keeps the heap close to the live data, as the native collector does.
The JDK's default collector on a large machine (G1) lets the heap grow by
hundreds of MiB under a stream of short-lived values: reading 2 GiB from
`/dev/zero` in 64 KiB `Bytes` with 1 MiB live grows the resident set by about
870 MiB under G1 and by under 10 MiB under the serial collector. A jar cannot
choose its collector, so this is a launch option: `java -XX:+UseSerialGC -jar
app.jar` is the recommended way to run a jar from `eco make`. A program with a large live heap, such as the
compiler itself on the JVM, may do better with the JDK's default collector or
`-XX:+UseParallelGC`. `run-jvm-e2e.js` passes `-XX:+UseSerialGC` to every
program unless a `--java-opt` picks another collector; it runs with `-cp`,
where the manifest does not apply, so it also passes
`--enable-native-access=ALL-UNNAMED`.

The exit status is the one the program sets (0 by default), 1 after a crash or
`Debug.todo`, 2 after a stack overflow and 3 after an internal error in the
Java runtime, which also prints a Java stack trace.

## Running the tests

### The E2E tiers

The E2E runner runs the language corpus's whole-program tests on the JVM with
their own `-- CHECK:`, `-- EXIT:` and process directives. `test/jvm/manifest.tsv`
puts every test in a tier by its suite:

| Tier | Tests | What |
|---|---|---|
| `e2e` | 1,921 (1,691 that run a program, 230 `COMPILE-ERROR`) | the 22 suites the native `test` binary registers |
| `stress` | 115 | `stress-elm`, at reduced size (`-n 10 -m 50`, seed 1) |
| `out` | 136 | `elm-bugs`, `elm-bug-fixes` and the `conformance` scripts, which no native runner runs either |

```bash
cmake --build build --target jvm-e2e-full      # tier e2e
cmake --build build --target jvm-e2e-stress    # tier stress
cmake --build build --target jvm-e2e           # phase 1's gate G1 only (961 tests)
cmake --build build --target jvm-e2e-compile   # compile tiers e2e and stress only (what is stale, resumable)
```

On 2026-12-15, tier `e2e` passed 1,912 tests and skipped 9 (see "Skipped
tests" below), with none failing and all 33 `-- BOXES:` tests within
their bound (see "Counting boxes"). Tier `stress` passed all 115. Both ran
with `--strings-check`, and no program used a `java.lang.String` as an Elm
value. A cold run of
tier `e2e` compiles about 2,000 programs with the JavaScript-hosted compiler
first, so the first run is long and later runs recompile only what changed.

For each test the runner compiles the program under the profile in a shadow
tree (`build/test-jvm/`, with its own `ECO_HOME`), lowers it with `eco-jvmc`,
runs it with `java -Xverify:all -XX:+UseSerialGC`, and matches the output and
exit status. `-Xverify:all` makes the JVM verify every class, and the serial
collector keeps the heap
close to the live data (see "Running one program by hand"). The runner starts
an HTTP, HTTPS and proxy test server in process and exports
`ECO_TEST_HTTP_URL`, `ECO_TEST_HTTPS_URL`, `ECO_TEST_PROXY_URL` and
`CURL_CA_BUNDLE` to the programs, gives each program a free `ECO_TEST_PORT`,
and puts the Java port hosts (`test/jvm/hosts/`) on the class path.

A test is recompiled when its source, its suite's `elm.json`, helper modules
or local packages (`eco-kernel`, `system-kernel`,
`experimental-kernel`), the profile or the compiler changed. The result,
including a compile failure, is cached in `build/test-jvm/corpus/jvm/<suite>/`
(`<Test>.mlir` and `<Test>.status`). A compile that failed for a reason outside
those inputs stays failed until one of them changes: delete the test's
`.status` file to retry it.

A whole-tier run writes `build/test-jvm/report.tsv` with a per-suite table
(`report.suites.tsv`), failure buckets (`report.buckets.txt`) and a kernel
census (`report.kernels.tsv`: every kernel the programs declare, checked
against the runtime jar). Any narrower selection writes its report and logs
into its own directory, `build/test-jvm/runs/<selection>-<time>-<pid>/`, so
runs can go on at the same time.

Useful options of `run-jvm-e2e.js` (`--help` lists them all):

| Option | Meaning |
|---|---|
| `--tier e2e\|stress\|out\|all` | Select a tier |
| `--suite <s>[,<s>...]` | Only these suites |
| `--gate G1\|G2` | Phase 1's gates (the default when neither `--tier` nor `--suite` is given) |
| `--filter <s>[,<s>...]` | Only tests whose `<suite>/<Test>` contains one of the substrings (default `$TEST_FILTER`) |
| `--list` | Print the selection and a per-suite table, then exit |
| `--jobs <n>`, `--compile-jobs <n>` | Tests run at once (default 6), compiles at once (default the same, at most 8) |
| `--compile-only`, `--no-compile` | Only compile what is stale / never compile |
| `--stress-flags n=10,m=50,seed=1` | The stress tier's flags record |
| `--timeout <s>` | Time limit for one program's run (default 60) |
| `--baseline <report>` | Print regressions and fixes against an earlier report |
| `--classpath-prepend <dir>` | Put classes before the runtime jar, to try kernel changes without rebuilding it |
| `--java-opt <opt>` | An extra JVM option (repeatable); a collector option replaces `-XX:+UseSerialGC` |
| `--no-native-access`, `--no-hosts` | Run without the native-access grant / without the port hosts |
| `--keep` | Keep the logs and work directories of passing tests too |
| `--self-test` | Check the directive parser and matcher, and parse every selected test |
| `--no-enforce-boxes` | Report `-- BOXES:` results without failing tests (see "Counting boxes") |
| `--box-census`, `--box-forbid` | Run every selected test under the box census / in forbid mode |
| `--no-kernel-twins` | Lower without the kernel twin table, to compare |
| `--strings-check[=log]` | Run every program with `-Deco.strings.check` and its own record file; a test that uses a `java.lang.String` as an Elm value fails, class `strings` |

`TEST_FILTER` also works through the targets:

```bash
TEST_FILTER=SocketTls cmake --build build --target jvm-e2e-full
```

### Counting boxes

Natively no program boxes an Int, Float or Char (invariant REP_BOX_002), and
tests carrying `-- BOXES: n` check it. On the JVM the box census agent
(`test/jvm/tools/boxcensus/README.md`, target `jvm-box-census`) counts every box a
program makes, in generated code, the runtime and the kernels, by site and
cause, without changing its output:

```bash
cmake --build build --target jvm-box-census
java -javaagent:build/jvm/eco-box-census.jar=census=out.tsv \
    -cp build/jvm/eco-runtime.jar:main.jar eco.program.Main    # out.tsv: one row per site
node test/scripts/run-jvm-e2e.js --tier e2e --box-census       # the whole tier, by test, cause and site
```

The E2E runner runs every `-- BOXES: n` test under the agent and fails it when
it makes more than n boxes **outside the allow-list**
(`test/jvm/box-allowlist.md`). This is where the JVM differs
from native: natively the bound is absolute and every box counts; on the JVM
the boxes of four causes that have no typed form there are not counted:

| Cause | What |
|---|---|
| W1 | records and constructors over 125 slots, functions over 255 parameter slots (generic objects, one `Object[]` argument) |
| W3 | applying a closure stage of more than eight parameters (one `Object[]` of arguments) |
| U1 | a raw argument given to a closure whose stage takes more arguments than the call supplies: the partial application holds it boxed |
| K3 | a kernel applying a callback of three or more arguments at once (`Json.Decode.map3` to `map8`; `List.map3` to `map5` when the function takes three or more arguments in one stage) |

The summary prints each `-- BOXES:` test's count with and without the
allowed boxes and flags a test that passes only because of the allow-list.
Today that is one test, `elm/KernelCallOverAppliedTest`, which makes one
U1 box (its fold's accumulator is a function, so the step is under-applied
with a Char). `--no-enforce-boxes` reports without failing.

Forbid mode fails a test at its first box of any cause not on the list:

```bash
cmake --build build --target jvm-e2e-forbid        # tiers e2e and stress
node test/scripts/run-jvm-e2e.js --suite eco-elm --box-forbid
```

The static census counts box and unbox calls in generated code, by cause,
over the corpus and the compiler, and fails on a cause outside the list's
static block:

```bash
python3 test/scripts/jvm-box-census-static.py      # the corpus as last compiled, and the last bootstrap's compiler
```

The numbers, before and after the work that removed the boxes, are in
`design_docs/jvm-backend/README.md §6.4`.

### The `.mlir` fixtures

```bash
cmake --build build --target jvm-fixtures
node test/scripts/run-jvm-fixtures.js --list        # the manifest summary
node test/scripts/run-jvm-fixtures.js --self-test   # manifest completeness, matcher against the C++
```

`test/jvm/fixtures-manifest.tsv` classifies all 560 `.mlir` files under
`test/codegen`, `test/span-codegen`, `test/jvm/lowering`, `test/jvm/dialect`
and `test/max`. 243 run on the JVM and pass: 199 executable fixtures, each
printing what native `ecoc -emit=jit` prints, and 44 verifier-negative fixtures
that `eco-jvmc` must reject with the verifier's message. The other 317 are out
with a reason: 220 are native by construction (IR-shape checks, hand-written
`llvm.*`, native object layout, native tool flags, MAX graphs, round trips) or
run by the JVM's own lowering and dialect runners, and 97 need the span and
cursor model, which the JVM leaves out.
A new `.mlir` file needs a manifest row, or the self-test fails. See
[design_docs/jvm-backend/lowering.md §6](../design_docs/jvm-backend/lowering.md).

### Other JVM tests

`jvm-selftest` (the Java self-tests of the runtime and kernels),
`jvm-classfile-test` (the class-file writer), `jvm-lowering-test` (the
lowering's own fixtures) and `jvm-dialect-test` (the `jvm` dialect: verifier,
emitter, `jvm-stackify`, `jvm-peephole`, the conversion's SSA form).
Among the self-tests, `EStrOracleTest` checks every String operation against
`java.lang.String` over all String forms, `EStrsTest` the String thresholds and
hash (against the JDK's `CRC32C`), `StrCheckTest` the String check mode,
`HashOpsTest` the typed hash helpers against the value-hash walker, and
`StructuralAgreementTest` the structural equality and ordering against the
walker they replaced, on random values, `StringSearchTest` the String search
paths against a plain search, `ListBuilderTest` and `ChunkEquivTest` every
list operation over cells and over chunk views of random splits, and
`SpanBytesTest` the fused Bytes encoder helpers against the unfused encoder.
The E2E tiers also run in forced-chunk mode (`--java-opt
-Deco.lists.forceChunks=true`), where every test must still pass.
`test/scripts/jvm-check-kernel-abi.sh` checks that the Java kernels have every
kernel method a census declares, with the descriptor `eco-jvmc` will call
(build `jvm-runtime` first). `test/scripts/jvm-check-kernel-table.py` checks
the `Eco_Kernel_` module table (`JvmSymbols.cpp`, a row per package
`eco.kernel.{eco,system,experimental}`) against the modules each library imports,
against its two script copies and against the jar. These source checks run by hand:

```bash
bash test/scripts/check-jvm-shape-access.sh        # no Java code outside the shape classes builds a shape or reads its fields
bash test/scripts/check-jvm-array-access.sh        # no Java code outside JsArrays and the JsArray kernel casts an array
bash test/scripts/check-jvm-cons-tail-writes.sh    # a cell's tail is written only by the runtime's list builders (JVM_REP_010)
bash test/scripts/check-jvm-chunk-views.sh        # no exact-class test of a list cell; chunk views made only in Shapes (JVM_LIST_003)
python3 runtime/jvm/tools/gen_shapes.py --check    # the generated shape classes are current
bash test/scripts/jvm-check-projection-layouts.sh build/test-jvm/corpus/jvm   # every projection in the corpus carries `layout`
bash test/scripts/check-jvm-kernel-boxing.sh       # a report: every box site in the runtime jar, with its cause
```

`jvm-check-kernel-abi.sh` also checks every row of the kernel twin table
against the runtime jar.

None of the JVM test targets is part of `check` or `full`, and continuous
integration runs none of them. Configuring with `-DECO_FULL_JVM=ON` makes
`full` also run `run-jar-output-tests` and `jvm-e2e-full`.

To rebuild the phase-1 corpus, manifest and operation census from scratch, see
[design_docs/jvm-backend/README.md §5.6](../design_docs/jvm-backend/README.md).

## The compiler on the JVM (bootstrap)

The compiler itself runs on the JVM: compiled under the profile and lowered
by `eco-jvmc`, it is a jar that compiles Elm programs, including itself. The
self-build checks that the JVM-hosted compiler writes exactly what the
JavaScript-hosted one writes:

| Target | What it does |
|---|---|
| `eco-compiler-jvm-mlir` | J1a: `guida.js` compiles the compiler under the profile: M1, `build/compiler/build-jvm/bin/eco-compiler-jvm.mlir` |
| `eco-jar` | J1b: `eco-jvmc` M1 to `eco-compiler.jar` |
| `jvm-bootstrap-smoke` | That jar and `guida.js` compile the tests in `test/jvm/bootstrap-smoke.tsv`, under the default configuration and the profile; every output must be byte-identical |
| `eco-compiler-jvm-stage2` | J2: the jar, on the JVM, compiles the compiler: M2 `eco-compiler-jvm-2.mlir`, which `eco-jvmc` lowers to `eco-compiler-2.jar`; and once more with `--output=eco-compiler-3.jar`, the jar output kind |
| `jvm-bootstrap` (alias `bootstrap-jvm`) | Requires M1 == M2 and the three jars equal, byte for byte |

```bash
cmake --build build --target jvm-bootstrap
```

None of them is in `ALL` or `full`. The work is done by
`test/scripts/jvm-bootstrap.sh` (steps `stage1`, `jar1`, `smoke`, `stage2`, `stage2jar`,
`verify`), which can also run by hand. Each self-compile starts cold, in its
own project directory with its own `ECO_HOME` seeded from `~/.eco/0.3.0`
(set `ECO_SEED` to use another), and with the environment cleared except
`HOME`, `PATH` and `ECO_HOME`. The seeded `registry.dat` is touched just before
each compile, so the compiler does not refresh it from the package server;
the seed must therefore hold every package the compiler depends on. Wall time
and peak memory go to `build/compiler/build-jvm/bin/timing-j1.txt`,
`timing-j2.txt` and `timing-j2jar.txt`. On a 2026 x86-64 machine J1a takes about 9 minutes and each JVM-hosted
self-compile about 1.5 minutes. Each self-compile needs about 10 GB of memory; on a shared
machine set `HEAVY_LOCK=<file>` so they run one at a time under `flock`.

To run the jar by hand:

```bash
java -Xmx14g -XX:-DontCompileHugeMethods --enable-native-access=ALL-UNNAMED \
    -jar build/compiler/build-jvm/bin/eco-compiler.jar make src/Main.elm --output=app.jar
```

A `.jar` output runs `eco-jvmc`: set `ECO_JVMC` (and `ECO_JVM_RUNTIME_JAR` if
the runtime jar is not found beside it) when it is not on `PATH`. An `.mlir`
output needs neither.

`-XX:-DontCompileHugeMethods` lets HotSpot compile the compiler's methods
over 8,000 bytes of bytecode, some of them on hot paths; without it they stay
interpreted. `--enable-native-access=ALL-UNNAMED` is for the POSIX calls of
the file-system and process kernels.

## Limitations

- `eco make --output=x.jar` is tested from the JavaScript-hosted compiler
  and a native `eco`. Only the experimental `eco-jvm` bundle installs the jar
  (`lib/eco-runtime/jvm/eco-runtime.jar`; "The static bundle with JVM output"
  above); the release bundle does not.
- Built and tested on Linux x86-64. The JDK is also pinned for Linux aarch64,
  macOS arm64 and Windows x64, but the backend is not tested there, and
  the `jvm-e2e*` targets do not exist on Windows. The kernels make no native
  calls, so a jar runs on any of them; what reads Linux's `/proc`
  (`isatty`, `GC.report`'s RSS, the environment's order) falls back to the
  JDK there, and the rest degrades without crashing: no terminal size or
  raw mode without `stty`, no signal listeners the JVM refuses (WINCH and
  HUP on Windows), `stat` and file modes fail with an error on Windows
  (no `unix` attribute view), and Unix peer credentials come back empty.
- A program may still box an Int, Float or Char where the JVM has no typed
  form (the four causes in "Counting boxes"); natively it never does. A
  layout over 125 slots stays boxed. Each test starts a fresh JVM, and no
  class-data-sharing or AOT cache is shipped.
- A function whose method would exceed the JVM's 64 KB code limit is an
  `eco-jvmc` error; methods are not split. One test outside the native
  runner's suites hits it (`elm-bug-fixes/CompilerIssue2281LongLineListTest`, a
  22,000-element list literal: 220,020 bytes).
- elm/bytes decoding is not fused on the JVM (the profile sets
  `bytesFusion.decode` to false), and the span and cursor fixtures do not run.
- A port payload or flags value of some types cannot cross as JSON on the
  JVM: `PortJson` refuses to build Dict, Set, Array and Dynamic values from
  JSON, and flags of type Array, `Json.Value`, Bytes or Dynamic are refused.
  Values sent between Elm and a Java host directly are not affected.
- Manager dispatch order follows the native `build` preset (libstdc++). A
  native `release` build (libc++) may interleave the output of several effect
  managers differently; the JVM does not model that order.

### Skipped tests

A test that pins behaviour the JVM backend cannot have carries a
`-- SKIP-JVM: <reason>` line. The reason is mandatory, only the JVM runner
reads the line (the native, JavaScript and stock-Elm runners ignore it), and
the runner reports the test as SKIP with class `skip-jvm`. Eight tests have one:

| Test | Reason |
|---|---|
| `test/eco-divergence/PortBytesLentTest` | host-lent buffers and their release after collection (HEAP_097); the JVM heap has no lending or deterministic release |
| `test/eco-divergence/PortDirectBuildNamedTest` | the stale-read refusal needs a moving collector forced inside a direct build (`ECO_VALUE_STALE`); JVM values do not move |
| `test/eco-divergence/PortDirectBuildNoCfiTest` | the native stack walk past a frame without unwind information (HEAP_096) |
| `test/eco-system/HashIdentityTest` | its `values` line pins hashes of the native default representation (tagged unions, nullable `Maybe`), which the JVM profile turns off |
| `test/eco-system/HashIdentityGenericTest` | the same |
| `test/eco-system/ProcessKillExitedRunTest` | the JDK drains and closes a child's pipes when it exits within milliseconds, so the run completes before the kill |
| `test/eco-system/ProcessRunEnvReplaceOrderTest` | the child's environment is in the JDK's order |
| `test/eco-system/ProcessRunSignalledTest` | the JDK reports a death by signal n as exit 128+n |

The runner also skips `elm-compile-errors/PortProblemCharPayloadTest`, a
`-- JS-ONLY:` test, as the native runners do.

### Differences from native

Some behaviour differs from the native targets because the JVM cannot
reproduce it. Each difference is documented at the code and listed, with the
file, in the "Documented differences from native" table of
[the theory page](../design_docs/theory/backend/jvm-backend.md). The ones a
program is most likely to notice:

- **Diagnostics:** `GC.report` gives the JVM's figures (most fields 0), a
  crash backtrace has no frames, a stack overflow exits 2 with a message
  naming `-Deco.stack.mb`, and an internal error exits 3 with a Java stack
  trace.
- **Process:** `applicationPath` and `argv` name the program's jar, not
  `/proc/self/exe`. errno texts are always glibc's. A child process is
  started with the JDK's `ProcessBuilder`: a detached child gets no new
  session, a signal the JVM inherited as ignored stays ignored in the child,
  a death by signal n is reported as exit 128+n, the child's environment is
  in the JDK's order, and a child that exits within milliseconds has its
  output cut at its exit (a background grandchild's later output is lost).
  Terminal size and raw mode go through the `stty` program. Process ids printed as `<process:N>` may be numbered differently.
- **Files:** `fstat`, `fchmod`, `fchown` and `futimes` act on the path the
  handle was opened with. File watching polls once a second instead of using
  inotify. Reads over about 2 GiB fail early (the JVM's array limit).
  Encoding Bytes over 2 GiB is refused.
- **Network:** the peer pid of a Unix socket is known only when the peer is
  the program itself, `IPV6_V6ONLY` is ignored (IPv6 sockets are dual-stack),
  every DNS failure is `ENOTFOUND`, the default multicast interface is
  emulated, and TLS errors that JSSE reports with no unambiguous OpenSSL reason
  are "handshake failure".
- **HTTP:** the HTTP client speaks HTTP/1.1 only, decodes gzip and deflate but
  not brotli or zstd, and opens a new connection for each redirect. The HTTP/2
  server's header compression bytes differ from nghttp2's (the headers do not).
  WebSocket compression with a small window differs in bytes, and WebSocket
  over HTTP/2 reports its own protocol error texts.
- **Time and regex:** intervals with the same delay started together start in
  subscription order; a `TZ` with no DST rules uses glibc's built-in rules
  (no `posixrules` file); the regex search follows the x86-64 build.
- **Numbers and identity:** `sin`, `cos` and the other transcendental
  functions may differ in the last bit, two lambdas with identical bodies are
  different closures (native may merge them), and the comparator of the `List.sortBy`/`sortWith` kernels is
  called in a different sequence (same result).
