---
status: partial
updated: 2026-12-19
remaining: "Built, with the tests the user's trimmed list (U7) allows, all green; see 'As built'. Held, on the user's go: the whole test binary and stress-test, full, check, bootstrap, the forced-leg matrix of the index (run once at step 10), the static musl Docker check, Mac and Windows builds."
---

# `eco run` tiering 08: tooling sees tier-1 code

Part of the series indexed in `plans/eco-run-tiering.md` (the index; its Part 3 is the contract
and wins over this plan on any name, constant or rule). Design source: plan 14 Appendix A.12 and
plan 15 (`plans/eco-run-jit-15-tooling-and-release.md`, D2-D6). "Verified" means read in the code
on 2026-12-18, before steps 02-06 landed; what depends on their code is marked **UNVERIFIED (lands
in NN)** and re-read in step 0.

## Goal

After this step every tool eco-run offers names tier-1 code, with raw names, and the crash report
names the right body on both sides of a redirect:

- **Code map and crash report:** a frame in tier-1 code prints `__eco_hot.<n>+0x.. [jit]`; a frame
  in tier-0 code, also after its function's slot was redirected, prints `__eco_body.<n>+0x..
  [jit]`; a stub still prints `<n>+0x.. [jit stub]` and is stepped through.
- **Perf map:** `/tmp/perf-<pid>.map` gets one line per tier-1 symbol (`__eco_hot.<n>`) when the
  tier-1 object links, before any slot is redirected to it; tier-0 lines stay.
- **jitdump and gdb** (JITLink, Linux): tier-1 objects are recorded and registered like tier-0
  ones, on whichever thread links them.
- **Compile threads:** a crash on a compile thread during a tier job says
  `... while lowering <f> (tier-up)`; a thread parked after an LLVM fatal error in a tier job (06,
  D9 (a)) is listed as `(while lowering <f>, tier-up)`, not as speculative.
- **Docs:** `docs/eco-run.md` explains two bodies per function in profiles, backtraces and gdb.

Names stay raw (index row 08): no demangling, no merging of `__eco_hot.` and `__eco_body.` into
one name, in any tool.

**Non-goals.** Changing what perf, jitdump or gdb do with two symbols of one function; a profile
merge tool; unwind or debug info beyond what tier-0 objects carry; anything on macOS or Windows
(tiering is off there, index Part 1); the sampler's own crash behaviour (05) beyond what Risks
says.

## Depends on / provides

### Uses

| from | name (index Part 3) | used for |
|---|---|---|
| 02 | bodies `__eco_hot.<n>`, object name `eco-hot-<head>`, `kHotBodyPrefix` | the names the tools print |
| 03 | `publishHot` (the link with unwind registration, coherence and the stack-map section, then listeners, ledger commit, body addresses, the publication hooks, `membarrier`, the slot stores: HEAP_105's order); `LinkPlacement::FreshPages` (one mechanism for both linkers: the code end moves to a page boundary in `CodeSlab::prepareLink`; JITLink keeps its packed memory manager and its one `ObjectLinkingLayer`, index 3.1); `jit-tier-tsan` | every tool event happens before the redirect; the link plugins run on fresh-page links because they go through the same layer |
| 05 | `ECO_RUN_TIER`, `ECO_RUN_TIER_HOT_MS`, `--tier=`; D16: `TierOff::Debugger` when `/proc/self/status` shows a `TracerPid` at resolution (so a program started under gdb does not tier); the monitor thread registered with the crash reporter as a compile thread (05 Design 8) | turning tiering on in the tests; the gdb cases; the monitor's crash wording |
| 06 | `LowerReason::TierUp` and its numeric value, `currentLoweringReason()` in tier jobs, `unitBegins` / `unitEnds` called around tier jobs, `absorbSpeculativeFatal` treating `TierUp` like `Speculative` (D9 (a)), `ECO_RUN_TIER_HOT_MS=0` (forced mode), `LoadOptions::{tier, tierHotNs}`, `LazyTotals::{tierPublished, tierAbandoned}`, tier jobs on registered compile threads, the tier split facts build (`prepare`, section 5) on a tier thread, `eco-run-tiertest` and its sync mode (`ECO_RUN_TIER_TEST_SYNC=1`), the plain option fields set only by test hosts | the compile-thread mark; the tests |
| 15 (landed) | `CodeMapListener`, `publishCodeSegment` / `findJitCode`, the perf map, the jitdump and gdb plugins, the crash reporter, `noteCrashReporterLowering`, `noteCrashReporterParked`, the `run-eco-run-tests.sh` tooling cases | everything below |

### Provides

| thing | name and place |
|---|---|
| lowering mark | `enum class eco::run::CrashLoweringKind : uint8_t { Demand, Speculative, TierUp }`; `noteCrashReporterLowering(const char *functionName, CrashLoweringKind kind = CrashLoweringKind::Demand)` (`JitCrashReport.h`) |
| report text | first line suffix ` (tier-up)`; parked line `(while lowering <f>, tier-up)`; the tier split facts build named `<tier split facts>` with the ` (tier-up)` suffix |
| test-only option | `LoadOptions::tierIgnoreTracer` / `LazyEngineOptions::tierIgnoreTracer` (plain field, default false, set only by the test hosts' `EcoTierTesting.h` from `ECO_RUN_TIER_TEST_TRACED=1`; no shipped host sets it): `loadProgram` passes it to 05's `resolveTierPolicy` as a new defaulted last parameter `bool ignoreTracer = false` (this step changes 05's function, index 3.1), which then skips D16's tracer check, so the gdb tier cases can tier under gdb |
| tests | `JitTooling/loweringMarks`, `JitTooling/tierBodiesInCodeMap`, `JitTooling/tierCrashInHot`, `JitTooling/tierCrashInColdAfterRedirect` (`test/jit/JitToolingTest.cpp`); script cases `crash-in-hot`, `crash-in-cold-after-redirect`, `perf-map-tier`, `jitdump-tier`, `gdb-tier-off-debugger`, `gdb-names-tier`, `crash-compile-thread-tier`, `crash-parked-listed-tier`, `crash-tier-facts` (`test/eco-run/run-eco-run-tests.sh`); fixture `test/eco-run/mlir/crash_tier.mlir` |
| invariant | SYS_011 amended |
| docs | `docs/eco-run.md` (Crash reports; Profiling and debugging), `docs/options.md` (`ECO_RUN_PERF_MAP` row) |

## Current state (verified 2026-12-18)

1. **One listener feeds the code map and the perf map.** `CodeMapListener::objectLinked` takes
   every named code symbol of the object, sorts it, makes never-freed `JitCodeRange`s, publishes
   one code-map segment under its mutex and appends the perf-map lines (`JitTooling.cpp:195-236,
   276-319`). Only the stub object gets `kJitCodeNoFrame` (`JitTooling.cpp:204`). The listener is
   called from `EcoJIT::publishLinked` after the stack-map section is added
   (`EcoJIT.cpp:845-880`, listeners at `:877-878`; data slices at `:985-986`), i.e. inside
   `linkObject` and so inside the engine's link lock (`EcoLazyEngine.cpp:1120, 1158`), before the
   slot stores (`EcoLazyEngine.cpp:1227-1232`). Nothing in the listener depends on the name prefix:
   a tier-1 object passes through unchanged and its lines read `__eco_hot.<n>`.
2. **The code map** is lock-free for readers, grows without moving, never frees, and is searched
   newest segment first (`JitCodeMap.cpp:48-89`); `retireCodeSegment` is called only from a
   listener's destructor (`JitTooling.cpp:185-188`), which eco-run never runs while JIT code can
   run. So tier-0 ranges stay findable after a redirect.
3. **Link plugins** (jitdump `PerfSupportPlugin`, `GdbJitRegistrationPlugin`) are added once to
   the engine's one `objectLayer_` (`EcoJIT.cpp:552-562`; factories `JitTooling.cpp:349-379`),
   whose memory manager is `SlabLayout::Packed` (`EcoJIT.cpp:585`). A link through another layer
   would bypass them. The gdb plugin guards the descriptor with its own mutex
   (`JitDebugRegistration.cpp:1-12, 34-35`).
4. **The crash report** describes an address through `findJitCode` (`JitCrashReport.cpp:373-398`),
   prints `[jit]` or `[jit stub]`, steps a frameless frame-0 (stub or first byte) through the word
   at `sp` (`JitCrashReport.cpp:557-563`), then walks frame records (`:569-582`). Its first line on
   a compile thread reads the slot's `lowering` name and appends ` (speculative)` when the slot's
   `speculative` flag is set (`JitCrashReport.cpp:490-503`; slot fields `:90-97`). The parked list
   **always** prints `, speculative)` after the function (`JitCrashReport.cpp:586-603`).
   `noteCrashReporterLowering(const char *, bool speculative = false)` sets both
   (`JitCrashReport.cpp:698-708`, `JitCrashReport.h`).
5. **The hook.** eco-run's `unitBegins` passes `currentLoweringReason() == Speculative`
   (`EcoRunDriver.cpp:278-290`); the test binary copies that (`JitToolingTest.cpp:296-310`,
   `:335-345`).
6. **Frame pointers.** Leaf functions get no frame record unless `ECO_FP_LEAF=0`, at any level (the
   rule runs in the backend for every definition, `EcoBackend.cpp:1283-1325`); the tests use
   `ECO_FP_LEAF=0` for multi-frame checks (`run-eco-run-tests.sh:835-841`).
7. **Tests today.** `perf-map`, `perf-map-lazy` (`__eco_body.Crash_*` in the map),
   `jitdump` (`__eco_body.eco_main` in the dump), `crash-null*` (frames named
   `__eco_body.Crash_null`, `Crash_outer`, `eco_main`), `crash-null-cached` (report and perf names
   equal under the cache), the gdb cases with `SPEC_COND` = `tlLoweringReason == 3`
   (`run-eco-run-tests.sh:723-730, 744-994`); `JitTooling/parkedListed` expects
   `(while lowering g, speculative)` (`JitToolingTest.cpp:383-397`).
8. **Docs.** `docs/eco-run.md` "Crash reports" (`:170-224`) and "Profiling and debugging"
   (`:254-292`) name only `__eco_body.<f>`; `docs/options.md:465` describes perf-map lines as
   "stubs are `<f>`, bodies `__eco_body.<f>`".
9. **SYS_011** (`invariants.csv:972`, six fields) describes the compile-thread mark as
   "(speculative)", the parked list, and the code map "one segment per object the engine links or
   announces, published before the object's slots"; it pins the test names listed in it.

## Design

### 1. Code map, perf map, jitdump, gdb: no new mechanism

Tier-1 objects are linked by `publishHot` through the same `linkObject` (or 03's placement
variant of it), so `publishLinked` runs the listeners for them and the link plugins see their link
graphs. HEAP_105 orders the listeners and the publication hook before the slot stores, so a tier-1
body is in the code map and the perf map before any call can reach it, and the crash report always
finds it. Tier-0 segments are never retired, so a live tier-0 frame is still named after the
redirect. Packing does not matter: segments are per object and lookups are by address.

What this step must verify, not assume:

- **The plugins run on fresh-page links.** `FreshPages` changes only where the code end starts
  (`CodeSlab::prepareLink`); JITLink keeps its one packed memory manager on `objectLayer_` (index
  3.1, ruled 2026-12-18), so a tier link goes through the same layer and the plugins run. Step 0
  confirms 03 built no second `ObjectLinkingLayer` (or `LLJIT`); if it did, against the index,
  this step adds `options.linkPlugins` to it in `EcoJIT.cpp` beside `:558-562`. `jitdump-tier` and
  `gdb-names-tier` catch either way.
- **Listener calls never overlap.** The listener's mutex makes concurrent calls safe, and links are
  serialised under `linkMutex_` (index 3.3 rule 6), so the perf map's per-object block stays
  contiguous. Unchanged; asserted by `jit-tier-tsan`'s code-map case (03, 05).
- **The crash handler reads the code map while compile thread 0 publishes a tier-1 segment** (tier
  links are thread 0's, R-A). That is the
  design of `JitCodeMap` (release/acquire, never moves, `JitCodeMap.cpp:1-12`); 15's
  `jit-codemap-tsan` covers it. A crash on the mutator during a tier link sees the map without the
  new segment, which holds no code the mutator can be running yet.

Alternatives rejected:

- **Aliasing `__eco_hot.<n>` to `<n>` or `__eco_body.<n>` in the perf map** (so profiles merge the
  two levels): the index fixes raw names; merged names would hide which level ran, which is what a
  tiering profile is read for; and two ranges with one name confuse `perf annotate`.
- **Retiring tier-0 segments after the redirect:** live tier-0 frames run there for as long as
  they last (no OSR); the crash report would print `??` for them.

### 2. The compile-thread mark: three kinds

A tier job runs on a registered compile thread (06's threads are the engine's compile threads, or
under D3 (c) new threads that 06 must start with the same `threadStarted` hook; step 0 checks).
Today its crash would print `... while lowering <f>` with no mark, as if it were a demand
lowering, and a thread 06 parks after a fatal error in a tier job would be listed as
`speculative` (Current state 4). Both mislead the reader of a bug report.

Change: the slot keeps a kind instead of a flag.

```cpp
// JitCrashReport.h
// What a compile thread is lowering, for the report's wording.
enum class CrashLoweringKind : uint8_t {
    Demand,        // a first call, a start-up or pinned unit, or eager mode: no mark
    Speculative,   // 06: ahead of the unit's first call      -> " (speculative)"
    TierUp,        // tiering: again at the tier-up level      -> " (tier-up)"
};
void noteCrashReporterLowering(const char *functionName,
                               CrashLoweringKind kind = CrashLoweringKind::Demand);
