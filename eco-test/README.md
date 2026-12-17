# eco-test

`eco-test` runs the tests of an Elm project with eco. It takes the command line of
[elm-test-rs](https://github.com/mpizenberg/elm-test-rs) (3.0.1, the version eco's build fetches) and
adds eco's own options. `eco test <args>` runs `eco-test <args>`.

```
eco test                          # every module under tests/, on the native target
eco test tests/ParserTest.elm     # one file
eco test "tests/**/*Fuzz*.elm" --fuzz 1000 --seed 42
eco test --target jvm --report junit > results.xml
eco test make                     # only build the runner
eco test init                     # add elm-explorations/test and a first tests/Tests.elm
```

The design is in `plans/eco-0.3.0-elm-explorations.md` (Part 3) and its sub-plans 09 (this front end),
10 (the package `eco/test`) and 11 (the supervisor and reporters).

## Command line

`eco-test --help` lists every option. They are elm-test-rs's, with the same names and defaults:

| Option | Meaning |
|---|---|
| `run` (default), `make`, `init`, `help` | build and run; build only; set the project up; help |
| `install` | not provided: use `eco install --test <package>` (exit 1) |
| `--project <path>` | the project: the first directory from `<path>` upwards with an `elm.json` |
| `--compiler <path>` | the `eco` to use (see below) |
| `--elm-home <path>` | eco's package cache, passed to eco as `ECO_HOME` (eco does not read `ELM_HOME`) |
| `--offline` | eco-test itself makes no network call; eco uses its registry cache as always |
| `-v`, `-vv`, ... | show every eco command line and its output |
| `--watch` | rebuild and rerun when a file under `elm.json`'s source directories or `tests/` changes |
| `--dependencies newest` | accepted (it is what a package project gets); `oldest` is not supported |
| `--report console\|consoleDebug\|json\|junit\|exercism` | the report format on stdout |
| `--output /dev/null` | accepted and ignored, as in elm-test-rs |
| `--seed`, `--fuzz`, `--workers`, `--filter` | as elm-test-rs; `--fuzz` and `--workers` must be at least 1 |
| `PATH or GLOB...` | test files: files, directories, or globs with `*`, `?`, `[...]` and `**` |

eco's own options:

| Option | Meaning |
|---|---|
| `--target native\|jvm\|js` | the backend the tests run on (default `native`); elm-test-rs's `--deno` is refused with a pointer to `--target js` |
| `--local-package <author/project=path>` | passed to every eco call (repeatable) |
| `--record-all` | write a full record for every test, not only the failing ones |
| `--only-id <ids>` | run only these test ids: `5`, `1-3`, `1-3,7` (repeatable) |
| `--timeout <seconds>` | a per-test time limit; `0` (the default) means none |
| `--results-dir <dir>` | where the run's files go (default `elm-stuff/eco-test/results/<time>-<pid>`) |
| `--keep-results` | keep the results directory after a run with no failure |

The console report is coloured when elm-test-rs would colour it: `CLICOLOR_FORCE` (not `0`) forces
colour, `NO_COLOR` turns it off, otherwise it is on when stdout is a terminal unless `CLICOLOR=0`.

### Exit codes

| Code | When |
|---|---|
| 0 | every test passed |
| 2 | a test failed, a `Test.todo` remains, `Test.only` or `Test.skip` was used, the tests are invalid, or there are no tests |
| 1 | a usage error, a compile error, no test file, or a tool error |

## How a run is built

**Finding `eco`:** `--compiler`, else `$ECO`, else `eco` next to `eco-test` (a bundle has both in
`bin/`), else the build tree's `eco` (compiled in), else `eco` on `PATH`.

**Finding `eco/test`:** `$ECO_TEST_PACKAGE`, else `<eco-test's directory>/../share/eco/test/package`,
else the source tree's `eco-test/package` (compiled in). It is passed to eco as
`--local-package eco/test=<dir>`.

**Finding `java` and `node`** (`--target jvm`, `--target js`): `$ECO_TEST_JAVA`, else `$JAVA_HOME/bin/java`,
else the build tree's JDK (compiled in, `build/toolchain/jdk/bin/java`), else `java` on `PATH`; the runtime jar is
`$ECO_TEST_RUNTIME_JAR`, else the build tree's `build/jvm/eco-runtime.jar` when it exists, else the runner jar
alone (`-jar`). `$ECO_TEST_NODE`, else `node` on `PATH`.

**The generated project** is `<project>/elm-stuff/eco-test/`:

- `elm.json`: an application whose source directories are the project's, `tests/` and its own
  `src/`. For an application its dependencies are the project's pins (dependencies and test
  dependencies together) plus `eco/test`. elm-explorations/test must be there in a version
  `2.0.0 <= v < 3.0.0`; run `eco test init` to add it.
