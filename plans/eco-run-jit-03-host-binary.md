---
status: not-started
updated: 2026-12-15
---

# `eco run` JIT 03: the `eco-run` host binary

Part of the series indexed in `plans/eco-run-jit.md`. The lazy-round contract (M33, the
master's `CONTRACT-LAZY.md` of 2026-12-15) and master rulings M1, M5, M6, M7, M9, M12, M15, M16,
M17 (confirmed by the user, M31 U5), M19, M22, M23, M24, M29, M30, M31 U2 and M32 apply here.
Implementation order (M33b): 01, 02, 04, 07, **08, then this plan**, then 14, 05, 06, ... This
plan builds `eco-run` directly on sub-plan 08's lazy engine. It conforms to 02's "Final API", to
04's hand-over H1-H6, and to 08's engine interfaces as listed in "Uses from sub-plan 08"; it
provides what 01, 05, 06, 11 and 13 use.

**Changes in the lazy rewrite (2026-12-15).** The user decided that the JIT must lower lazily,
on the first call of each function (M32 U8). The earlier text of this plan built `eco-run` as an
eager walking skeleton on today's `EcoJIT` IR path, before 08. That skeleton is gone: 08 now lands
first and is `eco-run`'s first and only engine. What changed here: `eco-run` hands the MLIR bytes
to 08's loader and keeps the buffer, the MLIR context and the LLVM-dialect module alive for the
whole run (M5, contract 3.1); the command line has `--jit-threads=<n>` and `--eager` instead of
`--split` and `--parallel-opt`, and the platform rule M33c; a lowering or link failure after the
guest started is a 125 too (M33g), with the ready file withdrawn; LLVM's fatal-error handlers stay
installed for the whole run; the lowering report is printed at exit, with the run's lazy totals;
bound B-03 is re-defined for a lazy engine. The shared pipeline helpers
(`closedWorldPipelineOptions`, `runEcoToLLVMPipeline`) and the `EcoJITOptions` fields
`verifyTranslation` and `objectCompiled` are no longer this plan's (the first moves to 08, which
lands first and uses it in contract 3.1; the second dies with the IR path). The binary, its CMake
recipe, the static musl link, the malloc, the size record, the Docker check, the exit-status
table, the test script, Windows and macOS are kept.

## Goal

When this plan is done, the build has a new executable, `eco-run`:

```
eco-run [options] <program.mlir> [-- guest-arg ...]
```

It reads a whole-program eco MLIR file (text or bytecode) into private memory once, hands the
bytes to sub-plan 08's loader, which parses them, runs the closed-world MLIR pipeline, plans the
lazy units, links the stub object, the data unit and the units of `__eco_init_globals` and
`eco_main` ("prepare the lazy program", contract 3.1), and then runs the guest through sub-plan
02's `eco::runProgram` on the 64 MiB program thread. Every other unit is lowered on its first
call, on 08's compile threads. The buffer, the MLIR context and the module live until the
process ends. `eco-run` exits with the guest's exit code; or with 125 and one `eco-run: ` line
for every failure it detects itself, before the guest's `main` or after it (M33g); or by the
signal of a crash. With `--report-lowering` it prints the lowering report at exit. It is built
for every configuration that builds the MLIR half of the runtime, static musl included. It has its
own test script.

Non-goals (each belongs to another sub-plan):

- The lazy engine itself: the unit plan, stubs, slots, the resolver, the data unit, compile
  threads, publishing, the code slab (08). This plan only drives it.
- The `eco run` command in `eco` (05). The corpus parity gate (06): the tests here compare a
  handful of programs with their native executables, no more.
- JITLink, TLS fast paths (09, 10). The object cache (11): `--cache-dir` and `--no-cache` are
  accepted and ignored here (M9). Tiering and speculative lowering (12, measurement only, M33k).
