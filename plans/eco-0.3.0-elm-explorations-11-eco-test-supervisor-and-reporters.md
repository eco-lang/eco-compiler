---
status: partial
updated: 2026-12-17
remaining: "implemented; eco-test-unit and the real-worker integration (native, JVM, JS) green; the golden byte-for-byte replays were replaced by behavioural report tests on 2026-12-17 (Implementation notes), which found and fixed unescaped JUnit attribute values. Unverified: Windows (MappedFile/WorkerIo branches never compiled), macOS; 12's corpus gate (12's own target) not run; known gap: a signal in sub-runner s>0 of a multi-runner id loses the unflushed subs before s without the end check noticing"
---

# eco 0.3.0 explorations 11: the eco-test supervisor, the result stream and the reporters

Part of the series indexed in `plans/eco-0.3.0-elm-explorations.md` (outline C3; decisions D8,
D9, D10, D13).

**Depends on:**
- 09: the `eco-test` program, `RunConfig`, `runSupervisor`, `JsonWrite.hpp`;
- 10: the worker protocol, the result-file frames (`eco-test/src/ResultFrames.hpp`), the slot
  (`eco-test/src/Slot.hpp`), and the record JSON with its pre-rendered `text`.

**Depended on by:** 12 (the corpus compares the reports defined here; the scale runs measure the
memory bounds defined here; `--target jvm|js` only change the worker command line).

## Current state (verified 2026-12-16)

**elm-test-rs's supervisor** (`elm-test-rs/templates/node_supervisor.js`, `src/run.rs`):
- **Start-up.** Worker 0 starts and is asked `askTestsCount`.
  - Logs captured while setting up go to stderr between
    `"Debug logs captured when setting up tests: -----------\n"` and
    `"\n------------------------------------------------------\n"`.
  - `testsCount == 0`: it prints `No exposed values of type Test was found. Did you forget to expose them?`
    (stderr) and finishes. This also happens for an invalid run, which reports 0 tests; the
    reporter, restarted with kind `Invalid…`, still prints its invalid output (`onEnd (Err e)`:
    `Your tests are invalid: …` on the console), so an invalid run prints both.
  - A duplicate name in the root is not an invalid run: `Test.concat` replaces the whole root by one
    failing test, so the run has one result (10 §3 step 4).
  - Otherwise `min(workers, N)` workers are started, one test in flight each, ids handed out in
    ascending order.
- **Results** go to the Reporter in arrival order.
- **Exit code** (`ElmTestRunner.Reporter.errorCode`):
  - 2 when there are no results;
  - 0 when the kind is `Plain` and failed + todo is 0;
  - 2 otherwise.
  - The Rust side adds 1 for compile errors, usage errors, and a supervisor killed by a signal.
- With `-v`, it prints `Running duration (since Node.js start): <ms> ms` to stderr.

**elm-test-runner 6.0.0 reporters**
(`~/.elm/0.19.1/packages/mpizenberg/elm-test-runner/6.0.0/src/ElmTestRunner/Reporter*.elm`, `Vendor/*`).
Every reporter is `{ onBegin : Int -> Maybe String, onResult : TestResult -> Maybe String, onEnd :
Result String Kind -> Array TestResult -> Maybe String }`, printed to stdout.

- **ConsoleColor** (`console`; colour or monochrome):
  - `onBegin`: `"\nRunning N tests. To reproduce these results later,\nrun elm-test-rs with --seed S and --fuzz F\n\n"`.
  - `onResult`, printed as results arrive:
    - a pass prints nothing unless it has distribution reports;
    - a failure prints the labels, then each failure, then `"    with debug logs:\n    \n" ++ logs ++ "\n"`
      when there are logs;
    - a todo prints `"◦ " ++ labels joined with " → " ++ "TODO: " ++ todo ++ "\n"`.
  - Labels: `dark "↓ outer\n"` lines, then `red "✗ name\n"`. Each failure is
    `"\n" ++ indent (format reason) ++ "\n\n"`, after a `"\nGiven …\n"` when fuzzed; `indent` adds four
    spaces to every line.
  - `onEnd`:
    - `Err e`: `"Your tests are invalid: " ++ e ++ "\n"`;
    - no results: nothing;
    - otherwise, with `-v`, `"Tests listing:\n\n"` and a tree of every test, then the summary.
  - The summary headline:
    - `TEST RUN PASSED`;
    - `TEST RUN INCOMPLETE` plus ` because there is 1 TODO remaining`, ` because there are N TODOs remaining`,
      ` because Test.only was used` or ` because Test.skip was used`;
    - `TEST RUN FAILED`.

    Then `Duration: <round total> ms`, `Passed:   P`, `Failed:   F`, and `Todo:     T` when T > 0.
    Durations are the **sum of per-test durations**.
  - ANSI codes (`Vendor/NodeConsole.elm`): dark `\e[2m…\e[22m`, bold `\e[1m…\e[22m`, underline
    `\e[4m…\e[24m`, inverted `\e[7m…\e[27m`, red `\e[31m…\e[39m`, green `\e[32m…\e[39m`, yellow
    `\e[33m…\e[39m`.
- **ConsoleDebug** (`consoleDebug`):
  - `onBegin` ends `"…--fuzz F.\n"`;
  - a failure prints the labels (`"X name"`, `"| outer"`) and a `Debug.toString` dump;
  - `onEnd` prints `"\nTEST RUN {title}\n\nPassed:   P\nFailed:   F\nRunning duration (workers): D ms\n"`,
    even with zero tests.
- **Json** (`json`), NDJSON, every value a string:
  - `{"event":"runStart","testCount","initialSeed","fuzzRuns","globs":[…],"paths":[…]}` at begin;
  - `{"event":"testCompleted","status":"pass"|"todo"|"fail","labels":[…],"failures":[…],"distributionReports":[…],"duration":"<ms>"}`
    for **every** test;
  - `{"event":"runComplete","passed","failed","duration","autoFail":null|"Test.only was used"|"Test.skip was used"|<error>}`
    at the end;
  - an invalid run, or one with zero tests, prints only `runComplete`.
  - Failure: `{"given","message","reason":{"type":…,"data":…}}`.
