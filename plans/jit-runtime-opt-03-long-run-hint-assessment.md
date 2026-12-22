---
status: done
updated: 2026-12-21
---

# JIT run-time optimisation 03: long-run assessment of branch hints and guarded inlining

Series index: `plans/jit-runtime-opt.md` (ruling **U19**). This plan builds nothing in the product.
It **measures** plan 01's two built parts, branch hints (P3, with P3.5's key stability) and guarded
inlining (P4), on workloads chosen to show their effect and run long enough to reach steady state.
It ends with a keep / switch-on / drop **recommendation** for each part. The ruling stays the
user's (plan 01 OQ6).

## Why

Plan 01's evaluation round (2026-12-21, Intel Xeon 6521P, 24 CPUs, 15 GiB, Docker) came out
**inconclusive** for H1, H2, G1 and G2:

- Bench jit-core held-out geomean: branches −1.41 % against off, short of H1's 2 %.
- Its threshold, 2 %, is below 2 × the 1.08 % spread.
- The median per-workload spread is 6.5 %.

Three things limit that round:

1. **Short processes.** Each jit-core workload runs about 25-200 ms per run, with `--warmup 1 --runs 5`
   in a process of 1-2 s. Tier-up is asynchronous, so part of each timed run may still be tier-0
   code or code waiting on the tier-1 queue. Process-to-process noise is the same size as the effect.
2. **Workloads chosen for tiering in general**, not for branch skew. The pooled census hides which
   workloads have skewed branches that LLVM guesses wrong. Those are where hints can help.
3. **No continuation-passing workload.** The compiler's type checker is written in
   continuation-passing style. An example is `Compiler/Type/Solve.elm` `solveGo`, which takes a
   continuation `(IO State -> IO State)`. It has many distinct continuations, so it runs generic
   calls with a high branching factor. That is the self-compile's shape. P4's arms and P3's case
   weights are aimed at it, but no Bench workload stresses it alone.

User (2026-12-21): "Aim to run these benchmarks for longer - 10 or 30 seconds at least. Long enough
to allow the profiling to gather some accurate data, and lower code with branch hinting to O2. Now
assess whether it is worth keeping based on that."

## A fact that shapes the design: what decides profile accuracy

The tier-1 profile is **snapshotted at the hot verdict**. This is P3.5's design. The monitor takes
it in the poll that finds the unit hot, at about `kTierHotCalls` = 102,400 entries. It is not
updated afterwards, because no re-tier exists. So:

- **Run length decides how much of the measured time is tier-1 code.** It does not decide how much
  data the profile holds. A 30 s run makes the steady state dominate and the tier-up transient
  negligible. That is the main point of long runs.
- **The amount of profile data is set by the hot threshold.** To test whether richer profiles change
  the result, this plan adds a **late-verdict arm**: `ECO_RUN_TIER_TEST_HOT_CALLS` raised 16× to
  1,638,400. Units then tier later, with profiles about 16 times larger, and the long run absorbs
  the extra tier-0 time. If hints win only in this arm, that is an argument for a later snapshot or
  a re-tier, which is a design change. It is reported, not built.
- Phase changes after the verdict (Design 10 of plan 01, not built) are not covered. Workload W-PH
  below measures what they cost.

## Candidate Bench workloads (B-set, up to 10)

The selection uses plan 01's P0.1 census (per-workload, `-O0`, untiered) and the evaluation round:

| workload | why it might gain from hints | evidence |
|---|---|---|
| merkletrees | 80 % of conditional executions go strictly **against** LLVM's static guess; 80 % are `case` | P0.1; eval −4.9 % (spread 8.6 %) |
| seqdict-int | 26 % strictly against the guess; 57 % at p ≥ 0.9 | P0.1; eval −11.4 % (spread 29 %) |
| word-freq | 15 % strictly against; 70 % at p ≥ 0.9; Dict String `case`s | P0.1 |
| matmul | 13 % strictly against; 64 % at p ≥ 0.9 | P0.1; eval −4.0 % (spread 1.6 %) |
| list-fold | 100 % at p ≥ 0.9, half with no static guess | eval −25.4 % (spread 12 %) |
| cb-list-filter-pap | 74 % at p ≥ 0.9, 52 % with no guess; closure calls in a kernel loop | eval −13.2 % (spread 2.9 %) |
| brainfuck | interpreter: an opcode `case` with a skewed opcode mix | not censused |
| sudoku | search: propagation branches that are skewed and data-dependent | not censused |
| sexpr | elm/parser, whose parsers are closures (generic calls), plus an evaluator `case` | not censused |
| json-parser | elm/parser on JSON: a character-class `case` with skewed classes | not censused |

The last four are **predictions**. Step 03.1 censuses them with P0.1's tool, and any that fail the
P3 bar on their own data are reported and kept as controls.

Controls (no gain expected): **mandelbrot** and **spectral-norm**. Both are Float loops whose hot
branches LLVM already guesses. They show the noise floor in the same setup.

## Temporary workloads (C-set, not added to Bench)

They live in a scratch Elm project, **`/tmp/ecorun/jit-opt/03/cps-bench/`**. It is an application
that reuses Bench's harness by copying `Bench.elm`'s CLI, timing and JSON output, including
`timesMs`. It keeps Bench's convention: `bench : Int -> Bool` checks its own result. It is built with
`eco make --optimize --output cps.mlir`. **Nothing goes into `examples/benchmarks/`** unless the user
later asks for it.

Each workload is written in the style of the compiler's type checker. The workloads:

| id | what it stresses | shape |
|---|---|---|
| **cps-solve** | P4 megamorphic plus P3 case weights: the `solveGo` shape | A constraint tree of 12 constructors (`CEqual`, `CAnd`, `CLet`, `CLocal`, `CPattern`, `CForeign`, …) generated pseudo-randomly with a skewed constructor mix. `solve : Env -> State -> Constraint -> (State -> State) -> State`, where each constructor's branch builds a **different** continuation lambda that captures different values. That gives about 20 distinct continuation targets, several reaching each call site. Union-find over an `Array`, with unify as a `case` on a pair of 8-constructor types. |
| **cps-unify** | success and failure continuations: two continuation parameters | `unify : Ty -> Ty -> (Subst -> r) -> (Err -> r) -> r` over random type pairs, 95 % unifiable (skewed: the failure path is cold), with occurs check and recursive args. |
| **cps-mono** | P4 best case: monomorphic continuation sites | `foldK : List a -> b -> (b -> a -> (b -> r) -> r) -> (b -> r) -> r`. The same step function at every site, about 99 % one target; per-node work is small, so call overhead dominates. |
| **cps-poly** | P4 worst case: more than 2 targets per site, near uniform | `cps-mono`'s structure with 6 step functions chosen by `modBy 6` at each node. No arm qualifies (each target about 17 %), so this measures the profiling and guard cost alone. |
| **branch-skew** | P3 alone: one 24-way `case` and an if-chain, skewed against source order | An interpreter loop over a pseudo-random token stream. The most frequent token (70 %) is the **last** constructor. 3 tokens take 25 %, the rest share 5 %. No closures. |
| **branch-phase** | the snapshot's blind spot (Design 10 not built) | `branch-skew`, with the token distribution swapped halfway through each run, after tier-up. It shows what hints cost when the profile goes stale. |

Sizes are set so that each **single run** takes about 1-2 s at tier 1. Each must check its result.
The correctness of the workloads themselves is tested by comparing `--optimize` native AOT output
with eco-run output, `ok: true` in both.

## Method

**Machine.** Every number names it: Intel Xeon 6521P, 24 CPUs, 15 GiB, Docker container, LLVM
assertions off. Numbers go in `benchmarks/jit-runtime-opt-03/results.md`, never in `design_docs/`.
They are never compared with other machines' figures, or with plan 01's jit-core figures as if
they were one series. Plan 01's figures are context only.

