---
status: partial
updated: 2026-12-22
remaining: "U20 (2026-12-21) applied: P3 removed, P4 on by default (ECO_RUN_TIER_PROFILE=off|on, run-only). U21 (2026-12-21) applied as P6: warm-run tier stall fixed (lookups before the tier facts, parked misses; manifest v2 feedback-digest lookup fallback). Gates on the user's go (2026-12-21/22, this machine): bootstrap passed; `full` passed after a test-harness fix (11 JitProfile cases that run a program on a heap moved to the isolated suite JitProfileRun, HEAP_007: the whole suite had left the parent with a live heap; whole unit binary 4041/4041) except run-eco-run-tests 168/170 (the 2 gdb cases crash-parked-listed(-tier), since removed by the user's ruling of 2026-12-22); run-max-smoke passed alone; run-jit-run-e2e-tier 1726/1735, the same 9 parity failures in every leg, all unmasked nondeterministic output (temp paths, ports, timings, backtrace addresses, a port mask hitting a line number), not this series; the user's ruling of 2026-12-22 removed parity checking (plans/eco-run-jit-10-parity-gate.md, \"Ruling 2026-12-22\"), so the tier legs now judge each program by its own checks. Not done: P3.5 (f) hysteresis (moot for branches), the phase-change record (Design 10), FeedbackKeyStable for sites, naming the form in the load's tier line (Design 11)."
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
   Part 2 rule, kept by this series: steps land with tiering behaviour unchanged). A part's switch-on sub-step (P1.6, P3.6, P4.6) only **prepares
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