- **Junit** (`junit`), only at the end:
  - `<?xml version="1.0"?>` then
    `<testsuite errors="0" failures="F" hostname="localhost" name="elm-test-rs" skipped="0|1" tests="N" time="<s>">`;
  - attributes sorted by name (a `Dict`), **values not escaped**;
  - one `<testcase classname="Outer > Mid" name="test" system-out="<logs joined \n>" time="<s>">` per
    test, with a `<failure message="…">` child when it fails;
  - children separated by `"\n"`; **no trailing newline**;
  - zero tests give `<testsuite …></testsuite>` on one line.
- **Exercism** (`exercism`), only at the end, `Encode.encode 2`:
  - `{"version":3,"status":"pass"|"fail","tests":[{"name","task_id","status","message","output","test_code":null}]}`;
  - an invalid run gives `{"version":3,"status":"error","message":…}`.

**eco's process tools:**
- `runtime/src/platform/Spawn.hpp` (namespace `Elm::platform`):
  - `spawnChild(const SpawnSpec&, StdioMode, bool newSession)`, with
    `StdioMode::{Inherit, Pipes, Null, RunPipes, StdinPipe, ToFile}`;
  - `pollChild` (`WNOHANG`), `waitChild`, `killChild` (SIGKILL / `TerminateJobObject`), `releaseChild`.
  - `SpawnedChild` holds `pid` and `stdinFd`/`stdoutFd`/`stderrFd`.
  - POSIX uses `posix_spawn`; Windows uses `CreateProcessW` with an optional kill-on-close job. The
    Windows path is written but has never been compiled (`plans/spawn-not-fork.md`).
- `test/SpawnedChildren.hpp`:
  - children run with `StdioMode::ToFile`, polled every 10 ms, killed at a timeout (default 60 s);
  - SIGINT kills the running children;
  - `mapResultFile` maps a result file (`mmap MAP_SHARED` / `CreateFileMappingW`);
  - verdicts: interrupted; `Test timed out after N seconds`; `Test crashed: <signalDescription>`
    (e.g. `SIGSEGV (Segmentation fault)`); `Test exited unexpectedly (exit code N)`.

**How a native Elm program ends badly:**

| Cause | stderr | Exit |
|---|---|---|
| `Debug.todo` | `Debug.todo: <msg>` | exit 1 via `eco_terminate_process` (`atexit` runs) |
| `eco_crash` | `Elm runtime error: <msg>` | exit 1 |
| fatal | `[eco-runtime] FATAL: …` (`platform/Fatal.hpp`) | SIGABRT |
| out of memory | `eco: out of memory: …` (`ThreadLocalHeap.cpp`) | SIGABRT |
| stack overflow | none (no guard; 64 MiB mutator stack) | SIGSEGV |

**On the JVM:** exit 1 for a crash, exit 2 for a stack overflow, exit 3 for an internal error
(`EcoMain.java`), unless 05's `ElmCrash` turns them into failures.

**JSON in C++:**
- `elm-kernel/src/json/JsonTape.hpp` is a header-only reader.
- There is no standalone writer; 09 adds `eco-test/src/JsonWrite.hpp`.
- `JsonTape`'s `quote()` is private; `JsonWrite.hpp` has its own escaper with the same rules:
  `\" \\ \n \r \t \b \f \u00XX`.

## Design

### 1. Processes and the event loop

- **Workers.** `--workers` processes at start-up (stopped down to `count` once it is known), each
  started with `spawnChild(spec, StdioMode::Pipes, /*newSession=*/false)` and
  `spec.shellKind = kShellNone` (`SpawnSpec`'s default is the shell, which would split paths with
  spaces), `spec.killTreeOnRelease = true` (Windows: the Job kills the worker if the supervisor dies).
  - Native: `bin/runner`.
  - The JVM and JS command lines come from 12 through one function,
    `workerCommand(const RunConfig&) -> SpawnSpec`.
  - The environment is inherited.
  - The worker's cwd is the generated root.
- **The supervisor is single-threaded on POSIX.** It runs a `poll()` loop over every worker's stdout
  and stderr, with a 50 ms timeout. On each wake-up it:
  - reads the protocol lines from stdout;
  - drains stderr into the worker's ring buffer (last 64 KiB) and into `worker-<w>.<gen>.stderr`
    (capped at 16 MiB per worker generation; the excess is counted and dropped);
  - calls `pollChild` on every live worker;
  - checks timeouts through the slots (§4).
- **The loop lives behind a small `WorkerIo` interface,** so that Windows can replace `poll()` by one
  reader thread per pipe feeding a queue (§9).
- **SIGPIPE** is ignored, so writing a command to a worker that just died fails with `EPIPE`
  instead of killing the supervisor; the death is then handled as below.
