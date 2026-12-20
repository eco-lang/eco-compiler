---
status: partial
updated: 2026-12-18
remaining: "D13's checklist (plans/eco-run-jit-15-tooling-and-release.md, Checklist state): Gate A, run-jit-run-e2e (glibc and musl bundle), ECO_HEAP_VALIDATE, the Docker, macOS and Windows CI runs and the workflow edits 15 proposes, bundle contents and sizes, the release notes; and every sub-plan's own remaining work"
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
  keeps its meaning. (Since the tiering series, plans/eco-run-tiering-10-switch-on.md, a run in
  either mode starts at -O0 and tiers to -O2; only when tiering is off is a dev-mode run -O0
  throughout and an optimized run -O2 throughout: user ruling U8, 2026-12-20.) Tests and benchmarks of `eco run` still pass `--optimize`, and dev mode gets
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
| U10 | speculation **on by default**, policy **`refs`** in lazy mode (2026-12-15: on, `plan`; 2026-12-17: the user chose `refs`, SP-1's choice with the compiler, Q(refs) / Q(plan) = 0.940) | open decision 15 answered; 06's `kDefaultSpeculatePolicy` is `refs`; `--speculate=off` and `ECO_RUN_SPECULATE=off` turn it off, `--speculate=plan` selects unit-plan order |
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
- Default cap `kDefaultUnitMaxOps` = 1024, set by 05's step 13.4 (2026-12-16). 0 (canonical,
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
**links are serialised, one object per lookup**, in every mode and on both linkers (one exception,
11's configuration B under JITLink: the data unit's slices, which hold no code and refer to each
other, are one link of several graphs, `EcoJIT::linkDataObjects`, before any unit). The slab's free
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
  threads 1..S, S = min(max(1, (T - 1) / 2), availableCpus - 1) (06's SP-4 fallback), lower units
  ahead at nice 10. Policy `refs` (the units the published units refer to first) is the default
  (`kDefaultSpeculatePolicy`; SP-1's choice, the user's decision U10 of 2026-12-17); `plan`
  (unit-plan order) is selectable; `off` turns speculation off. A speculatively lowered
  unit is **held** (`UnitState::Held`), never linked ahead: on its first call thread 0 links it
  while the mutator is parked. Budgets (06): held objects 256 MiB
  (`kDefaultSpeculationHeldBytes`), no new job below 1 GiB of available memory
  (`kSpeculationMemoryFloor`), 32 MiB assumed per job (`kSpeculativeJobBytes`, step 9).
  **Bounded (2026-12-17, 06's "Bounded speculation"):** `refs` offers only units within
  `kSpeculationReach` = 3 reference steps of a unit a first call published (start-up units and
  seeds count). **Narrowed (2026-12-18, 06's "Wrappers transparent, calls beyond the first step"):**
  `refs` follows every reference one step from a unit a first call published (or a seed) and only
  direct calls (`kSpeculationDeepEdgeKinds`) from a held unit; a unit of closure wrappers only is
  never offered, a reference to it counting as references to its targets (`buildSpeculationRefs`,
  HEAP_103). Under every policy no new job starts once the quiet window has passed since the
  latest first call after main (armed until the first one): `kSpeculationQuiet` = 100 ms or
  `kSpeculationQuietPercent` = 10 % of the time from main to that first call, whichever is longer.
  A later first call re-arms it; jobs in flight finish. Each speculative thread lowers its priority
  once before any speculative work (the `refs` graph build included,
  `SpeculationOptions::enterSpeculativeRole`). The thread counts are unchanged.
- Speculation is off in eager mode, with one compile thread, and on macOS and Windows.
- At exit, `eco_run_before_exit_hook` (06, `RuntimeExports`) runs `finishForExit`, which cancels
  speculative jobs at their cancellation points before `exit` proceeds (a job a first call joined
  finishes and is published). A call of a function not in flight after `finishForExit` prints
  one line and exits 125 (05 review F7).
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
  a 125. An LLVM fatal error on a speculative job inside the backend stage
  (`inUnitBackendStage()`) is absorbed by `absorbSpeculativeFatal`, which marks the unit and parks
  the thread for ever; one before the backend stage (shared MLIR state may be locked) ends the run
  as on demand (06 review S1, done by 07). A `std::bad_alloc` in a speculative job is a failed
  speculative lowering. No compile thread ever calls `exit`. Diagnostics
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

  -O0 | -O1 | -O2 | -O3     level of every unit (default 2; later 0, and since the tiering series
                            --optimize = start at -O0 and tier to -O2: see docs/eco-run.md)
  --jit-threads=<n>         compile threads, 0..256; 0 automatic (default 0)
  --eager                   lower and link every unit before main (also ECO_JIT_EAGER=1)
  --speculate=<p>           off | plan | refs; default 06's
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
`eco-run: JIT linker: <rtdyld|jitlink>` (GO; printed since 2026-12-17); 15 adds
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
| a speculative job fails (06) | nothing: the unit is lowered again on its first call; only that failure is a 125 (an LLVM fatal error before the backend stage ends the run as on demand, 06 review S1) | nothing (the unit log records it) |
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
| linker selection and JITLink layer | `runtime/src/jit/EcoJITLink.{h,cpp}` (in `EcoProgramLoader`; GO, 2026-12-17) | 11 |
| link benchmark tool | `eco-jit-link-bench` (`EXCLUDE_FROM_ALL`, not shipped) | 11 |
| TLS names; host offsets | `runtime/src/codegen/EcoTlsSymbols.h`; `runtime/src/jit/EcoJitTls.h` | 12 |
| unit cache | `runtime/src/jit/EcoUnitCache.h`, `EcoUnitDigest.{h,cpp}`, `EcoUnitLoweringKey.{h,cpp}`, `EcoRunCache.{h,cpp}` (CMake `EcoRunCache`), `EcoRunCacheEnv.def`, `EcoRunBuildId.{h,cpp}` ; measurement script `benchmarks/eco-run-cache-measure.py` | 13 |
| cache tests and tool | `test/jit/EcoRunCacheTest.cpp` (`run-eco-run-cache-test`), `test/jit/EcoUnitDigestTest.cpp` (`run-eco-unit-digest-test`), `test/eco-run/run_cache_test.py`, `test/scripts/check-run-cache-env.py`, `eco-run-cache-tool` | 13 |
| tiering measurement | `benchmarks/eco-run-r14.py` (`collect`, `rules`), `benchmarks/eco-run-r14-selftest.py`; sessions scratch only (`/tmp/ecorun/14/meas/`; `local-dev/bench-run-history` was removed by the user, 2026-12-17) | 14 |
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
| speculation | `eco::jit::SpeculatePolicy { Default, Off, Plan, Refs }`, `speculatePolicyName`, `parseSpeculatePolicy`, `LowerReason { Start, Eager, Demand, Speculative }`, `currentLoweringReason()`; `UnitState::Held`, `WorkKind::{Publish, Speculative}`, `UnitScheduler::{Lower, Publish, seedSpeculation, speculationNote, absorbFatalOnThisThread, setAfterExitHandler}`, `LowerOutcome`, `LowerResult`, `SpeculationOptions`, `ExitWait`, `SpeculationNote`; `HeldUnit {lowered, bytes}`, `LoweredUnit::diagnostics`, `LazyEngine::{produceHeld, publishHeld, seedSpeculation, speculatePolicy, speculativeThreads, MutatorParked}`, `absorbSpeculativeFatal`, `installDefaultFatalHandlers`; `LazyEngineOptions::{speculate, speculationHeldBytes}`, `LoadOptions::{speculate, speculationHeldBytes}`, `LinkedProgram::{speculate, speculativeThreads}`; `kDefaultSpeculatePolicy`, `kDefaultSpeculationHeldBytes`, `kSpeculativeNice`, `kSpeculationMemoryFloor`, `kSpeculativeJobBytes`, `kSpeculationReach`, `kSpeculationQuiet`, `kSpeculationQuietPercent` (bounded speculation, 2026-12-17), `resolveSpeculatePolicy`, `speculativeThreadCount`, `availableCpuCount`, `availableMemoryBytes`, `setSpeculativePriority` (`EcoSpeculation.h`); `effectiveJitThreads(requested, cpus)`; `CodeSlab::{prepareLink, endLink}` (05 review); `SpeculatePolicy::Refs`, `buildUnitRefs(facts, plan, cancel)`, `UnitScheduler::noteReferences(anchor, depth, unit, refs)`, `SpeculationOptions::buildRefs` (takes the cancel flag); bounded speculation: `SpeculationOptions::{reach, quiet, quietPercent, enterSpeculativeRole}`, `speculationQuietWindow`, `speculationArmed`, `withinSpeculationReach` (`EcoUnitScheduler.h`); from 06's review (done by 07): `inUnitBackendStage()` (`EcoUnitLowering.h`), `SpeculationOptions::refreshAdmission`, `cgroupMemoryHeadroom`, `LazyEngine::speculationNote` | 06 |
| exit hook | `eco_set_before_exit_hook`, `eco_run_before_exit_hook` (`RuntimeExports`) | 06 |
| object transform (either outcome) | `EcoJITOptions::objectTransform` (`eco::jit::ObjectTransform`); `eco::jit::prepareLoweringModule` (05's loader steps 1-4 factored out, for `eco-jit-link-bench`; not 07's `eco::run::prepareProgram`); tests `JitObjectEvents/*` | 11 |
| JITLink layer (GO, provisional, 2026-12-17) | `eco::jit::JITLinkerKind`, `selectJITLinker`, `parseJITLinker`, `defaultJITLinker`, `jitLinkerName`, `EcoJITOptions::{linker, linkPlugins}`, `LinkPluginFactory`, `EcoJIT::{linker, objectLinkingLayer, lljit, linkDataObjects}`, `EcoRunner::Options::linker`; as built: `makeSlabJITLinkMemoryManager(slab, SlabLayout, LinkRecord *)` (packed, not Design 3's `SlabJITLinkMapper`), `LinkRecord` (per `Graph`), `addEcoLinkPlugins`, `kJITLinkDataSliceGlobals` (2000), `ObjectLoweringOptions::{dataSliceGlobals, functionSections}`, `LoweredUnit::moreObjects`, `buildDataUnitModuleFor(..., maxGlobalsPerObject, part)`, `classifyEHFrameSection`, `ehFrameRegistrationCounts`; tests `JitLink/*` | 11 |
| host TLS (GO, 2026-12-17) | `eco::jit::hostTlsOffsets()`, `HostTlsOffsets`, `checkHostTlsOffsets`, `decideHostTls`, `decideHostTlsWith`, `rewriteInlineTlsRelocations`, `EcoJITOptions::hostTls`, `ObjectLoweringOptions::jitInlineTls`; `eco-native-lower-check --jit-inline-tls` | 12 |
| unit cache | `eco::jit::UnitObjectCache`, `CachedKind { CodeUnit, DataUnit }`, `UnitCacheKey` (as built with `objectName`), `CachedUnit`, `Digest`, `HeldCacheEntry` and `HeldUnit::cached` (as built, one entry per object), `kLazyCallFormsVersion`, `eco::run::cache::Cache::processExiting` (called by eco-run's exit path; no `atexit` in the cache); `unitContentDigest`, `encodeUnitFacts`, `decodeUnitFacts`; `appendObjectLoweringKey`, `appendUnitRequestKey`, `appendCodegenKey`; `EngineKeyFacts`, `engineKeyFacts`; namespace `eco::run::cache` (`Cache`); `eco::run::buildId()`, `sharedLibraryIds()`; `eco::EcoTargetIdentity`, `ecoTargetIdentity`; `Make.jitCacheFolder` | 13 |
| tiering (reserved for a later series) | tier-1 body name `__eco_hot.<n>` | 14 |
| backend check | `eco::checkStatepointFramePointers(const llvm::Module &)` | 08 |
| JIT code registry; walk | `Elm::StackUnwind::JitCode::{Kind (Code, Stubs, Resolver), add(lo, hi, kind), remove, contains, kindAt, any}`; `ThreadLocalHeap::setStackWalkFloor`, `ThreadLocalHeap::checkStackWalkHere`, `Elm::checkStackWalkHereIfMutator`; as built also `Elm::StackUnwind::{walkFrames, WalkOptions, WalkEnd, Cursor::Walk, currentThreadStackBounds, privateUnwinderLinked}`, `Elm::StackWalkCheck` (`StackWalkCheck.hpp`), `GCStats::stack_walk` (`StackWalkStats`), target `check-private-unwind` | 08 |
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
| `ECO_RUN_SPECULATE=off\|plan\|refs` | speculation policy when `--speculate` is not given (run-only) | 06 |
| `ECO_RUN_CACHE=0`, `ECO_RUN_CACHE_MAX_SIZE`, `ECO_RUN_CACHE_REPORT` | cache off; cap per directory (default 1 GiB); decision log | 13 |
| `ECO_RUN_CACHE_SEED`, `ECO_RUN_CACHE_PRELOAD` | only if 13's step 10 builds seeding or preload (at most one) | 13 |
| `ECO_RUN_PERF_MAP`, `ECO_RUN_JITDUMP`, `ECO_RUN_DEBUGGER`, `ECO_RUN_CRASH_REPORT` | tooling switches | 15 |
| `ECO_JIT_LINKER=rtdyld\|jitlink` | linker choice (GO; default `jitlink` on Linux x86-64 since 2026-12-17, `rtdyld` elsewhere) | 11 |
| `ECO_JIT_TLS=0` | JIT objects use the call form (GO, 2026-12-17) | 12 |
| `ECO_JIT_TLS_MUSL` | CMake option (default OFF) letting a static musl build try inline TLS (GO, 2026-12-17) | 12 |
| `ECO_GC_WALK_CHECK=1` | run both stack walks and abort on a difference, also at every resolver entry (runtime diagnostic, M27) | 08 |
| `ECO_RUN_EXTRA_FLAGS`, `ECO_RUN_E2E_ENGINE`, `ECO_RUN_E2E_TAG`, `ECO_RUN_E2E_TIMEOUT_SECONDS`, `ECO_RUN_E2E_REAL` | read by the parity runner, its CMake targets and its control wrappers only (M30) | 10 |
| `ECO_RUN_WINDOWS` | CMake option (default ON, U2) building `eco run` on Windows; OFF gives the refusal | 09 |

**Invariant rows** (M1). Acceptance checks grep the row name, not the number. Today's
`design_docs/invariants.csv` ends at HEAP_098, CGEN_101 and SYS_008, so every id below is free.

| id | row name | owner |
|---|---|---|
| HEAP_104 | `ProgramStartOrder` | 02 |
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
| CGEN_105 | `JitLinkLayer` (added 2026-12-17, GO) | 11 |
| CGEN_104 | `JitHostTls` (added 2026-12-17, GO) | 12 |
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
   GOTTPOFF-to-GOTPCREL rewrite inside `linkObject`. Outcome: GO 2026-12-17; inline TLS on Linux x86-64 glibc under JITLink.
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
| 1 | 01 | `eco-run-jit-01-baselines.md` | Benchmark history with start-up, peak and TLS sessions for Hello, Bench and the compiler, dev and optimized, lazy and eager engines and the AOT engines; owns every numeric rule (B-07, T-05, R-12, LZ-S, LZ-L, SP-1..SP-4 via `compare.py`) and the report contract; step 0 is the LLVM rebuild without assertions (U4) | none | measurement | partial. Landed 2026-12-16 on `devbox-i5-12600h` (12 cores; the Xeon's histories are not on this disk), LLVM assertions ON: start-up baseline `20261216-165801-baseline`, Bench work `20261216-170241-baseline-work`, TLS probe `20261216-171317-tls-probe`; R-12 GO (geomean 1.039); predict owed (bootstrap). Remaining: compiler rows, predict and TLS self-build (bootstrap, decision 9) |
| 2 | 02 | `eco-run-jit-02-program-start.md` | One start sequence `eco::runProgram` for every host, stack map before globals; process setup in two parts; `programThread`; `eco_set_guest_argv`; HEAP_104. Landed 2026-12-16; full gate owed. | none | product | partial. Steps 1-7 done; targeted checks green (PS-1..PS-11, SA-1..SA-5, test `--filter codegen` and `--filter elm`, node addons, an AOT executable and eight port-host `.so` programs built by hand). Remaining: `full`, whole `run-aot-e2e`, `--target bootstrap` on the user's go |
| 3 | 03 | `eco-run-jit-03-symbol-table.md` | Generated symbol table, no process search, missing names reported by name, the libcall probe, `check-jit-symbols`, the empty `kEngineSymbols` group; CGEN_102. Done 2026-12-16: 931 archive symbols and 31 libcalls in the table; no process search. | none | product | done. Steps 0-8 landed 2026-12-16; `RuntimeSymbolMap` 8/8, test `--filter codegen` 516/516, `elm` 1933/1933, `eco-` 668/668, `port` 36/36, `platform-services` 26/26, `stress-test -n 10` 115/115, all without `ENABLE_EXPORTS` or kernel whole-archives; `check-jit-symbols` 0 shadowed on `ecoc`, `test`, `stress-test`, 16 intrinsic ops probed. As built: `~EcoJIT` clears the interned table names before destroying the JIT. Full gate (`check`/`full` now run `check-jit-symbols`) on the user's go |
| 4 | 04 | `eco-run-jit-04-multi-section-stackmap.md` | `Elm::StackMap` holds many sections, added from any thread while the mutator runs, two-level snapshots; HEAP_100. Landed 2026-12-16; full gate owed. | none | product | partial. Steps 0-7 done; StackMap 42 cases green, codegen 516/516, elm 1933/1933, eco- 668/668, stress 115/115, TSan churn clean; canary audited. As built: no test hook in shipped code (case 17 uses `RLIMIT_AS`), added sections indexed without `call_once`, duplicate check on borrowed bytes only. Remaining: full gate; V1 and compiler rows (bootstrap); two benchmark thresholds missed (arm 5 `parse_us` 6.2 > 5; `--sections 0` hit +80 ns > +60, a THP effect) for the master's ruling |
| 5 | 05 | `eco-run-jit-05-lazy-engine.md` | The lazy engine: unit plan, unit lowering through the AOT backend, stub block, resolver, scheduler and compile threads, serialised link and publish in one code slab, pinned units, eager mode, unit log, one loader for EcoRunner and `ecoc`; CGEN_103, CGEN_106, HEAP_102. Landed 2026-12-16; EcoRunner and `ecoc -emit=jit` run on it. | 01, 02, 03, 04 | product | partial. Steps 0-14 done; every suite green lazy, `--eager` and one function per unit (elm 1933, codegen 522 also under `ECO_JIT_EAGER=1`, eco- 668, port 37, stress 115 lazy, eager, cap 0 and tiny nursery); AOT objects hash-identical; LZ-S `bench/list` PASS (0.50 dev, 0.30 optimized); JIT E2E wall 98.8 s against 111.3 s; stub call +0.60 ns; eager peak RSS 0.84-0.90 x AOT. Levers round: calls between units through the slot, runtime calls through the GOT, a packed code slab. Decided: `kDefaultUnitMaxOps` = 1024 (step 13.4); `.init_array` for JIT objects; inline assembly fixed for the late-failure fixture. Remaining: acceptance 6 at -O2 (eager JIT code on `bench/ep` 1.245 x AOT, was 1.80; -O0 now 1.095, PASS; residual: 12's TLS call form 13.2 points, 08's GC-walk FDE search about 3.7, 11's direct runtime calls about 1), full gate on the user's go, compiler rows (bootstrap), Mac step |
| 6 | 06 | `eco-run-jit-06-speculative-lowering.md` | Speculative lowering on idle compile threads after `main` (policies `plan`, `refs`), held units linked only on first call, budgets, failure absorption, exit cancellation, five report rows; gates LZ-L; HEAP_103 | 01, 05 | product | partial. Landed 2026-12-17 on `devbox-i5-12600h`, LLVM assertions ON. Decided: `kDefaultJitThreadsCap` stays 8 (SP-2); S = `max(1, (T - 1) / 2)` (SP-4 fallback: 1.98 with S = T - 1, then 1.15); `kSpeculativeJobBytes` = 32 MiB; SP-3 PASS. Step 10 built: `refs` kept as a selectable policy; **SP-1 chose `refs`** (Q 9.72 s against plan's 12.07 s); `kDefaultSpeculatePolicy` stayed `plan` by ruling until the user chose `refs` (U10, 2026-12-17). LZ-L PASS on every Bench work probe both modes; LZ-S PASS `bench/list`, FAIL `hello/run` (plan 1.08 / 1.17, refs 1.21 / 1.49; stop rule; breakdown: one large unit lowered serially right after main, fixed per-unit cost about 10 % of the pauses). Objects equal under off and plan; suites green under off, plan, refs, eager, cap 0. 05's review fixes F1-F4, F7-F9 done. Remaining: hello/run LZ-S, GC counts (07), compiler rows, full gate. **Bounded speculation (2026-12-17):** `refs` reach 3 from first-called units, quiet stop 100 ms or 10 % of the run so far without a first call (every policy), priority lowered before the graph build; jit-core 1.180 -> 1.071 x AOT, self-build 139.3 -> 143.2 s (off 207.4), speculative CPU 364 -> 215 s |
| 7 | 07 | `eco-run-jit-07-host-binary.md` | The `eco-run` executable on 05 and 06: command line, exit statuses, ready file, lowering report at exit, link recipe (`eco`'s malloc, static musl), size record, `run-eco-run-tests`; records B-07, T-05, LZ-S, LZ-L, SP on the compiler; SYS_009 | 01, 02, 03, 05, 06 | product | partial. Landed 2026-12-17: partial (B-07, T-05, compiler rows, Docker check, full gate remain); `eco-run` built in ALL, `run-eco-run-tests` 68/68, SYS_009; links `eco_native_stub.cpp` as an object (no JVM backend). B-07 FAIL (`bench/list` to main 1.31 s against 0.985 s dev, 1.59 against 1.20 s optimized; Hello passes); T-05 FAIL (run time 1.311, lowering 1.70 / 1.25); LZ-S `bench/list` PASS, `hello/run` FAIL at T = 8 (1.24 / 1.25), PASS at T = 12; LZ-L PASS on every Bench work probe (compiler not evaluated); 06's acceptance 9 holds (major GC counts equal, all 0); speculation default on the compiler not evaluated (bootstrap), `plan` unchanged; eco-run size 111.3 MB text+data. Also carried out 06's review fixes S1-S10, S12 (06's "06 review fixes") |
| 8 | 08 | `eco-run-jit-08-jit-frame-walk.md` | Frame-record GC walk over JIT frames, private libunwind for host frames, `JitCode` kinds for slab, stubs and resolver, fatal backend check, differential mode, walk floor, bound A2; HEAP_101. Landed 2026-12-17: partial (A2 on the compiler, Mac step 11, A8-A10/A12 on the user's go, musl/Stage D unverified). | 02, 04, 05, 07 | product | partial. Steps 0-10 and 12 done on `devbox-i5-12600h`, LLVM assertions ON: every leg green lazy, eager and under `ECO_GC_WALK_CHECK=1` (also cap 0 and tiny nursery), `run-eco-run-tests` 68/68, AOT objects identical. On Bench `expr-parser=50000` -O2 the eco-run walk averages 28.9 us against 63.8 us native (0.45 x; A2's bound 1.25 x, measured here on Bench only), with 0 public lookups; run time 44.6 against 44.9 s before (the walk is now 0.1 s of the run; 05's 3.7 points not reproduced on this probe). A1: per-frame cost independent of the FDE count (1.00 x at 200k vs 0), row 2 fails the bench's literal host-frame bound (1.05 against 0.5; 0.15 against the spike's denominator), for the master. Remaining: A2 on the compiler (bootstrap), step 11 (Mac), A8-A10, A12. 08 review fixes W1-W7 done 2026-12-17 (by 09's agent): Outermost below the floor fatal, `initGlobals` under the walk floor, COMDAT groups stripped from the private copy (27 found), sp-monotonic unwinder steps, `LazyEngine::start()` refuses a host without the copy, tests W6/W7 and a floor death test |
| 9 | 09 | `eco-run-jit-09-cli.md` | The `eco run` command: argument split, quiet style, dev and optimized modes, hand-off file, kernel entries, launcher and exec, `ECO_RUN_WINDOWS` (default ON), CLI tests; SYS_010. Landed 2026-12-17: partial (native CLI script needs a bootstrap). | 02, 07, 03 | product | partial. Steps 1-8, 10-12 done on `devbox-i5-12600h`: `eco run` builds through Stage 1 and Stage 2 to the hand-over; `EcoRunLaunch` 18/18 (exec resets the mask and SIGPIPE; failure restores them), `run-eco-run-front-tests` 11/11 (eco-run runs the kept file), `elm-tests` 0 failures, `run-eco-run-tests` 68/68; SYS_010 `ExecHandOver`. Decided by the plan's defaults: `ECO_RUN_WINDOWS` ON; Windows and macOS launchers unverified. As built: the JVM host's `NativeDriver.java` gains the three kernels; licence pins of NativeDriver re-audited (code of the old kernels unchanged). Remaining: `run-eco-run-cli-tests` (bootstrap), Stage 9b and `full` on the user's go, Mac/Windows |
| 10 | 10 | `eco-run-jit-10-parity-gate.md` | Engines `eco-run` and `parity` in the AOT E2E runner, quick leg in `full`, whole-corpus parity, the M35n legs, process tests, negative controls, census; JIT_PARITY_001 | 02, 07, 03, 09, 05, 08, 06 | product (test code) | partial. Landed 2026-12-17 on `devbox-i5-12600h`: engines `eco-run` and `parity`, `--mlir-from=jit`, the six targets, the quick leg in `full` (140 tests in `test/eco-run-quick.txt`, 7 internal families allowlisted), process script, controls, JIT_PARITY_001; the JIT suite runs on the 64 MiB program thread (harness reset moved after the host data, HEAP_007). Validated on samples only (Stage 3 absent): self-test 16/16, controls 9/9, process 5/5, a 14-test sample on both engines and the four mode legs; the sample found printed RSS values differing between runs, masked in 4 tests. Remaining: the whole quick leg in `full`, Gate B2 and its legs, the GC leg, dev mode, `--parity-self`, `run-aot-e2e`, the JIT suite eager, all on the user's go |
| 11 | 11 | `eco-run-jit-11-jitlink.md` | Measures JITLink against RuntimeDyld per unit and up front; either outcome lands the object transform and event tests; on GO, JITLink behind the same interface; CGEN_105 | 01, 07, 03, 10, 04, 05, 08, 06 | measured first | partial. Step 0 on 2026-12-17 (`devbox-i5-12600h`, LLVM assertions ON, Bench and Hello; no compiler MLIR): **GO with configuration B, provisional**. A fails only the up-front item (Bench x2.95 / x2.79: the data unit's 4,579 globals under JITLink's assertion-only quadratic check); B (data unit in slices of at most 2,000 globals) passes all five at -O0 / -O2: up-front x0.91 / x0.89, unit sum x1.14 / x1.10, p99 x0.68 / x0.71, slab x0.99 / x0.98, RSS x1.05 / x1.05, stack 10.7 KiB. Design 3's page-granular layout would fail slab (x4.8 / x7.3), so the JITLink memory manager packs like 05's slab. Steps 0.6, 1, 2, 5 done: JITLink is the default on Linux x86-64 (`ECO_JIT_LINKER=rtdyld` keeps RuntimeDyld; macOS and Windows stay on it), CGEN_105; legs green under JITLink (elm 1935, eager, cap 0 + walk check, stress 115 both heaps, codegen 527, eco- 670, port 38, Jit 59, run-eco-run-tests 68) and under rtdyld; AOT objects identical. For 12: its condition 1 (11 GO) holds, provisionally; open decision 21 is not triggered. Remaining: re-measure on the compiler MLIR and the LLVM without assertions, step 3 (bootstrap), 4 (Docker), 6 (Mac), 7 (after full, bootstrap and Mac). 11 review fixes L1-L4, L7-L11 done 2026-12-17 (by 12's agent; L5, L6 recorded for step 6): init sections refused before the link window, one code graph in flight enforced by the memory manager, `LoadOptions::dataSliceGlobals`, `.init_array.<n>` refused, data slices in input order |
| 12 | 12 | `eco-run-jit-12-tls-fast-paths.md` | Inline TLS in JIT units through a per-unit relocation rewrite, only on 11 GO and R-12 GO; CGEN_104 | 01, 02, 07, 03, 10, 05, 11 (GO), 08 | measured first: GO 2026-12-17, landed | partial. Landed 2026-12-17 on `devbox-i5-12600h`, LLVM assertions ON: step 0 GO (11 GO provisional; R-12 1.039 from `20261216-171317-tls-probe`); units lowered with inline TLS under JITLink on Linux x86-64 glibc, GOTTPOFF rewritten to GOTPCREL in `linkObject`/`linkDataObjects`, the two names absolute at their TP offsets; `ECO_JIT_TLS=0`, RuntimeDyld, macOS, Windows and static musl keep calls; CGEN_104. T-05 run-time arm eco-run / aot 1.289 -> **1.162** (sessions `20261217-063433-l12-before`, `20261217-070240-l12-after`; eco-run itself 0.917 x; still FAIL against 1.10). Every leg green (elm 1935 default, walk check, eager, cap 0, `ECO_JIT_TLS=0`, rtdyld; stress 115 x5; codegen 527; Jit 63); AOT objects identical. Remaining: compiler-sized run and A2 (bootstrap), static musl Docker check (user), `run-jit-run-e2e` (user's go). 12 review fixes T1-T7 done 2026-12-17 (by 13's agent): engines without host TLS refuse every thread-local reference (RuntimeDyld linked them wrong), the add form accepted, program-thread offset check, glibc-only gate, `ECO_JIT_TLS` read once, 17 new tests |
| 13 | 13 | `eco-run-jit-13-warm-start-cache.md` | Per-unit object cache (code units, data unit) keyed by unit content and every option; looked up up front or on first call and in speculative jobs; committed after link by a detached writer; edit reuse by design; JITC_001..003 | 01, 07, 03, 09, 10, 05, 08, 06 (11, 12 if landed) | product | partial. Landed 2026-12-17 on `devbox-i5-12600h`, LLVM assertions ON: one verified file per linked unit (data slices one each under JITLink) keyed by the unit module's BLAKE3, the request, every lowering/codegen field (field counts asserted), linker, TLS flavour and offsets, target, keyed `ECO_*` and build IDs; store only after link by a detached writer dropped at exit; load failure re-lowers (M33g); eviction, prefetch; seeding and preload not built. Decided by the plan's defaults: 1 GiB cap, off on network file systems, on in `eco run`. Cache unit 32/32, digest 10/10, E2E 29/29 in `run-eco-run-tests`, `run-eco-run-cli-tests` 23/23 (bootstrap of 2026-12-17). Also carried out 12's review fixes T1-T7. Remaining: every timing rule of step 9 (not evaluated: external load during the container rebuild; take after the restart on LLVM without assertions with `benchmarks/eco-run-cache-measure.py`), step 10's estimate, static musl / macOS checks, `run-jit-run-e2e` cold/warm on the user's go. 13 review fixes K1-K13 done 2026-12-17 in the restart round (LLVM without assertions): non-blocking opens, `ECO_CAP_INLINE_LIST` a bypass, no store once the keyed environment changed, too-large entries kept, warnings in the facts, only implicated entries deleted, clean-up every run and a whole-directory cap, escaped names, `openat` throughout, a wider env check, real E2E checks; key version 3, facts version 2; cache unit 39/39, digest 11/11, `run-eco-run-tests` 99/0 |
| 14 | 14 | `eco-run-jit-14-tiering-and-speculation.md` | Hot re-lowering (tiering): measurement with rules R-14A-dev and R-14A-opt, decision record, design appendix for a later series; no product code | 01, 07, 05, 08, 06 (and a bootstrap) | measurement | done. Session `20261217-112802-r14-lazy` on `devbox-i5-12600h`, LLVM assertions OFF, JITLink, speculation `plan` (3 threads), `--no-cache`, the compiler's dev and optimized MLIR on P_short (makes Hello) and P_long (self-build), 12 runs plus a dev peak session for (a1). **R-14A-dev GO** (a1 2.07; a2 +50.7 s; a3 143.6 s predicted against 179.9 s; a4 9.9 GiB) and **R-14A-opt GO** (o1 33.6 against 78.1 s; o2 116.8 against 150.1 s; o3 10.1 GiB), both provisional (optimistic model). The finding: lazy `-O2` spends 58 s of a self-build in on-demand `-O2` pauses (16 s at `-O0`), so long `-O2` runs gain only 4-7 % and short ones are 2.3-2.5 x slower. Decision: a later series builds tiering (A-dev and A-opt) from Appendix A, starting with a prototype; tier jobs must not wait for speculation (the held-back `-O2` variant loses both margins), which amends Appendix A.7. Scripts `benchmarks/eco-run-r14.py`, `eco-run-r14-selftest.py`; no product code |
| 15 | 15 | `eco-run-jit-15-tooling-and-release.md` | Perf map, jitdump and gdb registration (JITLink only), crash reporter through stubs and resolver, version string, bundles (musl, macOS, Windows), CI, user page, release checklist; SYS_011, SYS_012 | 01, 02, 07, 03, 09, 10, 05, 11, 13, 08, 06 | product | partial. Landed 2026-12-17 on `devbox-i5-12600h`, LLVM assertions OFF, GO world (JITLink): code map, perf map, jitdump (LLVM's perf plugin by its public constructor, no JITDylib; an unwritable dump directory is a start-up error), gdb registration (eco-run's own heap-copy plugin; default stays auto: Step 6 RSS 1.062 x fails the always-on rule), the crash report through stubs, resolver and compile threads (SYS_011), one version string (`cmake/EcoVersion.cmake`), summary rows out of the percentage base, the slab `--verbose` line, Release strip keeping the two GDB JIT symbols and `install(PROGRAMS)` in the bundles (SYS_012), Docker checks written, `docs/eco-run.md` and the other docs. `run-eco-run-tests` 122/0 (23 new cases), every leg green, AOT objects identical. Review round 2026-12-17: R1-R8 fixed with tests that failed first (thread-id slot lookup, program thread registered before initGlobals, first crash decides, line newline, parked only when parked, perf map O_NOFOLLOW and owner check, SIGXFSZ blocked for tooling writes, jitdump write error at exit a warning that keeps the status, process-wide code-map keys), R9-R12 recorded in docs; `run-eco-run-tests` 129 cases. Remaining: the Docker build, macOS and Windows CI (workflow edits proposed in the plan, not applied), sizes and limits, the bundle parity run, `full` |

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

### Restart round (2026-12-17): LLVM without assertions

The container was restarted with LLVM rebuilt at the same pinned commit (24.0.0git,
`8d4fc8f1d17e`), `llvm-config --assertion-mode` OFF (`LLVM_ENABLE_ABI_BREAKING_CHECKS` 0).
Scratch and logs: `/tmp/ecorun/r1/`.

**Rebuild.** `cmake --preset build` (the pin check passed: "LLVM 24.0.0git at llvm-project
8d4fc8f1... (the pin)"; it does not check the assertion mode). Ninja held the objects current
(the LLVM headers' mtimes are older than the objects), so every Ninja-tracked object that existed
(563 of 570 listed by `ninja -t targets all`, including `eco-stage9.o`, `eco-stage9-quick.o` and
`eco_private_unwind.o`) was deleted and ALL (442 steps) and the test targets rebuilt. Evidence that
nothing stale was linked: `eco-run` now references `llvm::DisableABIBreakingChecks` (the
assertions build references `EnableABIBreakingChecks`), and `eco-run --version` prints LLVM
24.0.0git. About 1,270 untracked `.o` files remain in the build tree (an old `system-kernel-cpp/`
layout, test scratch); no target links them.

**Code change for the new LLVM (one).** `eco-unit-digest-test` failed to link: an `LLVMSupport`
member now references the weak inline `std::string::swap`, which `lld` resolved by extracting a
member of `libEcoProgramLoader.a` (`EcoJIT.cpp.o`) and, through the symbol table, every kernel,
none of which a host without a runtime can satisfy. The test now compiles `EcoUnitDigest.cpp` and
`EcoUnitLoweringKey.cpp` in and links only `MLIRLLVMDialect`, `MLIRParser`, `MLIRIR`, `LLVMSupport`
(`runtime/src/jit/EcoRun.cmake`). No test depended on LLVM assertions.

**Legs** (each once; `/tmp/ecorun/r1/legs.log`, outputs in `/tmp/ecorun/r1/legs/`): elm 1935/1935
under default, `ECO_GC_WALK_CHECK=1`, `ECO_JIT_EAGER=1`, `ECO_JIT_UNIT_MAX_OPS=0`, `ECO_JIT_TLS=0`,
`ECO_JIT_LINKER=rtdyld`; stress 115/115 default and rtdyld, **113/115 with the tiny nursery**;
codegen 527; eco- 670; port 38; Jit 76; Tls 46; Unit 46; StackMap 50; StackUnwind 14;
StackWalkCheck 6; EcoRunLaunch 18; `run-eco-run-tests` 97/0; `run-eco-run-front-tests` 11/11;
`run-eco-run-controls` 9/9; cache unit 32/32; digest 10/10; TSan scheduler driver `ok` (an
LLVM-free g++ build, up to date); `check-jit-symbols`, `check-private-unwind`, env check and its
fixture, TLA canary, kernel licence check rc 0. AOT objects (Bench and HttpEcho, open and closed,
-O0 and -O2, unsplit -O2; `/tmp/ecorun/r1/aot-hashes.txt`) identical over two runs; the earlier
hashes were lost with `/tmp`, so equality with the assertions build is not shown.

**Open: the tiny-nursery socket timeouts.** `stress-elm/EcoSystemSocket.elm` and
`EcoSystemWebSocket.elm` time out (60 s) under `test/support/heap-tiny-nursery.json`, alone as in
the suite; the same leg passed in 13's round at 08:48 (20.8 s for all 115). Diagnosis
(`/tmp/ecorun/r1/diag/`): not a hang; at `-n 10` the socket test takes 7.9 s with 35,916 minor GCs
at about 137 us each (4.9 s), the same under rtdyld, eager, `ECO_JIT_TLS=0` and 1 or 4 minor
threads; linear in `-n` (n = 30: 23.7 s), so `-n 100` needs about 80 s. Every gdb sample of the
program thread is in `NurserySpace::minorGCRegion` scanning the `Registry<StreamPair>` roots
(`StreamPair::forEachWord`, `system-kernel/src/eco-system/Stream/StreamTable.hpp`). That code is
unchanged since 2026-12-16; why the per-minor cost or the number of live pairs grew since the
morning is not established (`perf` is not permitted in the container). Not fixed here: outside the
series and not shown to be caused by the LLVM switch. Resolved below: not a regression.

#### Tiny-nursery socket timeouts (2026-12-17)

**Cause: the leg's command, not the code, the toolchain or the container.** This round's leg
script (`/tmp/ecorun/r1/legs.sh`) runs `stress-test` with its default `-n 100`. The series'
earlier stress runs used `-n 10`, and so, by their peak RSS, did 13's legs at 08:48 (their script
is not kept; `/tmp/ecorun/13/` holds only `legs.log`). Earlier records: 10's "tiny-nursery `stress-test
-n 10` 115/115 in 15.6 s", 11's "`stress-test -n 10` 115/115, tiny nursery 115/115"). The peak RSS
gives it away. `EcoSystemWebSocket` alone at `-n 100` peaks at 3.70 GB (20 waves; the same 3.6 GB
was recorded on 2026-12-02 in `plans/constructor-representation-followups.md`). The r1 legs peak at
3.69 GB (default) and 3.59 GB (tiny). 13's legs peaked at 716 MB and 648 MB, and a `-n 10` run now
at 685 MB and 630 MB. Re-run now with `-n 10` (idle machine, each once): stress 115/115 in 4.35 s,
tiny nursery 115/115 in 14.13 s (`/tmp/ecorun/r2/run/stress-n10.txt`,
`/tmp/ecorun/r2/run/stress-tiny-n10.txt`).

**Why `-n 100` times out under the tiny nursery: slow but correct, and older than the series.**
The program's `async` helper writes one value into a fresh `Stream.Transformation.identity` pair
and never closes it, so the pair is never erased (StreamTable.hpp, "Lifetime"). gdb on the child at
`-n 10`, during the 64 MiB transfer, found 4,005 pairs in `Registry<StreamPair>`: 4,001 open
Identity pairs (200 per wave, 20 waves) and 4 socket channel pairs. Every minor GC calls the
registry's external root scanner over all entries (`Registry.hpp`, `NurseryRegion.cpp`
`minorGCRegion`). Each identity pair costs about 35-40 ns per minor (640-byte `StreamPair`, three
deques). Mean minor time grows with `-n`: 10.7 us at `n = 2`, 134-139 us at 10, 495 us at 30. The
eden is 16 KiB (`alloc_buffer_size`), so the 64 MiB checksummed transfer alone takes about 35,000
minors. The minor count is the same in every run at a given `-n`: 35,916-35,920 at `-n 10`
(669.87 MB allocated). At `-n 100` that is about 40,000 pairs, about 1.5 ms per minor, more than
60 s. On 2026-12-02 (`plans/eco-span-01-core-and-bf-migration.md`) both programs already timed out
at 60 s under a 4-block nursery config. For comparison at `-n 10`: the default heap takes 67 minors
and 1.39 s; `EcoSystemStreamBackpressure` under the tiny nursery takes 226 minors at 7.7 us.

**Exonerated.** (1) The restart round's code: `dcdbe42` (before the restart round), built with the
new toolchain in `/tmp/ecorun/r2/b-dcd` (stress-test only), gives 35,918 minors, 120.7 us mean and
7.38 s at `-n 10` tiny (now: 35,920, 138.8 us, 8.10 s). `EcoSystemWebSocket` default `-n 100`
peaks at 3.70 GB there too. (2) The LLVM no-assert build: the runtime objects build with `-O2 -g
-UNDEBUG` (`ninja -t commands`), and the count and per-pair cost explain the time without it.
(3) The container: `cpu.max` is `max`, `nproc` 12, THP `always`. With THP disabled for the process
(`PR_SET_THP_DISABLE`): 141.5 us, 8.31 s, no change. `strace -c -f` at `-n 2` shows 6,746
`mprotect` and 6,397 `madvise` over 35,033 minors, so no syscall per minor.

**Nothing changed in code or tests.** Decisions for the user: (a) whether the tiny-nursery leg is
`-n 10`, as the series ran it (plans 11-13 print the command without `-n`); (b) whether to file the
pre-existing costs as follow-ups. These are the scanner's O(entries) work on every minor, even for
entries whose words are all old or zero, and the stress program's `async` holding one identity pair
per call for the whole run.

**Bootstrap** (`cmake --build build --target bootstrap`, once, 10:20:50-10:38:24, 17 min 34 s;
`/tmp/ecorun/r1/bootstrap.txt`): rc 0. Stage 4b (JS fixed point) and 8c (native fixed point,
byte-equal ELF) passed; Stage 9b's self-compile to `eco-2` succeeded (no equality check by
design). Stage 5 7:39.38 (10.34 GiB peak), 7a 1:07.60 (7.15 GiB), 7b 0:52.49 (3.35 GiB). Sizes:
`eco` 299,532,112 B, `eco-compiler.mlir` 13,528,309 B, `eco-compiler-boot.mlir` 15,565,464 B.
`run-eco-run-cli-tests` 23/23.

**13 review fixes** K1-K13: all handled, see 13's "13 review fixes".

### Final measurements (2026-12-17, LLVM without assertions)

One-off set of the finished JIT, the current state only (the user's ruling): one number per rule
against its bar, no "before" sessions, no comparison with the numbers recorded in the sub-plans
(those were taken with LLVM assertions ON and stay as historical notes). Scratch, scripts and raw data:
`/tmp/ecorun/final/` (`RESULTS.md` there has the commands, file list and every raw table).

**Method.** This container: i5-12600H, 12 hardware threads, 29 GB RAM; **LLVM assertions OFF**
(`llvm-config --assertion-mode`). Binaries of `/work/build` (preset `build`): `eco-run` 0.3.0
(JITLink, inline TLS, default speculation `plan`, 8 compile threads, every run `--no-cache` except
item 4), `eco-boot-native` (12 workers; dev mode `-O=0`, optimized its defaults), the bootstrapped
`eco` (untimed: the compiler's dev-mode MLIR), `eco-jit-link-bench`. One MLIR per program and mode,
given to every engine: Hello and Bench made by Stage 1 (`--optimize` for optimized), the compiler's
optimized MLIR `eco-compiler-boot.mlir`, its dev MLIR made by `eco make` without `--optimize`.
Probes as 01 D-2 (`compiler/self` and `make-hello` with `--local-package eco/system=...` for every
engine, 14's note). Small direct harness (`bin/startup.py`, `bin/rules.py`), not 01's history:
each row starts at a 1-minute load below 1.5; a command under 10 s is the median of 5 runs, longer
ones one run; first output and exit from the harness's clock, phases from eco-run's lowering report
(`ECO_LOWERING_STATS_CSV`), peak RSS from `/usr/bin/time`. Nothing else ran on the machine, so no
run was repeated. **Output check:** stdout without the GC block (Bench: workload/size/check
columns), `--help`'s stderr, and the created MLIR are byte-identical between AOT, lazy, eager and
every speculation policy for every probe; every self-build wrote `eco-compiler-boot.mlir`'s bytes.
Machine time about 2 h 40 min. Not run by the time bound: Bench's long probes `bench/bt` and
`bench/ep`, SP-2's thread sessions, SP-4, the self-build with the cache, 13's steps 9.4-9.7.

**Summary.**

| rule | value | bar | verdict |
|---|---|---|---|
| T-05 run time (jit-core geomean eco-run / aot) | 1.222 (2026-12-17, bounded speculation, 06's "Bounded speculation": default `refs` **1.071**, off 1.025, old `refs` 1.180 re-taken in that session, 26 workloads x 3 processes; at 4 pinned CPUs 1.024; at -O0 against AOT -O=0 1.045) | <= 1.10 | **FAIL** (2026-12-17: PASS with bounded speculation) |
| T-05 lowering (eager ready / aot lower+link, T = 12) | Hello 0.15 / 0.19; Bench 1.71 / 1.29; compiler 2.94 / 1.52 (dev / opt) | <= 1.10 | **FAIL** |
| B-07 (1) to main | passes Hello; fails Bench (0.962 > 0.873, 1.258 > 1.046 s) and the compiler (14.9 > 5.4, 16.4 > 6.5 s) | 1.5 x (aot parse + pipeline) + 0.25 s | **FAIL** |
| B-07 (2) first output | passes everywhere except the compiler in dev mode (15.07 > 13.34 s, 15.09 > 13.34 s) | aot backend wall + aot first output | **FAIL** |
| LZ-S | Hello 1.102 / 1.276 FAIL; Bench 0.435 / 0.273; compiler `--version` 0.375 / 0.191, `--help` 0.380 / 0.199 | Hello 1.10, Bench 0.80, compiler 0.60 / 0.40 | **FAIL** (Hello only) |
| LZ-L | every work probe passes, `compiler/self` 0.973 / 0.966 | lazy <= 1.10 x eager + 0.25 s | **PASS** |
| SP-1 | both `plan` and `refs` pass (a)-(c) on the probes run; Q(refs) / Q(plan) = 0.940 | refs iff <= 0.97 | **refs** (with the compiler; `bench/bt`, `bench/ep` not run) |
| SP-3 (refs, the SP-1 choice) | longest exit wait 0.239 s (plan: 0.008 s) | <= 0.5 s | **PASS** |
| SP-2, SP-4 | not run | | **not evaluated** |
| 13 step 9.2 targets | 3 of 12 pass (compiler warm cost at -O0 and -O2, miss cost at -O2) | see item 4 | **FAIL** |
| 13 step 9.3 entry kinds | the cold data-unit production time is not in the report | | **not evaluated** |
| 11 step 0 (JITLink, compiler MLIR) | A fails only RSS (x1.111 / x1.125); B passes all five at -O0 and -O2 | 1.5 / 1.5 / 1.5 / 1.10 / 1.10, 256 KiB | **GO with configuration B** |
| 3.1.8 memory: eager <= 1.3 x AOT lowering peak | 0.97-1.10 (T = 12 rows) | 1.3 | **PASS** |
| 3.1.8 memory: lazy (speculation) <= 1.10 x eager | 0.74-1.02 | 1.10 | **PASS** |

#### 1. Run time, JIT against AOT (T-05 run-time arm)

`examples/benchmarks/run.mjs --skip-elm --skip-js --warmup 1 --runs 5` on the 26 `jit-core`
workloads at the native sizes, one fresh process per workload, every engine on the same
`bench-opt.mlir`: `aot` = `eco-boot-native <mlir>`; `eco-run` = eco-run's defaults (lazy, `plan`)
with `--no-cache`; `eco-run --eager`; and, for information, `eco-run --speculate=off`. Each engine
started at load below 1.5 (0.20, 0.72, 1.36, 1.38). Same ok set (26/26) and sizes everywhere.

| geomean vs aot | alloc (9) | closure (5) | numeric (5) | kernel (7) | overall | > 1.10 |
|---|---|---|---|---|---|---|
| eco-run (default: lazy, `plan`) | 1.201 | 1.204 | 1.223 | 1.263 | **1.222** | 25 of 26 |
| eco-run `--eager` | 1.103 | 1.115 | 1.057 | 1.145 | 1.108 | 11 |
| eco-run `--speculate=off` (information) | 1.049 | 1.049 | 1.058 | 1.023 | 1.044 | 7 |

| workload | category | size | aot ms | eco-run ms | eager ms | off ms | eco-run / aot | eager / aot | off / aot |
|---|---|---|---|---|---|---|---|---|---|
| binary-trees | alloc | 1100 | 115 | 127 | 115 | 119 | 1.104 | 1.000 | 1.035 |
| list-map | alloc | 2600000 | 54 | 66 | 55 | 56 | 1.222 | 1.019 | 1.037 |
| list-fold | alloc | 4400000 | 36 | 43 | 45 | 38 | 1.194 | 1.250 | 1.056 |
| list-prepend-append | alloc | 2000000 | 60 | 83 | 69 | 64 | 1.383 | 1.150 | 1.067 |
| dict | alloc | 350000 | 143 | 169 | 155 | 151 | 1.182 | 1.084 | 1.056 |
| set-algebra | alloc | 70000 | 115 | 133 | 131 | 123 | 1.157 | 1.139 | 1.070 |
| merkletrees | alloc | 16 | 176 | 214 | 193 | 182 | 1.216 | 1.097 | 1.034 |
| ctor-tokens | alloc | 2000000 | 25 | 31 | 27 | 26 | 1.240 | 1.080 | 1.040 |
| hashed-spine | alloc | 2600000 | 47 | 53 | 53 | 50 | 1.128 | 1.128 | 1.064 |
| kernel-callbacks | closure | 820000 | 93 | 101 | 98 | 97 | 1.086 | 1.054 | 1.043 |
| hot-lambda | closure | 4100000 | 111 | 126 | 121 | 114 | 1.135 | 1.090 | 1.027 |
| cb-list-filter-pap | closure | 450 | 59 | 76 | 72 | 68 | 1.288 | 1.220 | 1.153 |
| array-map-captured | closure | 600000 | 27 | 32 | 29 | 27 | 1.185 | 1.074 | 1.000 |
| dc-list-mapn | closure | 1000000 | 55 | 74 | 63 | 57 | 1.345 | 1.145 | 1.036 |
| fib | numeric | 39 | 134 | 162 | 132 | 136 | 1.209 | 0.985 | 1.015 |
| nbody | numeric | 440000 | 120 | 134 | 125 | 125 | 1.117 | 1.042 | 1.042 |
| mandelbrot | numeric | 2200 | 200 | 243 | 200 | 205 | 1.215 | 1.000 | 1.025 |
| spectral-norm | numeric | 1400 | 95 | 111 | 102 | 103 | 1.168 | 1.074 | 1.084 |
| matmul | numeric | 250 | 96 | 137 | 115 | 108 | 1.427 | 1.198 | 1.125 |
| string-append | kernel | 300000 | 75 | 94 | 90 | 77 | 1.253 | 1.200 | 1.027 |
| string-search-split-rope | kernel | 2900 | 81 | 96 | 89 | 82 | 1.185 | 1.099 | 1.012 |
| json | kernel | 25000 | 62 | 86 | 75 | 64 | 1.387 | 1.210 | 1.032 |
| base64 | kernel | 770000 | 115 | 151 | 129 | 116 | 1.313 | 1.122 | 1.009 |
| word-freq | kernel | 220000 | 117 | 131 | 127 | 119 | 1.120 | 1.085 | 1.017 |
| bytes-dynamic | kernel | 840000 | 94 | 128 | 114 | 98 | 1.362 | 1.213 | 1.043 |
| seqdict-int | kernel | 200000 | 82 | 102 | 90 | 82 | 1.244 | 1.098 | 1.000 |

Per-process peak RSS, median over the 26 workloads: aot 337 MiB, eco-run 715 MiB, eager 824 MiB,
off 744 MiB.

**What the numbers say.** The JIT's code is close to AOT's: with speculation off, the same lazy
engine runs at 1.044 (7 workloads above 1.10, the worst 1.153). The default fails because of
speculation, not the code: each run.mjs process is a fresh eco-run whose speculative jobs keep 3 of
the 8 compile threads lowering at -O2 through the warm-up and the five timed runs (25-250 ms each),
so the timed runs share the machine with the engine's own background lowering (the machine's load
rose to 3-7 during the default and eager sessions, from the processes themselves). `--eager` (1.108)
pays the same in a smaller form: its 8 threads lower every unit before `main`, which ends before the
timed runs, so what remains is code placement and the stub calls between units. The run-time arm
judges a 0.1 s workload in a process that has just started; it does not measure steady-state code
quality, which `--speculate=off` shows to be within the bar.

#### 2. Start-up (B-07, LZ-S; first output)

Rows: AOT (`eco-boot-native` lowering and link, then the executable), `eco-run` lazy and `--eager`,
no cache, default threads (8) and policy. Lowering report phases in the phase table below.

B-07:

| probe | mode | eco-run to main s | bar (1) s | (1) | eco-run first output s | bar (2) s | (2) |
|---|---|---|---|---|---|---|---|
| hello/run | dev | 0.030 | 0.276 | PASS | 0.064 | 0.372 | PASS |
| hello/run | opt | 0.039 | 0.277 | PASS | 0.154 | 0.578 | PASS |
| bench/list | dev | 0.962 | 0.873 | FAIL | 1.224 | 1.607 | PASS |
| bench/list | opt | 1.258 | 1.046 | FAIL | 2.180 | 5.197 | PASS |
| compiler/version | dev | 14.871 | 5.403 | FAIL | 15.071 | 13.341 | FAIL |
| compiler/version | opt | 16.355 | 6.491 | FAIL | 17.133 | 51.038 | PASS |
| compiler/help | dev | 14.656 | 5.403 | FAIL | 15.085 | 13.341 | FAIL |
| compiler/help | opt | 16.236 | 6.491 | FAIL | 17.845 | 51.037 | PASS |

LZ-S (short probes) and LZ-L (work probes), lazy against eager of the same MLIR:

| probe | class | mode | lazy exit s | eager exit s | lazy / eager | bar | verdict |
|---|---|---|---|---|---|---|---|
| hello/run | short | dev | 0.078 | 0.070 | 1.102 | 1.10 | FAIL |
| hello/run | short | opt | 0.165 | 0.129 | 1.276 | 1.10 | FAIL |
| bench/list | short | dev | 1.256 | 2.890 | 0.435 | 0.80 | PASS |
| bench/list | short | opt | 2.206 | 8.077 | 0.273 | 0.80 | PASS |
| compiler/version | short | dev | 15.158 | 40.393 | 0.375 | 0.60 | PASS |
| compiler/version | short | opt | 17.244 | 90.390 | 0.191 | 0.40 | PASS |
| compiler/help | short | dev | 15.174 | 39.951 | 0.380 | 0.60 | PASS |
| compiler/help | short | opt | 17.962 | 90.437 | 0.199 | 0.40 | PASS |
| bench/ep1 | work | dev | 1.989 | 3.291 | 0.605 (bar 3.870 s) | 1.10 x + 0.25 | PASS |
| bench/ep1 | work | opt | 3.302 | 8.277 | 0.399 (bar 9.355 s) | 1.10 x + 0.25 | PASS |
| compiler/make-hello | work | dev | 32.699 | 40.087 | 0.816 (bar 44.345 s) | 1.10 x + 0.25 | PASS |
| compiler/make-hello | work | opt | 76.422 | 90.407 | 0.845 (bar 99.698 s) | 1.10 x + 0.25 | PASS |
| compiler/self | work | dev | 176.332 | 181.252 | 0.973 (bar 199.627 s) | 1.10 x + 0.25 | PASS |
| compiler/self | work | opt | 144.855 | 149.960 | 0.966 (bar 165.206 s) | 1.10 x + 0.25 | PASS |

AOT rows (lowering = `eco-boot-native` wall including link; probes = the executable):

| row | mode | reps | wall / exit s | first output s | RSS MiB | parse s | pipeline s | LLVM backend s | partition CPU-s | link s |
|---|---|---|---|---|---|---|---|---|---|---|
| Hello lowering | dev | 5 | 0.364 | | 101 | 0.004 | 0.013 | 0.052 | - | 0.287 |
| Hello lowering | opt | 5 | 0.570 | | 108 | 0.008 | 0.011 | 0.262 | - | 0.282 |
| Bench lowering | dev | 5 | 1.596 | | 561 | 0.053 | 0.362 | 0.716 | 6.890 | 0.452 |
| Bench lowering | opt | 5 | 5.188 | | 580 | 0.062 | 0.469 | 4.197 | 43.892 | 0.448 |
| compiler lowering | dev | 1 | 13.330 | | 2848 | 0.500 | 2.935 | 7.992 | 82.826 | 1.872 |
| compiler lowering | opt | 1 | 51.027 | | 3418 | 0.603 | 3.558 | 44.984 | 478.670 | 1.852 |
| hello/run | dev / opt | 5 | 0.010 / 0.009 | 0.008 / 0.007 | 20 / 20 | | | | | |
| bench/list | dev / opt | 5 | 0.013 / 0.012 | 0.010 / 0.010 | 28 / 27 | | | | | |
| bench/ep1 | dev / opt | 5 | 0.368 / 0.148 | 0.364 / 0.144 | 233 / 230 | | | | | |
| compiler/version | dev / opt | 5 | 0.012 / 0.013 | 0.010 / 0.011 | 33 / 32 | | | | | |
| compiler/help | dev / opt | 5 | 0.013 / 0.012 | 0.011 / 0.010 | 35 / 33 | | | | | |
| compiler/make-hello | dev / opt | 5 | 0.353 / 0.238 | 0.084 / 0.070 | 407 / 368 | | | | | |
| compiler/self | dev / opt | 1 | 139.006 / 56.653 | 0.167 / 0.136 | 7450 / 7171 | | | | | |

eco-run phase table (every row of items 2, 3 and 5; seconds; units n/CPU-s summed over threads;
pauses n/s; speculation units lowered/used/unused; RSS MiB):

| probe | mode | engine | flags | reps | exit | first out | to main | parse | pipeline | plan | link+load | units < main | units > main | pauses | spec u/used/unused | exit wait | RSS |
|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|
| hello/run | dev | lazy |  | 5 | 0.078 | 0.064 | 0.030 | 0.003 | 0.011 | 0.001 | 0.004 | 2/0.006 | 32/0.086 | 32/0.033 | 54/23/31 | 0.004 | 89 |
| hello/run | dev | eager |  | 5 | 0.070 | 0.063 | 0.057 | 0.003 | 0.016 | 0.001 | 0.012 | 74/0.176 | 0/0.000 | 0/0.000 | 0/0/0 | 0.000 | 94 |
| bench/list | dev | lazy |  | 5 | 1.256 | 1.224 | 0.962 | 0.080 | 0.550 | 0.038 | 0.033 | 2/0.004 | 47/0.263 | 47/0.266 | 505/0/505 | 0.001 | 346 |
| bench/list | dev | eager |  | 5 | 2.890 | 2.871 | 2.864 | 0.078 | 0.575 | 0.039 | 1.142 | 6783/14.839 | 0/0.000 | 0/0.000 | 0/0/0 | 0.000 | 426 |
| bench/ep1 | dev | lazy |  | 5 | 1.989 | 1.936 | 0.969 | 0.076 | 0.548 | 0.040 | 0.065 | 2/0.004 | 236/0.615 | 236/0.571 | 1556/32/1524 | 0.001 | 583 |
| bench/ep1 | dev | eager |  | 5 | 3.291 | 3.270 | 2.866 | 0.071 | 0.556 | 0.038 | 1.165 | 6783/15.090 | 0/0.000 | 0/0.000 | 0/0/0 | 0.000 | 616 |
| hello/run | opt | lazy |  | 5 | 0.165 | 0.154 | 0.039 | 0.003 | 0.017 | 0.001 | 0.005 | 2/0.009 | 23/0.273 | 23/0.113 | 59/19/40 | 0.000 | 96 |
| hello/run | opt | eager |  | 5 | 0.129 | 0.124 | 0.116 | 0.004 | 0.014 | 0.001 | 0.011 | 65/0.537 | 0/0.000 | 0/0.000 | 0/0/0 | 0.000 | 107 |
| bench/list | opt | lazy |  | 5 | 2.206 | 2.180 | 1.258 | 0.094 | 0.757 | 0.044 | 0.035 | 2/0.008 | 34/0.913 | 34/0.918 | 239/0/239 | 0.003 | 417 |
| bench/list | opt | eager |  | 5 | 8.077 | 8.056 | 8.048 | 0.104 | 0.759 | 0.043 | 1.394 | 6652/54.132 | 0/0.000 | 0/0.000 | 0/0/0 | 0.000 | 502 |
| bench/ep1 | opt | lazy |  | 5 | 3.302 | 3.206 | 1.206 | 0.094 | 0.713 | 0.043 | 0.055 | 2/0.008 | 139/1.952 | 139/1.863 | 721/6/715 | 0.004 | 628 |
| bench/ep1 | opt | eager |  | 5 | 8.277 | 8.253 | 8.088 | 0.097 | 0.758 | 0.050 | 1.400 | 6652/54.435 | 0/0.000 | 0/0.000 | 0/0/0 | 0.000 | 708 |
| compiler/version | dev | lazy |  | 1 | 15.158 | 15.071 | 14.871 | 0.765 | 4.997 | 0.385 | 0.401 | 2/0.080 | 132/0.361 | 132/0.206 | 342/60/282 | 0.001 | 2254 |
| compiler/version | dev | eager |  | 1 | 40.393 | 40.296 | 40.289 | 0.803 | 5.078 | 0.378 | 16.325 | 76946/200.433 | 0/0.000 | 0/0.000 | 0/0/0 | 0.000 | 3000 |
| compiler/help | dev | lazy |  | 1 | 15.174 | 15.085 | 14.656 | 0.757 | 5.032 | 0.385 | 0.426 | 2/0.083 | 222/0.591 | 222/0.435 | 752/60/692 | 0.002 | 2265 |
| compiler/help | dev | eager |  | 1 | 39.951 | 39.853 | 39.844 | 0.769 | 5.034 | 0.379 | 16.201 | 76946/199.392 | 0/0.000 | 0/0.000 | 0/0/0 | 0.000 | 3011 |
| compiler/make-hello | dev | lazy |  | 1 | 32.699 | 20.345 | 14.659 | 0.773 | 4.924 | 0.375 | 2.554 | 2/0.086 | 15113/30.707 | 15113/17.336 | 21474/4894/16580 | 0.000 | 3129 |
| compiler/make-hello | dev | eager |  | 1 | 40.087 | 39.676 | 39.589 | 0.760 | 4.951 | 0.385 | 16.133 | 76946/199.311 | 0/0.000 | 0/0.000 | 0/0/0 | 0.000 | 3211 |
| compiler/self | dev | lazy |  | 1 | 176.332 | 20.629 | 14.584 | 0.761 | 4.970 | 0.382 | 3.373 | 2/0.078 | 23310/44.344 | 23310/17.819 | 66785/13151/53634 | 0.000 | 10183 |
| compiler/self | dev | eager |  | 1 | 181.252 | 39.447 | 39.292 | 0.757 | 4.996 | 0.381 | 15.946 | 76946/197.214 | 0/0.000 | 0/0.000 | 0/0/0 | 0.000 | 10218 |
| compiler/version | opt | lazy |  | 1 | 17.244 | 17.133 | 16.355 | 0.879 | 5.854 | 0.441 | 0.410 | 2/0.084 | 92/1.300 | 92/0.787 | 216/49/167 | 0.007 | 2595 |
| compiler/version | opt | eager |  | 1 | 90.390 | 90.272 | 90.265 | 0.892 | 5.865 | 0.424 | 19.526 | 74265/588.833 | 0/0.000 | 0/0.000 | 0/0/0 | 0.000 | 3492 |
| compiler/help | opt | lazy |  | 1 | 17.962 | 17.845 | 16.236 | 0.899 | 5.864 | 0.415 | 0.409 | 2/0.085 | 150/2.100 | 150/1.624 | 455/50/405 | 0.008 | 2598 |
| compiler/help | opt | eager |  | 1 | 90.437 | 90.324 | 90.318 | 0.920 | 5.878 | 0.421 | 19.598 | 74265/591.964 | 0/0.000 | 0/0.000 | 0/0/0 | 0.000 | 3439 |
| compiler/make-hello | opt | lazy |  | 1 | 76.422 | 32.987 | 16.632 | 0.905 | 5.865 | 0.411 | 2.174 | 2/0.094 | 9036/103.491 | 9036/59.275 | 13042/2567/10475 | 0.006 | 3171 |
| compiler/make-hello | opt | eager |  | 1 | 90.407 | 90.081 | 90.013 | 0.883 | 5.911 | 0.424 | 19.580 | 74265/588.294 | 0/0.000 | 0/0.000 | 0/0/0 | 0.000 | 3660 |
| compiler/self | opt | lazy |  | 1 | 144.855 | 33.140 | 16.372 | 0.884 | 5.935 | 0.420 | 3.112 | 2/0.098 | 14340/153.989 | 14340/58.164 | 62460/6070/56390 | 0.001 | 10264 |
| compiler/self | opt | eager |  | 1 | 149.960 | 89.953 | 89.821 | 0.876 | 5.860 | 0.420 | 19.483 | 74265/588.131 | 0/0.000 | 0/0.000 | 0/0/0 | 0.000 | 10438 |
| hello/run | dev | eager | --jit-threads=12 | 5 | 0.072 | 0.065 | 0.057 | 0.003 | 0.011 | 0.001 | 0.014 | 74/0.214 | 0/0.000 | 0/0.000 | 0/0/0 | 0.000 | 98 |
| bench/list | dev | eager | --jit-threads=12 | 5 | 2.764 | 2.746 | 2.736 | 0.073 | 0.552 | 0.037 | 1.322 | 6783/21.247 | 0/0.000 | 0/0.000 | 0/0/0 | 0.000 | 449 |
| compiler/version | dev | eager | --jit-threads=12 | 1 | 39.353 | 39.254 | 39.243 | 0.739 | 4.947 | 0.389 | 18.800 | 76946/293.879 | 0/0.000 | 0/0.000 | 0/0/0 | 0.000 | 3138 |
| hello/run | opt | eager | --jit-threads=12 | 5 | 0.125 | 0.120 | 0.111 | 0.003 | 0.012 | 0.001 | 0.015 | 65/0.602 | 0/0.000 | 0/0.000 | 0/0/0 | 0.000 | 114 |
| bench/list | opt | eager | --jit-threads=12 | 5 | 6.702 | 6.681 | 6.674 | 0.097 | 0.721 | 0.042 | 1.679 | 6652/65.261 | 0/0.000 | 0/0.000 | 0/0/0 | 0.000 | 548 |
| compiler/version | opt | eager | --jit-threads=12 | 1 | 77.634 | 77.517 | 77.511 | 0.857 | 5.683 | 0.414 | 24.952 | 74265/737.289 | 0/0.000 | 0/0.000 | 0/0/0 | 0.000 | 3598 |
| hello/run | dev | lazy | --speculate=off | 5 | 0.128 | 0.110 | 0.033 | 0.002 | 0.014 | 0.001 | 0.005 | 2/0.006 | 32/0.080 | 32/0.084 | 0/0/0 | 0.000 | 90 |
| bench/list | dev | lazy | --speculate=off | 5 | 1.190 | 1.167 | 0.923 | 0.072 | 0.529 | 0.034 | 0.031 | 2/0.005 | 47/0.243 | 47/0.248 | 0/0/0 | 0.000 | 359 |
| bench/ep1 | dev | lazy | --speculate=off | 5 | 1.924 | 1.868 | 0.942 | 0.072 | 0.514 | 0.034 | 0.059 | 2/0.006 | 236/0.565 | 236/0.585 | 0/0/0 | 0.000 | 551 |
| compiler/version | dev | lazy | --speculate=off | 1 | 14.763 | 14.683 | 14.344 | 0.725 | 4.793 | 0.379 | 0.387 | 2/0.077 | 132/0.330 | 132/0.342 | 0/0/0 | 0.000 | 2265 |
| compiler/help | dev | lazy | --speculate=off | 1 | 15.173 | 15.093 | 14.548 | 0.733 | 4.744 | 0.381 | 0.414 | 2/0.080 | 222/0.531 | 222/0.553 | 0/0/0 | 0.000 | 2271 |
| compiler/make-hello | dev | lazy | --speculate=off | 1 | 43.870 | 20.640 | 14.548 | 0.744 | 4.929 | 0.377 | 2.381 | 2/0.083 | 15113/27.258 | 15113/28.761 | 0/0/0 | 0.000 | 2776 |
| compiler/self | dev | lazy | --speculate=off | 1 | 199.695 | 20.729 | 14.400 | 0.735 | 4.812 | 0.398 | 3.640 | 2/0.088 | 23310/40.644 | 23310/43.334 | 0/0/0 | 0.000 | 9829 |
| hello/run | opt | lazy | --speculate=off | 5 | 0.310 | 0.296 | 0.030 | 0.002 | 0.012 | 0.001 | 0.004 | 2/0.008 | 23/0.264 | 23/0.267 | 0/0/0 | 0.000 | 97 |
| bench/list | opt | lazy | --speculate=off | 5 | 2.078 | 2.056 | 1.219 | 0.099 | 0.713 | 0.039 | 0.033 | 2/0.009 | 34/0.831 | 34/0.835 | 0/0/0 | 0.000 | 416 |
| bench/ep1 | opt | lazy | --speculate=off | 5 | 3.117 | 3.017 | 1.196 | 0.087 | 0.705 | 0.041 | 0.045 | 2/0.008 | 139/1.752 | 139/1.760 | 0/0/0 | 0.000 | 626 |
| compiler/version | opt | lazy | --speculate=off | 1 | 17.430 | 17.344 | 16.167 | 0.868 | 5.687 | 0.418 | 0.405 | 2/0.089 | 92/1.171 | 92/1.185 | 0/0/0 | 0.000 | 2600 |
| compiler/help | opt | lazy | --speculate=off | 1 | 18.101 | 18.011 | 16.144 | 0.856 | 5.606 | 0.407 | 0.414 | 2/0.085 | 150/1.858 | 150/1.875 | 0/0/0 | 0.000 | 2609 |
| compiler/make-hello | opt | lazy | --speculate=off | 1 | 103.231 | 30.324 | 15.894 | 0.859 | 5.674 | 0.397 | 1.961 | 2/0.088 | 9036/86.010 | 9036/86.927 | 0/0/0 | 0.000 | 3112 |
| compiler/self | opt | lazy | --speculate=off | 1 | 204.932 | 31.465 | 16.728 | 0.909 | 6.073 | 0.438 | 2.794 | 2/0.080 | 14340/127.921 | 14340/129.642 | 0/0/0 | 0.000 | 9997 |
| hello/run | dev | lazy | --speculate=refs | 5 | 0.083 | 0.076 | 0.033 | 0.003 | 0.013 | 0.001 | 0.004 | 2/0.004 | 32/0.072 | 32/0.034 | 68/28/40 | 0.000 | 88 |
| bench/list | dev | lazy | --speculate=refs | 5 | 1.122 | 1.099 | 0.933 | 0.073 | 0.531 | 0.035 | 0.030 | 2/0.004 | 47/0.269 | 47/0.163 | 339/32/307 | 0.001 | 353 |
| bench/ep1 | dev | lazy | --speculate=refs | 5 | 1.690 | 1.647 | 0.958 | 0.081 | 0.543 | 0.036 | 0.052 | 2/0.005 | 236/0.570 | 236/0.260 | 1196/180/1016 | 0.004 | 561 |
| compiler/version | dev | lazy | --speculate=refs | 1 | 14.367 | 14.290 | 13.999 | 0.717 | 4.682 | 0.385 | 0.376 | 2/0.074 | 132/0.374 | 132/0.292 | 502/61/441 | 0.004 | 2266 |
| compiler/help | dev | lazy | --speculate=refs | 1 | 14.734 | 14.654 | 14.273 | 0.737 | 4.745 | 0.370 | 0.397 | 2/0.081 | 222/0.582 | 222/0.383 | 660/116/544 | 0.004 | 2273 |
| compiler/make-hello | dev | lazy | --speculate=refs | 1 | 28.705 | 17.319 | 14.317 | 0.751 | 4.742 | 0.381 | 2.159 | 2/0.080 | 15113/29.357 | 15113/13.755 | 28195/10569/17626 | 0.002 | 2776 |
| compiler/self | dev | lazy | --speculate=refs | 1 | 170.260 | 17.616 | 14.336 | 0.746 | 4.788 | 0.403 | 2.897 | 2/0.081 | 23310/42.987 | 23310/10.898 | 73338/19704/53634 | 0.000 | 10395 |
| hello/run | opt | lazy | --speculate=refs | 5 | 0.181 | 0.174 | 0.033 | 0.002 | 0.013 | 0.001 | 0.004 | 2/0.008 | 23/0.273 | 23/0.136 | 59/19/40 | 0.000 | 96 |
| bench/list | opt | lazy | --speculate=refs | 5 | 1.633 | 1.611 | 1.171 | 0.093 | 0.694 | 0.041 | 0.031 | 2/0.010 | 34/0.932 | 34/0.438 | 190/22/168 | 0.001 | 413 |
| bench/ep1 | opt | lazy | --speculate=refs | 5 | 2.257 | 2.238 | 1.170 | 0.089 | 0.687 | 0.039 | 0.046 | 2/0.008 | 139/2.007 | 139/0.909 | 658/84/574 | 0.001 | 630 |
| compiler/version | opt | lazy | --speculate=refs | 1 | 16.779 | 16.684 | 15.916 | 0.848 | 5.668 | 0.412 | 0.399 | 2/0.084 | 92/1.312 | 92/0.777 | 279/45/234 | 0.003 | 2605 |
| compiler/help | opt | lazy | --speculate=refs | 1 | 17.245 | 17.160 | 16.061 | 0.860 | 5.660 | 0.417 | 0.406 | 2/0.085 | 150/2.070 | 150/1.095 | 406/82/324 | 0.000 | 2604 |
| compiler/make-hello | opt | lazy | --speculate=refs | 1 | 65.325 | 24.844 | 16.064 | 0.853 | 5.691 | 0.422 | 1.841 | 2/0.083 | 9036/100.270 | 9036/48.567 | 24621/5559/19062 | 0.160 | 3137 |
| compiler/self | opt | lazy | --speculate=refs | 1 | 137.535 | 25.780 | 16.854 | 0.907 | 6.108 | 0.421 | 2.642 | 2/0.091 | 14340/149.301 | 14340/50.779 | 60354/10016/50338 | 0.239 | 10400 |

**What the numbers say.** *B-07 (1)* fails on Bench and the compiler because eco-run's up-front
work is larger than the AOT front half the bar allows. Bench: the MLIR pipeline alone is 0.550 /
0.757 s against eco-boot-native's 0.362 / 0.469 s (1.5-1.6 x) and 0.26 / 0.32 s more go
outside the reported phases. The compiler: of 14.87 s (dev) to `main`, the report names parse 0.77,
pipeline 5.00 (AOT 2.94), unit plan 0.39, link 0.40 and units 0.08 s; **about 8.2 s is in no
reported phase** (16.4 s optimized: about 8.7 s). A flat `perf` profile of one untimed run
(`raw/perf-compiler-dev-version.txt`, diagnostic only) shows MLIR walks, symbol-use walks,
`Operation::clone`/`Region::cloneInto`, attribute uniquing and glibc malloc/free, with no single eco
function dominant; which engine step holds the 8 s is not established (the report lacks a phase
for it, a gap in the lowering report itself). The compiler's first output in dev mode (15.07 s)
misses (2) because AOT dev lowering is quick (13.33 s). *LZ-S* fails only on Hello: at -O2 the lazy
run takes its 23 units as serial pauses after `main` (0.113 s of pauses), where eager lowers 65 units
on 8 threads before `main` (0.537 CPU-s; at `main` after 0.116 s); at -O0 it misses by 0.002 s (1.102). On
everything bigger lazy wins clearly (the compiler 0.19-0.38). *LZ-L* holds everywhere, the
self-build at 0.97: lazy pays 23,310 / 14,340 pauses (17.8 s at -O0, 58.2 s at -O2) but lowers only
23,310 of 76,946 / 14,340 of 74,265 units (44 / 154 CPU-s against eager's 197 / 588).

#### 3. Lowering cost (T-05 lowering arm)

Eager with `--jit-threads=12` (eco-boot-native's 12 workers), ready to run = `to_main - Runtime start`,
against `eco-boot-native`'s wall (lower + link) of item 2:

| program | mode | eager ready s | aot lower + link s | ratio | verdict | eager parse / pipeline / plan / link+load s / unit CPU-s | aot parse / pipeline / backend s / partition CPU-s / link s |
|---|---|---|---|---|---|---|---|
| Hello | dev | 0.055 | 0.364 | 0.150 | PASS | 0.003 / 0.011 / 0.001 / 0.014 / 0.214 | 0.004 / 0.013 / 0.052 / - / 0.287 |
| Hello | opt | 0.108 | 0.570 | 0.190 | PASS | 0.003 / 0.012 / 0.001 / 0.015 / 0.602 | 0.008 / 0.011 / 0.262 / - / 0.282 |
| Bench | dev | 2.734 | 1.596 | 1.712 | FAIL | 0.073 / 0.552 / 0.037 / 1.322 / 21.247 | 0.053 / 0.362 / 0.716 / 6.890 / 0.452 |
| Bench | opt | 6.673 | 5.188 | 1.286 | FAIL | 0.097 / 0.721 / 0.042 / 1.679 / 65.261 | 0.062 / 0.469 / 4.197 / 43.892 / 0.448 |
| compiler | dev | 39.242 | 13.330 | 2.944 | FAIL | 0.739 / 4.947 / 0.389 / 18.800 / 293.879 | 0.500 / 2.935 / 7.992 / 82.826 / 1.872 |
| compiler | opt | 77.510 | 51.027 | 1.519 | FAIL | 0.857 / 5.683 / 0.414 / 24.952 / 737.289 | 0.603 / 3.558 / 44.984 / 478.670 / 1.852 |

**What the numbers say.** Three costs, all per unit: (a) the unit work is 3.1-3.5 x AOT's partition
work at -O0 (294 against 83 CPU-s on the compiler: 76,946 units against EcoSplit's 48 partitions) and
1.5 x at -O2 (737 against 479 CPU-s); (b) `JIT link + load` is 18.8 / 25.0 s on the compiler against
AOT's 1.9 s link (item 6 puts JITLink's own work, data + units + stubs, at about 5.2 s on one thread;
the other 14-20 s are outside what the bench measures: the engine's per-unit load and publish
path or contention with the 12 compile threads, not separated here); (c) the same up-front gap as B-07. At -O2
the per-unit overhead is a smaller share of the larger optimiser work, hence 1.29-1.52 against 1.71-2.94
at -O0. Hello passes because AOT's fixed costs (the clang++ link, 0.28 s) dominate there.

#### 4. Cache (13's step 9)

`benchmarks/eco-run-cache-measure.py` (copied and adapted, see RESULTS.md), configurations
`nocache`, `cold` (fresh directory per run), `warm` (settled in 2 fills each), each at speculation
default and `--speculate=off`; Hello and Bench `bench/ep1` 5 runs (median), the compiler's
`make-hello` one run per configuration. Hit/miss counts from one extra untimed run with
`ECO_RUN_CACHE_REPORT`. Each invocation started below load 1.5; within one, configurations ran back
to back (the start loads in the last column are the previous configuration's own threads).

| program | level | spec | config | exit s | to main s | pause s | digest ms | lookup ms | check ms | data-unit ms | store (bg) ms | entries | bytes on disk | linked hit / miss | load |
|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|
| Hello | -O0 | default | nocache | 0.078 | 0.030 | 0.033 | | | | | | | | | 1.30 |
| Hello | -O0 | default | cold | 0.077 | 0.033 | 0.033 | 10.7 | 0.9 | 0.0 | 1.2 | 3.2 | 35 | 335,872 | 0 / 35 | 1.30 |
| Hello | -O0 | default | warm | 0.053 | 0.030 | 0.009 | 10.2 | 0.9 | 0.3 | 1.3 | 0.0 | 35 | 335,872 | 35 / 0 | 1.30 |
| Hello | -O0 | off | nocache | 0.120 | 0.031 | 0.076 | | | | | | | | | 1.52 |
| Hello | -O0 | off | cold | 0.136 | 0.032 | 0.090 | 7.5 | 0.6 | 0.0 | 1.2 | 4.7 | 35 | 335,872 | 0 / 35 | 1.52 |
| Hello | -O0 | off | warm | 0.055 | 0.028 | 0.018 | 9.0 | 0.9 | 0.3 | 1.5 | 0.0 | 35 | 335,872 | 35 / 0 | 1.52 |
| Hello | -O2 | default | nocache | 0.158 | 0.038 | 0.107 | | | | | | | | | 1.52 |
| Hello | -O2 | default | cold | 0.163 | 0.038 | 0.113 | 10.9 | 1.1 | 0.0 | 1.2 | 3.5 | 26 | 241,664 | 0 / 26 | 1.52 |
| Hello | -O2 | default | warm | 0.051 | 0.029 | 0.009 | 8.8 | 0.6 | 0.2 | 1.5 | 0.0 | 26 | 241,664 | 26 / 0 | 1.52 |
| Hello | -O2 | off | nocache | 0.311 | 0.035 | 0.262 | | | | | | | | | 1.52 |
| Hello | -O2 | off | cold | 0.322 | 0.037 | 0.272 | 7.5 | 0.5 | 0.0 | 1.2 | 4.6 | 26 | 241,664 | 0 / 26 | 1.39 |
| Hello | -O2 | off | warm | 0.052 | 0.029 | 0.014 | 8.4 | 0.6 | 0.3 | 2.3 | 0.0 | 26 | 241,664 | 26 / 0 | 1.39 |
| Bench ep1 | -O0 | default | nocache | 1.939 | 0.942 | 0.559 | | | | | | | | | 1.39 |
| Bench ep1 | -O0 | default | cold | 2.100 | 1.020 | 0.627 | 380.5 | 21.1 | 0.0 | 58.1 | 31.6 | 241 | 3,674,112 | 0 / 241 | 2.51 |
| Bench ep1 | -O0 | default | warm | 1.519 | 0.965 | 0.115 | 248.7 | 11.5 | 3.2 | 61.5 | 0.0 | 241 | 3,657,728 | 241 / 0 | 2.38 |
| Bench ep1 | -O0 | off | nocache | 1.929 | 0.960 | 0.572 | | | | | | | | | 3.05 |
| Bench ep1 | -O0 | off | cold | 2.042 | 1.008 | 0.640 | 106.9 | 4.0 | 0.0 | 58.2 | 25.7 | 241 | 3,657,728 | 0 / 241 | 2.73 |
| Bench ep1 | -O0 | off | warm | 1.482 | 0.969 | 0.125 | 109.9 | 6.0 | 3.3 | 62.7 | 0.0 | 241 | 3,657,728 | 241 / 0 | 3.16 |
| Bench ep1 | -O2 | default | nocache | 3.280 | 1.201 | 1.890 | | | | | | | | | 2.83 |
| Bench ep1 | -O2 | default | cold | 3.433 | 1.269 | 1.964 | 265.3 | 13.5 | 0.0 | 60.6 | 27.5 | 144 | 2,797,568 | 0 / 144 | 2.87 |
| Bench ep1 | -O2 | default | warm | 1.506 | 1.222 | 0.099 | 125.1 | 4.6 | 3.0 | 61.3 | 0.0 | 144 | 2,785,280 | 144 / 0 | 3.77 |
| Bench ep1 | -O2 | off | nocache | 3.154 | 1.195 | 1.791 | | | | | | | | | 4.16 |
| Bench ep1 | -O2 | off | cold | 3.263 | 1.254 | 1.852 | 104.6 | 2.5 | 0.0 | 60.2 | 20.4 | 144 | 2,789,376 | 0 / 144 | 3.95 |
| Bench ep1 | -O2 | off | warm | 1.453 | 1.192 | 0.103 | 104.5 | 4.0 | 2.7 | 63.7 | 0.0 | 144 | 2,785,280 | 144 / 0 | 3.37 |
| compiler make-hello | -O0 | default | nocache | 32.332 | 14.178 | 17.494 | | | | | | | | | 1.37 |
| compiler make-hello | -O0 | default | cold | 35.384 | 15.195 | 19.512 | 6847.2 | 573.4 | 0.0 | 689.7 | 1446.7 | 15,144 | 127,635,456 | 0 / 15,144 | 2.11 |
| compiler make-hello | -O0 | default | warm | 20.813 | 14.451 | 5.706 | 4428.9 | 378.7 | 113.1 | 709.4 | 0.0 | 15,144 | 127,447,040 | 15,144 / 0 | 3.11 |
| compiler make-hello | -O0 | off | nocache | 43.272 | 14.634 | 28.082 | | | | | | | | | 3.67 |
| compiler make-hello | -O0 | off | cold | 47.620 | 15.240 | 31.837 | 3153.5 | 237.8 | 0.0 | 694.3 | 1205.5 | 15,144 | 127,627,264 | 0 / 15,144 | 3.09 |
| compiler make-hello | -O0 | off | warm | 21.284 | 14.436 | 6.357 | 2986.4 | 327.6 | 112.6 | 697.0 | 0.0 | 15,144 | 127,635,456 | 15,144 / 0 | 2.61 |
| compiler make-hello | -O2 | default | nocache | 75.529 | 16.146 | 58.854 | | | | | | | | | 1.44 |
| compiler make-hello | -O2 | default | cold | 78.900 | 17.064 | 61.293 | 6469.4 | 466.4 | 0.0 | 692.4 | 1303.7 | 9,068 | 82,329,600 | 0 / 9,068 | 3.06 |
| compiler make-hello | -O2 | default | warm | 21.829 | 16.376 | 5.016 | 3440.0 | 223.4 | 80.8 | 714.0 | 0.0 | 9,068 | 82,317,312 | 9,068 / 0 | 4.26 |
| compiler make-hello | -O2 | off | nocache | 104.789 | 16.581 | 87.739 | | | | | | | | | 4.22 |
| compiler make-hello | -O2 | off | cold | 108.220 | 16.923 | 90.887 | 3112.5 | 154.9 | 0.0 | 694.8 | 956.6 | 9,068 | 82,337,792 | 0 / 9,068 | 1.75 |
| compiler make-hello | -O2 | off | warm | 21.770 | 15.997 | 5.417 | 2964.1 | 211.6 | 81.5 | 694.6 | 0.0 | 9,068 | 82,255,872 | 9,068 / 0 | 1.12 |

(digest, lookup and check are summed over all threads and include the data unit; "data-unit ms" is
the data unit's digest + lookup + check alone; the hit/miss column counts `linked` decisions;
default-policy runs also record `miss absent` lookups of speculative candidates never linked: Hello
21-73, Bench 54-1,708, compiler 1,200-31,987.)

Step 9.2's targets (`--speculate=off`, as 13 defines them):

| target | Hello -O0 | Hello -O2 | compiler -O0 | compiler -O2 |
|---|---|---|---|---|
| warm digest + lookup + check (Hello <= 2 ms; compiler <= 15 % of the cold run's unit lowering, 30.29 / 89.98 s) | 10.2 ms **FAIL** | 9.3 ms **FAIL** | 3,427 ms = 11.3 % **PASS** | 3,257 ms = 3.6 % **PASS** |
| miss overhead, cold digest + lookup (Hello <= 2 ms; compiler <= 5 %) | 8.1 ms **FAIL** | 8.0 ms **FAIL** | 3,391 ms = 11.2 % **FAIL** | 3,267 ms = 3.6 % **PASS** |
| exit delay cold - nocache (Hello <= 5 ms, median of 5; compiler <= 20 ms) | +15.3 ms **FAIL** | +10.8 ms **FAIL** | +4.35 s **FAIL** (one run each) | +3.43 s **FAIL** (one run each) |

Step 9.3 (entry kinds, the data unit on the compiler at -O0): **not evaluated**: the report has no
cold production time of the data unit (its lowering is not a separate phase; only its warm digest +
lookup + check, 697 ms for 29 slices, of which digest 693 ms). Steps 9.4-9.7 not run (time bound).

**What the numbers say.** A warm cache removes almost all lowering: the compiler's `make-hello`
goes from 32-105 s to 21-22 s and Bench `ep1` from 1.9-3.3 s to 1.5 s, but the warm run is then
dominated by the up-front work the cache does not skip (14.4-16.4 s of the compiler's 21 s are
before `main`; 13's open question 3, a pipeline cache). The cache's own cost is the digest: about
0.2-0.3 ms per unit (Hello 7.5-9 ms for 26-35 units, the compiler about 3 s for 15,144 units), which alone
exceeds Hello's 2 ms targets, and at -O0 on the compiler, where units are cheap to lower, the miss
cost is 11 % of the lowering. The compiler's cold exit delays (+3.4 to +4.4 s) are single runs each
and include the detached writer storing 82-128 MB; the store itself is 1.0-1.4 s of background time.

#### 5. Speculation policy (SP-1 inputs)

Lazy rows with `--speculate=off`, the default `plan` (item 2's rows) and `refs`, both modes; the eager
rows of item 2 for (b). Every policy's output equals `off`'s on every probe ((a) holds).

| probe | mode | off exit s | plan exit s | refs exit s | plan unused spec CPU-s | refs unused spec CPU-s | (c) plan | (c) refs |
|---|---|---|---|---|---|---|---|---|
| hello/run | dev | 0.128 | 0.078 | 0.083 | 0.025 | 0.038 | PASS | PASS |
| hello/run | opt | 0.310 | 0.165 | 0.181 | 0.127 | 0.110 | PASS | PASS |
| bench/list | dev | 1.190 | 1.256 | 1.122 | 0.796 | 0.353 | PASS | PASS |
| bench/list | opt | 2.078 | 2.206 | 1.633 | 2.741 | 0.728 | PASS | PASS |
| bench/ep1 | dev | 1.924 | 1.989 | 1.690 | 2.871 | 1.693 | | |
| bench/ep1 | opt | 3.117 | 3.302 | 2.257 | 6.041 | 1.952 | | |
| compiler/version | dev | 14.763 | 15.158 | 14.367 | 0.403 | 0.536 | PASS | PASS |
| compiler/version | opt | 17.430 | 17.244 | 16.779 | 1.496 | 1.153 | PASS | PASS |
| compiler/help | dev | 15.173 | 15.174 | 14.734 | 1.075 | 0.680 | PASS | PASS |
| compiler/help | opt | 18.101 | 17.962 | 17.245 | 3.966 | 1.702 | PASS | PASS |
| compiler/make-hello | dev | 43.870 | 32.699 | 28.705 | 39.206 | 23.070 | | |
| compiler/make-hello | opt | 103.231 | 76.422 | 65.325 | 133.045 | 83.839 | | |
| compiler/self | dev | 199.695 | 176.332 | 170.260 | 72.608 | 71.920 | | |
| compiler/self | opt | 204.932 | 144.855 | 137.535 | 285.797 | 249.329 | | |

(b) LZ-L per policy against the eager rows: `plan` and `refs` pass on every work probe run
(`bench/ep1`, `compiler/make-hello`, `compiler/self`, both modes); `off` fails `compiler/self` in both
modes (199.7 > 199.6 s, 204.9 > 165.2 s) and `make-hello` optimized (103.2 > 99.7 s). Q (exit times
over both modes of `hello/run`, `bench/list`, `bench/ep1`, `compiler/version`, `compiler/help`): off
74.21 s, plan 74.53 s, refs 70.09 s; **Q(refs) / Q(plan) = 0.940 <= 0.97, so SP-1 chooses `refs`**
with the compiler included (verdict rule 2). Not run: `bench/bt`, `bench/ep` (part of (b)'s probe
set). SP-3 on `refs`: longest exit wait 0.239 s (`compiler/self` optimized) <= 0.5 s, PASS (`plan`:
0.008 s). SP-2 and SP-4: not evaluated (no thread sessions; no unit logs). The default was not
changed.

**What the numbers say.** `refs` is faster than `plan` on 12 of 14 rows (the exceptions are Hello,
by 5-16 ms) and wastes less: 0.11-1.7 CPU-s of unused speculative work on the short probes against
0.13-4.0 for `plan`, and 23 / 84 against 39 / 133 CPU-s on `make-hello`. On the self-build both waste
similar amounts (72 / 249-286 CPU-s). Speculation of either kind is what makes LZ-L pass on the
compiler: without it the self-build is 13-41 % slower.

#### 6. JITLink on the compiler (11's step 0 rule)

`eco-jit-link-bench` (target built for this; not in ALL) on `eco-compiler-boot.mlir` (sha256
6df292a9...; 74,265 units, 81,357 functions, cap 1024; emit 8 threads: -O0 26.7 / 27.9 s, -O2 76.7 /
77.4 s, 3.4-3.6 GB). One link per cell, each started below load 1.5. R = RuntimeDyld on A's objects;
B = data unit in slices of at most 2,000 globals (30 data objects).

| tag | linker | objects | upfront ms | data ms | stubs ms | unit sum ms | mean | p50 | p99 | max | slab bytes | RSS peak KiB | RSS link KiB | stack KiB | stack maps | eh sections | und max |
|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|
| O0-A | rtdyld | 74,266 | 31,538.2 | 31,469.3 | 307.1 | 4,110.3 | 0.055 | 0.048 | 0.162 | 10.213 | 146,362,855 | 699,756 | 327,392 | 10.5 | 63,748 | 0 | 42,775 |
| O0-A | jitlink | 74,266 | 804.5 | 801.6 | 390.1 | 3,991.3 | 0.054 | 0.047 | 0.108 | 3.430 | 144,428,399 | 777,516 | 406,016 | 9.9 | 63,748 | 74,265 | 42,775 |
| O0-B | jitlink | 74,295 | 485.0 | 482.9 | 355.3 | 3,935.1 | 0.053 | 0.048 | 0.105 | 3.563 | 144,428,511 | 588,404 | 215,632 | 39.8 | 63,748 | 74,265 | 5,462 |
| O2-A | rtdyld | 74,266 | 31,313.0 | 31,242.5 | 314.3 | 4,162.1 | 0.056 | 0.050 | 0.154 | 8.533 | 86,224,595 | 622,432 | 286,416 | 10.5 | 63,655 | 0 | 42,775 |
| O2-A | jitlink | 74,266 | 788.7 | 785.9 | 375.6 | 3,937.3 | 0.053 | 0.048 | 0.100 | 3.939 | 84,536,307 | 700,152 | 367,600 | 9.9 | 63,655 | 64,680 | 42,775 |
| O2-B | jitlink | 74,295 | 483.0 | 480.9 | 371.5 | 3,956.6 | 0.053 | 0.048 | 0.098 | 3.568 | 84,536,403 | 510,184 | 175,884 | 39.8 | 63,655 | 64,680 | 5,462 |

| config | level | up-front | unit sum | p99 | slab | RSS | stack | result |
|---|---|---|---|---|---|---|---|---|
| A | -O0 | x0.026 | x0.971 | x0.667 | x0.987 | **x1.111** | 9.9 KiB | fail (RSS) |
| A | -O2 | x0.025 | x0.946 | x0.649 | x0.980 | **x1.125** | 9.9 KiB | fail (RSS) |
| B | -O0 | x0.015 | x0.957 | x0.648 | x0.987 | x0.841 | 39.8 KiB | pass |
| B | -O2 | x0.015 | x0.951 | x0.636 | x0.980 | x0.820 | 39.8 KiB | pass |
| bars | | 1.5 | 1.5 | 1.5 | 1.10 | 1.10 | 256 KiB | |

**Verdict: GO with configuration B.** **A does not pass**: without assertions its up-front link is
no longer a problem (0.80 s against RuntimeDyld's 31.5 s), but JITLink's peak RSS with the compiler's data
unit as one graph (42,775 undefined symbols) is 11-13 % above RuntimeDyld's. Slicing is
still needed, now for memory rather than time; B also links the data unit 40 % faster than A
(0.48 against 0.80 s) and uses 16-18 % less peak RSS than RuntimeDyld. RuntimeDyld's 31 s data-unit
link on the compiler is the strongest argument for JITLink as the default.

#### 7. Peak memory (contract 3.1.8)

Peak RSS (`/usr/bin/time`) of the rows of items 2 and 3, MiB:

| probe | mode | lazy (plan) | eager (T = 8) | eager (T = 12) | AOT lowering | AOT run | eager / AOT lowering (T = 12) | lazy / eager |
|---|---|---|---|---|---|---|---|---|
| hello/run | dev / opt | 89 / 96 | 94 / 107 | 98 / 114 | 101 / 108 | 20 / 20 | 0.97 / 1.06 | 0.95 / 0.90 |
| bench/list | dev / opt | 346 / 417 | 426 / 502 | 449 / 548 | 561 / 580 | 28 / 27 | 0.80 / 0.95 | 0.81 / 0.83 |
| bench/ep1 (work) | dev / opt | 583 / 628 | 616 / 708 | | 561 / 580 | 233 / 230 | | 0.95 / 0.89 |
| compiler/version | dev / opt | 2254 / 2595 | 3000 / 3492 | 3138 / 3598 | 2848 / 3418 | 33 / 32 | 1.10 / 1.05 | 0.75 / 0.74 |
| compiler/make-hello | dev / opt | 3129 / 3171 | 3211 / 3660 | | 2848 / 3418 | 407 / 368 | | 0.97 / 0.87 |
| compiler/self (work) | dev / opt | 10183 / 10264 | 10218 / 10438 | | 2848 / 3418 | 7450 / 7171 | | 1.00 / 0.98 |

`refs` (item 5) peaks at 10,395 / 10,400 MiB on the self-build, 1.02 / 1.00 x eager.

**What the numbers say.** Both bars pass: eager at most 1.10 x AOT's lowering peak at the same thread
count (bar 1.3), and speculation never more than 1.02 x eager (bar 1.10). On the work probes the
guest's own heap dominates: the self-build's 10,183 / 10,264 MiB under eco-run is the AOT executable's
7,450 / 7,171 MiB plus 2.7-3.0 GiB of JIT (the frozen module, unit objects and slab), about AOT
lowering's own peak (2.8 / 3.3 GiB).

#### Decisions the numbers put to the user

1. **Speculation default.** SP-1 now chooses `refs` with the compiler included (Q ratio 0.940); `refs`
   also passes SP-3. *Decided 2026-12-17 (U10): the default is `refs`* (these rows were measured
   with `plan` as the default).
2. **Speculation during short-lived runs.** The T-05 run-time arm fails at 1.222 only because of
   speculative lowering running beside the timed runs (`--speculate=off` 1.044 passes). Either
   accept that the arm measures a 0.1 s workload in a newly started process, or change the
   measurement (e.g. a warm cache, or more warm-up), or let speculation yield (a product change).
3. **JITLink slicing.** Keep configuration B (`dataSliceGlobals` 2000): without assertions A fails
   only the RSS item, by 11-13 %.
4. **The misses.** B-07 (1) and T-05's lowering arm fail on Bench and the compiler; the compiler's
   time to `main` (14.9-16.4 s) has about 8 s that no report phase names, which the lowering report
   should expose before anyone can attack it; the cache's per-unit digest (about 0.2-0.3 ms) misses all
   of Hello's 2 ms targets; LZ-S fails only on Hello (1.10 / 1.28).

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
   (08 stays `partial`). 14's rules were evaluated on the bootstrap of 2026-12-17 (both GO).
10. *(Closed by 12.)* Decided: GO 2026-12-17.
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
    budget the user gives. *State 2026-12-17:* 15 sets both limits to 0 (report only) until the
    first green Docker build prints the sizes.
14. *Closed: 14 no longer needs a host-wide page-fault setting.*
15. *Answered (U10): speculation on by default; `plan` on 2026-12-15, `refs` since 2026-12-17.* Former text: **Speculation on by default** (06 Q1). Recommended: `plan` on by default in lazy mode; it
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
    *State 2026-12-17:* 11 is GO (provisional: Bench and Hello, LLVM assertions ON), so this
    decision is not triggered; it comes back only if 11's re-measurement on the compiler MLIR or
    the LLVM without assertions turns into NO-GO.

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
| eco uses no vector-typed parameters anywhere in the corpus (otherwise more pinned units) | 05 |
| 05's exit premise (no JIT code runs on a thread other than the mutator at exit) | 05 step 11 |
| static musl: thread stack default (128 KiB), `eco-run` link, allocator, libcall names, build IDs, the private `libunwind.a`, JITLink and inline TLS in the release binary | the user's Docker build: 07 step 7, 13, 08 step 4, 11, 12, 15 |
| macOS arm64: the arm64 stubs and resolver (05's Mac step), `posix_spawn(SETEXEC)` hand-over, Mach-O symbol generation, slab W^X, JITLink unwind registration, the frame-record walk, `PRIO_DARWIN_BG` for speculative threads, `F_RDADVISE` and `MNT_LOCAL` in the cache, bundle and CI | a Mac: 09, 03, 05, 11 step 6, 08 step 11, 06, 13, 15 |
| Windows: `eco-run.exe` build, launcher, bundle, the known walk defect's reach | a Windows host or CI run: 09, 15: open (15's `win-aot.yml` edits proposed, not applied) |
| JITLink keeps stub calls relaxed per unit (`JitLink/stubCallsRelaxed`) and runs `.init_array` | 11 |
| B-07, T-05, LZ-S, LZ-L, SP-1..SP-4 | 01's sessions read by 05, 06, 07 |
| M21's per-unit and up-front link cost of JITLink on the LLVM without assertions | 11 step 0 |
| R-12: worth of the TLS fast paths | 01's sessions, read by 12 step 0; 01 baseline 2026-12-16: GO, suite geomean 1.039, LLVM assertions ON (`20261216-171317-tls-probe`) |
| R-14A-dev, R-14A-opt | 14: done 2026-12-17, both GO (provisional; a prototype in the later series verifies) |
| quick leg and Gate B2 durations; the quick leg's coverage (10 measured samples only: 14 tests in 6.0 s under `eco-run`, 13.3 s in parity, 8 jobs) | 10, on the user's go |
| `eco-run` binary size; bundle sizes | 07 step 6; 15: open (Docker). Dev-tree eco-run stripped by 15's Release command: 83.8 MB |
| unit cache size per version (about 300 MB estimated) and warm-start time | 13 step 9 |
| `kDefaultJitThreadsCap` (8), `kDefaultSpeculatePolicy` (`refs` since 2026-12-17, U10; `plan` before), S and 06's budgets: set by 06's SP rules on Bench (2026-12-17, LLVM assertions ON; `kDefaultUnitMaxOps` = 1024 by 05 step 13.4); the compiler's SP rules | 07's sessions (bootstrap) |
| LLVM's `report_fatal_error` releases its handler mutex before calling the handler | verified by 06 (`JitSpec/FatalParks`, `JitSpec/FatalOnDemandEnds125`) |
| MLIR thread-pool use by 06's stages 1-2 | verified by 06 step 4.5: none after `main` |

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
