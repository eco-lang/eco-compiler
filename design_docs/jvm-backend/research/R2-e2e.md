# R2: How eco's E2E tests work, and which ones a JVM backend can run

Research for the JVM-backend plan ("get the E2E tests that only consume elm/core or pure Elm running on a
JVM"). Read-only on /work. The evidence is the harness sources, the cached MLIR (converted to text) and
321 extra compiles of tests that had no cached MLIR. Those compiles were done in a mirror project under
/tmp/jvm-plan/proj, not in the build tree. All paths are absolute. Line numbers refer to the tree as of
2026-12-12.

Companion files:
- `/tmp/jvm-plan/research/R2-test-classification.tsv`: one row per test, 2170 rows. Columns: suite, test,
  class, mlir_source, main_shape, registered, non-CHECK directives, kernel modules used.
- `/tmp/jvm-plan/research/R2-kernel-symbols-in-scope.tsv`: the 118 distinct kernel symbols the 1095
  in-scope tests reference, with how many tests reference each.
- `/tmp/jvm-plan/research/R2-eco-ops-in-scope.tsv`: the 126 distinct MLIR ops (eco/arith/scf/func) the
  in-scope tests use, with test counts. This was not asked for, but a JVM backend has to implement these
  ops as well as the kernels.
- Scripts: `/tmp/jvm-plan/scripts/classify.py`, `summary.py`, `compile_missing.sh`, `directives.py`.
  Text MLIR for every test is in `/tmp/jvm-plan/mlirtext/<suite>/<Test>.mlir`.

---

## 1. How an E2E test is specified

A test is one Elm module in `test/<suite>/src/`. It is a test if it has a top-level `main`, meaning a line
that starts with `main` followed by a space, tab, `:` or `=`. A file with a `-- COMPILE-ERROR:` line is a
test even without a `main` (`/work/test/ElmE2ETestBase.hpp:1692-1708`). Other modules in `src/` are helper
modules that tests import. The expectations are Elm line comments in the test's own source. No test has a
C++ part (`/work/design_docs/theory/verification/program-tests.md:3,39-48`).

### How the program produces output

- Nearly all output comes from **`Debug.log "label" value`**. The compiler lowers it to the MLIR op
  `eco.dbg %label, %value <arg_type_ids = [...]>`, not to a kernel call. For example,
  `/tmp/jvm-plan/mlirtext/elm/AccessorVariableTest.mlir` line 56. It runs `eco_dbg_print_typed`, which prints
  `label: <Debug.toString of value>\n` (`/work/runtime/src/allocator/RuntimeExports.cpp:3882-3896`).
  1094 of the 1095 in-scope programs use `eco.dbg`.
- `Debug.toString` (the kernel `Elm_Kernel_Debug_toString_typed(value, type_id)`) formats with the same
  printer (`/work/elm-kernel-cpp/src/core/DebugExports.cpp:64-80`). 21 in-scope tests use it.
- Both printers are **typed**. The value's type id indexes the module's `eco.type_table` op, the program's
  serialized type graph (`/work/runtime/src/codegen/Ops.td:529-560`). The type is needed to print
  constructor names, record field names, Bool/Unit/[] constants, and unboxed Int/Float/Char. A JVM
  implementation has to carry the type table, or equivalent reflection data, to reproduce `Debug.log`
  output.
- Ports. A worker with ports `echoOut` / `echoIn` gets a harness echo: each value sent out on `echoOut` is
  sent back in on `echoIn` (`/work/test/ElmE2ETestBase.hpp:775-804,996-1010`). The test still prints with
  `Debug.log`. The echo is also installed for tests that declare no ports, where it does nothing.
- The eco/system suites also write to real stdout/stderr (Terminal, Stream) and call `System.exit`. That
  output is only checked in "process-output mode" (see below).
- `Debug.todo` writes `Debug.todo: <msg>\n` to **stderr** and exits with status 1
  (`/work/elm-kernel-cpp/src/core/DebugExports.cpp:44-54`). The runtime's `eco_crash` writes
  `Elm runtime error: ...` and exits 1 (`/work/runtime/src/allocator/RuntimeExports.cpp:3184-3200`).

### Where the output goes and what it is compared against

- JIT harness, ordinary "test" mode: `EcoRunner` sets the thread's print destination to a string stream
  (`/work/runtime/src/codegen/EcoRunner.cpp:98-106,285-297`). The checked output is only the eco print
  stream (`Debug.log`, `eco_output_text`). Real stdout/stderr is not checked
  (`/work/test/ElmE2ETestBase.hpp:1036-1105`).
- JIT harness, "process-output" mode: used by the eco-system suite (`checkProcessOutput = true`), or by any
  test with `-- EXIT:`. The checked output is the eco print stream (at most 8191 bytes, else flagged as
  truncated) followed by the child's raw stdout+stderr. The parent also checks the exit status
  (`/work/test/ElmE2ETestBase.hpp:1117-1270,1489-1502`).
- AOT runner and JS runners: the checked output is the process's combined stdout+stderr. In AOT the print
  stream defaults to stderr (`RuntimeExports.h:71-76`). In JS, `Debug.log` goes to `console.log`.

### Matching

- **Every positive CHECK only has to appear somewhere in the output, as a substring, in any order.** The
  E2E hosts deliberately use `CheckOrder::Unordered` (`/work/test/ElmE2ETestBase.hpp:421-427`; reasoning
  at `/work/test/CheckPatterns.hpp:28-41`; implementation `verifyPatternsUnordered`, `CheckPatterns.hpp:514`).
  Consequences:
  - The pattern is the rest of the line after `-- CHECK:`, with leading and trailing whitespace trimmed.
  - The match is a substring match, not a whole-line match: `-- CHECK: x: 1` also matches `x: 10`.
  - `{{regex}}` segments are ECMAScript `std::regex`; the rest of the pattern is literal
    (`CheckPatterns.hpp:131-200`).
  - Duplicate CHECKs collapse: two identical CHECK lines are satisfied by one output line.
- `CHECK-NOT`: the pattern must not appear **anywhere** in the output. This is stricter than FileCheck.
- `CHECK-DAG` and `CHECK-LABEL` are treated as plain CHECK in unordered mode.
- `CHECK-SAME` and `CHECK-NEXT` are the only checks that constrain order. They chain to the previous
  positive directive: same line, after that directive's match; or the immediately following line
  (`CheckPatterns.hpp:396-432`). 10 elm-suite tests use CHECK-NEXT to pin evaluation order, e.g.
  `/work/test/elm/src/DebugLogOrderingTest.elm` and `NonEntryMainEvaluatedOnceTest.elm`.
- Any other `-- CHECK-<WORD>:` is a hard parse error (`CheckPatterns.hpp:244-285`), except the
  `CHECK-MLIR` family.
- The C++ parser finds CHECK prefixes **anywhere in a line** (`line.find`, `CheckPatterns.hpp:244`). Every
  other directive must start the line (`forEachDirectiveLine`, `CheckPatterns.hpp:760`). In practice all
  2157 CHECK-bearing tests put their CHECKs at column 0.
- Legacy form: an `Expected output: "..."` string, extracted by `extractExpectedOutput`
  (`ElmE2ETestBase.hpp:404-411`). It is only used when there are no CHECKs, and no test uses it today
  (grep count 0).
- If there are no checks at all, the JIT harness passes the test as long as it ran. The AOT runner does the
  same (`/work/test/aot_e2e_main.cpp:609-616`).

### All directive kinds

Syntax is `-- NAME: rest` at the start of a line. The counts are the number of test files that use each
directive, across all 26 directories.

| Directive | Count | Semantics | Read by |
|---|---|---|---|
| `-- CHECK: <pat>` | 2157 | Pattern must appear somewhere (unordered substring; `{{re}}`) | JIT, AOT, JS (run-js-e2e), stock Elm (run-elm-e2e) |
| `-- CHECK-NOT: <pat>` | 130 | Pattern must not appear anywhere | all |
| `-- CHECK-NEXT:` / `-- CHECK-SAME:` | 23 / 0 | Next line / same line after the previous positive match | all |
| `-- CHECK-DAG:` / `-- CHECK-LABEL:` | 14 / 0 | Plain CHECK in E2E (unordered) | all |
| `-- CHECK-MLIR:` / `-- CHECK-MLIR-NOT:` | 53 / 32 | Match against the **compiled MLIR text**, re-rendered by `ecoc --emit=mlir`, before the run (`ElmE2ETestBase.hpp:435-493,1055-1067`) | JIT only; ignored by JS runners. **A JVM runner should ignore these.** |
| `-- COMPILE-ERROR: <what>` | 292 | Compilation must fail, and the CHECKs match the compiler's error report; nothing runs (`ElmE2ETestBase.hpp:578-631,1830-1854`) | JIT (Phase 0), stock-Elm runner; AOT skips them |
| `-- EXIT: <n>` | 258 | Expected exit status. Puts the test in process-output mode in any JIT suite. Default 0 in process mode; the AOT runner checks it only when present (`CheckPatterns.hpp:661-665`, `ElmE2ETestBase.hpp:1249-1258`) | JIT, AOT, JS (JS always checks the exit status, default 0) |
| `-- STDIN: <text>` | 4 | Text piped to stdin. `\n`, `\t` and `\\` are unescaped; repeated lines are concatenated | all |
| `-- STDIN-DELAY-MS: <n>` | 0 | stdin stays open and empty for n ms first | all |
| `-- ENV: NAME=VALUE` | 29 | Set in the child's environment. `${VAR}` is replaced by a variable the harness knows (ECO_TEST_PORT, the HTTP server URLs, or the harness's own environment); `$$` is `$` | all |
| `-- UNSETENV: NAME...` | 1 | Removed from the child's environment | all |
| `-- RLIMIT-FSIZE: <bytes>` | 0 | setrlimit before the run | all (JS via prlimit) |
| `-- FLAGS: <json>` | 3 | JSON flags for a `Platform.worker` / Program (`ElmE2ETestBase.hpp:1012-1034,1073-1079`) | JIT; JS / stock Elm pass them to `init` |
| `-- LINUX-ONLY: <reason>` | 7 | Skipped on non-Linux hosts | all |
| `-- JS-ONLY: <reason>` | 1 | Skipped by the native harnesses (JIT and AOT) | JIT, AOT |
| `-- SKIP-JS: <reason>` | 16 | Skipped by run-js-e2e. It is a failure in elm-conformance (`run-js-e2e.js:51-56,350-357,553`) | JS |
| `-- SKIP-AOT: <reason>` | 4 | Skipped by the AOT runner (`aot_e2e_main.cpp:199-250`) | AOT |
| `-- XFAIL-NATIVE: <reason>` | 0 | On native runners, a failure counts as a pass (XFAIL) and a pass as a failure (XPASS) (`ElmE2ETestBase.hpp:1503-1523`) | JIT, AOT |
| `-- TEXT-MLIR: <why>` | 5 | The JIT compiles the test with `--text-mlir` | JIT |
| `-- BOXES: <n>` / `-- XFAIL-BOXES:` | 33 / 0 | Upper bound on boxed Int/Float/Char allocations (box census); JIT only | JIT |
| `-- DIVERGENCE: <how Elm differs>` | 46 | Documentation only, on every eco-divergence test; no harness reads it (`CheckPatterns.hpp:693-696`) | none |
| `-- ELM: ...`, `-- INTERNAL: ...` | 7, 1 | Prose comments that are not directives (Elm's output in FloatToIntRangeTest; a section header in StressHarness) | none |

The full directive reference is the comment block at `/work/test/CheckPatterns.hpp:655-760`.

### Three verbatim examples

(a) A plain program whose `main` is `Html.text`. This is the dominant shape: 986 in-scope tests are like
it. From `/work/test/elm/src/AddTest.elm`:

```elm
module AddTest exposing (main)
{-| `Debug.log` prints an `Int` bound in a `let`. ... -}
-- CHECK: AddTest: 42
import Html exposing (text)

main =
    let
        result =
            42

        _ =
            Debug.log "AddTest" result
    in
    text "hello"
```

(b) A `Platform.worker` with ports and the harness echo. From `/work/test/elm/src/PortEchoIntTest.elm`
(doc comment cut):

```elm
port module PortEchoIntTest exposing (main)
-- CHECK: PortEchoIntTest got: 0
-- CHECK: PortEchoIntTest got: -1
...
-- CHECK: PortEchoIntTest got: 9007199254740991
-- CHECK: PortEchoIntTest: "done"
import Platform
port echoOut : Int -> Cmd msg
port echoIn : (Int -> msg) -> Sub msg
...
update (Got v) model =
    let _ = Debug.log "PortEchoIntTest got" (v) in
    case model.remaining of
        next :: rest -> ( { model | remaining = rest }, echoOut next )
        [] -> let _ = Debug.log "PortEchoIntTest" "done" in ( { model | done = True }, Cmd.none )
subscriptions model = if model.done then Sub.none else echoIn Got
main : Program () Model Msg
main = Platform.worker { init = init, update = update, subscriptions = subscriptions }
```

(c) A crash expectation with an exit code. From `/work/test/eco-divergence/src/DebugTodoFunctionTest.elm`:

```elm
-- DIVERGENCE: eco reports a Debug.todo as "Debug.todo: fn"; Elm throws "TODO in module ... on line ..."
-- CHECK: before todo
-- CHECK: Debug.todo: fn
-- CHECK-NOT: after todo
-- EXIT: 1
import Html
main =
    let start = Debug.log "before todo" "x"
        f : Int -> Int
        f = if String.length start > 0 then Debug.todo "fn" else identity
        _ = Debug.log "after todo" (always (String.length start) f)
    in Html.text (...)
```

(d) A compile-error test, for completeness. From
`/work/test/elm-compile-errors/src/AliasProblemExtensibleRecordUnitTupleAndFunctionTest.elm`:

```elm
-- COMPILE-ERROR: ALIAS PROBLEM, extensible record, unit, tuple and function
-- CHECK: -- ALIAS PROBLEM -
type alias A r = { r | f : ( (), ( {- A -} A r ), Int -> A r ) }
```

---

## 2. What `main` looks like, and what the runtime does with it

### `main` shapes

The script reads each test's `main` block (`/tmp/jvm-plan/scripts/classify.py`, `main_shape`). The source
signature counts are 659 untyped `main =` in the elm suite, 18 `Program () Model Msg`, 16
`Html.Html msg`, and so on.

| Suite | `Html.text ...` (static view) | `Platform.worker {...}` | other |
|---|---|---|---|
| elm | 635 | 24 | 0 |
| elm-core | 104 | 5 | 0 |
| eco-elm | 168 | 10 | 0 |
| eco-mlir | 35 | 18 | 0 |
| eco-elm-core / -bytes / -json / -regex | 8 / 35 / 6 / 2 | 0 | 0 |
| elm-conformance, eco-elm-conformance | 0 | 69, 3 | 0 (all workers, so they also run under node without a DOM) |
| elm-bytes / elm-json / elm-parser / elm-regex / elm-url / elm-time | 90 / 32 / 39 / 5 / 3 / 2 | 1 / 0 / 1 / 0 / 0 / 2 | 0 |
| elm-html | 1 | 0 | 3 (`Html.div`/`node` trees; this is the only suite that exercises the view) |
| eco-divergence | 20 | 23 | 1 Html node |
| eco-kernel | 4 | 17 | 0 |
| elm-http | 2 | 26 | 0 |
| eco-system | 5 | 77 | 213 eco/system programs (`System.program` style) |
| stress-elm | 1 | 114 (`StressHarness.program`, a worker with `StressFlags` flags) | 0 |
| elm-bugs (unregistered) | 58 | 6 | 5 `Browser.*`, 2 other |

### What the native runtime does

- `EcoRunner::executeJIT` (`/work/runtime/src/codegen/EcoRunner.cpp:206-312`) initialises the allocator,
  registers GC roots, calls `__eco_init_globals` (evaluates top-level constants), calls
  `eco_register_all_effect_managers()`, sets the exit code to 0, and calls the MLIR function `@main`
  through `invokePacked`. It discards the returned value; only `eco_get_exit_code()` and the captured
  output are used.
- `@main` is generated. For a static program it calls `<Module>_main_$_0`, which evaluates the `let`
  bindings (running each `eco.dbg` in source order) and returns `Elm_Kernel_VirtualDom_text("hello")`. For
  a worker it first calls `@__eco_register_ports`, then `<Module>_main_$_0`, and the module carries
  `eco.flags_schema` (`/tmp/jvm-plan/mlirtext/elm/CmdBatchOrderTest.mlir:238-242`).
- **Static `Html.text` programs.** `Elm_Kernel_VirtualDom_text` just allocates a text node
  (`/work/elm-kernel-cpp/src/virtual-dom/VirtualDomExports.cpp:99-101`). Nothing renders it, and nothing
  reads it after `main` returns. **elm/html is not exercised at run time in these tests; it only gives
  `main` a type.** In the compiled MLIR of all 986 "A" tests the only elm/html or virtual-dom code is that
  one kernel symbol: no `Html_*` or `VirtualDom_*` Elm functions survive. The JS runners do render it, into
  a stub DOM (`/work/test/scripts/elm-e2e-dom.js:1-5`), and the result is still ignored.
- **Workers.** `Platform.worker impl` lowers to `Elm_Kernel_Platform_worker(impl)`
  (`/work/elm-kernel-cpp/src/core/PlatformExports.cpp:113-118`). That calls
  `PlatformRuntime::initWorker` (`/work/runtime/src/platform/PlatformRuntime.cpp:873-955`), which:
  1. Builds the flags from `-- FLAGS:` JSON via a flags producer, or unit if there are none.
  2. Calls `init flags`, stores the model, and builds the router (`sendToApp` closure).
  3. Calls `setupEffects` (effect managers and ports), then `subscriptions model`, then
     `enqueueEffects(cmd, subs)`.
  4. Runs `Scheduler::runEventLoop()` (`/work/runtime/src/platform/Scheduler.cpp:705-780`). The loop
     drains the run queue, processes async completions (timers, port sends) and exits at quiescence, when
     the run queue is empty and nothing async is pending. So `main` returns when the program has nothing
     left to do.

  A worker that is kept alive forever, for example by a server, must end with `System.exit` (eco/system
  only).
- **What a JVM runtime needs for the in-scope set.** Kernel symbols are in
  `/tmp/jvm-plan/research/R2-kernel-symbols-in-scope.tsv`.
  - `Elm_Kernel_VirtualDom_text`: a stub returning any object. 986 tests reference it.
  - Platform: `worker`, `batch`, `leaf`, `map`, `registerFlagsDecoder`, `registerOutgoingPort`,
    `registerIncomingPort`. These are needed by 109 worker tests, 26 of which use ports.
  - Scheduler: `succeed`, `andThen`, `onError`, `fail`, `spawn`, `kill`. Task.perform/attempt go through
    the Task effect manager. Process: `sleep`, which needs a timer service (15 tests). There are no Time,
    Browser or Http subscriptions.
  - A small **Json subset**, used only by compiler-generated flag and port codecs (no user Json import):
    `succeed` (108 tests), `decodeInt/String/Bool/Float/Null/Field/Index/List/Array`, `wrap*`,
    `andThen`, `map1`, `oneOf`, `addEntry/addField/emptyArray/emptyObject`, `encodeNull`. 108 of the 109
    workers reference `Json_succeed`, through `registerFlagsDecoder`.
  - The rest is elm/core kernels: List, String, Char, JsArray, Utils compare/equal/append, and
    Debug toString/todo/log. Basics and Bitwise are **not** kernel calls: they are eco ops (`eco.int.*`,
    `eco.float.*`, `eco.string.from_int`, ...); see `R2-eco-ops-in-scope.tsv`.
  - The port echo harness behaviour: echoOut to echoIn, queued and delivered on the event loop.
  - The **typed debug printer**, driven by `eco.type_table`.

---

## 3. Harness mechanics

### The JIT E2E harness (the `test` binary)

- **Registration.** `/work/test/CMakeLists.txt:15-39` lists `ELM_TEST_PACKAGES`: 23 directories. At
  configure time each gets a build-tree shadow `${BUILD}/test/<pkg>/` holding a copy of `elm.json` and
  `src -> /work/test/<pkg>/src` (`CMakeLists.txt:41-59`). The compiler's `eco-stuff/` and `elm-stuff/`
  therefore land in the build tree. There is a parallel AOT shadow under `${BUILD}/test/aot-e2e/<pkg>/`
  (`CMakeLists.txt:86-99`). Each suite has a 5-50 line `test/<suite>/<Name>Test.hpp` that calls
  `ElmE2EBase::buildTestSuite(dir, title, "dir/", extraFlags, stressFlags, checkProcessOutput)`.
  `/work/test/main.cpp:1526-1559` builds them and `main.cpp:1619-1640` adds them to the root suite.
  stress-elm is registered in the separate `stress-test` binary (`/work/test/stress-elm/main.cpp`, target
  `stress`, `/work/CMakeLists.txt:1745-1750`).
- **Extra compile flags.**
  - eco-kernel and stress-elm: `--local-package eco/kernel=<repo>/eco-kernel-cpp --local-package
    eco/system=<repo>/system-kernel-cpp` (`test/eco-kernel/EcoKernelTest.hpp:46-48`,
    `test/stress-elm/StressElmTest.hpp:25-27`).
  - eco-system: `eco/system` plus `eco/experimental=<repo>/experimental-kernel-cpp`, with
    `checkProcessOutput = true` (`test/eco-system/EcoSystemTest.hpp:33-37`).
  - elm-http: `eco/system` (`test/elm-http/ElmHttpTest.hpp:37-39`).
  - All other suites: none.
- **Discovery.** `discoverTests` lists `<shadow>/src/*.elm` with a top-level `main` or `COMPILE-ERROR`,
  sorted (`ElmE2ETestBase.hpp:1710-1727`). The test name is `<prefix><File>.elm`, e.g. `elm/AddTest.elm`.
- **Filter.** `TEST_FILTER=x cmake --build build --target full|check|run-tests` runs
  `build/test/test --filter x` (`/work/CMakeLists.txt:1729,1736-1740`). The filter is a plain **substring
  of the test name** (`ElmE2ETestBase.hpp:1806`, `collectTests` 1744-1749). `TEST_FILTER=elm` therefore
  matches every `elm*/` name.
- **Phases** (`ElmE2EParallelTestSuite::runFiltered`, `ElmE2ETestBase.hpp:1800-1907`):
  1. Host skips (`JS-ONLY`, `LINUX-ONLY`).
  2. Phase 0: COMPILE-ERROR tests compile, and must fail to.
  3. Phase 1: compile Elm to MLIR. The first test compiles alone, to fill the package caches; the rest run
     in parallel, `hardware_concurrency` at a time (`ElmE2ETestBase.hpp:633-764`).
  4. Phase 2: run each MLIR in its **own spawned child process** (`test --isolated-child <result> elm
     <test|process> <mlir> <elm> <flags>`, `ElmE2ETestBase.hpp:1396-1455`), at most 8 at once
     (`SpawnedChildren.hpp:65`).
- **Compile command** (`ElmE2ETestBase.hpp:525-576`), run from the shadow directory:
  ```
  cd ${BUILD}/test/<suite> && GUIDA_JS_PATH="${BUILD}/compiler/build-xhr/bin/guida.js" \
    sh -c '<NodeBigStack: ulimit -s unlimited; exec node --stack-size=K "$@">' sh \
    /work/compiler/bin/index.js make "${BUILD}/test/<suite>/src/<T>.elm" \
    --output="${BUILD}/test/<suite>/eco-stuff/mlir/<T>.mlir" [--text-mlir] --builddir="<T>" [extraFlags]
  ```
  This is the Stage-1 compiler: `guida.js` built by stock Elm, with eco's JS kernels linked in
  (`ElmE2ETestBase.hpp:374-402`, `/work/compiler/bin/index.js`). There is **no `--optimize`**, so
  `Debug.log` is allowed. `--text-mlir` is added when the environment has `ECO_TEXT_MLIR` set to a value
  other than `0` (`TestSuite.hpp:26-29`), or when the test has `-- TEXT-MLIR:` (`ElmE2ETestBase.hpp:536-539`).
- **Cache.** The output is `${BUILD}/test/<suite>/eco-stuff/mlir/<T>.mlir`. It is recompiled only when
  missing or **older than the test's own .elm** (`needsRecompile`, `ElmE2ETestBase.hpp:506-513`). A
  changed helper module or a new compiler does not invalidate the cache, which is why CLAUDE.md says to
  use `--target full`. The cached files are **MLIR bytecode**: every file starts with the magic
  `ML\xefR` (checked for all 22 cache directories). 1577 of the 1878 non-COMPILE-ERROR tests had a cached file and 46 of those were older than their source,
  e.g. `build/test/elm/eco-stuff/mlir` holds 654 files for 659 tests, 8 of them stale.
- **Run.** The child reads the source's directives: FLAGS, ENV (set at spawn), UNSETENV, STDIN,
  RLIMIT-FSIZE (`ElmE2ETestBase.hpp:1356-1389`). It installs the port echo, then calls
  `EcoRunner::runFile(mlir)`. That parses the MLIR, lowers it through the eco-to-LLVM pipeline, JITs it
  with ORC at `-O0` codegen, and calls `main` (`EcoRunner.cpp:160-312`). The checks run in the child
  ("test" mode) or in the parent ("process" mode).
- **Timeouts and crashes.** The watchdog is `TEST_TIMEOUT_SECONDS = 60` (`IsolatedTestRunner.hpp:28`). It
  can be overridden with `ECO_TEST_TIMEOUT_SECONDS`, and stress runs add their own `timeoutMs`
  (`ElmE2ETestBase.hpp:1474-1487`). `defaultVerdict` (`SpawnedChildren.hpp:394-413`) turns a timeout into
  "Test timed out after 60 seconds" and a signal into "Test crashed: SIG...". A child that exits without
  writing its result record (e.g. `exit(1)` from Debug.todo in test mode) gives "Test exited unexpectedly
  (exit code n)". So **in test mode any crash is a failure**. A test that expects a crash must carry
  `-- EXIT: 1`, which switches it to process mode, where the exit code and the stderr text are checked.
  The failure output is truncated to 500 bytes by default; override with `ECO_TEST_OUTPUT_LIMIT`.

### Compiling one test by hand

Verified in this session. Use a mirror project so that nothing is written under /work/build. The compiler
writes `eco-stuff/<ver>/<builddir>/` next to the `elm.json` it finds.

```sh
P=/tmp/jvm-plan/proj/elm; mkdir -p $P; cp /work/test/elm/elm.json $P/; ln -s /work/test/elm/src $P/src
cd $P
# bytecode MLIR (the default, and what the harness caches):
GUIDA_JS_PATH=/work/build/compiler/build-xhr/bin/guida.js node --stack-size=65500 \
  /work/compiler/bin/index.js make src/AddTest.elm --output=/tmp/x/AddTest.mlir --builddir=AddTest
# MLIR text from the compiler itself (generic op form, "func.func"() ({...}), via Mlir.Pretty):
  ... same ... --output=/tmp/x/AddTest.txt.mlir --builddir=AddTest --text-mlir
# pretty text from bytecode, as CHECK-MLIR does (module->dump() writes to STDERR, so redirect 2>):
/work/build/runtime/src/codegen/ecoc --emit=mlir /tmp/x/AddTest.mlir 2> /tmp/x/AddTest.txt
```

- `GUIDA_JS_PATH` is optional: `index.js` defaults to `../../build/compiler/build-xhr/bin/guida.js`.
- For eco-kernel, stress-elm, eco-system and elm-http, add the suite's `--local-package` flags (listed
  above).
