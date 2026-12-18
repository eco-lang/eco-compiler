---
status: partial
updated: 2026-12-18
remaining: "Landed 2026-12-18: 4.1 (wrapper-only units transparent) with 4.2's direct-calls rule applied beyond the first reference step only (every reference one step from called code). Not built: closures only if applied (4.2), cost of large units (4.3), the scoring model (4.4), depth weighting (4.5) beyond that split, crash and error arms (4.6)."
---

# Static prediction for speculative lowering in eco-run: what to explore

This is a study, not an implementation plan. It asks which static techniques (no profile from an
earlier run) would make `eco-run`'s speculative lowering waste less work, and ranks them by how
likely they are to deliver, judged against our own unit logs.

**Status (2026-12-18).** The techniques were measured one by one in `benchmarks/spec-predict-loop.md`
(methods and data under `benchmarks/spec-predict-loop/`). One combination is built and is the
default `refs` rule: 4.1 (closure-wrapper units transparent) plus 4.2's direct-calls rule applied
only beyond the first reference step, every reference being followed one step from called code
(`benchmarks/spec-predict-loop/04-wrappers-depth/`; `plans/eco-run-jit-06-speculative-lowering.md`,
"Wrappers transparent, calls beyond the first step (2026-12-18)"; HEAP_103). The rest of this
document is the study as written before any of it was built.

Sources: a data analysis of the unit logs (`/tmp/ecorun/pred/DATA.md`, scripts and tables beside
it) and a literature survey (`/tmp/ecorun/predlit/SURVEY.md`). Both are scratch and are lost when
the container restarts; the figures that matter are copied here.

## 1. The problem

With the default `refs` policy and `kSpeculationReach = 3`, the optimized compiler self-build
speculates 36,940 units and never calls 27,626 of them (75 %): 116 of 215 speculative CPU-seconds
are wasted. Tightening the reach does not change the fraction (71 % wasted at reach 1). The
predictor, "this unit is referenced from code that ran", is too weak; less of it is still the same
guess.

## 2. Data and method

| Program | Job | Units in plan | Units first-called |
|---|---|---|---|
| Compiler | self-build (tuning set) | 74,265 | 14,420 |
| Compiler | `make --optimize` of Hello (held out) | 74,265 | 9,036 |
| Compiler | `--help` (held out) | 74,265 | 150 |
| Bench | 10 workloads (held out) | 6,652 | 74–139 each |

- **Candidates** are the units within 3 reference steps of called units, computed from the plan's
  own reference graph in first-call order. On the self-build that is 14,419 called and 30,043
  never-called units. This static set is an upper bound on what a real run speculates, because the
  quiet stop and timing make the real set smaller.
- **Each technique is scored as a filter over the candidates:** precision (kept units that are
  called), recall (called units kept), CPU saved (share of never-called lowering cost dropped) and
  lead lost (share of called-unit lowering cost no longer speculated).
- **The rules were designed after looking at the self-build**, so the self-build is in-sample.
  The other three columns are held out.

Limits of the evidence:

- **No timing simulation.** Scores say which units a rule keeps, not what happens to wall time.
  "Lead lost" is a cost share; its effect on pauses is unknown until a rule is built and timed.
- **Costs are relative.** They are compile-thread wall time from a loaded run; Hello and `--help`
  borrow the self-build's per-unit costs.
- **No Elm types in the MLIR.** `Nothing` and other nullary constructors are numbered constants,
  so rules about `case` on `Maybe`/`Result` could not be measured.
- **Bench's base rate is artificially low** (3.3 %): its dispatcher references every workload, so
  most waste there is other workloads' code.

## 3. What the waste is

Self-build, reach 3: 30,043 never-called candidates costing 139 s.

| Kind of unit | Called (units / s) | Never called (units / s) | Hit rate |
|---|---|---|---|
| Closure wrappers | 3,310 / 7.1 | 21,700 / 51.1 | 13 % |
| Ordinary functions | 6,596 / 105.9 | 5,003 / 69.5 | 57 % |
| Lambdas | 3,779 / 26.9 | 2,758 / 14.3 | 58 % |

- **Closure wrappers are the largest block: 72 % of wasted units and 37 % of wasted cost.**
  A closure-creation reference reaches 2–6 wrapper units through the closure's evaluator
  descriptor (`__eco_evaldesc_*`), and at most one wrapper per target is ever called (30
  exceptions in 17,008 targets). Wrappers are 58 % of all the compiler's units.
