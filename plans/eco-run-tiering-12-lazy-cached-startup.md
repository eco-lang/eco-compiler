---
status: done
updated: 2026-12-20
---

# `eco run` tiering step 12: lazy and cached JIT start-up

User ruling U10 (2026-12-20): "Now write a new step 12 for the plan - lazy and cached JIT start up."
User ruling U11 (2026-12-20) reshaped it: its purpose is to reduce start-up time as far as possible,
measured on ONE benchmark (the Hello build, below) throughout development, with every other
benchmark moved to one final round; the sub-steps are in implementation order with the likeliest
savings first; a short report follows each technique as soon as it is measured.

User ruling U12 (2026-12-20): "Yes, keep the check and add the background-thread form": the
up-front external-name check stays, and S10 moves its work to a background thread joined before
`main` (C7, B4).

User ruling U15 (2026-12-20), Open decision 7: option (a), "wait for the write": `finishForExit`
waits only while the program-item serialiser writes the module item (at most one write); the plan,
facts and externs items stay cancellable. JITC_003 is amended with S4.

Coordinator ruling R-B36 (2026-12-20), the S4 fill-run budget: the module bytecode is written
straight into the cache's temporary file (no second in-memory copy of the item), built in S5.
Whatever overshoot of the fill run remains after that is **accepted** (one fill per program and
build). Measured in S5: `H-fill` wall 25.05 s against S6's 25.27 s (within budget), peak RSS 3.74 GiB
against 3.47 GiB (+7.7 %, over the 5 % budget, accepted): MLIR's bytecode writer holds its own
section buffers until it emits, so streaming the output saved only about 20 MB.

**Schedule (U11): implemented after step 11 lands.** Step 11 (lazy loop entries) is being built in
the same tree now and edits `EcoLazyEngine.cpp` (`start`, `request`, the tier job), the swap page and
other JIT files. The implementer of step 12 starts only after step 11's report
(`/tmp/ecorun/tier-build/reports/step11.md`) exists, and first re-reads every file step 11 changed
(`EcoLazyEngine.cpp` in particular; list them with `GIT_DIR=/tmp/ecorun/shadow.git
GIT_WORK_TREE=/work git diff --stat` against the commit before step 11). Every file:line below was
read on 2026-12-20, before step 11 landed and partly while it was being edited: treat line numbers as
pointers to re-find, not as facts.

This file is a plan only: nothing in it is built yet. Another agent implements it from this file
alone, after re-reading the code it cites.

House form (index, "Rules for every sub-plan"): Goal; Non-goals; Depends on / provides; Current state
(verified, file:line); Corrections to the analysis given to the user; Design; Sub-steps (S0 first, then implementation order, likeliest savings first); The benchmark;
Tests; Correctness gates; Measurement; Acceptance; Invariants and documentation; Risks; Removal list;
Open decisions for the user; For the index. In this plan the tests sit in each sub-step (there is no
separate Tests section) and Measurement is "The benchmark" plus "Final measurement round".

Terms used throughout:

- **Start-up**: everything from process start to the guest's `main` (`eco-run: process start to guest
  main`, recorded by `beforeMain`, `EcoRunDriver.cpp:238-249`).
- **Prepared set**: what start-up computes from the input before any unit is lowered: the
  post-pipeline module (frozen after `compactCalls`), the unit plan, the base-level split facts and
  the list of external declaration names; later in the run also the `kTierUpLevel` split facts.
- **Program key**: a digest naming one prepared set's inputs (Design A1).
- **Set id**: BLAKE3 of the stored module item's payload; it ties every other stored item of a set
  to the exact module it was computed from (Design A3).
- **Manifest**: per program key and set id, the map from (kind, unit or slice, request digest) to the
  unit cache's entry key (Design A4).
- **The Hello build**: the step-10 workload W3: the self-hosted compiler
  (`/tmp/ecorun/tier-build/keep/tier00/compiler.mlir`, 15,652,177 bytes of bytecode, 6,473,215 ops
  after the pipeline, 81,945 functions, 74,818 units) run by `eco-run --optimize` to build
  `src/Hello.elm` of a fresh copy of `examples/system`. It is **the benchmark** of this step (U11);
  its exact command and arms are in "The benchmark". **The self-compile**: W1, the same compiler
  building itself; measured only in the final round.
- **Time to `main`**: the report row `eco-run: process start to guest main` (also printed by
  `--verbose` as `eco-run: guest main after <n> ms`). **Total wall**: `/usr/bin/time`'s elapsed time
  of the whole run (start-up + lazy pauses + the guest's own work + exit).
- **Lazy pauses**: the report row `eco-run: lazy pauses`: the main thread's waits at first calls of
  units not yet linked, summed (Current state 1).
- **Technique**: one lazy or caching change that is measured on its own (sub-steps S1, S4-S10).

---

## Goal

Reduce start-up time as far as possible (U11), measured on the Hello build: the time to `main`
(18.24 s today) and the Hello build's total wall (31.60 s by `/usr/bin/time`; the report's `process
start to exit report` row reads 31.47 s, which is start-up plus 12.66 s of lazy pauses plus about
0.57 s of the guest's own work; the last 0.13 s is the exit after the report). These are step 10's
first pass (`A3p1-new`), the slowest of its three: the passes read 17.98-18.24 s to `main` and
31.23-31.60 s wall (R-B23's Hello median 31.25 s). Start-up is paid again by every run of a large program. The pauses are
in scope as far as start-up work removes them (the cache's warm path and the manifest turn first-call
lowering into object loads); making cold first calls cheaper by changing how units are lowered is not
(Non-goals; B5). Two ways that complement each other:

1. **Cheaper and lazier start-up (part B)**, for first runs and for every run after an edit (under
   `eco run` every run after an edit is a first run, since the program key changes): stop doing
   eagerly what only some runs need (symbol definitions for 81,945 functions, the split facts' whole
   graph) and stop doing slowly what must stay eager (the data unit: about 7.3 s today).
2. **A start-up cache (part A)**, for warm runs of an unchanged program: store the prepared set under
   a program key, so a warm run skips parse, verify, the closed-world pipeline, the plan and the
   facts; and store a manifest, so a warm run's unit-cache hits skip building and digesting unit
   modules.

The objects a run lowers and links must stay byte-identical to today's, and a cache must never
change a run's output (Correctness gates). Every run's output and exit status must be unchanged.
Time is never bought with correctness: a technique that fails a correctness gate is fixed or
removed, whatever it saves.

## Non-goals

- **Lazy data and lazy global initialisation.** `__eco_init_globals` evaluates every initialiser
  before `main`, and every code unit reaches the data unit's globals by PC32 (index 3.1.1 item 7,
  user ruling M33i of `plans/eco-run-jit.md`: "data is never lazy"). What laziness would take: CAFs
  as thunks evaluated on first access (a change to Elm's evaluation order as observed through
  `Debug.log`, crashes and effects at initialisation), a codegen change for every global load, and
  new heap invariants for thunked globals. Not cheap; out of scope. Part B instead makes the eager
  data unit fast (B1).
- **The per-unit MLIR pipeline** (running the per-function passes on a unit at its first call). It
  reverses user ruling M32 (1) ("parsing, verification and the whole-program MLIR pipeline stay up
  front; only the LLVM work is lazy") and needs the whole-program analyses redesigned (Current state
  7). This plan records the findings (Design B5) and proposes it as a separate later step, on the
  user's word only (Open decision 1).
- **Cross-run hotness prediction** stays forbidden (index Part 1, Non-goals: "hotness is static and
  in-run only") for step 12; `plans/jit-runtime-opt-02-cached-profiles.md` adds prediction under U15. Caching the prepared set is not hotness prediction: the set is a deterministic
  function of the program and the settings, it is the same whatever the earlier run did, and it says
  nothing about which units are hot. The cached tier facts are used only once a unit is hot in this
  run (HEAP_106's facts build, at the same moment). Manifest entries of kind `hot` are consulted only
  inside a tier job, after the unit became hot in this run (JITC_001's rule for `HotUnit` lookups);
  nothing is prefetched into code, preloaded, seeded or queued on the strength of an earlier run.
- A snapshot of the linked JIT image or of the process (addresses are per process: slab, stubs,
  runtime symbols, TLS offsets).
- Changing AOT output (`eco make`): objects byte-identical, as in every plan of the series.
- macOS, Windows, static musl checks beyond what the series already holds (they need CI).
- Skipping MLIR verification of an untrusted input. The cold path keeps parse + verify of the input
  (Correction C14).

## Depends on / provides

**Depends on:** steps 00-10 as built (R-B23 to R-B26), user ruling U8 (both modes tier), plan 13 of
the JIT series (the unit cache, JITC_001-003), 07 (hot entries), and **step 11** (lazy loop entries,
U9), which lands first (U11 schedule): it edits `EcoLazyEngine.cpp` (`start`, `request`, the tier
job), the swap page (a lazy layout and its symbols under the new test values `lazy`, `lazy-check`,
`lazy-only`) and takes CGEN_110 and HEAP_108. Step 11 changes no default, so the Hello build's
figures should not move with it; S0 measures the baseline on the tree as step 11 left it. The two
plans share no design element. Step 12 leaves the swap page and its symbols as step 11 left them
(test hosts only).

**Provides:** the start-up timer rows and the baseline (S0); a fast eager data unit (B1); the program
cache and the manifest (A1-A4); lazy stub, slot and counter symbols (B2); conditional background
module load (A5), lazy base facts (B3); cached tier facts (A5); the start-up test switch and the
cache settle switch of the test hosts; one short report per technique; the final measurement round's
record; invariant rows JITC_005, JITC_006, CGEN_111 (reserved, added with S4) and amendments to
CGEN_106, CGEN_108, JITC_001-003, HEAP_106, SYS_009.

---

## Current state (verified 2026-12-20, with file:line)

### 1. The measured run

`/tmp/ecorun/tier-build/step10/meas/W3/A3p1-new/` (step 10's decision round, Hello build, `eco-run
--no-cache --verbose --report-lowering --optimize`, unit log on through the harness's
`ECO_RUN_UNIT_LOG`, `benchmarks/eco-run-tiering-detect/detect-run.py:186-188`): 31.60 s wall (`time`),
109.85 s CPU, peak RSS 3,524,072 kB. The report (`err`):

| row | time |
|---|---|
| process start to guest main | 18.24 s |
| MLIR parse + verify (2 calls) | 0.95 s |
| MLIR lowering pipeline | 6.81 s |
| JIT unit plan | 0.49 s |
| units lowered before main (2 units) | 0.23 s |
| Runtime start | 3.27 ms |
| lazy pauses (11,170) | 12.66 s |
| tier facts (`--verbose`) | 1.483 s |

The unit log gives the timeline the report does not (`u.objects.csv`, seconds from process start):
the stub block's row is written at **10.695 s**, the counter page's at **10.829 s**, the 30 data
slices are linked at **18.087 s**, units 0 and 1 are requested at 18.092 s and published by 18.241 s
(`u.events.csv`). So the untimed 10 s is:

| span | seconds | what runs there (code) |
|---|---|---|
| end of timed work (0.95 + 6.81 + 0.49 = 8.25 s) to the stub row | about 2.45 | `EcoJIT::create`, `registerRuntimeSymbols`, `expectExternalNames` (`EcoProgramLoader.cpp:262-268`); `LazyEngine::create` with the base split facts and the engine tables (`EcoLazyEngine.cpp:288-593`); in `start`: the unit log's tables, including `buildUnitRefs` over all 74,818 units (`:1072-1116`, **only because the unit log is on**); `StubBlock::create`, two `defineAbsolute` calls for 163,890 symbols, `describe` and `announceObject` (`:1119-1170`); also anything before the parse scope (LLVM initialisation, `chooseRunLevel`'s pre-flight, `openUnitCache`) |
| stub row to counter row | 0.13 | the counter page and **74,802 counter symbols** (`:1177-1196`) |
| counter row to the data link | **about 7.26** | the data unit: 30 slices, built, lowered and linked serially on one compile thread (`:1230-1240`, `produceDataSlices` `:817-874`) |
| data link to `main` | 0.16 | units 0 and 1 (`:1241-1266`), `Runtime start` |

The split of the first 2.45 s is not known; S0 measures it.

**After `main`** (same `err`): the run reaches `main` at 18.24 s and its exit report at 31.47 s, so
13.23 s pass after `main`, of which 12.66 s are lazy pauses and about 0.57 s the guest's own work and
exit. The pause count, 11,170, is the number of units linked after `main` (`units lowered after
main`: 11,170, 28.47 s summed over threads), not the number lowered on demand: speculation compiled
13,132 units ahead (36.28 s summed job time), of which 7,529 were then called (`speculative units
used`) and 5,603 never were (16.99 s). The unit log's `call` rows split the pauses by their `spec`
column (`u.events.csv`, pause = `released_s - request_s`, summed): **6,253 `held`** (speculation had
the object ready; the pause only linked it): 1.10 s; **1,276 `joined`** (speculation was still
lowering the unit; the main thread waited for that lowering): 3.06 s; **3,641 `none`** (lowered on
demand by compile thread 0 at -O0): 8.16 s; 12.32 s in all against the report's 12.66 s (the two
measure the wait from slightly different points). So demand lowering, not linking, is most of the
pauses. `JIT link + load` is 2.46 s over 11,173 links (the data unit's and the two start-up units'
links among them; with a cache the same row also takes the digest, lookup and check time,
`cacheLookup` `EcoLazyEngine.cpp:759-766`, so it is not comparable between cache and no-cache
arms); the longest pause 211 ms. 8 compile threads (`--jit-threads` default: the CPUs, at
most 8; this machine has 12), speculation `refs`, 2 tier threads, 34 units tiered, tier facts 1.483 s
on a tier thread (off the main thread's path). 109.85 s CPU in all. The split above is not in the
report; it needs the unit log, so the benchmark's rows (no unit log, C17) do not show it, and S0's
`H-cold-log` arm records it again.

### 2. The start-up path

- `prepareProgram` (`EcoRunDriver.cpp:964-1087`): reads the input into private memory
  (`IsVolatile`, `:973-975`) inside a scope also named `MLIR parse + verify` (`:968-970`; hence the
  report's 2 calls), deletes it under `--delete-input` (`:983-989`; `eco run` hands over
  `eco-run-<Root>-<pid>.mlir` and asks for this, `EcoRunLaunch.hpp:186, 203-204`), chooses the level
  (`:1026-1036`), opens the unit cache (`:1040`, `openUnitCache` `:834-908`), calls `loadProgram`
  (`:1069`).
- `loadProgram` (`EcoProgramLoader.cpp:202-320`) calls `prepareLoweringModule` (`:147-200`: parse +
  verify `:165-172`; `runEcoToLLVMPipeline(closedWorldPipelineOptions())` `:177-182`;
  `prepareSplitSource` (= translation registration + `compactCalls`) and `buildUnitPlan` under `JIT
  unit plan` `:189-196`), then `EcoJIT::create` (`:262`), `registerRuntimeSymbols` (`:265`), the
  up-front `expectExternalNames(externalDeclarationNames(module))` (`:267`), `LazyEngine::create`
  (`:297`) and `start` (`:303`).
- `LazyEngine::create` builds the base split facts with `splitFactsParamsForLevel(optLevel)`
  (`EcoLazyEngine.cpp:315-320`), fills `programNames_` with every function's two names and every
  global's name (`:323-328`), the tier, counting and swap tables, the hot monitor and the scheduler
  (`:335-591`).
- `LazyEngine::start` (`:1036-1269`): the unit log tables (`:1072-1116`), the stub block and its
  symbols (`:1119-1140`), the three `JitCode` ranges (`:1146-1162`), the counter page (`:1177-1196`),
  the swap page under the test switch (`:1202-1220`), the data unit (`:1230-1240`), then start-up and
  pinned units in parallel (`:1243-1266`).

### 3. The data unit

`produceDataSlices` (`EcoLazyEngine.cpp:817-874`) runs on the one compile thread `runAll({data})`
gives it and loops over the slices **serially**. Each iteration calls `buildDataUnitModuleFor`
(`EcoUnitLowering.cpp:248-294`), which **clones every global definition of the program**
(`cloneUnitModule` with `withGlobals`, `EcoSplit.cpp:1080-1084, 1103-1105`), then demotes all but the
slice's globals to declarations (`EcoUnitLowering.cpp:265-278`), walks the module's symbol uses and
drops unused declarations (`:280-292`); then, with a cache, digests the slice module (`cacheLookup`
`EcoLazyEngine.cpp:731`), and lowers it (`lowerUnitModule`, `:846`). The slice count is known only
after slice 0's clone (`:836-837`). The other seven compile threads are idle during the whole data
unit: speculation starts after `main` (refs are built "on speculative thread 1 after main",
`:536-546`). Plan 13's warm run measured the data unit's 29 slice digests alone at 693 ms
(`plans/eco-run-jit.md:1396-1398`). The slices (configuration B, at most 2,000 global definitions
each) were first chosen because JITLink was slow on one big data object with LLVM assertions on;
the re-measurement on the compiler MLIR without assertions kept them for another reason: the
unsliced data object (A) raised JITLink's peak RSS 11-13 % above RuntimeDyld's, and B links the
data unit 40 % faster (0.48 against 0.80 s) (`plans/eco-run-jit.md` 11 step 0, "Verdict: GO with
configuration B", and open item 3 "JITLink slicing").

### 4. Stubs, slots and other absolute symbols

`StubBlock::create` writes 24 bytes per function (stub 8, lazy entry 16) plus one slot of 8 bytes
(`EcoStubBlock.h:14-27`): about 2.6 MB for the compiler. Then `start` builds 163,890 `(name,
address)` pairs and two `SymbolMap`s, interning every name (`EcoLazyEngine.cpp:1126-1138`;
`EcoJIT::defineAbsolute` `EcoJIT.cpp:709-720`), and announces `describe(fns)` (three symbols per
function) to every object listener (`:1139-1140`, `EcoJIT::announceObject` `EcoJIT.cpp:1014-1017`).
The counter page adds one absolute symbol per counting unit (`:1182-1189`). HEAP_101: "LazyEngine
start adds the three [ranges] before any program runs ... and nothing adds or removes a range while a
program runs": the stub block's code is one `Stubs` range, so it **cannot grow** after start without
amending HEAP_101. Symbols are looked up by name only when JITLink or RuntimeDyld link a unit (both
resolve through the LLJIT main dylib; `EcoJIT::lookupAll` `:1019-1043`); `LazyEngine::address` reads
the block directly (`EcoLazyEngine.cpp:1029-1034`).

### 5. External names

The per-unit check already exists: every link checks the unit's names outside the program against
the runtime table (`linkAndPublish`, `EcoLazyEngine.cpp:1553-1559`; `publishHot` `:1764-1769`). The
up-front `expectExternalNames` only moves a missing-kernel error before `main` (`plans/eco-run-jit.md`
3.1.1 item 5: "so a missing kernel is reported before main").

### 6. Split facts

`computeSplitFacts` (`EcoSplit.cpp:376-550`) builds the whole symbol graph (`symgraph::build`,
`:392`), op counts of every defined function (`:398-414`), solo callees, big `$cap`s, address-taken
flags, the `eco-list-chunks` bit (any edge to `eco_enable_list_chunks`, `:538-544`) and the non-symbol
ops. At the base level of a tiered run (-O0) `splitFactsParamsForLevel` turns imports, leaf copies and
solo stamps off (`:967-975`), so `cloneUnitModule` (`:1060-1125`) then needs only: the name lookup,
the out-edges of the owned functions, `extraRoots` (data unit) and the `eco-list-chunks` bit. The
base facts' whole graph is needed by `buildUnitRefs` (unit log, `start`) and `buildSpeculationRefs`
(right after main, on speculative thread 1, `EcoLazyEngine.cpp:541-546`; the default policy is
`refs`). The data unit needs the out-edges of every global definition (all of them are owned by
the data unit, `EcoSplit.cpp:1080-1084, 1100-1102`). The tier facts do **not** read the base graph:
they build their own facts at `kTierUpLevel`, everything again, serially on a tier thread (`prepareTier`, `:2177-2222`); step 09 measured 1.37 s on the
compiler, 89 % of it the symbol graph (0.82 s) and op counts (0.40 s) that the base facts already hold
(`plans/eco-run-tiering-09-tuning.md:718-731`; decision record 7.4, "fix A", not ruled). `buildUnitPlan`
walks every function again for its own op counts and call graph (`EcoUnitPlan.cpp:278, 359-363`).

### 7. The pipeline

`buildEcoToLLVMPipeline` (`EcoPipeline.cpp:81-205`). Every pass is an `OperationPass<ModuleOp>` that
parallelises over functions itself where it can (`forEachChunk`/`parallelFor`). From each pass's
source (grep of the anchor and of module-level creation; bodies not read in full: **partly
UNVERIFIED**):

| pass (report time) | module-level effect found |
|---|---|
| RCElimination (0.02 s) | none found (`RCElimination.cpp:31`) |
| EcoPAPSimplify (0.09 s) | reads the module's symbol table to rewrite calls (`EcoPAPSimplify.cpp:437-452`) |
| EcoCompareCaseRewrite (0.03 s) | declares `Elm_Kernel_Utils_cmp3` (`EcoCompareCaseRewrite.cpp:172`) |
| EcoUnconsFusion (0.04 s) | declares runtime functions (`EcoUnconsFusion.cpp:148`) |
| UndefinedFunction (0.03 s) | whole-module check of called names |
| JoinpointNormalization (0.02 s) | none found |
| EcoControlFlowToSCF (0.25 s) | declares `Elm_Kernel_Utils_equal` (`EcoControlFlowToSCF.cpp:707-713, 1088-1102`) |
| EcoListTemplate (0.15 s) | creates shared helper functions by name (`EcoListTemplate.cpp:357-361`) |
| EcoSpanTemplate (0.90 s) | creates shared helper functions (`EcoSpanTemplate.cpp:277-281, 1998-2001`) |
| EcoFoldProject (0.04 s), EcoGCPrepare (0.03 s), EcoTailConversions (0.91 s) | per-function chunks |
| EcoMarkGCLeafCalls (0.10 s) | reads every function to decide leaf calls (`EcoMarkGCLeafCalls.cpp:83`) |
| SpanToLLVM (0.50 s) | creates `llvm.func` declarations (`SpanToLLVM.cpp:226`) |
| EcoToLLVM (2.51 s) | converts module-level `eco.global` / `eco.type_table`, places string-literal globals, sorts the `__eco_eval_layout_*` globals, **creates `__eco_init_globals`** (`EcoToLLVM.cpp:16-23, 353-417, 488, 687-704`) |
| EcoListCursor (0.31 s) | declares markers (`EcoListCursor.cpp:179-190`) |
| EcoReachability (0.30 s) | erases unreachable symbols, internalises the rest (CGEN_081); runs **after** EcoToLLVM and the tail conversions (`EcoPipeline.cpp:186-193`) |
| EcoCapHoistPlan (0.41 s) | whole-program plan stamped as `eco-cap-*` attributes and a module flag (`:194-198`) |
| EcoGcFreePropagation (0.16 s) | whole-program GC-free stamps; "must stay the last pass that changes llvm-dialect bodies" (`:199-202`) |

### 8. The unit cache

The engine key (`openUnitCache`, `EcoRunDriver.cpp:861-888`; `EcoRunCache.h:117-140`) holds the
build IDs, LLVM version, triple, CPU, features, every `ObjectLoweringOptions` and codegen field (base
level, unit cap, data slicing, inline TLS among them), the linker, the TLS flavour and offsets, and
every `ECO_*` variable not run-only (`EcoRunCacheEnv.def`; `ECO_RUN_*` is run-only by prefix). The
cache exists only with `--cache-dir` (`resolveConfig`, `EcoRunCache.cpp:424-461`); `eco run` passes
`--cache-dir=<stuff dir>/jit-cache` unless the user typed `eco run --no-cache`, which it hands on as
`--no-cache` (`Terminal/Make.elm`, the `launch` record's `cache`; `ecoRunArgv`,
`EcoRunLaunch.hpp:202`); plan 13, "Open items": "The cache is on in `eco run` by default". Two
store limits apply to every entry: the writer refuses an entry larger than a quarter of the cap
(`EcoRunCache.cpp:1609`, 256 MiB at the default 1 GiB) and skips any store while 256 MiB are
queued (`kQueueBoundBytes`); a lookup of a file larger than the cap is a miss. A lookup needs the unit
module's digest: `produce` builds the module, `cacheLookup` prints it in generic form and hashes it
(`EcoLazyEngine.cpp:724-769, 775-815`); a hit's pre-link check reads the request's owned names and,
for a data slice, the slice module's globals (`preLinkCheck` `:662-720`). The entry format, writer,
private-directory rules, eviction (LRU over every build tree, 1 GiB cap), last-run record and
prefetch are `EcoRunCache.h:1-45`. Measured warm self-compile: 90.52 s against 104.61 s with no cache
(R-B23); the 18 s before `main` is unchanged by it (plan 13 open question 3: "no pipeline cache" was
the recorded default, not a user ruling).

**What the warm unit cache alone already gives the Hello build is not measured**: every Hello row of
the series ran with `--no-cache`. On a warm unit cache the data slices and the start-up units hit,
but each slice module is still built (cloning every global) and digested; every pause still builds
its unit module and digests it before the object is loaded and linked; speculation's jobs hit the
same way. So the warm unit cache should shorten the pauses (no LLVM work) and part of the data unit
(no lowering), and leave parse, verify, pipeline, plan, facts, stubs and symbols as they are. S0
measures it as its own arm (`H-warm`), and it is the "before" of every cache technique. `eco run`
passes `--cache-dir` by default, so this is what a user's unchanged rerun pays today.

### 9. The input

The input is already MLIR **bytecode** (`compiler.mlir` starts with `ML\xefR`; text only with eco's
`--text-mlir`, `compiler/src/Terminal/Main.elm:339-340`). Plan 13's step 0 found eco's MLIR output
deterministic across builds (GO), which `eco run`'s warm hits need.

---

## Corrections to the analysis given to the user

The coordinator's analysis was checked against the code. What holds is used below; these points
differ.

- **C1. Where the 10 s goes.** By the unit log's timestamps (Current state 1), about **7.3 s** is
  the data unit, about 2.45 s is JIT set-up, facts, stubs and symbols (plus unit-log work), 0.13 s the
  counter page. The data unit is the largest single item of start-up after the pipeline.
- **C2. The measured runs include unit-log work** that product runs do not do: `start` computes
  `buildUnitRefs` over all units and writes 81,945 + 74,818 rows before the stub block
  (`EcoLazyEngine.cpp:1072-1116`). S0 times it separately; decisions use the product rows.
- **C3. The data unit is not a laziness problem.** Its 30 slices are lowered serially, and each slice
  clones every global of the program before demoting all but its own (Current state 3). Building each
  slice directly and lowering slices in parallel keeps M33i and every object, and is cheap (B1).
- **C4. Lazy bytecode loading of the input does not help** while the pipeline is whole-program: the
  input is already bytecode, and the pipeline needs every body. Lazy loading is relevant only to a
  **cached post-pipeline module** (A5), and only together with cached plan and facts, which also need
  bodies. "MLIR parse + verify 0.95 s" includes reading the file.
- **C5. The counter page costs its symbols, not its page**: 74,802 absolute symbols. They join the
  stub and slot symbols in B2.
- **C6. Lazy stubs: keep the block, define the symbols lazily.** The bytes are cheap; the cost is
  interning and defining 163,890 (+74,802) ORC symbols and announcing them. A definition generator that
  defines a stub, slot or counter symbol on first reference keeps the block fixed, so HEAP_101 (no
  range added while a program runs), `StubBlock::redirect` (HEAP_105), the counters, the swap page,
  the code map and the crash report are untouched. A growing stub block is rejected (it would amend
  HEAP_101 and the code map for no measured gain).
- **C7. The up-front external-name check stays** (U12: "Yes, keep the check and add the
  background-thread form"). A run whose program names a symbol missing from the JIT table still
  fails before `main`, naming every missing symbol, with `LoweringStage::Symbols` and today's message.
  Dropping it is no longer an option. What step 12 may change is only where its work runs: B4 moves
  the whole-module walk and the table check off the main thread's path, joined before `main`.
- **C8. The per-unit pipeline is not "per-function passes after the plan"**: every pass is a module
  pass, several create module-level symbols, `EcoToLLVM` creates `__eco_init_globals` and the
  string-literal globals, and reachability, cap-hoist planning and GC-free propagation run **after**
  the per-function lowering over LLVM-dialect bodies and stamp attributes that the unit modules and
  objects carry (Current state 7). So the plan and facts cannot simply be built before those passes;
  the analyses would have to move to eco-dialect IR or run over callee closures on demand, which can
  change stamps and so objects. It also reverses M32 (1). Own later step, on the user's word (B5).
- **C9. Lazy split facts move cost, they do not remove it**: at -O0 a unit needs only lookup and its
  own edges, but the data unit (before `main`) needs every global's edges and speculation's reference
  graph (speculative thread 1, right after `main`) needs the whole graph. The tier facts build their
  own graph and are not affected. Laziness moves the function edges off the path to `main` onto
  speculative thread 1, where it delays the start of speculation by the same work (more cold pauses
  are possible). Conditional on its cold row (B3).
- **C10. The program key can reuse the engine key**, which already holds the build ID, LLVM version,
  target, CPU features, every lowering field (base level, unit cap, slicing, inline TLS), the linker,
  TLS offsets and the keyed environment. The program key adds the input's bytes digest and the items'
  format versions. The facts parameters are a function of the base level and keyed variables
  (`ECO_CAP_INLINE_MAX_INSTS`, `ECO_SPLIT_*`), so they are covered.
- **C11. The manifest must key the request too.** The counting form of a request depends on
  whether this run tiers (`--tier`, `ECO_RUN_TIER`, the default of an explicit level, a pre-flight
  or platform refusal: CGEN_108, "With tiering off it is None") and on the test detector
  (`ECO_RUN_TIER_TEST_DETECT`); the loop-swap form on `ECO_RUN_TIER_TEST_SWAP`. None of these is in
  the engine key (they are run-only or not environment at all; `-O0` and `-O0 --tier=on` have one
  engine key), so two runs with one program key can make different requests for a unit. A manifest keyed by unit alone would hand a run the object of
  another request. Each manifest line carries a digest of the request's key lines (A4).
- **C12. Consistency needs a set id; determinism is then a performance property.** If the pipeline
  were not deterministic, a manifest written against one prepared module and used with another would
  link objects that name the other module's symbols. Binding every item and the manifest to the set id
  makes a mixed set impossible whether or not the pipeline is deterministic (A3).
- **C13. Confirmed:** the tier facts took 1.483 s in this run; caching them removes the delay of the
  first tier publication on warm runs (A5).
- **C14. Verification stays on the cold path.** The input is a file any process of the user can
  write (the hand-over file lives in the build directory); a cached module item is digest-checked and
  was produced by this build, so it is not re-verified.
- **C15. The 11,170 lazy pauses are not 11,170 units lowered on first call.** 6,253 of them only
  linked a unit speculation had already compiled (1.10 s in all), 1,276 waited for a speculative
  lowering in progress (3.06 s) and 3,641 lowered on demand (8.16 s) (Current state 1, unit log).
  What could shorten cold pauses without the per-unit pipeline: more compile threads (the default
  stops at 8 of 12 CPUs), another speculation policy, or faster -O0 lowering per unit (not this
  step). S0 measures the first two once each as information arms; changing a default is the user's
  call (Open decision 6). On a warm cache, the unit cache and the manifest turn pauses into object
  loads plus links (the links stay: the `held` pauses, link only, summed 1.10 s today; `JIT link +
  load`, 2.46 s, also counts links before `main` and those of speculative units at their first call).
- **C16. The warm unit cache is not new.** It exists (plan 13) and `eco run` always uses it; its
  effect on the Hello build is unmeasured (Current state 8). Every cache gain in this step is stated
  against it, not against `--no-cache`.
- **C17. The Hello figures of the series include unit-log work.** Step 10's W3 rows ran with
  `ECO_RUN_UNIT_LOG` set (the harness's `base_env`), so their 18.24 s includes `buildUnitRefs` and
  the log rows (C2). The benchmark of this step runs without the unit log (product start-up); S0
  runs one cold row with it to tie the new rows to step 10's.

---

## Design

### Part B: cheaper and lazier start-up

#### B1. The data unit: direct slices, lowered in parallel

- **Slice count up front.** The number of defined globals comes from the facts (`g.nodes[i].isGlobal
  && isDef`), so the slice count is known before any slice is built. A test proves it equals today's
  count (the clone's `getValue() || !initializerRegion.empty()`, `EcoUnitLowering.cpp:257-261`) on
  every fixture and on the compiler.
- **Direct slice builder** `buildDataSliceModule(module, facts, maxGlobals, part)` in
  `EcoUnitLowering.cpp`: roles from the slice's own defined globals (owned), declarations of what they
  and the non-symbol operations name, the non-symbol operations, module attributes and flags: the
  module today's builder ends with, without cloning the other ~60,000 globals. **Equivalence rule:**
  for every slice, the new module printed in generic form with locations equals today's module
  printed the same way, byte for byte (so objects and cache keys are unchanged). Today's builder stays
  as the test oracle (`buildDataUnitModuleForOracle`, test-only use) until the step's acceptance; see
  the removal list. Known places where the two paths can differ and must be matched. (a) Today every
  global definition is owned (role 1, a full clone), so a definition of another slice that this slice
  names is the **demoted clone** (`EcoUnitLowering.cpp:268-277`): value attribute removed,
  initializer blocks cleared, linkage `External`, visibility `Hidden`, `comdat` removed, every other
  attribute kept. It is not a role-3 declaration: `buildModuleFromRoles`' role 3 for a global
  (`EcoSplit.cpp:648-652`, `cloneWithoutRegions`) keeps the `comdat`. (b) Functions and global
  declarations the slice names are role-3 declarations as today (hidden when the program defines
  them). (c) A declaration or demoted definition nothing left in the slice uses (by
  `SymbolTable::getSymbolUses` over the whole slice, non-symbol operations and attributes of
  declarations included) is absent. (d) Op order is node order, then the non-symbol operations with
  the module flags (`eco-list-chunks` as today).
- **Parallel lowering.** `UnitScheduler` gains `runPartsBeforeMain(count, fn)`: runs `fn(k)` for k in
  `[0, count)` on the compile threads, which are all idle before `main`, and is refused after
  `markMainStarted`. `produceDataSlices` runs on a compile thread (inside `runItem` of the data unit's
  `runAll`), so the **calling thread takes parts itself** until none is left and only then waits for
  the parts others took: with one compile thread (`--jit-threads=1`, a one-CPU machine) every part
  runs on the caller and nothing deadlocks. Each part on another thread sets what `lowerUnit` sets for
  the data unit (`setOnCompileThread`, `tlLoweringFunction`, `tlLoweringReason`, `tlInUnit`) and runs
  inside the thread's crash-report mark (`unitBegins`/`unitEnds`, SYS_011; the name must live for the
  run, `CompileThreadHooks::unitBegins`, so one static string such as `"<data unit>"`, not a
  per-slice string built on the stack). A failing part fails the start with its stage, as the
  serial loop does. `produceDataSlices` uses it to build and lower slices (and look them up in the
  cache) in parallel; the held unit is then assembled in slice order exactly as today (slice 0's
  object first, `moreObjects` in order, diagnostics and external names concatenated in order, the
  cache entries in slice order, which `storeCopies` relies on), and linked once by
  `linkDataObjects` as today.
- **Rejected:** `llvm::parallelFor` or a private pool (threads without the crash reporter's
  registration and stacks, SYS_011, and nested-pool risk with MLIR's context pool); one unsliced data
  object (changes every data object and key; measured without assertions on the compiler it links
  slower, 0.80 against 0.48 s, and raises peak RSS 11-13 %, Current state 3); lowering start-up units' code while slices lower (their links must still follow the
  data link; 0.15 s, not worth the ordering change).
- **No threshold (U11).** Both halves are built: they hold the largest cold saving of the step and
  add no behaviour. S1 measures the direct builder and the parallel lowering as one technique, and
  reports the S0 sub-rows `data: slice modules` and `data: lower slices` before and after, so each
  half's share is visible. A half is removed only if its own row does not drop (see "Keep or drop").

#### B2. Lazy stub, slot and counter symbols

- `StubBlock::create` stays as it is, for every function, before any unit links (HEAP_101 unchanged).
- A `DefinitionGenerator` (`EngineSymbolGenerator`, in `EcoLazyEngine.cpp` or a new
  `EcoEngineSymbols.{h,cpp}`) is added to the main dylib in `start` instead of the two
  `defineAbsolute` calls and the counter symbols' call. On `tryToGenerate` it maps each requested name:
  `n` with `plan.index.byName` to the stub address (flags `Exported | Callable`), `__eco_slot.n` to
  the slot (`Exported`), `kUnitCounterPrefix + head` to the counter word when that unit counts, and
  defines exactly those with `absoluteSymbols`. Names it does not know are left alone, so a missing
  symbol fails the link as today.
- **Collision check, kept eager.** Today a program function whose name is also in the runtime table
  fails start with a duplicate-definition error (`defineAbsolute`). With a generator the runtime's
  definition would win silently. So `start` checks the 81,945 names (and slot and counter names)
  against every name the main dylib defines eagerly (the runtime table, the two inline-TLS words
  `registerSymbols` adds, the swap page's names on test hosts) and fails with the same stage
  (`LoweringStage::Link`) and a message naming the first collision. `EcoJIT::tableNames_` holds
  interned `SymbolStringPtr`s and `missingTableNames` interns every name it checks, so the check
  needs a new plain-string set of those names kept by `EcoJIT` (a few thousand entries); checked
  against it, no program name is interned.
- `describe` and `announceObject` of the stub object stay eager unless S0's `start: stub announce` is
  ≥ 0.3 s (threshold kept under U11: B2b changes the code map and the crash report's naming path, a
  risk worth taking only for a real saving); then (B2b) the stub object is announced with its ranges and a name function, and the code
  map names a stub address from its index (`(pc - codeStart) / 8`, lazy entries by their offset):
  a change to `JitCodeMap` and the crash report's naming path, with tests for both.
- The swap page's symbols (test hosts only) stay eager `defineAbsolute`.
- Thread safety: the generator reads only what is fixed before the first link (the plan index, the
  stub and slot addresses, the counting flags and the counter page's addresses) and takes no engine
  lock, so it is safe whichever thread calls it and however often. Lookups do not all hold the
  engine's link lock (`EcoJIT::lookupAll` takes none), so the design must not rely on it. ORC's own
  serialisation of a generator's calls is **UNVERIFIED for the LLVM 24 pin** (read
  `llvm/lib/ExecutionEngine/Orc/Core.cpp`, the generator queue around
  `OL_resumeLookupAfterGeneration`); it matters only if two lookups at once can hand one name to the
  generator twice: then the second `JITDylib::define` of that name fails with a duplicate-definition
  error, and the generator must skip names the dylib already defines. The same reading decides it.
- **Rejected:** a growing stub block (C6); defining symbols per unit at publication (a unit's
  references are known only to the linker); one batch per unit on its first link by scanning its
  undefined symbols (re-implements what a generator does).

#### B3. Lazy base split facts (only if the cold `split facts (base)` row is ≥ 0.3 s)

Threshold kept under U11: B3 makes a structure every compile thread reads fill itself lazily (a race
risk, TSan-tested), it saves nothing on a warm start once the program cache loads the facts (A2), and
on a cold start it moves work rather than removing it (C9). The row is read from the latest cold
`H-cold` row before S8 (after B1 and B2), not from S0's, since earlier techniques can shift it.

- `SplitFacts` gains a lazy mode: the node table (name → node, kind, def/decl, op) is built eagerly
  from the top-level operations only (no body walk); a node's out-edges are computed on first use by
  walking that node's body with the same edge rules as `symgraph::build`, memoised per node (a
  `std::once_flag` per node, results immutable once set), safe from any compile thread.
- `cost`, `solo`, `capTooBig`, `addressTaken` stay eager when the parameters need them (above -O0);
  at -O0 they are not read by `cloneUnitModule` (verify each use; `addressTaken` is used by
  `buildPartitions`, AOT only).
- `eco-list-chunks`: after `EcoReachability` an unused reference is removed and a declaration nothing
  reachable names is erased (CGEN_081), so the bit should equal "the module has a symbol
  `eco_enable_list_chunks`" (one lookup). **UNVERIFIED:** a test compares both answers on the corpus
  and the compiler before the lazy path relies on it; if they differ, the bit is computed by one
  attribute scan at start.
- `buildUnitRefs` and `buildSpeculationRefs` force every node's edges (on the unit-log path at start,
  and on speculative thread 1 right after `main` under the default `refs` policy); the data unit
  forces every global definition's edges before `main`. The tier facts build their own facts and are
  unaffected (unless fix A is ruled in).
- **Rejected:** building the full graph in the background from start (it races the first unit
  modules for the same per-node work and needs the same memoisation anyway).
- Fix A (tier facts reuse the base graph and op counts) is the decision record's open item 7.4; it is
  **not** part of step 12 unless the user rules so (Open decision 4). If ruled in, it is sub-step
  S8b, after B3, and the tier facts force all edges once. On the Hello build the tier facts are off
  the main thread's path (a tier thread, after `main`), so fix A would not shorten start-up there.

#### B4. The up-front external-name check

The check is kept (U12, C7); B4 is its background-thread form. Today `loadProgram` runs
`expectExternalNames(externalDeclarationNames(*module))` on the main thread (`EcoProgramLoader.cpp:267`)
after `registerRuntimeSymbols` and before `LazyEngine::create`: `externalDeclarationNames`
(`EcoJIT.cpp:350`) walks the whole module with `SymbolTable::getSymbolUses` and then the top-level
declarations, and `missingTableNames` (`EcoJIT.cpp:324-331`) interns each name and looks it up in
`tableNames_`.

- **Where it runs.** Cold: the walk and the check run as one job on an idle compile thread (a
  scheduler part, as B1's `runPartsBeforeMain`, taken first), or on a dedicated thread started in
  `loadProgram` right after `registerRuntimeSymbols`, so it also overlaps `LazyEngine::create`'s facts
  build. A dedicated thread must call `prepareCrashReporterThread(CrashThreadKind::Compile)` before it
  touches the module, so a crash on it is reported with its stack (SYS_011: the reporter walks only
  stacks registered in advance; compile threads are). The implementer picks the form from S0's rows
  (`split facts (base)` against the data unit's span) and records which.
- **Joined before `main`.** `start` joins the job before it returns (before `markMainStarted` and the
  program thread). If the job found missing names, the run fails exactly as today: `loadError(
  LoweringStage::Symbols, "Symbols not found in the JIT symbol table: [ ... ]")` with every missing
  name, in the same order (the walk is the same function). **Error precedence:** a missing external
  can also make another start-up stage fail first (the data unit's slices link against it, their
  `preLinkCheck` reports only that slice's names). So on any start-up failure, `start` first joins
  the check job and, if it found missing names, returns the check's error instead of the other one:
  the user sees today's message whichever thread got there first. Test this with the hand-written
  fixture whose data global and a function both name a missing symbol.
- **Why concurrent reading is safe (to confirm on the step-11 tree).** The job only reads: the
  module's ops and attributes (no attribute or type is created by `getSymbolUses` or the declaration
  loop beyond `StringRef`s into existing attributes), the session's `SymbolStringPool` (thread-safe,
  already used by every compile thread's `checkUnitSymbols`) and `tableNames_` (written only by
  `registerSymbols`, `EcoJIT.cpp:281-311`, before the job starts). The MLIR context already runs with
  multithreading on (`EcoLazyEngine.cpp:300` refuses otherwise), and compile threads already clone
  from the module concurrently. UNVERIFIED: that no code writes the base module (`module_`) between
  `prepareLoweringModule` and `main`; a grep of `EcoLazyEngine.cpp` finds no `setAttr`, `erase`,
  `removeAttr` or `setLinkage` on `module_`, but the implementer checks every writer (B1's slice
  builder, B3's lazy facts, step 11's changes) before building.
- **Fatal errors.** An LLVM fatal error or bad-alloc on the job's thread ends the run with 125, as it
  does today on the main thread (a compile thread is not a speculative one); no change to SYS_009.
- **Warm.** With the program cache the names are the cached `externs` item (A2): the walk is skipped
  and the check is one lookup per name, still before `main`; it runs inline or as the same job, by
  S0/S4's figure.

SYS_009 and the error text are unchanged; nothing in this design reports a missing symbol later
than today.

#### B5. The per-unit pipeline (findings only; a later step)

What a later step would have to solve (Current state 7, C8): (1) a module-level prologue doing what
`EcoToLLVM`'s stage 0 and epilogue do for globals, type tables, string literals, eval layouts and
`__eco_init_globals`, eagerly; (2) the template passes' shared helpers created per unit or
pre-generated by name; (3) reachability on eco-dialect IR before any per-function pass; (4)
`EcoCapHoistPlan`, `EcoMarkGCLeafCalls` and `EcoGcFreePropagation` either moved to eco-dialect IR
(the early GC-free census, `EcoPipeline.cpp:137-141`, exists to measure exactly that) or run over a
unit's callee closure on demand; either can change stamps (CGEN_072, CGEN_074), so objects and AOT
parity change; (5) the unit plan cut on eco-dialect IR (the certain-callee rule reads LLVM-dialect
blocks, `EcoUnitPlan.cpp:278`), changing CGEN_106's "from that module alone"; (6) user ruling M32 (1)
reversed. Gain bound: the per-function passes are 5.8 s of 6.81 s on the compiler, cold only (a warm
run skips all 6.81 s through A3). Recommendation: decide after step 12's measurement shows the cold
start that remains.

### Part A: the start-up cache

#### A1. The program key

```
eco-run-program-key=1
engine=<engine key hex>                 the unit cache's engine key, this run (C10)
input=<BLAKE3 of the input bytes hex>   the bytes read before --delete-input removed the file
input-bytes=<n>
items=module:1 plan:1 facts:2 tierfacts:2 externs:1 manifest:1   (facts and tierfacts at 2 since S7)
```

Program key = BLAKE3 of that text. Never the path or mtime: under `eco run` the path holds a pid and
the file is deleted after reading. The key exists only when the unit cache is open (same switches:
`--cache-dir`, `--no-cache`, `ECO_RUN_CACHE=0`, a bypass variable). A shipped run-only switch
`ECO_RUN_CACHE_PROGRAM=0` turns off the program level alone (units still cached), for diagnosis and
for measuring the warm unit cache alone on a tree that has the program cache. Each item's format version is a constant in the source and appears
in the key; changing an item's layout raises its version.

Every input of the prepared set must reach the key: the input bytes; the pipeline's code and options
(build ID; `closedWorldPipelineOptions` is code); every `ECO_*` the pipeline, the plan, the facts or
the serialisers read (keyed environment, guarded by `check-run-cache-env.py`; note the script's rule
1 guards only the lowering archives: in the loader archives an `ECO_RUN_*` name is run-only by prefix
and never checked, so the prepared set must be computed only by code in the lowering archives
(`EcoSplit.cpp`, `EcoUnitPlan.cpp`, the passes) or read no `ECO_RUN_*` variable; which archive each
serialiser lands in is for S2 to check, **UNVERIFIED** here); the base level and the
unit cap (engine key's lowering lines); the facts parameters (base level and keyed variables; the tier
facts' level is the compile-time `kTierUpLevel`, covered by the build ID). The engine key is computed
per base level, so the prepared sets of `--optimize` and `--optimize --tier=off` are stored apart
(disk only, as for units, index 3.6).

#### A2. The items

| item | content | when stored | load cost (expected) |
|---|---|---|---|
| `module` | the post-pipeline module after `compactCalls`, MLIR bytecode (`writeBytecodeToFile`, fixed producer string, locations kept) | after `start` returned | bytecode parse of 6.47 M ops: **unknown** (input parse + verify is 0.95 s); S3's tool measures |
| `plan` | `UnitPlan`: per function `name`, `mlirName`, `unit`, `ops`, `lazyCallable`, `abiReason`; per unit members, ops, pinned; `maxOps` | after `start` | small |
| `facts` | base `SplitFacts`: node names in graph order with kind bits, edge arrays (`outBegin`, `outTarget`, `outKind`), `extraRoots`, `extraTakes`, `defFns`, `cost`, `solo`, `capTooBig`, `addressTaken`, `listChunks`, the non-symbol ops by position, the parameters | after `start` | small; binding node names to ops is one pass over top-level ops |
| `tierfacts` | the same for `kTierUpLevel` | after `prepareTier` built them | as `facts` |
| `externs` | `externalDeclarationNames` | after `start` | small |
| `manifest` | lines `code <unit> <request digest> <entry key>`, `data <slice> <request digest> <entry key>`, `hot <unit> <request digest> <entry key>` | rewritten by the writer as units link, at most once a second and at its first idle point (as the last-run record) | small |

The stub block, slots, counters, symbols and any address are never cached (process addresses).
Serialisers: `encodeUnitPlan`/`decodeUnitPlan` in `EcoUnitPlan.cpp`; `encodeSplitFacts`/
`decodeSplitFacts(ModuleOp, bytes)` in `EcoSplit.cpp` (it owns `SplitFacts`); module and externs in a
new `runtime/src/jit/EcoProgramItems.{h,cpp}`. Every decoder bounds-checks every count and index and
fails, changing nothing, on any malformed field (as `decodeUnitFacts`). `decodeUnitPlan` also checks
CGEN_106's plan facts (every function in exactly one unit, unit 0 holds `__eco_init_globals` and unit
1 `eco_main` when present, members' unit ids agree). `decodeSplitFacts` binds every node name to an
operation of the module of the right kind (function or global, definition or declaration) and fails
otherwise.

The module item is stored **after** `compactCalls`; the loader registers the translations
`prepareSplitSource` registers (split it into `registerSplitTranslations(ctx)` and `compactCalls`).
Whether bytecode round-trips the unregistered `eco.mcall` ops, properties and locations exactly is
**UNVERIFIED**; S3's round-trip test decides, and if it fails the item is stored before `compactCalls`
and the loader runs `compactCalls` (cost inside today's 0.49 s plan row).

**Rejected:** text MLIR (slower than bytecode); caching the plan and facts but re-running the
pipeline (leaves about 7.8 s on every warm start); one pack file for all items (the tier facts and the
manifest arrive later in the run; one file per item reuses the entry format and its checks).

#### A3. Files, header, set id, validation

- Location: `<D>/v1/<build-id hex>/prog/<program key hex>/{module,plan,facts,tierfacts,externs,manifest}.p`.
  The `prog` directory is created like the build tree; every operation is relative to the cache's
  directory descriptor, opens without following symlinks and without blocking, refuses non-regular
  or foreign-owned or group/other-writable files (JITC_003's rules).
- Header: today's 128-byte entry header (`encodeHeader`/`decodeHeader`, `EcoRunCache.h:150-170`)
  with new `CachedKind` values reserved for items (`ProgramModule = 16` to `ProgramManifest = 21`;
  `kindName` names each, the last-run record never holds them). The header's key field is the item
  key: for `module`, BLAKE3(program key, "module", version); for every other item, BLAKE3(program key,
  item, version, **set id**), where the set id is BLAKE3 of the module item's payload. The payload
  digest and header digest are checked on load into owned heap buffers, as for units.
- Load order: `module` (gives the set id), then the others keyed with that set id. A mismatch, a
  digest failure or a decode failure deletes that file (only while its name refers to the inode
  checked) and is a miss for that item; a missing `module` makes the whole set a miss. Two processes
  writing the same program key concurrently cannot produce a mixed set: each item names its set.
- Fallback inside the run: the input buffer stays in memory until start-up is done; any item miss
  computes that item from the module as today (plan, facts, externs), and a module miss runs the whole
  cold path. A bad set never fails a run and never changes its output.
- Store: items are serialised off the critical path by one detached **program-item serialiser**
  thread (every signal blocked, nice +10 like speculative threads, only leaked objects: the frozen
  module and context, the plan and facts the engine keeps for the run), which hands bytes to the
  cache's writer queue. Stored only after `start` returned success (the set produced a working start),
  only while the keyed environment equals the engine key's (JITC_003's K2 rule). At exit nothing waits:
  the flag `Cache::processExiting` stops the serialiser between items and the writer drops pending
  writes (JITC_003). So a run shorter than the serialisation stores no set (Open decision 3).
- **The serialiser runs MLIR and LLVM code, unlike the writer** (LLVM Support only), and two rules of
  the run reach it. (1) An LLVM fatal error or bad-alloc report on a thread that is not a compile
  thread running a speculative job ends the run with 125 (`fatalLlvmError`, `EcoRunDriver.cpp:177`,
  SYS_009); a module write that runs out of memory would then fail a run, against "a bad set never
  fails a run". The serialiser must be treated as a speculative job is (`parkSpeculativeFatal`: store
  nothing, park the thread for ever, never 125), and SYS_009 is amended to say so. (2) Every MLIR
  user other than this thread stops before exit: `finishForExit` cancels and waits for compile-thread
  work and for the tier facts build ("Work in flight: finishForExit cancels it and waits for it"),
  because a normal exit runs `std::exit` and static destructors. The module's bytecode write cannot be
  cancelled part-way, so "nothing waits at exit" and "no MLIR code runs during exit" conflict for it.
  Whether MLIR's bytecode writer touches anything a static destructor frees is **UNVERIFIED**; the
  choice was Open decision 7, closed by **U15** (2026-12-20): `finishForExit` waits while the module
  write runs, and only then. Plan, facts and externs items are encoded by code of this step and can
  be made cancellable between chunks, as the facts build is.
- Size limits: the writer's existing rules refuse an entry larger than a quarter of the cap and skip
  stores while 256 MiB are queued (Current state 8). Program items are outside the cap (Open decision
  2), so the cap/4 rule is not applied to them; the queue bound is kept, so a fill run whose queue is
  full when the module item is handed over stores no set (a miss next time, counted as
  `storeSkipped` in the cache report). The module item's size is unknown (S3 prints it); if it is
  above 256 MiB it can never be queued and the queue bound must change for it.
- Eviction: at most `kProgramSetsMax = 4` program directories per cache directory, counted over every
  build tree, LRU by the newest mtime in the directory; a load refreshes the directory's mtime every
  time (unit entries are refreshed at most daily, `kTouchAfterSeconds`, which would make the LRU order
  of sets used on one day their creation order); run in the writer's idle eviction; removes only names
  of the program pattern. Program sets are not counted in the 1 GiB unit cap (Open decision 2). Stale
  `tmp` files of the serialiser fall under the existing one-hour clean-up (`kTmpMaxAgeSeconds`).

#### A4. The manifest and the warm-hit path

- Per program key and set id; in memory as a hash map from (kind, unit or slice, request digest) to
  entry key. The request digest is BLAKE3 of `appendUnitRequestKey(request(unit))` (for a slice, the
  request with its `eco-data.<k>` module name; for `hot`, the tier request) (C11).
- `produce` (and the slice path, and the tier job): if the manifest has an entry for this request,
  `cache.lookup` with that entry key directly (no unit module, no digest). On a hit: `decodeUnitFacts`
  and `preLinkCheck`; for a code unit the check needs only the request (owned names); for a data slice
  the check's expected global names come from the facts (the slice's defined globals in node order,
  excluding private, internal and available-externally linkage) instead of the slice module. On a miss
  or a failed check: today's path (build the module, digest, look up, lower), and the computed key is
  added to the manifest. The relink after a failed link of a hit (`publishHeldWith`, `produce(unit,
  nullptr, CacheUse::KeyOnly)`) never uses the manifest: it lowers afresh from the unit module, as
  today.
- **Deviation (coordinator ruling R-B37, 2026-12-20):** on a manifest entry whose object is absent
  from the unit cache (not on a failed check), the miss does not take today's path in full: the unit
  module is built and lowered, but the manifest's key is used for the store, with no digest and no
  second lookup. Keys are deterministic in the set and the request, so the key is the one the digest
  would give; test hosts check it (`ECO_RUN_TIER_TEST_MANIFEST_VERIFY=1` recomputes each such key and
  counts those that differ: `manifest-stale-entry`, and the Hello warm run, 2,804 checked, 0 differ).
  Effect on `H-warm`: `cache digest` 0.66 s (2,764) to 0.11 s (371), pauses 2.37 to 2.22 s.
- A manifest entry is used only by the lookup the engine would make anyway, at the same moment and
  for the same reason: demand, speculative, start, or a tier job after the unit became hot in this run
  (JITC_001's hot rule unchanged). Nothing is prefetched or preloaded from it. The last-run record
  gains a `program <key hex>` line so prefetch can `fadvise` the set's files.
- When the module item was not loaded (cold path), the manifest of another set id is ignored and a
  new manifest is started for the new set id (C12).

#### A5. The tier facts and the module load

- `prepareTier` first asks for the `tierfacts` item of the loaded set; on a hit it decodes on the tier
  thread (cancellable between phases), else builds as today and queues the item. HEAP_106's sentence
  on the facts build gains "or loaded from the program cache".
- **Module load, decided by the measured load time** of the compiler's module item (eager
  `readBytecodeFile` without verification; printed by S3's tool and confirmed by S4's `H-warm` row):
  if under 0.3 s, load eagerly before the engine is created. If 0.3 s or more, **background load**
  (sub-step S7). The threshold was 0.5 s; U11 lowers it because a warm start is expected near 2 s, so
  0.3 s is over a tenth of it; it stays a threshold because the latch adds a wait to every path that
  reads the module (risk). **Background load**: with `plan`, `facts` and `externs` loaded, start-up needs the
  module only for misses; the module is read on a detached loader thread started at once, a latch
  marks it ready, and every path that needs it (`buildUnitModule`, the data slice builder,
  `prepareTier`'s build, `decodeSplitFacts`'s binding, the unit log refs) waits on the latch, holding
  no lock. Facts are decoded with names only and bound to operations when the latch opens. One more
  reader of the module is easy to miss: `LazyEngine::create` fills `programNames_` from every
  `llvm.mlir.global` of the module (`EcoLazyEngine.cpp:327-328`), and every link reads that set
  (`linkAndPublish`, `publishHot`); with the background load it is filled from the facts' global node
  names instead (same names: the facts' nodes are the module's symbols). The loader thread parses
  MLIR, so it has the serialiser's two problems (A3): a fatal error on it must not end the run, and
  it must not run during exit (a run that exits before the latch opens).
- **As built (S7, coordinator rulings of 2026-12-20).**
  - The facts gained a `localGlobal` node bit (facts and tierfacts item versions 2), so the data
    unit's slice count and exported names come from the facts alone. The full slice plan is built
    after the latch, only when a slice misses.
  - The latch is LLVM-free (`EcoLoadLatch`), so `jit-scheduler-tsan` covers it.
  - At exit, a load that has not started never starts, and a parse in progress is waited for
    (JITC_003).
  - **R-B38: a bad set never fails a run.** The program's input is kept until the latch opens. If
    the item's parse or the facts' binding fails, the loader reports the item, takes today's cold
    path on the input (parse, pipeline, `prepareSplitSource`) in the same context, binds the cached
    facts to that module and opens the latch. Only if that binding fails too does the run end, with
    a fatal internal error naming the program cache.
    - Tested with `ECO_RUN_TIER_TEST_MODULE_LOAD=fail-parse`: `module-load-fallback`, and the Hello
      identity, 11,236/11,236.
    - The kept input costs at most its size (15.6 MB for the compiler, file-mapped) until the latch
      opens.
  - The warm RSS rise of S7 (+350 MB on `H-warm`) is accepted for now.
- **As built (S9).** The loader reads the `tierfacts` item's bytes with the set. `prepareTier`
  decodes and binds them (`decodeSplitFacts`, after the module latch) only when a unit is hot in
  this run.
  - **A bad item** is reported to the cache and the facts are built.
  - **Built facts** go to the serialiser through a sink the loader sets once the store starts. Facts
    built earlier wait in the engine. The serialiser takes them in its manifest loop, never awaited at
    exit.
  - **The `--verbose` tier line** says `s facts (built|loaded|base in X s)`. X is the decode or the
    build alone; the first figure, `tierFactsNs`, includes the wait on the module latch.
  - **On `H-warm`,** loaded takes 0.08-0.11 s, against 1.4-1.5 s built. The scheduler's facts time
    stays about 2.3 s, bounded by the module latch.
- **Rejected:** per-function lazy materialisation of the cached bytecode (MLIR's lazy loading of
  isolated regions): it mutates the shared frozen module while compile threads read and clone other
  functions, the reader is single-threaded, and whether `llvm.func` and `llvm.mlir.global` bodies load
  lazily on the pin is UNVERIFIED. Revisit only if the background load does not hide the load time.

### Tiering, dev mode and `eco run`

- **Tier facts:** cached (A5). **Hot objects:** unit cache unchanged; the manifest's `hot` lines spare
  the tier job the tier-1 module build and digest on a hit (tier lowering on a warm self-compile is
  1.6 s today, R-B18; that most of it is the module build and digest is an inference, not measured). **Counters:** the page and its words unchanged; the symbols come
  from the generator (B2). **Swap page:** unchanged (test hosts). The counting and swap forms are in
  the request digest (C11).
- **U8 (both modes tier):** nothing here depends on the mode; dev-mode and optimized-mode inputs
  differ, so their program keys differ.
- **`eco run`:** the key uses the bytes read before deletion; `eco run` passes `--cache-dir` unless
  the user gives `--no-cache`, so warm `eco run` starts use the program cache by default. The last-run record's program id
  (cwd + program name, plan 13 Design 10.1) is unchanged.
- **Eager mode (`--eager`, `ECO_JIT_EAGER=1`):** every unit links at start; the program cache and
  manifest apply the same way.
- **RuntimeDyld (`ECO_JIT_LINKER=rtdyld`):** one data object, no slices (B1 changes nothing there);
  the generator works through the same session lookup (tested on both linkers).

### The start-up test switch

`ECO_RUN_TIER_TEST_STARTUP=eager|lazy` (test hosts only, read by `applyTierTestEnvironment` under
`ECO_RUN_TIER_TESTING`, plain field `LoadOptions::startupEager`, default lazy): `eager` restores
today's data builder, serial slices and eager symbol definitions. It exists for the object-identity
gate (no timed arm uses it: the benchmark compares builds, not this switch). Run-only by its `ECO_RUN_` prefix, which is correct only because B
changes no object (the gate proves it).

`ECO_RUN_TIER_TEST_CACHE_SETTLE=1` (test hosts only, same reader): before exit the host waits until
the program-item serialiser and the cache writer are idle, so the end-to-end cache tests that need an
earlier run to have stored are deterministic (S4 item 4). It changes what is stored, never an object
or an output; shipped hosts keep JITC_003's "never awaited at exit". No timed arm uses it.

---

## Sub-steps

The sub-steps are in implementation order (U11). Where the dependencies allow, the technique with the
larger expected saving on the benchmark comes first. Expected savings, written in advance (estimates
from the step-10 Hello row, not measurements; each is checked by its own row):

| order | sub-step | technique | arm it saves on | expected saving | depends on |
|---|---|---|---|---|---|
| 0 | S0 | instrumentation, baseline, information arms | none | 0 | step 11 landed |
| 1 | S1 | B1 data unit: direct slices, parallel lowering | cold and warm | about 5-6 s to `main` cold (7.26 s today; target ≤ 1.3 s); warm: the slices' module builds and digests (part of the warm data unit, unmeasured) | S0 |
| 2 | S2 | A1/A3 program key, item files, cache library | none (no engine use) | 0 | S0 |
| 3 | S3 | A2 serialisers and the round-trip tool | none (no engine use) | 0; prints the module item's load time | S2 |
| 4 | S4 | A3 program cache: cold store, warm path | warm | about 8-9 s to `main` (parse + verify 0.95, pipeline 6.81, plan 0.49, base facts and external names: part of the 2.45 s), less the module load (unknown, S3) | S2, S3 |
| 5 | S5 | A4 manifest | warm | part of the warm pauses and the warm data unit: every hit's module build and digest (unknown; at least `H-warm`'s summed `cache digest` and `cache digest (data)` rows, which time the digests only; the module builds have no row) | S4 |
| 6 | S6 | B2 lazy stub, slot and counter symbols (B2b if its row ≥ 0.3 s) | cold and warm | part of the 2.45 s (unknown; S0's rows) | S0 |
| 7 | S7 | A5 background module load (only if the load is ≥ 0.3 s) | warm | up to the module load time (S3) | S4 |
| 8 | S8 | B3 lazy base facts (only if its cold row is ≥ 0.3 s) | cold | up to the base facts row, moved to background (C9) | S0 |
| 9 | S9 | A5 cached tier facts | warm, total wall only | up to 1.48 s of tier-thread time; on the Hello build probably within noise (34 units tier) | S4 |
| 10 | S10 | B4 external-name check on a background thread, joined before `main` (kept, U12) | cold and warm | up to its row (`start: external-name check`), less what the join waits | S0 (S1 for the parts form, S4 for the warm form) |
| 11 | S11 | final measurement round (every other benchmark) | | | all |
| 12 | S12 | invariants, documentation, As built | | | all |

B2 (S6) is independent of the cache and could be built at any point after S0; it comes after S4
because its expected saving (a part of 2.45 s) cannot exceed S4's (8-9 s warm). Two reorderings are
decided from measured rows, so that the likelier saving still comes first (U11): (1) if S0's
`start: stub symbols` + `start: counter symbols` + `start: stub announce` exceed S0 `H-warm`'s summed
`cache digest` rows (S5's lower bound), B2 (S6) moves before S5; S5 can never move before S4 (it
needs the set id). (2) If S3's tool prints a module load time above S0's B2 rows, S7 (background
load, which needs S4 only) moves before S6. Each move is recorded in the step's report.

**Rules for every sub-step.** Each sub-step lands with the tree building and its tests green. Tests
are deterministic (no timing assertions). Build with `cmake --build build --target <specific
targets>`; run each test command once, `2>&1 | tee /tmp/ecorun/tier-build/step12/<name>.txt`. Scratch
and raw data under `/tmp/ecorun/tier-build/step12/`.

**Rules for every technique (S1, S4-S10).**

1. Before building, copy the current `eco-run` to `/tmp/ecorun/tier-build/keep/step12/<substep>-before/`
   with its SHA-256. The "before" figure of each arm is the previous technique's "after" row of the
   same arm if it was taken with that exact binary (same SHA-256); otherwise the before arm is run
   again with the kept binary.
2. Build the technique and pass its tests and the per-technique correctness check (object identity on
   the Hello build, cold, and warm for cache techniques: Correctness gate 1 restricted to the Hello
   build). A failing correctness check is fixed before any timing is taken.
3. Measure the benchmark's arms the technique names (one run per arm, quiet gate before each).
4. **Keep or drop** (below).
5. **Report at once.** Immediately after the technique is measured, and before the next technique
   starts, the implementer writes a short report to
   `/tmp/ecorun/tier-build/reports/step12-<substep>.md` (for example `step12-S1.md`) and sends it to
   the coordinator. Contents, about 20-40 lines: what was tried; the Hello figures before and after for
   each arm (time to `main`, total wall, CPU, peak RSS, the start-up rows the technique touches, lazy
   pauses, cache size where a cache is involved), each with its quiet-gate reading and binary
   SHA-256; kept or dropped and why; any surprise (a row that moved that should not have, a figure far
   from the expectation above, a correctness finding). S0 writes `step12-S0.md` the same way with the
   baseline. A technique not built by its threshold gets a three-line report (the figure and the rule).

**Keep or drop (U11: reduce as much as possible).** No threshold decides whether a technique is
*tried*, except where it adds risk for little expected gain (B2b, B3, A5's background load; each
says why at its design section). B4 (U12) has no threshold: it is built and kept or dropped by this
rule like the others; if S0's `start: external-name check` row is larger than another technique's
expected saving, it moves up the order (it needs only S0, or S1 for the parts form). A technique that was built is **kept** when the correctness gates
pass and the start-up rows it targets drop by at least 0.1 s on its arm (the rows of serial start-up
work are far less noisy than the total wall) with the total wall not higher by more than 2 % (one run
per arm: step 10's three Hello passes spread 1.2 % in wall and 1.5 % in time to `main`, so "not
higher" at all would drop good techniques on noise). It is **dropped** (removal
list) when it does not, or when a correctness failure cannot be fixed. A drop of a technique is a
removal, not a revert of the step: the techniques after it are built on the tree without it. The
earlier rule (each sub-step built only if its S0 row was ≥ 0.3 s; the program cache only if ≥ 1.0 s)
is replaced by this one for B1, B2, A1-A4 and the tier facts item.

### S0. Instrument start-up, measure the baseline (first; nothing else starts before its report)

**Code (timers only, no behaviour change).** New `LoweringStats::Scope` rows, printed by
`--report-lowering` under Phases; leading two spaces mark a sub-row as today. Existing row names stay
as they are so earlier figures remain comparable.

| row | covers |
|---|---|
| `start: before parse` | process epoch to the parse scope (recorded as a duration at the scope's start) |
| `  start: read input` | the file read (inside today's `MLIR parse + verify`, driver) |
| `  start: parse`, `  start: verify` | the two halves of `EcoProgramLoader.cpp:169-170` |
| `start: open cache` | `openUnitCache` |
| `start: JIT create` | `EcoJIT::create` |
| `start: runtime symbols` | `registerRuntimeSymbols` |
| `start: external-name check` | `externalDeclarationNames` + `expectExternalNames` |
| `start: engine create` | `LazyEngine::create`, with `  start: split facts (base)` and `  start: engine tables` |
| `start: unit log tables` | `EcoLazyEngine.cpp:1072-1116` (unit log only) |
| `start: stub block`, `start: stub symbols`, `start: stub announce` | `StubBlock::create`; the two `defineAbsolute`; `describe` + `announceObject` |
| `start: counter page` | `:1177-1196`, with `  start: counter symbols` |
| `start: data unit` | `:1230-1240`, with `  data: slice modules`, `  data: cache` (lookups and digests, sum over slices), `  data: lower slices` (sum over slices), `  data: link` |
| `start: start-up units` | `:1263` |

Later techniques add their own rows (`start: program cache load` with `  program: module`, `  program:
plan`, `  program: facts`, `  program: externs`; the manifest's hit count in `--verbose`) and keep
these.

Test: a `run-eco-run-tests` case runs a small program with `--report-lowering` and checks that every
row name above is printed (names only); the object hashes of the unit log equal those of the build
before S0 on the same program. Several rows exist only under a condition (`start: unit log tables`
with `ECO_RUN_UNIT_LOG`, `start: counter page` with tiering on under a counting detector, `data:
cache` with a cache, the `data:` rows only under JITLink's slicing), so the case runs tiered, with
the unit log and with a fresh `--cache-dir`, or checks the conditional rows in a second run that sets
their condition; a row that is absent because its condition is off is not a failure.

**Baseline (the benchmark only; one run per arm, quiet gate before each):**

| arm | what | why |
|---|---|---|
| `H-cold` | `--no-cache` | the cold start-up every first run after an edit pays |
| `H-fill` | `--cache-dir=<fresh D>` | cache cold: today's store cost; fills D |
| `H-warm` | `--cache-dir=<D>` again | what the warm unit cache alone gives today (C16) |
| `H-cold-log` | `--no-cache` with `ECO_RUN_UNIT_LOG=<row>/u` | ties the rows to step 10's 31.60 s (C17); never used for a decision |
| `H-threads` | `--no-cache --jit-threads=12` | information only (C15): cold pauses with every CPU compiling |
| `H-plan` | `--no-cache --speculate=plan` | information only (C15): cold pauses under the other policy |

Raw data under `/tmp/ecorun/tier-build/step12/meas/S0/`. Record every row of the table above and the
benchmark's recorded fields in this plan's "S0 record" section (added by the implementer) and in
`step12-S0.md`. The two information arms decide nothing in this step: a better pause figure there is
reported to the user (Open decision 6), and no default is changed.

**Thresholds read from S0** (only these; everything else is built, see "Keep or drop"): B2b uses
`start: stub announce`; B4's place in the order uses `start: external-name check`; B3 uses the cold `split facts
(base)` row as it stands before S8; A5's background load uses S3's load figure. A row between 0.2 and
0.4 s may be decided by one second run (this plan's rule; R-B16's own second-run rule is "more than
2 % off its reference"). Unit-log rows never count (C2).

### S1. B1: the data unit (technique; report `step12-S1.md`)

1. Test first: `JitStartup.DataSliceCountFromFacts` (fixtures and the compiler MLIR through the tool,
   step 2): the facts' count equals the clone's count.
2. `buildDataSliceModule` and the oracle test `JitStartup.DataSliceModulesEqual`: for every slice of
   the `test/codegen` pipeline fixtures, the synthetic program, Bench and HttpEcho MLIR, generic print
   with locations equal to the oracle's. Extend `eco-native-lower-check` with `--data-slices-check`
   (prints `identical` or the first differing slice and line) and run it on the compiler MLIR.
3. `UnitScheduler::runPartsBeforeMain`; `UnitScheduler` test (deterministic: no assertion on which
   or how many threads ran parts, since that depends on timing): every part runs exactly once and on
   a compile thread; with one compile thread, called from that thread's own item, it completes (the
   caller takes parts itself); refused after `markMainStarted`; a failing part fails the start with
   its stage. That parts really run at once is shown by the scheduler TSan driver
   (`jit-scheduler-tsan`, extended with a parts case) and by S1's `data: lower slices` row, not by an
   assertion.
4. `produceDataSlices` on both; with a cache each slice is still its own entry (keys unchanged).
5. Tests: `--filter Jit`, `--filter Unit`, `run-eco-run-tests` (plain + the count-loops tiered leg),
   `run-eco-run-cache-test`, the object hashes of every data slice of Bench and the compiler equal
   under `ECO_RUN_TIER_TEST_STARTUP=eager` and `lazy` (eco-run-tiertest, unit log `objects.csv`).
6. Measure `H-cold`, `H-fill`, `H-warm`; report (`data:` sub-rows before and after, peak RSS: parallel
   slices hold up to 8 slice modules at once; if RSS rises over 5 %, try fewer parts and report both).

### S2. A1/A3: program key, item files, cache library (no engine use; no measurement)

1. `EcoRunCache`: `ProgramKey computeProgramKey(const EngineKey&, const Digest &input, uint64_t
   bytes)`; `CachedKind` program values with `kindName`; `ProgramCache` interface (LLVM Support only)
   in a new `runtime/src/jit/EcoProgramCache.h`: `loadModule(key) -> optional<{bytes, setId}>`,
   `load(key, item, setId)`, `store(key, item, setId, bytes)`, `loadFailed(key, item, reason)`;
   directory layout, header reuse, eviction of program directories, `ECO_RUN_CACHE_PROGRAM=0`
   (docs/options.md, EcoRunCacheEnv.def: run-only by prefix).
2. Tests in `EcoRunCacheTest.cpp` (`run-eco-run-cache-test`): `ProgramKeyComponents` (each
   `EngineInputs` field, the input digest, the byte count and each item version change the key; a
   run-only variable does not); `ProgramItemRoundTrip`; `ProgramItemCorrupt` (payload byte flipped,
   header flipped, truncated, wrong kind, wrong set id: each a miss that deletes the file);
   `ProgramSetMixed` (module of set X, plan of set Y: plan missed); `ProgramSymlinkFifoForeign` (as
   K1/K11); `ProgramEviction` (five sets, the oldest directory removed, unit entries untouched, a set
   used in this run never removed); `ProgramStoreAfterEnvChange` (K2 rule).
3. `check-run-cache-env.py`: scan `EcoProgramItems.cpp` and the new header with the engine archives;
   fixture cases: an `ECO_*` read added to a serialiser is unclassified (rule 3), a new file read in
   it is unlisted (rule 4); the program key text is built only from the engine key, the input digest
   and the item versions (a fixture that adds a line fails a new rule 5). Rule 4 already scans every
   source under `runtime/src/jit` except `HOST_ONLY`: the new files' own file reads (the item loads)
   need a `READ_SITES` entry with its reason, or must sit in `EcoRunCache.cpp` (host-only), or the
   script fails on the first build.

### S3. A2: serialisers and the round-trip tool (no engine use; no timed row)

1. `encodeUnitPlan`/`decodeUnitPlan`, `encodeSplitFacts`/`decodeSplitFacts`, module and externs
   items. Tests (`--filter Unit`, new `JitProgramItems*`): round trip equals the original field by
   field on fixtures; hostile inputs (every count and index out of bounds) fail cleanly.
2. `eco-native-lower-check --program-items-check <mlir>`: prepare fresh, serialise every item,
   load into a fresh context, and compare: plan equal; facts arrays equal; for **every** unit the
   unit module's digest from the loaded set equals the fresh one, the same for every data slice and
   every tier-1 unit module; prints the eager load time of the module item and its size (information
   for A5's rule and for the writer's 256 MiB queue bound, A3; never asserted), and the time to write
   the module item (the serialiser's exit exposure, Open decision 7). Run it on the fixtures (test) and on the compiler MLIR and the dev
   compiler MLIR (gate). The load time it prints is a tool row, not a benchmark row: S4's `H-warm`
   row (`  program: module`) confirms it inside the benchmark.
3. Pipeline determinism: the same tool with `--twice` runs the pipeline twice in two contexts and
   compares the generic-print digests of the two modules (information; soundness does not depend on
   it, C12, but warm `eco run` hits and concurrent writers do).
4. If the module round trip fails after `compactCalls`, switch to storing before it (A2) and record
   which.

### S4. A3: the program cache, cold store and warm path (technique; report `step12-S4.md`)

1. `prepareProgram` computes the program key after reading the input (when the cache is open and
   `ECO_RUN_CACHE_PROGRAM` is not `0`), loads the set (A3 order), and hands `loadProgram` either the
   loaded module, plan, facts and externs (skipping parse, verify, pipeline, `compactCalls`, plan and
   the facts build) or nothing (cold path). `PreparedLowering` gains `facts`, `externs`, `setId`;
   `LazyEngine::create` takes prebuilt facts.
2. Cold path with the cache open: after `start` returns, the serialiser stores module, plan, facts,
   externs.
3. `--verbose`: `eco-run: cache: program <key hex12>: hit (module plan facts externs)` or `miss
   (stored after start)`, and per item misses; `ECO_RUN_CACHE_REPORT` lines with the item kinds.
4. Tests. **Determinism:** a shipped run stores nothing it has not finished before exit (JITC_003),
   so whether a short test program's run stored its set depends on host load. `run_cache_test.py`
   retired every case of that kind on 2026-12-18 (its docstring: "cold-then-warm, the warm-cache and
   corrupt-entry cases ... were retired"). Every case below that needs an earlier run to have stored
   something therefore runs on the test host (`--tier-eco-run`, eco-run-tiertest) with a new
   test-only switch `ECO_RUN_TIER_TEST_CACHE_SETTLE=1`: before exit the host waits until the
   program-item serialiser and the cache writer are idle (test hosts only; shipped hosts never wait,
   JITC_003 unchanged). The cache library's own hits, corrupt items and eviction are covered by
   `EcoRunCacheTest.cpp` with `waitIdleForTest` (S2). Cases: `program-cold-warm` (settled first run;
   second run hits every item, output equal), `program-corrupt-module` / `-plan` / `-facts` (each:
   miss, deleted, output equal; a settled run then stores it and the next run hits),
   `program-key-components` (`ECO_MLIR_FOLD=0` and `ECO_JIT_UNIT_MAX_OPS=0` each give another program
   key, read from the `--verbose` key line, no store needed; `ECO_RUN_UNIT_LOG` does not),
   `program-input-deleted` (`--delete-input` with a settled warm set), `program-off-switch`
   (`ECO_RUN_CACHE_PROGRAM=0`: no program files, units still cached; absence holds whatever the timing),
   `program-short-run` (a shipped-host run of a program that exits at once returns without waiting,
   shown by the serialiser's `processExiting` count line, not by timing; a later settled run stores
   the set), `program-concurrent` (two processes, one key: no mixed set loaded, both outputs right;
   holds under any interleaving). An exit test: a test-host hook (a new value `serialise` of the
   existing `ECO_RUN_TIER_TEST_HOLD`, today `lower|lower-no-finish`) holds the serialiser **inside**
   the module item's bytecode write (in its output stream), where exit is most exposed (A3, Open
   decision 7), and a second value holds it between items; 20 runs exit with each, every run's status
   and output right (as 06's exit tests). A fatal-error test: a test hook makes the serialiser's
   allocation fail; the run's status and output are right and nothing is stored (A3 (1)).
5. Measure `H-fill` (store cost: total wall within +2 % of the `H-fill` of S4's kept "before" binary,
   which S2 and S3 changed, peak RSS within +5 %) and `H-warm` (the saving); `H-cold` only if the
   cold path's code changed beyond the key computation (it should not); the program set's size on
   disk (`du` of `prog/`). An `H-warm` row whose `eco-run: cache: program` line is not `hit` (the
   fill's store was dropped at exit, or skipped on a full queue) measures no program cache: it is
   reported with the fill row's cache report, not taken as the technique's figure. Report.

### S5. A4: the manifest (technique; report `step12-S5.md`)

1. Manifest item, writer merge and rewrite rules (as the last-run record), the in-memory map, the
   warm-hit path in `produce`, the slice path and `lowerHot`; data slices' pre-link names from facts.
2. Tests, every one whose earlier run must have stored on the test host with
   `ECO_RUN_TIER_TEST_CACHE_SETTLE=1` (S4 item 4) and `--speculate=off` (as `run_cache_test.py` runs
   every case, so the set of units looked up does not depend on timing): `manifest-warm` (settled first
   run, then a second: no `cache digest` rows in the report for hits, every unit hit, output equal),
   `manifest-request-differs` (eco-run-tiertest: a warm set
   written under `ECO_RUN_TIER_TEST_DETECT=sample`, then a run under `count-loops`: counted units miss
   their manifest entries and are lowered with counters, `tierEntries >= 1` as in the tier legs),
   `manifest-stale-entry` (entry file deleted: fallback computes the key, output equal),
   `manifest-wrong-set` (manifest of another set id ignored); `JitTierCache/*` extended: a `hot`
   manifest entry is looked up only in the tier job after the unit is hot (the fake cache records the
   order).
3. Measure `H-fill` and `H-warm` on a fresh D (the manifest is written by the fill run); report the
   lazy pause rows, `data: cache`, and the manifest's hit and miss counts.

### S6. B2: lazy symbols (technique; report `step12-S6.md`)

1. Tests first (`test/jit/JitStartupTest.cpp`, in the `test` binary, both linkers): after linking a
   unit that calls, takes the address of and loads the slot of functions of other units, the resolved
   addresses equal `stubAddress(i)` / `slotAddress(i)`; a counting unit's counter symbol resolves to
   its word; `lookupAll` of a never-referenced program function returns its stub; an unknown name
   fails the link with today's message; a program function named like a runtime symbol fails `start`
   with stage `Link` naming it (hand-written MLIR fixture).
2. The generator, the collision check, removal of the eager calls.
3. B2b only if S0's `start: stub announce` ≥ 0.3 s: the code map's stub naming, with `JitTooling`
   crash-in-stub and perf-map cases.
4. Tests: as S1 item 5, plus `run-eco-run-tests`'s crash and perf-map cases, the elm-core leg under
   tiering with `ECO_GC_WALK_CHECK=1`, `ECO_JIT_LINKER=rtdyld` on the quick JIT list (`aot-e2e-runner`
   directly, R-B6), `jit-tier-tsan`.
5. Measure `H-cold` and `H-warm` (the symbols are defined on both paths); the generator also runs at
   every link, so report `JIT link + load` and the lazy pauses too (a slower link would show there).
   Read `JIT link + load` on `H-cold` only: on a cache arm the row also holds the digest, lookup and
   check time of every lookup (Current state 1).

### S7. A5: background module load (technique, only if the load is ≥ 0.3 s; report `step12-S7.md`)

The latch, the waits, the deferred binding (A5). Tests: a warm run whose first unit misses waits for
the latch and is right; a test hook (test hosts only) holds the loader on a latch that opens only
once `markMainStarted` has run, while start-up units hit through the manifest, so `main` provably
starts before the module is loaded (no sleep, no timing); an exit while the loader is held is right
(status and output); `jit-scheduler-tsan` case with the latch. Measure `H-warm` (`  program: module`
moves off the path to `main`; pauses may rise if a miss waits on the latch).

### S8. B3: lazy base facts (technique, only if the cold row is ≥ 0.3 s; report `step12-S8.md`)

Tests first: `JitStartup.LazyFactsEqual` (for every unit of the fixtures and the compiler, through the
tool, the unit module built with lazy facts prints identically to one built with eager facts; the
`eco-list-chunks` equivalence of B3 on the JIT E2E corpus and the compiler); a TSan case with eight
threads building unit modules of overlapping units from one lazy facts object. Measure `H-cold` (warm
runs load the facts and are unchanged; check `H-warm` only if the warm path's code changed); report
the lazy pauses as well as the start-up row: the forced edges move to speculative thread 1 right
after `main` and delay speculation (C9), which can add cold pauses that cancel the start-up saving.

### S9. A5: cached tier facts (technique; report `step12-S9.md`)

`prepareTier` loads or stores `tierfacts`; test: a warm run's tier-up of a unit uses the loaded facts
(unit log tier row, `--verbose` facts line says `loaded`), and the tier-1 object's hash equals a cold
run's. Measure `H-fill` and `H-warm`; report the `--verbose` tier line's facts time (1.483 s built
today) and the total wall. On the Hello build the facts are built on a tier thread after `main`, so
the start-up rows cannot move; the expected effect on the total wall is within noise. It is kept by
the facts time (at least 0.1 s less, loaded instead of built) and an unchanged-or-lower total wall;
its main value is for long runs, which the final round shows.

### S10. B4: the external-name check on a background thread (technique, U12; report `step12-S10.md`)

1. Tests first (deterministic; nothing depends on which thread finishes first): a hand-written MLIR
   fixture whose functions and a data global name symbols missing from the table: the run fails before
   `main` (the guest prints nothing), stage `Symbols`, the message lists every missing name in today's
   order, exit status as today; the same with the job held on a test-host latch until every other
   start-up stage has failed or finished (`ECO_RUN_TIER_TEST_HOLD=extern-check`, a new value), so
   error precedence is shown, not hoped for; a fixture with no missing name runs normally; with a warm
   program cache the same fixtures give the same messages (the `externs` item path). Compare the
   message text byte for byte with the build before S10.
2. The job (B4: scheduler part or registered dedicated thread), the join and error precedence in
   `start`, the warm path on the `externs` item.
3. Tests: as S1 item 5, the crash-report case of `run-eco-run-tests` with a crash forced on the job's
   thread (test host hook), `jit-scheduler-tsan` with the job running beside the data slices.
4. Measure `H-cold` and `H-warm`; report `start: external-name check` (now the join's wait) and time
   to `main`.

### S11. Final measurement round (every other benchmark) and the decision record

See "Final measurement round". Only here are the self-compile, Bench, `eco run` and the R-B9 pair run.

### S12. Invariants, documentation, As built

`design_docs/invariants.csv` rows (below), `docs/eco-run.md` (start-up and the program cache),
`docs/options.md` (`ECO_RUN_CACHE_PROGRAM`), `design_docs/theory/backend/native-drivers.md` (the
start-up sequence: generator, slices, program cache), this plan's "As built", front matter.

---

## Testing cadence (user ruling U14, 2026-12-20; wins over any per-sub-step test list below or above)

The user asked that testing for each stage be kept short. Every stage follows this loop, and
nothing heavier runs until the end:

1. **Build only what changed:** `cmake --build build --target eco-run eco-run-tiertest test`
   (plus `eco-native-lower-check` where S1/S3 need it). Step 12 is C++ only: never `full` during the
   stages.
2. **The stage's own new tests only:** `build/test/test --filter <the stage's new cases>`.
3. **Targeted extras only where the stage touches them:** cache stages (S2-S5, S9):
   `run-eco-run-cache-test` and `check-run-cache-env.py` (with its fixture test); stages that add
   concurrency (S1 parallel slices, S6 symbol generator, S7 background load, S10 background check):
   `jit-scheduler-tsan` (build + run).
4. **Correctness on the benchmark itself:** one untimed Hello run with the unit log on, whose
   object SHA-256s (`objects.csv`) equal S0's baseline run's on every object both lowered (gate 1
   restricted to the Hello build, cold; and warm for cache stages); and every timed row's
   `hello.mlir` equals the reference (gate 6). This replaces corpus and parity runs per stage.
5. **Measure** the stage's Hello arms (quiet gate before each, one run per arm), then the
   per-technique report.

Budget: about 10-12 minutes of build and run time per stage. No `full`, bootstrap, stress, eco-run
script legs, parity legs or corpus runs during the stages, except:

- **One mid-way checkpoint after S5** (the warm path and the manifest change what every warm run
  does): the four eco-run script legs (`run-eco-run-tests`, `-tiered`, `-tier`, `-tier-drain`),
  once.
- **Once, at the end, before the final round (S11):** `full`; `bootstrap`; `stress`;
  `jit-scheduler-tsan` and `jit-tier-tsan`; the four script legs; gate 1 on Bench, Hello and the
  self-compile (tiering on; Bench `--list` also under `ECO_JIT_LINKER=rtdyld`); gate 2
  (prepared-set equivalence); gate 4 reduced to two passes of the JIT E2E corpus on one fresh cache
  directory (cold, then warm), whose failure sets equal today's. **No tier parity legs**
  (`run-jit-run-e2e-tier`) unless the user asks.

Known residual risk, accepted by the user: a fault that only some corpus programs trigger and that
the Hello build and the unit tests miss is found only in the final pass. Step 12 changes how the
program is loaded and linked, not code generation, and the per-stage object identity over the
~11,000 units the Hello build lowers covers most of that risk.

## Correctness gates (all must pass before the step is done)

These are correctness checks, not benchmarks: their runs are not timed and no figure is taken from
them. The per-technique check (rule 2 above) is gate 1 restricted to the Hello build; the whole of
every gate runs once all techniques are in, before the final round.

1. **Object identity.** For every object a run lowers, its SHA-256 (unit log `objects.csv`) under the
   new start-up equals the eager start-up's: eco-run-tiertest, `ECO_RUN_TIER_TEST_STARTUP=eager
   --no-cache` against each of `lazy --no-cache`, `lazy` cache cold, `lazy` cache warm (objects of hits
   are the stored bytes), on Bench (`--list` and one workload), HttpEcho, the Hello build and the
   self-compile, with tiering on (count-loops) and with `--tier=off`; compared on the objects both
   runs lowered (speculation's choice depends on timing), which must include every unit lowered on
   demand and every tier-1 object of units tiered in both. Bench (`--list`) also under
   `ECO_JIT_LINKER=rtdyld` (one data object, no slices; B2's generator through RuntimeDyld), so
   the "both linkers" of the index row holds.
2. **Prepared-set equivalence:** `eco-native-lower-check --program-items-check` and
   `--data-slices-check` report `identical` on the compiler's optimized and dev MLIR.
3. **Suites:** `--filter Jit`, `--filter Unit`, `run-eco-run-tests` (plain and the count-loops tiered
   leg), `run-eco-run-cache-test`, `run-eco-unit-digest-test`, `check-run-cache-env.py` with its
   fixture test, `jit-scheduler-tsan`, `jit-tier-tsan`, one elm-core leg under tiering with
   `ECO_GC_WALK_CHECK=1`, tier-0/AOT object hashes with tiering off (AOT objects byte-identical: B3
   touches `EcoSplit.cpp`).
4. **Whole corpus:** the JIT E2E suite (`run-jit-run-e2e`, 1,736 programs) three times with the new
   start-up: `--no-cache`, then with `ECO_RUN_EXTRA_FLAGS=--cache-dir=<fresh dir>` cold, then warm on
   the same directory; each run's failure set equals today's (R-B24/R-B25's known pre-existing
   failures, taken from `/tmp/ecorun/tier-build/gates/`) and no output differs from the `--no-cache`
   run.
5. **Untiered paths:** the R-B9 pair (untiered `-O2` and `-O0` self-compile, `--no-cache`) runs in the
   final round; its outputs must equal the reference (B touches every run's start).
6. **The benchmark's output:** every Hello row's `hello.mlir` has the SHA-256 of S0's first `H-cold`
   row (the harness checks it, as `detect-run.py`'s `W3.ref` does); a row with another output is a
   correctness failure, not a figure.

---

## The benchmark (every sub-step; U11)

One benchmark only during development: **the Hello build**. No other workload is run, timed or
untimed, for a figure before S11 (correctness gates are not figures).

**Command** (as `/tmp/ecorun/tier-build/step10/meas/run10.py` runs W3 through
`benchmarks/eco-run-tiering-detect/detect-run.py`'s `hello`, and as
`/tmp/ecorun/tier-build/step05/meas/run.py`'s `hello` did; the recorded step-10 row is
`step10/meas/W3/A3p1-new/rec.json`). In a fresh directory `<P>` holding a copy of
`/work/examples/system/elm.json` and `/work/examples/system/src/`, with `<R>` the row's directory:

```
python3 /tmp/ecorun/tier-build/bin/quiet-gate.py --max-wait 900      # record the printed reading
cd <P> && env -i HOME=$HOME PATH=/usr/bin:/bin LANG=C.UTF-8 \
  /usr/bin/time -v -o <R>/time \
  /work/build/runtime/src/codegen/eco-run <CACHE> --verbose --report-lowering --optimize \
    --program-name=eco /tmp/ecorun/tier-build/keep/tier00/compiler.mlir -- \
    make src/Hello.elm --optimize \
    --local-package eco/system=/work/system-kernel \
    --local-package eco/experimental=/work/experimental-kernel \
    --output=<R>/hello.mlir  >  <R>/out  2>  <R>/err
```

(core dumps off, as the harness's `RLIMIT_CORE` 0). `<CACHE>` is `--no-cache` or `--cache-dir=<D>`.
Differences from step 10's W3 row, on purpose: no `ECO_RUN_UNIT_LOG` (C17; only the `H-cold-log` arm
sets it), and `<P>` is recreated for every row (the guest's own `eco-stuff` cache must not carry over)
**at one fixed path** (`/tmp/ecorun/tier-build/step12/meas/P`, removed and copied again before each
row): the cache's last-run record and its prefetch are keyed by the current directory and the
program name (plan 13 Design 10.1), so a warm row in another directory than its fill would never
find the fill's record and would not measure what a user's rerun gets. step 10's harness made a new
`<row>/probe` directory per row; that was harmless only because every step-10 Hello row ran
`--no-cache`.
Harness: copy `run10.py` and the `hello` path of `detect-run.py` to
`/tmp/ecorun/tier-build/step12/meas/run12.py`, drop the unit log from `base_env` except for
`H-cold-log`, add the arms and the recorded fields below; raw data under
`/tmp/ecorun/tier-build/step12/meas/<substep>/<arm>/`.

**Arms** (each technique names the ones it runs):

| arm | `<CACHE>` and extras | measures |
|---|---|---|
| `H-cold` | `--no-cache` | cold start-up: every run after an edit |
| `H-fill` | `--cache-dir=<D>`, D fresh (`/tmp/ecorun/tier-build/step12/meas/<substep>/cache`) | cache cold: the store's cost; fills D |
| `H-warm` | `--cache-dir=<D>` right after `H-fill` on the same D | warm start-up: an unchanged rerun |
| `H-cold-log`, `H-threads`, `H-plan` | S0 only (see S0) | tie to step 10; information on cold pauses |

`H-fill` is itself timed (it is the fill run); no untimed fill. Since speculation depends on timing,
D's contents differ a little between fills; this is accepted.

**Recorded for every row:** the quiet-gate reading the row started at; `eco-run`'s SHA-256; time to
`main`; total wall, user+sys CPU, peak RSS (`/usr/bin/time -v`); every start-up row of S0's table and
of the techniques' rows; `MLIR parse + verify`, `MLIR lowering pipeline`, `JIT unit plan`; lazy pauses
(total, count, longest), `units lowered after main`, `speculative units lowered`/`used`/`unused`,
`JIT link + load` (on cache arms it also holds digest, lookup and check time: compare it only
between rows of the same arm); the `--verbose` tier line (units tiered, facts time); for cache arms the
`eco-run: cache:` lines and the size of D after the row (`du -sb` of the unit entries and of `prog/`
separately); the output's SHA-256 (gate 6).

**Rules (R-B16/R-B17):** quiet gate before every row, its reading recorded, no other waits; one run per
arm, a second only when a figure is more than 2 % off what the technique should leave unchanged, or a
threshold row lies between 0.2 and 0.4 s; timed runs serially; no background load; no build or other
heavy job running during a row (the step-11 agent is done by then, U11 schedule).

---

## Final measurement round (S11, at the very end of the step; U11)

Only after every technique is in or dropped and every correctness gate passes. Keep the pre-step
binaries (`eco-run`, `eco-run-tiertest`, `eco`, as S0 built them on the step-11 tree) under
`/tmp/ecorun/tier-build/keep/step12/before/` with their SHA-256 (S0 copies them). One run per arm,
quiet gate before each, as above. `old` = the kept pre-step binary, `new` = the binary after S10.

| workload | arms | checks that |
|---|---|---|
| the Hello build | old and new × `H-cold`, `H-fill`, `H-warm` | the step's result on its benchmark |
| the self-compile (W1; command: `run10.py`'s `selfc`, `--program-name=eco` on `compiler.mlir`, `r14.long_args`) | old and new × `--no-cache`, fill, warm | start-up gains carry over; a long run is not slower; the cache's store does not slow a long run |
| Bench jit-core, one pass (W4, as step 10) | old and new, `--no-cache` | the timed region is not slower (start-up is outside it) |
| `eco run --optimize` of `src/Hello.elm` in a copy of `examples/system` (the `eco` rebuilt by `--target full` at the step's end, or the existing one if the coordinator says it is current; old and new differ only in the eco-run that `eco` execs, chosen with `ECO_RUN=<binary>`, which `locateEcoRun` reads first) | old and new × cold (the project's `eco-stuff` removed) and warm | the user's path: small programs not slower |
| the R-B9 pair (untiered `-O2` and `-O0` self-compile, `--no-cache`, new only) | | outputs equal; untiered start not slower than R-B23's references |

Report per row: the benchmark's recorded fields (above), and for the self-compile the tier lowering
and units tiered.

**Expected-gain targets, stated in advance** (expectations, not gates; a miss is recorded with its
cause):

| comparison (Hello build unless named) | target |
|---|---|
| new vs old `H-cold`, time to `main` | ≤ 12.0 s (from about 18.2 s with the unit log, somewhat less without it, S0; data unit ≤ 1.3 s) |
| new `H-warm`, time to `main` | ≤ 2.5 s (≤ 1.5 s with A5's background load) |
| new `H-warm`, total wall | ≤ 8 s |
| new vs old `H-warm`, time to `main` | old `H-warm` minus at most 2.5 s (old `H-warm` is unmeasured until S0; the earlier "at least 14 s less" assumed it near 16.5 s, which nothing measured supports) |
| new vs old `H-fill`, total wall | not higher by more than 2 % beyond the cold saving; peak RSS ≤ +5 % |
| self-compile new vs old `--no-cache` | at least 5 s less |
| self-compile new vs old warm (90.5 s today, R-B23) | at least 12 s less |
| `eco run` Hello program, cold and warm | within ±2 % or ±10 ms of old, whichever is larger |
| Bench jit-core, new vs old | within ±1 % |
| program set of the compiler on disk | reported (no estimate verified: the input is 15.65 MB of eco-dialect bytecode, the stored module is the post-pipeline LLVM-dialect module of 6.47 M ops, so 30-80 MB is a guess; S3's tool prints it) |

The round's record, with every technique's report, goes into this plan's "As built" and a short
decision-record section.

---

## Acceptance

1. S0's record filled in; every technique built, measured and reported (`step12-<substep>.md`), or
   recorded as not built by its threshold; each kept or dropped by the rule.
2. Every correctness gate passes.
3. The final round recorded with every row and the targets marked met or missed.
4. Invariant rows and documents updated; front matter `done` (or `partial` with `remaining`).

## Invariants and documentation

Read before changing code: `design_docs/invariants.csv` (CGEN_081, CGEN_106, CGEN_107, CGEN_108,
HEAP_101, HEAP_102, HEAP_105, HEAP_106, JITC_001-003, SYS_009, SYS_010, SYS_011), `THEORY.md`,
`design_docs/theory/backend/native-drivers.md`, plan 13's Designs 4-10.

**New rows (ids reserved, see "For the index"):**

- **JITC_005 `JitProgramCache`**: the program key's text and inputs; the items and their versions;
  the set id binding; load order and validation; a failed item is a deleted file and a miss, never a
  failure or a changed output; the store after `start` succeeded, by a detached serialiser, never
  awaited at exit, only while the keyed environment is unchanged; eviction of at most
  `kProgramSetsMax` program directories; nothing process-specific is stored.
- **JITC_006 `JitUnitManifest`**: manifest lines keyed by kind, unit or slice, request digest, under
  one program key and set id; used only by the lookup the engine makes anyway, at the same moment
  (the hot rule of JITC_001 unchanged); a hit's pre-link check as today, a data slice's expected names
  from the facts; a miss falls back to the module digest.
- **CGEN_111 `JitPreparedModule`** (reserved now; added to `invariants.csv` when S4 lands the program
  cache, extended by S7; not added at all if part A is dropped): a prepared set loaded from the
  cache yields unit modules, data slice modules and tier-1 unit modules that print identically to a
  fresh prepare of the same input and settings (the tool's check); with the background load no code
  path reads the module before the latch.

**Amended:** CGEN_106 (the stub and slot symbols are defined on first reference by the engine's
generator from the stub block written at start for every function; the data unit's slices are built
from their own globals and lowered in parallel, each slice's module unchanged); JITC_001 (a hit may be
found through the manifest; the key is still the digest of the module the unit's request lowers, as
computed by the run that wrote the manifest under the same program key and set id); JITC_002 (the
program-item sources are scanned; rule 5); JITC_003 (program items and the manifest are written by the
writer; the serialiser thread; never awaited at exit, or the bounded wait of Open decision 7);
HEAP_106 (the tier facts are built or loaded); CGEN_108 (a counting unit's counter symbol is still an
absolute symbol of the engine, now defined on first reference by the generator); SYS_009 (a fatal
error or bad-alloc report on the program-item serialiser or the module loader thread stores or loads
nothing and never ends the run, A3; B4 leaves SYS_009's "symbols missing from the JIT table" failure
before `main` as it is, U12). Outside `invariants.csv`: index 3.1.1 item 6 of
`plans/eco-run-jit.md` ("Its symbols `n` and `__eco_slot.n` are ORC absolute symbols") gains "defined
on first reference". Verified unchanged: HEAP_101, HEAP_105, SYS_011 (unless B2b; B1's parts run on
compile threads, whose stacks are registered), SYS_010.

## Risks

| risk | mitigation |
|---|---|
| bytecode round trip is not exact (unregistered `eco.mcall`, properties, locations): warm runs miss every unit | S3's tool; store before `compactCalls` as the fallback; misses are never unsound |
| an input of the prepared set missing from the program key: a wrong set | the key reuses the engine key; `check-run-cache-env.py` rule 5 and its fixtures; `ProgramKeyComponents` and `program-key-components` |
| a mixed set (concurrent writers, nondeterminism) | the set id in every item key; `ProgramSetMixed`, `program-concurrent` |
| a manifest entry of another request | request digest per line (C11); `manifest-request-differs` |
| the serialiser (or the S7 loader) running MLIR code during process exit, after static destructors began | leaked objects only; flag checked between items; the module's bytecode write itself cannot stop part-way, so Open decision 7; exit tests with the serialiser held inside the module write and between items; no `atexit` added (TLA canary M6 untouched) |
| an LLVM fatal error or bad-alloc report on the serialiser or loader ends the run with 125 (`fatalLlvmError` returns only for speculative compile threads) | handled like a speculative job (park, store nothing); SYS_009 amended; a test-host fault hook test (S4 item 4) |
| the module item is too large for the writer's 256 MiB queue bound, or the fill's queue is full when it is handed over | S3 prints the size; a skipped store is a miss next run, counted; the `H-warm` row checks the program cache line says `hit` (S4 item 5) |
| end-to-end cache tests that need an earlier run to have stored are not deterministic (stores race exit) | the test-host settle switch `ECO_RUN_TIER_TEST_CACHE_SETTLE=1` (S4 item 4); the library's own cases wait with `waitIdleForTest` |
| short runs never store a set | recorded; Open decision 3 |
| the direct slice builder differs from today's | the oracle print test on fixtures and the compiler; objects compared |
| parallel slices raise peak RSS | bounded by the compile thread count; RSS reported; fall back to fewer parts if over +5 % |
| ORC generator semantics on the LLVM 24 pin | read before building; tests on both linkers; `jit-tier-tsan` |
| a program symbol shadowed by a runtime name after B2 | the eager collision check and its fixture |
| lazy facts race | per-node `once_flag`; TSan case |
| disk use: a program set per edit | at most 4 sets; reported |
| step 11 lands in the same functions | step 12 starts after step 11 lands (U11); re-read as landed; no shared design element |
| one benchmark during development hides a cost elsewhere (a slower link per unit, a store that slows a long run, a slower small `eco run`) | the final round runs the self-compile, Bench, `eco run` and the R-B9 pair old against new; each technique's report names the rows it could slow (e.g. S6: `JIT link + load`) |
| one run per arm: a small gain or loss lost in noise | decisions read the technique's own start-up rows (serial work, low noise), not the total wall alone; a second run when a figure is >2 % off or a threshold row is 0.2-0.4 s |
| the Hello build's warm figures depend on speculation's choices in the fill run | accepted and stated; the warm arm always follows its own fill on a fresh D |

## Removal list (if a part is not kept)

- B1: `runPartsBeforeMain` and its tests; `buildDataSliceModule`; restore `buildDataUnitModuleFor`'s
  use. If kept: remove `buildDataUnitModuleForOracle` and the tool's `--data-slices-check` after the
  step's acceptance (or keep the oracle in the tool only).
- B2: the generator and collision check; restore the `defineAbsolute` calls.
- A: `EcoProgramCache.h`, `EcoProgramItems.{h,cpp}`, the serialisers, the program `CachedKind` values,
  the `prog/` layout and eviction, the manifest, `ECO_RUN_CACHE_PROGRAM`, the tool modes, the new test
  cases, JITC_005/006 (status `retired`), the amendments.
- A4 alone (manifest dropped, program cache kept): the manifest item and kind, its lookups in
  `produce`, the slice path and `lowerHot`, the facts-based slice names, JITC_006 (status `retired`).
- A5 background load: the latch, the waits and the deferred binding; the module loads eagerly.
- A5 tier facts item: the `tierfacts` item and kind; `prepareTier` builds as today.
- B3: the lazy mode of `SplitFacts`.
- B4: the background job, the join and its error precedence; the check runs on the main thread in
  `loadProgram` again (it is never removed, U12).
- The test switch `ECO_RUN_TIER_TEST_STARTUP` once no arm or gate needs it.
- With part A: the test-host settle switch `ECO_RUN_TIER_TEST_CACHE_SETTLE` and the `serialise`
  values of `ECO_RUN_TIER_TEST_HOLD`.

## Open decisions for the user

1. **Per-unit pipeline**: a later step (B5's findings) that reverses M32 (1), or not. Recommendation:
   decide after S11 shows the remaining cold start. It is the only item that could shorten the cold
   pipeline (6.81 s); nothing in step 12 starts it.
2. **Program set budget**: at most 4 sets per cache directory, outside the 1 GiB unit cap
   (recommended), or counted inside the cap.
3. **Short runs**: keep JITC_003's "never awaited at exit" (recommended; a program whose runs are
   all shorter than the serialisation never stores a set), or allow a bounded wait for program items
   only (amends JITC_003).
4. **Fix A** (tier facts reuse the base graph; decision record 7.4): bundle into step 12 as S8b, or
   leave.
5. **The up-front external-name check**: closed by U12 (2026-12-20): kept, and its background-thread
   form (B4, S10) is built.
6. **Cold pauses through existing knobs** (C15): if S0's `H-threads` (`--jit-threads=12`) or `H-plan`
   (`--speculate=plan`) shortens the cold Hello build's pauses clearly, whether to change the default
   (it changes CPU use and memory for every program; the cap of 8 threads and `refs` were chosen by
   earlier plans of the JIT series). Not changed by step 12.
7. **The serialiser at exit**: **closed by U15 (2026-12-20): option (a), "wait for the write".**
   `finishForExit` waits only while the module item's write runs (at most one write); the plan,
   facts and externs items stay cancellable; JITC_003 amended (S4). The question as it was put:
   (A3, found by the adversarial review): every other thread that runs
   MLIR code is stopped before a normal exit runs static destructors (`finishForExit` cancels and
   waits for compile-thread work and the tier facts build), but the module item's bytecode write
   cannot be cancelled part-way, and JITC_003 says nothing in the cache is awaited at exit. Options:
   (a) treat the serialiser as work in flight that `finishForExit` waits for, bounded by the length of
   one module write (S3's tool prints it; it may be seconds), only while that write is running (amends
   JITC_003; the plan, facts and externs items stay cancellable); (b) keep "never awaited" and accept
   the write running through exit, after showing on the LLVM 24 pin that MLIR's bytecode writer touches
   no object a static destructor frees (UNVERIFIED; a crash there would end a finished run by a
   signal); (c) write the module item only from a run that is still far from its exit, which no run can
   know. Recommendation: (a) if S3's write time is under about 1 s, else decide with the figure. This
   is the coordinator's or the user's call before S4 is built; S2 and S3 do not depend on it.

## As built (2026-12-20)

Every figure is from the Hello build (`H-*`, quiet gate, one run per arm). The reports are
`/tmp/ecorun/tier-build/reports/step12-<substep>.md`. "main" is the time from process start to
guest `main`; the times are in seconds. The binaries are kept in `keep/step12/<substep>-after/`.

### Technique by technique

| sub-step | technique | kept | effect on the Hello build |
|---|---|---|---|
| S0 | timer rows and baseline | - | H-cold main 16.41, wall 29.44; H-warm main 16.85, wall 21.50 |
| S1 | B1: data slices built from their own globals, lowered in parallel | yes | data unit 6.53 → 0.88; H-cold main 16.41 → 11.48 |
| S10 (cold) | B4: external-name check on its own thread, joined before main | yes | H-cold main 11.48 → 9.27 |
| S6 | B2: stub, slot and counter symbols from a definition generator | yes | stub symbols 0.45 → 0.04; at first the saving moved into the check join (cold) |
| S2-S4 | A1-A3: program cache (module bytecode, plan, facts, externs) | yes | H-warm main 9.97 → 3.94, wall 14.86 → 8.44; fill RSS +8 % |
| S5 + R-B36 | A4: unit manifest; module item streamed into the cache file | yes | H-warm main 3.94 → 3.69, wall 8.44 → 6.69 |
| R-B37 | manifest-miss key reuse (verified: 2,804 keys, 0 differ) | yes | warm `cache digest` 0.66 → 0.11; wall 6.69 → 6.52 |
| S7 | A5: background module load behind a latch; facts carry local linkage | yes | H-warm main 3.73 → 0.77, wall 6.52 → 3.64; warm RSS +350 MB (accepted) |
| R-B38 | cold-path fallback when the background parse or bind fails | yes | rows within noise; kept input ≤ its size until the latch |
| S10 (warm) | externs item read instead of the walk | yes | check 0.000 on warm |
| S6b | B2 extended to the per-unit swap words | yes | H-warm main 0.78 → 0.59 |
| S8 | B3: lazy base facts | not built | cold `split facts (base)` 0.237 < 0.3 threshold |
| R-B39 | parallel cold external-name walk on the context's pool (modules of 4,096 top-level ops or more) | yes | H-cold main 9.71 → 9.38; check job 1.83 → 0.39 |
| S9 | A5: cached tier facts | yes | tier facts loaded in 0.08-0.11 instead of built in 1.4-1.5 (tier thread); wall unchanged |
| - | B5: the per-unit MLIR pipeline | not built (out of scope, M32 (1)) | - |

### Deviations from the plan

- **R-B37.** A manifest hit whose object is absent stores under the manifest's key ("a miss takes
  today's path" no longer holds for that case). The test host's
  `ECO_RUN_TIER_TEST_MANIFEST_VERIFY=1` recomputes and compares the key.
- **R-B38.** The input is kept until the latch opens, and a bad set falls back to the cold path in
  the same run.
- **R-B39 and S6b.** Two extensions beyond the plan, each kept by the 0.1 s rule.
- **Item versions.** facts and tierfacts are at 2 since S7 (the local-global node bit).
- **A failing start stores no program set.** S10's "warm cache gives the same message" therefore
  holds trivially: there is never a set for such a program.
- **End-gate fix.** `LazyEngine::create` joined the background check only after the engine it had
  built (owning the context, module and JIT) was destroyed. After R-B39 this crashed every time on
  a `create` failure (`JitTier/Select`). The engine is now declared before the guard, and the loader
  loads every dialect before the check thread starts.
- **End-gate test fixes.**
  - Three stale unit tests: the facts magic is now 2, and the check job counts as a registered
    thread.
  - `crash-extern-check` runs on the test host with its hold. gdb lost processes that died while
    start-up threads were being created.
  - The gate harness keys loop-entry objects by loop id.

### Correctness gates (end of step, binary `da3623da…`)

| gate | result |
|---|---|
| 1, object identity | identical on all 31 comparisons: eager start-up `--no-cache` vs lazy `--no-cache`, cold and warm; on Bench `--list` and binary-trees, HttpEcho, Hello and the self-compile; tier on and `--tier=off`; Bench `--list` under rtdyld |
| 2, prepared-set equivalence | `--data-slices-check` and `--program-items-check` `identical` on the optimized and dev compilers |
| 3, suites | `full` (unit tests 0 failed after the fixes above), the four script legs, run-eco-run-cache-test 54/54, run-eco-unit-digest-test 17/17, check-run-cache-env and fixtures, jit-scheduler-tsan, jit-tier-tsan, elm-core walk leg 114/114, tier-0/count/tier-1/sites/entries/AOT hashes identical to step 11's |
| 4, corpus | cold and warm on one fresh `--cache-dir` (`--no-cache` pass not repeated): warm failure set equals today's 9; cold adds `FileWatchNewTreeTest` (an inotify timing failure under load, which passes 3/3 alone) |
| 5, R-B9 pair | `-O2` 136.6 s, `-O0 --tier=off` 141.7 s (R-B23 medians: 142.2 and 150.6); outputs equal |
| 6, benchmark output | every Hello row's output equals the reference |
| also | bootstrap, stress, run-max-smoke |

- One occasional gdb flake was seen: `crash-tier-facts`, a pre-existing case, failed in 1 of 3
  tiered legs and passes 8/8 alone on both the old and the new binary.

### Final round (S11; old = `keep/step12/before`, new = `keep/step12/final`)

| workload | arm | old | new |
|---|---|---|---|
| Hello build | H-cold main / wall | 16.43 / 29.76 | **8.68 / 22.24** |
| | H-fill main / wall / RSS GiB | 17.06 / 31.66 / 3.42 | 8.69 / 24.60 / 3.65 |
| | H-warm main / wall / RSS GiB | 16.32 / 20.79 / 3.12 | **0.60 / 3.54** / 2.48 |
| self-compile | `--no-cache` main / wall | 16.74 / 107.67 | 9.60 / 98.96 |
| | fill main / wall | 18.42 / 108.56 | 9.88 / 102.21 |
| | warm main / wall | 17.89 / 91.16 | **0.77 / 72.62** |
| Bench jit-core (W4) | geomean ms | 77.88 | 77.61 |
| `eco run --optimize` Hello | cold / warm wall | 0.35 / 0.24 | 0.33 / 0.22 |
| R-B9 pair (new only) | `-O2`, `-O0 --tier=off` wall | | 136.58, 141.74 |

- **Self-compile tier-ups:** new no-cache 2,408 units, 38.1 s lowering; warm 2,422 units, 1.0 s
  (cache hits), facts loaded in 0.08 s.
- **One program set on disk:** about 115 MB for the compiler. The module is 82.2 MB, the plan 9.8 MB
  and each of the two facts items 10.6 MB; the externs and manifest items are small.

**Targets.**
- **Met:**
  - H-cold time to main ≤ 12.0 s (8.68).
  - H-warm time to main ≤ 1.5 s with A5 (0.60).
  - H-warm wall ≤ 8 s (3.54).
  - New vs old H-warm main (16.32 → 0.60).
  - H-fill wall not over 2 % beyond the cold saving (+0.46 s, 1.5 %).
  - Self-compile `--no-cache` at least 5 s less (−8.7 s).
  - Self-compile warm at least 12 s less (−18.5 s).
  - `eco run` within ±2 % or ±10 ms: it is 20 ms faster, never slower.
  - Bench within ±1 % (−0.35 %).
- **Missed: H-fill peak RSS ≤ +5 % (+6.7 %).** The cause is the program-set store after start (the
  module's serialisation and the tier facts), as reported at S4. The fill is a one-off run per
  program and settings.

## Decision record (2026-12-20)

1. **Kept:** B1, B4 (cold and warm), B2 (with the swap words), A1-A5 (program cache, manifest,
   background load, tier facts). Also kept: the coordinator's extensions R-B36 to R-B39.
2. **Not built:**
   - B3 (lazy base facts), below its 0.3 s threshold.
   - B5 (the per-unit pipeline), out of scope by M32 (1); findings only, for a later step on the
     user's word.
3. **Accepted costs:**
   - Warm peak RSS: the background load holds the parse beside the start-up, about +350 MB over S5's
     warm run, though warm RSS is still 0.6 GiB below the pre-step warm run.
   - The fill run's peak RSS is +6.7 % (target +5 %).
   - About 115 MB per program set on disk, at most four sets per cache directory.
4. **Open:**
   - **Cold path** (8.7 s to main on the Hello build): parse 0.9 s, pipeline 5.9 s, data unit
     0.8 s, engine create 0.5 s (base facts 0.4 s), plan 0.4 s. Only B5 removes the pipeline.
   - **Warm path** (0.6 s to main): the data unit's cached slices 0.34 s and the program cache's
     items 0.16 s. The background module load (3.1 s) is waited on by misses after main: 10.5 s
     summed over all waits on the Hello build.

## Adversarial review (2026-12-20)

A fresh agent checked the plan against the code (read-only; step 11 was editing JIT files at the
time, so claims were judged by content) and against `/tmp/ecorun/tier-build/step10/meas/W3/`. Each
correction made, most serious first:

1. Tests: the `run_cache_test.py` cases that need an earlier run to have stored (program cold/warm,
   corrupt-then-hits, short-run-then-stores, every manifest case) were nondeterministic, the class
   that file retired on 2026-12-18; they now run on the test host with a new settle switch
   `ECO_RUN_TIER_TEST_CACHE_SETTLE=1` (S4 item 4, S5 item 2, test switch section, Risks).
2. Tests: S1's "parts run on several threads" and S7's "a test hook delays the loader" were timing
   assertions; replaced by once-each/one-thread checks and a latch opened by `markMainStarted`.
3. A3: the serialiser runs MLIR/LLVM code; an LLVM fatal error or bad-alloc on it would end the run
   with 125 (`fatalLlvmError` returns only for speculative compile threads) and its module write can
   run through exit's static destructors, which every other MLIR user is stopped before; added the
   requirement (park like a speculative job, SYS_009 amended), exit tests held inside the write, and
   Open decision 7.
4. B1: `produceDataSlices` runs inside a compile thread's item, so a caller that only waits would
   deadlock with one compile thread; the caller now takes parts itself, each part sets the
   thread-local state `lowerUnit` sets, and the crash mark's name must live for the run.
5. B1 equivalence: a named definition of another slice is today's demoted clone (linkage `External`,
   visibility `Hidden`, `comdat` removed), not a role-3 `cloneWithoutRegions` declaration (which keeps
   the `comdat`); the list of places to match is rewritten.
6. Current state 1 / C15: the pause split is in the unit log: 6,253 link-only (1.10 s), 1,276 joined
   an in-flight speculative lowering (3.06 s), 3,641 demand-lowered (8.16 s); the plan had "about
   7,529 only linked" and "not in the report, S0 records it".
7. `JIT link + load` includes digest, lookup and check time on cache arms (`cacheLookup` records it)
   and the data unit's link; C15, S6 item 5 and the recorded fields now say so.
8. Current state 3 / B1 rejected: slicing is not only an assertions artefact; without assertions the
   unsliced data object links slower (0.80 against 0.48 s) and raises RSS 11-13 % (measured, not
   "unmeasured").
9. Current state 6 / C9 / B3: the tier facts build their own graph and do not force the base lazy
   facts; the data unit forces every global's edges before `main`; speculative thread 1 forces all
   edges right after `main`, delaying speculation (S8 now reports pauses).
10. A5: `LazyEngine::create` reads every global of the module for `programNames_`, a module reader the
    background-load design missed; the loader thread shares the serialiser's fatal-error and exit
    problems.
11. A3 store limits: the writer's cap/4 refusal and 256 MiB queue bound were not addressed; a dropped
    store makes `H-warm` measure nothing, so the row must show a program-cache hit.
12. A3 eviction: unit entries' mtimes refresh at most daily, so "a load refreshes it, as hits refresh
    entries" would not give an LRU order; set directories are refreshed on every load.
13. `eco run` does not always pass `--cache-dir` (`eco run --no-cache` passes `--no-cache`); fixed in
    Current state 8 and the `eco run` paragraph.
14. C11: the counting form also depends on the tier policy (`--tier`, `ECO_RUN_TIER`, pre-flight),
    not only on test variables.
15. B2: the collision check cannot be "no interning" with `EcoJIT`'s interned `tableNames_`; needs a
    plain-string set and must include the TLS words and swap names; the thread-safety argument no
    longer leans on the link lock (`lookupAll` takes none).
16. The benchmark: `<P>` must be one fixed path, or the warm row never finds the fill's last-run
    record (keyed by directory and program name).
17. Targets: "new vs old `H-warm` at least 14 s less" assumed an unmeasured old `H-warm` near 16.5 s;
    restated relative to S0. Module-size guess marked as a guess.
18. Keep or drop: "total wall not higher" at one run per arm drops good techniques on noise (step 10's
    three passes spread 1.2 % wall, 1.5 % to `main`); now "not higher by more than 2 %".
19. Ordering: the reorder paragraph compared B2 with a threshold no row could reach and stated a
    non-rule for S5; replaced by two measured rules (B2 before S5; S7 before S6).
20. Goal: the 0.6 s of guest work belongs to the report's 31.47 s, not `time`'s 31.60 s; added the
    three step-10 passes (17.98-18.24 s to `main`).
21. Invariants: CGEN_108 and SYS_009 added to the amended rows, index 3.1.1 item 6 of
    `plans/eco-run-jit.md`, CGEN_111's status made consistent (reserved, added with S4).
22. Gate 1 lacked RuntimeDyld though the index row promises "both linkers"; Bench under rtdyld added.
23. S2: rule 4 of `check-run-cache-env.py` scans every new file under `runtime/src/jit`; the item
    loads need a `READ_SITES` entry or a host-only file. A1: rule 1 does not guard `ECO_RUN_*` reads in
    loader archives.
24. S0's row-name test must run under the conditions that print the conditional rows; S4 item 5's
    reference is S4's own "before" binary (S2/S3 changed it); "(R-B16)" was the wrong source for the
    0.2-0.4 s second-run rule; `ECO_RUN_TIER_TEST_HOLD` already exists (`serialise` is a new value);
    the manifest never serves the `KeyOnly` relink; the house-form line matches the sections; the
    final round selects old/new eco-run for `eco run` through `ECO_RUN`.

25. U12 folded in (coordinator, 2026-12-20): C7, B4 and S10 rewritten for the kept check in its
    background-thread form (scheduler part or a thread registered with `prepareCrashReporterThread`,
    joined before `main`, the check's error taking precedence over any other start-up failure so the
    message is today's; deterministic tests with a hold latch); the 0.3 s threshold and the "drop"
    alternative removed; Open decision 5 closed; SYS_009 unchanged by B4; U12 row added for the index.

Checked and found right (not exhaustive): every file:line pointer in Current state 1-9 matched the
content at review time; 163,890 = 2 x 81,945 symbols; 74,802 counters (= `tier_eligible`); stub
object 1,966,688 + 655,624 bytes (about 2.6 MB); the 10.695 / 10.829 / 18.087 / 18.245 s timeline and
the 2.45 / 0.13 / 7.26 / 0.16 s spans; 0.82 + 0.40 = 89 % of 1.37 s; 109.85 s CPU; 90.52 / 104.61 s
(R-B23); every eco-run and `make` flag of the command exists and the paths exist; the quiet gate takes
`--max-wait`; CGEN_110/HEAP_108 (step 11) and JITC_005/006, CGEN_111 (step 12) are reserved in the
index's 3.7 and none is in `invariants.csv` yet, so no id collides; the U11 quotation is verbatim
(RULINGS.md R-B29).

**Not verified** (left for the implementer): ORC's generator serialisation on the LLVM 24 pin;
whether bytecode round-trips `eco.mcall`, properties and locations; whether MLIR's bytecode writer is
safe during static destruction (Open decision 7); the module item's size, load and write times; the
`eco-list-chunks` equivalence (B3); whether the serialisers land in lowering or loader archives;
whether two lookups can hand one name to the generator twice; S0's split of the 2.45 s; that
nothing writes the base module between `prepareLoweringModule` and `main` (B4's concurrent walk).

**Requirements (U11):** one benchmark during development, sub-steps in implementation order with the
likelier saving first (now with measured reorder rules), a report per technique, scheduled after step
11: all met by the plan as corrected. One requirement cannot be met by ordering alone: the order of
S5, S6 and S7 depends on figures that only S0 and S3 produce, so it is fixed by rules decided in
advance rather than in this document.

## For the index

**Part 2 table row:**

| 12 | `eco-run-tiering-12-lazy-cached-startup.md` | Lazy and cached start-up (user rulings U10, U11, U12): reduce start-up time as far as possible. One benchmark during development, the Hello build (optimized compiler MLIR under `eco-run --optimize` building `src/Hello.elm`), arms cold (`--no-cache`), fill and warm; every other benchmark only in a final round. A short report after each technique is measured (`/tmp/ecorun/tier-build/reports/step12-<substep>.md`, sent to the coordinator). Order: S0 timer rows for every start-up stage and the baseline (incl. the warm unit cache alone, and two information arms on cold pauses); S1 the data unit's slices built from their own globals and lowered in parallel (about 7.3 s today, serial); S2-S4 a program cache (key = the engine key, BLAKE3 of the input bytes, item versions; post-pipeline module as bytecode, unit plan, base split facts, external names, bound by a set id) so a warm start skips parse, verify, pipeline, plan and facts (about 8-9 s); S5 a manifest from (kind, unit, request digest) to unit-cache entry keys so warm hits skip building and digesting unit modules; S6 stub, slot and counter symbols defined on first reference by a definition generator (stub block fixed, HEAP_101 unchanged); S7 background module load and S8 lazy base facts, each only above 0.3 s (risk); S9 cached tier facts; S10 the external-name check kept and moved to a background thread joined before `main` (U12). Techniques are kept when correct and their rows drop by at least 0.1 s. The per-unit MLIR pipeline is not built (findings for a later step; it reverses M32 (1)). Scheduled after step 11 lands. | 11 (lands first; both edit `EcoLazyEngine.cpp`) | product | S0's record; one report per technique; every kept technique's objects byte-identical to the eager start-up's (unit log hashes, cold, warm, both linkers, tiered and untiered); the prepared-set equivalence tool `identical` on the compiler; JIT suites, cache tests, `check-run-cache-env` with rule 5, the JIT E2E corpus cold/warm with today's failure set; the final round (Hello, self-compile, Bench jit-core, `eco run` Hello, R-B9 pair; old/new) with the targets marked; JITC_005, JITC_006 added, CGEN_111 reserved and added when S4 lands, CGEN_106, CGEN_108, JITC_001-003, HEAP_106, SYS_009 amended. |

**Merge order:** `... -> 10 -> 11 -> 12`. Step 12 is built after step 11 lands and re-reads the files
11 changed (`EcoLazyEngine.cpp` in particular).

**Part 9, user rulings, new rows:**

| U10 (2026-12-20) | a new step 12 | The user: "Now write a new step 12 for the plan - lazy and cached JIT start up." The coordinator's reading, recorded as such: (1) step 12 is planned in `plans/eco-run-tiering-12-lazy-cached-startup.md`, plan only until the user says to build it; (2) it covers making start-up work lazy where that keeps M33i (data eager) and M32 (1) (pipeline up front), and caching the prepared set across runs; (3) a per-unit pipeline would reverse M32 (1) and is left to a later step on the user's word; (4) caching prepared data is not cross-run hotness prediction (the non-goal stands). | index Part 2 (row 12, merge order), 3.7 (reserved ids), Part 9; the new plan |
| U11 (2026-12-20) | step 12 reshaped and scheduled | The user: "The purpose of this plan is to reduce start up time. Use 1 benchmark ONLY throughout the development of the plan, which is the optimized compiler .mlir being run building Hello.elm. Aim to reduce the start up time down as much as possible. We will run other benchmarks only at the very end of this plan. Order the plan in implementation order, but with items more likely to deliver time saving nearer to the top of the plan, where possible, given the implementation dependencies on other parts of the plan. Note in the plan that while implementing it, a short report should be given on the outcome of each lazy or caching technique tried, immediately after it is measured. Perform an adversarial review of this plan and correct any errors you find. Schedule this plan for implementation once 11 completes." The coordinator's reading, recorded as such: (1) the goal is the Hello build's time to `main` and its total wall (start-up plus the lazy pauses that start-up work can remove), as low as correctness allows; byte-identical objects and cache safety stay gates; (2) the one benchmark is step 10's W3 (`keep/tier00/compiler.mlir`, `eco-run --optimize`, `src/Hello.elm` of `examples/system`), arms cold, fill and warm, one run per arm with the quiet gate (R-B16/R-B17); the self-compile, Bench jit-core and `eco run` move to one final round with the Hello build; (3) sub-steps reordered: S0, data unit, program cache, manifest, lazy symbols, background module load, lazy facts, tier facts, external-name check; (4) the 0.3 s go/no-go thresholds are dropped except where an item adds risk for little gain (lazy announce, lazy facts, background load (0.3 s, was 0.5 s), the external-name check); (5) a report per technique to `/tmp/ecorun/tier-build/reports/step12-<substep>.md`, sent to the coordinator before the next technique starts; (6) the plan was revised by one agent and is then reviewed adversarially by a fresh agent that corrects it; (7) step 12 is built after step 11 lands (merge order `10 -> 11 -> 12`); (8) the per-unit pipeline stays out (B5 findings only; it reverses M32 (1)). | index Part 2 (row 12, merge order), Part 9; this plan |
| U12 (2026-12-20) | the external-name check kept, background form added | The user: "Yes, keep the check and add the background-thread form". The coordinator's reading, recorded as such: (1) the up-front external-name check (`EcoProgramLoader.cpp` `loadProgram`: `expectExternalNames(externalDeclarationNames(*module))`) is kept: a run still fails before `main` naming every missing symbol, with `LoweringStage::Symbols` and today's message; dropping it is no longer an option and Open decision 5 is closed; (2) S10 (B4) becomes its background-thread form: the whole-module walk and the table check run on an idle compile thread or another registered thread (SYS_011), overlapping the data unit and other pre-`main` work, joined before `main`, failing exactly as today; warm runs use the cached `externs` item; (3) S10 keeps its place unless S0's row argues for earlier; it is kept or dropped by the plan's general rule. | index Part 9; this plan (C7, B4, S10, Open decision 5) |

**3.7, reserved ids:** JITC_005 `JitProgramCache`, JITC_006 `JitUnitManifest`, CGEN_111
`JitPreparedModule` (owner 12). CGEN_110 and HEAP_108 are step 11's (its plan reserves
`JitLazyLoopEntries` and `JitLazyLoopArming`), so the two sets do not collide. JITC_004 stays step 07's unused reservation (07: "JITC_004 not used"); the
index may release it. Amended by 12: CGEN_106, CGEN_108, JITC_001, JITC_002, JITC_003, HEAP_106,
SYS_009. (The index's 3.7 already lists the three reserved rows, and its Part 2 already has an older
row 12, from U10: the row above replaces it.)

**Part 1, Non-goals, clarification** (already in the index's Part 1 as of 2026-12-20; no change
needed) (after "Profile data kept between runs"): "A cache of the
prepared set (step 12) is not profile data: it is a function of the program and the settings, and its
`hot` manifest entries are used only by a tier job after the unit became hot in this run."
