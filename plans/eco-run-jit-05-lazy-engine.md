---
status: partial
updated: 2026-12-16
remaining: "acceptance 6 at -O2: eager JIT code on bench/ep is 1.245 x AOT (bar 1.10; -O0 passes at 1.095 after the levers round); the residual is 12's TLS call form (13.2 points), 08's GC-walk FDE search (about 3.7) and 11's direct runtime calls (about 1); the full gate (check, full, ECO_HEAP_VALIDATE) on the user's go; the compiler rows of step 13.7 (bootstrap); the Mac step (arm64 stubs and resolver written, unverified)"
---

# `eco run` JIT 05: the lazy engine

Part of the series indexed in `plans/eco-run-jit.md`. Contract: `CONTRACT-LAZY.md` section 3 is
this plan's specification. Master rulings applied: M33a-M33k (lazy lowering) as amended by M34
(speculation is plan 06, right after 05; order 01, 02, 03, 04, 05, 06, 07, 08, 09, 10, 11, 12,
13, 14, 15), M19 (one code slab),
M21 and M28 (linker-neutral interfaces), M2 and M3 (04's stack map API), M1 (invariant ids), M23
(environment names), M29 (requirements only on later plans), M30 (`ECO_RUNNER_FLAGS`), M31 U2 and
U4 (Windows unverified; rows carry the LLVM assertion mode).

**Changes in the lazy rewrite.** This file replaces `eco-run-jit-08-objects-in-memory.md`. That
plan lowered the whole program into objects before `main` and linked them. This one keeps its
object flavour (CGEN_103), its code slab (M19), its RuntimeDyld facts, its loader for `EcoRunner`
and `ecoc -emit=jit` and its acceptance discipline, and adds what M32 U8 asks for: functions are
lowered in units on first call, behind stubs, by compile threads, while the mutator waits in a
resolver. The eager mode (`--eager`) lowers every unit before `main`, with the same objects.

**Revision after review (2026-12-15).** After `reviews/08-lazy.md` and M34: a full slab fails one
unit instead of aborting (Design 9); the library reorganisation is its own early step, and every
step builds and keeps the suites green; `finishForExit` meets 07's exit contract; acceptance
bounds the cost of laziness on Bench; the stub block's unwind bytes are given in full; one ORC
`ResourceTracker` per link; 03's per-unit check is kept; the fault-injection variable is gone and
`jit_lazy_late_failure.mlir` is the late-failure control; functions the resolver cannot serve go
into pinned units; 05 stays non-speculative but its scheduler takes 06's work later; names follow
01, 07, 13, 14, 15 and 06.

## Goal

Build the first engine that `eco-run` will have (M33b): a JIT that

1. parses the program's MLIR and runs the whole-program MLIR pipeline once, closed world, up front;
2. keeps the LLVM-dialect module alive, read-only, for the whole run;
3. cuts it into **units** (a function plus the callees certain to run when it runs), computed up
   front and deterministically;
4. links a **stub block** (one stub per function) and a **data unit** (every global) before `main`;
5. lowers a unit only when one of its functions is first called, on a compile thread, with the
   same eco backend, optimiser, pinned target and object flavour as the AOT partition worker;
6. links the unit into the running process on RuntimeDyld, inside the code slab, publishes it in
   the order M33f fixes, and lets the mutator continue;
7. never lets a collection start while the mutator waits for a unit (M33e);
8. leaves AOT output unchanged byte for byte (M33j).

It is built and proven inside today's hosts: `EcoRunner` (the JIT E2E suite in `build/test/test`,
and `build/test/stress-test`) and `ecoc -emit=jit`. It does not depend on 07, 10 or 08.

## Depends on / provides

**Depends on** (all land before 05, M34 order 01, 02, 03, 04, 05):

| plan | what this plan uses | assumption if the landed text differs |
|---|---|---|
| 01 | `local-dev/bench-run-history/bin/startup.py`, `compare.py rules` (LZ-S, LZ-L), engines `aot` and `ecoc-jit`, probes `hello/run`, `bench/list`, `bench/ep1`, `bench/ep`; `LoweringStats::timelineMark`; the phase name `JIT link + load` | step 13 says what to measure without them |
| 02 | `eco::runProgram`, `eco::ProgramHooks` (`installStackMap`, `initGlobals`, `callMain`, ...), `eco::initProgramProcess`, `EcoRunner::Options::programThread`, `kProgramStackSize` | 05 rewrites the hook bodies of `EcoRunner` and `ecoc` (02 says so) |
| 03 | `eco::registerRuntimeSymbols(EcoJIT&)`, the generated table (`EcoJitSymbols`), the third group `kEngineSymbols` (declared in `JitSymbolTable.h`, defined empty by 03 in `runtime/src/jit/JitEngineSymbols.cpp`, compiled beside `RuntimeSymbols.cpp`; 05 fills it, M35e), `EcoJIT::initialize()` public, `echoSessionErrors`, `appendSessionErrors(std::string &, size_t from)` and `sessionErrorCount()`, the empty process-symbols JITDylib, `eco::externalDeclarationNames`, `eco::collectExternalNames` (header-only `runtime/src/jit/JitExternalNames.h`) | 05 runs the up-front check and the per-unit check (Design 5, 11) |
| 04 | `Elm::StackMap::addSection(data, size, Ownership::Borrow, loadBase, error) -> SectionId`, `removeSection`, `removeSections(ids, count)` (one call at engine teardown), `numSections`, `verifySections`; `addSection` thread-safe while the mutator runs; snapshots in two levels (`base` and `recent`) | step 13.8 measures the snapshot cost under many units |

**Provides** (names marked "new" are created here):

