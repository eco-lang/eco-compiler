---
status: partial
updated: 2026-12-20
remaining: "All steps 00 to 10 and phases 6.5 and 8.5 are built; step 10 switched eco-run --optimize to tiering (2026-12-20) and wrote plans/eco-run-tiering-decision-record.md. Open: (1) the user's decisions listed in that record, section 7 (detector; loop swapping (ruled by U9 and U13); facts-delay fix; debugger behaviour; threshold knob; keep-or-drop and dev mode were ruled by U8 on 2026-12-20: tiering is kept and dev mode tiers too, built the same day); (2) the end-of-series gates were run on 2026-12-20 (results: the record, section 8): full, the whole build/test/test (also with --tier=on), stress, bootstrap, run-eco-run-cli-tests, the tiering script legs, the signal storm and the TSan drivers passed; run-jit-run-e2e, run-jit-run-e2e-gc and run-jit-run-e2e-tier failed. Investigated 2026-12-20 (the record, section 8): LiveHttpUpgradeGoneTest's hang is a race in eco/system older than the series (HoldProtocol installed after the end of input was read; not fixed, so tier-gc and tier-gc-caf0 stay red on it); TestRunThunkStackOverflowTest is level-dependent by nature and now carries -- PARITY: level, which the tier legs skip; the M6 audit of the atexit calls of steps 04 and 06 is recorded and the TLA+ canary passes. Older than the series: nine parity failures from unmasked run-dependent output, seven tiny-nursery failures the native executable shares, the malformed census/process/controls steps of run-jit-run-e2e and run-jit-run-e2e-quick, and run-eco-run-process-tests (probe elm.json). Still not run: the static musl Docker image, macOS and Windows; (3) each sub-plan's own held gates and tests not written. Step 11 (lazy loop entries, U9) is built and measured worth it; user ruling U13 shipped it on in every tiered run (ECO_RUN_TIER_SWAP=off|lazy, eager only through ECO_RUN_TIER_TEST_SWAP), built as step 11b on 2026-12-20. Step 12 (lazy and cached start-up, U10-U12, U14, U15) is built and done 2026-12-20: Hello time to main 16.43 to 8.68 s cold and 16.32 to 0.60 s warm, warm self-compile 91.2 to 72.6 s; its gates pass (the plan, As built); fill-run peak RSS misses its target (+6.7 % against +5 %)."
---

# `eco run` tiering: start at -O0, re-lower hot units at -O2 (series index)