- The output format follows the `--output` extension: `.js`, `.html`, `.mlir`, `.o`, `.so`, `.node`, or
  a native executable (`index.js make --help`).
- One compile takes about 1 s once the package cache is warm. 321 tests compiled in 107 s, 6 at a time.

### The AOT E2E path (`run-aot-e2e`, `/work/test/aot_e2e_main.cpp`)

- Packages: the JIT list minus stress-elm and elm-compile-errors (`aot_e2e_main.cpp:157-178`). Override
  with `ECO_AOT_PACKAGES`.
- Per test:
  1. Compile with Stage 3's `build/compiler/build-kernel/bin/eco-boot-2-runner.js make --optimize
     --builddir=aot_e2e_<T> --kernel-package eco/compiler --local-package=eco/kernel=... --output=...`
     (`aot_e2e_main.cpp:330-363`).
  2. Lower with `build/runtime/src/codegen/eco-boot-native <mlir> -o <elf>` (`aot_e2e_main.cpp:365-385`).
  3. Run the ELF with stdout and stderr captured together. A port-echo or stress test is built as a `.so`
     and run under `aot-port-host` (`aot_e2e_main.cpp:432-505`).
- Verdict (`aot_e2e_main.cpp:551-625`): a signal is a failure; `EXIT` is enforced only when present;
  otherwise the CHECKs are matched unordered against stdout+stderr. At most 4 tests run at once
  (`AOT_E2E_JOBS`). Skips: SKIP-AOT, LINUX-ONLY, COMPILE-ERROR.

### The JS paths (the closest model for a JVM runner)

- **`run-js-e2e.js`** (`/work/test/scripts/run-js-e2e.js:1-60`; CMake target `run-js-e2e`,
  `/work/compiler/CMakeLists.txt:303-309`, run by `full`). It covers only the eco-system and
  elm-conformance projects (`projectSpecs`, 427-441).
  1. Mirror the project into `<build>/test/js-e2e/<name>/project`.
  2. Compile each test with Stage 1 (`index.js make ... --output=<T>.js`, plus the project's
     `--local-package`s).
  3. Run `node <T>.run.js`. The launcher installs the XHR shim, calls `Elm.<T>.init()`, and wires
     `echoOut` to `echoIn` (409-418).
  4. Pass iff the process exits on its own within 60 s with the `EXIT` status (default 0), and its
     stdout+stderr satisfy the CHECKs, unordered (`verifyPatterns` 224-238; timeout 646-659).

  `SKIP-JS` is honoured in eco-system and is a failure in elm-conformance. elm-conformance programs get a
  "mode guard" patch that throws if a Char equality would differ between debug and `--optimize`
  (433-460).
- **`run-elm-e2e.js`** (`/work/test/scripts/run-elm-e2e.js:1-48`; no CMake target, run by hand). It
  compiles with **stock Elm 0.19.1** (`build/toolchain/bin/elm`, its own ELM_HOME) and runs on node with
  the stub DOM `elm-e2e-dom.js`, so the `main = Html.text` programs start. Projects (422-432):
  - elm, elm-core, elm-bytes, elm-json, elm-parser, elm-regex, elm-time, elm-url, elm-html,
    elm-compile-errors
  - eco-mlir, eco-elm, eco-elm-bytes, eco-elm-core, eco-elm-json, eco-elm-regex, eco-elm-conformance
  - elm-conformance

  eco-divergence is deliberately not run. Per the user memory, this runner was green on 0.19.1, 1408/1408,
  on 2026-11-05. **So every non-divergence in-scope expectation is also stock Elm's output.**
- **What a JVM runner can copy.** The JS runner design: mirror the project, compile each test,
  `java ... <T>`, capture stdout+stderr, enforce the exit code (default 0) and a 60 s timeout, use
  unordered CHECK / CHECK-NOT / CHECK-NEXT / CHECK-SAME with `{{regex}}`, honour LINUX-ONLY, and ignore
  CHECK-MLIR, BOXES, TEXT-MLIR and XFAIL-NATIVE. A `SKIP-JVM` marker would be new. The theory forbids a
  second directive dialect (`program-tests.md:159-164`), so it should go into `CheckPatterns.hpp` and be
  documented there.

---

## 4. Inventory of every E2E suite directory

Test count means files with a `main` or `COMPILE-ERROR`. "Runner" says which harnesses run the suite. All
`indirect` dependencies are listed.

| Dir | .elm / tests | Runner | elm.json direct | indirect |
|---|---|---|---|---|
| test/elm | 660 / 659 | JIT, AOT, stock Elm | core 1.0.5, html 1.0.0, json 1.1.3, bytes 1.0.8 | virtual-dom 1.0.3 |
| test/elm-core | 109 / 109 | JIT, AOT, stock Elm | core, html | json, virtual-dom |
| test/eco-elm | 178 / 178 | JIT, AOT, stock Elm | core, html, json, bytes | virtual-dom |
| test/eco-elm-core | 8 / 8 | JIT, AOT, stock Elm | core, html | json, virtual-dom |
| test/eco-mlir | 53 / 53 | JIT, AOT, stock Elm (CHECK-MLIR skipped) | core, html, json, bytes | virtual-dom |
| test/elm-conformance | 70 / 69 | JIT, AOT, JS (run-js-e2e), stock Elm | bytes, core, json, parser 1.1.0, regex 1.0.0, time 1.0.0, url 1.0.0 | (none) |
| test/eco-elm-conformance | 3 / 3 | JIT, AOT, stock Elm | same as elm-conformance | (none) |
| test/eco-divergence | 50 / 49 | JIT, AOT only (never JS or stock Elm) | bytes, core, html, json, parser, regex, time, url | virtual-dom |
| test/elm-bytes | 91 / 91 | JIT, AOT, stock Elm | bytes, core, html | json, virtual-dom |
| test/eco-elm-bytes | 35 / 35 | JIT, AOT, stock Elm | bytes, core, html | json, virtual-dom |
| test/elm-json | 32 / 32 | JIT, AOT, stock Elm | core, html, json | virtual-dom |
| test/eco-elm-json | 6 / 6 | JIT, AOT, stock Elm | core, html, json | virtual-dom |
| test/elm-parser | 40 / 40 | JIT, AOT, stock Elm | core, html, parser | json, virtual-dom |
| test/elm-regex | 5 / 5 | JIT, AOT, stock Elm | core, html, regex | json, virtual-dom |
| test/eco-elm-regex | 2 / 2 | JIT, AOT, stock Elm | core, html, regex | json, virtual-dom |
| test/elm-time | 4 / 4 | JIT, AOT, stock Elm | core, html, time | json, virtual-dom |
| test/elm-url | 3 / 3 | JIT, AOT, stock Elm | core, html, url | json, virtual-dom |
| test/elm-html | 4 / 4 | JIT, AOT, stock Elm | core, html, json | virtual-dom |
| test/elm-http | 29 / 28 | JIT, AOT | eco/system 1.0.0, bytes, core, html, http 2.0.0, json | file 1.0.5, time, url, virtual-dom |
| test/elm-compile-errors | 223 / 222 (all COMPILE-ERROR) | JIT (phase 0), stock Elm | core, html | json, virtual-dom |
| test/eco-kernel | 22 / 21 | JIT, AOT | eco/kernel 1.0.0, eco/system, bytes, core, html, json, time | file, http, url, virtual-dom |
| test/eco-system | 320 / 298 | JIT (process mode), AOT, JS (run-js-e2e) | eco/experimental 1.0.0, eco/system, bytes, core, html, http, json, time, virtual-dom 1.0.3, folkertdev/elm-flate 2.0.6 | file, url |
| test/stress-elm | 118 / 115 | `stress-test` binary (not `test`), AOT only via ECO_AOT_PACKAGES | eco/kernel, eco/system, bytes, core, html, http, json, time | file, url, virtual-dom |
| test/elm-bugs | 131 / 126 | **none: not in ELM_TEST_PACKAGES and not referenced by any runner** | browser 1.0.2, bytes, core, file, html **1.0.1**, http, json **1.1.4**, parser, random 1.0.0, regex, svg 1.0.1, time, url | virtual-dom **1.0.5** |
| test/elm-bug-fixes | 9 / 9 | **none (unregistered)** | core, html | json, virtual-dom |
| test/conformance | 1 / 1 (WsAutobahnClient) | Autobahn/h2spec scripts, by hand | eco/system, bytes, core | file, http, json, time, url, virtual-dom |

Versions not repeated in the table: core 1.0.5, html 1.0.0, json 1.1.3, bytes 1.0.8, virtual-dom 1.0.3,
parser 1.1.0, regex 1.0.0, time 1.0.0, url 1.0.0, unless shown otherwise.

- elm-bugs and elm-bug-fixes are upstream Elm issue reproductions, e.g. `BytesIssue15...`,
  `CompilerIssue1890...`. The theory says such a directory is "silently unrun"
  (`program-tests.md:167`), and only `plans/native-port-values.md:1287,1295` mentions elm-bugs. Their
  classification is in the TSV, but they are not part of any runner today.
- `/work/build/test/eco-tensor` is a stale shadow of a suite that has been removed
  (`test/CMakeLists.txt:61-64`).
- The package cache the eco compiler uses is `~/.eco/0.2.0/packages`. Stock Elm uses `~/.elm/0.19.1/packages`.

---

## 5. Classification by the packages a program uses at run time

**Method** (`/tmp/jvm-plan/scripts/classify.py`):

1. Convert each test's MLIR to text. The 1531 fresh cached bytecode files were converted with `ecoc --emit=mlir`.
   The 321 tests with no cached MLIR, or with MLIR older than the source, were compiled into the /tmp
   mirror.
2. Collect every `@Elm_Kernel_<Mod>_<fn>`, `@Eco_Kernel_<Mod>_<fn>` and `@Eco_System_*` symbol. These are
   declared `func.func private ... {is_kernel = true}` with dummy bodies and are called with `eco.call`.
   Typed variants carry suffixes like `_Int`, `_Float`, `_Int_Char`.
3. Map kernel modules to packages using the kernel JS files in `~/.eco/0.2.0/packages/*/*/*/src/Elm/Kernel`:
   - **elm/core**: Basics, Bitwise, Char, Debug, JsArray, List, Platform, Process, Scheduler, String, Utils
   - elm/json: Json
   - elm/virtual-dom: VirtualDom
   - elm/bytes: Bytes
   - elm/parser: Parser
   - elm/regex: Regex
   - elm/time: Time
   - elm/url: Url
   - elm/http: Http
   - elm/browser: Browser
   - elm/file: File
   - eco/kernel: MVar, Crash, GC, Hash, NativeDriver
   - eco/system: the other `Eco_Kernel_*`, plus `Eco_System_*`

   Basics and Bitwise never show up as kernel symbols, because they are eco ops.
4. Also map the module prefix of every compiled function name (e.g. `Json_Decode_field_$_3` is
   Json.Decode) to its package, to catch pure-Elm package code.

**Refinements:**
- `[html-text-main]`: the program's only elm/html or virtual-dom use is `Elm_Kernel_VirtualDom_text`, and
  no Html or VirtualDom Elm functions remain. elm/html is then not counted as used.
- `[json-implicit]`: Json kernels are referenced but the test imports no `Json.*` module. These calls come
  from the compiler-generated flags decoder (every `Platform.worker`) or port codecs. Json is then not
  counted as a user dependency.
- Tests whose MLIR could not be produced fall back to an import-based class, marked with `?`. There are 27:
  - 10 eco-divergence Port*/Flags* tests and a few others fail to compile with the current Stage-1 build
    (port-type errors). The test sources are ahead of the build (native-port-values work).
  - `elm/MutualLetRecIntAfterSiblingCaptureTest` compiles, but its MLIR fails verification:
    `CGEN_CLOSURE_005 ... expects 'i64'` (`/tmp/jvm-plan/mlirtext/elm/MutualLetRecIntAfterSiblingCaptureTest.mlir`).
  - 13 elm-bugs reproductions are rejected by the compiler.

**Counts per suite.** A, B and C are in scope.
- **A** = core plus `main : Html` only.
- **B** = core plus a worker (with implicit flags/port Json).
- **C** = core with neither (0 such tests: every program either returns Html or is a worker).

| suite | tests | A core+Html.text main | B core worker (json-implicit) | C core, no html/json | json (user) | bytes | html/vdom/browser at runtime | eco/system or eco/kernel | other pkg (parser/regex/time/url/http/random, mixes) | COMPILE-ERROR | no valid MLIR |
|---|---|---|---|---|---|---|---|---|---|---|---|
| elm | 659 | 632 | 23 | 0 | 3 | 0 | 0 | 0 | 0 | 0 | 1 |
| elm-bytes | 91 | 0 | 0 | 0 | 0 | 90 | 0 | 0 | 0 | 0 | 1 |
| eco-kernel | 21 | 0 | 0 | 0 | 0 | 0 | 0 | 21 | 0 | 0 | 0 |
| eco-system | 298 | 0 | 2 | 0 | 0 | 0 | 0 | 292 | 0 | 3 | 1 |
| elm-core | 109 | 104 | 5 | 0 | 0 | 0 | 0 | 0 | 0 | 0 | 0 |
| elm-html | 4 | 0 | 0 | 0 | 0 | 0 | 4 | 0 | 0 | 0 | 0 |
| elm-http | 28 | 0 | 0 | 0 | 0 | 0 | 0 | 23 | 5 | 0 | 0 |
| elm-json | 32 | 0 | 0 | 0 | 32 | 0 | 0 | 0 | 0 | 0 | 0 |
| elm-parser | 40 | 0 | 0 | 0 | 0 | 0 | 0 | 0 | 40 | 0 | 0 |
| elm-regex | 5 | 0 | 0 | 0 | 0 | 0 | 0 | 0 | 5 | 0 | 0 |
| elm-time | 4 | 0 | 0 | 0 | 0 | 0 | 0 | 0 | 4 | 0 | 0 |
| elm-url | 3 | 0 | 0 | 0 | 0 | 0 | 0 | 0 | 3 | 0 | 0 |
| elm-conformance | 69 | 0 | 36 | 0 | 13 | 6 | 0 | 0 | 14 | 0 | 0 |
| elm-compile-errors | 222 | 0 | 0 | 0 | 0 | 0 | 0 | 0 | 0 | 222 | 0 |
| eco-divergence | 49 | 14 | 6 | 0 | 2 | 6 | 1 | 0 | 5 | 5 | 10 |
| eco-mlir | 53 | 22 | 15 | 0 | 2 | 14 | 0 | 0 | 0 | 0 | 0 |
| eco-elm | 178 | 165 | 9 | 0 | 2 | 1 | 0 | 0 | 0 | 0 | 1 |
| eco-elm-bytes | 35 | 15 | 0 | 0 | 0 | 20 | 0 | 0 | 0 | 0 | 0 |
| eco-elm-core | 8 | 8 | 0 | 0 | 0 | 0 | 0 | 0 | 0 | 0 | 0 |
| eco-elm-json | 6 | 0 | 0 | 0 | 6 | 0 | 0 | 0 | 0 | 0 | 0 |
| eco-elm-regex | 2 | 0 | 0 | 0 | 0 | 0 | 0 | 0 | 2 | 0 | 0 |
| eco-elm-conformance | 3 | 0 | 3 | 0 | 0 | 0 | 0 | 0 | 0 | 0 | 0 |
| stress-elm | 115 | 1 | 4 | 0 | 0 | 0 | 0 | 28 | 82 (mostly elm/time via StressHarness) | 0 | 0 |
| elm-bugs (unregistered) | 126 | 23 | 6 | 0 | 1 | 3 | 5 | 0 | 20 (1 elm/random, pure Elm) | 55 | 13 |
| elm-bug-fixes (unregistered) | 9 | 2 | 0 | 0 | 0 | 0 | 0 | 0 | 0 | 7 | 0 |
| conformance | 1 | 0 | 0 | 0 | 0 | 0 | 0 | 1 | 0 | 0 | 0 |
| **total** | **2170** | **986** | **109** | **0** | **61** | **140** | **10** | **365** | **180** | **292** | **27** |

**In scope ("only elm/core", plus the Html.text stub and the generated Json): 1095 tests.**
- By runner: 1060 are in suites the `test` binary registers, 5 are in stress-elm (the `stress-test`
  binary), and 31 are in the unregistered elm-bugs / elm-bug-fixes.
- By suite: elm 655, eco-elm 174, elm-core 109, eco-mlir 37, elm-conformance 36, eco-divergence 20,
  eco-elm-bytes 15, eco-elm-core 8, eco-elm-conformance 3, eco-system 2, stress-elm 5, elm-bugs 29,
  elm-bug-fixes 2.

**"Core-only except for `main : Html`": 986 tests.** What that drags in at run time:
- Exactly one kernel symbol, `Elm_Kernel_VirtualDom_text : !eco.value -> !eco.value`. It is called once,
  as main's result, and the value is discarded by the runner.
- No other VirtualDom symbol, and no `Html_*` or `VirtualDom_*` Elm function.

So the JVM kernel needs only a **stub** for it. Returning the argument string, or any object, is enough.
Nothing reads the result, and the tests' CHECKs do not depend on it.

**Pure-Elm packages.** "Pure Elm" packages hardly occur outside elm/core:
- elm/html's `Html.text` is inlined straight to the kernel.
- elm/random appears in 1 unregistered elm-bugs test.
- folkertdev/elm-flate appears in 1 eco-system test.

Several "elm/*" packages that look pure have kernels: parser, url, time. So "core + pure Elm" adds almost
nothing over the A+B set.

**Whether to count workers (B).** If workers are counted, the JVM kernel needs Platform, Scheduler and
Process plus the 21 Json symbols in the TSV (flags and port codecs). If not, the target is the 986 "A"
tests, plus none of the B ones. Note that 79 of the 109 workers use no ports: they need only
`Json_succeed` for the unit flags decoder, plus Task/Process.

Per-test detail is in `/tmp/jvm-plan/research/R2-test-classification.tsv`. The `mlir_source` column takes
these values:
- `mlir`: from the harness cache.
- `mlir-recompiled`: compiled in this research; this covers missing or stale cache entries.
- `mlir-invalid`: produced, but failed verification.
- `none`: compile failed, or the test is a COMPILE-ERROR test.

---

## 6. Kernel symbols referenced by in-scope tests

The full list, with counts, is `/tmp/jvm-plan/research/R2-kernel-symbols-in-scope.tsv`: 118 symbols over
the 1095 tests (A+B). The most referenced:

| Symbol | Tests |
|---|---|
| `VirtualDom_text` | 986 |
| `List_reverse` | 265 |
| `Platform_batch`, `Platform_registerFlagsDecoder`, `Platform_worker` | 109 each |
| `Json_succeed` | 108 |
| `JsArray_empty`, `JsArray_initializeFromList_Int` | 62 each |
| `Platform_leaf` | 52 |
| `List_toArray`, `String_join` | 48 each |
| `JsArray_foldr` | 46 |
| `String_cons` | 44 |
| `String_slice` | 43 |
| `Scheduler_andThen`, `Scheduler_succeed` | 32 each |

The long tail covers List map2..map5 (typed variants), `sortBy`/`sortWith`, String
split/words/lines/trim/toInt/toFloat/toUpper..., `Char_toUpper/Lower/LocaleUpper/LocaleLower`,
`Utils_compare/lt/gt/ge/le/equal/append`, `Debug_toString_typed`, `Debug_todo` (4), `Debug_log` (1, as a
function value), `Process_sleep` (15), `Scheduler_spawn/kill/onError/fail`, and the 21 Json codec symbols.

The 126 ops are in `R2-eco-ops-in-scope.tsv`. The core of it:
- Control and closures: `eco.call`, `eco.dbg`, `eco.case`, `eco.papCreate`, `eco.papExtend`, `scf.while`
  (459 tests).
- Constructors and projections: `eco.construct.*`, `eco.project.*`.
- Arithmetic and conversions: `eco.int.*`, `eco.float.*` (including trig, log, pow, isNaN), `eco.char.*`.
- Strings: `eco.string.append/from_int/from_float/length/cmp_order`.
- Arrays: `eco.array.*`.
- Boxing: `eco.box/unbox`.
- `eco.type_table`.

The reference semantics for each op is its lowering in `/work/runtime/src/codegen/Passes/EcoToLLVM*.cpp`.

---

## 7. Tests that expect crashes, non-zero exits, timeouts or other abnormal ends

**How an expectation is expressed.** The only way to expect an abnormal end is `-- EXIT: <n>`, together
with CHECK / CHECK-NOT on the combined output. The stderr text counts in process mode. There is no
expected-timeout or expected-signal directive:
- In every harness, a timeout (60 s) is always a failure.
- A signal is always a failure.
- In JIT test mode, any non-zero exit without `-- EXIT:` is a failure.

`XFAIL-NATIVE` exists, but no test uses it today.

All EXIT tests outside eco-system (eco-system has 249 of them):

| Test | Class | Expectation |
|---|---|---|
| eco-divergence/DebugTodoFunctionTest | in scope (A) | stderr `Debug.todo: fn`, no `after todo`, EXIT 1 |
| eco-divergence/DebugTodoPendingTimerTest | in scope (B) | `Debug.todo: boom` with a timer pending, EXIT 1; the pending timer must not keep the process alive |
| eco-divergence/FunctionEqualityFalseTest | in scope (A) | EXIT 0; `==` on functions gives False instead of Elm's throw |
| eco-kernel/CrashPrimitiveExitTest, CrashExitPendingTimerTest | eco/kernel | `Eco crash: boom...`, EXIT 1 |
| elm-bugs/BytesIssue9DecoderSwallowsExceptionTest | unregistered, bytes | `boom`, EXIT 1 |
| elm-bugs/CoreIssue1043PortErrorObjectObjectTest | unregistered, B | port type error text naming `echoIn` and `1337`, EXIT 1 |
| stress-elm/EcoSystemHttpServerHtml, EcoSystemHttpServerSequential | eco/system | EXIT 0 |
| eco-system: 2 in-scope (HarnessExitZeroTest, PackageLinksTest) plus 247 others | | various |

Other in-scope tests that reference `Debug.todo` and are expected to pass, because the todo is never
reached:
- `elm/KernelCallOverAppliedTest`
- `eco-mlir/DebugRawPrimitiveTest`
- `eco-mlir/KernelValueCanonicalTest`
- `elm-conformance/KernelValueCallbackTest`

The crash output formats a JVM runtime must reproduce: `Debug.todo: <msg>\n` on stderr then exit status 1
(`DebugExports.cpp:44-54`), and `Elm runtime error: <msg>` then exit 1 (`RuntimeExports.cpp:3184-3200`).
These are eco's format, not Elm's ("TODO in module ..."), hence the DIVERGENCE note. Output printed before
the crash must already be flushed. "Debug.log before the todo" must appear; "after todo" must not.

**Resource-heavy in-scope tests.** No test expects a stack overflow. Several do deep or long work that a
JVM's default 512 KB to 1 MB thread stack may not survive unless the backend compiles tail calls to loops
(`scf.while`, 459 tests) and `List.foldr` and friends avoid deep recursion:
- `List.range 1 3000000` in `elm/TaggedUnionTest`, `TaggedUnionDerefExtTest`, `eco-elm/RootStackAppendLargeTest`.
- `List.range 0 4299999` in `eco-elm-json/RootStackJsonLargeListTest` (Json, so not in scope).
- `List.range 1 300000` in `elm-conformance/ArrayMapDebugLogKindTest`.
- `String.repeat 70000`, 100000-element ranges, and 200000-iteration loops; 84 in-scope-suite files hold
  6+ digit constants.

The native runtime runs on a big-stack thread, and the JIT harness also raises the Node stack for the
compiler. Run the JVM main on a thread with a large stack (e.g. `new Thread(null, r, "main", 1L<<30)`) or
`-Xss`.

---

## 8. Representation-sensitive behaviour a JVM implementation must reproduce exactly

The non-divergence in-scope suites also pass on stock Elm 0.19.1 (run-elm-e2e) and, for elm-conformance,
on eco's JS backend. Their expectations are therefore at the intersection of JS semantics and eco-native
semantics. eco-divergence pins the places where eco's native behaviour differs from Elm and wins.

- **Int is 64-bit two's-complement.** The JVM's `long` matches. Expectations print values up to and
  beyond 2^53: `9007199254740991` in PortEchoIntTest, and `123456789012345678` in
  `eco-mlir/KernelSequenceTest`. Divergences:
  - `eco-divergence/BitwiseLargeShiftTest`: shifts are 64-bit; Elm shifts in 32 bits.
  - `FloatToIntRangeTest`: Float to Int saturates, and NaN gives 0. Java's `(long)d` saturates and maps
    NaN to 0 in exactly the same way.

  Integer division (`//`) by 0 is 0, and `MIN // -1` is MIN. `modBy 0` and `remainderBy 0` are 0
  (`/work/runtime/src/codegen/Passes/EcoToLLVMArith.cpp:91-200`; CGEN_084). Java's `/` and `%` **throw**
  on 0, so these need explicit guards. `round` is JS `Math.round` (ties toward +infinity), then saturation
  (`EcoToLLVMArith.cpp:611-636`). Java's `Math.round(double)` also rounds half up, but returns a
  saturated long only for in-range values; check the edge cases.