- **Half the wasted cost is ordinary functions, concentrated in a few big ones.** 76 units over
  1,024 ops are 24.5 % of the waste. One unit, `renderLssReport` (35,515 ops, behind a flag), is
  11 %. Lowering cost grows faster than size.
- **Conditional direct calls are 6 % of wasted units but 34 % of wasted cost**, with a hit rate of
  about 64 %. Closure creations reach 66 % of wasted units with a hit rate of 11–17 %.
- **Error paths are a small part on the compiler** (4.5 % of wasted cost): error reporting is
  mostly reached by ordinary calls, not through crash or `Err` arms. On `--help` they dominate.
- **By distance from called code:** distance 1 hits 38 %, distance 2 hits 21 %, distance 3 hits
  1.8 %.

## 4. Techniques, in order of likely payoff

Scores are precision / recall / CPU saved / lead lost, in %, at reach 3.

### 4.1 Treat closure wrappers as transparent (most likely to deliver)

Never speculate a wrapper unit on its own; count a reference to a wrapper as a reference to its
target. Alternatively fix it structurally: put each wrapper in its target's unit, or stop the
reference graph following the descriptor global.

| | Self-build | Hello | `--help` | Bench |
|---|---|---|---|---|
| Baseline precision | 32.4 | 25.2 | 11.3 | 3.3 |
| Wrappers transparent | 57.1 / 77.0 / 36.7 / 4.8 | 45.9 / 79.8 / 29.5 / 4.0 | 25.0 / 81.3 / 9.1 / 2.6 | 5.7 / 65.4 / 20.1 / 4.4 |

This is partly a unit-plan defect and not a prediction problem, which is why it ranks first: it
removes about 70 % of never-called candidates by count for under 5 % of lead. It is computable in
`eco-run` at unit-plan time (wrappers are generated by `EcoToLLVMClosures` and are identifiable by
name).

### 4.2 Weight references by kind; follow direct calls, not closure creations

| Rule | Self-build | Hello | `--help` | Bench |
|---|---|---|---|---|
| Direct calls only | 59.9 / 73.2 / 47.3 / 8.6 | 50.7 / 75.8 / 42.9 / 8.0 | 30.7 / 76.7 / 22.3 / 12.0 | 46.6 / 61.2 / 97.0 / 8.3 |
| Closures only if applied | 41.2 / 83.4 / 26.8 / 3.3 | 32.5 / 85.1 / 23.0 / 2.7 | 19.5 / 86.0 / 14.6 / 2.0 | 22.9 / 67.1 / 91.9 / 4.2 |
| 4.1 + direct calls only | 65.9 / 73.0 / 50.1 / 8.8 | 56.5 / 75.5 / 45.2 / 8.3 | 35.4 / 76.7 / 23.1 / 12.0 | 47.9 / 61.2 / 97.1 / 8.3 |
| 4.1 + applied closures + cold arms | 62.2 / 76.0 / 48.4 / 5.8 | 51.8 / 79.3 / 42.1 / 4.5 | 43.1 / 78.7 / 86.4 / 8.1 | 36.4 / 65.4 / 91.8 / 4.4 |

"Closures only if applied" keeps a closure-creation reference when the closure is applied locally,
passed to a higher-order kernel operation, or passed to a callee that applies that parameter
(found by a fixpoint), and drops it when it is stored, returned or captured.

The last two rows are the two candidate rules to build. The first is simplest and saves most; the
second gives up less lead (4–8 % against 8–12 %) and is much better on `--help`. The literature
agrees with the direction: LLVM's own speculative-compilation work follows only direct callees,
and GCC leaves indirect-call prediction at even odds. Edge kind is a linear pass in `eco-run`;
closure use is easy on the eco dialect before lowering and hard after it.

### 4.3 Take cost into account for large units

Because a few large, conditionally called units carry a quarter of the waste, and cost grows
faster than size:

- A size cap of 4,096 ops saves 18 % of wasted CPU on the self-build for 5.5 % of lead, and 45 %
  on `--help` for nothing, but costs Bench `json` 21 % of lead. A hard cap is therefore too blunt.
- Ordering candidates by score ÷ cost, the first 50 % of candidate cost holds 61 % of the
  called-unit cost.

The promising form is a rule that defers large units reached only through conditional calls until
smaller candidates are done, not one that excludes them. Computable at unit-plan time.

### 4.4 A fixed scoring model over reference features

A logistic model over features from the eco dialect and the plan (reference kind, context, target
kind and size, distance) ranks candidates well and transfers between jobs and programs:

| Trained on | Tested on | Ranking quality (AUC) |
|---|---|---|
| Self-build | Hello / `--help` / Bench workloads | 0.84 / 0.89 / 0.95–0.97 |
| Hello | Self-build | 0.83 |
| One Bench workload (836 edges) | Self-build | 0.76 |

