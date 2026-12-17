---
status: partial
updated: 2026-12-17
remaining: "GO with configuration B is provisional (Bench and Hello, LLVM assertions ON): re-measure step 0 with eco-jit-link-bench on the compiler MLIR (bootstrap) and on the LLVM rebuilt without assertions (M31 U4); step 3 (compiler-sized run, A2 under JITLink: bootstrap); step 4 (the user's static musl Docker build); step 6 (Mac); step 7 (delete the POSIX RuntimeDyld code, after full and bootstrap on the user's go and step 6); Gate B2 legs and full under JITLink on the user's go"
---

# `eco run` JIT 11: RuntimeDyld to JITLink, measured first

Part of the series indexed in `plans/eco-run-jit.md`. The round contract
`CONTRACT-LAZY.md` (master, 2026-12-15) is authoritative where the index differs. Rulings applied:
M1 (invariant CGEN_105 `JitLinkLayer`), M2 (04's stack map API), M3 (correctness never depends on
placement), M8, M12, M19 (one code slab), M20/M27 (08's walk and bound A2), M21/M28 (JITLink on
measurement; nothing dormant on NO-GO; the linker-neutral listener types land here), M22, M23
(`ECO_JIT_LINKER`), M29 (edits to earlier plans' code are steps of this plan), M31 U2 and U4
(Windows enabled and unverified; step 0 on the LLVM rebuilt without assertions, the mitigations
only if the plain configuration fails), M32 and M33a-k (the lazy engine), M34 (order **01, 02,
03, 04, 05, 06, 07, 08, 09, 10, 11, ...**; 05's contract changes accepted), M35d
(`ECO_JIT_UNIT_MAX_OPS=0` is one function per unit), M35k (05 owns the object and listener
interface; 11 implements it on JITLink), M35n (10's legs).

**Reconciliation round (2026-12-15).** Every name this plan once assumed of 05 (marked "A") is
now 05's final name (`plans/eco-run-jit-05-lazy-engine.md`, Designs 9 and 13): `linkObject`
returns `Expected<JitObject>`, its callers hold `linkMutex_`, it checks the slab first, links
under one `ResourceTracker` per object and removes it on failure, then adds the stack map section
and calls the listeners itself, after the lookup (Design 1). `EcoJITTypes.h`, `JitObject` and
`JitObjectListener::objectLinked` are 05's; this plan adds only `JITLinkerKind` to that file.
There is no stub object to link: the stub block is bytes 05 writes into the slab, its symbols are
absolute (`EcoJIT::defineAbsolute`), so the up-front links are the data unit, the start-up units
and the pinned units (Designs 7 and 1, step 0's rule item 1, mitigation B). The allocation-action
publication of the earlier text (stack map and events inside JITLink's finalisation) is replaced
by a record plugin that fills 05's per-object record (Design 4); only the unwind registration
stays an allocation action. 06 (speculative lowering) needs `linkObject` to take an object lowered
on another thread; it does (Design 8).

**Changes in the lazy rewrite.** The workload is no longer a few large partition objects linked
once before `main`. It is the lazy engine of 05: a stub block written as bytes (no link), a data
unit, the start-up and pinned units linked up front, then many small **unit** objects, each
linked into the running session on its own, from a compile thread, while the mutator is parked
in the resolver (M33d-f). Step 0 therefore measures per-unit link + load time, memory and stack
under both linkers on 05's real unit plan, and the GO rule is re-based on per-unit totals, the
tail of the per-unit time, the up-front links and slab memory. The JITLink layer implements 05's
per-object link call (`EcoJIT::linkObject`, 05 Design 9) with the same serialised one-object
links, the same capacity check and the same `ResourceTracker` per link. Julia's JITLink lessons are checked one by one
(Current state, "Julia"). The old partition-count matrix, the `eco-native-lower-check` flags and
the review disposition of the eager design are gone.

**Measured first.** Step 0 measures with a standalone tool that no shipped binary contains. Its
rule decides GO or NO-GO.

| outcome | steps that run | what is in the product afterwards |
|---|---|---|
| either | step 0 (measurement; 0.6: the object transform and the event tests on 05's RuntimeDyld engine), step 8 (record), step 9 (commit text) | `EcoJITOptions::objectTransform` (`eco::jit::ObjectTransform`) on 05's engine; the suite `JitObjectEvents` over 05's listener feed; the non-shipped `eco-jit-link-bench`; 05's factored `prepareLoweringModule` (step 0.1) |
| GO | also steps 1-7 | JITLink behind `EcoJIT` |
| NO-GO | nothing else | no JITLink code in `EcoJIT`, `EcoProgramLoader`, `eco-run`, `eco`, `ecoc`, `test` or `stress-test`; the series ships on RuntimeDyld (05's engine) and 12 is NO-GO |

## Goal

On either outcome: the step 0 record (numbers and verdict) in this plan; the object transform
`EcoJITOptions::objectTransform` (for 12); and tests that 05's linker-neutral object events
(`JitObjectListener::objectLinked`, 05 Design 11) reach listeners once per object (the stub block
through `announceObject`, the data unit, each unit) before any slot points into it, as 15's perf
map and crash-report code map need.

With GO, in addition:

- `EcoJIT` (05) links every object with **JITLink** (`llvm::orc::ObjectLinkingLayer`) on Linux
  (glibc and static musl) and, after a Mac run, on macOS arm64. Windows stays on RuntimeDyld.
- It implements 05's `EcoJIT` interface (05 Design 11) with the same meaning: `linkObject` links
  one object with one lookup under a `ResourceTracker` of its own, removed on failure; on success
  it returns the object's `JitObject` after the object is linked, relocated, its unwind data
  registered, its stack map section added and the listeners called; nothing is removed while the
  guest runs. `defineAbsolute`, `announceObject`, `lookupAll`, `registerSymbols` and 03's checks
  are linker-neutral and unchanged.
- Every byte JITLink allocates (code, data, stack maps, JITLink's own stubs and GOT entries) comes
  from 05's code slab (M19), through a `MemoryMapper` over `eco::jit::CodeSlab`.
- M33f's publish order is 05's (Design 9): inside the lookup JITLink allocates, fixes up, makes
  the final protections and the instruction cache coherent (the memory mapper) and registers the
  unwind data (an allocation action); after the lookup `linkObject` adds the stack map section
  (04's `addSection`, `Ownership::Borrow`) and calls the listeners; 05 then writes the slots.
- A failing link reaches M33g (one `eco-run: ` line, status 125), never an assertion of ours or
  a hang.
- `ECO_JIT_LINKER=rtdyld|jitlink` selects the linker (M23: part of 13's key). After the gates the
  default becomes `jitlink` on Linux, and on macOS after the Mac step; the POSIX RuntimeDyld code
  is then deleted.

Non-goals: TLS in JIT code (12); tiering (14) and speculative lowering (06); perf, jitdump,
debugger and crash-map plugins (15; this plan gives the hooks and the gate test); Windows on
JITLink; the GC walk's FDE cost (08).

## Depends on / provides

### Used from earlier sub-plans

The names below are the final texts of the plans named (2026-12-15). Step 0 confirms each
against the landed code (`grep -n`, into `s0-names.txt`) before writing code; a name that landed
differently is replaced here with the landed one, and nothing else of this plan changes.

| from | interface | use here |
|---|---|---|
| contract 3.4, 05 Design 7 | public name `n` (the stub of function `n`, in 05's stub block), `__eco_body.n`, `__eco_slot.n`, `eco_jit_resolve`, `eco_main`, `__eco_init_globals`. The stub block is bytes `StubBlock::create` writes into the slab; `n` and `__eco_slot.n` are absolute symbols defined with `EcoJIT::defineAbsolute`, and the block reaches listeners through `EcoJIT::announceObject` as the `JitObject` `<eco stub object>` | Design 7; the anchors of each link are a unit's `__eco_body.` names |
| contract 3.1, 3.3, M33h, M33i; 05 Design 2 | the up-front order: stub block (written, absolute symbols defined), data unit linked, then the units of `__eco_init_globals` and `eco_main` and the pinned units (05 Design 8) linked, in eager mode every unit; the static unit plan (`eco::buildUnitPlan`, `eco::UnitPlan`, `eco::kDefaultUnitMaxOps` = 4096 provisional, `ECO_JIT_UNIT_MAX_OPS`, 0 = one function per unit, M35d); `--eager`/`ECO_JIT_EAGER=1`; `--jit-threads`; `EcoRunner::Options::eager`, `ECO_RUNNER_FLAGS=--eager` (05 Design 16) | step 0's workload; step 2's legs |
| contract 3.5, M33d, M33e, M33f, M33g | linking and publishing on a compile thread (or the loading thread before `main`) while the mutator is parked; the publish order; status 125 on a failure after the guest started | Designs 1, 8, 9 |
| 05 Design 9 (M19) | `eco::jit::CodeSlab` (`runtime/src/jit/CodeSlab.{h,cpp}`: `create`, `mapper()` = a `SectionMemoryManager::MemoryMapper` over the slab, `range()`, `usedBytes()`, `sizeBytes()`, `freeBytes()`, `exhaustedMessage()`), `kDefaultCodeSlabBytes` (1536 MiB), `kMaxCodeSlabBytes` (2048 MiB), `ECO_RUN_CODE_SLAB_MB` | Design 3, the bench tool |
| 05 Design 11 | `EcoJITOptions { codeSlabBytes, stackMap, std::vector<JitObjectListener *> objectListeners }`; `EcoJIT::create(const EcoJITOptions &)`, `~EcoJIT()` (removes the stack map sections with 04's `removeSections`, frees the slab), `defineAbsolute`, `announceObject`, `lookupAll`, `registerSymbols`, `expectExternalNames`, `checkUnitSymbols`, `initialize`, `echoSessionErrors`, `codeSlab()`, `codeSlabRange()`, `stackMapSectionCount()` | Design 2; linker-neutral, kept on both branches |
| 05 Design 9 | `llvm::Expected<JitObject> EcoJIT::linkObject(std::unique_ptr<llvm::MemoryBuffer> object, llvm::ArrayRef<std::string> anchors)`: (1) the slab capacity check; (2) a new `ResourceTracker`, `addObject`, one lookup of `anchors` with `MatchAllSymbols`, the memory manager's per-object record checked, the tracker removed on any failure, the error text with 03's session errors; (3) 04's `addSection(bytes, size, Ownership::Borrow, loadBase, &error)` for the object's `.llvm_stackmaps`, from the record; (4) every `objectLinked` listener; (5) return the `JitObject`. **Callers hold the engine's `linkMutex_`** (one link at a time, one object per lookup, every mode). Steps 1-4 timed under `JIT link + load`, sub-phases `  JIT link (RuntimeDyld)` (step 2) and `  JIT publish` (steps 3-4) | the seam JITLink implements: only step 2 is linker-specific (Design 1) |
| 05 Design 9 | `LazyEngine::linkAndPublish(unit, lowered)`, under `linkMutex_`: `linkObject`, then 03's per-unit check, the ledger, the initialisers (from `JitObject::initArray`), the unit log, one release store per slot, the tail work, `Published` plus `notify_all` | Design 1 (M33f's last two steps stay 05's) |
| 05 Design 11 | `runtime/src/jit/EcoJITTypes.h` (LLVM-free): `eco::jit::JitSymbol{name, address, size, code}`, `JitObject{name, code, data, initArray, symbols}`, `JitObjectListener::objectLinked(const JitObject &)` (no removal event), `CompileThreadHooks` | Design 6; this plan adds `JITLinkerKind` to the file (step 1) |
| 05 Designs 2, 5, 12 | the loader's steps 1-4 inside `eco::jit::loadProgram` (parse, `runEcoToLLVMPipeline` with `closedWorldPipelineOptions()`, `compactCalls` and the translation registration, `buildUnitPlan` and `buildSplitFacts`); `LazyEngine::create(context, frozen module, UnitPlan, ObjectLoweringOptions, unique_ptr<EcoJIT>, LazyEngineOptions)`, `LazyEngine::buildUnitModule(uint32_t)`, `buildDataUnitModule()`; `eco::lowerUnitModule(mlir::ModuleOp, const UnitRequest &) -> Expected<LoweredUnit>`; `StubBlock::create` | the bench tool's `emit` and `link` (step 0.1; `prepareLoweringModule` factored out of `loadProgram` there, M29) |
| 05 | library `EcoProgramLoader` (`runtime/src/codegen/CMakeLists.txt`; `ecoc` links it, `EcoRunner` and 07's `EcoRunDriver` link it `PUBLIC`); `LoadOptions::engine` (`EcoJITOptions`); `EcoRunner::Options` | step 1 |
| 05 Design 10 | compile threads have explicit 8 MiB stacks (`UnitScheduler`, 05 step 8) | Design 8, rule item 5 |
| 05 | `test/codegen/jit_lazy_late_failure.mlir` (M35b: the late-failure fixture) | step 2 |
| 04 | `SectionId addSection(const uint8_t *, size_t, Ownership, uint64_t loadBase = 0, std::string *error = nullptr)`, `removeSections`, `numSections`, `verifySections`, items 1-5 of its host contract (HEAP_100): a section is added after the link and before any code of it is reachable; borrowed bytes stay mapped until removal; a link that gives its memory back has added no section; no `parse` after `addSection`; `addSection` never waits for the mutator (its grace step waits only for a reader inside `lookup()`'s three instructions, `plans/eco-run-jit-04-multi-section-stackmap.md` host contract item 5 and "Publishing, grace period") | Designs 1, 4, 8 (verified against 04's text of this round) |
| 03 | the empty process-symbols library, session-error capture (`appendSessionErrors`), `eco::registerRuntimeSymbols(EcoJIT &)`, `eco::jit::SymbolEntry`, `kArchiveSymbols`, `kLibcSymbols`, `kEngineSymbols` (`eco_jit_resolve`, 05's `JitEngineSymbols.cpp`) | unchanged on the JITLink branch; the bench tool defines the same table |
| 08 | `Elm::StackUnwind::JitCode`: the slab, the stub block's code and the resolver are registered in `LazyEngine::start()` and removed in `~LazyEngine()`, independent of the linker; `ECO_GC_WALK_CHECK=1`; the `Stack walk (HEAP_101):` block; bound A2 | Design 2 (no per-object registration); steps 2-4 |
| 06 | lowers units ahead on idle compile threads, never links ahead; a unit lowered ahead is linked by `linkObject` on its first call, possibly on another compile thread than the one that lowered it; links stay serialised and happen only before `main` or while the mutator is parked; `--speculate=off\|plan\|refs` | Design 8; step 2's legs |
| 01 | measure-once rules; `llvm-config --assertion-mode` and `nproc` in every row; the long probe's count of units lowered | step 0 |
| 10 | `run-jit-run-e2e-quick`, `run-jit-run-e2e` and its legs (M35n: lazy, `--eager`, `ECO_JIT_UNIT_MAX_OPS=0` with `ECO_GC_WALK_CHECK=1`, `--speculate=off`, `--speculate=plan`, `ECO_JIT_EAGER=1 build/test/test`, the late-failure fixture lazy and eager), `ECO_RUN_EXTRA_FLAGS` | step 2 |
| 07 | `eco-run` (`build/runtime/src/codegen/eco-run`, `runtime/src/jit/EcoRun.cmake`, driver `runtime/src/jit/EcoRunDriver.cpp` in `EcoRunDriver`), `--verbose`, `--report-lowering`, `test/eco-run/run-eco-run-tests.sh` (`run-eco-run-tests`), the static musl Docker smoke | steps 1-5 |
| 15 | the `--verbose` line `eco-run: JIT code slab: <used> of <size> bytes, <k> stack map sections` (15 step 6, in `EcoRunDriver.cpp`); 15 lands after this plan | Design 10 (this plan's linker line is printed on its own) |

### Provided to later sub-plans

| name | kind | file | lands | for |
|---|---|---|---|---|
| `EcoJITOptions::objectTransform` (`eco::jit::ObjectTransform`), member `objectTransform_` | field, every linker | 05's `runtime/src/jit/EcoJIT.h` | step 0.6 | 12 |
| `eco::jit::prepareLoweringModule` (new; 05's loader steps 1-4 factored out of `loadProgram`, which calls it) | function | 05's `runtime/src/jit/EcoProgramLoader.{h,cpp}` | step 0.1 | the bench tool; 13, 14 may reuse it |
| `enum class eco::jit::JITLinkerKind { RuntimeDyld, JITLink }` | type | 05's `EcoJITTypes.h` | step 1 | 12, 13, 15 |
| `EcoJITOptions::linker`, `EcoJITOptions::linkPlugins` (`eco::jit::LinkPluginFactory`) | fields | `EcoJIT.h` | step 1 | 12, 13, 15 |
| `EcoJIT::linker()`, `EcoJIT::objectLinkingLayer()` (null on RuntimeDyld), `EcoJIT::lljit()` | methods | `EcoJIT.h` | step 1 | 12, 15 |
| `selectJITLinker`, `parseJITLinker`, `defaultJITLinker` | functions | `runtime/src/jit/EcoJITLink.{h,cpp}` | step 1 | 12, 13, 15 |
| `ECO_JIT_LINKER` = `rtdyld` or `jitlink` | environment (M23, 13's key) | read by `selectJITLinker` | step 1 | tests, gates |
| `EcoRunner::Options::linker` | field | `runtime/src/codegen/EcoRunner.hpp` | step 1 | tests |
| `eco-jit-link-bench` | CMake tool, `EXCLUDE_FROM_ALL`, not shipped | new `runtime/src/jit/eco_jit_link_bench.cpp` | step 0.1 | re-measuring with another LLVM |

No CLI flag is added to `eco-run`. 15 lists `ECO_JIT_LINKER` in `eco-run --help` (GO). The
listener types and `EcoJITOptions::objectListeners` are 05's (M35k), not provided here.

## Current state (verified 2026-12-15)

Line numbers of `runtime/` are of today's tree (before 02-05 and 07-10). LLVM sources are
llvm-project@8d4fc8f1d17e64e1826346a0230a87b50ec371e4 (`/opt/llvm-mlir/include/llvm/Support/
VCSRevision.h`), copied for this round into `/tmp/claude-1000/s/431616078055/scratchpad/
jit-series/lazy/09/src/` (fetched) and `.../jit-series/09/src/` (earlier round).

### The JIT object layer today

- `runtime/src/jit/EcoJIT.cpp:392-411`: the layer creator builds an `RTDyldObjectLinkingLayer`
  with one `EcoSectionMemoryManager` per object and registers the stack map listener; the
  `JITLinkMemoryManager` LLJIT offers goes unused (comment `:392-395`).
- `EcoJIT.cpp:423-427`: `LLJITBuilder` sets no `ExecutionSession`, EPC or compile threads, so
  LLJIT makes an `InPlaceTaskDispatcher` (`LLJIT.cpp:705-707`, `:754-768`).
- POSIX unwind registration: `EcoSectionMemoryManager::registerEHFrames` (`EcoJIT.cpp:148-178`)
  calls `__register_frame` per FDE; `deregisterEHFrames` (`:180-202`) per FDE again;
  declarations `:36-41`. macOS: the FDE pc_begin shift is undone (`:56-134`),
  `EmitDwarfUnwind = Always` (`:371-378`). Windows: nothing registered (`:45-54`).

### ORC dispatch and listener order (why links are serialised, Design 8)

- `InPlaceTaskDispatcher::dispatch(T)` is `T->run()` (`TaskDispatch.cpp:27`): every task runs on
  the dispatching thread, nested in its stack.
- `ExecutionSession::dispatchOutstandingMUs` pops materialisation units from one session-wide
  list (`Core.cpp:2050-2072`), so a thread inside a lookup may link a unit another thread asked
  for. A query's completion is itself a dispatched task (`Core.cpp:227-246`), so it runs inline.
- `RTDyldObjectLinkingLayer::onObjEmit` calls `R.notifyEmitted` (`RTDyldObjectLinkingLayer.cpp:381`)
  **before** the `JITEventListener`s (`:391-397`). Today's stack map listener is such a listener
  (`EcoJIT.cpp:403`): if two compile threads looked up at once and one linked the other's unit,
  the other could return from its lookup, and write slots, before the stack map section was
  added. 05 therefore serialises links and adds the section itself after the lookup, from its
  memory manager's record (05 Design 9); this plan does the same on JITLink (Designs 1, 4).
- In `LinkGraphLinkingLayer`, allocation actions run inside the memory manager's finalisation,
  before `notifyEmitted` (`LinkGraphLinkingLayer.cpp:283-289`, `:315-331`), so under JITLink the
  unwind registration and the record plugin's `finalised` action precede the lookup's return.

### LLVM libunwind, as eco links it

- `cmake/LLVMLibunwind.cmake:100-114`: static `libunwind.a` under `ECO_STATIC`, else the shared
  `libunwind.so` (`/opt/llvm-mlir/lib/x86_64-unknown-linux-gnu/`); macOS the system one (`:27`),
  Windows none (`:40`). The Alpine image also installs `llvm-libunwind-static`
  (`docker/llvm-alpine.Dockerfile:60`).
- `__register_frame(p)` decodes one FDE (`libunwind.cpp:358-374`; a CIE is rejected, "FDE is
  really a CIE"); `__unw_add_dynamic_eh_frame_section(start)` walks a section (`:382-402`);
  removal by group scans the cache (`UnwindCursor.hpp:229-241`); lookup of a dynamic FDE is a
  linear scan (`UnwindCursor.hpp:181-194`; 08 takes the GC walk off it);
  `__unw_add_find_dynamic_unwind_sections` exists only on Apple (`libunwind.cpp:474`).
- LLVM's stock registrar `llvm_orc_registerEHFrameSectionAllocAction` calls `__register_frame`
  once with the section start, which registers nothing with LLVM libunwind (earlier-round
  spike 1).

### JITLink and ORC in this LLVM

- `/opt/llvm-mlir/bin/llvm-config --assertion-mode` prints `ON` (2026-12-15); both Linux
  Dockerfiles set `-DLLVM_ENABLE_ASSERTIONS=ON` (`docker/llvm-debian.Dockerfile:58`,
  `docker/llvm-alpine.Dockerfile:86`) until 01's pre-step (M31 U4).
- Assertion-only scans that are quadratic per graph: `addDefinedSymbol`'s duplicate-name check over
  all defined symbols for each non-local one (`JITLink.h:1353-1357`); `removeExternalSymbol`'s
  "base still in use" check over all external symbols (`JITLink.h:1607-1609`). Spike 3 shows both.
- `MapperJITLinkMemoryManager` (`MapperJITLinkMemoryManager.cpp`): per graph one contiguous,
  page-based layout (`:61-70`); takes its mutex (`:124`) and releases it before calling back on
  both paths (`:78`, `:113`); a freed or leftover range is reused (`:116-122`, `:146-185`);
  `abandon` calls the mapper's `deinitialize` with the base (`:45-47`); it never calls
  `release`.
- `JITLinkerBase` abandons the allocation on every failure after allocation
  (`JITLinkGeneric.cpp:78-147`, `abandonAllocAndBailOut`).
- `shared::runFinalizeActions` / `runDeallocActions` (`Orc/Shared/AllocationActions.h:67`, `:72`):
  on a failing finalize action the earlier pairs' deallocations run in reverse.
- `EHFrameRegistrationPlugin(ExecutorAddr, ExecutorAddr)` is public
  (`EHFrameRegistrationPlugin.h:32`). ELF x86-64 appends a null terminator to `.eh_frame`
  (`EHFrameSupport.cpp:622-637`).
- `setUpInactivePlatform` installs `InactivePlatformSupport` and nothing else
  (`LLJIT.cpp:1290-1295`); the generic platform adds the stock EH plugin
  (`LLJIT.cpp:1273-1280`).
- ELF x86-64 relocations (`ELF_x86_64.cpp`): `R_X86_64_PC32` -> `Delta32`, no stub, ±2 GiB
  (`:162`); `PLT32` gets a stub (`:214`); `TLSGD` supported (`:198`); others fail with
  "Unsupported x86-64 relocation type" (`:222`).
- `UnwindInfoRegistrationPlugin::Create(ExecutionSession &, ...)` returns
  `Expected<std::shared_ptr<...>>` (`UnwindInfoRegistrationPlugin.h:33-34`).
- **Debug objects.** `ELFDebugObjectPlugin` (`Orc/Debugging/ELFDebugObjectPlugin.h:39`) copies
  each object into an allocation from the **layer's** memory manager
  (`ELFDebugObjectPlugin.cpp:245-247`, `Ctx.getMemoryManager()`), so into the slab, and its
  PostFixup pass blocks on a `std::future` until that copy is finalised
  (`ELFDebugObjectPlugin.cpp:346-356` -> `:78-82`). With a mapper that finalises synchronously
  the future is ready before the wait; with a batching one it deadlocks (Julia, below).

### What eco's objects contain

- `createEcoTargetMachine` (`runtime/src/codegen/EcoBackend.cpp:947`): `FunctionSections`,
  `DataSections` (`:973-974`), PIC, small code model (`:980`). `externalizeAllLocals`
  (`EcoBackend.cpp:835-856`) gives every local external linkage and hidden visibility, so
  references to another object's hidden data are `R_X86_64_PC32` (M19).
- EcoSplit declares in a partition only what its owned definitions and import copies name
  (`EcoSplit.cpp:562-578`). Unit modules built the same way (contract 3.6) carry no unused
  declarations; spike 3 shows why that matters under assertions.

### Julia's JITLink lessons, and what applies here

Read from `/work/julia` (`src/jitlayers.{h,cpp}`, `src/cgmemmgr.cpp`,
`src/julia-task-dispatcher.h`, `git show -s` of the commits named).

| commit | what happened in Julia | applies? | covered by |
|---|---|---|---|
| `aa10603c18`, `00351da179` (#58229) | `InPlaceTaskDispatcher` runs tasks recursively; a lookup of many symbols overflowed the stack; workaround: lookups of at most 1,000 symbols; then an own dispatcher | yes | verified `TaskDispatch.cpp:27`; spike 3: one lookup of 384 objects uses 1,877 KiB of stack under JITLink (847 KiB under RuntimeDyld), one object per lookup 18-19 KiB. Design 8: one object per lookup, never a batch, also in `--eager`; step 0 records the high-water mark; rule item 5 |
| `9896158652`, `b714b7b5b3` | own dispatcher deadlocked with `std::future` callers; inline tasks ran GC-unsafe and stalled other threads' GC | no (no own dispatcher; only compile threads link, and they are not Elm threads, M33d-e) | Design 8 |
| `6fa0e756d1`, `ddf1b02c88`, `88ee64f1db` | a packing JITLink memory manager hung at start on aarch64-darwin and was reverted; cause: `ic ivau` on a `PROT_NONE` alias while holding the allocator lock | yes, macOS | Design 3: no dual mapping, cache invalidation on the final readable address, no mapper lock held while protecting, invalidating or running actions; step 6 item 6 |
| `cf40898d56`, `12860f4e24` | with a small code model JITLink fails a relocation when an allocation lands too far; fix: one reserved block smaller than the relocation reach | yes | M19's slab (Design 3); spike 2 `far` shows the failure outside it |
| `4c1c821f77`, `987e0f531b` | an abandoned allocation hit an unchecked-`Error` assertion, or never released its reservation and wedged the JIT | checked | `MapperJITLinkMemoryManager` unlocks before calling back and abandons through `deinitialize` (above); spike 3 `failunit`: the error is returned, `deinitialize` runs once, later units still link. Design 9 |
| `987e0f531b`, `8568afad4b` | `ELFDebugObjectPlugin` blocks the link thread until its own allocation finalises; deadlock with batched finalisation | yes, potentially | Design 3 finalises each allocation synchronously; debugger registration is gated (15's `ECO_RUN_DEBUGGER`) and tested with a timeout (`JitLink/debugPluginNoHang`); requirement on 15: not `ELFDebugObjectPlugin` (it also puts copies in the slab, against M24) |
| `4acab830b6` | `GDBJITDebugInfoRegistrationPlugin::Create` did a blocking lookup and deadlocked on macOS | yes (15) | `linkPlugins` factories run once at engine creation, before any link (Design 2); requirement on 15 |
| `273b0d0534` | two `EHFrameRegistrationPlugin`s registered every FDE twice | yes | `setUpInactivePlatform` adds none (`LLJIT.cpp:1290-1295`); test `JitLink/oneEhRegistrationPerObject` |
| `ec97bd9cff` | JITLink everywhere after the memory manager landed | context | Julia also moved because RuntimeDyld is being removed upstream |

### Spikes

All against `/opt/llvm-mlir` with **assertions ON** (the rebuild of M31 U4 has not happened).

**Spikes 1 and 2** (earlier round, `.../jit-series/09/spike{,2}/`): eco's own eh-frame actions
calling `__unw_add_dynamic_eh_frame_section` make JIT frames walkable (the stock plugin does not);
a `MemoryMapper` carving every graph's reservation out of one 1.5 GiB slab links real
SplitModule partitions with cross-object `PC32` to hidden data, fails when graphs are 3 GiB
apart (`out of range of Delta32`), and a failing `notifyEmitted` undoes the graph's stack map
registration through its deallocation action.

**Spike 3** (this round; code `/tmp/claude-1000/s/431616078055/scratchpad/jit-series/lazy/09/
spike3/spike3.cpp`, outputs `matrix.txt`, `stubs.txt`, `extra.txt` beside it). Input:
`.../jit-series/09/httpecho.sp.ll` (an eco program after RS4GC, 382 functions, 762 globals).
The spike rebuilds the contract's model: every local externalised hidden; a data unit defining
every global; a stub object (module asm) with, per function `n`, `n: jmp
*__eco_slot.n(%rip)`, a hidden slot and a local lazy entry; units of K functions renamed
`__eco_body.n`, declaring only what they use. Code generation in process with eco's object
options. Then, on a thread with a painted 8 MiB stack: stub object, data unit, then each unit
with its own `addObjectFile` + one lookup, all inside one 1.5 GiB slab (JITLink:
`MapperJITLinkMemoryManager` over a slab mapper, eco's eh-frame and stack map actions;
RuntimeDyld: `SectionMemoryManager` with `ReserveAlloc` over a slab mapper, per-FDE
registration as `EcoJIT.cpp` does). Units are cut in module order, not by the certain-to-run
rule; no code is executed. 24-core host, 4 KiB pages.

| K (functions per unit) | level | units | RuntimeDyld per unit mean / p90 (ms) | JITLink mean / p90 (ms) | sum JITLink / RuntimeDyld | slab KiB per object R / J |
|---|---|---|---|---|---|---|
| 1 | -O0 | 382 | 0.042 / 0.070 | 0.035 / 0.049 | 0.83 | 17.2 / 9.5 |
| 8 | -O0 | 48 | 0.178 / 0.409 | 0.124 / 0.203 | 0.69 | 32.4 / 25.4 |
| 32 | -O0 | 12 | 0.672 / 1.309 | 0.457 / 0.660 | 0.68 | 82.0 / 74.9 |
| 128 | -O0 | 3 | 3.378 / 5.336 | 2.706 / 3.592 | 0.80 | 213.6 / 205.6 |
| 1 | -O2 | 382 | 0.039 / 0.065 | 0.034 / 0.045 | 0.85 | 15.9 / 8.2 |
| 8 | -O2 | 48 | 0.167 / 0.371 | 0.116 / 0.177 | 0.70 | 21.5 / 14.1 |
| 32 | -O2 | 12 | 0.626 / 1.164 | 0.428 / 0.583 | 0.68 | 43.1 / 37.1 |
| 128 | -O2 | 3 | 3.073 / 4.578 | 2.565 / 3.350 | 0.84 | 104.8 / 96.0 |

Also measured:

- **Up-front objects.** Stub object (382 stubs): RuntimeDyld 2.2 ms, JITLink 7.5 ms. Data unit:
  12.5 ms and 20.0 ms. Synthetic stub objects alone, N functions: N = 1,000: 5.5 ms against
  48.9 ms; 4,000: 23 ms against 786 ms; 16,000: 107 ms against 17,278 ms (12,599 ms with local
  slots). `perf`: 85 % in `addDefinedSymbol`'s duplicate-name assertion. Quadratic under
  assertions; a compiler-sized stub object (about 70,000 functions, M20) would take minutes.
  (05 has since dropped the stub object: its stub block is bytes with absolute symbols and is
  never linked, so this cost is gone. The same assertion applies to the data unit, one defined
  symbol per global; rule item 1 and mitigation B are about the data unit now.)
- **Unused declarations.** With units keeping every declaration of the program (1,135 undefined
  symbols each), JITLink took 3.34 ms per 8-function unit against RuntimeDyld's 0.30 ms;
  `perf`: `removeExternalSymbol`'s assertion. With only used declarations, 0.116 ms (table).
- **Stack.** High-water mark of the linking thread: 15 KiB (RuntimeDyld), 18-19 KiB (JITLink)
  per link; the K = 1 runs of both linkers also pass on a 128 KiB stack. One lookup of all 384 objects at
  K = 1: 847 KiB and 1,877 KiB (Julia's recursion: about 4.9 KiB per object under JITLink).
- **Isolation.** Every lookup materialised exactly one graph (no recursive materialisation):
  units reach other functions only through stubs and data only in the data unit, both linked
  before them.
- **Failure.** A unit referring to a symbol nobody defines: both linkers return the error (session
  error `Symbols not found: [ eco_spike_missing_symbol ]`, lookup error `Failed to materialize
  symbols: ...`); no assertion, no hang; under JITLink the abandoned allocation reached the
  mapper's `deinitialize` once and every later unit linked.
- Code generation of the same units took 0.39 s (-O0) and 1.41 s (-O2) for 50 objects at K = 8,
  about 8 ms and 28 ms per unit: link time is under 2 % of a unit's lowering.

What the spike does not settle: the numbers without assertions (step 0), 05's real units and
cap, the compiler's size, concurrent compile threads, macOS.

## Design

### 1. The linker's job in the lazy engine

05's engine writes the stub block itself (no link) and links three kinds of object, each with
one call of `EcoJIT::linkObject(object, anchors)` (05 Design 9) under the engine's `linkMutex_`,
which the caller holds: the data unit before any other object (05 Design 2 step 7), the units of
`__eco_init_globals` and `eco_main` and the pinned units before `main`, and every other unit on
the first call to one of its members (contract 3.2), or before `main` under `--eager`. Each call
adds one object and looks up its anchors (the data unit: 05's choice, a global it defines; a
unit: the `__eco_body.` names of its members). Nothing is ever removed while the guest runs;
`~EcoJIT` removes the stack map sections and frees everything at engine teardown (tests,
`EcoRunner`, `ecoc`).

`linkObject`'s five steps (05 Design 9) on JITLink. Only step 2 is linker-specific; steps 1 and
3-5 are 05's code, shared by both branches.

| `linkObject` step | under JITLink | where |
|---|---|---|
| 1. slab capacity check | 05's check, unchanged (a fast refusal; under JITLink an exhausted slab also fails cleanly in the mapper's `reserve`, no `report_fatal_error`) | 05; Design 3 |
| 2. one `ResourceTracker`, `addObjectFile(tracker, object)`, one lookup of the anchors (`MatchAllSymbols`) | inside the lookup: `MapperJITLinkMemoryManager` reserves from the slab; fixups applied; the mapper makes the final protections and the instruction cache coherent, then runs the unwind-registration action (Design 5); `LinkRecordPlugin` fills the per-object record (Design 4). On any failure: `tracker->remove()`, the error with 03's session errors | Designs 3-5, 9 |
| 3. 04's `addSection(..., Ownership::Borrow, 0, &error)` for `.llvm_stackmaps`, from the record | 05's code | 04, 05 |
| 4. `objectLinked` on every listener, with the `JitObject` built from the record | 05's code | 05 Design 11 |
| 5. return the `JitObject` | 05's code | 05 |

Then `linkAndPublish` (05) runs the per-unit checks, the initialisers, the unit log, one release
store per slot and the mutator's release (M33f's last steps).

M33f's order as 05 states it: linked and relocated, unwind data registered and the instruction
cache coherent (all in step 2), stack map section added (3), tooling events (4), slots (05), the
mutator released (05). On JITLink the cache is made coherent before the unwind registration;
nothing can reach the object before the slots, so neither order is observable (04's contract
change 4, this plan's contract change 1). Any failure in steps 1-3 leaves no section and no event:
the tracker's removal runs the unwind pair's deallocation and gives the memory back, which 04's
item 3 allows because no section was added (Design 9).

### 2. Engine construction (step 1, GO only)

`EcoJIT::create(const EcoJITOptions &options)` selects the linker first
(`selectJITLinker(options.linker)`, Design 10) and returns its error. The slab does not depend on
the linker, and `JitCode` is not the engine's business (08 registers in `LazyEngine::start()`). For
`RuntimeDyld`, 05's engine as it is; `create` fails if `linkPlugins` is not empty. For `JITLink`:

```cpp
// EcoJIT::create, JITLink branch (slab_ exists, as 05 makes it)
llvm::orc::LLJITBuilder builder;
builder
    .setMemoryManagerCreator(
        [slab = engine->slab_.get()](llvm::orc::ExecutionSession &)
            -> llvm::Expected<std::unique_ptr<llvm::jitlink::JITLinkMemoryManager>> {
            return eco::jit::makeSlabJITLinkMemoryManager(*slab);
        })
    .setObjectLinkingLayerCreator(
        [e = engine.get()](llvm::orc::ExecutionSession &es,
                           llvm::jitlink::JITLinkMemoryManager &mm)
            -> llvm::Expected<std::unique_ptr<llvm::orc::ObjectLayer>> {
            auto layer = std::make_unique<llvm::orc::ObjectLinkingLayer>(es, mm);
            if (auto err = eco::jit::addEcoLinkPlugins(es, *layer, e->linkRecord_))
                return std::move(err);
            e->objectLayer_ = layer.get();
            return std::unique_ptr<llvm::orc::ObjectLayer>(std::move(layer));
        })
    .setPlatformSetUp(llvm::orc::setUpInactivePlatform)
    .setProcessSymbolsJITDylibSetup(/* 03's empty library, the same lambda as 05's branch */);
auto jit = builder.create();            // then 03's session-error reporter, as 05 installs it
if (!jit)
    return jit.takeError();
engine->jit_ = std::move(*jit);
engine->linker_ = eco::jit::JITLinkerKind::JITLink;
for (const eco::jit::LinkPluginFactory &f : options.linkPlugins) {   // before any link
    auto plugin = f(*engine->jit_, *engine->objectLayer_);
    if (!plugin)
        return plugin.takeError();
    engine->objectLayer_->addPlugin(std::move(*plugin));
}
```

- No `ExecutionSession`, EPC or thread count is set: the dispatcher is `InPlaceTaskDispatcher`
  (`LLJIT.cpp:754-768`). Every link runs on the thread inside `linkObject` (Design 8).
- `setUpInactivePlatform`: no stock EH plugin (it would register nothing with LLVM libunwind and
  register twice with ours, Julia `273b0d0534`), no initializers (05 runs a unit's initialisers
  from `JitObject::initArray` in `linkAndPublish`; 02's `runProgram` calls `__eco_init_globals`).
- `addEcoLinkPlugins` adds, in this order: `LinkRecordPlugin` (Design 4), the unwind plugin
  (Design 5). `linkPlugins` come after them. The only finalize allocation action of eco's is the
  unwind pair.
- `linkPlugins` factories run here, once, before the first link. A factory may do lookups
  (15's GDB plugin does, Julia `4acab830b6`); a plugin's passes must not.
- `defineAbsolute`, `lookupAll`, `registerSymbols`, `expectExternalNames`, `checkUnitSymbols`,
  `initialize`, `echoSessionErrors` and `announceObject` are ORC session or engine code and do
  not depend on the object layer: unchanged.

**`linkObject` on JITLink.** 05's body with step 2 replaced; 05's caller holds `linkMutex_`, so
`linkObject` takes no lock of its own:

```cpp
llvm::Expected<JitObject>
EcoJIT::linkObject(std::unique_ptr<llvm::MemoryBuffer> object,
                   llvm::ArrayRef<std::string> anchors) {
    if (objectTransform_) {                                  // step 0.6, both linkers
        auto t = objectTransform_(std::move(object));
        if (!t) return t.takeError();
        object = std::move(*t);
    }
    // 05's step 1: the capacity check, unchanged.
    // Step 2, JITLink branch:
    linkRecord_.begin(object->getBufferIdentifier());        // Design 4; one link at a time
    auto &jd = jit_->getMainJITDylib();
    llvm::orc::ResourceTrackerSP tracker = jd.createResourceTracker();
    auto fail = [&](llvm::Error err) -> llvm::Error {
        std::string text = llvm::toString(std::move(err));
        appendSessionErrors(text);                           // 03's capture, as 05 does
        if (auto rerr = tracker->remove())                   // 05 R08L-7: relinkable
            text += "; " + llvm::toString(std::move(rerr));
        linkRecord_.clear();
        return llvm::createStringError(llvm::inconvertibleErrorCode(), text);
    };
    if (auto err = jit_->addObjectFile(tracker, std::move(object)))
        return fail(std::move(err));
    auto &es = jit_->getExecutionSession();
    llvm::orc::SymbolLookupSet set;
    for (const std::string &a : anchors)
        set.add(es.intern(a));
    auto r = es.lookup(llvm::orc::makeJITDylibSearchOrder(
                           &jd, llvm::orc::JITDylibLookupFlags::MatchAllSymbols),
                       std::move(set));
    if (!r)
        return fail(r.takeError());
    if (llvm::Error err = linkRecord_.checkComplete())       // one graph, finalised
        return fail(std::move(err));
    // 05's steps 3-5 from here, unchanged, reading linkRecord_ where the RuntimeDyld branch reads
    // EcoSectionMemoryManager's record; a failing addSection also goes through fail().
}
```

The record's shape is 05's (each allocated section's name, address and size; the defined
symbols; whether unwind registration and finalisation ran). If 05's record is a member of
`EcoSectionMemoryManager`, step 1 moves its type into `EcoJIT.cpp` so that both branches fill the
same type (M29); the RuntimeDyld branch is otherwise not edited.

Private members added to `EcoJIT` (declared after `slab_`, before `jit_`, so they outlive it):
step 0.6: `ObjectTransform objectTransform_`; step 1: `JITLinkerKind linker_`,
`llvm::orc::ObjectLinkingLayer *objectLayer_ = nullptr`, `LinkRecord linkRecord_` (Design 4).
`~EcoJIT` is 05's, in this order on both linkers: 04's `removeSections` of every section this
engine added (the bytes are borrowed from slab memory, 04 item 2), then `jit_.reset()` (under
JITLink this runs the unwind pairs' deallocation and releases every reservation through
`SlabJITLinkMapper::release`), then the slab. `stackMapSectionCount()` is 05's.

### 3. The memory manager on the code slab (M19)

New in `runtime/src/jit/EcoJITLink.{h,cpp}` (namespace `eco::jit`), written in step 0.1 and
compiled then only into `eco-jit-link-bench`; step 1 (GO) adds the file to `EcoProgramLoader`, so
the measured code is the shipped code.

```cpp
// A MemoryMapper that takes every reservation from the engine's code slab
// (plans/eco-run-jit-11-jitlink.md, Design 3; M19). In process: working memory is target memory.
class SlabJITLinkMapper final : public llvm::orc::MemoryMapper {
public:
    explicit SlabJITLinkMapper(CodeSlab &slab);
    ~SlabJITLinkMapper() override;          // releases every reservation still held
    unsigned getPageSize() override;        // llvm::sys::Process::getPageSizeEstimate()
    void reserve(size_t bytes, OnReservedFunction done) override;
    char *prepare(llvm::jitlink::LinkGraph &, llvm::orc::ExecutorAddr addr, size_t) override;
    void initialize(AllocInfo &info, OnInitializedFunction done) override;
    void deinitialize(llvm::ArrayRef<llvm::orc::ExecutorAddr> allocations,
                      OnDeinitializedFunction done) override;
    void release(llvm::ArrayRef<llvm::orc::ExecutorAddr> reservations,
                 OnReleasedFunction done) override;
    size_t reservationCount() const;        // tests
    size_t abandonedCount() const;          // deinitialize of a base never initialised; tests
private:
    CodeSlab &slab_;
    mutable std::mutex mu_;                 // guards the two maps only
    std::map<uint64_t, llvm::sys::MemoryBlock> reservations_;
    std::map<uint64_t, std::vector<llvm::orc::shared::WrapperFunctionCall>> initialized_;
    size_t count_ = 0, abandoned_ = 0;
};

// MapperJITLinkMemoryManager(page size, SlabJITLinkMapper(slab)).
llvm::Expected<std::unique_ptr<llvm::jitlink::JITLinkMemoryManager>>
makeSlabJITLinkMemoryManager(CodeSlab &slab);
```

| member | does |
|---|---|
| `reserve(n)` | `slab_.mapper().allocateMappedMemory(Code, n, nullptr, MF_READ \| MF_WRITE, ec)`; on `ec`: `done(make_error<StringError>(slab_.exhaustedMessage(), ec))` (names `ECO_RUN_CODE_SLAB_MB`); else record under `mu_`, `done(range)` |
| `prepare` | `return addr.toPtr<char *>()` |
| `initialize(info)` | without `mu_`: per segment, zero the zero-fill tail; `slab_.mapper().protectMappedMemory(segment, final protection)`; for an executable segment `llvm::sys::Memory::InvalidateInstructionCache(address, size)` on the final, readable address (Julia `88ee64f1db`); then `shared::runFinalizeActions(info.Actions)`; on error `done(error)`; else store the deallocation actions under `mu_` by the lowest segment address and `done(lowest)` |
| `deinitialize(bases)` | per base, in reverse: take its actions out under `mu_`; if none, `++abandoned_` (an abandoned allocation, nothing ran); else run `shared::runDeallocActions` without `mu_`, then make the range RW; join errors |
| `release(bases)` | `deinitialize` what is still initialised in each reservation, then `slab_.mapper().releaseMappedMemory(block)` |
| `~SlabJITLinkMapper` | `release` of every reservation still held |

Properties:

- **Reach.** Every reservation is inside the slab (at most 2 GiB), so every `PC32` from a unit
  to the data unit's hidden data and every direct call to a stub reaches, whatever the order of
  links (spikes 2 and 3). This is the relocation model's need, not a placement assumption of the
  stack map (M3).
- **One reservation per object, page granular.** `BasicLayout` puts the object's segments
  (code, read-only, read-write, JITLink's `$__STUBS` and `$__GOT`) in one contiguous range, each
  segment page-aligned. A small unit therefore costs at least two pages (spike 3: 8.2 KiB per
  one-function unit against RuntimeDyld's 15.9 KiB with `ReserveAlloc`). Slab use per unit is
  part of the rule (item 4).
- **No batching.** Each allocation is finalised alone and synchronously in `initialize`, so a
  plugin that waits for its own allocation (`ELFDebugObjectPlugin`) cannot deadlock against
  another graph (Julia `987e0f531b`). No dual mapping: no alias to invalidate (Julia
  `88ee64f1db`). No lock of ours is held while protecting, invalidating or running actions
  (actions call 04, libunwind and 15's listeners).
- **W^X.** RW while JITLink writes; final protections before the actions run; never writable
  and executable. macOS arm64: RW then RX by `mprotect` without `MAP_JIT`, as 05's slab does;
  step 6 checks it.
- **Out of space.** `reserve` fails with 05's message; the link fails; Design 9.
- **Failed links.** A link that fails inside JITLink after `reserve` and before finalisation
  reaches `deinitialize` with a base that was never initialised
  (`MapperJITLinkMemoryManager.cpp:45-47`); nothing runs, the range stays RW inside the slab and
  is not reused. A link that finalised and then fails in `linkObject` (an incomplete record,
  04 refusing the section) is undone by `tracker->remove()`: the allocation's `deallocate`
  (`:146`) runs the unwind pair's deallocation through `deinitialize` and returns the range to
  the manager's free list (`:177`), where a later object may reuse it. That is safe: no section
  was added (04 item 3), no listener was called, no slot points into it. After a demand failure
  the process ends anyway (M33g); after a cached or speculative retry (13, 06) the same unit can
  be linked again (no `duplicate definition`, 05's `JitObjects` relink test).

### 4. The per-object record and the stack map section (M2)

On RuntimeDyld 05's `EcoSectionMemoryManager` records, for its one object, every allocated
section and whether unwind registration and finalisation ran; `linkObject`'s steps 3-4 read that
record after the lookup (05 Design 9). On JITLink a plugin fills the same record. Links are
serialised (the caller holds `linkMutex_`), so the engine has one record, for the link in
progress.

```cpp
// runtime/src/jit/EcoJITLink.h (step 0.1; the bench tool and, after step 1, EcoJIT)
namespace eco::jit {
// What one JITLink link produced, read by EcoJIT::linkObject after its lookup returns
// (plans/eco-run-jit-11-jitlink.md, Design 4). Written by LinkRecordPlugin on the linking thread.
class LinkRecord {
public:
    void begin(llvm::StringRef objectName);  // before addObjectFile; clears the previous link's
    void clear();
    // "a link materialised <n> objects (<names>)" if graphs != 1; "<name> was not finalised"
    // if no finalisation was seen.
    llvm::Error checkComplete() const;
    // 05's per-object record type (05 Design 9 names no type; `ObjectRecord` stands for the type
    // 05 lands, recorded at step 0), filled from the graph.
    const ObjectRecord &record() const;
    // Called by the plugin:
    void graphStarted(llvm::StringRef graphName);
    void sectionsAllocated(llvm::jitlink::LinkGraph &G);   // ranges, symbols, .init_array
    void finalised();
private:
    ObjectRecord record_;
    unsigned graphs_ = 0;
    bool finalised_ = false;
};
}
```

`LinkRecordPlugin` (`final : public llvm::orc::LinkGraphLinkingLayer::Plugin`, in
`EcoJITLink.cpp`):

1. **`modifyPassConfig`**: `record.graphStarted(G.getName())` (counts graphs per link; spike 3
   saw exactly one, and `checkComplete` makes it a rule).
2. **PrePrune**, inserted first: for each block of `.llvm_stackmaps` (ELF) or
   `__LLVM_STACKMAPS,__llvm_stackmaps` (MachO), and of `.init_array` (ELF) or `__mod_init_func`
   (MachO), `G.addAnonymousSymbol(*B, 0, B->getSize(), false, /*IsLive=*/true)`: nothing refers
   to these sections, so pruning would drop them; the stack map's edges keep the described
   functions alive, as `KEEP` does in the AOT link (`EcoNativeDriver.cpp:1001-1012`). (Whether
   JITLink's ELF builder already keeps `.init_array` alive is **UNVERIFIED**; the keep-alive makes
   it irrelevant.) More than one `.llvm_stackmaps` block: error `"stack map section of <graph> is
   not one block"`.
3. **PostFixup**: `record.sectionsAllocated(G)`: per section with blocks, its name and the range
   from its lowest to its highest block end (`jitlink::SectionRange`); `code` ranges of the
   executable segments and `data` ranges of the others; the `.init_array`/`__mod_init_func` range;
   the defined named symbols (`G.defined_symbols()`: `getName()` with MachO's `_` removed,
   `getAddress()`, `getSize()`, `isCallable()`). Contents are final after fixups; addresses are in
   the slab.
4. A finalize action pushed **after** the unwind pair (so it runs last of eco's): `finalised()`
   (an in-process `WrapperFunction<SPSError()>` handler bound to the record; its deallocation is
   empty).
5. `notifyFailed`: nothing (`linkObject`'s `fail` clears the record); `notifyRemovingResources`,
   `notifyTransferringResources`: nothing.

Then `linkObject`'s step 3 (05's code) calls 04's `addSection(bytes, size, Ownership::Borrow, 0,
&error)` with the `.llvm_stackmaps` range of the record: no section, no call (the data unit has
none). 04's contract: item 1, added after the link and before any slot store (Design 1); item 2,
the borrowed bytes stay in slab memory until `~EcoJIT`'s `removeSections`, which runs before
`jit_.reset()` releases the reservations (Design 2); item 3, a failed link gives its memory back
only before `addSection` succeeded, and a unit that fails later (ledger, initialiser) keeps its
section and its memory until teardown; item 4, no `parse` after `addSection` (step 2 greps). If 04
rejects the bytes, `linkObject` fails with 04's text, the tracker is removed and no listener is
called (Design 9). `loadBase` is 0.

### 5. Unwind registration

**Linux** (`EcoJITLink.cpp`, under `#if defined(__linux__)`):

```cpp
extern "C" void __unw_add_dynamic_fde(unw_word_t fde);
extern "C" void __unw_remove_dynamic_fde(unw_word_t fde);
extern "C" void __unw_add_dynamic_eh_frame_section(unw_word_t start);
extern "C" void __unw_remove_dynamic_eh_frame_section(unw_word_t start);

namespace eco::jit {
enum class EHFrameMode { Section, PerFDE };
// Section when the records of [start, start+size) end with a zero length word inside the range
// and every FDE refers to the CIE seen last; PerFDE otherwise. fdeCount gets the FDE count.
EHFrameMode classifyEHFrameSection(const uint8_t *start, size_t size, size_t *fdeCount);
llvm::Error registerEHFrameSection(const uint8_t *start, size_t size);
llvm::Error deregisterEHFrameSection(const uint8_t *start, size_t size);
struct EHFrameCounts { uint64_t section, perFDE, fdes, deregistered; };
EHFrameCounts ehFrameRegistrationCounts();     // totals since process start
}
extern "C" llvm::orc::shared::CWrapperFunctionBuffer
eco_jit_register_eh_frame_section(const char *, size_t);     // SPSError(SPSExecutorAddrRange)
extern "C" llvm::orc::shared::CWrapperFunctionBuffer
eco_jit_deregister_eh_frame_section(const char *, size_t);
```

- `Section`: one `__unw_add_dynamic_eh_frame_section(start)`; removal by the same start.
  `PerFDE`: `__unw_add_dynamic_fde(p)` per FDE, removal per FDE (correct for any CIE layout).
- The record walk:

  ```cpp
  // fn(record, isFDE, cieTarget) for each record of [p, end) up to a zero length word; false if
  // a record runs past `end`, uses the 64-bit length form, or no terminator is found.
  template <typename Fn>
  static bool forEachEHRecord(const uint8_t *p, const uint8_t *end, Fn fn) {
      while (p + 4 <= end) {
          uint32_t len; std::memcpy(&len, p, 4);
          if (len == 0) return true;
          if (len == 0xffffffff || len < 4 || p + 4 + len > end) return false;
          uint32_t cieOff; std::memcpy(&cieOff, p + 4, 4);
          fn(p, cieOff != 0, cieOff ? p + 4 - cieOff : nullptr);
          p += 4 + len;
      }
      return false;
  }
  ```
- The plugin: `std::make_shared<llvm::orc::EHFrameRegistrationPlugin>(
  ExecutorAddr::fromPtr(&eco_jit_register_eh_frame_section),
  ExecutorAddr::fromPtr(&eco_jit_deregister_eh_frame_section))`. No `dlsym`, so it works in the
  static musl binary. `Section` is the expected mode (one CIE per object from the assembler and
  JITLink's terminator); the bench tool counts both modes.
- Not `__register_frame`: both `libunwind.so` and `libgcc_s` export it in the dev build.

**macOS arm64:** `llvm::orc::UnwindInfoRegistrationPlugin::Create(es)`. If it fails, `create`
fails with `"this macOS has no __unw_add_find_dynamic_unwind_sections; the JIT needs it"`.
Fallback (only if step 6 fails): the stock `EHFrameRegistrationPlugin` with eco actions
registering per FDE with the system `__register_frame`, keeping `EmitDwarfUnwind = Always`;
acceptable only with 08's frame-pointer walk on arm64.

**Windows:** not reached (Design 10).

**Why register at all.** 08's GC walk never asks libunwind for a JIT FDE. The public libunwind
still needs them for C++ exceptions through compiled frames (`BytesDecodeFailure`) and for 08's
check mode (`ECO_GC_WALK_CHECK=1`). Lookups stay linear in the number of registered FDEs; units
add FDEs one link at a time, which does not change the lookup's cost per FDE.

### 6. Object events and the object transform (12, 13, 15; M28, M35k)

The listener interface is 05's (Design 11, `runtime/src/jit/EcoJITTypes.h`):
`JitObjectListener::objectLinked(const JitObject &)`, called once per object on the linking
thread before any slot points into it, with no removal event; `EcoJITOptions::objectListeners` is
a `std::vector<JitObjectListener *>`. 05 calls the listeners itself, in `linkObject` step 4 and in
`announceObject` (the stub block), so they are linker-neutral: on JITLink the `JitObject` comes from
`LinkRecord` (Design 4) and the call is the same code. This plan adds no event type, no plugin and
no RuntimeDyld listener for events.

Step 0.6 (either outcome) adds the object transform to 05's `EcoJIT.h`:

```cpp
namespace eco::jit {
// Applied by EcoJIT::linkObject to every object before 05's capacity check, on every linker
// (plans/eco-run-jit-11-jitlink.md, Design 6). Same type as
// llvm::orc::ObjectTransformLayer::TransformFunction.
using ObjectTransform = std::function<llvm::Expected<std::unique_ptr<llvm::MemoryBuffer>>(
    std::unique_ptr<llvm::MemoryBuffer>)>;
}
// in EcoJITOptions, after 05's fields:
    eco::jit::ObjectTransform objectTransform;       // null: objects used as given
```

Step 1 (GO):

```cpp
// 05's EcoJITTypes.h
enum class JITLinkerKind { RuntimeDyld, JITLink };
// EcoJIT.h
namespace eco::jit {
// Makes a JITLink plugin once, at engine creation, before any link; JITLink only.
using LinkPluginFactory =
    std::function<llvm::Expected<std::shared_ptr<llvm::orc::LinkGraphLinkingLayer::Plugin>>(
        llvm::orc::LLJIT &, llvm::orc::ObjectLinkingLayer &)>;
}
// in EcoJITOptions:
    std::optional<eco::jit::JITLinkerKind> linker;   // empty: selectJITLinker's choice
    std::vector<eco::jit::LinkPluginFactory> linkPlugins;   // create() fails on RuntimeDyld
// in class EcoJIT (public):
eco::jit::JITLinkerKind linker() const;
llvm::orc::ObjectLinkingLayer *objectLinkingLayer();   // null on RuntimeDyld
llvm::orc::LLJIT &lljit();
```

- **`objectTransform`** is applied first in `linkObject`, so 05's capacity check and the link see
  the transformed object. It exists because JITLink fails graph building on an unknown relocation
  before any plugin runs; 12 composes its TLS rewrite into `objectTransform_` (12, Design).
- **`linkPlugins`** (15, GO): the factory gets `LLJIT &` (session, EPC, `JITDylib`s) and the layer.
  On RuntimeDyld `create` returns `"EcoJITOptions::linkPlugins needs the JITLink linker; this
  engine uses RuntimeDyld"`.

### 7. The stub block and cross-unit references under JITLink

05 writes the stub block into the slab itself (05 Design 7) and defines `n` and `__eco_slot.n` for
every function with one `EcoJIT::defineAbsolute` call (ORC absolute symbols, hidden in no graph).
No object defines them, so no link of the stub block exists on either linker; its cost is the
same ORC session work on both (bench: `stubs_ms`, information only).

| reference | relocation (x86-64 ELF, PIC, small model) | JITLink | reach |
|---|---|---|---|
| unit -> another function `n` (a call) | `PLT32` against `n`, an absolute symbol (the stub in the stub block) | a stub and GOT entry are built in the unit's graph, then the call is relaxed to a direct `BranchPCRel32` to `n` when in range (spike 3, with `n` defined in a linked stub object: 595 stubs, 611 GOT entries for 48 units; all links succeed). **UNVERIFIED** with `n` absolute: step 0.1's validity check (every link succeeds) and `JitLink/stubCallsRelaxed` (step 1) show it | slab: always in range |
| unit -> `n` as a value (closure constant) | `PC32`/`GOTPCRELX` against absolute `n` | `Delta32` to the absolute address, or a GOT entry | slab |
| unit -> hidden data in the data unit | `PC32` (hidden = `dso_local`) -> `Delta32` (`ELF_x86_64.cpp:162`) | no stub | slab (M19); out of the slab it fails (spike 2 `far`) |
| unit -> `__eco_body.m` of its own member | inside the graph | none | same object |
| unit -> host (runtime, kernels, libc) | `PLT32` / `GOTPCRELX` against a name in 03's absolute symbols | stub and GOT entry in the unit's reservation | 64-bit through the GOT |
| data unit -> `n` (closures, descriptors) | `R_X86_64_64` (or `PC32`) to absolute `n` | none | slab |
| stub `n` -> its slot, lazy entry -> resolver, slot initial values | bytes 05 writes (Design 7 of 05) | not linked | n/a |

- The data unit is linked first, with its own lookup (Design 1), after the stub block's symbols
  are defined; so every unit link resolves only symbols that are already defined or emitted and
  materialises exactly one graph (spike 3; `LinkRecord::checkComplete`), which bounds the stack
  (Design 8).
- The data unit carries one non-local symbol per global (and none per function). Under assertions
  its JITLink cost is quadratic in that count (spike 3: `addDefinedSymbol`'s duplicate-name
  check, 85 % of a 16,000-symbol link). Without assertions it is linear; step 0 measures it on the
  compiler (rule item 1). Mitigation B (step 0) splits the data unit.
- macOS arm64: calls are `Branch26` (±128 MiB). JITLink's MachO arm64 runs a GOT and a PLT
  table manager over every edge after pruning (`buildTables_MachO_arm64`,
  `.../jit-series/09/src/MachO_arm64.cpp:560-567`, added at `:696`), so a call to a symbol of
  another graph goes through a stub in the unit's own graph. **UNVERIFIED** that no direct
  `Branch26` to another graph remains: step 6 item 8 checks it with two units more than 128 MiB
  apart.

### 8. Threading and stack

- **One link at a time.** 05's callers of `linkObject` (`linkAndPublish`, the data unit's link,
  13's cached objects) hold the engine's `linkMutex_` across the whole call (05 Design 9);
  `linkObject` takes no lock of its own. Reasons, on both linkers: (a) with
  `InPlaceTaskDispatcher` a thread inside a lookup may run another thread's materialisation
  (`Core.cpp:2050-2072`), so stack use and the moment of return would depend on the other thread;
  (b) on RuntimeDyld the listeners run after `notifyEmitted` (Current state), which is why 05 reads
  its own record instead; (c) the engine's one `LinkRecord` (Design 4) belongs to the link in
  progress. The cost: links are 0.03-3 ms per unit against 8-30 ms of lowering per unit (spike 3),
  and lowering stays parallel on the compile threads. Step 0's start-up numbers include it.
- **Where links run.** On the thread that called `linkObject`: a compile thread, or the loading
  thread before `loadProgram` returns (the data unit; 05 Design 2); never on the mutator once the
  guest runs (M33d) and never on an ORC-owned thread. The unwind action, `addSection`, libunwind
  and 15's listeners run there. None of them allocates on the Elm heap or waits for the mutator:
  04's `addSection` takes 04's writer lock (a plain leaf lock, M35) and its grace step waits only
  for a reader inside `lookup()`'s three instructions (04, host contract item 5; the parked mutator
  is not in one, M33e).
- **Objects lowered elsewhere (06).** `linkObject` takes the object as a
  `std::unique_ptr<llvm::MemoryBuffer>`: the bytes and their ownership move with it, and nothing
  of the lowering (`LLVMContext`, `TargetMachine`) is referenced by the link. So an object lowered
  ahead by one compile thread (06) and linked on its first call by another, or by the same thread
  later, links exactly as one lowered just now; JITLink builds its graph from the bytes. 06 links
  only before `main` or while the mutator is parked, one link at a time under `linkMutex_`, so
  nothing in this design changes. `JitObjectEvents/linkOnOtherThread` (Tests) checks it on both
  linkers.
- **Stack.** A link's stack high-water mark is about 19 KiB under JITLink (spike 3). Julia's
  overflow came from many objects in one lookup; the engine never does that: one object per
  `linkObject`, also in `--eager` and at start-up (the data unit, the init and main units and each
  pinned unit are separate calls). 05's compile threads have explicit 8 MiB stacks (05 Design 12
  and step 8: musl's default thread stack is small); the loading thread is the host's main
  thread. Rule item 5 keeps the link's share under 256 KiB.
- **Locks.** `linkMutex_` (05's, held by the caller); `MapperJITLinkMemoryManager`'s mutex (held
  only while choosing a range, `:124` to `:78`/`:113`); `SlabJITLinkMapper::mu_` (maps only); 05's
  slab; 04's writer lock; libunwind's own lock. No callback calls back into ORC.

### 9. Failures (M33g)

| failure | how JITLink reports it | what the engine does |
|---|---|---|
| slab full (05's capacity check) | 05's check refuses before any ORC call, with `exhaustedMessage()` | `linkObject` returns it; 05 prints `eco-run: <function>: <text>` and exits 125 when the guest started (M33g; 07's message format), or fails the load before `main` |
| slab full (the check's bound was too low) | `reserve` fails with `exhaustedMessage()` | the tracker is removed; same report; the text names `ECO_RUN_CODE_SLAB_MB` |
| missing symbol (a unit names something no object and no host table defines) | lookup error `Failed to materialize symbols: ...` plus session error `Symbols not found: [ ... ]` (spike 3) | the tracker is removed; `linkObject` returns the text with the session errors; same report |
| relocation out of range, unsupported relocation | session error naming the graph and relocation | same |
| more than one graph in one link, or no finalisation seen | `LinkRecord::checkComplete` | same (a bug of the unit plan or of 05's link order) |
| 04 rejects the stack map section | `addSection` returns 0 with 04's text (`linkObject` step 3) | the tracker is removed (the unwind pair is undone, the range returns to the free list); `stack map section of <object>: <04's text>`; no listener called |
| a `linkPlugins` plugin fails | its error; earlier actions undone by deallocation | the tracker is removed; same report |
| assertion inside LLVM | `SIGABRT` (M33g: allowed) | the ready file tells it apart (10) |

Every row ends with the tracker removed, so the object's symbols are no longer defined and the
unit could be linked again (05 R08L-7; 13's retry, 06's demand retry after a speculative failure).
Nothing waits for an abandoned or removed allocation, so the error returns promptly (spike 3).
Tests run each row with a timeout (`JitLink/failuresReturn`, `eco-run` negative tests in step 2),
and 05's late-failure fixture `test/codegen/jit_lazy_late_failure.mlir` ends with status 125 and
one `eco-run: ` line under JITLink (step 2).

### 10. Selecting the linker (M23; step 1, GO only)

```cpp
// runtime/src/jit/EcoJITLink.h
namespace eco::jit {
JITLinkerKind defaultJITLinker();   // RuntimeDyld until step 5; then JITLink on Linux; after step
                                    // 6 also on Apple; always RuntimeDyld on Windows
llvm::Expected<JITLinkerKind> parseJITLinker(llvm::StringRef value);   // "rtdyld" | "jitlink"
// `requested` if set; else ECO_JIT_LINKER if set and non-empty; else defaultJITLinker().
// Errors: a bad value ("ECO_JIT_LINKER is '<v>'; expected 'rtdyld' or 'jitlink'"); JITLink on
// Windows ("ECO_JIT_LINKER=jitlink is not supported on Windows").
llvm::Expected<JITLinkerKind> selectJITLinker(std::optional<JITLinkerKind> requested);
}
```

`eco-run --verbose` prints `eco-run: JIT linker: jitlink` (or `rtdyld`) once the program is loaded.
15 (which lands later) adds `eco-run: JIT code slab: ...` to the same block (15, step 6).

### 11. Platform summary

| platform | linker (GO; NO-GO: RuntimeDyld everywhere) | lazy mode (M33c) | unwind registration | verified |
|---|---|---|---|---|
| Linux glibc | JITLink (step 5) | lazy | eco actions, `__unw_add_dynamic_eh_frame_section` | spikes, step 2 |
| Linux static musl | JITLink (step 5) | lazy | same, Alpine LLVM's `libunwind.a` | step 4 (user, Docker) |
| macOS arm64 | JITLink after step 6 | eager until 05's Mac step | `UnwindInfoRegistrationPlugin` | step 6 (needs a Mac) |
| Windows x86-64 | RuntimeDyld | eager | as today | `jitlink` refused; unverified (M31 U2) |

## Implementation steps

Rules for every step: the tree builds and the named tests pass after it; tests run once, output
teed under `/tmp/eco-jit-09/` (`mkdir -p /tmp/eco-jit-09; cd /tmp/eco-jit-09; ulimit -c 0`);
never two test binaries of one build tree at once; `full`, `bootstrap` and Mac CI only on the
user's go. `B=/work/build`, `C=$B/runtime/src/codegen`.

### Step 0: measure first (M21, M28, M31 U4), then the object transform

Prerequisites: 01 (with its LLVM pre-step), 02, 03, 04, 05, 06, 07, 08, 09 and 10 landed (M34).
Before writing code, confirm the names of "Depends on" in the landed code (`grep -n` of each into
`/tmp/eco-jit-09/s0-names.txt`; 05's per-object record type, the pinned flag of `UnitPlan`, the
data unit's anchor, 07's names in `EcoRunDriver.cpp`); a name that landed differently replaces the
one in this plan. Sub-steps 0.1-0.5 add nothing to a shipped binary except `prepareLoweringModule` (a
refactor of 05's loader); 0.6 lands on either outcome.

**0.1 The bench tool.** Files: new `runtime/src/jit/EcoJITLink.h`, `EcoJITLink.cpp` (Designs 3-5:
`SlabJITLinkMapper`, `makeSlabJITLinkMemoryManager`, `LinkRecord`, `LinkRecordPlugin`, the eh-frame
functions, and `addEcoLinkPlugins(ExecutionSession &, ObjectLinkingLayer &, LinkRecord &)`, which
adds `LinkRecordPlugin` then the unwind plugin), new `runtime/src/jit/eco_jit_link_bench.cpp`,
05's `runtime/src/jit/EcoProgramLoader.{h,cpp}` (`prepareLoweringModule`, below; M29),
`runtime/src/codegen/CMakeLists.txt`.

`prepareLoweringModule` (new): 05's `loadProgram` steps 1-4 (parse and verify, the closed-world
pipeline, `compactCalls` and the translation registration, `buildUnitPlan` and
`buildSplitFacts`) moved into one function of `EcoProgramLoader.cpp` that `loadProgram` calls
first; it returns what `LazyEngine::create` takes (the `MLIRContext`, the frozen module, the
`UnitPlan`, the `ObjectLoweringOptions`). No behaviour of `loadProgram` changes; 05's tests and
the unit log's `plan_hash` show it (0.7). If 05 landed such a function already, use it.

File comment of the tool: "eco-jit-link-bench: lowers a program's objects as the lazy engine does
and links them one by one under one linker, printing time, memory and stack per link
(plans/eco-run-jit-11-jitlink.md, step 0). A measuring tool; not shipped." Two subcommands:

```
eco-jit-link-bench emit -O<0|2> [--unit-max-ops=<n>] [--split-data=<n>]
                        [--function-sections=<0|1>] [--threads=<n>] <in.mlir> <out-dir>
eco-jit-link-bench link --linker=rtdyld|jitlink [--stack-kib=<n>] [--one-lookup]
                        [--tag=<text>] [--per-object=<file>] <dir>
```

- `emit`: `prepareLoweringModule` on `<in.mlir>` (closed world, as `eco-run`), with `--unit-max-ops`
  passed as 05's unit cap (default: `kDefaultUnitMaxOps`); `LazyEngine::create` with an `EcoJIT`
  that links nothing (`start()` is never called, so no stub block is written and nothing is
  linked); then `buildDataUnitModule()` and, for every unit of the plan, `buildUnitModule(u)`, each
  lowered with `eco::lowerUnitModule` at the level, on `--threads` threads (default 8, as 05's
  `kDefaultJitThreadsCap`). Writes `<out-dir>/NNNNNN-<kind>.o` (`kind` = `data`, `init`, `main`,
  `pinned`, `unit`) in 05's link order: the data unit(s), the init unit, the main unit, the pinned
  units, then every other unit in plan order; `functions.txt`, the plan's public function names in
  stub order (what the stub block defines); and `manifest.tsv` with one line per object: file,
  kind, member functions, ops, defined non-local symbols, undefined symbols, anchors
  (comma-separated: the members' `__eco_body.` names; for the data unit 05's anchor). The pinned
  kind comes from the unit plan (05 Design 8). `--split-data=<n>` and `--function-sections=0` are
  the mitigations of 0.3; they need two parameters on 05's code (an edit, M29):
  `buildDataUnitModule` gains a slice (`unsigned maxGlobalsPerObject = 0, unsigned part = 0`; 0:
  every global in one module; else the `part`-th run of at most `n` globals in module order, each
  slice declaring what it references in the others, hidden, so references between slices reach
  through the slab as between units), and `ObjectLoweringOptions` gains `bool functionSections =
  true` (passed to `createEcoTargetMachine`'s options, `EcoBackend.cpp:973`).
- `link`: reads the manifest, `functions.txt` and the objects; creates the engine under the
  linker: `rtdyld` is 05's `EcoJIT` with `EcoJITOptions{.stackMap = &privateMap}` and
  `eco::registerRuntimeSymbols`; `jitlink` is the tool's own engine built from `EcoJITLink.h`
  exactly as Design 2 builds `EcoJIT`'s branch (slab from `CodeSlab::create(kDefaultCodeSlabBytes)`,
  inactive platform, 03's empty process library, one `define(absoluteSymbols(...))` of every
  `kArchiveSymbols`, `kLibcSymbols` and `kEngineSymbols` entry), and a copy of Design 2's
  `linkObject` (steps 1-3 of 05: capacity check, tracker, lookup, record, `addSection` into the
  private map; no listeners). On both, first the stub block: `StubBlock::create` in the slab for
  the functions of `functions.txt` and one `defineAbsolute` (or, on the tool's engine,
  `define(absoluteSymbols(...))`) of `n` and `__eco_slot.n` for each, timed as `stubs_ms`. Then
  the links on one thread created with a stack of `--stack-kib` (default 8192) KiB, painted with
  `0xA5` before start: per object `t0`, `linkObject` (one object, one lookup of its anchors,
  `MatchAllSymbols`), `t1`. With `--one-lookup`, every object is added first and one lookup of
  every anchor is made (information: Julia's recursion). After the thread joins, the high-water
  mark is the distance from the stack top to the lowest changed byte.
- Validity: exit 1 if any link fails, if a stack map section count differs from the manifest's
  objects with a non-empty `.llvm_stackmaps`, or if any lookup materialised more than one graph
  (`LinkRecord::checkComplete` under JITLink; the record's object count under RuntimeDyld). A
  failure of the first unit link under JITLink with an absolute-symbol error is the Design 7
  **UNVERIFIED** item failing: report it to the master with the error text.
- Output, one line per phase on stdout, times in ms with three decimals:

  ```
  eco-jit-link-bench: tag=<t> linker=<l> assertions=<ON|OFF> objects=<n> units=<u>
    upfront_ms=<data+init+main+pinned> stubs_ms=<s> data_ms=<d>
    unit_sum_ms=<sum over other units> unit_mean_ms=<m> unit_p50_ms=<x> unit_p99_ms=<y>
    unit_max_ms=<z> slab_bytes=<b> rss_peak_kib=<ru_maxrss> rss_link_kib=<statm after - before>
    stack_kib=<high-water> stackmaps=<k> eh_section=<n> eh_perfde=<n> und_max=<n>
  ```

  (one line; wrapped here). `assertions` is the LLVM build's `LLVM_ENABLE_ASSERTIONS`
  (`/opt/llvm-mlir/lib/cmake/llvm/LLVMConfig.cmake:184` today: `ON`), passed in by CMake as
  `ECO_LLVM_ASSERTIONS` (below). `--per-object` writes `file kind ms` lines.
- CMake, in `runtime/src/codegen/CMakeLists.txt` after 05's `EcoProgramLoader` block:

  ```cmake
  # eco-jit-link-bench: lowers a program as the lazy engine does and links its objects one by
  # one under one linker (plans/eco-run-jit-11-jitlink.md, step 0). Not shipped, not in ALL.
  add_llvm_executable(eco-jit-link-bench
      ${CMAKE_SOURCE_DIR}/runtime/src/jit/eco_jit_link_bench.cpp
      ${CMAKE_SOURCE_DIR}/runtime/src/jit/EcoJITLink.cpp
      PARTIAL_SOURCES_INTENDED)
  set_target_properties(eco-jit-link-bench PROPERTIES EXCLUDE_FROM_ALL ON)
  target_include_directories(eco-jit-link-bench PRIVATE
      ${CMAKE_CURRENT_SOURCE_DIR}/.. ${CMAKE_CURRENT_BINARY_DIR}/include)
  target_link_libraries(eco-jit-link-bench PRIVATE EcoProgramLoader eco::llvm_libunwind)
  target_compile_features(eco-jit-link-bench PRIVATE cxx_std_20)
  target_compile_definitions(eco-jit-link-bench PRIVATE
      ECO_LLVM_ASSERTIONS="$<IF:$<BOOL:${LLVM_ENABLE_ASSERTIONS}>,ON,OFF>")
  ```

  Then `cmake --preset build` (a new source in an explicit list needs a re-configure).

Check:

```sh
cd /tmp/eco-jit-09 && ulimit -c 0
cmake --preset build 2>&1 | tail -3 | tee s0-1-configure.txt
cmake --build $B --target eco-jit-link-bench 2>&1 | tee s0-1-build.txt
X=$C/eco-jit-link-bench; WS=$B/test/eco-system/eco-stuff/mlir/WebSocketSmokeTest.mlir
{ $X emit -O0 $WS ws && $X link --linker=rtdyld --tag=ws ws && $X link --linker=jitlink --tag=ws ws \
  && $X link --linker=jitlink --one-lookup --tag=ws-one ws; echo "rc=$?"; } 2>&1 | tee s0-1.txt
nm -C $C/eco-run $B/test/test $B/test/stress-test $C/ecoc 2>/dev/null \
  | grep -c 'SlabJITLinkMapper\|LinkRecordPlugin' | tee s0-1-absent.txt
$B/test/test --filter JitLazy 2>&1 | tee s0-1-jitlazy.txt       # prepareLoweringModule: 05's suite passes
```

Expected: three `link` lines with equal `objects` and `stackmaps`; JITLink `eh_perfde=0`;
`rc=0`; `s0-1-absent.txt` holds `0`; `s0-1-jitlazy.txt` has 05's totals.

**0.2 Inputs.** The compiler MLIR, preferably `$B/compiler/build-kernel/bin/eco-compiler-boot.mlir`
(bootstrap Stage 7a, `compiler/CMakeLists.txt:635-660`), else `.../bin/eco-compiler.mlir`
(`cmake --build $B --target eco-compiler-mlir`, Stage 5, `compiler/CMakeLists.txt:540-609`).
Both are long builds: **only on the user's go**. Record path, `sha256sum`, `grep -c 'func.func'`.
Without either, 0.3-0.4 are `not evaluated` (M12), 0.6-0.7 still run, and the plan stays
`partial`. Informational run without a bootstrap (never decides): Bench, made as 01 makes it
(6,653 `func.func` in `/work/stats-native-perf/P12b/bench.mlir`).

**0.3 The measurement.** Alone on the machine (1-minute load below 1.0), each cell once. `M=<input>`.
Configuration A is 05's objects as they are. On the non-asserting LLVM (M31 U4) only A is measured
first; B-D only if the rule fails with A. On an asserting LLVM all four are measured in one pass
and the record says `assertions: ON`.

| config | `emit` flags | what it mitigates |
|---|---|---|
| A | none | (plain) |
| B | `--split-data=2000` | the per-graph symbol cost of the data unit (one defined symbol per global) |
| C | `--split-data=2000 --function-sections=0` | plus the per-section cost of units |
| D | `--split-data=1000 --function-sections=0` | stronger split |

```sh
cd /tmp/eco-jit-09 && ulimit -c 0
{ /opt/llvm-mlir/bin/llvm-config --assertion-mode; nproc; sha256sum $M; grep -c 'func.func' $M; } \
  2>&1 | tee s0-meta.txt
AM=$(head -1 s0-meta.txt); X=$C/eco-jit-link-bench
measure() { for O in 0 2; do for cfg in "$@"; do
  case $cfg in A) f="";; B) f="--split-data=2000";;
    C) f="--split-data=2000 --function-sections=0";;
    D) f="--split-data=1000 --function-sections=0";; esac
  d=obj/O$O-$cfg; rm -rf $d
  /usr/bin/time -f "emit O$O $cfg %e s %M KiB" $X emit -O$O $f $M $d
  for k in rtdyld jitlink; do $X link --linker=$k --tag=O$O-$cfg --per-object=$d-$k.tsv $d; done
  rm -rf $d
done; done; }
if [ "$AM" = OFF ]; then measure A; else measure A B C D; fi 2>&1 | tee s0-link.txt
# information, not in the rule: unit-size sensitivity, at -O0, configuration A.
DEF=<kDefaultUnitMaxOps as landed (4096 provisional; 05 step 13.4 fixes it), written in literally>
for cap in 0 $((4 * DEF)); do d=obj/cap$cap; rm -rf $d
  $X emit -O0 --unit-max-ops=$cap $M $d
  for k in rtdyld jitlink; do $X link --linker=$k --tag=cap$cap $d; done; rm -rf $d
done 2>&1 | tee s0-info.txt
```

Add one
`--one-lookup` link of Bench's objects under each linker to `s0-info.txt` (the compiler's would
overflow an 8 MiB stack by the spike's 4.9 KiB per object). When the rule prints `A fails` on
the non-asserting LLVM: `measure B C D 2>&1 | tee -a s0-link.txt` and apply the rule again.

**0.4 The rule (GO / NO-GO).** For each level O in {-O0, -O2} and the configuration under test,
with R = RuntimeDyld on configuration A's objects and J = JITLink on the configuration's objects:

1. **Up-front:** `upfront_ms(J) <= 1.5 x upfront_ms(R)`.
2. **All units:** `unit_sum_ms(J) <= 1.5 x unit_sum_ms(R)`.
3. **Tail:** `unit_p99_ms(J) <= 1.5 x unit_p99_ms(R)`.
4. **Memory:** `slab_bytes(J) <= 1.10 x slab_bytes(R)` and `rss_peak_kib(J) <= 1.10 x
   rss_peak_kib(R)`.
5. **Stack:** `stack_kib(J) <= 256`.

GO with the first configuration (A, B, C, D) for which all five hold at both levels. Otherwise
NO-GO.

Why these numbers:

- **1.5x on time** is M21's ratio, kept because its reason holds in the lazy engine with more
  margin: a link is under 2 % of a unit's lowering (spike 3: 0.12 ms against about 8 ms at -O0
  and 28 ms at -O2 for an 8-function unit), so 1.5x of the link moves a lazy pause by about 1 %.
  Item 1 is on the time-to-`main` path (the data unit grows with the program's globals, the
  start-up and pinned units with its start-up code; spike 3 shows the large up-front object is
  where an asserting JITLink loses), so it is judged on its own and not hidden in a sum. The stub
  block is not in it: it is linked by neither linker, and its `stubs_ms` is the same ORC work on
  both (recorded, not judged). Item 2 covers `--eager` and every lazy run: a run lowers a subset of the plan's units,
  so its link total is bounded by the all-units total (the compiler-sized run's own estimate is
  recorded, 0.5). Item 3 bounds the tail of single pauses; p99 and not the maximum, because the
  maximum of thousands of sub-millisecond links is page faults and scheduling (spike 3: maximum
  2-9x the median).
- **10 % on memory** is M21's: the slab is a fixed reservation (M19), so its bytes per unit decide
  how many units fit; RSS covers JITLink's own tables.
- **256 KiB of stack**: 13x the spike's 19 KiB per link, and 1/32 of an 8 MiB compile-thread
  stack, leaving the rest to LLVM's code generation on the same thread.

`s0-rule.py` (written into `/tmp/eco-jit-09/` from this text):

```python
import re, sys
rows = {}
for line in open(sys.argv[1]):
    m = re.match(r"eco-jit-link-bench: tag=O(\d)-([A-D]) linker=(\w+) assertions=(\w+) (.*)", line)
    if m:
        o, cfg, k, am, rest = m.groups()
        kv = dict(x.split("=", 1) for x in rest.split())
        rows[(o, cfg, k)] = {f: float(kv[f]) for f in
                             ("upfront_ms", "unit_sum_ms", "unit_p99_ms", "slab_bytes",
                              "rss_peak_kib", "stack_kib")}
        print("assertions:", am) if (o, cfg) == ("0", "A") and k == "rtdyld" else None
measured = [c for c in "ABCD" if any(key[1] == c and key[2] == "jitlink" for key in rows)]
for cfg in measured:
    ok = True
    for o in ("0", "2"):
        r, j = rows.get((o, "A", "rtdyld")), rows.get((o, cfg, "jitlink"))
        if not r or not j:
            print(f"{cfg} O{o}: not evaluated (missing row)"); ok = False; continue
        checks = [("upfront", j["upfront_ms"] <= 1.5 * r["upfront_ms"]),
                  ("units", j["unit_sum_ms"] <= 1.5 * r["unit_sum_ms"]),
                  ("p99", j["unit_p99_ms"] <= 1.5 * r["unit_p99_ms"]),
                  ("slab", j["slab_bytes"] <= 1.10 * r["slab_bytes"]),
                  ("rss", j["rss_peak_kib"] <= 1.10 * r["rss_peak_kib"]),
                  ("stack", j["stack_kib"] <= 256)]
        for name, good in checks:
            ok &= good
        print(f"{cfg} O{o}: " + " ".join(f"{n}={'pass' if g else 'FAIL'}" for n, g in checks)
              + f" (time x{j['unit_sum_ms'] / r['unit_sum_ms']:.2f},"
              + f" upfront x{j['upfront_ms'] / r['upfront_ms']:.2f},"
              + f" slab x{j['slab_bytes'] / r['slab_bytes']:.2f})")
    if ok:
        print(f"GO with configuration {cfg}"); sys.exit(0)
if measured == ["A"]:
    print("A fails: measure B, C, D (0.3) and apply the rule again"); sys.exit(2)
print("NO-GO" if measured == list("ABCD") else "not evaluated (configurations missing)")
sys.exit(1)
```

`python3 s0-rule.py s0-link.txt 2>&1 | tee s0-rule.txt`.

**0.5 The record and the decision.** Write into this plan, section "Step 0 record" (new, before
"Tests"): `s0-meta.txt`; the input and how it was built; 05's unit cap and the plan's unit count
and size distribution (from the manifest: members and ops per unit, quartiles); every row of
`s0-link.txt` and `s0-info.txt`; the `emit` times and peaks; the rule's output; and, for
information, the compiler-sized run's link total under each linker, estimated as the units
lowered in 01's long probe times `unit_mean_ms`. Then:

- **GO with A:** 0.6 and 0.7, then step 1.
- **GO with B, C or D:** the same; step 1 item 6 makes that configuration the JITLink default.
- **NO-GO:** 0.6 and 0.7, then step 8's NO-GO part and step 9; steps 1-7 are skipped. The record
  states the numbers, that the series ships on RuntimeDyld, that 12 is NO-GO, the assertion mode,
  and with `ON` that the decision is re-measured on the rebuilt LLVM before it stands.
  `EcoJITLink.{h,cpp}` stay sources of the bench tool only (0.1's `nm` check).

**0.6 The object transform and the event tests** (product; either outcome; M28, M35k). Files:
05's `runtime/src/jit/EcoJIT.{h,cpp}`; new `test/jit/JitObjectEventsTest.cpp`;
`test/CMakeLists.txt` (and `test/main.cpp` if 05's `test/jit/` suites register there).

1. `EcoJIT.h`: `#include <functional>`; `ObjectTransform` and `EcoJITOptions::objectTransform`
   (Design 6); private `objectTransform_` after `slab_`. The comment on `linkObject` gains:
   "Applies options.objectTransform first, on every linker."
2. `EcoJIT.cpp`: `create` stores the transform; `linkObject` applies it as its first statements
   (Design 2's code), before 05's capacity check.
3. Verify (`grep -n` into `s0-6-verify.txt`) that 05's callers of `linkObject` hold `linkMutex_`
   and that `linkObject` calls the listeners after `addSection`; if either is missing, it is an
   05 bug: report it to the master, do not add a second lock.
4. Suite `JitObjectEvents` (rows "0.6" in Tests), registered as 05's `test/jit/` suites are;
   source added to `test` in `test/CMakeLists.txt`; `cmake --preset build`.

Check:

```sh
cmake --preset build 2>&1 | tail -3 | tee s0-6-configure.txt
cmake --build $B --target test stress-test ecoc eco-run 2>&1 | tee s0-6-build.txt
$B/test/test --filter JitObjectEvents 2>&1 | tee s0-6-events.txt      # all pass
```

**0.7 Checks of step 0** on the default (RuntimeDyld) engine:

```sh
$B/test/test 2>&1 | tee s0-test.txt
$B/test/stress-test 2>&1 | tee s0-stress.txt
ECO_HEAP_CONFIG=/work/test/support/heap-tiny-nursery.json $B/test/stress-test 2>&1 | tee s0-tiny.txt
cmake --build $B --target run-eco-run-tests 2>&1 | tee s0-eco-run.txt
cmake --build $B --target run-jit-run-e2e-quick 2>&1 | tee s0-quick.txt
```

Expected: each log's own totals equal 05's recorded totals; `grep -c FAIL` is 0 (read the totals,
not only the exit status).

### Step 1 (GO): JITLink behind `EcoJIT`, the switch, the report names

Files: `EcoJITTypes.h`, `EcoJITLink.{h,cpp}`, `EcoJIT.{h,cpp}`, 05's program loader source and
`runtime/src/codegen/CMakeLists.txt`, `runtime/src/codegen/EcoRunner.{hpp,cpp}`, 07's
`runtime/src/jit/EcoRunDriver.cpp`, new `test/jit/JitLinkTest.cpp`,
`test/jit/JitObjectEventsTest.cpp`, `test/CMakeLists.txt` (and `test/main.cpp` as in 0.6).

1. **Verify first** (`grep -n` into `s1-verify.txt`): 08's `JitCode::add` of the slab, the stub
   block's code and the resolver in `LazyEngine::start()` and their removal in `~LazyEngine()`
   (not in `EcoJIT`, so nothing of it depends on the linker); 05's callers of `linkObject` hold
   `linkMutex_`; `~EcoJIT` calls `removeSections` before it destroys the LLJIT; 04's `addSection`
   waits for nothing but `lookup()` readers (04, host contract item 5). A missing item is an 05 or
   08 bug: reported to the master, not patched here.
2. `EcoJITTypes.h` (05's): `JITLinkerKind`.
3. `EcoJITLink.{h,cpp}`: `defaultJITLinker` (RuntimeDyld until step 5), `parseJITLinker`,
   `selectJITLinker` (Design 10). `LinkRecord`, `LinkRecordPlugin` and `addEcoLinkPlugins` are
   0.1's, unchanged.
4. `EcoJIT.{h,cpp}`: Design 6's step-1 declarations; Design 2's members, `create` branch and
   `linkObject` step 2; `linker()`, `objectLinkingLayer()`, `lljit()`; 05's record type made
   visible to `EcoJITLink.h` if it was private to `EcoSectionMemoryManager`; `~EcoJIT`'s order as
   Design 2 states. File comments: the engine links with RuntimeDyld or JITLink
   (`ECO_JIT_LINKER`), inside one code slab, one object per link, the caller holding the link
   lock.
5. CMake: `EcoJITLink.cpp` into 05's `EcoProgramLoader` sources; `eco::llvm_libunwind` into its
   `target_link_libraries`; delete `EcoJITLink.cpp` from the bench target (the library brings
   it). The bench's `rtdyld` side sets `.linker = RuntimeDyld` explicitly.
6. 05's program loader: select the linker once (`selectJITLinker(options.engine.linker)`, error ->
   05's lowering error) and pass it to `EcoJIT::create`; the sub-phase that times links becomes
   `  JIT link (JITLink)` or `  JIT link (RuntimeDyld)` (inside M12's `JIT link + load`). Only if
   step 0 chose B, C or D: under JITLink, the data unit is linked as slices of 2000 or 1000
   globals (`buildDataUnitModule` with 0.1's slice parameters, each slice one `linkObject`, all
   before any other unit) and (C, D) `ObjectLoweringOptions::functionSections = false`; these
   change objects, so 13's key covers them through 05's lowering options.
7. `EcoRunner.hpp`: `#include "EcoJITTypes.h"`; last field of `Options`:
   `std::optional<eco::jit::JITLinkerKind> linker;   // empty: ECO_JIT_LINKER, else default`;
   `EcoRunner.cpp` passes it into the engine options. If `Options` still declares `Options() =
   default;` (today `EcoRunner.hpp:113`), delete that line so designated initializers work.
8. 07's `EcoRunDriver.cpp`: right after `loadProgram` returns the `LinkedProgram linked`, in its
   `--verbose` output, `if (o.verbose) llvm::errs() << "eco-run: JIT linker: " <<
   (linked.engine->jit().linker() == eco::jit::JITLinkerKind::JITLink ? "jitlink" : "rtdyld") <<
   "\n";` (the variable names are 07's; step 0 records them). The slab line is 15's (step 6), not
   this plan's.
9. Tests: suite `JitLink` (rows "1" in Tests), registered like `JitObjectEvents`; the 0.6 rows run
   once per linker. POSIX only (Windows prints `skipped (Windows)`). 05's `JitObjects`,
   `JitStub` and `JitLazy` suites run under `ECO_JIT_LINKER=jitlink` inside step 2's
   `build/test/test` run.

Check:

```sh
cmake --preset build 2>&1 | tail -3 | tee s1-configure.txt
cmake --build $B --target test stress-test ecoc eco-run eco-jit-link-bench 2>&1 | tee s1-build.txt
$B/test/test --filter JitLink 2>&1 | tee s1-jitlink.txt
$B/test/test --filter JitObjectEvents 2>&1 | tee s1-events.txt
{ ECO_JIT_LINKER=bogus $C/eco-run /work/test/eco-run/mlir/exit_code.mlir; echo "rc=$?"; } \
  2>&1 | tee s1-bogus.txt
$B/test/test 2>&1 | tee s1-test.txt
$B/test/stress-test 2>&1 | tee s1-stress.txt
```

Expected: the suites pass; `s1-bogus.txt` has `ECO_JIT_LINKER is 'bogus'; expected 'rtdyld' or
'jitlink'` and `rc=125` (a failure before `main`, SYS_009); the last two logs have 05's totals.

### Step 2 (GO): the Linux gates under JITLink

No code. Each command once, in this order, on Linux glibc:

```sh
cd /tmp/eco-jit-09 && ulimit -c 0 && export ECO_JIT_LINKER=jitlink
$B/test/test 2>&1 | tee s2-test.txt                                  # lazy (default)
ECO_JIT_EAGER=1 $B/test/test 2>&1 | tee s2-test-eager.txt            # --eager control
$B/test/stress-test 2>&1 | tee s2-stress.txt
ECO_HEAP_CONFIG=/work/test/support/heap-tiny-nursery.json $B/test/stress-test 2>&1 | tee s2-tiny.txt
ECO_JIT_UNIT_MAX_OPS=0 ECO_GC_WALK_CHECK=1 $B/test/test --filter elm 2>&1 | tee s2-smallest.txt   # one function per unit (M35d, M35n)
for m in "" --eager; do { $C/eco-run $m /work/test/codegen/jit_lazy_late_failure.mlir; echo "rc=$?"; } \
  2>&1 | tee s2-late${m:+-eager}.txt; done                              # 05's late-failure fixture (M35b)
cmake --build $B --target run-eco-run-tests 2>&1 | tee s2-eco-run.txt
cmake --build $B --target run-jit-run-e2e-quick 2>&1 | tee s2-quick.txt
ECO_GC_WALK_CHECK=1 $B/test/test --filter elm-bytes/ 2>&1 | tee s2-walkcheck.txt
grep -c HEAP_101 s2-walkcheck.txt | tee s2-walkcheck-count.txt
grep -rn "parse(\|parseInPlace(" /work/runtime/src/jit /work/runtime/src/codegen/EcoRunner.cpp \
  /work/runtime/src/codegen/ecoc.cpp | grep -i stackmap | tee s2-noparse.txt
unset ECO_JIT_LINKER
```

On the user's go (Gate B2): `ECO_JIT_LINKER=jitlink cmake --build $B --target run-jit-run-e2e`
with 10's legs (M35n: lazy, `--eager`, `ECO_JIT_UNIT_MAX_OPS=0` with `ECO_GC_WALK_CHECK=1`,
`--speculate=off`, `--speculate=plan`, `ECO_JIT_EAGER=1 build/test/test`, the late-failure fixture
lazy and eager), each once, teed to `s2-parity-<leg>.txt`.

Expected: every log's totals equal the same suite's totals on RuntimeDyld (05's record); the two
`s2-late*.txt` end with `rc=125` and hold exactly one line starting `eco-run: ` (as 05's fixture
expects on RuntimeDyld);
`s2-walkcheck-count.txt` holds `0`; `s2-noparse.txt` is empty. A failure becomes a failing test
first (project rule), then a fix; rerun only that filter.

### Step 3 (GO): the compiler-sized run (08's A2, lazy totals)

Needs the bootstrap outputs (`$B/compiler/build-kernel/bin/eco`, `eco-compiler-boot.mlir`; on the
user's go); otherwise `not evaluated` and the plan stays `partial`. In `/work/examples/benchmarks`,
alone on the machine:

```sh
cd /work/examples/benchmarks && ulimit -c 0
LP="--local-package eco/system=/work/system-kernel --local-package eco/experimental=/work/experimental-kernel"
for k in jitlink rtdyld; do
  ECO_JIT_LINKER=$k /usr/bin/time -v $C/eco-run -O2 --report-lowering --program-name=eco \
    $B/compiler/build-kernel/bin/eco-compiler-boot.mlir -- make src/Bench.elm --optimize $LP \
    --output=/tmp/eco-jit-09/bench-$k.mlir > /tmp/eco-jit-09/s3-$k.out 2> /tmp/eco-jit-09/s3-$k.err
done
/usr/bin/time -v $B/compiler/build-kernel/bin/eco make src/Bench.elm --optimize $LP \
  --output=/tmp/eco-jit-09/bench-aot.mlir > /tmp/eco-jit-09/s3-aot.out 2> /tmp/eco-jit-09/s3-aot.err
cmp /tmp/eco-jit-09/bench-jitlink.mlir /tmp/eco-jit-09/bench-aot.mlir && echo SAME | tee /tmp/eco-jit-09/s3-cmp.txt
for f in jitlink aot; do grep -A6 'Stack walk (HEAP_101):' /tmp/eco-jit-09/s3-$f.out; done \
  | tee /tmp/eco-jit-09/s3-walk.txt
```

**PASS** if all exit 0, `SAME`, and A2 holds on the two blocks (`eco-run`'s `time per walk: mean`
at most 1.25x the native executable's; `public unwinder lookups: 0 (failed 0)`). Record also: the
lowering reports' `JIT link + load` rows and lazy totals (units lowered, pauses) under both
linkers (`s3-*.err`), the two `Maximum resident set size` values, and the assertion mode. A2
failing goes to the master with the numbers (08's fallback).

### Step 4 (GO): static musl (the user runs the Docker build)

File: `docker/static-build.Dockerfile`, after 07's `eco-run` smoke block:

```dockerfile
# eco-run on JITLink in the static musl build (plans/eco-run-jit-11-jitlink.md, step 4): lazy units
# link on compile threads; the eh-frame registration reaches the libunwind that C++ exceptions and
# 14's check walk use.
RUN cd /tmp/eco-smoke && cp -r /eco/test/elm-bytes elmbytes && cd elmbytes \
 && L="--local-package eco/system=/eco/system-kernel --local-package eco/experimental=/eco/experimental-kernel" \
 && for t in DecodeInsufficientBytesTest DecodeFailTest DecodeLoopTest; do \
      ../bin/eco make src/$t.elm --optimize --debug $L --output=$t.mlir \
      && ECO_JIT_LINKER=jitlink ECO_GC_WALK_CHECK=1 \
         /eco/build-static/runtime/src/codegen/eco-run $t.mlir > $t.out 2>&1 \
      && grep -q "^$t: " $t.out && ! grep -q "HEAP_101" $t.out || exit 1; done \
 && echo "OK: static musl eco-run on JITLink"
```

Check (user): the build prints `OK: static musl eco-run on JITLink`. **UNVERIFIED** here: that the
release links one libunwind copy; that the three programs collect at least once (else add a tiny
nursery `ECO_HEAP_CONFIG` in the image); that 05's compile threads on musl have their explicit
stack (a link or lowering crash on a 128 KiB stack would show here).

### Step 5 (GO): JITLink becomes the Linux default

Precondition: steps 2 and 3 passed (or step 3 `not evaluated`, plan `partial`), step 4 passed or
recorded as owed. `defaultJITLinker()` returns `JITLink` on Linux; `JitLink/linkerSelection`
expects it. Gates: step 2's list without the `export`; `full` and `bootstrap` on the user's go.
Check also `{ $C/eco-run --verbose /work/test/eco-run/mlir/exit_code.mlir; echo "rc=$?"; } 2>&1 |
tee s5-verbose.txt`: `eco-run: JIT linker: jitlink` and 07's fixture status.

### Step 6 (GO; needs a Mac): macOS arm64

On a Mac (or the runner of `.github/workflows/mac-aot.yml`), with the tree at step 5, in eager mode
until 05's Mac step passes (M33c), then again in lazy mode:

1. `JitLink/appleUnwindApi` passes and `EcoJIT::create({.linker = JITLink})` succeeds.
2. No "cannot encode delta" or "dso base" error from compact unwind on the JIT E2E suite.
3. The stack map section `__LLVM_STACKMAPS,__llvm_stackmaps` is one block, survives pruning,
   holds fixed-up addresses (`JitLink/stackMapFromRecord`).
4. `JitLink/unwindCrossesJit` and `JitLink/exceptionCrossesJit` pass with the system libunwind.
5. `JitLink/teardownDeregisters` passes.
6. RW to RX without `MAP_JIT` works for the ad-hoc signed `test` and `eco-run`, including the
   instruction cache invalidated on the final address (the suites run at all; no hang at start,
   Julia `ddf1b02c88`).
7. `getpagesize()` is 16384 and `JitLink/slabPlacement` passes.
8. `JitLink/crossObjectHiddenData` and `JitLink/farCallThroughStub` (two units placed more than
   128 MiB apart in the slab, one calling the other's stub) pass: `Page21`/`PageOffset12` and
   `Branch26` stay in range.
9. `ECO_JIT_LINKER=rtdyld` and `jitlink` give equal totals on `build/test/test` and
   `build/test/stress-test`, and `ECO_GC_WALK_CHECK=1 build/test/test --filter elm-bytes/` shows
   no difference.

If 1, 2 or 4 fails: the macOS fallback of Design 5, recorded with its caveat; re-run 3-9. If 6
fails: Risks, "Hardened Runtime". Then `defaultJITLinker()` returns `JITLink` on Apple, and the
Mac CI runs once more. Without a Mac this step is owed (`partial`).

### Step 7 (GO): delete the POSIX RuntimeDyld code

Criteria: step 0 GO; step 5 landed with `full` and `bootstrap` green on the user's go; step 6
done; `grep -rn "ECO_JIT_LINKER=rtdyld" /work/test /work/.github /work/docker /work/benchmarks
/work/local-dev` empty except `JitLink/linkerSelection`.

Then: in `EcoJIT.cpp` delete the Apple FDE-shift code (today `:56-134`), the POSIX
`EcoSectionMemoryManager` (`:136-203`, with 05's per-object record in it, after the record type
moved out in step 1), the `__register_frame` declarations (`:36-41`), 05's POSIX RuntimeDyld
layer creator and its capacity bound's RuntimeDyld stub term if 05 keeps one per linker; keep
them under `#if defined(_WIN32)`. `selectJITLinker`: `rtdyld` on POSIX becomes `"ECO_JIT_LINKER=rtdyld was
removed on this platform"`. 05's flavour no longer sets `dwarfUnwindAlways` for the JIT (unless
step 6 fell back); CGEN_103 loses that clause; 13's key changes with the objects.
`plans/jit-eh-frame-section-registration.md`: front matter `status: superseded`,
`superseded_by: "plans/eco-run-jit-11-jitlink.md"`, `updated`. Check: step 2's list without the
variable; Mac CI; the Windows CI build (recorded, not blocking).

### Step 8: record, documentation and invariants (both outcomes)

**On NO-GO (or `not evaluated`):**

1. Front matter: `status: partial`, `updated`, `remaining: "steps 1-7 (JITLink) not done: NO-GO
   at step 0 on <date> (worst item <name> -O<o>, configuration <c>: x<ratio>; LLVM assertions
   <ON|OFF>)"`, plus with `ON` `; re-measure with eco-jit-link-bench on the LLVM rebuilt without
   assertions (M31 U4)`. For `not evaluated`: `remaining: "step 0's measurement (needs the
   compiler MLIR, built on the user's go), then steps 1-7 if GO"`.
2. The index, Part 4, row 11: the outcome sentence with the numbers.
3. `EcoJIT.h`'s file comment: one sentence on the object transform (step 0.6). No invariant row.

**On GO:**

1. `design_docs/invariants.csv`: append the CGEN_105 row (below) after the highest existing
   `CGEN_` row; if CGEN_105 is taken, take the next free number (M1) and update this plan. Check:
   `grep ';JitLinkLayer;' /work/design_docs/invariants.csv | awk -F';' '{print NF}'` prints 6.
2. Comments: `EcoJIT.{h,cpp}` file comments; the comment over the layer creator (today
   `EcoJIT.cpp:392-395`) says which linker uses which memory manager;
   `cmake/LLVMLibunwind.cmake` gains one line (the JIT on Linux calls `__unw_add_dynamic_*`, so the
   library must be LLVM's); `plans/build-on-mac.md`'s W^X note points to Design 3.
3. `design_docs/theory/`: where a file describes how the JIT registers stack maps or unwind data
   (`grep -rln "RuntimeDyld\|JIT" /work/design_docs/theory /work/THEORY.md`), add the JITLink path.
4. Front matter: `status: done`, or `partial` with `remaining`; `updated`.
5. The index, Part 4, row 11: `Outcome <date>: GO with configuration <A-D> (...)`.

### Step 9: commit message (both outcomes)

Write to `/work/commit.txt` (GITSTYLE.md: imperative subject of about 50-70 characters, blank
line, body wrapped at 100 columns, one paragraph per logical change, the why; **no**
`Co-Authored-By`, `Claude-Session` or "Generated with" line). If it holds a message for other
uncommitted work, append after a `---` line and tell the user.

- NO-GO subject: `Measure JITLink against RuntimeDyld; add the JIT object transform`.
- GO subject: `Link lazy JIT units with JITLink on the code slab`.

## Step 0 record (2026-12-17)

**Verdict: GO with configuration B, provisional** (Bench and Hello only; LLVM assertions ON). The
plan's input, the compiler MLIR (0.2), does not exist without a bootstrap, so the rule was applied
to the rows this machine can take, as the master ruled: Bench (6,653 objects) and Hello (66). Both
give `GO with configuration B`. Configuration A fails only item 1 (up-front), at x2.95 / x2.79 on
Bench: the data unit's link, quadratic in its 4,579 global definitions under JITLink's
assertion-only duplicate-name check (spike 3's finding). B, the data unit in slices of at most
2,000 globals (3 objects on Bench), passes all five items at both levels.

What the missing compiler row could change: only item 1, in either direction. The units' items
(sum x1.10-1.15, p99 x0.69-0.78, slab x0.98-0.99, RSS x1.05) are per-unit costs and scale with the
unit count. Item 1 depends on the compiler's data unit (about 50,000 globals by 05's estimate
would be about 25 slices) and its start-up units; under assertions each slice costs about
2,000^2 x c, so B stays linear in the globals, as RuntimeDyld does, but the constant on the
compiler is not measured. With assertions OFF (U4) the quadratic check is gone and A is expected
to pass item 1 too (not measured). The decision is re-measured with `eco-jit-link-bench` on the
compiler MLIR at the next bootstrap and on the LLVM rebuilt without assertions.

- `s0-meta.txt`: assertions `ON`, `nproc` 12, input `bench-opt.mlir`, sha256
  `88aecd0ab76abc626b08332461747e4ee8420b945e385cae79b15bbc56e50ca6`, 1,587,113 bytes (bytecode).
  Built as 01 builds Bench: `node compiler/bin/index.js make src/Bench.elm --optimize
  --local-package eco/system=... --local-package eco/experimental=...` in a copy of
  `examples/benchmarks` (Stage 1). Hello: `examples/system/src/Hello.elm` the same way, sha256
  `9a692642a8359eb407686d68971c865144d96215c66253baef3f7ea74d5732d5`.
- Unit plan (05's cap `kDefaultUnitMaxOps` = 1024): Bench 6,652 units for 8,129 functions, 667
  with more than one member; members per unit quartiles 1 / 1 / 1, max 14; ops per unit quartiles
  7 / 14 / 50, max 20,646. Data unit: 4,579 defined globals, 3,806 undefined symbols (also the
  largest undefined count of any object). B and C slice it into 2,000 / 2,000 / 579 globals, D into
  4 x 1,000 + 579.
- Emit (8 threads): -O0 3.1-3.2 s, 480-513 MB peak; -O2 9.4-9.6 s, 504-526 MB peak (all four
  configurations, `s0-link.txt`).
- Every link run started at a 1-minute load below 1.0 (0.93-0.95 on Bench, 0.32 on Hello); one
  run per cell. Configurations B-D are measured under JITLink only: the rule compares them with
  RuntimeDyld on A's objects. `jitlink` is the packed layout (the engine's, see As built 1);
  `jitlink-pages` is Design 3's page-granular layout, information only.

Bench (`/tmp/ecorun/11/s0-link.txt`):

| tag | linker | upfront ms | data ms | unit sum ms | mean | p50 | p99 | max | slab bytes | RSS peak KiB | RSS link KiB | stack KiB | stack maps | eh sections |
|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|
| O0-A | rtdyld | 278.322 | 277.834 | 235.243 | 0.035 | 0.028 | 0.170 | 1.895 | 12760279 | 120820 | 26128 | 11.0 | 4924 | 0 |
| O0-A | jitlink | 821.812 | 821.151 | 270.287 | 0.041 | 0.036 | 0.118 | 0.621 | 12610327 | 130164 | 36920 | 10.9 | 4924 | 6652 |
| O0-A | jitlink-pages | 807.109 | 806.511 | 312.526 | 0.047 | 0.041 | 0.141 | 0.653 | 60977152 | 177512 | 83988 | 10.9 | 4924 | 6652 |
| O0-B | jitlink | 252.034 | 251.389 | 268.091 | 0.040 | 0.036 | 0.116 | 0.640 | 12610327 | 126236 | 32836 | 10.7 | 4924 | 6652 |
| O0-B | jitlink-pages | 251.648 | 251.015 | 307.692 | 0.046 | 0.041 | 0.136 | 0.666 | 60985344 | 173300 | 80064 | 10.7 | 4924 | 6652 |
| O0-C | jitlink | 261.696 | 261.073 | 251.323 | 0.038 | 0.034 | 0.099 | 0.644 | 12610327 | 125792 | 32972 | 10.7 | 4924 | 6652 |
| O0-C | jitlink-pages | 267.643 | 267.058 | 288.786 | 0.043 | 0.039 | 0.120 | 0.638 | 60985344 | 172968 | 80168 | 10.7 | 4924 | 6652 |
| O0-D | jitlink | 125.198 | 124.675 | 249.189 | 0.037 | 0.034 | 0.097 | 0.636 | 12610343 | 120624 | 27776 | 20.2 | 4924 | 6652 |
| O0-D | jitlink-pages | 136.452 | 135.945 | 287.319 | 0.043 | 0.039 | 0.111 | 0.624 | 61001728 | 167756 | 75060 | 20.2 | 4924 | 6652 |
| O2-A | rtdyld | 291.636 | 291.186 | 229.489 | 0.035 | 0.029 | 0.145 | 1.901 | 6958129 | 112672 | 23224 | 11.0 | 4877 | 0 |
| O2-A | jitlink | 812.700 | 812.041 | 252.579 | 0.038 | 0.036 | 0.105 | 0.652 | 6823169 | 121840 | 33868 | 10.9 | 4877 | 5081 |
| O2-A | jitlink-pages | 797.458 | 796.856 | 285.923 | 0.043 | 0.041 | 0.122 | 0.610 | 50978816 | 165016 | 76980 | 10.9 | 4877 | 5081 |
| O2-B | jitlink | 259.454 | 258.858 | 253.429 | 0.038 | 0.036 | 0.103 | 0.591 | 6823169 | 117764 | 29788 | 10.7 | 4877 | 5081 |
| O2-B | jitlink-pages | 250.839 | 250.254 | 285.058 | 0.043 | 0.041 | 0.130 | 0.598 | 50987008 | 161128 | 73000 | 10.7 | 4877 | 5081 |
| O2-C | jitlink | 257.363 | 256.717 | 235.167 | 0.035 | 0.034 | 0.086 | 0.625 | 6818465 | 117276 | 29972 | 10.7 | 4877 | 5081 |
| O2-C | jitlink-pages | 270.275 | 269.644 | 273.715 | 0.041 | 0.040 | 0.109 | 0.626 | 50987008 | 160660 | 73080 | 10.7 | 4877 | 5081 |
| O2-D | jitlink | 130.034 | 129.482 | 236.819 | 0.036 | 0.034 | 0.091 | 0.625 | 6818497 | 112196 | 24752 | 20.2 | 4877 | 5081 |
| O2-D | jitlink-pages | 127.820 | 127.305 | 266.126 | 0.040 | 0.039 | 0.110 | 0.590 | 51003392 | 155356 | 68072 | 20.2 | 4877 | 5081 |

Hello (`/tmp/ecorun/11/s0-link-hello.txt`):

| tag | linker | upfront ms | data ms | unit sum ms | mean | p50 | p99 | max | slab bytes | RSS peak KiB | RSS link KiB | stack KiB | stack maps | eh sections |
|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|
| O0-A | rtdyld | 1.578 | 1.302 | 2.624 | 0.042 | 0.024 | 0.250 | 0.250 | 161042 | 65712 | 2080 | 10.9 | 55 | 0 |
| O0-A | jitlink | 2.388 | 2.052 | 2.523 | 0.040 | 0.031 | 0.148 | 0.148 | 159442 | 64940 | 2492 | 10.9 | 55 | 65 |
| O0-A | jitlink-pages | 1.769 | 1.448 | 2.854 | 0.045 | 0.038 | 0.143 | 0.143 | 638976 | 65544 | 2936 | 10.9 | 55 | 65 |
| O0-B | jitlink | 1.725 | 1.396 | 2.518 | 0.040 | 0.031 | 0.140 | 0.140 | 159442 | 64772 | 2348 | 10.9 | 55 | 65 |
| O0-B | jitlink-pages | 3.243 | 2.718 | 4.004 | 0.064 | 0.037 | 0.263 | 0.263 | 638976 | 65480 | 3008 | 10.9 | 55 | 65 |
| O0-C | jitlink | 1.719 | 1.425 | 2.302 | 0.037 | 0.030 | 0.104 | 0.104 | 159442 | 64976 | 2508 | 10.9 | 55 | 65 |
| O0-C | jitlink-pages | 2.248 | 1.937 | 2.561 | 0.041 | 0.035 | 0.113 | 0.113 | 638976 | 65276 | 2816 | 10.9 | 55 | 65 |
| O0-D | jitlink | 1.846 | 1.504 | 2.290 | 0.036 | 0.030 | 0.105 | 0.105 | 159442 | 64984 | 2500 | 10.9 | 55 | 65 |
| O0-D | jitlink-pages | 1.873 | 1.554 | 2.710 | 0.043 | 0.036 | 0.138 | 0.138 | 638976 | 65192 | 2888 | 10.9 | 55 | 65 |
| O2-A | rtdyld | 2.680 | 2.342 | 2.397 | 0.038 | 0.023 | 0.251 | 0.251 | 89338 | 65476 | 1996 | 10.9 | 55 | 0 |
| O2-A | jitlink | 3.235 | 2.715 | 3.040 | 0.048 | 0.031 | 0.202 | 0.202 | 87842 | 65052 | 2488 | 10.9 | 55 | 56 |
| O2-A | jitlink-pages | 1.765 | 1.447 | 2.703 | 0.043 | 0.038 | 0.139 | 0.139 | 532480 | 65320 | 2916 | 10.9 | 55 | 56 |
| O2-B | jitlink | 1.881 | 1.555 | 2.304 | 0.037 | 0.031 | 0.140 | 0.140 | 87842 | 64872 | 2480 | 10.9 | 55 | 56 |
| O2-B | jitlink-pages | 2.730 | 2.397 | 2.624 | 0.042 | 0.037 | 0.134 | 0.134 | 532480 | 65464 | 2892 | 10.9 | 55 | 56 |
| O2-C | jitlink | 1.752 | 1.446 | 2.152 | 0.034 | 0.029 | 0.100 | 0.100 | 87778 | 64860 | 2492 | 10.9 | 55 | 56 |
| O2-C | jitlink-pages | 1.832 | 1.499 | 2.418 | 0.038 | 0.035 | 0.106 | 0.106 | 532480 | 65460 | 2900 | 10.9 | 55 | 56 |
| O2-D | jitlink | 1.698 | 1.394 | 2.111 | 0.034 | 0.029 | 0.100 | 0.100 | 87778 | 64952 | 2532 | 10.9 | 55 | 56 |
| O2-D | jitlink-pages | 1.718 | 1.416 | 2.519 | 0.040 | 0.035 | 0.107 | 0.107 | 532480 | 65344 | 2908 | 10.9 | 55 | 56 |

Bench, shipped EcoJIT on JITLink (information) (`/tmp/ecorun/11/s0-ecojit.txt`):

| tag | linker | upfront ms | data ms | unit sum ms | mean | p50 | p99 | max | slab bytes | RSS peak KiB | RSS link KiB | stack KiB | stack maps | eh sections |
|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|
| O0-A | jitlink-ecojit | 812.222 | 811.666 | 273.077 | 0.041 | 0.036 | 0.121 | 1.509 | 12610327 | 132644 | 38552 | 11.4 | 4924 | 6652 |
| O0-B | jitlink-ecojit | 261.565 | 260.922 | 275.066 | 0.041 | 0.036 | 0.118 | 1.493 | 12610327 | 126560 | 32452 | 11.2 | 4924 | 6652 |
| O2-A | jitlink-ecojit | 800.067 | 799.454 | 259.089 | 0.039 | 0.037 | 0.110 | 1.467 | 6823169 | 124304 | 35444 | 11.4 | 4877 | 5081 |
| O2-B | jitlink-ecojit | 267.055 | 266.366 | 261.134 | 0.039 | 0.037 | 0.110 | 1.535 | 6823169 | 118260 | 29204 | 11.2 | 4877 | 5081 |

Rule output (`s0-rule.txt`, Bench; `s0-rule-hello.txt`, Hello):

```
assertions: ON
A O0: upfront=FAIL units=pass p99=pass slab=pass rss=pass stack=pass (time x1.15, upfront x2.95, slab x0.99)
A O2: upfront=FAIL units=pass p99=pass slab=pass rss=pass stack=pass (time x1.10, upfront x2.79, slab x0.98)
B O0: upfront=pass units=pass p99=pass slab=pass rss=pass stack=pass (time x1.14, upfront x0.91, slab x0.99)
B O2: upfront=pass units=pass p99=pass slab=pass rss=pass stack=pass (time x1.10, upfront x0.89, slab x0.98)
GO with configuration B

(Hello)
A O0: upfront=FAIL ... (time x0.96, upfront x1.51, slab x0.99)
A O2: upfront=pass ... (time x1.27, upfront x1.21, slab x0.98)
B O0: all pass (time x0.96, upfront x1.09, slab x0.99)
B O2: all pass (time x0.96, upfront x0.70, slab x0.98)
GO with configuration B
```

The shipped `EcoJIT` on JITLink (step 1), run on the same Bench objects (`--via=ecojit`,
`s0-ecojit.txt`), is within 4 % of the measuring engine and gives the same verdict
(`s0-ecojit-rule.txt`: B O0 upfront x0.94, units x1.17; B O2 x0.92, x1.14; A also fails RSS at
-O2 there, x1.10+, which B passes).

Findings beside the rule:

- **The page-granular layout (Design 3) would fail item 4**: 61.0 MB / 51.0 MB of slab against
  RuntimeDyld's packed 12.8 MB / 7.0 MB (x4.8 / x7.3), and RSS x1.47. 05's levers round had
  already measured that one page or more per unit costs about 10 % of run time. The engine's
  JITLink memory manager therefore packs like the RuntimeDyld one (As built 1).
- **Stack**: 10.7-11.4 KiB per link under both linkers (20.2 KiB for D's batch of 5 data slices);
  with `LD_BIND_NOW=1` 10.6 (RuntimeDyld) and 10.2 KiB (JITLink) on WebSocketSmokeTest, so the
  shared 10.9 KiB of the default runs is the dynamic linker's lazy binding. One lookup of all
  859 WebSocketSmokeTest objects (page layout) took 2,601.7 KiB: about 3 KiB per object, Julia's
  recursion, which the engine never does.
- **Packed code allows one graph with code in flight**: `--one-lookup` with the packed layout
  crashed in `applyFixup` (a graph's finalisation sealed a page another graph was still fixing
  up). Serialised one-object links (05) never do this; the data slices hold no code
  (`linkDataObjects` refuses an object with code).
- Information rows of 0.3 (`s0-info.txt`, -O0, configuration A): cap 0 (8,127 units) RuntimeDyld
  unit sum 273.3 ms, JITLink 309.6 ms (x1.13); cap 4,096 (6,522 units) 236.1 against 286.5 ms
  (x1.21); slab and stack as at 1,024. One lookup of all Bench objects (page layout) did not
  complete: an ORC assertion (`Core.cpp:891`, `JITDylib::resolve`: "Symbol not found") in the
  tool's add-everything-then-look-up path; the engine never batches units, so this was not
  pursued. The compiler-sized estimate is `not evaluated` (no compiler input, no long probe).

## Tests

Two suites, beside 05's in `test/jit/`: `JitObjectEvents` (`test/jit/JitObjectEventsTest.cpp`,
step 0.6, either outcome) and `JitLink` (`test/jit/JitLinkTest.cpp`, step 1, GO). Programs are lowered
through 05's engine on small MLIR texts (05's test helpers; a GC module with n functions, a data
module crossing units), unless the row says otherwise. Run: `build/test/test --filter
JitObjectEvents` or `--filter JitLink`, one binary at a time; target `test`.

| test | step | asserts |
|---|---|---|
| `JitObjectEvents/eventsPerObject` | 0.6 (step 1: each linker) | an engine with a recording `JitObjectListener` and a private map runs a GC module of 300 functions with `ECO_JIT_UNIT_MAX_OPS=0`, lazily: one `objectLinked` for `<eco stub object>` (through `announceObject`, before any other), one for the data unit, one per unit linked (start-up, pinned and lowered units), each object name once; `eco_main`'s body address in the events equals `lookupAll`'s; every range and symbol address inside `codeSlabRange()`; a unit with an initialiser has a non-empty `initArray` |
| `JitObjectEvents/beforeLinkReturns` | 0.6 (step 1: each linker) | the same module with two compile threads (`EcoRunner` with the engine's thread count 2) and `--eager` off. The listener takes the slot addresses from the stub object's event (`__eco_slot.` symbols) and, in each unit's `objectLinked`, for each member `n`: loads `__eco_slot.n` with acquire and records whether it already holds `__eco_body.n`'s address (must be never: events precede the slot stores, M33f), and whether the unit's first stack map record is found by `map.lookup()` (must be always: the section is added before the events). No hook in the engine |
| `JitObjectEvents/linkOnOtherThread` | 0.6 (step 1: each linker) | a unit lowered with `lowerUnitModule` on one thread is linked by `linkAndPublish` on another (the test holds the object between them, as 06 does), under `linkMutex_`: the program's result is right, the event arrives on the linking thread, and the unit's stack map record is found |
| `JitObjectEvents/objectTransform` | 0.6 (step 1: each linker) | a counting pass-through transform is called once per linked object (data unit, units; never for the stub block, which is not linked); a transform returning `injected transform error` makes the run fail with that text |
| `JitObjectEvents/noListeners` | 0.6 | an engine without listeners and without a transform links and runs the GC module (05's path unchanged) |
| `JitLink/slabPlacement` | 1 | every symbol and stack map section of every object lies inside `codeSlabRange()`; per object, its span is below its object file's section total plus 4 pages |
| `JitLink/slabMapperUnit` | 1 | `SlabJITLinkMapper` on a 4 MiB slab: two reserves adjacent and page-aligned, `reservationCount() == 2`; an oversize reserve fails with `JIT code slab full`; `initialize` runs a finalize action once, `deinitialize` its deallocation once; `deinitialize` of a never-initialised base increments `abandonedCount()` and runs nothing |
| `JitLink/crossObjectHiddenData` | 1 | the data module through `EcoRunner` with `.linker = JITLink`: the expected return value; at least one unit has an `R_X86_64_PC32` to a data-unit symbol (else "module does not exercise cross-object PC32"); negative control (x86-64 Linux): the same objects in a bare session whose mapper places each reservation 3 GiB above the last fail with `out of range of Delta32` |
| `JitLink/oneGraphPerLink` | 1 | with a counting plugin (`linkPlugins`), every `linkObject` materialises exactly one graph, in lazy and `--eager` mode; a test that links a unit before the data unit gets `LinkRecord::checkComplete`'s or the lookup's error, not a second graph |
| `JitLink/stubCallsRelaxed` | 1 | a unit calling another function `n` (an absolute symbol of the stub block) links, runs, and its call reaches `n`: the disassembled call target (`llvm::MCDisassembler` over the unit's code range) is `n`'s address (relaxed) or a stub of the unit's graph that jumps to it; both pass, the record says which (Design 7, UNVERIFIED item) |
| `JitLink/stackPerLink` | 1 | a unit link run on a thread with a 256 KiB stack succeeds (Design 8) |
| `JitLink/stackMapFromRecord` | 1 | private map: `map.numSections() == engine.stackMapSectionCount()` after a lazy run; each section's first record is found by `map.lookup()` and its bytes lie inside the slab; `.init_array` of a unit with an initialiser survives pruning (its range is in the `JitObject`); after destruction `map.numSections() == 0` |
| `JitLink/publishOrder` | 1 | a `linkPlugins` plugin whose finalize action (pushed after eco's) records `map.numSections()` and `ehFrameRegistrationCounts()`, and a listener records the same in `objectLinked`: in the action the unit's eh-frame is registered and its stack map section is not yet added; in `objectLinked` both are; the order seen is unwind, stack map, events (05 Design 9) |
| `JitLink/failedLinkLeavesNoSection` | 1 | a plugin failing `notifyEmitted` for one unit: the link fails with the injected text (Design 9); that unit's stack map section is not in the map, no event was sent for it, `map.numSections() == engine.stackMapSectionCount()`; the same object linked again with the plugin disarmed succeeds (tracker removed, no `duplicate definition`) |
| `JitLink/badStackMapFailsLink` | 1 | an IR unit with a `.llvm_stackmaps` global whose first byte is 2: `linkObject` fails with `stack map section of` and 04's message; no section added; no event; `ehFrameRegistrationCounts().deregistered` grew by one (the tracker's removal undid the unwind pair) |
| `JitLink/failuresReturn` | 1 | each failure of Design 9 (missing symbol, slab full with `codeSlabBytes = 1 << 20` and `ECO_JIT_UNIT_MAX_OPS=0`, bad stack map) returns an error from `linkObject` within 10 s (a watchdog thread fails the test instead of hanging); the missing-symbol text contains `Symbols not found`; the slab text contains `ECO_RUN_CODE_SLAB_MB` |
| `JitLink/ehFrameClassify` | 1 | hand-built arrays: one CIE + three FDEs + terminator is `Section`; two CIE groups interleaved is `PerFDE`; no terminator or a record past the end is `PerFDE` |
| `JitLink/ehFrameRegisterLookup` | 1 | Linux: after `registerEHFrameSection`, `unw_get_proc_info` at each FDE's `pc_begin + 1` returns that start; after deregistration an error |
| `JitLink/oneEhRegistrationPerObject` | 1 | `ehFrameRegistrationCounts().section + perFDE` grows by exactly the number of objects with an `.eh_frame` (Julia `273b0d0534`) |
| `JitLink/unwindCrossesJit` | 1 | IR `outer` -> `inner` -> host callback in two units; the callback walks with `Elm::StackUnwind::Cursor` in `Walk::Unwinder` mode and sees both JIT return addresses, then the test's frame |
| `JitLink/exceptionCrossesJit` | 1 | IR `jit_outer` (`uwtable`) calls a host function that throws `std::runtime_error("x")`; caught in the test |
| `JitLink/teardownDeregisters` | 1 | after destroying the engine, `unw_get_proc_info` at the old `jit_outer + 1` fails |
| `JitLink/linkPluginsNeedJITLink` | 1 | a factory is called once, before the first link, with a non-null layer; under RuntimeDyld `create` fails with `linkPlugins needs the JITLink linker` |
| `JitLink/debugPluginNoHang` | 1 | Linux: `linkPlugins` with `llvm::orc::ELFDebugObjectPlugin` (the plugin that blocks on its own allocation); a lazy run of the GC module finishes within 30 s under a watchdog. It documents that the synchronous mapper does not deadlock; 15 does not ship this plugin (requirement) |
| `JitLink/linkerSelection` | 1 | `parseJITLinker("rtdyld")`, `("jitlink")`; `("x")` fails naming `ECO_JIT_LINKER`; `selectJITLinker(JITLink)` is an error on Windows; `defaultJITLinker()` matches the platform default of steps 5-7 |
| `JitLink/appleUnwindApi` | 6 | macOS: `__unw_add_find_dynamic_unwind_sections` found by `dlsym` |
| `JitLink/farCallThroughStub` | 6 | macOS (runs on Linux too): two units forced more than 128 MiB apart in the slab (a test-only filler reservation), one calls the other: the program returns the expected value |

Kept green (step 0 on RuntimeDyld; from step 2 on both linkers until step 7): 05's suites
(`JitObjects`, `JitStub`, `JitLazy`, `UnitScheduler`, ...), 08's suites, the codegen suites, the JIT E2E suites (lazy and `--eager`), `build/test/stress-test` and its
tiny-nursery run, `run-eco-run-tests`, `run-jit-run-e2e-quick`, `run-jit-run-e2e` with 10's legs
(on the user's go).

## Acceptance criteria

Either outcome:

- [ ] Step 0 record in this plan: assertion mode, `nproc`, input, 05's cap and unit statistics,
      every row, the rule's verdict (`GO with configuration <X>`, `NO-GO` or `not evaluated`).
- [ ] `eco-jit-link-bench emit` and `link` work as 0.1 states; `s0-1-absent.txt` holds `0`.
- [ ] `build/test/test --filter JitObjectEvents` passes; `s0-1-jitlazy.txt` and 0.7's logs have
      05's totals and no `FAIL` (`prepareLoweringModule` changed nothing).
- [ ] Step 8 front matter and index row; `/work/commit.txt` without attribution trailers.

GO only:

- [ ] `--filter JitLink` and `--filter JitObjectEvents` (both linkers) pass on Linux, and on macOS
      after step 6; the bogus-linker check fails as stated; `s1-verify.txt` shows 08's
      `JitCode` registration in `LazyEngine`, the callers holding `linkMutex_` and
      `removeSections` before the LLJIT's destruction.
- [ ] Step 2: under `ECO_JIT_LINKER=jitlink`, `build/test/test` (lazy and `ECO_JIT_EAGER=1`),
      the `ECO_JIT_UNIT_MAX_OPS=0` leg with `ECO_GC_WALK_CHECK=1`, `stress-test` (both heaps),
      `run-eco-run-tests`, `run-jit-run-e2e-quick` have RuntimeDyld's totals; the late-failure
      fixture ends with status 125 and one `eco-run: ` line, lazy and eager;
      `s2-walkcheck-count.txt` is `0`; the no-`parse` grep is empty. On the user's go: `run-jit-run-e2e` with 10's legs, and `full`.
- [ ] Step 3 PASS, or `not evaluated` without a bootstrap and the plan `partial`.
- [ ] Step 4's line printed by the user, or owed.
- [ ] Linux default JITLink (step 5); Apple default after step 6, or owed.
- [ ] Step 7's criteria met before any deletion; Windows still builds on RuntimeDyld.
- [ ] The CGEN_105 row has 6 fields.

## Invariants and documentation

Constraining rows: HEAP_020 (roots from LLVM stack maps); HEAP_098; HEAP_100
`StackMapSections` (04's host contract items 1-5: Design 4); HEAP_101 `JitFrameWalk` (08);
HEAP_102 `JitLazyResolve` (05: M33d-f; Designs 1 and 8 keep its order); CGEN_073 (frame
pointers); CGEN_102 `JitSymbolResolution` (03); CGEN_103 `ObjectFlavour` (05; step 7 drops its
`dwarfUnwindAlways` clause); CGEN_106 `JitLazyUnits` (05: the data unit linked first, the stub
block's absolute symbols, Design 7); REP_* unchanged.

Row to add on GO only (M1; six fields, no `;` inside a field):

```
CGEN_105;MLIR_Codegen;JitLinkLayer;enforced;JITLINK LAYER (added via plans/eco-run-jit-11-jitlink.md). When EcoJIT links with JITLink (ECO_JIT_LINKER, the default on Linux and, after a Mac run, on macOS) it implements the lazy engine's linkObject unchanged but for the link itself: each object (the data unit, a start-up, pinned or lazy unit, never the stub block, which is bytes with absolute symbols) is linked by one EcoJIT linkObject call made while the caller holds the engine's link lock, under a ResourceTracker of its own, with one lookup of its anchors on the calling thread (InPlaceTaskDispatcher), never a batch of objects in one lookup, so a link's stack use is bounded and no other thread's unit is linked inside it, and a link materialises exactly one graph. Every allocation comes from the engine's one code slab (SlabJITLinkMapper over eco::jit::CodeSlab under MapperJITLinkMemoryManager with page granularity: one reservation per object with its stubs and GOT), so PC32 references from units to the data unit and calls to stubs reach, and each allocation is finalised alone and synchronously. Inside the lookup the mapper makes final protections and the instruction cache coherent and then runs eco's eh-frame registration action (Linux: eco_jit_register_eh_frame_section calling LLVM libunwind __unw_add_dynamic_eh_frame_section or per FDE, never LLVM's stock registrar), and LinkRecordPlugin records the object's sections, symbols and .init_array range (keeping .llvm_stackmaps and .init_array alive through pruning). After the lookup returns linkObject adds the stack map section to Elm::StackMap (borrowed slab bytes) and then calls the JitObjectListener objectLinked listeners, all before the lazy engine writes any slot of the unit (M33f). Any failure before the section is added removes the tracker, which undoes the eh-frame registration and gives the memory back with no section and no event. EcoJIT teardown removes every stack map section before it destroys the JIT and its reservations. The engine uses the inactive platform (no stock eh-frame plugin, no initializers: the lazy engine runs .init_array itself);runtime/src/jit/EcoJITLink.cpp, runtime/src/jit/EcoJIT.cpp, test/jit/JitLinkTest.cpp
```

## Risks and fallbacks

| risk | how it shows | what to do |
|---|---|---|
| The LLVM rebuild of M31 U4 has not happened | `assertions=ON` in step 0's rows; the data unit's link quadratic in its globals (spike 3) | measure all of A-D (0.3); a NO-GO on `ON` is re-measured on the rebuilt LLVM before it stands |
| Page-granular reservations waste slab with tiny units | rule item 4; `slab_bytes` per unit in the record | spike 3 shows JITLink below RuntimeDyld per object; if not, a packing mapper is a later plan (Julia's history says it is hard: `6fa0e756d1`-`987e0f531b`) |
| A batch of objects in one lookup (a future change to `--eager` or the cache) | stack overflow on a compile thread; `JitLink/oneGraphPerLink` fails | keep one object per `linkObject` (CGEN_105) |
| 05's compile threads lose their explicit 8 MiB stack (a later change) | step 4 crashes in lowering or linking | restore it (05 Design 12; report to the master) |
| JITLink handles a call to an absolute symbol differently from one to a defined symbol (Design 7 UNVERIFIED) | step 0.1's first unit link fails, or `JitLink/stubCallsRelaxed` shows a stub per call | a stub per call is correct and costs one jump (measured in step 0's numbers); a link failure goes to the master: 05 would define the stubs in a small linked object again (the old stub object, split) |
| `ELFDebugObjectPlugin` or a batching mapper added later | a hang at the first link with the debugger gate on | `JitLink/debugPluginNoHang`; 15 uses Julia's direct registration |
| `UnwindInfoRegistrationPlugin` fails on the Mac | step 6 items 1, 2, 4 | Design 5's fallback |
| JITLink rejects a relocation in some program | link error, M33g status 125 naming it | the parity gate finds it; change 05's flavour or patch eco's LLVM |
| Hardened Runtime on macOS | `mprotect` to RX fails | `MAP_JIT` in 05's slab, `pthread_jit_write_protect_np` around writes, the `allow-jit` entitlement |
| Two libunwind copies in the musl image | step 4 fails | link only LLVM's `libunwind.a` (15) |
| The bench's JITLink engine differs from `EcoJIT`'s | step 3's `JIT link (JITLink)` sub-phase far from step 0's per-unit numbers | both use the same `EcoJITLink.cpp`; a difference above 1.5x goes to the master before step 5 |
| No bootstrap | 0.2 | step 0 `not evaluated`; 0.6 lands; the plan stays `partial` |

## Contract changes

1. **M33f's order on JITLink.** Under JITLink the instruction cache is made coherent by the memory
   mapper together with the final protections, before the unwind registration, and both precede
   the stack map section (05 Design 9 already adds the section after the lookup). The contract's
   requirement "coherent before the slots are written" holds; nothing can reach the code before
   the slots, so the order inside the link is not observable. 04's contract change 4 asks the index
   to list the stack map and the unwind data as unordered; this plan asks the same for the cache.
2. **Links are serialised** and **one object per lookup, also in `--eager`**: accepted in M34 and
   written into 05 (Design 9: callers hold `linkMutex_`). No change left.
3. **A failed link leaves nothing behind**: under JITLink a failure after finalisation gives the
   range back to the slab's free list through `ResourceTracker::remove()`; 04's item 3 allows it
   because no section was added. No contract text changes; stated here because the earlier text of
   this plan said failed ranges were never reused.

Requirements on plans that land after this one (M29):

- **12:** uses `EcoJITOptions::linker`, `EcoJIT::linker()`, `selectJITLinker`, `ECO_JIT_LINKER`,
  and composes its TLS rewrite into `objectTransform_` (step 0.6); exists only on GO.
- **13:** keys `ECO_JIT_LINKER` and the linker `selectJITLinker` returns (`rtdyld` on NO-GO);
  with configuration B-D, the data-unit slices and `functionSections` reach its key through 05's
  lowering options; a cached unit is linked by the same `linkObject` call, one object per call,
  under `linkMutex_`; warm-hit numbers state the assertion mode.
- **14:** any re-lowering of a unit on the same slots links through `linkObject` (one object, the
  link lock, the same record and section); no reservation of its own.
- **15:** perf map and crash-report code map through 05's `objectListeners` (`objectLinked`,
  both outcomes, both linkers; no removal event); jitdump and debugger registration through
  `linkPlugins` under JITLink only (GO; ask `selectJITLinker` first); debugger registration
  behind its gate (`ECO_RUN_DEBUGGER`), off by default, and **not** through
  `ELFDebugObjectPlugin` (it allocates its copies in the code slab, against M24, and blocks the
  link thread on its own allocation, `ELFDebugObjectPlugin.cpp:245-247`, `:346-356`): register a
  patched copy outside the slab with `llvm_orc_registerJITLoaderGDBAllocAction`, as Julia
  `8568afad4b` does; plugin factories do their lookups at creation, never inside a link (Julia
  `4acab830b6`); `eco-run --help` lists `ECO_JIT_LINKER` (GO); the musl bundle links one
  libunwind; its `eco-run: JIT code slab: ...` line (15 step 6) goes beside this plan's
  `eco-run: JIT linker: ...` line.
- **06** (lands before this plan): nothing beyond its own text; `linkObject` accepts an object
  lowered on another thread (Design 8, test `JitObjectEvents/linkOnOtherThread`).

## As built (2026-12-17)

Implemented on `devbox-i5-12600h` (12 cores), `build` preset, LLVM assertions ON. Evidence in
`/tmp/ecorun/11/`. Step 0 decided **GO with configuration B, provisional** (Step 0 record); steps
0.1-0.7, 1, 2 and 5 are done, 4 is written for the user's Docker build, 3, 6 and 7 are owed.

### Deviations from the text above

1. **The JITLink memory manager packs; it is not Design 3's page mapper.** 05's levers round
   replaced `CodeSlab::mapper()` by a packed two-ended slab (code from the bottom, data from the
   top) and requires 11 to keep it (05 "Requirements on later plans"). Design 3's layout, one
   page-aligned reservation per object, was measured too (`jitlink-pages`): it fails item 4 by
   x4.8 / x7.3 (slab) and x1.47 (RSS). So `makeSlabJITLinkMemoryManager(slab, SlabLayout, LinkRecord *)`
   is a `JITLinkMemoryManager` (not a `MemoryMapper`): `BasicLayout` segments go to
   `CodeSlab::allocateCode` (executable) or `allocateData` (the rest); finalisation seals the code
   with `CodeSlab::sealCode` (read-execute, instruction cache coherent), leaves data read-write as
   the RuntimeDyld manager does (05 review F6), then runs the allocation actions; an abandoned
   allocation fills its code with `int3` and reseals it (05 review F1's property: the tests
   `JitObjects: a failed link keeps earlier code executable` and `... relinks after a failed link`
   pass under JITLink); deallocation runs the deallocation actions and gives no memory back (the
   slab never frees). `SlabLayout::Pages` is the measuring tool's information row only. There is
   no `SlabJITLinkMapper`, `reservationCount` or `abandonedCount`. `linkObject` calls
   `CodeSlab::prepareLink`/`endLink` around a JITLink link exactly as around a RuntimeDyld one.
   Consequence (CGEN_105): **two graphs with code must never be in flight at once**, since one
   graph's finalisation seals pages another may still be fixing up; `--one-lookup` with the packed
   layout crashed in `applyFixup` and the tool now refuses it.
2. **The data unit's slices are one link of several graphs.** Configuration B slices the data unit
   into objects of at most 2,000 globals that refer to each other's globals, so linking them one by
   one fails with `Symbols not found` (a slice looked up before the slice defining its targets).
   `EcoJIT::linkDataObjects` adds every slice under one tracker and makes one lookup of every
   global they define: one link of several graphs (`LinkRecord::checkComplete(n)`), refused for an
   object with code (deviation 1's hazard). Under JITLink `objectLoweringOptionsFor` sets
   `ObjectLoweringOptions::dataSliceGlobals = kJITLinkDataSliceGlobals` (2000), the engine's
   `produceDataSlices` lowers the slices (`eco-data.<k>`; slice 0 is `LoweredUnit::object`, the
   others `LoweredUnit::moreObjects`), and `linkAndPublish` links them with `linkDataObjects`; each
   slice is its own listener event and unit-log object row. `buildDataUnitModuleFor` and
   `LazyEngine::buildDataUnitModule` gained `(maxGlobalsPerObject, part)` (0: the whole unit); a
   slice keeps its run of definitions and turns the others it references into hidden
   declarations. On Bench the 3 slices link in one batch with 10.7 KiB of stack (D's 5: 20.2 KiB).
   Every unit is still one object per link.
3. **`LinkRecord` is per graph** (`LinkRecord::Graph {name, record, symbols}`) for the batch; the
   memory manager marks a graph finalised (by its name), and `linkObject` sets
   `ObjectRecord::unwindRegistered` from `ehFrameRegistrationCounts()` (an object with `.eh_frame`
   whose registration count did not grow fails the link, as under RuntimeDyld).
4. **Configurations C and D need `functionSections`:** `EcoObjectCodegenOptions::functionSections`
   and `ObjectLoweringOptions::functionSections` (default true; AOT objects unchanged, hashes below).
   Only `eco-jit-link-bench --function-sections=0` turns it off.
5. **Steps 2 and 5 are one run.** `defaultJITLinker()` returns `JITLink` on Linux x86-64 from this
   change on; the step 2 list was run once with the new default (the same engine as
   `ECO_JIT_LINKER=jitlink`), and the RuntimeDyld legs (`ECO_JIT_LINKER=rtdyld`) keep the old
   linker green until step 7. Step 5's precondition holds by the plan's own clause: step 3 is `not
   evaluated` (no bootstrap) and step 4 is owed.
6. **Calls between units are slot loads, not `PLT32` to stubs** (05's lever 1), so Design 7's first
   row no longer occurs in eco objects. `JitLink/stubCallsRelaxed` links a direct call to an
   absolute symbol in the slab: JITLink relaxes it to a direct `call` (printed `relaxed`).
   Runtime calls go through the GOT (`nonlazybind`, 05's lever 3); the slab is not within 2 GiB of
   the executable, so they are not relaxed: 05's "about 1 %" for direct runtime calls is not
   gained by JITLink alone.
7. **Tests, as built** (`test/jit/JitLinkTest.cpp`, 19 cases; `JitObjectEventsTest.cpp`, 5 cases,
   the first four run once per linker): `slabMapperUnit` checks the packed manager through an
   engine on a 4 MiB slab (two units' code adjacent, data from the top, `JIT code slab full`
   naming `ECO_RUN_CODE_SLAB_MB`, one finalize and one deallocation action per graph);
   `ehFrameRegisterLookup` and `teardownDeregisters` are one case, as are `unwindCrossesJit` and
   `exceptionCrossesJit`, which walk with the public libunwind (`unw_step`), not
   `Elm::StackUnwind::Cursor`; `crossObjectHiddenData`'s negative control is a bare session whose
   memory manager places graphs 3 GiB apart; `debugPluginNoHang` asserts only that the run ends
   within 30 s (the plugin's own outcome is printed); `farCallThroughStub` runs on Linux with a
   130 MiB sealed filler; `appleUnwindApi` is not written (step 6, a Mac). The event tests accept
   the data unit as `eco-data` or `eco-data.<k>`. `test` links `LLVMOrcDebugging` for
   `ELFDebugObjectPlugin`.
8. **macOS keeps RuntimeDyld:** Design 5's Apple branch (`UnwindInfoRegistrationPlugin`) is not
   written; `selectJITLinker` refuses `jitlink` there with a message naming step 6, and
   `addEcoLinkPlugins` is Linux only. Windows refuses `jitlink` as designed.
9. **The bench tool** (`runtime/src/jit/eco_jit_link_bench.cpp`) is built from `EcoProgramLoader`
   (which now holds `EcoJITLink.cpp`, `LLVMJITLink` and `eco::llvm_libunwind`), and gained
   `--memory=packed|pages`, `--via=bench|ecojit` (the shipped `EcoJIT` on JITLink) and the batch
   link of `--split-data` slices. `emit` sets `dataSliceGlobals = 0` and slices itself.
10. **`EcoRunner::Options() = default;` is gone** (designated initialisers); `Options::linker` added.
11. **`eco-run --verbose` prints `eco-run: JIT linker: <rtdyld|jitlink>`** after the speculation
    line; `run-eco-run-tests`' `verbose` case now also requires it (a stronger check, not a
    weaker one). A bad `ECO_JIT_LINKER` fails `loadProgram` before any work (stage `pipeline`):
    `eco-run: lowering failed: ECO_JIT_LINKER is 'bogus'; expected 'rtdyld' or 'jitlink'`, 125
    (`s1-bogus.txt`).
12. **`0.1`'s `nm` absence check does not apply on GO** (JITLink is product code now).

### Gates (2026-12-17, each once, `/tmp/ecorun/11/legs.log`, logs in `/tmp/ecorun/11/legs/`)

Default linker JITLink (steps 2 and 5): `test --filter elm` 1935/1935; `ECO_GC_WALK_CHECK=1`
1935/1935; `ECO_JIT_EAGER=1` 1935/1935; `ECO_JIT_UNIT_MAX_OPS=0 ECO_GC_WALK_CHECK=1` 1935/1935;
`stress-test -n 10` 115/115, tiny nursery 115/115; codegen 527/527 (also `ECO_JIT_EAGER=1`);
`eco-` 670/670; port 38/38; `--filter Jit` 59/59 (35 before + JitObjectEvents 5 + JitLink 19);
Unit 46/46 and StackMap 50/50 (one new JitLink case each matches the filter); StackUnwind
14/14; StackWalkCheck 6/6; EcoRunLaunch 18/18; the late-failure fixture under `eco-run` lazy and
`--eager`: status 125, one `eco-run: ` line each; `eco-run --verbose`: `eco-run: JIT linker:
jitlink`; `run-eco-run-tests` 68/68; `run-eco-run-front-tests` 11/11; `run-eco-run-controls` 9/9;
`TEST_FILTER=eco-divergence/ run-jit-run-e2e-quick` 6/6; `jit-scheduler-tsan` ok, 0 warnings;
`check-jit-symbols` 0 shadowed (ecoc, test, stress-test, eco-run), 16 intrinsics probed;
`check-private-unwind` ok; TLA canary rc 0; kernel licence check rc 0; AOT objects of Bench and
HttpEcho (open, closed, -O0, -O2, unsplit, owners) hash-identical to 09's; no stack map `parse`
in the JIT (`s2-noparse.txt` empty). RuntimeDyld (`ECO_JIT_LINKER=rtdyld`): elm 1935/1935, Jit
59/59, stress 115/115. Not run (the user's go): `full`, Gate B2 (`run-jit-run-e2e` and its legs),
the whole quick leg, `run-aot-e2e`, a bootstrap.

### Contract changes (for the index)

- 3.1.5: the one exception to "one object per lookup": the data unit's slices under JITLink
  (written into the index).
- M33f under JITLink: code sealed (read-execute, instruction cache coherent) inside the memory
  manager's finalisation, then the unwind registration action, then after the lookup the stack
  map section, the listeners, the slots (`JitLink/publishOrder` checks unwind, then stack map,
  then events). This is contract change 1 above.

### 11 review fixes (2026-12-17, carried out by sub-plan 12)

An independent review of this plan's JITLink code (`/tmp/ecorun/11-review/REVIEW.md`, L1-L11) was
taken into sub-plan 12 by the master. Each finding was checked against the code first; it held as
described. Failing tests came first for L1, L2, L4 (`/tmp/ecorun/12/rv/prefix-tests.txt`,
`prefix-prioritisedInitArray.txt`: built with the three fixes reverted): `initSectionKeepsCodeRunning`
ended its child by SIGSEGV, `twoCodeGraphsRefused` saw the second code graph allocated, and
`prioritisedInitArrayRefused` saw the object link. All pass after the fixes
(`/tmp/ecorun/12/rv/fixed-tests.txt`, `JitLink` 31/31).

1. **L1 (fixed):** `linkObject` refuses `.ctors`, `.preinit_array` and `__mod_init_func` before
   `prepareLink`, so no return lies between `prepareLink` and `endLink`. Test
   `JitLink/initSectionKeepsCodeRunning`: a unit whose code ends inside a page, then an object with
   `.ctors` and one with `.preinit_array` refused, then the unit still runs.
2. **L2 (fixed):** the slab memory manager counts allocations with code between `allocate` and
   `finalize`/`abandon` and fails a second one: `graph <g>: another graph with code is still being
   linked (two graphs with code in flight, CGEN_105)`. Test `JitLink/twoCodeGraphsRefused` (two
   hand-built link graphs on the manager directly; the next graph is accepted after finalize and
   after abandon).
3. **L3 (fixed):** `LoadOptions::dataSliceGlobals` (C++ only, `std::optional<unsigned>`; empty:
   `kJITLinkDataSliceGlobals`; 0 or a value under RuntimeDyld fails the load) sets the slicing.
   Tests: `JitLink/dataSlicesCrossRefs` (slices referring to each other, both input orders),
   `dataSliceFailureLeavesNothing` (a missing global: error, no event, nothing defined, the good
   slices relink), `dataSliceRefusals` (a slice with code, a slice with a stack map section, a slice
   that defines nothing), `lazyDataSlices` (a lazy run with one global per slice: the program's
   result, one event and one `objects.csv` row with its own hash per slice; the RuntimeDyld
   refusal). `JitObjectEvents`' `data == 1` stays right (default slicing), unchanged.
4. **L4 (fixed):** `refusedInitSection` refuses `.init_array.<n>` (and `.preinit_array.<n>`): the
   engine runs only `.init_array`. Test `JitLink/prioritisedInitArrayRefused`.
5. **L5, L6 (recorded for step 6):** comments at the section-name sites in `EcoJIT.cpp`
   (`isStackMapSection`, the `.eh_frame` test, `.init_array`) and at the process-wide unwind
   counters. Requirements for step 6 below.
6. **L7 (fixed):** `linkDataObjects` returns the slices (and sends their events) in input order;
   the unit log pairs each `objects.csv` row with the hash of the object of that name.
7. **L8 (made impossible):** `linkDataObjects` refuses a data object whose graph holds a stack map
   section before anything is published (`<name>: a data object holds a stack map section`).
8. **L9 (fixed):** the number of slices comes from the definitions the slicer indexes (the clone,
   `buildDataUnitModuleFor(..., definitions)`), and `linkDataObjects` leaves out an object that
   defines no global (as `linkObject` does) instead of failing with "n of them were not linked".
9. **L10 (test):** `JitLink/managerExhaustion`: on a 1 MiB slab, a graph whose code fits and whose
   data does not fails in the manager naming `ECO_RUN_CODE_SLAB_MB`; its placed code is all `int3`;
   earlier code still runs; the next code graph is accepted.
10. **L11:** `debugPluginNoHang` now requires the run's result (20). `oneEhRegistrationPerObject`
    is not strengthened: the layer exposes no plugin list, and interposing `__register_frame` in
    the test binary is not cheap; the property still rests on the custom layer creator.

Requirements for step 6 (macOS on JITLink), from L5 and L6:
- Share one `isStackMapSection` and one init-array predicate between `EcoJIT.cpp` and
  `EcoJITLink.cpp`, matching JITLink's Mach-O names (`__LLVM_STACKMAPS,__llvm_stackmaps`,
  `__TEXT,__eh_frame`, `__DATA,__mod_init_func`); unit-test them; check `stackMapSectionCount()`
  against the linked units.
- Record unwind registration per link (in the `LinkRecord` graph, from the registration action),
  not by comparing process-wide counters, before two engines can link concurrently.

Re-run once after the fixes (`/tmp/ecorun/12/legs-rv.log`): `Jit` 71/71 (63 + the 8 new JitLink
cases), `Tls` 29/29, `Unit` 46/46, `StackMap` 50/50, codegen 527/527, elm 1935/1935 and with
`ECO_JIT_LINKER=rtdyld` 1935/1935, stress 115/115 and tiny nursery 115/115, `run-eco-run-tests`
68/68, `run-eco-run-controls` 9/9 (rc 0), TSan scheduler driver `ok`; AOT objects hash-identical.

### Requirements on later plans, as built

- **12:** compose the TLS rewrite into `EcoJITOptions::objectTransform`; `linkObject` and
  `linkDataObjects` apply it to every object (the data slices have no TLS reference). JITLink is
  the default on Linux x86-64, so 12's chain condition 1 holds, provisionally (Step 0 record).
- **13:** key `ECO_JIT_LINKER` (the linker `selectJITLinker` returns) and
  `ObjectLoweringOptions::{dataSliceGlobals, functionSections}`; under JITLink the data unit is
  several objects (`LoweredUnit::object` plus `moreObjects`), cached and linked together
  (`linkDataObjects`).
- **15:** plugins through `EcoJITOptions::linkPlugins` (JITLink only); `JitLink/debugPluginNoHang`
  shows `ELFDebugObjectPlugin` does not hang on the synchronous packed manager, but its copies would
  go into the slab, so 15's own registration stands as planned.

## Open questions for the master

None. (Closed: 05's names, M35k, mapped in "Depends on"; serialised links, one object per lookup
and the compile threads' 8 MiB stacks are 05's text, Designs 9 and 14.)
