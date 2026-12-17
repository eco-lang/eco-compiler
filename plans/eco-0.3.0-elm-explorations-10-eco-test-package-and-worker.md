---
status: partial
updated: 2026-12-16
remaining: "implemented; every gate run here is green on native, JVM and JS. Unverified: Windows (the CreateFileMappingW slot branch and the _read/_write paths never compiled or run) and macOS (the parent watchdog thread); the release bundle with the package and EcoTest_TestRunner not built; native/JVM runners built by 09's eco-test front end need the bootstrap eco (--exposed-types), so they were built here with Stage 1 + eco-boot-native / eco-jvmc directly. Found, not fixed (outside this plan): concurrent first staging of a new --local-package into a fresh ECO_HOME races (ENOTEMPTY / file not found, Builder/Deps/Details.elm seedLocalPackage), hit by run-jvm-e2e.js"
---

# eco 0.3.0 explorations 10: the `eco/test` package and the test worker

Part of the series indexed in `plans/eco-0.3.0-elm-explorations.md` (outline C2; decisions D8,
D11, D12, D13).

**Depends on:**
- 05: `Test.Runner` must compile and run natively, because the worker calls it for every test;
- 09: the generated `Runner.elm` and the `--local-package eco/test=…` wiring.

**Depended on by:** 11 (the supervisor speaks the protocol, reads the files and the slot defined
here, and assembles reports from the per-result text the worker renders), 12 (the JVM and JS
workers are this plan's kernel on those backends; the corpus uses `Test.Indexed`).

**Rulings applied (master, 2026-12-16).**
- **M3 (plain `Test` values).** `Test.Internal` (the `ElmTestVariant__*` constructors) is not in
  elm-explorations/test's `exposed-modules`, and `Test.elm` has `type alias Test = Internal.Test`, so
  outside the package nothing can read a `Test`'s children or labels. Each worker therefore calls
  `Test.Runner.fromTest` once, as elm-test-rs's runner does, and walks the resulting `List Runner`
  with a cursor in ascending id order. No kernel reads `Test` internals and there is no fork of
  elm-explorations/test. A plain suite costs O(tests) memory per worker; 10^7-10^8 tests is
  `IndexedSuite`'s job only.
- **M4 (`Test.Indexed` is copyable).** stock `elm` downloads only from package.elm-lang.org and
  refuses kernel code outside `elm/*` and `elm-explorations/*`, so elm-test-rs cannot build a module
  that imports `eco/test`. `Test.Indexed` is one pure-Elm file with no kernel and no import of the
  worker modules (`eco-test/package/src/Test/Indexed.elm`); a stock-Elm project copies it into a
  source directory listed only for elm-test-rs. Two copies in one eco build would be a duplicate
  module, so the README tells users of both tools to keep the copy out of the eco build; 12's
  corpus does exactly this.
- **M2 (fuzz inputs).** Natively and on the JVM the 64-bit `Bitwise` changes elm/random and the FNV
  label hash, so the same `--seed` draws other fuzz inputs than elm-test-rs. The seed *rules* below
  are elm-test-rs's, so `--target js` matches exactly and native/JVM runs are deterministic within
  eco.

## Current state (verified 2026-12-16)

**elm-explorations/test 2.2.1.**
- `Test.Runner` exposes:
  - `Runner = { run : () -> List Expectation, labels : List String }` (labels innermost-first);
  - `SeededRunners = Plain | Only | Skipping (List Runner) | Invalid String`;
  - `fromTest`, `getFailureReason`, `getDistributionReport`, `isTodo`, `formatLabels`, `fuzz`,
    `simplify`.
- **`fromTest runs seed test`:**
  - `Invalid` happens only when `runs < 1`;
  - otherwise it runs `distributeSeeds`, gives `Only` if anything was under `only`, else `Skipping`
    if anything was skipped, else `Plain`, and builds the runner list with
    `List.concatMap fromRunnableTree`;
  - each `run` goes through `Elm.Kernel.Test.runThunk` (05).
- **`distributeSeedsHelp`:**
  - A `FuzzTest` takes `Random.step Random.independentSeed seed` and passes the next seed on.
  - The *first* `Labeled` on a path (`hashed = False`) replaces the seed with
    `Random.initialSeed (fnvHash intFromSeed (fnvHashString fnvInit label))`, where `intFromSeed` is
    `Random.step (Random.int 0 Random.maxInt) seed`. It hands the *unchanged* seed back to its
    siblings.
  - Deeper labels pass the seed through.
  - `Batch` threads the seed left to right with `++`.
  - `Skipped` goes through the motions, then moves its runnables to `skipped`.
- **Every public constructor of a fuzz or unit test wraps it in `Labeled`:** `Test.test`
  (`Test.elm`) and `Test.Fuzz.fuzzTest`. `Test.todo` and the validation failures are unlabeled
  `UnitTest`s, which take no seed.
- So **every top-level labeled entry of the root `Test.concat` starts from the run's own seed,
  hashed with its label.** Nothing at the top level moves the seed.
- **Validation happens at construction, not in `fromTest`:**
  - `describe` trims, and fails on a blank name (`BadDescription`) or an empty list (`EmptyList`);
  - `describe` runs `Internal.duplicatedName` on its children;
  - `Test.concat` fails on an empty list or duplicate names, replacing *the whole concat* by one
    failing unlabeled test.

**mpizenberg/elm-test-runner 6.0.0** (`~/.elm/0.19.1/packages/mpizenberg/elm-test-runner/6.0.0`,
BSD-3-Clause). It is the only version in `~/.elm`, where the fetched elm-test-rs 3.0.1 binary put it, so 3.0.1 is taken to use 6.0.0. This is inferred from the cache, not from 3.0.1's source.
- Dependencies: `elm/core`, `elm/json`, `elm/random`, `elm-explorations/test`.
- `SeededRunners.fromTest` calls `Test.Runner.fromTest fuzzRuns (Random.initialSeed initialSeed)`,
  filters `Plain` and `Skipping` runners with `List.any (String.contains pattern) labels` (never
  `Only`), and makes an `Array`.
- `Result.TestResult` is `Passed {labels, duration, logs, distributionReports}` or
  `Failed {labels, duration, logs, todos, failures, distributionReports}`. A todo is a `Failed` with
  `todos`. `fromExpectations` builds it; `setLogs` and `setDuration` fill those fields.
- The reporters' interface is `{ onBegin, onResult : TestResult -> Maybe String, onEnd }`. Their
  modules are `Reporter/ConsoleColor`, `ConsoleDebug`, `Json`, `Junit`, `Exercism`, over
  `Vendor/*` (`Diff`, `ConsoleFormat`, `XmlEncode`, …). The vendored files carry their own licence
  files (`LICENSE_node-test-runner`, `LICENSE_xml`).

**Kernel Tasks in eco packages:**
- Elm side: `kIsTerminal = Eco.Kernel.Terminal.isTerminal` (`system-kernel/src/Terminal.elm`).
  Packages whose author is `eco` may use kernels (`Compiler/Elm/Package.elm` `isKernel`).
- C++: `runtime/src/platform/TaskBinding.hpp` provides `makeBinding<Body>` and
  `makeBindingRaw<Body>(bits, kind)`, plus the async variants. Example:
  `system-kernel/src/eco-system/Terminal/TerminalExports.cpp`
  (`Eco_Kernel_Terminal_isTerminal` → `makeBindingRaw<terminalIsTerminalBody>`), with
  `ECO_KERNEL_GUARD` and `ECO_SYSTEM_BODY_GUARD`. No IO may happen when the Task is built
  (KERNEL_TASK_IO_001).
- Java: `Tasks.sync(() -> Task.succeed(…))` (`runtime/jvm/src/eco/runtime/platform/Tasks.java`).
  Example: `system-kernel/jvm/src/eco/kernel/system/Terminal.java`.
- JS: `__Scheduler_binding(function(callback) { callback(__Scheduler_succeed(x)); })` in
  `system-kernel/src/Eco/Kernel/Terminal.js`.
- JVM name binding: `runtime/src/codegen/jvm/JvmSymbols.cpp` `kernelBindingRules` has one
  `Eco_Kernel_` row per package, listing its modules. A module in no row is an error.

**Debug.log output:**
- **Native:** `Elm_Kernel_Debug_log` (`elm-kernel/src/core/DebugExports.cpp`) and the `eco.dbg` op
  write through `output_text` (`runtime/src/allocator/RuntimeExports.cpp`).
  - That goes to the thread's `std::ostringstream*` set by `eco_set_output_stream`
    (`RuntimeExports.h`), else to stderr.
  - `EcoRunner.cpp` already uses it for capture.
  - `Debug.todo` bypasses it and writes straight to stderr.
- **JVM:** `DebugOutput` (`runtime/jvm/src/eco/runtime/DebugOutput.java`) writes to a thread-local
  `CAPTURE` `StringBuilder` if set, else to `System.err`. `capture(Runnable)` is the only public
  entry today.
- **JS:** elm/core's `Debug.log` calls `console.log`, which is stdout under node.

**Scheduler.** `runtime/src/platform/Scheduler.cpp` `stepProcess` is a loop. `andThen` frames live in
a heap list, and a right-nested `andThen` chain (`step |> andThen (\_ -> loop …)`) runs in constant
frames.

**Other facts.**
- `runtime/src/platform/Spawn.hpp` is used by 11.
- There is no shared-memory helper in the runtime. `test/SpawnedChildren.hpp` `mapResultFile`
  maps a file with `mmap MAP_SHARED` / `CreateFileMappingW`, which is the pattern copied here.
- `eco_terminate_process` calls `std::exit` on POSIX, so `atexit` handlers run after `Debug.todo`
  and `eco_crash`; `abort()` and signals skip them, and on Windows it calls `TerminateProcess`,
  which skips them too.
- On the JVM, `EcoMain.terminate` (every end: normal, `Debug.todo`, `Rt.crash`, an uncaught stack
  overflow) runs the `EcoMain.addExitHook` hooks before `Runtime.halt`.
- stdout is not reserved for the program's own output: `GCStats.cpp` prints its tables with
  `std::cout` in GC-statistics builds.

## Design

### 1. The package `eco/test` (`eco-test/package/`)

`elm.json`:
```json
{ "type": "package", "name": "eco/test", "summary": "Indexed test suites and the eco-test worker",
  "license": "BSD-3-Clause", "version": "1.0.0",
  "exposed-modules": [ "Test.Indexed", "Eco.Test.Worker" ],
  "elm-version": "0.19.0 <= v < 0.20.0",
  "dependencies": { "elm/core": "1.0.0 <= v < 2.0.0", "elm/json": "1.0.0 <= v < 2.0.0",
                    "elm/random": "1.0.0 <= v < 2.0.0",
                    "elm-explorations/test": "2.0.0 <= v < 3.0.0" },
  "test-dependencies": {} }
```

Layout:
- `src/Test/Indexed.elm` (pure, kernel-free, one file; M4);
- `src/Eco/Test/Worker.elm` (the runner);
- `src/Eco/Test/Internal/*.elm`: the vendored elm-test-runner 6.0.0 modules (`Result`,
  `Failure`, `Reporter/*`, `Vendor/*`), renamed under `Eco.Test.Internal.` so that they never clash
  with a user's own `mpizenberg/elm-test-runner`, with the licence files copied beside them;
- `src/Eco/Kernel/TestRunner.js`;
- `cpp/TestRunner/TestRunnerExports.cpp`;
- `jvm/src/eco/kernel/test/TestRunner.java`;
- `LICENSE`.

### 2. `Test.Indexed` (D11, M4)

```elm
module Test.Indexed exposing (IndexedSuite, indexed, toTest, name, size, label, testAt)

type IndexedSuite
    = IndexedSuite { name : String, size : Int, build : Int -> Test }

{-| `indexed name n f` is the suite of the tests `f 0` … `f (n - 1)`. A negative `n` is 0. -}
indexed : String -> Int -> (Int -> Test) -> IndexedSuite

{-| The label of index `i`: `String.trim (name ++ " #" ++ String.fromInt i)`, which is the label
`Test.describe` gives it (`describe` trims its description). -}
label : Int -> IndexedSuite -> String

{-| The test of index `i`, as eco-test runs it: `Test.describe (label i suite) [ f i ]`.
`Nothing` outside `[0, size)`. -}
testAt : Int -> IndexedSuite -> Maybe Test

{-| The whole suite as one ordinary `Test`, for elm-test-rs and any other runner:
`Test.concat (List.map (\i -> Test.describe (label i suite) [ f i ]) (List.range 0 (size - 1)))`.
For `size == 0` that is `Test.concat []`, elm-test's "This `concat` has no tests in it" failure. -}
toTest : IndexedSuite -> Test

name : IndexedSuite -> String
size : IndexedSuite -> Int
```

(`label` takes the index first, as `testAt` and `Array.get` do.)

- **Why each index gets its own top-level label, and why the seeds then match (checked against
  `Test/Runner.elm` 2.2.1).** `distributeSeedsHelp` replaces the seed at the *first* `Labeled` on a
  path by `initialSeed (fnvHash intFromSeed (fnvHashString fnvInit label))`, where `intFromSeed` is
  drawn from the seed it was handed, and returns the *unchanged* seed to its siblings. `Batch`
  threads the seed left to right, but a `Labeled`, an unlabeled `UnitTest` (todo, validation
  failures), `Skipped` and `Only` all hand the seed back unchanged; only an unlabeled `FuzzTest`
  moves it, and no public constructor makes one (`Test.fuzz` and `Test.Fuzz.fuzzTest` wrap in
  `Labeled`). So in elm-test-rs's root `Test.concat [ …, toTest suite, … ]` every
  `describe (label i suite)` starts from the run's own seed, whatever precedes it, and its seed is
  `hash(runSeed, label i)`. Seeds are distributed by label hashing, not by position.
  - The worker builds `Test.concat [ thatTest ]` and calls `fromTest` with the run's seed. That
    gives the same seed, the same labels and the same in-index validation as the full tree, in
    O(1).
  - A design with one outer `describe name` would chain fuzz seeds through every earlier index, and
    could not be reproduced without replaying them.
- **An index whose test holds several tests** (`f i` a `describe`) gives several runners. Each is
  reported as `(id, sub)`. The id count up front is the number of indices, so the begin banner can
  undercount (documented in 11).
- **`size == 0`.** elm-test-rs runs `toTest` of an empty suite as one failing test (empty
  `concat`). eco-test gives such a suite one id whose test is `toTest suite`, so both report the
  same single failure.
- **Limits** (D11): `Test.only`/`Test.skip` inside `f i` apply only within index `i`, while under
  elm-test-rs an `only` anywhere restricts the whole run. So a suite using `only` or `skip` inside
  `f` is not compared with elm-test-rs (12's `indexed` project uses neither).

### 3. The worker (`Eco.Test.Worker`)

```elm
type alias Program = Platform.Program () Model Msg
worker : { plain : List Test, indexed : List IndexedSuite } -> Program
```

**`Model` holds nothing (`()`).** `init` returns one `Task.perform` of the whole run; the run's state
lives only in the Task chain's arguments. If the runner list were in the `Model`, the runtime would
keep its head alive for the whole run and the "prefix becomes garbage" property below would be
lost.

**Start-up:**
1. `TestRunner.start ()` gives the configuration JSON (§5). It is decoded into
   `{ seed, fuzz, filter, report, verbosity, recordAll }`.
2. **Plain part.**
   - `plain = []`: there is no plain test.
   - Otherwise `Test.Runner.fromTest fuzz (Random.initialSeed seed) (Test.concat plain)`.
   - Filter `Plain` and `Skipping` runners as elm-test-runner's `SeededRunners.filterRunners` does
     (`List.any (String.contains pattern) runner.labels`), never `Only`.
   - The plain count `P` is the filtered length.
3. **Indexed part.** The suites in the order given (09 sorts them by `Module.name`), each with
   `size` (an empty suite counts 1, §2).
4. **Duplicate names across the root.** elm-test-rs's root is
   `Test.concat (plain ++ List.map toTest indexed)` (sorted together). `Test.concat` checks the names
   of its whole list, flattening `Batch`es (`Internal.duplicatedName`), and on a duplicate replaces
   **the whole root** by one unlabeled failing test (`Invalid DuplicatedName`, description
   `"A test group contains multiple tests named '<n>'. Do some renaming so that tests have unique
   names."`, one line per name in `Set` order). That is a run of kind `Plain` with one failing
   test, not an `Invalid` run. `Test.concat plain` already does this among the plain tests. Across
   the root the worker checks:
   - two suites with the same `name` (all their labels collide);
   - a plain runner whose outermost label is `label i suite` for some `i` in range (parse
     `<name> #<digits>`; O(plain runners)).
   On a collision the worker announces a run of exactly one id, whose result is that failure
   (names listed up to 100, then `… and N more`, a documented difference for huge suites). Names
   hidden in skipped or not-`only` plain tests are not visible in the runner list (M3), so such a
   collision is not detected; documented.
5. **Kind.** That of the plain part (`Plain`, `Only`, `Skipping`).
   - If it is `Only`, the indexed suites are not run, as elm-test-rs would run only the `only`
     tests of the whole root (an `only` inside an indexed test is the §2 limit). Their ids are still
     allocated but not queued.
   - `Invalid` happens only for `runs < 1`, which the CLI rejects; the worker still reports it.
6. `TestRunner.announce (P + Σ sizes) kindJson` tells the supervisor the count, the kind, and the
   table `[{ "name", "first", "size", "queued" }]` of id ranges.

**Ids.** The plain runners are `[0, P)` in `fromTest` order (elm-test-rs's ids for the same
`--filter`; `--only-id` ids are only meaningful with the same filter and test files). Suite `k` is
`[first_k, first_k + size_k)`.

**The loop** (right-nested `andThen`, constant frames, one id at a time):
```elm
loop : State -> Task Never ()
loop state =
    TestRunner.next ()
        |> Task.andThen (\cmd -> runCommand state cmd |> Task.andThen loop)

runIds : State -> Int -> Int -> Task Never State      -- ids a .. b-1
runIds state a b =
    if a >= b then Task.succeed state
    else runOne state a |> Task.andThen (\s -> runIds s (a + 1) b)
```
A range is never built as a list of Tasks or a left-nested chain: each id's Task is created when
the previous one completes. On every backend a synchronous binding's completion is queued, not
called recursively (JS `_Scheduler_enqueue` has a working guard; `Scheduler.cpp` `stepProcess`
loops; the JVM event loop runs posted work), so neither the C stack nor the scheduler's frame list
grows with the number of tests.

**Running one id `i`:**
1. **`TestRunner.enter i`** before anything is built: the slot says `building` for `i` (§7). A
   crash while `f i` or the runner list is evaluated is then blamed on `i`, not on "between tests"
   (which would requeue `i` and crash again forever).
2. **Find the runners.**
   - *Plain:* `State.remaining : List Runner` and `State.position : Int`; drop `i - position`.
     A request below `position` (only possible if the supervisor breaks its ordering rule, 11 §2)
     rebuilds the list with `fromTest` and drops from 0: slow, but correct.
   - *Indexed:* `testAt (i - first) suite`, then `fromTest fuzz (Random.initialSeed seed)` on
     `Test.concat [ thatTest ]`, the filter applied as above. This may give 0 runners (the filter
     removed it), 1, or more.
3. **For each runner, as sub-index `s`:**
   - `TestRunner.begin i s` returns a token Int (the slot says `running`; log capture starts).
   - The callback uses the token in the expression that runs the test, so the call cannot be
     floated above `begin`: `if token < 0 then [] else runner.run ()`.
   - `TestRunner.finish ()` gives `( durationMs, logs )` (the slot says `reporting`).
   - Build `TestResult` with the vendored `fromExpectations`, `setDuration`, and `setLogs`.
     elm-test-rs's runner keeps one log entry per `Debug.log` call (`console.elmlog`, each ending
     in `"\n"`). The capture stream has no call boundaries, so the worker splits at `"\n"`; this
     differs from elm-test-rs only when a `Debug.log` tag itself contains a newline (JUnit and
     Exercism join entries with `"\n"`); documented.
   - Classify as `Result.summary` does: a result counts as failed when it has failures and as todo
     when it has todos, possibly both (`accumStats`); the JSON reporter's `status` is `todo` when
     there are todos, else `fail`.
4. **Report.**
   - A pass whose text is empty for the active reporter, without `recordAll`: `TestRunner.pass i s`.
   - Otherwise `TestRunner.record i s json`, with the record of §6.1.
   - Then the slot goes back to `idle`. A crash while the text is rendered (the vendored `Diff`
     on huge strings, a stack overflow in `Debug.toString`) is still blamed on `(i, s)`.
5. **A filtered-out index.** A plain runner is never in `[0, P)`. An indexed one gives
   `TestRunner.skipFiltered i` (no record; it is counted as filtered).
6. **A labels request.** Find the runners as in step 2 without running them and *without moving
   the cursor* (the remaining ids of the replacement's requeued work may be lower), and
   `TestRunner.labels i json`, where json is the list of label lists. 11 uses this to name a test
   that crashed; it is never sent for an id that crashed while `building`.
7. **After a caught `StackOverflowError` on the JVM** (05, Design 3) the worker records that test
   and exits with code 0 after flushing, as if told `stop`; the supervisor starts a fresh worker
   for the rest of the range.

**Memory per worker:**
- plain: the test tree (a CAF, kept for the whole run), plus the runners not yet reached. The peak
  is during `fromTest`, when the tree, `distributeSeeds`'s `RunnableTree` list and the runner list
  are all live: roughly three times the tree. At 10^7 plain tests that is several GB per worker and
  N workers hold N copies, so plain suites of that size need few workers; that is M3's bound.
- indexed: O(1) beyond the current test;
- results never stay in the heap.

### 4. The kernel `Eco.Kernel.TestRunner`

| Function | Type (Elm side, first use defines it) | Effect |
|---|---|---|
| `start` | `() -> Task Never String` | Reads the config line from stdin; opens the result file, log file and slot it names; registers the exit flush; returns the line |
| `announce` | `Int -> String -> Task Never ()` | Writes the `ready` line (§5) |
| `next` | `() -> Task Never ( Int, Int, Int )` | Flushes the result buffer, writes `done` for the previous command, reads the next command: `(kind, a, b)`; on `stop` or end of input it flushes and exits 0 |
| `enter` | `Int -> Task Never ()` | Slot: `id = i`, `sub = -1`, `phase = building`, `testsStarted += 1` |
| `begin` | `Int -> Int -> Task Never Int` | Slot: `sub = s`, `phase = running`, `logStart` = log file size; starts log capture and the duration clock; returns `i` |
| `finish` | `() -> Task Never ( Float, String )` | Stops capture; duration in ms; appends the captured text to the log file; slot `phase = reporting` |
| `pass` | `Int -> Int -> Task Never ()` | Adds the result to the pending pass run (§6); slot `phase = idle` |
| `record` | `Int -> Int -> String -> Task Never ()` | Appends a `Record` frame (with the log range of the last `finish`); slot `phase = idle` |
| `skipFiltered` | `Int -> Task Never ()` | Adds to the filtered count of the range; slot `phase = idle` |
| `labels` | `Int -> String -> Task Never ()` | Appends a `Labels` frame; slot `phase = idle` |

`next`'s triple is `(0, a, b)` for `run a b`, `(1, i, s)` for `resume i s` (§5), `(2, i, 0)` for
`labels i`.

All but `next` build a synchronous binding (`makeBindingRaw` / `makeBinding` natively, `Tasks.sync`
on the JVM, `__Scheduler_binding` calling back at once in JS). `next` blocks on the supervisor, so it
is built as the backend's blocking form: natively `makeBinding` is acceptable (the eco thread has
nothing else to do, and a worker has no other effects); on the JVM `Tasks.blocking` (blocking IO
runs on a service thread, JVM_SCHED_002); in JS an async binding fed by a `process.stdin` `'data'`
listener (a synchronous `fs.readSync(0)` on a pipe can fail with `EAGAIN`, and fails on Windows).
Nothing happens when a Task value is built (KERNEL_TASK_IO_001).

The kernel's process state is not visible to Elm, which reaches it only through Tasks (Elm stays
immutable). That state is the fds, the buffers, the slot pointer, the capture stream and the start
time.

