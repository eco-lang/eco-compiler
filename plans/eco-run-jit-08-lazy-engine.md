---
status: not-started
updated: 2026-12-15
---

# `eco run` JIT 08: the lazy engine

Part of the series indexed in `plans/eco-run-jit.md`. Contract: `CONTRACT-LAZY.md` section 3 is
this plan's specification. Master rulings applied: M33a-M33k (lazy lowering), M19 (one code slab),
M21 and M28 (linker-neutral interfaces), M2 and M3 (07's stack map API), M1 (invariant ids), M23
(environment names), M29 (requirements only on later plans), M30 (`ECO_RUNNER_FLAGS`), M31 U2 and
U4 (Windows unverified; rows carry the LLVM assertion mode).

**Changes in the lazy rewrite.** This file replaces `eco-run-jit-08-objects-in-memory.md`. That
plan lowered the whole program into objects before `main` and linked them. This one keeps its
object flavour (CGEN_103), its code slab (M19), its RuntimeDyld facts, its loader for `EcoRunner`
and `ecoc -emit=jit` and its acceptance discipline, and adds what M32 U8 asks for: functions are
lowered in units on first call, behind stubs, by compile threads, while the mutator waits in a
resolver. The eager mode (`--eager`) lowers every unit before `main`, with the same objects.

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
and `build/test/stress-test`) and `ecoc -emit=jit`. It does not depend on 03, 06 or 14.

## Depends on / provides

**Depends on** (all land before 08, M33b order 01, 02, 04, 07, 08):

| plan | what this plan uses | assumption if the landed text differs |
|---|---|---|
| 01 | `local-dev/bench-run-history/bin/startup.py` with engines `aot` and `ecoc-jit`; `bin/peak.sh` | step 9 says what to measure without them |
| 02 | `eco::runProgram`, `eco::ProgramHooks` (`installStackMap`, `initGlobals`, `callMain`, ...), `eco::initProgramProcess`, `EcoRunner::Options::programThread`, `kProgramStackSize` | 08 rewrites the hook bodies of `EcoRunner` and `ecoc` (02 says so) |
| 04 | `eco::registerRuntimeSymbols(EcoJIT&)`, the generated table (`EcoJitSymbols`), `EcoJIT::initialize()` public, `EcoJIT::echoSessionErrors`, the empty process-symbols JITDylib, the pre-check of external names | 08 feeds the pre-check from the up-front module (Design 11) |
| 07 | `Elm::StackMap::addSection(data, size, Ownership::Borrow, loadBase, error) -> SectionId`, `removeSection`, `numSections`, `verifySections`; `addSection` thread-safe while the mutator runs | Design 9 and step 9.5 cover a snapshot cost 07 did not plan for |

**Provides** (names marked "new" are created here):

| thing | name | used by |
|---|---|---|
| unit plan, program index (new) | `runtime/src/codegen/EcoUnitPlan.{h,cpp}`: `eco::UnitPlan`, `eco::ProgramIndex`, `eco::buildUnitPlan`, `eco::unitMaxOpsFromEnvironment`, `eco::kDefaultUnitMaxOps` | 11 (key), 12 (measurement) |
| unit lowering (new) | `runtime/src/codegen/EcoUnitLowering.{h,cpp}`: `eco::UnitLowerer`, `eco::LoweredUnit`, `eco::GcLeafLedger` | the lazy engine; 10, 11 |
| object flavour, errors | `runtime/src/codegen/EcoObjectLowering.h`: `eco::ObjectFlavour { Linker, Jit }`, `eco::ObjectLoweringOptions`, `eco::LoweringStage`, `eco::LoweringError` | 09, 10, 11 |
| flavour fields | `EcoBackendJob::inlineTls`, `EcoBackendJob::objectBuffer`, `EcoBackendJob::lazyUnit`, `EcoObjectCodegenOptions::dwarfUnwindAlways` | 10 |
| pipeline helpers (moved here from 03, Contract changes) | `eco::closedWorldPipelineOptions()`, `eco::runEcoToLLVMPipeline(...)` in `EcoPipeline.h` | 03 |
| code slab | `runtime/src/jit/CodeSlab.{h,cpp}`: `eco::jit::CodeSlab` | 09, 13, 14 |
| stub block (new) | `runtime/src/jit/EcoStubBlock.{h,cpp}`: `eco::jit::StubBlock` (reported to listeners as the stub object) | 09, 13, 14 |
| resolver (new) | `runtime/src/jit/EcoJitResolver.cpp`: `__eco_jit_resolver` (assembly), `extern "C" void *eco_jit_resolve(uint32_t)` | 04's `kArchiveSymbols`, 13, 14 |
| lazy engine (new) | `runtime/src/jit/EcoLazyEngine.{h,cpp}`: `eco::jit::LazyEngine`, `eco::jit::CompileThreadHooks`, `eco::jit::LazyTotals`, `eco::jit::currentLoweringFunction()` | loader; 03, 11, 12, 13 |
| loader | `runtime/src/jit/EcoProgramLoader.{h,cpp}`, CMake `EcoProgramLoader`: `eco::jit::loadProgram`, `LoadOptions` (with `lateFailure`, `compileThreadHooks`), `LinkedProgram` (with `lazyTotals()`, `finishForExit()`, `stackMapsComplete()`), `applyLoadFlags`, `lazyUnsupportedReason` (new) | 03, 10, 11, 13 |
| object engine | `EcoJIT::create(const EcoJITOptions &)`, `addObject`, `linkObject`, `lookupAll`, `defineAbsolute`, `expectExternalNames`, `codeSlabRange`, `stackMapSectionCount`; `EcoJITOptions::{codeSlabBytes, stackMap, objectListeners}` | 09 implements the same interface |
| linker-neutral events (M28, first user) | `eco::jit::JitSymbol`, `JitObject`, `JitObjectListener` in `runtime/src/jit/EcoJITTypes.h` (new here; 09's file name) | 09, 13 |
| unit object dump tool | `eco-native-lower-check` (`EXCLUDE_FROM_ALL`): now a dump and inspection tool for unit, data and stub objects | 10, 13 |
| unit log | `ECO_RUN_UNIT_LOG=<prefix>`: `<prefix>.{functions,plan,events,code}.csv` (Design 18) | 12 |
| EcoRunner levels | `EcoRunner::Options::{optLevel, jitThreads, eager}` (replace `enableOpt`) | 06 |
| environment | `ECO_JIT_UNIT_MAX_OPS`, `ECO_JIT_EAGER`, `ECO_RUN_CODE_SLAB_MB`, `ECO_RUNNER_FLAGS`, `ECO_RUN_FAULT_LOWER` (new), `ECO_RUN_UNIT_LOG` (new) | 03, 06, 11, 12, 13 |
| invariant rows | CGEN_103 `ObjectFlavour`, CGEN_106 `JitLazyUnits`, HEAP_102 `JitLazyResolve` | everyone |

## Current state (verified 2026-12-15)

Line numbers are today's tree, before 01, 02, 04 and 07 land. Where those plans change a file, the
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
- eco uses no vector-typed parameters (UNVERIFIED as a whole-corpus fact; the program index's ABI
  check of Design 8 turns it into an up-front error, so nothing rests on it).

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
  `:740`); none waits for the mutator.

### 5. RuntimeDyld facts (old 08's spikes, still true)

- EcoSplit's cross-partition references are `R_X86_64_PLT32` calls and `R_X86_64_REX_GOTPCRELX`
  loads, because declarations have Default visibility (`EcoSplit.cpp:669`, `:677`).
- RuntimeDyld does not reject initial-exec TLS relocations; it mis-links them silently. JIT code
  must use the call form (`inlineTls` false), as today.
- `notifyObjectLoaded` sees relocated bytes; `SectionMemoryManager` with `ReserveAlloc = true`
  allocates one block per object, code, read-only and read-write groups each page-aligned.
- The ORC lazy facilities do not fit: `LazyObjectLinkingLayer` and `LazyReexportsManager` need the
  ORC runtime, which this LLVM does not ship; `IndirectStubsManager` allocates outside the slab;
  `CompileOnDemandLayer` and `ReOptimizeLayer` work on IR (archived 12, Current state 1).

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
   the lookup returns after it; the slot store comes after the lookup. 09 reads ORC as calling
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
compiler figures are UNVERIFIED; step 9 measures them when a bootstrap has written that MLIR.

### 8. What does not exist when 08 lands

`eco-run` (03), its CLI (05), the parity gate (06), `JitCode` (14) and the cache (11) come later.
The GC walk uses today's FDE-scan path. The archived plans name things 08 does not create: the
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
4. `buildUnitPlan` (Design 3) and the program index, with the ABI check (Design 8).
5. `EcoJIT::create` with the code slab; `registerRuntimeSymbols` (04); `expectExternalNames` with
   every external declaration of the module (Design 11).
6. The stub block (Design 7): write it, define the `n` symbols as absolute symbols.
7. Lower and link the data unit, and the units of `__eco_init_globals` and `eco_main`, in
   parallel on the compile threads; publish them. In eager mode, lower all units in parallel and
   publish all of them.
8. Hand over to 02's `runProgram`. `installStackMap` returns `stackMap.verifySections()`
   ("engine ready", contract section 4 row 02).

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
constexpr unsigned kDefaultUnitMaxOps = 4096;   // provisional; step 9.2 fixes it
// ECO_JIT_UNIT_MAX_OPS: unset gives kDefaultUnitMaxOps; 0 gives one function per unit; a
// decimal number up to 4294967295 sets the cap; anything else is an error naming the variable.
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
function per unit.

**Properties.** The plan depends only on the module, so it is deterministic (M33h). Each defined
function is in exactly one unit. A unit's identity for 11 is its sorted member names plus their
content; 08 exposes `members` and leaves the key to 11. Cost: one pass over the CFGs, linear in
ops except the post-dominator fixpoint; Python takes 0.9 s on Bench (Current state 7), and C++ with
`forEachChunk` over functions is expected below 0.1 s; step 4 measures it (`  unit plan` row).

### 4. Extracting a unit without changing the module

`buildPartitions` is split into two layers, with the AOT path's behaviour unchanged (M33j):

```cpp
// EcoSplit.h (new declarations)
namespace eco {
// Whole-module facts of a split: graph, solo stamps, import candidates, cap sizes. Built once;
// read-only afterwards; safe to share between threads.
struct SplitFacts;
llvm::Expected<std::unique_ptr<SplitFacts>> buildSplitFacts(
    mlir::ModuleOp module, bool imports, unsigned leafMaxOps, unsigned soloThreshold);
// Builds one module holding `owned` (cloned, never moved) with its import copies and
// declarations, as buildPartitions builds a partition. Declarations of program-defined symbols
// get hidden visibility when `hiddenProgramDecls` is set (lazy units; Design 5). Reads the source
// module and `facts` only, so several threads may call it at once.
llvm::Expected<mlir::OwningOpRef<mlir::ModuleOp>> buildUnitModule(
    mlir::ModuleOp module, const SplitFacts &facts, llvm::ArrayRef<uint32_t> owned,
    bool withGlobals, bool hiddenProgramDecls, PartitionWorkerInfo &info);
}
```