```

- `StackSlot::speculative` (`std::atomic<bool>`) becomes `std::atomic<uint8_t> loweringKind`
  (with a `static_assert` that it is always lock-free, as the file does for its other atomics,
  `JitCrashReport.cpp:80-85`); `registerStack`, `forgetCrashReporterThread` and
  `noteCrashReporterLowering` store `Demand` where they stored `false`.
- First line: ` (speculative)` for `Speculative`, ` (tier-up)` for `TierUp`, nothing for `Demand`.
- Parked line: `(while lowering <f>, speculative)` or `(while lowering <f>, tier-up)`;
  `(while lowering <f>)` for `Demand`, which 06 never parks (it never prints today's false
  "speculative" for it).
- eco-run's `unitBegins` (`EcoRunDriver.cpp:284-287`) maps `currentLoweringReason()`:
  `Speculative -> Speculative`, `TierUp -> TierUp`, anything else `-> Demand`. The test binary's
  hooks (`JitToolingTest.cpp:302-307, 340-344`) do the same.
- An `enum class` parameter, not a second `bool`: a call that still passes `true` no longer
  compiles, so no caller keeps the old meaning silently.

**The tier split facts build and the monitor thread** (review finding 12). Two threads that 06
and 05 register as compile threads run no unit:

- The facts build (06's `prepare`, section 5) runs on a tier thread outside any tier job, so
  without a mark a crash in it would print "on a JIT compile thread" with no function. 08 makes the
  engine's `prepare` set `tlLoweringReason = TierUp` and call the `unitBegins` hook with the name
  `<tier split facts>` before `buildSplitFacts`, and `unitEnds` on every path after it (the same
  pair a tier job uses, so eco-run's mapping gives `TierUp`). The first line then reads `... on a
  JIT compile thread while lowering <tier split facts> (tier-up)`. A `bad_alloc` or a cancel is
  already 06's facts failure; this covers a signal.
- The monitor thread (05) never lowers. A crash on it prints `eco-run: internal error: fatal signal
  <n> (<name>) on a JIT compile thread` with no `while lowering`, which is correct (an internal
  error off the mutator) and is what SYS_011 and the docs now say. No new thread kind (a
  `CrashThreadKind::Monitor` would change the reporter's signal-safe tables for one wording).

**Under D9 (b)** (every tier fatal error is 125) no thread is parked after a tier job, and the
parked wording `tier-up` is never printed; the first-line mark is still needed. **Under D3 (c)**
(k new threads beyond T) step 0 checks those threads run `threadStarted` / `threadEnding`; if not,
this step adds the calls where 06 starts them.

### 3. Tests that hit the right body deterministically

A tier-up happens on another thread at a time the guest cannot see, so a crash "in tier-1 code"
needs care. Two layers:

- **Engine level (deterministic), in the test binary.** A forked child loads a small `llvm.func`
  program with tiering forced (`LoadOptions{tier = On, tierHotNs = 0, speculate = Off}`,
  `ECO_JIT_UNIT_MAX_OPS=0`), calls `entry()` once, waits until `lazyTotals().tierPublished` covers
  every eligible unit (poll, at most 60 s, as `parkedScenario` polls `specFatal`), and only then
  makes the call that crashes. The program counts its calls in a global (`@calls`), so the test
  chooses the path by calling `entry()` again; no address of a global is needed. Every call whose
  caller frame a case expects is **not** in tail position (its result is used, e.g. `probe(0) + 1`
  stored to `@calls`): at `-O2` LLVM turns a call in tail position into a sibling call
  (`EcoBackend.cpp:1283-1325` sets `frame-pointer` but not `disable-tail-calls`), and the caller
  frame would vanish from the backtrace.
- **E2E (eco-run, timing-based, bounded retries).** A guest busy-loops for about 2 s at `-O0`
  between publishing a unit and crashing in it; the tier-up of a one-function unit takes
  milliseconds. Each case checks, besides the frame name, that the perf map of the same run holds
  the expected tier-1 range and that the crash address lies in the expected range; a run whose
  tier-up came late (no `__eco_hot.` line for the unit) is retried, at most three runs, as
  `crash-null-cached` retries (`run-eco-run-tests.sh:912-942`). Any other wrong outcome fails at
  once.

- **Under gdb (D16).** A program started by gdb has a tracer at policy resolution, so the shipped
  eco-run does not tier (`tier: off (debugger)`; `gdb-tier-off-debugger` checks it). The gdb tier
  cases therefore run `eco-run-tiertest` (06) with `ECO_RUN_TIER_TEST_TRACED=1`, which sets the
  test-only `tierIgnoreTracer` field; `gdb-names-tier` adds `ECO_RUN_TIER_TEST_SYNC=1`, so every
  unit runs tier-1 code from its first call and the case needs no retry. Every gdb invocation of
  the script, old cases included, passes `-ex 'handle SIG61 nostop noprint pass'` first (review
  ruling R-E), so a run where the sampler is live (the tier cases, and any case if a later change
  lets tiering run under a tracer) is not stopped by signal 61.

Rejected: a test-only "wait for tier work" hook the guest could call (a new test variable beyond
index 3.8's two, and a hook reachable from guest code); gdb-driven redirects (cannot steer the
mutator to crash in a given body); attaching gdb after resolution (`gdb -p`), which needs
`ptrace_scope` 0 or `CAP_SYS_PTRACE` and is refused in default Docker.

### 4. The fixture

`test/eco-run/mlir/crash_tier.mlir` (all `llvm.func`, as `JitToolingTest.cpp`'s fixtures; that the
eco-run pipeline takes a module of `llvm.func` only is **UNVERIFIED**; fallback `func.func` with
`scf.while` for the loop):

```mlir
// eco-run tiering crash fixture (plans/eco-run-tiering-08-tooling.md). Run with
// ECO_JIT_UNIT_MAX_OPS=0 (one function per unit), ECO_FP_LEAF=0, --speculate=off,
// ECO_RUN_TIER=on ECO_RUN_TIER_HOT_MS=0. %mode in main: 0 = crash in tier-1 code
// (Crash_probe after its redirect), 1 = crash in tier-0 code after the redirect (Crash_spin's
// own live frame). The loop count is set so the loop takes 1-3 s at -O0.
module {
  llvm.mlir.global internal @sink(0 : i64) : i64
  // Returns %a, or loads through address %a when it is 0 (the address comes from the argument,
  // so no level can fold the load away).
  llvm.func @Crash_probe(%a: i64) -> i64 attributes {passthrough = ["noinline"]} {
    %zero = llvm.mlir.constant(0 : i64) : i64
    %bad = llvm.icmp "eq" %a, %zero : i64
    llvm.cond_br %bad, ^load, ^ok
  ^load:
    %p = llvm.inttoptr %a : i64 to !llvm.ptr
    %v = llvm.load volatile %p : !llvm.ptr -> i64
    llvm.return %v : i64
  ^ok:
    llvm.return %a : i64
  }
  // Counts %n down with a volatile store per step, then crashes through address 0 when %crash
  // is not 0, else returns 0.
  llvm.func @Crash_spin(%n: i64, %crash: i64) -> i64 { ... }
  llvm.func @main() -> i64 {
    %mode = llvm.mlir.constant(0 : i64) : i64
    ... mode 0: Crash_probe(1); Crash_spin(N, 0); %r = Crash_probe(0); store %r + 1 to @sink;
    ...         return 0          // not a tail call: main's frame stays as #1 at any level
    ... mode 1: return Crash_spin(N, 1)
  }
}
```

The script makes the mode-1 file with `sed` (precedent: `crash_long.mlir`,
`run-eco-run-tests.sh:905`). `noinline` keeps `Crash_probe` from being inlined into tier-1
callers through a leaf import copy (D13 (a) gives tier-1 code those copies); whether eco's pipeline
keeps `passthrough` is **UNVERIFIED** — if not, the cases also set
`ECO_SPLIT_IMPORT_LEAF_MAX_OPS=0` (`EcoSplit.cpp:76`), which turns leaf import copies off (keyed,
harmless in a test).

Expected reports:

```
mode 0:  eco-run: crash_tier: fatal signal 11 (SIGSEGV), fault address 0x0
         eco-run:   #0 0x... __eco_hot.Crash_probe+0x.. [jit]
         eco-run:   #1 0x... __eco_body.eco_main+0x.. [jit]     (live tier-0 frame of main)