**Orphans.** A worker whose supervisor died sees end of input on stdin at its next `next` and exits.
A worker stuck in an endless test never reads stdin, so the kernel also arranges to die with its
parent: natively `prctl(PR_SET_PDEATHSIG, SIGKILL)` at `start` on Linux (then a `getppid()` check
for the race), a watchdog thread polling `getppid()` on macOS; on the JVM a daemon thread that
checks `ProcessHandle.current().parent()` once a second and calls `Runtime.halt`; on Windows the
supervisor's kill-on-close Job (`SpawnSpec::killTreeOnRelease`, 11). In JS an endless test blocks
the only thread, so a JS worker can be orphaned until it is killed; documented.

**Log capture by backend:**
- **Native:** `eco_set_output_stream(&capture)` at `begin`; restore the previous stream at `finish`.
  An `atexit` handler, registered at `start`, flushes the result buffer and the partial capture
  (appended to the log file, from the slot's `logStart`). So a `Debug.todo` or `eco_crash` (both
  `std::exit` on POSIX) keeps the crashing test's logs and every record before it. A SIGSEGV or
  SIGABRT loses the unflushed buffer, and on Windows `eco_terminate_process` uses `TerminateProcess`,
  which skips `atexit`; 11 re-runs the lost ids (§6).
- **JVM:** add `DebugOutput.beginCapture()` / `endCapture() : String` (the existing `capture`
  becomes a wrapper). The flush at exit is an `EcoMain.addExitHook` hook: `EcoMain.terminate` runs
  the exit hooks before `halt`, so a crash outside `runThunk` (a crash while building an indexed
  test, a stack overflow outside a test) still flushes. (`Runtime.addShutdownHook` would not run:
  `halt` skips shutdown hooks.)