**Branches: spanning-tree edge counts (Design 2a).** Superseded on 2026-12-20, after P0: the first
form counted every edge directly (a conditional `br`: `i = zext(not c)` and one increment of word
`base + i`; a `switch`: one word per distinct successor, split edges where needed), one increment per
executed conditional terminator. P0.2 measured that form at **+11.5 %** on jit-core at `-O0`, above the
10 % early bar, so P3 may be built only with L5. L5 is Design 2a: count only the edges off a
maximum-weight spanning tree of each owned function's translated CFG, and recover the rest by flow
conservation at tier-up. The earlier objection to a spanning tree ("deriving translated-edge counts from
a post-expansion tree needs the mapping in both directions") does not apply to 2a. Its tree, its
graph and its solve all live on the translated CFG at the numbering point (Design 1). Only the
increments are placed after RS4GC, and each one is placed so that it runs once for each traversal of
its translated edge.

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

### 2a. Counter placement: a maximum-weight spanning tree (L5; planned 2026-12-20, built in P2)

This is the method of Knuth (1973) and Ball and Larus (1994). LLVM's `PGOInstrumentation` does the
same with `CFGMST` (`/opt/llvm-mlir/include/llvm/Transforms/Instrumentation/CFGMST.h`, verified).
eco's version is its own, about 100 lines in `runtime/src/codegen/EcoProfile.cpp`. It does not use
`CFGMST` because that runs on the instrumented function and uses BPI/BFI weights. eco needs a tree
that is a pure function of the translated CFG, so that the facts alone (Design 4) fix it for both
the writer and the reader.

- **Graph (per owned function with at least one branch point).** The nodes are the function's
  blocks, in block order, plus one virtual node `v`. The edges come in a fixed order:
  - edge 0 is `v -> entry`;
  - then, block by block, one edge per *distinct* successor in successor order, with a switch's
    default first. Case values that share a destination share its edge;
  - a block with no successor (`ret`, `unreachable`) gets one edge `block -> v`.

  A **branch point** is a block with 2 or more distinct successors. Its ordinal counts the branch
  points in block order (Design 1's ordinal). This LLVM's terminators are `CondBrInst`,
  `UncondBrInst`, `SwitchInst`, `ReturnInst` and `UnreachableInst` (P0's finding). A function with
  any other terminator (`invoke`, `indirectbr`, `callbr`, `resume`) is not numbered and is counted
  as `skipped` in the layout. That number was 0 over all 6,651 Bench units and 74,802 compiler units
  that may tier (`eco-native-lower-check --hot-all --profile`, P2).
- **Static weights.** `w(e) = 840 * 8^min(d, 6) / k`, where:
  - `d` is the source block's cycle depth (`CycleInfo`, the analysis BPI takes in this LLVM);
  - `k` is the source's number of distinct successors (840 = lcm(1..8), so the division is exact
    for the common k);
  - the weight is doubled when counting the edge would need a block of its own (Placement, below),
    so such edges go on the tree when they can.

  `v -> entry` weighs `UINT64_MAX`: it is always on the tree, so no function pays an entry
  increment that it does not need. The weights use loop depth and not BPI's guesses: they are
  cheap, deterministic, and need no analysis that `-O0` would not run.
- **Tree.** Kruskal over the edges by descending weight, ties in edge order (a stable sort), with a
  union-find over the blocks plus `v`. The edges **not** on the tree are **counted**: E - N of them
  for N blocks (the cyclomatic number). Their words are numbered in function order, then edge order,
  from the unit's word 0. A self-loop is never on a tree, so it is always counted.
- **Placement (after RS4GC, `addProfileCounters`).** For a counted edge `s -> d`:
  - if `s` has one distinct successor, or the edge is `s -> v`: the increment goes at the head of
    `s` (after the allocas in the entry block);
  - otherwise, if `d`'s only predecessor is `s`: at the head of `d`;
  - otherwise in a new block `eco.prof.edge` on that edge, with `d`'s PHIs and every case value of
    `s` that targets `d` redirected to it.

  The increment is a plain load/add/store with no call and no safepoint (CGEN_108's argument).
  Blocks and terminators are found again through the `WeakVH` side table that `numberProfileSites`
  fills (`ProfilePoints`). The successor index is resolved on the terminator at instrumentation
  time. The backend's marker expansions only split a translated block internally: each translated
  edge stays one edge from the block that holds `s`'s terminator to `d`'s head block.
  `JitProfile/FlowRecoversEdges` shows this: after a run, every node conserves flow exactly. If a
  handle is null, or a terminator's successor count changed, the function is **lost**. Its words
  stay at zero and it gets no weights.
- **Branch-free (`zext`) placement is rejected for this form.** It counts once per branch execution,
  which is exactly the cost the tree is meant to avoid.
- **Cost bound (why the saving is modest).** Every `entry -> ... -> exit -> v -> entry` cycle and
  every loop cycle contains at least one counted edge. So a function with a branch point pays at
  least one increment per call and per loop iteration. A function with exactly one branch on every
  path pays what direct counting paid. The tree saves only on paths that cross several branch points
  where the static weights guess the hot side. fib is an example that cannot improve.
  `JitProfile/FlowRecoversEdges` checks the saving on its fixture: `pick` takes fewer increments
  than its 2,000 branch executions. H3' measures the real effect.
- **Solving at tier-up (`solveProfileFlow`, `runtime/src/jit/EcoUnitProfile.cpp`).** Repeatedly take
  a node with exactly one unknown incident edge (self-loops are left out; they are counted and
  cancel) and set that edge from conservation (in = out) at the node. The solve uses only the
  layout and the words, no IR. A value that would be negative is clamped to 0, and an edge left
  unknown (impossible for a valid layout) is reported. Either way the function is **inconsistent**
  and gets no weights (`profile.csv`, `inconsistent`).
- **When flow is not conserved.**
  - **Frames in flight at the snapshot.** A frame has entered but not left, so `v` is off by the
    number of live frames. This is small next to the 64-sample minimum; at worst a clamp, and then
    the function is inconsistent.
  - **Exceptions through JIT frames.** `Elm_Kernel_Bytes_decode` (`elm-kernel/src/bytes/BytesExports.cpp:453-468`)
    catches `Elm::BytesDecodeFailure`, which is thrown by a failing read
    (`throw Elm::BytesDecodeFailure{}`, `:500`). The throw unwinds compiled Elm decoder frames, whose
    exits are never counted. This acts like a permanent in-flight frame per failed decode, with the
    same consequence.
  - **noreturn calls.** `eco_crash` (`runtime/src/allocator/RuntimeExports.cpp:3257`),
    `eco_terminate_process` (`:3307`) and `eco_primitive_box_forbidden` (`:1615`) end the process, so
    no snapshot is ever read after them. Their `unreachable` block's edge to `v` is simply never
    taken.
  - **longjmp.** There is no `setjmp`/`longjmp` in `runtime/src`, `elm-kernel/src` or `eco-kernel`
    (grep, 2026-12-20).
- **Lazy loop-swap sites (CGEN_110).** A transfer happens only after `publishHot` (HEAP_108). The
  tier job reads the block earlier, before stage 1 (Design 5), so no transfer perturbs a count that
  is read. A swap redirect keeps the latch terminator and its successor indices, and placement
  resolves successor i on that terminator, so the latch's edge words still count. It is UNVERIFIED that the eager
  `Sites` rewrite (the `on` swap mode) keeps every translated edge. No test profiles with it; a
  broken edge would show as `lost` or `inconsistent`, never as wrong weights. Swap sites are never
  profile points.
- **Site feedback (P4).** Call-site words are a value profile (which descriptor), not a flow, so they
  stay direct and are not part of the graph. 2a changes only the branch form.
- **Identity (Design 1).** The hash now covers the **whole** CFG, not only the numbered points,
  because the tree depends on every edge. It covers the name, the type, the block and instruction
  counts, and per block its opcodes, its successor indices and its switch case values. Equal hashes
  mean equal graphs, and so equal trees and words in both tiers. P2 verified equal layouts for every
  unit that may tier: Bench, 6,651 units; the compiler, 74,802 units; `differ 0`.
- **Keys (Design 6).** There is no new key line: `profiling=branches` names the one placement this
  build has. A placement change is a code change, so the build id in the cache key covers it
  (`eco-run/cache-build-id`).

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

`LoweredUnit::profile` (`ProfileLayout`, `runtime/src/codegen/EcoProfileLayout.h`, LLVM-free).
Per numbered function: the member index, the CFG hash, the block count, the lost flag, and the whole
edge list of Design 2a, with each counted edge's word. The tree is then the uncounted edges, so the
reader can solve the flow from the facts alone. The layout also holds the unit's word count and the
number of functions skipped. The text is `words <w> skipped <s>`, then per function
`f <member> <hash> <blocks> <0|1>` and `e <src>-<dst>[@word] ...` (`v` for the virtual node). Site
points are added by P4. Carried in an optional facts section `profile`, so entries of requests without the form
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
the tier thread reads the unit's block with relaxed 8-byte loads. **Changed by P3.5 (Design 5a (e)):**
the monitor thread reads the block in the poll that finds the unit hot, before `requestTierUp`; the
tier job (or a loop entry's job) reads it only when that read did not happen. The mutator may still be running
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

- **Changed by P3.5 (Design 5a):** three classes with one edge, `likely` above 90 %, `cold` below
  10 % (a never-taken successor included; `never` is no longer produced), `even` between, and a
  flow deficit within a small slack no longer makes a function inconsistent. The P3 text below is
  kept for the record;
- (P3) branch successor i with share p_i goes into one of **four coarse classes**: `never` (count 0),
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

### 5a. Feedback key stability (P3.5; planned 2026-12-20 after P3's K1 row, on the user's request)

**The problem P3 measured.** On the warm self-compile, 132 of 1,426 units with feedback (9.3 %) got a
different `feedback=` key than in the fill run of the same program, so K1 fell from 98.4 % (off) to
92.9 % and warm tier-1 lowering rose from 0.76 s to 5.49 s. Two suspected causes:

- **The snapshot point is not deterministic.** The block is read in the tier job (`readProfile`,
  before stage 1), after the monitor's poll (every `kTierMonitorPeriod`, 10 ms) has seen the unit's
  counter at or above `kTierHotCalls` and after the tier queue reached the unit. The queue's delay
  differs between a fill run (every tier job lowers) and a warm run (most jobs are cache hits), so
  the same unit is read at different points of the program's progress.
- **The quantisation has fragile edges:** `never` against `cold` (a count of 0 against 1), the
  64-sample minimum (a point just below it has no weight), and the 2 % and 90 % class edges.

**Method (data first).** A test-host dump under the unit log, `<prefix>.feedback.txt`, holds for each
unit whose block was read: the unit's counter word at the snapshot (entries plus loop iterations),
the monitor's verdict time and the snapshot time, the layout, the raw words, the canonical text and
its digest. One fill and one warm self-compile with `branches` (diagnostic, not timed rows) give two
snapshots per unit. Every changed text is classified by cause. An offline replay tool
(`/tmp/ecorun/jit-opt/01/p35/replay.py`, scratch) applies candidate rules to the recorded words and
predicts, per candidate, the share of units whose text is equal in both runs, and what the
candidate loses against P3's quantisation (weighted terminators and units dropped or blurred).

**Candidates.**

- (a) `never` merged into `cold` (or `never` only below an absolute small count);
- (b) a softer or different minimum-samples rule;
- (c) other or fewer class edges (e.g. rare < 5 %, likely > 95 %, or three classes);
- (d) a snapshot normalisation, if the data shows that timing drives the flips;
- (e) **a deterministic snapshot point**: the monitor thread reads the block in the same poll that
  gives the unit its verdict, before `requestTierUp`, instead of the tier job reading it after the
  queue. The remaining jitter is one monitor period of execution, not the queue's delay; the
  counter word at the snapshot measures it;
- (f) **cache-assisted hysteresis**: on an exact-key miss, reuse feedback stored for the same unit by
  an earlier run when the current shares fit its classes within a band. The object stays exactly
  f(key) (JITC_001 holds), but an earlier run's profile steers the choice, which touches U15's
  narrowed non-goal ("profile-guided code from an earlier run"). Built only if (a)-(e) leave K1
  clearly below the off rate, default off behind its own test switch, and flagged for the user's
  ruling.

The rule chosen is recorded in "As built: P3.5" with the data that chose it. Everything stays off by
default (U18); with profiling off, objects are byte-identical to P3. **For P4:** the site part of the
canonical text follows the same stability rules (its arm-share edge and its sample minimum are the
same kind of edge).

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
- **P2.2** `numberProfileSites`, the CFG hash and the spanning tree of Design 2a (the graph, the static
  weights, Kruskal, the words). Tests: `JitProfile/SpanningTree` (counted edges = E - N, the entry
  edge never counted, words in edge order), `JitProfile/SolveInconsistent`, on the `test/codegen` pipeline fixtures and
  the synthetic program, tier-0 and tier-1 extraction of every unit give equal hashes and ordinals
  (`JitProfile/HashesEqualAcrossTiers`, over Bench and HttpEcho units through
  `eco-native-lower-check --hot-all --profile`); a deliberately changed function gives a different
  hash.
- **P2.3** `ProfileArena`, the sink, the per-unit symbol in `linkAndPublish`, the `profile` facts
  section, the foreign-symbol refusal, and `addProfileCounters` with 2a's placement (P2 builds the
  branch increments as the placement form, behind the test-host switch, so H3' can be measured
  before P3). Tests: `JitProfile/FlowRecoversEdges` (exact counts recovered from the words of a
  run), `ObjectNamesItsBlock`. Tests: `JitProfile/Arena` (page states after `Packed` and
  `FreshPages` links: read-write, never code; exhaustion goes to the sink), `ForeignProfileRefused`,
  `CacheHitKeepsLayout`.
- **P2.4** The snapshot, quantisation and canonical text; the descriptor name table. Tests:
  `JitProfile/Quantise` (exact texts for fixed count vectors; thresholds; zero arms weight 1),
  `DescriptorNames`.
- **P2.5** Unit log (`tier_profile=`, `profile.csv`, `objects.csv` row), `eco-native-lower-check
  --profile` (dumps layouts), test host variable. `benchmarks/eco-run-r14-selftest.py` gains a log
  with the new pair.

### P3. Branch hints (built 2026-12-20, code removed by user ruling U20 on 2026-12-21; see As built, U20)

- **P3.0** Gate: H3' (below) as measured at the end of P2. If it is above 10 %, P3 stops and that
  is recorded.
- **P3.1** Tests first (`test/jit/JitProfileTest.cpp`, suite `JitProfile`): `BranchCountsExact` (a
  fixture with a known 3:1 branch and a 4-way switch, k calls: the flow-solved edge counts of Design
  2a, P2's `FlowRecoversEdges` extended to the tier-1 read); `NoCallNoSafepoint`
  (counted and uncounted lowerings give equal `gcReport`; no new call instruction);
  `UnprofiledObjectUnchanged`; `SwapSitesKeepCounts` (a loop unit with lazy sites: the latch's words
  count).
- **P3.2** The spanning-tree increments exist since P2 (Design 2a). P3 adds the remaining
  `JitProfile` cases on them, including `SwapSitesKeepCounts` with lazy sites.
- **P3.3** `applyUnitFeedback` for weights. Tests: `WeightsOnTier1` (the tier-1 module's translated
  terminators carry the quantised weights, read back from the object's IR dump); `HashMismatchNoWeights`;
  `LoopEntryInheritsWeights`; `SiteDigestsUnchanged` (lazy site digests with and without feedback);
  `JitTierCache/FeedbackKeysApart` (two quantised profiles, two keys; equal profiles, one key).
- **P3.4** Legs (Gates) and measurement (Acceptance H1-H3).
- **P3.6** Record for the user's switch-on ruling, or drop. (Numbered P3.5 until 2026-12-20; P3.5 is
  now the step below.)

### P3.5. Feedback key stability (Design 5a; between P3 and P4, user request 2026-12-20; its branch parts removed by U20)

- **P3.5.1** Diagnose. Test-host dump `<prefix>.feedback.txt` under `ECO_RUN_UNIT_LOG` (per read
  unit: counter word, verdict and snapshot times, layout, words, text, digest). One fill and one
  warm self-compile with `branches` (`hello.py --workload self --arms warm`, diagnostic). Classify
  every changed text: never/cold flip, minimum-samples crossing, 2 %/90 % edge crossing,
  all-even/weighted, inconsistent or lost toggles, layout or hash change, other. Report the shares.
- **P3.5.2** Replay candidates (a)-(e) offline over the recorded words; estimate (e) from the counter
  words at the snapshot. Per candidate: predicted stability and information lost against P3.
- **P3.5.3** Build the best combination, tests first: `JitProfile/Quantise` texts updated; a jitter
  test (two snapshots of one fixture at different counts give one text);
  `JitTierCache/FeedbackKeyStable` (Design 6). Default off (U18). Identity with profiling off
  re-checked with P3's commands. (f) only under Design 5a's condition.
- **P3.5.4** Measure once: fill and warm self-compile with `branches` on the new binary (label
  `p35-branches`) against P3's rows: K1, warm tier-1 lowering, warm wall and CPU, weighted units and
  terminators.
- **P3.5.5** As built, `remaining:`, results.md; P3's suites once at the end.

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
  `JitTierCache/FeedbackKeyStable` (Design 6; written in P3.5 for branches, extended to sites); `ArmDeclFromExtraction` (an arm whose bodies are too
  large to import: its entry and descriptor are role-3 declarations with the owner's `eco-cap-*`
  attributes; the split's fact check passes). Phase-change record: the no-tier whole-run dump
  (Design 10).
- **P4.5** Legs and measurement (Acceptance G1-G3).
- **P4.6** Record for the user's switch-on ruling, or drop (P3 and P4 share `ECO_RUN_TIER_PROFILE`; its values at switch-on are
  `off|on` meaning the kept parts). **Done by U20 (2026-12-21):** P4 is on by default in `eco-run`,
  `ECO_RUN_TIER_PROFILE=off|on` (run-only), P3 removed (As built, U20).

### P5. Invariants, documentation, As built

CGEN_112, CGEN_113 and the amendments (below); `closures-and-calls.md` (arms; feedback),
`design_docs/theory/backend/native-drivers.md` (tier-1 inputs gain the profile); `docs/eco-run.md`
and `docs/options.md` only for parts switched on; this file's "As built"; its row in the series index
(`plans/jit-runtime-opt.md`).

### P6. Warm-run tier stall (U21; added 2026-12-21 on user ruling U21)

U20's Hello warm row tiered up nothing. The fix has two parts, both approved by the user ("Lets
do this"):

1. **Scheduler.** A tier job that misses the cache while the module is still loading must not
   hold a tier thread. Park it, so the thread takes the next job (hits publish at once), and
   queue parked jobs again once the module is there. The exit and stop paths stay correct: tiering
   12's A5 rule holds (no compile thread may still wait on a held module load when the scheduler
   joins). Parked jobs are dropped or finished at the exit, and the sync and drain test modes
   keep working.
2. **Lookup fallback.** Objects stay keyed by exactly the feedback that built them; only the
   lookup falls back. Each unit records the feedback digest of its last tier-1 object, in a
   record written in the default configuration. On a later run's tier-1 miss, the job looks up
   the key built with the recorded digest and publishes a hit (safe by CGEN_113). The record has
   a bounded size. Fallback hits are reported in the unit log, the `--verbose` exit lines and
   `profile.csv`. A test host can switch the fallback off. An optional plausibility check (arm
   targets seen in this run's site table) is built only if cheap.

Method: expose each bug as a failing test first, add TSan coverage of parking, and keep identity
(AOT unchanged; with the fallback off and nothing parked, tier objects equal the pre-U21 binary's).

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
| `JitProfile/WeightsOnTier1`, `HashMismatchNoWeights`, `LoopEntryInheritsWeights`, `SiteDigestsUnchanged`, `WeightsChangeCode` (added after P3) | P3.3 |
| `JitTierCache/FeedbackKeysApart` | P3.3 |
| `JitProfile/SiteFeedbackExact`, `GenericCountedSeparately`, `ArmImportCopies`, `ArmFromAnotherUnit`, `ArmsInObservedOrder`, `NeverSeenStaticArmDropped`, `ArmOutsideStaticSet`, `MissTakesFastEdge` (as built: `SiteArmsRule`, `QuantiseSiteJitter`, `SiteFactsRoundTrip`, `ArmsRunEqual`, `ArmDeclFromExtraction`, `ArmsAddNoInstruction` added; the two static-set tests N/A without P1) | P4 |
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
- **H3'** (added 2026-12-20 with L5, measured at the end of P2): H3 with the spanning-tree
  placement of Design 2a. Untiered `-O0` jit-core geomean with `ECO_RUN_TIER_TEST_PROFILE=branches`
  against off, same binary, must be at most **5 %** slower. Above **10 %**: P3 stops and that is
  recorded. From 5 % to 10 %: recorded, and the user decides whether P3 goes on.
- **Inconclusive (R-H):** a bar whose threshold is below 2 x the recorded spread for that metric on
  that machine (Measurement rules) is **inconclusive**, not passed or failed; the record says so and the
  user decides (re-measure on a quieter machine, or drop). This applies to every bar below (H1-H3,
  G1-G3, S1-S2, K1).
- **Keep rule:** H1 and H2 pass: keep, and record for the user's switch-on ruling (P3.6). H1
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
| quantised keys still differ run to run | K1 (`tier-warm-rate`) | fewer classes (e.g. weight only `never`/`likely`), or a later extension through plan 02; measured, not guessed. **P3.5 applied** one class edge, a deficit slack and the snapshot at the verdict: K1 92.9 % -> 97.2 % (off 98.4 %); hysteresis (Design 5a (f)) waits for the user |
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
- **L5** Spanning-tree placement of edge counters on the translated CFG. **Promoted into this plan on
  2026-12-20** (Design 2a, built in P2, bar H3').
- **L6** A bounded re-tier with back-off, or misses persisted across runs as a later extension
  through plan 02 (Design 10).
- **L7** `_dispatch` for the named members of ⊤-with-members and lower-bound sets (Open question 2).

---

## As built

### P0 (2026-12-20)

Measured with scratch patches only (diffs kept under `/tmp/ecorun/jit-opt/01/p0/`; the 7 touched
files restored, md5 verified, binaries rebuilt). Every figure on one machine: Intel Xeon 6521P, 24
CPUs, 15 GiB RAM, Docker container, LLVM assertions off. Full table, method and deviations:
`benchmarks/jit-runtime-opt-01/p0.md`; baselines (JIT self-compile, the development benchmark, and the
Hello build, the start-up baseline): `benchmarks/jit-runtime-opt-01/results.md`.

Verdicts against "Go / no-go after P0", applied as written (U18):

| part | verdict | key figures |
|---|---|---|
| Branch hints (P3) | **built** | self-compile: 42.4 % of 17.1 e9 conditional-terminator executions at p >= 0.9, 61.6 % not LLVM's static guess (10.9 % strictly against it); jit-core pooled 64.9 % / 69.0 % |
| Counter cost (H3 early) | **> 10 %: P3 only with L5 planned first. L5 is now planned (Design 2a, bar H3') and built in P2; see "P2" below for H3'** | jit-core `-O0` geomean +11.5 % (off-pass spread 0.36 %); self-compile wall +26.6 % (no recorded spread: information only) |
| Guarded inlining (P4) | **built** | AOT self-build: generic calls 5.09 % of Elm-level calls, 74.4 % of them at sites with top target >= 90 % |
| Static dispatch (P1) | **not built** | generic calls at complete 2..4-member sets: 0.0015 % of Elm-level calls in the AOT self-build, 0 on every jit-core workload |

Findings that change the design text:

- **Where `case` branches are.** In translated unit IR, constructor and list `case` reach LLVM as a
  call of `__eco_get_tag_inline` / `__eco_list_node_kind_inline` followed by `icmp` + `br` (2
  alternatives) or a `switch`; the constant/heap `cond_br` of Current state D.14 occurs at 14 static
  points. Get-tag `br`s are 23 % of self-compile executions, list-kind 9 %, get-tag `switch`es 5.5 %.
- **The generic calls are ⊤ and single-member sets**, not 2..4-member ones (self-build: ⊤ 54 %,
  complete 1-member 24 %, unclassified 15 %, set variable 6.5 %). L7 / Open question 2 is where a
  static source would have to look.
- **Words and arena.** Words per unit: median 6, p99 118, max 1,298 (`kTierProfileUnitWordsMax`
  8,192 holds); all units of the self-compile 1.7 MiB; no split edges; no numbered terminator had
  `!prof`; lost handles 0.28 % at `-O0`.
- **P0.5.** 17,114 descriptors in the compiler, one symbol each (AOT by address, JIT by IR).
- **LLVM API.** This LLVM has `CondBrInst` / `UncondBrInst` instead of `BranchInst`, and
  `BranchProbabilityInfo` takes a `CycleInfo`; Design 2's numbering and P3's code must use them.
- **Elm-level calls** (the P0.3 denominator) were not defined; P0 counted generated Elm function
  entries plus kernel calls, before LLVM inlining. P4's bar is re-read with the same definition.

### P2 (2026-12-20): the shared profile infrastructure, with L5's spanning-tree counters

Every figure below is from one machine: Intel Xeon 6521P, 24 CPUs, 15 GiB RAM, Docker container.
The numbers are in `benchmarks/jit-runtime-opt-01/results.md` ("P2"). Test output is under
`/tmp/ecorun/jit-opt/01/build/p2-*.txt`. Nothing is committed.

**Landed.** All of it sits behind the test-host switch `ECO_RUN_TIER_TEST_PROFILE=off|branches`
(and `ECO_RUN_TIER_TEST_PROFILE_MIN=<n>`). Every shipped host leaves `UnitProfiling::None`.

- `runtime/src/codegen/EcoProfileLayout.h` (new, LLVM-free): `ProfileLayout`, `ProfileFunction`,
  `ProfileEdge`, `UnitFeedback`, `kTierProfileUnitWordsMax`.
- `runtime/src/codegen/EcoProfile.{h,cpp}` (new): `numberProfileSites` (Design 1 and 2a: graph, hash,
  weights, Kruskal, words, `ProfilePoints` side table) and `addProfileCounters` (2a's placement).
- `EcoObjectLowering.h`: `UnitProfiling`, `unitProfilingName`, `kUnitProfilePrefix = "__eco_prof."`.
- `EcoUnitLowering.{h,cpp}`:
  - `UnitRequest` gains `profiling` and `feedback` (7 -> 9);
  - `LoweredUnit::profile`;
  - the four refusals (tier-1 profiling, data unit, forms other than branches "not built", tier-0
    feedback);
  - numbering after `finishReachability`;
  - `profileCensus` (numbering only, for tests and the tool).
- `EcoBackend.{h,cpp}`: `LazyUnitNames` gains `profiling` and `profilePoints` (5 -> 7), and
  `addProfileCounters` is called right after `addUnitCounters`.
- `EcoUnitLoweringKey.cpp`: the field counts, plus key lines `profiling=` and `feedback=` written
  only when set.
- `EcoUnitDigest.cpp`: the `profile` facts section, last. Optional sections are read by name in the
  fixed order swap, swap-sites, profile.
- `runtime/src/jit/EcoUnitProfile.{h,cpp}` (new): `ProfileArena` (from the slab, with a sink of
  `kTierProfileUnitWordsMax` words), `profileArenaBytes`, `snapshotProfile`, `solveProfileFlow`,
  `quantiseProfile` (Design 5's classes and canonical text, BLAKE3 digest).
- `EcoLazyEngine.{h,cpp}`:
  - per-unit profiling, fixed in `create` (tiering on, base level 0, eligible units);
  - the arena in `start()` after the counter page. A slab too small for it turns profiling off,
    reported by `profileOff()`;
  - the `__eco_prof.` symbol generator;
  - in `linkAndPublish`, the block allocation (or the sink) and the CGEN_112 refusals
    (`LinkLeftNoTrace`);
  - `lowerHot` reads the block once before stage 1 and keeps the feedback. **The feedback is not
    attached to the request: P3 does that;**
  - unit log: ` tier_profile=branches` in events.csv, an `objects.csv` row `profile,-7,...`, and
    `profile.csv` (one row per unit with a layout, read `tier` or `exit`);
  - accessors for the tests.
- `EcoProgramLoader.{h,cpp}`: `tierProfile`, `tierProfileMin`. `EcoTierTesting.h`: the two
  variables.
- `EcoNativeLowerCheck.cpp`: `--profile`, used with `--hot-unit`/`--hot-all`. It numbers each eligible
  unit on the base and on the tier-1 unit module, writes `profile-<k>.txt`, and fails on a
  difference.

**Tests** (all green, each run once):

- `JitProfile/*`, 13 cases (`test/jit/JitProfileTest.cpp`, new; registered in `test/CMakeLists.txt`,
  `test/main.cpp`, `test/jit/JitTests.hpp`):
  - RefusedRequests, ObjectNamesItsBlock (one more undefined symbol, its own block; equal
    `gcReport` and bodies, so no call and no safepoint);
  - SpanningTree, HashesEqualAcrossTiers, HashChanges (a changed constant keeps the hash; a changed
    opcode or case value changes it);
  - FlowRecoversEdges (exact conservation at every node after a run; the solved branch splits equal
    the fixture's, 250/750 and 4 x 250; `pick` pays fewer than 2,000 increments);
  - Quantise, SolveInconsistent, Arena, SmallSlab (1 MiB slab: profiling off, run fine);
  - ForeignProfileRefused, TierJobReadsProfile, NotProfiledWhenOff (also at base level 1).

  Output: `p2-jitprofile-3.txt`. The first two runs (`-1`, `-2`) found test bugs only: wrong
  expected edge counts, and block ids, which the lowering reorders, so the checks became
  shape-free. A third finding was that in sync mode main's tier-1 object inlines `pick` and `spin`,
  so only main is lowered.
- `eco-unit-digest-test`: 22/22, including ProfilingRequestKey, FeedbackRequestKey,
  ProfileSectionAlone, ProfileAfterSwap and ProfileBeforeSwapRefused. Tier0RequestLinesUnchanged
  and KeyFieldCounts are unchanged and pass.
- `JitTier/TestEnvSelect` extended with the profile variables.
- `eco-native-lower-check --hot-all --profile -O0`: Bench 6,651 units, 2,755 functions, 23,303 words,
  `differ 0`; the compiler 74,802 units, 20,659 functions, 178,006 words, `differ 0`, skipped 0
  (`p2-nlc-{bench,compiler}.txt`).

**Byte identity with every switch off** (Bench `bench.mlir`; binaries before and after P2):

- AOT `eco-boot-native --emit=obj` at `-O0` and `-O2`: equal sha256.
- JIT eager tier-0 objects (`--eager -O0`, 6,656 object rows of `objects.csv`): equal hashes.
- Tiered sync run (`ECO_RUN_TIER_HOT_MS=0 ECO_RUN_TIER_TEST_SYNC=1`, 154 rows, tier-1 included):
  equal hashes.
- Compiler MLIR: no Elm source changed, and p2-off's self-compile output equals the reference
  `c0cdf4d5e4bade12...`.

**End-of-P2 suites** (once each):

- `test --filter Jit`: 230/230.
- `--filter Unit`: 77/77.
- `run-eco-run-cache-test`: 54/54.
- `check-run-cache-env.py` and `check-run-cache-env-test.sh`: green. They are part of `check`;
  `check-run-cache-env` is not a target.
- `jit-tier-tsan`: the target only builds the harness; it was run once, all `ok`, no TSan report.
- `run-eco-run-tests`: 164/167. The 3 failures are gdb cases: crash-compile-thread-speculative,
  crash-parked-listed and crash-parked-listed-tier.
  - Their eco-run lines are right. gdb's inferior `call` fails in this container ("Couldn't write
    extended state status: Bad address"), and in one case gdb lost a thread ("Cannot find
    user-level thread for LWP").
  - The same gdb `call` fails the same way on the pre-P2 binary, so the failures are environmental
    and predate P2. Recorded, not fixed.

**Measurements** (results.md):

- p2-off self-compile: cold 102.68 s, fill 104.46 s, warm 74.96 s, against base-0's 100.28 / 103.42
  / 74.67 s. With one run per arm and no recorded spread, these match within what one run can
  show; objects are byte-identical.
- **H3' passes: +2.2 %** on the jit-core geomean (195.54 -> 199.77 ms; spread 0.49 %), against the
  5 % bar. The worst workloads are binary-trees +10.2 %, ctor-tokens +6.7 % and fib +6.1 %. P3 may
  proceed.

**Deviations from the plan's P2 text:**

- **No `defineAbsolute` after links (P2.1's `DefineAbsoluteAfterLink` is not written).**
  `__eco_prof.<head>` comes from a second absolute-symbol generator (step 12's
  `addAbsoluteGenerator`; ORC takes several per JITDylib). It returns the unit's block address,
  which `linkAndPublish` stores (release, under `profileMutex_`) before the link that names it. This
  stretches the generator contract's "read only what is fixed before the first link": the address
  is fixed before the first link that can ask for it.
- **The hash covers the whole CFG**, not only the numbered points (Design 2a needs it).
- **Branch increments are built in P2**, not P3, so H3' could be measured. They are behind the
  test-host switch.
- **`DescriptorNames` (P2.4) is deferred to P4**, its only consumer. The forms `targets` and `all`
  are refused as not built.
- **`CacheHitKeepsLayout` is not written as an engine test.** The facts round-trip is covered by the
  digest tests.
- **P2.5's `eco-run-r14-selftest.py` log and a jit-tier-tsan `profile` arm are not done.** The
  snapshot's relaxed loads against the mutator's plain stores follow CGEN_108's counter page.
- **`profile.csv` columns.** `matched`, `mismatch`, `sites`, `arms` and `inlined` are written as 0
  until P3/P4 fill them. `inconsistent` and `read` were added.
- **Identity checks cover Bench only, not HttpEcho.** The compiler MLIR is the second program for the
  hash check.

**UNVERIFIED (P2):**

- That every translated edge stays one edge after the eager `Sites` swap rewrite (Design 2a).
- The H3' figure for the self-compile (not measured; P0.2's self-compile row was information only).

### P3 (2026-12-20): branch hints, default off (code removed by U20, 2026-12-21)

**What landed** (profiling still reaches only the test hosts: `eco-run-tiertest` and the
`ECO_RUN_TIER_TESTING` objects, `ECO_RUN_TIER_TEST_PROFILE`, `..._MIN`; the product `eco-run` ignores
them, U18):

- `applyUnitFeedback(llvm::Module &, owned, const UnitFeedback &)` (`runtime/src/codegen/EcoProfile.cpp`).
  It renumbers the tier-1 module with `numberProfileSites` and matches each feedback function by member
  and CFG hash; a missing member, a missing function or an unequal hash is a `mismatch` and gets no
  weights. On a match it walks the function's branch points in block order and calls LLVM's
  `setBranchWeights(..., IsExpected=false)` on each terminator. Weights come from
  `branchClassWeights` (`EcoProfileLayout.h`): never 1, cold 2^10, likely 2^20, and 2^16 shared among
  the `even` successors. Successor slots that reach the same block share its weight, and no weight is
  0. A terminator that already has `!prof` keeps it (`kept`). The result is `ProfileApplied {matched,
  mismatch, weighted, kept}`, which is not part of the facts.
- `lowerUnitModule` applies the feedback right after `finishReachability` / `numberProfileSites` and
  before loop swapping, so loop-entry clones inherit the weights. `LoweredUnit::profileApplied`
  reports the counts. `feedbackCensus` (`EcoUnitLowering.cpp`) is the same path, ending in the
  printed module, for tests.
- Engine (`EcoLazyEngine.cpp`):
  - `lowerHot` and `lowerLoopEntry` read the profile at tier-up (`readProfile(unit, byTier=true)`)
    and put `profileFeedback(unit)` on the request, which gives the `feedback=<digest>` key line
    (P2). The minimum sample count and the quantisation are P2's `quantiseProfile`.
  - `ProfileRecord` gains `byTier`, `tierHit` and `applied`. `profile.csv` now fills `matched` and
    `mismatch`.
  - `profileSummary()` feeds a new verbose line on the test hosts:
    `eco-run: tier: profile <form>: N units profiled (V void), R read at tier-up: F functions, P
    branch points, C classed, L lost, I inconsistent; W units with feedback (H tier-1 cache hits),
    M functions matched, X mismatched, T terminators weighted in U units`.
- **Bug found by the first self-compile attempt, fixed test first.** Cold arm, exit 125:
  `cannot lower or link Mlir_Bytecode_VarInt_encode9Bytes_$_32100: the unit's profile layout has
  words and the object names no block (CGEN_112)`.
  - Cause: the unit's one profiled function lost both of its counted edges at instrumentation, so no
    increment named `__eco_prof.<head>`. The reported layout still had 2 words, and the link check
    (P2) refused the object. A P2 bug: P2 never lowered the whole compiler with the profiling form,
    only numbered it (`--profile`).
  - Test first: `JitProfile/AllLostNamesNoBlock` failed (`p3-alllost-1.txt`), then passed
    (`p3-alllost-2.txt`).
  - Fix: new `settleProfileLayout` (`EcoProfile.cpp`), called by `lowerUnitModule`. It marks lost
    functions, and when the object names no block it reports the layout with 0 words and no counted
    edge, every function lost. `readProfile` counts such a unit's functions as lost and gives no
    feedback.
  - New check: `eco-native-lower-check --profile=lower` lowers every tier-eligible unit's tier-0
    object as a tiering run asks for it (branches, count-loops, lazy sites) and fails a unit whose
    object and layout disagree. On the compiler, `--hot-all --profile=lower`: 74,802 units lowered,
    55 lost functions, 0 unnamed, 36.5 s (`p3-nlc-compiler.txt`).
  - Facts written by the earlier binary for such units (test hosts only, scratch caches) are refused
    at link as before. No facts version bump.

**Tests** (outputs under `/tmp/ecorun/jit-opt/01/build/`):

- `JitProfile` (`test/jit/JitProfileTest.cpp`, new fixture `kSkewFixture`: a 16:1008 branch and an
  `i % 3` switch with a never-taken case):
  - BranchCountsExact, NoCallNoSafepoint (`.llvm_stackmaps` sizes equal), UnprofiledObjectUnchanged,
    SwapSitesKeepCounts (lazy sites);
  - WeightsOnTier1 (`!prof` tuples `1024, 1048576` and `21846, 21846, 21846, 1`),
    HashMismatchNoWeights, LoopEntryInheritsWeights, SiteDigestsUnchanged;
  - CacheHitKeepsLayout (P2's leftover, through an in-memory `UnitObjectCache`), AllLostNamesNoBlock.
- `JitTierCache/FeedbackKeysApart` (`JitTierCacheTest.cpp`). Quantised {990,10}, {995,5} and {980,0}
  give the expected equal and unequal key lines. Two sync engine runs of the same program give equal
  digests and key lines.
- jit-tier-tsan: new arm `profile` (256 arena blocks, relaxed writer, two snapshot readers). Output:
  `ok profile (256 units, 1538 snapshots while writing)`, no TSan report (`p3-suite-tier-tsan-run.txt`).
- `run-eco-run-tests.sh` case `tier-profile`: PASS. `run_cache_test.py` case `profile-keys-apart`:
  PASS ("43 of 43 tier-0 keys apart, 43 tier-1 keys equal across two profiled runs, 21 with feedback,
  21 apart from off").
- `eco-run-r14-selftest.py` case R6 (P2.5's leftover): a log with `tier_profile=branches`, a
  `profile,-7,` objects row and `profile.csv`; ALL OK (`p3-r14-selftest.txt`).

**Suites, once each on the final binaries:**

| suite | result | output |
|---|---|---|
| `test --filter Jit` | 241/241 | `p3-suite-jit.txt` |
| `test --filter Unit` | 77/77 | `p3-suite-unit.txt` |
| `run-eco-unit-digest-test` | 22/22 | `p3-suite-digest.txt` |
| `check-run-cache-env.py`, `check-run-cache-env-test.sh` and `run-eco-run-cache-test` | green; 54/54 | `p3-suite-cache-env.txt` |
| jit-tier-tsan | 11 arms ok, no report | `p3-suite-tier-tsan*.txt` |
| `run-eco-run-tests` | 166/169 | `p3-suite-eco-run-tests.txt` |

In `run-eco-run-tests`, the 3 failures are gdb crash cases: crash-parked-listed,
crash-parked-listed-tier and crash-tier-facts. P2's failing three had crash-compile-thread-speculative
in place of crash-tier-facts; this time crash-compile-thread-speculative passed. In crash-tier-facts
the eco-run line is the expected one, but gdb printed no "Program terminated". This is the same
container gdb behaviour as P2's; profiling is off in these cases. Recorded, not fixed.

**Identity with profiling off** (Bench, P2's commands, final P3 binaries against
`/tmp/ecorun/jit-opt/01/p2/hash-new`, output in `/tmp/ecorun/jit-opt/01/p3/hash-p3-final/`):

- AOT `-O0` and `-O2` objects: equal sha256.
- Eager tier-0 objects: 6,656 rows, equal hashes.
- Sync tiered run: 154 rows, equal hashes.
- The self-compile output equals the reference `c0cdf4d5e4bade12...` in all six rows.

p2-off stays the product baseline: no `p3-off` row was needed.

**Self-compile** (results.md, "P3"):

- Both arms ran on the same `eco-run-tiertest` (sha256 `01626d9b339c95f3...`), because the profile
  switch reaches only the test hosts.
- Wall: `branches` against `off` is -0.3 % cold, -2.0 % fill and +1.7 % warm. Each arm ran once and
  there is no recorded spread for the self-compile, so none of these is decided. The warm +1.7 % is
  above H2's 1 %. An earlier `off` row on the pre-fix binary (identical off-path objects) differed
  from this one by 0.4 % cold, 1.7 % fill and 0.2 % warm. It is information only, not a spread.
- Feedback applied: about 1,430 units per run (9,115 / 9,077 terminators weighted), 0 mismatched,
  7 functions lost, 13 / 15 / 10 inconsistent.
- K1 (`tier-warm-rate`, warm row tier-1 cache hits over tier-ups): 92.9 % with `branches`
  (2267/2441) against 98.4 % off (2396/2434). Of the 1,426 units with feedback on the warm row,
  1,294 hit and 132 were lowered again (9.3 % of keys flipped between fill and warm). Warm tier-1
  lowering went from 0.76 s to 5.49 s and warm CPU from 135.2 s to 142.8 s (+5.7 %).
- The keep/drop judgement (H1, H2, K1) waits for the evaluation round.

**Deviations from the plan's P3 text:**

- `applyUnitFeedback` takes the module, the owned names and the feedback. It renumbers the tier-1
  module instead of using a side table.
- WeightsOnTier1 and LoopEntryInheritsWeights read the IR through `feedbackCensus`, not through an
  object IR dump.
- FeedbackKeysApart checks key lines and digests directly, not through a cache.
- The verbose summary line, `byTier`, `--profile=lower` and AllLostNamesNoBlock are additions.
- `matched` and `mismatch` are unknown on a tier-1 cache hit, so the summary counts hits separately.
- CGEN_112's invariant rows are still owed, in P5.

**UNVERIFIED (P3):**

- H1: jit-core held-out, steady state, `branches` against `off`. Not measured; owed in the evaluation
  round.
- Whether the warm +1.7 % and the K1 drop are real: one run per arm, and no spread recorded for the
  self-compile.
- ~~Whether LLVM's `-O2` pipeline uses the weights as intended (block placement): only their presence
  on the tier-1 IR is tested.~~ Checked 2026-12-20, see below.

**Do the weights change `-O2` code? Yes (checked 2026-12-20, after P3).** New test
`JitProfile/WeightsChangeCode` (`test/jit/JitProfileTest.cpp`). It lowers the tier-1 unit of the
fixture's `skew` twice with `lowerUnitModule` at the tier level, once without and once with its
feedback (the branch is 16 : 1008, so `cold` : `likely`, plus a switch with one `never` case). The
request is otherwise the same, and the feedback adds only `!prof`, no instruction. The test checks
that the two objects differ. It passed (`/tmp/ecorun/jit-opt/01/build/p3-wcheck-1.txt`). The
objects are both 696 bytes, under `/tmp/ecorun/jit-opt/01/p3/weights-check/{plain,weighted}.o`,
with their disassembly in `*.s` beside them. In the disassembly:
- Without weights, LLVM if-converts the skew branch into a branch-free `cmove`.
- With weights, it keeps a `je` to the rare side and places that block out of line, after the
  function's last `ret` (`movl $0x7` then `jmp` back). The hot path falls through.
- The switch part is the same in both objects. Its `never` case changes nothing visible in a
  function this small.

So the weights reach the backend and change select-versus-branch decisions and block placement.
Whether that pays on real units is still H1's question, for the evaluation round.

### P3.5 (2026-12-20): feedback key stability (Design 5a)

Every figure is from one machine: Intel Xeon 6521P, 24 CPUs, 15 GiB RAM, Docker container. Numbers
and tables: `benchmarks/jit-runtime-opt-01/results.md` ("P3.5"). Test output:
`/tmp/ecorun/jit-opt/01/build/p35-*.txt`. Scratch (dumps, replay tool, runs):
`/tmp/ecorun/jit-opt/01/p35/`. Nothing is committed. Profiling still reaches only the test hosts
(U18).

**Diagnosis.** A fill and a warm self-compile with `branches` and the new dump (below) gave two
snapshots of 1,724 units; 128 of the 1,430 with feedback changed text (P3's row: 132 of 1,426). By
primary cause: the 2 % edge 35.9 %, the 90 % edge 18.0 % (nearly all a point turning weighted or
unweighted), never/cold 17.2 %, the 64-sample minimum 15.6 %, a function inconsistent in one run
only 13.3 % (deficits of 1 to 8 counts), layout or hash 0. Timing drives most of it: the units whose
counter words at the snapshot were within 5 % of each other changed 2.5 % of the time; at a ratio of
2 or more, 39.7 %. The coordinator's reading was right in kind but the queue delay is mostly in the
fill run's tail (verdict to snapshot p90 44 ms fill against 0.6 ms warm, medians 0.4 / 0.3 ms); the
counter's overshoot within a monitor period is the other part. P3's rule has two edges on every
two-way branch (90 % and 98 %), which doubles the exposure.

**Built** (all on the profiled path only; with profiling off nothing changes):

- **One class edge** (`quantiseProfile`, `EcoUnitProfile.{h,cpp}`): `likely` above
  `kTierProfileLikelyPercent` (90), `cold` below 100 minus it (10 %), a never-taken successor
  included, `even` between; shares exactly at an edge are `even`. On a two-way branch `likely` and
  `cold` coincide, so it has one edge. `never` is no longer produced (the enum value and its weight
  stay for the text format and hand-made feedback in tests). Weights are P3's: cold 2^10, likely
  2^20, 2^16 shared among the evens.
- **Deficit slack** (`profileSlack`; `solveProfileFlow` gains an optional `deficit` out-parameter):
  a deficit up to `kTierProfileSlackWords` (16) plus the largest counted word /
  `kTierProfileSlackDivisor` (1,024) is clamped and the function stays usable. A larger one, or an
  undetermined edge, is still `inconsistent`.
- **Snapshot at the verdict** (Design 5a (e); `EcoLazyEngine.cpp`, the over-listener): the monitor
  thread calls `readProfile(unit, byTier=true)` in the poll that finds the unit hot, before
  `requestTierUp`. The tier job and the loop entry's job keep their reads for a unit read nowhere
  else (sync test modes, a loop entry requested before the verdict). `profileMutex_` is a leaf lock
  on this path.
- **Diagnostic dump** (test hosts, unit log): `<prefix>.feedback.txt`, one block per unit read (the
  counter word at the snapshot, verdict and snapshot times after main, the layout, the raw words,
  the canonical text and digest); written beside `profile.csv`; the record keeps the words only
  when the unit log is on.
- Not built: (b) another sample minimum (no candidate helped: it only moves the edge), (d)
  normalisation (nothing left to normalise once the snapshot is at the verdict), (f) (below).

Why this combination: of the replayed rules, the one-edge rule at 10/90 % cut changes from 117 to 72
(all units, with slack) and from 40 to 23 on the subset that stands for (e), while keeping every
weighted point and unit (+1.0 % points, +0.4 % units). "Likely only" was a little more stable (59;
16) but drops the rare cases of switches (-2.6 % points, -3.6 % units); rules with edges at 95 % or
99 % drop 7 % to 20 % of the points for no stability gain over 10/90 %. **Information blurred:**
1,504 of 9,283 weighted points (two-way branches at 90-98 %) are now told 2^20 : 2^10 instead of
2^20 : 2^16, an overstated skew; 5,932 never-taken successors get 2^10 instead of 1. Whether that
costs code quality is H1's question for the evaluation round.

**Tests** (tests first: on the binary with the P3 rule and the P3 listener put back temporarily,
Quantise, QuantiseJitter, SnapshotAtVerdict, BranchCountsExact and WeightsOnTier1 failed,
`p35-testsfirst-fail.txt`; then the code was restored and they passed, `p35-jitprofile-2.txt`; the
first run on the new code, `-1`, found two test mistakes: sorted class letters and an exact 90 %):

- `JitProfile/Quantise`: texts of the one-edge rule (`lcc` for 98.1/1.9/0; `eec` for a 1.1 % case
  among evens; exact 90/10 unweighted).
- `JitProfile/QuantiseJitter` (new): two snapshots of one two-function fixture at different counts
  (97 % against 99.2 %, a rare case at 1.0 % against 3.1 %, 3 counts against 0, a deficit of 3) give
  one text and digest; a deficit of 18 against a slack of 17 is still inconsistent.
- `JitProfile/SnapshotAtVerdict` (new): with every tier job held until exit
  (`tierHoldLower`), skew's feedback exists after main, read for tier-up, with its classes.
- `JitTierCache/FeedbackKeyStable` (new; Design 6's test): two monitor-driven runs (count-loops,
  4,096 calls, 1 ms scans, not sync) of a program whose branches sit far from the edge give equal
  feedback and equal tier-1 key lines. It passes on P3's code too: it pins the property, not the
  change.
- Updated to the new classes: `BranchCountsExact` (`eeec`), `WeightsOnTier1` (`21846 x 3, 1024`),
  `FeedbackKeysApart` (the unequal profile is now 10/990).

**Identity with profiling off** (P3's commands on Bench, against
`/tmp/ecorun/jit-opt/01/p3/hash-p3-final/`; output `/tmp/ecorun/jit-opt/01/p35/hash/`): AOT `-O0`
and `-O2` objects equal sha256; eager tier-0 run (`eco-run --no-cache --eager -O0 bench.mlir --
--json --warmup 0 --runs 1 fib=20`) 6,657 object rows equal; sync tiered run (`eco-run-tiertest
--no-cache --optimize --speculate=off`, `ECO_RUN_TIER_HOT_MS=0 ECO_RUN_TIER_TEST_SYNC=1`) 157 rows
equal. Both self-compile rows' output equals the reference `c0cdf4d5e4bade12...`.

**Measured once** (`p35-branches`, fill and warm, against P3's rows):

- K1 **97.2 %** (2,375 / 2,444) against 92.9 % (P3 branches) and 98.4 % (off). 31 of 1,443 units
  with feedback were lowered again on the warm row (2.1 %), against 132 (9.3 %); the replay
  predicted about 2.8 %.
- Warm tier-1 lowering 1.97 s (P3 5.49 s, off 0.76 s). Warm wall 74.70 s (P3 branches 76.28 s, off
  74.98 s), CPU 137.2 s (142.8 s, 135.2 s). Fill wall 105.09 s (104.35 s, 106.47 s). One run per
  arm, no recorded spread: the wall differences are undecided (R-H).
- Weighted: 9,317 terminators in 1,446 units (fill; P3 9,077 in 1,428); inconsistent 0 (P3 13 / 15
  / 10).

**(f) not built.** With (a)-(e), K1 is 1.2 points below off (31 extra misses, about 1.2 s of warm
tier-1 lowering). The replay estimates that hysteresis would rescue 35 % to 40 % of the remaining
changes (26-30 of 72 without (e)), so about 11-12 units here: K1 about 97.7 %. That is not "clearly
below" in the coordinator's sense, and (f) touches U15's narrowed non-goal ("profile-guided code
from an earlier run"), so it is left for **the user's ruling**. Its design is Design 5a (f): an
index from the feedback-free tier-1 key to the feedback texts stored for it, consulted only on an
exact-key miss, accepting a stored text when every current share fits its classes within a band.

**Suites, once each on the final binaries:**

| suite | result | output |
|---|---|---|
| `test --filter Jit` | 245/245 | `p35-suite-jit.txt` |
| `test --filter Unit` | 77/77 | `p35-suite-unit.txt` |
| `run-eco-unit-digest-test` | 22/22 | `p35-suite-digest.txt` |
| `check-run-cache-env.py`, `check-run-cache-env-test.sh`, `run-eco-run-cache-test` | green; 54/54 | `p35-suite-cache-env.txt` |
| jit-tier-tsan | 11 arms ok (`profile` included), no report | `p35-suite-tier-tsan*.txt` |
| `run-eco-run-tests` | 167/169 | `p35-suite-eco-run-tests.txt` |

The 2 failures of `run-eco-run-tests` are the container's gdb crash cases crash-parked-listed and
crash-parked-listed-tier (P3's three minus crash-tier-facts, which passed this time); profiling is
off in them. `tier-profile` and `cache-profile-keys-apart` pass. Not fixed, as in P2 and P3.

**Deviations from the P3.5 text:**

- The diagnostic dump is `feedback.txt`, not a `profile.csv` column set.
- The diagnostic pair ran with the dump on the P3 rule and the P3 listener; its rows are not timed.
- (e)'s effect was estimated from the small-lag subset, not replayed: the words at the verdict were
  not recorded in the diagnostic runs (P3 read at the tier job).
- `hello.py` (scratch) gained `{row}` in `--env` values, for one unit log per row.

**For P4 (what changed in the key and quantisation code):**

- The canonical text is unchanged in form (`m`, `b` lines) but its classes now come from one edge,
  and `n` no longer appears; P4's `s <ordinal> <descriptor>...` lines join the same text.
- The site part should follow the same rules: **one edge per decision** (an arm is a target above
  `kTierArmShareMin`; do not also key the arms' order on exact shares: order arms by a coarse rule,
  e.g. the target above 50 % first, else descriptor name, so two targets near equal share do not
  swap between runs); shares of a site taken against the sum of its table's counts plus `other` (one
  snapshot of words written in different instructions is not atomic, as the deficit showed); the
  site's 64-`reached` minimum is an edge too, made rarer by the verdict snapshot.
- The snapshot is now taken on the monitor thread: P4's descriptor-name table (`DescriptorNames`)
  must be readable there without a lock (it is immutable after main, Design 5), and P4's site reads
  belong in the same `readProfile`.
- Replay tool `/tmp/ecorun/jit-opt/01/p35/replay.py` and the dump can be extended to sites to check
  P4's key stability before measuring.

**UNVERIFIED (P3.5):**

- Whether the overstated 90-98 % branches (1,504 points) cost code quality: H1, evaluation round.
- Whether K1 97.2 % is stable from run to run: one warm pair.
- The (f) estimate (replay without (e)).
- `units profiled` was 8,891 in both p35 rows against 8,892 in P3's and the diagnostic rows; not
  looked into (a unit linked in some runs only, e.g. by speculation, is the likely reason).

### P4 (2026-12-21): target feedback and guarded inlining, default off (switched on by U20, 2026-12-21)

Every figure is from one machine: Intel Xeon 6521P, 24 CPUs, 15 GiB RAM, Docker container. Numbers
and tables: `benchmarks/jit-runtime-opt-01/results.md` ("P4"). Test output:
`/tmp/ecorun/jit-opt/01/build/p4-*.txt`. Scratch: `/tmp/ecorun/jit-opt/01/p4/`. Nothing is
committed. Profiling still reaches only the test hosts (U18): `ECO_RUN_TIER_TEST_PROFILE` now takes
`targets` and `all` as well.

**What landed:**

- **Site probes** (`EcoProfile.{h,cpp}`, `EcoProfileLayout.h`). `numberProfileSites` numbers the
  `__eco_sat_begin` calls of a function, in block order, under `targets` and `all`. Each site gets
  `kProfileSiteWords` (11) words after the edge words: `reached`, `generic`, four (descriptor,
  count) pairs (V8-style, filled in order of first appearance), and `other`. The words are a value
  profile and stay out of L5's flow solve. The CFG hash gains `s <block> <N> <KC> <RC>` lines, but
  only for functions that have sites, so branch-only layouts and their hashes are unchanged.
  `expandSatMarkers` records each site's descriptor load and its `slow` block in `ProfilePoints`.
  After RS4GC, `addProfileCounters` adds the following, all plain relaxed loads and stores, with no
  call and no safepoint (CGEN_108's argument):
  - `reached += 1` after the descriptor load;
  - the pair compare and claim chain;
  - `generic += 1` at the head of `slow`.

  The facts section carries the sites as `s<ord>:<n>[@word][!]` tokens on the `e` line
  (`EcoUnitDigest.cpp`). A site whose words overlap others is refused.
- **`DescriptorNames`** (`EcoUnitProfile.h`) is a sorted address-to-name table of the
  `__eco_evaldesc_*` symbols. Compile thread 0 fills it in `linkAndPublish` of the data unit,
  before main, then seals it and publishes it with a release store. The monitor thread's
  `readProfile` reads it with an acquire load and no lock. A descriptor it cannot name (a kernel's,
  say) is never an arm, but its count still goes into the site total.
- **Arm rule** (`quantiseProfile`, Design 5a's stability rules):
  - Shares are taken against the sum of the table's counts plus `other`, not against `reached`.
  - A site needs at least `kTierSiteSamplesMin` (64) of that sum; minimum 0 turns the check off.
  - An arm is a named target above `kTierArmShareMin` (5 %); that is the one edge.
  - A site gets at most `kTierArmsMax` (2) arms.
  - Order: a target above half the total comes first, otherwise arms go by descriptor name. Exact
    shares never order arms.

  The canonical text gains `s <ordinal> <descriptor>...` lines. The descriptor names are all the
  key needs, so a manifest hit needs no module.
- **Resolution and imports** (`EcoUnitLowering.cpp`, `EcoSplit.cpp`, `EcoLazyEngine.cpp`). On a
  miss, `lowerHot` and the loop-entry job run `resolveFeedbackArms`. It reads each descriptor's
  `sat[N]` entry from its MLIR initializer (the `insertvalue` at [6, N]). `armImportNames` lists
  the descriptors, the entries and the entries' callees. `buildUnitModuleFor` passes them on as
  `UnitModuleSpec::extraImports`:
  - a defined function of at most `kArmImportMaxOps` (128) ops becomes a role-2
    `available_externally` copy;
  - anything else becomes a role-3 declaration;
  - a descriptor is a declaration.
- **Arms** (`applyUnitFeedback`, `expandSatMarkers`). At tier 1, the feedback becomes a call-site
  string attribute, `eco-sat-arms` (`kSatArmsAttr`), on the `__eco_sat_begin` call. It adds no
  instruction (`ArmsAddNoInstruction`). `expandSatMarkers` turns each (descriptor, entry) pair into
  a block in `maybe`: compare the loaded descriptor with the descriptor's address, and on a match
  make a direct call to the entry, which goes to `cont`. A miss falls through to today's `sat[N]`
  load and indirect call, then to the generic path. `ECO_SAT_ARMS=0` emits no arm.
- **`inlineArmCalls`** (`EcoBackend.cpp`) runs after the `$cap` prepass, at levels above `-O0`. It
  inlines each arm call whose callee is defined, not `noinline`, and at most 64 instructions, then
  the calls that inlining exposes (the entry's call to its target). This happens before RS4GC, and
  the later deletion of import copies turns what is left back into declarations.
- **Logs:**
  - `profile.csv` fills `sites`, `arms` and `inlined`.
  - The verbose profile line gains `N sites (M with samples), K with arms, A arms; E arms
    emitted, I inlined`, under `targets` and `all` only, so the `branches` line is unchanged.
  - The feedback dump prints site tokens.

**A finding while testing (fixed): the entry's closure parameter is `ptr`, not
`ptr addrspace(1)`.** `getOrCreateSatEntry` declares the resolved closure base as `ptr`. Today's
indirect fast call passes the `addrspace(1)` value through a function pointer of the site's own
type, so the mismatch never showed. A direct call needs the callee's type, so with the first draft
every arm was dropped (`ArmImportCopies`: emitted 0). The arm now casts the closure base to `ptr`
(`addrspacecast`) for its call. GC safety: the entry only loads the captures through that pointer,
before its one call (pointer captures are loaded at `ptr addrspace(1)`, so RS4GC tracks them). After
inlining, the cast value is dead before any safepoint, so there is nothing to relocate. The walk-check
leg below exercised it.

**Tests.** Honest order: the engine code was drafted before the tests (across a context break),
then the tests were written and run before any measurement. Their first runs found the type mismatch
above, a heap-less fixture run (the fixture allocates closures, so P4's run tests now run main on a
program thread with a heap, `onHeap`), and two mistakes in the tests' own expectations:

- `JitProfile/SiteFeedbackExact`. The fixture has sites with 1, 2 and 5 distinct codes, 1,000
  calls each. It checks exact tables: T0 1,000; T1 250 then T0 750 (order of first appearance);
  T0..T3 200 each with T4's 200 in `other`. `reached` is 1,000 at each, `generic` 0.
- `GenericCountedSeparately`. W, of 17 parameters, passes the guards, but its descriptor has no
  `sat[1]`, so each of its 100 calls is counted in `reached`, in the table and in `generic`. Under
  `all` the same table sits beside the branch words.
- `SiteArmsRule` (with `DescriptorNames`). Covers the dominant target first, order by name, 4 % and
  exactly 5 % as no arm, an unnamed target, the minimum, minimum 0, `other` in the total, no names,
  and a lost site.
- `QuantiseSiteJitter` (P3.5's QuantiseJitter for sites). Two snapshots give one text and digest
  when:
  - three targets below half swap which one leads;
  - the dominant share moves from 70 % to 92 %, with a third target at 1 % against 3 %;
  - `reached` lags its table.
- `SiteFactsRoundTrip`. Sites survive the facts round trip, including a function with sites and no
  edge. An edge inside a site's words is refused.
- `ArmsInObservedOrder`. Four tier jobs give apply1 `T0`, apply2 `T0 T1` (75 % first), apply5
  `T0 T1` (by name) and applyw `W`. The summary reports 4 sites with arms and 6 arms. 5 arms are
  emitted, because W has no entry.
- `ArmsRunEqual` (`ArmFromAnotherUnit` and `MissTakesFastEdge` together). With one function per
  unit and the arms published, main's output is unchanged: T2..T4 miss every arm and W takes the
  generic path. The same holds with `ECO_SAT_ARMS=0` (0 emitted).
- `ArmImportCopies`. In apply2's tier-1 module:
  - both entries are `available_externally` and both descriptors are declarations;
  - 2 arms are emitted and 2 inlined;
  - the object no longer refers to either entry.

  Unresolved feedback (the key's form) gives no arm.
- `ArmDeclFromExtraction`. T4, at 80 volatile loads, is too large to copy, so it comes in as a
  hidden declaration; its descriptor comes in as a hidden declaration with no initializer. T0 comes
  in as a copy. An unknown name is ignored.
- `ArmsAddNoInstruction` (`SiteDigestsUnchanged` for arms, Design 12). The tier-1 census of apply2
  has the same number of lines with and without arms; only the attribute differs.
- Updated: `RefusedRequests` (the P4 forms lower now), `JitTier/TestEnvSelect` (`targets` and `all`
  are accepted; the error text names all four forms).

**Identity with P4 off** (P3.5's commands on Bench; output `/tmp/ecorun/jit-opt/01/p4/hash/`,
compared against `/tmp/ecorun/jit-opt/01/p35/hash/`):

- the AOT `-O0` and `-O2` objects have equal sha256;
- the eager tier-0 run has 6,657 rows, all equal;
- the sync tiered run (`--optimize --speculate=off`) has 157 rows, all equal.

The P3.5 rows therefore stay the baselines. The self-compile output of all three p4-all rows
equals the reference `c0cdf4d5e4bade12...`.

**Correctness leg with `all`** (`/tmp/ecorun/jit-opt/01/p4/legs/`). This is the tiered test host
(`eco-run-tiertest --optimize --speculate=off`, count-loops, real thresholds) on 8 jit-core workloads: list-fold, dc-list-mapn,
cb-list-filter-pap, dict, list-map, ctor-tokens, binary-trees and seqdict-int. It ran with
`ECO_RUN_TIER_TEST_PROFILE=all ECO_RUN_TIER_TEST_PROFILE_MIN=0 ECO_GC_WALK_CHECK=1` and the tiny
nursery (68,349 minor GCs, 69,341 checked walks). Results:
- every workload's `ok` and size are equal to the off run;
- 37 units tiered;
- 3 sites, 2 arms emitted and 2 inlined.

Bench reaches few generic sites, so this is a thin leg. The self-compile rows are the large one:
about 508 arms emitted per row, all outputs equal. `run-eco-run-tests-tier` with `all` was not run:
in sync mode a unit tiers inside its first call, so no site has counts and no arm would be made.

**Measured once** (`p4-all`, cold, fill and warm, against `p35-branches`, results.md):

- **Wall:** fill 104.61 s (p35 105.09 s), warm 75.36 s (74.70 s, +0.9 %), cold 101.29 s (P3 branches
  102.15 s).
- **Main and pauses:** to guest main 8.69 / 0.73 s; lazy pauses 22.08 / 3.72 s.
- **Tier-ups:** 2,329 on cold and fill, against p35's 2,413. Fewer units reach the threshold,
  plausibly because inlined arms take entries away from their targets' units (not checked).
- **Arms:** 554 sites; 449 sites with samples and arms; 518 arms; 507
  emitted, 502 inlined (fill).
- **G3:** tier-1 objects in the cache after fill and warm are 14,157,992 bytes (2,433 objects),
  against 13,877,752 (2,482): **+2.0 %** in total, +4.1 % per object. That is within the 10 % bar.
- **K1: 95.6 %** (2,268 / 2,372), against p35's 97.2 %. 51 of 1,569 units with feedback were lowered
  again on the warm row, against 31 of 1,443, so site texts add about 20 changed keys. Warm tier-1
  lowering took 2.56 s (p35 1.97 s).

One run per arm and no recorded spread: no wall difference is decided (R-H). The keep or drop
judgement (G1-G3, K1) is for the evaluation round.

**Suites, once each on the final binaries:**

| suite | result | output |
|---|---|---|
| `test --filter Jit` | 255/255 | `p4-suite-jit.txt` |
| `test --filter Unit` | 77/77 | `p4-suite-unit.txt` |
| `run-eco-unit-digest-test` | 22/22 | `p4-suite-digest.txt` |
| `check-run-cache-env.py`, `check-run-cache-env-test.sh`, `run-eco-run-cache-test` | green; 54/54 | `p4-suite-cache-env.txt` |
| jit-tier-tsan | 12 `ok`, no report | `p4-suite-tier-tsan*.txt` |
| jit-scheduler-tsan | ok, no report | `p4-suite-sched-tsan*.txt` |
| `run-eco-run-tests` | 167/169 | `p4-suite-eco-run-tests.txt` |

The 2 `run-eco-run-tests` failures are the container's known gdb crash cases, crash-parked-listed
and crash-parked-listed-tier, the same as in P3.5. `tier-profile` passes.

**Deviations from the P4 text:**

- P1 was not built, so there is no static arm set. Feedback arms are only added (none reordered),
  and `NeverSeenStaticArmDropped` and `ArmOutsideStaticSet` do not apply. The marker is a call-site
  attribute (`eco-sat-arms`), not a `__eco_sat_arms` operand.
- `JitTierCache/FeedbackKeyStable` was not extended to sites. A monitor-driven run of a closure
  program needs a heap in that test. Site-text stability is covered by `QuantiseSiteJitter` and by
  the K1 row.
- `ArmFromAnotherUnit` and `MissTakesFastEdge` are one test (`ArmsRunEqual`).
- `ArmDeclFromExtraction` checks hidden declarations; it does not check the owner's `eco-cap-*`
  attributes.
- The phase-change record (Design 10, the no-tier whole-run dump per workload) was not made.
- The arm's `addrspacecast` of the closure base (above) is not in the design text.
- `p4-targets` was not measured.

**UNVERIFIED (P4):**

- G1 (jit-core held-out, `all` against `branches`) and G2 on Hello: owed in the evaluation round.
- ~~Why tier-ups fell from about 2,413 to 2,329~~: explained in the evaluation round (inlined arms
  take their targets' entries). Whether K1 is stable: the evaluation round measured 95.7 % again.
  Which site texts changed was not looked into.
- ~~In the fixture, pick5's tier-1 object (an if-chain that LLVM turns into a switch table) was
  refused by CGEN_107 (`.data.rel.ro..Lswitch.table`); not checked with profiling off.~~ Checked in
  the evaluation round: the refusal happens with no profile at all, so it predates plan 01.
- Profiled tier-0 objects grow with `targets`/`all` (cache non-tier bytes +3.9 %). That affects
  only the test host.

### Evaluation round (2026-12-21): decision record for P3 (with P3.5) and P4

Every figure is from one machine: Intel Xeon 6521P, 24 CPUs, 15 GiB RAM, Docker container, Linux
6.12, LLVM assertions off. Every timed row ran once on one binary, `eco-run-tiertest` sha256
`782a09e1c3a43ed5...` (the P4 binary, unchanged through the round), under the quiet gate with
nothing else running. Tables, commands and raw paths: `benchmarks/jit-runtime-opt-01/results.md`,
"Evaluation round". Outputs equal to the references in every row.

**Two P4 loose ends, checked first (not timed):**

- **pick5's tier-1 refusal is pre-existing.** The fixture's `pick5`, lowered alone by
  `eco-native-lower-check --hot-all` with no profiling form and no feedback, is refused the same way
  (`writable data section .data.rel.ro..Lswitch.table.pick5`). LLVM's `-O2` turns the if-chain over
  five globals into a lookup table of relocated pointers, and CGEN_107's hot-object check refuses a
  writable section. The limitation belongs to tiering (step 02's check), not to plan 01, so there is
  no failing test and no fix here. Recorded. It costs tier 1 for any unit whose `-O2` code gets
  such a table.
- **Fewer tier-ups with `all` is explained by arms.** One diagnostic `all` run with a unit log was
  compared with P3.5's diagnostic `branches` log. 86 units tier under `branches` only; 84 of them are
  arm entries (`__closure_sat_*`) or their targets, and their counters at exit fell to a median of
  0.41 x. Once a caller's tier-1 code calls or inlines a target directly, the target's tier-0 entry
  counter no longer sees those calls, so fewer targets reach the threshold. 5 units tier only under
  `all`; none of them is a target.

**Noise.** The self-compile had no recorded spread on this machine, so the round recorded one extra
`off` self-compile, labelled as a spread record only. |off1 - off2| / mean was cold 1.2 %, fill
0.9 %, warm 0.9 %; for K1 and the tier-1 bytes the spread was 0. For jit-core, the spread is the
baseline pass's own per-process geomean spread on the held-out half: off 1.08 %, branches 2.99 %.
The Hello build has no recorded spread.

**P3, branch hints (with P3.5), `branches` against `off`:**

| bar | threshold | measured | 2 x spread | verdict |
|---|---|---|---|---|
| H1 | jit-core H geomean >= 2 % better, no workload worse > 3 % | -1.41 % (72.57 against 73.61 ms); worst base64 +2.7 % | 2.16 % | **inconclusive** |
| H2 | self-compile and Hello not worse > 1 % | self cold -0.0 %, fill +1.5 %, warm +1.9 %; Hello not run with `branches` | 2.4 / 1.8 / 1.8 % | **inconclusive** |
| H3 | untiered `-O0` jit-core <= 5 % slower | +2.09 % (P2: +2.2 %) | 1.62 % | **pass** |
| K1 | >= 80 % | self 96.9 % (off 98.4 %); bytes-dynamic, array-map-captured, kernel-callbacks 100 % | 0 | **pass** |

**Keep rule: any inconclusive → record, the user decides.** Read beside the thresholds, H1's point
estimate (-1.4 %) is short of the 2 % gain the bar asks for. The warm self-compile has gone the same
way in three rows now (+1.7 % P3, -0.4 % P3.5, +1.9 % here), each within this round's spread. Warm
tier-1 lowering costs 1.2 s more than off, from the 2.5 % of keys that still change.

**P4, guarded inlining, `all` against `branches`:**

| bar | threshold | measured | 2 x spread | verdict |
|---|---|---|---|---|
| G1 | H geomean >= 2 %, or >= 5 % on bytes-dynamic, array-map-captured, kernel-callbacks; none worse > 3 % | H -0.50 %; the three -0.9 / 0.0 / -2.8 % (geomean -1.2 %); worst ctor-tokens +4.0 % | 5.98 % | **inconclusive** |
| G2 | self-compile and Hello not worse > 1 % | self cold +0.9 %, fill -2.4 %, warm +0.5 %; Hello (`all` against `off`) cold +2.1 %, fill -0.1 %, warm -2.7 % | 2.4 / 1.8 / 1.8 %; Hello none | **inconclusive** |
| G3 | tier-1 bytes <= +10 % | +2.9 % | 0 | **pass** |
| K1 | >= 80 % | self 95.7 %; jit-core 100 % | 0 | **pass** |

**Keep rule: record, the user decides.** The point estimates are short of both G1 thresholds. Bench
reaches few generic sites (P0.3), so G1 has little to measure. The self-compile, which has 518 arms,
shows no wall gain beyond its spread.

`targets` against `off`, for information (that bar applies only if P3 is dropped): jit-core H
+0.01 %; self cold -2.0 %, fill -0.3 %, warm 0.0 %; K1 97.7 %; tier-1 bytes +0.8 %.

**Nothing is dropped and nothing is switched on.** Both parts stay default off (U18, OQ6), and their
code stays in the tree. The record goes to the user for the rulings. The options per part are to
switch it on (OQ3 then decides how `ECO_RUN_TIER_PROFILE` is keyed), to keep it off, to re-measure
on a quieter machine (R-H), or to drop it (Removal lists).

**AOT.** No AOT output changed, because P1 was not built. On the final binaries the `-O0` and `-O2`
objects of Bench and of the compiler MLIR are byte-identical to the pre-plan ones: Bench against
P2's recorded hashes, the compiler against the pre-plan `eco-boot-native` kept in
`/tmp/ecorun/jit-opt/01/p2/bin-base/`. With identical objects an AOT timing row would measure only
noise, so neither AOT Bench nor the AOT self-build was timed (S1/S2 do not apply without P1).

**Final suites, once each on the final binaries** (output under `/tmp/ecorun/jit-opt/01/eval-suites/`):

| suite | result |
|---|---|
| `test --filter Jit` | 255/255 |
| `test --filter Unit` | 77/77 |
| `run-eco-unit-digest-test` | 22/22 |
| `check-run-cache-env.py`, `check-run-cache-env-test.sh` | green |
| `run-eco-run-cache-test` | 54/54 |
| `run-eco-run-tests` | 167/169 |
| `jit-tier-tsan` | 12 `ok`, no report |
| `jit-scheduler-tsan` | `ok`, no report |

The 2 `run-eco-run-tests` failures are the container's known gdb crash cases, crash-parked-listed
and crash-parked-listed-tier (as in P3.5 and P4). `tier-profile` and `cache-profile-keys-apart`
pass. Neither the elm-tests nor `test/codegen` was run: plan 01 touched no compiler source and no
codegen test input.

**Long-run re-assessment (plan 03, 2026-12-21).** `plans/jit-runtime-opt-03-long-run-hint-assessment.md`
("Results and decision record") and `benchmarks/jit-runtime-opt-03/results.md` re-measure both parts
on the same binary, with long processes (24-39 s, 3 per arm, after tier-up has settled), 10 B-set
Bench workloads, 2 controls and 6 continuation-passing / branch workloads. Plan 03 also finds
that this round's `--warmup 1 --runs 5` window timed unsettled code, by up to +67 % (list-fold) and
+27 % (seqdict-int). Rule outcomes there:
- **P3: recommend drop.** B-set -1.89 %, inconclusive; targeted C-set +2.1 %, worse; branch-skew
  +5.7 %, decided.
- **P4: keep the code, switched off.** Targeted C-set -9.6 %; B-set -2.9 %, inconclusive by R-H;
  json-parser -16 %, decided; no workload decidedly worse.
- **Late arm (16 x hot threshold): no finding.** The snapshot point does not limit P3.

The rulings stay the user's.

### P5 (2026-12-21): invariants and documentation

- `design_docs/invariants.csv`:
  - **CGEN_112 `JitUnitProfile`** and **CGEN_113 `GuardedDirectCalls`** are added after CGEN_111,
    both with status `tested` and both default off. Their text describes what was built:
    - the spanning-tree counters, the arena and its generator, the snapshot at the verdict, the
      quantisation constants and the facts section;
    - CGEN_113 covers feedback arms only, through the `eco-sat-arms` call-site attribute,
      `extraImports`, `inlineArmCalls` and `ECO_SAT_ARMS`. It says the static `_dispatch` source
      and its marker were not built.
  - Amended where true of what was built:
    - CGEN_106: the profiling form and feedback are object inputs;
    - CGEN_107: a tier-1 module carries the arm imports;
    - CGEN_108: tier-1 objects never record;
    - CGEN_109 and CGEN_110: swap sites are never profile points, and entry clones inherit weights;
    - JITC_001: nine request fields, the two lines, and the arm imports in the digest.
  - CGEN_072 is unchanged: arms are ordinary calls.
- `design_docs/theory/closures-and-calls.md` gets a paragraph on arms after the fast edge and a
  "relies on" item on descriptor uniqueness. It also gains code and invariant references.
  `lambda-set-specialization.md` is unchanged, because P1 was not built.
- `design_docs/theory/backend/native-drivers.md`: tier-1 lowering takes the tier-0 profile as an
  input (off by default), and the code references gain the profile files. No figures appear in
  `design_docs/`.
- `docs/eco-run.md` and `docs/options.md` are untouched, because no part is switched on. `THEORY.md`
  is unchanged.
- The tiering index (`plans/eco-run-tiering.md`), this plan's "Contract changes":
  - 3.1: the names, the constants (with where they live: `runtime/src/jit/EcoUnitProfile.h`,
    `EcoProfileLayout.h`, `EcoSplit.h`, not `EcoTiering.h`), the test switches and the verbose
    line;
  - 3.5: `tier_profile=`, the `profile` object row, `profile.csv` and `feedback.txt`;
  - 3.6: the nine request fields;
  - 3.7: CGEN_112 and CGEN_113 are marked added, and the amendments are listed;
  - 3.8: the two test variables.

  `ECO_RUN_TIER_PROFILE` is recorded as not built.

### U20 (2026-12-21): P3 removed, P4 switched on

User ruling U20 (2026-12-21, `plans/jit-runtime-opt.md`): drop the branch hints (P3) entirely, keep
the guarded inlining (P4) and switch it on by default.

**Removed (P3 and P3.5's branch parts).**

- Runtime:
  - `numberProfileSites` numbers only `__eco_sat_begin` sites. Branch points, the branch words, the
    spanning-tree placement (Design 2a, L5), the virtual node and `ProfileEdge` are gone.
  - The reader has no `solveProfileFlow`. The lost and inconsistent marking, the quantisation
    classes, the deficit slack (`kTierProfileSlack*`), the one-edge rule, `kTierProfileMinSamples`
    and `kTierProfileLikelyPercent` are gone.
  - `applyUnitFeedback` no longer sets branch weights. It checks the hash and writes the arms.
  - `UnitProfiling` has two values, `None` and `Targets` (`Branches` and `All` are gone).
  - The facts section's `e` lines hold sites only. A non-site token or a function without a site is
    refused.
  - The feedback text holds `m` and `s` lines only. `feedback.txt` is now `v2`.
  - `profile.csv` is now
    `unit,functions,matched,mismatch,sites,armed,arms,emitted,inlined,void,read`.
  - The verbose exit line drops its branch counts: `eco-run: tier: profile targets: ... E arms
    emitted, I inlined`.
- Test switch: `ECO_RUN_TIER_TEST_PROFILE=off|targets` (`branches` and `all` are refused).
- Tests deleted:
  - JitProfile: SpanningTree, FlowRecoversEdges, Quantise, QuantiseJitter, SolveInconsistent,
    BranchCountsExact, SwapSitesKeepCounts, WeightsOnTier1, WeightsChangeCode,
    LoopEntryInheritsWeights and SiteDigestsUnchanged.
  - JitTierCache/FeedbackKeyStable (branch classes).

**Kept (P2 infrastructure for P4, unchanged in behaviour).**

- The profiling form, the 11 site words and DescriptorNames.
- The arena with its `__eco_prof.<head>` generator, and the facts `profile` section.
- The CFG and site hash. Its text is the same as before for a function with sites, so the
  numbering and hashes equal the old `targets` form.
- The snapshot at the hot verdict, `kTierSiteSamplesMin`, `quantiseProfile`'s arm rule and the
  `feedback=<digest>` key line.
- `extraImports`, `inlineArmCalls`, `eco-sat-arms` and `ECO_SAT_ARMS`.
- `eco-native-lower-check --profile`, now reporting sites and `lost_sites`.

The infrastructure cases of JitProfile now run on the site fixture: RefusedRequests,
ObjectNamesItsBlock, HashesEqualAcrossTiers, HashChanges, SmallSlab, ForeignProfileRefused,
TierJobReadsProfile, NotProfiledWhenOff, SnapshotAtVerdict, NoCallNoSafepoint,
UnprofiledObjectUnchanged, CacheHitKeepsLayout, AllLostNamesNoBlock and SiteFactsRoundTrip.
HashMismatchNoWeights became HashMismatchNoArms. The P4 cases are unchanged except for these
three:
- GenericCountedSeparately lost its `all` half.
- ArmsRunEqual moved from `all` to `targets`.
- SiteFactsRoundTrip lost its edge parts.

The suite has 25 cases.

**The switch (P4.6, OQ3).**

- `ECO_RUN_TIER_PROFILE=off|on`, default `on` (`kDefaultTierProfileOn`).
  `resolveProductTierProfile` in `EcoTiering.cpp` reads it.
- `EcoRunDriver` turns it into `LoadOptions::tierProfile = Targets`. The driver is shared by
  `eco-run` and `eco-run-tiertest`, so both default on.
- A bad value fails before any work, with status 125 and `ECO_RUN_TIER_PROFILE: expected off or
  on, got '<v>'`.
- `ECO_RUN_TIER_TEST_PROFILE` still overrides it in the test host.
- `LoadOptions` itself and every other host still default to `None`.
- Profiling runs only with tiering on and at base level 0, as before.
- The variable is run-only (OQ3, as recommended). It takes this status by the `ECO_RUN_` prefix,
  and `EcoRunCacheEnv.def` gives the reason in a comment.
- `ECO_SAT_ARMS=0` stays the kill switch for the arms alone.
- Deviation from Design 11: the load's `tier: on (...)` line does not name the form. The exit
  line `eco-run: tier: profile targets: ...` does, and it is printed only when the arena exists.
- The design principle: the default form is the old test-host `targets` form byte for byte. The
  hash text, word layout, facts format, feedback text and the `profiling=targets` key line are all
  unchanged. So `eco-run-tiertest` before U20 with `ECO_RUN_TIER_TEST_PROFILE=targets` and the new
  default must produce the same tier-0 objects (checked below).
- Cache effect: in a default tiered run, every unit that may tier has a tier-0 key with the extra
  `profiling=targets` line. The first run after U20 misses those units once. A `--tier=off` run and
  a tiered run no longer share those units' tier-0 entries.
- Plan 02 Design 13 is kept exactly: LB and PT are off while the tier-0 profile is not None, so LB
  is off in every default tiered run. The rule now hangs on one constant,
  `kTierProfileTurnsLowBarOff` in `EcoTiering.h`, so changing it is a one-line change. This waits
  for the user's OD11 answer (plan 02).

**Tests changed deliberately (no hash repaired).**

- EcoUnitDigest:
  - ProfilingRequestKey uses `targets`.
  - The facts cases use site layouts. The refusal list now covers overlapping site words, a
    function without a site, and a leftover branch token.
- JitTierCache/FeedbackKeysApart quantises site tables: two arm lists give two keys; equal arms
  with different counts give one.
- JitRunProf/lbOffUnderTierProfile uses `Targets`.
- JitTier/TestEnvSelect refuses `on`, `branches` and `all`. The new case
  JitTier/ProductProfileSwitch covers the switch: unset is on, `off` and `on` work, bad values are
  refused, `LoadOptions` defaults to None, and the test variable overrides the switch.
- `jit-tier-tsan` `profile`: the writer runs the site probes' pair-claiming protocol, and two
  readers snapshot and quantise while it runs.
- `run-eco-run-tests.sh`:
  - New case `tier-profile-switch`: the default run and `on` print the `profile targets` exit line,
    and `off` prints none.
  - New `bad-tier8`.
  - `tier-profile` runs the default form.
  - The four unit-log header regexes (`tier-unit-log`, `tier-unit-log-counting`,
    `tier-detect-sample`, `tier-detect-both`) now require ` tier_profile=targets`. All four failed
    in the suite's one run because the default header gained that pair; the fixed regex was checked
    against a reproduced header.
- `run_cache_test.py` `profile-keys-apart`:
  - Compares `ECO_RUN_TIER_PROFILE=off` with the default: the tier-0 keys differ.
  - Two default runs have equal tier-1 keys.
  - In sync mode no unit has feedback, so the tier-1 keys equal off's.
- `eco-run-r14-selftest.py` R6 uses the new header and `profile.csv`.

**Checked and measured (2026-12-21).** The machine for every figure: Intel Xeon 6521P, 24 CPUs,
15 GiB, Docker. Tables are in `benchmarks/jit-runtime-opt-01/results.md`, section "U20".

- **Suites**, each run once:
  - `test --filter Jit` 250/250 and `--filter Unit` 79/79;
  - `run-eco-unit-digest-test` 22/22 and `run-eco-run-cache-test` 66/66;
  - `check-run-cache-env.py` and its test;
  - `jit-tier-tsan` (all arms, `profile` included) and `jit-scheduler-tsan`, both without a
    ThreadSanitizer warning;
  - `run-eco-run-tests` 170 cases with 6 failures. Two are the known gdb cases. The other four
    are the header regexes, fixed afterwards as described above and not re-run.
- **Identity:**
  - AOT objects (Bench and compiler, `-O0` and `-O2`) equal the pre-change binary's.
  - With `ECO_RUN_TIER_PROFILE=off`, every object made in both runs is byte-identical to the
    pre-change binary's: Bench 570 and the self-compile 20,416 (tier-0, tier-1, loop entries and
    data).
  - The new default against the pre-change test host with `targets`: every tier-0 object is
    identical. 1 of 141 tier-1 objects (Bench) and 2 of 2,322 (self-compile) differ, each through
    a different feedback digest caused by snapshot timing.
- **Correctness leg:** walk check plus the tiny nursery, on 8 jit-core workloads, with off,
  default and MIN=0: every workload `ok` with equal sizes.
- **JIT E2E corpus:** default and off each 1,693 passed and 9 failed. The 9 are the same in both
  passes: the environmental "no current JIT-suite MLIR" set.
- **Timing against the pre-change binary with profiling off:**
  - Self-compile: cold +1.0 %, fill +0.6 %, warm -1.9 %, all inside 2 x the recorded spread.
    Outputs are identical. In the warm row all 312 units with feedback hit their tier-1 entries.
  - Hello: cold +1.6 %, fill +0.9 %. The warm row's -5.9 % comes from no unit tiering, a
    head-of-line block that predates U20 (results.md). Recorded, not fixed.
  - Untiered `-O0` probe cost on jit-core: +0.67 % (geomean). The branch profile cost +2.09 %.
  - Long runs (plan 03's driver, 9 workloads x 3 processes): no workload worse, geomean -7.55 %.
    cps-mono -18.8 %, cps-poly -15.0 %, json-parser -14.6 %.


### P6 (2026-12-21): warm-run tier stall (U21)

**Diagnosis.** It corrected U20's explanation. A diagnostic warm Hello on a copy of U20's cache,
with a unit log, showed the actual stall:
- On a warm start (CGEN_111) the module loads in the background, about 3.9 s for Hello.
- The tier facts build (`prepareTier` -> `sourceModule()`) waited on the module's latch, holding a
  tier thread.
- `takeTier` requires the facts to be prepared, so no tier job could start, cache hits included,
  until the module was there.
- U20's warm row exited first (4.1-4.4 s): `0 units tiered up of 34 queued ... 2.659 s facts
  (loaded in 0.087 s)`.

The two feedback jobs were not the cause. A manifest hit needs neither the module nor the facts;
only the miss path does.

**Scheduler** (`EcoUnitScheduler.{h,cpp}`, HEAP_106):
- `TierOptions::moduleReady` is a non-blocking predicate, asked under the mutex: the background
  module load has ended (`ProgramModuleLoad::ended`, `LoadLatch::done`). `wantTierPrepare` holds
  the facts build back until it returns true.
- Tier threads with tier work and nothing to do look again every `kTierModulePollMs` (10 ms,
  `EcoTiering.h`). The facts build therefore never waits on the latch with a thread held, and
  tiering 12's A5 rule (no compile thread waiting on a held module load at the join) holds by
  construction.
- `TierOptions::lookup` serves the jobs taken before the facts are prepared (`takeTier` admits
  them when `lookup` is set). It returns `Lowered` (a hit, sent to thread 0's link queue like any
  object) or the new `TierLowerResult::Deferred`.
- A deferred unit goes back to `Queued` and is parked (`tierParked_`, with the time it was
  parked). It holds no thread.
- `unparkLocked` handles the three ways out:
  - `Requeue`, after a successful prepare: parked units go back to the front of their class's
    queue, sorted by the time they became hot, so FIFO order is kept.
  - `Abandon`, at a stop: parked units become `Abandoned`.
  - `Drop`, at `finishForExit`: parked units stay `Queued` and never run. Nothing is in flight
    for them, so the exit never waits on the module.
- `waitTierIdle` (the drain) waits for parked units. Sync mode is unchanged: it prepares on the
  demanding thread.
- The totals gain `tierLookups`, `tierLookupHits`, `tierParked`, `tierParkedNs` and
  `tierParkedMaxNs`. `--verbose` prints `eco-run: tier: before the facts: L lookups, H found, P
  parked (X s longest, Y s in all)` when any were made.
- In the engine (`tierJob`, which serves both `lowerHot` and `lookupHot`), the `!tierFactsUsed_`
  check is skipped for lookup-only jobs.
- The lookup's result is noted per unit (`tierLookupNotes_`): done, plus the absent key. A
  parked unit is therefore not looked up again when it is lowered.
- A fill run (with a manifest but no hit) also parks the jobs taken during the facts build (Hello
  6, self-compile 22). Before, they waited in the queue for the same facts.

**Lookup fallback** (`EcoLazyEngine.cpp` `fallbackLookup`, `EcoProgramManifest`, JITC_001,
JITC_006):
- **Where the record lives.** In the program manifest, which is written in every default run
  with the program cache on. The run profile was not used because `ECO_RUN_KEEP_PROFILE` is off
  by default, and the last-run record has no per-unit data.
  - Manifest version 2: after each tier-1 (`HotUnit`) entry, one byte (0 or 1), then, if 1, the
    32-byte feedback digest of the request that entry keyed.
  - The item version (`kProgramItemVersions`) is 2, so every program key changes once and old
    manifests are never misread.
- **Bound.** 33 bytes per tier-1 entry at most. The manifest already holds at most one entry per
  (kind, id), and a newer record replaces an older one.
- **The digest, not the text.** The request's key line is `feedback=<digest>`, so the digest
  alone rebuilds the previous request.
- **Lookup.** On a tier job's manifest miss, only when this run profiles (so never under
  `ECO_RUN_TIER_PROFILE=off`) and the fallback is on:
  - Rebuild this run's request with a stub feedback carrying the recorded digest, or with no
    feedback when none was recorded.
  - Skip it when the recorded digest equals this run's.
  - Accept the manifest entry only when the rebuilt key lines hash to the recorded request
    digest. This proves the two requests differ in the feedback alone; it is stronger than
    keying the record by the tier-0 entry key, which the brief suggested.
  - Look the entry up without counting it in the manifest's hit and miss totals.
- **A hit.**
  - It is published like any hot hit; every arm is guarded (CGEN_113).
  - It records nothing in the manifest: the record keeps naming the request that built the
    object.
  - Its tier row's cache column is `fallback`.
  - A miss lowers this run's own request as before.
- **Reports.**
  - `profile.csv` gains a `fallback` column (`hit`, `miss` or `none`) before `void`.
  - The tier rows of `events.csv` carry `fallback` in the cache column.
  - `--verbose` prints `eco-run: tier: feedback fallback on|off: H hits of L lookups`.
- **Switch.** `ECO_RUN_TIER_TEST_FALLBACK=off|on` (test hosts, `EcoTierTesting.h`,
  `LoadOptions::tierFeedbackFallback`), on by default.
- **No program cache, no fallback.** With `ECO_RUN_CACHE_PROGRAM=0` there is no manifest. The
  module is then loaded synchronously, so nothing stalls.
- **Plausibility check (arm targets seen in this run's site table): not built.** It is not
  needed: every arm is a descriptor compare, so a stale arm costs one compare and never changes
  a result (CGEN_113). It would also refuse the very case the fallback serves: a 4-entry
  first-come table whose second target flips between runs.

**Tests, failing first.** Each new test ran once on the code with only the API surface added,
and failed (`/tmp/ecorun/jit-opt/u21/testfirst-before.txt`):
- `UnitScheduler`, "a miss waits for the module parked; hits publish (U21)", and "parked units at
  the exit and after a stop (U21)".
- `JitTierCache/hitsWhileModuleHeld`: the warm run with `ModuleLoadHold::UntilExit` publishes
  every tier-1 hit while the module is held. It uses a new `test/jit/JitMemoryProgramCache.hpp`,
  moved out of `JitTierCacheTest.cpp`.
- `JitProfile/FeedbackFallback`: four runs; a fallback hit without feedback, none with the switch
  off, and a fallback hit back to feedback.

All of them pass after the fix, as does `TestEnvSelect` with the new switch. TSan coverage:
`jit-scheduler-tsan` has parked tier rounds (a module that loads on a `LoadLatch` at a random
time, lookups that hit or defer at random, early exits), and `jit-tier-tsan` is clean.

Deliberate expectation updates:
- the `profile.csv` header in `JitProfile/TierJobReadsProfile`;
- `run-eco-run-tests.sh` tier-profile;
- `benchmarks/eco-run-r14-selftest.py`, R6;
- `EcoRunCacheTest`, `manifest:2`.

**Suites (each once, `/tmp/ecorun/jit-opt/u21/*.txt`):**
- `test --filter Jit` 253/253, `--filter Unit` 81/81, `--filter UnitScheduler` 53/53;
- `run-eco-unit-digest-test` 22/22, `run-eco-run-cache-test` 66/66;
- `check-run-cache-env.py` and its test;
- `jit-scheduler-tsan` and `jit-tier-tsan` ok, with no TSan warnings;
- `eco-run-r14-selftest.py` ALL OK;
- `run-eco-run-tests`: 170 cases, 2 failed. These are the known gdb `crash-parked-listed`
  pair; U20's four header failures now pass.

**Identity, correctness leg and measurements:** in `benchmarks/jit-runtime-opt-01/results.md`,
section "U21: warm-run tier stall".
- The AOT objects are byte-identical.
- Cold JIT objects with the fallback off are identical wherever the feedback digest is equal.
- The walk check and tiny nursery pass, including new warm-cache arms.
- Hello warm tier-ups went from 0/34 to 32/32 (wall flat, 4.30 -> 4.28 s), and the self-compile
  warm run took 2 objects through the fallback (wall +0.4 %).

Machine: Intel Xeon 6521P, 24 CPUs, Docker.

**Not done:**
- The full gate, bootstrap and `run-jit-run-e2e-tier`; they are owed on the user's go, together
  with U20's.
- A Hello row with a fallback hit (the digests did not change in the measured runs).
- A `run_cache_test.py` case.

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
   `ECO_RUN_TIER_SWAP` (U13's precedent)? **Recorded at U20 (2026-12-21): run-only**, as
   recommended, on the task's instruction to take this plan's recommendation; the user has not
   ruled on it separately.
4. **The go/no-go bars** of Acceptance: confirm or change. **Must be answered before P0 runs**
   (bars are written before measuring).
5. **AOT output change** (P1): the tiering series' AOT byte-identity rule is relaxed for P1 only, behind its
   setting, and only when S1-S3 pass and the user rules the switch-on. Confirm. **Must be answered
   before P0 runs** (P0.3/P0.4 build scratch AOT variants only, but P1.2 lands compiler code).
6. **Switch-on rulings.** Every default change (P1's compiler setting, P3/P4's
   `ECO_RUN_TIER_PROFILE`) is made only on the user's ruling after the measurement record (Goal 5).
   Confirm that a passing record is presented, not acted on. **U20 (2026-12-21):** the user ruled
   on the record: drop P3, keep P4 and switch it on.
7. **P1's JIT self-compile row** needs a compiler MLIR built with `lss-dispatch` on, i.e. a compiler
   self-build (P1.5). Go for that run when P1.5 is reached, or accept P1's JIT bar on Bench only?

---

## UNVERIFIED

- That no upstream MLIR conversion puts `!prof` on translated terminators (A.5; P0.1 checks).
- How list `case`s on hot paths are lowered (D.14).
- How `symgraph::EdgeKind` classifies a function address passed to a call (B.8; P1.3).
- ~~That `defineAbsolute` after links began is sound on JITLink and RuntimeDyld (C.9; P2.1).~~ Not
  needed: P2 defines `__eco_prof.<head>` through a second absolute-symbol generator (As built, P2).
- That RS4GC keeps or strips custom metadata on terminators and loads (Design 2 avoids relying on it).
- That every `__eco_evaldesc_*` has exactly one run-time address in AOT executables (E.18; P0.5);
  the JIT case follows from verified extraction code but is not run-checked either.
- That the data unit's link result exposes its `__eco_evaldesc_*` symbol addresses on both linkers
  without an ORC lookup (Design 5; P2.4, with a thread-0 lookup fallback).
- How `__eco_sat_begin` is declared (GC-leaf, `checkMarkerDecls`), the model for `__eco_sat_arms`
  (Design 8; P1.3).
- That HotSpot C2 inlines eco's JVM closure calls at hot sites (Non-goals; not measured).
- ~~That the four branch classes give stable keys across identical runs (Design 5; bar K1 measures).~~
  Measured in P3 (K1 92.9 %) and improved in P3.5 (97.2 %, one warm pair; As built P3.5).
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