- **SIGINT/SIGTERM** set a flag. Ctrl-C reaches the whole foreground process group, so the workers
  usually die of the same SIGINT at the same moment: the loop checks the flag **before** it
  classifies any worker's end, so those ends are never reported as crashes. It kills every worker
  that is left (`killChild`, then `waitChild`), prints `eco-test: interrupted` to stderr, writes no
  summary, and exits 1 (elm-test-rs gives 1 when its supervisor is killed by a signal; elm-test-rs
  itself, killed by the terminal's SIGINT, gives the shell 130).

### 2. Start-up and the queue

1. Make the results directory (`RunConfig.resultsDir`).
   - Create `slot-<w>` files (4096 bytes, zeroed) and map them (`MappedFile` in
     `eco-test/src/MappedFile.{hpp,cpp}`: `mmap`/`CreateFileMappingW`, the code of
     `test/SpawnedChildren.hpp` `mapResultFile` moved into a reusable class).
   - Start every worker and send each its config line (10 §5). All of them run the start-up
     `fromTest` in parallel; elm-test-rs starts the others only after worker 0's count, which costs
     a second start-up in wall time.
2. Wait for the first `ready <count> <json>`, while draining stderr.
   - If a worker dies before `ready`, that is a **start-up failure**. When no worker reaches
     `ready` (all die), print the first one's stderr tail and exit 1, as elm-test-rs fails when the
     runner throws at load (a crash in a test module's top-level value, a stack overflow in
     `fromTest` over a very deep tree).
   - The first ready worker's stderr text before `ready` is the setup logs, printed to stderr
     between elm-test-rs's two banner lines. The other workers' copies go to their stderr files.
3. Handle the announced kind:
   - `Invalid` (only `runs < 1`, which the CLI already rejects): the `No exposed values…` line and
     the reporter's invalid output (§6), exit 2, as elm-test-rs prints both.
   - `count == 0`: the `No exposed values of type Test was found…` line, then the reporter's
     zero-test output, exit 2.
4. Print `onBegin`, then hand out work. Every other worker's `ready` must carry the same count,
   kind and table; otherwise it is a tool error and the run exits 1. Workers beyond `count` are
   sent `stop`.
5. **The queue** is a list of half-open id intervals: `[0, count)`, cut down to `--only-id`'s ranges
   and minus the suites 10 marks as not queued. A cursor walks it.
   - It never holds per-test state; its size is the number of intervals.
   - Ranges are handed out in ascending order, so each worker's ranges increase (10 relies on this
     to drop runners it has passed).
   - **Requeued work never goes back to the shared queue.** After a crash (§4) the lost ids are
     the replacement worker's private queue, handed to it before it takes from the shared queue.
     The replacement is fresh (its cursor is at 0), so it too sees ascending ids, and no live worker
     is ever asked for an id below one it has passed (10 §3 can recover from that, but only by
     rebuilding its runner list).
6. **Range size.** `max(1, min(4096, remaining / (4 × workers)))`: guided self-scheduling. Ranges are
   large at first, for few round trips, and shrink near the end, so no worker waits on a long final
   range.

### 3. Reading results

Protocol lines are those that start with 10 §5's marker; any other stdout text from a worker is
appended to its stderr file. On `done <b> <resultsBytes> <logBytes>`, the supervisor reads frames
from the worker's result file from its last offset to `resultsBytes` (`pread` in 1 MiB chunks):

| Frame | Action |
|---|---|
| **PassRun** | Set the bits in the bitmap; add `count` to passed; add the duration sum |
| **Pass** | One passing `(id, sub)`: add 1 to passed; set the bit |
| **Record** | Set the bit; add to failed and to todo by the record's `failed` and `todo` flags (both can be set), else to passed; write a line to `records.jsonl` when needed (§5); hand `text` to the reporter |
| **Labels** | Complete a pending crash record (§4) |
| **RangeDone** | Add the histogram and the filtered count |

Counting is idempotent per result: a frame for an `(id, sub)` that a crashed generation already
delivered (it was past the last `done` but complete, §4) is not counted again. The supervisor keeps,
per in-flight range, the highest `(id, sub)` it has counted; that is O(workers), not O(tests).

Then the supervisor gives the worker its next range, or `stop` when the queue is empty and nothing is
in flight elsewhere that could be requeued.

### 4. Crashes, timeouts and restarts (D8)

**A crash.** A worker that exits, or whose stdout reaches EOF, while it holds a command (and the
interrupt flag is not set, §1):
1. Read every complete frame past the last `done` offset. Each frame starts with the magic `0xE7`
   and states its length; a short tail is ignored. Count them as §3 says.
2. Read the slot (seqlock, 10 §7).
   - `phase` `building`, `running` or `reporting` with `id ≥ 0`: test `(id, sub)` is the one that
     crashed (`sub = -1` for `building`: the test crashed while being built).
   - `phase` `idle`: the worker died between tests (inside the kernel, or killed from outside). No
     test is blamed and the command's remaining ids are requeued. **Three such unblamed crashes in
     a row** (no completed command in between, across all workers) end the run as a tool error
     (exit 1), so a fault that is not a test's cannot loop forever.
3. **Requeue lost work** into the replacement's private queue (§2), in ascending order:
   - the ids of the command from its start up to the crashed id that have no frame (they ran, but
     their frames were in the lost buffer: only after a signal, or on Windows, where
     `eco_terminate_process` skips `atexit`); the tests are pure, so re-running them gives the same
     result;
   - for a crash at `(id, sub)` with `sub ≥ 0`, the rest of that id: `resume <id> <sub + 1>` (only an
     indexed id has more than one runner);
   - the rest of the command after the crashed id.
4. **Classify** from the exit status and the stderr tail:
   - exit 1 with `Debug.todo:` → `Debug.todo`;
   - `Elm runtime error:` → runtime error (on the JVM also `stack overflow`, exit 2);
   - SIGSEGV → `crashed (SIGSEGV; a stack overflow is the usual cause)` (natively there is no stack
     guard; the mutator stack is 64 MiB, `eco_entry.cpp`);
   - SIGABRT with `out of memory` → out of memory;
   - SIGABRT otherwise → fatal error (`[eco-runtime] FATAL:`);
   - SIGKILL not sent by the supervisor → `killed (SIGKILL; the system's out-of-memory killer is
     the usual cause)`;
   - anything else → `exited with code N`.
5. **Start a replacement worker** (a new generation number, so new file names). If the crashed test
   was past `building`, its first command is `labels <crashedId>`, which completes the crash
   record; for a `building` crash no labels are asked for (building would crash again), and the
   labels are `[ "<suite label>" ]` from the announce table for an indexed id or
   `[ "test #<id>" ]` otherwise. If `labels` itself crashes, the same fallback is used and another
   replacement is started. The record is reported as a failure with:
   - `status: "fail"`, `failed: true`;
   - `"crash": { "kind", "exit", "signal", "stderrTail" }`;
   - one failure `{ given: null, description: "<classification>\n\n<last 20 lines of stderr>", reason: Custom }`
     (in records.jsonl in the vendored `Failure.encode` form: `"reason": {"Constructor": "Custom"}`);
   - the logs the test wrote before it crashed: the worker's log file from the slot's `logStart`
     to its end (natively the `atexit` flush wrote them; after a signal they are lost).