- **JS:**
  - At module load, the kernel replaces `console.log` with a function that appends to the capture
    buffer while capturing, and writes to fd 2 with `fs.writeSync` otherwise. So stdout stays the
    control channel.
  - Exceptions are caught by the package's own `runThunk`.
  - `process.on('exit')` flushes.

**The C++ library.** `eco-test/package/cpp/TestRunner/TestRunnerExports.cpp` builds the static
library `EcoTest_TestRunner`, defined in `eco-test/CMakeLists.txt` like `eco_experimental_module`:
it links `EcoSystem_Core` and includes `system-kernel/src`, `runtime/src` and `eco-kernel/src`.

### 5. The worker protocol

There is one worker process per slot. Its stdin and stdout are pipes from the supervisor, and its
stderr is a pipe the supervisor drains (11).

**Framing.** stdout is not guaranteed to be ours alone: the native runtime's GC statistics print
with `std::cout` (`GCStats.cpp`) in builds that have them, and a runtime or JVM warning may land
there. Every protocol line therefore starts with the marker `\x1eET1 ` (record separator, then
`ET1 `); the supervisor copies any other stdout line into the worker's stderr file and ignores it.

- **Supervisor → worker (stdin, text lines):**
  - line 1, the config, one JSON object:
    `{"version":1,"worker":3,"seed":…,"fuzz":…,"filter":null|"…","report":"consoleColor"|…,`
    `"verbosity":0,"recordAll":false,"results":"<path>","log":"<path>","slot":"<path>"}`;
  - then `run <a> <b>` (ids `a` to `b - 1`, from sub 0), `resume <i> <s>` (id `i` from sub `s`,
    used after a crash inside a multi-runner indexed id), `labels <i>`, `stop`.
