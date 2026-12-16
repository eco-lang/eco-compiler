---
status: not-started
updated: 2026-12-15
---

# `eco run`: compile and run an Elm program through the JIT

## Purpose

Add `eco run src/Main.elm [flags] [-- program-arg ...]`. It compiles the program to eco MLIR as
`eco make` does, then runs it in memory through the eco JIT. There is no object file on disk and
no system link. The JIT is **lazy**: before the guest's `main` it runs only the MLIR stages and
lowers the data and the start-up code; every other function is lowered and linked the first time
it is called (user decision U8, M32). The result must be **production quality**: the same
observable behaviour as the executable `eco make` would build (output, exit code, argv, GC, deep
recursion), apart from the declared differences in 3.7. Lazy mode runs on Linux x86-64 (glibc dev
builds and the static musl release); macOS arm64 and Windows run the same engine in eager mode
(M33c, 3.7). `eco run` is enabled on Windows with a known defect (U2, 3.7).

Origin: PR 33 (`sjalq:pr/fast-compile-v2`, open, 56 commits, not merged). Its section 6 adds
`eco run` via `EcoJIT`. Other parts of that PR have already been taken separately (PRs 41-55).
The `eco run` part has not. This series reuses PR 33's design where it is sound and changes it
where the research found gaps (last section). The PR's code was read from its public `.diff`.

This file is the **index** of the series: the research (Part 1), the decisions (Part 2), the
architecture and the contracts every sub-plan shares (Part 3), the sub-plans, the open decisions
and what is unverified (Part 4). The implementation detail is in the fifteen sub-plans,
`plans/eco-run-jit-NN-<name>.md`. Rulings M1-M35 are the master rulings recorded while the
sub-plans were written and reviewed; U1-U9 are the user's answers. Part 2 lists those that change
scope or user-visible behaviour. Where a sub-plan's text and this index disagree on a name owned
by 06, 06's text wins.

---

## Part 1: research findings (2026-12-14, corrected 2026-12-15)

The first survey was corrected by the sub-plan authors and reviewers. Each correction names its
source; "verified" marks facts re-checked against the code for this revision.

### Q1. What is the JIT today, and how does it differ from the native runtime?

**Components.**

- `runtime/src/jit/EcoJIT.{h,cpp}` (721 lines) is a fork of MLIR's `ExecutionEngine`. It
  translates one LLVM-dialect module to LLVM IR, adds `_mlir_<f>` packed wrappers, and runs an
  optional transformer (the eco backend). It hands the module to an ORC `LLJIT` that links with
  **RuntimeDyld** (`RTDyldObjectLinkingLayer`), not JITLink. It adds two things to the engine:
  - a `JITEventListener` that copies the `.llvm_stackmaps` section out of loaded memory;
  - its own `.eh_frame` registration: per FDE for LLVM libunwind, with a macOS arm64 FDE-shift fix
    and DWARF unwind forced on Apple. **On Windows nothing is registered** (verified: no
    `RtlAddFunctionTable` call exists in `runtime/src`; the comment in `cmake/LLVMLibunwind.cmake:35`
    that says otherwise is wrong). A GC stack walk on Windows therefore sees only the innermost JIT
    frame: a latent bug of today's JIT test harness there (review 14), and the known defect of U2.
- Symbols resolve against a hand-written table (`RuntimeSymbols.cpp`: 581 names, 399 of them through
  `KERNEL_SYM`; verified) and then against the process, by **two** searches:
  `DynamicLibrarySearchGenerator::GetForCurrentProcess` and LLJIT's default process-symbols
  JITDylib. Removing the generator alone is not enough (03). 352 archive symbols and several
  libcalls resolve today only through the process search (03).
- `runtime/src/codegen/EcoRunner.{hpp,cpp}` runs MLIR in-process for the test harnesses
  (`test/ElmE2ETestBase.hpp`, codegen tests). `ecoc -emit=jit` does the same for hand-written
  `.mlir`, but **cannot run eco/system programs**: only `test` and `stress-test` export their
  symbols (`ENABLE_EXPORTS`, verified in `test/CMakeLists.txt:327`, `:408`), so the process search
  works only there. `ecoc -emit=jit` also cannot resolve `eco_set_exit_code` (review 07).
- **The JIT is the most-tested execution path.** `full` runs about 3,440 JIT E2E tests (10). The
  AOT corpus (`run-aot-e2e`) has 1,664 programs discovered, 1,653 run, 33 of which need a port
  host (10).
- **The shipped `eco` binary contains no JIT.** `EcoJIT.cpp` is compiled only into `ecoc` and
  `libEcoRunner`. `EcoNativeDriverStatic`, which `eco` links, has the lowering and the backend but
  not `EcoJIT`. `eco` links with the system `ld`; `eco-boot-native` with the clang++ driver.

**Same heap layout and GC? Yes, with one qualifier.** JIT code runs on the one process runtime: the
same `Elm::Allocator`, object layout, nursery configuration (HEAP_082), statepoint plus stack-map
root finding (HEAP_020). The MLIR lowering is identical, so the representations are too. What
differs is how the GC metadata arrives and what the stack walk costs:

- The stack map is copied from loaded memory and `parse`d. Native code uses `parseInPlace`.
- `StackMap` holds **one** section; `EcoJIT` keeps only the most recent object's. This works
  today only because the whole program is one object (Q4). A lazy engine links thousands of
  objects; 04 makes the stack map hold one section per object.
- **The stack walk is far slower over JIT frames.** LLVM libunwind finds a dynamically registered
  FDE by linear scan: 36 us per JIT frame at 70,000 FDEs against 0.15 us for a host frame, about
  +6 s on a compiler self-build (reviews 11 and 08). Under lazy lowering the FDE count grows with
  the functions lowered. 08 removes the scan from GC walks.
- `EcoRunner` and `ecoc -emit=jit` run `__eco_init_globals` **before** installing the stack map
  (verified: `EcoRunner.cpp:262` before `:278`). A collection during global initialisation reads
  garbage; reproduced on `ecoc` (review 07). 02 fixes the order.

**Differences from the native executable path** (`eco_entry.cpp` plus `EcoNativeDriver.cpp`):

| area | native executable | JIT today (EcoRunner / ecoc) |
|---|---|---|
| mutator thread | new thread, 64 MiB stack | the calling thread |
| start-up sequence | `eco_entry.cpp`: unbuffered stdio, SIGPIPE ignored (verified, `eco_entry.cpp:325`), main thread recorded, GC-stats handlers, allocator, kernel roots, stack map, globals, effect managers, `eco_main`, `ECO_GC_EXIT_MAJOR` | hand-copied subsets in EcoRunner, ecoc and `eco_embed.cpp` (PR 33's `EcoJitExec.cpp` was another); the copies differ, including the stack-map order above |
| argv seen by `System` | `/proc/self/cmdline` (`_NSGetArgv` on macOS) | the host's argv |
| world | closed: `capClosedWorld`, MLIR reachability (CGEN_081) | open; `ecoc -exe-reachability` still keeps `capClosedWorld` false |
| `main` symbol | renamed `eco_main` | `main`, called through `_mlir_main` |
| TLS fast paths | inline TLS bump state (HEAP_034) and root-stack cursor | off (`allowTls` false). RuntimeDyld does not reject initial-exec TLS relocations: it mis-links them silently (05). JITLink's ELF/x86-64 graph builder rejects `R_X86_64_GOTTPOFF` before any plugin runs (12) |
| target CPU | pinned `x86-64-v3` / `apple-m1` | host-detected |
| IR optimisation | `runEcoModuleOpt`, or parallel tiers | generic `mlir::makeOptimizingTransformer`, `tm = nullptr`, vectorisers on |
| optimisation level | `--optimize`: -O2; dev mode: -O0 | EcoRunner: -O0 IR and -O0 codegen (`EcoRunner.cpp:232`). ecoc: -O0 IR (-O3 with `-opt`) but codegen at LLVM's default -O2, because it never sets `jitCodeGenOptLevel` (verified); verifiers on |
| parallelism | EcoSplit: partitions on N threads | serial: one module, one thread. Bench at "-O0": 36.8 s under `ecoc`, against 6.21 s AOT unsplit and 1.10 s AOT split (01) |
| symbol binding | static link | the table, then the process search |
| unwind info | from the loader | eco's FDE registration; none on Windows |

**Does it lack optimisations? Yes:** the TLS fast paths, closed-world reachability and
internalisation, the eco-tuned module pipeline, a real TargetMachine, the loop-alignment codegen
option, and all backend parallelism. Correctness features are present: statepoints, CGEN_072
GC-free stamping, CGEN_074 capacity hoisting (open-world form), the CAF roots of HEAP_035.
`ECO_REPORT_LOWERING` does not exist in the tree (verified); it was PR 33's.

### Q2. What is needed for a production-ready `eco run`?

Each item maps to a sub-plan in Part 4.

1. **A host process with one mutator and one heap.** `eco` is itself an eco program; the guest
   cannot share its allocator or mutator (THEORY.md). D1: a dedicated `eco-run` (07, 09).
2. **Symbol resolution without `dlsym`.** The release `eco` is static musl, where the process
   search finds nothing, and `eco` links only the kernel members the compiler calls. `eco-run`
   links a **generated** table (929 names on 2026-12-14, 03) that references every runtime and
   kernel export, so the linker pulls every member a guest can call, with no whole-archive (03,
   M16). A missing kernel is still reported before `main`: 05 checks every external declaration
   of the up-front module against the table.
3. **Guest argv and exit status** (02, 07). Ctrl-C and SIGPIPE as in a native executable, which
   ignores SIGPIPE (writes fail with `EPIPE`).
4. **One shared start-up sequence** (02).
5. **Lazy lowering with AOT quality** (05, U8): the closed-world MLIR pipeline up front, then each
   unit (a function plus the callees certain to run with it) lowered on first call by the AOT
   backend's partition worker (eco-tuned optimiser, pinned target) on compile threads, never on
   the mutator's stack (M33d). Speculative lowering of likely units on idle compile threads (06,
   U9) keeps long runs within a bound of eager lowering (rule LZ-L).
6. **GC metadata per object** (04) and **a stack walk without the linear FDE scan** (08).
7. **Start-up latency:** a warm run must not lower again; units are cached one by one, so an edit
   re-lowers only the units it changes (13).
8. **Tests and gates:** every AOT E2E program gives the same result under `eco-run` as its native
   executable; the harness reference is `eco-boot-native`, not `eco make` (10). From 05 on
   EcoRunner runs on the lazy engine, so the JIT E2E suite tests the production path, lazy and
   eager.
9. **Diagnostics:** crash reports, perf maps, debugger registration (15), the lowering report with
   the lazy totals (01, 07, 06), the unit log (05).

### Q3. Does the JIT share the lowering pipeline with native compilation?

**Mostly yes, by design** (`plans/converge-backend-pipelines.md`, done 2026-10-27):

- MLIR: `eco::buildEcoToLLVMPipeline` is the only pass order. Only `EcoPipelineOptions` differ.
- LLVM: `eco::runEcoBackend` is shared. `BackendKind` decides only what happens after RS4GC:
  `EmitObjectFile` against `JITInvokePacked`.

**Not shared today:** the tail after RS4GC (`makeOptimizingTransformer(level, 0, nullptr)` against
`runEcoModuleOpt` with the pinned target), the EcoSplit path, the driver glue, and the start-up.