At a threshold of 0.2 it scores 53.8 / 79.0 / 39.8 / 4.3 on Hello and loses about 5 % of lead on
every program. It is no better than the hand rules of 4.2 as a filter; its value is as a ranking,
which the hand rules do not give. The weights would ship as constants in `eco-run`, which is a
static prior and not a per-program profile. Worth doing only after 4.1 and 4.2, if a ranking is
wanted for 4.3.

### 4.5 Weight by distance inside the reach

Distance 3 candidates hit 1.8 % of the time and distance 2 hits 21 %. Distance alone (keeping only
distance 1) scores 38.2 / 87.8 / 40.6 / 5.6 on the self-build. But the bounded-speculation round
measured that reach 3 buys wall time over reach 2 (142 s against 147 s), so deeper units matter for
lead time even when few are used. The thing to try is depth-dependent strictness: plain references
at distance 1, only direct calls beyond it.

### 4.6 Drop references in crash and error arms

Cheap and nearly free (about 1 % of lead), but it saves only 7 % of wasted CPU on compiler builds.
On `--help` it saves 71 %. Worth including in a combined rule (it is in the second rule of 4.2),
not worth building alone. Needs the eco dialect's `case` structure.

## 5. What does not work on our data

| Technique | Result |
|---|---|
| Keep only calls executed on every path | Loses about 40 % of lead. Such references are called less often than conditional ones (33 % against 41 %), because the unit plan already merges certain callees into their caller's unit. |
| Static branch probabilities (Ball–Larus, Wu–Larus) multiplied along the path | Ranking quality 0.53–0.61, barely better than chance; uniform 1/n arms give the same result. |
| Elm `case`-arm heuristics (arm order, `[]` against `::`, number of arms) | No usable split (0.50–0.54). |
| Fan-in of two or more | Loses about 92 % of called units: a unit's first call almost always follows its first called referrer. |
| Module affinity | Saves 5–7 % on the compiler; same-module-only loses about 40 % of lead. |
| A sibling specialization was already called | Precision below the baseline. |
| Function names (for example "report") | Not safe: report renderers appear among the costliest called units too. |

The literature predicts most of this. Static frequency estimates recover a quarter to a sixth of
what a profile gives (Wall 1991; VESPA 2021), GHC measured almost no benefit from static branch
likelihood, and the C heuristic "a conditional call is cold" is applied by GCC only to calls with
side effects, so it does not carry to a pure language.

## 6. Not evaluated

- **Facts that need Elm types**: `case` on `Maybe`/`Result`, error-typed results, combinators
  known to apply their argument. The front end (GlobalOpt) would have to emit these as per-site
  attributes for codegen to transcribe. The part measurable without types (4.6) was small.
- **Within-run feedback** (throttling by the observed hit rate per reference kind). It is not
  static and was out of scope. The prefetching literature suggests a floor: below about 40 %
  useful, speculation hurt.
- **First-use ordering** (walking forward from called code, loops first; Krintz et al. 1998
  recovered 75–80 % of a profile's benefit this way). Our analysis scored which units to keep, not
  the order to lower them in.

## 7. What to expect, and what else bears on it

- **Expectation.** The rules of 4.1 and 4.2 roughly double precision (32 % to 62–66 % on the
  self-build, 25 % to 52–57 % on Hello) and drop about half the wasted lowering cost, for 5–9 % of
  lead. The survey found no published static predictor claiming better than about 60–70 % useful
  speculation, so this is near the ceiling without profiles.
- **Unknown until built.** Whether the lost lead shows up as wall time. The bound round's
  experience is that it can: reach 2 saved CPU and cost 4 s. Any rule needs the same before/after
  pair as that round: short runs against AOT, and the self-build.
- **Optimization level.** At `-O0` the self-build's whole speculative effort is 57 CPU-seconds
  with 30 wasted, against 215 and 116 at `-O2`. If `eco-run` gains a `-O0` first tier (sub-plan
  14 measured it and did not build it), most of this waste shrinks without better prediction.

## 8. Suggested order of work

1. Wrappers: make them transparent in the reference graph, or fold them into their target's unit
   (4.1). Measure.
2. Follow direct calls, and closure creations only where the closure is applied (4.2). Measure
   both candidate rules; pick by wall time.
3. Deferral of large conditionally called units (4.3), with the scoring model (4.4) only if a
   ranking is needed.
4. Depth-dependent strictness (4.5) and cold arms (4.6) as refinements.
