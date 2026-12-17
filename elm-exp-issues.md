# Issues found while implementing the eco 0.3.0 elm-explorations series

Found between 2026-12-16 and 2026-12-17 while implementing `plans/eco-0.3.0-elm-explorations.md`
and its 13 sub-plans. "Plan NN" names the sub-plan whose work found the issue; its
"Implementation notes" hold more detail. Nothing here is fixed unless section 5 says so.

Rule for the fixes: expose each defect as a failing test first, then fix it.

## 1. Open defects in eco

### 1.1 The native compiler's infinite-type check never fires

- **Found by:** plan 12, running the compiler's own tests natively. Reproduced 2026-12-17.
- **Affects:** the native compiler (`build/compiler/build-kernel/bin/eco`). Stage 1 (JS) is correct.
- **Symptom:** each line below replaces the body of a one-definition module; run once each.

  | Definition | Stage 1 | Native `eco make` |
  |---|---|---|
  | `f = 1 + "a"` | TYPE MISMATCH | TYPE MISMATCH, exit 1 |
  | `f x = x x` | INFINITE TYPE | segfault, exit 139 |
  | `f x = [x, [x]]` | not run | segfault, exit 139 |
  | `f x = let g y = y y in 1` | not run | exit 0, no error |

- **What is known:** ordinary type errors are reported, so only the occurs check
  (`compiler/src/Compiler/Type/Occurs.elm`, called from `occurs` in `Compiler/Type/Solve.elm`) is
  affected: it returns "no cycle". The segfault is stack exhaustion in
  `Compiler.Type.Type.variableToCanType` converting the cyclic type (about 986,000 frames in the core
  dump). When nothing converts the type (the unused `let`), the program is accepted.
- **Cause:** not found. The same Elm source is correct when compiled to JS, so the native backend
  miscompiles the compiler. Unconfirmed suspect: `List.member var seen` on union-find points
  (`Pt Int`). Not known whether it predates this series.
- **Test coverage:** none. `test/elm-compile-errors` compiles with Stage 1 only; a compile-error gate
  that runs the native compiler would cover this class.
- **Cost of the fix:** a backend change and a re-bootstrap. It is 10 of the 30 native failures in 3.1.

### 1.2 Large Float literals wrap natively

- **Found by:** plan 04. User decision: fix after the series.
- **Symptom:** a Float literal of 2^63 or more written without a decimal point or exponent, such as
  `9223372036854775808` used at type `Float`, becomes -2^63 natively. JS keeps the value.
- **Workaround used in plan 04's tests:** write `9.223372036854775808e18`.
- **Test coverage:** none yet. The failing test should cover native, JVM and JS.

### 1.3 `Test.Html.Event` with an Int or Float message aborts natively

- **Found by:** plan 05. User decision: fix after the series.
- **Symptom:** the program aborts on the no-boxing check. JVM and JS pass.
- **Cause:** `HtmlAsJson.taggerFunction : Tagger -> (a -> msg)` is a polymorphic kernel with no
  Int/Float variants, so the message is boxed.
- **Pinned by:** `test/eco-elm-explorations/src/TestHtmlEventPrimitiveMsgTest.elm` (`-- XFAIL-NATIVE:`).

### 1.4 `Test.Html.Event` with a custom-type message and an Int message picks the wrong tagger

- **Found by:** plan 05. User decision: fix after the series.
- **Affects:** native and JVM.
- **Symptom:** in a program that uses both message types, the custom-message site receives the
  Int-specialised lambda: an assertion in `spliceArgsForSaturatedCall` natively, a
  `ClassCastException` on the JVM. Each message type alone works.
- **Cause:** not investigated.
- **Pinned by:** `test/eco-elm-explorations/src/TestHtmlEventMixedMsgTest.elm` (expected failure
  natively, skipped on the JVM).

### 1.5 Concurrent compiles race when staging a new local package

- **Found by:** plan 10.
- **Symptom:** when several compiles copy a new `--local-package` into a fresh `ECO_HOME` at the same
  time, some fail with `ENOTEMPTY` or "file not found". `run-jvm-e2e.js` hit it once: 2 compile
  failures, gone on the second run.
- **Cause:** looks like `compiler/src/Builder/Deps/Details.elm`; not confirmed.
- **Workaround:** compile sequentially, or seed the cache first.
- **Test coverage:** none.

### 1.6 The JS backend crashes on a kernel in an application's own source directory

- **Found by:** plan 13.
- **Symptom:** `eco make --kernel-package <pkg> --output=x.js` of an application whose `src/` holds
  `Eco/Kernel/<Name>.js` and a module importing `Eco.Kernel.<Name>` stops with
  `Eco crash: Map.!: given key is not an element in the map`. The native build of the same program
  works. A kernel inside a package is not affected.
- **Cause:** looks like `compiler/src/Builder/Build.elm` recording such kernels as `RKernel` without
  their chunks (`RKernelLocal` is never produced), so JS generation finds no graph entry; not
  confirmed.
- **Reproduce with:** `spikes/tensor-max/` (a program importing `Tensor.Graph`).
- **Fix:** link the local kernel's chunks, or report an error instead of crashing.
- **Test coverage:** none.

### 1.7 `HoleyAliasLocalRecTest` fails when the compiler's suite runs natively

