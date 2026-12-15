---
status: not-started
updated: 2026-12-15
---

# `eco run` JIT 11: object cache for the lazy engine

Part of the series indexed in `plans/eco-run-jit.md`. The lazy-lowering contract of 2026-12-15
(M33, the round's `CONTRACT-LAZY.md`, sections 1-3) and the rulings M1-M32 where M33 does not
change them bind this plan; it cites them by number.

**Changes in the lazy rewrite.** The draft of 2026-12-14 cached one *pack* per program: the
objects of a whole-program lowering, keyed by the MLIR bytes. Under the lazy engine (08, M33a)
nothing is lowered as a whole any more: units are lowered on their first call. So an entry is now
one unit's object, keyed by that unit's content (M33h makes units static and deterministic), plus
one entry each for the data unit and the stub object. Reuse after an edit, a non-goal before,
falls out: unchanged units have unchanged keys. Entries are written by a background thread that
never delays start or exit. A verified entry that fails to load is deleted and its unit lowered
afresh (M33g replaces M4). Kept from the draft: the build ID, the environment classes and their
archive check, the field-count guards, the private-directory and inode checks, the cap and
eviction, the report file, `ECO_RUN_CACHE*`, the `jit-cache` folder and the test tool.

## Goal

When this plan is done:

- `eco-run --cache-dir=<dir>` keeps one verified file per lowered unit in `<dir>`. Before a unit
  is lowered, the engine computes the unit's key and looks it up. A hit hands the stored object to
  the same link-and-publish path a fresh object takes (M33f); a miss lowers the unit and, after it
  linked, queues it for storing. Lookups happen up front for the data unit, the stub object and the
  units of `__eco_init_globals` and `eco_main` (contract 3.1), and on a unit's first call for the
  rest (contract 3.2); under `--eager` all lookups happen up front.
- The key of an entry covers the unit's content (a BLAKE3 digest of the unit module as it is handed
  to translation, Design 2) and every input that changes its object: the lowering options (level,
  object flavour CGEN_103, and the rest of 08's options, guarded by a field count), the linker and
  inline-TLS flavour (09 and 10, if GO) with the TLS offsets, the target triple, CPU and features,
  `ECO_JIT_UNIT_MAX_OPS`, every `ECO_*` variable not classified run-only, the files such variables
  name, the build ID of `eco-run` and of its shared libraries, and the LLVM version.
- An edit to a program reuses every unit whose content it does not change. A one-line edit of an
  `Int` literal in one function makes exactly one code unit miss at -O0 (test `edit-reuse`).
- Writing never delays the guest's start or the process exit. Writes run on one detached thread;
  at exit, pending writes are dropped, not awaited. A dropped or interrupted write leaves either
  nothing or a temporary file that a later run removes, never a partial entry.
- No cache problem changes what the program does or its exit status: not corruption, permissions,
  a full disk, `RLIMIT_FSIZE`, a race, a network file system or a crash of another `eco-run`. Each
  is a miss, or turns the cache off. A verified entry whose object fails the pre-link check or the
  link is deleted and its unit lowered afresh (M33g); only if the fresh object also fails does the
  run end with 125 (M33g's general rule, owned by 08).
- The cache is linker-neutral (M21): it hands object bytes to 08's link-and-publish function, which
  works on RuntimeDyld (08) and JITLink (09, if GO).

**Non-goals.**

- Skipping parse, verification and the whole-program MLIR pipeline. They stay up front on every run
  (contract 1, answer 1): about 0.85 s + 3.0 s for the compiler (M32's figures). A warm start skips
  only LLVM work. Caching the pipeline's output is a possible later plan (open question 3).
- Stable symbol names across edits. Today's front end numbers specializations, lambdas and string
  literals in discovery order (Current state 3); an edit that adds or removes one renames later
  ones, and the units that name them miss. Fixing the numbering is a front-end plan (open
  question 2).
- Speculative lowering of units nobody has called (M33k). The optional *preload* (Design 10.3) only
  links objects already in the cache, before `main`, and is built only if step 9's estimate says it
  pays.
- A shared, per-user or default cache directory (M9). Sharing objects with `eco make`.
- Windows: the cache is off there (not designed or verified for it; M31 U2 enables `eco run` on
  Windows, unverified, and that does not change this).

## Depends on / provides

### Uses

| from | interface | used for |
|---|---|---|
| contract 3 (08) | the lazy engine: the LLVM-dialect module alive and read-only for the run (3.1.1); the unit plan and program index (3.1.2, 3.3, M33h); the stub object and data unit made up front (3.1.3, M33i); the init and main units lowered before `runProgram` (3.1.4); the resolver, compile threads and publish order (3.2, 3.5, M33d-f); `ECO_JIT_UNIT_MAX_OPS`, `ECO_JIT_EAGER`, `--eager`, `--jit-threads` (3.8); CGEN_106 `JitLazyUnits`, HEAP_102 `JitLazyResolve`, CGEN_103 `ObjectFlavour` | where lookups and stores happen; what a unit's object depends on |
| 08 (names ASSUMED, table below) | the engine, its options, the three stages of making a unit's code | the hook points of Design 1 |
| 03 | `eco-run`'s driver and command line: `--cache-dir=<dir>`, `--no-cache` (the later wins), `--verbose`, `--report-lowering` (index 3.2, contract 3.8); the exit-time lowering report (contract 4, row 03); the input read once into private memory and `--delete-input` (M5); the test script `test/eco-run/run-eco-run-tests.sh` (target `run-eco-run-tests`) and its inputs `HelloRun.mlir`, `ArgsRun.mlir` (Stage 1) and `test/eco-run/mlir/exit_code.mlir` (exit status 37) | configuration, inputs of the tests |
| 05 | `eco run` passes `--cache-dir=<stuff>/jit-cache`, or `--no-cache` under `eco run --no-cache` (M9); `test/scripts/check-eco-run-cli.sh` (target `run-eco-run-cli-tests`) | step 8 |
| 06 | harness children get no `--cache-dir` unless forwarded with `ECO_RUN_EXTRA_FLAGS` (M30); the `-- RLIMIT-FSIZE:` test directive must keep working | acceptance, the SIGXFSZ rule |
| 01 | the start-up harness (pre-round names: `local-dev/bench-run-history/bin/startup.py --engines=eco-run --eco-run-flags=...`, `peak.sh --cache`, `compare.py startup`), its refusal of `ECO_RUN_*` in the session, and the lazy metrics of the rewrite (time to `main`, time to exit, units lowered, lazy pause count and total) | step 9 |
| 04 | the missing-symbol pre-check over the up-front module's external declarations (contract 4, row 04) | a missing kernel is still reported before `main` on a warm start |
| 09 (if GO) | `eco::jit::selectJITLinker(std::optional<JITLinkerKind>)` in `runtime/src/jit/EcoJITLink.h`, `ECO_JIT_LINKER` | the `jit-linker` key line |
| 10 (if GO) | `eco::jit::decideHostTls(const EcoJITOptions &, std::string *)` returning `std::optional<HostTlsOffsets>`, `HostTlsOffsets { bumpState, rootSp }` in `runtime/src/jit/EcoJitTls.h`; the lowering field `jitInlineTls`; `ECO_JIT_TLS` | the `inline-tls` and `inline-tls-offsets` key lines |
| 14 | bound A2 on a compiler-sized run | step 9 |

**Names assumed from 08.** 08 is rewritten in the same round as this plan; the contract fixes its
architecture but not these code names. This plan uses the names in the middle column. Step 6.0
maps each to 08's real name (or splits 08's code where one function does two stages); nothing else
in the plan depends on the spelling.

| role (contract section) | name used here | what 11 needs of it |
|---|---|---|
| the engine (3) | `eco::jit::LazyEngine` | a pointer to a `UnitObjectCache` in its options; the calls of Design 1 |
| its options (3.5, 3.8) | `eco::jit::LazyEngineOptions` | gains `UnitObjectCache *unitCache = nullptr` (step 6) |
| the per-run lowering options: level, flavour and the rest (3.6) | `eco::jit::UnitLoweringOptions` | field-counted into the key (Design 4.2) |
| a unit and its members (3.3) | `eco::jit::UnitId`, `UnitPlan::members(UnitId)`, `UnitPlan::root(UnitId)` (the function the unit was built from) | members for the pre-link check, root for reports |
| making a unit's code (3.2, 3.6) | `buildUnitModule(UnitId) -> mlir::OwningOpRef<mlir::ModuleOp>`; `lowerUnitModule(mlir::ModuleOp, const UnitRequest &) -> llvm::Expected<std::unique_ptr<llvm::MemoryBuffer>>`; `linkAndPublish(UnitId, std::unique_ptr<llvm::MemoryBuffer>) -> llvm::Error` | the hook goes between the first two and after the third |
| the per-unit arguments of `lowerUnitModule` other than the module (3.6: EcoSplit's export lists, the `EcoBackendJob` fields, the LLVM module name) | `eco::jit::UnitRequest` | field-counted into the key |
| the data unit (M33i) | `buildDataUnitModule()`; lowered by `lowerUnitModule` | the same hook |
| the stub object (3.4) | `StubInput` (the program index records the generator reads), `makeStubObject(const StubInput &) -> std::unique_ptr<llvm::MemoryBuffer>` | its content digest |
| the up-front step (3.1.3-4) and the first-call step (3.2) | `LazyEngine::prepare()`, `LazyEngine::produceUnit(UnitId)` on a compile thread | where the lookups happen |

**Order (M33b).** 11 lands after 01, 02, 04, 07, 08, 03, 14, 05, 06, 09 (possibly stopped at its
step 0) and 10 (possibly never built). Under M29 it places no requirement on them: every change it
needs in their code is a step here, with the edit (08's engine and lowering, step 3 and 6; 03's
driver, help text and test script, steps 6 and 7; 05's `Make.elm` and script, step 8). Code that
must compile whether 09 and 10 landed uses `__has_include` and `requires` tests (Design 4.4). Three
things would make step 6 smaller if 08 provided them from the start; they are listed under
"Contract changes" as requests, not requirements.

### Provides

| thing | name and location |
|---|---|
| the engine's view of the cache | new `runtime/src/jit/EcoUnitCache.h`: `eco::jit::UnitObjectCache` (abstract), `eco::jit::CachedKind { CodeUnit, DataUnit, StubObject }`, `eco::jit::UnitCacheKey`, `eco::jit::Digest` |
| content digest | new `runtime/src/jit/EcoUnitDigest.{h,cpp}`: `eco::jit::unitContentDigest(mlir::ModuleOp)`, `eco::jit::stubContentDigest(const StubInput &)` |
| key lines of lowering requests | new `runtime/src/jit/EcoUnitLoweringKey.cpp`: `eco::jit::appendUnitLoweringKey`, `eco::jit::appendUnitRequestKey` (declared beside 08's structs) |
| engine facts | `eco::jit::EngineKeyFacts`, `eco::jit::engineKeyFacts(const LazyEngineOptions &)` (beside 08's engine) |
| target identity | `eco::EcoTargetIdentity`, `eco::ecoTargetIdentity(const EcoObjectCodegenOptions & = {})` in `EcoBackend.{h,cpp}` |
| cache library (LLVM Support only: no MLIR, no runtime) | new `runtime/src/jit/EcoRunCache.{h,cpp}`, namespace `eco::run::cache`, static library `EcoRunCache`; the class `eco::run::cache::Cache` implements `UnitObjectCache` |
| environment classes | new `runtime/src/jit/EcoRunCacheEnv.def` |
| build identity | new `runtime/src/jit/EcoRunBuildId.{h,cpp}`: `eco::run::buildId()`, `eco::run::sharedLibraryIds()` |
| CLI meaning | `--cache-dir=<dir>`, `--no-cache` (03's parser, unchanged) |
| environment (all `ECO_RUN_*`, run-only, M23) | `ECO_RUN_CACHE=0` (off), `ECO_RUN_CACHE_MAX_SIZE=<n>[K\|M\|G]` (cap, default 1 GiB), `ECO_RUN_CACHE_REPORT=<file>` (decision log); `ECO_RUN_CACHE_PRELOAD=0\|1` only if step 10 builds preload |
| test tool (not shipped, `EXCLUDE_FROM_ALL`) | new `test/jit/eco-run-cache-tool.cpp`, target `eco-run-cache-tool` (subcommands `info`, `verify`, `reseal`) |
| tests | `test/jit/EcoRunCacheTest.cpp` (`eco-run-cache-test`, `run-eco-run-cache-test`), `test/jit/EcoUnitDigestTest.cpp` (`eco-unit-digest-test`, `run-eco-unit-digest-test`), `test/eco-run/run_cache_test.py` and `test/eco-run/src/CacheEdit.elm` (run by `run-eco-run-tests`), `test/scripts/check-run-cache-env.py` and `test/scripts/check-run-cache-env-test.sh` |
| front end | `jit-cache` reserved as a `--builddir` name (`Make.jitCacheFolder`) |
| invariant rows | `JITC_001`, `JITC_002`, `JITC_003`, category `JitCache` (M1) |

## Current state (verified 2026-12-15)

1. **No object cache exists.** `grep -rn 'EcoArtifactCache\|EcoUnitPlan\|ECO_OBJ_CACHE\|ECO_RUN_CACHE'`
   over `runtime/`, `compiler/src` and `test/` finds nothing. `runtime/src/jit/EcoJIT.h:41`
   includes `llvm/ExecutionEngine/ObjectCache.h`, and nothing uses `ObjectCache`.

2. **What a unit module holds** (the lazy engine builds units as EcoSplit builds partitions,
   contract 3.3 and 3.6). From `runtime/src/codegen/EcoSplit.{h,cpp}`:
   - owned definitions, moved in the source module's order (`EcoSplit.cpp:729`);
   - a declaration of every symbol they name, "with all of the definition's attributes" but no body
     or initializer (`EcoSplit.h:15-19`; `EcoSplit.cpp:666-677`), so a callee's whole-program
     facts (`gc-leaf-function`, the `eco-cap-*` attributes) are in the caller's module;
   - import copies of `$cap` functions, only above -O0 (`EcoSplit.h:20-24`), and leaf import
     copies under `cgu` (`EcoSplit.h:27-37`): bodies of functions owned elsewhere;
   - the source module's attributes (`EcoSplit.cpp:640-642`) and module flags, including the
     whole-program flag `eco-list-chunks` (`EcoSplit.cpp:603-611`);
   - the whole-program stamp `function-inline-threshold` on solo callees (`EcoSplit.cpp:425`,
     `:742`).

   Per partition, the worker also takes inputs that are not in the module: the export lists
   (`EcoSplit.cpp:901`, `:955`), the `EcoBackendJob` fields (`EcoBackend.h:228-296`), and the LLVM
   module name `"eco-part-" + i` (`EcoSplit.cpp:922-923`), which ends up in the object's
   `STT_FILE` symbol. It renames `main` to `eco_main` after translation (`EcoSplit.cpp:935`).
   Before splitting, `compactCalls(module)` rewrites the whole module (`EcoSplit.cpp:844`).

3. **Symbol names are global counters.**
   - A specialization is `<Module>_<name>_$_<specId>` (`compiler/src/Compiler/GenerateMlir/
     Functions.elm:642-648`); `SpecId` is the registry's next free number (`compiler/src/Compiler/
     IR/Mono.elm:3289-3297`; `GlobalOptimize.elm:91`, `:116`, `:521`).
   - A lambda is `<home>_lambda_<uid>` (`compiler/src/Compiler/GenerateMlir/Expr.elm:1307-1311`).
   - A non-empty string literal is the global `__eco_str_<N>`, `N` a per-module counter in walk
     order with no deduplication (`runtime/src/codegen/Passes/EcoToLLVMTypes.cpp:247-253`).
   - The compiler's own module (split census of 2026-12-11,
     `/work/stats-lowering-mem/M7diag.owners`): 80,545 defined functions, 6,382,444 MLIR
     operations (median 18 per function, p99 843, largest 35,618); spec ids up to 53,082; all
     12,426 lambdas are named `Terminal_Main_lambda_<uid>` with `uid` up to 51,504.

   So an edit that adds or removes a specialization, a lambda or a non-empty string literal
   renumbers the later ones, and every unit that defines or names one of them changes.

4. **No source locations.** The front end gives every operation `Mlir.Loc.unknown`: the elm-mlir
   package's `Mlir.Loc` exposes only `unknown` (`~/.eco/0.2.0/packages/the-sett/elm-mlir/6.0.0/src/
   Mlir/Loc.elm:86`), `mlirOp` uses it (`.../Mlir/Mlir.elm:336-340`), and the compiler's only
   uses are `Loc.unknown` (`Compiler/GenerateMlir/Backend.elm:455`, `TypeTable.elm:280`). So
   printing locations in the digest costs no reuse today.

5. **MLIR printing options.** `mlir::OpPrintingFlags` (`/opt/llvm-mlir/include/mlir/IR/
   OperationSupport.h:1245-1347`) has `elideLargeElementsAttrs`, `elideLargeResourceString`,
   `printLargeElementsAttrWithHex`, `enableDebugInfo`, `printGenericOpForm`, `assumeVerified`,
   `useLocalScope`, `printValueUsers`, `printUniqueSSAIDs`, `printNameLocAsPrefix`. Its constructor
   reads the global command-line options when they are registered; `ecoc.cpp:496-497` and
   `eco-boot.cpp:674-675` register them.

6. **What else changes objects.**
   - The target CPU is pinned: `kEcoTargetCPU` (`x86-64-v3`, `apple-m1`) and empty
     `kEcoTargetFeatures` (`runtime/src/codegen/EcoBackend.h:67-84`).
   - `defaultCodegenArgs()` feeds `cl::ParseCommandLineOptions` constants
     (`EcoBackend.cpp:914-945`), so they are part of the binary.
   - `ECO_LOWERING_VALIDATION` is a compile definition (`EcoSplit.cpp:917-921` reads it).
   - **Environment.** `grep -aoE` over the built lowering archives finds 47 distinct `ECO_*` names
     in `build/runtime/src/codegen/libEcoPasses.a`, 2 in `libEcoDialect.a` and 48 in
     `libEcoNativeDriverStatic.a` (all 2026-12-14 builds). Every name with a diagnostic suffix
     (`_DUMP`, `_STATS`, `_CENSUS`, `_CENSUS_OPS`, `_REPORT`, `_DEBUG`, `_TRACE`, `_VALIDATE`,
     `_TIMES`) is one of the 30 names of the bypass class (Design 4.5). The only names a run-only
     rule would ignore are `ECO_LOWERING_STATS_CSV` and `ECO_LOWERING_TIMELINE`
     (`LoweringStats.h:23-31`: report output only).
   - **Files read by lowering.** The only file input is `ECO_CAP_INLINE_LIST`
     (`EcoBackend.cpp:5062-5074`, `std::ifstream in(lf)`).

7. **How a guest ends.** `Platform.exit`-style kernels call `std::fflush(nullptr); std::exit(code);`
   on the mutator thread (`system-kernel-cpp/src/eco-system/System/System.cpp:294-296`), so
   `atexit` handlers and static destructors run while other threads still run.

8. **`LoweringStats`.** `record` may run on many threads, but "`print` must not run while any thread
   may still be recording" (`runtime/src/codegen/LoweringStats.h:15-21`, `:121-123`). A background
   writer therefore must not record into it (Design 11).

9. **Children in tests.** SYS_007 and SYS_008 (`design_docs/invariants.csv:797-798`): no production
   path calls `fork()`; test harnesses start children through `Elm::platform::spawnChild`
   (`runtime/src/platform/Spawn.hpp:150`; `SpawnSpec` `:79`; `waitChild` `:178`). `Spawn.cpp` is compiled into
   the runtime libraries of `runtime/src/codegen/CMakeLists.txt` (`:450`, `:565`; its
   `ECO_SPAWN_HAVE_ADDCHDIR_NP` property is set at `:16-23`).

10. **Build identity** (from the draft's spikes, `jit-series/11/spike/buildid.cpp`, 2026-12-14).
    The Linux presets link with LLD (`CMakePresets.json:15-16`); `ecoc` carries an 8-byte
    `NT_GNU_BUILD_ID`; `dl_iterate_phdr` reads the main program's note equal to `readelf -n` for
    dynamic and static glibc executables linked with `--build-id=sha1`. Static musl: UNVERIFIED
    (step 1 checks it). Glibc dev binaries load `libstdc++`, `libunwind.so.1`, `libcurl`, `libssl`
    and others; LLVM and MLIR are static.

11. **Hash cost** (draft spike `jit-series/11/spike/hashbench.cpp`, Xeon 6521P, 2026-12-14):
    BLAKE3 (`llvm/Support/BLAKE3.h`) 14-16 ms per 93 MiB; SHA-256 211-215 ms; XXH3-128 7-9 ms.

12. **File-system costs of many small entries** (spike `jit-series/lazy/11/fsbench.cpp` and
    `fscold.cpp`, 2026-12-15; ext4 on LVM through the container's overlay; 40,000 or 20,000 files
    of log-normal size around 2.5 KB, mean 4.15 KB, in 256 shard directories):

    | operation | cost |
    |---|---|
    | write a temp file, close, `rename` into a shard | 22.0 us per entry |
    | hit: `open` + `fstat` + `pread` + `close`, page cache warm | 4.6-5.7 us |
    | absent: `open` gives `ENOENT` | 4.3 us |
    | hit, data not in the page cache, serial | 328-457 us |
    | the same, 8 threads / 32 threads | 24 us / 5.9 us per entry |
    | `open` + `posix_fadvise(WILLNEED)` + `close` for 20,000 entries, then serial reads 3 s later | 124 ms, then 102 ms |
    | one pack of the same 20,000 objects: warm `pread` per entry / cold sequential read of all | 1.07 us / 49 ms |
    | scan one shard (`readdir` + `fstatat`, 155 files) / all 256 shards (40,000 files) | 0.3 ms / 57 ms |
    | `unlink` | 10.6 us per entry |

13. **SIGXFSZ in one thread** (spike `jit-series/lazy/11/xfsz.cpp`, Linux 6.12, glibc): with
    `RLIMIT_FSIZE` 4096, a thread that blocked `SIGXFSZ` with `pthread_sigmask` gets a short write
    and then `-1`/`EFBIG`, and the process lives; a later write past the limit by the main thread,
    which kept the default action, kills the process with `SIGXFSZ`. Static musl and macOS:
    UNVERIFIED (step 5's `FileSizeLimit` case runs on each build flavour that runs the unit tests).

14. **Julia's object cache** (`/work/julia/src/objcache.{h,cpp}` and its history, read 2026-12-15).
    One LMDB database per triple, keyed by SHA-1 of the module's bitcode plus the LLVM version, a
    hash of the codegen sources, the GC ABI and `jl_tls_offset` (`objcache.cpp:367-387`); a writer
    thread fed by a queue; writes "dropped if still pending at exit" (`objcache.h:44-45`); exit
    gives the writer 100 ms and then leaves it (`objcache.cpp:716-760`). Its lessons are Design 12.

## Design

### 1. Where the cache sits

The engine makes each unit's code in three stages (names from the table above):
`buildUnitModule`, `lowerUnitModule` (translation, the eco backend, code generation) and
`linkAndPublish` (M33f). The cache sits between the first two and after the third. The same
sequence runs on a compile thread for every kind of entry, up front or on a first call:

```
produce(kind, unit)                                         on a compile thread (M33d)
  m      = buildUnitModule(unit)            (or buildDataUnitModule; the stub: StubInput)
  if cache:
    d    = unitContentDigest(*m)            (or stubContentDigest(input))   "  cache digest"
    key  = cache.key(kind, root, d, appendUnitRequestKey(request))
    obj  = cache.lookup(key)                                                "  cache lookup"
    if obj:
      if preLinkCheck(obj, unit) and linkAndPublish(unit, obj) succeeds:    "  cache check"
        cache.linked(key, nullptr, /*wasHit=*/true); return
      cache.loadFailed(key, why)            deletes the entry (Design 8); fall through
  obj    = lowerUnitModule(*m, request)     (stub: makeStubObject(input))
  copy   = cache ? copy of obj's bytes : null
  linkAndPublish(unit, obj)                 a failure: 08's M33g path, status 125
  if cache: cache.linked(key, copy, /*wasHit=*/false)     queued for the writer (Design 7)
```

- **The module digested is the module lowered.** `unitContentDigest` prints the very `ModuleOp`
  that `lowerUnitModule` then translates; nothing rebuilds it in between. The module itself comes
  from the one module parsed from the one private read of the input (M5).
- **When lookups happen.** Up front (before `runProgram`), on the compile threads in parallel: the
  data unit, the stub object, and the units of `__eco_init_globals` and `eco_main` (contract
  3.1.3-4). On the first call to any member of another unit, on the compile thread that the
  resolver handed the unit to (contract 3.2). Under `--eager` (or `ECO_JIT_EAGER=1`, or a
  platform of M33c) every unit is produced up front, each with its lookup.
- **Committed only after the unit linked.** `cache.linked` is called only after `linkAndPublish`
  returned success: the object is relocated, its stack map section added, its unwind data
  registered, its tooling events delivered and its slots written (M33f). The writer stores the
  entry later; the guest never waits for it.
- **Nothing on the Elm heap** (M33e). Every cache call allocates with `malloc` and does file I/O;
  none touches the Elm heap or reaches a safepoint. The mutator stays parked in the resolver
  during a lookup exactly as during a lowering.
- **Hosts without a cache.** `EcoRunner` (the JIT E2E suite), `stress-test` and `ecoc -emit=jit`
  share 08's engine and pass no cache (`unitCache == nullptr`), so they are unchanged.

### 2. What an entry holds, and what "the unit's content" is

Three kinds of entry, one file each (Design 5):

| kind | object | content digest |
|---|---|---|
| code unit | the object `lowerUnitModule` makes from a unit module (one per unit, M33h; the units of `__eco_init_globals` and `eco_main` included) | `unitContentDigest(unit module)` |
| data unit | the object of the data unit module (M33i) | `unitContentDigest(data unit module)` |
| stub object | the object `makeStubObject` makes (contract 3.4) | `stubContentDigest(StubInput)` |

**Choice of the content.** Three candidates were weighed:

| candidate | cost on a hit | complete? | verdict |
|---|---|---|---|
| the unit module printed in generic form into a BLAKE3 stream | extraction + one print | yes: the generic printer is the textual round-trip form | **chosen** |
| BLAKE3 of the LLVM IR bitcode after translation (Julia's way) | extraction + translation + bitcode write | yes | rejected: translation is a large share of a unit's lowering, and a hit would still pay it |
| a structural hash computed while extracting (op names, operand numbering, attribute storage) | extraction only | only if every attribute, property and type is serialized by hand | rejected: one missed field is a wrong hit; attribute storage hashes are pointer-based, so not stable across runs anyway |

MLIR bytecode would also be complete; it is the fallback if step 9 finds the text printer too slow
(Risks).

**The printing flags** are set explicitly, so no registered command-line option can change the
text (Current state 5):

```cpp
mlir::OpPrintingFlags flags;
flags.printGenericOpForm(true)
     .enableDebugInfo(/*enable=*/true, /*prettyForm=*/false)
     .assumeVerified(true)
     .useLocalScope(false)
     .printValueUsers(false)
     .printUniqueSSAIDs(false)
     .printNameLocAsPrefix(false)
     .elideLargeElementsAttrs(std::numeric_limits<int64_t>::max())    // never elide
     .elideLargeResourceString(std::numeric_limits<int64_t>::max())   // never elide
     .printLargeElementsAttrWithHex(100);                              // MLIR's default, fixed
```

Locations are printed although today they are all unknown (Current state 4): if a later front end
emits locations and translation turns them into debug information, the digest must cover them.

**Stable across runs.** The digest of a unit is the same in two runs on the same input when:

1. the front end writes the same MLIR (step 0 checks it; the draft's check, kept);
2. the up-front pipeline gives the same module (the E2E case `deterministic-keys` compares the keys
   of two cold runs, and of `--jit-threads=1` against `--jit-threads=8`);
3. the unit plan is the same (M33h: computed from the module alone, in a fixed order);
4. extraction keeps the source order (Current state 2; 08 reuses EcoSplit's building);
5. the generic printer is deterministic: SSA names are positional, attribute aliases and
   `distinct[N]` ids are numbered in print order, and nothing depends on addresses.

A failure of any of these only causes misses: the key is a function of what is lowered, so a
nondeterministic input can never produce a wrong hit.

**Stable across edits that do not touch the unit.** A unit's digest changes exactly when one of
these changes (Current state 2): a member's body or attributes; the signature or attributes of a
symbol a member or import copy names (for example a callee becoming GC-free); the body of an
import copy (only above -O0); a module attribute or flag (`eco-list-chunks` is whole-program); a
solo-callee stamp; the order of these operations in the source module. Through the front end's
numbering (Current state 3), an edit that adds or removes a specialization, lambda or non-empty
string literal also renames the later ones, and so touches every unit that defines or names them.
An edit that changes no name (an `Int` or `Float` literal in a body, an operator, a condition, a
string literal's text without making it empty) touches only the units holding the changed body. A
string literal of another length also changes the global's declared type in the units that use it.

**Edit reuse (open decision 11 of the index, answered).** Unchanged units are reused with no
mechanism of their own: their keys are unchanged. Specified by the E2E case `edit-reuse` (one
`Int` literal edited: at -O0 exactly one code-unit miss, the data unit and the stub object hit,
every other unit hits), and measured on the compiler in step 9.4 for three edit kinds.

### 3. Identity of `eco-run` (kept from the draft)

A cached object is valid only against the exact lowering, runtime, kernels and LLVM it was made
with, all linked into `eco-run` (statically in the release, partly through shared libraries in
glibc dev builds).

- `eco::run::buildId()`: the main program's build ID.
  - Linux (glibc and static musl): `eco-run` is linked with `LINKER:--build-id=sha1`; the ID is the
    `NT_GNU_BUILD_ID` descriptor of the first object `dl_iterate_phdr` reports.
  - macOS: `LC_UUID` of `_dyld_get_image_header(0)`. UNVERIFIED (no Mac; 13's macOS smoke test).
  - Windows: empty.
- `eco::run::sharedLibraryIds()`: one line per other loaded object except the vDSO, sorted,
  `<path>:<build ID>` or `<path>:none:<st_size>:<st_mtime ns>`. Empty for a static `eco-run`.
- An empty `buildId()` turns the cache off (`eco-run has no build ID`).
- Why the build ID: the linker computes it over the final bytes, so any change to code or data
  changes it. It covers the runtime's GC configuration, the codegen constants and the host's TLS
  offsets, which are all part of the binary. A random ID would only miss; only a constant one would
  be unsafe. Rejected: path + size + mtime (clamped and copied by packaging), hashing the 150-200 MB
  binary at each start, a version string (misses uncommitted changes), a stamp patched in after the
  link (breaks macOS signatures), a hash of link inputs (never complete).

### 4. The key

#### 4.1 Engine key and entry key

The **engine key text** is computed once per run by the driver. One line per field,
`name=value\n`, in this order; then the `env:` lines sorted by name; then the `file:` lines sorted
by name. Values are escaped (`\` as `\\`, newline as `\n`, any byte below 0x20 or from 0x7f as
`\xHH`); names contain no `=`. So the text is injective.

```
eco-run-cache-key=2
eco-run-build=<buildId() hex>
shared-libs=<BLAKE3 hex of sharedLibraryIds() joined by \n>
llvm=<LLVM_VERSION_STRING>
triple=<ecoTargetIdentity().triple>
cpu=<ecoTargetIdentity().cpu>
features=<ecoTargetIdentity().features>
<appendUnitLoweringKey lines>                      Design 4.2: level, flavour, ...
unit-max-ops=<the effective ECO_JIT_UNIT_MAX_OPS>   08's resolved value, default included
jit-linker=<rtdyld | jitlink>                       engineKeyFacts, Design 4.4
inline-tls=<0 | 1>
inline-tls-offsets=<bumpState>,<rootSp>             only when inline-tls=1
env:<NAME>=<value>                                  every keyed variable, Design 4.5
file:<NAME>=<BLAKE3 hex | absent | unreadable>       file-valued variables, Design 4.6
```

The **engine key** `E` is BLAKE3-256 of that text. The **entry key** of one entry is BLAKE3-256
of:

```
eco-run-cache-entry=1
engine=<E hex>
kind=<code | data | stub>
content=<content digest hex>
<appendUnitRequestKey lines>                       code and data units only, Design 4.3
```

The entry key names the file (Design 5) and is stored in its header. The engine key text is stored
once per program in the last-run record (Design 10.1), which the "settings changed" explanation
uses; entries do not repeat it (it is 2-4 KB, and a program has tens of thousands of entries).

#### 4.2 The lowering options, field by field

`eco::jit::appendUnitLoweringKey(const UnitLoweringOptions &, std::string &out) -> bool` appends one
line per field, in declaration order:

- `<field>=<value>`: an integer in decimal; a `bool` as `0` or `1`; an enum as its enumerator's
  name (a `switch` with no `default`, so a new enumerator is a compile error under `-Werror=switch`
  where the build has it, and a `"?"` line otherwise); a string escaped as in 4.1; a nested struct
  as `<field>.<inner>=...` lines by the same rule;
- a field that only observes the run (a statistics pointer, `verbose`) is not keyed; each such
  field is named in a comment with the reason;
- a field that asks for a side output (an RS4GC dump path, as in `EcoBackendJob`,
  `EcoBackend.h:245-249`): when it is set, the function returns `false` and the cache is off for
  the run (`side output requested`).

A new field must not slip past the key. `EcoUnitLoweringKey.cpp` asserts each struct's field count
with the aggregate-initialization probe the draft's spike confirmed on clang++ and g++
(`final/11/fc.cpp`, 2026-12-15):

```cpp
namespace {
struct AnyField { template <class T> operator T() const; };   // unevaluated use only
template <class T, class... A> consteval std::size_t fieldCount() {
    if constexpr (requires { T{A{}..., AnyField{}}; })
        return fieldCount<T, A..., AnyField>();
    else
        return sizeof...(A);
}
template <class O> consteval bool hasJitInlineTls() {          // sub-plan 10's field, if it landed
    return requires(const O &o) { o.jitInlineTls; };
}
} // namespace
// A new field: key it in appendUnitLoweringKey (or name it as not keyed, with the reason), then
// raise the count. kUnitLoweringOptionsFields is the count step 3 reads off 08's struct.
static_assert(fieldCount<eco::jit::UnitLoweringOptions>() ==
                  kUnitLoweringOptionsFields + (hasJitInlineTls<eco::jit::UnitLoweringOptions>() ? 1 : 0),
              "UnitLoweringOptions: classify the new field for the eco-run cache key");
static_assert(fieldCount<eco::jit::UnitRequest>() == kUnitRequestFields,
              "UnitRequest: classify the new field for the eco-run cache key");
static_assert(fieldCount<eco::EcoBackendJob>() == 14,   // EcoBackend.h:228-296 today
              "EcoBackendJob: classify the new field for the eco-run cache key");
```

`EcoBackendJob` is counted too because 08's unit lowering fixes its fields from the options (the
partition worker copies `base` and sets `tm`, `objectFilePath`, `splitEligible`, `splitCodegen`
and `partition`, `EcoSplit.cpp:944-955`). Its fields, classified: `kind`, `optLevel`,
`needsFramePointerAttr`, `splitCodegen`, `splitEligible`, `capClosedWorld`, `parallelOpt`,
`rs4gcAfterOpt` are keyed (as 08 sets them for units); `preRS4GCDumpPath`, `postRS4GCDumpPath`
are side outputs; `tm` is keyed through the `triple`/`cpu`/`features` lines; `objectFilePath` is
an output; `stats` observes; `partition` is keyed through `UnitRequest` (its inputs `exports`,
`exportsLate`) and its outputs are not keyed.

#### 4.3 The per-unit request

`eco::jit::appendUnitRequestKey(const UnitRequest &, std::string &out)` serializes, by the rules of
4.2, every argument of `lowerUnitModule` other than the module: the export lists (each as one line
`<field>=<names sorted, joined by \x1f>`), the LLVM module name given to translation (08 should
make it deterministic, for example `eco-unit-<root>`; if it holds a run-dependent number, units
only miss), and any other field. If `UnitRequest` has no fields, the one line `request=none`.

The stub object has no request: `stubContentDigest` hashes every field of every `StubInput`
record, in order, by the same rules, with its own field-count assertion on the record type.

#### 4.4 Engine facts and the TLS offsets

`eco::jit::engineKeyFacts(const LazyEngineOptions &) -> llvm::Expected<EngineKeyFacts>` returns
what the engine made from these options does to linking:

```cpp
struct EngineKeyFacts {
    std::string linker = "rtdyld";            // "rtdyld" | "jitlink"
    bool inlineTls = false;
    int64_t tlsBumpState = 0, tlsRootSp = 0;  // meaningful only when inlineTls
};
```

- Linker: if `EcoJITLink.h` exists (09 GO), `selectJITLinker(options.linker)`, the call the engine
  makes; otherwise `"rtdyld"`. An error (a bad `ECO_JIT_LINKER`) turns the cache off with its text;
  the engine then reports the same error itself, so the cache changes nothing.
- Inline TLS: if `EcoJitTls.h` exists (10 GO), `decideHostTls(engineOptions, nullptr)`; a value
  sets `inlineTls` and the two offsets. 10 resolves the offsets at link time through absolute
  symbols, so its objects do not contain them; the offsets are keyed anyway (Julia's lesson,
  Design 12): should a later change bake them into code, the key already covers them. They are
  link-time constants of `eco-run`, so in practice they change only with the build ID.
- `#if __has_include(...)` guards both, so the file compiles whichever of 09 and 10 landed. The
  lowering field `jitInlineTls` is also keyed through 4.2 when 10 added it.

#### 4.5 Environment classes (kept from the draft; one change)

Every variable whose name starts with `ECO_` falls in exactly one class; the table is
`EcoRunCacheEnv.def`.

| class | rule | members |
|---|---|---|
| run-only | ignored | prefix `ECO_RUN_` (M23); exact `ECO_RUN` (index 3.4); prefixes `ECO_GC_`, `ECO_HEAP_`, `ECO_NURSERY_`, `ECO_TENURE_` (heap configuration, HEAP_082); prefixes `ECO_E2E_`, `ECO_AOT_` (harnesses); exact `ECO_HOME`, `ECO_BOX_CENSUS_OUT`, `ECO_CTOR_CENSUS_OUT`, `ECO_ALLOC_CENSUS`, `ECO_PERSITE_ZERO` (runtime outputs), `ECO_RUNNER_FLAGS` (08: `EcoRunner`'s and `ecoc`'s, M30), **`ECO_JIT_EAGER`** (new: contract 3.8 rules it run-only; units are the same in both modes) |
| run-only, audited | ignored although lowering code names it | `ECO_LOWERING_STATS_CSV`, `ECO_LOWERING_TIMELINE` (M12: report output only) |
| bypass | **present** in the environment (any value, empty included): the cache is off for the run | the 30 lowering diagnostics: `ECO_DUMP_LOWERED_MLIR`, `ECO_CALL_CENSUS`, `ECO_PAP_HISTO`, `ECO_FCA_SCAN`, `ECO_VERIFY_AFTER_PAPSIMPLIFY`, `ECO_MLIR_SPLIT_OWNERS`, `ECO_GCLEAF_MARK_REPORT`, `ECO_CAP_GCLEAF_REPORT`, `ECO_SPAN_TEMPLATE_REPORT`, `ECO_ALLOC_HOIST_DUMP`, `ECO_CAPHOIST_FULL_DUMP`, `ECO_GCFREE_ALL_DUMP`, `ECO_GCFREE_LEAF_DUMP`, `ECO_CAPHOIST_PLAN_STATS`, `ECO_GCFREE_PLAN_STATS`, `ECO_ECO2LLVM_STATS`, `ECO_MLIR_SPLIT_STATS`, `ECO_REACH_STATS`, `ECO_GCFREE_CENSUS`, `ECO_GCFREE_CENSUS_OPS`, `ECO_GCPREPARE_CENSUS`, `ECO_CAP_INLINE_DEBUG`, `ECO_LIST_CURSOR_DEBUG`, `ECO_LIST_TEMPLATE_DEBUG`, `ECO_LIST_CURSOR_TRACE`, `ECO_CAPHOIST_VALIDATE`, `ECO_GCFREE_VALIDATE`, `ECO_REACH_VALIDATE`, `ECO_SYMREF_VALIDATE`, `ECO_OPT_PASS_TIMES` |
| file-valued | keyed, plus a `file:` line with BLAKE3 of the file | `ECO_CAP_INLINE_LIST` |
| keyed (default) | `env:NAME=value` | every other `ECO_*` name, known or not; this includes every `ECO_JIT_*` except `ECO_JIT_EAGER` (M23): `ECO_JIT_UNIT_MAX_OPS`, `ECO_JIT_LINKER`, `ECO_JIT_TLS` |
| keyed, listed | keyed; listed only so that rule 3 of 4.7 accepts it in a loader archive | `ECO_INLINE_ALLOC` (read by `allocator/GCStats.hpp:1534-1535`, which loader code may include) |

Notes kept from the draft: presence, not value, decides bypass (many diagnostics test only
`getenv != nullptr`); unknown names are keyed (only the run-only class can cause a wrong hit, so
it is small and checked mechanically); only `ECO_` names are hashed; no `ECO_TEST_*` in shipped
code (M23). The bypass rule is conservative under the lazy engine: diagnostics of the up-front
pipeline would run on a warm start anyway, but one rule for all diagnostics is simpler than
sorting them by stage, and a bypass costs only a cold run.

#### 4.6 File-valued inputs

For each file-valued variable present, the driver reads the named file (relative to the current
directory, which `eco-run` does not change; at most 64 MiB) and adds `file:NAME=<BLAKE3 hex>`, or
`absent`, or `unreadable`. The file is read again by the backend on a miss; an edit between the two
reads gives entries keyed on the old contents. That window is a user's own edit of a debugging
input during a run; accepted and documented (Risks).

#### 4.7 Keeping the classification true (kept from the draft)

`test/scripts/check-run-cache-env.py` scans the **built archives** listed in
`<build>/eco-run-cache-archives.txt` (written by `file(GENERATE)`, step 2) for NUL-terminated
`ECO_[A-Z0-9_]+` strings. Roles: `lowering` (`EcoPasses`, `EcoDialect`, `EcoNativeDriverStatic`)
and `loader` (08's engine library and `EcoRunDriver`). Rules:

1. In a lowering archive, no name is run-only unless audited (`ECO_RUN_*` never is, M23).
2. In a lowering archive, every name with a diagnostic suffix is of the bypass class.
3. In a loader archive, every name is `ECO_RUN_*`, `ECO_JIT_*`, or named in the `.def`.
4. In the sources under `runtime/src/codegen` and `runtime/src/jit` (except a listed set of host
   files), the number of matches of
   `\b(ifstream|MemoryBuffer::getFile|getFileOrSTDIN|fopen|openFileForRead)\b` per file equals a
   table in the script: `EcoBackend.cpp` 1 (`ECO_CAP_INLINE_LIST`), `EcoNativeDriver.cpp` 2
   (linker output), `Passes/EcoEarlyGcFreeCensus.cpp` 1 (an output). A new site fails the check.

Limits, stated: a name built at run time is invisible to rules 1-3 (none exists: every helper
takes a literal); an unseen name is keyed by default unless it falls under a run-only prefix, and
M23 forbids lowering from reading `ECO_RUN_*`.

#### 4.8 Target identity (kept from the draft)

`eco::ecoTargetIdentity(const EcoObjectCodegenOptions &)` builds a target machine with
`createEcoTargetMachine` on a scratch module and returns its triple, CPU and feature string, or
three empty strings (cache off: `no target machine`). Calling the function lowering calls means
the two cannot drift apart.

### 5. The entry file

#### 5.1 Format (layout version 1, little-endian, fixed header, no padding)

```
offset   0  char  magic[8]          "ECORUNO1"
         8  u32   layoutVersion     1
        12  u32   kind              1 code unit, 2 data unit, 3 stub object
        16  u8    key[32]           the entry key (Design 4.1)
        48  u64   objectSize        >= 1
        56  u8    objectDigest[32]  BLAKE3 of the object bytes
        88  u8    headerDigest[32]  BLAKE3 of bytes 0..87
       120  u8    object[objectSize]
the file ends exactly at 120 + objectSize
```

Every byte is covered: bytes 0-87 by `headerDigest`, `headerDigest` by the equality check, the
object by `objectDigest`. No key text is stored (Design 4.1). The object needs no alignment in
the file: it is read into its own heap buffer (Design 5.3).

#### 5.2 Path

`<D>/v1/<build-id hex>/<k0k1>/<key hex>.o`, where `k0k1` are the first two hex digits of the key
(256 shard directories). The build-ID level lets one eviction rule drop the whole tree of an old
binary (Design 9).

#### 5.3 Lookup and verification

Any failure is a *rejected* miss unless marked otherwise.

1. `open(path, O_RDONLY | O_NOFOLLOW | O_CLOEXEC)`: `ENOENT` is `Absent`; `ELOOP` (a symlink) is
   `Rejected`; any other error is `IoError` and leaves the file alone.
2. `fstat`: a regular file, owned by `geteuid()`, `(st_mode & 022) == 0`, size from 121 bytes up to
   the cap.
3. `pread` 120 bytes: magic, version, kind equal to the looked-up kind, `headerDigest`, `key` equal
   to the looked-up key, `120 + objectSize == st_size`. Every field is bounds-checked before use.
4. `pread` the object into a new `WritableMemoryBuffer` of `objectSize` bytes (heap, aligned to at
   least 16 bytes); compare its BLAKE3 with `objectDigest`.
5. On success: if `st_mtime` is older than 24 hours, queue a `Touch` job (Design 7) to refresh the
   LRU clock; record the key as used in this run (Design 9). Close; return the buffer, owned.
6. **Rejection.** Before unlinking, `lstat(path)` must show the `st_dev`/`st_ino` of the rejected
   descriptor's `fstat`; otherwise a newer entry was renamed in meanwhile and is left alone. For
   `ELOOP` the symlink itself is unlinked, never its target.

Cost on a warm page cache: about 5 us of system calls (Current state 12) plus BLAKE3 at about
0.17 ms per MiB.

### 6. Configuration, location, isolation

**Switches** (M9, kept): `--no-cache` or `ECO_RUN_CACHE` exactly `0`: off. Otherwise the directory
is `--cache-dir=<dir>`; without it the cache is off; there is no directory variable. A relative
directory is made absolute against the current directory. The cap is `ECO_RUN_CACHE_MAX_SIZE`
(`<n>`, `<n>K`, `<n>M`, `<n>G`, binary units, at least `1M`), default **1 GiB** per directory; an
invalid value keeps the default and is reported under `--verbose`. Off on Windows
(`not supported on Windows`).

**Off for the whole run** also when: `buildId()` is empty; a bypass variable is present;
`engineKeyFacts` fails; `appendUnitLoweringKey` refuses (`side output requested`);
`ecoTargetIdentity` is empty; the directory is not private; the directory is on a network file
system (below). The reason is printed under `--verbose` and logged to the report file.

**Location** (kept): `eco run` passes `<stuff dir>/jit-cache` (05); dev and optimized mode and
every `--builddir` get their own directory, and deleting `eco-stuff` clears it. `jit-cache` becomes
a reserved `--builddir` name, like `dev` (step 8), so that `--builddir=jit-cache` cannot make the
stuff dir and the cache dir one directory.

**Layout** under `<D>`:

```
<D>/                                   0700, owned by the user
  v1/
    <build-id hex>/                    entries made by one eco-run binary
      stamp                            mtime = the last run of that binary (Design 9)
      <k0k1>/<key hex>.o               entries (Design 5)
    tmp/<pid>-<16 hex random>.tmp      entries and records being written
    last/<program id hex>.run          the last-run record of one program (Design 10.1)
```

**Permissions** (kept): directories are created 0700 and files 0600, then `chmod`/`fchmod`ed to
those modes so the umask cannot widen them. Before any lookup, `<D>` (symlinks followed) must be
owned by `geteuid()` and not writable by group or others (`privateOk`), else the cache is off
(`cache dir <D> is not private (owner or mode)`). Each entry is checked again (5.3 step 2).

**Network file systems.** On Linux, `statfs(<D>)` runs first; if `f_type` is one of NFS
(`0x6969`), SMB (`0x517b`), CIFS (`0xff534d42`), SMB2 (`0xfe534d42`), AFS (`0x5346414f`), Coda
(`0x73757245`), 9P (`0x01021997`), FUSE (`0x65735546`), Ceph (`0x00c36400`), Lustre
(`0x0bd00bd0`) or GPFS (`0x47504653`), the cache is off (`cache dir <D> is on a network file
system`). On macOS the test is `!(statfs.f_flags & MNT_LOCAL)` (UNVERIFIED). Reason: an entry is a
file, and each lookup sits on the mutator's critical path (the mutator is parked while a compile
thread looks up). On these file systems an `open` costs a server round trip (milliseconds), about
what an -O0 unit lowering costs, so a hit would barely win and a miss would lose. Correctness
would hold there (no locks; every entry verified), so the decision is about speed only; an
override variable is open question 4. Julia disables its cache on the same file systems, for
locking reasons (Design 12).

**Concurrency and crashes.**

| situation | result |
|---|---|
| two processes miss on one key | both lower, both `rename`; a reader sees one complete entry or none |
| an entry replaced or unlinked while a reader holds it open | the reader reads the open inode; a name that vanished before `open` is `Absent` |
| killed while writing (any signal, `_exit`, power loss) | a temp file, removed by a later run after one hour; never a partial entry at an entry's name |
| power loss after `rename` before the data reached the disk | verification rejects the entry; no `fsync` needed |
| disk full, read-only directory, `EFBIG` | `store-failed`; the run goes on |
| `RLIMIT_FSIZE` below an entry's size (06's `-- RLIMIT-FSIZE:` test) | the writer thread blocks `SIGXFSZ` for itself only, so its write fails with `EFBIG` (`store-failed`) while the guest's own writes keep the default action (Current state 13). No process-wide signal action is ever changed. |
| other processes on the same directory, in other pid namespaces or containers | no locks and no pid-based liveness anywhere; temp names carry 64 random bits and are created with `O_EXCL`; stale temp files are removed by age |

### 7. The writer thread

One detached thread does every write: entries, `Touch`, the last-run record, eviction. Compile
threads only enqueue.

**State.** A `WriterState` allocated with `new` and never deleted (so no destructor can run under
the thread at exit): a `std::mutex`, a `std::condition_variable`, a `std::deque<Job>`, the bytes
queued, `std::atomic<bool> exiting`, and atomic counters (stored, store-failed, store-skipped,
dropped, touched, evicted, bytes written, microseconds spent). Jobs:

| job | made by | does |
|---|---|---|
| `Store{kind, key, root, object}` | `Cache::linked` after a miss | Design 7.1 |
| `Touch{path}` | `Cache::lookup` on a hit older than 24 h | `utimensat(AT_FDCWD, path, nullptr, AT_SYMLINK_NOFOLLOW)` |
| `Linked{kind, key, root}` | `Cache::linked`, hit or miss | appends a line to the last-run record in memory (Design 10.1) |

**Start.** On the first enqueue (`std::call_once`), from a compile thread: block every signal in
the creating thread (`pthread_sigmask(SIG_BLOCK, &all, &old)`), create the `std::thread`,
`detach()` it, restore the mask. The new thread starts with every signal blocked, so it never runs
a guest's or the runtime's signal handler, and `SIGXFSZ` stays pending on it instead of killing the
process (Current state 13). On Linux it lowers its own priority with
`setpriority(PRIO_PROCESS, gettid(), 10)`. The same call registers `std::atexit(onExit)`.

**Loop.** Wait on the condition variable with a 1 s timeout. Check `exiting` before each job and
return at once when set (the thread ends; the queue is leaked). When the queue is empty: write the
last-run record if it changed and at least 1 s passed since the last write; then, once per run and
only if this run stored at least one entry, eviction (Design 9), in bounded steps that each check
`exiting`.

**Bounds.** A `Store` that would raise the bytes queued above 256 MiB is not queued
(`store-skipped: queue full`). An object larger than a quarter of the cap is not stored
(`store-skipped: larger than cap/4`).

**At exit.** `onExit` sets `exiting` (release) and calls `notify_all` without taking the mutex. It
never waits, never joins, never takes a lock. If `ECO_RUN_CACHE_REPORT` is set it appends one line
with the number of jobs still queued (read without the lock, a hint) with a single `write`. The
process then ends, killing the writer wherever it is: before the `rename` of an entry, a temp file
remains; after it, the entry is complete. Nothing waits on a lock or condition variable at exit, so
a fatal-signal exit path (which runs no `atexit` handler) and a normal one both end promptly
(Julia's lessons 1-3, Design 12).

**What the writer may touch.** Only its own heap state, the object buffers it owns, POSIX calls,
`llvm::BLAKE3` (no static state), and `snprintf` into local buffers. No `llvm::errs()`, no
`LoweringStats`, no LLVM file-system helpers (some keep static state), no `std::string` with static
storage. A comment at the top of the writer code states this rule.

#### 7.1 Storing one entry

1. If `exiting`, drop the job (`dropped` counter).
2. BLAKE3 of the object; build the 120-byte header.
3. `open(<D>/v1/tmp/<pid>-<16 hex from getrandom>.tmp, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC |
   O_NOFOLLOW, 0600)`; `fchmod(fd, 0600)`; write the header and the object (loop over short writes
   and `EINTR`); `close`.
4. `mkdir(<D>/v1/<build-id>/<k0k1>, 0700)` (`EEXIST` is fine), then `rename` the temp file to the
   entry's path. Record the key as used in this run.
5. Any failure: `unlink` the temp file, count `store-failed`, log `store-failed <errno text>`.

### 8. A cached object that fails to load (M33g)

**Pre-link check.** Before a looked-up object reaches `linkAndPublish`, the engine side
(`Cache` is MLIR-free and does not know symbols) checks it with
`llvm::object::ObjectFile::createObjectFile(buffer->getMemBufferRef())`: the object parses, and
for a code unit it defines (non-undefined, global) the body symbol of every member of the unit
(`__eco_body.<member>`, contract 3.4); for the data unit, every global 08 lists for it; for the
stub object, `__eco_slot.<n>` and `n` for every program-index entry. This costs one parse (which
the linker does anyway) and catches an entry that is a valid object of the wrong unit, which only a
key bug could produce.

**On failure** of the check or of `linkAndPublish` with a cached object:

1. `cache.loadFailed(key, reason)`: purge the entry (inode-checked, 5.3 step 6), count it, log
   `load-failed <reason>` to the report file, and under `--verbose` print `eco-run: cache: entry
   <key 12 hex> of <root> failed to load (<reason>); removed`.
2. Lower the unit afresh (`lowerUnitModule`) and link the fresh object. The guest sees nothing.
3. If the fresh object also fails to link, that is 08's lowering-or-link failure: one `eco-run: `
   line and status 125 (M33g).

Step 2 needs the engine to accept a second link of the same unit after a failed one: a failed link
must leave no symbol defined and no slot changed (slab memory may be lost). That is a property of
08's `linkAndPublish`; step 6 checks it with a test (`relink-after-failed-load`) and, if 08's code
does not have it, adds it (Contract changes, request 1). A guarantee to keep in mind: a verified
entry holds the bytes this same binary produced for this key, and lowering is deterministic, so a
fresh object usually equals the cached one; step 2 then fails the same way and the run ends with
125, which is correct (the program cannot be linked) and costs one extra lowering.

**A verified entry never produces a wrong program.** If the key covers every input of the
lowering (Design 4: content, request, options, engine facts, target, environment, files, build
IDs), the cached object is an object that a lowering of this exact input produced. Even if code
generation were nondeterministic, that object is a correct lowering of the same input. So a wrong
program needs a missing key input; the field-count assertions, the environment check (4.7) and
the `KeyComponent` tests guard against that.

### 9. Eviction

Run by the writer, once per run, when the queue is empty, only after this run stored at least one
entry, never after `exiting` is set. Each step is bounded.

1. **Temp and records.** `tmp/*.tmp` older than one hour; `last/*.run` older than 30 days.
2. **Stamp.** The writer touches (creates if missing) `v1/<build-id>/stamp` at its first job of
   the run, so a binary in use keeps its tree.
3. **Old binaries.** Every `v1/<other build ID>/` whose `stamp` (or, without one, the directory
   itself) is older than 10 minutes is removed, at most 5,000 `unlink`s per run (about 53 ms by
   Current state 12); a larger tree is finished by later runs. Another process of that binary that
   still runs only misses or fails to store (its `rename` into a removed shard gives `ENOENT`).
4. **Cap.** Scan this build ID's 256 shards (`readdir` + `fstatat`; about 57 ms per 40,000 entries),
   summing `st_blocks * 512` (the disk space used). If the sum exceeds the cap, remove entries
   oldest `st_mtime` first (ties by name), never one used in this run, down to 90 % of the cap. At
   most 200,000 entries are scanned and the step stops after 2 s (`truncated` in the report).
5. Only names of the store's own patterns are removed: `^[0-9a-f]{64}\.o$` in `^[0-9a-f]{2}$`
   directories under `^[0-9a-f]{16,64}$` build-ID directories, `^[0-9]+-[0-9a-f]{16}\.tmp$`,
   `^[0-9a-f]{64}\.run$`, and `stamp`. Then empty shard and build-ID directories are removed.
6. The LRU clock is `st_mtime`: set at the store and refreshed on a hit at most once a day
   (5.3 step 5). `atime` is never used.

Entries used in this run are known to the writer through a set of keys, filled by `Cache::lookup`
on a hit and by the store, guarded by its own mutex and leaked like the rest of the state.

### 10. Prefetch, the last-run record and preload

#### 10.1 The last-run record

`v1/last/<program id>.run`, where the program id is BLAKE3 of the current directory, a newline and
`--program-name` (03; under `eco run` the `.elm` path as typed, M6; the input path is not used
because under `eco run` it holds a pid, M5):

```
eco-run-cache-last=1
engine=<E hex>
key-text-lines=<n>
<the n lines of the engine key text>
<code|data|stub> <entry key hex> <root symbol, escaped as in 4.1>     one line per entry linked,
...                                                                   in first-link order
```

The writer keeps the record's lines in memory (`Linked` jobs) and rewrites the file (temp file +
`rename`) when it changed and at least 1 s passed since the last write. It is never written at
exit, so a very short run may leave none; the next run then simply has nothing to prefetch.

#### 10.2 Prefetch (always on)

Cold page caches make lookups slow: 328-457 us per entry read serially, against 5 us warm
(Current state 12). After a reboot, or when other work pushed the entries out of memory, a run
whose units are all cached would pay that on the mutator's critical path, one unit at a time.
Issuing the reads ahead removes it: `posix_fadvise(WILLNEED)` over 20,000 entries took 124 ms on
one thread, and the reads afterwards ran at warm speed.

So `Cache::open` (on the driver thread, before the engine starts) starts a detached prefetch
thread (signals blocked as in 7, priority lowered) when the last-run record exists. The thread
reads the record (at most 64 MiB). If its `engine` line equals this run's engine key, then for each
entry line in order it does `open(O_RDONLY | O_NOFOLLOW | O_CLOEXEC)`, `posix_fadvise(fd, 0, 0,
POSIX_FADV_WILLNEED)`, `close`; it stops at `exiting`, after 2 s, or at the end. Entries of units
that changed since the last run have new keys and are simply not prefetched; an absent file costs
4 us. On macOS the call is `fcntl(fd, F_RDADVISE, ...)` (UNVERIFIED). If the engine key differs,
the thread instead compares the recorded key text with the current one line by line and stores
the names of the changed fields (`opt-level`, `env:ECO_X`, ...) for the exit summary (Design 11);
environment values are shown, digests are not.

Prefetch reads only; it links nothing and never delays `main`.

#### 10.3 Preload (optional; built only on step 9's estimate)

*Preload* links the previous run's cached units before `main`, without waiting for their first
calls. It never lowers: a unit whose current key misses is left to the lazy path. It can pay
because a lazy warm run handles one unit at a time while the mutator waits (lookup, check, link,
publish), whereas preload spreads the digest and lookup work over all compile threads at once. It
costs time to `main`, and it links units the run might not call (the record lists the previous
run's units; for the same program and inputs they are the same set).

Mechanism, if built (step 10): after 3.1.4 and before `runProgram`, the driver reads the code-unit
lines of the last-run record (when its `engine` equals this run's), maps each root symbol to the
unit that holds it in this run's plan (skipping roots that no longer exist and units already
linked), and asks the engine to produce each of them in *preload mode* on the compile threads: the
sequence of Design 1 up to the lookup; on a hit, check, link and publish; on a miss, stop. The
mutator has not started, so publishing is ordered as M33f requires. Switch: `ECO_RUN_CACHE_PRELOAD=1`
or `0` (run-only); default per step 10's rule.

**Estimate first (step 9.5).** From one warm compiler run (all hits) at -O0 with
`--report-lowering`, read the lazy pause total `P` and count `n` (08's report), the summed
`  cache digest` + `  cache lookup` + `  cache check` time `D` (compile threads), the summed link
and publish time `L`, and the compile thread count `T`. Estimated gain on time to exit:
`G = P - (D / T + L)`; estimated added time to `main`: `A = D / T + L`. **Build preload only if
`G >= 5 %` of that run's time to exit and `A <= 1.0 s`.** Otherwise record the numbers and stop
(no code). If built, step 10's measured rule decides the default.

### 11. Observability

- **`--verbose`**: lines prefixed `eco-run: cache: `.

  ```
  eco-run: cache: build id e35cfd751ee4ce0652f02d0168583ed8d1b03285
  eco-run: cache: off: --no-cache
  eco-run: cache: off: ECO_MLIR_SPLIT_OWNERS is set
  eco-run: cache: off: cache dir /p/eco-stuff/0.2.0/dev/jit-cache is on a network file system
  eco-run: cache: dir /p/eco-stuff/0.2.0/dev/jit-cache, engine key 3fa2c9e1d0b4
  eco-run: cache: entry 7c01d2e3a4b5 of Foo_bar_$_12 failed to load (no symbol __eco_body.Foo_bar_$_12); removed
  eco-run: cache: 812 hits, 3 misses, 3 stored, 0 store failures, 0 not stored at exit, 0 load failures
  eco-run: cache: settings changed since the last run of this program: opt-level, env:ECO_X
  ```

  The build-ID line is printed even when the cache is off. The last two lines are printed at exit
  by 03's exit-time report path (they read atomic counters; nothing waits for the writer). No line
  per unit (a compiler run has tens of thousands).
- **`ECO_RUN_CACHE_REPORT=<file>`**: one tab-separated line per decision,
  `<event>\t<kind>\t<key 64 hex or ->\t<root or ->\t<reason>\t<ms>`, each written with one
  `write` on a descriptor opened `O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC`, mode 0600; errors
  ignored. Events: `off`, `hit`, `miss` (reasons `absent`, `rejected:<why>`, `io-error`),
  `load-failed`, `store`, `store-failed`, `store-skipped`, `evict`, `prefetch` (reason: the count),
  `exit` (reason: `pending <n>`). Lookup events are written by the compile threads, store and
  evict events by the writer, so lines of dropped stores are simply absent.
- **`--report-lowering`** (M12). Cache work on the compile threads is link-and-load work and is
  recorded under the top-level phase `JIT link + load` with the sub-phases `  cache digest`,
  `  cache lookup` and `  cache check`. The writer's totals are added by `Cache::recordInto(stats)`,
  which 03's exit-time report calls just before `LoweringStats::print`, as one recording each:
  `  cache store (background)` and `  cache evict (background)`. The writer itself never touches
  `LoweringStats` (Current state 8). Counts (hits, misses, stores) are in the `--verbose` summary
  and the report file.

### 12. Julia's lessons

| Julia's problem (commit) | applies here? | how this plan avoids it |
|---|---|---|
| exit hung joining a writer blocked on LMDB's cross-process write lock (`3fe7487bbe`); a livelocked eviction at shutdown hung exit (`6bf4d15f13`); a condition-variable wait at exit after a fatal signal aborted on FreeBSD (`f3828f1f95`) | yes, any background writer can | the writer is detached and never joined; `onExit` only sets a flag and notifies, takes no lock and waits for nothing; there is no cross-process lock; eviction is bounded, runs only when idle and never after `exiting`; pending writes are dropped (Julia now also drops them, `objcache.h:44-45`) |
| start-up stalled behind other processes' write locks: every process opened the cache with a write transaction (`5ce4cd0a32`) | the risk applies to any shared store | there is no lock: `Cache::open` does `statfs`, `stat` and `mkdir` (`EEXIST` is fine); a lookup is `open` + `pread`; nothing waits on another process |
| LMDB's process-shared mutexes do not exclude across pid namespaces, and on network file systems locking fails; the cache refuses both (`06727fa9bc`); QEMU without robust mutexes (`c976f0eb1a`); SysV semaphores leaked or denied (`f3a56bf808`, `2c211c024c`) | the locking part does not: nothing here locks or uses pids for liveness | correctness rests on `rename` atomicity and per-entry digests, which hold in any namespace and on NFS; temp names carry random bits; stale temp files go by age. The cache is still off on network file systems, for speed (Design 6) |
| the key missed `jl_tls_offset`, so code with another process's TLS offset was loaded (`7b72c53f39`) | partly: 10's inline-TLS objects reach two thread-locals | 10 resolves the offsets at link time (no offset in the object); the key holds the flavour and both offsets anyway (Design 4.4), and the build ID covers the binary that defines them |
| the key missed the GC configuration (`918172583d`) | the runtime's compiled-in GC layout: yes; run-time heap settings: no | the build ID covers everything compiled in; heap variables are run-only only because no lowering code reads them, which rule 1 of the archive check (4.7) enforces |
| databases of different targets shared a depot (`e247c1fc47`) | entries of another target must never load | the triple, CPU and features are key lines; the build-ID directory separates binaries; the file format has no target-dependent layout |
| a stale generated hash of the codegen sources froze the key (`9e3e28594b`) | yes for any hand-maintained producer stamp | the producer identity is the linker's build ID of the running binary, computed over its final bytes; nothing generated or hand-listed |
| a damaged database disabled the cache and printed errors on every batch (`082b16df54`) | no shared database exists | a damaged entry is one rejected file, deleted after the inode check; the rest of the cache is unaffected |

### 13. Why one file per entry, not packs

The compiler has 80,545 functions (Current state 3), so a few tens of thousands of units; the
smallest-unit stress leg of 06 (`ECO_JIT_UNIT_MAX_OPS` minimal) makes about one per function.

| | one file per entry (chosen) | packs of many entries |
|---|---|---|
| reuse after an edit | per unit, nothing to rewrite | a pack holding a changed unit is rewritten, or an index maps keys to slices of old packs |
| finding an entry | the file name is the key | an index read at start, or a shared index file that needs locking |
| writing | independent `rename`s, 22 us each, no lock | appends to a shared file need a lock, or one pack per run plus compaction |
| warm hit | 5 us | 1 us |
| cold hit | 330-460 us serial; prefetch brings it to warm speed (Design 10.2) | one sequential read (49 ms for 20,000 entries) |
| eviction | per entry, LRU by mtime | per pack, or compaction |

Packs win only on a cold page cache, which prefetch handles. The cost of files is the directory
size: 40,000 entries in 256 shards is about 156 files per directory; a 1 GiB cap holds roughly
125,000 entries of 8 KiB on disk (two ext4 blocks) and 500 per shard. A scan of all shards takes
57 ms per 40,000 entries and runs once per run in the background.

### 14. Interplay

- **08's modes.** Lazy and `--eager` produce the same units with the same keys; only the time of
  the lookup differs. A lazy run fills the entries of the units it called; an `--eager` run after it
  hits those and lowers the rest (E2E `eager-and-lazy`).
- **09 and 10.** Read through `__has_include` (Design 4.4). Linker-neutral: the cache hands bytes to
  `linkAndPublish`; any object transform 10 adds (its `GOTTPOFF` rewrite) runs inside the engine's
  link path on hit and miss alike, because entries hold the bytes `lowerUnitModule` returned.
- **12** (measurement and design only, contract 4) may read the report file and the last-run record
  for its speculation study; nothing here is built for it.
- **13** documents the cache from Design 6 and 11; its tooling events come from `linkAndPublish`, so
  cached units get them like fresh ones.
- **14.** The frame walk registers JIT code by address from `linkAndPublish` (14's step), so cached
  units are covered.
- **Dev and optimized mode** have different MLIR, levels and directories.
- **`--delete-input`**: the input is deleted after its one read; the cache never needs it again.

## Implementation steps

Before starting, read `design_docs/invariants.csv` rows CGEN_081, CGEN_103, CGEN_106, HEAP_020,
HEAP_035, HEAP_082, HEAP_102, SYS_007, SYS_008, SYS_009 (and CGEN_104, CGEN_105 if 10 or 09
landed). Prerequisites (M33b): 01, 02, 04, 07, 08, 03, 14, 05, 06 are done; 09 and 10 are done or
stopped. Record which:

```sh
mkdir -p /tmp/eco-run-11
{ ls runtime/src/jit/EcoJITLink.h runtime/src/jit/EcoJitTls.h 2>&1
  grep -rn 'jitInlineTls' runtime/src/jit runtime/src/codegen | head; } 2>&1 | tee /tmp/eco-run-11/worlds.txt
```

Every check runs its command once, `2>&1 | tee` into a file under `/tmp/eco-run-11/`, and the
result is read from that file. Never run two test binaries of the `build` tree at once. "Build T"
means `cmake --build build --target T 2>&1 | tee /tmp/eco-run-11/<step>-build.txt`. A new source
file needs `cmake --preset build` first (sources are listed at configure time).

### Step 0: MLIR determinism of the front end (precondition, go/no-go; kept)

1. In 03's test project (`build/test/eco-run/proj`, present after `run-eco-run-tests` ran once),
   run 03's Stage 1 command for `HelloRun.elm` twice, to `/tmp/eco-run-11/det/a.mlir` and
   `b.mlir` (the second with warm front-end caches, as a repeated `eco run`); `cmp`.
2. The same with `--text-mlir` (`compiler/src/Terminal/Main.elm`), outputs `at.mlir`, `bt.mlir`.
3. With a bootstrapped `eco` (`build/compiler/build-kernel/bin/eco`), in a copy of
   `examples/benchmarks` under `/tmp/eco-run-11/det/bench`: `eco make src/Bench.elm --optimize
   --output=.../c.mlir` twice (`c`, `d`), and without `--optimize` (`e`, `f`). Without a
   bootstrap: `not evaluated`.
4. One line per pair in `/tmp/eco-run-11/det/result.txt`: `identical` or `differ at byte <n>`.
5. **GO** if every evaluated pair is identical. Otherwise stop, record the pair in "Notes", report
   to the user: a front-end nondeterminism is a separate fix, exposed by a failing test first
   (project rule); the cache would only miss until then.

### Step 1: build IDs (kept)

Files: new `runtime/src/jit/EcoRunBuildId.{h,cpp}`; 03's `runtime/src/jit/EcoRun.cmake` and
`EcoRunDriver.cpp`.

```cpp
// EcoRunBuildId.h. No LLVM types.
namespace eco::run {
// The running executable's linker build ID as lowercase hex (NT_GNU_BUILD_ID on ELF, LC_UUID on
// Mach-O), or "" (Windows, or linked without one). Computed once, thread-safe.
const std::string &buildId();
// One line per other loaded object except the vDSO, sorted: "<path>:<build ID hex>", or
// "<path>:none:<size>:<mtime ns>" for an object without one. Computed once, thread-safe.
const std::vector<std::string> &sharedLibraryIds();
}
```

ELF (`#if defined(__linux__)`, `<link.h>`, `<elf.h>`, `<sys/auxv.h>`, `<sys/stat.h>`):

```cpp
// The hex of the NT_GNU_BUILD_ID note among `info`'s PT_NOTE segments, or "".
static std::string noteBuildId(const dl_phdr_info *info) {
    for (int i = 0; i < info->dlpi_phnum; ++i) {
        const ElfW(Phdr) &ph = info->dlpi_phdr[i];
        if (ph.p_type != PT_NOTE) continue;
        const char *p = reinterpret_cast<const char *>(info->dlpi_addr + ph.p_vaddr);
        const char *end = p + ph.p_memsz;
        while (p + sizeof(ElfW(Nhdr)) <= end) {
            auto *n = reinterpret_cast<const ElfW(Nhdr) *>(p);
            const char *name = p + sizeof(ElfW(Nhdr));
            const char *desc = name + ((n->n_namesz + 3) & ~3u);
            if (desc + n->n_descsz > end) break;
            if (n->n_type == NT_GNU_BUILD_ID && n->n_namesz == 4 && std::memcmp(name, "GNU", 4) == 0) {
                static const char hx[] = "0123456789abcdef";
                std::string s;
                for (unsigned k = 0; k < n->n_descsz; ++k) {
                    unsigned char c = desc[k];
                    s += hx[c >> 4];
                    s += hx[c & 15];
                }
                return s;
            }
            p = desc + ((n->n_descsz + 3) & ~3u);
        }
    }
    return "";
}
```

- `buildId()`: a function-local `static const std::string` set by `dl_iterate_phdr` with a callback
  that takes `noteBuildId` of the first object and returns 1.
- `sharedLibraryIds()`: a second pass skips the first object and the vDSO (`dlpi_phdr` within
  `[getauxval(AT_SYSINFO_EHDR), +4096)`), pushes `<dlpi_name>:<id>` or
  `<name>:none:<st_size>:<st_mtim ns>` (`<name>:none` if `stat` fails), then sorts.
- Mach-O (`#elif defined(__APPLE__)`): `LC_UUID` of `_dyld_get_image_header(0)` and of each image
  `1 .. _dyld_image_count()`. UNVERIFIED. Windows: both empty.

`EcoRun.cmake`: add `EcoRunBuildId.cpp` to `EcoRunDriver`'s sources, and after
`add_executable(eco-run ...)`:

```cmake
# eco-run's own identity for the object cache (plans/eco-run-jit-11-warm-start-cache.md,
# Design 3). LLD and BFD accept it; the last --build-id on the line wins over the driver's default.
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    target_link_options(eco-run PRIVATE "LINKER:--build-id=sha1")
endif()
```

`EcoRunDriver.cpp`: under `--verbose`, print `eco-run: cache: build id <hex or none>`.

Check: `cmake --preset build`; build `eco-run`; then

```sh
{ build/runtime/src/codegen/eco-run --verbose --no-cache test/eco-run/mlir/exit_code.mlir
  echo "rc=$?"; readelf -n build/runtime/src/codegen/eco-run; } 2>&1 | tee /tmp/eco-run-11/s1.txt
```

Expected: `rc=37`; the 40-digit hex equals readelf's `Build ID`. In the static musl release image
the same equality is UNVERIFIED until the user's Docker build; if it differs there, read the
program headers at the linker-defined `__ehdr_start` instead of `dl_iterate_phdr` and repeat.

### Step 2: the environment table and its check (kept, adapted)

Files: new `runtime/src/jit/EcoRunCacheEnv.def`, `test/scripts/check-run-cache-env.py`,
`test/scripts/check-run-cache-env-test.sh`; 03's `EcoRun.cmake`; top-level `CMakeLists.txt`.

1. `EcoRunCacheEnv.def`: X-macros, one per line, a comment above each group naming its class
   (Design 4.5). The members are exactly that table: `ECO_RUN_CACHE_ENV_RUN_ONLY_PREFIX("ECO_RUN_")`
   and the same for `ECO_GC_`, `ECO_HEAP_`, `ECO_NURSERY_`, `ECO_TENURE_`, `ECO_E2E_`, `ECO_AOT_`;
   `ECO_RUN_CACHE_ENV_RUN_ONLY("ECO_RUN")` and the same for `ECO_HOME`, `ECO_BOX_CENSUS_OUT`,
   `ECO_CTOR_CENSUS_OUT`, `ECO_ALLOC_CENSUS`, `ECO_PERSITE_ZERO`, `ECO_RUNNER_FLAGS`,
   `ECO_JIT_EAGER`; `ECO_RUN_CACHE_ENV_RUN_ONLY_AUDITED(name, reason)` for the two report names;
   `ECO_RUN_CACHE_ENV_BYPASS(name)` for the 30 names; `ECO_RUN_CACHE_ENV_FILE("ECO_CAP_INLINE_LIST")`;
   `ECO_RUN_CACHE_ENV_KEYED("ECO_INLINE_ALLOC", "allocator headers; EcoPasses")`. No include guard;
   each user defines the six macros, includes the file, and undefines them.
2. `EcoRun.cmake`, at its end:

   ```cmake
   # The archives check-run-cache-env.py scans (plans/eco-run-jit-11-warm-start-cache.md,
   # Design 4.7): lowering code, and the engine and driver code around it.
   if(TARGET <08's engine library> AND TARGET EcoRunDriver)
       file(GENERATE OUTPUT ${CMAKE_BINARY_DIR}/eco-run-cache-archives.txt CONTENT
   "lowering $<TARGET_FILE:EcoPasses>
   lowering $<TARGET_FILE:EcoDialect>
   lowering $<TARGET_FILE:EcoNativeDriverStatic>
   loader $<TARGET_FILE:<08's engine library>>
   loader $<TARGET_FILE:EcoRunDriver>
   ")
   endif()
   ```

   `<08's engine library>` is the CMake target 08 compiles its engine into (pre-round 08 called its
   loader library `EcoProgramLoader`); find it with `grep -n 'add_library' runtime/src/codegen/
   CMakeLists.txt runtime/src/jit/*.cmake`.
3. `check-run-cache-env.py <repo-root> <archives-list> [--def <path>] [--sources <root>]`, Python 3,
   standard library only, implementing rules 1-4 of Design 4.7:

   ```python
   DEF = re.compile(r'ECO_RUN_CACHE_ENV_(RUN_ONLY_PREFIX|RUN_ONLY_AUDITED|RUN_ONLY|BYPASS|FILE|KEYED)'
                    r'\("([A-Z0-9_]+)"')
   NAME = re.compile(rb'(?<![A-Za-z0-9_])(ECO_[A-Z0-9_]+)\x00')
   DIAG = ("_DUMP", "_STATS", "_CENSUS", "_CENSUS_OPS", "_REPORT", "_DEBUG", "_TRACE",
           "_VALIDATE", "_TIMES")
   READS = re.compile(r'\b(ifstream|MemoryBuffer::getFile|getFileOrSTDIN|fopen|openFileForRead)\b')
   READ_SITES = {"runtime/src/codegen/EcoBackend.cpp": 1,                 # ECO_CAP_INLINE_LIST
                 "runtime/src/codegen/EcoNativeDriver.cpp": 2,            # linker output
                 "runtime/src/codegen/Passes/EcoEarlyGcFreeCensus.cpp": 1}  # an output
   # Base names of files compiled into no scanned archive, or whose reads are not lowering
   # inputs. Each entry names its target.
   HOST_ONLY = {"ecoc.cpp", "eco-boot.cpp", "EcoRunner.cpp", "eco_entry.cpp",   # hosts
                "eco_run_main.cpp", "EcoRunDriver.cpp",                       # 03 (input MLIR)
                "EcoRunCache.cpp", "EcoRunBuildId.cpp",                       # 11 (the cache)
                "EcoRunLaunch.cpp",                                           # 05, in eco
                "LibcallProbe.cpp"}                                           # 04's probe
   ```

   Run-only means an exact `RUN_ONLY` name or a `RUN_ONLY_PREFIX` match. Rule texts and the error
   line format `check-run-cache-env: <archive or file>: <NAME or count>: <rule>` as in the draft;
   exit 1 on any error; a missing archive or list file is an error ("build eco-run first").
   **Verify first**: the tree has files from 03-10 this text could not scan. For each rule-4 error
   on a file compiled into no scanned archive, add its base name to `HOST_ONLY` with its target;
   for one compiled into a scanned archive, read the site and classify it (a file-valued input:
   `ECO_RUN_CACHE_ENV_FILE` + `READ_SITES`; an output: `READ_SITES` with a comment), and record it
   in "Notes". For rule 3, key the name (`ECO_RUN_CACHE_ENV_KEYED`) if it changes objects or
   linking, else `ECO_RUN_CACHE_ENV_RUN_ONLY` with a comment. For rule 2, add it to the bypass list.
   For rule 1 on an `ECO_RUN_*` name, stop and report to the user (M23).
4. `check-run-cache-env-test.sh <repo-root>` (POSIX sh, `set -eu`, work dir
   `/tmp/eco-run-11-envcheck.$$`, removed at the end): fake archives
   (`printf 'xx\000ECO_<NAME>\000yy' > a.a`) and one-line list files; cases and expected statuses:

   | case | input | status |
   |---|---|---|
   | clean | lowering archive with `ECO_INLINE_ALLOC` | 0 |
   | run-only in lowering | lowering, `ECO_RUN_FOO` | 1 |
   | heap prefix in lowering | lowering, `ECO_GC_FOO` | 1 |
   | exact run-only in lowering | lowering, `ECO_RUNNER_FLAGS` | 1 |
   | eager in lowering | lowering, `ECO_JIT_EAGER` | 1 |
   | audited allowed | lowering, `ECO_LOWERING_TIMELINE` | 0 |
   | unbypassed diagnostic | lowering, `ECO_NEW_THING_DUMP` | 1 |
   | loader unclassified | loader, `ECO_SOMETHING` | 1 |
   | loader listed keyed | loader, `ECO_INLINE_ALLOC` | 0 |
   | loader jit | loader, `ECO_JIT_FOO` | 0 |
   | new file read | clean archive; `--sources` a copy of the three `READ_SITES` files with `std::ifstream x("y");` appended to `EcoBackend.cpp` | 1 |

   It prints `PASS <case>` or `FAIL <case>: status <n>` and exits 1 if any case failed.
5. Top-level `CMakeLists.txt`, just before `add_custom_target(check`:

   ```cmake
   # Every ECO_* variable lowering names is keyed, bypasses, or is audited run-only for the
   # eco-run object cache (plans/eco-run-jit-11-warm-start-cache.md, JITC_002).
   set(_eco_run_cache_checks)
   if(NOT WIN32 AND EXISTS ${CMAKE_BINARY_DIR}/eco-run-cache-archives.txt OR
      (NOT WIN32 AND TARGET EcoRunDriver))
       set(_eco_run_cache_checks
           COMMAND python3 ${CMAKE_SOURCE_DIR}/test/scripts/check-run-cache-env.py
               ${CMAKE_SOURCE_DIR} ${CMAKE_BINARY_DIR}/eco-run-cache-archives.txt
           COMMAND sh ${CMAKE_SOURCE_DIR}/test/scripts/check-run-cache-env-test.sh
               ${CMAKE_SOURCE_DIR})
   endif()
   ```

   and `${_eco_run_cache_checks}` on its own line right after the `COMMAND ${CMAKE_COMMAND} --build
   ${CMAKE_BINARY_DIR}` line of `check` and of `full` (find both with `grep -n 'add_custom_target(check\|add_custom_target(full' CMakeLists.txt`).

Check: `cmake --preset build`; build `eco-run`; run both scripts teed to `s2a.txt`, `s2b.txt`.
Expected: 11 `PASS` lines and status 0; the archive check exits 0 with no output.

### Step 3: key inputs in 08's code and the content digest (no behaviour change)

Files: new `runtime/src/jit/EcoUnitDigest.{h,cpp}`, new `runtime/src/jit/EcoUnitLoweringKey.cpp`,
new `test/jit/EcoUnitDigestTest.cpp`; `runtime/src/codegen/EcoBackend.{h,cpp}`; 08's headers that
declare `UnitLoweringOptions`, `UnitRequest`, `StubInput` and the engine; the CMake file that
defines 08's engine library.

1. **Digest.** `EcoUnitDigest.h`:

   ```cpp
   // Content digests of the eco-run object cache's entries
   // (plans/eco-run-jit-11-warm-start-cache.md, Design 2).
   namespace eco::jit {
   using Digest = std::array<uint8_t, 32>;
   // BLAKE3-256 of `module` printed in generic form, locations included, nothing elided, with
   // every printing flag set explicitly (no command-line option changes the text).
   Digest unitContentDigest(mlir::ModuleOp module);
   // BLAKE3-256 of every field of every record of `input`, in order (Design 4.3).
   Digest stubContentDigest(const StubInput &input);
   }
   ```

   `EcoUnitDigest.cpp` holds a `raw_ostream` that feeds `llvm::BLAKE3`:

   ```cpp
   namespace {
   class Blake3Stream final : public llvm::raw_ostream {
   public:
       Blake3Stream() { SetBufferSize(1 << 16); }
       ~Blake3Stream() override { flush(); }
       eco::jit::Digest finish() { flush(); return hasher_.final(); }
   private:
       void write_impl(const char *p, size_t n) override {
           hasher_.update(llvm::ArrayRef<uint8_t>(reinterpret_cast<const uint8_t *>(p), n));
           pos_ += n;
       }
       uint64_t current_pos() const override { return pos_; }
       llvm::BLAKE3 hasher_;
       uint64_t pos_ = 0;
   };
   } // namespace

   eco::jit::Digest eco::jit::unitContentDigest(mlir::ModuleOp module) {
       mlir::OpPrintingFlags flags;            // the flags of Design 2, verbatim
       flags.printGenericOpForm(true).enableDebugInfo(true, false).assumeVerified(true)
            .useLocalScope(false).printValueUsers(false).printUniqueSSAIDs(false)
            .printNameLocAsPrefix(false)
            .elideLargeElementsAttrs(std::numeric_limits<int64_t>::max())
            .elideLargeResourceString(std::numeric_limits<int64_t>::max())
            .printLargeElementsAttrWithHex(100);
       Blake3Stream os;
       module->print(os, flags);
       return os.finish();
   }
   ```

   `stubContentDigest` writes each field of each `StubInput` record with the rules of Design 4.2
   into a `Blake3Stream`, with a field-count assertion on the record type.
2. **Lowering key lines.** In 08's header beside `UnitLoweringOptions` and `UnitRequest`:

   ```cpp
   // Appends one "name=value\n" line per field that changes a unit's object
   // (plans/eco-run-jit-11-warm-start-cache.md, Design 4.2). Returns false, appending nothing,
   // when `options` asks for a side output (an RS4GC dump): such a run must not use the cache.
   bool appendUnitLoweringKey(const UnitLoweringOptions &options, std::string &out);
   // Appends the lines of every argument of lowerUnitModule other than the module (Design 4.3).
   void appendUnitRequestKey(const UnitRequest &request, std::string &out);
   ```

   `EcoUnitLoweringKey.cpp` defines both with the field-count assertions of Design 4.2. Set
   `kUnitLoweringOptionsFields` and `kUnitRequestFields` to the counts of 08's structs as found in
   the tree (without 10's field), and write one line per field in declaration order. Add the file to
   08's engine library.
3. **Target identity** (kept). `EcoBackend.h`, after `createEcoTargetMachine`:

   ```cpp
   struct EcoTargetIdentity { std::string triple, cpu, features; };
   // The triple, CPU and feature string of the target machine createEcoTargetMachine makes with
   // `codegen` (plans/eco-run-jit-11-warm-start-cache.md, Design 4.8), on a scratch module.
   // Calls initializeLLVMNativeTarget. All three empty if no target machine can be made.
   EcoTargetIdentity ecoTargetIdentity(const EcoObjectCodegenOptions &codegen = {});
   ```

   `EcoBackend.cpp`: build a scratch `llvm::Module` in a scratch `llvm::LLVMContext`, call
   `createEcoTargetMachine(scratch, 0, codegen)`, return `{tm->getTargetTriple().str(),
   tm->getTargetCPU().str(), tm->getTargetFeatureString().str()}` or `{}`. (If 08 changed
   `createEcoTargetMachine`'s signature, use its form; the rule is "the function lowering calls".)
4. **Engine facts.** Beside 08's engine (same library), `EngineKeyFacts` and `engineKeyFacts` of
   Design 4.4:

   ```cpp
   #if __has_include("EcoJITLink.h")   // sub-plan 09 (GO)
   #include "EcoJITLink.h"
   #endif
   #if __has_include("EcoJitTls.h")    // sub-plan 10 (GO)
   #include "EcoJitTls.h"
   #endif

   llvm::Expected<EngineKeyFacts> engineKeyFacts(const LazyEngineOptions &options) {
       // Must equal what the engine decides (sub-plan 11, Design 4.4).
       EngineKeyFacts f;
   #if __has_include("EcoJITLink.h")
       llvm::Expected<JITLinkerKind> kind = selectJITLinker(<options' linker field>);
       if (!kind)
           return kind.takeError();
       if (*kind == JITLinkerKind::JITLink)
           f.linker = "jitlink";
   #endif
   #if __has_include("EcoJitTls.h")
       if (auto off = decideHostTls(<options' EcoJITOptions>, nullptr)) {
           f.inlineTls = true;
           f.tlsBumpState = off->bumpState;
           f.tlsRootSp = off->rootSp;
       }
   #endif
       return f;
   }
   ```

   **Verify first** (`worlds.txt`): the engine must call exactly these deciding functions. If 09
   left a JITLink branch the engine selects otherwise (contrary to M28), use the engine's own
   expression; if 10's decision is made elsewhere, call that function. The two must agree.
5. **Digest test.** `test/jit/EcoUnitDigestTest.cpp` (executable `eco-unit-digest-test`, target
   `run-eco-unit-digest-test`, both in `EcoRun.cmake`, `EXCLUDE_FROM_ALL`, linking MLIR's LLVM
   dialect and parser libraries as 08's engine library does): cases in Tests. Add
   `COMMAND ${CMAKE_COMMAND} --build ${CMAKE_BINARY_DIR} --target run-eco-unit-digest-test` to
   step 2's `_eco_run_cache_checks`.

Check: build `eco-run EcoRunner test ecoc eco-unit-digest-test`; `cmake --build build --target
run-eco-unit-digest-test` (all pass); `cmake --build build --target run-eco-run-tests` with the
same totals as before the step; `build/test/test` and `build/test/stress-test` (one at a time) with
the same totals as before.

### Step 4: the cache library

Files: new `runtime/src/jit/EcoUnitCache.h`, new `runtime/src/jit/EcoRunCache.{h,cpp}`;
`EcoRun.cmake`.

```cmake
# The eco-run object cache (plans/eco-run-jit-11-warm-start-cache.md, Design 5-11).
add_library(EcoRunCache STATIC ${_eco_run_dir}/EcoRunCache.cpp)
target_include_directories(EcoRunCache PUBLIC ${_eco_run_dir})
target_link_libraries(EcoRunCache PUBLIC LLVMSupport)
target_compile_features(EcoRunCache PUBLIC cxx_std_20)
```

before `EcoRunDriver`, which gains `target_link_libraries(EcoRunDriver PRIVATE EcoRunCache)`
(`_eco_run_dir`: whatever 03's `EcoRun.cmake` names its directory variable).

**`EcoUnitCache.h`** (LLVM Support types only; included by 08's engine and by the cache):

```cpp
// The lazy engine's view of the eco-run object cache (plans/eco-run-jit-11-warm-start-cache.md).
// Every call may come from any compile thread at once. None touches the Elm heap or reaches a
// GC safepoint (M33e), and none fails the run: a problem is a miss.
namespace eco::jit {
using Digest = std::array<uint8_t, 32>;
enum class CachedKind : uint32_t { CodeUnit = 1, DataUnit = 2, StubObject = 3 };
struct UnitCacheKey { Digest digest; CachedKind kind; std::string root; };

class UnitObjectCache {
public:
    virtual ~UnitObjectCache() = default;
    // The entry key of Design 4.1.
    virtual UnitCacheKey key(CachedKind kind, llvm::StringRef root, const Digest &content,
                             llvm::StringRef requestLines) = 0;
    // A verified object, owned by the caller, or null on a miss.
    virtual std::unique_ptr<llvm::MemoryBuffer> lookup(const UnitCacheKey &key) = 0;
    // `key`'s object linked and was published (M33f). After a miss, `objectCopy` holds a copy of
    // the bytes lowerUnitModule returned, to store; after a hit it is null.
    virtual void linked(const UnitCacheKey &key, std::unique_ptr<llvm::MemoryBuffer> objectCopy,
                        bool wasHit) = 0;
    // The object `lookup` returned failed the pre-link check or the link: delete the entry.
    virtual void loadFailed(const UnitCacheKey &key, llvm::StringRef reason) = 0;
};
}
```

**`EcoRunCache.h`**:

```cpp
namespace eco::run::cache {
inline constexpr uint32_t kLayoutVersion = 1;
inline constexpr size_t kHeaderBytes = 120;

enum class EnvClass { Keyed, RunOnly, Bypass, File };
EnvClass classifyEnv(llvm::StringRef name);                // from EcoRunCacheEnv.def
std::string escapeKeyValue(llvm::StringRef value);
bool privateOk(uid_t owner, mode_t mode, uid_t euid);      // Design 6
bool isNetworkFileSystem(long fType);                      // Design 6, Linux f_type values

struct EngineInputs {                                      // Design 4.1, filled by the driver
    std::string buildId;
    std::vector<std::string> sharedLibraryIds;
    std::string llvmVersion, triple, cpu, features;
    std::string loweringLines;                             // appendUnitLoweringKey
    unsigned unitMaxOps = 0;
    std::string jitLinker;
    bool inlineTls = false;
    int64_t tlsBumpState = 0, tlsRootSp = 0;
    std::vector<std::string> environment;                  // "NAME=value", as in environ
};
struct EngineKey { eco::jit::Digest digest; std::string text; std::string hex() const; };
// The engine key, or the bypass reason ("<NAME> is set").
std::variant<EngineKey, std::string> computeEngineKey(const EngineInputs &in);
eco::jit::Digest entryKey(const EngineKey &engine, eco::jit::CachedKind kind,
                          const eco::jit::Digest &content, llvm::StringRef requestLines);

// Header codec (Design 5.1).
std::array<uint8_t, kHeaderBytes> encodeHeader(eco::jit::CachedKind kind,
                                               const eco::jit::Digest &key,
                                               llvm::ArrayRef<uint8_t> object);
struct HeaderFields { eco::jit::CachedKind kind; eco::jit::Digest key; uint64_t objectSize;
                      eco::jit::Digest objectDigest; };
llvm::Expected<HeaderFields> decodeHeader(llvm::ArrayRef<uint8_t> header, uint64_t fileSize);

struct Config {
    bool enabled = false;
    std::string dir;                                       // absolute
    uint64_t maxBytes = 1ull << 30;
    std::string offReason, warning;
};
Config resolveConfig(llvm::StringRef cliCacheDir, bool cliNoCache);

struct Counters { uint64_t hits, misses, stored, storeFailed, storeSkipped, dropped,
                  loadFailed, evicted; };

class Cache final : public eco::jit::UnitObjectCache {
public:
    // Checks the directory (statfs, ownership, mode), creates v1/{<buildId>,tmp,last} and starts
    // the prefetch thread when a last-run record exists. Null with `whyNot` set when the cache
    // must be off.
    static std::unique_ptr<Cache> open(const Config &cfg, const EngineKey &engine,
                                       llvm::StringRef buildId, llvm::StringRef programName,
                                       std::string &whyNot);
    eco::jit::UnitCacheKey key(eco::jit::CachedKind, llvm::StringRef root,
                               const eco::jit::Digest &, llvm::StringRef) override;
    std::unique_ptr<llvm::MemoryBuffer> lookup(const eco::jit::UnitCacheKey &) override;
    void linked(const eco::jit::UnitCacheKey &, std::unique_ptr<llvm::MemoryBuffer>,
                bool wasHit) override;
    void loadFailed(const eco::jit::UnitCacheKey &, llvm::StringRef reason) override;

    Counters counters() const;                             // atomics; safe at exit
    std::string changedSettings() const;                   // Design 10.2; "" if unknown
    void recordInto(LoweringStats &stats) const;           // Design 11; mutator, at exit
    std::string entryPath(const eco::jit::Digest &key) const;
    // Preload support (step 10 only): the code-unit roots of the last-run record, if its engine
    // key equals this run's.
    std::vector<std::string> lastRunCodeRoots() const;
#ifdef ECO_RUN_CACHE_TESTING
    std::function<void()> testHookBeforeUnlink;            // RejectDeletesOwnInode
    std::function<void()> testHookBeforeWrite;             // WriterDropsAtExit
#endif
};
}
```

`LoweringStats` is forward-declared; `recordInto` is defined in `EcoRunDriver` (it links the
codegen library) so that `EcoRunCache` stays free of codegen. Implementation rules, each
following the design section named:

- `computeEngineKey`: Design 4.1 and 4.5-4.6. Walk `environment`: skip names not starting `ECO_`;
  drop `RunOnly`; the first `Bypass` present returns `"<NAME> is set"`; `File` gives `env:` and
  `file:` lines (read with `MemoryBuffer::getFile(path, false, false, /*IsVolatile=*/true)`,
  refusing over 64 MiB); the rest give `env:` lines. BLAKE3 by `llvm::BLAKE3::hash`.
- `encodeHeader`/`decodeHeader`: Design 5.1 with `llvm::support::endian::{read,write}{32,64}le`;
  every read bounds-checked.
- `lookup`: Design 5.3, POSIX calls under `#ifndef _WIN32`. Writes the `hit`/`miss` report line.
- `linked`: inserts the key into the used set; queues `Linked`, and `Store` when `objectCopy` is
  not null (Design 7).
- `loadFailed`: Design 8 step 1.
- The writer, the exit handler, the prefetch thread, the last-run record and eviction: Design 7,
  9, 10, with the rule "What the writer may touch".

Check: build `EcoRunCache` (compiles); behaviour in step 5.

### Step 5: unit tests and the test tool

Files: new `test/jit/EcoRunCacheTest.cpp`, new `test/jit/eco-run-cache-tool.cpp`; `EcoRun.cmake`;
top-level `CMakeLists.txt`.

```cmake
# The eco-run object cache (plans/eco-run-jit-11-warm-start-cache.md): store unit tests and the
# entry tool the E2E tests use. Neither is built by ALL, installed or shipped. The cache's source
# is compiled again here with ECO_RUN_CACHE_TESTING, which adds the two test seams; the
# EcoRunCache library that eco-run links has none (M8). Children are started with spawnChild
# (SYS_007, SYS_008), so Spawn.cpp is compiled in.
if(NOT WIN32)
    add_executable(eco-run-cache-test EXCLUDE_FROM_ALL
        ${CMAKE_SOURCE_DIR}/test/jit/EcoRunCacheTest.cpp ${_eco_run_dir}/EcoRunCache.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/../platform/Spawn.cpp)
    target_compile_definitions(eco-run-cache-test PRIVATE ECO_RUN_CACHE_TESTING=1)
    target_include_directories(eco-run-cache-test PRIVATE ${_eco_run_dir}
        ${CMAKE_CURRENT_SOURCE_DIR}/../platform)
    target_link_libraries(eco-run-cache-test PRIVATE LLVMSupport Threads::Threads)
    target_compile_features(eco-run-cache-test PRIVATE cxx_std_20)
    add_executable(eco-run-cache-tool EXCLUDE_FROM_ALL
        ${CMAKE_SOURCE_DIR}/test/jit/eco-run-cache-tool.cpp)
    target_link_libraries(eco-run-cache-tool PRIVATE EcoRunCache)
    add_custom_target(run-eco-run-cache-test
        COMMAND ${CMAKE_COMMAND} -E rm -rf ${CMAKE_BINARY_DIR}/test/eco-run-cache-test
        COMMAND ${CMAKE_COMMAND} -E make_directory ${CMAKE_BINARY_DIR}/test/eco-run-cache-test
        COMMAND $<TARGET_FILE:eco-run-cache-test> ${CMAKE_BINARY_DIR}/test/eco-run-cache-test
        DEPENDS eco-run-cache-test
        USES_TERMINAL)
endif()
```

(`EcoRun.cmake` is included from `runtime/src/codegen/CMakeLists.txt`, so `CMAKE_CURRENT_SOURCE_DIR`
is that directory and the `ECO_SPAWN_HAVE_ADDCHDIR_NP` source property set there applies; if 03
includes it from elsewhere, use the path of `runtime/src/platform/Spawn.cpp` and copy the
property.)

The test binary takes its scratch directory as its only argument (or `--child <case> <dir>` when
it is its own child), prints `PASS <case>` or `FAIL <case>: <why>` and `<n> passed, <m> failed`,
and exits 1 if `m > 0`. Children are started with `Elm::platform::spawnChild` on
`/proc/self/exe` (`kShellNone`, `StdioMode::Inherit`) and reaped with `waitChild`; nothing forks.

`eco-run-cache-tool` (each prints a message and exits 1 on error):

- `info <entry>`: decodes the header and prints `kind <n>`, `key <hex>`, `object-offset 120`,
  `object-size <n>` on four lines.
- `verify <dir>`: walks `v1/*/??/*.o` and checks each file as `lookup` would (key from its name);
  prints `ok <n>` or one `bad <path>: <why>` line per failure.
- `reseal <entry>`: recomputes `objectDigest` and `headerDigest` over the bytes now in the file and
  writes them back in place (tests use it to make an entry that verifies but whose object is
  broken).

Top-level `CMakeLists.txt`: in step 2's `_eco_run_cache_checks`, append `COMMAND ${CMAKE_COMMAND}
--build ${CMAKE_BINARY_DIR} --target run-eco-run-cache-test`.

Check: `cmake --preset build`; `cmake --build build --target run-eco-run-cache-test 2>&1 | tee
/tmp/eco-run-11/s5.txt`. Expected: a `PASS` per case of the unit table, `0 failed`.

### Step 6: engine and driver integration

Files: 08's engine sources and options header; 03's `EcoRunDriver.{h,cpp}`, `usageText()` and
exit-time report; 03's `test/eco-run/run-eco-run-tests.sh`.

0. **Map the names** of the "Names assumed from 08" table to 08's code and write the mapping into
   this plan's "Notes". Where one 08 function both builds a unit module and lowers it, split it at
   that point into two file-static functions, unchanged in behaviour (`build...` returning the
   `OwningOpRef<ModuleOp>`, `lower...` taking it); likewise for the stub object's input and its
   generator. Check: build; `run-eco-run-tests`, `build/test/test` and `build/test/stress-test`
   (one at a time) give the same totals as before.
1. **The seam.** `LazyEngineOptions` gains `eco::jit::UnitObjectCache *unitCache = nullptr; //
   sub-plan 11's object cache; null: none`. 08's own field-count assertion on its options (if any)
   is raised by one.
2. **The calls.** In the compile-thread function that produces a unit (and in the up-front code
   for the data unit and the stub object), the sequence of Design 1, with
   `LoweringStats::Scope`s named `  cache digest`, `  cache lookup` and `  cache check` (under the
   engine's existing `JIT link + load` scope if one is open there; otherwise each sub-phase is
   recorded and `JIT link + load` gets the same duration with `record`, as 03 does elsewhere). The
   object copy for the store is `llvm::MemoryBuffer::getMemBufferCopy(obj->getBuffer(),
   obj->getBufferIdentifier())` taken before `linkAndPublish` consumes `obj`. The pre-link check of
   Design 8 is a file-static `llvm::Error preLinkCheck(const llvm::MemoryBuffer &, CachedKind,
   <unit's member names>)` beside it.
3. **Relink after a failed load.** Write the test `relink-after-failed-load` (step 7's E2E case of
   that name) first. If it fails because the engine refuses the second link (duplicate or failed
   symbols), change `linkAndPublish` so that a failed link defines no symbol and writes no slot:
   for RuntimeDyld, register the object's symbols in the engine's table only after
   `resolveRelocations` succeeded and `hasError()` is false; for JITLink, the failed graph is
   dropped by JITLink itself (its `LinkGraph` is discarded on error) and only the engine's own
   table needs the same rule. Record what was changed in "Notes".
4. **The driver** (03's `EcoRunDriver.cpp`, where it builds `LazyEngineOptions`):

   ```cpp
   namespace cache = eco::run::cache;
   cache::Config cfg = cache::resolveConfig(o.cacheDir, o.noCache);
   if (!cfg.warning.empty() && o.verbose)
       llvm::errs() << "eco-run: cache: " << cfg.warning << "\n";
   std::unique_ptr<cache::Cache> unitCache;
   auto off = [&](std::string why) { cfg.enabled = false; cfg.offReason = std::move(why); };
   if (cfg.enabled && eco::run::buildId().empty()) off("eco-run has no build ID");
   std::string lowering;
   if (cfg.enabled && !eco::jit::appendUnitLoweringKey(engineOptions.<lowering options>, lowering))
       off("side output requested");
   eco::EcoTargetIdentity id;
   if (cfg.enabled && (id = eco::ecoTargetIdentity()).triple.empty()) off("no target machine");
   llvm::Expected<eco::jit::EngineKeyFacts> facts = eco::jit::engineKeyFacts(engineOptions);
   if (!facts) { if (cfg.enabled) off("engine: " + llvm::toString(facts.takeError()));
                 else llvm::consumeError(facts.takeError()); }
   if (cfg.enabled) {
       auto k = cache::computeEngineKey({eco::run::buildId(), eco::run::sharedLibraryIds(),
           LLVM_VERSION_STRING, id.triple, id.cpu, id.features, lowering,
           <08's effective unit cap>, facts->linker, facts->inlineTls, facts->tlsBumpState,
           facts->tlsRootSp, environmentStrings()});
       if (auto *why = std::get_if<std::string>(&k)) off(*why);
       else {
           std::string why;
           unitCache = cache::Cache::open(cfg, std::get<cache::EngineKey>(k),
                                          eco::run::buildId(), o.programName, why);
           if (!unitCache) off(why);
       }
   }
   if (!cfg.enabled) cacheReportOff(o, cfg.offReason);   // --verbose line + report file "off"
   else if (o.verbose)
       llvm::errs() << "eco-run: cache: dir " << cfg.dir << ", engine key "
                    << <first 12 hex of the engine key> << "\n";
   engineOptions.unitCache = unitCache.get();
   ```

   `unitCache` is released (`release()`, never deleted) once the engine holds it: like the engine
   (M33f, "never freed"), it lives until the process ends. `environmentStrings()` copies
   `environ`. The verbose `off` reasons come from `resolveConfig` (`--no-cache`,
   `ECO_RUN_CACHE=0`, `no --cache-dir`) or from the checks above.
5. **Exit summary.** In 03's exit-time report path (where it calls `LoweringStats::print` at exit,
   contract 4 row 03), before the print: `if (cache) cache->recordInto(stats);`; under `--verbose`,
   print the two summary lines of Design 11 from `cache->counters()` and
   `cache->changedSettings()`. If 03 prints the report only with `--report-lowering`, the verbose
   lines are printed on the same exit path regardless.
6. **Help text.** The `--cache-dir` line of `usageText()` becomes `  --cache-dir=<dir>     reuse and
   store lowered units in <dir> (private to the user)`; the `--no-cache` line `  --no-cache
   do not use the object cache (the later of the two wins)`. After the options add:

   ```
   Environment:
     ECO_RUN_CACHE=0             same as --no-cache
     ECO_RUN_CACHE_MAX_SIZE=<n>  cache cap per directory, <n>[K|M|G], default 1G
     ECO_RUN_CACHE_REPORT=<file> append one line per cache decision to <file>
   ```

   Delete 03's `--verbose` line saying the switches have no effect yet. 03's header comments for
   `cacheDir` and `noCache` become `// object cache directory (sub-plan 11); empty: no cache` and
   `// --no-cache: no object cache even with --cache-dir`.
7. **03's `cache-switches` case.** Replace 03's `cache-switches-accepted` case (rename it
   `cache-switches` in the script's header comment and case list) by:

   ```sh
   # cache-switches: --cache-dir and --no-cache, the later wins (sub-plan 11, Design 6)
   run cs1 "$R" --cache-dir="$WORK/c1" "$MLIR/exit_code.mlir"
   run cs2 "$R" --no-cache "$MLIR/exit_code.mlir"
   run cs3 "$R" --verbose --no-cache --cache-dir="$WORK/c2" "$MLIR/exit_code.mlir"
   run cs4 "$R" --verbose --cache-dir="$WORK/c3" --no-cache "$MLIR/exit_code.mlir"
   ok=1; seen=""
   for t in cs1 cs2 cs3 cs4; do
       [ "$(cat "$WORK/$t.rc")" = 37 ] || { ok=0; seen="$seen $t:rc=$(cat "$WORK/$t.rc")"; }
   done
   [ -d "$WORK/c1/v1" ] || { ok=0; seen="$seen c1/v1 missing"; }
   grep -q '^eco-run: cache: dir ' "$WORK/cs3.err" || { ok=0; seen="$seen cs3 no dir line"; }
   ! grep -q 'no effect yet' "$WORK/cs3.err" || { ok=0; seen="$seen cs3 no-effect"; }
   grep -q '^eco-run: cache: off: --no-cache' "$WORK/cs4.err" || { ok=0; seen="$seen cs4 no off"; }
   [ ! -e "$WORK/c3" ] || { ok=0; seen="$seen c3 created"; }
   result cache-switches $ok "$seen"
   ```

   (`run`, `result`, `$R`, `$MLIR` and `$WORK` as 03's script names them.) After `set -eu` add
   `unset ECO_RUN_CACHE ECO_RUN_CACHE_MAX_SIZE ECO_RUN_CACHE_REPORT ECO_RUN_CACHE_PRELOAD`.

Check: build `eco-run`; `cmake --build build --target run-eco-run-tests 2>&1 | tee
/tmp/eco-run-11/s6.txt`: every case passes (`grep '^FAIL'` empty). By hand:

```sh
rm -rf /tmp/eco-run-11/c
{ for i in 1 2; do ECO_RUN_CACHE_REPORT=/tmp/eco-run-11/c.tsv build/runtime/src/codegen/eco-run \
      --verbose --cache-dir=/tmp/eco-run-11/c build/test/eco-run/HelloRun.mlir; echo "rc=$?";
      sleep 2; done; cut -f1 /tmp/eco-run-11/c.tsv | sort | uniq -c; } 2>&1 | tee /tmp/eco-run-11/s6-hand.txt
```

Expected: the hello line and `rc=0` twice; the report counts show `miss` and `store` lines from
run 1 and only `hit` lines from run 2 (the `sleep` gives run 1's writer no extra time: Hello's few
entries are normally stored within its own lifetime; if some were dropped, run 2 shows a few
`miss` + `store` lines and a third run all `hit`).

### Step 7: E2E cache tests

Files: new `test/eco-run/run_cache_test.py`, new `test/eco-run/src/CacheEdit.elm`; 03's
`test/eco-run/run-eco-run-tests.sh`; the `run-eco-run-tests` target in the top-level
`CMakeLists.txt` (03).

- **Inputs.** `CacheEdit.elm` is 03's `ArgsRun.elm` (same imports and `main` shape) with two
  top-level functions added, `scale n = n * 37` and `offset n = n + 1000`, and its output line
  replaced by `String.fromInt (scale (List.length args + 5)) ++ " " ++ String.fromInt (offset 2)`
  where `args` are the guest's arguments as `ArgsRun.elm` reads them (so no stage can fold the call
  to a constant). 03's script, after building `ArgsRun.mlir`, builds with the same Stage 1 command
  `$WORK/CacheEditA.mlir` from `CacheEdit.elm` and `$WORK/CacheEditB.mlir` from a copy in which
  `sed 's/scale n = n \* 37/scale n = n * 38/'` changed that one line (the script checks that the
  copy differs in exactly one line).
- **Target.** Append `$<TARGET_FILE:eco-run-cache-tool>` as the next `COMMAND` argument of
  `run-eco-run-tests` and add `eco-run-cache-tool` to its `DEPENDS`.
- **Script hook.** After all other cases of `run-eco-run-tests.sh` (the usage line gains
  `<cache-tool>`):

  ```sh
  # the object cache, end to end (sub-plan 11, run_cache_test.py)
  cache_rc=0
  python3 -I "$1/test/eco-run/run_cache_test.py" --eco-run "$3" --work "$WORK" \
      --mlir "$1/test/eco-run/mlir" --tool "<the cache-tool argument>" || cache_rc=$?
  failures=$((failures + cache_rc))
  ```

- **The script.** Standard library only; each case in `tempfile.mkdtemp(dir="/tmp",
  prefix="eco-run-cache-")` (removed when it passes); prints `PASS eco-run/cache-<case>` or `FAIL
  eco-run/cache-<case>: <seen>`; exits with the number of failures (at most 125). Every run's
  environment is the caller's minus every `ECO_RUN_*` variable, plus `ECO_RUN_CACHE_REPORT=<case
  dir>/report.tsv` and the case's own variables. Each run's filtered stdout, stderr (with
  `eco-run: cache:` lines removed) and status are compared with a `--no-cache` run of the same
  input and arguments made once per case. Report lines are parsed by their tab-separated fields.
  Because the writer may drop stores at exit, a case that needs a filled cache runs the fill
  command until a run reports no `store` and no `miss` (at most 4 runs; else the case fails with
  "cache did not settle").

The cases are listed under Tests (E2E table).

Check: `cmake --build build --target run-eco-run-tests 2>&1 | tee /tmp/eco-run-11/s7.txt`; every
`eco-run/cache-*` case passes. Then, one at a time, after building `test stress-test`:

```sh
build/test/test 2>&1 | tee /tmp/eco-run-11/s7-test.txt
build/test/stress-test 2>&1 | tee /tmp/eco-run-11/s7-stress.txt
ECO_HEAP_CONFIG=test/support/heap-tiny-nursery.json build/test/stress-test 2>&1 | tee /tmp/eco-run-11/s7-stress-tiny.txt
cmake --build build --target run-jit-run-e2e-quick 2>&1 | tee /tmp/eco-run-11/s7-e2e-quick.txt
```

Expected: the same pass and fail totals as before this plan (no cache in any of them).
`test/support/heap-tiny-nursery.json` and `run-jit-run-e2e-quick` are 06's (index 3.5); neither
exists in the tree of 2026-12-15.

### Step 8: front-end name reservation and 05's script (kept)

Files: `compiler/src/Terminal/Make.elm`, `compiler/tests/Terminal/MakeModeTest.elm`, 05's
`test/scripts/check-eco-run-cli.sh`.

1. `Make.elm`, beside `devFolder` (`:780-783`):

   ```elm
   {-| The folder of `eco run`'s object cache inside the stuff dir (and inside each `--builddir`
   and `dev` folder); `eco-run` gets it as `--cache-dir`
   (plans/eco-run-jit-11-warm-start-cache.md).
   -}
   jitCacheFolder : String
   jitCacheFolder =
       "jit-cache"
   ```

   In `parseBuildDir` (`:1136-1145`) the condition becomes `String.isEmpty dir || dir == devFolder
   || dir == jitCacheFolder`, and its doc comment says "other than `dev` and `jit-cache`, which are
   dev mode's folder and the object cache of `eco run`". In 05's `handleRunOutput`,
   `CacheIn (stuff ++ "/jit-cache")` becomes `CacheIn (stuff ++ "/" ++ jitCacheFolder)`.
2. `MakeModeTest.elm`, after the `devx` test (`:125-126`):

   ```elm
   , test "--builddir jit-cache is refused" <|
       \_ -> Make.parseBuildDir "jit-cache" |> Expect.equal Nothing
   ```

3. `check-eco-run-cli.sh`: after `set -eu`, `export ECO_RUN_CACHE=0   # cases below run uncached;
   cache-warm opts in`; a new case `cache-warm` after 05's `warm` case: two `eco run --optimize`
   runs of 05's `Hello` program with `ECO_RUN_CACHE` unset and `ECO_RUN_CACHE_REPORT=$W/cw.tsv`;
   both print `hello`; run 1's lines contain no `hit`; a third run (if run 2 still shows `miss`
   lines, the stores of run 1 were dropped at exit) shows only `hit` lookups;
   `eco-stuff/*/jit-cache/v1` exists. (`$W`, `$ECO`, `result` and 05's `--local-package` argument
   as 05 names them.)

Check: `build/toolchain/bin/elm-test-rs --project build/compiler/build-xhr --compiler
compiler/scripts/elm-stock-post-processed --fuzz 1 compiler/tests/Terminal/MakeModeTest.elm 2>&1 |
tee /tmp/eco-run-11/s8a.txt` passes (after `cmake --build build --target guida`). With a bootstrap
that has this change (the user starts `bootstrap`): `cmake --build build --target
run-eco-run-cli-tests 2>&1 | tee /tmp/eco-run-11/s8b.txt` passes, `cache-warm` included; until
then `not evaluated`.

### Step 9: measurement

With 01's harness, one session at a time, no `ECO_RUN_*` set. `D=$(date +%Y%m%d)`; the compiler
rows need a bootstrap (else `not evaluated`).

1. **Cold and warm sessions**, dev mode (-O0) and `--optimize` (-O2): 01's start-up session with
   `--engines=eco-run`, once without and once with `--eco-run-flags=--cache-dir=/tmp/eco-run-11/
   warm-$D` (01 makes an untimed fill run first; before timing, run the fill until its report shows
   no `store`, as step 7 does). Record per program and level: time to `main`, time to exit, units
   lowered, lazy pause count and total, and from the raw stats CSVs the `  cache digest`,
   `  cache lookup`, `  cache check`, `  cache store (background)` totals; entry count and disk use
   (`find /tmp/eco-run-11/warm-$D/v1 -name '*.o' | wc -l`, `du -sk`).
2. **Targets** (the cache's own cost):

   | program | warm: digest + lookup + check, summed | miss overhead on the critical path (digest + lookup + copy) | exit delay with the cache (cold) vs `--no-cache` |
   |---|---|---|---|
   | Hello | <= 2 ms | <= 2 ms | <= 5 ms (median of 5) |
   | compiler | <= 15 % of the cold run's summed unit lowering time | <= 5 % of it | <= 20 ms |

   A missed target is reported with its phase. A missed compiler digest target leads to the
   fallback in Risks (bytecode digest), measured the same way.
3. **Entry kinds rule.** For the data unit and the stub object on the compiler at -O0: a kind stays
   cached iff its warm `digest + lookup + check` is at most half its cold production time (from the
   cold session's sub-phases; step 6 records each kind under its own `  cache ...` names when
   `--report-lowering` is on: add ` (data)`/` (stub)` suffixes there for this measurement). A kind
   that fails is turned off by removing it from `kCachedKinds` in `EcoRunCache.cpp` (one constant);
   record the numbers.
4. **Edit reuse on the compiler** (bootstrap needed). In a copy of the compiler's sources, three
   one-line edits, each measured as a warm run on the cache of the unedited compiler: (a) an `Int`
   literal inside one function body; (b) a string literal's text, same length; (c) a call to an
   existing function added in one body (may add a specialization). Record hits, misses, and time to
   exit against the cold and the fully warm run. No rule: the numbers feed open question 2.
5. **Cold page cache.** On the warm compiler cache: `sudo -n` is available on this machine, but
   dropping the page cache disturbs every other user; instead, for each entry file run
   `dd of=/dev/null oflag=nocache conv=notrunc,fdatasync count=0` (or the fadvise loop of the spike
   `jit-series/lazy/11/fscold.cpp`, adapted to the cache's paths) to drop the entries' pages, then
   time one warm run with prefetch and one with the prefetch thread disabled by a local build
   (`#define` in `EcoRunCache.cpp`, not committed). Record both; no rule (prefetch stays on: it only
   reads).
6. **Preload estimate** (Design 10.3) from the compiler's warm -O0 run of item 1: `G`, `A`. Write
   the result and the decision (build or not) into "Notes".
7. Bound A2 (14) on a cache hit: 08's compiler-sized run with GC, with `--cache-dir` added, twice;
   on the second run's `Stack walk (HEAP_101):` block, `time per walk: mean` is at most 1.25 x the
   native executable's and `public unwinder lookups:` reads `0 (failed 0)`.

Check: the run ids and numbers are written into "Notes"; the rows are in 01's history.

### Step 10: preload (only if step 9.6 says build)

If step 9.6 said not to build, write "preload: not built (G = ..., A = ...)" into "Notes" and skip
to step 11.

1. **Engine.** A function `LazyEngine::preloadFromCache(llvm::ArrayRef<std::string> roots)` (08's
   engine, new): maps each root to its unit through the program index, skips missing roots and
   units already linked, and runs the produce sequence of Design 1 in *preload mode* (stop after a
   miss; never lower) for each unit on the compile threads, waiting for all.
2. **Driver.** After the up-front step and before `runProgram`: if the cache is on and
   `ECO_RUN_CACHE_PRELOAD` (run-only) is not `0` when the default is on, or is `1` when the default
   is off, call `preloadFromCache(cache->lastRunCodeRoots())` under the top-level phase
   `JIT link + load` with the sub-phase `  cache preload`.
3. **Measure** as step 9.1 on the compiler and Hello, warm, at -O0 and -O2, preload on and off.
   **Default on iff**, at both levels, the compiler's time to exit falls by at least 5 %, its time
   to `main` rises by at most 1.0 s, and Hello's time to exit does not rise by more than 5 ms.
   Set the constant `kPreloadDefault` accordingly. If the rule fails at both levels, remove the
   preload code again (no dormant code) and record the numbers.
4. **Test** (only if preload stays): E2E case `preload` (Tests).

### Step 11: invariants and documentation

- Add the three rows of "Invariants" to `design_docs/invariants.csv` at the end (M1 format).
- `EcoRunCache.h` gets a file comment summarizing Design 4-10; `EcoUnitDigest.h` one summarizing
  Design 2.
- `eco-run --help`: step 6.6.
- 13 (later) writes the user documentation from Design 6 and 11.

Check: `grep -c ';JitCache;' design_docs/invariants.csv` prints 3; `awk -F';' '/^JITC_/ && NF != 6'
design_docs/invariants.csv` prints nothing.

### Step 12: commit message and status

- Write the commit message to `/work/commit.txt` following `GITSTYLE.md` (append after a `---` line
  if the file holds another uncommitted message). No tool or assistant attribution, no
  `Co-Authored-By`, `Claude-Session` or "Generated with" lines. Subject: `eco-run: per-unit object
  cache keyed on unit content, build ID and settings`. One paragraph each on: the key (content
  digest, request, options, engine facts, target, `ECO_*`, build IDs); the entry file and its
  verification; the writer thread and the exit rule; load failure and re-lowering (M33g); eviction,
  prefetch (and preload if built); location and switches; the edits to 03's, 05's and 08's code;
  the tests.
- When the acceptance criteria hold: front matter `status: done`, `updated: <date>` (or
  `status: partial` with `remaining:` naming what is open, for example the musl build-ID check or
  the bootstrap-dependent rows), and the index's Part 4 row 11 to the same status. On a step-0
  NO-GO keep `not-started`, `updated: <date>`, and record the result in "Notes" and the index row.

Check: `grep -ciE 'co-authored-by|claude-session|generated with' /work/commit.txt` prints `0`.

## Tests

### Unit: `test/jit/EcoRunCacheTest.cpp` (target `run-eco-run-cache-test`)

A standalone executable over `EcoRunCache.cpp` (compiled with the test seams) and `Spawn.cpp`.
Usage: `eco-run-cache-test <scratch dir>`. Objects are synthetic byte strings.

| case | asserts |
|---|---|
| `KeyTextOrderAndEscape` | engine key lines in the Design 4.1 order; `escapeKeyValue` handles `\`, newline, 0x01, 0xff; `a\nb` in one value differs from two values |
| `KeyComponent` (one row per component) | changing exactly one of these changes the engine key: `eco-run-build`, one shared-library line, `llvm`, `triple`, `cpu`, `features`, each lowering line, `unit-max-ops`, `jit-linker`, `inline-tls`, each TLS offset, a keyed `env:` value, adding `ECO_NEW_UNKNOWN=1`, `ECO_JIT_UNIT_MAX_OPS=1`, `ECO_JIT_TLS=0`, `ECO_INLINE_BUMP_STATE=0`, the contents of the `ECO_CAP_INLINE_LIST` file, that file becoming absent; and changing one of kind, content digest or request lines changes the entry key under one engine key |
| `KeyNotComponent` | these leave the engine key unchanged: `ECO_GC_MINOR_THREADS`, `ECO_NURSERY_POISON`, `ECO_RUN_CODE_SLAB_MB`, `ECO_RUN_CACHE_MAX_SIZE`, `ECO_RUN_CACHE_REPORT`, `ECO_RUN_CACHE_PRELOAD`, `ECO_JIT_EAGER`, `ECO_LOWERING_STATS_CSV`, `ECO_LOWERING_TIMELINE`, `ECO_HOME`, `PATH` |
| `KeyBypassPresence` | `ECO_DUMP_LOWERED_MLIR=/x`, `ECO_PAP_HISTO=` (empty) and `ECO_CALL_CENSUS=0` each return the bypass reason naming the variable |
| `HeaderRoundTrip` | objects of 1, 4095, 4096 and 4097 bytes of each kind encode and decode to the same fields |
| `EntryEveryByteFlip` | an entry written by the writer: flipping each single byte at every offset makes `lookup` return a miss with `rejected`, and the file is then gone |
| `EntryEveryTruncation` | every proper prefix, and one appended byte, are `rejected` |
| `EntryWrongKeyOrKind` | a valid entry renamed to another key's name, and one looked up under another kind, are `rejected` |
| `HeaderHostile` | `objectSize` 0, larger than the file, and 2^63; version 2; kind 0 and 4: `decodeHeader` errors with no read past the buffer (the header copied to the end of a page followed by a `PROT_NONE` page) |
| `StoreHitMiss` | a new key is `absent`; after `linked` with a copy and a wait for the writer (poll the file, at most 5 s), `lookup` returns bytes equal to the input; an old entry's mtime (set back 2 days with `utimensat`) is refreshed after a hit |
| `StoreOwnedBuffers` | a hit's buffer stays valid after its file is unlinked and the `Cache` dropped |
| `RejectDeletesOwnInode` | a corrupt entry is deleted on lookup; a corrupt entry replaced by a valid one between `open` and the unlink (seam `testHookBeforeUnlink`) survives |
| `PermDir` | a cache dir with mode 0775 or 0757 makes `open` fail with "not private"; 0700 works; directories created under umask 002 have mode 0700 |
| `PermEntry` | an entry with mode 0644 is a hit; 0664 and 0666 are `rejected` and deleted |
| `SymlinkEntry` | a symlink at an entry's name to a valid entry elsewhere is `rejected`; the link is removed, the target kept |
| `OwnerPredicate` | `privateOk` rejects another uid |
| `NetworkFsPredicate` | `isNetworkFileSystem` is true for each listed `f_type` and false for ext4 (`0xef53`), xfs (`0x58465342`), btrfs (`0x9123683e`), tmpfs (`0x01021994`), overlay (`0x794c7630`) |
| `WriterDropsAtExit` | a child (`--child drops`) opens a cache, sets `testHookBeforeWrite` to sleep 10 s, queues 100 stores, and calls `std::exit(0)`; the parent sees the child end within 1 s with status 0; afterwards `verify` finds no bad entry and at most `tmp/` files |
| `WriterStoresSoon` | 1,000 stores of 4 KiB queued from 4 threads are all on disk within 5 s, and `verify` passes |
| `WriterQueueBound` | with the writer held by `testHookBeforeWrite`, stores beyond 256 MiB queued are `store-skipped: queue full` |
| `FileSizeLimit` | a child (`--child fsize`) sets `RLIMIT_FSIZE` to 4096 and stores a 64 KiB object: the report shows `store-failed` with `File too large`, the child is not killed by `SIGXFSZ`, and its main thread's own later write past the limit kills it with `SIGXFSZ` (the guest's behaviour is unchanged) |
| `EvictLru` | a cap holding three of four entries with set mtimes: eviction removes the oldest down to <= 90 % of the cap, never an entry used in this run |
| `EvictOtherBuilds` | another build ID's tree with a `stamp` older than 10 minutes goes (over two runs when it holds more than 5,000 entries); a younger one stays |
| `EvictOnlyOwnNames` | `README`, `x.o`, `notes/` in `<D>`, `v1/` and a shard survive eviction |
| `EvictTmpAndLast` | `tmp/*.tmp` older than one hour and `last/*.run` older than 30 days go; younger ones stay |
| `EntryLargerThanQuarterCap` | not stored (`store-skipped`) |
| `LastRecordRoundTrip` | after `linked` calls and a writer flush, the record holds the engine key text and one line per entry in link order; `lastRunCodeRoots` returns the code roots when the engine key matches and nothing when it differs |
| `ChangedSettings` | a record from an engine key differing in `opt-level` and `env:ECO_X` gives `changedSettings() == "opt-level, env:ECO_X"` |
| `PrefetchStops` | a record of 100,000 lines with no files: the prefetch thread ends within 2.5 s; after `exiting` is set it ends at once |
| `RaceSameKey` | 8 threads, each with its own `Cache` on one directory, store the same key 50 times while 4 threads look it up and 2 run eviction with a 1 MiB cap: every hit equals the stored bytes; at the end at most one entry and an empty `tmp/` |
| `ConfigSwitches` | `resolveConfig`: `--no-cache` beats `--cache-dir`; `ECO_RUN_CACHE=0` beats `--cache-dir`; no directory gives off; `ECO_RUN_CACHE_MAX_SIZE` values `2G`, `512M`, `0`, `abc` give 2 GiB, 512 MiB, default + warning, default + warning |

### Unit: `test/jit/EcoUnitDigestTest.cpp` (target `run-eco-unit-digest-test`)

Each case parses LLVM-dialect MLIR text into a fresh `MLIRContext`.

| case | asserts |
|---|---|
| `SameTextSameDigest` | one module parsed in two contexts gives one digest |
| `ConstantChanges` | changing one `llvm.mlir.constant` value changes the digest |
| `AttributeChanges` | adding `passthrough = ["gc-leaf-function"]` to a declaration changes the digest |
| `OrderChanges` | swapping two functions changes the digest |
| `LargeConstantNotElided` | a 100,000-element `dense<...>` global: changing its last element changes the digest, also after `mlir::registerAsmPrinterCLOptions()` and parsing `--mlir-elide-elementsattrs-if-larger=4` with `llvm::cl::ParseCommandLineOptions` |
| `LocationCounts` | the same op with `loc(unknown)` and with `loc("a.elm":1:1)` gives two digests |
| `StubDigest` | two `StubInput`s differing in one record field give two digests |

### E2E: `test/eco-run/run_cache_test.py` (run by `run-eco-run-tests`)

Inputs: `HelloRun.mlir`, `ArgsRun.mlir`, `CacheEditA.mlir`, `CacheEditB.mlir` (`--work`);
`exit_code.mlir` (`--mlir`); `exit_38.mlir`, made by the script with `sed 's/37 : i32/38 : i32/'`.
"Settled" means the fill rule of step 7.

| case | asserts |
|---|---|
| `cold-then-warm` | on `HelloRun.mlir`: run 1 has a `miss` per entry looked up and `store` lines; once settled, a run has only `hit` lookups and no `miss`; outputs equal the `--no-cache` run. Repeated at -O0 and -O2 and with `--eager` |
| `deterministic-keys` | two cold runs into two fresh caches give the same set of (kind, key) lookups; so do `--jit-threads=1` and `--jit-threads=8` |
| `eager-and-lazy` | a settled lazy cache; an `--eager` run hits every key the lazy run looked up and misses only the others; after it settles, a lazy run has only hits |
| `edit-reuse` | `CacheEditA.mlir` settled at -O0 with arguments `a b`; then `CacheEditB.mlir` with the same arguments on that cache: exactly one `miss` of kind `code`, its key not among A's keys; the data unit and stub object `hit`; every other lookup `hit`; output `266 1002` (B) against `259 1002` (A), each equal to its `--no-cache` run. At -O2: at least one `hit`, every `miss` key absent from A's keys, outputs correct |
| `key-components` | against a settled cache, each row changes one thing and expects every lookup to miss: `-O0` vs `-O2`; `ECO_JIT_UNIT_MAX_OPS=1`; `ECO_INLINE_ALLOC=0`; `ECO_NEW_UNKNOWN=1`; `ECO_JIT_TLS=0` (if 10 landed); `ECO_CAP_INLINE_LIST` pointing to a file edited between two runs (at -O2). Rows that expect only hits: `ECO_GC_EXIT_MAJOR=1`, `ECO_GC_WALK_CHECK=1` (14's variable), `ECO_RUNNER_FLAGS=-O0`, `ECO_E2E_DEV_MODE=1`, `ECO_RUN_CODE_SLAB_MB=1024`, `ECO_JIT_EAGER=1`, `--jit-threads=1`, `--program-name=x`, other guest arguments, another working directory (absolute input path), `ECO_LOWERING_STATS_CSV=<file>` with `--report-lowering` (the CSV is written) |
| `changed-settings` | after `-O0` settles, a `-O2 --verbose` run prints `settings changed since the last run of this program:` naming `opt-level` (the lowering line's name) |
| `bypass` | `ECO_PAP_HISTO=` (empty) on `exit_code.mlir` gives an `off` line naming it, no entry is written, and the output is correct |
| `build-id` | the `--verbose` build ID has 40 hex digits and equals `readelf -n` of the binary |
| `other-build-id` | a copy of `eco-run` with the 20 ID bytes replaced (found once in the file) misses on a cache the original settled and creates a second build-ID directory; after the original's `stamp` and tree are set 20 minutes back (`os.utime`), a run of the copy that stores something removes the original's tree (an `evict` line) |
| `corrupt-entry` | one byte flipped in one code-unit entry's object: that lookup is `miss` with `rejected:`, the unit is stored again, the output is correct; the next run hits it |
| `corrupt-header-truncated-empty` | a flipped key byte, a file truncated to half, an empty file at an entry's name: each `rejected`, then a correct run |
| `wrong-mode` | an entry `chmod 0666`: `rejected`. The cache dir `chmod 0777`: `off` "not private", nothing changed in it. `chmod 0700` restores caching |
| `symlinked-entry` | an entry replaced by a symlink to a copy of itself: `rejected`; the copy still exists |
| `verified-entry-fails-to-load` (M33g) | on `exit_code.mlir` settled: for the code unit of `eco_main`, `eco-run-cache-tool info` gives the object's size; the script reads the object (from offset 120), finds with `readelf -sW` the first undefined symbol starting `eco_` (the case fails with "no undefined eco_ symbol" if none), changes `eco_` to `ecX_` at its one occurrence in the object's bytes, and runs `reseal`. The next run exits 37 (not 125) with correct output; the report has `load-failed` for that key and then `store`; under `--verbose`, stderr has `failed to load (`. The run after it hits |
| `relink-after-failed-load` | the same as above with the undefined symbol changed so the pre-link check passes and the link itself fails (the check covers defined body symbols only): exit 37, `load-failed`, correct output (step 6.3) |
| `delete-input-on-hit` | `--delete-input` on a settled cache: the input is gone; output correct |
| `racing-processes` | 6 processes started together on an empty cache with `HelloRun.mlir`: all outputs equal; afterwards `eco-run-cache-tool verify` prints `ok` and `tmp/` holds no file younger than the runs unless a run's exit dropped it (each such file is not at an entry's name) |
| `input-rewritten-during-runs` | a writer thread rewrites `in.mlir` in place, alternating `exit_code.mlir` and `exit_38.mlir`, during 10 runs with `-O2 --cache-dir`: each exits 37 or 38; then with `in.mlir` = 37-contents a run exits 37, and with 38-contents one exits 38 (an entry stored under the wrong key would give the other code) |
| `eviction` | `ECO_RUN_CACHE_MAX_SIZE=1M` and three inputs run in turn: `evict` lines appear, every output stays correct, the directory stays below 1 MiB plus one run's entries |
| `evict-while-running` | 4 processes, 10 runs each, over the three inputs with the 1 MiB cap: every output correct; report events only `hit`, `miss`, `store`, `evict`, `prefetch`, `exit` |
| `file-size-limit` (06's rule) | with a fresh cache and `RLIMIT_FSIZE` set by `preexec_fn` to 1024: output correct, status the program's, `store-failed` lines present, no entry file written, process not killed |
| `exit-not-delayed` | `HelloRun.mlir` on a fresh cache, 5 runs with the cache and 5 with `--no-cache`, alternating: the median wall time with the cache is at most 20 ms above the median without (a coarse check; step 9 measures the real numbers) |
| `prefetch` | after a settled run, a run's report has a `prefetch` line whose count equals the number of entry lines in the last-run record |
| `no-cache-dir` | no `--cache-dir`, `HOME` an empty temp dir, run from an empty temp dir: an `off` line; nothing created in `HOME` or the working directory |
| `off-switch` | `ECO_RUN_CACHE=0` with `--cache-dir=<e>`: `off`, and `<e>` not created |
| `preload` (only if step 10 kept it) | on a settled cache, a run with `ECO_RUN_CACHE_PRELOAD=1` has all its code-unit `hit` lines before the guest's first output byte (the report is unbuffered; compare against stdout with `--ready-file` timing) and the same output; `ECO_RUN_CACHE_PRELOAD=0` restores lazy lookups |

### Check script and fixtures

`check-run-cache-env.py` and `check-run-cache-env-test.sh` run in `check` and `full` (step 2).

### Existing suites that must stay green

One at a time: `run-eco-run-tests` (03); `build/test/test` (JIT E2E, same engine, no cache);
`build/test/stress-test`; one `stress-test` under `ECO_HEAP_CONFIG=test/support/heap-tiny-nursery.json`;
`run-jit-run-e2e-quick` (06, in `full`) (M8). On the user's go only: `full`; then `run-jit-run-e2e`
twice with `ECO_RUN_EXTRA_FLAGS=--cache-dir=<build>/test/eco-run-e2e/cache`, tags `cold` then
`warm` (06), both with `ECO_RUN_CACHE_MAX_SIZE=8G` and `ECO_RUN_CACHE_REPORT=/tmp/eco-run-11/
e2e-<tag>.tsv`: both give the same totals as an uncached run, and every `miss` of the warm report
is a key whose `store` the cold report lacks (dropped at exit, `store-failed` or `store-skipped`);
any other miss is a nondeterminism to report. `ECO_HEAP_VALIDATE` once at the end of the series.

## Acceptance criteria

- [ ] Step 0: GO (or `not evaluated` for the bootstrap rows).
- [ ] On Linux, `eco-run` carries a 20-byte `NT_GNU_BUILD_ID` equal to `buildId()` in the glibc dev
      build, and in the static musl build (or UNVERIFIED until the user's Docker build).
- [ ] `check-run-cache-env.py` exits 0 and the fixture script passes 11 of 11, in `check` and
      `full`.
- [ ] `run-eco-run-cache-test` and `run-eco-unit-digest-test`: every case passes.
- [ ] `run-eco-run-tests`: every case passes, including all `eco-run/cache-*` cases and
      `cache-switches`; in particular `edit-reuse` (exactly one code-unit miss at -O0),
      `deterministic-keys`, `verified-entry-fails-to-load` (exit 37, not 125) and
      `file-size-limit`.
- [ ] `WriterDropsAtExit`: a process with a stalled writer exits within 1 s.
- [ ] `MakeModeTest` passes with the `jit-cache` row; `run-eco-run-cli-tests` passes with
      `cache-warm` (or `not evaluated` without a bootstrap).
- [ ] Without `--cache-dir`, `eco-run` creates no file or directory (`no-cache-dir`).
- [ ] The M8 suites pass with unchanged totals. On the user's go, `run-jit-run-e2e` cold and warm
      give equal totals and the warm misses are only keys the cold run did not store.
- [ ] Step 9's numbers are recorded and its targets met or each miss reported; the entry-kinds rule
      applied; the preload estimate recorded with its decision; step 10 done or skipped by that
      decision.
- [ ] `grep -c ';JitCache;' design_docs/invariants.csv` is 3.
- [ ] `/work/commit.txt` written per GITSTYLE.md with no attribution trailers; front matter and the
      index's Part 4 row 11 updated (step 12).

## Invariants and documentation

Constraining rows:

- **CGEN_106 `JitLazyUnits`** (08): units are static and deterministic and lazy units only declare
  data, which is what makes per-unit keys stable and lets the data unit be one entry.
- **HEAP_102 `JitLazyResolve`** (08): lookups run on compile threads while the mutator is parked;
  no Elm heap use, no safepoint; a cached object is published in M33f's order like a fresh one.
- **CGEN_103 `ObjectFlavour`**: cached objects are lazy-flavour objects and go through the same
  link path and checks.
- **CGEN_081**: closed-world roots are fixed names, so a hit loads what a cold lowering would.
- **HEAP_020, HEAP_035**: stack maps and CAF globals come from the objects, byte-identical on a hit.
- **HEAP_082**: heap variables are run-only for the key, so entries serve any heap configuration.
- **SYS_007, SYS_008**: the unit tests start children with `spawnChild`; nothing forks.
- **SYS_009**: the engine is never destroyed, which is why a failed load re-lowers in place (M33g)
  and needs a link that fails without trace.

New rows (M1: ids JITC_001..003, category `JitCache`, phase `Runtime`, six fields, source entries
separated by `, `, no `;` inside a field):

```
JITC_001;Runtime;JitCache;enforced;ECO-RUN OBJECT CACHE KEY AND HIT (plans/eco-run-jit-11-warm-start-cache.md). An entry holds the object of one code unit or the data unit or the stub object of the lazy engine. Its key is BLAKE3 of the engine key (the eco-run build ID and the build IDs of its loaded shared libraries and the LLVM version and the target triple CPU and features and every field of the unit lowering options guarded by a field count and the effective ECO_JIT_UNIT_MAX_OPS and the JIT linker and inline-TLS flavour and TLS offsets the run actually uses and every ECO_* variable not classified run-only in EcoRunCacheEnv.def and BLAKE3 of every file-valued variable's contents) together with the entry kind and the content digest (BLAKE3 of the unit module printed in generic form with locations and nothing elided: the same module object that is then translated) and every other argument of the unit lowering guarded by a field count. A hit is used only when the header key equals the computed key and the object's BLAKE3 equals the stored digest on the heap buffer then handed to the engine. Any failed check is a miss that lowers afresh. A verified object that fails the pre-link check or the link is deleted and its unit lowered afresh (M33g). A present variable of the bypass class turns the cache off for the run;runtime/src/jit/EcoRunCache.cpp, runtime/src/jit/EcoUnitDigest.cpp, runtime/src/jit/EcoUnitLoweringKey.cpp, test/jit/EcoRunCacheTest.cpp, test/jit/EcoUnitDigestTest.cpp, test/eco-run/run_cache_test.py
JITC_002;Runtime;JitCache;enforced;ECO-RUN CACHE ENVIRONMENT CLASSES (plans/eco-run-jit-11-warm-start-cache.md). In the built lowering archives (EcoPasses, EcoDialect, EcoNativeDriverStatic) no ECO_* name is run-only unless listed as audited in EcoRunCacheEnv.def (ECO_RUN_* never is: M23), and every name with a diagnostic suffix (_DUMP _STATS _CENSUS _CENSUS_OPS _REPORT _DEBUG _TRACE _VALIDATE _TIMES) is of the bypass class. In the engine and driver archives every ECO_* name is ECO_RUN_* or ECO_JIT_* or classified (ECO_JIT_EAGER is run-only by the lazy contract). Every file read in the lowering sources is at a listed site, so a new file-valued input is classified. Checked by test/scripts/check-run-cache-env.py in check and full, whose fixture test shows each rule failing;runtime/src/jit/EcoRunCacheEnv.def, test/scripts/check-run-cache-env.py, test/scripts/check-run-cache-env-test.sh
JITC_003;Runtime;JitCache;enforced;ECO-RUN CACHE STORE (plans/eco-run-jit-11-warm-start-cache.md). An entry is one file under the cache directory, written by a single detached writer thread to a temporary file and published by rename only after the engine linked and published its unit. The writer blocks every signal for itself (so SIGXFSZ makes its writes fail with EFBIG without killing the process) and is never joined: at exit a flag is set without taking any lock and pending writes are dropped, so the cache never delays the guest's start or the process exit. No lock is shared between processes. An entry is read into an owned heap buffer and verified before use; a rejected entry is unlinked only while its name still refers to the inode that was checked. Eviction runs in the writer when idle and bounded and removes only names of the store's own patterns. A cache directory not owned by the effective user or writable by group or others or on a network file system turns the cache off; an entry that is not a regular file owned by that user without group or other write permission or is a symlink is rejected;runtime/src/jit/EcoRunCache.cpp, test/jit/EcoRunCacheTest.cpp
```

Documentation: file comments of `EcoRunCache.h`, `EcoUnitCache.h` and `EcoUnitDigest.h`; the help
text (step 6.6); 13's user documentation (from Design 6 and 11).

## Risks and fallbacks

| risk | how it shows | what to do |
|---|---|---|
| the front end writes different MLIR for an unchanged program | step 0 fails; in use, a settled cache keeps missing | fix the front end first (failing test, then fix) |
| the up-front pipeline is nondeterministic | `deterministic-keys` fails | find the pass (compare the printed modules of two runs); only misses meanwhile |
| global numbering makes edits miss widely | step 9.4 (c): most units miss after adding a call | open question 2 (stable names in the front end) |
| the text printer is too slow for the digest | step 9.2: compiler digest above 15 % of lowering time | digest with `mlir::writeBytecodeToFile` into the same `Blake3Stream` (`BytecodeWriterConfig` with a fixed producer string); add a `digest=bytecode` line to the engine key so old entries miss; re-run the digest tests and step 9 |
| a key input missed (a new option reaching lowering outside 08's structs) | a stale hit; possibly a wrong program | the field-count assertions; `engineKeyFacts` calls the engine's own deciding functions; a comment at 03's option table and 08's options struct that every option reaching lowering must go through the keyed structs |
| the writer falls behind on a slow disk | `store-skipped: queue full`, more misses next run | intended; the guest never waits |
| short programs exit before their entries are written | a second run still misses some units | intended (writes are never awaited); a later run fills the rest; measured in step 9.1 |
| a failed link poisons the engine for the unit | `relink-after-failed-load` fails | step 6.3 makes the link fail without trace; if that is impossible on a linker, M33g's 125 on the re-link |
| musl `dl_iterate_phdr` misses the note | step 1's check fails in the release image | read the program headers through `__ehdr_start` |
| no build ID (another linker, `--build-id=none`) | `off: eco-run has no build ID` | safe; add the link option |
| a network file system not in the list | slow lookups | add its `f_type`; the cache stays correct |
| a project on NFS loses the cache | `off: ... network file system` | documented; open question 4 |
| `ECO_CAP_INLINE_LIST` edited during a run | entries keyed on old contents, once | accepted (a debugging input) |
| 01's or 08's names differ from the assumed ones | step 6.0 or step 9 cannot find a name | map them; the plan depends only on roles |
| the code slab (M19) fills while linking a hit | `linkAndPublish` fails: the entry is purged, the re-link fails the same way, 125 (M33g) | intended; `ECO_RUN_CODE_SLAB_MB` raises the slab |

## Contract changes

The index's names and rows for 11 (3.2, 3.5, the environment table, Part 4 row 11, open decision
11) need these updates; requests to 08 follow.

1. **Part 4, row 11**: "one verified file per lowered unit, plus the data unit and the stub object,
   keyed by the unit's content digest and every lowering option, linker and TLS flavour and
   offsets, target, `ECO_JIT_UNIT_MAX_OPS`, non-run-only `ECO_*` variables and build IDs; looked up
   up front for data, stub, init and main and on first call for the rest; committed after the unit
   linked by a background writer never awaited at exit; a failed load re-lowers (M33g); prefetch of
   the last run's entries; optional preload only on measurement; 1 GiB cap; linker-neutral;
   JITC_001..003." Dependencies: 01, 03, 04, 05, 06, 08, 14 (09, 10 if GO).
2. **Index 3.3 / M4**: M4's "no in-process retry, exit 125" is replaced by M33g for the cache (the
   row "a verified cache entry whose objects fail to load" becomes "is deleted and its unit lowered
   afresh; 125 only if the fresh object fails too").
3. **Index 3.5** gains the names listed under "Provides" and in the final report: `EcoUnitCache.h`
   (`eco::jit::UnitObjectCache`, `CachedKind`, `UnitCacheKey`, `Digest`), `EcoUnitDigest.{h,cpp}`
   (`unitContentDigest`, `stubContentDigest`), `EcoUnitLoweringKey.cpp`
   (`appendUnitLoweringKey`, `appendUnitRequestKey`), `eco::jit::EngineKeyFacts`/`engineKeyFacts`,
   `LazyEngineOptions::unitCache`, `eco::run::cache::Cache`; tests `EcoUnitDigestTest.cpp`
   (`run-eco-unit-digest-test`) and `test/eco-run/src/CacheEdit.elm`. Removed from the draft:
   `eco::appendObjectLoweringKey`, `EcoObjectLoweringKey.cpp`, the pack format and its
   `members` tool command, the `split-auto-threads`, `split`, `parallel-opt` key lines (contract
   3.8 removes `--split`/`--parallel-opt`).
4. **Environment table**: `ECO_JIT_EAGER` is run-only (contract 3.8), an exception to M23's "every
   `ECO_JIT_*` is keyed"; `ECO_RUN_CACHE_PRELOAD` exists only if step 10 keeps preload.
5. **Open decision 11 (edit reuse)**: answered by design; the remaining limit is the front end's
   global numbering (open question 2).

Requests to 08 (it is rewritten in this round; each would shrink step 6, none is required by this
plan, which makes the change itself otherwise):

- R1. `linkAndPublish` of a unit that fails defines no symbol and writes no slot, so the unit can
  be linked again (M33g's re-lowering after a failed cached load needs it).
- R2. Keep the three stages of producing a unit separate (build the unit module; lower it to an
  object; link and publish), the same for the data unit, and the stub object's generator input
  separate from its generator; and give the engine options a `UnitObjectCache *unitCache` slot.
- R3. Give translation a deterministic LLVM module name per unit (for example `eco-unit-<root>`),
  not an index that depends on the order of first calls, so that it does not need keying and the
  objects of one unit are byte-identical between runs.

## Open questions for the master

1. **Default cap.** 1 GiB per cache directory (unanswered by the user, M31). With per-unit entries
   a compiler-sized program takes roughly 300 MB per version on disk (estimate: 40,000 entries of
   two ext4 blocks); step 9.1 records the real size. The plan assumes 1 GiB.
2. **Stable names for edit reuse.** Specialization ids, lambda ids and string-literal numbers are
   global counters (Current state 3), so an edit that adds or removes one renames the later ones.
   Options: (a) accept, and measure (step 9.4); (b) a front-end plan that names specializations and
   lambdas by a stable hash of their identity and string literals by content. Recommendation: (a)
   now, (b) as a separate plan after step 9.4 shows how much it would gain. The plan assumes (a).
3. **Caching the up-front pipeline.** A warm compiler start still pays parse + pipeline (about
   3.85 s) before any lookup. The user kept the pipeline up front (contract 1); caching its output
   by input digest is a different question. Recommendation: none in this series; 12's measurements
   can say how large that share of a warm start is. The plan assumes no pipeline cache.
4. **Network file systems.** The cache is off on them (Design 6). Options: keep it off; add a
   run-only override `ECO_RUN_CACHE_NETWORK_FS=1`. Recommendation: off, no override, until a user
   asks. The plan assumes off.

## Notes

- 2026-12-15 lazy rewrite: spikes under `/tmp/claude-1000/s/431616078055/scratchpad/jit-series/
  lazy/11/`: `fsbench.cpp` (40,000 entries; `fsbench-40k.txt`), `fscold.cpp` (20,000 entries,
  cold strategies; `fscold-20k.txt`), `xfsz.cpp` (thread-local `SIGXFSZ`; `xfsz.txt`). Earlier:
  `jit-series/11/spike/` (build ID, hash costs), `jit-series/final/11/fc.cpp` (field count).
- Step 0, step 6.0's name mapping, step 6.3's change (if any), step 9 and step 10 results go here.