- **Worker → supervisor (stdout):**
  - `\x1eET1 ready <count> <json>` once, after `announce`;
  - `\x1eET1 done <b> <resultsBytes> <logBytes>` after each command. It means: every frame up to
    `resultsBytes` is complete and flushed.
- Every worker announces; all must give the same count, kind and table (a mismatch is a tool
  error: a non-deterministic test tree). 11 starts all workers at once rather than waiting for
  worker 0's count, so the start-up `fromTest` is paid once in wall time, not twice.

### 6. The result file (per worker, binary, append-only, little-endian)

Each frame is a 48-byte header followed by a payload:

| Offset | Field |
|---|---|
| 0 | `u8 magic = 0xE7` |
| 1 | `u8 kind` |
| 2 | `u16 reserved` |
| 4 | `u32 payloadBytes` |
| 8 | `i64 id` |
| 16 | `u32 sub` |
| 20 | `u32 reserved` |
| 24 | `u64 durationNs` |
| 32 | `u64 logOffset` |
| 40 | `u64 logBytes` |

Kinds:
1. **PassRun.** `id` is the first id. Payload: `u64 count` and `u64 durationSumNs`. It covers
   `count` consecutive ids that each gave exactly one runner, at sub 0, which passed. A run ends at
   a gap, at any other frame, or at the end of a command.
2. **Record.** The payload is the UTF-8 JSON of §6.1.
3. **Labels.** The payload is a JSON list of label lists.
4. **RangeDone.** `id` is the range end. Payload: `u64 filtered`, `u64 results` (the number of
   results in the range, subs included), then 40 × `u64` duration histogram counts (bucket `k` =
   durations in `[2^k, 2^(k+1))` µs, bucket 0 also holding 0).
5. **Pass.** One passing result `(id, sub)` that a PassRun cannot hold (an id with several
   runners). No payload.

The supervisor reads only up to the `resultsBytes` of the last `done`, plus, after a crash, every
complete frame beyond it.

**6.1 The record JSON** (one object; 11 owns how it is reported):
```json
{ "status": "pass" | "fail" | "todo",
  "failed": true, "todo": false,
  "labels": [ "innermost", "…", "outermost" ],
  "durationMs": 1.25,
  "failures": [ <elm-test-runner Failure.encode> ],
  "todos": [ "…" ],
  "distributionReports": [ <elm-test-runner encoding> ],
  "logs": [ "…\n" ],
  "text": "<the active reporter's per-result output, or null>",
  "kind": "Only" | "Skipping" }        // present only for an indexed test whose own tree used only/skip (§9)
```
- `status` is the JSON reporter's (`todo` if there are todos, else `fail`, else `pass`); `failed`
  and `todo` are `Result.summary`'s two independent counts.