- **Float to String is JavaScript's `Number.prototype.toString`.** Shortest round-trip digits. Fixed
  notation for 1e-6 <= |x| < 1e21; otherwise `1e+21`, `1e-7`, `1.5e+300` with no exponent padding. `NaN`,
  `Infinity`, `-Infinity`, and `0` for -0.0. Integers print without `.0`.
  - Defined in `/work/runtime/src/allocator/StringOps.hpp:1786-1872` (`formatFloatShortest`, used by
    `String.fromFloat` via `elm_string_from_double`, `/work/elm-kernel-cpp/src/core/StringExports.cpp:155-166`).
  - Also in `/work/runtime/src/allocator/RuntimeExports.cpp:131-197` (`print_float`, used by `Debug.log`).
  - Tests: `elm/StringFromFloatJsFormatTest`, `elm-conformance/DebugToStringTest` (`1.7976931348623157e+308`,
    `5e-324`), `JsonEncodeFloatFormatTest`, `PortEchoFloatTest` (`-1e-7`).

  Java's `Double.toString` uses a different layout (`1.0`, `1.0E-7`). It does produce the shortest digits
  on JDK 19+, so the digits can be reused and laid out the JS way.
- **`Debug.log` / `Debug.toString` format** (typed printer, `/work/runtime/src/allocator/RuntimeExports.cpp`
  3331-3420 and 3882-3900, `print_typed_value` from 4178):
  - Label: `label: value`.
  - Lists `[1,2,3]`; tuples `(1,"a")`, with no spaces.
  - Records `{ a = 1, b = "x" }`, with spaces; the empty record is `{}`.
  - Constructors `Just 5`, `Box { n = 2 }`, nested in parentheses `Just (Just 1)`. Negative numbers are
    not parenthesised: `Just -1`.
  - Strings in double quotes, escaping `\\ \n \t \r \v \0 \"`. Chars in single quotes, as one code point,
    escaped the same way.
  - `Dict.fromList [...]`, `Set.fromList [...]`, `Array.fromList [...]`.
  - `<function>`, `<internals>` (e.g. Json values, `elm-conformance/JsonValueFormsTest`), `True`/`False`,
    `()`.
  - No length cap; depth cap 1000, printed as `...`.

  Constructor names, field names and Bool/Unit constants come from `eco.type_table`.
