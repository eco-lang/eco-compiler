---
status: not-started
updated: 2026-12-20
---

# JIT run-time optimisation 01: branch hints and guarded direct calls (one profile, two consumers, one static source)

Plan 01 of the series indexed in `plans/jit-runtime-opt.md` (JIT run-time optimisation; drafted as
step 13 of the `eco run` tiering series and moved by user ruling U17, 2026-12-20). It builds on the
tiering series, whose index `plans/eco-run-tiering.md` ("the tiering index") Part 3 is the contract
and wins over this file on every name and constant it fixes until this plan's "Contract changes" are
applied to it. Written 2026-12-20 from the tiering index, the tiering plans 02, 06, 06x5, 07, 8.5,
10, 11, 12, the tiering decision record, `design_docs/jit-literature-review.md` (sections 2.2, 2.3, 4, 5),
`design_docs/theory/closures-and-calls.md`, `design_docs/theory/compiler/lambda-set-specialization.md`
and the code.

Kind: **product code behind switches, plus measurements.** One mechanism, the **tier-0 profile**,
feeds two consumers at tier 1, and one of them also has a static source:

1. **Branch hints.** Tier-0 (`-O0`) code of a unit that may tier counts which successor each
   conditional branch and switch of its translated IR takes. When the unit is re-lowered at `-O2`,
   those counts become `branch_weights` (`!prof`) on the same terminators.
2. **Guarded direct calls.** At a generic closure call site (an `eco.papExtend` that reaches the fast
   edge, `__eco_sat_begin`), a few **arms** test the closure's evaluator descriptor against a known
   descriptor and, on a match, call that descriptor's saturated entry directly, where the existing
   pre-RS4GC prepass may inline it. Every other closure takes today's sequence unchanged. Arms come
   from two **candidate sources**:
   - **(S) static:** the callee's lambda set when it is complete and small (compile time; it changes
     MLIR and so `eco make` output too, behind its own switch);
   - **(F) target feedback:** the descriptors tier-0 code observed at the site (JIT tier 1 only).
   With F, a site gets arms in observed order, never-seen static arms are dropped, and observed
   targets outside the set (or of a ⊤ set) are added: this is **guarded inlining**.

Words. "Speculation" in this series and the tiering series means speculative *lowering* (plan 06 of
the eco-run-jit series); this
plan never uses it. It says **target feedback** for what tier-0 code records at a call site,
**arm** for one guarded direct call, **guarded inlining** for arms chosen from feedback, and
**lambda-set dispatch** for arms chosen from the static set.

"Verified" means read in the code on 2026-12-20, with file:line. Anything not checked is marked
**UNVERIFIED**. Estimates are labelled as such and are never used as facts.

---

## Goal

1. **One tier-0 profile per unit** (Design 1-6): branch edge words and call-site feedback words in a
   profile arena of the code slab, written by tier-0 code with plain loads and stores (no call, no
   safepoint), identified by **(member function, ordinal in translated IR)** and protected by a
   **per-function CFG hash**, read once at tier-up, quantised, and handed to the tier-1 lowering as a
   keyed request field. A mismatch of any kind means "no profile for that function", never an
   approximate match.
2. **Branch hints** (Design 7): weights on the tier-1 unit's translated terminators before any pass
   of the backend, so that `-O2`'s block placement, switch lowering (peeling above 66 %), and
   everything reading `BranchProbabilityInfo` / `BlockFrequencyInfo` follow the program.
3. **Guarded direct calls** (Design 8-10): one lowering of arms inside the fast-edge diamond that
   `expandSatMarkers` already builds, fed by S (compile time) or F (tier 1) or both.
4. **Measured, each part kept or dropped on its own** (Acceptance): step P0 measures, before
   anything is built, how much there is to win (branch skew of `case`, dynamic share of generic
   calls, set sizes, target monomorphism); bars are written here before any measurement; each part
   has a keep/drop rule and a removal list.
5. **Nothing changes by default.** Every part lands with its switch off (the tiering index's
   Part 2 rule, kept by this series: steps land with tiering behaviour unchanged). A part's switch-on sub-step (P1.6, P3.5, P4.6) only **prepares
   the record** for the user: defaults change **only on a user ruling** after the measurement, as for
   tiering step 10 and U13. Passing a bar makes a part eligible for that ruling; it does not switch it on.
   Scope: lambda-set dispatch (P1) is in this plan by **user ruling U16** (2026-12-20, relayed by the
   coordinator: "lambda-set dispatch IS in scope for plan 13", 13 being this plan's number before
   U17; recorded in the tiering index Part 9); its default needs a later ruling all the same.

### Non-goals

- **No deoptimisation, no pruning.** A zero-count arm or branch is weighted cold, never removed or
  turned into a trap: eco has no deopt and a unit is re-lowered once (tiering index 3.2: `Hot` is terminal).
- **No re-tiering** of a unit whose guesses turn out wrong (Design 10 gives the reasons and the later
  option).
- **No profile kept between runs.** That is plan 02 of this series
  (`plans/jit-runtime-opt-02-cached-profiles.md`, drafted in parallel, not read by this plan). Plan
  02's core does not depend on this plan, and this plan does not require 02: plan 02 may later carry
  this plan's data (the quantised text of Design 5) in its own per-run profile format and defines the
  rule for when both are on. The tiering index's non-goal "Profile-guided code from an earlier run"
  (as narrowed by U15) stands for this plan: nothing here reads an earlier run's data.
- **No value profiling** beyond the call-site descriptor (no constant captures, no argument values,
  no type profiles: Elm is monomorphised).
- **No sum lowering** of lambda sets (a closure representation change, `plans/lss-sum-lowering.md`,
  not started). Lambda-set dispatch here keeps the closure representation and only adds guarded arms.
- **No change to the JVM backend** (user ruling, scope change 2). The JVM backend's closure call is a
  virtual call on a generated subclass (`design_docs/theory/closures-and-calls.md` "On the JVM"), and
  HotSpot's C2 profiles receiver types at virtual calls in general; that it actually inlines eco's
  closure calls at hot sites is UNVERIFIED (no eco measurement of it). The compiler's `_dispatch` attribute (P1) is
  ignored by the JVM backend; a JVM test pins that its output is unchanged.
- **No MachineFunctionSplitter or HotColdSplitting in this plan** (Later phases L1): both need
  function entry counts and a module profile summary, which branch weights alone do not give
  (UNVERIFIED in the local LLVM; L1 checks).