- `labels` are innermost-first, as `TestResult` holds them.
- `failures` and `distributionReports` use the vendored encoders unchanged (`Constructor`/`A1`
  form), so 11 can reproduce any reporter that needs structure.
- `text` is what the vendored reporter returns for this one result:
  - `consoleColor`/`consoleNoColor`/`consoleDebug`: `onResult`;
  - `json`: the `testCompleted` line;
  - `junit`: the `<testcase>` element (a small helper split out of the vendored `Junit.summary`);
  - `exercism`: the test's object, as `Encode.encode 2` would print it at depth 0 (11 re-indents
    it).

  The worker computes the text, so 11 needs no port of `Diff.elm` or the formatters.

### 7. The shared-memory slot

The supervisor creates `slot-<w>` (4096 bytes, zeroed) in the results directory. Natively and on
the JVM both sides map it shared; JS writes it with positioned writes (below). The layout is given
by byte offsets, not by a C++ struct, because three languages write it:

| Offset | Field | Written by |
|---|---|---|
| 0 | `u32 magic` = `'ETS1'` | supervisor |
| 4 | `u32 version` = 1 | supervisor |
| 8 | `u64 seq`: seqlock, odd while a write is in progress | worker |
| 16 | `i64 id`: -1 when idle | worker |
| 24 | `i32 sub`: -1 while building | worker |
| 28 | `u32 phase`: 0 idle, 1 building, 2 running, 3 reporting | worker |
| 32 | `u64 testsStarted`: incremented by `enter` | worker |
| 40 | `u64 logStart`: log file size at `begin` | worker |
| 48-63 | reserved | |

- A write is: `seq` += 1 (odd), the fields, `seq` += 1 (even), with release ordering on the last
  store. The supervisor retries a read whose `seq` is odd or changed (acquire loads).
- **There is no time in the slot.** The supervisor times tests itself: it notes, with its own clock,
  when it first saw the current `(testsStarted, phase)`; a timeout is that pair unchanged for longer
  than `--timeout`. So no clock has to agree across processes (Java's `System.nanoTime` and node's
  `hrtime` are `mach_absolute_time` on macOS, not `CLOCK_MONOTONIC`).
- **Native:** `std::atomic_ref<uint64_t>` (C++20) on the mapped words; `static_assert` that
  `std::atomic_ref<uint64_t>::is_always_lock_free`.
- **JVM:** `FileChannel.map` (`MappedByteBuffer`) with
  `MethodHandles.byteBufferViewVarHandle(long[].class, ByteOrder.LITTLE_ENDIAN)`: `setRelease` /
  `setVolatile` on the 8-aligned words (direct buffers support these access modes for aligned
  indexes).
- **JS:** node has no `mmap`. The kernel keeps the 64 bytes in a `Buffer` and does three
  `fs.writeSync(fd, buf, off, len, position)` calls per update: `seq` (odd), the fields, `seq`
  (even). Writes through the page cache are coherent with the supervisor's shared mapping on Linux
  and macOS, and each syscall completes before the next starts, so the seqlock order holds. This
  is about six syscalls per test; the JS target is not a scale target.
- Windows: the same, through `CreateFileMappingW` natively; `WriteFile` and a mapped view of a
  local file are coherent. Unverified, low priority.

### 8. Seeds (D13, M2)

- **Plain tests:** `fromTest fuzz (Random.initialSeed seed) (Test.concat plain)`. elm-test-rs's
  root is `Test.concat` of plain and indexed tests together, but seeds depend only on each
  top-level label (§2), so splitting the root does not change any seed (on JS; M2).
- **Indexed tests:** `fromTest fuzz (Random.initialSeed seed) (Test.concat [ thatTest ])`. Equal to
  elm-test-rs on `toTest suite` (§2).
- `--fuzz` is `runs`. `fuzzWith` overrides it per test, as in elm-test.

### 9. Only, skip, todo, invalid

- A todo is a `Failed` result with `todos`. It counts as todo, and it makes the run fail with exit 2
  (11).
- `Only` and `Skipping` come from the plain part's `fromTest`. Inside an indexed test they come from
  that index's own `fromTest`; the worker reports them as a flag in the record
  (`"kind":"Only"|"Skipping"`), and 11 makes the run's kind not `Plain` (§2 limit).
- Duplicates across the root: §3 step 4 (a failing test, not `Invalid`).
- `Invalid`: only `runs < 1`.

## Steps

1. **Package skeleton.** Create `eco-test/package/elm.json`, `LICENSE` and `src/Test/Indexed.elm`,
   with full doc comments.
   - Add a pure-Elm test project `eco-test/package/tests/` (run with elm-test-rs through 09's
     tooling once available, and stock elm before that).
   - It checks `toTest`/`testAt` labels, `size` for negative `n`, `toTest` of an empty suite, and
     that `fromTest` on `Test.concat [testAt i]` gives the same labels and seeds as the matching
     runner of `fromTest` on `Test.concat [plainBefore, toTest suite]` (a plain labeled test in front,
     to show that position does not matter). Compare through a fuzz test that fails on purpose with
     its first input, and the `given` text of both failures.
2. **Vendor elm-test-runner 6.0.0.**
   - Copy `Result.elm`, `Failure.elm`, `Reporter/*.elm` and `Vendor/*.elm` into
     `src/Eco/Test/Internal/`, renaming the modules, and keeping the licence files and a header naming
     the source and version.
   - Split the per-test helpers out of `Junit` (`encodeTestResult`) and `Exercism`
     (`toExercismResult` + `encodeExercismResult`), without changing their output.
   - The vendored `ConsoleDebug` uses `Debug.toString` on records and custom types; the worker is
     built with `--debug` (09), and the native typed printer must print them as JS does (05
     caveat 4).
   - Record the provenance in `eco-test/package/README.md`.
3. **`Eco.Test.Worker`.** Implement Design 3, 8 and 9 over the kernel names of Design 4.
4. **The C++ kernel** (Design 4–7):
   - `eco-test/package/cpp/TestRunner/TestRunnerExports.cpp` and the library `EcoTest_TestRunner`;
   - `eco-test/src/Slot.hpp` (the offsets of §7 as constants and accessors over `std::atomic_ref`)
     and `eco-test/src/ResultFrames.hpp` (the frame layout), shared by the kernel and 11;
   - the stdin reader uses `read(0, …)` with its own line buffer, not `FILE*`;
   - the protocol writer writes each line with one `write(1, …)` call, marker included.
5. **Wire the kernel library into every native consumer,** as `ECO_EXPERIMENTAL_MODS` is.
   - In `runtime/src/codegen/CMakeLists.txt`, add a list `ECO_TEST_MODS` (`TestRunner`).
   - Mirror every place that names `ECO_EXPERIMENTAL_MODS`, `EcoExperimental` or
     `experimental-kernel`. Today those are:
     - the root `CMakeLists.txt` (bundle archives);
     - `compiler/CMakeLists.txt` (the `eco` link);
     - `runtime/src/codegen/CMakeLists.txt` (`EcoBootConfig.h` lists, glibc variants,
       `eco-boot-native` dependencies);
     - `runtime/src/codegen/EcoNativeDriver.cpp` (its archive loops);
     - `system-kernel/CMakeLists.txt`;
     - `test/CMakeLists.txt`;
     - `test/aot_e2e_main.cpp`;
     - `test/eco-system/EcoSystemTest.hpp`;
     - the scripts `test/scripts/check-kernel-alias-arity.py`, `run-js-e2e.js`, `run-jvm-e2e.js`,
       `jvm-check-kernel-table.py`, `jvm-compile-corpus.sh`, `jvm-bootstrap-smoke.sh`,
       `jvm-box-census-programs.sh`, `js-kernel-overrides.test.js`, `test/embed/run-node-addon-tests.sh`.

     Re-grep before starting: the list may have grown.
   - **Guard scripts that hard-code kernel folders** (01 step 7 lists them). `eco-test/package/cpp`
     must be added to those that check properties every kernel C++ file must have:
     `check-kernel-abi-bool.sh` (Bool ABI), `check-root-bounded.py` (bounded rooting),
     `check-scanner-names.py`, `check-resolve-null-guards.sh`, `check-static-tls.sh` (the library
     links into the static `eco`-built programs) and `run-static-asserts.sh`. `check-large-body-access.sh`
     (large Bytes/String bodies; TestRunner reads none) and `check-kernel-homes.sh` (kernel home →
     folder map: add `TestRunner` → `eco-test/package`) are checked case by case at implementation.
   - Register the JIT symbols (`RuntimeSymbols.cpp`, or the generated table of
     `eco-run-jit-03` if it has landed).
