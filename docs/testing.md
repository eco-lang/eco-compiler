# Testing

All targets below are invoked as `cmake --build build --target <name>` against
a tree configured with the `build` preset (see [building.md](building.md)).

## 1. Elm compiler tests (`elm-tests`)

The Elm-side unit tests for the compiler, run via `elm-test-rs`. They cover the
front end (parse, canonicalize, type), the middle end (local and global
optimization, monomorphization) and MLIR generation (`compiler/tests/`):

```bash
cmake --build build --target elm-tests
```

The target shells out to the CMake-fetched `elm-test-rs` binary against the
build-tree shadow root. To run it manually with custom flags (e.g. higher fuzz,
a specific test file):

```bash
PATH="$PWD/build/toolchain/bin:$PATH" \
    build/toolchain/bin/elm-test-rs \
        --project build/compiler/build-xhr \
        --fuzz 1
```

`elm-test-rs` discovers the `elm` compiler via `PATH`, hence the prefix.

`eco-system-elm-tests` runs the pure-Elm tests of the `eco/system` package
(`system-kernel/tests`) the same way.

## 2. End-to-end tests (`full` / `check`)

The E2E suite covers the C++ runtime (GC, allocator, kernel ops), MLIR codegen,
and Elm end-to-end tests (compile Elm → MLIR → JIT), including the `eco/system`
suite (`test/eco-system`) and the elm-explorations suites: `test/elm-explorations`
(plain programs over the `elm-explorations/*` packages, whose expected output is
recorded from stock Elm 0.19.1 with `node test/scripts/run-elm-e2e.js --project
elm-explorations --record <Test>`) and `test/eco-elm-explorations` (eco-specific
programs, with `eco/system` and `eco/experimental`). The native JIT and AOT, the
JVM and the JS target run both; stock Elm runs `test/elm-explorations`. Their
packages are downloaded on first use, so the first run needs the network.

`check` and `full` first run static source checks
(`test/scripts/check-root-bounded.py`, `check-large-body-access.sh`, and for
`full` also `check-kernel-homes.sh`). `full` then also builds and runs
`eco-system-core-test`, compiles the `eco-system-examples`, and (except on
Windows) runs `run-js-e2e`, the eco-system suite on the JS target.

```bash
# Full clean rebuild + run E2E tests — use after compiler changes.
cmake --build build --target full

# Incremental build + run E2E tests.
cmake --build build --target check

# Run the E2E tests without rebuilding.
cmake --build build --target run-tests
```

> Prefer `full` after any Elm/MLIR change: it cleans first, so it never
> consumes stale `.mlir` files. Reserve `check` for changes that are purely
> C++ with no MLIR regeneration.

Filter by test name with `TEST_FILTER`:

```bash
TEST_FILTER=elm cmake --build build --target check
TEST_FILTER=String cmake --build build --target run-tests
```

The underlying test binary can also be run directly for finer control:

```bash
./build/test/test                       # Run all tests
./build/test/test --filter elm          # Filter by name
./build/test/test -n 1000               # 1000 property-test iterations
./build/test/test --seed 42             # Reproducible run
./build/test/test --list                # List tests without running
```

### AOT and MLIR-equivalence suites

- `run-aot-e2e` — the same E2E tests ahead-of-time: compile via Stage 3's
  `eco-boot-2.js`, lower with `eco-boot-native` to a native binary, run it and
  check stdout against `-- CHECK:` directives (Gate B of the bootstrap).
- `run-mlir-equivalence` — compare Stage 2 and Stage 6 MLIR output.
- `run-js-e2e` — the eco-system, elm-conformance, elm-explorations and
  eco-elm-explorations E2E tests compiled to JS with Stage 1 and run under node
  (`TEST_FILTER` takes comma-separated substrings of `<project>/<Test>`).
- `type-descs-oracle` — local only, not in `check` or `full` (about 3 minutes):
  `test/scripts/check-type-descs-oracle.sh` compiles the ~100 Debug, Dynamic,
  Json.Auto, port and flags programs of
  `test/scripts/type-descs-oracle-programs.txt` with `names.typeDescs` off and
  on and requires the same registered type graph and the same output under the
  JIT (plus the `ECO_TYPE_DESCS=table` fallback), as executables, under the
  port host and on the JVM (`ORACLE_MODES`, `ORACLE_FILTER`, `ORACLE_ECO`).