mode 1:  eco-run:   #0 0x... __eco_body.Crash_spin+0x.. [jit]   (redirected, still tier 0)
         eco-run:   #1 0x... __eco_body.eco_main+0x.. [jit]
```

## Implementation steps

Tests are written first and seen failing. Scratch and logs under `/tmp/ecorun/tier/08/`. Builds:
`cmake --build build --target <t>`.

**Step 0. Re-read the landed code.** 03: that `FreshPages` reaches JITLink through `prepareLink`
on the one `objectLayer_` (index 3.1; no second layer) and how RuntimeDyld links a fresh-page object (still
through `publishLinked`); `publishHot`'s order. 06: `LowerReason::TierUp`'s numeric value; that tier
jobs call `unitBegins` with `currentLoweringReason() == TierUp`; the threads that run tier jobs and
their `threadStarted` hook; `absorbSpeculativeFatal` with `TierUp`. Record differences in "Notes".
Check: the notes exist.

**Step 1. Unit tests (red).** In `test/jit/JitToolingTest.cpp` add the four cases of "Tests / Unit"
(the engine ones under `#if defined(__linux__) && defined(__x86_64__)`), and change
`reporterHooks` and `parkedScenario`'s hook to the kind form (they will not compile until step 2:
write them against the new signature). Build `test`; run `build/test/test --filter JitTooling`
once into `unit-red.txt`. Check: `loweringMarks` fails (no ` (tier-up)`); the engine cases pass or
fail as the landed tooling allows (they pass if step 0 found nothing to fix; they are the
regression net either way); existing cases unchanged.