`buildPartitions` keeps its signature and calls `buildSplitFacts`, then its LPT owners, then the
same role, closure, declaration and export code, which moves into a static helper shared with
`buildUnitModule`. Only the final step differs: `buildPartitions` still **moves** owned ops
(`EcoSplit.cpp:727-748`); `buildUnitModule` **clones** them (`Operation::clone`). The partition
census (`ECO_MLIR_SPLIT_OWNERS`) and the fact check stay where they are.

A unit module contains: the owned functions (cloned, keeping their linkage, solo stamp applied as
`:741-743` does); `$cap` import copies when `imports` (as `:647-665`); leaf import copies under
`cgu` at -O2; declarations of everything else referenced (functions and globals, globals without
value); the module flags (with `eco-list-chunks` as `:687-707`). Declarations are only those of
symbols the owned functions and copies reference (role 3 comes from graph edges, `:564-578`),
never every function of the program: 09 measured 11 times RuntimeDyld's cost per unit under
JITLink with all declarations kept. It holds no global definitions;
the data unit holds them all (Design 6). `info.exports` lists **every** owned function and
`info.exportsLate` is empty: every body must survive the `$cap` prepass, because any of them can be
reached later through its stub.

**Thread safety.** The module is frozen after step 3 of Design 2. `buildUnitModule` only reads it:
walking ops, reading attributes and types, and `clone`, which reads the source and creates new ops
in a new module. New attributes and types are uniqued in the shared `MLIRContext`, which is
thread-safe when multithreading is enabled; `buildPartitions` already clones from many threads at
once (`EcoSplit.cpp:637`, `parallelForEach`). Nothing may mutate the module, its symbol table or
its ops' attribute dictionaries afterwards: the engine holds it as `const` in spirit, and step 3's
test runs extraction from 8 threads under TSan once (Tests). `translateModuleToLLVMIR` runs on the
unit module, never on the shared one.

### 5. Lowering a unit (`EcoUnitLowering.{h,cpp}`, new)

```cpp
namespace eco {
struct LoweredUnit {
    uint32_t unit = 0;
    std::unique_ptr<llvm::MemoryBuffer> object;   // the JIT-flavour object
    std::vector<std::string> bodies;              // "__eco_body.<n>" per member, members' order
    GcLeafPartitionReport gcReport;               // original names
};
class UnitLowerer {
public:
    // `module` frozen, `plan` built from it. `options.flavour` must be Jit.
    UnitLowerer(mlir::ModuleOp module, const UnitPlan &plan, const ObjectLoweringOptions &options);
    llvm::Error prepare();   // buildSplitFacts; called once, on any thread
    // Lowers unit `u` (Design 4, then the backend below). Thread-safe; one LLVMContext per call.
    llvm::Expected<LoweredUnit> lowerUnit(uint32_t u) const;
    // The data unit (Design 6).
    llvm::Expected<LoweredUnit> lowerDataUnit() const;
};
// The incremental form of checkCrossPartitionGcLeaf (CGEN_072): add each unit's report before
// the unit is published; returns the same error text.
class GcLeafLedger {
public:
    llvm::Error add(const GcLeafPartitionReport &report);   // not thread-safe: the link lock
};
}
```

`lowerUnit(u)`:

1. `buildUnitModule(module, facts, plan.units[u].members, false, true, info)`.
2. `translateModuleToLLVMIR(*unitModule, ctx, "eco-unit-" + to_string(u), kDisableLLVMVerify)`;
   rename `main` to `eco_main`; `finishReachability(*lm, {}, true)`; `createEcoTargetMachine(*lm,
   optLevel)`; exactly as the EcoSplit worker (`EcoSplit.cpp:922-942`).
3. `runEcoBackend` with the worker's job (`kind = EmitObjectFile`, `partition = &info`,
   `splitCodegen = 1`, `needsFramePointerAttr = true`, `parallelOpt = Cgu` at -O1 and above,
   `None` at -O0) plus the JIT flavour: `inlineTls = false`, `objectBuffer = &buffer` (in-memory
   emission), `lazyUnit = &bodies`.
