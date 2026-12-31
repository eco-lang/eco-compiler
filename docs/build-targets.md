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
| `full` | `clean` + rebuild + run E2E tests (and the JS E2E, the eco-test compatibility corpus on native and node workers, ...) |
| `run-aot-e2e` | Build + run the AOT E2E suite (compile Elm → MLIR → native ELF → run) |
| `run-mlir-equivalence` | Build mlir-equivalence + run Stage 2 vs Stage 6 MLIR diff |
| `mlir-timing-report` | Emit an MLIR compile-timing report |
| `elm-tests` | Run the Elm-side compiler tests (front, middle and MLIR-generation stages) via `elm-test-rs` |
| `run-js-e2e` | Run the eco-system, elm-conformance, elm-explorations and eco-elm-explorations E2E suites on the JS target (Stage 1 `guida.js` + node; not on Windows) |
| `run-compiler-io-tests` | Run the compiler's IO wrapper tests (`test/scripts/compiler-io.test.js`), `jar-output.test.js`, and the tests of which modules an incremental build may reuse (`incremental-check.test.js`, BUILD_001); Stage 1 + node; not on Windows; `full` runs it |
| `run-eco-run-front-tests` | `eco run` through Stage 1 up to the hand-over (which the JavaScript `eco` refuses), then the kept MLIR through `eco-run` (`test/scripts/eco-run-front.test.js`; not on Windows; `full` runs it) |
| `run-eco-run-cli-tests` | `eco run` through the bootstrapped native `eco` and `eco-run` (`test/scripts/check-eco-run-cli.sh`; not on Windows; `bootstrap` runs it last; `ECO_RUN_CLI_ECO=<path>` tests another `eco`) |
| `eco-system-elm-tests` | Run the pure-Elm `eco/system` tests (`system-kernel/tests`) via `elm-test-rs` |
| `eco-test-compat` | The eco-test compatibility corpus (`eco-test/tests/compat/compare.py --target native`): each project run under elm-test-rs 3.0.1 and eco-test, each test's outcome, the counts and the exit codes compared, plus the Tensor property suite; uses the native `eco` (so it builds the bootstrap when that is stale); `TEST_FILTER` selects projects; not on Windows. `full` runs the same script with Stage 1 as the compiler ([testing.md](testing.md) §8) |
| `eco-test-compat-js` | The same corpus on node workers (dev-mode `.js` runners); not on Windows |
| `eco-elm-tests` | The compiler's own elm-test suite under eco-test, natively (`build/compiler/build-eco-tests`, the native `eco`; minus `System/IOErrorTest.elm`, ruling M10), in chunks of one runner each (`test/scripts/run-eco-elm-tests.py`); slow, not part of `check` or `full`; `ECO_ELM_TESTS_WORKERS` (default 8) sets `--workers`, `ECO_ELM_TESTS_HEAVY_PER_CHUNK` (default 15) the chunk size |
| `eco-system-docs` | Build `system-kernel/docs.json` with stock elm (in ALL) |
| `eco-system-examples` | Compile (not run) the example programs and benchmarks against `eco/system` |
| `eco-glibc-runtime-tree` | Stage the glibc output-runtime archive tree for the bundle (only with `ECO_GLIBC_OUTPUT_RUNTIME`) |

## Verification targets