**Step 2. The crash reporter.** `JitCrashReport.h`: `CrashLoweringKind` and the new
`noteCrashReporterLowering` (doc comment: "`kind` says why the unit is being lowered: ahead of its
first call (06) or again for tiering (plans/eco-run-tiering.md); the report marks both"). Empty
Windows stub updated (`JitCrashReport.cpp:732`). `JitCrashReport.cpp`: the slot field, the
first-line and parked-line wording (Design 2). `EcoRunDriver.cpp:284-287`: the mapping. Check:
`build/test/test --filter JitTooling` green (once, `unit.txt`), `parkedListed` and
`parkedOnlyWhenParked` unchanged in what they assert.

**Step 3. Plugins on fresh-page links** (only if step 0 found a second linking layer): add the
plugin factories to it. Check: `jitdump-tier`, `gdb-names-tier` (step 4) green.

**Step 4. Script cases.** Add `crash_tier.mlir`; in `run-eco-run-tests.sh`, a block after the
crash cases (Linux x86-64 with lazy mode and tiering available; else `skip` with the reason) with
the nine cases of "Tests / E2E", a `TIER_COND` beside `SPEC_COND`
(`"(int)'eco::jit::(anonymous namespace)::tlLoweringReason' == <TierUp>"`, the value read in step
0), the `unset` line gaining `ECO_RUN_TIER ECO_RUN_TIER_HOT_MS` (`run-eco-run-tests.sh:41`) if 05
has not already added them, `-ex 'handle SIG61 nostop noprint pass'` as the first command of
`gdb_crash` and of the two direct `gdb` calls (`run-eco-run-tests.sh:739-742, 991, 994`), and the
skip lists. The engine's `prepare` gains the `<tier split facts>` mark (Design 2) and
`EcoTierTesting.h` the `ECO_RUN_TIER_TEST_TRACED` line (it sets `tierIgnoreTracer`); `LoadOptions` /
`LazyEngineOptions::tierIgnoreTracer` and `resolveTierPolicy`'s `ignoreTracer` parameter, passed by
`loadProgram`, with a `JitTier/Resolve` row (an injected `TracerPid` of 1 with `ignoreTracer` gives
`On`). Calibrate the loop count once on the development machine so mode 1's loop takes
1-3 s at `-O0` (measured with `time`, unloaded, recorded in "Notes"). Run `run-eco-run-tests` once
red against a build where `CodeMapListener::objectLinked` skips objects named `eco-hot-*` (a local
edit, never committed; it shows `crash-in-hot` and `perf-map-tier` can fail), then once green.

**Step 5. Docs and the invariant** (texts below).

**Step 6. Gates** (below).

## Tests

### Unit (`test/jit/JitToolingTest.cpp`, `build/test/test --filter JitTooling`)

| case | what it shows |
|---|---|
| `loweringMarks` | no engine: a child registers a compile-kind thread, `noteCrashReporterLowering("f", TierUp)`, raises `SIGSEGV`: first line ends `on a JIT compile thread while lowering f (tier-up)`; a second child marks another compile thread parked (`noteCrashReporterParked("injected")` after `noteCrashReporterLowering("g", TierUp)`) then crashes on the main thread: the list has `parked after LLVM error: injected (while lowering g, tier-up)`; with `Speculative` both say `speculative` as before; with `Demand` neither mark appears |
| `tierBodiesInCodeMap` | engine, tiering forced, a code-map listener (`makeCodeMapListener`) and a recording listener: after the tier work, for every tiered function `f`, `findJitCode` at the recorded address of `__eco_hot.f` returns a range named `__eco_hot.f`, at `__eco_body.f` one named `__eco_body.f`; every tier-1 object event is named `eco-hot-<head>` and arrived before `tierPublished` counted its unit |
| `tierCrashInHot` | program: `main` counts its calls in `@calls`; first call `probe(1)`, later calls `%r = probe(0)` then store `%r + 1` to `@calls` and return it (`probe` `noinline`, its own unit; the call is not in tail position, so `-O2` cannot make it a sibling call and drop main's frame). The child calls `entry()`, waits for the tier work, calls `entry()` again: the report's `#0` is `__eco_hot.probe+0x.. [jit]` and `#1` is `__eco_hot.eco_main+0x.. [jit]` (the second `entry()` entered tier 1 through main's redirected slot) |
| `tierCrashInColdAfterRedirect` | program: first call of `main` runs `spin()`, which loops until a volatile load of `@go` is not 0 and then loads through address 0; a later call of `main` stores 1 to `@go` and returns. The child calls `entry()` on its main thread (registered with the reporter); a helper thread waits for the tier work (`spin`'s unit and `main`'s are `Hot`), then calls `entry()`: the report's `#0` is `__eco_body.spin+0x.. [jit]` (the live tier-0 frame) though `spin`'s slot holds `__eco_hot.spin`. The helper's call reaches only published code and one global (no resolve, no allocation); that the engine tolerates a second thread in JIT code this way is **UNVERIFIED**; if not, the helper does not call `entry()` but the case drives the redirect itself (it waits for `Hot`, then sets `@go` through the address the engine's symbol lookup gives for the global, `LinkedProgram::lookup`), so the case stays and keeps criterion 1 deterministic |

The engine cases print `SKIP` when tiering resolves off for `platform`, `membarrier` or `timer`, and
fail for any other off reason. They use `ECO_FP_LEAF=0` so `#1` is shown.

### E2E (`test/eco-run/run-eco-run-tests.sh`, target `run-eco-run-tests`)

Every run: `ECO_FP_LEAF=0 ECO_JIT_UNIT_MAX_OPS=$UMIN ECO_RUN_TIER=on ECO_RUN_TIER_HOT_MS=0
ECO_RUN_PERF_MAP=1`, `"$R" -O0 --speculate=off`.

| case | passes when |
|---|---|
| `crash-in-hot` | mode 0 ends by `SIGSEGV` (`segv_ok`); first line `eco-run: crash_tier: fatal signal 11 (SIGSEGV), fault address 0x0`; `#0` is `__eco_hot.Crash_probe+0x.. [jit]` and its address lies in the perf map's `__eco_hot.Crash_probe` range; `#1` is `__eco_body.eco_main+0x.. [jit]`. A run whose map has no `__eco_hot.Crash_probe` line is retried (at most 3 runs); the result line says how many runs |
| `crash-in-cold-after-redirect` | mode 1 with `ECO_RUN_UNIT_LOG=$WORK/cold`: `#0` is `__eco_body.Crash_spin+0x.. [jit]`, its address in the map's `__eco_body.Crash_spin` range, and `cold.events.csv` has a `tier` row with outcome `hot` for `Crash_spin`'s unit (the unit id from `cold.functions.csv`). That row is written by one `write` after `publishHot` returned, i.e. after the slot stores (06 section 8), so its presence proves the redirect happened before the crash; a `__eco_hot.Crash_spin` line in the perf map would not (the listeners run before the slot stores, HEAP_105). Retried like `crash-in-hot` when the row is missing. The engine case `tierCrashInColdAfterRedirect` is the deterministic proof; it is required, not optional (see its row) |
| `perf-map-tier` | the map of the passing `crash-in-hot` run: every line matches `^[0-9a-f]+ [0-9a-f]+ .+$`; every `__eco_hot.<f>` line has a `__eco_body.<f>` line; no two lines' ranges overlap (checked with `python3 -I -c`, which parses the hex) |
| `jitdump-tier` (JITLink only) | mode 0 with `ECO_RUN_JITDUMP=1 JITDUMPDIR=$WORK/jdt`: the dump file holds `__eco_hot.` (`grep -a`), retried as above |
| `gdb-tier-off-debugger` (gdb) | `gdb -batch -ex 'handle SIG61 nostop noprint pass' -ex run` on the shipped `$R` with `ECO_RUN_TIER=on` and `--verbose`: stderr has `eco-run: tier: off (debugger)` (D16) and the program ends normally |
| `gdb-names-tier` (JITLink and gdb) | `gdb -batch -ex 'handle SIG61 nostop noprint pass' -ex run -ex bt` on `eco-run-tiertest` (`$RT`), mode 0, with `ECO_RUN_TIER_TEST_TRACED=1 ECO_RUN_TIER_TEST_SYNC=1` and the variables above set through gdb's `set environment`: the `#0` line names `__eco_hot.Crash_probe`; no retry (sync mode tiers every unit at its first demand pause) |
| `crash-compile-thread-tier` (gdb) | on `SleepRun`, `$RT`, with tiering forced (`ECO_RUN_TIER_HOT_MS=0`, no sync, so the tier job runs on a tier thread), `ECO_RUN_TIER_TEST_TRACED=1` and `--speculate=off`, gdb's first command `handle SIG61 nostop noprint pass`: `break eco::lowerUnitModule if $TIER_COND`, run, delete, `signal SIGSEGV`: the first `eco-run:` line matches `^eco-run: internal error: fatal signal 11 \(SIGSEGV\) on a JIT compile thread while lowering .* \(tier-up\)$`; gdb saw the process end by `SIGSEGV` |
| `crash-parked-listed-tier` (gdb) | as the last, plus `call (void)eco::run::noteCrashReporterParked("injected")` before the signal: the list has `parked after LLVM error: injected \(while lowering .*, tier-up\)$` |
| `crash-tier-facts` (gdb) | as `crash-compile-thread-tier`, with `break eco::buildSplitFacts if $TIER_COND`: the first line matches `^eco-run: internal error: fatal signal 11 \(SIGSEGV\) on a JIT compile thread while lowering <tier split facts> \(tier-up\)$` |

`$RT` is `eco-run-tiertest`, passed to the script as `ECO_RUN_TIERTEST=<path>` by the
`run-eco-run-tests` target, which gains a dependency on it (one link, 06.5); run by hand without
it, the four `$RT` cases print `SKIP` with the reason.

Every existing tooling case stays green unchanged except for the added `handle SIG61` line in
each gdb call. They run with tiering off: the script unsets `ECO_RUN_TIER*` (05), and before step
10 off is the default anyway. From step 10 on, an `--optimize` run tiers by default, so step 10
audits the script's level arguments (10, step 3a); the cases here pass `-O0` or no level, which
step 10 leaves untiered.

## Acceptance criteria

1. `crash-in-hot`, `crash-in-cold-after-redirect`, `JitTooling/tierCrashInHot` and
   `tierCrashInColdAfterRedirect` pass: a crash in tier-1 code names `__eco_hot.<f>`, a crash in a
   live tier-0 frame after the redirect names `__eco_body.<f>`.
2. `perf-map-tier`, `jitdump-tier` (JITLink), `gdb-names-tier` (JITLink with gdb),
   `JitTooling/tierBodiesInCodeMap` pass.
3. `crash-compile-thread-tier`, `crash-parked-listed-tier`, `crash-tier-facts`,
   `gdb-tier-off-debugger`, `JitTooling/loweringMarks` pass; the
   existing `crash-compile-thread`, `crash-compile-thread-speculative`, `crash-parked-listed`,
   `parkedListed`, `parkedOnlyWhenParked` pass unchanged.
4. Tier-0 objects and AOT objects byte-identical to the step's start (this step changes no
   lowering).
5. SYS_011 amended (six fields); `docs/eco-run.md` and `docs/options.md` updated; every gate leg
   green.

## Invariants and documentation

**SYS_011** (`EcoRunCrashReport`), amended (no `;` added; six fields kept):

- Replace "A crash on a compile thread is reported as an internal error naming the function being
  lowered and marked (speculative) when 06 was lowering it ahead of its first call, a flag copied
  into the thread's slot by the unitBegins hook because the handler reads no thread_local." by "A
  crash on a compile thread is reported as an internal error naming the function being lowered and
  marked (speculative) when 06 was lowering it ahead of its first call or (tier-up) when tiering
  was lowering it again at the tier-up level (HEAP_106), a kind copied into the thread's slot by
  the unitBegins hook because the handler reads no thread_local. The tier split facts build is
  named <tier split facts> with the (tier-up) mark, and a crash on the tiering monitor thread is
  reported as an internal error on a JIT compile thread with no function named."
- Replace "is listed after the backtrace as parked after LLVM error with the reason." by "is listed
  after the backtrace as parked after LLVM error with the reason, the function and its kind
  (speculative or tier-up)."
- Replace "The JIT code map grows while the program runs (one segment per object the engine links
  or announces, published before the object's slots) and is read without a lock." by "The JIT code
  map grows while the program runs (one segment per object the engine links or announces, tier-1
  objects included, published before the object's slots are stored or redirected, and never
  retired while JIT code can run, so a frame of a tier-0 body still live after its slot was
  redirected is named) and is read without a lock. JIT frames print raw: __eco_body.<n>+0x.. [jit]
  in tier-0 code and __eco_hot.<n>+0x.. [jit] in tier-1 code."
- The pinned-tests sentence gains "crash-in-hot, crash-in-cold-after-redirect, perf-map-tier,
  crash-compile-thread-tier, crash-parked-listed-tier, crash-tier-facts" and the test binary's "loweringMarks,
  tierBodiesInCodeMap, tierCrashInHot and tierCrashInColdAfterRedirect".

**`docs/eco-run.md`, "Crash reports".**
- `[jit]` bullet: "JIT-compiled code. A function `f`'s code is `__eco_body.f`; with tiering on, a
  function whose unit was compiled again at `-O2` because it was hot also has `__eco_hot.f`. A
  backtrace can show both: a call that started before the switch keeps running in
  `__eco_body.f` until it returns, and only calls made after the switch enter `__eco_hot.f`."
- `[jit stub]` bullet: "... one jump to `__eco_body.f`, or to `__eco_hot.f` once tiering switched
  it (or to the lazy compiler before the first call)."
- The compile-thread first line: "... ending in ` (speculative)` when the unit was being compiled
  ahead of its first call, or ` (tier-up)` when it was being compiled again at `-O2` because it was
  hot."
- The parked line: "... names each compile thread that speculation or tiering parked, with the
  function it was compiling and which of the two it was."

**`docs/eco-run.md`, "Profiling and debugging".** After "Frames show as
`__eco_body.<function>`.", add: "With tiering on, a hot function also shows as
`__eco_hot.<function>`, its `-O2` code; its time is split between the two names (calls that began
before the switch finish in `__eco_body`). Add the two lines to see the function's whole time."
In the gdb paragraph, "gdb stops briefly at each registration, once per unit" becomes "... once
per unit, and once more for each unit tiering compiles again", and after it: "A program started
under gdb or lldb does not tier (`--verbose` says `tier: off (debugger)`), so its backtraces show
only `__eco_body.` frames. Attached later, the debugger sees eco-run's sampling signal 61: gdb
`handle SIG61 nostop noprint pass`, lldb `process handle SIG61 -s false -p true -n false`." (05
writes the same two commands in its debugging paragraph; this section links to it, not a second
copy.)