6. **The JVM kernel.**
   - `eco-test/package/jvm/src/eco/kernel/test/TestRunner.java`;
   - `eco_jvm_add_sources(${CMAKE_CURRENT_SOURCE_DIR}/package/jvm/src)` in `eco-test/CMakeLists.txt`;
   - a binding row `{"Eco_Kernel_", "eco/kernel/test/", "", "", {"TestRunner"}}` in
     `JvmSymbols.cpp` `kernelBindingRules`. `jvm-check-kernel-table.py` reads that file but its jar
     regex is `eco/kernel/(eco|system|experimental)/`: widen it to include `test`. The hard-coded
     tables of `test/scripts/jvm-check-kernel-abi.sh` and `test/scripts/jvm-e2e/report.js`
     (`ECO_MODULE_PACKAGE`: `TestRunner` → `eco/test`) get the row by hand;
   - `DebugOutput.beginCapture/endCapture`; the exit flush through `EcoMain.addExitHook`;
   - `next` through `Tasks.blocking`; the parent watchdog thread (§4).
7. **The JS kernel.** `eco-test/package/src/Eco/Kernel/TestRunner.js`: `next` as an async binding
   over a `process.stdin` `'data'` listener; `fs.writeSync` on fd 1 (protocol), fd 2 (diverted
   `console.log`) and the three files.
8. **`Visibility.elm`.** Add `kernelUse` entries for the ten kernels (`start`, `announce`, `next`,
   `enter`, `begin`, `finish`, `pass`, `record`, `skipFiltered`, `labels`). Every one builds a
   `Task`, so each is `Inspects [ ( "elm/core:Platform", "Task" ) ]` in `inspectingKernels`, as
   `Process.sleep` is (01 checklist item 10), not `Transparent`.
   - **No primitive boxes** (`ECO_FORBID_PRIMITIVE_BOXES` = 1, `runtime/src/allocator/BoxPolicy.hpp`,
     REP_BOX_002). `begin` succeeds with an `Int`: natively through the unboxed form
     (`Elm_Kernel_Scheduler_succeed_Int` / `Scheduler::taskSucceedKind`), never by allocating an
     `ElmInt`. `next`'s `(Int, Int, Int)` and `finish`'s `(Float, String)` are tuples whose Int and
     Float fields are stored unboxed (heap fields may hold Int/Float unboxed), succeeded as a
     pointer. The JVM and JS kernels have no such rule but follow the same shapes.
9. **Kernel inventory.** Add `design_docs/elm_kernel_functions.csv` rows for `eco/test` (ten
   functions) and `kernel-license-audit.csv` rows (new code; the vendored Elm is recorded in the
   package README).

## Tests