| thing | name | used by |
|---|---|---|
| unit plan, program index (new) | `runtime/src/codegen/EcoUnitPlan.{h,cpp}`: `eco::UnitPlan`, `eco::ProgramIndex`, `eco::IndexedFunction`, `eco::buildUnitPlan`, `eco::unitMaxOpsFromEnvironment`, `eco::kDefaultUnitMaxOps` | 13 (key), 14 (measurement), 06 |
| unit extraction (new) | `EcoSplit.h`: `eco::SplitFacts`, `eco::buildSplitFacts`, `eco::UnitModuleSpec`, `eco::cloneUnitModule` | the engine; 13 |
| unit lowering (new) | `runtime/src/codegen/EcoUnitLowering.{h,cpp}`: `eco::UnitRequest`, `eco::lowerUnitModule`, `eco::LoweredUnit`, `eco::GcLeafLedger`, `eco::unitCodegenOptions()` | the engine; 12, 13, 06 |
| object flavour, errors | `runtime/src/codegen/EcoObjectLowering.h`: `eco::ObjectFlavour { Linker, Jit }`, `eco::ObjectLoweringOptions`, `eco::LoweringStage`, `eco::LoweringError` | 07, 11, 12, 13 |
| flavour fields | `EcoBackendJob::inlineTls`, `EcoBackendJob::objectBuffer`, `EcoBackendJob::lazyUnit`, `EcoObjectCodegenOptions::dwarfUnwindAlways` | 12, 06 |
| pipeline helpers (moved here from 07, Contract changes) | `eco::closedWorldPipelineOptions()`, `eco::runEcoToLLVMPipeline(...)` in `EcoPipeline.h` | 07 |
| code slab | `runtime/src/jit/CodeSlab.{h,cpp}`: `eco::jit::CodeSlab` | 11, 15, 08 |
| stub block (new) | `runtime/src/jit/EcoStubBlock.{h,cpp}`: `eco::jit::StubBlock` (reported to listeners as the stub object `<eco stub object>`) | 11, 15, 08 |
| resolver (new) | `runtime/src/jit/EcoJitResolver.cpp`: `__eco_jit_resolver` (assembly), `extern "C" void *eco_jit_resolve(uint32_t)`, the end label `__eco_jit_resolver_end` (08); 05 fills 03's `kEngineSymbols` in `runtime/src/jit/JitEngineSymbols.cpp` (03 creates it empty) | 03, 15, 08 |
| scheduler (new) | `runtime/src/jit/EcoUnitScheduler.{h,cpp}`: `eco::jit::UnitScheduler`, `UnitState`, `WorkKind`, `LazyTotals`, `kDefaultJitThreadsCap`, `kMaxJitThreads` | the engine; 07, 06 |
| lazy engine (new) | `runtime/src/jit/EcoLazyEngine.{h,cpp}`: `eco::jit::LazyEngine` (`buildUnitModule`, `buildDataUnitModule`, `linkAndPublish`, `stackMapsComplete`, `finishForExit`, `jit()`), `LazyEngineOptions` (with `unitCache`), `LateFailure`, `LinkLeftNoTrace` (13's), `currentLoweringFunction()` | loader; 07, 13, 14, 15, 06 |
| loader | `runtime/src/jit/EcoProgramLoader.{h,cpp}`, CMake `EcoProgramLoader`: `eco::jit::loadProgram`, `LoadOptions` (`optLevel`, `jitThreads`, `eager`, `closedWorld`, `lateFailure`, `compileThreadHooks`, `unitCache`, ...), `LinkedProgram` (`engine`, `entry`, `initGlobals`, `lazy`, `compileThreads`, `pinnedUnits`, `lazyTotals()`, `stackMapsComplete()`, `finishForExit()`), `objectLoweringOptionsFor`, `applyLoadFlags`, `lazyUnsupportedReason` (new) | 07, 12, 13, 15, 06 |
| object engine | `EcoJIT::create(const EcoJITOptions &)`, `linkObject`, `announceObject`, `lookupAll`, `defineAbsolute`, `expectExternalNames`, `checkUnitSymbols`, `codeSlab`, `codeSlabRange`, `stackMapSectionCount`; `EcoJITOptions::{codeSlabBytes, stackMap, objectListeners}` | 11 implements the same interface |
| linker-neutral types (M28, first user) | `runtime/src/jit/EcoJITTypes.h` (new here; 11's file name): `eco::jit::JitSymbol`, `JitObject`, `JitObjectListener`, `ObjectRecord` (the per-object link record, for 11's `EcoJITLink.h`), `CompileThreadHooks` (15's shape) | 11, 15, 06 |
| unit object dump tool | `eco-native-lower-check` (`EXCLUDE_FROM_ALL`): a dump and inspection tool for unit, data and stub objects | 12, 15 |
| unit log | `ECO_RUN_UNIT_LOG=<prefix>`: `<prefix>.{functions,plan,events,code,objects}.csv` (Design 18) | 14, 06 |
| EcoRunner levels | `EcoRunner::Options::{optLevel, jitThreads, eager}` (replace `enableOpt`) | 10 |
| environment | `ECO_JIT_UNIT_MAX_OPS`, `ECO_JIT_EAGER`, `ECO_RUN_CODE_SLAB_MB`, `ECO_RUNNER_FLAGS`, `ECO_RUN_UNIT_LOG` (new) | 07, 10, 13, 14, 15 |
| tests | RUN harness `not --status=<n>` (new); fixture `test/codegen/jit_lazy_late_failure.mlir` (the M33g control, reused by 07 and 10); target `jit-scheduler-tsan` (new) | 07, 10 |
| invariant rows | CGEN_103 `ObjectFlavour`, CGEN_106 `JitLazyUnits`, HEAP_102 `JitLazyResolve` | everyone |

## Current state (verified 2026-12-15)

Line numbers are today's tree, before 01, 02, 03 and 04 land. Where those plans change a file, the
step that touches it says so.

### 1. Today's JIT

- `runtime/src/jit/EcoJIT.{h,cpp}` (217 and 504 lines) is IR-based: `EcoJIT::create(mlir::Operation
  *op, const EcoJITOptions &)` (`EcoJIT.h:138-139`) translates the module, adds `_mlir_` packed
  wrappers (`packFunctionArguments`, `EcoJIT.cpp:285-333`), runs `EcoJITOptions::transformer`
  (`EcoJIT.h:90-105`) and hands one module to an `LLJIT` over `RTDyldObjectLinkingLayer`. One
  `EcoSectionMemoryManager` per object registers each FDE with `__register_frame`
  (`EcoJIT.cpp:146-203`; Windows registers nothing, `:49-54`; Apple FDE fix `:56-134`). A
  `StackMapListener` copies `.llvm_stackmaps` out of loaded memory (`EcoJIT.cpp:251-265`) into
  `StackMapData` (`EcoJIT.h:62-81`), read through `getStackMapData` (`EcoJIT.h:188`). Apple forces
  DWARF unwind (`EcoJIT.cpp:376-377`). A `DynamicLibrarySearchGenerator` searches the process
  (`EcoJIT.cpp:443-447`). Interface: `lookup` (`EcoJIT.h:147`), `lookupPacked` (`:155`),
  `invokePacked` (`:165`), `registerSymbols` (`:173`), `setupTargetTripleAndDataLayout` (`:179`).
- `EcoRunner` (`runtime/src/codegen/EcoRunner.cpp`) parses, runs the **open-world** pipeline
  (`runPipeline`, `:199`), and in `executeJIT` (`:211`) builds a `JITInvokePacked` job as the
  transformer (`:221-225`), sets `jitCodeGenOptLevel` (`:232`), registers symbols (`:243`), runs
  `__eco_init_globals` (`:262`) before installing the stack map (`:274-278`; 02 fixes the order),
  and calls `invokePacked("main")` (`:293`). `Options` has `enableOpt` and `captureOutput`
  (`EcoRunner.hpp:108-110`).
- `ecoc -emit=jit` (`ecoc.cpp:388`, `runJIT`) does the same with its own job (`:399`), prints
  `main() returned: ` (`:468`) and `Stack map: <n> bytes` (`:472`), and refuses
  `--exe-reachability` with `-emit=jit` (`ecoc.cpp:188-193`, `:265-273`; fixture
  `test/codegen/reach_jit_rejected.mlir`). 249 of the 396 files in `test/codegen/` run
  `-emit=jit` (grep, 2026-12-15).
- CMake: `EcoJIT.cpp`, `EcoBackend.cpp`, `EcoPipeline.cpp`, `LoweringStats.cpp` and
  `RuntimeSymbols.cpp` are compiled into `ecoc` (`runtime/src/codegen/CMakeLists.txt:405-411`) and
  into `EcoRunner` (`:520-526`) separately. `EcoSplit.cpp` is only in `EcoNativeDriverStatic`
  (`:797-803`). The top-level project has languages C and CXX only (`CMakeLists.txt:11`).
- The test harness runs each E2E program in a child process with `captureOutput = false`
  (`test/ElmE2ETestBase.hpp:1216-1218`, then `runner.runFile`).
- `test` links `EcoRunner` inside a whole-archive group (`test/CMakeLists.txt:314-324`) and does not
  link `EcoNativeDriverStatic`; the weak stand-ins of `runtime/src/codegen/eco_native_stub.cpp`
  replace the native driver's `eco_native_*` functions, which
  `test/eco-kernel/src/NativeDriverEmptyBytesTest.elm` runs against (`test/CMakeLists.txt:268-275`).
- The codegen RUN harness checks only status zero, non-zero and crash
  (`test/codegen/CodegenIsolatedTest.hpp:13-14`); no status number can be asserted today.

### 2. EcoSplit and the partition worker (what a unit reuses)

- `buildPartitions` (`EcoSplit.cpp:341-808`) builds the symbol graph (`symgraph::build`, `:346`;
  `Passes/EcoSymbolGraph.h:121`, which reads the IR without changing it), costs functions by op
  count (`:349-362`), assigns owners by LPT (`:370-398`), puts each global at the owner of its first
  referrer (`:399-412`), marks solo callees (`:418-460`), gives each partition roles (1 owned, 2
  import copy, 3 declaration, `:463`), computes the `$cap` and leaf import closure (`:530-560`),
  declarations (`:564-578`), exports (`:582-589`) and address-taken flags (`:592-598`).
  Partitions are built in parallel (`:637-725`): copies are cloned `AvailableExternally` and
  fact-checked (`capFacts`, `:130-151`; check `:661-665`), declarations are
  `cloneWithoutRegions`, External, **Default** visibility (`:666-682`; globals lose their value).
  Owned definitions are then **moved** out of the source module, serially (`:727-748`).
- `lowerMlirSplit` (`:828-1017`) registers the translations once (`:832-833`), rewrites calls to
  declared functions (`compactCalls`, `:834-845`), builds the partitions (`:847-861`), then
  **erases the source module's body** on a teardown thread (`:866-875`). Each worker translates
  (`translateModuleToLLVMIR(*plan.mods[i], lctx, "eco-part-"+i, ...)`, `:922-924`), renames
  `main` to `eco_main` (`:934-935`), calls `finishReachability(*lm, {}, true)` (`:936-941`),
  creates a target machine (`:942`) and runs `runEcoBackend` with `partition = &info[i]` and
  `splitCodegen = 1` (`:950-957`). After all workers: the late-export check (`:986-1002`) and
  `joinPartitionGcLeafReports` (`:1003-1011`).
- In `runEcoBackend` (`EcoBackend.cpp:5201-5664`): the TLS form is chosen by
  `job.kind == BackendKind::EmitObjectFile` at four sites (`:5358`, `:5374`, `:5375`, `:5386`);
  partition exports become External + Hidden before the `$cap` prepass (`:5396-5403`); the prepass
  runs only above -O0 (`:5410-5415`); `exportsLate` survivors are exported, the rest reported
  (`:5418-5435`); `externalizeAllLocals` (`:5489`; body `:839-857`); RS4GC runs in the worker
  (`rs4gcInWorkers`, `:5529-5530`; `:5619-5622`); `collectGcLeafReport` (`:5623-5624`; body
  `:627-645`); `optimizePartitionModule` when the per-partition mode is not `None` (`:5625-5630`,
  so a -O0 partition is RS4GC plus emission); `emitObjectFile(m, *job.tm, job.objectFilePath)`
  (`:5631-5637`; body `:415-433`). `checkCrossPartitionGcLeaf` (`:650-688`) errors on a gc-leaf
  declaration whose definition exists somewhere but is stamped nowhere.
- `createEcoTargetMachine` (`EcoBackend.cpp:947-985`) uses the pinned CPU (`EcoBackend.h:74-78`),
  PIC, small code model, function and data sections.

### 3. Codegen facts the resolver depends on

- Every function eco defines uses the C calling convention: no `CConv` other than C is set in
  `runtime/src/codegen/Passes` or `EcoBackend.cpp` (grep; `EcoSplit.cpp:237` tests for C).
- No LLVM `musttail` is emitted: `TailCallKind`/`musttail` setters do not occur in
  `Passes/EcoToLLVM*.cpp` (grep). `musttail` exists only as an `eco.call` attribute in eco-dialect
  passes. Sibling calls the optimiser forms are plain `jmp`s with the caller's stack.
- Varargs appear only in runtime declarations (`Passes/EcoToLLVMRuntime.cpp:838`, `:844`); no eco
  function is variadic. No `nest` (static chain) parameter exists.
- Result slots are a leading plain `ptr` parameter, not `sret` (`Passes/EcoToLLVMFunc.cpp:123-140`),
  so they arrive in `%rdi` / `x0` like any first argument.
- eco uses no vector-typed parameters (UNVERIFIED as a whole-corpus fact; a function with one goes
  into a pinned unit, Design 8, so nothing rests on it).

### 4. The collector and the mutator (for M33e)

- One mutator per process; a second one aborts (`THEORY.md:25`; `Allocator.cpp:335-342`, except the
  test-only `allowMultipleMutators`). Helper threads mark and promote in the background; service
  threads never touch the heap (`THEORY.md:27`).
- Collections run on the heap-owning thread only: `Allocator::minorGC` and `majorGC` act on the
  thread-local `tl_heap_` (`Allocator.cpp:470-478`; `Allocator.hpp:543`), and
  `shouldCollectAtSafepoint` reads it too (`Allocator.cpp:480-482`). Compiled code enters the
  collector only through `__eco_safepoint_poll` and the allocation entry points
  (`RuntimeExports.cpp:4777-4789`; `eco_safepoint` is empty).
- A minor collection is requested only by setting the nursery's bump end, so that the next
  allocation collects (`NurserySpace.hpp:205-209`), from `ThreadLocalHeap::noteDirectAlloc`
  (`ThreadLocalHeap.cpp:425-440`), which the mutator runs.
- Background marking (`AllocatorCommon.hpp:313-324`, `CONC_MARK`): the mutator launches an episode
  (`OldGenSpace::launchBackground`, `OldGenSpace.cpp:4486-4537`), members run
  `markwork::runMarkerLoop(..., Role::Member, joined=false)` (`bgEntry`, `:4458-4469`), and the
  mutator reaps or stops them (`reapBackground` `:4576-4598`, `stopBackground` `:4602-4606`).
  A member waits only for a new episode on `cv_start_` and reports completion
  (`GCBackgroundGang::memberLoop`, `GCHelperPool.cpp:614-672`). A marking run ends when every
  participant is idle; an assist leaves the run before it returns (`MarkWork.hpp:16-31`,
  `:601-613`). Every `wait(` in the allocator is a helper waiting for work or a submitter waiting
  for its helpers (`GCHelperPool.cpp:243`, `:289`, `:306`, `:318`, `:434`, `:494`, `:649`, `:712`,
  `:740`; `PageWork.cpp:141`); none waits for the mutator. No timer- or signal-driven collection
  exists (no `SIGALRM`, `setitimer` or `SIGPROF` in `runtime/src/allocator`, review's grep).

### 5. RuntimeDyld facts (old 05's spikes, still true)

- EcoSplit's cross-partition references are `R_X86_64_PLT32` calls and `R_X86_64_REX_GOTPCRELX`
  loads, because declarations have Default visibility (`EcoSplit.cpp:669`, `:677`).
- RuntimeDyld does not reject initial-exec TLS relocations; it mis-links them silently. JIT code
  must use the call form (`inlineTls` false), as today.
- `notifyObjectLoaded` sees relocated bytes; `SectionMemoryManager` with `ReserveAlloc = true`
  allocates one block per object, code, read-only and read-write groups each page-aligned.
- A full slab aborts: `SectionMemoryManager::reserveAllocationSpace` returns `void` and ignores the
  mapper's refusal, and RuntimeDyld then calls `report_fatal_error("Unable to allocate section
  memory!")` (review spike `jit-series/r08lazy/slabfull.cpp`, exit 134). The slab's free space must
  be checked before an object reaches RuntimeDyld (Design 9).
- A failed link leaves the object's symbols defined: a second `addObject` of the same object fails
  with `duplicate definition`, unless the object was added under its own `ResourceTracker` that is
  removed after the failure. The lookup error itself says only `Failed to materialize symbols`; the
  cause goes to the session error reporter (same review spike, `unresolved` mode).
- The ORC lazy facilities do not fit: `LazyObjectLinkingLayer` and `LazyReexportsManager` need the
  ORC runtime, which this LLVM does not ship; `IndirectStubsManager` allocates outside the slab;
  `CompileOnDemandLayer` and `ReOptimizeLayer` work on IR (archived 14, Current state 1).

### 6. The spike of this rewrite

`/tmp/claude-1000/s/431616078055/scratchpad/jit-series/lazy/08/` (`RESULTS.txt`, `driver.cpp`,
`stubs.s`, `unitA.ll`, `unitB.ll`, `lowerbench.cpp`, `rtload.cpp`, `abssyms.cpp`, `unitplan.py`).
One `LLJIT` over `RTDyldObjectLinkingLayer` with `SectionMemoryManager(nullptr, ReserveAlloc)`.
A stub object (stubs, lazy entries, the x86-64 resolver of Design 8 with CFI, slots) and unit A are
linked up front; unit B is lowered from IR **in process on a compile thread** on the first call of
`g`, linked, and published with a release store.

1. Laziness works: `f()` calls `g` with 8 integer and 10 double arguments (two of each on the
   stack) through stub, slot, lazy entry, resolver and `eco_jit_resolve`; the result is exact
   (972887654322). First call, lowering included: 4.3 ms (lowering 3.7 ms, link and publish
   0.15 ms).
2. `_Unwind_Backtrace` called inside `eco_jit_resolve` steps through the resolver frame, then
   `__eco_body.f`, then the host's `main`.
3. (One link at a time, lookup and link on the same thread.) The listener sees the unit's text
   pages already `r-x` (finalised) in `notifyObjectLoaded`, and
   the lookup returns after it; the slot store comes after the lookup. 11 reads ORC as calling
   listeners after `notifyEmitted`, which matters with concurrent links; Design 9 therefore does
   not depend on this order.
4. **Steady state:** 2e8 calls: direct 0.49 ns per call, through the stub 0.74 ns: **+0.24 ns per
   call**. RuntimeDyld puts its own PLT stub (`ff 25`, `jmp *GOT`) in front of every external
   `PLT32` call, hidden declaration or not, so a cross-unit call is two indirect jumps.
5. A **hidden** global declaration gives `R_X86_64_PC32`, which RuntimeDyld resolves directly
   across objects (the run is exact); a Default one gives `REX_GOTPCRELX` and a GOT entry.
6. A tiny unit lowered in process (warm, mean of 49): parse 0.11 ms, target machine 0.03 ms, code
   generation and emission 0.66 ms at -O0, 1.72 ms at -O2.
7. A stub **object** for 60,000 functions costs 0.38 s in `llvm-mc` and 500 ms to link in
   RuntimeDyld (8,129 functions: 0.04 s and 51 ms). Defining 60,000 absolute symbols in ORC costs
   35 ms (8,129: 4.1 ms). Hence Design 7: the stub block is written as bytes.

### 7. Unit statistics on Bench

`ecoc Bench.mlir -emit=mlir-llvm --exe-reachability` (closed world, `-O0` pipeline) and
`unitplan.py` (Design 3's algorithm, in Python): 8,129 defined functions, 661,759 ops, 4,115
functions whose address is taken. Only 5 functions are reachable from the roots by direct calls;
everything else is reached through closures.

| cap (`ECO_JIT_UNIT_MAX_OPS`) | 0 | 256 | 1024 | 2048 | 4096 | 16384 | none |
|---|---|---|---|---|---|---|---|
| units | 8,129 | 7,050 | 6,651 | 6,565 | 6,524 | 6,524 | 6,501 |
| units with more than one function | 0 | 586 | 666 | 658 | 656 | 656 | 654 |
| largest unit, functions | 1 | 9 | 14 | 19 | 19 | 19 | 29 |

At 4,096, 20.0 % of the 11,122 direct call sites stay inside one unit (direct calls); the rest go
through stubs. The largest unit is one function of 20,647 ops. Bench's AOT -O0 lowering with
one worker (`ECO_SPLIT_MAX_WORKERS=1`): 8.05 s wall (parse 0.09 s, MLIR pipeline 0.43 s; summed
over 80 partitions: translate 1.05 s, RS4GC 1.04 s, emission 4.87 s), 395 MB peak; with all
workers 1.31 s and 991 MB. So lowering costs about 0.9 ms per function at -O0.

The compiler's MLIR is not in the build tree today (`build/compiler/build-kernel/bin/` is empty), so
compiler figures are UNVERIFIED; step 13.7 measures them when a bootstrap has written that MLIR
(`build/compiler/build-kernel/bin/eco-compiler-boot.mlir`).

### 8. What does not exist when 05 lands

`eco-run` (07), its CLI (09), the parity gate (10), `JitCode` (08) and the cache (13) come later.
The GC walk uses today's FDE-scan path. The archived plans name things 05 does not create: the
whole-program `eco::lowerMlirToObjects`, `materializeAll`, the `eco-native-lower-check` tool,
`ECO_JIT_MAX_SYMBOLS_PER_OBJECT`; none of them exists in the tree.

## Design

### 1. Vocabulary

| term | meaning |
|---|---|
| program index | one entry per defined function of the up-front module: its LLVM name (`main` spelled `eco_main`), its index `i` (a `uint32_t`), its unit, its ABI facts |
| unit | a set of defined functions lowered and linked together; every defined function is in exactly one |
| data unit | one object holding every global definition (M33i) |
| stub | the public symbol `n` of function `n`: one indirect jump through its slot |
| slot | 8 bytes holding the address a stub jumps to: first the lazy entry, then the body |
| lazy entry | 16 bytes per function: load `i` into a scratch register, jump to the resolver |
| resolver | `__eco_jit_resolver`, assembly in the host: saves argument registers, calls `eco_jit_resolve(i)`, restores, jumps to the body |
| body | the function's code, under the name `__eco_body.n` in its unit's object |
| stub block | stubs, lazy entries, slots and one resolver cell, written as bytes into the code slab |

Addresses: the address of function `n` is always its stub, wherever it is taken (global
initialisers, closures, the runtime's lookups). Calls inside a unit go to the body directly.

### 2. Start-up (contract 3.1)

`eco::jit::loadProgram` (Design 12), in order:

1. Parse and verify the MLIR (`LoweringStage::Parse`).
2. `eco::runEcoToLLVMPipeline(module, closedWorldPipelineOptions(), stats)` (`Pipeline`).
3. `compactCalls` and the translation registration, exactly as `lowerMlirSplit` does
   (`EcoSplit.cpp:832-845`); from here the module is never changed again.
4. `buildUnitPlan` (Design 3) with the ABI facts (Design 8), and `buildSplitFacts` (Design 4)
   (`Plan`).
5. `EcoJIT::create` with the code slab; `registerRuntimeSymbols` (03); 03's up-front check:
   `expectExternalNames(eco::externalDeclarationNames(module))`. A missing name stops here, before
   anything is linked (`Symbols`).
6. The stub block (Design 7): write it, define `n` and `__eco_slot.n` as absolute symbols, announce
   it to the listeners.
7. Lower and link the **data unit** first (its globals are what units reference by `PC32`), then,
   in parallel on the compile threads, the **start-up units** (those of `__eco_init_globals` and
   `eco_main`) and the **pinned units** (Design 8); links are serialised (Design 9). In eager mode,
   every unit instead of the start-up and pinned units.
8. Return the `LinkedProgram`: `entry` and `initGlobals` are the stubs of `eco_main` and
   `__eco_init_globals` (02). The host then runs 02's `runProgram`; its `installStackMap` hook
   calls `stackMapsComplete()` on the mutator (the ready check, contract section 4 row 02), which
   also makes the mutator's instruction stream coherent with what compile threads wrote
   (Design 9).

### 3. The unit plan (contract 3.3; `EcoUnitPlan.{h,cpp}`, new)

Input: the frozen post-pipeline LLVM-dialect module. Output:

```cpp
namespace eco {
// One function of the program index.
struct IndexedFunction {
    std::string name;          // LLVM name; "main" is recorded as "eco_main"
    uint32_t unit = 0;
    uint32_t ops = 0;          // EcoSplit's cost: ops nested in the function
    bool lazyCallable = true;  // false: the resolver cannot preserve its arguments (Design 8)
    std::string abiReason;     // why lazyCallable is false
};
struct ProgramIndex { std::vector<IndexedFunction> functions; llvm::StringMap<uint32_t> byName; };
struct Unit { std::vector<uint32_t> members; uint64_t ops = 0; };   // members[0] is the head
struct UnitPlan {
    ProgramIndex index;
    std::vector<Unit> units;   // units[0] holds __eco_init_globals, units[1] eco_main, when present
    unsigned maxOps = 0;       // the cap used
};
constexpr unsigned kDefaultUnitMaxOps = 4096;   // provisional; step 13.4 fixes it
// ECO_JIT_UNIT_MAX_OPS: unset gives kDefaultUnitMaxOps; 0 gives one function per unit (so does 1,
// Design 13); a decimal number up to 4294967295 sets the cap; anything else is an error naming
// the variable.
llvm::Expected<unsigned> unitMaxOpsFromEnvironment();
llvm::Expected<UnitPlan> buildUnitPlan(mlir::ModuleOp module, unsigned maxOps);
}
```

**Certain-to-run callees of one function `f`.** On `f`'s CFG (successors from `llvm.br`,
`llvm.cond_br`, `llvm.switch`; exits `llvm.return`; `llvm.unreachable` and calls do not end
paths):

1. `R` = blocks reachable from the entry that can reach a `llvm.return`. If the entry is not in
   `R` (the function never returns), the certain blocks are the entry block only.
2. Certain blocks: the entry and its chain of immediate post-dominators in `R` plus a virtual exit
   (Cooper-Harvey-Kennedy on the reversed graph). These are the blocks every entry-to-return path
   passes through.
3. Loops: add every block of each non-trivial strongly connected component of the reachable CFG
   that contains a certain block or is entered by an edge from a certain block (Julia's rule,
   `db65499832`, contract 3.3).
4. Certain callees: callees of `llvm.call` ops with a `callee` attribute naming a defined
   function, in those blocks, in op order, each once. Indirect calls and `addressof` callees do not
   count.

**Units.** Heads are visited in a fixed order: depth-first pre-order over direct-call edges (all
blocks) from `__eco_init_globals`, then `main`, then from every remaining defined function in
byte-wise name order. A head not yet placed starts a unit; a breadth-first walk over certain
callees adds each callee not yet placed while the unit's op total stays at or below the cap. The
head is always included, so a function above the cap is a unit of its own. Cap 0 places one
function per unit, and so does cap 1 (every function has at least one op, so a head plus any
callee exceeds 1).

**Properties.** The plan depends only on the module, so it is deterministic (M33h). Each defined
function is in exactly one unit. A unit's identity for 13 is its sorted member names plus their
content; 05 exposes `members` and leaves the key to 13. Cost: one pass over the CFGs, linear in
ops except the post-dominator fixpoint; Python takes 0.9 s on Bench (Current state 7), and C++ with
`forEachChunk` over functions is expected below 0.1 s; step 5 measures it (`  unit plan` row).

### 4. Extracting a unit without changing the module

`buildPartitions` is split into two layers, with the AOT path's behaviour unchanged (M33j):

```cpp
// EcoSplit.h (new declarations)
namespace eco {
// Whole-module facts of a split: graph, solo stamps, import candidates, cap sizes, the `$cap`
// and leaf import closure per function. Built once; read-only afterwards; shared by threads.
struct SplitFacts;
llvm::Expected<std::unique_ptr<SplitFacts>> buildSplitFacts(
    mlir::ModuleOp module, bool imports, unsigned leafMaxOps, unsigned soloThreshold);
struct UnitModuleSpec {
    llvm::ArrayRef<uint32_t> owned;   // graph node indices of the unit's functions
    bool withGlobals = false;         // the data unit: every global definition, no function
    bool hiddenProgramDecls = false;  // lazy units: program symbols declared hidden (Design 5)
};
// Builds one module holding `owned` (cloned, never moved), its import copies and the declarations
// they need, as buildPartitions builds a partition. Reads `module` and `facts` only, so several
// threads may call it at once.
llvm::Expected<mlir::OwningOpRef<mlir::ModuleOp>> cloneUnitModule(
    mlir::ModuleOp module, const SplitFacts &facts, const UnitModuleSpec &spec,
    PartitionWorkerInfo &info);
}
```

`buildPartitions` keeps its signature: `buildSplitFacts`, then its LPT owners, then the role,
closure, declaration and export code, which moves into a static helper shared with
`cloneUnitModule`. Only the final step differs: `buildPartitions` still **moves** owned ops
(`EcoSplit.cpp:727-748`); `cloneUnitModule` **clones** them (`Operation::clone`). The partition
census (`ECO_MLIR_SPLIT_OWNERS`) and the fact check stay where they are.

**Cost per unit.** `buildPartitions` computes roles with dense per-partition arrays of all `n`
graph nodes (`EcoSplit.cpp:463`, `:564-578`, `:645-685`). `cloneUnitModule` must not: it would be
O(program) per unit on the mutator's critical path. It starts from `owned`, adds the targets of
their out-edges, adds the precomputed import closure of those targets (`SplitFacts` keeps it per
function), and adds the targets of the copies' out-edges. The selected node indices are sorted
ascending, so the unit keeps the source module's order (determinism as before), and only they are
visited. The cost is linear in the unit's edges plus the sort.

A unit module contains: the owned functions (cloned, keeping their linkage, solo stamp applied as
`:741-743` does); `$cap` import copies when imports are on (as `:647-665`); leaf import copies
under `cgu` at -O1 and above; declarations of what the owned functions and copies reference, and
nothing else (11 measured 11 times RuntimeDyld's per-unit cost under JITLink when every function
of the program was declared); the module flags (with `eco-list-chunks` as `:687-707`). It holds no
global definitions; the data unit holds them all (Design 6). `info.exports` lists **every** owned
function and `info.exportsLate` is empty: every body must survive the `$cap` prepass, because any
of them can be reached later through its stub.

**Thread safety.** The module is frozen after Design 2 step 3. `cloneUnitModule` only reads it:
walking ops, reading attributes and types, and `clone`, which reads the source and creates new ops
in a new module. New attributes and types are uniqued in the shared `MLIRContext`, which is
thread-safe when multithreading is enabled; `buildPartitions` already clones from many threads at
once (`EcoSplit.cpp:637`, `parallelForEach`), which every AOT build exercises. Nothing may mutate
the module, its symbol table or its ops' attribute dictionaries afterwards. Step 4's test checks
that eight threads extracting every unit at once produce the same printed modules as one thread
and leave the source's printed form unchanged. No sanitizer build is planned for this: MLIR is not
instrumented, so a sanitizer could not see a race inside it (Risks).

### 5. Lowering a unit: three stages (`EcoUnitLowering.{h,cpp}`, new)

Making a unit's code is three separate stages (13's R2), each callable on its own:

```cpp
namespace eco {
// Every argument of lowerUnitModule other than the module (13 keys it, field-counted).
struct UnitRequest {
    std::string moduleName;               // "eco-unit-<head public name>"; "eco-data"
    std::vector<std::string> owned;       // public names, member order
    ObjectLoweringOptions lowering;       // optLevel, flavour Jit; 12 adds jitInlineTls
};
struct LoweredUnit {
    std::unique_ptr<llvm::MemoryBuffer> object;
    std::vector<std::string> bodies;      // "__eco_body.<n>" per member, member order
    GcLeafPartitionReport gcReport;       // original names
    std::vector<std::string> externalNames;   // of the final LLVM module, for 03's per-unit check
};
// Stage 2: translation, the eco backend, the per-unit symbol names, code generation.
// Thread-safe; one LLVMContext per call.
llvm::Expected<LoweredUnit> lowerUnitModule(mlir::ModuleOp unitModule, const UnitRequest &request);
// The incremental form of checkCrossPartitionGcLeaf (CGEN_072). check() before a unit's link
// (same error text, changes nothing), commit() after the link succeeded. Not thread-safe (the
// link lock).
class GcLeafLedger {
public:
    llvm::Error check(const GcLeafPartitionReport &report) const;
    void commit(const GcLeafPartitionReport &report);
};
}
```

Stage 1 is the engine's `buildUnitModule(UnitId)` (calls `cloneUnitModule` with
`hiddenProgramDecls = true`) and `buildDataUnitModule()`; stage 3 is the engine's
`linkAndPublish(UnitId, LoweredUnit)` (Design 9). 13's cache sits between stages 1 and 2 and after
stage 3 (`LazyEngineOptions::unitCache`, Design 12).

**Stages are cancellable later (for 06).** `lowerUnitModule` keeps no state outside its own
`LLVMContext` and its result, and runs translation, the backend's passes and emission in that
order; a unit that stops between two of them leaves nothing behind (it is not linked, the ledger
has not seen it). 06 adds `EcoBackendJob::cancel` checks at those boundaries; 05 adds none.

**The module name** given to translation is `eco-unit-<head public name>` (the data unit:
`eco-data`). It depends only on the plan, so a unit's object is the same bytes in every run (13's
R3); it ends up in the object only as the source file name of the module.

`lowerUnitModule`:

1. Register a diagnostic handler on a fresh `LLVMContext` (Design 12, "Diagnostics").
2. `translateModuleToLLVMIR(unitModule, ctx, request.moduleName, kDisableLLVMVerify)`; rename
   `main` to `eco_main`; `finishReachability(*lm, {}, true)`; `createEcoTargetMachine(*lm,
   optLevel, unitCodegenOptions())`, where `eco::EcoObjectCodegenOptions unitCodegenOptions()`
   (`EcoUnitLowering.h`, the one source 13 keys) returns `{.dwarfUnwindAlways = <Apple>}`; exactly
   as the EcoSplit worker
   (`EcoSplit.cpp:922-942`).
3. `runEcoBackend` with this job, every field listed (the worker copies the driver's `base`,
   `EcoSplit.cpp:950-955`, so the inherited fields must be set here explicitly):

   | `EcoBackendJob` field | value | why |
   |---|---|---|
   | `kind` | `EmitObjectFile` | the partition worker's path |
   | `tm` | the target machine of step 2 | |
   | `optLevel` | the request's level | |
   | `needsFramePointerAttr` | true | as `EcoNativeDriver.cpp:205-231` |
   | `splitCodegen` | 1 | one object |
   | `splitEligible` | true | as `EcoSplit.cpp:953`; without it `parallelOptEnabled` is false (`EcoBackend.cpp:5523-5530`) and a unit would run whole-module optimisation before RS4GC |
   | `capClosedWorld` | true | equals the pipeline's (`closedWorldPipelineOptions`) |
   | `parallelOpt` | `Cgu` | the driver's default; at -O0 the per-partition mode is `None` anyway |
   | `rs4gcAfterOpt` | false | |
   | `partition` | `&info` (exports = all owned, `exportsLate` empty) | |
   | `stats` | the engine's `LoweringStats` | rows "(sum over workers)" |
   | dump paths, `objectFilePath` | empty | |
   | `objectBuffer` | the call's buffer | in-memory emission |
   | `inlineTls` | false | CGEN_103 (12 may set it) |
   | `lazyUnit` | the owned names and the `bodies` output | renaming |

4. In `runEcoBackend`'s single-object tail, after `optimizePartitionModule` and before emission
   (`EcoBackend.cpp:5630`), when `job.lazyUnit` is set: `renameLazyUnitBodies(m, owned, bodies)`
   (new, static in `EcoBackend.cpp`):

   ```cpp
   // Each owned definition n becomes __eco_body.n; a new declaration n (same type, calling
   // convention, attributes, hidden) takes every use that is not a call's callee, so every
   // address of n is n's stub. Direct calls inside the unit keep the body. Leaf import copies
   // (available_externally) are not owned and keep their names: their calls go to the stub.
   static void renameLazyUnitBodies(Module &m, ArrayRef<std::string> owned,
                                    std::vector<std::string> &bodies);
   ```

   A use is a callee use when it is the called operand of a `CallBase`, or operand 2 of a
   `gc.statepoint` (the archived 14's `isCalleeUse`). Stack map records name their function by
   relocation to the body, as they must: return addresses are in the bodies. After the renaming
   the tail collects `externalNames` (03's `eco::collectExternalNames` from `JitExternalNames.h`,
   on the final module).
5. Emission: `emitObjectFile` writes into `*job.objectBuffer`; the gate at `EcoBackend.cpp:5631`
   becomes `!job.objectFilePath.empty() || job.objectBuffer`. The buffer is wrapped in a
   `SmallVectorMemoryBuffer` named `request.moduleName`.

**Hidden declarations (lazy units only; AOT unchanged, M34).** In a unit, a declaration of a
program-defined function or global has hidden visibility (EcoSplit keeps Default, `:669`, `:677`).
Data references then use `PC32` into the data unit, with no GOT load (spike 5); the slab keeps
every target within 2 GiB (M19). Calls stay `PLT32`; RuntimeDyld stubs them anyway (spike 4), and
11's JITLink can relax them. Declarations of runtime functions stay Default: the host is outside
the slab and is reached through GOT and stubs inside the slab.

**03's per-unit check** (kept, in addition to the up-front check, M34). Before a unit's object is
linked, the engine drops from `externalNames` the names the program defines (the program index's
public names and the data unit's globals) and checks the rest against the table
(`EcoJIT::checkUnitSymbols`). A miss is a backend bug (a name the backend inserts outside the
table): the unit is not linked and fails (Design 14) naming the missing names. Libcalls are not
in the IR; 03's probe covers them, and a libcall missing at link time fails the link by name
(Design 9).

**GC-leaf ledger.** Program functions are stamped `gc-leaf-function` by the MLIR pass
`EcoGcFreePropagation` in the frozen module, so a caller's statepoints and the callee's stamp come
from the same source; the ledger is a cross-check that keeps CGEN_072's join. `GcLeafLedger`
keeps the defined and stamped names committed so far and the gc-leaf declarations whose definitions
have not been seen. A leaf declaration whose definition was seen unstamped, or a new unstamped
definition pending as a leaf declaration, is an error with `checkCrossPartitionGcLeaf`'s text.
`check` runs before the unit's link, so a failing unit leaves no trace (Design 9), and `commit`
after it. In eager mode the ledger
sees every unit, which is today's join.

**Initialisers (02's requirement).** The only initialiser the backend emits is the call-census
registration (`EcoBackend.cpp:389-400`, only with `ECO_CALL_CENSUS` set at lowering time). The
in-memory emission keeps it, so `ECO_CALL_CENSUS` works under the JIT. `linkObject` reports the
object's `.init_array` range (Design 9), and the engine calls its entries in order on the compile
thread under the link lock, after the link and before the slot stores; they must not touch the Elm
heap (02). The objects linked before `loadProgram` returns are handled the same way, before the
heap exists. A `.ctors`, `.preinit_array` or Mach-O `__mod_init_func` section is refused as a link
error (none is emitted). `eco_jit_resolve` called on a compile thread (an initialiser reaching a
stub) fails the unit at once with `a unit initialiser called <n> through its stub`, instead of
deadlocking on the engine's own queue.

### 6. The data unit (M33i)

`cloneUnitModule(module, facts, {.withGlobals = true, .hiddenProgramDecls = true}, info)` holds
every `llvm.mlir.global` definition of the module, with its initialiser, plus declarations of the
functions and globals the initialisers name. It has no functions, so `runEcoBackend` does no RS4GC
work in it and it has no stack map section. Local globals become External + Hidden in it
(`externalizeAllLocals`, `EcoBackend.cpp:5489`), so units can name them. It is **linked before any
unit** (Design 2): a unit linked first would fail on its `PC32` references. Its function
addresses (closure constants, effect manager tables) resolve to stubs.

### 7. The stub block (contract 3.4; `EcoStubBlock.{h,cpp}`, new)

The stub block is written as bytes into the code slab, not assembled: no MC, no object, no
relocations (spike 7: an assembled stub object for 60,000 functions costs about 0.9 s before
`main`; absolute symbols cost 35 ms).

x86-64 layout, for `N` functions: one slab allocation of four page-aligned parts.

| part | protection | content | size |
|---|---|---|---|
| stubs | `r-x` | per function `i`: `ff 25 <disp32 to slot i>` (`jmp *slot_i(%rip)`), `cc cc` | 8 bytes each |
| lazy entries | `r-x` (same part, after the stubs, 16-aligned) | per function `i`: `41 bb <i>` (`mov $i, %r11d`), `ff 25 <disp32 to resolver cell>`, `cc` x 4 | 16 bytes each |
| unwind | `r--` | one CIE, one FDE, a zero terminator (below) | 56 bytes |
| slots | `rw-` | the resolver cell (address of `__eco_jit_resolver`), then per function `i` the address of lazy entry `i`, later of `__eco_body.n` | 8 + 8 N bytes |

arm64 layout (written; used on macOS only after a Mac step, M33c): stub `adrp x16, slot@PAGE;
ldr x16, [x16, slot@PAGEOFF]; br x16; brk #0` (16 bytes); lazy entry `movz w17, #lo; movk w17,
#hi, lsl 16; ldr x16, <resolver cell>; br x16` (16 bytes; `ldr` (literal) reaches 1 MiB, so a
copy of the resolver cell is placed in the `r-x` part every 64 KiB of entries). x16 and x17 are
the intra-procedure-call scratch registers, which no eco function receives arguments in.

`StubBlock::create(CodeSlab &, ArrayRef<IndexedFunction>, uint32_t first, uint32_t count, void
*resolver)` writes the parts for functions `[first, first + count)` while they are writable,
computes every displacement from final addresses, flips the code part to read-execute and the
unwind part to read-only (`sys::Memory::protectMappedMemory`, which also flushes the instruction
cache where needed), registers the FDE, and returns. One call covers the whole index in 05; the
range parameters let a later engine split it (the layout has no cross-range references; 11's
mitigation B).

**Unwind data, in full.** Stubs and lazy entries only jump, so at every instruction in them the
frame is the caller's call frame. One CIE and one FDE covering the code part say exactly that. The
FDE is registered with `__register_frame` (POSIX; on Apple through the same FDE-at-a-time path
`EcoJIT.cpp:146-203` uses).

x86-64 (all fields little-endian; `.eh_frame` format, 8-byte aligned records):

| offset | bytes | meaning |
|---|---|---|
| 0 | `14 00 00 00` | CIE length 20 (record is 24 bytes) |
| 4 | `00 00 00 00` | CIE id 0 |
| 8 | `01` | version 1 |
| 9 | `7a 52 00` | augmentation "zR" |
| 12 | `01` | code alignment factor 1 |
| 13 | `78` | data alignment factor -8 (SLEB128) |
| 14 | `10` | return address column 16 (`rip`) |
| 15 | `01` | augmentation data length 1 |
| 16 | `1b` | FDE pointer encoding `DW_EH_PE_pcrel \| DW_EH_PE_sdata4` |
| 17 | `0c 04 05` | `DW_CFA_def_cfa rsp, 8` |
| 20 | `90 01` | `DW_CFA_offset rip, cfa-8` |
| 22 | `00 00` | `DW_CFA_nop` padding |
| 24 | `14 00 00 00` | FDE length 20 (record is 24 bytes) |
| 28 | `1c 00 00 00` | CIE pointer: 28, the distance from this field back to the CIE |
| 32 | 4 bytes | `pc_begin`: code part start minus the address of this field (sdata4) |
| 36 | 4 bytes | `pc_range`: size of the code part (stubs and lazy entries) |
| 40 | `00` | augmentation data length 0 |
| 41 | `00 00 00 00 00 00 00` | `DW_CFA_nop` padding (no instructions: the CIE's rule holds everywhere) |
| 48 | `00 00 00 00` | terminator |

arm64 differs in the CIE only: return address column 30 (`1e`), initial instructions
`DW_CFA_def_cfa sp, 0` (`0c 1f 00`) and `DW_CFA_same_value x30` (`05 1e`), padding to 24 bytes.
Step 9's test parses the written bytes in place with `llvm::DWARFDebugFrame` (EH frame mode, the
section's real address, so `pc_begin` resolves) and compares the CIE program and the FDE's range
with this table.

**Symbols.** The engine defines each `n` (flags `Exported | Callable`) and each `__eco_slot.n`
(flags `Exported`) as ORC absolute symbols (`EcoJIT::defineAbsolute`) at the stub and slot
addresses. `defineAbsolute` mangles every name with the target's global prefix
(`MangleAndInterner`; `_` on Mach-O), as lookups are mangled. `__eco_lazy.n` is a tooling name.
No unit references a slot. The engine addresses slot `i` as `slots + 8 + 8 * i`.

> **Note (2026-12-20, tiering step 12, B2;
> `plans/eco-run-tiering-12-lazy-cached-startup.md`).** The stub, slot, unit-counter and
> loop-swap-word symbols are now defined on first reference instead of eagerly. A definition
> generator (`EcoJIT::addAbsoluteGenerator`, class `AbsoluteGenerator` in `EcoJIT.cpp`) defines
> each one the first time a link asks for it. The eager `defineAbsolute` form is kept only under
> the test hosts' `ECO_RUN_TIER_TEST_STARTUP=eager`.

**The stub object, as listeners see it.** The stub block is reported to the object listeners
(Design 9) as one `JitObject` named `<eco stub object>`, with its code and data ranges and its
symbols: every `n`, every `__eco_slot.n` and every `__eco_lazy.n`. It is the one object that
defines every `__eco_slot.*` (15). It never goes through a linker, so 11's JITLink cost for a
large stub object (17.3 s for 16,000 stubs under assertions) does not arise, and 13 has no stub
object to cache.

### 8. The resolver (`EcoJitResolver.cpp`, new)

**Registers to preserve on x86-64 SysV**, from Current state 3:

| register | why it is live on entry |
|---|---|
| `rdi rsi rdx rcx r8 r9` | integer and pointer arguments (the result slot is `rdi`) |
| `xmm0`-`xmm7` (128 bits) | `double` arguments; vector arguments are kept out of lazy units (below) |
| `rax` | the vector-register count of a variadic call; eco defines no variadic function, saved anyway |
| `r10` | the static chain; eco has none, saved anyway |
| stack arguments | above the return address; the resolver never touches them |
| `r11` | free: scratch in SysV, never an argument; the lazy entry puts `i` there |

Callee-saved registers are preserved by `eco_jit_resolve`'s own C ABI. The flags, the x87 state and
the upper halves of the vector registers are not arguments. `%rsp` is 8 modulo 16 at the resolver's
entry, as at any function entry; after `push %rbp`, eight 8-byte pushes and 128 bytes of `xmm`
saves it is 0 modulo 16 at the `call`.

**Frame rule (15 and 08 rely on it; part of HEAP_102; 05 owns it).** The stub and the lazy entry
only jump, so on entry to the resolver the caller's return address is at `sp` (x86-64: `(%rsp)`;
arm64: in `x30`, with `sp` as the caller left it). The resolver's first instructions build a
standard frame record (x86-64: `push %rbp; mov %rsp, %rbp`; arm64: `stp x29, x30, [sp, #-16]!;
mov x29, sp`), and its CFI describes exactly that record at every instruction until the record is
popped just before the final indirect jump. Nothing else may be put between the caller's call and
that record.

```cpp
// runtime/src/jit/EcoJitResolver.cpp (new). File-scope assembly: no CMake ASM language needed.
#if defined(__x86_64__) && defined(__ELF__)
__asm__(R"(
    .text
    .globl  __eco_jit_resolver
    .hidden __eco_jit_resolver
    .type   __eco_jit_resolver,@function
    .p2align 4
__eco_jit_resolver:
    .cfi_startproc
    pushq   %rbp
    .cfi_def_cfa_offset 16
    .cfi_offset %rbp, -16
    movq    %rsp, %rbp
    .cfi_def_cfa_register %rbp
    pushq %rdi; pushq %rsi; pushq %rdx; pushq %rcx; pushq %r8; pushq %r9; pushq %rax; pushq %r10
    subq    $128, %rsp
    movdqu  %xmm0, 0(%rsp)
    ...                                    # xmm1-xmm7 at 16..112
    movl    %r11d, %edi
    callq   eco_jit_resolve
    movq    %rax, %r11
    movdqu  0(%rsp), %xmm0
    ...                                    # xmm1-xmm7
    addq    $128, %rsp
    popq %r10; popq %rax; popq %r9; popq %r8; popq %rcx; popq %rdx; popq %rsi; popq %rdi
    popq    %rbp
    .cfi_def_cfa %rsp, 8
    jmpq    *%r11
    .cfi_endproc
    .globl  __eco_jit_resolver_end      # 14: the end of the resolver's code range
    .hidden __eco_jit_resolver_end
__eco_jit_resolver_end:
    .size   __eco_jit_resolver, __eco_jit_resolver_end-__eco_jit_resolver
)");
#elif defined(__aarch64__) && defined(__APPLE__)
// ___eco_jit_resolver (C name __eco_jit_resolver, Mach-O prefix _): stp x29, x30, [sp, #-16]!; mov
// x29, sp (CFI: def_cfa w29 16, offset w30 -8, w29 -16); save x0-x8 and q0-q7 (x8 is the indirect
// result register); mov w0, w17; bl _eco_jit_resolve; mov x16, x0; restore; ldp x29, x30, [sp],
// #16; br x16; then the label ___eco_jit_resolver_end.
#endif
```

This is the spike's resolver (`stubs.s`), which passed the 18-argument test (spike 1) and the
backtrace test (spike 2). It lives in the host binary, so its CFI is in the host's `.eh_frame`,
registered by the loader like any host function. The lazy entries reach it through the resolver
cell, so the distance from the slab does not matter. Both names are listed in 03's third table
group `kEngineSymbols`, which 03 creates empty in `runtime/src/jit/JitEngineSymbols.cpp` and
this plan fills (M35e), although no object references them by name.

**`eco_jit_resolve(uint32_t i)`** (C++, same file):

```cpp
namespace eco::jit {
// What eco_jit_resolve serves: the LazyEngine, or a test's stand-in (JitStubTest).
struct ResolveTarget {
    virtual ~ResolveTarget() = default;
    virtual void *resolve(uint32_t i) = 0;            // returns the body address of function i
    [[noreturn]] virtual void failFromInitialiser(uint32_t i) = 0;   // Design 5
};
void setResolveTarget(ResolveTarget *target);        // one at a time; null clears (atomic)
bool onCompileThread();                              // a thread_local flag set by the scheduler
}
extern "C" void *eco_jit_resolve(uint32_t i) {
    eco::jit::ResolveTarget *t = eco::jit::currentResolveTarget();
    if (!t) eco::jit::fatalNoEngine(i);              // message, flush, std::_Exit(125)
    if (eco::jit::onCompileThread()) t->failFromInitialiser(i);
    return t->resolve(i);    // waits until the unit of i is published
}
```

`LazyEngine::resolve(i)` on the mutator: `timelineMark("lazy pause", true)`, take the time; ask the
scheduler for `u = unitOf[i]` with the requesting function `i` (Design 12); the scheduler returns
at once if `u` is `Published`, and otherwise queues it (if `NotStarted`) and waits on its
condition variable until `u` is `Published`. A unit that `Failed` is reported by the compile
thread (Design 14); the mutator then waits for ever (the process is ending). Before returning,
`resolve` adds the pause to `LazyTotals`, writes `timelineMark("lazy pause", false)` and executes
a core-serialising instruction (x86: `cpuid` with leaf 0; arm64: `isb`), so the mutator cannot
run stale instruction bytes of the new unit. Nothing on this path allocates on the Elm heap, polls
a safepoint or takes an allocator lock.

**Functions the resolver cannot serve.** `buildUnitPlan` sets `lazyCallable = false` with a reason
for a defined function whose calling convention is not C, whose parameters include a vector type
or `x86_fp80`, or which carries `inalloca`, `preallocated`, `swiftself`, `swifterror` or
`swiftasync`. Such a function's unit becomes a **pinned unit**: it is lowered and published before
`main`, with the start-up units, so the resolver never sees it. Nothing is refused; `--verbose`
prints `<fatalPrefix>pinned units: <k>` when `k > 0`, and `LinkedProgram::pinnedUnits` holds
`k` for hosts that print it themselves.

### 9. Linking and publishing on RuntimeDyld

The code slab, `EcoSectionMemoryManager(jit::CodeSlab &)` with `ReserveAlloc = true` and the
platform FDE registration are the archived 05's design (`CodeSlab.{h,cpp}`,
`kDefaultCodeSlabBytes = 1536 MiB`, `kMaxCodeSlabBytes = 2048 MiB`, `ECO_RUN_CODE_SLAB_MB`,
`exhaustedMessage()` "JIT code slab full: ... set ECO_RUN_CODE_SLAB_MB (at most 2048)"), with two
changes.

**The engine's own order.** 11 found that on RuntimeDyld ORC calls object listeners after
`notifyEmitted` (`RTDyldObjectLinkingLayer.cpp:381-397`, per 11), so with concurrent links a
symbol can resolve before its object's stack map is added. The engine therefore does not rely on
ORC's listener timing: `EcoSectionMemoryManager` records, for its one object, every allocated
section's name, address and size, and whether `registerEHFrames` and `finalizeMemory` have run.
Both run before `notifyEmitted`, hence before the lookup that drives the link returns.

**Slab capacity is checked before the link (R08L-1).** `SectionMemoryManager::reserveAllocationSpace`
returns `void` and ignores the mapper's refusal; RuntimeDyld then calls `report_fatal_error`
("Unable to allocate section memory!", review spike `r08lazy/slabfull.cpp`, exit 134). So a full
slab must never reach RuntimeDyld. `linkObject` first parses the object
(`object::ObjectFile::createObjectFile`) and computes an upper bound of its slab use: the sizes
of its allocatable sections, each rounded up to its alignment, summed per protection group (code;
read-only; read-write) and rounded up to the page; plus 32 bytes per relocation against an
undefined symbol (RuntimeDyld's x86-64 stub of 6 bytes and GOT entry of 8, padded; the arm64 stub
is at most 20). Links are serialised and the slab is a bump allocator, so no other allocation can
come between the check and the link. If the slab's free bytes are below the bound, `linkObject`
returns `exhaustedMessage()` without calling ORC.

**`EcoJIT::linkObject(buffer, anchors) -> Expected<JitObject>`** (11's name) links one object and
runs every publication step that is not a slot store. Callers hold the engine's `linkMutex_`: one
link at a time, one object per lookup, on both linkers and in every mode including `--eager`
(11's finding 1; it also bounds the compile thread's stack, about 19 KiB per link). In order:

1. The capacity check above.
2. `mark = sessionErrorCount()` (03). A new ORC `ResourceTracker` for this object.
   `addObject(tracker, buffer)`, then one lookup of
   `anchors` (the unit's body names) with `MatchAllSymbols`. When it returns, RuntimeDyld has
   loaded the object into one slab block, applied relocations, registered its FDEs and finalised
   protections, which invalidates the instruction cache where the platform needs it. The engine
   checks the memory manager's record says so. **On any failure** the tracker is removed
   (`ResourceTracker::remove()`), so the object's symbols are no longer defined and the same unit
   can be linked again (13's R1; the review's spike showed a second `addObject` otherwise fails
   with `duplicate definition`); the slab bytes are lost. The returned error carries the
   session errors captured since `mark` (03's `appendSessionErrors(text, mark)`): ORC's lookup
   error alone says only `Failed to materialize symbols`.
3. 04's `addSection(bytes, size, Ownership::Borrow, loadBase, error)` for the object's
   `.llvm_stackmaps` section, from the record (no section, no call). If it fails, the tracker is
   removed as in step 2 and the error returned; no section was added.
4. The `JitObjectListener`s of `EcoJITOptions::objectListeners` (M28; 15's): called once for this
   object with its `JitObject` (name, ranges from the record, defined symbols with addresses, and
   the `.init_array` range), on this thread. The same call is made for the stub object
   (`announceObject`), the data unit and, after 13, a cached object.
5. Return the `JitObject`.

Steps 1-4 are timed into `LoadOptions::stats` under the phase `JIT link + load` (01's name, a
duration summed over links, recorded with `record` from any thread; `LoweringStats` is
thread-safe, `LoweringStats.h:15-21`), with sub-phases `  JIT link (RuntimeDyld)` (step 2) and
`  JIT publish` (steps 3-4). No 05 phase name begins with `eco-run: ` (01).

**The record** (`ObjectRecord`, in `EcoJITTypes.h` so that 11's `EcoJITLink.h` fills the same
type from a `LinkGraph`):

```cpp
struct ObjectRecord {
    struct Section { std::string name; uint64_t address = 0, size = 0; bool code = false; };
    std::vector<Section> sections;   // every allocated section of the one object
    bool unwindRegistered = false;   // registerEHFrames (RuntimeDyld) or the EH-frame plugin ran
    bool finalised = false;          // finalizeMemory ran: protections set, caches invalidated
};
```

`linkAndPublish(u, lowered)` (13's R1: a failure before the unit is reachable leaves no trace),
all under `linkMutex_`:

6. Before step 1: 03's per-unit check (Design 5) and `GcLeafLedger::check`. Then steps 1-5
   (`linkObject`). Any error of these is returned wrapped in `LinkLeftNoTrace` (13's
   `llvm::ErrorInfo` in `EcoLazyEngine.h`, whose message is the inner text): nothing of the unit
   stayed linked, so the same unit can be linked again. Then `GcLeafLedger::commit` and the
   initialisers (Design 5); an initialiser cannot return an error (a refused `.ctors` section is
   a `linkObject` error, and an initialiser that reaches a stub ends the run), so after the link
   nothing fails.
7. The unit log's code rows (Design 18), when it is on.
8. For each member `i`, in member order: `std::atomic_ref<uint64_t>(slot[i]).store(body[i],
   std::memory_order_release)`. An aligned 8-byte store is single-copy atomic.
9. The compile thread's tail work for the unit, all of it before step 10: `LazyTotals` updated,
   the stats scopes for the unit closed, the unit log's event row, `CompileThreadHooks::unitEnds`,
   `currentLoweringFunction` reset.
10. Under the scheduler's mutex: `state[u] = Published`, `inFlight -= 1`, `notify_all`. This is the
    compile thread's last action for the unit (R08L-3): after it the thread only returns to the
    queue.

This is M33f's order. Unwind registration (2), instruction-cache coherence (2) and the stack map
section (3) are unordered among themselves; all three, and the listeners (4), happen after the
object is linked and relocated and before the first slot store (8); the mutator is released
after the last (12). No thread can observe the order among the three, because nothing points into
the unit before step 8 (04's HEAP_100 says the same). A body
symbol that ORC can resolve early is harmless: no object references `__eco_body.n` (units
reference `n`, the stub), and the engine reads body addresses only from step 5.

**Coherence.** On x86-64 a thread that executes code another thread wrote must serialise first.
A unit published after `main` starts is published while the mutator waits in `resolve`, which
serialises before it returns (Design 8). The units linked before `loadProgram` returns (stub
block, data unit, start-up and pinned units, every unit in eager mode) are written by compile
threads and first run by a mutator that never passed `resolve`: `LazyEngine::stackMapsComplete()`,
which 02's `installStackMap` hook calls on the mutator before `initGlobals`, executes the same
serialising instruction. arm64: `finalizeMemory` invalidates the range on the compile thread
(`sys::Memory::InvalidateInstructionCache`), and the mutator's `isb` completes it.

### 10. Why no collection can start during a resolve (M33e)

1. A collection runs only on the heap-owning mutator thread (`Allocator.cpp:470-482`,
   `Allocator.hpp:543` `tl_heap_`), and only when that thread calls the safepoint poll or an
   allocation entry point (`RuntimeExports.cpp:4777-4789`; requests merely set the bump end,
   `NurserySpace.hpp:205-209`, from `ThreadLocalHeap.cpp:425-440` on the mutator). No timer- or
   signal-driven collection exists (the review's grep for `SIGALRM`, `setitimer`, `SIGPROF`).
2. There is one mutator (`THEORY.md:25`, `Allocator.cpp:335-342`). While it is parked in
   `resolve` it calls neither: `eco_jit_resolve`, the resolver and the scheduler allocate nothing on
   the Elm heap and contain no safepoint (Design 8; step 9's test checks with a symbol scan that
   `EcoJitResolver.cpp.o`, `EcoUnitScheduler.cpp.o` and `EcoLazyEngine.cpp.o` reference no
   allocator entry point).
3. Compile threads are not mutators (no `initThread`) and never call the allocator; a call would
   hit the `tl_heap_` assertion (`Allocator.cpp:471`), which the test builds keep on.
4. Background markers do not need the parked mutator. An episode is launched by the mutator and
   runs without it (`OldGenSpace.cpp:4458-4469`, `:4486-4537`); a marking run ends when all its
   participants are idle, and an assisting mutator leaves the run before it returns to compiled
   code (`MarkWork.hpp:16-31`, `:601-613`), so a mutator in a stub is never a participant.
   Members wait only for a new episode (`GCHelperPool.cpp:614-672`). Every allocator wait is a
   helper waiting for work or the mutator waiting for helpers (`GCHelperPool.cpp:243`, `:289`,
   `:306`, `:318`, `:434`, `:494`, `:649`, `:712`, `:740`; `PageWork.cpp:141`). So markers run to
   the end of their episode while the mutator is parked, and the mutator reaps them at its next
   pause as usual (`OldGenSpace.cpp:4576-4598`).
5. A compile thread holds no lock the mutator or a collector needs, and touches no heap. Its locks
   are: the scheduler's mutex, the engine's `linkMutex_`, the slab's mutex, ORC's and LLVM's own
   locks, `__register_frame`'s object-list lock, 04's writer lock and `malloc`'s. The mutator holds
   none of these while it runs compiled code (it takes the scheduler's mutex only inside `resolve`
   and releases it while waiting; 04's lock is held by `addSection`, not across a walk; the
   unwinder's lock is held inside one FDE search, not across a call into compiled code). Markers
   take none of them (04: GC helpers never read the stack map). No cycle of waits exists. This
   holds whether or not the compile thread runs while the mutator runs, so it stays true under 06.
6. Fork (`GCFork.cpp`): which locks a forked child may meet is HEAP_100's rule (04). 05 adds
   nothing a child uses: the child does not run the engine. In 05 a compile thread works only
   before `main` or while the mutator is parked (no speculation), so at a fork, which the mutator
   performs, compile threads are waiting on the scheduler's queue; 06 must re-check this item.

HEAP_102 states these rules.

### 11. `EcoJIT`'s interface (linker-neutral, for 11)

`EcoJIT.h` keeps no MLIR and no packed calling convention:

```cpp
struct EcoJITOptions {
    uint64_t codeSlabBytes = 0;            // 0: codeSlabBytesFromEnvironment()
    Elm::StackMap *stackMap = nullptr;     // where each object's stack map section is added
    std::vector<JitObjectListener *> objectListeners;   // M28; EcoJITTypes.h
    // (deleted: transformer, jitCodeGenOptLevel)
};
class EcoJIT {
public:
    static llvm::Expected<std::unique_ptr<EcoJIT>> create(const EcoJITOptions &options);
    // One StackMap::removeSections call for every section it added, before the LLJIT (and the
    // slab memory the sections borrow) is destroyed; then frees the slab.
    ~EcoJIT();
    // Defines absolute symbols; mangles each name with the target's global prefix.
    llvm::Error defineAbsolute(llvm::ArrayRef<std::pair<std::string, uint64_t>> symbols);
    // Design 9 steps 1-5: capacity check, one ResourceTracker, one lookup, stack map section,
    // listeners. Removes the tracker on failure. The caller serialises links.
    llvm::Expected<JitObject> linkObject(std::unique_ptr<llvm::MemoryBuffer> object,
                                         llvm::ArrayRef<std::string> anchors);
    void announceObject(const JitObject &object);   // a region the engine wrote (stub object)
    llvm::Expected<std::vector<uint64_t>> lookupAll(llvm::ArrayRef<std::string> names);
    llvm::Error registerSymbols(llvm::function_ref<llvm::orc::SymbolMap(llvm::orc::MangleAndInterner)>);
    // 03's up-front pre-check, fed once with eco::externalDeclarationNames(module).
    llvm::Error expectExternalNames(llvm::ArrayRef<std::string> names);
    // 03's per-unit check: names of one unit's final LLVM module not defined by the program.
    llvm::Error checkUnitSymbols(llvm::ArrayRef<std::string> names);
    llvm::Error initialize();              // 03 (public)
    void echoSessionErrors(llvm::StringRef prefix, llvm::raw_ostream &os);   // 03
    jit::CodeSlab &codeSlab();
    std::pair<uint64_t, uint64_t> codeSlabRange() const;
    unsigned stackMapSectionCount() const;
    static void setupTargetTripleAndDataLayout(llvm::Module *, llvm::TargetMachine *);   // kept
};
```

```cpp
// runtime/src/jit/EcoJITTypes.h (new; LLVM-free; 11 keeps the file name)
namespace eco::jit {
struct JitSymbol { std::string name; uint64_t address = 0, size = 0; bool code = false; };
struct JitObject {
    std::string name;
    std::vector<std::pair<uint64_t, uint64_t>> code, data;   // [start, end) ranges
    std::pair<uint64_t, uint64_t> initArray{0, 0};
    std::vector<JitSymbol> symbols;
};
struct ObjectRecord;                     // Design 9, "The record" (defined here)
struct JitObjectListener {
    virtual ~JitObjectListener() = default;
    // Called on a compile thread (or the loading thread before main), one object at a time,
    // before any slot points into the object. The data stays valid for the engine's life.
    virtual void objectLinked(const JitObject &object) = 0;
};
// 15's shape, verbatim (15, "CompileThreadHooks"). Null members are skipped. They must not call
// into the engine, allocate on the Elm heap or block (M33e).
struct CompileThreadHooks {
    void (*threadStarted)() = nullptr;                       // first thing on a new compile thread
    void (*threadEnding)() = nullptr;                        // last thing before it ends
    void (*unitBegins)(const char *rootFunction) = nullptr;  // a name alive for the run
    void (*unitEnds)() = nullptr;                            // after publication, or failure
};
}
```

`linkObject` is the archived 14's `linkLate` for one object, plus the publication steps. Deleted:
`create(mlir::Operation *, ...)`, `lookup`, `lookupPacked`, `invokePacked`, `getStackMapData`,
`StackMapData`, `packFunctionArguments`, `EcoJITOptions::transformer` and `jitCodeGenOptLevel`.
`EcoJIT.h` no longer includes MLIR.

### 12. The lazy engine and the loader

The engine is two layers: an LLVM-free **scheduler** (threads, queue, unit states, waits,
totals, exit) and the **lazy engine** (the three stages, linking, the stub block).

```cpp
// runtime/src/jit/EcoUnitScheduler.h (new; LLVM-free)
namespace eco::jit {
enum class UnitState : uint8_t { NotStarted, InProgress, Published, Failed };
// The kind of work a queue item is. 05 uses Demand only; 06 adds a lower-priority kind.
enum class WorkKind : uint8_t { Demand };
struct LazyTotals {                      // 07's N6 plus 01's ops and before-main fields
    using Duration = std::chrono::steady_clock::duration;
    uint64_t functions = 0, units = 0;   // the plan (stub object and data unit not counted)
    uint64_t unitsLowered = 0, functionsLowered = 0;
    Duration unitTime{};                 // sum of lowering-plus-link wall time of those units
    uint64_t opsPlanned = 0, opsLoweredBeforeMain = 0, opsLoweredAfterMain = 0;
    uint64_t pauses = 0, pausesBeforeMain = 0;
    Duration pauseTotal{}, pauseTotalBeforeMain{}, pauseMax{};
};
class UnitScheduler {
public:
    // `work(u, requester)` makes and publishes unit u (the engine's three stages) and returns
    // true, or reports the failure itself and returns false. Runs on compile threads only.
    using Work = std::function<bool(uint32_t unit, uint32_t requester)>;
    UnitScheduler(uint32_t units, unsigned threads, size_t stackBytes, const CompileThreadHooks &,
                  Work work);
    // Queues every unit in `units` and returns when all are Published, or false if one Failed.
    bool runAll(std::span<const uint32_t> units);
    // The mutator's wait (Design 8): returns once `unit` is Published; waits for ever on Failed.
    void demand(uint32_t unit, uint32_t requester);
    void markMainStarted();
    LazyTotals totals() const;            // safe on any thread at any time
    void finishForExit();                 // 07's N5, below
    unsigned threads() const;
};
}
```

`unitBegins` receives the unit's head public name, a string owned by the program index and
alive for the run (15's `rootFunction`).

**The seam 06 splits (M35s).** The engine's `Work` for unit `u` is exactly three calls in a row,
`m = buildUnitModule(u)`, `lowered = lowerUnitModule(*m, request(u))`, `linkAndPublish(u,
std::move(lowered))`, in one function `LazyEngine::makeUnit(u, requester)`. 06 splits the
scheduler's single callback at the second call: a lowering callback (stages 1-2, returns a held
`LoweredUnit`) and a publishing callback (stage 3), with no change to the stages themselves.

**Queue and where 06 plugs in.** The queue holds items `{unit, requester, WorkKind}`; a compile
thread takes the highest-priority item, and items of one kind in arrival order. A unit's state
moves `NotStarted -> InProgress -> Published | Failed` under the scheduler's mutex; `demand`
queues a `NotStarted` unit and waits on its state for any other, so it already covers a unit that
another thread started. 06 adds a `WorkKind` of lower priority, the items it queues, and possibly
a state between `InProgress` and `Published` for a unit lowered but not yet published (published
only on demand, while the mutator is parked, M34). 05 designs no policy for it.

**Threads.** `--jit-threads=<n>` accepts 0..256; 0 means `min(std::thread::hardware_concurrency(),
kDefaultJitThreadsCap)`, at least 1, with `constexpr unsigned kDefaultJitThreadsCap = 8;` and
`constexpr unsigned kMaxJitThreads = 256;` in `EcoUnitScheduler.h` (M35f: 05 defines both, as it
lands first; 07 uses `kMaxJitThreads`; 06 raises the cap's value, not the rule). They are
`llvm::thread`s created with an explicit 8 MiB stack: MLIR translation, LLVM's optimiser and code
generation recurse deeply on large functions, one ORC link takes about 19 KiB (11), and platform
defaults differ (static musl's is small, 128 KiB UNVERIFIED); 8 MiB is the usual glibc main-thread
limit, reserved, not committed. In 05, lazy mode uses one compile thread at a time after `main` (one
request at a time); the others serve start-up, pinned units and eager mode. One large unit cannot
use several threads: a unit is one LLVM module, and splitting it would mean sub-objects calling each
other through stubs; the cap bounds a unit at about 4,096 ops plus its head.

**`finishForExit()`** (07's N5): idempotent, callable from an `atexit` handler on any thread. It
sets `closing_` under the mutex and waits until `inFlight` (units taken from the queue and not yet
`Published` or `Failed`) is 0. Afterwards no compile thread takes an item, a `demand` for a new
unit blocks for ever, and nothing more is recorded into `LoadOptions::stats`, `LazyTotals` or the
unit log, because Design 9 step 9 does all of a unit's recording before the `inFlight` decrement.
So `LoweringStats::print` may run. Exit paths that bypass `atexit` (`_Exit`) need nothing.

**Why 05 needs no before-exit hook.** 06 adds `eco_set_before_exit_hook` because its compile
threads work while the mutator runs, so `std::exit` can start destroying LLVM's function-local
statics under a running job before an `atexit` handler is reached. In 05 a compile thread works
only before `loadProgram` returns, or for a unit the parked mutator demanded. `std::exit` and a
return from `main` run on the mutator (`System.exit`, `eco_terminate_process`, the host's return),
and a parked mutator calls neither, so at every such exit `inFlight` is already 0 and idle compile
threads wait on the scheduler's condition variable without touching LLVM. Step 11 checks the
premise with a grep for `exit(` in `runtime/src` and `system-kernel/src` for any call that can
run on a thread other than the mutator (UNVERIFIED until then); if one exists, 05 defines
`eco_set_before_exit_hook` in `RuntimeExports.{h,cpp}` under 06's name and signature and calls
`finishForExit` from it, and 06 reuses it.

```cpp
// runtime/src/jit/EcoLazyEngine.h (new)
namespace eco::jit {
class UnitObjectCache;                   // 13's
// linkAndPublish failed before anything of the unit stayed linked (Design 9 step 6), so the unit
// may be linked again (13's R1). message() is the inner error's text.
class LinkLeftNoTrace : public llvm::ErrorInfo<LinkLeftNoTrace> {
public:
    static char ID;
    explicit LinkLeftNoTrace(std::string text) : text_(std::move(text)) {}
    void log(llvm::raw_ostream &os) const override { os << text_; }
    std::error_code convertToErrorCode() const override { return llvm::inconvertibleErrorCode(); }
private:
    std::string text_;
};
using LateFailure = std::function<void(llvm::StringRef function, llvm::StringRef error)>;
struct LazyEngineOptions {               // 13's name for these options
    unsigned threads = 0;                // --jit-threads; 0 automatic
    bool eager = false;
    std::string fatalPrefix = "eco-run: ";
    LateFailure lateFailure;             // 07; null: Design 14's default
    CompileThreadHooks compileThreadHooks;   // 15
    UnitObjectCache *unitCache = nullptr;    // 13; null: no cache
    LoweringStats *stats = nullptr;
    uint64_t epochMonotonicNs = 0;       // unit log epoch (07 passes processEpoch); 0: now
};
// On a compile thread lowering or linking a unit: the public name of the function whose call
// requested it (the head for start-up, pinned and eager units); empty otherwise. For the host's
// LLVM fatal-error handler (07's N7); 05 installs no such handler itself.
llvm::StringRef currentLoweringFunction();
class LazyEngine final : public ResolveTarget {
public:
    static llvm::Expected<std::unique_ptr<LazyEngine>> create(
        std::unique_ptr<mlir::MLIRContext>, mlir::OwningOpRef<mlir::ModuleOp> frozen,
        UnitPlan plan, ObjectLoweringOptions lowering, std::unique_ptr<EcoJIT> jit,
        LazyEngineOptions options);
    // Design 2 steps 6-8, then setResolveTarget(this). 08 registers its JitCode ranges (slab,
    // stub code, resolver) here and removes them in ~LazyEngine().
    llvm::Error start();
    // The three stages (13's R2).
    llvm::Expected<mlir::OwningOpRef<mlir::ModuleOp>> buildUnitModule(uint32_t unit);
    llvm::Expected<mlir::OwningOpRef<mlir::ModuleOp>> buildDataUnitModule();
    llvm::Error linkAndPublish(uint32_t unit, LoweredUnit lowered);
    uint64_t address(llvm::StringRef n) const;   // the stub of n
    void *resolve(uint32_t i) override;  // Design 8
    void markMainStarted();
    bool stackMapsComplete();            // the ready check (below); call on the mutator
    LazyTotals totals() const;
    void finishForExit();
    unsigned compileThreads() const;
    EcoJIT &jit();                       // 03's echoSessionErrors, codeSlabRange, ...
    static LazyEngine *running();        // the engine that is the resolve target, or null
    ~LazyEngine();                       // finishForExit, setResolveTarget(nullptr), joins threads
};
}
```

- `running()` reads the resolve target (one process-wide atomic pointer). One program runs at a time
  (`EcoRunner.hpp:10-12`); `create` fails if another engine is running.
- The `MLIRContext` is created with threading enabled and owned by the engine, with the module and
  the MLIR buffer, for the whole run (contract 3.1; 07's N2).
- **The ready check** (02, 07's N4) is `stackMapsComplete()`: true once every unit linked so far
  has added its stack map section and `verifySections()` passes; it also executes the
  serialising instruction of Design 9 on the calling thread.
- **Diagnostics** (07's N8, N9). The engine installs one MLIR diagnostic handler on its own
  context at creation; it routes each error to the unit of the calling thread (a `thread_local`
  pointer set during stages 1-2) and otherwise passes it on. `lowerUnitModule` sets a diagnostic
  handler on its own `LLVMContext` that records `DS_Error` diagnostics (an inline assembly error,
  for example) and makes the unit fail with their text, instead of LLVM's default handling. 05
  installs no `llvm::install_fatal_error_handler` or bad-alloc handler: the host owns those, and
  `currentLoweringFunction()` lets them name the function.

```cpp
// runtime/src/jit/EcoProgramLoader.h (the archived 05's file, reshaped; 07's N1-N4)
namespace eco::jit {
struct LoadOptions {
    unsigned optLevel = 2;                 // every unit; ECO_JIT_UNIT_MAX_OPS is read here too
    unsigned jitThreads = 0;               // --jit-threads, 0..256
    bool eager = false;                    // --eager, ECO_JIT_EAGER=1
    bool closedWorld = true;               // false is refused: Pipeline, "open world is not supported"
    bool verbose = false;
    LoweringStats *stats = nullptr;
    EcoJITOptions engine;                  // slab size, stack map, objectListeners (15)
    std::string fatalPrefix = "eco-run: ";
    LateFailure lateFailure;               // 07
    CompileThreadHooks compileThreadHooks; // 15
    UnitObjectCache *unitCache = nullptr;  // 13
    uint64_t epochMonotonicNs = 0;         // unit log epoch
};
struct LinkedProgram {
    std::unique_ptr<LazyEngine> engine;    // engine->jit() is the EcoJIT (07's N4 names EcoJIT here)
    int64_t (*entry)() = nullptr;          // the stub of eco_main
    void (*initGlobals)() = nullptr;       // the stub of __eco_init_globals, or null
    bool lazy = true;                      // false when eager, or by platform
    unsigned compileThreads = 0;           // the effective count
    unsigned pinnedUnits = 0;              // Design 8; 07 prints it under --verbose
    LazyTotals lazyTotals() const { return engine->totals(); }
    bool stackMapsComplete() const { return engine->stackMapsComplete(); }
    void finishForExit() { engine->finishForExit(); }
};
llvm::Expected<LinkedProgram> loadProgram(std::unique_ptr<llvm::MemoryBuffer> mlir,
                                          const LoadOptions &options);
// The one source of a run's lowering options (13 keys it): {optLevel, ObjectFlavour::Jit,
// unitMaxOpsFromEnvironment(), verbose}; loadProgram calls it.
llvm::Expected<ObjectLoweringOptions> objectLoweringOptionsFor(const LoadOptions &options);
// Blank-separated flags in eco-run's spelling: -O0..-O3, --eager, --jit-threads=<n> (0..256).
// The last occurrence wins. For ECO_RUNNER_FLAGS.
bool applyLoadFlags(llvm::StringRef flags, LoadOptions &options, std::string &error);
// Empty where lazy lowering is supported; otherwise "platform" (M33c).
llvm::StringRef lazyUnsupportedReason();
}
```

`entry` and `initGlobals` are stub addresses, valid when `loadProgram` returns (02); calling them
before `installStackMap` is the host's error. `lazyUnsupportedReason()` is empty on Linux x86-64
(glibc and static musl) and `"platform"` elsewhere; there `loadProgram` runs eager and 07 prints
`eco-run: lazy: off (platform)` with `--verbose`. `ECO_JIT_EAGER=1` sets `eager` (run-only, M23).
`ECO_SPLIT_COMPACT_CALLS` is ignored by the JIT, which always compacts (so it is not an input of a
unit object and needs no key, R08L-23).

### 13. Modes

| mode | units lowered before `main` | resolver | objects |
|---|---|---|---|
| lazy (default on Linux x86-64; M34 keeps it the default) | data, `__eco_init_globals`, `eco_main`, pinned units | used | the same in all modes |
| eager (`--eager`, `ECO_JIT_EAGER=1`, other platforms) | all, in parallel | never entered | the same |
| one function per unit (`ECO_JIT_UNIT_MAX_OPS=0`, or `=1`) | as the mode says | as the mode says | one function per object |

A cap of 1 also gives one function per unit: every function has at least one op, so a head plus
any callee exceeds 1. 0 is the canonical value in every plan (M35d); 1 gives the same plan. Because
the objects do not depend on the mode, 13's key needs no mode bit; it needs `ECO_JIT_UNIT_MAX_OPS`
(M23: `ECO_JIT_*` changes objects).

### 14. Errors (M33g)

"After the guest started" means after `loadProgram` returned (07's N3): `__eco_init_globals`,
effect-manager registration and the guest's code all count. Before that, a unit failure is
`loadProgram`'s error.

| when | where it shows | text |
|---|---|---|
| inside `loadProgram` (parse, pipeline, plan, symbols, slab, start-up and pinned units, eager units) | `LoweringError` with accessors `stage()` and `text()` (07 calls them); hosts map it as the archived 05's table did | `EcoRunner`: `Failed to create execution engine: <text>`; `ecoc`: same, status 1 |
| a unit after `loadProgram` returned (stage 1 or 2 error, an LLVM or MLIR error diagnostic, 03's per-unit check, the ledger, the slab, the link, an initialiser) | the compile thread | `lateFailure(function, error)` when set (07); otherwise Design 14's default below |
| an LLVM assertion or `report_fatal_error` | LLVM, then the host's handler (07), which reads `currentLoweringFunction()` | `SIGABRT` or the host's text |

`function` is the public name of the function whose call requested the unit. **One reporter:**
the compile thread that fails first takes a process-wide `std::atomic_flag`; any later failing
thread blocks for ever, and the mutator stays parked. **The default** (no `lateFailure`): write
`<fatalPrefix>cannot lower or link <function>: <error>` as one line on stderr, then
`std::cout.flush(); std::fflush(nullptr);` (the guest's buffered output must not be lost: with
stdout a pipe it is fully buffered, and `_Exit` does not flush; 07's `lateFailure` must do the
same), then `std::_Exit(125)`. `EcoRunner` sets `fatalPrefix = "EcoRunner: "` and no
`lateFailure`; each E2E program runs in its own child process (Current state 1).

**The late-failure fixture** is `test/codegen/jit_lazy_late_failure.mlir` (new, owned by 05): its
`main` calls, from a block that is not certain to run (so the callee is not in a start-up unit), a
function holding an `llvm.inline_asm` whose text is not a valid instruction. Code generation reports
the error through the `LLVMContext` handler, the unit fails, and the run ends with 125 and one line
naming the function and the assembler's message. 07 and 10 reuse this file, lazy and eager (M35b,
M35n); no other late-failure fixture exists. Because `eco-run` never permits primitive boxes (07's
SYS_009), the fixture boxes no primitive (REP_BOX_002): no `Int`, `Float` or `Char` value reaches a
boxed position (its RUN line passes `ecoc -forbid-primitive-boxes`, `ecoc.cpp:195-201`, which
withdraws `ecoc`'s permission as `eco-run` never grants it; the default build has
`ECO_FORBID_PRIMITIVE_BOXES` at 1, `allocator/BoxPolicy.hpp:26-27`), so it behaves the same under
`ecoc` and `eco-run`. There is no fault-injection variable (M34).

### 15. Memory (contract 3.7)

The module, the plan, the stub block and every published unit stay for the run. Expected costs:

- The frozen module: the up-front MLIR in memory (step 13 measures).
- Each unit object: at least three pages of slab (code, read-only, read-write groups; the GOT lands
  in read-write). The spike's stub object, three small sections, used 12 KiB. Bench's 6,524 units,
  if all were lowered, would use about 76 MiB of slab at that floor; RSS counts touched pages only.
- Per compile thread: one `LLVMContext` and module at a time.

Step 13 measures peak RSS of `ecoc -emit=jit` lazy and eager at -O0 and -O2 on Bench and, after a
bootstrap, of `-jit-load-only` on the compiler's MLIR, against `eco-boot-native`'s lowering peak.
The `eco-run` figures of contract 3.7 are 07's.

### 16. Hosts

**`EcoRunner`.** `Options` loses `enableOpt` and gains `unsigned optLevel = 0; unsigned jitThreads =
0; bool eager = false;` (02's `captureOutput` and `programThread` stay). The constructor applies
`ECO_RUNNER_FLAGS` with `applyLoadFlags` (error: every `run` returns `errorMessage =
"ECO_RUNNER_FLAGS: <error>"`). `Impl::run` calls `loadProgram(getMemBufferCopy(source), lo)` with
`fatalPrefix = "EcoRunner: "` and then 02's `runProgram` with these hooks: `installStackMap`
returns `linked.stackMapsComplete()` (on the mutator); `initGlobals` calls `linked.initGlobals`;
`beforeMain` calls `linked.engine->markMainStarted()` after 02's capture hook; `callMain` calls
`linked.entry()`. After `runProgram` returns (after `cleanupThread`) `finishForExit()` runs and
the `LinkedProgram` is destroyed, which joins the compile threads, removes the sections and frees
the slab.

**`ecoc -emit=jit`.** `runJIT` reads the input with `MemoryBuffer::getFile`, builds `LoadOptions`
from `ECO_RUNNER_FLAGS` (error: `ECO_RUNNER_FLAGS: <error>`, status 1) and `-opt`
(`optLevel = 2`), and calls `loadProgram`. New options: `-jit-arg=<s>` (repeatable; the guest's
argv after the program name, given to 02's `eco_set_guest_argv`, so 01's probes can run through
`ecoc`), `-jit-load-only` (stop after `loadProgram`, print `units: <total> lowered: <k> slab:
<bytes>`), and the emit action `-emit=unit-plan` (Design 3). It prints `main() returned: <n>`,
`Stack map: <k> sections` when `k > 0`, and `JIT execution completed successfully`.

**Closed world.** Both become closed world: the packed wrappers that forced open world are gone,
so the `-exe-reachability` refusal goes and `test/codegen/reach_jit_rejected.mlir` becomes
`reach_jit_closed_world.mlir` (it runs and checks the result). The archived 05's census decides
whether any fixture needs an `-jit-open-world` option; none is expected.

### 17. What is deleted (contract 3.6)

`BackendKind::JITInvokePacked` and its case (`EcoBackend.h:151-164`, `EcoBackend.cpp:5644-5661`);
the IR path of `EcoJIT` (Design 11); `EcoRunner::Impl::executeJIT` and `runPipeline`; `ecoc`'s IR
`runJIT` body; the `mlir::makeOptimizingTransformer` use. The whole-program `lowerMlirToObjects`
and the "JIT objects equal AOT objects" check are not created (they were the archived plan's).
`ECO_JIT_PATH=ir`, a temporary switch of steps 12-13, is deleted in step 14.

### 18. The unit log (`ECO_RUN_UNIT_LOG`, for 14)

`ECO_RUN_UNIT_LOG=<prefix>` (new; run-only by its prefix, never in 13's key) makes the engine
write five files. The four files 14 reads keep 14's format exactly (14, Contract changes item 1),
with columns only **appended** at the end of a row and no rows 14 does not define; everything else
goes into a fifth file 14 does not read. Unset, each event costs one predicted branch on a
`const bool`. Every row is formatted into a stack buffer and written with one `write(2)` on a file
opened `O_APPEND`, by the thread the event happens on, before the unit's `inFlight` decrement
(Design 9 step 9), so the files are complete on any exit path and nothing allocates on the Elm
heap. Times are seconds since the epoch (`epochMonotonicNs`, `CLOCK_MONOTONIC`), six decimals.

- `<prefix>.functions.csv`, when the plan is built: header `index,name,unit,ops`; one row per
  defined function (`ops` appended: the MLIR op count, the plan's cost).
- `<prefix>.plan.csv`, at the same time: first line `# eco-run unit plan v1 plan_hash=<16 hex>
  units=<n> functions=<n> max_ops=<cap>`, then header `unit,ops,members,refs` (14's): `members`
  the space-separated function indices in member order, `refs` the space-separated ascending ids
  of other units that the members call or take the address of, plus the units of functions named
  by the initialiser of any global the members reference, transitively through globals named by
  such initialisers (06: on Bench direct calls reach 5 functions, references through globals all).
  `plan_hash` is the first 8 bytes of SHA-256 over the units and their member names in order.
- `<prefix>.events.csv`: first line `# eco-run unit events v1 epoch_monotonic_ns=<n> level=<0-3>
  mode=<lazy|eager> threads=<n> plan_hash=<hex>`, then header
  `unit,trigger,requester_tid,request_s,start_s,lowered_s,published_s,released_s,thread,object_bytes,cache`
  (`cache` appended: `none` until 13, then `hit` or `miss`). Rows only for 14's triggers: `main`
  (unit -1, written by `markMainStarted`, the program thread's tid, its time in both `request_s`
  and `released_s`, other time columns empty), `start` (start-up and pinned
  units), `eager`, `call:<function index>` (a first call; `requester_tid` from `gettid()` in
  `eco_jit_resolve`). `thread` is the compile thread's number.
- `<prefix>.code.csv`: header `function,start,size` (14's): one row per body of a published unit
  (start in hex), written in Design 9 step 7, and one row `-2` for the stub object's code part.
- `<prefix>.objects.csv` (not read by 14): header
  `object,unit,code_start,code_size,data_start,data_size,link_s`: one row per linked object, with
  `object` = `stub`, `data` or `unit`, `unit` = -2, -3 or the unit id.

**Extending the format.** Only three extensions are allowed, and every reader must accept them: a
column appended at the end of a header and its rows; a `key=value` pair appended to a first line;
in `events.csv`, a new `trigger` value, which readers skip when they do not know it. 06 adds the
triggers `spec` and `exit`, the column `spec` after `cache`, and header keys this way.

Unit ids are assigned in plan construction order (Design 3: roots first), identical across
levels, modes, thread counts and cache use (CGEN_106).

### 19. AOT unchanged (M33j)

Every AOT change in this plan is a refactor: `buildSplitFacts` and the shared helpers, the flavour
field `inlineTls` (true for AOT, so the four sites compute the same value), the emission gate, and
fields that default to the AOT behaviour (`lazyUnit = nullptr`, `objectBuffer = nullptr`,
`hiddenProgramDecls = false`). Step 0 records object hashes of both the open-world and the
closed-world paths; steps 1-4, 6 and 14 compare.

## Implementation steps

Common setup for every step:

```sh
mkdir -p /tmp/eco-jit-08; cd /tmp/eco-jit-08; ulimit -c 0
B=/work/build; C=$B/runtime/src/codegen; T=$B/test
```

Each build is `cmake --build $B --target <t> 2>&1 | tee <file>`; each test command runs once, into
a file. "The suites" below means, each once: `$T/test --filter elm`, `$T/test --filter codegen`
and `$T/stress-test` (build them by name: `cmake --build $B --target test stress-test`; they are
not in ALL). After every step the tree builds and the suites have step 0's totals. The full gate
and `ECO_HEAP_VALIDATE` run only at the end, on the user's go.

### Step 0: baselines

1. AOT object hashes (M33j), for `Bench.mlir` and `HttpEcho.mlir` from `$B/eco-system-examples/`,
   at `-O 0` and `-O 2`: open world, `$C/eco-boot-native <in> --emit=obj -O <l> -o
   aot-before/<name>-O<l>.o`; closed world, the same with `--internalize-keep=main,__eco_init_globals`
   (`eco-boot.cpp:264`, `:515`); and `ECO_MLIR_SPLIT=0` for one of them. `sha256sum` into
   `aot-before.txt`. Also `ECO_MLIR_SPLIT_OWNERS=1` census output of Bench into `owners-before.txt`.
2. The suites, with `/usr/bin/time -f %e` on the elm run (wall `T0`); record totals and failure
   sets in `/tmp/eco-jit-08/NOTES.txt`.
3. 01's start-up session with engines `aot` and `ecoc-jit` (`startup.py --engines=aot,ecoc-jit
   pre-08`) if 01 has landed; otherwise `ecoc Bench.mlir -emit=jit` and `-emit=jit -opt` wall and
   peak RSS with `/usr/bin/time -f "%e %M"`.

### Step 1: pipeline helpers

Files: `runtime/src/codegen/EcoPipeline.{h,cpp}`, `runtime/src/codegen/EcoNativeDriver.cpp`.

Add `eco::closedWorldPipelineOptions()` (`capClosedWorld = true`, `capRoots = {"main",
"__eco_init_globals"}`, reachability on, as `EcoNativeDriver.cpp:107-137` sets them) and
`eco::runEcoToLLVMPipeline(ModuleOp, const EcoPipelineOptions &, LoweringStats *, bool
applyCLOptions = false)` (the body of `runPipeline`: a `PassManager`, CL options when asked, the
verifier off unless `ECO_LOWERING_VALIDATION`, stats instrumentation, `buildEcoToLLVMPipeline`,
run). `EcoNativeDriver.cpp`'s `runPipeline` calls them.

Check: build `eco-boot-native ecoc`; step 0.1's hashes equal (both worlds).

### Step 2: object flavour and in-memory emission

Files: `EcoBackend.{h,cpp}`, new `runtime/src/codegen/EcoObjectLowering.h`.

1. `EcoBackendJob::inlineTls` (default true); the four sites (`:5358`, `:5374`, `:5375`, `:5386`)
   use `job.inlineTls && job.kind == BackendKind::EmitObjectFile`.
2. `EcoObjectCodegenOptions { bool dwarfUnwindAlways = false; }`, a new defaulted parameter of
   `createEcoTargetMachine`; `dwarfUnwindAlways` sets `MCOptions.EmitDwarfUnwind = Always`.
3. `EcoBackendJob::objectBuffer` (`llvm::SmallVectorImpl<char> *`, default null): when set,
   `emitObjectFile` writes there; the gate at `:5631` becomes `!job.objectFilePath.empty() ||
   job.objectBuffer`.
4. `EcoObjectLowering.h`: `ObjectFlavour { Linker, Jit }`, `ObjectLoweringOptions { unsigned
   optLevel; ObjectFlavour flavour; unsigned unitMaxOps; bool verbose; }`, `LoweringStage { Parse,
   Pipeline, Plan, Symbols, Backend, Link }`, `LoweringError` (an `llvm::ErrorInfo` with private
   fields and the accessors `LoweringStage stage() const` and `const std::string &text() const`;
   `message()` is the text).

Check: build `eco-boot-native ecoc EcoRunner`; hashes equal; the suites.

### Step 3: one place for the lowering code (library reorganisation)

Files: `runtime/src/codegen/CMakeLists.txt`, `test/CMakeLists.txt` (only if the check needs it),
new `runtime/src/jit/EcoProgramLoader.{h,cpp}` (empty namespace for now).

No behaviour changes. `ecoc` and `EcoRunner` compile their own `EcoBackend.cpp`,
`EcoPipeline.cpp`, `LoweringStats.cpp` (`runtime/src/codegen/CMakeLists.txt:405-411`,
`:520-526`), while `EcoSplit.cpp` exists only in `EcoNativeDriverStatic` (`:797-803`); every later
step needs `EcoSplit.cpp` and new files in `test`, `ecoc` and `EcoRunner` together.

1. New CMake library `EcoProgramLoader` (STATIC, in `runtime/src/codegen/CMakeLists.txt` after
   `EcoNativeDriverStatic`, inside the same `if`): sources `../jit/EcoProgramLoader.cpp`,
   `../jit/EcoJIT.cpp`, `RuntimeSymbols.cpp`, `../jit/JitEngineSymbols.cpp` (03's file, which
   moves with `RuntimeSymbols.cpp`); `target_link_libraries(EcoProgramLoader PUBLIC
   EcoNativeDriverStatic EcoJitSymbols LLVMOrcJIT)`; include directories and exception flags as
   the archived 05's block. Every later step adds its new `.cpp` files to `EcoProgramLoader` (the
   `runtime/src/jit/` files) or to `EcoNativeDriverStatic` (the `runtime/src/codegen/` lowering
   files), and to nothing else.
2. `ecoc` and `EcoRunner` drop `EcoBackend.cpp`, `EcoPipeline.cpp`, `LoweringStats.cpp`,
   `RuntimeSymbols.cpp`, `../jit/JitEngineSymbols.cpp` and `../jit/EcoJIT.cpp` from their source
   lists and link
   `EcoProgramLoader` (`EcoRunner`: `PUBLIC`).
3. `test` whole-archives `EcoRunner` (`test/CMakeLists.txt:314-324`) and relies on the weak
   stand-ins of `runtime/src/codegen/eco_native_stub.cpp` for the driver's `eco_native_*`
   functions (`:268-275`). `EcoNativeDriverStatic` now arrives through `EcoRunner`'s link
   interface, outside the whole-archive group, so its `EcoNativeDriver.o` member is pulled only
   if a symbol only it defines is referenced; after step 1 none is. The check confirms it.

Check: build `ecoc EcoRunner test stress-test eco-boot-native`; `grep -c whole-archive
$B/test/CMakeFiles/test.dir/link.txt` and its position show `EcoNativeDriverStatic` outside the
group; `nm $T/test | grep ' eco_native_'` shows only `W` (weak) entries; the suites, including
`NativeDriverEmptyBytesTest` (in `--filter elm`); hashes equal.

### Step 4: EcoSplit in two layers

Files: `EcoSplit.{h,cpp}`; new `test/jit/EcoSplitUnitModuleTest.cpp` (added to `test`'s sources in
`test/CMakeLists.txt`).

1. Move the whole-module part of `buildPartitions` (`:341-460`, the owner-independent facts of
   `:470-560`, plus a per-function import closure) into `buildSplitFacts`; the per-partition
   roles, declarations and module construction (`:463`, `:564-725`) into a static helper with an
   owned-ops mode (`Move` or `Clone`) and a sparse role set (Design 4, "Cost per unit").
   `buildPartitions` = facts + LPT owners + helper(`Move`) + the serial moves, in today's order.
2. `cloneUnitModule` = sparse roles for `spec.owned` + helper(`Clone`).
3. `EcoSplit.h`: fix the stale comment `:75-80` (the split runs at -O0 since PR 43); document the
   new functions.

Check: hashes equal; `ECO_MLIR_SPLIT_OWNERS=1` census of Bench equals `owners-before.txt`;
`$T/test --filter EcoSplitUnitModule` passes; the suites.

### Step 5: the unit plan

Files: new `runtime/src/codegen/EcoUnitPlan.{h,cpp}` (into `EcoNativeDriverStatic`); `ecoc.cpp`;
new fixtures `test/codegen/unit_plan_certain.mlir`, `unit_plan_cap.mlir`.

1. Design 3, with `lazyCallable` (Design 8). Post-dominators with the iterative algorithm on block
   indices; SCCs with an iterative Tarjan; per function in `eco::forEachChunk`.
2. `ecoc -emit=unit-plan`: prints `unit <k> ops <n>: <member> <member> ...` per unit, then
   `units: <total>`.

Check: the fixtures pass; `ecoc Bench.mlir -emit=unit-plan --exe-reachability` gives 6,524 units
at the default cap, as the spike (Current state 7), or the difference is explained in NOTES.txt;
the `  unit plan` row below 0.2 s; the suites.

### Step 6: lowering a unit; the dump tool

Files: new `runtime/src/codegen/EcoUnitLowering.{h,cpp}` (into `EcoNativeDriverStatic`);
`EcoBackend.{h,cpp}` (`lazyUnit`, `renameLazyUnitBodies`, `externalNames`); new
`runtime/src/codegen/EcoNativeLowerCheck.cpp` and CMake target `eco-native-lower-check`
(`add_llvm_executable`, `EXCLUDE_FROM_ALL`, linking `EcoNativeDriverStatic`).

1. Design 5 and 6 as free functions: `UnitRequest`, `lowerUnitModule`, `GcLeafLedger`, and a
   test-facing `buildUnitModuleFor(module, facts, plan, u)` that the engine's stage 1 wraps later.
2. `eco-native-lower-check <in.mlir> -O<l> --out=<dir> [--unit-max-ops=<n>] [--units=<k,...>]`
   (the archived 05's name, kept for 12 and 15; now a dump and inspection tool): runs Design 2
   steps 1-4 and writes `<dir>/plan.txt`, `<dir>/unit-<k>.o` for every unit (or the listed
   ones) and `<dir>/data.o`, lowered in parallel with `ObjectLoweringOptions` (12 adds
   `--jit-inline-tls`). Step 9 adds `<dir>/stubs.bin` and `<dir>/stubs.txt`.

Check: for one E2E fixture, `eco-native-lower-check`; `llvm-nm` shows `__eco_body.*` definitions,
hidden undefined `n` references and no `n` definitions; `llvm-readelf -r` shows `PC32` for
globals; two runs give byte-identical objects (13's R3); hashes equal; the suites.

### Step 7: the code slab and the object engine

Files: new `runtime/src/jit/CodeSlab.{h,cpp}`, `runtime/src/jit/EcoJITTypes.h`;
`runtime/src/jit/EcoJIT.{h,cpp}`; new `test/jit/JitObjectsTest.cpp`.

1. `CodeSlab` as the archived 05, plus `freeBytes()`.
2. `EcoJIT`: `create(const EcoJITOptions &)`, `defineAbsolute`, `linkObject` (Design 9 steps 1-5:
   capacity check, `ResourceTracker`, record, stack map section, listeners), `announceObject`,
   `lookupAll`, `expectExternalNames`, `checkUnitSymbols`, `codeSlabRange`,
   `stackMapSectionCount`. The IR `create` and its `StackMapListener` stay until step 14 (two
   constructors, one class). 03's process-symbol rules apply to both.

Check: build; `$T/test --filter JitObjects` (Tests); the suites.

### Step 8: the scheduler

Files: new `runtime/src/jit/EcoUnitScheduler.{h,cpp}`; new `test/jit/UnitSchedulerTest.cpp`; new
directory `test/jit-scheduler-tsan/` with `CMakeLists.txt` and `scheduler_race.cpp`, target
`jit-scheduler-tsan` (`EXCLUDE_FROM_ALL`), added with `add_subdirectory` in `test/CMakeLists.txt`.

1. `UnitScheduler` (Design 12): queue, states, `demand`, `runAll`, threads with 8 MiB stacks,
   hooks, totals, `finishForExit`.
2. `jit-scheduler-tsan` compiles `EcoUnitScheduler.cpp` and the driver alone, LLVM-free, with
   `-fsanitize=thread` on both compile and link (as `test/gc-heap-tsan/` builds its own
   drivers). The driver runs 10,000 units with a fake `Work` (sleeps 0-50 us, writes a slot
   array with release stores), one demanding thread reading slots with acquire loads, 1, 2 and 8
   compile threads, `finishForExit` at random points from another thread.

Check: `$T/test --filter UnitScheduler`; `cmake --build $B --target jit-scheduler-tsan &&
$B/test/jit-scheduler-tsan/jit-scheduler-tsan 2>&1 | tee s8-tsan.txt` prints `ok` and no
`WARNING: ThreadSanitizer`; the suites.

### Step 9: stub block and resolver

Files: new `runtime/src/jit/EcoStubBlock.{h,cpp}`, `EcoJitResolver.cpp`; `JitEngineSymbols.cpp`
(03's file: fill `kEngineSymbols` with `eco_jit_resolve` and `__eco_jit_resolver`);
`EcoNativeLowerCheck.cpp` (stub dump); new `test/jit/JitStubTest.cpp`.

1. Design 7 (layout, CIE/FDE bytes, symbols, `JitObject` of the stub object) and Design 8
   (resolver, `eco_jit_resolve` against a `UnitScheduler`).
2. `JitStubTest` builds the spike's program without MLIR: an `EcoJIT`, a stub block for
   `f`, `g`, `h`, a scheduler whose `Work` compiles the spike's `unitB.ll`-shaped IR in process
   (`createEcoTargetMachine`, emission into a buffer) and links it with `linkObject`, and a test
   `ResolveTarget` (Design 8) in place of the engine, which does not exist until step 10.

Check: `$T/test --filter JitStub` (Tests, including the CIE/FDE parse); `eco-native-lower-check`
on one fixture writes `stubs.bin` and `stubs.txt` (offsets and names, for inspection); the suites.

### Step 10: the lazy engine and the loader

Files: new `runtime/src/jit/EcoLazyEngine.{h,cpp}`; `runtime/src/jit/EcoProgramLoader.{h,cpp}`;
new `test/jit/JitLazyTest.cpp`; new fixtures `test/jit/lazy_*.mlir`.

1. `LazyEngine` (stages, `linkAndPublish`, start-up order, pinned units, ledger, initialisers,
   per-unit check), `loadProgram`, `applyLoadFlags`, `lazyUnsupportedReason`. Hosts unchanged.

Check: `$T/test --filter JitLazy` (Tests, rows `JitLazy/Basic` to `JitLazy/Initialisers`); the
suites.

### Step 11: diagnostics, totals, unit log, exit

Files: `EcoLazyEngine.cpp`, `EcoUnitLowering.cpp`, `EcoUnitScheduler.cpp`; `JitLazyTest.cpp`.

1. Design 12 "Diagnostics", `LazyTotals` complete, `timelineMark`, stats phases, the unit log
   (Design 18), `currentLoweringFunction`, `finishForExit` wiring, the late-failure default.

2. The exit premise of Design 12 ("Why 05 needs no before-exit hook"): `grep -rn
   '\b_\?exit(' runtime/src system-kernel/src elm-kernel/src` and, for each call, whether it
   can run on a thread other than the mutator; the result goes into NOTES.txt, and a call that can
   adds `eco_set_before_exit_hook` to this step (Design 12).

Check: `$T/test --filter JitLazy` (rows `JitLazy/Diagnostics` to `JitLazy/SlabFull`); the suites.

### Step 12: the hosts

Files: `EcoRunner.{hpp,cpp}`; `ecoc.cpp`; `test/codegen/CodegenIsolatedTest.hpp` (`not
--status=<n>`); `test/codegen/reach_jit_rejected.mlir` -> `reach_jit_closed_world.mlir`; new
`test/codegen/jit_lazy_late_failure.mlir`, `jit_lazy_gc_across_units.mlir`, `jit_flags_bad.mlir`.

1. Hosts as Design 16. Until step 14, `ECO_JIT_PATH=ir` keeps today's IR flow in both hosts.
2. The RUN harness gains `not --status=<n>` (new): the command must exit with status `n`
   (`CodegenIsolatedTest.hpp:13-14` checks only zero, non-zero and crash today).
3. The census, each once: `ECO_JIT_PATH=ir $T/test --filter codegen`, then `$T/test --filter
   codegen`; equal failure sets to step 0, except fixtures that change for closed world (handled
   as the archived 05's step 6.5).

Check: the census; the legs of Tests.

### Step 13: measurements

Files: NOTES.txt; `local-dev/bench-run-history/bin/startup.py` and `compare.py` (01's scripts) only
if step 13.1 finds a defect (M29: a change to earlier code is this plan's step). Run on a quiet
machine (load below 1.0 at each start); each command once.

1. **Scripts (01's, checked, not added).** 01 already defines the engines `ecoc-lazy` and
   `ecoc-eager` (`ecoc <mlir> -emit=jit [-opt] -jit-arg=<arg>...` with `ECO_RUNNER_FLAGS` and
   `ECO_RUN_UNIT_LOG`, detected through `ecoc --help` listing `-jit-arg`), their columns from the
   unit log (`to_main_s` from the `main` row, measured from the spawn; pauses per `call:` row;
   `units_exit`) and `compare.py rules --lazy-engine/--eager-engine`. This step runs one
   `startup.py --programs=bench --probes=bench/list --engines=ecoc-lazy,ecoc-eager check08` and
   compares its `to_main_s`, pause count and `units_exit` with the unit log of the same run by
   hand; a mismatch is fixed in 05's unit log if 05 writes it wrong, otherwise reported to 01's
   owner (M29: the fix is this step's).
2. **Stub cost.** Fixture `test/jit/lazy_stub_call.mlir`: `main` loops 2e8 times calling a small
   non-inlined `@callee` and returns the sum. `ECO_JIT_UNIT_MAX_OPS=0` (callee in another unit:
   RuntimeDyld's stub and eco's stub) against the default cap (callee in `main`'s unit: direct
   call); `ecoc -emit=jit -opt`. Report ns per call of the difference.
3. **Per-unit costs.** With `ECO_RUN_UNIT_LOG`, eager Bench at -O0 and -O2, `--jit-threads=1`: the
   lowering time of the smallest units (the per-unit fixed cost; spike 6 says 0.66 ms and 1.72 ms
   for code generation alone), the sum of link times (`objects.csv`), and units per second.
4. **Cap default.** For caps 0, 256, 1024, 4096, 16384 and 4294967295: `startup.py
   --unit-max-ops=<cap> --programs=bench --probes=bench/list,bench/ep1 --modes=dev,optimized
   --engines=ecoc-lazy cap<cap>` (`exit_s`, pauses), and `ECO_JIT_UNIT_MAX_OPS=<cap> $T/test
   --filter elm` wall, lazy. Rule: the default is the smallest cap whose results are within 2 % of
   the best cap's; ties go to the smaller cap. Write it into `kDefaultUnitMaxOps` and the rows.
5. **Lazy against eager, and JIT code against AOT.** `startup.py --programs=hello,bench
   --probes=hello/run,bench/list,bench/ep1,bench/ep --modes=dev,optimized
   --engines=aot,ecoc-lazy,ecoc-eager l08`, then `compare.py rules --lazy-engine=ecoc-lazy
   --eager-engine=ecoc-eager --startup <id>` for LZ-S and LZ-L. Steady state: for `bench/ep`
   (about 40 s of work), `ecoc-eager`'s `exit_s - to_main_s` against `aot`'s `exit_s`, per mode.
6. **Memory.** `/usr/bin/time -f "%e %M"` for `ecoc -emit=jit -jit-load-only` (lazy and eager)
   and `ecoc -emit=jit` on Bench at -O0 and -O2, and `eco-boot-native --emit=obj` on the same input.
7. **The compiler (owed to a bootstrap).** Only when `--target bootstrap` has run on the user's go
   and written `build/compiler/build-kernel/bin/eco-compiler-boot.mlir`: `ecoc <it> -emit=jit
   -jit-load-only` eager at -O0 and -O2 with `/usr/bin/time` (the only scale test of the stub
   block, ORC symbol counts and slab use before 07), and `-emit=unit-plan` statistics. Without a
   bootstrap these rows are recorded as "owed" in NOTES.txt and in the acceptance report.
8. **04's snapshot cost.** With `ECO_JIT_UNIT_MAX_OPS=0` and `stress-test`'s heaviest program under
   a tiny nursery (`ECO_HEAP_CONFIG` pointing at `test/support/heap-tiny-nursery.json` when 10 has
   made it, otherwise a JSON written to `/tmp/eco-jit-08/tiny.json` with the smallest nursery 04's
   tests use), measure the time spent in `addSection` (04's two-level snapshot: a `recent` level
   rebuilt per add, merged into `base` every 256 adds) and in the walk's map lookups, with 04's
   stats or a temporary counter. Above 1 % of wall: record it and report to the master (04's
   design is the remedy's owner); 05 changes no allocator code.

Check: NOTES.txt holds every number; Acceptance holds or the step's stop rule applies.

### Step 14: delete the IR path; docs; rows

Files: `EcoJIT.{h,cpp}`, `EcoBackend.{h,cpp}`, `EcoRunner.cpp`, `ecoc.cpp`,
`design_docs/invariants.csv`, `THEORY.md` (the JIT paragraph, if any names `invokePacked`; grep),
this plan's front matter.

1. Design 17's deletions; `ECO_JIT_PATH` goes.
2. Rows (Invariants and documentation).
3. Front matter `status: done` when the acceptance criteria hold.
4. Commit message, following `GITSTYLE.md`, with no tool or assistant attribution trailers:

   ```
   jit: lower functions lazily on first call behind stubs

   EcoRunner and ecoc -emit=jit run the whole-program MLIR pipeline once, closed world, keep
   the LLVM-dialect module, and lower units (a function and its certain-to-run callees) on
   first call on compile threads, linking them into a code slab on RuntimeDyld. The eager
   mode lowers every unit before main. AOT output is unchanged.
   ```

Check: hashes equal; `cmake --build $B --target check 2>&1 | tee s14-check.txt` (C++ only)
green; the legs of Tests; then, on the user's go, `--target full` and the
`ECO_HEAP_VALIDATE` gate.

## Tests

| file (new unless noted) | assertion | command | CMake target |
|---|---|---|---|
| `test/jit/EcoSplitUnitModuleTest.cpp` | for a fixture module, `cloneUnitModule` of every unit leaves the source module's printed form unchanged; a unit module verifies; its declarations of program symbols are hidden and are exactly the referenced ones; 8 threads extracting all units at once give the same printed modules as one thread | `$T/test --filter EcoSplitUnitModule` | `test` |
| `test/codegen/unit_plan_certain.mlir` | `-emit=unit-plan`: a callee in a block every path passes through joins the caller's unit; one in an `if` arm does not; one in a loop body entered from the entry block does; one after `llvm.unreachable` only does not | `$T/test --filter codegen` | `test` |
| `test/codegen/unit_plan_cap.mlir` | `ECO_JIT_UNIT_MAX_OPS=0` and `=1` print one function per unit; a cap smaller than a head keeps the head alone; `ECO_JIT_UNIT_MAX_OPS=x` fails naming the variable | same | `test` |
| `test/jit/JitObjectsTest.cpp` | `EcoJIT` links two objects and an absolute symbol; a hidden global declared in one and defined in the other links by `PC32`; each object's stack map section is in `globalStackMap()`; listeners see each object once; **slab full**: with a 1 MiB slab, linking objects until the check refuses returns an error containing `ECO_RUN_CODE_SLAB_MB` and the process is still alive (no `LLVM ERROR`); **relink**: an object with an unresolvable symbol fails, then the same object with the symbol defined links (no `duplicate definition`); the failure text contains the missing name | `$T/test --filter JitObjects` | `test` |
| `test/jit/UnitSchedulerTest.cpp` | `demand` of a published unit returns at once; two demands of one unit lower it once; `runAll` reports a failure; `finishForExit` returns only after an in-flight unit is published; totals add up; hooks called once per thread and unit | `$T/test --filter UnitScheduler` | `test` |
| `test/jit-scheduler-tsan/scheduler_race.cpp` | Step 8.2's driver: no ThreadSanitizer report, every slot read after `demand` holds its body value | `$B/test/jit-scheduler-tsan/jit-scheduler-tsan` | `jit-scheduler-tsan` |
| `test/jit/JitStubTest.cpp` | the spike's 18-argument call through stub, lazy entry and resolver returns 972887654322; the second call does not enter `resolve`; `_Unwind_Backtrace` inside `resolve` reaches the caller's body; `[rbp+8]` inside `resolve` is a return address in the caller (frame rule); the CIE/FDE bytes parse with `DWARFDebugFrame` to Design 7's program; a stub's `JitObject` lists every `__eco_slot.*` | `$T/test --filter JitStub` | `test` |
| `test/jit/JitLazyTest.cpp` (`JitLazy/*`) | `Basic`: an MLIR fixture whose `main` calls `f` (another unit) with 8 `i64` and 10 `f64` arguments returns the exact sum; `f` is lowered only after the call; eager gives the same result with `resolve` never entered. `Pinned`: a function with a `vector<4xf32>` parameter is published before `main` and runs in lazy mode. `Ledger`: a forged unstamped leaf fails with CGEN_072's text. `Initialisers`: with `ECO_CALL_CENSUS=1` the census registration runs once per unit, before its slots change. `Diagnostics`: `lowerUnitModule` of a unit with invalid inline assembly returns an error holding the assembler's message, with no LLVM abort (the end-to-end path is `jit_lazy_late_failure.mlir`). `Totals`: `lazyTotals()` matches the unit log. `UnitLog`: the five files parse; `plan_hash` equal across `-O0`, `-O2`, `--eager`, `--jit-threads=1`; unset makes no file. `Exit`: `finishForExit` during a long lowering returns after it, and afterwards the totals and the unit log do not change. `SlabFull`: with a slab sized to hold the start-up units only, `linkAndPublish` of a large unit returns an error naming `ECO_RUN_CODE_SLAB_MB`, the process is alive, and the unit's slots still point at their lazy entries. `NoGcInResolve`: `nm` of `EcoJitResolver.cpp.o`, `EcoUnitScheduler.cpp.o`, `EcoLazyEngine.cpp.o` lists no `eco_alloc*`, `__eco_safepoint_poll` or `Elm::Allocator` symbol | `$T/test --filter JitLazy` | `test` |
| `test/codegen/jit_lazy_gc_across_units.mlir` | with `ECO_JIT_UNIT_MAX_OPS=0` and `ECO_NURSERY_BULK_CLEAR=1`, a program allocating in a 3-deep chain of units, collecting in the innermost, returns the right value | `$T/test --filter codegen` | `test` |
| `test/codegen/jit_lazy_late_failure.mlir` (negative; the M33g control) | `not --status=125 ecoc -emit=jit`; stderr has exactly one line `eco-run: cannot lower or link <fn>: ` with the assembler's message; stdout has the output `main` printed before the call and no `main() returned` | same | `test` |
| `test/codegen/jit_flags_bad.mlir` (negative) | `ECO_RUNNER_FLAGS=--split=4` fails with `ECO_RUNNER_FLAGS: ` and the flag | same | `test` |
| `test/codegen/reach_jit_closed_world.mlir` (renamed) | `-emit=jit --exe-reachability` runs and prints the result | same | `test` |
| `test/jit/lazy_stub_call.mlir` | step 13.2's fixture; checked for its result only in the suite | same | `test` |

The legs, from step 12 on, each once:

```sh
$T/test --filter elm 2>&1 | tee leg-lazy-elm.txt
ECO_RUNNER_FLAGS=--eager $T/test --filter elm 2>&1 | tee leg-eager-elm.txt
ECO_JIT_UNIT_MAX_OPS=0 $T/test --filter elm 2>&1 | tee leg-unit0-elm.txt
$T/stress-test 2>&1 | tee leg-lazy-stress.txt
ECO_RUNNER_FLAGS=--eager $T/stress-test 2>&1 | tee leg-eager-stress.txt
ECO_JIT_UNIT_MAX_OPS=0 $T/stress-test 2>&1 | tee leg-unit0-stress.txt
$T/test --filter codegen 2>&1 | tee leg-codegen.txt
```

After step 14 the same legs run through `check` (`ECO_RUNNER_FLAGS=--eager cmake --build $B
--target check`), and `full` on the user's go.

## Acceptance criteria

1. Steps 0-14 done; every check passed; NOTES.txt holds every measurement.
2. The seven legs have step 0's totals (no new failure) in lazy, eager and cap-0 modes.
3. AOT objects hash-identical to step 0, open and closed world (M33j).
4. **Stubs:** a call through a stub costs at most 1.0 ns more than a direct call (step 13.2;
   spike: 0.24 ns).
5. **Lazy against eager on Bench** (step 13.5, both modes): LZ-S passes for `bench/list` (01's
   bar 0.80; M35a). `hello/run`'s LZ-S and LZ-L for `bench/ep1` and `bench/ep` (lazy `exit_s` at
   most 1.10 x eager `exit_s` + 0.25 s) are **recorded, not gated**: 06 gates LZ-L (M35a). Time to
   `main` (`to_main_s`), time to first output, `exit_s`, and the pause count, total and longest
   pause are recorded per probe, engine and mode.
6. **JIT code against AOT** (early warning for 07's T-05): eager steady state of `bench/ep`
   (`exit_s - to_main_s`) at most 1.10 x `aot`'s, per mode. Recorded either way.
7. The JIT E2E suite wall, lazy, at most step 0's `T0`.
8. Peak RSS recorded for every row of step 13.6; eager peak at most 1.3 x `eco-boot-native`'s
   lowering peak at the same level and threads.
9. The compiler rows of step 13.7 recorded, or recorded as owed to a bootstrap.
10. CGEN_103, CGEN_106 and HEAP_102 rows present with the text below; `grep -c` of each row name
    in `design_docs/invariants.csv` is 1.
11. Rows carry the LLVM assertion mode where they cite a time (`llvm-config --assertion-mode`, ON
    today, M31 U4).

**Stop rule.** 05 lands `done` when criteria 1-11 hold, whatever LZ-L shows (M35a: 06 must make
LZ-L pass). If 5 (LZ-S on `bench/list`), 6 or 7 fails: keep the numbers, set `status: partial`
with `remaining: "lazy cost bars"` and the failing bar, and report to the master with the levers
of Risks rows 1 and 2 and the pause data. Nothing else is weakened to make a bar pass.

## Invariants and documentation

Rows read before this work: REP_* (representations unchanged: units are lowered by the same
pipeline), HEAP_020 (stack-map roots), HEAP_034 (inline allocation: `allowTls` false for JIT),
HEAP_035 (CAF slots rooted by `eco_caf_promote`: unchanged, the slots are in the data unit),
HEAP_082 (production nursery in tests: `EcoRunner::reset` unchanged), CGEN_072 (GC-free stamps:
the ledger), CGEN_073 (frame pointers: same worker), CGEN_074 (capacity hoisting: closed world,
as AOT), CGEN_081 (closed world: now for the JIT too), CGEN_083 (EcoSplit: refactored, unchanged
behaviour).

Rows to edit:

- CGEN_081: add "The JIT (`eco::jit::loadProgram`) is closed world too (plans/eco-run-jit-05-lazy-engine.md)".
- CGEN_083: replace "-O>0" with "any -O level" (stale since PR 43, index Part 1) and add "a lazy
  unit is built by `cloneUnitModule`, which clones and never changes the source module".
Rows to check, not edit (their plans already carry 05's sentence; step 14 greps each and edits
only if the landed row lacks it):

- CGEN_102 (03's): the up-front check over `eco::externalDeclarationNames` and the per-unit check
  over `eco::collectExternalNames` before each unit's link.
- HEAP_104 (02's): the lazy engine links the data unit, the units of `__eco_init_globals` and
  `eco_main` and the pinned units before `runProgram`, and `stackMapsComplete` is the ready check.
- HEAP_100 (04's): a JIT adds a unit's section after the link and before the stores that make its
  functions reachable; its unwind data may be registered first.

Rows to add (six `;`-separated fields):

```
CGEN_103;MLIR_Codegen;ObjectFlavour;enforced;JIT objects are produced by the AOT partition worker (runEcoBackend with EcoBackendJob::partition) and differ from AOT objects only in their flavour: inlineTls false (the TLS bump state and root-stack cursor are reached by calls because RuntimeDyld mis-links initial-exec TLS) and on Apple dwarfUnwindAlways, plus for lazy units the renaming and hidden declarations of CGEN_106. The target CPU is pinned (kEcoTargetCPU) in both. Changing either flavour field changes the objects and so the JIT cache key (plans/eco-run-jit-05-lazy-engine.md);EcoBackend.cpp|EcoBackend.h|EcoObjectLowering.h|EcoUnitLowering.cpp
CGEN_106;MLIR_Codegen;JitLazyUnits;enforced;The JIT runs the whole-program MLIR pipeline closed world once and then never changes the LLVM-dialect module. buildUnitPlan cuts it into units deterministically from that module alone: a head plus its certain-to-run callees (blocks on every entry-to-return path and loops containing or entered from them) not already placed and within ECO_JIT_UNIT_MAX_OPS ops (0 or 1 = one function per unit) with heads in the order __eco_init_globals then main (DFS over direct calls) then the rest by name. Every defined function is in exactly one unit. The unit plan and unit ids do not depend on the optimisation level or --eager or the compile thread count or the cache or whether a unit is lowered on demand or ahead of demand, and a unit's object depends only on its unit module and the lowering options. cloneUnitModule clones a unit (never moving or changing the source) with EcoSplit's import copies and fact check, declarations of only the symbols the unit references, hidden declarations of program symbols (lazy units only, AOT keeps Default) and the module name eco-unit-<head>. All global definitions are in one data unit linked before any other unit. In each unit object every owned function n is renamed __eco_body.n after optimisation and every non-callee use refers to n which is the function's stub in the stub block (an indirect jump through a slot) so every function address is its stub. Bodies stay non-local (external with hidden visibility) while LLVM optimises so their C ABI is never changed and no code or data stores a body address __eco_body.n except its slot __eco_slot.n. A function the resolver cannot serve (non-C convention or a vector or x86_fp80 parameter or a swift or inalloca or preallocated attribute) is in a pinned unit published before main. AOT output is unchanged byte for byte (plans/eco-run-jit-05-lazy-engine.md);EcoUnitPlan.cpp|EcoSplit.cpp|EcoUnitLowering.cpp|EcoBackend.cpp|EcoStubBlock.cpp
HEAP_102;Runtime_Heap;JitLazyResolve;enforced;A stub whose slot still points at its lazy entry jumps (never calls) to __eco_jit_resolver so the caller's return address is at the stack pointer on entry and the resolver first builds a standard frame record (x86-64 push rbp then mov rsp to rbp, arm64 stp x29 x30) with CFI describing it until it is popped before the final jump. The resolver saves every argument register (x86-64 rdi rsi rdx rcx r8 r9 rax r10 xmm0-7, arm64 x0-x8 q0-q7) and calls eco_jit_resolve(index) on the mutator. The mutator only waits: lowering and linking run on compile threads (never on the mutator stack). eco_jit_resolve never allocates on the Elm heap and never reaches a safepoint so no collection starts while the mutator is parked (collections run only on the mutator: Allocator.cpp minorGC and shouldCollectAtSafepoint use tl_heap_ and background markers never wait for the mutator). A compile thread never calls the allocator and holds no lock the mutator or a collector needs. Links are serialised (one object per lookup with one ResourceTracker removed on failure) and preceded by a slab capacity check because RuntimeDyld aborts instead of reporting a full slab. A failure before a unit is reachable (the per-unit symbol check, the GC-leaf ledger check, the link, addSection) leaves no trace of the unit, so it can be linked again. A unit is published in this order: linked and relocated in the code slab, then its unwind data registered and the instruction cache made coherent and its stack map section added (Ownership::Borrow) by the engine itself (never from ORC listener timing) in any order among these three, then the object listeners called once on the compile thread then its initialisers run then each slot written with one release store then all of the unit's recording done then the mutator released and it executes a core-serialising instruction before jumping to the body (the units linked before main are covered by the same instruction in stackMapsComplete). Published units are never freed until the engine is destroyed. After finishForExit returns no compile thread lowers or links or records anything. A failure after the guest started (including an LLVM or MLIR error diagnostic and a full slab) goes to the host's lateFailure or prints one line naming the requesting function then flushes stdio and exits 125, the engine installs no LLVM fatal-error handler (plans/eco-run-jit-05-lazy-engine.md);EcoJitResolver.cpp|EcoLazyEngine.cpp|EcoUnitScheduler.cpp|EcoJIT.cpp|StackMap.cpp
```

`design_docs/` other than `invariants.csv`: none; 15 writes the user page.

## Risks and fallbacks

| risk | sign | fallback |
|---|---|---|
| Serial first-call lowering makes long runs slower than eager (about 0.9 ms per function at -O0 on Bench, Current state 7; 14's model says 2-3 x eager for the compiler at -O2) | step 13.5 LZ-L | 06 (speculative lowering, right after 05); the levers below; `--eager` |
| Stub calls cost: every closure call takes one extra indirect jump and every cross-unit direct call two (RuntimeDyld's PLT stub plus eco's, spike 4); at -O2 no unit sees its callees in other units or the data unit's constants | step 13.2, 13.5 (T-05 warning) | levers, each measured first: cross-unit calls as `call *__eco_slot.n(%rip)` (one indirect call, no stubs; rewritten at the renaming point, keeping the call site's `gc-leaf-function` attribute); `available_externally` copies of constant globals in units at -O2; merging small non-certain callees into units; 11's JITLink relaxes `PLT32` |
| 04's per-add snapshot work costs too much under many small units | step 13.8 above 1 % | report to the master; a larger default cap (fewer sections) |
| Three pages per unit inflate RSS for programs that touch many small units | step 13.6 | a larger default cap; or packing read-only and read-write groups of several units into shared pages (code stays page-separate from writable data) |
| Concurrent clones from one `MLIRContext` race somewhere MLIR does not document | wrong or crashing extraction; step 4's 8-thread check | extract units under one mutex (extraction is a small part of a unit's cost; measure) |
| The slab bound of Design 9 is too small for some object | `LLVM ERROR: Unable to allocate section memory!` | raise the per-relocation margin; the test of `JitObjects` covers the common shape |
| A compile thread deadlocks on a lock the parked mutator holds | a hang in the legs | Design 10 item 5 is the audit |
| The resolver misses a register | wrong results in `JitStub` or the legs | pinned units are unaffected; add the register to both resolvers and the row |
| `eco_jit_resolve` races with engine teardown in `EcoRunner` | crash at the end of a test | the resolve target is cleared only after `finishForExit` and `cleanupThread`; no stub can be called after `runProgram` returned |

## Contract changes

M34 accepted items 1-9 of the earlier draft. They stand, as revised here:

1. **The stub object is a stub block of bytes** (contract 3.4 allows "bytes directly"). It is
   reported to listeners as one object, `<eco stub object>`, defining every `n`, `__eco_slot.n`
   and `__eco_lazy.n`; `n` and `__eco_slot.n` are ORC absolute symbols (mangled).
2. **`closedWorldPipelineOptions` and `runEcoToLLVMPipeline` are 05's.**
3. **M33f's order is done by the engine, not by ORC's listener timing**: serialised links, one
   object per lookup, on both linkers and in every mode; unwind registration may precede the
   stack map section (04's rule 1 is amended, Invariants).
4. **One up-front missing-symbol check plus 03's per-unit check** (M34).
5. **`EcoRunner::Options` is `{optLevel, jitThreads, eager}`** (plus 02's fields);
   `ECO_RUNNER_FLAGS` accepts `-O0..-O3`, `--eager`, `--jit-threads=<n>` (0..256).
6. **Removed names:** `ECO_JIT_FUNCTION_SECTIONS`, `ECO_JIT_MAX_SYMBOLS_PER_OBJECT`,
   `eco::lowerMlirToObjects`, `LoweredObjects`, `materializeAll`, `ECO_RUN_FAULT_LOWER` (M34).
   `eco-native-lower-check` stays, as a dump tool.
7. **T-05 of 01 is evaluated by 07**; 05 records its early warning (Acceptance 6) and LZ-S/LZ-L on
   Bench through `ecoc` (Acceptance 5).
8. **Late failures go through the host** (`LoadOptions::lateFailure`, 07's text by default), after
   a flush.
9. **The unit log is 05's**, in 14's format with appended columns only; the object ranges are in a
   fifth file.

New in this revision:

10. **Pinned units** replace the ABI refusal: a function the resolver cannot serve is published
    before `main`.
11. **`LazyEngineOptions`**, **`UnitScheduler`** and the three stages `buildUnitModule`,
    `lowerUnitModule`, `linkAndPublish` take 13's names; EcoSplit's function is
    `cloneUnitModule`.
12. **`CompileThreadHooks` is 15's struct verbatim**, in `EcoJITTypes.h`.

Contract version unchanged.

## Open questions for the master

None. (Closed by M35: the `ecoc` developer engines stay, M35i; LZ-L is gated in 06, M35a.)

## Requirements on later plans

| plan | requirement |
|---|---|
| 06 | plug into `UnitScheduler` (a second `WorkKind`, lower priority; a state between `InProgress` and `Published` for held units; publication only on demand, while the mutator is parked, M34); split the scheduler's callback at `LazyEngine::makeUnit`'s second call (Design 12, M35s); read `currentLoweringReason()` rather than change `CompileThreadHooks` (M35h); raise `kDefaultJitThreadsCap` only by its measurement (M35f); add `eco_set_before_exit_hook` unless step 11 of 05 already did (M35g); re-check Design 10 item 6 (compile threads run while the mutator runs, so at a fork) and the `finishForExit` contract with speculative items in flight; the packed code slab (levers round) makes pages holding published code writable during every link, which is sound only while no JIT code runs during a link: a speculative link while the mutator runs must take fresh pages for its code (or a dual RX/RW mapping) |
| 07 | call `eco::jit::loadProgram` with `lateFailure` (flush before `_Exit`), `epochMonotonicNs = processEpoch()` and its own fatal handlers (which may read `currentLoweringFunction()`); `installStackMap` = `linked.stackMapsComplete()` on the mutator; call `markMainStarted` in its last hook before `main` and `finishForExit()` on every exit path; reach the `EcoJIT` as `linked.engine->jit()`; print `eco-run: lazy: off (platform)` and `pinned units` with `--verbose`; options `--eager`, `--jit-threads` (0..256); reuse `test/codegen/jit_lazy_late_failure.mlir` (M35b); print `pinned units` from `LinkedProgram::pinnedUnits` if it prints its own line; evaluate T-05, LZ-S and LZ-L, and contract 3.7's eco-run peak RSS on the compiler |
| 10 | the legs of M35n (`ECO_JIT_UNIT_MAX_OPS=0` canonical); run `jit_lazy_late_failure.mlir` lazy and eager as the late-failure control |
| 11 | implement Design 11's interface (`linkObject` with a `ResourceTracker` per link, removed on any failure including `addSection`'s, filling `ObjectRecord` from the graph, and the capacity check, `announceObject`, `defineAbsolute` mangled, ...) on JITLink with the same serialised one-object links; `linkObject` returns `JitObject` (11 assumed addresses; map them from `symbols`); keep the packed code slab (code from the bottom, data from the top) and the lazy call forms; direct runtime calls (PLT/GOT relaxation within reach) are worth about 1 % on Bench at -O2 (levers round) |
| 12 | add `jitInlineTls` to `ObjectLoweringOptions` and `--jit-inline-tls` to `eco-native-lower-check`; per unit through the object transform; this is the largest share of acceptance 6's -O2 residual (13.2 points of 24.5 on `bench/ep`, levers round) |
| 13 | plug into `LazyEngineOptions::unitCache` between `buildUnitModule` and `lowerUnitModule` and after `linkAndPublish`; key per unit from `UnitRequest` (module name `eco-unit-<head>`) and `ECO_JIT_UNIT_MAX_OPS`; call `linkObject` and the listeners for a cached object; fill the unit log's `cache` column; no stub object to cache (it is bytes, M35j); relink after `LinkLeftNoTrace` (Design 9 step 6); key `objectLoweringOptionsFor` and `unitCodegenOptions`, and a version of the lazy-unit call forms (`applyLazyCallForms`: slot calls, GOT calls, hidden import copies), which are level-independent but change every unit object |
| 14 | read the unit log of Design 18 (four files unchanged but for appended columns; ignore `objects.csv`) |
| 15 | listeners through `EcoJITOptions::objectListeners`; threads through `CompileThreadHooks`; perf map entries for the stub object from its `JitObject`; crash reports step through the stub block's FDE and the resolver's frame record |
| 08 | register the slab, the stub block and the resolver's range (`__eco_jit_resolver` to `__eco_jit_resolver_end`) with `JitCode` in `LazyEngine::start()` and remove them in `~LazyEngine()`; the resolver frame is never in a GC walk but must be steppable; replace the GC walk's per-FDE `__register_frame` lookup (libunwind's linear `DwarfFDECache` search: 5.2 % of the JIT mutator against 1.6 % in AOT on Bench at -O2, levers round) with a lookup by code range |
## As built (2026-12-16)

Implemented on this machine (`devbox-i5-12600h`, 12 cores, LLVM assertions ON). Evidence is in
`/tmp/ecorun/05/` (one file per run, named in the report).

### Deviations from the text above

1. **No temporary `ECO_JIT_PATH=ir` switch** (steps 12-13). The IR path was deleted when the hosts
   moved (step 12) instead of in step 14. The census compares against step 0's totals, which were
   all green (codegen 516/516, elm 1933/1933, eco- 668/668, port 37, stress 115/115), so there was
   no failure set to keep.
2. **Plan typos in the unwind bytes.** Design 7's CIE row `0c 04 05` would say "CFA = rsi + 5"; the
   bytes are `0c 07 08` (`DW_CFA_def_cfa rsp, 8`). The arm64 `DW_CFA_same_value x30` is `08 1e`,
   not `05 1e`. `JitStub` parses the written bytes with `DWARFDebugFrame` and checks the program.
3. **`.init_array`, not `.ctors`.** Design 5 says the backend emits no `.ctors`; with
   `ECO_CALL_CENSUS` it does (LLVM's default `UseInitArray` is off), so `JitLazy/Initialisers`
   failed at first with "the JIT does not run initialisers in .ctors". `EcoObjectCodegenOptions`
   gained `useInitArray`, which `unitCodegenOptions()` sets off Apple. It is part of the JIT object
   flavour (CGEN_103 says so); AOT objects keep LLVM's default.
4. **Inline assembly** (needed by the late-failure fixture). Two latent defects showed: the MLIR
   capacity-hoisting plan treated `llvm.inline_asm` as transparent while the backend's plan
   verification treats it as a call (error "plan verification failed ... non-transparent call"),
   and RS4GC wrapped inline assembly in a statepoint, which instruction selection cannot lower
   (`LLVM ERROR: Can't get register for value!`). `EcoCapHoistPlan` now marks a function holding
   inline assembly ⊤, and `runEcoBackend` marks inline-assembly call sites `gc-leaf-function`
   first. The front end emits no inline assembly, so AOT objects are unchanged (hashes equal).
   The loader also initialises the native asm parser, which emission needs to parse inline
   assembly.
5. **Split facts.** `SplitFacts` keeps the whole-module facts; the import closure of a unit is
   walked sparsely from its owned functions when it is cloned (linear in the unit's closure)
   instead of being precomputed per function. `std::default_delete<SplitFacts>` is specialised so
   a `std::unique_ptr<SplitFacts>` can be destroyed where the type is incomplete. Helpers added to
   `EcoSplit.h`: `splitFactsParamsForLevel`, `prepareSplitSource` (compact calls and the
   translations, always compacting), `splitFactsNodes`, `referencedUnits` (the unit log's `refs`).
6. **Names added to the plan's interfaces.** `IndexedFunction::mlirName`; `Unit::pinned`;
   `LazyTotals::{unitsLoweredBeforeMain, functionsLoweredBeforeMain}`; `UnitScheduler::{state,
   mainStarted, setPlanTotals, recordUnit, recordPause, currentThreadNumber}`;
   `effectiveJitThreads`, `kNoRequester`, `kCompileThreadStackBytes`;
   `LazyEngine::{request, pinnedUnits, lazy, plan, stubs, dataUnitId}`; `EcoJIT::stackMap()`;
   `LazyEngineOptions::verbose`; `EcoJitResolver.h` (`ResolveTarget`, `setResolveTarget`,
   `currentResolveTarget`, `onCompileThread`, `setOnCompileThread`,
   `serializeInstructionStream`); `StubBlock::{describe, dump, layoutFor}` and the
   `stublayout` byte writers. `UnitScheduler::runAll(units)` gives start-up, pinned and eager
   units the requester `kNoRequester` (the engine names the head).
7. **The data unit is made on a compile thread** (scheduler unit id = the number of plan units),
   not on the loading thread, so no lowering ever runs on a thread that later becomes the mutator.
8. **An initialiser that calls a stub ends the run before `main` too** (`failFromInitialiser`
   prints the late-failure line and exits 125): it runs under the link lock, so it can neither wait
   nor return an error. With a host `lateFailure` the default line is not printed; the engine
   still flushes and `_Exit`s 125 if it returns.
9. **Unit log.** `objects.csv`'s `link_s` is the time the link finished (seconds since the epoch),
   not a duration; link durations come from `events.csv` (`published_s - lowered_s`).
   `released_s` is when the compile thread released the mutator, written before the unit's
   in-flight count drops. 01's `startup.py` reads the files unchanged (step 13.1).
10. **Symbol addresses for listeners** come from RuntimeDyld's load notification (section load
    addresses), recorded with the object's sections, never from ORC's listener timing.
11. **`jit-scheduler-tsan`** is a custom target that configures and builds the standalone
    `test/jit-scheduler-tsan/` project with g++: the clang here has no TSan runtime (as
    `test/gc-heap-tsan`).
12. **Fixtures.** The stub-cost fixture is `test/codegen/jit_lazy_stub_call.mlir` (the codegen
    suite discovers `test/codegen` only); the `JitLazy` programs are strings in
    `test/jit/JitLazyTest.cpp`, not `test/jit/lazy_*.mlir` files. `JitLazy` tests that observe
    laziness load at -O0: above it a small GC-free callee in another unit is a leaf import copy and
    may be inlined (EcoSplit's rule), so it is never called through its stub.
13. **`RuntimeSymbolMapTest` changed with the engine** (a test change caused by the plan): its
    probes are linked as objects; "registerRuntimeSymbols names a missing symbol", "a failed lookup
    ..." and "a failed initialize ..." became "expectExternalNames names a missing symbol", "a
    failed link names the missing symbol" and "the per-unit check names the missing symbol" (the
    engine runs no ORC initialisers, so the initialize case has no object-mode equivalent). The
    table test also checks the engine group (`eco_jit_resolve`, `__eco_jit_resolver`).
14. `loadProgram` itself honours `ECO_JIT_EAGER=1`, for every host. `EcoJIT::initialize` is kept;
    `registerSymbols` lost its module pre-check (object mode has no module; the loader's
    `expectExternalNames` replaces it).
15. Documentation beyond the plan's list: `docs/options.md` (ecoc options, the JIT's variables) and
    the JIT section of `design_docs/theory/backend/native-drivers.md`, which described the deleted
    whole-module engine. `test/jvm/fixtures-manifest.tsv` has rows for the new fixtures and
    `test/scripts/jvm-fixtures/runlines.js` parses `not --status=N` as the C++ harness does.

16. **The late-failure fixture is lazy whatever the environment** (`// UNSETENV: ECO_JIT_EAGER
    ECO_RUNNER_FLAGS`): under `ECO_JIT_EAGER=1` its unit fails before `main`, which `ecoc` reports
    as a load error (status 1, no output; Design 14's table), so the codegen leg with
    `ECO_JIT_EAGER=1` failed on it until the fixture pinned lazy mode. 07 and 10 run it eager
    through `eco-run`, where a failure before `main` is 125 too (3.3).
17. **The exit premise (step 11.2) holds**: every `exit` in `runtime/src`, `system-kernel/src` and
    `elm-kernel/src` runs on the mutator (`System.exit`'s task body on the scheduler's mutator;
    `eco_terminate_process` from `eco_crash`, `Debug.todo` and the Crash kernel, all compiled code,
    and from `eco_entry`'s main after `runProgram`), so 05 adds no before-exit hook.

### Results (2026-12-16, LLVM assertions ON, `devbox-i5-12600h`)

- **Step 0.** AOT object hashes of `Bench` and `HttpEcho` at -O0 and -O2, open and closed world,
  plus `ECO_MLIR_SPLIT=0` and the `ECO_MLIR_SPLIT_OWNERS` census, before any change; equal after
  steps 2, 4, 6, 12 and at the end (M33j). JIT E2E suite wall before the change `T0` = 111.32 s.
- **Step 5.** Bench (8,102 functions): units 8,102 / 7,044 / 6,624 / 6,540 / 6,498 / 6,498 / 6,475
  at caps 0 / 256 / 1024 / 2048 / 4096 / 16384 / none; 655 multi-function units at 4096 (the
  spike: 6,524 and 656 on an older Bench of 8,129 functions).
- **13.1** (session `20261216-193322-check05`): `startup.py`'s ecoc columns agree with the unit
  log (dev lazy: 39 pauses = 39 `call:` rows; 41 units = 2 start + 39 calls).
- **13.2** (stub cost, `jit_lazy_stub_call.mlir`, `-opt`): 2e8 calls in 0.08 s with the callee in
  main's unit, 0.16 s with `ECO_JIT_UNIT_MAX_OPS=0` (RuntimeDyld's stub and eco's stub): +0.40 ns
  per call (bar 1.0 ns).
- **13.3** (eager Bench, one compile thread): the smallest units lower in 0.63 ms (-O0) and
  1.53 ms (-O2) median; link and publish 0.16 / 0.20 ms median per unit; 594 units/s at -O0
  (10.9 s for 6,498 units), 146 units/s at -O2 (44.5 s).
- **13.4** (sessions `...-cap0` to `...-cap4294967295`): no cap is within 2 % of the best on every
  probe (single runs, about 3 % noise), so the rule was applied to the total time (the four Bench
  exits plus the JIT E2E suite wall): 116.96 / 114.02 / 112.78 / 111.46 / 110.92 / 111.25 s at
  caps 0 / 256 / 1024 / 4096 / 16384 / none; the smallest within 2 % of the best is **1024**,
  now `kDefaultUnitMaxOps`.
- **13.5** (session `20261216-201056-l05`, `compare.py rules --lazy-engine=ecoc-lazy
  --eager-engine=ecoc-eager`): LZ-S **PASS** on `bench/list` (dev 2.04 / 4.36 s = 0.47,
  optimized 3.12 / 10.25 s = 0.30; bar 0.80). Recorded, not gated: LZ-S `hello/run` FAIL (dev
  0.149 / 0.078 s, optimized 0.383 / 0.152 s: 32 and 23 serial first-call pauses against eight
  threads lowering everything); LZ-L PASS on `bench/ep1` and `bench/ep` (0.42 to 0.95 of eager).
  **Acceptance 6 FAILS**: eager steady state of `bench/ep` (exit - to main) is 173.3 s against
  AOT's 112.3 s at -O0 (1.54) and 65.6 s against 36.4 s at -O2 (1.80); bar 1.10. A profile of
  lazy -O2 expr-parser puts 18 % of the JIT-code samples on eco's stub jumps and 5 % of the
  mutator in `eco_bump_state` calls (the TLS call form); the GC walk (libunwind) is 0.2 %.
- **13.6** (peak RSS, Bench): `-jit-load-only` lazy 376 MB (-O0) / 380 MB (-O2); eager with 12
  compile threads 594 MB / 621 MB against `eco-boot-native`'s closed-world lowering with 12
  workers 611 MB / 594 MB (0.97 and 1.05; bar 1.3); eager with 8 threads 561 / 576 MB; a lazy
  `--list` run 440 / 454 MB. Slab used: 113 MB (-O0) and 105 MB (-O2) for every unit, 0.5 MB lazy
  before main.
- **13.7** (the compiler): owed to a bootstrap (`build/compiler/build-kernel/bin/` is empty).
- **13.8** (stack map cost, `stress-test -n 10` with `ECO_JIT_UNIT_MAX_OPS=0` and a 256 KiB
  nursery, 115/115, `perf` over all processes): `StackMap::addSection` with its snapshot copy
  about 0.09 % of the samples, the walk's lookups (`findInLevel`, `lookup`, `find`) about 0.34 %;
  both below 1 %.

### Acceptance 6: the gap and the levers (for the master)

JIT code is the AOT backend's code (same worker, pinned CPU, same level), so the gap is in how
units reach each other and the runtime, not in code generation. In the JIT every call to a
function of another unit goes through two indirect jumps (RuntimeDyld's PLT stub, then eco's
stub), every closure call through one (a closure holds the stub's address), every runtime call
and runtime datum through RuntimeDyld's stub or GOT (an executable calls them directly), and every
allocation calls `eco_bump_state` (the TLS call form, CGEN_103) where AOT reads the TLS slot
inline. The profile above (lazy -O2, expr-parser) shows the stub jumps alone at 18 % of the
JIT-code samples and `eco_bump_state` at 5 % of the mutator. The levers, each to be measured
first (Risks row 2): cross-unit direct calls as `call *__eco_slot.n(%rip)` (one indirect call, no
stub of either kind), rewritten at the renaming point; closure constants holding the body address
once a unit is published (a second, data-side publication step); JITLink's PLT relaxation (11);
the TLS fast paths (12); `available_externally` copies of constant globals in units at -O2; and
merging small callees into their callers' units. 07's T-05 evaluates the same comparison on the
host binary.

### Levers round (2026-12-16, master ruling on acceptance 6)

All experiment times are Bench `expr-parser=2000 --warmup 1 --runs 3`, fastest run in ms, eager
JIT, one run each, load below 1.0 at the start, LLVM assertions ON. `aot-notls` is the executable
built with `ECO_INLINE_BUMP_STATE=0 ECO_TLS_ROOT_STACK=0`, the TLS call form the JIT uses (CGEN_103),
so JIT against `aot-notls` is the gap 05 owns and `aot-notls` against `aot` is 12's. Evidence:
`/tmp/ecorun/05/levers/` (`results-exp.txt`, `attrib-*.txt`, `perfn-prod.txt`).

**Lever 0: attribution.** `perf record -F 1999` over 5 runs, mutator thread only, buckets by the
unit log's code ranges (`attrib.py`):

| Bucket (share of mutator samples) | aot-notls | JIT before | JIT after levers 1+3 and packing |
|---|---|---|---|
| program code | 66.1 % | 55.3 % | 63.2 % (+12 % samples against aot-notls) |
| runtime | 22.0 % | 11.6 % | 16.8 % |
| `eco_bump_state` (TLS call form, 12) | 7.5 % | 8.7 % | 7.6 % |
| eco stubs (closure calls; calls between units before lever 1) | - | 11.1 % | 1.3 % |
| RuntimeDyld stubs and GOT jumps | - | 8.7 % | 0 |
| libunwind + libc (the GC walk's FDE search, 08) | 1.6 % | (misfiled as stubs) | 5.2 % |
| load phase (before `main`, outside the timer) | - | 3.5 % | 4.8 % |

| Experiment (O2 unless said) | ms | Reading |
|---|---|---|
| aot / aot-notls | 1431 / 1624 | TLS call form costs 13.5 % (bench/ep: 36.39 / 41.19 s, 13.2 %); O0 4390 / 4683 (6.7 %) |
| JIT base, cap 1024 / unlimited cap | 2581 / 2612 | one module per certain-call tree does not help: not inlining |
| slot calls (lever 1) / GOT calls (lever 3) / both | 2232 / 2272 / 2003 | the two stub hops and RuntimeDyld's PLT stubs, about 22 % together |
| packed slab only / with both levers | 2026 / 1829 | one page or more per unit cost about 10 % (code spread over 6,624 x 3 pages) |
| + unlimited cap / + direct runtime calls (slab placed near the executable, no stubs) | 1813 / 1815 | inlining and GOT indirection left: about 1 % each |
| aot-notls with `--split-codegen=8000` (about one function per partition) | 1634 (ref 1657) | partition granularity, foreign globals as declarations, costs AOT nothing |
| O0: JIT base / all levers / aot-dev-notls | 6626 / 4972 / 4683 | |

The remaining program-code difference (about 12 % of its samples) comes with nearly the same
instructions (`ExprParser_productStep`: 28 calls each side, 19 more `movq` in the JIT for GOT and
slot loads); it is the indirect call forms plus code placement, and no further 05 lever moved it by
more than 1 %.

**Lever 1 (built): calls between units through the slot.** `applyLazyCallForms` (EcoBackend.cpp),
at the renaming point after optimisation: every callee use of a hidden declaration or a hidden
`available_externally` import copy (a program function another unit owns) loads `__eco_slot.n`
(volatile) and calls through it. The call site keeps its attributes (gc-leaf among them); a
statepoint keeps its return address and record in the calling unit; the slot holds the lazy entry
until the unit is published, so the resolver path and the frame-walk contract are unchanged.
Lazy-unit import copies are hidden (`buildModuleFromRoles`, lazy only) so a copy the backend drops
to a declaration is still recognisable. The per-unit symbol check admits `__eco_slot.n` only for
`n` in the program index (the stub block defines it). CGEN_106 amended.

**Lever 2 (measured, rejected): closure constants with body addresses.** After levers 1 and 3 the
eco stubs are 1.3 % of the mutator (closure calls through the stub's address). A second,
data-side publication step that patches closure constants would have to rewrite data the GC and
other units read (M33e/M33f) for at most 1.3 %; not built.

**Lever 3 (built): runtime calls through the GOT.** The same function marks every non-hidden
declaration `nonlazybind` and sets `Module::setRtLibUseGOT`, so a runtime, kernel or libc call is
`call *f@GOTPCREL(%rip)` and RuntimeDyld makes no PLT stub. Direct calls (`allowStubAllocation`
false, slab placed within 2 GiB of the executable) measured 1 % better on top; that needs
JITLink's or a placement guarantee RuntimeDyld does not give: recorded for 11 (about 1 %).

**Packed slab (built; found by lever 0).** `CodeSlab` packs every object's code sections from the
slab's bottom (`allocateCode`, at each section's alignment) and data from the top
(`allocateData`); `EcoSectionMemoryManager` is now an `RTDyldMemoryManager` on these (no
`SectionMemoryManager`, no per-object reservation), making code pages read-write from allocation
to `finalizeMemory`. A link can therefore make a page holding published code briefly writable,
which is sound only because JIT code runs on the mutator alone and a link runs before `main` or
while the mutator waits for that unit (HEAP_102 amended). **06 must keep this true or give
speculative links pages of their own (or a dual mapping).** The capacity pre-check (R08L-1) is
unchanged: `slabBound` is still an upper bound of the packed use. Slab use for every Bench unit
fell from 113 / 105 MB to 12.7 / 6.9 MB (-O0 / -O2). `JitObjects`' full-slab test links 64 KiB
of data per object, since small packed objects need thousands of links to fill 1 MiB.

**Lever 4 (measured, rejected): -O2 visibility.** The unlimited cap (all certain callees in one
module) gains 0.9 %, and AOT cut to about one function per partition, with foreign constants as
declarations exactly as in a unit, loses nothing. No `available_externally` constant copies or
merging; nothing level-dependent was added to the flavour, so 13's cache key needs only the
lazy-unit call-form version (the call forms are fixed for every level).

**Lever 5 (12's, recorded): the TLS call form.** 13.5 % at -O2 and 6.7 % at -O0 on
expr-parser-2000, 13.2 % on `bench/ep` at -O2 (aot 36.39 s, aot-notls 41.19 s).

**08's share (recorded): the GC walk.** The JIT registers each FDE with `__register_frame`, which
LLVM's libunwind keeps in `DwarfFDECache` and searches linearly; AOT code is found through the
executable's `.eh_frame_hdr`. 5.2 % of the JIT mutator against 1.6 % in AOT (about 3.7 points).

**Final rows** (session `20261216-214635-levers05`, `startup.py --programs=bench
--probes=bench/list,bench/ep --modes=dev,optimized --engines=aot,ecoc-lazy,ecoc-eager`, one run):

| | dev | optimized |
|---|---|---|
| aot `bench/ep` exit | 112.45 s | 36.63 s |
| eager `exit - to_main` | 123.14 s: **1.095, PASS** (was 1.54) | 45.61 s: **1.245, FAIL** (was 1.80) |
| lazy `exit - to_main` (incl. pauses) | 122.83 s (1.092) | 46.66 s (1.274) |
| eager against aot-notls (bench/ep, 41.19 s) | - | 1.107 |
| LZ-S `bench/list` | 1.787 / 3.597 s = 0.50 PASS | 2.897 / 9.820 s = 0.30 PASS |
| LZ-L `bench/ep` (recorded) | 0.981 | 0.870 |

The -O2 residual, 24.5 %, is by measurement 13.2 points TLS call form (12), about 3.7 points GC
walk (08), about 1 point GOT indirection (11), 1.3 points closure stubs, and about 4 points of
indirect-call and placement cost that no 05 lever moved. Stub call cost +0.60 ns (`stubcost.txt`,
0.20 vs 0.08 s for 2e8 calls; now a slot call against a call within the unit; bar 1.0 ns). Eager
peak RSS 522 / 620 MB at -O0 (0.84) and 536 / 594 MB at -O2 (0.90), 12 threads (`mem.txt`). The
cap stays 1024 (the unlimited cap gains under 1 %, so 13.4 is not redone).
JIT E2E wall, lazy: 98.79 s against T0 111.32 s (PASS). AOT objects hash-identical to step 0
(`/tmp/ecorun/05/aot/levers`). Legs after the levers, each once (`/tmp/ecorun/05/levers/legs/`):
elm 1933/1933 lazy, eager and cap 0; stress 115/115 lazy, eager, cap 0 and tiny nursery; codegen
522/522 lazy and with `ECO_JIT_EAGER=1`; eco- 668/668; port 37/37; Jit 14/14; Unit 30/30.

**Outcome.** Acceptance 6 passes at -O0 (1.095) and fails at -O2 (1.245). Every 05 lever is built
or measured and rejected; the -O2 residual belongs by measurement to 12 (TLS fast paths, 13.2
points on this probe; after them about 1.10), 08 (the GC walk's FDE search, about 3.7 points) and
11 (direct runtime calls, about 1 point).

### Review fixes (2026-12-16, carried out by sub-plan 06)

An independent review of the engine (`/tmp/ecorun/05-review/REVIEW.md`, findings F1-F9) was
taken into sub-plan 06 by the master. Each claim was checked against the code first; a failing test
came first where a test can show the defect. Evidence: `/tmp/ecorun/06/` (`f1-before.txt`,
`f1-after.txt`, `rv-*.txt`).

1. **F1 (bug, confirmed): a link that failed after allocation left the tail page of published code
   read-write and not executable.** `JitObjects: a failed link keeps earlier code executable`
   (link A, fail B, more than a page of code calling an undefined name, after allocation, link C,
   call A and C) ended its child by SIGSEGV before the fix. Fixed in `EcoSectionMemoryManager`
   (`EcoJIT.cpp`): its destructor fills every range `finalizeMemory` did not seal with `int3` and
   seals it; `finalizeMemory` seals every range even after one fails. And `CodeSlab::endLink`
   (below) makes every page holding code executable again when a link ends, whatever happened.
2. **F3 (hardening): an `mprotect` failure inside RuntimeDyld's allocation was a fatal error.**
   `CodeSlab::prepareLink(need)` makes the pages an object can take (code above the code end, data
   below the data top, bounded by `slabBound`) writable before the link, with an error instead of a
   fatal; `allocateCode`/`allocateData` then change no protection. `endLink` closes the window:
   every page from the one holding the code end at `prepareLink` to the new code end is made
   read-execute, also for an object that allocates no code (the data unit) and after a failure.
   Found on the way, before landing: a first version without `endLink` left the previous unit's
   tail page writable after a data-only or code-free link and crashed `--eager` on
   `many_units_2000.mlir` (`JitSpec/Off`); `endLink` is the fix. The failure path itself
   (strict overcommit, the map count) cannot be provoked unprivileged here: not tested.
3. **F2 (hardening): the packed slab's premise is checked.** `linkAndPublish` after `start`
   returned requires a live `LazyEngine::MutatorParked` scope (`resolve` holds one around
   `demand`), else it prints `<prefix>internal error: unit <u> would be linked while JIT code may
   run (the mutator is not parked, HEAP_102)` and aborts. `JitLazy/LinkNeedsParkedMutator` checks
   the refusal; `JitLazy/SlabFull`, which links from its test thread, states the premise with a
   `MutatorParked` scope.
4. **F4: the `__eco_body.*` exemption is gone.** No legitimate use: `externalNames` lists only
   undefined names and a unit defines its own bodies. An undefined body name now fails the link
   before anything is allocated (`LinkLeftNoTrace`, naming CGEN_106).
5. **F7: `runAll`/`demand` after `finishForExit` no longer hang silently.** A demand of a unit
   not in flight, or `runAll`, after `finishForExit` calls the scheduler's after-exit handler,
   by default `eco JIT: a function was called after the JIT stopped for exit` and `_Exit(125)`
   (`UnitScheduler: a demand after finishForExit ends with 125`; the TSan driver installs a
   blocking handler for its racing demander). The LLVM fatal-error question: sub-plan 06 step 6
   makes EcoRunner and `ecoc -emit=jit` install `installDefaultFatalHandlers`, so a fatal error on
   a demand job ends by one line and 125 (`JitSpec/FatalOnDemandEnds125`) and one on a
   speculative job is absorbed; `eco-run` installs its own (07).
6. **F8: the shared `MLIRContext`.** `LazyEngine::create` refuses a context without
   multithreading and loads every available dialect before the compile threads start.
7. **F9:** `.cfi_restore %rbp` after the resolver's `popq %rbp`.
8. **Test gaps closed:** `jit_lazy_initialiser_calls_stub.mlir` reaches `failFromInitialiser`
   (status 125, `a unit initialiser called init through its stub`); `JitStub: rax and r10 survive
   the resolver`; `JitStub: the arm64 stub, lazy entry and unwind bytes decode` (the CIE/FDE parse
   with `DWARFDebugFrame` for aarch64; the instructions are decoded by hand because this LLVM has
   no AArch64 target, `llvm-config --targets-built`: NVPTX AMDGPU X86).
9. **Left as recorded limitations:** F5 (an initialiser could run Elm code on a compile thread
   through a body or a published function: today the only initialiser is the call census's
   registration) and F6 (unit data, including the borrowed stack map bytes and `.eh_frame`, stays
   writable: the data side packs read-only and read-write sections of many objects into shared
   pages, so page-granular read-only protection would need a separate read-only pool; not small).