**`docs/options.md:465`** (`ECO_RUN_PERF_MAP`): "stubs are `<f>`, bodies `__eco_body.<f>`, and
`__eco_hot.<f>` for code tiering compiled again".

**Comments:** `JitTooling.cpp`'s file comment ("each unit when it links, before any slot points
into it") gains "and each tier-1 object before its slots are redirected (HEAP_105)";
`JitDebugRegistration.cpp`'s ("on the compile thread that links it") gains "tier-1 objects on the
tier thread that links them, while the program runs".

`design_docs/theory/backend/native-drivers.md:98` ("Every object the engine links or announces
passes one listener before its slots are published") is step 10's to update with the series; this
step proposes the clause "or redirected" there (Index issues 3).

## Gates

Per the index, Part 5 "Gates per step", each once, output to a file under `/tmp/ecorun/tier/08/`:

1. The new tests red, then green.
2. `build/test/test` (JIT E2E and the `test/jit` unit tests), `build/test/stress-test`, one
   tiny-nursery `stress-test` run.
3. `run-eco-run-tests` (all cases, the new ones included).
4. AOT objects hash-identical to the step's start.
5. Forced legs: the engine legs with `ECO_RUN_TIER=on ECO_RUN_TIER_HOT_MS=0`
   (`ECO_RUNNER_FLAGS=--tier=on`) on the test build with `ECO_RUN_TIER_TEST_SYNC=1` (index Part 5,
   R-B), once under `ECO_GC_WALK_CHECK=1`, each program passing "tier-1 code ran" (`tierEntries
   >= 1`, `tierFirstCallsTier0 == 0`; `tier_eligible=0` exempt and listed); the one drain-at-exit
   leg (`ECO_RUN_TIER_TEST_DRAIN=1`, `tierPublished >= 1`); the release binary forced without
   drain once.
6. If step 3 changed `EcoJIT.cpp`: `jit-tier-tsan` (03, 05) once.

`full`, Gate B2, `run-jit-run-e2e-gc`, `ECO_HEAP_VALIDATE`, `--target bootstrap`, the static musl
check, Mac and Windows only on the user's go; owed gates make this plan land `partial` with
`remaining` naming them. No file under `runtime/src/allocator/` changes.

## Risks and fallbacks

| risk | sign | what to do |
|---|---|---|
| 03's fresh-page links bypass the link plugins | `jitdump-tier` / `gdb-names-tier` fail | step 3 |
| the E2E tier-up is late on a loaded machine | retries used up, `tier-up never in time` | the engine cases are the deterministic proof; raise the loop count once and record why (never mid-gate) |
| tier-1 `eco_main` inlines `Crash_probe` (leaf import copy) | `#0` is `__eco_hot.eco_main` | `ECO_SPLIT_IMPORT_LEAF_MAX_OPS=0` in the cases (Design 4) |
| perf users read two names per hot function as two functions | user reports | the docs paragraph; no tool change (raw names are the contract) |
| a crash inside the sampler's handler (05) on the mutator | report's `#0` is `[eco-run, nearest export]` | as for any runtime crash; out of scope |
| the parked wording before this step lands | between 06 and 08 a tier-job park reads `speculative` | tiering is off by default until 10; 08 lands before 09 |
| `findJitCode`'s newest-first linear scan grows by the tier objects (about 850 on a self-build against about 37,000 tier-0 units) | none: the crash path only | none |

## Contract changes

Applied to the index on 2026-12-18 (review DD1 and E, Part 10): `LoadOptions` /
`LazyEngineOptions::tierIgnoreTracer` and `resolveTierPolicy`'s defaulted last parameter `bool
ignoreTracer = false` (05's function, changed by this step). `CrashLoweringKind` and
`noteCrashReporterLowering` are in index 3.1 (R32).

## Open questions for the master

Ruled in the index, 2026-12-18 (Part 9):

1. **The stub's current target in the crash report:** no; not planned.
2. **The bounded-retry E2E:** accepted beside the deterministic engine cases; no "wait for tier
   work" switch (the test build's drain runs at exit, too late for a crash in the middle of a run).

## Index issues

1. Which tools are `objectLinked` events: resolved in the index, 2026-12-18 (and with 03's single
   fresh-page mechanism the plugins see tier links on the same layer).
2. The compile-thread mark and the parked list (`CrashLoweringKind`): resolved in the index,
   2026-12-18.
3. `native-drivers.md:98`: resolved in the index, 2026-12-18 (in 10's docs list).
4. How a crash inside tier-1 code is made deterministic: resolved in the index, 2026-12-18.

## Notes

Step 0, read in the code on 2026-12-19:

- One `ObjectLinkingLayer`; tier-1 links go through `linkObject` and `publishLinked`, so the
  listeners and the link plugins see them. Step 3 of this plan was not needed.
- `LowerReason::TierUp` is 4 (`EcoJITTypes.h`); `lowerHot` and `publishHotUnit` call `unitBegins`
  and `unitEnds` with it set; tier jobs run on the scheduler's compile threads, which run
  `threadStarted`; `absorbableLowerReason` covers `TierUp`.
- The detector under `--tier=on` is `count-loops` (U6): no signal, no timer and no tracer probe, so
  a program started under gdb tiers. `TierOff::Debugger` arises only for a detector that samples
  (`ECO_RUN_TIER_TEST_DETECT=sample`, test hosts).
- The eco-run pipeline takes a module of `llvm.func` only. Whether `passthrough = ["noinline"]`
  alone keeps a leaf out of a tier-1 caller was not tried: the engine cases set
  `ECO_SPLIT_IMPORT_LEAF_MAX_OPS=0`, and in the script cases the caller stays in tier-0 code.
- `crash_tier.mlir`'s loop count is 10^9: 1.4 s at `-O0` on the development machine (one run,
  unloaded).

## As built (2026-12-19)

As designed, with these differences.

1. **No `tierIgnoreTracer`, no `ECO_RUN_TIER_TEST_TRACED`, no change to `resolveTierPolicy`.**
   Since step 07 a default tiered run makes no tracer probe, so the gdb cases tier on the shipped
   `eco-run` as they are. The tracer behaviour itself is unchanged.
2. **The gdb cases test what is true now.** `gdb-names-tier` runs the shipped `eco-run` under gdb
   with tiering forced: `--verbose` says `tier: on`, `bt`'s `#0` is `__eco_hot.Crash_probe` and
   `__eco_body.eco_main` is in the backtrace (bounded retry, as `crash-in-hot`).
   `gdb-tier-off-debugger` runs `eco-run-tiertest` with `ECO_RUN_TIER_TEST_DETECT=sample`:
   `tier: off (debugger)` and a normal end. `crash-compile-thread-tier`,
   `crash-parked-listed-tier` and `crash-tier-facts` run the shipped `eco-run` on
   `crash_tier.mlir` (not `SleepRun`, not the test host). The script's gdb calls already passed
   `handle SIG61 nostop noprint pass` (step 05).
3. **`crashLoweringKindFor(LowerReason)`** (`JitTooling.h`, constexpr) is the one mapping from
   the engine's reason to `CrashLoweringKind`; eco-run's `unitBegins` hook and the test binary's
   use it. `CrashLoweringKind`'s underlying type is `unsigned char` (the header includes nothing).
4. **`kTierSplitFactsName`** = `"<tier split facts>"` (`EcoTiering.h`); `LazyEngine::prepareTier`
   sets the mark with a scope guard around `buildSplitFacts` only (not when the base level's
   facts are reused).
5. **Engine tests.** One fixture (`kTierCrash`) serves the three engine cases; `main` chooses the
   path by its call count. `tierCrashInColdAfterRedirect` uses the plan's fallback: a helper
   thread waits until `spin`'s unit is `Hot` and then stores to `@go` through the address
   `lookupAll` gives; no second thread enters JIT code. `tierBodiesInCodeMap` checks "in the code
   map when the next listener is told" instead of "before `tierPublished` counted the unit" (a
   listener must not read scheduler state from inside a link). The cases set
   `ECO_SPLIT_IMPORT_LEAF_MAX_OPS=0`.
