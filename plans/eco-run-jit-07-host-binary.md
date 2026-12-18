---
status: partial
updated: 2026-12-18
remaining: "B-07: FAIL on bench/list, eco-run to main 1.310 s > bar 0.985 s (dev), 1.590 s > 1.203 s (optimized) (levers 05's and M17's); T-05 FAIL (run time geomean 1.311, lowering 1.70 dev / 1.25 optimized; levers 05, 08, 11, 12); LZ-S hello/run FAIL at T = 8 (1.24 / 1.25); step 5.1 and every compiler row (bootstrap); step 7's static musl Docker check (user); full gate on the user's go"
---

# `eco run` JIT 07: the `eco-run` host binary

Part of the series indexed in `plans/eco-run-jit.md`. The lazy-round contract (M33, the
master's `CONTRACT-LAZY.md` of 2026-12-15) and master rulings M1, M5, M6, M7, M9, M12, M15, M16,
M17 (confirmed by the user, M31 U5), M19, M22, M23, M24, M29, M30, M31 U2, M32, M34 and M35 apply
here. Implementation order (M34): 01, 02, 03, 04, 05, **06, then this plan**, then 08, 09, 10,
11, 12, 13, 14, 15. This plan builds `eco-run` directly on sub-plan 05's lazy engine, with 06's
speculation already in it. It conforms to 02's "Final API", to 03's hand-over H1-H6, to 05's
final names (05 Design 12) and to 06's requirements, as listed in "Depends on / provides"; it
provides what 01, 09, 10, 13 and 15 use.

**Reconciliation (2026-12-15, after 05's revision and 06).** Every name of 05 is now 05's final
one (the table N1-N9 maps them); the EcoJIT is `linked.engine->jit()`. The bound B-07 proposed
here is withdrawn: 01 owns B-07, T-05, LZ-S and LZ-L (M35a), and this plan cites them. The
late-failure fixture is 05's `test/codegen/jit_lazy_late_failure.mlir` (M35b); this plan's own
fixture is gone. On a failure after `main` the ready file is rewritten to `failed\n` and deleted
only if the rewrite fails (M35c). `beforeMain` no longer echoes session errors (05's failure text
carries them, 03 open question 3). 06's `--speculate=off|plan` (`refs` only if 06's step 11 keeps
it), its `--verbose` lines and its five report rows are added; the LLVM fatal-error and bad-alloc
handlers call 06's `absorbSpeculativeFatal` first, so a fatal error on a speculative job parks
that compile thread and the run continues (06 Design 8, M35s); there is no ` (speculative)` tag.
Step 5 applies 06's SP-1 to SP-4 (and SP-2) to the compiler through 01's `compare.py`. 01's six
new report rows are printed. `markMainStarted` is called in `beforeMain`, `finishForExit` on every
exit path. `kMaxJitThreads` = 256; the automatic count is `min(Elm::gc::availableCpus(),
kDefaultJitThreadsCap)` (05's rule as 06 Design 6 changes it; M35f).

**Changes in the lazy rewrite (2026-12-15).** The user decided that the JIT must lower lazily,
on the first call of each function (M32 U8). The earlier text of this plan built `eco-run` as an
eager walking skeleton on today's `EcoJIT` IR path, before 05. That skeleton is gone: 05 now lands
first and is `eco-run`'s first and only engine. What changed here: `eco-run` hands the MLIR bytes
to 05's loader and keeps the buffer, the MLIR context and the LLVM-dialect module alive for the
whole run (M5, contract 3.1); the command line has `--jit-threads=<n>` and `--eager` instead of
`--split` and `--parallel-opt`, and the platform rule M33c; a lowering or link failure after the
guest started is a 125 too (M33g), with the ready file marked failed; LLVM's fatal-error handlers stay
installed for the whole run; the lowering report is printed at exit, with the run's lazy totals;
the bounds are 01's (M35a). The shared pipeline helpers
(`closedWorldPipelineOptions`, `runEcoToLLVMPipeline`) and the `EcoJITOptions` fields
`verifyTranslation` and `objectCompiled` are no longer this plan's (the first moves to 05, which
lands first and uses it in contract 3.1; the second dies with the IR path). The binary, its CMake
recipe, the static musl link, the malloc, the size record, the Docker check, the exit-status
table, the test script, Windows and macOS are kept.

## Goal

When this plan is done, the build has a new executable, `eco-run`:

```
eco-run [options] <program.mlir> [-- guest-arg ...]
```

It reads a whole-program eco MLIR file (text or bytecode) into private memory once, hands the
bytes to sub-plan 05's loader, which parses them, runs the closed-world MLIR pipeline, plans the
lazy units, links the stub block (the stub object of contract 3.4, made as bytes by 05), the data
unit, the start-up units (those of `__eco_init_globals` and `eco_main`) and the pinned units
("prepare the lazy program", contract 3.1), and then runs the guest through sub-plan
02's `eco::runProgram` on the 64 MiB program thread. Every other unit is lowered on its first
call, on 05's compile threads. The buffer, the MLIR context and the module live until the
process ends. `eco-run` exits with the guest's exit code; or with 125 and one `eco-run: ` line
for every failure it detects itself, before the guest's `main` or after it (M33g); or by the
signal of a crash. `--speculate=off|plan` selects 06's speculation policy. With
`--report-lowering` it prints the lowering report at exit. It is built
for every configuration that builds the MLIR half of the runtime, static musl included. It has its
own test script.

Non-goals (each belongs to another sub-plan):

- The lazy engine itself: the unit plan, stubs, slots, the resolver, the data unit, compile
  threads, publishing, the code slab (05), and speculation (06). This plan only drives them.
- The `eco run` command in `eco` (09). The corpus parity gate (10): the tests here compare a
  handful of programs with their native executables, no more.
- JITLink, TLS fast paths (11, 12). The object cache (13): `--cache-dir` and `--no-cache` are
  accepted and ignored here (M9). Tiering (14, measurement and design only). Speculation's
  design and its Bench defaults (06; this plan adds the option and re-checks the defaults on the
  compiler, step 5).
- The frame-record GC walk and the registration of JIT code with `JitCode` (08, after this plan;
  until then the GC walk over JIT frames uses today's path, M33b, M34).
- A crash reporter (15, M24). Until 15 adds one, `eco-run` installs no crash handler of its own;
  a crash signal ends the process by that signal, before and after 15.
- The Windows switch: the CMake option `ECO_RUN_WINDOWS` (default ON, M31 U2) and the refusal of
  a build with it OFF are sub-plan 09's (M30); 15 ships `eco-run.exe` in the Windows bundle and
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

How `eco-run` meets 02's contract with 07 (items 1-7):

| 02 item | `eco-run` |
|---|---|
| 1 | `initProgramProcess()` is the first call in `main`; `installExitStatistics()` only after `prepareProgram` succeeded, immediately before `runProgram` |
| 2 | `eco_set_guest_argv` before `runProgram`, from a local vector (02 copies it) |
| 3 | `prepareProgram` returns only after 05 linked the stub block, the data unit, the start-up units (of `__eco_init_globals` and `eco_main`) and the pinned units (every unit under `--eager`), each with its stack-map section added; `installStackMap` only asks the engine whether it is ready (`LinkedProgram::stackMapsComplete()`) |
| 4 | module initializers of the up-front objects ran inside 05's `loadProgram`, before `runProgram` |
| 5 | `newThread = true`, `honourExitMajorGc = true`; `callMain` calls `eco_main` (its stub's address) directly as `int64_t (*)()` |
| 6 | every status other than `Ran` gives `eco-run: <reason>` and 125; on Windows the process ends with `eco_terminate_process(status)` |
| 7 | the heap configuration is validated on the main thread with `Elm::Allocator::environmentConfig` before anything is read (125 if it throws) |

### Uses from sub-plan 03

- CMake static library `EcoJitSymbols` (`runtime/src/jit/symbols/CMakeLists.txt`): the generated
  table; linking it pulls every runtime-callable kernel member. No whole-archive, no exported
  symbols, no `dlsym` (CGEN_102 `JitSymbolResolution`).
- `eco::registerRuntimeSymbols(eco::EcoJIT &)` with its pre-check over every external
  declaration of the up-front module (`eco::externalDeclarationNames`; called inside 05's loader;
  its failure reaches this plan as `LoweringStage::Symbols`). 03's per-unit check runs inside 05's
  link of a unit; after `main` its failure arrives through `lateFailure` with the session errors
  appended (03's `appendSessionErrors`, 05 Design 9 step 2).
- The `check-jit-symbols` target, whose host list this plan extends with `eco-run`.

03's H1-H6 are adopted: H1 in step 3 (link line, musl allocator function, `check-jit-symbols`),
H2 in step 2, **without the echo**: 03's open question 3 recommends (a), and 05's failure text
already carries the captured session errors, so `beforeMain` does not call
`echoSessionErrors("eco-run: ")` (a second `eco-run: JIT session error: ...` line would break
"one line" of M33g); the error paths are inside 05's loader and mapped in "Exit status". H3 in
step 3's check, H4 in step 4 (cases `link-failure` and `http-server-kernel`), H5 in step 6, H6 in
step 7. `EcoJIT::echoSessionErrors` stays 03's debugging aid; `eco-run` never calls it.

### Uses from sub-plan 05 (final names, 05 Design 12)

05 lands before this plan (M34) and its names are final (05's revision of 2026-12-15). The needs
N1-N9 of the lazy rewrite are kept as labels; the third column is 05's name for each.

| # | need | 05's final name (header) | used in |
|---|---|---|---|
| N1 | the loader library | CMake static library `EcoProgramLoader` (05 step 3: in `runtime/src/codegen/CMakeLists.txt` after `EcoNativeDriverStatic`, inside the same `if`; it links `EcoNativeDriverStatic`, `EcoJitSymbols`, `LLVMOrcJIT`), header `runtime/src/jit/EcoProgramLoader.h`; built wherever `EcoNativeDriverStatic` is (glibc, static musl, macOS, Windows); holds no runtime | step 3 |
| N2 | prepare the program, contract 3.1 | `llvm::Expected<eco::jit::LinkedProgram> eco::jit::loadProgram(std::unique_ptr<llvm::MemoryBuffer> mlir, const eco::jit::LoadOptions &)` (05 Design 2 steps 1-8: parse and verify, `runEcoToLLVMPipeline` with `closedWorldPipelineOptions()`, unit plan, 03's up-front check, stub block, data unit, start-up and pinned units; every unit when eager). The returned program owns the buffer, the `MLIRContext` and the module for the run (05 Design 12). Errors: `eco::LoweringError` (an `llvm::ErrorInfo` with `stage` and `text`; step 2 writes `e.stage()` and `e.text()`, adjust to fields if 05 lands them as such) with `eco::LoweringStage { Parse, Pipeline, Plan, Symbols, Backend, Link }` (`EcoObjectLowering.h`, 05 step 2); a `Backend` or `Link` text of a unit names the unit's function; a full code slab names `ECO_RUN_CODE_SLAB_MB` | step 2 `prepareProgram` |
| N3 | load options | `eco::jit::LoadOptions` fields used: `optLevel`, `jitThreads` (0..256, 0 automatic), `eager`, `closedWorld` (true), `verbose`, `stats`, `lateFailure` (`eco::jit::LateFailure` = `std::function<void(llvm::StringRef function, llvm::StringRef error)>`, `EcoLazyEngine.h`), `epochMonotonicNs`; plus 06's `speculate` (`SpeculatePolicy`). `fatalPrefix` keeps its default `"eco-run: "`; `engine`, `compileThreadHooks` and `unitCache` keep their defaults (15 and 13 set them in their own steps). `lateFailure` runs on a compile thread, the requesting mutator parked, nothing of the unit published (05 Design 14); it must flush stdio before `_Exit` | step 2 |
| N4 | the linked program | `eco::jit::LinkedProgram { std::unique_ptr<LazyEngine> engine; int64_t (*entry)(); void (*initGlobals)(); bool lazy; unsigned compileThreads; lazyTotals(); stackMapsComplete(); finishForExit(); }`. `engine` is the **lazy engine**; the `EcoJIT` is `linked.engine->jit()`. `linked.stackMapsComplete()` is the ready check (call it on the mutator). `linked.engine->markMainStarted()` marks `main` (05 Design 12; 06 starts speculation there) | steps 2, 4 |
| N5 | quiet engine at exit | `LinkedProgram::finishForExit()` = `LazyEngine::finishForExit()` = `UnitScheduler::finishForExit()`: idempotent, from any thread; returns once nothing is in flight (with 06: speculative jobs cancelled at their next cancellation point); afterwards nothing is lowered, linked or recorded, so `LoweringStats::print` may run (`LoweringStats.h:122-124`) | step 2 `finishRun` |
| N6 | totals | `eco::jit::LazyTotals` (`EcoUnitScheduler.h`): `functions`, `units`, `unitsLowered`, `functionsLowered`, `unitTime`, `opsPlanned`, `opsLoweredBeforeMain`, `opsLoweredAfterMain`, `pauses`, `pausesBeforeMain`, `pauseTotal`, `pauseTotalBeforeMain`, `pauseMax` (durations are `std::chrono::steady_clock::duration`); 06 adds `policy`, `specThreads`, `specLowered`, `specUsed`, `specFailed`, `specFatal`, `specCancelled`, `specNs`, `specUnusedNs`, `heldPeakBytes`, `exitWaitNs` (06 Design 13). "Before main" in 05's fields means before `markMainStarted` | step 2 report rows |
| N7 | the requesting function on a compile thread | `llvm::StringRef eco::jit::currentLoweringFunction()` (`EcoLazyEngine.h`; thread-local; the head for start-up, pinned, eager and speculative units); 06 adds `eco::jit::currentLoweringReason()` (`LowerReason { Start, Eager, Demand, Speculative }`, `EcoJITTypes.h`; set before `unitBegins`) and `void eco::jit::absorbSpeculativeFatal(const char *reason)` (`EcoLazyEngine.h`: on a compile thread running a speculative job it marks the unit speculation-failed, parks the thread for ever and never returns; elsewhere it returns) | step 2 `fatalLlvmError` |
| N8 | LLVM and MLIR error diagnostics become unit failures | 05 Design 12 "Diagnostics": an MLIR handler on the engine's context and a `DS_Error`-recording handler on each unit's `LLVMContext` (no code in `runtime/src` installs one today, Current state) | case `late-lowering-failure` |
| N9 | the host owns the fatal handlers | 05 Design 12: "05 installs no `llvm::install_fatal_error_handler` or bad-alloc handler: the host owns those" (one process-wide handler, `ErrorHandling.h:27-43`). 06 adds `eco::jit::installDefaultFatalHandlers(llvm::StringRef prefix)` for 05's hosts (`EcoRunner`, `ecoc -emit=jit`, 06 step 6). `eco-run` does not call it: it installs its own `fatalLlvmError` (step 2), which does what 06's default does (`absorbSpeculativeFatal` first, then the one-line message, flush, `_Exit(125)`) and also marks the ready file failed | step 2 `runTool` |
| - | the platform rule (M33c) | `llvm::StringRef eco::jit::lazyUnsupportedReason()` (empty on Linux x86-64, `"platform"` elsewhere; `loadProgram` then runs eager by itself); 05's Mac step edits that function | step 2 `lazyVerifiedHere` |
| - | the automatic compile-thread count | `eco::jit::kDefaultJitThreadsCap` (`EcoUnitScheduler.h`; 8 in 05, 06 sets it by SP-2, M35f): 0 means `min(Elm::gc::availableCpus(), kDefaultJitThreadsCap)`, at least 1 (`availableCpus()` is the affinity mask lowered to the cgroup quota, `GCHelperPool.hpp:510-516`; 06 Design 6 replaces 05's `hardware_concurrency()`) | step 2 `usageText` |
| - | the late-failure fixture | `test/codegen/jit_lazy_late_failure.mlir` (05, M35b): `main` calls, from a block not certain to run, a function whose `llvm.inline_asm` is not a valid instruction | cases `late-lowering-failure*` |

`eco-run` reads `ECO_JIT_EAGER` itself only to name the reason in its `--verbose` line; 05's
loader honours the variable too, with the same result. `eco::closedWorldPipelineOptions()` and
`eco::runEcoToLLVMPipeline(...)` are created by 05 (`EcoPipeline.h`) and used inside
`loadProgram`; this plan neither creates nor calls them. `--verbose` sets `LoadOptions::verbose`;
05's loader prints `eco-run: pinned units: <k>` when `k > 0` (05 Design 8, with `fatalPrefix`).
If the landed loader does not print it, step 2 adds `unsigned pinnedUnits` to `LinkedProgram` (an
edit of 05's code made in this plan's step, M29) and `runTool` prints the line after
`eco-run: prepared`.

### Uses from sub-plan 06 (its "Requirements on later plans", row 07)

- `eco::jit::SpeculatePolicy { Default, Off, Plan, Refs }` and `parseSpeculatePolicy(std::string_view,
  SpeculatePolicy &)` (`EcoJITTypes.h`); `LoadOptions::speculate`; the resolved policy in
  `LazyTotals::policy` (0 off, 1 plan, 2 refs) and `specThreads`. The accepted values are `off`
  and `plan`; `refs` is accepted only if 06's step 11 keeps it (06 Design 5; the option table,
  `parseCommandLine` and the tests then add it back).
- `ECO_RUN_SPECULATE=off|plan` (run-only, M23), read by `loadProgram` when the option gives no
  policy; any other value is a start-up error with the text `ECO_RUN_SPECULATE: expected off or
  plan, got '<v>'` (06 Design 11; `off, plan or refs` while `refs` exists). `eco-run` checks the
  variable itself in `parseCommandLine` with the same text, so the message is not lost behind the
  `Pipeline` stage.
- `eco_set_before_exit_hook` (06 step 1): `System.exit` and `eco_terminate_process` call
  `finishForExit` before `std::exit`. `eco-run` sets no hook itself; the engine does (06 Design 9).
- `eco::jit::absorbSpeculativeFatal(reason)` (06 Design 8): the first statement of `eco-run`'s
  fatal-error and bad-alloc handler. A speculative job's fatal error never reaches `eco-run`'s
  message: the thread parks, the unit is lowered again on its first call by thread 0, and only a
  failure there ends the run (125). No handler path calls `exit`.
- `Elm::gc::availableCpus()` for the automatic thread count (06 Design 6, done by 06's step 4 in
  05's loader; `eco-run` only prints the result).
- The five report rows of 06 Design 13, the `--verbose` lines of 06's requirement (Speculation,
  below), and the compiler sessions of step 5: SP-1, SP-3 and SP-4 with `compare.py rules
  --sp-off/--sp-plan[/--sp-refs]`, SP-2 with `--sp-threads` on `compiler/self` (01 owns the rules,
  M35a, M35r), and LZ-L and LZ-S on the compiler with the defaults.

### Uses from sub-plan 01

The lowering report contract (M12, 01 "The lowering report": items 1-8, the 16 reserved
`eco-run: ` rows of item 4 of which ten were proposed here, plus 06's five, M35m); the rules B-07,
T-05, LZ-S and LZ-L (01 owns every numeric rule, M35a; 01 "Rules" table); the sessions of 01's
step 10 row 07 (`startup.py`, `peak.sh`, `compare.py rules`); and the history folder
`local-dev/bench-run-history/` (step 6 writes the size record there).

### Provides to later sub-plans

| item | form | used by |
|---|---|---|
| `eco-run` executable | CMake target `eco-run`, in ALL; `$<TARGET_FILE:eco-run>`, in the `build` tree `build/runtime/src/codegen/eco-run` | 01, 09, 10, 15 |
| command line | "Command line" below (contract 3.8): options only as `--name=value`, `-O0`..`-O3`, flags; last occurrence wins; first `--` ends options | 01, 09, 10 |
| modes | lazy by default; `--eager` or `ECO_JIT_EAGER=1`; forced eager off Linux x86-64 (M33c), with the `--verbose` line `eco-run: lazy: off (platform)`; speculation `--speculate=off\|plan` or `ECO_RUN_SPECULATE` (06), `--verbose` lines `eco-run: speculate: ...` | 01, 10, 15 |
| exit status | guest's code; 125 with `eco-run: ` on stderr for every failure `eco-run` detects, before or after `main` (M33g) | 09, 10 |
| ready file | `--ready-file=<path>` holds `ready\n`, written by `beforeMain` (its last observable action; only `markMainStarted` follows), and rewritten to `failed\n` if `eco-run` fails after that (deleted only if the rewrite fails, M35c) | 10 |
| lowering report | `--report-lowering` or `ECO_RUN_REPORT_LOWERING=1`: printed at exit on stderr, title `eco-run lowering stats`, CSV through `ECO_LOWERING_STATS_CSV`; every `eco-run: ` row 01 reserves (16) and 06's five | 01, 11, 13, 15 |
| report helpers | `static eco::LoweringStats::Clock::time_point eco::LoweringStats::processEpoch()`; `void eco::LoweringStats::print(llvm::raw_ostream &os, llvm::StringRef title) const`; `void eco::LoweringStats::recordTotal(llvm::StringRef name, Duration total, uint64_t count)` | 01 (reads what they feed), 13, 15 |
| driver library | CMake static library `EcoRunDriver` (`EcoRunDriver.cpp`) | 13, 15 |
| driver API | `runtime/src/jit/EcoRunDriver.h`, namespace `eco::run` (LLVM-free header, below) | 11, 12, 13, 15 |
| link recipe | `runtime/src/jit/EcoRun.cmake`; `cmake/EcoMuslAllocator.cmake` with `eco_link_musl_memfuncs_and_allocator(target)` | 13, 15, 08 |
| tests | `test/eco-run/`, CMake target `run-eco-run-tests`, run by `full` | 10 relies on; 11, 12, 13, 15 extend |

Later plans change what this plan creates, each in its own steps (M29), and nothing here forbids
it. Known edits: 08 adds its private unwinder to `eco-run`'s link line (`target_link_libraries(eco-run
PRIVATE eco::private_unwind)` in `EcoRun.cmake`, 08 step 4); 11 and 12 add `--verbose`
lines and cases; 13 puts the cache into `prepareProgram` (`--cache-dir`, `--no-cache` get
meaning), `runTool`, `EcoRun.cmake` and the test script (its `cache-switches` case replaces
`cache-switches-accepted`; its writer never delays `finishRun`); 15 replaces the version computation, installs its crash reporter in
`runTool`, renames or adds report rows and adds tooling and cases. The parts that are
`eco-run`-only (command line, version text, heap-configuration check, mode and platform rule,
hooks, ready file, report, failure paths, status mapping) stay in `EcoRunDriver.cpp`, never in
05's shared loader.

## Current state (verified 2026-12-15)

The tree today is before 01, 02, 03, 04, 05 and 06; this plan lands after all six. What those plans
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
  program thread (`system-kernel/src/eco-system/System/System.cpp:284-297`), so `atexit`
  handlers run there. `eco_terminate_process` flushes and calls `std::exit` on POSIX and
  `TerminateProcess` on Windows, which skips `atexit` handlers
  (`runtime/src/allocator/RuntimeExports.cpp:3246-3258`).
- A program has one mutator thread: `Allocator::initThread()` is called only by the program
  starts (`eco_entry.cpp:148`, `runtime/src/embed/eco_embed.cpp:226`,
  `runtime/src/codegen/EcoRunner.cpp:250`, `runtime/src/codegen/ecoc.cpp:424`) and lazily by
  `getRootSetSlow` (`runtime/src/allocator/Allocator.cpp:403-407`). So at exit no other mutator can
  be parked in 05's resolver.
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
  source, not in this tree: **UNVERIFIED** here; 05 installs its own `DS_Error` handler per unit
  (N8), and step 4's `late-lowering-failure` case shows the result on the real engine.
- `MemoryBuffer::getFile(Filename, IsText, RequiresNullTerminator, IsVolatile, Alignment)`
  (`MemoryBuffer.h:92-101`). With `IsVolatile` LLVM reads the file instead of mapping it (its
  `shouldUseMmap`, library source: **UNVERIFIED** here; the `delete-input` cases prove that the
  bytes stay valid after the file is deleted).
- `eco::initializeLLVMNativeTarget()` is idempotent (`runtime/src/codegen/EcoNativeDriver.cpp:440-449`).
  `EcoNativeDriver.cpp` keeps the GC strategy in any binary that links it (`:83-89`) and defines
  the strong `eco_native_lower_and_link` (`:1486`).
- The late-failure fixture `test/codegen/jit_lazy_late_failure.mlir` does not exist today; 05
  creates it (05 step 12, Design 14). This plan reuses it and writes no fixture of its own for
  that case (M35b). `ecoc` sets `eco_primitive_boxes_permitted` for hand-written MLIR and
  `eco-run` does not (above), so the fixture must not box a primitive (REP_BOX_002); step 4
  checks it once under `eco-run`.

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
  (`elm-kernel/src/http/HttpExports.cpp:1017-1021`); the table pulls it into every JIT host.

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
  parseCommandLine                       usage error (and a bad ECO_RUN_SPECULATE) -> "eco-run: ...", 125
  --help / --version                     print to stdout, 0
  heap configuration check               throws -> 125
  install LLVM fatal-error and bad-alloc handlers (for the whole run)
  prepareProgram                         (main thread)
    read the file into memory once (M5) ; --delete-input: delete it now
    eco::jit::loadProgram(buffer, LoadOptions{level, jitThreads, eager, speculate, stats,
                                              lateFailure, epochMonotonicNs})
      05: parse + verify, pipeline, unit plan, stub block, data unit,
          start-up and pinned units (every unit when eager); 06 resolves the policy
    any error -> "eco-run: ...", 125
  --verbose: "eco-run: speculate: ..." (from lazyTotals().policy)
  eco_set_guest_argv(program-name + guest args)
  eco::installExitStatistics(); std::atexit(atExit)
  eco::runProgram(hooks)                 64 MiB thread:
    installStackMap: the engine's ready check (sections were added per unit)
    __eco_init_globals (lazy units may be lowered here), effect managers
    beforeMain: totals snapshot, report rows, ready file, engine->markMainStarted()
                                         (06: speculation starts on threads 1..S)
    callMain: eco_main()                 lazy units lowered on first call (05)
      a unit fails -> lateFailure: ready file -> "failed\n", "eco-run: ...", flush, _Exit(125)
      System.exit / eco_terminate_process -> 06's before-exit hook: finishForExit()
  finishRun: linked.finishForExit(); report at exit (once; also from atExit)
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
   other the same way, and so do `--optimize` and `-O0`..`-O3` (2026-12-18).
5. `--help`/`-h` and `--version` act when reached: print to stdout, exit 0.
6. Any error: `eco-run: <message>` and `eco-run: try 'eco-run --help'` on stderr, exit 125.
7. There is no `--split`, `--parallel-opt`, `--tier` or `--lazy`: they are unknown options.

| option | value | field | effect |
|---|---|---|---|
| `-O0`..`-O3` | digit | `optLevel` (0; 2 until 2026-12-18) | level of every unit (IR optimiser and code generation, 05) |
| `--optimize` | | `optLevel` = 2 | `eco`'s optimized level (added 2026-12-18, plans/eco-run-jit-09-cli.md "eco-run's default level") |
| `--jit-threads=<n>` | decimal, 0..256 (`kMaxJitThreads`) | `jitThreads` (0) | compile threads; 0 automatic: `min(Elm::gc::availableCpus(), kDefaultJitThreadsCap)`, at least 1 (05's rule with 06's CPU count; the cap is 05's constant, set by 06's SP-2, M35f); the effective count is printed under `--verbose` |
| `--eager` | | `eager` | lower and link every unit before `main` (control mode, M33a); speculation off |
| `--speculate=<p>` | `off` or `plan` (`refs` only if 06's step 11 keeps it) | `speculate` (empty: 06's default, `plan`; `refs` since 2026-12-17, U10) | 06's policy; resolved to off when eager or with one compile thread (06 Design 11) |
| `--program-name=<s>` | non-empty | `programName` | guest `argv[0]`; default: the input path's stem |
| `--cache-dir=<dir>` | non-empty | `cacheDir`, clears `noCache` | none until 13 (M9) |
| `--no-cache` | | `noCache`, clears `cacheDir` | none until 13 (M9) |
| `--delete-input` | | `deleteInput` | delete the input right after it is read (M5) |
| `--ready-file=<p>` | non-empty | `readyFile` | `ready\n` written just before `main`; rewritten to `failed\n` on a later failure of `eco-run` |
| `--report-lowering` | | `reportLowering` | the report at exit; also when `ECO_RUN_REPORT_LOWERING` is exactly `1` |
| `--verbose` | | `verbose` | progress lines `eco-run: ...` on stderr |
| `--version` | | | `eco-run <version>` and `LLVM <LLVM_VERSION_STRING>`, exit 0 |
| `--help`, `-h` | | | usage text, exit 0 |

Environment read by `parseCommandLine`: `ECO_RUN_REPORT_LOWERING` (exactly `1`: as
`--report-lowering`), `ECO_JIT_EAGER` (exactly `1`: as `--eager`; the name is 05's, contract
3.8) and `ECO_RUN_SPECULATE` (06's; only checked here: set to anything but `off` or `plan` it is
a usage error with 06's text `ECO_RUN_SPECULATE: expected off or plan, got '<v>'`; the value itself is applied by 05's loader when `--speculate` is absent). Decimal values
are parsed with `std::from_chars` over the whole value (no sign, no spaces, no trailing
characters). 256 (`kMaxJitThreads`) is the range 05 accepts (M35f); anything above is a usage
error. The
rules match the argv 10 builds (`<eco-run> -O<0|2> --program-name=<P> --ready-file=<R>
[forwarded flags] <mlir>`) and the one 09 will build (requirement on 09 below). Without
`--verbose` or a report, `eco-run` writes nothing of its own on stdout or stderr on success.

### Lazy and eager modes (M33a, M33c)

| situation | mode | `--verbose` line |
|---|---|---|
| Linux x86-64 (glibc or static musl), no `--eager`, `ECO_JIT_EAGER` not `1` | lazy | `eco-run: lazy: on` |
| Linux x86-64 with `--eager` | eager | `eco-run: lazy: off (--eager)` |
| Linux x86-64 with `ECO_JIT_EAGER=1` and no `--eager` | eager | `eco-run: lazy: off (ECO_JIT_EAGER=1)` |
| any other platform (macOS arm64, Windows, Linux on another CPU) | eager, whatever the options | `eco-run: lazy: off (platform)` |

The platform rule is 05's: `lazyVerifiedHere()` in `EcoRunDriver.cpp` returns
`eco::jit::lazyUnsupportedReason().empty()` (empty only on Linux x86-64), and on any other platform
05's `loadProgram` runs eager by itself whatever `LoadOptions::eager` says. On macOS arm64 05
writes the resolver, but the run stays eager until 05's "needs a Mac" step passes; that step edits
05's function and nothing here. On Windows no Win64 resolver exists in this series (M33c). The
platform reason wins over the others in the message.

**Speculation (06).** After `prepareProgram`, with `--verbose`, `runTool` prints one line from the
resolved policy (`lazyTotals().policy`: 0 off, 1 plan, 2 refs) and the reason when it is off (06's
requirement on 07):

| situation | `--verbose` line |
|---|---|
| eager by the platform rule | `eco-run: speculate: off (platform)` |
| eager by `--eager` or `ECO_JIT_EAGER=1` | `eco-run: speculate: off (eager)` |
| lazy, one compile thread (`compileThreads < 2`) | `eco-run: speculate: off (one compile thread)` |
| lazy, policy off (`--speculate=off` or `ECO_RUN_SPECULATE=off`) | `eco-run: speculate: off` |
| lazy, policy `plan` (06's default until 2026-12-17) | `eco-run: speculate: plan` (`eco-run: speculate: refs` only while `refs` exists; `refs` is the default since 2026-12-17, U10) |

Speculation itself starts at `markMainStarted`, which `beforeMain` calls last (06 Design 4). At
exit, with `--verbose`, `finishRun` prints `eco-run: speculative lowering failed for <k> units
(lowered on first call)` when `k = specFailed + specFatal` is above 0 (06's requirement on 07; the
only place an absorbed failure is visible besides the unit log, 06 open question 2).

### Exit status (M33g, SYS_009)

| situation | status | stderr |
|---|---|---|
| guest ran and returned | `ProgramResult::exitCode` | guest's own |
| guest called `exit(n)` | `n` | guest's own (the report, if asked, at exit) |
| guest crashed, or a crash in `eco-run` at any time | killed by that signal (M24) | as the signal's default (15 adds a report) |
| LLVM assertion failure during lowering, before or after `main` | `SIGABRT` | LLVM's assertion text |
| bad arguments, or `ECO_RUN_SPECULATE` not `off` or `plan` | 125 | `eco-run: ...` |
| invalid heap configuration | 125 | `eco-run: invalid heap configuration: <what()>` |
| unreadable file | 125 | `eco-run: cannot read <path>: <message>` |
| `LoweringStage::Parse` | 125 | MLIR diagnostics, then `eco-run: cannot load <path>` |
| `LoweringStage::Pipeline` | 125 | pass diagnostics, then `eco-run: lowering failed`, followed by `: <05's text>` when the error carries a text |
| `LoweringStage::Plan` (the unit plan, for example a malformed `ECO_JIT_UNIT_MAX_OPS`) | 125 | `eco-run: <05's text>` (names the variable) |
| `LoweringStage::Symbols` (03's pre-check over every external declaration) | 125 | `eco-run: Failed to register runtime symbols: <03's text naming every missing symbol>` |
| `LoweringStage::Backend` or `Link` before `main` (start-up and pinned units, the stub block, the data unit, every unit under `--eager`, a full code slab) | 125 | `eco-run: <05's text>` (names the unit's function, or `ECO_RUN_CODE_SLAB_MB`; a link text carries the ORC session errors, 03's `appendSessionErrors`) |
| LLVM `report_fatal_error` or bad-alloc report, not while a unit is lowered | 125 | `eco-run: LLVM error: <reason>` |
| `ProgramStatus::StackMapFailed` (the engine is not ready) | 125 | `eco-run: invalid stack map` |
| `ProgramStatus::BeforeMainFailed` | 125 | `eco-run: cannot write <ready file>: <strerror>` |
| `ProgramStatus::BadHooks`, `MainFailed` | 125 | `eco-run: internal error: <status name>` |
| **a unit requested after `prepareProgram` returned fails to lower or link** (from `__eco_init_globals`, effect-manager registration or the guest's code), a full code slab included (`lateFailure`, N3) | 125 | `eco-run: cannot lower or link <function>: <error>` |
| **LLVM fatal error or bad-alloc report while a unit is lowered** on demand, at start-up or eagerly (before or after `main`) | 125 | `eco-run: cannot lower or link <function>: LLVM error: <reason>` |
| LLVM fatal error or bad-alloc report in a **speculative job** (06 Design 8, M35s) | none: the run continues | nothing: `absorbSpeculativeFatal` marks the unit speculation-failed and parks that compile thread for ever; the unit is lowered again on its first call (the row above, or the `lateFailure` row, if that fails too) |
| a speculative job failed with an `llvm::Error` or an error diagnostic | none: the run continues | nothing: the unit is lowered again on its first call; only a failure there is reported (the `lateFailure` row, 125) |

Every `eco-run: ` failure is one line: newlines inside an error text become `; `.

**The ready file (M35c).** `beforeMain` writes `ready\n` as its last observable action (only
`markMainStarted` follows) and records that it did. A failure after that (the last three rows)
first rewrites the file to hold exactly `failed\n` (`fopen(..., "wb")`, `fputs`, `fclose`); only
if that rewrite fails is the file deleted (`std::remove`). So "status 125 and no file holding
exactly `ready\n`" always means a failure `eco-run` detected, and "125 with `ready\n`" always
means the guest exited 125. This is how the ready file tells the two apart (M33g); 10 reads it that
way, and a file holding `failed\n` names the case positively.

**How the mid-run failures end the process.** `lateFailure` runs on the compile thread while the
mutator is parked in the resolver (M33d, M33e). It marks the ready file failed, writes its line
with one `llvm::errs()` call (fd 2, unbuffered, so one `write`), flushes stdio
(`std::cout.flush(); std::fflush(nullptr);`, 05 Design 14: `_Exit` does not flush, and a stream
the guest's kernels buffer must not lose its bytes) and calls `std::_Exit(125)`. 05 lets only the
first failing compile thread report (a process-wide flag); a later one blocks. No
`atexit` handler runs: no GC statistics (the GC-statistics handler may collect, which must not
happen while the mutator is in the resolver, M33e), no lowering report, no static destructor
while compile threads are alive. Guest output is not lost: `initProgramProcess` makes stdout and
stderr unbuffered, and the flush covers any other stream.

**LLVM's handlers.** `runTool` installs `fatalLlvmError` with `llvm::install_fatal_error_handler`
and `llvm::install_bad_alloc_error_handler` before `prepareProgram`, and never removes them:
units are lowered until the process ends. These are `eco-run`'s own handlers, not 06's
`installDefaultFatalHandlers` (which `EcoRunner` and `ecoc` use, N9): the same order, plus the
ready file. The handler's **first statement** is 06's `eco::jit::absorbSpeculativeFatal(reason)`
(N7): on a compile thread running a speculative job it never returns (the unit is marked
speculation-failed, the thread parks for ever, and the run continues; LLVM requires that a fatal
handler not return, and it does not). Otherwise it returns, and the handler asks 05's
`eco::jit::currentLoweringFunction()`: with a name it takes the `lateFailure` path with the text
`LLVM error: <reason>`; otherwise it marks the ready file failed (a no-op before `main`), prints
`eco-run: LLVM error: <reason>`, flushes and calls `std::_Exit(125)`. No path calls `exit`. Before
`installExitStatistics()` no statistics would have been printed anyway; after it, `_Exit` skips
them (documented in SYS_009).

### The MLIR input and its lifetime (M5, contract 3.1)

`llvm::MemoryBuffer::getFile(path, /*IsText=*/false, /*RequiresNullTerminator=*/true,
/*IsVolatile=*/true)` reads the file into private memory. With `--delete-input` the file is
removed with `std::filesystem::remove(path, ec)` right after a successful read, before
`loadProgram`; a failure prints `eco-run: warning: cannot delete <path>: <message>` and is not an
error. The buffer is moved into `loadProgram`, and the returned `LinkedProgram` owns it, the
MLIRContext and the LLVM-dialect module for the whole run (N2): units are lowered from that module
until exit, and bytecode resources may point into the buffer. Nothing of it is ever freed:
`PreparedProgram` is released, not destroyed, before `runTool` returns. Sub-plan 13 hashes the
same bytes.

### Starting the guest (02's hooks)

| hook | `eco-run` |
|---|---|
| `registerKernelGcRoots` | `&Eco_Kernel_register_all_gc_roots` (`eco-kernel/src/eco-kernel/MVarExports.cpp:82`) |
| `installStackMap` | returns `linked->stackMapsComplete()` (N4; on the mutator, which also runs 05's serialising instruction); false sets the error `invalid stack map` |
| `initGlobals` | `linked->initGlobals` (null when the module defines none) |
| `registerEffectManagers` | `&eco_register_all_effect_managers` (`elm-kernel/src/KernelExports.h:998`) |
| `beforeMain` | snapshot of `lazyTotals()`; the report rows `Runtime start` and `eco-run: process start to guest main`; the `--verbose` line `eco-run: guest main after <ms> ms`; the ready file; last, `linked->engine->markMainStarted()` (05 Design 12; 06 starts speculation there). No `echoSessionErrors` (03 open question 3, option a) |
| `callMain` | marks "main entered", then `*mainValue = entry()` |
| `afterMain` | not set |
| `newThread`, `honourExitMajorGc` | defaults (true) |

`beforeMain` runs on the program thread with no Elm code running, no unit requested and no
speculation started (it starts at `markMainStarted`, after the ready file), so no `lateFailure`
and no speculative fatal error can overlap the ready-file write. If the ready file cannot be
written, `beforeMain` returns false before `markMainStarted`; `finishRun` still calls
`finishForExit`.

### The lowering report at exit (M12 re-based; 01 owns the contract)

With a report, `runTool` creates one `eco::LoweringStats` and passes it to 05 (`LoadOptions::stats`).
05 records, from the main thread and its compile threads, the reserved phases `MLIR parse +
verify`, `MLIR lowering pipeline`, `JIT unit plan` (optional), `JIT link + load` (all linking,
relocation, symbol resolution, eh-frame and stack-map registration, of the stub block, the data
unit and every unit, whenever they are linked) and its backend phases (any other top-level name),
over the whole run. `eco-run` itself records every `eco-run: ` row of 01 "The lowering report"
item 4 (16 rows, all required, 0 where nothing happened) and 06's five (06 Design 13). Counts are
in `calls` with 0 seconds (`recordTotal`). `t` is `lazyTotals()` after `finishForExit`; `m` is the
snapshot taken in `beforeMain` (just before `markMainStarted`, so it agrees with 05's "before
main" fields).

| phase (top level) | recorded | seconds | calls | owner of the row |
|---|---|---|---|---|
| `MLIR parse + verify` | `prepareProgram` (reading the file; 05 adds its parse) | read time | 1 (05 adds its own) | 01 item 3 |
| `Runtime start` | `beforeMain` | from `preparedAt` to `beforeMain`, minus `m.pauseTotal` (the pauses before `main`) | 1 | 01 item 3 |
| `eco-run: process start to guest main` | `beforeMain` | from `LoweringStats::processEpoch()` | 1 | 07 |
| `eco-run: process start to exit report` | at exit | from `processEpoch()` | 1 | 07 |
| `eco-run: functions` | at exit | 0 | `t.functions` | 07 |
| `eco-run: units` | at exit | 0 | `t.units` | 07 |
| `eco-run: ops` | at exit | 0 | `t.opsPlanned` | 01 |
| `eco-run: units lowered before main` | at exit | `m.unitTime` | `m.unitsLowered` | 07 |
| `eco-run: functions lowered before main` | at exit | 0 | `m.functionsLowered` | 07 |
| `eco-run: ops lowered before main` | at exit | 0 | `t.opsLoweredBeforeMain` | 01 |
| `eco-run: units lowered after main` | at exit | `t.unitTime - m.unitTime` | `t.unitsLowered - m.unitsLowered` | 07 |
| `eco-run: functions lowered after main` | at exit | 0 | `t.functionsLowered - m.functionsLowered` | 07 |
| `eco-run: ops lowered after main` | at exit | 0 | `t.opsLoweredAfterMain` | 01 |
| `eco-run: lazy pauses` | at exit | `t.pauseTotal` | `t.pauses` | 07 |
| `eco-run: lazy pauses before main` | at exit | `t.pauseTotalBeforeMain` | `t.pausesBeforeMain` | 01 |
| `eco-run: longest lazy pause` | at exit | `t.pauseMax` | 1, or 0 without a pause | 07 |
| `eco-run: compile threads` | at exit | 0 | `compileThreads` (the effective count) | 01 |
| `eco-run: lazy` | at exit | 0 | 1 if `LinkedProgram::lazy`, else 0 | 01 |
| `eco-run: speculation` | at exit | 0 | `t.policy` (0 off, 1 plan, 2 refs) | 06 |
| `eco-run: speculative units lowered` | at exit | `t.specNs` | `t.specLowered` | 06 |
| `eco-run: speculative units used` | at exit | 0 | `t.specUsed` | 06 |
| `eco-run: speculative units unused` | at exit | `t.specUnusedNs` | `t.specLowered - t.specUsed` | 06 |
| `eco-run: speculation exit wait` | at exit | `t.exitWaitNs` | 1 if `t.exitWaitNs > 0`, else 0 | 06 |

Speculative units that are used count in the "units lowered after main" rows too (06 Design 13:
05's counts keep their meaning for used units). The `...Ns` fields are converted with
`std::chrono::nanoseconds`. 06 defines the last row's calls as "1 if it waited for a job";
`LazyTotals` has no such flag, so `exitWaitNs > 0` stands for it (if 06's landed code records a
flag, step 2 uses it).

The report is printed with `stats.print(llvm::errs(), "eco-run lowering stats")` (so
`ECO_LOWERING_STATS_CSV` writes the CSV) by `finishRun`, exactly once, only when the guest's
`main` was entered: after `runProgram` returns, or from the `atexit` handler `atExit` when the
guest calls `exit` (registered right after `installExitStatistics()`, so it runs before the
GC-statistics handler). `finishRun` first calls `finishForExit()` (N5), always, report or not:
this makes the print legal and keeps compile threads idle while static destructors run. On
`System.exit` and `eco_terminate_process`, 06's before-exit hook has already called
`finishForExit` before `std::exit` (06 Design 9); the second call returns at once. No report is
printed for a failure before `main` (as before) or for a 125 after it (`_Exit`).

`unitTime` and `specNs` sum per-unit wall time over threads that may overlap: work, not elapsed
time. 01 reserves every `eco-run: ` row above (M35m) and excludes them from `llvm_backend_s`.

### The rules this plan records (01's, M35a)

01 owns every numeric rule; this plan's own B-07 proposal of the lazy rewrite (5 % + 20 ms, 0.6,
and a 1.25 x long-run rule) is withdrawn. Step 5 runs 01's sessions for 07 (01 step 10, row 07)
and 06's compiler session, and records:

| rule | definition (01 "Rules", 06 Design 11) | role here |
|---|---|---|
| **B-07** | every short probe with `ok` `eco-run` and `aot` rows: `eco-run`'s `to_main_s` <= 1.5 x (`aot`'s `parse_s` + `mlir_pipeline_s`) + 0.25 s, and `eco-run`'s `first_output_s` <= `aot`'s `backend_wall_s` + `aot`'s `first_output_s` | **this plan's acceptance** |
| **T-05** | run time: `jit-core` geomean of `eco-run / aot` <= 1.10 with the same `ok` set (peak session); lowering: `eco-run-eager`'s `to_main_s - start_s` <= 1.10 x `aot`'s `backend_wall_s` at the same thread count (start-up session with `--jit-threads=<cores>`) | 05's bar, evaluated in this plan's first peak session (M34, 05 Contract changes 7); recorded |
| **LZ-S** | every short probe: lazy `exit_s` <= bar x eager `exit_s` (compiler 0.60 dev / 0.40 optimized, Bench 0.80, Hello 1.10) | recorded, with 06's default policy |
| **LZ-L** | every work probe: lazy `exit_s` <= 1.10 x eager `exit_s` + 0.25 s | recorded on the compiler, with 06's default policy (gated on Bench by 06, M35a) |
| **SP-1**, **SP-3**, **SP-4** (and SP-2 if memory allows) | 06's rules (06 Design 11, restated in 01 D-7) on the compiler's probes (step 5.1), through 01's `compare.py rules --sp-*` | may change `kDefaultSpeculatePolicy` or `kDefaultJitThreadsCap`; a verdict that differs from 06's changes the constant and is recorded with the reason (06's requirement on 07) |
| contract 3.7 | `eco-run`'s peak RSS (`run_rss_kb`) on `compiler/version` and `compiler/self`, dev (-O0) and optimized (-O2), lazy and `--eager`; printed by T-05 as information, no bar | recorded (05 Design 15: "the `eco-run` figures of contract 3.7 are 07's") |

A FAIL of T-05, LZ-S or LZ-L is recorded with its numbers and goes to the master; it does not
change this host (the levers are 05's and 06's). B-07 decides this plan's status.

### Process settings

- `initProgramProcess()` first in `main`: unbuffered stdio, SIGPIPE ignored, main thread recorded.
  `eco-run`'s own messages use `llvm::errs()` (fd 2, unbuffered); `--help`/`--version` use
  `llvm::outs()`.
- No `llvm::InitLLVM`, no LLVM signal handler, and in this plan no crash reporter (15 adds it in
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
(mimalloc on static musl); it is a declared difference (index 3.7, 15's bundle text). It matters
more now: the LLVM-dialect module stays in memory for the whole run (contract 3.7), and 05 and 01
measure the peak.

### Platforms

| platform | built | mode | verified here |
|---|---|---|---|
| Linux x86-64 glibc (`build`, `dev` presets) | yes | lazy, with speculation (06) | yes (steps 3-5) |
| Linux x86-64 static musl (`release`, Docker) | yes | lazy, with speculation (06) | by the user, step 7 |
| macOS arm64 | yes (no `-fuse-ld` or `-z notext`: those are for native executables' stack maps) | eager (platform) until 05's Mac step; speculation off | no Mac here: **UNVERIFIED** |
| Windows | yes, `eco-run.exe`; ends with `eco_terminate_process(status)`; `run-eco-run-tests` not defined (POSIX `sh`) | eager (platform); speculation off | no (M31 U2: enabled, unverified; known defect above) |

### The driver API (`runtime/src/jit/EcoRunDriver.h`, new)

No LLVM or MLIR header and no LLVM type.

```cpp
//===- EcoRunDriver.h - The eco-run host: command line, preparation, start ===//
//
// eco-run runs a whole-program eco MLIR file in memory on the lazy JIT engine
// (plans/eco-run-jit-07-host-binary.md; the engine is plans/eco-run-jit-05-lazy-engine.md).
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

// The largest --jit-threads value is sub-plan 05's eco::jit::kMaxJitThreads (256, defined once in
// EcoUnitScheduler.h; master ruling M35f). 0 is automatic: sub-plan 05's kDefaultJitThreadsCap rule.
using eco::jit::kMaxJitThreads;

// What one eco-run invocation asks for. Defaults are the command line's defaults.
struct Options {
    std::string inputPath;
    unsigned optLevel = 2;
    unsigned jitThreads = 0;            // 0: automatic (sub-plan 05's rule)
    bool eager = false;                 // --eager
    bool eagerFromEnvironment = false;  // ECO_JIT_EAGER=1
    std::string speculate;              // --speculate: "off" or "plan"; empty: sub-plan 06's
                                        // resolution (ECO_RUN_SPECULATE, then its default)
    std::string programName;            // filled in by parseCommandLine when not given
    std::string cacheDir;               // accepted, no effect before sub-plan 13
    bool noCache = false;               // accepted, no effect before sub-plan 13
    bool deleteInput = false;
    std::string readyFile;              // empty: none
    bool reportLowering = false;
    bool verbose = false;
    std::vector<std::string> guestArgs;
};

enum class Command { Run, Help, Version };

// Parses argv[1..argc) by the rules of plans/eco-run-jit-07-host-binary.md, "Command line".
// Returns false and sets `error` (no prefix) on a usage error. Reads ECO_RUN_REPORT_LOWERING and
// ECO_JIT_EAGER, and checks the value of ECO_RUN_SPECULATE.
bool parseCommandLine(int argc, const char *const *argv, Options &options, Command &command,
                      std::string &error);

std::string usageText();
std::string versionText();

// Why a run lowers every unit before main (master ruling M33c for Platform).
enum class EagerReason { None, Flag, Environment, Platform };

// Whether lazy lowering is verified for the platform this binary was built for: sub-plan 05's
// eco::jit::lazyUnsupportedReason() is empty.
bool lazyVerifiedHere();

// The reason the run is eager, or None for a lazy run. Platform wins over the others.
EagerReason eagerReason(const Options &options);

// A program prepared on the lazy engine (contract 3.1): parsed, lowered through the MLIR
// pipeline, its stub block, data unit, start-up and pinned units linked. Owns the engine, the
// MLIR module and the input bytes for the whole run. Never destroyed while the process runs.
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
// with sub-plan 05's loader. On failure prints the reason, prefixed "eco-run: ", to stderr and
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
  `runtime/src/codegen/CMakeLists.txt` (before the `endif()` at `:1631`), after 05's
  `EcoProgramLoader`, so it shares that directory's LLVM/MLIR setup.
- `EcoRunDriver` (static): `EcoRunDriver.cpp`; `PUBLIC EcoProgramLoader EcoJitSymbols`.
- `eco-run`: plain `add_executable` (no `--gc-sections`, as `eco`), `PRIVATE EcoRunDriver
  EcoRuntimeStatic`, no whole-archive, no `ENABLE_EXPORTS`, no `EcoEntryStatic`/`EcoEmbedStatic`
  (their `eco_native_stub.cpp` weak stand-ins must not meet `EcoKernel_NativeDriver`'s reference,
  03 H1). `eco_native_lower_and_link` comes strong from `EcoNativeDriver.cpp.o`, which `eco-run`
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
| Let 05's engine print the mid-run failure and exit by itself | the ready file and its `failed\n` rewrite are `eco-run`'s; `EcoRunner` and `ecoc` need other behaviour; so 05 calls a host callback (`lateFailure`) |
| End a mid-run failure with `exit(125)` | runs `atexit` handlers: the GC-statistics handler may collect while the mutator is in the resolver (M33e), and static destructors would run under live compile threads |
| Keep `--split` and `--parallel-opt` as accepted no-ops | nothing has shipped with them; 09 lands after this plan and passes only `-O<n>` about lowering (its own `eco run` settings of those names are accepted and ignored there) |
| A platform rule of `eco-run`'s own (`#if __linux__ && __x86_64__`) | 05 now provides `lazyUnsupportedReason()` and applies it in `loadProgram`; two copies could disagree after 05's Mac step |
| Print the speculation line from the requested policy | the resolved policy (`LazyTotals::policy`) is what runs; 06's resolution also turns it off for eager runs and one thread |
| `llvm::cl` for the command line | LLVM's global options would leak into `eco-run`'s and guest arguments must pass untouched |

## Implementation steps

Every step leaves the tree building. Checks run each test command once, tee to a file under
`/tmp/`, and never run two test binaries of the `build` tree at once. "Build" means
`cmake --build build --target <targets> 2>&1 | tee /tmp/eco-run-03-step<N>-build.txt`.
Prerequisites: 01, 02, 03, 04, 05 and 06 are implemented (M34).

### Step 1. `LoweringStats`: process epoch, titled print, totals

Files: `runtime/src/codegen/LoweringStats.h`, `LoweringStats.cpp`. Skip any of the three that 05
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
// (plans/eco-run-jit-07-host-binary.md). The work is in EcoRunDriver.
#include "EcoRunDriver.h"

int main(int argc, char **argv) { return eco::run::runTool(argc, argv); }
```

`EcoRunDriver.cpp`, in order:

```cpp
//===- EcoRunDriver.cpp - The eco-run host ----------------------------------===//
//
// eco-run prepares a whole-program eco MLIR file on sub-plan 05's lazy engine and runs it
// (plans/eco-run-jit-07-host-binary.md). This file holds only what eco-run has and the shared
// loader must not: the command line, the version text, the heap configuration check, the mode
// and platform rule, the program hooks, the ready file, the lowering report at exit and the
// mapping of every failure to status 125 (SYS_009).
//
//===----------------------------------------------------------------------===//
#include "EcoRunDriver.h"

#include "EcoJITTypes.h"        // eco::jit::SpeculatePolicy, parseSpeculatePolicy, LowerReason (06)
#include "EcoLazyEngine.h"       // eco::jit::LazyEngine, currentLoweringFunction,
                                 // currentLoweringReason (05, 06)
#include "EcoNativeDriver.h"     // eco::initializeLLVMNativeTarget
#include "EcoObjectLowering.h"   // eco::LoweringError, eco::LoweringStage (05)
#include "EcoProgramLoader.h"    // eco::jit::loadProgram, LoadOptions, LinkedProgram,
                                 // lazyUnsupportedReason (05)
#include "EcoUnitScheduler.h"    // eco::jit::LazyTotals, kDefaultJitThreadsCap (05)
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
#include <iostream>
#include <optional>
#include <string_view>
#include <system_error>

extern "C" {
void eco_register_all_effect_managers();   // elm-kernel/src/KernelExports.h:998
void Eco_Kernel_register_all_gc_roots();   // eco-kernel/src/eco-kernel/MVarExports.cpp:82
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
    std::atomic<bool> readyWritten{false};   // beforeMain wrote the ready file, not yet marked failed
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

// Rewrites the ready file to "failed\n" if beforeMain wrote it, so that a 125 after the guest
// started looks like every other failure eco-run detects: status 125 and no "ready\n" file
// (M33g, M35c). Only if the rewrite fails is the file deleted.
void markReadyFileFailed() {
    HostState &h = host();
    if (!h.readyWritten.exchange(false))
        return;
    bool ok = false;
    if (std::FILE *f = std::fopen(h.readyFile.c_str(), "wb")) {
        ok = std::fputs("failed\n", f) >= 0;
        ok = (std::fclose(f) == 0) && ok;
    }
    if (!ok)
        std::remove(h.readyFile.c_str());
}

// Ends the process with 125 without atexit handlers, after flushing every stdio stream (sub-plan
// 05 Design 14: _Exit does not flush, and guest output must not be lost).
[[noreturn]] void exitHostFailure() {
    std::cout.flush();
    std::fflush(nullptr);
    std::_Exit(kHostFailureStatus);
}

// A unit failed to lower or link after prepareProgram returned, or LLVM reported a fatal error
// while one was being lowered on demand, at start-up or eagerly (M33g). Runs on the compile thread,
// the mutator parked; 05 lets only one thread report. Speculative jobs never get here (06 Design 8).
[[noreturn]] void failUnit(llvm::StringRef function, llvm::StringRef error) {
    markReadyFileFailed();
    llvm::errs() << ("eco-run: cannot lower or link " + function.str() + ": " + oneLine(error) +
                     "\n");
    exitHostFailure();
}

// LLVM's fatal-error and bad-alloc handler for the whole run. Never returns.
void fatalLlvmError(void *, const char *reason, bool) {
    // Sub-plan 06 Design 8: a speculative job's fatal error parks its thread for ever (never
    // returns); the unit is lowered again on its first call. Returns on any other thread.
    jit::absorbSpeculativeFatal(reason);
    const llvm::StringRef function = jit::currentLoweringFunction();
    if (!function.empty())
        failUnit(function, std::string("LLVM error: ") + reason);
    markReadyFileFailed();
    llvm::errs() << ("eco-run: LLVM error: " + oneLine(reason) + "\n");
    exitHostFailure();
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
    if (h.program->linked->stackMapsComplete())
        return true;
    h.error = "invalid stack map";
    return false;
}

bool beforeMain(void *) {
    HostState &h = host();
    PreparedProgram &p = *h.program;
    // No echoSessionErrors: 05's failure texts carry the session errors (03 open question 3).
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
    p.linked->engine->markMainStarted();   // last: 05's split of the totals; 06 speculates from here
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
    linked.finishForExit();   // 05 (N5): nothing in flight, speculation stopped (06), no recording
    if (!h.mainEntered.load())
        return;
    const jit::LazyTotals t = linked.lazyTotals();
    const jit::LazyTotals &m = h.atMain;
    if (h.stats) {
        LoweringStats &s = *h.stats;
        const Clock::duration zero{};
        auto ns = [](uint64_t n) {
            return std::chrono::duration_cast<Clock::duration>(std::chrono::nanoseconds(n));
        };
        // 01 "The lowering report" item 4 (all 16 rows are required) and 06 Design 13.
        s.recordTotal("eco-run: process start to exit report",
                      Clock::now() - LoweringStats::processEpoch(), 1);
        s.recordTotal("eco-run: functions", zero, t.functions);
        s.recordTotal("eco-run: units", zero, t.units);
        s.recordTotal("eco-run: ops", zero, t.opsPlanned);
        s.recordTotal("eco-run: units lowered before main", m.unitTime, m.unitsLowered);
        s.recordTotal("eco-run: functions lowered before main", zero, m.functionsLowered);
        s.recordTotal("eco-run: ops lowered before main", zero, t.opsLoweredBeforeMain);
        s.recordTotal("eco-run: units lowered after main", t.unitTime - m.unitTime,
                      t.unitsLowered - m.unitsLowered);
        s.recordTotal("eco-run: functions lowered after main", zero,
                      t.functionsLowered - m.functionsLowered);
        s.recordTotal("eco-run: ops lowered after main", zero, t.opsLoweredAfterMain);
        s.recordTotal("eco-run: lazy pauses", t.pauseTotal, t.pauses);
        s.recordTotal("eco-run: lazy pauses before main", t.pauseTotalBeforeMain,
                      t.pausesBeforeMain);
        s.recordTotal("eco-run: longest lazy pause", t.pauseMax, t.pauses ? 1 : 0);
        s.recordTotal("eco-run: compile threads", zero, linked.compileThreads);
        s.recordTotal("eco-run: lazy", zero, linked.lazy ? 1 : 0);
        s.recordTotal("eco-run: speculation", zero, t.policy);
        s.recordTotal("eco-run: speculative units lowered", ns(t.specNs), t.specLowered);
        s.recordTotal("eco-run: speculative units used", zero, t.specUsed);
        s.recordTotal("eco-run: speculative units unused", ns(t.specUnusedNs),
                      t.specLowered - t.specUsed);
        s.recordTotal("eco-run: speculation exit wait", ns(t.exitWaitNs), t.exitWaitNs ? 1 : 0);
        s.print(llvm::errs(), "eco-run lowering stats");
    }
    if (h.verbose) {
        llvm::errs() << "eco-run: lowered " << t.unitsLowered << " of " << t.units << " units ("
                     << t.functionsLowered << " of " << t.functions << " functions), "
                     << t.pauses << " lazy pauses, longest " << millis(t.pauseMax) << " ms\n";
        if (const uint64_t k = uint64_t(t.specFailed) + t.specFatal; k > 0)   // sub-plan 06
            llvm::errs() << "eco-run: speculative lowering failed for " << k
                         << " units (lowered on first call)\n";
    }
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
            case LoweringStage::Pipeline:   // pass diagnostics are already on stderr
                llvm::errs() << (e.text().empty()
                                     ? std::string("eco-run: lowering failed\n")
                                     : "eco-run: lowering failed: " + oneLine(e.text()) + "\n");
                break;
            case LoweringStage::Plan:       // e.g. a malformed ECO_JIT_UNIT_MAX_OPS (05)
                llvm::errs() << ("eco-run: " + oneLine(e.text()) + "\n");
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
    // 05's platform rule (M33c): empty on Linux x86-64; "platform" on macOS arm64 until 05's Mac
    // step passes, on Windows in this series, and on any other CPU. 05's loader applies the same
    // rule by itself; eco-run asks only to name the reason in --verbose.
    return jit::lazyUnsupportedReason().empty();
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
                name != "--ready-file" && name != "--speculate") {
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
            if (name == "--speculate") {   // sub-plan 06 (add "refs" only if 06's step 11 keeps it)
                if (v != "off" && v != "plan") {
                    error = "--speculate expects off or plan, not '" + v + "'";
                    return false;
                }
                o.speculate = v;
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
    // Applied by 05's loader (06 Design 11); checked here so the message reaches the user as is.
    if (const char *v = std::getenv("ECO_RUN_SPECULATE")) {
        jit::SpeculatePolicy p;
        if (!jit::parseSpeculatePolicy(v, p)) {
            error = std::string("ECO_RUN_SPECULATE: expected off or plan, got '") + v + "'";
            return false;
        }
    }
    return true;
}
```

`versionText()` returns `"eco-run " ECO_RUN_VERSION "\nLLVM " LLVM_VERSION_STRING "\n"`.
`usageText()` starts `usage: eco-run [options] <program.mlir> [-- guest-arg ...]`, then one line
per row of the option table of "Command line" (so it lists `--eager`, `--jit-threads=<n>` and
`--speculate=off|plan`, 15's requirement), the `--jit-threads` line reading `compile
threads, 0..256; 0 = min(available CPUs, <kDefaultJitThreadsCap>)` with the constant's value
formatted in, then `environment: ECO_RUN_REPORT_LOWERING=1, ECO_JIT_EAGER=1,
ECO_RUN_SPECULATE=off|plan`.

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
    lo.verbose = o.verbose;   // 05 prints "eco-run: pinned units: <k>" with it
    lo.stats = stats;
    lo.lateFailure = [](llvm::StringRef function, llvm::StringRef error) {
        failUnit(function, error);
    };
    lo.epochMonotonicNs = static_cast<uint64_t>(   // the unit log's epoch (05 Design 18)
        std::chrono::duration_cast<std::chrono::nanoseconds>(
            LoweringStats::processEpoch().time_since_epoch()).count());
    if (!o.speculate.empty())
        (void)jit::parseSpeculatePolicy(o.speculate, lo.speculate);   // validated by the parser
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
    if (o.verbose) {
        llvm::errs() << "eco-run: prepared " << o.inputPath << " in "
                     << millis(LoweringStats::Clock::now() - t0) << " ms, "
                     << program->compileThreads << " compile threads\n";
        // Sub-plan 06's line ("Lazy and eager modes", Speculation). policy: 0 off, 1 plan, 2 refs.
        static const char *const kPolicy[] = {"off", "plan", "refs"};
        const unsigned policy = program->linked->lazyTotals().policy;
        if (eager == EagerReason::Platform)
            llvm::errs() << "eco-run: speculate: off (platform)\n";
        else if (eager != EagerReason::None)
            llvm::errs() << "eco-run: speculate: off (eager)\n";
        else if (program->compileThreads < 2)
            llvm::errs() << "eco-run: speculate: off (one compile thread)\n";
        else
            llvm::errs() << "eco-run: speculate: " << kPolicy[policy < 3 ? policy : 0] << "\n";
    }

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
# plans/eco-run-jit-07-host-binary.md, master ruling M17). eco's own allocator replaces musl's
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
# (plans/eco-run-jit-07-host-binary.md; engine: EcoProgramLoader, plans/eco-run-jit-05-lazy-engine.md).
# Included from runtime/src/codegen/CMakeLists.txt after EcoProgramLoader, whose LLVM/MLIR setup
# it uses. Every runtime and kernel symbol JIT code may call comes from the generated table
# (plans/eco-run-jit-03-symbol-table.md): no --whole-archive of kernels, no exported symbols,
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
# eco-run (plans/eco-run-jit-07-host-binary.md).
include(${CMAKE_SOURCE_DIR}/runtime/src/jit/EcoRun.cmake)
```

`runtime/src/jit/symbols/CMakeLists.txt`: add `eco-run` to the `foreach(t ...)` host list of
`check-jit-symbols` (03 wrote it as `foreach(t ecoc test stress-test)`).

Also create now `test/eco-run/mlir/exit_code.mlir` and `init_globals_gc.mlir` (texts in "Tests",
Inputs); step 4 adds the rest.

Check:

1. `cmake --preset build 2>&1 | tee /tmp/eco-run-03-step3-configure.txt` (new sources need a
   configure); build `eco-run`: no error.
2. `build/runtime/src/codegen/eco-run --version; echo $?`: `eco-run 0.2.0-dev`, `LLVM 24.0.0git`, 0.
3. 03 H3: `nm build/runtime/src/codegen/eco-run | grep -c ' T Eco_Kernel_WebSocket_'` = 11;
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
`undefined_symbol.mlir`, `unlowerable_op.mlir`, `test/eco-run/small-nursery.json`,
`test/eco-run/src/HelloRun.elm`, `ArgsRun.elm`, `ExitRun.elm`, `DeepRecursionRun.elm`,
`GcChurnRun.elm`, `PipeRun.elm`. Edit: top-level `CMakeLists.txt`. Contents in "Tests". The
late-failure cases use 05's fixture `test/codegen/jit_lazy_late_failure.mlir` (M35b); this plan
writes no fixture of its own for them.

Before the script, run 05's fixture once by hand under `eco-run` (it was written for `ecoc`,
which permits primitive boxes and `eco-run` does not, Current state):

```sh
F=/tmp/eco-run-03-step4-late.ready; rm -f $F
build/runtime/src/codegen/eco-run --verbose --ready-file=$F test/codegen/jit_lazy_late_failure.mlir \
  > /tmp/eco-run-03-step4-late.out 2> /tmp/eco-run-03-step4-late.err; echo $?; cat $F
```

prints 125 and `failed`, and `/tmp/eco-run-03-step4-late.err` has exactly one line starting
`eco-run: cannot lower or link `, after the line `eco-run: guest main after`. A different status
with a message about primitive boxes means the fixture boxes a primitive (REP_BOX_002): report it
to the master as a defect of 05's fixture (it must run under every host, M35b) rather than copy
it; the two late-failure cases stay red until it is fixed.

Check: `cmake --build build --target run-eco-run-tests 2>&1 | tee /tmp/eco-run-03-tests.txt`;
then `grep -c '^PASS' /tmp/eco-run-03-tests.txt` (equals the number of cases the script prints at
the end) and `grep '^FAIL' /tmp/eco-run-03-tests.txt` (empty). Run once.

### Step 5. Measurements: 06's compiler check, then 01's sessions for 07

After step 4 is green, on a quiet machine (load below 1.0 at each start), each command once.
Sessions with `compiler` rows need the bootstrapped compiler MLIR (01 D-2); `--target bootstrap`
runs only on the user's explicit go. Without it the compiler rows are `not evaluated`, 5.1 is
skipped, and the plan stays `partial` (step 8).

**5.1 Speculation on the compiler (06's requirement on 07; M35r).** Two start-up sessions (three
only if 06's step 11 kept `refs`) that differ only in the policy (`--speculate` last wins, so 01's
default flags stay intact), each with lazy and eager rows (SP-1 (b) is LZ-L), then 01's rule
evaluation (01 owns the rules, M35a; 01 D-7, rows SP-1 to SP-4; 01 step 10, row 07):

```sh
H=local-dev/bench-run-history/bin
for p in off plan; do   # add refs only if 06's step 11 kept it
  $H/startup.py --programs=compiler --probes=all --engines=eco-run,eco-run-eager \
    --eco-run-flags=--speculate=$p l03-spec-$p 2>&1 | tee /tmp/eco-run-03-spec-$p.txt
done
$H/compare.py rules --sp-off=<id of l03-spec-off> --sp-plan=<id of l03-spec-plan> \
  2>&1 | tee /tmp/eco-run-03-spec-rules.txt   # plus --sp-refs=<id> if refs exists
```

`compare.py rules --sp-*` prints SP-1, SP-3 and SP-4 with their numbers and one verdict each
(06 Design 11, as 01 D-7 restates it). It refuses a session of the wrong policy or of another
`llvm_assertions` (01 D-9). On the compiler: (a) each row's status and output digest
`out_sha256` (stdout and the written MLIR file) equal `off`'s; (b) LZ-L on **`compiler/self`
only** (`compiler/make-hello`'s LZ-L is reported, never used, M35r); (c) the short probes
`compiler/version`, `compiler/help` within 1.05 x `off` + 0.05 s; Q sums `compiler/version` and
`compiler/help`. SP-3 reads the chosen default policy's session (`exit_wait_s` at most 0.5 s).
SP-4 compares the demand thread's time per op under the default and `off` from the sessions'
unit logs (06 step 8 adds it to `compare.py`); `not evaluated` is recorded as such.

If the SP-1 verdict differs from 06's Bench verdict (`kDefaultSpeculatePolicy` in
`EcoSpeculation.h`), change the constant, rebuild `eco-run`, and record both verdicts and the
session ids in NOTES.txt and in this plan's results (step 8), with the reason (06's requirement
on 07). A verdict "plan (stop rule ...)" (no policy passes LZ-L) goes to the master with 06's stop
rule levers (06 Acceptance, Risks row 4); "bug: ..." (an output differs from `off`'s) stops the
step and is reported. SP-3 FAIL: 06's Risks row 1 fallback. SP-4 FAIL: 06's Risks row 7 fallback
(S halved), then SP-4 once more.
**SP-2 (optional, memory).** Only if `MemAvailable` is at least 14 GiB:

```sh
for T in 8 16 24; do   # each at most Elm::gc::availableCpus()
  $H/startup.py --programs=compiler --probes=compiler/self --modes=optimized --engines=eco-run \
    --eco-run-flags=--jit-threads=$T l03-t$T 2>&1 | tee /tmp/eco-run-03-t$T.txt
done
$H/compare.py rules --sp-threads=<id of l03-t8>,<id of l03-t16>,<id of l03-t24> \
  2>&1 | tee -a /tmp/eco-run-03-spec-rules.txt
```

with the default policy as SP-1 left it; SP-2's verdict may change `kDefaultJitThreadsCap`
(`EcoUnitScheduler.h`). Otherwise record "SP-2 on the compiler: skipped (memory)".

**5.2 01's sessions for 07 (01 step 10, row 07)**, with the defaults as 5.1 left them:

```sh
$H/startup.py --probes=all l03 2>&1 | tee /tmp/eco-run-03-l03.txt
$H/startup.py --probes=short --eco-run-flags=--jit-threads=<cores> l03-threads \
  2>&1 | tee /tmp/eco-run-03-l03-threads.txt
ECO_RUN=/work/build/runtime/src/codegen/eco-run $H/peak.sh \
  --engines=aot,aot-notls,eco-run,eco-run-eager l03-peak 2>&1 | tee /tmp/eco-run-03-peak.txt
$H/compare.py rules --startup=<l03> --peak=<l03-peak> 2>&1 | tee /tmp/eco-run-03-rules.txt
$H/compare.py rules --startup=<l03-threads> 2>&1 | tee -a /tmp/eco-run-03-rules.txt
```

`<cores>` is the session index's `cores` (24 on the development machine). The first `rules`
prints B-07, LZ-S, LZ-L and T-05's run-time arm, with the contract 3.7 memory table (`run_rss_kb`
of `compiler/version` and `compiler/self`, dev and optimized, `eco-run` and `eco-run-eager`); the
second prints T-05's lowering arm. The peak session is the series' first with `eco-run`, so T-05
is evaluated there (05 Contract changes 7, M35a).

Check: the rule lines and run ids are in NOTES.txt and in the plan's results (step 8). B-07
`PASS`, or the plan stays `partial` with `remaining: "B-07: <line>"`. A FAIL of T-05, LZ-S or
LZ-L is recorded with its numbers and reported to the master (their levers are 05's and 06's).

### Step 6. Size record (03 H5)

```sh
cd /work/build && { date -I; for b in runtime/src/codegen/eco-run runtime/src/codegen/ecoc \
  runtime/src/codegen/eco-boot-native; do size $b | tail -1; ls -l $b; done; } \
  | tee -a /work/local-dev/bench-run-history/eco-run-size.txt
```

Expected: `eco-run` text+data about 82-87 MB (03's estimate, plus 05's loader). If stripped
`eco-run` exceeds stripped `eco` by more than 30 MB, add a line to Risks and look at
`-Wl,--why-extract` before 15 ships it. No threshold otherwise (D1).

### Step 7. Static musl check in Docker (03 H6; the user runs `docker/build-dist.sh`)

File: `docker/static-build.Dockerfile`.

1. After the step `RUN ... cmake --build build-static --target eco && ccache --show-stats`
   (`:272-273`), add:

   ```dockerfile
   # eco-run (plans/eco-run-jit-07-host-binary.md): fully static, no NEEDED entries.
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
    && L="--local-package eco/system=/eco/system-kernel --local-package eco/experimental=/eco/experimental-kernel" \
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
here: the static musl link of `eco-run` and of 05's loader, `--local-package` with the bundled
`eco` in the container, and the musl libcall list (03's risk row).

### Step 8. Invariants, comments, plan status, commit message

1. `design_docs/invariants.csv`: add SYS_009 (text in "Invariants and documentation").
2. Comments: `RuntimeSymbols.h` (name `eco-run` among the JIT hosts); `LoweringStats.h`'s file
   comment names `eco-run` as a user of the titled print.
3. Results: a new section "Results" in this plan (above "Tests") with step 5's run ids, every
   rule line (B-07, T-05 both arms, LZ-S, LZ-L, SP-1, SP-3, SP-4, SP-2 or its skip), the contract 3.7
   memory table, any default changed in 5.1 and why, and each row's `llvm_assertions`.
4. Front matter: `status: done` and today's date, or `partial` with `remaining` (for example
   B-07, the compiler rows owed to a bootstrap, or the Docker check of step 7 until the user has
   run it). In the index (`plans/eco-run-jit.md`, Part 4 table, row 07) append to the scope cell:
   `Landed <date>: <done | partial: what remains>; B-07 <verdict>; T-05 <verdict>; LZ-S
   <verdict>; LZ-L <verdict>; speculation default on the compiler <policy>; eco-run size
   <text+data> MB.`
5. Write `/work/commit.txt` by `GITSTYLE.md`, no tool or assistant attribution trailer:

   ```
   Add eco-run, the host that runs eco MLIR in memory on the lazy JIT

   eco-run reads a whole-program MLIR file once and prepares it on the lazy engine: parse,
   closed-world pipeline, unit plan, stub block, data unit, start-up and pinned units. It runs
   the guest through eco::runProgram on the 64 MiB program thread; every other unit is lowered
   on its first call. The module and its input bytes live for the whole run.

   It exits with the guest's code, or with 125 and one "eco-run: " line for every failure it
   detects, before main or after it (a unit that fails to lower or link, LLVM fatal errors on a
   compile thread); after main the ready file is rewritten to "failed" first, so 125 without a
   "ready" file is always eco-run's own failure (plans/eco-run-jit-07-host-binary.md, SYS_009).

   --jit-threads, --eager (or ECO_JIT_EAGER=1) and --speculate choose the compile threads, the
   control mode and the speculation policy; off Linux x86-64 the run is eager ("eco-run: lazy:
   off (platform)"). --report-lowering prints the lowering report at exit with the run's lazy and
   speculation totals. LoweringStats gains a process
   epoch, a titled print and recordTotal. The static musl malloc and memory functions of eco
   move into eco_link_musl_memfuncs_and_allocator, which eco-run also calls.
   ```

Check: `grep -c ';EcoRunHostContract;' design_docs/invariants.csv` = 1;
`awk -F';' '/;EcoRunHostContract;/ {print NF}' design_docs/invariants.csv` = 6.

## As built (2026-12-17)

Implemented on `devbox-i5-12600h` (12 cores), `build` preset, LLVM assertions ON: every time
below is `llvm_assertions=ON`. Evidence in `/tmp/ecorun/07/`.

### Deviations from the text above

1. **`eco_native_stub.cpp` is linked into `eco-run` as an object** (as `ecoc` does it). The
   symbol table pulls `EcoKernel_NativeDriver`, which also calls `eco_jvm_lower_to_jar`; without
   the JVM backend nothing defines it and the first link failed (`undefined symbol:
   eco_jvm_lower_to_jar`). As an object (never from an archive, 03 H1's concern) its weak
   stand-ins are deterministic: `eco_jvm_lower_to_jar` stays the stand-in (`W`, returns -1 with
   its message), `eco_native_lower_and_link(_bytes)` bind to `EcoNativeDriver.cpp`'s strong
   definitions (`T`), which `EcoRunDriver` always pulls through `initializeLLVMNativeTarget`.
2. **`__register_frame` is `U` in the `build` preset**, not `T`: `eco::llvm_libunwind` is LLVM's
   shared `libunwind.so.1` there, NEEDED before `libgcc_s.so.1`. `LD_DEBUG=bindings` shows the
   binding to `/opt/llvm-mlir/lib/x86_64-unknown-linux-gnu/libunwind.so.1` (same as `ecoc`).
3. **`refs` is accepted.** 06 kept `refs`, so `--speculate=off|plan|refs`; the messages are
   `--speculate expects off, plan or refs, not '<v>'` and 06's `ECO_RUN_SPECULATE: expected off,
   plan or refs, got '<v>'`. The test case `bad-speculate` no longer lists `refs`;
   `speculate-option` runs it.
4. **The `--verbose` speculation line reads `LinkedProgram::speculate`** (the resolved policy,
   06's name), not `lazyTotals().policy`; same value.
5. **One reporter on the fatal path too.** `failUnit` and `fatalLlvmError` claim a process-wide
   reporter flag (a second failing thread waits; a failure while reporting `_Exit`s), as 05 does
   for `lateFailure`.
6. **`finishRun` refuses to run on a compile thread** (06 review S4): `eco-run: internal error:
   the exit path ran on a compile thread`, 125. No path reaches it.
7. **Version:** `version.txt` holds `0.3.0`, so `eco-run 0.3.0-dev`.
8. **A stack-map verification failure** prints the engine's own `eco-run: the JIT's stack maps do
   not verify: ...` line before `eco-run: invalid stack map` (two lines). Never seen; left.
9. **Size above the estimate:** text+data 111.3 MB (estimate 82-87 MB), stripped 111,303,256
   bytes; `ecoc` 85.1 MB, `eco-boot-native` 77.9 MB. Stripped `eco` is not in this tree (needs a
   bootstrap), so the "> eco + 30 MB" check is not evaluated (`local-dev/bench-run-history/eco-run-size.txt`).
10. **Documentation beyond step 8:** `docs/options.md` (`ECO_RUN_REPORT_LOWERING`, eco-run in the
    JIT section), `docs/build-targets.md` (`eco-run`, `run-eco-run-tests`),
    `design_docs/theory/backend/native-drivers.md` (one paragraph). The `full` comment names the
    eco-run host tests.
11. **06's review findings (S1-S12)** were handled in this plan by the master's ruling: see 06's
    "06 review fixes". They change HEAP_103 and this plan's SYS_009 (a speculative fatal error
    before the backend stage now ends the run like a demand one).
12. **Canary:** the new `std::atexit(&atExit)` is in grep `F.atexit` (M6 audited,
    `3311719c047d`); the before-exit hook's three states change the RuntimeExports census (M1
    audited, `e8081f50a107`).

### Results (step 5, LLVM assertions ON)

Sessions in `local-dev/bench-run-history/startup/devbox-i5-12600h/`: `20261217-024755-l07`
(`--probes=all`, hello and bench, dev and optimized, aot, aot-serial, eco-run, eco-run-eager),
`20261217-030622-l07-threads` (`--probes=short --eco-run-flags=--jit-threads=12`); peak:
`20261217-031038-l07-peak` (`--engines=aot,aot-notls,eco-run,eco-run-eager`, jit-core) and
`20261217-032122-l07-peak-ecorun` (eco-run alone, started at load 0.94: in the first session the
eco-run and eager engines started at load 2.27 and 4.01, left by the previous engine's lowering,
so by the load rule they are replaced by this one). Rules: `/tmp/ecorun/07/rules-l07.txt`, `rules-l07-threads.txt`, `rules-peak.txt`. Each
started at load below 1.0. No compiler rows: `build/compiler/build-kernel/bin/eco` does not
exist (a bootstrap is owed, decision 9), so 5.1 (SP-1..SP-4 on the compiler) was not run.

| rule | result |
|---|---|
| **B-07** | **FAIL** on `bench/list`: to main 1.310 s against a bar of 0.985 s (dev), 1.590 against 1.203 s (optimized); first output passes (1.631 / 1.949 s, 2.815 / 6.651 s). Hello passes (0.032 / 0.281 s, 0.040 / 0.281 s). The threads session agrees (1.323 / 0.996, 1.579 / 1.185). Phase table of `eco-run bench/list` dev: parse 0.083 s, MLIR pipeline 0.633 s (aot: 0.057 + 0.433 s), unit plan 0.041 s, JIT link + load 0.304 s (stub block for 7,907 functions, data unit, two start-up units), the rest (split facts, symbol table, engine start) about 0.25 s. Optimized: 0.095 + 0.822 + 0.049 + 0.312 s. The pipeline runs about 1.45 x slower than in `eco-boot-native`; eco-run has glibc malloc (M17) where eco-boot-native has jemalloc, an untested hypothesis for that part. Levers are 05's (up-front work) and the malloc decision (M17) |
| **T-05 lowering arm** (threads session, T = 12) | **FAIL** on Bench: eager ready to run 3.45 s against aot lowering and link 2.03 s (1.70, dev), 8.24 against 6.59 s (1.25, optimized); bar 1.10. JIT link + load 1.84 / 2.23 s against aot's link 0.465 / 0.461 s; summed unit work 25.2 / 79.5 s against aot partition work 10.0 / 58.2 s (6,783 / 6,652 units against EcoSplit's partitions: a fixed per-unit cost). Hello passes (0.18, 0.20) |
| **T-05 run-time arm** | **FAIL**: jit-core geomean eco-run / aot **1.311** (clean session against `l07-peak`'s aot; same ok set, 26 workloads; 22 beyond 1.15, matmul, bytes-dynamic, hot-lambda worst); in the first session 1.285 (load-tainted), eco-run / aot-notls 1.212, eco-run-eager / aot 1.190, aot-notls / aot 1.060. Each timed run is a fresh eco-run process, so lazy runs include their first-call pauses. By 05's levers round the residual is the TLS call form (12), the FDE search in the GC walk (08), GOT calls (11) and call forms; not this host's |
| **LZ-S** | default session (T = 8): `bench/list` PASS (0.47, 0.29); `hello/run` **FAIL** (1.24 dev, 1.25 optimized; bar 1.10), as 06 found. At T = 12 (threads session) `hello/run` passes (1.02, 1.08). Overall `not evaluated` without compiler rows |
| **LZ-L** | every Bench work probe PASS: lazy / eager `bt` 0.928 / 0.902, `ep` 0.967 / 0.888, `ep1` 0.632 / 0.423 (dev / optimized); overall `not evaluated` (compiler/self needs a bootstrap) |
| SP-1..SP-4, SP-2 on the compiler | not run: needs the bootstrapped compiler (5.1); no default changed |
| contract 3.7 memory | Bench and Hello peak RSS (information, `rules-l07.txt`): `bench/ep` eco-run 0.627 / 0.696 GiB, eager 0.634 / 0.696 GiB, aot lowering 0.567 / 0.563 GiB, aot run 0.228 / 0.225 GiB (dev / optimized); the compiler rows are owed to a bootstrap |

**06's acceptance 9 (GC counts under eco-run),** `/tmp/ecorun/07/gc/gc.log`, optimized-mode
Bench MLIR, default threads, `build` preset (exit statistics on), one run each:

| probe | level | `--speculate=off` major / promoted | default (`plan`) major / promoted |
|---|---|---|---|
| `bench/ep1` | -O0 | 0 / 100 | 0 / 100 |
| `bench/ep1` | -O2 | 0 / 100 | 0 / 100 |
| `bench/ep` | -O0 | 0 / 196 | 0 / 196 |
| `bench/ep` | -O2 | 0 / 196 | 0 / 196 |

Equal in all four pairs: speculation does not change the collector's work. **Holds.**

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
// eco-run fixture (plans/eco-run-jit-07-host-binary.md): the JIT stack map must be installed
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

`undefined_symbol.mlir` (lowers; 03's pre-check fails before `main`, naming it):

```mlir
module {
  llvm.func @eco_run_test_no_such_function() -> i64
  func.func @main() -> i64 {
    %r = llvm.call @eco_run_test_no_such_function() : () -> i64
    return %r : i64
  }
}
```

The late-failure cases use 05's `test/codegen/jit_lazy_late_failure.mlir` (M35b; 05 Design 14):
its `main` prints, then calls from a block not certain to run a function whose inline assembly is
not a valid instruction, so that unit fails only when it is lowered. No copy lives here.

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
       --local-package eco/system="$ROOT/system-kernel" \
       --local-package eco/experimental="$ROOT/experimental-kernel" \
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
<file>`); "no ready" = no file holding exactly `ready\n`; "failed" = the file holds exactly
`failed\n` (M35c); `L` = `$ROOT/test/codegen/jit_lazy_late_failure.mlir` (05's); `mode_line on`
etc. as in the helpers.

| name | command | asserts |
|---|---|---|
| `version` | `R --version` | 0; stdout starts `eco-run ` |
| `help` | `R --help` | 0; stdout contains `usage: eco-run`, `--jit-threads`, `--eager`, `--speculate` and `ECO_RUN_SPECULATE` |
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
| `late-lowering-failure` | `R F --verbose L` | 125; exactly one stderr line starts `eco-run: cannot lower or link `; on a lazy host the line `eco-run: guest main after` comes before it and the ready file is "failed"; no ready (on a platform-eager host the case asserts what `late-lowering-failure-eager` asserts) |
| `late-lowering-failure-eager` | `R F --verbose --eager L` | 125; a stderr line starts `eco-run: ` (05's `Backend` text naming the function); no `eco-run: guest main after` line; no ready file at all (the failure is before `main`) |
| `late-lowering-failure-speculate` | `R F --speculate=plan --jit-threads=4 L` | as `late-lowering-failure` (06 Design 8: a speculative failure is never reported; the unit is lowered again on its first call, and that failure takes the same path; on a platform-eager host as `late-lowering-failure-eager`) |
| `spec-failure-uncalled` (only `LAZY=1`) | `R F --verbose --speculate=plan --jit-threads=4 $ROOT/test/codegen/jit_spec_failure_uncalled.mlir` (06's fixture: `@bad` is reachable but never called) | 0; ready; no stderr line starts `eco-run: cannot lower or link`; the line `eco-run: speculative lowering failed for 1 units (lowered on first call)` when the speculative job reached `@bad`'s unit before exit (the case accepts its absence: timing) |
| `speculate-option` | `R --speculate=off M/exit_code.mlir`; `=plan`; `R --speculate=off --speculate=plan M/exit_code.mlir` | 37 each |
| `bad-speculate` | `R --speculate=fast M/exit_code.mlir`; `R --speculate M/exit_code.mlir`; `R --speculate=refs M/exit_code.mlir` (while 06 has not kept `refs`); `ECO_RUN_SPECULATE=fast R M/exit_code.mlir`; `ECO_RUN_SPECULATE= R M/exit_code.mlir` | 125 each; the fourth stderr has `eco-run: ECO_RUN_SPECULATE: expected off or plan, got 'fast'` |
| `speculate-verbose` (only `LAZY=1`) | `R --verbose --speculate=plan --jit-threads=2 M/exit_code.mlir`; `R --verbose --eager --speculate=plan M/exit_code.mlir`; `R --verbose --speculate=plan --jit-threads=1 M/exit_code.mlir`; `ECO_RUN_SPECULATE=off R --verbose --jit-threads=2 M/exit_code.mlir` | 37 each; stderr lines `eco-run: speculate: plan`; `eco-run: speculate: off (eager)`; `eco-run: speculate: off (one compile thread)`; `eco-run: speculate: off`. With `LAZY=0` one run, `R --verbose M/exit_code.mlir`: `eco-run: speculate: off (platform)` |
| `hello-O0`, `hello-O2` | `R -O0` / `-O2 HelloRun.mlir` | 0; `filt_out` is `Hello from eco-run`; `filt_err` empty |
| `hello-eager`, `hello-one-thread` | `R --eager HelloRun.mlir`; `R --jit-threads=1 HelloRun.mlir` | as `hello-O2` |
| `hello-speculate` | `R --speculate=plan --jit-threads=4 HelloRun.mlir`; `R --speculate=off --jit-threads=4 HelloRun.mlir`; `ECO_JIT_UNIT_MAX_OPS=0 R --speculate=plan --jit-threads=4 HelloRun.mlir` | as `hello-O2` |
| `hello-parity` | `R HelloRun.mlir` vs `HelloRun.exe` | equal `filt_out`, `filt_err`, status |
| `args` | `R --program-name=myprog ArgsRun.mlir -- a "" "two words" -- --verbose -O0` | `filt_out` lines `[myprog]`, `[a]`, `[]`, `[two words]`, `[--]`, `[--verbose]`, `[-O0]` |
| `args-default-name` | `R ArgsRun.mlir -- x` | first line `[ArgsRun]` |
| `args-test` (02's end-to-end argv check) | `R ArgsTest.mlir -- a b` | 0; `check_lines` of its `-- CHECK:` lines passes (`argv[0]` non-empty, `applicationPath` absolute, M6) |
| `args-parity` | `R --program-name=$WORK/ArgsRun.exe ArgsRun.mlir -- a b` vs `$WORK/ArgsRun.exe a b` | equal `filt_out` |
| `exit-set`, `exit-now` | `R ExitRun.mlir -- set 3`; `-- now 4` | 3; 4; `filt_out` `exiting` |
| `exit-now-125` | `R F ExitRun.mlir -- now 125` | 125 and ready |
| `exit-now-speculate` | `ECO_LOWERING_STATS_CSV=$WORK/x.csv R --report-lowering --speculate=plan --jit-threads=4 ExitRun.mlir -- now 4` | 4; `filt_out` `exiting`; the title exactly once (06's before-exit hook stopped speculation, then `atExit` printed); when `LAZY=1`, `csv_calls $WORK/x.csv 'eco-run: speculation'` = 1 |
| `exit-parity` | the two above vs `ExitRun.exe set 3`, `now 4` | equal status and `filt_out` |
| `deep-recursion` | see below; lazy and `--eager` | both 0, `filt_out` equal to native's at `D/2` |
| `stack-overflow-parity` | `R DeepRecursionRun.mlir -- $((2*D))` vs the `.exe` | both statuses above 128 and equal |
| `gc-small-nursery` | `ECO_HEAP_CONFIG=$ROOT/test/eco-run/small-nursery.json R GcChurnRun.mlir`, again with `--eager` and with `--jit-threads=1` | 0 each; with `<stats>` = 1 stdout **must** contain `Minor GC cycles:` with a count above 0 |
| `gc-small-nursery-parity` | same environment vs `GcChurnRun.exe` | equal `filt_out`, status |
| `gc-small-nursery-speculate` | same environment, `R --speculate=plan --jit-threads=4 GcChurnRun.mlir` | 0; `filt_out` equal to `GcChurnRun.exe`'s (collections while speculative jobs run, 06 Design 10) |
| `pipe-closed` | `{ R PipeRun.mlir; echo $? > $WORK/pj.rc; } \| head -c 0`; same for `PipeRun.exe` into `pn.rc` | equal statuses, neither 141 (SIGPIPE ignored by `initProgramProcess`) |
| `bad-heap-config` | `ECO_GC_THREAD=9 R F HelloRun.mlir` | 125; `eco-run: invalid heap configuration`; no ready; stdout empty |
| `delete-input` | copy `HelloRun.mlir` to `$WORK/del.mlir`; `ECO_LOWERING_STATS_CSV=$WORK/del.csv R --report-lowering --delete-input $WORK/del.mlir` | 0; hello output; `del.mlir` gone; when `LAZY=1`, `csv_calls $WORK/del.csv 'eco-run: units lowered after main'` >= 1 (units were lowered from the module after the file was gone) |
| `delete-input-after-read` | copy `invalid_syntax.mlir` to `$WORK/bad.mlir`; `R --delete-input $WORK/bad.mlir` | 125; `bad.mlir` gone (deleted after the read, before parsing, M5) |
| `report-lowering` | `ECO_LOWERING_STATS_CSV=$WORK/r.csv R --report-lowering HelloRun.mlir` | 0; `grep -c '=== eco-run lowering stats ==='` on stderr = 1; stderr has `MLIR parse + verify`, `MLIR lowering pipeline`, `JIT link + load`, `Runtime start`, `eco-run: process start to guest main`, `eco-run: units lowered after main`, `eco-run: lazy pauses`; `filt_out` exactly the hello line; `r.csv` has rows `phase,eco-run: process start to guest main,` and `phase,eco-run: units,`; the set of `phase,eco-run: ` names in `r.csv` equals the 21 rows of "The lowering report at exit" (the script lists them; none missing, none extra, 01's strict harness); when `LAZY=1`: `csv_calls ... 'eco-run: units lowered before main'` < `csv_calls ... 'eco-run: units'` and `csv_calls ... 'eco-run: lazy'` = 1 |
| `report-lowering-eager` | `ECO_LOWERING_STATS_CSV=$WORK/e.csv R --eager --report-lowering HelloRun.mlir` | 0; `csv_calls ... 'eco-run: units lowered after main'` = 0; `units lowered before main` calls = `units` calls; `eco-run: lazy pauses` calls = 0; `eco-run: lazy` calls = 0; `eco-run: speculation` calls = 0; `eco-run: speculative units lowered` calls = 0 |
| `report-lowering-exit` | `R --report-lowering ExitRun.mlir -- now 4` | 4; the title exactly once on stderr (printed by the `atexit` path) |
| `report-lowering-env` | `ECO_RUN_REPORT_LOWERING=1 R HelloRun.mlir` | 0; the title exactly once |
| `report-lowering-early-failure` | `R --report-lowering M/invalid_syntax.mlir` | 125; no title on stderr |
| `verbose` | `R --verbose HelloRun.mlir` | 0; stderr has lines starting `eco-run: preparing`, `eco-run: lazy: `, `eco-run: prepared`, `eco-run: speculate: `, `eco-run: guest main after`, `eco-run: lowered `; no line `eco-run: JIT session error` |
| `quiet` | `R HelloRun.mlir` | `filt_err` empty (nothing of `eco-run`'s own) |
| `http-server-kernel` (03 H4) | `ECO_TEST_PORT=<free> R HttpServerMethodsTest.mlir` | 0; `check_lines` of its `-- CHECK:` lines passes |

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
but does not exercise a lazy first call at depth; 05's own tests cover M33d precisely.

### Target and gate

Top-level `CMakeLists.txt`, after the `run-driver-cli-tests` block (`:1777-1789`):

```cmake
# run-eco-run-tests: the eco-run host's own checks (test/eco-run/run-eco-run-tests.sh,
# plans/eco-run-jit-07-host-binary.md). `full` runs it after the driver CLI checks.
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
`build/test/test`, `stress-test` and the quick `eco-run` leg of 10 once that exists).

## Acceptance criteria

- [ ] `cmake --build build --target eco-run` builds in the `build` preset; `eco-run` is in ALL.
- [ ] 03 H3: kernel counts 11 and 17, strong `eco_native_lower_and_link`, no `Eco_Kernel_` in the
      dynamic symbols, `check-jit-symbols` reports `eco-run: 0 shadowed`; `eco`'s link line
      unchanged on glibc.
- [ ] `run-eco-run-tests` prints no `FAIL` and exits 0, with `init-globals-order-*` (four),
      `exit-125-is-guest`, `late-lowering-failure`, `late-lowering-failure-eager`,
      `late-lowering-failure-speculate`, `spec-failure-uncalled`, `link-failure`, `mode-lazy`,
      `mode-eager-flag`,
      `mode-eager-env`, `speculate-option`, `bad-speculate`, `speculate-verbose`,
      `hello-speculate`, `exit-now-speculate`, `gc-small-nursery-speculate`, `delete-input`,
      `report-lowering`, `report-lowering-eager`, `report-lowering-exit`, `http-server-kernel`,
      `args-test`, `cache-switches-accepted`, `deep-recursion` and `gc-small-nursery` among the
      `PASS` lines.
- [ ] `gc-small-nursery` in the `build` preset (`ECO_GC_STATS` ON) saw `Minor GC cycles:` above 0.
- [ ] B-07 (step 5.2, 01's rule) prints `PASS`, or the plan stays `partial` with `remaining:
      "B-07: <line>"`.
- [ ] T-05 (both arms), LZ-S and LZ-L verdicts, the contract 3.7 memory table and 06's SP-1,
      SP-3 and SP-4 (and SP-2 or its skip) on the compiler (step 5.1) are recorded in "Results" with their run ids, or recorded as
      owed to a bootstrap (then `partial`); any default 5.1 changed is in `EcoSpeculation.h` /
      `EcoUnitScheduler.h` with its reason.
- [ ] Step 6's size record exists.
- [ ] Step 7's Docker check passed (user), or the plan stays `partial` naming it.
- [ ] No source in `runtime/src/jit/` writes `eco_primitive_boxes_permitted`; no
      `--whole-archive`, `ENABLE_EXPORTS` or `-force_load` in `EcoRun.cmake`.
- [ ] `grep -n 'split\|parallel-opt' runtime/src/jit/EcoRunDriver.cpp` finds no option of that
      name; `grep -n echoSessionErrors runtime/src/jit/EcoRunDriver.cpp` finds nothing; no file
      `test/eco-run/mlir/late_lowering_failure.mlir` exists.
- [ ] `;EcoRunHostContract;` row present with 6 fields.
- [ ] Front matter and the index's Part 4 row 07 updated (step 8 item 4).
- [ ] `/work/commit.txt` written, with no attribution trailer.

## Invariants and documentation

Read for this work: HEAP_020 (stack-map roots), HEAP_035 (CAF slots are JIT roots), HEAP_082
(`environmentConfig` is the one builder of the heap configuration), HEAP_104 `ProgramStartOrder`
(02), CGEN_102 `JitSymbolResolution` (03), HEAP_100 `StackMapSections` (04), CGEN_103
`ObjectFlavour`, CGEN_106 `JitLazyUnits` and HEAP_102 `JitLazyResolve` (05), `JitSpeculativeLowering`
(06; id from the master), REP_BOX_002, SYS_008. No allocator, codegen pass or engine code changes
here, except the two constants step 5.1 may change (`kDefaultSpeculatePolicy`,
`kDefaultJitThreadsCap`), which change no object and no row's text.

New row (M1: id SYS_009, row name `EcoRunHostContract`; six fields, no `;` inside a field; source
entries separated by `, `):

```
SYS_009;Runtime;EcoRunHostContract;enforced;ECO-RUN EXITS 125 WITH ONE LINE STARTING "eco-run: " ON STDERR FOR EVERY FAILURE IT DETECTS ITSELF, BEFORE OR AFTER THE GUEST'S main, AND ITS READY FILE HOLDS "ready\n" ONLY FROM JUST BEFORE main UNTIL SUCH A FAILURE (added 2026-12-15 via plans/eco-run-jit-07-host-binary.md). Before main: usage errors (a bad ECO_RUN_SPECULATE included), an invalid heap configuration, an unreadable file, MLIR that does not parse or verify, a failing pipeline or unit plan, symbols missing from the JIT table, a backend or link error of the stub block, the data unit, a start-up or pinned unit (every unit under --eager), a full code slab, LLVM fatal errors and bad-alloc reports, a malformed stack map and an unwritable ready file. After the guest started: a unit that fails to lower or link when it is requested (a unit whose speculative lowering failed is lowered again on its first call and only that failure counts) and an LLVM fatal error or bad-alloc report while a unit is lowered on demand. A failure of a speculative job is never reported and never ends the run: eco-run's fatal-error and bad-alloc handler calls absorbSpeculativeFatal first which parks that compile thread for ever (JitSpeculativeLowering). The line names the function whose call requested the unit, the ready file is first rewritten to "failed\n" (deleted only if the rewrite fails), stdio is flushed, and the process ends with _Exit(125), so no atexit handler, GC statistics or lowering report runs. LLVM's fatal-error and bad-alloc handlers are eco-run's for the whole run and no path of theirs calls exit. LLVM assertion failures and crashes are not detected: they end the process by their signal, never with 125. Otherwise eco-run exits with the guest's code or by the guest's signal. The run is lazy on Linux x86-64 unless --eager or ECO_JIT_EAGER=1, and eager on every other platform (--verbose prints "eco-run: lazy: off (platform)"). The guest's argv is the --program-name value (default the input path's stem) followed by every argument after the first --, set with eco_set_guest_argv before eco::runProgram, and System.applicationPath is eco-run's own path. eco-run never sets eco_primitive_boxes_permitted and never destroys its engine, the MLIR module or the input bytes before the process ends. It calls markMainStarted as the last action before main and finishForExit on every exit path that runs atexit handlers. The lowering report, when asked for, is printed once at exit after the engine stopped lowering and speculating, and only if main was entered;runtime/src/jit/EcoRunDriver.cpp, runtime/src/jit/eco_run_main.cpp, test/eco-run/run-eco-run-tests.sh
```

Documentation: `docs/eco-run.md` is 15's (it documents `--jit-threads`, `--eager`,
`--speculate`, `ECO_JIT_EAGER`, `ECO_RUN_SPECULATE` and the platform rule, contract row 15).
Comments in step 8.

## Risks and fallbacks

| risk | how it shows | what to do |
|---|---|---|
| B-07 fails (01's bound: to `main` within 1.5 x AOT parse + pipeline + 0.25 s, or first output later than AOT build + start) | `compare.py rules` FAIL; the row's `llvm_backend_s` (start-up units) or `start_s` dominates | report the phase table to the master; the levers are 05's (unit cap `ECO_JIT_UNIT_MAX_OPS`, compile threads, start-up unit size), not this host's; the plan stays `partial` |
| LZ-L fails on the compiler (01 D-8 predicts the risk) | `compare.py rules` LZ-L FAIL in `l03` | recorded and reported; the remedy is 06's policy or thread cap (step 5.1) or 05's levers, not this host |
| 06's Bench default is wrong for the compiler | SP-1 on the compiler prefers another policy | step 5.1 changes `kDefaultSpeculatePolicy` and records why (06's requirement on 07) |
| 05 does not turn an LLVM error diagnostic into a unit failure (N8) | `late-lowering-failure` exits 1 (LLVM's default) instead of 125 | a defect of 05 to fix there (its Design 12 handler on every unit's `LLVMContext`); the case stays red until then |
| 05's fixture boxes a primitive or relies on `ecoc` | step 4's hand run fails before `main` | a defect of 05's fixture (M35b: it serves 07 and 10 too); report it; no copy here |
| `finishForExit` waits long at exit | a guest that exits while speculative jobs run takes up to the longest uninterruptible stage of one unit longer to end (06 Design 9) | bounded by 06's SP-3 (at most 0.5 s), re-checked on the compiler in step 5.1; with one mutator no demand unit can be in flight at exit |
| `_Exit(125)` on a mid-run failure loses buffered output | missing last lines before the `eco-run:` line | `failUnit` flushes every stdio stream first (05 Design 14), and stdout and stderr are unbuffered (`initProgramProcess`) |
| an absorbed fatal error in a speculative job left an MLIR or LLVM lock held (06 Risks row 6) | a hang after the unit log's `spec` row `fatal`, or the `--verbose` exit line counts a failure | `--speculate=off`; the backend bug is fixed at its source; 15's crash report names parked threads |
| `report_fatal_error` holds its handler mutex while the handler runs (06 Design 8, UNVERIFIED) | 06's `JitSpec/FatalParks` hangs | 06's Risks row 9 fallback (fatal errors on speculative jobs then end the run with 125); `fatalLlvmError` needs no change, since `absorbSpeculativeFatal` decides |
| JIT frames over twice AOT frames | `deep-recursion` fails while native passes | report the frame sizes; the test depth becomes `D/4` only with the master's agreement |
| `ElmKernel_Http`'s `curl_global_init` constructor runs in every `eco-run` process (`HttpExports.cpp:1017-1021`) | start-up cost (OpenSSL set-up) for guests without HTTP | accepted; B-07 includes it; 01's start-up session measures it |
| `__register_frame` binds to libgcc's instead of LLVM libunwind's | GC misses JIT frames: `init-globals-order` or `gc-small-nursery` fails | `eco::llvm_libunwind` comes from `EcoRuntimeStatic` (PUBLIC, `:678`); step 3's `nm` check |
| the transitive system libraries do not cover a link (a platform without curl's targets) | undefined `curl_*`/`SSL_*` at the `eco-run` link | add exactly the missing ones as `eco_apply_unified_link` does for that platform |
| a name of 05's or 06's landed code differs from the table N1-N9 or "Uses from sub-plan 06" | step 2 does not compile | use the landed name; the behaviour listed is what matters; report a missing behaviour to the master |
| `eco-run` in ALL slows builds | longer `cmake --build build` | measured cost: one link like `ecoc`'s, 1.2 s and under 1 GB |
| a package download fails now and then in the Docker smoke | step 7's `eco make` fails although nothing is wrong with `eco-run` | the three-attempt loop of step 7 (as `docker/static-build.Dockerfile:313-319`) |
| glibc malloc in lowering on glibc builds (M17) | lowering slower or larger than `eco-boot-native` (jemalloc); the module stays resident | accepted by M17 (confirmed, M31 U5); recorded in 01's and 05's memory measurements |

## Contract changes

Items 1-6 and 8 were proposed in the lazy rewrite; the master accepted or superseded them as noted
(M34, M35). They are kept for the index rewrite.

1. **The lowering report is printed at exit, not from `beforeMain`** (M12 item 1, index 3.2).
   Adopted by 01 ("The lowering report", item 1).
2. **Reserved report rows.** 01 adopted this plan's ten `eco-run: ` rows with their spelling and
   added six; 06 adds five (M35m). This plan prints all 21 ("The lowering report at exit").
3. **The ready file after a 125 after `main` holds `failed\n`**; it is deleted only if the rewrite
   fails (M35c, replacing this plan's earlier "remove, else overwrite"). 10 treats "125 and no
   file holding exactly `ready\n`" as `eco-run`'s failure.
4. **Index 3.3:** the M33g row (`eco-run: cannot lower or link <function>: <error>`, 125, ready
   file `failed\n`, stdio flushed); LLVM fatal errors and bad-alloc reports are handled for the
   whole run, with a function name while a unit is lowered; on a speculative job the handler's
   first call, 06's `absorbSpeculativeFatal`, parks the thread and the run continues (06 Design
   8, M35s; the earlier ` (speculative)` tag is withdrawn); a speculative failure is never
   reported, and the unit is lowered again on its first call.
5. **Index 3.2:** the option list of contract 3.8 (`--jit-threads=<n>` 0..256, `--eager`) plus
   06's `--speculate=off|plan` (`refs` only if 06 keeps it); `--split` and `--parallel-opt` rejected as unknown options;
   `ECO_JIT_EAGER=1`, `ECO_RUN_SPECULATE`; the `--verbose` lines `eco-run: lazy: ...` and
   `eco-run: speculate: ...` of "Lazy and eager modes".
6. **Index 3.5, names of this plan:** `eco::run::PreparedProgram`, `prepareProgram`,
   `runPreparedProgram` (they replace the eager draft's `LoadedProgram`, `lowerAndLink`,
   `runLoadedProgram`), `HostState` (replaces `RunContext`), `reportPrepareError` (replaces
   `failLoad`), `finishRun`, `failUnit`, `markReadyFileFailed`, `fatalLlvmError`;
   `eco::run::EagerReason`, `eagerReason`, `lazyVerifiedHere` (now a wrapper of 05's
   `lazyUnsupportedReason`), `kMaxJitThreads` = 256, `Options::{jitThreads, eager,
   eagerFromEnvironment, speculate}`; `eco::LoweringStats::recordTotal`, `processEpoch`,
   `print(os, title)`. Removed from this plan: the fixture `late_lowering_failure.mlir` (M35b),
   `EcoJITOptions::verifyTranslation` and `objectCompiled` (gone with the IR path),
   `closedWorldPipelineOptions` / `runEcoToLLVMPipeline` (05's).
7. **B-07** is 01's (M35a); this plan's lazy-round proposal and its 1.25 x long-run rule are
   withdrawn. T-05 is evaluated in this plan's peak session; LZ-S and LZ-L are recorded here.
8. **CGEN_081**: the earlier amendment by this plan is withdrawn; any amendment is 05's.
9. **SP on the compiler (M35r):** 07 evaluates 06's SP-1 to SP-4 on the compiler through 01's
   `compare.py rules --sp-off/--sp-plan[/--sp-refs]/--sp-threads` (step 5.1); the earlier
   `compiler-rules` subcommand of a 06 script is withdrawn. SP-1 (b) is LZ-L on `compiler/self`
   only; `compiler/make-hello` is reported, not used.

## Open questions for the master

1. **Closed:** the speculation line on an eager platform is `eco-run: speculate: off (platform)`
   (06 Design 16 now says so, "07's wording").
2. **No report on a mid-run 125.** A report would need the print to run while compile threads may
   still record (forbidden by `LoweringStats.h:122-124`) and after the mutator was parked.
   Recommendation: none, as now. Assumed: none.
3. **Version string.** `eco-run --version` shows `version.txt` plus `-dev` (or the override), not
   `eco`'s `-dev-<hash>[-dirty]`. Recommendation: accept now, unify in 15 (`cmake/EcoVersion.cmake`).
   Assumed: accepted.

Resolved since the lazy rewrite: 05's names (now final, N1-N9), where the platform rule lives
(05's `lazyUnsupportedReason`), B-07's thresholds (01's, M35a).

## Requirements this plan places on later sub-plans (M29)

| plan | requirement |
|---|---|
| 09 | `eco run` passes `-O<n> --program-name=<p> (--cache-dir=<d> \| --no-cache) --delete-input <mlir> -- <args>` and nothing else: no `--split` or `--parallel-opt` (unknown options, 125), no `--jit-threads`, `--eager` or `--speculate` (`ECO_JIT_EAGER`, `ECO_RUN_SPECULATE` and `ECO_JIT_UNIT_MAX_OPS` reach `eco-run` through the environment) |
| 10 | 125 with no file holding exactly `ready\n` is `eco-run`'s failure, also after the guest started (the file then holds `failed\n`, M35c); the late-failure control uses 05's `test/codegen/jit_lazy_late_failure.mlir` (M35b), lazy and `--eager`; the eager leg passes `--eager`; the speculation legs pass `--speculate=<p>` through `ECO_RUN_EXTRA_FLAGS` or `ECO_RUN_SPECULATE` (M35n) |
| 13 | the cache lives in `prepareProgram` (through `LoadOptions::unitCache`, 05's per-unit stages); its writer never delays `finishRun` or the exit; cache sub-phases go under `JIT link + load`; its `cache-switches` case replaces `cache-switches-accepted` |
| 15 | documents `--jit-threads`, `--eager`, `--speculate=off\|plan`, `ECO_JIT_EAGER`, `ECO_RUN_SPECULATE`, the platform rule, the exit report and the `--verbose` exit line for absorbed speculative failures (this plan's `usageText()` already lists the three options); its crash report names compile threads parked by `absorbSpeculativeFatal` (06's requirement on 15); installs its crash reporter in `runTool` after `initProgramProcess()` and again after `installExitStatistics()`; uses this plan's final names (`prepareProgram`, `runPreparedProgram`, `HostState`, `reportPrepareError`), not the eager draft's `lowerAndLink`, `runLoadedProgram`, `RunContext`, `failLoad` |
| 08 | adds its private unwinder to `eco-run`'s link line in `EcoRun.cmake` (`target_link_libraries(eco-run PRIVATE eco::private_unwind)`, 08 step 4) |