- **Strings are UTF-16 semantically.** `String.length` and slicing are in UTF-16 units; `Char` is a code
  point, i32 (CGEN_015, HEAP_025 in `/work/design_docs/invariants.csv`). Java `String` (UTF-16) matches;
  use code-point APIs for Char. Strings compare by unsigned UTF-16 units (`StringOps.hpp:2176`); Chars
  compare by code point (`/work/elm-kernel-cpp/src/core/Utils.cpp:418`). Tests include the
  `elm/CharAstral*` tests (`'😀'`, `'𝄞'`), `eco-mlir/StringSpanSliceReverseTest` (`"c😀ba"`), and the
  unregistered elm-bugs lone-surrogate test.
- **Case mapping.** Char case mapping uses Unicode **17.0** simple mappings from eco's own tables
  (`/work/runtime/src/allocator/CaseMapTables.hpp:3-11`; `/work/elm-kernel-cpp/src/core/Char.cpp`).
  `eco-divergence/CharSimpleCaseTest`: `toUpper 'ß'` stays one Char. A JDK's `Character.toUpperCase` uses
  the JDK's Unicode version (15.1 in JDK 21, 16.0 in JDK 24/25), so results can differ on code points added
  since. Embed the same tables, or generate them from CaseMapTables.hpp. In-scope uses: `Char_toUpper`
  (18 tests), `Char_toLower` (8), `String_toUpper/toLower`, `Char_toLocale*` (3).
