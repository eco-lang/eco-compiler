---
status: partial
updated: 2026-12-17
remaining: "A2 on the compiler (needs a bootstrap's eco-compiler-boot.mlir); step 11 (needs a Mac); A8, A9, A10, A12 (the user's go: run-aot-e2e, a self-compile, ECO_HEAP_VALIDATE, full); the static musl and Stage D configure (the user's Docker build); A1 row 2 reads FAIL by the bench's own host-frame definition (see As built)"
---

# `eco run` JIT 08: a GC stack walk over JIT frames without the linear FDE scan

Part of the series indexed in `plans/eco-run-jit.md`. Rulings applied:

- **M1:** invariant HEAP_101, row name `JitFrameWalk`, six fields.
- **M8:** the acceptance lists `build/test/test`, `build/test/stress-test` and one tiny-nursery
  stress-test run.
- **M27:** this plan's scope: a backend check; the frame-record walk only in processes with JIT code,
  decided by address; a differential mode everywhere; fatal corruption and early-end checks; Linux
  x86-64 verified, macOS after a "needs a Mac" step. (M27's second item, "wrappers that cannot
  absorb a statepoint", is void: 05 deletes the `_mlir_` wrappers before this plan lands, contract
  3.6.)
- **M29:** a plan places requirements only on plans that land after it; a change to code an earlier
  plan created is a step of the later plan. Every registration of JIT code with this plan's
  `JitCode` registry is therefore a step here, not a requirement on 05.
- **M31 U2:** `eco run` is enabled on Windows; the Windows walk defect stays a stated defect here.
- **Lazy-round contract** (`CONTRACT-LAZY.md`): M33b as replaced by M34 (order **01, 02, 03, 04,
  05, 06, 07, 08, 09, ...**: this plan lands after 06 and 07, because its bound A2 is measured on a
  compiler-sized `eco-run` run; until then the GC walk over JIT frames uses today's unwinder path,
  correct and slower), M33c (platforms), M33e (no collection while the mutator is in the
  resolver), M33f (per-unit publish order, unwind data included), contract section 4 row 08.
- **M35 (reconciliation round):** M35n (10's `ECO_JIT_UNIT_MAX_OPS=0` leg runs with
  `ECO_GC_WALK_CHECK=1`), M35o (index row 08 depends on 02, 04, 05, 07), M35d (cap 0 is the
  canonical "one function per unit").

**Reconciliation round (2026-12-15).** Every name this plan once marked "(05)" or "(07)" is now
mapped to the final text of `plans/eco-run-jit-05-lazy-engine.md` and
`plans/eco-run-jit-07-host-binary.md` ("Depends on"): the slab is `EcoJIT::codeSlabRange()`, the
stub block's text is the code range of the `<eco stub object>` the engine announces, the resolver
is host assembly `__eco_jit_resolver` in `runtime/src/jit/EcoJitResolver.cpp` (outside the slab),
the ranges are registered in `LazyEngine::start()` and removed in `~LazyEngine()`, units are
emitted by `emitObjectFile` itself (one site), the private unwinder reaches every host through
05's `EcoProgramLoader` library, and the eager leg is `ECO_RUNNER_FLAGS=--eager`. Plan 06
(speculative lowering) changes nothing here ("Plan 06" under "Depends on"). The check walk in
`eco_jit_resolve` runs after 05's compile-thread guard and only on a thread with a heap.

**Changes in the lazy rewrite.** The eager draft landed before 05 and registered each loaded
object's text with `JitCode` from `EcoJIT`'s load listener, made the `_mlir_` wrappers call
`noinline`, checked the JIT IR path (`JITInvokePacked`) and left the slab registration and the
bound A2 to 05. Now 05's lazy engine exists when this plan starts: there are no wrappers and no IR
path, code lives in one code slab, every call goes through a stub, and first calls park the mutator
in a resolver. So this plan registers the slab, the stub block's code and the resolver itself (three kinds
of range), makes a GC walk that meets a stub or the resolver fatal (stubs have no frame; the
resolver never runs a collection, M33e), adds a check-mode walk at every resolver entry that steps
through the resolver's frame, puts the backend check on 05's in-memory emission, and measures A2 on
a lazy and an `--eager` compiler-sized run. FDEs now grow with the functions lowered; the Fast walk
does not depend on their number (A1), the public unwinder does (Runs, "FDE growth").

## Goal

When this plan is done:

1. **Build-time guarantee.** Every object eco emits, AOT or JIT, has `"frame-pointer"="all"` on
   every function that contains a `gc.statepoint`. A violation is an error before any machine code
   is made: `checkStatepointFramePointers` runs first in every function that calls
   `addPassesToEmitFile` (today `emitObjectFile` only; after 05 also the lazy engine's in-memory
   emission of a unit). AOT objects stay byte-identical: the check emits nothing.
2. **The JIT walk.** In a process that has JIT code registered (`Elm::StackUnwind::JitCode`, an
   address registry), the GC's stack walk (Linux x86-64) works as follows:
   - **Frames with a record in JIT code** (a frame whose return address is in the code slab and has
     a stack-map record) are stepped by their frame record: two loads, no unwinder lookup.
   - **Host frames** are stepped by a private, symbol-localised copy of LLVM libunwind. That copy
     never sees the JIT's registered FDEs, so it never runs the linear scan, however many units are
     lowered. After a run of compiled frames, it is re-seeded at the first host frame.
   - **A JIT frame without a record** takes one counted step of the public libunwind. In the lazy
     engine none should exist during a collection (record-less JIT code is stubs and lazy entries,
     which have no frame); the count is 0 in A2.
   - **A return address in a stub or in the resolver** ends a GC walk with a fatal error: stubs have
     no frame and never call, and no collection runs while the mutator is in the resolver (M33e).
3. **Native executables, `.so`, `.node` and embeddings keep today's walk in production.**
4. **Fatal conditions:**
   - a corrupt frame record (return address 0, an fp below the frame's sp, not 16-aligned, or whose
     record `[fp, fp+16)` ends above the top of the thread's real stack);
   - a walk that ends before reaching the program's entry frame (the walk floor);
   - a GC walk that meets a stub or resolver return address.
5. **Differential mode.** `ECO_GC_WALK_CHECK=1`, and every `ECO_HEAP_VALIDATE` build, run both
   walks on every collection, in native and JIT processes alike, and abort on any difference. In a
   JIT process they also run, without reading any slot, at every entry to the lazy resolver, so the
   resolver's frame is stepped by both unwinders on every first call.
6. **A new statistic** (`ECO_GC_STATS` builds, no phase timers needed) reports walk time, frames,
   frame-record steps, re-seeds, public-unwinder lookups and resolver checks. A2 and the A2 rows of
   11 and 13 read it.

Non-goals:

- Windows (M31 U2; the confirmed gap is under "Not covered").
- macOS arm64 in production: it keeps today's walk until step 11 ("needs a Mac") passes.
- Linux arm64: no frame-record layout guarantee (see Platforms).
- Faster FDE registration or deregistration (11).
- Crash backtraces and the crash reporter's own unwinding (15; this plan gives it `JitCode::kindAt`
  and a resolver whose unwind data both unwinders have stepped).
- Changing which functions get frame pointers (CGEN_073's stamp is unchanged; it gains an
  enforcement check).

## Depends on / provides

### Used from earlier sub-plans

Index Part 4 (M35o): 08 depends on 02, 04, 05 and 07 (and through them on 03). 06 lands between
05 and 07 and changes nothing this plan uses ("Plan 06" below). The names below are the final
texts of 05 and 07 (2026-12-15); step 5.0 confirms them against the landed code before any edit.