**Binary.** `eco-run-tiertest`, the same build for every arm (record its sha256). Plan 02 runs
concurrently, so record which tree state the binary was built from. The binary is copied to
`/tmp/ecorun/jit-opt/03/bin/` at the start, so plan 02's rebuilds cannot change it mid-round.

**Arms.** `ECO_RUN_TIER_TEST_PROFILE`:

- `off`;
- `branches` (P3 + P3.5);
- `all` (P3 + P4);
- `targets` (P4 alone, only where the B- and C-sets give a reason);
- `branches-late`: `branches` with `ECO_RUN_TIER_TEST_HOT_CALLS=1638400`;
- `off-late`: its control.

**Long processes.** One process per workload and arm, `--no-cache --optimize`, `--warmup W --runs R`.
W and R are chosen so the process runs **at least 20 s** (30 s target) and the timed runs start
after tier-up has settled. The settle point comes from step 03.2's transient check: the first run
index after which `timesMs` stays within 2 % of its final median. The statistic is the median of
the timed runs. Each (workload, arm) gets **3 processes**, as plan 01's jit-core passes did, to give
the process-to-process spread. The per-run series in `timesMs` is kept for the transient plot.

**Noise record.** For the `off` arm, the spread across its 3 processes per workload is the R-H spread.
No extra noise arm is needed. Measurement is once against that recorded `off` arm: no alternating
reruns.

**Quiet.** Use `hello.py`'s quiet gate (load at most 1.5) before each process. **Measurement lock:**
plan 02 builds and measures on the same machine. Every timed process, and every build or test
suite of either plan, runs under `flock /tmp/ecorun/jit-opt/measure.lock`. A timed run never
overlaps a build. Each plan's agent is told this.

**Also recorded per process:** tier-ups, the number of weighted units and branches, arms emitted and
inlined, tier-1 bytes, and the wall time of tier-1 lowering. Use the unit log or the `tier: profile`
verbose line.

## Steps

- **03.0 Set-up.**
  - Copy the binary.
  - Rebuild `bench.mlir` only if the tree's `examples/benchmarks` changed since plan 01's copy at
    `/tmp/ecorun/jit-opt/01/bench.mlir`. If it changed, record both sha256s.
  - Create the lock file.
  - Record the machine and the commit state.
- **03.1 Census the predictions.** Run plan 01's P0.1 census (`ECO_P0_BRANCH=census`, the
  `p01-analyse.py` analysis) on brainfuck, sudoku, sexpr and json-parser, and on the C-set once it
  is written. Record each workload's p ≥ 0.9 share and its share against LLVM's guess, strictly
  and not. Also run P0.6's generic-call census on the C-set: generic share, and monomorphic share
  at p ≥ 0.9. Then confirm that cps-mono is monomorphic and cps-poly is not, as designed. If one of
  them is not, fix the workload first.
- **03.2 Write and check the C-set.**
  - Write the six workloads.
  - Check them: AOT and eco-run outputs agree, every run reports `ok`.
  - Find the sizes.
  - Transient check: one untimed process per workload with `off` and with `all`, `--runs 30`, to
    find the settle index and choose W and R.
- **03.3 Measure.** For B-set plus controls plus C-set, each arm, 3 long processes. Arm order is
  fixed: `off`, `branches`, `all`, `targets`, `off-late`, `branches-late`. The full round is about
  18 workloads × 6 arms × 3 processes × about 30 s, roughly 3 hours. Leave `targets` out of a
  workload when neither census shows generic calls.
- **03.4 Self-compile cross-check.** The self-compile is the CPS case the C-set models. No new run is
  needed for the standard arms: plan 01's round has off, branches, all, targets and a noise row.
  Add **one** run per late arm: `off-late` and `branches-late`, cold, with `hello.py --workload self`.
  If branches-late gains on the self-compile, the snapshot point, not hints themselves, is what
  limits P3.
- **03.5 Analyse and decide.** Apply the bars below with R-H. Write the decision record into this
  plan and `results.md`. Update plan 01's "Evaluation round" with a pointer, its `remaining:` and
  the series index row. **Do not switch anything on, and do not remove code.** Present the
  recommendation to the user.

