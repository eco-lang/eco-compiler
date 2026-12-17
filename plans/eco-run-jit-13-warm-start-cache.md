---
status: partial
updated: 2026-12-17
remaining: "every timing rule of step 9 (not evaluated: taken only under external load; to be taken after the container restart on LLVM without assertions with benchmarks/eco-run-cache-measure.py), step 10's seeding/preload estimate, the static musl build-ID check and the macOS paths (unverified), run-jit-run-e2e cold and warm on the user's go"
---

# `eco run` JIT 13: object cache for the lazy engine

Part of the series indexed in `plans/eco-run-jit.md`. The lazy-lowering contract of 2026-12-15
(M33, the round's `CONTRACT-LAZY.md`, sections 1-3), the rulings M34 and M35 and the rulings
M1-M32 where those do not change them bind this plan; it cites them by number.

**Changes in the reconciliation round (2026-12-15).** Every name of 05 is now 05's final name
(`plans/eco-run-jit-05-lazy-engine.md`): the stages `LazyEngine::buildUnitModule`,
`eco::lowerUnitModule` (returning `eco::LoweredUnit`) and `LazyEngine::linkAndPublish`; the
options `eco::ObjectLoweringOptions`, `eco::UnitRequest`, `LoadOptions::unitCache` and
`LazyEngineOptions::unitCache`; the module name `eco-unit-<head>`; a `ResourceTracker` per link.
The stub-object entry kind is gone: 05 writes the stub block as bytes each run (about 35 ms at
60,000 functions, M35j), so the cached kinds are code unit and data unit. An entry now also holds
the unit's *facts* (body names, GC-leaf report, external names), because a hit must hand 05's
`linkAndPublish` a whole `LoweredUnit`. Speculative lowering (06, M34 U9) looks the cache up
in `LazyEngine::produceHeld`, before lowering; the `HeldUnit` carries the cache key and the hit
flag; a speculatively lowered unit is stored only in `LazyEngine::publishHeld`, after its first
call linked it on the demand thread (thread 0, the only thread that links after `main`, 06
Design 2).
`--speculate` and `ECO_RUN_SPECULATE` are run-only. The optional preload of the draft became an
estimate between two options, seeding 06's speculation from the last run or preloading (Design
10.3).

**Changes in the lazy rewrite.** The draft of 2026-12-14 cached one *pack* per program: the
objects of a whole-program lowering, keyed by the MLIR bytes. Under the lazy engine (05, M33a)
nothing is lowered as a whole any more: units are lowered on their first call. So an entry is now
one unit's object, keyed by that unit's content (M33h makes units static and deterministic), plus
one entry for the data unit. Reuse after an edit, a non-goal before,
falls out: unchanged units have unchanged keys. Entries are written by a background thread that
never delays start or exit. A verified entry that fails to load is deleted and its unit lowered
afresh (M33g replaces M4). Kept from the draft: the build ID, the environment classes and their
archive check, the field-count guards, the private-directory and inode checks, the cap and
eviction, the report file, `ECO_RUN_CACHE*`, the `jit-cache` folder and the test tool.

## Goal

When this plan is done:

- `eco-run --cache-dir=<dir>` keeps one verified file per linked unit in `<dir>`. Before a unit
  is lowered, the engine computes the unit's key and looks it up. A hit hands the stored object and
  facts, as a `LoweredUnit`, to the same `linkAndPublish` a fresh object takes (M33f); a miss
  lowers the unit and, after it linked, queues it for storing. Lookups happen up front for the data
  unit, the start-up units (those of `__eco_init_globals` and `eco_main`) and the pinned units (05
  Design 2), on a unit's first call for the rest (contract 3.2), and in every speculative job of 06
  before it lowers; under `--eager` all lookups happen up front.
- The key of an entry covers the unit's content (a BLAKE3 digest of the unit module as it is handed
  to translation, Design 2; it includes the hidden visibility of the unit's declarations) and every
  input that changes its object: every field of `ObjectLoweringOptions` and `UnitRequest` (level,
  object flavour CGEN_103, the unit cap `ECO_JIT_UNIT_MAX_OPS`, module name, owned functions;
  guarded by field counts), the code generation options, the linker and inline-TLS flavour (11 and
  12, if GO) with the TLS offsets, the target triple, CPU and features, every `ECO_*` variable not
  classified run-only, the files such variables name, the build ID of `eco-run` and of its shared
  libraries, and the LLVM version. Run-only settings (`--eager`, `--jit-threads`, `--speculate`,
  `ECO_RUN_SPECULATE`, `ECO_RUN_UNIT_LOG`) are not keyed: they never change an object.
- A unit is stored only after it linked. A unit that speculation lowered but nobody called is
  never stored (Design 1).
- An edit to a program reuses every unit whose content it does not change. A one-line edit of an
  `Int` literal in one function makes exactly one code unit miss at -O0 (test `edit-reuse`, run
  with `--speculate=off`; with speculation on, units nobody calls also miss, harmlessly).
- Writing never delays the guest's start or the process exit. Writes run on one detached thread;
  at exit, pending writes are dropped, not awaited. A dropped or interrupted write leaves either
  nothing or a temporary file that a later run removes, never a partial entry.
