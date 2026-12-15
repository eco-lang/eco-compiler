---
status: not-started
updated: 2026-12-15
---

# `eco run` JIT 13: tooling and release

Part of the series indexed in `plans/eco-run-jit.md`. The lazy-engine contract of 2026-12-15
(`CONTRACT-LAZY`, master rulings M32 and M33) overrides the index where they disagree. This is
the **last** plan of the series (M33b order: 01, 02, 04, 07, 08, 03, 14, 05, 06, 09, 10, 11, 12,
13). It relies on what earlier plans deliver under the contract (listed under "Contract
changes"), and where it changes code an earlier plan created (08's compile threads, possibly 08's
resolver trampoline, 09's `EcoJITTypes.h`), the change is one of its own steps (M29), and where an earlier plan already delivers what it needs
(09's listener types, 05's Windows switch and refusal, 06's unset of `ECO_RUN_REPORT_LOWERING`),
its step only verifies that. Master rulings applied: M1 and M30 (ids SYS_011
`EcoRunCrashReport`, SYS_012 `EcoRunReleaseBinary`), M12 (report names), M15 and M7 (02's hooks
and installers), M17 as the index states it (malloc), M19 and M24 (slab, crashes), M21 and M28
(linker-neutral tooling; debugger names JITLink-only), M22 (owners), M23 (variable prefixes), M25,
M30 and M31 U2 (Windows: 05's option, default ON; `eco-run.exe` in the Windows bundle; the known
defect documented), M27 (14's build needs), M29 (order), M31 U4 (the release images use the LLVM
built without assertions), M33 (the lazy engine: M33c platforms, M33d compile threads, M33e no
collection in the resolver, M33f publication order, M33g mid-run failures). The review
(`reviews/13.md`, R13-1 to R13-22) is answered in the text where each finding applies.

**Changes in the lazy rewrite (2026-12-15).** `eco-run` no longer lowers and links the whole
program before `main`: 08's lazy engine lowers one **unit** (a function plus the callees certain to
run with it) on a compile thread the first time one of its functions is called, after an up-front
**stub object** and **data unit** (contract 3.1-3.5). So every tooling event is **incremental**:
the perf map, jitdump, debugger registration and the crash reporter's code map receive one event
per object (each unit, the stub object, the data unit), delivered on the compile thread that
links it while the guest runs, before any of its code can run (M33f). The code map now grows
while the process runs and stays async-signal-safe. The crash report steps through **stubs**
(no frame) and the **resolver** (a frame record, CFI from 08), and names a crash on a compile
thread as an internal error with the function being lowered. The lowering report is printed at
exit with the lazy totals (01's names). The user page documents `--eager`, `--jit-threads`,
`ECO_JIT_UNIT_MAX_OPS`, `ECO_JIT_EAGER` and the platform rule M33c. M31 U2 (Windows enabled) and
U4 (no assertions) stay as they were.

**Two worlds.** Every step says whether it runs when 09's step 0 was GO (JITLink), NO-GO
(RuntimeDyld only), or both. Step 0 decides which, from 09's front matter.

## Goal

When this plan is done:

- **Profiling.** `ECO_RUN_PERF_MAP=1` writes `/tmp/perf-<pid>.map`, so `perf report` names JIT
  functions; the map grows by one block of lines per unit as units are lowered during the run.
  Under JITLink, `ECO_RUN_JITDUMP=1` writes a jitdump file for `perf inject --jit`, one code-load
  record per function as its unit links.
- **Debuggers.** Under JITLink on Linux, gdb shows Elm function names in a backtrace through JIT
  code: automatically when `eco-run` starts under a debugger, on request with
  `ECO_RUN_DEBUGGER=1`. Each unit is registered when it links, during the run. The object copies
  gdb reads are on the heap, never in the code slab (M24).
- **Crash reports.** A fatal signal prints a backtrace whose JIT frames carry their function
  names, stepping through stubs and the resolver, then the process ends **by that same signal**
  (M24), before and after the guest starts. A crash on a compile thread (inside LLVM) is reported
  as an internal error naming the function being lowered. On by default, off with
  `ECO_RUN_CRASH_REPORT=0`. The report is a declared difference from a native executable.
- **Lowering report.** Printed by 03 at exit (contract section 4, row 03) with the lazy totals
  01 names (M12). This plan adds no phase; it only keeps the summary and total rows out of the
  stderr table's percentage base.
- **Release.** `bin/eco-run` sits beside `bin/eco` in the Linux static musl bundle (tar, zip,
  deb) and the macOS arm64 bundle, and `bin/eco-run.exe` beside `bin/eco.exe` in the Windows zip
  (M31 U2; needs a Windows host or CI run: unverified). The Linux release images use the LLVM
  built without assertions (M31 U4; 01, step 0). It links what `eco` links (M17). The release binary is
  stripped except for the two symbols gdb needs. CI builds it, smoke-tests `eco run` from the
  installed trees, checks it is static and uses `eco`'s allocator, and reports sizes.
- **Version.** `eco-run --version` prints `eco-run ` followed by exactly what `eco --version`
  prints.
- **Documentation.** The user page `docs/eco-run.md` (including lazy lowering, `--eager`,
  `--jit-threads`, `ECO_JIT_UNIT_MAX_OPS`, `ECO_JIT_EAGER` and where lazy mode is on, M33c);
  `eco run` in the Readme, getting-started,
  options reference, bundle layout, examples' headers, the profiling guide, THEORY.md and the
  backend theory pages; the index and every sub-plan's front matter brought up to date.
- **Windows.** `eco run` is enabled (M31 U2, 05's `ECO_RUN_WINDOWS`, default ON) and
  `eco-run.exe` ships in the Windows zip; both unverified here. The known defect (a GC stack walk
  sees only the innermost JIT frame, so a program run with `eco run` on Windows can corrupt its
  heap under collection) and the other gaps are written down here (D11) and, with a warning, on
  the user page.
- **A release checklist** that can be ticked objectively.

Non-goals:

- DWARF (line numbers, variables). eco emits none (C3); function names are what this plan gives.
- lldb on macOS, VTune, Windows debuggers and profilers.
- Crash backtraces in native executables. Their behaviour is the parity reference.
- Developer ID signing and notarisation on macOS (recorded for later, D10).
- Any change to the lowering report's phases or lazy totals (M12; 01's names, 03's printing).
- Tiering and speculative background lowering (a later series: contract M32 U8 answer 3, M33k).
- Any change to the unit plan, the stubs, the slots or the resolver's protocol (08's), except
  the two small edits to 08's code that Step 7 may make (the compile-thread hooks and, only if
  08's resolver lacks one, a frame record).

### Feature table (M21, M28)

"RTDyld" is 08's RuntimeDyld engine; "JITLink" is 09's engine, which exists only if 09's step 0
is GO. On NO-GO only the RTDyld columns exist. On GO, after 09's step 7, POSIX has no RuntimeDyld
(`ECO_JIT_LINKER=rtdyld` is an error there), so the Linux RTDyld column applies only until then.

| feature | Linux, RTDyld | Linux, JITLink | macOS arm64, RTDyld | macOS arm64, JITLink | Windows |
|---|---|---|---|---|---|
| perf map (`ECO_RUN_PERF_MAP`) | yes | yes | file written (no perf on macOS) | same | no (not built for Windows, D11) |
| crash report code map | yes | yes | yes (needs a Mac to verify, Step 12) | same | no (D11) |
| jitdump (`ECO_RUN_JITDUMP`) | no: warning, ignored | yes | no (ELF only) | no | no (RuntimeDyld only, 09) |
| gdb names (`ECO_RUN_DEBUGGER`) | no: warning when set to 1 (M30: no GDB listener on RuntimeDyld) | yes | no (no DWARF; lldb's GDB JIT loader not verified) | no | no |
| lowering report | yes (03) | yes | yes | yes | yes (03; unverified) |
| lazy lowering (M33c) | yes, default | yes, default | no: eager until 08's Mac step passes | same | no: eager (no Win64 resolver) |

Windows is RuntimeDyld only (09). `eco run` works there (M31 U2, unverified) with the known
GC-walk defect of D11. Every tooling feature above works in both modes: in eager mode (`--eager`,
`ECO_JIT_EAGER=1`, and forced on macOS and Windows, M33c) the same events arrive, all before
`main`.

The perf map and the code map are fed by 09's linker-neutral `JitObjectListener` on both linkers.
09 lands those types and their RuntimeDyld feed in its step 0.7 on either outcome
(09, Goal, Design 5 "Linker-neutral interface for 11, 12 and 13" and step 0.7); this plan uses them and does not re-implement them (Step 3
only verifies that they are in the tree). Under the lazy engine a listener's `objectLoaded` runs
once per object (the stub object and the data unit up front, then each unit when it is first
needed), on the compile thread that links it, after relocation and before the unit's slots are
written (M33f: "tooling events delivered (13)" comes before the instruction cache is made
coherent and the slots are stored); so a listener is called concurrently from several compile
threads at start-up and in eager mode, and from one at a time during the run. `objectRemoved` is
never called by `eco-run`: units are never freed (M33f).

## Depends on / provides

### Uses (fixed texts of earlier plans)

| from | interface | use here |
|---|---|---|
| 02 | Final API (02, "Depends on / provides: the Final API"), `runtime/src/platform/ProgramStart.hpp`: `eco::initProgramProcess()` (first in `main`; installs no printing handler), `eco::installExitStatistics()` (GC-statistics atexit and signal handlers, replacing without saving the previous actions, `SA_NODEFER`, no `SA_ONSTACK`, nothing without `ENABLE_GC_STATS`, once per process; a host calls it just before `runProgram`; 02, "The statistics handlers, exactly"), `eco::ProgramHooks { context, registerKernelGcRoots, installStackMap, initGlobals, registerEffectManagers, beforeMain, callMain, afterMain, newThread, honourExitMajorGc }` (`bool (*beforeMain)(void *)`, `void (*afterMain)(void *)`, `afterMain` runs after `callMain` returns), `eco::runProgram`; 02's note for 13 (02, "What later sub-plans change in this code (M29)", the 13 bullet) | the two crash-reporter install points (D6) and the per-thread setup in `beforeMain` / `afterMain` |
| 03 | `runtime/src/jit/EcoRunDriver.{h,cpp}`: `eco::run::Options`, `kHostFailureStatus = 125`, `runTool`, `runLoadedProgram`, `RunContext`, hooks `installStackMap` (or what replaces it: "the engine is ready", contract section 4, row 02), `beforeMain`, `callMain` (03, Design "The driver API" and step 3); the function that sets up 08's lazy engine (`lowerAndLink` in the pre-lazy text; called **the engine set-up** below), the `EcoJITOptions` it passes to 08's engine (called **`engineOptions`** below) and its file-static error mapping to 125 (`failLoad` in the pre-lazy text); the command line of contract 3.8 (`--eager`, `--jit-threads=<n>`, `-O0`..`-O3`, `--report-lowering`, `--verbose`, ...); the lowering report printed at exit (contract section 4, row 03); `versionText()` = `"eco-run " ECO_RUN_VERSION "\nLLVM ..."`; `usageText()`; `ECO_RUN_REPORT_LOWERING`; `LoweringStats::processEpoch()`, `print(os, title)`; `runtime/src/jit/EcoRun.cmake` (library `EcoRunDriver`, target `eco-run`, `_eco_run_version`, 03 step 4); `cmake/EcoMuslAllocator.cmake` with `eco_link_musl_memfuncs_and_allocator(target)`; the size record (03 step 6); the Docker block (03 step 7); `test/eco-run/run-eco-run-tests.sh` (`result`, `run`, `filt_out`, `filt_err`, `$WORK`, `$ROOT`, `$BUILD`, the Stage 1 compile of `test/eco-run/src/*.elm`, case `stack-overflow-parity` and its depth `D`, target `run-eco-run-tests` in `full`; 03, "Tests") | everything this plan extends |
| 04 | `runtime/src/codegen/JitSymbolTable.h`: `eco::jit::SymbolEntry { name, address }`, `kArchiveSymbols`/`kArchiveSymbolCount`, `kLibcSymbols`/`kLibcSymbolCount`, which also hold `eco_jit_resolve` and the resolver symbols (contract section 4, row 04); the process-symbols JITDylib is an EMPTY bare library and the table is in the main library (CGEN_102 `JitSymbolResolution`); `EcoJIT::echoSessionErrors` | the crash reporter's runtime index (names `eco_jit_resolve` frames); the tooling JITDylib stays out of every link order |
| 05 | `eco_native_run_jit` (`runtime/src/codegen/EcoRunLaunch.cpp`), the sibling lookup (`<currentExecutableDir()>/eco-run`), `ECO_RUN`; the CMake option `ECO_RUN_WINDOWS` (default ON, M31 U2), `kRunUnsupportedOnWindows`, `runUnsupportedHere()`, the kernel `Eco.NativeDriver.runSupported` and the refusal before building of a build with the option OFF (05, Design "Windows (M25, M31 U2)", M25, M30, M31 U2); the Windows spawn-wait-exit launcher (05, Design "Replacing the process: `replaceProcess`"); its notes for the user page (05, Design "Modes and settings", "Environment"; "Invariants and documentation", the note for 13's user page); the run flags (05, Design "Arguments and flags") | install layout; Windows status and bundle (Step 10); the user page |
| 06 | `test/aot_e2e_main.cpp` (engines `EcoRun`, `Parity`): `ECO_RUN_REPORT_LOWERING` is unset (06, step 4 item 10); no crash-report variable is set: 06 leaves `ECO_RUN_CRASH_REPORT=0` to this plan (06, Design 2 and "Contract changes", requirement 4 on later plans); `test/scripts/check-eco-run-process.sh` (06, step 9 item 2); `run-jit-run-e2e` with `ECO_RUN=<path>`, and the bundle run 06 leaves to this plan (06, Design 12 "Platforms" and "Contract changes", requirement 4 on later plans) | Step 9 turns the report off in the runner and the process script; Step 11 item 9 runs the bundle parity run |
| 08 (lazy engine) | contract 3.1 (up front: module kept for the run, unit plan, program index, stub object, data unit, init and main units), 3.2 (stub, slot, lazy entry, resolver, `eco_jit_resolve`), 3.3 (units), 3.4 (names `n`, `__eco_body.n`, `__eco_slot.n`), 3.5 (compile threads, `--jit-threads`; listeners called from compile threads), 3.7 (memory), 3.8 (`--eager`, `ECO_JIT_EAGER`, `ECO_JIT_UNIT_MAX_OPS`), M33c (`eco-run: lazy: off (platform)` under `--verbose`), M33f (publication order), M33g (mid-run failure: one `eco-run: ` line naming the function, status 125); from 08's plan: `EcoJIT` on RuntimeDyld, `EcoJITOptions { codeSlabBytes, stackMap, ... }`, `EcoJIT::create`, `codeSlabRange()`, `codeSlabUsedBytes()`, `eco::jit::CodeSlab`, `ECO_RUN_CODE_SLAB_MB` (default 1.5 GiB, at most 2 GiB; slab-full and bad-value messages name it, 125); the program index (names that live for the whole run, contract 3.1 item 2); the function each compile thread runs and the place where it lowers one unit (Step 7's hook sites); the resolver trampoline and its CFI; the `--verbose` line `eco-run: JIT code slab: <used> of <size> bytes, <k> stack map sections` | where `eco-run` passes listeners; Step 6's slab numbers; Step 7's hooks; the user page |
| 09 | Either outcome, step 0.7: `runtime/src/jit/EcoJITTypes.h` with `JitSymbol`, `JitObject`, `JitObjectListener` (`objectLoaded`, `objectRemoved`), `EcoJITOptions::{objectTransform, objectListeners}`, the RuntimeDyld feed `RTDyldEventsListener`, test `JitObjectEvents/*` (09, Goal, Design 5 and step 0.7). GO only, step 1: `JITLinkerKind`, `EcoJITOptions::{linker, linkPlugins}`, `eco::jit::LinkPluginFactory` (gets `LLJIT &` and the layer), `eco::jit::selectJITLinker` in `EcoJITLink.h` (09, Design 6 "Selecting the linker"), `ECO_JIT_LINKER`, the `--verbose` line `eco-run: JIT linker: <rtdyld\|jitlink>` (09, Design 6 and step 1 item 8); step 7 removes RuntimeDyld on POSIX (09, step 7). The decision is 09's front matter (NO-GO: `status: partial`, `remaining` naming NO-GO at step 0; 09, step 8 item 1) | Steps 0, 3, 4, 5 |
| 11 | `EcoRunCacheEnv.def` (prefix `ECO_RUN_` is run-only; `ECO_LOWERING_STATS_CSV`, `ECO_LOWERING_TIMELINE` run-only, audited); `check-run-cache-env.py` rules 1-4; per-unit entries (plus the stub object and the data unit) whose hits link through the same engine and `engineOptions` as fresh units, so they reach the same listeners (contract section 4, row 11); its switches, location, costs and reports for the user page | no table edit is needed (D1); user page text |
| 14 | `cmake/EcoPrivateUnwind.cmake` (14, step 4): configure finds `ld.lld` and `llvm-objcopy` (`find_program`, hints `LLVM_INSTALL_PREFIX/bin` and beside the unwinder's prefix) and the archive (`LLVM_LIBUNWIND_LIBRARY` itself when it is a `.a`, as in the musl release, else `libunwind.a` beside it), else `FATAL_ERROR` naming them; it prints `EcoPrivateUnwind: <archive> (public: ...)`; the Stage D configure returns early (14, step 4, its per-flavour table); 14 leaves the release-image tools to this plan (14, "Requirements on later sub-plans", the 13 bullet; step 4's last check); crash backtraces unaffected | Step 11 item 4 (release image check) |
| 01 | `llvm-config --assertion-mode` and `nproc` in every session; reserved phase names; the names of the lazy totals (time to `main`, time to exit, units and functions lowered and their share, lazy pauses: count, total, maximum; contract section 4, row 01) | measurement records; D8; the user page |

### Provides (for users and the series; no later plan exists)

| thing | where | kind |
|---|---|---|
| `struct eco::run::ToolingOptions` + `ToolingOptions::fromEnvironment()` | `runtime/src/jit/JitTooling.h` (new) | C++ |
| `std::shared_ptr<eco::jit::JitObjectListener> eco::run::makeCodeMapListener(const ToolingOptions &)` | same | C++ |
| `struct eco::run::JitCodeRange { start, end, name, flags }`, `kJitCodeNoFrame`, `const JitCodeRange *eco::run::findJitCode(uint64_t pc)` (async-signal-safe, accepts segments published while it runs), `publishCodeSegment`, `retireCodeSegment` | `runtime/src/jit/JitCodeMap.{h,cpp}` (new, LLVM-free), library `EcoRunCrashReport` | C++ |
| `std::vector<eco::jit::LinkPluginFactory> eco::run::toolingLinkPlugins(const ToolingOptions &)` | same (JITLink only) | C++ |
| `class eco::run::GdbJitRegistrationPlugin` | `runtime/src/jit/JitDebugRegistration.{h,cpp}` (new, JITLink only) | C++ |
| `eco::run::installCrashReporter`, `rearmCrashReporter`, `markGuestStarted`, `enum class CrashThreadKind { Program, Compile }`, `prepareCrashReporterThread(CrashThreadKind)`, `forgetCrashReporterThread`, `noteCrashReporterLowering(const char *)` | `runtime/src/jit/JitCrashReport.{h,cpp}` (new), library `EcoRunCrashReport` | C++ |
| `struct eco::jit::CompileThreadHooks { threadStarted, threadEnding, unitBegins, unitEnds }` and the field `compileThreadHooks` of the options 08's engine takes | `runtime/src/jit/EcoJITTypes.h` (09's LLVM-free header; Step 7 edits 08's and 09's code, M29) | C++ |
| `ECO_RUN_PERF_MAP`, `ECO_RUN_JITDUMP`, `ECO_RUN_DEBUGGER`, `ECO_RUN_CRASH_REPORT` | environment | run-only by 11's `ECO_RUN_` prefix (M23) |
| `cmake/EcoVersion.cmake` (`ECO_VERSION_BASE`, `ECO_VERSION_USER_FACING`) | new | CMake |
| `test/scripts/report-bundle-sizes.sh` | new | CI |
| invariant rows SYS_011 `EcoRunCrashReport`, SYS_012 `EcoRunReleaseBinary` | `design_docs/invariants.csv` | M1, M30 |
| `docs/eco-run.md` | new | user page |

## Current state (verified 2026-12-15)

### C1. What a native executable does when it crashes

- An Elm-level crash calls `eco_crash`: `Elm runtime error: <message>` on stderr, exit status 1
  through `eco_terminate_process(1)`, deliberately not `abort` (`RuntimeExports.cpp:3228-3244`).
- A fault or an assertion's SIGABRT has no handler in a Release build: the process dies by the
  signal. With `ECO_GC_STATS` (default ON outside Release, `CMakeLists.txt:150-158`)
  `signalPrintStats` is installed for SIGABRT, SEGV, BUS, FPE, ILL, INT, TERM, QUIT with
  `SA_NODEFER` and no `SA_ONSTACK` (`eco_entry.cpp:289-305`); it prints the statistics, restores
  `SIG_DFL` and re-raises (`:244-268`). After 02 this is `eco::installExitStatistics()`.
- No crash backtrace exists anywhere. `<execinfo.h>` is used only by diagnostics
  (`ThreadLocalHeap.cpp:231-232`, `NurserySpace.cpp:1126-1127`), with no-op stand-ins on musl
  (`ThreadLocalHeap.cpp:21-28`, `NurserySpace.cpp:34-41`).
- AOT executables are not stripped; Elm functions are local symbols with their names
  (`nm build/test/aot-e2e/eco-divergence/aot-bin/FloatNaNOrderTest`: `t FloatNaNOrderTest_lambda_2`).
- The program thread is 64 MiB (`eco_entry.cpp:57`; 02's `kProgramStackSize`).
- No other crash-signal handler exists: `SignalService` subscribes SIGINT, SIGTERM, SIGWINCH only
  (`system-kernel-cpp/src/eco-system/System/SystemManager.cpp:161` for the program's SIGINT and
  SIGTERM subscriptions, `Terminal/Terminal.cpp:197-198`, `Terminal/TerminalManager.cpp:146`);
  the root-stack guard page only faults (`RootSet.cpp:48-53`).

### C2. LLVM's signal handlers

Only `ecoc.cpp:489`, `eco-boot.cpp:667` and `ecogen.cpp:82` construct `llvm::InitLLVM`. No
`CrashRecoveryContext`, `PrintStackTrace*`, `RemoveFileOnSignal` or `ToolOutputFile` in the code
`eco-run` links. 03 keeps it so ("No `llvm::InitLLVM`, no LLVM signal handler, no crash reporter
(M24)", 03, Design "Process settings"). Spike result 2: `llvm-jitlink`, which has `InitLLVM`, prints "PLEASE submit
a bug report ... Stack dump" with unnamed JIT frames.

### C3. Symbols and debug info in JIT code

- Every op is built with `loc = unknownLoc` (`the-sett/elm-mlir` 6.0.0, `src/Mlir/Mlir.elm:432`);
  the module with `Loc.unknown` (`Backend.elm:455`, `TypeTable.elm:280`). Nothing under
  `runtime/src` creates debug metadata. Objects carry a symbol table and `.eh_frame`, no DWARF.
- Partition locals are made hidden-external (`externalizeAllLocals`, `EcoBackend.cpp:835-850`,
  called per partition at `:5481-5489`); every function and data global gets its own section
  (`EcoBackend.cpp:971-974`).

### C4. Frame pointers

- `needsFramePointerAttr` is set by every driver (`EcoNativeDriver.cpp:220`, `:399`;
  `EcoRunner.cpp:227`). By default only functions with a statepoint or a call to
  `eco_gc_push_stack_range` get `frame-pointer=all`; `ECO_FP_LEAF=0` puts it on every definition
  (`EcoBackend.h:125-129`, `EcoBackend.cpp:1128-1173`). 14 makes a missing attribute on a function
  with a statepoint fatal (M27).
- Runtime C++ has frame pointers only with `ECO_FRAME_POINTERS=ON` (`CMakeLists.txt:200-203`,
  default OFF): there `rbp` may be a general register.

### C5. LLVM pieces (`/opt/llvm-mlir`, 24.0.0git, `llvm-config --assertion-mode` = ON until the rebuild of M31 U4)

| piece | facts |
|---|---|
| `PerfSupportPlugin::Create(EPC, JD, EmitDebugInfo, EmitUnwindInfo)` (`Orc/Debugging/PerfSupportPlugin.h:53-55`) | ELF only; looks up `llvm_orc_registerJITLoaderPerf{Start,End,Impl}` (in `libLLVMOrcTargetProcess.a`) in `JD`; writes `$JITDUMPDIR/.debug/jit/llvm-IR-jit-<date>-<id>/jit-<pid>.dump` (`~` without `JITDUMPDIR`). Spike 1: works without DWARF; spike 9: works with the wrappers in a dedicated bare JITDylib that is in no link order |
| `ELFDebugObjectPlugin(ES, RequireDebugSections, Err)` (`ELFDebugObjectPlugin.h:43-49`) | allocates each object copy with `SimpleSegmentAlloc::Create(JITLinkMemoryManager &, ...)` (nm), i.e. through the link's memory manager, which under 09 is the code slab: ruled out by M24. Its registration action is the EPC bootstrap symbol `orc_rt_ci_aa_sps_GDBJITRegistrar_register` (spike 9 printed the bootstrap map; the plugin worked with nothing defined by eco) |
| `GDBJITDebugInfoRegistrationPlugin` (`DebuggerSupportPlugin.h:23-27`) | MachO only, objects with debug info only: nothing for eco |
| GDB JIT interface | `__jit_debug_register_code`, `__jit_debug_descriptor` are defined once, in `libLLVMOrcTargetProcess.a(JITLoaderGDB.cpp.o)`; `JITLoaderGDB.h:20-43` declares `jit_code_entry`, `jit_descriptor`, `JIT_REGISTER_FN`. Already linked into today's `ecoc` (`nm build/runtime/src/codegen/ecoc`: `T __jit_debug_register_code`, `D __jit_debug_descriptor`) because `SelfExecutorProcessControl` references the registrar |
| `JITEventListener::createGDBRegistrationListener()` | present in `libLLVMExecutionEngine.a` (RuntimeDyld); `LLVM_USE_PERF` is 0, so no RuntimeDyld perf listener |
| `LinkGraph::addDefinedSymbol` (`JITLink/JITLink.h:1341-1353`) | asserts with a `none_of` over `defined_symbols()` (a nested walk over every section's symbols) for every non-local symbol; compiled into `libLLVMJITLink.a` |

**The assertion cost (R13-3), history.** Until the rebuild of M31 U4 (01, step 0), both Linux
LLVM images are built with assertions (`docker/llvm-alpine.Dockerfile:86`, which the release image `static-build.Dockerfile` builds
`FROM`; `docker/llvm-debian.Dockerfile:58`); macOS (`experiments/mac-llvm-build/build.sh:72`) and
Windows are not, so Linux and macOS link times are not comparable. Hidden symbols count as
non-local, and with one section per function the scan grows faster than quadratically. Measured
per object, whole process, `llvm-config --assertion-mode` ON, 24-core host (per-object cost does
not depend on the core count):

| hidden functions in one object, function and data sections | 800 | 1,000 | 2,400 | 2,500 | 4,750 | 5,000 | 10,000 |
|---|---|---|---|---|---|---|---|
| link time (s) | 0.03 (13, 2026-12-15) | 0.04 (review) | 0.26 (13) | 0.28 (review) | 1.90 (13) | 2.72 (review) | 15.99 (review) |

Without function sections 5,000 take 0.15 s and 10,000 0.58 s (review). The automatic split is
`min(4 x cores, defined / 128)` partitions (`EcoBackend.cpp:884-897`); the compiler has about
76,000 functions (`stats-backend-opt/spikes/s5/report.txt:1`) plus data globals, which are also
hidden and sectioned. JITLink links graphs one after another on the lookup's thread (09 Design 1).
So, functions only (a lower bound):

| machine | partitions | functions per object | JITLink link time, asserting LLVM |
|---|---|---|---|
| 24 cores | 96 | about 800 | 96 x 0.03 = about 3 s |
| 8 cores | 32 | about 2,400 | 32 x 0.26 = about 8 s |
| 4 cores | 16 | about 4,750 | 16 x 1.90 = about 30 s |

These costs recur on every warm-cache hit (11 rebuilds graphs from cached objects). RuntimeDyld
builds no `LinkGraph` and does not pay them. All numbers above are with assertions ON; they are
kept as history. The user decided (M31 U4) that the release and dev LLVM images are rebuilt
without assertions (01, step 0, gives the edits and the check); the duplicate-name scan is then
not compiled in. 09's step 0 measures the real program at these partition counts on the
rebuilt LLVM under M21/M28 and may still be NO-GO. This plan works either way: every feature it
needs on both linkers runs on RuntimeDyld.

The table above describes the eager whole-program engine (EcoSplit partitions). Under the lazy
engine the partitions are replaced by units, which are small objects, so the per-object scan is
small for them; but the stub object defines one global stub symbol per defined function, about
76,000 for the compiler (`stats-backend-opt/spikes/s5/report.txt:1`: 73,695 exported plus 2,175
internal), and the data unit one per global. With assertions ON, spike 6's
40,000 global functions in one object took 9.9 s. 09's step 0 measures the stub object under both
linkers (contract section 4, row 09); after the rebuild of M31 U4 the scan is not compiled in.
None of this changes what this plan builds.

LLJIT also needs a process-symbols JITDylib even when no process search is wanted:
`setLinkProcessSymbolsByDefault(false)` fails `create()` with "Native platforms require a process
symbols JITDylib" (spike 5). 04 already uses an empty bare one.

### C6. The lowering report

03 records into an `eco::LoweringStats` with the title `eco-run lowering stats` and M12's names
(03, Design "Lowering report (M12, 01's contract)"). Under the lazy engine 03 prints it **at
exit** (contract section 4, row 03), because units are lowered after `main` too; it then carries
01's lazy totals. Facts of today's class:

- `print` divides every phase by the sum of all phases (`LoweringStats.cpp:250-252`, used at
  `:255-257`). A summary row such as `eco-run: process start to guest main` contains other
  phases, so the stderr table's percentages come out about half of what they should be; a lazy
  total that overlaps phases in time (the mutator's pause while a unit is lowered) would skew
  them the same way.
- An entry holds only a total and a count (`LoweringStats.h:138-141`): a count can be shown in
  the `calls` column, a maximum cannot.
- `print` "must not be called while any thread may still be recording into this object"
  (`LoweringStats.h:122-123`). At exit no compile thread records: units are lowered only while
  the mutator waits (M33d), and nothing is lowered speculatively (M33k).
- The CSV (`ECO_LOWERING_STATS_CSV`, `section,name,seconds,calls`, `LoweringStats.cpp:212`) has no
  percentages; 01 reads the CSV.

### C7. What each bundle links

| bundle | user executable (`EcoNativeDriver.cpp:944-969`, `:1091-1099`) | `eco` | `eco-run` (03, M17) |
|---|---|---|---|
| Linux static musl (tar, zip, deb) | musl, `mimalloc.o` and `memfuncs.o` ahead of `libc.a`, libc++, LLVM libunwind | jemalloc by default (`ECO_MUSL_ECO_ALLOCATOR`, `CMakeLists.txt:559-574`), memfuncs | same as `eco`, through `eco_link_musl_memfuncs_and_allocator` |
| Linux glibc dev | glibc malloc, dynamic libstdc++, `libunwind.so` | glibc malloc | glibc malloc |
| macOS arm64 | libSystem | libSystem | libSystem |

Every static musl binary gets 8 MiB default thread stacks (`-z stack-size`, `CMakeLists.txt:263-267`);
the AOT link of user executables passes no such flag, so their extra threads get musl's 128 KiB.
The mutator is 64 MiB in both. Under mimalloc the lowering of a large program "peaked near glibc's
10.7 GiB" (`CMakeLists.txt:559-563`), which is why `eco` uses jemalloc.

### C8. Stripping and packaging

- Release `eco` links with `--strip-all` (`compiler/CMakeLists.txt:1086-1090`); the Docker build
  strips it again (`static-build.Dockerfile:277-283`). 03's Docker block runs `strip -s` on
  `eco-run` (03 step 7).
- `CPACK_STRIP_FILES` is ON (musl, `CMakeLists.txt:1374`), ON (macOS, `:1434`), OFF (Windows,
  `:1470`). It acts only through `install(TARGETS)` strip rules: a scratch project
  (`13/cpk/`, CMake 3.25) generates `if(CMAKE_INSTALL_DO_STRIP) execute_process(COMMAND
  ".../llvm-strip" ".../bin/a")` for `install(TARGETS a)` and **no** strip rule for
  `install(PROGRAMS $<TARGET_FILE:b>)`. A plain `strip` removes every symbol. (So the comment at
  `CMakeLists.txt:1371`, "Strips the eco binary and bundled ld.lld", is wrong about `ld.lld`,
  which is installed with `install(PROGRAMS ...)` at `:760`.)
- Nothing in `eco-run` needs a symbol table at run time: the symbol table is compiled-in data
  (04), the stack maps come from loaded memory (08), `dl_iterate_phdr`/`dladdr` serve native
  executables only (`runtime/src/platform/StackMapSection.hpp:13`, `:94-102`). Only a debugger
  needs `__jit_debug_register_code` and `__jit_debug_descriptor` by name (spike 7).
- The deb installs under `/usr/local` (`cmake/CPackProjectConfig.cmake`).

### C9. CI

- `linux-aot.yml`: job `test` runs `full` (so `run-eco-run-tests`); job `bundle` builds
  `static-build.Dockerfile` (`--target eco`, `:272-273`; 03 adds `eco-run`), packages (`:289`),
  smoke-tests the extracted tarball (`:307-329`), a Debian `glibc-smoke` stage installs it at
  `/opt/eco` (`:436-441`); the job exports bundles (`linux-aot.yml:486-496`) and checks `/eco`
  from target `eco-static` (`:498-516`, stage `FROM scratch AS eco-static`,
  `static-build.Dockerfile:381-382`).
- `mac-aot.yml`: JIT E2E (`:201-209`), `--target eco` builds (`:232`, `:404`), Mach-O and ad-hoc
  checks (`:407-426`), bundle smoke (`:440-473`), floor and `otool` (`:475-505`), clean-Mac
  `bundle-smoke` job (`:549-638`).
- `win-aot.yml`: JIT E2E and `eco --help` on the zip (`:486-526`).
- `release.yml` (`:113-133`, "Build release notes") and `publish-nightly.yml` (`:131`) collect
  the bundles from these jobs; `eco-run` reaches them inside the archives with no edit.
- The `eco-dev` image has gdb, lldb, perf (`docker/eco-dev.Dockerfile:41`).

### C10. macOS signing

Ad-hoc signed, no hardened runtime, no notarisation (`plans/mac-self-contained-bundle.md:50-51`,
`:294-299`). The JIT E2E suite runs JIT code on macOS CI that way (`mac-aot.yml:201-209`).

### C11. Windows

- `EcoJIT`'s Windows memory manager registers no unwind data (`EcoJIT.cpp:44-53`); the GC's
  Windows `step` stops when `RtlLookupFunctionEntry` finds nothing (`StackUnwind.cpp:58-66`).
  Review 14 confirmed from the code that a Windows GC walk therefore scans only the innermost JIT
  frame (M25): a latent bug of today's Windows JIT test harness, whose suite (`win-aot.yml`,
  `test.exe`) passes anyway (no collection with deeper JIT frames holding moved roots in its
  programs, or no check that would see it; not investigated, Windows is low priority).
- `cmake/LLVMLibunwind.cmake:35`, `:43` say "the JIT registers frames via RtlAddFunctionTable";
  no such call exists in `runtime/src`. Stale.
- `JITInvokePacked` skips IR optimisation on Windows (`EcoBackend.cpp:5652-5653`); 08 retires it.
- 05 has a spawn-and-wait launcher for Windows, compiled with its CMake option `ECO_RUN_WINDOWS`
  (default ON, M31 U2), and refuses `eco run` on Windows before building, with
  `eco run is not supported on Windows yet` and exit 1, only in a build with the option OFF (05,
  Design "Windows (M25, M31 U2)", M25, M30, M31 U2). This plan adds no Windows gate of its own
  (05, "Depends on / provides", the 13 bullet); Step 10 verifies 05's switch is in the tree and
  adds `eco-run.exe` to the Windows bundle and its CI.
- The Windows bundle today (C8, C9): CPack ZIP of the component `BundleWindows`
  (`CMakeLists.txt:1441-1478`), whose rules are in the top-level `if(WIN32 AND NOT
  ECO_FRONTEND_ONLY)` block (`:1083-1196`) and, for `bin/eco.exe`, in `compiler/CMakeLists.txt`
  (`:1113-1121`); produced by `win-aot.yml`'s `bundle` job (preset `win-release`, `:453-456`;
  `cmake --build build-release --target eco`, `:458-462`; `--target package`, `:476-484`; smoke
  test, `:486-526`; upload, `:548-558`). The Windows LLVM is the `windows` artifact of
  `llvm-build.yml` (`experiments/win-llvm-build/build.ps1`, assertions OFF, `:77`).

### C12. Documentation

`Readme.md:75-82`, `docs/getting-started.md:31-48`, `docs/options.md:54-80`,
`design_docs/distribution.md:28-76`, `guides/perf-profiling.md`, the example headers
(`examples/system/src/{Hello,Cat,Ls,Nl,HttpEcho,TcpEcho,TlsGet,UdpEcho,WsEchoServer,WsChat}.elm`
with `eco make ... && ./x`, `WsClient.elm` without a run part, `examples/benchmarks/src/Bench.elm`),
`THEORY.md:76` ("The JIT and AOT paths share all of this code and differ only in the final step"),
`design_docs/theory/backend/backend.md:3`, `:21`, `:28`, `:113`, `:149-150` and
`native-drivers.md` (JIT "for tests and tools") know nothing of `eco run`.

### Spike (2026-12-14 and 2026-12-15)

Code in `/tmp/claude-1000/s/431616078055/scratchpad/jit-series/13/spike/`: `jitspike.cpp`
(LLJIT + JITLink, a bare process JD with an explicit table, a perf-map plugin, PerfSupportPlugin,
ELFDebugObjectPlugin, a frame-pointer crash handler), `jitspike2.cpp` (tooling wrappers in a
dedicated bare JD), `jitspike3.cpp` (an own heap-copy GDB registration plugin). Assertion mode ON,
24 cores.

| # | result |
|---|---|
| 1 | jitdump + `perf inject --jit`: `perf report` names `elm_fib` (92 %), with or without DWARF; magic `44 54 69 4a` |
| 2 | `llvm-jitlink` prints LLVM's "PLEASE submit a bug report" dump with unnamed JIT frames |
| 3 | perf map: one `start size name` line per JIT function, local ones included; `perf report` names `elm_fib` (94 %) |
| 4 | gdb `bt`: `??` without registration; `elm_crash`, `elm_outer`, `main` with `ELFDebugObjectPlugin(..., false, ...)`, no DWARF |
| 5 | `setLinkProcessSymbolsByDefault(false)` fails `create()`; a bare process JD works |
| 6 | 40,000 global functions in one object: 9.9 s; localized: 0.13 s (reproduced by the review: 9.78 s) |
| 7 | `strip -s`: gdb loses JIT names; `strip -s --keep-symbol=__jit_debug_register_code --keep-symbol=__jit_debug_descriptor`: names back |
| 8 | handler prints JIT names for frames 0-2, the process dies by SIGSEGV (139) |
| 9 | perf wrappers only in `<eco tooling>` (a bare JD in no link order): jitdump written (magic checked); with no wrappers anywhere: `Symbols not found: [ llvm_orc_registerJITLoaderPerfStart, ... ]`. `ELFDebugObjectPlugin` works with no wrapper defined anywhere (EPC bootstrap symbol) |
| 10 | own plugin (heap copy of the input object, `sh_addr` of each uniquely named `SHF_ALLOC` section set from the graph section's range in a post-allocation pass, registered through `__jit_debug_descriptor` / `__jit_debug_register_code` at `notifyEmitted`): gdb shows `elm_crash`, `elm_outer`, `main` for objects built with and without `-ffunction-sections -fdata-sections` (3 and 6 sections patched) |

## Design

### D1. Switches (M23)

All are environment variables of `eco-run`, read once in `runTool`. `eco run` passes its
environment through (05, `execv`). No command-line option is added (index 3.2 unchanged). Every
name starts with `ECO_RUN_`, so 11's prefix rule makes them run-only with no `.def` edit, and
11's check rule 3 accepts them in the `EcoRunDriver` archive.

| variable | values | default | effect | where |
|---|---|---|---|---|
| `ECO_RUN_PERF_MAP` | `1` | off | write `/tmp/perf-<pid>.map` | Linux, macOS; both linkers |
| `ECO_RUN_JITDUMP` | `1` | off | add `PerfSupportPlugin`; honours `JITDUMPDIR` | Linux, JITLink only |
| `ECO_RUN_DEBUGGER` | `0`, `1` | unset: on when traced at start (Linux) | add `GdbJitRegistrationPlugin` | Linux, JITLink only |
| `ECO_RUN_CRASH_REPORT` | `0` | on | install the crash reporter | Linux, macOS; both linkers |
| `ECO_RUN_REPORT_LOWERING` | `1` | off | 03's report; same as `--report-lowering` | all |
| `ECO_LOWERING_STATS_CSV` | path | unset | the report also as CSV (existing) | all |
| `ECO_FP_LEAF` | `0` | leaf-selective | frame pointers on every function (existing; changes code: keyed by 11) | all |

Other values of the first four count as unset. `ECO_RUN_JITDUMP=1` or `ECO_RUN_DEBUGGER=1` under
RuntimeDyld (always in the RuntimeDyld-only world; on GO only while `ECO_JIT_LINKER=rtdyld` still exists on
POSIX; on Windows the program does not run) prints once, always: `eco-run: warning:
ECO_RUN_JITDUMP needs the JITLink linker; this eco-run links with RuntimeDyld; ignored` (same
text with `ECO_RUN_DEBUGGER`). The automatic debugger case prints nothing. On RuntimeDyld there is
no GDB registration at all: LLVM's `createGDBRegistrationListener` is not used (M28, M30).

The settings that change code (`ECO_JIT_*`: `ECO_JIT_FUNCTION_SECTIONS`,
`ECO_JIT_MAX_SYMBOLS_PER_OBJECT` from 08; `ECO_JIT_LINKER` only on GO; `ECO_JIT_TLS` only if 10
is GO) are the owning plans'; this plan only documents them (D12).

### D2. The code map, fed by `JitObjectListener` (M21, M28), growing during the run

One structure serves the perf map and the crash reporter: `[start, end) -> name` for every JIT
function, stub and lazy entry. It is a `JitObjectListener` (09 Design 5), so it works on both
linkers:

- JITLink (GO): 09's `ObjectEventsPlugin` (finalize / deallocation actions).
- RuntimeDyld: `RTDyldEventsListener` on 08's layer, landed by 09's step 0.7 on either outcome
  (09 Design 5). Step 3 verifies it is there; this plan carries no copy of it.

**Incremental by construction.** The lazy engine links the stub object and the data unit up
front, then one unit at a time when it is first needed (contract 3.1, 3.2). Each link calls
`objectLoaded` once, on the compile thread that links it, before the unit's slots are written
(M33f), so a function's range is in the map before any code can jump to it, and a crash inside a
unit that was linked a moment earlier is named. In eager mode the same events all arrive before
`main`. There is no batch at start and no end-of-load step.

**Names.** A range carries the symbol name the object defines, unchanged, so the crash report,
the perf map, jitdump and gdb show one name per address: a unit's function body is
`__eco_body.<n>`, its stub is `<n>` (contract 3.4), local functions keep their names. The user
page explains the prefix.

**Which ranges have no frame.** A stub is one indirect jump through its slot, with no frame
(contract 3.4); a lazy entry only passes the function's index on to the resolver. Neither pushes
anything, so while the program counter is in one, the return address of the call that entered
the stub is the word at `sp`. The listener marks every code symbol of the **stub object** with
`kJitCodeNoFrame`; it recognises the stub object as the object that defines at least one symbol
starting `__eco_slot.` (contract 3.4 names it). Exception: a resolver trampoline that 08 places in
the stub object builds a frame record (D6, "Stubs and the resolver"); Step 0 records its symbol
name(s) and Step 4 lists them in `kFramedStubObjectSymbols`, which keep the default flags.

**Sizes.** 09's `JitSymbol::size` is 0 when the object gives none (`EcoJITTypes.h`, 09). 08 makes
the stub object without LLVM code generation (contract 3.4), so its symbols may have no size. A
code symbol of size 0 gets `end` = the start of the next code symbol of the same object (sorted by
address), at most `start + 64`; the last one gets `start + 16` (a stub is 6 bytes on x86-64,
`jmpq *disp(%rip)`; at most 16 on arm64). Sized symbols keep their size.

**Representation**, for a reader that may be a signal handler on any thread at any moment while
compile threads keep adding segments:

- A **segment** per object: a sorted array of `JitCodeRange { start, end, name, flags }`, bounds
  `lo`, `hi`, the object key, and `std::atomic<bool> live`. Segments, arrays and names are
  allocated once (by the writer, never in a handler) and never freed or moved.
- A two-level table that grows without moving anything: a fixed array of chunk pointers
  `std::atomic<std::atomic<const Segment *> *> gChunks[kMaxChunks]` (`kMaxChunks = 1024`, 8 KiB
  of BSS) and chunks of `kChunkSize = 4096` segment pointers (32 KiB each) allocated by the writer
  when the first segment of a chunk is published; `std::atomic<size_t> gSegmentCount`. Capacity:
  4,194,304 segments, far above the number of objects one run can link (at most one unit per
  defined function, about 76,000 for the compiler at the smallest unit size, C5, plus the stub
  object and the data unit). Past the cap new segments are not recorded and
  `eco-run: warning: crash report code map full` is printed once.
- **Publish** (writer, under the listener's `std::mutex`): `n = gSegmentCount` (relaxed: only
  writers change it, under the mutex); if `gChunks[n / kChunkSize]` is null, allocate the chunk
  zeroed and store its pointer (release); store the segment pointer in its slot (release); then
  `gSegmentCount = n + 1` (release). A reader that sees the new count (acquire) therefore sees the
  chunk pointer, the segment pointer and the segment's contents.
- **Lookup** (`findJitCode`, async-signal-safe): load the count (acquire), scan segments newest
  first, skip a null chunk or segment, skip a segment whose `[lo, hi)` does not hold `pc` or that
  is not `live`; inside one, binary-search. No lock, no allocation, no write. A segment published
  while the scan runs is simply not seen by it (the scan reads the count once). Cost at the cap
  of 76,000 segments: one bounds test each per frame, 128 frames at most, about 10 million tests
  in the worst case, milliseconds, only after a crash.
- `objectRemoved(key)` clears `live` on that key's segment before the memory is freed (09's
  contract: "objectRemoved runs before its memory is freed"). `eco-run` never frees a unit (M33f),
  so this happens only in hosts that destroy an engine (tests). Writers take a `std::mutex`;
  readers never do.

Rejected: one sorted vector replaced per load (a handler could read a freed vector); a lock (a
crash while it is held would deadlock the report); the eager design's single fixed table of
65,536 segment pointers (its bound was `--split`'s cap of 65,536 partitions, and `--split` is
gone; at the smallest unit size the compiler alone has more units than that).

### D3. The perf map

With `ECO_RUN_PERF_MAP=1`, the code-map listener also opens `/tmp/perf-<getpid()>.map` with
`::open(..., O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644)` at its first object, formats each
object's code ranges as `"%llx %llx %s\n"` (start, size, name) into one buffer and writes it with
`::write` under its own mutex, so lines of concurrent loads (several compile threads at start-up
and in eager mode) never interleave. perf looks only in `/tmp`; the file is not deleted (perf
reads it after the process ended). Lines are written when an object is announced: the stub
object's and the data unit's before `main`, each unit's when it is first needed, so the map grows
during the run and is complete when the process ends (perf reads it only then). If a later unit
fails to link, the process exits 125 (M33g) and the lines stay, harmlessly (R13-19). Stub lines
name `<n>`, body lines `__eco_body.<n>` (D2), so a sample in a stub is not counted as the
function's own. Runtime and kernel frames are named by perf from `eco-run`'s own symbol
table, which the release binary strips (D10); there they show as addresses.

### D4. jitdump (JITLink only)

A `LinkPluginFactory` (09) that, given `LLJIT &J`:

1. finds or creates `J.getExecutionSession().createBareJITDylib("<eco tooling>")` (in no link
   order, so JIT code can never resolve against it: CGEN_102's empty process library is kept);
2. defines there, with `absoluteSymbols`, `llvm_orc_registerJITLoaderPerfStart`, `...PerfEnd`,
   `...PerfImpl` (declared in `TargetProcess/JITLoaderPerf.h`; spike 9);
3. returns `PerfSupportPlugin::Create(EPC, tools, /*EmitDebugInfo=*/false, /*EmitUnwindInfo=*/true)`.

`EmitUnwindInfo` lets `perf report --call-graph dwarf` unwind JIT frames after `perf inject --jit`.
The plugin adds its records per link graph, so under the lazy engine one batch of code-load
records arrives per unit as it links, from a compile thread. Concurrent links are safe: the
process-side writer `llvm_orc_registerJITLoaderPerfImpl` serialises on a file-static mutex
(`nm` of `JITLoaderPerf.cpp.o` in `/opt/llvm-mlir/lib/libLLVMOrcTargetProcess.a` shows the local
`b Mutex` and `b State` and the calls `U pthread_mutex_lock`, `U pthread_mutex_unlock`). The
stub object and the data unit are linked like any object (contract 3.1 item 3), so under JITLink
the plugin sees them too; the stub object is made without LLVM code generation and has no unwind
records of its own, which is right for frame-less stubs. A
failure to create the plugin is an `eco-run` start-up failure (125): the user asked for it; a
failure while a later unit links is that unit's link failure (M33g, 125). Usage: `perf record -k 1
-g -- eco run src/Main.elm`; `perf inject --jit -i perf.data -o perf.jit.data`; `perf report -i
perf.jit.data`. The `.so` files go under `$JITDUMPDIR/.debug/jit/` (`~/.debug/jit/` by default)
and are never cleaned by eco; the user page says how to remove them.

### D5. Debugger registration (JITLink only; copies on the heap)

LLVM's `ELFDebugObjectPlugin` puts its copies in the link's memory manager, which is the code
slab under 09; M24 forbids that. So `eco-run` has its own plugin, `GdbJitRegistrationPlugin`
(spike 10 shows the approach works):

- `notifyMaterializing(MR, G, Ctx, InputObj)`: copy `InputObj` into a `std::unique_ptr<char[]>`
  (heap), keyed by `&MR`. Objects that are not ELF64 little-endian, or whose section header table
  is out of range, are skipped (no registration, no error).
- `modifyPassConfig`: a `PostAllocationPasses` entry (final addresses are known then) that sets
  `sh_addr` of every `SHF_ALLOC` section whose name is unique in the object to
  `jitlink::SectionRange(*G.findSectionByName(name)).getStart()` (non-empty ranges only). Others
  keep 0: with function sections every function has its own uniquely named section, so every
  function is named; a duplicate name is at worst a data section.
- `notifyEmitted(MR)`: link a `jit_code_entry { symfile_addr = copy, symfile_size }` at the head of
  `__jit_debug_descriptor.first_entry`, set `relevant_entry`, `action_flag = JIT_REGISTER_FN`,
  call `__jit_debug_register_code()`, and file the entry under `MR`'s resource key
  (`MR.withResourceKeyDo`). One process-wide mutex guards the descriptor: nothing else in
  `eco-run` registers objects (LLVM's plugin is not used).
- `notifyRemovingResources(JD, K)`: for each entry under `K`, unlink it, `JIT_UNREGISTER_FN`,
  call `__jit_debug_register_code()`, free the copy. `notifyFailed`: drop the pending copy.
  `notifyTransferringResources`: re-file.
- Cost: heap memory equal to the objects' bytes, a `memcpy`, one debugger notification per object.
  Slab use is unchanged.
- **Incremental.** Under the lazy engine each unit is registered when it links, on the compile
  thread that links it, while the mutator waits in the resolver (M33d): `notifyEmitted` runs
  before the unit's slots are written (M33f), so gdb knows a function before it can run.
  `gDescriptorMu` serialises concurrent registrations (start-up and eager mode). Under a
  debugger every registration is a stop at `__jit_debug_register_code` that gdb handles and
  resumes: a short run registers few units, but `--eager` on the compiler registers thousands
  (each unit, the stub object, the data unit); Step 6 measures that worst case.

**Default: automatic.** `ECO_RUN_DEBUGGER=1` on, `0` off. Unset: on when the `TracerPid:` line of
`/proc/self/status` is not `0` at start (read with `::open`/`::read`; `eco run` `execv`s under the
same tracer). Attaching later (`gdb -p`) needs `ECO_RUN_DEBUGGER=1` at start. Step 6's measurement
may switch the default to "always on" by its rule.

**macOS**: no plugin (MachO's needs DWARF). `ECO_RUN_DEBUGGER=1` there prints the D1 warning with
"needs Linux" instead of "needs the JITLink linker".

**Stripping**: gdb finds the interface by name, so the release strip keeps the two symbols (D10).
`JitDebugRegistration.cpp` references `__jit_debug_descriptor`, which keeps `JITLoaderGDB.cpp.o`
linked; `SelfExecutorProcessControl` already does (C5).

### D6. The crash reporter (M24)

**Library.** `runtime/src/jit/JitCrashReport.{h,cpp}` in a new static library `EcoRunCrashReport`
that includes no LLVM header and is compiled with `eco_runtime_asserts` (so a Release build has
`-DNDEBUG`, R13-20). It contains no `assert`. The library also holds the code map itself (`JitCodeMap.{h,cpp}`,
LLVM-free: the segment table, `findJitCode`, `publishCodeSegment`, `retireCodeSegment`), which
`JitTooling.cpp`'s listener fills; it depends on nothing else but 04's `JitSymbolTable.h`.

```cpp
// runtime/src/jit/JitCrashReport.h
#ifndef ECO_JIT_CRASH_REPORT_H
#define ECO_JIT_CRASH_REPORT_H
namespace eco::run {
// Stage 1 (plans/eco-run-jit-13-tooling-and-release.md D6): saves the current actions of the
// crash signals and installs the reporter for them; registers the calling (main) thread's stack
// and an alternate signal stack for it; builds the runtime symbol index. Call once, on the main
// thread, right after the command line was parsed. `programName` is copied. No-op on Windows.
void installCrashReporter(const char *programName);
// Stage 2: call right after eco::installExitStatistics() (just before eco::runProgram). For
// each signal whose current action is not the reporter itself (installExitStatistics replaced
// it with the GC-statistics handler), saves that action as the previous one and installs the
// reporter again, chaining to it. Where the reporter is still installed (a build without
// ENABLE_GC_STATS: installExitStatistics installed nothing), the stage-1 previous action is kept,
// so the reporter never chains to itself.
void rearmCrashReporter();
// From now on a crash is the guest's (wording only: every crash ends by its signal).
void markGuestStarted();
// The kind of a registered thread; it chooses the report's first line.
enum class CrashThreadKind { Program, Compile };
// On the calling thread: registers its stack in a free slot and gives it an alternate signal
// stack. Called on the program thread (eco-run's beforeMain hook, kind Program) and on each of
// the lazy engine's compile threads (CompileThreadHooks::threadStarted, kind Compile). Without a
// free slot the thread stays unregistered (frame 0 only). forgetCrashReporterThread (afterMain
// hook, CompileThreadHooks::threadEnding) undoes both, on the same thread.
void prepareCrashReporterThread(CrashThreadKind kind = CrashThreadKind::Program);
void forgetCrashReporterThread();
// On a registered compile thread: the function whose unit it starts lowering (a name that lives
// for the whole run, from 08's program index), or null when the unit is done.
void noteCrashReporterLowering(const char *functionName);
} // namespace eco::run
#endif
```

**Order in `runTool`** (one place each, R13-15):

| when | call |
|---|---|
| first in `main` | `eco::initProgramProcess()` (02; installs no signal handler) |
| after `parseCommandLine` succeeded and `Help`/`Version` returned | `installCrashReporter(o.programName.c_str())` unless `ECO_RUN_CRASH_REPORT=0` |
| `runLoadedProgram`, after `eco::installExitStatistics()` (02's Final API: just before `runProgram`, after the up-front set-up succeeded: stub object, data unit, init and main units, contract 3.1) | `rearmCrashReporter()`, then `markGuestStarted()`, then `eco::runProgram` |
| the engine set-up, where it fills `engineOptions` (before 08's engine starts its compile threads) | `engineOptions.compileThreadHooks = crashReporterHooks()` (Step 7) unless `ECO_RUN_CRASH_REPORT=0`; 08's compile threads then call `prepareCrashReporterThread(CrashThreadKind::Compile)` first, `noteCrashReporterLowering(name)` / `(nullptr)` around each unit, `forgetCrashReporterThread()` last |
| `beforeMain` hook, first line | `prepareCrashReporterThread(CrashThreadKind::Program)` |
| `afterMain` hook (new in `eco-run`) | `forgetCrashReporterThread()` |

**Signals**: SIGSEGV, SIGBUS, SIGILL, SIGFPE, SIGABRT, and SIGTRAP on arm64 (`brk` from
`llvm.trap`). Installed with `SA_SIGINFO | SA_ONSTACK`, `sa_mask` = all six blocked, no
`SA_NODEFER`. SIGINT, SIGTERM, SIGQUIT and SIGPIPE are untouched.

**Stacks the walk may read.** A fixed table `gStacks[kMaxStackSlots]` (`kMaxStackSlots = 64`) of
`{std::atomic<uintptr_t> lo, hi; std::atomic<int> kind; std::atomic<const char *> lowering;
std::atomic<bool> used}`: slot 0 the main thread (stage 1), slot 1 the program thread
(`beforeMain`, cleared in `afterMain`), slots 2-63 the compile threads (claimed by a
compare-and-swap on `used` in `prepareCrashReporterThread`, released in
`forgetCrashReporterThread`). 62 compile slots exceed 08's default thread cap (at most 8,
contract 3.5); with a larger `--jit-threads` the threads beyond the slots stay unregistered.
Bounds: Linux `pthread_getattr_np` + `pthread_attr_getstack` (`lo` = address, `hi = lo + size`);
macOS `pthread_get_stackaddr_np` (the **top**) and `pthread_get_stacksize_np` (`lo = top - size`).
These are called at registration, never in the handler. The handler never reads a
`thread_local`: on macOS that is a TLV whose first access may `malloc` (R13-6). The registering
functions (never the handler) keep the calling thread's slot index in a `thread_local int`, so
`noteCrashReporterLowering` and `forgetCrashReporterThread` find it. The handler finds the stack
by address, in two passes: first a slot with `lo <= sp < hi`, then (overflow just below a stack)
a slot with `lo - 1 MiB <= sp < lo`; thread stacks may lie closer than 1 MiB to each other, and the
exact pass keeps a neighbour's tolerance band from claiming a frame.

**Alternate stacks.** Main thread: a static 64 KiB array. Program thread and each compile
thread: a 64 KiB `mmap` made in `prepareCrashReporterThread`; `forgetCrashReporterThread` disables
it (`SS_DISABLE`) and unmaps it. A crash on any other thread without an alternate stack runs the handler on that thread's
stack, which is fine for anything but an overflow there.

**Installing** (`installHandlers`, both stages), per signal: `sigaction(sig, nullptr, &cur)`; if
`cur` is not the reporter (`(cur.sa_flags & SA_SIGINFO) && cur.sa_sigaction == crashHandler`),
`gPrev[sig] = cur`; then `sigaction(sig, &mine, nullptr)`. Without this test a build without
`ENABLE_GC_STATS` would record the reporter as its own previous action in stage 2, and step 1
below would re-deliver the signal to the reporter forever. Stage 1's `gPrev` is what `eco-run`
inherited (normally `SIG_DFL`); stage 2's is 02's statistics handler when the build has
`ENABLE_GC_STATS`. Both stages run on the main thread before the guest starts; no handler reads
`gPrev` concurrently except after a crash in that short window, which is accepted.

**The handler**, in this order (it saves `errno` on entry and restores it before returning):

1. `sigaction(sig, &gPrev[sig], nullptr)`, then `raise(sig)`. The signal is blocked while the
   handler runs (no `SA_NODEFER`), so it stays pending and is delivered to the previous action
   as soon as the handler returns: the GC-statistics handler (prints, restores `SIG_DFL`,
   re-raises) or `SIG_DFL`. The process therefore ends by `sig` on Linux and macOS alike, for a
   hardware fault, `abort()` and `kill` (no `si_code` test, R13-6). This is done first, so
   nothing later can change the outcome.
2. `if (gReporting.exchange(true)) return;` A second crash on another thread only ends.
3. Read `pc`, `sp`, `fp` from the `ucontext_t`: Linux x86-64 `gregs[REG_RIP]`, `gregs[REG_RSP]`,
   `gregs[REG_RBP]`; Linux arm64 `uc_mcontext.pc`, `.sp`, `.regs[29]`; macOS arm64
   `uc_mcontext->__ss.__pc`, `__sp`, `__fp`; macOS x86-64 `__rip`, `__rsp`, `__rbp` (compiled,
   not shipped). Other targets: `pc` only.
4. First line, the first case that applies:
   - the stack containing `sp` is a compile thread's (`kind == Compile`): `eco-run: internal
     error: fatal signal <n> (<NAME>) on a JIT compile thread` followed by ` while lowering
     <function>` when its `lowering` pointer is set (the name copied with at most 200 bytes, up to
     its NUL), and by `; stack overflow` when the overflow test below holds. This covers an LLVM
     crash or assertion (`SIGABRT`, M33g) while a unit is lowered, before or after the guest
     started;
   - guest started: `eco-run: <program-name>: fatal signal <n> (<NAME>)` plus `, fault address
     0x<addr>` for SEGV, BUS, ILL, FPE;
   - stack overflow (SEGV or BUS, and `si_addr` within 1 MiB below to 64 KiB above `lo` of the
     stack that contains `sp`, or, for an unregistered thread, within 64 KiB of `sp`): `eco-run:
     <program-name>: stack overflow (fatal signal <n> (<NAME>)); the program stack is 64 MiB`
     (`; probably` before `stack overflow` for the unregistered case);
   - before the guest: `eco-run: internal error: fatal signal <n> (<NAME>) before the program
     started`.
5. `eco-run: backtrace (frame pointers; frames without one are not shown):`
6. Frame 0 is `pc`. If the stack containing `sp` is known: when frame 0 has no frame of its own
   (its code-map range has `kJitCodeNoFrame`, a stub or lazy entry, or `pc` is the first byte of
   its code-map range or of the runtime index entry that names it, so its prologue has not run),
   frame 1 is the word at `sp` (read only if `floor <= sp` and `sp + 8 <= hi`), looked up at
   `ret - 1`, and `fp` is left as it is (the stub did not touch it). Then walk frame records:
   `floor = max(sp, lo)`; read the record at `fp` only if `fp % 16 == 0` (8 on x86-64),
   `floor <= fp` and `fp + 16 <= hi`; `ret = ((uintptr_t *)fp)[1]`, `next = ((uintptr_t *)fp)[0]`;
   frame `i` is `ret`, looked up at `ret - 1`; stop at 128 frames, `ret == 0`, `next <= fp` or a
   failed check.
   Every word read lies in `[sp, hi)`, which is mapped (the live part of the stack), so the walk
   cannot fault. Unknown stack: frame 0 only and `eco-run:   (no further frames: this thread's
   stack bounds are not known)`. Overflow during `__eco_init_globals` happens before `beforeMain`
   registered the program thread: frame 0 and the "probably" wording only (documented).
7. Frame lines: `eco-run:   #<i> 0x<16 hex> <name>+0x<off> [jit]` from `findJitCode` (`[jit
   stub]` for a `kJitCodeNoFrame` range); else
   `<name>+0x<off> [eco-run, nearest export]` from the runtime index when the nearest preceding
   entry is at most 64 KiB away (the index holds only 04's exported C entry points, so a C++
   internal frame is named after the export before it, R13-13); else `?? `.
8. Return. (Stage-1 handlers run the same code; only the wording of step 4 differs.)

**Async-signal-safety** (checked for every call in steps 1-8): `sigaction`, `raise`, `write` are
on POSIX's async-signal-safe list; `errno` is saved and restored; everything else is loads of
never-freed memory (the `ucontext_t` and `siginfo_t` the kernel passed, `gPrev`, `gStacks`,
`gProgramName`, the code map and the index, and the `lowering` names, which live for the whole
run in 08's program index) and lock-free atomics
(`static_assert(std::atomic<uintptr_t>::is_always_lock_free)`, same for `bool`, `int`, `size_t`,
the name pointer, the chunk pointer and the segment pointer). Formatting uses a local 512-byte buffer and a hex/decimal routine of its own; no
`snprintf`, `strsignal`, `strlen` of unknown memory beyond the names the maps own, `malloc`,
`pthread_self` or C++ exceptions. `findJitCode` and the index search are loops over published
arrays.

**Stubs and the resolver** (contract 3.2, 3.4). The walk needs no case for a stub between two
frames: the caller's `call n` pushes a return address into the caller, the stub only jumps, and
the callee's frame record links straight to the caller's, so a stub never appears as a return
address. A stub or lazy entry shows up only as frame 0 (a fault in it, or a signal that arrives
while the mutator executes the jump); step 6's `kJitCodeNoFrame` rule then takes the caller from
`sp`. The resolver trampoline (the code a lazy entry jumps to, which saves the argument registers
and calls `eco_jit_resolve`) is a frame like any other, given two facts about 08's code that
Step 0 checks in 08's source and records:

- (R1) at the trampoline's first instruction the word at `sp` is the return address of the call
  that entered the stub (the lazy entry passes the function index in a register, not on the
  stack);
- (R2) the trampoline's first instructions build a standard frame record (x86-64 `push %rbp;
  mov %rsp, %rbp`; arm64 `stp x29, x30, [sp, #-16]!; mov x29, sp`) before it saves anything else,
  and its CFI (08) describes that layout, so gdb and libunwind step through it too.

With both, the trampoline's record links to the JIT caller, and the walk passes the resolver as it
passes any function; a crash at its first instruction is step 6's first-byte rule. If either
fails, Step 7 item 6 makes the trampoline so (a step of this plan, M29). Frames inside
`eco_jit_resolve` and the C++ it calls have records only in a build with
`-DECO_FRAME_POINTERS=ON` (C4); elsewhere the walk may stop there, as in any runtime C++ frame
(Risks). The mutator is in the resolver only while a unit is lowered (M33d) and no collection
runs then (M33e), so the resolver frame never meets 14's GC walk (HEAP_101); the crash walk reads
it only after a crash.

**The runtime index**, built in stage 1 (not in the handler): every entry of
`eco::jit::kArchiveSymbols` and `kLibcSymbols` (04) whose address is non-null, as `(address,
name)`, sorted by address into a `new[]` array published by an atomic pointer.

**Parity.** The report is a declared difference from a native executable (index 3.7 amendment,
index 3.7): on by default, because a native crash leaves a core file that a debugger can
symbolise and a JIT one does not; 06's parity runs get `ECO_RUN_CRASH_REPORT=0` from Step 9, and one
dedicated test runs with it on (`crash-null`). `eco_crash` (Elm runtime errors) is unchanged.

### D7. Frame pointers and profiling guidance

No code change. The user page explains: `perf record --call-graph fp` follows every function that
can allocate (they have frame records, C4); a sample in a leaf loses its caller; `ECO_FP_LEAF=0`
gives exact chains (it changes code: a separate cache entry under 11); under JITLink, jitdump's
unwind records allow `--call-graph dwarf`; frames inside the runtime need a dev build with
`-DECO_FRAME_POINTERS=ON`; perf needs `kernel.perf_event_paranoid` at most 2 or `sudo`.

### D8. The lowering report

03 prints the report **at exit** (contract section 4, row 03), with M12's title and names and the
lazy totals 01 defines; the CSV as today. This plan adds **no phase and no total**: the code-map
listener runs inside each object's link, so its time is part of whatever 01 and 08 call the link
phase of a unit. Its one change is to the percentage base (C6, R13-4): `LoweringStats::print`
leaves **summary rows** out of the base and prints `-` in their percentage column; the CSV is
unchanged and 01 reads it by name. Sub-phases (two leading spaces) stay in the base, as today.

What this plan needs from 01's names (01 owns them; contract section 4, row 01, lists the
quantities, and these are the ones the report and the user page must carry):

| quantity (contract) | needed here for | how the row must look for Step 2's rule |
|---|---|---|
| time from process start to the guest's `main` | user page section 13; Step 6 | a summary row whose name starts with `eco-run: ` (today's text: `eco-run: process start to guest main`) |
| time from process start to exit | user page | a summary row starting `eco-run: ` |
| lazy pauses: count, total, maximum (the mutator waiting in the resolver) | user page; Step 6 | the total overlaps the lowering phases in time, so it is a summary row starting `eco-run: `, with the count in its `calls` column; the maximum is not an entry (an entry holds a total and a count, `LoweringStats.h:138-141`), so 03 prints it on its own line or 01 adds a field |
| units and functions lowered, and their share of the plan's totals | user page | counts, not times: if they are rows, they start `eco-run: ` (time 0, count in `calls`); if 03 prints them as a line, nothing changes here |
| per-phase times of unit lowering (translation, backend, code generation, link) | user page | ordinary phases, summed over all units; they stay in the base |

If 01 names a summary or total row without the `eco-run: ` prefix, Step 2's `isSummaryPhase`
lists those names instead of testing the prefix (the change is one function). The report is
printed after the guest's `main` returns or the guest exits, when no compile thread records
(C6); in `--eager` mode it carries the same rows, with every unit lowered before `main`.

### D9. One version string

`ECO_VERSION_USER_FACING` (version, or the override, plus `-dev-<hash>[-dirty]` in a git checkout)
is computed in `compiler/CMakeLists.txt:81-115`. 03 computes `<version>-dev` separately in
`EcoRun.cmake`. Move the computation to `cmake/EcoVersion.cmake`, included at the top level before
any `add_subdirectory`, and use it in both. `eco-run --version` then prints `eco-run <same string
as eco --version>` and `LLVM <version>` (03's format). Step 1 and Step 8's `version-matches-eco`
compare the two in the dev tree, the Docker smoke in the installed bundle (Step 11).

### D10. Release engineering

**Where.** `bin/eco-run` beside `bin/eco` (index 3.4, 05's sibling lookup):

| bundle | rule | path |
|---|---|---|
| Linux musl tar, zip | `install(PROGRAMS $<TARGET_FILE:eco-run> DESTINATION bin COMPONENT Bundle)` | `<prefix>/bin/eco-run` |
| Linux deb | same component | `/usr/local/bin/eco-run` |
| macOS arm64 tgz | `... COMPONENT BundleDarwin` | `<prefix>/bin/eco-run` |
| Windows zip | `... COMPONENT BundleWindows` (M31 U2; Step 11 item 2) | `<root>\bin\eco-run.exe` (needs a Windows host or CI run: unverified) |

`install(PROGRAMS ...)` and not `install(TARGETS ...)`: CMake attaches CPack's strip to
`install(TARGETS)` only, and that strip would remove the two symbols (C8). So `CPACK_STRIP_FILES`
stays as it is, and R13-16's suggested list would not have worked (a list counts as TRUE).

**Malloc and libc (M17).** `eco-run` links what `eco` links in each flavour; 03 already does it
with `eco_link_musl_memfuncs_and_allocator(eco-run)` (jemalloc with `--why-extract` and
`CheckNoMuslMalloc`, or mimalloc, plus memfuncs). This plan adds nothing to the link. It checks
the result in Docker: `eco` and `eco-run` contain the `<jemalloc>` string the same way (both or
neither). This is a deliberate difference from a native user executable (mimalloc there), listed
on the user page; M17 awaits the user's confirmation (index open decision 2).

**Thread stacks.** Like every static musl binary, `eco-run` has 8 MiB default thread stacks; a
native musl executable's extra threads have 128 KiB (C7). Listed as a difference.

**Assertions in eco-run's own code.** `EcoRunDriver` (and `JitTooling.cpp`,
`JitDebugRegistration.cpp` in it) is compiled in `runtime/src/codegen/`'s directory scope, where
`HandleLLVMOptions` adds `-UNDEBUG` under an asserting LLVM, exactly as `eco`'s lowering code
(`EcoNativeDriverStatic`) is; it includes LLVM headers, so it keeps LLVM's setting (after the
rebuild of M31 U4: the preset's, `-DNDEBUG` in the release presets). The crash
reporter is in `EcoRunCrashReport` with `eco_runtime_asserts` (D6). Stated, R13-20.

**Strip.** In Release (`release`, `mac-release` presets), a `POST_BUILD` command on `eco-run`:

- Linux: `${CMAKE_STRIP} --strip-all --keep-symbol=__jit_debug_register_code
  --keep-symbol=__jit_debug_descriptor $<TARGET_FILE:eco-run>` (spike 7; GNU strip and
  llvm-strip both accept it);
- macOS: `${CMAKE_STRIP} -S -x $<TARGET_FILE:eco-run>`.

03's Docker line `strip -s build-static/runtime/src/codegen/eco-run` is deleted (Step 11): it would
remove the kept symbols (R13-17).

**Size.** 03 step 6 records the build-tree size. `test/scripts/report-bundle-sizes.sh <root>
<max-eco-run-bytes> <max-archive-bytes> [archive]` prints `bin/eco`, `bin/eco-run`,
`lib/eco-runtime/` and the archive, and fails above a limit (0 = report only). Limits: 1.10 x the
first green Docker build's sizes, rounded up to the next MiB, set in a commit of their own.

**macOS signing.** Nothing is needed while ad-hoc signed without hardened runtime (C10). With
hardened runtime (notarisation, later), `eco-run` needs `com.apple.security.cs.allow-jit` if
LLVM's memory mapper uses `MAP_JIT`, or `com.apple.security.cs.allow-unsigned-executable-memory`
if it maps writable and then `mprotect`s executable (08's slab mapper does the latter,
08, Design 3 "The code slab (M19)", so the second is the likely one): **UNVERIFIED**, recorded in the checklist and the
release notes.

**CI** (host steps, Step 11 and 12):

| place | change |
|---|---|
| `linux-aot.yml` `test` | none: `full` runs `run-eco-run-tests` with this plan's cases |
| `static-build.Dockerfile` | 03's block: no `strip -s`; kept-symbol, `NEEDED`, allocator and version checks; `eco run` smoke from the extracted tarball and in `glibc-smoke`; sizes; 14's build tools present |
| `linux-aot.yml` `bundle` | `eco-static` stage also ships `/eco-run`; the verify step checks it |
| `mac-aot.yml` | builds `eco eco-run`; Mach-O, ad-hoc, floor and `otool` checks on `eco-run`; `eco run` smoke in the bundle smoke and on the clean Mac; `run-eco-run-tests` after the JIT suite |
| `win-aot.yml` `bundle` | builds `eco eco-run`; PE check of `eco-run.exe`; the zip has `bin\eco-run.exe`; `eco-run.exe --version` and `eco run` Hello from the extracted zip (Step 10; M31 U2; needs a Windows CI run: unverified) |
| `llvm-build.yml`, `docker/llvm-*.Dockerfile` | none here: 01's step 0 (M31 U4) rebuilds the Linux images without assertions; the release image `static-build.Dockerfile` builds `FROM` the Alpine one, so it uses that LLVM with no edit; Step 11 item 9 checks it |
| `release.yml`, `publish-nightly.yml` | "Build release notes" gains the known-limits lines (Step 14) |

### D11. Windows (M25, M31 U2)

`eco run` is enabled on Windows (M31 U2, reversing M25): 05's CMake option `ECO_RUN_WINDOWS`
defaults to ON, `eco run` builds the program and starts `eco-run.exe` through 05's
spawn-wait-exit launcher, and `eco-run.exe` ships in the Windows zip (D10, Step 10). A build
configured with `ECO_RUN_WINDOWS=OFF` prints `eco run is not supported on Windows yet` and exits 1
before building. There is no environment bypass. Per the standing rule (`windows-low-priority`)
none of it is verified in this series. The gap list (fixing the first item is not in the series
unless the user adds it):

1. **KNOWN DEFECT: no unwind registration for JIT code** (`EcoJIT.cpp:44-53`). The Windows JIT
   registers no unwind data for loaded code, so a GC stack walk sees only the innermost JIT frame
   (`StackUnwind.cpp:58-66`) and can miss roots in deeper frames; a program run with `eco run` on
   Windows can therefore corrupt its heap under collection until that is fixed (review 14, M31
   U2). The Windows JIT test suite passes regardless (C11), which is luck or a missing check, not
   evidence of soundness. Fix: `RtlAddFunctionTable` per object from its `.pdata`, or JITLink's
   COFF platform (needs the ORC runtime, not shipped).
2. The stale comment `cmake/LLVMLibunwind.cmake:35`, `:43` (fixed in Step 13).
3. `eco-run.exe` is built by 03 and shipped (Step 10), but neither is verified (no Windows host
   here); the Windows whole-archive weak-hook problem (`EcoRunner.cpp:40-54`).
4. No crash reporter (would use `AddVectoredExceptionHandler`), no perf map, no debugger support.
5. TLS from JIT code (10) has no COFF design; 09 refuses JITLink on Windows.
6. 05's spawn-and-wait path is unverified; Step 10's CI smoke is its first run.
7. 14's frame-record walk is Linux-verified only; Windows keeps the legacy walk (M27).

### D12. Documentation and help

**`docs/eco-run.md`** (new), the user page. Outline, each section a few short paragraphs; the
text is written from the owning plans' fixed texts named in brackets:

1. *What it is.* `eco run src/Main.elm [flags] [-- program arguments]` builds as `eco make` does,
   writes the program's MLIR to a per-run file, and replaces itself with `eco-run`, which reads and
   optimises the whole module up front, then lowers each function to machine code, links it in
   memory and runs it in the same process, lazily: a function is lowered the first time it is
   called (section 4a); no executable is written (index 3.1, contract 3.1-3.2).
2. *Flags* (05, Design "Arguments and flags"): `--optimize`, `--debug`, `--builddir=<name>`,
   `--local-package=<pkg=path>`, `--config=<file>`, `--stats`, `--no-cache`, the setting flags as
   05 lists them after its lazy amendment (contract section 4, row 05: `eco run` no longer passes
   `--split` or `--parallel-opt` to `eco-run`); refused: `--output`, `--report`,
   `--docs`, `--sourcemaps` and the other `make`-only flags. Output while compiling: none on
   stdout; compile errors on stderr; one stderr line when packages are downloaded (M10).
3. *Program arguments and `--`.* Everything after the first `--` goes to the program unchanged,
   later `--` and `-x` arguments included; `eco run Main.elm -- --help` gives `--help` to the
   program, not to `eco` (05's `wantsHelp`). The program sees `[argv0, args...]`.
4. *Dev and optimized mode* (D2, 05): without `--optimize`, dev mode (`-O0`, the `dev` folder
   under `eco-stuff/<version>/`); with it, optimized mode; `--debug` as for `make`. Every function
   is lowered at that level, lazily or not (contract M32 U8 answer 3).
4a. *Lazy lowering and `--eager`* (contract 3.1-3.3, 3.8, M33c; 08's and 03's texts). Before the
   program's `main` runs, `eco-run` parses and optimises the whole module and lowers only what
   `main` needs first (the global initialisers and `main` with the functions certain to run with
   it). Every other function is lowered the first time it is called, together with the functions
   certain to run with it (a **unit**); the program waits for that unit, a **pause** visible in
   the lowering report (section 13), and later calls cost one extra jump. A short run therefore
   lowers only the part of the program it uses. `--eager` (or `ECO_JIT_EAGER=1`) lowers every
   unit before `main`, as a comparison and for timing-sensitive runs; the program behaves the
   same. `--jit-threads=<n>` sets the threads that lower units (0, the default: as many as the
   machine has, at most 08's cap). `ECO_JIT_UNIT_MAX_OPS=<n>` caps the size of a unit (a tuning
   and testing knob; it changes the machine code, so cached objects are keyed by it).
   **Where lazy mode is on (M33c):** Linux x86-64 (glibc and the static musl bundle), by default.
   On macOS arm64 `eco-run` runs eager until the lazy resolver's Mac check passes (08), and on
   Windows it always runs eager in this release; `eco-run --verbose` then prints `eco-run: lazy:
   off (platform)`.
5. *Exit status* (index 3.3): the program's own status (`exit`, or the exit code it set); death by
   the same signal as the native executable after a crash (with the report, section 9); **125**
   when `eco-run` fails before the program starts (bad arguments, unreadable or invalid MLIR, a
   lowering or link failure, a symbol missing from the table, invalid heap configuration, the code
   slab exhausted), always with a line starting `eco-run: `, and also when lowering or linking a
   unit fails **after** the program started (M33g): the line then names the function, and the
   program's own output up to that call has already been written; a program that itself exits
   125 is indistinguishable by status alone (tools can tell with `--ready-file`, 06); a cached
   object that fails to load is deleted and lowered afresh, not an error (M33g, 11); an internal
   LLVM assertion ends `eco-run` by `SIGABRT` (section 9);
   **1** from `eco` for compile errors, no `main`, a refused `Debug`, a bad setting, or `eco-run`
   not found (`CANNOT RUN`, which names the kept MLIR file).
6. *Differences from the native executable* (index 3.7's table): start-up time and peak speed;
   `System.applicationPath` is the path of the `eco-run` binary, so a program cannot re-execute
   itself (M6); `argv[0]` is the `.elm` path as typed under `eco run`, and under `eco-run` alone
   `--program-name`, by default the MLIR file's stem (M6); short pauses the first time a part of
   the program runs (lazy lowering, section 4a), where a native executable has none; the crash
   report on stderr (M24); malloc
   is `eco`'s for the flavour (glibc malloc on glibc builds, jemalloc in the static musl bundle),
   not the native executable's (mimalloc in the musl bundle) (M17); 8 MiB default stacks for
   extra threads in the musl bundle (C7); `ECO_*` runtime variables also configure the compile,
   which runs first in `eco` (a value the runtime rejects stops `eco`, 05, Design "Modes and settings", "Environment"); programs
   that need a port host (`.so`, `.node`, `examples/cpp-ports`) do not run (M8).
7. *Finding `eco-run`* (index 3.4): `ECO_RUN` if set and non-empty (no fall-through), else
   `eco-run` beside `eco`, else the build tree's path when `eco` itself is in that build tree.
   `eco-run` must stay beside `eco` when the bundle is moved.
8. *The object cache* (11's texts): where (`eco-stuff/<version>[/<builddir>][/dev]/
   jit-cache`, passed by `eco run` as `--cache-dir`), what is cached (one entry per unit, plus the
   stub object and the data unit, so an edit re-lowers only the units it touched), what a hit
   saves, the 1 GiB cap per
   directory (`ECO_RUN_CACHE_MAX_SIZE`), `eco run --no-cache` (also no front-end caches) and
   `ECO_RUN_CACHE=0` (object cache only), `ECO_RUN_CACHE_REPORT=<file>`, the `--verbose` lines,
   how to clear it (delete the `jit-cache` folder or `eco-stuff`), and that `eco-run` alone has no
   default cache (`--cache-dir`, `--no-cache`).
9. *Crash reports* (D6, M24): an example; on by default, `ECO_RUN_CRASH_REPORT=0` off; what
   `[jit]`, `[jit stub]`, `[eco-run, nearest export]` and `??` mean; the names: a function `f`'s
   code is `__eco_body.f`, and `f` itself is its stub (one jump), the same names perf, jitdump and
   gdb show; frames without a frame pointer are not shown, `ECO_FP_LEAF=0` gives every function
   one (and a separate cache entry); the process still ends by its signal, so core dumps and
   shells see the same as for a native executable; `internal error ... before the program
   started` for a crash of `eco-run` itself, and `internal error ... on a JIT compile thread while
   lowering <function>` for a crash or assertion inside the code generator, at any time.
10. *The code slab* (08, M19): all JIT code and data of a run live in one reserved address range,
    1.5 GiB by default (address space, not memory; committed as used), at most 2 GiB, set with
    `ECO_RUN_CODE_SLAB_MB`; a program that does not fit fails with 125 and a message naming the
    variable; a `ulimit -v` below the slab size makes `eco-run` fail at start with `cannot reserve
    the JIT code slab`; `eco-run --verbose` prints the use.
11. *Environment variables, by prefix* (M23; index 3.5): `ECO_RUN` (which binary); `ECO_RUN_*`,
    settings of `eco-run` that never change code (`ECO_RUN_CACHE`, `ECO_RUN_CACHE_MAX_SIZE`,
    `ECO_RUN_CACHE_REPORT`, `ECO_RUN_CODE_SLAB_MB`, `ECO_RUN_REPORT_LOWERING`,
    `ECO_RUN_PERF_MAP`, `ECO_RUN_JITDUMP`, `ECO_RUN_DEBUGGER`, `ECO_RUN_CRASH_REPORT`); `ECO_JIT_*`,
    settings that change the objects or how they link and so are part of the cache key
    (`ECO_JIT_UNIT_MAX_OPS`, and only where they exist in the build: `ECO_JIT_FUNCTION_SECTIONS`
    and `ECO_JIT_MAX_SYMBOLS_PER_OBJECT` (08), `ECO_JIT_LINKER` (09 GO), `ECO_JIT_TLS` (10 GO)),
    with one exception: `ECO_JIT_EAGER=1` (same as `--eager`) changes when units are lowered, not
    what they are, so it is not part of the key (contract 3.8); the heap and GC prefixes
    `ECO_GC_*`, `ECO_HEAP_*`, `ECO_NURSERY_*`, `ECO_TENURE_*` (as for a native executable, plus
    the diagnostic `ECO_GC_WALK_CHECK`, 14); `ECO_LOWERING_STATS_CSV`, `ECO_FP_LEAF`;
    `JITDUMPDIR` (jitdump only).
12. *Profiling and debugging* (D3, D4, D5, D7): the commands as run in Steps 4-5 and "Tests";
    `perf record --call-graph fp`; cleaning `/tmp/perf-*.map` and `~/.debug/jit`; perf ownership
    (`perf report -f` or the same user); gdb names only in JITLink builds on Linux (the feature
    table), automatic under a debugger, `ECO_RUN_DEBUGGER=1` before `gdb -p`.
13. *The lowering report*: `--report-lowering`, `ECO_RUN_REPORT_LOWERING=1`, printed when the
    program ends (units are lowered during the run); the CSV; M12's and 01's names: time to
    `main`, time to exit, units and functions lowered and their share of the program, lazy pauses
    (count, total, longest), the per-phase times summed over all units (D8); summary rows without
    a percentage. With `--eager` every unit is lowered before `main` and the pause rows are 0.
14. *Platform support* (index 3.7, M31 U2; one table, correct in both worlds), followed by the
    Windows warning box below:

    | | Linux x86-64 (static musl bundle, deb, glibc dev build) | macOS arm64 | Windows |
    |---|---|---|---|
    | `eco run` | yes | yes (verified by the Mac CI of Step 12) | yes, unverified, **with the known defect below**; a build with `ECO_RUN_WINDOWS=OFF` prints `eco run is not supported on Windows yet`, exit 1 |
    | lazy lowering (M33c) | yes, the default | no: eager until 08's Mac check passes | no: always eager |
    | object cache | yes | yes | no |
    | crash report | yes | yes | no |
    | perf map | yes | file only (no perf) | no |
    | jitdump, gdb names | only in builds whose `eco-run --verbose` says `JIT linker: jitlink` | no | no |
    | `eco-run` in the bundle | `bin/eco-run` | `bin/eco-run` | `bin\eco-run.exe` |

    The warning, verbatim, as a block quote headed **Warning (Windows)**: "On Windows, JIT code
    registers no unwind data, so the garbage collector's stack walk sees only the innermost JIT
    frame and can miss roots in deeper frames. A program run with `eco run` on Windows can
    therefore corrupt its heap during a garbage collection. Until this is fixed, use `eco make`
    and run the executable for anything that matters on Windows." Section 1 ends with one sentence
    pointing to it.

15. *Limits*: Windows (D11's first gap, the known defect, in one sentence, with a link to the
    warning of section 14); the macOS notarisation note (D10).
16. *`eco-run` as a tool*: `eco-run [options] <program.mlir> [-- guest-arg ...]`, the options of
    contract 3.8 as 03 implements them (`-O0`..`-O3`, `--jit-threads=<n>`, `--eager`,
    `--program-name`, `--cache-dir`, `--no-cache`, `--delete-input`, `--ready-file`,
    `--report-lowering`, `--verbose`, `--version`, `--help`; `--jit-threads` replaces the removed
    `--split=<n>` and `--parallel-opt=<n>`, contract 3.8) and index 3.2's rules (values only as `--name=value`, last occurrence wins, `-`
    refused, nothing of its own on stdout or stderr without `--verbose` or a report).

**Help.** `eco-run --help` (03's `usageText()`, already extended by 11 with the cache lines)
gains an `Environment:` block, one line each for `ECO_RUN_PERF_MAP`, `ECO_RUN_JITDUMP`,
`ECO_RUN_DEBUGGER`, `ECO_RUN_CRASH_REPORT`, `ECO_RUN_CODE_SLAB_MB`, `ECO_JIT_UNIT_MAX_OPS`,
`ECO_JIT_EAGER` (unless 03's `usageText()` already lists the two, next to `--eager`) and, in the
GO world, `ECO_JIT_LINKER` (09 leaves that line to this plan, 09, "Provided to later sub-plans", the note below its table), then `See
docs/eco-run.md.`. `eco run --help` (05) is checked against the page in Step 13.

**Other documents** (Step 13): `docs/options.md`, `docs/getting-started.md`, `Readme.md`,
`design_docs/distribution.md`, `guides/perf-profiling.md`, the example headers, `THEORY.md`,
`design_docs/theory/backend/backend.md`, `native-drivers.md`, `cmake/LLVMLibunwind.cmake`.

### D13. Release checklist

`eco run` is announced when every item holds. The list lives here; Step 14 records its state.

1. Every sub-plan's front matter is `done`, or `partial`/`abandoned` with its reason recorded
   (09 NO-GO, 10 NO-GO, 12 measurement and design only are acceptable outcomes).
2. Gate A (`cmake --build build --target full`) green on the user's go, including
   `run-eco-run-tests` and 06's quick leg.
3. 06's whole-corpus `run-jit-run-e2e` green on Linux glibc; and with `ECO_RUN=<musl
   bundle>/bin/eco-run` (06, Design 12).
4. `ECO_HEAP_VALIDATE` once at the end of the series, green.
5. `linux-aot.yml`, `mac-aot.yml`, `win-aot.yml` green on the release commit; the Docker log has
   `OK: eco run from the installed bundle` and `OK: eco run on a glibc host`; the `win-aot.yml`
   log has `OK: eco run from the Windows bundle` (Step 10).
6. `bin/eco-run` in the tar, zip, deb and macOS tgz; `bin\eco-run.exe` in the Windows zip.
7. `readelf -d bin/eco-run` has no `NEEDED` (musl); `otool -L bin/eco-run` lists only
   `/usr/lib/` and `/System/Library/` (macOS).
8. `bin/eco-run --version | head -1` equals `eco-run $(bin/eco --version)`.
9. `nm bin/eco-run` (Linux release) lists exactly `__jit_debug_descriptor` and
   `__jit_debug_register_code`.
10. Sizes reported and under the limits.
11. `eco run` on Windows runs Hello from the extracted zip (Step 10's CI smoke; by hand otherwise,
    `windows-low-priority`); the user page carries the Windows warning (D12 item 14).
12. Every variable and flag on `docs/eco-run.md` exists in the code (Step 13's check).
13. 01's start-up and steady-state numbers for Hello, the mid-size program and the compiler, cold
    and warm, lazy and `--eager`, with the lazy totals (time to `main`, time to exit, units
    lowered, pauses), each with `llvm-config --assertion-mode` and `nproc`, are in the release
    notes.
    The release image's LLVM prints `OFF` (M31 U4; Step 11 item 9).
14. The release notes' known limits: Windows, with the known GC-walk defect first (D11 item 1);
    macOS notarisation (D10); jitdump/gdb only with JITLink; M17's malloc difference; lazy
    lowering only on Linux x86-64 (eager on macOS until 08's Mac check, and on Windows; M33c).
15. Lazy mode as M33c says: `eco-run --verbose` on Linux x86-64 (glibc dev build and the musl
    bundle) prints no `lazy: off` line, and on macOS (until 08's Mac step) prints
    `eco-run: lazy: off (platform)` (Step 8's `lazy-platform-line`, Step 12's Mac run).

## Implementation steps

Each step leaves the tree building and the tests green. Every test command runs once, output
tee'd to a file under `/tmp/`, and never two test binaries of one build tree at once. "Build"
means `cmake --build build --target <targets> 2>&1 | tee /tmp/eco-run-13-s<N>-build.txt`. New
source files need `cmake --preset build` first (sources are globbed at configure time). Every
measurement records `llvm-config --assertion-mode` and `nproc`. Every `eco make`/`eco run` of
a test or measurement uses `--optimize` (plus `--debug` when the program uses `Debug.*`; the
examples used here do not). `full`, `bootstrap` and the bundle parity run (Gate B2) run only on
the user's explicit go; the steps say where.

### Step 0. Record the starting state and decide the world

```sh
cd /work && { date -I; /opt/llvm-mlir/bin/llvm-config --assertion-mode; nproc
  sed -n '1,6p' plans/eco-run-jit-09-jitlink.md plans/eco-run-jit-10-tls-fast-paths.md
  ls runtime/src/jit/EcoJITTypes.h runtime/src/jit/EcoJITLink.h 2>&1
  grep -c 'class JitObjectListener' runtime/src/jit/EcoJITTypes.h
  grep -c 'objectListeners' runtime/src/jit/EcoJIT.h
  grep -c 'RTDyldEventsListener' runtime/src/jit/EcoJIT.cpp
  grep -n 'option(ECO_RUN_WINDOWS' CMakeLists.txt
  grep -c 'kRunUnsupportedOnWindows' runtime/src/platform/EcoRunLaunch.hpp
  grep -c 'ECO_RUN_CRASH_REPORT=0' test/aot_e2e_main.cpp test/scripts/check-eco-run-process.sh
} 2>&1 | tee /tmp/eco-run-13-step0.txt
```

Then the world, from the product itself (09's step 1 adds the `JIT linker:` line, GO only):

```sh
cd /work && ECO_JIT_LINKER=jitlink build/runtime/src/codegen/eco-run --verbose \
  test/eco-run/mlir/exit_code.mlir 2>&1 | tee -a /tmp/eco-run-13-step0.txt | grep -c 'JIT linker: jitlink'
grep -n 'Step 0 record' -A3 plans/eco-run-jit-09-jitlink.md | grep -m1 -E 'GO|NO-GO|not evaluated'
```

| the count | 09's step 0 record | world | Step 5 | Step 6 |
|---|---|---|---|---|
| 1 | GO (front matter `done`, or `partial` with only Mac or later steps open) | **GO** (JITLink) | in full | runs |
| 0 | NO-GO, or `not evaluated` (front matter `partial`, `remaining` naming step 0) | **RuntimeDyld only** (the product has no JITLink code) | the warning only | skipped |
| anything else, or the two disagree | - | stop: report to the user (09 is not landed as its record says) | - | - |

Also record whether POSIX still has RuntimeDyld on GO (09's step 7 not yet done):
`ECO_JIT_LINKER=rtdyld build/runtime/src/codegen/eco-run --verbose test/eco-run/mlir/exit_code.mlir`
exits 37 and prints `JIT linker: rtdyld` while it does; after 09's step 7 it fails with `was
removed on this platform`. Steps 5 and 8 use this to choose their RuntimeDyld checks.

The listener lines must each be at least 1 (09's step 0.7 landed them on either outcome); if
not, stop and report that 09's step 0.7 is incomplete (13 does not carry that code). The two
Windows lines must be at least 1 (05's work); otherwise stop and report that 05 is incomplete.
The last line records the crash-report count before Step 9 (0 expected: 06 leaves it to Step 9). Record the world in "Measurements".

Then the lazy engine's facts this plan builds on (08 landed before 03; contract 3.1-3.5), read
from 08's code and recorded under "Measurements" with `path:line`:

```sh
cd /work && R=build/runtime/src/codegen/eco-run
{ $R --verbose test/eco-run/mlir/exit_code.mlir 2>&1 | grep -E 'lazy|JIT code slab'
  ECO_JIT_EAGER=1 $R --verbose test/eco-run/mlir/exit_code.mlir 2>&1 | grep -E 'lazy|JIT code slab'
  grep -rn 'eco_jit_resolve' runtime/src/jit runtime/src/codegen --include=*.cpp --include=*.h \
    --include=*.S --include=*.s | head -20
  grep -c '"eco_jit_resolve"' build/runtime/src/codegen/*JitSymbol* 2>/dev/null
  grep -rn '__eco_slot\.' runtime/src/jit runtime/src/codegen | head -10
} 2>&1 | tee /tmp/eco-run-13-step0-lazy.txt
```

Record, each with the `path:line` of 08's code that shows it:

1. **The lazy line.** On Linux x86-64 the `--verbose` run shows lazy mode on (no
   `eco-run: lazy: off`), and `ECO_JIT_EAGER=1` runs and exits 37 too.
2. **The resolver trampoline** (D6, "Stubs and the resolver"): where it is (in the stub object,
   or in `eco-run`'s own text, for example a `.S` file), its symbol name(s), and whether (R1) the
   lazy entry passes the function index in a register, leaving the caller's return address at
   `sp`, and (R2) its first instructions build a standard frame record that its CFI describes.
   If the trampoline is in the stub object, its names go into Step 4's
   `kFramedStubObjectSymbols`. If R1 or R2 fails, Step 7 item 6 applies.
3. **Stub sizes.** Whether 08 gives the stub object's symbols a size (`.size` in generated
   assembly, or a size in written bytes); D2's zero-size rule covers either answer.
4. **The compile threads.** The function each compile thread runs, the place where it starts and
   ends lowering one unit, and where the root function's name (from the program index, alive for
   the whole run) is available there: Step 7 item 5's hook sites.
5. **`eco_jit_resolve` in 04's table** (the count is at least 1), so a frame inside it is named
   `eco_jit_resolve [eco-run, nearest export]`.

If item 1 fails (no lazy mode on Linux), stop and report that 08 or 03 is incomplete: this plan
documents and tests lazy mode but does not build it.

### Step 1. One version string

Files: `cmake/EcoVersion.cmake` (new), `CMakeLists.txt`, `compiler/CMakeLists.txt`,
`runtime/src/jit/EcoRun.cmake`.

1. `cmake/EcoVersion.cmake`: `include_guard(GLOBAL)`, then the body of
   `compiler/CMakeLists.txt:81-115` verbatim with `${COMPILER_DIR}` replaced by
   `${CMAKE_SOURCE_DIR}/compiler`. It sets `ECO_VERSION_BASE` and `ECO_VERSION_USER_FACING` and
   adds `version.txt` and `compiler/src-version/Compiler/Elm/Version_Build.elm` to
   `CMAKE_CONFIGURE_DEPENDS` (`set_property(DIRECTORY ${CMAKE_SOURCE_DIR} APPEND PROPERTY ...)`).
2. Top-level `CMakeLists.txt`: `include(cmake/EcoVersion.cmake)` before the first
   `add_subdirectory` (`:665`).
3. `compiler/CMakeLists.txt`: `:81-115` becomes `include(${CMAKE_SOURCE_DIR}/cmake/EcoVersion.cmake)`;
   `:117-122` (the `configure_file` of `Version_Build.elm`) unchanged.
4. `EcoRun.cmake`: delete 03's `file(READ ... version.txt ...)` block and the `set_property(...
   CMAKE_CONFIGURE_DEPENDS ...)` line; write `set(_eco_run_version "${ECO_VERSION_USER_FACING}")`.

Check: `cmake --preset build 2>&1 | tee /tmp/eco-run-13-s1-configure.txt`; then
`grep -c 'Eco version' /tmp/eco-run-13-s1-configure.txt` prints 1 (computed once, in
`EcoVersion.cmake`); build `eco-run`; `build/runtime/src/codegen/eco-run --version | head -1`
equals `eco-run ` followed by the `userFacing` string of
`build/compiler/version/Compiler/Elm/Version_Build.elm`, which the same configure wrote
(`awk '/^userFacing =/ { getline; gsub(/[ "]/, ""); print }' <file>`), and that string equals
the value printed on the `Eco version` line. Before this step the two differed (`-dev` against
`-dev-<hash>` in a git checkout, or `-dev` against the bare version without one).

### Step 2. The report's percentage base

Files: `runtime/src/codegen/LoweringStats.cpp`.

In the anonymous namespace (before `printSection`, `:134` today):

```cpp
// A summary or total row (plans/eco-run-jit-13-tooling-and-release.md, D8) contains or overlaps
// the other phases (time to main, time to exit, lazy pauses); counting it in the percentage base
// would shrink every percentage. If 01 names such rows without the prefix, list them here.
bool isSummaryPhase(llvm::StringRef name) { return name.starts_with("eco-run: "); }
```

In `print(os, title)` (03's), the phase sum (`:250-252` today) becomes
`for (const auto &kv : phases_) if (!isSummaryPhase(kv.getKey())) phaseSum += kv.getValue().total;`.
In `printSection`'s row loop, the percentage column of a summary row prints
`padString("      -", 8)` instead of `llvm::format("%7.1f%%", pct)` (8 characters either way).
Sub-phases (two leading spaces) stay in the base, as today. The CSV is unchanged. `eco-boot-native`
records no `eco-run: ` name, so its report does not change.

Check:

```sh
cd /work && build/runtime/src/codegen/eco-run --report-lowering test/eco-run/mlir/exit_code.mlir \
  > /tmp/eco-run-13-s2.out 2> /tmp/eco-run-13-s2.txt; echo "rc=$?"
grep -E '^  eco-run: process start to guest main ' /tmp/eco-run-13-s2.txt
ECO_LOWERING_STATS_CSV=/tmp/eco-run-13-s2.csv build/runtime/src/codegen/eco-run --report-lowering \
  test/eco-run/mlir/exit_code.mlir 2> /tmp/eco-run-13-s2b.txt
awk -F, '$1 == "phase" && $2 !~ /^eco-run: / { t += $3 }
         $1 == "phase" && $2 == "MLIR lowering pipeline" { m = $3 }
         END { printf "expected %.1f%%\n", 100 * m / t }' /tmp/eco-run-13-s2.csv
grep -E '^  MLIR lowering pipeline ' /tmp/eco-run-13-s2b.txt
build/runtime/src/codegen/eco-boot-native test/codegen/order_from_sign.mlir -o /tmp/eco-run-13-s2.exe \
  2>&1 | grep -c '=== eco-boot-native lowering stats ==='
```

Expected: `rc=37`; the summary row ends in `-` and a call count, and so does every other row of
`/tmp/eco-run-13-s2.txt` whose name starts with `eco-run: ` (`grep -E '^  eco-run: '
/tmp/eco-run-13-s2.txt` shows each, all ending in `-` and a count); the `MLIR lowering pipeline`
row (or 01's name for the up-front pipeline) has the percentage of the `expected` line within
0.1; the last line prints 1. Run the first command again with `--eager` (output
`/tmp/eco-run-13-s2e.txt`): the same rows, with `-` in the same places.

### Step 3. Verify 09's listener interface (both worlds; no code)

09's step 0.7 lands `EcoJITTypes.h` (`JitSymbol`, `JitObject`, `JitObjectListener`),
`EcoJITOptions::{objectTransform, objectListeners}` and the RuntimeDyld feed
(`RTDyldEventsListener` in `EcoJIT.cpp`) on either outcome; on GO its step 1 adds the JITLink
feed (`ObjectEventsPlugin`). This plan only uses them (M28 as resolved by 09: 09 lands first).

Check (Step 0's listener lines are already at least 1):

```sh
cd /work && build/test/test --filter JitObjectEvents 2>&1 | tee /tmp/eco-run-13-s3.txt
grep -cE '^(PASS|\[ *OK *\]).*JitObjectEvents' /tmp/eco-run-13-s3.txt
```

Expected: no failure, at least one `JitObjectEvents` case ran (09's `rtdyldEvents`, and on GO its
JITLink twin). Use the pass-line format `build/test/test` prints in this tree (the same file's
summary line gives the counts). If the filter matches nothing, stop and report: 09's step 0.7 is
incomplete.

### Step 4. `JitTooling`: options, code map, perf map

Files: `runtime/src/jit/JitCodeMap.{h,cpp}`, `runtime/src/jit/JitTooling.{h,cpp}` (new),
`runtime/src/jit/EcoRun.cmake`, `runtime/src/jit/EcoRunDriver.cpp`.

1. `JitCodeMap.h` (LLVM-free; the crash reporter includes only this):

   ```cpp
   #ifndef ECO_JIT_CODE_MAP_H
   #define ECO_JIT_CODE_MAP_H
   #include <cstddef>
   #include <cstdint>
   namespace eco::run {
   // JitCodeRange::flags: the range has no frame of its own (a stub or lazy entry of the lazy
   // engine's stub object): while pc is in it, the caller's return address is the word at sp.
   inline constexpr uint32_t kJitCodeNoFrame = 1;
   struct JitCodeRange {
       uint64_t start;
       uint64_t end;       // exclusive
       const char *name;   // NUL-terminated; lives until the process ends
       uint32_t flags;     // kJitCodeNoFrame or 0
   };
   // The loaded JIT code range that contains `pc`, or null. Async-signal-safe: no lock, no
   // allocation; reads only published memory that is never freed; segments published while it
   // runs are not seen by that call (plans/eco-run-jit-13-tooling-and-release.md D2).
   const JitCodeRange *findJitCode(uint64_t pc);
   // Publishes `count` ranges sorted by start (the array and the names must never be freed) for
   // the object `key`, while readers may be running. Returns false when the table is full. Not
   // async-signal-safe; one writer at a time (callers hold their own mutex).
   bool publishCodeSegment(uint64_t key, const JitCodeRange *ranges, size_t count);
   // Marks the segment of `key` dead before its memory is freed.
   void retireCodeSegment(uint64_t key);
   }
   #endif
   ```

2. `JitTooling.h`:

   ```cpp
   #ifndef ECO_JIT_TOOLING_H
   #define ECO_JIT_TOOLING_H
   #include "EcoJIT.h"          // EcoJITOptions, LinkPluginFactory (09), JitObjectListener
   #include "JitCodeMap.h"
   #include <memory>
   #include <vector>
   namespace eco::run {
   // The ECO_RUN_* tooling switches of plans/eco-run-jit-13-tooling-and-release.md D1.
   struct ToolingOptions {
       bool perfMap = false;      // ECO_RUN_PERF_MAP=1
       bool jitdump = false;      // ECO_RUN_JITDUMP=1
       bool debugger = false;     // ECO_RUN_DEBUGGER=1, or unset and traced at start (Linux)
       bool debuggerExplicit = false;   // ECO_RUN_DEBUGGER is exactly "1"
       bool crashReport = true;   // false when ECO_RUN_CRASH_REPORT=0
       static ToolingOptions fromEnvironment();
   };
   // The listener that keeps the code map (always; the crash reporter reads it) and, with
   // options.perfMap, writes /tmp/perf-<pid>.map.
   std::shared_ptr<eco::jit::JitObjectListener> makeCodeMapListener(const ToolingOptions &options);
   } // namespace eco::run
   #endif
   ```

3. `JitCodeMap.cpp`: the growing two-level table and `findJitCode` of D2 (`publishCodeSegment`
   computes `lo` from the first range and `hi` as the largest `end`, allocates the `Segment` with
   `new`, then publishes it as below; past the capacity it returns false; a call with
   `count == 0` publishes nothing and returns true; `retireCodeSegment` scans for the key and
   clears `live`):

     ```cpp
     namespace {
     struct Segment {
         uint64_t lo, hi, key;
         const JitCodeRange *ranges;
         size_t count;
         mutable std::atomic<bool> live{true};   // cleared by retireCodeSegment
     };
     using SegmentPtr = std::atomic<const Segment *>;
     constexpr size_t kChunkSize = 4096;              // segment pointers per chunk (32 KiB)
     constexpr size_t kMaxChunks = 1024;              // 4,194,304 segments in all
     std::atomic<SegmentPtr *> gChunks[kMaxChunks];   // a chunk is allocated once, never freed
     std::atomic<size_t> gSegmentCount{0};
     static_assert(std::atomic<SegmentPtr *>::is_always_lock_free);
     static_assert(SegmentPtr::is_always_lock_free);
     static_assert(std::atomic<size_t>::is_always_lock_free);
     static_assert(std::atomic<bool>::is_always_lock_free);
     } // namespace

     bool publishCodeSegment(uint64_t key, const JitCodeRange *ranges, size_t count) {
         if (count == 0) return true;
         const size_t n = gSegmentCount.load(std::memory_order_relaxed);   // writers only
         if (n >= kChunkSize * kMaxChunks) return false;
         SegmentPtr *chunk = gChunks[n / kChunkSize].load(std::memory_order_relaxed);
         if (!chunk) {                                    // value-initialised: all null
             chunk = new SegmentPtr[kChunkSize]();
             gChunks[n / kChunkSize].store(chunk, std::memory_order_release);
         }
         uint64_t hi = 0;
         for (size_t i = 0; i < count; ++i) hi = std::max(hi, ranges[i].end);
         auto *seg = new Segment{ranges[0].start, hi, key, ranges, count};
         chunk[n % kChunkSize].store(seg, std::memory_order_release);
         gSegmentCount.store(n + 1, std::memory_order_release);           // publish last
         return true;
     }

     const JitCodeRange *findJitCode(uint64_t pc) {
         for (size_t i = gSegmentCount.load(std::memory_order_acquire); i-- > 0;) {
             SegmentPtr *chunk = gChunks[i / kChunkSize].load(std::memory_order_acquire);
             if (!chunk) continue;
             const Segment *s = chunk[i % kChunkSize].load(std::memory_order_acquire);
             if (!s || pc < s->lo || pc >= s->hi || !s->live.load(std::memory_order_acquire))
                 continue;
             size_t a = 0, b = s->count;           // first range with start > pc
             while (a < b) {
                 size_t m = a + (b - a) / 2;
                 if (s->ranges[m].start <= pc) a = m + 1; else b = m;
             }
             if (a > 0 && pc < s->ranges[a - 1].end) return &s->ranges[a - 1];
         }
         return nullptr;
     }
     ```

     (`Segment` is an aggregate apart from the atomic member's default initialiser; if the
     compiler refuses the brace form, give it a constructor.)

   `JitTooling.cpp`:
   - `fromEnvironment`: `std::getenv` with exact `"1"`/`"0"` comparisons; the tracer test (Linux
     only) reads `/proc/self/status` with `::open`/`::read` into a 4 KiB buffer and parses the
     `TracerPid:` line (not `ifstream`/`fopen`: 11's check rule 4 counts those).
   - `class CodeMapListener final : public eco::jit::JitObjectListener`: `objectLoaded` (called
     on a compile thread, D2) takes the object's symbols with `code`, sorts them by `address`,
     gives each `end = address + size`, or, for `size == 0`, D2's rule (up to the next code
     symbol, at most 64 bytes; the last one 16); sets `flags = kJitCodeNoFrame` on every range of
     the stub object (the object defines a symbol starting `__eco_slot.`) except a name in
     `kFramedStubObjectSymbols` (a `constexpr` array in `JitTooling.cpp`, filled from Step 0
     item 2: the resolver trampoline's names if 08 put it in the stub object, else empty); copies
     names into `new char[]` and the ranges into a `new[]` array (never freed); then under `mu_`
     calls `publishCodeSegment`; on `false` it prints the D2 warning once. With a perf map, it
     then writes the lines (D3) under `perfMu_`. `objectRemoved(key)`: under `mu_`,
     `retireCodeSegment(key)` (never called by `eco-run`, whose units are never freed).
4. `EcoRun.cmake`: add `JitTooling.cpp` to `EcoRunDriver`'s sources, and the LLVM-free library
   that Step 7 extends:

   ```cmake
   # The JIT code map and (Step 7) the crash reporter: no LLVM headers; Release builds without
   # assertions, like the runtime eco-run hosts (plans/eco-run-jit-13-tooling-and-release.md D6).
   add_library(EcoRunCrashReport STATIC ${_eco_run_dir}/JitCodeMap.cpp)
   target_include_directories(EcoRunCrashReport PUBLIC ${_eco_run_dir}
                              PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
   target_compile_features(EcoRunCrashReport PRIVATE cxx_std_20)
   eco_runtime_asserts(EcoRunCrashReport)
   target_link_libraries(EcoRunDriver PUBLIC EcoRunCrashReport)
   ```
5. `EcoRunDriver.cpp`: `#include "JitTooling.h"`; a file-static `ToolingOptions gTooling;`; in
   `runTool`, right after the `Help`/`Version` returns, `gTooling =
   ToolingOptions::fromEnvironment();`. In the engine set-up, right after the statement that
   fills `engineOptions` from `Options` and before 08's engine is created (so before the stub
   object and the data unit link): `engineOptions.objectListeners.push_back(
   makeCodeMapListener(gTooling));`. Every object of the run then passes the listener: the stub
   object, the data unit, every unit lowered fresh and every unit loaded from 11's cache (its
   hits link through the same engine). The listener does not change objects or linking, so 11's
   key does not see it.

Check: build `eco-run`;

```sh
R=build/runtime/src/codegen/eco-run
ECO_RUN_PERF_MAP=1 $R test/eco-run/mlir/exit_code.mlir & pid=$!; wait $pid; echo "rc=$?"
grep -cE '^[0-9a-f]+ [0-9a-f]+ eco_main$' /tmp/perf-$pid.map
grep -cE '^[0-9a-f]+ [0-9a-f]+ __eco_body\.eco_main$' /tmp/perf-$pid.map; rm -f /tmp/perf-$pid.map
ECO_JIT_EAGER=1 ECO_RUN_PERF_MAP=1 $R test/eco-run/mlir/exit_code.mlir & pid=$!; wait $pid; echo "rc=$?"
grep -cE '^[0-9a-f]+ [0-9a-f]+ __eco_body\.eco_main$' /tmp/perf-$pid.map; rm -f /tmp/perf-$pid.map
$R test/eco-run/mlir/exit_code.mlir & pid=$!; wait $pid; ls /tmp/perf-$pid.map 2>&1
```

Expected: `rc=37`; `1` (the stub `eco_main`); `1` (its body); `rc=37`; `1`; `No such file or
directory`. Output into `/tmp/eco-run-13-s4.txt`. The lines of units lowered during the run are
checked by Step 8's `perf-map-lazy` (it needs `crash_null.mlir`).

### Step 5. jitdump and debugger plugins (GO), or the warning (RuntimeDyld only)

Files: `runtime/src/jit/JitDebugRegistration.{h,cpp}` (new, GO only), `JitTooling.{h,cpp}`,
`EcoRun.cmake`, `EcoRunDriver.cpp`.

**RuntimeDyld-only world** (Step 0): this step only adds to `EcoRunDriver.cpp` the file-static
`void printLinkerWarnings(const ToolingOptions &t)` (prints D1's warning line once for
`t.jitdump` and once for `t.debuggerExplicit`; on macOS the debugger line says `needs Linux and
the JITLink linker`) and, in the engine set-up right after the listener of Step 4,
`if (gTooling.jitdump || gTooling.debuggerExplicit) printLinkerWarnings(gTooling);`. No LLVM
debugging library is linked. Its check is the `rtdyld` block below.

**GO world:**

1. `JitDebugRegistration.h`:

   ```cpp
   #ifndef ECO_JIT_DEBUG_REGISTRATION_H
   #define ECO_JIT_DEBUG_REGISTRATION_H
   #include "llvm/ExecutionEngine/Orc/ObjectLinkingLayer.h"
   #include <map>
   #include <memory>
   #include <mutex>
   #include <vector>
   namespace eco::run {
   // Registers a heap copy of every ELF object JITLink links with the GDB JIT interface, its
   // allocated sections' sh_addr set to their load addresses, so gdb names JIT functions without
   // DWARF. The copies are never in the code slab (master ruling M24;
   // plans/eco-run-jit-13-tooling-and-release.md D5).
   class GdbJitRegistrationPlugin final : public llvm::orc::ObjectLinkingLayer::Plugin {
   public:
       void notifyMaterializing(llvm::orc::MaterializationResponsibility &mr,
                                llvm::jitlink::LinkGraph &g, llvm::jitlink::JITLinkContext &ctx,
                                llvm::MemoryBufferRef inputObject) override;
       void modifyPassConfig(llvm::orc::MaterializationResponsibility &mr,
                             llvm::jitlink::LinkGraph &g,
                             llvm::jitlink::PassConfiguration &config) override;
       llvm::Error notifyEmitted(llvm::orc::MaterializationResponsibility &mr) override;
       llvm::Error notifyFailed(llvm::orc::MaterializationResponsibility &mr) override;
       llvm::Error notifyRemovingResources(llvm::orc::JITDylib &jd,
                                           llvm::orc::ResourceKey key) override;
       void notifyTransferringResources(llvm::orc::JITDylib &jd, llvm::orc::ResourceKey dst,
                                        llvm::orc::ResourceKey src) override;
   private:
       struct Copy;
       std::mutex mu_;
       std::map<llvm::orc::MaterializationResponsibility *, std::unique_ptr<Copy>> pending_;
       std::map<llvm::orc::ResourceKey, std::vector<std::unique_ptr<Copy>>> registered_;
   };
   }
   #endif
   ```

2. `JitDebugRegistration.cpp`: `#include "llvm/ExecutionEngine/Orc/TargetProcess/JITLoaderGDB.h"`
   (the `jit_code_entry`, `jit_descriptor` types) and
   `extern "C" { extern jit_descriptor __jit_debug_descriptor; void __jit_debug_register_code(); }`.
   `struct Copy { std::unique_ptr<char[]> bytes; size_t size; jit_code_entry entry{}; };` and a
   file-static `std::mutex gDescriptorMu`. The bodies are spike 10's (`jitspike3.cpp`,
   `HeapGdbPlugin`) with: validation of `e_ident` (ELF magic, `ELFCLASS64`, `ELFDATA2LSB`) and
   `e_shoff + e_shnum * sizeof(Elf64_Shdr) <= size` and `sh_offset` of the name table in range
   (else the copy is dropped); `notifyEmitted` files the copy under the key from
   `mr.withResourceKeyDo`; `notifyRemovingResources` unregisters (unlink, `relevant_entry`,
   `action_flag = JIT_UNREGISTER_FN`, `__jit_debug_register_code()`), all under `gDescriptorMu`;
   `notifyTransferringResources` moves the vector from `src` to `dst`.
3. `JitTooling.h`: add
   `std::vector<eco::jit::LinkPluginFactory> toolingLinkPlugins(const ToolingOptions &options);`
   JITLink only; the caller asks `selectJITLinker` first.
4. `JitTooling.cpp`, `toolingLinkPlugins`: with `jitdump`, the D4 factory:

   ```cpp
   out.push_back([](llvm::orc::LLJIT &j, llvm::orc::ObjectLinkingLayer &)
                     -> llvm::Expected<std::shared_ptr<llvm::orc::LinkGraphLinkingLayer::Plugin>> {
       auto &es = j.getExecutionSession();
       llvm::orc::JITDylib *tools = es.getJITDylibByName("<eco tooling>");
       if (!tools) {
           tools = &es.createBareJITDylib("<eco tooling>");   // in no link order (CGEN_102)
           llvm::orc::SymbolMap m;
           auto add = [&](const char *n, void *p) {
               m[j.mangleAndIntern(n)] = {llvm::orc::ExecutorAddr::fromPtr(p),
                                          llvm::JITSymbolFlags::Exported |
                                              llvm::JITSymbolFlags::Callable};
           };
           add("llvm_orc_registerJITLoaderPerfStart",
               reinterpret_cast<void *>(&llvm_orc_registerJITLoaderPerfStart));
           add("llvm_orc_registerJITLoaderPerfEnd",
               reinterpret_cast<void *>(&llvm_orc_registerJITLoaderPerfEnd));
           add("llvm_orc_registerJITLoaderPerfImpl",
               reinterpret_cast<void *>(&llvm_orc_registerJITLoaderPerfImpl));
           if (auto err = tools->define(llvm::orc::absoluteSymbols(std::move(m))))
               return std::move(err);
       }
       auto p = llvm::orc::PerfSupportPlugin::Create(es.getExecutorProcessControl(), *tools,
                                                     /*EmitDebugInfo=*/false,
                                                     /*EmitUnwindInfo=*/true);
       if (!p) return p.takeError();
       return std::shared_ptr<llvm::orc::LinkGraphLinkingLayer::Plugin>(std::move(*p));
   });
   ```

   With `debugger` (Linux): a factory returning `std::make_shared<GdbJitRegistrationPlugin>()`.
   Both are `#if defined(__linux__)`; on macOS `debugger`/`jitdump` give the D1/D5 warning.
5. `EcoRun.cmake`: add `JitDebugRegistration.cpp`; `EcoRunDriver` gains `PUBLIC LLVMOrcDebugging
   LLVMOrcTargetProcess`.
6. `EcoRunDriver.cpp`, the engine set-up, after the listener (before 08's engine is created):

   ```cpp
   if (gTooling.jitdump || gTooling.debugger) {
       auto kind = eco::jit::selectJITLinker(engineOptions.linker);
       if (!kind) return failLoad(kind.takeError());       // 03's error mapping, 125
       if (*kind == eco::jit::JITLinkerKind::JITLink)
           for (auto &f : toolingLinkPlugins(gTooling)) engineOptions.linkPlugins.push_back(std::move(f));
       else
           printLinkerWarnings(gTooling);   // D1's line for jitdump and for debuggerExplicit
   }
   ```

   `failLoad` stands for the engine set-up's file-static error mapping as 03 and 11 leave it
   (prints `eco-run: <text>`, ends with 125; `failLoad` in the pre-lazy text). `engineOptions` is
   03's name for the `EcoJITOptions` it passes to 08's engine. The plugins act on every graph the
   engine links: the stub object, the data unit and each unit as it links (D4, D5).
   `printLinkerWarnings` is the function of the RuntimeDyld-only paragraph above; on GO it is
   reached only while POSIX still has RuntimeDyld (`ECO_JIT_LINKER=rtdyld` before 09's step 7)
   and on Windows (RuntimeDyld only, 09).

Check, GO world (Linux; output to `/tmp/eco-run-13-s5.txt`; build `eco-run` first):

```sh
cd /work && W=/tmp/eco-run-13-s5; rm -rf $W; mkdir -p $W; R=build/runtime/src/codegen/eco-run
{ ECO_RUN_JITDUMP=1 JITDUMPDIR=$W $R test/eco-run/mlir/exit_code.mlir & pid=$!; wait $pid; echo "rc=$?"
  od -A n -t x1 -N 4 $W/.debug/jit/*/jit-$pid.dump                     # 44 54 69 4a
  gdb -q -batch -ex run -ex bt --args $R -O0 test/eco-run/mlir/crash_null.mlir 2>&1 | grep -m1 '^#0'
  ECO_RUN_DEBUGGER=0 gdb -q -batch -ex run -ex bt --args $R -O0 test/eco-run/mlir/crash_null.mlir \
    2>&1 | grep -m1 '^#0'
} 2>&1 | tee /tmp/eco-run-13-s5.txt
```

Expected: `rc=37`; the magic `44 54 69 4a`; a `#0` line naming `Crash_null`; a `#0` line with
`??` and without `Crash_null`. (`crash_null.mlir` is created in Step 8; run the gdb lines after
Step 8.)

Check, RuntimeDyld (the RuntimeDyld-only world; on GO only while Step 0 found `JIT linker:
rtdyld` accepted, then with `ECO_JIT_LINKER=rtdyld` in front):

```sh
cd /work && { ECO_RUN_JITDUMP=1 build/runtime/src/codegen/eco-run test/eco-run/mlir/exit_code.mlir
  echo "rc=$?"; } > /tmp/eco-run-13-s5-rtdyld.txt 2>&1
grep -c 'needs the JITLink linker' /tmp/eco-run-13-s5-rtdyld.txt; grep '^rc=' /tmp/eco-run-13-s5-rtdyld.txt
```

Expected: `1`, then `rc=37`.

### Step 6. Debugger overhead and its default (GO world only)

Input: 01's compiler MLIR `build/compiler/build-kernel/bin/eco-compiler-boot.mlir` (Stage 7a of a
bootstrap; if it is absent, Step 6 is `not evaluated`, the default stays "auto", and the record
says so). Alone on the machine (no other build or test of ours). Measure once per setting, not
alternating (the project's measurement rule): first one warm-up run that fills a fresh cache,
then one run with `ECO_RUN_DEBUGGER=0`, then one with `ECO_RUN_DEBUGGER=1`, each a warm hit. All
three run with `--eager`, so every unit of the compiler, the stub object and the data unit are
registered before `main`: the most registrations any run can make (a lazy run registers only the
units it reaches), so the rule below judges the worst case. Nothing runs under a debugger here: the
measurement is `eco-run`'s own cost (copies, `sh_addr` patching, descriptor updates), not gdb's
handling of each registration stop.

```sh
cd /work && C=/tmp/eco-run-13-s6-cache; rm -rf $C /tmp/eco-run-13-s6; mkdir -p /tmp/eco-run-13-s6
M=build/compiler/build-kernel/bin/eco-compiler-boot.mlir; R=build/runtime/src/codegen/eco-run
{ /opt/llvm-mlir/bin/llvm-config --assertion-mode; nproc
  $R -O2 --eager --cache-dir=$C $M -- --version
  for d in 0 1; do
    ECO_RUN_DEBUGGER=$d ECO_LOWERING_STATS_CSV=/tmp/eco-run-13-s6/d$d.csv /usr/bin/time -f "d$d %e s %M KiB" \
      $R -O2 --eager --cache-dir=$C --verbose --report-lowering $M -- --version
  done; } 2>&1 | tee /tmp/eco-run-13-s6/run.txt
grep -E '^d[01] |JIT code slab' /tmp/eco-run-13-s6/run.txt
grep -h 'eco-run: process start to guest main' /tmp/eco-run-13-s6/d0.csv /tmp/eco-run-13-s6/d1.csv
```

(The compiler prints its version for `--version` and exits 0.) Record, under "Measurements", the
start-up (`eco-run: process start to guest main`, or 01's name for time to `main`, from each
CSV), peak RSS (`%M`), slab use (the
`JIT code slab:` line), assertion mode and `nproc`. Rule: if the start-up with `=1` is less than
1.02 x the one with `=0`, **and** its peak RSS less than 1.05 x, **and** the slab use is equal
(copies are on the heap, D5), the default becomes "always on" (`debugger = true` unless
`ECO_RUN_DEBUGGER=0`): edit D1, D5, `fromEnvironment` and `docs/eco-run.md`. Otherwise "auto"
stays. The user may overrule it (index open decision 12).

### Step 7. The crash reporter

Files: `runtime/src/jit/JitCrashReport.{h,cpp}` (new), `runtime/src/jit/EcoRun.cmake`,
`runtime/src/jit/EcoRunDriver.cpp`; `runtime/src/jit/EcoJITTypes.h` (09's) and 08's engine
options and compile-thread code (item 5); 08's resolver trampoline only if Step 0 item 2 found R1
or R2 false (item 6). Items 5 and 6 change code earlier plans created; they are steps of this plan
(M29).

1. `JitCrashReport.h` as in D6.
2. `JitCrashReport.cpp`: includes `JitCrashReport.h`, `JitCodeMap.h`, `JitSymbolTable.h`,
   `<atomic>`, `<cerrno>`, `<csignal>`, `<cstdint>`, `<cstring>` (only `memcpy` at install time),
   `<pthread.h>`, `<signal.h>`, `<sys/mman.h>`, `<unistd.h>`, `<ucontext.h>` (Linux) /
   `<sys/ucontext.h>` (macOS), `<algorithm>` (install-time sort). `#if defined(_WIN32)`: the
   six functions are empty. Contents:
   - `constexpr int kSignals[]` (D6); `struct sigaction gPrev[NSIG]`; `std::atomic<bool>
     gGuestStarted, gReporting`; `char gProgramName[256]` (copied with truncation in stage 1);
     `struct StackSlot { std::atomic<uintptr_t> lo{0}, hi{0}; std::atomic<int> kind{0};
     std::atomic<const char *> lowering{nullptr}; std::atomic<bool> used{false}; void *altStack =
     nullptr; } gStacks[kMaxStackSlots]` (D6, `kMaxStackSlots = 64`);
     `alignas(16) char gMainAltStack[64 * 1024]`; `thread_local int tSlot = -1` (read only by the
     registering functions, never by the handler).
   - `struct IndexEntry { uintptr_t addr; const char *name; }`;
     `std::atomic<const IndexEntry *> gIndex; std::atomic<size_t> gIndexCount;` built in stage 1
     from `kArchiveSymbols` and `kLibcSymbols` (D6).
   - `struct Line { char buf[512]; size_t n = 0; void str(const char *s); void hex(uint64_t v,
     int minDigits); void dec(uint64_t v); void flush(); }` where `str` copies at most the space
     left and `flush` is `(void)!::write(2, buf, n); n = 0;`.
   - `const char *signalName(int)`: a `switch` returning `"SIGSEGV"`, ... , `"SIGNAL"` otherwise.
   - `registerStack(int slot, CrashThreadKind kind)`: bounds per D6 and the kind, stored with
     release order.
   - `installHandlers()`: for each signal, D6's "Installing" rule (the current action becomes
     `gPrev[sig]` unless it is `crashHandler` itself), then install `crashHandler`
     (`SA_SIGINFO | SA_ONSTACK`, mask = the six).
   - `installCrashReporter`: copy the name; build the index; `registerStack(0)`; `sigaltstack`
     with `gMainAltStack`; `installHandlers()`.
   - `rearmCrashReporter`: `installHandlers()` (now saving the GC-statistics handlers where
     02 installed them, keeping stage 1's previous actions where it did not).
   - `markGuestStarted`: `gGuestStarted.store(true)`.
   - `prepareCrashReporterThread(kind)`: slot 1 for `Program`; for `Compile` the first slot from
     2 whose `used` flips from false to true (`compare_exchange_strong`), none left: return
     (unregistered). Then `mmap` 64 KiB, `sigaltstack`, `registerStack(slot, kind)`, `tSlot =
     slot`. `forgetCrashReporterThread`: if `tSlot >= 0`, clear `lo`, `hi`, `lowering`,
     `sigaltstack` with `SS_DISABLE`, `munmap`, release `used`, `tSlot = -1`.
   - `noteCrashReporterLowering(name)`: if `tSlot >= 2`, `gStacks[tSlot].lowering.store(name,
     release)`.
   - `crashHandler(int sig, siginfo_t *si, void *ucv)`: `const int savedErrno = errno;`, D6
     steps 1-8, `errno = savedErrno;` before every return.
3. `EcoRun.cmake`: `target_sources(EcoRunCrashReport PRIVATE ${_eco_run_dir}/JitCrashReport.cpp)`
   (the library of Step 4; `JitSymbolTable.h` is in `runtime/src/codegen`, already a private
   include directory; the table's definitions come from `EcoJitSymbols`, which `eco-run` links).
4. `EcoRunDriver.cpp`:
   - `runTool`, right after the `Help`/`Version` returns:
     `if (gTooling.crashReport) installCrashReporter(o.programName.c_str());` (the
     `fromEnvironment` call moves before it).
   - `runLoadedProgram`: after `eco::installExitStatistics();` insert
     `if (gTooling.crashReport) { rearmCrashReporter(); } markGuestStarted();`.
   - `beforeMain`, first line: `if (gTooling.crashReport) prepareCrashReporterThread(CrashThreadKind::Program);`.
   - New hook `void afterMain(void *) { if (gTooling.crashReport) forgetCrashReporterThread(); }`,
     set as `hooks.afterMain` (02 calls it after `callMain` returns).
   - The engine set-up, next to Step 4's listener: `if (gTooling.crashReport)
     engineOptions.compileThreadHooks = crashReporterHooks();` where the file-static
     ```cpp
     eco::jit::CompileThreadHooks crashReporterHooks() {
         eco::jit::CompileThreadHooks h;
         h.threadStarted = [] { prepareCrashReporterThread(CrashThreadKind::Compile); };
         h.threadEnding = [] { forgetCrashReporterThread(); };
         h.unitBegins = [](const char *rootFunction) { noteCrashReporterLowering(rootFunction); };
         h.unitEnds = [] { noteCrashReporterLowering(nullptr); };
         return h;
     }
     ```
5. **Compile-thread hooks in 08's engine** (M29). In 09's LLVM-free `runtime/src/jit/EcoJITTypes.h`:

   ```cpp
   // Called by the lazy engine on its own compile threads (plans/eco-run-jit-13-tooling-and-release.md
   // D6). Null members are skipped. They must not call into the engine, allocate on the Elm heap
   // or block (M33e: the mutator may be parked in the resolver meanwhile).
   struct CompileThreadHooks {
       void (*threadStarted)() = nullptr;   // first thing on a new compile thread
       void (*threadEnding)() = nullptr;    // last thing before it ends
       void (*unitBegins)(const char *rootFunction) = nullptr;   // a name alive for the run
       void (*unitEnds)() = nullptr;        // after the unit is published, or failed
   };
   ```

   In the options struct 08's engine takes (the one that carries the compile-thread count;
   `EcoJITOptions` if 08 put it there): `eco::jit::CompileThreadHooks compileThreadHooks;`. In
   the function each compile thread runs (Step 0 item 4): `threadStarted` first,
   `threadEnding` last; around the lowering of each unit: `unitBegins(<the unit's root function
   name from the program index>)` before, `unitEnds()` after publication (M33f) or failure. Hosts
   other than `eco-run` leave the hooks null, so nothing changes for `EcoRunner`, the stress test
   or `ecoc -emit=jit`.
6. **Only if Step 0 item 2 found R1 or R2 false: the resolver trampoline's frame record** (M29).
   In 08's trampoline (its assembly source or the bytes 08 writes), as the first instructions,
   before any register is saved:

   ```asm
   # x86-64 (SysV)                      // arm64
   pushq %rbp                           //   stp x29, x30, [sp, #-16]!
   movq  %rsp, %rbp                     //   mov x29, sp
   ```

   and the matching epilogue before the final jump to the body (`popq %rbp` / `ldp x29, x30, [sp],
   #16`). Update its CFI to the standard frame-pointer form (`.cfi_def_cfa_offset 16`,
   `.cfi_offset %rbp, -16`, `.cfi_def_cfa_register %rbp`, and the restoring directives after the
   epilogue; arm64 the `x29`/`x30` equivalents). If the lazy entry pushes the function index (R1
   false), change it to pass the index in a scratch register that is not an argument register
   (`%r11` on x86-64, `x16`/`x17` on arm64) and the trampoline to read it from there. Keep the
   stack 16-byte aligned at the `call eco_jit_resolve`: the record adds 8 bytes on x86-64, so
   adjust the trampoline's own stack adjustment by 8 if its pushes no longer sum to an odd
   multiple of 8 (arm64 pushes 16, nothing to adjust). 08's own resolver tests (contract 3.2)
   must stay green.

Check: build `eco-run`; Step 8's crash cases. After item 5: `ECO_RUN_CRASH_REPORT=0` and plain
runs of `run-eco-run-tests` give 03's totals (the hooks change no behaviour). After item 6 (if
made): 08's resolver tests and Step 8's `crash-in-resolver`.

### Step 8. Tests

Files: `test/eco-run/run-eco-run-tests.sh` (03's), `test/eco-run/mlir/crash_null.mlir`,
`test/eco-run/src/SleepRun.elm` (new).

1. `crash_null.mlir` (style of `test/eco-run/mlir/exit_code.mlir`; nothing boxed):

   ```mlir
   // eco-run crash fixture (plans/eco-run-jit-13-tooling-and-release.md): main calls
   // Crash_outer, which calls Crash_null, which loads through a null pointer. Run at -O0 so the
   // volatile load stays where it is.
   module {
     func.func @Crash_null(%x: i64) -> i64 {
       %p = llvm.mlir.zero : !llvm.ptr
       %v = llvm.load volatile %p : !llvm.ptr -> i64
       %r = arith.addi %v, %x : i64
       return %r : i64
     }
     func.func @Crash_outer(%x: i64) -> i64 {
       %r = func.call @Crash_null(%x) : (i64) -> i64
       %one = arith.constant 1 : i64
       %s = arith.addi %r, %one : i64
       return %s : i64
     }
     func.func @main() -> i64 {
       %c = arith.constant 7 : i64
       %r = func.call @Crash_outer(%c) : (i64) -> i64
       return %r : i64
     }
   }
   ```

   Before writing the cases: `build/runtime/src/codegen/eco-run -O0
   test/eco-run/mlir/crash_null.mlir; echo $?` must print 139 (SIGSEGV), and `nm` of
   `eco-boot-native -O=0 crash_null.mlir -o /tmp/eco-run-13-cn.exe` must list `Crash_null`. If the
   pipeline rejects the fixture, the `crash-null-*` and `gdb-*` cases use 03's
   `DeepRecursionRun.mlir` at the overflow depth instead, asserting a `[jit]` frame whose name
   starts with `DeepRecursionRun_` (exact name from `nm $WORK/DeepRecursionRun.exe`).
2. A block `# Tooling (plans/eco-run-jit-13-tooling-and-release.md)` in the script, using its
   `run`, `result`, `filt_out`, `filt_err` helpers. `R` = `eco-run`; `M` = `$ROOT/test/eco-run/mlir`.
   Cases needing the pid run `cmd & pid=$!; wait $pid || rc=$?`. "Linux" cases print `SKIP
   eco-run/<name>: not Linux` elsewhere; gdb cases `SKIP ... no gdb` without `command -v gdb`;
   JITLink cases `SKIP eco-run/<name>: RuntimeDyld` unless `R --verbose M/exit_code.mlir` prints
   `JIT linker: jitlink` (the default linker; Step 0); "RuntimeDyld only" cases
   `SKIP eco-run/<name>: JITLink` when it does (after 09's step 5 the Linux default is JITLink;
   the warning is then Step 5's `ECO_JIT_LINKER=rtdyld` check while that exists). "Lazy" cases
   print `SKIP eco-run/<name>: eager platform` when `R --verbose M/exit_code.mlir` prints
   `eco-run: lazy: off` (macOS until 08's Mac step, Windows; M33c). `UMIN` is the smallest
   `ECO_JIT_UNIT_MAX_OPS` value, the one 06's smallest-unit leg uses (08 defines it): with it,
   every function of `crash_null.mlir` is a unit of its own, so `main`'s calls go through stubs and
   the units of `Crash_outer` and `Crash_null` are lowered after `main` started. `LOWER_FN` is the
   name of 08's function that lowers one unit on a compile thread (Step 0 item 4), as gdb's
   `break` accepts it.

| name | command | asserts | where |
|---|---|---|---|
| `perf-map` | `ECO_RUN_PERF_MAP=1 R M/exit_code.mlir` (pid) | 37; `/tmp/perf-$pid.map` has a line `^[0-9a-f]+ [0-9a-f]+ eco_main$` (the stub) and one ending ` __eco_body.eco_main` (the body), and every line matches `^[0-9a-f]+ [0-9a-f]+ .+$`; the file is removed after | Linux, macOS |
| `perf-map-lazy` | `ECO_RUN_CRASH_REPORT=0 ECO_RUN_PERF_MAP=1 ECO_JIT_UNIT_MAX_OPS=$UMIN R -O0 M/crash_null.mlir` (pid) | status 139 (Linux) / above 128 (macOS); the map has lines ending ` __eco_body.Crash_outer` and ` __eco_body.Crash_null`, written during the run before the code that crashed ran (M33f); removed after | Linux, lazy |
| `perf-map-off` | `R M/exit_code.mlir` (pid) | no `/tmp/perf-$pid.map` | Linux, macOS |
| `jitdump` | `ECO_RUN_JITDUMP=1 JITDUMPDIR=$WORK/jd R M/exit_code.mlir` (pid) | 37; `$WORK/jd/.debug/jit/*/jit-$pid.dump` begins `44 54 69 4a` | Linux, JITLink |
| `jitdump-rtdyld-warns` | `ECO_RUN_JITDUMP=1 R M/exit_code.mlir` | 37; stderr has `needs the JITLink linker` | Linux, RuntimeDyld only |
| `crash-null` | `R -O0 M/crash_null.mlir` | status 139 on Linux, above 128 on macOS; first stderr line starts `eco-run: crash_null: fatal signal`; a line matches `#0 0x[0-9a-f]+ __eco_body\.Crash_null\+0x[0-9a-f]+ \[jit\]`; with `<stats>` = 1, stdout has `=== GC Statistics ===` (02's statistics handler, which prints to stdout, ran after the report as the chained previous action; R13-1) | Linux, macOS |
| `crash-null-all-fp` | `ECO_FP_LEAF=0 R -O0 M/crash_null.mlir` | as above, then `[jit]` lines naming `__eco_body.Crash_outer` and `__eco_body.eco_main`, in that order | Linux, macOS |
| `crash-null-eager` | `ECO_FP_LEAF=0 R --eager -O0 M/crash_null.mlir` | as `crash-null-all-fp` | Linux, macOS |
| `crash-null-stubs` | `ECO_FP_LEAF=0 ECO_JIT_UNIT_MAX_OPS=$UMIN R -O0 M/crash_null.mlir` | as `crash-null-all-fp`: the calls went through stubs, which leave no frame, and no `[jit stub]` line appears | Linux, lazy |
| `crash-in-resolver` | `ECO_JIT_UNIT_MAX_OPS=$UMIN gdb -batch -ex 'break eco_jit_resolve' -ex run -ex 'signal SIGSEGV' --args R -O0 M/crash_null.mlir` (the mutator, parked on its first call to an unlowered function, receives SIGSEGV) | the output has the report: first line starts `eco-run: crash_null: fatal signal 11 (SIGSEGV)`; frame 0 names `eco_jit_resolve` with `[eco-run, nearest export]`; in a build configured with `-DECO_FRAME_POINTERS=ON`, also a later `[jit]` line naming `__eco_body.eco_main` (the walk passed the resolver's frame record); gdb reports the program terminated with SIGSEGV | Linux, lazy, gdb |
| `crash-compile-thread` | `ECO_JIT_UNIT_MAX_OPS=$UMIN gdb -batch -ex 'break eco_jit_resolve' -ex run -ex delete -ex "break $LOWER_FN" -ex continue -ex 'signal SIGSEGV' --args R -O0 M/crash_null.mlir` (a compile thread, lowering the unit the parked mutator asked for, receives SIGSEGV) | first report line starts `eco-run: internal error: fatal signal 11 (SIGSEGV) on a JIT compile thread while lowering` and names `Crash_outer`; gdb reports the program terminated with SIGSEGV | Linux, lazy, gdb |
| `crash-null-native-parity` | `eco-boot-native -O=0 M/crash_null.mlir -o $WORK/crash_null.exe`; run it | its status equals `crash-null`'s | Linux, macOS |
| `crash-report-off` | `ECO_RUN_CRASH_REPORT=0 R -O0 M/crash_null.mlir` | same status; no stderr line starting `eco-run:` | Linux, macOS |
| `crash-no-llvm-handler` | stderr of `crash-null` | neither `PLEASE submit a bug report` nor `Stack dump:` | Linux, macOS |
| `crash-sent-signal` | `R --ready-file=$WORK/s.ready SleepRun.mlir &`; poll up to 30 s for `$WORK/s.ready`; `kill -SEGV $pid`; `wait $pid` | status 139 (Linux) / above 128 (macOS); stderr has `fatal signal 11 (SIGSEGV)` | Linux, macOS |
| `crash-overflow` | `R DeepRecursionRun.mlir -- $((2*D))` (03's `D`) | status equals 03's `stack-overflow-parity` native status; stderr has `stack overflow` and a `[jit]` frame | Linux, macOS |
| `gdb-names` | `gdb -batch -ex run -ex bt --args R -O0 M/crash_null.mlir` | the `#0` line names `Crash_null` | Linux, JITLink, gdb |
| `gdb-names-off` | same with `ECO_RUN_DEBUGGER=0` | the `#0` line has `??`, not `Crash_null` | Linux, JITLink, gdb |
| `version-matches-eco` | `R --version`; `userFacing` of `$BUILD/compiler/version/Compiler/Elm/Version_Build.elm` (`awk '/^userFacing =/ { getline; gsub(/[ "]/, ""); print }'`), which the configure that built `R` wrote; not a bootstrapped `eco` binary, which may be older | first line is `eco-run ` + that string | all |
| `help-env` | `R --help` | lists `ECO_RUN_PERF_MAP`, `ECO_RUN_JITDUMP`, `ECO_RUN_DEBUGGER`, `ECO_RUN_CRASH_REPORT`, `ECO_RUN_CODE_SLAB_MB`, `ECO_JIT_UNIT_MAX_OPS`, `ECO_JIT_EAGER`, `--eager`, `--jit-threads`; in the GO world also `ECO_JIT_LINKER`; and `docs/eco-run.md` | all |
| `lazy-platform-line` | `R --verbose M/exit_code.mlir` | 37; on Linux x86-64 no line `eco-run: lazy: off`; on macOS (until 08's Mac step) the line `eco-run: lazy: off (platform)` (M33c) | Linux, macOS |

`SleepRun.elm` (new, in `test/eco-run/src/`, compiled by 03's helper like the others): a
`System.simpleProgram` that runs `Process.sleep 30000` and then logs `woke` (the sleep is a
scheduler timer, so the process is idle and alive when the signal arrives; any thread may take
it, so only the first line and the status are asserted).

Check: `cmake --build build --target run-eco-run-tests 2>&1 | tee /tmp/eco-run-13-s8.txt`;
`grep -E '^(FAIL|SKIP) eco-run/' /tmp/eco-run-13-s8.txt` shows no FAIL, and SKIPs only as the
table allows; `grep -c '^PASS eco-run/' /tmp/eco-run-13-s8.txt` equals 03's count plus the new
cases that apply.

### Step 9. Parity runs have the report off (an edit to 06's code, M29)

06 unsets `ECO_RUN_REPORT_LOWERING` in its runner (06, step 4 item 10) and sets no crash-report
variable: it leaves `ECO_RUN_CRASH_REPORT=0` to this step (06, Design 2 and "Contract changes",
requirement 4 on later plans). Edits:

1. `test/aot_e2e_main.cpp`, in `EcoRun` and `Parity`, right after 06's `unsetenv` of
   `ECO_RUN_REPORT_LOWERING` (06, step 4 item 10): `setenv("ECO_RUN_CRASH_REPORT", "0", 1);`, so
   every `eco-run` child inherits it (the native child of `parity` ignores it).
2. `test/scripts/check-eco-run-process.sh` (06, step 9 item 2): `export ECO_RUN_CRASH_REPORT=0`
   right after `set -eu`.

The crash report is then on in exactly one place of the series' tests: this plan's `crash-*`
cases (Step 8), with `crash-report-off` as its negative.

Check (no build): `grep -c 'ECO_RUN_CRASH_REPORT=0\|"ECO_RUN_CRASH_REPORT", "0"'
test/aot_e2e_main.cpp test/scripts/check-eco-run-process.sh` gives at least 1 for each file, and
`grep -n 'ECO_RUN_REPORT_LOWERING' test/aot_e2e_main.cpp` shows 06's `unsetenv`. Then, on the
user's go only (it is in `full`): `cmake --build build --target run-jit-run-e2e-quick 2>&1
| tee /tmp/eco-run-13-s9-quick.txt`, with 06's recorded totals.

### Step 10. Windows: `eco-run.exe` in the bundle and its CI (M31 U2; needs a Windows host or CI run: unverified)

05 owns the switch and the refusal: the CMake option `ECO_RUN_WINDOWS` (default ON), the
spawn-wait-exit launcher it compiles, and, in a build with the option OFF, the message `eco run is
not supported on Windows yet`, exit 1, before anything is built (`Eco.NativeDriver.runSupported`
called by `Terminal.Main` right after the command line parsed), and the same refusal (-3) in
`eco_native_run_jit` and `replaceProcess` (05, Design "Windows (M25, M31 U2)"). This plan adds no
Windows gate; it ships `eco-run.exe` in the Windows zip (D10), documents the status with the
warning (D12 item 14) and the gap list (D11). Files: `compiler/CMakeLists.txt` (Step 11 item 2's
`WIN32` branch), `.github/workflows/win-aot.yml`. Run after Step 11 item 2.

Check (Linux, no build): Step 0 found `option(ECO_RUN_WINDOWS` in `CMakeLists.txt` and
`kRunUnsupportedOnWindows` in `runtime/src/platform/EcoRunLaunch.hpp`;
`grep -n 'option(ECO_RUN_WINDOWS' CMakeLists.txt` ends in `ON)`;
`grep -n 'runSupported' compiler/src/Terminal/Main.elm` shows the call. If any is missing, stop
and report that 05 is incomplete.

1. **Install rule.** Step 11 item 2's block has the branch
   `elseif(TARGET eco-run AND WIN32)` with `install(PROGRAMS $<TARGET_FILE:eco-run> DESTINATION
   bin COMPONENT BundleWindows)`, so CPack's ZIP (component `BundleWindows`,
   `CMakeLists.txt:1471-1474`) holds `bin\eco-run.exe` beside `bin\eco.exe`. No strip on Windows
   (`CPACK_STRIP_FILES` OFF, `CMakeLists.txt:1470`; Step 11 item 1 skips `WIN32`).
2. **`win-aot.yml`, job `bundle`** (edits made here; they run only in CI):
   - Step "Stage 6-9 — unified eco.exe (release mode)" (`:458-462`): `cmake --build build-release
     --target eco eco-run -- -k 20`.
   - Step "Verify PE output (Stage 9 unified eco.exe)" (`:464-473`): after the `eco.exe` lines,
     ```powershell
     $run = "build-release\runtime\src\codegen\eco-run.exe"
     if (-not (Test-Path $run)) { Write-Host "ERROR: $run not built"; exit 1 }
     & "$env:LLVM_DIR\bin\llvm-readobj.exe" --file-headers $run | Select-String -Pattern 'Machine|Magic|Subsystem' | Write-Host
     Write-Host "OK: eco-run.exe is a valid Win64 PE"
     ```
     (the path is 03's `build/runtime/src/codegen/eco-run` with `.exe`; UNVERIFIED on Windows).
   - Step "Smoke-test the bundle in isolation" (`:486-526`): after `OK: bundled eco.exe runs in
     isolation`,
     ```powershell
     $runBin = "$root\bin\eco-run.exe"
     if (-not (Test-Path $runBin)) { Write-Host "ERROR: bundle missing bin/eco-run.exe"; exit 1 }
     & $runBin --version
     if ($LASTEXITCODE -ne 0) { Write-Host "ERROR: eco-run.exe --version rc=$LASTEXITCODE"; exit 1 }
     $hello = "$env:RUNNER_TEMP\eco-run-hello"
     Copy-Item -Recurse -Force "$root\share\eco\examples\system" $hello
     Push-Location $hello
     $out = & $ecoBin run --optimize src\Hello.elm 2> "$env:RUNNER_TEMP\run.err"
     $rc = $LASTEXITCODE
     Pop-Location
     Get-Content "$env:RUNNER_TEMP\run.err" -ErrorAction SilentlyContinue | Select-Object -First 20 | Write-Host
     if ($rc -ne 0 -or (($out -join "`n") -notmatch 'Hello World!')) {
         Write-Host "ERROR: eco run Hello from the bundle: rc=$rc, stdout: $out"; exit 1
     }
     Write-Host "OK: eco run from the Windows bundle"
     ```
     `Hello.elm` prints `Hello World!` (`examples/system/src/Hello.elm`). One run with a single
     minor collection at most cannot show the known defect (D11 item 1); the smoke proves the
     launcher, the bundle layout and the sibling lookup only.
   - Step "Upload the bundle + logs" (`:548-558`): add `${{ runner.temp }}/run.err` to `path`.
3. **Run it** (**needs a Windows CI run: unverified**; the user's host, which can push and run
   GitHub Actions): `gh workflow run win-aot.yml --ref <branch>`, then `gh run watch <run id>` and
   `gh run view <run id> --log > /tmp/eco-run-13-win.txt`; `grep -c 'OK: eco run from the Windows
   bundle\|OK: eco-run.exe is a valid Win64 PE' /tmp/eco-run-13-win.txt` prints 2, and the run is
   green. By hand on a Windows machine with the zip: `Expand-Archive`, then in a copy of
   `share\eco\examples\system` run `<root>\bin\eco.exe run --optimize src\Hello.elm`; it prints
   `Hello World!` and `echo $LASTEXITCODE` prints 0.

`win-aot.yml` has `workflow_dispatch` (`win-aot.yml:45`). **UNVERIFIED** (no Windows host in
this container): that the Windows `eco-run` target builds in `win-release` (03's Windows build is unverified); that the
bundled `eco.exe` resolves `eco-run.exe` beside it (05, index 3.4); that `eco run` needs no
package download the CI runner cannot do (the macOS bundle smoke does the same, Step 12 item 3).

### Step 11. Release link, strip, install; Linux CI (host steps marked)

Files: `runtime/src/jit/EcoRun.cmake`, `compiler/CMakeLists.txt`, `docker/static-build.Dockerfile`,
`.github/workflows/linux-aot.yml`, `test/scripts/report-bundle-sizes.sh` (new).

1. `EcoRun.cmake`, after `eco_link_musl_memfuncs_and_allocator(eco-run)` (nothing else in the link
   changes, M17):

   ```cmake
   # Release eco-run is stripped except the two symbols gdb uses to find JIT code
   # (plans/eco-run-jit-13-tooling-and-release.md D5, D10). Installed with install(PROGRAMS), so
   # CPack's strip (CPACK_STRIP_FILES) does not strip it again.
   if(CMAKE_BUILD_TYPE STREQUAL "Release" AND NOT WIN32)
       if(APPLE)
           add_custom_command(TARGET eco-run POST_BUILD
               COMMAND ${CMAKE_STRIP} -S -x $<TARGET_FILE:eco-run> VERBATIM)
       else()
           add_custom_command(TARGET eco-run POST_BUILD
               COMMAND ${CMAKE_STRIP} --strip-all
                       --keep-symbol=__jit_debug_register_code
                       --keep-symbol=__jit_debug_descriptor
                       $<TARGET_FILE:eco-run>
               VERBATIM)
       endif()
   endif()
   ```

2. `compiler/CMakeLists.txt`, after the `endif()` that closes the `install(TARGETS eco ...)` block
   (`:1104-1121`; `eco-run` is defined earlier, `runtime/src/codegen` is added at top-level `:671`,
   `compiler/` at `:691`):

   ```cmake
   # eco-run beside eco (index 3.4; plans/eco-run-jit-13-tooling-and-release.md D10). On Windows
   # eco-run.exe, unverified (master ruling M31 U2).
   if(TARGET eco-run AND ECO_STATIC_MUSL)
       install(PROGRAMS $<TARGET_FILE:eco-run> DESTINATION bin COMPONENT Bundle)
   elseif(TARGET eco-run AND APPLE)
       install(PROGRAMS $<TARGET_FILE:eco-run> DESTINATION bin COMPONENT BundleDarwin)
   elseif(TARGET eco-run AND WIN32)
       install(PROGRAMS $<TARGET_FILE:eco-run> DESTINATION bin COMPONENT BundleWindows)
   endif()
   ```

3. `report-bundle-sizes.sh <root> <max-eco-run-bytes> <max-archive-bytes> [archive]` (POSIX sh,
   `set -eu`): prints `name bytes MiB` for `bin/eco`, `bin/eco-run`, `du -sk lib/eco-runtime`
   (x 1024) and the archive; a limit of 0 means report only; exits 1 naming the file above its
   limit.
4. `static-build.Dockerfile` (edits made here; running it **needs the user's host with Docker**):
   - Stage `eco-builder`, after `COPY --from=llvm /opt/llvm-mlir /opt/llvm-mlir` (`:225`), the
     release LLVM's assertion mode in the log (M31 U4: the release images use the LLVM built
     without assertions, 01 step 0):
     ```dockerfile
     # The release LLVM is built without assertions (master ruling M31 U4; plans/eco-run-jit-01-baselines.md step 0).
     RUN echo "LLVM assertions: $(/opt/llvm-mlir/bin/llvm-config --assertion-mode)"
     ```
   - Stage `eco-builder`, right after `WORKDIR /eco` / `COPY . .` and before the `cmake --preset
     release` configure, the tools 14's configure needs (M27; 14, step 4). Alpine's `lld` package gives `/usr/bin/ld.lld` (the LLVM image deletes
     `/opt/llvm-mlir/bin/ld.lld`, `llvm-alpine.Dockerfile:117`); `llvm-objcopy` and the
     `libunwind.a` come from `/opt/llvm-mlir` (`LLVM_ENABLE_RUNTIMES="libunwind"`) and Alpine's
     `llvm-libunwind-static`:

     ```dockerfile
     # Tools for sub-plan 14's private libunwind copy (plans/eco-run-jit-13-tooling-and-release.md).
     RUN command -v ld.lld && command -v llvm-objcopy \
      && ls /opt/llvm-mlir/lib/*/libunwind.a /opt/llvm-mlir/lib/libunwind.a /usr/lib/libunwind.a 2>/dev/null \
           | head -1 | grep -q . \
      || { echo "FATAL: ld.lld, llvm-objcopy or libunwind.a missing (EcoPrivateUnwind)" >&2; exit 1; }
     ```

     After the configure, the configure's own `EcoPrivateUnwind: <archive> (public: ...)` line
     names the archive chosen (14's UNVERIFIED item); copy it into "Measurements" from the log.
     If the `RUN` above fails, add the missing Alpine package (`lld`, `llvm<N>` for
     `llvm-objcopy`, `llvm-libunwind-static`) to the `apk add` list of this stage. The Stage D
     `glibc-runtime` configure is unchanged (14 returns early there); the same build checks it.
   - In 03's block (after the `--target eco` build): delete the line `&& strip -s
     build-static/runtime/src/codegen/eco-run \` (the release POST_BUILD strip of item 1 has
     run; a second `strip -s` would remove the two kept symbols, R13-17); after its `NEEDED`
     check add

     ```dockerfile
      && nm build-static/runtime/src/codegen/eco-run | awk '{print $NF}' | sort > /tmp/eco-run.syms \
      && printf '%s\n' __jit_debug_descriptor __jit_debug_register_code | cmp - /tmp/eco-run.syms \
      && a=$(strings build-static/compiler/build-kernel/bin/eco | grep -c '<jemalloc>' || true) \
      && b=$(strings build-static/runtime/src/codegen/eco-run | grep -c '<jemalloc>' || true) \
      && { { [ "$a" -gt 0 ] && [ "$b" -gt 0 ]; } || { [ "$a" -eq 0 ] && [ "$b" -eq 0 ]; } \
           || { echo "FATAL: eco-run's allocator differs from eco's (M17)" >&2; exit 1; }; } \
      && echo "OK: eco-run is static, keeps the two GDB JIT symbols, uses eco's allocator"
     ```

     `strings` reads the same text whether `eco` is stripped yet or not.
   - After the bundle smoke (`:307-329`, which leaves the extracted tree in `/tmp/eco-smoke`):

     ```dockerfile
     # eco run from the installed tree (plans/eco-run-jit-13-tooling-and-release.md).
     RUN cd /tmp/eco-smoke && test -x bin/eco-run \
      && v_eco=$(./bin/eco --version) && v_run=$(./bin/eco-run --version | head -1) \
      && if [ "$v_run" != "eco-run $v_eco" ]; then \
             echo "FATAL: eco-run --version '$v_run' does not match eco '$v_eco'" >&2; exit 1; fi \
      && cp -R share/eco/examples/system /tmp/eco-run-smoke && cd /tmp/eco-run-smoke \
      && for attempt in 1 2 3; do \
           out=$(/tmp/eco-smoke/bin/eco run --optimize src/Hello.elm) && break; \
           if [ "$attempt" -eq 3 ]; then echo "FATAL: eco run failed 3 times" >&2; exit 1; fi; \
           echo "eco run failed (attempt $attempt of 3); retrying in 30s" >&2; sleep 30; \
         done \
      && [ "$out" = "Hello World!" ] \
      && out=$(/tmp/eco-smoke/bin/eco run --optimize src/Cat.elm -- elm.json | head -1) \
      && [ "$out" = "{" ] \
      && sh /eco/test/scripts/report-bundle-sizes.sh /tmp/eco-smoke 0 0 \
      && echo "OK: eco run from the installed bundle"
     ```

     (Optimized mode, as every test build of the project; dev mode, `eco run`'s default, is
     05's tests. The retries are for package downloads, as in the `eco make` smoke above.)
     If 10 is GO, its step-7 block stays last in the `eco-builder` stage (10, step 7): every
     `RUN` this item adds to that stage goes before it.
   - `glibc-smoke` stage, after the install at `/opt/eco` (`:436-441`):

     ```dockerfile
     RUN test -x /opt/eco/bin/eco-run && cp -R /opt/eco/share/eco/examples/system /tmp/run-glibc \
      && cd /tmp/run-glibc && for attempt in 1 2 3; do \
           out=$(/opt/eco/bin/eco run --optimize src/Hello.elm) && break; \
           if [ "$attempt" -eq 3 ]; then echo "FATAL: eco run failed 3 times" >&2; exit 1; fi; \
           sleep 30; done \
      && [ "$out" = "Hello World!" ] && echo "OK: eco run on a glibc host"
     ```
   - Stage `eco-static` (`:381-382`): add `COPY --from=eco-builder
     /eco/build-static/runtime/src/codegen/eco-run /eco-run`.
5. `linux-aot.yml`, step "Verify fully-static eco binary" (`:498-516`; runs only in CI, **host**):
   after `docker cp "$id:/eco" ./eco` add `docker cp "$id:/eco-run" ./eco-run`; after the `eco`
   checks add

   ```sh
   needed=$(readelf -d ./eco-run | grep -c NEEDED || true)
   [ "$needed" -eq 0 ] || { echo "ERROR: eco-run is not fully static"; exit 1; }
   ./eco-run --version
   echo "OK: eco-run is a fully-static binary"
   ```
6. After the first green Docker build: set the two limits in the Dockerfile's
   `report-bundle-sizes.sh` call (D10 rule: 1.10 x the sizes that build printed, rounded up to the
   next MiB) in a commit of their own (its message in `/work/commit.txt` after a `---` line).
7. Record `eco-run`'s peak RSS on the compiler-sized program in the musl image, lazy and
   `--eager` (contract 3.7), with assertion mode and `nproc`, under "Measurements" (**host**,
   inside the `eco-builder` image of the build above, `docker run --rm -it <image id of
   eco-builder> sh`): `/usr/bin/time -f %M build-static/runtime/src/codegen/eco-run -O2 <compiler
   MLIR> -- --version`, then the same with `--eager`, the MLIR copied in from the dev tree's
   `build/compiler/build-kernel/bin/eco-compiler-boot.mlir` with `docker cp`. Without it: `not
   evaluated`.
8. Local check (this container): `cmake --preset build`, build `eco-run`;
   `nm build/runtime/src/codegen/eco-run | grep -c '__jit_debug_'` prints 2 (the symbols exist
   to be kept, in both worlds: `SelfExecutorProcessControl` pulls `JITLoaderGDB.cpp.o`, C5; if it
   prints 0, the Docker `cmp` above expects an empty list instead and D5's gdb support is
   reported missing). Not stripped outside Release.
9. **Host checks** (the user's machine with Docker; run once each, output to files):

   ```sh
   cd <eco checkout>
   docker buildx build --progress=plain -f docker/static-build.Dockerfile \
     --build-arg LLVM_IMAGE="$(scripts/deps.sh artifact alpine)" --build-arg ECO_VERSION=0.0.0-test \
     -t eco-static-13 . 2>&1 | tee /tmp/eco-run-13-docker.txt        # all stages, glibc-smoke last
   grep -E '^#[0-9]+ .*OK: (eco run|eco-run)' /tmp/eco-run-13-docker.txt
   grep -E '^#[0-9]+ .*LLVM assertions: ' /tmp/eco-run-13-docker.txt                # OFF (M31 U4)
   docker/build-dist.sh --progress=plain 2>&1 | tee /tmp/eco-run-13-dist.txt
   tar tzf dist/eco-*-x86_64-linux-musl.tar.gz | grep -c 'bin/eco-run$'               # 1
   unzip -l dist/eco-*-x86_64-linux-musl.zip | grep -c 'bin/eco-run$'                 # 1
   dpkg-deb -c dist/eco_*_amd64.deb | grep -c '/usr/local/bin/eco-run$'               # 1
   ```

   Expected: three `OK:` lines (static, installed bundle, glibc host), `LLVM assertions: OFF`
   (`ON` means the image predates the rebuild of M31 U4: rebuild it, 01 step 0, before a
   release), and three counts of 1.
   Then the bundle parity run that 06 leaves to this plan (06, Design 12 "Platforms" and
   "Contract changes", requirement 4 on later plans), on the user's go (it is Gate B2): extract the tar into `/tmp/eco-run-13-bundle` and run
   `ECO_RUN=/tmp/eco-run-13-bundle/bin/eco-run cmake --build build --target run-jit-run-e2e 2>&1 |
   tee /tmp/eco-run-13-bundle-parity.txt`, then `grep -E '^(FAIL|PASS)|passed|failed'` on it:
   06's totals with no new FAIL (06's Design 5 makes a Release `eco-run` comparable with the dev
   tree's executables).

### Step 12. macOS CI (**needs the user's Mac / macOS CI**)

File: `.github/workflows/mac-aot.yml`.

1. `:232` and `:404`: `--target eco eco-run`.
2. `:407-426`: the `file` (Mach-O arm64) and `codesign -dv ... | grep adhoc` checks for `eco-run`.
3. Bundle smoke (`:440-473`): copy `share/eco/examples/system` from the bundle, run
   `"$bundle/bin/eco" run --optimize src/Hello.elm`; stdout `Hello World!`, status 0.
4. `:475-505`: `eco-run` in the floor check and the `otool -L` loop.
5. `bundle-smoke` (`:595`): the same `eco run` Hello on the clean Mac (JIT memory without Xcode).
6. After the JIT suite (`:201-209`): `cmake --build build --target run-eco-run-tests 2>&1 | tee
   /tmp/eco-run-tests.txt` (Linux-only and JITLink-only cases skip). This verifies D6's macOS
   register names and the arm64 frame-record walk (`crash-null-all-fp`).

Item 6 runs on 09's macOS linker: JITLink after 09's step 6 on GO, RuntimeDyld otherwise; the
crash cases are linker-neutral.

Check (**the user's host**, which can push and run GitHub Actions; the workflow has
`workflow_dispatch`, `mac-aot.yml:44`): `gh workflow run mac-aot.yml --ref <branch>`, then
`gh run watch <run id>` and `gh run view <run id> --log > /tmp/eco-run-13-mac.txt`;
`grep -cE 'PASS eco-run/crash-null-all-fp|Hello World!' /tmp/eco-run-13-mac.txt` is at least 3
(the bundle smoke, the clean-Mac smoke and the test case), and the run is green.

### Step 13. Documentation

Files: `docs/eco-run.md` (new), `docs/options.md`, `docs/getting-started.md`, `Readme.md`,
`design_docs/distribution.md`, `guides/perf-profiling.md`, the 12 example sources of C12,
`THEORY.md`, `design_docs/theory/backend/backend.md`, `design_docs/theory/backend/native-drivers.md`,
`cmake/LLVMLibunwind.cmake`, `runtime/src/jit/EcoRunDriver.cpp` (`usageText()`).

1. `docs/eco-run.md`: D12's outline, every command as run in Steps 4-8.
2. `docs/options.md`: a `run` row in the commands table (`:66-77`), a `run` flags table (05's),
   a section "`eco-run`" listing index 3.2's options and D1's variables.
3. `docs/getting-started.md` (`:31-48`): after `./hello`, "Or compile and run in one step:
   `eco run src/Hello.elm`. Arguments for the program go after `--`: `eco run src/Cat.elm --
   README.md`." and a link to `eco-run.md`.
4. `Readme.md:75-82`: add `eco run src/Hello.elm   # compile and run in memory, no executable`.
5. Example headers: below each `eco make src/X.elm --output=x && ./x ARGS` line add
   `    or: eco run src/X.elm -- ARGS` (without `-- ARGS` when none); `WsClient.elm` gets
   `    or: eco run src/WsClient.elm`.
6. `design_docs/distribution.md`: `bin/eco-run` in the tree (`:31-33`); "`eco-run` must stay
   beside `eco`" under Installation; `eco run` hosts (Linux x86-64, macOS arm64; Windows x86-64
   unverified, with the known defect of D11 item 1) under Supported hosts.
7. `guides/perf-profiling.md`: a section "Profiling a program under `eco run`" pointing to the
   user page.
8. `THEORY.md:76`: replace "The JIT and AOT paths share all of this code and differ only in the
   final step, since ..." by: "`eco run` and `eco make` share all of this code: the same MLIR
   pipeline and the same backend routine. `eco make` lowers the whole module and links the
   objects into an executable; `eco run` keeps the optimised module in memory and lowers each
   function, with the functions certain to run with it, through the same backend routine the
   first time it is called, then starts the program with the same runtime start sequence, since
   two pipelines kept in step by hand would let programs built one way behave differently from
   programs built the other." (The objects are not the same files: `eco run`'s are renamed and
   reach each other through stubs, plans/eco-run-jit.md; `eco make`'s are unchanged by it.)
   `backend.md`: `:3` and `:28` name `eco run` as the JIT's product use and say it lowers lazily;
   the diagram node `:21` becomes `J[JIT: eco run, tests and tools]`; `:113` "the JIT registers
   them explicitly" becomes "the JIT resolves them from a table generated from the same
   archives"; `:149-150` gain `runtime/src/jit/EcoRunDriver.cpp`, the lazy engine's files under
   `runtime/src/jit/` (the list in 08's "Depends on / provides") and `JitTooling.cpp`.
   `native-drivers.md`: a paragraph on `eco-run` (one process per program; the module optimised
   up front; units lowered on first call by compile threads while the program waits; stubs and
   slots; one code slab; a stack-map section and tooling events per unit; `--eager`).
9. `cmake/LLVMLibunwind.cmake:35`, `:43`: "the JIT registers frames via RtlAddFunctionTable"
   becomes "JIT code registers no unwind data on Windows yet
   (plans/eco-run-jit-13-tooling-and-release.md D11)". `CMakeLists.txt:1371`: the comment says
   CPack strips `eco` only (`ld.lld` is installed with `install(PROGRAMS)`).
10. `usageText()`: append the `Environment:` block (D12).

Check (no build needed except `eco-run`):

```sh
cd /work && { grep -oE 'ECO_[A-Z0-9_]*[A-Z0-9]' docs/eco-run.md | sort -u | while read -r v; do
    grep -rqw "$v" runtime/src compiler/src elm-kernel-cpp eco-kernel-cpp system-kernel-cpp \
      experimental-kernel-cpp CMakeLists.txt || echo "missing: $v"; done
  build/runtime/src/codegen/eco-run --help | grep -c 'ECO_RUN_'
  export GUIDA_JS_PATH=$PWD/build/compiler/build-xhr/bin/guida.js
  node compiler/bin/index.js run --help 2>&1 | grep -oE -- '--[a-z][a-z-]*' \
    | sort -u | while read -r f; do grep -qF -- "$f" docs/eco-run.md || echo "undocumented: $f"; done
  build/runtime/src/codegen/eco-run --help | grep -oE -- '--[a-z][a-z-]*' \
    | sort -u | while read -r f; do grep -qF -- "$f" docs/eco-run.md || echo "undocumented eco-run: $f"; done
} 2>&1 | tee /tmp/eco-run-13-s13.txt
```

Expected: no `missing:` line (prefix mentions such as `ECO_GC_*` end in `_` and are not
matched; `ECO_JIT_LINKER` and `ECO_JIT_TLS` are on the page only in the worlds where they exist,
D12 item 11); the count is at least 5; no `undocumented:` or `undocumented eco-run:` line (every
flag `eco run --help` and `eco-run --help` print is on the page, `--eager` and `--jit-threads`
among them).

### Step 14. Invariants, index, every plan's status, checklist

1. `design_docs/invariants.csv`: append the two rows of "Invariants and documentation" (SYS_011,
   SYS_012, M1/M30; if an id is taken by then, the next free `SYS_` number, and this plan's text
   is updated to it).
2. `plans/eco-run-jit.md` (the index). It already carries this plan's contract (3.1 Windows, 3.3
   signals and 125, 3.7 differences and platform table, Part 4 row 13; rewritten 2026-12-15).
   Edit only:
   - front matter: `status: done` when D13's items 1-12 hold, else `status: partial` with
     `remaining:` naming the open checklist items; `updated: <date>`;
   - "Open decisions for the user": after each item the user has decided (2 malloc, 12 debugger
     default, 13 size limits, and the others as decided; 5 LLVM assertions and 6 Windows were
     decided on 2026-12-15, M31 U4 and U2), append `Decided <date>: <decision>.`;
   - "Known unverified": for each row that this plan's steps verified (macOS by Step 12, static
     musl by Step 11 item 9, `eco-run` binary size and bundle sizes by Step 11), append
     `verified <date> (13 step <n>)`, or `open` with the reason.
3. Every `plans/eco-run-jit-NN-*.md` front matter: `status` and `updated` from its state in the
   tree, per CLAUDE.md "Plans": `done`; `partial` with `remaining:` (09 on NO-GO or `not
   evaluated` keeps the text its step 8 wrote; 10 on NO-GO; 12 if a decision is open; any plan
   with an open host step); this plan `done`, or `partial` with the open checklist items in
   `remaining`.
4. D13's checklist: write each item's state (done, open, or not applicable with the reason) into
   a section "Checklist state" at the end of this plan.

Check:

```sh
cd /work && awk -F';' '/;EcoRunCrashReport;|;EcoRunReleaseBinary;/ { print $1, NF }' design_docs/invariants.csv
for f in plans/eco-run-jit.md plans/eco-run-jit-[0-9]*.md; do
  sed -n '2,3p' "$f" | tr '\n' ' '; echo "$f"; done | tee /tmp/eco-run-13-s14.txt
grep -c 'remaining:' plans/eco-run-jit-[0-9]*.md | grep -v ':0$'
```

Expected: two lines `SYS_011 6` and `SYS_012 6`; every plan line shows a `status:` and an
`updated:` of the landing date; every plan whose status is `partial` is listed by the last
command (it has a `remaining:`).

### Step 15. Commit message

Write to `/work/commit.txt` following `GITSTYLE.md`: an imperative subject of about 50-70
characters, a blank line, a body wrapped at 100 columns, one paragraph per logical change, present
tense, saying why. **No** `Co-Authored-By`, `Claude-Session`, "Generated with" or any other tool
or assistant attribution line. If `/work/commit.txt` already holds a message for other
uncommitted work, append this one after a line `---` and tell the user.

Subject: `Ship eco-run with crash reports, perf maps and its docs`. Paragraphs: the code map and
perf map on 09's listener interface, fed one object at a time from the lazy engine's compile
threads before a unit's slots are published, why the map grows without a lock and why
linker-neutral; in the GO world, jitdump and gdb
registration under JITLink with heap copies and why not LLVM's plugin (in the RuntimeDyld world,
the warning instead); the crash reporter, its two install points, why it never chains to itself,
why it always ends by the signal, how it steps over stubs and the resolver, and the compile-thread
hooks that name the function being lowered; the version unification and the report's percentage base;
the release strip with the kept symbols and the install rules; the Docker and CI checks and the
size report; the documentation, the two invariant rows, the index and plan statuses; `eco-run.exe`
in the Windows zip and its CI smoke (unverified), with the known GC-walk defect documented
(M31 U2).

Check: `grep -ciE 'co-authored-by|claude-session|generated with' /work/commit.txt` prints 0.

## Tests

All automatic tests are Step 8's cases in `test/eco-run/run-eco-run-tests.sh` (`run-eco-run-tests`,
in `full`; which cases run in which world is in Step 8's table) and the CI checks of Steps 11-12.
This plan adds no C++ unit test: the code map's reader and writer are exercised by `perf-map` and
the `crash-*` cases, and 09's `JitObjectEvents` suite covers the listener feed (Step 3). Run alone:

```sh
cd /work && cmake --build build --target run-eco-run-tests 2>&1 | tee /tmp/eco-run-13-tests.txt
grep -E '^(FAIL|SKIP) eco-run/' /tmp/eco-run-13-tests.txt; grep -c '^PASS eco-run/' /tmp/eco-run-13-tests.txt
```

Negative cases: `perf-map-off` (no map without the switch), `crash-report-off` (no report with
`=0`, same status), `crash-no-llvm-handler` (no LLVM dump), `gdb-names-off` (GO), and
`jitdump-rtdyld-warns` (RuntimeDyld). Lazy cases (Linux x86-64; skipped on eager platforms):
`perf-map-lazy` (map lines of units lowered during the run), `crash-null-stubs` (walk through
stubs), `crash-in-resolver` and `crash-compile-thread` (gdb), `lazy-platform-line`; and
`crash-null-eager` on every platform.

Manual (once, when Steps 4-5 land; results noted under "Measurements"; perf needs `sudo -n`
here; `B=build/eco-system-examples/Bench.mlir`, from the `eco-system-examples` target):

```sh
cd /work && R=build/runtime/src/codegen/eco-run; B=build/eco-system-examples/Bench.mlir
sudo -n perf record -g -o /tmp/eco-perf.data -- env ECO_RUN_PERF_MAP=1 $R -O2 $B -- fib 2>&1 | tee /tmp/eco-run-13-perf.txt
sudo -n perf report -i /tmp/eco-perf.data --stdio --no-children --sort sym | head -20   # __eco_body.<Elm name>, not addresses
# GO world only:
sudo -n env JITDUMPDIR=/tmp/eco-jd ECO_RUN_JITDUMP=1 perf record -k 1 -g -o /tmp/jd.data -- $R -O2 $B -- fib
sudo -n perf inject --jit -i /tmp/jd.data -o /tmp/jd.jit.data
sudo -n perf report -i /tmp/jd.jit.data --stdio --no-children --sort sym | head -20     # __eco_body.<Elm name>
```

Suites that must stay green after every step: `full` (Gate A, on the user's go), in particular
03's `run-eco-run-tests`, `run-driver-cli-tests` (`eco-boot-native`'s report unchanged), 11's
`check-run-cache-env.py` (no table edit needed: D1), 06's quick leg; and, after Steps 4 and 7
(they touch `eco-run`'s start and linking), the M8 list, one binary at a time:
`build/test/test 2>&1 | tee /tmp/eco-run-13-test.txt`, `build/test/stress-test 2>&1 | tee
/tmp/eco-run-13-stress.txt`, `ECO_HEAP_CONFIG=/work/test/support/heap-tiny-nursery.json
build/test/stress-test 2>&1 | tee /tmp/eco-run-13-tiny.txt` (totals as recorded by the last plan
before this one).

## Acceptance criteria

- [ ] `eco-run --version | head -1` equals `eco-run ` + the `userFacing` string `eco --version`
      prints, from one configure (Step 1); the Docker smoke compares the installed pair.
- [ ] The lowering report is printed at exit; every summary or total row (`eco-run: ` prefix,
      or 01's list) is out of the stderr table's percentage base and shows `-`, lazy and
      `--eager`; CSV unchanged; no new phase name (Step 2's check).
- [ ] Step 3: 09's listener interface present and `JitObjectEvents` green; no copy of it here.
- [ ] `ECO_RUN_PERF_MAP=1` writes the map with `eco_main` (stub) and `__eco_body.eco_main` in both
      worlds, and lines for units lowered during a lazy run (`perf-map-lazy`); none without it.
- [ ] The crash report walks through stubs (`crash-null-stubs`) and the resolver
      (`crash-in-resolver`), lazy and `--eager` (`crash-null-eager`); a crash on a compile
      thread names the function being lowered (`crash-compile-thread`).
- [ ] The compile-thread hooks are in 09's `EcoJITTypes.h` and 08's compile threads call them;
      `run-eco-run-tests` totals unchanged with the report off (Step 7 item 5).
- [ ] GO world: jitdump file with `DTiJ`; gdb names `Crash_null`, and `??` with
      `ECO_RUN_DEBUGGER=0`; Step 6's numbers recorded and the default set by its rule (or `not
      evaluated`). RuntimeDyld (either world, where it exists): the warning, status unchanged.
- [ ] A guest SIGSEGV prints the report with `[jit]` frames and ends by SIGSEGV, as natively
      (`crash-null-native-parity`); with `ECO_GC_STATS` the statistics follow; a sent
      `kill -SEGV` ends the same way; no LLVM stack dump; a Release build (no statistics
      handler) also ends by the signal (no self-chaining, D6 "Installing").
- [ ] Overflow reported as `stack overflow`, status equal to the native one.
- [ ] 06's runner and process script give `eco-run` `ECO_RUN_CRASH_REPORT=0` (Step 9).
- [ ] Release `eco-run`: no `NEEDED` (musl); exactly the two `__jit_debug_*` symbols; same
      `<jemalloc>` class as `eco`; installed with `install(PROGRAMS)`.
- [ ] `bin/eco-run` in the musl tar, zip, deb and macOS tgz; `bin\eco-run.exe` in the Windows zip
      (Step 10; recorded unverified without a Windows CI run).
- [ ] Docker log has the three `OK:` lines of Step 11 item 9; the `mac-aot` run shows `eco run`
      in the bundle smoke and on the clean Mac and `PASS eco-run/crash-null-all-fp`.
- [ ] The bundle parity run (`ECO_RUN=<bundle>/bin/eco-run`, `run-jit-run-e2e`) green on the
      user's go.
- [ ] Sizes reported, limits set per D10.
- [ ] Windows: 05's option (default ON) and refusal present (Step 10); `win-aot.yml` builds,
      checks and smoke-tests `eco-run.exe` (Step 10, needs a Windows CI run: unverified); the
      user page has the Windows warning and D11's gap list starts with the known defect; nothing
      of this plan gates Windows.
- [ ] `docs/eco-run.md` with D12's sections (lazy lowering, `--eager`, `--jit-threads`,
      `ECO_JIT_UNIT_MAX_OPS`, `ECO_JIT_EAGER` and the M33c platform rule among them) and the other
      D12 edits in; Step 13's check prints no `missing:` and no `undocumented` line.
- [ ] Rows SYS_011 `EcoRunCrashReport` and SYS_012 `EcoRunReleaseBinary` added with 6 fields;
      index and every plan's front matter updated; checklist state recorded.
- [ ] `/work/commit.txt` written.

## Invariants and documentation

Read before coding: HEAP_020 (stack-map roots: the crash reporter only reads stack memory),
HEAP_082 (heap configuration passes through unchanged), SYS_007 `SpawnNotFork`, SYS_009
`EcoRunHostContract` (03), SYS_010 `ExecHandOver` (05), CGEN_102 `JitSymbolResolution` (the
tooling library stays out of every link order), JITC_001..003 `JitCache` (run-only variables),
HEAP_101 `JitFrameWalk` (14: the crash walk is separate and reads only `[sp, hi)`), CGEN_106
`JitLazyUnits` and HEAP_102 `JitLazyResolve` (08: stubs, slots, publication order, no GC in the
resolver; the hooks of Step 7 item 5 run inside that order and must not break it), and 09's
`JitLinkLayer` if GO. No codegen changes, so no CGEN_* or REP_* row changes.

Rows to add (ids from the master, M1/M30: SYS_011 and SYS_012, free in `invariants.csv` on
2026-12-15; descriptions contain no `;`, so each row has the file's six fields
`id;phase;category;status;description;source`):

```
SYS_011;Runtime;EcoRunCrashReport;enforced;ECO-RUN CRASH REPORT (plans/eco-run-jit-13-tooling-and-release.md D6). eco-run installs its fatal-signal handler for SIGSEGV SIGBUS SIGILL SIGFPE SIGABRT (and SIGTRAP on arm64) twice: after its command line is parsed and again right after eco::installExitStatistics, keeping the action found there as the previous one unless it is the reporter itself (so it never chains to itself in builds without GC statistics). The handler first restores the previous action and raises the signal again (pending until it returns), so the process always ends by the same signal, before and after the guest starts, with the same statistics output as a native executable, and 125 is never used for a signal. It is async-signal-safe: it saves and restores errno and calls only sigaction, raise and write, reads the never-freed JIT code map (eco::run::findJitCode) and the runtime index, and walks frame records reading only words in [sp, hi) of a stack registered in advance (main, program and JIT compile threads), taking the caller from the word at sp when the fault is in a lazy-engine stub or at a function's first byte, so stubs, which have no frame, and the resolver trampoline, which builds a standard frame record, are stepped through. A crash on a compile thread is reported as an internal error naming the function being lowered. The JIT code map grows while the program runs (one segment per object, published before the object's slots) and is read without a lock. The report is a declared difference from a native executable, on by default and off with ECO_RUN_CRASH_REPORT=0, which the parity gate sets. eco-run never installs LLVM's signal handlers (no llvm::InitLLVM, PrintStackTraceOnErrorSignal or RemoveFileOnSignal). Pinned by test/eco-run/run-eco-run-tests.sh crash-null, crash-null-native-parity, crash-null-stubs, crash-in-resolver, crash-compile-thread, crash-sent-signal, crash-overflow, crash-report-off, crash-no-llvm-handler.;runtime/src/jit/JitCrashReport.cpp, runtime/src/jit/JitCodeMap.cpp, runtime/src/jit/EcoRunDriver.cpp
SYS_012;Runtime;EcoRunReleaseBinary;enforced;ECO-RUN IN THE BUNDLES (plans/eco-run-jit-13-tooling-and-release.md D10). bin/eco-run is installed beside bin/eco (install(PROGRAMS), so CPack does not strip it) in the static musl tar, zip and deb and the macOS bundle, and bin/eco-run.exe beside bin/eco.exe in the Windows zip (unverified, master ruling M31 U2). It links the same malloc and memory functions as eco in each flavour (master ruling M17: glibc malloc on glibc builds, jemalloc in the static musl bundle, eco_link_musl_memfuncs_and_allocator), a deliberate difference from a native user executable. The Linux release binary is stripped with --strip-all except __jit_debug_register_code and __jit_debug_descriptor, which gdb needs to find JIT code. JIT debugger copies of objects are heap memory, never the code slab. Pinned by docker/static-build.Dockerfile (NEEDED, symbol, allocator, version and eco run checks), .github/workflows/mac-aot.yml and .github/workflows/win-aot.yml.;runtime/src/jit/EcoRun.cmake, compiler/CMakeLists.txt, docker/static-build.Dockerfile
```

Check before appending: `awk -F';' '{ print NF }' <the two lines>` prints `6` twice.

Documents: D12 and Step 13; comments in `EcoRun.cmake`, `JitCrashReport.h`, `JitCodeMap.h`,
`JitDebugRegistration.h`, `cmake/LLVMLibunwind.cmake`, `CMakeLists.txt:1371`.

## Risks and fallbacks

| risk | how it shows | what to do |
|---|---|---|
| JITLink is slow for compiler-sized programs (C5; with assertions until the rebuild of M31 U4) | 09 NO-GO, or a large link phase per unit or for the stub object | not this plan's: 09's step 0 on the rebuilt LLVM decides; 13 works in both worlds |
| 08's resolver trampoline has no frame record, or the lazy entry pushes the index (R1/R2 false) | Step 0 item 2; `crash-in-resolver` loses the JIT caller | Step 7 item 6 adds the record (and moves the index to a register); 08's resolver tests must stay green |
| gdb slows down with thousands of registrations (one per unit, each a stop in `__jit_debug_register_code`) | a lazy run under gdb is slow | registration is off unless a debugger is attached or `ECO_RUN_DEBUGGER=1` (D5); Step 6 measures `eco-run`'s side with `--eager`; documented on the user page |
| more than 62 compile threads (`--jit-threads` above the slots) | a crash on an unregistered compile thread has frame 0 only and no function name | by design: 08 caps the default at 8; the slot count is one constant |
| 01 names summary or total rows without the `eco-run: ` prefix | percentages shrink (Step 2's check fails) | `isSummaryPhase` lists 01's names (D8) |
| a crash between a unit's link and its listener call | the frame shows `??` | the listener runs inside the link, before the slots are released (M33f), so the mutator cannot reach that code before it is mapped; only a compile-thread crash inside the link itself is affected, and that report names the function |
| `crash_null.mlir` rejected by the pipeline | Step 8.1 check | use `DeepRecursionRun` (Step 8.1) |
| a crash on an unregistered thread | report has frame 0 only | by design (R13-6, "The handler"); the signal is still right |
| the frame chain passes through runtime C++ that uses `rbp` as a general register | walk stops early | bounded by `[sp, hi)`, cannot fault; `-DECO_FRAME_POINTERS=ON` for full chains |
| gdb ignores objects whose `sh_addr` is 0 for some sections | data symbols misplaced in gdb | functions are named (unique `.text.<name>` sections); acceptable |
| `TracerPid` auto-detection misses `gdb -p` | no names after attach | documented: `ECO_RUN_DEBUGGER=1` |
| perf ignores a map owned by another user | addresses | documented: same user or `perf report -f` |
| macOS arm64 frame records or ucontext names differ | Step 12's `crash-null-all-fp` fails | fix the register names; worst case frame 0 only on macOS |
| hardened runtime later blocks JIT memory | `eco run` fails after notarisation work | the entitlement of D10 |
| jemalloc in `eco-run` (M17) not confirmed by the user | index open decision 2 | switching is one line in 03's function call (`ECO_MUSL_ECO_ALLOCATOR`-like argument) |
| an earlier plan did not land what this plan verifies (09's listener types, 05's Windows switch and refusal) | Step 0, 3 or 10 check | stop and report which plan is incomplete; this plan carries none of that code |
| `eco-run.exe` does not build or start on Windows (no Windows host here) | Step 10's CI steps fail | report with the log; the Windows bundle may ship without `eco-run.exe` only by the user's decision (M31 U2 puts it in the bundle) |
| the known Windows GC-walk defect (D11 item 1) corrupts a user's program | a crash or wrong output under `eco run` on Windows only | documented on the user page with the warning and in the release notes; fixing it is outside the series unless the user adds it |
| 14's tools missing in the Alpine builder | Step 11 item 4's `RUN` fails | add the Alpine package it names |
| a Release `eco-run` re-delivers a signal forever | hang after a crash (no statistics handler) | prevented by D6's self-check; check once by hand on a `release`-preset build: `eco-run -O0 test/eco-run/mlir/crash_null.mlir; echo $?` prints 139 |

## Contract changes

None of this plan's own. The index carries this plan's contract: 3.1 (Windows: M25, M31 U2),
3.3 (a fatal signal ends `eco-run` by that signal, M24; 125 for a mid-run unit failure, M33g),
3.7 (the crash report and the other differences, the platform table, lazy on Linux x86-64 only,
M33c), 3.8 (`--eager`, `--jit-threads`, `ECO_JIT_EAGER`, `ECO_JIT_UNIT_MAX_OPS`, documented
here). 06's runs get the report off from Step 9.

Names this plan adds (for index section 3.5): `eco::jit::CompileThreadHooks` (in 09's
`EcoJITTypes.h`) and the field `compileThreadHooks` on the options of 08's engine;
`eco::run::CrashThreadKind`, `prepareCrashReporterThread(CrashThreadKind)`,
`noteCrashReporterLowering`, `findJitCode`, `publishCodeSegment`, `retireCodeSegment`,
`JitCodeRange` with `flags`, `kJitCodeNoFrame`, `kFramedStubObjectSymbols`, `ToolingOptions`,
`crashReporterHooks()`; the variables `ECO_RUN_PERF_MAP`, `ECO_RUN_JITDUMP`, `ECO_RUN_DEBUGGER`,
`ECO_RUN_CRASH_REPORT`; invariant rows SYS_011 `EcoRunCrashReport` and SYS_012
`EcoRunReleaseBinary`.

What this plan assumes of other plans (each checked by the step named):

- **08** (Step 0 item 2-4, Step 3): the engine calls `objectListeners` once per linked object
  (stub object, data unit, each unit, fresh or from 11's cache) on the compile thread, after the
  link and before the unit's slots are released (M33f), and never frees a unit; JITLink
  `linkPlugins` (GO) act on every graph; symbol names and the program index's function names
  live for the whole run; the stub object is the one object that defines `__eco_slot.` symbols;
  the stub object and data unit link through the same `addObject` path as units; the resolver
  trampoline meets R1 and R2 (else Step 7 item 6 changes it); compile threads run one function
  with a clear place to call the hooks (Step 7 item 5 edits it); the smallest
  `ECO_JIT_UNIT_MAX_OPS` value makes every function its own unit.
- **01**: the lazy totals of contract section 4, row 01, as report rows or lines; summary and total
  rows start with `eco-run: ` (else `isSummaryPhase` lists them, D8); 01's names are the ones the
  user page uses.
- **03**: the report printed at exit; the engine set-up and `engineOptions` as named here;
  `usageText()` lists `--eager` and `--jit-threads` (this plan adds the `Environment:` lines);
  `eco-run: lazy: off (platform)` printed with `--verbose` on eager platforms.
- **04**: `eco_jit_resolve` in `kArchiveSymbols` (Step 0 item 5).
- **06**: the smallest-unit leg's `ECO_JIT_UNIT_MAX_OPS` value, used as `UMIN` (Step 8).
- **09**: `JitObjectListener` and `EcoJITTypes.h` as in its step 0.7, extended by Step 7 item 5.

The edits of 03's, 06's, 08's, 09's and 11's files (Steps 1, 2, 4, 5, 7, 9, 11) add one struct
and one field (above) and change no other name or interface any plan uses.

## Open questions for the master

1. **The resolver's frame record.** This plan needs 08's resolver trampoline to build a standard
   frame record and to leave the caller's return address at `sp` (R1, R2, D6). If 08's plan can
   state both, Step 7 item 6 falls away; otherwise this plan edits 08's trampoline (M29). The
   master may prefer to put the rule into 08 (one line under its resolver design) so that 13
   only verifies it.
2. **Debugger default under lazy lowering.** With "auto" (the default unless Step 6's rule says
   otherwise), a lazy run under gdb registers each unit as it is lowered, so gdb stops once per
   unit. Step 6 measures `eco-run`'s own cost; gdb's per-registration cost is not measured here.
   If the user finds lazy runs under gdb too slow, `--eager` under gdb is the documented
   workaround (index open decision 12 still applies).

User decisions this plan depends on are the index's open decisions 2 (M17 malloc), 12 (debugger
default, set by Step 6's rule unless the user overrules) and 13 (bundle size limits, set by D10's
rule). Open decision 5 (LLVM assertions) is decided: M31 U4. gdb names on RuntimeDyld stay out
(M28, M30).

## Measurements

(Filled in by Steps 0, 6 and 11: the world and the lazy engine's facts with `path:line` (Step 0),
debugger overhead with `--eager` (Step 6), `eco-run` RSS in the musl image lazy and `--eager`,
bundle sizes (Step 11), each with `llvm-config --assertion-mode` and `nproc`.)