| Target | Purpose |
|---|---|
| `kernel-license-check` | Check the LSS_022 kernel license manifest (in ALL) |
| `kernel-visibility-check` | Check that every kernel function and effect manager has an entry in `Compiler.IR.Kernel.Visibility` (`test/scripts/check-kernel-visibility.py` and its test, `scripts/check-kernel-opaque.py`; MONO_032). In ALL, and `guida` is not built while it fails; `full` runs it again against the package cache. After a new version of an `elm` or `elm-explorations` package: `python3 test/scripts/check-kernel-visibility.py . --update ~/.eco/<version>/packages`, which rewrites `compiler/kernel-inventory.csv` |
| `tla-canary` | TLA+ model canary, rule in `test/tla/README.md` "The canary" (in ALL; warn mode unless `ECO_TLA_CANARY_STRICT=ON`) |
| `tla-check` / `tla-check-deep` | TLA+ models of the threaded GC, quick / deep tier (`test/tla/models.txt`; needs Java + tla2tools.jar) |
| `tla-trace` | TLA+ trace validation (`test/tla/traces.txt`) |
| `genmc-check` | Weak-memory drivers under GenMC (`test/genmc/`; needs the GenMC image) |
| `type-descs-oracle` | The type-descriptor oracle (`test/scripts/check-type-descs-oracle.sh`, CGEN_114/CGEN_115/HEAP_109): the ~100 Debug, Dynamic, Json.Auto, port and flags programs of `test/scripts/type-descs-oracle-programs.txt`, each compiled with `names.typeDescs` off and on (Stage 1, or `ORACLE_ECO=<native eco>`); the registered type graph (`ECO_DUMP_TYPE_GRAPH`) and the output must be equal under the JIT (and its `ECO_TYPE_DESCS=table` fallback), as executables, under `aot-port-host` and on the JVM. `ORACLE_MODES` (`jit aot host jvm`), `ORACLE_FILTER`, `JOBS`; work dir `build/test/type-descs-oracle/`. About 3 minutes; not run by `check` or `full`; not on Windows |
| `order-shuffle` | The order-shuffle gate (`test/scripts/check-order-shuffle.sh`, plans/incremental-front-end-03-order-free-output.md B1): every E2E program compiled to MLIR text (`--text-mlir`) by default and under each seed of `SHUFFLE_SEEDS` (default `1 2 51 1001 1002 1003`), which renumbers SpecIds and closures, reorders the lambda queue and makes the solver take its work items in another order (`test.shuffle` with `test.shuffleSolver`), and once with the probes that must change nothing; the outputs must be the same bytes (`test/scripts/order-shuffle-compare.py` classifies a difference) and the solver's stale-demand and tie counters 0 (`order-shuffle-counters.py`; plan 05 step M-1). `SHUFFLE_ECO=<native eco>` (Stage 1 otherwise), `SHUFFLE_SELF=1` adds the compiler's self-compile (8 GB, one variant at a time), `SHUFFLE_FILTER`, `SHUFFLE_ALLOW` (classes tolerated, default none), `JOBS`; work dir `build/test/order-shuffle/`. Not run by `check` or `full`; not on Windows |
| `unit-cache` | The gate of the MLIR fragment cache on disk (`test/scripts/check-unit-cache.py`, plans/incremental-front-end-04-mlir-fragment-cache.md C4): programs compiled by the native eco `CACHE_ECO` names with the cache cold, warm, and with its files cut short, emptied, changed, swapped or removed, and `test/read-set/program` and `test/layout-set/program` after each of their edits with a warm cache (C5; the edits of the second change the layout of a type that an unedited module reads); every build must succeed and write the bytes of a build without the cache. Then the sweep of the store (`test/scripts/check-store-sweep.py`, C6): builds over several edits, entry points and configurations with files made to look old, and a size limit; what the next builds need must stay and the rest must go. Work dir `build/test/unit-cache/`. Local only, not part of `check` or `full`; not on Windows |
| `state-file` | The gate of the solver's state file (`names.specState`; `test/scripts/check-state-file.py`, plans/incremental-front-end-05-skip-global-phase.md S5 to S7): programs compiled by the native eco `STATE_ECO` names with the file missing, whole, and cut short, emptied, changed, swapped or removed, and with a shuffled work order, and `test/read-set/program` after each of its edits starting from the file of before the edit; every build must succeed and write the bytes of a build without the file, and every file written must have the bytes of one written from nothing, with some of its sections copied from the file before the edit; then the sweep of the store, as in `unit-cache`, and the definitions file (`test/scripts/check-definitions.py`, S9): `test/definitions/program` after each edit of `test/definitions/edits.json`, where exactly the modules an edit reaches may be computed anew and both files must be those of a build from nothing. Work dir `build/test/state-file/`. Local only, not part of `check` or `full`; not on Windows |
| `incremental-build` | The gate of incremental builds of the compiler (`test/scripts/check-incremental-build.py`): the compiler's source compiled with the caches empty, edited, compiled with the caches of the build before (`names.unitCache` and `names.specState`; the gate sets `ECO_INCREMENTAL=1`, since a build with `--optimize` keeps no caches by default), and compiled clean (no `eco-stuff` folder, caches off); the last two must be the same bytes, and the caches must have been used. It prints how many modules each build with the caches compiled (`.ecot` files written). By default the edit is `nl-e1` of `test/incremental/edits`; `INCREMENTAL_ARGS="--edits all"` makes each edit there alone, `INCREMENTAL_ARGS="--replay 10"` ten steps of edits made and taken back at random (`--seed` repeats a run), `--build dev` for development mode, `--reference OLD` (another native `eco`) compiles every state clean with that compiler too, whose output must be the same bytes, `--state-file` compares the solver's state file too with that of a build from nothing (one more clean build for each edit), `--unit-cache verify` makes the build with the caches generate every unit again and compare it with the cached one, and `--facts on` (or `verify`) keeps `names.facts` and compares the facts that a build leaves with those of a clean one. Needs a bootstrapped `eco`; about 4 minutes for one edit. `bootstrap` runs it with one edit; not on Windows |
| `loop-check` | The gate of the solver's work loop (`test/scripts/check-loop.sh` with `check-loop.py`, plans/incremental-front-end-05-skip-global-phase.md R1 to R3): every E2E program compiled by the native eco `LOOP_ECO` names, with `test.loopCheck`, in the default work order and under each seed of `LOOP_SEEDS` (default `0 1 51 1001 1003`). The specs marked along the logged demands must be the live ones, each spec translated again on its own from its key must give the same result, and every table the steps after the loop read must be the union of the specs' contributions. The steps after the loop must also decide the same when two thirds of the nodes are hidden from them. Code generation must read the layout of a type only where the key of the unit covers it (CGEN_118), and must read of other specializations only what the slice of the unit asks for (CGEN_124). For each of the two, one program is compiled with a fault that the check must find. `LOOP_CHECKS` (mask, default 855), `LOOP_FILTER`, `LOOP_SELF=1` (the self-compile too), `LOOP_SAMPLE`, `JOBS`; work dir `build/test/loop-check/`. Local only, not part of `check` or `full`; not on Windows |
| `relations` | The gate of the relations between modules (`test/scripts/check-relations.py`, plans/spooky-relation-cures.md): each program of `test/relations` compiled by the native eco `RELATIONS_ECO` names, one module edited as `cases.json` says, and compiled again with the unit cache of the first build; no unit may be generated again that the edit has nothing to do with, and the output must be that of a clean build. About half a minute; local only. |
| `whole-program-reads` | Checks by reading the compiler's source (`test/scripts/check-whole-program-reads.py`, invariant MONO_056) that a late pass that works on one specialization reads others only through the tables of `Compiler.IR.Mono.Reads`, that each such read says what happens when the answer is "not loaded", and that no helper loses that note. Then plants a fault of each kind in the source, in memory, and requires that it is found. The script lists the whole-program steps and the passes that are not converted yet. A second; needs no build. Local only. |
| `end-early` | The gate of builds that end early because nothing has changed (`test/scripts/check-end-early.py`, setting `endEarly`, plans/per-module-work-skipping.md stage 2): small programs built by the native eco `RELATIONS_ECO` names with the caches of `incremental` kept, then edited, damaged, and built again in ways that could make a build end early wrongly (failed and killed builds, other options and entry modules, text output, damaged or missing cache files, sweeps, `verify` and shuffled builds). Every output or error must be that of a clean build, and `INCREMENTAL-STATS` must say that the build ended where the case expects. Every build of the gate has `names.facts` at `skip`, which the script sets itself, so a build that goes past the monomorphizer may leave work out; the gate counts for each case what such builds said (`FACTS skipped=`), and a case that must not leave work out says so. `END_EARLY_ARGS` passes options on: names of cases, `--jobs N`, `--list`, `--facts-most 0` (no limit on how much of a program an edit may reach, so that the builds of these small programs leave work out and do not give up with `too-many`), `--eco-run PATH` for the case that runs a program between two builds. About a minute; work dir `build/test/end-early/`. Local only, not part of `check` or `full`; not on Windows |
| `facts-files` | The files that `names.facts` leaves for the next build (`test/scripts/check-facts-files.py`, plans/per-module-work-skipping.md stage 5): a small program built by the native eco `RELATIONS_ECO` names with `names.facts` at `verify`, a file of the facts removed, cut short, changed by one bit or swapped for another, and built again. The next build must say why it could not use the facts, write the output of a clean build, and leave the facts of a clean build. Also builds that fail, builds with the setting off, a first build with `skip` (it writes the facts), and two builds of one folder at the same time, with `verify` and with `skip`. Last, with `skip`: a file of each kind in the caches (front artefacts, unit records, fragments, the state file, the parts, the readers, the index) removed or damaged before an edit; the build must write the output of a clean build and either leave work out or say why not in a word of the list in `design_docs/theory/compiler/stored-facts.md` (`--every-file` takes every file, about 15 minutes). About six minutes; work dir `build/test/facts-files/`. Local only, not part of `check` or `full`; not on Windows |
| `module-files` | The gate of the module cache (`test/scripts/check-module-files.py`, invariant BUILD_006): a small program built in two versions, and the `.eci`, `.ecot` and `.eco` files of the one put beside the `d.dat` of the other, or removed or damaged, as builds of one folder at the same time and killed builds leave them; then `d.dat` itself of another format or damaged. The program is built with no edit and with edits, with and without `mlir-cache`, for MLIR in optimized and in development mode and for JavaScript in its three modes, by the native eco `RELATIONS_ECO` names. Every output must be that of a clean build, and so must that of the builds after it; no build may fail. Under three minutes. Work dir `build/test/module-files/`. Local only; not on Windows |
| `incremental-small` | The gate of incremental builds of small programs (`test/scripts/check-small-edits.py`, plans/per-module-work-skipping.md stage 1): each program of `test/incremental/small` and `test/relations` compiled by the native eco `RELATIONS_ECO` names with the caches of `incremental` kept, edited as its `cases.json` says, and compiled again on those caches; the output must be that of a clean build (a folder of its own, no `eco-stuff`). Also the other way round, as a chain (the edit, back, the edit again, and the edits under `then`), and with comments and blank lines added before, between and after. A case marked `fails` is a program that does not compile once it is edited: each build of it must fail with the message of a clean build. `INCREMENTAL_SMALL_ARGS` passes options on: `--modes edit,reverse,chain,comments`, `--state-file` compares the solver's state file too, `--require expect` checks the build's `INCREMENTAL-STATS` counters against what each case expects (for compilers that print them), `--facts VALUE` builds with that value of `names.facts` (`off`, `on`, `predict`, `verify`, `partial`, `skip`) and, but for `off`, compares the facts that each build leaves with those of a clean one (without it the builds have the compiler's default, `off`; the build that leaves work out is tested with `--facts skip --facts-most 0`, and proved with `--facts partial --facts-most 0`), `--facts-most N` sets `names.factsMost` (0: no limit, so that the builds of these small programs leave work out and do not give up with `too-many`), `--build dev`, `--no-with-relations`, `--jobs N`, `--keep`, and names of cases. Which cases run: `--smoke` takes the smoke set (the cases with `"smoke": true` in their `cases.json`, about 40 that between them show every rule, every kind of join and every reason for making everything that the corpus reaches), `--groups form-,r4-` those whose names start with one of the words, `--slice K/N` one of N slices of the cases outside the smoke set (the same cases for the same K and N), and `--corpus DIR` the cases of another folder of the same form in place of the repository's. `--write-references FILE` also writes what the clean build of each state left, in hashes, and `--references FILE` takes the clean builds from such a file and makes only the builds on the caches, which halves the time. A file of references is made by one compiler binary, is made again when a change is meant to change the output, and is kept outside the repository; it has the facts without the keys of the units and the slices, which hang on the compiler's executable, and a run with it compares those among the builds of each state (the script's own text says what that leaves unseen). About two minutes; work dir `build/test/incremental-small/`. Local only, not part of `check` or `full`; not on Windows |
| `incremental-fuzz` | The same comparison for random programs and random chains of edits (`test/scripts/fuzz-small-edits.py`): by default 200 programs with one edit and 20 chains of 6 edits. `FUZZ_ARGS="--from N --to M --steps K --imports --pointfree --multi"` chooses the seeds, the length of the chains and the kinds of edits, `--state-file` compares the state file too, and `--facts VALUE` and `--facts-most N` as for `incremental-small`; a failure prints the command that repeats it. Needs `RELATIONS_ECO`; about a minute; work dir `build/test/incremental-fuzz/`. Local only, not part of `check` or `full`; not on Windows |
| `edited-programs` | End-to-end test programs edited and built on the caches of the build before (`test/scripts/check-edited-programs.py`, plans/per-module-work-skipping.md stage 6): 40 programs of `test/elm/src`, each with one small edit to the body of a function that changes what the program prints, built by the native eco `RELATIONS_ECO` names: the program, the edited one, the program again and the edited one again, each on the caches of the build before, with `names.facts` at `skip` and `names.factsMost` at 0, both set by the script. Every warm output must be, byte for byte, that of a clean build of the same source; every warm build after the first must say that it left work out (`FACTS skipped=1`); `eco-run` must print the same for the warm and the clean output of the edited program and something else for the program before the edit; and stock Elm on Node must print the same for the edited program. A program that cannot be used (a missing package, or stock Elm prints something else before any edit) is replaced by a reserve, and a line `REPLACED` says so. `EDITED_PROGRAMS_ARGS` passes options on: names of programs, `--jobs N`, `--elm PATH`. A few minutes; work dir `build/test/edited-programs/`. Local only, not part of `check` or `full`; not on Windows |
| `same-symbol` | One symbol, one code (`test/scripts/check-same-symbol.py`): compiles a fixed set of test programs with the native eco `RELATIONS_ECO` names, and fails if a function that several of them have names other symbols in one than in another, as when a closure call is direct in one program only. Less than a minute; local only. |
| `jit-locality` | The object-level locality gate (`test/scripts/check-jit-locality.sh`, plans/incremental-front-end-03-order-free-output.md B7, B8): the probes of `design_docs/incremental-builds/experiments/object-locality` built and run under eco-run on a warm object cache after each edit, every code-unit and data-slice miss classified. About a minute; local only, not part of `check` or `full`. |
| `register-guards` / `register-guards-stress` | Code guards for the GC concurrency register |
| `run-eco-run-tests` | The `eco-run` host's checks (`test/eco-run/run-eco-run-tests.sh`): command line, exit statuses and ready file, lazy and eager, speculation, the lowering report (run by `full`; not on Windows) |
| `run-jit-run-e2e-tier` | The tiering legs (`test/scripts/run-eco-run-tier-legs.sh`, invariant JIT_E2E_001) over the whole AOT E2E corpus, each program judged by its own checks: `eco-run --optimize` as shipped (`tier-default`), and on the test host `eco-run-tiertest` every unit switched before its first call (`tier-all`, with `--require-hot`), every second unit (`tier-half`), jobs drained at exit (`tier-drain`), and the walk check under the tiny nursery, without permanent CAFs, and with RuntimeDyld. The script takes `quick` and leg names for a short run. Not run by `check` or `full`; Linux x86-64 only |
| `run-eco-run-tests-tiered` | `run-eco-run-tests` with every `eco-run` tiering (`ECO_RUN_TESTS_TIER=on`, which sets `ECO_RUN_TIER=on`) under the default detector, which counts calls and loop iterations in the code a unit starts with (`count-loops`, invariant CGEN_108): every case must pass as it does without. The sampler (invariant SYS_014) is a test-host alternative and has its own case (`tier-detect-sample`). Not run by `check` or `full`; tiering is Linux x86-64 only. (Named `run-eco-run-tests-sampling` until 2026-12-19) |
| `run-signal-storm` | The signal storm leg (`test/scripts/run-signal-storm.sh`, invariant SYS_013): the eco-system, elm-http, elm-time and eco-kernel programs of the JIT E2E suite and `run-eco-run-tests`, with the program thread of every run signalled 10,000 times a second by the test hook `ECO_TEST_SIGNAL_STORM_HZ`; checks that the suites pass and that each program was reached. Needs a build with test hooks (`build`, `dev`); report in `<build>/test/signal-storm/`. Not run by `check` or `full`; Linux only |
| `run-jit-run-e2e-quick` | The eco-run quick leg (plans/eco-run-jit-10-parity-gate.md): the runner's self-test, `eco-run-kernel-families.py quick-check`, the programs of `test/eco-run-quick.txt` under `eco-run` on the JIT suite's MLIR (`aot-e2e-runner --engine=eco-run --mlir-from=jit`), the process script and the negative controls (run by `full` after `test`; not on Windows) |
| `run-jit-run-e2e` | Gate B2: the whole AOT corpus under `eco-run` (Stage 3 MLIR, each program judged by its own checks; never compared with the native executable), the kernel census, the process script and the controls with the speculation cases; mode legs through `ECO_RUN_EXTRA_FLAGS`, `ECO_RUN_E2E_TAG` and inherited `ECO_*` variables (guides/bootstrap.md, "Gate B2") |
| `run-jit-run-e2e-gc` | Gate B2 under `test/support/heap-tiny-nursery.json` (a 256 KiB nursery) |
| `run-eco-run-process-tests`, `run-eco-run-controls`, `run-eco-run-census` | The parts of the gates on their own: `test/scripts/check-eco-run-process.sh`, `check-eco-run-controls.sh --spec-cases`, `eco-run-kernel-families.py census` over `build/test/eco-run-e2e/results-last.tsv` |