**Convergence (05):** the JIT becomes an **in-memory linker and loader for units lowered by the
AOT backend**. After the closed-world MLIR pipeline (`eco::closedWorldPipelineOptions()`,
`eco::runEcoToLLVMPipeline`, both 05's), a unit is cloned out of the frozen LLVM-dialect module by
EcoSplit's `cloneUnitModule` and lowered by `eco::lowerUnitModule`, which reuses the partition
worker of `runEcoBackend` (eco-tuned optimiser, pinned target) at the requested level. JIT and
AOT objects differ only in the **object flavour** (CGEN_103: the TLS access form
`EcoBackendJob::inlineTls`, and on macOS DWARF unwind, `dwarfUnwindAlways`) and the **lazy
flavour** (CGEN_106: each defined `n` renamed `__eco_body.n`, hidden declarations, the data unit).
AOT objects do not change by one byte (M33j). `JITInvokePacked`, the IR path and the `_mlir_`
wrappers are deleted.

**Relocations, corrected (05 Current state 5, spike 5).** The previous index said EcoSplit
partitions reference each other's data with `PC32`. That was wrong: EcoSplit's declarations have
Default visibility (`EcoSplit.cpp:669`, `:677`), so cross-partition references are
`R_X86_64_PLT32` calls and `R_X86_64_REX_GOTPCRELX` loads. Lazy units declare program symbols
**hidden**, so their data references are `R_X86_64_PC32` into the data unit, which RuntimeDyld
resolves directly across objects; calls stay `PLT32`, which RuntimeDyld stubs anyway (spike 4).
`PC32` needs every target within ±2 GiB, so all JIT memory comes from one code slab of at most
2 GiB (M19).

### Q4. Does the JIT interpret the eco dialect, or compile to machine code?

**It always compiles. There is no interpreter of the eco dialect** (`runtime/src/max` is the
Modular MAX loader).

- **Today:** on `EcoJIT::create` the whole module runs through the MLIR pipeline, is translated to
  one LLVM module, goes through `runEcoBackend` as the transformer, and is added to `LLJIT` as one
  materialisation unit. The first lookup compiles all of it, serially, before the first line of
  Elm runs.
- **In this series (05, U8):** parsing, verification and the whole-program MLIR pipeline stay up
  front; only the LLVM work is lazy. Before `main`, `eco-run` lowers and links the **data unit**,
  the units of `__eco_init_globals` and `eco_main`, and the **pinned units** (functions the
  resolver cannot serve). Every other unit is lowered and linked on a compile thread the first
  time one of its functions is called, while the mutator waits in the resolver. After `main`
  starts, idle compile threads **lower** likely units ahead of time (06) but **link** each one
  only on its first call. `--eager` (and macOS and Windows, M33c) lowers every unit before `main`
  on the same engine.

Measured on Bench (05 Current state 6 and 7): 8,129 functions, 661,759 ops, 4,115 address-taken
functions; at the provisional cap of 4,096 ops, 6,524 units, 656 of them with more than one
function, and 20 % of call sites stay inside a unit. A first call costs 4.3 ms in the spike (3.7 ms
lowering, 0.15 ms link); a tiny unit's code generation 0.66 ms at -O0 and 1.72 ms at -O2; a call
through a stub 0.24 ns more than a direct call. 05's compiler figures are UNVERIFIED: the
compiler's MLIR is not in the tree until a bootstrap.

### Q5. What can we build on top of LLVM, and what is already there?

**Already there:** stack-map capture, eco's own `.eh_frame` registration, packed wrappers, a
symbol table, an optimisation-level knob, EcoSplit's partition cloning. **Not there:** caching
(`ObjectCache.h` is included but unused), laziness, concurrency, profiling and debugger hooks.

Background: LLVM's "Building a JIT" tutorial, chapters 1-4, is in
`design_docs/llvm-docs/BuildingAJIT{1..4}.md`. Chapter 3's `CompileOnDemandLayer` works on IR and
is not what an object JIT can use.

What the LLVM in use (`/opt/llvm-mlir`, 24.0.0git) provides:

| facility | LLVM piece | what the series does |
|---|---|---|
| object caching | hand cached objects to the object layer | per-unit cache on either linker (13) |
| parallel compile | EcoSplit before the JIT | units lowered on compile threads (05); one stack map section per unit (04) |
| lazy compile | `LLLazyJIT`, `CompileOnDemandLayer` | **not usable: IR layers only.** `LazyObjectLinkingLayer` needs the ORC runtime, which this build does not ship. 05 builds its own: a stub block written as bytes, one slot per function, an assembly resolver, a unit scheduler |
| speculative compile | `IRSpeculationLayer` | IR only; the object-level speculator needs the ORC runtime. 06 builds its own: lower ahead on idle compile threads, link only on first call |
| tiered re-optimisation | `ReOptimizeLayer` | IR only. Re-lowering hot units onto the same slots is measured and designed by 14 for a later series; not built (U8) |
| perf profiling | JITLink `PerfSupportPlugin` (jitdump) | ELF only, JITLink only. RuntimeDyld's `PerfJITEventListener` is not built (`LLVM_USE_PERF=0`); a perf map file works with either linker (15) |
| debugger | GDB JIT interface; RuntimeDyld `createGDBRegistrationListener`; JITLink `DebuggerSupportPlugin` | function names only: eco emits no DWARF, and the MachO plugin needs DWARF; JITLink only in this series (15, M28, M30) |
| eh-frame registration | JITLink `EHFrameRegistrationPlugin` | **does not work with eco's libunwind on glibc**: it calls `__register_frame` once per section, and LLVM libunwind wants one FDE per call. 11 uses its own allocation actions |
| JIT'd TLS | `ELFNixPlatform` / `MachOPlatform` | need the ORC runtime, but only for TLS **defined in** JIT code. Host TLS, all eco needs, works through an object transform that rewrites GOTTPOFF to GOTPCREL with absolute symbols holding thread-pointer offsets (12) |
| out-of-process execution | `SimpleRemoteEPC` | rejected under D1 |

Facts that constrain JITLink (11, review 13):

- Both Linux LLVM builds, the dev image and the Alpine release image, have **assertions on**
  today. The user decided to rebuild them without (U4); 01's step 0 has edited the Dockerfiles,
  and every measured row carries `llvm_assertions` until the rebuild. macOS and Windows LLVM
  builds have assertions off.
- 11's spike 3, on the asserting LLVM: per unit, JITLink takes 0.68-0.85 x RuntimeDyld's time and
  about 19 KiB of stack per link. Linking 16k stubs as one object took 17.3 s; the stub block is
  bytes, so this no longer applies (05).
- JITLink links on the thread that calls `lookup`; 05 serialises links, one object per lookup.

**Summary:** the JIT works and is well tested as a test runner, but it is not a production engine:
RuntimeDyld, one serial module lowered whole before `main`, no cache, no tooling hooks, a slow GC
walk over many FDEs. JITLink is not a precondition for the features: the lazy engine, the cache,
the perf map and the crash report work on RuntimeDyld. JITLink brings jitdump, the gdb plugin and
inline TLS, at a link cost that 11 measures first.

Stale documents found on the way: the comment at `EcoSplit.h:75-80` (verified) and CGEN_083 say
the split needs -O above 0, but it runs at -O0 since PR 43 (05 amends CGEN_083);
`plans/jit-eh-frame-section-registration.md` (done) describes per-section `__register_frame`,
while the code registers per FDE.

---

## Part 2: decisions

### User decisions (2026-12-14)

- **D1: the JIT host is a dedicated `eco-run` binary in the bundle.**
  - `eco run` runs the front end in `eco` and writes the program's MLIR. It then replaces itself
    with `eco-run`, passing the MLIR, the level and the guest arguments. `eco-run` lowers the
    MLIR lazily, links it in memory, and runs it.
  - `eco-run` links the runtime, the JIT, the lowering (`EcoNativeDriverStatic`) and every runtime
    and kernel archive member a guest can call: 03's generated table references each export, so
    no archive is linked whole and nothing is exported (M16). This wording replaces the outline's
    "all kernel archives linked whole"; the intent, every kernel a native executable can link is
    available, is kept (open decision 1). `eco` itself gains no JIT and no extra kernels.
  - `eco-run` links the same malloc as `eco` in each build flavour (glibc malloc on glibc builds,
    jemalloc on static musl), because it does the same lowering work (M17, confirmed U5). This is
    a declared difference from a native user executable.
  - Cost: the bundle carries a second copy of MLIR/LLVM. 07 records the size, 15 the bundles.
  - Not adopted: re-executing `eco` itself (PR 33's `--jit-exec` hook), and an out-of-process
    executor over `SimpleRemoteEPC`.
- **D2: `eco run` defaults to dev mode.** It works like `eco make`: dev mode (`Config.devDefaults`,
  -O0, the `dev` cache folder) without `--optimize`, and optimized mode (-O2) with it. `--debug`
  keeps its meaning. Tests and benchmarks of `eco run` still pass `--optimize`, and dev mode gets
  its own coverage (`ECO_E2E_DEV_MODE=1` on the parity targets).
- **D3: no non-JIT fallback.** `eco run` is never implemented as "`eco make` to a temp file and
  exec". The parity reference is the executable `eco make` builds from the same source.

### Master rulings of the first review round that change scope or behaviour

The full list lives with the series' working notes; each sub-plan cites the ones it applies.

| ruling | effect | status |
|---|---|---|
| M5 | `eco run` writes a per-run hand-off file `eco-run-<Root>-<pid>.mlir`; `eco-run` reads it once and deletes it; files older than a day are removed | stands |
| M6 | under `eco-run`, `System.applicationPath` is the `eco-run` binary; a program cannot re-execute itself | stands |
| M8 | `full` gains a quick `eco-run` leg (about 140 programs, MLIR from the JIT suite, budget 2 minutes, 10); the whole-corpus parity run stays outside `full`; no test hooks or test variables in shipped code | confirmed (U6) |
| M9 | `eco run` always passes `--cache-dir=<stuff>/jit-cache`; `eco run --no-cache` also turns the unit cache off; `ECO_RUN_CACHE=0` turns it off | stands |
| M10 | `eco run` is quiet while compiling: no progress, no diagram, nothing of its own on stdout; one stderr line when packages are downloaded | confirmed (U7) |
| M16 | 03 lands before 07; no whole-archive kernels | stands; wording open (decision 1) |
| M17 | `eco-run`'s malloc is `eco`'s in each flavour | confirmed (U5) |
| M19 | all JIT memory comes from one reserved code slab (default 1.5 GiB, at most 2 GiB, `ECO_RUN_CODE_SLAB_MB`) | stands; holds the stub block, the data unit and every unit |
| M20, M27 | sub-plan 08: the GC stack walk steps JIT frames by frame record; a fatal backend check (statepoint functions need `"frame-pointer"="all"`); a differential check mode (`ECO_GC_WALK_CHECK=1`) | confirmed (U3) |
| M21, M28 | JITLink is adopted only if 11's measurement passes; otherwise the series ships on RuntimeDyld and 12 is dropped; tooling is linker-neutral, debugger registration JITLink-only | stands, measured on the LLVM without assertions (U4) |
| M24 | a crash report with Elm names for JIT frames is printed on stderr by default (`ECO_RUN_CRASH_REPORT=0` turns it off); every crash still ends by its signal | stands |
| M25 | `eco run` disabled on Windows | **reversed** by U2 |
| M26 | 14 measures only; nothing lazy or tiered is built | **superseded** by U8 (lazy is the engine) and U9 (speculation is built) |

### M31: the user's answers of 2026-12-15

| answer | decision | consequence |
|---|---|---|
| U1 | build tiering in this series | **superseded by U8** the same day: tiering is a later series |
| U2 | `eco run` is **enabled on Windows** | 09's CMake option `ECO_RUN_WINDOWS` defaults to ON; `eco-run.exe` ships in the Windows zip (15); unverified; the known defect (only the innermost JIT frame is walked, so a collection can miss roots) is stated wherever Windows is described; fixing it is outside the series |
| U3 | 08's reach into the GC confirmed | M27 stands |
| U4 | the LLVM images are rebuilt **without assertions** | 01 step 0 (Dockerfiles edited; the rebuild is the user's, on the host); every row carries the assertion mode, rows of different modes are never compared; 11 measures on the new LLVM; 15's release images use it |
| U5 | `eco-run`'s malloc = `eco`'s | M17 stands |
| U6 | quick `eco-run` leg in `full` | M8 stands |
| U7 | quiet `eco run` | M10 stands |

### M32: lazy lowering is the point of the JIT (U8)

The user: "The whole point of the JIT is that it does not lower and link the program before
running it. We want to amortize the cost of lowering the program to runtime, which means it MUST
be done lazily, on first contact with each function." Answers to the master's three questions:
(1) parsing, verification and the whole-program MLIR pipeline stay up front; only the LLVM work
is lazy. (2) The lazy unit is a function plus the callees certain to run with it (Julia's rule).
(3) Units are lowered at the requested level; tiering ("re-lower hot functions on the same
slots") is a later series. Consequence: 05 becomes the lazy engine and lands fifth; 01, 07, 11,
13 and 14 were rewritten, the others amended.

### M33: rulings of the lazy rewrite round

| ruling | rule | consequence |
|---|---|---|
| M33a | the lazy engine replaces the eager whole-program engine; "eager" is a mode of the lazy engine | one engine; `--eager` and `ECO_JIT_EAGER=1` are a control and the macOS/Windows mode |
| M33b | order with 05 fifth, 07 on 05's engine, 08 after 07 | replaced by M34's order (adds 06 after 05) |
| M33c | lazy by default on Linux x86-64 (glibc, static musl); eager on macOS arm64 until 05's Mac step passes; eager on Windows (no Win64 resolver) | `eco-run: lazy: off (platform)` under `--verbose`; 05's `lazyUnsupportedReason()` decides; speculation is off there |
| M33d | lowering never runs on the mutator's stack | the mutator parks in the resolver; compile threads have 8 MiB stacks (05) |
| M33e | no collection while the mutator is in the resolver | the resolver and what it waits for never allocate on the Elm heap; 05's audit (Design 10): collections run only on the mutator; compile threads hold no lock the mutator or a collector needs |
| M33f | publication order before any code can reach a unit | 3.1.5; units are never freed |
| M33g | a lowering or link failure after `main` prints one `eco-run: ` line and exits **125** | 3.3; a failed cache load is deleted and lowered afresh (replaces M4's "no in-process retry") |
| M33h | units are static and deterministic, computed up front from the post-pipeline module | cache keys stable across runs and edits (13); plan independent of level, mode, threads, cache and speculation (CGEN_106) |
| M33i | data is never lazy: every global is in the data unit, linked before `main` | lazy units only declare data |
| M33j | AOT is unchanged | 05's acceptance checks AOT objects hash-identical, open and closed world |
| M33k | speculation not built | **reversed** by U9 (06); tiering stays later |

### M34: speculation is built (U9), and the order

- **U9 (user):** "Build it, right after 05." Idle compile threads lower units likely to be called
  next; a unit is still linked and published only on its first call, while the mutator is parked
  (M33f, 04 and 08 unchanged). New sub-plan 06. 14 becomes tiering measurement and design only.
- **Order:** 01, 02, 03, 04, 05, 06, 07, 08, 09, 10, 11, 12, 13, 14, 15.
- On 05's questions: lazy stays the default; **no fault-injection variable** in the shipped binary
  (the late-failure control is a fixture, M35b); `--jit-threads` accepts 0..256, automatic default
  capped at 8 until 06's measurement; hidden declarations only in lazy units (M33j).
- 05's contract changes accepted: the stub block is bytes; the pipeline helpers are 05's; M33f is
  done by the engine with serialised, one-object links in every mode; one up-front missing-symbol
  check plus 03's per-unit check; `EcoRunner::Options {optLevel, jitThreads, eager}`; T-05
  evaluated by 07; late failures through the host's `lateFailure`; the unit log is 05's.
- 11's contract changes accepted: the instruction cache is coherent before the slots are stored;
  links serialised; `--eager` links one unit per lookup.

### M35: rulings of the reconciliation round

| ruling | rule | consequence |
|---|---|---|
| M35a | 01 owns every numeric rule (B-07, T-05, LZ-S, LZ-L, R-12; SP-1..SP-4 defined by 06, computed by 01's `compare.py`) | 05 must pass LZ-S on Bench; LZ-L is recorded by 05 and **gated in 06**; 07 cites B-07 from 01 |
| M35b | the late-failure fixture is 05's `test/codegen/jit_lazy_late_failure.mlir` | 07 and 10 reuse it; no fault-injection variable anywhere |
| M35c | on a late failure the ready file is rewritten to `failed\n`, and deleted only if the rewrite fails | 10 treats "125 and no file holding exactly `ready\n`" as `eco-run`'s failure |
| M35d | `ECO_JIT_UNIT_MAX_OPS=0` is the canonical "one function per unit" (1 gives the same plan) | 10's smallest-unit leg, 15's documentation |
| M35e | 03 creates the third symbol group `kEngineSymbols` empty; 05 fills it (`JitEngineSymbols.cpp`) | the resolver symbols resolve like any table symbol |
| M35f | `--jit-threads` 0..256 (`kMaxJitThreads`); automatic default capped by `kDefaultJitThreadsCap` = 8 | raised only by 06's SP-2 |
| M35g | 05 verifies its exit premise; `eco_set_before_exit_hook` is 06's name | 06 adds the hook (`RuntimeExports`) and cancels speculative jobs before `exit` |
| M35h | `CompileThreadHooks` keep 15's shape; 06 reads `currentLoweringReason()` | no hook signature change for speculation |
| M35i | `ecoc -jit-arg` and 01's `ecoc-lazy`/`ecoc-eager` engines stay as developer tools | 05 and 06 measure Bench through `ecoc` before 07 exists |
| M35j | no stub cache kind: the stub block is rebuilt each run (35 ms at 60,000 functions, 05) | 13 caches code units and the data unit |
| M35k | 05 owns the listener interface and the resolver's frame record | 11 implements the interface on JITLink; 15 only verifies |
| M35l | 14 measures tiering only (R-14A-dev, R-14A-opt); its speculation rule and appendix moved to 06 | 01's R-14a withdrawn; R-14b kept as information for 14 |
| M35m | 01 reserves the report rows of 07, 01 and 06, all prefixed `eco-run: ` | 21 rows (3.2) |
| M35n | 10's legs: lazy (quick), `--eager`, `ECO_JIT_UNIT_MAX_OPS=0` with `ECO_GC_WALK_CHECK=1`, `--speculate=off`, `--speculate=plan`, `ECO_JIT_EAGER=1 build/test/test`, the late-failure fixture lazy and eager | 10's Design |
| M35o | row 08 depends on 02, 04, 05, 07; row 14 on 01, 07, 05, 08, 06; row 06 on 01, 05 | Part 4 |
| M35p | debugger registration default under lazy: 15's proposal, provisionally | confirmed by the user (U12) |
| M35q | the NativeDriver `tuple3` mask bug found by 09 is a code bug outside the series | "Outside the series" (Part 4) |
| M35r | SP rules on the compiler are computed by 01's `compare.py rules --sp-*`; SP-1's long probe on the compiler is `compiler/self` only; on Bench SP-1 (a) compares the check column, never raw stdout | 07 step 5.1 |
| M35s | 06: implement `plan` first (`refs` only as a measured step-10 experiment); a speculative failure is never fatal (lowered again on demand; a fatal LLVM error parks the thread); threads from `Elm::gc::availableCpus()`; jobs bounded by memory; gate LZ-L on `bench/ep1`, `bench/bt`, `bench/ep` | 06's Design and Acceptance |

### M36: the user's answers to the open decisions (2026-12-15)

| id | decision | consequence |
|---|---|---|
| U10 | speculation **on by default** (`plan` in lazy mode) | open decision 15 answered; 06's `kDefaultSpeculatePolicy` is `plan`; `--speculate=off` and `ECO_RUN_SPECULATE=off` turn it off |
| U11 | absorbed speculative fatal errors stay **silent** apart from the unit log, the `specFatal` count and the `--verbose` line | open decision 16 answered; the unit is lowered again on demand, where a real failure is reported (exit 125) |
| U12 | debugger registration under lazy: automatic only when `eco-run` starts under a debugger, plus `ECO_RUN_DEBUGGER=1` | open decision 12 answered; 15's proposal is no longer provisional (M35p) |
| U13 | platforms as M33c: lazy on Linux x86-64; eager on macOS arm64 until 05's Mac step passes; eager on Windows | confirms the master's ruling |
| U14 | no thread-count variable for `eco run` users for now | open decision 19 answered: `eco run` users get the automatic count; `eco-run --jit-threads` stays the only control |
| - | deferred by the user ("decide later") | open decisions 9, 11, 13, 17, 18, 20 and 21 stay open with their recommendations |

---

## Part 3: architecture and shared contracts

These hold for the whole series. A sub-plan that needs to change one says so in its own "Contract
changes" section, and this file is updated in the same change.

### 3.1 Process model and the lazy engine

```
eco run src/Main.elm [flags] [-- program-arg ...]
  eco (front end, Elm)  builds as eco make does (dev mode unless --optimize); writes the MLIR as
                        bytecode to <stuff>/build/eco-run-<Root>-<pid>.mlir; removes this root's
                        hand-off files older than one day; prints nothing on stdout
  eco                   replaces itself with eco-run, keeping its pid:
                          Linux    execv
                          macOS    posix_spawn with POSIX_SPAWN_SETEXEC | CLOEXEC_DEFAULT
                          Windows  spawn, wait, exit with the child's status (ECO_RUN_WINDOWS=ON)
  eco-run               reads the MLIR into private memory once and deletes the file; parses,
                        verifies and runs the MLIR pipeline; writes the stub block; links the
                        data unit and the start-up units; starts the runtime and runs the guest's
                        main on a 64 MiB thread; lowers every other unit on its first call on
                        compile threads; exits with the guest's exit code
```

- **One process.** On POSIX `eco` does not stay alive beside the guest. Signals, the terminal,
  stdin/stdout and the exit status are those of one process, as for a native executable. The
  environment, working directory and descriptors 0-2 pass on; every other descriptor is
  close-on-exec (09 fixes the two runtime logs that were not). No `atexit` handler of `eco` runs.
- **Signal state at the hand-over** (09, SYS_010 `ExecHandOver`). Before the exec `eco` flushes
  its streams, empties the calling thread's signal mask and sets SIGPIPE to `SIG_DFL`. Inherited
  dispositions (an ignored SIGINT from `nohup`) pass on. `eco-run`'s first call,
  `eco::initProgramProcess()`, ignores SIGPIPE again, exactly as a native executable does.
- **The hand-off file** (M5). The pid in its name keeps concurrent runs of one root apart. If
  `eco-run` cannot be found or started, the file stays and `eco` prints its path in the
  `CANNOT RUN` report.
- **Environment.** Every `ECO_*` variable reaches `eco-run` and the guest. Heap, GC and backend
  variables also configure `eco` itself, which runs first; a value the runtime rejects stops `eco`
  before `eco-run` exists (documented, 09).
- **Windows** (U2). `eco run` builds and starts `eco-run.exe` through 09's spawn-wait-exit
  launcher; `eco-run` runs eager there (M33c). Known defect: no unwind data is registered for JIT
  code on Windows, so a GC walk sees only the innermost JIT frame and a program can corrupt its
  heap under collection. With `ECO_RUN_WINDOWS=OFF` `eco run` prints
  `eco run is not supported on Windows yet` and exits 1 before building. Unverified.
- **`eco-run` is also a tool.** `eco-run program.mlir -- args` runs any whole-program eco MLIR file
  (text or bytecode). The test harnesses use it this way (07, 10).
- **Nothing is ever freed** (M4, M33f): the engine, the frozen LLVM-dialect module and every
  linked unit live until the process ends, so JIT code stays valid through `exit`, `atexit`
  handlers and static destructors.

The engine (05; speculation 06) is specified in 3.1.1-3.1.8. `eco-run`, `EcoRunner` and
`ecoc -emit=jit` all load programs through 05's `eco::jit::loadProgram`.

#### 3.1.1 Up front, before the guest's `main` (05 Design 2)

1. Parse and verify the MLIR.
2. Run the MLIR pipeline with the executable's closed-world options
   (`runEcoToLLVMPipeline(closedWorldPipelineOptions())`: reachability, capacity hoisting, GC-free
   propagation, unchanged).
3. `compactCalls`. The LLVM-dialect module is **frozen** from here on and stays alive, read-only,
   for the whole run.
4. `buildUnitPlan` and `buildSplitFacts` (3.1.3).
5. `EcoJIT::create` with the code slab; `registerRuntimeSymbols`; the up-front missing-symbol
   check `expectExternalNames(externalDeclarationNames(module))`, so a missing kernel is reported
   before `main`.
6. Write the **stub block** as bytes into the slab (3.1.4). Its symbols `n` and `__eco_slot.n` are
   ORC absolute symbols. It is announced once to the object listeners as `<eco stub object>`
   (`EcoJIT::announceObject`); it is never linked.
7. Link the **data unit** first (every global definition, M33i; units reference it by `PC32`),
   then lower and link, in parallel on the compile threads, the start-up units (those of
   `__eco_init_globals` and `eco_main`) and the **pinned units**. In eager mode, every unit.
8. Return the `LinkedProgram`: `entry` and `initGlobals` are stubs; 02's `installStackMap` hook
   calls `stackMapsComplete()` (a ready check plus a serialising instruction) on the mutator.

A pinned unit holds a function the resolver cannot serve: a non-C calling convention, vector or
`x86_fp80` parameters, or a `swift`, `inalloca` or `preallocated` attribute (05). Pinned units are
published before `main`.

#### 3.1.2 On the first call to a function

The caller calls the function's public symbol `n`, which is its **stub**: one indirect jump
through its **slot** `__eco_slot.n`, with no frame, no call and no stack-map record. While the unit
is not published, the slot holds the function's **lazy entry** `__eco_lazy.n`, which loads the
function index and jumps to the **resolver** `__eco_jit_resolver` (host assembly with a frame
record and CFI). The resolver saves every argument register and calls
`extern "C" void *eco_jit_resolve(uint32_t)` on the mutator, which hands the unit to the compile
threads and blocks (M33d, M33e). When the unit is published the resolver runs `cpuid` (x86-64) or
`isb` (arm64), restores the registers and jumps to `__eco_body.n`. Every later call through the
stub costs one indirect jump; calls inside a unit go directly to the bodies.

#### 3.1.3 The unit plan (05 Design 5, M33h)

- A unit is a **head** plus the callees certain to run with it: callees of calls on the
  post-dominator chain from the entry, and in loops entered from it (Julia's rule), visited
  breadth-first, minus functions already placed, up to `ECO_JIT_UNIT_MAX_OPS` ops.
- Default cap `kDefaultUnitMaxOps` = 4096, provisional; 05's step 13.4 sets it. 0 (canonical,
  M35d) or 1 gives one function per unit.
- Heads are taken in a fixed order: a depth-first walk from `__eco_init_globals`, then `main`,
  then the remaining functions by name. The plan is deterministic and independent of the level,
  `--eager`, the thread count, the cache and speculation (CGEN_106).
- Import copies (`$cap` and leaf copies) are made per unit, as EcoSplit makes them per partition,
  under the same attribute fact check (`GcLeafLedger::check`).

#### 3.1.4 The stub block (05 Design 7)

| part | protection | content |
|---|---|---|
| stubs | `r-x` | x86-64: per function `ff 25 <disp32> cc cc` (8 bytes), then the lazy entries `mov $i, %r11d; jmp *<resolver cell>` (16 bytes each) |
| unwind | `r--` | one CIE and one FDE (56 bytes) saying "the frame is the caller's call frame", registered with `__register_frame` |
| slots | `rw-` | the resolver cell, then one 8-byte slot per function |

The arm64 layout is written but used on macOS only after 05's Mac step (M33c). The block is
written as bytes and never linked: for 60,000 functions, the rejected alternative (assemble the
stubs with `llvm-mc` and link them as an object) cost 0.38 s plus 500 ms to link, against 35 ms
for bytes plus absolute symbols (05 Current state 6).

#### 3.1.5 Link and publish (05 Design 9, M33f)

`EcoJIT::linkObject(buffer, anchors) -> Expected<JitObject>` is called with `linkMutex_` held:
**links are serialised, one object per lookup**, in every mode and on both linkers. The slab's free
space is checked before the link, because RuntimeDyld aborts on a full slab. Each link has its own
ORC `ResourceTracker`, removed on failure, and the session's errors are appended to the error
text. `LazyEngine::linkAndPublish` then runs, in this order:

1. the per-unit symbol check (03's `checkUnitSymbols`) and `GcLeafLedger::check`;
2. `linkObject` (on failure: `LinkLeftNoTrace` when nothing stayed linked, 13);
3. after relocation, in any order among themselves: the stack-map section added
   (`addSection(..., Ownership::Borrow, ...)`, 04), the unwind data registered, the object
   listeners called (15's tooling), the instruction cache made coherent;
4. commit; the unit's initialisers; the unit log's code rows;
5. **one release store per slot** of the unit's functions;
6. the unit marked `Published` and the waiting mutator released (`notify_all`).

Units are never freed; there is no removal event.

#### 3.1.6 Threads (05 Design 12, 06)

- **The mutator** runs all Elm code and enters the resolver; it never lowers.
- **Compile threads:** `--jit-threads=<n>`, 0..256; 0 is automatic,
  `min(Elm::gc::availableCpus(), kDefaultJitThreadsCap)`, with the cap 8 until 06's SP-2 sets it.
  8 MiB stacks. Start-up and eager units are spread over all of them.
- **Speculation (06)**, lazy mode after `main` only: thread 0 does demand and publish work only;
  threads 1..S, S = min(T - 1, availableCpus - 1), lower units ahead at nice 10. Policy `plan`
  (unit-plan order from `main`) is the provisional default (`kDefaultSpeculatePolicy`); `off`
  turns it off; `refs` exists only if 06's step-10 experiment is kept by SP-1. A speculatively
  lowered unit is **held** (`UnitState::Held`), never linked ahead: on its first call thread 0
  links it while the mutator is parked. Budgets (06, provisional): held objects 256 MiB
  (`kDefaultSpeculationHeldBytes`), no new job below 1 GiB of available memory
  (`kSpeculationMemoryFloor`), 256 MiB assumed per job (`kSpeculativeJobBytes`).
- Speculation is off in eager mode, with one compile thread, and on macOS and Windows.
- At exit, `eco_run_before_exit_hook` (06, `RuntimeExports`) runs `finishForExit`, which cancels
  speculative jobs at their cancellation points before `exit` proceeds.
- 13's cache writer is detached and never delays the guest's start or the exit.

#### 3.1.7 Failures (05, 06, 07)

- **Before `main`:** any failure is reported as a line starting `eco-run: ` and ends with 125
  (3.3).
- **After `main`, on demand (M33g):** the engine calls the host's `lateFailure`, or by default
  prints `<fatalPrefix>cannot lower or link <function>: <error>`, flushes stdio and calls
  `_Exit(125)`. Under `eco-run` the line is `eco-run: cannot lower or link <function>: <error>`
  and the ready file is rewritten to `failed\n` (M35c). `_Exit` and not `exit`: `atexit` handlers
  could collect while the mutator is parked (M33e).
- **Speculative jobs (06, M35s):** a recoverable failure (an `llvm::Error`, a diagnostic, a full
  slab) is never reported; the unit is lowered again on demand, and only that demand failure is
  a 125. An LLVM fatal error on a speculative job is absorbed by `absorbSpeculativeFatal`, which
  marks the unit and parks the thread for ever. No compile thread ever calls `exit`. Diagnostics
  of a held unit are buffered and printed only when it is published.
- **Cache (13):** an entry that fails to load is deleted and the unit lowered afresh; 125 only if
  the fresh object fails too.
- An LLVM assertion (assertion-enabled builds only, U4) still ends by `SIGABRT`.

#### 3.1.8 Memory

The frozen LLVM-dialect module and every linked unit stay in memory for the run. One code slab
(M19): default 1536 MiB, at most 2048 MiB, `ECO_RUN_CODE_SLAB_MB`. Bars: eager peak RSS at most
1.3 x `eco-boot-native`'s lowering peak at the same level and threads (05 acceptance 8); peak RSS
with speculation at most 1.10 x eager (06). For scale (05 Current state 7): Bench's AOT lowering
at -O0 peaks at 395 MB on one worker and 991 MB on all workers. 07 records `eco-run`'s RSS on the
compiler, lazy and `--eager`.

### 3.2 The `eco-run` command line

From 07 ("Command line"). A hand parser, not `llvm::cl`.

```
eco-run [options] <program.mlir> [-- guest-arg ...]

  -O0 | -O1 | -O2 | -O3     level of every unit (default 2)
  --jit-threads=<n>         compile threads, 0..256; 0 automatic (default 0)
  --eager                   lower and link every unit before main (also ECO_JIT_EAGER=1)
  --speculate=<p>           off | plan (refs only while 06's experiment exists); default 06's
                            (ECO_RUN_SPECULATE, then kDefaultSpeculatePolicy)
  --program-name=<s>        the guest's argv[0] (default: the input path's stem)
  --cache-dir=<dir>         use the unit cache in <dir> (accepted from 07, effective from 13)
  --no-cache                no unit cache (accepted from 07, effective from 13)
  --delete-input            delete <program.mlir> right after it has been read
  --ready-file=<path>       write "ready\n" there as the last thing before the guest's main
  --report-lowering         the lowering report on stderr at exit (also ECO_RUN_REPORT_LOWERING=1)
  --verbose                 progress lines "eco-run: ..." on stderr
  --version                 "eco-run <version>" and the LLVM version, exit 0
  --help, -h                usage, exit 0
```

Rules:

1. The first `--` ends option parsing. Everything after it belongs to the guest, verbatim,
   including later `--` and arguments that start with `-`. The guest's argv is
   `[program-name, guest-arg ...]`.
2. Before `--`, exactly one non-option argument: the MLIR path. The path `-` is refused (stdin
   belongs to the guest).
3. Values only as `--name=value`. A repeated option: the last occurrence wins; `--cache-dir` and
   `--no-cache` override each other the same way.
4. No default cache directory in `eco-run` (M9). There are no partition, tier or lazy options: the
   eager draft's `--split` and `--parallel-opt` are rejected as unknown options (07 case
   `removed-options`). A usage error exits 125 with a `try 'eco-run --help'` line.
5. Without `--verbose` or a report, `eco-run` writes nothing of its own on stdout or stderr.

`--verbose` lines (07, 06): `eco-run: lazy: on`, or `eco-run: lazy: off (<reason>)` with reason
`--eager`, `ECO_JIT_EAGER=1` or `platform`; `eco-run: speculate: <policy>`, or
`eco-run: speculate: off (<reason>)` with reason `platform`, `eager` or `one compile thread`;
`eco-run: pinned units: <k>`; `eco-run: guest main after <ms> ms`; `eco-run: prepared`. 11 adds
`eco-run: JIT linker: <rtdyld|jitlink>` (GO only); 15 adds
`eco-run: JIT code slab: <used> of <size> bytes, <k> stack map sections` if no earlier plan prints
a slab line.

**What `eco run` passes** (09): `-O<n> --program-name=<.elm path as typed>
(--cache-dir=<stuff>/jit-cache | --no-cache) --delete-input <absolute mlir> -- <guest args>`, and
nothing else. `--jit-threads`, `--eager` and `--speculate` are never passed; `ECO_JIT_EAGER`,
`ECO_RUN_SPECULATE` and `ECO_JIT_UNIT_MAX_OPS` reach `eco-run` through the environment. `eco run`
still accepts its `--split-codegen` and `--parallel-opt` settings and ignores them (09).

**The lowering report** (M12; 01 owns the contract, 07 prints it). An `eco::LoweringStats` table
printed at exit (not before `main`) on stderr, title `eco-run lowering stats`, so
`ECO_LOWERING_STATS_CSV` writes CSV. Reserved top-level phases, exact spelling:
`MLIR parse + verify`, `MLIR lowering pipeline`, `JIT unit plan` (optional), `JIT link + load`
(linking, relocation, symbol resolution, eh-frame and stack-map registration, cache load),
`Runtime start`. Every other top-level phase is backend work; engine detail goes in sub-phases.
The 21 summary rows, all prefixed `eco-run: ` and kept out of the percentage base (M35m):

| owner | rows |
|---|---|
| 07 (10) | `process start to guest main`, `process start to exit report`, `functions`, `units`, `units lowered before main`, `functions lowered before main`, `units lowered after main`, `functions lowered after main`, `lazy pauses`, `longest lazy pause` |
| 01 (6) | `ops`, `ops lowered before main`, `ops lowered after main`, `lazy pauses before main`, `compile threads`, `lazy` |
| 06 (5) | `speculation`, `speculative units lowered`, `speculative units used`, `speculative units unused`, `speculation exit wait` |

No report is printed after a mid-run 125 (07).

### 3.3 Exit statuses and the ready file

| situation | status | stderr |
|---|---|---|
| the guest ran | the guest's exit code (`eco_get_exit_code()`, or its own `exit(n)`) | the guest's |
| a crash signal, in the guest or in `eco-run`, before or after the guest started (M24) | killed by that signal, as a native executable would be | from 15 on, a crash report first |
| an LLVM assertion failure (assertion-enabled LLVM only, U4) | killed by `SIGABRT` | LLVM's assertion text |
| a failure `eco-run` detects before the guest's `main`: bad arguments, invalid heap configuration, unreadable or invalid MLIR, a pipeline or lowering error, an LLVM fatal error or bad-alloc report, symbols missing from the table (named, by the up-front check), a failed link or initialiser, a malformed stack map, an unwritable ready file, the code slab exhausted (M19) | **125** | one line starting `eco-run: ` |
| a unit fails to lower or link **after** `main` started, on demand (M33g), including an LLVM fatal error or bad-alloc report on a demand job | **125**, by `_Exit` after flushing stdio; ready file rewritten to `failed\n` (deleted only if the rewrite fails, M35c) | `eco-run: cannot lower or link <function>: <error>` |
| a speculative job fails (06) | nothing: the unit is lowered again on its first call; only that failure is a 125 | nothing (the unit log records it) |
| a cache entry fails to load (13) | nothing: the entry is deleted and the unit lowered afresh; 125 only if the fresh object fails | as above |
| `eco` failed: a compile error, no `main`, a refused `Debug`, a bad setting, `eco-run` not found or not startable | 1, from `eco`, before any `eco-run` process exists | `eco`'s usual report (`CANNOT RUN` names the hand-off file) |

125 is only for failures `eco-run` detects (SYS_009 `EcoRunHostContract`). A guest that exits 125
is told apart by the ready file (10): it holds exactly `ready\n` only if the guest's `main` was
reached and no late failure followed. After `installExitStatistics()` (stats builds), a 125 from a
`runProgram` status also prints the GC statistics; earlier 125s print none.

### 3.4 Finding `eco-run`

From 09 (header `runtime/src/platform/EcoRunLaunch.hpp`), in this order:

1. `ECO_RUN`, when set and non-empty: that path if it is an executable regular file, otherwise an
   error naming the value. There is no fall-through. Empty counts as unset.
2. `eco-run` beside the running `eco` executable (`eco-run.exe` on Windows).
3. The build-tree path `eco::config::ecoRunBuildPath`
   (`build/runtime/src/codegen/eco-run`), **only when `eco` itself lies inside that build tree**
   (`ecoBuildTreeRoot`). An installed `eco` never execs a path baked in on the build machine.

Not found is an `eco` error that lists the three places and why each was not used.

### 3.5 Names fixed across the series

Each name below appears in its owner's plan, which is authoritative for its signature. Rows were
checked against the owners' texts on 2026-12-15; for names owned by 06, 06's text is final.

**Binaries, files, libraries and targets**

| thing | name | owner |
|---|---|---|
| benchmark history | `local-dev/bench-run-history/` with `bin/startup.py`, `bin/peak.sh`, `bin/tls-selfbuild.sh`, `bin/compare.py` (`rules`, `predict`, `pauses`, `startup`, `peak`), `bin/jit-core.txt`, `bin/llvm-assertions.sh`, `bin/tree-hash.sh` | 01 |
| shared start sequence | `runtime/src/platform/ProgramStart.{hpp,cpp}` | 02 |
| host binary and CMake target (in ALL) | `eco-run`, built at `build/runtime/src/codegen/eco-run` | 07 |
| its `main`; its CMake recipe | `runtime/src/jit/eco_run_main.cpp`; `runtime/src/jit/EcoRun.cmake` | 07 |
| driver library (LLVM-free header) | `runtime/src/jit/EcoRunDriver.{h,cpp}`, CMake `EcoRunDriver` | 07 |
| musl allocator link function | `cmake/EcoMuslAllocator.cmake`, `eco_link_musl_memfuncs_and_allocator(target)` | 07 |
| `eco-run` contract tests | `test/eco-run/run-eco-run-tests.sh`, target `run-eco-run-tests` (in `full`) | 07 |
| JIT symbol table | CMake `EcoJitSymbols` (`runtime/src/jit/symbols/`), generator `cmake/EcoGenJitSymbols.cmake`, `runtime/src/codegen/JitSymbolTable.h`, hand list `runtime/src/codegen/JitLibcSymbols.cpp`; engine group `runtime/src/jit/JitEngineSymbols.cpp` (created empty by 03, filled by 05) | 03 |
| libcall probe; host check | `eco-jit-libcall-probe` (`LibcallProbe.cpp`); target `check-jit-symbols` (run by `check` and `full`) | 03 |
| launcher | `runtime/src/platform/EcoRunLaunch.hpp`; C ABI body `runtime/src/codegen/EcoRunLaunch.cpp` | 09 |
| new Elm module | `compiler/src/Terminal/Run.elm` | 09 |
| CLI test targets | `run-eco-run-front-tests` (in `full`), `run-eco-run-cli-tests` (run by `bootstrap`) | 09 |
| parity targets | `run-jit-run-e2e-quick` (in `full`), `run-jit-run-e2e` (Gate B2), `run-jit-run-e2e-gc`, `run-eco-run-process-tests`, `run-eco-run-controls` (`--spec-cases`), `run-eco-run-census` | 10 |
| parity files | `test/eco-run-quick.txt` (from `test/scripts/eco-run-kernel-families.py`), `test/support/heap-tiny-nursery.json`, the control wrapper `eco-run-late-failure.sh`; leg tags `eager`, `units0`, `spec-off`, `spec-plan` | 10 |
| unit plan | `runtime/src/codegen/EcoUnitPlan.{h,cpp}` | 05 |
| unit lowering; object flavour | `runtime/src/codegen/EcoUnitLowering.{h,cpp}`; `runtime/src/codegen/EcoObjectLowering.h` | 05 |
| code slab; stub block; resolver | `runtime/src/jit/CodeSlab.{h,cpp}`; `runtime/src/jit/EcoStubBlock.{h,cpp}`; `runtime/src/jit/EcoJitResolver.cpp` | 05 |
| scheduler; engine | `runtime/src/jit/EcoUnitScheduler.{h,cpp}`; `runtime/src/jit/EcoLazyEngine.{h,cpp}` | 05 |
| program loader | `runtime/src/jit/EcoProgramLoader.{h,cpp}`, CMake `EcoProgramLoader` | 05 |
| linker-neutral JIT types | `runtime/src/jit/EcoJITTypes.h` | 05 (11 implements on JITLink) |
| dump tool; race test | `eco-native-lower-check` (`EXCLUDE_FROM_ALL`, dumps unit and data objects and the stub block); target `jit-scheduler-tsan` | 05 |
| late-failure fixture; RUN harness | `test/codegen/jit_lazy_late_failure.mlir`; `not --status=<n>` | 05 |
| speculation | `runtime/src/jit/EcoSpeculation.{h,cpp}`; fixtures `test/codegen/jit_spec_failure_called.mlir`, `jit_spec_failure_uncalled.mlir` | 06 |
| linker selection | `runtime/src/jit/EcoJITLink.{h,cpp}` (GO only) | 11 |
| link benchmark tool | `eco-jit-link-bench` (`EXCLUDE_FROM_ALL`, not shipped) | 11 |
| TLS names; host offsets | `runtime/src/codegen/EcoTlsSymbols.h`; `runtime/src/jit/EcoJitTls.h` | 12 |
| unit cache | `runtime/src/jit/EcoUnitCache.h`, `EcoUnitDigest.{h,cpp}`, `EcoUnitLoweringKey.{h,cpp}`, `EcoRunCache.{h,cpp}` (CMake `EcoRunCache`), `EcoRunCacheEnv.def`, `EcoRunBuildId.{h,cpp}` | 13 |
| cache tests and tool | `test/jit/EcoRunCacheTest.cpp` (`run-eco-run-cache-test`), `test/jit/EcoUnitDigestTest.cpp` (`run-eco-unit-digest-test`), `test/eco-run/run_cache_test.py`, `test/scripts/check-run-cache-env.py`, `eco-run-cache-tool` | 13 |
| tiering measurement | `local-dev/bench-run-history/bin/r14.py`, `bin/r14_selftest.py`, sessions `r14/<machine>/` | 14 |
| private unwinder | `cmake/EcoPrivateUnwind.cmake`, INTERFACE target `eco::private_unwind` | 08 |
| tooling and crash report | `runtime/src/jit/{JitTooling,JitCodeMap,JitCrashReport,JitDebugRegistration}.{h,cpp}` (`JitDebugRegistration` JITLink only), library `EcoRunCrashReport` | 15 |
| one version string; bundle sizes | `cmake/EcoVersion.cmake`; `test/scripts/report-bundle-sizes.sh` | 15 |
| user page | `docs/eco-run.md` | 15 |

**C++ and Elm interfaces**

| thing | name | owner |
|---|---|---|
| start sequence | `eco::runProgram(const eco::ProgramHooks &) -> eco::ProgramResult`; `eco::ProgramHooks` (`registerKernelGcRoots`, `installStackMap`, `initGlobals`, `registerEffectManagers`, `beforeMain`, `callMain`, `afterMain`, `newThread`, `honourExitMajorGc`, `context`); `eco::ProgramStatus`; `eco::kProgramStackSize` | 02 |
| process setup, in two parts (M7) | `eco::initProgramProcess()`; `eco::installExitStatistics()` | 02 |
| guest argv | `extern "C" void eco_set_guest_argv(int argc, const char *const *argv)` (copies); `eco::guestArgv` | 02 |
| EcoRunner on the 64 MiB thread | `EcoRunner::Options::programThread` (default false) | 02 |
| driver | namespace `eco::run`: `Options` (`jitThreads`, `eager`, `eagerFromEnvironment`, `speculate`, ...), `Command`, `parseCommandLine`, `usageText`, `versionText`, `EagerReason`, `eagerReason`, `lazyVerifiedHere`, `PreparedProgram`, `prepareProgram`, `runPreparedProgram`, `runTool`, `kHostFailureStatus` (125); internal `HostState`, `reportPrepareError`, `finishRun`, `failUnit`, `markReadyFileFailed`, `fatalLlvmError` | 07 |
| report helpers | `eco::LoweringStats::processEpoch()`, `print(os, title)`, `recordTotal` | 07 |
| symbol registration | `eco::registerRuntimeSymbols(eco::EcoJIT &)`, `eco::runtimeSymbolNames()`, `eco::jit::kArchiveSymbols`, `kLibcSymbols`, `kEngineSymbols`/`kEngineSymbolCount` | 03 |
| external names | `eco::externalDeclarationNames(mlir::Operation *)` (`EcoJIT.h`); `eco::collectExternalNames` (`JitExternalNames.h`) | 03 |
| engine initialisation and errors | `EcoJIT::initialize() -> llvm::Error`; `EcoJIT::echoSessionErrors(prefix, os)` (debugging only; `eco-run` never calls it); no process search | 03 |
| CLI | `Terminal.Main` command `run`; `Terminal.splitAtSeparator`, `wantsHelp`; `Make.Output` gains `Run (List String)`; `Reporting.quiet` (style `Quiet`); `RegistryPolicy` gains `NormalQuiet`; `Exit.MakeRunNoMain`, `MakeCannotRun` | 09 |
| kernel entries | `Eco.NativeDriver.runJit : Settings -> Launch -> Task String Never`, `Launch`, `Cache = CacheIn String \| NoCache`, `processId : Task Never Int`, `runSupported : Task String ()` (its JS twin succeeds on every platform) | 09 |
| C ABI and launcher | `eco_native_run_jit(...)` (with `cacheDir`; weak stub returning -1 in `eco_native_stub.cpp`); `eco::platform::locateEcoRun`, `ecoRunArgv`, `staleHandOffFiles`, `replaceProcess`, `runUnsupportedReason`, `runUnsupportedHere`, `kRunUnsupportedOnWindows`; `ecoRunBuildPath`, `ecoBuildTreeRoot` in `EcoBootConfig.h` | 09 |
| harness runner flags | `aot-e2e-runner --engine=aot\|eco-run\|parity`, `--mlir-from=compile\|jit`, `--eco-run=<path>`, `--eco-run-flag=<flag>`; directives `-- PARITY:` and `-- PARITY-MASK:` | 10 |
| multi-section stack map | `Elm::StackMap::addSection(data, size, Ownership::Copy\|Borrow, loadBase, error) -> SectionId` (0 on failure), `removeSection`, `removeSections(ids, count)`, `numSections`, `verifySections` | 04 |
| lazy symbols | `n` (stub), `__eco_body.n` (body), `__eco_slot.n` (slot), `__eco_lazy.n` (lazy entry, tooling name), `__eco_jit_resolver` and `__eco_jit_resolver_end`, `extern "C" void *eco_jit_resolve(uint32_t)`, the announced object `<eco stub object>`; program entry `eco_main` (`int64_t eco_main(void)`) | 05 |
| unit plan | `eco::UnitPlan`, `ProgramIndex`, `IndexedFunction`, `buildUnitPlan`, `unitMaxOpsFromEnvironment`, `kDefaultUnitMaxOps` | 05 |
| unit extraction | `EcoSplit.h`: `eco::SplitFacts`, `buildSplitFacts`, `UnitModuleSpec`, `cloneUnitModule` | 05 |
| unit lowering | `eco::UnitRequest`, `lowerUnitModule` (06 adds its `cancel` parameter and `LoweringCancelled`), `LoweredUnit`, `GcLeafLedger`, `unitCodegenOptions()` | 05 |
| object flavour | `eco::ObjectFlavour { Linker, Jit }`, `ObjectLoweringOptions`, `LoweringStage`, `LoweringError`; `EcoBackendJob::{inlineTls, objectBuffer, lazyUnit}` (06 adds `cancel`), `EcoObjectCodegenOptions::dwarfUnwindAlways` | 05 |
| pipeline helpers | `eco::closedWorldPipelineOptions()`, `eco::runEcoToLLVMPipeline(...)` in `EcoPipeline.h` | 05 |
| slab, stubs | `eco::jit::CodeSlab`, `eco::jit::StubBlock` | 05 |
| scheduler | `eco::jit::UnitScheduler`, `UnitState`, `WorkKind`, `LazyTotals`, `kDefaultJitThreadsCap` (8), `kMaxJitThreads` (256) | 05 |
| engine | `eco::jit::LazyEngine` (`buildUnitModule`, `buildDataUnitModule`, `linkAndPublish`, `stackMapsComplete`, `finishForExit`, `jit()`), `LazyEngineOptions`, `LateFailure`, `currentLoweringFunction()`; `LinkLeftNoTrace` (13's name) | 05 |
| loader | `eco::jit::loadProgram`, `LoadOptions` (`optLevel`, `jitThreads`, `eager`, `closedWorld`, `lateFailure`, `compileThreadHooks`, `unitCache`, ...), `LinkedProgram` (`engine`, `entry`, `initGlobals`, `lazy`, `compileThreads`, `pinnedUnits`, `lazyTotals()`, `stackMapsComplete()`, `finishForExit()`), `objectLoweringOptionsFor`, `applyLoadFlags`, `lazyUnsupportedReason()` | 05 |
| object engine | `EcoJIT::create(const EcoJITOptions &)`, `linkObject`, `announceObject`, `lookupAll`, `defineAbsolute`, `expectExternalNames`, `checkUnitSymbols`, `codeSlab`, `codeSlabRange`, `stackMapSectionCount`; `EcoJITOptions::{codeSlabBytes, stackMap, objectListeners}` | 05 |
| object events and hooks | `eco::jit::JitSymbol`, `JitObject`, `JitObjectListener::objectLinked`, `ObjectRecord`, `CompileThreadHooks { threadStarted, threadEnding, unitBegins, unitEnds }` (15's shape, M35h) | 05 |
| EcoRunner levels | `EcoRunner::Options::{optLevel, jitThreads, eager}` (replace `enableOpt`); 06 adds `speculate` | 05 |
| `ecoc` | `-jit-arg`, `-jit-load-only`, `-emit=unit-plan`; `-emit=jit` closed world | 05 |
| speculation | `eco::jit::SpeculatePolicy`, `speculatePolicyName`, `parseSpeculatePolicy`, `LowerReason { Start, Eager, Demand, Speculative }`, `currentLoweringReason()`; `UnitState::Held`, `WorkKind::{Publish, Speculative}`, `UnitScheduler::{Lower, Publish, LowerOutcome, LowerResult, SpeculationOptions, seedSpeculation}`; `HeldUnit`, `LazyEngine::{produceHeld, publishHeld, seedSpeculation}`, `absorbSpeculativeFatal`, `installDefaultFatalHandlers`; `LazyEngineOptions::{speculate, speculationHeldBytes}`, `LoadOptions::speculate`; `kDefaultSpeculatePolicy`, `kDefaultSpeculationHeldBytes`, `kSpeculativeNice`, `kSpeculationMemoryFloor`, `kSpeculativeJobBytes`, `resolveSpeculatePolicy`, `speculativeThreadCount`, `availableMemoryBytes`, `setSpeculativePriority`; `buildUnitRefs`, `UnitScheduler::noteReferences` (only if `refs` is kept) | 06 |
| exit hook | `eco_set_before_exit_hook`, `eco_run_before_exit_hook` (`RuntimeExports`) | 06 |
| object transform (either outcome) | `EcoJITOptions::objectTransform` (`eco::jit::ObjectTransform`); `eco::jit::prepareLoweringModule` (05's loader steps 1-4 factored out, for `eco-jit-link-bench`; not 07's `eco::run::prepareProgram`); tests `JitObjectEvents/*` | 11 |
| JITLink layer (GO only) | `eco::jit::JITLinkerKind`, `selectJITLinker`, `parseJITLinker`, `defaultJITLinker`, `EcoJITOptions::{linker, linkPlugins}`, `LinkPluginFactory`, `EcoJIT::{linker, objectLinkingLayer, lljit}`, `EcoRunner::Options::linker` | 11 |
| host TLS (GO only) | `eco::jit::hostTlsOffsets()`, `HostTlsOffsets`, `checkHostTlsOffsets`, `decideHostTls`, `decideHostTlsWith`, `rewriteInlineTlsRelocations`, `EcoJITOptions::hostTls`, `ObjectLoweringOptions::jitInlineTls`; `eco-native-lower-check --jit-inline-tls` | 12 |
| unit cache | `eco::jit::UnitObjectCache`, `CachedKind { CodeUnit, DataUnit }`, `UnitCacheKey`, `CachedUnit`, `Digest`; `unitContentDigest`, `encodeUnitFacts`, `decodeUnitFacts`; `appendObjectLoweringKey`, `appendUnitRequestKey`, `appendCodegenKey`; `EngineKeyFacts`, `engineKeyFacts`; namespace `eco::run::cache` (`Cache`); `eco::run::buildId()`, `sharedLibraryIds()`; `eco::EcoTargetIdentity`, `ecoTargetIdentity`; `Make.jitCacheFolder` | 13 |
| tiering (reserved for a later series) | tier-1 body name `__eco_hot.<n>` | 14 |
| backend check | `eco::checkStatepointFramePointers(const llvm::Module &)` | 08 |
| JIT code registry; walk | `Elm::StackUnwind::JitCode::{Kind (Code, Stubs, Resolver), add(lo, hi, kind), remove, contains, kindAt, any}`; `ThreadLocalHeap::setStackWalkFloor`, `ThreadLocalHeap::checkStackWalkHere`, `Elm::checkStackWalkHereIfMutator` | 08 |
| tooling | `eco::run::ToolingOptions`, `makeCodeMapListener`, `JitCodeRange { start, end, name, flags }`, `kJitCodeNoFrame`, `findJitCode`, `publishCodeSegment`, `retireCodeSegment`, `toolingLinkPlugins` and `GdbJitRegistrationPlugin` (GO), `installCrashReporter`, `rearmCrashReporter`, `markGuestStarted`, `CrashThreadKind { Program, Compile }`, `prepareCrashReporterThread`, `forgetCrashReporterThread`, `noteCrashReporterLowering`, `crashReporterHooks()` | 15 |

**Environment variables** (M23). `ECO_RUN` alone is the path of the binary. `ECO_RUN_*` are
settings of `eco-run` that never change an object or how it is linked, so they are outside 13's
key. `ECO_JIT_*` change the objects or the linking and are part of 13's key, with one exception:
`ECO_JIT_EAGER` is run-only, because units are the same in both modes (CGEN_106). No `ECO_TEST_*`
variable is read by shipped code, and no fault-injection variable exists (M8, M34).

| variable | meaning | owner |
|---|---|---|
| `ECO_RUN` | the `eco-run` to start (`eco`, the harnesses) | 09 |
| `ECO_RUN_REPORT_LOWERING=1` | same as `--report-lowering` | 07 |
| `ECO_JIT_EAGER=1` | same as `--eager` (run-only) | 05 |
| `ECO_JIT_UNIT_MAX_OPS=<n>` | unit size cap; 0 = one function per unit; unset = `kDefaultUnitMaxOps` (keyed) | 05 |
| `ECO_RUN_CODE_SLAB_MB` | size of the code slab (default 1536, at most 2048) | 05 |
| `ECO_RUN_UNIT_LOG=<prefix>` | unit log `<prefix>.{functions,plan,events,code,objects}.csv`; 06 adds the `spec` and `exit` triggers, a `spec` column and `sha256` in `objects.csv`; 13 adds a `cache` column | 05 |
| `ECO_RUNNER_FLAGS` | engine flags for `EcoRunner` and `ecoc -emit=jit` (`-O0..-O3`, `--eager`, `--jit-threads=<n>`; 06 adds `--speculate=`); not read by `eco-run` | 05 |
| `ECO_RUN_SPECULATE=off\|plan` | speculation policy when `--speculate` is not given (run-only; `refs` only while 06's experiment exists) | 06 |
| `ECO_RUN_CACHE=0`, `ECO_RUN_CACHE_MAX_SIZE`, `ECO_RUN_CACHE_REPORT` | cache off; cap per directory (default 1 GiB); decision log | 13 |
| `ECO_RUN_CACHE_SEED`, `ECO_RUN_CACHE_PRELOAD` | only if 13's step 10 builds seeding or preload (at most one) | 13 |
| `ECO_RUN_PERF_MAP`, `ECO_RUN_JITDUMP`, `ECO_RUN_DEBUGGER`, `ECO_RUN_CRASH_REPORT` | tooling switches | 15 |
| `ECO_JIT_LINKER=rtdyld\|jitlink` | linker choice (GO only) | 11 |
| `ECO_JIT_TLS=0` | JIT objects use the call form (GO only) | 12 |
| `ECO_JIT_TLS_MUSL` | CMake option (default OFF) letting a static musl build try inline TLS (GO only) | 12 |
| `ECO_GC_WALK_CHECK=1` | run both stack walks and abort on a difference, also at every resolver entry (runtime diagnostic, M27) | 08 |
| `ECO_RUN_EXTRA_FLAGS`, `ECO_RUN_E2E_ENGINE`, `ECO_RUN_E2E_TAG`, `ECO_RUN_E2E_TIMEOUT_SECONDS`, `ECO_RUN_E2E_REAL` | read by the parity runner, its CMake targets and its control wrappers only (M30) | 10 |
| `ECO_RUN_WINDOWS` | CMake option (default ON, U2) building `eco run` on Windows; OFF gives the refusal | 09 |

**Invariant rows** (M1). Acceptance checks grep the row name, not the number. Today's
`design_docs/invariants.csv` ends at HEAP_098, CGEN_101 and SYS_008, so every id below is free.

| id | row name | owner |
|---|---|---|
| HEAP_099 | `ProgramStartOrder` | 02 |
| SYS_009 | `EcoRunHostContract` | 07 |
| CGEN_102 | `JitSymbolResolution` | 03 |
| SYS_010 | `ExecHandOver` | 09 |
| JIT_PARITY_001 | `JitParity` | 10 |
| HEAP_100 | `StackMapSections` (rule 1 amended by 05: unwind registration may precede the section) | 04 |
| CGEN_103 | `ObjectFlavour` | 05 |
| CGEN_106 | `JitLazyUnits` (unit plan, lazy flavour, renaming, stub block, data unit, AOT unchanged) | 05 |
| HEAP_102 | `JitLazyResolve` (resolver protocol: M33d, M33e, M33f, never freed) | 05 |
| HEAP_103 | `JitSpeculativeLowering` (speculative lowering lowers and never links) | 06 |
| HEAP_101 | `JitFrameWalk` | 08 |
| CGEN_105 | `JitLinkLayer` (GO only) | 11 |
| CGEN_104 | `JitHostTls` (GO only) | 12 |
| JITC_001..003 | category `JitCache` | 13 |
| SYS_011 | `EcoRunCrashReport` | 15 |
| SYS_012 | `EcoRunReleaseBinary` | 15 |

05 also amends CGEN_081 (the JIT is closed world too) and CGEN_083 (EcoSplit at any -O level; the
lazy unit split).

### 3.6 What is deleted, and how the engine grows

**Deleted by 05:** `JITInvokePacked`, the IR path of `EcoJIT`, the `_mlir_` wrappers,
`makeOptimizingTransformer` in the JIT, the temporary IR switch of 05's steps 12-13 (gone in step
14). **Never built:** the eager draft's whole-program object lowering and its load-everything
call, a "JIT objects equal AOT objects" check (`eco-native-lower-check` stays, as a dump tool),
its per-object symbol-cap and function-section variables, 14's tier switches, 14's page-fault
measurement of partitions, any fault-injection variable. `ecoc`'s test
`reach_jit_rejected.mlir` is renamed `reach_jit_closed_world.mlir`.

**Order of growth** (Part 4's implementation order, M34):

1. **01** records baselines and owns the rules; **02** gives every host one start sequence;
   **03** replaces the hand table with the generated one and removes every process search,
   proven on today's hosts (`ecoc`, `test`, `stress-test`); **04** makes the stack map hold one
   section per object, added from any thread while the mutator runs.
2. **05: the lazy engine**, the first engine `eco-run` will have. Built and proven inside the
   existing hosts: `EcoRunner` (the JIT E2E suite), `stress-test` and `ecoc -emit=jit`, lazy,
   eager and one function per unit. RuntimeDyld, one code slab, serialised links.
3. **06: speculation** on 05's compile threads; gates LZ-L on Bench.
4. **07: `eco-run`** on 05's engine with 06's speculation: command line, exit statuses, ready
   file, lowering report at exit, link recipe. Records B-07, T-05, LZ-S, LZ-L and the SP rules on
   the compiler (when a bootstrap exists).
5. **08: the frame-record walk.** Registers the slab (`Code`), the stub block's code (`Stubs`) and
   the resolver (`Resolver`) with `JitCode` in `LazyEngine::start()`; a GC walk that meets a stub
   or the resolver is fatal; a check walk at every resolver entry under `ECO_GC_WALK_CHECK=1`.
   Until 08 lands the GC walk over JIT frames uses today's FDE scan: correct, slower. Bound A2
   (mean walk time at most 1.25 x the native executable's, compiler-sized run, lazy and
   `--eager`) is 08's own acceptance; 11 and 13 repeat it.
6. **09: `eco run`**; **10: the parity gate** with its legs (M35n).
7. **11: JITLink, measured first** (M21, M28). Up-front time, unit-link sum and unit p99 each at
   most 1.5 x RuntimeDyld's, slab and RSS at most 1.10 x, link stack at most 256 KiB, at -O0 and
   -O2 on the LLVM without assertions. Either outcome lands the object transform and the
   linker-neutral event tests. On **GO** JITLink becomes the default on Linux (macOS after a Mac
   run), on the same slab and interface; RuntimeDyld code on POSIX is deleted; Windows stays on
   RuntimeDyld. On **NO-GO** the series ships on RuntimeDyld and 12 is dropped.
8. **12: TLS fast paths**, only if 11 is GO **and** R-12 is GO. Linux x86-64 only: a per-unit
   GOTTPOFF-to-GOTPCREL rewrite inside `linkObject`. Expected outcome: NO-GO.
9. **13: the unit cache**, linker-neutral, per-unit entries.
10. **14: tiering measurement and design** (no product code).
11. **15: tooling and release**, incremental events per object, linker-neutral where possible.

Every engine sub-plan from 05 on runs, in its acceptance, `build/test/test` (JIT E2E, on the same
engine), `build/test/stress-test` and one tiny-nursery `stress-test` run, since the port and stress
programs do not run under `eco-run` (M8). Never two test binaries of one build tree at once.

### 3.7 Platforms, memory, and what "production ready" means

`eco run P` and the executable built by `eco make P` behave the same to the program and to the
user, apart from start-up time, peak speed, first-call pauses and the declared differences below:

- the same stdout, stderr and exit status for every AOT E2E program the parity gate runs, lazy,
  eager and one function per unit (10);
- the same guest argv after `argv[0]`, environment, stdin and signal behaviour;
- the same heap configuration and GC behaviour (HEAP_082), including deep recursion on the
  64 MiB mutator stack: a first call deep in a recursion lowers on a compile thread (M33d);
- every kernel a native executable can link is available (03);
- it works in the static musl release bundle, the deb, the macOS arm64 build, and (unverified,
  with the known defect) the Windows zip (15);
- failures of `eco-run` itself are reported as 3.3 says, never as a silent wrong result;
- the bounds of 01's rules hold (B-07, T-05, LZ-S, LZ-L, SP-1..SP-4) and the memory bars of 3.1.8.

**The platform rule** (M33c, 05's `lazyUnsupportedReason()`):

| platform | engine mode | status in this series |
|---|---|---|
| Linux x86-64, glibc (dev builds, deb) | lazy by default, speculation on | supported and verified by the gates |
| Linux x86-64, static musl (release tar, zip, deb) | lazy by default, speculation on | supported; checks need the user's Docker build (07, 11, 12, 13, 15, 08) |
| macOS arm64 | eager (`eco-run: lazy: off (platform)`); the arm64 resolver and stub layout are written, used after 05's Mac step | supported; launcher, slab, JITLink unwind registration and the frame-record walk unverified until a Mac run; 08's walk off until its Mac step |
| Windows x86-64 | eager; no Win64 resolver; RuntimeDyld only | `eco run` enabled (U2), unverified; known GC-walk defect; `eco-run.exe` in the Windows zip (15) |
| Linux arm64 | not an eco target | |

**Declared differences from a native executable** (10's parity exceptions and 15's user page):

| difference | under `eco run` | ruling |
|---|---|---|
| `System.applicationPath` | the `eco-run` binary; a program cannot re-execute itself | M6 |
| `argv[0]` | the `.elm` path as typed (`eco-run` alone: `--program-name`, default the MLIR stem; the parity harness passes the native executable's path) | M6 |
| crash output | a crash report with Elm names for JIT frames on stderr before the process dies by the same signal; `ECO_RUN_CRASH_REPORT=0` turns it off | M24 |
| first calls | a pause on the first call of each unit not yet lowered (none in eager mode) | U8 |
| a unit that fails to lower after `main` | exit 125 with one `eco-run: ` line, possibly after the guest has printed output | M33g |
| malloc | `eco`'s malloc for the flavour (glibc malloc, or jemalloc on static musl), not a native executable's (mimalloc on static musl) | M17, U5 |
| `ECO_*` runtime variables | also configure the compile in `eco`, which runs first | 09 |
| port programs | no port host in `eco-run`; such programs are tested under EcoRunner only | M8 |
| Windows | a GC walk sees only the innermost JIT frame (known defect) | U2 |

---

## Part 4: the sub-plan series

Each sub-plan is `plans/eco-run-jit-NN-<name>.md`, numbered in implementation order. Until
2026-12-16 the numbers were names and the order was 01, 02, 04, 07, 08, 15, 03, 14, 05, 06, 09, 10,
11, 12, 13; the plans were then renumbered, with every reference, plan-named rule (B-03 is now B-07,
T-08 T-05, R-10 R-12, R-12* R-14*) and file name. Old to new: 01 01, 02 02, 03 07, 04 03, 05 09,
06 10, 07 04, 08 05, 09 11, 10 12, 11 13, 12 14, 13 15, 14 08, 15 06. Review-finding ids (R04-8,
R13-6, ...) and the paths of past spikes keep the old numbers.

**Implementation order** (M34): **01, 02, 03, 04, 05, 06, 07, 08, 09, 10, 11, 12, 13, 14, 15.**
11 stops at its step 0 on NO-GO; 12 is built only if 11 is GO and R-12 is GO.

**A plan places requirements only on plans that land after it** (M29). A change to code that an
earlier plan created is a step of the later plan itself (for example 08 adds its private unwinder
to `eco-run`'s link line, which 07 created; 13 edits 05's engine and 06's speculative job).

Kinds: **product** builds product code; **measured first** decides GO/NO-GO from a measurement
before any product code; **measurement** adds no product code.

| order | NN | file | scope | depends on | kind | status |
|---|---|---|---|---|---|---|
| 1 | 01 | `eco-run-jit-01-baselines.md` | Benchmark history with start-up, peak and TLS sessions for Hello, Bench and the compiler, dev and optimized, lazy and eager engines and the AOT engines; owns every numeric rule (B-07, T-05, R-12, LZ-S, LZ-L, SP-1..SP-4 via `compare.py`) and the report contract; step 0 is the LLVM rebuild without assertions (U4) | none | measurement | not-started |
| 2 | 02 | `eco-run-jit-02-program-start.md` | One start sequence `eco::runProgram` for every host, stack map before globals; process setup in two parts; `programThread`; `eco_set_guest_argv`; HEAP_099 | none | product | not-started |
| 3 | 03 | `eco-run-jit-03-symbol-table.md` | Generated symbol table, no process search, missing names reported by name, the libcall probe, `check-jit-symbols`, the empty `kEngineSymbols` group; CGEN_102 | none | product | not-started |
| 4 | 04 | `eco-run-jit-04-multi-section-stackmap.md` | `Elm::StackMap` holds many sections, added from any thread while the mutator runs, two-level snapshots; HEAP_100 | none | product | not-started |
| 5 | 05 | `eco-run-jit-05-lazy-engine.md` | The lazy engine: unit plan, unit lowering through the AOT backend, stub block, resolver, scheduler and compile threads, serialised link and publish in one code slab, pinned units, eager mode, unit log, one loader for EcoRunner and `ecoc`; CGEN_103, CGEN_106, HEAP_102 | 01, 02, 03, 04 | product | not-started |
| 6 | 06 | `eco-run-jit-06-speculative-lowering.md` | Speculative lowering on idle compile threads after `main` (policy `plan`), held units linked only on first call, budgets, failure absorption, exit cancellation, five report rows; gates LZ-L; HEAP_103 | 01, 05 | product | not-started |
| 7 | 07 | `eco-run-jit-07-host-binary.md` | The `eco-run` executable on 05 and 06: command line, exit statuses, ready file, lowering report at exit, link recipe (`eco`'s malloc, static musl), size record, `run-eco-run-tests`; records B-07, T-05, LZ-S, LZ-L, SP on the compiler; SYS_009 | 01, 02, 03, 05, 06 | product | not-started |
| 8 | 08 | `eco-run-jit-08-jit-frame-walk.md` | Frame-record GC walk over JIT frames, private libunwind for host frames, `JitCode` kinds for slab, stubs and resolver, fatal backend check, differential mode, walk floor, bound A2; HEAP_101 | 02, 04, 05, 07 | product | not-started |
| 9 | 09 | `eco-run-jit-09-cli.md` | The `eco run` command: argument split, quiet style, dev and optimized modes, hand-off file, kernel entries, launcher and exec, `ECO_RUN_WINDOWS` (default ON), CLI tests; SYS_010 | 02, 07, 03 | product | not-started |
| 10 | 10 | `eco-run-jit-10-parity-gate.md` | Engines `eco-run` and `parity` in the AOT E2E runner, quick leg in `full`, whole-corpus parity, the M35n legs, process tests, negative controls, census; JIT_PARITY_001 | 02, 07, 03, 09, 05, 08, 06 | product (test code) | not-started |
| 11 | 11 | `eco-run-jit-11-jitlink.md` | Measures JITLink against RuntimeDyld per unit and up front; either outcome lands the object transform and event tests; on GO, JITLink behind the same interface; CGEN_105 | 01, 07, 03, 10, 04, 05, 08, 06 | measured first | not-started |
| 12 | 12 | `eco-run-jit-12-tls-fast-paths.md` | Inline TLS in JIT units through a per-unit relocation rewrite, only on 11 GO and R-12 GO; CGEN_104 | 01, 02, 07, 03, 10, 05, 11 (GO), 08 | measured first | not-started |
| 13 | 13 | `eco-run-jit-13-warm-start-cache.md` | Per-unit object cache (code units, data unit) keyed by unit content and every option; looked up up front or on first call and in speculative jobs; committed after link by a detached writer; edit reuse by design; JITC_001..003 | 01, 07, 03, 09, 10, 05, 08, 06 (11, 12 if landed) | product | not-started |
| 14 | 14 | `eco-run-jit-14-tiering-and-speculation.md` | Hot re-lowering (tiering): measurement with rules R-14A-dev and R-14A-opt, decision record, design appendix for a later series; no product code | 01, 07, 05, 08, 06 (and a bootstrap) | measurement | not-started |
| 15 | 15 | `eco-run-jit-15-tooling-and-release.md` | Perf map, jitdump and gdb registration (JITLink only), crash reporter through stubs and resolver, version string, bundles (musl, macOS, Windows), CI, user page, release checklist; SYS_011, SYS_012 | 01, 02, 07, 03, 09, 10, 05, 11, 13, 08, 06 | product | not-started |

### Rules for every sub-plan

- **One sub-plan at a time,** in the order above. Each is implemented, tested and recorded before
  the next starts.
- **Gates.** Targeted tests while working. The full gate (`full`, and Gate B2's `run-aot-e2e` and
  `run-jit-run-e2e`) runs only on the user's explicit go. `ECO_HEAP_VALIDATE` runs once, at the end
  of the series, together with `run-jit-run-e2e-gc`. Every build in a test or benchmark uses
  `--optimize` (plus `--debug` where the program uses `Debug.*`).
- **Tests.** Run a test command once, output to a file under `/tmp/`, and read the file. Never run
  two test binaries of one build tree at once. Expose a bug as a failing test before fixing it.
- **Measurements.** Measure once against the recorded baseline (01's history); no alternating
  re-runs. A rule with a missing input is `not evaluated`. Rows carry the LLVM assertion mode and
  are compared only within one mode.
- **Invariants.** Read `design_docs/invariants.csv` before changing codegen, runtime or
  representation code (at least HEAP_020, 034, 035, 082; CGEN_072, 074, 081; the REP_* rows).
  Read `test/tla/README.md` before touching `runtime/src/allocator/`. New rows have exactly six
  `;`-separated fields, no `;` inside a field.
- **Windows** stays buildable where it is cheap and unverified otherwise (U2).
- **Front matter.** Each plan updates `status` and `updated` when its work lands or stops
  (`partial` with `remaining`, for example 11 on NO-GO), and the index row says what was decided.
- **Commit messages** follow `GITSTYLE.md`, go into `/work/commit.txt`, and carry no tool or
  assistant attribution trailer.

---

## Open decisions for the user

Each item gives the recommendation the series assumes meanwhile and what changes otherwise. The
numbers are stable (sub-plans cite them); answered items keep a one-line entry. Still open after the
user's answers of 2026-12-15 (M36): 1, 9, 11, 13, 17, 18, 20, 21.

1. **D1 wording: members a guest can call, not archives linked whole** (03, M16). Recommended:
   accept. Otherwise `eco-run` needs whole-archive kernel links (only 07's link line changes),
   with weak-definition shadowing risks and a larger binary, for no extra kernel.
2. *Answered (U5): `eco-run`'s malloc is `eco`'s.*
3. *Answered (U6): the quick `eco-run` leg is in `full`.*
4. *Answered (U7): `eco run` is quiet.*
5. *Answered (U4): the LLVM images are rebuilt without assertions; 11 still measures first.*
6. *Answered (U2): `eco run` is enabled on Windows, with the known defect.*
7. *Answered (U8): tiering is a later series; 14 measures and designs it.*
8. *Answered (U3): 08's reach into the GC is confirmed.*
9. **A bootstrap for the compiler rows** (01, 07, 05, 08, 06, 14). Recommended: at the next
   bootstrap the user runs. Until then R-12 can be GO but not NO-GO, D-8's risk on the compiler
   stays a prediction, LZ-S and LZ-L are `not evaluated` for the compiler, A2 is `not evaluated`
   (08 stays `partial`), and 14's rules are `not evaluated`.
10. *(Closed by 12.)*
11. **Cache** (13). Recommended: (a) a cap of 1 GiB per cache directory (a compiler-sized program
    takes roughly 300 MB per version, 13's estimate); (b) accept today's unstable specialization,
    lambda and literal numbering, measure edit reuse at 13's step 9.4, and decide on a stable-name
    front-end plan afterwards; (c) no cache of the up-front pipeline (about 3.85 s of a warm
    compiler start, 13); (d) the cache off on network file systems, no override. Edit reuse itself
    is answered by the per-unit design.
12. *Answered (U12): automatic only under a debugger, plus `ECO_RUN_DEBUGGER=1`.* Former text:
    **Debugger registration default under lazy lowering** (15, JITLink only, M35p).
    Recommended: automatic only when `eco-run` starts under a debugger, plus `ECO_RUN_DEBUGGER=1`;
    under gdb each unit is registered as it links, so gdb stops once per unit; `--eager` is the
    documented workaround. Otherwise always on (cost per unit) or on request only.
13. **Bundle size limits** (15). Recommended: set from the first measured build; otherwise a fixed
    budget the user gives.
14. *Closed: 14 no longer needs a host-wide page-fault setting.*
15. *Answered (U10): `plan` speculation on by default.* Former text: **Speculation on by default** (06 Q1). Recommended: `plan` on by default in lazy mode; it
    spends idle CPU (up to about 361 CPU-s for a compiler run at -O2, 06's model) and is the lever
    that keeps LZ-L. Otherwise `off` by default, and LZ-L on the compiler is predicted to fail
    (01 D-8).
16. *Answered (U11): silent, as recommended.* Former text: **Absorbed speculative fatal errors are silent** (06 Q2). Recommended: silent apart from the
    unit log, the `specFatal` count and a `--verbose` line; the unit is lowered again on demand,
    where a real failure is reported. Otherwise a stderr line on every absorbed fatal error, also
    for units the run never calls.
17. **The LZ bars** (01). Recommended: LZ-S lazy `exit_s` at most 0.60 x eager (compiler, dev),
    0.40 x (compiler, optimized), 0.80 x (Bench), 1.10 x (Hello); LZ-L at most 1.10 x eager +
    0.25 s. These are product judgements.
18. **One benchmark history folder with the mode in the key** (01). Recommended: yes; otherwise a
    separate folder for dev-mode runs.
19. *Answered (U14): nothing for now.* Former text: **A thread count for `eco run` users** (09). Recommended: a later plan adds a run-only
    `ECO_RUN_JIT_THREADS` read by `eco-run`; today an `eco run` user cannot change the automatic
    count. Alternatives: nothing more, or an `eco run --jit-threads` flag.
20. **14's memory bar** (14). Recommended: 12 GiB, absolute, for this machine.
21. **Julia's linker-neutral TLS method** (12). Recommended: consider it only if R-12 is GO and 11
    is NO-GO (it removes the dependence on JITLink); not part of this series otherwise.

### Outside the series, for the user

- **Rebuild the LLVM images without assertions** on the host (U4): the Dockerfiles
  (`docker/llvm-debian.Dockerfile`, `docker/llvm-alpine.Dockerfile`) are edited by 01's step 0;
  check with `llvm-config --assertion-mode`. Until then every timing carries
  `llvm_assertions=ON`.
- **The NativeDriver `tuple3` mask bug** (09, M35q): `alloc::tuple3`'s mask holds 2-bit slot
  kinds, and `eco-kernel/src/eco-kernel/NativeDriver.cpp:112-114` passes masks that give the
  wrong kinds. A code bug, not fixed by this series.
- **The Windows unwind defect** (U2): registering JIT unwind data on Windows is a separate project.
- **Stale documents:** the comment at `runtime/src/codegen/EcoSplit.h:75-80` and
  `plans/jit-eh-frame-section-registration.md` (Part 1).

### Known unverified

| item | verified by |
|---|---|
| every compiler-sized number (05's compiler rows, 06's compiler model: 112.4 s against a 117.3 s LZ-L bar for `compiler/self` at -O2 with T = 8, 01's D-8 thresholds, 08's A2) | a bootstrap; then 07's sessions, 08's A2, 14 |
| 06's model on Bench-like breadth (-O2, T = 8: 34.2 s without speculation against an LZ-L bar of 11.6 s, 9.91 s with `plan`); `compiler/make-hello` is tight (56.4 s against 55.7 s), its R about 1 s | 06 step 9 (Bench), 07 (compiler) |
| LLVM's `report_fatal_error` releases its handler mutex before calling the handler (06's absorption relies on it) | 06 step 4 |
| MLIR thread-pool use by 06's stages 1-2 | 06 step 4 |
| eco uses no vector-typed parameters anywhere in the corpus (otherwise more pinned units) | 05 |
| 05's exit premise (no JIT code runs on a thread other than the mutator at exit) | 05 step 11 |
| static musl: thread stack default (128 KiB), `eco-run` link, allocator, libcall names, build IDs, the private `libunwind.a`, JITLink and inline TLS in the release binary | the user's Docker build: 07 step 7, 13, 08 step 4, 11, 12, 15 |
| macOS arm64: the arm64 stubs and resolver (05's Mac step), `posix_spawn(SETEXEC)` hand-over, Mach-O symbol generation, slab W^X, JITLink unwind registration, the frame-record walk, `PRIO_DARWIN_BG` for speculative threads, `F_RDADVISE` and `MNT_LOCAL` in the cache, bundle and CI | a Mac: 09, 03, 05, 11 step 6, 08 step 11, 06, 13, 15 |
| Windows: `eco-run.exe` build, launcher, bundle, the known walk defect's reach | a Windows host or CI run: 09, 15 |
| JITLink keeps stub calls relaxed per unit (`JitLink/stubCallsRelaxed`) and runs `.init_array` | 11 |
| B-07, T-05, LZ-S, LZ-L, SP-1..SP-4 | 01's sessions read by 05, 06, 07 |
| M21's per-unit and up-front link cost of JITLink on the LLVM without assertions | 11 step 0 |
| R-12: worth of the TLS fast paths | 01's sessions, read by 12 step 0 |
| R-14A-dev, R-14A-opt | 14 |
| quick leg and Gate B2 durations; the quick leg's coverage | 10 |
| `eco-run` binary size; bundle sizes | 07 step 6; 15 |
| unit cache size per version (about 300 MB estimated) and warm-start time | 13 step 9 |
| `kDefaultUnitMaxOps` (4096), `kDefaultJitThreadsCap` (8), `kDefaultSpeculatePolicy` (`plan`) and 06's memory budgets | 05 step 13.4; 06's SP-1 and SP-2 |

---

## What PR 33 contributes, and its gaps

**Contributes:** the CLI shape (`eco run`, guest arguments after `--`, `--optimize`, setting
flags); the guest argv hook (02's `eco_set_guest_argv`); the ready marker, kept as `eco-run
--ready-file` for the harnesses only; closed-world lowering for the JIT (05's pipeline helpers);
`EcoJIT::initialize` returning errors (03); the `test/jit/*` tests. Its `EcoJitExec.cpp` was the
model for `eco-run`'s driver. Its re-exec host (`--jit-exec` caught in `eco_entry.cpp`) is **not**
adopted (D1), and its `EcoArtifactCache` and its `EcoUnitPlan` are not taken: 05's unit plan
(`runtime/src/codegen/EcoUnitPlan.{h,cpp}`, same file name, different design) and 13's per-unit
cache replace them.

**Gaps, and where the series closes them:**

- It relies on `dlsym` with `--export-dynamic-symbol`: glibc only, and only for kernels `eco`
  itself links (03).
- The JIT lowers the whole program serially on one object before `main`, with the generic
  `makeOptimizingTransformer` and `tm = nullptr`. The series lowers lazily per unit through the
  AOT backend on compile threads (05), speculatively ahead (06).
- No TLS fast paths (12, measured first and likely dropped).
- Another copy of the runtime start sequence, which also ran module initializers after
  `initThread` (02 runs them before the heap exists, as a native executable's C runtime does).
- A parent process that waits for the guest and reads a status file. The series execs instead:
  the exit status is the guest's and the MLIR hand-off file is per run and deleted on read (09, M5).
- The linear FDE scan in the GC walk, present in its JIT as in today's (08).
- No Windows unwind registration, so no correct GC walk over JIT frames there: `eco run` is
  enabled on Windows with this as a stated defect (U2).