## 3. Stress tests (`stress`)

The stress suite runs longer-lived Elm programs that exercise the runtime and
GC under sustained load. It lives in a separate binary (`stress-test`) so its
high iteration counts don't slow the normal `check` cycle.

```bash
# Build + run the full stress suite.
cmake --build build --target stress

# Build only the stress binary (faster than a full rebuild).
cmake --build build --target stress-test
```

Run the binary directly to scale or filter the work:

```bash
./build/test/stress-test                              # Defaults
./build/test/stress-test -n 500 -m 200                # numLoops / maxSize knobs
./build/test/stress-test --filter ListReverseStressTest -n 1000
./build/test/stress-test --list                       # List stress programs
./build/test/stress-test --timeout 5m                 # Per-suite wall-clock budget
./build/test/stress-test --seed 42                    # Reproducible run
```

Stress programs that opt in to parameterization use the shared `StressHarness`
module (`test/stress-elm/src/StressHarness.elm`): `-n` sets `numLoops` (outer
iteration count), `-m` sets `maxSize` (a secondary size knob, e.g. list/array
length), and `--timeout` is threaded through as `timeoutMs` so a harness-based
program can bail from its inner loop once the budget is exhausted.

## 4. GC concurrency verification

These are not part of `check` or `full`; see `test/tla/README.md` and
[build-targets.md](build-targets.md#verification-targets).

- `tla-canary` (in ALL) — warns (fails with `ECO_TLA_CANARY_STRICT=ON`) when
  GC code pinned by `test/tla/manifest.txt` changes before every model it names
  has an `AUDIT.md` verdict for the new code (the rule: `test/tla/README.md` "The canary").
- `tla-check` / `tla-check-deep` / `tla-trace` — run the TLA+ models under
  `test/tla/` (quick and deep tiers) and trace validation; need Java and
  tla2tools.jar.
- `genmc-check` — the weak-memory drivers under `test/genmc/`; needs the
  GenMC image (see [building.md](building.md)).
- `register-guards` / `register-guards-stress` — the code guards for the GC
  concurrency register, including the fork and TSan arms (`fork-det`,
  `tsan-det`).
- TSan tiers — `test/gc-heap-tsan/` and `test/gc-helper-tsan/` are standalone
  g++ projects that run the allocator under ThreadSanitizer; their headers give
  the build commands.

## 5. Conformance scripts

`test/conformance/h2spec.sh` (HTTP/2) and `test/conformance/autobahn.sh`
(WebSocket) score eco/system's servers against upstream conformance suites and
compare with a baseline. They are local-only (never run in CI) and download
their tools under `/tmp`.

## 6. Bootstrap test gates

The bootstrap pipeline has two built-in E2E gates that fail-fast on backend
regressions: **Gate A** runs the JIT E2E suite after Stage 1, and **Gate B**
runs the AOT E2E suite after the JS fixed point. Either gate's failure pins the
regression to the stages before it, before further self-compile cycles burn.

See [bootstrap.md](bootstrap.md) for where the gates sit in the chain and the
commands that drive them.

## 7. JVM backend tests

The JVM backend ([jvm-backend.md](jvm-backend.md)) runs the same corpus on a
second target, with its own runners. None of them is part of `check` or
`full` (unless `full` is configured with `-DECO_FULL_JVM=ON`) or of CI. The
JVM gates mirror the native ones:

```bash
cmake --build build --target check-jvm        # the fast JVM tests (kernel table and ABI, class files, dialect, lowering, self-tests, fixtures)
cmake --build build --target full-jvm         # rebuild Stage 1, check-jvm, jvm-e2e-full, jvm-e2e-stress, run-jar-output-tests
cmake --build build --target bootstrap-jvm    # the compiler's self-build on the JVM (M1 == M2, jar1 == jar2 == jar3)
```

They also run in a tree without the native backend (`cmake --preset jvm`,
then `--build build-jvm`). The single runners:

```bash
cmake --build build --target jvm-e2e-full     # E2E tier e2e: the 22 registered suites, 1,921 tests
cmake --build build --target jvm-e2e-stress   # stress-elm (115) at -n 10 -m 50
cmake --build build --target jvm-fixtures     # the .mlir fixtures that can run on the JVM (243 of 560)
cmake --build build --target jvm-selftest     # Java self-tests of the runtime and kernels
cmake --build build --target jvm-e2e-forbid   # tiers e2e and stress, failing on a box outside the allow-list
cmake --build build --target run-jar-output-tests   # eco make --output=x.jar
```

The E2E runner is `test/scripts/run-jvm-e2e.js` (`--tier`, `--suite`,
`--filter`/`TEST_FILTER`, `--list`, `--help`). It reads the same directives
through its own port of `test/CheckPatterns.hpp`, plus `-- SKIP-JVM: <reason>`,
which only it reads. It runs every `-- BOXES: n` test under the JVM box census
and enforces the bound, with one difference from native: boxes of four causes
with no typed form on the JVM (`test/jvm/box-allowlist.md`) are
not counted ([jvm-backend.md](jvm-backend.md), "Counting boxes"). The fixture runner is `test/scripts/run-jvm-fixtures.js`;
its manifest `test/jvm/fixtures-manifest.tsv` must have a row for every
`.mlir` file (`--self-test` checks it).

`--strings-check` runs every selected program with the String check mode on
(`-Deco.strings.check`, see `design_docs/jvm-backend/strings-bytes-lists.md §1`): a program
that uses a `java.lang.String` as an Elm value fails with class `strings`, and
the summary and `<report>.strings.tsv` list the sites. The phase gates run the
`e2e` and `stress` tiers with it:

```bash
node test/scripts/run-jvm-e2e.js --tier e2e --strings-check --box-census
```

`jvm-lowering-test`, `jvm-dialect-test` and `jvm-classfile-test` run the JVM
lowering's own fixtures. Among the `jvm-selftest` programs, `EStrOracleTest`
checks every String operation against `java.lang.String` over all String forms,
`StructuralAgreementTest` checks structural equality and ordering against the
walker they replaced on random values, and `HashOpsTest` checks the typed hash
helpers against the value-hash walker. Five guards run by hand and must pass
before a JVM change lands: `test/scripts/check-jvm-shape-access.sh` (no Java
code outside the shape classes builds a shape or reads its fields),
`test/scripts/check-jvm-array-access.sh` (no Java code outside `JsArrays` and
the JsArray kernel casts an array) and `test/scripts/check-jvm-cons-tail-writes.sh`
(a list cell's tail is written only by the runtime's forward list builders,
JVM_REP_010) and `test/scripts/check-jvm-chunk-views.sh` (no exact-class test of a
list cell, chunk views made only through `Shapes`, JVM_LIST_003) and
`test/scripts/check-jvm-no-ffm.sh` (no class built from the Java sources makes a native call: no FFM, no JNI,
no `Module.isNativeAccessEnabled`, no `@SuppressWarnings("restricted")`, JVM_IO_003); [jvm-backend.md](jvm-backend.md), "Other JVM tests", lists the
rest.

## 8. `eco test`

`eco test <args>` runs eco-test (`eco-test/`, [eco-test/README.md](../eco-test/README.md)): the tests of an Elm
project, with elm-test-rs's command line and reports, on native, JVM (`--target jvm`) or node (`--target js`)
workers. A user runs it in the project:

```bash
eco test                                  # every module under tests/, native workers
eco test --target jvm --report junit > results.xml
eco test init                             # add elm-explorations/test and a first tests/Tests.elm
```

Its own tests:

```bash
cmake --build build --target eco-test-unit && build/eco-test/eco-test-unit [filter]   # C++ unit tests (fake workers)
python3 eco-test/tests/worker/run-worker-tests.py --backend native|jvm|js            # the worker protocol
python3 eco-test/tests/supervisor/run-supervisor-tests.py                             # crashes, timeouts, signals
cmake --build build --target eco-test-compat       # the compatibility corpus, native workers
cmake --build build --target eco-test-compat-js    # the same, node workers
cmake --build build --target eco-test-compat-jvm   # the same, JVM workers
cmake --build build --target eco-elm-tests         # the compiler's own suite under eco-test, natively (slow)
```

**The compatibility corpus** (`eco-test/tests/compat/`, `compare.py`) is one small application per behaviour:
passing, failing (every kind of `Expect` failure), todo, skip, only, invalid tests, no tests, `--filter`, fuzz tests
that pass and that fail, distributions, `Debug.log`, a crash, a timeout, `Test.Html`, an `IndexedSuite` and
duplicate labels across roots. For each project it runs elm-test-rs 3.0.1 and eco-test on copies under
`/tmp/eco-test-compat-<pid>/` with `--report json --seed 1234 --fuzz 20 --workers 2` and compares outcomes, not
events: each test's outcome (pass, fail or todo) by its label path, the counts (`testCompleted` events, `passed`,
`failed`, todos, whether `autoFail` is set) and the exit codes. A crash is a failure on both sides, and a fuzz
failure is a failure whatever input found it (native and JVM workers draw other inputs: ruling M2). `timeout` has no
elm-test-rs run (it would never end); its `compat.json` states the exit code and counts eco-test must give. The
entry `tensor` runs `test/eco-elm-explorations/tests/TensorProps.elm` on eco-test alone. `TEST_FILTER`
(comma-separated substrings of project names, as for `run-js-e2e`) selects projects:

```bash
TEST_FILTER=fuzz,crash cmake --build build --target eco-test-compat 2>&1 | tee /tmp/test_output.txt
```

The `eco-test-compat*` targets use the native `eco`, so building one builds the bootstrap when it is stale. `full`
runs the corpus on native and node workers, and `full-jvm` on JVM workers, with
`eco-test/tests/supervisor/stage1-eco.sh` as the compiler instead (Stage 1 plus `eco-boot-native` or `eco-jvmc`),
so that neither starts the bootstrap. Nothing in eco-test's tests compares its output with elm-test-rs's byte for byte
or replays recorded worker files: `eco-test-unit` plays the report fixture (`eco-test/tests/unit/fixture/`) through
every reporter with a fake worker and checks facts of each report (JSON that parses with elm-test-rs's fields,
well-formed JUnit XML, the Exercism fields, the console's totals and failures), and
`eco-test/tests/supervisor/run-supervisor-tests.py --only reports` does the same with real workers.

**Scale.** `eco-test/tests/scale/gen.py DIR --indexed N | --plain N` writes a project of N tests whose source does
not grow with N; `eco-test/tests/scale/run-scale.sh` builds and runs indexed 10^6, 10^7, 10^8 and plain 10^6 and
prints the wall time, the supervisor's and the largest worker's peak RSS (`summary.json` `supervisorPeakRssKb`,
`workersPeakRssKb`) and the pass bars. It is a measurement, run by hand on an idle machine, not a gate; the
numbers are kept, with the machine named, in
`plans/eco-0.3.0-elm-explorations-12-eco-test-compat-scale-backends.md` ("Measurements").
`ECO_TEST_SCALE=1 build/eco-test/eco-test-unit scale:` runs the supervisor alone at 10^8 tests with fake workers.

**`eco-elm-tests`** runs the compiler's suite (`compiler/tests`) natively under eco-test, in its own project
`build/compiler/build-eco-tests` (the native compiler's dependencies plus `elm-explorations/test`; `tests/`
holds copies of `compiler/tests`). `System/IOErrorTest.elm` is left out: it imports `FileSystem.Internal`, which eco/system
does not expose (ruling M10). Its counts are compared with `elm-tests`' minus that file's 3 tests. The suite runs
in chunks (`test/scripts/run-eco-elm-tests.py`), one eco-test run and one native runner per chunk: a runner of the
whole suite is a 134 MB MLIR module whose lowering does not fit in 12.5 GB. The modules that import the test-program
catalogue (`SourceIR.Suite.StandardTestSuites` and the other `SourceIR.*Cases` lists) go at most
`ECO_ELM_TESTS_HEAVY_PER_CHUNK` (default 15) to a chunk; the others go in one chunk for `Compiler/`, one for
`SourceIR/` and one for the rest. The script prints each chunk's counts and the totals, and the labels of every test
that did not pass. Each chunk compiles the compiler and a part of its tests natively in optimized mode, so the
target is slow (eleven native builds). Every test is expected to pass on both hosts: a test whose expected result
holds only on the JavaScript host does not belong in the suite.