- For a **package** there are no pins: eco-test makes a scratch application in `solve/`, runs
  `eco install --yes` for each dependency and test dependency, and checks that each version chosen is
  in the package's range. This is not a joint solve: a package whose ranges only fit together with
  older versions is reported, and needs a manual pin. The result is cached until the package's
  `elm.json` changes.
- `exposed.json`: every top-level value of the test modules with its type, from
  `eco make --output=/dev/null --builddir=eco-test-query --exposed-types=exposed.json <files>`. A
  value whose type is `Test` (through any alias) is a test; one whose type is
  `Test.Indexed.IndexedSuite` is an indexed suite. Functions and values of other types are ignored.
- `src/Runner.elm`: the runner, from `templates/Runner.elm`, importing every test module and listing
  the tests.
- `bin/runner`, `bin/runner.jar` or `bin/runner.js`: the built runner. Native and JVM runners are
  built with `--optimize --debug`; the JS runner is a dev-mode build, as elm-test-rs's is.

eco's output is captured, and shown (on stderr) only when a step fails or with `-v`, so that stdout
carries only the report.

**`--watch`** polls the watched files every 500 ms (modification time and size); elm-test-rs uses
the operating system's notifications.

## How a run runs

The supervisor (`src/Supervisor.cpp`) starts `--workers` worker processes (the runner: `bin/runner`;
`java -XX:+UseSerialGC -Deco.stack.mb=256 -jar bin/runner.jar`, or `-cp <eco-runtime.jar>:bin/runner.jar
eco.program.Main` when a runtime jar is known; `node` on `bin/runner.js`), deals them ranges of test ids
from one queue, and writes the results to the results directory as they come. Its memory does not grow
with the number of tests: about 15 MB for 10^8 tests (measured in
`plans/eco-0.3.0-elm-explorations-11-eco-test-supervisor-and-reporters.md`).

**The results directory** (`--results-dir`, else `elm-stuff/eco-test/results/<time>-<pid>`) holds:

| File | What |
|---|---|
| `summary.json` | the counts (results, passed, failed, todo, crashed, timedOut, filtered), seed, fuzz, wall time, a duration histogram, the supervisor's peak RSS (`supervisorPeakRssKb`), the largest single worker's peak RSS (`workersPeakRssKb`, from that worker's own `wait4` rusage; absent on Windows), the exit code |
| `records.jsonl` | one JSON line per failed, todo, crashed or timed-out test (every test with `--record-all`, or with `-v` on the console): id, labels, failures, logs (an offset into a worker log), and for a crash its kind, exit code, signal and stderr tail |
| `bitmap.bin` | one bit per test id, set when the id has its result |
| `worker-<w>.<gen>.results`, `.log`, `.stderr` | each worker's raw result frames, test logs and stderr (stderr kept up to 16 MiB) |

It is deleted after a run that exits 0, unless `--keep-results` is given; otherwise eco-test prints
its path on stderr. A directory that does not look like a results directory is never overwritten.

**Crashes and timeouts.** When a worker dies in a test (`Debug.todo`, a stack overflow, a runtime
error, a signal, killed at `--timeout`, or killed by the system), that test fails with a record saying
how (`crashed: Debug.todo`, `crashed (SIGSEGV; a stack overflow is the usual cause)`,
`timed out after N s`, ...), followed by the end of the worker's stderr; the worker is replaced and
the rest of its range is run by the replacement. A worker that dies between tests is not a test's
fault: its ids are run again; three such deaths in a row end the run with exit 1, as do three
workers that cannot start. `--timeout` is measured by the supervisor, per test.

**Ctrl-C** (SIGINT) or SIGTERM ends the workers, prints `eco-test: interrupted`, keeps the results
directory and exits 1; under `--watch` it also ends the watch.

**Reports** are elm-test-rs's, written as results arrive, with these differences:

- the banner says `run eco test with --seed ...` and JUnit's suite is named `eco-test`;
- the `-v` console listing sorts the tests of each group by label (tests before groups);
  elm-test-rs lists them in the order they finished;
- with `--filter` or `--only-id` the console banner says `Running up to N tests` when indexed
  suites are filtered as they run;
- a crashed or timed-out test is reported as a failure with a `Custom` reason;
- JUnit attribute values are escaped, so the XML is always well-formed (elm-test-rs writes labels and
  messages into attributes as they are, so `<`, `&` or `"` in one gives invalid XML).

## Building

`eco-test` is in ALL (`cmake --build build --target eco-test`, output `build/eco-test/eco-test`). Its
unit tests are `eco-test-unit` (the supervisor's start `eco-test-fake-worker`, a worker with no Elm):

```
cmake --build build --target eco-test-unit
build/eco-test/eco-test-unit [filter]
```

The supervisor against real native, JVM and JS workers (crashes, overflow, timeout, a worker killed
from outside, Ctrl-C and SIGTERM with no orphan worker, and every report of the report fixture):

```
eco-test/tests/supervisor/run-supervisor-tests.py [--targets native,js,jvm] [--only crash,...]
```

It builds its runners with `tests/supervisor/stage1-eco.sh`, an `eco` made of Stage 1 and the build
tree's `eco-boot-native` / `eco-jvmc`, so it needs no bootstrap.

The unit tests check reports for facts, not bytes: elm-test-rs is the reference for each test's outcome and for what
the machine-readable reports contain, and eco-test is free to change its console layout and wording and its
worker protocol. The supervisor cases run `eco-test-fake-worker --fixture`, which plays the results of the report
fixture (`tests/unit/fixture/`: passes, failures of every kind, `Debug.log`, a todo, nested groups, fuzz tests,
labels with XML-special and non-ASCII characters), alone and with a crash and a timeout, through every reporter, and
read each report back (`tests/unit/ReportCheck.hpp`): the json report is JSON lines with elm-test-rs's fields and one
`testCompleted` per test, the junit report is well-formed XML with a `testcase` per test and a `failure` where one
failed, the exercism report has the test runner interface's fields, and the console reports give the totals and each
failure with its message. `run-supervisor-tests.py`'s `reports` case checks the same of the fixture run by real
workers.

The compatibility corpus (`tests/compat/`, one small project per behaviour) runs each project under elm-test-rs
3.0.1 and eco-test and compares outcomes: each test's outcome by its label path, the counts and the exit code;
`timeout` (no elm-test-rs run) states its exit code and counts in its `compat.json`, and `tensor` runs the Tensor
property suite of `test/eco-elm-explorations` on eco-test alone:

```
cmake --build build --target eco-test-compat       # native workers (eco-test-compat-js, eco-test-compat-jvm)
TEST_FILTER=fuzz,crash cmake --build build --target eco-test-compat
python3 eco-test/tests/compat/compare.py --target js --compiler eco-test/tests/supervisor/stage1-eco.sh
```

Scale: `tests/scale/gen.py DIR --indexed N | --plain N` writes a project of N tests;
`tests/scale/run-scale.sh` measures indexed 10^6 to 10^8 and plain 10^6 (wall time, supervisor and worker peak
RSS, pass bars). The measurements are in plans/eco-0.3.0-elm-explorations-12-eco-test-compat-scale-backends.md.

The release bundle installs `bin/eco-test` next to `bin/eco`, and the package at
`share/eco/test/package`.

## Layout

```
CMakeLists.txt        eco-test, eco-test-unit, the bundle install rules
cmake/EmbedText.cmake the templates, compiled into eco-test as string constants
src/                  the C++ tool: the front end (Cli, Project, Discover, Generate, Compile, FrontEnd, Watch,
                      main), the supervisor (Supervisor, WorkerIo, MappedFile), the result stream (Results,
                      ExternalSort) and the reporters (Report*)
templates/            Runner.elm, and Tests.elm for `init`
tests/unit/           eco-test-unit, eco-test-fake-worker (FakeWorker.cpp); fixture/, the report fixture, whose
                      results FixtureResults.hpp lists and the fake worker plays; ReportCheck.hpp, the report readers
tests/compat/         the compatibility corpus and compare.py
tests/scale/          gen.py and run-scale.sh
tests/supervisor/     run-supervisor-tests.py and its project; stage1-eco.sh
tests/worker/         plan 10's worker tests
package/              the Elm package eco/test (plan 10)
```