## JVM backend targets

Defined when `ECO_JVM_BACKEND` is on (the default on Linux); none is in ALL. See
[jvm-backend.md](jvm-backend.md). A tree configured with `--preset jvm` (build
directory `build-jvm`, `ECO_NATIVE_BACKEND=OFF`) has only these and the front
end; `--preset native` (`build-native`) has none of them.

| Target | Purpose |
|---|---|
| `eco-jvm` | Everything a jar build needs from the JavaScript-hosted front end: `guida`, `eco-jvmc`, `jvm-runtime` |
| `check-jvm` | The fast JVM tests: the kernel binding table and ABI checks, `jvm-classfile-test`, `jvm-dialect-test`, `jvm-lowering-test`, `jvm-selftest`, `jvm-fixtures` |
| `full-jvm` | Rebuild Stage 1, then `check-jvm`, `jvm-e2e-full`, `jvm-e2e-stress`, `run-jar-output-tests`, the eco-test compatibility corpus on JVM workers (Stage 1 + `eco-jvmc` as the compiler) |
| `eco-test-compat-jvm` | The eco-test compatibility corpus on JVM workers, with the native `eco` (see `eco-test-compat`) |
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
| `eco-test-unit` | eco-test's C++ unit tests (`build/eco-test/eco-test-unit [filter]`; not in ALL) |