- No cache problem changes what the program does or its exit status: not corruption, permissions,
  a full disk, `RLIMIT_FSIZE`, a race, a network file system or a crash of another `eco-run`. Each
  is a miss, or turns the cache off. A verified entry whose object fails the pre-link check or the
  link is deleted and its unit lowered afresh (M33g); only if the fresh object also fails does the
  run end with 125 (M33g's general rule, owned by 05).
- The cache is linker-neutral (M21): it hands a `LoweredUnit` (object bytes and facts) to 05's
  `linkAndPublish`, which works on RuntimeDyld (05) and JITLink (11, if GO).

**Non-goals.**

- Skipping parse, verification and the whole-program MLIR pipeline. They stay up front on every run
  (contract 1, answer 1): about 0.85 s + 3.0 s for the compiler (M32's figures). A warm start skips
  only LLVM work. Caching the pipeline's output is a possible later plan (open question 3).
- Stable symbol names across edits. Today's front end numbers specializations, lambdas and string
  literals in discovery order (Current state 3); an edit that adds or removes one renames later
  ones, and the units that name them miss. Fixing the numbering is a front-end plan (open
  question 2).
- Speculative lowering itself: 06 owns it (M34 U9). This plan only makes a speculative job look
  the cache up first and commit after the link (Design 1). The optional *seeding* of 06's queue
  from the last run, or *preload* of cached units before `main` (Design 10.3), is built only if
  step 9's estimate says it pays, and at most one of the two.
- A shared, per-user or default cache directory (M9). Sharing objects with `eco make`.
- Windows: the cache is off there (not designed or verified for it; M31 U2 enables `eco run` on
  Windows, unverified, and that does not change this).

## Depends on / provides

### Uses

| from | interface | used for |
|---|---|---|
| contract 3 (05) | the lazy engine: the LLVM-dialect module alive and read-only for the run (3.1.1); the unit plan and program index (3.1.2, 3.3, M33h); the stub block and data unit made up front (3.1.3, M33i); the start-up units lowered before `runProgram` (3.1.4); the resolver, compile threads and publish order (3.2, 3.5, M33d-f); `ECO_JIT_UNIT_MAX_OPS`, `ECO_JIT_EAGER`, `--eager`, `--jit-threads` (3.8); CGEN_106 `JitLazyUnits`, HEAP_102 `JitLazyResolve`, CGEN_103 `ObjectFlavour` | where lookups and stores happen; what a unit's object depends on |
| 05 (final names, table below) | the engine, its options, the three stages of making a unit's code, the unit log | the hook points of Design 1 |
| 06 | speculative jobs (`LowerReason::Speculative`, `currentLoweringReason()`), `UnitState::Held` and the engine's `HeldUnit` (a `LoweredUnit` plus buffered diagnostics, kept until the first call links it), `LazyEngine::produceHeld` (stages 1-2 of a speculative job: the lookup's place) and `LazyEngine::publishHeld` (stage 3 of a held unit on the demand thread: the store's place), `LazyEngine::seedSpeculation(units)` (for seeding, Design 10.3), the `cancel` parameter of `lowerUnitModule` and `eco::LoweringCancelled`, the unit log's `spec` column and `spec` rows; `--speculate`, `ECO_RUN_SPECULATE`, `EcoRunner::Options::speculate` (run-only) | the speculative lookup (Design 1); seeding; the E2E cases with speculation |
| 07 | `eco-run`'s driver and command line: `--cache-dir=<dir>`, `--no-cache` (the later wins), `--verbose`, `--report-lowering` (index 3.2, contract 3.8); the exit-time lowering report (contract 4, row 07); the input read once into private memory and `--delete-input` (M5); the test script `test/eco-run/run-eco-run-tests.sh` (target `run-eco-run-tests`) and its inputs `HelloRun.mlir`, `ArgsRun.mlir` (Stage 1) and `test/eco-run/mlir/exit_code.mlir` (exit status 37) | configuration, inputs of the tests |
| 09 | `eco run` passes `--cache-dir=<stuff>/jit-cache`, or `--no-cache` under `eco run --no-cache` (M9); `test/scripts/check-eco-run-cli.sh` (target `run-eco-run-cli-tests`) | step 8 |
| 10 | harness children get no `--cache-dir` unless forwarded with `ECO_RUN_EXTRA_FLAGS` (M30); the `-- RLIMIT-FSIZE:` test directive must keep working | acceptance, the SIGXFSZ rule |
| 01 | the start-up harness (pre-round names: `local-dev/bench-run-history/bin/startup.py --engines=eco-run --eco-run-flags=...`, `peak.sh --cache`, `compare.py startup`), its refusal of `ECO_RUN_*` in the session, and the lazy metrics of the rewrite (time to `main`, time to exit, units lowered, lazy pause count and total) | step 9 |
| 03 | the missing-symbol pre-check over the up-front module's external declarations (contract 4, row 03) | a missing kernel is still reported before `main` on a warm start |
| 11 (if GO) | `eco::jit::selectJITLinker(std::optional<JITLinkerKind>)` in `runtime/src/jit/EcoJITLink.h`, `ECO_JIT_LINKER` | the `jit-linker` key line |
| 12 (if GO) | `eco::jit::decideHostTls(const EcoJITOptions &, std::string *)` returning `std::optional<HostTlsOffsets>`, `HostTlsOffsets { bumpState, rootSp }` in `runtime/src/jit/EcoJitTls.h`; the lowering field `jitInlineTls`; `ECO_JIT_TLS` | the `inline-tls` and `inline-tls-offsets` key lines |
| 08 | bound A2 on a compiler-sized run | step 9 |

**Names from 05 and 06 (final).** 05's plan fixes these names (its Design 3, 4, 5, 9, 12 and 18;
"Contract changes" items 11 and 12). Step 6.0 checks them against the landed code; if a landed
name differs, it maps the role and records the mapping in "Notes"; nothing else in the plan
depends on the spelling.

| role | name (owner) | what 13 needs of it |
|---|---|---|
| the engine | `eco::jit::LazyEngine` (05, `runtime/src/jit/EcoLazyEngine.{h,cpp}`) | the calls of Design 1 |
| its options | `eco::jit::LazyEngineOptions::unitCache` (`UnitObjectCache *`, null: no cache), filled from `eco::jit::LoadOptions::unitCache` (05, `EcoProgramLoader.h`) | the seam (exists in 05; step 6.1 checks it) |
| the lowering options of a run | `eco::ObjectLoweringOptions { unsigned optLevel; ObjectFlavour flavour; unsigned unitMaxOps; bool verbose; }` (05, `runtime/src/codegen/EcoObjectLowering.h`; 12 adds `jitInlineTls`) | field-counted into the key (Design 4.2) |
| a unit and its members | unit id `uint32_t u`; `eco::UnitPlan::units[u].members` (function indices, `members[0]` the head); `UnitPlan::index.functions[i].name`; `UnitPlan::index.byName` (05, `runtime/src/codegen/EcoUnitPlan.h`) | members for the pre-link check; the head's public name for reports and the last-run record |
| stage 1 | `LazyEngine::buildUnitModule(uint32_t u) -> llvm::Expected<mlir::OwningOpRef<mlir::ModuleOp>>` (calls `eco::cloneUnitModule` with `UnitModuleSpec::hiddenProgramDecls = true`); `LazyEngine::buildDataUnitModule()` | the module digested (Design 2) |
| stage 2 | `eco::lowerUnitModule(mlir::ModuleOp, const eco::UnitRequest &, const std::atomic<bool> *cancel = nullptr) -> llvm::Expected<eco::LoweredUnit>` (05, `runtime/src/codegen/EcoUnitLowering.{h,cpp}`; 06 adds `cancel`, outside `UnitRequest`, so the key is unchanged) | the lowering a hit skips |
| the request | `eco::UnitRequest { std::string moduleName; std::vector<std::string> owned; ObjectLoweringOptions lowering; }`, `moduleName` = `eco-unit-<head public name>` (data unit `eco-data`) | field-counted into the key (Design 4.3) |
| stage 2's result | `eco::LoweredUnit { std::unique_ptr<llvm::MemoryBuffer> object; std::vector<std::string> bodies; GcLeafPartitionReport gcReport; std::vector<std::string> externalNames; }` | an entry stores the object and the other three fields as *facts* (Design 2) |
| stage 3 | `LazyEngine::linkAndPublish(uint32_t u, LoweredUnit) -> llvm::Error` (Design 9 of 05: per-unit check, `EcoJIT::linkObject` with one `ResourceTracker` removed on failure, stack map section, listeners, ledger, slot stores); the data unit's link in 05 Design 2 step 7 (`linkObject`, listeners, no slots) | the hook after it; relinking after a failed load (Design 8) |
| run options keyed nowhere | `LoadOptions::{jitThreads, eager}`, `ECO_JIT_EAGER`, `--speculate`, `ECO_RUN_SPECULATE`, `ECO_RUN_UNIT_LOG` (05, 06) | excluded from the key (Design 4.5) |
| speculation (06) | `LowerReason { Start, Eager, Demand, Speculative }`, `eco::jit::currentLoweringReason()`; `UnitState::Held`; `struct HeldUnit { LoweredUnit lowered; std::string diagnostics; uint64_t bytes; }` (this plan adds `UnitCacheKey key` and `bool hit`); `llvm::Expected<HeldUnit> LazyEngine::produceHeld(uint32_t unit, const std::atomic<bool> *cancel)`; `llvm::Error LazyEngine::publishHeld(uint32_t unit, HeldUnit held)`; `void LazyEngine::seedSpeculation(std::span<const uint32_t> units)` (forwards to `UnitScheduler::seedSpeculation`); `eco::lowerUnitModule(module, request, const std::atomic<bool> *cancel = nullptr)` (`EcoUnitLowering.h`) | Design 1, 10.3, 11 |

**Order (M34).** 13 lands after 01, 02, 03, 04, 05, 06, 07, 08, 09, 10, 11 (possibly stopped at
its step 0) and 12 (possibly never built). Under M29 it places no requirement on them: every change
it needs in their code is a step here, with the edit (05's engine and lowering, steps 3 and 6;
06's speculative job, step 6; 07's driver, help text and test script, steps 6 and 7; 09's
`Make.elm` and script, step 8). Code that must compile whether 11 and 12 landed uses
`__has_include` and `requires` tests (Design 4.4). 05's revised plan already meets the three
requests of the draft (Contract changes).

### Provides

| thing | name and location |
|---|---|
| the engine's view of the cache | new `runtime/src/jit/EcoUnitCache.h`: `eco::jit::UnitObjectCache` (abstract), `eco::jit::CachedKind { CodeUnit, DataUnit }`, `eco::jit::UnitCacheKey`, `eco::jit::CachedUnit`, `eco::jit::Digest` |
| content digest and facts | new `runtime/src/jit/EcoUnitDigest.{h,cpp}`: `eco::jit::unitContentDigest(mlir::ModuleOp)`, `eco::jit::encodeUnitFacts(const eco::LoweredUnit &)`, `eco::jit::decodeUnitFacts(llvm::StringRef, eco::LoweredUnit &)` |
| key lines of lowering requests | new `runtime/src/jit/EcoUnitLoweringKey.cpp`: `eco::jit::appendObjectLoweringKey`, `eco::jit::appendUnitRequestKey`, `eco::jit::appendCodegenKey` (declared in new `runtime/src/jit/EcoUnitLoweringKey.h`) |
| one source for the run's lowering options | `eco::jit::objectLoweringOptionsFor(const LoadOptions &) -> llvm::Expected<eco::ObjectLoweringOptions>` (05's loader, step 3; `loadProgram` calls it too); `eco::unitCodegenOptions()` (05's `EcoUnitLowering.h`, step 3; `lowerUnitModule` calls it too) |
| engine facts | `eco::jit::EngineKeyFacts`, `eco::jit::engineKeyFacts(const LoadOptions &)` (beside 05's loader) |
| a relinkable failure | `eco::jit::LinkLeftNoTrace` (an `llvm::ErrorInfo`, `EcoLazyEngine.h`, step 6.3): what `linkAndPublish` returns when it failed before anything of the unit stayed linked |
| target identity | `eco::EcoTargetIdentity`, `eco::ecoTargetIdentity(const EcoObjectCodegenOptions & = {})` in `EcoBackend.{h,cpp}` |
| cache library (LLVM Support only: no MLIR, no runtime) | new `runtime/src/jit/EcoRunCache.{h,cpp}`, namespace `eco::run::cache`, static library `EcoRunCache`; the class `eco::run::cache::Cache` implements `UnitObjectCache` |
| environment classes | new `runtime/src/jit/EcoRunCacheEnv.def` |
| build identity | new `runtime/src/jit/EcoRunBuildId.{h,cpp}`: `eco::run::buildId()`, `eco::run::sharedLibraryIds()` |
| CLI meaning | `--cache-dir=<dir>`, `--no-cache` (07's parser, unchanged) |
| environment (all `ECO_RUN_*`, run-only, M23) | `ECO_RUN_CACHE=0` (off), `ECO_RUN_CACHE_MAX_SIZE=<n>[K\|M\|G]` (cap, default 1 GiB), `ECO_RUN_CACHE_REPORT=<file>` (decision log); `ECO_RUN_CACHE_SEED=0\|1` only if step 10 builds seeding, `ECO_RUN_CACHE_PRELOAD=0\|1` only if it builds preload |
| unit log | the `cache` column of 05's `events.csv` (`none`, `hit`, `miss`), on every row kind that lowers, 06's `spec` rows included |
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

   Each partition also reports a `GcLeafPartitionReport`, three name lists `stampedDefs`,
   `allDefs`, `leafDecls` (`EcoBackend.h:192-194`), which `checkCrossPartitionGcLeaf` joins over
   all partitions (`EcoBackend.cpp:650-651`, CGEN_072). 05 keeps that report per unit in
   `LoweredUnit::gcReport` and joins it incrementally (`GcLeafLedger`), so a cached unit must bring
   its report along. `EcoBackendJob` has 14 fields today (`EcoBackend.h:228-296`).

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
   on the mutator thread (`system-kernel/src/eco-system/System/System.cpp:294-296`), so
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

05 makes each unit's code in three stages: `LazyEngine::buildUnitModule` (stage 1),
`eco::lowerUnitModule` (stage 2: translation, the eco backend, code generation) and
`LazyEngine::linkAndPublish` (stage 3, M33f). The cache sits between stages 1 and 2 and after
stage 3 (05's requirement on 13). One function, `produce`, holds the sequence; it runs on a compile
thread for every unit, up front, on a first call and in a speculative job:

```
produce(kind, u, why)                  on a compile thread (M33d); why = currentLoweringReason()
  m        = buildUnitModule(u)        (data unit: buildDataUnitModule())
  request  = UnitRequest{"eco-unit-<head>" | "eco-data", owned names, the run's lowering}
  if cache:
    key    = cache.key(kind, head, why, unitContentDigest(*m),
                       appendUnitRequestKey(request))                         "  cache digest"
    hit    = cache.lookup(key)                                                "  cache lookup"
    if hit:
      lowered = LoweredUnit{hit.object} + decodeUnitFacts(hit.facts)
      if preLinkCheck(lowered, u) fails:                                      "  cache check"
        cache.loadFailed(key, why); hit = none        (Design 8; fall through and lower)
  if not hit:
    lowered = lowerUnitModule(*m, request, cancel)    (stage 2; cancel non-null only in a
                                                       speculative job; errors: 05's and 06's paths;
                                                       LoweringCancelled: nothing held, nothing stored)
  if why == Speculative:                       (all of the above is LazyEngine::produceHeld)
    return HeldUnit{lowered, ..., key, hit}    06 holds it; a later first call resumes at "link"
link:                                          (before main: any compile thread (05); after main:
                                                always the demand thread, thread 0 (06 Design 2);
                                                for a held unit this is LazyEngine::publishHeld,
                                                with the key and hit flag from the HeldUnit)
  copy     = cache and not hit ? {bytes of lowered.object, encodeUnitFacts(lowered)} : none
  err      = linkAndPublish(u, lowered)        (data unit: 05's data-unit link)
  if err is LinkLeftNoTrace and hit:           (Design 8)
    cache.loadFailed(key, err); lowered = lowerUnitModule(buildUnitModule(u), request)
    copy = {...}; err = linkAndPublish(u, lowered)
  else if err and hit: cache.loadFailed(key, err)   (a failure after the link: not retried)
  if err: 05's failure path (M33g: before main, loadProgram's error; after, 125)
  if cache: cache.linked(key, why, copy)     copy empty after a hit; queued for the writer (Design 7)
```

- **The module digested is the module lowered.** `unitContentDigest` prints the very `ModuleOp`
  that `lowerUnitModule` then translates; nothing rebuilds it in between. The module itself comes
  from the one module parsed from the one private read of the input (M5). On the re-lowering after
  a failed load the module is built again by `buildUnitModule`, which is deterministic (M33h).
- **When lookups happen.** Up front (before `runProgram`), on the compile threads in parallel: the
  data unit, then the start-up units (`__eco_init_globals`, `eco_main`) and the pinned units
  (05 Design 2 step 7). On the first call to any member of another unit, on the compile thread that
  takes the demand (contract 3.2). In every speculative job of 06, before it would lower. Under
  `--eager` (or `ECO_JIT_EAGER=1`, or a platform of M33c) every unit is produced up front, each
  with its lookup. The stub block has no entry: 05 writes it as bytes each run (M35j).
- **Speculation (06).** A speculative job calls `LazyEngine::produceHeld(u, cancel)`, which runs
  `produce` up to the `HeldUnit` line: `buildUnitModule`, then the lookup (`why = Speculative`),
  then `lowerUnitModule` only on a miss. A hit (after its facts and the pre-link check passed)
  becomes a `HeldUnit` without lowering; a miss is lowered and held. The `HeldUnit` carries the
  `UnitCacheKey` computed at lookup time and the hit flag (fields this plan adds to 06's struct).
  06 links a held unit only on its first call, while the mutator is parked: the demand thread
  (thread 0) runs a `Publish` item, and `LazyEngine::publishHeld(u, held)` resumes the sequence at
  `link` with that key. A demand that joined a running speculative job waits for it and the link
  still happens on thread 0; no speculative thread ever links (06 Design 2, 3). The `cache` column
  of the speculative job's `spec` row says `hit` or `miss`. A speculative job whose lowering fails
  (an error, or an LLVM fatal error absorbed by 06) holds nothing and stores nothing; the unit is
  produced again on its first call (06 Design 8), with its own lookup.
- **Committed only after the unit linked.** `cache.linked` is called only after `linkAndPublish`
  returned success: the object is relocated, its stack map section added, its unwind data
  registered, its tooling events delivered and its slots written (M33f). The writer stores the
  entry later; the guest never waits for it. **A unit that speculation lowered and that is never
  called is never stored.** Reasons, from 06's text (Design 2 and 14) and this plan's: (1) the link
  is the only full check of an object (relocations, 03's per-unit check, the GC-leaf ledger), and
  storing only linked objects keeps the cache free of entries that would fail later as load
  failures; (2) the cache holds what runs call, so speculation's waste (06's "speculative units
  unused", which under `--speculate=plan` can be most of the program) does not take disk space,
  writer time or eviction slots from the units runs need; (3) the copy of a held object for the
  writer would otherwise be made on a speculative thread for every speculated unit and kept with
  it, doubling the held memory that 06 bounds at 256 MiB. The price: the next run lowers those
  units again if speculation picks them again, on idle threads, off the critical path. Seeding
  (Design 10.3) does not change this: it looks up stored entries only.
- **The copy for the writer** is taken just before `linkAndPublish` consumes the object, on the
  thread that links (after `main`, thread 0; for a held unit inside `publishHeld`), while the
  mutator is parked: `getMemBufferCopy` of a few KiB (about a
  microsecond) plus `encodeUnitFacts`. For a held unit this is at its first call, not when it was
  lowered.
- **Nothing on the Elm heap** (M33e). Every cache call allocates with `malloc` and does file I/O;
  none touches the Elm heap or reaches a safepoint. The mutator stays parked in the resolver
  during a lookup exactly as during a lowering. No cache call made on a compile thread waits for
  the writer (Design 7), so 06's exit wait (stop speculation before `exit`) grows by at most one
  lookup (a few hundred microseconds on a cold page cache).
- **Hosts without a cache.** `EcoRunner` (the JIT E2E suite), `stress-test` and `ecoc -emit=jit`
  share 05's engine and pass no cache (`LoadOptions::unitCache == nullptr`), so they are
  unchanged.

### 2. What an entry holds, and what "the unit's content" is

Two kinds of entry, one file each (Design 5):

| kind | object | content digest |
|---|---|---|
| code unit | the object `lowerUnitModule` makes from a unit module (one per unit, M33h; the start-up and pinned units included) | `unitContentDigest(unit module)` |
| data unit | the object of the data unit module (M33i) | `unitContentDigest(data unit module)` |

The stub block is not cached (M35j): 05 writes it as bytes, with no MC, object or relocation, in
about 35 ms for 60,000 functions (05 Design 7), less than a lookup of a few thousand entries would
save.

**What an entry holds besides the object: the unit's facts.** `linkAndPublish` takes a whole
`LoweredUnit`, not only its object: the body names (to write the slots), the GC-leaf report (for
05's `GcLeafLedger`, the incremental form of CGEN_072's join) and the external names (for 03's
per-unit check). The report and the external names are computed on the final LLVM module inside
`lowerUnitModule` and cannot be read back from the object (the object lists libcalls the IR does
not have, and no gc-leaf stamp). So an entry stores them: `encodeUnitFacts` writes the three
fields as text, `decodeUnitFacts` reads them back with every bound checked, and the entry's digest
covers them (Design 5.1). Format, every name escaped as in 4.1:

```
eco-unit-facts=1
bodies=<n>
<n lines: __eco_body.<member>, member order>
stamped-defs=<n>
<n lines>
all-defs=<n>
<n lines>
leaf-decls=<n>
<n lines>
external-names=<n>
<n lines>
```

A hit therefore feeds the ledger and 03's check exactly as a fresh lowering would, and a unit
whose facts fail to decode is a rejected entry (Design 8).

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
   of two cold runs, and of `--jit-threads=1` against `--jit-threads=8`, with `--speculate=off` so
   that the set of units looked up is the program's own);
3. the unit plan is the same (M33h: computed from the module alone, in a fixed order);
4. extraction keeps the source order (Current state 2; 05 reuses EcoSplit's building);
5. the generic printer is deterministic: SSA names are positional, attribute aliases and
   `distinct[N]` ids are numbered in print order, and nothing depends on addresses;
6. the module name is `eco-unit-<head public name>` (`eco-data` for the data unit), a function of
   the plan (05 Design 5), so the objects of one unit are the same bytes in every run.

Speculation does not change any of this: it changes when a unit is produced, not what (CGEN_106:
units and their objects do not depend on whether a unit is lowered on demand or ahead of it).

A failure of any of these only causes misses: the key is a function of what is lowered, so a
nondeterministic input can never produce a wrong hit.

**Stable across edits that do not touch the unit.** A unit's digest changes exactly when one of
these changes (Current state 2): a member's body or attributes; the signature or attributes of a
symbol a member or import copy names (for example a callee becoming GC-free); the body of an
import copy (only above -O0); a module attribute or flag (`eco-list-chunks` is whole-program); a
solo-callee stamp; the order of these operations in the source module; the visibility of a
declaration. Through the front end's
numbering (Current state 3), an edit that adds or removes a specialization, lambda or non-empty
string literal also renames the later ones, and so touches every unit that defines or names them.
An edit that changes no name (an `Int` or `Float` literal in a body, an operator, a condition, a
string literal's text without making it empty) touches only the units holding the changed body. A
string literal of another length also changes the global's declared type in the units that use it.

**Edit reuse (open decision 11 of the index, answered).** Unchanged units are reused with no
mechanism of their own: their keys are unchanged. Specified by the E2E case `edit-reuse` (one
`Int` literal edited: at -O0 exactly one code-unit miss, the data unit hits, every other unit
hits; run with `--speculate=off`), and measured on the compiler in step 9.4 for three edit kinds.

**The hidden-declaration flavour is in the content.** Lazy units and the data unit declare program
symbols with hidden visibility (05 Design 5; AOT keeps Default, M34). `buildUnitModule` sets it in
stage 1 (`UnitModuleSpec::hiddenProgramDecls = true`, applied by `cloneUnitModule`), so it is part
of the module the digest prints; the generic printer writes an `llvm.func` declaration's
visibility (digest test `HiddenDeclChanges`). `UnitModuleSpec` is not an argument of
`lowerUnitModule`, so it needs no request line. Should a later change move the flavour into stage
2, it must arrive through a field of `UnitRequest` or `ObjectLoweringOptions` (keyed, field-counted)
or be unconditional code (covered by the build ID).

### 3. Identity of `eco-run` (kept from the draft)

A cached object is valid only against the exact lowering, runtime, kernels and LLVM it was made
with, all linked into `eco-run` (statically in the release, partly through shared libraries in
glibc dev builds).

- `eco::run::buildId()`: the main program's build ID.
  - Linux (glibc and static musl): `eco-run` is linked with `LINKER:--build-id=sha1`; the ID is the
    `NT_GNU_BUILD_ID` descriptor of the first object `dl_iterate_phdr` reports.
  - macOS: `LC_UUID` of `_dyld_get_image_header(0)`. UNVERIFIED (no Mac; 15's macOS smoke test).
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
<appendObjectLoweringKey lines>                    Design 4.2: optLevel, flavour, unitMaxOps
<appendCodegenKey lines>                           Design 4.2: codegen.dwarfUnwindAlways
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
kind=<code | data>
content=<content digest hex>
<appendUnitRequestKey lines>                       Design 4.3
```

The entry key names the file (Design 5) and is stored in its header. The engine key text is stored
once per program in the last-run record (Design 10.1), which the "settings changed" explanation
uses; entries do not repeat it (it is 2-4 KB, and a program has tens of thousands of entries).

#### 4.2 The lowering options, field by field

`eco::jit::appendObjectLoweringKey(const eco::ObjectLoweringOptions &, std::string &out) -> bool`
appends one line per field, in declaration order, by these rules:

- `<field>=<value>`: an integer in decimal; a `bool` as `0` or `1`; an enum as its enumerator's
  name (a `switch` with no `default`, so a new enumerator is a compile error under `-Werror=switch`
  where the build has it, and a `"?"` line otherwise); a string escaped as in 4.1; a nested struct
  as `<field>.<inner>=...` lines by the same rule;
- a field that only observes the run (a statistics pointer, `verbose`) is not keyed; each such
  field is named in a comment with the reason;
- a field that asks for a side output (an RS4GC dump path, as in `EcoBackendJob`,
  `EcoBackend.h:245-249`): when it is set, the function returns `false` and the cache is off for
  the run (`side output requested`).

05's `ObjectLoweringOptions` today: `optLevel` (keyed), `flavour` (keyed: `Linker` or `Jit`,
CGEN_103), `unitMaxOps` (keyed: the effective cap after `eco::unitMaxOpsFromEnvironment()`, the
default included), `verbose` (not keyed: it only prints); 12 adds `jitInlineTls` (keyed).

**The unit cap.** `ECO_JIT_UNIT_MAX_OPS` changes which unit modules exist, so it reaches every
entry through the content digest already; and given one unit module, the object does not depend on
the cap (CGEN_106: "a unit's object depends only on its unit module and the lowering options").
It is keyed anyway, three times over, as 05 asks: the `unitMaxOps` line, the `env:` line of the
variable when it is set (4.5), and the content. The canonical one-function-per-unit value is 0
(M35d); 1 gives the same plan and therefore the same content digests, but another `unitMaxOps`
line, so the two settings do not share entries (a miss, never a wrong hit).

`eco::jit::appendCodegenKey(const eco::EcoObjectCodegenOptions &, std::string &out)` appends
`codegen.dwarfUnwindAlways=<0|1>` by the same rules. The value is `eco::unitCodegenOptions()`
(step 3: 05's inline `{dwarfUnwindAlways = Apple}` in `lowerUnitModule` becomes this function, so
the key and the lowering read one source).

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
template <class O> consteval bool hasJitInlineTls() {          // sub-plan 12's field, if it landed
    return requires(const O &o) { o.jitInlineTls; };
}
template <class J> consteval bool hasCancel() {                // sub-plan 06's field
    return requires(const J &j) { j.cancel; };
}
} // namespace
// A new field: key it (or name it as not keyed, with the reason), then raise the count. The
// counts are those of 05's structs as step 3 finds them in the tree.
constexpr std::size_t kObjectLoweringOptionsFields = 4;   // optLevel, flavour, unitMaxOps, verbose
constexpr std::size_t kUnitRequestFields = 3;             // moduleName, owned, lowering
constexpr std::size_t kCodegenOptionsFields = 1;          // dwarfUnwindAlways
constexpr std::size_t kBackendJobFields = 17;             // 14 today + 05's inlineTls, objectBuffer, lazyUnit
static_assert(fieldCount<eco::ObjectLoweringOptions>() ==
                  kObjectLoweringOptionsFields + (hasJitInlineTls<eco::ObjectLoweringOptions>() ? 1 : 0),
              "ObjectLoweringOptions: classify the new field for the eco-run cache key");
static_assert(fieldCount<eco::UnitRequest>() == kUnitRequestFields,
              "UnitRequest: classify the new field for the eco-run cache key");
static_assert(fieldCount<eco::EcoObjectCodegenOptions>() == kCodegenOptionsFields,
              "EcoObjectCodegenOptions: classify the new field for the eco-run cache key");
static_assert(fieldCount<eco::EcoBackendJob>() ==
                  kBackendJobFields + (hasCancel<eco::EcoBackendJob>() ? 1 : 0),
              "EcoBackendJob: classify the new field for the eco-run cache key");
```

`EcoBackendJob` is counted too because `lowerUnitModule` fills every field itself (05 Design 5's
table), so a new field is a new way for the object to change. Its fields, classified: `kind`,
`needsFramePointerAttr`, `splitCodegen`, `splitEligible`, `capClosedWorld`, `parallelOpt`,
`rs4gcAfterOpt` are constants of `lowerUnitModule` (covered by the build ID); `optLevel` comes
from the keyed `optLevel`; `inlineTls` from the keyed `jitInlineTls` (false until 12);
`preRS4GCDumpPath`, `postRS4GCDumpPath` are side outputs (empty in units); `tm` is keyed through
the `triple`/`cpu`/`features` lines and `appendCodegenKey`; `objectFilePath` and `objectBuffer`
are outputs; `stats` observes; `partition` is derived from `UnitRequest::owned` (exports = all
owned, `exportsLate` empty) and its outputs are not keyed; `lazyUnit` is derived from
`UnitRequest::owned` and its `bodies` are outputs; 06's `cancel` only stops a job, and a cancelled
job produces no object, so nothing is stored.

#### 4.3 The per-unit request

`eco::jit::appendUnitRequestKey(const eco::UnitRequest &, std::string &out)` serializes, by the
rules of 4.2, every argument of `lowerUnitModule` other than the module:
`moduleName=<eco-unit-<head> | eco-data>`, `owned=<public names in member order, joined by
\x1f>` (member order, not sorted: it is the order of the `bodies` list and of the slot stores),
and the nested `lowering.<field>=...` lines of `appendObjectLoweringKey`. The lowering lines are
the same in every entry of a run (the engine passes one `ObjectLoweringOptions`) and also in the
engine key; repeating them per entry costs a few dozen bytes of hashing and keeps the entry key a
function of every argument. The module name is deterministic (05 Design 5, R3 of the draft), so it
costs no reuse.

#### 4.4 Engine facts and the TLS offsets

`eco::jit::engineKeyFacts(const LoadOptions &) -> llvm::Expected<EngineKeyFacts>` returns what
the engine that `loadProgram` makes from these options does to linking (05's `LoadOptions::engine`
is the `EcoJITOptions` the engine is created with; 11 adds its `linker` field there):

```cpp
struct EngineKeyFacts {
    std::string linker = "rtdyld";            // "rtdyld" | "jitlink"
    bool inlineTls = false;
    int64_t tlsBumpState = 0, tlsRootSp = 0;  // meaningful only when inlineTls
};
```

- Linker: if `EcoJITLink.h` exists (11 GO), `selectJITLinker(options.engine.linker)`, the call
  the engine makes; otherwise `"rtdyld"`. An error (a bad `ECO_JIT_LINKER`) turns the cache off with its text;
  the engine then reports the same error itself, so the cache changes nothing.
- Inline TLS: if `EcoJitTls.h` exists (12 GO), `decideHostTls(options.engine, nullptr)`; a value
  sets `inlineTls` and the two offsets. 12 resolves the offsets at link time through absolute
  symbols, so its objects do not contain them; the offsets are keyed anyway (Julia's lesson,
  Design 12): should a later change bake them into code, the key already covers them. They are
  link-time constants of `eco-run`, so in practice they change only with the build ID.
- `#if __has_include(...)` guards both, so the file compiles whichever of 11 and 12 landed. The
  lowering field `jitInlineTls` is also keyed through 4.2 when 12 added it.

#### 4.5 Environment classes (kept from the draft; one change)

The command-line options of `eco-run` that never change an object are not key inputs at all:
`--eager`, `--jit-threads`, `--speculate` (06), `--program-name`, `--ready-file`, `--verbose`,
`--report-lowering`, `--delete-input`, `--cache-dir`, `--no-cache`. Each changes when or whether a
unit is produced, never its object (CGEN_106). Only `-O<n>` changes objects, through
`ObjectLoweringOptions::optLevel`.

Every variable whose name starts with `ECO_` falls in exactly one class; the table is
`EcoRunCacheEnv.def`.

| class | rule | members |
|---|---|---|
| run-only | ignored | prefix `ECO_RUN_` (M23); exact `ECO_RUN` (index 3.4); prefixes `ECO_GC_`, `ECO_HEAP_`, `ECO_NURSERY_`, `ECO_TENURE_` (heap configuration, HEAP_082); prefixes `ECO_E2E_`, `ECO_AOT_` (harnesses); exact `ECO_HOME`, `ECO_BOX_CENSUS_OUT`, `ECO_CTOR_CENSUS_OUT`, `ECO_ALLOC_CENSUS`, `ECO_PERSITE_ZERO` (runtime outputs), `ECO_RUNNER_FLAGS` (05: `EcoRunner`'s and `ecoc`'s, M30), **`ECO_JIT_EAGER`** (new: contract 3.8 rules it run-only; units are the same in both modes). The `ECO_RUN_` prefix covers 06's `ECO_RUN_SPECULATE` and 05's `ECO_RUN_UNIT_LOG` and `ECO_RUN_CODE_SLAB_MB` |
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
and `loader` (05's engine library and `EcoRunDriver`). Rules:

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
        12  u32   kind              1 code unit, 2 data unit
        16  u8    key[32]           the entry key (Design 4.1)
        48  u64   objectSize        >= 1
        56  u64   factsSize         >= 1 (encodeUnitFacts, Design 2)
        64  u8    payloadDigest[32] BLAKE3 of the object bytes followed by the facts bytes
        96  u8    headerDigest[32]  BLAKE3 of bytes 0..95
       128  u8    object[objectSize]
128 + objectSize  u8  facts[factsSize]
the file ends exactly at 128 + objectSize + factsSize
```

Every byte is covered: bytes 0-95 by `headerDigest`, `headerDigest` by the equality check, the
object and the facts by `payloadDigest`. No key text is stored (Design 4.1). The object needs no
alignment in the file: it is read into its own heap buffer (Design 5.3). The cache library treats
the facts as opaque bytes; only the engine side decodes them (`decodeUnitFacts`, Design 8).

#### 5.2 Path

`<D>/v1/<build-id hex>/<k0k1>/<key hex>.o`, where `k0k1` are the first two hex digits of the key
(256 shard directories). The build-ID level lets one eviction rule drop the whole tree of an old
binary (Design 9).

#### 5.3 Lookup and verification

Any failure is a *rejected* miss unless marked otherwise.

1. `open(path, O_RDONLY | O_NOFOLLOW | O_CLOEXEC)`: `ENOENT` is `Absent`; `ELOOP` (a symlink) is
   `Rejected`; any other error is `IoError` and leaves the file alone.
2. `fstat`: a regular file, owned by `geteuid()`, `(st_mode & 022) == 0`, size from 130 bytes up to
   the cap.
3. `pread` 128 bytes: magic, version, kind equal to the looked-up kind, `headerDigest`, `key` equal
   to the looked-up key, `128 + objectSize + factsSize == st_size` (computed without overflow).
   Every field is bounds-checked before use.
4. `pread` the object into a new `WritableMemoryBuffer` of `objectSize` bytes (heap, aligned to at
   least 16 bytes) and the facts into a `std::string`; compare BLAKE3 of the two, in that order,
   with `payloadDigest`.
5. On success: if `st_mtime` is older than 24 hours, queue a `Touch` job (Design 7) to refresh the
   LRU clock; record the key as used in this run (Design 9). Close; return both, owned
   (`CachedUnit`).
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
`engineKeyFacts` fails; `objectLoweringOptionsFor` fails or `appendObjectLoweringKey` refuses
(`side output requested`); `ecoTargetIdentity` is empty; the directory is not private; the
directory is on a network file system (below). The reason is printed under `--verbose` and logged
to the report file.

**Location** (kept): `eco run` passes `<stuff dir>/jit-cache` (09); dev and optimized mode and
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
| `RLIMIT_FSIZE` below an entry's size (10's `-- RLIMIT-FSIZE:` test) | the writer thread blocks `SIGXFSZ` for itself only, so its write fails with `EFBIG` (`store-failed`) while the guest's own writes keep the default action (Current state 13). No process-wide signal action is ever changed. |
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
| `Store{kind, key, head, object, facts}` | `Cache::linked` after a miss | Design 7.1 |
| `Touch{path}` | `Cache::lookup` on a hit older than 24 h | `utimensat(AT_FDCWD, path, nullptr, AT_SYMLINK_NOFOLLOW)` |
| `Linked{kind, key, head}` | `Cache::linked`, hit or miss | appends a line to the last-run record in memory (Design 10.1) |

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

**Compile threads never wait for the writer.** `linked` and `lookup` take the writer's mutex only
to push a job (a few hundred nanoseconds); the writer releases it before any file I/O. So neither
the mutator's pause nor 06's exit wait (stopping speculative jobs before `exit`) depends on the
disk.

**What the writer may touch.** Only its own heap state, the object buffers it owns, POSIX calls,
`llvm::BLAKE3` (no static state), and `snprintf` into local buffers. No `llvm::errs()`, no
`LoweringStats`, no LLVM file-system helpers (some keep static state), no `std::string` with static
storage. A comment at the top of the writer code states this rule.

#### 7.1 Storing one entry

1. If `exiting`, drop the job (`dropped` counter).
2. BLAKE3 of the object followed by the facts; build the 128-byte header.
3. `open(<D>/v1/tmp/<pid>-<16 hex from getrandom>.tmp, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC |
   O_NOFOLLOW, 0600)`; `fchmod(fd, 0600)`; write the header, the object and the facts (loop over
   short writes and `EINTR`); `close`.
4. `mkdir(<D>/v1/<build-id>/<k0k1>, 0700)` (`EEXIST` is fine), then `rename` the temp file to the
   entry's path. Record the key as used in this run.
5. Any failure: `unlink` the temp file, count `store-failed`, log `store-failed <errno text>`.

### 8. A cached object that fails to load (M33g)

**Pre-link check.** Right after a lookup hit, on the thread that looked it up (a demand, start-up,
eager or speculative job), the engine side (`Cache` is MLIR-free and does not know symbols)
checks the entry:

1. `decodeUnitFacts(facts, lowered)` succeeds (every count and name within the facts' bytes);
2. for a code unit, `lowered.bodies` equals `__eco_body.<member>` for the unit's members in member
   order; for the data unit, `bodies` is empty;
3. `llvm::object::ObjectFile::createObjectFile(object->getMemBufferRef())` parses, and the object
   defines (non-undefined, global) every name of `bodies`; for the data unit, every global the
   frozen module defines (an `llvm.mlir.global` with an initialiser or region, the names 05's
   per-unit check treats as program-defined, 05 Design 5).

This costs one parse (which the linker does anyway) and catches an entry that is a valid object of
the wrong unit, which only a key bug could produce. A failure is handled at once, on that thread:
`cache.loadFailed`, then the unit is lowered afresh (Design 1); a speculative job then holds the
fresh object.

**A link that fails.** 05's `linkAndPublish` runs 03's per-unit check, then `EcoJIT::linkObject`,
which removes its `ResourceTracker` on any failure (05 Design 9 step 2: the object's symbols are no
longer defined, so the same unit can be linked again; the slab bytes are lost), then the GC-leaf
ledger and the initialisers. A failure of the first two leaves no trace of the unit; a later one
leaves the object linked (unreachable: its slots never change), so a second link of the same unit
would fail with a duplicate definition. Step 6.3 makes `linkAndPublish` say which: it wraps the
errors of 03's per-unit check and of `linkObject` in `eco::jit::LinkLeftNoTrace` (an
`llvm::ErrorInfo` whose `message()` is the inner text, so hosts print the same line), and returns
the ledger's and initialisers' errors as they are.

**On failure** of the pre-link check, or of `linkAndPublish` with `LinkLeftNoTrace`, for a cached
object:

1. `cache.loadFailed(key, reason)`: purge the entry (inode-checked, 5.3 step 6), count it, log
   `load-failed <reason>` to the report file, and under `--verbose` print `eco-run: cache: entry
   <key 12 hex> of <head> failed to load (<reason>); removed`.
2. Lower the unit afresh (`buildUnitModule`, `lowerUnitModule`) and link the fresh object. The
   guest sees nothing. This happens on the thread that was linking: before `main`, a start-up
   compile thread; after `main`, the demand thread (thread 0, the only thread that links after
   `main`, 06 Design 2), while the mutator stays parked. A held object that came from the cache
   and fails to link at its first call (in `publishHeld`) is handled the same way (06's
   requirement on 13).
3. If the fresh object also fails to link, that is 05's lowering-or-link failure: one `eco-run: `
   line and status 125 after `main` (M33g), or `loadProgram`'s error before it.

**Any other `linkAndPublish` error with a cached object** (the ledger: a callee stamped
`gc-leaf-function` whose definition is not, CGEN_072): the facts are the ones the same lowering
would produce, so a fresh object would fail the same way. The entry is purged (`loadFailed`, so a
later run lowers afresh) and the error takes 05's failure path at once. No initialiser can fail on
a hit: the only initialiser the backend emits is the call census's, under `ECO_CALL_CENSUS`
(05 Design 5), which is a bypass variable (4.5), so no cached object has one.

A guarantee to keep in mind: a verified entry holds the bytes this same binary produced for this
key, and lowering is deterministic, so a fresh object usually equals the cached one; step 2 then
fails the same way and the run ends with 125, which is correct (the program cannot be linked) and
costs one extra lowering. Step 6's test `relink-after-failed-load` checks the relink; 05's own
test of the tracker removal is in its Design 9 (the review's spike showed the duplicate definition
without it).

**A verified entry never produces a wrong program.** If the key covers every input of the
lowering (Design 4: content, request, options, codegen options, engine facts, target, environment,
files, build IDs), the cached object and facts are what a lowering of this exact input produced.
Even if code generation were nondeterministic, that object is a correct lowering of the same
input. So a wrong program needs a missing key input; the field-count assertions, the environment
check (4.7) and the `KeyComponent` tests guard against that.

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
4. **Cap.** (As built after the 13 review, K7: steps 1 and 3 run once per run when the writer is
   first idle, stored or not; step 4 scans every build tree, so the cap bounds the directory.)
   Scan this build ID's 256 shards (`readdir` + `fstatat`; about 57 ms per 40,000 entries),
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

### 10. Prefetch, the last-run record, seeding and preload

#### 10.1 The last-run record

`v1/last/<program id>.run`, where the program id is BLAKE3 of the current directory, a newline and
`--program-name` (07; under `eco run` the `.elm` path as typed, M6; the input path is not used
because under `eco run` it holds a pid, M5):

```
eco-run-cache-last=1
engine=<E hex>
key-text-lines=<n>
<the n lines of the engine key text>
<code|data> <entry key hex> <head public name, escaped as in 4.1>   one line per entry linked,
...                                                                 in first-link order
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
the names of the changed fields (`optLevel`, `env:ECO_X`, ...) for the exit summary (Design 11);
environment values are shown, digests are not.

Prefetch reads only; it links nothing and never delays `main`.

#### 10.3 Seeding speculation, or preload (optional; at most one, built only on step 9's estimate)

On a warm run a unit's first call still costs the mutator, unless speculation already holds the
unit: `buildUnitModule`, the digest, the lookup, the check and the link, against the link alone
for a held unit. Speculation (06, on by default) predicts units from the reference graph; the
last-run record knows the units the previous run linked. Two ways to use the record:

- **(a) Seeding** (06's offer to 13, "Requirements on later plans"). Before `markMainStarted`
  (after `loadProgram`'s start-up units), the engine calls
  `unitCache->lastRunHeads(CachedKind::CodeUnit)`, maps each head to this run's unit through
  `plan.index.byName` (skipping heads that no longer exist), and passes the list, in plan order,
  to `LazyEngine::seedSpeculation(units)` (06 Design 3, 4). Speculative threads take seeded units
  first, once each, before the policy's own order, and skip a unit that is not `NotStarted`
  (05's state for "nothing done"); there is no separate queue key or state. Speculative threads
  then look them up in `produceHeld`, hit, and hold them; their first calls only link. Nothing is
  lowered or looked up before `main` (the list is only handed over); the work runs on threads 15 already runs at nice +10; 06's held budget (256 MiB)
  bounds it; a seeded unit whose key misses is lowered like any speculated unit (the run changed).
  Off whenever speculation is off (`--speculate=off`, `--eager`, one compile thread, M33c).
- **(b) Preload** (the draft's): after 3.1.4 and before `runProgram`, the driver maps the record's
  code-unit heads to units and asks the engine to produce each in *preload mode* on the compile
  threads: the sequence of Design 1 up to the lookup; on a hit, check, link and publish; on a
  miss, stop. The mutator has not started, so publishing is ordered as M33f requires. It costs time
  to `main` and links units the run might not call.

Seeding is preferred when both would pay: it costs no time before `main` and links nothing ahead.

**Estimate first (step 9.6),** from one warm compiler run (all hits) at -O0 and one at -O2, each
with speculation at its default, `--report-lowering` and `ECO_RUN_UNIT_LOG`:

- **Seeding.** `G_seed` = the sum over the unit log's `call:` rows with `spec` `none` or `joined`
  of `released_s - request_s - link`, `link` being that unit's link time (`objects.csv`); this is
  the pause seeding could remove if every such unit were held in time. **Build seeding iff
  `G_seed >= 5 %` of that run's time to exit at either level.**
- **Preload** (only if seeding is not built). Read the lazy pause total `P` (05's report), the
  summed `  cache digest` + `  cache lookup` + `  cache check` time `D` of non-speculative lookups
  (the report file's `why` field, Design 11), the summed link and publish time `L` of those units
  and the compile thread count `T`. Estimated gain on time to exit `G = P - (D / T + L)`; estimated
  added time to `main` `A = D / T + L`. **Build preload only if `G >= 5 %` of that run's time to
  exit and `A <= 1.0 s`.**
- Otherwise record the numbers and stop (no code). If one is built, step 10's measured rule
  decides its default.

### 11. Observability

- **`--verbose`**: lines prefixed `eco-run: cache: `.

  ```
  eco-run: cache: build id e35cfd751ee4ce0652f02d0168583ed8d1b03285
  eco-run: cache: off: --no-cache
  eco-run: cache: off: ECO_MLIR_SPLIT_OWNERS is set
  eco-run: cache: off: cache dir /p/eco-stuff/0.2.0/dev/jit-cache is on a network file system
  eco-run: cache: dir /p/eco-stuff/0.2.0/dev/jit-cache, engine key 3fa2c9e1d0b4
  eco-run: cache: entry 7c01d2e3a4b5 of Foo_bar_$_12 failed to load (no symbol __eco_body.Foo_bar_$_12); removed
  eco-run: cache: 812 hits (95 speculative), 3 misses, 3 stored, 0 store failures, 0 not stored at exit, 0 load failures
  eco-run: cache: settings changed since the last run of this program: optLevel, env:ECO_X
  ```

  The build-ID line is printed even when the cache is off. The last two lines are printed at exit
  by 07's exit-time report path (they read atomic counters; nothing waits for the writer). No line
  per unit (a compiler run has tens of thousands).
- **`ECO_RUN_CACHE_REPORT=<file>`**: one tab-separated line per decision,
  `<event>\t<kind>\t<key 64 hex or ->\t<head or ->\t<why>\t<reason>\t<ms>`, each written with
  one `write` on a descriptor opened `O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC`, mode 0600; errors
  ignored. `why` is the lowering reason of the thread (06's `currentLoweringReason()`: `start`,
  `eager`, `demand`, `speculative`), or `-` for events of the driver and the writer. Events:
  `off`, `hit`, `miss` (reasons `absent`, `rejected:<why>`, `io-error`), `linked` (reason `hit` or
  `miss`: the unit linked, written by `Cache::linked`; a store can follow only a `linked miss`),
  `load-failed`, `store`, `store-failed`, `store-skipped`, `evict`, `prefetch` (reason: the count),
  `seed` (reason: the count, only if seeding is built), `exit` (reason: `pending <n>`). Lookup and
  `linked` events are written by the compile threads, store and evict events by the writer, so
  lines of dropped stores are simply absent. A run is *settled* when every `linked` line says
  `hit`: speculative `miss` lines of units nobody called do not count (they are never stored).
- **`--report-lowering`** (M12). Cache work on the compile threads is link-and-load work and is
  recorded under the top-level phase `JIT link + load` with the sub-phases `  cache digest`,
  `  cache lookup` and `  cache check`. The writer's totals are added by `Cache::recordInto(stats)`,
  which 07's exit-time report calls just before `LoweringStats::print`, as one recording each:
  `  cache store (background)` and `  cache evict (background)`. The writer itself never touches
  `LoweringStats` (Current state 8). Speculative jobs record their cache work under the same
  names (`LoweringStats::record` is thread-safe); the share on the mutator's critical path is read
  from the report file's `why` field. Counts (hits, misses, stores) are in the `--verbose` summary
  and the report file.
- **The unit log** (05 Design 18, `ECO_RUN_UNIT_LOG`): the `cache` column of `events.csv` is `none`
  when the cache is off, else `hit` or `miss` for the lowering the row describes (start, eager,
  `call:` and 06's `spec` rows); a hit whose load failed and that was lowered afresh is `miss`. A
  `call:` row of a held unit (`spec` `held`) carries the `cache` value of the speculative job that
  produced it. No column or file is added.

### 12. Julia's lessons

| Julia's problem (commit) | applies here? | how this plan avoids it |
|---|---|---|
| exit hung joining a writer blocked on LMDB's cross-process write lock (`3fe7487bbe`); a livelocked eviction at shutdown hung exit (`6bf4d15f13`); a condition-variable wait at exit after a fatal signal aborted on FreeBSD (`f3828f1f95`) | yes, any background writer can | the writer is detached and never joined; `onExit` only sets a flag and notifies, takes no lock and waits for nothing; there is no cross-process lock; eviction is bounded, runs only when idle and never after `exiting`; pending writes are dropped (Julia now also drops them, `objcache.h:44-45`) |
| start-up stalled behind other processes' write locks: every process opened the cache with a write transaction (`5ce4cd0a32`) | the risk applies to any shared store | there is no lock: `Cache::open` does `statfs`, `stat` and `mkdir` (`EEXIST` is fine); a lookup is `open` + `pread`; nothing waits on another process |
| LMDB's process-shared mutexes do not exclude across pid namespaces, and on network file systems locking fails; the cache refuses both (`06727fa9bc`); QEMU without robust mutexes (`c976f0eb1a`); SysV semaphores leaked or denied (`f3a56bf808`, `2c211c024c`) | the locking part does not: nothing here locks or uses pids for liveness | correctness rests on `rename` atomicity and per-entry digests, which hold in any namespace and on NFS; temp names carry random bits; stale temp files go by age. The cache is still off on network file systems, for speed (Design 6) |
| the key missed `jl_tls_offset`, so code with another process's TLS offset was loaded (`7b72c53f39`) | partly: 12's inline-TLS objects reach two thread-locals | 12 resolves the offsets at link time (no offset in the object); the key holds the flavour and both offsets anyway (Design 4.4), and the build ID covers the binary that defines them |
| the key missed the GC configuration (`918172583d`) | the runtime's compiled-in GC layout: yes; run-time heap settings: no | the build ID covers everything compiled in; heap variables are run-only only because no lowering code reads them, which rule 1 of the archive check (4.7) enforces |
| databases of different targets shared a depot (`e247c1fc47`) | entries of another target must never load | the triple, CPU and features are key lines; the build-ID directory separates binaries; the file format has no target-dependent layout |
| a stale generated hash of the codegen sources froze the key (`9e3e28594b`) | yes for any hand-maintained producer stamp | the producer identity is the linker's build ID of the running binary, computed over its final bytes; nothing generated or hand-listed |
| a damaged database disabled the cache and printed errors on every batch (`082b16df54`) | no shared database exists | a damaged entry is one rejected file, deleted after the inode check; the rest of the cache is unaffected |

### 13. Why one file per entry, not packs

The compiler has 80,545 functions (Current state 3), so a few tens of thousands of units; the
smallest-unit stress leg of 10 (`ECO_JIT_UNIT_MAX_OPS=0`, M35d) makes one per function.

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

- **05's modes.** Lazy and `--eager` produce the same units with the same keys; only the time of
  the lookup differs. A lazy run fills the entries of the units it called; an `--eager` run after it
  hits those and lowers the rest (E2E `eager-and-lazy`).
- **06 (speculation).** Speculative jobs look up first and hold hits (Design 1); entries are
  committed only after a link, so never-called units are never stored; `--speculate` and
  `ECO_RUN_SPECULATE` are not keyed. On a settled cache, a speculative run turns lowering into
  lookups on idle threads and most first calls into link-only pauses. Seeding (Design 10.3) is the
  one optional link between the two plans.
- **11 and 12.** Read through `__has_include` (Design 4.4). Linker-neutral: the cache hands a
  `LoweredUnit` to `linkAndPublish`, which calls `linkObject` on either linker (one object per
  call, 11); any object transform 12 adds (its `GOTTPOFF` rewrite) runs inside the engine's link
  path on hit and miss alike, because entries hold the bytes `lowerUnitModule` returned.
- **14** (tiering, measurement and design only) runs with `--no-cache`. The unit log's `cache`
  column is an existing column's values, which 14's readers ignore. A later tiering series keys
  re-lowered objects by adding a level line to the unit's key (14 Appendix A.10).
- **15** documents the cache from Design 6 and 11; its tooling events come from `linkAndPublish`,
  so cached units get them like fresh ones (05 Design 9 step 4: "after 13, a cached object").
- **08.** The frame walk registers JIT code by address from `linkAndPublish` (08's step), so cached
  units are covered.
- **Dev and optimized mode** have different MLIR, levels and directories.
- **`--delete-input`**: the input is deleted after its one read; the cache never needs it again.

## Implementation steps

Before starting, read `design_docs/invariants.csv` rows CGEN_081, CGEN_103, CGEN_106, HEAP_020,
HEAP_035, HEAP_082, HEAP_102, SYS_007, SYS_008, SYS_009, 06's `JitSpeculativeLowering` row (and
CGEN_104, CGEN_105 if 12 or 11 landed). Prerequisites (M34): 01, 02, 03, 04, 05, 06, 07, 08, 09,
10 are done; 11 and 12 are done or stopped. Record which, and 06's resolved defaults:

```sh
mkdir -p /tmp/eco-run-11
{ ls runtime/src/jit/EcoJITLink.h runtime/src/jit/EcoJitTls.h runtime/src/jit/EcoSpeculation.h 2>&1
  grep -rn 'jitInlineTls' runtime/src/jit runtime/src/codegen | head
  grep -n 'kDefaultSpeculatePolicy\|kDefaultJitThreadsCap' runtime/src/jit/*.h; } 2>&1 | tee /tmp/eco-run-11/worlds.txt
```

Every check runs its command once, `2>&1 | tee` into a file under `/tmp/eco-run-11/`, and the
result is read from that file. Never run two test binaries of the `build` tree at once. "Build T"
means `cmake --build build --target T 2>&1 | tee /tmp/eco-run-11/<step>-build.txt`. A new source
file needs `cmake --preset build` first (sources are listed at configure time).

### Step 0: MLIR determinism of the front end (precondition, go/no-go; kept)

1. In 07's test project (`build/test/eco-run/proj`, present after `run-eco-run-tests` ran once),
   run 07's Stage 1 command for `HelloRun.elm` twice, to `/tmp/eco-run-11/det/a.mlir` and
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

Files: new `runtime/src/jit/EcoRunBuildId.{h,cpp}`; 07's `runtime/src/jit/EcoRun.cmake` and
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
# eco-run's own identity for the object cache (plans/eco-run-jit-13-warm-start-cache.md,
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
`test/scripts/check-run-cache-env-test.sh`; 07's `EcoRun.cmake`; top-level `CMakeLists.txt`.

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
   # The archives check-run-cache-env.py scans (plans/eco-run-jit-13-warm-start-cache.md,
   # Design 4.7): lowering code, and the engine and driver code around it.
   if(TARGET EcoProgramLoader AND TARGET EcoRunDriver)
       file(GENERATE OUTPUT ${CMAKE_BINARY_DIR}/eco-run-cache-archives.txt CONTENT
   "lowering $<TARGET_FILE:EcoPasses>
   lowering $<TARGET_FILE:EcoDialect>
   lowering $<TARGET_FILE:EcoNativeDriverStatic>
   loader $<TARGET_FILE:EcoProgramLoader>
   loader $<TARGET_FILE:EcoRunDriver>
   ")
   endif()
   ```

   `EcoProgramLoader` is the CMake target 05 compiles its loader and engine into (05 "Provides");
   06's `EcoSpeculation.cpp` is in it too. Check with `grep -n 'add_library' runtime/src/codegen/
   CMakeLists.txt runtime/src/jit/*.cmake`; if the engine or 06's code landed in another library,
   add a `loader` line for it.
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
                "eco_run_main.cpp", "EcoRunDriver.cpp",                       # 07 (input MLIR)
                "EcoRunCache.cpp", "EcoRunBuildId.cpp",                       # 11 (the cache)
                "EcoRunLaunch.cpp",                                           # 09, in eco
                "LibcallProbe.cpp"}                                           # 03's probe
   ```

   Run-only means an exact `RUN_ONLY` name or a `RUN_ONLY_PREFIX` match. Rule texts and the error
   line format `check-run-cache-env: <archive or file>: <NAME or count>: <rule>` as in the draft;
   exit 1 on any error; a missing archive or list file is an error ("build eco-run first").
   **Verify first**: the tree has files from 03-05, 07 and 09-12 this text could not scan. For each rule-4 error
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
   # eco-run object cache (plans/eco-run-jit-13-warm-start-cache.md, JITC_002).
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

### Step 3: key inputs in 05's code, the content digest and the facts (no behaviour change)

Files: new `runtime/src/jit/EcoUnitDigest.{h,cpp}`, new `runtime/src/jit/EcoUnitLoweringKey.{h,cpp}`,
new `test/jit/EcoUnitDigestTest.cpp`; `runtime/src/codegen/EcoBackend.{h,cpp}`; 05's
`runtime/src/codegen/EcoUnitLowering.{h,cpp}` and `runtime/src/jit/EcoProgramLoader.{h,cpp}`; the
CMake file that defines `EcoProgramLoader`.

1. **Digest and facts.** `EcoUnitDigest.h`:

   ```cpp
   // Content digests and unit facts of the eco-run object cache's entries
   // (plans/eco-run-jit-13-warm-start-cache.md, Design 2).
   namespace eco::jit {
   using Digest = std::array<uint8_t, 32>;
   // BLAKE3-256 of `module` printed in generic form, locations included, nothing elided, with
   // every printing flag set explicitly (no command-line option changes the text).
   Digest unitContentDigest(mlir::ModuleOp module);
   // The facts of `lowered` other than its object (bodies, gcReport, externalNames), in the text
   // form of Design 2. Deterministic: the same LoweredUnit gives the same bytes.
   std::string encodeUnitFacts(const eco::LoweredUnit &lowered);
   // Fills `lowered.bodies`, `lowered.gcReport` and `lowered.externalNames` from `facts`; leaves
   // `lowered.object` alone. Fails, changing nothing, on any malformed or out-of-bounds field.
   llvm::Error decodeUnitFacts(llvm::StringRef facts, eco::LoweredUnit &lowered);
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

   `encodeUnitFacts` writes the five sections of Design 2 in order, each name escaped by a
   file-static `escapeName` with the rules of Design 4.1 (`EcoRunCache` keeps its own
   `escapeKeyValue`; the two are tested on the same cases). `decodeUnitFacts` parses line by line,
   requires the header
   `eco-unit-facts=1`, each section name in order, each count a decimal of at most 9 digits whose
   lines exist, and no trailing bytes; it unescapes each name.
2. **Lowering key lines.** New `runtime/src/jit/EcoUnitLoweringKey.h`:

   ```cpp
   // Key lines of the eco-run object cache (plans/eco-run-jit-13-warm-start-cache.md, Design 4).
   namespace eco::jit {
   // One "name=value\n" line per field of `options` that changes a unit's object (Design 4.2).
   // Returns false, appending nothing, when `options` asks for a side output.
   bool appendObjectLoweringKey(const eco::ObjectLoweringOptions &options, std::string &out);
   // "codegen.<field>=value\n" per field of `codegen` (Design 4.2).
   void appendCodegenKey(const eco::EcoObjectCodegenOptions &codegen, std::string &out);
   // The lines of every argument of lowerUnitModule other than the module (Design 4.3).
   void appendUnitRequestKey(const eco::UnitRequest &request, std::string &out);
   }
   ```

   `EcoUnitLoweringKey.cpp` defines the three with the field-count assertions of Design 4.2.
   **Verify first:** read the four structs in the tree and set `kObjectLoweringOptionsFields`,
   `kUnitRequestFields`, `kCodegenOptionsFields` and `kBackendJobFields` to their field counts
   (without 12's `jitInlineTls` and 06's `cancel`, which the `requires` tests add); the plan's
   values 4, 3, 1 and 17 are 05's text. A field the plan does not classify is classified here by
   Design 4.2's rules and recorded in "Notes". Add both files to `EcoProgramLoader`.
3. **One source for the options.** In 05's code, two small refactors, behaviour unchanged:
   - `EcoUnitLowering.h`: `eco::EcoObjectCodegenOptions eco::unitCodegenOptions();` returning
     `{.dwarfUnwindAlways = <true on Apple, else false>}`; `lowerUnitModule` calls it where it
     built the options inline (05 Design 5 step 2).
   - `EcoProgramLoader.h`: `llvm::Expected<eco::ObjectLoweringOptions>
     eco::jit::objectLoweringOptionsFor(const LoadOptions &options);` returning `{optLevel,
     ObjectFlavour::Jit, unitMaxOps, verbose}` with `unitMaxOps` from
     `eco::unitMaxOpsFromEnvironment()` (its error passed on); `loadProgram` calls it where it built
     the options inline.
4. **Target identity** (kept). `EcoBackend.h`, after `createEcoTargetMachine`:

   ```cpp
   struct EcoTargetIdentity { std::string triple, cpu, features; };
   // The triple, CPU and feature string of the target machine createEcoTargetMachine makes with
   // `codegen` (plans/eco-run-jit-13-warm-start-cache.md, Design 4.8), on a scratch module.
   // Calls initializeLLVMNativeTarget. All three empty if no target machine can be made.
   EcoTargetIdentity ecoTargetIdentity(const EcoObjectCodegenOptions &codegen = {});
   ```

   `EcoBackend.cpp`: build a scratch `llvm::Module` in a scratch `llvm::LLVMContext`, call
   `createEcoTargetMachine(scratch, 0, codegen)` (05's signature with the codegen options, 05
   step 2), return `{tm->getTargetTriple().str(), tm->getTargetCPU().str(),
   tm->getTargetFeatureString().str()}` or `{}`. The driver passes `eco::unitCodegenOptions()`.
5. **Engine facts.** In `EcoProgramLoader.{h,cpp}`, `EngineKeyFacts` and `engineKeyFacts` of
   Design 4.4:

   ```cpp
   #if __has_include("EcoJITLink.h")   // sub-plan 11 (GO)
   #include "EcoJITLink.h"
   #endif
   #if __has_include("EcoJitTls.h")    // sub-plan 12 (GO)
   #include "EcoJitTls.h"
   #endif

   llvm::Expected<EngineKeyFacts> engineKeyFacts(const LoadOptions &options) {
       // Must equal what the engine decides (sub-plan 13, Design 4.4).
       EngineKeyFacts f;
   #if __has_include("EcoJITLink.h")
       llvm::Expected<JITLinkerKind> kind = selectJITLinker(options.engine.linker);
       if (!kind)
           return kind.takeError();
       if (*kind == JITLinkerKind::JITLink)
           f.linker = "jitlink";
   #endif
   #if __has_include("EcoJitTls.h")
       if (auto off = decideHostTls(options.engine, nullptr)) {
           f.inlineTls = true;
           f.tlsBumpState = off->bumpState;
           f.tlsRootSp = off->rootSp;
       }
   #endif
       return f;
   }
   ```

   **Verify first** (`worlds.txt`): the engine must call exactly these deciding functions. If 11
   left a JITLink branch the engine selects otherwise (contrary to M28), use the engine's own
   expression; if 12's decision is made elsewhere, call that function. The two must agree.
6. **Digest test.** `test/jit/EcoUnitDigestTest.cpp` (executable `eco-unit-digest-test`, target
   `run-eco-unit-digest-test`, both in `EcoRun.cmake`, `EXCLUDE_FROM_ALL`, linking
   `EcoProgramLoader` and MLIR's LLVM dialect and parser libraries as it does): cases in Tests.
   Add `COMMAND ${CMAKE_COMMAND} --build ${CMAKE_BINARY_DIR} --target run-eco-unit-digest-test`
   to step 2's `_eco_run_cache_checks`.

Check: build `eco-run EcoRunner test ecoc eco-unit-digest-test`; `cmake --build build --target
run-eco-unit-digest-test` (all pass); `cmake --build build --target run-eco-run-tests` with the
same totals as before the step; `build/test/test` and `build/test/stress-test` (one at a time) with
the same totals as before.

### Step 4: the cache library

Files: new `runtime/src/jit/EcoUnitCache.h`, new `runtime/src/jit/EcoRunCache.{h,cpp}`;
`EcoRun.cmake`.

```cmake
# The eco-run object cache (plans/eco-run-jit-13-warm-start-cache.md, Design 5-11).
add_library(EcoRunCache STATIC ${_eco_run_dir}/EcoRunCache.cpp)
target_include_directories(EcoRunCache PUBLIC ${_eco_run_dir})
target_link_libraries(EcoRunCache PUBLIC LLVMSupport)
target_compile_features(EcoRunCache PUBLIC cxx_std_20)
```

before `EcoRunDriver`, which gains `target_link_libraries(EcoRunDriver PRIVATE EcoRunCache)`
(`_eco_run_dir`: whatever 07's `EcoRun.cmake` names its directory variable).

**`EcoUnitCache.h`** (LLVM Support types and 06's LLVM-free `EcoJITTypes.h` only; included by
05's engine and by the cache):

```cpp
// The lazy engine's view of the eco-run object cache (plans/eco-run-jit-13-warm-start-cache.md).
// Every call may come from any compile thread at once. None touches the Elm heap, reaches a GC
// safepoint (M33e) or waits for the writer, and none fails the run: a problem is a miss.
namespace eco::jit {
using Digest = std::array<uint8_t, 32>;
enum class CachedKind : uint32_t { CodeUnit = 1, DataUnit = 2 };
struct UnitCacheKey {
    Digest digest;
    CachedKind kind;
    std::string head;          // the unit's head public name; "eco-data" for the data unit
    LowerReason why;           // 06's reason of the job that looked it up (report file only)
};
struct CachedUnit {            // a verified entry, owned by the caller
    std::unique_ptr<llvm::MemoryBuffer> object;
    std::string facts;         // encodeUnitFacts's bytes; decoded by the engine
};

class UnitObjectCache {
public:
    virtual ~UnitObjectCache() = default;
    // The entry key of Design 4.1.
    virtual UnitCacheKey key(CachedKind kind, llvm::StringRef head, LowerReason why,
                             const Digest &content, llvm::StringRef requestLines) = 0;
    // A verified entry, or std::nullopt on a miss.
    virtual std::optional<CachedUnit> lookup(const UnitCacheKey &key) = 0;
    // `key`'s unit linked and was published (M33f). After a miss, `toStore` holds a copy of the
    // object lowerUnitModule returned and its facts; after a hit it is std::nullopt.
    virtual void linked(const UnitCacheKey &key, LowerReason linkedBy,
                        std::optional<CachedUnit> toStore) = 0;
    // The entry `lookup` returned failed the pre-link check or the link: delete it.
    virtual void loadFailed(const UnitCacheKey &key, llvm::StringRef reason) = 0;
    // The heads of the last-run record's entries of `kind`, in first-link order, if its engine
    // key equals this run's; else empty. For seeding or preload (Design 10.3, step 10 only).
    virtual std::vector<std::string> lastRunHeads(CachedKind kind) = 0;
};
}
```

**`EcoRunCache.h`**:

```cpp
namespace eco::run::cache {
inline constexpr uint32_t kLayoutVersion = 1;
inline constexpr size_t kHeaderBytes = 128;

enum class EnvClass { Keyed, RunOnly, Bypass, File };
EnvClass classifyEnv(llvm::StringRef name);                // from EcoRunCacheEnv.def
std::string escapeKeyValue(llvm::StringRef value);
bool privateOk(uid_t owner, mode_t mode, uid_t euid);      // Design 6
bool isNetworkFileSystem(long fType);                      // Design 6, Linux f_type values

struct EngineInputs {                                      // Design 4.1, filled by the driver
    std::string buildId;
    std::vector<std::string> sharedLibraryIds;
    std::string llvmVersion, triple, cpu, features;
    std::string loweringLines;                             // appendObjectLoweringKey
    std::string codegenLines;                              // appendCodegenKey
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
                                               llvm::ArrayRef<uint8_t> object,
                                               llvm::ArrayRef<uint8_t> facts);
struct HeaderFields { eco::jit::CachedKind kind; eco::jit::Digest key; uint64_t objectSize,
                      factsSize; eco::jit::Digest payloadDigest; };
llvm::Expected<HeaderFields> decodeHeader(llvm::ArrayRef<uint8_t> header, uint64_t fileSize);

struct Config {
    bool enabled = false;
    std::string dir;                                       // absolute
    uint64_t maxBytes = 1ull << 30;
    std::string offReason, warning;
};
Config resolveConfig(llvm::StringRef cliCacheDir, bool cliNoCache);

struct Counters { uint64_t hits, speculativeHits, misses, stored, storeFailed, storeSkipped,
                  dropped, loadFailed, evicted; };

class Cache final : public eco::jit::UnitObjectCache {
public:
    // Checks the directory (statfs, ownership, mode), creates v1/{<buildId>,tmp,last} and starts
    // the prefetch thread when a last-run record exists. Null with `whyNot` set when the cache
    // must be off.
    static std::unique_ptr<Cache> open(const Config &cfg, const EngineKey &engine,
                                       llvm::StringRef buildId, llvm::StringRef programName,
                                       std::string &whyNot);
    eco::jit::UnitCacheKey key(eco::jit::CachedKind, llvm::StringRef head, eco::jit::LowerReason,
                               const eco::jit::Digest &, llvm::StringRef) override;
    std::optional<eco::jit::CachedUnit> lookup(const eco::jit::UnitCacheKey &) override;
    void linked(const eco::jit::UnitCacheKey &, eco::jit::LowerReason,
                std::optional<eco::jit::CachedUnit>) override;
    void loadFailed(const eco::jit::UnitCacheKey &, llvm::StringRef reason) override;
    std::vector<std::string> lastRunHeads(eco::jit::CachedKind) override;

    Counters counters() const;                             // atomics; safe at exit
    std::string changedSettings() const;                   // Design 10.2; "" if unknown
    void recordInto(LoweringStats &stats) const;           // Design 11; mutator, at exit
    std::string entryPath(const eco::jit::Digest &key) const;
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
- `lookup`: Design 5.3, POSIX calls under `#ifndef _WIN32`. Writes the `hit`/`miss` report line
  with `key.why`; counts a hit with `why == Speculative` also in `speculativeHits`.
- `linked`: writes the `linked` report line (`hit` or `miss`); inserts the key into the used set;
  queues `Linked`, and `Store` when `toStore` holds a value (Design 7).
- `lastRunHeads`: reads the last-run record synchronously (at most 64 MiB) on the calling thread,
  only if step 10 builds seeding or preload; never called otherwise.
- `loadFailed`: Design 8 step 1.
- The writer, the exit handler, the prefetch thread, the last-run record and eviction: Design 7,
  9, 10, with the rule "What the writer may touch".

Check: build `EcoRunCache` (compiles); behaviour in step 5.

### Step 5: unit tests and the test tool

Files: new `test/jit/EcoRunCacheTest.cpp`, new `test/jit/eco-run-cache-tool.cpp`; `EcoRun.cmake`;
top-level `CMakeLists.txt`.

```cmake
# The eco-run object cache (plans/eco-run-jit-13-warm-start-cache.md): store unit tests and the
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
is that directory and the `ECO_SPAWN_HAVE_ADDCHDIR_NP` source property set there applies; if 07
includes it from elsewhere, use the path of `runtime/src/platform/Spawn.cpp` and copy the
property.)

The test binary takes its scratch directory as its only argument (or `--child <case> <dir>` when
it is its own child), prints `PASS <case>` or `FAIL <case>: <why>` and `<n> passed, <m> failed`,
and exits 1 if `m > 0`. Children are started with `Elm::platform::spawnChild` on
`/proc/self/exe` (`kShellNone`, `StdioMode::Inherit`) and reaped with `waitChild`; nothing forks.

`eco-run-cache-tool` (each prints a message and exits 1 on error):

- `info <entry>`: decodes the header and prints `kind <n>`, `key <hex>`, `object-offset 128`,
  `object-size <n>`, `facts-size <n>` on five lines.
- `verify <dir>`: walks `v1/*/??/*.o` and checks each file as `lookup` would (key from its name);
  prints `ok <n>` or one `bad <path>: <why>` line per failure.
- `reseal <entry>`: recomputes `payloadDigest` and `headerDigest` over the bytes now in the file
  and writes them back in place (tests use it to make an entry that verifies but whose object or
  facts are broken).

Top-level `CMakeLists.txt`: in step 2's `_eco_run_cache_checks`, append `COMMAND ${CMAKE_COMMAND}
--build ${CMAKE_BINARY_DIR} --target run-eco-run-cache-test`.

Check: `cmake --preset build`; `cmake --build build --target run-eco-run-cache-test 2>&1 | tee
/tmp/eco-run-11/s5.txt`. Expected: a `PASS` per case of the unit table, `0 failed`.

### Step 6: engine and driver integration

Files: 05's `EcoLazyEngine.{h,cpp}` and `EcoProgramLoader.{h,cpp}`; 06's `EcoSpeculation.cpp`
and its speculative job in `EcoLazyEngine.cpp`; 07's `EcoRunDriver.{h,cpp}`, `usageText()` and
exit-time report; 07's `test/eco-run/run-eco-run-tests.sh`.

0. **Check the names** of the table "Names from 05 and 06 (final)" against the landed code
   (`grep -n` for each); write any difference and its mapping into this plan's "Notes". 05's plan
   keeps the three stages separate, so no split is expected; if the landed code fused two stages,
   split them at that point into two functions, unchanged in behaviour. Check: build;
   `run-eco-run-tests`, `build/test/test` and `build/test/stress-test` (one at a time) give the
   same totals as before.
1. **The seam.** `LazyEngineOptions::unitCache` and `LoadOptions::unitCache` exist (05); check that
   `loadProgram` copies the one into the other and that a null pointer leaves every path as it was.
2. **The calls.** In the engine's work function for a unit (start-up, pinned, eager and demand
   items of `UnitScheduler`, the data unit, and 06's speculative job), the sequence `produce` of
   Design 1, with `LoweringStats::Scope`s named `  cache digest`, `  cache lookup` and
   `  cache check` (under the engine's existing `JIT link + load` scope if one is open there;
   otherwise each sub-phase is recorded and `JIT link + load` gets the same duration with
   `record`, as 07 does elsewhere). `why` is `currentLoweringReason()` (06). The copy for the store
   is `CachedUnit{llvm::MemoryBuffer::getMemBufferCopy(lowered.object->getBuffer(),
   lowered.object->getBufferIdentifier()), encodeUnitFacts(lowered)}`, taken just before
   `linkAndPublish` consumes `lowered`, on the linking thread (for a held unit: in `publishHeld`,
   on thread 0 at its first call).
   The pre-link check of Design 8 is a file-static `llvm::Error preLinkCheck(const LoweredUnit &,
   CachedKind, uint32_t u)` in `EcoLazyEngine.cpp`. In 06's speculative job the lookup goes into
   `LazyEngine::produceHeld(u, cancel)`, between `buildUnitModule` and `lowerUnitModule` (the
   latter called with the job's `cancel`): a hit (after the check) becomes a `HeldUnit` with the
   decoded `LoweredUnit`, whose `bytes` count toward 06's held budget exactly as a lowered
   object's; the job's `spec` row gets `cache=hit`. Add `UnitCacheKey key` and `bool hit` to 06's
   `HeldUnit` (`EcoLazyEngine.h`), so `LazyEngine::publishHeld` (thread 0, at the first call) calls
   `cache.linked(key, why, copy)` only after `linkAndPublish` succeeded, and `cache.loadFailed`
   with that key when a held hit fails to link (Design 8). The unit log's `cache` column is
   filled on every row (Design 11).
3. **Relink after a failed load** (Design 8). In `EcoLazyEngine.h` add

   ```cpp
   // linkAndPublish failed before anything of the unit stayed linked (03's per-unit check, or
   // EcoJIT::linkObject, which removes its ResourceTracker on failure), so the unit may be linked
   // again (sub-plan 13, Design 8). message() is the inner error's text.
   class LinkLeftNoTrace : public llvm::ErrorInfo<LinkLeftNoTrace> {
   public:
       static char ID;
       explicit LinkLeftNoTrace(std::string text) : text_(std::move(text)) {}
       void log(llvm::raw_ostream &os) const override { os << text_; }
       std::error_code convertToErrorCode() const override { return llvm::inconvertibleErrorCode(); }
   private:
       std::string text_;
   };
   ```

   and in `linkAndPublish` wrap the errors of the per-unit check and of `linkObject` in it (the
   ledger's and initialisers' errors stay as they are). Hosts that print the error see the same
   text. Then write the E2E case `relink-after-failed-load` (step 7) and run it: it must pass with
   05's tracker removal alone. If it fails with a duplicate definition, 05's `linkObject` does not
   remove its tracker on that failure path: fix it there (`ResourceTracker::remove()` on every
   error return) and record it in "Notes".
4. **The driver** (07's `EcoRunDriver.cpp`, in `prepareProgram` where it builds the
   `eco::jit::LoadOptions lo` it passes to `loadProgram`; 07's requirement on 13):

   ```cpp
   namespace cache = eco::run::cache;
   cache::Config cfg = cache::resolveConfig(o.cacheDir, o.noCache);
   if (!cfg.warning.empty() && o.verbose)
       llvm::errs() << "eco-run: cache: " << cfg.warning << "\n";
   std::unique_ptr<cache::Cache> unitCache;
   auto off = [&](std::string why) { cfg.enabled = false; cfg.offReason = std::move(why); };
   if (cfg.enabled && eco::run::buildId().empty()) off("eco-run has no build ID");
   std::string lowering, codegen;
   if (cfg.enabled) {
       // The same function loadProgram calls; an error here is loadProgram's error too, which it
       // reports itself, so the cache only turns off.
       llvm::Expected<eco::ObjectLoweringOptions> olo = eco::jit::objectLoweringOptionsFor(lo);
       if (!olo) off("lowering options: " + llvm::toString(olo.takeError()));
       else if (!eco::jit::appendObjectLoweringKey(*olo, lowering)) off("side output requested");
   }
   eco::jit::appendCodegenKey(eco::unitCodegenOptions(), codegen);
   eco::EcoTargetIdentity id;
   if (cfg.enabled && (id = eco::ecoTargetIdentity(eco::unitCodegenOptions())).triple.empty())
       off("no target machine");
   llvm::Expected<eco::jit::EngineKeyFacts> facts = eco::jit::engineKeyFacts(lo);
   if (!facts) { if (cfg.enabled) off("engine: " + llvm::toString(facts.takeError()));
                 else llvm::consumeError(facts.takeError()); }
   if (cfg.enabled) {
       auto k = cache::computeEngineKey({eco::run::buildId(), eco::run::sharedLibraryIds(),
           LLVM_VERSION_STRING, id.triple, id.cpu, id.features, lowering, codegen,
           facts->linker, facts->inlineTls, facts->tlsBumpState, facts->tlsRootSp,
           environmentStrings()});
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
   lo.unitCache = unitCache.get();
   ```

   `unitCache` is released (`release()`, never deleted) once the engine holds it: like the engine
   (M33f, "never freed"), it lives until the process ends. `environmentStrings()` copies
   `environ`. The verbose `off` reasons come from `resolveConfig` (`--no-cache`,
   `ECO_RUN_CACHE=0`, `no --cache-dir`) or from the checks above.
5. **Exit summary.** In 07's exit-time report path (where it calls `LoweringStats::print` at exit,
   contract 4 row 07), before the print: `if (cache) cache->recordInto(stats);`; under `--verbose`,
   print the two summary lines of Design 11 from `cache->counters()` and
   `cache->changedSettings()`. If 07 prints the report only with `--report-lowering`, the verbose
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

   Delete 07's `--verbose` line saying the switches have no effect yet. 07's header comments for
   `cacheDir` and `noCache` become `// object cache directory (sub-plan 13); empty: no cache` and
   `// --no-cache: no object cache even with --cache-dir`.
7. **07's `cache-switches` case.** Replace 07's `cache-switches-accepted` case (rename it
   `cache-switches` in the script's header comment and case list) by:

   ```sh
   # cache-switches: --cache-dir and --no-cache, the later wins (sub-plan 13, Design 6)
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

   (`run`, `result`, `$R`, `$MLIR` and `$WORK` as 07's script names them.) After `set -eu` add
   `unset ECO_RUN_CACHE ECO_RUN_CACHE_MAX_SIZE ECO_RUN_CACHE_REPORT ECO_RUN_CACHE_SEED
   ECO_RUN_CACHE_PRELOAD`.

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

Files: new `test/eco-run/run_cache_test.py`, new `test/eco-run/src/CacheEdit.elm`; 07's
`test/eco-run/run-eco-run-tests.sh`; the `run-eco-run-tests` target in the top-level
`CMakeLists.txt` (07).

- **Inputs.** `CacheEdit.elm` is 07's `ArgsRun.elm` (same imports and `main` shape) with two
  top-level functions added, `scale n = n * 37` and `offset n = n + 1000`, and its output line
  replaced by `String.fromInt (scale (List.length args + 5)) ++ " " ++ String.fromInt (offset 2)`
  where `args` are the guest's arguments as `ArgsRun.elm` reads them (so no stage can fold the call
  to a constant). 07's script, after building `ArgsRun.mlir`, builds with the same Stage 1 command
  `$WORK/CacheEditA.mlir` from `CacheEdit.elm` and `$WORK/CacheEditB.mlir` from a copy in which
  `sed 's/scale n = n \* 37/scale n = n * 38/'` changed that one line (the script checks that the
  copy differs in exactly one line).
- **Target.** Append `$<TARGET_FILE:eco-run-cache-tool>` as the next `COMMAND` argument of
  `run-eco-run-tests` and add `eco-run-cache-tool` to its `DEPENDS`.
- **Script hook.** After all other cases of `run-eco-run-tests.sh` (the usage line gains
  `<cache-tool>`):

  ```sh
  # the object cache, end to end (sub-plan 13, run_cache_test.py)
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
  Every run passes `--speculate=off` unless its case says otherwise: speculation makes the set of
  units looked up depend on timing (Design 2), and the cases below count lookups; the cases
  `speculation-*` run with speculation on. Because the writer may drop stores at exit, a case that
  needs a filled cache runs the fill command until a run is *settled* (Design 11: every `linked`
  line says `hit`; at most 4 runs; else the case fails with "cache did not settle").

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
`test/support/heap-tiny-nursery.json` and `run-jit-run-e2e-quick` are 10's (index 3.5); neither
exists in the tree of 2026-12-15.

### Step 8: front-end name reservation and 09's script (kept)

Files: `compiler/src/Terminal/Make.elm`, `compiler/tests/Terminal/MakeModeTest.elm`, 09's
`test/scripts/check-eco-run-cli.sh`.

1. `Make.elm`, beside `devFolder` (`:780-783`):

   ```elm
   {-| The folder of `eco run`'s object cache inside the stuff dir (and inside each `--builddir`
   and `dev` folder); `eco-run` gets it as `--cache-dir`
   (plans/eco-run-jit-13-warm-start-cache.md).
   -}
   jitCacheFolder : String
   jitCacheFolder =
       "jit-cache"
   ```

   In `parseBuildDir` (`:1136-1145`) the condition becomes `String.isEmpty dir || dir == devFolder
   || dir == jitCacheFolder`, and its doc comment says "other than `dev` and `jit-cache`, which are
   dev mode's folder and the object cache of `eco run`". In 09's `handleRunOutput`,
   `CacheIn (stuff ++ "/jit-cache")` becomes `CacheIn (stuff ++ "/" ++ jitCacheFolder)`.
2. `MakeModeTest.elm`, after the `devx` test (`:125-126`):

   ```elm
   , test "--builddir jit-cache is refused" <|
       \_ -> Make.parseBuildDir "jit-cache" |> Expect.equal Nothing
   ```

3. `check-eco-run-cli.sh`: after `set -eu`, `export ECO_RUN_CACHE=0   # cases below run uncached;
   cache-warm opts in`; a new case `cache-warm` after 09's `warm` case: two `eco run --optimize`
   runs of 09's `Hello` program with `ECO_RUN_CACHE` unset and `ECO_RUN_CACHE_REPORT=$W/cw.tsv`;
   both print `hello`; run 1's `linked` lines all say `miss`; run 2, or a third run if run 2 is
   not settled (stores of run 1 dropped at exit), is settled (every `linked` line says `hit`;
   speculative `miss` lines of units Hello never calls are allowed, Design 11);
   `eco-stuff/*/jit-cache/v1` exists. (`$W`, `$ECO`, `result` and 09's `--local-package` argument
   as 09 names them.)

Check: `build/toolchain/bin/elm-test-rs --project build/compiler/build-xhr --compiler
compiler/scripts/elm-stock-post-processed --fuzz 1 compiler/tests/Terminal/MakeModeTest.elm 2>&1 |
tee /tmp/eco-run-11/s8a.txt` passes (after `cmake --build build --target guida`). With a bootstrap
that has this change (the user starts `bootstrap`): `cmake --build build --target
run-eco-run-cli-tests 2>&1 | tee /tmp/eco-run-11/s8b.txt` passes, `cache-warm` included; until
then `not evaluated`.

### Step 9: measurement

With 01's harness, one session at a time, no `ECO_RUN_*` set. `D=$(date +%Y%m%d)`; the compiler
rows need a bootstrap (else `not evaluated`). Speculation stays at its default (06's
`kDefaultSpeculatePolicy`, recorded from `worlds.txt`) except where an item says
`--speculate=off`.

1. **Cold and warm sessions**, dev mode (-O0) and `--optimize` (-O2): 01's start-up session with
   `--engines=eco-run`, once without and once with `--eco-run-flags=--cache-dir=/tmp/eco-run-11/
   warm-$D` (01 makes an untimed fill run first; before timing, run the fill until its report is
   settled, as step 7 does). Record per program and level: time to `main`, time to exit, units
   lowered, lazy pause count and total, the speculation rows of 06 (units lowered, used, unused),
   and from the raw stats CSVs the `  cache digest`, `  cache lookup`, `  cache check`,
   `  cache store (background)` totals; the report file's hit and miss counts split by `why`;
   entry count and disk use (`find /tmp/eco-run-11/warm-$D/v1 -name '*.o' | wc -l`, `du -sk`).
2. **Targets** (the cache's own cost). Measured on one cold and one warm run per program at -O0
   and -O2 with `--speculate=off`, so that every lookup is on the mutator's critical path (the
   worst case; with speculation some lookups move to idle threads):

   | program | warm: digest + lookup + check, summed | miss overhead on the critical path (digest + lookup + copy) | exit delay with the cache (cold) vs `--no-cache` |
   |---|---|---|---|
   | Hello | <= 2 ms | <= 2 ms | <= 5 ms (median of 5) |
   | compiler | <= 15 % of the cold run's summed unit lowering time | <= 5 % of it | <= 20 ms |

   A missed target is reported with its phase. A missed compiler digest target leads to the
   fallback in Risks (bytecode digest), measured the same way.
3. **Entry kinds rule.** For the data unit on the compiler at -O0 (`--speculate=off`): it stays
   cached iff its warm `digest + lookup + check` is at most half its cold production time (from the
   cold run's sub-phases; step 6 records the data unit under its own `  cache ... (data)` names
   when `--report-lowering` is on, for this measurement). If it fails, it is turned off by removing
   it from `kCachedKinds` in `EcoRunCache.cpp` (one constant); record the numbers. (The stub block
   is not cached, M35j.)
4. **Edit reuse on the compiler** (bootstrap needed). In a copy of the compiler's sources, three
   one-line edits, each measured as a warm run on the cache of the unedited compiler: (a) an `Int`
   literal inside one function body; (b) a string literal's text, same length; (c) a call to an
   existing function added in one body (may add a specialization). Record hits, misses (non-
   speculative ones separately), and time to exit against the cold and the fully warm run, with
   speculation at its default and with `--speculate=off`. No rule: the numbers feed open question 2.
5. **Cold page cache.** On the warm compiler cache: `sudo -n` is available on this machine, but
   dropping the page cache disturbs every other user; instead, for each entry file run
   `dd of=/dev/null oflag=nocache conv=notrunc,fdatasync count=0` (or the fadvise loop of the spike
   `jit-series/lazy/11/fscold.cpp`, adapted to the cache's paths) to drop the entries' pages, then
   time one warm run with prefetch and one with the prefetch thread disabled by a local build
   (`#define` in `EcoRunCache.cpp`, not committed). Record both; no rule (prefetch stays on: it only
   reads).
6. **Seeding and preload estimate** (Design 10.3) from the compiler's warm runs of item 1 at -O0 and
   -O2 (speculation at its default, `ECO_RUN_UNIT_LOG=/tmp/eco-run-11/ul-<level>` added to one
   untimed warm run each): `G_seed`; if seeding is not built, `G` and `A`. Write the numbers and the
   decision (seeding, preload or neither) into "Notes".
7. Bound A2 (08) on a cache hit: 05's compiler-sized run with GC, with `--cache-dir` added, twice;
   on the second run's `Stack walk (HEAP_101):` block, `time per walk: mean` is at most 1.25 x the
   native executable's and `public unwinder lookups:` reads `0 (failed 0)`.

Check: the run ids and numbers are written into "Notes"; the rows are in 01's history.

### Step 10: seeding or preload (only if step 9.6 says build)

If step 9.6 said to build neither, write "seeding: not built (G_seed = ...); preload: not built
(G = ..., A = ...)" into "Notes" and skip to step 11. Otherwise build the one it chose.

**10a. Seeding.**

1. **Engine** (`EcoLazyEngine.cpp`): before `markMainStarted` (after the start-up units), if
   `options_.unitCache` is set, `kSeedSpeculationFromCache` is true (or `ECO_RUN_CACHE_SEED=1`;
   `=0` turns it off; run-only), and the resolved policy is not `Off`: `for (const std::string &h :
   unitCache->lastRunHeads(CachedKind::CodeUnit))`, look `h` up in `plan_.index.byName` and
   collect its unit `u`; sort the list by unit id (plan order) and pass it once to 06's
   `LazyEngine::seedSpeculation(units)`. The scheduler skips units that are not `NotStarted` when a
   speculative thread reaches them (06 Design 3); no state is set here. Write the report line
   `seed` with the number of units passed.
2. **Measure** as step 9.1 on the compiler and Hello, warm, at -O0 and -O2, seeding on and off.
   **Default on iff**, at both levels, the compiler's time to exit falls by at least 5 % and
   Hello's time to exit does not rise by more than 5 ms. Set `kSeedSpeculationFromCache`
   accordingly. If the rule fails at both levels, remove the seeding code again (no dormant code)
   and record the numbers.
3. **Test** (only if seeding stays): E2E case `speculation-seed` (Tests).

**10b. Preload.**

1. **Engine.** A function `LazyEngine::preloadFromCache(llvm::ArrayRef<std::string> heads)` (05's
   engine, new): maps each head to its unit through `plan_.index.byName`, skips missing heads and
   units already published, and runs `produce` of Design 1 in *preload mode* (stop after a miss;
   never lower) for each unit on the compile threads (`UnitScheduler::runAll`), waiting for all.
2. **Driver.** After `loadProgram` and before `runProgram`: if the cache is on and
   `ECO_RUN_CACHE_PRELOAD` (run-only) is not `0` when the default is on, or is `1` when the default
   is off, call `preloadFromCache(cache->lastRunHeads(CachedKind::CodeUnit))` under the top-level
   phase `JIT link + load` with the sub-phase `  cache preload`.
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
  verification; the writer thread and the exit rule; load failure and re-lowering (M33g); the
  speculative lookup and the store-after-link rule; eviction, prefetch (and seeding or preload if
  built); location and switches; the edits to 07's, 09's, 05's and 06's code; the tests.
- When the acceptance criteria hold: front matter `status: done`, `updated: <date>` (or
  `status: partial` with `remaining:` naming what is open, for example the musl build-ID check or
  the bootstrap-dependent rows), and the index's Part 4 row 13 to the same status. On a step-0
  NO-GO keep `not-started`, `updated: <date>`, and record the result in "Notes" and the index row.

Check: `grep -ciE 'co-authored-by|claude-session|generated with' /work/commit.txt` prints `0`.

## Tests

### Unit: `test/jit/EcoRunCacheTest.cpp` (target `run-eco-run-cache-test`)

A standalone executable over `EcoRunCache.cpp` (compiled with the test seams) and `Spawn.cpp`.
Usage: `eco-run-cache-test <scratch dir>`. Objects and facts are synthetic byte strings.

| case | asserts |
|---|---|
| `KeyTextOrderAndEscape` | engine key lines in the Design 4.1 order; `escapeKeyValue` handles `\`, newline, 0x01, 0xff; `a\nb` in one value differs from two values |
| `KeyComponent` (one row per component) | changing exactly one of these changes the engine key: `eco-run-build`, one shared-library line, `llvm`, `triple`, `cpu`, `features`, each lowering line (`unitMaxOps` among them), the codegen line, `jit-linker`, `inline-tls`, each TLS offset, a keyed `env:` value, adding `ECO_NEW_UNKNOWN=1`, `ECO_JIT_UNIT_MAX_OPS=0`, `ECO_JIT_TLS=0`, `ECO_INLINE_BUMP_STATE=0`, the contents of the `ECO_CAP_INLINE_LIST` file, that file becoming absent; and changing one of kind, content digest or request lines changes the entry key under one engine key |
| `KeyNotComponent` | these leave the engine key unchanged: `ECO_GC_MINOR_THREADS`, `ECO_NURSERY_POISON`, `ECO_RUN_CODE_SLAB_MB`, `ECO_RUN_CACHE_MAX_SIZE`, `ECO_RUN_CACHE_REPORT`, `ECO_RUN_CACHE_SEED`, `ECO_RUN_CACHE_PRELOAD`, `ECO_RUN_SPECULATE=plan`, `ECO_RUN_UNIT_LOG=/x`, `ECO_JIT_EAGER`, `ECO_LOWERING_STATS_CSV`, `ECO_LOWERING_TIMELINE`, `ECO_HOME`, `PATH` |
| `KeyBypassPresence` | `ECO_DUMP_LOWERED_MLIR=/x`, `ECO_PAP_HISTO=` (empty) and `ECO_CALL_CENSUS=0` each return the bypass reason naming the variable |
| `HeaderRoundTrip` | objects of 1, 4095, 4096 and 4097 bytes with facts of 1 and 300 bytes, of each kind, encode and decode to the same fields |
| `EntryEveryByteFlip` | an entry written by the writer: flipping each single byte at every offset (header, object and facts) makes `lookup` return a miss with `rejected`, and the file is then gone |
| `EntryEveryTruncation` | every proper prefix, and one appended byte, are `rejected` |
| `EntryWrongKeyOrKind` | a valid entry renamed to another key's name, and one looked up under another kind, are `rejected` |
| `HeaderHostile` | `objectSize` 0, larger than the file, and 2^63; `factsSize` 0 and 2^64 - 1 (sum overflow); version 2; kind 0 and 3: `decodeHeader` errors with no read past the buffer (the header copied to the end of a page followed by a `PROT_NONE` page) |
| `StoreHitMiss` | a new key is `absent`; after `linked` with a copy and a wait for the writer (poll the file, at most 5 s), `lookup` returns object and facts equal to the input; an old entry's mtime (set back 2 days with `utimensat`) is refreshed after a hit |
| `NoStoreWithoutLinked` | a key looked up with `why` `Speculative` (a miss) and never passed to `linked` writes no file and no `store` line, also after a writer flush; the report has its `miss` line with `speculative`; `linked(key, Demand, copy)` afterwards stores it |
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
| `LastRecordRoundTrip` | after `linked` calls and a writer flush, the record holds the engine key text and one line per entry in link order; `lastRunHeads(CodeUnit)` returns the code-unit heads in that order when the engine key matches and nothing when it differs |
| `ChangedSettings` | a record from an engine key differing in `optLevel` and `env:ECO_X` gives `changedSettings() == "optLevel, env:ECO_X"` |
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
| `HiddenDeclChanges` | the same `llvm.func` declaration with and without `hidden` visibility gives two digests (the hidden-declaration flavour of 05 is in the content) |
| `FactsRoundTrip` | a `LoweredUnit` with names holding `\`, a newline and byte 0x01, and empty lists, encodes and decodes to equal `bodies`, `gcReport` and `externalNames`; encoding twice gives the same bytes |
| `FactsHostile` | a wrong header, a section out of order, a count larger than the lines present, a count of 10 digits, trailing bytes: each makes `decodeUnitFacts` fail and leaves the `LoweredUnit` unchanged |
| `KeyFieldCounts` | compiles only with the static assertions of Design 4.2 (a build of the test is the check); prints the four counts |

### E2E: `test/eco-run/run_cache_test.py` (run by `run-eco-run-tests`)

Inputs: `HelloRun.mlir`, `ArgsRun.mlir`, `CacheEditA.mlir`, `CacheEditB.mlir` (`--work`);
`exit_code.mlir` (`--mlir`); `exit_38.mlir`, made by the script with `sed 's/37 : i32/38 : i32/'`.
"Settled" means the fill rule of step 7. Every run passes `--speculate=off` unless the row says
otherwise (step 7).

| case | asserts |
|---|---|
| `cold-then-warm` | on `HelloRun.mlir`: run 1 has a `miss` per entry looked up and `store` lines; once settled, a run has only `hit` lookups and no `miss`; outputs equal the `--no-cache` run. Repeated at -O0 and -O2 and with `--eager` |
| `deterministic-keys` | two cold runs into two fresh caches give the same set of (kind, key) lookups; so do `--jit-threads=1` and `--jit-threads=8`. Two more cold runs with speculation at its default: every (kind, head) looked up in both maps to one key |
| `eager-and-lazy` | a settled lazy cache; an `--eager` run hits every key the lazy run looked up and misses only the others; after it settles, a lazy run has only hits |
| `edit-reuse` | `CacheEditA.mlir` settled at -O0 with arguments `a b`; then `CacheEditB.mlir` with the same arguments on that cache: exactly one `miss` of kind `code`, its key not among A's keys; the data unit `hit`; every other lookup `hit`; output `266 1002` (B) against `259 1002` (A), each equal to its `--no-cache` run. At -O2: at least one `hit`, every `miss` key absent from A's keys, outputs correct |
| `key-components` | against a settled cache, each row changes one thing and expects every lookup to miss: `-O0` vs `-O2`; `ECO_JIT_UNIT_MAX_OPS=0`; `ECO_INLINE_ALLOC=0`; `ECO_NEW_UNKNOWN=1`; `ECO_JIT_TLS=0` (if 12 landed); `ECO_CAP_INLINE_LIST` pointing to a file edited between two runs (at -O2). Rows that expect only hits: `ECO_GC_EXIT_MAJOR=1`, `ECO_GC_WALK_CHECK=1` (08's variable), `ECO_RUNNER_FLAGS=-O0`, `ECO_E2E_DEV_MODE=1`, `ECO_RUN_CODE_SLAB_MB=1024`, `ECO_JIT_EAGER=1`, `--jit-threads=1`, `--program-name=x`, other guest arguments, another working directory (absolute input path), `ECO_LOWERING_STATS_CSV=<file>` with `--report-lowering` (the CSV is written), `ECO_RUN_UNIT_LOG=<prefix>` (the five files are written; `events.csv` rows have `cache` `hit`). Rows with speculation on, which expect no `linked miss` and every `miss` key absent from the settled cache (`eco-run-cache-tool verify` lists its keys): speculation at its default; `--speculate=plan --jit-threads=$(nproc)`; `ECO_RUN_SPECULATE=refs` |
| `changed-settings` | after `-O0` settles, a `-O2 --verbose` run prints `settings changed since the last run of this program:` naming `optLevel` (the lowering line's name) |
| `bypass` | `ECO_PAP_HISTO=` (empty) on `exit_code.mlir` gives an `off` line naming it, no entry is written, and the output is correct |
| `build-id` | the `--verbose` build ID has 40 hex digits and equals `readelf -n` of the binary |
| `other-build-id` | a copy of `eco-run` with the 20 ID bytes replaced (found once in the file) misses on a cache the original settled and creates a second build-ID directory; after the original's `stamp` and tree are set 20 minutes back (`os.utime`), a run of the copy that stores something removes the original's tree (an `evict` line) |
| `corrupt-entry` | one byte flipped in one code-unit entry's object: that lookup is `miss` with `rejected:`, the unit is stored again, the output is correct; the next run hits it |
| `corrupt-header-truncated-empty` | a flipped key byte, a file truncated to half, an empty file at an entry's name: each `rejected`, then a correct run |
| `wrong-mode` | an entry `chmod 0666`: `rejected`. The cache dir `chmod 0777`: `off` "not private", nothing changed in it. `chmod 0700` restores caching |
| `symlinked-entry` | an entry replaced by a symlink to a copy of itself: `rejected`; the copy still exists |
| `verified-entry-fails-to-load` (M33g, pre-link check) | on `exit_code.mlir` settled: for the code unit of `eco_main` (the report line whose head is `eco_main`), `eco-run-cache-tool info` gives the object's and facts' sizes; the script changes the first `__eco_body.` in the facts (from offset 128 + object size) to `__eco_bodX.` and runs `reseal`. The next run exits 37 (not 125) with correct output; the report has `load-failed` for that key, then `linked` `miss` and `store`; under `--verbose`, stderr has `failed to load (`. The run after it hits |
| `relink-after-failed-load` (M33g, link) | the same entry; the script reads the object (from offset 128), finds with `readelf -sW` the first undefined symbol starting `eco_` (the case fails with "no undefined eco_ symbol" if none), changes `eco_` to `ecX_` at its one occurrence in the object's bytes, and runs `reseal`. The pre-link check passes (it covers facts and defined bodies) and `linkObject` fails on the missing symbol (`LinkLeftNoTrace`): exit 37, `load-failed`, then `linked` `miss` and `store`, correct output; no `duplicate definition` on stderr (step 6.3) |
| `held-entry-fails-to-load` (M33g with speculation) | `CacheEditA.mlir` with arguments `a b` and `ECO_JIT_UNIT_MAX_OPS=0` settled with `--speculate=off` and `ECO_RUN_UNIT_LOG`; the entry of the unit of the last `call:` row of that log (a unit first called after `main`, mapped to its head through `functions.csv`) corrupted as in `relink-after-failed-load`; then a run with the same arguments and `ECO_JIT_UNIT_MAX_OPS=0 --speculate=plan --jit-threads=$(nproc)`: output `259 1002`, status 0, `load-failed` for that key followed by `linked` `miss` and `store`. Repeated 5 times on fresh copies of the settled cache, so that both orders (held before the call, or looked up on demand) are likely; each run prints which in the case's log (the unit log's `spec` column of the `call:` row) |
| `speculation-store-after-link` | an empty cache, `CacheEditA.mlir`, `ECO_JIT_UNIT_MAX_OPS=0 --speculate=plan --jit-threads=$(nproc)` and `ECO_RUN_UNIT_LOG`: output correct; every `store` key has an earlier `linked` `miss` line with the same key; the heads with `linked` lines are exactly the heads of units with a `start` or `call:` row in `events.csv` (through `functions.csv` and `plan.csv`); a unit with only a `spec` row has no `store` line (the case prints how many such units there were) |
| `speculation-warm` | the cache of `speculation-store-after-link` settled with `--speculate=off`; then a `--speculate=plan --jit-threads=$(nproc)` run with `ECO_RUN_UNIT_LOG`: output correct, no `store`, every `linked` line `hit`; at least one `hit` line with `why` `speculative` (the case fails with "no speculative hit" if there is none, which means speculation found nothing to do: check the policy); `events.csv` `spec` rows of hits say `cache` `hit` |
| `delete-input-on-hit` | `--delete-input` on a settled cache: the input is gone; output correct |
| `racing-processes` | 6 processes started together on an empty cache with `HelloRun.mlir`: all outputs equal; afterwards `eco-run-cache-tool verify` prints `ok` and `tmp/` holds no file younger than the runs unless a run's exit dropped it (each such file is not at an entry's name) |
| `input-rewritten-during-runs` | a writer thread rewrites `in.mlir` in place, alternating `exit_code.mlir` and `exit_38.mlir`, during 10 runs with `-O2 --cache-dir`: each exits 37 or 38; then with `in.mlir` = 37-contents a run exits 37, and with 38-contents one exits 38 (an entry stored under the wrong key would give the other code) |
| `eviction` | `ECO_RUN_CACHE_MAX_SIZE=1M` and three inputs run in turn: `evict` lines appear, every output stays correct, the directory stays below 1 MiB plus one run's entries |
| `evict-while-running` | 4 processes, 10 runs each, over the three inputs with the 1 MiB cap: every output correct; report events only `hit`, `miss`, `linked`, `store`, `evict`, `prefetch`, `exit` |
| `file-size-limit` (10's rule) | with a fresh cache and `RLIMIT_FSIZE` set by `preexec_fn` to 1024: output correct, status the program's, `store-failed` lines present, no entry file written, process not killed |
| `exit-not-delayed` | `HelloRun.mlir` on a fresh cache, 5 runs with the cache and 5 with `--no-cache`, alternating: the median wall time with the cache is at most 20 ms above the median without (a coarse check; step 9 measures the real numbers) |
| `prefetch` | after a settled run, a run's report has a `prefetch` line whose count equals the number of entry lines in the last-run record |
| `no-cache-dir` | no `--cache-dir`, `HOME` an empty temp dir, run from an empty temp dir: an `off` line; nothing created in `HOME` or the working directory |
| `off-switch` | `ECO_RUN_CACHE=0` with `--cache-dir=<e>`: `off`, and `<e>` not created |
| `speculation-seed` (only if step 10a kept seeding) | a settled cache (`--speculate=off`) of `CacheEditA.mlir` with `ECO_JIT_UNIT_MAX_OPS=0`; a run with `ECO_RUN_CACHE_SEED=1` and `ECO_RUN_UNIT_LOG`: a `seed` line whose count is the number of code-unit lines of the last-run record (heads that still exist; the scheduler skips the start-up units, already published, 06 Design 3); the first `spec` rows of `events.csv` are seeded units; output correct; no `store`; `ECO_RUN_CACHE_SEED=0` gives no `seed` line; with `--speculate=off` no `seed` line either |
| `preload` (only if step 10b kept it) | on a settled cache, a run with `ECO_RUN_CACHE_PRELOAD=1` has all its code-unit `hit` lines before the guest's first output byte (the report is unbuffered; compare against stdout with `--ready-file` timing) and the same output; `ECO_RUN_CACHE_PRELOAD=0` restores lazy lookups |

### Check script and fixtures

`check-run-cache-env.py` and `check-run-cache-env-test.sh` run in `check` and `full` (step 2).

### Existing suites that must stay green

One at a time: `run-eco-run-tests` (07); `build/test/test` (JIT E2E, same engine, no cache);
`build/test/stress-test`; one `stress-test` under `ECO_HEAP_CONFIG=test/support/heap-tiny-nursery.json`;
`run-jit-run-e2e-quick` (10, in `full`) (M8). On the user's go only: `full`; then `run-jit-run-e2e`
twice with `ECO_RUN_EXTRA_FLAGS=--cache-dir=<build>/test/eco-run-e2e/cache`, tags `cold` then
`warm` (10), both with `ECO_RUN_CACHE_MAX_SIZE=8G` and `ECO_RUN_CACHE_REPORT=/tmp/eco-run-11/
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
      `deterministic-keys`, `verified-entry-fails-to-load` and `relink-after-failed-load` (exit
      37, not 125), `held-entry-fails-to-load`, `speculation-store-after-link` (no never-called
      unit stored), `speculation-warm` and `file-size-limit`.
- [ ] `WriterDropsAtExit`: a process with a stalled writer exits within 1 s.
- [ ] `MakeModeTest` passes with the `jit-cache` row; `run-eco-run-cli-tests` passes with
      `cache-warm` (or `not evaluated` without a bootstrap).
- [ ] Without `--cache-dir`, `eco-run` creates no file or directory (`no-cache-dir`).
- [ ] The M8 suites pass with unchanged totals. On the user's go, `run-jit-run-e2e` cold and warm
      give equal totals and the warm misses are only keys the cold run did not store.
- [ ] Step 9's numbers are recorded and its targets met or each miss reported; the entry-kinds rule
      applied; the seeding and preload estimate recorded with its decision; step 10 done or skipped
      by that decision.
- [ ] `grep -c ';JitCache;' design_docs/invariants.csv` is 3.
- [ ] `/work/commit.txt` written per GITSTYLE.md with no attribution trailers; front matter and the
      index's Part 4 row 13 updated (step 12).

## Invariants and documentation

Constraining rows:

- **CGEN_106 `JitLazyUnits`** (05): units are static and deterministic and lazy units only declare
  data, which is what makes per-unit keys stable and lets the data unit be one entry.
- **HEAP_102 `JitLazyResolve`** (05): lookups run on compile threads while the mutator is parked
  (or, in a speculative job, while it runs); no Elm heap use, no safepoint; a cached object is
  published in M33f's order like a fresh one.
- **`JitSpeculativeLowering`** (06): a speculative job may look up and hold a cached object but
  never links it; it is linked only on the unit's first call, while the mutator is parked.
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
JITC_001;Runtime;JitCache;enforced;ECO-RUN OBJECT CACHE KEY AND HIT (plans/eco-run-jit-13-warm-start-cache.md). An entry holds the object of one code unit or of the data unit of the lazy engine together with the unit's facts (body names and GC-leaf report and external names) that linkAndPublish needs. The stub block is never cached. Its key is BLAKE3 of the engine key (the eco-run build ID and the build IDs of its loaded shared libraries and the LLVM version and the target triple CPU and features and every field of ObjectLoweringOptions and EcoObjectCodegenOptions guarded by field counts (the effective ECO_JIT_UNIT_MAX_OPS among them) and the JIT linker and inline-TLS flavour and TLS offsets the run actually uses and every ECO_* variable not classified run-only in EcoRunCacheEnv.def and BLAKE3 of every file-valued variable's contents) together with the entry kind and the content digest (BLAKE3 of the unit module printed in generic form with locations and nothing elided: the same module object that is then translated, so the hidden visibility of its declarations is covered) and every field of UnitRequest guarded by a field count. Run-only settings (--eager --jit-threads --speculate ECO_RUN_SPECULATE ECO_JIT_EAGER ECO_RUN_UNIT_LOG) are not keyed. A hit is used only when the header key equals the computed key and the BLAKE3 of object and facts equals the stored digest on the heap buffers then handed to the engine, the facts decode and name the unit's bodies and the object defines them. Any failed check is a miss that lowers afresh. A verified entry whose pre-link check fails or whose link fails without trace (LinkLeftNoTrace) is deleted and its unit lowered afresh on the same thread (M33g). A present variable of the bypass class turns the cache off for the run;runtime/src/jit/EcoRunCache.cpp, runtime/src/jit/EcoUnitDigest.cpp, runtime/src/jit/EcoUnitLoweringKey.cpp, runtime/src/jit/EcoLazyEngine.cpp, test/jit/EcoRunCacheTest.cpp, test/jit/EcoUnitDigestTest.cpp, test/eco-run/run_cache_test.py
JITC_002;Runtime;JitCache;enforced;ECO-RUN CACHE ENVIRONMENT CLASSES (plans/eco-run-jit-13-warm-start-cache.md). In the built lowering archives (EcoPasses, EcoDialect, EcoNativeDriverStatic) no ECO_* name is run-only unless listed as audited in EcoRunCacheEnv.def (ECO_RUN_* never is: M23), and every name with a diagnostic suffix (_DUMP _STATS _CENSUS _CENSUS_OPS _REPORT _DEBUG _TRACE _VALIDATE _TIMES) is of the bypass class. In the engine and driver archives every ECO_* name is ECO_RUN_* or ECO_JIT_* or classified (ECO_JIT_EAGER is run-only by the lazy contract). Every file read in the lowering sources is at a listed site, so a new file-valued input is classified. Checked by test/scripts/check-run-cache-env.py in check and full, whose fixture test shows each rule failing;runtime/src/jit/EcoRunCacheEnv.def, test/scripts/check-run-cache-env.py, test/scripts/check-run-cache-env-test.sh
JITC_003;Runtime;JitCache;enforced;ECO-RUN CACHE STORE (plans/eco-run-jit-13-warm-start-cache.md). An entry is one file under the cache directory, written by a single detached writer thread to a temporary file and published by rename only after the engine linked and published its unit. A unit lowered or found by a speculative job (sub-plan 06) is queued for storing only when its first call linked it, so a unit that is never called is never stored. Compile threads only enqueue and never wait for the writer. The writer blocks every signal for itself (so SIGXFSZ makes its writes fail with EFBIG without killing the process) and is never joined: at exit a flag is set without taking any lock and pending writes are dropped, so the cache never delays the guest's start or the process exit. No lock is shared between processes. An entry is read into owned heap buffers and verified before use. A rejected entry is unlinked only while its name still refers to the inode that was checked. Eviction runs in the writer when idle and bounded and removes only names of the store's own patterns. A cache directory not owned by the effective user or writable by group or others or on a network file system turns the cache off. An entry that is not a regular file owned by that user without group or other write permission or is a symlink is rejected;runtime/src/jit/EcoRunCache.cpp, runtime/src/jit/EcoLazyEngine.cpp, test/jit/EcoRunCacheTest.cpp, test/eco-run/run_cache_test.py
```

Documentation: file comments of `EcoRunCache.h`, `EcoUnitCache.h` and `EcoUnitDigest.h`; the help
text (step 6.6); 15's user documentation (from Design 6 and 11).

## Risks and fallbacks

| risk | how it shows | what to do |
|---|---|---|
| the front end writes different MLIR for an unchanged program | step 0 fails; in use, a settled cache keeps missing | fix the front end first (failing test, then fix) |
| the up-front pipeline is nondeterministic | `deterministic-keys` fails | find the pass (compare the printed modules of two runs); only misses meanwhile |
| global numbering makes edits miss widely | step 9.4 (c): most units miss after adding a call | open question 2 (stable names in the front end) |
| the text printer is too slow for the digest | step 9.2: compiler digest above 15 % of lowering time | digest with `mlir::writeBytecodeToFile` into the same `Blake3Stream` (`BytecodeWriterConfig` with a fixed producer string); add a `digest=bytecode` line to the engine key so old entries miss; re-run the digest tests and step 9 |
| a key input missed (a new option reaching lowering outside 05's structs) | a stale hit; possibly a wrong program | the field-count assertions; `engineKeyFacts` calls the engine's own deciding functions; a comment at 07's option table and 05's options struct that every option reaching lowering must go through the keyed structs |
| the writer falls behind on a slow disk | `store-skipped: queue full`, more misses next run | intended; the guest never waits |
| short programs exit before their entries are written | a second run still misses some units | intended (writes are never awaited); a later run fills the rest; measured in step 9.1 |
| a failed link poisons the engine for the unit | `relink-after-failed-load` fails with a duplicate definition | 05's `linkObject` removes its `ResourceTracker` on every failure (step 6.3 fixes a path that does not); a failure after the link (the ledger) is not retried (Design 8); if a linker cannot unlink, M33g's 125 on the re-link |
| the facts block misses a field 05 adds to `LoweredUnit` | a hit links but the ledger or 03's check sees too little | `LoweredUnit` is not field-counted by this plan; step 6.0 compares its fields with `encodeUnitFacts`, and `FactsRoundTrip` compares every field; a new field gets a new section and `eco-unit-facts=2` (old entries are rejected and re-stored) |
| speculation multiplies lookups of units never stored | many `miss` lines with `why` `speculative` on every warm run; disk reads on idle threads | intended (Design 1: never-called units are never stored); the lookups run at nice +10 off the critical path; an absent entry costs 4 us |
| musl `dl_iterate_phdr` misses the note | step 1's check fails in the release image | read the program headers through `__ehdr_start` |
| no build ID (another linker, `--build-id=none`) | `off: eco-run has no build ID` | safe; add the link option |
| a network file system not in the list | slow lookups | add its `f_type`; the cache stays correct |
| a project on NFS loses the cache | `off: ... network file system` | documented; open question 4 |
| `ECO_CAP_INLINE_LIST` edited during a run | entries keyed on old contents, once | accepted (a debugging input) |
| landed names differ from 05's and 06's final ones, or 01's harness names | step 6.0 or step 9 cannot find a name | map them and record the map in "Notes"; the plan depends only on roles |
| the code slab (M19) fills while linking a hit | `linkAndPublish` fails: the entry is purged, the re-link fails the same way, 125 (M33g) | intended; `ECO_RUN_CODE_SLAB_MB` raises the slab |

## Contract changes

The index's names and rows for 13 (3.2, 3.5, the environment table, Part 4 row 13, open decision
13) need these updates.

1. **Part 4, row 13**: "one verified file per linked unit (code units and the data unit; the stub
   block is not cached, M35j), holding the object and the unit's facts, keyed by the unit's content
   digest and every field of `ObjectLoweringOptions`, `UnitRequest` and the codegen options, linker
   and TLS flavour and offsets, target, non-run-only `ECO_*` variables and build IDs; looked up up
   front for data, start-up and pinned units, on first call for the rest and first in every
   speculative job of 06; committed only after the unit linked (never-called speculated units are
   never stored) by a background writer never awaited at exit; a failed load re-lowers (M33g);
   prefetch of the last run's entries; optional seeding of 06's queue or preload, at most one, only
   on measurement; 1 GiB cap; linker-neutral; JITC_001..003." Dependencies: 01, 07, 03, 09, 10,
   05, 08, 06 (11, 12 if GO).
2. **Index 3.3 / M4**: M4's "no in-process retry, exit 125" is replaced by M33g for the cache (the
   row "a verified cache entry whose objects fail to load" becomes "is deleted and its unit lowered
   afresh; 125 only if the fresh object fails too").
3. **Index 3.5** gains the names listed under "Provides": `EcoUnitCache.h`
   (`eco::jit::UnitObjectCache`, `CachedKind { CodeUnit, DataUnit }`, `UnitCacheKey`,
   `CachedUnit`, `Digest`), `EcoUnitDigest.{h,cpp}` (`unitContentDigest`, `encodeUnitFacts`,
   `decodeUnitFacts`), `EcoUnitLoweringKey.{h,cpp}` (`appendObjectLoweringKey`,
   `appendCodegenKey`, `appendUnitRequestKey`), `eco::jit::objectLoweringOptionsFor`,
   `eco::unitCodegenOptions`, `eco::jit::EngineKeyFacts`/`engineKeyFacts(const LoadOptions &)`,
   `eco::jit::LinkLeftNoTrace`, `eco::run::cache::Cache`; `ECO_RUN_CACHE_SEED` or
   `ECO_RUN_CACHE_PRELOAD` only if step 10 keeps one; tests `EcoUnitDigestTest.cpp`
   (`run-eco-unit-digest-test`) and `test/eco-run/src/CacheEdit.elm`. Removed since the draft:
   `eco::appendObjectLoweringKey` in `EcoObjectLoweringKey.cpp` (now in `EcoUnitLoweringKey.cpp`),
   the pack format and its `members` tool command, the `split-auto-threads`, `split`,
   `parallel-opt` key lines (contract 3.8 removes `--split`/`--parallel-opt`), and, in this round,
   `stubContentDigest`, `StubInput`, `CachedKind::StubObject`, `UnitLoweringOptions` (05's name is
   `ObjectLoweringOptions`), `lastRunCodeRoots` (now `lastRunHeads`).
4. **Environment table**: `ECO_JIT_EAGER` is run-only (contract 3.8), an exception to M23's "every
   `ECO_JIT_*` is keyed"; `ECO_RUN_SPECULATE` is run-only by its prefix (06).
5. **Open decision 11 (edit reuse)**: answered by design; the remaining limit is the front end's
   global numbering (open question 2).

**05's requests from the draft are met by 05's revised plan:** R1 (a failed link leaves no trace:
05 Design 9 step 2, a `ResourceTracker` per link, removed on failure); R2 (three separate stages
and `LazyEngineOptions::unitCache`: 05 Design 5 and 12); R3 (deterministic module name
`eco-unit-<head>`: 05 Design 5). One request remains, still not a requirement (M29: 13 lands
after 05 and makes the change itself in step 6.3 otherwise):

- R4 (to 05). Let `linkAndPublish` tell a failure that left nothing linked (03's per-unit check,
  `linkObject`) from one after the link (the ledger, the initialisers), for example with the error
  class `LinkLeftNoTrace` of Design 8; and consider running the ledger's check before the link
  (it needs only the report), so that every failure before the slot stores leaves no trace.

**06's requirements on 13 are met:** the speculative lookup is in `LazyEngine::produceHeld`,
between `buildUnitModule` and `lowerUnitModule`, `why = Speculative` (hit -> a `HeldUnit` without
lowering, `cache=hit` in its `spec` row): Design 1, step 6.2; `HeldUnit` gains `UnitCacheKey` and
the hit flag: step 6.2; `cache.linked` is called in `publishHeld` only after `linkAndPublish`
succeeded (never-called units are never stored): Design 1, JITC_003, test
`speculation-store-after-link`; a held hit whose link fails follows the load-failure rule:
Design 8, test `held-entry-fails-to-load`; links of held units are always on the demand thread
(thread 0) after `main`: Design 1, 8; seeding uses `LazyEngine::seedSpeculation(units)` (no queue
key, no extra state), kept optional and built only if step 9.6's estimate says so: Design 10.3,
step 10a; the speculative job's `cancel` reaches `lowerUnitModule`: Design 1. The preload decision
is measured with speculation on: step 9.6. `--speculate` and `ECO_RUN_SPECULATE` are not in the
key (Design 4.5).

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
   by input digest is a different question. Recommendation: none in this series; step 9.1's warm
   time to `main` shows how large that share of a warm start is. The plan assumes no pipeline
   cache.
4. **Network file systems.** The cache is off on them (Design 6). Options: keep it off; add a
   run-only override `ECO_RUN_CACHE_NETWORK_FS=1`. Recommendation: off, no override, until a user
   asks. The plan assumes off.

## Notes

- 2026-12-15 lazy rewrite: spikes under `/tmp/claude-1000/s/431616078055/scratchpad/jit-series/
  lazy/11/`: `fsbench.cpp` (40,000 entries; `fsbench-40k.txt`), `fscold.cpp` (20,000 entries,
  cold strategies; `fscold-20k.txt`), `xfsz.cpp` (thread-local `SIGXFSZ`; `xfsz.txt`). Earlier:
  `jit-series/11/spike/` (build ID, hash costs), `jit-series/final/11/fc.cpp` (field count).
- Step 0, step 6.0's name mapping, step 6.3's change (if any), step 9 and step 10 results go here.

## As built (2026-12-17)

Implemented on `devbox-i5-12600h` (12 cores), `build` preset, LLVM assertions ON. Evidence in
`/tmp/ecorun/13/`. The prerequisites as found (step "Before starting"): 11 landed (JITLink the
default on Linux x86-64), 12 landed (inline TLS under JITLink), `kDefaultSpeculatePolicy` `plan`,
`kDefaultJitThreadsCap` 8.

### Deviations from the text above

1. **No `__has_include` and no `requires` probes.** 11 and 12 landed, so `EcoProgramLoader.cpp`
   includes `EcoJITLink.h` and `EcoJitTls.h` directly and the field counts are plain numbers. The
   structs as landed: `ObjectLoweringOptions` 7 fields (05's four plus 11's `functionSections`,
   `dataSliceGlobals` and 12's `jitInlineTls`; all keyed but `verbose`), `UnitRequest` 3,
   `EcoObjectCodegenOptions` 3 (05's `useInitArray` and 11's `functionSections` beside
   `dwarfUnwindAlways`; all keyed), `EcoBackendJob` 18 (with 06's `cancel`, classified in
   `EcoUnitLoweringKey.cpp`). `engineKeyFacts` calls `selectJITLinker` and `decideHostTls`, the
   functions `loadProgram` calls.
2. **05's lazy call-form version is keyed** (05's requirement): `kLazyCallFormsVersion`
   (`EcoUnitLoweringKey.h`), the line `lazy-call-forms=1` written by `appendCodegenKey`.
3. **Data slices are entries of their own.** Under JITLink the data unit is several objects (11);
   each slice (`eco-data.<k>`, its own module and digest) is one entry of kind data, looked up,
   stored and linked as the slices are (together, by `linkDataObjects`). Its pre-link check is
   per slice: no bodies, and the object defines every non-local global its slice module defines.
   So `HeldUnit` gains `std::vector<HeldCacheEntry> cached` (key, hit flag and, for slices, the
   facts encoded at production) instead of one `key` and `hit`; `UnitCacheKey` gains
   `objectName`, the buffer identifier a hit's object gets (the linker and the unit log name
   objects by it).
4. **`LinkLeftNoTrace` already existed** (05), and 05 runs the GC-leaf ledger check before the
   link, so every failure before the slot stores but "no address for a body" is a
   `LinkLeftNoTrace` and is retried after a cached object failed; the retry lowers with the keys
   computed (`CacheUse::KeyOnly`) so the fresh objects are stored.
5. **No `std::atexit` in the cache.** `eco-run`'s `finishRun`, which runs on every exit path (its
   own `atexit` handler and after `runProgram`), calls `Cache::processExiting()`: it sets every
   writer's flag without a lock, writes the report's `exit` line and returns the pending count
   for the `--verbose` summary. Same behaviour as Design 7's `onExit` for eco-run, and no new
   `atexit` reaches the TLA canary's `F.atexit` pin.
6. **Report writes never raise SIGXFSZ** (found by `file-size-limit`): under `RLIMIT_FSIZE` a
   report line written on a compile thread would have killed the process. `writeLine` blocks
   SIGXFSZ around its one `write` and takes back the signal that write raised.
7. **Test seams** are methods compiled only with `ECO_RUN_CACHE_TESTING`
   (`setTestHookBeforeUnlink`, `setTestHookBeforeWrite`, `evictNowForTest`, `waitIdleForTest`),
   not public `std::function` members; the shipped `EcoRunCache` has none.
8. **The environment check** (`check-run-cache-env.py`) scans `EcoRunCache` as a loader archive too,
   adds `EcoNativeLowerCheck.cpp`, `eco_jit_link_bench.cpp`, `JarWriter.cpp` and `EcoJvmDriver.cpp`
   to `HOST_ONLY`, classifies 06's three memory-admission reads (`EcoSpeculation.cpp`) as
   run-only read sites, and exempts `ECO_RUN` from rule 1 in `EcoNativeDriverStatic` (09's
   launcher `EcoRunLaunch.cpp` is compiled into that archive; no lowering code reads it).
9. **E2E adaptations** (`run_cache_test.py`, 29 cases with 12's): `held-entry-fails-to-load`
   breaks the last called unit whose object names an `eco_` runtime symbol (the very last one
   may call only slots); `file-size-limit` allows entries that fit under the 1 KiB limit (Hello
   has some) and requires them to verify; the `ECO_JIT_EAGER=1` row of `key-components` expects
   the lazy run's keys to hit (eager also looks up units the lazy run never called);
   `input-rewritten-during-runs` replaces the file by rename (an in-place rewrite can be read
   torn and fail to parse, which has nothing to do with the cache); `eviction` and
   `evict-while-running` use `ECO_JIT_UNIT_MAX_OPS=0` so three small programs exceed 1 MiB. In
   the five `held-entry-fails-to-load` runs the unit's `spec` column was `held` every time (the
   speculative lookup took the corrupted entry first; the demand-lookup order was not observed).
10. **run-eco-run-tests** gains a seventh argument, the cache tool, and counts the cache cases.
11. **The last-run record of a short run is partial**: it is written when the writer is first
    idle and then at most once a second; Hello's run ends before the second write, so its record
    holds the first idle point's units (prefetch reads what is there).
12. **Step 10: neither seeding nor preload was built** (see Step 9 below).
13. **09's `handover-state` CLI case** (run for the first time by the bootstrap of 2026-12-17)
    failed in the build environment only: the spy saw descriptor 5 and a SigIgn without signal 33,
    both inherited from the build tool's environment (from an interactive shell the case passes).
    The case now compares the descriptors with those of a plain child of the script, and the
    ignore masks without glibc's internal signals 32 and 33 (glibc installs its own handler, which
    the exec resets). A test fix, not a product change.

### Steps

- Step 0 (MLIR determinism): items 1-2 evaluated by `deterministic-keys` and `cold-then-warm`
  (two Stage 1 builds give the same keys, so the same unit modules); item 3 with the bootstrapped
  `eco`: the bootstrap's Stage 8c fixed point (`eco-compiler-boot == eco-compiler-boot-2`) shows the
  native front end's MLIR stable across two builds of the compiler. GO.
- Step 1: done; `eco-run --verbose` prints `eco-run: cache: build id 1842fcf2...` equal to
  `readelf -n` (40 hex digits, case `build-id`). Static musl and macOS: UNVERIFIED.
- Steps 2-8: done (files listed in the report). Step 8's `MakeModeTest` row passes in `elm-tests`
  (22,704 + 918, 0 failed); `run-eco-run-cli-tests` 23/23 with `cache-warm`, on the bootstrapped
  `eco` of 2026-12-17 (after the `handover-state` test fix, deviation 13).
- Step 9: see "Measurements" below: under external load, information only; every timing rule
  `not evaluated`.
- Step 10: not built (no estimate could be taken: step 9.6 needs unloaded compiler runs).
- Step 11: JITC_001..003 added (`grep -c ';JitCache;'` 3, six fields each); docs/options.md
  (`ECO_RUN_CACHE`, `ECO_RUN_CACHE_MAX_SIZE`, `ECO_RUN_CACHE_REPORT`) and
  `design_docs/theory/backend/native-drivers.md` (one paragraph).

### Measurements (2026-12-17)

01's history folder `local-dev/bench-run-history` was removed by the user on 2026-12-17 (with the
start-up sessions this plan took there, `20261217-072338-l13-cold` and `20261217-075332-l13-warm`,
which are lost), and the host rebuilt the container image (LLVM without assertions) meanwhile, so
the machine was under external load (1-minute load 4-20). By the master's ruling only one
functional cold/warm pair was taken, **under external load, llvm_assertions=ON: information only**;
every timing rule of this plan (step 9.2's targets, 9.3's entry-kinds rule, 9.4 edit reuse on the
compiler, 9.5 cold page cache, 9.6 the seeding and preload estimate, 9.7 A2 on a hit, the exit
delay) is **not evaluated: to be taken after the container restart on LLVM without assertions**.

The script is `benchmarks/eco-run-cache-measure.py` (in the repository, so it survives the
restart). Method: per program and configuration, 5 runs (`REPS`), the median reported; each run
with `--report-lowering` and `ECO_LOWERING_STATS_CSV`, so the time to the guest's main and the cache
sub-phases come from eco-run's own report, and the wall time is the process's exit as seen by the
script. Configurations: `before` (an eco-run without the cache, `ECO_RUN_BEFORE`), `nocache`
(`--no-cache`), `cold` (a fresh empty cache directory per run), `warm` (a cache filled until a run's
report has only `linked ... hit` lines, at most 4 untimed fills); each with speculation at its
default and with `--speculate=off`. `-O0` for `*-dev.mlir`, `-O2` for `*-opt.mlir`. It refuses to
start above a 1-minute load of 1.5 (`FORCE=1` runs anyway, information only) and records the load
of every row. To take the rows after the restart (unloaded machine, one at a time):

```sh
# MLIR, as 01's harness made it (Stage 1; dev and optimized mode)
mkdir -p /tmp/m && cd /tmp/m && cp -r /work/examples/system sys && cp -r /work/examples/benchmarks bench
for p in "sys Hello hello" "bench Bench bench"; do set -- $p
  (cd $1 && node /work/compiler/bin/index.js make src/$2.elm --local-package eco/system=/work/system-kernel \
     --local-package eco/experimental=/work/experimental-kernel --output=/tmp/m/$3-dev.mlir)
  (cd $1 && node /work/compiler/bin/index.js make src/$2.elm --optimize --local-package eco/system=/work/system-kernel \
     --local-package eco/experimental=/work/experimental-kernel --output=/tmp/m/$3-opt.mlir); done
# step 9.1/9.2 on Hello and Bench (bench/list, bench/ep1), both levels
OUT=/tmp/m/out python3 /work/benchmarks/eco-run-cache-measure.py l13 hello:/tmp/m/hello-dev.mlir: \
  hello:/tmp/m/hello-opt.mlir: bench-list:/tmp/m/bench-dev.mlir:--list bench-list:/tmp/m/bench-opt.mlir:--list \
  "bench-ep1:/tmp/m/bench-dev.mlir:expr-parser --warmup 0 --runs 1" \
  "bench-ep1:/tmp/m/bench-opt.mlir:expr-parser --warmup 0 --runs 1"
# the compiler (bootstrapped): --version, and making Hello in a copy of examples/system
REPS=1 OUT=/tmp/m/outc python3 /work/benchmarks/eco-run-cache-measure.py l13c \
  compiler:/work/build/compiler/build-kernel/bin/eco-compiler-boot-opt.mlir:--version
```

**The functional pair taken (under external load, 1-minute load 6-7, llvm_assertions=ON:
information only; `/tmp/ecorun/13/meas/l13f.csv`, `l13f.log`, one run each, -O2, optimized-mode
MLIR):** every run printed the same output (`Hello World!`; Bench's table header); the warm caches
settled after 2 fills (Hello 26 entries, Bench `expr-parser` 144). Wall time to exit, speculation
default: Hello 0.60 s before 13, 0.33 s `--no-cache`, 0.35 s cold, 0.10 s warm; Bench `bench/ep1`
7.75 / 6.91 / 5.97 / 2.62 s. Time to the guest's main barely moves (Hello 0.067 / 0.060 / 0.066 s,
Bench 2.38 / 2.79 / 2.23 s): it is parse and the MLIR pipeline, which the cache does not skip (open
question 3). Summed over compile threads, the warm run's digest + lookup + check was 17.5 ms on
Hello and 192 ms on Bench (digest 179 ms of it); the timing targets of 9.2 are not evaluated.
Earlier, at load 1.5, Hello -O2 `--speculate=off` over 10 alternating runs: cold 391.7 ms, warm
58.6 ms, `--no-cache` 380.9 ms (medians, an inline check while developing, information only).

(`eco-compiler-boot.mlir` is the compiler's optimized-mode MLIR; copy it to a name ending in
`-opt.mlir` so the script runs it at -O2.) Step 9.2's targets read the `digest_ms`, `lookup_ms`,
`check_ms` columns of `warm` and `cold` rows with `--speculate=off`; the exit delay compares the
`cold-off` and `nocache-off` `wall_s` medians; 9.3 reads `data_cache_ms` against the cold run's
data-unit lowering.

### Gates (2026-12-17, each once, under external load; `/tmp/ecorun/13/legs.log`, logs in `/tmp/ecorun/13/legs/`)

elm 1935/1935 (default, `ECO_GC_WALK_CHECK=1`, `ECO_JIT_EAGER=1`, `ECO_JIT_UNIT_MAX_OPS=0`,
`ECO_JIT_TLS=0`, `ECO_JIT_LINKER=rtdyld`); stress 115/115 (default, tiny nursery, rtdyld); codegen
527/527; eco- 670/670; port 38/38; Jit 76/76; Tls 46/46; Unit 46/46; StackMap 50/50; StackUnwind
14/14; StackWalkCheck 6/6; EcoRunLaunch 18/18; `run-eco-run-tests` 97 cases, 0 failed (68 before +
`cache-switches` + 29 `eco-run/cache-*`; re-run after the writer fix below: 97/0,
`legs/run-eco-run-tests-2.txt`); `run-eco-run-front-tests`, `run-eco-run-controls` rc 0;
`TEST_FILTER=eco-divergence/ run-jit-run-e2e-quick` 6/6, and with
`ECO_RUN_EXTRA_FLAGS=--cache-dir=...` cold 6/6, warm 6/6, warm with `ECO_GC_WALK_CHECK=1` 6/6 (233
entries); `run-eco-unit-digest-test` 10/10; `check-run-cache-env.py` rc 0 and its fixture test
11/11; TSan scheduler driver `ok`; `check-jit-symbols`, `check-private-unwind`, the TLA canary, the
kernel licence check rc 0; AOT objects hash-identical to 12's. `run-eco-run-cache-test` failed
`RaceSameKey` once (one file left in `tmp/`): the writer marked itself idle before its idle work
(the last-run record's temporary file), so the test's wait returned early. The writer now counts as
busy through its idle work; 32/32 after (`legs/cache-unit-2.txt`). `elm-tests` 22,704 + 918, 0
failed. The JIT E2E suite, `stress-test` and `ecoc` pass no cache (05's hosts), so their "warm" legs
are the quick leg's with a cache dir.

### 13 review fixes (2026-12-17, restart round, LLVM without assertions)

The review of the cache code (K1-K13, 7 minor findings and 6 notes) was handled as its own round
after the restart. Each finding was checked against the code first; every fix has a test that
fails on the code before it (new tests built against the unfixed library:
`/tmp/ecorun/r1/kfix/before/before-out.txt` 9 failures, `before-digest.txt` 3, the E2E cases
`/tmp/ecorun/r1/kfix/before-e2e.txt` 3; the K12 fixture `k12-fixture-before.txt` 10). The engine
key header is now `eco-run-cache-key=3` and the facts header `eco-unit-facts=2`, so no entry
written before these fixes can be hit. This corrects Design 4.5-4.7, 5.3, 9 and 11 where they
differ; the invariant rows quoted under "Invariants and documentation" are the old text (the CSV
has the new).

| id | finding | outcome | test |
|---|---|---|---|
| K1 | a FIFO at an entry or record path blocks `open` | fixed: every name opened for reading (lookup, prefetch, the record, the stamp) uses `O_NONBLOCK`, then `fstat` refuses a non-regular file; prefetch skips one | `EntryFifo` (miss `rejected:not a regular file` within 2 s, FIFO removed), `RecordFifo` (opening the cache and `lastRunHeads` return at once) |
| K2 | lowering reads `ECO_*` when it runs, the key at start | checked: no `setenv`, `putenv`, `unsetenv`, `clearenv`, `chdir`, `fchdir` or `current_path(...)` setter in `elm-kernel/`, `eco-kernel/`, `system-kernel/`, `experimental-kernel/` or `runtime/src` reachable by a guest (only `MaxLoader.cpp`'s `MODULAR_*` names, the link bench, `eco-boot`; `Spawn` changes directory in the child only). Freezing the switches is not contained (dozens of `getenv` in passes), so the store re-checks: `Cache::linked` recomputes the keyed `env:` lines from the live environment (`keyedEnvironment(processEnvironment())`) and, if they differ from the engine key's (`EngineKey::envLines`) or a bypass variable appeared, skips the store (`store-skipped: environment changed`) and stores nothing more in the run. No file lines remain to recompute (K3) | `StoreSkippedAfterEnvironmentChange` |
| K3 | `ECO_CAP_INLINE_LIST` is read at every lowering, keyed at start | fixed: a bypass variable; the FILE class and `file:` lines are gone (`EcoRunCacheEnv.def`, `docs/options.md`) | `KeyBypassPresence`, E2E `key-components` (off line, no lookups) |
| K4 | an entry over this run's cap was unlinked | fixed: `miss too-large`, the file stays; a file too small to be an entry is still rejected | `EntryAboveThisRunsCap` (3 MiB entry, 1 MiB cap: miss, kept; 1 GiB cap: hit) |
| K5 | a hit dropped the unit's warnings | fixed: facts section `diagnostics` (0 or 1 escaped string), printed on a hit as on a miss | digest `FactsRoundTrip`, `FactsHostile`; E2E `warm-prints-warnings` (fixture `test/eco-run/mlir/lowering_warning.mlir`, an assembler `.warning`: warm stderr equals cold) |
| K6 | any failed link deleted every hit of the unit | fixed: `implicatedHits` in `EcoLazyEngine.cpp`: none when the slab is full (`CodeSlab::kExhaustedPrefix`); else the hits whose object the error names, none when it names only fresh objects; else all hits. The deletion waits for the fresh relink and is skipped when it fails with the same text | E2E `slab-full-keeps-entries` (fixture `large_constant.mlir`, 4 MiB constant, `ECO_RUN_CODE_SLAB_MB=1` on a warm cache: no `load-failed`, entries unchanged, next run all hits); `relink-after-failed-load` still deletes the broken entry |
| K7 | clean-up only after a store; cap over this binary's tree | fixed: steps 1 and 3 (`cleanup`) run once per run at the writer's first idle whether or not it stored; step 4 (`evictToCap`) counts the entries of every build tree in the directory (the plan's "1 GiB per cache directory", decision 11 (a)) and never removes one this run used | `CleanupWithoutStore`, `CapCountsEveryTree` |
| K8 | no field-count guard on `PartitionWorkerInfo`, `LazyUnitNames` | fixed: `static_assert`s (6 and 3 fields) with each field classified | compiles; `KeyFieldCounts` |
| K9 | `env:` names were not escaped | fixed: names escaped like values | `KeyTextOrderAndEscape` (a name with a newline) |
| K10 | owned names joined by 0x1f before escaping | fixed: each name escaped, then joined | digest `RequestKeyInjective` |
| K11 | paths re-resolved after the checks | fixed: `Cache::open` opens `<D>` once, checks owner, mode and file system on that descriptor; every later operation is `openat`/`renameat`/`unlinkat`/`mkdirat`/`fstatat`/`utimensat`/`fdopendir` relative to it; directories listed with `O_NOFOLLOW` | `DirSwappedAfterOpen` (the directory renamed and replaced after open: the store lands in the checked one) |
| K12 | rule 4 counted only `ifstream`, `getFile`, `fopen` | fixed: streams, `::open`/`openat`/`::read`/`pread`, `MemoryBuffer::getFile*`/`getOpenFile*`/`getFileSlice`, `fopen`/`popen`, `mmap`, `std::filesystem::*` (`#include` lines not counted). New sites classified: `EcoBootConfig.cpp` 1 (tool presence), `jvm/EcoJvmNativeAPI.cpp` 1 (runtime jar), `EcoLazyEngine.cpp` 2 (unit log output files), `CodeSlab.cpp` 1 (anonymous mapping) | fixture 22 cases (10 new API cases, one `#include` case) |
| K13 | weak E2E checks and missing rows | fixed: the two `or True` checks are real (`edit-reuse` -O0 needs a data hit; `corrupt-entry` needs a fresh `linked miss`); `key-components` adds `-O3` and `ECO_JIT_LINKER=rtdyld` rows and reads the last-run record to prove the driver's key text holds the row's value (`optLevel`, `unitMaxOps`, `env:`, `inline-tls`, `jit-linker=rtdyld`, `dataSliceGlobals=0`; default `jitlink`, non-zero); `racing-processes` drains the pipes with `communicate()` | E2E as listed |

Also: `EcoRunDriver.cpp` takes the environment from `cache::processEnvironment()`; the unit test
opens caches under the process environment (`processEngine()`), as `eco-run` does.

Results (each once; `/tmp/ecorun/r1/c/legs.log`, logs in `/tmp/ecorun/r1/c/legs/`): cache unit
39/39 (32 + 7; the first run failed 6 cases because the test opened caches under a fixed
environment that the new store check saw as changed; test fixed, `cache-unit-2.txt`); digest
11/11; `run-eco-run-tests` 99 cases, 0 failed (+ `cache-warm-prints-warnings`,
`cache-slab-full-keeps-entries`); Jit 76/76; Tls 46/46; Unit 46/46; elm 1935/1935 default and
rtdyld; stress 115/115; stress tiny nursery 113/115 (the two socket timeouts of the restart round,
unchanged and not this round's: see the index's restart round); `run-eco-run-controls` 9/9;
`run-eco-run-cli-tests` 23/23 (`eco` not relinked: it links no file these fixes touch); TSan
scheduler driver `ok`; env check rc 0, fixture 22/22; TLA canary and licence check rc 0; AOT
objects identical to the restart round's.

### Requirements on later plans

- **14 (tiering):** runs with `--no-cache` (Design 14); a re-lowered tier keys its objects with a
  level line added to the unit's key. **14 and 15 cannot assume `local-dev/bench-run-history`
  exists** (removed by the user on 2026-12-17); where the history lives long-term is the user's
  decision (open). Until then measure with `benchmarks/eco-run-cache-measure.py`-style scripts and
  keep raw output under `/tmp`.
- **15 (tooling and release):** document `--cache-dir`, `--no-cache`, `ECO_RUN_CACHE`,
  `ECO_RUN_CACHE_MAX_SIZE`, `ECO_RUN_CACHE_REPORT` (Design 6, 11) on `docs/eco-run.md`; cached units
  reach the object listeners through `linkAndPublish` like fresh ones; the static musl release must
  carry a build ID (`LINKER:--build-id=sha1` is in `EcoRun.cmake`; check `eco-run --verbose` prints
  it there, Design 3's `__ehdr_start` fallback if not); the macOS `LC_UUID`, `MNT_LOCAL` and
  `F_RDADVISE` paths are unverified. Any new field of `ObjectLoweringOptions`,
  `EcoObjectCodegenOptions`, `UnitRequest` or `EcoBackendJob` must be classified in
  `EcoUnitLoweringKey.cpp` (a static assertion fails otherwise), and any new `ECO_*` read by
  lowering or the loader must pass `check-run-cache-env.py`.
- **Any plan that changes `applyLazyCallForms`** raises `kLazyCallFormsVersion`.

### Open items for the user

- Where 01's benchmark history lives from now on (it was under `local-dev/`, removed 2026-12-17).
- Open decision 11 (a)-(d): taken as recommended: cap 1 GiB per directory, global numbering
  accepted (edit reuse measured on Bench-sized programs only: one code miss for an `Int` literal at
  -O0), no pipeline cache, off on network file systems with no override. The cache is on in
  `eco run` by default (09 always passes `--cache-dir`).
