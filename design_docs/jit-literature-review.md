# JIT techniques for `eco-run`: a literature review

Written 2026-12-20. Six parallel research strands surveyed published work and shipped systems
(JVM above all, plus .NET, V8, JavaScriptCore, SpiderMonkey, Wasm engines, Android ART, HHVM,
Erlang/BEAM, Julia, Racket, Guile, Lean, Koka, GHC, Truffle/Graal, PyPy, LuaJIT, LLVM PGO/BOLT/
Propeller) and mapped what they found onto `eco-run` as it stands on this date (plans
`plans/eco-run-jit*.md` and `plans/eco-run-tiering*.md`).

The question asked: which techniques would make eco's JIT faster, in start-up time and in eventual
run-time performance; in particular (1) storing profiling data between runs and using it for
better lowering choices, (2) branch profiles and branch hints, (3) committing to the single target
a multi-target call site actually uses, safely, and so on.

Numbers quoted below are the cited authors' own, on their machines and workloads; they are
evidence for direction and order of magnitude, not predictions for eco. eco's own measurements are
not repeated here: where an argument depends on one, the plan that holds it is named. Items marked
**UNVERIFIED** were taken from search snippets, abstracts or memory, not read in a primary source.

**A naming clash.** In `eco-run`, "speculation" already means *speculative lowering* (lowering a
unit before its first call, `EcoSpeculation.h`, plan 06). The speculation of the JIT literature
(guessing a value or call target and guarding the guess) is a different thing. This document calls
the latter **guarded devirtualization** or **guarded inlining**; a plan that adopts it should keep
the two names apart.

---

## 1. Summary

### What the literature agrees on

1. **Start-up is won by not doing work, not by doing it faster.** Every mature system that cut
   start-up sharply did it by caching the up-front work of a previous run: Leyden's AOT cache
   (JEP 483: −42 % start-up), Julia pkgimages (time to first execution 10-140x lower), V8's code
   cache, .NET ReadyToRun, OpenJ9's shared classes cache (−52 % on Quarkus). Faster baseline
   compilers matter less than skipping work, and an interpreter only helps when the input is
   ready to execute and compilation is the bottleneck.
2. **Profiles are carried across runs.** HotSpot (JEP 515 profiles, JEP 544 code), OpenJ9, Azul
   ReadyNow, .NET static PGO, Android ART (cloud and baseline profiles), HHVM Jump-Start all persist
   profiles and often code. All of them keep profiling in the new run, so a stale profile only
   costs performance.
3. **Steady-state gains come from inlining and what inlining enables** (escape analysis,
   allocation removal, constant folding), not from replacing an indirect call by a direct one
   (C2 developers, V8 Wasm, .NET 8). Guarded inlining at call sites that are polymorphic in
   principle and monomorphic in practice is the single most productive use of run-time feedback.
4. **A guard needs no deoptimization when the slow path is semantically complete.** .NET's guarded
   devirtualization falls back to the ordinary call in the same method, with no deopt. Full deopt
   buys more (V8 Wasm: 1.19x without, 1.59x with, on microbenchmarks; 1-8 % on real
   applications) at a large implementation cost.
