---
status: not-started
updated: 2026-12-15
---

# `eco run`: compile and run an Elm program through the JIT

## Purpose

Add `eco run src/Main.elm [flags] [-- program-arg ...]`. It compiles the program to eco MLIR as
`eco make` does, then runs it in memory through the eco JIT. There is no object file on disk and
no system link. The result must be **production quality**: the same observable behaviour as the
executable `eco make` would build (output, exit code, argv, GC, deep recursion), apart from the
declared differences in 3.7, on Linux x86-64 (glibc dev builds and the static musl release) and
macOS arm64. `eco run` is disabled on Windows in this series (M25).

Origin: PR 33 (`sjalq:pr/fast-compile-v2`, open, 56 commits, not merged). Its section 6 adds
`eco run` via `EcoJIT`. Other parts of that PR have already been taken separately (PRs 41-55).
The `eco run` part has not. This series reuses PR 33's design where it is sound and changes it
where the research found gaps (last section). The PR's code was read from its public `.diff`.

This file is the **index** of the series: the research (Part 1), the decisions (Part 2), the
architecture and the contracts every sub-plan shares (Part 3), the sub-plans (Part 4), and the
decisions still open for the user. The implementation detail is in the fourteen sub-plans,
`plans/eco-run-jit-NN-<name>.md`. Rulings M1-M30 cited here are the master rulings recorded while
the sub-plans were reviewed; Part 2 lists those that change scope or user-visible behaviour.

---

## Part 1: research findings (2026-12-14, corrected 2026-12-15)

The first survey was corrected by the sub-plan authors and reviewers. Each correction below names
its source; those marked "verified" were re-checked against the code for this revision.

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
    frame: a latent bug of today's JIT test harness there (review 14).
- Symbols resolve against a hand-written table (`RuntimeSymbols.cpp`: 581 names, 399 of them through
  `KERNEL_SYM`; verified) and then against the process, by **two** searches:
  `DynamicLibrarySearchGenerator::GetForCurrentProcess` and LLJIT's default process-symbols
  JITDylib. Removing the generator alone is not enough (sub-plan 04). 352 archive symbols and
  several libcalls resolve today only through the process search.
- `runtime/src/codegen/EcoRunner.{hpp,cpp}` runs MLIR in-process for the test harnesses
  (`test/ElmE2ETestBase.hpp`, codegen tests). `ecoc -emit=jit` does the same for hand-written
  `.mlir`, but **cannot run eco/system programs**: only `test` and `stress-test` export their
  symbols (`ENABLE_EXPORTS`, verified in `test/CMakeLists.txt:327`, `:408`), so the process search
  works only there. `ecoc -emit=jit` also cannot resolve `eco_set_exit_code` (review 03).
- **The JIT is the most-tested execution path.** `full` runs about 3,440 JIT E2E tests. The AOT
  corpus (`run-aot-e2e`) has 1,664 programs discovered, 1,653 run, 33 of which need a port host
  (sub-plan 06).
- **The shipped `eco` binary contains no JIT.** `EcoJIT.cpp` is compiled only into `ecoc` and
  `libEcoRunner`. `EcoNativeDriverStatic`, which `eco` links, has the lowering and the backend but
  not `EcoJIT`. `eco` links with the system `ld`; `eco-boot-native` with the clang++ driver.

**Same heap layout and GC? Yes, with one qualifier.** JIT code runs on the one process runtime: the
same `Elm::Allocator`, object layout, nursery configuration (HEAP_082), statepoint plus stack-map
root finding (HEAP_020). The MLIR lowering is identical, so the representations are too. What
differs is how the GC metadata arrives and what the stack walk costs:

- The stack map is copied from loaded memory and `parse`d. Native code uses `parseInPlace`.
- `StackMap` holds **one** section; `EcoJIT` keeps only the most recent object's. This works only
  because the whole program is one object (Q4). Sub-plan 07 fixes it.
- **The stack walk is far slower over JIT frames.** LLVM libunwind finds a dynamically registered
  FDE by linear scan: 36 us per JIT frame at 70,000 FDEs against 0.15 us for a host frame, about
  +6 s on a compiler self-build (measured in reviews 09 and 14). Small test programs hide it.
  Sub-plan 14 fixes it.
- `EcoRunner` and `ecoc -emit=jit` run `__eco_init_globals` **before** installing the stack map
  (verified: `EcoRunner.cpp:262` before `:278`). A collection during global initialisation reads
  garbage; reproduced on `ecoc` (review 03). Sub-plan 02 fixes the order.

**Differences from the native executable path** (`eco_entry.cpp` plus `EcoNativeDriver.cpp`):

