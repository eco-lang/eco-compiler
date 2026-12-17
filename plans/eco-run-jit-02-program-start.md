---
status: partial
updated: 2026-12-16
remaining: "the full gate (full, whole run-aot-e2e, --target bootstrap) on the user's go"
---

# `eco run` JIT 02: one program start sequence, and the guest argv override

Part of the series indexed in `plans/eco-run-jit.md`. Master rulings M1, M6, M7, M15, M24, M29, M33 (the lazy engine), M34 and M35
(`MASTER-DECISIONS.md`) are applied here.

**Changes in the lazy rewrite (2026-12-15).** The series now lowers a program lazily (M32, the
contract of M33): parsing and the whole-program MLIR pipeline stay up front, but each function's
LLVM work runs on its first call, a unit at a time, on the engine's compile threads (sub-plan 05,
the fifth plan to land, after this one). This plan's own code does not change: it lands before 05
and migrates today's eager hosts. What changed is the contract with the JIT hosts: the stub
block, the data unit, the start-up units (those of `__eco_init_globals` and `eco_main`) and any
pinned units are lowered and linked inside 05's `eco::jit::loadProgram`, before `runProgram`;
every later unit adds its stack-map section itself before any code can reach it (M33f), so a JIT
host's `installStackMap` hook means "the engine is ready", not "every map is here"; and from 05
on, `EcoRunner` and `ecoc -emit=jit` run on the lazy engine. The Final API, the order inside
`runProgram` and the steps are unchanged.

**Reconciliation (2026-12-15).** The JIT-host text now uses 05's final names: the ready check is
`LinkedProgram::stackMapsComplete()` (`LazyEngine::stackMapsComplete()`), which also executes a
core-serialising instruction on the calling thread, so it must run on the mutator, which
`installStackMap` does (D3); the stubs of `eco_main` and `__eco_init_globals` are
`LinkedProgram::entry` and `LinkedProgram::initGlobals`, valid when `loadProgram` returns; a
unit's initialisers run on a compile thread under the engine's link lock, after the unit's link
and before its slots are written (05 Design 5 "Initialisers", Design 9 step 6). HEAP_104's text
is aligned with 05's HEAP_102.

## Goal

When this plan is done:

- The runtime has **one** start sequence for an Elm program, `eco::runProgram(const
  eco::ProgramHooks &)`, in the new files `runtime/src/platform/ProgramStart.{hpp,cpp}`. It runs
  the steps every caller runs today (allocator, thread heap, kernel GC roots, stack map, module
  globals, effect managers, `main`, exit-time major GC, thread cleanup, exit code) in one fixed
  order. What differs between callers is passed in as hooks.
- Process setup is split in two (M7): `eco::initProgramProcess()` (unbuffered stdio, SIGPIPE
  ignored, the recorded main thread), safe to call first thing in any host's `main`; and
  `eco::installExitStatistics()` (the GC-statistics exit and signal handlers), which a host calls
  just before `runProgram`. `runProgram` does neither.
- `eco_entry.cpp` (native executables and the `eco` compiler itself), `EcoRunner` (the JIT test
  engine), `ecoc -emit=jit` and the embedding entry `eco_embed.cpp` all call `runProgram`. Each
  is migrated in its own step, with no change in behaviour that a test or user can see (the
  exceptions are listed per step; none is observable outside an error path).
- `EcoRunner::Options` has an opt-in `programThread` flag: run `main` on the 64 MiB program
  thread, with the caller's print destination and output capture carried onto it (M7). Default
  off, which is today's behaviour.
- The runtime has a guest argv override, `eco_set_guest_argv(int argc, const char *const *argv)`
  (C ABI, copies its input), and the `System` kernel returns the override, when one is set, as
  `env.args`.

Non-goals:

- The `eco-run` binary, its command line and exit statuses (sub-plan 07).
- Overriding `applicationPath`: under `eco-run` it is `eco-run`'s path (M6). It is documented.
- Making embedding hosts pass their `argc`/`argv` to the program. The code keeps showing the
  host's argv; the misleading `eco_embed.h` comment is corrected (M6).
- Multi-section stack maps (sub-plan 04) and the lazy engine (sub-plan 05). The `installStackMap`
  hook is specified so that it holds for `parse`/`parseInPlace` today, for hosts that add sections
  with 04's `addSection` before `runProgram`, and for the lazy engine, which keeps adding one
  section per unit while the program runs.
- A hook between `initThread` and `__eco_init_globals` (M15: none is added).

## Depends on / provides: the Final API (authoritative; every later sub-plan conforms to it)

Header `runtime/src/platform/ProgramStart.hpp`, namespace `eco`; source
`runtime/src/platform/ProgramStart.cpp`, compiled into the CMake targets `EcoRuntimeStatic`,
`EcoRunner` and `ecoc`. The header includes only `<cstddef>` and `<cstdint>`.

```cpp
namespace eco {

/// Stack size, in bytes, of the thread `runProgram` makes when `ProgramHooks::newThread` is set.
inline constexpr size_t kProgramStackSize = 64ULL * 1024 * 1024;

struct ProgramHooks {
    void *context = nullptr;   // passed to every hook that takes one; not otherwise used

    // Required. Registers the kernels' GC root scanners. Hosts that link the Eco kernel pass
    // &Eco_Kernel_register_all_gc_roots.
    void (*registerKernelGcRoots)() = nullptr;

    // Required. On return, Elm::globalStackMap() must hold the stack maps of every piece of
    // compiled Elm code that can run at that moment. Code linked later (a lazy JIT unit, 05)
    // must have its section added before any code can reach it (04's addSection; M33f), which
    // is the host's business, not runProgram's. The hook either installs the maps now (parse,
    // parseInPlace, or sub-plan 04's addSection), or, when the host added them to the map
    // before calling runProgram, only checks that the engine is ready and returns true. It must
    // not remove or replace sections the host added. Returns false if the program cannot run
    // safely; runProgram then stops with StackMapFailed. It runs on the mutator thread, the one
    // that then runs initGlobals and main, so per-thread work a JIT host must do before running
    // code other threads wrote belongs here (05's ready check executes a core-serialising
    // instruction).
    bool (*installStackMap)(void *context) = nullptr;

    // Optional. The program's __eco_init_globals, or null when it has none.
    void (*initGlobals)() = nullptr;

    // Required. Registers the effect managers. Hosts pass &eco_register_all_effect_managers.
    void (*registerEffectManagers)() = nullptr;

    // Optional. Runs last before main, after the exit code was reset to 0. Returning false
    // stops the run with BeforeMainFailed; neither callMain nor afterMain runs.
    bool (*beforeMain)(void *context) = nullptr;

    // Required. Calls the program's main and stores its 64-bit result in *mainValue. Returns
    // false if main could not be called (the host keeps its own error text in context).
    bool (*callMain)(void *context, int64_t *mainValue) = nullptr;

    // Optional. Runs after callMain returns, whether it returned true or false.
    void (*afterMain)(void *context) = nullptr;

    // true: run on a new thread of kProgramStackSize bytes (on the calling thread if the thread
    // cannot be created). false: run on the calling thread.
    bool newThread = true;

    // Run one major collection after main when ECO_GC_EXIT_MAJOR starts with '1'.
    bool honourExitMajorGc = true;
};

enum class ProgramStatus {
    Ran,               // main was called and returned
    BadHooks,          // a required hook was null; nothing was done, no heap was touched
    StackMapFailed,    // installStackMap returned false; main was not called
    BeforeMainFailed,  // beforeMain returned false; main was not called
    MainFailed,        // callMain returned false
};

struct ProgramResult {
    ProgramStatus status = ProgramStatus::BadHooks;
    int exitCode = 0;          // eco_get_exit_code() after cleanup when status == Ran; else 0
    int64_t mainValue = 0;     // what callMain stored when status == Ran; else 0
    bool onNewThread = false;  // whether the run used a thread of its own
};

// Unbuffered stdout and stderr, SIGPIPE ignored (POSIX), and the calling thread recorded with
// eco_set_process_main_thread (POSIX). Call it first in main, on the main thread, before any
// output. Installs no handler that prints anything. Later calls do nothing.
void initProgramProcess();

// Installs the GC-statistics exit handlers: an atexit handler, signal handlers for SIGABRT,
// SIGSEGV, SIGFPE, SIGILL, SIGINT, SIGTERM (plus SIGBUS, SIGQUIT on POSIX) and, on Windows, a
// console control handler. Does nothing without ENABLE_GC_STATS. A host calls it once its own
// work that may fail is done, just before runProgram. Later calls do nothing.
void installExitStatistics();

// Runs the program: the sequence of D3, on the thread newThread selects, and returns when
// main has returned (a program that calls exit does not return here). Must not overlap another
// run in this process. An exception from Elm::Allocator::initialize propagates (on a new
// thread that is std::terminate, as for a native executable today).
ProgramResult runProgram(const ProgramHooks &hooks);

} // namespace eco
```

Sequence inside `runProgram` on the chosen thread (D3): `Allocator::initialize`, `initThread`,
`registerKernelGcRoots`, `installStackMap` (false: `cleanupThread`, `StackMapFailed`),
`initGlobals` if set, `registerEffectManagers`, `eco_set_exit_code(0)`, `beforeMain` if set
(false: `cleanupThread`, `BeforeMainFailed`), `callMain`, `afterMain` if set (false from
`callMain`: `cleanupThread`, `MainFailed`), the `ECO_GC_EXIT_MAJOR` major collection if
`honourExitMajorGc`, `cleanupThread`, `exitCode = eco_get_exit_code()`, `Ran`.

Guest argv, in `runtime/src/allocator/RuntimeExports.{h,cpp}`:

```cpp
extern "C" void eco_set_guest_argv(int argc, const char *const *argv);
//   argc >= 0: the override becomes a copy of argv[0..argc); a null argv or argv[i] gives "".
//              argc == 0 is an override with no arguments. The caller need not keep argv alive.
//   argc <  0: clears the override; System reads the operating system's command line again.
//   Process-wide. Set it before runProgram; do not change it while a program runs.

namespace eco {
bool guestArgv(std::vector<std::string> &out);   // copies the override into out and returns
                                                 // true, or returns false (out untouched)
}
```

`EcoRunner`, in `runtime/src/codegen/EcoRunner.hpp`:

```cpp
struct Options {
    bool enableOpt = false;
    bool captureOutput = true;
    bool programThread = false;  // run main on a new kProgramStackSize thread; the calling
                                 // thread's print destination and capture follow it
};
```

How each host uses it:

| host | process setup | `newThread` | `honourExitMajorGc` | `callMain` |
|---|---|---|---|---|
| native executable (`eco_entry.cpp`) | `initProgramProcess()` then `installExitStatistics()`, both first in `main` (same effect as today) | true | true | `eco_main()` |
| `eco-run` (07) | `initProgramProcess()` first in `main`; `installExitStatistics()` just before `runProgram`, after 05's `loadProgram` (up-front lowering and linking) succeeded | true | true | the guest's `eco_main`, called **directly**: `linked.entry()`, the stub of `eco_main` as `int64_t (*)()` (05's `LinkedProgram::entry`) |
| embedding (`eco_embed.cpp`) | none (the host's process) | false (already on its own 64 MiB thread) | false | `eco_main()` |
| `EcoRunner` | none | `Options::programThread` (default false) | false | `invokePacked("main")`; from 05 on, `linked.entry()`, as `eco-run` |
| `ecoc -emit=jit` | none | false | false | `invokePacked("main")`; from 05 on, as `EcoRunner` |

`eco-run` maps every status other than `Ran` to `eco-run: <reason>` and exit 125 (M15).
`BeforeMainFailed` is the status for a failure in its `beforeMain`, where it writes the ready
file. (Under the lazy engine most lowering happens after `main` started, so the lowering report,
M12, is printed at exit with the run's totals; where and how is 07's and 15's business, not this
plan's.) A lowering or link failure **after** `main` started does not come back through
`runProgram`: the engine prints `eco-run: ...` and ends the process with 125 itself (M33g, 05).

### The statistics handlers, exactly (for sub-plan 15 and any later signal handler)

`installExitStatistics()` installs exactly what `installStatsHandlers` installs today
(`eco_entry.cpp:285-313`), moved without change. With `ENABLE_GC_STATS`:

| item | POSIX | Windows |
|---|---|---|
| exit | `std::atexit(atexitPrintStats)` | the same (`eco_entry`'s `main` ends with `TerminateProcess`, which skips it) |
| signals | SIGABRT, SIGSEGV, SIGBUS, SIGFPE, SIGILL, SIGINT, SIGTERM, SIGQUIT | SIGABRT, SIGSEGV, SIGFPE, SIGILL, SIGINT, SIGTERM |
| how | one `sigaction(sig, &sa, nullptr)` per signal: `sa.sa_handler = signalPrintStats` (one `int` argument, no `SA_SIGINFO`), `sa_mask` empty, `sa_flags = SA_NODEFER` and nothing else (no `SA_ONSTACK`, `SA_RESTART`, `SA_RESETHAND`) | CRT `std::signal(sig, signalPrintStats)`, plus `SetConsoleCtrlHandler(consoleCtrlHandler, TRUE)` |
| the previous action | **not saved and not chained**: it is replaced | the same |
| the handler | `std::signal(sig, SIG_DFL)`, the statistics printed once per process (and the P1 census report in census builds), then `std::raise(sig)`; not async-signal-safe (it takes the allocator's mutex and writes `std::cout`) | the same |

Without `ENABLE_GC_STATS` it installs nothing: every signal action and the `atexit` list stay as
they were. SIGPIPE is never in the list (`initProgramProcess` ignores it). The function runs its
body once per process (`std::call_once`); a later call neither installs nor restores anything.

What this means for a handler installed by a later sub-plan (15's crash reporter, M24): a handler
for one of these signals installed **before** `installExitStatistics()` is silently replaced. A
host that wants its own handler and the statistics installs it **after** `installExitStatistics()`
with `sigaction(sig, &mine, &prev)`, and chains by restoring `prev` (then returning from a hardware
fault, or re-raising a sent signal) or by calling `prev.sa_handler(sig)`; either way the statistics
handler prints and ends the process by `sig`. Because `prev` has no `SA_ONSTACK`, after a stack
overflow it cannot run on the exhausted stack and the kernel kills the process with the same
signal. A plan that changes these signals or flags states the change as a step of its own.

### What later sub-plans change in this code (M29)

Nothing in this plan forbids the following. Each is a step of the later plan, which lands after
this one.

- **05** (the lazy engine) moves `EcoRunner` and `ecoc -emit=jit` onto the lazy engine and
  rewrites their hook bodies, as `eco-run`'s (07, on 05's engine) are written from the start:
  - before `runProgram` the host calls `eco::jit::loadProgram(mlir, LoadOptions)`, which returns
    an `eco::jit::LinkedProgram` (05 Design 2 and 12): pipeline, unit plan, stub block, data
    unit, the start-up units (those of `__eco_init_globals` and `eco_main`) and the pinned units;
    under `--eager`, `ECO_JIT_EAGER=1` or `EcoRunner::Options::eager`, every unit. The
    initialisers of these objects run inside `loadProgram`, before the heap exists (contract
    item 4);
  - `installStackMap` does not parse anything: it returns `linked.stackMapsComplete()` (05's
    ready check, `LazyEngine::stackMapsComplete()`), true once every unit linked so far has
    added its section with 04's `addSection` and `verifySections()` passes. It also executes a
    core-serialising instruction (x86-64 `cpuid` with leaf 0, arm64 `isb`) on the calling
    thread, so that the mutator cannot run stale bytes of code the compile threads wrote (05
    Design 9, "Coherence"); this is why it must run on the mutator, which `installStackMap`
    does (D3). Units lowered later, while the program runs, add their own sections on a
    compile thread before any of their code can be reached (M33f), so "ready" is not
    "complete";
  - `hooks.initGlobals = linked.initGlobals` (the stub of `__eco_init_globals`, a `void (*)()`,
    null when the module defines none) and `callMain` stores `linked.entry()` (the stub of
    `eco_main`); both are valid when `loadProgram` returns, and calling them before
    `installStackMap` is the host's error (05 Design 12). `invokePacked` goes;
  - `beforeMain` ends with `linked.engine->markMainStarted()`, after 02's capture and
    print-destination work (05 Design 16); after `runProgram` returns the host calls
    `linked.finishForExit()` and then destroys the `LinkedProgram`;
  - the first call of a function whose unit is not lowered parks the mutator in the resolver
    (`eco_jit_resolve`) while a compile thread lowers it (M33d, M33e). This happens inside
    `callMain` or `initGlobals`, between `initThread` and `cleanupThread`, which `runProgram`
    does not notice. A lowering or link failure there ends the process (M33g): through
    `LoadOptions::lateFailure` in `eco-run` (07), and otherwise with one line
    `<fatalPrefix>cannot lower or link <function>: <error>`, a flush of stdio and
    `std::_Exit(125)` (05 Design 14; `EcoRunner`'s prefix is `EcoRunner: `, `ecoc`'s the
    default `eco-run: `).

  The contract items 3 and 4 below say what each host must have done before `runProgram`.
  `ProgramHooks` itself does not change, and neither does the order inside `runProgram`.
- **08** wraps the one `hooks.callMain(...)` call in `runOnThisThread` in a `noinline` helper that
  sets and clears the thread heap's walk floor (`ThreadLocalHeap::setStackWalkFloor`), and reads
  each mutator thread's stack bounds itself (`pthread_getattr_np` on the heap's own thread).
  This plan guarantees what that needs: `runOnThisThread` has exactly one call of `callMain`,
  made between `initThread` and `cleanupThread` (a thread heap exists), on whichever thread runs
  the program (the new 64 MiB thread, the calling-thread fallback, or the caller's thread for
  `EcoRunner`, `ecoc` and embedding), and that call is followed by more work (`afterMain`, the
  status checks), so it is not a tail call. `ProgramStart.cpp` defines no `noinline` macro.
- **15** installs its crash reporter again right after `installExitStatistics()` and chains to the
  statistics handler as above, and prepares its alternate signal stack from `eco-run`'s
  `beforeMain`, which runs on the mutator thread (D3 step 8).
- A later plan that needs a new hook appends a field to the end of `ProgramHooks` whose default
  (null or the current behaviour) keeps every existing host unchanged, and edits D6's table.

### Depends on, and the contracts with sub-plans 07, 10, 04 and 05

Depends on: nothing from earlier sub-plans (01, which lands first, adds scripts only).

Provides: everything in "Final API". CMake: `ProgramStart.cpp` joins the existing targets
`EcoRuntimeStatic`, `EcoRunner` and `ecoc` (all in `runtime/src/codegen/CMakeLists.txt`). No new
target, no new archive, no new file in the bundle, and `runProgram` links without the object that
defines C `main` (07's requirement). `RuntimeExports.cpp` is already in all three targets. No new
CLI flags or environment variables. `ECO_GC_EXIT_MAJOR` keeps its meaning and moves file.

Contract with sub-plan 07:

1. `eco-run`'s `main` calls `eco::initProgramProcess()` before it writes anything to stdout, and
   `eco::installExitStatistics()` only after the up-front lowering and linking have succeeded,
   immediately before `runProgram`. Its own failures before `main` therefore print no
   `[gc-stats]` block, and a crash inside LLVM up front is not reported as GC statistics. (A
   crash inside LLVM while a lazy unit is lowered, after `main` started, does reach the
   statistics handlers: the process is already the guest's. That is accepted; M33g's `SIGABRT`
   for an LLVM assertion is unchanged by it.)
2. It calls `eco_set_guest_argv` before `runProgram`. The argv is copied.
3. Before `runProgram`, 05's `loadProgram` has written the stub block and lowered and linked the
   data unit, the start-up units (those of `__eco_init_globals` and `eco_main`) and the pinned
   units (with `--eager`, every unit), and each of those units that holds code has added its
   stack-map section (M33f; the stub block and the data unit have none). That is what makes the
   `installStackMap` hook's "ready" (`linked.stackMapsComplete()`) true; the hook installs
   nothing itself, and its serialising instruction runs on the mutator (item "What later
   sub-plans change"). Every other unit is lowered on its first call, after `main` started, and
   adds its own section before any code can reach it. (On today's eager
   `EcoJIT`, until 05 lands, the **`main` lookup** is what guarantees that the code and its
   stack-map bytes exist: a lookup of `__eco_init_globals` compiles nothing when the module does
   not define it. Steps 3 and 4 below keep that.)
4. JIT module initializers (`llvm.global_ctors`) of the objects linked up front run before
   `runProgram`, so before the heap exists, as a native executable's C runtime runs them before
   `main()`. They must not touch the heap. The only one the backend emits is the call-census
   registration (`EcoBackend.cpp:389-400`, `eco_call_census_register`), added only by
   `emitObjectFile` and only when `ECO_CALL_CENSUS` is set at lowering time
   (`EcoBackend.cpp:196-200`, `:415-417`; `instrumentCallCensus` has no other caller), so
   today's in-memory JIT emits none, and 05's unit lowering emits one only if it reuses that
   path; it uses no heap. (PR 33 ran them after `initThread`; this plan does not follow it there.)
   05 keeps that path (in-memory emission keeps the registration, 05 Design 5 "Initialisers")
   and runs a unit's `.init_array` entries in order on the compile thread that links it, under
   the engine's link lock (so one at a time, which `eco_call_census_register` needs: it is not
   synchronised, `RuntimeExports.cpp:1390-1394`), after the link and before the unit's slots
   are written (05 Design 9 step 6). For the objects linked inside `loadProgram` that is before
   `runProgram` and before the heap exists; for a unit lowered lazily it is while the mutator is
   parked. They must not touch the heap. An initialiser that calls a stub fails its unit (`a
   unit initialiser called <n> through its stub`, 05 Design 5) instead of deadlocking.
5. It keeps `newThread = true` and `honourExitMajorGc = true` (the defaults), and calls the guest
   `main` directly inside `callMain`.
6. Any status other than `Ran` gives `eco-run: <reason>` and exit 125; on Windows it ends with
   `eco_terminate_process(result.exitCode)` as `eco_entry.cpp` does.
7. An invalid heap configuration makes `Elm::Allocator::initialize` throw on the mutator thread,
   which ends the process through `std::terminate`, as for a native executable. To report it as
   125 instead, `eco-run` calls `Elm::Allocator::environmentConfig(Elm::HeapConfig(), jitter)` on
   its main thread first, which throws the same error (`EcoRunner.cpp:332` shows the call).

Contract with sub-plan 10: the JIT harness child sets `EcoRunner::Options::programThread = true`
to run deep recursions as a native executable does (M7).

Contract with sub-plan 04/08: a host that adds sections with `StackMap::addSection` before
`runProgram` passes an `installStackMap` hook that only checks them (returns true when the
sections of everything linked so far are present); a host that adds them inside the hook does so
before returning true. A host that links more code while the program runs (the lazy engine) adds
each new section before any of that code can be reached (04's contract item 1, M33f), never calls
`parse` or `parseInPlace` once it has added a section (04's item 4), and never removes a unit's
section (units are never freed, M33f).

## Current state (verified 2026-12-14; citations re-checked 2026-12-15)

### C1. The native executable: `runtime/src/codegen/eco_entry.cpp`

- `main` (`eco_entry.cpp:338-400`): `setvbuf` stdout and stderr unbuffered (341-342);
  `installSigpipeIgnore()` (344, body 323-327: `signal(SIGPIPE, SIG_IGN)` outside Windows);
  `installStatsHandlers()` (345, body 289-313, only with `ENABLE_GC_STATS`; an empty function
  otherwise, 316); `eco_set_process_main_thread(pthread_self())` outside Windows (347-350); then
  a thread with a 64 MiB stack (`ECO_DEFAULT_STACK_SIZE`, 57) running `eco_main_thread`:
  `_beginthreadex` through a `WinAdapter` on Windows (354-373), `pthread_create` elsewhere
  (375-386). If the thread cannot be created, `eco_main_thread` runs on the calling thread (369,
  381). On Windows `main` ends with `eco_terminate_process(args.result)` (397); elsewhere it
  returns `args.result` (399).
- `eco_main_thread` (144-170): `Allocator::initialize()` (147), `initThread()` (148),
  `Eco_Kernel_register_all_gc_roots()` (150), `initStackMapFromSelf()` (152), `__eco_init_globals()`
  if linked (154-155), `eco_register_all_effect_managers()` (157), `eco_main()` (159),
  `majorGC()` if `ECO_GC_EXIT_MAJOR` starts with `1` (161-164), `cleanupThread()` (166),
  `result = eco_get_exit_code()` (168).
- `initStackMapFromSelf` (69-87): `findStackMapSection(nullptr)` then `parseInPlace(...,
  loadBase 0)`. A missing section is silent except under `ECO_GC_DEBUG`.
- Declarations (97-115): `__eco_init_globals` weak outside Windows, strong on Windows;
  `eco_main`, `eco_register_all_effect_managers`, `Eco_Kernel_register_all_gc_roots` strong.
- GC statistics (184-317): `printGCStatsOnce`, `atexitPrintStats` (which also honours
  `ECO_GC_EXIT_MAJOR` when the exiting thread still has a heap, 228-237), `signalPrintStats`
  (244-265, with the P1 census report under `P1_CENSUS_COMPILED`), `consoleCtrlHandler` on
  Windows (271-282).
- `eco_entry.cpp` is the only source of the archive `EcoEntryStatic`, with `eco_native_stub.cpp`
  (`runtime/src/codegen/CMakeLists.txt:705-708`). Every native executable and the `eco` compiler
  itself link it (`compiler/CMakeLists.txt:1051-1077` for `eco` on Linux;
  `EcoNativeDriver.cpp:1176-1199` for user programs).

### C2. EcoRunner: `runtime/src/codegen/EcoRunner.cpp`

- `Impl()` (129-135) initialises LLVM's target once and ignores SIGPIPE. No other process setup.
- `executeJIT` (211-310), on the **calling thread**: create the engine (234), register runtime
  symbols (243), `initialize()` (249), `initThread()` (250), `Eco_Kernel_register_all_gc_roots`
  if linked (253-254), **and also** `Eco_Kernel_Order_register_gc_roots` if linked (258-259) (the
  comment at 256-257 admits it runs twice when both are linked); look up `__eco_init_globals`
  (262) and call it (265). When the module defines `__eco_init_globals`, that lookup compiles the
  whole module; when it does not, the lookup fails without compiling anything and the `main`
  lookup (274) is the one that compiles (`ecoc.cpp:443-445` says the same; `runtime/src/jit/EcoJIT.h:121, 141-147`); effect managers (270);
  look up `main` and only then parse the stack map (273-283), so **the stack map is installed after
  `__eco_init_globals` and the effect managers have run**; start output capture (285-287);
  `eco_set_exit_code(0)` (289); `invokePacked("main")` (293), which also runs the module's
  initializers first; stop capture (295-297); `cleanupThread()` (299); exit code (308).
- The hook declarations are weak outside Windows (48-54).
- `EcoRunner::reset` (329-334) reinstalls the environment's heap configuration with
  `AllocatorTestAccess::reset`. Runs reuse the process; `EcoRunner.hpp:9-15` states the rules.
- The empty-stack-map case keeps the previous run's map (276-279); `EcoRunner.hpp:142-143`
  documents it.
- Output capture is per thread (`thread_local`, `EcoRunner.cpp:92-94`; `eco_set_output_stream`
  acts on "the calling thread", `runtime/src/allocator/RuntimeExports.h:71-76`). The E2E harness
  sets its own stream on the calling thread before `runFile` (`test/ElmE2ETestBase.hpp:1229-1236`).
  **So EcoRunner must keep running `main` on the calling thread.**
- The stdin-delay harness reads "the program starts" as "the exit code was reset to 0 just before
  `main`, after the JIT compile" (`test/ElmE2ETestBase.hpp:1329-1360`). The reset must stay after
  the compile and before `main`.

### C3. ecoc: `runtime/src/codegen/ecoc.cpp`

- `runJIT` (388-479), on the calling thread, no process setup: engine, symbols, `initialize`
  (423), `initThread`, both root hooks (426-430), `__eco_init_globals` lookup and call (433-439),
  effect managers (441), `main` lookup then stack-map parse (446-458), `invokePacked` (462), print
  `main() returned: N` (468), stack map size, `cleanupThread` (475), print completion (477). No
  `eco_set_exit_code(0)`. Returns 0 whatever exit code the program recorded.
- `Eco_Kernel_register_all_gc_roots` is a **weak empty definition** (113): ecoc does not link the
  Eco kernel, and ld64 refuses an undefined weak reference. `Eco_Kernel_Order_register_gc_roots` is
  weak outside Windows (118-122) and comes from `ElmKernel`.
- About 360 fixtures under `test/codegen` and `test/span-codegen` carry `%ecoc ... -emit=jit` RUN
  lines. `test/codegen/CodegenIsolatedTest.hpp:351-356` runs the plain ones in process through
  EcoRunner, and the rest (`not`, `env`, extra args, `UNSETENV`, `eco.crash`) as an `ecoc`
  subprocess (384-433). No fixture checks the `main() returned` line.

### C4. Embedding: `runtime/src/embed/eco_embed.cpp`, `eco_node_addon.cpp`, `test/aot_port_host.cpp`

- `eco_app_start` (`eco_embed.cpp:280-...`) makes its own 64 MiB thread (`ECO_EMBED_STACK_SIZE`,
  64; 317, 327) because the host must later join it. On it, `ecoEmbedThread` (220-256):
  `atexit(atexitStopEcoThread)` (223), `initialize` (225), `initThread` (226), kernel roots (227),
  `initStackMapForModuleContaining(&eco_main)` (228; warns on stderr if the section is missing),
  globals (229), effect managers (230), then embed-only setup: `PlatformRuntime` ready hook and
  pending flags (233-235), `Scheduler` embed mode, the Host hold, the activity hook (239-243); then
  `eco_main` (247), `cleanupThread` (249), exit code (250), `postReady` (254). No exit-time major
  GC, no stats handlers.
- `eco_node_addon.cpp:1357` and `test/aot_port_host.cpp:241` start programs only through
  `eco_app_start`. They are clients of the embed sequence, not copies of it.

### C5. PR 33's `EcoJitExec.cpp` (from `pr33.diff`, file diff starting at line 12641; not on this branch)

Order: parse and lower; `EcoJIT::create`; register symbols plus `eco_set_exit_code` /
`eco_get_exit_code`; `lookupPacked("main")` (compiles); **parse the stack map**; `initialize`;
`initThread`; both root hooks; `eco_set_exit_code(0)`; `engine->initialize()` (module
initializers, made public and error-returning by the PR); `__eco_init_globals` (an error if the
module defines it but the lookup fails); effect managers; the ready file; call `main` through the
packed pointer; `eco_get_exit_code()`; `cleanupThread`. It runs on `eco_entry.cpp`'s 64 MiB thread
because the PR re-enters through `eco_main_thread`. No exit-time major GC. Its comment states the
finding: "parse the stack map BEFORE running any Elm code (including __eco_init_globals), so GC
roots are visible if global initialization triggers a collection."

### C6. Comparison of the copies

| step | eco_entry | EcoRunner | ecoc | eco_embed | PR 33 EcoJitExec |
|---|---|---|---|---|---|
| stdio unbuffered | yes | no | no | no (host's) | yes (via eco_entry) |
| SIGPIPE ignored | yes | yes (in `Impl()`) | no | no | yes (via eco_entry) |
| GC-stats handlers | yes (`ENABLE_GC_STATS`) | no | no | no | yes (via eco_entry) |
| `eco_set_process_main_thread` | yes, POSIX | no | no | no | yes (via eco_entry) |
| mutator thread | new, 64 MiB; fallback caller | caller | caller | own new 64 MiB thread, joined by host | eco_entry's 64 MiB thread |
| compile before heap | n/a | no (after `initThread`) | no | n/a | yes |
| allocator + thread heap | 1 | 1 | 1 | 1 | 2 (after stack map) |
| kernel roots | aggregate, strong | aggregate + Order, weak | weak stub + Order | aggregate, strong | aggregate + Order |
| stack map | 2nd: own image, in place | **after globals and effect managers**, copy | **after globals and effect managers**, copy | 2nd: module of `eco_main`, in place | **first**, copy |
| `__eco_init_globals` | weak symbol | lookup | lookup | weak symbol | lookup, error if defined but missing |
| module initializers | C runtime, before `main()` | inside `invokePacked`, after globals | inside `invokePacked` | loader | before globals |
| effect managers | yes | yes | yes | yes | yes |
| embed platform setup | no | no | no | yes | no |
| `eco_set_exit_code(0)` | no | yes, before `main` | no | no | yes, before globals |
| ready marker | no | no | no | `postReady` | status file |
| output capture | no | optional, around `main` | no | no | no |
| entry call | `eco_main()` | `invokePacked("main")` | `invokePacked("main")` | `eco_main()` | packed pointer |
| exit-time major GC | `ECO_GC_EXIT_MAJOR` | no | no | no | no |
| `cleanupThread` | yes | yes | yes | yes | yes |
| exit code | `eco_get_exit_code()` after cleanup | same | ignored | same | same |
| Windows end | `eco_terminate_process` | n/a | n/a | n/a | n/a |
| reuse in one process | no | yes (`reset`) | no | no | no |

### C7. CMake assembly (`runtime/src/codegen/CMakeLists.txt`)

- `ecoc` (405-456) and `EcoRunner` (520-584) do not link `EcoRuntimeStatic`: each lists the
  runtime's sources itself (`../allocator/*.cpp`, `../platform/*.cpp`, `../embed/EcoValue.cpp`,
  `../embed/EcoBuilder.cpp`). `ecoc` links `EcoDialect EcoPasses ElmKernel` and the JIT library set
  (477-482); `EcoRunner` links the same, `PUBLIC` (579-584).
- `EcoRuntimeStatic` (620-664) is the runtime archive of every native program. It links nothing
  but libunwind and curl (678-689).
- `EcoEntryStatic` (705-708) = `eco_entry.cpp` + `eco_native_stub.cpp`; `EcoEmbedStatic`
  (720-723) = `eco_embed.cpp` + `eco_native_stub.cpp`.
- Layering. Kernel archives depend on the runtime (they include `allocator/RuntimeExports.h` and
  call into it). `EcoEntryStatic` and `EcoEmbedStatic` depend on both. `EcoRuntimeStatic` itself
  references no kernel symbol. `eco_register_all_effect_managers` is defined in `ElmKernel`
  (`elm-kernel/src/EffectManagerRegistry.cpp:13`); `Eco_Kernel_register_all_gc_roots` in
  `EcoKernel_MVar` (`eco-kernel/src/eco-kernel/MVarExports.cpp:82-86`).
- A weak reference does not pull an archive member, and lld keeps the first weak definition it
  finds (`compiler/CMakeLists.txt:1067-1072`). Turning `eco_entry.cpp`'s strong reference to
  `Eco_Kernel_register_all_gc_roots` into a weak one could silently drop the MVar root scanner.
- `test` and `stress-test` link `EcoRunner` and `EcoKernel_MVar` whole
  (`test/CMakeLists.txt:265-330`, `388-408`). They are the only consumers of `EcoRunner`.
- Linux links user executables inside `--start-group` (`EcoNativeDriver.cpp:1180`), macOS
  force-loads the entry archive and lists the runtime after it (`EcoNativeDriver.cpp:654-655`),
  Windows `/WHOLEARCHIVE`s the entry archive (790-791). A new member of `EcoRuntimeStatic` that the
  entry archive references resolves on all three.

### C8. Kernel GC-root hooks

`Eco_Kernel_register_all_gc_roots` calls the MVar hook and then the Order hook if linked
(`MVarExports.cpp:82-86`). The Order hook calls `Utils::initOrderSingletons()`
(`elm-kernel/src/core/UtilsExports.cpp:219-221`), which is empty
(`elm-kernel/src/core/Utils.cpp:31`). On Windows the Order hook is a strong declaration with a
no-op `/alternatename` default (`runtime/src/codegen/eco_order_weak_stub_win32.cpp`), linked into
`test` on Windows (`test/CMakeLists.txt:247-251`).

### C9. How `System` gets argv

- `Eco::System::processArgs()` (anonymous namespace, `system-kernel/src/eco-system/System/
  System.cpp:130-151`): `_NSGetArgc`/`_NSGetArgv` on macOS, `/proc/self/cmdline` on Linux,
  `__argc`/`__argv` on Windows, empty elsewhere. Not cached: read on every call.
- Its only caller is `systemEnvironmentNow()` (231-258), which returns
  `((platform, arch, appPath), (argv, startMillis), (stdin, stdout, stderr))`. It is called by
  `Eco_Kernel_System_environmentNow` (`SystemExports.cpp:18-22`, while `System.program`'s flags
  are decoded) and by the `environment` Task body (`System.cpp:260-263`). Elm reads it in
  `fromKernel` (`system-kernel/src/System.elm:327-331`).
- No other kernel or runtime file reads the command line (grep of `runtime/src`,
  `*-kernel-cpp/src` for `cmdline`, `_NSGetArgv`, `__argv`).
- `applicationPath()` (`System.cpp:98-125`, body from 102) reads `/proc/self/exe`, `_NSGetExecutablePath`, or
  `eco::platform::currentExecutablePath()` on Windows. Under `eco-run` it is `eco-run`'s path,
  and stays so (master ruling M6): a documented difference from a native executable.
  Other readers of the executable path: `StackMapSection.hpp:135-163` (finds the stack map of
  the running image: `eco-run`'s own, not the guest's), `RuntimeExports.cpp:429` (cons-site dump
  base), `EcoBootConfig.cpp:40-43` (the driver's runtime-file lookup). None needs the guest's
  name.
- Embedding: `eco_app_start` stores `argc`/`argv` (`eco_embed.cpp:298-299`) but nothing reads
  them, although `runtime/include/eco/eco_embed.h:72-73` says they are "the arguments the program
  reads as its command line". `System.hpp:31-32` and `System.elm:119-123` say the opposite (an
  embedded program sees the host's argv), and that is what the code does. This plan keeps the code and
  corrects the header (step 6), as ruled (M6).
- PR 33 put the override in `eco_entry.cpp` (`eco_runtime_get_guest_args(char ***)`, returning
  argc or -1) and read it in `System.cpp` through a weak reference with a Windows `/alternatename`
  default (`pr33.diff:16466-16477`, `16642-16668`). The weak trick was needed only because the
  getter lived in the entry archive, which embedding hosts do not link.

### C10. Existing coverage

| user | covered by |
|---|---|
| native executables (`eco_entry`) | AOT E2E (`run-aot-e2e`, about 1,640 programs: output and exit codes); bootstrap (`--target bootstrap`: the `eco` compiler is an `eco_entry` program and recurses deeply when it compiles itself) |
| `eco` compiler as a program | bootstrap; the native-driver CLI checks in `full` |
| EcoRunner | JIT E2E in `test` (`full`, about 3,440 programs), the in-process codegen fixtures |
| ecoc | subprocess codegen fixtures in `test` (`CodegenIsolatedTest.hpp:384-433`) |
| embedding (`eco_app_start`, `ecoEmbedThread`) | the Node addon tests (target `run-node-addon-tests`, `CMakeLists.txt:1761-1775`, in `full`) and the port programs that `run-aot-e2e` lowers to a `.so` and runs under `aot-port-host` (`test/aot_e2e_main.cpp:456-497`: a test that declares one of the harness port pairs, `echoOut`/`echoIn`, `emitOut`/`emitIn`, `directOut`/`directIn`, or `sealNamed`, `sealNamedStale`, `lendOut`). The `test/embed/*` unit tests in `test` (`EcoValueTest`, `EcoBuilderTest`, `EcoJsonDriverTest`, `EcoCppTest`) never call `eco_app_start`, so they do not cover the start sequence. |
| `env.args` | `test/eco-system/src/ArgsTest.elm`, `SystemEnvironmentWorkerTest.elm` (JIT and AOT): at least one arg, `argv[0]` non-empty |
| 64 MiB stack | nothing direct; only the bootstrap |
| `ECO_GC_EXIT_MAJOR`, stats handlers, SIGPIPE ignore in executables | nothing direct |

## Design

### D1. Where the sequence lives

`runProgram` goes into the runtime, in a new pair `runtime/src/platform/ProgramStart.{hpp,cpp}`,
compiled into `EcoRuntimeStatic`, `EcoRunner` and `ecoc`. It must be reachable from all four
callers and from `eco-run`. Rejected alternatives:

- **`EcoEntryStatic`.** It holds C `main()`; `eco-run`, `EcoRunner` and `ecoc` have their own
  `main` or are libraries.
- **A new archive** (for example `EcoProgramStartStatic`). It adds a file to the bundle, to the
  driver's link lines on three platforms and to the release layout, for no gain over D2.

### D2. No kernel symbols in the runtime: the kernel hooks are hook fields

`EcoRuntimeStatic` references no kernel symbol today (C7; `nm` of
`build/runtime/src/codegen/libEcoRuntimeStatic.a` shows no undefined `Eco_Kernel_*` or
`eco_register_all*`). If `ProgramStart.cpp` called `Eco_Kernel_register_all_gc_roots` and
`eco_register_all_effect_managers` itself, the runtime archive would depend on two kernel
archives, and each caller's choice of strong, weak or stub declaration (C1, C2, C3, C8) would have
to become one choice for all. A weak reference is wrong for native executables: a weak reference
does not pull an archive member, and native executables and `eco` pull `MVarExports.o` only
through `eco_entry.cpp`'s strong reference (C7), so the MVar root scanner could silently vanish.

So each caller passes both registrars as required function pointers and keeps its own
declarations exactly as today: `eco_entry.cpp` and `eco_embed.cpp` pass the strong symbols;
EcoRunner and ecoc pass a small local function that does what their code does today (both hooks,
null-checked). `runProgram` refuses hooks with a required field missing (`BadHooks`); PS-7 tests it.

### D3. The order, justified

Process level, `initProgramProcess()`, once per process, on the thread that runs `main`:

1. `setvbuf(stdout/stderr, _IONBF)`: C requires `setvbuf` before any other operation on the
   stream, so it is first.
2. Ignore SIGPIPE (POSIX): before any Elm code can write to a pipe.
3. `eco_set_process_main_thread(pthread_self())` (POSIX): before the mutator thread exists, so no
   reader races the write (`eco_entry.cpp:348`).

`installExitStatistics()`, once per process, separately (M7): the statistics print to stdout and
stderr at exit and on fatal signals. For `eco_entry.cpp` nothing runs between process setup and
`runProgram`, so it calls both functions first, exactly as today. A host that does fallible work
of its own first (`eco-run`: argument parsing, lowering, linking) calls it after that work, so that
its own `exit(125)` or a crash inside LLVM does not print a `[gc-stats]` block. It must still come
before the mutator thread starts, so that a crash in the program prints the statistics.

Program level, `runProgram`, on the mutator thread:

1. `Allocator::instance().initialize()`: idempotent (`Allocator.cpp:224-226`), so a second run in
   the same process (EcoRunner) keeps the heap its `reset` installed.
2. `initThread()`: makes this thread the one mutator (HEAP_007).
3. `registerKernelGcRoots()`: adds root scanners to the allocator's root set, which needs step 1,
   and must come before anything that can allocate (steps 5 to 7).
4. `installStackMap(context)`: so that **no collection inside a compiled frame can see a missing
   map**. `__eco_init_globals` (step 5) is compiled code; the program's own code comes in step 9.
   This is the native order (C1) and the order PR 33 chose (C5). EcoRunner and ecoc install it
   today after steps 5 and 6 (C2, C3). That is a latent hazard, not an observed bug: step 6 is
   kernel C++ with no JIT frame on the stack, and `__eco_init_globals` registers only the type
   graph (HEAP_035), so no collection inside a JIT frame happens before the old install point.
   Moving the install earlier is **hardening**, behaviour-preserving for every passing test, so the
   rule "expose a bug as a failing test first" does not apply. For today's eager JIT host the
   bytes exist only after the `main` lookup has compiled the module, which is why compiling comes
   before `runProgram` (contract item 3). Under the lazy engine (05) the hook
   (`linked.stackMapsComplete()`) confirms the sections of the units linked up front and
   executes the core-serialising instruction on this, the mutator, thread before step 5 runs
   the first compiled code; a unit lowered later adds its section before its code
   can be reached (M33f), so the rule "no collection inside a compiled frame sees a missing map"
   holds for the whole run, not only at this step.
5. `initGlobals()` if not null: the program's own roots, before any code reads a global.
6. `registerEffectManagers()`: after the roots and globals, as in every copy today.
7. `eco_set_exit_code(0)`: just before `main` and after the up-front compile (under the lazy
   engine, units first called later are lowered after this point, while `main` runs). The
   stdin-delay harness reads this reset as "the program starts" (C2). In a fresh process the code is already 0 (its only
   other writers are `System.cpp:287, 302` and EcoRunner), so for `eco_entry` and embedding this
   changes nothing.
8. `beforeMain(context)` if set: `eco-run`'s ready file, EcoRunner's output
   capture (and with `programThread`, the carried print destination), embedding's platform and
   scheduler setup. It is last so that "ready" means everything but `main` has succeeded.
9. `callMain(context, &mainValue)`.
10. `afterMain(context)` if set, also when step 9 failed (EcoRunner stops capture on both paths
    today, `EcoRunner.cpp:295-297`).
11. If `honourExitMajorGc` and `ECO_GC_EXIT_MAJOR` starts with `1`: `majorGC()`. Needs the heap,
    so before step 12.
12. `cleanupThread()`, on every path after step 2.
13. `exitCode = eco_get_exit_code()`, after cleanup, as `eco_entry.cpp:166-168`.

A program that calls `exit` from Elm leaves during step 9; nothing after it runs, as today. The
`atexit` statistics handler (if installed) still runs its own exit-time major collection
(`eco_entry.cpp:228-233`); that code moves unchanged.

What `runProgram` does not do: compile, look up symbols, run JIT module initializers, choose argv,
install process handlers, end the process. EcoRunner and ecoc keep running module initializers
inside `invokePacked`, unchanged until 05. 05's `loadProgram` runs those of the up-front objects
before `runProgram`, and a later unit's at its link (contract item 4).

### D4. Header

The header is the "Final API" block above, with the comments turned into `///` doc comments. The
choice of plain function pointers plus one `context` (not `std::function`) matches the runtime's
other hooks (`Scheduler::ActivityHook`, `PlatformRuntime::ReadyHook`), lets captureless lambdas
convert, and keeps the header free of runtime and standard-library headers.

### D5. Source

```cpp
// runtime/src/platform/ProgramStart.cpp
#include "ProgramStart.hpp"

#include "../allocator/Allocator.hpp"
#include "../allocator/GCStats.hpp"
#include "../allocator/P1Census.hpp"
#include "../allocator/RuntimeExports.h"

#include <atomic>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <iostream>
#include <mutex>

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <process.h>   // _beginthreadex
#include <io.h>        // _write, _fileno
#else
#include <pthread.h>
#include <unistd.h>
#endif

namespace {

// --- moved verbatim from eco_entry.cpp:172-327, with their comments ---
// g_stats_printed, printGCStatsOnce, atexitPrintStats, signalPrintStats, consoleCtrlHandler
// (Windows), installStatsHandlers (both #if ENABLE_GC_STATS variants), installSigpipeIgnore.

bool exitMajorRequested() {
    const char *v = std::getenv("ECO_GC_EXIT_MAJOR");
    return v && v[0] == '1';
}

struct RunState {
    const eco::ProgramHooks *hooks;
    eco::ProgramResult result;
};

// D3 steps 1 to 13, on the calling thread.
void runOnThisThread(RunState &st) {
    const eco::ProgramHooks &h = *st.hooks;
    auto &alloc = Elm::Allocator::instance();
    alloc.initialize();
    alloc.initThread();
    h.registerKernelGcRoots();
    if (!h.installStackMap(h.context)) {
        alloc.cleanupThread();
        st.result.status = eco::ProgramStatus::StackMapFailed;
        return;
    }
    if (h.initGlobals) h.initGlobals();
    h.registerEffectManagers();
    eco_set_exit_code(0);
    if (h.beforeMain && !h.beforeMain(h.context)) {
        alloc.cleanupThread();
        st.result.status = eco::ProgramStatus::BeforeMainFailed;
        return;
    }
    int64_t mainValue = 0;
    const bool called = h.callMain(h.context, &mainValue);
    if (h.afterMain) h.afterMain(h.context);
    if (!called) {
        alloc.cleanupThread();
        st.result.status = eco::ProgramStatus::MainFailed;
        return;
    }
    if (h.honourExitMajorGc && exitMajorRequested()) alloc.majorGC();
    alloc.cleanupThread();
    st.result.status = eco::ProgramStatus::Ran;
    st.result.mainValue = mainValue;
    st.result.exitCode = eco_get_exit_code();
}

void *threadEntry(void *arg) {
    runOnThisThread(*static_cast<RunState *>(arg));
    return nullptr;
}

} // namespace

namespace eco {

void initProgramProcess() {
    static std::once_flag once;
    std::call_once(once, [] {
        std::setvbuf(stdout, nullptr, _IONBF, 0);
        std::setvbuf(stderr, nullptr, _IONBF, 0);
        installSigpipeIgnore();
#if !defined(_WIN32)
        eco_set_process_main_thread(pthread_self());
#endif
    });
}

void installExitStatistics() {
    static std::once_flag once;
    std::call_once(once, [] { installStatsHandlers(); });   // empty without ENABLE_GC_STATS
}

ProgramResult runProgram(const ProgramHooks &hooks) {
    RunState st{&hooks, {}};
    if (!hooks.registerKernelGcRoots || !hooks.installStackMap ||
        !hooks.registerEffectManagers || !hooks.callMain) {
        st.result.status = ProgramStatus::BadHooks;
        return st.result;
    }
    if (!hooks.newThread) {
        runOnThisThread(st);
        return st.result;
    }
#if defined(_WIN32)
    struct WinAdapter {
        static unsigned __stdcall run(void *a) { threadEntry(a); return 0; }
    };
    uintptr_t th = ::_beginthreadex(nullptr, kProgramStackSize, &WinAdapter::run, &st, 0, nullptr);
    if (th == 0) {
        runOnThisThread(st);
    } else {
        ::WaitForSingleObject(reinterpret_cast<HANDLE>(th), INFINITE);
        ::CloseHandle(reinterpret_cast<HANDLE>(th));
        st.result.onNewThread = true;
    }
#else
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setstacksize(&attr, kProgramStackSize);
    pthread_t thread;
    if (pthread_create(&thread, &attr, threadEntry, &st) != 0) {
        runOnThisThread(st);
    } else {
        pthread_join(thread, nullptr);
        st.result.onNewThread = true;
    }
    pthread_attr_destroy(&attr);
#endif
    return st.result;
}

} // namespace eco
```

`onNewThread` is written after the join; nothing reads `st.result` concurrently. The thread code
and its fallback are `eco_entry.cpp:354-387` with names changed.

### D6. Each caller's hooks

| field | eco_entry | EcoRunner | ecoc | eco_embed | eco-run (07) |
|---|---|---|---|---|---|
| `registerKernelGcRoots` | `&Eco_Kernel_register_all_gc_roots` (strong) | local fn: both hooks, null-checked, as `EcoRunner.cpp:252-259` | local fn: both hooks as `ecoc.cpp:426-430` | `&Eco_Kernel_register_all_gc_roots` | `&Eco_Kernel_register_all_gc_roots` |
| `installStackMap` | `initStackMapFromSelf` (stays in eco_entry), true | parse `getStackMapData()` if not empty, true | as EcoRunner | `initStackMapForModuleContaining(&eco_main)`, true | `linked.stackMapsComplete()` (05's ready check): true once every unit linked so far (data, start-up and pinned units) has added its section and `verifySections()` passes; executes the serialising instruction on the mutator; parses nothing |
| `initGlobals` | `__eco_init_globals` (weak; null when absent) | looked up before `runProgram`, or null | as EcoRunner | `__eco_init_globals` | `linked.initGlobals`: the stub of `__eco_init_globals`, or null when the module defines none (its unit is linked up front) |
| `registerEffectManagers` | `&eco_register_all_effect_managers` | same | same | same | same |
| `beforeMain` | none | carry the print destination if `programThread`; start capture if `captureOutput` | none | platform + scheduler setup (`eco_embed.cpp:233-243`) | write the ready file and call `linked.engine->markMainStarted()` (07 orders the two; the lowering report is printed at exit, 07) |
| `callMain` | `*v = eco_main()` | `invokePacked("main", {v})`, error text kept | as EcoRunner | `*v = eco_main()` | `*v = linked.entry()`, the stub of `eco_main` as `int64_t (*)()` (its unit is linked up front) |
| `afterMain` | none | stop capture into `RunResult::output`; reset the print destination if `programThread` | none | none | none |
| `newThread` | true | `programThread` | false | false | true |
| `honourExitMajorGc` | true | false | false | false | true |

### D7. EcoRunner's `programThread` (M7)

Off by default: EcoRunner then runs `main` on the calling thread exactly as today. On:
`hooks.newThread = true`. Two pieces of per-thread state must follow `main` to the new thread:

- **The print destination.** `eco_set_output_stream` is per thread (`tl_output_stream`,
  `RuntimeExports.cpp:104`). The E2E harness sets its stream on the calling thread before
  `runFile` (`ElmE2ETestBase.hpp:1229-1236`). EcoRunner reads `eco_get_output_stream()` on the
  calling thread before `runProgram`, sets it on the mutator thread in `beforeMain`, and resets
  the mutator's destination to null in `afterMain`.
- **Capture** (`captureOutput`). `startOutputCapture` and `stopOutputCapture` use thread-local
  buffers (`EcoRunner.cpp:92-94`). Both are called inside the hooks, so both run on the mutator
  thread, and `stopOutputCapture`'s string is stored into `RunResult::output`. Capture overrides
  the carried destination for the run, as on one thread today.

Other state the harness sets before a run is process-wide, not per thread: `setRunFlags`
(`ElmE2ETestBase.hpp:850-855`) writes a global and `PlatformRuntime`'s flags producer; neither
`Scheduler` nor `PlatformRuntime` records an owning thread (grep of `Scheduler.{hpp,cpp}`,
`PlatformRuntime.{hpp,cpp}` for `pthread_self`, `get_id`). The runtime's other `thread_local`
caches (literal table, list scratch, string scratch) belong to the mutator and start fresh on the
new thread. `isCapturingOutput()` asked on the calling thread during a `programThread` run returns
false; nothing in the tree calls it during a run.

### D8. Guest argv

Storage in the runtime, `RuntimeExports.cpp`, beside the exit code (217-247):

```cpp
namespace {
std::mutex g_guest_argv_mu;
bool g_guest_argv_set = false;            // guarded by g_guest_argv_mu
std::vector<std::string> g_guest_argv;    // guarded by g_guest_argv_mu
} // namespace

extern "C" void eco_set_guest_argv(int argc, const char *const *argv) {
    std::lock_guard<std::mutex> lock(g_guest_argv_mu);
    g_guest_argv.clear();
    g_guest_argv_set = argc >= 0;
    for (int i = 0; i < argc; ++i)
        g_guest_argv.emplace_back(argv && argv[i] ? argv[i] : "");
}

namespace eco {
bool guestArgv(std::vector<std::string> &out) {
    std::lock_guard<std::mutex> lock(g_guest_argv_mu);
    if (!g_guest_argv_set) return false;
    out = g_guest_argv;
    return true;
}
} // namespace eco
```

Declarations in `RuntimeExports.h`: `eco_set_guest_argv` inside the `extern "C"` block, in the
"Process exit code and main thread" section (`RuntimeExports.h:82-102`); `eco::guestArgv` after the
`extern "C"` block, with `<string>` and `<vector>` added to the includes.

`const char *const *` instead of the index's `char **`: the function copies, and `eco-run` holds
`std::vector<std::string>`, from which only `const char *` is available. A `char **` argument
still converts implicitly, so native-style callers need no cast.

Reader, `System.cpp` `processArgs()`:

```cpp
std::vector<std::string> processArgs() {
    std::vector<std::string> out;
    if (eco::guestArgv(out)) return out;   // eco-run's guest argv (plans/eco-run-jit-02)
#if defined(__APPLE__)
    ...  // unchanged
```

Why not PR 33's form: its getter lived in the entry archive, so the kernel needed a weak reference
plus a Windows `/alternatename` default (C9). The runtime is linked into every program, embedding
hosts included, so a plain reference works on every platform, and the kernel depending on the
runtime is the existing direction (C7). The copy removes any lifetime rule for the caller.

`argv[0]` is whatever the host passes (`eco-run`: `--program-name`, M6). `applicationPath` is not
overridden (M6) and is documented in `System.elm` and `System.hpp` (step 6).

### D9. Platform differences kept

- **Windows:** `_beginthreadex` with the 64 MiB size and the `WinAdapter`; no SIGPIPE; the stats
  handlers use CRT `signal` for six signals plus `SetConsoleCtrlHandler`; no
  `eco_set_process_main_thread`; `__eco_init_globals` is a strong declaration in `eco_entry.cpp`;
  the process ends with `eco_terminate_process` in the host's `main`, not in `runProgram`. The
  Order hook keeps its `/alternatename` stub: EcoRunner's and ecoc's local root functions keep their
  `#if defined(_WIN32)` declarations verbatim. `argv` from `__argc`/`__argv` unless overridden.
- **macOS arm64:** `ProgramStart.cpp` has no undefined weak references (D2), so ld64's refusal of
  them (C3) does not arise. `pthread_attr_setstacksize(64 MiB)` is valid on a secondary thread (the
  main thread cannot grow past the 64 MiB hard limit, hence the new thread). `argv` from
  `_NSGetArgv` unless overridden.
- **Linux static musl:** musl's default thread stack is 128 KiB, so the explicit size is kept.
  No TLS is added (`test/scripts/check-static-tls.sh` budget).
- **Linux glibc:** as musl, with an 8 MiB default.

### D10. GC and threading

- One mutator (HEAP_007): `runProgram` calls `initThread` once per run and `cleanupThread` on
  every path after it. Overlapping runs are forbidden (`EcoRunner.hpp:12`).
- Stack map (HEAP_098): installed in step 4, before any collection of the run, so no lookup runs
  concurrently with a parse. The EcoRunner hook keeps "empty map: keep the previous one" (R3)
  until 05 replaces it. Under the lazy engine no host parses: sections are added with 04's
  `addSection`, inside `loadProgram` (before `runProgram`) for the up-front units and from a
  compile thread for later units while the mutator is parked in the resolver (M33e, M33f). 04 makes `addSection` safe
  beside a running walk (HEAP_100); this plan adds no rule of its own for it.
- Roots (HEAP_020): unchanged.
- `runProgram` allocates and collects nothing itself outside the hooks and the allocator calls.

## Implementation steps

The tree must build and the named tests pass after each step. Use the `build` preset. Per the
index rules, run each test command once, output to a file under `/tmp/`, and read the file. Never
run two test binaries of one build tree at once. The full gate runs only on the user's go.

### Step 1. Add `ProgramStart.{hpp,cpp}` and its unit tests (no caller yet)

Files:

- New `runtime/src/platform/ProgramStart.hpp` ("Final API", with `///` comments) and
  `ProgramStart.cpp` (D5). In this step the statistics and SIGPIPE code is **copied** from
  `eco_entry.cpp:172-327` into the anonymous namespace of `ProgramStart.cpp`; step 2 deletes the
  original. Both copies are `static`/anonymous, so there is no symbol clash.
- `runtime/src/codegen/CMakeLists.txt`: add `../platform/ProgramStart.cpp` after
  `../platform/PortRuntime.cpp` in three lists: `ecoc` (line 453), `EcoRunner` (568),
  `EcoRuntimeStatic` (662).
- New `test/platform/ProgramStartTest.{hpp,cpp}` with PS-1 to PS-8 and PS-11 (Tests). Add
  `platform/ProgramStartTest.cpp` to `add_executable(test ...)` in `test/CMakeLists.txt` after
  `platform/PlatformServicesTest.cpp` (215); in `test/main.cpp` add
  `#include "platform/ProgramStartTest.hpp"` after line 113 and
  `registerProgramStartTests(*s.platformServices);` after
  `registerPortDirectTests(*s.platformServices);` (686). Each case is registered as
  `PlatformServicesTest.cpp:798` does:
  `suite.add(Testing::TestCase("program-start/PS-1 order", testOrder));`.

Check:

```bash
cmake --build build --target test ecoc EcoRuntimeStatic 2>&1 | tee /tmp/ps-step1-build.txt
build/test/test --filter program-start 2>&1 | tee /tmp/ps-step1-test.txt
nm -A build/runtime/src/codegen/libEcoRuntimeStatic.a | grep 'ProgramStart.cpp.o' \
  | grep ' U ' | grep -c 'Eco_Kernel_\|eco_register_all_effect'
```

Expected: the build succeeds; every `program-start/` case passes (PS-9 and PS-10 come in step 3);
the `nm` pipeline prints `0` (D2).

### Step 2. Migrate `eco_entry.cpp`

Edit `runtime/src/codegen/eco_entry.cpp`:

- Delete `ECO_DEFAULT_STACK_SIZE` (57), `MainArgs` and `eco_main_thread` (119-170), and the
  statistics and SIGPIPE section (172-327). Keep `initStackMapFromSelf` (69-87) and the
  `extern "C"` declarations (89-117) unchanged.
- `main` becomes:

```cpp
int main(int, char **) {
    // As before: unbuffered stdio, SIGPIPE ignored, main thread recorded, statistics handlers,
    // all before the program's thread starts.
    eco::initProgramProcess();
    eco::installExitStatistics();

    eco::ProgramHooks hooks;
    hooks.registerKernelGcRoots = &Eco_Kernel_register_all_gc_roots;
    hooks.installStackMap = [](void *) { initStackMapFromSelf(); return true; };
    hooks.initGlobals = __eco_init_globals;  // null when no definition is linked (weak, POSIX)
    hooks.registerEffectManagers = &eco_register_all_effect_managers;
    hooks.callMain = [](void *, int64_t *v) { *v = eco_main(); return true; };
    // newThread and honourExitMajorGc keep their defaults (true).

    const eco::ProgramResult r = eco::runProgram(hooks);
#if defined(_WIN32)
    // (the Windows comment of the old lines 389-396, kept verbatim)
    eco_terminate_process(r.exitCode);
#endif
    return r.exitCode;
}
```

- Rewrite the file comment (1-24): the file supplies C `main`, the program's stack-map lookup and
  its symbols; the sequence is `eco::runProgram`'s (`runtime/src/platform/ProgramStart.hpp`).
  Remove the unused includes (`GCStats.hpp`, `P1Census.hpp`, `<atomic>`, `<csignal>`,
  `<iostream>`, `process.h`, `io.h`, `pthread.h`, `unistd.h`); add
  `#include "../platform/ProgramStart.hpp"`.
- Today `main` installs the statistics handlers before recording the main thread; now after.
  The two are independent (neither reads the other's state), and both still precede the
  program's thread.
- On Windows `__eco_init_globals` is a strong declaration, so `hooks.initGlobals` is its address,
  as the `if` at line 154 was always true there.
- `docs/options.md:437` and `:729`: change the source of `ECO_GC_EXIT_MAJOR` from
  `runtime/src/codegen/eco_entry.cpp:132,200` to `runtime/src/platform/ProgramStart.cpp`
  (`runOnThisThread`, `atexitPrintStats`).

Check (native executables and the native `eco`):

```bash
cmake --build build --target eco eco-boot-native EcoEntryStatic 2>&1 | tee /tmp/ps-step2-build.txt
TEST_FILTER=eco-system cmake --build build --target run-aot-e2e 2>&1 | tee /tmp/ps-step2-aot.txt
```

Expected: build succeeds; the runner's totals line in `/tmp/ps-step2-aot.txt` shows 0 failures
(read the totals and `grep FAIL`, not only the return code). `run-aot-e2e` depends on
`aot-e2e-runner`, `aot-port-host`, `eco-boot-native` and the JS bootstrap's `eco-boot-2.js`
(`test/CMakeLists.txt:555-569`); building it rebuilds whichever are stale, and it re-lowers and
relinks every program, so it tests the new archives. `eco-boot-2.js` was absent from
`build/compiler/build-kernel/bin/` on 2026-12-15, so the first such run also builds the JS
bootstrap (Stages 1-3); that is a dependency build, not the full gate.

Then by hand, with the executable `X=build/test/aot-e2e/eco-system/aot-bin/ArgsTest` from that
run:

- `X; echo $?` prints the three `True` lines of `test/eco-system/src/ArgsTest.elm` and `0`.
- `X 2>&1 >/dev/null | grep -c '\[gc-stats\] normal exit'` prints `1` (stats on in `build`,
  `CMakeLists.txt:150-154`).
- `ECO_GC_EXIT_MAJOR=1 X` reports one more major collection in the statistics block than `X`.
- `X | head -c0; echo ${PIPESTATUS[0]}` prints `0` (SIGPIPE ignored; the write fails with EPIPE
  instead of killing the process).

The whole `run-aot-e2e` and `--target bootstrap` (the `eco` compiler recursing deeply on the
64 MiB thread) are owed before the plan is marked done; they run with the full gate on the user's
go.

### Step 3. Migrate EcoRunner, and add `Options::programThread`

This step migrates today's eager `EcoJIT` path. 05, which lands later, moves EcoRunner onto the
lazy engine and replaces the hook bodies written here ("What later sub-plans change"); the
`Options::programThread` flag and the `runProgram` call stay.

Edit `runtime/src/codegen/EcoRunner.hpp`:

- `Options` (108-114) gains:

```cpp
        // Runs `main` on a new thread of `eco::kProgramStackSize` bytes, as a native executable
        // does, instead of on the calling thread. The calling thread's print destination
        // (`eco_set_output_stream`) is carried onto that thread for the run, and output capture
        // happens there. Off by default.
        bool programThread = false;
```

- The `run` comment (137-144): the order becomes "...registers the kernel's GC roots, loads the
  compiled code's stack maps into `Elm::globalStackMap` (replacing what was there) when it has
  any, calls `__eco_init_globals` if the module defines it, registers the effect managers, sets the
  exit code to 0..., the steps of `eco::runProgram`". Say that `main` runs on the calling thread
  unless `programThread` is set. Update the file comment (9-15) the same way.

Edit `runtime/src/codegen/EcoRunner.cpp`:

- Add `#include "../platform/ProgramStart.hpp"`. Keep the declarations at 48-54, and add:

```cpp
// The kernels' GC roots, as EcoRunner has always registered them: the aggregate hook and, again,
// the Order hook (a no-op today, elm-kernel/src/core/Utils.cpp:31).
static void registerKernelRootsForRunner() {
    if (Eco_Kernel_register_all_gc_roots)   // always true on Windows
        Eco_Kernel_register_all_gc_roots();
    if (Eco_Kernel_Order_register_gc_roots)
        Eco_Kernel_Order_register_gc_roots();
}
```

- Replace `executeJIT`'s lines 249-309 with:

```cpp
        void (*initGlobals)() = nullptr;
        if (auto sym = engine->lookup("__eco_init_globals"))
            initGlobals = reinterpret_cast<void (*)()>(*sym);
        else
            llvm::consumeError(sym.takeError());
        // The `main` lookup is the one that guarantees the module is compiled and its stack-map
        // bytes exist (the lookup above compiles nothing when the module has no
        // __eco_init_globals). Do not remove it as redundant. A missing `main` fails in
        // invokePacked below, as before.
        if (auto sym = engine->lookup("main"); !sym)
            llvm::consumeError(sym.takeError());

        struct Ctx {
            eco::EcoJIT *engine;
            bool capture;
            bool programThread;
            void *callerStream;     // the calling thread's print destination
            std::string *output;
            std::string error;
        } ctx{engine.get(), options.captureOutput, options.programThread,
              eco_get_output_stream(), &result.output, {}};

        eco::ProgramHooks hooks;
        hooks.context = &ctx;
        hooks.registerKernelGcRoots = &registerKernelRootsForRunner;
        hooks.installStackMap = [](void *c) {
            const auto &sm = static_cast<Ctx *>(c)->engine->getStackMapData();
            if (!sm.empty())
                Elm::globalStackMap().parse(sm.data(), sm.size());
            return true;   // as before: an empty or unparsable map is not an error here
        };
        hooks.initGlobals = initGlobals;
        hooks.registerEffectManagers = &eco_register_all_effect_managers;
        hooks.beforeMain = [](void *c) {
            auto &x = *static_cast<Ctx *>(c);
            if (x.programThread) eco_set_output_stream(x.callerStream);
            if (x.capture) startOutputCapture();
            return true;
        };
        hooks.callMain = [](void *c, int64_t *v) {
            auto &x = *static_cast<Ctx *>(c);
            void *args[] = {v};
            if (llvm::Error err = x.engine->invokePacked("main", args)) {
                x.error = llvm::toString(std::move(err));
                return false;
            }
            return true;
        };
        hooks.afterMain = [](void *c) {
            auto &x = *static_cast<Ctx *>(c);
            if (x.capture) *x.output = stopOutputCapture();
            if (x.programThread) eco_set_output_stream(nullptr);
        };
        hooks.newThread = options.programThread;
        hooks.honourExitMajorGc = false;   // as before

        const eco::ProgramResult pr = eco::runProgram(hooks);
        if (pr.status != eco::ProgramStatus::Ran) {
            result.errorMessage = "JIT invocation failed: " + ctx.error;
            return result;
        }
        result.success = true;
        result.returnValue = pr.mainValue;
        result.exitCode = pr.exitCode;
        return result;
```

  `engine` is the `std::unique_ptr<eco::EcoJIT>` of line 241. Besides `Ran`, only `MainFailed`
  can occur here (every required hook is set; neither the stack-map nor the `beforeMain` hook
  fails).
- Without `programThread` the behaviour changes only in order (none observable by a passing
  program): the stack map is installed before `__eco_init_globals` and the effect managers (D3
  step 4, hardening); the module is compiled before `Allocator::initialize` instead of after
  (the JIT's stack-map listener only copies bytes, and the heap reservation does not depend on
  earlier mappings).
- Add PS-9 and PS-10 (Tests) to `test/platform/ProgramStartTest.cpp`.

Check:

```bash
cmake --build build --target test 2>&1 | tee /tmp/ps-step3-build.txt
build/test/test --filter program-start 2>&1 | tee /tmp/ps-step3-ps.txt
build/test/test --filter codegen 2>&1 | tee /tmp/ps-step3-codegen.txt
build/test/test --filter elm 2>&1 | tee /tmp/ps-step3-elm.txt
build/test/test --filter eco-system 2>&1 | tee /tmp/ps-step3-ecosystem.txt
```

(One after the other, never two at once.) Expected: 0 failures in each: the PS cases including
the `programThread` deep recursion, the in-process codegen fixtures, and the JIT E2E `elm` and
`eco-system` suites (which contain the stdin-delay programs and `ArgsTest`). The rest of the JIT
E2E runs in the full gate.

### Step 4. Migrate ecoc

Sub-plan 03 lands after this plan and edits `ecoc.cpp`'s declarations itself; this step keeps
today's declarations. As in step 3, the hook bodies are the eager ones; 05 replaces them when
`ecoc -emit=jit` moves onto the lazy engine.

Edit `runtime/src/codegen/ecoc.cpp`:

- Keep the declarations at 107-122 and add:

```cpp
// ecoc's kernel roots: the (here empty) aggregate hook and the Order hook, as runJIT always did.
static void registerKernelRootsForEcoc() {
    if (Eco_Kernel_register_all_gc_roots)
        Eco_Kernel_register_all_gc_roots();
    if (Eco_Kernel_Order_register_gc_roots)   // the address test is always true on Windows
        Eco_Kernel_Order_register_gc_roots();
}
```

- Replace `runJIT`'s lines 423-478 (from `Elm::Allocator::instance().initialize();` to the final
  `return 0;`) with:

```cpp
    void (*initGlobals)() = nullptr;
    if (auto sym = engine->lookup("__eco_init_globals"))
        initGlobals = reinterpret_cast<void (*)()>(*sym);
    else
        llvm::consumeError(sym.takeError());   // a module with no globals has none
    // The `main` lookup guarantees the module is compiled and its stack-map bytes exist (the
    // lookup above compiles nothing when the module has no __eco_init_globals). No heap exists
    // yet, so a failure needs no cleanupThread.
    if (auto sym = engine->lookup("main"); !sym) {
        llvm::errs() << "Failed to look up main: " << llvm::toString(sym.takeError()) << "\n";
        return 1;
    }

    struct Ctx {
        eco::EcoJIT *engine;
        std::string error;
    } ctx{engine.get(), {}};

    eco::ProgramHooks hooks;
    hooks.context = &ctx;
    hooks.registerKernelGcRoots = &registerKernelRootsForEcoc;
    hooks.installStackMap = [](void *c) {
        const auto &sm = static_cast<Ctx *>(c)->engine->getStackMapData();
        if (!sm.empty())
            Elm::globalStackMap().parse(sm.data(), sm.size());
        return true;   // as before: an empty or unparsable map is not an error here
    };
    hooks.initGlobals = initGlobals;
    hooks.registerEffectManagers = &eco_register_all_effect_managers;
    hooks.callMain = [](void *c, int64_t *v) {
        auto &x = *static_cast<Ctx *>(c);
        void *args[] = {v};
        if (llvm::Error err = x.engine->invokePacked("main", args)) {
            x.error = llvm::toString(std::move(err));
            return false;
        }
        return true;
    };
    hooks.newThread = false;
    hooks.honourExitMajorGc = false;

    const eco::ProgramResult pr = eco::runProgram(hooks);
    if (pr.status != eco::ProgramStatus::Ran) {
        llvm::errs() << "JIT invocation failed: " << ctx.error << "\n";
        return 1;
    }
    llvm::outs() << "main() returned: " << pr.mainValue << "\n";
    const auto &stackMap = engine->getStackMapData();
    if (!stackMap.empty())
        llvm::outs() << "Stack map: " << stackMap.size() << " bytes\n";
    llvm::outs() << "JIT execution completed successfully\n";
    return 0;
```

  `engine` is the `std::unique_ptr<eco::EcoJIT> &` of line 414 (`auto &engine =
  maybeEngine.get();`). Only `Ran` and `MainFailed` can occur (every required hook is set; the
  stack-map hook never fails).
- Add `#include "../platform/ProgramStart.hpp"`; update the comment above `runJIT` (370-387): the
  runtime is started by `eco::runProgram` on the calling thread, the stack map is installed before
  `__eco_init_globals`, and the exit code is reset to 0 before `main`.

Behaviour changes: as step 3, plus `eco_set_exit_code(0)` before `main` (ecoc ignores the exit
code), and the invocation error is consumed through `llvm::toString` (same text; the old code
streamed the `llvm::Error` and left it unchecked, which aborts under LLVM's ABI-breaking checks).
`cleanupThread` now runs inside `runProgram`, before `main() returned` is printed; it writes
nothing to stdout.

Check:

```bash
cmake --build build --target ecoc test 2>&1 | tee /tmp/ps-step4-build.txt
build/test/test --filter codegen 2>&1 | tee /tmp/ps-step4-codegen.txt
```

Expected: 0 failures, including the subprocess fixtures (`not`, `env`, `UNSETENV`, `eco.crash`;
for example `test/codegen/crash.mlir`, `box_assert_aborts.mlir`), `jit_backend_error_reported.mlir`
and `test/span-codegen/span_cursor_survives_minor_gc.mlir` (a collection inside compiled code).

### Step 5. Migrate `eco_embed.cpp`

Edit `runtime/src/embed/eco_embed.cpp`:

- New file-local function `startEmbeddedPlatform()` holding lines 232-243 verbatim (it reads
  `state()` itself).
- `ecoEmbedThread` (220-256) becomes:

```cpp
void* ecoEmbedThread(void* /*arg*/) {
    auto& s = state();
    std::atexit(atexitStopEcoThread);

    eco::ProgramHooks hooks;
    hooks.registerKernelGcRoots = &Eco_Kernel_register_all_gc_roots;
    hooks.installStackMap = [](void*) {
        initStackMapForModuleContaining(reinterpret_cast<void*>(&eco_main));
        return true;
    };
    hooks.initGlobals = __eco_init_globals;
    hooks.registerEffectManagers = &eco_register_all_effect_managers;
    hooks.beforeMain = [](void*) { startEmbeddedPlatform(); return true; };
    hooks.callMain = [](void*, int64_t* v) { *v = eco_main(); return true; };
    hooks.newThread = false;          // this is already the program's 64 MiB thread
    hooks.honourExitMajorGc = false;  // as before
    const eco::ProgramResult r = eco::runProgram(hooks);

    s.exitCode.store(r.exitCode);
    postReady();
    return nullptr;
}
```

- Replace `ECO_EMBED_STACK_SIZE` (64) with `eco::kProgramStackSize` (same value). Add
  `#include "../platform/ProgramStart.hpp"` (`EcoEmbedStatic`'s include path has `runtime/src`,
  `CMakeLists.txt:725-728`).

Behaviour change: `eco_set_exit_code(0)` before the platform setup (a no-op: nothing recorded a
code before).

Check (only these start an embedded program; the `test/embed` unit tests do not, C10):

```bash
cmake --build build --target EcoEmbedStatic EcoNodeGlue 2>&1 | tee /tmp/ps-step5-build.txt
cmake --build build --target run-node-addon-tests 2>&1 | tee /tmp/ps-step5-node.txt
TEST_FILTER=Port cmake --build build --target run-aot-e2e 2>&1 | tee /tmp/ps-step5-aot.txt
```

`run-node-addon-tests` (`CMakeLists.txt:1761-1775`) compiles its fixtures with the Stage 1
compiler and `eco-boot-native` and runs the Node hosts; it needs `node`. `run-aot-e2e` needs
`aot-e2e-runner`, `aot-port-host`, `eco-boot-native` and `eco-boot-2.js` (built as its
dependencies). The filter `Port` is a substring match on `<package>/<stem>`
(`aot_e2e_main.cpp:244, 747-750`) and selects the `PortEcho*`, `PortBytes*`, `PortDictSetEchoTest`,
`PortCharEchoTest`, `PortUnbuiltCtorTest`, `NullableMaybePortTest` programs among others, which are
lowered to `.so` and run under `aot-port-host` (`aot_e2e_main.cpp:477-497`). Three port-host
programs do not contain `Port` in their name (the selection is by declared ports,
`aot_e2e_main.cpp:459-470`; found on 2026-12-15 with
`grep -rlE '^port (echoOut|emitOut|directOut|sealNamed|sealNamedStale|lendOut) ' --include='*.elm' test | grep -v Port`):
`elm/CmdBatchOrderTest`, `eco-elm/MsgIntSubMapTest`, `eco-elm/WorkerIntModelTest`. Re-run that
grep first; then run each name it prints, one after the other:

```bash
for t in CmdBatchOrderTest MsgIntSubMapTest WorkerIntModelTest; do
  TEST_FILTER=$t cmake --build build --target run-aot-e2e 2>&1 | tee /tmp/ps-step5-aot-$t.txt
done
```

(The stress programs that also use the port host are not in the default AOT package list,
`aot_e2e_main.cpp:158-161`.) Expected: the node script ends with its success line and status 0;
each AOT runner output's totals show 0 failures (read the totals line and grep `FAIL`).

### Step 6. Guest argv override, and the argv documentation

Files:

- `runtime/src/allocator/RuntimeExports.h`: declare `eco_set_guest_argv(int argc, const char
  *const *argv)` inside the `extern "C"` block, in the section at 82-102, with the comment of the
  Final API block; declare `eco::guestArgv` after the `extern "C"` block; add `<string>`,
  `<vector>`.
- `runtime/src/allocator/RuntimeExports.cpp`: the definitions of D8, after
  `eco_process_main_thread` (242-247).
- `system-kernel/src/eco-system/System/System.cpp`: first line of `processArgs` (D8); update
  the file comment (1-6) and the function comment (127-129).
- `system-kernel/src/eco-system/System/System.hpp:31-32`: "`argv` is the guest argv set with
  `eco_set_guest_argv` when one is set (a program run by `eco-run`); otherwise the whole C argv of
  the process...". In the `appPath` sentence add: "under `eco-run` it is the path of `eco-run`".
- `system-kernel/src/System.elm:112-123`: in `applicationPath` add "Under `eco run` it is the
  path of the `eco-run` binary, not of any file of the program."; in `args` add "Under `eco run`
  it is the program name followed by the arguments after `--`." Then regenerate the docs package
  (`cd system-kernel && pnpm run docs:check`, which runs `make-docs-package.js`, then
  `elm-doc-preview --output docs.json`, and copies; `system-kernel/package.json:7`). It
  rewrites `docs.json`; the regenerated `docs.json` and `.docs-package/src/System.elm` are part
  of the change.
- `runtime/include/eco/eco_embed.h:72-73` (M6): replace "`argc` and `argv` are the arguments the
  program reads as its command line. `argv` is kept, and must stay valid until the program has
  finished." with "`argc` and `argv` are recorded but not used: the program reads the host
  process's own command line (`System`'s `args`). `argv` must stay valid until the program has
  finished." No code change.
- New `test/eco-system-core/SystemArgsTest.cpp` (SA-1 to SA-5). Register the area: add
  `SystemArgs` to `_core_test_areas` (`system-kernel/CMakeLists.txt:365-366`), add
  `CORE_DECLARE_AREA(SystemArgs)` (after `CORE_DECLARE_AREA(Zlib)`, line 35) and
  `{"system-args", runSystemArgsTests, registerSystemArgsScenarios},` (last entry of
  `kCoreAreas`) to `test/eco-system-core/EcoSystemCoreTest.hpp`. `SystemArgsTest.cpp` defines
  `void runSystemArgsTests()` (calls SA-1 to SA-5, using `CHECK` from `CoreCheck.hpp`) and an
  empty `void registerSystemArgsScenarios() {}` (the area has no child scenario). For SA-1, declare
  `extern std::vector<std::string> g_coreMainArgv;` in `EcoSystemCoreTest.hpp`, define it in
  `EcoSystemCoreTest.cpp`, and fill it from `argc`/`argv` as the first statement of `main` (3548).

Check:

```bash
cmake --build build --target eco-system-core-test test 2>&1 | tee /tmp/ps-step6-build.txt
build/system-kernel/eco-system-core-test --only system-args 2>&1 | tee /tmp/ps-step6-sa.txt
ECO_BUILD_DIR=/work/build sh test/scripts/check-kernel-c-symbols.sh /work 2>&1 | tee /tmp/ps-step6-csym.txt
ECO_BUILD_DIR=/work/build sh test/scripts/check-static-tls.sh /work 2>&1 | tee /tmp/ps-step6-tls.txt
build/test/test --filter ArgsTest 2>&1 | tee /tmp/ps-step6-args.txt
```

Expected: SA-1 to SA-5 pass and the binary's totals report 0 failures; both scripts exit 0
(`eco_set_guest_argv` is in the runtime, not a kernel archive; `eco::guestArgv` is mangled; no
TLS added); the JIT `ArgsTest` passes (no override set: unchanged behaviour).

### Step 7. Documentation and invariants

- `design_docs/invariants.csv`: append the HEAP_104 row after HEAP_099 (renumbered from HEAP_099 on rebasing onto the elm-explorations work, whose TensorObject row took that id; the SYS_009 id belongs to
  sub-plan 07, M1; this plan adds no SYS row).
- `design_docs/theory/runtime/runtime.md:122`, `scheduler-and-services.md:240`,
  `design_docs/theory/backend/native-drivers.md:125`, `THEORY.md:132`,
  `design_docs/theory/backend/backend.md:148`: where they name `eco_entry.cpp` as the program's
  start, add `runtime/src/platform/ProgramStart.cpp` (`eco::runProgram`) as the start sequence.
- `eco-kernel/src/eco-kernel/MVarExports.cpp:78-79` (lists "eco_entry.cpp, eco_embed.cpp,
  EcoRunner.cpp" as callers of the aggregate hook): name the hosts that pass it to
  `eco::runProgram`.

Check: `grep -c ';ProgramStartOrder;' design_docs/invariants.csv` prints `1`;
`awk -F';' 'NR>1 && $1=="HEAP_104" {print NF}' design_docs/invariants.csv` prints `6`.

### Step 8. Record the plan's status

When steps 1-7 are done and their checks pass:

- This file's front matter: `status: partial`, `updated: <the day>`, and
  `remaining: "the full gate (full, whole run-aot-e2e, --target bootstrap) on the user's go"`.
  After that gate is green on the user's go: `status: done`, `updated: <that day>`, and delete
  the `remaining` line.
- `plans/eco-run-jit.md`, Part 4 table, row 02: append to the scope cell "Landed <date>." (or
  "Landed <date>; full gate owed." while `partial`). If a check in this plan failed and the work
  stopped, set `status: partial` with `remaining` naming the failed step, and say so in the row.

Check: `head -6 plans/eco-run-jit-02-program-start.md` shows the new status and date;
`grep -n '^| 02 ' plans/eco-run-jit.md` shows the note.

### Step 9. Commit message

Write the message to `/work/commit.txt` (git runs on the host; append below a separator line if
the file already holds another message). Follow `GITSTYLE.md`: imperative subject of about 50-70
characters with no prefix, a blank line, a body hard-wrapped at 100 columns with one paragraph per
concern, present tense, exact names. **No tool or assistant attribution trailers** (no
`Co-Authored-By` naming an AI, no session link, no "Generated with" line). Suggested text:

```
Start every Elm program through eco::runProgram

Add runtime/src/platform/ProgramStart.{hpp,cpp}: eco::runProgram runs the start sequence
(allocator, thread heap, kernel roots, stack map, globals, effect managers, main, exit-time
major GC, thread cleanup, exit code) in one order, with the parts that differ between hosts
passed as ProgramHooks. eco::initProgramProcess and eco::installExitStatistics split the
process setup so that a host can install the statistics handlers after its own fallible work.

Move eco_entry.cpp, EcoRunner, ecoc -emit=jit and eco_embed.cpp onto it. EcoRunner and ecoc
now install the JIT stack map before __eco_init_globals and the effect managers, as native
executables always did. EcoRunner gains Options::programThread, which runs main on the 64 MiB
program thread and carries the caller's print destination onto it.

Add eco_set_guest_argv: System returns the copied override as env.args when one is set, for
eco-run's guests. Correct eco_embed.h, which claimed embedded programs read eco_app_start's
argv. Record the order as HEAP_104 (ProgramStartOrder).
```

Check: `grep -ciE 'co-authored-by|claude|generated with' /work/commit.txt` prints `0`.

## Tests

### ProgramStart unit tests

File `test/platform/ProgramStartTest.cpp`, header `ProgramStartTest.hpp` declaring
`void registerProgramStartTests(IsolatedTestRunner::IsolatedTestCaseSuite&)`. They run in the
`PlatformServices` isolated suite of the `test` binary, each case in its own spawned child
(`test/IsolatedTestRunner.hpp:20-24`), so heap, thread, handler and argv state do not leak. Names
start with `program-start/`. Run:

```bash
cmake --build build --target test 2>&1 | tee /tmp/ps-build.txt
build/test/test --filter program-start 2>&1 | tee /tmp/test_output.txt
```

Unless a case says otherwise, the hooks are fakes that append their name to a file-static
`std::vector<std::string>` (the sequence is what is tested). A helper `resetHeap()` does what
`EcoRunner::reset` does without a runner:
`uint32_t j = 0; auto cfg = Elm::Allocator::environmentConfig(Elm::HeapConfig(), j);
Elm::AllocatorTestAccess::reset(Elm::Allocator::instance(), &cfg);` (`EcoRunner.cpp:329-334`).

| id | asserts |
|---|---|
| PS-1 order | calling-thread run: the record is exactly `roots, stackmap, globals, effects, before, main, after`; `status == Ran`; `beforeMain` sees `eco_get_exit_code() == 0` after the test set it to 7 before the run; `getCurrentThreadHeap() != nullptr` inside `callMain`, `== nullptr` after the run; `onNewThread == false`; `callMain` ran on the test's thread (`pthread_equal`; `GetCurrentThreadId` on Windows). |
| PS-2 exit code and value | `callMain` calls `eco_set_exit_code(3)` and stores 41: `exitCode == 3`, `mainValue == 41`. |
| PS-3 deep recursion on the new thread | `newThread = true`; `callMain` recurses 10,000 frames of a `noinline` function with a 4 KiB `volatile char` buffer (about 40 MiB; more than glibc's 8 MiB main stack and musl's 128 KiB thread default) and returns normally; `onNewThread == true`; `callMain` ran on another thread than the test's; on Linux `pthread_getattr_np` + `pthread_attr_getstacksize` gives at least `kProgramStackSize`, on macOS `pthread_get_stacksize_np(pthread_self())` does. |
| PS-4 stack map failure | `installStackMap` returns false: `StackMapFailed`; the record ends at `stackmap`; no thread heap after. |
| PS-5 beforeMain failure | `beforeMain` returns false: `BeforeMainFailed`; neither `main` nor `after` recorded; no thread heap after. |
| PS-6 main failure | `callMain` returns false: `MainFailed`; `after` recorded; no thread heap after; `exitCode == 0`. |
| PS-7 bad hooks | each of the four required fields null in turn: `BadHooks`, nothing recorded, `getCurrentThreadHeap() == nullptr`. |
| PS-8 reuse and exit major | real `Eco_Kernel_register_all_gc_roots` and `eco_register_all_effect_managers`; two calling-thread runs with `resetHeap()` between them both give `Ran`. With `ENABLE_GC_STATS`: `setenv("ECO_GC_EXIT_MAJOR", "1", 1)`; with `honourExitMajorGc = true`, `Elm::Allocator::instance().getCombinedStats().major_gc_count` after the run is one more than the value `afterMain` read; with `false`, equal (thread statistics are folded in at `cleanupThread`, `Allocator.cpp:383-385`). |
| PS-9 `programThread` deep recursion (EcoRunner) | `EcoRunner` built from `EcoRunner::Options o; o.programThread = true;` (`captureOutput` stays true; `Options` has a user-declared constructor, so it is not an aggregate and takes no designated initializers) runs the MLIR below with `n = 10000`: `success`, `output` contains `10000`. The same module at `n = 1000` already passes under `ecoc -emit=jit` on the 8 MiB main thread (checked 2026-12-14); at `n = 10000` `ecoc` overflows the stack (checked 2026-12-14), so the case passes only on the 64 MiB thread. |
| PS-10 `programThread` carries the caller's stream | same runner with `captureOutput = false`; the test sets `eco_set_output_stream(&s)` on its own thread (as the E2E harness does), runs the module with `n = 10`: `s.str()` contains `10`; afterwards `eco_get_output_stream() == &s` on the test's thread. |
| PS-11 statistics handlers are separate (POSIX) | read `sigaction(SIGTERM, nullptr, &before)`; call `initProgramProcess()`; the SIGTERM handler equals `before` (no statistics handler installed). Then call `installExitStatistics()` and read `after`: with `ENABLE_GC_STATS` `after.sa_handler` differs from `before`'s, `after.sa_flags & SA_NODEFER` is set and `SA_SIGINFO` and `SA_ONSTACK` are clear (the contract sub-plan 15 chains to); without, it is unchanged. |

The PS-9/PS-10 module (a `std::string` constant in the test; `%N%` replaced by the depth):

```mlir
module {
  llvm.func @deep(%n: i64) -> i64 {
    %c0 = llvm.mlir.constant(0 : i64) : i64
    %c1 = llvm.mlir.constant(1 : i64) : i64
    %size = llvm.mlir.constant(4096 : i64) : i64
    %buf = llvm.alloca %size x i8 : (i64) -> !llvm.ptr
    llvm.store volatile %n, %buf : i64, !llvm.ptr
    %done = llvm.icmp "eq" %n, %c0 : i64
    llvm.cond_br %done, ^base, ^rec
  ^base:
    llvm.return %c0 : i64
  ^rec:
    %m = llvm.sub %n, %c1 : i64
    %r = llvm.call @deep(%m) : (i64) -> i64
    %back = llvm.load volatile %buf : !llvm.ptr -> i64
    %zero = llvm.sub %back, %n : i64
    %r1 = llvm.add %r, %c1 : i64
    %s = llvm.add %r1, %zero : i64
    llvm.return %s : i64
  }

  func.func @main() -> i64 {
    %n = arith.constant %N% : i64
    %r = llvm.call @deep(%n) : (i64) -> i64
    eco.dbg %r : i64
    %zero = arith.constant 0 : i64
    return %zero : i64
  }
}
```

(`ecoc` prints `[eco.dbg] 1000` for it at `n = 1000`; the file is kept at
`/tmp/claude-1000/s/431616078055/scratchpad/jit-series/02/deep.mlir`.)

### System argv tests

File `test/eco-system-core/SystemArgsTest.cpp`, area `system-args` of `eco-system-core-test`
(POSIX only, as the binary, `system-kernel/CMakeLists.txt:363`). The full gate runs all areas
in one process (`CMakeLists.txt:1853-1855`), so every case clears the override on exit from a
scope guard, `struct ClearGuestArgv { ~ClearGuestArgv() { eco_set_guest_argv(-1, nullptr); } };`,
also when a check fails. Each case calls `initCoreRuntime()` first. A helper
`std::vector<std::string> kernelArgs()` calls `Eco::System::systemEnvironmentNow()` and reads
the list with `asTuple3(env)->b`, then `asTuple2(...)->a`, `Elm::alloc::RootedListCursor` and
`toStdString` (`system-kernel/src/eco-system/Core/Core.hpp:85-98`,
`runtime/src/allocator/HeapHelpers.hpp:704`).

| id | asserts |
|---|---|
| SA-1 no override | `kernelArgs() == g_coreMainArgv` (the `argv` that `main` received; not `/proc`, which the kernel itself reads). |
| SA-2 override | `const char *a[] = {"guest", "a b", "", "--x"}; eco_set_guest_argv(4, a);`: `kernelArgs()` is exactly those four, the empty string and the space kept. |
| SA-3 copy | after SA-2's call the test overwrites its own buffers (a `std::string` array it passed `c_str()`s of); `kernelArgs()` is unchanged. |
| SA-4 empty | `eco_set_guest_argv(0, nullptr)`: `kernelArgs()` is empty. |
| SA-5 clear | `eco_set_guest_argv(-1, nullptr)` after an override: `kernelArgs() == g_coreMainArgv`. |

```bash
cmake --build build --target eco-system-core-test 2>&1 | tee /tmp/sa-build.txt
build/system-kernel/eco-system-core-test --only system-args 2>&1 | tee /tmp/test_output.txt
```

The end-to-end check (an Elm program seeing its guest args through `eco-run`) belongs to
sub-plan 07, which runs `test/eco-system/src/ArgsTest.elm` with guest arguments.

### Suites that must stay green

Targeted runs in each step (above); all of them in the full gate on the user's go: the `test`
binary (codegen in process and subprocess, JIT E2E, `PlatformServices`), `eco-system-core-test`,
`run-aot-e2e` (native executables and the `aot-port-host` port programs), `run-node-addon-tests`,
`--target bootstrap` (the `eco` compiler), `test/scripts/check-static-tls.sh` and
`check-kernel-c-symbols.sh`.

## Acceptance criteria

- [ ] `runtime/src/platform/ProgramStart.{hpp,cpp}` exist with exactly the Final API; compiled
      into `EcoRuntimeStatic`, `EcoRunner`, `ecoc`; the `ProgramStart.cpp.o` member of
      `libEcoRuntimeStatic.a` has no undefined `Eco_Kernel_*` or `eco_register_*` symbol.
- [ ] `eco_entry.cpp` has no allocator, stack-size, thread or statistics code of its own; its
      `main` calls `initProgramProcess`, `installExitStatistics` and `runProgram`.
- [ ] `EcoRunner.cpp`, `ecoc.cpp` and `eco_embed.cpp` call `runProgram`;
      `grep -n "initThread()\|cleanupThread()" runtime/src/codegen/*.cpp runtime/src/embed/*.cpp`
      finds no call (comments only).
- [ ] `EcoRunner::Options::programThread` exists, default false.
- [ ] PS-1 to PS-11 and SA-1 to SA-5 pass.
- [ ] `build/test/test --filter codegen`, `--filter elm`, `--filter eco-system` have 0 failures;
      `run-node-addon-tests`, `TEST_FILTER=eco-system` and `TEST_FILTER=Port` `run-aot-e2e`, and
      step 5's three named port-host programs pass.
- [ ] `eco_set_guest_argv(int, const char *const *)` is declared in `RuntimeExports.h`, defined in
      `RuntimeExports.cpp`; `System.cpp` reads it first.
- [ ] `eco_embed.h`, `System.hpp`, `System.elm` (and the regenerated docs package) describe argv
      and `applicationPath` as implemented.
- [ ] `grep -c ';ProgramStartOrder;' design_docs/invariants.csv` is `1`, and that row has 6 fields.
- [ ] The front matter says `status: partial` (or `done` after the full gate) with today's
      `updated`, and the index's row 02 carries the landing note (step 8).
- [ ] `/work/commit.txt` holds the message, with no attribution trailer.
- [ ] On the user's go: `cmake --build build --target full`, the whole `run-aot-e2e` and
      `--target bootstrap` green.

## Invariants and documentation

Rows that constrain this work: HEAP_007 (one mutator per process), HEAP_020 (root containers),
HEAP_035 (`__eco_init_globals` registers only the type graph), HEAP_082 (EcoRunner's `reset`
installs the production configuration; `runProgram` must not reinitialise a configured heap, and
`initialize` is idempotent), HEAP_098 (parse before any lookup; `eco_entry.cpp` and
`eco_embed.cpp` still borrow the section in place, so its text stays true). No CGEN_* or REP_*
row is touched. Planned rows of later plans that the JIT hosts' hooks must respect from 05 on:
HEAP_100 (`StackMapSections`, 04) and HEAP_102 (`JitLazyResolve`, 05). HEAP_104's text below
already states the lazy case in 05's final terms, and agrees with HEAP_102: the up-front units are
covered by the serialising instruction of `stackMapsComplete`, initialisers run after the link
and before the slot stores, and later units add their sections before any slot points into
them. 05's planned HEAP_104 sentence ("in the JIT, the units of `__eco_init_globals` and
`eco_main` are linked, and their stack map sections added, before `installStackMap` returns") is
contained in it, so 05's step 14 checks the row rather than appending to it.

Row to add (id and name assigned by the master, M1; acceptance greps the name):

```
HEAP_104;Runtime_Heap;ProgramStartOrder;enforced;EVERY ELM PROGRAM STARTS THROUGH eco::runProgram (runtime/src/platform/ProgramStart.cpp, plans/eco-run-jit-02-program-start.md): native executables (eco_entry.cpp), embedded programs (eco_embed.cpp), eco-run, EcoRunner and ecoc -emit=jit. On the mutator thread, in this order: Allocator::initialize, initThread, the kernels' GC root scanners, the program's stack maps into Elm::globalStackMap (installed, or confirmed when the host added sections earlier), __eco_init_globals if present, the effect managers, eco_set_exit_code(0), the host's beforeMain, main, afterMain, the ECO_GC_EXIT_MAJOR major collection where the host honours it, cleanupThread, then the exit code. The stack maps of all code that can run are in place before any compiled Elm code runs, so no collection inside a compiled frame can see a missing map (HEAP_098). A JIT host therefore lowers and links before calling runProgram whatever runs first. The eager EcoJIT (until plans/eco-run-jit-05-lazy-engine.md lands) lowers the whole module through its main lookup. The lazy engine (eco::jit::loadProgram, HEAP_102) writes the stub block and links the data unit, the units of __eco_init_globals and eco_main and the pinned units before runProgram, and every unit under --eager. For such a host the stack-map hook is the engine's ready check (LinkedProgram::stackMapsComplete), which means the engine is ready, not that every map is present: it is true once every unit linked so far has added its section, and it executes a core-serialising instruction on the mutator before the first compiled code runs. Each unit lowered later adds its section (StackMap::addSection, HEAP_100) before any of its code can be reached, and no host parses once a section was added. initGlobals and main are reached through their stubs (LinkedProgram::initGlobals and entry). JIT module initializers of the objects linked before runProgram run inside loadProgram before the heap exists, and those of a unit linked later run on its compile thread under the engine's link lock after the unit's link and before its slots are written, and none may touch the heap or call through a stub (the only one the backend emits is the call-census registration, under ECO_CALL_CENSUS). runProgram references no kernel symbol: the root and effect-manager registrars are hook fields. Process setup is separate: eco::initProgramProcess (unbuffered stdio, SIGPIPE ignored, recorded main thread) first in a host's main, and eco::installExitStatistics (GC-statistics exit and signal handlers) just before runProgram. Executables and eco-run run the program on a new thread of eco::kProgramStackSize (64 MiB), as does EcoRunner with Options::programThread (one mutator, HEAP_007).;runtime/src/platform/ProgramStart.cpp, runtime/src/codegen/eco_entry.cpp, runtime/src/codegen/EcoRunner.cpp, runtime/src/embed/eco_embed.cpp, test/platform/ProgramStartTest.cpp
```

The guest-argv rule is part of sub-plan 07's `SYS_009` (`EcoRunHostContract`, M1); this plan
states it in `System.hpp` and `System.elm` and adds no row of its own.

Documents to update: step 7's list, `docs/options.md` (step 2), `EcoRunner.hpp` (step 3), the
comments in `ecoc.cpp` (step 4), `System.hpp`, `System.cpp`, `System.elm`, `eco_embed.h` (step 6).

## Risks and fallbacks

- **R1. A hidden dependency on the old EcoRunner/ecoc order.** A fixture could depend on the
  effect managers or `__eco_init_globals` running before the stack map is installed. It would
  show as a codegen or JIT E2E failure in step 3 or 4. The new order is the native one, so such a
  fixture would be exposing a bug in itself: investigate it as a bug (failing test first).
- **R2. Compiling before `Allocator::initialize` in EcoRunner.** `registerRuntimeSymbols` already
  runs before `initialize` today (`EcoRunner.cpp:243` vs 249), lookups only link, the stack-map
  listener only copies bytes (`EcoJIT.cpp:245-265`), and the heap reservation probes for free
  address space. A crash in the first JIT test would point here; find the symbol, do not restore
  the old order.
- **R3. The empty-stack-map case keeps a stale map in EcoRunner and ecoc.** Kept to keep
  behaviour; a module with no statepoints cannot collect inside its own frames. If it ever
  matters, the hook can `parse(nullptr, 0)` (a failed parse empties the map,
  `StackMap.hpp:206-207`). Sub-plan 05 replaces this hook body with `linked.stackMapsComplete()`
  (04 changes no caller), so the case ends when EcoRunner and ecoc move to the lazy engine.
- **R8. A host reads "ready" as "complete".** Under the lazy engine the hook's true means only that
  the up-front units have their sections. A later plan that reads `Elm::globalStackMap()` at
  `beforeMain` as the whole program's maps (a count, a dump) would be wrong; it would show as
  counts that grow during the run. The contract item 3 text and HEAP_104 say "ready". Nothing in this
  plan reads the map's size; `ecoc`'s `Stack map: N bytes` line (step 4) reads the engine's
  bytes after `main`, no fixture checks it (a grep of `test/codegen` and `test/span-codegen` for
  `Stack map:` finds nothing). Under the lazy engine `ecoc` prints `Stack map: <k> sections`
  when `k > 0` (05 Design 16), a count taken after `main`.
- **R4. Code moves change link results.** `ProgramStart.cpp.o` joins `.text.eco_runtime`
  (`EcoNativeDriver.cpp:1158-1168`) through the runtime archive instead of the entry archive;
  both are in that section today. It has no weak references (D2), so the known ld64/lld-link
  weak-symbol traps do not apply. The `eco` compiler's own links list `EcoEntryStatic` before
  `EcoRuntimeStatic` on every platform (`compiler/CMakeLists.txt:949-958` macOS force-load,
  `1009-1015` Windows, `1051-1053` Linux inside `--start-group`), so `eco_entry.o`'s new
  reference to `eco::runProgram` resolves there too.
- **R5. Statistics handlers in the wrong process or at the wrong time.** Only
  `installExitStatistics` installs them; only `eco_entry.cpp`'s `main` and `eco-run` (after its
  own fallible work) call it. EcoRunner, ecoc, embedding and the PS tests other than PS-11 never
  do. PS-11 checks that `initProgramProcess` alone installs nothing.
- **R6. `ECO_GC_EXIT_MAJOR` in the test binary.** EcoRunner passes `honourExitMajorGc = false`, so
  a gate that exports the variable does not change JIT E2E runs.
- **R7. `programThread` misses some per-thread state.** It would show as a difference between the
  JIT harness with the flag (sub-plan 10) and without it. D7 lists what was checked (print
  destination, capture, flags, Scheduler, PlatformRuntime, thread-local caches). Fallback: carry
  the missing state in `beforeMain` the same way; the flag stays off by default.

## Contract changes

None to the Final API. The lazy rewrite changes only text that describes the JIT hosts (contract
items 1, 3 and 4 with 07, the contract with 04/08, "What later sub-plans change", D3 steps 4, 7
and 8, D6's `eco-run` column, D10, R3, R8 and HEAP_104's text), and it placed four requirements
on 05. 05's final text (2026-12-15) meets each:

| requirement | where 05 meets it |
|---|---|
| a ready check the `installStackMap` hooks of `eco-run`, `EcoRunner` and `ecoc` return, true once the up-front units have added their sections | `LazyEngine::stackMapsComplete()` / `LinkedProgram::stackMapsComplete()` (05 Design 12, "The ready check"); it also executes a core-serialising instruction on the calling thread (Design 9, "Coherence"), so it must be called on the mutator, which this plan's `installStackMap` guarantees (Final API comment, D3) |
| the stub addresses of `eco_main` and `__eco_init_globals` (null when not defined) before `runProgram` | `LinkedProgram::entry` and `LinkedProgram::initGlobals`, valid when `loadProgram` returns; calling them before `installStackMap` is the host's error (05 Design 12) |
| a lazily linked unit's initialisers run one at a time, before the unit is published | on the linking compile thread under `linkMutex_`, after the link and before the slot stores (05 Design 5 "Initialisers", Design 9 step 6); objects linked inside `loadProgram` the same way, before the heap exists |
| what `EcoRunner` and `ecoc -emit=jit` do on a lowering failure after `main` started | one line `<fatalPrefix>cannot lower or link <function>: <error>`, a stdio flush, `std::_Exit(125)`; `EcoRunner`'s prefix `EcoRunner: `, `ecoc`'s `eco-run: ` (05 Design 14) |

One request on 05 remains (M29 allows it, 05 lands later): 05's step 14 checks HEAP_104 instead
of appending its sentence, which the row already contains ("Invariants and documentation").

The index (rewritten 2026-12-15) already carries this plan's names in 3.5: the signature
`eco_set_guest_argv(int argc, const char *const *argv)` (copies), `eco::initProgramProcess()` and
`eco::installExitStatistics()` (M7), the `ProgramHooks` fields, `ProgramStatus`, `ProgramResult`,
`kProgramStackSize`, `eco::guestArgv`, `EcoRunner::Options::programThread`, and the files
`runtime/src/platform/ProgramStart.{hpp,cpp}`. The `installStackMap` hook is required; a host
that added its sections before `runProgram` passes a hook that only confirms them.

## As built (2026-12-16)

Steps 1-7 are implemented as written; the Final API is unchanged. Differences and how each step
was checked (the run-aot-e2e target and the bootstrap were not run: the series runs full gates only
on the user's go, and `eco-boot-2.js`, which `run-aot-e2e` needs, is absent from this tree):

- **`_beginthreadex`'s stack size** is passed as `static_cast<unsigned>(kProgramStackSize)` in
  `ProgramStart.cpp` and `eco_embed.cpp` (the parameter is `unsigned`; the old code converted
  implicitly). Windows unverified.
- **EcoRunner keeps its own `SIGPIPE` ignore** in `Impl()`: it is a library, not a process, so it
  does not call `initProgramProcess` (as D6 and R5 say).
- **`docs/options.md`:** besides the two `ECO_GC_EXIT_MAJOR` rows, the "Struct defaults" row
  (`eco_entry.cpp:103`) and the stale "Generated program `argv`" row (it named
  `Eco.Kernel.Env.rawArgs` and a file that no longer exists) now point at `ProgramStart.cpp` and
  `System.cpp`'s `processArgs`.
- **The docs package.** `system-kernel/docs.json` and `.docs-package/` are git-ignored here
  (`system-kernel/.gitignore`), so they are not part of the change. They were regenerated
  locally with `make-docs-package.js` and `compiler/node_modules/.bin/elm-doc-preview`, with
  stock Elm 0.19.1 from `build/toolchain/bin` on `PATH` (no `elm` is on `PATH` and
  `system-kernel/node_modules` is not installed); the new `args` text is in the result.
- **Step 2 check (native executables).** In place of `TEST_FILTER=eco-system run-aot-e2e`:
  `test/eco-system/src/ArgsTest.elm` built with Stage 1 (`--optimize`) and the tree's
  `eco-boot-native` against the new `libEcoEntryStatic.a`/`libEcoRuntimeStatic.a`; the
  executable contains `eco::runProgram`; the four by-hand checks pass (three `True` lines and 0;
  one `[gc-stats] normal exit`; `ECO_GC_EXIT_MAJOR=1` gives `Major GC cycles: 1` against 0;
  `| head -c0` gives status 0). The `eco` compiler itself was not relinked (needs a bootstrap).
- **Step 3 check.** `--filter elm` matches every `.elm` test, `eco-system/` included (300 of the
  1,933 cases, among them `ArgsTest`, `SystemEnvironmentWorkerTest` and the stdin programs), so
  the separate `--filter eco-system` run was not repeated.
- **Step 5 check (embedding).** `run-node-addon-tests` passed (the `.node` addons and the three
  C++ embedding examples, freshly linked, contain `eco::runProgram`). In place of the
  `run-aot-e2e` port runs: nine port-host programs built to `.so` with Stage 1 and
  `eco-boot-native` and run under `build/test/aot-port-host`, CHECK lines compared in order
  (script `/tmp/ecorun/02/port/run.sh`): `PortEchoTest`, `PortEchoIntTest`,
  `PortEchoStringTest`, `PortEchoJsonValueTest`, `PortEchoTuple3Test`, `NullableMaybePortTest`,
  `CmdBatchOrderTest`, `MsgIntSubMapTest` pass; `WorkerIntModelTest` is `SKIP-AOT` (it needs
  `-- FLAGS:`), and without flags it fails as expected with `eco_app_start` error 4.
- **PS-9's premise re-checked:** the PS-9 module at depth 10,000 under the new `ecoc -emit=jit`
  (main thread) dies with SIGSEGV; at 1,000 it prints `[eco.dbg] 1000`.
- `ProgramStart.cpp` also compiles with `ENABLE_GC_STATS=0` (checked by hand).

## Open questions for the master

None. The former questions are settled by M6 (`applicationPath` stays `eco-run`'s path,
documented; the `eco_embed.h` comment is corrected to match the code).
