---
status: partial
updated: 2026-12-18
remaining: "the held gates on the user's go: check-public-unwind on the static musl build and membarrier under Docker's seccomp profile (the Docker check), the whole test binary and stress-test, full, bootstrap; everything else is done (As built)"
---

# `eco run` tiering 03: publication while the mutator runs

Step 03 of the series indexed in `plans/eco-run-tiering.md` (the index; its Part 3 is the
contract and wins on any name, constant or rule unless "Contract changes" below says otherwise and
the index is updated in the same change). It builds the mechanism of plan 14 Appendix A.5 and A.6:
link a tier-1 object and redirect its unit's slots **while the mutator runs JIT code and may be
walking its own stack in a collection**, without touching `runtime/src/allocator/`.

"Verified" means read in the code on 2026-12-18. Line numbers are of the tree of that day. Anything
not checked is marked **UNVERIFIED**.

---

## Goal

After this step the engine can publish a tier-1 object of a unit at any moment after `start()`,
from any thread that is not the mutator, with the mutator running:

1. **Placement.** `CodeSlab` and `EcoJIT::linkObject` take a `LinkPlacement`. `FreshPages` puts
   the link's code on pages that hold no published code, so the link never changes the protection
   of a page the mutator may be executing (the packed slab's hazard, HEAP_102).
2. **`LazyEngine::publishHot`**: the checks, the `FreshPages` link, the publication hook, the
   cross-core barrier, the slot redirects, in the order of the new HEAP_105.
3. **`StubBlock::redirect`**, one release store into a slot that already holds a body.
4. **`CoreSync`** (`membarrier` with `SYNC_CORE`), registered by `start()` when
   `LazyEngineOptions::coreSync` is set.
5. **The publication hook** (`LazyEngine::PublishHook`), called by both publication paths.
6. **`kTierSlabReserve`.**
7. **The public-libunwind check**: the GC walk steps record-less JIT frames, and in check mode
   every frame, with the libunwind that compile thread 0 registers tier objects' FDEs with. This step shows, at
   configure time, that its FDE cache is lock-protected. Where it is not, it refuses hot
   publication.
8. **Tests** that call the engine API directly (a mutator calling functions in a loop through
   live tier-0 frames, GC included, while another thread publishes and redirects) under
   `ECO_GC_WALK_CHECK=1` and the tiny nursery on both linkers, and the new standalone TSan target
   `jit-tier-tsan`.

For **every structure a tier publication writes**, Design 6 names every reader (the mutator
executing code, the mutator's GC walk, the unwinders, the crash handler in a signal, tooling),
with file:line, and argues the safety. Each argument is tied to a test in "Tests".

### Non-goals

- No tier jobs, no scheduler change, no tier state, no queue, no `--tier` flag, no unit-log rows,
  no report rows (05, 06). Nothing calls `publishHot` in shipped code after this step. Tiering
  stays off and unreachable.
- No change to lowering. Tier-0 objects and AOT objects stay byte-identical.
- No change under `runtime/src/allocator/`. `StackMap.cpp` and `StackUnwind.cpp` are only read,
  and the TSan target compiles `StackMap.cpp` unchanged.
- No unit-cache use (07), no tooling names (08), no exit protocol for tier jobs (06).
- macOS arm64 and Windows: `publishHot` refuses there (`HotPublication::Platform`, Design 4).

---

## Depends on / provides

### Depends on

- **01** (decision record): D2. This plan builds **(a) `FreshPages` for every tier link** in its
  main line. Design 8 adds the **(a')** path ("packed at a demand pause") as steps 9a-9b, built
  only if 01 chose P6. D3 does not matter here.
- **02** (landed): `runtime/src/jit/EcoTiering.h` (with `kTierUpLevel`), `eco::kLazyBodyPrefix`
  and `eco::kHotBodyPrefix` (`EcoObjectLowering.h`), `UnitRequest::bodyPrefix`,
  `hotUnitRequestFor(plan, u, lowering)`, `LoweredUnit::abiStable` / `abiChanged`, and
  `renameLazyUnitBodies` with the prefix. 03's tests lower tier-1 objects with
  `hotUnitRequestFor` on the module of `LazyEngine::buildUnitModule(u)` (base facts). That is
  enough to test publication, which does not depend on which facts built the object (D13 is 06's
  concern in the engine).

### Provides (exact names; the index's Part 3.1 unless marked *new*)

| name | where | used by |
|---|---|---|
| `eco::jit::LinkPlacement { Packed, FreshPages }` | `CodeSlab.h` | 06 |
| `CodeSlab::prepareLink(uint64_t bytes, LinkPlacement placement = LinkPlacement::Packed)` | `CodeSlab.h` | `EcoJIT` |
| `EcoJIT::linkObject(object, anchors, LinkPlacement placement = LinkPlacement::Packed)` | `EcoJIT.h` | `publishHot` |
| *new* `EcoJIT::slabNeed(const llvm::MemoryBuffer &object, LinkPlacement placement) -> llvm::Expected<uint64_t>` | `EcoJIT.h` | `publishHot` (slab reserve) |
| `LazyEngine::publishHot(uint32_t unit, LoweredUnit lowered) -> llvm::Error`; under D2 (a') only, `publishHot(unit, lowered, LinkPlacement placement = FreshPages, const PauseHold *hold = nullptr)` (Design 8; index 3.1) | `EcoLazyEngine.h` | 06 (compile thread 0 only, R-A), 07 |
| `LazyEngine::PublishHook` = `std::function<void(uint32_t unit, int tier, uint64_t codeLo, uint64_t codeHi)>`; *new* `LazyEngine::addPublishHook(PublishHook)` (before `start()` only); *new* `LazyEngineOptions::publishHooks` and `LoadOptions::publishHooks` (registered by `create`, R-D); *new* `LoadOptions::beforeStart` (test seam between `create` and `start()`) | `EcoLazyEngine.h`, `EcoProgramLoader.h` | 05 (`UnitCodeIndex`, inside `create`), tests (through `LoadOptions`) |
| `StubBlock::redirect(uint32_t i, uint64_t body)` | `EcoStubBlock.h` | `publishHot` |
| *new* `eco::jit::slotLoad` / `slotStore` (LLVM-free, header-only) | new `runtime/src/jit/EcoSlot.h` | `StubBlock`, `jit-tier-tsan` |
| `eco::jit::CoreSync` with `static bool registerProcess()`, `static void beforeRedirect()`, *new* `static bool registered()`, *new* `static bool publicUnwinderLocked()` | new `runtime/src/jit/EcoCoreSync.{h,cpp}` | engine, 06 |
| `LazyEngineOptions::coreSync` (`bool`, default `false`) | `EcoLazyEngine.h` | 06 sets it from the policy |
| *new* `enum class HotPublication { Off, Ready, NoMembarrier, UnwinderUnlocked, Platform }`, `LazyEngine::hotPublication() const` | `EcoLazyEngine.h` | 06 maps it to `TierOff` (Design 4) |
| `kTierSlabReserve` = 64 MiB (*provisional*) | `EcoTiering.h` | `publishHot`, 06, 09 |
| CMake result `ECO_PUBLIC_UNWIND_LOCKED` (0/1) and target `check-public-unwind` | `cmake/LLVMLibunwind.cmake`, new `test/scripts/check-public-unwind.sh` | `EcoCoreSync.cpp`, `check` |
| test cases `JitTier/*`, fixture `test/jit/tier_redirect.mlir` (+ generator), target `jit-tier-tsan` | `test/jit/JitTierTest.cpp`, `test/jit/gen_tier_redirect.py`, `test/jit-tier-tsan/` | 05 extends `jit-tier-tsan` with `UnitCodeIndex` |
| HEAP_105 `JitHotPublication`; HEAP_102 and HEAP_101 amended | `design_docs/invariants.csv` | 06 amends HEAP_102 again |

---

## Current state (verified 2026-12-18)

### 1. The packed slab and its window

- `CodeSlab` packs the code of all objects from the slab's bottom and data from its top
  (`CodeSlab.h:13-19`). The file comment states the hazard: "A page may hold code of a unit that
  is already published, so while a link runs no thread may execute JIT code"
  (`CodeSlab.h:21-26`).
- `prepareLink(bytes)` (`CodeSlab.cpp:164-188`) makes code pages writable **from
  `roundDown(low_, page)`**, the page holding the current code end (`:171`, `:173`), up to `bytes`
  beyond it. It records the window as `[codeWritableLo_, codeWritableHi_)` (`:176-177`), and
  makes only *newly* mapped pages at the top writable for data (`:179-186`). Data pages are never
  made executable again: "data stays writable" (`:152`).
- `allocateCode` (`:116-130`) packs at `roundUp(low_, align)` and changes no protection inside the
  prepared window (`prepared`, `:125`). `sealCode` (`:132-140`) and `endLink` (`:190-206`) make
  code pages read-execute, `endLink` from `roundDown(codeWritableLo_)` to `roundUp(low_)`
  (`:197-198`), and invalidate the instruction cache (a no-op on x86-64).
- `allocate` (`:103-114`) hands out whole pages from `roundUp(low_, page)`. Only the stub block
  uses it in the engine.
- Every `CodeSlab` member that touches `low_`, `high_`, `dataMapped_` or the window holds `mutex_`
  (`CodeSlab.h:129-135`).

### 2. `EcoJIT::linkObject`

`EcoJIT.cpp:722-830`: transform. It refuses `.ctors`, `.preinit_array`, `.init_array.*` and
`__mod_init_func`, but **not `.init_array` itself**, which the lazy engine runs (`:739`,
`refusedInitSection` `:455-468`). Then the capacity check `slabBound(obj) > freeBytes()`
(`:742-744`, `slabBound` `:412`), `prepareLink(need)` (`:748`), `addObjectFile` + one lookup
(`:794-804`), the finalised check, `endLink` (`:818-821`), the unwind check (`:822-827`), then
`publishLinked` (`:829`). `publishLinked` (`:845-880`) adds the stack-map section with
`Ownership::Borrow` (`:856-858`), records its id under `sectionsMutex_` (`:861-862`), then calls
the object listeners (`:877-878`). A failure removes the tracker and closes the window (`failed`,
`:784-793`).

- **RuntimeDyld**: `EcoSectionMemoryManager` (`:186-259`) allocates code with `allocateCode` and
  data with `allocateData` (`:203-213`). It registers FDEs one at a time with the public
  libunwind's `__register_frame` (`forEachFde`, `:142-174`, the call at `:169`) and seals in
  `finalizeMemory` (`:215-231`). On failure its destructor fills unsealed code with `0xcc` and
  seals it (`:195-201`).
- **JITLink**: one `ObjectLinkingLayer` per engine over **one** memory manager built with
  `SlabLayout::Packed` (`EcoJIT.cpp:580-591`, the choice at `:585`). The packed path allocates
  code with `allocateCode` and data with `allocateData` (`EcoJITLink.cpp:212-226`). `finalize`
  sets the final protections first and then runs the allocation actions (`:78-100`). The
  EH-frame action calls `__unw_add_dynamic_eh_frame_section` (`:454-474`, the call at `:458`) or
  `__unw_add_dynamic_fde` per FDE. `abandon` traps and seals the code (`:102-123`).
  `SlabLayout::Pages` (`:195-211`) exists and is used only by `eco-jit-link-bench`
  (`eco_jit_link_bench.cpp:434, 770`). It takes `slab.allocate` pages from the bottom for
  **every** segment, data included, and sets per-segment protections in `protectFinal`
  (`:134-153`).

### 3. Today's publication and its guard

`LazyEngine::linkAndPublish` (`EcoLazyEngine.cpp:1108-1242`):

- It aborts if `loaded_ && parked_ == 0` (`:1112-1119`), then takes `linkMutex_` (`:1120`).
- Checks: an external `__eco_body.` name is refused (`:1141-1144`, a string literal that 02 moves
  to `kLazyBodyPrefix`). Then the program-names / slot check and `checkUnitSymbols`
  (`:1145-1151`), and the GC-leaf ledger check (`:1152-1153`).
- `linkObject(object, lowered.bodies)` (`:1158`). Then the ledger commit (`:1176`), the
  initialisers (`:1183-1187`), the body addresses from the object's symbols (`:1189-1205`), the
  unit-log rows (`:1207-1226`), and one release store per member (`:1228-1232`).
- `resolve` holds a `MutatorParked` scope around `demand` (`:1254-1257`). It then runs
  `serializeInstructionStream()` (`:1260`, `cpuid` on x86-64, `EcoJitResolver.cpp:195-207`) and
  returns `slotValue(i)` (`:1261`).
- `MutatorParked` counts scopes in `parked_` (`EcoLazyEngine.h:228-238`). The engine's link state:
  `linkMutex_`, `ledger_` (guarded by it), `loaded_`, `parked_` (`EcoLazyEngine.h:339-342`).
  `loaded_ = true` at the end of `start()` (`EcoLazyEngine.cpp:768, 913`).
- `LazyEngineOptions` has no `coreSync` field (`EcoLazyEngine.h:89-103`).
- The test `JitLazy/LinkNeedsParkedMutator` pins the abort (`test/jit/JitLazyTest.cpp:513-534`).
  `JitLazy/NoGcInResolve` checks that `EcoJitResolver.cpp.o`, `EcoUnitScheduler.cpp.o` and
  `EcoLazyEngine.cpp.o` reference no allocator entry point (`:538-558`).

### 4. Slots

- A stub is `jmp *slot(%rip)` (`EcoStubBlock.h:20`). Slots are 8-byte words, 8-aligned, from a
  page-aligned base (`slotAddress`, `EcoStubBlock.cpp:267-269`).
- `slotValue` is an acquire load and `publish` a release store, both through `std::atomic_ref`
  (`EcoStubBlock.cpp:276-284`). There is no `redirect`.
- Calls between units load `__eco_slot.n` with an aligned volatile 8-byte load and call through
  it (`EcoBackend.cpp:950-951`).
- The only readers of slots in C++ are `resolve` (`EcoLazyEngine.cpp:1261`) and `describe` /
  symbol export, which read addresses, not values (`EcoStubBlock.cpp:300`,
  `EcoLazyEngine.cpp:831`). Verified with `grep slotValue|slotAddress|->publish(` over
  `runtime/src`. The crash reporter reads no slot (Design 6, R-crash).

### 5. The GC walk and the public libunwind

- `JitCode` ranges (`StackUnwind.cpp:36-129`) live in a plain `std::vector` with plain bounds
  (`:55-61`, `:95-101`), with **no synchronisation**. The engine adds one `Code` range for the
  whole slab, one for the stubs and one for the resolver in `start()` before any program runs
  (`EcoLazyEngine.cpp:845-857`). Units "add no range" (comment `:846-848`). The ranges are
  removed only in `~LazyEngine` (`:383-385`).
- The fast walk (`stepHost`, `StackUnwind.cpp:418-438`) steps a JIT frame without a stack-map
  record with **one step of the public libunwind** (`publicStep`, `:346-366`, called at `:422`).
  The slow, all-unwinder walk steps every frame with the public libunwind (`unw_step`, `:440`).
  The private copy (`ecopu_*`, `:22-25`; `cmake/EcoPrivateUnwind.cmake:1-3`) never sees JIT FDEs.
- Walks run on the mutator only. A collection takes one `StackMapLookup` per walk
  (`ThreadLocalHeap.cpp:1573-1577`). With `ECO_GC_WALK_CHECK` both walks run at every collection,
  and a check walk runs at every entry to `eco_jit_resolve` (`ThreadLocalHeap.cpp:1755-1758`,
  `:1792`; called at `EcoJitResolver.cpp:219`). `walkCheckEnabled` reads the variable **once per
  process** (`ThreadLocalHeap.cpp:52-63`).
- `StackMap::addSection` and `lookup()` are concurrent-safe by immutable snapshots
  (`StackMap.hpp:262-279`, `:333`, `:377`; HEAP_100). `testAddsWhileWalksRun`
  (`test/allocator/StackMapTest.cpp:1284`) covers adds during walks.
  "A process must not fork while a thread is inside `addSection`" (`StackMap.hpp:276-277`).
  Process creation in the runtime is `posix_spawn` (`runtime/src/platform/Spawn.cpp:686`). No
  `fork()` call exists in `runtime/src` or the kernel folders (grep), except the GC fork layers
  for tests (`GCFork.hpp`).

### 6. Which libunwind, and is it locked

- The public libunwind is `eco::llvm_libunwind`: the shared `libunwind.so` in dev builds, the
  static `libunwind.a` under `ECO_STATIC` (`cmake/LLVMLibunwind.cmake:103-117`). In this
  container: `LLVM_LIBUNWIND_LIBRARY=/opt/llvm-mlir/lib/x86_64-unknown-linux-gnu/libunwind.so`
  (`build/CMakeCache.txt:559`).
- **Verified in this container's binaries:** `nm -D libunwind.so.1.0` lists undefined
  `pthread_rwlock_rdlock`, `pthread_rwlock_wrlock` and `pthread_rwlock_unlock` (`@GLIBC_2.34`),
  and `nm libunwind.a` lists the same three undefined, with no weak `pthread_create` / `pthread_once`.
  So the glibc build was compiled with threads and takes a reader-writer lock.
- **Verified at source level for the pinned commit** (2026-12-18, index D14 / Part 9 U2;
  `deps/versions.env`: `LLVM_COMMIT=8d4fc8f1d17e64e1826346a0230a87b50ec371e4`; copies of the files
  read are in `/tmp/ecorun/d14/`). `libunwind/CMakeLists.txt:56-57`: `LIBUNWIND_ENABLE_THREADS`
  defaults ON, `LIBUNWIND_WEAK_PTHREAD_LIB` OFF; `_LIBUNWIND_HAS_NO_THREADS` is defined only when
  threads are off (`:318-319`). `src/RWMutex.hpp` (the non-weak branch) then uses plain
  `pthread_rwlock_{rdlock,wrlock,unlock}` on one static `DwarfFDECache<A>::_lock`.
  `src/UnwindCursor.hpp:183-257`: `findFDE` holds the shared lock for its linear scan (`:183-192`);
  `add` (`:200-224`), `removeAllIn` (`:230-240`) and `iterateCacheEntries` (`:253-257`) hold the
  exclusive lock. `add` grows the buffer with `malloc` (x4) under it. `getInfoFromDwarfSection`
  caches a found FDE with `add` (`:1848`), and the no-static-info path looks up dynamic FDEs with
  `findFDE(kSearchAll, pc)` (`:2998-2999`), decoding the FDE after the lock is released.
  `src/libunwind.cpp`: `__unw_add_dynamic_fde` (`:358-374`) decodes one FDE outside the lock and
  calls `add` once (group = the FDE's own address); `__unw_add_dynamic_eh_frame_section`
  (`:382-402`) walks the section outside the lock, decoding each FDE and calling `add` once per
  FDE (group = the section start), skipping CIEs, and returns silently at the first entry it
  cannot parse (FDEs added before it stay); `__unw_remove_dynamic_eh_frame_section` (`:404-408`)
  removes the whole section with one `removeAllIn`, i.e. one exclusive hold over a pass of the
  whole cache. `__register_frame` (`src/UnwindLevel1-gcc-ext.c`) was not among the files read:
  Step 1 records its file:line.
- **Verified for static musl** (2026-12-18, index D14 resolved): the image's archive is built by
  `docker/llvm-alpine.Dockerfile:84` with `LLVM_ENABLE_RUNTIMES="libunwind"` and no thread option,
  so with the lock. `docker/static-build.Dockerfile:246` searches `/opt/llvm-mlir/lib/*/libunwind.a`,
  `/opt/llvm-mlir/lib/libunwind.a` and `/usr/lib/libunwind.a` (Alpine's `llvm-libunwind-static`,
  also reachable through `-unwindlib=libunwind` in the release preset, `CMakePresets.json:190`);
  the latter is built by aports `main/llvm-runtimes/APKBUILD`, which sets only `LIBUNWIND_SYSROOT`
  and `LIBUNWIND_HAS_NODEFAULTLIBS_FLAG=OFF` (master, 23.1.7; 3.22-stable, 20.1.8), so it has the
  lock too: whichever archive the static link resolves, it is locked. Binary: the 0.2.0-rc1 static
  musl bundle (built 2026-11-01, before the LLVM 24 upgrade) ships `lib/eco-runtime/libunwind.a`,
  which is `${LLVM_LIBUNWIND_LIBRARY}`, the archive the static binaries link
  (`CMakeLists.txt:828-835`, `cmake/LLVMLibunwind.cmake:103-108`); its `libunwind.cpp.o` has strong
  undefined (`U`) `pthread_rwlock_rdlock`, `_wrlock`, `_unlock`, and the bundle's musl `libc.a`
  defines them (weak aliases of the strong `__pthread_rwlock_*` in `pthread_rwlock_*.lo`; no stub
  definitions). **Not done:** no static musl binary built from today's tree was inspected or run
  (no musl toolchain or Docker here; the rc1 `eco` is stripped), so `check-public-unwind` on the
  musl archive in the static Docker check stays the per-build confirmation, and
  `ECO_PUBLIC_UNWIND_LOCKED` / the `Platform` fallback stay as the net.
- `check-private-unwind` exists and runs in `check` (`cmake/EcoPrivateUnwind.cmake:70-75`).
  Nothing checks the public copy.

### 7. Tooling and the crash handler

- The code map: `publishCodeSegment` is one writer (callers hold their mutex), with stores
  released before the count is raised (`JitCodeMap.cpp:48-66`). `findJitCode` is lock-free and
  acquire-only (`:68-89`), and is read by the crash handler (`JitCrashReport.cpp:375`). The
  writer is `CodeMapListener::objectLinked` under `mu_` (`JitTooling.cpp:195-235`). The perf map
  is written under `perfMu_` (`:278`). The GDB descriptor is written under `gDescriptorMu`
  (`JitDebugRegistration.cpp:104-114`).
- `JitCrashReport.cpp` calls no libunwind function (`grep unw_|_Unwind` finds none). It walks
  frame records (SYS_011).
- glibc `backtrace()` appears in diagnostics only (`RuntimeExports.cpp:1620, 1635`,
  `ThreadLocalHeap.cpp:255`, `NurserySpace.cpp:1126, 1196, 1306`). HEAP_101's clause "registered
  ... for ... crash reports" has no counterpart in `JitCrashReport.cpp` (Index issues).
- **Which unwinder exceptions and `backtrace()` use (verified 2026-12-18 on the built `eco-run`,
  Part 10 B5).** `ldd` lists `libunwind.so.1` ahead of libstdc++ and libgcc_s, and
  `LD_DEBUG=bindings` shows libstdc++'s `_Unwind_RaiseException` / `_Unwind_Resume` and
  libgcc_s's `_Unwind_Find_FDE` bound to LLVM's `libunwind.so.1`, as are eco-run's own
  `__register_frame`, `_Unwind_Backtrace` and `unw_step`. So every C++ throw on any thread and
  glibc `backtrace()` (libgcc_s's `_Unwind_Backtrace` → `_Unwind_Find_FDE`) read LLVM
  libunwind's `DwarfFDECache`, the same structure the JIT registers FDEs in. Static musl links
  `libunwind.a` with static libc++ (`cmake/LLVMLibunwind.cmake:103-117`): one unwinder there too.
- **What the lock covers (binary evidence, `libunwind.so.1` imports and disassembly).** The write
  lock is taken per `DwarfFDECache::add`, i.e. per FDE, not once per object (RuntimeDyld
  registers each FDE with `__register_frame`, `EcoJIT.cpp:142-174`; JITLink uses
  `__unw_add_dynamic_eh_frame_section` or one `__unw_add_dynamic_fde` per FDE,
  `EcoJITLink.cpp:454-474`). `add` may call `malloc` while holding it (buffer growth). A reader
  also writes: `getInfoFromDwarfSection` caches an FDE it found by `add`, so M itself takes the
  write lock during a step. `findFDE` is a linear scan of every cached entry, so each tier
  object's FDEs lengthen every later lookup by M's walk and by every throw.

### 8. Kernel, `membarrier`

- `/usr/include/linux/membarrier.h:89-115` documents `MEMBARRIER_CMD_PRIVATE_EXPEDITED_SYNC_CORE`
  and its registration command. Expedited commands "never block". Non-running threads "issue
  core serializing instructions before they resume user-space execution". The container's kernel
  is 6.12.90.
- Whether Docker's default seccomp profile allows `membarrier`, and whether the static musl image
  has `<linux/membarrier.h>`, is **UNVERIFIED**.

### 9. Tests infrastructure

- TSan targets are standalone g++ projects (`test/CMakeLists.txt:674-690`;
  `test/jit-codemap-tsan/CMakeLists.txt`: LLVM-free sources, `-fsanitize=thread -O1 -g -UNDEBUG`).
- JIT tests run each case that loads a program in a forked child (`test/jit/JitLazyTest.cpp:1-3`).
  Per-linker cases follow `JitObjectEventsTest.cpp`'s `gLinker`.
- A program run with a heap uses `eco::runProgram` with `ProgramHooks`, as `EcoRunner` does
  (`runtime/src/codegen/EcoRunner.cpp:150-181`).
- The GC fixture `test/eco-run/mlir/init_globals_gc.mlir` builds a tuple with
  `eco.construct.tuple2`, calls `eco_minor_gc` while the tuple is live in the frame, and checks
  it with `eco.project.tuple2`.
- The tiny nursery is `test/support/heap-tiny-nursery.json` (16 KiB buffers, 16 blocks).
- The JIT sources of the engine are compiled in `EcoProgramLoader` (`runtime/src/codegen/CMakeLists.txt:824-839`).
- `Unit::pinned` is at `EcoUnitPlan.h:71`, and `UnitState` at `EcoUnitScheduler.h:58`.
- The test binary takes `--filter <pattern>` (`test/main.cpp:387, 435`).

---

## Design

### 1. Fresh pages by moving the code end to a page boundary (both linkers)

`CodeSlab::prepareLink(bytes, LinkPlacement::FreshPages)` does, under `mutex_`, **one thing
before today's body**: `low_ = roundUp(low_, page)`. The bytes between the old code end and the
boundary are never handed out (at most one page minus 16 bytes per tier link). Everything after
that is today's code unchanged:

- The code window starts at `roundDown(low_, page) == low_`, a page that holds nothing.
- `allocateCode` packs inside the window with no protection change.
- `sealCode`, `endLink`, the RuntimeDyld destructor's trap path and JITLink's `abandon` /
  `protectFinal` only touch pages from `low_` (the fresh boundary) upward.
- Data still packs at the top, on pages that stay read-write and are never re-protected.

So **a `FreshPages` link changes the protection of no page that holds code reachable by any
slot, stub or return address**. This holds by construction for both linkers, because both
already allocate code through `allocateCode` inside the window (`EcoJIT.cpp:203-209`,
`EcoJITLink.cpp:212-226`). **`EcoJITLink.cpp` does not change.**

A later `Packed` link (a demand link, mutator parked) packs after the tier object's last byte,
on its last page. That is sound for the same reason every packed link is sound today.

**Rejected: JITLink's `SlabLayout::Pages` per link** (the index's wording, Index issue I1):

- `linkObject` would have to skip `prepareLink`/`endLink` for such a link. Otherwise `endLink`
  (`CodeSlab.cpp:197-202`) re-protects as read-execute every page from the window start to
  `roundUp(low_)`, including the Pages layout's data segments (`EcoJITLink.cpp:195-211` puts data
  at the bottom too).
- The memory manager is built once per engine with one layout (`EcoJIT.cpp:585`), so the layout
  would have to travel per link (through `LinkRecord`).
- RuntimeDyld has no page layout at all and needs `CodeSlab` placement anyway.

One mechanism for both linkers gives the same layout under both: each tier object's code starts
on its own page, and its data is packed at the top. That is what 01's P5/P7 measure as "fresh
pages". **Rejected: a dual mapping** (D2 (c)): every link changes, and `memfd` under musl and
seccomp is UNVERIFIED. **Rejected: a safepoint hand-shake** (D2 (b)): it touches
`runtime/src/allocator/`.

`EcoJIT::linkObject(object, anchors, placement)`:

- It passes `placement` to `prepareLink`.
- Under `FreshPages` it also refuses an object with any `.init_array` section, before the window
  opens. Nothing could run its initialisers in order while JIT code runs (CGEN_107 already forbids
  them in tier-1 objects; this is defence in depth).
- The capacity check uses `slabNeed(object, placement)`: `slabBound` plus one page under
  `FreshPages`.
- `linkDataObjects` stays `Packed`.

### 2. `publishHot`: checks, then the HEAP_105 order

`llvm::Error LazyEngine::publishHot(uint32_t unit, LoweredUnit lowered)`. The engine allows it on
any thread but the mutator, after `start()` returned, under `linkMutex_` for its whole length. It
**never** checks `parked_`. In the product only compile thread 0 calls it, at normal priority
(06 wires that; index Part 3.3 rule 1, ruling R-A), so no reniced tier thread ever holds
`linkMutex_`, the slab's link window or the public unwinder's write lock while the mutator waits
in a demand pause or walks its stack; this step's tests call it from a plain second thread.
A `std::bad_alloc` or LLVM fatal error once `CodeSlab::prepareLink` opened the link window is not a
refusal: it ends the run with one line and 125 (R-I), because the link's error paths close the
window through explicit `endLink` calls (`EcoJIT.cpp:737-820`) that an exception would skip.

Refusals, each a plain `llvm::Error` (never `LinkLeftNoTrace`, never `reportFatal`, never 125),
all before the link and with no slot changed:

1. `hotPublication() != Ready` after a lazy `CoreSync::registerProcess()` (Design 4).
2. `!loaded_` (before `start()` returned), `unit == dataUnitId()`, `unit >= plan_.units.size()`,
   `plan_.units[unit].pinned`.
3. The unit is not tier-0 published: a member's slot still holds its lazy entry (read with
   `slotValue`, compared with `lazyEntryAddress`). This is exact under `linkMutex_`, because
   tier-0 publication also holds it.
4. The unit was already published hot. `hot_` is a `std::vector<uint8_t>` per unit, guarded by
   `linkMutex_`. Without this check a second link would fail on duplicate `__eco_hot.` symbols in
   the JITDylib, after the window opened.
5. `!lowered.abiStable`, `!lowered.moreObjects.empty()`, or
   `lowered.bodies.size() != members.size()`. Also any body name that is not
   `kHotBodyPrefix + <member's name>`.
6. An external name starting with `kLazyBodyPrefix` or `kHotBodyPrefix` (CGEN_106: no unit names
   another unit's body). Then the same program-name / slot check and `checkUnitSymbols` as
   `linkAndPublish`, and `ledger_.check(lowered.gcReport)`. The ledger matters: a tier-1 object
   that declares a leaf whose committed owner is unstamped would skip a safepoint.
7. `jit_->codeSlab().freeBytes() < slabNeed(object, FreshPages) + kTierSlabReserve`. Under the
   link lock this is exact: speculation never allocates slab (HEAP_103), and only links do. (07
   later makes this refusal's text start with `kTierSlabReserveRefusal`, index 3.1.)

Then, in this order (HEAP_105):

1. `linkObject(object, lowered.bodies, LinkPlacement::FreshPages)`. Inside it come the link and
   relocation, the unwind registration and instruction-cache coherence (in the linker's order),
   then the stack-map section (`addSection`, Borrow), then the object listeners (code map, perf
   map, GDB, jitdump). A failure here leaves no definition, closes the window and returns an
   error.
2. `ledger_.commit(lowered.gcReport)`.
3. Body addresses from the object's symbols, every member. A missing one returns an error; the
   object stays linked but unreachable, and no slot has changed.
4. The **publication hooks**, in registration order, with `(unit, 1, codeLo, codeHi)`. Here
   `codeLo/codeHi` is the min/max of the object's code ranges. They are one object's code: links
   are serialised and each link's code is contiguous from its window start.
5. `CoreSync::beforeRedirect()`: `membarrier(MEMBARRIER_CMD_PRIVATE_EXPEDITED_SYNC_CORE)`.
6. `hot_[unit] = 1`, then `stubs_->redirect(member, body)` for every member, in member order.
   Nothing after the first store can fail.

No unit-log rows, no `options_.stats` rows, no diagnostics printed (the index's Part 3.1 "Tier jobs
record no backend rows"; 06 adds the log rows). No initialisers: there are none, and `linkObject`
refused any.

**Why this order.** Everything a reader of a tier-1 frame or a tier-1 pc needs (section, FDEs,
code bytes and protections, code map, hook targets such as 05's index) is written before the
barrier. The barrier comes before the first store that can lead the mutator to the new code
(Design 3).

**`linkAndPublish` gains only the hook call**: for every code unit (not the data unit, not the
stub block), after the body addresses and the initialisers and before the slot stores
(`EcoLazyEngine.cpp:1227`), `(unit, 0, codeLo, codeHi)`. With no hook registered this is a loop
over an empty vector. Tier-0 objects, links and order are otherwise unchanged.

**Hook contract.** It is called under `linkMutex_` on a compile thread (or the loading thread
before `main`). It must not take the link, slab or stack-map lock. It must not wait for the
mutator or another compile thread, must not allocate on the Elm heap, and must not throw. It may
take a leaf lock of its own. `addPublishHook` is legal only before `start()` begins: a
`started_` flag is set at the top of `start()`, and a later call aborts with a message naming
HEAP_105. After that the list is immutable, so it is read without a lock.

**How a caller gets a hook in (R-D, Part 10 B1).** `loadProgram` calls `LazyEngine::create` and
then `start()` with nothing in between (`EcoProgramLoader.cpp:254-259`), and no test builds an
engine any other way (every `JitLazy/*` case goes through `loadProgram` in a forked child,
`JitLazyTest.cpp:2-7, 159`), so `addPublishHook` alone is unreachable for any caller outside the
engine. Therefore:
- *new* `LazyEngineOptions::publishHooks` (`std::vector<PublishHook>`) and
  `LoadOptions::publishHooks` (copied into it by `loadProgram`, beside `compileThreadHooks`);
- `create` registers them with `addPublishHook`, after its own (05's `UnitCodeIndex`), in
  vector order, so they see every publication including `start()`'s start-up, pinned and
  `wide` units;
- *new* `LoadOptions::beforeStart` (`std::function<void(LazyEngine &)>`, empty by default), a
  test seam called by `loadProgram` between `create` and `start()`; the shipped callers leave
  it empty. Tests use it for the before-`start()` refusal of `publishHot` and for the
  `addPublishHook`-after-`start()` abort control (Step 6, 7).

### 3. The barrier and the store: why the mutator sees everything first

**The store.** `StubBlock::redirect(i, body)`:

- `slotStore(slot, body)`, a release store through `std::atomic_ref<uint64_t>` (`EcoSlot.h`, the
  same code `publish` now uses).
- It aborts with `[jit] FATAL: redirect of function <i> whose slot holds its lazy entry
  (HEAP_105)` when the slot holds `lazyEntryAddress(i)`. Redirecting an unpublished function is
  an engine bug: it would bypass the resolver's protocol.
- It aborts if `body` is outside the slab.
- The slot is 8-byte aligned, and x86-64 loads and stores of it are single-copy atomic. So the
  stub's `jmp *slot(%rip)`, a unit's volatile slot load (`EcoBackend.cpp:950-951`) and
  `resolve`'s acquire load each see the tier-0 body or the tier-1 body, never a mix. **Both bodies
  stay valid for ever**, so either value is correct (A.5: "mixed execution is correct at every
  instant": same IR, same data, the stubs as the only function addresses, CGEN_106, ABI checked
  by 02).

**The barrier.** `membarrier(MEMBARRIER_CMD_PRIVATE_EXPEDITED_SYNC_CORE)` returns only after
every running thread of the process has executed a full memory barrier and a core-serialising
instruction. Every thread not running does so before it next runs user code (Current state 8).
So the mutator executes such a point F after all publication writes and before the store exists.
Any mutator execution that reaches tier-1 code first reads the stored value, which happened
after F. Every later mutator access is therefore ordered after all publication writes. That
covers:

- the instruction fetch of the fresh bytes (F discarded any prefetched instructions, which is
  what Intel's cross-modifying-code rule asks of the executing core);
- the stack-map snapshot pointer read by a later `StackMapLookup` (`ThreadLocalHeap.cpp:1577`);
- the FDE cache read under libunwind's lock;
- the code map count read by `findJitCode`;
- whatever a hook published.

This argument does not use x86's TSO. Plain loads in stubs and in compiled callers therefore
need no acquire, and the argument also holds on arm64 (out of scope, A.11).

On x86-64 the barrier is formally required, not just defensive. The fresh pages were
`PROT_NONE`, then read-write without execute while written, then read-execute. A core can only
have fetched them after they became executable, when their bytes were final. The SDM's
cross-modifying-code protocol still asks for a serialising instruction on the executing side.
Its cost is one IPI round per tier publication (about 900 in the self-build, 14's model), which
is negligible.

`resolve` keeps its own `serializeInstructionStream()` (`EcoLazyEngine.cpp:1260`) for tier-0
code.

### 4. `CoreSync` and the public-unwinder gate

`EcoCoreSync.{h,cpp}` (Linux only; elsewhere every function returns false or aborts if called):

- `registerProcess()`: once per process (`std::call_once`). It issues `membarrier(MEMBARRIER_CMD_QUERY, 0, 0)`.
  If that is not `>= 0` or lacks `MEMBARRIER_CMD_PRIVATE_EXPEDITED_SYNC_CORE`, the result is
  false. Otherwise it issues
  `membarrier(MEMBARRIER_CMD_REGISTER_PRIVATE_EXPEDITED_SYNC_CORE, 0, 0) == 0`. The call is
  `syscall(SYS_membarrier, cmd, 0, 0)`, so it does not need a libc wrapper (musl). The command
  values come from `<linux/membarrier.h>` when `__has_include` finds it, else the uapi constants
  (QUERY 0, SYNC_CORE `1 << 5`, its registration `1 << 6`).
- `registered()`: the stored result.
- `beforeRedirect()`: `membarrier(MEMBARRIER_CMD_PRIVATE_EXPEDITED_SYNC_CORE, 0, 0)`. A non-zero
  return after a successful registration cannot happen by the kernel's contract. If it does, the
  call prints `[jit] FATAL: membarrier failed (errno <e>) (HEAP_105)` and aborts, because
  redirecting without the barrier is not allowed.
- `publicUnwinderLocked()`: the configure-time result `ECO_PUBLIC_UNWIND_LOCKED`, compiled into
  `EcoCoreSync.cpp` only (a function, not a header constant, so that no other target's define
  can disagree).

`LazyEngine::start()`:

- It sets `hotPublication_` to `Platform` off Linux x86-64.
- Else to `UnwinderUnlocked` if `!CoreSync::publicUnwinderLocked()`.
- Else, when `options_.coreSync`, to `Ready` or `NoMembarrier` from `registerProcess()`.
- Else to `Off`.

It never fails because of it. Registration "a non-fatal note the host turns into 'tiering off
(membarrier)'" (index 3.1) is `hotPublication()` read by the host after `start()`. 06 maps
`NoMembarrier` to `TierOff::CoreSync` and `UnwinderUnlocked` / `Platform` to
`TierOff::Platform` (Index issue I4).

`publishHot` with state `Off` (tests, which do not set the option) calls `registerProcess()`
itself and continues if it succeeds. Registering late is sound: the barrier is only required
before the first redirect. So tests need no `LoadOptions` plumbing, and 06 sets
`LazyEngineOptions::coreSync` through its own `LoadOptions` fields.

**The unwinder check** (`cmake/LLVMLibunwind.cmake`, appended):

- `execute_process` runs `nm` on `LLVM_LIBUNWIND_LIBRARY`, with `-D` for a `.so`.
- `ECO_PUBLIC_UNWIND_LOCKED` is 1 iff the output names undefined `pthread_rwlock_rdlock`,
  `pthread_rwlock_wrlock` and `pthread_rwlock_unlock`.
- It is set as a `PRIVATE` compile definition on `EcoProgramLoader` and printed in the status
  line.
- Apple and Windows: 0 (no lazy tiering there).

The script `test/scripts/check-public-unwind.sh` repeats the test and fails loudly. The target
`check-public-unwind` runs it in `check`, beside `check-private-unwind`.

Why symbol evidence is enough:

- An LLVM libunwind built without threads (`LIBUNWIND_ENABLE_THREADS=OFF`) has a no-op
  `RWMutex` and imports no rwlock function.
- Built with threads, every `DwarfFDECache` lookup and change goes through the lock.
- A weak-`pthread_create` variant would skip the lock in a process without threads, and eco-run
  always has threads.

The source side on the pinned commit is confirmed (Current state 6); Step 1 records it in "As built".

**Fallback when not locked** (no shipped build today: glibc and static musl are both verified
locked, Current state 6; this is the net for a future toolchain built without threads): `publishHot` refuses,
06 turns tiering off with reason `platform`, and nothing else changes. Rejected for this step:
serialising FDE registration against walks. That needs a lock the walk takes, and the walk is in
`runtime/src/allocator/StackUnwind.cpp`.

### 5. The publication hook in tier 0

The index needs one hook list for both tiers (05's `UnitCodeIndex` must see tier-0 ranges too).
Calling it for the units linked before `main` (start-up, pinned, `--eager`) is required. Those
links run on several compile threads, but `linkMutex_` serialises them, so hooks are never
concurrent with each other.

### 6. Every structure a tier publication writes, and every reader

Notation: **W** = written by the linking thread (T) inside `publishHot`. T is always compile
thread 0 at normal priority (index Part 3.3 rule 1, review ruling R-A): tier threads only lower
and hand the object to thread 0, so no thread with a raised nice ever holds a lock below. **M** =
the mutator thread.
"Under L" = under `linkMutex_`.

| W | structure (written where) | readers (file:line) | why it is safe | shown by |
|---|---|---|---|---|
| W1 | **Code pages: protections and bytes** of the tier object (`CodeSlab::prepareLink`/`allocateCode`/`sealCode`/`endLink`, `CodeSlab.cpp:116-140, 164-206`; RuntimeDyld seal/trap `EcoJIT.cpp:195-231`; JITLink `protectFinal`/`trapCode` `EcoJITLink.cpp:102-153`) | **M executing published code** on any page. Nothing else reads code bytes in-process: the crash report reads the code map, not code (`JitCrashReport.cpp:375`), and the GC walk reads stack words and frame records | `FreshPages` touches only pages from the boundary it created (Design 1). Every page M can execute keeps read-execute throughout. The new pages are unreachable until W11. Code bytes are final before they become executable | `JitTier/FreshPagesKeepCodeRunning` and its control `JitTier/PackedLinkFaultsRunningCode`; `JitTier/LinkFreshWhileRunning` (both linkers); `jit-tier-tsan` arm `exec`; the redirect test |
| W2 | **Data pages at the slab top**: the object's rodata, GOT, `.eh_frame`, `.llvm_stackmaps` (`allocateData`, `CodeSlab.cpp:142-162`; `prepareLink`'s data part `:179-186`) | M loading other units' rodata or GOT entries on the same page. Public libunwind parsing other units' FDEs (`StackUnwind.cpp:346-366, 440`). `StackMapLookup::find` reading other units' borrowed sections. None reads the new bytes before W11 | No protection change on any page that holds data. Newly mapped pages were `PROT_NONE` and hold nothing. The bytes written are disjoint from every byte read (packing never re-hands out bytes), so there is no data race even at the C++ level | the redirect test (GC reads stack maps on shared pages while T writes); `jit-tier-tsan` arm `exec` (data allocations beside a reader of earlier data) |
| W3 | **`CodeSlab` bookkeeping** (`low_`, `high_`, `dataMapped_`, window; `CodeSlab.h:129-135`) | Other links (under L). `freeBytes`/`usedBytes`/`exhaustedMessage` from any thread (report, 06's admission) | All under `CodeSlab::mutex_` | `jit-tier-tsan` arm `slab` |
| W4 | **ORC session, JITDylib, `LinkRecord`, `currentRecord_`, session errors** (`EcoJIT.cpp:767-817`, `EcoJIT.h:299-323`) | Other links (under L). `EcoJIT::lookupAll` (ORC's session lock). Never M | Links serialised under L ("one link at a time", `EcoJIT.h:189`). Session errors under `sessionErrorsMutex_` | existing `JitObjects/*`, `JitLink/*`; the redirect test (two linkers) |
| W5 | **Public libunwind FDE cache** (`__unw_add_dynamic_eh_frame_section` `EcoJITLink.cpp:458`; `__unw_add_dynamic_fde` `:463`; `__register_frame` `EcoJIT.cpp:169`; removals on a failed link `EcoJITLink.cpp:476-493`, `EcoJIT.cpp:166-167`) | **M's GC walk**: `publicStep` for a JIT frame without a record (`StackUnwind.cpp:346-366`, from `:422`); the check-mode all-unwinder walk at every collection (`:440`); the check walk at every `eco_jit_resolve` entry (`EcoJitResolver.cpp:219` → `ThreadLocalHeap.cpp:1792`). **C++ exceptions** on any thread (libstdc++'s `_Unwind_RaiseException` binds to LLVM libunwind, verified, Current state 7). **glibc `backtrace()`** (libgcc_s's `_Unwind_Find_FDE` binds to LLVM libunwind, verified): the diagnostics of Current state 7, and LLVM's `PrintStackTrace` in the `InitLLVM` signal handlers of ecoc and eco-boot (not eco-run). **Not read by**: the private copy (`EcoPrivateUnwind.cmake:1-3`), eco-run's crash handler (no `unw_`/`_Unwind` call in `JitCrashReport.cpp`; it reads only `findJitCode`, `:375`) | The cache takes a reader-writer lock for every lookup and change (Current state 6; `ECO_PUBLIC_UNWIND_LOCKED`, else no hot publication). FDE memory is never freed (the slab never frees), so an FDE pointer handed out under the read lock stays valid after it. A deregistered FDE belongs to a failed link whose code no frame can be in. M holds the read lock only inside one step and never waits for T meanwhile; M also takes the write lock itself when a step caches a found FDE. T (compile thread 0, normal priority, R-A) holds the write lock for one FDE `add` at a time (not one object), which waits for nothing but `malloc` when the buffer grows; the CIE/FDE parsing happens between `add`s (in `forEachFde` under RuntimeDyld, in `__unw_add_dynamic_eh_frame_section`'s loop under JITLink), not under the lock (binary evidence, and at source level: the lock is taken inside `add`, one FDE at a time, with the eh-frame loop outside it, Current state 6). No unwinder may ever run in signal context in eco-run (a signal landing while the lock is held would deadlock): `JitCrashReport` must stay libunwind-free, and the sampler's handler (05) never calls libunwind (SYS_014). M never holds `malloc`'s lock across a step. So there is no deadlock, and M waits at most one registration, or one removal: a failed link's `__unw_remove_dynamic_eh_frame_section` / `__deregister_frame` holds the write lock for one `removeAllIn` pass over the whole cache (source, Current state 6). FDEs are registered before W11, so a tier-1 pc is never looked up before its FDE exists. Lookups for tier-0 pcs find their own FDEs, which are never removed | `check-public-unwind`; `JitTier/PublicUnwinderConcurrent` (lookups of a published function's pc never fail while T registers 2,000 objects); the redirect test under `ECO_GC_WALK_CHECK=1` (public lookups > 0 at resolver check walks and in every check-mode collection) |
| W6 | **Stack-map section set** (`addSection`, `EcoJIT.cpp:856-858`; `StackMap.hpp:333`) | **M's GC walk** `lookup()` (`ThreadLocalHeap.cpp:1577`) and check walks (`:1758`). `verifySections` (`EcoLazyEngine.cpp:1297`, before main only) | HEAP_100: immutable snapshots, the writer never waits for a thread outside `lookup()`. A walk that pinned an older snapshot runs while M is inside the collector, executing no JIT code, so no tier-1 frame can appear during it. A tier-1 frame present at walk start implies M read W11 earlier, hence passed F, hence its `lookup()` sees the new snapshot (Design 3). Tier-1 and tier-0 return addresses are disjoint, so HEAP_100's only fatal case (one address in two sections) cannot arise. `fork`: the runtime only `posix_spawn`s (`Spawn.cpp:686`), whose child execs at once and never adds sections | `StackMapTest` `testAddsWhileWalksRun` (`:1284`, existing); `jit-tier-tsan` arm `stackmap`; the redirect test (tuples checked after collections in tier-1 frames) |
| W7 | `EcoJIT::stackMapSections_` (`EcoJIT.cpp:861-862`) | `stackMapSectionCount`, `~EcoJIT` (`:273-278`) | `sectionsMutex_` | trivial |
| W8 | **Code map, perf map, GDB descriptor, jitdump** (listeners, `EcoJIT.cpp:877-878`; `JitTooling.cpp:195-235, 273-310`; `JitDebugRegistration.cpp:104-114`; LLVM's perf plugin) | The **crash handler in a signal on any thread** (`findJitCode`, `JitCodeMap.cpp:68-89`, from `JitCrashReport.cpp:375`); `perf` and `gdb` (other processes; gdb reads the descriptor with the process stopped at `__jit_debug_register_code`) | One writer at a time (under L, and each listener's own mutex). The code map is lock-free with release/acquire and never frees. A signal arriving mid-publish sees the old count: the new segment is invisible, and it describes no running code yet. The crash handler calls no libunwind, so a crash on T while it holds the FDE write lock cannot deadlock the report | `jit-codemap-tsan` (existing, 100,000 segments vs four readers); the redirect test |
| W9 | `GcLeafLedger` (`EcoLazyEngine.h:340`) | Links only | Under L | `JitLazy/Ledger` (existing) |
| W10 | **Hook targets** (05's `UnitCodeIndex`, 06's bookkeeping) | Defined by their owners: 05's monitor thread reads `UnitCodeIndex::find` (the sampler's signal handler only stores PCs, index SYS_014) | The hook contract (Design 2). The index's append-only, lock-free `find` (05) | `JitLazy/PublishHook`; 05 extends `jit-tier-tsan` |
| W11 | **Slots** (`StubBlock::redirect`) | **M**: stubs `jmp *slot(%rip)` (`EcoStubBlock.h:20`), compiled callers' volatile slot loads (`EcoBackend.cpp:950-951`), `resolve`'s acquire load (`EcoLazyEngine.cpp:1261`). Nothing else in `runtime/src` reads slot values (Current state 4). The crash report takes the caller from the word at sp in a stub (SYS_011), not from a slot | Single-copy atomic 8-byte values. Both targets valid for ever. Every member's target is computed before the first store. Published only after F (Design 3). Another unit's slot is never written | `JitStub/RedirectNeedsPublishedSlot`; `jit-tier-tsan` arm `slots`; the redirect test (probe hits from tier-1 ranges) |
| W12 | `hot_` (per unit) | `publishHot` only | Under L | `JitTier/PublishHotRefusals` |

**Not written** (so no reader to argue for):

- `JitCode` ranges. They are unsynchronised (`StackUnwind.cpp:55-101`), so writing one while M
  walks would race. HEAP_105 forbids it. The slab's one `Code` range covers every tier object
  (`EcoLazyEngine.cpp:849`).
- The stub code part and the resolver cell.
- `UnitState` and the scheduler.
- `loaded_`, `parked_`.
- The unit log and `LoweringStats` (06).

**Locks T holds, and whether M ever waits on them.** T holds `linkMutex_`, the slab mutex, ORC's
locks, the stack-map writer lock (HEAP_100: "a leaf no GC pause takes"), the listeners' mutexes
and the libunwind write lock:

- M takes none of them except the libunwind read lock, for one step as above.
- M in a demand pause waits for thread 0, which is either free or finishing one tier link (it
  takes a tier link only when no demand item is queued; index Part 3.3 rules 1 and 6). That is
  latency, not a deadlock, and not priority inversion: T is thread 0 at normal priority, never a
  reniced tier thread, and never waits for M.
- M's GC walk waits for the unwinder's write lock for at most one registration, held by thread 0
  at normal priority (R-A).
- `membarrier` never blocks (Current state 8).

HEAP_102's sentence "A compile thread ... holds no lock the mutator or a collector needs" gains
the libunwind exception (Invariants).

### 7. What the walk meets after a redirect

- M's stack may hold tier-0 frames of a unit below tier-1 frames of the same or another unit. That
  happens when a tier-0 frame called through a slot after the redirect.
- Each frame finds its own record (disjoint addresses). Each lies in the slab's `Code` range, so
  the fast walk steps it by its frame record (tier-1 objects pass the same
  `checkStatepointFramePointers`, `EcoBackend` emission, HEAP_101), or by `publicStep` when it
  has no record.
- Calls inside a tier-0 body stay tier-0 until it returns (A.5).
- A stub never holds a frame and never collects (A.5 "Safepoints").

### 8. If 01 chose D2 (a') (packed links at demand pauses)

`publishHot` gains a defaulted parameter, `publishHot(unit, lowered, LinkPlacement placement =
LinkPlacement::FreshPages)` (Index issue I3).

`parked_ > 0` alone does not prove the mutator is waiting for this link (Part 10 B7): `resolve`
enters a `MutatorParked` scope even when the unit is already `Published`
(`EcoLazyEngine.cpp:1248-1257`), and `demand` then returns at once, so `parked_` can be 1 for a
few nanoseconds while M is about to run JIT code. So `Packed` takes a proof, not a count:
`publishHot(unit, lowered, placement, const PauseHold *hold = nullptr)`, where `PauseHold` is a
move-only token that only the scheduler makes, on compile thread 0, for a demand item it took
whose unit is not yet marked `Published` (so the mutator is blocked in `demand` on that unit and
cannot leave before thread 0 marks it). `Packed` without a hold, or with a hold whose unit is
already `Published`, aborts with the same message as `linkAndPublish` (HEAP_102). It is meant
for compile thread 0, after a demand pause's own publication and before the scheduler marks the
unit `Published` (06 wires that and owns `PauseHold`). `JitTier/PublishHotPackedNeedsPark`
(Step 9a) adds the arm: a `MutatorParked` scope held by the test but no hold still aborts. Then no JIT code runs
during the packed link, exactly as for tier 0. The barrier and the stores stay, so the order is
uniform; the mutator also serialises on release (`EcoLazyEngine.cpp:1260`).

Everything else in this plan is unchanged. HEAP_105 then reads "`FreshPages`, or `Packed` while
the mutator is parked".

---

## Implementation steps

Each step lands with the tree green and tiering unreachable. Tests are written first and seen
failing. Scratch goes under `/tmp/ecorun/tier/03/`. Every test run goes once into a file there,
and failures are read from the file.

### Step 0: preconditions

1. Read 01's decision record: D2 (a) or (a'), and how P5 placed pages (if 01 used JITLink
   `SlabLayout::Pages`, note it: the layout differs from Design 1 only in where data lies).
2. Confirm 02 landed: `kHotBodyPrefix`, `hotUnitRequestFor`, `LoweredUnit::abiStable`,
   `EcoTiering.h`. Re-read `EcoLazyEngine.cpp:1108-1242` as 02 left it (02 moved the literals).
3. Record the AOT hashes at the step's start: Bench and HttpEcho; open, closed, `-O0`, `-O2`,
   unsplit, owners. Use the method of the earlier plans' `aot-hash.sh`. The old script under
   `/tmp/ecorun/05/` is gone, so reuse 02's if it exists, else rewrite it as
   `/tmp/ecorun/tier/03/aot-hash.sh`.

### Step 1: the public-unwinder evidence (test first)

1. Write `test/scripts/check-public-unwind.sh <library> <nm>`. It prints the three rwlock symbols
   it found and exits non-zero if any is missing. Give it a self-test mode
   (`--self-test <cc>`): it compiles an empty C file into a `.a` and checks that the script
   rejects it. Run the self-test; then run the script on
   `/opt/llvm-mlir/lib/x86_64-unknown-linux-gnu/libunwind.so` (expect pass).
2. Add the configure-time detection to `cmake/LLVMLibunwind.cmake` (Design 4), the `PRIVATE`
   definition on `EcoProgramLoader`, and the target `check-public-unwind` run by `check`.
3. Read the pinned libunwind source (`LLVM_COMMIT` of `deps/versions.env`; from a local
   llvm-project checkout if one exists, else the GitHub tree at that commit) and record in
   "As built" the file:line of `DwarfFDECache::findFDE`, `add`, `removeAllIn`,
   `__unw_add_dynamic_eh_frame_section`, `__unw_add_dynamic_fde` and `__register_frame`. All but
   `__register_frame` were read on 2026-12-18 (Current state 6: copy those line numbers and check
   them against the checkout); if `UnwindLevel1-gcc-ext.c` cannot be read, mark `__register_frame`
   "UNVERIFIED (source)" and rely on the binary evidence.

### Step 2: `LinkPlacement` in `CodeSlab` (test first)

1. Add `enum class LinkPlacement { Packed, FreshPages }` and the parameter to
   `CodeSlab::prepareLink`, **ignored** for now.
2. Write `test/jit/JitTierTest.cpp` with `registerJitTierTests`, registered in `test/main.cpp`
   beside `registerJitLinkTests` and declared in `test/jit/JitTests.hpp`. The source goes in the
   test binary's source list beside `JitLinkTest.cpp`. Two cases, each in a forked child:
   - `JitTier/PackedLinkFaultsRunningCode` (the detector). A `CodeSlab` of 64 MiB. Thread A
     calls, in a tight loop, every function published so far: each is 16 bytes of `ret` padding
     (`0xC3` then `0xCC`s) written by a packed link and published through an
     `std::atomic<void(*)()>` array. The main thread does 10,000 `Packed` links of one 16-byte
     function each, with A running. **Expected: the child dies by `SIGSEGV`.** If it exits 0,
     the case fails with "detector did not fault" (the hazard is real and must stay visible).
   - `JitTier/FreshPagesKeepCodeRunning`. The same with `FreshPages`. Expected: exit 0, every
     function called at least once.

     It also checks that the VMA count of `/proc/self/maps` grows by at most 8 over the 10,000
     links (fresh pages re-merge with the read-execute area below).
3. Run `build/test/test --filter JitTier` once and see `FreshPagesKeepCodeRunning` fail with
   `SIGSEGV`.
4. Implement Design 1 in `prepareLink`: `if (placement == LinkPlacement::FreshPages) low_ =
   roundUp(low_, pageSize());` before the window is computed. Update the file comments of
   `CodeSlab.h` (lines 21-28, 91-103).
5. Run again: both cases pass.

### Step 3: `EcoJIT::linkObject(…, placement)` and `slabNeed` (test first)

1. Add the parameter (default `Packed`), pass it to `prepareLink`, and add `slabNeed` (public,
   `slabBound + (FreshPages ? page : 0)`) used by the capacity check. Leave the `.init_array`
   refusal for this step's red phase.
2. Tests in `JitTierTest.cpp`, each run once per linker (`gLinker` as in
   `JitObjectEventsTest.cpp`):
   - `JitTier/LinkFreshWhileRunning`. An `EcoJIT` over a 256 MiB slab. Object 0, compiled from
     IR with `JitTestSupport::compileIR`, defines `i64 @spin(i64)` (a loop of 64 adds). It is
     linked `Packed` before thread A starts calling it in a tight loop through an atomic
     pointer. The main thread then links 500 objects `FreshPages`, each defining
     `i64 @k<j>(i64)` that returns `x + j`. After each link it publishes `@k<j>`'s address, and
     A calls every published `@k` and checks the value. Expected: exit 0. A control arm with
     `Packed` must die by `SIGSEGV` (as Step 2).
   - `JitTier/FreshRefusesInitArray`: an IR module with `@llvm.global_ctors` lowered with
     `.init_array` (`unitCodegenOptions()`) is refused under `FreshPages` with a message naming
     `.init_array`, and accepted under `Packed`.
3. See `FreshRefusesInitArray` fail, then add the refusal before `prepareLink`. Update
   `EcoJIT.h`'s `linkObject` comment.

### Step 4: `EcoSlot.h` and `StubBlock::redirect` (test first)

1. Add `runtime/src/jit/EcoSlot.h`: header-only, no LLVM header,
   `inline uint64_t slotLoad(const uint64_t *)` (acquire) and
   `inline void slotStore(uint64_t *, uint64_t)` (release), both through `std::atomic_ref`. Make
   `slotValue` and `publish` use them.
2. Add `StubBlock::redirect` as a plain `slotStore` (no checks yet). Write
   `JitStub/RedirectNeedsPublishedSlot` in `test/jit/JitStubTest.cpp`, in a forked child:
   redirect of a slot that still holds its lazy entry must abort with a message containing
   `HEAP_105`. Redirect after `publish` stores, and `slotValue` returns the new body. See it fail,
   then add the two checks of Design 3. `StubBlock` keeps the slab range, from `create`, for the
   in-slab check.

### Step 5: `CoreSync` (test first)

1. Add `EcoCoreSync.{h,cpp}` to `EcoProgramLoader`, with `registerProcess` returning false (stub).
2. `JitTier/CoreSync`:
   - If `membarrier(MEMBARRIER_CMD_QUERY)` (called by the test itself) reports `SYNC_CORE`,
     then `registerProcess()` must be true, `registered()` true, and `beforeRedirect()` must
     return 10,000 times.
   - Else `registerProcess()` must be false and the case prints `skipped: no SYNC_CORE`.
   - Also `publicUnwinderLocked()` must equal `ECO_PUBLIC_UNWIND_LOCKED` as the test binary's
     CMake passes it (add the definition to the test target too).
3. See it fail on this kernel, then implement Design 4.
4. Extend `JitLazy/NoGcInResolve` (`JitLazyTest.cpp:542`) with `EcoCoreSync.cpp.o`.

### Step 6: the publication hook (test first)

1. Add `PublishHook`, `addPublishHook` (abort after `start()` began),
   `LazyEngineOptions::publishHooks`, `LoadOptions::publishHooks` and `LoadOptions::beforeStart`
   (Design 2, R-D) and the hook call in `linkAndPublish`, initially **not called**.
2. `JitLazy/PublishHook` (`JitLazyTest.cpp`, `kBasic`, `-O0`, speculation off). Pass, in
   `LoadOptions::publishHooks`, a hook that records `(unit, tier, lo, hi)` and the slot value of
   the unit's first member at call time. Expected:
   - one call per code unit, all tier 0, including every unit `start()` publishes (start-up
     and pinned units, reported before `loadProgram` returns) and `wide`'s unit at its first
     call;
   - `[lo, hi)` contains every body address of the unit (`stubs()->slotValue` after the run);
   - at call time the slot still held the lazy entry (before the slot stores, as the listener
     test at `JitLazyTest.cpp:251` checks);
   - the data unit never reported;
   - `addPublishHook` after `start()` dies by `SIGABRT` with `HEAP_105` in stderr, while the same
     call from `LoadOptions::beforeStart` succeeds (the control).
3. See it fail, then add the call (`EcoLazyEngine.cpp`, before the stores at `:1227`).

### Step 7: `publishHot` (test first)

1. Add `HotPublication`, `hotPublication()`, `LazyEngineOptions::coreSync`, the `start()` logic,
   `hot_`, `kTierSlabReserve` (64 MiB, in `EcoTiering.h`, comment "provisional, 09 freezes
   with 00's slab table"), and `publishHot` returning `"not implemented"`.
2. Tests (`JitTierTest.cpp`, each in a forked child, once per linker):
   - `JitTier/PublishHotBasic`: `kBasic`-like program whose `wide` is called through a table in a
     loop of 1,000 calls (the counted calls are in `main`, which runs twice).
     - Run 1: `p.entry()` returns its value.
     - Lower `wide`'s unit with `hotUnitRequestFor(e.plan(), u, e.request(u).lowering)` and
       `eco::lowerUnitModule`, and call `publishHot` from a second thread while the main thread
       is not inside JIT code.
     - Expected: success. The slot of `wide` holds the address of `__eco_hot.wide`
       (`e.jit().lookupAll`). Run 2 gives the same value. The hook saw `(u, 1, lo, hi)` with
       that address inside, before the slot changed. The listeners saw an object named
       `eco-hot-wide`.
   - `JitTier/PublishHotRefusals`: each of Design 2's refusals 2-7, built by hand:
     - before `start()` (called from `LoadOptions::beforeStart`), the data unit, a pinned unit
       (`kPinned`);
     - an unpublished unit (a fresh engine, before the first call);
     - the same unit twice;
     - `abiStable = false` set on a real lowering;
     - a body name with the tier-0 prefix (lower with `e.request(u)`);
     - an external `__eco_hot.` name (edit `externalNames`);
     - `.init_array` (refused by `linkObject`);
     - a slab with less than `kTierSlabReserve` free (`codeSlabBytes` small, then fill it with
       `allocateData`).

     Each returns an error whose text names the reason. Every slot is unchanged
     (`slotValue` before and after), and the process neither aborts nor exits 125.
   - `JitTier/PublishHotNeedsNoPark`: the same call as `JitLazy/LinkNeedsParkedMutator` but
     through `publishHot` with a hot lowering succeeds without a `MutatorParked` scope (contrast
     test). `LinkNeedsParkedMutator` stays as is.
3. See them fail, then implement Design 2.

### Step 8: the redirect test with a running mutator, GC and record-less frames (test first)

1. Write `test/jit/gen_tier_redirect.py`, like `gen_many_units.py` (run by hand; output checked
   in as `test/jit/tier_redirect.mlir`). Parameters: `NF = 500`, `NG = 500`, `D = 6`. Eco-dialect
   MLIR, with the GC idiom taken from `test/eco-run/mlir/init_globals_gc.mlir`:
   - Globals `@enabled : i64`, `@stop : i64`, `@probe_ptr : !llvm.ptr`, `@errors : i64`,
     `@hold_unit : i64` (initially -1), and the pass counter; plus the `h<j>` ring of step 2
     (Part 10 B3).
   - `@g<i>(x) = x * 3 + i`: plain arithmetic, so stamped gc-leaf (CGEN_072). Calls to it from
     another unit are non-statepoint slot calls, so the caller's frame has **no stack-map record**
     at that call.
   - `@f<i>(x, d)`:
     - If `d > 0`: return `f<(i+1) mod NF>(x + 1, d - 1) + 1`, a slot call into another unit, so
       outer frames stay tier-0 while inner ones may be tier-1.
     - Else: build `%t = eco.construct.tuple2 x, i` (unboxed bitmap 5). Call the probe
       indirectly through `@probe_ptr` with `(i, x & 63 == 0)`: a statepoint, so the frame has a
       record. If `x & 63 == 0`, call `@eco_minor_gc`. If `i < volatile load @enabled`, add
       `g<i>(x)`, else add `x * 3 + i` inline. Check `eco.project.tuple2 %t` gives `(x, i)` and
       increment `@errors` otherwise. Return the sum.
   - `@main`: until `volatile load @stop != 0`, for `x` in a counter, for each `i`, call
     `f<i>(x, D)` through a table global (so no call is certain and every `f` is its own unit),
     check the closed-form result and increment `@errors` on a mismatch. Then return
     `@errors`.
2. `JitTier/RedirectWhileRunning`, once per linker, in a forked child:
   - Setup:
     - `setenv("ECO_JIT_UNIT_MAX_OPS", "0")`.
     - `loadProgram` with `optLevel = 0`, speculation `Off`, 2 compile threads, and (in
       `LoadOptions::publishHooks`, R-D) a publication hook that records `(unit, tier, lo, hi)`
       into a fixed array published with an atomic count.
     - Look up `enabled`, `stop`, `probe_ptr` with `e.jit().lookupAll`, and store `&tierProbe`
       into `probe_ptr`.
   - `tierProbe(i, gc)` is `extern "C"` in the test. It reads `__builtin_return_address(0)`,
     finds the recorded range containing it (newest first, lock-free), and increments
     `hits[i][tier][gc]`.
   - Run the program with `eco::runProgram`, with hooks built as in
     `EcoRunner.cpp:150-181`: `installStackMap` → `stackMapsComplete`, `beforeMain` starts the
     driver thread, a new 64 MiB program thread.
   - The driver does **R rounds** (R = `ECO_JIT_TIER_ROUNDS`, a variable read only by this test
     file, default 1,000). Each round takes the next unit of a fixed shuffle of the `NF + NG`
     units (seed printed). It raises `@enabled` as needed and waits (bounded, 30 s) until every
     member's slot left its lazy entry. Then it lowers the unit hot as in Step 7 and calls
     `publishHot`, which must succeed, and checks every member's slot holds the new
     `__eco_hot.` address.
   - When `gc` is set, `tierProbe` also follows the frame-pointer chain (`__builtin_frame_address`,
     frame pointers are kept, CGEN_073) for the `D + 1` Elm frames above it and classifies each
     return address by the recorded ranges; a chain holding both a tier-0 and a tier-1 frame
     increments `mixedWalks`, and one holding both for the **same** unit increments
     `mixedSameUnit`.
   - The same-unit case is made deterministic, not left to a race. The fixture gains a ring of
     `NH = 3` units `@h<j>(x, d)` (`d > 0`: return `h<(j+1) mod 3>(x + 1, d - 1) + 1`, a slot
     call; at `d = 0` it calls the probe with `gc = 1` and `@eco_minor_gc`), entered from `main`
     with `d = 9` once per pass, and at `d = 6` each `h<j>` calls the probe with a "hold" flag.
     Calls inside a unit are direct, so only a cross-unit ring makes one unit appear twice on a
     stack. Before it redirects `h<j>` the driver sets `@hold_unit = j` and waits (bounded) until
     the probe, called from `h<j>` at `d = 6`, reports that it holds; the probe then spins
     (bounded, 10 s) until the driver's `publishHot` returned and releases it, so the outer `h<j>`
     frame is tier-0 and the inner one, reached at `d = 3` through the slot, is tier-1 when the
     GC at `d = 0` walks.
   - After the last round the driver keeps `main` running (bounded: 30 s or 10,000 passes,
     whichever comes first) until every published `f` unit has `hits[i][1][1] > 0`, then sets
     `@stop`. A fixed "2 more passes" was flaky: a GC fires only when `x & 63 == 0`, so a unit
     redirected in the last rounds can see no GC in a tier-1 frame in two passes (Part 10 B3).
   - Expected:
     - `main` returns 0 (no wrong tuple, no wrong result);
     - every round succeeded;
     - every published `f` unit has `hits[i][1][1] > 0` before the bound (it ran tier-1 **and
       collected inside a tier-1 frame**); reaching the bound fails and prints the missing
       units;
     - `mixedWalks > 0` and `mixedSameUnit > 0`: some GC walked a stack holding tier-0 frames
       below tier-1 frames, of the same unit too. (The earlier check, "a tier-0 hit after its
       redirect by the round's time", saw only the innermost frame and was vacuous or a
       nanosecond race depending on where the time was taken.)
     - the child exits 0;
     - when the GC statistics block is printed (builds with statistics),
       `public unwinder lookups:` is above 0 under `ECO_GC_WALK_CHECK=1`.
3. See it fail before Step 7's implementation (or by stubbing `redirect` to a no-op in a scratch
   patch: the tier-1 hit check fails), then pass.
4. Time one linker's case at R = 1,000 in the plain leg. If it takes more than 60 s, the default
   R in the plain `build/test/test` leg becomes 200, and the gate leg passes
   `ECO_JIT_TIER_ROUNDS=1000` (record the times).

### Step 9: the public-unwinder concurrency case

`JitTier/PublicUnwinderConcurrent` (JITLink and RuntimeDyld, forked child):

- Link object 0 with `@leafy(i64)`, which has a frame and an FDE.
- Thread A builds an `unw_context_t` and an `unw_cursor_t` as `publicStep` does
  (`StackUnwind.cpp:346-366`), with IP set inside `@leafy`, and calls `unw_get_proc_info` or one
  `unw_step` 10^6 times. It requires success every time (FDE found).
- Meanwhile the main thread links 2,000 small objects `FreshPages`, each with an FDE.
- Thread A also, after each link, steps through an IP inside the **newest** object's function
  (published to A through an atomic after the link returned), so its lookups race the cache's
  growth (`add` reallocates the buffer) rather than finding long-cached entries; a lookup of an
  object linked before it must succeed every time.
- Expected: no failure, no hang (30 s bound), exit 0.

This shows the lock empirically only weakly: without the lock the race is in the buffer
reallocation, which a stress run hits rarely, so the lock's proof stays the static
`check-public-unwind` (Step 1); this case is a regression check (Part 10 B6).

`JitTier/PublicUnwinderCost` (one linker, forked child, Part 10 B4/B5): `findFDE` is a linear
scan, so tier objects slow every later lookup. Time 10^5 `unw_step`s through `@leafy` with 0,
1,000, 5,000 and 20,000 extra registered FDEs (FreshPages links of small objects) and print the
ns per step; no bar here (a characterisation): 09 sets one from it and the self-build's measured
number of tier objects (about 900 per self-build, Risks), and HEAP_105's "bounded wait" names
the per-step cost at that count.

### Step 9a-9b (only under D2 (a'))

- 9a: the `placement` and `hold` parameters of `publishHot` (Design 8).
  `JitTier/PublishHotPackedNeedsPark` aborts without a `PauseHold`, also while a `MutatorParked`
  scope is held by the test (B7); with a hold made through a test-only scheduler hook for a demand
  item whose unit is not yet `Published` it succeeds.
- 9b: `JitTier/RedirectWhileRunning` gains a third arm. The driver links `Packed` only while the
  mutator is parked in a demand pause: it waits on a `beforeDemand`-style test hook in the test
  file that raises `@enabled` for a not-yet-published `g` and blocks the compile thread's
  publication until the driver's packed link finished, through a `CompileThreadHooks` callback.
  It needs no shipped hook.

### Step 10: `jit-tier-tsan`

`test/jit-tier-tsan/` (standalone, g++, `-fsanitize=thread`, as `test/jit-codemap-tsan/`), and
the target `jit-tier-tsan` in `test/CMakeLists.txt` beside the other two.

Sources:

- `tier_race.cpp`;
- `runtime/src/jit/CodeSlab.cpp`, linked against `LLVMSupport` from `LLVM_INSTALL_PREFIX` /
  `find_package(LLVM CONFIG)`. LLVM in this container is built against libstdc++ with ABI
  breaking checks 0 (`/opt/llvm-mlir/lib/cmake/llvm/LLVMConfig.cmake:176`,
  `abi-breaking.h:19`), so g++ can link it. LLVM's code is uninstrumented, which costs false
  negatives only;
- `runtime/src/allocator/StackMap.cpp`, read-only use;
- `EcoSlot.h`;
- `EcoCoreSync.cpp`, with `ECO_PUBLIC_UNWIND_LOCKED=1`.

Arms, each printing `ok <arm>`:

What TSan can and cannot see here (Part 10 B6): `slotLoad`/`slotStore` are `atomic_ref`
operations, so no ordering mistake in them is ever a TSan report; every public `CodeSlab` method
takes the slab mutex, so racing its getters proves nothing about the real hazard (code running on
a page whose protection changes); and TSan instruments neither JIT-emitted code nor `mprotect`
nor instruction fetch. Those hazards are covered by the forked-child crash tests of Steps 2-3
(`PackedLinkFaultsRunningCode` must die, `FreshPagesKeepCodeRunning` / `LinkFreshWhileRunning`
must not), not here. The arms are therefore:

- `slots` (smoke only, not race evidence): `EcoSlot.h` compiles and runs under TSan; one writer
  `slotStore`s 10^6 values, four readers `slotLoad`, each value is one of the two bodies.
- `slab-pages` (a protocol check, replacing the getter race): one linking thread runs
  `prepareLink(FreshPages)` / `allocateCode` / `allocateData` / `sealCode` / `endLink` 10,000
  times with random sizes, while a second thread, after each link, reads a test-only
  `CodeSlab::pageStates()` snapshot (taken under the slab mutex: for every page, its last
  protection and whether code published before the current window lies on it) and asserts that
  no page holding published code was ever writable inside a window and that no page holding
  data was re-protected by `endLink`. A scratch control that drops the `roundUp` in
  `prepareLink` must make it fail.
- `coresync`: `CoreSync`'s registration state, written once by `register` and read by
  `beforeRedirect` / `registered()` on four threads (its only shared data; the barrier's effect
  on instruction fetch is out of TSan's reach).
- `stackmap`: one thread `addSection`s 2,000 sections built with a copy of
  `test/allocator/StackMapTest.cpp`'s `SectionBuilder` (`:82-130`). Four threads each take a
  `lookup()` and `find` addresses of sections added before the lookup and require their records.

Pass: `ok` for all four arms (`slots`, `slab-pages`, `coresync`, `stackmap`), exit 0, no
`WARNING: ThreadSanitizer`; the `slab-pages` scratch control fails.

**Fallback** if g++ cannot link `LLVMSupport`: move `CodeSlab`'s five LLVM uses (page size,
`MemoryBlock`, `InvalidateInstructionCache`, `Expected`, `StringRef` parsing) behind a small
LLVM-free core `CodeSlabCore` that `CodeSlab` wraps, and compile the core into the TSan project.
Record which.

### Step 11: invariants, comments, docs

See "Invariants and documentation". Also update the comments:

- `CodeSlab.h` file comment (placement);
- `EcoJIT.h:23-36` (links while the mutator runs);
- `EcoLazyEngine.h:11-16` (two publication paths);
- `EcoStubBlock.h:82-84` (`redirect`).

### Step 12: gates (Gates section), then status

Set this plan's front matter to `done`, or to `partial` with `remaining` naming the user-gated
legs.

---

## Tests

| case / target | where | proves |
|---|---|---|
| `JitTier/PackedLinkFaultsRunningCode` | `test/jit/JitTierTest.cpp` | the hazard is real and the detector sees it (W1) |
| `JitTier/FreshPagesKeepCodeRunning` | same | `FreshPages` never touches a page with published code; VMA count bounded (W1) |
| `JitTier/LinkFreshWhileRunning` (both linkers, with packed control) | same | the same through `EcoJIT::linkObject`, RuntimeDyld and JITLink (W1, W2, W4) |
| `JitTier/FreshRefusesInitArray` | same | no initialiser in a link made while JIT code runs |
| `JitStub/RedirectNeedsPublishedSlot` | `test/jit/JitStubTest.cpp` | `redirect` refuses an unpublished slot (W11) |
| `JitTier/CoreSync` | `JitTierTest.cpp` | registration, the barrier, the unwinder flag |
| `JitLazy/PublishHook` | `test/jit/JitLazyTest.cpp` | the hook in tier 0: once per code unit, before the stores, never after `start()` registration (W10) |
| `JitTier/PublishHotBasic`, `PublishHotRefusals`, `PublishHotNeedsNoPark` | `JitTierTest.cpp` | the order, every refusal leaves slots unchanged and is never 125 (W12) |
| `JitTier/RedirectWhileRunning` (both linkers; R = 1,000 in the gate leg) | `JitTierTest.cpp`, `test/jit/tier_redirect.mlir`, `test/jit/gen_tier_redirect.py` | publication while M runs: tier-1 code ran and collected in tier-1 frames, live tier-0 frames below, record-less frames stepped by the public libunwind, tuples intact (W1-W11) |
| `JitTier/PublicUnwinderConcurrent` (both linkers) | `JitTierTest.cpp` | lookups never fail while FDEs are registered (W5) |
| `JitLazy/NoGcInResolve` (extended) | `JitLazyTest.cpp` | `EcoCoreSync.cpp.o` references no allocator entry |
| `check-public-unwind` (+ self-test) | `test/scripts/check-public-unwind.sh` | the public libunwind is built with its lock (W5) |
| `jit-tier-tsan` | `test/jit-tier-tsan/` | slot smoke, the fresh-page protection protocol (`slab-pages`, with a control that must fail), `CoreSync` state, `addSection` vs lookups under TSan (W1-W3, W6); execution next to re-protected pages is covered by Steps 2-3's forked-child crash tests, which TSan cannot replace (Part 10 B6) |
| existing: `JitLazy/LinkNeedsParkedMutator`, `JitObjects/*`, `JitLink/*`, `JitObjectEvents/*`, `StackMap:*` incl. `testAddsWhileWalksRun`, `jit-codemap-tsan`, `check-private-unwind` | | nothing else changed |

The walk-check and tiny-nursery runs are separate invocations of the same binary (the variable
is read once per process, `ThreadLocalHeap.cpp:52-63`, so a case cannot switch it on itself).

---

## Acceptance criteria

1. Under `ECO_GC_WALK_CHECK=1 ECO_HEAP_CONFIG=test/support/heap-tiny-nursery.json
   ECO_JIT_TIER_ROUNDS=1000`, `JitTier/RedirectWhileRunning` passes on **both** linkers: 1,000
   successful `publishHot` rounds each, `main` returns 0, every published `f` unit shows a
   tier-1 probe hit with a collection, and at least one tier-0 hit after a redirect is recorded.
2. Every other `JitTier/*` case and `JitStub/RedirectNeedsPublishedSlot` and `JitLazy/PublishHook`
   pass in the plain leg and in the walk-check leg.
3. `jit-tier-tsan` prints `ok` for its four arms, exits 0, and reports no ThreadSanitizer
   warning. `jit-codemap-tsan` and `jit-scheduler-tsan` are unchanged and still pass.
4. `check-public-unwind` passes on the glibc dev build. The configure output shows
   `ECO_PUBLIC_UNWIND_LOCKED=1`. "As built" records the pinned source's file:line, or says
   UNVERIFIED (source).
5. `git diff --stat -- runtime/src/allocator` is empty.
6. Tier-0 objects unchanged: `eco-native-lower-check` dumps of the 02 fixture units are
   byte-identical before and after this step (no lowering file changed). AOT objects are
   hash-identical to Step 0's.
7. HEAP_105 added, HEAP_102 and HEAP_101 amended, each row with the field count the index
   requires (6); CGEN_106's slot sentence amended (eight fields kept).
8. The engine legs of the index's Part 5 "Gates per step" are green.

---

## Invariants and documentation

### New row (6 fields, no `;` inside a field)

```
HEAP_105;Runtime_Heap;JitHotPublication;tested;A LINK WHILE THE MUTATOR RUNS (added 2026-12 via plans/eco-run-tiering-03-concurrent-publication.md). After start a link needs a MutatorParked scope (linkAndPublish, JitLazyResolve) or LinkPlacement FreshPages (LazyEngine publishHot). A FreshPages link first moves the code end of the code slab to a page boundary (CodeSlab prepareLink), so every page whose protection it changes from prepareLink to endLink and in its memory manager's seal or trap path holds no code that a slot or a stub or a return address can reach, pages holding data are never re-protected, both linkers keep the packed memory manager, and no JitCode range is added (the one Code range covers the slab, JitFrameWalk). publishHot runs on any thread but the mutator (in the product only compile thread 0 at normal priority so no reniced thread holds the link lock or the public libunwind write lock) under the link lock for one object and refuses, with an error and every slot unchanged, before the link: a run before start returned, the data unit, a pinned unit, a unit whose tier-0 slots are not all published, a unit already published hot, a lowering that is not abiStable or has further objects or other body names than __eco_hot.n of its members, an object that names any __eco_body or __eco_hot name it does not define, fails the symbol or GC-leaf ledger check, carries an initialiser, or would leave less than kTierSlabReserve of the slab free, and an engine whose hotPublication is not Ready (membarrier SYNC_CORE not registered, a public libunwind built without its FDE-cache lock as ECO_PUBLIC_UNWIND_LOCKED records, or a platform other than Linux x86-64). It then publishes in this order: linked and relocated, its unwind data registered with the public libunwind and the instruction cache made coherent and its stack map section added (Ownership Borrow) in any order among these three, the object listeners, the ledger commit, every member's tier-1 body address found, the publication hooks in registration order (linkAndPublish calls the same hooks with tier 0 for every code unit before its slot stores, and a hook takes no link or slab or stack map lock and never waits for the mutator), membarrier(MEMBARRIER_CMD_PRIVATE_EXPEDITED_SYNC_CORE), then one release store per member slot through StubBlock redirect, which aborts for a slot still holding its lazy entry or a body outside the slab. Nothing after the first store can fail. A failure before it returns an error that is never a LinkLeftNoTrace and never ends the run, and a linked object no slot points to stays in the slab. A tier publication changes no other unit's slot, frees nothing and writes no unit log or statistics row, and tier-0 code stays linked, registered and described for ever, so a frame of either body is walked by its own record (disjoint return addresses, StackMapSections). It is sound while the mutator runs and walks its stack because the mutator can read a redirected slot only after the barrier made it execute a full memory barrier and a core-serialising instruction after every publication write, so its instruction fetch, its next StackMapLookup, its public-libunwind steps and the crash report's code map see the object before any frame of it exists, and because the public libunwind's FDE cache takes a reader-writer lock for every lookup and change, the FDE memory is never freed and the mutator holds that lock only within one step. A writer holds the write lock for one FDE add at a time, and no signal handler of eco-run calls an unwinder (the crash report and the sampler's handler never call libunwind, SYS_014), so a signal arriving while the lock is held cannot deadlock on it. Under D2 (a') publishHot may also link Packed, only with a PauseHold the scheduler made on compile thread 0 for a demand item whose unit is not yet Published (a MutatorParked count alone is no proof, since resolve parks briefly for a published unit too).;runtime/src/jit/EcoLazyEngine.cpp, runtime/src/jit/CodeSlab.cpp, runtime/src/jit/EcoJIT.cpp, runtime/src/jit/EcoStubBlock.cpp, runtime/src/jit/EcoSlot.h, runtime/src/jit/EcoCoreSync.cpp, cmake/LLVMLibunwind.cmake, test/scripts/check-public-unwind.sh, test/jit/JitTierTest.cpp, test/jit-tier-tsan/tier_race.cpp, HEAP_100, HEAP_101, HEAP_102
```

Drop the last sentence ("Under D2 (a') ...") if 01 chose (a).

### HEAP_102 `JitLazyResolve` (amended; stays 6 fields)

These sentences change; the rest stays.

- Replace "compile threads may lower while the mutator runs (JitSpeculativeLowering) but every
  link and publication happens before main or while the mutator is parked, which linkAndPublish
  checks (a MutatorParked scope: resolve holds one, a link after start without one aborts)" with:

  "compile threads may lower while the mutator runs (JitSpeculativeLowering), and after start a
  link needs a MutatorParked scope (resolve holds one) or FreshPages placement (publishHot,
  JitHotPublication): linkAndPublish links packed and aborts without one".
- Replace "anything that would link while the mutator runs JIT code must first give such units
  pages of their own or a dual mapping (speculation, plan 06, never links ahead)" with:

  "a link made while the mutator runs JIT code puts its code on pages of its own
  (JitHotPublication), and speculation never links ahead".
- Replace "A compile thread never calls the allocator and holds no lock the mutator or a
  collector needs" with:

  "A compile thread never calls the allocator and holds no lock the mutator or a collector needs
  except the public libunwind's FDE-cache lock for the length of one unwind registration of a
  FreshPages link (JitHotPublication)".
- After "then each slot written with one release store" insert:

  "(and the publication hooks called just before, JitHotPublication)".

06 amends HEAP_102 again (tier jobs, the index's 3.7). Its amendment falls in the same sentence as
this step's first and third replacements ("A compile thread never calls the allocator ... aborts
without one"), so 06 writes it against the text this step leaves (06, Invariants).

### HEAP_101 `JitFrameWalk` (amended; stays 6 fields)

Replace "JIT FDEs are registered per unit with the public libunwind for C++ exceptions, check mode
and crash reports." with:

"JIT FDEs are registered per unit with the public libunwind for C++ exceptions, check mode and
the step over a JIT frame without a record, also by a FreshPages link while the mutator may be
walking (JitHotPublication), which is sound only because that libunwind's FDE cache takes a
reader-writer lock for every lookup and change (ECO_PUBLIC_UNWIND_LOCKED, check-public-unwind)."

The crash report walks frame records and calls no libunwind function (`JitCrashReport.cpp`, SYS_011), hence the dropped
words "and crash reports" (Index issue I6).

### Rows checked, unchanged

- HEAP_100: concurrent `addSection` and lookups, relied on as written; "A JIT calls addSection
  ... before the stores that make its functions reachable" holds for `publishHot`.
- HEAP_104: the ready check is unchanged.
- CGEN_106: "no code or data stores a body address __eco_body.n except its slot __eco_slot.n" (02 amended it for both prefixes);
  `redirect` writes only slots. **Amended by this step** (index 3.7, ruled 2026-12-18): "the slot
  holds the lazy entry until the unit is published, then the body" becomes "the slot holds the
  lazy entry until the unit is published, then its tier-0 body, and after a tier-up its tier-1
  body (JitHotPublication)". The row keeps its eight fields; no `;` is added.
- CGEN_107: no initialiser, now also refused by `linkObject` under `FreshPages`.
- SYS_011: the code map grows during the run, which tier links continue.

### Documentation

- `design_docs/theory/backend/native-drivers.md:90`. After "...which is safe only because the
  one thread that runs JIT code is waiting for that unit or has not started." add:

  "A link made while that thread runs, a tier-up's, starts its code on a fresh page instead, so
  no page holding running code changes protection, and the thread reaches the new code only
  through a slot written after a process-wide barrier that makes every core serialise its
  instruction stream (HEAP_105)."

  The fix of the stray "started. and before" in that sentence comes along.
- No user-facing doc changes (nothing is reachable from the CLI; 10 writes `docs/eco-run.md`).

---

## Gates

Every command runs once, output to a file under `/tmp/ecorun/tier/03/`, read from there. Builds
use the `build` preset (`cmake --build build --target test stress-test eco-run eco-native-lower-check`).

1. New tests first:
   - `build/test/test --filter JitTier 2>&1 | tee /tmp/ecorun/tier/03/jittier.txt`
   - then `--filter JitStub`
   - then `--filter JitLazy`
2. The walk-check and tiny-nursery leg:

   ```
   ECO_GC_WALK_CHECK=1 ECO_HEAP_CONFIG=test/support/heap-tiny-nursery.json ECO_JIT_TIER_ROUNDS=1000 \
     build/test/test --filter JitTier 2>&1 | tee /tmp/ecorun/tier/03/jittier-walkcheck.txt
   ```
3. `cmake --build build --target jit-tier-tsan` then `build/test/jit-tier-tsan/jit-tier-tsan`;
   `jit-codemap-tsan`; `jit-scheduler-tsan`.
4. `cmake --build build --target check-public-unwind check-private-unwind`.
5. The engine legs of the index's Part 5:
   - `build/test/test` (whole: the JIT E2E and the `test/jit` unit tests);
   - `build/test/stress-test`;
   - one `ECO_HEAP_CONFIG=test/support/heap-tiny-nursery.json build/test/stress-test`;
   - `run-eco-run-tests`;
   - AOT hashes against Step 0.
6. `git diff --stat -- runtime/src/allocator` empty.

**On the user's go only:** `full`, Gate B2, `run-jit-run-e2e-gc`, `ECO_HEAP_VALIDATE`, the static
musl Docker check, which for this step adds three runs in `docker/static-build.Dockerfile` beside
`:426-437`:

- `check-public-unwind` on the musl archive;
- `JitTier/CoreSync`;
- `JitTier/RedirectWhileRunning` at R = 200.

The first confirms per build what D14's evidence already shows (the musl archive is locked,
Current state 6); the others decide `membarrier` there (else `NoMembarrier`, which is correct but
means no tiering; an unlocked archive would give `UnwinderUnlocked`, the net). Without that go the step lands `partial` with
`remaining` naming them.

No `.github/workflows` edit. The proposal for CI is that `check-public-unwind` is part of `check`,
which CI already runs (**UNVERIFIED** that CI runs `check`; propose it if not, do not edit).

---

## Risks and fallbacks

| risk | how it shows | what to do |
|---|---|---|
| a future toolchain builds the static musl libunwind without threads (today's is verified locked, Current state 6, index D14) | `check-public-unwind` fails in Docker | the net: `UnwinderUnlocked`, no tiering on that build (06: reason `platform`); rebuild the archive with threads (`docker/llvm-alpine.Dockerfile`) |
| `membarrier` SYNC_CORE refused (old kernel, seccomp in Docker) | `JitTier/CoreSync` skips; `hotPublication() == NoMembarrier` | tiering off, reason `membarrier` (index); nothing else affected |
| the detector arm does not fault on some machine | `PackedLinkFaultsRunningCode` fails "detector did not fault" | raise the link count, pin A and the linker to different CPUs; if it still never faults, investigate before trusting the fresh-page test |
| demand pauses lengthened by tier links (one tier link under `linkMutex_`) | 06's/01's pause numbers | the index's Part 3.3 rule 6 bounds it to one link; a later split of `linkMutex_` (link vs publish) is out of scope |
| TLB-shootdown and `membarrier` IPIs on the mutator | 09's steady-state numbers | a few IPIs per tier link, about 900 links per self-build; negligible by estimate (UNVERIFIED, 09 measures) |
| slab growth by padding | free slab | at most one page per tier link; `kTierSlabReserve`; 00's slab table |
| `jit-tier-tsan` cannot link LLVM with g++ | link error | `CodeSlabCore` fallback (Step 10) |
| a hook misbehaves (blocks, takes a lock) | hang in a link | the hook contract in HEAP_105; 05/06 tests |
| `ECO_JIT_UNIT_MAX_OPS=0` or the table form does not give one unit per `f`/`g` | the fixture's unit count | the generator asserts the count from `e.plan()` before running; adjust the fixture |
| 01 chose (a') | 01's record | Steps 9a-9b, Design 8 |
| arm64 (later) | n/a | the argument of Design 3 does not use TSO; `redirect` and `CoreSync` are portable; `publishHot` refuses (`Platform`) until a Mac plan |

---

## Contract changes

1. **Index 3.1 "link placement"**: "under JITLink `FreshPages` selects `SlabLayout::Pages` for
   that link" becomes "under both linkers `FreshPages` moves the code end to a page boundary
   before the link window (`CodeSlab::prepareLink`); JITLink keeps its packed memory manager".
   The same in Part 1 "The packed slab" and the Part 2 row 03 ("the reuse of JITLink's
   `SlabLayout::Pages` per link"). Reasons: Design 1 and I1.
2. New names added to 3.1:
   - `EcoJIT::slabNeed`;
   - `LazyEngine::addPublishHook`;
   - `HotPublication` and `LazyEngine::hotPublication()`;
   - `CoreSync::registered()` and `CoreSync::publicUnwinderLocked()`;
   - `EcoSlot.h` (`slotLoad`, `slotStore`);
   - `ECO_PUBLIC_UNWIND_LOCKED`, `check-public-unwind`;
   - the test-only variable `ECO_JIT_TIER_ROUNDS`, read only by `test/jit/JitTierTest.cpp`.
3. Under D2 (a') only: `publishHot(unit, lowered, LinkPlacement placement = FreshPages)`.

All three were applied to the index on 2026-12-18 (Part 3.1, Part 9 rulings R3, R4, R5, R23);
nothing is left for the landing change to add.

---

## Open questions for the master

Ruled in the index, 2026-12-18 (Part 9):

1. **Contract change 1:** accepted. One fresh-page mechanism for both linkers; the fallback with a
   per-link JITLink layout is not built.
2. **HEAP_102's libunwind exception:** accepted. The writer holds the FDE-cache lock for one
   insertion, never waits for the mutator and holds no GC lock, so the mutator's wait is bounded;
   registering only while parked would need (a')-style scheduling for every tier link.
3. **Static musl without the lock:** index **D14, resolved 2026-12-18** (Part 9 U2): the static
   musl libunwind is verified locked by the pinned source, the image's build recipes and the rc1
   archive (Current state 6); no toolchain rebuild. `check-public-unwind` in the musl Docker check
   (user's go) confirms it per build; `UnwinderUnlocked` / `platform` stay as the net.
4. **No pre-main `publishHot`:** confirmed; `HOT_MS=0` queues at `markMainStarted`.

---

## Index issues

- I1 (placement under JITLink): resolved in the index, 2026-12-18.
- I2 (unwinder thread safety evidence): resolved in the index, 2026-12-18.
- I3 (placement argument under D2 (a')): resolved in the index, 2026-12-18.
- I4 (`TierOff` mapping of `HotPublication`): resolved in the index, 2026-12-18.
- I5 (HEAP_102 lock sentence): resolved in the index, 2026-12-18.
- I6 (HEAP_101 "crash reports"): resolved in the index, 2026-12-18.
- I7 (HEAP_105's order): resolved in the index, 2026-12-18.
- I8 (hook scope: code units): resolved in the index, 2026-12-18.
- I9 (`LoadOptions`): resolved in the index, 2026-12-18.

---

## UNVERIFIED items (summary)

- ~~The pinned LLVM libunwind source~~: verified (Current state 6), except `__register_frame`'s
  file:line (Step 1).
- The musl archive of today's tree: confirmed by `check-public-unwind` in the static Docker check,
  on the user's go (the source, the recipes and the rc1 archive are verified locked, Current
  state 6).
- ~~Which unwinder libstdc++'s exceptions and glibc `backtrace()` use~~: verified, LLVM
  libunwind (Current state 7, Part 10 B5).
- How `findFDE`'s linear scan grows with tier objects: measured by Step 9's `PublicUnwinderCost`
  and by 09 (B5).
- `membarrier` in Docker's default seccomp profile and in the static musl image (header,
  syscall).
- 01's D2 choice and the layout its P5 used.
- That g++ links `LLVMSupport` into the TSan project.
- That CI runs `check`.
- The IPI cost estimate.

---

## As built (2026-12-18)

Everything in "Goal" is built in the D2 (a) line and its tests pass; the series' held gates are
not run (front matter). Nothing in shipped code calls `publishHot`. Scratch is under
`/tmp/ecorun/tier-build/step03/` (the brief's location; this plan says `/tmp/ecorun/tier/03/`).

Rulings acted on:

- **R-B3** (D2 = (a), fresh pages): Design 8 and Steps 9a-9b are not built. `publishHot` is
  `publishHot(uint32_t unit, LoweredUnit lowered)`, with no `placement` and no `hold` parameter;
  HEAP_105 is written without its last sentence ("Under D2 (a') ..."); `kTierPackWaitMs` and
  `kTierLinksPerPause` do not exist. The index's "hot publication" row says so.
- **R-B2** (D3 = (a)): nothing here depends on it.
- **R-B5**: scratch and kept inputs under `/tmp/ecorun/tier-build/`.
- **R-B6**: neither known defect was met (no Bench run under the tiny nursery; no
  `run-jit-run-e2e-quick`).
- **R-B7**: the "Current state" file:line references are stale and were re-found in the code.

### Names as landed

| what | where |
|---|---|
| `enum class LinkPlacement { Packed, FreshPages }`; `CodeSlab::prepareLink(bytes, placement = Packed)`; test-only `CodeSlab::trackPages()`, `pageStates()`, `PageState { protection, code, data, codeMadeWritable, dataMadeExecutable }` | `runtime/src/jit/CodeSlab.{h,cpp}` |
| `EcoJIT::linkObject(object, anchors, placement = Packed)`; `EcoJIT::slabNeed(object, placement) -> Expected<uint64_t>` | `runtime/src/jit/EcoJIT.{h,cpp}` |
| `slotLoad`, `slotStore` | `runtime/src/jit/EcoSlot.h` |
| `StubBlock::redirect(i, body)` | `runtime/src/jit/EcoStubBlock.{h,cpp}` |
| `CoreSync::registerProcess`, `registered`, `beforeRedirect`, `publicUnwinderLocked` | `runtime/src/jit/EcoCoreSync.{h,cpp}` |
| `kTierSlabReserve` (64 MiB, provisional) | `runtime/src/jit/EcoTiering.h` |
| `eco::jit::PublishHook` (and the alias `LazyEngine::PublishHook`), `HotPublication`, `LazyEngineOptions::coreSync` and `publishHooks`, `LazyEngine::publishHot`, `hotPublication`, `addPublishHook` | `runtime/src/jit/EcoLazyEngine.{h,cpp}` |
| `LoadOptions::publishHooks`, `LoadOptions::beforeStart` | `runtime/src/jit/EcoProgramLoader.{h,cpp}` |
| `GcLeafLedger::checkRelower`, `commitRelower` | `runtime/src/codegen/EcoUnitLowering.{h,cpp}` |
| `ECO_PUBLIC_UNWIND_LOCKED`, `ECO_PUBLIC_UNWIND_NM`, target `check-public-unwind` (a dependency of `check`) | `cmake/LLVMLibunwind.cmake`, `test/scripts/check-public-unwind.sh` |
| suites `JitTier` (12 cases, forked children) and `JitTierRun` (2 cases, one spawned process each); `JitStub/RedirectNeedsPublishedSlot`; `JitLazy/PublishHook` | `test/jit/JitTierTest.cpp`, `JitStubTest.cpp`, `JitLazyTest.cpp`, `test/main.cpp` |
| fixture and generator | `test/jit/tier_redirect.mlir`, `test/jit/gen_tier_redirect.py` |
| target `jit-tier-tsan` | `test/jit-tier-tsan/`, `test/CMakeLists.txt` |

Every refusal of `publishHot` reads `tier-1 object of unit <u> refused: <reason> (HEAP_105)`.

### Step 1: `__register_frame` at source level

The pinned LLVM is `8d4fc8f1d17e64e1826346a0230a87b50ec371e4` (`deps/versions.env`). In its
`libunwind/src/UnwindLevel1-gcc-ext.c`, `__register_frame` (`:266-269`) only calls
`__unw_add_dynamic_fde`, and `__deregister_frame` (`:276-279`) only calls
`__unw_remove_dynamic_fde`. `__unw_add_dynamic_fde` (`src/libunwind.cpp:358`) parses the FDE and
calls `DwarfFDECache::add` (`src/UnwindCursor.hpp:197`), which takes the cache's write lock for
that one entry; `__unw_remove_dynamic_fde` (`libunwind.cpp:377`) calls `removeAllIn`
(`UnwindCursor.hpp:229`) under the write lock; `findFDE` (`:181`) takes the read lock; the
eh-frame-section entry points are `libunwind.cpp:382` and `:404`. So both registration paths
(RuntimeDyld's per-FDE `__register_frame` and JITLink's section call) hold the write lock for
one `add` at a time, as Design 6 W5 assumes. The file was fetched from
`raw.githubusercontent.com` (kept at `/tmp/ecorun/d14/fetched/`).

### Results

- `JitTier/RedirectWhileRunning`, R = 1,000, both linkers, plain and under
  `ECO_GC_WALK_CHECK=1` with `test/support/heap-tiny-nursery.json`: 1,000 of 1,000 rounds, main
  returns 0, about 3.7 s per linker. Per run: about 1.7 million probe calls from tier-1 code,
  about 47,000 collections inside a tier-1 frame, about 41,000 walks over stacks holding both
  tiers, 3 walks holding both bodies of one unit (the three `h` units, by the hold point). So R
  stays 1,000 in the plain leg (Step 8.4).
- Scratch control: with `StubBlock::redirect` made a no-op the case fails in its first round
  ("the slot does not hold the tier-1 body").
- `jit-tier-tsan`: four arms `ok`, no ThreadSanitizer warning. g++ 12 links `LLVMSupport`
  (`find_package(LLVM CONFIG)`, `llvm_map_components_to_libnames(support)`); the `CodeSlabCore`
  fallback was not needed.
- `check-public-unwind` passes on the glibc build
  (`/opt/llvm-mlir/lib/x86_64-unknown-linux-gnu/libunwind.so` imports the three
  `pthread_rwlock_*` functions), with its self-test.
- Tier-0 objects (13,934 files of Bench and HttpEcho at `-O0` and `-O2`) and the ten AOT objects
  are sha256-equal to step 02's. No file under `runtime/src/allocator/` changed.
- Characterisation numbers (printed by the cases, taken inside test runs on a machine that was
  not load-gated, so indicative only):

  | what | value |
  |---|---|
  | `publishHot` per object (one-function unit, both linkers) | median 127-151 us, mean 141-178 us; one outlier of 19-35 ms per run, cause not looked into |
  | tier-1 lowering of such a unit (`lowerUnitModule`, `-O2`) | median 2.8-3.1 ms |
  | `CoreSync::beforeRedirect` (membarrier, 3 busy threads, 12 CPUs) | 2.0-2.4 us |
  | slab per tier-1 object of the fixture | 4,732-4,740 bytes (one code page and about 640 bytes of data) |
  | slab per FreshPages link of a one-function object | 4,160 bytes; 22-23 us per link (JITLink) |
  | public-libunwind lookup (`unw_get_proc_info`) of the first function linked, with 0 / 1,000 / 5,000 / 20,000 further objects | 330-430 ns, flat |
  | the same for the newest function | 0.33 / 1.2-1.3 / 3.9-4.6 / 13.5-13.7 us (linear in the registrations) |

  The slab figure is the cost of FreshPages for small units: at least one page per tier-1
  object whatever its code size. 09 has it for `kTierSlabReserve`.

- The untiered path (the long self-build with the rebuilt stock `eco-run`, output equal to the
  compiler MLIR each time): `-O2` 143.61 s; `-O0` 163.88 s, then 150.74 s in a repeat, with step
  01's binary at 150.10 s as the control. Step 01 had 142.92 / 143.06 s and 148.84 / 150.27 s.
  The first `-O0` run is an unexplained outlier (step report, section 5).

### Deviations from this plan

1. **Order of work.** The product code was written before the tests, so the "see it fail"
   steps have no red-build record. What stands in for them: the controls inside the cases
   (`PackedLinkFaultsRunningCode`, the packed halves of `LinkFreshWhileRunning`,
   `FreshPagesProtocol` and the `slab-pages` arm), and the no-op `redirect` scratch control
   above.
2. **`FreshPages` always moves the code end** to the next page boundary (the prototype moved it
   only when the page held code). `CodeSlab::freeBytes()` already rounds the code end up, so the
   skip costs nothing against it; `slabNeed` still adds one page.
3. **The `slab-pages` control is in the test, not a scratch patch.** `CodeSlab` records page
   states when `trackPages()` was called (tests only), with two sticky violation flags. The
   packed placement is the control: it must set `codeMadeWritable`. `JitTier/FreshPagesProtocol`
   is the same check in the main test binary, single-threaded.
4. **The GC-leaf ledger at a relower** (left to this step by 02): `publishHot` runs the
   ledger's ordinary check and `checkRelower` (a tier-1 report that leaves unstamped a function
   its tier-0 report stamped is refused: a unit linked since may call it with no safepoint),
   and commits with `commitRelower` (leaf declarations only, so a stamp only the tier-1 body has
   is never relied on). `JitTier/LedgerRelower`.
5. **`RedirectWhileRunning` runs in a spawned process per linker** (suite `JitTierRun`, cases
   `JitTier/RedirectWhileRunning (RuntimeDyld)` and `(JITLink)`), because it runs a program with
   a heap through `eco::runProgram`, which no forked-child case does. `--filter JitTier` runs
   them with the rest.
6. **The fixture has a fourth kind of unit, `@mk`**, which builds the tuple. With the tuple
   built inside `f<i>`, LLVM at `-O2` removed the allocation and the tier-1 frame held no root.
7. **"`public unwinder lookups:` above 0 under `ECO_GC_WALK_CHECK=1`" (Step 8.2) is wrong for
   this program**, and so is Design 6 W5's reading of it. That statistic (`public_lookups`)
   counts only the fast walk's single steps over a JIT frame *without a record*, and at a
   collection every JIT frame of the fixture is at a call with a record, so it stays 0. What
   check mode does do is walk the whole stack with the public libunwind at every collection and
   at every resolver entry. The case asserts `checked_walks > 0` instead and prints all three
   counts (about 75,000 whole-stack walks and 1,004 resolver check walks per run, beside 1,000
   registrations). A JIT frame without a record under a collection is not exercised by this
   step's tests.
8. **`PublicUnwinderConcurrent` and `PublicUnwinderCost` look up by `unw_set_reg(UNW_REG_IP)`
   and `unw_get_proc_info`** on a local cursor, not by stepping a built stack, and make their
   2,000 / 20,000 objects by writing another 9-character symbol name into one compiled object.
9. **`StubBlock::redirect` also aborts for a function its block does not cover**, and
   `linkObject` under `FreshPages` refuses `__mod_init_func` as well as `.init_array`.
10. **A `std::bad_alloc` once the link began ends the run** (R-I, the index's row), which
    HEAP_105 now says; the plan's row text said "never ends the run" without the exception.
11. **CGEN_107** is unchanged, as "Rows checked" says; HEAP_105 carries the FreshPages
    initialiser refusal.

### Still unverified

- `check-public-unwind` on the static musl archive, and `membarrier` under Docker's default
  seccomp profile and in the static image: the Docker check, on the user's go.
- That CI runs `check` (and so `check-public-unwind`): not looked up; no workflow was edited.
- `PackedLinkFaultsRunningCode` and the packed half of `LinkFreshWhileRunning` need the caller
  thread to run on another CPU during a link's writable window to fault. They did in every run
  here (12 CPUs); on a one-CPU host the control could fail to fault. **Changed in step 04
  (2026-12-18):** both controls now pass with the line `control not observed` when the child ends
  normally without a fault (`faultControl` in `test/jit/JitTierTest.cpp`); they still fail on any
  other end. The deterministic control is the packed half of `JitTier/FreshPagesProtocol`. The
  FreshPages assertions are unchanged.
- macOS arm64 and Windows: `publishHot` refuses (`HotPublication::Platform`); not built or run.