## Tools

| Target | Purpose |
|---|---|
| `eco-test` | The test runner `eco test` runs (`build/eco-test/eco-test`, in ALL; [eco-test/README.md](../eco-test/README.md)). The bundle installs it as `bin/eco-test` next to `eco` |

## Runtime executables

| Target | Purpose |
|---|---|
| `eco-boot-native` | Native MLIR-lowering tool used by Stages 6–9 |
| `eco-run` | Runs a whole-program eco MLIR file in memory on the lazy JIT (`eco-run --help`; plans/eco-run-jit-07-host-binary.md); in ALL, at `build/runtime/src/codegen/eco-run` |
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

## elm-explorations kernel libraries

The kernels of the `elm-explorations/*` packages (`elm-explorations-kernel/`: linear-algebra,
webgl, test, markdown, benchmark), one static library per kernel module. The module list is
`ECO_EXPLORATIONS_KERNEL_MODS` in `runtime/src/codegen/CMakeLists.txt`; the wiring of a new module
is the checklist in `elm-explorations-kernel/README.md`.

| Target | Purpose |
|---|---|
| `ElmExplorations_<Module>` | The `Elm.Kernel.<Module>` kernels of an elm-explorations package (`MJS`, `WebGL`, `Texture`, `Test`, `HtmlAsJson`, `Markdown`, `Benchmark`, as each lands) |

(`ElmExplorations` is an `INTERFACE` umbrella aggregating the above.)

The E2E projects for these packages are `test/elm-explorations` (plain programs, also run by stock
Elm 0.19.1 through `test/scripts/run-elm-e2e.js`) and `test/eco-elm-explorations` (eco-specific, with
`eco/system` and `eco/experimental`); the native JIT (`check`, `full`), `run-aot-e2e`, the JVM
targets and `run-js-e2e` run both.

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
