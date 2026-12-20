---
status: done
updated: 2026-12-20
---

# `eco run` tiering: final decision record

This is the input for one decision: **keep tiering, or drop it.** It is written at the end of
step 10 of the series indexed in `plans/eco-run-tiering.md`. Nothing here is committed or merged.

**Ruled 2026-12-20 (user ruling U8, the index's Part 9):** decisions 7.1 and 7.5 are made.
Tiering is kept, and dev mode tiers by default too; `--optimize` now selects only the front-end
mode for `eco run`. Sections 1 to 6 below are as written before the ruling and describe dev mode
as untiered; section 7.1 and 7.5 carry the ruling, and section 9 what was built and measured for
it.

Words used: *tiering* = the program starts in quickly made, slow code (`-O0`) and its hot parts
are compiled again into fast code (`-O2`) while it runs. *Unit* = a function with the callees
that always run with it; the piece that is compiled at once. *Self-compile* = the Eco compiler,
run by `eco-run`, compiling itself; the series' main long-running benchmark.

All step-10 numbers are medians of 3 runs (5 where runs differed by more than 3 %), taken on a
quiet 12-CPU machine with one frozen binary, runs interleaved, outputs checked on every run. All
167 runs gave the right output.

## 1. What was built

Each step has a plan file `plans/eco-run-tiering-NN-*.md` with an "As built" section.

- **00, re-measurement.** No product code. It measured today's engine again: the optimized
  self-compile took 148.6 s at `-O0` and 141.6 s at `-O2`. A model predicted 111 s with tiering. It set
  the bars in section 3.
- **01, prototype.** A throw-away patch of 1,701 lines, not landed. It tiered a fixed list of units
  and reached 111.3 s, as the model said. It chose fresh code pages and two tier threads.
- **02, hot objects.** The backend can lower a unit a second time at `-O2` under the name
  `__eco_hot.<f>`. In a check over the compiler, 74,818 units lowered this way and none was refused. Objects of a run
  without tiering stayed byte-identical (13,934 unit objects and 10 AOT objects, checked again in
  step 10).
- **03, concurrent publication.** New code is linked on fresh pages while the program runs, and
  the program is switched to it after a barrier on every CPU. 1,000 of 1,000 stress rounds passed
  with both linkers.
- **04, signals.** Signal 61 was reserved for a sampler, and every system call in the runtime and
  kernels was audited for interruption (`EINTR`). A "storm" test signals the program 10,000 times a
  second. The audit is useful without tiering.
- **05, sampler.** A timer-based detector: it interrupts the program and notes where it was. It
  found the hot units well (339 of 339 against a profile). It is no longer the default.
- **06, scheduler.** Tiering end to end: states per unit, a queue, two low-priority threads,
  memory limits, clean exit. First full result: 108 s.
- **6.5, counting detector.** A second detector: `-O0` code counts its calls and loop turns. It was
  faster on the self-compile (105.1 s against 108.2 s) and needs no signal. You chose it as the default
  (ruling U6).
- **07, cache.** `-O2` objects of hot units go into the object cache. A warm second run took 91.4 s.
- **08, tooling.** perf, jitdump, gdb and the crash report see the `-O2` code and name it
  `__eco_hot.<f>`.
- **8.5, loop swapping.** An experiment: move a loop that is already running into `-O2` code. It is
  correct (7.7 million forced transfers in tests) but made the self-compile slower. It is off and
  can only be switched on in the test binary.
- **09, tuning.** Fixed the constants: a unit is hot at 102,400 calls and loop turns; units above
  8,192 operations never tier; two tier threads.
- **10, switch on.** `eco run --optimize` and `eco-run --optimize` now start at `-O0` and tier.
  When tiering cannot run, `--optimize` means `-O2` for everything, as before. Dev mode does not
  tier unless asked (`--tier=on`). This step also added the parity test legs, fixed the documents,
  and ran the measurements below.

## 2. What it buys

Wall time in seconds. "tiered" is the new `--optimize`. "`-O2`" is `--optimize --tier=off`, the
old meaning of `--optimize`. "`-O0`" is a run with no level, as dev mode.

| workload | tiered | `-O2` | `-O0` | tiered against `-O2` |
|---|---|---|---|---|
| self-compile, optimized compiler, 12 CPUs | **104.6** | 142.2 | 150.6 | 26 % faster |
| self-compile, dev-mode compiler, 12 CPUs | **130.5** | 167.8 | 178.5 | 22 % faster |
| self-compile, optimized compiler, 4 CPUs | **115.7** | 173.3 | 160.3 | 33 % faster |
| compiler builds Hello (short run), 12 CPUs | 31.3 | 65.7 | 30.9 | 2.1 times faster |
| the same, dev-mode compiler | 32.0 | 72.7 | 31.3 | 2.3 times faster |
| compiler builds Hello, 4 CPUs | 39.0 | 89.3 | 38.5 | 2.3 times faster |
| Bench, 26 small programs, geometric mean (ms) | 89.6 | 88.1 | 190.9 | 1.8 % slower |
| Bench on 4 CPUs (one run, ms) | 87.7 | 85.2 | - | 3.0 % slower |
| Bench json, long run (ms per round) | 63.0 | 61.5 | - | 2.4 % slower (noise 10 %) |

In short: a long cold run is about a quarter faster than `-O2`. A short run costs what `-O0`
costs, half of `-O2`. Steady-state speed ends within 2 to 3 % of `-O2`.

CPU time also falls: the self-compile uses 268 CPU-seconds tiered against 388 at `-O2`. Of the
268, 37 are the second compilations (2,410 units of about 18,000).

### With the object cache (`eco run` always uses it)

Stock `eco-run --optimize`, optimized self-compile, 12 CPUs. `--verbose` confirmed the default:
`eco-run: tier: on (to -O2, 2 threads, count-loops, hot 102400 calls)`.

| row | runs | wall s (min to max) | CPU s | peak RSS GiB | units tiered | tier lowering s | tier hits / misses | all hits / misses | first tier-1 code at |
|---|---|---|---|---|---|---|---|---|---|
| tiered, no cache | 3 | 104.6 (104.5 to 106.9) | 268 | 10.3 | 2,410 | 36.6 | - | - | 4.3 s |
| tiered, cold (empty cache) | 3 | 105.6 (105.4 to 106.2) | 276 | 10.2 | 2,409 | 37.5 | 0 / 2,409 | 0 / 24,711 | 4.5 s |
| tiered, warm | 3 | **90.5** (90.0 to 90.8) | 196 | 10.2 | 2,398 | 1.8 | 2,398 / 0 | 20,434 / 4,262 | 2.5 s |
| `-O2`, cold | 1 | 143.8 | 392 | 10.1 | 0 | 0 | - | 0 / 22,230 | - |
| `-O2`, warm | 2 | **88.0** (87.8 to 88.2) | 249 | 10.2 | 0 | 0 | - | 14,518 / 7,840 | - |

- Tiered warm against cold: 15.1 s less (14.3 %). Against no cache: 14.1 s less (13.5 %). The
  cache itself costs a cold run about 1 s.
- **With a warm cache, plain `-O2` is 2.5 s faster than tiering** (88.0 against 90.5), because
  nothing has to be found hot first. It uses 53 more CPU-seconds, and its cold run is 38 s slower.
  So tiering wins when code is new or changed, and is level or slightly behind when nothing changed.
- "Misses" in a warm run are units that a spare thread compiled ahead and the program never
  called. They are never stored. Gate readings were 0.02 to 0.09 busy CPUs on every row.
- Cache on disk after one tiered run: 138 MiB (code 18,006 files, 105.5 MiB; hot 2,409 files,
  14.3 MiB; data 30 files, 16.3 MiB). After one `-O2` run: 85 MiB (code 14,488 files, 67.4 MiB;
  data 16.3 MiB). An earlier separate warm set (one fill, three warm) gave 107.3 and 90.7 s.

## 3. The acceptance bars

The bars were set in step 00 (index, Part 5). No bar was a veto. 4-CPU rows were asked for the
optimized self-compile, Hello and Bench only.

| bar | what | limit | 12 CPUs | 4 CPUs |
|---|---|---|---|---|
| 1 | optimized self-compile | at most 126.7 s, and 5 % under `-O2` | 104.6 s, 26 % under: **PASS** | 115.7 s, 33 % under: **PASS** |
| 2 | dev-compiler self-compile | at most 159.4 s, and 10 % under `-O0` | 130.5 s, 27 % under: **PASS** | not run |
| 3a | Hello, optimized compiler | at most 1.05 times `-O0` | 1.010: **PASS** | 1.013: **PASS** |
| 3a | Hello, dev compiler | at most 1.05 times `-O0` | 1.021: **PASS** | not run |
| 3b | start-up probes | no regression | **not run** | not run |
| 4a | Bench geometric mean | at most 1.10 times `-O2` | 1.018: **PASS** | 1.030 (one run): **PASS** |
| 4b | Bench json long | at most 1.05 times `-O2` | 1.024: **PASS**, weak (see section 6) | not run |
| 5 | peak memory | at most 12 GiB, and `-O0` + 1 GiB | 10.3 against 10.0 GiB: **PASS** | 10.1 against 10.0: **PASS** |
| 6 | same output | every run | 167 of 167: **PASS** | **PASS** |

## 4. What it costs

**Slower `-O0` code where it counts.** Counting adds a few instructions to every call and loop
turn of `-O0` code. With nothing ever tiered, that alone costs:

| workload | untiered `-O0` | counting only | sampler only |
|---|---|---|---|
| Bench geometric mean (ms) | 191.1 | 196.7 (+3.0 %) | 190.2 (-0.5 %) |
| ShortCalls: very many tiny calls (s) | 3.60 | 4.81 (+34 %) | 3.65 (+1 %) |

**Many very short calls.** ShortCalls with tiering on takes 4.73 s, against 3.60 s for plain
`-O0` and 3.71 s under the sampler. Tiering does not win the counting cost back there; why was
not pinned down. It is the worst case found. The compiler and Bench are far from it: they gain.

**Deep recursion.** `-O0` stack frames are about 1.5 times bigger. A plain recursion reaches
1,375,774 calls at `-O0` against 2,083,538 at `-O2` on the 64 MiB stack, and a recursion already
running is not moved. All 1,630 test programs that have JIT input pass under the new default, the
same 1,630 as under `--tier=off`. So no known program breaks, but one that only just fits at
`-O2` would. `--tier=off` (or `ECO_RUN_TIER=off`) is the way out, and is documented.

**Code size and memory.** Counted `-O0` code is 1.4 % bigger (43.5 MB against 42.9 MB on the
compiler). The `-O2` copies add 3.5 MB of code, and the counters 0.6 MB. Peak memory rises by
0.1 to 0.3 GiB of 10.

**Cache growth.** 138 MiB against 85 MiB for the compiler (section 2). The first tiered run
after an upgrade finds nothing in the old cache.

**Complexity.** This is the main cost. Counted from the series' commits plus step 10:

| area | files | lines added |
|---|---|---|
| runtime (`runtime/src`) | 66 (16 new) | 8,225 |
| tests and test scripts | 43 | 13,164 |
| test input files (`.mlir`) | 2 | 33,751 |
| measurement scripts (`benchmarks/`) | 17 | 8,697 |
| compiler (Elm) | 4 | 75 |
| docs, theory, invariants | 5 | 351 |
| plans | 13 | 1,608 |

It adds 8 invariants (CGEN_107 to 109, HEAP_105 to 107, SYS_013, SYS_014) and amends 11. It
adds these test legs: `run-eco-run-tests-tiered`, `-tier`, `-tier-drain`, `run-signal-storm`,
`jit-tier-tsan`, and the 7 parity legs of `run-jit-run-e2e-tier`. It adds a second host binary,
`eco-run-tiertest`, for forced tests. The concurrent code-switching (step 03) and the scheduler
(step 06) are the delicate parts: they run beside the program and the garbage collector.

## 5. Detector and loop swapping, measured again

Counting against the sampler at two thresholds (test binary, wall time):

| workload | counting | sampler 4 ms | sampler 10 ms |
|---|---|---|---|
| optimized self-compile (s) | 104.8 | 105.0 | 107.1 |
| its CPU s / units tiered / tier lowering s | 270 / 2,409 / 36.6 | 270 / 2,139 / 38.7 | 251 / 858 / 19.3 |
| Bench geometric mean (ms) | 88.8 | 90.7 | 92.2 |
| Hello (s) | 31.5 | 31.1 | 31.1 |
| ShortCalls (s) | 4.73 | 3.71 | 3.70 |
| LongCalls (s) | 5.53 | 5.57 | 5.57 |

Counting and the 4 ms sampler tie on the self-compile. Counting is 2 % better on Bench. The
sampler is 22 % better on ShortCalls and costs nothing when idle.

Loop swapping, one run each: self-compile 107.1 s on against 103.1 s off (CPU 300 against 265 s,
tier lowering 63 against 36 s). Bench 93.3 against 88.3 ms. OneLongCall 5.12 against 8.54 s.
As in phase 8.5, it helps only a long loop inside a single call.

## 6. What did not work, or is unfinished

- **Loop swapping did not pay.** It helps one long loop (8.5 s to 5.2 s) but costs the
  self-compile about 3 to 5 s and 30 CPU-seconds. The extra entry points make every `-O2` unit
  bigger and slower to build. It is off.
- **The sampler is not shipped.** It works, but counting was faster and simpler to run under a
  debugger. Its code and its signal remain, used only by tests.
- **The first second is wasted.** Nothing can tier until the "facts" for `-O2` are built, about
  1.4 s on the compiler. Two fixes were designed in step 09 and neither was built.
- **Many very short calls are slower while counted.** See section 4.
- **A long loop in one call stays at `-O0`** until the call returns (loop swapping would fix it).
- **Big units never tier.** Units above 8,192 operations stay at `-O0`.
- **Deep recursion has less room.** See section 4.
- **A program whose result depends on the level can now behave in three ways.** One corpus
  program of 1,736 does (`TestRunThunkStackOverflowTest`, unbounded recursion): constant-folded
  at `-O2`, a stack overflow at `-O0` (so also under `--optimize` now), and an endless loop when
  only the recursive function is at `-O2`. None is a fault of tiering (section 8). A call in
  progress is never moved: a tier-0 body calls itself directly, so a recursion that began at
  `-O0` finishes at `-O0`.
- **One tier lowering can take 0.4 s**, above the 0.25 s the design aimed for. It runs on a spare
  thread, so the program does not wait for it.
- **Tests not written:** a test that the facts are built by one thread only (needs a counting
  thread pool); the cache half of the "ABI changed" test; a census test inside the engine (the
  census setting is read once per process); an ASan test that destroys the engine without a
  clean finish; a test of a fatal error inside a tier job (no way to trigger one is known).
- **Three gdb test cases still depend on timing** (`crash-compile-thread-tier`,
  `crash-parked-listed-tier`, `crash-tier-facts`): they stop a tier job with a breakpoint. They
  have passed every run, with a wide margin, but they are not proven deterministic.
- **Bar 3b (start-up probes) and the D17 gauge were never run.** They need a harness from an
  older plan that was not rebuilt for this series.
- **json-long is too noisy to judge.** It passed this time (1.024) and failed in step 09 (1.057).
  Its runs differ by 10 %, more than the 5 % bar.
- **Not checked at all:** macOS and Windows (tiering is off there, and `--optimize` should fall
  back to `-O2`; only unit tests cover that), and the static musl build (tiering is on there; the
  Docker gate was held).

## 7. Decisions for you

**7.1 Keep or drop tiering. RULED 2026-12-20 (U8): kept, option (a), and extended to dev mode
(7.5).** The user: "Since tiering is a win on wall time and performance, lets change what
--optimize does." As written before the ruling: Options: (a) keep it, on by default with `--optimize`, as built;
(b) keep the code but turn the default off (`--optimize` means `-O2` again; `--tier=on` opts in);
(c) remove it. *Recommendation: (a).* Every bar passes, cold long runs are a quarter faster,
short runs twice as fast, and no test program breaks. The price is the complexity in section 4;
if that is not acceptable, (b) keeps the work at almost no risk and (c) is section 7.8.

**7.2 Detector.** Options: (a) counting (shipped); (b) the sampler at 4 ms; (c) both, sampler
first. *Recommendation: (a).* They tie on the compiler, and counting is better on Bench, needs no
signal and works under a debugger. The sampler's one clear win is the ShortCalls case. If you
keep counting, the sampler's code could later be removed (about 1,000 lines plus tests).

**7.3 Loop swapping. RULED 2026-12-20 (U9, then U13): option (c), developed as lazy entries
(step 11) and shipped on.** U9 kept eager swapping behind its test switch and asked for lazy
entries; after step 11's verdict (worth it) the user: "Make lazy the default for loop swapping and enable it." Lazy loop swapping is on
in every tiered run of eco-run; `ECO_RUN_TIER_SWAP=off` turns it off for diagnosis; eager stays
reachable only through `ECO_RUN_TIER_TEST_SWAP` (plans/eco-run-tiering-11-lazy-loop-entries.md,
As built, the U13 addendum). As written before the rulings: options (a) leave it off in the test
binary; (b) remove it; (c) go on developing it. *Recommendation: (b), or (a) if you want to return
to it.* It costs more than it
gives on both main workloads. It is about 900 lines plus 2 invariants and one test suite.

**7.4 The wasted first second (facts delay).** Options: (a) leave it; (b) build fix A (reuse work
the loader already did); (c) fix B (start building facts at `main`). *Recommendation: (b), as a
follow-up.* At best the first switch comes about 1.4 s earlier (today at 4.4 s). Not urgent.

**7.5 Dev mode. RULED 2026-12-20 (U8): option (b), dev mode tiers.** The user: "`eco run`
without optimize, so dev mode, means to run the same dev mode level that `eco make` does, but
also with tiered JIT." Built the same day (section 9). With `--tier=off` or `ECO_RUN_TIER=off`
dev mode is `-O0` throughout, as before. As written before the ruling: dev mode did not tier; `--tier=on` opts in. The coordinator read your
words "with tiering lets start with `--optimize` enabling tiering" this way. The dev-compiler
self-compile is 27 % faster tiered. Options: (a) leave dev mode untiered; (b) tier in dev mode
too. *Recommendation: (a) for now.* Dev mode is for short edit-and-run loops, where tiering
gains nothing, and (b) is a small change later.

**7.6 Under a debugger.** A default `--optimize` run tiers under gdb. gdb then stops briefly
once more per tiered unit, and a breakpoint on `__eco_body.<f>` is no longer hit after that unit
switches. Options: (a) keep this and document it (done); (b) turn tiering off when a debugger is
attached at start. *Recommendation: (a).* Debugging the code that really runs is worth more, and
`--tier=off` is one flag.

**7.7 Threshold knob.** There is no option for the count of 102,400. Values from 30,000 to
300,000 changed a long run by under 2 %. `ECO_RUN_TIER_HOT_MS` now only means "0 = force
everything hot" (tests); other values are ignored and `--verbose` says so. Options: (a) no knob;
(b) add `ECO_RUN_TIER_HOT_CALLS`. *Recommendation: (a).*

**7.8 What "drop" would remove.** For option 7.1 (b), three places: `chooseRunLevel` in
`runtime/src/jit/EcoRunDriver.cpp`, `runLevel` in `compiler/src/Terminal/Make.elm`, and the
documents. For 7.1 (c):

- New runtime files, deleted whole: `runtime/src/jit/EcoTiering.*`, `EcoTierTesting.h`,
  `EcoCoreSync.*`, `EcoHotSampler.*`, `EcoUnitCounters.*`, `EcoLoopSwapPage.*`, `EcoSlot.h`,
  `runtime/src/codegen/EcoLoopSwap.*`, `runtime/src/platform/SignalReserve.*`.
- Edits to undo in about 50 files; the large ones are `EcoLazyEngine.cpp/.h` (1,550 lines),
  `EcoUnitScheduler.cpp/.h` (710), `EcoUnitLowering.cpp/.h` (410), `EcoRunDriver.cpp` (300),
  `EcoNativeLowerCheck.cpp` (305), `ProgramStart.cpp` (200), the cache key and the tooling files.
- Tests: `test/jit/JitTier*`, `JitHotUnitsTest`, `JitCountTest`, `JitSwapTest`,
  `EcoRunLevelTest`, `test/jit-tier-tsan/`, `test/platform/SignalReserveTest.*`, the tiering
  cases of `test/eco-run/run-eco-run-tests.sh`, `test/scripts/run-eco-run-tier-parity.sh`,
  `run-signal-storm.sh`, and their CMake targets.
- The 8 new invariants, and the amendments to 11 others.
- Worth keeping even then: the `EINTR` audit and its test (step 04), and the measurement
  scripts.

**7.9 Other things to know.** `eco run --optimize -O2` cannot be told from `eco run --optimize`,
so it tiers too; `ECO_RUN_TIER=off` gives plain `-O2`. CI does not run any tiering leg; a
proposal is in step 10's report, and no workflow file was changed.

## 8. Gates held during the series: results (run 2026-12-20, after step 10)

None of these was run in any step of the series. The hold was lifted after step 10 and each was
run once on the dev machine (Linux x86-64, `build` preset). Outputs, the status log and the
report are in `/tmp/ecorun/tier-build/gates/` and `/tmp/ecorun/tier-build/reports/gates.md`.

| gate | command | result |
|---|---|---|
| full rebuild and E2E | `cmake --build build --target full` | **passed** (26 min). `build/test/test` 3,977 of 3,977; eco-run quick leg 158 of 158; JS E2E 399 of 399; eco-test corpus 18 + 18; `run-eco-run-tests` 137 cases. The TLA+ canary warned (below) |
| C++-only E2E | `cmake --build build --target check` | not run separately: `full` runs the same checks and the same test binary after a clean rebuild |
| whole JIT test binary | `build/test/test` | **passed** inside `full` (3,977 of 3,977), and again with `ECO_RUNNER_FLAGS=--tier=on` (3,977 of 3,977) |
| stress | `cmake --build build --target stress` | **passed**, 115 of 115 |
| eco-run parity, whole corpus | `cmake --build build --target run-jit-run-e2e` | **failed**: 1,727 of 1,736, 9 failed. The 9 print values that differ from run to run and fail the same with the eco-run kept from before the series. The target's census, process and controls steps cannot run (below) |
| the same under the tiny nursery | `cmake --build build --target run-jit-run-e2e-gc` | **failed**: 1,720 pass, the same 9 fail, 7 fail in the native executable and eco-run alike |
| tiering parity, whole corpus | `cmake --build build --target run-jit-run-e2e-tier` | **failed**, all 7 legs: 9 or 10 failures a leg. Beyond the same 9: `LiveHttpUpgradeGoneTest` times out in `tier-gc` and `tier-gc-caf0` (tiering only, below); `TestRunThunkStackOverflowTest` fails in `tier-half`, `tier-drain` and `tier-default` (below); `ProcessSpawnIntegratedTest` failed once in `tier-all` (flaky) |
| tiering script legs | `run-eco-run-tests`, `-tiered`, `-tier`, `-tier-drain`, `run-signal-storm`, the three TSan drivers | **passed**: 137, 137, 112, 112 cases, 0 failed; storm 5 legs ok; 0 ThreadSanitizer reports |
| compiler bootstrap | `cmake --build build --target bootstrap` | **passed** (14 min): Stage 4b, Stage 8c and Stage 9b fixed points all hold |
| `eco run` command tests | `cmake --build build --target run-eco-run-cli-tests` | **passed** as the last step of `bootstrap`, on the rebuilt `eco`: 24 cases, 0 failed, `opt-explicit-O2` among them; `eco run --optimize` ran end to end |
| static musl image | `docker build -f docker/static-build.Dockerfile .` | cannot run here (no docker in the dev container) |
| macOS, Windows | their CI jobs (`mac-build`, `win-build` presets) | cannot run here (need CI; nothing was pushed) |

What the failures are:

- **`LiveHttpUpgradeGoneTest` hangs with tiering forced under the tiny nursery: not tiering; a
  race in eco/system, older than the series** (investigated 2026-12-20, report
  `/tmp/ecorun/tier-build/reports/fix.md`). The client closes its connection 500 ms after its
  request. When the server is slow enough that the close arrives before `upgradeRequest` takes
  the connection over, `Http1Protocol` (state `UpgradePending`) has already read the end of
  input, `Conn` has set `readDone_`, and the `HoldProtocol` installed in watch mode
  (`HttpUpgrade.cpp`) is never told: its `onEof` cannot run again, the peer hold is never
  released, and the program waits for ever. Forced sync tiering compiles every unit twice inside
  its first call, which is what made the server that slow. Shown without tiering: 24 copies on
  one CPU hang 24 of 24 at `-O0 --tier=off`; one run alone on an idle machine hangs every time
  when the process is stopped for 1.5 s as its client starts, at `-O2`, also with the eco-run
  kept from step 00 (3 of 3). The shipped `eco-run --optimize` hangs the same way under that
  load (24 of 24), as an untiered run does. **Not fixed** (not this series' code): the fix is
  for `HoldProtocol` to check `c.eofSeen()` (and a read error) when it is installed, as
  `UpgradeReadProtocol::onOpen` and `FaceProtocol` do; calling its `onEof` by hand at that point
  under gdb makes the run print `accept: SocketError ConnectionReset` and exit 0. The `tier-gc`
  and `tier-gc-caf0` legs stay red on this test until then.
- **`TestRunThunkStackOverflowTest` depends on the level: not a fault; marked in the test**
  (2026-12-20). It recurses without bound. At `-O2` the caller's unit inlines `depth 0` and LLVM
  folds it to a constant, so the program ends (exit 0, wrong text); at `-O0` the stack overflows
  (signal 11), with or without tiering. In `tier-half` only `depth`'s unit is at `-O2`: its
  tier-1 body is the recursion turned into a counting loop of 2^63 turns (one body, no slot, no
  stub in the cycle; its tier-0 caller passes 0 through the slot). A pure `-O2` run would run
  the same loop if it called `depth` with a value it could not fold. It is the only corpus
  program of 1,736 that differs between a start at `-O0` and `-O2`. The test now carries
  `-- PARITY: level <reason>` (new mode, `test/CheckPatterns.hpp`): the eco-run and parity
  engines run it only when every unit is at `-O2` without tiering and list it as skipped
  (`PARITY-LEVEL`) in the tier legs. Checked: the four legs it failed or could fail in skip it;
  the `-O2` and `--optimize --tier=off` parity runs pass.
- **Nine parity failures are older than the series**: the two `Crash*` tests in eco-kernel and
  seven eco-system tests print stack addresses, temporary directory names, port numbers or
  times, and carry no `PARITY-MASK`.
- **Seven eco-system tests fail under the tiny nursery in the native executable too**
  (`FlateNativeTest`, `HashTypedTest`, `HashedViewTest`, four `WebSocketHttp2*Test`).
- **The TLA+ canary failed (warn mode) because of this series; audited and green again**
  (2026-12-20). Steps 04 and 06 added `atexit` calls that model M6's footprint watches: the
  signal storm's report (`ProgramStart.cpp`), the tier test hosts' check (`ecoc.cpp`), and a
  third the canary could not see because its globs skipped `.h` files (`installTierExitChecker`,
  `EcoTierTesting.h`). All three are test-only, take no GC lock and touch no heap or gang state;
  two may end the process with `_Exit`, after which nothing M6 describes runs. Verdict "no model
  change needed", recorded in `test/tla/M6-lifecycle/AUDIT.md` and MAPPING.md; the three exit and
  fork greps now also cover `runtime/src/*/*.h`; the manifest was updated by the documented
  procedure. No model was re-run (no model changed).
- **Three steps of `run-jit-run-e2e` and of `run-jit-run-e2e-quick` never run**: their `sh -c`
  command lines are malformed (older than the series), so the kernel census, the process script
  and the negative controls are skipped without a word when the tests pass. Run as their own
  targets: census ok, controls 9 of 9, and `run-eco-run-process-tests` fails before any program
  runs (`test/eco-run-probes/elm.json` lacks `elm-explorations/linear-algebra`, which
  `eco/experimental` now needs).

## 9. After the ruling: dev mode tiers (U8, built and measured 2026-12-20)

Built as in plan 10's "As built" addendum: `eco-run` with no level option is dev mode and tiers
like `--optimize`; with tiering off it is `-O0` throughout (optimized mode `-O2`); `eco run`
hands over no level in dev mode. One run per row, 12 CPUs, `--no-cache`, shipped binaries with no
tier flag (the `--tier=off` rows add only that), quiet gate before each (0.03-0.12 busy CPUs).

| workload | dev front end, tiered | dev, `--tier=off` (`-O0`) | optimized, tiered | optimized, `--tier=off` (`-O2`) |
|---|---|---|---|---|
| self-compile, s wall (CPU s) | 130.49 (294) | 178.36 (293) | 103.99 (267) | 141.29 (385) |
| Bench jit-core geomean, ms | 108.11 | 218.89 | 88.40 | 88.06 |
| `eco run` Hello, s (front end + run) | 0.33 (0.24 + 0.09) | - | 0.37 (0.28 + 0.09) | - |
| `eco run` Bench, three workloads, s | 8.28 (1.89 + 6.39) | - | 8.62 (2.72 + 5.90) | - |

Dev mode with tiering runs the self-compile 27 % faster than dev mode before (`-O0`), and Bench
twice as fast; it stays slower than optimized mode by what the front end's whole-program
optimizations give (25 % on the self-compile, 22 % on Bench). For a short program the dev front
end's quicker compile wins (Bench end to end 8.28 against 8.62 s).