6. **Script cases.** `crash-in-cold-after-redirect` also requires the `__eco_hot.Crash_spin`
   perf-map line; `jitdump-tier` requires both names of `Crash_probe` in the dump. Mode 0 of the
   fixture passes `Crash_spin`'s result (0) to the second `Crash_probe` call. The cases are
   skipped in the forced `tier` leg (they set their own variables). The "red" run against a
   listener that skips `eco-hot-*` objects was not made (U7); the four map-reading cases were seen
   failing once for another reason (the perf map of the wrong pid was read).
7. **Third prefix (phase 8.5).** No tooling code names a body prefix. `perf-map-tier` asserts a
   `__eco_body.<f>` line for every `__eco_hot.<f>` line and nothing about other names;
   `tierBodiesInCodeMap` looks only at the two names of each function it expects.
8. **Docs.** `docs/eco-run.md` says a program under gdb tiers and what that means for
   breakpoints set by name, in place of the plan's "does not tier (`tier: off (debugger)`)".
9. **`unitBegins` with a name that is no function.** The facts mark made
   `JitTier/FatalBeforeBackendEnds125`'s test hook fire in the facts build; the hook now skips
   `kTierSplitFactsName`. `CompileThreadHooks::unitBegins`'s comment names the case.

Tests and figures: `/tmp/ecorun/tier-build/reports/step08.md` (JitTooling 10 / 10, `--filter Jit`
186 / 186, `run-eco-run-tests` and `-tiered` 137 / 0 failed, tier-0 and AOT hashes equal; tiered
self-compile 105.40 s, with the perf map 105.42 s and 4,192 `__eco_hot.` lines).