## Bars (written before measuring)

For each part, judged on the **B-set held together** (geomean of the per-workload medians) and on
the **C-set** separately:

- **Keep (recommend switch-on to the user):** B-set geomean better by ≥ 2 %, and the C-set's
  targeted workloads better by ≥ 3 % geomean. For P3 those are branch-skew, cps-solve and
  cps-unify; for P4, cps-solve, cps-unify and cps-mono. No workload worse by more than 3 %, with
  branch-phase exempt, since its loss is the measured cost of a stale profile and is reported on
  its own. The self-compile is not worse than 1 % warm, from plan 01's rows; inconclusive there
  counts as not worse.
- **Keep off (recommend keeping the code, switched off):** the targeted C-set workloads gain ≥ 3 %,
  but the B-set gain is below 2 %, or a workload is worse by more than 3 %. That means the part
  works on its own shape but not on real programs.
- **Recommend drop:** neither the B-set nor the targeted C-set gains ≥ 2 % with the threshold at
  least 2 × spread. Removal follows plan 01's removal list, only on the user's ruling.
- **Late-arm finding** (reported, no keep or drop by itself): branches-late against off-late shows
  a gain ≥ 2 %, past 2 × spread, where branches against off did not. Then the recommendation names
  a later snapshot or a re-tier as the follow-up.
- **R-H:** any comparison whose threshold is below 2 × its spread is **inconclusive**, and is said
  to be.

## Non-goals

- No product change, default change or switch-on (OQ6).
- No new Bench workloads in `examples/benchmarks/` without the user's say.
- No re-tier and no later snapshot are built: the late arm only measures whether they would matter.
- No full gate or bootstrap: this plan changes no code.

## Risks

- **The C-set favours the parts by design.** That is why the B-set, real programs, carries the keep
  bar, and the C-set only says whether the mechanism works at all.
- **Concurrency with plan 02.** The lock covers timed runs and builds. Light editing by the other
  agent may still add noise. The quiet gate records load at each process start.
- **Tier-up transient longer than the warm-up.** The settle index is checked per workload. Where
  it isn't reached, the row says so and uses only the runs after it.

## Results and decision record (2026-12-21)

Measured 2026-12-21 (round 14:12-17:02 UTC) on one machine: Intel Xeon 6521P, 24 CPUs, 15 GiB RAM,
Docker container, Linux 6.12, LLVM assertions off. One binary for every row: `eco-run-tiertest`
sha256 `782a09e1c3a43ed5...`, plan 01's evaluation-round binary. Tables, method and raw paths:
`benchmarks/jit-runtime-opt-03/results.md`. 294 long processes (24-39 s each, 3 per workload and
arm) plus 2 self-compile rows. Every process's output was `ok`; the C-set's outputs equal AOT's
under off, all and branches. No bug was found in the JIT or profile code.

**Census (03.1, substitute tool).** brainfuck, json-parser, sexpr and sudoku have 73.3 / 59.0 /
45.5 / 32.4 % of branch executions at p >= 0.9, so all four pass that half of P3's bar. The other
half, the share against LLVM's guess, could not be measured (see Deviations). sexpr and json-parser
run many generic calls: about 41 and 50 per 100 unit entries, 68 % and 53 % of them at sites with
a >= 90 % top target. As designed, cps-mono is monomorphic (100 %) and cps-poly is not (its step
site has 6 near-uniform targets). cps-solve's and cps-unify's continuation sites are megamorphic
(4-5 and 3 targets).

**Transient (03.2).** Default tiering settles within 0-10 runs on Bench (about 1 s), the late arm
within 33 runs. Plan 01's `--warmup 1 --runs 5` window timed partly unsettled code, by up to +67 %
(list-fold) and +27 % (seqdict-int). Its list-fold -25.4 % and seqdict-int -11.4 % for branches
were that transient. Settled, they are -1.5 % and -2.4 %, both inside their spread.

**P3, branch hints (branches against off):**