- **Found by:** plan 12. Untriaged.
- **Symptom:** the test reports "GBox has a wrong field type" under `eco-elm-tests` (native). It
  passes under `elm-tests` (JS). The E2E program of the same shape passes when the native compiler
  builds it, so this may be a difference in what the test inspects, not a compiler defect.

## 2. Findings that are not crashes

### 2.1 A top-level `Float` value is not memoized natively

- **Found by:** plan 03 (benchmark work). The value is recomputed at each use. No decision taken.

### 2.2 `Bytes` hash differently natively and on the JVM

- **Found by:** plan 02. Recorded in `design_docs/value-hash.md`.

### 2.3 `eco test` does not work under Stage 1

- **Found by:** plan 09. Stage 1 (`guida.js`) turns eco/system effect modules into stubs, so starting
  the `eco-test` child process crashes. Stage 2 and the native compiler work. A fix would need an
  effect-manager override in the Stage 1 link step.

### 2.4 Build-system gaps

- `eco-jvm` and `check-jvm` race when built in one cmake invocation (plan 04). Build them separately.
- The five `test/scripts/check-jvm-*.sh` scans are not part of `check-jvm`. That is how 39
  array-access violations went unnoticed from plan 02 to plan 07.

## 3. The compiler's suite under eco-test, natively

`eco-elm-tests` (plan 12): 22,665 tests, 22,635 passed, 30 failed, 8 worker crashes. Until the items
below are settled, judge the target by these counts, not its exit code.

### 3.1 The 30 failures

- **10** come from 1.1 (8 crash their worker; 2 get no error report).
- **1** is 1.7.
- **19 check JavaScript-host behaviour** and are not eco defects: 5 in `Data.Int64`, 1 in
  `Parse.Number` ("63 significant bits on the JS host"), and the 13 of `GoldenConstraintTest`, whose
  fingerprints are built with `Bitwise` (64-bit natively; the native values match the recorded ones in
  their low 32 bits). **Decision owed by the user:** how to mark a compiler test JS-only, which
  changes `compiler/tests`.

### 3.2 One file excluded

`compiler/tests/System/IOErrorTest.elm` (3 tests) is excluded from `eco-elm-tests`: it imports `FileSystem.Internal`, an unexposed module. Details are in
plan 12's implementation notes.

## 4. Known limits in eco-test

- **Sub-runner results lost after a signal** (plan 11). If a test with several sub-runners is killed
  by a signal in a sub-runner after the first, unflushed results of the earlier ones are lost, and the
  end-of-run check does not notice. A `Debug.todo` exit flushes first and is unaffected.
- **Histogram gap** (plan 11). The duration histogram leaves out tests from a crashed batch.
- **Setup-log ordering** (plan 11). The fix for vanishing setup logs is exact only for the default
  POSIX process backend, not the thread-per-pipe one.
- **A plain `Test` of 10^6 cases does not run** (plan 12). About 1 GB per worker; with 24 workers the
  OOM killer took them. Building the list is also quadratic in elm-explorations/test itself
  (`prev.all ++ next.all` in `Test.Runner.distributeSeedsHelp`), so elm-test-rs shares it. 10^5 plain
  tests run in 36.7 s on the Xeon 6521P container. `Test.Indexed` is the way to scale.
- **A native stack overflow loses unflushed results** (plan 10); the supervisor re-runs those ids.
- **JVM stack-overflow cost** (plan 10). With the runtime's default 1 GB main-thread stack a
  stack-overflow test peaked near 4.9 GB; eco-test's JVM workers now run with 256 MB (plan 11).

## 5. Found and fixed during the series

| Issue | Fixed by |
|---|---|
| `version.txt` said 0.3.0 while `Version.elm` said 0.2.0; a compiler-IO test failed and stopped `full` | user's go, before plan 04 |
| `test/embed/run-node-addon-tests.sh` did not pass the eco/system local package | plan 04 |
| A package-level alias of `Debug.toString` used as a value was not handled (`PreMono/TypedDebugValues.elm`) | plan 05 |
| `check-kernel-homes.sh` counted mentions, not declarations | plan 05 |
| md4c: 2 spec bugs; commonmark-java disagreed with md4c in 5 places (patches recorded beside each) | plan 07 |
| Compiler crash "Missing union for ctor shape" on shader types without the WebGL packages | plan 08 |
| 39 violations of the JVM array-access rule in `ElmTensor.java`, `Tensor.java`, `MJS.java` | cleanup pass after plan 08 |
| eco-test: setup logs could vanish; native crash messages showed only GC statistics | plan 11 |
| eco-test: JSON report of a crashed test lacked the `NoDistribution` entry | plan 12 |
| eco-test: test discovery did not follow linked directories | plan 12 |
| A CMake `file(WRITE)` dirtied the whole bootstrap on every reconfigure | plan 12 |

## 6. Not verified in this container

- The release (static musl) preset and bundle: plans 01, 03, 04, 07, 09, 10.
- The fused-multiply-add canary on a contracting preset: plan 04.
- macOS and Windows code paths: eco-test's shared slot, Win32 IO and parent watchdog (plans 10-12).
- The end-of-series gates (unfiltered `full`, `full-jvm`, `build-validate`): owed, on the user's go.
