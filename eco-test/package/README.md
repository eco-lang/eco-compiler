# eco/test

The Elm side of `eco test`, eco's test runner (plans/eco-0.3.0-elm-explorations-10-eco-test-package-and-worker.md).

- **`Test.Indexed`**: a suite of `n` tests given as a function from an index to a test, so that a runner can build
  and run one index at a time instead of holding a million tests as one list. One pure-Elm module with no kernel
  code: a project that also runs under stock elm-test or elm-test-rs can copy `src/Test/Indexed.elm` into its own
  source directories and expose `Test.Indexed.toTest suite` as an ordinary `Test`; eco-test and elm-test-rs then
  report the same labels, the same fuzz inputs and the same results.
- **`Eco.Test.Worker`**: the worker program that eco-test builds from a generated `Runner.elm`
  (eco-test/templates/Runner.elm). It speaks the worker protocol on standard input and output, writes results
  as binary frames and test logs to the files the supervisor names, and keeps a shared slot naming the test in
  flight. The protocol, the frames and the slot are documented in eco-test/src/ResultFrames.hpp and
  eco-test/src/Slot.hpp.

The kernel `Eco.Kernel.TestRunner` has three implementations: C++ (`cpp/TestRunner/`, the library
`EcoTest_TestRunner`), Java (`jvm/src/eco/kernel/test/TestRunner.java`, in eco-runtime.jar) and JavaScript
(`src/Eco/Kernel/TestRunner.js`).

## Vendored code

`src/Eco/Test/Internal/` holds modules of **mpizenberg/elm-test-runner 6.0.0** (BSD-3-Clause, Copyright (c)
2020 Matthieu Pizenberg; `LICENSE_elm-test-runner`), the reporters elm-test-rs 3.0.1 uses, so that eco-test's
output is elm-test-rs's byte for byte. Their `Vendor/` modules carry the licences of the code they came from
(`Vendor/LICENSE_node-test-runner`, `Vendor/LICENSE_xml`).

| Module | From |
|---|---|
| `Eco.Test.Internal.Result`, `Failure`, `SeededRunners` | `ElmTestRunner.Result`, `Failure`, `SeededRunners` |
| `Eco.Test.Internal.Reporter.*` (`ConsoleColor`, `ConsoleDebug`, `Json`, `Junit`, `Exercism`, `Interface`) | `ElmTestRunner.Reporter.*` |
| `Eco.Test.Internal.Vendor.*` (`ConsoleFormat`, `ConsoleText`, `Diff`, `FormatColor`, `FormatMonochrome`, `Highlightable`, `NodeConsole`, `XmlEncode`) | `ElmTestRunner.Vendor.*` |

Each file starts with a header naming its source. The modules are renamed from `ElmTestRunner.*` to
`Eco.Test.Internal.*`; every other change is marked with an `-- eco:` comment:

- `Reporter.Junit` exposes `encodeTestResult`, the `<testcase>` of one result;
- `Reporter.Exercism` exposes `ExercismResult`, `toExercismResult` and `encodeExercismResult`, the entry of one
  result;
- `Result` exposes `encodeDistributionReport`;
- `Vendor.XmlEncode` escapes attribute values (`escapeAttribute`), so a JUnit label or message with `<`, `&` or `"`
  gives well-formed XML; upstream writes them as they are (2026-12-17).

Apart from that escaping, none changes what the reporters print. The worker renders each result with these per-result functions, and
eco-test's supervisor assembles the run's report from them as the reporters' `onEnd` does.

## Tests

- `tests/IndexedTest.elm`: `Test.Indexed` under stock Elm, `elm-test-rs --project eco-test/package`.
- eco-test/tests/worker/: the worker on every backend, driven by `drive.py` in the supervisor's place
  (`run-worker-tests.py --backend native|jvm|js`).
- test/kernel/TestRunnerKernelTest.cpp: the native kernel's IO (frames, slot, capture, exit flush).
- test/eco-elm-explorations/src/EcoTestWorkerTest.elm: the protocol end to end in every E2E harness.