| bar | measured | verdict |
|---|---|---|
| B-set geomean >= 2 % | -1.89 % (2 x spread 4.58 %) | short of 2 %, inconclusive |
| targeted C (branch-skew, cps-solve, cps-unify) >= 3 % | **+2.11 %, worse** (2 x spread 0.50 %) | fail |
| no workload worse > 3 % | branch-skew **+5.7 %** (decided), matmul +6.2 % (inconclusive) | fail |

Decided gains (cb-list-filter-pap -15.4 %, branch-phase -15.5 %) and a decided loss (branch-skew,
built for hints, +5.7 %) do not follow the profile's accuracy: branch-phase gains although its
profile is stale for half of every run. **Rule outcome: recommend drop** (the drop bar: neither
set gains >= 2 % with the threshold at least 2 x spread). Removal follows plan 01's removal list,
and only on the user's ruling.

**P4, guarded inlining (all against branches; targets against off is P4 alone):**

| bar | measured | verdict |
|---|---|---|
| B-set geomean >= 2 % | -2.88 % (2 x spread 2.84 %); targets/off -6.31 % on its 4 workloads (2 x spread 2.48 %) | point estimate passes, inconclusive by R-H |
| targeted C (cps-solve, cps-unify, cps-mono) >= 3 % | **-9.55 %** (2 x spread 3.04 %) | pass |
| no workload worse > 3 % | brainfuck +5.0 % (spread 7.8 %) and cps-solve targets +4.5 % (spread 7.6 %): inconclusive | none decidedly worse |

Decided gains: json-parser -16.1 %, sexpr -2.7 % (targets -4.7 %), cps-mono -19.1 %, cps-poly
-13.6 %, cps-unify -6.4 %. Tier-1 bytes rise 2.6-11.9 % where arms are emitted. **Rule outcome:
keep off** (keep the code, switched off). The targeted C-set passes, but the B-set's -2.9 % is not
decided under R-H, so the keep bar as written is not met. The case for switching it on rests on
the elm/parser workloads, whose gains are decided, and on no workload being decidedly worse.
Against that, plan 01's self-compile rows show no wall gain from P4.

**Late arm.** branches-late against off-late: B-set -2.04 % (inconclusive), targeted C +2.06 %,
self-compile cold +0.8 % (111.91 against 111.01 s; spread 1.2 %). That is the same as at the
default threshold. **No late-arm finding:** profiles 16 times richer do not change P3's result, so
the snapshot point is not what limits it, and no later snapshot or re-tier is indicated. The 16 x
threshold itself tiers 553 instead of about 2,405 units in the self-compile, and costs about 8 %
of its wall time.

**Recommendation to the user (the ruling is the user's, OQ6; nothing switched on or removed):**

- **P3 (with P3.5): drop.** It has no reliable gain on real programs and is decidedly worse on the
  workload built for it.
- **P4: keep the code, keep it off.** Switching it on is defensible on the parser-style workloads
  (json-parser -16 %), and the user may choose it. The bar as written is not met, and the
  self-compile shows no gain.
- **No follow-up on the snapshot point** (no later snapshot, no re-tier).

### Deviations from the plan's text

- **Binary.** Plan 01's eval binary `782a09e1...` was used; it was still kept at
  `/tmp/ecorun/jit-opt/02/base-bin/`. The tree's binary at 03.0 (`ed6822a5...`, plan 01 plus part
  of plan 02) was copied, but not used.
- **Census tool (03.1).** P0.1's and P0.6's instrumentation were scratch patches that are no longer
  in the tree, and no census binary was kept. Substitute: the product's profile (`all`, count
  detector, hot threshold 2^62, the unit log's `feedback.txt`, flows solved as `solveProfileFlow`).
  It gives the p >= 0.9 / 0.66 shares and the generic-call sites with their target tables. It
  cannot give the share against LLVM's guess, and its "per unit entry" denominator is not P0.3's
  Elm-level calls. Checked against P0.4: 74.5 % against 74.4 %.
