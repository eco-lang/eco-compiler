# The JVM Backend

Eco can run a program that uses only elm/core on a Java virtual machine. The
compiler writes the program's eco-dialect MLIR under a JVM configuration
profile, a separate tool, `eco-jvmc`, lowers that MLIR to Java class files in
a jar, and the program runs on the pinned JDK 27 with Eco's Java runtime and
Java elm/core kernel.

The JVM backend is a standalone tool today. `eco make --output=x.jar` does not
use it: a name ending in `.jar` still gives a native executable. The design is
in [design_docs/theory/backend/jvm-backend.md](../design_docs/theory/backend/jvm-backend.md).

## What it runs

In scope:

- programs whose kernels are all elm/core (`Basics`, `Bitwise`, `Char`,
  `Debug`, `JsArray`, `List`, `Platform`, `Process`, `Scheduler`, `String`,
  `Utils`), with `main = Html.text ...` (only `Html.text` is supported, as a
  stub whose result is discarded);
- `Platform.worker` programs without ports, including flags, commands,
  subscriptions, tasks, processes and `Process.sleep`.

Out of scope: ports, elm/json, elm/bytes, elm/html beyond `Html.text`,
eco/system and the other eco packages, the bootstrap, and Windows and macOS
packaging. A program outside the scope fails visibly. `eco-jvmc` rejects any
kernel that is not an `Elm_Kernel_*` kernel, and an `Elm_Kernel_*` function
the Java kernel does not provide (elm/json's, a port registration) fails with
`NoSuchMethodError` when the call first runs.

## Building

The JVM targets exist when `ECO_JVM_BACKEND` is on, the default on Linux.
Configure with the standard preset:

```bash
cmake --preset build
```

None of the JVM targets is in `ALL`, and the JDK is downloaded only when one
of them is built. The pinned JDK is Eclipse Temurin `27.0.1.1+4`
(`deps/versions.env`, `JDK_*`). It is fetched and checked against its SHA-256
into `build/toolchain/jdk/`. To use an installed Java 27 JDK instead, configure
with `-DECO_JDK_HOME=<dir>` (or set `ECO_JDK_HOME`; the dev Docker image does).

| Target | What it does |
|---|---|
| `jvm-jdk` | Fetches the pinned JDK into `build/toolchain/jdk/` |
| `jvm-runtime` | Compiles `jvm/runtime/src` and `jvm/kernel/src` into `build/jvm/eco-runtime.jar` |
| `jvm-selftest` | Compiles and runs the Java self-tests in `jvm/test/` |
| `eco-jvmc` | Builds the lowering tool, `build/runtime/src/codegen/jvm/eco-jvmc` |
| `jvm-classfile-test` | Tests the C++ class-file and jar writer against the JDK |
| `jvm-lowering-test` | Lowers and runs the MLIR fixtures in `test/jvm/lowering/` |
| `jvm-e2e` | Runs the E2E gate G1 (see below) |

```bash
cmake --build build --target jvm-runtime eco-jvmc guida
```

`guida` is the JavaScript build of the compiler (`compiler/bin/index.js`
runs it), which is what compiles a program for the JVM.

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
| `-o <file.jar>` | The jar to write (its `Main-Class` is the program's main class) |
| `--classes-dir <dir>` | Also write the classes under this directory |
| `--main-class <name>` | The main class (default `eco.program.Main`) |
| `--class-path <cp>` | A `Class-Path` attribute for the jar's manifest, so that `java -jar` finds the runtime jar |
| `--emit-map <file>` | Write the symbol map: each MLIR function and the class and method it became |
| `--method-stats` | Print the class count and the five largest methods |

Run-time settings are Java system properties, given before the main class:

| Property | Meaning |
|---|---|
| `-Deco.stack.mb=<MiB>` | Stack of the thread that runs Elm (default 1024). A deep non-tail recursion that overflows it ends the program with exit status 2 and a message naming this property |
| `-Deco.flags=<json>` | A worker's flags, as JSON |
| `-Deco.flags.file=<path>` | A worker's flags, as JSON in a UTF-8 file |

The exit status is the one the program sets (0 by default), 1 after a crash or
`Debug.todo`, 2 after a stack overflow and 3 after an internal error in the
Java runtime, which also prints a Java stack trace.

## Running the tests

The E2E gate runs the language corpus's whole-program tests on the JVM with
their own `-- CHECK:` and `-- EXIT:` directives:

```bash
cmake --build build --target jvm-e2e
```

It runs gate G1 of `test/jvm/manifest.tsv`: 961 `Html.text` programs whose
kernels are all elm/core. Gate G2 holds 78 `Platform.worker` programs without
ports; the target does not take a gate, so run it directly:

```bash
node test/scripts/run-jvm-e2e.js --gate G2
```

For each test the runner compiles the program under the profile in a shadow
tree (`build/test-jvm/`, with its own `ECO_HOME`), lowers it with `eco-jvmc`,
runs it with `java -Xverify:all`, and matches the output and exit status. A
test is recompiled only when its source, its suite's `elm.json` or helper
modules, the profile or the compiler changed. It prints one line per test and
a summary, writes `build/test-jvm/report.tsv`, and keeps the logs of failing
tests under `build/test-jvm/logs/<suite>/<Test>/`.

Useful options of `run-jvm-e2e.js`:

| Option | Meaning |
|---|---|
| `--gate G1\|G2` | The manifest gate (default G1) |
| `--filter <s>[,<s>...]` | Only tests whose `<suite>/<Test>` contains one of the substrings (default `$TEST_FILTER`) |
| `--jobs <n>` | Tests lowered and run at once (default 6) |
| `--no-compile` | Use the MLIR already in the corpus; never run the Elm compiler |
| `--keep` | Keep the logs of passing tests too |
| `--list` | Print the selected tests and exit |
| `--timeout <s>` | Time limit for one program's run (default 60) |
| `--java-opt <opt>` | An extra JVM option, for example `--java-opt -Deco.stack.mb=2048` (repeatable) |
| `--self-test` | Check the directive parser and matcher, and parse every test of the gate |

`TEST_FILTER` also works through the target:

```bash
TEST_FILTER=AddTest cmake --build build --target jvm-e2e
```

`jvm-e2e` is not part of `check` or `full`, and continuous integration does not
run it. The other JVM test targets are `jvm-selftest`, `jvm-classfile-test` and
`jvm-lowering-test`. `test/scripts/jvm-check-kernel-abi.sh` checks that the
Java kernel has every kernel method the compiler emits, with the descriptor
`eco-jvmc` will call (build `jvm-runtime` first).

To rebuild the corpus, the manifest and the operation census from scratch, run
`test/scripts/jvm-compile-corpus.sh` (about 25 minutes); see
[design_docs/jvm-backend/census.md](../design_docs/jvm-backend/census.md).

## Limitations

- Not an output kind of `eco make`; compile, lower and run as above.
- elm/core programs only (plus the `Html.text` stub), and workers without
  ports.
- No performance work: every heap field is boxed, every closure call goes
  through one generic apply, and each test starts a fresh JVM.
- A function whose method would exceed the JVM's 64 KB code limit is an
  `eco-jvmc` error; methods are not split. No program in the test corpus
  comes close (the largest is about 55 KB).
- Some behaviour differs from the native targets where no test pins it, such
  as last-bit differences in `sin`, `cos` and other transcendental functions,
  the identity of identical lambdas under `==`, the numbering of process ids
  and the wording of flags errors. The theory page lists them.
- Built and tested on Linux x86-64. The JDK is also pinned for Linux aarch64,
  macOS arm64 and Windows x64, but the backend is not tested there, and the
  `jvm-e2e` target does not exist on Windows.