**A timeout.** The supervisor times tests with its own monotonic clock (10 §7: the slot holds no
time). At each loop tick it reads each busy worker's `(testsStarted, phase)`; when that pair has not
changed for longer than `--timeout` and the phase is not `idle`, it calls `killChild` and takes the
crash path above with the classification `timed out after <t> s`. Precision is one tick (50 ms).
`--timeout 0` (the default) disables this: an endless test then runs until the user interrupts, as
under elm-test-rs.

**Restarts and the crash-loop guard:**
- Each blamed crash costs exactly one result, which is recorded once and never re-run.
- A replacement that dies before `ready` is a start-up failure. **Three consecutive start-up
  failures** across all workers (no `ready` in between) end the run with exit 1, printing the last
  stderr tail.
- Unblamed crashes are capped as in step 2. Otherwise there is no restart limit: every blamed crash
  consumes a result, so restarts are at most the number of results.
- **Cost.** A native restart repeats the worker's start-up: for a plain suite, `fromTest` over the
  whole tree. A plain suite with many crashing tests pays that once per crash; on the JVM and JS
  crashes are caught in-process (05) and cost nothing.

**The JVM with 05's `ElmCrash` (M1):** `Debug.todo`, `Rt.crash` and stack overflows inside a test
come back as ordinary failures ("threw an exception") and no restart happens, except that a worker
that caught a `StackOverflowError` exits after reporting it (05, 10 §3 step 7) and is replaced.
Crashes outside `runThunk` (while building an indexed test) take the native path, with the JVM's
exits 1, 2 (stack overflow) and 3 (internal error).

### 5. Files in the results directory (D10)

| File | Contents |
|---|---|
| `slot-<w>` | 10 §7 |
| `worker-<w>.<gen>.results`, `.log`, `.stderr` | the worker's own files; `.log` holds the captured `Debug.log` text |
| `bitmap.bin` | `ceil(count / 8)` bytes, mapped; bit `id` set when any outcome of `id` is known |
| `records.jsonl` | one line per non-pass record (every record with `--record-all`, see below) |
| `junit.body`, `exercism.body` | spool files (§6) |
| `summary.json` | written last |

`records.jsonl` lines look like:
`{"id":…,"sub":…,"status":…,"labels":[innermost…],"durationMs":…,"failures":…,"todos":…,"distributionReports":…,"log":{"file":"worker-3.0.log","offset":…,"bytes":…},"crash":…}`.
They do not carry `text`, which is reporter-specific.

`summary.json` holds the counters (passed, failed, todo, crashed, timedOut, filtered), the kind,
seed, fuzz, wall time, the duration sum and 40-bucket histogram, the exit code and the tool
version.

**When every test needs a record.** The JSON, JUnit and Exercism reporters print every test. With
them, and with console `-v` (the listing), the supervisor sets `recordAll` in the worker config. The
records still stream: memory stays O(workers), and disk grows O(tests), as elm-test-rs's output does.

**End-of-run check.** The popcount of the bitmap must equal the number of ids queued. Otherwise the
run is a tool error (exit 1) naming the first missing id. This is the "every result counted" bar of
C5.

At the end the directory is deleted when the exit code is 0 and `--keep-results` is not set.
Otherwise its path is printed to stderr.

### 6. Reporters, streaming

The worker renders each result's text with the vendored elm-test-runner code (10 §6.1). C++ writes
only the run-level frame and the crash records, so it ports none of `Diff.elm` or the formatters.