- **No "restart from entry"** (literature R8): Later phases L3.
- **No change under `runtime/src/allocator/`**, no new eco dialect op (one new optional attribute on
  `eco.papExtend`, P1), no change to stamped call sites (CGEN_080's stamps keep winning).
- macOS, Windows, eager mode: tiering is off there (tiering index Non-goals); the static half (P1) is
  platform-neutral backend code and runs wherever the fast edge runs.

---

## Depends on / provides

**Depends on** (as landed; "As built" sections read 2026-12-20):

| tiering step | what this plan uses |
|---|---|
| 02 | `UnitRequest`, `hotUnitRequestFor`, `buildUnitModuleFor` with the tier facts (D13 (a)), `LoweredUnit::abiStable`, `hotObjectRefusal`, key guards, `eco-native-lower-check --hot-unit` |
| 03 | `publishHot`, `kTierSlabReserve`, the publication hooks |
| 06 | `TierState`, the tier job `lowerHot` / `publishHotUnit`, `tierEligible`, the test build (`ECO_RUN_TIER_TESTING`, `EcoTierTesting.h`, `eco-run-tiertest`, sync and drain modes) |
| 6.5 | the counting form `UnitRequest::counting`, `addUnitCounters` and its insertion point, `CounterPage`, `kTierHotCalls` = 102,400, CGEN_108; `count-loops` is the default detector (U6) |
| 07 | `CachedKind::HotUnit`, the tier job's cache lookup after stage 1, JITC_001's "every field of UnitRequest guarded by a field count" |
| 8.5, 11 | swap sites on translated IR (`addLazyLoopSwapSites`), `LoopSwapFacts`, the optional facts section `swap-sites`, entry objects cloned from the tier-1 unit module; lazy swapping is on by default (U13) |
| 10 | tiering on by default in both `eco run` modes (U8); `run-jit-run-e2e-tier` legs |
| 12 | **not built** (planned): it may add lazy symbol definition (S6), a program cache and a manifest keyed by request digest (S5). This plan's request field and arena symbols are written to fit both (Design 6, Contract changes); whichever lands second re-reads the other |
| 00/09 | the inputs under `/home/dev/ecorun-keep/tier00/` and `tier09-inputs` (compiler MLIR), the Bench harness. **Not present on this machine** (checked 2026-12-20: `/home/dev/ecorun-keep` absent): regenerate per step 00/09's recipe (the compiler MLIR from the current Stage 1, the Hello program) before P0, and record it in the P0 record |

**Provides** (all removed with their part, "Removal lists"):

| name | meaning | where |
|---|---|---|
| `eco::UnitProfiling { None, Branches, Targets, All }`, `UnitRequest::profiling` (keyed, a line only when not `None`) | what a tier-0 object records | `EcoObjectLowering.h`, `EcoUnitLowering.h` |
| `eco::UnitFeedback` (immutable: per member, the CFG hash, quantised weights per terminator ordinal, arms per site), `UnitRequest::feedback` (`std::shared_ptr<const UnitFeedback>`, keyed by `feedback=<digest>` only when set) | what a tier-1 lowering applies | `EcoUnitLowering.h` |
| `eco::ProfileLayout` (per member: hash, terminator ordinals with their word offsets and successor counts, site ordinals with word offsets), `LoweredUnit::profile` | the tier-0 object's profile layout, carried in an optional facts section `profile` | `EcoUnitLowering.h`, `EcoUnitDigest.cpp` |
| `eco::kUnitProfilePrefix` = `"__eco_prof."` | the per-unit profile block symbol | `EcoObjectLowering.h` |
| `eco::jit::ProfileArena` | the profile words in the slab | new `runtime/src/jit/EcoUnitProfile.{h,cpp}` (LLVM-free header) |
| `numberProfileSites`, `addProfileCounters`, `applyUnitFeedback` | numbering and hashing on translated IR; the tier-0 increments; the tier-1 weights and arms | new `runtime/src/codegen/EcoProfile.{h,cpp}` |
| `__eco_sat_arms` marker, `ECO_SAT_ARMS=0` (kill switch, as `ECO_SAT_FAST`) | the arms of one fast-edge bracket | `EcoToLLVMClosures.cpp`, `EcoBackend.cpp` |
| `_dispatch` on `eco.papExtend`; `CallInfo.dispatchArms` | the static candidates | compiler (`Compiler/IR/Mono.elm`, `MonoOpt/AbiCloning.elm` or `GlobalOptimize.elm`, `GenerateMlir/Expr.elm`), dialect verifier |
| constants `kTierProfileMinSamples`, `kTierProfileUnitWordsMax`, `kTierProfileArenaBytes`, `kTierArmsMax`, `kTierArmShareMin`, `kTierSiteSamplesMin` | Design 5, 6, 9 | `EcoTiering.h` |
| test switch `ECO_RUN_TIER_TEST_PROFILE=off\|branches\|targets\|all`; product switch `ECO_RUN_TIER_PROFILE` (only at a switch-on sub-step) | Design 11 | `EcoTierTesting.h`, `EcoTiering.cpp` |
| unit log: `events.csv` first-line pair `tier_profile=`; new file `profile.csv`; `objects.csv` kind `profile` | Contract changes | `EcoLazyEngine.cpp` |
| CGEN_112 `JitUnitProfile`, CGEN_113 `GuardedDirectCalls` | new invariant rows | `design_docs/invariants.csv` |

---

## Current state (verified 2026-12-20, file:line)

### A. Where a unit is lowered, and in what order

1. **Translation, then loop swapping, then the backend.** `lowerUnitModule`
   (`runtime/src/codegen/EcoUnitLowering.cpp:316-535`): refusals of request forms (`:333-359`),
   `translateModuleToLLVMIR` (`:384`), the translated ABI of each member (`:403-406`),
   `finishReachability` (`:407-409`), then the loop-swap transforms on the translated IR, "which is
   the same for both tiers" (`:410-428`, `addLazyLoopSwapSites` at `:422`), then
   `createEcoTargetMachine` (`:447`) and `runEcoBackend` with `parallelOpt = Cgu`,
   `rs4gcAfterOpt = false`, `partition = &info`, `lazyUnit = &names` (`:464-489`), then the ABI check
   (`:500-517`) and `hotObjectRefusal` for tier 1 (`:521-526`).
2. **The backend's order** (`runtime/src/codegen/EcoBackend.cpp:5444-5935`): marker expansions
   (`expandGetTagMarkers` first, `:5498`; `expandSatMarkers` at `:5648`), capacity hoisting
   (`:5609-5630`), inline allocations, then the `$cap` inline prepass **only when the level is not
   `None`** (`:5663-5671`, "Skipped at -O0 only"), the deletion of every non-leaf import copy that
   survived it, "unconditionally (also at -O0)" (`:5693-5710`), gc-free propagation, the check that
   no non-leaf import copy reaches RS4GC (`:5748-5754`), RS4GC in the partition worker (`:5887-5891`),
   partition opt **only when the level is not `None`** (`parallelOptEnabled` requires it,
   `:5777-5780`; `:5895-5900`), then for a lazy unit `renameLazyUnitBodies`, `applyLazyCallForms`,
   `addUnitCounters` (CGEN_108) and `collectExternalNames` (`:5902-5908`), then emission.
   **So at `-O0` no LLVM optimisation pass and no inliner runs on a tier-0 unit**, and at `-O2`
   the optimiser runs **after** RS4GC; the only inlining of possibly-collecting bodies is the
   pre-RS4GC prepass, which marks only defined `$cap` functions of at most 64 instructions
   (`runCapInlinePrepass`, `:5270-5345`, `ends_with("$cap")` at `:5321`).
3. **The counting increments** (`addUnitCounters`, `EcoBackend.cpp:1005-1063`): a plain
   load/add/store of `__eco_count.<head>` at each body's entry and, under `EntriesAndLoops`, at each
   loop latch; after RS4GC and the optimiser; no call, no safepoint; skipped for `naked`.
4. **Swap sites keep the latch's terminator.** Both swap-site forms redirect the back edge with
   `latch->getTerminator()->replaceSuccessorWith(loop.header, check)` (`EcoLoopSwap.cpp:644` and the
   lazy form at `:725`), so the terminator instruction and its successor index survive, and the
   new branches carry eco's static `1 : 2^20` weights (`:626`, `:701`).
5. **Static weights exist only in the backend.** `EcoBackend.cpp` calls `createBranchWeights` 12
   times (e.g. `:1626`, `:1813`, `:1927`, `:2405`, `:2684`, `:3269`, `:3363`, `:3587`, `:3611`,
   `:3673`, `:3753`, `:5063`), all on branches the backend's own expansions create; `EcoLoopSwap.cpp`
   twice. No MLIR pass in `runtime/src/codegen/Passes/` creates a branch weight (grep for
   `branch_weights|BranchWeights` finds none). So every conditional terminator present right after
   translation carries no `!prof` today (UNVERIFIED for upstream MLIR conversions such as
   SCF-to-CF, which are not expected to add any; P0 checks on real units).

### B. Tier 0 and tier 1 start from the same owned functions

6. `EcoUnitLowering.h:21-34`: a tier-1 unit is `buildUnitModuleFor(module, tierFacts, plan, u)` over
   **the same frozen module**, "the unit's members in the same order". `cloneUnitModule` clones each
   owned function with `b.clone(*op)` and differs between fact sets only in the solo stamp
   (`addPassthroughValue(c, "function-inline-threshold", ...)`, `EcoSplit.cpp:611-613`) and in which
   non-owned functions become `available_externally` import copies (`:617-633`) or declarations
   (`:635-653`). Owned bodies are therefore op-for-op identical; the loop-swap code already relies on
   their translated IR being identical (`EcoLoopSwap.h:10-13`, CGEN_109/110 site digests).
7. **What differs at tier 1** (all *after* translation, so outside the profile's identity): the
   `$cap` prepass inlines `$cap` import copies before RS4GC (`:5663-5671`); leaf import copies
   survive and the `-O2` optimiser may inline them after RS4GC (`EcoSplit.h:27-38`); capacity
   hoisting may see different callees; `__eco_hot.` renaming (`:970-1003`). None of these exists at
   the translation point.
8. **Import copies are only `$cap` and leaf copies, chosen by direct-call reachability.** `$cap`
   import copies "cover every `$cap` reachable from the partition's own definitions through direct
   calls" (`EcoSplit.h:19-25`); leaf import copies are GC-leaf non-`$cap` functions of at most 128 ops
   (`:27-38`); everything else is a declaration. A function named only by address is not imported
   (UNVERIFIED how `symgraph::EdgeKind` classifies a function address passed as a call operand;
   P2.1 reads `Passes/EcoSymbolGraph.cpp`).

### C. The counter machinery to share

9. `CounterPage::create(slab, units, error)` takes `roundUp(8 x units, page)` bytes from the slab in
   `start()`, after the stub block and before any unit is linked (`EcoLazyEngine.cpp:1220-1243`;
   `EcoUnitCounters.h` "Call it before any unit is linked: a link re-protects pages only from the
   code end it finds"). Symbols are defined with `EcoJIT::defineAbsolute` (`EcoJIT.cpp:709-720`), an
   ORC `absoluteSymbols` definition in the main JITDylib; every current call is in `start()`
   (`EcoLazyEngine.cpp:1180, 1183, 1234, 1276`). Whether a definition **after** links began is
   sound on both linkers is **UNVERIFIED** (ORC allows defining into a JITDylib at any time; the
   eco engine has never done it).
10. The engine's one tier-0 request builder is `LazyEngine::request` (`EcoLazyEngine.cpp:1066-1074`),
    which sets `counting` and `loopSwap`; the tier job builds stage 1, then `hotUnitRequestFor`, then
    looks up the cache with that module and request, then lowers (`lowerHot`,
    `EcoLazyEngine.cpp:2362-2480`; extraction `:2412`, request `:2416`, lookup `:2431`).
11. **Keys.** `UnitRequest` has 7 fields, guarded by `kUnitRequestFields = 7`
    (`EcoUnitLoweringKey.cpp:28-41`); `LazyUnitNames` 5 (`:58-60`); each optional form writes its
    key line only when not default. The optional facts section `swap-sites` exists
    (`EcoUnitDigest.cpp:97`, encoder `:132`).
12. **One thread runs Elm code.** HEAP_007 (`invariants.csv:396`): at most one mutator per process;
    SYS_003 (`:794`): eco/system service threads "see only plain data and tokens ... only the main
    thread touches the heap". So plain increments in tier-0 code have one writer per word (the .NET
    lost-count problem of the literature review 2.2 does not arise); the monitor and tier threads
    only read.
13. **Tier state.** `TierState { Ineligible, Cold, Queued, Lowering, Linking, Hot, Abandoned,
    Cancelled }` (`EcoUnitScheduler.h:82-91`); `Hot` is terminal (tiering index 3.2). A unit is re-lowered
    at most once.

### D. `case` reaches LLVM as a tag test plus a switch

14. A constructor `case` lowers (`Passes/EcoToLLVMControlFlow.cpp:780-960`) to: a `cond_br` on
    "embedded constant or heap object" (`:914`, `cf::CondBranchOp ... isConstant, embConstBlock,
    embHeapBlock`), each side computing the tag, then a `cf.switch` on the tag with one block per
    alternative and the **last alternative as default** (`:937-955`). Integer/char cases switch on
    the unboxed value (`:403-430`). Some cases go through `scf.index_switch` on `eco.get_tag`
    (`Passes/EcoControlFlowToSCF.cpp:404-431`), which SCF-to-CF turns into a switch. `Nil` is an
    embedded constant (HEAP_044's null-constructor index, `:819-829`), so for a list the
    constant/heap `cond_br` **is** the Nil/Cons test, and no null check exists for LLVM's
    "pointer is not null" heuristic. Whether list `case`s on the hot paths of the compiler go through
    this lowering, the cursor templates (`EcoListCursor.cpp`, `EcoListTemplate.cpp`) or the uncons
    fusion is **UNVERIFIED**; P0's census reports terminators by origin block name.

### E. Generic calls and the fast edge

15. Every application of a function value is an `eco.papExtend`
    (`design_docs/theory/closures-and-calls.md:54-66`). Stamped single-member calls call `$cap`
    directly (CGEN_080, `invariants.csv:722`); known-arity saturated calls and generic calls go
    through a **fast edge** (`closures-and-calls.md:84-86`).
16. The fast edge is built in LLVM IR by `expandSatMarkers` (`EcoBackend.cpp:2114-2167` comment,
    function `:2175`, run before every RS4GC flavour `:5648`): from a `__eco_sat_begin(clo, N, KC, RC,
    satByteOff, newargs...)` / `__eco_sat_end` bracket it makes `entry` (load the packed word at
    `clo+8`; checks c1 remaining == N, c1b stage arity <= 20, c2 result kind, c3 slot kinds),
    `maybe` (load the descriptor at `clo+16`, load `sat[N]` at `desc+satByteOff`, branch on null),
    `fast` (indirect call of `sat` with the closure and raw args) and `slow` (the unchanged generic
    sequence to `eco_apply_closure_eval` / `eco_closure_call_saturated`). A bracket is dropped (only
    the generic sequence remains) when `ECO_SAT_FAST=0`, the end marker is not in the begin's block,
    an operand is not constant, or the new-argument count is outside 1..8 (`:2169-2174`).
17. **Descriptors are code identity.** A closure's descriptor is a constant global
    `__eco_evaldesc_<generic entry>`, the generic entry being the wrapper
    `__closure_wrapper_typed_<target>` (suffixed `_ri`, `_rf`, `_rc` by result kind)
    (`Passes/EcoToLLVMClosures.cpp:15-36, 1486-1490`), made by `getOrCreateEvalDesc` (`:1668`) with
    **internal** linkage (`:1787`, `:1960`). Its `sat[N]` entries are `__closure_sat_<target>_n<N>`,
    made only for a signature some site of the module presents (`SatSiteSig`, `g_satSigs`,
    `:1378-1405`). So within one module, `desc == &__eco_evaldesc_X` means "this closure's code is
    X's", and `desc->sat[N]` is a link-time constant.
18. **One address per descriptor in the JIT.** The data unit holds every global definition
    (`UnitModuleSpec::withGlobals`, `EcoSplit.h:218`); since `lowerUnitModule` sets `job.partition`,
    the backend's partition worker makes every local external and hidden (`externalizeAllLocals`,
    `EcoBackend.cpp:5737-5746`), so the internal descriptors get one exported definition; and every
    code unit declares the globals it names (role 3, `EcoSplit.cpp:646-651`: a cloned global loses
    its initializer and becomes external). (`EcoUnitLowering.cpp:268-277` is the data unit's slicing:
    globals outside a slice become declarations there.) **In AOT** a partition declares what it does not own and
    the worker externalises locals (`EcoBackend.cpp:5735-5746`), so one definition exists there too
    (UNVERIFIED at run time on a real program: P0.5 checks by symbol table that each descriptor name
    has one address). Kernel-built closures get descriptors of their own
    (`eco_alloc_closure_fn` interns one, `closures-and-calls.md:118`), which no arm ever names.
19. **The static sets.** A generic call's `CallInfo.setArity` comes from the callee type's head set
    (`MemberArity.setArity`, `compiler/src/Compiler/MonoOpt/MemberArity.elm:322-340`;
    `GlobalOptimize.elm:1613-1620`); sets are ⊤, unknown, a lower bound, or a complete member list
    (`lambda-set-specialization.md:151-154`); "A set with two or more members always lowers to
    generic dispatch" (`:9`). `GenCallCensus` already classifies generic calls by set class
    (`lssTop`, `lssExact`, ...; `compiler/src/Compiler/MonoOpt/GenCallCensus.elm:1-40`) and
    `ECO_GENCALL_COUNTERS` counts them at run time by reason (`EcoToLLVMClosures.cpp:2405, 2648-2651`).
    A member is an integer identity; turning it into emitted symbols goes through AbiCloning's
    member/instance index (LSS_017, LSS_036; `CallInfo.fastEvaluator` / `fastEvaluatorSpec`,
    `Compiler/IR/Mono.elm:4448-4475`).
20. **The call census** (`ECO_CALL_CENSUS`, `docs/options.md:454`) counts surviving calls per
    bucket, including `runtime` (where `eco_apply_closure_eval` falls) and `indirect` (the fast
    edge's `sat` call); tiering is off under it (tiering index 3.1 `TierOff::Census`).

### F. Tiering-series rules that bind this plan

21. AOT `eco make` objects must stay byte-identical "as in every eco-run-jit plan" (tiering index Part 1
    Non-goals). P1 (static dispatch) is the first exception (U16): it changes compiler MLIR and
    AOT objects **only when its switch is on**; with it off, the AOT hash check (`aot-hash.sh`) and
    the tier-0 hash check (`t0-hash.sh`) must be unchanged. Both scripts are scratch files of earlier
    steps (`/tmp/ecorun/r1/aot-hash.sh`, copied per step, `plans/eco-run-tiering-02-hot-objects.md:393`;
    `t0-hash.sh` from tiering step 02, `plans/eco-run-tiering-06x5-counting-detector.md:364`) and are **not
    present on this machine** (checked 2026-12-20). P0 recreates them from tiering step 02's description
    (Bench and HttpEcho, `-O0`/`-O2`, open and closed world, no-split; sha256 per object) under
    `/tmp/ecorun/jit-opt/01/`, records the phase-start hashes, and copies them into
    `benchmarks/jit-runtime-opt-01/` so later checks do not depend on `/tmp`.
22. Testing cadence: user ruling U7 (one timed run per arm on the optimized self-compile, one Bench
    pass, one Hello build per step) and U14 (a tiering step-12 ruling, `plans/eco-run-tiering-12-lazy-cached-startup.md:1120`, also
    recorded in the tiering index Part 9; this plan follows it as plan 12 states it:
    build only what changed, the stage's own tests, targeted extras, one mid-way checkpoint, the
    heavy gates once at the end). The full gate and bootstrap only on the user's go.

---

## Design

### 1. The identity: ordinals in translated IR, per member, with a CFG hash

**Decision:** a profile point is named by **(member public name, kind, ordinal)**, where the ordinal
counts, in block order and instruction order, the conditional `br` and `switch` terminators
(kind `branch`) and the `__eco_sat_begin` marker calls (kind `site`) of that owned function **in the
translated LLVM IR, after `finishReachability` and before the loop-swap transforms** (between
`EcoUnitLowering.cpp:409` and `:410`). Both tiers run this numbering, `numberProfileSites`, at the
same point of the same function.

Why there: it is the last point where both tiers have the same IR (A.1, B.6-7) and the point the
loop-swap code already trusts. Every difference between the tiers (import copies, the `$cap`
prepass, the solo stamp's effect, renaming, swap sites, counters) comes later. No MLIR stamp is
needed for call sites either: the `__eco_sat_begin` calls are in the frozen LLVM-dialect module that
both tiers clone (the papExtend was lowered before the unit plan was built, `EcoUnitPlan.h:94-95`),
so their translated ordinals agree. A front-end site id was considered and rejected: it would change
the compiler's MLIR (and AOT output) for a fact the translated IR already has.

**The CFG hash** of a member is `xxh3_64bits` printed as 16 lower-case hex digits, the digest the
loop-swap site digests use (`digestOf`, `EcoLoopSwap.cpp:479-481`), over a text that holds: the
function's name and type, its block count and instruction count, every instruction's opcode in
order (as the loop plan's function line counts blocks and instructions, `:446-450`, but with
opcodes), and for each profile point in ordinal order its kind, its block's index, its successor
block indices and (switch) case values, and (site) the marker's constant operands N, KC, RC. The text
covers **only the points numbered**, that is those before the `kTierProfileUnitWordsMax` cap
(Design 3); points past the cap are not in the hash and never weighted. Tier 0 stores it in the object's facts (Design 4); tier 1 recomputes it on its
own translation and applies a member's profile **only if the hashes are equal**. Unequal (a bug, or a
future change to extraction such as step 12's) means that member gets no weights and no arms; the
unit log counts it (`profile.csv`, `mismatch`). This is the pseudo-probe staleness rule of CSSPGO
(literature 2.2): hash mismatch = no profile.

**Members only.** Import copies and inlined copies have no profile point of their own: at tier 0
nothing is inlined (A.2), and at tier 1 the weights are set before any inlining, so when the `-O2`
pipeline inlines an owned function into another, LLVM copies its `!prof` along with the code (without
function entry counts it copies the weights unchanged rather than scaling them; branch weights are
ratios, so the copy still says the right thing about each branch). Import copies of **other** units' functions get no weights in this plan (Later phases L4:
use the owning unit's profile when it is counted and its hash matches). Bodies that exist in one tier
only: loop entries (`__eco_loop.<k>.<f>`) are clones of a member made after the weights are applied,
so they inherit them (Design 7); swap sites, counters and the backend's expansions are never profile
points.

### 2. What tier 0 records

**Branches (edge counts, one increment per execution).** For each `branch` point a run of words, one
per successor:

- **Conditional `br`:** two words. Before the terminator: `i = zext(not c)`, then a plain
  load/add/store of word `base + i`. No branch, no CFG change, one increment per execution.
- **`switch` with d distinct successors:** d words. Successor j is counted at the first insertion
  point of its block when that block's only predecessor edge is this one; otherwise the edge is split
  (`SplitCriticalEdge`) and the increment goes into the new block. A constructor `case`'s alternative
  blocks each have the switch block as their only predecessor (D.14: one block per alternative), so
  splitting is rare (P0 counts it). Cases with the same destination share that destination's word;
  Design 7 divides it.

**Why direct edge counting and not a Ball-Larus spanning tree (`CFGMST.h` is in
`/opt/llvm-mlir/include/llvm/Transforms/Instrumentation/CFGMST.h`, verified).** A spanning tree
saves increments by deriving counts from flow conservation over the *whole* CFG at the instrumentation
point. Here the instrumentation point is after RS4GC, where the CFG has the marker expansions' extra
blocks (capacity checks, allocation slow paths, tag reads, the fast edge), while the identity is the
translated IR's terminators. Deriving translated-edge counts from a post-expansion tree needs the
mapping in both directions and is exactly the kind of approximate matching this plan refuses. Direct
counting costs one increment per executed conditional terminator; the counted period of a unit ends
when it tiers (about 10^5 entries plus loop iterations, `kTierHotCalls`); P0 measures the increment
cost, and if it fails bar H3 the spanning tree is the named follow-up (Later phases L5), not built.

**Call sites (target feedback).** For each `site` point, 11 words: `reached` (closures that passed
the fast edge's c-checks and reached `maybe`), `generic` (executions of the `slow` block, which is
entered both when a c-check fails and from `maybe` when `sat[N]` is null, `EcoBackend.cpp:2315-2326`;
so `generic` means "took the generic sequence", and a `reached` closure whose `sat[N]` is null is
counted in both), four pairs (descriptor, count), `other` (misses of a full table). Inserted in the
`maybe` block right after the descriptor load and in the `slow` block's head:

```
reached += 1
if (e0.desc == desc) e0.count += 1          ; the common case: one compare
else  -> cold block: compare e1..e3; claim the first empty pair (desc == 0); else other += 1
```

No call (the cold part is inline compares and stores), so it is safe after RS4GC by the argument
CGEN_108 uses: plain stores of integers and of a descriptor address (static data, not a heap
pointer) into non-heap words; no safepoint; no GC root. This is V8's uninitialised -> monomorphic ->
polymorphic (4) -> megamorphic progression (literature 2.3) with the states read off the table.
Rejected: a runtime helper call (it would be a call without a stack-map record after RS4GC, and it
doubles the fast edge's cost); recording in `eco_apply_closure_eval` keyed by return address (sees
only the slow path, not the fast edge's hits); sampler call edges (the sampler is a test-host
detector since U6, and it sees only hot edges).

**Where the increments go: after RS4GC, beside `addUnitCounters`** (A.2, `:5906`), by the new
`addProfileCounters(Module&, const LazyUnitNames&)`. The profile points numbered on translated IR are
found again through a side table of `llvm::WeakTrackingVH` built by `numberProfileSites` and, for
sites, extended by `expandSatMarkers` (it records the descriptor load and the `slow` head it creates
for each marker that carries a handle). Plumbing: the table travels in a new field
`LazyUnitNames::profilePoints` (a pointer to the table `lowerUnitModule` owns); `expandSatMarkers`
(`static void expandSatMarkers(Module &m)`, `EcoBackend.cpp:2175`) gains a parameter, passed from
`runEcoBackend` as `job.lazyUnit ? job.lazyUnit->profilePoints : nullptr`; `EcoBackendJob` gains no
field (18 stays). Field counts (Design 6): `LazyUnitNames` 5 -> 7. At `-O0` no pass deletes or replaces these instructions
(A.2); block splits move them without changing their identity; swap sites keep the latch terminator
(A.4). A handle that is null at instrumentation time means "that point is lost": its words exist but
are never written, and the facts record it as lost, so tier 1 gives it no weight. Why not
metadata: RS4GC is known to strip metadata from loads and stores (eco puts `!noalias` back,
`EcoBackend.cpp:1292-1296`), and which kinds survive on which instructions is UNVERIFIED; handles
need no such fact. Why not before RS4GC: it would also work at `-O0`, but CGEN_108's rule ("after
optimisation and RS4GC") and its test `GcReportUnchanged` are kept by staying at the same point.

**Who records.** Exactly the units that may tier, in a run with tiering on, the profile switch on,
**and the base level 0** (`lowering.optLevel == 0`), the rule loop swapping uses for the same reason
(`EcoLazyEngine.cpp:441-444`: "at another level the optimiser would run over the sites"). At a base
level above 0 partition opt runs before the increments (A.2): it can delete, merge or rewrite numbered
terminators, and a pass that swaps a branch's successors (InstCombine inverting a condition) would
leave a live handle whose counts belong to the other successor, a misattribution a handle cannot see.
Independent of the detector (a test host's `sample` run profiles too). Speculatively lowered tier-0
units use the same `LazyEngine::request` and so record too. The engine's eligibility (`tierEligible`)
excludes the data unit and pinned units; `lowerUnitModule` refuses a profiling form only where it can
tell (the hot prefix, and an empty member list, i.e. the data unit, as for counting,
`EcoUnitLowering.cpp:333-339`): it does not know which units are pinned. Tier-1 objects never record.

### 3. Storage: one profile block per unit in a profile arena of the slab

- **The arena.** `ProfileArena::create(slab, bytes)` in `start()`, right after the counter page and
  before any unit is linked, for the reasons the counter page gives (no link ever re-protects it;
  PC-relative reach; zero pages). Its size is `min(kTierProfileArenaBytes, slabBytes / 16)` rounded
  down to pages, at least one page plus the sink: `kTierProfileArenaBytes` = 64 MiB provisional, but
  `ECO_RUN_CODE_SLAB_MB` accepts 1 to 2048 MiB (`CodeSlab.cpp:52-60`) and
  `test/eco-run/mlir/large_constant.mlir` runs a 1 MiB slab, and the slab also has to leave
  `kTierSlabReserve` (64 MiB) for tier links. A slab too small for one page and the sink turns
  profiling off for the run (`--verbose`: `profile off (slab)`), never fails the run. Pages are
  touched only when written, so RSS is the words used. Recorded as one `objects.csv` row of kind
  `profile`. A test runs a profiled program in a 1 MiB slab (`JitProfile/SmallSlab`).
- **Per-unit blocks.** The words a unit needs are known only after its tier-0 lowering (its facts,
  Design 4). Compile thread 0 bump-allocates the block under the link lock in `linkAndPublish`
  before linking the unit's first tier-0 object (cache hits included), and defines
  `__eco_prof.<head>` as an absolute symbol at that address. A unit's block is fixed for the run; a
  second tier-0 object of the same unit (none exists today) would reuse it only if its layout is
  equal.
- **Mid-run definition (C.9, UNVERIFIED).** P2.1 proves `defineAbsolute` after links began, on both
  linkers, with a test; if it fails, the fallback is to reserve every eligible unit's block at
  `start()` from a per-unit upper bound, the way lazy loop swapping already reserves per-unit words
  (`siteBase_` from `kSwapMaxLoops x members`, `EcoLazyEngine.cpp:452-460`; `SwapPage::createLazy`,
  `:1257-1258`): here `kTierProfileUnitWordsMax` per eligible unit is too much address space, so the
  bound is computed on the frozen LLVM-dialect module (count `llvm.cond_br`, `llvm.switch`
  successors and `__eco_sat_begin` calls per unit), at the cost of a module walk before `main` (P0
  measures it; step 12 would then cache it). If step 12's lazy symbol
  generator (its S6) has landed, the generator defines `__eco_prof.<head>` on first reference instead.
- **Caps.** A unit records at most `kTierProfileUnitWordsMax` words (provisional 8,192 = 64 KiB):
  `numberProfileSites` stops numbering at the cap (later points are unprofiled, recorded). When the
  arena is full, the unit's symbol is bound to a **sink** block of `kTierProfileUnitWordsMax` words
  reserved at `start()`, shared by every such unit, and the engine marks the unit's profile void (it
  gets no feedback at tier 1). The counts in the sink are garbage and never read.
- **Never a root, never code.** The arena holds integers and descriptor addresses (static data). The
  `JitCode` range covers the slab but no PC is ever in the arena; no stack map refers to it.

### 4. Facts: the tier-0 object says what it recorded

`LoweredUnit::profile` (`ProfileLayout`): per member, the CFG hash and the list of profile points
(kind, ordinal, word offset in the unit's block, successor count or 11, lost flag), plus the block's
word count. Carried in an optional facts section `profile`, so entries of requests without the form
are unchanged and a tier-0 cache hit knows its layout. **Order:** today the decoder reads any line
after the six fixed sections as the `swap` section and accepts `swap-sites` only right after it
(`EcoUnitDigest.cpp:93-97, 196-230`). `profile` therefore goes **last**: after the six, after `swap`
and `swap-sites` when present, and it may appear **without** them; the decoder is changed to read
optional sections by name, in that fixed order (`swap`, `swap-sites`, `profile`), and to refuse any
other order or a repeat. The header version stays 2 (entries without the section decode as before);
`EcoUnitDigestTest` gains `ProfileSectionAlone`, `ProfileAfterSwap`, `ProfileBeforeSwapRefused`.
`linkAndPublish` refuses a tier-0 object that names `__eco_prof.<x>` for any x but its own head, or
whose facts lack a `profile` section while it names its own (a cache entry of another form); the
refusal deletes the entry and lowers afresh (the 6.5 rule for counters).

### 5. Reading at tier-up: snapshot, thresholds, quantisation, the feedback

**When.** In `lowerHot`, before extraction (extraction must know the arms' import copies, Design 9):
the tier thread reads the unit's block with relaxed 8-byte loads. The mutator may still be running
the unit's tier-0 code (frames in flight, and calls until `publishHot` redirects the slots); the
snapshot is not consistent across words, which is acceptable for a heuristic. Counts keep growing
after the snapshot; nobody reads them again (no re-tier, Design 10). Overflow: 64-bit words; not
reachable in a run.

**How much evidence.** The unit is hot at `kTierHotCalls` = 102,400 (entries plus loop iterations),
so its hot paths have about 10^5 executions by then (estimate). Per point:

- a `branch` point with fewer than `kTierProfileMinSamples` (provisional 64) executions gets no
  weight (LLVM's static heuristics stay);
- a `site` with fewer than `kTierSiteSamplesMin` (provisional 64) `reached` gets no feedback arms
  (static arms, if any, stay in set order).

**Quantisation** (so that the tier-1 object, and its cache key, depend on the program's behaviour
and not on exact counts):

- branch successor i with share p_i goes into one of **four coarse classes**: `never` (count 0),
  `cold` (p_i < 2 %), `even` (2 % to 90 %), `likely` (above 90 %). A terminator is weighted only if
  at least one successor is `never`, `cold` or `likely`; an all-`even` terminator gets no weight
  (LLVM's static heuristics stay; the profile adds little there and a fine bucket would only flip).
  Weights: `never` 1, `cold` 2^10, `even` 2^16 shared equally among the `even` successors, `likely`
  2^20. A never-taken successor is then about 1 in 10^6, as cold as eco's own slow paths
  (`createBranchWeights(1, 1u << 20)`, A.5): **cold, never unreachable**. Class edges sit far from
  the shares hot branches usually have (P0.1 reports how many points lie within 1 percentage point of
  an edge); a run-to-run flip at an edge changes the key (below), which the stability bar K1
  measures. Hysteresis needs a previous run's classes: a later extension through plan 02, not a
  dependency;
- a site's arms: targets with share at least `kTierArmShareMin` (provisional 5 %) of `reached`, at
  most `kTierArmsMax` (provisional 2; Design 9), in descending share, ties by descriptor name;
- the canonical text: per member in member order, its hash, then `b <ordinal> <q...>` per weighted
  branch and `s <ordinal> <descriptor name>...` per site with arms. Its BLAKE3 digest is the
  request's `feedback=` key line (Design 6). Plan 02 may later carry this text in its own format
  (its rule, not this plan's).

**Descriptor address to name.** The site words hold run-time addresses. The engine maps them back
through a table filled **on compile thread 0 when the data unit is linked, before `main`**, from the
data unit object's own symbols (each `__eco_evaldesc_*` symbol's address as linked: the link result
already lists the object's defined symbols), when profiling with targets is on. Not by ORC lookups on
a tier thread: a lookup takes the execution session's lock that thread 0 needs to link (against the
spirit of R-A, no thread with a raised nice holds what thread 0 links with), and under step 12's lazy
symbols (S6) a lookup could force a definition. The table is immutable after `main` and read by tier
threads without a lock. An address with no name (a kernel's descriptor) is dropped. Cost: one entry
per descriptor (UNVERIFIED count; P0 reports it). Whether the link result exposes the object's symbol
addresses for both linkers without a lookup is UNVERIFIED (P2.4 checks; fallback: the lookups, made on
thread 0 right after the data unit link, before `main`).

### 6. Requests, keys, cache

- **Tier 0:** `UnitRequest::profiling` (keyed by `profiling=branches|targets|all` only when not
  `None`). Field counts: `UnitRequest` 7 -> 9 (`profiling`, `feedback`: keyed);
  `LazyUnitNames` 5 -> 7 (`profiling`: input from `UnitRequest::profiling`, keyed;
  `profilePoints`: side state derived from the translated module and the keyed `profiling` and
  `feedback` fields, with the layout as output into the facts); `EcoBackendJob` 18 and
  `PartitionWorkerInfo` 6 unchanged (`expandSatMarkers` gets the table through `lazyUnit`). The
  classification comments in `EcoUnitLoweringKey.cpp` say so. Uncounted, unprofiled keys and objects are unchanged (golden test
  `Tier0RequestLinesUnchanged` stays as it is).
- **Tier 1:** `UnitRequest::feedback` (keyed by `feedback=<digest>` only when set; the digest
  covers the canonical text including the hashes). The tier-1 module digest already covers any
  import copies the arms needed (Design 9), and the feedback line covers weights and arm order.
- **Cache (07), decision: key the weighted objects, do not make them uncached.** Reasons: the
  coarse classes make equal behaviour give equal keys in most units, so a warm run of the same
  program with the same inputs mostly tiers from the cache (measured: bar K1, and the test
  `JitTierCache/FeedbackKeyStable`, two identical runs of a fixed program whose branches sit far from
  class edges give equal keys); the snapshot time depends on scheduling, so equality is not
  guaranteed and a key may differ between identical runs, which costs a miss and a lowering, never
  correctness; a different behaviour misses, which is right because the object is different; making them uncached would lose 07's benefit exactly in
  the runs (long, repeated) where tiering pays. JITC_001 needs no new sentence ("every field of
  UnitRequest guarded by a field count" covers both fields); its text gains the two names (as 6.5
  did for `counting`). JITC_003 is unchanged (stores after `publishHot`). Note: 07's script case
  `tier-warm` checks only that keys stored **before** a run are found (`test/eco-run/run_cache_test.py:343-345`),
  so it passes even when every tier-1 key changed; K1 needs its own count (`tier-warm-rate`, the share
  of tier jobs of run 2 whose key run 1 stored).
- **Lazy loop entry objects** (step 11) are built from the tier-1 unit module and are not cached;
  their requests carry the unit's same `feedback` (the engine keeps the unit's `shared_ptr` from its
  tier job), so an entry and the unit it continues have the same weights.
- **Switches are run-only; the request carries the difference** (JITC_002, the 6.5 precedent for
  the detector). `ECO_RUN_TIER_TEST_PROFILE` and, at switch-on, `ECO_RUN_TIER_PROFILE` fall under
  the run-only `ECO_RUN_` prefix (`EcoRunCacheEnv.def:34`). Precedent noted: U13 made
  `ECO_RUN_TIER_SWAP` keyed (`EcoRunCacheEnv.def:30`); keying a switch that only selects keyed
  request fields would split the engine key (the data unit and every uncounted unit) for nothing, so
  this plan does not follow it. Open question 3 lets the user rule otherwise. The switch never
  reaches the lowering through the environment: the engine turns it into request fields (JITC_002:
  no `ECO_RUN_*` name is read inside the lowering).
- **Step 12** (if it lands first): its manifest is keyed by request digest, which now includes the
  two lines; nothing else changes.

### 7. Branch hints at tier 1

`applyUnitFeedback(Module&, const UnitRequest&, const std::vector<ProfilePoints>&)` runs in
`lowerUnitModule` right after `numberProfileSites` and **before** the loop-swap transforms and the
backend. For each member whose hash matches and each weighted branch point:

- `setBranchWeights` on the terminator (a conditional `br`: two weights; a `switch`: default first,
  then each case; cases sharing a destination share its weight equally, rounded up, minimum 1);
- a terminator that already has `!prof` keeps it (none is expected, A.5).

`applyUnitFeedback` adds **no instruction** at all (weights are metadata; feedback arms are a
call-site attribute, Design 8), so everything the loop-swap plan reads is unchanged.

**Why LLVM IR after translation, not the LLVM-dialect attribute on the cloned module.**
`llvm.cond_br` / `llvm.switch` accept `branch_weights`, and setting them on the clone would make the
module digest key them by itself. But the identity is defined on translated IR (Design 1), the
dialect-to-IR block correspondence would be a second fact to keep true (translation is expected to be
1:1 for terminators; UNVERIFIED), and the request line keys the weights anyway. One place, one
identity.

**Interaction with eco's static weights.** The backend's own branches (allocation, GC checks, tag
reads, the fast edge, swap checks) are created later and are never profile points; they keep their
`1 : 2^20` weights. Weighted translated terminators and static ones coexist in one CFG; block
placement reads both.

**What `-O2` does with them** (LLVM behaviour, not eco code; literature 2.2): MachineBlockPlacement
chains likely successors; a switch case above 66 % is peeled into a compare first
(`-switch-peel-threshold`); IR passes that read BFI (e.g. LICM's sinking, loop rotation's choices)
see real frequencies. Expected effect: 2-8 % on `case`-heavy steady-state code and about 0 elsewhere
(literature estimate, not a fact).

### 8. Guarded direct calls: one lowering, two sources

**The arm.** Inside the fast-edge diamond (E.16), in the `maybe` block, after the descriptor load and
**before** the `sat[N]` load:

```
maybe:  %d = load ptr, %clo+16
        br %d == @__eco_evaldesc_A, armA, testB         ; arms in order
armA:   %rA = call <R> @__closure_sat_A_nN(ptr as1 %clo, %a0..%aN-1)   ; direct
        br cont
testB:  ...                                              ; up to K arms
        %sat = load ptr, %d+satByteOff                   ; today's code, unchanged
        br %sat != null, fast, slow
cont:   %r = phi [%rA, armA], ..., [%rf, fast], [%slowResult, slow]
```

**Why this is sound by construction.** An arm is reached only after c1, c1b, c2 and c3 passed, which
is exactly the precondition under which today's `fast` block calls `sat[N]`. And when
`%d == @desc_A`, the load `%sat = load %d+satByteOff` would yield the constant `desc_A.sat[N]`. The
arm calls **that same constant**, so it calls the very function the indirect call would have called,
with the same arguments: it is today's fast call with its target constant-folded under a guard. A
closure of any other code (another member, a set the analysis got wrong, a kernel-built closure, a
`composeTaggers` closure, a partial application of a different stage) fails every arm and takes
today's path unchanged. Nothing is merged that the fast edge did not already merge, so no
interchangeability proof (CGEN_080's AbiCloning fence) is needed, and a wrong candidate costs one
compare. This is closures-and-calls.md's "a further guarded fast path" (its line 143) applied to the
descriptor.

**Refinement of the coordinator's sketch.** The sketch compared the whole packed word with an
expected constant and called `A$cap(captures..., args)` with captures loaded at known types. The
arm above needs neither: the c-checks already pin what the saturated entry needs, and
`__closure_sat_A_nN` already loads the captures (and any applied arguments) by position at the
declared kinds and calls A's typed target. Consequences: partial applications of a top-level function
(any applied count n) are covered by the same arm; the compiler and the engine never compute a packed
word or a capture layout; and `$cap` inlining still happens because the prepass inlines the
saturated entry and then its `$cap` (Design 9). A whole-word compare stays available as a later
refinement (it would let the arm skip c-checks), not needed for soundness.

**Declined arms** (as the fast edge declines): no `sat[N]` entry for that descriptor and signature
(`desc_A.sat[N]` null or absent in the module); a stage arity above 16 (`getOrCreateSatEntry` refuses
it, `EcoToLLVMClosures.cpp:1532, 1574`; the guard itself admits 20, but such a descriptor's `sat[N]`
is null); a return type that is not the
canonical type for the site's result kind; more than `kStaticArmsMax` static arms (AOT, JIT tier 0, and JIT tier 1 at a site without
enough samples) or `kTierArmsMax` feedback arms (JIT tier 1 at a site with enough samples); a bracket that `expandSatMarkers` drops (E.16). A site without a fast edge gets no arms.

**How the arms reach `expandSatMarkers`: two carriers, one lowering.**

- **Static (S): a marker call in the frozen module.** `__eco_sat_arms(ptr %tok, ptr @desc_1, ptr
  @entry_1, ...)` right after the begin marker, emitted by closure lowering. It is in the frozen
  LLVM-dialect module, so both tiers' translated IR has it at the same place, and the loop-swap plan
  text (which counts instructions and live-in instruction indices, `EcoLoopSwap.cpp:426-450`) is
  equal in both tiers.
- **Feedback (F): a call-site string attribute on the existing `__eco_sat_begin` call**,
  `"eco-sat-arms"="<desc_1> <entry_1> ..."` (symbol names), set by `applyUnitFeedback` at tier 1. It
  adds **no instruction**, so the loop plan's instruction counts and indices and therefore CGEN_110's
  site digests are unchanged (the plan text holds no attribute, `EcoLoopSwap.h:85-100`), and loop
  entries cloned from a member copy the call with its attributes. A feedback list **replaces** the
  static marker's list for that site (it is the static list reordered, pruned of never-seen arms and
  extended, Design 5); `expandSatMarkers` then ignores the static marker's operands and erases it.
  The named descriptors and entries must exist in the module as declarations or import copies,
  which extraction provides (Design 9); a name that does not resolve drops that arm.
- **Shared rules.** `expandSatMarkers` erases the static marker **wherever it erases its bracket**,
  including every drop path (`EcoBackend.cpp:2206-2232`: no end marker, fast path off, non-constant
  operand, N outside 1..8), and erases its declaration when unused; `__eco_sat_arms` is registered
  with `checkMarkerDecls` like the other markers and declared GC-leaf, so the gc-free planners and
  RS4GC never treat it as a call that collects (how `__eco_sat_begin` is declared is the model;
  UNVERIFIED in detail, P1.3 reads it). `ECO_SAT_ARMS=0` (read once, like `ECO_SAT_FAST`) drops all
  arms and keeps the fast edge (diagnosis).

**Reachability (CGEN_081).** `EcoReachability` runs after `EcoToLLVM` (`EcoPipeline.cpp:172, 192`),
so the static marker's address operands would be uses that keep a descriptor, its wrapper, its
`sat[]` entries and the target alive although no live code creates such a closure (a descriptor is
made in the serial pre-pass for every `eco.papCreate` target, live or not,
`EcoToLLVMClosures.cpp:1387-1390, 1690-1692`). Rule: `EcoReachability` treats the operands of
`__eco_sat_arms` as **weak** (not followed); after its erasure a fix-up rewrites each arms marker
without the pairs whose descriptor or entry was erased (and erases an empty marker). An arm for code
no live closure can have could never match anyway. So the switch changes neither what is reachable
nor the gc-free planners' inputs beyond the marker itself; P1.4's AOT size check (bar S2) confirms.

**GC, stack maps, frames, ABI.** The arms are built before RS4GC, like the rest of the diamond; the
direct call is an ordinary call that RS4GC statepoints (or not, if the entry is GC-leaf); the closure
and arguments stay `ptr addrspace(1)` SSA values that RS4GC relocates, as in `fast`. No new stack-map
kind, no frame-walker change (HEAP_101 unchanged). Members' signatures do not change, so
`abiStable` (D6/D19) is unaffected; the ABI check still runs. Tier-1 objects still define only their
bodies (`hotObjectRefusal`): arms reference entries of other units by name, which `applyLazyCallForms`
turns into slot calls (A.2, `EcoBackend.cpp:924-967`), and descriptors, which the data unit defines.

### 9. Getting an arm inlined

An arm only pays if it is inlined or replaces an expensive dependent load and indirect call.
Today's prepass marks small `$cap` functions `alwaysinline`, runs the AlwaysInliner, and then
removes the mark **only from functions whose name ends in `$cap`** (`EcoBackend.cpp:5363-5371`; a
leftover mark would make the post-RS4GC inliners inline statepointed bodies and break relocation).
Marking arm targets the same way would be wrong twice: a non-`$cap` target would keep its mark, and
`alwaysinline` inlines a function into **every** direct caller, not only into arms. Decision: arms are
inlined **site by site**: after the prepass, a new step `inlineArmCalls` calls `llvm::InlineFunction`
on each arm call (the direct call of a `__closure_sat_*` entry) whose callee is defined in the module
and within the prepass's threshold (`ECO_CAP_INLINE_MAX_INSTS`, 64; GC-free only when slot-cast
barriers are off; signature-matched only), and then on the call of the typed target that the inlined
entry exposed, under the same test. No function attribute is set, so nothing is left for the post-RS4GC
pipelines. It runs where the prepass runs (before RS4GC, level not `None`), and the import-copy
deletion that follows (`:5693-5710`) still turns every surviving non-leaf copy back into a declaration.
Soundness is the prepass's own argument ("Inlining before statepointing is LLVM's ordinary order",
`:5274-5275`; the barriers keep `ptrtoint(inttoptr)` pairs from folding across statepoints).
For a closure with captures the typed target is already a `$cap` and may also be inlined by the
prepass itself; `inlineArmCalls` then finds it inlined already.

**Where the bodies come from.**

- **Same unit / same partition:** the entry and target are defined in the module; the prepass
  inlines them directly.
- **Another JIT unit (tier 1):** the body must be an import copy in the tier-1 unit module.
  Extraction today imports `$cap`s reachable by direct calls (B.8), and arms name entries by
  address only. Decision: `UnitModuleSpec` gains `extraImports` (graph nodes), and `lowerHot`, which
  now reads the feedback **before** extraction (Design 5), passes each arm's entry and its typed
  target when they are within the inlining threshold. They are cloned as `available_externally`
  copies (role 2) and fact-checked as `$cap` copies are (`EcoSplit.cpp:617-633`), and whatever is not
  inlined is turned back into a declaration by the existing rule (`:5693-5710`), so no non-leaf copy
  ever reaches RS4GC (the check at `:5748-5754` stays). **Every** arm's descriptor and entry, also
  those too large to import, is added at least as a role-3 declaration (`:635-653`), never as a
  declaration made by hand in LLVM IR: extraction's declarations carry the owner's `eco-cap-*`
  attributes (a declaration missing one "could corrupt the heap", `EcoSplit.h:47-53`), its GC-leaf
  stamp (which the gc-leaf ledger checks) and hidden visibility (which `applyLazyCallForms` keys on,
  `EcoBackend.cpp:933-936`). The tier-1 module digest covers them, so the cache key does too. An arm whose bodies cannot be imported stays a direct (slot) call:
  kept only if its share is at least 50 % (a predictable direct call against a dependent indirect
  one; P4 measures whether to keep even these).
- **Static arms in AOT and JIT tier 0:** the frozen / AOT module gains the entries' addresses as
  marker operands. For `$cap`-style import candidacy (B.8), the arms marker's operands must count
  as direct calls in the split's import rule; P1.3 reads `EcoSymbolGraph.cpp` and adds the edge kind
  if needed (Address edges must stay Address for the **unit plan**, which ignores addresses taken,
  `EcoUnitPlan.h:10-13`, so the plan and unit ids do not change when the switch is on, CGEN_106). At
  tier 0 (`-O0`) the prepass does not run (A.2): static arms are direct calls there, and are inlined
  in AOT `-O2`, JIT tier 1, and `eco-run --optimize --tier=off`.

### 10. Misses, phase changes and re-tiering: none in the product

A tier-1 arm that stops matching costs one compare and a predicted-not-taken branch before today's
code (Design 8). The literature's thrash controls (JSC's re-compile after 100 x 2^R exits, C2's
per-method trap limits; JDK-8374307's deopt storm shows how easily they go wrong) exist because a
failed guess there costs a deoptimisation. Here it does not, and eco's tier machine is built on
"re-lowered at most once" (`Hot` terminal, C.13; publication, redirect and the cache all assume it).

**Decision:** no miss counters in tier-1 code at all, product or test (CGEN_108's "tier-1 objects
never count" stays exactly), no re-tier. (A first draft had a test-only `+misses` form writing from
tier-1 code into the tier-0 block. Rejected by review: no request line would record it, so its tier-1
objects would share keys with normal ones and name a symbol a normal run need not define.) Phase
changes are measured from tier-0 data instead: on the test host, one run per P4 workload with
`ECO_RUN_TIER_TEST_HOT_CALLS` at its maximum (nothing tiers, every eligible unit keeps recording) dumps
each site's whole-run table at exit; `profile.csv` of the tiered run records the snapshot's arms; the
P4 record compares, per site, the snapshot's top target with the whole-run top target and the share
the snapshot's arms would have matched over the whole run. If phase changes matter, two later options are named, neither built here: (a) a bounded re-tier with
back-off (a new state after `Hot`, a second redirect, `Hot` objects with counters; needs its own plan
and tiering index changes); (b) persist misses across runs, a later extension through plan 02 (not a
dependency of this plan).

### 11. Switches

- **P1 (static dispatch):** compiler side, a compiler setting `lss-dispatch` (default off; the
  mechanism follows the one the compiler uses today for LSS settings, which
  `plans/remove-default-off-lss-flags.md` changed: UNVERIFIED which form, P1.1 reads it), and it is
  part of the compiler's artifact hash so cached front-end output is not mixed. Backend side,
  `ECO_SAT_ARMS=0` drops arms. Off: the compiler's MLIR is byte-identical to today.
- **P3/P4 (profile):** test hosts only, `ECO_RUN_TIER_TEST_PROFILE=off|branches|targets|all`,
  default `off`, and `ECO_RUN_TIER_TEST_PROFILE_MIN=<n>` (overrides `kTierProfileMinSamples` and
  `kTierSiteSamplesMin`; `0` means "weight every point, with all-zero counts giving equal weights,
  and give every site with a static list its arms", so the sync and half legs, where units tier at
  publication with almost no samples, still lower weighted and armed tier-1 code; plain field
  `tierProfileMinSamples`), through `applyTierTestEnvironment`, setting the plain field
  `LoadOptions`/`LazyEngineOptions::tierProfile` (no shipped host sets it; M8). At a part's
  switch-on, the product variable `ECO_RUN_TIER_PROFILE=off|on` (run-only, a bad value fails the load
  as `ECO_RUN_TIER` does) and a `--verbose` mention `profile <form>` in the tier line; documented in
  `docs/eco-run.md` and `docs/options.md` only then.

### 12. Interactions

- **Counting detector (6.5):** independent forms in the same request; both may be set. The unit
  counter stays per unit; profile words are separate. The detector's threshold also sets how much
  profile a unit has when it tiers.
- **Loop swapping (8.5/11):** profile points are numbered before the swap transforms; swap sites
  never become points and keep the latch terminator (A.4); weights (metadata) and feedback arms (a
  call-site attribute, Design 8) are applied before the swap transforms and add no instruction, so
  loop entries inherit them and the swap plan, which reads blocks, instruction counts, instruction
  indices and types (`EcoLoopSwap.cpp:426-450`, `EcoLoopSwap.h:85-100`), is the same: tier-0 and
  tier-1 site digests stay equal. The static arms marker is in the frozen module and so the same in
  both tiers. Test `SiteDigestsUnchanged` covers weights **and** feedback arms, with and without a
  static marker.
- **Speculative lowering:** tier-0 objects lowered speculatively carry the form (Design 2).
- **Hot sampler:** none.
- **Tooling (08):** the arena is not an object for the perf map, jitdump or gdb; `objects.csv` row
  of kind `profile`. Inlined arms appear in tier-1 bodies like any inlining.
- **AOT:** P3/P4 never change AOT output (no profile outside the JIT). P1 does, only with its switch
  (F.21).
- **Step 12:** see Design 3 and 6.

### Alternatives rejected

- Counting in LLVM dialect before translation: tier 0 would then change the IR the swap plan and the
  ABI check read.
- Exact counts in the key, or uncached weighted objects: Design 6.
- Profile-driven pruning or `unreachable` arms: no deopt (Non-goals).
- A runtime helper call for target feedback: Design 2.
- Lambda-set dispatch as a `switch` on the descriptor: descriptors are addresses, not small
  integers; a chain of `K <= 4` compares is what LLVM would emit anyway, and it lets the profile order
  the arms.

---

## Implementation steps

Tests first: each sub-step writes its failing tests before the code (U14 cadence: build only what
changed, the sub-step's own tests, targeted extras; the heavy gates once at the end of each part).
Output of every test or measurement run to `/tmp/ecorun/jit-opt/01/build/<name>.txt`, read from
there. Read `design_docs/invariants.csv` (CGEN_052, 058-060, 072, 074, 080, 081, 083, 094, 103, 106-110,
HEAP_020, HEAP_034, HEAP_035, HEAP_082, HEAP_100-108, JITC_001-003, SYS_003, SYS_009-011,
SYS_013-014) before P1.2 and P2.1.

### P0. Measure what there is to win (measurement; scratch patches only, never landed)

Bars are fixed in Acceptance **before** P0 runs. Every row follows tiering index Part 5's measurement rules.

- **P0.1 branch census.** Scratch patch: `numberProfileSites` plus the tier-0 branch increments, run
  untiered at `-O0` on Bench jit-core (26 workloads, guests of `eco-run`), json-long, the optimized
  self-compile and the Hello build, dumping all words at exit. Report: dynamic conditional
  terminator executions; the share of them on points whose dominant successor has p >= 0.9 and
  >= 0.66; the same restricted to constructor-`case` switches and to the constant/heap `cond_br`
  (Nil/Cons for lists); the share of executions whose dominant successor is **not** LLVM's static
  guess (compiled `-O2` IR's BPI without weights, via `-print-bpi` on the same unit modules);
  points per unit, words per unit (for `kTierProfileUnitWordsMax` and the arena size); split edges;
  lost handles (Design 2) at `-O0`.
- **P0.2 increment cost.** Same binary, `-O0` untiered, profile words on vs off, jit-core geomean and
  self-compile wall (feeds bar H3).
- **P0.3 generic-call census.** AOT `make --optimize` of Bench and the compiler with
  `ECO_GENCALL_COUNTERS` extended (scratch) by the `GenCallCensus` set class and set size, plus
  `ECO_CALL_CENSUS`: dynamic generic calls per 1,000 Elm calls; their split into fast-edge hits and
  slow path; by set class (`lssExact` with 2..4 members, larger sets, ⊤, unknown, lower bound).
- **P0.4 target monomorphism.** Scratch patch: the site words of Design 2 in AOT objects (a static
  table), dumped at exit: per site, share of the top 1, 2 and 4 descriptors; dynamic share of
  generic calls at sites whose top target holds >= 90 %.
- **P0.5 descriptor uniqueness.** On the AOT compiler and on the JIT engine (data unit symbols):
  each `__eco_evaldesc_*` has one address; and the number of descriptors (Design 5's table).
- **P0.6** the decision table for P1, P3 and P4 against the bars (Acceptance), written to
  `benchmarks/jit-runtime-opt-01/p0.md`. A part whose bar is not met is recorded as **not built**;
  the user may overrule (U3 applies to the tiering series 00-10; this plan has explicit go/no-go rules at
  the coordinator's request).

### P1. Static lambda-set dispatch (AOT and JIT; no profile)

- **P1.1** Read the compiler setting mechanism and AbiCloning's member/instance index. Tests first
  (elm-test, `test/` of the compiler per the test-layout rule): a generic call whose head set is
  complete with 2 members of agreeing arity gets `dispatchArms = [A, B]` (instance symbols); a
  ⊤ / unknown / lower-bound set gets none in phase 1 (the named members of ⊤ or lower-bound sets are
  listed in Open question 2); a set above `kStaticArmsMax` (provisional 4) gets none; a stamped call
  gets none (CGEN_080 wins); with the setting off, no field and identical MLIR.
- **P1.2** `CallInfo.dispatchArms : List DispatchTarget` (the emitted target symbols of each member's
  instances, at most `kStaticArmsMax` in total; a member with more instances than fit declines the
  whole site), written by `GenerateMlir/Expr.elm` as `_dispatch = [@sym, ...]` on the generic
  `eco.papExtend` beside `_stage_hint`. Dialect verifier: each symbol is a defined function; the
  attribute only on a generic extend; the stage arity of each symbol's closure matches the site's
  `_stage_hint` when both are present.
- **P1.3** `EcoToLLVMClosures.cpp`: for a bracketed site with `_dispatch`, emit `__eco_sat_arms` with,
  per symbol, its descriptor (`evalDescName` of its wrapper for the site's result kind) and that
  descriptor's `sat[N]` entry. Descriptors and `sat` entries are made in the serial pre-pass
  (`preMaterializeClosureArtifacts`, `EcoToLLVMClosures.cpp:1387-1390`; a descriptor's `sat[]`
  array, `:1690-1700`), before any extend is lowered, so they exist; the arm's entry is **read from the
  descriptor's initializer, slot N**, not derived from a name, so it is by construction the entry
  the fast edge would load; an arm whose slot N is null (no `sat[N]`, e.g. stage arity above 16) is
  dropped. The
  import-rule edge (Design 9). Tests (`test/codegen`): marker present with the expected operands;
  absent when the setting is off; a declined arm.
- **P1.4** `expandSatMarkers`: arms (Design 8), `ECO_SAT_ARMS`, the marker's erasure on every drop
  path, `checkMarkerDecls`; the reachability weak-operand rule and fix-up (Design 8); `inlineArmCalls`
  (Design 9). Tests: `ArmsMarkerErasedOnDrop` (each drop path of `:2206-2232` leaves no arms marker
  and no declaration); `DeadArmPruned` (an arm whose member no live code closes over is gone after
  reachability, and the AOT object has no `sat` entry kept only by it); `ArmInlinedOnlyAtArm` (a
  target that is also called directly elsewhere is not inlined there; no function keeps
  `alwaysinline`); FileCheck of the diamond with 2 arms; a run test where the closure
  is each member, a third closure, a partial application, a kernel-built closure (all outputs equal
  to `ECO_SAT_ARMS=0`); `gcReport` and statepoint checks pass; the tier-0 hash check unchanged with
  the setting off; JIT `-O0` and `-O2` and AOT.
- **P1.5** Measure (Acceptance bars S1-S3), AOT and JIT, once against the recorded `off` baseline (Measurement rules; U7). The JIT legs that
  use the **compiler** as a guest (the optimized self-compile, the Hello build) read a compiler MLIR
  made by the compiler: with the setting on that MLIR must be regenerated by a compiler run with
  `lss-dispatch` on, which is a self-build of the compiler; it runs only on the user's go (the
  bootstrap rule). Until then P1's JIT measurement is Bench only, and the self-compile row says
  "owed". The bootstrap's fixed-point check compares stage outputs built with the same settings;
  with the setting on both stages carry `_dispatch`, so the check needs no change, but the P1 record
  confirms it once the user's bootstrap has run.
- **P1.6** Record for the user's ruling, or drop, per the rule. **Only on the user's ruling:** the
  compiler setting defaults on, CGEN_113 status
  `enforced`, `closures-and-calls.md` gains the arm in "Lowering a call", the AOT hashes are
  re-baselined (recorded), `eco make` docs untouched (no user option).

### P2. The shared profile infrastructure (no behaviour until P3/P4)

- **P2.1** Tests first: `JitProfile/DefineAbsoluteAfterLink` (both linkers; Design 3's open fact);
  `EcoUnitDigestTest` `ProfilingRequestKey`, `FeedbackRequestKey`, `KeyFieldCounts`,
  `Tier0RequestLinesUnchanged` (unchanged). Then `UnitProfiling`, `UnitFeedback`, the request fields,
  key lines and field counts; `lowerUnitModule`'s refusals (profiling with the hot prefix or the data
  unit; feedback with the lazy prefix).
- **P2.2** `numberProfileSites` and the CFG hash. Tests: on the `test/codegen` pipeline fixtures and
  the synthetic program, tier-0 and tier-1 extraction of every unit give equal hashes and ordinals
  (`JitProfile/HashesEqualAcrossTiers`, over Bench and HttpEcho units through
  `eco-native-lower-check --hot-all --profile`); a deliberately changed function gives a different
  hash.
- **P2.3** `ProfileArena`, the sink, the per-unit symbol in `linkAndPublish`, the `profile` facts
  section, the foreign-symbol refusal. Tests: `JitProfile/Arena` (page states after `Packed` and
  `FreshPages` links: read-write, never code; exhaustion goes to the sink), `ForeignProfileRefused`,
  `CacheHitKeepsLayout`.
- **P2.4** The snapshot, quantisation and canonical text; the descriptor name table. Tests:
  `JitProfile/Quantise` (exact texts for fixed count vectors; thresholds; zero arms weight 1),
  `DescriptorNames`.
- **P2.5** Unit log (`tier_profile=`, `profile.csv`, `objects.csv` row), `eco-native-lower-check
  --profile` (dumps layouts), test host variable. `benchmarks/eco-run-r14-selftest.py` gains a log
  with the new pair.

### P3. Branch hints

- **P3.1** Tests first (`test/jit/JitProfileTest.cpp`, suite `JitProfile`): `BranchCountsExact` (a
  fixture with a known 3:1 branch and a 4-way switch, k calls: exact words); `NoCallNoSafepoint`
  (counted and uncounted lowerings give equal `gcReport`; no new call instruction);
  `UnprofiledObjectUnchanged`; `SwapSitesKeepCounts` (a loop unit with lazy sites: the latch's words
  count).
- **P3.2** `addProfileCounters` for branches; the side table.
- **P3.3** `applyUnitFeedback` for weights. Tests: `WeightsOnTier1` (the tier-1 module's translated
  terminators carry the quantised weights, read back from the object's IR dump); `HashMismatchNoWeights`;
  `LoopEntryInheritsWeights`; `SiteDigestsUnchanged` (lazy site digests with and without feedback);
  `JitTierCache/FeedbackKeysApart` (two quantised profiles, two keys; equal profiles, one key).
- **P3.4** Legs (Gates) and measurement (Acceptance H1-H3).
- **P3.5** Record for the user's switch-on ruling, or drop.

### P4. Target feedback and guarded inlining (JIT tier 1)

- **P4.1** Tests first: `SiteFeedbackExact` (a site called with closures of 1, 2, 5 distinct codes
  in known proportions: the table states and counts); `GenericCountedSeparately`.
- **P4.2** The site probes in `addProfileCounters`; `expandSatMarkers` extends the side table.
- **P4.3** `UnitModuleSpec::extraImports`, `lowerHot` reads feedback before extraction. Tests:
  `ArmImportCopies` (the tier-1 module holds the arm's entry and target as `available_externally`;
  after the prepass none reaches RS4GC); `ArmFromAnotherUnit` (output equal; the arm is inlined).
- **P4.4** `applyUnitFeedback` adds or reorders `__eco_sat_arms`. Tests: `ArmsInObservedOrder`,
  `NeverSeenStaticArmDropped`, `ArmOutsideStaticSet`, `MissTakesFastEdge` (a closure that is no arm:
  output equal); `SiteDigestsUnchanged` extended to feedback arms (Design 12);
  `JitTierCache/FeedbackKeyStable` (Design 6); `ArmDeclFromExtraction` (an arm whose bodies are too
  large to import: its entry and descriptor are role-3 declarations with the owner's `eco-cap-*`
  attributes; the split's fact check passes). Phase-change record: the no-tier whole-run dump
  (Design 10).
- **P4.5** Legs and measurement (Acceptance G1-G3).
- **P4.6** Record for the user's switch-on ruling, or drop (P3 and P4 share `ECO_RUN_TIER_PROFILE`; its values at switch-on are
  `off|on` meaning the kept parts).

### P5. Invariants, documentation, As built

CGEN_112, CGEN_113 and the amendments (below); `closures-and-calls.md` (arms; feedback),
`design_docs/theory/backend/native-drivers.md` (tier-1 inputs gain the profile); `docs/eco-run.md`
and `docs/options.md` only for parts switched on; this file's "As built"; its row in the series index
(`plans/jit-runtime-opt.md`).

---

## Tests

No test asserts a duration or a speed. Every comparison is of outputs, object bytes, key lines,
words or IR.

| test | what |
|---|---|
| compiler unit tests (P1.1) | `dispatchArms` per set class; off = identical MLIR |
| `test/codegen` FileCheck (P1.3-1.4) | arms marker, diamond, declined arms, `ECO_SAT_ARMS=0` |
| `JitDispatch/*` run tests (P1.4) | each member, a non-member, a PAP, a kernel closure: outputs equal to arms off; AOT and JIT `-O0`/`-O2` |
| `EcoUnitDigestTest` `ProfilingRequestKey`, `FeedbackRequestKey`, `KeyFieldCounts` | P2.1 |
| `JitProfile/DefineAbsoluteAfterLink` | P2.1, both linkers |
| `JitProfile/HashesEqualAcrossTiers`, `HashChanges` | P2.2 |
| `JitProfile/Arena`, `ForeignProfileRefused`, `CacheHitKeepsLayout` | P2.3 |
| `JitProfile/Quantise`, `DescriptorNames` | P2.4 |
| `JitProfile/BranchCountsExact`, `NoCallNoSafepoint`, `UnprofiledObjectUnchanged`, `SwapSitesKeepCounts` | P3.1 |
| `JitProfile/WeightsOnTier1`, `HashMismatchNoWeights`, `LoopEntryInheritsWeights`, `SiteDigestsUnchanged` | P3.3 |
| `JitTierCache/FeedbackKeysApart` | P3.3 |
| `JitProfile/SiteFeedbackExact`, `GenericCountedSeparately`, `ArmImportCopies`, `ArmFromAnotherUnit`, `ArmsInObservedOrder`, `NeverSeenStaticArmDropped`, `ArmOutsideStaticSet`, `MissTakesFastEdge` | P4 |
| `JitTier/TestEnvSelect` (06's, extended) | the profile values, a bad value |
| `jit-tier-tsan`, new arm `profile` | the snapshot reader against a writer thread (relaxed stores; not race evidence for JIT code, Design 2's argument is) |
| `run-eco-run-tests.sh` case `tier-profile` | `--verbose` line, `profile.csv` present, outputs equal |
| `run_cache_test.py` case `profile-keys-apart` (best effort) | warm run with the same behaviour hits tier-1 entries; with profiling off, tier-0 entries of the profiled run miss |
| JVM: one backend test | `_dispatch` present in MLIR, JVM output unchanged |

**Existing suites that must stay green** (per part, U14: at the part's end): `build/test/test
--filter Jit`, `--filter Unit`, `run-eco-unit-digest-test`, `run-eco-run-tests` and the three tier
script legs, `run-eco-run-cache-test`, `check-run-cache-env`, `jit-tier-tsan`, `jit-scheduler-tsan`,
the elm-tests (P1), `test/codegen` (P1), the tier-0 and AOT hash checks with every switch off, and
for P1 the AOT E2E suite with the setting on. Held for the user's go: `full`, bootstrap,
`run-jit-run-e2e-tier`, Docker, Mac, Windows.

---

## Acceptance

### Measurement rules

Tiering index Part 5 (unloaded machine, outputs checked in every row) with U7's trim, under the user's
standing rule (Dec 4): **measure once against a recorded baseline, no alternating A/B reruns.** Each
part records its `off` baseline once at the part's start (one timed run per workload on the
optimized self-compile and the Hello build, one Bench pass), then measures each `on` arm once
against it; nothing is re-run to "confirm" a result. Noise rule R-H is applied with the spread
**already recorded** for that metric on that machine (the tiering series' noise records, or the baseline's
own per-workload spread within its one Bench pass); where none is recorded the bar is inconclusive
(below), never decided by extra reruns. **Every result names the machine:** CPU model, CPU count,
RAM, and container or host; results from different machines are never compared. Development set: Bench
jit-core (tuning half by 09's split) and json-long as guests of `eco-run-tiertest`; evaluation set:
the optimized self-compile and the Hello build (`keep/tier00/compiler.mlir`), plus for P1 AOT Bench
(`make --optimize`) and the AOT compiler self-build. Same binary for every arm; baselines are the
part's own `off` rows. Constants (`kTierProfileMinSamples`, `kTierArmShareMin`, `kTierArmsMax`) are
set on the development set and frozen before any evaluation row. Results in
`benchmarks/jit-runtime-opt-01/results.md` (small files), scratch under `/tmp/ecorun/jit-opt/01/`.

### Go / no-go after P0 (written before measuring)

- **Branch hints are built** if, on jit-core or the self-compile, at least **30 %** of dynamic
  conditional-terminator executions are on points whose dominant successor has p >= 0.9, **and** at
  least **10 %** are on points where that successor is not LLVM's static guess.
- **Guarded inlining (P4) is built** if, on at least 3 jit-core workloads or the self-compile,
  generic calls are at least **2 %** of all Elm-level calls **and** at least **60 %** of those are at
  sites whose top target holds >= 90 %.
- **Static dispatch (P1) is built** if generic calls at sites with complete sets of 2..4 members are
  at least **1 %** of all Elm-level calls on at least 3 jit-core workloads or the AOT self-build.
- **Counter cost (H3 early):** if P0.2 shows more than **10 %** on jit-core at `-O0`, P3 is built
  only with the spanning-tree follow-up planned first (L5).

### Bars per part (written before measuring)

**Branch hints (P3), tiering on, profile `branches` against `off`:**

- **H1** Bench jit-core held-out geomean (steady state, warm-up as 09) improves by at least **2 %**,
  and no workload is worse by more than **3 %**.
- **H2** Optimized self-compile wall and Hello build wall are not worse by more than **1 %** (tier-0
  counting cost against the gain).
- **H3** Untiered `-O0` jit-core with profiling on is at most **5 %** slower than off (the tier-0
  cost the run pays until tier-up).
- **Inconclusive (R-H):** a bar whose threshold is below 2 x the recorded spread for that metric on
  that machine (Measurement rules) is **inconclusive**, not passed or failed; the record says so and the
  user decides (re-measure on a quieter machine, or drop). This applies to every bar below (H1-H3,
  G1-G3, S1-S2, K1).
- **Keep rule:** H1 and H2 pass: keep, and record for the user's switch-on ruling (P3.5). H1
  passes, H2 fails: keep off, record (user decides). H1 fails: drop (Removal). Any of them
  inconclusive: record, user decides.

**Target feedback / guarded inlining (P4), tiering on, `all` against `branches` (or `targets`
against `off` if P3 was dropped):**

- **G1** jit-core held-out geomean improves by at least **2 %**, or at least **5 %** on the
  workloads with the largest generic share (named in P0.6, at least 3), none worse by more than
  **3 %**.
- **G2** Self-compile and Hello walls not worse by more than **1 %**.
- **G3** Tier-1 object bytes on the self-compile grow by at most **10 %** (code growth from arms).
- **Keep rule:** as for H, with G in place of H.

**Feedback key stability (P3 and P4), K1:** run 2 of a warm pair (same program, same inputs, same
binary, cache kept) finds in the cache at least **80 %** of its tier-1 jobs' keys
(`tier-warm-rate`, Design 6), on the self-compile and on 3 jit-core workloads. K1 failing does not
drop a part by itself: it is recorded with the first-run gain, and the user decides (a later extension through plan 02 could
remedy it).

**Static dispatch (P1), setting on against off:**

- **S1** AOT Bench geomean improves by at least **1 %**, none worse by more than **3 %**; JIT
  (`eco-run --optimize`, tiered) the same.
- **S2** AOT compiler self-build: compile time not worse by more than **2 %**, executable size not
  larger by more than **3 %**.
- **S3** No AOT E2E or JIT E2E output differs.
- **Keep rule:** S1 (either AOT or JIT) and S2 and S3: keep, and record for the user's switch-on
  ruling (U16 put P1 in scope; its default needs its own ruling). S3 failing is a correctness bug
  (fix with a failing test first). Otherwise drop.

A part that is dropped is removed in one change (Removal lists), with the tier-0 and AOT hashes
equal to before it and the legs green after.

### Correctness acceptance (every part)

1. All tests above pass; TSan targets clean; `check-run-cache-env` green.
2. With every switch off: tier-0 objects and AOT objects sha256-equal to the plan's start
   (`t0-hash.sh`, `aot-hash.sh`); the compiler's MLIR byte-identical; unit logs unchanged.
3. With a part on: the JIT E2E suites (filtered as 06's forced legs) and `run-eco-run-tests-tier`
   give outputs identical to off, once under `ECO_GC_WALK_CHECK=1` with the tiny nursery; in the sync
   leg every tiered program runs tier-1 code (`tierTestCheck`). These legs run with
   `ECO_RUN_TIER_TEST_PROFILE_MIN=0` (Design 11): in the sync and half legs units tier at
   publication with almost no samples, so with the real thresholds no weight and no feedback arm
   would be applied and the legs would pass vacuously. The leg checks that `profile.csv`'s
   `weighted` (P3) and `arms` (P4) totals are non-zero, and fails otherwise. A further **real-count
   leg** runs the drain mode with the real thresholds on 3 jit-core workloads and json-long and
   requires non-zero `weighted` / `arms` there as well.
4. Decision records complete, every run listed with its load and its machine (CPU model, CPU count,
   RAM, container or host).

---

## Invariants and documentation

**New rows** (six fields; ids after tiering plan 12's reserved CGEN_111; reserved in the tiering
index 3.7 and in the series index, beside plan 02's JITC_007):

```
CGEN_112;MLIR_Codegen;JitUnitProfile;tested;TIER-0 PROFILE AND TIER-1 BRANCH WEIGHTS (plans/jit-runtime-opt-01-branch-hints-and-guarded-inlining.md). A tier-0 request of a unit that may tier may carry a profiling form (UnitRequest profiling: None or Branches or Targets or All) which is None in every shipped host until its switch is on. Only units lowered at base level 0 record. numberProfileSites numbers per owned function the conditional br and switch terminators and the __eco_sat_begin calls of the translated IR after finishReachability and before the loop-swap transforms and hashes (xxh3_64) each function's shape and points (opcodes and block indices and successors and case values and marker constants). The same numbering runs for tier 1 on the tier-1 unit module whose owned functions are cloned identically (CGEN_107). A profiled object adds after RS4GC beside the CGEN_108 counters plain loads and adds and stores (no call and no safepoint and no data) into its unit's block __eco_prof.<head public name> in a profile arena taken from the code slab before any unit is linked (integers and descriptor addresses only and never a root). A unit references only its own block and linkAndPublish refuses any other. The layout and hashes travel in the facts section profile. At tier-up the tier job reads the block with relaxed loads once and quantises it and a member gets weights only when its hash equals the tier-1 hash and a point only above the minimum sample count. applyUnitFeedback sets branch_weights on the translated terminators before the loop-swap transforms and the backend and never sets a zero weight. The feedback is keyed in the request lines by the digest of its canonical text (a line only when set). Tier-1 objects never count. No program behaviour depends on a count. AOT output is unchanged;runtime/src/codegen/EcoProfile.cpp|runtime/src/codegen/EcoUnitLowering.cpp|runtime/src/codegen/EcoBackend.cpp|runtime/src/jit/EcoUnitProfile.cpp|runtime/src/jit/EcoLazyEngine.cpp|runtime/src/jit/EcoUnitLoweringKey.cpp|test/jit/JitProfileTest.cpp
CGEN_113;MLIR_Codegen;GuardedDirectCalls;tested;ARMS OF THE FAST EDGE (plans/jit-runtime-opt-01-branch-hints-and-guarded-inlining.md). A fast-edge bracket (__eco_sat_begin and __eco_sat_end) may carry an __eco_sat_arms marker naming in order pairs of an evaluator descriptor and that descriptor's sat[N] entry for the site's signature. Its sources are the compiler's _dispatch attribute on a generic eco.papExtend (the emitted targets of a complete lambda set of 2 to 4 members with agreeing arity and only on calls no fast-dispatch stamp covers so CGEN_080 still wins) and at JIT tier 1 the quantised target feedback of CGEN_112. The static list is an __eco_sat_arms marker call in the frozen module (erased with its bracket on every path and its operands are weak for EcoReachability) and the feedback list is an eco-sat-arms string attribute on the __eco_sat_begin call (no instruction is added so loop-swap site digests are unchanged) and a feedback list replaces the static one. expandSatMarkers builds after the fast edge's c-checks and before the sat[N] load one compare of the closure's descriptor per arm and on equality a direct call of the named entry with the closure and the raw arguments. Because the indirect call would have loaded exactly that entry from that descriptor the arm calls the same function with the same arguments and needs no proof that members are interchangeable. Any other closure takes the unchanged fast edge and generic sequence. Arms are built before RS4GC and the call is an ordinary call (statepointed unless GC-leaf). After the inline prepass an arm's entry and its typed target may be inlined at that arm only (InlineFunction per arm call under the prepass's size and GC rules and with no alwaysinline mark set). At tier 1 an arm's bodies from another unit come only as available_externally copies listed by the tier job which never reach RS4GC, and its entry and descriptor are at least extraction declarations carrying the owner's attributes. A wrong or stale candidate costs one compare. No arm is removed or re-tiered at run time. ECO_SAT_ARMS=0 drops every arm. The compiler setting that writes _dispatch is part of the compiler's artifact hash and with it off the MLIR and AOT output are unchanged;compiler/src/Compiler/GenerateMlir/Expr.elm|runtime/src/codegen/Passes/EcoToLLVMClosures.cpp|runtime/src/codegen/EcoBackend.cpp|runtime/src/codegen/EcoProfile.cpp|runtime/src/codegen/EcoSplit.cpp|test/codegen
```

**Relation of CGEN_113 to existing rows:** CGEN_052 (typed mode's remaining arity) does not apply,
arms are only on generic extends; CGEN_080 (stamps beat call kinds) is unchanged and decides first: a
stamped site never gets `_dispatch`; CGEN_094 (stage hints are advisory, used only behind guards)
is the model, `_dispatch` is advisory in the same way and is written only where `_stage_hint` could
be; CGEN_058-060 (generic lowering through `eco_apply_closure_eval`) stay true for every closure that
is not an arm.

**Amended rows** (each keeps its six fields, checked 2026-12-20 with `awk -F';'`; amend without adding `;`):

- CGEN_106: "a unit's object depends only on its unit module and ... its request's body prefix and
  counting form" gains "and profiling form and feedback (JitUnitProfile)". The unit plan is unchanged
  (arm marker operands are addresses, not certain calls).
- CGEN_107: the tier-1 unit module "carries the import copies ... a lazy run at that level carries"
  gains "and the available_externally copies of arm entries and targets its feedback names
  (GuardedDirectCalls)".
- CGEN_108: "tier-1 objects never count" gains "nor record a profile (JitUnitProfile)".
- CGEN_109 / CGEN_110: one clause: swap sites are never profile points and the latch terminator
  they redirect keeps its ordinal.
- CGEN_072 (gc-free fixpoint): check only, no change: arms are calls that the fixpoint already sees
  like any call (UNVERIFIED that no text needs changing; P1.4 reads it).
- JITC_001: the request lines named include `profiling` and `feedback`.
- HEAP_105 / HEAP_106: none (no publication or scheduler rule changes; the snapshot read is a plain
  read on a tier thread).

**Documentation:** `design_docs/theory/closures-and-calls.md` ("Lowering a call": a row for
arms; "What the design relies on": descriptor uniqueness), `design_docs/theory/compiler/
lambda-set-specialization.md` (line 9's "A set with two or more members always lowers to generic
dispatch" becomes "... to generic dispatch, with guarded arms for small complete sets
(GuardedDirectCalls)" if P1 is kept), `native-drivers.md`, `docs/eco-run.md` and `docs/options.md`
for switched-on parts. `THEORY.md` only if a theory file's list changes.

---

## Risks and fallbacks

| risk | shows as | what to do |
|---|---|---|
| owned translated IR differs between tiers for some unit (an extraction detail) | `mismatch` in `profile.csv` | by design: no profile for that function; a mismatch rate above 1 % on the self-compile is investigated as a bug |
| a backend pass at `-O0` replaces a numbered terminator | lost handles (P0.1) | lost points get no weights; if frequent, find the pass |
| `defineAbsolute` after links is unsound on a linker | P2.1's test | the start-time upper-bound reservation (Design 3) |
| counter cost at `-O0` above H3 | P0.2 | spanning tree (L5) or branches only on switches |
| arena too small on the compiler | sink use in `profile.csv` | raise `kTierProfileArenaBytes`; the slab is 2 GiB at most (`CodeSlab.h:7-8`) |
| arms grow tier-1 code and evict hot code | G3, Bench | `kTierArmsMax` 1; share threshold up |
| inlined arm entries break GC (a raw pointer across a statepoint) | walk-check legs | the prepass rules apply unchanged; a failure is a correctness blocker, fixed with a failing test |
| descriptors not unique in some build | P0.5 | arms miss (correct, slow); fix the build's linkage before keeping P1 |
| phase changes make feedback stale | the no-tier whole-run comparison (Design 10) | Design 10's later options; nothing in the product |
| quantised keys still differ run to run | K1 (`tier-warm-rate`) | fewer classes (e.g. weight only `never`/`likely`), or a later extension through plan 02; measured, not guessed |
| profile arena does not fit a small slab | `profile off (slab)` | by design (Design 3); `JitProfile/SmallSlab` pins it |
| step 12 lands first and changes extraction | hash mismatches | the hash catches it; re-read 12's code |
| P1 changes AOT output for users | AOT hash change | only with its setting on; S3 gates it |

---

## Removal lists

- **P1 (static dispatch):** the compiler field, attribute, setting and tests; the verifier rule; the
  arms marker emission in `EcoToLLVMClosures.cpp`; `ECO_SAT_ARMS` and the arms part of
  `expandSatMarkers` **unless P4 is kept** (then only the static source goes); the import-rule edge
  unless P4 needs it; the prepass marking of arm entries unless P4 is kept; CGEN_113's static
  sentences; the doc lines. Check: compiler MLIR, AOT and tier-0 hashes equal to before P1.
- **P3 (branch hints):** branch points in `numberProfileSites`, branch words, `applyUnitFeedback`'s
  weights, `kTierProfileMinSamples`, the branch tests. If P4 is also dropped, all of P2: the
  profiling form and feedback fields (field counts back to 7 and 5), the arena and sink, the symbol
  prefix, the facts section, the snapshot, the descriptor table, the switches, the unit-log additions,
  `eco-native-lower-check --profile`, CGEN_112 (status `retired`) and its amendments.
- **P4 (guarded inlining):** site words and probes, `extraImports`, the feedback arms in
  `applyUnitFeedback` and the `eco-sat-arms` call-site attribute reader in `expandSatMarkers`,
  `kTierArms*`, `kTierSiteSamplesMin`, the P4 tests; CGEN_113's feedback sentences (the row is
  retired if P1 is dropped too).
- **Also on the lists (each with the part that owns it; all of them when P2 goes):** new files
  (`runtime/src/codegen/EcoProfile.cpp/.h`, `runtime/src/jit/EcoUnitProfile.cpp/.h`,
  `test/jit/JitProfileTest.cpp`) and their CMake entries; the `jit-tier-tsan` arm `profile`; the
  script cases `tier-profile` (`run-eco-run-tests.sh`) and `profile-keys-apart`, `tier-warm-rate`
  (`run_cache_test.py`); the `profile` facts section and the decoder's by-name reading (back to
  today's), with `EcoUnitDigestTest`'s profile cases; `linkAndPublish`'s profile refusals;
  `lowerUnitModule`'s profiling refusals; `ECO_RUN_TIER_TEST_PROFILE_MIN`; `inlineArmCalls` and the
  reachability weak-operand rule and fix-up (with P1, unless P4 is kept); `checkMarkerDecls`' entry for
  `__eco_sat_arms`; the field-count bumps and classification comments in `EcoUnitLoweringKey.cpp`.
- Kept in every case: this plan, `benchmarks/jit-runtime-opt-01/` as the record.

---

## Contract changes

For the tiering index's Part 3 (the contract this series keeps), applied when each part lands (names of "Provides" are this plan's until then):

- **3.1 names:** `UnitProfiling`, `UnitRequest::{profiling, feedback}`, `UnitFeedback`,
  `ProfileLayout`, `LoweredUnit::profile`, `kUnitProfilePrefix` = `"__eco_prof."`, `ProfileArena`,
  `numberProfileSites`, `addProfileCounters`, `applyUnitFeedback`, `UnitModuleSpec::extraImports`,
  `__eco_sat_arms`, `ECO_SAT_ARMS`, `LoadOptions`/`LazyEngineOptions::tierProfile`.
- **3.1 constants** (`EcoTiering.h`, provisional until P3.4/P4.5 freeze them):
  `kTierProfileArenaBytes` = 64 MiB, `kTierProfileUnitWordsMax` = 8,192, `kTierProfileMinSamples` =
  64, `kTierSiteSamplesMin` = 64, `kTierArmShareMin` = 5 %, `kTierArmsMax` = 2; compiler side
  `kStaticArmsMax` = 4.
- **3.1 command line / environment:** `ECO_RUN_TIER_TEST_PROFILE` (test hosts, 3.8);
  `ECO_RUN_TIER_PROFILE=off|on` (run-only, only at switch-on); `--verbose` tier line gains
  `profile <form>`; `ECO_SAT_ARMS` (keyed like every non-`ECO_RUN_` name, `EcoRunCacheEnv.def:15-17`).
- **3.5 unit log:** `events.csv` first line appends `tier_profile=<off|branches|targets|all>` (only
  when not `off`); `objects.csv` kind `profile` (unit `-7`, the arena); new file `profile.csv` at
  exit: `unit,functions,matched,mismatch,points,weighted,lost,sites,arms,inlined,void`.
  `tier` rows unchanged. `eco-run-r14.py` must keep working (self-test case added).
- **3.6 cache key fields:** `profiling=` and `feedback=` lines (only when set); the tier-1 module
  digest covers arm import copies.
- **3.7:** CGEN_112, CGEN_113 (reserved, owner jit-runtime-opt 01); amendments as listed.
- **3.8 test-build only:** `ECO_RUN_TIER_TEST_PROFILE`, `ECO_RUN_TIER_TEST_PROFILE_MIN`.

---

## Later phases (not part of this plan; each would be its own plan of this series)

- **L1** Per-function entry words (one more increment per body) giving `function_entry_count` and a
  synthetic profile summary, so that MachineFunctionSplitter / HotColdSplitting can run on tier-1
  objects; check JITLink's handling of the split cold section (`.text.split.` / `.text.unlikely.`)
  in the slab (UNVERIFIED).
- **L2** Static front-end hints (`Cons` likely in self-recursive list functions), checked against
  P0's profile, also for AOT.
- **L3** Restart from entry (literature R8): on a failed guard inside a self-recursive loop, tail-call
  the unguarded body with the loop-carried arguments; valid by purity except `Debug.*` effects.
- **L4** Weights for import copies from the owning unit's profile when its hash matches.
- **L5** Spanning-tree placement of edge counters on the translated CFG.
- **L6** A bounded re-tier with back-off, or misses persisted across runs as a later extension
  through plan 02 (Design 10).
- **L7** `_dispatch` for the named members of ⊤-with-members and lower-bound sets (Open question 2).

---

## Open questions / decisions for the user

1. **Order.** Scope is settled (U16: P1 in this plan). Recommended order P0, P1, P2, P3, P4 (static
   dispatch first: no profile, benefits AOT and tier 0). P0 and P1 can be built after tiering step 11,
   before or beside tiering step 12 (P1 touches the compiler, `EcoToLLVMClosures.cpp` and
   `expandSatMarkers`, not the engine); P2-P4 after tiering step 12 lands (both edit
   `EcoLazyEngine.cpp`). **Recommendation for the user to confirm**,
   not decided by this plan.
2. **Sets that are not complete.** A ⊤ set "with members" or a lower bound names members it is sure
   of; arms for them are sound (Design 8) but unbounded in benefit. Phase 1 writes `_dispatch` only
   for complete sets of 2..4 members; P0.3 reports how many generic calls the others hold. Include
   them (L7) if the share is large?
3. **Switch keying.** `ECO_RUN_TIER_PROFILE` run-only (this plan) or keyed like
   `ECO_RUN_TIER_SWAP` (U13's precedent)?
4. **The go/no-go bars** of Acceptance: confirm or change. **Must be answered before P0 runs**
   (bars are written before measuring).
5. **AOT output change** (P1): the tiering series' AOT byte-identity rule is relaxed for P1 only, behind its
   setting, and only when S1-S3 pass and the user rules the switch-on. Confirm. **Must be answered
   before P0 runs** (P0.3/P0.4 build scratch AOT variants only, but P1.2 lands compiler code).
6. **Switch-on rulings.** Every default change (P1's compiler setting, P3/P4's
   `ECO_RUN_TIER_PROFILE`) is made only on the user's ruling after the measurement record (Goal 5).
   Confirm that a passing record is presented, not acted on.
7. **P1's JIT self-compile row** needs a compiler MLIR built with `lss-dispatch` on, i.e. a compiler
   self-build (P1.5). Go for that run when P1.5 is reached, or accept P1's JIT bar on Bench only?

---

## UNVERIFIED

- That no upstream MLIR conversion puts `!prof` on translated terminators (A.5; P0.1 checks).
- How list `case`s on hot paths are lowered (D.14).
- How `symgraph::EdgeKind` classifies a function address passed to a call (B.8; P1.3).
- That `defineAbsolute` after links began is sound on JITLink and RuntimeDyld (C.9; P2.1).
- That RS4GC keeps or strips custom metadata on terminators and loads (Design 2 avoids relying on it).
- That every `__eco_evaldesc_*` has exactly one run-time address in AOT executables (E.18; P0.5);
  the JIT case follows from verified extraction code but is not run-checked either.
- That the data unit's link result exposes its `__eco_evaldesc_*` symbol addresses on both linkers
  without an ORC lookup (Design 5; P2.4, with a thread-0 lookup fallback).
- How `__eco_sat_begin` is declared (GC-leaf, `checkMarkerDecls`), the model for `__eco_sat_arms`
  (Design 8; P1.3).
- That HotSpot C2 inlines eco's JVM closure calls at hot sites (Non-goals; not measured).
- That the four branch classes give stable keys across identical runs (Design 5; bar K1 measures).
- That a call-site string attribute on `__eco_sat_begin` survives translation, cloning for loop
  entries and the backend up to `expandSatMarkers` (Design 8; P4.4's tests show it; LLVM keeps
  call-site attributes through `CloneFunction`, which is LLVM behaviour, not eco code).
- The compiler setting mechanism after `plans/remove-default-off-lss-flags.md` (Design 11).
- That LLVM's MachineFunctionSplitter / HotColdSplitting need a profile summary (L1), and JITLink's
  handling of split sections.
- That translation of LLVM dialect to LLVM IR is 1:1 for terminators (Design 7 avoids relying on it).
- The number of descriptors in the compiler (Design 5's table cost), words per unit and the arena
  size (P0.1).
- Every literature figure (2-8 % for branch hints, 2.07 x `-O0`/`-O2` aside, .NET and V8 numbers,
  C2's 90 % receiver threshold): estimates from `design_docs/jit-literature-review.md`, not eco facts.
- That CGEN_072's text needs no change for arms.

---

## Adversarial review (2026-12-20)

An independent review raised 26 findings. Each one was checked against the code before the plan was
changed. **All 26 hold, and all are fixed.** Some fixes differ from what the reviewer proposed;
those are noted.

| # | finding | outcome |
|---|---|---|
| 1 | Feedback arms added before the swap transforms would change CGEN_110 site digests: the loop plan text counts instructions and live-in instruction indices | **Fixed.** Verified at `EcoLoopSwap.cpp:426-450`. Feedback arms are now a call-site string attribute on the existing `__eco_sat_begin` call, so no instruction is added. The static marker is in the frozen module, so both tiers have it. `SiteDigestsUnchanged` now covers arms too (Design 8, 12). |
| 2 | `+misses` was not keyed: its tier-1 objects would share keys with normal ones | **Fixed by removal.** `+misses` is gone. Phase changes are measured from a no-tier whole-run tier-0 dump instead (Design 10). |
| 3 | Profiling at a base level above 0 would count after partition opt has rewritten the terminators | **Fixed.** Verified: swap sites follow the same rule (`EcoLazyEngine.cpp:441-444`). Only units at base level 0 record (Design 2, CGEN_112). |
| 4 | Fine buckets make keys unstable between runs, and `tier-warm` is vacuous for this | **Fixed.** Verified at `run_cache_test.py:343-345`: the test checks only keys stored before the run. Changes: four coarse branch classes; new bar K1 with a `tier-warm-rate` count; new test `FeedbackKeyStable`. Hysteresis is left to plan 02 because it needs a previous run. |
| 5 | Sync/half legs tier with almost no samples, so weights and arms would never apply and the legs pass vacuously | **Fixed.** Added `ECO_RUN_TIER_TEST_PROFILE_MIN` (0 means apply everything). The legs must show non-zero `weighted`/`arms`. Added a real-count drain leg (Correctness acceptance 3). |
| 6 | The prepass strips `alwaysinline` only from `$cap`, and the mark inlines into every caller | **Fixed.** Verified at `EcoBackend.cpp:5363-5371`. Arms are now inlined call by call with `InlineFunction` (`inlineArmCalls`). No attribute is set (Design 9). |
| 7 | Arm declarations made by hand would miss the owner's `eco-cap-*` attributes, GC-leaf stamp and visibility | **Fixed.** Verified at `EcoSplit.h:47-53` and `EcoSplit.cpp:635-653`. Every arm's entry and descriptor now comes from extraction, at least as role 3 (Design 9). Test `ArmDeclFromExtraction`. |
| 8 | Building the descriptor table with ORC lookups on a tier thread takes the session lock and can force lazy definitions | **Fixed.** The table is now filled on thread 0 from the data unit's link, before `main` (Design 5). Whether the link result exposes the addresses is UNVERIFIED; the fallback is lookups on thread 0. |
| 9 | The side table had no way to reach `expandSatMarkers`; field counts were wrong | **Fixed.** Verified: `expandSatMarkers(Module&)` at `:2175`. Added `LazyUnitNames::profilePoints`; counts are now 5 -> 7. `EcoBackendJob` stays at 18 (Design 2, 6). |
| 10 | A 64 MiB arena does not fit small slabs | **Fixed.** Verified: `ECO_RUN_CODE_SLAB_MB` accepts 1-2048 (`CodeSlab.cpp:52-60`), and `large_constant.mlir` runs a 1 MiB slab. The arena is now `min(64 MiB, slab/16)`; profiling is off if it cannot fit. Test `SmallSlab` (Design 3). |
| 11 | P1 scope needs a recorded ruling; switch-ons were self-decided; OQ1 said "decided here"; Q4/Q5 must come before P0 | **Fixed.** Recorded as U16 (Goal 5; tiering index Part 9). Every switch-on now waits for a user ruling (P1.6, P3.5, P4.6, keep rules, OQ6). OQ1 is now a recommendation. Q4 and Q5 are marked "before P0". |
| 12 | P1's JIT self-compile row needs a compiler MLIR built with the setting on, i.e. a self-build | **Fixed.** P1.5 now states this. That run waits for the user's go, and the row stays "owed" until then. The fixed-point check needs no change because both stages use the same settings; the record confirms it. New OQ7. |
| 13 | Arms marker and reachability: dead symbols kept alive, marker left behind when its bracket is dropped, no marker registration, how to resolve the entry | **Fixed.** Verified: the drop paths at `EcoBackend.cpp:2206-2232`, the serial pre-pass at `EcoToLLVMClosures.cpp:1387-1390, 1690-1700`, and `checkMarkerDecls` at `:4333`. The marker is erased on every drop path and registered. Its operands are weak for `EcoReachability`, with a fix-up that prunes dead arms. Each entry is read from the descriptor initializer's slot N (Design 8, P1.3, P1.4 tests). |
| 14 | Noise rule R-H was not applied to each bar | **Fixed.** Added an "Inconclusive (R-H)" rule that covers every bar (Acceptance). |
| 15 | Wrong citations: E.18 mechanism, `expandGetTagMarkers` line, CGEN_106 field count, where U14 is recorded | **Fixed.** E.18 now cites `externalizeAllLocals` (`EcoBackend.cpp:5737-5746`) plus role 3 (`EcoSplit.cpp:646-651`). The tag line is `:5498`. CGEN_106 has 6 fields, checked with awk. U14 is noted as recorded only in plan 12 (it has since been added to the tiering index Part 9). |
| 16 | The hash was called BLAKE3; it should match the swap digest and cover more of the function | **Fixed.** Verified that `digestOf` uses xxh3_64 with 16 hex digits (`EcoLoopSwap.cpp:479-481`). The hash now covers the type, instruction count and opcodes, and only points before the cap (Design 1). |
| 17 | `generic` also counts closures whose `sat[N]` is null | **Fixed.** Verified at `EcoBackend.cpp:2315-2326`. The definition is restated (Design 2). |
| 18 | Sat entries stop at stage arity 16, not 20 | **Fixed.** Verified at `EcoToLLVMClosures.cpp:1532, 1574` (Design 8). |
| 19 | `kStaticArmsMax` also applies at JIT tier 0 and at under-sampled tier-1 sites | **Fixed** (Design 8). |
| 20 | Without entry counts, inlining copies `!prof` rather than scaling it | **Fixed** (Design 1). This is LLVM behaviour, not eco code. |
| 21 | A per-unit reservation precedent exists: `siteBase_` | **Fixed.** Cited at `EcoLazyEngine.cpp:452-460` and `:1257-1258` for the fallback (Design 3). |
| 22 | Pinned units are excluded by engine eligibility, not by `lowerUnitModule` | **Fixed.** Verified at `EcoUnitLowering.cpp:333-339`; the plan now says which layer refuses what (Design 2). |
| 23 | Facts section order: the decoder takes any extra line as `swap`, and `swap-sites` only after it | **Fixed.** Verified at `EcoUnitDigest.cpp:93-97, 196-230`. `profile` goes last. The decoder reads optional sections by name in a fixed order, with three new tests (Design 4). |
| 24 | `t0-hash.sh`/`aot-hash.sh` and `/home/dev/ecorun-keep` are not present here | **Fixed.** Verified absent on 2026-12-20. P0 regenerates them as step 02 describes and keeps copies in `benchmarks/` (F.21, Depends table). |
| 25 | Read list and removal lists were incomplete | **Fixed.** The read list adds CGEN_083, HEAP_020/034/035/082 and SYS_003. The removal lists add the new files, CMake entries, the tsan arm, script and cache cases, the facts section, refusals, the env var, `inlineArmCalls`, the reachability rule and the marker registration. |
| 26 | HotSpot devirtualisation of eco closures was stated as fact | **Fixed.** Now marked UNVERIFIED (Non-goals, UNVERIFIED list). |

**Coordinator cross-plan note (same day), applied:** plan 02 (then step 14) is not a dependency in
either direction (Non-goals, Design 5 and 10, L6, Risks, "Applied to the tiering index"); names kept as ruled; U16 / U15
numbering; the measurement rules now follow the user's standing rule (one measurement against a
recorded baseline, no A/B reruns, every result names the machine), which replaced the earlier
"deciding bars twice, A B B A".

**No finding was rejected.** New open questions from the review: OQ6 (switch-on only on ruling) and
OQ7 (P1's JIT self-compile build).

---

## Applied to the tiering index (2026-12-20)

The coordinator applied what this plan asked of `plans/eco-run-tiering.md` (then as step 13):

- **3.7 reserved ids:** CGEN_112 `JitUnitProfile`, CGEN_113 `GuardedDirectCalls`, owner jit-runtime-opt
  01 (also listed in the series index, `plans/jit-runtime-opt.md`).
- **Part 1 Non-goals:** the AOT note: under U16, P1 (static lambda-set dispatch) changes AOT output
  behind its own setting, default off; switching it on needs a later ruling.
- **Part 9:** ruling **U16** (2026-12-20): lambda-set dispatch (P1) is in scope of this plan, as the
  static source of the one guarded-direct-call lowering whose other source is tier-0 target feedback;
  JVM out of scope. U16 settles scope only: every default switch-on of this plan (P1, P3, P4) needs its
  own later ruling after the measurement. U14 (tiering plan 12's testing cadence, cited in F.22) is
  recorded there too, and U17 records the move to this series.
- **Part 2:** no row for this plan; a "Moved" note (U17) points to the series index, which holds this
  plan's row and the merge order.

**Dependency and merge order** (also in the series index): P0 and P1 may run after tiering step 11,
in parallel with tiering step 12 (P1 touches the compiler, `EcoToLLVMClosures.cpp`,
`expandSatMarkers` and the split's import rule, none of which step 12 edits; UNVERIFIED for step 12's
S1 data-unit slicing, which reads globals: the implementer re-checks). P2-P4 after tiering step 12
lands. Plan 02 (cached profiles) also comes after tiering step 12; plans 01 and 02 land in either
order and neither requires the other: plan 02 may later carry this plan's data (the canonical profile
text, the `feedback` key line) in its per-run profile format and defines the rule when both are on.
The plan that lands second re-reads the files the first changed.

**Names** (per the coordinator's ruling): this plan keeps `ECO_RUN_TIER_TEST_PROFILE`,
`ECO_RUN_TIER_PROFILE`, `test/jit/JitProfileTest.cpp` (suite `JitProfile`), the unit-log file
`profile.csv` and the `run-eco-run-tests` case `tier-profile`; plan 02 uses `ECO_RUN_KEEP_PROFILE`,
`ECO_RUN_TIER_TEST_RUNPROF*`, `test/jit/JitRunProfTest.cpp` (suite `JitRunProf`), `runprof.csv` and the
parity leg `tier-runprof`. Plan 02's invariant id is JITC_007, apart from CGEN_112/113.
