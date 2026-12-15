---
status: not-started
updated: 2026-12-15
---

# `eco run` JIT 09: RuntimeDyld to JITLink, measured first

Part of the series indexed in `plans/eco-run-jit.md`. The round contract
`CONTRACT-LAZY.md` (master, 2026-12-15) is authoritative where the index differs. Rulings applied:
M1 (invariant CGEN_105 `JitLinkLayer`), M2 (07's stack map API), M3 (correctness never depends on
placement), M8, M12, M19 (one code slab), M20/M27 (14's walk and bound A2), M21/M28 (JITLink on
measurement; nothing dormant on NO-GO; the linker-neutral listener types land here), M22, M23
(`ECO_JIT_LINKER`), M29 (edits to earlier plans' code are steps of this plan), M31 U2 and U4
(Windows enabled and unverified; step 0 on the LLVM rebuilt without assertions, the mitigations
only if the plain configuration fails), M32 and M33a-k (the lazy engine).

**Changes in the lazy rewrite.** The workload is no longer a few large partition objects linked
once before `main`. It is the lazy engine of 08: a stub object and a data unit linked up front,
then many small **unit** objects, each linked into the running session on its own, from a
compile thread, while the mutator is parked in the resolver (M33d-f). Step 0 therefore measures
per-unit link + load time, memory and stack under both linkers on 08's real unit plan, and the
GO rule is re-based on per-unit totals, the tail of the per-unit time, the up-front links and slab
memory. The JITLink layer implements 08's per-object link call, publishes through allocation
actions in M33f's order, and serialises links. Julia's JITLink lessons are checked one by one
(Current state, "Julia"). The old partition-count matrix, the `eco-native-lower-check` flags and
the review disposition of the eager design are gone.

**Measured first.** Step 0 measures with a standalone tool that no shipped binary contains. Its
rule decides GO or NO-GO.

| outcome | steps that run | what is in the product afterwards |
|---|---|---|
| either | step 0 (measurement; 0.6: the linker-neutral object events on RuntimeDyld), step 8 (record), step 9 (commit text) | `EcoJITTypes.h` (`JitSymbol`, `JitObject`, `JitObjectListener`), `EcoJITOptions::{objectTransform, objectListeners}` and their RuntimeDyld feed; the non-shipped `eco-jit-link-bench` |
| GO | also steps 1-7 | JITLink behind `EcoJIT` |
| NO-GO | nothing else | no JITLink code in `EcoJIT`, `EcoProgramLoader`, `eco-run`, `eco`, `ecoc`, `test` or `stress-test`; the series ships on RuntimeDyld (08's engine) and 10 is NO-GO |

## Goal

On either outcome: the step 0 record (numbers and verdict) in this plan, and linker-neutral object
load and removal events (`JitObjectListener`) fed by 08's RuntimeDyld engine for every object it
links (stub object, data unit, each unit), for 13's perf map and crash-report code map.

With GO, in addition:

- `EcoJIT` (08) links every object with **JITLink** (`llvm::orc::ObjectLinkingLayer`) on Linux
  (glibc and static musl) and, after a Mac run, on macOS arm64. Windows stays on RuntimeDyld.
- It implements 08's per-object link call with the same meaning: one object, one lookup, return
  after the object is linked, relocated and registered, never removed while the guest runs.
- Every byte JITLink allocates (code, data, stack maps, JITLink's own stubs and GOT entries) comes
  from 08's code slab (M19), through a `MemoryMapper` over `eco::jit::CodeSlab`.
- M33f's publish order is kept by allocation actions run inside JITLink's finalisation: stack map
  section added (07's `addSection`), unwind data registered, tooling events delivered, all before
  the link call returns; the instruction cache is made coherent by the memory mapper; 08 then
  writes the slots.
- A failing link reaches M33g (one `eco-run: ` line, status 125), never an assertion of ours or
  a hang.
- `ECO_JIT_LINKER=rtdyld|jitlink` selects the linker (M23: part of 11's key). After the gates the
  default becomes `jitlink` on Linux, and on macOS after the Mac step; the POSIX RuntimeDyld code
  is then deleted.

Non-goals: TLS in JIT code (10); tiering and speculative lowering (12, M33k); perf, jitdump,
debugger and crash-map plugins (13; this plan gives the hooks and the gate test); Windows on
JITLink; the GC walk's FDE cost (14).

## Depends on / provides

### Used from earlier sub-plans

08 is being rewritten in this round; its names below come from the contract (section 3) where it
fixes them, else from the pre-round 08 where the contract keeps the thing (M19's slab), else they
are **assumed** (marked "A"). At step 0 the implementer replaces each assumed name by 08's real
one; the required meaning is stated with it, and nothing else of this plan changes.

| from | interface | use here |
|---|---|---|
| contract 3.4 | public name `n` (a stub in the stub object), `__eco_body.n`, `__eco_slot.n`, `eco_jit_resolve`, `eco_main`, `__eco_init_globals` | Design 7; the anchors of each link |
| contract 3.1, 3.3, M33h, M33i | the up-front order: stub object, data unit, then the units of `__eco_init_globals` and `eco_main`; the static unit plan; `ECO_JIT_UNIT_MAX_OPS`; `--eager`/`ECO_JIT_EAGER`; `--jit-threads`; `EcoRunner::Options::eager` | step 0's workload; step 2's legs |
| contract 3.5, M33d, M33e, M33f, M33g | linking and publishing on a compile thread while the mutator is parked; the publish order; status 125 on a failure after the guest started | Designs 1, 8, 9 |
| 08 (M19) | `eco::jit::CodeSlab` (`create`, `mapper()` = a `SectionMemoryManager::MemoryMapper` over the slab, `range()`, `usedBytes()`, `exhaustedMessage()`), `kDefaultCodeSlabBytes`, `ECO_RUN_CODE_SLAB_MB` | Design 3, the bench tool |
| 08 | `EcoJITOptions { codeSlabBytes, stackMap }`, `EcoJIT::create(const EcoJITOptions &)`, `stackMapSectionCount()`, `codeSlabRange()` | Design 2 |
| 08 (A) | `llvm::Expected<std::vector<uint64_t>> EcoJIT::linkObject(std::unique_ptr<llvm::MemoryBuffer> object, llvm::ArrayRef<std::string> anchors)`: adds one object, materialises it with one lookup of `anchors` (`MatchAllSymbols`), returns their addresses after the object is relocated and its stack map section and unwind data are registered; callable from compile threads; nothing is ever removed | the seam JITLink implements (Design 1) |
| 08 (A) | the slot stores and the release of the mutator, done by 08's engine after `linkObject` returns | Design 1 (M33f's last two steps stay 08's) |
| 08 (A) | the functions 08's engine calls for contract 3.1 steps 1-3 and 3.2: prepare the program (parse, pipeline, unit plan, program index), build the stub object, lower the data unit, lower one unit to an object at a level; and the unit plan's list (per unit: index, member count, op count, the anchor names of its bodies, whether it is a start-up unit) | the bench tool's `emit` (step 0.1) |
| 08 | library `EcoProgramLoader` (`runtime/src/codegen/CMakeLists.txt`), `EcoRunner::Options` | step 1 |
| 07 | `SectionId addSection(const uint8_t *, size_t, Ownership, uint64_t loadBase = 0, std::string *error = nullptr)`, `removeSection`, `numSections`, items 1-4 of HEAP_100; `addSection` never waits for a thread outside a `lookup()` (pre-round 07, "Publishing, grace period": the grace step waits on `entering`, which covers three instructions of a lookup) | Design 4; Design 8 (no wait on the parked mutator). **UNVERIFIED** against 07's amended text; step 1 re-reads it |
| 04 | the empty process-symbols library, session-error capture, `eco::registerRuntimeSymbols(EcoJIT &)`, `eco::jit::SymbolEntry`, `kArchiveSymbols`, `kLibcSymbols` (`runtime/src/codegen/JitSymbolTable.h`), `eco_jit_resolve` in the table (contract row 04) | unchanged on the JITLink branch; the bench tool defines the same table |
| 14 | `Elm::StackUnwind::JitCode` registry; the slab is registered once at engine creation (contract row 14); `ECO_GC_WALK_CHECK=1`; the `Stack walk (HEAP_101):` block; bound A2 | Design 2 (no per-object registration); steps 2-4 |
| 01 | measure-once rules; `llvm-config --assertion-mode` and `nproc` in every row; the long probe's count of units lowered | step 0 |
| 06 | `run-jit-run-e2e-quick`, `run-jit-run-e2e` and its legs (lazy, `--eager`, smallest unit, GC pressure), `ECO_RUN_EXTRA_FLAGS` | step 2 |
| 03 | `eco-run`, `--verbose`, `--report-lowering`, `test/eco-run/run-eco-run-tests.sh` (`run-eco-run-tests`), the static musl Docker smoke | steps 1-5 |

### Provided to later sub-plans

| name | kind | file | lands | for |
|---|---|---|---|---|
| `eco::jit::JitSymbol`, `JitObject`, `JitObjectListener` | types | new `runtime/src/jit/EcoJITTypes.h` (LLVM-free) | step 0.6 | 13, 11 |
| `EcoJITOptions::objectListeners`, `EcoJITOptions::objectTransform` (`eco::jit::ObjectTransform`) | fields, every linker | `runtime/src/jit/EcoJIT.h` | step 0.6 | 13, 11, 10 |
| `enum class eco::jit::JITLinkerKind { RuntimeDyld, JITLink }` | type | `EcoJITTypes.h` | step 1 | 10, 11, 13 |
| `EcoJITOptions::linker`, `EcoJITOptions::linkPlugins` (`eco::jit::LinkPluginFactory`) | fields | `EcoJIT.h` | step 1 | 10, 11, 13 |
| `EcoJIT::linker()`, `EcoJIT::objectLinkingLayer()` (null on RuntimeDyld), `EcoJIT::lljit()` | methods | `EcoJIT.h` | step 1 | 10, 13 |
| `selectJITLinker`, `parseJITLinker`, `defaultJITLinker` | functions | `runtime/src/jit/EcoJITLink.{h,cpp}` | step 1 | 10, 11, 13 |
| `ECO_JIT_LINKER` = `rtdyld` or `jitlink` | environment (M23, 11's key) | read by `selectJITLinker` | step 1 | tests, gates |
| `EcoRunner::Options::linker` | field | `runtime/src/codegen/EcoRunner.hpp` | step 1 | tests |
| `eco-jit-link-bench` | CMake tool, `EXCLUDE_FROM_ALL`, not shipped | new `runtime/src/jit/eco_jit_link_bench.cpp` | step 0.1 | re-measuring with another LLVM |

No CLI flag is added to `eco-run`. 13 lists `ECO_JIT_LINKER` in `eco-run --help` (GO).

## Current state (verified 2026-12-15)

Line numbers of `runtime/` are of today's tree (before 02-08 and 14). LLVM sources are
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
  **before** the `JITEventListener`s (`:391-397`). 08's RuntimeDyld stack map listener is such a
  listener (today `EcoJIT.cpp:403`). If two compile threads look up at once and one links the
  other's unit, the other may return from its lookup, and write slots, before the stack map
  section is added: M33f broken. One lookup at a time (Design 8) closes it on both linkers.
- In `LinkGraphLinkingLayer`, allocation actions run inside the memory manager's finalisation,
  before `notifyEmitted` (`LinkGraphLinkingLayer.cpp:283-289`, `:315-331`), so under JITLink
  M33f's registrations precede every lookup's return on any thread.

### LLVM libunwind, as eco links it

- `cmake/LLVMLibunwind.cmake:100-114`: static `libunwind.a` under `ECO_STATIC`, else the shared
  `libunwind.so` (`/opt/llvm-mlir/lib/x86_64-unknown-linux-gnu/`); macOS the system one (`:27`),
  Windows none (`:40`). The Alpine image also installs `llvm-libunwind-static`
  (`docker/llvm-alpine.Dockerfile:60`).
- `__register_frame(p)` decodes one FDE (`libunwind.cpp:358-374`; a CIE is rejected, "FDE is
  really a CIE"); `__unw_add_dynamic_eh_frame_section(start)` walks a section (`:382-402`);
  removal by group scans the cache (`UnwindCursor.hpp:229-241`); lookup of a dynamic FDE is a
  linear scan (`UnwindCursor.hpp:181-194`; 14 takes the GC walk off it);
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
| `987e0f531b`, `8568afad4b` | `ELFDebugObjectPlugin` blocks the link thread until its own allocation finalises; deadlock with batched finalisation | yes, potentially | Design 3 finalises each allocation synchronously; debugger registration is gated (13's `ECO_RUN_DEBUGGER`) and tested with a timeout (`JitLink/debugPluginNoHang`); requirement on 13: not `ELFDebugObjectPlugin` (it also puts copies in the slab, against M24) |
| `4acab830b6` | `GDBJITDebugInfoRegistrationPlugin::Create` did a blocking lookup and deadlocked on macOS | yes (13) | `linkPlugins` factories run once at engine creation, before any link (Design 2); requirement on 13 |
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

What the spike does not settle: the numbers without assertions (step 0), 08's real units and
cap, the compiler's size, concurrent compile threads, macOS.

## Design

### 1. The linker's job in the lazy engine

08's engine links four kinds of object, each with one call to its per-object link function
(`EcoJIT::linkObject`, A): the stub object and the data unit before `main` (contract 3.1 step 3),
the units of `__eco_init_globals` and `eco_main` before `main` (3.1 step 4), and every other unit
on the first call to one of its members (3.2), or before `main` under `--eager`. Each call adds
one object and looks up its anchors (the stub object: its first stub; the data unit: its first
global; a unit: the `__eco_body.` names of its members). Nothing is ever removed while the guest
runs; engine teardown (tests, `EcoRunner`) removes everything.

M33f's publish order, mapped onto JITLink:

| M33f step | under JITLink | where |
|---|---|---|
| 1. linked and relocated in the slab | `MapperJITLinkMemoryManager` reservation from the slab; fixups applied | Design 3 |
| 2. stack map section added (07's `addSection`) | first finalize allocation action, pushed by `StackMapPlugin` | Design 4 |
| 3. unwind data registered | second action (Linux), or `UnwindInfoRegistrationPlugin`'s action (macOS) | Design 5 |
| 4. tooling events (13) | third action, `ObjectEventsPlugin`; then `linkPlugins` (13's jitdump, debugger) | Design 6 |
| 5. instruction cache coherent | `SlabJITLinkMapper::initialize` invalidates each executable segment after `mprotect` and before the actions | Design 3 |
| 6. slots written, one release store each | 08's code, after `linkObject` returns | 08 |
| 7. mutator released | 08's code | 08 |

Step 5 runs before steps 2-4 under JITLink. Nothing can reach the unit's code before step 6, so
the order of 5 relative to 2-4 is not observable; the contract's requirement ("coherent before
the slots") holds. Allocation actions run inside the mapper's `initialize`, before the layer's
`notifyEmitted`, so before any lookup that waits for the object returns, on whichever thread.

### 2. Engine construction (step 1, GO only)

`EcoJIT::create(const EcoJITOptions &options)` selects the linker first
(`selectJITLinker(options.linker)`, Design 10) and returns its error. The slab and its `JitCode`
registration (08, 14) do not depend on the linker. For `RuntimeDyld`, 08's engine plus step 0.6's
listener feed; `create` fails if `linkPlugins` is not empty. For `JITLink`:

```cpp
// EcoJIT::create, JITLink branch (slab_ exists, as 08 makes it)
Elm::StackMap &map = options.stackMap ? *options.stackMap : Elm::globalStackMap();
engine->stackMaps_ = std::make_unique<eco::jit::StackMapRegistry>(map);
engine->events_ = std::make_unique<eco::jit::ObjectEventsRegistry>(options.objectListeners);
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
            if (auto err = eco::jit::addEcoLinkPlugins(es, *layer, *e->stackMaps_,
                                                       e->events_.get()))
                return std::move(err);
            e->objectLayer_ = layer.get();
            return std::unique_ptr<llvm::orc::ObjectLayer>(std::move(layer));
        })
    .setPlatformSetUp(llvm::orc::setUpInactivePlatform)
    .setProcessSymbolsJITDylibSetup(/* 04's empty library, the same lambda as 08's branch */);
auto jit = builder.create();            // then 04's session-error reporter, as 08 installs it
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
  register twice with ours, Julia `273b0d0534`), no initializers (02's `runProgram` calls
  `__eco_init_globals`).
- `addEcoLinkPlugins` adds, in this order: `StackMapPlugin` (Design 4), the unwind plugin
  (Design 5), `ObjectEventsPlugin` (Design 6, only when there are listeners). Their PostFixup
  passes push their action pairs in this order, so finalisation runs stack map, unwind, events
  (M33f steps 2-4) and deallocation the reverse. `linkPlugins` come after them.
- `linkPlugins` factories run here, once, before the first link. A factory may do lookups
  (13's GDB plugin does, Julia `4acab830b6`); a plugin's passes must not.

**`linkObject` on JITLink** (the RuntimeDyld branch is 08's):

```cpp
llvm::Expected<std::vector<uint64_t>>
EcoJIT::linkObject(std::unique_ptr<llvm::MemoryBuffer> object,
                   llvm::ArrayRef<std::string> anchors) {
    if (objectTransform_) {                                  // step 0.6
        auto t = objectTransform_(std::move(object));
        if (!t) return t.takeError();
        object = std::move(*t);
    }
    // 08's object checks (TLS, constructors, PC-relative to undefined names) run here, unchanged.
    std::lock_guard<std::mutex> lock(linkMutex_);            // Design 8
    auto &jd = jit_->getMainJITDylib();
    if (auto err = jit_->addObjectFile(jd, std::move(object)))
        return std::move(err);
    auto &es = jit_->getExecutionSession();
    llvm::orc::SymbolLookupSet set;
    for (const std::string &a : anchors)
        set.add(es.intern(a));
    auto r = es.lookup(llvm::orc::makeJITDylibSearchOrder(
                           &jd, llvm::orc::JITDylibLookupFlags::MatchAllSymbols),
                       std::move(set));
    if (!r) {
        std::string text = llvm::toString(r.takeError());
        appendSessionErrors(text);                           // 04's capture, as 08 does
        if (std::string s = slab_->exhaustedMessage(); !s.empty()) text += "; " + s;
        return llvm::createStringError(llvm::inconvertibleErrorCode(), text);
    }
    std::vector<uint64_t> out;
    for (const std::string &a : anchors)
        out.push_back((*r)[es.intern(a)].getAddress().getValue());
    return out;
}
```

If 08's `linkObject` has a different shape (for example it returns a symbol table), the JITLink
branch keeps 08's shape; the body above is the part that is linker-specific.

Private members added to `EcoJIT` (declared after `slab_`, before `jit_`, so they outlive it):
step 0.6: `ObjectTransform objectTransform_`, `std::unique_ptr<RTDyldEventsListener>
rtdyldEvents_`; step 1: `JITLinkerKind linker_`, `llvm::orc::ObjectLinkingLayer *objectLayer_ =
nullptr`, `std::unique_ptr<StackMapRegistry> stackMaps_`, `std::unique_ptr<ObjectEventsRegistry>
events_`, and `std::mutex linkMutex_` (if 08 has none). `~EcoJIT`: 08's body, where `jit_.reset()`
runs every deallocation action (sections removed, unwind data deregistered, `objectRemoved`
sent); then, if `stackMaps_ && stackMaps_->count() != 0`, print `[gc] FATAL: EcoJIT teardown
left <n> stack map sections registered (HEAP_100)` and `abort()`; then 08's `JitCode` removal
and the slab.

`stackMapSectionCount()` and 08's other stack map queries read `stackMaps_` on JITLink.

### 3. The memory manager on the code slab (M19)

New in `runtime/src/jit/EcoJITLink.{h,cpp}` (namespace `eco::jit`), written in step 0.1 and
compiled then only into `eco-jit-link-bench`; step 1 (GO) adds the file to `EcoProgramLoader`, so
the measured code is the shipped code.

```cpp
// A MemoryMapper that takes every reservation from the engine's code slab
// (plans/eco-run-jit-09-jitlink.md, Design 3; M19). In process: working memory is target memory.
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
  (actions call 07, libunwind and 13's listeners).
- **W^X.** RW while JITLink writes; final protections before the actions run; never writable
  and executable. macOS arm64: RW then RX by `mprotect` without `MAP_JIT`, as 08's slab does;
  step 6 checks it.
- **Out of space.** `reserve` fails with 08's message; the link fails; Design 9.
- **Abandoned allocations.** A link that fails after `reserve` reaches `deinitialize` with a base
  that was never initialised (`MapperJITLinkMemoryManager.cpp:45-47`); nothing runs, the range
  stays RW inside the slab and is not reused. The process ends anyway (M33g).

### 4. Stack map sections through allocation actions (M2)

```cpp
// The stack map sections an engine added to its Elm::StackMap, keyed by address. add/remove are
// called only from the allocation actions below; thread-safe.
class StackMapRegistry {
public:
    explicit StackMapRegistry(Elm::StackMap &map);
    // addSection(data, size, Ownership::Borrow, 0, &error); on 0 returns
    // "stack map section of <object>: <07's error text>".
    llvm::Error add(const uint8_t *data, size_t size, llvm::StringRef object);
    llvm::Error remove(const uint8_t *data);   // an unknown address is an error
    size_t count() const;
    size_t bytes() const;
    std::vector<llvm::ArrayRef<uint8_t>> sections() const;   // in add order
private:
    Elm::StackMap &map_;
    mutable std::mutex mu_;
    struct Entry { Elm::StackMap::SectionId id; size_t size; uint64_t order; };
    std::map<uintptr_t, Entry> live_;
    uint64_t nextOrder_ = 0;
};

// SPS wrapper ABI, in process. Arguments: (registry address, section range[, object name]).
extern "C" llvm::orc::shared::CWrapperFunctionBuffer eco_jit_stackmap_add(const char *, size_t);
extern "C" llvm::orc::shared::CWrapperFunctionBuffer eco_jit_stackmap_remove(const char *, size_t);
```

`eco_jit_stackmap_add` is `WrapperFunction<SPSError(SPSExecutorAddr, SPSExecutorAddrRange,
SPSString)>::handle(...)` calling `registry->add(...)`; `eco_jit_stackmap_remove` is
`SPSError(SPSExecutorAddr, SPSExecutorAddrRange)`.

`StackMapPlugin` (`final : public llvm::orc::LinkGraphLinkingLayer::Plugin`):

1. **PrePrune**, inserted first: for each block of `.llvm_stackmaps` (ELF) or
   `__LLVM_STACKMAPS,__llvm_stackmaps` (MachO), `G.addAnonymousSymbol(*B, 0, B->getSize(), false,
   /*IsLive=*/true)`: nothing refers to the section, so pruning would drop it; its edges keep the
   described functions alive, as `KEEP` does in the AOT link (`EcoNativeDriver.cpp:1001-1012`).
2. **PostFixup**: no block, nothing (the stub object and the data unit have no statepoints).
   More than one block: error `"stack map section of <graph> is not one block"`. Otherwise push
   `{Finalize = eco_jit_stackmap_add(registry, range, G.getName()), Dealloc =
   eco_jit_stackmap_remove(registry, range)}`.
3. `notifyFailed`, `notifyRemovingResources`, `notifyTransferringResources`: nothing.

07's contract: item 1, the section is added before the lookup returns (Design 1); item 2,
borrowed bytes stay in slab memory until the deallocation action; item 3, every path that frees
the memory runs the deallocation action first (teardown, a failing later plugin, a failing
`recordFinalizedAlloc`, `LinkGraphLinkingLayer.cpp:315-331`, `:630-639`); item 4, no `parse`
after `addSection` (step 2 greps). If 07 rejects the bytes, the link fails with 07's text and
nothing later in that object is registered (Design 9). `loadBase` is 0.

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
acceptable only with 14's frame-pointer walk on arm64.

**Windows:** not reached (Design 10).

**Why register at all.** 14's GC walk never asks libunwind for a JIT FDE. The public libunwind
still needs them for C++ exceptions through compiled frames (`BytesDecodeFailure`) and for 14's
check mode (`ECO_GC_WALK_CHECK=1`). Lookups stay linear in the number of registered FDEs; units
add FDEs one link at a time, which does not change the lookup's cost per FDE.

### 6. Linker-neutral object events (11, 13; M28)

Step 0.6 (either outcome) adds the types, the two options and the RuntimeDyld feed; step 1 (GO)
adds the linker kind, plugin factories and the JITLink feed.

New LLVM-free header `runtime/src/jit/EcoJITTypes.h`:

```cpp
// Linker-neutral types of the eco JIT engine (plans/eco-run-jit-09-jitlink.md, Design 6).
// No LLVM types: EcoRunner.hpp and 13's tooling include it.
#ifndef ECO_JIT_TYPES_H
#define ECO_JIT_TYPES_H
#include <cstdint>
#include <string>
#include <vector>
namespace eco::jit {
// Step 1 (GO only) adds: enum class JITLinkerKind { RuntimeDyld, JITLink };

// A symbol an object defines, at its final address.
struct JitSymbol {
    std::string name;     // as the object names it, without the MachO leading '_'
    uint64_t address = 0;
    uint64_t size = 0;    // 0 when the object gives none
    bool code = false;    // a function (callable)
};
// One object as linked: the stub object, the data unit or one unit. `key` is unique within the
// engine and never reused.
struct JitObject {
    uint64_t key = 0;
    std::string name;                 // the buffer identifier 08 gives the object
    std::vector<JitSymbol> symbols;   // every named defined symbol, local and hidden included
};
// Load and removal events (plans/eco-run-jit-09-jitlink.md, Design 6). objectLoaded runs on the
// linking thread (a compile thread) after the object is relocated and its stack map and unwind
// data are registered, and before EcoJIT::linkObject returns, so before any slot points into it
// (M33f step 4). objectRemoved runs before its memory is freed (engine teardown only; units are
// never removed while a guest runs). No EcoJIT lock other than the link lock is held; listeners
// must not call into the engine and must be thread-safe (two engines may link at once).
class JitObjectListener {
public:
    virtual ~JitObjectListener() = default;
    virtual void objectLoaded(const JitObject &object) = 0;
    virtual void objectRemoved(uint64_t key) = 0;
};
} // namespace eco::jit
#endif
```

In `EcoJIT.h` (step 0.6):

```cpp
namespace eco::jit {
// Applied by EcoJIT::linkObject to every object before 08's checks, on every linker. Same type as
// llvm::orc::ObjectTransformLayer::TransformFunction.
using ObjectTransform = std::function<llvm::Expected<std::unique_ptr<llvm::MemoryBuffer>>(
    std::unique_ptr<llvm::MemoryBuffer>)>;
class RTDyldEventsListener;   // EcoJIT.cpp
}
// in EcoJITOptions, after 08's fields:
    eco::jit::ObjectTransform objectTransform;       // null: objects used as given
    std::vector<std::shared_ptr<eco::jit::JitObjectListener>> objectListeners;
```

Step 1 (GO):

```cpp
// EcoJITTypes.h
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

- **`objectTransform`** is applied first in `linkObject`, so 08's checks see the transformed
  object. It exists because JITLink fails graph building on an unknown relocation before any
  plugin runs. 10 does its TLS rewrite inside `linkObject` itself (contract row 10).
- **JITLink feed** (step 1): `ObjectEventsPlugin` (only when listeners exist) builds the
  `JitObject` in PostFixup from `G.defined_symbols()` (named; `getAddress`, `getSize`,
  `isCallable`; MachO names lose `_`), stores it in `ObjectEventsRegistry` under a new key and
  pushes `{eco_jit_object_loaded(registry, key), eco_jit_object_removed(registry, key)}`
  (`SPSError(SPSExecutorAddr, uint64_t)`). Records of links that failed before finalisation are
  dropped without events.
- **RuntimeDyld feed** (step 0.6): `RTDyldEventsListener` (`final : public
  llvm::JITEventListener`, `EcoJIT.cpp`), registered on 08's RuntimeDyld layer right after 08's
  stack map listener, only when listeners exist. `notifyObjectLoaded(K, obj, info)`: for each
  `[sym, size]` of `llvm::object::computeSymbolSizes(obj)` that is defined, named, and of type
  function, data or unknown: `address = info.getSectionLoadAddress(**sym.getSection()) +
  (*sym.getAddress() - (*sym.getSection())->getAddress())`, `code = type == ST_Function`; map `K`
  to a new key; call every `objectLoaded`. `notifyFreeingObject(K)` calls `objectRemoved`.
  RuntimeDyld calls listeners after `notifyEmitted` (`RTDyldObjectLinkingLayer.cpp:381-397`) but
  on the same thread and before `linkObject`'s lookup returns when links are serialised (Design
  8); test `JitObjectEvents/beforeLinkReturns` checks it.
- **`linkPlugins`** (13, GO): the factory gets `LLJIT &` (session, EPC, `JITDylib`s) and the layer.
  On RuntimeDyld `create` returns `"EcoJITOptions::linkPlugins needs the JITLink linker; this
  engine uses RuntimeDyld"`.

### 7. The stub object and cross-unit references under JITLink

| reference | relocation (x86-64 ELF, PIC, small model) | JITLink | reach |
|---|---|---|---|
| unit -> another function `n` (a call) | `PLT32` against `n`, defined hidden in the stub object | a stub and GOT entry are built in the unit's graph, then the call is relaxed to a direct `BranchPCRel32` to `n` when in range (spike 3: 595 stubs, 611 GOT entries for 48 units; all links succeed) | slab: always in range |
| unit -> hidden data in the data unit | `PC32` (hidden = `dso_local`) -> `Delta32` (`ELF_x86_64.cpp:162`) | no stub | slab (M19); out of the slab it fails (spike 2 `far`) |
| unit -> `__eco_body.m` of its own member | inside the graph | none | same object |
| unit -> host (runtime, kernels, libc) | `PLT32` / `GOTPCRELX` against a name in 04's absolute symbols | stub and GOT entry in the unit's reservation | 64-bit through the GOT |
| stub `n` -> its slot | `jmp *__eco_slot.n(%rip)`: PC32 inside the stub object | none | same object |
| lazy entry -> resolver | jump to `eco_jit_resolve`'s trampoline (host) | stub and GOT entry | 64-bit |
| slot initial value | `R_X86_64_64` to the lazy entry | none | absolute |
| data unit -> `n` (closures, descriptors) | `R_X86_64_64` or `PC32` to the stub | none | slab |

- The stub object and the data unit are linked first, each with its own lookup (Design 1); so
  every unit link resolves only symbols that are already emitted and materialises exactly one
  graph (spike 3), which bounds the stack (Design 8).
- Slots may be hidden or local in the stub object (08 chooses). Under JITLink a hidden symbol
  costs one entry in the duplicate check (assertions only); local slots cut the stub object's
  link by a quarter in spike 3. 08 finds slot addresses after the stub object's link, by name or
  by layout.
- The stub object and the data unit carry one non-local symbol per function and per global. Under
  assertions their JITLink cost is quadratic (spike 3: 17 s for 16,000 stubs). Without assertions
  it is linear; step 0 measures it on the compiler (rule item 1). Mitigation B (step 0) splits
  them.
- macOS arm64: calls are `Branch26` (±128 MiB). JITLink's MachO arm64 runs a GOT and a PLT
  table manager over every edge after pruning (`buildTables_MachO_arm64`,
  `.../jit-series/09/src/MachO_arm64.cpp:560-567`, added at `:696`), so a call to a symbol of
  another graph goes through a stub in the unit's own graph. **UNVERIFIED** that no direct
  `Branch26` to another graph remains: step 6 item 8 checks it with two units more than 128 MiB
  apart.

### 8. Threading and stack

- **One link at a time.** `linkObject` holds `linkMutex_` across `addObjectFile` and the lookup.
  Reasons: (a) with `InPlaceTaskDispatcher` a thread inside a lookup may run another thread's
  materialisation (`Core.cpp:2050-2072`), so stack use and the moment of return would depend on
  the other thread; (b) on RuntimeDyld the stack map listener runs after `notifyEmitted`
  (Current state), so a concurrent lookup could return before its unit's stack map is added. The
  cost: links are 0.03-3 ms per unit against 8-30 ms of lowering per unit (spike 3), and lowering
  stays parallel on the compile threads. Step 0's start-up numbers include it.
- **Where links run.** On the compile thread that called `linkObject` (08's), never on the
  mutator (M33d) and never on an ORC-owned thread. The allocation actions, `addSection`, libunwind
  and 13's listeners run there. None of them allocates on the Elm heap or waits for the mutator:
  07's `addSection` waits only for threads inside a `lookup()` call (pre-round 07; the parked
  mutator is not in one, M33e).
- **Stack.** A link's stack high-water mark is about 19 KiB under JITLink (spike 3). Julia's
  overflow came from many objects in one lookup; the engine never does that: one object per
  `linkObject`, also in `--eager` and at start-up (stub object, data unit, init and main units are
  four calls). 08's compile threads have an explicit stack size (assumed at least 8 MiB, because
  musl's default thread stack is 128 KiB, **UNVERIFIED** here: verify in musl's
  `src/internal/pthread_impl.h`, `DEFAULT_STACK_SIZE`); rule item 5 keeps the link's share under
  256 KiB.
- **Locks.** `linkMutex_`; `MapperJITLinkMemoryManager`'s mutex (held only while choosing a
  range, `:124` to `:78`/`:113`); `SlabJITLinkMapper::mu_` (maps only); 08's slab; the
  registries' mutexes; libunwind's own lock. No callback calls back into ORC.

### 9. Failures (M33g)

| failure | how JITLink reports it | what the engine does |
|---|---|---|
| missing symbol (a unit names something no object and no host table defines) | lookup error `Failed to materialize symbols: ...` plus session error `Symbols not found: [ ... ]` (spike 3) | `linkObject` returns the text with the session errors; 08 prints `eco-run: <function>: <text>` and exits 125 (M33g; 03's message format) |
| relocation out of range, unsupported relocation | session error naming the graph and relocation | same |
| slab full | `reserve` fails with `exhaustedMessage()` | same; the text names `ECO_RUN_CODE_SLAB_MB` |
| 07 rejects the stack map section | finalize action error `stack map section of <graph>: <07's text>`; the unwind pair is not run (it comes later) | same |
| a `linkPlugins` plugin fails | its error; earlier actions undone by deallocation | same |
| assertion inside LLVM | `SIGABRT` (M33g: allowed) | the ready file tells it apart (06) |

The abandoned allocation of a failed link is not reused and nothing waits for it, so the error
returns promptly (spike 3). Tests run each row with a timeout (`JitLink/failuresReturn`,
`eco-run` negative tests in step 2).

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

`eco-run --verbose` prints `eco-run: JIT linker: jitlink` (or `rtdyld`) next to 08's slab line.

### 11. Platform summary

| platform | linker (GO; NO-GO: RuntimeDyld everywhere) | lazy mode (M33c) | unwind registration | verified |
|---|---|---|---|---|
| Linux glibc | JITLink (step 5) | lazy | eco actions, `__unw_add_dynamic_eh_frame_section` | spikes, step 2 |
| Linux static musl | JITLink (step 5) | lazy | same, Alpine LLVM's `libunwind.a` | step 4 (user, Docker) |
| macOS arm64 | JITLink after step 6 | eager until 08's Mac step | `UnwindInfoRegistrationPlugin` | step 6 (needs a Mac) |
| Windows x86-64 | RuntimeDyld | eager | as today | `jitlink` refused; unverified (M31 U2) |

## Implementation steps

Rules for every step: the tree builds and the named tests pass after it; tests run once, output
teed under `/tmp/eco-jit-09/` (`mkdir -p /tmp/eco-jit-09; cd /tmp/eco-jit-09; ulimit -c 0`);
never two test binaries of one build tree at once; `full`, `bootstrap` and Mac CI only on the
user's go. `B=/work/build`, `C=$B/runtime/src/codegen`.

### Step 0: measure first (M21, M28, M31 U4), then the object events

Prerequisites: 01 (with its LLVM pre-step), 02, 04, 07, 08, 03, 14, 05 and 06 landed (M33b). Before
writing code, replace every "A" name of "Depends on" by 08's real one and record the mapping in
this plan. Sub-steps 0.1-0.5 add nothing to a shipped binary; 0.6 lands on either outcome.

**0.1 The bench tool.** Files: new `runtime/src/jit/EcoJITLink.h`, `EcoJITLink.cpp` (Designs 3-5
and `addEcoLinkPlugins(ExecutionSession &, ObjectLinkingLayer &, StackMapRegistry &)`, which adds
`StackMapPlugin` then the unwind plugin; step 1 adds the events parameter), new
`runtime/src/jit/eco_jit_link_bench.cpp`, `runtime/src/codegen/CMakeLists.txt`.

File comment of the tool: "eco-jit-link-bench: lowers a program's objects as the lazy engine does
and links them one by one under one linker, printing time, memory and stack per link
(plans/eco-run-jit-09-jitlink.md, step 0). A measuring tool; not shipped." Two subcommands:

```
eco-jit-link-bench emit -O<0|2> [--unit-max-ops=<n>] [--split-up-front=<n>]
                        [--function-sections=<0|1>] <in.mlir> <out-dir>
eco-jit-link-bench link --linker=rtdyld|jitlink [--stack-kib=<n>] [--one-lookup]
                        [--tag=<text>] [--per-object=<file>] <dir>
```

- `emit`: calls 08's up-front preparation on `<in.mlir>` (closed world, as `eco-run`), with
  `--unit-max-ops` passed as 08's unit cap (default: 08's default), then builds the stub object,
  lowers the data unit, and lowers every unit of the plan at the level, on 08's compile threads.
  Writes `<out-dir>/NNNNNN-<kind>.o` (`kind` = `stubs`, `data`, `init`, `main`, `unit`) in link
  order: stub object(s), data unit(s), the init unit, the main unit, then every other unit in plan
  order; and `manifest.tsv` with one line per object: file, kind, member functions, ops, defined
  non-local symbols, undefined symbols, anchors (comma-separated). `--split-up-front=<n>` and
  `--function-sections=0` are the mitigations of 0.3; they need two parameters on 08's builders
  (an edit to 08's code, M29): the stub-object builder and data-unit lowering gain
  `unsigned maxSymbolsPerObject = 0` (0: one object; else objects of at most `n` defined
  non-local symbols, references between them through the slab as between units), and the unit
  lowering gains `bool functionSections = true` (passed to `createEcoTargetMachine`'s options,
  `EcoBackend.cpp:973`).
- `link`: reads the manifest and objects; creates the engine under the linker: `rtdyld` is 08's
  `EcoJIT` with `EcoJITOptions{.stackMap = &privateMap}` and `eco::registerRuntimeSymbols`;
  `jitlink` is the tool's own engine built from `EcoJITLink.h` exactly as Design 2 builds
  `EcoJIT`'s branch (slab from `CodeSlab::create(kDefaultCodeSlabBytes)`, `StackMapRegistry` on
  the private map, inactive platform, 04's empty process library, one
  `define(absoluteSymbols(...))` of every `kArchiveSymbols` and `kLibcSymbols` entry). It runs
  the links on one thread created with a stack of `--stack-kib` (default 8192) KiB, painted
  with `0xA5` before start: per object `t0`, `addObjectFile` (or 08's `linkObject`), one lookup of
  its anchors (`MatchAllSymbols`), `t1`. With `--one-lookup`, every object is added first and one
  lookup of every anchor is made (information: Julia's recursion). After the thread joins, the
  high-water mark is the distance from the stack top to the lowest changed byte.
- Validity: exit 1 if any link fails, if a stack map section count differs from the manifest's
  objects with a non-empty `.llvm_stackmaps`, or if any lookup materialised more than one graph
  (counted by a plugin's `modifyPassConfig` under JITLink and by the listener under RuntimeDyld).
- Output, one line per phase on stdout, times in ms with three decimals:

  ```
  eco-jit-link-bench: tag=<t> linker=<l> assertions=<ON|OFF> objects=<n> units=<u>
    upfront_ms=<stubs+data+init+main> stubs_ms=<s> data_ms=<d>
    unit_sum_ms=<sum over other units> unit_mean_ms=<m> unit_p50_ms=<x> unit_p99_ms=<y>
    unit_max_ms=<z> slab_bytes=<b> rss_peak_kib=<ru_maxrss> rss_link_kib=<statm after - before>
    stack_kib=<high-water> stackmaps=<k> eh_section=<n> eh_perfde=<n> und_max=<n>
  ```

  (one line; wrapped here). `assertions` is the LLVM build's `LLVM_ENABLE_ASSERTIONS`
  (`/opt/llvm-mlir/lib/cmake/llvm/LLVMConfig.cmake:184` today: `ON`), passed in by CMake as
  `ECO_LLVM_ASSERTIONS` (below). `--per-object` writes `file kind ms` lines.
- CMake, in `runtime/src/codegen/CMakeLists.txt` after 08's `EcoProgramLoader` block:

  ```cmake
  # eco-jit-link-bench: lowers a program as the lazy engine does and links its objects one by
  # one under one linker (plans/eco-run-jit-09-jitlink.md, step 0). Not shipped, not in ALL.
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
  | grep -c 'SlabJITLinkMapper\|eco_jit_stackmap_add' | tee s0-1-absent.txt
```

Expected: three `link` lines with equal `objects` and `stackmaps`; JITLink `eh_perfde=0`;
`rc=0`; `s0-1-absent.txt` holds `0`.

**0.2 Inputs.** The compiler MLIR, preferably `$B/compiler/build-kernel/bin/eco-compiler-boot.mlir`
(bootstrap Stage 7a, `compiler/CMakeLists.txt:635-660`), else `.../bin/eco-compiler.mlir`
(`cmake --build $B --target eco-compiler-mlir`, Stage 5, `compiler/CMakeLists.txt:540-609`).
Both are long builds: **only on the user's go**. Record path, `sha256sum`, `grep -c 'func.func'`.
Without either, 0.3-0.4 are `not evaluated` (M12), 0.6-0.7 still run, and the plan stays
`partial`. Informational run without a bootstrap (never decides): Bench, made as 01 makes it
(6,653 `func.func` in `/work/stats-native-perf/P12b/bench.mlir`).

**0.3 The measurement.** Alone on the machine (1-minute load below 1.0), each cell once. `M=<input>`.
Configuration A is 08's objects as they are. On the non-asserting LLVM (M31 U4) only A is measured
first; B-D only if the rule fails with A. On an asserting LLVM all four are measured in one pass
and the record says `assertions: ON`.

| config | `emit` flags | what it mitigates |
|---|---|---|
| A | none | (plain) |
| B | `--split-up-front=2000` | the per-graph symbol cost of the stub object and data unit |
| C | `--split-up-front=2000 --function-sections=0` | plus the per-section cost of units |
| D | `--split-up-front=1000 --function-sections=0` | stronger split |

```sh
cd /tmp/eco-jit-09 && ulimit -c 0
{ /opt/llvm-mlir/bin/llvm-config --assertion-mode; nproc; sha256sum $M; grep -c 'func.func' $M; } \
  2>&1 | tee s0-meta.txt
AM=$(head -1 s0-meta.txt); X=$C/eco-jit-link-bench
measure() { for O in 0 2; do for cfg in "$@"; do
  case $cfg in A) f="";; B) f="--split-up-front=2000";;
    C) f="--split-up-front=2000 --function-sections=0";;
    D) f="--split-up-front=1000 --function-sections=0";; esac
  d=obj/O$O-$cfg; rm -rf $d
  /usr/bin/time -f "emit O$O $cfg %e s %M KiB" $X emit -O$O $f $M $d
  for k in rtdyld jitlink; do $X link --linker=$k --tag=O$O-$cfg --per-object=$d-$k.tsv $d; done
  rm -rf $d
done; done; }
if [ "$AM" = OFF ]; then measure A; else measure A B C D; fi 2>&1 | tee s0-link.txt
# information, not in the rule: unit-size sensitivity, at -O0, configuration A.
DEF=<08's default of ECO_JIT_UNIT_MAX_OPS, written in literally>
for cap in 1 $((4 * DEF)); do d=obj/cap$cap; rm -rf $d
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
  Item 1 is on the time-to-`main` path (stub object and data unit grow with the program; spike 3
  shows they are where an asserting JITLink loses), so it is judged on its own and not hidden in
  a sum. Item 2 covers `--eager` and every lazy run: a run lowers a subset of the plan's units,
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
"Tests"): `s0-meta.txt`; the input and how it was built; 08's unit cap and the plan's unit count
and size distribution (from the manifest: members and ops per unit, quartiles); every row of
`s0-link.txt` and `s0-info.txt`; the `emit` times and peaks; the rule's output; and, for
information, the compiler-sized run's link total under each linker, estimated as the units
lowered in 01's long probe times `unit_mean_ms`. Then:

- **GO with A:** 0.6 and 0.7, then step 1.
- **GO with B, C or D:** the same; step 1 item 6 makes that configuration the JITLink default.
- **NO-GO:** 0.6 and 0.7, then step 8's NO-GO part and step 9; steps 1-7 are skipped. The record
  states the numbers, that the series ships on RuntimeDyld, that 10 is NO-GO, the assertion mode,
  and with `ON` that the decision is re-measured on the rebuilt LLVM before it stands.
  `EcoJITLink.{h,cpp}` stay sources of the bench tool only (0.1's `nm` check).

**0.6 The linker-neutral object events** (product; either outcome; M28). Files: new
`runtime/src/jit/EcoJITTypes.h`; 08's `runtime/src/jit/EcoJIT.{h,cpp}`; new
`test/codegen/JitObjectEventsTest.{hpp,cpp}`; `test/main.cpp`; `test/CMakeLists.txt`.

1. `EcoJITTypes.h`: Design 6's text (without `JITLinkerKind`).
2. `EcoJIT.h`: `#include "EcoJITTypes.h"`, `<functional>`; `ObjectTransform` and `class
   RTDyldEventsListener;`; the two `EcoJITOptions` fields; private `objectTransform_`,
   `rtdyldEvents_` after `slab_`. The comment on `create` gains: "Every listener of
   `options.objectListeners` sees each object after it is relocated and registered and before
   linkObject returns, and its removal before its memory is freed."
3. `EcoJIT.cpp`: `RTDyldEventsListener` (Design 6: a copy of the listener vector, a mutex, a
   `std::map<ObjectKey, uint64_t>`, next key from 1). `create`: store the transform; when
   listeners exist, make the listener and register it on 08's RuntimeDyld layer right after 08's
   stack map listener. `linkObject`: the transform as the first statements (Design 2's code).
   If 08's `linkObject` does not serialise links, add `linkMutex_` (Design 8) to it now, for
   RuntimeDyld; tell the master.
4. Suite `JitObjectEvents` (rows "0.6" in Tests): `JitObjectEventsTest.hpp` declares `void
   registerJitObjectEventsTests(Testing::TestSuite &suite);`; registered in `test/main.cpp` next
   to 08's JIT suites, in the pattern of `RuntimeSymbolMap`; source added to `test` in
   `test/CMakeLists.txt`; `cmake --preset build`.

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

Expected: each log's own totals equal 08's recorded totals; `grep -c FAIL` is 0 (read the totals,
not only the exit status).

### Step 1 (GO): JITLink behind `EcoJIT`, the switch, the report names

Files: `EcoJITTypes.h`, `EcoJITLink.{h,cpp}`, `EcoJIT.{h,cpp}`, 08's program loader source and
`runtime/src/codegen/CMakeLists.txt`, `runtime/src/codegen/EcoRunner.{hpp,cpp}`, 03's
`runtime/src/jit/EcoRunDriver.cpp`, new `test/codegen/JitLinkTest.{hpp,cpp}`,
`test/codegen/JitObjectEventsTest.cpp`, `test/main.cpp`, `test/CMakeLists.txt`.

1. **Verify first** (`grep -n` into `s1-verify.txt`): 14's `JitCode::add` of the slab in
   `EcoJIT::create` and its removal in `~EcoJIT`; 08's `linkObject` holds a link lock (else 0.6
   added it); 07's `addSection` waits for nothing but `lookup()` callers (read 07's text). A
   missing item is added here for both linkers and reported to the master.
2. `EcoJITTypes.h`: `JITLinkerKind`.
3. `EcoJITLink.{h,cpp}`: `ObjectEventsRegistry`, `ObjectEventsPlugin`,
   `eco_jit_object_loaded/removed` (Design 6); `addEcoLinkPlugins` gains `ObjectEventsRegistry
   *events` (null: no plugin; the bench passes `nullptr`); `defaultJITLinker` (RuntimeDyld until
   step 5), `parseJITLinker`, `selectJITLinker` (Design 10).
4. `EcoJIT.{h,cpp}`: Design 6's step-1 declarations; Design 2's members, `create` branch and
   `linkObject` body; `linker()`, `objectLinkingLayer()`, `lljit()`; the stack map queries and
   `~EcoJIT` as Design 2. File comments: the engine links with RuntimeDyld or JITLink
   (`ECO_JIT_LINKER`), inside one code slab, one object per link.
5. CMake: `EcoJITLink.cpp` into 08's `EcoProgramLoader` sources; `eco::llvm_libunwind` into its
   `target_link_libraries`; delete `EcoJITLink.cpp` from the bench target (the library brings
   it). The bench's `rtdyld` side sets `.linker = RuntimeDyld` explicitly.
6. 08's program loader: select the linker once (`selectJITLinker(options.engine.linker)`, error ->
   08's lowering error) and pass it to `EcoJIT::create`; the sub-phase that times links becomes
   `  JIT link (JITLink)` or `  JIT link (RuntimeDyld)` (inside M12's `JIT link + load`). Only if
   step 0 chose B, C or D: under JITLink, 08's builders get `maxSymbolsPerObject` 2000 or 1000
   and (C, D) `functionSections = false`; these change objects, so 11's key covers them through
   08's lowering options.
7. `EcoRunner.hpp`: `#include "EcoJITTypes.h"`; last field of `Options`:
   `std::optional<eco::jit::JITLinkerKind> linker;   // empty: ECO_JIT_LINKER, else default`;
   `EcoRunner.cpp` passes it into the engine options. If `Options` still declares `Options() =
   default;` (today `EcoRunner.hpp:113`), delete that line so designated initializers work.
8. `EcoRunDriver.cpp`: after 08's slab line, `if (o.verbose) llvm::errs() << "eco-run: JIT linker:
   " << (engine.linker() == eco::jit::JITLinkerKind::JITLink ? "jitlink" : "rtdyld") << "\n";`.
9. Tests: suite `JitLink` (rows "1" in Tests), registered like `JitObjectEvents`; the 0.6 rows run
   once per linker. POSIX only (Windows prints `skipped (Windows)`).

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
'jitlink'` and `rc=125` (a failure before `main`, SYS_009); the last two logs have 08's totals.

### Step 2 (GO): the Linux gates under JITLink

No code. Each command once, in this order, on Linux glibc:

```sh
cd /tmp/eco-jit-09 && ulimit -c 0 && export ECO_JIT_LINKER=jitlink
$B/test/test 2>&1 | tee s2-test.txt                                  # lazy (default)
ECO_JIT_EAGER=1 $B/test/test 2>&1 | tee s2-test-eager.txt            # --eager control
$B/test/stress-test 2>&1 | tee s2-stress.txt
ECO_HEAP_CONFIG=/work/test/support/heap-tiny-nursery.json $B/test/stress-test 2>&1 | tee s2-tiny.txt
ECO_JIT_UNIT_MAX_OPS=1 $B/test/test --filter elm 2>&1 | tee s2-smallest.txt   # nearly every call through a stub
cmake --build $B --target run-eco-run-tests 2>&1 | tee s2-eco-run.txt
cmake --build $B --target run-jit-run-e2e-quick 2>&1 | tee s2-quick.txt
ECO_GC_WALK_CHECK=1 $B/test/test --filter elm-bytes/ 2>&1 | tee s2-walkcheck.txt
grep -c HEAP_101 s2-walkcheck.txt | tee s2-walkcheck-count.txt
grep -rn "parse(\|parseInPlace(" /work/runtime/src/jit /work/runtime/src/codegen/EcoRunner.cpp \
  /work/runtime/src/codegen/ecoc.cpp | grep -i stackmap | tee s2-noparse.txt
unset ECO_JIT_LINKER
```

On the user's go (Gate B2): `ECO_JIT_LINKER=jitlink cmake --build $B --target run-jit-run-e2e`
with 06's legs (lazy, `--eager`, smallest unit, GC pressure, the mid-run failure control), each
once, teed to `s2-parity-<leg>.txt`.

Expected: every log's totals equal the same suite's totals on RuntimeDyld (08's record); 06's
mid-run failure control ends with status 125 and one `eco-run: ` line under JITLink too;
`s2-walkcheck-count.txt` holds `0`; `s2-noparse.txt` is empty. A failure becomes a failing test
first (project rule), then a fix; rerun only that filter.

### Step 3 (GO): the compiler-sized run (14's A2, lazy totals)

Needs the bootstrap outputs (`$B/compiler/build-kernel/bin/eco`, `eco-compiler-boot.mlir`; on the
user's go); otherwise `not evaluated` and the plan stays `partial`. In `/work/examples/benchmarks`,
alone on the machine:

```sh
cd /work/examples/benchmarks && ulimit -c 0
LP="--local-package eco/system=/work/system-kernel-cpp --local-package eco/experimental=/work/experimental-kernel-cpp"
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
failing goes to the master with the numbers (14's fallback).

### Step 4 (GO): static musl (the user runs the Docker build)

File: `docker/static-build.Dockerfile`, after 03's `eco-run` smoke block:

```dockerfile
# eco-run on JITLink in the static musl build (plans/eco-run-jit-09-jitlink.md, step 4): lazy units
# link on compile threads; the eh-frame registration reaches the libunwind that C++ exceptions and
# 14's check walk use.
RUN cd /tmp/eco-smoke && cp -r /eco/test/elm-bytes elmbytes && cd elmbytes \
 && L="--local-package eco/system=/eco/system-kernel-cpp --local-package eco/experimental=/eco/experimental-kernel-cpp" \
 && for t in DecodeInsufficientBytesTest DecodeFailTest DecodeLoopTest; do \
      ../bin/eco make src/$t.elm --optimize --debug $L --output=$t.mlir \
      && ECO_JIT_LINKER=jitlink ECO_GC_WALK_CHECK=1 \
         /eco/build-static/runtime/src/codegen/eco-run $t.mlir > $t.out 2>&1 \
      && grep -q "^$t: " $t.out && ! grep -q "HEAP_101" $t.out || exit 1; done \
 && echo "OK: static musl eco-run on JITLink"
```

Check (user): the build prints `OK: static musl eco-run on JITLink`. **UNVERIFIED** here: that the
release links one libunwind copy; that the three programs collect at least once (else add a tiny
nursery `ECO_HEAP_CONFIG` in the image); that 08's compile threads on musl have their explicit
stack (a link or lowering crash on a 128 KiB stack would show here).

### Step 5 (GO): JITLink becomes the Linux default

Precondition: steps 2 and 3 passed (or step 3 `not evaluated`, plan `partial`), step 4 passed or
recorded as owed. `defaultJITLinker()` returns `JITLink` on Linux; `JitLink/linkerSelection`
expects it. Gates: step 2's list without the `export`; `full` and `bootstrap` on the user's go.
Check also `{ $C/eco-run --verbose /work/test/eco-run/mlir/exit_code.mlir; echo "rc=$?"; } 2>&1 |
tee s5-verbose.txt`: `eco-run: JIT linker: jitlink` and 03's fixture status.

### Step 6 (GO; needs a Mac): macOS arm64

On a Mac (or the runner of `.github/workflows/mac-aot.yml`), with the tree at step 5, in eager mode
until 08's Mac step passes (M33c), then again in lazy mode:

1. `JitLink/appleUnwindApi` passes and `EcoJIT::create({.linker = JITLink})` succeeds.
2. No "cannot encode delta" or "dso base" error from compact unwind on the JIT E2E suite.
3. The stack map section `__LLVM_STACKMAPS,__llvm_stackmaps` is one block, survives pruning,
   holds fixed-up addresses (`JitLink/stackMapViaAllocActions`).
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
`EcoSectionMemoryManager` (`:136-203`), the `__register_frame` declarations (`:36-41`), 08's
POSIX RuntimeDyld layer creator, stack map listener and `RTDyldEventsListener`; keep them under
`#if defined(_WIN32)`. `selectJITLinker`: `rtdyld` on POSIX becomes `"ECO_JIT_LINKER=rtdyld was
removed on this platform"`. 08's flavour no longer sets `dwarfUnwindAlways` for the JIT (unless
step 6 fell back); CGEN_103 loses that clause; 11's key changes with the objects.
`plans/jit-eh-frame-section-registration.md`: front matter `status: superseded`,
`superseded_by: "plans/eco-run-jit-09-jitlink.md"`, `updated`. Check: step 2's list without the
variable; Mac CI; the Windows CI build (recorded, not blocking).

### Step 8: record, documentation and invariants (both outcomes)

**On NO-GO (or `not evaluated`):**

1. Front matter: `status: partial`, `updated`, `remaining: "steps 1-7 (JITLink) not done: NO-GO
   at step 0 on <date> (worst item <name> -O<o>, configuration <c>: x<ratio>; LLVM assertions
   <ON|OFF>)"`, plus with `ON` `; re-measure with eco-jit-link-bench on the LLVM rebuilt without
   assertions (M31 U4)`. For `not evaluated`: `remaining: "step 0's measurement (needs the
   compiler MLIR, built on the user's go), then steps 1-7 if GO"`.
2. The index, Part 4, row 09: the outcome sentence with the numbers.
3. `EcoJIT.h`'s file comment: one sentence on the listener feed. No invariant row.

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
5. The index, Part 4, row 09: `Outcome <date>: GO with configuration <A-D> (...)`.

### Step 9: commit message (both outcomes)

Write to `/work/commit.txt` (GITSTYLE.md: imperative subject of about 50-70 characters, blank
line, body wrapped at 100 columns, one paragraph per logical change, the why; **no**
`Co-Authored-By`, `Claude-Session` or "Generated with" line). If it holds a message for other
uncommitted work, append after a `---` line and tell the user.

- NO-GO subject: `Measure JITLink against RuntimeDyld and add JIT object events`.
- GO subject: `Link lazy JIT units with JITLink on the code slab`.

## Tests

Two suites: `JitObjectEvents` (`test/codegen/JitObjectEventsTest.{hpp,cpp}`, step 0.6, either
outcome) and `JitLink` (`test/codegen/JitLinkTest.{hpp,cpp}`, step 1, GO). Programs are lowered
through 08's engine on small MLIR texts (08's test helpers; a GC module with n functions, a data
module crossing units), unless the row says otherwise. Run: `build/test/test --filter
JitObjectEvents` or `--filter JitLink`, one binary at a time; target `test`.

| test | step | asserts |
|---|---|---|
| `JitObjectEvents/eventsPerObject` | 0.6 (step 1: each linker) | an engine with a recording listener and a private map runs a GC module of 300 functions with the smallest unit cap, lazily: one `objectLoaded` for the stub object, one for the data unit, one per unit lowered, keys distinct; `eco_main`'s body address in the events equals the engine's lookup; every address inside `codeSlabRange()`; after destroying the engine, `objectRemoved` for every key |
| `JitObjectEvents/beforeLinkReturns` | 0.6 (step 1: each linker) | the same module with two compile threads (`EcoRunner` with the engine's thread count 2) and `--eager` off. The listener takes the slot addresses from the stub object's event (`__eco_slot.` symbols; local symbols are listed too) and, in each unit's `objectLoaded`, for each member `n`: loads `__eco_slot.n` with acquire and records whether it already holds `__eco_body.n`'s address (must be never: events precede the slot stores, M33f), and whether the unit's first stack map record is found by `map.lookup()` (must be always: stack map precedes events). No hook in the engine |
| `JitObjectEvents/objectTransform` | 0.6 (step 1: each linker) | a counting pass-through transform is called once per object (stub object, data unit, units); a transform returning `injected transform error` makes the run fail with that text |
| `JitObjectEvents/noListenersNoFeed` | 0.6 | an engine without listeners links and runs the GC module (08's path unchanged) |
| `JitLink/slabPlacement` | 1 | every symbol and stack map section of every object lies inside `codeSlabRange()`; per object, its span is below its object file's section total plus 4 pages |
| `JitLink/slabMapperUnit` | 1 | `SlabJITLinkMapper` on a 4 MiB slab: two reserves adjacent and page-aligned, `reservationCount() == 2`; an oversize reserve fails with `JIT code slab full`; `initialize` runs a finalize action once, `deinitialize` its deallocation once; `deinitialize` of a never-initialised base increments `abandonedCount()` and runs nothing |
| `JitLink/crossObjectHiddenData` | 1 | the data module through `EcoRunner` with `.linker = JITLink`: the expected return value; at least one unit has an `R_X86_64_PC32` to a data-unit symbol (else "module does not exercise cross-object PC32"); negative control (x86-64 Linux): the same objects in a bare session whose mapper places each reservation 3 GiB above the last fail with `out of range of Delta32` |
| `JitLink/oneGraphPerLink` | 1 | with a counting plugin (`linkPlugins`), every `linkObject` materialises exactly one graph, in lazy and `--eager` mode |
| `JitLink/stackPerLink` | 1 | a unit link run on a thread with a 256 KiB stack succeeds (Design 8) |
| `JitLink/stackMapViaAllocActions` | 1 | private map: `map.numSections() == engine.stackMapSectionCount()` after a lazy run; each section's first record is found by `map.lookup()`; after destruction 0 |
| `JitLink/publishOrder` | 1 | a `linkPlugins` plugin whose finalize action (pushed after eco's) records `map.numSections()` and `ehFrameRegistrationCounts()`: the unit's stack map section and eh-frame are both registered when it runs, and the events listener has not yet been called for that unit; the order seen is stack map, unwind, events |
| `JitLink/failedEmitLeavesNoSection` | 1 | a plugin failing `notifyEmitted` for one unit: the run fails with the injected text (Design 9); that unit's stack map section is not in the map; `map.numSections() == engine.stackMapSectionCount()` |
| `JitLink/badStackMapFailsLink` | 1 | an IR unit with a `.llvm_stackmaps` global whose first byte is 2: the link fails with `stack map section of` and 07's message; no section added; the eh-frame pair was not run (it comes after) |
| `JitLink/failuresReturn` | 1 | each failure of Design 9 (missing symbol, slab full with `codeSlabBytes = 1 << 20` and the smallest cap, bad stack map) returns an error from `linkObject` within 10 s (a watchdog thread fails the test instead of hanging); the missing-symbol text contains `Symbols not found`; the slab text contains `ECO_RUN_CODE_SLAB_MB` |
| `JitLink/ehFrameClassify` | 1 | hand-built arrays: one CIE + three FDEs + terminator is `Section`; two CIE groups interleaved is `PerFDE`; no terminator or a record past the end is `PerFDE` |
| `JitLink/ehFrameRegisterLookup` | 1 | Linux: after `registerEHFrameSection`, `unw_get_proc_info` at each FDE's `pc_begin + 1` returns that start; after deregistration an error |
| `JitLink/oneEhRegistrationPerObject` | 1 | `ehFrameRegistrationCounts().section + perFDE` grows by exactly the number of objects with an `.eh_frame` (Julia `273b0d0534`) |
| `JitLink/unwindCrossesJit` | 1 | IR `outer` -> `inner` -> host callback in two units; the callback walks with `Elm::StackUnwind::Cursor` in `Walk::Unwinder` mode and sees both JIT return addresses, then the test's frame |
| `JitLink/exceptionCrossesJit` | 1 | IR `jit_outer` (`uwtable`) calls a host function that throws `std::runtime_error("x")`; caught in the test |
| `JitLink/teardownDeregisters` | 1 | after destroying the engine, `unw_get_proc_info` at the old `jit_outer + 1` fails |
| `JitLink/linkPluginsNeedJITLink` | 1 | a factory is called once, before the first link, with a non-null layer; under RuntimeDyld `create` fails with `linkPlugins needs the JITLink linker` |
| `JitLink/debugPluginNoHang` | 1 | Linux: `linkPlugins` with `llvm::orc::ELFDebugObjectPlugin` (the plugin that blocks on its own allocation); a lazy run of the GC module finishes within 30 s under a watchdog. It documents that the synchronous mapper does not deadlock; 13 does not ship this plugin (requirement) |
| `JitLink/linkerSelection` | 1 | `parseJITLinker("rtdyld")`, `("jitlink")`; `("x")` fails naming `ECO_JIT_LINKER`; `selectJITLinker(JITLink)` is an error on Windows; `defaultJITLinker()` matches the platform default of steps 5-7 |
| `JitLink/appleUnwindApi` | 6 | macOS: `__unw_add_find_dynamic_unwind_sections` found by `dlsym` |
| `JitLink/farCallThroughStub` | 6 | macOS (runs on Linux too): two units forced more than 128 MiB apart in the slab (a test-only filler reservation), one calls the other: the program returns the expected value |

Kept green (step 0 on RuntimeDyld; from step 2 on both linkers until step 7): 08's suites, the
codegen suites, the JIT E2E suites (lazy and `--eager`), `build/test/stress-test` and its
tiny-nursery run, `run-eco-run-tests`, `run-jit-run-e2e-quick`, `run-jit-run-e2e` with 06's legs
(on the user's go).

## Acceptance criteria

Either outcome:

- [ ] Step 0 record in this plan: assertion mode, `nproc`, input, 08's cap and unit statistics,
      every row, the rule's verdict (`GO with configuration <X>`, `NO-GO` or `not evaluated`).
- [ ] `eco-jit-link-bench emit` and `link` work as 0.1 states; `s0-1-absent.txt` holds `0`.
- [ ] `build/test/test --filter JitObjectEvents` passes; 0.7's logs have 08's totals and no `FAIL`.
- [ ] Step 8 front matter and index row; `/work/commit.txt` without attribution trailers.

GO only:

- [ ] `--filter JitLink` and `--filter JitObjectEvents` (both linkers) pass on Linux, and on macOS
      after step 6; the bogus-linker check fails as stated; `s1-verify.txt` shows the slab's
      `JitCode` registration and the link lock.
- [ ] Step 2: under `ECO_JIT_LINKER=jitlink`, `build/test/test` (lazy and `ECO_JIT_EAGER=1`),
      the smallest-unit leg, `stress-test` (both heaps), `run-eco-run-tests`,
      `run-jit-run-e2e-quick` have RuntimeDyld's totals; `s2-walkcheck-count.txt` is `0`; the
      no-`parse` grep is empty. On the user's go: `run-jit-run-e2e` with 06's legs, and `full`.
- [ ] Step 3 PASS, or `not evaluated` without a bootstrap and the plan `partial`.
- [ ] Step 4's line printed by the user, or owed.
- [ ] Linux default JITLink (step 5); Apple default after step 6, or owed.
- [ ] Step 7's criteria met before any deletion; Windows still builds on RuntimeDyld.
- [ ] The CGEN_105 row has 6 fields.

## Invariants and documentation

Constraining rows: HEAP_020 (roots from LLVM stack maps); HEAP_098; HEAP_100
`StackMapSections` (07's items 1-4: Design 4); HEAP_101 `JitFrameWalk` (14); HEAP_102
`JitLazyResolve` (08: M33d-f; Designs 1 and 8 keep its order); CGEN_073 (frame pointers);
CGEN_102 `JitSymbolResolution` (04); CGEN_103 `ObjectFlavour` (08; step 7 drops its
`dwarfUnwindAlways` clause); CGEN_106 `JitLazyUnits` (08: the stub object and data unit Design 7
links); REP_* unchanged.

Row to add on GO only (M1; six fields, no `;` inside a field):

```
CGEN_105;MLIR_Codegen;JitLinkLayer;enforced;JITLINK LAYER (added via plans/eco-run-jit-09-jitlink.md). When EcoJIT links with JITLink (ECO_JIT_LINKER; the default on Linux and, after a Mac run, on macOS), each object (the stub object, the data unit, each lazy unit) is linked by one EcoJIT::linkObject call holding the engine's link lock, with one lookup of its anchors on the calling compile thread (InPlaceTaskDispatcher), never a batch of objects in one lookup, so a link's stack use is bounded and no other thread's unit is linked inside it. Every allocation comes from the engine's one code slab (SlabJITLinkMapper over eco::jit::CodeSlab under MapperJITLinkMemoryManager with page granularity: one reservation per object with its stubs and GOT), so PC32 references from units to the data unit and calls to stubs reach and the slab range registered in StackUnwind JitCode covers all JIT code; each allocation is finalised alone and synchronously. The mapper makes final protections and the instruction cache coherent, then runs the finalize allocation actions in this order: stack map section added to Elm::StackMap (borrowed; kept alive by a PrePrune keep-alive symbol), eh-frame registered (Linux: eco_jit_register_eh_frame_section calling LLVM libunwind's __unw_add_dynamic_eh_frame_section or per FDE, never LLVM's stock registrar), JitObjectListener events; all before linkObject returns and so before the lazy engine writes any slot of the unit (M33f). Deallocation actions undo them in reverse on every path that frees memory. The engine uses the inactive platform (no stock eh-frame plugin, no initializers);runtime/src/jit/EcoJITLink.cpp, runtime/src/jit/EcoJIT.cpp, test/codegen/JitLinkTest.cpp
```

## Risks and fallbacks

| risk | how it shows | what to do |
|---|---|---|
| The LLVM rebuild of M31 U4 has not happened | `assertions=ON` in step 0's rows; the stub object and data unit quadratic (spike 3) | measure all of A-D (0.3); a NO-GO on `ON` is re-measured on the rebuilt LLVM before it stands |
| Page-granular reservations waste slab with tiny units | rule item 4; `slab_bytes` per unit in the record | spike 3 shows JITLink below RuntimeDyld per object; if not, a packing mapper is a later plan (Julia's history says it is hard: `6fa0e756d1`-`987e0f531b`) |
| A batch of objects in one lookup (a future change to `--eager` or the cache) | stack overflow on a compile thread; `JitLink/oneGraphPerLink` fails | keep one object per `linkObject` (CGEN_105) |
| 08's compile threads keep musl's default stack | step 4 crashes in lowering or linking | an explicit stack size on 08's threads (report to the master) |
| `ELFDebugObjectPlugin` or a batching mapper added later | a hang at the first link with the debugger gate on | `JitLink/debugPluginNoHang`; 13 uses Julia's direct registration |
| `UnwindInfoRegistrationPlugin` fails on the Mac | step 6 items 1, 2, 4 | Design 5's fallback |
| JITLink rejects a relocation in some program | link error, M33g status 125 naming it | the parity gate finds it; change 08's flavour or patch eco's LLVM |
| Hardened Runtime on macOS | `mprotect` to RX fails | `MAP_JIT` in 08's slab, `pthread_jit_write_protect_np` around writes, the `allow-jit` entitlement |
| Two libunwind copies in the musl image | step 4 fails | link only LLVM's `libunwind.a` (13) |
| The bench's JITLink engine differs from `EcoJIT`'s | step 3's `JIT link (JITLink)` sub-phase far from step 0's per-unit numbers | both use the same `EcoJITLink.cpp`; a difference above 1.5x goes to the master before step 5 |
| No bootstrap | 0.2 | step 0 `not evaluated`; 0.6 lands; the plan stays `partial` |

## Contract changes

1. **M33f, step 5 (instruction cache).** Under JITLink the cache is made coherent by the memory
   mapper together with the final protections, before the registrations of steps 2-4, not after
   them. Proposal: the contract says "the instruction cache is made coherent before the slots are
   written" instead of fixing its place between 4 and 6. Nothing can reach the code before the
   slots, so the change is not observable. This plan assumes the proposal.
2. **Links are serialised** (Design 8). The contract (3.5) lets several compile threads lower at
   once; it does not say whether they link at once. This plan requires one link at a time per
   engine, on both linkers, because of the RuntimeDyld listener order (Current state) and
   in-place dispatch. Proposal: add to 3.5 "lowering is parallel; linking and publishing are one
   unit at a time (09, CGEN_105)".
3. **One object per lookup, also in `--eager`.** Proposal for 3.8: `--eager` lowers in parallel and
   links unit by unit; a single lookup of many objects needs about 2-5 KiB of stack per object
   (spike 3), which a compiler-sized program would overflow on both linkers.

Requirements on plans that land after this one (M29):

- **10:** uses `EcoJITOptions::linker`, `EcoJIT::linker()`, `selectJITLinker`, `ECO_JIT_LINKER`;
  its per-unit transform runs inside `linkObject`; exists only on GO.
- **11:** keys `ECO_JIT_LINKER` and the linker `selectJITLinker` returns (`rtdyld` on NO-GO);
  with configuration B-D, the two lowering parameters reach its key; a cached unit is linked by
  the same `linkObject` call, one object per call; warm-hit numbers state the assertion mode.
- **12:** any re-lowering of a unit on the same slots links through `linkObject` (one object, the
  link lock, the same actions); no reservation of its own.
- **13:** perf map and crash-report code map through `objectListeners` (both outcomes), one event
  per object from compile threads; jitdump and debugger registration through `linkPlugins` under
  JITLink only (GO; ask `selectJITLinker` first); debugger registration behind its gate
  (`ECO_RUN_DEBUGGER`), off by default, and **not** through `ELFDebugObjectPlugin` (it allocates
  its copies in the code slab, against M24, and blocks the link thread on its own allocation,
  `ELFDebugObjectPlugin.cpp:245-247`, `:346-356`): register a patched copy outside the slab with
  `llvm_orc_registerJITLoaderGDBAllocAction`, as Julia `8568afad4b` does; plugin factories do
  their lookups at creation, never inside a link (Julia `4acab830b6`); `eco-run --help` lists
  `ECO_JIT_LINKER` (GO); the musl bundle links one libunwind.

## Open questions for the master

1. **08's names.** This plan assumes `EcoJIT::linkObject(buffer, anchors)` and 08's preparation,
   stub-object, data-unit and unit-lowering functions (marked "A"). Options: (a) 08 adopts these
   shapes; (b) 09 maps to 08's at step 0 (the plan says how). Recommendation: (b); the plan
   assumes it.
2. **A finding for 08 (not a requirement, M29):** on RuntimeDyld the stack map listener runs after
   `notifyEmitted` (`RTDyldObjectLinkingLayer.cpp:381-397`), so concurrent links can break M33f;
   08 should serialise links (this plan's step 0.6 adds the lock if 08 did not). Also: 08's
   `--eager` should link one unit per lookup (spike 3: 847 KiB of stack for 384 objects in one
   lookup even under RuntimeDyld), and 08's compile threads need an explicit stack size on musl.