- `eco-test/package/tests/` (step 1): the seed and label equivalence of `testAt` and `toTest`.
- **A kernel unit test,** `test/kernel/TestRunnerKernelTest.cpp`. It drives the C++ kernel with a
  fake stdin (a pipe), and checks:
  - frames, pass-run coalescing and RangeDone;
  - the slot's seqlock under a concurrent reader thread;
  - that the `atexit` flush writes a partial record (run in a child through `test/SpawnedChildren.hpp`
    that calls `std::exit(1)` mid-test);
  - that end of input on stdin ends the worker with code 0;
  - the slot offsets, read back through a plain byte view (the Java and JS writers' contract).
- **A worker E2E smoke test** in `test/eco-elm-explorations` (01's project). The config line names
  files, so the test uses a fixed relative directory (`results/` under the test's working
  directory) and the `-- STDIN:` directive (supported by the native harness, `run-js-e2e.js` and
  `jvm-e2e/directives.js`; not on Windows) to feed the config, `run 0 3` and `stop`. It checks the
  protocol lines on stdout and the exit code on native, the JVM and JS; the result file is decoded
  by 11's unit tests, not here.
- The full behaviour, through the supervisor, is 12's corpus.

## Gates

- `cmake --build build --target check` with `TEST_FILTER=TestRunner` and
  `TEST_FILTER=eco-elm-explorations`, output to `/tmp/test_output.txt`, once each.
- `check-jvm` filtered the same way; `run-js-e2e` with the same filter.
- `test/scripts/jvm-check-kernel-table.py`, `test/scripts/jvm-check-kernel-abi.sh` and
  `check-kernel-alias-arity.py` (the static checks `check` and `full` run).

## Corrections to the outline

- **D11's "walks it by index without building the runner list"** is not possible through the public
  API (M3); the runner list is built once per worker and released as it is consumed.
- **Decision 5's "elm-test-rs keeps working (`toTest`)"** needs `Test.Indexed` as a copyable,
  kernel-free module (M4).
- **C2.2's kernel functions** (`next`, `begin`, `report`, "log offsets") become `start`,
  `announce`, `next`, `enter`, `begin`, `finish`, `pass`, `record`, `skipFiltered`, `labels`.
  - `enter` marks a test as being built, so a crash while building is blamed on it.
  - Durations and logs must reach Elm before the result is formatted, because elm-test-runner's
    per-result text contains both. Hence `finish`.
  - `begin` returns a token, so the test cannot be evaluated before it.
- **C3.1's "label prefix table"** is not needed: each record carries its labels, and passes carry
  none.
- **Native `Debug.log` goes to stderr, not stdout**, and is captured in memory through
  `eco_set_output_stream`. There is no fd redirection.
- **D10 says a pass leaves only a bit.** That holds for the console reporter. JSON, JUnit and
  Exercism print every test, so with them each pass gets a record too (11).

## Unverified / risks

- **The token use of Design 3.3** (`if token < 0 then [] else runner.run ()`) makes the call depend
  on `begin`'s result, so no pass can float it above `begin`. Check with a test whose body logs, so
  the log must land between `begin` and `finish`.
- **The atomic slot words across processes.** `std::atomic_ref` on a `MAP_SHARED` mapping is
  lock-free and address-free on x86-64 and arm64. The static assert covers lock-freedom, not
  address-freedom, which the C++ standard leaves implementation-defined.
- **Re-running after a crash** re-runs ids whose results were lost in an unflushed buffer (11 §4).
  Tests are pure, so the result is the same; a test that passes or fails depending on memory
  pressure can give a different result the second time. Each id is still counted once (11's
  bitmap).
- **JS slot writes through `fs.writeSync`** are coherent with `mmap` on Linux and macOS. On Windows,
  `CreateFileMapping` views and `WriteFile` are coherent for local files; unverified, low priority.
- **Worker start-up cost.** Each plain-tree worker runs `fromTest` over the whole tree; at 10^6
  plain tests that time is paid N times in parallel. 12 measures it.
- **The vendored reporters must stay byte-identical to elm-test-runner 6.0.0.** elm-test-rs's source
  in `/work/elm-test-rs` (3.2.0) pins 6.0.1, while the fetched binary (3.0.1) uses 6.0.0. 12's
  corpus compares against the binary actually fetched.

## Review (2026-12-16)

Adversarial review against the tree, elm-explorations/test 2.2.1, elm-test-runner 6.0.0,
elm-test-rs and the master rulings.

**Changed:**
- PROBLEMs 1-3 replaced by M3, M4 and M2; corrections and references follow the rulings.
- **Seed claim verified and the argument written out** (§2): `distributeSeedsHelp` hashes the
  first label with the seed it is handed and gives siblings the unchanged seed; nothing reachable
  through the public API moves the seed at the top level, so seeds depend on labels, not position.
  The plain/indexed split of the root therefore keeps every seed (§8 was justified only by "the
  same call").
- **Duplicates were wrong** (§3 step 4, §9): `Test.concat` turns a duplicate into one failing
  unlabeled test that replaces the whole root, a `Plain` run with one failure, not an `Invalid`
  run. The worker now reproduces that; the detectable cases and the undetectable one (names hidden
  by skip/only, M3) are stated.
- **Empty suites** (§2): `toTest` of a size-0 suite is `Test.concat []`, a failing test under
  elm-test-rs; eco-test now gives it one id with the same failure instead of zero ids.
- **`only`/`skip` inside an indexed test** differs from elm-test-rs's whole-run `only`; stated as a
  limit and kept out of the corpus comparison.
- **Crash loops** (§3, §4, §7): a crash while building an indexed test or while rendering a result
  happened with `currentId = -1`, which 11 treated as "between tests" and requeued, so the same
  crash recurred forever. Added `enter` (phase `building`) and the `reporting` phase; the slot now
  stays set until the result is written.
- **Memory** (§3): the `Model` must hold nothing, or the runner list's head stays alive for the
  whole run; the loop is now one id per Task step (the earlier `runRange` was unspecified and could
  be built as a chain per range). Peak plain-suite memory (about three times the tree during
  `fromTest`) is stated.
- **Slot** (§7): replaced the C++ struct with implicit padding by a byte-offset table that Java and
  JS can write; removed the start time, because worker and supervisor clocks differ on macOS (Java
  and node use `mach_absolute_time`), and the supervisor now times tests itself. JS writes are
  spelled out (three positioned writes per update).
- **Protocol** (§5): stdout is shared with runtime output (`GCStats.cpp` uses `std::cout`), so
  protocol lines carry a marker; `resume <i> <s>` added for a crash inside a multi-runner id;
  `labels` no longer moves the cursor; end of input = stop; all workers announce.
- **Frames** (§6): a PassRun could not represent an id with several passing runners; added `Pass`
  and a `results` count in RangeDone. The record carries `failed`/`todo` separately, because
  elm-test-runner counts a result with both failures and todos in both.
- **Backends** (§4): `next` blocks, so it is `Tasks.blocking` on the JVM and an async binding in JS;
  the JVM flush uses `EcoMain.addExitHook` (the plan said `halt` skips shutdown hooks and the buffer
  would be lost; exit hooks do run); orphan handling added per backend.
- Gates named `jvm-check-kernel-table.sh`, which does not exist (`.py`); fixed. The `.py`'s jar
  regex must be widened to `eco/kernel/test/`, and the two hard-coded tables (`jvm-check-kernel-abi.sh`,
  `report.js` `ECO_MODULE_PACKAGE`) edited by hand. The guard scripts that hard-code kernel folders
  (01 step 7) are assigned.
- `Visibility.elm`: the kernels build Tasks, so they are `Inspects [Task]`, not `Transparent` as the
  plan said (01 checklist item 10). `begin`'s Int result must go through the unboxed succeed
  (`ECO_FORBID_PRIMITIVE_BOXES`, REP_BOX_002).
- `Debug.log` lines: splitting at `"\n"` differs from elm-test-rs's one entry per call when a tag
  contains a newline; stated.

**Still unverified:** that `std::atomic_ref` on a shared mapping and the JS positioned writes are
coherent on Windows; the cost of the slot writes per test (12 measures); whether the native typed
`Debug.toString` prints the vendored `ConsoleDebug` dumps as JS does (05 caveat 4).

## Implementation notes (2026-12-16)

### What was built

- **Package `eco-test/package/`** (`eco/test` 1.0.0): `elm.json`, `README.md` (purpose, kernels,
  vendored-file provenance table with the BSD-3 licences, every `eco:` change), `Test/Indexed.elm`
  (pure Elm, no kernel, copyable: M4), `Eco/Test/Worker.elm` (the worker; the Model holds nothing,
  one id per Task step, plain tests walked with a cursor over `fromTest`'s list in ascending id
  order: M3), `Eco/Test/Internal/*` (vendored elm-test-runner reporters and `SeededRunners`, each
  marked), the JS kernel, `tests/IndexedTest.elm` (15 stock-Elm tests).
- **Native kernel** `eco-test/package/cpp/TestRunner/`: `TestRunnerCore.cpp` (`WorkerIO`: stdin and
  stdout loops, frames, PassRun coalescing, the slot seqlock over a shared mapping, `Debug.log`
  capture through `eco_set_output_stream`, the `atexit` flush, parent-death handling
  (`PR_SET_PDEATHSIG` on Linux, a watchdog thread on macOS)) and `TestRunnerExports.{h,cpp}` (the ten
  `Eco_Kernel_TestRunner_*` entries; Int results through `succeedInt`, unboxed tuple fields, no
  primitive box). `cpp/CMakeLists.txt` defines `EcoTest_TestRunner` and the `EcoTest` interface
  library (`ECO_TEST_MODS TestRunner` in `runtime/src/codegen/CMakeLists.txt`).
- **Protocol headers** `eco-test/src/ResultFrames.hpp` and `eco-test/src/Slot.hpp` (shared with 11).
- **JVM kernel** `eco-test/package/jvm/src/eco/kernel/test/TestRunner.java` (`eco.kernel.test.TestRunner`
  in the runtime jar), `DebugOutput.beginCapture/endCapture` in `runtime/jvm`, the
  `JvmSymbols.cpp` row.
- **Compiler:** `Visibility.elm` (the ten kernels `Inspects [Task]`, `Eco.Test.Worker.Msg` checked
  safe); `KernelSetFacts.elm` ten `Inert` licences, with audit lines and pins in
  `kernel-license-audit.csv` / `kernel-license-files.csv` (step 9's "license-audit rows").
- **Inventories and guards:** `design_docs/elm_kernel_functions.csv` (10 rows),
  `design_docs/invariants.csv` (KERNEL_TASK_IO_001, JVM_KERN_001/002 name the new folder and package),
  every guard script that lists kernel folders or archives (abi-bool, root-bounded, scanner-names,
  resolve-null-guards, static asserts, large-body, static-tls, c-symbols, kernel-homes,
  alias-arity, jvm-check-kernel-table/abi, `report.js`).
- **Build wiring:** root `CMakeLists.txt` (`add_subdirectory(eco-test/package/cpp ...)`, four
  bundle blocks), `EcoNativeDriver.cpp` link lines, `compiler/CMakeLists.txt`,
  `test/CMakeLists.txt`; `eco-test/CMakeLists.txt` installs the package's LICENSE files and README.
- **Tests:** `test/kernel/TestRunnerKernelTest.{hpp,cpp}` (6 tests: frames and coalescing; logs,
  resume, labels; seqlock under a reader thread plus a torn-read check; slot byte offsets; end of
  input; the `atexit` flush in a spawned child), `test/eco-elm-explorations/src/EcoTestWorkerTest.elm`
  (E2E on all three backends), `eco-test/tests/worker/` (`drive.py`, a scripted supervisor that also
  replaces a retired JVM worker; `run-js.js`; `run-worker-tests.py`, the per-backend gate; ten
  fixture programs: Basic, Only, DupPlain, DupMixed, Empty, CrashBuild, CrashRun, Overflow,
  HundredK, Million).

### Building a worker without the bootstrap (for 11 and 12)

- Native: `GUIDA_JS_PATH=build/compiler/build-xhr/bin/guida.js node compiler/bin/index.js make
  src/X.elm --optimize --debug --output=X.mlir --local-package eco/test=eco-test/package`, then
  `build/runtime/src/codegen/eco-boot-native X.mlir -o X`.
- JVM: the same with `--config=<copy of test/jvm/eco-jvm-profile.json>`, then
  `build/runtime/src/codegen/jvm/eco-jvmc X.mlir -o X.jar`, run with
  `build/toolchain/jdk/bin/java -XX:+UseSerialGC -cp build/jvm/eco-runtime.jar:X.jar eco.program.Main`.
- JS (dev mode, M13): `make src/X.elm --output=X.js`, run with `node eco-test/tests/worker/run-js.js
  X.js [Module]`.
- The gate: `python3 eco-test/tests/worker/run-worker-tests.py --backend native|jvm|js`.

### Deviations

- **`enter` returns the id** (a token, like `begin`), so building a test cannot float above it.
- **PassRun** means "sub-runner 0 of each id passed"; an id with more runners writes `Pass` frames.
- **New line `retire <rb> <lb>`** (JVM only, M1): after a caught `StackOverflowError` the worker
  finishes the id, prints `retire` and exits 0; the supervisor replaces it (`drive.py`'s
  `rest_after_retire` is the model for 11's requeue: `resume k s+1`, then `run k+1 b`).
- **`done <end>`** is the id after the last one handled (the range end for `run`, the id after the
  suite for `labels`).
- **The duplicate-label list in `ready`** is capped at 100 entries, with no "and N more".
- **Plain ids always report kind `Plain`**; a record's `kind` field appears only for an indexed
  suite whose own `fromTest` gives Only/Skipping; the run's kind is in the ready table. Empty plain
  and indexed lists give `ready 0`; the "no tests" error stays 09/11's.
- **Core/Exports split** of the C++ kernel (the plan had one file); the kernel's CMake lives in
  `package/cpp/CMakeLists.txt`, added from the root, not from `eco-test/CMakeLists.txt` (which is
  added only with the compiler).
- **Crashes by backend:** native `Debug.todo` or a crash in a test or a build ends the process and
  the `atexit` flush writes the pending frames and the partial log; a native stack overflow is a
  SIGSEGV and its pending frames are lost (the supervisor re-runs them, §Unverified/risks). On the
  JVM and JS, elm-explorations/test's `runThunk` catches a crash inside a test's run, so CrashRun
  is a failing test ("threw an exception"), not a death.
- **`test/jvm/manifest.tsv`** row for EcoTestWorkerTest added by hand.

### Results (2026-12-16, this container; each command run once to a file unless noted)

- `build/test/test --filter TestRunnerKernel`: 6/6. `TEST_FILTER=TestRunner cmake --build build
  --target check`: 7/7 (the kernel suite plus EcoTestWorkerTest).
- `TEST_FILTER=eco-elm-explorations ... --target check`: 29/29 (2 XFAIL-NATIVE, pre-existing); the
  first run had 1 failure, my wrong expected byte count (520, actually 511), fixed in the test.
- AOT `run-aot-e2e` with `TEST_FILTER=EcoTestWorker`: 1/1.
- `run-js-e2e.js --project eco-elm-explorations`: 19 passed, 12 skipped, 0 failed.
- `run-jvm-e2e.js --suite eco-elm-explorations`: 27/27 on the second run (the first had 2 compile
  failures from the local-package staging race below; after touching the two test files, 27/27).
- `check-jvm`: 243/243 rows, unit checks green. `jvm-check-kernel-table.py` OK (23 modules in 4
  rows), `jvm-check-kernel-abi.sh` 77/77 + 21 twins, the six `check-jvm-*.sh` OK,
  `check-kernel-alias-arity.py` 436 kernels / 0 disagreements, `check-kernel-opaque.py`,
  `check-kernel-homes.sh`, `check-static-tls.sh` (796/1024), `check-kernel-license-manifest.sh`
  and the other guards OK.
- `elm-tests`: 918 + 22,668 passed, 0 failed (rerun after the licence rows: same).
  `eco-test-unit`: 35/35. Stage 1 (`guida`) builds with stock elm. Package tests
  (`elm-test-rs --project eco-test/package`): 15/15.
- `run-worker-tests.py`: native 37/0, JVM 35/0, JS 34/0. Memory flat in the count (M3): native
  10^5 0.28 s / 227,232 KiB, 10^6 2.43 s / 227,216 KiB (97 minor GCs, old generation flat);
  JVM 10^5 0.43 s / 83,744 KiB, 10^6 1.24 s / 86,404 KiB; JS 10^5 1.26 s / 66,676 KiB, 10^6
  11.61 s / 93,604 KiB under `--max-old-space-size=32`.
- **Parity:** native, JVM and JS give identical result bytes on the scratch suite and identical
  record texts for the console, consoleDebug, consoleColor, JUnit and Exercism reports of Basic.
  Against `elm-test-rs` 3.0.1 (`--seed 7 --fuzz 100 --report json`, 23 tests including a 20-id
  indexed fuzz suite reached through `toTest`): the JS worker's per-test JSON is identical (0 of 23
  differ, durations excluded); the native worker differs in 15 fuzz counterexamples (M2: fuzz
  parity holds on JS only).
- **09's front end with the real package:** `eco-test make --target js` (Stage 1 compiler) generated
  `Runner.elm` for a plain `Test` and an `IndexedSuite`, built it, and `drive.py` ran it: ready
  1003, 1002 pass, 1 fail. 09's `templates/Runner.elm` needed no change.
- `ECO_FORBID_PRIMITIVE_BOXES` is 1 by default (`BoxPolicy.hpp`); all native runs above ran with it.
- JVM `next` moved from `Tasks.sync` to `Tasks.blocking` (as the plan says): JVM gate 35/0 and the
  JVM E2E (`EcoTestWorker`) 1/1 after the change.

### Found, not fixed

- **Local-package staging race:** the first concurrent compiles that stage a new `--local-package`
  into a fresh `ECO_HOME` fail with `ENOTEMPTY` or "file not found .../eco/test/1.0.0/src/..."
  (`Builder/Deps/Details.elm`, local-package refresh), despite the registry lock; hit by
  `run-jvm-e2e.js`. Not this plan's code.
- The Overflow fixture on the JVM peaks at about 4.9 GB RSS and takes 4.4 s before the overflow is
  caught: the eco thread's stack is 1 GB (`EcoMain` `DEFAULT_STACK_MB`). 11 may want a smaller
  stack for workers.

### Unverified

- Windows: the `CreateFileMappingW` slot branch and the Win32 IO paths were never compiled or run.
- macOS: the parent watchdog thread.
- The release bundle with the package and `EcoTest_TestRunner` (not built here).
- Native and JVM runners built by 09's front end (need a native eco with `--exposed-types`, i.e. the
  bootstrap); built here with Stage 1 and `eco-boot-native` / `eco-jvmc` directly.
- Not run (per the brief): unfiltered `full`, `full-jvm`, `bootstrap`, `build-validate`,
  `tla-check-deep`.