- **02** (`plans/eco-run-jit-02-program-start.md`):
  - `eco::runProgram(const ProgramHooks&)` in `runtime/src/platform/ProgramStart.cpp`. Its
    anonymous-namespace `runOnThisThread(RunState &st)` makes the one call
    `const bool called = h.callMain(h.context, &mainValue);` (02's D5 code block), on the thread
    that ran `alloc.initThread()`. Every host runs programs through it: native executables,
    `eco-run`, `EcoRunner`, `ecoc -emit=jit`, `eco_embed.cpp` (02 D6). This plan wraps that one
    call to set the walk floor (step 6).
- **04** (`plans/eco-run-jit-04-multi-section-stackmap.md`):
  - `StackMap::lookup()` once per walk, `StackMapLookup::find(ra)` per frame, unchanged.
  - 04's host contract: item 1 (a unit's section is added after the link and before any of its
    code can be reached), item 3 (removed only when no frame of it is on any stack), one
    `removeSections` at engine teardown (05's `~EcoJIT`).
  - 04's sections are **not** used to decide "JIT code". A section's span is "the lowest and one past
    the highest return address its records give" (04, 'Terms'); it misses JIT code without records
    (stubs, lazy entries), and it cannot tell JIT from native code (native executables
    `parseInPlace` their section). So this plan keeps its own address registry (`JitCode`).
- **05** (`plans/eco-run-jit-05-lazy-engine.md`; M19, M33d-M33f):
  - **The code slab** (M19, 05 Design 9): `eco::jit::CodeSlab` (`runtime/src/jit/CodeSlab.{h,cpp}`),
    one reserved range of at most 2 GiB (`kMaxCodeSlabBytes`, `ECO_RUN_CODE_SLAB_MB`) holding
    every byte the JIT loads: units, the data unit, the stub block, RuntimeDyld's stubs and GOT
    entries. It is owned by `EcoJIT` and reserved in `EcoJIT::create`; its range is
    `EcoJIT::codeSlabRange()` (`std::pair<uint64_t, uint64_t>`, `[begin, end)`; also
    `CodeSlab::range()`), and the engine reaches its `EcoJIT` as `LazyEngine::jit()`.
  - **The stub block** (05 Design 7): `eco::jit::StubBlock` (`runtime/src/jit/EcoStubBlock.{h,cpp}`),
    written as bytes into the slab by `StubBlock::create(...)` inside `LazyEngine::start()` (05
    Design 2 step 6), before any unit is linked. Its code part (one `r-x` range: per function a
    stub, one indirect jump through its slot, then the lazy entries, each loading the function
    index and jumping through the resolver cell; no frame, no call, no stack-map record) is the
    one `code` range of the `eco::jit::JitObject` named `<eco stub object>` that the engine gives
    to `EcoJIT::announceObject`. One CIE and one FDE (05 Design 7, "Unwind data, in full") cover
    the code part with the rule "the frame is the caller's call frame", registered with
    `__register_frame`. Its slots and the resolver cell are in a separate `rw-` part.
  - **The resolver** (05 Design 8): host assembly `__eco_jit_resolver` (x86-64 ELF, `.hidden`,
    file-scope `__asm__` in `runtime/src/jit/EcoJitResolver.cpp`; the arm64 Apple variant is
    written for 05's Mac step), **outside the slab**; its CFI is in the host executable's own
    `.eh_frame` (`.cfi_startproc` ... `.cfi_endproc`), and its first instructions build a standard
    frame record (05's frame rule, HEAP_102). It saves the argument registers and calls
    `extern "C" void *eco_jit_resolve(uint32_t i)` (same file), which fails at once on a compile
    thread (`onCompileThread()`, an initialiser reaching a stub) or with no engine
    (`fatalNoEngine`), and otherwise waits in `LazyEngine::resolve(i)` on the mutator. The
    resolver has a `.size` directive but no end label (this plan adds one, step 5).
  - **Per-unit publication** (05 Design 9, M33f as 05 does it): the object linked and relocated in
    the slab with its FDEs registered (`EcoSectionMemoryManager::registerEHFrames`,
    `__register_frame` per FDE, today `runtime/src/jit/EcoJIT.cpp:160-177`) and the instruction
    cache made coherent, all inside one lookup; then 04's `addSection`; the listeners; the
    initialisers; one release store per slot; the mutator released. Units are never freed.
    `eco-run`'s engine is never destroyed; `EcoRunner`'s and `ecoc`'s are destroyed after their
    program ran (the `LinkedProgram` goes out of scope).
  - **The engine and its teardown** (05 Design 12): `eco::jit::LazyEngine`
    (`runtime/src/jit/EcoLazyEngine.{h,cpp}`), created by `eco::jit::loadProgram` and started by
    `LazyEngine::start()` (05 Design 2 steps 6-8) on the loading thread, before `loadProgram`
    returns, so before any guest code runs. It owns its `EcoJIT` (`std::unique_ptr<EcoJIT>`, an
    argument of `LazyEngine::create`). `~LazyEngine()` calls `finishForExit`, clears the resolve
    target (`setResolveTarget(nullptr)`) and joins the compile threads; then the owned `EcoJIT` is
    destroyed, and `~EcoJIT()` removes the stack map sections (04's `removeSections`) and frees
    the slab.
  - **Unit emission to memory** (05 Design 5 item 5, step 2): there is no separate emitter.
    `emitObjectFile` (`runtime/src/codegen/EcoBackend.cpp`, today `:415-434`) writes into
    `*EcoBackendJob::objectBuffer` when it is set, and the gate that calls it becomes
    `!job.objectFilePath.empty() || job.objectBuffer`. So every JIT object (each lazy unit, the
    data unit, every unit under `--eager`, pinned units) goes through `emitObjectFile`, the one
    function that calls `addPassesToEmitFile`.
  - **The library** (05 step 3): the engine, `EcoJIT` and the loader are in the static library
    `EcoProgramLoader` (`runtime/src/codegen/CMakeLists.txt`), which `ecoc` links, `EcoRunner`
    links `PUBLIC`, and 07's `EcoRunDriver` links `PUBLIC` (so `eco-run` gets it).
  - **The eager switch** (05 Design 16): `EcoRunner::Options::eager`; for the test binaries and
    `ecoc`, `ECO_RUNNER_FLAGS=--eager` (read by `applyLoadFlags`); `ECO_JIT_EAGER=1` sets the same
    `LoadOptions::eager` (05 Design 12).
  - **What 05 deletes** (contract 3.6): `BackendKind::JITInvokePacked`, the `_mlir_` wrappers
    (`packFunctionArguments`), the IR path of `EcoJIT`. So no record-less wrapper frame exists, and
    `eco_main` is called through its stub directly by `callMain` (02's hook table).
- **07** (`plans/eco-run-jit-07-host-binary.md`): the `eco-run` executable, CMake target `eco-run`
  (in ALL), `build/runtime/src/codegen/eco-run` in the `build` tree, defined in
  `runtime/src/jit/EcoRun.cmake` with its driver library `EcoRunDriver`; its command line
  (contract 3.8: `-O0`..`-O3`, `--jit-threads`, `--eager`, `--program-name`, `--verbose`, ...;
  06 adds `--speculate`); `eco-run [options] <program.mlir> [-- guest args]`; its tests, CMake
  target `run-eco-run-tests` (`test/eco-run/`), with the cases `deep-recursion` and
  `gc-small-nursery` (lazy and `--eager`).
- **Plan 06** (`plans/eco-run-jit-06-speculative-lowering.md`, lands after 05 and before 07): idle
  compile threads lower units ahead of their first call, but a unit is still linked and published
  only on its first call while the mutator is parked (06 Design 2). Nothing this plan uses
  changes: `JitCode` ranges are added and removed only at engine start and destruction; units
  are linked (so FDEs registered, stack map sections added) only before `main` or while the
  mutator is parked; the resolver is still entered on every first call, also of a unit lowered
  ahead, so step 7's check walk still runs at every first call; compile threads never walk a
  stack and never touch `JitCode`. 06's own requirement on this plan is "none beyond 05's"
  (06, "Requirements on later plans"); its reason, "register code with `JitCode` only inside
  links", should read "add and remove `JitCode` ranges only in `LazyEngine::start()` and
  `~LazyEngine()`" (a link registers FDEs and a stack map section, never a `JitCode` range). The
  one effect: A2's lazy run uses 06's default policy, which A2 records (Acceptance).

### Changes to code that earlier plans created (steps of this plan, M29)

| file (creator) | change | step |
|---|---|---|
| `runtime/src/codegen/EcoBackend.{h,cpp}` (today) | `checkStatepointFramePointers`, called at the top of `emitObjectFile` | 1 |
| (05's unit emission) | none of its own: 05 emits units through `emitObjectFile` (with `EcoBackendJob::objectBuffer`), so the call above covers them | 1 |
| `runtime/src/jit/EcoLazyEngine.{h,cpp}` (05) | member `std::vector<uint64_t> jitCodeIds_`; `JitCode::add` of the slab (`Code`), the stub block's code part (`Stubs`) and the resolver (`Resolver`) in `LazyEngine::start()`; `JitCode::remove` of each in `~LazyEngine()` | 5 |
| `runtime/src/jit/EcoJitResolver.cpp` (05) | a hidden end label `__eco_jit_resolver_end` after the resolver's last instruction | 5 |
| `runtime/src/jit/EcoJitResolver.cpp` (05), `eco_jit_resolve` | the check-mode walk (`checkStackWalkHere`) after the no-engine and compile-thread guards, on a thread with a heap | 7 |
| `runtime/src/jit/EcoRun.cmake` (07) | `target_link_libraries(eco-run PRIVATE eco::private_unwind)` | 4 |
| `runtime/src/codegen/CMakeLists.txt` (today; 05 moved the engine into `EcoProgramLoader`) | `ecoc` (PRIVATE) and `EcoRunner` (INTERFACE) link `eco::private_unwind` | 4 |
| `runtime/src/platform/ProgramStart.cpp` (02) | `callMainWithWalkFloor` around `runOnThisThread`'s `callMain` call | 6 |

**The JIT hosts when this plan lands.** All of them run 05's lazy engine (M33b: 05 is the first
engine `eco-run` has and is proven inside `EcoRunner`, `stress-test` and `ecoc -emit=jit`), so the
one registration in the engine (step 5) covers every host.

| host | engine compiled into | `JitCode` source | private unwinder linked by |
|---|---|---|---|
| `eco-run` (07) | `EcoProgramLoader`, through 07's `EcoRunDriver` (`PUBLIC`) | step 5, `LazyEngine::start()` | step 4, `EcoRun.cmake` |
| `ecoc -emit=jit` | `EcoProgramLoader` (05 step 3; `ecoc.cpp`'s `runJIT` calls `loadProgram`) | step 5 | step 4, `ecoc` |
| `EcoRunner` | `EcoProgramLoader`, linked `PUBLIC` by `EcoRunner` (05 step 3) | step 5 | step 4, `EcoRunner` INTERFACE |
| `build/test/test`, `build/test/stress-test` | through `EcoRunner` (whole-archived, `test/CMakeLists.txt:313-322`, `:389-407`) and its `EcoProgramLoader` | step 5 | `EcoRunner`'s INTERFACE item |

`eco::private_unwind` is not linked as an item of `EcoProgramLoader`: its object is an
`INTERFACE` source, and `EcoRunner` and `EcoRunDriver` link `EcoProgramLoader` `PUBLIC`, so the
object would become a member of those two static libraries; `test` whole-archives `EcoRunner`
and would then define the four `ecopu_*` symbols twice (step 4, "Why INTERFACE").

### Provided to later sub-plans

| what | where | used by |
|---|---|---|
| `Error eco::checkStatepointFramePointers(const llvm::Module&)` | `runtime/src/codegen/EcoBackend.{h,cpp}` | every object emission path; 11, 12 if they add one |
| `Elm::StackUnwind::JitCode::{Kind, add, remove, contains, kindAt, any}` | `runtime/src/allocator/StackUnwind.{hpp,cpp}` | the engine (this plan's step 5), 11 (same slab), 15 (crash-report labels) |
| `eco::private_unwind` (INTERFACE target carrying the private libunwind object) | new `cmake/EcoPrivateUnwind.cmake` | `ecoc`, `EcoRunner` (INTERFACE), `eco-run`; 11's and 05's tools need it only if they collect |
| `ThreadLocalHeap::setStackWalkFloor(uintptr_t)` | `runtime/src/allocator/ThreadLocalHeap.hpp` | `runProgram` (02's file, edited here) |
| `ThreadLocalHeap::checkStackWalkHere(const char *where)`, `Elm::checkStackWalkHereIfMutator(const char *where)` | the same | `eco_jit_resolve` (05's `EcoJitResolver.cpp`, edited here, through the free function) |
| env var `ECO_GC_WALK_CHECK=1` (runtime diagnostic, M27) | `ThreadLocalHeap.cpp` | acceptance runs of 11, 13; 10's `ECO_JIT_UNIT_MAX_OPS=0` leg (M35n) |
| GC statistics block `Stack walk (HEAP_101):` | `GCStats.{hpp,cpp}`, printed by `GCStats::print()` in every `ECO_GC_STATS` build | the bound A2 |

### Requirements on later sub-plans (09, 10 and 11-15 only, M29)

- **10:** the smallest-unit leg (`ECO_JIT_UNIT_MAX_OPS=0`, M35d: nearly every call through a stub
  and a first call into the resolver) runs with `ECO_GC_WALK_CHECK=1`, so the resolver
  check-walk of step 7 runs at nearly every function's first call in the parity corpus (ruled by
  the master, M35n).
- **11:**
  - keep eh-frame registration with the public libunwind (`EHFrameRegistrationPlugin` is fine);
  - keep the three `JitCode` registrations of step 5 where they are, in `LazyEngine::start()` and
    `~LazyEngine()`, independent of the linker (the slab is 05's object; under JITLink the same slab
    is allocated from, M19); `~EcoJIT` does not touch `JitCode`; JITLink has no RuntimeDyld
    listener, which this plan does not use;
  - keep `checkStatepointFramePointers` first in any new emission function;
  - show A2 under JITLink (the A2 commands of this plan, with `ECO_JIT_LINKER` set as 11 defines).
- **12:** its per-unit object transform runs after code generation and changes no frame layout;
  nothing more is needed. If it adds an IR pass, the check runs after it (it is first in emission).
- **13:** cached units load through the same engine into the same slab and register their FDEs as a
  fresh unit does (M33f); show A2 on a warm-cache run.
- **14** (measurement and design only): its design for re-lowering hot functions keeps `JitCode`'s
  contract: new code lies inside the slab registered before the guest starts; never `JitCode::add`
  or `remove` while the guest runs; replaced bodies are never freed while a frame can exist (04
  item 3).
- **15:**
  - the crash reporter may label a pc with `JitCode::kindAt` (stub, resolver, JIT code); the
    resolver's unwind data is the one both unwinders step in step 7's check walk;
  - the release builds need `ld.lld` and `llvm-objcopy` at configure time (step 4 names them);
  - Windows documentation lists the gap under "Not covered" (M31 U2: a known defect of the enabled
    `eco run` on Windows).

## Current state (verified 2026-12-15)

Line numbers are of today's tree. 02, 03, 04, 05 and 07 land before this plan and edit some of the
files cited (02: `ProgramStart.cpp`, the hosts' hook bodies; 04: `StackMap.{hpp,cpp}` and one comment
in `ThreadLocalHeap.cpp`; 05: `EcoJIT.{h,cpp}`, `EcoBackend.cpp`, the hosts; 07: `eco-run`). The
walk, the cursor and the statistics files below are edited by no earlier plan except 04's one
comment.

### The walk today

- **`ThreadLocalHeap::collectStackRootsFromStackMap`** (`ThreadLocalHeap.cpp:1468-1537`):
  - `lookup()` once (`:1472`);
  - the context captured in its own frame (`:1497`), or the HEAP_096 transition frame;
  - `Cursor cur(...)` (`:1498`);
  - `do { ++frames_walked; ip = cur.ip(); rec = sm.find(ip + 0); … } while (cur.step());`
    (`:1502-1537`). Only `Indirect` locations are read (`:1513`); a `getRegister` failure is
    skipped silently (`:1517-1519`); heap slots are pushed (`:1534`).
  - Callers: `minorGC` (`:861`), `majorGC` (`:964`), `startMarkCycle` (`:1185`).
  - The function is outside every TLA-REGION (the last region in the file ends at `:1423`).
- **The cursor (POSIX):**
  - `StackUnwind.hpp:62-90`;
  - `StackUnwind.cpp`: `unw_init_local` `:111`, `unw_step` `:117`, `unw_get_reg` `:129`, `:142`.
    The DWARF↔libunwind numbering is the identity (`:94-98`).
  - `captureHere` uses `unw_getcontext` (`StackUnwindCapture.hpp:35`).
- **Windows:** `RtlLookupFunctionEntry` + `RtlVirtualUnwind`; `step` returns false at a pc with no
  function entry (`StackUnwind.cpp:59-68`).
- **Statistics:** `stack_walk_ns`, `frames_walked` and `frames_matched` are recorded only under
  `ENABLE_GC_PHASE_TIMERS` (`ThreadLocalHeap.cpp:862-866`). They are printed only by
  `printThreadedGcBlocks` (`GCStats.cpp:2207-2208`, `:2248-2254`), which `print` calls only with
  phase timers (`GCStats.cpp:1314-1316`; declared `GCStats.hpp:1250-1252`). `build` has
  `ECO_GC_STATS` ON and phase timers OFF.
- **How per-thread stats are combined:** a `ThreadLocalHeap`'s `GCStats stats_`
  (`ThreadLocalHeap.hpp:626`) is merged with `GCStats::combine` (`GCStats.cpp:777`) at thread
  cleanup (`Allocator.cpp:383-385`, `:1113-1115`).
- **The transition frame** (HEAP_096): `ThreadLocalHeap::hostBoundary()`/`setHostBoundary`
  (`ThreadLocalHeap.hpp:491-492`); while set, the walk starts there (`ThreadLocalHeap.cpp:1498`).

### Frame pointers and where a statepoint can lose one

- **The stamp** (CGEN_073): `runRS4GCAndMaybeFramePointers` (`EcoBackend.cpp:1063`) stamps
  `frame-pointer=all` right after RS4GC on every definition containing a statepoint or a call to
  `eco_gc_push_stack_range` (`EcoBackend.cpp:1128-1182`).
- **The optimiser runs after the stamp** on the partition path, which 05's unit lowering reuses
  (contract 3.6): partition RS4GC (`:5619-5622`), then partition opt (`optimizePartitionModule`,
  `:5624-5631`), then `emitObjectFile` (`:5636`); the same order in the fallback split
  (`:752-771`). So the inliner can move a statepoint into a function after the stamp.
- **Evidence that it does not happen today, outside the old wrappers** (eager-round census,
  `jit-series/14/census2/`, 439 of the 1,699 E2E MLIR artifacts, `ecoc -emit=llvm`, the stamp
  emulated, `opt -O0/-O2/-O3`): every violation was an `_mlir_` wrapper; with the wrappers' calls
  `noinline`, 0 violations among 48,913-48,961 statepoint functions at every level. AOT: the
  compiler binary `stats-lowering-mem/base.elf` has 231,701 / 231,701 records with CFI
  `CFA=RBP+16`. The wrappers are gone after 05 (contract 3.6), so neither census needs a rerun;
  step 1 runs the check over the real pipelines instead (its checks).
- **Other ways a statepoint could reach an unstamped function:**
  - *Outlining:* the x86-64 codegen pipeline has no Machine Outliner (`llc -O3
    --debug-pass=Structure` lists none), and eco runs no IR outliner. The check runs on IR, after
    the last IR pass, before codegen.
  - *Merged functions:* `MergeFunctions` is not in eco's pipelines nor in the default `-O2/-O3`
    pipelines. If one were added, the check covers it.
  - *Thunks:* `$cap` copies and fast-call clones are made in MLIR, before RS4GC, and are stamped
    like any other function; so are 05's per-unit import copies (contract 3.3).
  - *`__eco_init_globals`* has no `gc` attribute (`census2/a.ll`), registers global roots and the
    type graph (`runtime/src/codegen/Passes/EcoToLLVMGlobals.cpp:15-30`), and runs before
    `callMain`, without a walk floor.

### Object emission paths (where the check goes)

- **Every AOT object goes through `emitObjectFile`** (`EcoBackend.cpp:415-434`). Its own comment
  (`:144-153`) calls it "the emitObjectFile funnel": serial, whole-module, both parallel-split
  variants, single-object inline pipeline. Callers: `:5636` (serial, deferred RS4GC, EcoSplit
  partitions), `:771` and `:822` (fallback `SplitModule`).
- **`addPassesToEmitFile` appears only in `emitObjectFile`** (`EcoBackend.cpp:426`) today, and
  `TMOwningSimpleCompiler` only in `EcoJIT.cpp:420` (grep over `runtime`, `test`, 2026-12-15). 05
  emits units in memory through `emitObjectFile` itself (`EcoBackendJob::objectBuffer`, 05 step 2)
  and deletes the IR path (`JITInvokePacked`, `EcoBackend.cpp:5644-5660` today, and ORC's
  `TMOwningSimpleCompiler`), so `emitObjectFile` stays the one emitter. Step 1 still places the
  check by grep, so a later emitter cannot be missed.
- **`DumpLLVMText`** (`ecoc -emit=llvm`) emits no object.

### Unwind data of JIT code, and the FDE count

- Today each loaded object's `.eh_frame` is registered FDE by FDE: `registerEHFrames` walks the
  section and calls `__register_frame(P)` for every entry whose CIE pointer is not 0
  (`EcoJIT.cpp:160-177`). Windows registers nothing (`EcoJIT.cpp:45-54`).
- LLVM libunwind keeps dynamically registered FDEs in one flat array (`DwarfFDECache`,
  `UnwindCursor.hpp:144-171`): `add` appends under a write lock, growing by doubling
  (`:197-217`); `findFDE` scans it from the start under a read lock (`:181-194`), and `step` reaches
  it only after the static lookup failed (`:2995-2999`). Source copy
  `jit-series/09/src/` (that it is the exact revision of `/opt` is UNVERIFIED; `/opt` ships no
  sources; behaviour matched in both spikes).
- **In the lazy engine the count grows with the functions lowered** (M33f registers unwind data per
  unit): one FDE per function of each published unit, import copies included, plus the stub
  block's one FDE (05 Design 7). The resolver adds none: it is host code, described by the host
  executable's static `.eh_frame`. A compiler run lowers up to the program's 67,646 functions
  (04, 'Current state'); `--eager` registers all of them before `main`.
- **Measured (Runs, "FDE growth", this round):** `__register_frame` costs 41-63 ns per FDE at any
  count up to 256,000 (amortised append). A public lookup of the newest FDE (the end of the array)
  costs 0.86 µs at 1,000 FDEs, 10 µs at 16,000, 81 µs at 64,000 and 369 µs at 256,000; of the
  oldest, 0.21-0.25 µs at any count; of a host pc (static `eh_frame_hdr` lookup first), 0.16-0.17
  µs at any count. So every public lookup of a JIT pc costs time linear in the FDEs registered
  before it, and in a lazy run the units lowered late cost the most.

### The private copy's ingredients

- `/opt/llvm-mlir/lib/x86_64-unknown-linux-gnu/` has `libunwind.so` and `libunwind.a` (PIC).
- `cmake/LLVMLibunwind.cmake`:
  - picks the `.a` under `ECO_STATIC` and the `.so` otherwise (`:95-113`);
  - search prefixes from `LLVM_INSTALL_PREFIX`, `LLVM_LIBRARY_DIR` and `CMAKE_PREFIX_PATH`;
  - `LLVM_LIBUNWIND_LIBRARY_DIR` at `:158`; in `build` the library is
    `/opt/llvm-mlir/lib/x86_64-unknown-linux-gnu/libunwind.so` (`build/CMakeCache.txt:532`).
  - The top-level `CMakeLists.txt` includes it inside `if(NOT ECO_FRONTEND_ONLY)` (`:47-49`).
    `cmake_minimum_required(VERSION 3.20)` (`:1`): `add_dependencies` on an INTERFACE library
    (3.19) and cross-directory `GENERATED` sources (policy CMP0118, 3.20) both work.
- **Stage D** (`ECO_GLIBC_OUTPUT_RUNTIME`):
  - It is an archive-only configure (`docker/static-build.Dockerfile:149-163`) that builds the
    archives users' `.so`/`.node` outputs link.
  - It gates off MLIR, and with it `ecoc`, `EcoRunner` and the `eco-run` CMake
    (`runtime/src/codegen/CMakeLists.txt:47-614`, `:1554-1631`).
  - Its libunwind is apt `libunwind-21-dev` (`static-build.Dockerfile:102-142`).
- **The musl release image** installs Alpine's `llvm-libunwind-static` and `lld`
  (`static-build.Dockerfile:176-191`) as well as `/opt/llvm-mlir`'s full install (built with
  `LLVM_ENABLE_RUNTIMES="libunwind"` and `lld`, `docker/llvm-alpine.Dockerfile:76-84`; copied at
  `static-build.Dockerfile:225`, `/opt/llvm-mlir/bin` first on `PATH` at `:235`). Which
  `libunwind.a` `LLVM_LIBUNWIND_LIBRARY` resolves to there is UNVERIFIED (no musl image here).
  Step 4's configure message prints it.
- **Spike (2026-12-15, `jit-series/final/14/`):** step 4's exact `ld.lld -r` and `llvm-objcopy`
  commands on `/opt`'s `libunwind.a` give an object that exports exactly the four `ecopu_*`
  names, and `check-private-unwind.sh` (step 4) links and runs it beside the static archive with
  `cc` and `clang`.

### LLVM libunwind behaviour (the same source copy)

- **`step`** moves the registers, then looks up the **new** pc (`UnwindCursor.hpp:3455`).
  - Lookup order: `findUnwindSections` (`AddressSpace.hpp:506`), then the dynamic FDE cache
    `findFDE(kSearchAll, pc)`, a linear scan (`UnwindCursor.hpp:181-194`, `:2999`).
  - When nothing is found, `step` returns 0 with the registers already moved.
- **`unw_set_reg(IP)`** adds the current info's args_size to SP, then looks up the new IP
  **without** backing up one byte (`setInfoBasedOnIPRegister(false)`, `libunwind.cpp:172-175`).
  `step` backs up (`UnwindCursor.hpp:2921-2928`).
- **Registration:** `__register_frame` → `__unw_add_dynamic_fde` (`libunwind.cpp:356-358`).

## Design

### 1. The backend check

New function in `EcoBackend.cpp`, declared in `EcoBackend.h` next to
`runRS4GCAndMaybeFramePointers` (`:144`):

```cpp
// CGEN_073, HEAP_101: every defined function that contains a gc.statepoint carries
// "frame-pointer"="all", so a stack walk may leave its frames by their frame record. Runs after the
// last IR pass, before object emission. Read-only: emits and changes nothing.
llvm::Error checkStatepointFramePointers(const llvm::Module &m);
```

```cpp
Error checkStatepointFramePointers(const Module &m) {
    for (const Function &f : m) {
        if (f.isDeclaration())
            continue;
        if (f.getFnAttribute("frame-pointer").getValueAsString() == "all")
            continue;
        for (const BasicBlock &bb : f)
            for (const Instruction &i : bb)
                if (isa<GCStatepointInst>(i))
                    return createStringError(std::errc::invalid_argument,
                        "[gc-fp] function '%s' contains a statepoint but not "
                        "\"frame-pointer\"=\"all\" (CGEN_073, HEAP_101)",
                        f.getName().str().c_str());
    }
    return Error::success();
}
```

Where it runs: first in **every function that calls `TargetMachine::addPassesToEmitFile`**, before
the call-census instrumentation and the pass manager:

```cpp
if (auto err = checkStatepointFramePointers(m))
    return err;
```

- `emitObjectFile` (`EcoBackend.cpp:415`): serial, deferred-RS4GC, EcoSplit partition workers
  (`:5636`), the fallback split (`:771`, `:822`) and single-object emission.
- 05's in-memory emission of every lazy unit, the data unit, the pinned units and every unit under
  `--eager`: the same `emitObjectFile`, writing into `EcoBackendJob::objectBuffer` (05 step 2), so
  there is one site.
- What it prints: AOT drivers print the error and exit non-zero; in a partition worker it becomes
  `emitObjectFile failed for partition <i>: [gc-fp] …` (`:771-775`); in the lazy engine a unit's
  lowering fails, which after the guest started is M33g's `eco-run: ` line naming the function and
  status 125, and before it the host's start-up failure.
- **Why an `Error` and not `report_fatal_error`:** it is unit-testable in-process (test S1). Every
  caller already fails on an error.
- **AOT byte-identity:** the function reads the IR and returns. It is checked in step 1 with `cmp`
  over five lowering flavours.

### 2. `JitCode`: what a pc is, by address

In `StackUnwind.hpp`, namespace `Elm::StackUnwind`:

```cpp
// The address ranges of JIT-made code (HEAP_101), each with a kind. Contract: (1) add a range
// before any code in it can run; (2) remove it only when no frame of its code is on any stack and
// its code can never run again; (3) never call add or remove concurrently with a stack walk: call
// them on the thread that runs the program (the only thread that walks its stack, HEAP_007) or
// while no program runs. The lazy engine adds its three ranges in LazyEngine::start(), before any
// program runs, and removes them in ~LazyEngine(); nothing adds or removes while a guest runs.
// Not thread-safe by design: (3) orders every write before or after each walk.
namespace JitCode {
enum class Kind : uint8_t {
    None,
    Code,      // code that may have frames: the code slab (every unit, and whatever else lies in it)
    Stubs,     // code that never has a frame and never calls: stubs and lazy entries
    Resolver,  // the lazy resolver: has a frame, but never during a collection (M33e)
};
uint64_t add(uintptr_t lo, uintptr_t hi, Kind kind);   // [lo, hi), lo < hi, kind != None; id > 0
void remove(uint64_t id);                              // unknown id: fatal
bool contains(uintptr_t pc);     // pc lies in a Code range: the walk's "JIT code"
Kind kindAt(uintptr_t pc);       // the most specific range holding pc: Resolver, then Stubs, then
                                 // Code; None when no range holds it
bool any();                      // some Code range exists
}
```

- **Data structure.** In `StackUnwind.cpp`: a `static std::vector<Range>` (`{lo, hi, id, kind}`)
  plus one union bound per kind (`[codeLo, codeHi)`, `[stubsLo, stubsHi)`, `[resolverLo,
  resolverHi)`). `contains` and `kindAt` test the bounds first and scan the ranges linearly only
  inside one. With one engine each kind has one range (3 per engine), so a test is at most six
  compares; a host frame outside the slab and outside the resolver costs the bound compares only.
  (One union bound over Stubs and Resolver together would not do: the resolver is host text,
  outside the slab, so such a bound would span from the host's text to the slab.)
- **Ranges may nest.** The stub block's code part (Stubs) lies inside the slab (Code); `kindAt`
  gives the most specific kind, and `contains` stays true for it (it is JIT memory). The resolver
  (Resolver) is host assembly outside the slab (05 Design 8), so `contains` is false for it and a
  non-GC walk steps its frame with the host unwinder (the private copy), through the host
  executable's own unwind tables. Nesting is still handled, so a later engine that puts code of
  another kind inside the slab needs no change here.
- **No synchronisation primitive.** That keeps `StackUnwind.cpp` free of `CONC_RE` lines, so it
  needs no census pin (`check-tla-manifest.sh:75`, rule 5).

### 3. The walk: modes, cursor, loop

`Cursor` gains a mode, `Walk::Unwinder` (default: every frame through the public platform
unwinder, today's code) or `Walk::Fast`. Fast is only available when `ECO_FP_WALK` is 1
(Linux x86-64; macOS arm64 after step 11).

**Production choice** in `collectStackRootsFromStackMap`:

```cpp
const bool fast = ECO_FP_WALK && JitCode::any();     // only processes with JIT code (M27)
```

**Check mode** (`walkCheckEnabled()`: `ECO_HEAP_VALIDATE` builds, or `ECO_GC_WALK_CHECK` set and
not `0`, read once) runs both walks from the same start context and compares them.

- In a native process the Fast walk runs with `fpStepAllRecords = true`: every record frame is
  fp-stepped, so the AOT corpus exercises the frame-record path. The production (Unwinder) result
  is kept.
- In a JIT process the Fast result is kept.

The new header API (`StackUnwind.hpp`):

```cpp
#if !defined(_WIN32) && !defined(ECO_STUB_UNWIND) && defined(__linux__) && defined(__x86_64__)
#define ECO_FP_WALK 1          // step 11 adds: || (defined(__APPLE__) && defined(__aarch64__))
#else
#define ECO_FP_WALK 0
#endif

struct StackBounds { uintptr_t lo = 0, hi = 0; };   // [lo, hi) of the calling thread's stack
// pthread_getattr_np + pthread_attr_getstack (glibc and musl, main thread included); macOS:
// pthread_get_stackaddr_np (the top) and pthread_get_stacksize_np. False if unavailable.
bool currentThreadStackBounds(StackBounds &out);

// A frame record at fp is usable: fp at or above the frame's sp, 16-aligned (x86-64 rbp and arm64
// x29 always are in a frame), and the record [fp, fp+16) below the top of the stack. No test
// against b.lo: sp only grows outwards during a walk and starts at the live stack pointer, so
// fp >= sp already implies fp >= lo, and musl reports the main thread's lo as the extent mapped
// when it is asked, which a deeper stack later passes.
inline bool frameRecordPlausible(uintptr_t fp, uintptr_t sp, const StackBounds &b) {
    return fp >= sp && (fp & 15) == 0 && fp <= b.hi - 16;
}

enum class FpStep { Moved, Corrupt };
enum class HostStep { Moved, Outermost, NoInfo };
enum class WalkEnd { Outermost, Floor, NoInfo, Corrupt, Forbidden };

class Cursor {
public:
    enum class Walk { Unwinder, Fast };
    explicit Cursor(Context &ctx, Walk walk = Walk::Unwinder);
    ~Cursor();
    bool fastMode() const;                      // ECO_FP_WALK && walk == Fast
    FpStep stepFramePointer(const StackBounds &b);
    HostStep stepHost();
    bool step() { return stepHost() == HostStep::Moved; }   // the old interface, kept
    uintptr_t ip() const;
    uintptr_t sp() const;
    uintptr_t fp() const;
    bool getRegister(uint16_t dwarfRegNum, uintptr_t &outValue) const;  // Fast: only kDwarfSp/kDwarfFp
    struct Counters { uint64_t fpSteps = 0, reseeds = 0, publicLookups = 0, publicFailures = 0; };
    const Counters &counters() const;
#if defined(__aarch64__)
    static constexpr uint16_t kDwarfSp = 31, kDwarfFp = 29;
#else
    static constexpr uint16_t kDwarfSp = 7, kDwarfFp = 6;
#endif
private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

struct WalkOptions {
    bool fpStepAllRecords = false;   // check mode in native processes
    bool gcWalk = true;              // false only for the resolver check walk (Design 4)
    uintptr_t floor = 0;             // 0: none; else stop before the first frame whose sp > floor
    StackBounds bounds;
};

// Visits frames outwards. frame(cur) reads the frame's roots and returns whether it has a record.
template <class Frame>
WalkEnd walkFrames(Cursor &cur, const WalkOptions &o, Frame &&frame) {
    for (bool innermost = true;; innermost = false) {
        if (o.floor != 0 && cur.sp() > o.floor)
            return WalkEnd::Floor;
        if (!innermost) {
            // ip - 1: the call instruction, so a return address at the end of a code block is not
            // taken for the first byte of the next one (the stub block lies in the slab beside units).
            const JitCode::Kind k = JitCode::kindAt(cur.ip() - 1);
            if (k == JitCode::Kind::Stubs || (k == JitCode::Kind::Resolver && o.gcWalk))
                return WalkEnd::Forbidden;
        }
        const bool record = frame(cur);
        if (record && cur.fastMode() && (o.fpStepAllRecords || JitCode::contains(cur.ip()))) {
            if (cur.stepFramePointer(o.bounds) == FpStep::Corrupt)
                return WalkEnd::Corrupt;
            continue;
        }
        switch (cur.stepHost()) {
        case HostStep::Moved: continue;
        case HostStep::Outermost: return WalkEnd::Outermost;
        case HostStep::NoInfo: return WalkEnd::NoInfo;
        }
    }
}
```

- **Why `Forbidden` is right.** A stub is one indirect jump with no frame and no call (contract
  3.4), and so is a lazy entry; no return address can point into either. The resolver calls
  `eco_jit_resolve`, so its frame is on the stack while the mutator is parked, but no collection
  runs then (M33e: nothing the resolver does allocates on the Elm heap or reaches a safepoint, and a
  collection runs only on the mutator, HEAP_007). A GC walk that meets either has found a broken
  invariant (a stale slot, a resolver that collected), which is fatal, as a corrupt frame is. The
  check costs two compares per frame outside the special ranges' bounds.
- **The resolver is host code.** 05 writes `__eco_jit_resolver` as host assembly
  (`EcoJitResolver.cpp`), so its Resolver range lies outside the slab: a non-GC walk (the check
  walk of Design 4) steps its frame with the host unwinder through the host executable's own
  unwind tables, built from its `.cfi_*` directives, which describe the standard frame record it
  builds first (05's frame rule). In the Fast walk the resolver's caller is a unit body with a
  record, stepped by its frame record as usual.

**`Cursor` in Fast mode** (POSIX, `StackUnwind.cpp`). `Impl` holds:

- `unw_cursor_t host`;
- `unw_context_t *base`, the start context, still live;
- `uintptr_t ip, sp, fp`;
- `bool hostValid`;
- `Api api`: `{init, step, get, set}` function pointers, private or public;
- `Counters`.

```cpp
FpStep Cursor::stepFramePointer(const StackBounds &b) {
    Impl &s = *impl_;
    if (!frameRecordPlausible(s.fp, s.sp, b)) return FpStep::Corrupt;
    const uintptr_t *rec = reinterpret_cast<const uintptr_t *>(s.fp);
    const uintptr_t ra = rec[1];
    if (ra == 0) return FpStep::Corrupt;          // a compiled frame always has a caller
    s.sp = s.fp + 16; s.fp = rec[0]; s.ip = ra;
    s.hostValid = false; ++s.counters.fpSteps;
    return FpStep::Moved;
}

HostStep Cursor::stepHost() {
    Impl &s = *impl_;
    if (!fastMode()) { /* today's unw_step; read(); rc > 0 ? Moved : (ip == 0 ? Outermost : NoInfo) */ }
    if (!s.hostValid) {
        if (JitCode::contains(s.ip)) return s.publicStep();   // a JIT frame with no record
        s.reseed();
    }
    const uintptr_t oldSp = s.sp;
    const int rc = s.api.step(&s.host);
    if (rc < 0) return HostStep::NoInfo;
    s.read();
    if (rc > 0) return HostStep::Moved;
    if (s.ip == 0) return HostStep::Outermost;
    if (s.sp != oldSp && JitCode::contains(s.ip)) { s.hostValid = false; return HostStep::Moved; }
    return HostStep::NoInfo;
}
```

- **`reseed()`** builds a fresh cursor on the start context, then sets the registers:

  ```
  api.init(&host, base);
  api.set(&host, UNW_REG_IP, ip - 1);
  api.set(&host, UNW_REG_SP, sp);
  api.set(&host, UNW_X86_64_RBP, fp);
  hostValid = true;
  ++reseeds;
  ```

  - **Why `ip - 1`:** `set_reg(IP)` looks the pc up without backing up. The call instruction's row
    is at ra−1, so the lookup also lands in the right function when the call is the last
    instruction of its function. The step does not otherwise use IP: the caller's IP is read from
    the stack. The cursor's own `ip` field keeps the true return address for the record lookup.
  - **Why IP before SP:** `set_reg(IP)` adds the old frame's args_size to SP, and the later SP set
    overwrites it.
- **`publicStep()`:**

  ```
  unw_init_local(&pub, base);
  set IP = ip - 1, SP, RBP;
  ++publicLookups;
  rc = unw_step(&pub);
  ```

  - `rc <= 0`: `++publicFailures`, return `NoInfo`.
  - Otherwise: read IP, SP and RBP from `pub`; `hostValid = false`; return `Moved`.
  - Every attempt is counted, failed ones included (M27).
- **Choosing the API (`api`):** Fast mode uses the private copy if it is linked, else the public
  libunwind; Unwinder mode always uses the public one. The private copy is detected through weak
  declarations, Linux x86-64 only:

  ```cpp
  extern "C" {
  __attribute__((weak)) int ecopu_init_local(unw_cursor_t *, unw_context_t *);
  __attribute__((weak)) int ecopu_step(unw_cursor_t *);
  __attribute__((weak)) int ecopu_get_reg(unw_cursor_t *, unw_regnum_t, unw_word_t *);
  __attribute__((weak)) int ecopu_set_reg(unw_cursor_t *, unw_regnum_t, unw_word_t);
  }
  static bool havePrivateUnwinder() { return ecopu_step != nullptr; }
  ```

  - **One compile of `StackUnwind.cpp` serves every target**, with no per-target macro.
  - **Native and Stage D archives link no private object.** The weak references resolve to 0,
    which is fine in PIE, static and shared links.
  - **JIT hosts link the object directly**, as a source of the final executable (step 4), so the
    weak references bind to it. They never depend on archive extraction, which a weak reference
    does not trigger.
- **The arrival rule.** "Arrived in JIT code" is decided by address (`JitCode::contains`), not by
  "rc 0 and sp moved". A host step that ends at a pc with no info outside JIT code is `NoInfo`: the
  walk ends there, as today.

**The FDE count does not reach the Fast walk.** The private copy has its own, empty dynamic-FDE
cache: the engine's `__register_frame` calls bind to the public copy (step 4 renames only four entry
points), so however many units are published, a Fast walk's host steps scan nothing, and its record
frames are fp-stepped without any lookup. Only three paths still pay the public scan, each linear in
the FDEs registered so far (Current state): a record-less JIT frame (`publicStep`, 0 expected), the
Unwinder walk of check mode, and C++ exceptions through compiled frames. A1's "200,000 vs 0 FDEs"
row bounds the Fast walk's dependence on the count; A2 runs both a lazy run (FDEs registered as
units are lowered) and an `--eager` run (all FDEs before `main`).

**The early-end rule.**

- **The floor.** 02's `runOnThisThread` (inside `runProgram`) calls `h.callMain` through a new
  `noinline` helper `callMainWithWalkFloor` (step 6), which stores `&marker` (a local of the
  helper) as the heap's walk floor and clears it when `callMain` returns or throws (a guard
  object's destructor).
  - The frames above the floor are `runOnThisThread`, `runProgram` or the program thread's entry,
    and their callers: host C++ with no stack-map records (02 D5).
  - The Fast walk and the check-mode walks stop at the first frame with `sp > floor`
    (`WalkEnd::Floor`).
- **What is fatal** (in `collectStackRootsFromStackMap`):
  - `Corrupt` from a Fast walk, always:
    `[gc] FATAL: stack walk: corrupt frame record at fp=%p (sp=%p, ip=%p, stack [%p,%p)) (HEAP_101)`;
  - `NoInfo` while a floor is set, from a Fast walk (always) or from either walk in check mode:
    `[gc] FATAL: stack walk ended early at ip=%p sp=%p, below the walk floor %p (%s walk) (HEAP_101)`;
  - `Forbidden` from any GC walk (it can occur only in a process with JIT code):
    `[gc] FATAL: stack walk met a return address in %s code at ip=%p (HEAP_101, HEAP_102)`, with
    `%s` = `stub` or `resolver`.

  Without a floor (a GC outside `runProgram`: unit tests, and the exit major after `callMain`),
  `NoInfo` is accepted as today. It catches exactly the Windows/macOS failure class (a walk that
  stops at a frame it cannot step), during program runs. It also makes fatal a case that is
  silent today: a GC beneath a host frame that has no unwind information (musl's `configure` turns
  unwind tables off by default; UNVERIFIED for Alpine's package), below compiled frames; today the
  walk stops there and their roots are missed.
- **The production Unwinder walk** (native processes) keeps today's behaviour: no floor stop, no
  new fatal (`JitCode` is empty there, so `Forbidden` cannot occur).
- **The stack bounds.** They come from `currentThreadStackBounds` on the first walk of each
  `ThreadLocalHeap` that needs them (the walk always runs on the heap's own thread, 04, 'Current
  state', "Users").
  - They are cached in `stack_bounds_`. Only `hi` is used (see `frameRecordPlausible`); `hi` of a
    thread never changes. On glibc the main thread's query reads `/proc/self/maps` once (it
    allocates with `malloc`, which a GC pause may do).
  - If the bounds cannot be obtained and a Fast walk is needed:
    `[gc] FATAL: cannot read this thread's stack bounds (HEAP_101)`. glibc and musl both
    implement `pthread_getattr_np` for every thread, the main thread included.

**Root reading in Fast mode.** A record frame whose location base register is not `kDwarfSp` or
`kDwarfFp` is fatal:

```
[gc] FATAL: stack-map location base register %u at ip %p is neither sp nor fp (HEAP_101)
```

Unwinder mode keeps today's silent skip.

### 4. Differential mode, and the resolver check walk

- **When.** `walkCheckEnabled()` true. The cost when off is one static `bool` per walk and per
  resolver entry.
- **Both walks** run from the same start context with the same `StackMapLookup`, the same slot
  filter (Indirect, not a constant, not null, `isInHeap` after `resolve`) and the same floor.
- **Trace** (new header-only `runtime/src/allocator/StackWalkCheck.hpp`):
  `struct Trace { std::vector<Frame> recordFrames; std::vector<void *> slots; WalkEnd end; };`
  with `Frame {ip, sp, fp}`.
- **`firstDifference(fast, unwinder)`** compares:
  - the ordered record frames (ip, sp, fp);
  - the ordered slots;
  - `end`, where Floor and Outermost count as equal "clean" ends, NoInfo matches only NoInfo
    at the same last ip, and Forbidden matches nothing (it is fatal before any comparison).

  On a difference: print
  `[gc] FATAL: stack walk check (HEAP_101): <difference>; fast: <up to 8 frames>; unwinder: <up to 8 frames>`
  and `std::abort()`.
- **`classifyWalkEnd(WalkEnd end, bool floorSet, bool fastWalk, bool checking)`**, also in
  `StackWalkCheck.hpp`, pure, returns `enum class EndVerdict { Accept, FatalCorrupt, FatalEarly,
  FatalForbidden }`: `Forbidden` → `FatalForbidden` (any walk); `Corrupt` from a Fast walk →
  `FatalCorrupt`; `NoInfo` with `floorSet` and (`fastWalk` or `checking`) → `FatalEarly`;
  otherwise `Accept`. `collectStackRootsFromStackMap` calls it for every walk and prints the §3
  messages; step 3 writes the same rules inline and step 7 replaces them with the call.
- **The resolver check walk.** `void ThreadLocalHeap::checkStackWalkHere(const char *where)`:
  returns at once unless `walkCheckEnabled()`; otherwise, on the calling (mutator) thread, takes
  the same start as the GC walk (the transition frame if set, else its own captured context), takes
  `globalStackMap().lookup()`, and runs both walks with `gcWalk = false` and the current floor,
  **reading no slot**: the trace holds record frames and the end only. It aborts with
  `[gc] FATAL: stack walk check at <where> (HEAP_101): …` on a difference or on an end
  `classifyWalkEnd(..., checking = true)` does not accept, and counts one `resolver_checks`.
  - 05's `eco_jit_resolve` (`runtime/src/jit/EcoJitResolver.cpp`) calls it with
    `"eco_jit_resolve"` (step 7) through `Elm::checkStackWalkHereIfMutator`, after its two guards
    (no engine: `fatalNoEngine`; a compile thread: `failFromInitialiser`) and only when the calling
    thread has a heap (`Allocator::getCurrentThreadHeap()` is not null: 05's `JitStubTest` calls
    through a stub with a test `ResolveTarget`, from a thread that may never have run
    `initThread`). The stack then is:
    `checkStackWalkHere`, `eco_jit_resolve`, the resolver's frame, the caller's frame, and the rest
    of the program's frames to the floor. The caller is a unit body (its call to the stub is a
    statepoint, so it has a record, unless the callee is a GC leaf: then neither walk finds a
    record there and both step it with the public unwinder, a counted step, check mode only) or
    host code (`callMain`, `initGlobals`, a kernel calling a closure). So every first call of a
    function steps the resolver's frame with the private copy and with the public unwinder, and
    compares them: the resolver's unwind data is checked on every first call, as 15's crash
    reporter needs it to be. Under 06 a unit lowered ahead is still linked on its first call
    through the resolver, so this holds with speculation on.
  - **M33e holds.** The walk allocates only with `malloc` (its trace vectors), never on the Elm heap,
    and reaches no safepoint; it pins the stack map (04) without waiting for anything. Its stack use
    is a few KB on the mutator stack (two cursors and the trace), far from M33d's concern (LLVM
    code generation), and only in check mode.
  - **Cost.** Two walks per first call, the Unwinder walk paying the public FDE scan per JIT frame
    (Current state). Check mode is a diagnostic; at compiler size it is slow by design.
- **What check mode cannot see:** the start context, the lookup, the slot filter and host frames up
  to the first compiled frame are shared by both walks.

### 5. Statistics (bound A2)

- **New struct in `GCStats.hpp`:**

  ```cpp
  struct StackWalkStats {
      uint64_t walks = 0, fast_walks = 0, checked_walks = 0, resolver_checks = 0;
      uint64_t ns = 0, ns_max = 0;                 // the production walk only
      uint64_t frames = 0, record_frames = 0, fp_steps = 0, reseeds = 0;
      uint64_t public_lookups = 0, public_failures = 0;
      void combine(const StackWalkStats &o);       // sums; max for ns_max
  };
  ```

  The struct goes before `struct MinorGCRecord` (`GCStats.hpp:177`); `GCStats` gains the public
  member `StackWalkStats stack_walk;` beside its other totals and
  `void printStackWalkBlock() const;` beside `printThreadedGcBlocks` (`GCStats.hpp:1252`).
  `GCStats::combine` (`GCStats.cpp:777`) adds `stack_walk.combine(other.stack_walk);`, so the
  per-thread values reach the printed total through the existing merges
  (`Allocator.cpp:383-385`, `:1113-1115`).
- **Recorded** in `collectStackRootsFromStackMap` and `checkStackWalkHere` under
  `#if ENABLE_GC_STATS`, outside every TLA-REGION. The production walk is timed with
  `std::chrono::steady_clock`, two reads per walk.
- **Printed** by `printStackWalkBlock()`, which `GCStats::print()` calls unconditionally right
  before the comment `// ========== Sub-record blocks; each prints only when it has data` and
  its `#if ENABLE_GC_PHASE_TIMERS` (`GCStats.cpp:1313-1316`). It prints nothing when
  `stack_walk.walks == 0` and `resolver_checks == 0`. Means are `ns / walks / 1000.0` and
  `frames / walks`, printed with `%.3f`:

  ```
  Stack walk (HEAP_101):
    walks:                 <walks> (frame-record <fast_walks>, checked <checked_walks>)
    time per walk:         mean <x> us, max <y> us
    frames per walk:       mean <f>; record frames <r>; frame-record steps <s>
    host unwinder re-seeds:  <z>
    public unwinder lookups: <a> (failed <b>)
    resolver walk checks:    <c>
  ```

  The last line is printed only when `resolver_checks > 0`. `print` writes to `std::cout`, after
  the guest's output. Read the block from the end of stdout.

### 6. Platforms

| platform | production walk | check mode | private copy |
|---|---|---|---|
| Linux x86-64 glibc (`build`, `dev`, static glibc) | Fast when `JitCode::any()`, else today's | both walks; the resolver check walk | linked into `ecoc`, `EcoRunner` consumers, `eco-run` |
| Linux x86-64 static musl (release) | same | same | same, from the musl build's `libunwind.a` |
| Stage D glibc archives (`ECO_GLIBC_OUTPUT_RUNTIME`) | today's (no JIT in `.so`/`.node`) | both walks (Fast through the public libunwind) | not built |
| macOS arm64 | today's until step 11 passes; `eco-run` is eager there until 05's Mac step (M33c), so no resolver frame exists before it | today's walk only (`ECO_FP_WALK` 0) | never (the system unwinder is used) |
| Windows | unchanged (M31 U2); `eco-run` is eager (M33c) | unchanged | never |
| Linux arm64 | today's | today's | never: LLVM's AArch64 Linux frame record is not at CFA−16 |

### 7. Not covered (stated defects and limits)

- **Windows JIT walk (confirmed in the eager round).** `EcoSectionMemoryManager::registerEHFrames`
  is a no-op on Windows (`EcoJIT.cpp:45-54`), and nothing in the tree calls `RtlAddFunctionTable`.
  - `Cursor::step` returns false at the first pc without a function entry
    (`StackUnwind.cpp:59-68`).
  - So a GC under the Windows JIT reads roots of the innermost JIT frame and of no deeper one. Any
    minor GC under a nested JIT call chain then leaves stale pointers.
  - The comment in `cmake/LLVMLibunwind.cmake:34-39`, `:43` ("RtlAddFunctionTable") is false;
    15 fixes it.
  - `eco run` is enabled on Windows (M31 U2), so a program run with `eco run` on Windows can
    corrupt its heap under collection until this is fixed; the fix is not in the series unless the
    user adds it. This plan changes nothing on Windows. The JIT E2E suite passing on Windows is not
    evidence of correctness.
- **macOS arm64:** the frame-record walk is off until step 11.
- **Code that is never executed** may carry stack-map records with arbitrary CFI (the eager round's
  `-O0` unreachable-block case: `census2/nc/o.s:792-794`). No walker meets it.

### Alternatives considered

| option | why it loses |
|---|---|
| (a) fp-step plus the **public** libunwind for host frames | Every host→compiled arrival scans: 7.0 µs per compiled frame at one crossing per 10 frames, 38 µs at one per 2 (70k FDEs). In a lazy run the cost also rises over the run as units are lowered |
| (b) register a sorted table / eh_frame_hdr | No such entry point in LLVM libunwind on Linux |
| (c) patch libunwind | Rebuild of `/opt/llvm-mlir` and the images, plus a patch to carry |
| (d) make JIT code visible to `dl_iterate_phdr` | No `dlopen` in static musl; interposing libc is fragile |
| (e) eco-owned CFI interpreter | Not needed for compiled frames; a reimplementation for host frames |
| (f) stop registering JIT FDEs | Breaks exceptions through compiled frames, check mode, and 15's crash report |
| (g) one walker for native and JIT in production | Saves about 0.07 ms of a 0.10 ms native walk (0.2 % of GC time) and exposes every shipped executable to the new path. Check mode tests it on the native corpus instead |
| (h) "JIT code" from 04's section spans | Spans are record return-address spans (04, 'Terms') and miss record-less JIT code (stubs, lazy entries); native code adds sections too |
| (i) a per-target `ECO_PRIVATE_UNWIND` compile of `StackUnwind.cpp` | `EcoRuntimeStatic` is shared by `eco-run` and native outputs; one compile with weak references serves both |
| (j) link the private object together with a **static** public `libunwind.a` everywhere | It works (eager-round reviewer: 0.20 µs vs 7.1 µs) but changes how the dev tree links the public unwinder. Kept as a build check (step 4), not as the design |
| (k) "early end" by distance to the stack top | The main thread's top holds argv/env/auxv (unbounded). The floor is exact |
| (l) register each published unit's text with `JitCode` | Thousands of ranges, written from compile threads (contract 3.5), which `JitCode`'s contract (3) forbids without locks; the slab registered once covers every unit (M19) |
| (m) leave stubs and the resolver unregistered | A stub or resolver pc in a GC walk would be taken for JIT code without a record (public step) or for host code, hiding a broken M33e or a stale slot; registering them makes it fatal, and gives 15 its labels |

## Implementation steps

Rules for every step:

- **Builds:** `cmake --build build --target <t>`.
- **Tests:** a test binary runs once, with output to `/tmp/s14-<step>.txt`, read with
  `grep`/`tail`. Never two test binaries of this tree at once.
- **The lazy and eager legs.** `EcoRunner` runs the JIT E2E suite lazily by default;
  `EcoRunner::Options::eager` runs it eagerly. The command-line switch is 05's
  `ECO_RUNNER_FLAGS=--eager` (05 Design 16, read by `applyLoadFlags` in `EcoRunner`'s constructor
  and in `ecoc -emit=jit`); `ECO_JIT_EAGER=1` sets the same `LoadOptions::eager` (05 Design 12; 10
  uses it, M35n). "Both legs" below means one run of each, one after the other:
  `build/test/test ...` and `ECO_RUNNER_FLAGS=--eager build/test/test ...`. With 06 landed, the
  lazy leg runs 06's default speculation policy; nothing in this plan depends on it.
- **Canary:** `test/scripts/check-tla-manifest.sh .` after every runtime step, with expected
  exit 0. If it fails: "TLA canary procedure" below.
- **The tree is green after each step:**
  - `build/test/test` totals equal the Step 0 baseline on both legs;
  - `build/test/stress-test` totals equal the baseline.

### Step 0: baselines

1. `cmake --build build --target test stress-test eco-boot-native ecoc eco-run`.
2. `build/test/test 2>&1 | tee /tmp/s14-base-test.txt`, then `ECO_RUNNER_FLAGS=--eager
   build/test/test 2>&1 | tee /tmp/s14-base-test-eager.txt`. Record both final totals lines in
   Runs.
3. `build/test/stress-test 2>&1 | tee /tmp/s14-base-stress.txt`. Record the totals.
4. Copy the backend's current binary: `mkdir -p /tmp/s14 && cp
   build/runtime/src/codegen/eco-boot-native /tmp/s14/eco-boot-native.before`.
5. **The inputs of step 1's byte-identity check** (`IN` below): every file of
   `build/compiler/build-kernel/bin/eco-compiler-boot.mlir` (exists only after a bootstrap; it
   did not on 2026-12-15), `build/test/eco-divergence/eco-stuff/mlir/WideCtor1100Test.mlir` and
   `build/test/eco-system/eco-stuff/mlir/HashTypedTest.mlir` (the two largest E2E artifacts,
   1.9 MB and 0.6 MB) that exists. Determinism control, for each `IN`:

   ```
   for i in 1 2; do /tmp/s14/eco-boot-native.before $IN -emit=obj -o /tmp/s14/ctl$i.o; done
   cmp /tmp/s14/ctl1.o /tmp/s14/ctl2.o
   ```

   Expected: `cmp` prints nothing (exit 0). If it differs, step 1's byte-identity check compares
   `llvm-objdump -d --no-show-raw-insn` text plus `llvm-readelf -S` section sizes instead of
   `cmp`; record which.

Check: the totals are recorded in Runs.

### Step 1: the backend check

Files: `runtime/src/codegen/EcoBackend.{h,cpp}` (where `emitObjectFile` also serves 05's
in-memory unit emission), `test/codegen/StatepointFramePointerTest.cpp` (new),
`test/CMakeLists.txt`, `test/main.cpp`.

1. Add `checkStatepointFramePointers` (Design §1) to `EcoBackend.{h,cpp}`.
2. Find every emission site:

   ```
   grep -rn 'addPassesToEmitFile' runtime/ test/ --include='*.cpp' --include='*.h'
   ```

   For each function listed (expected: only `emitObjectFile`, `EcoBackend.cpp:426` today, which
   after 05 step 2 also writes 05's in-memory unit objects), add the two-line call of Design §1 as
   its first statement on the module (before the call census, before any pass manager). Record
   the list in Runs; any other function listed is an emitter 05 or 06 added and gets the same
   call.
3. Add `test/codegen/StatepointFramePointerTest.cpp` with
   `void registerStatepointFramePointerTests(Testing::TestSuite&)`. It parses IR with
   `llvm::parseAssemblyString`:
   - **S1:** this module (it passes `opt -passes=verify` of `/opt/llvm-mlir`, checked
     2026-12-15) → `checkStatepointFramePointers` returns an error whose text contains
     `[gc-fp] function 'f'`:

     ```llvm
     declare void @g()
     declare token @llvm.experimental.gc.statepoint.p0(i64 immarg, i32 immarg, ptr, i32 immarg, i32 immarg, ...)

     define void @f() gc "statepoint-example" {
     entry:
       %t = call token (i64, i32, ptr, i32, i32, ...) @llvm.experimental.gc.statepoint.p0(i64 0, i32 0, ptr elementtype(void ()) @g, i32 0, i32 0, i32 0, i32 0)
       ret void
     }
     ```

     Parse with `llvm::SMDiagnostic err; llvm::LLVMContext ctx; auto m =
     llvm::parseAssemblyString(ir, err, ctx);` (`llvm/AsmParser/Parser.h:66`); assert `m`.
   - **S2:** the same with the header `define void @f() "frame-pointer"="all" gc
     "statepoint-example" {` (attributes before `gc`; verified like S1) → success.
   - **S3:** a function without statepoints and without the attribute → success.
   - **S4:** a declaration-only module → success.

   Register the file in `test/CMakeLists.txt` beside `codegen/RuntimeSymbolMapTest.cpp`. In
   `test/main.cpp`, register a suite `"StatepointFramePointer"` next to `"StackMap"` (`:1342-1344`).

Checks:

- `cmake --build build --target test ecoc eco-boot-native eco-run`.
- The grep of item 2, re-run: every listed function's body begins with the check (read each).
- `build/test/test --filter StatepointFramePointer 2>&1 | tee /tmp/s14-s1-unit.txt`: 4 passed.
- **AOT byte-identity.** For each flavour F in `""` (default: cgu, EcoSplit partitions),
  `-parallel-opt=none` (serial whole-module), `-parallel-opt=none -split-codegen=4` (fallback
  `SplitModule`), `-split-codegen=1` (unsplit) and `-parallel-opt=none -rs4gc-after-opt` (deferred
  RS4GC), for each input `IN` of step 0:

  ```
  /tmp/s14/eco-boot-native.before IN -emit=obj F -o /tmp/s14/b.o
  build/runtime/src/codegen/eco-boot-native IN -emit=obj F -o /tmp/s14/a.o
  cmp /tmp/s14/b.o /tmp/s14/a.o
  ```

  Expected: identical for every flavour and input, or by the method chosen in Step 0. Run them
  one at a time (memory: `eco-compiler-boot.mlir` is a compiler-sized lowering). A difference is
  a bug of this step (the check must not change the module): fix it before going on. A `[gc-fp]`
  error here is a real violation in AOT code: stop, report to the master with the function name
  (the fix is a design change: stamp after the last IR pass), do not weaken the check.
- **The check over the real JIT pipelines** (this replaces the eager round's wrapper census): both
  legs of `build/test/test` into `/tmp/s14-s1-test.txt` and `/tmp/s14-s1-test-eager.txt`, then
  `build/test/stress-test 2>&1 | tee /tmp/s14-s1-stress.txt`: baseline totals plus the 4 new
  cases, and `grep -c '\[gc-fp\]'` prints 0 in all three. A `[gc-fp]` line is a real violation in a
  lowered unit: stop and report as above.

### Step 2: the cursor API and `JitCode`, legacy behaviour (no change of behaviour)

Files: `runtime/src/allocator/StackUnwind.{hpp,cpp}`, `test/gc-heap-tsan/stub_unwind.cpp`,
`runtime/src/allocator/ThreadLocalHeap.cpp`.

1. **Add the header API of Design §2 and §3** with `ECO_FP_WALK` as given: `JitCode` (with `Kind`
   and `kindAt`), `StackBounds`, `currentThreadStackBounds`, `frameRecordPlausible`, `FpStep`,
   `HostStep`, `WalkEnd` (with `Forbidden`), `WalkOptions` (with `gcWalk`) and `walkFrames`.
2. **`Cursor` in this step:**
   - the constructor takes `Walk`, but `Fast` behaves like `Unwinder` (`fastMode()` returns
     false);
   - `stepHost()` is today's step plus the classification `rc > 0` → Moved, `ip == 0` →
     Outermost, else NoInfo;
   - `sp()`/`fp()` read `UNW_REG_SP`/`UNW_X86_64_RBP` (arm64: `UNW_AARCH64_FP`);
   - `stepFramePointer` returns `Corrupt`.
3. **Implement `JitCode` and `currentThreadStackBounds`** in full (POSIX: `pthread_getattr_np` +
   `pthread_attr_getstack` + `pthread_attr_destroy`, `hi = addr + size`; Apple:
   `hi = (uintptr_t)pthread_get_stackaddr_np(pthread_self())`,
   `lo = hi - pthread_get_stacksize_np(pthread_self())`; Windows:
   `GetCurrentThreadStackLimits(&lo, &hi)`). `JitCode::add` with `lo >= hi` or `Kind::None`, and
   `remove` of an unknown id, print `[gc] FATAL: JitCode ...` and abort.
4. **Windows `Cursor`:**
   - `stepHost` maps today's `step` (true → Moved; false with `Rip == 0` → Outermost; else
     NoInfo);
   - `sp()`/`fp()` are `Rsp`/`Rbp`;
   - `fastMode()` false, `stepFramePointer` Corrupt, `counters()` a static zero.
5. **The stub** (`stub_unwind.cpp`): the constructor takes `(Context&, Walk)`; `stepHost` returns
   Outermost, `sp`/`fp` return 0, `stepFramePointer` returns Corrupt; `JitCode` and
   `currentThreadStackBounds` are stubbed (`any()` false, `contains` false, `kindAt` None, bounds
   false).
6. **`ThreadLocalHeap.cpp:1500-1537`:** replace the `do … while` with

   ```cpp
   walkFrames(cur, WalkOptions{}, [&](Cursor &c) -> bool { /* today's loop body; true for a record */ });
   ```

   **Keep the line at `:1498` byte-identical.** It contains `test_walk_ignores_boundary_`; no
   footprint grep covers `ThreadLocalHeap.cpp` with that pattern (H12 is `OldGenSpace.hpp` only),
   but an unchanged line keeps every pin quiet.

Checks:

- `cmake --build build --target test stress-test`.
- The stub's standalone project still compiles (g++; build only, the TSan run is not needed):
  `cmake -S test/gc-heap-tsan -B /tmp/s14/heap-tsan -DCMAKE_CXX_COMPILER=g++ -G Ninja && cmake
  --build /tmp/s14/heap-tsan --target gc-heap-tsan 2>&1 | tee /tmp/s14-s2-tsan-build.txt`:
  exit 0 (its recipe: `test/gc-heap-tsan/CMakeLists.txt:7-8`).
- `build/test/test 2>&1 | tee /tmp/s14-s2-test.txt`, then `build/test/stress-test 2>&1 | tee
  /tmp/s14-s2-stress.txt`: totals equal step 1's.
- `test/scripts/check-tla-manifest.sh .`: exit 0.

### Step 3: the frame-record walk (Fast mode), not yet used in production

Files: `StackUnwind.cpp`, `ThreadLocalHeap.{hpp,cpp}`, `test/allocator/StackUnwindFp*.{c,cpp,hpp}`
(new), `test/CMakeLists.txt`.

1. **Implement Fast mode** exactly as in Design §3: `Impl`, `read`, `reseed` (IP = ip − 1, IP
   before SP), `publicStep`, `stepHost`, `stepFramePointer`, `getRegister` (Fast: sp/fp only),
   the weak `ecopu_*` declarations, and the API choice; `walkFrames`' `Forbidden` rule.
2. **`ThreadLocalHeap.hpp`:** add the members `StackUnwind::StackBounds stack_bounds_;`,
   `bool stack_bounds_known_ = false;` and `uintptr_t stack_walk_floor_ = 0;`, plus
   `void setStackWalkFloor(uintptr_t f) { stack_walk_floor_ = f; }` (mutator only, like
   `setHostBoundary`, `:492`).
3. **`collectStackRootsFromStackMap`:**
   - compute `fast` as in Design §3, which stays false in this step because nothing adds
     `JitCode` yet;
   - bounds on first need;
   - `WalkOptions{false, true, stack_walk_floor_, stack_bounds_}` for Fast, `{}` for production
     Unwinder;
   - the fatal messages for `Corrupt`, early `NoInfo`, `Forbidden` and non-sp/fp bases (Design §3).
4. **Tests** (see Tests: cases F1 and F3-F10; F2 comes with step 4), Linux x86-64 only. Without
   the private copy (step 4) the Fast walk uses the public libunwind; F1's counts do not depend
   on which copy runs.

Checks:

- `build/test/test --filter StackUnwind 2>&1 | tee /tmp/s14-s3-unit.txt`: all pass (F1, F3-F10
  plus the existing cases of `StackUnwindTest.cpp`).
- `build/test/test 2>&1 | tee /tmp/s14-s3-test.txt`: totals equal the baseline plus the new cases.
  Production is unchanged because `JitCode` is empty everywhere.
- `test/scripts/check-tla-manifest.sh .`: exit 0.

### Step 4: the private unwinder copy (CMake), per build flavour

Create `cmake/EcoPrivateUnwind.cmake`. Include it from the top-level `CMakeLists.txt` inside the
same `if(NOT ECO_FRONTEND_ONLY)` block, right after `include(LLVMLibunwind)` (`:47-49`), which
becomes:

```cmake
if(NOT ECO_FRONTEND_ONLY)
    include(LLVMLibunwind)
    include(EcoPrivateUnwind)   # HEAP_101: the JIT hosts' private unwinder copy
endif()
```

A front-end-only configure builds no JIT host, so `eco::private_unwind` does not exist there and
no consumer refers to it. The file (`return()` leaves only the included file):

```cmake
# A private, symbol-localised copy of LLVM libunwind for the GC stack walk of JIT hosts (HEAP_101).
# Its dynamic-FDE cache never sees the JIT's FDEs, so host-frame steps never run the linear scan.
# Linux x86-64 only. Provides the INTERFACE target eco::private_unwind (empty elsewhere): link it into
# every executable that hosts the JIT. StackUnwind.cpp finds the copy through weak references.
add_library(eco_private_unwind INTERFACE)
add_library(eco::private_unwind ALIAS eco_private_unwind)
if(ECO_GLIBC_OUTPUT_RUNTIME)
    return()   # Stage D builds only archives for native outputs: no JIT host, no private copy
endif()
if(NOT (CMAKE_SYSTEM_NAME STREQUAL "Linux" AND CMAKE_SYSTEM_PROCESSOR MATCHES "^(x86_64|AMD64)$"))
    return()   # macOS: the system unwinder (step 11); Windows: unchanged (M31 U2)
endif()
# The archive: the very file eco::llvm_libunwind links when it is a .a (ECO_STATIC: static glibc,
# static musl), else the libunwind.a beside the .so it links (dev). Same build as the public copy,
# so unw_context_t and unw_cursor_t agree.
if(LLVM_LIBUNWIND_LIBRARY MATCHES "\\.a$")
    set(ECO_PRIVATE_UNWIND_ARCHIVE "${LLVM_LIBUNWIND_LIBRARY}")
else()
    set(ECO_PRIVATE_UNWIND_ARCHIVE "${LLVM_LIBUNWIND_LIBRARY_DIR}/libunwind.a")
endif()
get_filename_component(_eco_unw_prefix "${LLVM_LIBUNWIND_LIBRARY_DIR}" DIRECTORY)   # .../lib or .../lib/<triple>
find_program(ECO_PRIVATE_UNWIND_LLD NAMES ld.lld
    HINTS "${LLVM_INSTALL_PREFIX}/bin" "${_eco_unw_prefix}/../bin" "${_eco_unw_prefix}/bin")
find_program(ECO_PRIVATE_UNWIND_OBJCOPY NAMES llvm-objcopy
    HINTS "${LLVM_INSTALL_PREFIX}/bin" "${_eco_unw_prefix}/../bin" "${_eco_unw_prefix}/bin")
if(NOT EXISTS "${ECO_PRIVATE_UNWIND_ARCHIVE}" OR NOT ECO_PRIVATE_UNWIND_LLD OR NOT ECO_PRIVATE_UNWIND_OBJCOPY)
    message(FATAL_ERROR
        "HEAP_101: the JIT hosts need a private copy of LLVM libunwind, built from "
        "'${ECO_PRIVATE_UNWIND_ARCHIVE}' with ld.lld and llvm-objcopy "
        "(found: '${ECO_PRIVATE_UNWIND_LLD}', '${ECO_PRIVATE_UNWIND_OBJCOPY}'). Install the LLVM "
        "toolchain that provides libunwind.so (it builds libunwind.a with LLVM_ENABLE_RUNTIMES=libunwind; "
        "Debian: libunwind-<v>-dev, lld-<v>, llvm-<v>; Alpine: llvm-libunwind-static, lld, llvm), or "
        "set LLVM_INSTALL_PREFIX.")
endif()
message(STATUS "EcoPrivateUnwind: ${ECO_PRIVATE_UNWIND_ARCHIVE} (public: ${LLVM_LIBUNWIND_LIBRARY})")
set(ECO_PRIVATE_UNWIND_OBJECT "${CMAKE_BINARY_DIR}/runtime/eco_private_unwind.o")
set(_eco_unw_flags "")
foreach(f init_local step get_reg set_reg)
    # --keep-global-symbol takes the ORIGINAL name: llvm-objcopy applies it before the rename.
    list(APPEND _eco_unw_flags --redefine-sym "__unw_${f}=ecopu_${f}" --keep-global-symbol "__unw_${f}")
endforeach()
add_custom_command(
    OUTPUT "${ECO_PRIVATE_UNWIND_OBJECT}"
    COMMAND ${CMAKE_COMMAND} -E make_directory "${CMAKE_BINARY_DIR}/runtime"
    COMMAND "${ECO_PRIVATE_UNWIND_LLD}" -r --whole-archive "${ECO_PRIVATE_UNWIND_ARCHIVE}"
            -o "${CMAKE_BINARY_DIR}/runtime/eco_unw_all.o"
    COMMAND "${ECO_PRIVATE_UNWIND_OBJCOPY}" ${_eco_unw_flags}
            "${CMAKE_BINARY_DIR}/runtime/eco_unw_all.o" "${ECO_PRIVATE_UNWIND_OBJECT}"
    DEPENDS "${ECO_PRIVATE_UNWIND_ARCHIVE}"
    COMMENT "Building the private libunwind copy for the GC stack walk (HEAP_101)"
    VERBATIM)
add_custom_target(EcoPrivateUnwindObject DEPENDS "${ECO_PRIVATE_UNWIND_OBJECT}")
set_source_files_properties("${ECO_PRIVATE_UNWIND_OBJECT}" PROPERTIES EXTERNAL_OBJECT TRUE GENERATED TRUE)
target_sources(eco_private_unwind INTERFACE "${ECO_PRIVATE_UNWIND_OBJECT}")
add_dependencies(eco_private_unwind EcoPrivateUnwindObject)
```

(`add_dependencies` on an INTERFACE library needs CMake 3.19 and a `GENERATED` source seen from
other directories needs policy CMP0118 (3.20); the tree requires 3.20, `CMakeLists.txt:1`.)

The same file ends with the `check-private-unwind` target below, so it exists wherever the object
does.

**Why a configure error rather than a fallback to today's walk:**

- A silently missing copy makes every JIT GC walk up to ~40× slower at compiler size, which only
  a benchmark would show.
- Every configuration that builds a JIT host already has the archive: dev from `/opt` (verified),
  and the static builds link `LLVM_LIBUNWIND_LIBRARY` itself, a `.a`.
- Stage D, macOS and Windows return before the check.

**Consumers.** Every executable that hosts the lazy engine links `eco::private_unwind` once. Find
them first:

```
grep -rn 'EcoJIT.cpp\|EcoProgramLoader\|target_link_libraries(EcoRunner\|target_link_libraries(ecoc\|target_link_libraries(eco-run' \
    runtime/src/codegen/CMakeLists.txt runtime/src/jit/*.cmake
```

and record the list in Runs. After 05 and 07 the engine is in `EcoProgramLoader`, linked by `ecoc`,
by `EcoRunner` (`PUBLIC`) and by 07's `EcoRunDriver` (`PUBLIC`); the three executables that run it
are linked as follows (the line numbers are today's):

- `runtime/src/codegen/CMakeLists.txt`, after `target_link_libraries(ecoc PRIVATE
  eco::llvm_libunwind)` (`:502`): `target_link_libraries(ecoc PRIVATE eco::private_unwind)`.
- After `target_link_libraries(EcoRunner PUBLIC eco::llvm_libunwind)` (`:603`):
  `target_link_libraries(EcoRunner INTERFACE eco::private_unwind)`.
  - **Why INTERFACE:** `EcoRunner` itself must not contain the object. `test` whole-archives
    `EcoRunner` (`test/CMakeLists.txt:313-322`), so an archive member plus the consumer's direct
    object would define the symbols twice. INTERFACE puts the object into every executable that
    links `EcoRunner` (`test`, `stress-test`, …), once.
- `runtime/src/jit/EcoRun.cmake` (07's file): after the last `target_link_libraries(eco-run ...)`
  line add

  ```cmake
  # HEAP_101: the GC stack walk's private unwinder copy (cmake/EcoPrivateUnwind.cmake).
  target_link_libraries(eco-run PRIVATE eco::private_unwind)
  ```

**Not on `EcoProgramLoader`.** The item is an `INTERFACE` source, and usage requirements pass
through `PUBLIC` links: as an item of `EcoProgramLoader` it would become a source, so an archive
member, of `EcoRunner` and `EcoRunDriver`, which link `EcoProgramLoader` `PUBLIC` (05 step 3, 07),
and `test`'s whole-archive of `EcoRunner` would then define the four `ecopu_*` symbols twice. The
`nm` commands below check that each executable has them once. Other users of `EcoProgramLoader`
(`eco-native-lower-check`, 11's `eco-jit-link-bench`) run no program and need no copy: without it
`StackUnwind.cpp`'s weak references are null and a Fast walk would step host frames with the public
libunwind (correct, slower).

**`check-private-unwind`** (new `test/scripts/check-private-unwind.sh`; the target is defined at
the end of `cmake/EcoPrivateUnwind.cmake`, and the top-level `CMakeLists.txt` adds, right after
the closing `)` of `add_custom_target(check ...)` (`:1690`):
`if(TARGET check-private-unwind)` / `add_dependencies(check check-private-unwind)` / `endif()`).
The script takes `OBJ ARCHIVE CC`:

```sh
#!/bin/sh
# HEAP_101: the private libunwind copy exports exactly its four renamed entry points, and links
# beside the static public archive (the static-glibc and musl link shape) without clashes.
set -eu
obj=$1; archive=$2; cc=$3
got=$(nm -g --defined-only "$obj" | awk '{print $3}' | sort | tr '\n' ' ')
want="ecopu_get_reg ecopu_init_local ecopu_set_reg ecopu_step "
[ "$got" = "$want" ] || { echo "check-private-unwind: exports '$got', want '$want'" >&2; exit 1; }
t=$(mktemp -d /tmp/check-private-unwind.XXXXXX)
cat > "$t/m.c" <<'EOF'
int ecopu_step(void *); int __unw_step(void *);
int main(int argc, char **argv) { (void)argv; return argc > 5 ? ecopu_step(0) + __unw_step(0) : 0; }
EOF
"$cc" -o "$t/m" "$t/m.c" "$obj" "$archive" -lpthread -ldl || { echo "check-private-unwind: static link failed" >&2; rm -rf "$t"; exit 1; }
rm -rf "$t"
```

Target:
`add_custom_target(check-private-unwind COMMAND sh ${CMAKE_SOURCE_DIR}/test/scripts/check-private-unwind.sh ${ECO_PRIVATE_UNWIND_OBJECT} ${ECO_PRIVATE_UNWIND_ARCHIVE} ${CMAKE_C_COMPILER} DEPENDS EcoPrivateUnwindObject)`.

**Per build flavour:**

| flavour | archive used | tools | result |
|---|---|---|---|
| dev glibc (`build`, `dev`, `mac-*` excluded) | `/opt/llvm-mlir/lib/x86_64-unknown-linux-gnu/libunwind.a`, beside the `.so` that `LLVM_LIBUNWIND_LIBRARY` names (`build/CMakeCache.txt:532`) | `/opt/llvm-mlir/bin/ld.lld`, `llvm-objcopy` (spike used both) | built |
| static glibc (`ECO_STATIC`, not musl) | `LLVM_LIBUNWIND_LIBRARY` itself (a `.a`) | from `LLVM_INSTALL_PREFIX/bin` | built |
| static musl release | `LLVM_LIBUNWIND_LIBRARY` itself: whichever `.a` `LLVMLibunwind.cmake` found first (`/opt/llvm-mlir` before Alpine's under its prefix order). The configure message prints it (UNVERIFIED which). | `/opt/llvm-mlir/bin` or Alpine `lld`/`llvm` | built, or a configure error naming the missing tool |
| Stage D glibc archives | none | none | not built (`return()`); no consumer exists there |
| macOS, Windows | none | none | not built; `eco::private_unwind` is empty |

The musl `eco-run` link puts `eco::llvm_libunwind` (the chosen `.a`) on the link line, and clang's
`-unwindlib=libunwind` adds `-lunwind`. The private object is localised, so neither public copy
clashes with it; `check-private-unwind`'s static link checks exactly that shape.

Checks:

- `cmake --preset build` (reconfigure) prints `EcoPrivateUnwind: …/libunwind.a (public: …/libunwind.so)`.
- `cmake --build build --target check-private-unwind`: exit 0.
- `nm build/test/test | grep -c ' [tT] ecopu_step$'` prints `1`; `nm -D build/test/test | grep -c
  ecopu_` prints `0`.
- `nm build/runtime/src/codegen/libEcoRunner.a 2>/dev/null | grep -c ' [tT] ecopu_'` prints `0`
  (the archive only refers to the names, weakly, through `StackUnwind.cpp`).
- Add test F2 (Tests), then `cmake --build build --target test stress-test ecoc eco-run` and
  `build/test/test --filter StackUnwind 2>&1 | tee /tmp/s14-s4-unit.txt`: F1-F10 pass, now through
  the private copy; F2 asserts that.
- `nm <path> | grep -c ' [tT] ecopu_step$'` prints `1` for `ecoc`, `eco-run` (its path from 07,
  `$<TARGET_FILE:eco-run>`) and `build/test/stress-test`.
- If the configure host has Docker: in the Stage D image (`docker/static-build.Dockerfile`,
  `glibc-runtime` stage) the configure succeeds unchanged. UNVERIFIED here; it is part of 15's
  release build.

### Step 5: register JIT code (turns the Fast walk on in JIT processes)

**5.0 Confirm 05's sites** (the names are 05's final text, "Depends on"; confirm them in the landed
code and write the `path:line` of each into Runs before any edit):

```
grep -n 'LazyEngine::start\|LazyEngine::~LazyEngine\|announceObject\|StubBlock::create' runtime/src/jit/EcoLazyEngine.cpp
grep -n 'codeSlabRange\|removeSections' runtime/src/jit/EcoJIT.h runtime/src/jit/EcoJIT.cpp
grep -n '__eco_jit_resolver\|eco_jit_resolve\|onCompileThread\|fatalNoEngine' runtime/src/jit/EcoJitResolver.cpp
nm -C build/runtime/src/codegen/eco-run | grep -i '__eco_jit_resolver\|eco_jit_resolve'
```

Record: (a) `LazyEngine::start()` and, in it, the line after the stub block is created and
announced (05 Design 2 step 6) and before the data unit is lowered (step 7); (b) the expression for
the stub block's code range (the `code` ranges of the `JitObject` given to `announceObject`; one
range in 05); (c) `__eco_jit_resolver` (`t` in `nm`: hidden, local to the executable) and its
`.size` line; (d) `~LazyEngine()`, and the line after it joined the compile threads and cleared
the resolve target; (e) `eco_jit_resolve` and its two guards. If 05 landed with other names or
another place, use 05's and record the mapping; the meaning below does not change.

1. **Engine member.** In `LazyEngine` (`EcoLazyEngine.h`, private), a new
   `std::vector<uint64_t> jitCodeIds_;` with the comment
   `// HEAP_101: the JitCode ids of the slab, the stub block's code and the resolver; removed by ~LazyEngine.`
2. **Registration, in `LazyEngine::start()`** at (a): the slab exists (`EcoJIT::create` reserved
   it), the stub block is written, and no unit is linked yet; nothing of the guest can run before
   `start()` returns, and `start()` runs on the loading thread, so `JitCode`'s contract (3) holds.

   ```cpp
   // EcoLazyEngine.cpp (HEAP_101, plans/eco-run-jit-08-jit-frame-walk.md step 5)
   extern "C" const char __eco_jit_resolver[], __eco_jit_resolver_end[];   // EcoJitResolver.cpp
   ...
   using Elm::StackUnwind::JitCode;
   const auto [slabLo, slabHi] = jit_->codeSlabRange();
   jitCodeIds_.push_back(JitCode::add(slabLo, slabHi, JitCode::Kind::Code));
   for (const auto &[lo, hi] : stubObject.code)          // (b): the <eco stub object>'s code part
       jitCodeIds_.push_back(JitCode::add(lo, hi, JitCode::Kind::Stubs));
   jitCodeIds_.push_back(JitCode::add(reinterpret_cast<uintptr_t>(__eco_jit_resolver),
                                      reinterpret_cast<uintptr_t>(__eco_jit_resolver_end),
                                      JitCode::Kind::Resolver));
   ```

   `jit_` and `stubObject` stand for the engine's `EcoJIT` member and the `JitObject` it
   announced; use 05's member names (5.0). Both symbols are hidden in the same executable as the
   engine (`EcoProgramLoader` is linked into each host), so the reference binds at static link
   time. The resolver range is registered on x86-64 ELF only (the only resolver written for
   lazy use, M33c); elsewhere the `#if` of `EcoJitResolver.cpp` gives no symbol and the line is
   compiled out with the same condition.
3. **The end label**, in `EcoJitResolver.cpp`'s x86-64 ELF assembly, right after the final
   `jmpq *%r11` and before `.cfi_endproc`:

   ```asm
       .globl  __eco_jit_resolver_end
       .hidden __eco_jit_resolver_end
   __eco_jit_resolver_end:
   ```

   On arm64 Apple, step 11 adds the same label to 05's arm64 resolver; Mach-O prefixes C names
   with `_`, so the assembly spells the C names `__eco_jit_resolver` and `__eco_jit_resolver_end`
   as `___eco_jit_resolver` and `___eco_jit_resolver_end`.
4. **Removal, in `~LazyEngine()`** at (d): after the compile threads are joined and the resolve
   target is cleared (no program can run, no stub can be called: 05 Design 12), and before the
   `EcoJIT` member is destroyed, whose destructor removes 04's sections with one `removeSections`
   and frees the slab:

   ```cpp
   for (uint64_t id : jitCodeIds_)
       Elm::StackUnwind::JitCode::remove(id);
   jitCodeIds_.clear();
   ```

   An engine whose `start()` failed part-way removes what it added. `eco-run`'s engine is never
   destroyed (M33f, M4), so its ranges stay for the process; the engines of `EcoRunner` and `ecoc`
   are destroyed after their program ran (02's hosts), when no frame of their code is on a stack
   (`JitCode` contract (2)).
5. **Contract (3) holds:** the engine is started and destroyed on the host's thread while no
   program runs; units published later on compile threads lie inside the slab and add no range;
   06's speculative jobs touch no range.
6. **The resolver's unwind data.** Check that both unwinders can step the resolver's frame:
   `llvm-dwarfdump --eh-frame` of `EcoJitResolver.cpp.o` (in `EcoProgramLoader`'s object
   directory) shows an FDE covering `[__eco_jit_resolver, __eco_jit_resolver_end)` whose rules
   match 05's CFI (`push %rbp`: CFA = rsp + 16, rbp at CFA - 16; after `mov %rsp, %rbp`: CFA = rbp
   + 16; after the final `pop %rbp`: CFA = rsp + 8). Read them against the code and record them
   in Runs. 05's `JitStub` test already unwinds through it (`_Unwind_Backtrace`); step 7's check
   walk is the runtime test under both unwinders.

Checks:

- `cmake --build build --target test stress-test ecoc eco-run`.
- Both legs of `build/test/test` into `/tmp/s14-s5-test.txt` and `/tmp/s14-s5-test-eager.txt`:
  baseline totals, `grep -c HEAP_101` prints 0. Every JIT E2E program now walks Fast.
- `build/test/stress-test 2>&1 | tee /tmp/s14-s5-stress.txt`: baseline totals.
- `ecoc`: `build/runtime/src/codegen/ecoc test/codegen/allocate_generic.mlir -emit=jit 2>&1 | tee
  /tmp/s14-s5-ecoc.txt`: the same output as before the step (its `// CHECK:` lines), exit 0.
- `eco-run`: 07's contract tests (`cmake --build build --target run-eco-run-tests 2>&1 | tee
  /tmp/s14-s5-ecorun.txt`), among them `gc-small-nursery` and `deep-recursion` (lazy and
  `--eager`), which collect under the Fast walk now: every case passes, as in 07's recorded run.
- `test/scripts/check-tla-manifest.sh .`: exit 0.

### Step 6: the walk floor in `runProgram`

File: `runtime/src/platform/ProgramStart.cpp` (02's; it already includes
`"../allocator/Allocator.hpp"`, which includes `ThreadLocalHeap.hpp` at its end; 02's D5 code block).

1. In 02's first anonymous namespace, right before `void runOnThisThread(RunState &st)` (02 D5),
   add:

   ```cpp
   // Sets the calling thread's GC stack walk floor (HEAP_101) for its lifetime and clears it on
   // every way out, a C++ exception from the program included.
   struct StackWalkFloorScope {
       Elm::ThreadLocalHeap *heap;
       StackWalkFloorScope(Elm::ThreadLocalHeap *h, uintptr_t floor) : heap(h) {
           heap->setStackWalkFloor(floor);
       }
       ~StackWalkFloorScope() { heap->setStackWalkFloor(0); }
       StackWalkFloorScope(const StackWalkFloorScope &) = delete;
       StackWalkFloorScope &operator=(const StackWalkFloorScope &) = delete;
   };

   // Calls the program's main with the walk floor set (HEAP_101). The frames above this one are
   // runOnThisThread, runProgram or the program thread's entry, and their callers: host code
   // with no stack-map records. A frame-record walk stops at the first frame whose sp is above
   // the marker; a walk that ends below it ended early, which is fatal. noinline keeps the marker
   // in a frame of its own below the callers'.
   #if defined(_MSC_VER)
   __declspec(noinline)
   #else
   __attribute__((noinline))
   #endif
   bool callMainWithWalkFloor(const eco::ProgramHooks &h, int64_t *mainValue) {
       volatile char marker = 0;
       StackWalkFloorScope floor(Elm::Allocator::instance().getCurrentThreadHeap(),
                                 reinterpret_cast<uintptr_t>(&marker));
       const bool called = h.callMain(h.context, mainValue);
       (void)marker;
       return called;
   }
   ```

   `getCurrentThreadHeap()` (`Allocator.hpp:258`) is non-null there: `runOnThisThread` called
   `alloc.initThread()` first (02 D5).
2. In `runOnThisThread`, replace 02's line
   `const bool called = h.callMain(h.context, &mainValue);` (02 D5) with
   `const bool called = callMainWithWalkFloor(h, &mainValue);`.

Nothing else changes: `initGlobals`, `beforeMain` and `afterMain` run without a floor (no GC
starts in `__eco_init_globals`, "Current state"), and the exit major after `callMain` walks without
one, as today. A first call during `initGlobals` (a function of a unit not lowered up front) enters
the resolver without a floor; step 7's check walk then accepts an unwinder end there, as a GC walk
would.

Checks:

- `cmake --build build --target test stress-test eco-run`.
- Both legs of `build/test/test` into `/tmp/s14-s6-test.txt` and `-eager.txt`: baseline totals and
  `grep -c "HEAP_101"` prints `0` (no early-end fatal in any JIT E2E program).
- `build/test/stress-test 2>&1 | tee /tmp/s14-s6-stress.txt`: baseline totals.
- 07's contract tests as in step 5: every case passes.

### Step 7: differential mode and the resolver check walk

Files: `runtime/src/allocator/StackWalkCheck.hpp` (new), `ThreadLocalHeap.{hpp,cpp}`, 05's
`runtime/src/jit/EcoJitResolver.cpp` (holds `eco_jit_resolve`).

1. Implement Design §4, including `classifyWalkEnd`, and replace step 3's inline end rules in
   `collectStackRootsFromStackMap` with a call to it.
2. Add `walkCheckEnabled()` next to `gcPhaseProfileEnabled` (`ThreadLocalHeap.cpp:38-45`), the
   same pattern plus `#if ECO_HEAP_VALIDATE return true; #endif`.
3. Add `void checkStackWalkHere(const char *where);` to `ThreadLocalHeap` (public, beside
   `setStackWalkFloor`) and define it in `ThreadLocalHeap.cpp` right after
   `collectStackRootsFromStackMap` (outside every TLA-REGION), as Design §4 describes: the start
   context chosen exactly as `:1497-1498` choose it, `WalkOptions{false, false, stack_walk_floor_,
   stack_bounds_}` for the Fast walk, an Unwinder cursor for the other, a `frame` lambda that only
   records `{ip, sp, fp}` of frames with a record and returns whether there is one, then
   `firstDifference` and `classifyWalkEnd(end, floorSet, true, true)` for each walk.
4. A free function beside it, declared in `ThreadLocalHeap.hpp` (namespace `Elm`) and defined in
   `ThreadLocalHeap.cpp`:

   ```cpp
   // HEAP_101: the resolver's check walk. A no-op unless walkCheckEnabled(), and on a thread that
   // has no heap (a compile thread, or a test thread that never ran initThread).
   void checkStackWalkHereIfMutator(const char *where) {
       if (!walkCheckEnabled())
           return;
       if (ThreadLocalHeap *h = Allocator::instance().getCurrentThreadHeap())
           h->checkStackWalkHere(where);
   }
   ```

   It exists so that `EcoJitResolver.cpp` refers to no `Elm::Allocator` symbol: 05's test
   `JitLazy/NoGcInResolve` checks with `nm` that `EcoJitResolver.cpp.o` lists no `eco_alloc*`,
   `__eco_safepoint_poll` or `Elm::Allocator` symbol, and must stay green.
5. In `eco_jit_resolve` (Runs, step 5.0 (e)), after the no-engine guard and the compile-thread
   guard and before `t->resolve(i)`:

   ```cpp
   // HEAP_101: in check mode, step the resolver's frame with both unwinders and compare (M33e: no
   // slot is read, nothing is allocated on the Elm heap).
   Elm::checkStackWalkHereIfMutator("eco_jit_resolve");
   ```

   with `#include "../allocator/ThreadLocalHeap.hpp"` (or the include form the file's other
   runtime includes use). Not before the guards: on a compile thread the walk would have no heap
   and the guard must fail the unit at once (05 Design 5).

Checks:

- `build/test/test --filter StackWalkCheck 2>&1 | tee /tmp/s14-s7-unit.txt`: C1-C6 pass.
- `ECO_GC_WALK_CHECK=1` on both legs of `build/test/test` (`/tmp/s14-s7-test.txt`,
  `-eager.txt`): baseline totals, and `grep -c "HEAP_101"` prints `0` in both.
- `build/test/test --filter JitLazy 2>&1 | tee /tmp/s14-s7-jitlazy.txt` and `--filter JitStub`:
  05's cases pass, `NoGcInResolve` included.
- R1 (Tests): the resolver check walk ran.

### Step 8: statistics

Files: `GCStats.{hpp,cpp}`, `ThreadLocalHeap.cpp`. Implement Design §5. No TLA-REGION is edited:
the recording sits in `collectStackRootsFromStackMap` and `checkStackWalkHere`.

Checks (the `build` tree has `ECO_GC_STATS` ON; write `/tmp/s14-tiny-nursery.json` as in A5 so
that small programs collect):

- `cmake --build build --target test eco-boot-native ecoc`.
- Native:

  ```
  build/runtime/src/codegen/eco-boot-native build/test/eco-system/eco-stuff/mlir/HashTypedTest.mlir -emit=exe -o /tmp/s14/s8.exe
  ECO_HEAP_CONFIG=/tmp/s14-tiny-nursery.json /tmp/s14/s8.exe 2>&1 | tee /tmp/s14-s8-native.txt
  ```

  Expected: the block `Stack walk (HEAP_101):` appears after the program's output, with
  `walks:` above 0 and `frame-record 0, checked 0`, and no `resolver walk checks` line.
- JIT: `ECO_HEAP_CONFIG=/tmp/s14-tiny-nursery.json build/runtime/src/codegen/ecoc
  build/test/eco-system/eco-stuff/mlir/HashTypedTest.mlir -emit=jit 2>&1 | tee
  /tmp/s14-s8-jit.txt`. Expected: the block with `frame-record` equal to `walks` and
  `public unwinder lookups: 0 (failed 0)` (no wrapper frames exist after 05).
- If `HashTypedTest` does not collect even with the tiny nursery (`walks: 0` or no block), use
  `build/test/eco-divergence/eco-stuff/mlir/WideCtor1100Test.mlir` and record which.
- `build/test/test 2>&1 | tee /tmp/s14-s8-test.txt`: baseline totals.

### Step 9: micro-benchmark

File: `benchmarks/jit-frame-walk-bench.cpp` (new), hand-built as `benchmarks/stackmap-bench.cpp`
is. The header comment holds the build command:

```
clang -O2 -fno-omit-frame-pointer -mno-omit-leaf-frame-pointer -fno-asynchronous-unwind-tables \
  -fno-unwind-tables -fno-optimize-sibling-calls -c test/allocator/StackUnwindFpFrames.c -o /tmp/fpf.o
clang -O2 -fomit-frame-pointer -fasynchronous-unwind-tables -fno-optimize-sibling-calls \
  -c test/allocator/StackUnwindHostFrames.c -o /tmp/hf.o
clang++ -std=c++20 -O2 -I/opt/llvm-mlir/include -Iruntime/src/allocator -Itest/allocator \
  benchmarks/jit-frame-walk-bench.cpp test/allocator/StackUnwindFpSupport.cpp \
  runtime/src/allocator/StackUnwind.cpp /tmp/fpf.o /tmp/hf.o build/runtime/eco_private_unwind.o \
  -L/opt/llvm-mlir/lib/x86_64-unknown-linux-gnu -lunwind -Wl,-rpath,/opt/llvm-mlir/lib/x86_64-unknown-linux-gnu \
  -o /tmp/jit-frame-walk-bench
```

- **Arguments:** `N depth cbEvery reps`.
- **What it does:**
  - registers N dummy FDEs and the frames' FDE (`registerFpFrames`), and
    `JitCode::add(section bounds, Kind::Code)`;
  - times best-of-reps walks: Unwinder, Fast, and Fast over a host-only recursion
    (`ecoHostRec(depth)`) for the host-frame cost.
- **Prints:**
  `fast_us_per_compiled_frame=<x> host_us_per_frame=<h> ratio=<x/h> public_lookups=<n> reseeds=<r>`.

Check: `/tmp/jit-frame-walk-bench 70000 100 10 20` meets A1.

### Step 10: invariants and documents

Apply "Invariants and documentation": add the HEAP_101 row after 04's HEAP_100 row, replace the
CGEN_073 line, edit `runtime.md:55` and add the registration comment.

Checks:

- `awk -F';' '/^(HEAP_101|CGEN_073);/ {print $1, NF}' design_docs/invariants.csv` prints
  `CGEN_073 6` and `HEAP_101 6`.
- `grep -c ';JitFrameWalk;' design_docs/invariants.csv` prints `1`.
- `grep -c 'guessing slot offsets is not used' design_docs/theory/runtime/runtime.md` prints `0`;
  `cmake/LLVMLibunwind.cmake` is unchanged (15 fixes its comment).

### Step 11: macOS arm64 (needs a Mac)

Until this step passes, `ECO_FP_WALK` stays 0 on Apple. Run it on the `aot` job's machine of
`.github/workflows/mac-aot.yml` (`runs-on: macos-15`) or any arm64 Mac with the `mac-build`
preset. `eco-run` is eager on macOS until 05's Mac step passes (M33c); the resolver check walk is
exercised on the Mac only after both.

1. **Frame-record layout.**
   - For five E2E programs, lower units with the lazy engine's emission at `-O0` and `-O2` for
     `arm64-apple-macosx` (05's debug dump of unit objects, or `eco-boot-native -emit=obj` of the
     same MLIR, which runs the same partition worker), then `ld -r`.
   - For every record, at ra−4: `llvm-dwarfdump --eh-frame` (and `llvm-objdump --unwind-info`
     for compact unwind) must give `CFA = x29 + 16`, x29 saved at CFA−16 and lr at CFA−8.
   - Expected: 100 % of the records (unreachable-block exceptions may be listed by name and checked
     unreachable).
2. **Locations:** `jit-series/14/smcensus.py` (eager round) over the same objects. Every Indirect
   base is DWARF 29 or 31; there are no Register or Direct locations.
3. **Unwinder behaviour:** port test F1 to the Mac (`StackUnwindFpFrames.c` with the arm64 FDE
   CFI `0c 1d 10 9d 02 9e 01`: def_cfa x29+16, x29 at CFA−16, lr at CFA−8). It must pass with the
   system libunwind: arriving at a no-info pc returns 0 with the registers moved.
4. **Architecture:** `file build/test/test` says `arm64`, not `arm64e` (no signed return
   addresses).
5. **The flip and the gate.**
   - Change `ECO_FP_WALK` to also cover `defined(__APPLE__) && defined(__aarch64__)`, with
     `kUnwFp = UNW_AARCH64_FP`.
   - Then run, once each with output to files:
     - `ECO_GC_WALK_CHECK=1 build/test/test`;
     - `ECO_GC_WALK_CHECK=1 build/test/stress-test`;
     - the tiny-nursery `stress-test` (A5's command).
   - All green with no `HEAP_101` line.
   - If any of 1-5 fails, `ECO_FP_WALK` stays 0 on Apple and the Mac keeps today's walk. Record
     the result in Runs.

A2 on macOS is not required (arrivals use the system unwinder, which holds every JIT FDE).

### Step 12: acceptance runs, then commit text

1. Run A2-A7 and A13 (A2 needs the bootstrap MLIR; A8, A9, A10 and A12 only on the user's go) and
   record them in Runs.
2. Write the commit message to `/work/commit.txt` following `GITSTYLE.md`:
   - an imperative subject of about 50-70 characters, no prefix;
   - a body wrapped at 100 columns, one paragraph per concern (backend check; `JitCode` with its
     three kinds and the Fast walk; private unwinder CMake; walk floor; differential mode, the
     resolver check walk and statistics; invariants);
   - **no** `Co-Authored-By:`, session link or "Generated with" line.

   Suggested subject: `Step JIT frames by frame record in the GC stack walk`.
3. Update this plan's front matter: `status: done` (or `partial` with `remaining:` naming step 11
   if no Mac ran, A2 if no bootstrap MLIR existed, and A8-A10 if the user has not given the go),
   `updated: <date>`.
4. Update row 08 of the index's sub-plan table (index Part 4): append to the end of its scope cell
   the sentence `Landed <date>: <status>.` with this plan's front-matter status (`done`, or
   `partial (<remaining>)`).
5. Update the `updated:` field of the index's own front matter to the same date.

## Tests

### New unit tests (`build/test/test`)

**Suite "StatepointFramePointer"** (`test/codegen/StatepointFramePointerTest.cpp`): S1-S4 (step 1).

**Suite "StackUnwind"**, new cases in `test/allocator/StackUnwindFpTest.cpp`, Linux x86-64 only
(`#if ECO_FP_WALK && defined(__x86_64__)`).

Support files:

- **`test/allocator/StackUnwindFpFrames.c`**, alone in section `eco_fpframes` (wrapper in
  `eco_fpwrap`).
  - Compile options: as in the CMake block under "Registration" below.
  - `long ecoFpRec(long depth, long cbEvery, long x)`: calls `ecoHostKernel` every `cbEvery`
    levels and `ecoHostGc` at depth 0, and clobbers rbx, r14 and r13.
  - `long ecoFpWrapper(long, long, long)`: calls `ecoFpRec`; it has no "record".
- **`test/allocator/StackUnwindHostFrames.c`** (options: the CMake block below):
  - `ecoHostKernel` sets rbp, rbx and r14 to garbage, then calls `ecoFpRec`, or `ecoTestThrow()`
    when `x == -1`;
  - `ecoHostGc` sets rbp and r14 to garbage, then calls the test's `walkHere()`;
  - `ecoHostRec(depth)`.
- **`test/allocator/StackUnwindFpSupport.{hpp,cpp}`:**
  - `registerFpFrames(size_t dummyFdes)`: one eh_frame blob, one `__register_frame` per FDE.
    - The CIE is `1,'z','R',0, 1, 0x78, 16, 1, DW_EH_PE_absptr, DW_CFA_def_cfa rsp+8,
      DW_CFA_offset rip`.
    - The FDE of each section uses `41 0e 10 86 02 43 0d 10`.
    - It also registers `dummyFdes` empty FDEs.
    - It asserts that each section starts with `55 48 89 e5`.
    - It calls `JitCode::add(..., Kind::Code)` for both sections.
  - `isRecord(ip)` is "ip in `eco_fpframes`".
  - `unregisterFpFrames()` undoes all of it.

Cases:

- **F1 "fast walk equals unwinder walk".** Depth 200, cbEvery ∈ {0, 10, 2}, 300 dummy FDEs.
  `walkHere` captures a `Context` and walks twice with `walkFrames` (Fast with
  `fpStepAllRecords = false`, and Unwinder). It asserts:
  - the in-section frame list `(ip, sp, fp)` is identical and has 201 entries;
  - `fpSteps` = 201 − crossings;
  - `reseeds` = crossings + 1;
  - `publicLookups` = 0.
- **F2 "the private copy is used"** (added in step 4, with the private copy). In a JIT host build
  (`test` links `eco::private_unwind` through `EcoRunner`), `havePrivateUnwinder()` is true. It is
  exposed for tests as `bool StackUnwind::privateUnwinderLinked()`, a read-only query, not a hook.
- **F3 "a JIT frame without a record takes one counted public lookup".** Start through
  `ecoFpWrapper`. The walks are equal, `publicLookups == 1` and `publicFailures == 0`.
- **F4 "an unregistered no-info pc ends the walk as NoInfo".** Unregister `eco_fpwrap`'s FDE
  (keep its `JitCode` range) and walk. The result is `WalkEnd::NoInfo` with `publicFailures == 1`.
  That this end is fatal with a floor set is tested by case C5 (step 7) on the pure
  `classifyWalkEnd`.
- **F5 "Fast mode reads only sp and fp".** At a record frame `getRegister(3, v)` is false;
  `kDwarfSp` and `kDwarfFp` are true.
- **F6 `frameRecordPlausible`.** With bounds `[0x1000, 0x100000)`:
  - rejected (fp, sp): `(0x2000, 0x2010)` (fp < sp), `(0x2008, 0x2000)` (not 16-aligned),
    `(0x100000, 0x2000)` (`fp + 16 > hi`);
  - accepted: `(0x2010, 0x2000)`, `(0x2000, 0x2000)`, `(0xffff0, 0x2000)` (record ends at `hi`),
    and `(0x800, 0x800)` (below `lo`: `lo` is not tested, see the function's comment).
- **F7 "C++ exceptions cross registered frames".**
  - `ecoTestThrow()` (C++, in the test file) throws `std::runtime_error("fp")`.
  - Call `ecoFpRec(50, 10, -1)` inside `try`. It reaches `ecoHostKernel` with `x == -1`, which
    calls `ecoTestThrow`.
  - The catch must receive "fp". The throw unwinds through `ecoFpRec` frames whose FDEs only the
    public libunwind has, which shows `__register_frame` and `_Unwind_RaiseException` still bind
    to the public copy with the private object linked.
- **F8 "deep recursion".** Depth 100,000 on a `pthread` with a 64 MiB stack
  (`pthread_attr_setstacksize`), cbEvery 1,000. The walks are equal and
  `currentThreadStackBounds` gives that thread's 64 MiB range.
- **F9 "stack bounds of the main thread and a new thread"**: `lo < &local < hi` for both.
- **F10 "stub and resolver ranges"** (new in the lazy rewrite). Start through `ecoFpWrapper`
  (in a Code range, no record):
  - register `eco_fpwrap`'s bounds again as `Kind::Resolver`: a walk with `gcWalk = true` ends
    `WalkEnd::Forbidden` at the wrapper's frame; with `gcWalk = false` it equals the Unwinder walk
    and has `publicLookups == 1` (a resolver in JIT memory takes the public step);
  - register them as `Kind::Stubs` instead: both `gcWalk` values end `Forbidden`;
  - `JitCode::kindAt` gives `Resolver` (or `Stubs`) inside the wrapper, `Code` inside
    `eco_fpframes`, `None` at `&walkHere`; `contains` is true inside both sections;
  - a return address equal to the first byte after `eco_fpframes` (constructed, not walked) is
    classified through `ip - 1` as `Code`, not as the range that follows.

**Suite "StackWalkCheck"** (`test/allocator/StackWalkCheckTest.cpp`, pure):

- C1: equal traces give nullopt.
- C2: a different sp at frame 3 is reported as `record frame 3`.
- C3: an extra frame, a missing slot and a different slot are each reported.
- C4: Floor against Outermost is equal; NoInfo against Outermost is a difference.
- C5: `classifyWalkEnd`: `(NoInfo, true, true, false)` → `FatalEarly`; `(NoInfo, false, true,
  false)` → `Accept`; `(NoInfo, true, false, false)` → `Accept` (production Unwinder walk);
  `(NoInfo, true, false, true)` → `FatalEarly`; `(Corrupt, false, true, false)` →
  `FatalCorrupt`; `(Floor, true, true, false)` and `(Outermost, false, false, false)` →
  `Accept`.
- C6: `classifyWalkEnd(Forbidden, …)` → `FatalForbidden` for every combination of the three flags.

**JIT-level case** (a command, not a registered unit test):

- **R1 "the resolver check walk runs at first calls".** With the tiny nursery of A5:

  ```
  ECO_GC_WALK_CHECK=1 ECO_HEAP_CONFIG=/tmp/s14-tiny-nursery.json build/runtime/src/codegen/ecoc \
    build/test/eco-system/eco-stuff/mlir/HashTypedTest.mlir -emit=jit 2>&1 | tee /tmp/s14-r1.txt
  ```

  Expected: exit 0, no `HEAP_101` line, and the statistics block's `resolver walk checks:` line
  with a count above 0 (the first call of every function outside the units of
  `__eco_init_globals`, `eco_main` and the pinned units goes through the resolver; under 06 also
  the first call of a unit lowered ahead). The same command with `ECO_RUNNER_FLAGS=--eager` (05
  Design 16) prints no `resolver walk checks` line (every slot holds its body before `main`, so
  the resolver is never entered).

Registration:

- `test/main.cpp`, after the "StackUnwind" suite (`:1338-1340`): the F cases are added to that
  same suite by `registerStackUnwindFpTests(stackUnwindTests);` (so `--filter StackUnwind` runs
  them), and a new suite `Testing::TestSuite stackWalkCheckTests("StackWalkCheck");` with
  `registerStackWalkCheckTests(stackWalkCheckTests);`, run like its neighbours.
- `test/CMakeLists.txt`: `allocator/StackUnwindFpTest.cpp` and `allocator/StackWalkCheckTest.cpp`
  go into `add_executable(test ...)` after `allocator/StackUnwindTest.cpp` (`:159`), on every
  platform. `StackUnwindFpTest.cpp`'s body is inside `#if ECO_FP_WALK && defined(__x86_64__)`;
  otherwise `registerStackUnwindFpTests` registers nothing. The C and support files are added
  only on Linux x86-64, after the `add_executable(test ...)` block:

  ```cmake
  if(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND CMAKE_SYSTEM_PROCESSOR MATCHES "^(x86_64|AMD64)$")
      # HEAP_101 (plans/eco-run-jit-08-jit-frame-walk.md): stand-ins for JIT frames (frame
      # records, no unwind tables of their own) and for host frames (no frame pointer).
      target_sources(test PRIVATE allocator/StackUnwindFpFrames.c allocator/StackUnwindHostFrames.c
                                  allocator/StackUnwindFpSupport.cpp)
      set_source_files_properties(allocator/StackUnwindFpFrames.c PROPERTIES COMPILE_OPTIONS
          "-O2;-fno-omit-frame-pointer;-mno-omit-leaf-frame-pointer;-fno-asynchronous-unwind-tables;-fno-unwind-tables;-fno-optimize-sibling-calls")
      set_source_files_properties(allocator/StackUnwindHostFrames.c PROPERTIES COMPILE_OPTIONS
          "-O2;-fomit-frame-pointer;-fasynchronous-unwind-tables;-fno-optimize-sibling-calls")
  endif()
  ```

### Negative and build checks

- `check-private-unwind` (step 4).
- AOT `cmp` (step 1).
- F10 and C6: the `Forbidden` end and its verdict.

### Existing suites that must stay green

- `build/test/test` on both legs, which includes the JIT E2E suite and is what `check` runs
  (Gate A, `CMakeLists.txt:1690-1731`). `check` does **not** run the AOT corpus.
- `build/test/stress-test`.
- 07's `eco-run` contract tests.
- `run-aot-e2e` (A8).
- `elm-tests` (untouched).
- `gc-heap-tsan` builds with the stub.

## Acceptance criteria

- [ ] **A1 (per-frame bound, micro-benchmark).** `jit-frame-walk-bench`:

  | case (N, depth, cbEvery) | quantity | bound | eager-round spike |
  |---|---|---|---|
  | 70,000, 100, 0 | Fast µs per compiled frame | ≤ 0.25 × host-frame µs | 0.03× |
  | 70,000, 100, 10 | Fast µs per compiled frame | ≤ 0.5 × host-frame µs | 0.16× |
  | 200,000 vs 0, both 100, 10 | ratio of Fast µs per compiled frame | ≤ 1.5 | ≈ 1.0 |
  | all | `public_lookups` | 0 | 0 |

  The third row is the FDE-count bound: in a lazy run N grows from a few hundred to every function
  lowered, and the Fast walk must not notice.
- [ ] **A2 (the bound for this plan, 11 and 13; M20).**
  - **Setup.** The `build` tree (`ECO_GC_STATS` ON; no other tree needed), Linux x86-64, the
    compiler's MLIR from a bootstrap (`CM=build/compiler/build-kernel/bin/eco-compiler-boot.mlir`;
    if it does not exist, A2 is `not evaluated` and the plan stays `partial`; the bootstrap is the
    user's run). `E` is 07's `eco-run`. The guest is the compiler compiling the benchmark program,
    so the walks are the compiler's real stacks:

    ```sh
    mkdir -p /tmp/s14-a2 && cd /tmp/s14-a2 && ulimit -c 0
    build=/work/build
    E=$build/runtime/src/codegen/eco-run
    CM=$build/compiler/build-kernel/bin/eco-compiler-boot.mlir
    $build/runtime/src/codegen/eco-boot-native $CM -emit=exe -O=2 -o /tmp/s14-a2/eco-native 2>&1 | tee build-native.txt
    /tmp/s14-a2/eco-native --version | head -1; $build/compiler/build-kernel/bin/eco --version | head -1
    cd /work/examples/benchmarks
    A='make src/Bench.elm --optimize --local-package eco/system=/work/system-kernel --local-package eco/experimental=/work/experimental-kernel'
    /tmp/s14-a2/eco-native $A --output=/tmp/s14-a2/bench-aot.mlir > /tmp/s14-a2/native.txt 2>&1; echo "rc $?" >> /tmp/s14-a2/native.txt
    $E -O2 --verbose --program-name=eco $CM -- $A --output=/tmp/s14-a2/bench-lazy.mlir > /tmp/s14-a2/lazy.txt 2>&1; echo "rc $?" >> /tmp/s14-a2/lazy.txt
    $E -O2 --eager --verbose --program-name=eco $CM -- $A --output=/tmp/s14-a2/bench-eager.mlir > /tmp/s14-a2/eager.txt 2>&1; echo "rc $?" >> /tmp/s14-a2/eager.txt
    grep -h '^eco-run: speculate:' /tmp/s14-a2/lazy.txt /tmp/s14-a2/eager.txt
    cmp /tmp/s14-a2/bench-aot.mlir /tmp/s14-a2/bench-lazy.mlir && cmp /tmp/s14-a2/bench-aot.mlir /tmp/s14-a2/bench-eager.mlir && echo SAME
    grep -A6 "Stack walk (HEAP_101):" /tmp/s14-a2/native.txt /tmp/s14-a2/lazy.txt /tmp/s14-a2/eager.txt
    ```

    The two `--version` lines must be equal. The `speculate:` lines record the policy of each run
    (with 06 landed, the lazy run uses 06's default, `kDefaultSpeculatePolicy`; the eager run says
    `off (eager)`); write both into Runs. If `eco-native` cannot run `make` (for example a
    missing kernel), use `$build/compiler/build-kernel/bin/eco` as the native side and record it.
    The three `make` runs run one after the other (they share a build directory).
  - **Bound.** All three exit 0 and the outputs are `SAME`; in the `Stack walk (HEAP_101):` blocks,
    for the lazy run and for the eager run separately:
    - `time per walk: mean` ≤ **1.25 ×** the native executable's;
    - `public unwinder lookups:` is `0 (failed 0)`;
    - `walks` and `frames per walk` within 10 % of the native executable's (the same program does
      the same work; a large difference means a walk ends early or runs long).
  - **Why the bound still holds for a lazy run** (estimate, to be confirmed by the run): per frame
    with a record, the native walk pays a public unwinder step through the executable's own
    `eh_frame_hdr` (about 0.15 µs, M20) plus one probe of one stack map section (about 0.085 µs,
    04); `eco-run` pays an fp-step (about 0.03 µs, A1) plus a probe over many sections (about
    0.19 µs cold at 20,000 sections, 04's scale spike). Host frames cost the same on both (the
    private copy is the same code as the public one, without the FDE cache). So eco-run's walk is
    expected at or below the native one; the margin is smaller than with one section, which is why
    04's per-frame cost at many sections is part of this bound. The lazy run differs from the eager
    one only in how many FDEs are registered when each walk runs, which no Fast-walk step reads.
  - **Linux x86-64 only.** 11 repeats A2 under JITLink; 13 on a warm cache.
- [ ] **A3.** `build/test/test` (both legs) and `build/test/stress-test`: baseline totals (Step 0).
- [ ] **A4.** `ECO_GC_WALK_CHECK=1` on both legs of `build/test/test` (`/tmp/s14-a4-test.txt`,
  `-eager.txt`) and `ECO_GC_WALK_CHECK=1 build/test/stress-test 2>&1 | tee /tmp/s14-a4-stress.txt`:
  - baseline totals;
  - `grep -c HEAP_101` prints 0 in all three.
- [ ] **A5 (tiny nursery; M8).**

  ```
  printf '{"alloc_buffer_size":"16K","nursery_block_count":16,"nursery_max_block_count":16}' > /tmp/s14-tiny-nursery.json
  ECO_GC_WALK_CHECK=1 ECO_HEAP_CONFIG=/tmp/s14-tiny-nursery.json build/test/stress-test 2>&1 | tee /tmp/s14-a5.txt
  ```

  Baseline totals and no `HEAP_101` line. The keys are those of `HeapConfigJson.cpp:235-237`.
- [ ] **A6 (optimised JIT code under check mode).** For every file in
  `build/test/elm-core/eco-stuff/mlir/*.mlir` (109 files):

  ```sh
  mkdir -p /tmp/s14-a6 && : > /tmp/s14-a6/status.tsv
  for f in build/test/elm-core/eco-stuff/mlir/*.mlir; do
    b=$(basename "$f" .mlir)
    build/runtime/src/codegen/ecoc "$f" -opt -emit=jit > /tmp/s14-a6/$b.plain 2>&1; p=$?
    ECO_GC_WALK_CHECK=1 ECO_HEAP_CONFIG=/tmp/s14-tiny-nursery.json \
      build/runtime/src/codegen/ecoc "$f" -opt -emit=jit > /tmp/s14-a6/$b.check 2>&1; c=$?
    printf '%s\t%s\t%s\n' "$b" "$p" "$c" >> /tmp/s14-a6/status.tsv
  done 2>&1 | tee /tmp/s14-a6.txt
  awk -F'\t' '$2 != $3' /tmp/s14-a6/status.tsv
  grep -l -e HEAP_101 -e '\[gc-fp\]' /tmp/s14-a6/*.check
  for x in /tmp/s14-a6/*.plain; do y=${x%.plain}.check
    cmp -s <(sed '/GC Statistics/,$d' "$x") <(sed '/GC Statistics/,$d' "$y") || echo "differs: $x"
  done
  ```

  Run under `bash` (process substitution), sequentially; `ecoc` is not the suite's test binary.
  Expected: the `awk`, `grep -l` and `cmp` loops print nothing (equal statuses, no `HEAP_101` or
  `[gc-fp]` line, equal output before the statistics, which are printed last). Every one of these
  programs enters the resolver at its first calls, so the check runs the resolver check walk too.
  Write `/tmp/s14-tiny-nursery.json` first (A5).
- [ ] **A7.** `cmake --build build --target check-private-unwind`: exit 0. Then
  `test/scripts/check-tla-manifest.sh .`: exit 0.
- [ ] **A8 (on the user's go; a full-gate-class run).**
  `ECO_GC_WALK_CHECK=1 cmake --build build --target run-aot-e2e 2>&1 | tee /tmp/s14-a8.txt`.
  - It needs `eco-boot-2.js`, `eco-boot-native` and `aot-port-host` built (the target's
    `DEPENDS`, `test/CMakeLists.txt:556-568`).
  - The runner's children inherit the environment (`test/SpawnedChildren.hpp:471-473`,
    `kEnvInherit`/`kEnvMerge`).
  - Expected: totals equal a run without the variable, recorded first (also on the go), and no
    `HEAP_101` line.
- [ ] **A9 (on the user's go).** A compiler self-compile under check mode, the native compiler
  built from this tree (`cmake --build build --target eco`, which rebuilds the self-hosted
  compiler):

  ```
  cd build/compiler/build-kernel && ECO_GC_WALK_CHECK=1 ./bin/eco make --optimize \
    --kernel-package eco/compiler --local-package eco/kernel=/work/eco-kernel \
    --output=/tmp/s14-self.mlir /work/compiler/src/Terminal/Main.elm 2>&1 | tee /tmp/s14-a9.txt
  ```

  These are sub-plan 01's `compiler` workload arguments. Expected: exit 0, no `HEAP_101`, and
  `cmp /tmp/s14-self.mlir` with the same command run without the variable gives equal output. This
  runs the frame-record walk (`fpStepAllRecords`) over the optimised, shrink-wrapped AOT shapes of
  the largest program.
- [ ] **A10 (on the user's go, once at the end of the series' gates).** `ECO_HEAP_VALIDATE`:
  `build-validate` unit tests, validate E2E and GC-pressure stress, where check mode is always
  on.
- [ ] **A11.** The HEAP_101 row exists with six fields; CGEN_073 (a) is amended; `runtime.md:55`
  is updated.
- [ ] **A12.** The full gate (`cmake --build build --target full`) only on the user's explicit
  go.
- [ ] **A13 (resolver).** R1 passes; step 5 item 6's unwind-data check of the resolver is recorded in
  Runs; F10 and C6 pass.

## Invariants and documentation

### Rows that constrain this work

- HEAP_020 (`invariants.csv:587`): the check walks write to their own trace, never to `sm_roots`.
- HEAP_096 (`:819`): both walks start from the transition frame inside host callbacks; so does the
  resolver check walk.
- HEAP_098 (`:821`) and 04's HEAP_100: one `lookup()` per walk; the check walks reuse it.
- HEAP_102 (`JitLazyResolve`, 05; contract section 5): no collection while the mutator is in the
  resolver (M33e); this plan's `Forbidden` end enforces it for the walk.
- CGEN_073 (`:685`): the stamp; now also enforced at emission.

### Row to add (after 04's HEAP_100; six fields, no `;` inside a field)

```
HEAP_101;Runtime_Heap;JitFrameWalk;tested;GC STACK WALK BY FRAME RECORD OVER JIT CODE (added via plans/eco-run-jit-08-jit-frame-walk.md). Every function eco emits that contains a gc.statepoint has "frame-pointer"="all": EcoBackend checkStatepointFramePointers runs first in every function that calls addPassesToEmitFile (emitObjectFile, which writes every AOT object and, into a memory buffer, every lazy JIT unit) and fails the emission otherwise. StackUnwind JitCode records address ranges of JIT-made code with a kind: Code (the lazy engine's code slab, which holds every unit), Stubs (the code part of the stub block: stubs and lazy entries, which have no frame and never call) and Resolver (the host-assembly lazy resolver __eco_jit_resolver, whose frame exists only while the mutator is parked and no collection runs, HEAP_102). LazyEngine start adds the three before any program runs and the LazyEngine destructor removes them before the slab is freed, and nothing adds or removes a range while a program runs. In a process with a Code range, on Linux x86-64, the walk in ThreadLocalHeap collectStackRootsFromStackMap leaves every frame whose return address is in a Code range and has a stack-map record by its frame record (ip = [fp+8], sp = fp+16, fp = [fp]), and such a frame may hold only Indirect locations based on sp or fp. A return address of 0, a frame pointer below the frame's sp or not 16-aligned, a frame record that ends above the top of the thread's stack, a walk that ends at a frame no unwinder can step while the walk floor is set (by eco runProgram around callMain), and a GC walk that meets a return address in a Stubs or Resolver range are fatal with a HEAP_101 message. Other frames are stepped by a private symbol-localised copy of LLVM libunwind (cmake/EcoPrivateUnwind.cmake, four ecopu_ entry points, linked only into JIT hosts) that never sees registered FDEs, so the walk's cost does not depend on how many units have been lowered, re-seeded after frame-record steps with a fresh cursor (IP = ra-1, then SP, then FP). A JIT frame without a record takes one step of the public libunwind, and every such lookup is counted in the GC statistics block Stack walk (HEAP_101). JIT FDEs are registered per unit with the public libunwind for C++ exceptions, check mode and crash reports. Native executables, shared objects and embeddings use the all-unwinder walk in production. With ECO_GC_WALK_CHECK=1 and in ECO_HEAP_VALIDATE builds both walks run on every collection in every process, native or JIT, and any difference in record frames, root slots or end kind aborts, and in a JIT process both walks also run, reading no slot, at every entry to eco_jit_resolve, stepping the resolver's frame. macOS arm64 uses the frame-record walk only after the plan's Mac step, Windows never;runtime/src/allocator/StackUnwind.cpp, runtime/src/allocator/StackUnwind.hpp, runtime/src/allocator/ThreadLocalHeap.cpp, runtime/src/allocator/StackWalkCheck.hpp, runtime/src/allocator/GCStats.cpp, runtime/src/codegen/EcoBackend.cpp, runtime/src/platform/ProgramStart.cpp, runtime/src/jit/EcoLazyEngine.cpp, runtime/src/jit/EcoJitResolver.cpp, cmake/EcoPrivateUnwind.cmake, test/allocator/StackUnwindFpTest.cpp, test/allocator/StackWalkCheckTest.cpp, test/codegen/StatepointFramePointerTest.cpp, HEAP_100, HEAP_102
```

If step 5.0 found the engine or resolver in other files, step 10 replaces the two `runtime/src/jit/` paths with them.

Check: `awk -F';' '/;JitFrameWalk;/ {print NF}' design_docs/invariants.csv` prints `6`.

### Row to change: CGEN_073 (`invariants.csv:685`)

Today's row has **seven** fields: its description contains a stray `;` ("... a call to
eco_gc_push_stack_range; every other defined function ..."), so `awk -F';'` splits it in two. The
replacement fixes that (`;` to `,`), replaces (a), and appends `|HEAP_101` to the sources (the
row's own separator). Replace the whole line with:

```
CGEN_073;MLIR_Codegen;SelectiveFramePointers;enforced;Selective frame pointers (plans/gc-free-function-propagation.md): DEFAULT-ON since 2026-08-09 (ECO_FP_LEAF=0 is the escape hatch), frame-pointer=all is stamped post-RS4GC ONLY on defined functions that contain a gc.statepoint or a call to eco_gc_push_stack_range, every other defined function omits it and releases rbp as an allocatable callee-saved register. (a) Sound because the GC stack walk follows the rbp chain ONLY out of frames that have a stack-map record and lie in JIT code (HEAP_101), every function with a statepoint carries this stamp at code generation (checkStatepointFramePointers in EcoBackend fails every object emission otherwise, AOT and JIT), and every other frame is stepped by CFI (StackUnwind.cpp unw_step/unw_get_reg, which reads each stackmap location's dwarfRegNum through the cursor), so a frame without a frame pointer is never read through rbp, and because a statepoint-free frame cannot be live during a collection - all of its calls are gc-leaf, so no GC can begin beneath it. (b) The eco_gc_push_stack_range clause is a WHOLE-BODY scan and deliberately over-approximates: it matches the shadow-root prologue AND the rooted arg/capture-array sites in EcoToLLVMClosures.cpp. Do NOT tighten it to an entry-block-only scan. (c) The stamp is load-bearing, not decorative: gc.statepoint lowering does NOT set MachineFrameInfo hasStackMap or hasPatchPoint (only the llvm.experimental.stackmap/patchpoint intrinsics do), so absent this attr LLVM would omit the frame pointer even in statepointed functions. Per-function attrs are the ONLY frame-pointer channel - LLVM 21 TargetOptions has no frame-pointer field and createEcoTargetMachine sets none. (d) Flag-off, the blanket frame-pointer=all stamp on every non-declaration remains the default;EcoBackend.cpp|Passes/EcoToLLVMClosures.cpp|Passes/EcoToLLVMFunc.cpp|allocator/StackUnwind.cpp|allocator/ThreadLocalHeap.cpp|CGEN_072|HEAP_101
```

What changed, for review:

- (a) old: "Sound because the GC stack walk is libunwind/CFI-driven (StackUnwind.cpp unw_step/unw_get_reg, consumed by ThreadLocalHeap collectStackRootsFromStackMap, which reads each stackmap location's dwarfRegNum through the cursor) and NEVER chases an rbp chain, and because"
- (a) new: "Sound because the GC stack walk follows the rbp chain ONLY out of frames that have a stack-map record and lie in JIT code (HEAP_101), every function with a statepoint carries this stamp at code generation (checkStatepointFramePointers in EcoBackend fails every object emission otherwise, AOT and JIT), and every other frame is stepped by CFI (StackUnwind.cpp unw_step/unw_get_reg, which reads each stackmap location's dwarfRegNum through the cursor), so a frame without a frame pointer is never read through rbp, and because"
- "eco_gc_push_stack_range; every other" becomes "eco_gc_push_stack_range, every other";
- sources: `...|CGEN_072` becomes `...|CGEN_072|HEAP_101`.

Check: `awk -F';' '/^CGEN_073;/ {print NF}' design_docs/invariants.csv` prints `6`.

### Documents

- `design_docs/theory/runtime/runtime.md:55`. Replace "Following the frame-pointer chain and
  guessing slot offsets is not used either: it works only on x86-64, needs frame pointers, and
  breaks under optimization." with:

  > Slot offsets are never guessed: they come from the stack maps. When JIT code is loaded, the
  > walk follows the frame-pointer chain out of the JIT frames that have a stack map, which always
  > keep a frame pointer (the code generator checks it), and steps every other frame with a private
  > copy of the unwinder that never sees the JIT's unwind tables; native programs use the unwinder
  > for every frame.
- `StackUnwind.hpp` class comments, and the comment above the walk in `ThreadLocalHeap.cpp`
  (both written with the code in steps 2-3; they name HEAP_101).
- At the FDE registration loop of the engine's memory manager (`__register_frame(P)`, today
  `EcoJIT.cpp:174`; its place after 05 recorded in step 5.0): the comment `// The public libunwind
  keeps every JIT FDE, registered per unit, for C++ exceptions, check mode and crash reports; the GC
  walk's private copy never sees them (HEAP_101).`
- `cmake/LLVMLibunwind.cmake:34-39`, `:43` (the false "RtlAddFunctionTable" comment): **not
  edited here**; 15 owns that fix.

### TLA canary procedure

This plan edits allocator files only outside TLA-REGIONs and adds no `CONC_RE` line
(`check-tla-manifest.sh:75`; `pthread_getattr_np` and `pthread_attr_*` are not in it). Run the
canary by hand (`test/scripts/check-tla-manifest.sh .`; strict by hand unless `ECO_TLA_CANARY=warn`
is set; the build target is warn-only unless `-DECO_TLA_CANARY_STRICT=ON`, so read the script's
own exit status, not the build's). Pins that can see these files:

| file | what changes | effect on pins |
|---|---|---|
| `StackUnwind.{hpp,cpp}`, `StackWalkCheck.hpp` | new code | no pin; no concurrency line, so rule 5 needs none |
| `ThreadLocalHeap.cpp` | code outside regions (the walk, `:1468-1537`, and `checkStackWalkHere` after it, after the last region's end at `:1423`; `walkCheckEnabled` beside `gcPhaseProfileEnabled`, `:38-45`) | census M6 hashes only concurrency lines: unchanged; region pins (`TLH.minorGC` M1, M4, M5, M6, M8, `test/tla/manifest.txt:122`) unchanged |
| `ThreadLocalHeap.hpp` | new members | census M6: no concurrency line |
| `GCStats.{hpp,cpp}` | new struct, `combine` line and print | census M7: no concurrency line |
| `StackMap.cpp` | nothing | census M1 unchanged (04's pin) |

New names avoid every footprint grep over `runtime/src/allocator/*` (`cursor_[`, `copy_ptr_`,
`live_bytes`, `[.]primary`, `index_base_ =`, …; `footprint-greps.txt`).

**The expected canary result is green.** If `test/scripts/check-tla-manifest.sh .` fails anyway,
follow `test/tla/README.md:309-323` in full:

1. **Read the failure.** The script prints each failing pin, its models and the **new 12-hex
   prefix**; that run is how the prefix is obtained.
2. **Read the change.** Does it add, remove or reorder an atomic step, a lock, a shared location
   or a memory order, or touch a footprint row?
3. **Check MAPPING.md.** For each named model (`test/tla/M*/MAPPING.md`), check each affected
   action and variable. If a model no longer matches, update the spec and MAPPING.md and run
   `cmake --build build --target tla-check`, plus `tla-trace` if the change is on a traced path
   (a `ECO_TLA_TRACE` hook moved).
4. **Add an AUDIT.md entry** to **each** named model's `AUDIT.md` (for the W1-W5 driver families,
   `test/genmc/AUDIT.md`):
   - the date, what changed, the pin and the new 12-hex prefix, as the existing entries do;
   - a verdict, e.g. "**Verdict: no model change needed.**" (a missing verdict is not allowed).
5. **Only then** run `test/scripts/check-tla-manifest.sh . --update`. It refuses while an AUDIT.md
   lacks the new prefix.

## Risks and fallbacks

| risk | how it shows | what to do |
|---|---|---|
| A new IR pass after the stamp moves a statepoint into an unstamped function | `[gc-fp]` error (the check) in step 1's runs or later | stamp in that pass's output, or run the stamp after it; never disable the check |
| 05 (or 06) lands a unit emitter other than `emitObjectFile` (05 step 2 plans one site) | a unit lowered without the check | step 1's grep also lists `TMOwningSimpleCompiler`, `SimpleCompiler` and `IRCompileLayer` uses; any such path gets the same call before it compiles |
| Stale `JitCode` range (code freed, range still registered) | an fp-step of a host frame: `Corrupt` fatal, or a check-mode mismatch | `~LazyEngine()`'s order (step 5 item 4: ranges removed before the slab is freed) |
| A stub or resolver pc in a GC walk | `stack walk met a return address in stub/resolver code` (fatal) | a real bug: a slot pointing into the wrong place (05), or a collection inside the resolver (M33e broken, 05); never relax the rule |
| The resolver has no or wrong unwind data | step 5 item 6 finds no FDE; R1 or A4 fail with a check-walk difference at `eco_jit_resolve` | add or fix its CFI in `EcoJitResolver.cpp` (step 5 item 6); 15's crash report depends on the same data |
| musl archive or tools missing in the release image | step 4's configure error naming them | install them in `static-build.Dockerfile` (15) |
| Different `unw_context_t` layouts (public and private copies of different builds) | F1 fails at once | the archive is the public copy's own build by construction (step 4 table) |
| macOS layout differs | step 11 fails | `ECO_FP_WALK` stays 0 on Apple (today's walk) |
| A JIT frame without a record in steady state | `public unwinder lookups` > 0 in A2 | find its source (a thunk, a frame-making stub); A2 requires 0 |
| The stack map's per-frame cost at many sections eats A2's margin | A2's lazy mean above 1.25 × native while `public unwinder lookups` is 0 and the fp-step count is as expected | 04's fallback for the binary search (a page table over the slab, 04 Risks); measure with 04's benchmark at the run's section count |
| The floor helper inlined or tail-called | the walk visits `runProgram` and beyond, or stops too early | `noinline`, and `callMain` is not a tail call (the guard's destructor runs after it); C5 covers the end classification; A4 covers real runs |
| A GC beneath a host frame without unwind information, below compiled frames | `stack walk ended early … below the walk floor` (fatal, HEAP_101); today such a walk stops there silently and misses the roots of the compiled frames below | a real bug made visible: give that path unwind information or root its values explicitly; never weaken the rule |
| Check mode is slow on large lazy runs | the Unwinder walks and the resolver check walks pay the public FDE scan, which grows with the units lowered (Runs, "FDE growth") | intended for a diagnostic; A9 (the compiler under check mode) is an AOT run; JIT check runs use the E2E corpus |

## Contract changes

1. **`JitCode` gains a kind.** Index 3.5's row for `Elm::StackUnwind::JitCode::{add, remove,
   contains, any}` becomes `JitCode::{Kind, add(lo, hi, kind), remove, contains, kindAt, any}`, with
   `Kind` `Code`, `Stubs`, `Resolver`. Reason: the contract says stubs have no frame and the
   resolver never appears in a GC walk; registering them makes a violation fatal instead of silent,
   and gives 15 labels for its crash report.
2. **New names `ThreadLocalHeap::checkStackWalkHere(const char *where)` and
   `Elm::checkStackWalkHereIfMutator(const char *where)`** (index 3.5), the latter called by
   `eco_jit_resolve` after its compile-thread guard; the edit to 05's `EcoJitResolver.cpp` is this
   plan's step 7 (M29), and the end label `__eco_jit_resolver_end` is its step 5 (M29).
3. **M27's "wrappers that cannot absorb a statepoint" is void** (05 deletes the wrappers, contract
   3.6), and the check has no second site: 05 emits units through `emitObjectFile` itself.
4. **A2 is this plan's own acceptance** (it lands after 07), measured on a lazy and an `--eager`
   `eco-run` run; it is no longer a row of 05's measurements. 11 and 13 repeat it.
5. Index Part 4 row 08 "depends on 02, 04, 05, 07": ruled (M35o); no change left.

## Open questions for the master

None. (Closed: the resolver check walk in 10's parity runs, ruled M35n: 10's
`ECO_JIT_UNIT_MAX_OPS=0` leg runs with `ECO_GC_WALK_CHECK=1`.)

## Runs

### FDE growth (2026-12-15, this round)

Code: `/tmp/claude-1000/s/431616078055/scratchpad/jit-series/lazy/14/fdegrowth.cpp`, built with
`clang++ -std=c++20 -O2` against `/opt/llvm-mlir`'s shared `libunwind.so` (as the `build` tree links
it); output `fdegrowth.txt` beside it. Units of 4 FDEs, each its own eh_frame blob, registered FDE by
FDE with `__register_frame` as `EcoJIT.cpp:160-177` does; a lookup is `unw_init_local` plus
`unw_set_reg(UNW_REG_IP, pc)` (which looks the pc up). Load 0.1-0.4.

| FDEs registered | `__register_frame` per FDE (ns) | lookup, newest FDE (µs) | lookup, oldest FDE (µs) | lookup, host pc (µs) |
|---|---|---|---|---|
| 1,000 | 54 | 0.86 | 0.23 | 0.16 |
| 4,000 | 48 | 2.7 | 0.21 | 0.17 |
| 16,000 | 48 | 10.1 | 0.21 | 0.17 |
| 64,000 | 47 | 80.5 | 0.22 | 0.16 |
| 128,000 | 59 | 151 | 0.25 | 0.16 |
| 256,000 | 41 | 369 | 0.22 | 0.17 |

Registration is flat (an append); a public lookup is linear in the FDEs before the one it finds
(a failed lookup scans all of them); a host pc never reaches the dynamic cache. This is why the
Fast walk keeps the public copy out of every step it can (A1), and why check mode slows down as a
lazy run lowers more units.

### Eager-round spike (2026-12-14, `/tmp/claude-1000/s/431616078055/scratchpad/jit-series/14/spike/`)

- **Correctness:** every configuration, 0 mismatches in (ip, sp, rbp) per frame and equal frame
  counts against public libunwind on every frame.
- **µs per compiled frame:**

  | N FDEs, depth, cbEvery | ref (public every frame) | fp + public | fp + private |
  |---|---|---|---|
  | 0, 100, 0 | 0.847 | 0.027 | 0.027 |
  | 0, 100, 10 | 0.871 | 0.128 | 0.128 |
  | 70,000, 100, 0 | 66.8 | 0.627 | **0.026** |
  | 70,000, 100, 10 | 69.6 | 7.01 | **0.132** |
  | 70,000, 100, 2 | 78.0 | 38.3 | **0.541** |
  | 70,000, 1000, 0 | 69.6 | 0.070 | **0.007** |
  | 200,000, 100, 10 | 314 | 34.2 | **0.130** |

- **A record-less frame** (the old `_mlir_main` wrapper) cost one public lookup per walk: 99.8 µs
  against 2.7 µs at 70k FDEs (`results-2.txt`). The lazy engine has no such frame; A2 requires 0
  lookups.
- **The static-link variant** (eager-round reviewer): 0.20 µs vs 7.1 µs.

### Eager-round census (2026-12-14/15, `/tmp/claude-1000/s/431616078055/scratchpad/jit-series/14/census2/`)

`results.tsv`, partial (439 of 1,699 E2E MLIR artifacts): with the old `_mlir_` wrappers, every
program had violations at `opt -O2/-O3`, all in wrappers (21,866 / 22,574 functions); with the
wrappers' calls `noinline`, 0 violations at -O0/-O2/-O3 among 48,913-48,961 statepoint functions.
`objs.txt` (43 programs × 2 levels): 35,561 of 35,562 records `CFA=RBP+16` with RBP at CFA−16; the
one exception inside an unreachable `-O0` block (`nc/o.s:792-794`); locations Indirect rsp 154,579,
Indirect rbp 2,370, no Register, Direct or live-outs. Kept as evidence for step 1; not rerun (the
wrappers no longer exist).

### Step 0 baseline, step 5.0 locations, A1-A13 (A2: the `eco-run: speculate:` policy line of each run)

Implemented 2026-12-17 on `devbox-i5-12600h`, `build` preset, LLVM assertions ON. Evidence in
`/tmp/ecorun/08/` (named per item).

- **Step 0.** Baselines are sub-plan 07's legs (`/tmp/ecorun/07/legs.log`): elm 1933, stress 115,
  codegen 527, eco- 668, port 37, Jit 35, Unit 45, StackMap 49, BeforeExitHook 4, TSan driver ok,
  `run-eco-run-tests` 68. Determinism control: `eco-boot-native` before the change, twice, on
  `WideCtor1100Test.mlir` and `HashTypedTest.mlir`: `cmp` equal, so step 1 uses `cmp`.
  `eco-compiler-boot.mlir` does not exist (no bootstrap).
- **Step 1.** `addPassesToEmitFile` in `runtime/`: `EcoBackend.cpp` `emitObjectTo` (called by
  `emitObjectFile` and by the in-memory path of every JIT unit) and `jit/symbols/LibcallProbe.cpp`
  (the libcall probe tool, which emits intrinsic probes with no statepoint; not checked). The check
  is the first statement of `emitObjectTo`. In `test/`: `JitTestSupport.hpp`,
  `RuntimeSymbolMapTest.cpp` (test fixtures). AOT byte identity: the five flavours times the two
  inputs, `cmp` equal 10/10, no `[gc-fp]` (`/tmp/ecorun/08/s14/`); 06's AOT hash set
  (`aot-hash.sh`, Bench and HttpEcho, open and closed world, -O0/-O2, no-split) identical to 07's
  (`/tmp/ecorun/08/aot/hashes.txt`).
- **Step 4.** `EcoPrivateUnwind: /opt/llvm-mlir/lib/x86_64-unknown-linux-gnu/libunwind.a (public:
  /opt/llvm-mlir/lib/x86_64-unknown-linux-gnu/libunwind.so)`; tools `/usr/bin/ld.lld` (lld 14: the
  `/opt/llvm-mlir` install has no `ld.lld`) and `/opt/llvm-mlir/bin/llvm-objcopy`. Consumers:
  `ecoc` (PRIVATE), `EcoRunner` (INTERFACE), `eco-run` (PRIVATE). `nm ... | grep -c ' [tT]
  ecopu_step$'`: 1 in `test`, `stress-test`, `ecoc`, `eco-run`; `nm -D` 0 in each;
  `libEcoRunner.a` 0. `check-private-unwind`: ok.
- **Step 5.0.** `LazyEngine::start()` `runtime/src/jit/EcoLazyEngine.cpp` (the stub block is
  announced, then the ranges are added, before the data unit); the stub block's code range is
  `StubBlock::codeRange()`; `__eco_jit_resolver` and `__eco_jit_resolver_end` already existed
  (05 added the end label with its `.size`), declared as functions in `EcoJitResolver.h`;
  `~LazyEngine()` removes the ranges after `scheduler_.reset()` (threads joined, resolve target
  cleared) and before `stubs_`/`jit_` are destroyed; `eco_jit_resolve`'s guards are
  `fatalNoEngine` and `onCompileThread()`/`failFromInitialiser`.
- **Step 5 item 6.** `llvm-dwarfdump --eh-frame EcoJitResolver.cpp.o`: one FDE over
  `[0, 0x95)` = `[__eco_jit_resolver, __eco_jit_resolver_end)`: `0x0 CFA=RSP+8`; `0x1 CFA=RSP+16,
  RBP=[CFA-16]`; `0x4 CFA=RBP+16, RBP=[CFA-16]`; `0x92 CFA=RSP+8` (after the final `popq %rbp`,
  before `jmpq *%r11`). Matches 05's CFI.
- **Legs** (each once; `/tmp/ecorun/08/legs-pass1.log`, `legs2.log`, outputs in `legs/`): elm
  1933/1933, stress 115/115, codegen 527/527, eco- 668/668, port 38/38 (37 + the new
  StackWalkCheck case whose name contains "reported"), Jit 35/35 (`NoGcInResolve` included),
  Unit 45/45, StackMap 49/49, BeforeExitHook 4/4, StackUnwind 11/11, StackWalkCheck 6/6,
  StatepointFramePointer 4/4, TSan scheduler driver ok; eager: elm 1933/1933, stress 115/115;
  check mode (`ECO_GC_WALK_CHECK=1`): elm 1933/1933, elm eager 1933/1933, elm with
  `ECO_JIT_UNIT_MAX_OPS=0` 1933/1933, stress 115/115, stress tiny nursery 115/115, codegen
  527/527, eco- 668/668. No `FATAL` and no `[gc-fp]` line in any leg. `run-eco-run-tests` 68
  cases, 0 failed (`gc-small-nursery`, `-parity`, `-speculate`, `deep-recursion` pass).
  `gc-heap-tsan` builds with the stub (g++).
- **A1** (`benchmarks/jit-frame-walk-bench.cpp`, `/tmp/ecorun/08/meas.log`, load below 1.0):

  | N, depth, cbEvery | Fast us / compiled frame | host us / frame (Fast, host recursion) | ratio | unwinder us / compiled frame | public lookups |
  |---|---|---|---|---|---|
  | 70,000, 100, 0 | 0.0328 | 0.1488 | 0.220 (bound 0.25: PASS) | 78.6 | 0 |
  | 70,000, 100, 10 | 0.1558 | 0.1487 | 1.048 (bound 0.5: FAIL as defined) | 77.8 | 0 |
  | 70,000, 100, 2 | 0.660 | 0.153 | 4.32 | 64.3 | 0 |
  | 200,000, 100, 10 | 0.1573 | 0.1555 | 1.012 | 189.6 | 0 |
  | 0, 100, 10 | 0.1570 | 0.1489 | 1.054 | 1.03 | 0 |
  | 70,000, 1000, 0 | 0.0166 | 0.1522 | 0.109 | 67.7 | 0 |

  FDE-count row: 0.1573 / 0.1570 = 1.002 (bound 1.5: PASS). Public lookups 0 everywhere (PASS).
  Row 2 against the spike's denominator (the unwinder per frame with no FDEs, 1.03 us here, the
  spike's 0.871 "ref" column) is 0.151 (the spike's 0.16x); see As built 6.
- **A2 on the compiler: not evaluated** (no `eco-compiler-boot.mlir`; the bootstrap is the
  user's). The same rows on Bench, `expr-parser=50000 --warmup 0 --runs 1`, `-O2`
  (information, `/tmp/ecorun/08/meas.log`): eco-run lazy `--speculate=off` 3,433 walks, mean
  28.947 us, 155.6 frames per walk, 485,256 frame-record steps, 6,866 re-seeds, public lookups
  0 (failed 0); default (`plan`) the same counts, mean 29.940 us; the native executable built by
  this tree's `eco-boot-native -emit=exe -O 2` from the same MLIR: 3,433 walks, mean 63.813 us,
  159.6 frames per walk. Ratio 0.45-0.47 (bound 1.25), walks equal, frames within 2.5 %.
- **GC walk before/after** (05's "about 3.7 points" of the -O2 gap): the same eco-run commands as
  07's `gc/run.sh` (07's `Bench.mlir`, `expr-parser=50000`, `-O2`): `--speculate=off` 44,925 ms
  in 07 (before) against 44,607 ms (after), wall 48.10 against 47.80 s; default 46,531 against
  46,331 ms, wall 49.62 against 49.54 s. The walks now take 3,433 x 28.9 us = 0.099 s of the run.
  On this probe the gain is 0.4-0.7 %, not 3.7 points: 05's 3.7 came from a `perf` attribution
  of libunwind and libc samples on eager `ecoc` (`expr-parser=2000`), which cannot be repeated
  here (`perf_event_paranoid` is 3 now). AOT of this tree on the same probe: 36,278 ms.
- **A3**: PASS (legs above, both legs). **A4**: PASS (check-mode legs: totals equal, no fatal
  line; the statistics block is titled `Stack walk (HEAP_101):`, so the check greps `FATAL`
  instead of `HEAP_101`). **A5**: PASS (`ECO_GC_WALK_CHECK=1 ECO_HEAP_CONFIG=<16K/16/16>
  stress-test -n 10` 115/115). **A6**: 109 files, equal statuses (all 0), no `FATAL` or
  `[gc-fp]`; 8 files differ before the statistics only in the line `main() returned: <value>`,
  a heap address that the tiny nursery changes (`/tmp/ecorun/08/a6.txt`); PASS with that line
  masked. **A7**: PASS (`check-private-unwind` ok; canary exit 0). **A11**: PASS (HEAP_101 and
  CGEN_073 have six fields; `runtime.md` updated). **A13**: PASS (R1 below, the FDE above, F10
  and C6 pass).
- **R1** (`ecoc` prints no GC statistics, so through `eco-run`, `/tmp/ecorun/08/r1.txt`):
  `ECO_GC_WALK_CHECK=1 ECO_HEAP_CONFIG=<tiny> eco-run HashTypedTest.mlir`: exit 0, no fatal line,
  16 walks (frame-record 16, checked 16), public lookups 0, `resolver walk checks: 506`; the
  same with `--eager`: no `resolver walk checks` line. `ecoc -emit=jit` of the same file under
  check mode: exit 0.
- **Step 8** (`/tmp/ecorun/08/s8-native.txt`, `s8-jit.txt`, tiny nursery, `HashTypedTest`):
  native 16 walks (frame-record 0, checked 0), no resolver line; native under check mode 16
  walks (checked 16, 187 frame-record steps through the Fast check walk); eco-run 16 walks
  (frame-record 16), public lookups 0 (failed 0).
- **A8, A9, A10, A12: not run** (the user's go): `ECO_GC_WALK_CHECK=1 cmake --build build
  --target run-aot-e2e`; the self-compile of A9 under `ECO_GC_WALK_CHECK=1`; `ECO_HEAP_VALIDATE`
  build-validate gates; `cmake --build build --target full`.
- Canary `sh test/scripts/check-tla-manifest.sh .`: exit 0 after every step (no pin changed);
  `check-jit-symbols` rc 0; `check-kernel-license-manifest.sh` rc 0.

## As built (2026-12-17)

1. **The check sits in `emitObjectTo`**, the function that now calls `addPassesToEmitFile` (05 split
   `emitObjectFile` into it and a file wrapper; JIT units call it with their buffer). Same single site.
2. **The FDE bytes of the test frames:** the plan's `41 0e 10 86 02 43 0d 10` ends with
   `DW_CFA_def_cfa_register 16` (rip); the bytes used are `... 43 0d 06` (rbp).
3. **The frames' compile options gain `-fno-exceptions`**: the `test` target's `-fexceptions` made
   clang emit `.eh_frame` for `StackUnwindFpFrames.c`, so the private copy found the frames itself
   and F4 failed (the public lookup succeeded after deregistration). The benchmark's hand build has
   no `-fexceptions`.
4. **F1's frame-record steps are 201**, not 201 - crossings: every record frame is left by its
   frame record, whether its caller is compiled or host code. Re-seeds are crossings + 1, as
   planned.
5. **F8 is two walks on the 64 MiB thread.** At depth 100,000 the Fast walk alone (100,001
   frame-record steps, 101 re-seeds, no lookup, sp strictly increasing); the Fast and unwinder
   walks compared at depth 2,000. Comparing at 100,000 took 159 s: the stand-in frames lie inside
   the 327 MB test executable, and LLVM libunwind, when its `eh_frame_hdr` search in that object
   misses, scans the object's 9 MB `.eh_frame` in full, about 1.6 ms per frame. Real JIT code
   lies in the slab, outside every loaded object, and never pays that scan.
6. **A1 row 2.** The bench measures "host-frame us" as the plan says (a Fast walk over
   `ecoHostRec`, 0.149 us per frame, through the private copy); against it row 2 is 1.05 and fails
   the 0.5 bound. The spike's 0.16x divides by its "ref" column, the public unwinder per frame with
   no FDEs (0.871 us there, 1.03 us here), against which row 2 is 0.151. A crossing costs a
   re-seed (a cursor init and three register sets, each a lookup), about 1.3 us, once per 10
   frames; a host frame costs one private step. The FDE-independence rows pass. Reported for the
   master; the bench prints both columns.
7. **R1 and step 8 run through `eco-run`**: `ecoc -emit=jit` prints no GC statistics block (06
   found the same). The JIT side of step 8 and R1 use `eco-run`; `ecoc` was run under check mode
   too (exit 0).
8. **The plan's `grep -c HEAP_101` checks** count the statistics block's title; the legs grep
   `FATAL` and `[gc-fp]` instead.
9. **A6's output comparison** masks `main() returned: <value>`: `ecoc -emit=jit` prints main's
   return value, a heap pointer for these programs, which the tiny nursery moves.
10. **The check walk in the production walk.** In check mode both walks use the floor (also the
    kept unwinder walk of a native process), as Design 4 says; without check mode a native walk
    has no floor and no new fatal.
11. **`JitCode` ids** are removed by `~LazyEngine()` after `scheduler_.reset()` and before
    `stubs_`/`jit_`; an engine whose `start()` failed after registering removes them the same way.
    The Resolver range is registered on x86-64 ELF only (`#if`), using the function declarations
    `EcoJitResolver.h` already has.
12. **`ld.lld` comes from `/usr/bin` (lld 14)** on this image: `/opt/llvm-mlir/bin` has none. It
    links the LLVM 24 archive with `-r` correctly (exports checked, F1-F10 pass through the copy).
    The release image's choice is printed by the configure message (unverified, step 4 table).
13. **Docs beyond the plan:** `docs/options.md` lists `ECO_GC_WALK_CHECK`.
14. **`eco-boot-native` links no `ecopu_` reference** (`nm` shows none): it does not walk stacks.

### 08 review fixes (2026-12-17, done by sub-plan 09's agent)

The independent review of this plan (`/tmp/ecorun/08-review/REVIEW.md`, W1-W7) was handled under the
master's rulings. Evidence in `/tmp/ecorun/09/`.

- **W1 (fixed).** `classifyWalkEnd` now treats `Outermost` like `NoInfo`: with the floor set, for a
  Fast walk or in check mode, it is `FatalEarly` (a production unwinder walk keeps its silent end,
  as for `NoInfo`). The frames above the floor exist and none has a return address of 0, so such
  an end dropped the frames between. `eco::runProgram` now runs `initGlobals` under the same
  walk-floor scope as `main`: `callMainWithWalkFloor` became `runWithWalkFloor(body, arg)` (the
  noinline marker frame) with `initGlobalsWithWalkFloor` and `callMainWithWalkFloor` over it.
  Test: C5 gains four `Outermost` assertions; against the pre-fix function two of them fail
  (`/tmp/ecorun/09/w1/old.cpp`, "failing assertions against the old function: 2").
- **W2 (confirmed and fixed).** `readelf -g` on the built `eco_private_unwind.o` showed 27 COMDAT
  groups, among them `DwarfFDECache<LocalAddressSpace>::_buffer`, `_bufferUsed`, `_bufferEnd`,
  `_initialBuffer` and `_lock`. The objcopy step now also passes `--remove-section=.group` (the
  members become ordinary sections and their symbols are localised like the rest), and
  `check-private-unwind.sh` fails when any `GROUP` section is left: against the old object it
  printed `27 COMDAT group sections left` (exit 1, `w2-before.txt`); after the fix `ok`. The
  static glibc and static musl links themselves stay unverified (the user's Docker build).
- **W3 (documented).** HEAP_101 states the assumption that no host frame's CFA or return-address
  rule at a call site uses rbx or r12-r15 (restored from the capture point after a re-seed).
- **W4 (fixed).** `walkFrames` ends a walk as `Corrupt` when an unwinder step does not raise sp
  or lands above `bounds.hi` (when known); the fatal message now says "an implausible frame record,
  or a step that did not raise sp within the stack". No test: making libunwind return a step that
  does not raise sp needs hand-built corrupt CFI, which the stand-in frames do not have.
- **W5 (fixed).** `LazyEngine::start()` fails (`LoweringStage::Symbols`, a message naming
  `eco::private_unwind` and HEAP_101) where `ECO_FP_WALK` is 1 and the private copy is not linked.
  No supported platform has the frame-record walk without the copy (Linux x86-64 configures fail
  without it; Stage D builds no JIT host; macOS and Windows have `ECO_FP_WALK` 0). Every JIT host of
  the tree (ecoc, eco-run, test, stress-test) still starts, so the legs show it; a host without
  the copy is not built here, so the failure path itself is not exercised.
- **W6 (test added).** StackUnwind "the private copy finds no unwind info in registered JIT code
  (W6)": at the innermost `ecoFpRec` frame, set up as the re-seed does, `unw_step` (public, holds
  the FDE) returns > 0 and `ecopu_step` returns <= 0. In this dev build the public copy is the
  shared library, so the test passes before and after the W2 fix; it would catch a shared cache in
  the static-link shape, which is not built here.
- **W7 (test added).** StackUnwind "a floor mid-recursion ends the walk with the frames below it
  (W7)": floors at the sp of record frames 0, 25 and 59 of a 61-frame walk, and 1 byte below each:
  `Floor` with exactly the frames at or below the floor, both walks equal. Death test "a JIT frame
  without unwind data below the floor aborts (W7)": a spawned copy of the test binary
  (`--isolated-child - walk-floor-death`, `ECO_GC_WALK_CHECK=1`) initialises a heap, unregisters
  the wrapper's FDE (F4's shape), sets the floor in its own frame and runs
  `ThreadLocalHeap::checkStackWalkHere` at the bottom of the stand-in frames; it must die by SIGABRT
  with "stack walk ended early". (Spawned, not forked: the suite's children are spawned, SYS_008.)
- **HEAP_101** amended (W1, W2, W3, W4, W5 wording; six fields).

Re-run once after these fixes and sub-plan 09's changes (`/tmp/ecorun/09/legs.log`): elm 1933/1933,
elm under `ECO_GC_WALK_CHECK=1` 1933/1933, stress 115/115, stress with the 16K/16/16 nursery
115/115, codegen 527/527, eco- 668/668, port 38/38, Jit 35/35, Unit 45/45, StackMap 49/49,
StackUnwind 13/13 (11 + W6 + W7 floor), then 14/14 after the W7 death test was added
(`/tmp/ecorun/09/legs/stackunwind-2.txt`), StackWalkCheck 6/6; `run-eco-run-tests` 68/68;
`check-private-unwind` ok; TLA canary exit 0 (no pin changed: `ProgramStart.cpp`,
`StackUnwind.hpp`, `StackWalkCheck.hpp` and `EcoLazyEngine.cpp` are not pinned, and the two edited
lines of `ThreadLocalHeap.cpp` lie outside every region and match no census pattern); AOT objects
hash-identical to 08's ten (`/tmp/ecorun/09/aot/hashes.txt`).