5. **Functional-language JITs mostly failed against a strong AOT baseline** (BEAMJIT, Lambdachine,
   HiPE's sequel); the ones that lasted are narrow: a template JIT fed by AOT type facts (BeamAsm),
   native-code caching (Julia), per-closure cloning (Truffle splitting).

### What follows for eco

eco is closed-world, monomorphized and pure. Most of what dynamic-language JITs discover at run
time (types, shapes, most call targets) eco knows statically, and purity removes the hardest part
of speculation (rebuilding state when a guess fails). So:

- the JIT's distinctive advantages are **profiles of this run without a training run**, and
  **adaptivity** (re-lowering when behaviour changes);
- nearly every profile-driven technique below would also work **offline, for AOT** (`eco make
  --optimize` fed with a profile of a previous run). Several are worth doing on both sides with one
  profile format;
- the start-up problem is the **up-front whole-program pipeline**, which no technique of the lowest
  tier touches (plan 13, open question 3, and its measurement notes; plan 07's phase table).

### Ranked recommendations

Start-up (time to `main`, time to first output, short runs):

| # | Technique | Precedent | Payoff | Cost |
|---|---|---|---|---|
| S1 | **Whole-program manifest**: key on a digest of the input MLIR + build ID + lowering options; store the unit plan, stub layout, data unit and every unit's cache key; on a hit skip parse, verify, pipeline and the per-unit key digest; parse and run the pipeline only on the first miss, in the background | Leyden AOT cache, V8 code cache, Julia pkgimages, R2R | highest on warm runs | moderate-high |
| S2 | **Persisted per-unit profile**: first-call order, hotness, sampler hits, keyed by unit content digest; next run lowers known-hot units at O2 at once, seeds speculative lowering and prefetch in first-call order | JEP 515, ART speed-profile, Jump-Start, V8 compile hints | high | low |
| S3 | **Preload cached tier-1 (O2) objects for units the profile says are hot** (no O0 lowering, no tier-up) | JEP 544, OpenJ9 dynamic AOT, Azul Compile Stashing | high | low-moderate, after tiering 07 |
| S4 | **Cut the per-unit fixed cost of LLVM**: TargetMachine and pass pipelines reused per thread, verifier off, count FastISel fallbacks on statepoint calls, merge tiny units | Engelke & Schwarz (LLVM "substantially faster when tuned") | high on cold runs | low |
| S5 | One pack file per program, ordered by first-call order, instead of a file per entry | ART startup profiles (DEX layout) | medium | low |
| S6 | Lazy (per-unit) whole-program pipeline: whole-program summaries up front, per-function lowering on demand | Wasm lazy compilation, V8 lazy functions | high on cold runs | high; reverses contract 1 |
| S7 | Faster tier-0 back end (TPDE, copy-and-patch) | Liftoff, Sparkplug, Winch, TPDE | medium | high; no statepoint support |

Run time (steady state and medium runs):

| # | Technique | Precedent | Payoff | Cost |
|---|---|---|---|---|
| R0 | **Measure first**: dynamic share of calls still going through generic apply after lambda-set specialization; per-allocation-site survival; branch skew of `case` | (eco) | decides R1-R6 | low |
| R1 | **Lambda-set dispatch**: at a generic call site with a known lambda set, switch on the closure's descriptor, one arm per member calling its `$cap` directly (inlinable), default arm = today's generic sequence. Not a guess, so no profile needed; a profile only orders arms and picks which to inline | defunctionalization (MLton), JSC `CheckExecutable` | high | low; helps AOT too |
| R2 | **Guarded inlining at tier 1**: per-site target feedback from O0 code; hot unit re-lowered at O2 with `if desc == D then inline $cap_D else generic`; miss counters; re-lower with back-off; mark megamorphic for good | .NET GDV (no deopt), C2 bimorphic inlining, V8 Wasm speculative inlining | high on higher-order code | medium |
| R3 | **Branch profiles → branch weights**: edge counters (spanning-tree placement) in O0 unit code, matched to the O2 re-lowering by (function, terminator ordinal) and checked by a CFG hash; never-taken `case` arms marked cold; switch peeling; MachineFunctionSplitter | HotSpot MDO, .NET Dynamic PGO, LLVM PGO, CSSPGO pseudo-probes | 2-8 % on `case`-heavy code | low-medium |
| R4 | **Partial escape analysis / allocation sinking** after R1-R2's inlining, in eco-dialect MLIR before RS4GC | Graal PEA (ScalaDaCapo +10.4 %, up to +33 %), C2 allocation merges, .NET 10 | high on allocation-heavy code | high; AOT too |
| R5 | Allocation pointer in a register, or the TLS base hoisted once per function, in JIT code | OCaml r15, GHC Hp in r12, V8 pinned roots | medium (part of the JIT-vs-AOT gap) | low-medium; plan 12 heads this way |
| R6 | Call-site counts decide which callees a hot unit copies in (profile-guided inlining across units); C3 ordering of tier-1 objects in the slab | HotSpot inlining, C3/hfsort, BOLT | potentially largest; layout 2-8 % | high / medium |
| R7 | Per-allocation-site lifetime profile → pretenuring of sites with ≥ 90 % survival | V8 Memento Mori (Splay x3, most benchmarks 0), ROLP | 0 to x3, workload-dependent | medium; old→young edges |
| R8 | **Restart from entry** as eco's deopt: a failed guard tail-calls the unguarded version of the function with its original (or loop-carried) arguments | (inferred from purity; Deoptless is the nearest published idea) | enables R2/R4 where merges hurt | low-medium |

Not recommended (Section 9): full LLVM deoptimization with frame reconstruction, an eco-dialect
interpreter, tracing JITs, process snapshots, memoization of pure calls, Perceus-style reuse inside
the JIT.

---

## 2. The three questions, answered

### 2.1 Store profiling data between runs and use it for better lowering choices?

**Yes; it is the most consistently adopted technique in the survey, and cheap in eco.**

What others do:

- **HotSpot / Leyden.** A training run writes an AOT cache (`-XX:AOTCacheOutput`), production runs
  read it (`-XX:AOTCache`). JEP 483 caches loaded and linked classes (Spring PetClinic 4.486 s →
  2.604 s, −42 %); JEP 515 (JDK 25) adds method profiles, "so that the JIT can start compiling
  sooner" (19 % on its example, 2.5 % larger cache); JEP 516 (JDK 26) caches heap objects; JEP 544
  (AOT code compilation, targeted at JDK 28, not in a released JDK yet) stores C1/C2 code: 50-70 %
  less start-up without AOT code, 65-80 % with it, on five framework applications. Profiles in the
  cache "do not prevent additional profiling during production runs". The cache is valid only for
  the same JDK, CPU architecture and class path; AOT code also checks CPU features
  (JDK-8377319). If AOT code cannot be used, the JVM interprets and JIT-compiles as usual.
- **OpenJ9** stores relocatable AOT code in its shared classes cache, validates it against class
  chains (the class shapes it was compiled against) and the Symbol Validation Manager, and
  JIT-compiles instead on any mismatch (Quarkus start-up −52 %, RSS −19 %). JITServer adds a
  remote AOT cache (start-up up to −58 %, warm-up up to −87 %; ATC'22, slide numbers
  **UNVERIFIED**).
- **Azul ReadyNow** records compilation **and deoptimization decisions** and replays them, so a
  later run avoids deopts already seen; Compile Stashing also saves native code (up to −80 %
  compile time, vendor claim, **UNVERIFIED**).
- **.NET**: ReadyToRun code is tier 0 and is re-jitted when hot; static PGO (MIBC) data is matched
  by "token, hash, and IL size" and the JIT must make stale counts consistent before use.
- **Android ART** compiles only profiled methods (`dex2oat --compiler-filter=speed-profile`), and
  recompiles only when the profile grew meaningfully (≥ 20 % new methods and ≥ 50 classes /
  100 methods). Baseline Profiles shipped by the developer give "about 30 % faster code from first
  launch"; startup profiles that order the DEX file add about 15 %.
- **HHVM Jump-Start** (CGO 2021): about 2 % of servers ("seeders") profile, serialize, and the rest
  compile optimized code at once: warm-up capacity loss −54.9 %, steady state +5.4 %.
- **V8** caches code after top-level execution, so it includes lazily compiled functions (compile
  time −20-40 %); explicit compile hints move marked functions to background threads.
- **LLVM PGO** matches a function's profile by name and CFG hash and drops mismatches;
  CSSPGO pseudo-probes detect staleness by checksum, `-salvage-stale-profile` and BOLT's stale
  matching (`-infer-stale-profile`) recover some of a stale profile (BOLT: up to 0.8 of the
  benefit when most of the profile is stale).

What eco should store, keyed so that validation is free: **per unit, by its content digest** (the
key the object cache already computes; plan 13 Design 4):

- first-call order (or a timestamp relative to `main`);
- whether the unit became hot (the tiering detector's verdict) and its sampler hits;
- later: branch edge counts (R3), call-site target histograms (R2), allocation-site survival (R7).

An edited unit has a new digest and simply has no profile, exactly like jaotc's fingerprints or
OpenJ9's class chains, but at unit granularity. Merge across runs with decay; rewrite the file only
when it changed meaningfully (ART's thresholds). Keep the in-run sampler and detector running, as
JEP 515 does: since eco has no deopt, a wrong profile can only cost idle-thread CPU or choose a
lowering level, never correctness.

How run N+1 uses it:

1. **Lower known-hot units at O2 directly** on first call (or ahead of it on idle compile threads),
   skipping the O0 lowering and the later tier-up. With tiering 07's cache of hot objects, **link
   the cached O2 object** instead (JEP 544, OpenJ9, Compile Stashing). This relaxes tiering 07's
   current rule that a cached O2 object is used only once its unit is hot *in this run*.
2. **Seed speculative lowering and cache prefetch in first-call order** (plan 13 Design 10.3 left
   "seeding" as an option to be built only on an estimate; the literature says build it).
3. **Order the pack file or the slab** by first-call order (ART startup profiles).

The design decision this needs from the user: `plans/eco-run-tiering.md` currently scopes hotness
as "static and in-run only". Persisting it changes that scope.

Risks the literature names: phase behaviour (start-up-hot ≠ steady-state-hot: record both),
input-dependent profiles (GraalVM's PGO docs: a contradicting profile can be "counter-productive";
merge runs and cap weights), and CPU features in the key (JDK-8377319).

### 2.2 Detect commonly taken branches and add branch hints?

**Yes. eco is unusually well placed for it; expect 2-8 % on `case`-heavy code, little elsewhere.**

How profiles are collected elsewhere:

- **HotSpot**: the interpreter and C1 tier 3 fill a per-method MethodData object (taken / not
  taken per branch, receiver types per call). Tier 3 was reported 35 % slower than tier 2 (old
  slides, **UNVERIFIED** on current JDKs). C2 prunes never-taken branches into uncommon traps;
  about 20 % of those traps were found "superficial" (JDK-8287385), and after `PerMethodTrapLimit`
  (100) traps C2 stops pruning.
- **.NET Dynamic PGO** instruments tier 0 (block or edge counts), fills gaps with a synthetic
  profile, and uses a "scalable approximate counter" because racy increments lost 8x of the counts
  in a multithreaded test and atomic ones were 20x slower. Bing: −13 % CPU per query.
- **Ball-Larus** edge profiling: counters only on edges outside a (maximum) spanning tree of the
  CFG; the rest follow from flow conservation. Roughly halves the counters.
- **Sampling** (AutoFDO, LBR): 85 % of instrumented PGO's gain at near-zero cost, but needs
  hardware branch records (not exposed in many VMs; AMD only from Zen 3) and `perf` privileges.

How profiles are used: `branch_weights` metadata feeds branch probability and block frequency;
MachineBlockPlacement chains the likely successors; a switch case with more than 66 % probability
is peeled into a leading compare (`-switch-peel-threshold`); MachineFunctionSplitter moves cold
blocks out of line (clang bootstrap +2.33 %, iTLB misses −31.7 %); function ordering with C3
(+2.9 % over Pettis-Hansen) and post-link layout (BOLT up to 7-8 % on top of PGO + LTO; Propeller
1.1-8 %).

Why eco is well placed:

- **Both tiers start from the same unit module.** `EcoUnitLowering.h` clones a tier-1 unit from the
  same frozen module with its members in the same order, so before optimization each function has
  the same branches in the same order at O0 and O2. A counter maps to its branch exactly by
  (function name, terminator ordinal, successor index), checked by a per-function CFG hash. No
  sample-profile matching, no pseudo-probes. A hash mismatch means "no profile", never an
  approximate match.
- **The counter mechanism exists**: `addUnitCounters` (CGEN_108, `EcoUnitCounters.h`) already puts a
  per-unit counter in a counter page in the slab, incremented by tier-0 code and read by the
  monitor. Branch counters can share the page and its rules. Elm code runs on one thread, so plain
  increments are exact (the .NET counting problem does not arise).
- **Static guesses are poor for Elm.** `Nil` is an embedded constant, not null, so LLVM's "null is
  unlikely" heuristic never applies; before self-recursion becomes a loop there is no loop-exit
  heuristic either. List recursion is guessed 50/50 when the real ratio is n:1. The "value profile"
  of a `case` is just the per-arm count of its tag switch; no separate value profiling is needed.

Design sketch: insert edge counters after MLIR → LLVM IR translation of the O0 unit, before RS4GC
and optimization (`llvm/Transforms/Instrumentation/CFGMST.h` is in the local LLVM), skipping
branches that already carry eco's static slow-path weights (GC checks, allocation). At tier-up,
set `branch_weights` on the same ordinals (or on the cloned LLVM-dialect ops, whose `llvm.cond_br`
and `llvm.switch` accept the attribute). Without deopt eco cannot prune an arm into a trap, but it
can weight a never-taken arm as cold so it is split out of line; require a minimum sample count
(like `-mfs-count-threshold`), because a unit is re-lowered once and cannot correct a phase change.

Counter cost at O0 is estimated at 2-10 % (**UNVERIFIED**) and lasts only until tier-up. Cheap
extras once counts exist: static front-end hints (`Cons` likely in self-recursive list functions)
that also help AOT, checked against the profile; LBR sampling only as an offline cross-check.

### 2.3 A call site that could call several functions but only ever calls one: commit to it safely?

**Yes, and purity makes it safe without deoptimization.** The generic closure call
(`eco.papExtend` → the fast edge → `eco_apply_closure_eval`, `design_docs/theory/closures-and-calls.md`)
is semantically complete for every closure. So a guard that checks the guess and, on failure, runs
the existing generic sequence in place can never be wrong, only slower:

```
if (closure->descriptor == &desc_D && packed_word == expected)
    <inline $cap_D(captures, args)>        // or a direct call through D's slot
else
    <today's generic sequence>             // cold block
```

This is exactly .NET's guarded devirtualization (on by default since .NET 8: an interface call
microbenchmark 1.643 ns → 0.052 ns; a delegate call with loop cloning 16.5 µs → 2.3 µs; average
about 15 % across 4,600 benchmarks for Dynamic PGO as a whole), whose fallback is the ordinary
call with no deopt.

What to guard on: the closure's **descriptor** (code identity), not the closure object. JSC's DFG
guards closures with `CheckExecutable` when the function object varies but its code does not; V8
records the `FeedbackCell` (the closure family) when targets differ but share one function literal.

What eco must record (per-site **target feedback**):

- a stable site id stamped in the MLIR so O0 and O2 lowering agree;
- per site, V8's states: uninitialized → monomorphic (descriptor + count) → polymorphic (up to 4)
  → megamorphic (misses only); .NET keeps a 32-entry reservoir sample per site;
- filled by tier-0 code (a load, compare, store at each generic site), or by the runtime's generic
  apply keyed by return address (misses fast-edge hits), or by sampling call edges from the hot
  sampler (Ř: under 3 % overhead, but only hot edges; signal-handler safety of a frame-record walk
  unchecked).

Policy and thrash control:

- guard only a **dominant** target (C2 inlines one receiver at ≥ 90 %; **UNVERIFIED** default);
  inline up to 2-4 targets for polymorphic sites (C2 bimorphic, V8 up to 4, .NET optionally 3);
- count misses in the cold path; when misses exceed a threshold relative to unit entries, re-lower
  the unit with the new histogram and redirect its slot (old bodies stay valid, as tiering already
  requires); back off exponentially (JSC jettisons after 100·2^R exits) and mark a site
  megamorphic for good after a few rounds (C2's per-method trap limits; Graal's `SpeculationLog`).
  JDK-8374307 (a deopt storm from misaligned limits, fixed January 2026) shows how easy thrash
  control is to get wrong;
- because a wrong guess costs one compare and a cold branch, low thresholds are acceptable.

**Before any of this: lambda-set dispatch (R1).** Where the compiler already knows the lambda set
of a generic site, a switch on the descriptor with one direct (inlinable) arm per member, plus a
default arm with the generic sequence, is not a guess at all and needs no profile. A profile then
only orders arms and decides which to inline, bounding code growth. This helps AOT as much as the
JIT and should come first.

**When the merge after the guard hurts** (the slow path rejoins and kills facts the fast path
established, which is why V8's deopt version reached 1.59x against 1.19x), eco has a cheap
alternative to deoptimization, **restart from entry** (R8): the failed guard tail-calls the
unguarded version of the *same function* with its original arguments, or, inside a self-recursive
loop, with the current loop-carried arguments. In Elm a function entry (and a self-tail-call loop
header) is a complete state snapshot: no mutation, no partially applied effects (effects are `Cmd`
data run by the runtime). Allocation done before the guard is just garbage. The exceptions are
`Debug.*` effects in `--debug` builds: put guards before them or treat them as barriers. This is
an inference from purity, not a published technique (Deoptless, PLDI 2022, is the nearest idea).

Full deoptimization with LLVM `"deopt"` operand bundles and frame reconstruction is not worth it
for eco (Section 9).

---

## 3. Start-up: tiers, baseline compilers, caches

### 3.1 How others structure the lowest tiers

| System | Lowest tiers | Key numbers |
|---|---|---|
| JavaScriptCore | LLInt → Baseline → DFG → FTL | time per bytecode 3.97 / 1.71 / 0.349 / 0.225 ns; DFG compiles ~4x slower than Baseline, FTL ~6x slower than DFG; interpreter chosen for start-up and memory (bytecode mapped from disk) |
| V8 (JS) | Ignition → Sparkplug → Maglev → TurboFan | Sparkplug (no IR, one pass, interpreter-compatible frames): +45 % JetStream, +41 % Speedometer over Ignition alone; Maglev compiles ~10x slower than Sparkplug, ~10x faster than TurboFan |
| SpiderMonkey | C++ interpreter → Baseline Interpreter → Baseline JIT → Warp | Google Docs load 901 → 676 ms from the Baseline Interpreter, → 633 ms from the Baseline JIT |
| HotSpot | interpreter → C1 (tiers 1-3) → C2 | start-up work moved to the AOT cache (JEP 483) |
| .NET | tier 0 (or R2R code) → tier 1 | tier-up after 30 calls, after a 100 ms window with no tier-0 JIT activity; tier-1 compiles in background slices of ~10 ms |
| V8 Wasm | Liftoff → TurboFan (dynamic tiering) | Liftoff code 18-70 % slower than TurboFan; every function compiled lazily on first call; **Liftoff code is not cached at all, because recompiling is nearly as fast as loading** |
| wasmtime | Winch → Cranelift | 37 % of Cranelift's time is Wasm → CLIF translation |

"Whose baseline compiler is it anyway?" (Titzer, CGO 2024): baseline code is 10-15x faster than an
in-place interpreter; optimizing compilers produce 2-3x faster code than baseline compilers at
about 10x the compile time; Liftoff and SpiderMonkey's baseline reuse their optimizing tier's
stack-map format for GC roots.

### 3.2 Fast code generators

- **TPDE** (2025): a single-pass LLVM IR back end, 12-19x faster than LLVM -O0 on SPEC 2017 with
  -O0-like code, works with ORC. **It supports no GC statepoints**, only the C calling convention,
  the small PIC code model, and no TLS in its own JIT mapper. eco would have to produce its own
  stack maps.
- **Copy-and-patch** (Xu & Kjolstad 2021): stencils compiled ahead of time, copied and patched;
  two orders of magnitude faster than LLVM -O0 at code generation; Deegen (2024) builds a Lua
  baseline JIT at 19 M bytecodes/s. Each eco op would need a stencil plus per-stencil stack-map
  data.
- **Cranelift** compiles only 20-35 % faster than LLVM at -O0-like quality (Engelke & Schwarz, CGO
  2024); not the order-of-magnitude option. The same paper: LLVM "can compile substantially faster
  when tuning for low compilation time".
- **LLVM FastISel and statepoints**: statepoint lowering exists only in SelectionDAG; FastISel hands
  such calls to SelectionDAG (D60182, 2019). eco's call-heavy, statepoint-heavy units probably take
  the slow path at most calls (**UNVERIFIED** for eco's LLVM; measure with
  `-fast-isel-report-on-fallback`).

### 3.3 Caches and snapshots

- Julia pkgimages (1.9): CSV 11.66 s → 0.08 s to first execution, but precompilation 10-50 %
  slower and load time sometimes higher (CSV 0.38 → 0.65 s); cold first users may be slower.
  Keys: exact match on `-g`, bounds checking, inlining; a higher `-O` may satisfy a lower request,
  not the reverse; CPU target.
- CRaC (checkpoint/restore): Spring Boot time to first operation 4 s → 38 ms (vendor figure).
  For Elm, with almost no mutable state at `main`, a process snapshot adds little beyond S1 + the
  object cache; a heap snapshot of evaluated constant thunks helps only programs with heavy
  constant setup.
- Warm-up measurement (Barrett et al., OOPSLA 2017): at most 43.5 % of (VM, benchmark) pairs
  reached a steady state reliably. Measure in fresh processes; report time to `main`, to first
  output and to exit separately; do not assume tiering makes the curve monotonic.

### 3.4 What this means for eco

The literature confirms the analysis of 2026-12-19: before `main`, eco pays for parse, verify and
the whole-program pipeline, and the object cache does not skip them (plan 13's measurement notes:
warm time to `main` barely moves). So:

- **S1 (whole-program manifest)** comes first. Its precedents are exactly V8's code cache, the
  Leyden cache, Julia sysimages and R2R. Validation is all-or-nothing on the input digest (as
  Leyden requires an identical class path), so there is no partial staleness. Plan 13's MLIR
  determinism test (step 0) already guarantees the keys it would need. It also removes the per-unit
  key digest, which plan 13 identifies as the main warm-run cost of the cache.
- **S4 (fixed cost per unit)** is the cheapest cold-run lever and should precede any new back end.
- **S6 (lazy pipeline)** is the cold-run counterpart of S1, but reverses the "pipeline up front"
  contract and requires splitting each whole-program pass into a summary and a per-function part.
- **S7 (new tier-0 back end)** is research, gated on eco generating stack maps without LLVM.
- An **interpreter** is last: JSC and SpiderMonkey show interpreters win when bytecode is ready to
  run and compiling is the bottleneck; in eco neither holds, and Lean shows the interpreter ↔
  native closure-call boundary dominates higher-order code.

---

## 4. Speculation and its safety net

Systems surveyed (details in 2.3):

- **Self**: polymorphic inline caches (median +11 %, +27 % with recompilation using their types);
  type feedback (calls /3.6, programs 1.7x faster). The inline cache *is* the profiler, at no
  extra cost ("negative cost profiling", JSC).
- **HotSpot C2**: bimorphic inlining with uncommon traps; `PerMethodTrapLimit` 100,
  `PerMethodRecompilationCutoff` 400; after too many traps a site gets a real call.
- **.NET**: guarded devirtualization for classes and delegates, fallback = normal call, no deopt.
- **V8**: JS call feedback (weak target or `FeedbackCell`); Wasm speculative inlining up to 4
  targets: 1.19x without deopt, 1.59x with, on Dart microbenchmarks; 1-8 % on real applications.
- **JSC**: OSR exit costs about 2.5 µs (DFG) / 10 µs (FTL), so speculation pays only above a
  0.9994 success probability; "diamond speculation" (fast path + slow call, no exit) is the cheaper
  alternative when guesses may fail; invalidation patches zero-size `InvalidationPoint`s.
- **Graal/Truffle**: `SpeculationLog` records failed speculations so recompiles do not repeat them;
  call targets cached up to a limit, then indirect. Deopt strategy matters at start-up (6.4 %)
  and is negligible at steady state (ECOOP 2017).
- **PyPy / LuaJIT**: failing guards grow bridges or side traces (after 200 / 10 failures).
- **LLVM**: `"deopt"` operand bundles and their stack-map records (Azul Falcon built them);
  `llvm.experimental.guard` / `deoptimize` (**UNVERIFIED**, LangRef sections not fetched).
- **Julia**: no deopt of running frames; world age + invalidation, new code on later calls. Close
  to eco's slot model.
- **Ř** (R JIT): sampling optimized code finds stale feedback at under 3 % overhead; Deoptless
  replaces deopt exits with dispatched specialized continuations.

Purity, closed world and the slot model put eco in the cheapest corner of this design space:
guards with in-place slow paths (R1, R2), re-lowering on miss rates with back-off, and restart from
entry (R8) where merges hurt. Value speculation (constant closures or captures, Truffle/JSC style)
is a later extension of the same feedback.

---

## 5. Branch and layout feedback

See 2.2. Layout results to calibrate expectations: MachineFunctionSplitter +2.33 % on a clang
bootstrap (+0.8-1.2 % on Google search; SPECint +1.6 % on 4 benchmarks, −0.6 % on 4 others);
HotColdSplitting about 5 % on Firefox; C3 +2.9 % over Pettis-Hansen, +2.0 % more with huge pages;
BOLT 2-15 % per service at Meta; Chrome PGO up to 10-15 %. eco being whole-program and
monomorphized, most of what PGO-driven inlining buys C++/Java/.NET is already done; the headroom is
layout, branch hints and the composition of hot units (R6). Tiering's own finding that object
placement cost 20 % on Bench (plan series D2) says layout matters in the slab already.

---

## 6. Functional-language JITs

| System | Outcome | Lesson |
|---|---|---|
| HiPE (AOT) | 2-3x on sequential code; no help for message-bound systems; gone after OTP 23 | the mode switch between native and interpreted code costs |
| BEAMJIT (tracing, LLVM) | up to −40 % run time, still behind HiPE; abandoned 2019 | tracing hooks slow the base interpreter; compiled code arrives after its phase |
| BeamAsm (OTP 24) | translate every instruction with templates, no IR, no tiers; estone +50 %, RabbitMQ +30-50 % msgs/s; OTP 25/26 feed AOT types into it | the cheapest JIT, fed by AOT facts, won |
| Julia | per-method-instance JIT; latency fixed by caching native code (pkgimages) and by cutting invalidations (Plots: 3156 → 118 invalidated instances) | in a closed world, invalidation cannot happen |
| Racket BC → CS | lightning JIT replaced by Chez AOT; run time "about the same"; CS interprets the outer layers of huge forms (`PLT_CS_COMPILE_LIMIT`) | interpret only cold, huge code |
| Guile 3 | template JIT from bytecode (Lightening), threshold lowered 50x | a baseline JIT is cheap when the bytecode is the IR |
| Lean 4 | IR interpreter + precompiled code: 2.5 s → 0.1 s precompiled, but ~1 s when callbacks re-enter the interpreter | the closure-call boundary dominates higher-order code |
| Lambdachine (Haskell tracing JIT) | 10-20 % slower than GHC's static code | a JIT starts behind a strong whole-program AOT |
| Truffle splitting | clone a call target per observed closure: TruffleRuby `sum_to` 7.7x, OptCarrot 1.5x; ~90 % of splits may be redundant (Kent, **UNVERIFIED**) | budgets and limits needed |
| Pycket (RPython, Racket) | beat Racket's JIT on average; loops found via a run-time call graph | research system only |

What a pure, closed-world, monomorphized language can exploit that an AOT compiler cannot: profiles
of the current run for the **residual** indirect calls and value-dependent branches, guards that
are free to undo (2.3), no invalidation ever, and folding of evaluated top-level constants into hot
O2 units without dependency tracking (CAF values are immutable once computed; embedding heap
pointers needs them pinned or in the old generation). Memoizing pure calls is legal but has no
evidence of paying outside narrow cases.

---

## 7. Allocation, GC and the JIT

- **Partial escape analysis** (Graal, CGO 2014): an allocation stays virtual (fields as SSA values)
  and is materialized only on branches where it escapes. ScalaDaCapo: −22.7 % allocations,
  +10.4 % average, factorie +33 %; DaCapo +2.2 %; SPECjbb +8.7 %. Functional (Scala) code gains
  4-5x what imperative Java gains. C2's "reduce allocation merges" (2024) splits phis of objects
  into phis of fields: Renaissance +10-20 % on two benchmarks. .NET 10 stack-allocates
  non-escaping delegates and, with PGO, guarded enumerators (109.9 ns → 35.5 ns, 0 B), but still
  heap-allocates a closure's captured environment. **Every one of these wins depends on inlining**
  first, which is why R4 follows R1/R2.
- **Pretenuring** (V8 "Memento Mori", ISMM 2015): baseline code writes a memento after each nursery
  object; the scavenger counts survivors per allocation site; ≥ 100 samples and > 90 % survival
  make a site tenured; optimized code allocates directly in old space and writes no mementos.
  Splay x3, scavenges 614 → 17; PdfJS +5 %; Soft3D −3 % (memento overhead in baseline code); most
  benchmarks unchanged. V8 restricts it to literals, partly to avoid old→young stores during
  initialization; eco has the same catch (a pretenured constructor with young fields creates
  old→young edges; HEAP_079 constrains direct old-generation allocation). ROLP (EuroSys 2019):
  per-site lifetime profiling for tail latency, < 6 % throughput cost.
- **Allocation folding** (V8, ISMM 2014): one bump check for dominated allocations plus write-barrier
  elimination: RayTrace +72 %, mostly from the barriers. eco has static folding already (CGEN_074,
  measured flat in its plan) and immutable data needs no barriers on initializing stores, so little
  is left here.
- **Pinned allocation registers**: OCaml 5 (r15 allocation pointer, r14 domain state), GHC (Hp in
  r12 through its own LLVM calling convention), V8 (roots register). eco's JIT pays a TLS access on
  the allocation path (plan 05's levers round attributes part of the JIT-vs-AOT gap to it; plan 12
  addresses it).
- **Safepoint polls**: not-taken polls cost 0.3-2.3 % (Lin et al., ISMM 2015); C2 strip-mines
  counted loops (poll every 1000 iterations). Relevant only if eco emits loop polls (not checked).
- **Representation**: PyPy storage strategies (+18 %, −6 % memory) and V8 presizing per site; for
  eco only presizing / chunk-size choice per site applies, since types are static.
- **Reuse of unique data** (Perceus, Lean reset/reuse): large wins on in-place tree updates
  (Lean `rbmap` 3.23x, Koka rbtree within 10 % of C++), neutral elsewhere; needs reference counts
  or a uniqueness proof, which a tracing GC + JIT do not provide. Stays an AOT question
  (`plans/opt-tier3-rc-runtime.md`, deferred).

The JVM backend's lead over native on about ten benchmarks (memory: jvm-fast-ten research) is most
plausibly profile-driven inlining followed by escape analysis plus TLAB allocation: consistent with
PEA's 4-5x larger effect on Scala code, but an inference, not a measurement.

---

## 8. A suggested order of work

1. **Measurements that decide the rest (R0)**, each cheap:
   - the dynamic share of calls through generic apply after lambda-set specialization, on the
     benchmark suite and the self-build (if small, R2 shrinks);
   - per-allocation-site survival on the self-build (decides R7);
   - per-arm counts of `case` on a few benchmarks (calibrates R3);
   - the per-unit fixed cost broken down by phase, and FastISel fallbacks on statepoint calls (S4).
2. **Start-up**: S4, then S1, then S2 + S3 (profile persistence and preloading hot O2 objects, on top
   of tiering 07), then S5. S6 and S7 only if cold runs still matter after that.
3. **Run time**: R1 (lambda-set dispatch, AOT and JIT), R5 (plan 12), then R3 (branch weights) and
   R2 (guarded inlining with target feedback), then R4 (PEA) on top of the new inlining, then R6
   and R7 as measurements justify.
4. **One profile format for both sides**: the same per-unit profile (first-call order, hotness,
   branch edges, call targets, allocation sites) could feed `eco make --optimize` offline. That is
   probably the most direct attack on the native-vs-JVM gap.

---

## 9. Not recommended

- **Full deoptimization** (LLVM `"deopt"` bundles, frame reconstruction into O0 frames, OSR entry):
  eco has no OSR entry, its frame walker would have to understand deopt locations, stack maps would
  grow at every statepoint, and the measured extra gain is small (V8: 1-8 % on applications; Graal:
  negligible at steady state). Guards with in-place slow paths and restart from entry get most of
  the benefit.
- **An eco-dialect interpreter**: the pipeline, not O0 lowering, dominates time to `main`; an
  interpreter needs its own representation and GC-root model; Lean shows the boundary cost.
- **Tracing JITs**: BEAMJIT abandoned, Lambdachine slower than AOT, Pycket research-only; traces fit
  recursion-heavy code badly.
- **Process snapshots**: little mutable state to save at `main` beyond what S1 caches.
- **Memoization of pure calls**: hashing arguments usually costs more than the call.
- **Perceus-style reuse inside the JIT**: needs uniqueness information a tracing GC does not have.

---

## 10. Unverified items

C2's 90 % single-receiver threshold; HotSpot tier 3's 35 % overhead on current JDKs; whether
Ignition records branch counts; .NET's edge-vs-block instrumentation default; the x86 minimum
jump-table size; JITLink with MachineFunctionSplitter sections; FastISel behaviour on statepoints
in eco's LLVM; LLVM `experimental.guard`/`deoptimize` details; JITServer, Compile Stashing and
OpenJ9 recompilation details; HHVM Jump-Start mechanism details; LuaJIT allocation-sinking timings;
interprocedural PEA (VMIL 2022) figures; Perceus-in-OCaml run times; Falcon's per-statepoint cost;
Kent's over-splitting figure; Koka's no-reuse ablation figure; whether eco emits loop polls; signal
safety of a frame-record walk in the hot sampler; all eco gain estimates (reasoned, not measured).

---

## 11. Sources

Persisted profiles and code caches:
[JEP 483](https://openjdk.org/jeps/483), [JEP 514](https://openjdk.org/jeps/514),
[JEP 515](https://openjdk.org/jeps/515), [JEP 516](https://openjdk.org/jeps/516),
[JEP 544](https://openjdk.org/jeps/544), [JEP 295](https://openjdk.org/jeps/295),
[JEP 410](https://openjdk.org/jeps/410),
[Quarkus on Semeru SCC](https://quarkus.io/blog/semeru-scc/),
[Quarkus and Leyden](https://quarkus.io/blog/leyden-2/),
[JITServer, ATC'22](https://www.usenix.org/conference/atc22/presentation/khrabrov),
[Azul ReadyNow](https://docs.azul.com/prime/Use-ReadyNow),
[GraalVM PGO](https://www.graalvm.org/latest/reference-manual/native-image/optimizations-and-performance/PGO/),
[.NET Dynamic PGO design](https://github.com/dotnet/runtime/blob/main/docs/design/features/DynamicPgo.md),
[Performance improvements in .NET 8](https://devblogs.microsoft.com/dotnet/performance-improvements-in-net-8/),
[Bing on .NET 8](https://devblogs.microsoft.com/dotnet/bing-on-dotnet-8-the-impact-of-dynamic-pgo/),
[Android Baseline Profiles](https://developer.android.com/topic/performance/baselineprofiles/overview),
[ART configuration](https://source.android.com/docs/core/runtime/configure),
[V8 code caching](https://v8.dev/blog/code-caching-for-devs),
[V8 improved code caching](https://v8.dev/blog/improved-code-caching),
[V8 explicit compile hints](https://v8.dev/blog/explicit-compile-hints),
[HHVM Jump-Start](https://engineering.fb.com/2021/03/03/developer-tools/hhvm-jump-start/),
[Julia 1.9 highlights](https://julialang.org/blog/2023/04/julia-1.9-highlights/),
[Julia pkgimages](https://docs.julialang.org/en/v1/devdocs/pkgimg/),
[BOLT stale matching](https://arxiv.org/abs/2401.17168).

Speculation and deoptimization:
[Self PICs](https://bibliography.selflanguage.org/pics.html),
[Self type feedback](https://bibliography.selflanguage.org/type-feedback.html),
[C2 N-morphic inlining thread](https://mail.openjdk.org/pipermail/hotspot-compiler-dev/2020-February/036901.html),
[JDK-8374307 discussion](https://mail.openjdk.org/pipermail/hotspot-compiler-dev/2026-January/101430.html),
[V8 Wasm speculative optimizations](https://v8.dev/blog/wasm-speculative-optimizations),
[Speculation in JavaScriptCore](https://webkit.org/blog/10308/speculation-in-javascriptcore/),
[Graal deoptimization study](https://d3s.mff.cuni.cz/publications/zheng_empirical_2017/),
[Truffle IndirectCallNode](https://www.graalvm.org/truffle/javadoc/com/oracle/truffle/api/nodes/IndirectCallNode.html),
[PyPy JIT parameters](https://doc.pypy.org/jit_help.html),
[LuaJIT options](https://luajit.org/running.html),
[LLVM LangRef](https://llvm.org/docs/LangRef.html),
[LLVM Statepoints](https://llvm.org/docs/Statepoints.html),
[Falcon keynote](https://llvm.org/devmtg/2017-10/slides/Reames-FalconKeynote.pdf),
[LLVM for a managed language](https://llvm.org/devmtg/2015-10/slides/DasReames-LLVMForAManagedLanguage.pdf),
[Julia world age](https://docs.julialang.org/en/v1/manual/worldage/),
[Ř sampling feedback](https://arxiv.org/abs/2010.02080),
[Deoptless](https://arxiv.org/abs/2203.02340).

Branches and layout:
[Ball-Larus edge profiling](https://static.aminer.org/pdf/PDF/000/546/002/optimally_profiling_and_tracing_programs.pdf),
[HotSpot runtime profiling](https://developers.redhat.com/articles/2021/11/18/runtime-profiling-openjdks-hotspot-jvm),
[JDK-8287385](https://bugs.openjdk.org/browse/JDK-8287385),
[.NET scalable counters](https://github.com/dotnet/runtime/issues/84264),
[Machine Function Splitter RFC](https://lists.llvm.org/pipermail/llvm-dev/2020-August/144012.html),
[Switch peeling, D39262](https://reviews.llvm.org/D39262),
[C3 / hfsort](https://research.fb.com/publications/optimizing-function-placement-for-large-scale-data-center-applications-2/),
[BOLT](https://arxiv.org/abs/1807.06735),
[Propeller](https://snehasish.github.io/assets/pdf/shen-asplos23.pdf),
[AutoFDO](https://research.google/pubs/pub45290/),
[CSSPGO RFC](https://lists.llvm.org/pipermail/llvm-dev/2020-August/144136.html),
[LLVM PGO](https://llvm.org/docs/HowToBuildWithPGO.html),
[Chrome PGO 2020](https://blog.chromium.org/2020/08/chrome-just-got-faster-with-profile.html).

Start-up and baseline tiers:
[TPDE](https://arxiv.org/abs/2505.22610),
[TPDE on LLVM Discourse](https://discourse.llvm.org/t/tpde-llvm-10-20x-faster-llvm-o0-back-end/86664),
[Copy-and-patch](https://arxiv.org/abs/2011.13127),
[Deegen](https://arxiv.org/abs/2411.11469),
[Whose baseline compiler is it anyway?](https://arxiv.org/abs/2305.13241),
[Wizard](https://arxiv.org/abs/2205.01183),
[Sparkplug](https://v8.dev/blog/sparkplug), [Maglev](https://v8.dev/blog/maglev),
[Liftoff](https://v8.dev/blog/liftoff),
[Wasm dynamic tiering](https://v8.dev/blog/wasm-dynamic-tiering),
[SpiderMonkey baseline interpreter](https://hacks.mozilla.org/2019/08/the-baseline-interpreter-a-faster-js-interpreter-in-firefox-70/),
[OpenJDK tiered compilation](https://devblogs.microsoft.com/java/how-tiered-compilation-works-in-openjdk/),
[.NET tiered compilation](https://github.com/dotnet/runtime/blob/main/docs/design/features/tiered-compilation.md),
[Compile-time analysis of compiler frameworks, CGO 2024](https://2024.cgo.org/details/cgo-2024-main-conference/9/Compile-Time-Analysis-of-Compiler-Frameworks-for-Query-Compilation),
[PEP 744](https://peps.python.org/pep-0744/),
[FastISel and statepoints, D60182](https://reviews.llvm.org/D60182),
[VM warm-up](https://arxiv.org/abs/1602.00602),
[CRaC](https://www.azul.com/blog/reduce-java-application-startup-and-warmup-times-with-crac/).

Functional languages:
[The road to the JIT](https://www.erlang.org/blog/the-road-to-the-jit/),
[A first look at the JIT](https://www.erlang.org/blog/a-first-look-at-the-jit/),
[Type-based optimizations in the JIT](https://www.erlang.org/blog/type-based-optimizations-in-the-jit/),
[Julia invalidations](https://julialang.org/blog/2020/08/invalidations/),
[Julia JIT devdocs](https://docs.julialang.org/en/v1/devdocs/jit/),
[Racket on Chez status](https://blog.racket-lang.org/2020/02/racket-on-chez-status.html),
[A baseline compiler for Guile](https://www.wingolog.org/archives/2020/06/03/a-baseline-compiler-for-guile),
[Counting Immutable Beans](https://arxiv.org/abs/1908.05647),
[Perceus](https://microsoft.com/en-us/research/uploads/prod/2020/11/perceus-tr-v4.pdf),
[Truffle splitting](https://www.graalvm.org/dev/graalvm-as-a-platform/language-implementation-framework/splitting/Splitting/),
[Splitting for Ruby blocks](https://speakerdeck.com/eregon/splitting-the-crucial-optimization-for-ruby-blocks),
[Pycket](https://www.cs.tufts.edu/~nr/cs257/archive/sam-tobin-hochstadt/pycket.pdf),
[Renaissance](https://d3s.mff.cuni.cz/files/publications/prokopec_renaissance_2019.pdf).

Allocation and GC:
[Partial escape analysis, CGO 2014](https://ssw.jku.at/Research/Papers/Stadler14/Stadler2014-CGO-PEA.pdf),
[C2 scalar replacement part 2](https://devblogs.microsoft.com/java/improving-openjdk-scalar-replacement-part-2-3/),
[Performance improvements in .NET 10](https://devblogs.microsoft.com/dotnet/performance-improvements-in-net-10),
[Memento Mori, ISMM 2015](https://storage.googleapis.com/gweb-research2023-media/pubtools/pdf/43823.pdf),
[Pre-tenuring in V8](https://wingolog.org/archives/2026/01/05/pre-tenuring-in-v8),
[ROLP](https://arxiv.org/pdf/1804.00702),
[Allocation folding, ISMM 2014](https://research.google/pubs/allocation-folding-based-on-dominance/),
[V8 pointer compression](https://v8.dev/blog/pointer-compression),
[Yieldpoints, ISMM 2015](https://www.trustworthy.systems/publications/nicta_full_text/8594.pdf),
[Loop strip mining](https://mail.openjdk.org/pipermail/hotspot-compiler-dev/2017-October/027337.html),
[Storage strategies](https://tratt.net/laurie/research/pubs/html/bolz_diekmann_tratt__storage_strategies_for_collections_in_dynamically_typed_languages/).