| Reporter | Begin | Per result | End |
|---|---|---|---|
| console (colour / no colour) | `onBegin` text (below) | `text` as it arrives; crash records rendered in C++ as a `Custom` failure: labels by `formatLabels` rules (dark `↓` lines, red `✗` line), then `"\n" + indent(description) + "\n\n"` | summary (headline table above); with `-v` the listing first |
| consoleDebug | its `onBegin` | `text`; crash records in its `X`/`\|` form | its `onEnd` |
| json | `runStart` | `text` (one `testCompleted` line); a crash as `testCompleted` `status:"fail"`, `failures:[{"given":null,"message":d,"reason":{"type":"Custom","data":d}}]` | `runComplete` |
| junit | nothing | append `text` (or a crash's `<testcase>` with `<failure message=…>`) to `junit.body`, `"\n"`-separated | header, then copy the body, then `\n</testsuite>` |
| exercism | nothing | append the test object, re-indented by 4 spaces, to `exercism.body`, `",\n"`-separated | `{\n  "version": 3,\n  "status": "…",\n  "tests": [\n` + body + `\n  ]\n}`; an empty list prints `"tests": []` |

**What cannot stream, and how it is handled:**
- **JUnit's `<testsuite failures= tests= skipped= time=>`** comes before the test cases, and those
  numbers are known only at the end. So the test cases are spooled to `junit.body` and copied after
  the header, in 1 MiB blocks. Memory stays O(1); the disk cost is one extra copy.
- **Exercism's `"status"`** comes before `"tests"`. It is spooled the same way.
- **The console listing (`-v`).**
  - It needs every label to print a tree. It is made at the end from `records.jsonl` by an external
    sort on the outermost-first label path: chunks of at most 64 MiB sorted in memory, then a k-way
    merge.
  - The tree is then printed with a stack of the open groups.
  - elm-test-runner prints the tests of a level in arrival order, before the groups (groups come
    from a `Dict`, so they are sorted). Arrival order is non-deterministic in both tools, so
    eco-test sorts the tests too. This difference is documented.
  - The sort key must reproduce that layout: at each level a leaf test sorts **before** every
    group (key component `0 label` for a leaf, `1 label` for a group), and labels compare as Elm's
    `Dict` compares `String`s, i.e. by UTF-16 code units (JS `<`), not by UTF-8 bytes (they differ
    for characters above U+FFFF against U+E000-U+FFFF). The C++ comparator converts to UTF-16 or
    compares code points with that surrogate adjustment.
- **Duration** is the sum of the per-test durations, from the counters.
- **Numbers rendered in C++** must be printed as JS prints them, because elm-test-runner formats
  them with `String.fromFloat`: JUnit's `time` (seconds, `ms / 1000`) and JSON `runComplete`'s
  `duration`. That is the shortest round-trip form (`std::to_chars` without a format), with JS's
  rules on top: integral values without `.0`, exponent form below 1e-6 and from 1e21 (`1e-7`,
  `1e+21`). One helper `jsNumberToString(double)` with unit tests against values captured from node.
- **Strings escaped in C++** (crash records in the JSON reporter) follow `JSON.stringify`: `\"`,
  `\\`, `\b \f \n \r \t`, other control characters as lowercase `\u00xx`, everything else
  (including U+2028/2029 and non-ASCII) raw UTF-8.

**Text that differs from elm-test-rs on purpose** (all else is byte-identical):
- the console and consoleDebug banner says `run eco test with --seed S and --fuzz F`;
- JUnit's `name` attribute is `eco-test`;
- crash and timeout records exist only in eco-test.

12 normalises exactly these.

**The begin banner's count** is the number of ids. An indexed test that holds several tests, or a
`--filter` over indexed suites, makes it differ from the number of results (10 §2, §3). With a
filter, the banner is printed as `Running up to N tests.` (documented). The JSON `testCount` keeps N.

### 7. Exit codes (D13)

- **2:** no results (count 0, or everything filtered out); the kind is not `Plain` (the plain part
  used `only`/`skip`, or an indexed test did); failed + todo + crashed + timed out > 0; an invalid run.
- **0:** otherwise.
- **1:** usage, compile, start-up and tool errors, and SIGINT.

### 8. Memory bounds

The supervisor holds:
- per worker: pipe buffers, a 64 KiB stderr ring, one pending crash, the parse state;
- the counters and the 40-bucket histogram;
- the queue intervals;
- the bitmap, a file mapping that stays mostly clean, with 12.5 MB of address space at 10^8 tests;
- 1 MiB IO buffers.

Records go straight to files or stdout. The external sort is the only phase with a bigger buffer, and
it is capped at 64 MiB and used only with `-v`.

**Tested by** `eco-test-fake-worker` (step 7), a tiny C++ program that speaks the worker protocol
with no Elm:
- it passes ranges instantly, as PassRun frames;
- with options, it fails every k-th id, crashes (`std::exit(1)` or `raise(SIGSEGV)`) at given ids,
  sleeps at given ids (timeouts), or dies before `ready`.

The supervisor runs it at 10^6 tests in the unit gate, and at 10^8 in 12's scale step. The bar is
supervisor peak RSS under 64 MB, flat between 10^6 and 10^8, measured with `/usr/bin/time -v`.

### 9. Windows and macOS

Windows is low priority (memory rule), but nothing here may rule it out:
- `WorkerIo` has a POSIX `poll()` backend and a thread-per-pipe backend. The second is also usable
  on POSIX and is the Windows one.
- `MappedFile` has both platform branches.
- Timeouts use `killChild` (`TerminateJobObject`).
- An NTSTATUS exit `0xCxxxxxxx` is reported as `signaled` by `pollChild`. It is classified as
  `crashed (exception 0x…)`, as `test/SpawnedChildren.hpp` prints it.
- On Windows `eco_terminate_process` uses `TerminateProcess`, so `atexit` does not run. A
  `Debug.todo` crash then loses the buffered frames, which §4 step 3 already re-runs.

On macOS, `posix_spawn`, `mmap` and `poll` are the same. `CLOCK_MONOTONIC` is used for the slot
clock on both POSIX systems.

## Steps

1. **`MappedFile` and `WorkerIo`.** Write `eco-test/src/MappedFile.{hpp,cpp}` (from
   `SpawnedChildren.hpp` `mapResultFile`, both branches), and `eco-test/src/WorkerIo.{hpp,cpp}` (the
   `poll()` backend and the thread backend).
2. **`Supervisor.{hpp,cpp}`.** Implement Design 1–4: `runSupervisor(const RunConfig&)` (09's contract)
   and `workerCommand` (native here; 12 adds the JVM and JS).
3. **`Results.{hpp,cpp}`.** Implement Design 3 and 5: frame reading over `ResultFrames.hpp`, the
   bitmap, `records.jsonl`, `summary.json`, the end-of-run check.
4. **`Report.hpp` and one file per reporter:** `ReportConsole.cpp`, `ReportConsoleDebug.cpp`,
   `ReportJson.cpp`, `ReportJunit.cpp`, `ReportExercism.cpp`. Each implements Design 6, as an
   interface `begin(count)`, `result(record)`, `crash(record)`, `end(summary)`. The ANSI constants and
   the label rules are taken from `Vendor/NodeConsole.elm` and `Test.Runner.formatLabels`.
5. **The external sort** for the `-v` listing: `eco-test/src/ExternalSort.{hpp,cpp}`.
6. **Exit codes, SIGINT, `--keep-results`.**
7. **`eco-test-fake-worker`.** `eco-test/tests/unit/FakeWorker.cpp`, a target that is not in ALL.
8. **Supervisor unit tests,** `eco-test/tests/unit/SupervisorTest.cpp`, added to `eco-test-unit` and
   driving the fake worker:
   - all pass (10^6 ids, 8 workers): counters, bitmap popcount, exit 0;
   - failures every 1,000th id: `records.jsonl` lines and exit 2;
   - a crash with `std::exit(1)` and one with SIGSEGV: the crash records, the requeue of lost ids, the
     replacement worker, the labels request;
   - a timeout with `--timeout 1`;
   - three start-up crashes: exit 1;
   - each reporter's output for a small fixed run against golden files in
     `eco-test/tests/unit/golden/`. The per-result `text` comes from the worker (10 §6.1), and the
     fake worker cannot render it; so the fake worker replays a **recorded** run: the result
     files of a real eco worker on 12's small project, captured once by 12's tooling and checked in
     next to the golden output that elm-test-rs gave for the same project and seed. Until 12 exists,
     the golden tests cover only the C++-rendered parts (begin, end, crash records, spooling).
   - a result that is both failed and todo counts in both;
   - `jsNumberToString` and the listing comparator (UTF-16 order, leaves before groups).
9. **Docs.** `eco-test/README.md`: the results directory, the crash and timeout records, the
   differences of Design 6.

## Tests

The tests are those of step 8, plus 12's corpus (real workers against elm-test-rs) and scale runs.

## Gates

- `cmake --build build --target eco-test eco-test-unit eco-test-fake-worker`, then
  `build/eco-test/eco-test-unit 2>&1 | tee /tmp/test_output.txt`, once.
- 12's corpus target for the end-to-end behaviour.
- The full gate runs at the series' end, on the user's go.

## Corrections to the outline

- **D10 "Passing tests leave only counters":** true for the console reporter only. JSON, JUnit and
  Exercism (and console `-v`) print every test, so with them every test gets a record. Memory stays
  O(workers); disk is O(tests).
- **D10 "JUnit streams its XML":** the `<testsuite>` attributes come first and are only known at the
  end. Test cases are spooled to a file and copied after the header.
- **C3.1 "ask worker 0 for the test count and the label prefix table":** there is no label table.
  Records carry their labels (10).
- **C3.2's "write a crash record … and start a new worker at the next index":** the ids the crashed
  worker ran but had not flushed are also re-run (§4 step 3). Native `Debug.todo` flushes through
  `std::exit`, but signals do not.
- **Invalid runs:** elm-test-rs prints `No exposed values of type Test was found…` (they report 0
  tests) **and** then the reporter's `Your tests are invalid: …` (`node_supervisor.js` restarts the
  reporter with the kind). eco-test prints both, in that order (§2).

## Unverified / risks

- **The format details come from reading elm-test-runner 6.0.0's Elm source,** not from captured
  output. The golden files of step 8 are recorded from the real elm-test-rs 3.0.1 binary before
  any C++ reporter is written, and win over this text.
- **JUnit attribute values are not escaped by elm-test-runner.** eco-test reproduces that (labels with
  `"` produce invalid XML in both tools). A `--junit-escape` fix is a later decision, not 0.3.0.
- **A 50 ms poll tick** bounds timeout precision and adds up to 50 ms of latency to each range
  hand-off. With guided ranges this is negligible except for runs of very slow single tests.
- **The thread-per-pipe `WorkerIo` backend** is untested on Windows.
- **Crash records' logs** come from the worker's `.log` file from the slot's `logStart`; after a
  signal the partial capture is lost, so such a record has no `with debug logs` part, while
  elm-test-rs (which never crashes a worker this way) has nothing to compare.
- **The external sort** for `-v` at 10^8 tests writes about as much temporary data as
  `records.jsonl` itself.

## Review (2026-12-16)

Adversarial review against elm-test-rs 3.2.0's `node_supervisor.js`, elm-test-runner 6.0.0's
reporters, `runtime/src/platform/Spawn.hpp` and plan 10 as revised.

**Changed:**
- **Invalid runs** (§2, corrections): the plan said elm-test-rs prints only `No exposed values…`
  and called eco-test's `Your tests are invalid` an improvement. `node_supervisor.js` prints the
  first line and still restarts the reporter with the `Invalid` kind, so elm-test-rs prints both;
  eco-test now does the same. Duplicate names are a one-test failing run, not invalid (10).
- **Requeue** (§2, §4): lost ids went back to the shared ascending queue, where a live worker whose
  cursor had passed them would be asked to go back. They now go to the replacement worker's
  private queue; `resume <id> <sub>` finishes a multi-runner id.
- **Crash blame** (§4): uses 10's new slot phases. A crash while building gets fallback labels
  (asking for labels would crash again); three unblamed crashes in a row end the run, so a
  non-test fault cannot loop forever.
- **Timeouts** (§4): the slot no longer holds a start time (clocks differ across processes on
  macOS); the supervisor times `(testsStarted, phase)` with its own clock.
- **Signals** (§1): SIGPIPE ignored; the interrupt flag is checked before worker ends are
  classified (Ctrl-C reaches the workers too); SIGKILL classified as a likely OOM kill.
- **Spawning** (§1): `SpawnSpec`'s default `shellKind` is the shell; workers need `kShellNone`.
  `killTreeOnRelease` for orphans on Windows. All workers start at once.
- **Counting** (§3): a result can be both failed and todo (`Result.summary`); `Pass` frames;
  non-protocol stdout lines diverted; idempotent counting after a crash.
- **Reporters** (§6): the listing comparator (leaves before groups; UTF-16 order as Elm `Dict`);
  JS number formatting for JUnit `time` and JSON `duration` (`String.fromFloat`); `JSON.stringify`
  escaping for C++-written JSON.
- **Golden tests** (step 8): the fake worker cannot render per-result text (the worker renders it
  in Elm), so golden tests replay result files recorded from a real worker run (12).

**Checked and found correct:** the headline/summary texts of ConsoleColor and ConsoleDebug, the
JSON/JUnit/Exercism framing and their `onEnd` behaviour for an empty run, exit codes (`errorCode`:
empty → 2, `Plain` with no failure or todo → 0, else 2), the spool approach.

**Still unverified:** all of Design 6 against captured output of the fetched elm-test-rs 3.0.1
(12 records it); Windows `WorkerIo`; the cost of 50 ms ticks at very small ranges.

## Implementation notes (2026-12-16)

### What was built

- `eco-test/src/MappedFile.{hpp,cpp}`: `create` (zero-filled, `ftruncate` + `mmap`) and `openExisting`
  (a worker's view of its slot), POSIX and Win32 branches.
- `eco-test/src/WorkerIo.{hpp,cpp}`: the `poll()` backend (default on POSIX) and the thread-per-pipe
  backend (4 MiB queued per pipe, then the reader waits), `drainNow`, `writeAll`.
- `eco-test/src/Supervisor.{hpp,cpp}`: Design 1-4 and 7. `runSupervisor` plus `runSupervisorWith(config,
  SupervisorOptions)` (worker command, output descriptors, IO backend, signal handling: for the tests),
  `workerCommand` (native, JVM and JS) and `supervisorInterrupted`. It keeps no state between calls;
  SIGINT/SIGTERM handlers are installed for one run and restored after it.
- `eco-test/src/Results.{hpp,cpp}`: frame reading (exact up to `done`'s byte count; non-exact after a
  crash, stopping at a cut frame), the bitmap, `records.jsonl` (1 MiB buffer), crash records,
  `summary.json`.
- `eco-test/src/Report.{hpp,cpp}` and `ReportConsole.cpp`, `ReportConsoleDebug.cpp`, `ReportJson.cpp`,
  `ReportJunit.cpp`, `ReportExercism.cpp` (JUnit and Exercism spool test cases to `junit.body` /
  `exercism.body` in the results directory and copy them after the header in 1 MiB blocks),
  `jsNumberToString`, the UTF-16 comparison.
- `eco-test/src/ExternalSort.{hpp,cpp}`: the `-v` listing from `records.jsonl`, sorted in chunks of at
  most 64 MiB, spilled to `listing-run-N` files, k-way merged, files removed.
- `eco-test/src/main.cpp`: `--watch` ends after an interrupted run. `src/SupervisorPending.cpp` is gone.
- `eco-test/tests/unit/FakeWorker.cpp` (target `eco-test-fake-worker`, not in ALL): pass, fail every k,
  todo, failed-and-todo, multi-runner ids, `Debug.todo`-style exit (with the native runtime's exit
  statistics after the message), SIGSEGV, crash while building, sleep, self-SIGKILL, die idle, crash on
  `labels`, die before `ready`, setup logs, stdout noise, flooding both pipes, and `--replay` of a
  recorded worker (replaced by `--fixture` on 2026-12-17, see the last section).
- `eco-test/tests/unit/SupervisorTest.cpp` (20 cases), `ReportTest.cpp` (10), `TestSupport.hpp`.
- `eco-test/tests/unit/golden/` (until 2026-12-17; now only the project is kept, as
  `eco-test/tests/unit/fixture/`, see the last section): `project/` (13 tests: passes, equality, message, logs, todo, nested
  groups, XML-ish and Unicode labels, fuzz pass and fail, list diff); `elm-test-rs/*.out|.err`, the
  output of the fetched elm-test-rs 3.0.1 on it (`NO_COLOR=1 build/toolchain/bin/elm-test-rs --offline
  --compiler build/toolchain/bin/elm --seed 7 --fuzz 100 --workers 1 [--report R] [-v] [--filter
  nomatchxyz]`, colour with `CLICOLOR_FORCE=1`); `recorded/<report>/` the result files of eco-test's
  own JS worker on the same project (`--target js --seed 7 --fuzz 100 --workers 1 --record-all
  --keep-results`), which the fake worker replays.
- `eco-test/tests/supervisor/`: `stage1-eco.sh` (an `eco` for eco-test made of Stage 1 plus
  `eco-boot-native` / `eco-jvmc`; `.jar` output passes `--config=test/jvm/eco-jvm-profile.json`),
  `project/` (a `Crashes` module and a 10^7-test `IndexedSuite`), `run-supervisor-tests.py`.
- `eco-test/README.md`: "How a run runs" (results directory, crashes and timeouts, Ctrl-C, report
  differences), the new tests, the layout. CMake: explicit source lists, `ECO_TEST_DEV_JAVA` /
  `ECO_TEST_DEV_RUNTIME_JAR`, `ECO_TEST_FAKE_WORKER`, `ECO_TEST_GOLDEN_DIR` (now `ECO_TEST_FIXTURE_DIR`).

### Test results

- `cmake --build build --target eco-test eco-test-unit eco-test-fake-worker`: clean.
- `build/eco-test/eco-test-unit`: **65 passed, 0 failed** (35 earlier + 30 new). Its first run had 63/64:
  the setup-log case found a real race (below); fixed, then the final run after the last changes.
- **Golden replays**: all six reports (console monochrome and colour, consoleDebug, json, junit,
  exercism) of the real `eco-test --target js` on the golden project are **byte-identical** to
  elm-test-rs 3.0.1's after masking durations and the two names of Design 6 (banner tool name, JUnit
  suite name); `-v` matches as a set of lines (eco-test sorts the listing). The replay test checks the
  same through the fake worker; ReportTest checks begin/summary/empty-run/crash texts against the
  same files, including the empty-run outputs of every reporter.
- **`run-supervisor-tests.py`** with the real `eco-test` and real workers: native 8/8, JS 8/8, JVM 8/8
  (crash, overflow, timeout at `--timeout 2`, the whole Crashes module on 2 workers, a worker SIGKILLed
  from outside during 10^7 tests, SIGINT to the process group, SIGTERM to eco-test alone, Ctrl-C while
  every worker hangs in a test). Interrupts stop in 0.00-0.02 s with exit 1 and no worker left (checked
  in `/proc`). The SIGKILL case landed once in a test (blamed: `killed (SIGKILL; ...)`, exit 2,
  every id still has a result) and once between tests (unblamed, re-run, exit 0); both outcomes pass.
- **Memory** (machine: Intel Xeon 6521P, 24 cores, 15 GiB RAM, Linux 6.12 container; build preset,
  native workers via stage1-eco.sh), real `eco-test` on an `IndexedSuite` of `Expect.atLeast 0 i`:

  | tests | workers | supervisor wall | supervisor peak RSS (`summary.json`, getrusage) | results dir |
  |---|---|---|---|---|
  | 10^6 (`--only-id 0-999999`) | 8 | 0.47 s | 17,168 KB | 480 KB on disk |
  | 10^8 | 16 | 30.8 s | **15,352 KB** | 23 MB on disk (bitmap 12.5 MB, results frames 11 MB, stderr 192 KB) |

  Flat between 10^6 and 10^8, under the 64 MB bar. `/usr/bin/time -v` reports 334-348 MB maximum
  RSS for the command, but that is the largest waited-for child (the node compiler run of the build
  step); the supervisor's own figure is `getrusage(RUSAGE_SELF)`. The unit gate's 10^6 fake-worker run
  (8 workers) takes about 10 ms of wall time and 5.8 MB peak RSS in the unit binary.

### Deviations

- **`workerCommand` covers all three targets** (the plan left JVM and JS to 12): JVM is
  `<java> -XX:+UseSerialGC -Deco.stack.mb=256 -cp <eco-runtime.jar>:<runner.jar> eco.program.Main`
  when a runtime jar is known (`$ECO_TEST_RUNTIME_JAR`, else the build tree's), else `-jar`; java is
  `$ECO_TEST_JAVA`, `$JAVA_HOME/bin/java`, the build tree's JDK, `java`. JS is `node -e <launcher>
  bin/runner.js` (`$ECO_TEST_NODE`). 12 may move these into the bundle's layout.
- **The JS launcher drops Elm's "Compiled in DEV mode" warning**, which a dev-mode runner prints on
  stderr as it loads and would otherwise show as a setup log; elm-test-rs never shows it.
- **Stderr before stdout within one poll batch:** a batch could hold a worker's `ready` and the setup
  logs it had written to stderr just before; handled in arrival order per stream but stdout first, the
  setup logs were lost from the banner (found by the unit test, fixed by handling stderr events first).
- **The crash description stops at the runtime's exit report.** Native workers of this build print
  `[gc-stats] normal exit ...` and pages of statistics after `Debug.todo: <msg>`, so the plan's "last 20
  lines of stderr" showed only statistics (found by the native integration test). The description and
  `crash.stderrTail` now cut at the first line starting `[gc-stats] `; the full stderr stays in
  `worker-<w>.<gen>.stderr`.
- **`Debug.todo` in a test crashes only native workers.** On JS and the JVM it throws and
  elm-explorations/test reports `This test failed because it threw an exception: ...`, as elm-test-rs
  does; the worker lives. The JVM stack-overflow test is a normal failure through 10's `retire` path.
- **Golden recordings** were made by eco-test itself (JS worker, `--record-all --keep-results`), not by
  12's tooling, so step 8's replay tests exist now. 12's corpus may replace them.
- **The fake worker replays** `ready.txt` + `worker.results` + `worker.log`; recorded `PassRun`s are split
  into one-id runs.
- `MappedFile::openExisting` was added (not in the plan) for the fake worker.
- **Records for every test** are written when the report is json/junit/exercism, `--record-all`, or
  console `-v` (the plan's correction to D10).

### Known limits (documented, not fixed)

- After a **signal** in sub-runner `s > 0` of a multi-runner id, the frames of subs `< s` that were not
  flushed are lost; the replacement resumes at `s + 1`, so those subs have no result. The bitmap is
  per id and the crash record sets the id's bit, so the end-of-run check does not see the gap: the
  counts are short by those subs. Native `Debug.todo` exits flush first, so only signals (stack
  overflow, kills) on multi-runner ids are affected.
- The duration histogram misses the tests of a crashed command's partial range (they are counted).
- The thread backend's `drainNow` takes only what its readers have queued, so the setup-log ordering
  fix is exact for `poll()` only; the thread backend is not the POSIX default.
- JUnit attribute values are not escaped, as in elm-test-rs (risk listed above). Fixed on 2026-12-17: see the
  last section.

### Unverified

- Windows: the `MappedFile`/`WorkerIo` Win32 branches and `killTreeOnRelease` were never compiled.
- macOS: nothing run.
- 12's corpus gate (12's target) and 12's fake-worker 10^8 scale step; the 10^8 run above used real
  native workers instead.
- Not run, per the brief: unfiltered `full`, `full-jvm`, `bootstrap`, `build-validate`,
  `tla-check-deep`.

### For 12

- `tests/supervisor/stage1-eco.sh` lets the real `eco-test` build native, JVM and JS runners with no
  bootstrap: 09's "native/JVM runners wait for the bootstrap" no longer holds for testing.
- `summary.json` already has `supervisorPeakRssKb`; `workersPeakRssKb` is 12's.
- The golden project and its elm-test-rs outputs are in `eco-test/tests/unit/golden/` (on 2026-12-17 the
  outputs were deleted and the project moved to `eco-test/tests/unit/fixture/`).

### Golden replays replaced by behavioural tests (2026-12-17)

At the user's request the golden tests were removed. They pinned eco-test's reports byte for byte to elm-test-rs's
and replayed recorded binary worker files, which was useful while making eco-test match elm-test-rs but constrains
every later change to the console layout, the wording or the worker<->supervisor protocol. elm-test-rs stays the
reference for each test's outcome and for what the machine-readable reports contain, not for bytes.

- Deleted: `tests/unit/golden/elm-test-rs/`, `golden/recorded/`, `golden/corpus/` (12's), the fake worker's
  `--replay` (nothing else used it), `compare.py --record-golden`, and every byte comparison with elm-test-rs text in
  `ReportTest.cpp` and `SupervisorTest.cpp` (the golden and corpus-golden replay cases, the begin/summary/empty-run
  and framing comparisons). Checks of eco-test's own console wording ("TEST RUN PASSED", exact crash layouts) became
  checks of facts too.
- Kept: `golden/project/` as `tests/unit/fixture/` (modules `Fixture`, `FixtureTests`).
- Added: `eco-test-fake-worker --fixture` plays the fixture's 13 results (`tests/unit/FixtureResults.hpp`) with
  per-report text in the form of the real reporters, recording passes when the config's `recordAll` is set; the
  supervisor cases run it through all six reporters, alone and with a crash and a timeout, and read every report back
  with `tests/unit/ReportCheck.hpp` (JsonTape for JSON; a small XML well-formedness checker for the JUnit subset):
  JSON lines with elm-test-rs's fields and one `testCompleted` per test with its status, well-formed JUnit with a
  `testcase` per test and `failure` where expected, Exercism's interface fields and status per test, the console's
  totals and each failure's message. `ReportTest.cpp` checks the C++-rendered parts the same way.
  `run-supervisor-tests.py` gained a `reports` case: the fixture with real workers, every report checked for the same
  facts with Python's json and xml.etree.
- **Found:** the JUnit report was not well-formed XML whenever a label or message held `<`, `&` or `"` (the
  fixture's `inner fails <xml> & 'quotes'`): neither the worker's vendored `XmlEncode` nor `ReportJunit.cpp`'s crash
  records escaped attribute values (elm-test-rs neither). Both escape them now (`xmlAttributeValue` in `Report.cpp`,
  `escapeAttribute` in `XmlEncode.elm`, marked `eco:`); the byte-identity constraint that kept the bug is gone.