- **`String.toInt` / `String.toFloat`** follow elm/core's JS (`StringOps.hpp:1680-1730`):
  - toInt: optional `+` or `-`, ASCII digits only, must fit in 64 bits, else Nothing.
  - toFloat: JS `Number(str)`, without whitespace or hex/bin/oct; overflow gives `Just Infinity`;
    `Infinity` is accepted.
- **Comparison and equality.**
  - `compare` on Float uses IEEE rules (NaN compares false). `eco-divergence/FloatIeeeSemanticsTest`: Elm
    differs here.
  - `==` on functions is False/True rather than a throw (FunctionEqualityFalseTest, EXIT 0).
  - Dict equality compares contents, not tree shape (`Utils.cpp:37-40`).
  - `List.sortBy` and `sortWith` are stable, as in JS.
- **Ordering and hashing.** No in-scope expectation depends on hash order or addresses. Dict and Set print
  in key order; no pointer or address is ever printed. Evaluation order does matter where CHECK-NEXT pins
  it: strict, `let` bindings in source order, effects in the order Elm's scheduler gives (e.g.
  `elm/CmdBatchOrderTest`: a batch is handed over last-first). The output order is otherwise free, because
  CHECKs are unordered.
- **Ports and flags across the JSON boundary.** The JIT feeds JSON flags through a test JSON driver
  (`ElmE2ETestBase.hpp:806-833`). The worker init in `PlatformRuntime.cpp:842-870` gives a missing flag of
  `Maybe` type `Nothing`, of `Json.Value` type `null`, and of unit type `()`; any other type is an error.
  The native port echo keeps values in heap form. Only when the payload types differ does it round-trip
  through JSON, ending with exit 1 on a decode error (`ElmE2ETestBase.hpp:775-804`).