| area | native executable | JIT (EcoRunner / ecoc) |
|---|---|---|
| mutator thread | new thread, 64 MiB stack | the calling thread |
| start-up sequence | `eco_entry.cpp`: unbuffered stdio, SIGPIPE ignored (verified, `eco_entry.cpp:325`), main thread recorded, GC-stats handlers, allocator, kernel roots, stack map, globals, effect managers, `eco_main`, `ECO_GC_EXIT_MAJOR` | hand-copied subsets in EcoRunner, ecoc and `eco_embed.cpp` (PR 33's `EcoJitExec.cpp` was another); the copies differ, including the stack-map order above |
| argv seen by `System` | `/proc/self/cmdline` (`_NSGetArgv` on macOS) | the host's argv |
| world | closed: `capClosedWorld`, MLIR reachability (CGEN_081) | open; `ecoc -exe-reachability` still keeps `capClosedWorld` false |
| `main` symbol | renamed `eco_main` | `main`, called through `_mlir_main` |
| TLS fast paths | inline TLS bump state (HEAP_034) and root-stack cursor | off (`allowTls` false). RuntimeDyld does not reject initial-exec TLS relocations: it mis-links them silently (sub-plan 08). JITLink's ELF/x86-64 graph builder rejects `R_X86_64_GOTTPOFF` before any plugin runs (sub-plan 10) |
| target CPU | pinned `x86-64-v3` / `apple-m1` | host-detected |
| IR optimisation | `runEcoModuleOpt`, or parallel tiers | generic `mlir::makeOptimizingTransformer`, `tm = nullptr`, vectorisers on |
| optimisation level | `--optimize`: -O2; dev mode: -O0 | EcoRunner: -O0 IR and -O0 codegen (`EcoRunner.cpp:232`). ecoc: -O0 IR (-O3 with `-opt`) but codegen at LLVM's default -O2, because it never sets `jitCodeGenOptLevel` (verified); verifiers on |
| parallelism | EcoSplit: partitions on N threads | serial: one module, one thread. Bench at "-O0": 36.8 s under `ecoc`, against 6.21 s AOT unsplit and 1.10 s AOT split (sub-plan 01) |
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
   cannot share its allocator or mutator (THEORY.md). D1: a dedicated `eco-run` (03, 05).
2. **Symbol resolution without `dlsym`.** The release `eco` is static musl, where the process
   search finds nothing, and `eco` links only the kernel members the compiler calls. `eco-run`
   links a **generated** table (929 names on 2026-12-14) that references every runtime and kernel
   export, so the linker pulls every member a guest can call, with no whole-archive (04, M16).
3. **Guest argv and exit status** (02, 03). Ctrl-C and SIGPIPE as in a native executable, which
   ignores SIGPIPE (writes fail with `EPIPE`).
4. **One shared start-up sequence** (02).
5. **Lowering parity:** closed world, EcoSplit, the eco-tuned optimiser, the pinned target (03, 08).
6. **Multi-object GC metadata** (07) and **a stack walk without the linear FDE scan** (14).
7. **Start-up latency:** a warm run must not lower again (11).
8. **Tests and gates:** every AOT E2E program gives the same result under `eco-run` as its native
   executable; the harness reference is `eco-boot-native`, not `eco make` (06). From 08 EcoRunner
   runs on `eco-run`'s engine, so the JIT E2E suite tests the production path.
9. **Diagnostics:** crash reports, perf maps, debugger registration, the lowering report (01, 13).

### Q3. Does the JIT share the lowering pipeline with native compilation?

**Mostly yes, by design** (`plans/converge-backend-pipelines.md`, done 2026-10-27):

- MLIR: `eco::buildEcoToLLVMPipeline` is the only pass order. Only `EcoPipelineOptions` differ.
- LLVM: `eco::runEcoBackend` is shared. `BackendKind` decides only what happens after RS4GC:
  `EmitObjectFile` against `JITInvokePacked`.

**Not shared:** the tail after RS4GC (`makeOptimizingTransformer(level, 0, nullptr)` against
`runEcoModuleOpt` with the pinned target), the EcoSplit path, the driver glue, and the start-up.

**Convergence (sub-plan 08):** the JIT becomes an **in-memory linker and loader for the objects the
AOT backend emits** (`eco::lowerMlirToObjects`). JIT and AOT objects then differ only in the
**object flavour** (CGEN_103): the TLS access form (`EcoBackendJob::inlineTls`) and, on macOS
only, DWARF unwind emission (`dwarfUnwindAlways`). Partitions reference each other's data with
direct `PC32` relocations (hidden visibility, on both split paths), which neither RuntimeDyld nor
JITLink can stub, so all JIT memory comes from one code slab of at most 2 GiB (M19; reviews 08 and
09). `JITInvokePacked` and the `_mlir_` wrappers are deleted.

### Q4. Does the JIT interpret the eco dialect, or compile to machine code?

**It always compiles. There is no interpreter of the eco dialect** (`runtime/src/max` is the
Modular MAX loader). On `EcoJIT::create` the whole module runs through the MLIR pipeline, is
translated to one LLVM module, goes through `runEcoBackend` as the transformer, and is added to
`LLJIT` as one materialisation unit. The first lookup compiles all of it, serially, before the
first line of Elm runs.

### Q5. What can we build on top of LLVM, and what is already there?

**Already there:** stack-map capture, eco's own `.eh_frame` registration, packed wrappers, a
symbol table, an optimisation-level knob. **Not there:** caching (`ObjectCache.h` is included but
unused), laziness, concurrency, profiling and debugger hooks.

Background: LLVM's "Building a JIT" tutorial, chapters 1-4, is in
`design_docs/llvm-docs/BuildingAJIT{1..4}.md`. Chapter 3's `CompileOnDemandLayer` works on IR and
is not what an object JIT can use (sub-plan 12).

What the LLVM in use (`/opt/llvm-mlir`, 24.0.0git) provides:

| facility | LLVM piece | usable for eco's object JIT? |
|---|---|---|
| object caching | hand cached objects to the object layer | yes, with either linker (11) |
| parallel compile | EcoSplit before the JIT | yes (08); needs the multi-section stack map (07) |
| lazy compile | `LLLazyJIT`, `CompileOnDemandLayer` | **no: IR layers only.** `LazyObjectLinkingLayer` needs the ORC runtime, which this build does not ship; the legacy `LocalLazyCallThroughManager` remains (sub-plan 12). About 93 % of call edges cross partitions, so lazy lowering by partition would skip little at start-up (12's estimate) |
| tiered re-optimisation | `ReOptimizeLayer` | **IR only.** Redirection itself works with RuntimeDyld too (`IndirectStubsManager`); only `JITLinkRedirectableSymbolManager` is JITLink-specific (12) |
| speculative compile | `IRSpeculationLayer` | IR only; the object-level speculator needs the ORC runtime (12) |
| perf profiling | JITLink `PerfSupportPlugin` (jitdump) | ELF only, JITLink only. RuntimeDyld's `PerfJITEventListener` is not built (`LLVM_USE_PERF=0`); a perf map file works with either linker (13) |
| debugger | GDB JIT interface; RuntimeDyld `createGDBRegistrationListener`; JITLink `DebuggerSupportPlugin` | function names only: eco emits no DWARF, and the MachO plugin needs DWARF (13) |
| eh-frame registration | JITLink `EHFrameRegistrationPlugin` | **does not work with eco's libunwind on glibc**: it calls `__register_frame` once per section, and LLVM libunwind wants one FDE per call. 09 uses its own allocation actions |
| JIT'd TLS | `ELFNixPlatform` / `MachOPlatform` | need the ORC runtime, but only for TLS **defined in** JIT code. Host TLS, all eco needs, works through an object transform that rewrites GOTTPOFF to GOTPCREL with absolute symbols holding thread-pointer offsets (10) |
| out-of-process execution | `SimpleRemoteEPC` | rejected under D1 |

Two facts constrain JITLink (reviews 09 and 13, sub-plan 13):

- Both Linux LLVM builds, the dev image and the Alpine release image, have **assertions on**.
  JITLink's duplicate-name assertion then scans every section's symbols per non-local symbol. eco
  objects make it worse (hidden partition symbols, one section per function): 10k symbols per
  object took 16 s. macOS and Windows LLVM builds have assertions off.
- JITLink links on the thread that calls `lookup`.

**Summary:** the JIT works and is well tested as a test runner, but it is not a production engine:
RuntimeDyld, one serial module, no cache, no tooling hooks, a slow GC walk over many FDEs.
JITLink is not a precondition for the features: the cache, the perf map, the crash report and
redirection work on RuntimeDyld. JITLink brings jitdump, the gdb plugin and inline TLS, at a
link-time cost that must be measured first (09).

Stale documents found on the way (not fixed by this series unless a sub-plan touches them): the
comment at `EcoSplit.h:75-80` (verified) and CGEN_083 say the split needs -O above 0, but it runs at
-O0 since PR 43; `plans/jit-eh-frame-section-registration.md` (done) describes per-section
`__register_frame`, while the code registers per FDE.

---

## Part 2: decisions

### User decisions (2026-12-14)

- **D1: the JIT host is a dedicated `eco-run` binary in the bundle.**
  - `eco run` runs the front end in `eco` and writes the program's MLIR. It then replaces itself
    with `eco-run`, passing the MLIR, the backend settings and the guest arguments. `eco-run`
    lowers the MLIR, links it in memory with the JIT, and runs it.
  - `eco-run` links the runtime, the JIT, the lowering (`EcoNativeDriverStatic`) and every runtime
    and kernel archive member a guest can call: sub-plan 04's generated table references each
    export, so no archive is linked whole and nothing is exported (M16). This wording replaces the
    outline's "all kernel archives linked whole"; the intent, every kernel a native executable can
    link is available, is kept. `eco` itself gains no JIT and no extra kernels.
  - `eco-run` links the same malloc as `eco` in each build flavour (glibc malloc on glibc builds,
    jemalloc on static musl), because it does the same lowering work. This is a declared difference
    from a native user executable (M17). **Awaiting the user's confirmation.**
  - Cost: the bundle carries a second copy of MLIR/LLVM. Sub-plan 03 measures it.
  - Not adopted: re-executing `eco` itself (PR 33's `--jit-exec` hook), and an out-of-process
    executor over `SimpleRemoteEPC`.
- **D2: `eco run` defaults to dev mode.** It works like `eco make`: dev mode (`Config.devDefaults`,
  -O0, the `dev` cache folder) without `--optimize`, and optimized mode with it. `--debug` keeps
  its meaning. Tests and benchmarks of `eco run` still pass `--optimize`, and dev mode gets its own
  coverage (`ECO_E2E_DEV_MODE=1` on the parity targets).
- **D3: no non-JIT fallback.** `eco run` is never implemented as "`eco make` to a temp file and
  exec". The parity reference is the executable `eco make` builds from the same source.

### Master rulings that change scope or user-visible behaviour

The full list (M1-M30) lives with the series' working notes; each sub-plan cites the ones it
applies. These change what the user gets or pays for. "Confirm" marks those the user should
confirm (see "Open decisions for the user").

| ruling | effect | |
|---|---|---|
| M5 | `eco run` writes a per-run hand-off file `eco-run-<Root>-<pid>.mlir`; `eco-run` reads it once and deletes it; files older than a day are removed | |
| M6 | under `eco-run`, `System.applicationPath` is the `eco-run` binary; a program cannot re-execute itself | |
| M8 | `full` gains a quick `eco-run` leg (about 140 programs, MLIR from the JIT suite, budget 2 minutes); the whole-corpus parity run stays outside `full` | confirm |
| M9 | `eco run` always passes `--cache-dir=<stuff>/jit-cache`; `eco run --no-cache` also turns the object cache off; `ECO_RUN_CACHE=0` turns it off | |
| M10 | `eco run` is quiet while compiling: no progress, no diagram, nothing of its own on stdout; one stderr line when packages are downloaded | confirm |
| M16 | sub-plan 04 is implemented before 03; no whole-archive kernels (D1 wording above) | |
| M17 | `eco-run`'s malloc is `eco`'s in each flavour, not a native executable's | confirm |
| M19 | all JIT memory comes from one reserved code slab (default 1.5 GiB, `ECO_RUN_CODE_SLAB_MB`) | |
| M20, M27 | new sub-plan 14: the GC stack walk steps JIT frames by frame record; it adds a fatal backend check (statepoint functions need `"frame-pointer"="all"`) and a differential check mode (`ECO_GC_WALK_CHECK=1`) | confirm |
| M21, M28 | JITLink is adopted only if 09's step 0 measurement passes; otherwise the series ships on RuntimeDyld and 10 is dropped. Open: a release LLVM built without assertions | confirm |
| M24 | a crash report with Elm names for JIT frames is printed on stderr by default (`ECO_RUN_CRASH_REPORT=0` turns it off); every crash still ends by its signal | |
| M25 | `eco run` is disabled on Windows: it prints `eco run is not supported on Windows yet` and exits 1 | confirm |
| M26 | sub-plan 12 measures and decides only; lazy linking and tiering are not built in this series | confirm |

---

## Part 3: architecture and shared contracts

These hold for the whole series. A sub-plan that needs to change one says so in its own "Contract
changes" section, and this file is updated in the same change.

### 3.1 Process model

```
eco run src/Main.elm [flags] [-- program-arg ...]
  eco (front end, Elm)  builds as eco make does (dev mode unless --optimize); writes the MLIR as
                        bytecode to <stuff>/build/eco-run-<Root>-<pid>.mlir; removes this root's
                        hand-off files older than one day; prints nothing on stdout
  eco                   replaces itself with eco-run, keeping its pid:
                          Linux    execv
                          macOS    posix_spawn with POSIX_SPAWN_SETEXEC | CLOEXEC_DEFAULT
                          Windows  disabled (M25)
  eco-run               reads the MLIR into private memory once and deletes the file; lowers it,
                        links it in memory, starts the runtime, runs the guest's main on a
                        64 MiB thread, exits with the guest's exit code
```

- **One process.** On POSIX `eco` does not stay alive beside the guest. Signals, the terminal,
  stdin/stdout and the exit status are those of one process, as for a native executable. The
  environment, working directory and descriptors 0-2 pass on; every other descriptor is
  close-on-exec (05 fixes the two runtime logs that were not). No `atexit` handler of `eco` runs.
- **Signal state at the hand-over** (05, SYS_010 `ExecHandOver`). Before the exec `eco` flushes
  its streams, empties the calling thread's signal mask and sets SIGPIPE to `SIG_DFL`. Inherited
  dispositions (an ignored SIGINT from `nohup`) pass on. `eco-run`'s first call,
  `eco::initProgramProcess()`, ignores SIGPIPE again, exactly as a native executable does.
- **The hand-off file** (M5). The pid in its name keeps concurrent runs of one root apart.
  `eco-run` hashes for the cache (11) exactly the bytes it lowers. If `eco-run` cannot be found or
  started, the file stays and `eco` prints its path in the `CANNOT RUN` report.
- **Environment.** Every `ECO_*` variable reaches `eco-run` and the guest. Heap, GC and backend
  variables also configure `eco` itself, which runs first; a value the runtime rejects stops `eco`
  before `eco-run` exists (documented, 05).
- **Windows** (M25). The Windows JIT registers no unwind data, so a GC walk would miss roots in
  every JIT frame but the innermost. `eco run` prints `eco run is not supported on Windows yet` and
  exits 1 before building. The CMake option `ECO_RUN_WINDOWS` (default OFF) enables 05's
  spawn-wait-exit launcher for development.
- **`eco-run` is also a tool.** `eco-run program.mlir -- args` runs any whole-program eco MLIR file
  (text or bytecode). The test harnesses use it this way (03, 06).
- **The engine is never destroyed** (M4): JIT code stays valid through `exit`, `atexit` handlers
  and static destructors.

### 3.2 The `eco-run` command line

From sub-plan 03 ("Command line"). A hand parser, not `llvm::cl`.

```
eco-run [options] <program.mlir> [-- guest-arg ...]

  -O0 | -O1 | -O2 | -O3     IR and codegen level (default 2)
  --split=<n>               partition count, 0..65536: 0 automatic, 1 none (default 0; from 08)
  --parallel-opt=<n>        0, 1 or 2: None, Dev, Cgu (default 2; from 08)
  --program-name=<s>        the guest's argv[0] (default: the input path's stem)
  --cache-dir=<dir>         use the object cache in <dir> (accepted from 03, effective from 11)
  --no-cache                no object cache (accepted from 03, effective from 11)
  --delete-input            delete <program.mlir> right after it has been read
  --ready-file=<path>       write "ready\n" there as the last thing before the guest's main
  --report-lowering         the lowering report on stderr (also ECO_RUN_REPORT_LOWERING=1)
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
4. There is no default cache directory in `eco-run` (M9) and no `--tier` or `--lazy` option (M26).
5. Without `--verbose` or a report, `eco-run` writes nothing of its own on stdout or stderr.

What `eco run` passes (05): `-O<n> --split=<n> --parallel-opt=<n> --program-name=<.elm path as
typed> (--cache-dir=<stuff>/jit-cache | --no-cache) --delete-input <absolute mlir> -- <guest
args>`. It always passes all three backend settings, so `eco-run`'s defaults never apply under
`eco run`, and always sends `--`.

**The lowering report** (M12; sub-plan 01 owns the contract). An `eco::LoweringStats` table
printed with its `print` on stderr (so `ECO_LOWERING_STATS_CSV` writes CSV), from 02's `beforeMain`
hook, title `eco-run lowering stats`. Reserved top-level phases, exact spelling: `MLIR parse +
verify`, `MLIR lowering pipeline`, `JIT link + load` (all linking, relocation, symbol resolution,
eh-frame and stack-map registration, cache load), `Runtime start`, and `eco-run: process start to
guest main`. Every other top-level phase is backend work; engine detail goes in sub-phases.

### 3.3 Exit status

| situation | status | stderr |
|---|---|---|
| the guest ran | the guest's exit code (`eco_get_exit_code()`, or its own `exit(n)`) | the guest's |
| a crash signal, in the guest or in `eco-run`, before or after the guest started (M24) | killed by that signal, as a native executable would be | from 13 on, a crash report first |
| an LLVM assertion failure during lowering | killed by `SIGABRT` | LLVM's assertion text |
| a failure `eco-run` detects itself before the guest's `main`: bad arguments, invalid heap configuration, unreadable or invalid MLIR, a lowering or translation error, an LLVM fatal error or bad-alloc report during lowering and linking, symbols missing from the table (named), a failed lookup or initializer, a malformed stack map, an unwritable ready file, the code slab exhausted (M19) | **125** | a line starting `eco-run: ` |
| a verified cache entry whose objects fail to load (M4) | **125**; the entry is deleted, so the next run lowers afresh; no in-process retry | `eco-run: <reason>` |
| `eco` failed: a compile error, no `main`, a refused `Debug`, a bad setting, `eco-run` not found or not startable | 1, from `eco`, before any `eco-run` process exists | `eco`'s usual report (`CANNOT RUN` names the hand-off file) |

125 is only for failures `eco-run` detects (SYS_009 `EcoRunHostContract`). A guest that exits 125
is told apart by the ready file (06). After `installExitStatistics()` (stats builds), a 125 from a
`runProgram` status also prints the GC statistics; earlier 125s print none.

### 3.4 Finding `eco-run`

From sub-plan 05 (header `runtime/src/platform/EcoRunLaunch.hpp`), in this order:

1. `ECO_RUN`, when set and non-empty: that path if it is an executable regular file, otherwise an
   error naming the value. There is no fall-through. Empty counts as unset.
2. `eco-run` beside the running `eco` executable (`eco-run.exe` on Windows).
3. The build-tree path `eco::config::ecoRunBuildPath`
   (`build/runtime/src/codegen/eco-run`), **only when `eco` itself lies inside that build tree**
   (`ecoBuildTreeRoot`). An installed `eco` never execs a path baked in on the build machine.

Not found is an `eco` error that lists the three places and why each was not used.

### 3.5 Names fixed across the series

Each name below appears in its owner's plan, which is authoritative for its signature. Every row
was checked against its owner's final text on 2026-12-15.

**Binaries, files, libraries and targets**

| thing | name | owner |
|---|---|---|
| host binary and CMake target (in ALL) | `eco-run`, built at `build/runtime/src/codegen/eco-run` | 03 |
| its `main`; its CMake recipe | `runtime/src/jit/eco_run_main.cpp`; `runtime/src/jit/EcoRun.cmake` | 03 |
| driver library (LLVM-free header) | `runtime/src/jit/EcoRunDriver.{h,cpp}`, CMake `EcoRunDriver` | 03 |
| musl allocator link function | `cmake/EcoMuslAllocator.cmake`, `eco_link_musl_memfuncs_and_allocator(target)` | 03 |
| `eco-run` contract tests | `test/eco-run/run-eco-run-tests.sh`, target `run-eco-run-tests` (in `full`) | 03 |
| shared start sequence | `runtime/src/platform/ProgramStart.{hpp,cpp}` | 02 |
| JIT symbol table | CMake `EcoJitSymbols` (`runtime/src/jit/symbols/`), generator `cmake/EcoGenJitSymbols.cmake`, `runtime/src/codegen/JitSymbolTable.h`, hand list `runtime/src/codegen/JitLibcSymbols.cpp` | 04 |
| libcall probe; host check | `eco-jit-libcall-probe` (`LibcallProbe.cpp`); target `check-jit-symbols` (run by `check` and `full`) | 04 |
| launcher | `runtime/src/platform/EcoRunLaunch.hpp`; C ABI body `runtime/src/codegen/EcoRunLaunch.cpp` | 05 |
| new Elm module | `compiler/src/Terminal/Run.elm` | 05 |
| CLI test targets | `run-eco-run-front-tests` (in `full`; top-level `CMakeLists.txt`), `run-eco-run-cli-tests` (run by `bootstrap`; defined in `compiler/CMakeLists.txt`) | 05 |
| parity targets | `run-jit-run-e2e-quick` (in `full`), `run-jit-run-e2e` (Gate B2), `run-jit-run-e2e-gc`, `run-eco-run-process-tests`, `run-eco-run-controls`, `run-eco-run-census` | 06 |
| quick list | `test/eco-run-quick.txt`, from `test/scripts/eco-run-kernel-families.py` | 06 |
| object lowering header | `runtime/src/codegen/EcoObjectLowering.h` | 08 |
| code slab | `runtime/src/jit/CodeSlab.{h,cpp}` | 08 |
| program loader | `runtime/src/jit/EcoProgramLoader.{h,cpp}`, CMake `EcoProgramLoader` | 08 |
| same-objects check tool | `eco-native-lower-check` (`EXCLUDE_FROM_ALL`) | 08 |
| linker selection; LLVM-free JIT types | `runtime/src/jit/EcoJITLink.{h,cpp}`; `runtime/src/jit/EcoJITTypes.h` | 09 |
| link benchmark tool | `eco-jit-link-bench` (`EXCLUDE_FROM_ALL`, not shipped) | 09 |
| TLS names; host offsets | `runtime/src/codegen/EcoTlsSymbols.h`; `runtime/src/jit/EcoJitTls.h` | 10 |
| object cache | `runtime/src/jit/EcoRunCache.{h,cpp}` (CMake `EcoRunCache`), `EcoRunCacheEnv.def`, `EcoRunBuildId.{h,cpp}`, `runtime/src/codegen/EcoObjectLoweringKey.cpp` | 11 |
| cache tests and tool | `test/jit/EcoRunCacheTest.cpp` (`run-eco-run-cache-test`), `test/eco-run/run_cache_test.py`, `eco-run-cache-tool` | 11 |
| benchmark history | `local-dev/bench-run-history/` with `bin/startup.py`, `bin/peak.sh`, `bin/tls-selfbuild.sh`, `bin/compare.py`, `bin/jit-core.txt` | 01 (12 extends) |
| private unwinder | `cmake/EcoPrivateUnwind.cmake`, INTERFACE target `eco::private_unwind` | 14 |
| tooling and crash report | `runtime/src/jit/{JitTooling,JitCodeMap,JitCrashReport,JitDebugRegistration}.{h,cpp}` (`JitDebugRegistration` JITLink only), library `EcoRunCrashReport` | 13 |
| one version string; bundle sizes | `cmake/EcoVersion.cmake`; `test/scripts/report-bundle-sizes.sh` | 13 |
| user page | `docs/eco-run.md` | 13 |

**C++ and Elm interfaces**

| thing | name | owner |
|---|---|---|
| start sequence | `eco::runProgram(const eco::ProgramHooks &) -> eco::ProgramResult`; `eco::ProgramHooks` (`registerKernelGcRoots`, `installStackMap`, `initGlobals`, `registerEffectManagers`, `beforeMain`, `callMain`, `afterMain`, `newThread`, `honourExitMajorGc`, `context`); `eco::ProgramStatus`; `eco::kProgramStackSize` | 02 |
| process setup, in two parts (M7) | `eco::initProgramProcess()`; `eco::installExitStatistics()` | 02 |
| guest argv | `extern "C" void eco_set_guest_argv(int argc, const char *const *argv)` (copies); `eco::guestArgv` | 02 |
| EcoRunner on the 64 MiB thread | `EcoRunner::Options::programThread` (default false) | 02 |
| driver | namespace `eco::run`: `Options`, `Command`, `parseCommandLine`, `LoadedProgram`, `lowerAndLink`, `runLoadedProgram`, `runTool`, `kHostFailureStatus` (125) | 03 |
| shared lowering helpers | `eco::closedWorldPipelineOptions()`, `eco::runEcoToLLVMPipeline(...)` in `EcoPipeline.h` | 03 |
| report helpers | `eco::LoweringStats::processEpoch()`, `LoweringStats::print(os, title)` | 03 |
| JIT options added | `EcoJITOptions::verifyTranslation`, `objectCompiled` | 03 |
| symbol registration | `eco::registerRuntimeSymbols(eco::EcoJIT &)` (name unchanged; fails naming missing symbols), `eco::runtimeSymbolNames()`, `eco::jit::kArchiveSymbols`, `kLibcSymbols` | 04 |
| engine initialisation and errors | `EcoJIT::initialize() -> llvm::Error` (public); `EcoJIT::echoSessionErrors(prefix, os)`; no process search | 04 |
| CLI | `Terminal.Main` command `run`; `Terminal.splitAtSeparator`, `wantsHelp`; `Make.Output` gains `Run (List String)`; `Reporting.quiet` (style `Quiet`); `RegistryPolicy` gains `NormalQuiet`; `Exit.MakeRunNoMain`, `MakeCannotRun` | 05 |
| kernel entries | `Eco.NativeDriver.runJit : Settings -> Launch -> Task String Never`, `Launch`, `Cache = CacheIn String \| NoCache`, `processId : Task Never Int`, `runSupported : Task String ()` | 05 |
| C ABI and launcher | `eco_native_run_jit(...)` (with `cacheDir`; weak stub returning -1 in `eco_native_stub.cpp`); `eco::platform::locateEcoRun`, `ecoRunArgv`, `staleHandOffFiles`, `replaceProcess`, `runUnsupportedReason`, `runUnsupportedHere`, `kRunUnsupportedOnWindows`; `ecoRunBuildPath`, `ecoBuildTreeRoot` in `EcoBootConfig.h` | 05 |
| harness runner flags | `aot-e2e-runner --engine=aot\|eco-run\|parity`, `--mlir-from=compile\|jit`, `--eco-run=<path>`, `--eco-run-flag=<flag>`; directives `-- PARITY:` and `-- PARITY-MASK:` | 06 |
| multi-section stack map | `Elm::StackMap::addSection(data, size, Ownership::Copy\|Borrow, loadBase, error) -> SectionId` (0 on failure), `removeSection`, `numSections`, `verifySections` | 07 |
| object lowering | `eco::lowerMlirToObjects`, `eco::ObjectFlavour { Linker, Jit }`, `ObjectLoweringOptions`, `LoweredObjects`, `LoweringStage`, `LoweringError` | 08 |
| object flavour fields | `EcoBackendJob::inlineTls` (replaces the `kind == EmitObjectFile` tests), `EcoObjectCodegenOptions::dwarfUnwindAlways`, `functionSections`, `EcoBackendJob::maxSymbolsPerObject`, `emitToMemory` | 08 |
| object engine | `EcoJIT::create(const EcoJITOptions &)`, `addObject`, `materializeAll`, `stackMapSections`, `codeSlabRange`; `EcoJITOptions::{codeSlabBytes, stackMap}`; `eco::jit::CodeSlab` | 08 |
| loader | `eco::jit::loadProgram`, `LoadOptions`, `LinkedProgram`, `applyLoadFlags` (11 splits it into `objectLoweringOptions`, `linkObjects`, `engineKeyFacts`) | 08 |
| program entry symbol in every flavour | `eco_main` (`int64_t eco_main(void)`) | 08 |
| EcoRunner levels | `EcoRunner::Options::{optLevel, splitCodegen, parallelOpt}` (replace `enableOpt`) | 08 |
| linker-neutral events (M28) | `eco::jit::JitSymbol`, `JitObject`, `JitObjectListener`, `EcoJITOptions::objectListeners`, `objectTransform` | 09 (step 0.7, either outcome) |
| JITLink layer (GO only) | `eco::jit::JITLinkerKind`, `selectJITLinker`, `EcoJITOptions::linker`, `linkPlugins`, `EcoJIT::objectLinkingLayer()`, `EcoRunner::Options::linker` | 09 |
| host TLS (GO only) | `eco::jit::hostTlsOffsets()`, `HostTlsOffsets`, `checkHostTlsOffsets`, `decideHostTls`, `decideHostTlsWith`, `rewriteInlineTlsRelocations`, `EcoJITOptions::hostTls`, `ObjectLoweringOptions::jitInlineTls` | 10 |
| cache | namespace `eco::run::cache`; `eco::run::buildId()`, `sharedLibraryIds()`; `eco::appendObjectLoweringKey`; `eco::ecoTargetIdentity` | 11 |
| backend check | `eco::checkStatepointFramePointers(const llvm::Module &)` | 14 |
| JIT code registry; walk floor | `Elm::StackUnwind::JitCode::{add, remove, contains, any}`; `ThreadLocalHeap::setStackWalkFloor` | 14 |
| tooling | `eco::run::ToolingOptions`, `makeCodeMapListener`, `findJitCode` (`JitCodeMap.h`), `toolingLinkPlugins` and `GdbJitRegistrationPlugin` (GO), `installCrashReporter`, `rearmCrashReporter`, `markGuestStarted`, `prepareCrashReporterThread`, `forgetCrashReporterThread` | 13 |

**Environment variables** (M23). `ECO_RUN` alone is the path of the binary. `ECO_RUN_*` are
settings of `eco-run` that never change an object or how it is linked, so they are outside 11's
key. `ECO_JIT_*` change the objects or the linking and are always part of 11's key. No `ECO_TEST_*`
variable is read by shipped code.

| variable | meaning | owner |
|---|---|---|
| `ECO_RUN` | the `eco-run` to start (`eco`, the harnesses) | 05 |
| `ECO_RUN_REPORT_LOWERING=1` | same as `--report-lowering` | 03 |
| `ECO_RUN_CODE_SLAB_MB` | size of the code slab (default 1.5 GiB, at most 2 GiB) | 08 (13 documents it) |
| `ECO_RUN_CACHE=0`, `ECO_RUN_CACHE_MAX_SIZE`, `ECO_RUN_CACHE_REPORT` | cache off; cap per directory (default 1 GiB); decision log | 11 |
| `ECO_RUN_PERF_MAP`, `ECO_RUN_JITDUMP`, `ECO_RUN_DEBUGGER`, `ECO_RUN_CRASH_REPORT` | tooling switches (M23) | 13 |
| `ECO_JIT_FUNCTION_SECTIONS`, `ECO_JIT_MAX_SYMBOLS_PER_OBJECT` | JIT lowering switches for 09's step 0 | 08 |
| `ECO_JIT_LINKER=rtdyld\|jitlink` | linker choice (GO only) | 09 |
| `ECO_JIT_TLS=0` | JIT objects use the call form (GO only) | 10 |
| `ECO_JIT_TLS_MUSL` | CMake option (default OFF) letting a static musl build try inline TLS (GO only) | 10 |
| `ECO_GC_WALK_CHECK=1` | run both stack walks and abort on a difference (runtime diagnostic, M27) | 14 |
| `ECO_RUNNER_FLAGS` | engine flags for `EcoRunner` and `ecoc -emit=jit`; not read by `eco-run` | 08 |
| `ECO_RUN_EXTRA_FLAGS`, `ECO_RUN_E2E_ENGINE`, `ECO_RUN_E2E_TAG`, `ECO_RUN_E2E_TIMEOUT_SECONDS`, `ECO_RUN_E2E_REAL` | read by the parity runner, its CMake targets and its control wrappers only (M30) | 06 |
| `ECO_RUN_WINDOWS` | CMake option (default OFF) enabling `eco run` on Windows | 05 (M25) |

**Invariant rows** (M1). Acceptance checks grep the row name, not the number.

| id | row name | owner |
|---|---|---|
| HEAP_099 | `ProgramStartOrder` | 02 |
| SYS_009 | `EcoRunHostContract` | 03 |
| CGEN_102 | `JitSymbolResolution` | 04 |
| SYS_010 | `ExecHandOver` | 05 |
| JIT_PARITY_001 | `JitParity` | 06 |
| HEAP_100 | `StackMapSections` | 07 |
| CGEN_103 | `ObjectFlavour` | 08 |
| CGEN_105 | `JitLinkLayer` (GO only) | 09 |
| CGEN_104 | `JitHostTls` (GO only) | 10 |
| JITC_001..003 | `JitCache` | 11 |
| HEAP_101 | `JitFrameWalk` | 14 |
| SYS_011 | `EcoRunCrashReport` | 13 |
| SYS_012 | `EcoRunReleaseBinary` | 13 |

### 3.6 Engine evolution

The order is the implementation order of Part 4 (M29), not the numbering.

1. **04 before 03** (M16). 04 replaces the hand table with the generated one and removes every
   process search from `EcoJIT`, proven on today's JIT hosts (`ecoc`, `test`, `stress-test`).
2. **03: the walking skeleton.** `eco-run` on today's `EcoJIT` IR path: one module, RuntimeDyld,
   `runEcoBackend(JITInvokePacked)`, but with the executable's closed-world options, LLVM IR
   verification off in translation, and the guest's `main` called directly from 02's `callMain`.
   Bound B-03 (M14): `eco-run` to guest `main` within 1.5 x `eco-boot-native --split-codegen=1` on
   the same MLIR and level.
3. **07, then 14, before 08.** 07 makes the stack map hold many sections, each added with
   `addSection` before its object's code can run, removed only when no frame of it can exist, and
   never replaced by `parse` afterwards (HEAP_100). 14 makes the GC walk step frames in JIT code
   (decided by address through its `JitCode` registry) by their frame record, with a private copy
   of libunwind for host frames, so no walk scans the registered FDEs. Native executables keep
   today's walk in production. 08, 09, 11 and 12 measure against 14's bound A2 (`eco-run`'s mean
   walk time at most 1.25 x the native executable's on a compiler-sized run).
4. **08: objects in memory.** `eco-run`, `EcoRunner` and `ecoc -emit=jit` load the objects of
   `eco::lowerMlirToObjects` through one loader: EcoSplit on N threads, the eco-tuned optimiser,
   the pinned target. Every byte the JIT loads comes from **one code slab** (M19): one reserved
   range of at most 2 GiB, committed as used, from which each object's single RuntimeDyld block
   (`ReserveAlloc`) is carved; host calls go through stubs inside it. 08 registers the whole slab
   with 14's `JitCode`. The IR path, `JITInvokePacked` and the `_mlir_` wrappers are deleted.
   Correctness never depends on placement (M3).
5. **09: JITLink, measured first** (M21, M28). Step 0 measures, with a standalone tool, a
   compiler-sized split program under both linkers at the partition counts of a 4-core, an 8-core
   and the host machine, at -O0 and -O2. GO if, with the mitigations kept (no per-function
   sections, a cap on symbols per object), JITLink's link + load time is at most 1.5 x
   RuntimeDyld's and its peak memory at most 1.10 x, in every cell. On **NO-GO** the series ships on
   RuntimeDyld (08's engine) and 10 is dropped; the decision on a release LLVM without assertions
   is the user's. On GO JITLink uses the same slab and becomes the default on Linux, and on macOS
   after a Mac run; Windows stays on RuntimeDyld.
6. **10: TLS fast paths, conditional.** Only if 09 is GO **and** rule R-10 is GO (M13: the
   all-workload geomean of `aot-notls / aot` >= 1.03, or the TLS-off self-build >= 3 % slower).
   Linux x86-64 only: an object transform rewrites the initial-exec relocations into GOT loads of
   absolute symbols holding the host's thread-pointer offsets. Expected outcome: NO-GO.
7. **11: the warm-start cache, linker-neutral.** Works on RuntimeDyld and on JITLink through
   08's `EcoJIT` interface.
8. **12: measurement only** (M26). Rules R-12a..R-12e decide whether lazy linking, lazy lowering or
   tiering are worth a later series. No product code.
9. **13: tooling and release, linker-neutral.** The perf map and the crash-report code map work on
   both linkers through the object-event interface; jitdump and debugger registration exist only
   under JITLink.

Every engine sub-plan from 08 on runs, in its acceptance, `build/test/test` (JIT E2E, on the same
engine), `build/test/stress-test` and one tiny-nursery `stress-test` run, since the port and stress
programs do not run under `eco-run` (M8). Never two test binaries of one build tree at once.

### 3.7 What "production ready" means here

`eco run P` and the executable built by `eco make P` behave the same to the program and to the
user, apart from start-up time, peak speed and the declared differences below:

- the same stdout, stderr and exit status for every AOT E2E program the parity gate runs (06);
- the same guest argv after `argv[0]`, environment, stdin and signal behaviour;
- the same heap configuration and GC behaviour (HEAP_082), including deep recursion on the
  64 MiB mutator stack;
- every kernel a native executable can link is available (04);
- it works in the static musl release bundle, the deb, and the macOS arm64 build (13);
- failures of `eco-run` itself are reported as 3.3 says, never as a silent wrong result.

**Declared differences from a native executable** (06's parity exceptions and 13's user page):

| difference | under `eco run` | ruling |
|---|---|---|
| `System.applicationPath` | the `eco-run` binary; a program cannot re-execute itself | M6 |
| `argv[0]` | the `.elm` path as typed (`eco-run` alone: `--program-name`, default the MLIR stem; the parity harness passes the native executable's path) | M6 |
| crash output | a crash report with Elm names for JIT frames on stderr before the process dies by the same signal; `ECO_RUN_CRASH_REPORT=0` turns it off | M24 |
| malloc | `eco`'s malloc for the flavour (glibc malloc, or jemalloc on static musl), not a native executable's (mimalloc on static musl) | M17, to be confirmed |
| `ECO_*` runtime variables | also configure the compile in `eco`, which runs first | 05 |
| port programs | no port host in `eco-run`; such programs are tested under EcoRunner only | M8 |

**Platform support**

| platform | status in this series |
|---|---|
| Linux x86-64, glibc (dev builds, deb) | supported and verified by the gates |
| Linux x86-64, static musl (release tar, zip, deb) | supported; `eco-run` is built there from 03; checks need the user's Docker build (03 step 7, 09 step 4, 10 step 7, 13) |
| macOS arm64 | supported; launcher, slab W^X, JITLink unwind registration and the frame-record walk are unverified until a Mac run ("Known unverified"); 14's walk stays off until its Mac step passes |
| Windows | `eco run` disabled (M25); `eco-run` is not shipped; the gap list is in 13 |
| Linux arm64 | not an eco target |

---

## Part 4: the sub-plan series

Each sub-plan is `plans/eco-run-jit-NN-<name>.md`. Numbers are names, not order.

**Implementation order** (M29): 01, 02, 04, 03, 05, 06, 07, 14, 08, 09 (stops at its step 0 on
NO-GO), 10 (only if 09 is GO and R-10 is GO), 11, 12 (measurements only), 13.

**A plan places requirements only on plans that land after it** (M29). A change to code that an
earlier plan created is a step of the later plan itself (for example 14 adds its private unwinder
to `eco-run`'s link line, which 03 created; 08 edits 03's and 04's tests).

Kinds: **product** builds product code; **measured first** decides GO/NO-GO from a measurement
before any product code; **measurement** adds no product code.

| NN | file | scope (from the plan's own goal) | depends on | kind |
|---|---|---|---|---|
| 01 | `eco-run-jit-01-baselines.md` | A new benchmark history `local-dev/bench-run-history/` with start-up, peak and TLS self-build sessions for Hello, Bench and the compiler, in dev and optimized mode, through the engines `aot`, `aot-serial`, `aot-notls`, `eco-run` and, once, `ecoc -emit=jit`. `compare.py rules` evaluates the series' numeric rules (R-10, B-03, T-08, R-12a, R-12b) and prints `not evaluated` when an input is missing. Owns the lowering report contract. Scripts only, Linux only. | none | measurement |
| 02 | `eco-run-jit-02-program-start.md` | One start sequence `eco::runProgram(const ProgramHooks &)` used by `eco_entry.cpp`, EcoRunner, `ecoc -emit=jit` and `eco_embed.cpp`, which fixes the stack-map-before-globals order; process setup split into `initProgramProcess` and `installExitStatistics`; `EcoRunner::Options::programThread`; the guest argv override `eco_set_guest_argv` read by the `System` kernel. | none | product |
| 04 | `eco-run-jit-04-symbol-table.md` | A symbol table generated at build time from the runtime and kernel archives plus a checked libc/libm list; `EcoJIT` with no process search; missing names reported by name on every path (pre-check of external declarations, lookup and `initialize()` errors); a build-time libcall probe; the weak-shadow check `check-jit-symbols`. Proven on `ecoc`, `test`, `stress-test`. Implemented before 03. | none | product |
| 03 | `eco-run-jit-03-host-binary.md` | The `eco-run` executable on today's `EcoJIT` IR path with closed-world options: command line (3.2), exit statuses (3.3), the lowering report, `EcoRunDriver`, shared pipeline helpers, the link recipe (no whole-archive; static musl from the start; `eco`'s malloc), the size record, the Docker musl check, and `run-eco-run-tests`. Bound B-03. | 02, 04 (01 for B-03) | product |
| 05 | `eco-run-jit-05-cli.md` | The `eco run` command: argument split at `--`, `Terminal.Run`, `Make.Run`, the quiet style, dev and optimized modes, the per-run hand-off file, the kernel entries `runJit`/`processId`/`runSupported`, the Windows refusal and `ECO_RUN_WINDOWS` (M25), the C ABI `eco_native_run_jit` and the launcher (find `eco-run`, build its argv, reset signals, exec), the `--split-codegen` bound, front and native CLI tests, SYS_010. | 02, 03, 04 | product |
| 06 | `eco-run-jit-06-parity-gate.md` | Engines `eco-run` and `parity` in the AOT E2E runner; MLIR from the JIT suite (`--mlir-from=jit`); the quick leg in `full`; the whole-corpus parity run beside `run-aot-e2e`; a process-behaviour script, negative controls, a GC-pressure leg, a kernel census; `programThread` in the JIT suite; parity directives; JIT_PARITY_001. | 02, 03, 04 | product (test code) |
| 07 | `eco-run-jit-07-multi-section-stackmap.md` | `Elm::StackMap` holds a set of sections: `addSection`/`removeSection`, safe from any thread while the mutator runs, correct for disjoint, overlapping or interleaved spans, each section indexed lazily once; `parse`/`parseInPlace` unchanged. Runtime only; HEAP_100. | none | product |
| 14 | `eco-run-jit-14-jit-frame-walk.md` | A GC stack walk that steps JIT frames with stack-map records by frame record and host frames with a private libunwind copy, so no walk scans the registered FDEs; used in production only when JIT code is registered (`JitCode`, by address); a fatal backend check that statepoint functions carry frame pointers; `noinline` wrapper calls; differential mode `ECO_GC_WALK_CHECK=1`; a walk statistic and bound A2; HEAP_101. Linux x86-64; macOS after a Mac step. | 02, 03, 07 | product |
| 08 | `eco-run-jit-08-objects-in-memory.md` | `eco::lowerMlirToObjects` through the AOT path (EcoSplit, eco-tuned optimiser, pinned target); the object flavour (CGEN_103); `EcoJIT` as an object loader on RuntimeDyld inside one code slab; one program loader for `eco-run`, EcoRunner and `ecoc`; entry `eco_main`; deletion of the IR path, `JITInvokePacked` and the wrappers; rule T-08. | 01, 02, 03, 04, 06, 07, 14 | product |
| 09 | `eco-run-jit-09-jitlink.md` | Step 0 measures JITLink against RuntimeDyld (M21) and lands the linker-neutral object events. On GO: JITLink behind the same `EcoJIT` interface, on the same slab, stack map sections through allocation actions, eco's own eh-frame registration, `ECO_JIT_LINKER`, Linux default, macOS after a Mac run, the POSIX RuntimeDyld code deleted. On NO-GO: stops, series ships on RuntimeDyld. | 01, 03, 04, 06, 07, 08, 14 | measured first |
| 10 | `eco-run-jit-10-tls-fast-paths.md` | Inline TLS bump state and root-stack cursor in JIT code on Linux x86-64: objects with `inlineTls = true` (byte-identical to AOT), an object transform from GOTTPOFF to GOT loads, absolute symbols holding the host's thread-pointer offsets, `ECO_JIT_TLS`. Step 0 reads R-10 from 01's sessions. | 01, 02, 03, 04, 06, 08, 09 (GO), 14 | measured first |
| 11 | `eco-run-jit-11-warm-start-cache.md` | An object cache: one verified pack file per entry, keyed by the MLIR bytes, every lowering option, linker and TLS flavour, target, non-run-only `ECO_*` variables and build IDs; atomic publish; every problem is a miss except M4's failed load; 1 GiB cap with eviction; linker-neutral; JITC_001..003. | 01, 03, 04, 05, 06, 08, 14 (09, 10 if GO) | product |
| 12 | `eco-run-jit-12-lazy-and-tiered.md` | Measures whether lazy linking (A1), lazy lowering (A2) or tiering (B) are worth building: extensions to 01's harness (first touch of partitions from page faults of the AOT executable), rules R-12c..R-12e beside R-12a/b, a decision record, and a tiering design appendix for a later series, not implementation-ready. | 01, 08, 11, 14 | measurement |
| 13 | `eco-run-jit-13-tooling-and-release.md` | Perf map and crash-report code map (both linkers), jitdump and debugger registration (JITLink only), the crash reporter (M24), the lowering report as shipped, one version string, `bin/eco-run` in the musl and macOS bundles, CI smoke tests and size report, documentation and help, the Windows status and gap list, a release checklist. | 01, 02, 03, 04, 05, 06, 08, 09 (step 0.7; its JITLink names if GO), 11, 14 | product |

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
  re-runs. A rule with a missing input is `not evaluated`.
- **Invariants.** Read `design_docs/invariants.csv` before changing codegen, runtime or
  representation code (at least HEAP_020, 034, 035, 082; CGEN_072, 074, 081; the REP_* rows).
  Read `test/tla/README.md` before touching `runtime/src/allocator/`. New rows have exactly six
  `;`-separated fields, no `;` inside a field.
- **Windows** stays buildable where it is cheap and unverified otherwise; `eco run` itself is off
  there (M25).
- **Front matter.** Each plan updates `status` and `updated` when its work lands or stops
  (`partial` with `remaining`, for example 09 on NO-GO), and the index row says what was decided.
- **Commit messages** follow `GITSTYLE.md`, go into `/work/commit.txt`, and carry no tool or
  assistant attribution trailer.

---

## Open decisions for the user

Each item gives the recommendation the series assumes meanwhile and what changes otherwise.

1. **D1 wording: members a guest can call, not archives linked whole** (04, M16). Recommended:
   accept. Otherwise `eco-run` needs whole-archive kernel links, which bring weak-definition
   shadowing risks and a larger binary, for no extra kernel.
2. **`eco-run`'s malloc** (M17, 03, 13). Recommended: `eco`'s malloc in each flavour (glibc malloc
   on glibc, jemalloc on musl), because `eco-run` does `eco`'s lowering work and the
   lowering-memory loop rejected the alternatives. Otherwise: a native executable's malloc
   (mimalloc on musl), so the guest's allocator matches exactly, but the lowering in `eco-run` gets
   slower and larger; 03's link recipe and 13's bundle text change. Related (08): if 08's
   peak-memory row fails, jemalloc on glibc builds too (as `eco-boot-native`).
3. **Quick `eco-run` leg in `full`** (M8). Recommended: accept (about 2 minutes). Otherwise the leg
   moves to Gate B2 and `full` no longer runs `eco-run` on a corpus.
4. **Quiet `eco run`** (M10). Recommended: accept. Otherwise progress lines on stderr while
   compiling (05 changes its `Quiet` style; stdout stays the guest's either way).
5. **JITLink and the release LLVM** (M21, M28). Recommended: let 09's step 0 decide. If it is
   NO-GO, keep RuntimeDyld and drop 10. The alternative is to rebuild the release (and dev) LLVM
   images without assertions, keeping an asserting build for validation, and re-run step 0.
6. **Windows disabled** (M25). Recommended: accept. Shipping `eco-run.exe` "unverified" would run
   programs whose GC misses roots in JIT frames. Fixing the Windows walk is a separate project.
7. **Tiering deferred** (M26). Recommended: accept; 12 records the numbers and keeps a design
   appendix. Otherwise a later series implements tiering; nothing in this series prepares it.
8. **Sub-plan 14's reach into the GC** (M27). Recommended: accept the new backend check (fatal on a
   statepoint function without frame pointers; AOT objects unchanged), the private libunwind copy,
   and `ECO_GC_WALK_CHECK`. Otherwise the JIT keeps the linear FDE scan (+6 s per compiler-sized
   run) and 08-12's compiler-sized measurements lose their bound.
9. **A bootstrap for the compiler rows** (01). Recommended: at the next bootstrap the user runs.
   Until then R-10 can be GO but not NO-GO, and 12's compiler rules are `not evaluated`.
10. *(Closed by sub-plan 10: on NO-GO it is dropped; JIT/AOT object identity alone does not justify
    the work, because 11 never shares objects with `eco make`. The number is kept so that the
    other items keep theirs.)*
11. **Cache cap and edit reuse** (11). Recommended: 1 GiB per cache directory; no reuse of
    unchanged partitions after an edit (a later plan, which measures a one-line edit itself).
12. **Debugger registration default** (13, JITLink only). Recommended: automatic when started under
    a debugger, plus `ECO_RUN_DEBUGGER=1`. Otherwise always on (start-up cost) or on request only.
13. **Bundle size limits** (13). Recommended: from the first measured build; otherwise a fixed
    budget the user gives.
14. **`--fault-around-4k`** (12) changes a host-wide kernel setting for minutes, with `sudo`.
    Recommended: only when the granularity verdict needs it, with the user's explicit consent for
    each session that uses it (12 step 4), and recorded.

### Known unverified

| item | verified by |
|---|---|
| macOS arm64 (no Mac here): the `posix_spawn(SETEXEC)` hand-over; Mach-O symbol generation and the ld64 link; slab W^X by `mprotect`; JITLink unwind registration; the frame-record walk; bundle and CI | 05 (`handover-state` case), 04/03, 08 step 4, 09 step 6, 14 step 11, 13 |
| static musl (needs the user's Docker build): `eco-run` link, allocator and libcall names (`sincos`, `exp10`, `bcmp`); build IDs; the private `libunwind.a`; JITLink and the walk in the release binary; TLS offsets | 03 step 7, 11 step 1, 14 step 4, 09 step 4, 10 step 7 |
| B-03: `eco-run` to `main` within 1.5 x `aot-serial` | 03 acceptance |
| T-08: JIT code and lowering within 1.10 x AOT; `eco-run` peak memory | 08 step 9 |
| A2: stack walk within 1.25 x native | 14, then 08, 09, 11, 12 |
| M21 link time and memory of JITLink against RuntimeDyld | 09 step 0 |
| R-10: worth of the TLS fast paths | 01 sessions, read by 10 step 0 |
| R-12a..e | 12 steps 3-5 |
| quick leg and Gate B2 durations | 06 steps 8 and 12 |
| `eco-run` binary size | 03 step 6; bundle sizes 13 |
| cache pack sizes and warm-start time | 11 step 9 |
| 12's estimate that about 93 % of call edges cross partitions | 12 step 4 (session `r12-a`) |

---

## What PR 33 contributes, and its gaps

**Contributes:** the CLI shape (`eco run`, guest arguments after `--`, `--optimize`, setting
flags); the guest argv hook (02's `eco_set_guest_argv`); the ready marker, kept as `eco-run
--ready-file` for the harnesses only; closed-world lowering for the JIT (03); `EcoJIT::initialize`
returning errors (04); the `test/jit/*` tests. Its `EcoJitExec.cpp` was the model for `eco-run`'s
driver. Its re-exec host (`--jit-exec` caught in `eco_entry.cpp`) is **not** adopted (D1), and its
`EcoArtifactCache`/`EcoUnitPlan` are not taken: 11 has its own pack cache, and reuse across edits
is a later plan.

**Gaps, and where the series closes them:**

- It relies on `dlsym` with `--export-dynamic-symbol`: glibc only, and only for kernels `eco`
  itself links (04).
- The JIT runs serially on one object (08), with the generic `makeOptimizingTransformer` and
  `tm = nullptr` (08).
- No TLS fast paths (10, measured first and likely dropped).
- Another copy of the runtime start sequence, which also ran module initializers after
  `initThread` (02 runs them before the heap exists, as a native executable's C runtime does).
- A parent process that waits for the guest and reads a status file. The series execs instead:
  the exit status is the guest's and the MLIR hand-off file is per run and deleted on read (05, M5).
- The linear FDE scan in the GC walk, present in its JIT as in today's (14).
- No Windows unwind registration, so no correct GC walk over JIT frames there (M25: disabled).