- The frame-record GC walk and the registration of JIT code with `JitCode` (14, after this plan;
  until then the GC walk over JIT frames uses today's path, M33b).
- A crash reporter (13, M24). Until 13 adds one, `eco-run` installs no crash handler of its own;
  a crash signal ends the process by that signal, before and after 13.
- The Windows switch: the CMake option `ECO_RUN_WINDOWS` (default ON, M31 U2) and the refusal of
  a build with it OFF are sub-plan 05's (M30); 13 ships `eco-run.exe` in the Windows bundle and
  documents the Windows gap list. This plan does not gate `eco-run` on Windows: `eco-run.exe` is
  built there and `eco run` uses it, unverified (`windows-low-priority`), and in eager mode
  (M33c). The known defect of M31 U2 applies: the Windows JIT registers no unwind data, so a GC
  stack walk can miss roots in deeper JIT frames and a program run there can corrupt its heap
  under collection.

## Depends on / provides

### Uses from sub-plan 02 (its "Final API", verbatim)

Header `runtime/src/platform/ProgramStart.hpp`, in `EcoRuntimeStatic`: `eco::ProgramHooks`
(`context`, `registerKernelGcRoots`, `installStackMap`, `initGlobals`, `registerEffectManagers`,
`beforeMain`, `callMain`, `afterMain`, `newThread`, `honourExitMajorGc`), `eco::ProgramStatus`
(`Ran`, `BadHooks`, `StackMapFailed`, `BeforeMainFailed`, `MainFailed`), `eco::ProgramResult`
(`status`, `exitCode`, `mainValue`, `onNewThread`), `eco::initProgramProcess()`,
`eco::installExitStatistics()`, `eco::runProgram(const eco::ProgramHooks &)`. In
`runtime/src/allocator/RuntimeExports.h`: `extern "C" void eco_set_guest_argv(int argc, const
char *const *argv)` (copies its input).

How `eco-run` meets 02's contract with 03 (items 1-7):

| 02 item | `eco-run` |
|---|---|
| 1 | `initProgramProcess()` is the first call in `main`; `installExitStatistics()` only after `prepareProgram` succeeded, immediately before `runProgram` |
| 2 | `eco_set_guest_argv` before `runProgram`, from a local vector (02 copies it) |
| 3 | `prepareProgram` returns only after 08 linked the stub object, the data unit and the units of `__eco_init_globals` and `eco_main` (every unit under `--eager`), each with its stack-map section added; `installStackMap` only asks the engine whether it is ready |
| 4 | module initializers of the up-front objects ran inside 08's `loadProgram`, before `runProgram` |
| 5 | `newThread = true`, `honourExitMajorGc = true`; `callMain` calls `eco_main` (its stub's address) directly as `int64_t (*)()` |
| 6 | every status other than `Ran` gives `eco-run: <reason>` and 125; on Windows the process ends with `eco_terminate_process(status)` |
| 7 | the heap configuration is validated on the main thread with `Elm::Allocator::environmentConfig` before anything is read (125 if it throws) |

### Uses from sub-plan 04

- CMake static library `EcoJitSymbols` (`runtime/src/jit/symbols/CMakeLists.txt`): the generated
  table; linking it pulls every runtime-callable kernel member. No whole-archive, no exported
  symbols, no `dlsym` (CGEN_102 `JitSymbolResolution`).
- `eco::registerRuntimeSymbols(eco::EcoJIT &)` with its pre-check over every external
  declaration of the up-front module (called inside 08's loader; its failure reaches this plan as
  `LoweringStage::Symbols`).
- `EcoJIT::echoSessionErrors(std::string prefix, llvm::raw_ostream &os = llvm::errs())`.
- The `check-jit-symbols` target, whose host list this plan extends with `eco-run`.

04's H1-H6 are adopted: H1 in step 3 (link line, musl allocator function, `check-jit-symbols`),
H2 in step 2 (`echoSessionErrors` in `beforeMain`; the other error paths are inside 08's loader
and mapped in "Exit status"), H3 in step 3's check, H4 in step 4 (cases `link-failure` and
`http-server-kernel`), H5 in step 6, H6 in step 7.

### Uses from sub-plan 08 (exactly what this plan needs)

08 lands before this plan (M33b) and is authoritative for these names. The contract fixes the
behaviour (section 3) but not every C++ name; the names below are the eager draft's names that
the index lists in 3.5 (`EcoProgramLoader`, `loadProgram`, `LoadOptions`, `LinkedProgram`,
`LoweringError`, `LoweringStage`), extended for laziness. Where 08's final text names a thing
differently, step 2's code uses 08's name; the behaviour below is what this plan needs.

| # | need | used in |
|---|---|---|
| N1 | CMake static library `EcoProgramLoader`, header `runtime/src/jit/EcoProgramLoader.h`, built wherever `EcoNativeDriverStatic` is (glibc, static musl, macOS, Windows), defined in `runtime/src/codegen/CMakeLists.txt` before the `endif()` at `:1631`; it links `EcoNativeDriverStatic`, `EcoJitSymbols` and LLVM's ORC/RuntimeDyld libraries, and holds no runtime | step 3 |
| N2 | `llvm::Expected<eco::jit::LinkedProgram> eco::jit::loadProgram(std::unique_ptr<llvm::MemoryBuffer> mlir, const eco::jit::LoadOptions &)`: contract 3.1 steps 1-4 (parse and verify, closed-world pipeline, unit plan and program index, stub object, data unit, the units of `__eco_init_globals` and `eco_main`; every unit when `eager`), 04's symbol pre-check, module initializers of what it linked. The returned program **owns the buffer, the MLIRContext and the LLVM-dialect module for the whole run** (M5). Errors are `eco::LoweringError(stage, text)` with `LoweringStage { Parse, Pipeline, Backend, Symbols, Link }`; MLIR diagnostics of `Parse` and `Pipeline` are already on stderr; a `Backend` or `Link` text of a unit names the unit's function (public name); a full code slab names `ECO_RUN_CODE_SLAB_MB` (M19). `LinkedProgram` is movable (or `loadProgram` returns `std::unique_ptr<LinkedProgram>`; step 2 then drops one `make_unique`) | step 2 `prepareProgram` |
| N3 | `LoadOptions` fields: `unsigned optLevel` (0-3, every unit), `unsigned jitThreads` (0 automatic), `bool eager`, `bool closedWorld`, `bool verbose`, `eco::LoweringStats *stats` (08 records the reserved phases of M12 and its backend phases into it, from any thread), and `std::function<void(llvm::StringRef function, llvm::StringRef error)> lateFailure`: called on a compile thread when a unit requested **after `loadProgram` returned** fails to lower or link (code slab exhaustion and LLVM error diagnostics included), with the requesting mutator parked and before anything of that unit is published (M33f); `function` is the public name of the function whose call requested the unit; it is not expected to return | step 2 |
| N4 | `LinkedProgram` members: `std::unique_ptr<eco::EcoJIT> engine` (04's `echoSessionErrors`; the ready check, called `stackMapsComplete()` in the eager draft: true once every unit linked so far has added its stack-map section); `int64_t (*entry)()` (`eco_main` through its stub); `void (*initGlobals)()` (through its stub, or null when the module defines none); `bool lazy` (false when `eager`); `unsigned compileThreads` (the effective count); `LazyTotals lazyTotals() const` (safe on any thread at any time); `void finishForExit()` (see N5) | steps 2, 4 |
| N5 | `finishForExit()`: idempotent, callable from an `atexit` handler on any thread; returns once no unit is being lowered or linked; afterwards the engine starts no new unit (a later request blocks for ever; the program has one mutator thread, see Current state) and records nothing more into `LoadOptions::stats`, so `LoweringStats::print` may run (its rule, `LoweringStats.h:122-124`) | step 2 `finishRun` |
| N6 | `struct LazyTotals { uint64_t functions, units, unitsLowered, functionsLowered; Duration unitTime; uint64_t pauses; Duration pauseTotal, pauseMax; }` (`Duration` = `std::chrono::steady_clock::duration`): functions of the program index; units of the plan (not counting the stub object and the data unit); units lowered and published so far and their functions; the sum over those units of their lowering-plus-link wall time; how many times a mutator waited in the resolver, the total and the longest wait | step 2 report rows |
| N7 | `llvm::StringRef eco::jit::currentLoweringFunction()`: thread-local; while a compile thread lowers or links a unit, the public name of the function whose call requested it; empty otherwise. Read by `eco-run`'s LLVM fatal-error handler, which runs on the failing thread | step 2 `fatalLlvmError` |
| N8 | an error diagnostic of an `LLVMContext` used for unit lowering (for example an inline-asm parse error) becomes the unit's failure (`lateFailure`, or a `Backend` error before `loadProgram` returns), never LLVM's default handling. No code in `runtime/src` installs an LLVM diagnostic handler today (Current state) | test `late-lowering-failure` |
| N9 | 08 installs no LLVM fatal-error or bad-alloc handler of its own in the loader or on its compile threads (the host owns them; there is one process-wide handler, `ErrorHandling.h:27-43`; that a second install asserts is in LLVM's library source, **UNVERIFIED** here) | step 2 `runTool` |

`eco-run` reads `ECO_JIT_EAGER` itself and passes `LoadOptions::eager`; if 08's loader also
honours the variable, the result is the same. The pipeline helpers `eco::closedWorldPipelineOptions()`
and `eco::runEcoToLLVMPipeline(...)` (contract 3.1) are 08's now; this plan does not call them.

### Uses from sub-plan 01

The lowering report contract (M12, re-based by 01 for the lazy engine; this plan proposes the
exit rows in "The lowering report at exit"), the start-up harness that evaluates B-03, and the
history folder `local-dev/bench-run-history/` (step 6 writes the size record there).

### Provides to later sub-plans

| item | form | used by |
|---|---|---|
| `eco-run` executable | CMake target `eco-run`, in ALL; `$<TARGET_FILE:eco-run>`, in the `build` tree `build/runtime/src/codegen/eco-run` | 01, 05, 06, 13 |
| command line | "Command line" below (contract 3.8): options only as `--name=value`, `-O0`..`-O3`, flags; last occurrence wins; first `--` ends options | 01, 05, 06 |
| modes | lazy by default; `--eager` or `ECO_JIT_EAGER=1`; forced eager off Linux x86-64 (M33c), with the `--verbose` line `eco-run: lazy: off (platform)` | 01, 06, 13 |
| exit status | guest's code; 125 with `eco-run: ` on stderr for every failure `eco-run` detects, before or after `main` (M33g) | 05, 06 |
| ready file | `--ready-file=<path>` holds `ready\n`, written by `beforeMain` as its last action, and removed again if `eco-run` fails after that | 06 |
| lowering report | `--report-lowering` or `ECO_RUN_REPORT_LOWERING=1`: printed at exit on stderr, title `eco-run lowering stats`, CSV through `ECO_LOWERING_STATS_CSV` | 01, 09, 11, 13 |
| report helpers | `static eco::LoweringStats::Clock::time_point eco::LoweringStats::processEpoch()`; `void eco::LoweringStats::print(llvm::raw_ostream &os, llvm::StringRef title) const`; `void eco::LoweringStats::recordTotal(llvm::StringRef name, Duration total, uint64_t count)` | 01 (reads what they feed), 11, 13 |
| driver library | CMake static library `EcoRunDriver` (`EcoRunDriver.cpp`) | 11, 13 |
| driver API | `runtime/src/jit/EcoRunDriver.h`, namespace `eco::run` (LLVM-free header, below) | 09, 10, 11, 13 |
| link recipe | `runtime/src/jit/EcoRun.cmake`; `cmake/EcoMuslAllocator.cmake` with `eco_link_musl_memfuncs_and_allocator(target)` | 11, 13, 14 |
| tests | `test/eco-run/`, CMake target `run-eco-run-tests`, run by `full` | 06 relies on; 09, 10, 11, 13 extend |
| fixture for a mid-run failure | `test/eco-run/mlir/late_lowering_failure.mlir` | 06's negative control may reuse it |

Later plans change what this plan creates, each in its own steps (M29), and nothing here forbids
it. Known edits: 14 adds its private unwinder to `eco-run`'s link line; 09 and 10 add `--verbose`
lines and cases; 11 puts the cache into `prepareProgram` (`--cache-dir`, `--no-cache` get
meaning), `runTool`, `EcoRun.cmake` and the test script (its `cache-switches` case replaces
`cache-switches-accepted`); 13 replaces the version computation, installs its crash reporter in
`runTool`, renames or adds report rows and adds tooling and cases. The parts that are
`eco-run`-only (command line, version text, heap-configuration check, mode and platform rule,
hooks, ready file, report, failure paths, status mapping) stay in `EcoRunDriver.cpp`, never in
08's shared loader.

## Current state (verified 2026-12-15)

The tree today is before 01, 02, 04, 07 and 08; this plan lands after all five. What those plans
add is taken from their texts and from the contract, not from the tree. The facts below are of
today's tree.

### Process exit, statistics, heap configuration

- A native executable's start order: thread heap (`eco_entry.cpp:147-148`), kernel GC roots
  (`:150`), the stack map (`:152`), `__eco_init_globals` (`:154-155`), effect managers (`:157`),
  `eco_main()` (`:159`). `main` is at `:338` and ends with `eco_terminate_process(args.result)`
  (`:397`).
- With `ECO_GC_STATS` (ON except Release, `CMakeLists.txt:151-153`), `installStatsHandlers`
  registers `atexitPrintStats` with `std::atexit` (`eco_entry.cpp:289-290`). That handler may run
  a major collection when `ECO_GC_EXIT_MAJOR` starts with `1` (`:228-233`) and prints the block
  `=== GC Statistics ===` on stdout and `[gc-stats] normal exit ...` on stderr (`:195-221`). 02
  moves this into `installExitStatistics()` unchanged.
- A guest that calls `System.exitWithCodeTask` ends the process with `std::exit(code)` from the
  program thread (`system-kernel-cpp/src/eco-system/System/System.cpp:284-297`), so `atexit`
  handlers run there. `eco_terminate_process` flushes and calls `std::exit` on POSIX and
  `TerminateProcess` on Windows, which skips `atexit` handlers
  (`runtime/src/allocator/RuntimeExports.cpp:3246-3258`).
- A program has one mutator thread: `Allocator::initThread()` is called only by the program
  starts (`eco_entry.cpp:148`, `runtime/src/embed/eco_embed.cpp:226`,
  `runtime/src/codegen/EcoRunner.cpp:250`, `runtime/src/codegen/ecoc.cpp:424`) and lazily by
  `getRootSetSlow` (`runtime/src/allocator/Allocator.cpp:403-407`). So at exit no other mutator can
  be parked in 08's resolver.
- `Allocator::environmentConfig(const HeapConfig &, uint32_t &)` is static
  (`runtime/src/allocator/Allocator.hpp:161`, body `Allocator.cpp:209`, used by `initialize` at
  `:229`) and throws `std::invalid_argument`, for example "ECO_GC_THREAD must be 0, 1 or 2"
  (`HeapConfigJson.cpp:567`). `HeapConfig` is `AllocatorCommon.hpp:685`.
- `eco_primitive_boxes_permitted` is false in a program (`RuntimeExports.cpp:1583`); `ecoc` sets
  it true for hand-written MLIR (`ecoc.cpp:493`).

### LLVM handlers and inputs

- `install_fatal_error_handler(fatal_error_handler_t, void *)` and
  `install_bad_alloc_error_handler` (`/opt/llvm-mlir/include/llvm/Support/ErrorHandling.h:24`,
  `:43`, `:115`; `ScopedFatalErrorHandler` `:52-59`). Nothing in `runtime/src` installs either,
  and nothing installs an LLVM diagnostic handler (`grep -rn 'install_fatal_error_handler\|
  install_bad_alloc_error_handler\|setDiagnosticHandler' runtime/src`: no hit; the only
  diagnostic handlers are MLIR's, `runtime/src/max/MaxVerify.cpp:97`,
  `runtime/src/codegen/Passes/EcoParallel.h:5`). What LLVM does with an error diagnostic when no
  handler is installed (print it, then `exit(1)` in `LLVMContext::diagnose`) is in LLVM's library
  source, not in this tree: **UNVERIFIED** here; step 4's `late-lowering-failure` case shows it
  on the real engine (N8).
- `MemoryBuffer::getFile(Filename, IsText, RequiresNullTerminator, IsVolatile, Alignment)`
  (`MemoryBuffer.h:92-101`). With `IsVolatile` LLVM reads the file instead of mapping it (its
  `shouldUseMmap`, library source: **UNVERIFIED** here; the `delete-input` cases prove that the
  bytes stay valid after the file is deleted).
- `eco::initializeLLVMNativeTarget()` is idempotent (`runtime/src/codegen/EcoNativeDriver.cpp:440-449`).
  `EcoNativeDriver.cpp` keeps the GC strategy in any binary that links it (`:83-89`) and defines
  the strong `eco_native_lower_and_link` (`:1486`).
- `llvm.inline_asm` prints as `llvm.inline_asm (has_side_effects)? ... $asm_string ,
  $constraints operands : functional-type` and `llvm.load` takes `volatile`
  (`/opt/llvm-mlir/include/mlir/Dialect/LLVMIR/LLVMOps.td:2590-2599`, `:426`). The eco pipeline
  converts `scf` to `cf` and both to `llvm` in `EcoTailConversions` (`EcoPipeline.cpp:183-185`);
  an `scf.if` with results is not lowered (`test/codegen/aggregate_boundary_unboxed_ok.mlir:5-7`),
  so the new fixture uses a result-less `scf.if`.

### `LoweringStats`

- Recordings go to per-thread shards; `record` may run on several threads at once but not while
  `print` runs (`runtime/src/codegen/LoweringStats.h:17-21`, `:76-79`, `:122-124`).
- `kProcessEpoch` is in an anonymous namespace (`LoweringStats.cpp:28-31`).
- `print` writes the fixed title `=== eco-boot-native lowering stats ===` (`LoweringStats.cpp:254`)
  and, with `ECO_LOWERING_STATS_CSV`, a CSV `section,name,seconds,calls` (`:212`), one row per
  name.
- There is no way to add a count without adding one recording per count.

### Build

- `EcoNativeDriverStatic` (`runtime/src/codegen/CMakeLists.txt:797`, block ends `:843`);
  `EcoRuntimeStatic` (`:620`) links `eco::llvm_libunwind` PUBLIC (`:678`), which provides
  `__register_frame`; `eco-boot-native` (`:1556`, `add_llvm_executable`); the MLIR half ends with
  `endif() # NOT ECO_GLIBC_OUTPUT_RUNTIME — eco-boot-native CLI` (`:1631`);
  `eco_drop_no_exceptions_define` is defined at `:111`.
- `eco` on static musl gets jemalloc (or mimalloc) and LLVM libc's memory functions from the block
  `compiler/CMakeLists.txt:894-918` inside `eco_apply_unified_link` (`:875`); glibc-static flags
  at `:1045-1048`. `eco_jemalloc` (`CMakeLists.txt:370`), `ECO_MUSL_ECO_ALLOCATOR`
  (`:564-573`), `eco-memfuncs-obj` (`:599`) are top-level.
- `version.txt` holds `0.2.0`; `ECO_VERSION_OVERRIDE` is honoured in `compiler/CMakeLists.txt:93`.
- A relink of `ecoc` (lld, `--gc-sections`) took 1.19 s wall and 0.98 GB peak RSS on 2026-12-14
  (`/usr/bin/time -v` output kept in `.../jit-series/03/fix2/time.txt`).
- There is no `runtime/src/jit/CMakeLists.txt`; `runtime/src/jit/` holds `EcoJIT.{h,cpp}` only.
- `ElmKernel_Http` runs `curl_global_init` in a static constructor
  (`elm-kernel-cpp/src/http/HttpExports.cpp:1017-1021`); the table pulls it into every JIT host.

### Test tools

- `test/scripts/check-driver-cli.sh` is the shell-test model; its target `run-driver-cli-tests`
  (`CMakeLists.txt:1777-1789`) is run by `full` (`:1862`). `NODE_EXECUTABLE` is used the same way
  at `:1770`. The Stage 1 compiler target is `guida` (`compiler/CMakeLists.txt:217`).
- `test/embed/run-node-addon-tests.sh` compiles Elm with Stage 1 under a big Node stack
  (`:43-48`) with `GUIDA_JS_PATH` exported (`:29-30`).
- The E2E mode flags are ` --optimize --debug` (`test/ElmE2ETestBase.hpp:537-539`).
- `test/eco-system/src/HttpServerTestHelp.elm:32` reads `ECO_TEST_PORT`;
  `test/eco-system/src/ArgsTest.elm` has `-- CHECK:` lines and `-- EXIT: 0`.
- The fixture `.../jit-series/03/fix2/init_globals_gc.mlir` (text in "Tests"): its native
  executables built from it by `eco-boot-native` on 2026-12-14 (`igg.exe` at -O2, `igg0.exe` at
  -O0, map installed first) exit 0 when run today. Under `ecoc -emit=jit` (map installed after
  `__eco_init_globals`) it returned 91 on 2026-12-14; 02's migration to `runProgram` removes that
  order before this plan lands.

## Design

### Process flow

```
main (eco_run_main.cpp) -> eco::run::runTool(argc, argv)
  eco::initProgramProcess()
  parseCommandLine                       usage error -> "eco-run: ...", 125
  --help / --version                     print to stdout, 0
  heap configuration check               throws -> 125
  install LLVM fatal-error and bad-alloc handlers (for the whole run)
  prepareProgram                         (main thread)
    read the file into memory once (M5) ; --delete-input: delete it now
    eco::jit::loadProgram(buffer, LoadOptions{level, threads, eager, stats, lateFailure})
      08: parse + verify, pipeline, unit plan, stub object, data unit,
          units of __eco_init_globals and eco_main (every unit when eager)
    any error -> "eco-run: ...", 125
  eco_set_guest_argv(program-name + guest args)
  eco::installExitStatistics(); std::atexit(atExit)
  eco::runProgram(hooks)                 64 MiB thread:
    installStackMap: the engine's ready check (sections were added per unit)
    __eco_init_globals (lazy units may be lowered here), effect managers
    beforeMain: echoSessionErrors, report rows, ready file
    callMain: eco_main()                 lazy units lowered on first call (08)
      a unit fails -> lateFailure: withdraw ready file, "eco-run: ...", _Exit(125)
  finishRun: engine.finishForExit(); report at exit (once; also from atExit)
  status != Ran -> "eco-run: <reason>", 125; else exitCode (Windows: eco_terminate_process)
  engine, module, buffer and stats are never destroyed
```

### Command line (contract 3.8)

A hand parser, not `llvm::cl` (LLVM's global options would be accepted as `eco-run` options and
listed in `--help`; guest arguments must pass untouched).

Rules:

1. Arguments are read left to right. The first `--` ends option parsing; every later argument is
   a guest argument, verbatim (including later `--` and anything starting with `-`).
2. Before `--`: an argument that starts with `-` is an option; anything else is the MLIR path.
   Exactly one path. A second is an error ("unexpected argument 'x'; guest arguments go after
   --"). The path `-` is refused (stdin belongs to the guest).
3. Options with a value are accepted only as `--name=value`; `--name` alone is an error ("option
   --name needs a value: --name=<...>").
4. A repeated option: the last occurrence wins. `--cache-dir=<d>` and `--no-cache` override each
   other the same way.
5. `--help`/`-h` and `--version` act when reached: print to stdout, exit 0.
6. Any error: `eco-run: <message>` and `eco-run: try 'eco-run --help'` on stderr, exit 125.
7. There is no `--split`, `--parallel-opt`, `--tier` or `--lazy`: they are unknown options.

| option | value | field | effect |
|---|---|---|---|
| `-O0`..`-O3` | digit | `optLevel` (2) | level of every unit (IR optimiser and code generation, 08) |
| `--jit-threads=<n>` | decimal, 0..256 | `jitThreads` (0) | compile threads; 0 automatic (08's rule); the effective count is printed under `--verbose` |
| `--eager` | | `eager` | lower and link every unit before `main` (control mode, M33a) |
| `--program-name=<s>` | non-empty | `programName` | guest `argv[0]`; default: the input path's stem |
| `--cache-dir=<dir>` | non-empty | `cacheDir`, clears `noCache` | none until 11 (M9) |
| `--no-cache` | | `noCache`, clears `cacheDir` | none until 11 (M9) |
| `--delete-input` | | `deleteInput` | delete the input right after it is read (M5) |
| `--ready-file=<p>` | non-empty | `readyFile` | `ready\n` written last thing before `main`; removed on a later failure of `eco-run` |
| `--report-lowering` | | `reportLowering` | the report at exit; also when `ECO_RUN_REPORT_LOWERING` is exactly `1` |
| `--verbose` | | `verbose` | progress lines `eco-run: ...` on stderr |
| `--version` | | | `eco-run <version>` and `LLVM <LLVM_VERSION_STRING>`, exit 0 |
| `--help`, `-h` | | | usage text, exit 0 |

Environment read by `parseCommandLine`: `ECO_RUN_REPORT_LOWERING` (exactly `1`: as
`--report-lowering`) and `ECO_JIT_EAGER` (exactly `1`: as `--eager`; the name is 08's, contract
3.8). Decimal values are parsed with `std::from_chars` over the whole value (no sign, no spaces,
no trailing characters). The 256 bound only catches typing errors; 08 may clamp further. The
rules match the argv 06 builds (`<eco-run> -O<0|2> --program-name=<P> --ready-file=<R>
[forwarded flags] <mlir>`) and the one 05 will build (requirement on 05 below). Without
`--verbose` or a report, `eco-run` writes nothing of its own on stdout or stderr on success.

### Lazy and eager modes (M33a, M33c)

| situation | mode | `--verbose` line |
|---|---|---|
| Linux x86-64 (glibc or static musl), no `--eager`, `ECO_JIT_EAGER` not `1` | lazy | `eco-run: lazy: on` |
| Linux x86-64 with `--eager` | eager | `eco-run: lazy: off (--eager)` |
| Linux x86-64 with `ECO_JIT_EAGER=1` and no `--eager` | eager | `eco-run: lazy: off (ECO_JIT_EAGER=1)` |
| any other platform (macOS arm64, Windows, Linux on another CPU) | eager, whatever the options | `eco-run: lazy: off (platform)` |

The platform rule is a compile-time function of `EcoRunDriver.cpp`, `lazyVerifiedHere()`, true
only for `__linux__` with `__x86_64__`. On macOS arm64 08 writes the resolver, but `eco-run` stays
eager until 08's "needs a Mac" step passes; that step adds `|| (defined(__APPLE__) &&
defined(__aarch64__))` to this one function (the only edit it makes here). On Windows no Win64
resolver exists in this series (M33c). The platform reason wins over the others in the message.

### Exit status (M33g, SYS_009)

| situation | status | stderr |
|---|---|---|
| guest ran and returned | `ProgramResult::exitCode` | guest's own |
| guest called `exit(n)` | `n` | guest's own (the report, if asked, at exit) |
| guest crashed, or a crash in `eco-run` at any time | killed by that signal (M24) | as the signal's default (13 adds a report) |
| LLVM assertion failure during lowering, before or after `main` | `SIGABRT` | LLVM's assertion text |
| bad arguments | 125 | `eco-run: ...` |
| invalid heap configuration | 125 | `eco-run: invalid heap configuration: <what()>` |
| unreadable file | 125 | `eco-run: cannot read <path>: <message>` |
| `LoweringStage::Parse` | 125 | MLIR diagnostics, then `eco-run: cannot load <path>` |
| `LoweringStage::Pipeline` | 125 | pass diagnostics, then `eco-run: lowering failed` |
| `LoweringStage::Symbols` (04's pre-check over every external declaration) | 125 | `eco-run: Failed to register runtime symbols: <04's text naming every missing symbol>` |
| `LoweringStage::Backend` or `Link` before `main` (up-front units, the stub object, the data unit, every unit under `--eager`, a full code slab) | 125 | `eco-run: <08's text>` (names the unit's function, or `ECO_RUN_CODE_SLAB_MB`) |
| LLVM `report_fatal_error` or bad-alloc report, not while a unit is lowered | 125 | `eco-run: LLVM error: <reason>` |
| `ProgramStatus::StackMapFailed` (the engine is not ready) | 125 | `eco-run: invalid stack map` |
| `ProgramStatus::BeforeMainFailed` | 125 | `eco-run: cannot write <ready file>: <strerror>` |
| `ProgramStatus::BadHooks`, `MainFailed` | 125 | `eco-run: internal error: <status name>` |
| **a unit requested after `prepareProgram` returned fails to lower or link** (from `__eco_init_globals`, effect-manager registration or the guest's code), a full code slab included (`lateFailure`, N3) | 125 | `eco-run: cannot lower or link <function>: <error>` |
| **LLVM fatal error or bad-alloc report while a unit is lowered** (before or after `main`) | 125 | `eco-run: cannot lower or link <function>: LLVM error: <reason>` |

Every `eco-run: ` failure is one line: newlines inside an error text become `; `.

**The ready file.** `beforeMain` writes `ready\n` as its last action and records that it did. A
failure after that (the last two rows) first removes the file (`std::remove`); if that fails it
overwrites it with `failed\n`. So "status 125 and no file holding exactly `ready\n`" always means
a failure `eco-run` detected, and "125 with `ready\n`" always means the guest exited 125. This is
how the ready file tells the two apart (M33g); 06 reads it that way.

**How the mid-run failures end the process.** `lateFailure` runs on the compile thread while the
mutator is parked in the resolver (M33d, M33e). It withdraws the ready file, writes its line with
one `llvm::errs()` call (fd 2, unbuffered, so one `write`), and calls `std::_Exit(125)`. No
`atexit` handler runs: no GC statistics (the GC-statistics handler may collect, which must not
happen while the mutator is in the resolver, M33e), no lowering report, no static destructor
while compile threads are alive. Guest output is not lost: `initProgramProcess` makes stdout and
stderr unbuffered.

**LLVM's handlers.** `runTool` installs `fatalLlvmError` with `llvm::install_fatal_error_handler`
and `llvm::install_bad_alloc_error_handler` before `prepareProgram`, and never removes them:
units are lowered until the process ends. The handler asks 08's
`eco::jit::currentLoweringFunction()` (N7); with a name it takes the `lateFailure` path (with the
text `LLVM error: <reason>`), otherwise it withdraws the ready file (a no-op before `main`),
prints `eco-run: LLVM error: <reason>` and calls `std::_Exit(125)`. Before `installExitStatistics()`
no statistics would have been printed anyway; after it, `_Exit` skips them (documented in SYS_009).

### The MLIR input and its lifetime (M5, contract 3.1)

`llvm::MemoryBuffer::getFile(path, /*IsText=*/false, /*RequiresNullTerminator=*/true,
/*IsVolatile=*/true)` reads the file into private memory. With `--delete-input` the file is
removed with `std::filesystem::remove(path, ec)` right after a successful read, before
`loadProgram`; a failure prints `eco-run: warning: cannot delete <path>: <message>` and is not an
error. The buffer is moved into `loadProgram`, and the returned `LinkedProgram` owns it, the
MLIRContext and the LLVM-dialect module for the whole run (N2): units are lowered from that module
until exit, and bytecode resources may point into the buffer. Nothing of it is ever freed:
`PreparedProgram` is released, not destroyed, before `runTool` returns. Sub-plan 11 hashes the
same bytes.

### Starting the guest (02's hooks)

| hook | `eco-run` |
|---|---|
| `registerKernelGcRoots` | `&Eco_Kernel_register_all_gc_roots` (`eco-kernel-cpp/src/eco-kernel/MVarExports.cpp:82`) |
| `installStackMap` | returns `linked->engine->stackMapsComplete()` (N4); false sets the error `invalid stack map` |
| `initGlobals` | `linked->initGlobals` (null when the module defines none) |
| `registerEffectManagers` | `&eco_register_all_effect_managers` (`elm-kernel-cpp/src/KernelExports.h:998`) |
| `beforeMain` | `echoSessionErrors("eco-run: ")` (04 H2); snapshot of `lazyTotals()`; the report rows `Runtime start` and `eco-run: process start to guest main`; the `--verbose` line `eco-run: guest main after <ms> ms`; the ready file |
| `callMain` | marks "main entered", then `*mainValue = entry()` |
| `afterMain` | not set |
| `newThread`, `honourExitMajorGc` | defaults (true) |

`beforeMain` runs on the program thread with no Elm code running and no unit requested, so no
`lateFailure` can overlap the ready-file write.

### The lowering report at exit (M12 re-based; 01 owns the contract)

With a report, `runTool` creates one `eco::LoweringStats` and passes it to 08 (`LoadOptions::stats`).
08 records, from the main thread and its compile threads, the reserved phases `MLIR parse +
verify`, `MLIR lowering pipeline`, `JIT link + load` (all linking, relocation, symbol resolution,
eh-frame and stack-map registration, of the stub object, the data unit and every unit, whenever
they are linked) and its backend phases (any other top-level name), over the whole run. `eco-run`
itself records:

| phase (top level) | recorded | seconds | calls |
|---|---|---|---|
| `MLIR parse + verify` | `prepareProgram` (reading the file; 08 adds its parse) | read time | 1 (08 adds its own) |
| `Runtime start` | `beforeMain` | from `preparedAt` to `beforeMain`, minus the lazy pauses before `main` | 1 |
| `eco-run: process start to guest main` | `beforeMain` | from `LoweringStats::processEpoch()` | 1 |
| `eco-run: process start to exit report` | at exit | from `processEpoch()` | 1 |
| `eco-run: functions` | at exit | 0 | functions in the program index |
| `eco-run: units` | at exit | 0 | units in the plan |
| `eco-run: units lowered before main` | at exit | `unitTime` at `beforeMain` | `unitsLowered` at `beforeMain` |
| `eco-run: functions lowered before main` | at exit | 0 | `functionsLowered` at `beforeMain` |
| `eco-run: units lowered after main` | at exit | `unitTime` growth after `beforeMain` | `unitsLowered` growth |
| `eco-run: functions lowered after main` | at exit | 0 | `functionsLowered` growth |
| `eco-run: lazy pauses` | at exit | `pauseTotal` | `pauses` |
| `eco-run: longest lazy pause` | at exit | `pauseMax` | 1, or 0 without a pause |

The report is printed with `stats.print(llvm::errs(), "eco-run lowering stats")` (so
`ECO_LOWERING_STATS_CSV` writes the CSV) by `finishRun`, exactly once, only when the guest's
`main` was entered: after `runProgram` returns, or from the `atexit` handler `atExit` when the
guest calls `exit` (registered right after `installExitStatistics()`, so it runs before the
GC-statistics handler). `finishRun` first calls `finishForExit()` (N5), always, report or not:
this makes the print legal and keeps compile threads idle while static destructors run. No report
is printed for a failure before `main` (as before) or for a 125 after it (`_Exit`).

`unitTime` sums per-unit wall time over threads that may overlap: it is work, not elapsed time.
The `eco-run: ` rows are proposals to 01: they must be reserved names in 01's strict harness
(three contain words of its `CONTRACT_SUSPECT` set, `start`), excluded from its `llvm_backend_s`
sum, and mapped to its lazy metrics (number and share of functions and units lowered, pause
count, total and maximum). "Contract changes" lists this.

### Bound B-03 for a lazy engine (proposed here; 01 evaluates it)

M14's bound (to `main` within 1.5x of a one-module AOT lowering) measured an eager engine. For a
lazy engine the question is whether laziness pays where it should and costs nothing where it
cannot. Inputs: one 01 start-up session, cache off, both modes (dev -O0, optimized -O2), engines
`aot` (`eco-boot-native` defaults), `eco-run` (lazy) and `eco-run --eager` (01 names the
engines), programs Hello, Bench (short probe) and, with a bootstrap, the compiler's short probe.

**B-03 PASS** if, for every program and mode with all three rows `ok`:

1. lazy `to_main_s` <= 1.05 x eager `to_main_s` + 0.02 s, and lazy `first_output_s` <= 1.05 x
   eager `first_output_s` + 0.02 s (lazy never loses a start beyond noise);
2. where eager `to_main_s` >= 1.0 s: lazy `first_output_s` <= 0.6 x eager `first_output_s`
   (lazy wins clearly where there is work to skip);
3. lazy `first_output_s` <= `aot`'s `backend_wall_s` + `aot`'s `first_output_s` (from the MLIR
   file, `eco-run` reaches first output no later than building and starting the native
   executable).

`not evaluated` without a lazy or an eager row. Why these numbers: item 1's 5 % plus 20 ms covers
the stub object and the noise on a program as small as Hello, where both modes do the same work.
Item 2: lazy and eager share the parse and the pipeline (the compiler: 0.85 + 3.0 s, M32), and lazy
skips the backend for the code a short probe never calls; 0.6 leaves room for the up-front share
of a large program. Item 3 replaces M14's "about what a one-module AOT lowering costs" with the
user-visible comparison.

The long-run side of the rule ("lose at most a bounded amount on long runs", contract row 01) is
a property of 08's engine, not of the host. Proposed to 01 as a rule of its own: on the long
probe (the compiler doing real work), lazy `exit_s` <= 1.25 x eager `exit_s`. If it fails, the
remedy is speculative lowering, which 12 measures (M33k), not a change here.

### Process settings

- `initProgramProcess()` first in `main`: unbuffered stdio, SIGPIPE ignored, main thread recorded.
  `eco-run`'s own messages use `llvm::errs()` (fd 2, unbuffered); `--help`/`--version` use
  `llvm::outs()`.
- No `llvm::InitLLVM`, no LLVM signal handler, and in this plan no crash reporter (13 adds it in
  `runTool` right after `initProgramProcess()`, M24).
- `installExitStatistics()` just before `runProgram`, so no failure up front prints statistics.
- `eco_primitive_boxes_permitted` is never written; neither `EcoRunDriver` nor fixtures box a
  primitive (REP_BOX_002).
- `eco::initializeLLVMNativeTarget()` once, in `prepareProgram`.
- The engine, the module, the buffer and the `LoweringStats` are never destroyed; JIT code stays
  valid through `exit`, `atexit` handlers and static destructors (M4, M33f).
- `eco-run` has one global, `HostState`, allocated with `new` on first use and never freed, so a
  compile thread or an `atexit` handler can use it during exit.

### Malloc (M17, confirmed by the user, M31 U5)

`eco-run` links what `eco` links in each build flavour: glibc malloc on glibc builds, jemalloc on
static musl (or mimalloc if the top-level `ECO_MUSL_ECO_ALLOCATOR` is set to `mimalloc`), with
LLVM libc's memory functions on static musl, from one function factored out of
`eco_apply_unified_link`, so the two binaries cannot drift apart. macOS: the system malloc, as
`eco`. This differs from `eco-boot-native` (jemalloc on glibc) and from a native user executable
(mimalloc on static musl); it is a declared difference (index 3.7, 13's bundle text). It matters
more now: the LLVM-dialect module stays in memory for the whole run (contract 3.7), and 08 and 01
measure the peak.

### Platforms

| platform | built | mode | verified here |
|---|---|---|---|
| Linux x86-64 glibc (`build`, `dev` presets) | yes | lazy | yes (steps 3-5) |
| Linux x86-64 static musl (`release`, Docker) | yes | lazy | by the user, step 7 |
| macOS arm64 | yes (no `-fuse-ld` or `-z notext`: those are for native executables' stack maps) | eager (platform) until 08's Mac step | no Mac here: **UNVERIFIED** |
| Windows | yes, `eco-run.exe`; ends with `eco_terminate_process(status)`; `run-eco-run-tests` not defined (POSIX `sh`) | eager (platform) | no (M31 U2: enabled, unverified; known defect above) |

### The driver API (`runtime/src/jit/EcoRunDriver.h`, new)

No LLVM or MLIR header and no LLVM type.

```cpp
//===- EcoRunDriver.h - The eco-run host: command line, preparation, start ===//
//
// eco-run runs a whole-program eco MLIR file in memory on the lazy JIT engine
// (plans/eco-run-jit-03-host-binary.md; the engine is plans/eco-run-jit-08-lazy-engine.md).
// This header has no LLVM types, so that eco-run's main and tests need no LLVM headers.
//
//===----------------------------------------------------------------------===//
#ifndef ECO_RUN_DRIVER_H
#define ECO_RUN_DRIVER_H

#include <chrono>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace eco {
class LoweringStats;
namespace jit {
struct LinkedProgram;
} // namespace jit
} // namespace eco

namespace eco::run {

// The exit status of every failure eco-run detects itself, before or after the guest's main.
inline constexpr int kHostFailureStatus = 125;

// The largest --jit-threads value the command line accepts.
inline constexpr unsigned kMaxJitThreads = 256;

// What one eco-run invocation asks for. Defaults are the command line's defaults.
struct Options {
    std::string inputPath;
    unsigned optLevel = 2;
    unsigned jitThreads = 0;            // 0: automatic (sub-plan 08's rule)
    bool eager = false;                 // --eager
    bool eagerFromEnvironment = false;  // ECO_JIT_EAGER=1
    std::string programName;            // filled in by parseCommandLine when not given
    std::string cacheDir;               // accepted, no effect before sub-plan 11
    bool noCache = false;               // accepted, no effect before sub-plan 11
    bool deleteInput = false;
    std::string readyFile;              // empty: none
    bool reportLowering = false;
    bool verbose = false;
    std::vector<std::string> guestArgs;
};

enum class Command { Run, Help, Version };

// Parses argv[1..argc) by the rules of plans/eco-run-jit-03-host-binary.md, "Command line".
// Returns false and sets `error` (no prefix) on a usage error. Reads ECO_RUN_REPORT_LOWERING and
// ECO_JIT_EAGER.
bool parseCommandLine(int argc, const char *const *argv, Options &options, Command &command,
                      std::string &error);

std::string usageText();
std::string versionText();

// Why a run lowers every unit before main (master ruling M33c for Platform).
enum class EagerReason { None, Flag, Environment, Platform };

// Whether lazy lowering is verified for the platform this binary was built for.
bool lazyVerifiedHere();

// The reason the run is eager, or None for a lazy run. Platform wins over the others.
EagerReason eagerReason(const Options &options);

// A program prepared on the lazy engine (contract 3.1): parsed, lowered through the MLIR
// pipeline, its stub object, data unit and start units linked. Owns the engine, the MLIR module
// and the input bytes for the whole run. Never destroyed while the process runs.
struct PreparedProgram {
    PreparedProgram();
    ~PreparedProgram();
    std::unique_ptr<jit::LinkedProgram> linked;
    int64_t (*entry)() = nullptr;       // eco_main, through its stub
    void (*initGlobals)() = nullptr;    // __eco_init_globals through its stub, or null
    bool lazy = false;                  // false in eager mode
    unsigned compileThreads = 0;        // the engine's effective count
    std::chrono::steady_clock::time_point preparedAt{};   // when loadProgram returned
};

// Reads options.inputPath (deleting it after the read when options.deleteInput) and prepares it
// with sub-plan 08's loader. On failure prints the reason, prefixed "eco-run: ", to stderr and
// returns null. `stats` may be null; it must outlive the process's compile threads.
std::unique_ptr<PreparedProgram> prepareProgram(const Options &options, LoweringStats *stats);

// Sets the guest argv, installs the exit statistics and the exit report, and runs `program`
// through eco::runProgram. Returns the guest's exit code, or kHostFailureStatus for any status
// other than Ran. Does not return when the guest calls exit or a unit fails to lower.
int runPreparedProgram(PreparedProgram &program, const Options &options, LoweringStats *stats);

// The whole tool; the process exit status. Never destroys the prepared program.
int runTool(int argc, char **argv);

} // namespace eco::run

#endif // ECO_RUN_DRIVER_H
```

### CMake

- `runtime/src/jit/EcoRun.cmake` (new), included at the end of the MLIR half of
  `runtime/src/codegen/CMakeLists.txt` (before the `endif()` at `:1631`), after 08's
  `EcoProgramLoader`, so it shares that directory's LLVM/MLIR setup.
- `EcoRunDriver` (static): `EcoRunDriver.cpp`; `PUBLIC EcoProgramLoader EcoJitSymbols`.
- `eco-run`: plain `add_executable` (no `--gc-sections`, as `eco`), `PRIVATE EcoRunDriver
  EcoRuntimeStatic`, no whole-archive, no `ENABLE_EXPORTS`, no `EcoEntryStatic`/`EcoEmbedStatic`
  (their `eco_native_stub.cpp` weak stand-ins must not meet `EcoKernel_NativeDriver`'s reference,
  04 H1). `eco_native_lower_and_link` comes strong from `EcoNativeDriver.cpp.o`, which `eco-run`
  pulls through `initializeLLVMNativeTarget`. System libraries come transitively from the kernel
  and runtime targets (curl, OpenSSL, Threads, `eco::llvm_libunwind`).
- `ECO_STATIC AND NOT ECO_STATIC_MUSL`: `-static-libstdc++ -static-libgcc
  -Wl,--allow-multiple-definition` (as `compiler/CMakeLists.txt:1045-1048`).
- `eco_link_musl_memfuncs_and_allocator(eco-run)`.
- In ALL: its link is of `ecoc`'s size (1.2 s, under 1 GB, Current state); `full` builds ALL
  after `clean` anyway; no link pool is needed for one more such link.

### Alternatives considered

| alternative | why not |
|---|---|
| Print the report before `main` only (M12 as first written) | under a lazy engine most lowering happens after `main`; the report would miss it. The phases before `main` are still recorded at `beforeMain` and printed at exit |
| Let 08's engine print the mid-run failure and exit by itself | the ready file and its withdrawal are `eco-run`'s; `EcoRunner` and `ecoc` need other behaviour; so 08 calls a host callback (`lateFailure`) |
| End a mid-run failure with `exit(125)` | runs `atexit` handlers: the GC-statistics handler may collect while the mutator is in the resolver (M33e), and static destructors would run under live compile threads |
| Keep `--split` and `--parallel-opt` as accepted no-ops | nothing has shipped with them; 05 lands after this plan and passes the new options |
| Ask 08 for the platform rule | M33c is a rule about `eco-run`; one compile-time function here is enough, and 08's Mac step edits it |
| `llvm::cl` for the command line | LLVM's global options would leak into `eco-run`'s and guest arguments must pass untouched |

## Implementation steps

Every step leaves the tree building. Checks run each test command once, tee to a file under
`/tmp/`, and never run two test binaries of the `build` tree at once. "Build" means
`cmake --build build --target <targets> 2>&1 | tee /tmp/eco-run-03-step<N>-build.txt`.
Prerequisites: 01, 02, 04, 07 and 08 are implemented.

### Step 1. `LoweringStats`: process epoch, titled print, totals

Files: `runtime/src/codegen/LoweringStats.h`, `LoweringStats.cpp`. Skip any of the three that 08
already added (check with `grep -n 'processEpoch\|recordTotal\|StringRef title'
runtime/src/codegen/LoweringStats.h`).

1. `LoweringStats.h`, public, after `record`:

   ```cpp
   // Adds `total` to the phase named `name` and counts `count` more recordings of it at once
   // (zero is allowed: the phase then exists with what it had). The same thread rules apply as
   // for `record`. Used for totals that are counts rather than timed spans.
   void recordTotal(llvm::StringRef name, Duration total, uint64_t count);

   // The instant timeline seconds are measured from: the static initialisation of this
   // component, which is close to the start of the process.
   static Clock::time_point processEpoch();
   ```

   and after `print(os)`:

   ```cpp
   // As print(os), with `title` in the heading line `=== <title> ===`.
   void print(llvm::raw_ostream &os, llvm::StringRef title) const;
   ```

2. `LoweringStats.cpp`:

   ```cpp
   void LoweringStats::recordTotal(llvm::StringRef name, Duration total, uint64_t count) {
       auto &e = localShard().phases[name];
       e.total += total;
       e.count += count;
   }

   LoweringStats::Clock::time_point LoweringStats::processEpoch() { return kProcessEpoch; }
   ```

   The body of `print(os)` (`:231-262`) moves to `print(os, title)` with
   `os << "\n=== " << title << " ===\n";` in place of `:254`, and `print(os)` becomes
   `print(os, "eco-boot-native lowering stats");`.

Check: build `eco-boot-native ecoc`. `build/runtime/src/codegen/eco-boot-native
test/codegen/order_from_sign.mlir -o /tmp/eco-run-03-step1.exe 2>&1 | grep -c '=== eco-boot-native
lowering stats ==='` prints 1 (`--lowering-stats` is on by default in `eco-boot-native`).

### Step 2. The driver and `main`

Files (new): `runtime/src/jit/EcoRunDriver.h` (as in Design), `runtime/src/jit/EcoRunDriver.cpp`,
`runtime/src/jit/eco_run_main.cpp`.

`eco_run_main.cpp`:

```cpp
// The eco-run executable: runs a whole-program eco MLIR file in memory on the lazy JIT engine
// (plans/eco-run-jit-03-host-binary.md). The work is in EcoRunDriver.
#include "EcoRunDriver.h"

int main(int argc, char **argv) { return eco::run::runTool(argc, argv); }
```

`EcoRunDriver.cpp`, in order:

```cpp
//===- EcoRunDriver.cpp - The eco-run host ----------------------------------===//
//
// eco-run prepares a whole-program eco MLIR file on sub-plan 08's lazy engine and runs it
// (plans/eco-run-jit-03-host-binary.md). This file holds only what eco-run has and the shared
// loader must not: the command line, the version text, the heap configuration check, the mode
// and platform rule, the program hooks, the ready file, the lowering report at exit and the
// mapping of every failure to status 125 (SYS_009).
//
//===----------------------------------------------------------------------===//
#include "EcoRunDriver.h"

#include "EcoNativeDriver.h"     // eco::initializeLLVMNativeTarget
#include "EcoObjectLowering.h"   // eco::LoweringError, eco::LoweringStage (sub-plan 08)
#include "EcoProgramLoader.h"    // eco::jit::loadProgram, LoadOptions, LinkedProgram,
                                 // LazyTotals, currentLoweringFunction (sub-plan 08)
#include "LoweringStats.h"
#include "allocator/Allocator.hpp"
#include "allocator/RuntimeExports.h"
#include "platform/ProgramStart.hpp"

#include "llvm/Config/llvm-config.h"
#include "llvm/Support/Error.h"
#include "llvm/Support/ErrorHandling.h"
#include "llvm/Support/MemoryBuffer.h"
#include "llvm/Support/raw_ostream.h"

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <charconv>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <optional>
#include <string_view>
#include <system_error>

extern "C" {
void eco_register_all_effect_managers();   // elm-kernel-cpp/src/KernelExports.h:998
void Eco_Kernel_register_all_gc_roots();   // eco-kernel-cpp/src/eco-kernel/MVarExports.cpp:82
}

namespace eco::run {
namespace {
using Clock = LoweringStats::Clock;

long long millis(Clock::duration d) {
    return std::chrono::duration_cast<std::chrono::milliseconds>(d).count();
}

// What the hooks, the exit report and the failure paths share. eco-run runs one program per
// process. Allocated once and never freed, so that a compile thread or an atexit handler can
// use it while the process exits.
struct HostState {
    PreparedProgram *program = nullptr;
    LoweringStats *stats = nullptr;          // null without a report
    std::string readyFile;                   // empty without --ready-file
    bool verbose = false;
    std::atomic<bool> readyWritten{false};   // beforeMain wrote the ready file
    std::atomic<bool> mainEntered{false};    // callMain called the guest's main
    std::atomic<bool> finished{false};       // finishRun ran
    jit::LazyTotals atMain{};                // the engine's totals when main was reached
    std::string error;                       // reason for a failed hook
};

HostState &host() {
    static HostState *state = new HostState;
    return *state;
}

// `text` on one line: newlines become "; ", trailing ones are dropped.
std::string oneLine(llvm::StringRef text) {
    std::string out;
    for (char c : text.rtrim("\r\n")) {
        if (c == '\n') out += "; ";
        else if (c != '\r') out += c;
    }
    return out;
}

// Removes the ready file if beforeMain wrote it, so that a 125 after the guest started looks
// like every other failure eco-run detects: status 125 and no "ready\n" file (M33g). If the
// file cannot be removed, it is overwritten with "failed\n".
void withdrawReadyFile() {
    HostState &h = host();
    if (!h.readyWritten.exchange(false))
        return;
    if (std::remove(h.readyFile.c_str()) == 0)
        return;
    if (std::FILE *f = std::fopen(h.readyFile.c_str(), "wb")) {
        std::fputs("failed\n", f);
        std::fclose(f);
    }
}

// A unit failed to lower or link after prepareProgram returned, or LLVM reported a fatal error
// while one was being lowered (M33g). Runs on the compile thread while the mutator is parked;
// ends the process with 125 without running atexit handlers (Design, Exit status).
[[noreturn]] void failUnit(llvm::StringRef function, llvm::StringRef error) {
    withdrawReadyFile();
    llvm::errs() << ("eco-run: cannot lower or link " + function.str() + ": " + oneLine(error) +
                     "\n");
    std::_Exit(kHostFailureStatus);
}

// LLVM's fatal-error and bad-alloc handler for the whole run.
void fatalLlvmError(void *, const char *reason, bool) {
    const llvm::StringRef function = jit::currentLoweringFunction();
    if (!function.empty())
        failUnit(function, std::string("LLVM error: ") + reason);
    withdrawReadyFile();
    llvm::errs() << ("eco-run: LLVM error: " + oneLine(reason) + "\n");
    std::_Exit(kHostFailureStatus);
}

// Parses a whole decimal string in [0, max]; false otherwise.
bool parseUnsigned(std::string_view s, unsigned max, unsigned &out) {
    if (s.empty())
        return false;
    unsigned v = 0;
    auto [p, ec] = std::from_chars(s.data(), s.data() + s.size(), v);
    if (ec != std::errc() || p != s.data() + s.size() || v > max)
        return false;
    out = v;
    return true;
}

bool installStackMap(void *) {
    HostState &h = host();
    // Every unit linked so far added its stack-map section before prepareProgram returned
    // (M33f); later units add theirs before any of their code can run. Nothing to install.
    if (h.program->linked->engine->stackMapsComplete())
        return true;
    h.error = "invalid stack map";
    return false;
}

bool beforeMain(void *) {
    HostState &h = host();
    PreparedProgram &p = *h.program;
    p.linked->engine->echoSessionErrors("eco-run: ");   // 04 H2
    const Clock::time_point now = Clock::now();
    h.atMain = p.linked->lazyTotals();
    if (h.stats) {
        const Clock::duration start = now - p.preparedAt - h.atMain.pauseTotal;
        h.stats->record("Runtime start", std::max(start, Clock::duration::zero()));
        h.stats->record("eco-run: process start to guest main", now - LoweringStats::processEpoch());
    }
    if (h.verbose)
        llvm::errs() << "eco-run: guest main after " << millis(now - LoweringStats::processEpoch())
                     << " ms\n";
    if (!h.readyFile.empty()) {
        std::FILE *f = std::fopen(h.readyFile.c_str(), "wb");
        int err = f ? 0 : errno;
        if (f && std::fputs("ready\n", f) < 0 && !err) err = errno ? errno : EIO;
        if (f && std::fclose(f) != 0 && !err) err = errno ? errno : EIO;
        if (!f || err) {
            h.error = "cannot write " + h.readyFile + ": " + std::strerror(err ? err : EIO);
            return false;
        }
        h.readyWritten.store(true);
    }
    return true;
}

bool callMain(void *, int64_t *mainValue) {
    HostState &h = host();
    h.mainEntered.store(true);
    *mainValue = h.program->entry();
    return true;
}

// Every exit path after runProgram started: quiets the engine, then prints the report once if
// the guest's main was entered. Called after runProgram returns and from atExit.
void finishRun() {
    HostState &h = host();
    if (!h.program || h.finished.exchange(true))
        return;
    jit::LinkedProgram &linked = *h.program->linked;
    linked.finishForExit();   // 08 (N5): no unit in flight, nothing recorded from now on
    if (!h.mainEntered.load())
        return;
    const jit::LazyTotals t = linked.lazyTotals();
    const jit::LazyTotals &m = h.atMain;
    if (h.stats) {
        LoweringStats &s = *h.stats;
        const Clock::duration zero{};
        s.recordTotal("eco-run: process start to exit report",
                      Clock::now() - LoweringStats::processEpoch(), 1);
        s.recordTotal("eco-run: functions", zero, t.functions);
        s.recordTotal("eco-run: units", zero, t.units);
        s.recordTotal("eco-run: units lowered before main", m.unitTime, m.unitsLowered);
        s.recordTotal("eco-run: functions lowered before main", zero, m.functionsLowered);
        s.recordTotal("eco-run: units lowered after main", t.unitTime - m.unitTime,
                      t.unitsLowered - m.unitsLowered);
        s.recordTotal("eco-run: functions lowered after main", zero,
                      t.functionsLowered - m.functionsLowered);
        s.recordTotal("eco-run: lazy pauses", t.pauseTotal, t.pauses);
        s.recordTotal("eco-run: longest lazy pause", t.pauseMax, t.pauses ? 1 : 0);
        s.print(llvm::errs(), "eco-run lowering stats");
    }
    if (h.verbose)
        llvm::errs() << "eco-run: lowered " << t.unitsLowered << " of " << t.units << " units ("
                     << t.functionsLowered << " of " << t.functions << " functions), "
                     << t.pauses << " lazy pauses, longest " << millis(t.pauseMax) << " ms\n";
}

void atExit() { finishRun(); }

const char *statusName(ProgramStatus s) {
    switch (s) {
    case ProgramStatus::Ran: return "Ran";
    case ProgramStatus::BadHooks: return "BadHooks";
    case ProgramStatus::StackMapFailed: return "StackMapFailed";
    case ProgramStatus::BeforeMainFailed: return "BeforeMainFailed";
    case ProgramStatus::MainFailed: return "MainFailed";
    }
    return "unknown";
}

// Prints the "eco-run: " line for an error of loadProgram (Design, Exit status).
void reportPrepareError(const Options &o, llvm::Error err) {
    llvm::handleAllErrors(
        std::move(err),
        [&](const LoweringError &e) {
            switch (e.stage()) {
            case LoweringStage::Parse:
                llvm::errs() << "eco-run: cannot load " << o.inputPath << "\n";
                break;
            case LoweringStage::Pipeline:
                llvm::errs() << "eco-run: lowering failed\n";
                break;
            case LoweringStage::Symbols:
                llvm::errs() << ("eco-run: Failed to register runtime symbols: " +
                                 oneLine(e.text()) + "\n");
                break;
            case LoweringStage::Backend:
            case LoweringStage::Link:
                llvm::errs() << ("eco-run: " + oneLine(e.text()) + "\n");
                break;
            }
        },
        [&](const llvm::ErrorInfoBase &e) {
            llvm::errs() << ("eco-run: " + oneLine(e.message()) + "\n");
        });
}
} // namespace

PreparedProgram::PreparedProgram() = default;
PreparedProgram::~PreparedProgram() = default;

bool lazyVerifiedHere() {
#if defined(__linux__) && defined(__x86_64__)
    return true;
#else
    return false;   // macOS arm64 until 08's Mac step passes; Windows in this series (M33c)
#endif
}

EagerReason eagerReason(const Options &o) {
    if (!lazyVerifiedHere()) return EagerReason::Platform;
    if (o.eager) return EagerReason::Flag;
    if (o.eagerFromEnvironment) return EagerReason::Environment;
    return EagerReason::None;
}
```

`parseCommandLine` implements "Command line" exactly:

```cpp
bool parseCommandLine(int argc, const char *const *argv, Options &o, Command &command,
                      std::string &error) {
    command = Command::Run;
    bool havePath = false;
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        if (a == "--") {
            for (++i; i < argc; ++i) o.guestArgs.emplace_back(argv[i]);
            break;
        }
        if (a == "--help" || a == "-h") { command = Command::Help; return true; }
        if (a == "--version") { command = Command::Version; return true; }
        if (a.size() == 3 && a[0] == '-' && a[1] == 'O' && a[2] >= '0' && a[2] <= '3') {
            o.optLevel = static_cast<unsigned>(a[2] - '0');
            continue;
        }
        if (a == "--eager") { o.eager = true; continue; }
        if (a == "--no-cache") { o.noCache = true; o.cacheDir.clear(); continue; }
        if (a == "--delete-input") { o.deleteInput = true; continue; }
        if (a == "--report-lowering") { o.reportLowering = true; continue; }
        if (a == "--verbose") { o.verbose = true; continue; }
        if (a.rfind("--", 0) == 0) {
            const size_t eq = a.find('=');
            const std::string name = a.substr(0, eq);
            if (name != "--jit-threads" && name != "--program-name" && name != "--cache-dir" &&
                name != "--ready-file") {
                error = "unknown option '" + a + "'";
                return false;
            }
            if (eq == std::string::npos) {
                error = "option " + name + " needs a value: " + name + "=<...>";
                return false;
            }
            const std::string v = a.substr(eq + 1);
            if (name == "--jit-threads") {
                if (!parseUnsigned(v, kMaxJitThreads, o.jitThreads)) {
                    error = "--jit-threads needs a whole number from 0 to " +
                            std::to_string(kMaxJitThreads) + ", not '" + v + "'";
                    return false;
                }
                continue;
            }
            if (v.empty()) {
                error = "option " + name + " needs a non-empty value";
                return false;
            }
            if (name == "--program-name") o.programName = v;
            else if (name == "--cache-dir") { o.cacheDir = v; o.noCache = false; }
            else o.readyFile = v;
            continue;
        }
        if (a == "-") {
            error = "the program must be a file ('-' is the guest's stdin)";
            return false;
        }
        if (a[0] == '-') { error = "unknown option '" + a + "'"; return false; }
        if (havePath) {
            error = "unexpected argument '" + a + "'; guest arguments go after --";
            return false;
        }
        o.inputPath = a;
        havePath = true;
    }
    if (!havePath) { error = "no program given"; return false; }
    if (o.programName.empty())
        o.programName = std::filesystem::path(o.inputPath).stem().string();
    if (const char *v = std::getenv("ECO_RUN_REPORT_LOWERING"); v && std::strcmp(v, "1") == 0)
        o.reportLowering = true;
    if (const char *v = std::getenv("ECO_JIT_EAGER"); v && std::strcmp(v, "1") == 0)
        o.eagerFromEnvironment = true;
    return true;
}
```

`versionText()` returns `"eco-run " ECO_RUN_VERSION "\nLLVM " LLVM_VERSION_STRING "\n"`.
`usageText()` starts `usage: eco-run [options] <program.mlir> [-- guest-arg ...]`, then one line
per row of the option table of "Command line", then `environment: ECO_RUN_REPORT_LOWERING=1,
ECO_JIT_EAGER=1`.

`prepareProgram`:

```cpp
std::unique_ptr<PreparedProgram> prepareProgram(const Options &o, LoweringStats *stats) {
    eco::initializeLLVMNativeTarget();   // idempotent (EcoNativeDriver.cpp:440-449)
    std::unique_ptr<llvm::MemoryBuffer> input;
    {
        std::optional<LoweringStats::Scope> scope;
        if (stats) scope.emplace(*stats, "MLIR parse + verify");
        auto file = llvm::MemoryBuffer::getFile(o.inputPath, /*IsText=*/false,
                                                /*RequiresNullTerminator=*/true,
                                                /*IsVolatile=*/true);   // private copy (M5)
        if (!file) {
            llvm::errs() << "eco-run: cannot read " << o.inputPath << ": "
                         << file.getError().message() << "\n";
            return nullptr;
        }
        input = std::move(*file);
    }
    if (o.deleteInput) {
        std::error_code ec;
        std::filesystem::remove(o.inputPath, ec);
        if (ec)
            llvm::errs() << "eco-run: warning: cannot delete " << o.inputPath << ": "
                         << ec.message() << "\n";
    }

    jit::LoadOptions lo;
    lo.optLevel = o.optLevel;
    lo.jitThreads = o.jitThreads;
    lo.eager = eagerReason(o) != EagerReason::None;
    lo.closedWorld = true;
    lo.verbose = o.verbose;
    lo.stats = stats;
    lo.lateFailure = [](llvm::StringRef function, llvm::StringRef error) {
        failUnit(function, error);
    };
    llvm::Expected<jit::LinkedProgram> linked = jit::loadProgram(std::move(input), lo);
    if (!linked) {
        reportPrepareError(o, linked.takeError());
        return nullptr;
    }
    auto p = std::make_unique<PreparedProgram>();
    p->linked = std::make_unique<jit::LinkedProgram>(std::move(*linked));
    p->entry = p->linked->entry;
    p->initGlobals = p->linked->initGlobals;
    p->lazy = p->linked->lazy;
    p->compileThreads = p->linked->compileThreads;
    p->preparedAt = Clock::now();
    return p;
}
```

`runPreparedProgram`:

```cpp
int runPreparedProgram(PreparedProgram &program, const Options &o, LoweringStats *stats) {
    std::vector<const char *> argv;
    argv.push_back(o.programName.c_str());
    for (const std::string &a : o.guestArgs) argv.push_back(a.c_str());
    eco_set_guest_argv(static_cast<int>(argv.size()), argv.data());   // 02 copies it

    HostState &h = host();
    h.program = &program;
    h.stats = stats;
    h.readyFile = o.readyFile;
    h.verbose = o.verbose;

    eco::ProgramHooks hooks;
    hooks.registerKernelGcRoots = &Eco_Kernel_register_all_gc_roots;
    hooks.installStackMap = &installStackMap;
    hooks.initGlobals = program.initGlobals;
    hooks.registerEffectManagers = &eco_register_all_effect_managers;
    hooks.beforeMain = &beforeMain;
    hooks.callMain = &callMain;
    // newThread and honourExitMajorGc keep their defaults (true): 02 item 5.

    eco::installExitStatistics();
    std::atexit(&atExit);   // after the statistics handler, so it runs before it
    const eco::ProgramResult r = eco::runProgram(hooks);
    finishRun();
    if (r.status == eco::ProgramStatus::Ran)
        return r.exitCode;
    llvm::errs() << "eco-run: "
                 << (h.error.empty() ? std::string("internal error: ") + statusName(r.status)
                                     : h.error)
                 << "\n";
    return kHostFailureStatus;
}
```

`runTool`:

```cpp
int runTool(int argc, char **argv) {
    eco::initProgramProcess();   // first, before any output (02 item 1)
    Options o;
    Command cmd = Command::Run;
    std::string error;
    if (!parseCommandLine(argc, argv, o, cmd, error)) {
        llvm::errs() << "eco-run: " << error << "\neco-run: try 'eco-run --help'\n";
        return kHostFailureStatus;
    }
    if (cmd == Command::Help) { llvm::outs() << usageText(); return 0; }
    if (cmd == Command::Version) { llvm::outs() << versionText(); return 0; }

    try {   // 02 item 7: the same throw Allocator::initialize would make on the program thread
        uint32_t jitter = 0;
        (void)Elm::Allocator::environmentConfig(Elm::HeapConfig(), jitter);
    } catch (const std::exception &e) {
        llvm::errs() << "eco-run: invalid heap configuration: " << e.what() << "\n";
        return kHostFailureStatus;
    }

    // Units are lowered until the process ends, so LLVM's fatal errors are eco-run's for the
    // whole run (Design, Exit status). Never removed.
    llvm::install_fatal_error_handler(&fatalLlvmError);
    llvm::install_bad_alloc_error_handler(&fatalLlvmError);

    const EagerReason eager = eagerReason(o);
    if (o.verbose) {
        llvm::errs() << "eco-run: preparing " << o.inputPath << " at -O" << o.optLevel << "\n";
        switch (eager) {
        case EagerReason::None: llvm::errs() << "eco-run: lazy: on\n"; break;
        case EagerReason::Flag: llvm::errs() << "eco-run: lazy: off (--eager)\n"; break;
        case EagerReason::Environment:
            llvm::errs() << "eco-run: lazy: off (ECO_JIT_EAGER=1)\n";
            break;
        case EagerReason::Platform: llvm::errs() << "eco-run: lazy: off (platform)\n"; break;
        }
        if (!o.cacheDir.empty() || o.noCache)
            llvm::errs() << "eco-run: --cache-dir and --no-cache have no effect yet\n";
    }
    std::unique_ptr<LoweringStats> stats;
    if (o.reportLowering) stats = std::make_unique<LoweringStats>();
    const auto t0 = LoweringStats::Clock::now();
    std::unique_ptr<PreparedProgram> program = prepareProgram(o, stats.get());
    if (!program)
        return kHostFailureStatus;
    if (o.verbose)
        llvm::errs() << "eco-run: prepared " << o.inputPath << " in "
                     << millis(LoweringStats::Clock::now() - t0) << " ms, "
                     << program->compileThreads << " compile threads\n";

    const int status = runPreparedProgram(*program, o, stats.get());
    (void)program.release();   // JIT code, module and input stay valid until the process ends
    (void)stats.release();     // compile threads may hold it until the process ends
#if defined(_WIN32)
    eco_terminate_process(status);   // as eco_entry.cpp:397; 02 item 6
#endif
    return status;
}
} // namespace eco::run
```

Check: with step 3 (one build).

### Step 3. CMake: `EcoRunDriver`, `eco-run`, the musl allocator function, `check-jit-symbols`

Files: `runtime/src/jit/EcoRun.cmake` (new), `cmake/EcoMuslAllocator.cmake` (new),
`runtime/src/codegen/CMakeLists.txt` (one `include`), `compiler/CMakeLists.txt` (the musl block
becomes a call), `runtime/src/jit/symbols/CMakeLists.txt` (host list).

`cmake/EcoMuslAllocator.cmake`:

```cmake
# The memory functions and malloc of a static musl host binary that lowers MLIR (eco, eco-run;
# plans/eco-run-jit-03-host-binary.md, master ruling M17). eco's own allocator replaces musl's
# malloc: jemalloc by default (top-level ECO_MUSL_ECO_ALLOCATOR; benchmarks/lowering-mem-loop.md,
# M1), its whole archive plus eco_jemalloc_musl.cpp, or mimalloc's object; LLVM libc's memory
# functions replace musl's (plans/bundle-runtime-performance.md, B and D). With jemalloc, lld
# records why it extracted each archive member, and the link fails if one of musl's allocator
# members was among them (cmake/CheckNoMuslMalloc.cmake). Does nothing outside ECO_STATIC_MUSL.
include_guard(GLOBAL)
function(eco_link_musl_memfuncs_and_allocator target)
    if(NOT ECO_STATIC_MUSL)
        return()
    endif()
    <the body of compiler/CMakeLists.txt:904-917 verbatim, with ${target}>
endfunction()
```

`compiler/CMakeLists.txt`: add `include(${CMAKE_SOURCE_DIR}/cmake/EcoMuslAllocator.cmake)` before
`function(eco_apply_unified_link` (`:875`) and replace its block `:894-918` (the comment and the
`if(ECO_STATIC_MUSL) ... endif()`) by `eco_link_musl_memfuncs_and_allocator(${target})`.

`runtime/src/jit/EcoRun.cmake`:

```cmake
# eco-run: runs a whole-program eco MLIR file in memory on the lazy JIT engine
# (plans/eco-run-jit-03-host-binary.md; engine: EcoProgramLoader, plans/eco-run-jit-08-lazy-engine.md).
# Included from runtime/src/codegen/CMakeLists.txt after EcoProgramLoader, whose LLVM/MLIR setup
# it uses. Every runtime and kernel symbol JIT code may call comes from the generated table
# (plans/eco-run-jit-04-symbol-table.md): no --whole-archive of kernels, no exported symbols,
# no dlsym.
include(${CMAKE_SOURCE_DIR}/cmake/EcoMuslAllocator.cmake)

set(_eco_run_dir ${CMAKE_SOURCE_DIR}/runtime/src/jit)

file(READ "${CMAKE_SOURCE_DIR}/version.txt" _eco_run_version)
string(STRIP "${_eco_run_version}" _eco_run_version)
if(ECO_VERSION_OVERRIDE)
    set(_eco_run_version "${ECO_VERSION_OVERRIDE}")
else()
    string(APPEND _eco_run_version "-dev")
endif()
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${CMAKE_SOURCE_DIR}/version.txt")

add_library(EcoRunDriver STATIC ${_eco_run_dir}/EcoRunDriver.cpp)
target_include_directories(EcoRunDriver PUBLIC ${_eco_run_dir})
target_include_directories(EcoRunDriver PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}
    ${CMAKE_CURRENT_SOURCE_DIR}/..
    ${CMAKE_CURRENT_BINARY_DIR}/include
)
target_link_libraries(EcoRunDriver PUBLIC EcoProgramLoader EcoJitSymbols)
target_compile_features(EcoRunDriver PRIVATE cxx_std_20)
target_compile_options(EcoRunDriver PRIVATE -Wno-ambiguous-reversed-operator
    $<IF:$<PLATFORM_ID:Windows>,/EHsc,-fexceptions>)
eco_drop_no_exceptions_define(EcoRunDriver)
target_compile_definitions(EcoRunDriver PRIVATE ECO_RUN_VERSION="${_eco_run_version}")

add_executable(eco-run ${_eco_run_dir}/eco_run_main.cpp)
target_compile_features(eco-run PRIVATE cxx_std_20)
target_link_libraries(eco-run PRIVATE EcoRunDriver EcoRuntimeStatic)
if(ECO_STATIC AND NOT ECO_STATIC_MUSL)
    target_link_options(eco-run PRIVATE -static-libstdc++ -static-libgcc
        -Wl,--allow-multiple-definition)
endif()
eco_link_musl_memfuncs_and_allocator(eco-run)
```

`runtime/src/codegen/CMakeLists.txt`, before the line `endif() # NOT ECO_GLIBC_OUTPUT_RUNTIME —
eco-boot-native CLI` (`:1631` today):

```cmake
# eco-run (plans/eco-run-jit-03-host-binary.md).
include(${CMAKE_SOURCE_DIR}/runtime/src/jit/EcoRun.cmake)
```

`runtime/src/jit/symbols/CMakeLists.txt`: add `eco-run` to the `foreach(t ...)` host list of
`check-jit-symbols` (04 wrote it as `foreach(t ecoc test stress-test)`).

Also create now `test/eco-run/mlir/exit_code.mlir` and `init_globals_gc.mlir` (texts in "Tests",
Inputs); step 4 adds the rest.

Check:

1. `cmake --preset build 2>&1 | tee /tmp/eco-run-03-step3-configure.txt` (new sources need a
   configure); build `eco-run`: no error.
2. `build/runtime/src/codegen/eco-run --version; echo $?`: `eco-run 0.2.0-dev`, `LLVM 24.0.0git`, 0.
3. 04 H3: `nm build/runtime/src/codegen/eco-run | grep -c ' T Eco_Kernel_WebSocket_'` = 11;
   `... | grep -c ' T Eco_Kernel_Socket_'` = 17; `nm ... | grep ' eco_native_lower_and_link$'`
   shows `T`; `readelf --dyn-syms build/runtime/src/codegen/eco-run | grep -c Eco_Kernel_` = 0;
   `nm ... | grep ' T __register_frame$'` shows one line (from `eco::llvm_libunwind`);
   `cmake --build build --target check-jit-symbols 2>&1 | tee /tmp/eco-run-03-step3-sym.txt`
   shows `<...>/eco-run: 0 shadowed`.
4. `ninja -C build -t commands compiler/build-kernel/bin/eco | tail -1 >
   /tmp/eco-run-03-step3-eco-link-after.txt` equals the same line taken before the
   `compiler/CMakeLists.txt` edit (`diff` empty): on glibc the factored function adds nothing.
5. With `R=build/runtime/src/codegen/eco-run` and `M=test/eco-run/mlir`, one after the other:
   `$R $M/exit_code.mlir; echo $?` prints 37; `$R --eager $M/exit_code.mlir; echo $?` prints 37;
   `$R --verbose $M/exit_code.mlir 2>&1 >/dev/null | grep -c '^eco-run: lazy: on$'` prints 1;
   `$R -O0 $M/init_globals_gc.mlir; echo $?`, the same with `-O2`, and both again with `--eager`,
   print 0 (91: the stack-map section of the init unit was not added before
   `__eco_init_globals` ran; 92-94: the fixture is broken).

### Step 4. Tests

Files (new): `test/eco-run/run-eco-run-tests.sh`, `test/eco-run/mlir/invalid_syntax.mlir`,
`undefined_symbol.mlir`, `unlowerable_op.mlir`, `late_lowering_failure.mlir`,
`test/eco-run/small-nursery.json`, `test/eco-run/src/HelloRun.elm`, `ArgsRun.elm`, `ExitRun.elm`,
`DeepRecursionRun.elm`, `GcChurnRun.elm`, `PipeRun.elm`. Edit: top-level `CMakeLists.txt`.
Contents in "Tests".

Before the script, check the new fixture once by hand (it settles the **UNVERIFIED** syntax and
lowering of `late_lowering_failure.mlir`):

```sh
build/runtime/src/codegen/ecoc test/eco-run/mlir/late_lowering_failure.mlir -emit=llvm \
  2>&1 | tee /tmp/eco-run-03-step4-late.ll | grep -c 'eco_run_test_no_such_instruction'
```

prints at least 1 (the inline asm survives the pipeline in `eco_run_test_late`'s body), and
`build/runtime/src/codegen/eco-boot-native test/eco-run/mlir/late_lowering_failure.mlir -o
/tmp/eco-run-03-step4-late.exe; echo $?` prints a non-zero status after an assembler error
naming `eco_run_test_no_such_instruction` (the AOT path has no diagnostic handler; the status is
LLVM's, not 125). If `ecoc` rejects the fixture, fix its syntax, not the script.

Check: `cmake --build build --target run-eco-run-tests 2>&1 | tee /tmp/eco-run-03-tests.txt`;
then `grep -c '^PASS' /tmp/eco-run-03-tests.txt` (equals the number of cases the script prints at
the end) and `grep '^FAIL' /tmp/eco-run-03-tests.txt` (empty). Run once.

### Step 5. B-03

After step 4 is green: one start-up session of 01's harness with the engines `aot`, `eco-run`
(lazy) and `eco-run --eager` (01 names them; with 01's text of 2026-12-15 before the lazy round
this was `local-dev/bench-run-history/bin/startup.py --programs=hello,bench
--engines=aot,eco-run,<eager engine> eco-run-03 2>&1 | tee /tmp/eco-run-03-b03.txt`), then
`local-dev/bench-run-history/bin/compare.py rules --startup=<run id> 2>&1 | tee -a
/tmp/eco-run-03-b03.txt`. It prints `B-03 ... => PASS`, `FAIL` or `not evaluated`. Record the
line and the run id in the front matter's `remaining` if not PASS.

### Step 6. Size record (04 H5)

```sh
cd /work/build && { date -I; for b in runtime/src/codegen/eco-run runtime/src/codegen/ecoc \
  runtime/src/codegen/eco-boot-native; do size $b | tail -1; ls -l $b; done; } \
  | tee -a /work/local-dev/bench-run-history/eco-run-size.txt
```

Expected: `eco-run` text+data about 82-87 MB (04's estimate, plus 08's loader). If stripped
`eco-run` exceeds stripped `eco` by more than 30 MB, add a line to Risks and look at
`-Wl,--why-extract` before 13 ships it. No threshold otherwise (D1).

### Step 7. Static musl check in Docker (04 H6; the user runs `docker/build-dist.sh`)

File: `docker/static-build.Dockerfile`.

1. After the step `RUN ... cmake --build build-static --target eco && ccache --show-stats`
   (`:272-273`), add:

   ```dockerfile
   # eco-run (plans/eco-run-jit-03-host-binary.md): fully static, no NEEDED entries.
   RUN --mount=type=cache,target=/ccache,sharing=locked \
       cmake --build build-static --target eco-run \
    && strip -s build-static/runtime/src/codegen/eco-run \
    && if readelf -d build-static/runtime/src/codegen/eco-run 2>/dev/null | grep -q NEEDED; then \
           echo "FATAL: eco-run has dynamic NEEDED entries" >&2; exit 1; fi \
    && ls -l build-static/compiler/build-kernel/bin/eco build-static/runtime/src/codegen/eco-run
   ```

2. After the memfuncs check (`:335` on, which leaves `/tmp/eco-smoke` with `bin/eco`), a
   headless program built with `--optimize` both ways, run lazy and eager:

   ```dockerfile
   # eco-run runs a program like the static native build does (exit status and stdout), lazily
   # and eagerly.
   RUN cd /tmp/eco-smoke && mkdir -p jitsmoke/src && cd jitsmoke \
    && cp /eco/test/eco-system/elm.json elm.json \
    && printf '%s\n' 'module Main exposing (main)' '' 'import Stream' 'import System' \
         'import Task' '' 'main : Platform.Program System.Environment () ()' 'main =' \
         '    System.simpleProgram' '        (\env ->' \
         '            Stream.logLine "one" env.stdout' \
         '                |> Task.andThen (\_ -> Stream.logLine "two" env.stdout)' \
         '                |> Task.andThen (\_ -> Stream.logLine "three" env.stdout)' \
         '        )' > src/Main.elm \
    && L="--local-package eco/system=/eco/system-kernel-cpp --local-package eco/experimental=/eco/experimental-kernel-cpp" \
    && for attempt in 1 2 3; do \
           ../bin/eco make src/Main.elm --optimize $L --output=main-aot \
           && ../bin/eco make src/Main.elm --optimize $L --output=main.mlir && break; \
           if [ "$attempt" -eq 3 ]; then echo "FATAL: eco make failed 3 times" >&2; exit 1; fi; \
           echo "eco make failed (attempt $attempt of 3); retrying in 30s" >&2; sleep 30; \
       done \
    && ER=/eco/build-static/runtime/src/codegen/eco-run \
    && aot_rc=0 && { ./main-aot > aot.out || aot_rc=$?; } \
    && jit_rc=0 && { $ER main.mlir > jit.out || jit_rc=$?; } \
    && eag_rc=0 && { $ER --eager main.mlir > eag.out || eag_rc=$?; } \
    && [ "$aot_rc" = "$jit_rc" ] && [ "$aot_rc" = "$eag_rc" ] && cmp aot.out jit.out && cmp aot.out eag.out \
    && $ER --verbose main.mlir 2>&1 >/dev/null | grep -q '^eco-run: lazy: on$' \
    && echo "OK: static musl eco-run runs the smoke program like the native build, lazy and eager (status $jit_rc)"
   ```

Check (user, on the host): the Docker build ends with no `FATAL`, both sizes printed, and the `OK:`
line. Release builds have no GC statistics, so `cmp` compares the three lines. **UNVERIFIED**
here: the static musl link of `eco-run` and of 08's loader, `--local-package` with the bundled
`eco` in the container, and the musl libcall list (04's risk row).

### Step 8. Invariants, comments, plan status, commit message

1. `design_docs/invariants.csv`: add SYS_009 (text in "Invariants and documentation").
2. Comments: `RuntimeSymbols.h` (name `eco-run` among the JIT hosts); `LoweringStats.h`'s file
   comment names `eco-run` as a user of the titled print.
3. Front matter: `status: done` and today's date, or `partial` with `remaining` (for example
   B-03, or the Docker check of step 7 until the user has run it). In the index
   (`plans/eco-run-jit.md`, Part 4 table, row 03) append to the scope cell: `Landed <date>:
   <done | partial: what remains>; B-03 <PASS | FAIL | not evaluated>; eco-run size <text+data> MB.`
4. Write `/work/commit.txt` by `GITSTYLE.md`, no tool or assistant attribution trailer:

   ```
   Add eco-run, the host that runs eco MLIR in memory on the lazy JIT

   eco-run reads a whole-program MLIR file once and prepares it on the lazy engine: parse,
   closed-world pipeline, unit plan, stub object, data unit and the start units. It then runs
   the guest through eco::runProgram on the 64 MiB program thread; every other unit is lowered
   on its first call. The module and its input bytes live for the whole run.

   It exits with the guest's code, or with 125 and one "eco-run: " line for every failure it
   detects, before main or after it (a unit that fails to lower or link, LLVM fatal errors on a
   compile thread); after main the ready file is withdrawn first, so 125 with no ready file is
   always eco-run's own failure (plans/eco-run-jit-03-host-binary.md, SYS_009).

   --jit-threads and --eager (or ECO_JIT_EAGER=1) choose the compile threads and the control
   mode; off Linux x86-64 the run is eager ("eco-run: lazy: off (platform)"). --report-lowering
   prints the lowering report at exit with the run's lazy totals. LoweringStats gains a process
   epoch, a titled print and recordTotal. The static musl malloc and memory functions of eco
   move into eco_link_musl_memfuncs_and_allocator, which eco-run also calls.
   ```

Check: `grep -c ';EcoRunHostContract;' design_docs/invariants.csv` = 1;
`awk -F';' '/;EcoRunHostContract;/ {print NF}' design_docs/invariants.csv` = 6.

## Tests

All new tests are in `test/eco-run/run-eco-run-tests.sh`, POSIX `sh` in the style of
`test/scripts/check-driver-cli.sh`: `set -eu`, `ulimit -c 0`, `result <name> <ok> <seen>` printing
`PASS eco-run/<name>` or `FAIL eco-run/<name>: <seen>`, the number of cases and of failures at the
end, exit 1 if any failed.

Usage: `run-eco-run-tests.sh <repo-root> <build-dir> <eco-run> <eco-boot-native> <node> <stats>`,
`<stats>` being `1` when the build has `ECO_GC_STATS`. Work folder `<build-dir>/test/eco-run`
(deleted and recreated). Helpers:

```sh
# stdout without the GC statistics block and the blank lines before it
filt_out() { awk '/^=== GC Statistics ===$/ { exit } { buf[n++] = $0 }
  END { while (n > 0 && buf[n-1] == "") n--; for (i = 0; i < n; i++) print buf[i] }' "$1"; }
# stderr without the [gc-stats] lines and blank lines
filt_err() { grep -v '^\[gc-stats\]' "$1" | grep -v '^$' || true; }
# every "-- CHECK: x" line of an Elm source appears in the output file, in order
check_lines() { sed -n 's/^-- CHECK: //p' "$1" > "$WORK/check.exp"
  awk 'NR == FNR { want[n++] = $0; next } i < n && index($0, want[i]) { i++ }
       END { exit !(i == n) }' "$WORK/check.exp" "$2"; }
# runs "$@" with stdout, stderr and status into $WORK/<tag>.{out,err,rc}
run() { tag=$1; shift; rc=0; "$@" > "$WORK/$tag.out" 2> "$WORK/$tag.err" || rc=$?; echo $rc > "$WORK/$tag.rc"; }
# the calls column of a phase row of a lowering-stats CSV
csv_calls() { awk -F, -v n="$2" '$1 == "phase" && $2 == n { print $4 }' "$1"; }
# the expected mode line on this host (M33c)
if [ "$(uname -s)" = Linux ] && [ "$(uname -m)" = x86_64 ]; then LAZY=1; else LAZY=0; fi
mode_line() { if [ $LAZY = 1 ]; then echo "eco-run: lazy: $1"; else echo 'eco-run: lazy: off (platform)'; fi; }
```

### Inputs

Hand-written MLIR in `test/eco-run/mlir/` (none boxes a primitive, REP_BOX_002):

`exit_code.mlir` (the script derives `exit_125.mlir` and `exit_255.mlir` with
`sed 's/37 : i32/125 : i32/'` and `255`):

```mlir
// eco-run fixture: main sets exit code 37 and returns 999; eco-run must exit 37.
module {
  llvm.func @eco_set_exit_code(i32)
  func.func @main() -> i64 {
    %c = arith.constant 37 : i32
    llvm.call @eco_set_exit_code(%c) : (i32) -> ()
    %r = arith.constant 999 : i64
    return %r : i64
  }
}
```

`init_globals_gc.mlir` (the 2026-12-14 fixture, verbatim):

```mlir
// eco-run fixture (plans/eco-run-jit-03-host-binary.md): the JIT stack map must be installed
// before __eco_init_globals runs. __eco_init_globals and @control_setup have the same body: build
// a tuple of two unboxed Ints (kinds 01|01 = 5, no primitive box, REP_BOX_002), collect while the
// tuple is referenced only from the function's frame, then store it in a registered global.
// __eco_init_globals runs before main; @control_setup runs inside main. Only the moment differs.
// Status (exit code and main's result): 0 both pairs intact; 91 only the pair made in
// __eco_init_globals is wrong (the stack map was not installed yet); 92 the control pair is
// wrong; 93 both wrong; 94 fewer than two registered roots.
module {
  llvm.mlir.global external @init_pair(0 : i64) : i64
  llvm.mlir.global external @control_pair(0 : i64) : i64

  llvm.func @eco_gc_add_root(!llvm.ptr)
  llvm.func @eco_gc_jit_root_count() -> i64
  llvm.func @eco_minor_gc()
  llvm.func @eco_set_exit_code(i32)

  func.func @__eco_init_globals() {
    %slot = llvm.mlir.addressof @init_pair : !llvm.ptr
    llvm.call @eco_gc_add_root(%slot) : (!llvm.ptr) -> ()
    %a = arith.constant 41 : i64
    %b = arith.constant 43 : i64
    %live = eco.construct.tuple2 %a, %b <{unboxed_bitmap = 5}> : i64, i64 -> !eco.value
    llvm.call @eco_minor_gc() : () -> ()
    eco.store_global %live, @init_pair
    return
  }

  func.func @control_setup() {
    %slot = llvm.mlir.addressof @control_pair : !llvm.ptr
    llvm.call @eco_gc_add_root(%slot) : (!llvm.ptr) -> ()
    %a = arith.constant 41 : i64
    %b = arith.constant 43 : i64
    %live = eco.construct.tuple2 %a, %b <{unboxed_bitmap = 5}> : i64, i64 -> !eco.value
    llvm.call @eco_minor_gc() : () -> ()
    eco.store_global %live, @control_pair
    return
  }

  func.func @pair_ok(%pair: !eco.value) -> i1 {
    %a = eco.project.tuple2 %pair[0] : !eco.value -> i64
    %b = eco.project.tuple2 %pair[1] : !eco.value -> i64
    %ea = arith.constant 41 : i64
    %eb = arith.constant 43 : i64
    %oka = arith.cmpi eq, %a, %ea : i64
    %okb = arith.cmpi eq, %b, %eb : i64
    %ok = arith.andi %oka, %okb : i1
    return %ok : i1
  }

  func.func @main() -> i64 {
    func.call @control_setup() : () -> ()
    llvm.call @eco_minor_gc() : () -> ()
    %roots = llvm.call @eco_gc_jit_root_count() : () -> i64
    %two = arith.constant 2 : i64
    %enough = arith.cmpi uge, %roots, %two : i64
    %init = eco.load_global @init_pair
    %ctrl = eco.load_global @control_pair
    %init_ok = func.call @pair_ok(%init) : (!eco.value) -> i1
    %ctrl_ok = func.call @pair_ok(%ctrl) : (!eco.value) -> i1
    %c0 = arith.constant 0 : i64
    %c91 = arith.constant 91 : i64
    %c92 = arith.constant 92 : i64
    %c93 = arith.constant 93 : i64
    %c94 = arith.constant 94 : i64
    %if_ctrl_ok = arith.select %init_ok, %c0, %c91 : i64
    %if_ctrl_bad = arith.select %init_ok, %c92, %c93 : i64
    %pairs = arith.select %ctrl_ok, %if_ctrl_ok, %if_ctrl_bad : i64
    %status = arith.select %enough, %pairs, %c94 : i64
    %status32 = arith.trunci %status : i64 to i32
    llvm.call @eco_set_exit_code(%status32) : (i32) -> ()
    return %status : i64
  }
}
```

(The runtime functions are `RuntimeExports.h:88`, `:849`, `:858`, `:864`.)

`invalid_syntax.mlir` (parse error: the region is never closed):

```mlir
module {
  func.func @main() -> i64 {
    %r = arith.constant 0 : i64
    return %r : i64
```

`unlowerable_op.mlir` (parses; the pipeline fails "failed to legalize operation"):

```mlir
module {
  func.func @main() -> i64 {
    %x = "eco_run_test.unknown"() : () -> i64
    return %x : i64
  }
}
```

`undefined_symbol.mlir` (lowers; 04's pre-check fails before `main`, naming it):

```mlir
module {
  llvm.func @eco_run_test_no_such_function() -> i64
  func.func @main() -> i64 {
    %r = llvm.call @eco_run_test_no_such_function() : () -> i64
    return %r : i64
  }
}
```

`late_lowering_failure.mlir` (new; the call of `@eco_run_test_late` is in a block that does not
lie on every path to `main`'s return, so it is not "certain to run" with `main` (contract 3.3) and
sits in a unit of its own; the volatile load keeps any pass from folding the branch; its inline
asm passes the MLIR pipeline and fails in LLVM's assembler, so the unit fails only when it is
lowered):

```mlir
// eco-run fixture (plans/eco-run-jit-03-host-binary.md): a unit that fails to lower only when
// it is first called, after main started. Lazy: 125, "eco-run: cannot lower or link
// eco_run_test_late: ...", ready file withdrawn. Eager: 125 before main, no ready file.
// Exit 3 or 7 means the failure was not detected.
module {
  llvm.mlir.global external @eco_run_test_flag(1 : i64) : i64
  llvm.func @eco_set_exit_code(i32)

  func.func @eco_run_test_late() -> i64 {
    llvm.inline_asm has_side_effects "eco_run_test_no_such_instruction", "" : () -> ()
    %c = arith.constant 7 : i64
    return %c : i64
  }

  func.func @main() -> i64 {
    %c3 = arith.constant 3 : i32
    llvm.call @eco_set_exit_code(%c3) : (i32) -> ()
    %p = llvm.mlir.addressof @eco_run_test_flag : !llvm.ptr
    %f = llvm.load volatile %p : !llvm.ptr -> i64
    %one = arith.constant 1 : i64
    %take = arith.cmpi eq, %f, %one : i64
    scf.if %take {
      %v = func.call @eco_run_test_late() : () -> i64
      %v32 = arith.trunci %v : i64 to i32
      llvm.call @eco_set_exit_code(%v32) : (i32) -> ()
    }
    %r = arith.constant 0 : i64
    return %r : i64
  }
}
```

Elm programs in `test/eco-run/src/`, compiled at test time by Stage 1 in `$WORK/proj`
(`test/eco-system/elm.json` copied, plus `test/eco-system/src/HttpServerMethodsTest.elm`,
`HttpServerTestHelp.elm` and `ArgsTest.elm`), with `GUIDA_JS_PATH=$BUILD/compiler/build-xhr/bin/guida.js`
exported and the big Node stack exactly as `test/embed/run-node-addon-tests.sh:43-48` does it:

```sh
( cd "$WORK/proj" \
  && { ulimit -s unlimited 2>/dev/null || ulimit -s "$(ulimit -H -s)" 2>/dev/null || true; } \
  && s=$(ulimit -s) && k=500000 \
  && { [ "$s" = unlimited ] || [ $((s / 10 * 9)) -ge $k ] || k=$((s / 10 * 9)); } \
  && "$NODE" --stack-size=$k "$ROOT/compiler/bin/index.js" make src/<P>.elm --optimize --debug \
       --local-package eco/system="$ROOT/system-kernel-cpp" \
       --local-package eco/experimental="$ROOT/experimental-kernel-cpp" \
       --output="$WORK/<P>.mlir" ) > "$WORK/<P>.compile.log" 2>&1
```

A failed compile is a FAIL of every case that uses `<P>` (the log is printed). These are the E2E
harness's mode flags; the output is bytecode, so bytecode input is tested. Native executables for
parity: `<eco-boot-native> $WORK/<P>.mlir -o $WORK/<P>.exe`. The programs:

```elm
module HelloRun exposing (main)

import Stream
import System


main : Platform.Program System.Environment () ()
main =
    System.simpleProgram (\env -> Stream.logLine "Hello from eco-run" env.stdout)
```

```elm
module ArgsRun exposing (main)

import Stream
import System


main : Platform.Program System.Environment () ()
main =
    System.simpleProgram
        (\env ->
            Stream.logLine (String.join "\n" (List.map (\a -> "[" ++ a ++ "]") env.args)) env.stdout
        )
```

```elm
module ExitRun exposing (main)

import Stream
import System
import Task


main : Platform.Program System.Environment () ()
main =
    System.simpleProgram
        (\env ->
            Stream.logLine "exiting" env.stdout
                |> Task.andThen
                    (\_ ->
                        case List.drop 1 env.args of
                            [ "now", code ] ->
                                System.exitWithCodeTask (Maybe.withDefault 2 (String.toInt code))

                            [ "set", code ] ->
                                System.setExitCode (Maybe.withDefault 2 (String.toInt code))

                            _ ->
                                System.setExitCode 2
                    )
        )
```

```elm
module DeepRecursionRun exposing (main)

{-| `depth` is not a tail call. `bottom` is called only at the bottom of the recursion, so under
the lazy engine its unit is normally lowered while about n frames of `depth` are on the stack
(M33d: the lowering runs on a compile thread, not on this stack).
-}

import Stream
import System


bottom : Int -> Int
bottom k =
    List.foldl (\x acc -> modBy 1000003 (acc * 31 + x)) k (List.range 1 1000)


depth : Int -> Int
depth n =
    if n <= 0 then
        bottom 7

    else
        modBy 1000003 (n + 3 * depth (n - 1))


main : Platform.Program System.Environment () ()
main =
    System.simpleProgram
        (\env ->
            let
                n =
                    List.drop 1 env.args |> List.head |> Maybe.andThen String.toInt |> Maybe.withDefault 1000
            in
            Stream.logLine ("depth " ++ String.fromInt (depth n)) env.stdout
        )
```

```elm
module GcChurnRun exposing (main)

import Stream
import System


churnRound : Int -> Int -> Int
churnRound r s =
    List.range 1 10000
        |> List.map (\i -> { a = i, b = i * r })
        |> List.foldl (\x acc -> modBy 1000000007 (acc + x.a + x.b)) s


main : Platform.Program System.Environment () ()
main =
    System.simpleProgram
        (\env ->
            Stream.logLine ("total " ++ String.fromInt (List.foldl churnRound 0 (List.range 1 200))) env.stdout
        )
```

```elm
module PipeRun exposing (main)

import Stream
import System


main : Platform.Program System.Environment () ()
main =
    System.simpleProgram
        (\env -> Stream.logLine (String.join "\n" (List.repeat 20000 (String.repeat 100 "x"))) env.stdout)
```

Other inputs: `test/eco-run/small-nursery.json` = `{"nursery_block_count": 4,
"nursery_max_block_count": 4, "alloc_buffer_size": "64K"}`; `ECO_TEST_PORT` from
`python3 -c 'import socket; s = socket.socket(); s.bind(("127.0.0.1", 0)); print(s.getsockname()[1])'`.

### Cases

`R` = the `eco-run` argument; `M` = `$ROOT/test/eco-run/mlir`; `F` = `--ready-file=$WORK/<case>.ready`
(removed before the case); "ready" = the file holds exactly `ready\n` (`printf 'ready\n' | cmp -
<file>`); "no ready" = no file holding exactly `ready\n`; `mode_line on` etc. as in the helpers.

| name | command | asserts |
|---|---|---|
| `version` | `R --version` | 0; stdout starts `eco-run ` |
| `help` | `R --help` | 0; stdout contains `usage: eco-run` and `--jit-threads` |
| `no-args` | `R` | 125; a stderr line starts `eco-run: ` |
| `unknown-option` | `R --bogus x.mlir` | 125 |
| `removed-options` | `R --split=4 M/exit_code.mlir`; `R --parallel-opt=2 M/exit_code.mlir` | 125 each; stderr has `unknown option` |
| `bad-opt-level` | `R -O7 x.mlir` | 125 |
| `bad-jit-threads` | `R --jit-threads=abc x.mlir`; `=257`; `=-1`; `R --jit-threads x.mlir` | 125 each |
| `jit-threads-bounds` | `R --jit-threads=0 M/exit_code.mlir`; `R --jit-threads=256 M/exit_code.mlir` | 37 each |
| `value-needs-equals` | `R --ready-file x.mlir` | 125; stderr contains `needs a value` |
| `cache-switches-accepted` | `R --cache-dir=$WORK/c M/exit_code.mlir`; `R --no-cache M/exit_code.mlir`; `R --verbose --no-cache --cache-dir=$WORK/c M/exit_code.mlir` | 37 each; `$WORK/c` not created; the third stderr has `no effect yet` |
| `last-option-wins` | `R -O3 -O0 --jit-threads=3 --jit-threads=1 --program-name=a --program-name=b ArgsRun.mlir -- x` | 0; first line `[b]` |
| `extra-positional` | `R a.mlir b.mlir` | 125; message contains `--` |
| `stdin-path` | `R -` | 125 |
| `missing-file` | `R F $WORK/none.mlir` | 125; `eco-run: cannot read`; no ready |
| `invalid-mlir` | `R F M/invalid_syntax.mlir` | 125; `eco-run: cannot load`; no ready |
| `lowering-failure` | `R F M/unlowerable_op.mlir` | 125; stderr has `failed to legalize` and `eco-run: lowering failed`; no ready |
| `link-failure` | `R F M/undefined_symbol.mlir` | 125; a stderr line starts `eco-run: ` and contains `eco_run_test_no_such_function`; no ready |
| `mode-lazy` | `R --verbose M/exit_code.mlir` | 37; stderr has the line `$(mode_line on)` |
| `mode-eager-flag` | `R --verbose --eager M/exit_code.mlir` | 37; stderr has `$(mode_line 'off (--eager)')` |
| `mode-eager-env` | `ECO_JIT_EAGER=1 R --verbose M/exit_code.mlir`; `ECO_JIT_EAGER=0 R --verbose M/exit_code.mlir` | 37 each; `$(mode_line 'off (ECO_JIT_EAGER=1)')`; then `$(mode_line on)` |
| `exit-code`, `exit-code-eager` | `R F M/exit_code.mlir`; `R F --eager M/exit_code.mlir` | 37 (not 999); ready |
| `exit-125-is-guest` | `R F $WORK/exit_125.mlir` | 125 **and** ready |
| `exit-255` | `R F $WORK/exit_255.mlir` | 255; ready |
| `ready-file-unwritable` | `R --ready-file=$WORK/no/such/dir/r M/exit_code.mlir` | 125; `eco-run: cannot write` |
| `init-globals-order-O0`, `-O2`, `-O0-eager`, `-O2-eager` | `R -O0` / `-O2 [--eager] M/init_globals_gc.mlir` | 0 each (91 = the init unit's section came too late; 92/93/94 = fixture broken) |
| `late-lowering-failure` | `R F --verbose M/late_lowering_failure.mlir` | 125; a stderr line starts `eco-run: cannot lower or link eco_run_test_late`; on a lazy host the line `eco-run: guest main after` comes before it; no ready (on a platform-eager host the case asserts what `late-lowering-failure-eager` asserts) |
| `late-lowering-failure-eager` | `R F --verbose --eager M/late_lowering_failure.mlir` | 125; a stderr line starts `eco-run: ` and contains `eco_run_test_late`; no `eco-run: guest main after` line; no ready |
| `hello-O0`, `hello-O2` | `R -O0` / `-O2 HelloRun.mlir` | 0; `filt_out` is `Hello from eco-run`; `filt_err` empty |
| `hello-eager`, `hello-one-thread` | `R --eager HelloRun.mlir`; `R --jit-threads=1 HelloRun.mlir` | as `hello-O2` |
| `hello-parity` | `R HelloRun.mlir` vs `HelloRun.exe` | equal `filt_out`, `filt_err`, status |
| `args` | `R --program-name=myprog ArgsRun.mlir -- a "" "two words" -- --verbose -O0` | `filt_out` lines `[myprog]`, `[a]`, `[]`, `[two words]`, `[--]`, `[--verbose]`, `[-O0]` |
| `args-default-name` | `R ArgsRun.mlir -- x` | first line `[ArgsRun]` |
| `args-test` (02's end-to-end argv check) | `R ArgsTest.mlir -- a b` | 0; `check_lines` of its `-- CHECK:` lines passes (`argv[0]` non-empty, `applicationPath` absolute, M6) |
| `args-parity` | `R --program-name=$WORK/ArgsRun.exe ArgsRun.mlir -- a b` vs `$WORK/ArgsRun.exe a b` | equal `filt_out` |
| `exit-set`, `exit-now` | `R ExitRun.mlir -- set 3`; `-- now 4` | 3; 4; `filt_out` `exiting` |
| `exit-now-125` | `R F ExitRun.mlir -- now 125` | 125 and ready |
| `exit-parity` | the two above vs `ExitRun.exe set 3`, `now 4` | equal status and `filt_out` |
| `deep-recursion` | see below; lazy and `--eager` | both 0, `filt_out` equal to native's at `D/2` |
| `stack-overflow-parity` | `R DeepRecursionRun.mlir -- $((2*D))` vs the `.exe` | both statuses above 128 and equal |
| `gc-small-nursery` | `ECO_HEAP_CONFIG=$ROOT/test/eco-run/small-nursery.json R GcChurnRun.mlir`, again with `--eager` and with `--jit-threads=1` | 0 each; with `<stats>` = 1 stdout **must** contain `Minor GC cycles:` with a count above 0 |
| `gc-small-nursery-parity` | same environment vs `GcChurnRun.exe` | equal `filt_out`, status |
| `pipe-closed` | `{ R PipeRun.mlir; echo $? > $WORK/pj.rc; } \| head -c 0`; same for `PipeRun.exe` into `pn.rc` | equal statuses, neither 141 (SIGPIPE ignored by `initProgramProcess`) |
| `bad-heap-config` | `ECO_GC_THREAD=9 R F HelloRun.mlir` | 125; `eco-run: invalid heap configuration`; no ready; stdout empty |
| `delete-input` | copy `HelloRun.mlir` to `$WORK/del.mlir`; `ECO_LOWERING_STATS_CSV=$WORK/del.csv R --report-lowering --delete-input $WORK/del.mlir` | 0; hello output; `del.mlir` gone; when `LAZY=1`, `csv_calls $WORK/del.csv 'eco-run: units lowered after main'` >= 1 (units were lowered from the module after the file was gone) |
| `delete-input-after-read` | copy `invalid_syntax.mlir` to `$WORK/bad.mlir`; `R --delete-input $WORK/bad.mlir` | 125; `bad.mlir` gone (deleted after the read, before parsing, M5) |
| `report-lowering` | `ECO_LOWERING_STATS_CSV=$WORK/r.csv R --report-lowering HelloRun.mlir` | 0; `grep -c '=== eco-run lowering stats ==='` on stderr = 1; stderr has `MLIR parse + verify`, `MLIR lowering pipeline`, `JIT link + load`, `Runtime start`, `eco-run: process start to guest main`, `eco-run: units lowered after main`, `eco-run: lazy pauses`; `filt_out` exactly the hello line; `r.csv` has rows `phase,eco-run: process start to guest main,` and `phase,eco-run: units,`; when `LAZY=1`: `csv_calls ... 'eco-run: units lowered before main'` < `csv_calls ... 'eco-run: units'` |
| `report-lowering-eager` | `ECO_LOWERING_STATS_CSV=$WORK/e.csv R --eager --report-lowering HelloRun.mlir` | 0; `csv_calls ... 'eco-run: units lowered after main'` = 0; `units lowered before main` calls = `units` calls; `eco-run: lazy pauses` calls = 0 |
| `report-lowering-exit` | `R --report-lowering ExitRun.mlir -- now 4` | 4; the title exactly once on stderr (printed by the `atexit` path) |
| `report-lowering-env` | `ECO_RUN_REPORT_LOWERING=1 R HelloRun.mlir` | 0; the title exactly once |
| `report-lowering-early-failure` | `R --report-lowering M/invalid_syntax.mlir` | 125; no title on stderr |
| `verbose` | `R --verbose HelloRun.mlir` | 0; stderr has lines starting `eco-run: preparing`, `eco-run: prepared`, `eco-run: guest main after`, `eco-run: lowered ` |
| `quiet` | `R HelloRun.mlir` | `filt_err` empty (nothing of `eco-run`'s own) |
| `http-server-kernel` (04 H4) | `ECO_TEST_PORT=<free> R HttpServerMethodsTest.mlir` | 0; `check_lines` of its `-- CHECK:` lines passes |

**Deep recursion.** The script bisects the native overflow depth `D` of `DeepRecursionRun.exe`
(64 MiB program thread) in log space: `lo=1000`, `hi=268435456` (not run; assumed to pass and to
overflow), then while `hi > lo * 5 / 4`: `mid=$(awk -v a=$lo -v b=$hi 'BEGIN { printf "%d",
sqrt(a * b) }')`, run the `.exe` with `mid`; status 0 sets `lo=mid`, a status above 128 sets
`hi=mid`, anything else is a FAIL. `D = lo`; about 6 runs. If `D` comes out as 1000 or `hi` stays
268435456, the case FAILs (the bounds were wrong). It prints `deep-recursion: native overflow
depth D, about <64 MiB / D> bytes per frame`. `eco-run` at `D/2` needs about 32 MiB of stack, four
times an 8 MiB default stack: it passes only on the 64 MiB program thread with JIT frames no more
than twice the size of AOT frames, and, lazily, only if lowering `bottom`'s unit does not use the
mutator's stack (M33d). If the unit plan puts `bottom` into `depth`'s unit, the case still passes
but does not exercise a lazy first call at depth; 08's own tests cover M33d precisely.

### Target and gate

Top-level `CMakeLists.txt`, after the `run-driver-cli-tests` block (`:1777-1789`):

```cmake
# run-eco-run-tests: the eco-run host's own checks (test/eco-run/run-eco-run-tests.sh,
# plans/eco-run-jit-03-host-binary.md). `full` runs it after the driver CLI checks.
set(_full_eco_run)
if(NOT WIN32 AND TARGET eco-run AND TARGET eco-boot-native)
    if(ECO_GC_STATS)
        set(_eco_run_stats 1)
    else()
        set(_eco_run_stats 0)
    endif()
    add_custom_target(run-eco-run-tests
        COMMAND sh ${CMAKE_SOURCE_DIR}/test/eco-run/run-eco-run-tests.sh
            ${CMAKE_SOURCE_DIR} ${CMAKE_BINARY_DIR} $<TARGET_FILE:eco-run>
            $<TARGET_FILE:eco-boot-native> ${NODE_EXECUTABLE} ${_eco_run_stats}
        DEPENDS eco-run eco-boot-native ecoc guida
        COMMENT "Running the eco-run host tests"
        USES_TERMINAL
    )
    set(_full_eco_run COMMAND ${CMAKE_COMMAND} --build ${CMAKE_BINARY_DIR} --target run-eco-run-tests)
endif()
```

and `${_full_eco_run}` after `${_full_driver_cli}` in `full` (`:1862`). (The script is POSIX `sh`;
on Windows the target is not defined, as for `run-driver-cli-tests`.)

### Suites that must stay green

`run-driver-cli-tests` and `eco-boot-native`'s title (step 1); `check-jit-symbols` (step 3);
`run-eco-run-tests` (step 4); the full gate on the user's explicit go only (it runs
`build/test/test`, `stress-test` and the quick `eco-run` leg of 06 once that exists).

## Acceptance criteria

- [ ] `cmake --build build --target eco-run` builds in the `build` preset; `eco-run` is in ALL.
- [ ] 04 H3: kernel counts 11 and 17, strong `eco_native_lower_and_link`, no `Eco_Kernel_` in the
      dynamic symbols, `check-jit-symbols` reports `eco-run: 0 shadowed`; `eco`'s link line
      unchanged on glibc.
- [ ] `run-eco-run-tests` prints no `FAIL` and exits 0, with `init-globals-order-*` (four),
      `exit-125-is-guest`, `late-lowering-failure`, `late-lowering-failure-eager`, `link-failure`,
      `mode-lazy`, `mode-eager-flag`, `mode-eager-env`, `delete-input`, `report-lowering`,
      `report-lowering-eager`, `report-lowering-exit`, `http-server-kernel`, `args-test`,
      `cache-switches-accepted`, `deep-recursion` and `gc-small-nursery` among the `PASS` lines.
- [ ] `gc-small-nursery` in the `build` preset (`ECO_GC_STATS` ON) saw `Minor GC cycles:` above 0.
- [ ] B-03 (step 5) prints `PASS`, or the plan stays `partial` with `remaining: "B-03: <line>"`.
- [ ] Step 6's size record exists.
- [ ] Step 7's Docker check passed (user), or the plan stays `partial` naming it.
- [ ] No source in `runtime/src/jit/` writes `eco_primitive_boxes_permitted`; no
      `--whole-archive`, `ENABLE_EXPORTS` or `-force_load` in `EcoRun.cmake`.
- [ ] `grep -n 'split\|parallel-opt' runtime/src/jit/EcoRunDriver.cpp` finds no option of that
      name.
- [ ] `;EcoRunHostContract;` row present with 6 fields.
- [ ] Front matter and the index's Part 4 row 03 updated (step 8 item 3).
- [ ] `/work/commit.txt` written, with no attribution trailer.

## Invariants and documentation

Read for this work: HEAP_020 (stack-map roots), HEAP_035 (CAF slots are JIT roots), HEAP_082
(`environmentConfig` is the one builder of the heap configuration), HEAP_099 `ProgramStartOrder`
(02), CGEN_102 `JitSymbolResolution` (04), HEAP_100 `StackMapSections` (07), CGEN_103
`ObjectFlavour`, CGEN_106 `JitLazyUnits` and HEAP_102 `JitLazyResolve` (08), REP_BOX_002, SYS_008.
No allocator, codegen pass or engine code changes here.

New row (M1: id SYS_009, row name `EcoRunHostContract`; six fields, no `;` inside a field; source
entries separated by `, `):

```
SYS_009;Runtime;EcoRunHostContract;enforced;ECO-RUN EXITS 125 WITH ONE LINE STARTING "eco-run: " ON STDERR FOR EVERY FAILURE IT DETECTS ITSELF, BEFORE OR AFTER THE GUEST'S main, AND ITS READY FILE HOLDS "ready\n" ONLY FROM JUST BEFORE main UNTIL SUCH A FAILURE (added 2026-12-15 via plans/eco-run-jit-03-host-binary.md). Before main: usage errors, an invalid heap configuration, an unreadable file, MLIR that does not parse or verify, a failing pipeline, symbols missing from the JIT table, a backend or link error of the stub object, the data unit or a start unit (every unit under --eager), a full code slab, LLVM fatal errors and bad-alloc reports, a malformed stack map and an unwritable ready file. After the guest started: a unit that fails to lower or link and an LLVM fatal error or bad-alloc report while a unit is lowered; the line names the function whose call requested the unit, the ready file is removed (or overwritten with "failed\n") first, and the process ends with _Exit(125) on the compile thread, so no atexit handler, GC statistics or lowering report runs. LLVM's fatal-error and bad-alloc handlers are eco-run's for the whole run. LLVM assertion failures and crashes are not detected: they end the process by their signal, never with 125. Otherwise eco-run exits with the guest's code or by the guest's signal. The run is lazy on Linux x86-64 unless --eager or ECO_JIT_EAGER=1, and eager on every other platform (--verbose prints "eco-run: lazy: off (platform)"). The guest's argv is the --program-name value (default the input path's stem) followed by every argument after the first --, set with eco_set_guest_argv before eco::runProgram, and System.applicationPath is eco-run's own path. eco-run never sets eco_primitive_boxes_permitted and never destroys its engine, the MLIR module or the input bytes before the process ends; the lowering report, when asked for, is printed once at exit after the engine stopped lowering, and only if main was entered;runtime/src/jit/EcoRunDriver.cpp, runtime/src/jit/eco_run_main.cpp, test/eco-run/run-eco-run-tests.sh
```

Documentation: `docs/eco-run.md` is 13's (it documents `--jit-threads`, `--eager`,
`ECO_JIT_EAGER` and the platform rule, contract row 13). Comments in step 8.

## Risks and fallbacks

| risk | how it shows | what to do |
|---|---|---|
| B-03 item 2 or 3 fails | `compare.py rules` FAIL; the lazy row's `llvm_backend_s` (start units) or `start_s` dominates | report the phase table to the master; the levers are 08's (unit cap `ECO_JIT_UNIT_MAX_OPS`, compile threads, start-unit size), not this host's; the plan stays `partial` |
| B-03 item 1 fails on Hello only | lazy slower than eager by tens of ms | look at the stub object and resolver setup cost in 08's sub-phases; report to the master |
| 08 does not turn an LLVM error diagnostic into a unit failure (N8) | `late-lowering-failure` exits 1 (LLVM's default) instead of 125 | a defect of 08 to fix there (a diagnostic handler on every unit's `LLVMContext`); the case stays red until then |
| `finishForExit` waits long at exit | a guest that exits while a unit is in flight takes up to one unit's lowering time longer to end | accepted: with one mutator thread no unit can be in flight at a normal exit (Current state); a long wait means a second mutator exists, which breaks that fact; report it |
| `_Exit(125)` on a mid-run failure loses buffered output of a kernel that buffers itself | missing last lines before the `eco-run:` line | stdout and stderr are unbuffered (`initProgramProcess`); a kernel-level buffer would show in `late-lowering-failure` only if `main` printed; accepted |
| JIT frames over twice AOT frames | `deep-recursion` fails while native passes | report the frame sizes; the test depth becomes `D/4` only with the master's agreement |
| `ElmKernel_Http`'s `curl_global_init` constructor runs in every `eco-run` process (`HttpExports.cpp:1017-1021`) | start-up cost (OpenSSL set-up) for guests without HTTP | accepted; B-03 includes it; 01's start-up session measures it |
| `__register_frame` binds to libgcc's instead of LLVM libunwind's | GC misses JIT frames: `init-globals-order` or `gc-small-nursery` fails | `eco::llvm_libunwind` comes from `EcoRuntimeStatic` (PUBLIC, `:678`); step 3's `nm` check |
| the transitive system libraries do not cover a link (a platform without curl's targets) | undefined `curl_*`/`SSL_*` at the `eco-run` link | add exactly the missing ones as `eco_apply_unified_link` does for that platform |
| a name of 08's interface differs from N1-N9 | step 2 does not compile | use 08's name; the behaviour of N1-N9 is what matters; report a missing behaviour to the master |
| `eco-run` in ALL slows builds | longer `cmake --build build` | measured cost: one link like `ecoc`'s, 1.2 s and under 1 GB |
| a package download fails now and then in the Docker smoke | step 7's `eco make` fails although nothing is wrong with `eco-run` | the three-attempt loop of step 7 (as `docker/static-build.Dockerfile:313-319`) |
| glibc malloc in lowering on glibc builds (M17) | lowering slower or larger than `eco-boot-native` (jemalloc); the module stays resident | accepted by M17 (confirmed, M31 U5); recorded in 01's and 08's memory measurements |

## Contract changes

1. **The lowering report is printed at exit, not from `beforeMain`** (M12 item 1, index 3.2,
   01's contract item 1). Phases before `main` are still recorded at `beforeMain`; the print and
   the CSV happen once at exit, only when `main` was entered. 01's harness must read the CSV after
   the process exits (it already does) and must not expect it for a run that failed before `main`.
2. **New reserved report rows** for 01 to adopt (exact spelling): `eco-run: process start to exit
   report`, `eco-run: functions`, `eco-run: units`, `eco-run: units lowered before main`,
   `eco-run: functions lowered before main`, `eco-run: units lowered after main`, `eco-run:
   functions lowered after main`, `eco-run: lazy pauses`, `eco-run: longest lazy pause`. They are
   not backend work (excluded from `llvm_backend_s`); counts are in the CSV's `calls` column.
3. **The ready file is withdrawn on a 125 after `main`** (removed, or overwritten with `failed\n`):
   that is how "the ready file tells such a 125 apart" (M33g). 06 treats "125 and no file holding
   exactly `ready\n`" as `eco-run`'s failure.
4. **Index 3.3:** the M33g row (`eco-run: cannot lower or link <function>: <error>`, 125, ready
   file withdrawn); LLVM fatal errors and bad-alloc reports are handled for the whole run, not
   only "during lowering and linking"; with a function name while a unit is lowered.
5. **Index 3.2:** the option list of contract 3.8 (`--jit-threads=<n>` 0..256, `--eager`;
   `--split` and `--parallel-opt` gone and rejected as unknown options), `ECO_JIT_EAGER=1`, and the
   `--verbose` mode lines of "Lazy and eager modes".
6. **Index 3.5, names of this plan:** `LoadedProgram`, `lowerAndLink`, `runLoadedProgram` become
   `eco::run::PreparedProgram`, `prepareProgram`, `runPreparedProgram`; new `eco::run::EagerReason`,
   `eagerReason`, `lazyVerifiedHere`, `kMaxJitThreads`, `Options::{jitThreads, eager,
   eagerFromEnvironment}` (no `splitCodegen`, `parallelOpt`); `eco::LoweringStats::recordTotal`;
   fixture `test/eco-run/mlir/late_lowering_failure.mlir`. Rows to remove from 03's ownership:
   `EcoJITOptions::verifyTranslation` and `objectCompiled` (gone with the IR path), and
   `eco::closedWorldPipelineOptions()` / `eco::runEcoToLLVMPipeline(...)` (now 08's: it lands first
   and contract 3.1 uses them; their text is the earlier 03 step 1, unchanged).
7. **B-03** is re-defined as in "Bound B-03 for a lazy engine" (01 evaluates; M14's 1.5 x
   `aot-serial` bound and its "03 turns off IR verification in `EcoJIT`" are withdrawn: the IR
   path is gone and unit lowering is 08's). A separate long-run rule (lazy `exit_s` <= 1.25 x
   eager on 01's long probe) is proposed for 01 to place.
8. **CGEN_081**: the earlier amendment by this plan (eco-run's JIT transformer and
   `finishReachability`) is withdrawn; reachability now runs in 08's up-front pipeline, and any
   amendment is 08's.
9. **What 08 must provide**: N1-N9 in "Uses from sub-plan 08", in particular `lateFailure` (N3),
   `lazyTotals` and `finishForExit` (N4-N6), `currentLoweringFunction` (N7), error diagnostics as
   unit failures (N8) and no loader-installed fatal handler (N9).

## Open questions for the master

1. **Names of 08's interface.** This plan uses the eager draft's names (`EcoProgramLoader`,
   `loadProgram`, `LoadOptions`, `LinkedProgram`, `stackMapsComplete`) plus `lateFailure`,
   `LazyTotals`, `lazyTotals`, `finishForExit`, `currentLoweringFunction`. Recommendation: 08
   adopts them or tells the master its names; step 2 then uses 08's. Assumed meanwhile: these.
2. **Where the platform rule lives.** Options: `eco-run`'s `lazyVerifiedHere()` (this plan), or
   an 08 query shared with `EcoRunner`. Recommendation: here, since M33c is a rule about `eco-run`;
   08's Mac step edits the one function. Assumed: here.
3. **B-03's thresholds** (5 % + 20 ms, 0.6, the AOT comparison) and the long-run rule (1.25):
   proposals; 01 owns them. Assumed: as written.
4. **No report on a mid-run 125.** A report would need the print to run while compile threads may
   still record (forbidden by `LoweringStats.h:122-124`) and after the mutator was parked.
   Recommendation: none, as now. Assumed: none.
5. **Version string.** `eco-run --version` shows `version.txt` plus `-dev` (or the override), not
   `eco`'s `-dev-<hash>[-dirty]`. Recommendation: accept now, unify in 13 (`cmake/EcoVersion.cmake`).
   Assumed: accepted.

## Requirements this plan places on later sub-plans (M29)

| plan | requirement |
|---|---|
| 05 | `eco run` passes `-O<n> --program-name=<p> (--cache-dir=<d> \| --no-cache) --delete-input <mlir> -- <args>`; never `--split` or `--parallel-opt` (unknown options, 125); `--jit-threads=<n>` and `--eager` only when 05's own options ask for them |
| 06 | 125 with no file holding exactly `ready\n` is `eco-run`'s failure, also after the guest started; the mid-run negative control may reuse `late_lowering_failure.mlir`; the eager leg passes `--eager` |
| 11 | the cache lives in `prepareProgram` (before `loadProgram`, and through 08's per-unit hooks); a cache writer must not delay `finishRun`; cache sub-phases go under `JIT link + load` |
| 13 | documents `--jit-threads`, `--eager`, `ECO_JIT_EAGER`, the platform rule and the exit report; installs its crash reporter in `runTool` after `initProgramProcess()` and again after `installExitStatistics()` |
| 14 | adds its private unwinder to `eco-run`'s link line in `EcoRun.cmake` |