This file is the **index** of the series `plans/eco-run-tiering-NN-<slug>.md`. It turns the design of
`plans/eco-run-jit-14-tiering-and-speculation.md` Appendix A ("hot re-lowering on the same slots",
A.1-A.13, with A.7 as amended by 14's decision record) into eleven steps, and fixes the contract
the steps share. It follows the form of `plans/eco-run-jit.md`: goal and evidence, the sub-plan
table, the contract, the open decisions, gates and measurement rules, risks, and a hand-off
section listing what each author must read.

Each sub-plan is written from this index alone (plus the code and the plans it cites) and takes
the house form of the `eco-run-jit-NN` plans: Goal; Depends on / provides; Current state
(verified, with file:line); Design; Implementation steps; Tests; Acceptance criteria; Invariants
and documentation; Risks and fallbacks; Contract changes; Open questions. **Where a sub-plan and
this index disagree on a name, a constant or a rule of the contract (Part 3), this index wins**
until the sub-plan's "Contract changes" section says otherwise and this file is updated in the
same change.

"Verified" below means read in the code on 2026-12-18. Anything not checked is marked
**UNVERIFIED**. An adversarial review of the first draft (15 findings, 2026-12-18) has been
applied; Part 8 lists what changed. The eleven sub-plans' "Index issues" and "Open questions" were
reconciled into this file on 2026-12-18 (Part 9, "Rulings"); each sub-plan now agrees with it.

---

## Part 1: goal, scope, evidence

### Goal

`eco-run` lowers every unit at `-O0` on its first call (cheap pauses, cheap speculation). A unit
that turns out hot is lowered again at `-O2` on a background compile thread, and its functions'
slots are redirected to the new bodies. Tier-0 code is never freed. No on-stack replacement of calls (but see phase 8.5, an exploration behind a test switch, user ruling U5; superseded for loops by user ruling U13: since step 11b a running loop moves into tier-1 code through a lazy loop entry, on by default), no
third level.

Two uses (14's rules):

- **A-opt:** `eco run --optimize` / `eco-run --optimize` starts at `-O0` and tiers up, instead of
  lowering every unit at `-O2` on its first call. Lazy `-O2` pays its cost in pauses, not in slow
  code.
- **A-dev:** dev mode (`-O0`) also tiers hot units up to `-O2`. The front end stays in dev mode;
  only lowering changes. Since D4's ruling (2026-12-18) A-dev is measured (09) but is **not** made
  a default by step 10: dev mode tiers only with `--tier=on` / `ECO_RUN_TIER=on`.

The tier-1 code of a hot unit must be **as good as today's lazy `-O2` code of that unit**, or the
series must say by how much it is worse and re-judge A-opt with that (D13, Part 1 "The extraction
depends on the level").

### Scope

In: Linux x86-64 (glibc dev builds; static musl where the user's Docker check confirms it),
`eco-run` and `eco run`, the lazy engine (05), speculation (06), the cache (13), tooling (15),
`EcoRunner` and `ecoc -emit=jit` as test hosts (tiering available there through
`ECO_RUNNER_FLAGS`, off by default for ever).

### Non-goals

- macOS arm64 and Windows (off until shown, 14 A.11); eager mode (`--eager`, `ECO_JIT_EAGER=1`);
  one compile thread.
- AOT `eco make` (its objects must stay byte-identical, as in every eco-run-jit plan).
- OSR, a third level, freeing tier-0 code, re-lowering a unit twice, tiering down. (Amended by user ruling U5: moving a running loop to tier-1 code at a back edge is explored in phase 8.5, behind a switch of the test hosts only; it is not part of what step 10 ships unless the user rules so. Superseded for loops by user ruling U13, 2026-12-20: lazy loop entries (step 11) ship on in every tiered run; OSR of anything other than a loop at a back edge stays a non-goal.)
- Profile data kept between runs (hotness is static and in-run only; a cached tier-1 object is
  used only once its unit is hot **in this run**). A cache of the prepared set (step 12) is not
  profile data: it is a function of the program and the settings, and its `hot` manifest entries are
  used only by a tier job after the unit became hot in this run.
- Any change under `runtime/src/allocator/` (no recommended option needs one; D2 (b) would, Part 4).

### Evidence (corrected 2026-12-18)

| source | finding |
|---|---|
| 14, decision record (2026-12-17; `plan` speculation, 3 threads, unbounded; LLVM assertions OFF; `devbox-i5-12600h`, 12 CPUs) | self-build, **perf** runs: opt `-O0` 153.3 s, `-O2` 150.1 s, Model A's tiered prediction **116.8 s**; dev 179.9 / 171.2 / **143.6 s** (plain runs: opt 153.3 / 147.8 s, dev 181.0 / 167.9 s). Lazy `-O2` spends about 58 s in pauses (56.3-56.5 s of them on-demand lowering) against 17-18 s at `-O0`. About 1,000 units hold 90 % of the mutator's unit time; the model re-lowers 828-880 units for 19.5-20.2 s of background CPU. Both rules GO, **provisional** (no real detection, thread competition or live frames). **Caveat (D13):** every `-O2` figure the model used (per-unit speed ratios r(u), lowering costs L_2) was measured on lazy `-O2`, whose units carry cross-unit import copies built at `-O2`; the tiering design of the first draft would not have produced that code |
| 14, held-back variants (14 `:925-930`) | tier jobs held back until speculation is idle: on the **`-O2` log's** speculation timeline (last speculative lowering 135.0 / 132.0 s after main) both margins vanish (dev 172.90 s, opt 152.96 s); on the **`-O0` log's** timeline, which is the tiered run's own speculation (34.5 / 35.0 s after main), the predictions are 146.84 s (dev) and 122.25 s (opt) and **both GOs hold**. Since 2026-12-17 the quiet stop (HEAP_103) ends speculation still earlier. So "tier jobs after speculation stops" is a live option (D3 (b')), not a refuted one |
| 14, Hello build (P_short) | opt `-O0` 33.6 s against `-O2` 78.1 s (dev 34.1 / 84.8 s) |
| code speed, `-O0` against `-O2` | jit-core geomean `eco-run-dev-O0` / `eco-run-dev-O2` **2.07** (14's peak session, 26 workloads, lazy `-O2` with `-O2` split facts); AOT dev suite 2.21 (14 Current state 5). The outline's "2.16 x on Bench's geomean, 8.3 x on matmul" has no source in the plans or benchmarks: **UNVERIFIED**, not used |
| speculation loop (2026-12-18, `benchmarks/spec-predict-loop.md`, method `04-wrappers-depth`, landed as 06's "Wrappers transparent, calls beyond the first step") | `refs`, reach 3, quiet stop, wrapper-only units transparent, direct calls only beyond depth 1: optimized self-build **`-O2` 137.98 s** (mean of 2), **`-O0` 145.72 s** (1 run); `-O2` lazy pauses 59.6-60.5 s, `-O0` 17.7 s (baseline row). **The bar has moved:** `-O2` is now 5 % faster than `-O0` on the self-build (14: 2-7 %), and its pauses are unchanged, so 14's verdicts must be taken again (step 00) |
| `-O0` speculation | about 3.8 x cheaper per unit than `-O2`: baseline `-O0` 37,440 units for 57.1 CPU-s (29.6 wasted), `-O2` 36,904 units for 215.3 CPU-s (116.5 wasted) (`spec-predict-loop/00-baseline/results.md`) |
| memory | the `-O0` optimized self-build peaks at 10,577,340 kB = **10.09 GiB** (`spec-predict-loop/00-baseline/results.md:84`); 14: 9.9-10.1 GiB at either level |
| `eco-run` default level | `-O0` since 2026-12-18; `--optimize` only sets `optLevel = 2` (`EcoRunDriver.cpp:502-503`; `Options` has no separate field, `EcoRunDriver.h:44`); `eco run` passes `-O<n>` from its mode (`EcoRunLaunch.hpp:177-178`) |
| idle compile threads (verified) | after `main` with speculation on, compile thread 0 serves demand and publication, threads 1..S speculate, and threads S+1..T-1 **take no work at all** (`UnitScheduler::speculativeRole`, `takeItem`, `threadMain`, `EcoUnitScheduler.cpp:152-174, 286-351`). On 12 CPUs T = 8, S = 3: four compile threads idle. On 4 CPUs T = 4, S = 1: two idle. **Idle threads are not idle CPUs:** on 4 CPUs the mutator, thread 0, S, two tier threads and up to 4 GC markers compete |

### What the code gives tiering, and what it does not (verified 2026-12-18)

- **The extraction depends on the level (review finding 1).** Translation has no level
  (`translateModuleToLLVMIR`, `EcoUnitLowering.cpp:240`), but the engine builds **one** set of
  split facts, at the base level (`EcoLazyEngine.cpp:266-267`,
  `splitFactsParamsForLevel(lowering.optLevel)`), and at `-O0` those facts make no `$cap` import
  copies, no leaf import copies and no solo inline stamps (`EcoSplit.cpp:945-952`; consumed by
  `cloneUnitModule`). A unit cloned with `-O0` facts and lowered at `-O2` therefore inlines
  nothing across units: its calls to small leaves of other units stay slot calls. That is weaker
  code than lazy `-O2`. The **unit plan** does not depend on the level
  (`buildUnitPlan(module, maxOps)`, `EcoUnitPlan.h:95`; CGEN_106), so a unit's membership and
  owned functions are the same at every level; only the non-owned import copies (hidden
  `available_externally`) and the solo stamps differ. The solo stamp (the passthrough
  `function-inline-threshold`) is also put on **owned** clones the facts mark solo
  (`EcoSplit.cpp:589-591, 597-599`), so owned definitions of the two unit modules differ in that
  function attribute only (02's test 2 checks it). D13 decides.
- **Renaming in one place.** `renameLazyUnitBodies` (`EcoBackend.cpp:958-995`) names bodies
  `"__eco_body." + n` and fails the whole unit if an owned function has no definition after
  optimisation (`:968-973`); callers check the prefix in `linkAndPublish` (`EcoLazyEngine.cpp:1142`)
  and in the cache's pre-link check (`EcoLazyEngine.cpp:449`).
- **Concurrent-safe registries.** Stack maps: `addSection` may run on any thread while the mutator
  looks up (HEAP_100, immutable snapshots). JIT code ranges: one `JitCode` `Code` range covers the
  whole slab, added before the program runs (`EcoLazyEngine.cpp:849`; HEAP_101), so tier-1 code
  needs no new range. Code map: lock-free readers (`JitCodeMap.cpp:48-89`). Perf map: written
  under a mutex, no in-process readers. Collections run only on the mutator (HEAP_102).
- **But the GC walk reads the public unwinder.** HEAP_101: "A JIT frame without a record takes one
  step of the public libunwind", and check mode uses it too; tier links (on compile thread 0, R-A) register FDEs with
  that same libunwind (`__unw_add_dynamic_eh_frame_section`, `EcoJITLink.cpp:454-458`;
  `__register_frame`, `EcoJIT.cpp:142-174`). Check mode's all-unwinder walk also steps **every**
  frame with it (`unw_step`, `StackUnwind.cpp:440`). The glibc build in this container takes a
  reader-writer lock (`libunwind.so.1.0` and `libunwind.a` import `pthread_rwlock_{rdlock,wrlock,
  unlock}`, verified by symbols, 03's Current state 6). The pinned source, the musl image's build
  recipes and the 0.2.0-rc1 static musl archive are **verified locked** too (D14, resolved
  2026-12-18; evidence in 03's Current state 6); 03's `check-public-unwind` confirms it per build.
- **The packed slab.** Code of all objects is packed densely (`CodeSlab::allocateCode`), and a link
  makes the page holding the current code end writable (`CodeSlab::prepareLink`,
  `CodeSlab.cpp:164-188`) until `endLink`. That page may hold published code, so a link while the
  mutator runs can fault it; `linkAndPublish` aborts if the mutator is not parked
  (`EcoLazyEngine.cpp:1108-1119`). HEAP_102 names the ways out ("pages of their own or a dual
  mapping"). Packing is not free to give up: "one page per unit cost the run 20 % on Bench"
  (`CodeSlab.h:14-17`). JITLink's page-granular layout, `SlabLayout::Pages`
  (`EcoJITLink.cpp:195-211`), is chosen per engine (`EcoJIT.cpp:585`), takes `slab.allocate` pages
  for **every** segment (data included), and would not help: `linkObject` still opens the window
  at the page holding the code end (`CodeSlab.cpp:171`) and `endLink` re-protects every page from
  it to the code end read-execute (`CodeSlab.cpp:190-206`), data pages included. So `FreshPages`
  is one mechanism for both linkers: `prepareLink(bytes, FreshPages)` first moves the code end to
  a page boundary, and JITLink keeps its packed memory manager (03, Rulings R3). RuntimeDyld
  allocates through `CodeSlab::allocateCode` directly (`EcoJIT.cpp:203-212`). The mutator is
  parked at every demand pause (`EcoLazyEngine.cpp:1255`) until the scheduler marks the unit
  `Published` (`EcoUnitScheduler.cpp:375, 564`), when a packed link is sound today.
- **Slot stores** are release stores (`StubBlock::publish`, `EcoStubBlock.h:82-84`); calls between
  units load the slot each time (volatile load, `EcoBackend.cpp:950-951`), so a redirect is picked
  up by every later cross-unit call.
- **Cancellation, fatal errors, exit.** Speculative jobs take a cancel flag; `finishForExit`
  cancels them and waits (`EcoUnitScheduler.h:306-314`). An LLVM fatal error is absorbed only
  inside `lowerUnitModule`'s backend stage (a scope ending when it returns,
  `EcoUnitLowering.cpp:38-42, 251`; `absorbSpeculativeFatal`, `EcoLazyEngine.cpp:1324-1331`), so
  a fatal error from the linker can never be absorbed.
- **Initialisers.** Under `ECO_CALL_CENSUS` every unit object carries `.init_array` (the call
  census's registration, `EcoLazyEngine.cpp:1175-1186`), so tier-1 objects would all be refused.
  `callCensusEnabled()` is in an anonymous namespace (`EcoBackend.cpp:103-1000`, definition
  `:202-208`); 06 exports it for the `census` off reason.
- **Flags of the test hosts.** `ECO_RUNNER_FLAGS` is parsed by one function, `applyLoadFlags`
  (`EcoProgramLoader.cpp:109-135`), used by `EcoRunner` (`EcoRunner.cpp:104-109`) and `ecoc`
  (`ecoc.cpp:418-420`); it knows `-O<n>`, `--eager`, `--jit-threads=`, `--speculate=` only.

---

## Part 2: the sub-plan series

Numbered in implementation order. **Every step lands with the tree green and tiering off by
default; only step 10 changes a default.** **Steps 00-10 are all implemented, in order (user ruling
U3, Part 9):** no measurement result stops or skips a step. Every GO / NO-GO verdict and PASS / FAIL
bar is recorded and carried to the series' final decision record (Part 5, "Final decision");
measurements still set the values and choose between the options they were planned to choose.
Correctness and soundness are not relaxed: a correctness blocker stops a step until fixed.

Kinds: **measurement** adds no product code (scripts under `benchmarks/`, scratch binaries never
landed); **prototype** builds throw-away code kept as a patch, never landed (D11); **product**
lands code.

| NN | file | scope | depends on | kind | done means |
|---|---|---|---|---|---|
| 00 | `eco-run-tiering-00-remeasure.md` | Re-run 14's measurement (`benchmarks/eco-run-r14.py collect` + `rules`) on today's engine (`refs`, reach 3, wrapper-transparent depth rule, `-O0` default; every run passes `-O<l>` explicitly). **Measure the honest tier-1 code (D13):** besides 14's twelve runs, the P_long plain and perf runs of both modes with **lazy `-O2` on base-level facts** (Part 5, "Runs of step 00"), and Model A evaluated twice: with `-O2` costs and speeds from lazy `-O2` (what D13 (a) gives) and from lazy `-O2` on `-O0` facts (what D13 (b) gives); also the cost of building `-O2` split facts (time, RSS). Extend the script (with its self-test) for: hot time per unit **by unit ops** (to propose `kTierMaxUnitOps`), the ops-to-`-O2`-lowering-time relation, the hot time in the init unit and in pinned units, Model A with k = 2 and k = T-1-S and with the `-O0`-timeline held-back variant, the slab bytes of the switched units' `-O2` objects, and, for information, `-O1` (D5). Fixes the bars of Part 5 (D12). | none (a bootstrap; `sudo -n perf`) | measurement | A decision record with R-14A-dev and R-14A-opt verdicts under D13 (a) and (b), the extra tables, the proposed `kTierMaxUnitOps`, theta and k, the D13 recommendation confirmed or changed, and Part 5's bars filled in; **01's inputs kept in the durable folder `/home/dev/ecorun-keep/tier00/`**: the hot lists `hotlist-<mode>-<a\|b>.csv` (keyed by head name, with `hot_s`), the pinned `compiler-dev.mlir` (r14 deletes the dev MLIR at session end, `eco-run-r14.py:571-585, 644`), the scratch binary, and for 09 `compiler.mlir` with `SOURCES.sha256`. The verdicts are recorded and carried forward; no verdict stops the series (U3). Model A leaves out every cost but the facts build (thread competition, publication, sampling, no OSR), so a GO is necessary, not sufficient; if both verdicts are `not evaluated` the session is void and is taken again (00 4.12). |
| 01 | `eco-run-tiering-01-prototype.md` | 14 A.13 item 2, as a patch: tier-1 objects of real units (fixed hot list from 00's profile), extracted with `-O2` facts (D13 (a)) and, in one arm, with base facts (D13 (b)), lowered at `-O2` with `__eco_hot.` bodies, redirected with `membarrier` + release stores, during the compiler's self-build (opt and dev MLIR). **Arms** (each a row): P1 correctness under `ECO_GC_WALK_CHECK=1` and the tiny nursery; **threads (D3)**: P2 idle threads S+1..T-1, P3 speculative threads only after new speculative work has stopped (quiet stop), P4 speculative threads ahead of not-yet-started speculative jobs; **placement (D2)**: P5 fresh pages always (not a separate run: the placement of the thread arms P2-P4, reported on the chosen thread arm's row), P6 packed links done at demand pauses (mutator parked) with fresh pages only when no pause comes within N ms (`kTierPackWaitMs`, 100 ms provisional); **layout cost**: P7 steady-state Bench (jit-core and `json=25000 --warmup 262 --runs 10`) with every unit tiered **synchronously inside its demand pause** (arms `sync-packed` and `sync-fresh`, so only placement differs), hot code all on fresh pages against all packed; bar 4 applies to both uses (A-opt and A-dev), checked here on P7's rows; **sampler**: P8 the sampler's cost alone (timer + handler + ring, no consumer) and any breakage under it (no `EINTR` evidence: a CPU-time timer does not fire while the mutator blocks); deciding rows run twice, interleaved, against 01's own `off` baselines (00 is a drift check), with thresholds max(1 %, 2 x spread); the hot list is an oracle, so `list` rows are optimistic and the GO adds P8's cost; **small machine**: the best arm again under `taskset -c 0-3`. | 00 | prototype | A decision record: GO / NO-GO against 00's bars with real effects; the answers to D2 and D3 (with k and the 4-CPU result) and to D13 if 00 left it open; P7's layout cost; P8's overhead; the patch and notes under `benchmarks/eco-run-tiering-proto/` (`step.patch`, `NOTES.md`, `results.md`, and the row runner `proto-run.py` that 09 reuses), the tree restored. The prototype's fresh-page placement is 03's mechanism (Rulings R3), not a per-link JITLink layout. The verdicts are recorded; no verdict stops the series (U3). |
| 02 | `eco-run-tiering-02-hot-objects.md` | Tier-1 lowering in the backend and unit lowering, unused by the engine yet. Creates `runtime/src/jit/EcoTiering.h` (with `kTierUpLevel`). `UnitRequest::bodyPrefix`, module name `eco-hot-<head>` (`hotUnitRequestFor`), `LazyUnitNames::bodyPrefix`, `renameLazyUnitBodies` with the prefix; the per-member ABI stability check (D6) reported as `LoweredUnit::abiStable`; extraction of a tier-1 unit with split facts built at `kTierUpLevel` (D13 (a): `buildSplitFacts` with `splitFactsParamsForLevel(kTierUpLevel)` and `buildUnitModuleFor`; no new EcoSplit API expected); the object check `eco::hotObjectRefusal` (no initialiser, no data, no global symbol but the bodies), used by `lowerUnitModule` for hot objects and by 07 on a hit; the cache key's field-count guards classify the new fields; `eco-native-lower-check --hot-unit=<head>` (repeatable) and `--hot-all` dump tier-1 objects. | 01 | product | Unit tests lower units of the `test/codegen` pipeline fixtures and the synthetic program at `-O0` (base facts) and at `-O2` (tier facts) with both prefixes, and the tool covers whole real programs (Bench, HttpEcho) in the gates: same owned members, identical ABI hashes, tier-1 module has the import copies lazy `-O2` has; tier-0 objects and AOT objects byte-identical to before; CGEN_107 added, CGEN_106 amended; legs green. |
| 03 | `eco-run-tiering-03-concurrent-publication.md` | Publication while the mutator runs (A.5, A.6), in the placement D2 chose: `LinkPlacement::FreshPages`, one mechanism for both linkers (`CodeSlab::prepareLink(bytes, FreshPages)` moves the code end to a page boundary; JITLink keeps its packed memory manager); if 01 chose P6, also the "packed at a demand pause" path (`publishHot`'s placement argument). `LazyEngine::publishHot` (enforces `kTierSlabReserve` itself); `addPublishHook`; `StubBlock::redirect` and `EcoSlot.h`; `CoreSync` (`membarrier`), enabled by an explicit `LazyEngineOptions::coreSync`, and `HotPublication`; `kTierSlabReserve`. The public-libunwind thread-safety check (`check-public-unwind`, glibc and static musl). Exercised by tests calling the engine API directly (a mutator thread calling hot functions in a loop, including JIT frames without a stack-map record, while another thread publishes), under `ECO_GC_WALK_CHECK=1` and the tiny nursery, and by the new standalone `jit-tier-tsan`. | 02 | product | HEAP_105 added, HEAP_102, HEAP_101 and CGEN_106 (slot contents) amended; the redirect test passes 1,000 rounds under walk check and tiny nursery on both linkers; `jit-tier-tsan` clean; the unwinder check recorded; no file under `runtime/src/allocator/` changed; legs green. |
| 04 | `eco-run-tiering-04-mutator-signals.md` | The prerequisite of sampling (D1, D8): pick the sampler's signal (`eco::platform::kSampleSignal` = 61, `SIGRTMAX-3` under glibc; free in glibc and musl); the reservation API `eco_signal_reserve` / `eco_signal_reserved` in the new `runtime/src/platform/SignalReserve.{hpp,cpp}` (Part 3.1) and `SignalService::subscribe` refusing a reserved signal (a declared difference); exec and spawn reset the reserved signals (F1, F2); the `EINTR` audit of every blocking call **the mutator can reach** in `runtime/src`, `elm-kernel`, `system-kernel`, `experimental-kernel`, `eco-kernel`, `elm-explorations-kernel`, and in the third-party libraries (libcurl from `runtime/src/platform/HttpService.cpp` and `system-kernel/src/eco-system/HttpStream/HttpTransfer.cpp`, OpenSSL from `system-kernel/src/eco-system/Tls/TlsTransport.cpp`; 04 found neither on the mutator): calls that never restart under `SA_RESTART` (`poll`, `ppoll`, `select`, `pselect`, `epoll_wait`, `nanosleep`, `clock_nanosleep`, `sigtimedwait`, `sigwaitinfo`, `sigsuspend`, socket calls with `SO_RCVTIMEO`/`SO_SNDTIMEO`, `connect`, `inotify` reads on old kernels; `FUTEX_WAIT` and `sem_timedwait` restart since Linux 2.6.22) **and short reads and writes** (a signal after a partial transfer returns a short count even with `SA_RESTART`). Fixes with tests that failed first (the two `close`-retry defects 04 found on reactor and pool threads are outside this series, Part 9); a stress leg (`run-signal-storm`, test hook `ECO_TEST_SIGNAL_STORM_HZ`) sends the signal at 10 kHz to the mutator of the E2E I/O programs. | 01 (D1 = sampling) | product | SYS_013 added, SYS_003 amended; the audit table in the sub-plan, every listed site fixed or shown safe; the stress leg green; legs green. May be built in parallel with 02-03 (it touches `runtime/src/platform`, the kernels, their tests, two run-only lines of `EcoRunCacheEnv.def` and one top-level CMake target; none conflicts with 02-03). **Dropped** if D1 = counters. **Built 2026-12-19 (`partial`: held gates only); no blocking call on the mutator failed under the storm; a debugger stops at signal 61 unless told `handle SIG61 nostop noprint pass` (05 documents it); see 04 "As built".** |
| 05 | `eco-run-tiering-05-hot-sampler.md` | Hot detection without tier-ups (A.3): `HotSampler` (per-thread CPU timer on the mutator, `timer_create` on `pthread_getcpuclockid`, `SIGEV_THREAD_ID`, period `kTierSamplePeriod`; the handler stores the interrupted PC and the timer overrun count into a lock-free ring, never calls libunwind or allocates); `UnitCodeIndex`, fed by the engine's publication hook in both `linkAndPublish` and `publishHot` (merge order: after 03); the monitor thread; stop order at exit (`timer_delete` before the ring is retired; ring and handler never freed). Introduces `--tier=off\|on`, `ECO_RUN_TIER`, `ECO_RUN_TIER_HOT_MS`, `TierPolicy`, `TierOff` (all reasons) and `resolveTierPolicy` (producing `Flag`, `Environment`, `Eager`, `Platform`, `Timer`), `eco::run::Options::{tier, tierHotMs}`, `LoadOptions`/`LazyEngineOptions::{tier, tierHotNs}`, `LinkedProgram::{tier, tierOff}`, the alias `kTierSampleSignal`, and `--tier=` in `applyLoadFlags`; `eco-run` reserves the signal always; in this step `on` only samples and writes `hot.csv` (no re-lowering). Measures the real timer granularity (scheduler tick). | 03, 04 (D1 = counters: 03 only, and this step becomes "entry counters", Part 4) | product | SYS_014 added; on the self-build `--tier=on` writes `hot.csv` whose ranking agrees with **the same run's** perf attribution (Spearman rho >= 0.9, recall 1.0 above 2 x theta + 4 effective periods; rho against 00's run reported, 05 Acceptance 5); sampler overhead measured against Part 5's sampler-cost bound (a miss is recorded, U3); outputs identical; legs green. |
| 06 | `eco-run-tiering-06-tier-scheduler.md` | Tiering end to end, off by default: per-unit `TierState` (Part 3.2), `WorkKind::TierUp`, `LowerReason::TierUp`, the tier queue and the thread rule of D3, memory admission and slab reserve, cancellation and `finishForExit`, failure semantics (Part 3.4), the `kTierUpLevel` split facts built once on a tier thread, serially, cancellable and admitted (D13 (a), R-C), the engine's tier job (stages 1-2 with `__eco_hot.` bodies, **no cache: `CacheUse::None` until 07**, then `publishHot`), the monitor's queueing, `ECO_RUN_TIER_HOT_MS=0`, `LazyTotals` tier fields, unit-log rows and columns, report rows, `--verbose` lines, `LoadOptions`/`EcoRunner` plumbing, the tiering-off reasons (incl. `census`), the exit test (20 exits during tier jobs) and A.8's LLVM-statics question, the test build (`ECO_RUN_TIER_TESTING` on the test hosts `eco-run-tiertest`, `EcoRunner`, `ecoc`; the engine has plain option fields `tierSelect`, `tierDrainLimit`, `tierSync`, `tierHoldLower`; fixed list, every second eligible unit, **sync mode** (tier-up inside the first demand pause, R-B), drain before exit), the per-program `Hot` count and `tier_eligible`, the `tier-check` unit-log row, the tier-0 ABI rule (D19). Sub-steps 06.1-06.6. | 02, 03, 05 | product | HEAP_106 added; HEAP_102, HEAP_103, HEAP_105, SYS_009, CGEN_107 and JITC_003 (D19) amended; with tiering forced in the test build's sync mode (Part 5, "Forced legs") the JIT E2E suites (filtered), `run-eco-run-tests`, stress and tiny nursery are green with identical outputs and **every program runs tier-1 code** (`tierEntries >= 1`, `tierFirstCallsTier0 == 0`, 3.1); the drain-at-exit leg covers the exit path; the exit tests pass (a deterministic in-flight hold and the atexit checker, 06); `jit-scheduler-tsan` extended and clean; default off, so every existing leg unchanged; legs green. |
| 6.5 | `eco-run-tiering-06x5-counting-detector.md` | **Phase 6.5 (counting detector), an exploration (user ruling U4; not plan 06's sub-step 06.5).** D1 (b) built beside the sampler, never instead of it: one 8-byte counter per eligible unit in a counter page of the code slab, a plain load / add / store at each tier-0 body's entry, the counting form a **keyed field of the request** (`UnitRequest::counting`, a key line only when set, so uncounted keys and objects are unchanged and tier-1 objects never count); 05's monitor reads the counters through a detector seam (`HotSource`), no signal or timer in that mode; the threshold in calls (`kTierHotCalls`, calibrated on the development set against theta); a back-edge variant (`count-loops`) last, on a reduced row set. Switch **in the test hosts only**: `ECO_RUN_TIER_TEST_DETECT=sample\|count\|count-loops`, default `sample`, not a product option. Measures, same binary (`eco-run-tiertest`), interleaved, at least 3 repeats: self-compile (opt, dev), the compiler building Hello, jit-core, json-long and four separating workloads, each with tiering off, `sample`, `count`, and each detector alone; wall, CPU, RSS, units tiered, tier work, detection lag, precision / recall against 00's oracle lists, the increments' cost, code size. | 06 | product behind a test-only switch + measurement | A decision record with a fixed table and a rule fixed beforehand (counting better / no different / worse / mixed); no default changes and **step 10 ships sampling unless the user rules otherwise on that record**; with the default detector tier-0 and AOT objects byte-identical and every leg unchanged; under `count` outputs identical in the count legs; CGEN_108 added, CGEN_106 and SYS_014 amended; the removal list if counting is not kept. No figure stops the series (U3). **Built 2026-12-19** (C0 to C9; `kTierHotCalls` = 102,400, calibrated; a drain under a counting detector first takes a final count). Record: by the fixed rule entry counting is **worse** than sampling (no different on the two self-compiles and the Hello build, 16.7 % slower on the held-out jit-core geomean, and it never sees long calls); `count-loops` reads no different from sampling on jit-core and 2.9 % better on the optimized self-compile, at a higher tier-0 cost. The default did not move; the user's ruling on the record is owed. |
| 07 | `eco-run-tiering-07-cache.md` | Tier-1 objects in the unit cache (A.10): `CachedKind::HotUnit`, the key (the tier-1 unit module's digest, level, prefix and module name through `UnitRequest`), lookup in the tier job (never before main, never before the unit is hot), store after `publishHot` only (JITC_003's rule), the pre-link check with the prefix, the cache report's reason `tier`. | 06 (lands after phase 6.5: both edit the request key and `LazyEngine::request`) | product | A warm second run tiers the same units from the cache (unit log `cache` = hit on `tier` rows) with identical output, **proved by the engine test `JitTierCache/*`** (a synchronous fake cache); the `run_cache_test.py` cases `tier-store-after-publish` and `tier-warm` are best-effort (stores race exit, JITC_003); a cold run stores tier-1 entries only for published tier-ups; JITC_001 and JITC_003 amended (JITC_004 only if amendment does not fit); `run-eco-run-cache-test`, `run_cache_test.py`, `check-run-cache-env` green. |
| 08 | `eco-run-tiering-08-tooling.md` | Tooling (A.12): perf map, jitdump, gdb registration and the crash-report code map see tier-1 objects (perf map and code map through `objectLinked`; jitdump and gdb through the link plugins on the same object layer, which 03's fresh-page links go through unchanged); the crash report marks a compile thread in a tier job `(tier-up)` (`CrashLoweringKind`); names stay raw: `__eco_hot.<n>+0x.. [jit]` in crash reports, `__eco_hot.<n>` in the perf map (as `__eco_body.<n>` today, `run-eco-run-tests.sh:826-833`); a crash inside tier-1 code and inside tier-0 code after the redirect both name the right body; `docs/eco-run.md`'s profiling section explains two bodies per function. | 06 | product | SYS_011 amended; `run-eco-run-tests` gains cases for both crash sites and the perf map; legs green. |
| 8.5 | `eco-run-tiering-08x5-loop-swapping.md` | **Phase 8.5 (loop swapping, on-stack replacement), an exploration (user ruling U5).** Moves an activation that is running a loop in tier-0 code into tier-1 code at a back edge, without waiting for the call to return. Both lowerings plan the loops of a unit on the translated IR, which is the same for both tiers (CGEN_106, CGEN_107): the tier-0 object gets a **swap site** on each admitted back edge (a volatile load of the unit's swap word and a never-taken branch; when the word is set, the live-ins are stored into a transfer area and a `musttail` call of the function's own type jumps to the loop entry, so the tier-0 frame is replaced, never left underneath); the tier-1 object gets one **loop entry** `__eco_loop.<k>.<f>` per admitted loop (the function entered at that loop's header). The form is a **keyed field of the request** (`UnitRequest::loopSwap`, a key line only when set, so other keys and objects are unchanged); a swap page in the code slab holds the transfer area and one word per unit, written by `publishHot` after the slot stores when the two lowerings' swap facts are equal. No frame reconstruction, no stack-map reading, no new dialect op, no plain-call fallback (a loop without a guaranteed tail call is not swapped); units that cannot tier (above `kTierMaxUnitOps`, not `abiStable`) are not swapped. Works under every detector (a sampled-hot unit needs no counter). Switch **in the test hosts only**: `ECO_RUN_TIER_TEST_SWAP=off\|check\|on\|only`, default `off`, not a product option. Measures, same binary, interleaved, at least 3 passes: `sample` and `count-loops`, each without swapping, with it, and with the check alone, on both self-compiles, the Hello build, jit-core, json-long, `LongCalls` and a one-call loop. | 08 (and 07: both edit the request key, `hotObjectRefusal`'s use and `publishHot`) | product behind a test-only switch + measurement | A census of which loops can be swapped; a decision record with a rule fixed beforehand (swapping better / no different / worse / mixed per detector, and three flags); no default changes and **step 10 ships without loop swapping unless the user rules otherwise on that record**; with the switch off every object and leg unchanged; in the swap legs outputs identical; CGEN_109 and HEAP_107 added, CGEN_106, CGEN_107, CGEN_108 and HEAP_105 amended; the removal list if swapping is not kept. No figure stops the series (U3). **Built and measured 2026-12-19** (its Decision record): under count-loops swapping is worse on the self-compile (+3 to 5 % wall, +11 % CPU) and Bench (+2.6 %) because each tier-1 object is lowered with its loop entries, better only on long-running loops (OneLongCall -40 %); the check alone costs about 1 %; default off, the ruling is the user's. |
| 09 | `eco-run-tiering-09-tuning.md` | **As built (2026-12-19; ruled during the build, see step report): under U6 and U7 the step tuned `kTierHotCalls` (kept, 102,400) and `kTierMaxUnitOps` (8192) with one run per candidate, froze k, and took one evaluation on the frozen binary with one run per row; the sampler constants were not tuned; its decision record has the bars.** As planned: Freeze theta (00's) and k (01's; ruling R-G: compiler evidence, not re-tuned) and `kTierMaxUnitOps` (00's, by D7's maximum rule; 09 checks it); tune only what Bench can move, `kTierSamplePeriod` and, under D2 (a'), `kTierPackWaitMs` / `kTierLinksPerPause`, on the **tuning half of the development set** (Bench and Hello **run as guests**; jit-core split by category before any row, bars 3b and 4 judged on the held-out half; a candidate within noise keeps the provisional value), then measure the frozen constants once on the **evaluation set** (the compiler: optimized and dev self-build, the compiler building Hello (bar 3), `make --optimize` of Bench) against Part 5's bars, with tiering on, against **same-binary baselines** (`--tier=off`, interleaved with the tiered runs; 00's figures are a drift check; 09's "inconclusive" rule); the same on 4 CPUs (`taskset -c 0-3`); the A-opt stack check (A.11: the deepest-recursion E2E programs at `-O0` under the 64 MiB mutator stack); peak RSS. A constants-only product change (`EcoTiering.h`: the period and, under D2 (a'), the pack-wait pair; theta, k and the ops cap are frozen as 00/01 set them, R-G); D5's `-O1` is measured with a scratch binary only. The spec-predict harness gains environment overrides (`SPEC_KEEP`, `SPEC_RAW_ROOT`, `SPEC_LOOP_DIR`, `PEAK_FLAGS`, `PROBE_FLAGS`, `SELF_MLIR`, `SELF_LIMIT_S`, `STARTUP_LIMIT_SCALE`, `SPEC_PASS_ENV`; it already reads `SPEC_RECORD_EXPECTED`), the driver `benchmarks/eco-run-tier09.sh` and the inputs `/home/dev/ecorun-keep/tier09-inputs`. | 06, 07, 08, 8.5 | measurement (+ constants) | A decision record: the frozen constants, every bar of Part 5 PASS / FAIL on 12 and 4 CPUs, the A-opt and A-dev verdicts as evidence for the final decision record (Part 5; neither gates step 10, U3). Any constant changed after seeing the evaluation set is a new method, measured again from the start. |
| 10 | `eco-run-tiering-10-switch-on.md` | **As built 2026-12-20: count-loops detector (U6), no timer probe, no threshold option, decision record in `plans/eco-run-tiering-decision-record.md`; see the plan's "As built".** Switch it on per D4 (ruled 2026-12-18: `--optimize` tiers, dev mode stays off): `kDefaultTierPolicy` stays `Off` (mapped from `Default` in the eco-run driver only; `--optimize` maps `Default` to `On` by itself), `eco::run::Options::optimize`, `chooseRunLevel` and the meaning of `--optimize` with and without `--tier=off`, the pre-flight `tierPreflight` (membarrier and timer checked before the level is chosen), `eco run`'s argv (`EcoRunRequest::optimize`, `EcoRunLaunch.hpp`/`.cpp`; the decision in `Terminal/Make.elm` `runLevel`, carried as level code `-2`), an audit and pin of existing tests before the flip with a preview run (step 3a), the parity-gate legs `tier-all` and `tier-half` in sync mode, `tier-drain` and `tier-default` (`aot-e2e-runner --require-hot`, target `run-jit-run-e2e-tier`, each leg its own `--tag`), `ECO_CAF_PERMANENT` on and `=0` under the tiny nursery with tiering forced, an `ECO_JIT_LINKER=rtdyld` leg, docs (`docs/eco-run.md`, `docs/options.md`, `design_docs/theory/backend/native-drivers.md` incl. `:98` "published or redirected", `plans/eco-run-jit.md` 3.2 rewritten to the current command line), SYS_010 amended, and the full gate and bootstrap **on the user's go** ("bootstrap" = `--target bootstrap` plus the compiler's self-build through `eco-run --optimize` with the new defaults, output the fixed point); the final decision record (Part 5, "Final decision"). | 09 | product | `--optimize` tiers by default (D4, U1, U3: whatever 09's bars say); dev mode stays off by default (`tier: off (default)`); the final decision record (Part 5, "Final decision") handed to the user for the keep-or-drop decision; every leg and the parity legs green (in the sync legs each tiered program ran tier-1 code); the user's full gate and bootstrap recorded (or listed as remaining with `status: partial`); this index's status `done`. |
| 11 | `eco-run-tiering-11-lazy-loop-entries.md` | **Step 11 (lazy loop entries), user ruling U9; shipped on by U13 (2026-12-20).** **As built and ruled: lazy loop swapping is on in every tiered run of eco-run (dev and optimized mode), `ECO_RUN_TIER_SWAP=off\|lazy` (default `lazy`, keyed in the object cache) turns it off for diagnosis, eager stays reachable only through `ECO_RUN_TIER_TEST_SWAP`; measured worth it (OneLongCall 8.54 s off to 5.12 s lazy, the self-compile and Bench within the lazy check's cost + 1 %); see the plan's As built and its U13 addendum.** As planned (U9): loop swapping stays behind `ECO_RUN_TIER_TEST_SWAP`, off. A unit tiers without loop entries (its tier-1 object is the switch-off object). Tier-0 code carries a lazy swap site per admitted back edge: a volatile load of the loop's own word in the swap page. At the unit's tier-1 publication the engine sets each loop word to a countdown (`kTierLoopRequestAfter`, provisional 4096); the back edge that counts it to 0 requests that loop's entry with a plain store; the monitor sees it after its round and queues an entry job (`requestLoopEntry`); a tier thread lowers one entry object (`__eco_loop.<k>.<f>` only, from the tier-1 unit module, members as import copies), thread 0 links it on fresh pages and arms the loop word after `membarrier`; the running call transfers at a later back edge. Entry jobs come before unit jobs; no retry; not cached. New switch values `lazy`, `lazy-check`, `lazy-only` (deterministic: sync, slots not redirected, the requesting back edge waits until armed); eager modes kept for comparison. Measured: off, lazy-check, lazy, eager on OneLongCall, LongCalls, the optimized self-compile, Bench jit-core, Hello (off, lazy). | 8.5, 10, U8 | product (test switch) + measurement | CGEN_110 and HEAP_108 added, CGEN_106, 107, 109, HEAP_105, 106, 107, JITC_001, SYS_011 amended; tests and lazy-only legs green; switch-off hashes unchanged; verdict by the rule fixed in the plan (worth it: at least 80 % of eager's OneLongCall gain and a cost on the self-compile and Bench within the lazy check's cost + 1 %). |
| 12 | `eco-run-tiering-12-lazy-cached-startup.md` | Lazy and cached start-up (user rulings U10, U11, U12): reduce start-up time as far as possible. One benchmark during development, the Hello build (optimized compiler MLIR under `eco-run --optimize` building `src/Hello.elm`), arms cold (`--no-cache`), fill and warm; every other benchmark only in a final round. A short report after each technique is measured (`/tmp/ecorun/tier-build/reports/step12-<substep>.md`, sent to the coordinator). Order: S0 timer rows for every start-up stage and the baseline (incl. the warm unit cache alone, and two information arms on cold pauses); S1 the data unit's slices built from their own globals and lowered in parallel (about 7.3 s today, serial); S2-S4 a program cache (key = the engine key, BLAKE3 of the input bytes, item versions; post-pipeline module as bytecode, unit plan, base split facts, external names, bound by a set id) so a warm start skips parse, verify, pipeline, plan and facts (about 8-9 s); S5 a manifest from (kind, unit, request digest) to unit-cache entry keys so warm hits skip building and digesting unit modules; S6 stub, slot and counter symbols defined on first reference by a definition generator (stub block fixed, HEAP_101 unchanged); S7 background module load and S8 lazy base facts, each only above 0.3 s (risk); S9 cached tier facts; S10 the external-name check kept and moved to a background thread joined before `main` (U12). Techniques are kept when correct and their rows drop by at least 0.1 s. The per-unit MLIR pipeline is not built (findings for a later step; it reverses M32 (1)). Scheduled after step 11 lands. | 11 (lands first; both edit `EcoLazyEngine.cpp`) | product | S0's record; one report per technique; every kept technique's objects byte-identical to the eager start-up's (unit log hashes, cold, warm, both linkers, tiered and untiered); the prepared-set equivalence tool `identical` on the compiler; JIT suites, cache tests, `check-run-cache-env` with rule 5, the JIT E2E corpus cold/warm with today's failure set; the final round (Hello, self-compile, Bench jit-core, `eco run` Hello, R-B9 pair; old/new) with the targets marked; JITC_005, JITC_006 added, CGEN_111 reserved and added when S4 lands, CGEN_106, CGEN_108, JITC_001-003, HEAP_106, SYS_009 amended. |

**Dependency and merge order:** 00 -> 01 -> 02 -> 03 -> 05 -> 06 -> 6.5 -> {07, 08} -> 8.5 -> 09 -> 10 -> 11 -> 12 (11 after U8; 12 after 11 lands, U11, re-reading the files 11 changed), with 04
after 01 in parallel with 02-03 (it touches `runtime/src/platform`, the kernels and their tests,
plus two run-only lines of `EcoRunCacheEnv.def` and one top-level CMake target). 05 lands after 03 because both edit the engine's publication path: 03 creates
`publishHot` and the engine's single publication hook (Part 3.3 rule 11), 05 registers
`UnitCodeIndex` on it. Steps that edit the same file later re-read it as landed.

Risk is retired early: 00 re-decides on today's engine with the honest tier-1 code before
anything is built; 01 measures real effects and the placement and thread options with
throw-away code; 03 (the concurrency) comes before the scheduler is built on it; 04 (signals, the
widest blast radius) is done before any signal is sent in a shipped path.

### Rules for every sub-plan

- **Form and front matter** as `plans/eco-run-jit.md` Part 4 and CLAUDE.md: YAML front matter
  with `status` (`done | partial | not-started | superseded | abandoned`), `updated`,
  `remaining` iff `partial`, `superseded_by` iff `superseded`.
- **A plan places requirements only on later steps.** A change to code an earlier step created is
  a step of the later plan itself.
- **Read before writing**: `design_docs/invariants.csv` (at least HEAP_020, 034, 035, 082, 100-104,
  CGEN_072, 074, 081, 083, 103-106, JITC_001-003, SYS_003, 009, 010, 011) and `THEORY.md` /
  `design_docs/theory/backend/native-drivers.md`. A step that touches `runtime/src/allocator/`
  reads `test/tla/README.md` first and runs `tla-canary` (Part 4, D2).
- **Current state is verified in the code** with file:line, not taken from this index or older
  plans; a fact not checked is marked UNVERIFIED.
- **Tests first**: a bug is exposed by a failing test before it is fixed.
- **Invariant rows:** a new row has exactly six `;`-separated fields (`id;phase;category;status;
  description;source`) and no `;` inside a field. An amended row keeps the field count it has:
  CGEN_106 and SYS_003 already have eight fields (stray `;` in their text); amend their text
  without adding a `;` and without re-splitting them (a clean-up is out of scope).
- **No test hooks or test variables in shipped code** (M8). Test-only behaviour lives behind
  `ECO_RUN_TIER_TESTING`, compiled only into test targets (precedent: `ECO_RUN_CACHE_TESTING`,
  `runtime/src/jit/EcoRun.cmake:110-118`).
- **Commit messages** only when the user asks, following `GITSTYLE.md`, no attribution trailers.

---

## Part 3: the contract

Everything two steps must agree on. The owner (step) is authoritative for signatures; names and
meanings are fixed here.

### 3.1 Names and constants

**Symbols and objects**

| thing | name | owner |
|---|---|---|
| tier-1 body of function `n` | `__eco_hot.<n>` (hidden external while LLVM optimises, as `__eco_body.<n>`; CGEN_106) | 02 |
| tier-0 body (unchanged) | `__eco_body.<n>` | 05 of the JIT series |
| prefix constants | `eco::kLazyBodyPrefix` = `"__eco_body."`, `eco::kHotBodyPrefix` = `"__eco_hot."` (in `EcoObjectLowering.h`; every literal use, `EcoBackend.cpp:974`, `EcoLazyEngine.cpp:449, 1142`, moves to them) | 02 |
| tier-1 module / object name | `eco-hot-<head public name>` (tier 0: `eco-unit-<head>`) | 02 |
| unit-log object kind | `hot` in `objects.csv`'s `object` column (beside `unit`, `data`, `stub`) | 06 |
| tier-1 unit module | the unit's owned functions (the same members as tier 0: one unit plan, CGEN_106) cloned with the split facts built at `kTierUpLevel` (D13 (a)); it differs from the tier-0 module only in import copies and solo stamps (a function attribute, also on owned clones) | 02 (extraction), 06 (the engine's second fact set; reused when the base level's params equal `kTierUpLevel`'s) |

**C++ names**

| thing | name | where | owner |
|---|---|---|---|
| tiering header | `runtime/src/jit/EcoTiering.h` (+ `.cpp` from 05); every name in it is in `eco::jit::` (`eco::jit::kTierUpLevel`, included from codegen as `../jit/EcoTiering.h`); the header stays free of LLVM and MLIR includes (the scheduler and `jit-scheduler-tsan` include it), functions needing more live in `EcoTiering.cpp` | | **created by 02**; later steps add their constants and functions |
| hot-object check | `eco::hotObjectRefusal(llvm::MemoryBufferRef, llvm::ArrayRef<std::string> bodies) -> std::string` (empty = accepted): no initialiser section, no data, no global symbol but the bodies; `lowerUnitModule` refuses a hot object with it; 07 runs it in a hit's pre-link check | `EcoUnitLowering.h` | 02 |
| request prefix | `UnitRequest::bodyPrefix` (`std::string`, default `kLazyBodyPrefix`; keyed) and `hotUnitRequestFor(plan, u, lowering)` (level `kTierUpLevel`, prefix `kHotBodyPrefix`, module name `eco-hot-<head>`) | `EcoUnitLowering.h` | 02 |
| backend prefix | `LazyUnitNames::bodyPrefix` | `EcoBackend.h` | 02 |
| ABI check result | `LoweredUnit::abiStable` (`bool`, default `false`: fail closed; a decoded cache entry reads `false` until 07 sets it on a `HotUnit` hit); `LoweredUnit::abiChanged` (names of members whose final ABI differs from the translated one); `eco::memberAbiSignature` (the compared ABI string) | `EcoUnitLowering.h` | 02 |
| tool options | `eco-native-lower-check --hot-unit=<head>` (repeatable) and `--hot-all` (every non-pinned code unit) | `EcoNativeLowerCheck.cpp` | 02 |
| link placement | `eco::jit::LinkPlacement { Packed, FreshPages }`; `CodeSlab::prepareLink(bytes, placement)` (`FreshPages`: the code end first moves to a page boundary, `low_ = roundUp(low_, page)`, so the window's first page holds no published code); `EcoJIT::linkObject(object, anchors, placement = Packed)`; `EcoJIT::slabNeed`. **One mechanism for both linkers**; JITLink keeps its packed memory manager and `SlabLayout` stays per engine (Rulings R3) | `CodeSlab.h`, `EcoJIT.h` | 03 |
| hot publication | `LazyEngine::publishHot(uint32_t unit, LoweredUnit lowered) -> llvm::Error` (as built by 03: D2 = (a) was ruled during the build, see step report, so there is no `placement` and no `hold` parameter), called **only on compile thread 0** (R-A, Part 10: tier threads lower, thread 0 links; no thread with a raised nice ever holds `linkMutex_` or the public unwinder's write lock) (an `llvm::Error` means "abandon"; never reported as `LinkLeftNoTrace`, never 125; a `std::bad_alloc` or LLVM fatal error once the slab's link window is open ends the run with 125, R-I; `Packed` only under D2 (a') from a demand pause, with a scheduler-made `PauseHold` for a demand item whose unit is not yet `Published` as a fourth defaulted argument; `parked_ > 0` alone is not proof, Part 10 B7; under D2 (a) 03 builds `publishHot(unit, lowered)` and the `placement` and `hold` parameters are added only under D2 (a'), 03 Design 8). It refuses before `start()` returned, enforces `kTierSlabReserve` itself (07 makes that refusal's text start with `kTierSlabReserveRefusal`), commits the tier report to the gc-leaf ledger only after the ledger's check passes (else an error), and writes no unit-log rows (06 adds the tier-1 `code.csv` / `objects.csv` rows to it). A failure before the link leaves nothing; a failure after it (body addresses) leaves the object linked and unreachable | `EcoLazyEngine.h` | 03 (06 adds the unit-log rows) |
| hot publication readiness | `eco::jit::HotPublication { Off, Ready, NoMembarrier, UnwinderUnlocked, Platform }` and `LazyEngine::hotPublication()`; `publishHot` registers `CoreSync` late when it is `Off`. 06 maps `NoMembarrier` to `TierOff::CoreSync` and `UnwinderUnlocked` / `Platform` to `TierOff::Platform` (R23; 05 never reads `hotPublication()`) | `EcoLazyEngine.h` | 03 |
| publication hook | `LazyEngine::PublishHook` (`void(uint32_t unit, int tier, uint64_t codeLo, uint64_t codeHi)`) and `LazyEngine::addPublishHook(PublishHook)` (before `start()` only); `LazyEngineOptions::publishHooks` and `LoadOptions::publishHooks`, registered by `create` after the engine's own (05's `UnitCodeIndex`), so callers' hooks see `start()`'s publications (R-D; `loadProgram` runs `create` then `start()` with nothing between, `EcoProgramLoader.cpp:254-259`); `LoadOptions::beforeStart(LazyEngine&)`, a test seam between `create` and `start()` (Part 10 B1); called once per **code unit** object (not the data unit, not the stub block) under the link lock by `linkAndPublish` (tier 0) and `publishHot` (tier 1) after the object is linked and before any slot store, with the lowest start and highest end of the object's code ranges (one link's code is contiguous: links are serialised and code is bump-allocated); one hook list, in registration order | `EcoLazyEngine.h` | 03 creates; 05 registers `UnitCodeIndex`; 06 registers nothing |
| slot access | `StubBlock::redirect(uint32_t i, uint64_t body)` (one release store; only for a published function); `EcoSlot.h` `slotLoad` / `slotStore` | `EcoStubBlock.h`, `EcoSlot.h` | 03 |
| engine tier flag | `LazyEngine::hot_` (`std::vector<uint8_t>` per unit under `linkMutex_`: tier 1 published); 06's lowered tier-1 object waiting for its link is `LazyEngine::tierLowered_` (`std::optional<LoweredUnit>` per unit, written by `lowerHot`, read by thread 0's `publishHotUnit`); 07 widens each slot to the tier job's cache state, `{lowered, cacheKey, HeldCacheEntry, store copy, CacheUse}`, so the key, the held entry, the hit flag and the copy travel from `lowerHot` to `publishHotUnit` (07 Design 1); 06's per-unit tier-0 ABI flag `tierZeroAbiStable_` (D19) | `EcoLazyEngine.h` | 03 (`hot_`), 06 (`tierLowered_`, `tierZeroAbiStable_`), 07 (the slot's cache fields) |
| cross-core sync | `eco::jit::CoreSync` with `bool registerProcess()`, `void beforeRedirect()` (`membarrier`), `bool registered()`, `bool publicUnwinderLocked()`; the engine registers it in `start()` when `LazyEngineOptions::coreSync` is true, and `start()` reports a registration failure as a non-fatal note the host turns into "tiering off (membarrier)" | new `runtime/src/jit/EcoCoreSync.{h,cpp}`; `LazyEngineOptions::coreSync` | 03 (06 sets the option from the policy; `LoadOptions` gets no such field) |
| reserved signals | `eco::platform::kSampleSignal` (= 61); `extern "C" int eco_signal_reserve(int signo)` (0, or `EINVAL` / `EBUSY` / `ENOSYS`; process-wide, set before main by the host) and `extern "C" int eco_signal_reserved(int signo)` (lock-free read); `addReservedSignals`, `ignoreReservedSignalsForExec` / `restoreReservedSignalsAfterFailedExec`, `kSampleSignalFlags` (`SA_SIGINFO\|SA_RESTART\|SA_ONSTACK`); `SignalService::subscribe` returns false for a reserved signal | new `runtime/src/platform/SignalReserve.{hpp,cpp}`, included by `PlatformRuntime.hpp` (`Spawn.cpp` is compiled without `PlatformRuntime.cpp`, `EcoRun.cmake:115-117`; `system-kernel` may include it, `Core/Core.hpp:35-36`) | 04 |
| policy | `eco::jit::TierPolicy { Default, Off, On }`, `tierPolicyName`, `parseTierPolicy`; `kTierSampleSignal` = `eco::platform::kSampleSignal` (alias) | `EcoTiering.h` | 05 |
| policy resolution | `resolveTierPolicy(TierPolicy requested, bool lazy, unsigned baseLevel, unsigned threads, std::string &error, TierOff &why) -> TierPolicy` (signature owned by 05; 08 appends a defaulted `bool ignoreTracer = false`, passed by `loadProgram` from the test-only `LoadOptions::tierIgnoreTracer`) and `tierOffName(TierOff)` (all spellings of the `--verbose` row below; 05 writes every one, 06 and 10 add none but `cpus` under D15); `TierOff` reason enum with all reasons from 05 on (`Default`, `Flag`, `Environment`, `Level`, `Eager`, `Platform`, `OneThread`, `CoreSync`, `Timer`, `Census`, `Debugger`; `Default` = neither `--tier` nor `ECO_RUN_TIER` decided, spelled `default`, R-J; `Debugger` per D16, spelled `debugger`); 05 produces `Default`, `Flag`, `Environment`, `Eager`, `Platform`, `Timer`, `Debugger`, 06 adds the checks for `Level`, `OneThread`, `CoreSync`, `Census`, and extends `Platform` with `!CoreSync::publicUnwinderLocked()` (03's configure-time constant, so an unlocked unwinder is known before the base level is chosen; DD2); after `start()` 06 maps a `hotPublication()` other than `Ready` / `Off` as R23 says. `resolveTierPolicy` takes `requested` unless it is `Default`, else `ECO_RUN_TIER`, else **`Off`** (test hosts stay off for ever, D10, whatever `kDefaultTierPolicy` is). Only the eco-run driver maps a `Default` that neither `--tier` nor `ECO_RUN_TIER` decides to `kDefaultTierPolicy` (from 10: to `On` under `--optimize`) before loading; 05 writes that mapping, so 10 changes only the constant and the `--optimize` case | `EcoTiering.{h,cpp}` | 05 (06 extends) |
| hot threshold | `resolveTierHotNs(std::optional<uint64_t> requested, std::string &error) -> uint64_t` (ns; reads `ECO_RUN_TIER_HOT_MS` when `requested` is unset: a whole number 0..3,600,000, else an error; unset = `kTierHotCpu`) | `EcoTiering.cpp` | 05 (06 gives `0` its forced meaning) |
| tier helpers | `tierThreadCount` (the effective k), `tierEligible` (3.2's plan-time rule) | `EcoTiering.{h,cpp}` | 06 |
| pre-flight | `tierPreflight(std::string &why) -> std::optional<TierOff>` (`membarrier` registration and a timer probe, run by the eco-run driver before the base level is chosen; the unwinder lock and a tracer are decided earlier, in `resolveTierPolicy`, as `Platform` and `Debugger`); `chooseRunLevel` (pure) | `EcoTiering.{h,cpp}`, `EcoRunDriver.cpp` | 10 |
| sampler | `eco::jit::HotSampler` (start on the mutator at `markMainStarted`, stop in `finishForExit` and in `~LazyEngine` before the scheduler and the index are freed; ring entries carry the generation and the handler checks the mutator's tid; `unitCpuNs`, `overAt`, `setOverListener`); `eco::jit::UnitCodeIndex` (append-only, `add(lo, hi, unit, tier)` from the publication hook, `find(pc)` lock-free, counts overlaps); `SampleRing`; the monitor thread, registered with the crash reporter like a compile thread. **As built by 05** (structure ruled during the build, R-B11, see step report): the seam `HotSource` (`start(why)`, `stop`, `poll`, `name`, `describe`, `score`, `totals`), `HotSampler : HotSource` (the source named `sample`: signal, timer, handler, ring, attribution, theta; `unitCpuNs`) and `HotMonitor` (the thread, over a `HotSource&`; `overAt`, `setOverListener`, `unitsOver`) | new `runtime/src/jit/EcoHotSampler.{h,cpp}` | 05 |
| tier state | `eco::jit::TierState` (Part 3.2), `tierStateName`; `UnitScheduler::tierState(unit)`, `requestTierUp(unit)`, `waitTierIdle(limit)`, `stopTiering()`, `abandonTier(unit)` (D19); `LazyEngine::stopTiering(TierOff)`, `LazyEngine::tierOff()`, `LazyEngine::lowerHot`, `publishHotUnit` | `EcoUnitScheduler.h`, `EcoLazyEngine.h` | 06 |
| work kinds | `WorkKind::TierUp`; `LowerReason::TierUp` (`EcoJITTypes.h`) with the cache's `whyName` case spelled `tier` (`EcoRunCache.cpp:101-107`, a `switch` with no default); `currentLoweringReason()` returns it inside tier jobs | | 06 (07 relies on the spelling) |
| scheduler options | `TierOptions { policy, threads (k), admit, enterTierRole, eligible, forced, select, sync, fallback, prepare, lower, publish, refreshAdmission }` passed to `UnitScheduler` beside `SpeculationOptions` (signatures: 06's "Contract changes"); `lower` and `prepare` run on tier threads, `publish` (the link) only on compile thread 0 (R-A) | `EcoUnitScheduler.h` | 06 |
| driver options | `eco::run::Options::{tier, tierHotMs}` (05); `eco::run::Options::optimize` (`bool`, set by `--optimize`, kept apart from `optLevel`) (10) | `EcoRunDriver.h` | 05, 10 |
| engine / loader options | `LoadOptions::{tier, tierHotNs}`, `LazyEngineOptions::{tier, tierHotNs}`, `LinkedProgram::{tier, tierOff}`, `applyLoadFlags --tier=off\|on` (05); `LazyEngineOptions::coreSync` (03); `LoadOptions`/`LazyEngineOptions::{tierSelect, tierDrainLimit, tierSync, tierHoldLower}` (plain fields, set only by test hosts; `tierHoldLower`: a tier job's `lower` blocks until its cancel flag is set, the exit tests' latch) (06), `LoadOptions`/`LazyEngineOptions::tierIgnoreTracer` (plain field, set only by test hosts: `resolveTierPolicy`'s `ignoreTracer` skips D16's tracer check so the gdb tier cases can tier) (08), `LinkedProgram::tierThreads`, `EcoRunner::Options::tier`, `RunResult::{tierOn, tierPublished}`, `ExitWait::tierJobsWaited` (06) | | 03, 05, 06 |
| census reader | `eco::callCensusEnabled()` exported from the anonymous namespace (`EcoBackend.cpp:202-208`) | `EcoBackend.h` | 06 |
| totals | `LazyTotals::{tierPolicy, tierThreads, tierQueued, tierLowered, tierPublished, tierAbandoned, tierCancelled, tierNs, tierFactsNs, tierSamples, tierSampledNs, tierSamplesDropped, tierExitWaitNs, tierEntries, tierFirstCallsTier0}`; `tierEntries` (the evidence that tier-1 code ran, R-B): resolves after main that returned a `__eco_hot.` body, plus 1 when `eco_main`'s unit is `Hot` as `markMainStarted` returns (the host enters main through `eco_main`'s stub, `EcoProgramLoader.cpp:263`); `tierFirstCallsTier0`: in sync mode, resolves after main of an eligible unit in the sync set (selected by `tierSelect`; every eligible unit when it is empty), not `Abandoned`, that returned a tier-0 body (must be 0; units `half` or a `list:` leaves out are not counted, so 10's `tier-half` leg can pass) | `EcoUnitScheduler.h` | 05 (`tierSamples`, `tierSampledNs`, `tierSamplesDropped`), 06 (the rest) |
| crash-report mark | `CrashLoweringKind { Demand, Speculative, TierUp }`, `noteCrashReporterLowering(name, kind)` (replaces today's `bool speculative`, `JitCrashReport.cpp:698`); a thread in a tier job prints `(tier-up)`, also in the parked list; the tier split facts build is marked as `<tier split facts>` with `TierUp` (06's `prepare` calls the `unitBegins` / `unitEnds` hooks); a crash on 05's monitor thread prints "on a JIT compile thread" with no function (SYS_011 says so; DD12) | `JitCrashReport.{h,cpp}` | 08 |
| cache kind | `CachedKind::HotUnit = 3` (1 and 2 are taken), `kindName` `hot`, `Counters::tierHits`; the last-run record accepts `hot` lines | `EcoUnitCache.h`, `EcoRunCache.cpp` | 07 |
| test-build switch | macro `ECO_RUN_TIER_TESTING`, defined only on the **test hosts**: `eco-run-tiertest`'s driver library (`EcoRunDriverTierTest`), `obj.EcoRunner` and `ecoc` (neither is installed; `EcoRunner` is linked only by `test` and `stress-test`). The engine stays macro-free: it has plain option fields (`tierSelect`, `tierDrainLimit`, `tierSync`, `tierHoldLower`, `tierIgnoreTracer`) that no shipped host sets. `EcoTierTesting.h` is header-only with `inline` functions; a `test` source that includes it (`test/jit/JitTierTestEnvTest.cpp`, 06.5) gets the macro on that source itself (`set_source_files_properties(... COMPILE_DEFINITIONS ECO_RUN_TIER_TESTING=1)`): `obj.EcoRunner`'s definition is `PRIVATE` and never reaches the test's own translation units. Variables read only by the macro hosts (`EcoTierTesting.h`): `ECO_RUN_TIER_TEST_SELECT=half\|list:<file>`, `ECO_RUN_TIER_TEST_SYNC=1` (R-B: forced mode in which every eligible unit is lowered at `kTierUpLevel` and published inside the demand pause that first publishes it, before the unit is marked `Published`, and every unit published before main is tiered before `markMainStarted` returns; so every eligible unit runs tier-1 code from its first call), `ECO_RUN_TIER_TEST_TRACED=1` (sets `tierIgnoreTracer`; only the gdb tier cases of 08 use it), `ECO_RUN_TIER_TEST_DRAIN=1` (before `finishForExit` cancels anything, wait until the tier queue and the tier link queue are empty and no tier job is in flight, at most 120 s; covers the exit path only), `ECO_RUN_TIER_TEST_HOLD=lower\|lower-no-finish` (sets `tierHoldLower`; `lower-no-finish` also makes the host skip `finishForExit`, the control of 06's exit tests). The per-program check of the test hosts (`tierTestCheck`): under `SYNC`, `tierEntries >= 1` and `tierFirstCallsTier0 == 0`; under `DRAIN` alone, `tierPublished >= 1`; a program with `tier_eligible=0` is exempt and listed. Test binary `eco-run-tiertest` (`EXCLUDE_FROM_ALL`), target `run-eco-run-tests-tier` | `EcoRun.cmake`, `test/CMakeLists.txt` | 06 |
| test files | `test/jit/JitTierTest.cpp` (suite `JitTier`, created by 03, extended by 06); `test/jit/JitTierTestEnvTest.cpp` (`JitTier/TestEnvSelect`, `JitTier/TestCheckFails`; the one `test` source compiled with `ECO_RUN_TIER_TESTING`, 06); `test/jit/JitHotUnitsTest.cpp` (`JitHot/*`, 02); `test/jit/JitTieringTest.cpp` (05's sampler tests); `test/jit/JitTierCacheTest.cpp` (`JitTierCache/*`, 07); `test/jit/EcoRunLevelTest.cpp` (10); `ECO_JIT_TIER_ROUNDS` (test-only, read only by `JitTierTest.cpp`, 03) | `test/jit/` | as named |
| TSan target | `jit-tier-tsan` (standalone g++ project like `jit-codemap-tsan`, `test/CMakeLists.txt:676-690`): a slot smoke arm (atomics: never race evidence), the `FreshPages` page-protection protocol checked on a `CodeSlab::pageStates()` snapshot (with a no-`roundUp` control that must fail), `CoreSync` state, `StackMap::addSection` against lookups; execution beside re-protected pages is proved only by 03's forked-child crash tests (TSan sees neither JIT code nor `mprotect`, Part 10 B6) (read-only use of allocator sources), `UnitCodeIndex::add` against `find` | `test/jit-tier-tsan/` | 03 creates, 05 extends |
| unwinder check | `check-public-unwind` (`test/scripts/check-public-unwind.sh`) and its CMake result `ECO_PUBLIC_UNWIND_LOCKED` (whether the linked public libunwind takes its FDE-cache lock) | `test/scripts/`, CMake | 03 |
| signal stress | target `run-signal-storm`; test hook `ECO_TEST_SIGNAL_STORM_HZ` / `ECO_TEST_SIGNAL_STORM_REPORT` (only in `ECO_TEST_HOOKS` builds, run-only in `EcoRunCacheEnv.def`); the storm is armed in **every** `runOnThisThread` (it recognises its own handler; in-process hosts run many programs per process) and appends one line per run naming the program, which the leg matches against the programs it ran (as built by 04: the line is `<pid> sent=<s> handled=<h> argv=<command line>` or `<pid> skipped argv=...`, since `runProgram` is given no program name; legs are the `eco-system/`, `elm-http/`, `elm-time/` and `eco-kernel/` families of `build/test/test`, `run-eco-run-tests`, and with `--with-eco-run-e2e` the filtered `run-jit-run-e2e`; the hook and 05's sampler exclude each other per run, see 04 "As built") | top-level `CMakeLists.txt`, `test/scripts/run-signal-storm.sh` | 04 |
| parity Hot count | `aot-e2e-runner --require-hot` / `ECO_RUN_E2E_REQUIRE_HOT=1` (reads the `tier-check` row (3.5) of a per-child `ECO_RUN_UNIT_LOG`: under sync `entries >= 1` and `first_calls_tier0 == 0`, under drain `published >= 1`; a `tier` row with outcome `hot` is not evidence that tier-1 code ran; a program whose `events.csv` first line says `tier_eligible=0` is exempt and listed); target `run-jit-run-e2e-tier` | `test/aot_e2e_main.cpp` | 10 |
| `eco run` request | `EcoRunRequest::optimize`; level code `-2` ("optimize") from `Terminal/Make.elm` `runLevel` through the kernel's one integer; `ecoRunRequestLevel` | `EcoRunLaunch.hpp`, `Make.elm` | 10 |

**Constants** (`EcoTiering.h`; values marked *provisional* are set by the step named)

| constant | value | meaning | owner (set by) |
|---|---|---|---|
| `kTierUpLevel` | 2 | the level of every tier-1 lowering and of the tier split facts (D5) | 02 (00 informs) |
| `kTierSlabReserve` | 64 MiB (frozen by 09, not tuned) | free slab bytes a tier link must leave; enforced inside `publishHot` | 03 (09 freezes) |
| `kTierSlabReserveRefusal` | a string prefix | the start of `publishHot`'s tier-reserve refusal text, so 07 can tell it (and `CodeSlab::kExhaustedPrefix`) from failures that implicate a cache entry | 07 (changes 03's refusal text) |
| `kTierSampleSignal` | 61 (`SIGRTMAX-3` under glibc) | the sampler's real-time signal: an alias in `EcoTiering.h` of `eco::platform::kSampleSignal` (`SignalReserve.hpp`) | 04 (`kSampleSignal`), 05 (the alias) |
| `kTierPackWaitMs` | 100 ms, *provisional*; only under D2 (a') | how long a lowered tier object waits for a demand pause before thread 0 links it on fresh pages (thread 0 waits with `wait_until` on the oldest such deadline) | 06 (01 measures, 09 freezes) |
| `kTierLinksPerPause` | *provisional*; only under D2 (a') | most tier links thread 0 does inside one demand pause | 06 (09 freezes) |
| `kTierMinCpus` | reserved, unset | tiering off below this CPU count (`TierOff::Cpus`, `--verbose` reason `cpus`); added only on the user's ruling after 09 (D15) | 10 |
| `kDefaultTierPolicy` | `TierPolicy::Off` | stays `Off` through step 10 (D4, ruled 2026-12-18: dev mode does not tier by default; `--optimize` maps `Default` to `On` by itself, so the one constant expresses "A-opt on, A-dev off") | 05; 10 leaves it `Off` |
| `kTierSamplePeriod` | 1 ms of mutator CPU requested (not tuned by 09: the sampler is a test-host detector since U6; step 10's decision round revisits it); the effective granularity is the scheduler tick (UNVERIFIED `CONFIG_HZ`; with 250 Hz about 4 ms), so every sample is weighted by `(1 + overrun) x period`. **As built by 05** (ruled during the build, R-B4, see step report): the period is the timer interval and the unit of weight, not the time between signals; measured tick 4 ms (mean weight 3.96 to 4.01), so a period below 4 ms changes neither the signal rate nor the resolution and 09's period lever acts only above the tick | timer period | 05 (09 tunes and freezes) |
| `kTierHotCpu` | 10 ms (R-B1; not tuned by 09: sampler only since U6, step 10's decision round revisits it) | theta: sampled mutator **CPU time** in one unit (sum of sample weights) before it is queued, under a sampling detector | 05 (00 sets; R-B1) |
| `kTierHotCalls` | 102,400 (**frozen by 09**: 10,000, 30,000 and 300,000 were not more than 2 % better; ruled during the build, see step report) | the count (entries of a unit's bodies plus loop iterations under `count-loops`, the detector of `--tier=on` since U6) at which a unit is hot | 6.5 (09 tunes and freezes) |
| `kTierSampleRing` | 4096 entries | ring capacity; a full ring drops samples and counts them | 05 |
| `kTierMonitorPeriod` | 10 ms | monitor drain period | 05 |
| `kTierThreadsMax` | 2 (**frozen by 09**, not tuned: the tier queue is not backed up on 12 CPUs; on 4 CPUs, k = 1, its wait has a 95th percentile of 0.77 s) | k: most tier jobs in flight; the effective k is `min(kTierThreadsMax, T-1-S, max(1, cpus-2-S))` | 06 (01 decides k; 09 freezes it, R-G) |
| `kTierMaxUnitOps` | 8192 (**frozen by 09**; step 00's 2048 lost by 3.0 to 3.6 % on Bench; ruled during the build, see step report) | units above it are never re-lowered (D7). No longer D7's maximum rule (R-F): the longest single tier lowering is 0.41 to 0.46 s on 12 CPUs, above Lmax = 0.25 s | 06 (00 sets, 09 tunes and freezes) |
| `kTierJobBytes` | `kSpeculativeJobBytes` (32 MiB, measured at `-O2`) | memory admission per tier job, beside `kSpeculationMemoryFloor`; speculative and tier jobs are counted together (`backgroundRunning_`) by both admissions | 06 |
| `kTierFactsBytes` | 160 MiB, from step 00's facts probe (RSS difference; frozen by 09, not tuned) | memory admission of the tier split-facts build (R-C), checked like a job before `prepare` starts | 06 (00 measures) |

**Command line, environment, report**

| thing | form | owner |
|---|---|---|
| `eco-run --tier=off\|on` | tiering on or off; the later occurrence wins | 05 |
| `ECO_RUN_TIER=off\|on` | when `--tier` is not given; run-only (never keyed, M23) | 05 |
| `ECO_RUN_TIER_HOT_MS=<n>` | theta in ms of sampled CPU; `0` = forced mode: every eligible unit is hot at its publication, units published before main at `markMainStarted` (Part 5, "Forced legs"); unset = `kTierHotCpu`; run-only | 05 (sampling), 06 (the `0` mode) |
| `--optimize` | D4 (ruled 2026-12-18, U1 as amended by U3): sets `Options::optimize`; an undecided `Default` counts as `On`; with tiering on, base level `-O0` and tier-up to `kTierUpLevel`; with `--tier=off`, every unit at `-O2` (today's meaning); an explicit later `-O<n>` sets the base level and turns `optimize` off | 10 |
| `ECO_RUNNER_FLAGS` | `applyLoadFlags` gains `--tier=on\|off` (05) and, in test builds, nothing else; the hot threshold reaches test hosts through `ECO_RUN_TIER_HOT_MS` | 05 |
| `EcoRunCacheEnv.def` | nothing to add for `ECO_RUN_TIER` / `ECO_RUN_TIER_HOT_MS`: the `ECO_RUN_` prefix is already run-only (`EcoRunCacheEnv.def:28`); `check-run-cache-env` still runs. 04 adds the `ECO_TEST_SIGNAL_STORM_` names as run-only | 05, 04 |
| `--verbose` | `eco-run: tier: on (to -O<l>, <k> threads, hot <theta> ms)`, or `eco-run: tier: off (<reason>)` with reason `default` (no `--tier`, no `ECO_RUN_TIER`, R-J), `debugger` (D16), `--tier=off`, `ECO_RUN_TIER=off`, `level` (base level >= `kTierUpLevel`), `eager`, `platform`, `one compile thread`, `membarrier`, `timer`, `census` (`ECO_CALL_CENSUS` set: every object has an initialiser); one line per abandoned tier-up `eco-run: tier: abandoned <head>: <reason>`; `eco-run: tier: stopped (tier split facts: <reason>)` when the tier facts cannot be built; `eco-run: tier: sampling off (timer)` when the sample timer fails in forced mode (tiering goes on); one line per unit whose tier-0 lowering is not `abiStable`, `eco-run: tier: not tiering <head>: tier-0 ABI changed: <names>` (no failure; the unit is never tiered, D19) | 05 (sampling form), 06 (final form) |
| summary rows (prefixed `eco-run: `, out of the percentage base, M35m) | `tiering` (count = 1 when on), `tier samples` (time = sampled CPU, count = samples), `tier-up units` (time = tier lowering + link work summed over threads, count = published), `tier-up units abandoned` (count), `tier exit wait` (time) | 05 (`tiering`, `tier samples`), 06 (the rest) |

Tier jobs record **no** backend rows into the shared `(sum over workers)` phases and **no cache
rows** (`cacheLookup` with `recordStats = false`), and never count in `units lowered after main`,
`lazy pauses` or `longest lazy pause`, so 14's reader and 07's rows keep their meaning.

### 3.2 The tier state machine of a unit

Orthogonal to `UnitState`. Kept per unit in the scheduler under its mutex (owner 06; 05's monitor
reads it through `UnitScheduler` only).

```
                      plan time: data unit, pinned units, ops > kTierMaxUnitOps
   Ineligible  <------------------------------------------------------------------+
                                                                                   |
   Cold --(UnitState Published; hot by the monitor after main, or HOT_MS=0:
           at publication, units published before main at markMainStarted)--> Queued
   Cold --(its tier-0 publication came from a lowering that is not abiStable, D19)--> Abandoned
   Queued --(a tier thread takes it, admission passes)--> Lowering
   Lowering --(lowered, abiStable, no init section: object in the tier link queue)--> Linking
   Lowering --(llvm::Error incl. a missing owned body, !abiStable, init section,
               bad_alloc, LLVM fatal error inside the backend stage: absorbed)--> Abandoned
   Lowering --(LLVM fatal error before the backend stage)--> run ends: one line, 125
   Linking --(thread 0 takes it when no demand item is queued; publishHot ok:
              slots redirected)--> Hot                                              (terminal)
   Linking --(llvm::Error, slab reserve, LinkLeftNoTrace, bad_alloc before the
              slab's link window opens)--> Abandoned                                (terminal)
   Linking --(LLVM fatal error or bad_alloc once the link window is open)--> run ends:
             one line, 125 (never absorbed: thread 0 holds the link lock and the window)
   Queued --(tiering stopped for the run: tier split facts failed, or stopTiering
             after a CoreSync or timer failure)--> Abandoned                        (terminal)
   Queued --(finishForExit)--> stays Queued, never runs
   Lowering --(finishForExit: cancel)--> Cancelled                                (terminal)
   Linking --(finishForExit, not yet taken by thread 0)--> Cancelled               (terminal)
   Linking --(finishForExit, thread 0 linking it)--> finishes (Hot, Abandoned or 125)
```

Under the test build's sync mode (`ECO_RUN_TIER_TEST_SYNC=1`, R-B) the same states are passed
inside one demand pause: thread 0 lowers the unit's tier-1 object itself after the unit's tier-0
publication and links it before the unit is marked `Published`; units published before main go
through the tier queue and `markMainStarted` waits until each is terminal.

- A unit is never re-lowered twice and never returns to `Cold`. A memory-admission refusal leaves
  it `Queued` (re-checked as speculation's budget wait is, every 50 ms).
- The init unit (the unit of `__eco_init_globals`, which also holds its certain-to-run callees)
  and `eco_main`'s unit are **eligible**: 14 A.2's only reason to exclude the init unit was "it
  ran once", and re-lowering it is harmless (calls through its stubs benefit; its head is never
  called again). 00 reports the hot time in both.
- A cache hit (07) goes `Queued -> Lowering -> Linking` with no backend work (stage 1 and, once
  per run, the tier split facts are still built: the key digests the tier-1 unit module).
- After a facts failure (3.3 rule 12), and after `stopTiering` (a `CoreSync` or timer failure),
  every `Queued` unit goes `Abandoned`, the `--verbose` line (`tier: stopped (tier split facts:
  <reason>)`, or `tier: off (<reason>)`) is printed once, no unit is queued again, and
  `waitTierIdle` counts a stopped scheduler as idle once nothing is in flight. In forced mode
  (`ECO_RUN_TIER_HOT_MS=0`) the sampler is not needed, so a timer failure there leaves tiering on
  (no sampling); the sampler is started before the scheduler's `markMainStarted` queues anything.
- `Hot` means every member's slot holds `__eco_hot.<n>`. Tier-0 bodies stay linked, registered and
  described for ever (live frames return into them; calls inside a tier-0 body stay in tier 0
  until it returns).

### 3.3 Threads and queues beside speculation

**As built by 06 (2026-12-19).** D2 = (a), fresh pages (ruled during the build, R-B3): the D2 (a')
parts of rules 1 and 3 below (packed tier links at a demand pause, `kTierPackWaitMs`,
`kTierLinksPerPause`) were not built and no such constant exists. D3 = (a) with k = 2 (R-B2;
effective 1 on 4 CPUs). Where 06 landed something other than a rule's words, the rule says so in a
note marked "As built".

1. **Demand first; thread 0 links every tier object** (R-A, Part 10). Compile thread 0 serves
   first calls and publications exactly as today and never **lowers** a tier job (except in the
   test build's sync mode, 3.2). It is the only thread that **links** tier objects: it takes one
   from the tier link queue (FIFO) only when no demand or publish item is queued, so a demand
   publish waits at most one tier link, done at normal priority. Thread 0 waits on `queueCv_`
   (a lowered tier object notifies it; under D2 (a') with `wait_until` on the oldest
   `kTierPackWaitMs` deadline). The link uses `FreshPages` (the mutator runs meanwhile). (Under
   D2 (a'), thread 0 may instead link lowered tier objects packed, at most `kTierLinksPerPause`,
   while the mutator is parked in a demand pause: after that pause's own publication and **before
   the unit is marked `Published`**, since the mutator leaves its parked scope as soon as it is,
   `EcoUnitScheduler.cpp:375, 564`, `EcoLazyEngine.cpp:1254-1257`. A lowered tier object that
   sees no pause within `kTierPackWaitMs` is linked by thread 0 on fresh pages when it is idle.)
2. **Tier threads lower only** (D3 (a)): compile threads S+1..T-1 after main, at most
   the effective k (3.1 constants), run stage 1-2 of tier jobs and the tier facts build and hand
   the lowered object to thread 0. (As built: the tier threads are the first k threads above S
   that are not parked, so a thread parked by an absorbed fatal error does not take its share of
   the tier work with it.) When S >= 1, each raises its nice by `kSpeculativeNice` once
   before its first tier job (`TierOptions::enterTierRole`); with S = 0 tier threads keep their
   priority, because they also serve first calls (rule 3) and an unprivileged thread cannot lower
   its nice again (`EcoSpeculation.h:102-106`). A thread with a raised nice never holds
   `linkMutex_`, the slab's link window or the public unwinder's write lock (no priority
   inversion against the parked mutator or its GC walk: `setSpeculativePriority` renices the
   thread, `EcoSpeculation.cpp:140-153`).
3. **Fallback when no tier thread exists** (effective k = 0 from T-1-S, e.g. T = 2): speculative
   threads lower tier jobs, at most one at a time; thread 0 links them as in rule 1. (As built: a
   speculative thread takes a tier job whenever speculation has no job it may take, also while
   speculation is held back by its byte budget; waiting for "no new speculative job" starved the
   tier queue of a budget-bound run.)
   With speculation off, threads 1..T-1 take demand items first and tier jobs when no demand item
   is queued.
4. **Order within the tier queue:** FIFO by the time the unit became hot.
5. **Independence from speculation:** a tier publication offers no `refs`, does not re-arm the
   quiet window, is not a first call, is not a pause and is not a demand ordinal. The quiet stop
   does not apply to tier jobs. Speculation keeps lowering at the base level with the base facts.
6. **Links stay serialised** under `linkMutex_`, all on thread 0: a tier link holds it for one
   object; a demand publish waits at most one tier link.
7. **Memory and slab:** a tier job starts only while `admit` passes with `kTierJobBytes`; the
   tier facts build only while it passes with `kTierFactsBytes`; speculative and tier jobs count
   together in both admissions (`backgroundRunning_`); a tier link that would leave less than
   `kTierSlabReserve` free is abandoned.
8. **Exit:** `finishForExit` (in test builds after the optional drain) drops the tier queue and
   the not yet taken tier links (`Cancelled`), cancels tier jobs and the tier facts build at their
   cancellation points, lets thread 0's tier link in progress finish, and after it returns no
   tier work starts. (As built: the sampler (`timer_delete` first) and the monitor stop first,
   before the scheduler closes, and `hot.csv` is written last, with the final tier states.) The exit wait is
   bounded by one tier-1 emission of a unit of at most `kTierMaxUnitOps` ops, or one cancellation
   interval of the facts build (R-C), whichever is longer; 06 measures it on a large module. The
   engine's destructor stops the sampler and the monitor too (before the scheduler and the
   `UnitCodeIndex` are freed), so a host that skips `finishForExit` leaves no thread behind.
9. **Signals:** every compile thread and the monitor block every signal except one list, the same
   in 05 and 06: `SIGSEGV`, `SIGBUS`, `SIGILL`, `SIGFPE`, `SIGABRT`, `SIGTRAP`, `SIGSYS` (a
   superset of the crash reporter's `kSignals`, `JitCrashReport.cpp:54-56`, so an `abort()` or a
   fault on these threads still reaches the report); the sample timer is thread-directed to the
   mutator and the handler drops an instance on any other tid; the handler stays installed for the
   life of the process.
10. **The monitor** is one extra thread (not a compile thread), started at `markMainStarted` when
    tiering is on, never touching the Elm heap, never taking the link, slab or stack-map lock.
11. **One publication hook** (3.1) is called by both publication paths under the link lock after
    the link and before the slot stores, once per code-unit object; only 05 registers on it (06
    keeps its state in the scheduler and writes its unit-log rows in `publishHot`).
12. **The tier split facts** (D13 (a)) are built once, on the first tier thread before its first
    tier job, without any scheduler lock, **serially at that thread's priority** (no fan-out over
    the `MLIRContext`'s thread pool: today's build does fan out, through `eco::forEachChunk` in
    `computeSplitFacts` and `symgraph::build`, so 06 adds a defaulted `serial` flag, Part 10 B2),
    **cancellable** (a cancel flag checked inside
    `computeSplitFacts`, added by 06), and only once memory admission passes with
    `kTierFactsBytes` (R-C); the build counts as work in flight for `finishForExit` (as `refs`'
    graph build does) and is part of the exit-wait bound (rule 8); a `std::bad_alloc` or an
    error there turns tiering off for the run. Step 00 measures it after main, serial and niced.

### 3.4 Failures

- A tier job never ends the run for a recoverable failure: an `llvm::Error` (including
  `renameLazyUnitBodies`' "owned function has no definition after optimisation",
  `EcoBackend.cpp:968-973`), an error diagnostic, `std::bad_alloc` **before the slab's link window
  opens** (R-I: a `bad_alloc` once `CodeSlab::prepareLink` opened the window ends the run with one
  line and 125, because the link's error paths close the window by explicit `endLink` calls,
  `EcoJIT.cpp:737-820`, which an exception skips), an ABI change, a refused init
  section, a full or reserved slab, a gc-leaf ledger refusal, a cached tier-1 object that fails:
  the unit goes `Abandoned`, tier 0 stays, nothing is printed unless `--verbose`, the status is
  unchanged. There is no retry: a cached entry whose facts or pre-link check fail is deleted and
  the unit lowered afresh in the same tier job (no link was tried); one whose `publishHot` fails is
  deleted (unless the refusal starts with `kTierSlabReserveRefusal`) and the tier-up abandoned, because `publishHot` never says that a failed link left no trace.
- An LLVM fatal error in a tier job (D9): **inside `lowerUnitModule`'s backend stage** it is
  absorbed as a speculative one is (`absorbSpeculativeFatal` treats `LowerReason::TierUp` like
  `Speculative`; the thread parks for ever holding no link, slab or stack-map lock); **before the
  backend stage or during the tier link** (on thread 0) it ends the run with one line and 125.
  Never absorbed while the thread holds the link lock, the slab's link window or a stack-map lock.
- Warnings of a tier job are never printed (the unit already printed its own at tier 0).

### 3.5 The unit log (05 Design 18's extension rules: appended columns, appended `key=value` pairs, new `trigger` values, new files)

| file | change | owner |
|---|---|---|
| `events.csv` first line | appended `tier=<off\|on> tier_level=<l> tier_threads=<k> tier_hot_ms=<theta> tier_eligible=<n>` (`n` = eligible units, 3.2) | 05 (`tier`, `tier_hot_ms`), 06 (the rest) |
| `events.csv` rows | trigger `tier`: `unit,tier,,<hot_s>,<start_s>,<lowered_s>,<published_s>,,<thread>,<object_bytes>,<cache>,<outcome>` with `outcome` in the `spec` column: `hot`, `abandoned`, `cancelled`, `fatal`; `<cache>` is the tier job's own value, never the unit's tier-0 `Request::cache` (`EcoLazyEngine.h:356`) | 06 (07 fills `<cache>`) |
| `events.csv` rows | trigger `tier-check`, one row written by `finishForExit` on its first call when tiering ran: `-5,tier-check,,<now_s>,,,,,,,none,entries=<tierEntries> first_calls_tier0=<tierFirstCallsTier0> published=<tierPublished>` (not the `exit` row, which is written only with speculation on, `EcoLazyEngine.cpp:1316`; DD5) | 06 (10 reads it) |
| `code.csv` | appended column `tier` in every log, tiering off included (`0` for every row written today, `1` for `__eco_hot.` bodies); a tier-1 row repeats the function index; tier-1 rows are written by `publishHot` | 06 |
| `objects.csv` | object kind `hot`, `unit` = the unit id; written by `publishHot` | 06 |
| `hot.csv` (new file, written at the exit report) | a first `#` line of `key=value` pairs (period, totals, dropped samples, strays, overlaps, host and engine time, theta), then `unit,samples,cpu_s,state,over_s` for every unit with at least one sample; `state` is `cold` or `over` in 05 and the `tierStateName` values from 06 on; `over_s` is when the unit crossed theta (empty if never) | 05 (06 changes `state`'s values) |

`call:`, `main`, `start`, `eager`, `spec` and `exit` rows keep their meaning exactly; 14's reader
(`benchmarks/eco-run-r14.py`) must keep working unchanged on tiering-off logs and skip `tier`
rows on tiering-on logs (its self-test gains that case in the first step that writes such a log).

### 3.6 Cache key fields (13; owner 07, fields from 02)

- A tier-1 entry is keyed as any code unit: the engine key, the kind (`CachedKind::HotUnit`), the
  content digest of **the tier-1 unit module** (cloned with the tier split facts, D13 (a); under
  D13 (b) it would equal tier 0's module), and every field of `UnitRequest` (so
  `lowering.optLevel` = `kTierUpLevel`, `bodyPrefix` = `kHotBodyPrefix`, `moduleName` =
  `eco-hot-<head>`).
- 02 adds `UnitRequest::bodyPrefix` and `LazyUnitNames::bodyPrefix`; the field-count
  `static_assert`s (`EcoUnitLoweringKey.cpp:43-64`) force their classification: `bodyPrefix` is
  **keyed**; `abiStable` / `abiChanged` are outputs. Tier-0 keys must not change: 02 keys
  `bodyPrefix` only when it differs from `kLazyBodyPrefix`, **or** bumps the key version once and
  says so (tier-0 objects stay byte-identical either way).
- **Until 07 lands, tier jobs bypass the cache** (`CacheUse::None`): `cacheLookup` keys every unit
  as `CodeUnit` or `DataUnit` (`EcoLazyEngine.cpp:490`), so a tier-1 object going through it in
  06 would be stored as a tier-0 entry.
- From 06 on (D19), a **tier-0** object whose lowering is not `abiStable` is not stored, so a tier-0
  hit counts as `abiStable` for 06's tier-0 ABI flag (tier-0 keys and objects unchanged; only such
  a store is skipped, a case 14's spike never met).
- Tiering settings are run-only and never keyed. Only objects with `abiStable` whose `publishHot`
  succeeded are stored (the store is queued by compile thread 0 after the link, R-A).
- The engine key holds the run's base `ObjectLoweringOptions` lines (`EcoRunDriver.cpp:688-693,
  715`; `EcoRunCache.cpp:296`), so every entry, tier-1 ones included, is keyed by the base level:
  identical tier-1 objects of runs at different base levels are stored once per base level
  (accepted: disk, not soundness). From step 10 on, `--tier` / `ECO_RUN_TIER` select the base
  level of an `--optimize` run, so they switch key sets without being keyed (DD10; 07 Design 3,
  JITC_001).
- `encodeUnitFacts` does not carry `abiStable` (`EcoUnitDigest.cpp:130-143`), so a decoded entry
  reads `false` (02's fail-closed default). On **every** `HotUnit` hit 07 runs `hotObjectRefusal` in
  the pre-link check (a refusal deletes the entry and lowers afresh) and then sets `abiStable = true` (only stable objects are stored; under D6 (b)
  the hashes would travel in the facts).
- The tier job looks up the cache after stage 1 (the key needs the tier-1 module's digest), never
  before main (the guard is the scheduler's main-started flag, which `markMainStarted` sets before
  sync mode tiers the units published before main, so those test-build lookups happen), and records no cache rows; `Counters::tierHits` counts its hits. The last-run
  record (`EcoRunCache.cpp:1249` refuses unknown kinds) gains `hot` lines.

### 3.7 Invariant rows

`design_docs/invariants.csv` today ends at HEAP_104, CGEN_106, SYS_012, JITC_003 (verified
2026-12-18; no plan reserves a higher number). Reserved for this series:

| id | row name | content (short) | owner |
|---|---|---|---|
| CGEN_107 | `JitHotUnits` | a tier-1 object lowers **the tier-1 unit module**: the unit's owned functions (the same members as tier 0; the unit plan has no level) cloned with the split facts of `kTierUpLevel` (D13 (a); under (b): the base facts), at `kTierUpLevel`, with bodies `__eco_hot.<n>` and module `eco-hot-<head>`; it defines no data, no initialiser and no global symbol but its bodies (`hotObjectRefusal`); the data unit and pinned units are never re-lowered; every lowering checks that each member's final ABI (type, calling convention, GC strategy, ABI attributes of return and parameters) equals its translated ABI, and a tier-1 object that fails is never linked | 02 |
| HEAP_105 | `JitHotPublication` | a link while the mutator runs uses `FreshPages` (the code end moved to a page boundary first, both linkers, packed memory manager kept) or, under D2 (a'), runs only while the mutator is parked in a demand pause, proved by a scheduler-made `PauseHold` (Part 10 B7); `publishHot`'s refusals; the public libunwind's write lock is held per FDE `add` and no unwinder ever runs in signal context in eco-run (B5); publication order: link (relocation; unwind registration, coherence and the stack-map section in any order among these three), listeners, ledger commit, body addresses, the publication hooks, then `membarrier(SYNC_CORE)`, then one release store per redirected slot; every tier link runs on compile thread 0 at normal priority (R-A); tier-0 code stays linked, registered and described; no new `JitCode` range; a tier publication changes no other unit's slot and writes no statistics row (full text: 03) | 03 |
| HEAP_106 | `JitTierScheduling` | Part 3.2-3.4: tier threads lower and compile thread 0 alone links (no thread with a raised nice holds the link lock or the unwinder's write lock, R-A), priority and budgets (jobs and the facts build admitted, speculative and tier jobs counted together), independence from speculation, failures (absorption only in the backend stage and never holding the link, slab or stack-map lock; a linker fatal error, or a `bad_alloc` once the link window is open, is 125, R-I), the serial cancellable facts build (R-C), exit and its bound; a unit whose tier-0 lowering is not `abiStable` is never tiered (D19) | 06 |
| SYS_013 | `MutatorSignalSafety` | the reserved sampler signal, `SA_RESTART`, thread-directed; every blocking call the mutator can reach handles `EINTR` and short transfers; every timed wait on the mutator is a back-off or predicate loop that re-checks its condition (allocator `sleepMicros`, the idle loop's `wait_for`), and no `poll`, `select`, `epoll_wait`, socket timeout or `connect` runs on it; `SignalService` refuses a reserved signal (not observable from Elm, which subscribes only `SIGINT`, `SIGTERM`, `SIGWINCH`); `replaceProcess` ignores reserved signals across `exec`, and children started through `spawnChild` get them reset to default (children of `llvm::sys::ExecuteAndWait` are not covered and inherit an ignored signal, harmless) | 04 |
| SYS_014 | `JitHotSampling` | the sampler: per-thread CPU timer on the mutator only, overrun-weighted samples, async-signal-safe handler writing a ring (no libunwind, no allocation; drops instances of another generation or on another tid), stop order (also in `~LazyEngine`), the monitor thread's rules, `hot.csv` | 05 |
| JITC_004 | (reserved, use only if JITC_001/003 cannot be amended) | tier-1 cache entries | 07 |
| CGEN_108 | `JitUnitCounters` | experiment only: the counting form of a tier-0 request (keyed), the entry increment added after optimisation and RS4GC, the counter page in the slab, a unit references only its own counter, tier-1 objects never count; `retired` if counting is not kept (full text: phase 6.5) | 6.5 |
| CGEN_109 | `JitLoopSwap` | experiment only: the loop-swap form of a request (keyed), the loop plan made on the translated IR, the swap site on each admitted back edge of tier-0 code (a volatile load and a `musttail` call with the call-site attribute `gc-leaf-function`), the loop entries `__eco_loop.<k>.<f>` of a tier-1 object, no counter and no swap check in tier-1 code; `retired` if swapping is not kept (full text: phase 8.5) | 8.5 |
| HEAP_107 | `JitLoopSwapTransfer` | experiment only: the swap page (transfer area and per-unit swap words, never a root), no collection between the stores into the area and the loads out of it, the swap call is not a statepoint because the tier-0 frame is gone, one mutator (HEAP_007), the word written once by `publishHot` after the slot stores when the tier-0 and tier-1 swap facts are equal; `retired` if swapping is not kept (full text: phase 8.5) | 8.5 |
| CGEN_110 | `JitLazyLoopEntries` | experiment only: the lazy-sites and entry request forms and the keyed `loopEntry` field; a lazy site tests its loop's own word, counts down, requests with a plain store, waits only in the test wait mode, and transfers as a CGEN_109 site, with no call in its cold blocks but the swap call; lazy-mode tier-1 unit objects carry no form; an entry object defines only its entry, from the tier-1 unit module with members as import copies or declarations; site digests in the optional facts section `swap-sites`; entry objects not cached; `retired` if lazy entries are not kept (full text: step 11) | 11 |
| HEAP_108 | `JitLazyLoopArming` | experiment only: the lazy swap page (area, requests and wait words, per-unit regions of loop words; never a root, never re-protected); who writes a loop word when (want once after `publishHot`'s slot stores; arm, by one release store after the FreshPages link and `membarrier` in `publishLoopEntry` on thread 0, or never, only after the monitor saw the request); entry jobs and their states, priority, exit and no retry, the unit staying Hot; the site-digest check; HEAP_107's GC argument unchanged; `retired` if lazy entries are not kept (full text: step 11) | 11 |
| JITC_005 | `JitProgramCache` | the program key and the stored prepared set (full text: step 12) | 12 |
| JITC_006 | `JitUnitManifest` | the manifest from (kind, unit, request digest) to unit-cache entry keys (full text: step 12) | 12 |
| CGEN_111 | `JitPreparedModule` | reserved for the cached post-pipeline module (full text: step 12) | 12 |

Existing rows each step amends (the sentences named must change, not only gain a clause):

| row | amended by | how |
|---|---|---|
| CGEN_106 `JitLazyUnits` | 02, 03 | (02) a second body name `__eco_hot.<n>`; "no code or data stores a body address __eco_body.n except its slot __eco_slot.n" covers both; "cloneUnitModule clones a unit ... with EcoSplit's import copies" says that tier-1 units use the import copies of `kTierUpLevel`'s facts; "a unit's object depends only on its unit module and the lowering options" stays true. (03) "the slot holds the lazy entry until the unit is published, then the body" gains "and after a tier-up its tier-1 body (JitHotPublication)" |
| CGEN_103 `ObjectFlavour` | 02 (check only) | the flavour fields are unchanged; tier-1 objects use the run's flavour (inline TLS included) |
| HEAP_102 `JitLazyResolve` | 03, 06 | (03, four sentences, text in 03; 06's amendment is written against the sentence as 03 leaves it, since both edit the one sentence "A compile thread never calls the allocator ... aborts)") "every link and publication happens before main or while the mutator is parked, which linkAndPublish checks (... a link after start without one aborts)" becomes: a link after start needs a `MutatorParked` scope **or** `FreshPages` placement (`publishHot`, HEAP_105), and `linkAndPublish` aborts without one; "pages of their own or a dual mapping" names `FreshPages`; "holds no lock the mutator or a collector needs" gains "except the public libunwind's FDE-cache lock for the length of one unwind registration of a FreshPages link" (Rulings R21); the publication hooks before the slot stores. (06) the same sentence, after 03's "(JitSpeculativeLowering),", gains "tier jobs may be lowered while it runs and compile thread 0 alone links and publishes their objects (JitTierScheduling, JitHotPublication)," (R-A; full text in 06) |
| HEAP_103 `JitSpeculativeLowering` | 06 | "Compile thread 0 alone takes first calls and publications after main" becomes "... first calls and tier-0 publications; tier publications follow HEAP_106"; "Speculative threads never ... take a link or slab or stack map lock" stays as it is under every D3 choice (R-A: speculative threads that lower tier jobs under the fallback hand the object to thread 0 for the link); the quiet stop is speculation's only |
| CGEN_107 `JitHotUnits` | 06 | "The data unit and pinned units are never re-lowered" gains "and neither is a unit whose tier-0 lowering was not abiStable, whose tier-0 object is then never stored either, so a tier-0 cache hit is abiStable (JitTierScheduling)" (D19: "abiStable on both sides" is then true of every redirect; entries of other eco-run builds never hit, the engine key holds the build ID) |
| HEAP_105 `JitHotPublication` | 06 | "writes no unit log or statistics row" becomes "writes no statistics row, and while a unit log is open the tier-1 `code.csv` / `objects.csv` rows" (06 writes them inside `publishHot`) |
| HEAP_100 | 03 (verify) | the concurrent `addSection` and the one `Code` range are relied on as written |
| HEAP_101 `JitFrameWalk` | 03 | "JIT FDEs are registered per unit with the public libunwind for C++ exceptions, check mode and crash reports" loses "crash reports" (`JitCrashReport.cpp` calls no libunwind function) and gains the step over a record-less frame and the FreshPages registration while the mutator walks, sound only because the FDE cache takes a reader-writer lock (`ECO_PUBLIC_UNWIND_LOCKED`) |
| SYS_009 `EcoRunHostContract` | 06 | a tier job's failure is not 125, except an LLVM fatal error before the backend stage or in the tier link |
| SYS_003 `EcoSystemServices` | 04 | `SignalService::subscribe` refuses a reserved signal |
| JITC_003 | 06 | after "Compile threads only enqueue and never wait for the writer.": a tier-0 code unit object whose lowering did not report `abiStable` is never queued for storing (D19) |
| JITC_001, JITC_003 | 07 | the `HotUnit` kind and its module digest; stored after `publishHot`; a hit is published `abiStable`; no retry of a failed cached publish |
| SYS_011 `EcoRunCrashReport` | 08 | tier-1 frames print raw as `__eco_hot.<n>+0x.. [jit]`; a compile thread lowering a tier job is marked `(tier-up)`, also in the parked list |
| JIT_PARITY_001 `JitParity` | 10 | the `tier-all`, `tier-half` (sync), `tier-drain` and `tier-default` legs, `tier-all` under the tiny nursery and rtdyld, `--require-hot` ("tier-1 code ran") |
| SYS_010 `ExecHandOver` | 10 | "Of the lowering options eco run passes eco-run only -O<n>" becomes "... only `--optimize` or `-O<n>`" (D4 (a); level code `-2`) |
| CGEN_106, CGEN_107, CGEN_109, HEAP_105, HEAP_106, HEAP_107, JITC_001, SYS_011 | 11 | as plan 11's section Invariants says |
| CGEN_106, JITC_001, JITC_002, JITC_003, HEAP_106 | 12 | as plan 12 says |

### 3.8 What is test-build only

- The prototype (01) and step 00's scratch binary: patches, never landed (D11).
- `ECO_RUN_TIER_TESTING` (06), defined on the test hosts only (`eco-run-tiertest`'s driver
  library, `obj.EcoRunner`, `ecoc`; neither of the last two is installed) and on the one `test`
  source that includes `EcoTierTesting.h` (`test/jit/JitTierTestEnvTest.cpp`). The engine stays free
  of the macro and has plain option fields (`tierSelect`, `tierDrainLimit`, `tierSync`,
  `tierHoldLower`, `tierIgnoreTracer`) that no shipped host sets. The hosts read the fixed hot list (`ECO_RUN_TIER_TEST_SELECT=list:<file>`), the sync mode
  (`ECO_RUN_TIER_TEST_SYNC=1`, R-B), "half the
  units for the whole run" (`=half`: **every second eligible unit in id order, starting with the
  first**, hot at its publication or at `markMainStarted`; a program with one eligible unit still
  tiers it), the drain before exit (`ECO_RUN_TIER_TEST_DRAIN=1`), and, for 08's gdb tier cases
  only, `ECO_RUN_TIER_TEST_TRACED=1` (plain field `tierIgnoreTracer`: D16's tracer check skipped,
  so a program started under gdb still tiers; DD1), and the exit tests' latch
  (`ECO_RUN_TIER_TEST_HOLD=lower|lower-no-finish`, plain field `tierHoldLower`, 06).
- Script variables of the test targets: `ECO_RUN_TIERTEST=<path of eco-run-tiertest>` (the default
  `run-eco-run-tests` leg's `$RT` cases, 08; 07's `run_cache_test.py` takes the path as
  `--tier-eco-run`; the script's unset block names the tier
  variables one by one, so this path variable survives it), and 09's harness overrides (Part 2
  row 09).
- Test drivers calling `LazyEngine::publishHot` directly (03, `ECO_JIT_TIER_ROUNDS`),
  `jit-tier-tsan`, the signal storm hook (04, `ECO_TEST_HOOKS` builds), and the parity runner's
  `--require-hot` (10).

Shipped settings that the gates also use (legitimate configuration, not test hooks):
`--tier=on` / `ECO_RUN_TIER=on` and `ECO_RUN_TIER_HOT_MS=0`.

---

## Part 4: open decisions

The series proceeds on each recommendation; the table says what changes if the user picks
otherwise. Each decision names the first step it blocks.

| id | question | options | recommendation and reasons (from the code) | blocks | if the user picks otherwise |
|---|---|---|---|---|---|
| **D13** (new) | which split facts a tier-1 unit is extracted with | (a) a second `SplitFacts` built at `kTierUpLevel`, once, on a tier thread after main, serially, cancellable and admitted (R-C, 3.3 rule 12); (b) the engine's one base-level fact set (no cross-unit import copies, no solo stamps in tier-1 code) | **(a)**. Tier-1 code is then exactly lazy `-O2`'s code for that unit (same plan, same members, same import copies: `buildUnitPlan` has no level, `EcoUnitPlan.h:95`), which is what 14's model, the 2.07 ratio and today's `--optimize` measure; under (b) hot code is worse than today's `--optimize` and D4 (a) would make `--optimize` slower in steady state. The tier-1 membership equals tier 0's by construction, and plans cannot differ by level (CGEN_106): the redirect set is every member. Cost: one `buildSplitFacts` over the frozen module and its memory, today paid up front by every lazy `-O2` run (UNVERIFIED size: 00 measures it with row 13's probe). 00 confirms or changes D13 on **measured whole-run figures** (ruling R-H: interleaved repeats of the `O2` and `O2nf` plain runs, bar-4 ratios, thresholds at least 2 x the spread), not on two Model A predictions, whose inlining bias differs between the options (00 4.1, 4.10). Under (a) the tier-1 module differs from tier 0's (keys, 3.6), and the D6 check still holds: owned definitions are cloned identically except for function attributes (the solo stamp, `EcoSplit.cpp:589-591, 597-599`), which are not ABI | 02 (00 confirms) | (b): 02 extracts with the engine's facts; 06 builds no second set; CGEN_107 says "base facts"; bars 4 and 1 are re-set by 00 from the (b) runs (Part 5), and step 10 still switches `--optimize` (U3); the loss against today's lazy `-O2` goes into the final decision record |
| **D1** | hot detection | (a) per-thread CPU-timer sampling of the mutator; (b) per-unit entry counters in tier-0 objects; (c) counting stubs | **(a)**. It measures time, which is what 14's model and step 00 use; tier-0 objects stay byte-identical with tiering on or off; the timer is thread-directed (`SIGEV_THREAD_ID`), so only the mutator's blocking calls are exposed, and `SA_RESTART` restarts many of them. The audit is real work (blocking calls in `runtime/src`, `elm-kernel` (40 C/C++ files), `system-kernel` (73), `eco-kernel` (10), `elm-explorations-kernel` (10), `experimental-kernel` (3), plus libcurl and OpenSSL; how many the mutator reaches is UNVERIFIED) but it is a one-time hardening. 01's arm P8 measures the sampler's cost first | 04 | (b): 04 is dropped; 05 becomes "entry counters": a new keyed `ObjectLoweringOptions` field set only when tiering is on (tier-0 objects then differ between tiering on and off; parity compares outputs only), a counter page in the slab, theta in calls; SYS_013 unused, SYS_014 describes counters. (c): as (b) but the stub block changes and every cross-unit call pays the increment. **Since U4 (2026-12-19): (b) is explored beside (a) by phase 6.5 (`eco-run-tiering-06x5-counting-detector.md`), behind a test-only switch; (a) stays the series' detector and 04 and 05 are built as planned. As 6.5 designs it, the counting form is a keyed `UnitRequest` field (not an `ObjectLoweringOptions` field, which would enter the engine key) and `hot.csv` gains a `calls` column in that mode only** |
| **D2** | how a tier object is linked while the mutator runs | (a) `FreshPages` placement for every tier link (one `CodeSlab` placement for both linkers: the code end moves to a page boundary, Rulings R3); (a') link tier objects **packed** on thread 0 while the mutator is parked in a demand pause (before the unit is marked `Published`), and use fresh pages only when no pause comes within `kTierPackWaitMs`; (b) a safepoint hand-shake in the allocator; (c) dual mapping of the slab | **Provisional on 01 (P5, P6, P7).** (a) is simplest and touches no allocator code, but gives hot code the page-per-object layout that cost 20 % on Bench (`CodeSlab.h:14-17`); (a') keeps packing for most tier links (pauses are frequent while new code is reached, `-O0` self-build about 17,800 pauses) and is sound under today's HEAP_102, at the price of tier links lengthening pauses. Recommend **(a') if P7 shows a layout cost above 2 %, else (a)**. Neither needs `runtime/src/allocator/` | 03 (01 decides) | (b): 03 adds a safepoint request polled by the mutator and a hand-shake in `runtime/src/allocator/` (TLA+-modelled; read `test/tla/README.md`, expect a model change and canary update). (c): 03 rewrites `CodeSlab` over a `memfd` (every link changes; musl and seccomp UNVERIFIED) |
| **D3** | which threads run tier jobs | (a) the idle threads S+1..T-1, capped at k; (b') speculative threads, only after new speculative work has stopped (quiet stop); (b) speculative threads, ahead of not-yet-started speculative jobs; (c) k new threads beyond T | **Provisional on 01 (P2, P3, P4, 4-CPU row).** (a) adds no thread and never waits for speculation (threads S+1..T-1 are idle today, verified); (b') needs no new thread rule and 14's `-O0`-timeline held-back variant still held both GOs (122.25 / 146.84 s); (b) costs speculation throughput. Recommend **(a)** if P2 beats P3 by more than noise, else **(b')** for its simplicity; on 4 CPUs the effective-k rule of 3.1 applies | 06 (01 decides) | (b): Part 3.3 rule 3 becomes the only rule. (c): `--jit-threads` semantics change (docs; 3.2 of the JIT index) |
| **D4** (**ruled** by the user, 2026-12-18, Part 9 U1, amended by U3) | CLI and defaults | `--optimize` = (a) start `-O0` and tier to `-O2`; (b) `-O2` on first call, tiering a separate opt-in. Dev mode tiering on by default: yes / no | **Ruled, no longer a recommendation.** The user: "with tiering lets start with --optimize enabling tiering." The coordinator's reading of that sentence, recorded as such: **`--optimize` = (a)**, with `--optimize --tier=off` = every unit at `-O2` (today's `--optimize`, so turning tiering off never gives untiered `-O0`); this needs `Options::optimize` apart from `optLevel` (`EcoRunDriver.cpp:502-503` sets only the level today). `-O<n>` stays "base level of every unit" for `eco-run`: `-O2` gives today's lazy `-O2` (tiering off, reason `level`). **Dev mode does not tier by default at step 10:** `kDefaultTierPolicy` stays `TierPolicy::Off`, and `--optimize` maps `Default` to `On` by itself (the `Default -> kDefaultTierPolicy` mapping is the eco-run driver's alone), so the one constant expresses "A-opt on, A-dev off"; a dev-mode run prints `eco-run: tier: off (default)`, and dev-mode tiering stays reachable by `--tier=on` / `ECO_RUN_TIER=on`. **Step 10 switches `--optimize` whatever 09's bars say (U3, superseding U1's gate):** 09 reports every A-opt and A-dev bar PASS / FAIL as evidence for the final decision record (Part 5, "Final decision"); the A-dev rows also inform a later decision on dev mode's default. `eco run` then passes `--optimize` instead of `-O2` in optimized mode (`EcoRunRequest::optimize`, level code `-2`, decided in `Terminal/Make.elm`). Limit: `Config` merges mode defaults with file, environment and flags (`Builder/Eco/Config.elm:286`), so `eco run --optimize -O2` cannot be told from `eco run --optimize` and tiers too (documented; Rulings R30) | 10 | (b) remains only as what "do not keep" could fall back to at the final decision: `--optimize` means `-O2` again; `eco run --optimize` gains tiering only through `ECO_RUN_TIER=on` |
| **D5** | tier level for dev mode | `-O2` or `-O1` | **`-O2` for both modes**, unless 00's information-only `-O1` runs show `-O1` within 5 % of `-O2`'s per-unit speed at under half its lowering cost; then 09 measures `kTierUpLevel` = 1 for dev **with a scratch binary only**; adopting it is product code (`LoadOptions::tierLevel`), done in step 10 after the user's ruling | 09 | `-O1` for dev: `kTierUpLevel` per mode (`LoadOptions::tierLevel`, in 10); the key already distinguishes levels |
| **D6** | form of the ABI check | (a) local: in every lowering, the final ABI of each member equals its translated ABI; (b) cross-lowering: tier 0 records hashes (also in the cache facts), tier 1 compares | **(a)**. Translation has no level (`EcoUnitLowering.cpp:240`, verified); the level enters through the split facts (D13) and the backend. Owned definitions are cloned identically into both unit modules except for function attributes (the solo stamp, not ABI), so their translated ABI is the same, and "final == translated" in each lowering implies tier 0 == tier 1 without storing anything (0 differences in 3,567 functions in 14's spike) | 02 | (b): 02 adds per-member hashes to `LoweredUnit` and the cache facts (`encodeUnitFacts` version bump, every entry invalidated once); 06 compares before `publishHot` |
| **D7** | hot units above `kTierMaxUnitOps` | (a) never re-lowered; (b) re-lowered anyway | **(a)**. Cancellation is checked between stages and after emission only (HEAP_103), so one emission, or one cancellation interval of the tier facts build (R-C, 3.3 rule 8), bounds the exit wait; the compiler's largest functions took up to 17 s at `-O2` (14 Current state 2). 00 records the hot time above each cap and sets the value by the **maximum rule** (ruling R-F): over every `-O2` lowering row (`call:` of any `spec`, `spec`, `start`; speculation lowers the largest units, so demand rows alone miss them), the cap is the lower bound of the smallest ops bucket holding any row above Lmax = 0.25 s; a sparse bucket never inherits a pass; the floor is the plan's 1,024 (14's data: 2,048) | 06 (00 sets the value) | (b): exit may wait one whole `-O2` lowering of the largest unit; 06's exit test must bound it |
| **D8** | the sampler's signal | (a) one real-time signal reserved by eco-run and refused to guests; (b) `SIGPROF` | **(a)**. The C++ `SignalService` API accepts any signal below 128 except `SIGKILL`/`SIGSTOP` (`SignalService.hpp:153`, `.cpp:200-205`), so any choice collides with some kernel code; a real-time signal with the fewest users. Elm programs can subscribe only `SIGINT`, `SIGTERM` (`SystemManager.cpp`) and `SIGWINCH` (`TerminalManager.cpp:146`), so the refusal is not observable from Elm; it is still a declared difference in `docs/eco-run.md`. glibc reserves the first real-time signals for NPTL and musl differs: 04 picked 61 from both. `eco-run` reserves it always, tiering on or off, so guest behaviour never depends on `--tier`; test hosts reserve it only when tiering is on | 04 | (b): 04 reserves `SIGPROF`; profilers of the guest conflict |
| **D9** | LLVM fatal error in a tier job | (a) as a speculative job, limited as Part 3.4 says; (b) always 125 (14 A.9) | **(a)**: the machinery exists (`absorbSpeculativeFatal`, `inUnitBackendStage`), and a background optimisation should not end a run tier 0 serves correctly. A fatal error in the tier link is 125 under both options (it cannot be absorbed safely) | 06 | (b): HEAP_106 and SYS_009 say every tier fatal error is 125 |
| **D10** | tiering in `EcoRunner` / `ecoc -emit=jit` | (a) available through `ECO_RUNNER_FLAGS` (`applyLoadFlags`), default off for ever; (b) eco-run only | **(a)**: the JIT E2E suite then runs tiered. It is a net only with the forced legs of Part 5 (sync mode: tier-up inside the first demand pause and before main; per-program "tier-1 code ran" check; R-B): its programs run for milliseconds against about 6 ms per `-O2` unit lowering | 06 | (b): 06 drops the plumbing; 10's parity legs carry the whole burden |
| **D11** | where the prototype lives | (a) a patch under `benchmarks/eco-run-tiering-proto/`, tree restored (as `benchmarks/spec-predict-loop.md` did); (b) in-tree behind `ECO_RUN_TIER_TESTING` | **(a)**: its code is hard-coded and 02-06 rebuild it properly | 01 | (b): 01 adds `eco-run-tiertest` early (06 extends it) and keeps the tree green with it |
| **D12** | acceptance bars | Part 5's provisional bars | proposed by 00 on that day's numbers; the series proceeds with the proposal (U3) and the user may change it at any time; the bars judge, they do not stop (Part 5) | none (01 uses them) | the bars change; nothing else |
| **D14** (new, 2026-12-18; **resolved** 2026-12-18, Part 9 U2) | the static musl build if its public libunwind has no FDE-cache lock | (a) rebuild the musl toolchain's libunwind with threads, so the Release binary can tier; (b) no tiering on static musl: `resolveTierPolicy` resolves `Platform` from `!CoreSync::publicUnwinderLocked()` before the base level is chosen (DD2), and `hotPublication()`'s `UnwinderUnlocked` is the net at `start()`; reason `platform` | **Resolved: the static musl libunwind is locked** (researched at the user's request). Source at the pinned `LLVM_COMMIT=8d4fc8f1d17e64e1826346a0230a87b50ec371e4`: `libunwind/CMakeLists.txt:56-57` (`LIBUNWIND_ENABLE_THREADS` ON, `LIBUNWIND_WEAK_PTHREAD_LIB` OFF), `_LIBUNWIND_HAS_NO_THREADS` only when threads are off (`:318-319`), `src/RWMutex.hpp` then plain `pthread_rwlock_{rdlock,wrlock,unlock}`, `src/UnwindCursor.hpp:183-257` (`findFDE` shared; `add`, `removeAllIn`, `iterateCacheEntries` exclusive). Recipe: `docker/llvm-alpine.Dockerfile:84` builds it with `LLVM_ENABLE_RUNTIMES="libunwind"` and no thread option; Alpine's `llvm-libunwind-static` (`/usr/lib/libunwind.a`) is built by aports `main/llvm-runtimes/APKBUILD`, which sets only `LIBUNWIND_SYSROOT` and `LIBUNWIND_HAS_NODEFAULTLIBS_FLAG=OFF`, so whichever archive the static link resolves has the lock. Binary: the 0.2.0-rc1 static musl bundle's `lib/eco-runtime/libunwind.a` (`${LLVM_LIBUNWIND_LIBRARY}`, `CMakeLists.txt:828-835`) has strong undefined `pthread_rwlock_{rdlock,wrlock,unlock}` in `libunwind.cpp.o`, and its musl `libc.a` defines them (weak aliases of strong `__pthread_rwlock_*`, no stubs). Evidence in 03 Current state 6. **No toolchain rebuild is needed: (a) is moot.** (b)'s machinery (`check-public-unwind`, `ECO_PUBLIC_UNWIND_LOCKED`, `publicUnwinderLocked()`, the `UnwinderUnlocked` mapping) stays only as the safety net for a future toolchain built without threads; `check-public-unwind` on the musl archive of today's tree, in the static Docker check on the user's go, is the per-build confirmation (no static musl binary of today's tree was inspected or run) | 03 (its musl check, on the user's go), 10 | n/a (resolved by evidence). Should a future toolchain be built without threads, (b) applies by itself: `tier: off (platform)` and `--optimize` gives `-O2` |
| **D15** (new, 2026-12-18) | small machines | whether 09's 4-CPU rows can veto, and a minimum CPU count | **Rows stay reported, not a veto (Part 5); if tiered runs on 4 CPUs are slower than untiered on bars 1-3 by a clear margin, step 10 adds `kTierMinCpus` (the smallest CPU count whose rows pass), `TierOff::Cpus` and the `--verbose` reason `cpus`** | 10 | a veto: superseded by U3 (no measured row stops a step); `kTierMinCpus` stays a product choice the user may make at the final decision |
| **D16** (new, 2026-12-18, review R-E) | a debugger or tracer attached at start | (a) tiering off with reason `debugger` when `/proc/self/status` shows `TracerPid` != 0 at policy resolution (gdb, lldb, strace stop or report on every sample signal); (b) tiering left on, users told to `handle SIG61 nostop noprint pass` | **(a)**: a 250-1000 Hz real-time signal makes an interactive gdb or lldb session unusable and floods `strace`; the off reason is cheap and visible under `--verbose`. Either way the docs (`docs/eco-run.md`, 05; profiling and debugging section, 08) give the gdb and lldb commands to pass signal 61, and every test that runs eco-run under a debugger passes them | 05 | (b): no `Debugger` reason; docs and tests only |
| **D17** (new, 2026-12-18, review DD8) | hot code left at `-O0` under `--optimize` after the base level was chosen: a tier split facts failure (built after main, R-C) stops tiering for the run; units above `kTierMaxUnitOps` are never eligible (D7 (a)); an abandoned tier-up keeps its unit at tier 0 | (a) accept: the run goes on at `-O0` for those units, `--verbose` names each case (06's facts stop and abandonment lines; 10 adds the count of hot units above the cap), docs "Limits" state it, and 09 measures per bar program the share of sampled CPU in such units (`cold_hot_share`), A-opt passing only if it is <= x_max on every bar program (5 % was a placeholder; 09 Design 7b derives x_max from bar 4's margin, 01's layout cost, the sampler bound and 00's code-speed ratio, about 12 % on 14's figures, and the user confirms it; until then the stricter applies); (b) under `--optimize`, lower ineligible units at `-O2` from the start (a per-unit base level: 02's request and key, 06's eligibility, 07's keys; the `-O0` run's split facts would serve an `-O2` lowering, or a second facts build before main, against R-C); (c) end the run with advice on a facts failure | **(a)**: the three cases are rare or small by construction (the facts build fails only under memory pressure; the cap is an exit-wait bound chosen so few units exceed it, D7; abandonment is a defect path), (a) costs a measurement and docs, (b) touches four steps' contracts for a case 00/09 can size first, and (c) kills a run that tier 0 serves correctly. 09's gauge is reported PASS / FAIL in the final decision record; if it fails, (b) is a follow-up plan the user may order, and step 10 proceeds (U3) | none (09 measures; listed in the final decision record) | (b): a new plan before 10; 02, 06, 07 gain a per-unit base level. (c): 06's facts failure becomes 125 with a message under `--optimize` |
| **D18** (new, 2026-12-18, review A15) | the stack-depth threshold of 09's A-opt stack check: at `-O0` a recursive frame is about 2.8 x its `-O2` size (`DeepRecursion64MiBStackTest`: 272 B vs 96 B), and no OSR moves a running recursion to tier 1, so under A-opt a program reaches about 0.35 x its `-O2` depth on the 64 MiB program thread; `run-eco-run-tests.sh:501-530` holds eco-run (at `-O2`) to surviving D/2, D the native `-O2` depth | (a) A-opt FAIL if eco-run's overflow depth at `-O0 --tier=on` is below D/2 (the existing contract); (b) the E2E corpus's deepest programs decide (each must pass at `-O0 --tier=on`), the D/2 check and the depth ratio are reported; (c) step 10 raises the program thread's reserved stack under `--optimize` by the measured ratio (about 3 x, virtual address space only), and (a) is checked on that binary | **(b)** for 09's verdict, since real programs, not a synthetic depth, should decide whether `--optimize` regresses users; report the D/2 result, and if it fails, plan (c) as a follow-up of step 10 (cheap: a reservation, not resident memory). (a) as stated would almost surely fail A-opt by construction | 09 (10 if (c)) | (a): A-opt very likely FAIL, reported; step 10 proceeds (U3); (c): 10 adds the larger reservation, and 09 re-runs the stack check on it |
| **D19** (new, 2026-12-18, review E) | a unit whose **tier-0** lowering is not `abiStable` (D6 (a) proves tier 0 == tier 1 only from "final == translated" on **both** sides, CGEN_107; 02 Q1 ruled "06 prints one line, no failure" but nothing stopped such a unit from being redirected, and a tier-0 cache hit decodes `abiStable = false`, 3.6) | (a) such a unit is never tiered: 06 keeps a per-unit tier-0 ABI flag (`tierZeroAbiStable_`) from every fresh tier-0 lowering, moves the unit `Cold -> Abandoned` at its publication with one `--verbose` line, and from 06 on a tier-0 object that is not `abiStable` is not stored in the cache, so a tier-0 hit counts as stable; (b) tier it anyway (the line only), relying on 14's 0 differences in 3,567 functions; (c) carry tier 0's per-member ABI hashes and compare them with tier 1's (D6 (b)) | **(a)**: it keeps CGEN_107's soundness argument true for every redirect at the cost of one flag per unit and one skipped store in a case 14 never met; (b) leaves a redirect with a possibly different ABI (a wrong-code risk, not a crash we would see); (c) is D6 (b)'s facts change for the same rare case | 06 | (b): no flag, no store change; CGEN_107 says tier 0's stability is assumed. (c): as D6 (b) |

---

## Part 5: acceptance of the series, gates and measurement rules

### Series acceptance (provisional; step 00 fills in the numbers, D12)

With step 09's frozen constants and tiering on, on the machine of 00 (12 CPUs), and as a reported
row (not a veto, unless the user rules otherwise) on 4 CPUs (`taskset -c 0-3`):

1. **A-opt, long:** the optimized self-build under `eco-run --optimize` (tiered) is at most
   `P2 - 0.5 x (P2 - Tpred)` and at least 5 % below `P2`, where `P2` is today's lazy `-O2` wall
   (137.98 s on 2026-12-18; 00 re-measures; 09 re-takes it with its own binary at `--tier=off`)
   and `Tpred` 00's Model A prediction **under the D13 option chosen**, converted to a plain-run
   figure: Model A replays a perf run, so `Tpred_plain = (M_0 + t_pred) x exit(m-O0-long) /
   exit(m-O0-long-perf)` (00 Design 4.9). If 00's model predicts under 5 % (on `Tpred_plain`, applied at
   00), A-opt's 00 verdict is NO-GO (recorded, U3).
2. **A-dev, long:** the dev self-build (dev-mode MLIR, base `-O0`, tiered) is at most
   `P0 - 0.5 x (P0 - Tpred_dev)` and at least 10 % below `P0`, the untiered `-O0` wall
   (`Tpred_dev` converted to plain as in bar 1).
3. **Short runs:** the compiler building Hello (P_short, both modes; evaluation set) at most
   1.05 x the untiered `-O0` run; the
   start-up probes of `spec-predict-loop.md` D3 (hello/run, bench/list, bench/ep1, dev and opt) do
   not regress against untiered `-O0` by its rule.
4. **Steady state** (both uses, A-opt and A-dev): jit-core geomean with tiering at most 1.10 x lazy `-O2`'s (1.052 x AOT on
   2026-12-18); Bench `json=25000 --warmup 262 --runs 10` median run at most 1.05 x lazy `-O2`'s.
   **Under D13 (b)** this bar compares against lazy `-O2` on base facts measured by 00, and the
   loss against today's lazy `-O2` is reported in the final decision record.
5. **Memory:** peak RSS of every self-build at most 12 GiB and at most untiered `-O0` + 1 GiB
   (the tier split facts included); background CPU of tier jobs reported.
6. **Correctness:** identical outputs in every row (the self-build writes the fixed point); no gate
   regression.

No bar gates a step (U3): every bar, A-opt (1, the opt rows of 3, 4, 5, 6, 09's stack check and
the D17 gauge) and A-dev (2, the dev rows of 3-6), is reported PASS / FAIL on 12 and 4 CPUs in the
final decision record; step 10 switches `--optimize` either way (D4), and the A-dev rows inform a
later decision on dev mode's default. Bar 6's correctness part is not a performance figure: a
wrong output stops the step that produced it until fixed.

**A-dev and CLAUDE.md's optimized-mode rule.** Bar 2 and every dev row measure **dev-mode MLIR**
(the compiler's dev MLIR as 14 made it: `eco make` without `--optimize`, Stage 1 front end, its
sha256 pinned in the decision record). This is a deliberate, named exception to CLAUDE.md's rule
that benchmark builds use optimized mode: A-dev is about dev mode. Every other build (test
programs, the compiler's optimized MLIR, Bench, Hello for the opt rows) uses `--optimize`.

### Final decision (keep or drop; after step 10)

After step 10's work the user alone decides whether tiering is kept. Step 10 assembles the input,
one decision record (in 10's "As built", linked from this index): every bar of this Part PASS /
FAIL on 12 and 4 CPUs with m, b and s; 00's and 09's figures (and 01's verdicts); the known costs:
D17's hot code left at `-O0` (`cold_hot_share` against x_max), D18's stack depth (the corpus
programs, D/2 and the ratio), peak RSS and the tier jobs' background CPU, the sampler cost against
its bound; the product choices that proceeded on their recommendations (D15-D19, the HEAP_102
exception, D13's and D2's outcomes); and every item left UNVERIFIED in the series. **Drop** means,
at the user's choice, that the branch is not merged, or that the default is reverted to off
(`--optimize` back to `-O2`, D4 (b)); it is not designed here.

**As built (2026-12-20): the record is `plans/eco-run-tiering-decision-record.md`.** Its result in
brief, from step 10's decision round (medians of 3 runs, 5 where the spread was over 3 %, one
frozen binary, 167 of 167 outputs right):

| bar | 12 CPUs | 4 CPUs |
|---|---|---|
| 1 optimized self-compile | 104.6 s against 142.2 s at `-O2` (limit 126.7 s): PASS | 115.7 s against 173.3 s: PASS |
| 2 dev self-compile | 130.5 s against 178.5 s at `-O0` (limit 159.4 s): PASS | not run |
| 3 Hello, opt / dev compiler | 1.010 x / 1.021 x untiered `-O0`: PASS; start-up probes not run | 1.013 x: PASS |
| 4 Bench geomean; json-long | 1.018 x `-O2`: PASS; 1.024 x: PASS (spread 10 %; 09 measured 1.057 x) | 1.030 x (one run): PASS |
| 5 memory | 10.3 GiB against 10.0 GiB: PASS | 10.1 against 10.0 GiB: PASS |
| 6 outputs | equal in every row: PASS | PASS |

With the unit cache: tiered cold 105.6 s, tiered warm 90.5 s, `-O2` cold 143.8 s, `-O2` warm
88.0 s (a warm `-O2` run is 2.5 s faster than a warm tiered one). The decisions left to the user
(keep or drop, detector, loop swapping, facts delay, dev mode, debugger, threshold knob) and the
held gates are in the record's sections 7 and 8.

### Runs of step 00 (D13 made measurable)

| run (per mode m = dev, opt) | stands for | how |
|---|---|---|
| `m-O0-long`, `-perf` | the tiered run's tier 0 and its pauses (Model A's base) | `eco-run --no-cache -O0` (unchanged) |
| `m-O2-long`, `-perf` | `P2` and tier-1 code under **D13 (a)** (lazy `-O2`, `-O2` facts) | `eco-run --no-cache -O2` (unchanged) |
| `m-O2nf-long`, `-perf` | tier-1 code under **D13 (b)**, exactly: lazy `-O2` lowering on base-level (`-O0`) facts | a **scratch** eco-run built from today's tree with a small patch in `LazyEngine::create` (facts level from `ECO_SCRATCH_FACTS_LEVEL`, a timing line, and a facts probe `ECO_SCRATCH_FACTS_PROBE`; stock behaviour without the variables; never landed; binary kept under `/home/dev/ecorun-keep/tier00/`) |
| `m-O2env-long-perf` (only if the scratch build is refused) | a **lower bound** on D13 (b)'s code | stock eco-run `-O2` with `ECO_SPLIT_IMPORT_LEAF_MAX_OPS=0 ECO_SPLIT_SOLO_INLINE_THRESHOLD=0 ECO_CAP_INLINE_MAX_INSTS=0` (`EcoSplit.cpp:76, 88, 101`); the last variable also turns off the in-unit `$cap` prepass (`EcoBackend.cpp:5229-5232`), so this run understates (b) and is labelled so |
| `m-O2nf-long-r2`, `m-O2-long-r2` | the repeats that let D13 be decided on measured walls (R-H; A-B-B-A with the first plain runs) | as the first plain runs |
| jit-core peak, `-O2` and `-O2nf` | bar 4's baseline under (a) and (b) | as `spec-predict-peak.sh` with the two binaries, each twice, interleaved; json-long five times per binary, alternating |
| `m-O1-long-perf` (information, D5) | `-O1` as tier level | `eco-run --no-cache -O1` |
| the four P_short runs | rule (o1), bar 3 | as 14 |

Model A is evaluated with `(r(u), L_2, K_2)` from `O2` (D13 (a)) and from `O2nf` (D13 (b)). The
cost of the tier split facts (time, RSS) is **timed by the scratch binary's facts probe** (the
base set, then the `kTierUpLevel` set with the base set alive): `buildSplitFacts` runs in
`LazyEngine::create`, which `loadProgram` calls outside any timed scope
(`EcoProgramLoader.cpp:254-255`), so no report row holds it, and the `-O2` / `-O0` start-up
difference also mixes `-O2` lowering of the start-up units.

00 gates every run on the load (below 1.5), while r14 checked once at session start (below 1.0,
`eco-run-r14.py:530-534`) and 14's runs started at loads of 1.3-4.5: 00's figures are not strictly
comparable with 14's, which 00's record says. Inputs that 01 and 09 need across a container
restart live in the durable folder `/home/dev/ecorun-keep/tier00/` (outside the repository, not
`local-dev/`).

### Gates per step

Every product step runs, once each, output to a file under `/tmp/ecorun/tier/NN/` and read from
there: its own new tests first; the engine legs every eco-run-jit plan runs (`build/test/test`
JIT E2E, `build/test/stress-test`, one tiny-nursery `stress-test` run); `run-eco-run-tests`;
the `test/jit` unit tests; AOT objects hash-identical to the step's start; and, where named,
`jit-tier-tsan` (03, 05), `check-public-unwind` (03), `jit-scheduler-tsan` (06),
`check-run-cache-env` (04, 05, 07), `run-eco-run-cache-test` (07), `run-eco-run-tests-tier` (06
on). Step 04 adds its signal stress leg (`run-signal-storm`) and the eco/system E2E programs; its
filtered `run-jit-run-e2e` (`TEST_FILTER=eco-system/ ECO_RUN_E2E_ENGINE=eco-run`) is leg (d) of
`run-signal-storm`, run with Gate B2 on the user's go. Builds of test programs use `--optimize` (plus `--debug` where they use `Debug.*`).

**Forced legs** (from 06 on): the same engine legs again with `ECO_RUN_TIER=on
ECO_RUN_TIER_HOT_MS=0` (and `ECO_RUNNER_FLAGS=--tier=on`) **on the test build with
`ECO_RUN_TIER_TEST_SYNC=1`** (R-B: every eligible unit is tiered inside the demand pause that first
publishes it, and units published before main before `markMainStarted` returns, so the program
runs tier-1 code from each unit's first call), once under `ECO_GC_WALK_CHECK=1`. In
`build/test/test` only the JIT E2E suites run forced (`--filter`): the JIT unit suites
(`JitSpec/*`, `JitLazy/*`, ...) call `loadProgram` with `tier = Default` and keep exact
expectations, so they run in the default leg only. Per program the test host checks that
**tier-1 code ran** (3.1: `tierEntries >= 1` and `tierFirstCallsTier0 == 0`; the parity runner
reads the same counts from the unit log, 10); a program fails the leg otherwise, unless its unit
log says `tier_eligible=0` (exempt and listed). **One drain-at-exit leg** (`ECO_RUN_TIER_TEST_DRAIN=1`
without sync: `run-eco-run-tests-tier` and the JIT E2E suites once) covers the exit path only; its
check is `tierPublished >= 1`. Forced mode needs no sampler (a timer failure leaves forced tiering
on); the sampler's E2E coverage is 05's sampling legs and 04's storm leg, not the forced legs.
The release binary is run forced without drain once, to show the exit path drops queued tier
work cleanly.

**On the user's explicit go only:** `full`, Gate B2 (`run-aot-e2e`, `run-jit-run-e2e`),
`run-jit-run-e2e-gc`, `ECO_HEAP_VALIDATE`, `--target bootstrap`, the static musl Docker check,
Mac and Windows runs. A step whose targeted legs are green and whose full gate is owed lands as
`partial` with `remaining` naming it.

If any step touches `runtime/src/allocator/` (only under D2 (b)): read `test/tla/README.md`
first, run `tla-canary`, and treat a canary failure as the README says (never just repair the
hash).

### Measurement rules (00, 01, 09, and any timing a product step records)

- **Unloaded machine:** each row starts only when the 1-minute load is below 1.5 (wait, printing
  the load each minute, fail after 30 minutes). Timings taken under other load are not evidence.
- **Noise (ruling R-H):** every decision threshold is at least 2 x the measured run-to-run spread
  of the quantity it judges. A row that decides an A/B comparison runs **twice, interleaved**
  (A B B A), and its spread is `|run1 - run2| / mean`; a baseline is measured in the same session
  as the arm it judges. No re-running until a result looks right: a comparison whose margin is
  inside 2 x the spread is "inconclusive" or "undecided" (09 Design 5, 05 Acceptance 4), never a
  pass. A rule with a missing input is `not evaluated (<reason>)`. Rows record `llvm_assertions`, the eco-run sha256, the
  flags and environment, the load at start, the CPU count and affinity, the compile-thread count
  and `spec_threads`.
- **Scratch under `/tmp/ecorun/tier/<NN>/`**; durable results go into the sub-plan's decision
  record and, for 01/09, into `benchmarks/eco-run-tiering-*/` (small files only). **Nothing under
  `local-dev/`.**
- **Development and evaluation sets** (as `benchmarks/spec-predict-loop.md` section 3): constants
  are tuned only on Bench and Hello **run as guests of `eco-run`** (development); the compiler
  (self-build in both modes, the compiler building Hello, `make --optimize` of Bench) is
  evaluation, run once per frozen method. 00 and 01 use the compiler as 14 did. **Ruling R-G:**
  theta (00) and k (01; 01's k wins over 00's) are decided on that compiler evidence and frozen by
  09 unchanged, as is `kTierMaxUnitOps` (00, D7's maximum rule; 09 only checks it). 09 tunes only
  what Bench can move (`kTierSamplePeriod`, and the pack-wait pair under D2 (a')), on the **tuning
  half** of jit-core: the 26 workloads are split before any row, by category, alternately in file
  order (09 Design 1); bars 3b (start-up probes) and 4 are judged on the **held-out half** and the
  start-up probes, which no tuning rule reads. A candidate within noise keeps the provisional
  value.
- **Sampler cost (one bound for 05 and 09; review A7):** with sampling on and nothing hot, the Bench
  json-long median and the Hello build (05), and json-long and the jit-core tuning half's geomean
  (09's TD4), are each at most **1.01 x** sampling off, measured as at least 10 interleaved on/off pairs beside off/off
  control pairs, decided as 05 Acceptance 4 says (undecided while 2 x the control spread exceeds
  the 1 %). 01's P8 figure is the measured cost of a 1 ms sampler on the self-build; it informs the
  period choice and 01's GO arithmetic but does not move the bound.
- **Baselines of 01 and 09** are their own `off` / `--tier=off` rows, interleaved with the arms
  they judge; 00's figures serve as a drift check (a difference above 3 % is reported).
- **Small machine:** 01 (its best arm) and 09 (every bar) add a row under `taskset -c 0-3` (the
  whole process tree; eco-run then reports T = 4, S = 1).
- **Outputs checked in every row** (the self-build's output equals the compiler MLIR, the fixed
  point); a mismatch stops the session.
- **Perf runs** follow 14's method, with 14's perturbation check (perf twin at most 1.10 x plain).
- **Never two heavy jobs at once** (a build, a test binary, a measurement); `ulimit -c 0`.

---

## Part 6: risks

| risk | how it shows | what to do |
|---|---|---|
| the gain is gone on today's engine (`-O2` is already 5 % faster than `-O0` on the self-build) | 00's verdicts | recorded; the series continues (U3); the final decision record carries it |
| tier-1 code weaker than lazy `-O2` (D13 (b)) | 00's `O2nf` rows | D13 (a) |
| the tier split facts cost much time or memory | 00's up-front and RSS difference | build them on a tier thread after main (3.3 rule 12); if too large, D13 (b) by 00's rule (4.10; the series proceeds with it, the user may change it) |
| the model was optimistic: thread competition, publication cost, live tier-0 frames | 01 below the bars | recorded; the series continues (U3); 09 measures the real thing; the final decision record carries it |
| fresh-page layout slows hot code (20 % on Bench for page-per-unit) | 01 P7 | D2 (a') |
| long-running loops stay in tier 0 (no OSR; calls inside a unit go to tier-0 bodies) | 00's `late_share`, 01; 6.5's `LongCalls` row | explored in phase 8.5 (loop swapping, U5) behind a test switch; lazy loop entries (step 11) ship on by default since U13 (2026-12-20); a loop the transfer cannot carry still stays in tier 0 |
| a page holding published code made writable during a tier link | a mutator `SIGSEGV` in 03's test | HEAP_105: the window's first page holds no code, or the mutator is parked |
| the mutator's GC walk steps a record-less JIT frame (and check mode every frame) with the public libunwind while a tier thread registers FDEs (HEAP_101) | a crash or hang under `ECO_GC_WALK_CHECK=1`, 03's test with record-less frames | glibc build verified locked (rwlock symbols); static musl verified locked by source, recipe and the rc1 archive (D14, resolved); 03's `check-public-unwind` records it per build (`ECO_PUBLIC_UNWIND_LOCKED`) and an unlocked build would turn tiering off (`platform`), the net |
| a fatal LLVM error in the tier link | run ends 125 | accepted (Part 3.4); same exposure as a demand link |
| signals on the mutator break a blocking call or a partial transfer | 04's stress leg (01's P8 cannot show it: its CPU-time timer never fires while the mutator blocks) | 04's audit; D1 (b) as the fallback |
| per-thread CPU timers fire only on the scheduler tick | 05's granularity measurement | overrun-weighted samples; theta in CPU time |
| `membarrier` unavailable (old kernel, container seccomp, static musl) | registration fails | tiering off, reason `membarrier`; UNVERIFIED in Docker's default profile |
| the forced gates exercise little (millisecond programs: with only a drain at exit, tier-ups land after the last Elm call and tier-1 code never runs) | tier-1 code unexecuted although `Hot` > 0 | sync mode (R-B): tier-up inside the first demand pause; the check is "tier-1 code ran" (`tierEntries`, `tierFirstCallsTier0`); drain-at-exit kept for the exit path only |
| priority inversion: a reniced thread holding `linkMutex_` or the unwinder's write lock while the mutator is parked or walks | demand and GC pauses stretched on busy small machines | R-A: tier threads only lower; thread 0 (normal priority) links |
| a tier facts build at exit (uncancellable, whole module) | exit waits for it | R-C: serial, cancellable, admitted, inside the exit-wait bound; 06 measures the bound on a large module |
| units above `kTierMaxUnitOps` hold much hot time | 00's table | D7; a later finer-cancellation plan |
| memory: two copies of hot code, `-O2` lowering on k threads, the tier facts; the `-O0` self-build peaks at 10.09 GiB | 00's Mpred, 01, 09 | the 12 GiB bar; `kTierJobBytes`; the k cap |
| slab: tier-1 objects plus page padding | 00's slab table | `kTierSlabReserve`; `ECO_RUN_CODE_SLAB_MB` |
| small machines: tier threads compete with the mutator, thread 0, S and the GC markers | 01/09 4-CPU rows | the effective-k rule; `kTierMinCpus` per D15 |
| a future toolchain builds the static musl libunwind without threads (today's is verified locked, D14) | 03's `check-public-unwind` in the musl Docker check (per build, on the user's go) | the net: `Platform` from `publicUnwinderLocked()`, `tier: off (platform)`, `--optimize` gives `-O2` |
| A-opt's larger `-O0` frames overflow the 64 MiB mutator stack where `-O2` did not | 09's deepest-recursion run | reported (D18); docs "Limits" (`--tier=off` restores `-O2` frames); D18 (c) as a follow-up; the final decision record carries it |
| LLVM statics first constructed by an `-O2`-only pass after main and destroyed while a tier job runs (A.8) | 06's exit audit and its test-build atexit checker (fails if tier work is in flight when atexit handlers run), driven through every audited exit site | UNVERIFIED that it can happen (every exit path calls `finishForExit` before `std::exit`); if it does, lower one tiny unit at `kTierUpLevel` before main |
| gc-leaf stamps differ between levels | `GcLeafLedger::check` (it never refuses a second definition as such, `EcoUnitLowering.cpp:309-338`; it refuses a leaf declaration whose owner is unstamped) | stamps come from the MLIR pipeline (CGEN_072) and are level-independent for the default producer; 02's tests compare the tier-0 and tier-1 reports. **Exception:** under `ECO_GCFREE_MLIR=0` the LLVM fixpoint runs per partition after the `$cap` prepass, where import copies are definitions (CGEN_072), so stamps may depend on the facts: `publishHot` commits a tier report only after the ledger's check passes, and a refusal abandons that tier-up (no new off reason) |
| tuning on the compiler overstates the gain | 09's evaluation below 00/01 | the dev/eval rule of Part 5 |
| which units tier depends on timing | outputs differ | outputs must not depend on tiering (mixed execution is correct at every instant, A.5); the `tier-half` leg fixes the set |
| Lazy loop entries (11): an entry object lowered with the unit's members as import copies is a new shape for the backend (capacity hoisting, leaf ledger) | 11's E4 tool gate over Bench and the compiler | fallback: members as declarations |
| Start-up cache (12): an input missing from the program key hands a run a wrong prepared set | 12's key-coverage test and `check-run-cache-env` rule 5; the set id binds every item to one stored module | a bad item is a miss, never used |

---

## Part 7: hand-off

Per sub-plan: the file, its scope, and the code and texts its author must read (in addition to
this index, `design_docs/invariants.csv`, `THEORY.md` and `CLAUDE.md`).

| step | file | scope | must read |
|---|---|---|---|
| 00 | `plans/eco-run-tiering-00-remeasure.md` | Re-measure 14's rules on today's engine with the honest tier-1 code (D13 (a) and (b) runs, scratch binary with base facts), the facts' cost, hot time by ops / init / pinned units, k variants, `-O1`; fix the bars; stop if NO-GO | `benchmarks/eco-run-r14.py`, `benchmarks/eco-run-r14-selftest.py`; plan 14 Design 2-7, decision record, As built, A.4; `benchmarks/spec-predict-loop.md` sections 2-5 and its `spec-predict-peak.sh`; `EcoLazyEngine.cpp:266-267, 785-815`; `EcoSplit.cpp:70-105, 945-952`; `EcoSplit.h:156-180`; `EcoBackend.cpp:5229-5232` |
| 01 | `plans/eco-run-tiering-01-prototype.md` | Patch prototype on the self-build: arms P1-P8 (correctness; threads a / b' / b; placement fresh / packed-at-pause; layout cost on Bench; sampler cost) plus a 4-CPU row; decides D2, D3, k | `EcoLazyEngine.{h,cpp}` (`create`, `produce`, `linkAndPublish`, `resolve`, `MutatorParked`), `EcoUnitScheduler.{h,cpp}` (`threadMain`, `takeItem`, `runSpeculative`, quiet window), `CodeSlab.{h,cpp}`, `EcoJITLink.{h,cpp}` (`SlabLayout`), `EcoJIT.cpp:180-230, 560-600, 722-830`, `EcoStubBlock.h`, `EcoSplit.cpp:945-952`; plan 14 A.5-A.7, A.13; `spec-predict-loop.md` (protocol, snapshots) |
| 02 | `plans/eco-run-tiering-02-hot-objects.md` | `EcoTiering.h` with `kTierUpLevel`; body prefix, `eco-hot-` name, ABI stability check, tier-1 extraction with `kTierUpLevel` facts, init-section refusal, key guards, dump option; tier-0 and AOT objects identical | `EcoBackend.{h,cpp}` (`renameLazyUnitBodies` :940-995, partition worker, `LazyUnitNames`), `EcoUnitLowering.{h,cpp}` (whole), `EcoObjectLowering.h`, `EcoSplit.{h,cpp}` (`buildSplitFacts`, `splitFactsParamsForLevel`, `cloneUnitModule`, `buildUnitModuleFor`), `EcoUnitPlan.h`, `EcoUnitLoweringKey.cpp`, `EcoNativeLowerCheck.cpp`; CGEN_072, 103, 106 |
| 03 | `plans/eco-run-tiering-03-concurrent-publication.md` | Placement per D2 (FreshPages in `CodeSlab` for both linkers; packed-at-pause if chosen), `publishHot`, `addPublishHook`, `StubBlock::redirect`, `EcoSlot.h`, `CoreSync` + `LazyEngineOptions::coreSync`, `HotPublication`, `kTierSlabReserve`, `check-public-unwind`, `jit-tier-tsan` | `CodeSlab.{h,cpp}`, `EcoJIT.{h,cpp}` (`linkObject`, `publishLinked`, the RuntimeDyld memory manager, FDE registration :142-174), `EcoJITLink.{h,cpp}` (memory manager :180-230, EH registration :440-460), `EcoStubBlock.{h,cpp}`, `EcoLazyEngine.cpp:1108-1260`, `JitCodeMap.{h,cpp}`, `cmake/EcoPrivateUnwind.cmake` and the public libunwind build config, `test/jit-codemap-tsan/`, `test/CMakeLists.txt:670-690`, `runtime/src/allocator/StackMap.hpp` (read only); HEAP_100-102 |
| 04 | `plans/eco-run-tiering-04-mutator-signals.md` | Reserved signal and its API (`SignalReserve.{hpp,cpp}`), SignalService refusal, exec/spawn reset, `EINTR` and short-transfer audit of mutator-reachable blocking calls (all kernel folders, libcurl, OpenSSL), 10 kHz stress leg | `system-kernel/src/eco-system/Core/SignalService.{hpp,cpp}`, `system-kernel/src/eco-system/HttpStream/HttpTransfer.cpp`, `runtime/src/jit/EcoRun.cmake:110-118` and `test/CMakeLists.txt:426-431, 480` (standalone `Spawn.cpp` builds), `runtime/src/jit/EcoRunCacheEnv.def`, `Core/IoReactor`, `WaitService`, `FdChannel`, `runtime/src/platform/{PlatformRuntime,HttpService,WaitService,TimerService,Scheduler,Spawn}.cpp`, `system-kernel/src/eco-system/Tls/TlsTransport.cpp`, every C/C++ file of `elm-kernel`, `system-kernel`, `eco-kernel`, `elm-explorations-kernel`, `experimental-kernel` with blocking calls, `ProgramStart.cpp`, `JitCrashReport.cpp` (signals); SYS_001, SYS_003, SYS_004 |
| 05 | `plans/eco-run-tiering-05-hot-sampler.md` | `HotSampler` (overrun-weighted, no libunwind in the handler, stop order), `UnitCodeIndex` on the publication hook, monitor thread, `--tier` / `ECO_RUN_TIER` / `ECO_RUN_TIER_HOT_MS`, `applyLoadFlags --tier=`, `hot.csv`; samples only | `EcoRunDriver.{h,cpp}` (parse :490-560, usage, `beforeMain`, report rows :340-370), `EcoProgramLoader.cpp:105-135`, `EcoRunner.cpp:95-115`, `ecoc.cpp:400-425`, `EcoSpeculation.{h,cpp}`, `EcoLazyEngine.cpp` (`markMainStarted`, `finishForExit`, unit log), 03's `publishHot` and hook, `EcoRunCacheEnv.def`, `test/scripts/check-run-cache-env.py`, 04's reservation API |
| 06 | `plans/eco-run-tiering-06-tier-scheduler.md` | Tiering end to end, off by default: states, queue and thread rule, budgets, tier facts build, tier job without cache, failures (Part 3.4), exit and its bound, exit tests with the atexit checker, unit log and report, off reasons incl. `census`, test build with sync/drain/select, "tier-1 code ran" check per program; tier threads lower, thread 0 links (R-A) | `EcoUnitScheduler.{h,cpp}` (whole), `EcoLazyEngine.{h,cpp}` (`lowerUnit`, `publishUnit`, `produce`, `cacheLookup` :480-500, `finishForExit`, `absorbSpeculativeFatal` :1320-1345), `EcoUnitLowering.cpp:30-45, 236-256`, `EcoProgramLoader.{h,cpp}`, `EcoRunner.cpp`, `RuntimeExports.cpp` exit hook, `EcoRun.cmake:100-120`, `test/jit-scheduler-tsan/`, `test/jit/JitSpeculationTest.cpp`, `codegen/CMakeLists.txt:519-533` (`obj.EcoRunner`'s `PRIVATE` definitions), `EcoSplit.cpp` (`computeSplitFacts`, `forEachChunk` call sites), 03's HEAP_102 text as landed; HEAP_102, HEAP_103, HEAP_105, SYS_009, CGEN_107 |
| 6.5 | `plans/eco-run-tiering-06x5-counting-detector.md` | Phase 6.5 (counting detector; U4): entry counters as a second detector behind `ECO_RUN_TIER_TEST_DETECT`, the sampler kept; the same rows under each detector; the comparison record. Its "Requires of 05/06" list goes to the implementers of 05 and 06; what they land without, 6.5 does itself | 05's and 06's step reports and code as built (`EcoHotSampler.{h,cpp}`, `EcoTiering.{h,cpp}`, `EcoUnitScheduler.{h,cpp}`, `EcoTierTesting.h`); `EcoBackend.cpp` (`renameLazyUnitBodies`, `applyLazyCallForms`, the partition worker's tail), `EcoUnitLowering.{h,cpp}`, `EcoObjectLowering.h`, `EcoUnitLoweringKey.cpp`, `EcoLazyEngine.cpp` (`request`, `start`, `linkAndPublish`'s external-name check, `publishHot`), `CodeSlab.{h,cpp}`, `EcoStubBlock.cpp` (`create`), `test/jit/JitTierTest.cpp` (the probe fixture); 00's hot lists; 09 Design 1 (the split rule) and Design 5; CGEN_106, CGEN_107, HEAP_105, JITC_001-002 |
| 07 | `plans/eco-run-tiering-07-cache.md` | `CachedKind::HotUnit`, tier-1 module digest and request key, lookup in tier jobs after hot only, store after `publishHot`, prefix-aware pre-link check | `EcoRunCache.{h,cpp}`, `EcoUnitCache.h`, `EcoUnitDigest.cpp`, `EcoUnitLoweringKey.cpp`, `EcoLazyEngine.cpp:430-500` (`cacheLookup`, `produce`, pre-link check :449), plan 13; JITC_001-003 |
| 08 | `plans/eco-run-tiering-08-tooling.md` | Perf map, jitdump, gdb, crash-report code map for tier-1 objects with raw names; crash in tier-1 and in tier-0 after redirect; profiling docs | `JitTooling.cpp`, `JitCodeMap.{h,cpp}`, `JitCrashReport.cpp`, `JitDebugRegistration.cpp`, `test/eco-run/run-eco-run-tests.sh:800-860`, plan 15, 05's `resolveTierPolicy` and `EcoProgramLoader.cpp` as landed (this step adds `ignoreTracer` / `tierIgnoreTracer`), 06's `EcoTierTesting.h`; SYS_011; `docs/eco-run.md` (Profiling, Crash reports) |
| 8.5 | `plans/eco-run-tiering-08x5-loop-swapping.md` | Phase 8.5 (loop swapping; U5): swap sites in tier-0 code and loop entries in tier-1 objects behind `ECO_RUN_TIER_TEST_SWAP`, under every detector; the census of loops; the rows with and without swapping and with the check alone; the decision record. Its "Requires of 07/08" list goes to the implementers of 07 and 08; what they land without, 8.5 does itself | 07's and 08's step reports and code as built; `compiler/src/Compiler/GenerateMlir/TailRec.elm`, `Lambdas.elm` (how loops are made; read only); `Passes/EcoListCursor.cpp`, `EcoListTemplate.cpp`, `EcoSpanTemplate.cpp`, `EcoTailConversions.cpp` (what they do to a loop's state; read only); `EcoUnitLowering.{h,cpp}` (`lowerUnitModule`, `hotObjectRefusal`, `memberAbiSignature`, the gc-leaf ledger), `EcoBackend.cpp` (`addUnitCounters`, `checkStampedBodies`, the partition worker's tail), `EcoUnitLoweringKey.cpp`, `EcoUnitDigest.cpp` (the facts), `EcoLazyEngine.cpp` (`start`, `linkAndPublish`, `publishHot`), `EcoUnitCounters.{h,cpp}`, `EcoTierTesting.h`; `test/tla/README.md` and the allocator's handshake (read only); phase 6.5's report and harness; HEAP_007, HEAP_101, HEAP_105, CGEN_106-108, REP_LLVM_001-002 |
| 09 | `plans/eco-run-tiering-09-tuning.md` | Tune theta, sample period, k rule, ops cap on Bench/Hello; one frozen evaluation on the compiler (both modes, dev-mode MLIR exception); 4-CPU rows; `-O0` deep-recursion check; RSS; A-opt and A-dev verdicts as evidence for the final decision record | `benchmarks/spec-predict-loop.md` and `benchmarks/spec-predict-*.{sh,py}` (their hard-coded inputs and flags need the environment overrides of 09 Design 3: `spec-predict-common.sh:11-13`, `spec-predict-peak.sh:23`, `spec-predict-probe.sh:37`, `spec-predict-selfbuild.sh:34`, `spec-predict-startup.py:30, 254-255, 368`), `benchmarks/eco-run-tiering-proto/proto-run.py`, plan 14's method, `EcoTiering.h`, `examples/benchmarks/run.mjs`, the E2E programs with the deepest recursion, 00's and 01's decision records |
| 10 | `plans/eco-run-tiering-10-switch-on.md` | Defaults per D4, `Options::optimize`, `chooseRunLevel`, `tierPreflight` and `--optimize --tier=off`, `eco run` argv (level code `-2`), parity legs `tier-all` / `tier-half` in sync mode with "tier-1 code ran" (`--require-hot`), `tier-drain`, `tier-default`, CAF and rtdyld legs, SYS_010, docs, full gate and bootstrap on the user's go, the final decision record (Part 5) for the user's keep-or-drop | `EcoRunDriver.{h,cpp}` (`--optimize` :495-510), `runtime/src/platform/EcoRunLaunch.hpp:155-190`, `runtime/src/codegen/EcoRunLaunch.cpp`, `eco-kernel/src/eco-kernel/NativeDriverExports.cpp:34-40` (read only: it passes the integer through, pinned by `kernel-license-files.csv`), `compiler/src/Terminal/Make.elm` (`handleRunOutput`, `runLevel`), `compiler/src/Builder/Eco/Config.elm:286`, `test/aot_e2e_main.cpp:1470-1490`, plan 10 (parity runner, legs, `--eco-run-flag`), `docs/eco-run.md`, `docs/options.md`, `design_docs/theory/backend/native-drivers.md`, `plans/eco-run-jit.md` 3.2 and 3.5; only if the user ruled D5 = `-O1` or D18 (c): `EcoUnitLowering.h` (`hotUnitRequestFor`), `EcoProgramLoader.h`, and the program thread's stack reservation |

---

## Part 8: history

- 2026-12-18: outline (phases T0-T7, decisions D1-D4) rewritten as this index: eleven steps, the
  contract, D1-D12. Corrections to the outline: the "2.16 x / 8.3 x" evidence row has no source
  (UNVERIFIED, replaced by 2.07 and 2.21); 14's figures are perf-run walls; 14's session used
  `plan`, today's default is `refs` with the 2026-12-18 depth rule; the idle compile threads and
  the packed slab's page sharing were found in the code.
- 2026-12-18, review round (15 findings, all verified in the code): D13 added (split facts are
  built once at the base level, so tier-1 units would lack lazy `-O2`'s import copies; step 00
  measures both options; contract, CGEN_107 and bars follow); 14's held-back result restated
  (the `-O0` timeline keeps both GOs) and D3 (b') added; D2 (a') added with the 20 % layout
  evidence, both D2 and D3 provisional on 01's new arms; the linker-fatal edge of the state
  machine is 125, never absorbed; owners and merge order fixed (02 creates `EcoTiering.h`,
  `LazyEngineOptions::coreSync`, the reserved-signal API, one publication hook, 05 after 03);
  forced legs with drain, `markMainStarted` queueing and `Hot` > 0; HEAP_102/103 amendments
  spelled out; the public-libunwind risk corrected; sampler granularity, overruns, stop order,
  short transfers, `eco-kernel`, `elm-explorations-kernel`, libcurl and OpenSSL added;
  `Options::optimize` and `--optimize --tier=off`; `applyLoadFlags`; tier jobs bypass the cache
  until 07; `jit-tier-tsan`; 4-CPU rows; the init unit made eligible; RSS 10.09 GiB; raw crash
  names; ledger row, census off reason, missing-body abandonment, front-matter and field-count
  rules, the dev-mode measurement exception.
- 2026-12-18, reconciliation with the eleven sub-plans: every sub-plan's "Index issues" was checked
  in the code and ruled on, and every "Open question for the master" answered or turned into a
  user decision (Part 9). The index now owns the names the sub-plans introduced (3.1), the
  `FreshPages` mechanism of 03, the signal API of 04, 05's ownership of the policy resolution and
  option fields, 06's test-build shape, 07's no-retry rule, 08's crash mark and 10's pre-flight,
  `Make.elm` level code and `--require-hot`; SYS_010 and HEAP_101 joined the amendment list;
  D14 (static musl libunwind) and D15 (small machines) added.
- 2026-12-18, two user rulings (Part 9, "User rulings"): U1 rules D4 (`--optimize` tiers if 09's
  A-opt bars pass; dev mode stays off by default; A-dev rows become information); U2 resolves D14
  (the static musl libunwind takes its FDE-cache lock: source, recipe and rc1 archive; the
  `platform` fallback stays as the net).
- 2026-12-18, user ruling U3 (Part 9): no measurement result stops or skips a step; steps 00-10
  are all implemented; verdicts and bars are recorded for a final keep-or-drop decision by the user
  after step 10 (Part 5, "Final decision"); step 10 switches `--optimize` whatever 09's bars say
  (U1 amended); correctness stops are unchanged.
- 2026-12-19, user ruling U4 (Part 9): counting is explored as a second detector. Phase 6.5
  (`eco-run-tiering-06x5-counting-detector.md`) is added between 06 and 07: Part 2 row and merge
  order, D1's note, CGEN_108 reserved (3.7), the hand-off row, 07 lands after 6.5. No default
  changes; step 10 ships sampling unless the user rules otherwise on 6.5's record.
- 2026-12-19, user ruling U5 (Part 9): hot loop swapping (on-stack replacement) is explored.
  Phase 8.5 (`eco-run-tiering-08x5-loop-swapping.md`) is added between 08 and 09: Part 2 row and
  merge order, the notes on Part 1's "no OSR", CGEN_109 and HEAP_107 reserved (3.7), the risk row,
  the hand-off row, 09 depends on 8.5. Sampling, counting and both are carried to step 10 with no
  detector choice before then. No default changes.
- 2026-12-19, step 09 built: 3.1's constants table carries the frozen values (`kTierMaxUnitOps`
  8192, `kTierHotCalls` 102,400, k 2) and a row for `kTierHotCalls`; the bars' PASS / FAIL on 12
  and 4 CPUs are in 09's decision record (all pass where run except bar 4's json-long part, 1.057 x
  against 1.05 x). The cap no longer follows D7's maximum rule.
- 2026-12-20, step 10 built: `eco-run --optimize` starts at `-O0` and tiers, and is `-O2`
  throughout when tiering is off for any reason (`chooseRunLevel`; `kDefaultTierPolicy` stays
  `Off`); `eco run --optimize` passes `--optimize` (level code -2); dev mode does not tier unless
  `--tier=on` (the coordinator's reading of the user's "with tiering lets start with --optimize
  enabling tiering"). The detector is count-loops (U6); a default run tiers under a debugger; loop
  swapping stays off behind its test switch; no threshold option. Part 5 carries the bars' results
  and names the decision record.
- 2026-12-20, user ruling U8 (Part 9), built the same day: tiering is kept and dev mode tiers by
  default too. An `eco-run` with no `-O<n>` is in one of two modes (dev, or optimized with
  `--optimize`), both start at `-O0` and tier to `-O2`; with tiering off dev mode is `-O0`
  throughout and optimized mode `-O2` throughout; `eco run` in dev mode hands over no level option
  (level code -1). Measurements and tests: plan 10, "As built", the U8 addendum.

- 2026-12-20, user ruling U9: loop swapping stays behind its test switch; step 11 (lazy loop entries)
  planned in `plans/eco-run-tiering-11-lazy-loop-entries.md`.
- 2026-12-20, user ruling U10: step 12 (lazy and cached start-up) planned in
  `plans/eco-run-tiering-12-lazy-cached-startup.md`; U11 reshaped it (start-up time only, the Hello
  build as the one benchmark, other benchmarks at the end) and scheduled it after step 11; U12 kept
  the external-name check, moved to a background thread.
- 2026-12-20, user ruling U13: lazy loop swapping (step 11, measured worth it) ships on in every
  tiered run of eco-run; `ECO_RUN_TIER_SWAP=off|lazy` (keyed) turns it off; eager stays behind
  `ECO_RUN_TIER_TEST_SWAP`. Built as step 11b (plan 11, As built, the U13 addendum).

---

## Part 9: rulings (2026-12-18)

Each ruling names the sub-plan items it settles (`NN Ik` = Index issue k of sub-plan NN, `NN Qk`
= its open question k, `NN CC` = its "Contract changes") and was checked in the code where it rests
on a fact. The index text above already reflects every ruling; the sub-plans were updated to match.

### Index issues and conflicts between plans

| id | settles | ruling | reason (code) |
|---|---|---|---|
| R1 | 05 I1, I2; 06 I3; 10 I5 | **05** creates `TierOff` (all reasons: nine at the ruling, eleven since R-J's `Default` and D16's `Debugger`), `resolveTierPolicy`, `tierOffName`, `resolveTierHotNs`, `LoadOptions`/`LazyEngineOptions::{tier, tierHotNs}`, `LinkedProgram::{tier, tierOff}`; 06 adds the `Level`, `OneThread`, `CoreSync`, `Census` checks, `tierSelect`, `tierDrainLimit`, `LinkedProgram::tierThreads`, `RunResult` fields. `Default` undecided by `ECO_RUN_TIER` resolves as `Off` in `resolveTierPolicy`; only the eco-run driver maps it to `kDefaultTierPolicy` (05 writes the mapping, 10 adds `--optimize`) | 05 lands first and must already store `--tier=` (`applyLoadFlags`, `EcoProgramLoader.cpp:109-135`) and pass the policy to `LazyEngine::create` (the `events.csv` first line is written in `start`); a plan places requirements only on later steps. `EcoRunner` and `ecoc` share the loader, so a mapping there would switch the JIT suite on in step 10 |
| R2 | 04 I1, I2; 05 I7 | the API lives in the new `runtime/src/platform/SignalReserve.{hpp,cpp}`, included by `PlatformRuntime.hpp`; 04 owns `eco::platform::kSampleSignal` = 61; 05 adds the alias `eco::jit::kTierSampleSignal` (05 always lands after 02, 04 may not) | `Spawn.cpp` must reset reserved signals and is compiled without `PlatformRuntime.cpp` (`EcoRun.cmake:115-117`, `test/CMakeLists.txt:426-431, 480`, verified) |
| R3 | 03 I1, CC1, Q1; 01 I5; 08 I1 | `FreshPages` is one mechanism for both linkers: `prepareLink(bytes, FreshPages)` first sets `low_ = roundUp(low_, page)`; JITLink keeps its packed memory manager; `SlabLayout` stays per engine. 01's prototype uses the same mechanism (no per-allocation JITLink layout). jitdump and gdb plugins see tier-1 links unchanged (same object layer) | `prepareLink` opens the window at the page holding the code end under either linker (`CodeSlab.cpp:171`, verified) and `endLink` re-protects every page from it to the code end read-execute (`:190-206`), which would cover the data segments that `SlabLayout::Pages` places in the low region (`EcoJITLink.cpp:195-211`); RuntimeDyld needs a `CodeSlab` placement anyway |
| R4 | 03 I8; 05 I4; 06 I4 | `addPublishHook` (before `start()` only; reached by callers through `LazyEngineOptions`/`LoadOptions::publishHooks`, R-D, B1); the hook is called once per code-unit object with the lowest start and highest end of its code ranges; only 05 registers | links are serialised and code is bump-allocated, so one object's code ranges are contiguous up to alignment (`CodeSlab::allocateCode`, verified); `UnitCodeIndex` counts overlaps anyway. 06's state lives in the scheduler and its log rows need body addresses the hook does not carry |
| R5 | 03 I3, CC3; 06 (UNVERIFIED shapes); 07 Design 5 | `publishHot(unit, lowered, placement = FreshPages)` (`Packed` only under D2 (a') from a demand pause); it enforces `kTierSlabReserve` (refusal prefix `kTierSlabReserveRefusal`, added by 07 to 03's text), commits the gc-leaf report only after the ledger check, writes no unit-log rows (06 adds the `code.csv` / `objects.csv` rows inside it) | 03's design; a later step may change code an earlier one created |
| R6 | 03 vs 06 (`hot_`) | 03 keeps `hot_` (per-unit "tier 1 published" flag); 06's per-unit lowered object is `tierLowered_` | 03 lands first |
| R7 | 03 vs 06 (`JitTierTest.cpp`) | 03 creates `test/jit/JitTierTest.cpp` (suite `JitTier`); 06 extends it | 03 lands first |
| R8 | 02 I2, I3; 07 I3 | `eco::hotObjectRefusal` (owner 02) in 3.1; on a `HotUnit` hit 07 runs it in the pre-link check and sets `abiStable = true` | `encodeUnitFacts` does not carry `abiStable` (`EcoUnitDigest.cpp:130-143`), so a decoded entry would fail closed; only stable objects are stored |
| R9 | 06 I10; 07 I6 | 06.1 adds `LowerReason::TierUp` and its `whyName` case, spelled `tier`; 07 checks it | `whyName` is a `switch` with no default (`EcoRunCache.cpp:101-109`, verified) |
| R10 | 07 I1, I2, I4, I5, I7 | no retry of a failed cached tier publish (3.4); a hit still pays stage 1 and the facts (3.2); tier jobs record no cache rows; the last-run record gains `hot` lines; the `tier` row's `cache` is the tier job's own | tier 0 relinks only after `LinkLeftNoTrace` (`EcoLazyEngine.cpp:709-745`), which `publishHot` never reports; the last-run record refuses unknown kinds (`EcoRunCache.cpp:1249`) |
| R11 | 07 I8 | row 07's "done means": engine test `JitTierCache/*` is the proof; the E2E cases are best-effort | stores race exit (JITC_003); `run_cache_test.py` retired such cases |
| R12 | 06 I1 | tier threads renice only when S >= 1 | a raised nice cannot be lowered unprivileged (`EcoSpeculation.h:102-106`, verified), and with S = 0 tier threads also serve first calls |
| R13 | 06 I2 | the engine stays macro-free with plain option fields; `ECO_RUN_TIER_TESTING` is defined on the test hosts only (`eco-run-tiertest`'s driver library, `obj.EcoRunner`, `ecoc`) | `EcoProgramLoader` has 14 sources and `test` whole-archives `EcoRunner`; precedent `LoadOptions::dataSliceGlobals`; neither `ecoc` nor `EcoRunner` is installed (only `eco` and `eco-run`, `compiler/CMakeLists.txt:1146-1174`, verified) |
| R14 | 06 I5 | the forced leg of `build/test/test` runs only the JIT E2E suites (`--filter`) | the JIT unit suites load with `tier = Default` and check exact counts |
| R15 | 06 I6 | `half` = every second eligible unit in id order, starting with the first | "even id" can give `Hot` = 0 on a small program and fail 10's `tier-half` leg |
| R16 | 06 I7, Q4 | a facts failure moves every `Queued` unit to `Abandoned` (new edge) and prints `tier: stopped (tier split facts: <reason>)` once | a unit left `Queued` would wait for ever and make the drain wait its full limit |
| R17 | 06 I8, CC | `TierOptions` lists 06's members; 06's signatures are authoritative | Part 3's preamble |
| R18 | 02 I5; 06 I9 | every name in `EcoTiering.h` is in `eco::jit::`; the header stays free of LLVM and MLIR includes, so `TierPolicy` stays there | the scheduler must stay LLVM-free (`test/jit-scheduler-tsan/CMakeLists.txt:17`); 02 creates the header with no includes |
| R19 | 06 I11, I12 | 06 exports `eco::callCensusEnabled()`; 06.1 ships 00's proposed `kTierMaxUnitOps` | the function is in an anonymous namespace (`EcoBackend.cpp:103-1000`, verified) |
| R20 | 01 I2, I4, Q2 | D2 (a') links happen after the pause's own publication and **before the unit is marked `Published`**; `kTierPackWaitMs` (100 ms provisional) and `kTierLinksPerPause` are **06's** (09 freezes) | the mutator leaves its parked scope as soon as the state changes (`EcoUnitScheduler.cpp:375, 564`; `EcoLazyEngine.cpp:1254-1257`, verified). 01 proposed owner 03, but 03 provides only the mechanism (the placement argument); when to wait for a pause is the tier queue's policy, which is 06's |
| R21 | 03 I5, I6, I7, Q2; 02 Q5 | HEAP_102 gains the FDE-cache lock exception; HEAP_101 drops "crash reports" and states the lock; HEAP_105's order is 03's (link with unwind, coherence and stack-map section in any order, listeners, ledger commit, body addresses, hooks, membarrier, stores); 03 also amends CGEN_106's slot sentence. The bounded wait is accepted | unwind registration and coherence happen inside the link (`EcoJITLink.cpp:78-91`; `EcoJIT.cpp:215-246` before `addSection` at `:856`); `JitCrashReport.cpp` calls no libunwind function (verified). The writer holds the lock for one insertion, never waits for the mutator and holds no GC lock, so the mutator's wait is bounded; the alternative (register only while parked) needs (a')-style scheduling for every tier link |
| R22 | 03 I2 | Part 1 states the glibc evidence and the check-mode walk | `unw_step` at `StackUnwind.cpp:440` (verified); rwlock symbols per 03 |
| R23 | 03 I4, I9 | `NoMembarrier` -> `TierOff::CoreSync`; `UnwinderUnlocked` and `Platform` -> `TierOff::Platform`; no `LoadOptions::coreSync` (`publishHot` registers late) | 03's design |
| R24 | 02 I1 | D6 and D13 say "cloned identically except for function attributes (the solo stamp)" | `EcoSplit.cpp:589-591, 597-599` (verified) |
| R25 | 02 I4, Q2 | name the `ECO_GCFREE_MLIR=0` exception in Part 6; a ledger refusal abandons the tier-up; no new off reason | CGEN_072's fallback producer runs per partition with import copies as definitions |
| R26 | 02 I6, I7 | `--hot-all` and a repeatable `--hot-unit`; "real units" = pipeline fixtures in unit tests, whole programs through the tool in the gates | no real program's MLIR is checked in |
| R27 | 04 I3, I4, I5, I6 | the never-restarted list follows 04 (`FUTEX_WAIT` and `sem_timedwait` restart since 2.6.22); D8 notes Elm's three signals; 04's scope includes `EcoRunCacheEnv.def` and a top-level target; libcurl also in `HttpTransfer.cpp` | `HttpTransfer.cpp:533, 665` (verified); `SystemManager.cpp`, `TerminalManager.cpp:146` (verified). The signal(7) list is from 04's knowledge (man pages absent in the container); the audit does not depend on it |
| R28 | 05 I3, I5, I6 | `tierSamplesDropped`; `hot.csv`'s `#` line and `over_s`; no `EcoRunCacheEnv.def` line for `ECO_RUN_TIER*` | the `ECO_RUN_` prefix is run-only (`EcoRunCacheEnv.def:28`, verified) |
| R29 | 00 I1-I6; 01 I1 | facts cost timed by the scratch probe; the scratch patch is env-switched; `Tpred_plain` conversion in bars 1-2; row 00 delivers the hot lists, pinned dev MLIR and scratch binary in `/home/dev/ecorun-keep/tier00/`; the load-gate difference is recorded, not fixed | `loadProgram` calls `LazyEngine::create` outside any timed scope (`EcoProgramLoader.cpp:254-255`, verified); r14 deletes the dev MLIR (`eco-run-r14.py:571-585, 644`) and checks load once (`:530-534`, verified) |
| R30 | 10 I1-I8; 10 Q3 | SYS_010 amended by 10; `tierPreflight` (owner 10) before the level is chosen; `Terminal/Make.elm` decides and passes level code `-2`; explicit `eco run --optimize -O2` tiers (limit stated in D4); `--require-hot`; "bootstrap" defined (row 10); `plans/eco-run-jit.md` 3.2 rewritten | SYS_010's sentence (verified); `CoreSync` and timer failures appear only in `start()` / `markMainStarted`, after the level is fixed; the kernel carries one integer |
| R31 | 01 I3, I6, I7, I8 | P7 tiers synchronously inside the pause (both arms); P5 is the thread arms' placement; `proto-run.py` is a deliverable; bar 4 applies to both uses | 01's design |
| R32 | 08 I2, I3, I4 | `CrashLoweringKind` / `noteCrashReporterLowering(name, kind)` (owner 08) in 3.1 and SYS_011's row; `native-drivers.md:98` "published or redirected" is in 10's docs list; determinism by engine cases plus bounded-retry E2E (no contract change) | `JitCrashReport.cpp:500, 599, 698` mark only speculative jobs (verified) |
| R33 | 09 I1-I5 | same-binary baselines, 00 as drift check (Part 5); harness overrides in Part 7; `kTierMaxUnitOps` may be "not re-derived"; D5 measured with a scratch binary, adopted in 10 after the user's ruling; development set = Bench and Hello as guests, P_short is evaluation | the binary of 09 is 00's plus 02-08; units are capped at 1,024 ops |

### Open questions

| plan | question | ruling |
|---|---|---|
| 00 Q1 | which parameters decide | the series parameters (init eligible, pinned excluded, ops cap); 14's printed as replication |
| 00 Q2 | (a1) on 14's peak engines | yes, for continuity |
| 00 Q3 | bar 1's 5 % floor at 00 | yes, on `Tpred_plain` |
| 01 Q1 | fixed hot list instead of detection | keep; 05 measures detection, 09 everything together |
| 01 Q2 | N for P6 | `kTierPackWaitMs`, owner 06, 100 ms provisional, 09 freezes (R20) |
| 01 Q3 | bar 4 on P7's rows | accepted; 09 measures bar 4 on the real tiered Bench |
| 02 Q1 | tier-0 unit not `abiStable` | 06 prints one `--verbose` line; no failure |
| 02 Q2 | `ECO_GCFREE_MLIR=0` | commit the tier report only after the ledger check; a refusal abandons (R25) |
| 02 Q3 | base `-O1` facts | 06 reuses the base facts when `splitFactsParamsForLevel` gives equal params |
| 02 Q4 | TSan for `buildSplitFacts` against `cloneUnitModule` | no MLIR TSan target (none exists; cost unknown); concurrent clones already run today on speculative threads, and 02's test 8 plus reading settle the facts build. A write to shared state found there is a blocking finding that comes back to this index before 06 |
| 02 Q5 | CGEN_106's slot sentence | 03 amends it (R21) |
| 03 Q1 | contract change 1 | accepted (R3) |
| 03 Q2 | HEAP_102's lock exception | accepted (R21) |
| 03 Q3 | static musl without the lock | **D14 resolved** (U2): verified locked; `check-public-unwind` confirms per build; the `platform` fallback stays as the net |
| 03 Q4 | no pre-main `publishHot` | confirmed: `HOT_MS=0` queues at `markMainStarted` |
| 04 Q1 | filtered `run-jit-run-e2e` | leg (d) of `run-signal-storm`, run with Gate B2 on the user's go |
| 04 Q2 | reserve 61 always | yes in `eco-run` (guest behaviour never depends on `--tier`; Elm cannot observe it); test hosts when tiering is on |
| 04 Q3 | the two `close`-retry defects | not in this series: they run on the reactor and pool threads, which the thread-directed sampler signal never reaches, so tiering does not expose them; a follow-up of the eco/system series (reported to the user) |
| 05 Q1 | `hot.csv` state names | `cold` / `over` in 05; 06 switches to `tierStateName` values |
| 05 Q2 | monitor registered with the crash reporter | yes; 08's SYS_011 row covers it |
| 05 Q3 | reserve with tiering off | yes (04 Q2) |
| 06 Q1 | macro on `ecoc` and `EcoRunner` | acceptable: neither is installed (R13); M8 concerns shipped code |
| 06 Q2 | sampler in forced mode | yes (Part 5, "Forced legs") |
| 06 Q3 | in-backend fatal test | the scheduler fake plus the shared absorb predicate suffice; no test-only LLVM pass |
| 06 Q4 | `Queued` after a facts failure | `Abandoned` (R16) |
| 07 Q1 | retry a failed cached publish | no (R10) |
| 07 Q2 | E2E best-effort or a writer-wait variable | best-effort, engine test as proof; no new test variable |
| 08 Q1 | crash report shows the stub's target | no |
| 08 Q2 | bounded-retry E2E | accepted beside the deterministic engine cases; no new switch (the drain runs at exit, too late for a crash mid-run) |
| 09 Q1 | minimum CPU count | user decision **D15** |
| 09 Q2 | two tiered runs, one baseline | superseded by R-H (master, 2026-12-18): two tiered runs and **two** baseline runs, interleaved (B T T B), judged by 09's "inconclusive" rule (09 Design 5, review A14) |
| 09 Q3 | warm cache | out of scope for D4; information row on request |
| 10 Q1 | minimum CPU count | D15 |
| 10 Q2 | a program with no eligible unit | 06 writes `tier_eligible=<n>` in `events.csv`'s first line; `--require-hot` exempts and lists programs with 0 |
| 10 Q3 | `eco run --optimize -O2` tiers | accepted and documented (R30) |

### User rulings (2026-12-18 to 2026-12-20)

| id | settles | ruling | applied to |
|---|---|---|---|
| U1 | D4 | The user: "with tiering lets start with --optimize enabling tiering." The coordinator's reading, recorded as such: `--optimize` = D4 (a) (start `-O0`, tier to `kTierUpLevel`; `--optimize --tier=off` = every unit at `-O2`); dev mode does **not** tier by default at step 10 (`kDefaultTierPolicy` stays `Off`; `--optimize` maps `Default` to `On` by itself; `--tier=on` / `ECO_RUN_TIER=on` opt in); 09's A-opt bars stay the gate for the flip (if they fail, no flip and D4 returns to the user, (b) as the fallback); 09's A-dev rows are information for a later decision on dev mode's default. **Amended by U3:** the gate is gone; step 10 switches `--optimize` whatever 09's bars say, and (b) remains only as what "do not keep" could fall back to at the final decision | index Part 1 (A-dev), Part 2 rows 09 and 10, 3.1 (`kDefaultTierPolicy`, `--optimize`), D4, Part 5, Part 7 row 09, Left to the user; 05 Non-goals and Provides; 07 Goal; 09 Goal, Provides, run table note, Design 2 item 1, Design 8, Acceptance 6; 10 Goal, Depends on, Provides, Design 1-2, step 3a-5 and 12, Tests, Acceptance 1, docs, Gates, Open questions |
| U2 | D14; 03 Q3 | Researched at the user's request: the static musl public libunwind **is** locked. Pinned source (`libunwind/CMakeLists.txt:56-57, 318-319`; `src/RWMutex.hpp`; `src/UnwindCursor.hpp:183-257`), the musl image's recipes (`docker/llvm-alpine.Dockerfile:84`; aports `main/llvm-runtimes/APKBUILD`, master, 23.1.7 and 3.22-stable 20.1.8) and the 0.2.0-rc1 static bundle's `libunwind.a` (strong undefined rwlock symbols; musl `libc.a` defines them). Not done: no static musl binary of today's tree inspected or run. No toolchain change (D14 (a) moot); `check-public-unwind`, `ECO_PUBLIC_UNWIND_LOCKED`, `publicUnwinderLocked()` and the `UnwinderUnlocked` mapping stay as the per-build check and the net | index Part 1, D14, Part 6 risk rows, 03 Q3, Left to the user; 03 Current state 6, Design 4, Step 1, Gates, Risks, Open questions 3, UNVERIFIED; 06 Design 9; 10 Design 3, Risks |
| U3 | every performance stop rule; D12; D4 (amends U1) | The user, answering whether the 00/01 stop rules still hold: "As far as I am concerned, tiering is a GO all the way through. I want to implement this entire tiering plan, measure it, and decide if the experiment is worth keeping at the end, once all parts have been done. We have git, this is a branch, we can try stuff out and not feel uptight about it." The coordinator's reading, recorded as such: (1) no measurement result stops or skips a step; every GO / NO-GO verdict, stop rule and "does not happen if" that hangs on a performance figure becomes a recorded result carried forward (00's gate for both uses, 01's stop rules, 09's verdict as a gate on 10); steps 00-10 are all implemented, in order; (2) measurements still happen as planned and still set what they set (D12's bars, theta, k, `kTierMaxUnitOps`, D13, D2/D3, 09's frozen constants) and still choose between options; (3) step 10 switches `--optimize` per D4 whatever 09's bars say, which are reported as evidence; (4) a final keep-or-drop decision, the user's alone, on one decision record (Part 5, "Final decision"); (5) not relaxed: correctness and soundness (tests green, `publishHot`'s refusals, invariants, the per-build `check-public-unwind`, platform fallbacks, exit-125 rules, conditional correctness work such as 06.4b); a correctness blocker still stops a step; the full gate and bootstrap stay on the user's go; (6) decisions that only guarded a stop no longer block: 00 proposes, the series proceeds, the user may change it; product choices (D15-D19, the HEAP_102 exception) stay listed, proceed on their recommendations, and appear in the final decision record | index Part 2 intro and rows 00, 01, 02, 05, 09, 10; 3.1 `--optimize`; D4, D12, D13, D15, D17, D18; Part 5 (bars note, "Final decision"); Part 6 risk rows; Part 7 rows 09, 10; U1; Left to the user; 00 Goal, 4.1, 4.2, 4.9, 4.10, 4.12, decision record, Risks; 01 Goal, Depends on, Design 8-9, Steps 0, 5, 6, Risks; 02 Depends on; 05 Acceptance 4, Risks; 09 Goal, Provides, Design 2 item 1, 5, 7, 7b, 8, Risks, Acceptance, Open questions; 10 Goal, Depends on, Design 1, 3a, Acceptance, Risks, Open questions, As built |
| U4 (2026-12-19) | D1; a new phase 6.5 | Asked whether counting, as the JVM does, would be explored, the user: "Yes, I do want to explore counting. Add this as an extra plan phase at 6.5, so it comes after 6", with this outline: (1) add entry counters as a second detector behind a test switch, without removing the sampler; (2) run the same self-compile, short-run and benchmark-suite rows under each; (3) compare detection lag, wrong picks, steady-state cost of the increments, and total wall time. The coordinator's reading, recorded as such: (1) one new phase after step 06 and before step 07, `eco-run-tiering-06x5-counting-detector.md`, called "phase 6.5 (counting detector)" (not plan 06's sub-step 06.5); (2) it is an exploration: sampling (D1 (a)) stays the series' detector, 04 and 05 are built as planned, and the counting code sits behind a switch of the test hosts only; (3) under U3 no figure of it stops the series; its record is evidence for the final keep-or-drop record and for a later choice of detector; (4) the detector step 10 ships stays sampling unless the user rules otherwise after seeing the comparison; (5) a ruling for counting would be a new plan before step 10, not part of 6.5 | index Part 2 (row 6.5, row 07's "depends on", merge order), D1, 3.7 (CGEN_108), Part 7, Part 8; one-line pointers in 07 (Design 3), 09 (Depends on) and 10 (As built); the new plan |
| U5 (2026-12-19) | a new phase 8.5; the detector choice | After phase 6.5's report the user asked for hot loop swapping (on-stack replacement): "Yes, write the phase 8.5 plan". The user also said that no detector choice is needed before step 10: sampling, counting and both (a combined "either detector" mode) are carried through 07 to 09, and step 10 offers sampling, counting or both. The coordinator's reading, recorded as such: (1) one new phase after step 08 and before step 09, `eco-run-tiering-08x5-loop-swapping.md`, called "phase 8.5 (loop swapping)", so that 09's rows and the final keep-or-drop record include it; (2) it is an exploration behind a switch of the test hosts only (`ECO_RUN_TIER_TEST_SWAP`), built to work under every detector; (3) under U3 no figure of it stops the series; (4) step 10 ships without loop swapping unless the user rules otherwise on its record, and a ruling to ship it is a new plan before step 10; (5) Part 1's "no on-stack replacement" and the non-goal "OSR" now describe what ships, not what is explored; (6) no detector is chosen or removed before step 10 | index front matter, Part 1 (Goal, Non-goals), Part 2 (row 8.5, row 09's "depends on", merge order), 3.7 (CGEN_109, HEAP_107), Part 6 (risk row), Part 7, Part 8, Left to the user; the new plan |
| U6 (2026-12-19) | the detector; phase 6.5's decision record | The user chose counting with loops (`count-loops`) as the detector going forward: "My view is that 'counting + loops' is the right solution to go forward with, even though many short calls disagrees, its the longer runs that matter." Sampling is re-explored "right at the very end of this JIT tiering plan phase" (step 10's decision round). From step 07 on, tiered builds and measurements use `count-loops`; the sampler and the combined modes stay in the tree behind the test switch. This supersedes "sampling ships unless the user rules otherwise" (U4) and narrows U5's "no detector choice before step 10". |
| U7 (2026-12-19) | testing and measurement in steps 07 to 10 | The user asked for testing to be trimmed: "Less iterations, I think, trim it down, do it faster." From step 07 on a step takes one timed run per arm on the optimized self-compile, one Bench pass and one Hello build, and runs its targeted suites plus one tiered leg; the multi-pass protocol and the full leg matrix run once, at step 10. |
| U8 (2026-12-20) | D4 (supersedes U1's reading of dev mode); the decision record's decisions 1 and 5 | After the decision record and the end-of-series gates, the user: "Since tiering is a win on wall time and performance, lets change what --optimize does. For `eco run` --optimize mode means to run the same front-end optimizations that `eco make` does, LSS and so on, and to run tiered JIT. And `eco run` without optimize, so dev mode, means to run the same dev mode level that `eco make` does, but also with tiered JIT." So: tiering is kept (decision 1), and both modes tier by default (decision 5): start at `-O0`, hot units to `-O2`, count-loops. `--optimize` selects only the front-end mode. With tiering off for any reason dev mode is `-O0` throughout and optimized mode `-O2` throughout; an explicit `-O<n>` still never tiers by itself. Built 2026-12-20: `eco::run::Options::levelGiven`, `chooseRunLevel` treats a run with no `-O<n>` as a mode, `Terminal.Make.runLevel` sends level code `-1` (no level option) for a dev-mode or debug-mode build at the mode's default level; `kDefaultTierPolicy` stays `Off` and now covers only a run at an explicit level and the other hosts | index 3.1 (`kDefaultTierPolicy`, `--optimize`) and D4 read with this row; 10 "As built" addendum; the decision record, section 7; SYS_010, HEAP_106, CGEN_108, JIT_PARITY_001; `docs/eco-run.md`, `docs/options.md`, `design_docs/theory/backend/native-drivers.md` |
| U9 (2026-12-20) | loop swapping (phase 8.5's open decision; decision record section 7) | After the loop-swapping figures, the user: "Lets keep loop swapping behind a switch for now. Add a new step to the plan, 11, for the implementation of lazy entries, and then measure with lazy swapping on vs off, and compare. Write the plan, then implement it." The coordinator's reading, recorded as such: (1) eager loop swapping stays in the tree behind `ECO_RUN_TIER_TEST_SWAP`, off, unchanged; (2) a new step 11, `eco-run-tiering-11-lazy-loop-entries.md`, builds lazy entries behind the same switch (values `lazy`, `lazy-check`, `lazy-only`) and measures lazy against off, with eager and the lazy check alone as reference arms; (3) under U3 no figure stops the step; (4) nothing ships and no default changes; keeping or dropping either form, and shipping, are later rulings on step 11's record | index front matter, Part 2 (row 11, merge order), 3.7 (CGEN_110, HEAP_108), Part 6 (risk row), Part 8; the new plan |
| U10 (2026-12-20) | a new step 12 | The user: "Now write a new step 12 for the plan - lazy and cached JIT start up." The coordinator's reading, recorded as such: (1) step 12 is planned in `plans/eco-run-tiering-12-lazy-cached-startup.md`, plan only until the user says to build it; (2) it covers making start-up work lazy where that keeps M33i (data eager) and M32 (1) (pipeline up front), and caching the prepared set across runs; (3) a per-unit pipeline would reverse M32 (1) and is left to a later step on the user's word; (4) caching prepared data is not cross-run hotness prediction (the non-goal stands). | index Part 2 (row 12, merge order), 3.7 (reserved ids), Part 9; the new plan |
| U11 (2026-12-20) | step 12 reshaped and scheduled | The user: "The purpose of this plan is to reduce start up time. Use 1 benchmark ONLY throughout the development of the plan, which is the optimized compiler .mlir being run building Hello.elm. Aim to reduce the start up time down as much as possible. We will run other benchmarks only at the very end of this plan. Order the plan in implementation order, but with items more likely to deliver time saving nearer to the top of the plan, where possible, given the implementation dependencies on other parts of the plan. Note in the plan that while implementing it, a short report should be given on the outcome of each lazy or caching technique tried, immediately after it is measured. Perform an adversarial review of this plan and correct any errors you find. Schedule this plan for implementation once 11 completes." The coordinator's reading, recorded as such: (1) the goal is the Hello build's time to `main` and its total wall (start-up plus the lazy pauses that start-up work can remove), as low as correctness allows; byte-identical objects and cache safety stay gates; (2) the one benchmark is step 10's W3 (`keep/tier00/compiler.mlir`, `eco-run --optimize`, `src/Hello.elm` of `examples/system`), arms cold, fill and warm, one run per arm with the quiet gate (R-B16/R-B17); the self-compile, Bench jit-core and `eco run` move to one final round with the Hello build; (3) sub-steps reordered: S0, data unit, program cache, manifest, lazy symbols, background module load, lazy facts, tier facts, external-name check; (4) the 0.3 s go/no-go thresholds are dropped except where an item adds risk for little gain (lazy announce, lazy facts, background load (0.3 s, was 0.5 s), the external-name check); (5) a report per technique to `/tmp/ecorun/tier-build/reports/step12-<substep>.md`, sent to the coordinator before the next technique starts; (6) the plan was revised by one agent and is then reviewed adversarially by a fresh agent that corrects it; (7) step 12 is built after step 11 lands (merge order `10 -> 11 -> 12`); (8) the per-unit pipeline stays out (B5 findings only; it reverses M32 (1)). | index Part 2 (row 12, merge order), Part 9; this plan |
| U12 (2026-12-20) | the external-name check kept, background form added | The user: "Yes, keep the check and add the background-thread form". The coordinator's reading, recorded as such: (1) the up-front external-name check (`EcoProgramLoader.cpp` `loadProgram`: `expectExternalNames(externalDeclarationNames(*module))`) is kept: a run still fails before `main` naming every missing symbol, with `LoweringStage::Symbols` and today's message; dropping it is no longer an option and Open decision 5 is closed; (2) S10 (B4) becomes its background-thread form: the whole-module walk and the table check run on an idle compile thread or another registered thread (SYS_011), overlapping the data unit and other pre-`main` work, joined before `main`, failing exactly as today; warm runs use the cached `externs` item; (3) S10 keeps its place unless S0's row argues for earlier; it is kept or dropped by the plan's general rule. | index Part 9; this plan (C7, B4, S10, Open decision 5) |
| U13 (2026-12-20) | loop swapping shipped (decision record 7.3; Part 1's "no on-stack replacement" and the non-goal "OSR", for loops) | After step 11's report (verdict: worth it), the user: "Make lazy the default for loop swapping and enable it." The coordinator's reading, recorded as such: (1) loop swapping ships on in lazy mode in every tiered run of the product eco-run, dev and optimized mode alike (U8), not only on test hosts; (2) eager mode stays reachable only through the test switch `ECO_RUN_TIER_TEST_SWAP`, all of whose values are kept and which overrides the default on test hosts; (3) a product off switch for diagnosis, `ECO_RUN_TIER_SWAP=off\|lazy` (default `lazy`), no new command-line flag, keyed in the object cache because it changes tier-0 objects, a bad value failing before any work; (4) `--verbose`'s tier line names the swap mode; (5) Part 1's "no on-stack replacement" non-goal is superseded for loops. Built as step 11b the same day | index Part 1, Part 2 (row 11), Part 6 (risk row), Part 8, this row; plan 11 (As built, U13 addendum); plan 8.5 (front matter); the decision record (7.3); CGEN_109, CGEN_110, HEAP_107, HEAP_108, SYS_010; `docs/eco-run.md`, `docs/options.md`, `design_docs/theory/backend/native-drivers.md` |

### Left to the user

The keep-or-drop decision after step 10 (Part 5, "Final decision"), and every gate marked "on the
user's go" (Part 5). Listed for the user but not blocking (U3; the series proceeds on the
recommendation, and the final decision record lists each): D15, D16, D17 (with 09's derived x_max;
until the user confirms it, the stricter 5 % gauge is the one reported, both stated in 09), D18 and
D19 (Part 4), D12's bars as 00 proposes them, and a later decision on dev mode's default (09's A-dev
rows inform it; ruled by U8 on 2026-12-20: dev mode tiers), whether loop swapping is kept and ships after phase 8.5's record (U5; not shipped until ruled so), and which detector ships after phase 6.5's record (U4, U5: no choice before step 10; sampling until ruled
otherwise). D4 is ruled (U1, U3, and U8 for dev mode: it tiers) and D14 resolved (U2); the rest of D1-D13 proceed on their
recommendations or measured choices unless the user rules otherwise.

## Part 10: Adversarial review corrections (2026-12-18)

One line per applied finding: finding -> what changed -> files.

- C1 Forced legs ran almost no tier-1 code (drain at exit only) -> R-B: test-build sync mode (`ECO_RUN_TIER_TEST_SYNC=1`): a unit's tier-up is lowered and linked inside its first demand pause, and units published before main are tiered before `markMainStarted` returns, with speculation off; the check is "tier-1 code ran" (`tierEntries >= 1`, `tierFirstCallsTier0 == 0`); drain-at-exit kept as one exit-path leg (`tierPublished >= 1`) -> index 3.1, 3.2, 3.8, Part 5, Part 6, D10, step-06 row; 06 Design 2, 8, 10, 06.2/06.3/06.5, Tests, Acceptance, Gates.
- C2 The storm hook armed only on `SIG_DFL`, so in-process hosts stormed only their first program -> it re-arms when the handler is its own, skips (and says so) under a foreign one, writes one line per run naming the program; the leg matches lines to programs; T8 runs two programs in one process -> index 3.1; 04 Design 6, steps 7-8.
- C3 Priority inversion: niced tier threads held `linkMutex_` and the unwinder's write lock -> R-A: tier threads only lower; compile thread 0 links and publishes every tier object, one at a time when no demand item is queued; HEAP_103's "except while running a tier job" dropped; HEAP_102/105/106 text follows; 01's P5 measures it (`fresh` = thread 0 links, `fresh-self` control) -> index 3.1, 3.2, 3.3 rules 1-3/6, 3.7, Part 6; 03 Design 2 and 6, HEAP_105 row; 06 Design 1-4, 7, HEAP_102/103/106; 01 Design 4, arms, risks.
- C4 `~LazyEngine` left the sampler and monitor running (use-after-free) -> the destructor stops them before the scheduler and the index -> index 3.1 (sampler), 3.3 rule 8; 05 Design 1, step 4 test; 06 Design 7, `DestroyWithoutFinish`.
- C5 `stopTiering` left units `Queued` (120 s drain hang); sampler started after forced queueing; forced mode stopped by a timer failure -> stops abandon `Queued` and untaken `Linking` units; the sampler starts before the scheduler's `markMainStarted`; forced mode survives a timer failure -> index 3.2; 05 Design 1-2; 06 Design 2, 9, tests `TierStopAbandonsQueued`, `OffReasons`.
- C6 ecoc's atexit `tierTestCheck` read a destroyed `LinkedProgram` -> the check reads a process-static `TierTestSnapshot` filled by `finishForExit` -> 06 Design 7, 10.
- C7 06.4's `tier-unit-log` needed 06.5's test build -> moved to 06.5 with sync mode -> 06 06.4, 06.5, Tests.
- C8 The facts build was uncancellable, so D7's "one emission bounds exit" was false -> R-C: serial (made so by 06's `serial` flag; C8's original "already serial" was wrong, see B2), cancellable (flag in `computeSplitFacts`), admitted (`kTierFactsBytes`), inside a stated exit-wait bound measured by `JitTier/FactsCancel`; 00 adds row 13 (after main, serial, niced) -> index 3.1, 3.3 rules 7/8/12, D7, Part 6; 06 Design 5-7, 06.3, Tests, Acceptance; 00 run table and probe.
- C9 The 20-exit test could not detect A.8 and "5 of 20 in flight" was flaky -> a test-build atexit checker (registered before the load, so it runs after late statics) plus a deterministic hold (`ECO_RUN_TIER_TEST_HOLD=lower`) per audited exit site, with a `lower-no-finish` control that must fail -> index Part 6; 06 Design 7, 10, 06.4/06.5, Tests, Acceptance, Risks.
- C10 `bad_alloc` inside a link was "abandon" although the window's error paths close it only by explicit `endLink` calls (`EcoJIT.cpp:737-820`) -> R-I: after `prepareLink` it ends the run with 125; before it, abandon -> index 3.1, 3.2, 3.4, HEAP_106 summary; 03 Design 2; 06 Design 4, HEAP_106, SYS_009, test `LinkBadAllocEnds125`.
- C11 06.4b's pack-wait had no owner and no deadline wake -> `tierLinkQueue_` (scheduler, under `mutex_`, stamped) is the wait queue; thread 0 waits `wait_until` the oldest deadline and links on fresh pages -> index 3.1 `kTierPackWaitMs`, 3.3 rule 1; 06 Design 4, 06.4b; 01 `pause:N`.
- C12 05's 1.01 x cost bar had no noise rule; the recall rule had an escape clause -> interleaved pairs, spread check (R-H), "undecided" instead of a noise pass; recall 1.0 above 2 x theta + 4 effective periods, a miss fails -> 05 Acceptance 4-5.
- C13 SYS_013 said "no timed sleep on the mutator" (false: M1, M4) and the audit missed sites -> SYS_013 reworded (timed waits are condition-rechecking loops); rows M26 (`Debug.log` stdio), M27 (cache report `write`, FIX owned by 05), M28 (`[timeline]` write, accepted), M29 (`IoReactor::wake` on the mutator); `eco-boot.cpp` marked not a mutator site -> index 3.7; 04 audit, summary, SYS_013 row; 05 step 4.
- C14 Admission was one-sided -> one `backgroundRunning_` count for speculative and tier jobs and the facts build, in both admissions -> index 3.1, 3.3 rule 7; 06 Design 6, tests `TierAdmissionShared`.
- C15 05 and 06 disagreed on the default `--verbose` line -> R-J: `eco-run: tier: off (default)`, reason `Default` -> index 3.1; 05 Design 7-8; 06 Design 8-9, Tests, Acceptance.
- C16 Signal masks blocked `SIGABRT` (in the crash reporter's `kSignals`) and 05/06 listed different sets -> one list in index 3.3 rule 9 (SEGV, BUS, ILL, FPE, ABRT, TRAP, SYS) -> index 3.3; 05 Design 5; 06 Design 3, HEAP_106.
- C17 SYS_013 claimed every child resets reserved signals, but `ExecuteAndWait` children are not covered -> wording narrowed to `spawnChild` children, the gap declared harmless -> index 3.7; 04 SYS_013 row.
- C18 The process-lifetime ring could hand an old run's samples to a new index -> entries carry the generation, the monitor discards others, `start` empties the ring; test (g) -> index 3.1 (sampler); 05 Design 3, step 3.
- C19 The handler did not check the receiving thread -> it drops an instance whose `gettid` is not the mutator's; test (h) -> index 3.1, 3.3 rule 9; 05 Design 2, step 3.
- C20 `tierTestCheck` lacked the `tier_eligible=0` exemption -> exempt and listed -> index 3.1, Part 5; 06 Design 10, 06.5.
- C21 `run-eco-run-tests.sh`'s unset block lacked the tier variables; no debugger guidance -> 05 adds `ECO_RUN_TIER*`, 06 adds `ECO_RUN_TIER_TEST_*`; docs give gdb/lldb `SIG61` handling (R-E), and new decision D16 (tiering off under a tracer, recommended) -> index Part 4 (D16), 3.1 reasons; 05 Design 7, step 4, Docs; 06 06.4, Design 8.
- B1 Publication hooks could not be installed on any engine `loadProgram` builds (`create` then `start()` with nothing between, `EcoProgramLoader.cpp:254-259`; no test calls `create` directly) -> R-D: `LazyEngineOptions::publishHooks` and `LoadOptions::publishHooks`, registered by `create` after the engine's own; `LoadOptions::beforeStart` test seam for the before-`start()` refusal and the after-`start()` abort control; `PublishHook` test requires start-up units reported -> index 3.1 (publication hook, R4); 03 Design 2, contract table, Steps 6-8; 05 step 4.
- B2 The tier facts build fans out over the MLIRContext pool: `computeSplitFacts` calls `eco::forEachChunk` at `EcoSplit.cpp:395, 434, 462` and `symgraph::build` at `EcoSymbolGraph.cpp:193` (multithreading is on in the JIT's context); C8's "already serial, `:373-528` has no fan-out" looked only for `parallelForEach` and was wrong -> 06 adds a defaulted `serial` flag to `forEachChunk`, `symgraph::build`, `computeSplitFacts`, `buildSplitFacts` (tier build passes true; AOT/base builds unchanged; facts equal either way); `FactsSerial` gains a control (serial=false does fan out) and a facts-equality check; 00 row 13's scratch forces one chunk and the before-main probe is no evidence for it; 02 test 8 checks thread safety only -> index 3.3 rule 12, C8 wording; 06 section 5, step 2b, Tests; 00 row 13; 02 Current state (Split facts), test 8.
- B3 `RedirectWhileRunning` acceptance was flaky (two passes after the last round, GC only at `x & 63 == 0`) or vacuous (innermost-frame tier "after the round's time") -> bounded run until every unit has a tier-1 GC hit; the probe classifies every frame on the frame-pointer chain (`mixedWalks`); a deterministic same-unit mixed stack via a 3-unit `h<j>` ring held by the probe across its own redirect (`mixedSameUnit`) -> 03 Step 8 (fixture and expectations).
- B4 Priority inversion (niced lock holders) -> already fixed by R-A (C3) and 01's `fresh-self` loaded-machine control; what remained: the write lock is per FDE `add`, parsing happens between adds, and `findFDE`'s linear scan grows with tier objects -> new `JitTier/PublicUnwinderCost` (characterisation, 09 sets the bar) -> 03 W5, Step 9.
- B5 The reader table said glibc `backtrace()` does not read the FDE cache and C++ exceptions were UNVERIFIED -> verified on the built eco-run (`LD_DEBUG=bindings`): libstdc++'s `_Unwind_RaiseException` and libgcc_s's `_Unwind_Find_FDE` bind to LLVM libunwind, so throws and `backtrace()` (and ecoc/eco-boot's InitLLVM handlers) read it; M itself takes the write lock when a step caches an FDE; `add` may `malloc` under it; no unwinder may run in signal context in eco-run -> index HEAP_105 summary; 03 Current state 7, W5, UNVERIFIED list.
- B6 `jit-tier-tsan` arms and `PublicUnwinderConcurrent` could not fail (`atomic_ref` slots, mutex-guarded slab getters, TSan blind to JIT code and `mprotect`; lookups of old entries miss the reallocation race) -> `slots` kept as smoke only; `slab` replaced by `slab-pages` (protection protocol on a `CodeSlab::pageStates()` snapshot, no-`roundUp` control must fail); `exec` replaced by `coresync`, execution left to Steps 2-3's crash tests; the unwinder case looks up the newest object while the cache grows and is called a regression check (the lock's proof is `check-public-unwind`) -> index 3.1 TSan target; 03 Steps 9-10, tests table.
- B7 Under D2 (a') the `Packed` guard checked only `parked_ > 0`, which `resolve` also sets briefly for an already published unit (`EcoLazyEngine.cpp:1248-1257`) -> `publishHot(..., const PauseHold *hold)`: a scheduler-made token for a demand item whose unit is not yet `Published`; no hold aborts -> index 3.1 hot publication, HEAP_105 summary; 03 Design 8, Step 9a, HEAP_105 row; 06 06.4b.
- B8 `SameCodeAsLazyO2` lowered one tier module twice, showing only name-independence -> it now builds the lazy -O2 object by an independent path (`splitFactsParamsForLevel(2)` facts, `objectLoweringOptionsFor(2)`) and first asserts the options and modules are equal -> 02 test 4.
- DD1 Signal 61 stops gdb; 08's gdb tier cases could not tier under D16 -> every gdb call of `run-eco-run-tests.sh` passes `handle SIG61 nostop noprint pass` first (R-E); the gdb tier cases run `eco-run-tiertest` with the test-only `ECO_RUN_TIER_TEST_TRACED=1` (plain field `tierIgnoreTracer`, skips D16's tracer check), `gdb-names-tier` in sync mode without retries; new case `gdb-tier-off-debugger` checks D16 on the shipped eco-run; 10's docs state that a debugger at start gives `tier: off (debugger)` and so `-O2` under `--optimize`, with the gdb/lldb commands -> index 3.1, 3.8; 08 Uses/Provides, Design 3, Tests, step 4, docs; 10 Design 2, docs, Risks.
- DD2 An unlocked public libunwind was found only at `start()`, after `--optimize` had chosen `-O0` -> `Platform` in `resolveTierPolicy` includes `!CoreSync::publicUnwinderLocked()` (configure-time, so `chooseRunLevel` sees it), and 06 maps `hotPublication()` at `start()` per R23 as the net; `JitRunLevel` gains the unwinder and tracer rows -> index 3.1 (policy, pre-flight rows); 06 Design 9; 10 Depends on, Design 2, 3, step 1, Risks, Acceptance.
- DD3 Step 10 flipped defaults under tests written for untiered runs -> step 10 3a: audit every `--optimize`/no-level/`-O0` call in `run-eco-run-tests.sh`, `run_cache_test.py`, the process, controls and CLI scripts, pin or relax what tiering can change, and run a preview of `run-eco-run-tests` with `ECO_RUN_TIER=on` before the flip; 08's "they run with tiering off" sentence qualified -> index Part 2 row 10; 08 Tests; 10 step 3a, Gates, Tests.
- DD4 The `opt-level` case would fail on any host where tiering is off -> it reads the `tier:` line and accepts `-O2` with `platform`, `membarrier`, `timer`, `one compile thread` or `debugger`, failing only `-O0` with tiering off, and prints the branch -> 10 step 5, Tests, Risks.
- DD5 No parity leg ran the shipped binary with shipped defaults; `--require-hot` counted `hot` rows, which are not evidence that tier-1 code ran, and nothing wrote the sync counts to the unit log -> new leg `tier-default`; `--require-hot` reads a new `events.csv` row `tier-check` (`entries`, `first_calls_tier0`, `published`) written by `finishForExit` (the `exit` row exists only with speculation on, `EcoLazyEngine.cpp:1316`); sync legs check "tier-1 code ran", the drain leg `published >= 1` -> index 3.1, 3.5; 06 Design 8, section 7 step 5; 10 Goal, Design 5, step 9, Tests, JIT_PARITY_001.
- DD6 The tier gc legs ran through `run-jit-run-e2e-gc`, whose own `--tag=gc` beats `ECO_RUN_E2E_TAG` (`aot_e2e_main.cpp:1224-1226`), so they would overwrite the gc leg's results -> every tier leg is its own runner call with its own `--tag` inside `run-jit-run-e2e-tier` -> 10 Design 5.
- DD7 07's engine tests set `ECO_RUN_TIER_TEST_SELECT`, which the engine never reads -> they set `LoadOptions::tierSelect` / `tierSync` / `tierDrainLimit`, with a control showing the field acts; 07's tier-job pseudocode split into `lowerHot` and thread 0's `publishHotUnit` (R-A); `tier-warm` and the forced gate use sync mode -> 07 Uses, Design 1, step 4, Tests, Gates.
- DD8 Late ways off under `--optimize` (tier facts failure, units above `kTierMaxUnitOps`, abandoned tier-ups) leave hot code at `-O0` -> new decision **D17** (recommended (a): accept, report under `--verbose`, document in "Limits", and gate A-opt on 09's `cold_hot_share` <= 5 %) -> index Part 4 (D17), Left to the user; 09 Design 7b, 8; 10 Design 2, 3, docs, Risks, Acceptance.
- DD9 `tierCrashInHot` expected `#1 __eco_hot.eco_main` after a call in tail position, which `-O2` can make a sibling call (`EcoBackend.cpp:1283-1325` sets no `disable-tail-calls`) -> the call's result is used (`probe(0) + 1` stored to `@calls`), and the E2E fixture's mode 0 likewise -> 08 Design 3, 4, Tests.
- DD10 07 said tier entries are keyed only by `kTierUpLevel`, but the engine key holds the base lowering lines -> stated, accepted (once per base level), JITC_001 says `--tier` / `ECO_RUN_TIER` switch key sets under `--optimize`; cache-library test `EngineKeyTierUnchanged`; `coldStoresAfterPublish` no longer claims the fake checks engine keys -> index 3.6; 07 Design 3, Tests, JITC_001 text.
- DD11 07 ran `hotObjectRefusal` only in fresh lowerings, not on cache hits -> the `HotUnit` pre-link check runs it on every hit (a refusal deletes the entry and lowers afresh); Uses row, failure table, step 4, JITC_001 text and test `hitRunsHotObjectRefusal` -> index 3.6; 07 Goal, Uses, Design 1, 2, 5, step 4, Tests, invariants.
- DD12 A crash in the tier split facts build or on the monitor thread had no wording -> the facts build is marked `<tier split facts>` `(tier-up)` through the `unitBegins` / `unitEnds` hooks, the monitor's crash is "on a JIT compile thread" with no function, both in SYS_011 and the docs; gdb case `crash-tier-facts` -> index 3.1 (crash-report mark); 06 section 5; 08 Design 2, Tests, SYS_011.
- DD13 `crash-in-cold-after-redirect` took a `__eco_hot.` perf-map line as proof of the redirect, though listeners run before the slot stores -> it requires the unit log's `tier` row with outcome `hot` (written after `publishHot` returned), and the engine case is mandatory, with a fallback that keeps it deterministic -> 08 Tests.
- DD14 `abandonedNotStored` hard-coded a 64 MiB slab and an UNVERIFIED field -> `LoadOptions::engine.codeSlabBytes` (`EcoJIT.h:116`) = `kTierSlabReserve` + 1 MiB, rounded, within `CodeSlab.h`'s range, with a setup assertion -> 07 Tests.
- DD15 Stale text and contradictions in 10 -> `eco run` help (`Terminal/Main.elm:435`), `docs/options.md:116-122`, the `runJit` comments of `KernelExports.h` / `NativeDriver.hpp` (unpinned) in the docs list; Part 7 row 10's path is `eco-kernel/src/eco-kernel/NativeDriverExports.cpp` (read only); "even unit ids" replaced by index 3.8's rule; JIT_PARITY_001 no longer says "each" leg runs under the nursery and rtdyld; the new suite is `JitRunLevel/*` so `--filter Jit` selects it; JITC_003's amended row written out with six fields -> index Part 7; 07 invariants; 10 Design 5, step 1, docs, JIT_PARITY_001.
- A1 `kTierMaxUnitOps` was proposed from p95 over demand rows only, with sparse buckets inheriting a pass, so speculation's 16-18 s lowerings of 35,000-op units never counted, and every bucket above 1,024 ops had fewer than 20 rows -> R-F: the maximum over every `-O2` lowering row (`call:` of any `spec`, `spec`, `start`), the cap at the lower bound of the smallest bucket holding a row above Lmax, no inheritance, floor 1,024 (14's data: 2,048); self-test cases T6b (sparse bucket), T6c (speculative outlier), T6d (maximum, not p95) -> index 3.1, D7, Part 2 row 09; 00 4.4, step 1; 09 Goal, Design 2 item 4.
- A2 09 tuned and judged bar 4 on the same jit-core rows -> R-G: jit-core split by category, alternately in file order, before any row (15 tuning, 11 held out, lists written by `setup`); bar 4 on TD1-H and bar 3b on TD3, read only by the freeze stage; json-long labelled in-sample; a held-out failure is not tuned away -> index Part 2 row 09, Part 5 measurement rules; 09 Design 1, 2 item 6, steps 4/10, Acceptance 1b.
- A3 09 re-tuned theta and k on Bench, which cannot show the compiler's thread competition, and contradicted its own risk row -> R-G: theta from 00 and k from 01 (01's wins) are frozen unchanged; 09 tunes the period and, under D2 (a'), the pack-wait pair; a candidate within noise keeps the provisional value -> index 3.1 owners, Part 2 row 09, Part 5; 00 Non-goals, 4.11; 01 Design 9 (k); 09 Goal, Depends on, Design 2, steps 5-9, Risks, Alternatives.
- A4 Decision thresholds of 1-2 % sat inside the measured noise (json-long medians 58-65.5 ms across near-identical binaries, jit-core D1 1.032-1.075), every row ran once, and D13 compared two Model A predictions -> R-H: thresholds max(stated, 2 x spread), deciding rows twice in A-B-B-A order; 00 adds row 14 (second plain `O2nf` / `O2` runs) and interleaved bar-4 baselines, D13 decided on measured walls and bar-4 ratios (4.10), "not decidable" above 5 %; 01's D3, k, D2 and D13 rules use the same threshold, inconclusive above 3 % -> index Part 5 measurement rules and step-00 runs, D13; 00 Design 1, 4.8, 4.10, steps 4-5, Acceptance; 01 Design 8-9; 09 Design 1, 5.
- A5 Model A double-counts work inlined into callers through import copies (units called at `-O0` but not at `-O2`: 10.3 % dev / 3.9 % opt of tier-0 time, against (a) only) -> the bias is printed with the verdicts, per option, and D13 is no longer decided on Model A -> 00 4.1, 4.10; index D13.
- A6 Model A is one-sided (omits competition, publication, sampling and no-OSR; ignored the facts build; bar 5's +1 GiB clause and both-`not evaluated` / (a1)-missing cases unruled) -> `TierParams.facts_s` (row 13's niced build) seeds the tier threads' free time and `bg_cpu` under (a) (T8c); the omissions and no-OSR caveat printed; "a 00 GO is necessary, not sufficient"; Mpred <= RSS_0 + 1 GiB (`(a4')`, `(o3')`); both `not evaluated` voids the session (new session, 01 never starts on it); (a1) missing leaves A-dev `not evaluated`, not decided from 14's 2.07 -> index Part 2 row 00; 00 4.1, 4.2, 4.12, Risks.
- A7 P8's legs were called `EINTR` evidence, but a CPU-time timer never fires while the mutator blocks and fires at most at the tick; 05 and 09 used different sampler bounds (05 loosened to "P8 + 0.5 points") -> P8 is overhead plus a breakage list, `EINTR` stays with 04; one bound, index Part 5 "Sampler cost" (1.01 x, interleaved pairs, undecided on noise), used by 05 Acceptance 4 and 09's TD4 -> index Part 2 rows 01/05, Part 5, Part 6; 01 Goal table, Design 8-9, step 6, Acceptance, Gates; 05 Depends on, Acceptance 4, Risks; 09 Depends on, Design 1-2.
- A8 01 judged its arms against 00's walls from another day and stopped at a 1 % disagreement -> bars use 01's own `off` rows (both modes for `off-O2`, two runs each); 00's bars carried as ratios; 00 is a 3 % drift check that goes to the master -> index Part 5 baselines; 01 Design 8-9, step 4, Acceptance.
- A9 P7's wrapper appended `-O0` after `--` (the peak script's `$FLAGS <mlir> --`), and the sync arms also forced-queued every unit to tier threads (double tier-up, threads differing between arms) -> 01's own `peak-o0.sh` copy with `FLAGS="--no-cache -O0"`, checked by `--verbose`; sync arms run with no tier queue or threads, speculation off, start-up units tiered on the mutator before main, each unit at most once -> 01 Design 3, 4, 7.
- A10 `list` rows replay 00's hot list at its measured times (an oracle: no detection lag, no sampler, no wrong guesses) yet decided GO -> labelled optimistic; the GO arithmetic adds P8's measured cost; a 01 GO is necessary, not sufficient -> index Part 2 row 01; 01 Design 9, Acceptance.
- A11 00's run counts disagreed with its table (said 24, and 18 P_long-scale) -> recounted with row 14: 26 runs (4 short + 2 x 11), 20 P_long-scale; `run_tags("tier00")`, step 4 duration, step 4 check, Acceptance and the memory risk row follow -> 00 Design 1, steps 2 and 4, Acceptance, Risks.
- A12 01's `diff -ruN orig/runtime /work/runtime` would add every file of `runtime/` outside the backed-up folders as new -> one diff per backed-up directory from the backup's root, status checked, `+++` count and paths checked -> 01 step 3.
- A13 09 looked for 00's `compiler.mlir`, `compiler-dev.mlir` and fingerprint, which 00 did not keep under those names, and did not budget the bootstrap that step 04's `system-kernel/src` edit forces -> 00 keeps `tier00/compiler.mlir`, `compiler-dev.mlir` (renamed from `eco-dev.mlir`) and `SOURCES.sha256` in `SHA256SUMS`; 09 checks them, expects the fingerprint to differ, and asks for the bootstrap at its start -> index Part 2 row 00; 00 Provides, steps 4.6, 5, Acceptance; 01 inputs; 09 Depends on, Design 4, step 1.
- A14 The index's 09 Q2 ruling cited an "inconclusive" rule 09 did not contain -> written into 09 Design 5 before any row: PASS if m <= b - 2s, FAIL if m > b + 2s, else one more interleaved pair, then "inconclusive", counted as not passed -> index Part 9 (09 Q2), Part 5; 09 Design 5, Alternatives, Acceptance 4, Open questions 2.
- A15 09's stack check reported a depth ratio with no threshold, and the existing D/2 contract would fail A-opt by construction (about 0.35 x depth at `-O0`, no OSR) -> new decision **D18** (recommended (b): corpus programs decide, D/2 and the ratio reported, (c) a larger reservation as the follow-up) -> index Part 4 (D18), Left to the user; 09 Design 7, Acceptance 5.
- A16 Small errors -> T7's fresh-page figure was roundUp(code) (now code + data + page - 1, 9,195; `code_size` decimal); `check_common` gains a `tags` parameter; the risk row's "01's plan-hash check" names 01's step 0 check and `list_missing`; `peak_ratio` reads `ecoNative` (no top-level `medianMs`) and `json_median` slices the JSON out of stdout before the GC statistics (T8, T8b); 09's "`call:` rows carry `ops`" corrected (ops come from `plan.csv`); citations `EcoUnitPlan.h:85`, `CodeSlab.h:46-47`, `spec-predict-peak.sh:23`, `EcoProgramLoader.cpp:254-255`; `ProtoRedirectWhileRunning` asserts at least 1,000 calls after the redirect; D17's 5 % gauge given a derived x_max (bar 4's margin less 01's layout cost and the sampler bound, at 00's code-speed ratio; about 12 % on 14's figures), for the user's confirmation -> index D17; 00 4.4, 4.6, 4.8, step 1-2, Risks; 01 Tests; 09 Current state, Design 7b.
- E1 07's cache state had no carrier from `lowerHot` to thread 0's `publishHotUnit` (07 still called the producer the placeholder `produceHot`) -> 07 widens 06's `tierLowered_` slot to `{lowered, cacheKey, entry, copy, cache}`; thread 0 reads the hit flag and key for `loadFailed` / `cache->linked` and the `tier` row's `cache` column; the stale placeholder and Step 0 text replaced; 07's publishHot signature names the (a')-only parameters -> index 3.1 (engine tier flag row); 06 Provides; 07 Uses, Design 1 pseudocode, Step 0, Contract changes.
- E2 06's HEAP_102 amendment quoted the sentence as it is today, but 03 rewrites the same sentence first ("different sentences" was false) -> 06 quotes 03's resulting sentence in full and inserts the tier clause after "(JitSpeculativeLowering),"; 03's note corrected -> index 3.7 (HEAP_102 row); 03 HEAP_102 section; 06 Invariants.
- E3 `EcoTierTesting.h` could not be included by a `test` source: `obj.EcoRunner`'s definitions are `PRIVATE` (`runtime/src/codegen/CMakeLists.txt:519-533`) -> new `test/jit/JitTierTestEnvTest.cpp` with the macro set on that source alone; the header's functions `inline` -> index 3.1 (test-build switch, test files), 3.8; 06 Provides, 06.5 Tests, Contract changes; hand-off row 06.
- E4 D5's adoption had three owners (02 "09 adds it", 09 "a separate step", index "step 10") and 10 never mentioned it -> 10 Design 1 gains "If the user rules D5" (`LoadOptions`/`LazyEngineOptions::tierLevel`, `hotUnitRequestFor`'s level, verbose, tests) and "If the user rules D18 (c)"; 02 and 09 say step 10 -> 02 Design (D5 bullet); 09 Design 6; 10 Design 1, Contract changes; hand-off row 10.
- E5 Policy helpers' owners and signatures drifted (05 never listed `tierOffName` / `resolveTierHotNs`; 06.1 "added spellings"; 02's header comment said 06; 10 cited a five-argument signature under 06; `HotPublication` mapping said "05/06" and D14 "03 and 05") -> full signatures in index 3.1 and 05 Provides; 05 writes every `tierOffName` spelling, 06.1 only checks; 06 maps `hotPublication()` (R23) -> index 3.1, D14; 02 Design 2; 05 Provides, Design 7, Contract changes; 06 06.1; 10 Depends on.
- E6 A tier-0 unit that is not `abiStable` could still be redirected although CGEN_107's argument needs "abiStable on both sides", and tier-0 cache hits decode `abiStable = false`; 02 Q1's ruled `--verbose` line had no text in 06 -> new decision **D19** (recommended (a): such a unit goes `Cold -> Abandoned` at its tier-0 publication with one `--verbose` line, its tier-0 object is never stored, so a tier-0 hit is stable) -> index 3.1 (`--verbose`, engine tier flag), 3.2, 3.6, 3.7 (CGEN_107 and JITC_003 amended by 06, HEAP_106 summary), Part 4 D19, row 06; 06 Design 2, 8, 06.3, HEAP_106, Invariants, Contract changes.
- E7 09's TD4 used `ECO_RUN_TIER_HOT_MS=1000000000`, which 05 refuses (0..3,600,000, exit 125) -> `3600000` -> 09 Design 1.
- E8 09's EV3 (bar 3) and EV-p4 ran one baseline each, against R-H (master: two interleaved runs supersede "one baseline") -> EV3 x 2 interleaved, EV-p4 deciding rows x 2; 09 Q2 and index 09 Q2 restated -> index Part 9; 09 Design 1, Open questions.
- E9 09's harness list said "four overrides" and the index named six, while 09 also used `SPEC_LOOP_DIR` and `SELF_LIMIT_S` (and the 900 s startup limit had no variable) -> all nine variables listed, `STARTUP_LIMIT_SCALE` added -> index Part 2 row 09; 09 Design 3, Risks.
- E10 `tierFirstCallsTier0` counted every eligible unit, so 10's `tier-half` sync leg (half the units never tiered) would always fail -> the count covers only units in the sync set (selected); sync tier-ups apply to selected units only -> index 3.1 (totals); 06 Design 2, 8.
- E11 Sync mode had no facts build (06's `prepare` ran only on the first tier thread, and sync runs `lower` on thread 0) -> thread 0 runs `prepare` before its first sync `lower` -> 06 Design 2.
- E12 The test-only exit latch (`ECO_RUN_TIER_TEST_HOLD`) was missing from index 3.1/3.8 and had no engine field; `tierSync`/`tierIgnoreTracer` missing from the field lists; `ECO_RUN_TIERTEST` unlisted -> `tierHoldLower` (06), field lists completed, script variables listed -> index Part 2 row 06, 3.1 (engine / loader options, test-build switch), 3.8; 06 Provides, Design 9-10, 06.3, Contract changes.
- E13 08's `tierIgnoreTracer` was "read only by `EcoTierTesting.h`" yet skipped a check inside `resolveTierPolicy`, which had no parameter for it -> `resolveTierPolicy` gains a defaulted `bool ignoreTracer` (08 changes 05's function), passed by `loadProgram` -> index 3.1 (policy resolution, options); 08 Provides, step 4, Contract changes; hand-off row 08.
- E14 Stale text after R-A and R5/R8: 06's Goal said the tier thread calls `publishHot`; 06 Depends kept settled UNVERIFIEDs (reserve, log rows, init refusal); "publishHot's step 7" (03 has six); the `tier` row "written by the tier thread"; 08 "a tier thread publishes a segment"; 01 "exit test with 20 exits"; 06's risk row on odd ids (R15) -> corrected -> 01 Non-goals; 06 Goal, Depends on, Design 8, Risks, UNVERIFIED; 08 Design 1.
- E15 06's Provides and acceptance missed names and rows it owns (`tierFactsNs`, `tierEntries`, `tierFirstCallsTier0`, the `tier-check` row, `run-eco-run-tests-tier-drain`, HEAP_105 amended) -> listed -> 06 Provides, Acceptance 6, 06.6.
- E16 HEAP_105's index summary promised the write-lock and signal-context rule (B5) that 03's row text lacked -> one sentence added to 03's row (still 6 fields) -> 03 HEAP_105 row.
- E17 Small mismatches -> index row 05's "done means" now states 05's own criterion (rho >= 0.9 against the same run's perf, recall rule; 00's rho reported); 04 "one line" of `EcoRunCacheEnv.def` is two; CGEN_106's sentence quoted exactly in the index and 03; 09 Acceptance 5 states both D17 gauges; R1's reason count; D13 (a) and row 06 say "serially, cancellable, admitted" (R-C); 07 Step 2 no longer adds a second `whyName` case (R9) -> index Part 2 rows 05/06, 3.7, Part 9 R1, D13; 03; 04; 07 Step 2; 09 Acceptance.
- E18 Nine sub-plans lacked the house form's "Contract changes" section -> added (with "none" where none) -> 00, 01, 02, 04, 05, 07, 08, 09, 10.