- **cps-mono and cps-poly rewritten after their first census.** The compiler called their step
  functions directly (no generic call). Their step functions now come out of an `Array`, and
  cps-mono uses a second step on every 100th fold.
- **cps-poly gets arms.** As built (`kTierArmShareMin` 5 %, `kTierArmsMax` 2), each target at about
  17 % is an arm, so its site gets 2 arms. It measures 2 arms covering a third of the calls, not
  "no arm".
- **cps-unify** is 98.2 % unifiable (37 of 2,000 pairs fail), not about 95 %. The failure path is
  cold either way.
- **Settle rule.** The first entry of a 3-run window median into the 2 % band, not "stays within
  2 %": after tier-up the series move between heap/GC levels several % apart. The transient check
  also ran `branches-late`, since the late arm settles later. W = the largest settle over off, all
  and branches-late, plus 3 (at least 5). list-fold's W = 10 was set by hand, because its runs
  alternate 31 / 36 ms and never enter the band. R gives about 25 s of timed runs.
- **targets** ran on 8 workloads: the 4 B workloads with generic calls (sexpr, json-parser,
  sudoku, seqdict-int) and the 4 cps workloads. P4's bars were read as `all` against `branches`
  (plan 01's G1 baseline), with `targets` against `off` beside them.
- **Unit log** on every measured process (for tier-1 bytes and profile counts; it is written at
  exit, after the timed runs).
- No step was cut for time; the round took about 2 h 50 min, plus waits on plan 02's lock.

## The user's ruling (U20, 2026-12-21)

The user ruled on this record in `plans/jit-runtime-opt.md`, U20: "Can we drop the Branch hits
(P3) code entirely, and keep the Guarded inling (P4) code ? ... Also if we keep P4, I want it
default ON, not off. - No workload is reliably worse. And some are notably better, so lets have
it." P3 follows this plan's recommendation and is removed. P4 goes further than the
recommendation to keep it off: it is switched on by default in `eco-run`. Both are applied in plan
01's As built, "U20", and measured in `benchmarks/jit-runtime-opt-01/results.md`, section "U20".
Nothing in this plan's record changes.

## Follow-up: branch-weight direction check (2026-12-21)

Prompted by the skew/phase asymmetry (branch-skew +5.7 % with a correct profile, branch-phase -15.5 % with
a half-stale one), a diagnostic checked where the weights land. Machine: Intel Xeon 6521P, 24 CPUs,
15 GiB, Docker. Scratch: `/tmp/ecorun/jit-opt/03diag/`.

- **The weights are correct** on branch-skew, branch-phase and cb-list-filter-pap. The successor order
  (default first, `distinctSuccessors`) matches between numbering and `applyUnitFeedback`. An
  independent flow solver over `feedback.txt` agrees with every class. No bug, no test added.
- **branch-skew +5.7 %: a layout and front-end effect of a correct hint.**
  - The hot token T23 is the switch default, which `-O2` already tests before the jump table, so
    the weights have nothing to pull out.
  - The only change is block placement: the loop is rotated, and its hot top is no longer the
    aligned header.
  - Instructions and branch-misses are equal. IDQ_UOPS_NOT_DELIVERED rises 54 %.
  - The quantiser also maps 70 % to "even", and gives the 8 % tokens the same class as the 0.25 % ones.
- **branch-phase -15.5 % is a real gain, but the setup differs from this plan's description.**
  - The profile was taken on the T0-hot half, which runs first.
  - The weights make LLVM peel T0 out of the jump table.
  - Branch-misses fall 494 M -> 95 M, all in the half the profile matches. The stale half costs
    the same as without weights.
- **cb-list-filter-pap -15.4 % is a real gain.**
  - The weights put the loop latch next to the predicate call, removing one taken branch per element.
  - Mispredicts are unchanged.
- **Reading.** Hints pay when they let `-O2` take a hot case out of a jump table or tighten a loop,
  and can cost about 6 % through placement alone when there is nothing to take out. The P3 rule
  outcome (drop) is not changed by this check: it showed the measurements are of working hints,
  not of a bug.