4. In `runEcoBackend`'s single-object tail, after `optimizePartitionModule` and before emission
   (`EcoBackend.cpp:5630`), when `job.lazyUnit` is set: `renameLazyUnitBodies(m, owned)` (new,
   static in `EcoBackend.cpp`):

   ```cpp
   // Each owned definition n becomes __eco_body.n; a new declaration n (same type, calling
   // convention, attributes, hidden) takes every use that is not a call's callee, so every
   // address of n is n's stub. Direct calls inside the unit keep the body. Leaf import copies
   // (available_externally) are not owned and keep their names: their calls go to the stub.
   static void renameLazyUnitBodies(Module &m, ArrayRef<std::string> owned,
                                    std::vector<std::string> &bodies);
   ```

   A use is a callee use when it is the called operand of a `CallBase`, or operand 2 of a
   `gc.statepoint` (the archived 12's `isCalleeUse`). Stack map records name their function by
   relocation to the body, so the records describe the bodies, as they must: return addresses are
   in the bodies.
5. `emitObjectFile` writes into a `SmallVector` (`emitToMemory`, the archived 08's in-memory
   emission) wrapped in a `SmallVectorMemoryBuffer`.

**Hidden declarations.** In a unit, a declaration of a program-defined function or global has
hidden visibility (EcoSplit keeps Default, `:669`, `:677`; the AOT path is unchanged). Data
references then use `PC32` into the data unit, with no GOT load (spike 5); the slab keeps every
target within 2 GiB (M19). Calls stay `PLT32`; RuntimeDyld stubs them anyway (spike 4), and 09's
JITLink can relax them. Declarations of runtime functions stay Default: the host is outside the
slab and is reached through GOT and stubs in the slab.

**GC-leaf ledger.** A unit calls a gc-leaf declaration `g` with no statepoint. Its owner must stamp
`g` (CGEN_072). `GcLeafLedger::add` keeps the union of defined and stamped names seen so far and
the gc-leaf declarations whose definitions have not been seen. On each `add`: a leaf declaration
whose definition was seen unstamped is an error; a new definition that is pending as a leaf
declaration and is unstamped is an error. Both errors have `checkCrossPartitionGcLeaf`'s text. The
check runs before the unit is published, so the unstamped body never runs. In eager mode the
ledger sees every unit, which is today's join.

### 6. The data unit (M33i)

`buildUnitModule(module, facts, {}, /*withGlobals=*/true, true, info)` holds every
`llvm.mlir.global` definition of the module, with its initialiser, plus declarations of the
functions and globals the initialisers name. It has no functions, so `runEcoBackend` does no
RS4GC work in it and it has no stack map section. Local globals become External + Hidden in it
(`externalizeAllLocals`, `EcoBackend.cpp:5489`), so units can name them. It is lowered and linked
before any unit, right after the stub block; its function addresses (closure constants, effect
manager tables) resolve to stubs. Units declare the globals they use (hidden, `PC32`).

### 7. The stub block (contract 3.4; `EcoStubBlock.{h,cpp}`, new)

The stub block is written as bytes into the code slab, not assembled: no `MC`, no object, no
relocations. Spike 7: an assembled stub object for 60,000 functions costs about 0.9 s before
`main`; absolute symbols cost 35 ms.

x86-64 layout, for `N` functions, one slab allocation of three page-aligned parts:

| part | protection | content per function `i` | size |
|---|---|---|---|
| stubs | `r-x` | `ff 25 <disp32 to slot i>` (`jmp *slot_i(%rip)`), `cc cc` | 8 bytes |
| lazy entries | `r-x` | `41 bb <i>` (`mov $i, %r11d`), `ff 25 <disp32 to resolver cell>`, `cc` x 4 | 16 bytes |
| slots | `rw-` | address of lazy entry `i`, later of `__eco_body.n` | 8 bytes |
| resolver cell | `rw-` (with the slots) | address of `__eco_jit_resolver` (in the host) | 8 bytes |

arm64 layout (written, used on macOS only after a Mac step, M33c): stub `adrp x16, slot@PAGE;
ldr x16, [x16, slot@PAGEOFF]; br x16; brk #0` (16 bytes); lazy entry `movz w17, #lo; movk w17, #hi,
lsl 16; ldr x16, <resolver cell literal>; br x16` (16 bytes; the literal pool is the resolver cell
reached by `ldr` (literal) within 1 MiB, one cell per 64 KiB of entries). x16 and x17 are the
intra-procedure-call scratch registers, which no eco function receives arguments in.

`StubBlock::create(CodeSlab &, ArrayRef<IndexedFunction>, void *resolver)` computes every
displacement from the final addresses, writes the bytes while the parts are writable, flips the
code parts to read-execute (`sys::Memory::protectMappedMemory`, which also flushes the instruction
cache), and returns. Windows: the same x86-64 bytes; the lazy entries are never used there (eager).

**Symbols.** The engine defines each `n` (flags `Exported | Callable`) and each `__eco_slot.n`
(flags `Exported`) as ORC absolute symbols (`EcoJIT::defineAbsolute`) at the stub and slot
addresses; `__eco_lazy.n` is a name for tooling only. The engine itself addresses slot `i` as
`slots + 8 * i`. No unit references a slot. Spike 7: about 35 ms per 60,000 names, so both sets
cost about 70 ms for a compiler-sized program (UNVERIFIED count; step 9.3 measures).

**The stub object, as listeners see it.** The stub block is reported to the object listeners
(Design 9) as one `JitObject` named `<eco stub object>`, with its code and data ranges and its
symbols: every `n`, every `__eco_slot.n` and every `__eco_lazy.n`. It is therefore the one object
that defines every `__eco_slot.*` (13's requirement). It never goes through a linker, so 09's
JITLink cost for a large stub object (17.3 s for 16,000 stubs under assertions) does not arise;
if a later engine wants it as linked objects, `StubBlock::create` takes a function range and can
be called once per range (the layout has no cross-range references).

**Unwind.** Stubs and lazy entries only jump, so at any of their instructions the frame is the
caller's call frame: CFA = `rsp + 8`, return address at `CFA - 8` (arm64: CFA = `sp`, return
address in `x30`). One hand-encoded CIE and one FDE covering the two code parts say exactly that;
`StubBlock::create` writes them into the read-only part of the block and registers the FDE with
`__register_frame` (POSIX; on Apple the same FDE-at-a-time call `EcoJIT.cpp:146-203` uses).
Crash reports and debuggers can therefore step out of a stub. The GC never sees a stub frame: a
stub has no safepoint.

### 8. The resolver (`EcoJitResolver.cpp`, new)

**Registers to preserve on x86-64 SysV**, from Current state 3:

| register | why it is live on entry |
|---|---|
| `rdi rsi rdx rcx r8 r9` | integer and pointer arguments (the result slot is `rdi`) |
| `xmm0`-`xmm7` (128 bits) | `double` arguments; eco has no vector arguments (the ABI check below) |
| `rax` | the vector-register count of a variadic call; eco defines no variadic function, saved anyway |
| `r10` | the static chain; eco has none, saved anyway |
| stack arguments | above the return address; the resolver never touches them |
| `r11` | free: scratch in SysV, never an argument; the lazy entry puts `i` there |

Callee-saved registers are preserved by `eco_jit_resolve`'s own C ABI. The flags, the x87 state and
the upper halves of the vector registers are not arguments. `%rsp` is 8 modulo 16 at the resolver's
entry, as at any function entry; after `push %rbp`, eight 8-byte pushes and 128 bytes of `xmm`
saves it is 0 modulo 16 at the `call`.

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
    .size   __eco_jit_resolver, .-__eco_jit_resolver
)");
#elif defined(__aarch64__) && defined(__APPLE__)
// _eco_jit_resolver: stp x29, x30, [sp, #-16]!; mov x29, sp (CFI: def_cfa w29 16, offset w30 -8,
// w29 -16); save x0-x8 and q0-q7 (x8 is the indirect result register); mov w0, w17;
// bl _eco_jit_resolve; mov x16, x0; restore; ldp x29, x30, [sp], #16; br x16.
#endif
```

**Frame rule (13 and 14 rely on it; part of HEAP_102).** The stub and the lazy entry only jump, so
on entry to the resolver the caller's return address is at `sp` (x86-64: `(%rsp)`; arm64: in
`x30`, with `sp` as the caller left it). The resolver's first instructions build a standard frame
record (x86-64: `push %rbp; mov %rsp, %rbp`; arm64: `stp x29, x30, [sp, #-16]!; mov x29, sp`),
and its CFI describes exactly that record at every instruction until the record is popped just
before the final indirect jump. Nothing else may be put between the caller's call and that record.

This is the spike's resolver (`stubs.s`), which passed the 18-argument test (spike 1) and the
backtrace test (spike 2). It lives in the host binary, so its CFI is in the host's `.eh_frame`,
registered by the loader like any host function. The lazy entries reach it through the resolver
cell, so distance from the slab does not matter.

**`eco_jit_resolve(uint32_t i)`** (C++, same file), on the mutator:

```cpp
extern "C" void *eco_jit_resolve(uint32_t i) {
    eco::jit::LazyEngine *e = eco::jit::LazyEngine::running();   // set by the engine (Design 12)
    if (!e) eco::jit::fatalNoEngine(i);                          // message, then std::_Exit(125)
    return e->resolve(i);    // blocks until the unit of i is published; returns its body address
}
```

`LazyEngine::resolve(i)`: under `mutex_`, look up `u = unitOf[i]`; if `state[u] == Published`
return `body[i]` (another member's call already published it). If `NotLowered`, set `InProgress`
and enqueue `u` for the compile threads. Wait on `published_` (a `std::condition_variable`) until
`state[u]` is `Published` or `Failed`. On `Failed`, write the error (Design 14) and exit. Before
returning, execute a core-serialising instruction (x86: `cpuid` with leaf 0; arm64: `isb`), so the
mutator cannot run stale instruction bytes of the new unit. The function never allocates on the Elm
heap, never polls a safepoint and takes no allocator lock.

**ABI check.** `buildUnitPlan` sets `lazyCallable = false` with a reason for a defined function
whose calling convention is not C, whose parameters include a vector type or `x86_fp80`, or which
carries `inalloca`, `preallocated`, `swiftself`, `swifterror` or `swiftasync`. Lazy mode refuses
such a program up front (`LoweringStage::Pipeline`, `function <n> cannot be lowered lazily: <reason>;
use --eager`). Eager mode never enters the resolver and accepts it.

### 9. Linking and publishing on RuntimeDyld

The code slab, `EcoSectionMemoryManager(jit::CodeSlab &)` with `ReserveAlloc = true` and the
platform FDE registration are the archived 08's design (`CodeSlab.{h,cpp}`,
`kDefaultCodeSlabBytes = 1536 MiB`, `kMaxCodeSlabBytes = 2048 MiB`, `ECO_RUN_CODE_SLAB_MB`,
`exhaustedMessage()` "JIT code slab full: ... set ECO_RUN_CODE_SLAB_MB (at most 2048)"). One
change: the engine does not rely on ORC's listener timing. 09 found that on RuntimeDyld ORC calls
object listeners after `notifyEmitted` (`RTDyldObjectLinkingLayer.cpp:381-397`, per 09), so with
concurrent links a symbol can resolve before its object's stack map is added. Instead,
`EcoSectionMemoryManager` records, for its one object, every allocated section's name, address
and size (`allocateCodeSection` / `allocateDataSection` receive the name) and whether
`registerEHFrames` and `finalizeMemory` have run. Both run before `notifyEmitted`, hence before the
lookup that drives the link returns. Units are never freed (M33f), so `Ownership::Borrow` is sound
until the engine is destroyed, which removes every section before freeing the slab.

**`EcoJIT::linkObject(buffer, anchors) -> Expected<JitObject>`** (09's name) links one object and
runs every publication step that is not a slot store. Callers hold the engine's `linkMutex_`: one
link at a time, one object per lookup, on both linkers and in every mode including `--eager`
(09's finding 1). A link takes about 0.15 ms (spike 1); one object per lookup also bounds the
compile thread's stack use (09: about 19 KiB per link, against 2-5 KiB per object for one lookup
of many). In order:

1. `addObject(buffer)`, then one ORC lookup of `anchors` (the unit's body names) with
   `MatchAllSymbols`. When it returns, RuntimeDyld has loaded the object into one slab block,
   applied relocations, registered its FDEs (`registerEHFrames`) and finalised protections, which
   invalidates the instruction cache where the platform needs it (`finalizeMemory`). The engine
   checks the memory manager's record says so; otherwise it is a link error.
2. 07's `addSection(bytes, size, Ownership::Borrow, loadBase, error)` for the object's
   `.llvm_stackmaps` section, from the record (no section, no call).
3. The `JitObjectListener`s of `EcoJITOptions::objectListeners` (M28; 13's): called once for this
   object with its `JitObject` (name, ranges from the record, defined symbols with addresses), on
   this compile thread. The same call is made for the stub object (Design 7), the data unit and,
   after 11, a cached object.
4. Return the `JitObject` (its symbols give the body addresses).

The lazy engine then, still under `linkMutex_`:

5. `ledger.add(unit.gcReport)`; on error the unit fails (Design 14).
6. The unit log's code rows (Design 18), when it is on.
7. For each member `i`, in member order: `std::atomic_ref<uint64_t>(slot[i]).store(body[i],
   std::memory_order_release)`. An aligned 8-byte store is single-copy atomic.
8. Under `mutex_`: `state[u] = Published`; `published_.notify_all()`.

This is M33f's order: linked and relocated in the slab (1); unwind data registered (1); stack map
section added (2); tooling events (3); instruction cache coherent (1); each slot written with one
release store (7); then the mutator released (8). The stack map follows the unwind registration
here, not precedes it; no thread can tell, because nothing points into the unit before step 7.
A body symbol that ORC can resolve early is harmless: no object references `__eco_body.n` (units
reference `n`, the stub), and the engine reads body addresses only from step 4. **Coherence on x86-64**: the mutator executes code another thread
wrote, so it must serialise before running it; it does, in `resolve`, before it returns into the
resolver. Every unit published after start is published while the mutator waits in `resolve`
(lazy lowering happens only on request, M33k), so the mutator always passes that instruction
before it can reach new code. **arm64**: the compile thread's `finalizeMemory` invalidates the
range (`sys::Memory::InvalidateInstructionCache`), and the mutator's `isb` completes it.

### 10. Why no collection can start during a resolve (M33e)

1. A collection runs only on the heap-owning mutator thread (`Allocator.cpp:470-482`,
   `Allocator.hpp:543` `tl_heap_`), and only when that thread calls the safepoint poll or an
   allocation entry point (`RuntimeExports.cpp:4777-4789`; requests merely set the bump end,
   `NurserySpace.hpp:205-209`, from `ThreadLocalHeap.cpp:425-440` on the mutator).
2. There is one mutator (`THEORY.md:25`, `Allocator.cpp:335-342`). While it is parked in
   `resolve` it calls neither: `eco_jit_resolve` and the resolver allocate nothing on the Elm heap
   and contain no safepoint (Design 8; the test of step 7 checks with a symbol scan that
   `EcoJitResolver.cpp` and `EcoLazyEngine.cpp` reference no allocator entry point).
3. Compile threads are not mutators (no `initThread`) and never call the allocator; a call would
   hit the `tl_heap_` assertion (`Allocator.cpp:471`) in a debug build, so the tests catch one.
4. Background markers do not need the parked mutator. An episode is launched by the mutator and
   runs without it (`OldGenSpace.cpp:4458-4469`, `:4486-4537`); a marking run ends when all its
   participants are idle, and an assisting mutator leaves the run before it returns to compiled
   code (`MarkWork.hpp:16-31`, `:601-613`), so a mutator in compiled code, and hence in a stub, is
   never a participant. Members wait only for a new episode (`GCHelperPool.cpp:614-672`). Every
   allocator wait is a helper waiting for work or the mutator waiting for helpers
   (`GCHelperPool.cpp:243`, `:289`, `:306`, `:318`, `:434`, `:494`, `:649`, `:712`, `:740`). So
   markers run to the end of their episode while the mutator is parked, and the mutator reaps them
   at its next pause as usual (`OldGenSpace.cpp:4576-4598`).
5. The compile threads take only: the engine's `mutex_` and `linkMutex_`, the slab's mutex, ORC
   and LLVM's own locks, `__register_frame`'s object-list lock, 07's writer lock and `malloc`. The
   mutator holds none of these while it runs compiled code: it takes `mutex_` only inside
   `resolve` and releases it while waiting; 07's lock is held by `addSection`, not across a walk;
   the unwinder's lock is held inside one FDE search, not across a call into compiled code. Markers
   take none of the compile threads' locks (07: GC helpers never read the stack map). No cycle of
   waits exists.
6. Compile threads run only before `main` and while the mutator is parked. So at every collection
   they are idle on their queue's condition variable, holding no lock. A fork for a snapshot (HEAP_100
   fork limit) therefore never copies a compile thread in the middle of a link.

HEAP_102 states these rules; step 7's tests check them (Tests: `JitLazy/NoGcInResolve`).

### 11. `EcoJIT`'s interface (linker-neutral, for 09)

`EcoJIT.h` keeps no MLIR and no packed calling convention:

```cpp
struct EcoJITOptions {
    uint64_t codeSlabBytes = 0;            // 0: codeSlabBytesFromEnvironment()
    Elm::StackMap *stackMap = nullptr;     // where each object's stack map section is added
    std::vector<JitObjectListener *> objectListeners;   // M28; EcoJITTypes.h
    // (deleted: transformer, jitCodeGenOptLevel)
};
// runtime/src/jit/EcoJITTypes.h (new; LLVM-free; 09 keeps the file name):
// struct JitSymbol { std::string name; uint64_t address, size; bool code; };
// struct JitObject { std::string name; std::vector<std::pair<uint64_t, uint64_t>> code, data;
//                    std::vector<JitSymbol> symbols; };
// struct JitObjectListener { virtual ~JitObjectListener(); virtual void objectLinked(const JitObject &) = 0; };
// Listeners are called on a compile thread (or the loading thread before main), one object at a
// time, before any slot points into the object. JitObject data stays valid for the engine's life.
class EcoJIT {
public:
    static llvm::Expected<std::unique_ptr<EcoJIT>> create(const EcoJITOptions &options);
    ~EcoJIT();                             // removes stack map sections, frees the slab
    llvm::Error defineAbsolute(llvm::ArrayRef<std::pair<std::string, uint64_t>> symbols);
    llvm::Error addObject(std::unique_ptr<llvm::MemoryBuffer> object);
    // Resolves `names` (hidden symbols included); links what they need first. Thread-safe.
    llvm::Expected<std::vector<uint64_t>> lookupAll(llvm::ArrayRef<std::string> names);
    // Design 9 steps 1-4: links one object (one lookup), adds its stack map section, calls the
    // listeners, returns its symbols. The caller serialises links.
    llvm::Expected<JitObject> linkObject(std::unique_ptr<llvm::MemoryBuffer> object,
                                         llvm::ArrayRef<std::string> anchors);
    // Reports a region the engine wrote itself (the stub object) to the listeners.
    void announceObject(const JitObject &object);
    llvm::Error registerSymbols(llvm::function_ref<llvm::orc::SymbolMap(llvm::orc::MangleAndInterner)>);
    // 04's pre-check, fed once from the up-front module: every external declaration with uses
    // must be in the table; an error lists the missing names in 04's text.
    llvm::Error expectExternalNames(llvm::ArrayRef<std::string> names);
    llvm::Error initialize();              // 04 (public)
    void echoSessionErrors(llvm::StringRef prefix, llvm::raw_ostream &os);   // 04
    jit::CodeSlab &codeSlab();
    std::pair<uint64_t, uint64_t> codeSlabRange() const;
    unsigned stackMapSectionCount() const;
    static void setupTargetTripleAndDataLayout(llvm::Module *, llvm::TargetMachine *);   // kept
};
```

`linkObject` is the archived 12's `linkLate` for one object, plus the publication steps. 04's per-object
pre-check moves to `expectExternalNames`, because a unit object is linked when it is first called,
long after start-up; checking every external name once, up front, keeps "a missing symbol is a
start-up error". Deleted: `create(mlir::Operation *, ...)`, `lookup`, `lookupPacked`,
`invokePacked`, `getStackMapData`, `StackMapData`, `packFunctionArguments`,
`EcoJITOptions::transformer` and `jitCodeGenOptLevel`. `EcoJIT.h` no longer includes MLIR.

### 12. The lazy engine and the loader

```cpp
// runtime/src/jit/EcoLazyEngine.h (new)
namespace eco::jit {
// Called on each compile thread (13's crash reporter registers and forgets the thread; 03 may
// install per-thread state). Any member may be empty.
struct CompileThreadHooks {
    std::function<void()> threadStarted;                  // first thing on the new thread
    std::function<void()> threadEnding;                   // last thing before it exits
    std::function<void(uint32_t unit, llvm::StringRef head)> unitBegins;   // before extraction
    std::function<void(uint32_t unit, bool ok)> unitEnds;                  // after publish or failure
};
// Called on the compile thread when a unit fails after the guest started; 03 prints
// "eco-run: cannot lower or link <fn>: <err>" and calls _Exit(125). It should not return; if it
// does, the engine does Design 14's default.
using LateFailure = std::function<void(llvm::StringRef function, llvm::StringRef error)>;
struct LazyTotals {
    uint32_t functions = 0, units = 0;
    uint32_t unitsBeforeMain = 0, unitsAfterMain = 0;     // lowered (and published)
    uint64_t pauses = 0;                                  // resolves that waited for a unit
    uint64_t pauseTotalNs = 0, pauseMaxNs = 0;            // mutator time parked in resolve
};
// The head function of the unit this thread is lowering, or null. For the host's LLVM fatal-error
// and bad-alloc handlers (03), which 08 never installs itself.
const char *currentLoweringFunction();
class LazyEngine {
public:
    struct Options {
        unsigned threads = 0;                  // 0: min(hardware threads, 8)
        bool eager = false;
        std::string fatalPrefix = "eco-run: ";
        LateFailure lateFailure;
        CompileThreadHooks compileThreadHooks;
        uint64_t epochMonotonicNs = 0;         // unit log epoch (03 passes processEpoch); 0: now
    };
    static llvm::Expected<std::unique_ptr<LazyEngine>> create(
        std::unique_ptr<mlir::MLIRContext>, mlir::OwningOpRef<mlir::ModuleOp> frozen,
        UnitPlan plan, ObjectLoweringOptions lowering, std::unique_ptr<EcoJIT> jit, Options);
    llvm::Error start();                 // Design 2 steps 6-7; sets running() on success
    void markMainStarted();              // called by the host's last hook before main
    uint64_t address(llvm::StringRef n) const;   // the stub of n
    void *resolve(uint32_t i);           // Design 8
    LazyTotals totals() const;
    bool stackMapsComplete() const;      // every published unit's section added and verifySections()
    void finishForExit();                // see below
    static LazyEngine *running();
    ~LazyEngine();                       // clears running(), joins threads, then the EcoJIT
};
}
```

- Compile threads: `threads` from `--jit-threads=<n>`; 0 means `min(std::thread::hardware_concurrency(),
  8)`; at least 1. They wait on a queue; each takes a unit, lowers it (`UnitLowerer::lowerUnit`), and
  links and publishes it (Design 9). Lazy mode uses one at a time after `main` starts (one request
  at a time); the others serve start-up and eager mode. The cap of 8 is the AOT backend's own
  behaviour bound: memory is about 50-120 MB per busy worker at -O0 (Current state 7: 991 MB for
  24 workers against 395 MB for one); step 9.4 records it.
- **Thread stack: 8 MiB, explicit.** Compile threads are `llvm::thread`s created with
  `StackSizeInBytes = 8 << 20`. MLIR translation, LLVM's optimiser and code generation and one ORC
  link (about 19 KiB, 09) recurse deeply on large functions, and the platform default is small on
  static musl (128 KiB, UNVERIFIED) and differs between platforms. 8 MiB is the usual glibc main
  stack limit, under which the AOT driver's workers already run; it is reserved, not committed,
  so it costs address space only.
- `markMainStarted` separates "before main" from "after main" in `LazyTotals` and the unit log;
  hosts call it from 02's last hook before `callMain`.
- `finishForExit()`: sets `closing_`; waits, under `linkMutex_`, for a link in progress to end;
  from then on compile threads take no new unit and a `resolve` that would need one exits through
  `lateFailure` with `engine is shutting down`. Exit paths (03's exit hook, `eco_terminate_process`)
  call it so that `exit` never runs static destructors while a compile thread is inside LLVM.
- **Diagnostics.** The engine installs one MLIR diagnostic handler on its own context at creation;
  it routes each error to the unit of the calling thread (a `thread_local` pointer set during
  `lowerUnit`) and otherwise passes it to the previous handler. Each `lowerUnit` sets an
  `LLVMContext` diagnostic handler on its own context that records `DS_Error` diagnostics (an
  inline assembly error, for example) and makes the unit fail with their text, instead of LLVM's
  default `report_fatal_error`. 08 installs no `llvm::install_fatal_error_handler` or bad-alloc
  handler: the host owns those (03), and `currentLoweringFunction()` lets them name the function.
- **Room for later work (12's Appendix B, not built here).** The unit state machine has a state
  `Linked` (linked and registered, slots not yet written) between `InProgress` and `Published`.
  Speculative lowering would lower and link units ahead on idle compile threads and leave them
  `Linked`; `resolve` finding a `Linked` unit only writes its slots (while the mutator is parked,
  M33f holds). That would break Design 10 item 6 (compile threads idle at every collection), so
  such a change must re-check the fork rule (HEAP_100) and the lock list of item 5. Nothing in
  this plan's interfaces prevents it. **One large unit on several threads** is not supported and
  not cheap: a unit is one LLVM module; splitting it would mean several sub-objects whose mutual
  calls go through stubs, linked together and published at once. The default cap bounds a unit
  at about 4,096 ops plus one head (Bench's largest head is 20,647 ops), so a single resolve is
  bounded by one large function's lowering; step 9.2 records the longest pause.
- `running()` is one process-wide `std::atomic<LazyEngine *>`. Only one program runs at a time
  (`EcoRunner.hpp:10-12`), and `create` fails if another engine is running.
- The `MLIRContext` is created with threading enabled and owned by the engine, with the module,
  for the whole run (contract 3.1).

```cpp
// runtime/src/jit/EcoProgramLoader.h (the archived 08's file, reshaped)
namespace eco::jit {
struct LoadOptions {
    ObjectLoweringOptions lowering;        // optLevel (default 2), unitMaxOps; 10 adds jitInlineTls
    unsigned threads = 0;                  // --jit-threads
    bool eager = false;                    // --eager, ECO_JIT_EAGER=1
    bool verbose = false;
    LoweringStats *stats = nullptr;
    EcoJITOptions engine;                  // slab size, stack map, objectListeners (13)
    std::string fatalPrefix = "eco-run: ";
    LateFailure lateFailure;               // 03
    CompileThreadHooks compileThreadHooks; // 13
    uint64_t epochMonotonicNs = 0;         // unit log epoch
};
struct LinkedProgram {
    std::unique_ptr<LazyEngine> engine;
    int64_t (*entry)() = nullptr;          // the stub of eco_main
    void (*initGlobals)() = nullptr;       // the stub of __eco_init_globals, or null
    bool lazy = true;                      // false when eager, or by platform
    LazyTotals lazyTotals() const { return engine->totals(); }
    bool stackMapsComplete() const { return engine->stackMapsComplete(); }
    void finishForExit() { engine->finishForExit(); }
};
llvm::Expected<LinkedProgram> loadProgram(std::unique_ptr<llvm::MemoryBuffer> mlir,
                                          const LoadOptions &options);
// Blank-separated flags in eco-run's spelling: -O0..-O3, --eager, --jit-threads=<n> (0..256).
// The last occurrence wins. For ECO_RUNNER_FLAGS.
bool applyLoadFlags(llvm::StringRef flags, LoadOptions &options, std::string &error);
// Empty where lazy lowering is supported; otherwise "platform" (M33c).
llvm::StringRef lazyUnsupportedReason();
}
```

`lazyUnsupportedReason()` is empty on Linux x86-64 (glibc and static musl) and `"platform"`
elsewhere; there `loadProgram` runs eager and 03 prints `eco-run: lazy: off (platform)` with
`--verbose`. `ECO_JIT_EAGER=1` sets `eager` (run-only, M23: it never changes an object).

### 13. Modes

| mode | units lowered before `main` | resolver | objects |
|---|---|---|---|
| lazy (default on Linux x86-64) | data, `__eco_init_globals`, `eco_main` | used | the same in all modes |
| eager (`--eager`, `ECO_JIT_EAGER=1`, other platforms) | all, in parallel | never entered | the same |
| smallest units (`ECO_JIT_UNIT_MAX_OPS=0`) | as the mode says | as the mode says | one function per object |

Because the objects do not depend on the mode, 11's key needs no mode bit; it needs
`ECO_JIT_UNIT_MAX_OPS` (M23: `ECO_JIT_*` changes objects).

### 14. Errors (M33g)

| when | where it shows | text |
|---|---|---|
| before the guest starts (parse, pipeline, plan, ABI check, slab, symbols, start-up units) | `loadProgram` returns `LoweringError{stage, text}`; hosts map it as the archived 08's table did | `EcoRunner`: `Failed to create execution engine: <text>`; `ecoc`: same, status 1 |
| a unit after the guest started (lowering, an LLVM or MLIR error diagnostic, link, ledger, slab) | the compile thread | `lateFailure(n, error)` when set (03); otherwise one line on stderr, `<fatalPrefix>cannot lower or link <n>: <error>`, then `std::_Exit(125)` |
| an LLVM assertion or `report_fatal_error` | LLVM, then the host's handler (03), which can name `currentLoweringFunction()` | `SIGABRT` or the host's text |
| the slab runs out | a link error, so a unit failure | `...: JIT code slab full: ... set ECO_RUN_CODE_SLAB_MB (at most 2048)` |

`<n>` is the head function of the failing unit (the function whose call requested it, when that
is known). The mutator's stack holds compiled frames, so an error cannot unwind out of `resolve`:
the process ends. Only one thread reports: the first compile thread to fail takes a process-wide
`std::atomic_flag`; any later one blocks forever (the process is about to end), as the archived
03's fatal handler did. `EcoRunner` sets `fatalPrefix = "EcoRunner: "` and no `lateFailure`; each
E2E program runs in its own child process (Current state 1), so an exit ends only that test.

`ECO_RUN_FAULT_LOWER=<function name>` (new, read once): lowering the unit that holds that function
fails with `fault injected (ECO_RUN_FAULT_LOWER)`. It is the negative control for 06 and step 7.

### 15. Memory (contract 3.7)

The module, the plan, the stub block and every published unit stay for the run. Expected costs:

- The frozen module: the up-front MLIR in memory (`ecoc -emit=jit` reports it; UNVERIFIED for the
  compiler, step 9.4).
- Each unit object: at least three pages of slab (code, read-only, read-write groups; the GOT lands
  in read-write). The spike's stub object, three small sections, used 12 KiB (stub text at
  `...7000`, the next object at `...a000`). Bench's 6,524 units, if all were lowered, would use
  about 76 MiB of slab at that floor; RSS counts only touched pages.
- Per compile thread: one `LLVMContext` and module at a time.

Step 9.4 measures peak RSS of `ecoc -emit=jit` and `EcoRunner` lazy and eager at -O0 and -O2 on
Bench and, when present, the compiler's MLIR (with a load-only mode), against `eco-boot-native`'s
lowering peak. The eco-run figures of contract 3.7 are 03's (Requirements on later plans).

### 16. Hosts

**`EcoRunner`.** `Options` loses `enableOpt` and gains `unsigned optLevel = 0; unsigned jitThreads =
0; bool eager = false;` (02's `captureOutput` and `programThread` stay). The constructor applies
`ECO_RUNNER_FLAGS` with `applyLoadFlags` (error: every `run` returns `errorMessage =
"ECO_RUNNER_FLAGS: <error>"`). `Impl::run` calls `loadProgram(getMemBufferCopy(source), lo)` with
`fatalPrefix = "EcoRunner: "` and then 02's `runProgram` with these hooks: `installStackMap` returns
`linked.stackMapsComplete()`; `initGlobals` calls `linked.initGlobals`; `beforeMain` calls
`engine->markMainStarted()` (after 02's capture hook); `callMain` calls `linked.entry()`. The
`LinkedProgram` is destroyed after `runProgram` returns (after
`cleanupThread`), which stops the compile threads, removes the sections and frees the slab.

**`ecoc -emit=jit`.** `runJIT` reads the input with `MemoryBuffer::getFile`, builds `LoadOptions`
from `ECO_RUNNER_FLAGS` (error: `ECO_RUNNER_FLAGS: <error>`, status 1) and `-opt` (`optLevel = 2`),
and calls `loadProgram`. It prints `main() returned: <n>`, `Stack map: <k> sections` when `k > 0`,
and `JIT execution completed successfully`. A new option `-jit-load-only` (new) stops after
`loadProgram` and prints `units: <total> lowered: <k> slab: <bytes>`, for step 9's memory and
start-up measurements.

**Closed world.** Both become closed world, as `eco-run` will be: the packed wrappers that forced
open world are gone, so the `-exe-reachability` refusal goes and
`test/codegen/reach_jit_rejected.mlir` becomes `reach_jit_closed_world.mlir` (it runs and checks
the result). The archived 08's census (step 8.4) decides whether any fixture needs an
`-jit-open-world` option; none is expected.

### 17. What is deleted (contract 3.6)

`BackendKind::JITInvokePacked` and its case (`EcoBackend.h:151-164`, `EcoBackend.cpp:5644-5661`);
the IR path of `EcoJIT` (Design 11); `EcoRunner::Impl::executeJIT` and `runPipeline`; `ecoc`'s
IR `runJIT` body; `mlir::makeOptimizingTransformer` use. The whole-program
`lowerMlirToObjects` and the "JIT objects equal AOT objects" check are not created (they were the
archived plan's). `ECO_JIT_PATH=ir`, a temporary switch of steps 8-9, is deleted in step 10.

### 18. The unit log (`ECO_RUN_UNIT_LOG`, for 12)

`ECO_RUN_UNIT_LOG=<prefix>` (new; run-only by its `ECO_RUN_` prefix, never in 11's key) makes the
engine write four files. Column names are 12's (12, Contract changes item 1), with two additions
at the end of rows, which 12's reader ignores if it reads by header. Unset, each event costs one
predicted branch on a `const bool`. Every row is formatted into a stack buffer and written with one
`write(2)` on a file opened `O_APPEND`, by the thread the event happens on, so the files are
complete on any exit path and nothing allocates on the Elm heap (M33e). Times are seconds since
the epoch (`LoadOptions::epochMonotonicNs`, `CLOCK_MONOTONIC`; 03 passes its `processEpoch()`),
six decimals.

- `<prefix>.functions.csv`, written when the plan is built: header `index,name,unit,ops`; one row
  per defined function (`ops` = the MLIR op count, the plan's cost).
- `<prefix>.plan.csv`, at the same time: first line `# eco-run unit plan v1 plan_hash=<16 hex>
  units=<n> functions=<n> max_ops=<cap>`, then header `unit,ops,members,refs`: `members` the
  space-separated function indices in member order, `refs` the space-separated ascending ids of
  other units that the members call or take the address of. `plan_hash` is the first 8 bytes of
  SHA-256 over the units and their member names in order; it depends on nothing but the plan.
- `<prefix>.events.csv`: first line `# eco-run unit events v1 epoch_monotonic_ns=<n> level=<0-3>
  mode=<lazy|eager> threads=<n> plan_hash=<hex>`, then header
  `unit,trigger,requester_tid,request_s,start_s,lowered_s,published_s,released_s,thread,object_bytes,cache`.
  `trigger` is `main` (unit -1, written by `markMainStarted`, with the program thread's tid),
  `start` (data unit as unit -3, and the units lowered before `main`), `eager`, or
  `call:<function index>` (a first call; `requester_tid` from `gettid()` in `eco_jit_resolve`).
  `thread` is the compile thread's number (0-based). `cache` is `none` until 11, then `hit` or
  `miss`.
- `<prefix>.code.csv`: header `function,start,size,unit`: one row per body of a published unit
  (start in hex), written in Design 9 step 6, before the slot stores; one row with function `-1`
  per unit object's code range; one row with function `-2` (unit -2) for the stub object's code
  range; one row with function `-3` (unit -3) for the data unit.

Unit ids are assigned in plan construction order (Design 3: roots first), identical across
levels, modes, thread counts and cache use (CGEN_106).

### 19. AOT unchanged (M33j)

Every AOT change in this plan is a refactor: `buildSplitFacts` + shared helpers, the flavour field
`inlineTls` (true for AOT, so the four sites compute the same value), the in-memory emission
(AOT keeps the file), and fields that default to the AOT behaviour (`lazyUnit = nullptr`,
`hiddenProgramDecls = false`). Step 0 records object hashes; steps 1-5 and 10 compare.

## Implementation steps

Common setup for every step:

```sh
mkdir -p /tmp/eco-jit-08; cd /tmp/eco-jit-08; ulimit -c 0
B=/work/build; C=$B/runtime/src/codegen; T=$B/test
```

Each build is `cmake --build $B --target <t> 2>&1 | tee <file>`; each test command runs once, into
a file. The full gate and `ECO_HEAP_VALIDATE` run only at the end, on the user's go (CLAUDE.md;
memory: "full gate only on the user's explicit go").

### Step 0: baselines

1. AOT object hashes (M33j): for `Bench.mlir` and `HttpEcho.mlir` from
   `$B/eco-system-examples/`, at `-O 0` and `-O 2`, `$C/eco-boot-native <in> --emit=obj -O <l> -o
   /tmp/eco-jit-08/aot-before/<name>-O<l>.o`; `sha256sum` into `aot-before.txt`. Also the default
   and `ECO_MLIR_SPLIT=0` split paths of one program, as the archived 08 did.
2. Suite baselines, each once: `$T/test --filter elm 2>&1 | tee s0-elm.txt` with `/usr/bin/time
   -f %e` (wall `T0`); `$T/test --filter codegen 2>&1 | tee s0-cg.txt`; `$T/stress-test 2>&1 | tee
   s0-stress.txt`. Record totals and the failure sets.
3. 01's start-up session with engines `aot` and `ecoc-jit` (`startup.py --engines=aot,ecoc-jit
   pre-08`) if 01 has landed; otherwise `ecoc Bench.mlir -emit=jit` and `-emit=jit -opt` wall and
   peak RSS with `/usr/bin/time -f "%e %M"`.

Check: the files exist; totals recorded at the top of `/tmp/eco-jit-08/NOTES.txt`.

### Step 1: pipeline helpers

Files: `runtime/src/codegen/EcoPipeline.{h,cpp}`, `runtime/src/codegen/EcoNativeDriver.cpp`.

Add `eco::closedWorldPipelineOptions()` (`capClosedWorld = true`, `capRoots = {"main",
"__eco_init_globals"}`, reachability on, as `EcoNativeDriver.cpp:107-137` sets them) and
`eco::runEcoToLLVMPipeline(ModuleOp, const EcoPipelineOptions &, LoweringStats *, bool
applyCLOptions = false)` (the body of `runPipeline`, `EcoNativeDriver.cpp:107-137`: a
`PassManager`, CL options when asked, the verifier off unless `ECO_LOWERING_VALIDATION`, stats
instrumentation, `buildEcoToLLVMPipeline`, run). `EcoNativeDriver.cpp`'s `runPipeline` calls them.

Check: `cmake --build $B --target eco-boot-native ecoc`; step 0.1's hashes equal.

### Step 2: object flavour and in-memory emission

Files: `EcoBackend.{h,cpp}`, new `runtime/src/codegen/EcoObjectLowering.h`.

1. `EcoBackendJob::inlineTls` (default true); the four sites (`:5358`, `:5374`, `:5375`, `:5386`)
   use `job.inlineTls && job.kind == BackendKind::EmitObjectFile`. The JIT sets it false.
2. `EcoObjectCodegenOptions { bool dwarfUnwindAlways = false; }` passed to
   `createEcoTargetMachine` (new defaulted parameter); `dwarfUnwindAlways` sets
   `MCOptions.EmitDwarfUnwind = Always` (Apple; as `EcoJIT.cpp:376-377`).
3. `EcoBackendJob::objectBuffer` (`llvm::SmallVectorImpl<char> *`, default null): when set,
   `emitObjectFile` writes there (`raw_svector_ostream`) instead of `objectFilePath`.
4. `EcoObjectLowering.h`: `ObjectFlavour { Linker, Jit }`, `ObjectLoweringOptions { unsigned
   optLevel; ObjectFlavour flavour; unsigned unitMaxOps; bool verbose; LoweringStats *stats; }`,
   `LoweringStage { Parse, Pipeline, Plan, Symbols, Backend, Link }`, `LoweringError` (an
   `llvm::ErrorInfo` with `stage` and `text`).

Check: build `eco-boot-native ecoc EcoRunner`; hashes equal.

### Step 3: EcoSplit in two layers

Files: `EcoSplit.{h,cpp}`.

1. Move the whole-module part of `buildPartitions` (`:341-460`, `:470-560` facts that do not
   depend on owners) into `buildSplitFacts`; the per-partition roles, declarations and module
   construction (`:463`, `:564-725`) into a static `buildOnePartition(..., OwnedMode)`.
   `buildPartitions` = facts + LPT owners + `buildOnePartition(Move)` per partition + the serial
   moves, in today's order.
2. `buildUnitModule` = roles for `owned` + `buildOnePartition(Clone)`; `hiddenProgramDecls` sets
   Hidden on declarations of symbols defined in the module; `withGlobals` adds every global
   definition and no function.
3. `EcoSplit.h`: fix the stale comment `:75-80` (the split runs at -O0 since PR 43) and document
   the two new functions.

Check: hashes equal; `ECO_MLIR_SPLIT_OWNERS=1` census of Bench identical to step 0's (run once
before and after, `diff`); a new unit test `EcoSplitUnitModule` (Tests) passes, including its TSan
leg.

### Step 4: the unit plan

Files: new `runtime/src/codegen/EcoUnitPlan.{h,cpp}`; `ecoc.cpp`; `runtime/src/codegen/CMakeLists.txt`
(`EcoUnitPlan.cpp` into `EcoNativeDriverStatic`).

1. Design 3, with the ABI check of Design 8. Post-dominators with the iterative algorithm on
   block indices; SCCs with an iterative Tarjan; per function in `eco::forEachChunk`.
2. `ecoc -emit=unit-plan` (new emit action): prints `unit <k> ops <n>: <member> <member> ...` per
   unit, then `units: <total>`, for fixtures and for step 9.

Check: lit fixtures `test/codegen/unit_plan_*.mlir` (Tests) pass; `ecoc Bench.mlir -emit=unit-plan
--exe-reachability` gives 6,524 units at the default cap, as the spike (Current state 7), or the
difference is explained in NOTES.txt; time under 0.2 s in the `  unit plan` row.

### Step 5: lowering a unit

Files: new `runtime/src/codegen/EcoUnitLowering.{h,cpp}` (into `EcoNativeDriverStatic`);
`EcoBackend.{h,cpp}` (`lazyUnit`, `renameLazyUnitBodies`).

1. Design 5 and 6. `UnitLowerer` registers its own stats rows: `  unit extract`, `  unit
   translate`, and the worker rows `EcoBackend` already records.
2. The tool `eco-native-lower-check` (new source `runtime/src/codegen/EcoNativeLowerCheck.cpp`,
   CMake `add_llvm_executable(eco-native-lower-check ...)` with `EXCLUDE_FROM_ALL`, linking
   `EcoNativeDriverStatic`). The name is the archived 08's, kept because 10 and 13 use it; its
   job is now dump and inspection, not equality with AOT:
   `eco-native-lower-check <in.mlir> -O<l> --out=<dir> [--unit-max-ops=<n>] [--units=<k,...>]`
   runs Design 2 steps 1-4 and writes `<dir>/plan.txt` (as `ecoc -emit=unit-plan`),
   `<dir>/unit-<k>.o` for every unit (or the listed ones) and `<dir>/data.o`, lowered in parallel
   with the flavour of `ObjectLoweringOptions` (10 adds `--jit-inline-tls` there). Step 7 adds
   `<dir>/stubs.bin` and `<dir>/stubs.txt` (the stub block's bytes as written at a base address of
   0x10000000, and its symbol table), so the whole program can be inspected without running it.

Check: for one E2E fixture, `eco-native-lower-check`; `llvm-nm` shows `__eco_body.*` definitions,
hidden undefined `n` references, no `n` definitions; `llvm-readelf -r` shows `PC32` for globals;
hashes of step 0 equal (AOT untouched).

### Step 6: the code slab and the object engine

Files: new `runtime/src/jit/CodeSlab.{h,cpp}`; `runtime/src/jit/EcoJIT.{h,cpp}`.

1. `CodeSlab` as the archived 08 (Design 9).
2. `EcoJIT`: add `create(const EcoJITOptions &)`, `defineAbsolute`, `addObject`, `lookupAll`,
   `linkObject`, `announceObject`, `expectExternalNames`, `codeSlabRange`, `stackMapSectionCount`;
   new `runtime/src/jit/EcoJITTypes.h`; `EcoSectionMemoryManager` keeps its per-object record and
   `linkObject` does Design 9 steps 1-4. The IR `create` and its `StackMapListener` stay until
   step 10 (two constructors, one class). 04's process-symbol rules apply to both.

Check: build; `$T/test --filter JitObjects` (new unit tests, Tests) passes.

### Step 7: stub block, resolver, lazy engine

Files: new `runtime/src/jit/EcoStubBlock.{h,cpp}`, `EcoJitResolver.cpp`, `EcoLazyEngine.{h,cpp}`;
`EcoNativeLowerCheck.cpp` (stub dump). `eco_jit_resolve` keeps its name: 04 lists it in
`kArchiveSymbols` (04's own change), so the linker keeps it in every host. If 04's landed table
lacks it, this step adds it to 04's hand list (M29: a change to earlier code is this plan's step).

1. Designs 7, 8, 10 and 12: the stub block, the resolver, the engine with its compile threads
   (8 MiB stacks), `CompileThreadHooks`, `lateFailure`, `LazyTotals`, `finishForExit`,
   `currentLoweringFunction`, the diagnostic routing of Design 12 and the ledger.
2. The unit log (Design 18).

Check: `$T/test --filter JitLazy` (Tests) passes, in the default build and once under TSan
(`cmake --preset` with `-fsanitize=thread` in a separate build dir, `/tmp/eco-jit-08/tsan`).

### Step 8: the loader and the hosts

Files: new `runtime/src/jit/EcoProgramLoader.{h,cpp}`; `EcoRunner.{hpp,cpp}`; `ecoc.cpp`;
`runtime/src/codegen/CMakeLists.txt`; `test/CMakeLists.txt`; `test/codegen/reach_jit_rejected.mlir`
-> `reach_jit_closed_world.mlir`.

1. `EcoProgramLoader` library: sources `EcoProgramLoader.cpp`, `EcoLazyEngine.cpp`,
   `EcoStubBlock.cpp`, `EcoJitResolver.cpp`, `EcoJIT.cpp`, `CodeSlab.cpp`, `RuntimeSymbols.cpp`;
   `target_link_libraries(EcoProgramLoader PUBLIC EcoNativeDriverStatic EcoJitSymbols
   LLVMOrcJIT)`; C++20, exceptions as the archived 08's block. `EcoRunner` and `ecoc` drop their own
   `EcoBackend.cpp`, `EcoPipeline.cpp`, `LoweringStats.cpp`, `RuntimeSymbols.cpp`, `EcoJIT.cpp`
   and link `EcoProgramLoader`.
2. Hosts as Design 16. Until step 10, `ECO_JIT_PATH=ir` keeps today's IR flow in both hosts.
3. The census, each once: `ECO_JIT_PATH=ir $T/test --filter codegen`, then `$T/test --filter
   codegen`; equal failure sets to step 0, except fixtures that change for closed world (handled
   as the archived 08's step 6.5).

Check: the census; `$T/test --filter elm 2>&1 | tee s8-elm.txt` with the totals of step 0.

### Step 9: measurements

Run on a quiet machine (load below 1.0 at each start); each command once.

1. **Stub cost.** Fixture `test/jit/lazy_stub_call.mlir` (new): `main` loops 2e8 times calling a
   small non-inlined function `@callee` (marked `noinline` through `passthrough`) and returns the
   sum. `ECO_JIT_UNIT_MAX_OPS=0` (callee in another unit: call through RuntimeDyld's stub and eco's
   stub) against the default cap (callee in `main`'s unit: direct call); `ecoc -emit=jit -opt`,
   wall with `/usr/bin/time`. Report ns per call of the difference. Bar: at most 1.0 ns per call
   (spike: 0.24 ns).
2. **Cap default.** For caps 0, 256, 1024, 4096, 16384 and 4294967295: (a) `$T/test --filter elm`
   wall, lazy; (b) Bench `ecoc -emit=jit` wall at -O0 and -O2, lazy; (c) units lowered, pause
   count, total and longest pause (from `ECO_RUN_UNIT_LOG=/tmp/eco-jit-08/ul-<cap>-O<l>`). Rule: the default is the smallest cap whose (a) and (b) are within 2 % of the best cap's;
   ties go to the smaller cap. Write the value into `kDefaultUnitMaxOps` and the rows.
3. **Start-up and steady state.** 01's start-up session `startup.py --engines=aot,ecoc-jit` with
   `ECO_RUNNER_FLAGS` unset (lazy) and `--eager`, labels `08-lazy`, `08-eager`; compare to step 0.
4. **Memory.** `/usr/bin/time -f "%e %M"` for `ecoc -emit=jit -jit-load-only` (lazy and eager) and
   `ecoc -emit=jit` on Bench at -O0 and -O2, and `eco-boot-native --emit=obj` on the same input.
   With the compiler's MLIR present (found by `find $B -name '*.mlir' -size +100M`), the same,
   `-jit-load-only` only (running the compiler needs `eco-run`, 03). Record a row per run in
   NOTES.txt.
5. **07's snapshot cost.** With `ECO_JIT_UNIT_MAX_OPS=0` and `stress-test`'s heaviest program
   under the tiny nursery (`test/support/heap-tiny-nursery.json` when 06 has made it; otherwise
   `ECO_GC_NURSERY_SIZE` at its minimum), count snapshot rebuilds and their time (07's stats, or a
   temporary counter). If they exceed 1 % of wall: add 07's fallback in this step (two-level
   snapshot: a sorted base plus a small recent list probed first, base rebuilt when the recent list
   exceeds an eighth of it), in `runtime/src/allocator/StackMap.cpp`, after reading 07's design.

Check: NOTES.txt holds every number; the bars of Acceptance hold.

### Step 10: delete the IR path; docs; rows

Files: `EcoJIT.{h,cpp}`, `EcoBackend.{h,cpp}`, `EcoRunner.cpp`, `ecoc.cpp`, `design_docs/invariants.csv`,
`THEORY.md` (the JIT paragraph, if any names `invokePacked`; grep), this plan's front matter.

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

Check: `cmake --build $B --target check 2>&1 | tee s10-check.txt` (C++ only) green; the three
mode legs of Tests; then, on the user's go, `--target full` and the `ECO_HEAP_VALIDATE` gate.

## Tests

| file (new unless noted) | assertion | command | CMake target |
|---|---|---|---|
| `test/jit/EcoSplitUnitModuleTest.cpp` | for a fixture module, `buildUnitModule` of every unit leaves the source module's printed form unchanged; a unit module verifies; its declarations of program symbols are hidden; 8 threads extracting all units at once give the same printed modules as one thread | `$T/test --filter EcoSplitUnitModule` | `test` |
| `test/codegen/unit_plan_certain.mlir` | `-emit=unit-plan`: a callee in a block every path passes through joins the caller's unit; one in an `if` arm does not; one in a loop body entered from the entry block does; one after `llvm.unreachable` only does not | `$T/test --filter codegen` (lit-style RUN through `ecoc`) | `test` |
| `test/codegen/unit_plan_cap.mlir` | `ECO_JIT_UNIT_MAX_OPS=0` prints one function per unit; a cap smaller than a head keeps the head alone; `ECO_JIT_UNIT_MAX_OPS=x` fails naming the variable | same | `test` |
| `test/jit/JitObjectsTest.cpp` | `EcoJIT` links two objects and an absolute symbol; a hidden global declared in one and defined in the other links by `PC32`; a full slab gives the slab message; each object's stack map section is in `globalStackMap()` | `$T/test --filter JitObjects` | `test` |
| `test/jit/JitLazyTest.cpp` (`JitLazy/*`) | an MLIR fixture whose `main` calls `f` (another unit) with 8 `i64` and 10 `f64` arguments returns the exact weighted sum (the spike's); `f` is lowered only after the call (`units lowered` before and after); a second call does not enter `resolve`; `_Unwind_Backtrace` from a hook inside `resolve` reaches `__eco_body.main`; eager mode gives the same result with `resolve` never entered; `NoGcInResolve`: `nm` of `EcoJitResolver.cpp.o` and `EcoLazyEngine.cpp.o` lists no `eco_alloc*`, `__eco_safepoint_poll` or `Elm::Allocator` symbol | `$T/test --filter JitLazy` | `test` |
| `test/codegen/jit_lazy_gc_across_units.mlir` | with `ECO_JIT_UNIT_MAX_OPS=0` and `ECO_NURSERY_BULK_CLEAR=1`, a program allocating in a 3-deep chain of units, collecting in the innermost, returns the right value (stack maps of lazily linked units are found) | `$T/test --filter codegen` | `test` |
| `test/codegen/jit_lazy_fault.mlir` (negative) | `ECO_RUN_FAULT_LOWER=callee`: `ecoc -emit=jit` exits 125, stderr has exactly one line `eco-run: cannot lower or link callee: fault injected (ECO_RUN_FAULT_LOWER)` (ecoc keeps the default prefix), stdout has no `main() returned` | same | `test` |
| `test/codegen/jit_lazy_diag.mlir` (negative) | a unit whose function holds an `llvm.inline_asm` with an invalid instruction: exit 125, one line naming the function and the assembler's message; no `SIGABRT` | same | `test` |
| `test/jit/JitLazyTest.cpp` (`JitLazy/Hooks`, `JitLazy/Listeners`, `JitLazy/FrameRule`, `JitLazy/UnitLog`, `JitLazy/Totals`) | `threadStarted` and `threadEnding` run once per compile thread, `unitBegins`/`unitEnds` once per lowered unit; a listener sees the stub object (with every `__eco_slot.*`), the data unit and each unit once, and at the time of each call the unit's slots still hold lazy entries; a hook inside `resolve` reads the saved `rbp` chain: `[rbp+8]` is a return address inside `__eco_body.main`; with `ECO_RUN_UNIT_LOG=$tmp/x`, the four files parse, `plan_hash` equals across `-O0`, `-O2`, `--eager` and `--jit-threads=1`, every `call:` row's unit has `code.csv` rows, and with the variable unset no file is made; `lazyTotals()` counts match the events file | `$T/test --filter JitLazy` | `test` |
| `test/codegen/jit_lazy_abi_refused.mlir` (negative) | a function with a `vector<4xf32>` parameter: lazy load fails with `cannot be lowered lazily`; `ECO_RUNNER_FLAGS=--eager` runs it | same | `test` |
| `test/codegen/jit_flags_bad.mlir` (negative) | `ECO_RUNNER_FLAGS=--split=4` fails with `ECO_RUNNER_FLAGS: ` and the flag | same | `test` |
| `test/codegen/reach_jit_closed_world.mlir` (renamed) | `-emit=jit --exe-reachability` runs and prints the result | same | `test` |
| `test/jit/lazy_stub_call.mlir` | step 9.1's fixture; checked for its result only in the suite | same | `test` |

Suites that must stay green after every step from 8 on, each run once per leg:

```sh
$T/test --filter elm 2>&1 | tee leg-lazy-elm.txt
ECO_RUNNER_FLAGS=--eager $T/test --filter elm 2>&1 | tee leg-eager-elm.txt
ECO_JIT_UNIT_MAX_OPS=0 $T/test --filter elm 2>&1 | tee leg-unit0-elm.txt
$T/stress-test 2>&1 | tee leg-lazy-stress.txt
ECO_RUNNER_FLAGS=--eager $T/stress-test 2>&1 | tee leg-eager-stress.txt
ECO_JIT_UNIT_MAX_OPS=0 $T/stress-test 2>&1 | tee leg-unit0-stress.txt
$T/test --filter codegen 2>&1 | tee leg-codegen.txt
```

`test` and `stress-test` are built by name (`cmake --build $B --target test stress-test`); they are
not in ALL (memory: test binaries not in all). After step 10 the same legs run through `check`
(`ECO_RUNNER_FLAGS=--eager cmake --build $B --target check`), and `full` on the user's go.

## Acceptance criteria

1. Steps 0-10 done; every check passed; NOTES.txt holds every measurement.
2. The seven legs above have step 0's totals (no new failure) in lazy, eager and cap-0 modes.
3. AOT objects hash-identical to step 0 (M33j).
4. A call through a stub costs at most 1.0 ns more than a direct call (step 9.1).
5. The JIT E2E suite wall, lazy, is at most step 0's `T0` (the IR JIT lowers every function of each
   program serially; lazy lowers only the called ones). If it is above, stop, set `partial` with
   `remaining: "JIT E2E suite time"`, and report to the master.
6. Bench `ecoc -emit=jit -opt` (lazy) total wall at most step 0's IR figure, and the eager wall at
   most 1.5 x the AOT split lowering wall plus the run (start-up is the eager mode's cost; Bench's
   IR JIT took 36.8 s, index Q1).
7. Peak RSS recorded for every row of step 9.4; eager peak at most 1.3 x `eco-boot-native`'s
   lowering peak at the same level and threads.
8. CGEN_103, CGEN_106 and HEAP_102 rows present with the text below; `grep -c` of each row name in
   `design_docs/invariants.csv` is 1.
9. Rows carry the LLVM assertion mode where they cite a time (`llvm-config --assertion-mode`, ON
   today, M31 U4).

## Invariants and documentation

Rows read before this work: REP_* (representations unchanged: units are lowered by the same
pipeline), HEAP_020 (stack-map roots), HEAP_034 (inline allocation: `allowTls` false for JIT),
HEAP_035 (CAF slots rooted by `eco_caf_promote`: unchanged, the slots are in the data unit),
HEAP_082 (production nursery in tests: `EcoRunner::reset` unchanged), CGEN_072 (GC-free stamps:
the ledger), CGEN_073 (frame pointers: same worker), CGEN_074 (capacity hoisting: closed world,
as AOT), CGEN_081 (closed world: now for the JIT too), CGEN_083 (EcoSplit: refactored, unchanged
behaviour).

Rows to edit:

- CGEN_081: add "The JIT (`eco::jit::loadProgram`) is closed world too (plans/eco-run-jit-08-lazy-engine.md)".
- CGEN_083: replace "-O>0" with "any -O level" (stale since PR 43, index Part 1) and add "a lazy
  unit is built by `buildUnitModule`, which clones and never changes the source module".
- CGEN_102 (04's): "the pre-check runs once, over the up-front module's external declarations".
- HEAP_099 (02's): "in the JIT, the units of `__eco_init_globals` and `eco_main` are linked, and
  their stack map sections added, before `installStackMap` returns".

Rows to add (six `;`-separated fields):

```
CGEN_103;MLIR_Codegen;ObjectFlavour;enforced;JIT objects are produced by the AOT partition worker (runEcoBackend with EcoBackendJob::partition) and differ from AOT objects only in their flavour: inlineTls false (the TLS bump state and root-stack cursor are reached by calls because RuntimeDyld mis-links initial-exec TLS) and on Apple dwarfUnwindAlways, plus for lazy units the renaming and hidden declarations of CGEN_106. The target CPU is pinned (kEcoTargetCPU) in both. Changing either flavour field changes the objects and so the JIT cache key (plans/eco-run-jit-08-lazy-engine.md);EcoBackend.cpp|EcoBackend.h|EcoObjectLowering.h|EcoUnitLowering.cpp
CGEN_106;MLIR_Codegen;JitLazyUnits;enforced;The JIT runs the whole-program MLIR pipeline closed world once and then never changes the LLVM-dialect module. buildUnitPlan cuts it into units deterministically from that module alone: a head plus its certain-to-run callees (blocks on every entry-to-return path and loops containing or entered from them) not already placed and within ECO_JIT_UNIT_MAX_OPS ops (0 = one function per unit) with heads in the order __eco_init_globals then main (DFS over direct calls) then the rest by name. Every defined function is in exactly one unit. buildUnitModule clones a unit with EcoSplit's import copies and fact check and hidden declarations of program symbols. All global definitions are in one data unit linked before main. In each unit object every owned function n is renamed __eco_body.n after optimisation and every non-callee use refers to n which is the function's stub in the stub block (an indirect jump through a slot) so every function address is its stub. Bodies stay non-local (external with hidden visibility) while LLVM optimises so their C ABI is never changed and no code or data stores a body address __eco_body.n except its slot __eco_slot.n. The unit plan and unit ids do not depend on the optimisation level or --eager or the compile thread count or the cache. Every unit object declares only the symbols it references. AOT output is unchanged byte for byte (plans/eco-run-jit-08-lazy-engine.md);EcoUnitPlan.cpp|EcoSplit.cpp|EcoUnitLowering.cpp|EcoBackend.cpp|EcoStubBlock.cpp
HEAP_102;Runtime_Heap;JitLazyResolve;enforced;A stub whose slot still points at its lazy entry jumps (never calls) to __eco_jit_resolver so the caller's return address is at the stack pointer on entry and the resolver first builds a standard frame record (x86-64 push rbp then mov rsp to rbp, arm64 stp x29 x30) with CFI describing it until it is popped before the final jump. The resolver saves every argument register (x86-64 rdi rsi rdx rcx r8 r9 rax r10 xmm0-7, arm64 x0-x8 q0-q7) and calls eco_jit_resolve(index) on the mutator. The mutator only waits: lowering and linking run on compile threads (never on the mutator stack). eco_jit_resolve never allocates on the Elm heap and never reaches a safepoint so no collection starts while the mutator is parked (collections run only on the mutator: Allocator.cpp minorGC and shouldCollectAtSafepoint use tl_heap_ and background markers never wait for the mutator). Compile threads run only before main and while the mutator is parked and never call the allocator. Links are serialised (one object per lookup on every linker and mode) and a unit is published in this order: linked and relocated in the code slab with unwind data registered and the instruction cache made coherent then its stack map section added (Ownership::Borrow) by the engine itself (never from ORC listener timing) then the object listeners called once on the compile thread then each slot written with one release store then the mutator released after a core-serialising instruction. Published units are never freed until the engine is destroyed. A failure after the guest started (including an LLVM or MLIR error diagnostic) goes to the host's lateFailure or prints one line naming the function and exits 125, the engine installs no LLVM fatal-error handler (plans/eco-run-jit-08-lazy-engine.md);EcoJitResolver.cpp|EcoLazyEngine.cpp|EcoJIT.cpp|StackMap.cpp
```

`design_docs/` other than `invariants.csv`: none; 13 writes the user page.

## Risks and fallbacks

| risk | sign | fallback |
|---|---|---|
| Serial first-call lowering makes long programs slower than eager (about 0.9 ms per function at -O0, Current state 7, on the mutator's critical path) | step 9.2-9.3: lazy wall above eager for Bench or the suite | the mode exists (`--eager`); report the crossover to the master for 03's default; M33k forbids speculation in this series |
| RuntimeDyld's own PLT stub doubles every cross-unit call (spike 4) | step 9.1 above the bar | 09's JITLink relaxes `PLT32` in range; or lower cross-unit calls as `call *slot(%rip)` with hidden slot declarations (one indirect call), a later change measured first |
| 07's snapshot rebuild per published unit costs too much | step 9.5 above 1 % | the two-level snapshot of step 9.5 |
| Three pages per unit inflate RSS for programs that touch many small units | step 9.4 | raise the default cap (fewer, larger units); or pack read-only and read-write groups of several units into shared pages (`EcoSectionMemoryManager` sub-allocation; code must stay page-separate from writable data) |
| Concurrent clones from one `MLIRContext` race somewhere MLIR does not document | step 3's TSan leg | extract units under one mutex (extraction is a small part of a unit's lowering; measure) |
| A compile thread deadlocks on a lock the parked mutator holds | a hang in the legs | the lock list of Design 10 item 5 is the audit; a watchdog in `resolve` (`ECO_RUN_RESOLVE_TIMEOUT_S`, default off) prints the unit and aborts, to locate it |
| The ABI check misses a register the resolver must preserve | wrong results in `JitLazy` or the legs | eager mode is unaffected; add the register to both resolvers and the row |
| `eco_jit_resolve` races with engine teardown in `EcoRunner` | crash at the end of a test | `running()` is cleared only after `cleanupThread`; the mutator cannot call a stub after `runProgram` returned |

## Contract changes

1. **The stub "object" is a stub block of bytes** (contract 3.4 allows "bytes directly"). It is
   reported to listeners as one object, `<eco stub object>`, defining every `n`, `__eco_slot.n` and
   `__eco_lazy.n`; `n` and `__eco_slot.n` are ORC absolute symbols, `__eco_lazy.n` a tooling name.
   Reason: an assembled object costs about 0.9 s for 60,000 functions on RuntimeDyld (spike 7) and
   17.3 s for 16,000 under JITLink with assertions (09).
2. **`closedWorldPipelineOptions` and `runEcoToLLVMPipeline` are created by 08**, not 03, since 08
   lands first (M33b; 03 agrees). Same names and signatures as 03's text.
3. **M33f's order is done by the engine, not by ORC's listener timing.** Links are serialised, one
   object per lookup, on both linkers and in every mode (09's finding). After the lookup returns
   (relocated, unwind data registered, protections and instruction cache final), `linkObject` adds
   the stack map section and calls the listeners itself, then the engine stores the slots. Stack
   map after unwind registration instead of before: unobservable, nothing points into the unit.
4. **04's per-object pre-check becomes one up-front check** over the module's external
   declarations (`EcoJIT::expectExternalNames`): a lazily linked unit cannot report a missing
   symbol at start-up any other way.
5. **`EcoRunner::Options` is `{optLevel, jitThreads, eager}`** (plus 02's fields), replacing the
   index's `{optLevel, splitCodegen, parallelOpt}`; `ECO_RUNNER_FLAGS` accepts `-O0..-O3`,
   `--eager`, `--jit-threads=<n>`.
6. **Removed names:** `ECO_JIT_FUNCTION_SECTIONS` and `ECO_JIT_MAX_SYMBOLS_PER_OBJECT` (the unit
   cap replaces both; function sections stay as AOT has them), `eco::lowerMlirToObjects`,
   `LoweredObjects`, `materializeAll`, `EcoJIT::linkNow` (an earlier draft name; 09's `linkObject`
   is used). `eco-native-lower-check` stays, as a dump tool (step 5).
7. **T-08 of 01 cannot be evaluated by 08**: it reads `eco-run` rows, and `eco-run` comes with 03.
   08's own bars are Acceptance 4-7; T-08 moves to 03's first peak session.
8. **Late failures go through the host.** `LoadOptions::lateFailure` (03) is called on the compile
   thread; the default text is 03's, `<prefix>cannot lower or link <fn>: <err>`, exit 125.
9. **12's unit log** (`ECO_RUN_UNIT_LOG`) is 08's, in 12's format with two appended columns:
   `ops` in `functions.csv`, `cache` in `events.csv`, and a `unit` column after `size` in
   `code.csv` (rows `-1` per unit object, `-2` stub object, `-3` data unit).

Contract version unchanged.

## Open questions for the master

1. Default mode for `eco-run` if step 9 shows lazy slower than eager on Bench at -O2: keep lazy
   (M32 U8) or let 03 choose by program size? This plan keeps lazy as the default.
2. Should `ECO_RUN_FAULT_LOWER` be named `ECO_JIT_FAULT_LOWER`? It changes no object, so M23 says
   `ECO_RUN_*`.
3. The compile-thread cap of 8: acceptable, or should it follow 03's memory budget?
4. Hidden declarations make lazy units differ from AOT partitions in visibility (not in code). Is
   that within CGEN_103's "flavour", or should AOT adopt it too (it would change AOT objects,
   M33j)? This plan keeps AOT unchanged.

## Requirements on later plans

| plan | requirement |
|---|---|
| 03 | call `eco::jit::loadProgram` with `lateFailure`, `epochMonotonicNs = processEpoch()` and its fatal handlers (which may read `currentLoweringFunction()`); call `markMainStarted` in its last hook before `main` and `finishForExit()` on every exit path; print `eco-run: lazy: off (platform)` with `--verbose` when `lazyUnsupportedReason()` is not empty; options `--eager`, `--jit-threads`; evaluate T-08 and contract 3.7's eco-run peak RSS on the compiler (-O0, -O2; lazy and `--eager`) |
| 06 | legs lazy, `--eager`, `ECO_JIT_UNIT_MAX_OPS=0`, GC pressure; the negative control with `ECO_RUN_FAULT_LOWER` (exit 125, one line) |
| 09 | implement Design 11's interface (`linkObject`, `announceObject`, `defineAbsolute`, ...) on JITLink with the same serialised one-object links; measure thousands of small links and `PLT32` relaxation |
| 10 | add `jitInlineTls` to `ObjectLoweringOptions` and `--jit-inline-tls` to `eco-native-lower-check`; per unit through the object transform |
| 11 | key per unit: sorted member names, their content, the lowering options and `ECO_JIT_UNIT_MAX_OPS`; call `linkObject` and the listeners for a cached object too; fill the unit log's `cache` column; a cache entry failing mid-run is deleted and the unit relowered (M33g) |
| 12 | measurement only; reads the unit log of Design 18 |
| 13 | listeners through `EcoJITOptions::objectListeners` and threads through `CompileThreadHooks`; perf map entries for the stub object from its `JitObject`; crash reports step through the stub block's FDE and the resolver's frame record |
| 14 | register the slab, the stub block and the resolver's range with `JitCode`; the resolver frame is never in a GC walk (no collection during a resolve) but must be steppable |
